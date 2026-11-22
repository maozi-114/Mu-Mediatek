// U3-only, bounded, read-only ACPI inventory. All addresses are physical.
#include <Uefi.h>
#include <Guid/Acpi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define U3_MAX_TABLE 65536U
#define U3_MAX_MAP   (1024U * 1024U)

typedef struct {
  EFI_MEMORY_DESCRIPTOR *Map;
  UINTN Size;
  UINTN Stride;
} U3_MAP;

STATIC BOOLEAN
U3Readable (U3_MAP *Map, UINT64 Address, UINTN Length)
{
  UINTN Offset;
  EFI_MEMORY_DESCRIPTOR D;
  UINT64 End, Bytes;
  if (Address == 0 || Length == 0 || Address > MAX_UINTN ||
      (UINT64)Length - 1 > MAX_UINTN - Address) return FALSE;
  End = Address + Length - 1;
  for (Offset = 0; Offset <= Map->Size && Map->Size - Offset >= sizeof (D); Offset += Map->Stride) {
    CopyMem (&D, (UINT8 *)Map->Map + Offset, sizeof (D));
    switch (D.Type) {
      case EfiLoaderCode: case EfiLoaderData:
      case EfiBootServicesCode: case EfiBootServicesData:
      case EfiRuntimeServicesCode: case EfiRuntimeServicesData:
      case EfiConventionalMemory: case EfiACPIReclaimMemory: case EfiACPIMemoryNVS:
        break;
      default: continue;
    }
    if ((D.Attribute & EFI_MEMORY_RP) != 0 || D.NumberOfPages == 0 ||
        D.NumberOfPages > (MAX_UINT64 >> EFI_PAGE_SHIFT)) continue;
    Bytes = D.NumberOfPages << EFI_PAGE_SHIFT;
    if (D.PhysicalStart > MAX_UINT64 - (Bytes - 1)) continue;
    if (Address >= D.PhysicalStart && End <= D.PhysicalStart + Bytes - 1) return TRUE;
  }
  return FALSE;
}

STATIC UINT8
U3Sum (CONST UINT8 *P, UINTN Length)
{
  UINT8 Sum = 0;
  while (Length-- != 0) Sum = (UINT8)(Sum + *P++);
  return Sum;
}

STATIC UINT32
U3U32 (CONST VOID *P)
{
  UINT32 V;
  CopyMem (&V, P, sizeof (V));
  return V;
}

STATIC UINT64
U3U64 (CONST VOID *P)
{
  UINT64 V;
  CopyMem (&V, P, sizeof (V));
  return V;
}

STATIC BOOLEAN
U3Table (U3_MAP *Map, UINT64 Address, CONST CHAR8 *Expected, UINT32 *Length)
{
  CONST UINT8 *P;
  CHAR8 Sig[5], Oem[7];
  UINT32 Len;
  UINT8 Sum;
  if (!U3Readable (Map, Address, 36)) {
    DEBUG ((DEBUG_WARN, "[U3:ACPI] table %Lx unreadable\n", Address));
    return FALSE;
  }
  P = (CONST UINT8 *)(UINTN)Address;
  Len = U3U32 (P + 4);
  CopyMem (Sig, P, 4); Sig[4] = 0;
  CopyMem (Oem, P + 10, 6); Oem[6] = 0;
  if (Len < 36 || Len > U3_MAX_TABLE || !U3Readable (Map, Address, Len)) {
    DEBUG ((DEBUG_WARN, "[U3:ACPI] %.4a base=%Lx len=%u invalid\n", Sig, Address, Len));
    return FALSE;
  }
  Sum = U3Sum (P, Len);
  DEBUG ((DEBUG_WARN, "[U3:ACPI] %.4a base=%Lx len=%u oem=%.6a rev=%u sum=%02x\n", Sig, Address, Len, Oem, P[8], Sum));
  if (Sum != 0 || (Expected != NULL && CompareMem (P, Expected, 4) != 0)) return FALSE;
  *Length = Len;
  return TRUE;
}

