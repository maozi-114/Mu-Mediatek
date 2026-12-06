#include <Uefi.h>
#include <IndustryStandard/Acpi65.h>
#include <Guid/Acpi.h>
#include <Protocol/AcpiTable.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include "U3DsdtAml.h"
#ifndef U3_TOUCH_TEST
#define U3_TOUCH_TEST 0
#endif
#if U3_TOUCH_TEST
#include "U3TouchSsdt.h"
#endif

typedef struct {
  EFI_ACPI_6_5_MULTIPLE_APIC_DESCRIPTION_TABLE_HEADER Header;
  EFI_ACPI_6_5_GIC_STRUCTURE Cpu[8];
  EFI_ACPI_6_5_GIC_DISTRIBUTOR_STRUCTURE Distributor;
  EFI_ACPI_6_5_GICR_STRUCTURE Redistributor;
} U3_MADT;

STATIC_ASSERT (sizeof (EFI_ACPI_6_5_GIC_STRUCTURE) == 80, "MADT GICC size");
STATIC_ASSERT (sizeof (EFI_ACPI_6_5_GIC_DISTRIBUTOR_STRUCTURE) == 24, "MADT GICD size");
STATIC_ASSERT (sizeof (EFI_ACPI_6_5_GICR_STRUCTURE) == 16, "MADT GICR size");
STATIC_ASSERT (sizeof (U3_MADT) == 724, "U3 MADT packed size");
STATIC_ASSERT (sizeof (EFI_ACPI_6_5_GENERIC_TIMER_DESCRIPTION_TABLE) == 104, "GTDT size");
STATIC_ASSERT (sizeof (EFI_ACPI_6_5_FIXED_ACPI_DESCRIPTION_TABLE) == 276, "ACPI 6.5 FADT size");
STATIC_ASSERT (OFFSET_OF (EFI_ACPI_6_5_FIXED_ACPI_DESCRIPTION_TABLE, ArmBootArch) == 129, "FADT ARM flags offset");
STATIC_ASSERT (OFFSET_OF (EFI_ACPI_6_5_FIXED_ACPI_DESCRIPTION_TABLE, XDsdt) == 140, "FADT X_DSDT offset");

STATIC VOID
InitHeader (EFI_ACPI_DESCRIPTION_HEADER *Header, UINT32 Signature, UINT32 Length, UINT8 Revision)
{
  Header->Signature = Signature;
  Header->Length = Length;
  Header->Revision = Revision;
  CopyMem (Header->OemId, "U3    ", 6);
  CopyMem (&Header->OemTableId, "U3MIN   ", 8);
  Header->OemRevision = 1;
  Header->CreatorId = SIGNATURE_32 ('U', '3', ' ', ' ');
  Header->CreatorRevision = 1;
}

STATIC EFI_STATUS
Install (EFI_ACPI_TABLE_PROTOCOL *Protocol, EFI_ACPI_DESCRIPTION_HEADER *Header, UINTN *Key)
{
  UINT8 Sum;
  UINTN Index;
  EFI_STATUS Status;
  Header->Checksum = 0;
  Sum = 0;
  for (Index = 0; Index < Header->Length; Index++) {
    Sum = (UINT8)(Sum + ((UINT8 *)Header)[Index]);
  }
  Header->Checksum = (UINT8)(0 - Sum);
  Status = Protocol->InstallAcpiTable (Protocol, Header, Header->Length, Key);
  DEBUG ((DEBUG_ERROR, "[U3:ACPI-DYN] %.4a length=%u status=%r\n", (CHAR8 *)&Header->Signature, Header->Length, Status));
  return Status;
}

