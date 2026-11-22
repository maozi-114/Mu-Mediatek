#include <Uefi.h>
#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>

// U3-only diagnostic wrapper. No allocation, boot-service calls or register
// writes after successful ExitBootServices, except bounded UART transmit.
STATIC EFI_EXIT_BOOT_SERVICES mOriginalExitBootServices;

STATIC VOID
HandoffText (CONST CHAR8 *Text)
{
  UINTN Poll;
  while (*Text != '\0') {
    for (Poll = 0; Poll < 100000; ++Poll) {
      if ((MmioRead32 (0x11002014) & 0x20) != 0) {
        break;
      }
    }
    if (Poll == 100000) {
      return;
    }
    MmioWrite32 (0x11002000, (UINT8)*Text++);
  }
  // Drain the final marker before returning to the loader.
  for (Poll = 0; Poll < 100000; ++Poll) {
    if ((MmioRead32 (0x11002014) & 0x40) != 0) {
      break;
    }
  }
}

STATIC VOID
HandoffState (CONST CHAR8 *Phase)
{
  UINT64 El, Daif, Mpidr, Ctlr, Pmr, Grp, Pctl, Vctl, Freq, Pct, Vct;
  CHAR8 Text[512];
  __asm__ volatile ("mrs %0, CurrentEL" : "=r" (El));
  __asm__ volatile ("mrs %0, DAIF" : "=r" (Daif));
  __asm__ volatile ("mrs %0, MPIDR_EL1" : "=r" (Mpidr));
  __asm__ volatile ("mrs %0, ICC_CTLR_EL1" : "=r" (Ctlr));
  __asm__ volatile ("mrs %0, ICC_PMR_EL1" : "=r" (Pmr));
  __asm__ volatile ("mrs %0, ICC_IGRPEN1_EL1" : "=r" (Grp));
  __asm__ volatile ("mrs %0, CNTP_CTL_EL0" : "=r" (Pctl));
  __asm__ volatile ("mrs %0, CNTV_CTL_EL0" : "=r" (Vctl));
  __asm__ volatile ("mrs %0, CNTFRQ_EL0" : "=r" (Freq));
  __asm__ volatile ("mrs %0, CNTPCT_EL0" : "=r" (Pct));
  __asm__ volatile ("mrs %0, CNTVCT_EL0" : "=r" (Vct));
  AsciiSPrint (Text, sizeof (Text),
    "[U3:EBS] %a EL=%Lu MPIDR=%lx DAIF=%lx ICC_CTLR=%lx PMR=%lx GRP1=%lx CNTP_CTL=%lx CNTV_CTL=%lx FREQ=%Lu PCT=%Lu VCT=%Lu\r\n",
    Phase, El >> 2, Mpidr, Daif, Ctlr, Pmr, Grp, Pctl, Vctl, Freq, Pct, Vct);
  HandoffText (Text);
  AsciiSPrint (Text, sizeof (Text),
    "[U3:EBS] %a GICD_CTLR=%08x WDT_MODE=%08x WDT_STATUS=%08x\r\n",
    Phase, MmioRead32 (0x0c000000), MmioRead32 (0x10007000), MmioRead32 (0x1000700c));
  HandoffText (Text);
}

STATIC EFI_STATUS EFIAPI
U3ExitBootServices (EFI_HANDLE ImageHandle, UINTN MapKey)
{
  EFI_STATUS Status;
  CHAR8 Text[96];

  HandoffText ("[U3:EBS] ENTER\r\n");
  HandoffState ("before");
  Status = mOriginalExitBootServices (ImageHandle, MapKey);
  // First marker has no formatter, MMIO snapshot or boot-service dependency.
  if (!EFI_ERROR (Status)) {
    HandoffText ("[U3:EBS] CORE_RETURN_SUCCESS\r\n");
    HandoffState ("after");
    HandoffText ("[U3:EBS] RETURN_TO_LOADER\r\n");
  } else {
    AsciiSPrint (Text, sizeof (Text), "[U3:EBS] CORE_RETURN_ERROR=%r\r\n", Status);
    HandoffText (Text);
  }
  return Status;
}

VOID
U3InstallHandoffProbe (VOID)
{
  EFI_STATUS Status;
  EFI_BOOT_SERVICES *Bs = gBS;
  if (mOriginalExitBootServices != NULL) {
    return;
  }
  mOriginalExitBootServices = Bs->ExitBootServices;
  Bs->ExitBootServices = U3ExitBootServices;
  Bs->Hdr.CRC32 = 0;
  Status = Bs->CalculateCrc32 (Bs, Bs->Hdr.HeaderSize, &Bs->Hdr.CRC32);
  if (EFI_ERROR (Status)) {
    Bs->ExitBootServices = mOriginalExitBootServices;
    Bs->Hdr.CRC32 = 0;
    Bs->CalculateCrc32 (Bs, Bs->Hdr.HeaderSize, &Bs->Hdr.CRC32);
    mOriginalExitBootServices = NULL;
    HandoffText ("[U3:EBS] HOOK_FAILED\r\n");
    return;
  }
  HandoffText ("[U3:EBS] HOOK_READY\r\n");
}