VOID
U3AcpiProbe (VOID)
{
  EFI_STATUS Status;
  UINTN Size, Capacity, Key, Stride, I, Attempt;
  UINT32 Version, Len, RootLen, Count, Width;
  U3_MAP Map = { NULL, 0, 0 };
  UINT64 Rsdp = 0, Root, Entry, Dsdt;
  CONST UINT8 *P, *R;
  BOOLEAN Facp = FALSE, Apic = FALSE, Gtdt = FALSE, DsdtPresent = FALSE;
  BOOLEAN IsXsdt;

  for (I = 0; I < gST->NumberOfTableEntries; I++) {
    EFI_GUID Guid = EFI_ACPI_20_TABLE_GUID;
    if (CompareGuid (&Guid, &gST->ConfigurationTable[I].VendorGuid)) {
      Rsdp = (UINTN)gST->ConfigurationTable[I].VendorTable;
      break;
    }
  }
  if (Rsdp == 0) {
    EFI_GUID Guid = ACPI_10_TABLE_GUID;
    for (I = 0; I < gST->NumberOfTableEntries; I++) {
      if (CompareGuid (&Guid, &gST->ConfigurationTable[I].VendorGuid)) {
        Rsdp = (UINTN)gST->ConfigurationTable[I].VendorTable;
        break;
      }
    }
  }
  Size = 0; Stride = 0;
  Status = gBS->GetMemoryMap (&Size, NULL, &Key, &Stride, &Version);
  if (Status != EFI_BUFFER_TOO_SMALL || Stride < sizeof (EFI_MEMORY_DESCRIPTOR) || Size > U3_MAX_MAP - 4096) goto MapFail;
  Capacity = Size + 4096;
  for (Attempt = 0; Attempt < 3; Attempt++) {
    Map.Map = AllocatePool (Capacity);
    if (Map.Map == NULL) goto MapFail;
    Size = Capacity;
    Status = gBS->GetMemoryMap (&Size, Map.Map, &Key, &Stride, &Version);
    if (!EFI_ERROR (Status) && Stride >= sizeof (EFI_MEMORY_DESCRIPTOR) && Size <= Capacity) break;
    FreePool (Map.Map); Map.Map = NULL;
    if (Status != EFI_BUFFER_TOO_SMALL || Size > U3_MAX_MAP - 4096) goto MapFail;
    Capacity = Size + 4096;
  }
  if (Map.Map == NULL) goto MapFail;
  Map.Size = Size; Map.Stride = Stride;
  if (!U3Readable (&Map, Rsdp, 20)) goto BadRsdp;
  P = (CONST UINT8 *)(UINTN)Rsdp;
  if (CompareMem (P, "RSD PTR ", 8) != 0 || U3Sum (P, 20) != 0) goto BadRsdp;
  IsXsdt = FALSE; Root = U3U32 (P + 16);
  if (P[15] >= 2) {
    if (!U3Readable (&Map, Rsdp, 36)) goto BadRsdp;
    Len = U3U32 (P + 20);
    if (Len < 36 || Len > 4096 || !U3Readable (&Map, Rsdp, Len) || U3Sum (P, Len) != 0) goto BadRsdp;
    Root = U3U64 (P + 24); IsXsdt = TRUE;
  }
  Width = IsXsdt ? 8 : 4;
  if (!U3Table (&Map, Root, IsXsdt ? "XSDT" : "RSDT", &RootLen) ||
      (RootLen - 36) % Width != 0 || (RootLen - 36) / Width > 128) {
    DEBUG ((DEBUG_WARN, "[U3:ACPI] root invalid\n"));
    goto Summary;
  }
  Count = (RootLen - 36) / Width;
  DEBUG ((DEBUG_WARN, "[U3:ACPI] %a n=%u\n", IsXsdt ? "XSDT" : "RSDT", Count));
  R = (CONST UINT8 *)(UINTN)Root;
  for (I = 0; I < Count; I++) {
    Entry = IsXsdt ? U3U64 (R + 36 + I * Width) : U3U32 (R + 36 + I * Width);
    if (Entry == 0) { DEBUG ((DEBUG_WARN, "[U3:ACPI] entry %u null\n", (UINT32)I)); continue; }
    if (!U3Table (&Map, Entry, NULL, &Len)) continue;
    P = (CONST UINT8 *)(UINTN)Entry;
    if (CompareMem (P, "APIC", 4) == 0) Apic = TRUE;
    if (CompareMem (P, "GTDT", 4) == 0) Gtdt = TRUE;
    if (CompareMem (P, "FACP", 4) != 0) continue;
    Facp = TRUE;
    Dsdt = Len >= 44 ? U3U32 (P + 40) : 0;
    if (Len >= 148 && U3U64 (P + 140) != 0) Dsdt = U3U64 (P + 140);
    if (U3Table (&Map, Dsdt, "DSDT", &Len)) DsdtPresent = TRUE;
  }
  goto Summary;
BadRsdp:
  DEBUG ((DEBUG_WARN, "[U3:ACPI] RSDP invalid or unreadable base=%Lx\n", Rsdp));
Summary:
  DEBUG ((DEBUG_WARN, "[U3:ACPI] valid FACP=%u APIC=%u GTDT=%u DSDT=%u\n", Facp, Apic, Gtdt, DsdtPresent));
  FreePool (Map.Map);
  return;
MapFail:
  DEBUG ((DEBUG_WARN, "[U3:ACPI] memory map unavailable status=%r\n", Status));
}
