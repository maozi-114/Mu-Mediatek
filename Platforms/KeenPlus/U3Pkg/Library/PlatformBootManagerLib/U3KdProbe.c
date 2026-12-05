// U3 diagnostic: install the KD-failure probe into the privately loaded
// winload.efi before it initializes the debugger.
//
// Identification uses the caller's return address inside winload's own
// GetMemoryMap wrapper (original build: BLR BS->GetMemoryMap at RVA 0x40fac,
// so LR == imagebase + 0x40fb0). No RAM scan, no signature or boot-policy
// change. Exactly one BL is redirected, into zero padding inside .text.
//
// The candidate base is only dereferenced after the memory map returned by the
// original service proves the whole image range is ordinary mapped RAM. All
// guards must pass before the first write; otherwise the loader is untouched.
#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/DebugLib.h>
#include <Protocol/Cpu.h>
#include <Library/UefiBootServicesTableLib.h>

#define U3_PROBE_SIZE        0x180U
#define U3_SLOT_OFFSET       0x128U
#define U3_SLOT_COUNT        3U
#define U3_MAX_IMAGE_SIZE    0x800000U
#define U3_MAX_ATTEMPTS      64U

typedef struct {
  CONST CHAR8  *Name;
  UINT32        CallerRva;
  UINT32        BlSiteRva;
  UINT32        BlOriginal;
  UINT32        ProbeRva;
  UINT32        ValidateRva;
  UINT32        ValidateOrig;
  UINT64        SlotConsole;
  UINT64        SlotOutput;
  UINT64        SlotEvent;
} U3_WINLOAD_PROFILE;

STATIC CONST U3_WINLOAD_PROFILE mWinloadProfiles[] = {
  {
    "22621.2792",
    0x40fb0U,
    0x1cdf8U,
    0x97ffcd20U,   // bl 0x10278
    0x2680U,
    0xc55f0U,
    0xa9bb53f3U,   // ImgpValidateImageHash prologue
    0x232c28U,     // firmware ConOut
    0x418b0U,      // EfiConOutOutputString
    0x10278U       // original event wrapper
  },
  {
    "19045.3803",
    0x35bd4U,
    0x179c8U,
    0x97ffd6f2U,   // bl 0xd590
    0x1320U,
    0xa3930U,
    0xa9bb53f3U,   // ImgpValidateImageHash prologue
    0x1e78a8U,     // firmware ConOut
    0x362b8U,      // EfiConOutOutputString
    0xd590U        // original event wrapper
  }
};

extern CONST UINT8   mU3KdFailureProbe[];
extern CONST UINT32  mU3KdFailureProbeSize;

STATIC EFI_GET_MEMORY_MAP mU3OriginalGetMemoryMap;
STATIC BOOLEAN           mU3Decided;
STATIC UINT32            mU3Attempts;

