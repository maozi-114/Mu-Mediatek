/* SimpleFbDxe: Simple FrameBuffer */
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FrameBufferBltLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <PiDxe.h>
#include <Protocol/GraphicsOutput.h>
#include <Uefi.h>


/// Defines
/*
 * Convert enum video_log2_bpp to bytes and bits. Note we omit the outer
 * brackets to allow multiplication by fractional pixels.
 */
#define VNBYTES(bpix) (1 << (bpix)) / 8
#define VNBITS(bpix) (1 << (bpix))

#define FB_BITS_PER_PIXEL (32)
#define FB_BYTES_PER_PIXEL (FB_BITS_PER_PIXEL / 8)

/*
 * Bits per pixel selector. Each value n is such that the bits-per-pixel is
 * 2 ^ n
 */
enum video_log2_bpp {
  VIDEO_BPP1 = 0,
  VIDEO_BPP2,
  VIDEO_BPP4,
  VIDEO_BPP8,
  VIDEO_BPP16,
  VIDEO_BPP32,
};

typedef struct {
  VENDOR_DEVICE_PATH DisplayDevicePath;
  EFI_DEVICE_PATH    EndDevicePath;
} DISPLAY_DEVICE_PATH;

DISPLAY_DEVICE_PATH mDisplayDevicePath = {
    {{HARDWARE_DEVICE_PATH,
      HW_VENDOR_DP,
      {
          (UINT8)(sizeof(VENDOR_DEVICE_PATH)),
          (UINT8)((sizeof(VENDOR_DEVICE_PATH)) >> 8),
      }},
     EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID},
    {END_DEVICE_PATH_TYPE,
     END_ENTIRE_DEVICE_PATH_SUBTYPE,
     {sizeof(EFI_DEVICE_PATH_PROTOCOL), 0}}};

/// Declares

STATIC FRAME_BUFFER_CONFIGURE *mFrameBufferBltLibConfigure;
STATIC UINTN                   mFrameBufferBltLibConfigureSize;

STATIC
EFI_STATUS
EFIAPI
DisplayQueryMode(
    IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This, IN UINT32 ModeNumber,
    OUT UINTN *SizeOfInfo, OUT EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **Info);

STATIC
EFI_STATUS
EFIAPI
DisplaySetMode(IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This, IN UINT32 ModeNumber);

STATIC
EFI_STATUS
EFIAPI
DisplayBlt(
    IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This,
    IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL *            BltBuffer,
    OPTIONAL IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION BltOperation,
    IN UINTN SourceX, IN UINTN SourceY, IN UINTN DestinationX,
    IN UINTN DestinationY, IN UINTN Width, IN UINTN Height,
    IN UINTN Delta OPTIONAL);

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL mDisplay = {
    DisplayQueryMode, DisplaySetMode, DisplayBlt, NULL};

