/** @file
  In-memory neutering of winload image-hash validation for the U3 platform.

  The Windows boot manager (bootaa64.efi / bootmgr.efi) loads winload.efi with
  its own PE loader, not through EFI_BOOT_SERVICES.LoadImage, and then Winload
  calls ImgpValidateImageHash on every image it maps.  Because we only own the
  firmware on this device, the reliable place to break that chain is:

    * winload.efi and bootmgr.efi are patched statically on disk
      (ImgpValidateImageHash -> mov w0,#0 ; ret), which invalidates their
      Authenticode signature;
    * this driver neutralises the *same* function inside bootaa64.efi in
      memory, right before it is started by BDS, so bootaa64 happily accepts
      the modified bootmgr.efi and winload.efi.

  bootaa64.efi itself is never modified on disk, so the firmware signature
  check (and any Secure Boot DB lookup) still passes.

  The function is located by an instruction signature, never by a fixed
  address: PE images are relocated by the loader, and .rdata pointer tables
  inside these binaries are rewritten by base relocations, so only .text
  instruction bytes are stable.  The patch address is always base + RVA.

  Copyright (c) 2026.  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/LoadedImage.h>

#define PATCH_STUB_MOV_W0_0  0x52800000U   // mov w0, #0
#define PATCH_STUB_RET       0xD65F03C0U   // ret

//
// Prologue of winload/bootmgr/bootaa64 ImgpValidateImageHash (ARM64):
//   stp x19, x20, [sp, #-0x50]!
//   stp x21, x22, [sp, #0x10]
//   stp x23, x24, [sp, #0x20]
//   stp x25, x26, [sp, #0x30]
//   str x27, [sp, #0x40]
//   sub sp, sp, #imm            ; 0x750 on 26090.1, 0x5c0 on 22621.2792
//   stp x29, x30, [sp, #0x40]
//   add x29, sp, #0x40
//
STATIC CONST UINT32  mPrologueHead[5] = {
  0xa9bb53f3U, 0xa9015bf5U, 0xa90263f7U, 0xa9036bf9U, 0xf90023fbU
};

#define SUB_SP_MASK      0xFFC003FFU
#define SUB_SP_VALUE     0xD10003FFU   // sub sp, sp, #imm12
//
// Several unrelated functions share the same 5-instruction prologue in
// 26090.1 (observed frames 0x370, 0x6a0 and 0x750), so the frame size is used
// to disambiguate.  Known builds:
//   bootaa64.efi / bootmgr.efi 10.0.26090.1 -> 0x750
//   winload.efi   10.0.22621.2792          -> 0x5c0
//
#define FRAME_WINLOAD_22621  0x5c0U
#define FRAME_BOOT_26090     0x750U
#define STP_X29_X30_40   0xa9047bfdU   // stp x29, x30, [sp, #0x40]
#define ADD_X29_SP_40    0x910103fdU   // add x29, sp, #0x40
#define SEC_EXECUTE      0x20000000U

typedef
EFI_STATUS
(EFIAPI *U3_START_IMAGE)(
  IN  EFI_HANDLE        ImageHandle,
  OUT UINTN             *ExitDataSize,
  OUT CHAR16            **ExitData OPTIONAL
  );

STATIC U3_START_IMAGE  mOriginalStartImage;

/**
  Write back and invalidate the caches for a freshly patched code region.
  Without the I-cache invalidate the CPU may keep executing the old bytes.
**/
STATIC
VOID
SyncInstructionCache (
  IN CONST VOID  *Address,
  IN UINTN       Length
  )
{
  UINTN  Line;
  UINTN  Start;
  UINTN  End;

  Start = (UINTN)Address & ~(UINTN)0x3F;
  End   = ((UINTN)Address + Length + 0x3F) & ~(UINTN)0x3F;

  for (Line = Start; Line < End; Line += 0x40) {
    __asm__ __volatile__ ("dc cvau, %0" : : "r" (Line) : "memory");
  }

  __asm__ __volatile__ ("dsb ish" : : : "memory");

  for (Line = Start; Line < End; Line += 0x40) {
    __asm__ __volatile__ ("ic ivau, %0" : : "r" (Line) : "memory");
  }

  __asm__ __volatile__ ("dsb ish" : : : "memory");
  __asm__ __volatile__ ("isb" : : : "memory");
}