EFI_STATUS EFIAPI
U3AcpiEntry (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status;
  EFI_ACPI_TABLE_PROTOCOL *Protocol;
  EFI_ACPI_DESCRIPTION_HEADER *Dsdt;
  EFI_ACPI_6_5_FIXED_ACPI_DESCRIPTION_TABLE *Fadt;
  EFI_ACPI_6_5_GENERIC_TIMER_DESCRIPTION_TABLE *Gtdt;
  U3_MADT *Madt;
  UINTN Keys[5];
  UINTN Count;
  UINTN Index;
  VOID *Rsdp;

  Status = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&Protocol);
  if (EFI_ERROR (Status)) return Status;
  Dsdt = AllocateCopyPool (sizeof (mDsdtAml), mDsdtAml);
  Fadt = AllocateZeroPool (sizeof (*Fadt));
  Madt = AllocateZeroPool (sizeof (*Madt));
  Gtdt = AllocateZeroPool (sizeof (*Gtdt));
  if ((Dsdt == NULL) || (Fadt == NULL) || (Madt == NULL) || (Gtdt == NULL)) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }
  // AcpiTableDxe copies the DSDT, then patches both FADT pointers to that
  // copy when the FADT is installed. Never retain a pointer to our input.
  if ((sizeof (mDsdtAml) < sizeof (*Dsdt)) ||
      (Dsdt->Signature != EFI_ACPI_6_5_DIFFERENTIATED_SYSTEM_DESCRIPTION_TABLE_SIGNATURE) ||
      (Dsdt->Length != sizeof (mDsdtAml))) {
    Status = EFI_COMPROMISED_DATA;
    goto Done;
  }
  {
    UINT8 Sum = 0;
    for (Index = 0; Index < sizeof (mDsdtAml); Index++) {
      Sum = (UINT8)(Sum + ((UINT8 *)Dsdt)[Index]);
    }
    if (Sum != 0) {
      Status = EFI_COMPROMISED_DATA;
      goto Done;
    }
  }
  InitHeader (&Fadt->Header, EFI_ACPI_6_5_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE, sizeof (*Fadt), EFI_ACPI_6_5_FIXED_ACPI_DESCRIPTION_TABLE_REVISION);
  Fadt->MinorVersion = EFI_ACPI_6_5_FIXED_ACPI_DESCRIPTION_TABLE_MINOR_REVISION;
  // This ACPI interface exposes no legacy fixed ACPI register blocks.
  Fadt->Flags = EFI_ACPI_6_5_HW_REDUCED_ACPI;
  Fadt->ArmBootArch = EFI_ACPI_6_5_ARM_PSCI_COMPLIANT;
  InitHeader (&Madt->Header.Header, EFI_ACPI_6_5_MULTIPLE_APIC_DESCRIPTION_TABLE_SIGNATURE, sizeof (*Madt), EFI_ACPI_6_5_MULTIPLE_APIC_DESCRIPTION_TABLE_REVISION);
  for (Index = 0; Index < 8; Index++) {
    Madt->Cpu[Index].Type = EFI_ACPI_6_5_GIC;
    Madt->Cpu[Index].Length = sizeof (Madt->Cpu[Index]);
    Madt->Cpu[Index].CPUInterfaceNumber = (UINT32)Index;
    Madt->Cpu[Index].AcpiProcessorUid = (UINT32)Index;
    Madt->Cpu[Index].Flags = EFI_ACPI_6_5_GIC_ENABLED;
    // U3 FDT /pmu: <1 7 8> = PPI7/INTID23, level-low.
    // /interrupt-controller@0c000000: <1 9 4> = PPI9/INTID25,
    // level-high. MADT PMU/maintenance mode bits stay clear for level.
    Madt->Cpu[Index].PerformanceInterruptGsiv = 23;
    Madt->Cpu[Index].VGICMaintenanceInterrupt = 25;
    // PSCI is described by FADT: no parking protocol or parked address.
    // GICv3 uses system registers; do not invent GICC/GICH/GICV MMIO.
    // GICRBaseAddress stays zero: the separate discovery range below
    // lets the OS associate each GICR_TYPER affinity with this MPIDR.
    Madt->Cpu[Index].MPIDR = ((Index / 4) << 8) | (Index % 4);
    DEBUG ((DEBUG_ERROR, "[U3:ACPI-GIC] uid=%u mpidr=%lx flags=%x pmu=%u maint=%u gicr=%lx\n",
            Madt->Cpu[Index].AcpiProcessorUid, Madt->Cpu[Index].MPIDR,
            Madt->Cpu[Index].Flags, Madt->Cpu[Index].PerformanceInterruptGsiv,
            Madt->Cpu[Index].VGICMaintenanceInterrupt, Madt->Cpu[Index].GICRBaseAddress));
  }
  Madt->Distributor.Type = EFI_ACPI_6_5_GICD;
  Madt->Distributor.Length = sizeof (Madt->Distributor);
  Madt->Distributor.PhysicalBaseAddress = 0x0c000000;
  Madt->Distributor.GicVersion = EFI_ACPI_6_5_GIC_V3;
  Madt->Redistributor.Type = EFI_ACPI_6_5_GICR;
  Madt->Redistributor.Length = sizeof (Madt->Redistributor);
  Madt->Redistributor.DiscoveryRangeBaseAddress = 0x0c100000;
  Madt->Redistributor.DiscoveryRangeLength = 0x200000;
  InitHeader (&Gtdt->Header, EFI_ACPI_6_5_GENERIC_TIMER_DESCRIPTION_TABLE_SIGNATURE, sizeof (*Gtdt), EFI_ACPI_6_5_GENERIC_TIMER_DESCRIPTION_TABLE_REVISION);
  Gtdt->CntControlBasePhysicalAddress = MAX_UINT64;
  Gtdt->CntReadBasePhysicalAddress = MAX_UINT64;
  Gtdt->SecurePL1TimerGSIV = 29;
  Gtdt->NonSecurePL1TimerGSIV = 30;
  Gtdt->VirtualTimerGSIV = 27;
  Gtdt->NonSecurePL2TimerGSIV = 26;
  // GTDT bit 0 clear = level, bit 1 set = active low.
  Gtdt->SecurePL1TimerFlags = EFI_ACPI_6_5_GTDT_TIMER_FLAG_TIMER_INTERRUPT_POLARITY;
  Gtdt->NonSecurePL1TimerFlags = EFI_ACPI_6_5_GTDT_TIMER_FLAG_TIMER_INTERRUPT_POLARITY;
  Gtdt->VirtualTimerFlags = EFI_ACPI_6_5_GTDT_TIMER_FLAG_TIMER_INTERRUPT_POLARITY;
  Gtdt->NonSecurePL2TimerFlags = EFI_ACPI_6_5_GTDT_TIMER_FLAG_TIMER_INTERRUPT_POLARITY;
  Count = 0;
  Status = Install (Protocol, Dsdt, &Keys[Count]);
  if (EFI_ERROR (Status)) goto Done;
  Count++;
  Status = Install (Protocol, &Fadt->Header, &Keys[Count]);
  if (EFI_ERROR (Status)) goto Rollback;
  Count++;
  Status = Install (Protocol, &Madt->Header.Header, &Keys[Count]);
  if (EFI_ERROR (Status)) goto Rollback;
  Count++;
  Status = Install (Protocol, &Gtdt->Header, &Keys[Count]);
  if (EFI_ERROR (Status)) goto Rollback;
  Count++;
