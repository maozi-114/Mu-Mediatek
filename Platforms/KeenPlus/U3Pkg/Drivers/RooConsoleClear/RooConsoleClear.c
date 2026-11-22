#include <Uefi.h>
#include <Protocol/GraphicsOutput.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BaseLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>

#define LK_MAIN_FB       0x7efe0000ULL
#define LK_RESERVED_END  0x7f400000ULL
#define PANEL_WIDTH      480U
#define PANEL_HEIGHT     640U
#define ALIGN32(v)       (((v) + 31U) & ~31U)

EFI_STATUS EFIAPI RooConsoleClearEntry(IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable) {
  EFI_STATUS Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
  Status = gBS->LocateProtocol(&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop);
  if (EFI_ERROR(Status) || Gop == NULL || Gop->Mode == NULL || Gop->Mode->Info == NULL) return EFI_NOT_READY;

  UINTN Width = Gop->Mode->Info->HorizontalResolution;
  UINTN Height = Gop->Mode->Info->VerticalResolution;
  if (Width != PANEL_WIDTH || Height != PANEL_HEIGHT ||
      Gop->Mode->Info->PixelsPerScanLine != PANEL_WIDTH ||
      Gop->Mode->Info->PixelFormat != PixelBlueGreenRedReserved8BitPerColor ||
      Gop->Mode->FrameBufferBase != LK_MAIN_FB) {
    DEBUG((EFI_D_WARN, "U3ConsoleClear: unexpected GOP %lx %ux%u\n",
           Gop->Mode->FrameBufferBase, Width, Height));
    return EFI_UNSUPPORTED;
  }
  UINTN Stride = ALIGN32(Width);
  UINTN Size = Stride * ALIGN32(Height) * 4U;
  EFI_PHYSICAL_ADDRESS ClearBase = LK_MAIN_FB + Size;
  if (ClearBase < LK_MAIN_FB || Size == 0 || ClearBase > LK_RESERVED_END ||
      Size > LK_RESERVED_END - ClearBase ||
      Gop->Mode->FrameBufferSize < Size) return EFI_BAD_BUFFER_SIZE;
  ZeroMem((VOID *)(UINTN)ClearBase, Size);
  WriteBackDataCacheRange((VOID *)(UINTN)ClearBase, Size);
  MemoryFence();
  DEBUG((EFI_D_INFO, "U3ConsoleClear: cleared second LK console FB %lx size %lx\n", ClearBase, Size));
  return EFI_SUCCESS;
}
