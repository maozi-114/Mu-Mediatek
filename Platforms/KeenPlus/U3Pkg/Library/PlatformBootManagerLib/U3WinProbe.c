// U3-only firmware inventory. SD media inspection is implemented by U3SdFileProbe.
#include <Uefi.h>
#include <Guid/Acpi.h>
#include <Guid/SmBios.h>
#include <Protocol/Smbios.h>
#include <Library/DebugLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>

VOID U3AcpiProbe (VOID);
VOID U3SdFileProbe (VOID);

VOID EFIAPI U3WinProbe (VOID)
{
  STATIC EFI_GUID Acpi2 = EFI_ACPI_20_TABLE_GUID, Acpi1 = ACPI_10_TABLE_GUID;
  STATIC EFI_GUID Smbios3 = SMBIOS3_TABLE_GUID, Smbios2 = SMBIOS_TABLE_GUID;
  STATIC EFI_GUID SmbiosProtocol = EFI_SMBIOS_PROTOCOL_GUID;
  EFI_GUID *Guids[] = { &Acpi2, &Acpi1, &Smbios3, &Smbios2 };
  CONST CHAR8 *Names[] = { "ACPI2", "ACPI1", "SMBIOS3", "SMBIOS2" };
  EFI_STATUS Status;
  VOID *Interface = NULL;
  UINTN Index, I;
  BOOLEAN Found;
  for (I = 0; I < ARRAY_SIZE (Guids); I++) {
    Found = FALSE;
    for (Index = 0; Index < gST->NumberOfTableEntries; Index++) {
      if (CompareGuid (Guids[I], &gST->ConfigurationTable[Index].VendorGuid)) {
        Found = TRUE;
        DEBUG ((DEBUG_WARN, "[U3:WIN] config %a present table=%p\n", Names[I], gST->ConfigurationTable[Index].VendorTable));
      }
    }
    if (!Found) DEBUG ((DEBUG_WARN, "[U3:WIN] config %a absent\n", Names[I]));
  }
  Status = gBS->LocateProtocol (&SmbiosProtocol, NULL, &Interface);
  DEBUG ((DEBUG_WARN, "[U3:WIN] Locate SMBIOS protocol=%r interface=%p\n", Status, Interface));
  U3SdFileProbe ();
  U3AcpiProbe ();
}