#if U3_TOUCH_TEST
  Status = Protocol->InstallAcpiTable (Protocol, (VOID *)mU3TouchSsdt,
                                       sizeof (mU3TouchSsdt), &Keys[Count]);
  DEBUG ((DEBUG_ERROR, "[U3:TOUCH] test SSDT status=%r\n", Status));
  if (EFI_ERROR (Status)) goto Rollback;
  Count++;
#endif
  Rsdp = NULL;
  Status = EfiGetSystemConfigurationTable (&gEfiAcpi20TableGuid, &Rsdp);
  DEBUG ((DEBUG_ERROR, "[U3:ACPI-DYN] Locate ACPI 2.0 status=%r RSDP=%p\n", Status, Rsdp));
  if (EFI_ERROR (Status) || (Rsdp == NULL)) {
    if (!EFI_ERROR (Status)) Status = EFI_NOT_FOUND;
    goto Rollback;
  }
  goto Done;
Rollback:
  while (Count > 0) {
    Protocol->UninstallAcpiTable (Protocol, Keys[--Count]);
  }
Done:
  if (Dsdt != NULL) FreePool (Dsdt);
  if (Fadt != NULL) FreePool (Fadt);
  if (Madt != NULL) FreePool (Madt);
  if (Gtdt != NULL) FreePool (Gtdt);
  return Status;
}