STATIC
EFI_STATUS
EFIAPI
DisplayQueryMode(
    IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This, IN UINT32 ModeNumber,
    OUT UINTN *SizeOfInfo, OUT EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **Info)
{
  EFI_STATUS Status;

  if (This != &mDisplay || This->Mode == NULL || This->Mode->Info == NULL ||
      SizeOfInfo == NULL || Info == NULL || ModeNumber >= This->Mode->MaxMode) {
    return EFI_INVALID_PARAMETER;
  }
  Status = gBS->AllocatePool(
      EfiBootServicesData, sizeof(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION),
      (VOID **)Info);

  if (EFI_ERROR(Status)) {
    return Status;
  }

  *SizeOfInfo                   = sizeof(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION);
  (*Info)->Version              = This->Mode->Info->Version;
  (*Info)->HorizontalResolution = This->Mode->Info->HorizontalResolution;
  (*Info)->VerticalResolution   = This->Mode->Info->VerticalResolution;
  (*Info)->PixelFormat          = This->Mode->Info->PixelFormat;
  (*Info)->PixelsPerScanLine    = This->Mode->Info->PixelsPerScanLine;

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
DisplaySetMode(IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This, IN UINT32 ModeNumber)
{
  if (This != &mDisplay || This->Mode == NULL || ModeNumber >= This->Mode->MaxMode) {
    return EFI_UNSUPPORTED;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
DisplayBlt(
    IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This,
    IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL *            BltBuffer,
    OPTIONAL IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION BltOperation,
    IN UINTN SourceX, IN UINTN SourceY, IN UINTN DestinationX,
    IN UINTN DestinationY, IN UINTN Width, IN UINTN Height,
    IN UINTN Delta OPTIONAL)
{
  RETURN_STATUS Status;
  EFI_TPL Tpl;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info;
  UINTN X, Y, Stride, BufferX, BufferY, RowBytes, LastRow;
  volatile UINT8 *Pixel;

  if (This != &mDisplay || This->Mode == NULL || This->Mode->Info == NULL ||
      mFrameBufferBltLibConfigure == NULL || BltOperation >= EfiGraphicsOutputBltOperationMax ||
      (BltOperation != EfiBltVideoToVideo && BltBuffer == NULL) ||
      Width == 0 || Height == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Info = This->Mode->Info;
  if (BltOperation == EfiBltVideoToBltBuffer ||
      BltOperation == EfiBltVideoToVideo) {
    if (SourceX >= Info->HorizontalResolution || SourceY >= Info->VerticalResolution ||
        Width > Info->HorizontalResolution - SourceX ||
        Height > Info->VerticalResolution - SourceY) {
      return EFI_INVALID_PARAMETER;
    }
  }
  if (BltOperation == EfiBltBufferToVideo || BltOperation == EfiBltVideoToBltBuffer) {
    BufferX = BltOperation == EfiBltBufferToVideo ? SourceX : DestinationX;
    BufferY = BltOperation == EfiBltBufferToVideo ? SourceY : DestinationY;
    if (Width > MAX_UINTN / sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL) ||
        BufferX > MAX_UINTN / sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL) - Width ||
        BufferY > MAX_UINTN - Height) {
      return EFI_INVALID_PARAMETER;
    }
    RowBytes = (BufferX + Width) * sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
    if (Delta == 0) {
      Delta = Width * sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
    }
    if (RowBytes > Delta) {
      return EFI_INVALID_PARAMETER;
    }
    LastRow = BufferY + Height - 1;
    if (LastRow > (MAX_UINTN - RowBytes) / Delta ||
        (UINTN)BltBuffer > MAX_UINTN - (LastRow * Delta + RowBytes)) {
      return EFI_INVALID_PARAMETER;
    }
  }
  // Validate output rectangles without coordinate overflow.
  if (BltOperation == EfiBltVideoFill ||
      BltOperation == EfiBltBufferToVideo ||
      BltOperation == EfiBltVideoToVideo) {
    if (Width == 0 || Height == 0 ||
        DestinationX >= Info->HorizontalResolution ||
        DestinationY >= Info->VerticalResolution ||
        Width > Info->HorizontalResolution - DestinationX ||
        Height > Info->VerticalResolution - DestinationY ||
        Info->PixelsPerScanLine < Info->HorizontalResolution ||
        Info->PixelsPerScanLine > MAX_UINTN / FB_BYTES_PER_PIXEL) {
      return EFI_INVALID_PARAMETER;
    }
    Stride = (UINTN)Info->PixelsPerScanLine * FB_BYTES_PER_PIXEL;
    if (Info->VerticalResolution > This->Mode->FrameBufferSize / Stride) {
      return EFI_INVALID_PARAMETER;
    }
  }

  Tpl = gBS->RaiseTPL(TPL_NOTIFY);
  Status = FrameBufferBlt(
      mFrameBufferBltLibConfigure, BltBuffer, BltOperation, SourceX, SourceY,
      DestinationX, DestinationY, Width, Height, Delta);

  // Opaque output only: do not alter the input buffer, readback or failures.
  // Byte stores avoid alignment assumptions and remain within each pixel.
  if (!RETURN_ERROR(Status) &&
      (BltOperation == EfiBltVideoFill ||
       BltOperation == EfiBltBufferToVideo ||
       BltOperation == EfiBltVideoToVideo)) {
    Stride = (UINTN)Info->PixelsPerScanLine * FB_BYTES_PER_PIXEL;
    for (Y = 0; Y < Height; Y++) {
      Pixel = (volatile UINT8 *)(UINTN)This->Mode->FrameBufferBase +
              (DestinationY + Y) * Stride + DestinationX * FB_BYTES_PER_PIXEL + 3;
      for (X = 0; X < Width; X++) {
        Pixel[X * FB_BYTES_PER_PIXEL] = 0xFF;
      }
    }
  }
  gBS->RestoreTPL(Tpl);
  return RETURN_ERROR(Status) ? EFI_INVALID_PARAMETER : EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
SimpleFbDxeInitialize(
    IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{

  EFI_STATUS Status             = EFI_SUCCESS;
  EFI_HANDLE hUEFIDisplayHandle = NULL;

  /* U3 values are supplied by U3.dec/DSC; see U3_MIGRATION.md for evidence. */
  /* Retrieve simple frame buffer from pre-SEC bootloader */
  DEBUG(
      (EFI_D_ERROR,
       "SimpleFbDxe: Retrieve MIPI FrameBuffer parameters from PCD\n"));
  UINT32 MipiFrameBufferAddr   = FixedPcdGet32(PcdU3FrameBufferAddress);
  UINT32 MipiFrameBufferWidth  = FixedPcdGet32(PcdU3FrameBufferWidth);
  UINT32 MipiFrameBufferHeight = FixedPcdGet32(PcdU3FrameBufferHeight);
  UINT32 MipiFrameBufferLayers = FixedPcdGet32(PcdU3FrameBufferLayers);

  /* Sanity check */
  if (MipiFrameBufferAddr == 0 || MipiFrameBufferWidth == 0 ||
      MipiFrameBufferHeight == 0) {
    DEBUG((EFI_D_ERROR, "SimpleFbDxe: Invalid FrameBuffer parameters\n"));
    return EFI_DEVICE_ERROR;
  }

  /* Prepare struct */
  if (mDisplay.Mode == NULL) {
    Status = gBS->AllocatePool(
        EfiBootServicesData, sizeof(EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE),
        (VOID **)&mDisplay.Mode);

    ASSERT_EFI_ERROR(Status);
    if (EFI_ERROR(Status))
      return Status;

    ZeroMem(mDisplay.Mode, sizeof(EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE));
  }

  if (mDisplay.Mode->Info == NULL) {
    Status = gBS->AllocatePool(
        EfiBootServicesData, sizeof(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION),
        (VOID **)&mDisplay.Mode->Info);

    ASSERT_EFI_ERROR(Status);
    if (EFI_ERROR(Status))
      return Status;

    ZeroMem(mDisplay.Mode->Info, sizeof(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION));
  }

  /* Set information */
  mDisplay.Mode->MaxMode       = 1;
  mDisplay.Mode->Mode          = 0;
  mDisplay.Mode->Info->Version = 0;

  mDisplay.Mode->Info->HorizontalResolution = MipiFrameBufferWidth;
  mDisplay.Mode->Info->VerticalResolution   = MipiFrameBufferHeight;

  /* SimpleFB runs on a8r8g8b8 (VIDEO_BPP32) for DB410c */
  UINT32               LineLength = MipiFrameBufferWidth * VNBYTES(VIDEO_BPP32);
  UINT32               FrameBufferSize    = LineLength * MipiFrameBufferHeight;
  EFI_PHYSICAL_ADDRESS FrameBufferAddress = MipiFrameBufferAddr;

  mDisplay.Mode->Info->PixelsPerScanLine = MipiFrameBufferWidth;
  mDisplay.Mode->Info->PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
  mDisplay.Mode->SizeOfInfo      = sizeof(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION);
  mDisplay.Mode->FrameBufferBase = FrameBufferAddress;
  mDisplay.Mode->FrameBufferSize = FrameBufferSize;

  //
  // Create the FrameBufferBltLib configuration.
  //
  Status = FrameBufferBltConfigure(
      (VOID *)(UINTN)mDisplay.Mode->FrameBufferBase, mDisplay.Mode->Info,
      mFrameBufferBltLibConfigure, &mFrameBufferBltLibConfigureSize);
  if (Status == RETURN_BUFFER_TOO_SMALL) {
    mFrameBufferBltLibConfigure = AllocatePool(mFrameBufferBltLibConfigureSize);
    if (mFrameBufferBltLibConfigure != NULL) {
      Status = FrameBufferBltConfigure(
          (VOID *)(UINTN)mDisplay.Mode->FrameBufferBase, mDisplay.Mode->Info,
          mFrameBufferBltLibConfigure, &mFrameBufferBltLibConfigureSize);
    }
  }
  if (RETURN_ERROR(Status) || mFrameBufferBltLibConfigure == NULL) {
    return RETURN_ERROR(Status) ? Status : EFI_OUT_OF_RESOURCES;
  }

  // zhuowei: clear the screen to black
  // UEFI standard requires this, since text is white - see
  // OvmfPkg/QemuVideoDxe/Gop.c
  for (UINT32 i = 0; i <= MipiFrameBufferLayers; i++) {
    ZeroMem((void *)(FrameBufferAddress + (FrameBufferSize * i)), FrameBufferSize);
  }

  /* Register handle */
  Status = gBS->InstallMultipleProtocolInterfaces(
      &hUEFIDisplayHandle, &gEfiDevicePathProtocolGuid, &mDisplayDevicePath,
      &gEfiGraphicsOutputProtocolGuid, &mDisplay, NULL);

  ASSERT_EFI_ERROR(Status);

  return Status;
}