/**
  Search one executable section for the ImgpValidateImageHash prologue and
  patch it.  Exactly one hit is required; anything else is treated as a
  different build and left untouched.
**/
STATIC
BOOLEAN
PatchSection (
  IN UINT8   *Section,
  IN UINTN   SectionSize,
  IN BOOLEAN DoPatch
  )
{
  UINT32  *Word;
  UINT32  *End;
  UINT32  *Hit;
  UINTN   Hits;
  UINT32  SubSp;

  Hits = 0;
  Hit  = NULL;
  Word = (UINT32 *)Section;
  End  = (UINT32 *)(Section + SectionSize - sizeof (UINT32) * 8);

  for ( ; Word <= End; Word++) {
    if (CompareMem (Word, mPrologueHead, sizeof (mPrologueHead)) != 0) {
      continue;
    }

    SubSp = Word[5];
    if ((SubSp & SUB_SP_MASK) != SUB_SP_VALUE) {
      continue;
    }

    SubSp = (SubSp >> 10) & 0xFFF;
    if ((SubSp != FRAME_BOOT_26090) && (SubSp != FRAME_WINLOAD_22621)) {
      continue;
    }

    if ((Word[6] != STP_X29_X30_40) || (Word[7] != ADD_X29_SP_40)) {
      continue;
    }

    Hits++;
    Hit = Word;
    if (Hits > 1) {
      return FALSE;
    }
  }

  if (Hits != 1) {
    return FALSE;
  }

  if (!DoPatch) {
    return TRUE;
  }

  if ((Hit[0] == PATCH_STUB_MOV_W0_0) && (Hit[1] == PATCH_STUB_RET)) {
    return TRUE;
  }

  DEBUG ((
    DEBUG_ERROR,
    "[U3:PATCH] ImgpValidateImageHash @%p (frame 0x%x), was %08x %08x\n",
    Hit,
    (UINT32)SubSp,
    Hit[0],
    Hit[1]
    ));

  Hit[0] = PATCH_STUB_MOV_W0_0;
  Hit[1] = PATCH_STUB_RET;
  SyncInstructionCache (Hit, 8);
  return TRUE;
}

/**
  Walk the PE headers of a loaded image and patch every matching executable
  section.  Also reports a diagnostic if the patch cannot be applied.
**/
STATIC
BOOLEAN
PatchLoadedImage (
  IN EFI_HANDLE  ImageHandle
  )
{
  EFI_STATUS                    Status;
  EFI_LOADED_IMAGE_PROTOCOL     *LoadedImage;
  UINT8                         *Base;
  UINT8                         *Nt;
  UINT16                        NumberOfSections;
  UINT16                        OptionalHeaderSize;
  UINT8                         *Section;
  UINTN                         Index;
  UINT32                        VirtualSize;
  UINT32                        VirtualAddress;
  UINT32                        RawSize;
  UINT32                        Characteristics;
  UINTN                         Length;
  BOOLEAN                       Patched;

  Status = gBS->HandleProtocol (
                  ImageHandle,
                  &gEfiLoadedImageProtocolGuid,
                  (VOID **)&LoadedImage
                  );
  if (EFI_ERROR (Status) || (LoadedImage->ImageBase == NULL)) {
    return FALSE;
  }

  Base = (UINT8 *)LoadedImage->ImageBase;
  if ((*(UINT16 *)Base != 0x5A4D) || (Base[0x3C] == 0)) {
    return FALSE;
  }

  Nt = Base + *(UINT32 *)(Base + 0x3C);
  if (*(UINT32 *)Nt != 0x00004550) {
    return FALSE;
  }

  NumberOfSections     = *(UINT16 *)(Nt + 0x06);
  OptionalHeaderSize   = *(UINT16 *)(Nt + 0x14);
  Section              = Nt + 0x18 + OptionalHeaderSize;
  Patched              = FALSE;

  for (Index = 0; Index < NumberOfSections; Index++, Section += 0x28) {
    Characteristics = *(UINT32 *)(Section + 0x24);
    if ((Characteristics & SEC_EXECUTE) == 0) {
      continue;
    }

    VirtualSize    = *(UINT32 *)(Section + 0x08);
    VirtualAddress = *(UINT32 *)(Section + 0x0C);
    RawSize        = *(UINT32 *)(Section + 0x10);
    Length         = VirtualSize < RawSize ? VirtualSize : RawSize;
    if (Length <= sizeof (UINT32) * 8) {
      continue;
    }

    if (PatchSection (Base + VirtualAddress, Length, TRUE)) {
      Patched = TRUE;
    }
  }

  if (Patched) {
    DEBUG ((DEBUG_ERROR, "[U3:PATCH] image %p neutralised\n", Base));
  }

  return Patched;
}

STATIC
EFI_STATUS
EFIAPI
HookStartImage (
  IN  EFI_HANDLE  ImageHandle,
  OUT UINTN       *ExitDataSize,
  OUT CHAR16      **ExitData OPTIONAL
  )
{
  PatchLoadedImage (ImageHandle);
  return mOriginalStartImage (ImageHandle, ExitDataSize, ExitData);
}

EFI_STATUS
EFIAPI
WinBootPatchEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  mOriginalStartImage = gBS->StartImage;
  if (mOriginalStartImage == NULL) {
    return EFI_NOT_READY;
  }

  gBS->StartImage = HookStartImage;
  DEBUG ((DEBUG_ERROR, "[U3:PATCH] StartImage hooked, boot app patch armed\n"));
  return EFI_SUCCESS;
}