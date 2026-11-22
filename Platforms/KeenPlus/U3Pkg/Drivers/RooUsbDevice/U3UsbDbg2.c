#include <Uefi.h>
#include <IndustryStandard/Acpi65.h>
#include <IndustryStandard/DebugPort2Table.h>
#include <Protocol/AcpiTable.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include "U3UsbDbg2.h"

#pragma pack(1)
typedef struct {
  EFI_ACPI_DEBUG_PORT_2_DESCRIPTION_TABLE Header;
  EFI_ACPI_DBG2_DEBUG_DEVICE_INFORMATION_STRUCT Device;
  EFI_ACPI_6_5_GENERIC_ADDRESS_STRUCTURE Register;
  UINT32 RegisterLength;
  CHAR8 Namespace[2];
} U3_USB_DBG2;
#pragma pack()

STATIC_ASSERT (sizeof (U3_USB_DBG2) == 84, "DBG2 packed length");

EFI_STATUS
U3UsbPublishDbg2 (VOID)
{
  EFI_ACPI_TABLE_PROTOCOL *Acpi;
  EFI_STATUS Status;
  U3_USB_DBG2 Table;
  UINTN Key;
  UINTN Index;
  UINT8 Sum;

  // Caller must establish power, clocks and PHY before OS discovery.
  Status = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&Acpi);
  if (EFI_ERROR (Status)) return Status;

  ZeroMem (&Table, sizeof (Table));
  Table.Header.Header.Signature = SIGNATURE_32 ('D', 'B', 'G', '2');
  Table.Header.Header.Length = sizeof (Table);
  Table.Header.Header.Revision = EFI_ACPI_DEBUG_PORT_2_TABLE_REVISION;
  CopyMem (Table.Header.Header.OemId, "U3    ", 6);
  CopyMem (&Table.Header.Header.OemTableId, "U3USBKD ", 8);
  Table.Header.Header.OemRevision = 1;
  Table.Header.Header.CreatorId = SIGNATURE_32 ('U', '3', ' ', ' ');
  Table.Header.Header.CreatorRevision = 1;
  Table.Header.OffsetDbgDeviceInfo = OFFSET_OF (U3_USB_DBG2, Device);
  Table.Header.NumberDbgDeviceInfo = 1;
  Table.Device.Revision = EFI_ACPI_DBG2_DEBUG_DEVICE_INFORMATION_STRUCT_REVISION;
  Table.Device.Length = sizeof (Table) - OFFSET_OF (U3_USB_DBG2, Device);
  Table.Device.NumberofGenericAddressRegisters = 1;
  Table.Device.NameSpaceStringLength = sizeof (Table.Namespace);
  Table.Device.NameSpaceStringOffset = OFFSET_OF (U3_USB_DBG2, Namespace) - OFFSET_OF (U3_USB_DBG2, Device);
  // Reference transport experiment ID, not an assigned MTK subtype.
  Table.Device.PortType = EFI_ACPI_DBG2_PORT_TYPE_NET;
  Table.Device.PortSubtype = 0x0721;
  Table.Device.BaseAddressRegisterOffset = OFFSET_OF (U3_USB_DBG2, Register) - OFFSET_OF (U3_USB_DBG2, Device);
  Table.Device.AddressSizeOffset = OFFSET_OF (U3_USB_DBG2, RegisterLength) - OFFSET_OF (U3_USB_DBG2, Device);
  Table.Register.AddressSpaceId = EFI_ACPI_6_5_SYSTEM_MEMORY;
  Table.Register.RegisterBitWidth = 32;
  Table.Register.AccessSize = EFI_ACPI_6_5_DWORD;
  Table.Register.Address = 0x11200000;
  Table.RegisterLength = 0x10000;
  Table.Namespace[0] = '.';
  Sum = 0;
  for (Index = 0; Index < sizeof (Table); Index++)
    Sum = (UINT8)(Sum + ((UINT8 *)&Table)[Index]);
  Table.Header.Header.Checksum = (UINT8)(0 - Sum);
  Status = Acpi->InstallAcpiTable (Acpi, &Table, sizeof (Table), &Key);
  DEBUG ((DEBUG_ERROR, "[U3:USB] DBG2 install=%r\n", Status));
  return Status;
}