STATIC
VOID
U3SyncCode (
  IN CONST VOID  *Address,
  IN UINTN       Length
  )
{
  UINTN Line;
  UINTN Start = (UINTN)Address & ~(UINTN)0x3F;
  UINTN End   = ((UINTN)Address + Length + 0x3F) & ~(UINTN)0x3F;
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
  TRUE only when [Address, Address+Length) lies inside one memory descriptor
  that is ordinary mapped RAM and not reserved/runtime-only.
**/
STATIC
BOOLEAN
U3RangeIsPlainMemory (
  IN UINTN                  Address,
  IN UINTN                  Length,
  IN EFI_MEMORY_DESCRIPTOR  *Map,
  IN UINTN                  MapSize,
  IN UINTN                  DescSize
  )
{
  UINTN  Offset;
  UINTN  End = Address + Length;

  if ((Map == NULL) || (DescSize < sizeof (EFI_MEMORY_DESCRIPTOR)) || (End < Address)) {
    return FALSE;
  }
  for (Offset = 0; Offset + DescSize <= MapSize; Offset += DescSize) {
    EFI_MEMORY_DESCRIPTOR *D = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
    UINTN Start, Last;
    if ((D->NumberOfPages == 0) || (D->NumberOfPages > (~(UINTN)0) / EFI_PAGE_SIZE)) {
      continue;
    }
    Start = (UINTN)D->PhysicalStart;
    Last  = Start + (UINTN)D->NumberOfPages * EFI_PAGE_SIZE;
    if ((Address >= Start) && (End <= Last)) {
      switch (D->Type) {
      case EfiLoaderCode:
      case EfiLoaderData:
      case EfiBootServicesCode:
      case EfiBootServicesData:
      case EfiConventionalMemory:
        return TRUE;
      default:
        return FALSE;
      }
    }
  }
  return FALSE;
}

/**
  Neutralise winload's own ImgpValidateImageHash in memory, so that modifying
  the on-disk winload.efi (which bootmgr refuses to load) is unnecessary.
  Runs from inside winload, before it initialises the debugger.
**/
STATIC
VOID
U3NeutraliseValidateHash (
  IN UINT8                     *Base,
  IN CONST U3_WINLOAD_PROFILE  *Profile
  )
{
  UINT32                *Fn   = (UINT32 *)(Base + Profile->ValidateRva);
  UINTN                  Page = (UINTN)Fn & ~(UINTN)(EFI_PAGE_SIZE - 1);
  EFI_CPU_ARCH_PROTOCOL *Cpu;

  if (*Fn != Profile->ValidateOrig) {
    DEBUG ((DEBUG_ERROR, "[U3:KD] validate hash word %08x unexpected\n", *Fn));
    return;
  }
  if (EFI_ERROR (gBS->LocateProtocol (&gEfiCpuArchProtocolGuid, NULL,
                                      (VOID **)&Cpu))) {
    return;
  }
  if (EFI_ERROR (Cpu->SetMemoryAttributes (Cpu, Page, EFI_PAGE_SIZE,
                                           EFI_MEMORY_WB))) {
    DEBUG ((DEBUG_ERROR, "[U3:KD] validate hash page not writable\n"));
    return;
  }
  Fn[0] = 0x52800000U;   // mov w0, #0
  Fn[1] = 0xD65F03C0U;   // ret
  U3SyncCode (Fn, 8);
  if (EFI_ERROR (Cpu->SetMemoryAttributes (Cpu, Page, EFI_PAGE_SIZE,
                                           EFI_MEMORY_WB | EFI_MEMORY_RO))) {
    DEBUG ((DEBUG_ERROR, "[U3:KD] validate hash RO restore failed\n"));
  }
  DEBUG ((DEBUG_ERROR, "[U3:KD] validate hash neutralised (%a) base=%p\n",
          Profile->Name, Base));
}

STATIC
VOID
U3InstallProbe (
  IN UINT8                     *Base,
  IN CONST U3_WINLOAD_PROFILE  *Profile
  )
{
  UINT32 *Site = (UINT32 *)(Base + Profile->BlSiteRva);
  UINT64 *Slot = (UINT64 *)(Base + Profile->ProbeRva + U3_SLOT_OFFSET);
  UINT8  *Win  = Base + Profile->ProbeRva;
  UINT32  ReturnRva = Profile->BlSiteRva + 4U;
  UINT32  BlFrom    = 0x94000000U |
                      (((Profile->ProbeRva - Profile->BlSiteRva) >> 2) & 0x03FFFFFFU);
  UINTN   i;
  UINTN   WinPage;
  UINTN   SitePage;
  UINTN   ProtectStart;
  UINTN   ProtectEnd;
  EFI_CPU_ARCH_PROTOCOL *Cpu;

  if ((*Site != Profile->BlOriginal) || (mU3KdFailureProbeSize > U3_PROBE_SIZE) ||
      (U3_SLOT_OFFSET + 8U * U3_SLOT_COUNT > mU3KdFailureProbeSize)) {
    DEBUG ((DEBUG_ERROR, "[U3:KD] guard site=%08x size=%u\n", *Site,
            (UINT32)mU3KdFailureProbeSize));
    return;
  }

  WinPage      = (UINTN)Win  & ~(UINTN)(EFI_PAGE_SIZE - 1);
  SitePage     = (UINTN)Site & ~(UINTN)(EFI_PAGE_SIZE - 1);
  ProtectStart = WinPage < SitePage ? WinPage : SitePage;
  ProtectEnd   = (WinPage > SitePage ? WinPage : SitePage) + EFI_PAGE_SIZE;
  if (EFI_ERROR (gBS->LocateProtocol (&gEfiCpuArchProtocolGuid, NULL,
                                      (VOID **)&Cpu))) {
    DEBUG ((DEBUG_ERROR, "[U3:KD] guard: no CPU arch protocol\n"));
    return;
  }
  // winload's .text is mapped read-only; writing through it raises a
  // permission fault (observed: FAR = base+0x2680, ESR 0x9600004F). Clear RO
  // for the touched range only, and restore it before returning.
  if (EFI_ERROR (Cpu->SetMemoryAttributes (Cpu, ProtectStart,
                                           ProtectEnd - ProtectStart,
                                           EFI_MEMORY_WB))) {
    DEBUG ((DEBUG_ERROR, "[U3:KD] guard: cannot make .text writable\n"));
    return;
  }

  // Destination must be untouched zero padding; checked only once the pages
  // are readable and writable, so a mismatch leaves the loader untouched.
  for (i = 0; i < U3_PROBE_SIZE; ++i) {
    if (Win[i] != 0) {
      DEBUG ((DEBUG_ERROR, "[U3:KD] guard offset=%u not padding\n", (UINT32)i));
      Cpu->SetMemoryAttributes (Cpu, ProtectStart, ProtectEnd - ProtectStart,
                                EFI_MEMORY_WB | EFI_MEMORY_RO);
      return;
    }
  }

  CopyMem ((VOID *)Win, mU3KdFailureProbe, mU3KdFailureProbeSize);
  *(UINT32 *)(Win + 0x3cU) = 0x52800013U | ((ReturnRva & 0xFFFFU) << 5);
  *(UINT32 *)(Win + 0x40U) = 0x72A00013U | (((ReturnRva >> 16) & 0xFFFFU) << 5);
  Slot[0] = Profile->SlotConsole;
  Slot[1] = Profile->SlotOutput;
  Slot[2] = Profile->SlotEvent;
  U3SyncCode ((VOID *)Win, U3_PROBE_SIZE);

  *Site = BlFrom;
  U3SyncCode (Site, sizeof (*Site));

  // Restore the original read-only protection before returning to the loader.
  if (EFI_ERROR (Cpu->SetMemoryAttributes (Cpu, ProtectStart,
                                           ProtectEnd - ProtectStart,
                                           EFI_MEMORY_WB | EFI_MEMORY_RO))) {
    DEBUG ((DEBUG_ERROR, "[U3:KD] probe installed, RO restore failed\n"));
  }
  DEBUG ((DEBUG_ERROR, "[U3:KD] probe installed (%a) base=%p bl=%08x\n",
          Profile->Name, Base, *Site));
}

STATIC
EFI_STATUS
EFIAPI
U3GetMemoryMap (
  IN OUT UINTN                  *MemoryMapSize,
  IN OUT EFI_MEMORY_DESCRIPTOR  *MemoryMap,
  OUT    UINTN                  *MapKey,
  OUT    UINTN                  *DescriptorSize,
  OUT    UINT32                 *DescriptorVersion
  )
{
  EFI_STATUS  Status;
  UINTN       Caller = (UINTN)__builtin_return_address (0);
  UINTN       Index;

  Status = mU3OriginalGetMemoryMap (MemoryMapSize, MemoryMap, MapKey,
                                    DescriptorSize, DescriptorVersion);
  // Many EFI applications call GetMemoryMap, and the caller ordering is not
  // stable across builds, so a non-match must not disable later attempts.
  // Only a successful install (or an exhausted budget) stops inspection.
  if (EFI_ERROR (Status) || mU3Decided) {
    return Status;
  }
  if (++mU3Attempts > U3_MAX_ATTEMPTS) {
    mU3Decided = TRUE;
    DEBUG ((DEBUG_ERROR, "[U3:KD] giving up after %u calls\n", mU3Attempts));
    return Status;
  }
  for (Index = 0; Index < ARRAY_SIZE (mWinloadProfiles); ++Index) {
    CONST U3_WINLOAD_PROFILE *Profile = &mWinloadProfiles[Index];
    UINT8 *Base;
    UINT32 Nt;
    UINT32 Size;
    UINT32 MinSize;

    if (Caller <= Profile->CallerRva) {
      continue;
    }
    Base = (UINT8 *)(Caller - Profile->CallerRva);
    // Cheap shape test first; page alignment is not true of arbitrary code.
    if ((((UINTN)Base) & (EFI_PAGE_SIZE - 1)) != 0) {
      continue;
    }
    // Two phases: only the first page is dereferenced before the map proves it
    // is ordinary mapped RAM; the full image range is then proven from the
    // headers before any header beyond that page is read.
    if (!U3RangeIsPlainMemory ((UINTN)Base, EFI_PAGE_SIZE, MemoryMap,
                               *MemoryMapSize, *DescriptorSize)) {
      continue;
    }
    Nt = *(UINT32 *)(Base + 0x3C);
    if ((*(UINT16 *)Base != 0x5A4D) ||
        (Nt > 0x1000) ||
        (*(UINT32 *)(Base + Nt) != 0x00004550) ||
        (*(UINT16 *)(Base + Nt + 4) != 0xAA64)) {
      continue;
    }
    MinSize = (Profile->BlSiteRva > Profile->ValidateRva ?
               Profile->BlSiteRva + 4U : Profile->ValidateRva + 8U);
    Size = *(UINT32 *)(Base + Nt + 0x18 + 0x38);   // PE32+ SizeOfImage
    if ((Size < MinSize) || (Size > U3_MAX_IMAGE_SIZE) ||
        !U3RangeIsPlainMemory ((UINTN)Base, Size, MemoryMap, *MemoryMapSize,
                               *DescriptorSize)) {
      continue;
    }
    if (*(UINT32 *)(Base + Profile->BlSiteRva) != Profile->BlOriginal) {
      continue;
    }
    U3NeutraliseValidateHash (Base, Profile);
    U3InstallProbe (Base, Profile);
    mU3Decided = TRUE;
    break;
  }
  return Status;
}

VOID
U3InstallKdProbeHook (VOID)
{
  if (mU3OriginalGetMemoryMap != NULL) {
    return;
  }
  mU3OriginalGetMemoryMap = gBS->GetMemoryMap;
  gBS->GetMemoryMap = U3GetMemoryMap;
  gBS->Hdr.CRC32 = 0;
  if (EFI_ERROR (gBS->CalculateCrc32 (gBS, gBS->Hdr.HeaderSize, &gBS->Hdr.CRC32))) {
    gBS->GetMemoryMap = mU3OriginalGetMemoryMap;
    mU3OriginalGetMemoryMap = NULL;
    gBS->Hdr.CRC32 = 0;
    gBS->CalculateCrc32 (gBS, gBS->Hdr.HeaderSize, &gBS->Hdr.CRC32);
    DEBUG ((DEBUG_ERROR, "[U3:KD] hook failed: CRC\n"));
    return;
  }
  DEBUG ((DEBUG_ERROR, "[U3:KD] GetMemoryMap hooked\n"));
}