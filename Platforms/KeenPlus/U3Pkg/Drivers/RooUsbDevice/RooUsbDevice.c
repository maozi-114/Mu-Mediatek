/* U3 USB preparation for KDNET using inherited boot power.
 * VUSB33 and PLL readiness are required. Windows owns controller registers,
 * SOFTCONN, FADDR, enumeration and endpoints; no fabricated USB state. */
#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define U3_USB_PHY_BASE 0x11CC0800U
#define U3_TOP_CFG5 0x10000090U
#define U3_TOP_CFG5_SET 0x10000094U
#define U3_TOP_CFG5_CLR 0x10000098U
#define U3_PWRAP_WACS2_RDATA 0x1000DC24U
#define U3_PWRAP_WACS2_CMD 0x1000DC20U
#define U3_PWRAP_WACS2_VLDCLR 0x1000DC28U
#define U3_WACS_INIT_DONE (1U << 22)
#define U3_WACS_FSM_MASK (7U << 16)
#define U3_WACS_FSM_IDLE (0U << 16)
#define U3_WACS_FSM_WFVLDCLR (6U << 16)
#define U3_PMIC_VUSB33_CON1 0x19ACU
#define U3_PMIC_RAIL_READY ((1U << 15) | (1U << 14))
#define U3_TOP_USB_PARENT (1U << 16)
#define U3_TOP_USB_GATE (1U << 23)
#define U3_TOP_USB_UPDATE (1U << 22)
#define U3_INFRA_ICUSB_CLR 0x10001084U
#define U3_INFRA_ICUSB_STATUS 0x10001090U
#define U3_INFRA_ICUSB (1U << 8)

EFI_STATUS EFIAPI U3UsbPublishDbg2 (VOID);
VOID U3UsbRunEnumTest (VOID);
STATIC UINT32 mUsbLastWacs;
STATIC EFI_GUID mUsbReadyToBootGuid = { 0x7ce88fb3, 0x4bd7, 0x4679, { 0x87, 0xa8, 0xa8, 0xd8, 0xde, 0xe5, 0x0d, 0x2b } };
STATIC EFI_EVENT mUsbReadyToBootEvent;
STATIC EFI_EVENT mUsbExitBootServicesEvent;

/* Diagnostics are deliberately read-only and bounded: event callbacks must not
 * reinitialize PHY, allocate, poll, or touch controller state. */
STATIC VOID
U3UsbReadOnlyDiagnostic (IN CONST CHAR8 *Tag)
{
  DEBUG ((DEBUG_ERROR,
    "[U3:USB] %a diag phy6c=%08x phy68=%08x power=%02x devctl=%02x faddr=%02x top=%08x infra=%08x\n",
    Tag, MmioRead32 (U3_USB_PHY_BASE + 0x6c), MmioRead32 (U3_USB_PHY_BASE + 0x68),
    MmioRead8 (0x11200001U), MmioRead8 (0x11200060U), MmioRead8 (0x11200000U),
    MmioRead32 (U3_TOP_CFG5), MmioRead32 (U3_INFRA_ICUSB_STATUS)));
}

STATIC VOID EFIAPI
U3UsbReadyToBootDiagnostic (IN EFI_EVENT Event, IN VOID *Context)
{
  (VOID)Event; (VOID)Context;
  U3UsbReadOnlyDiagnostic ("ReadyToBoot");
}

STATIC VOID EFIAPI
U3UsbExitBootServicesDiagnostic (IN EFI_EVENT Event, IN VOID *Context)
{
  (VOID)Event; (VOID)Context;
  U3UsbReadOnlyDiagnostic ("ExitBootServices");
}

STATIC VOID
U3UsbInstallDiagnostics (VOID)
{
  /* Registration is the only setup here; callbacks perform reads only. */
  if (gBS->CreateEventEx != NULL) {
    (VOID)gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK,
                              U3UsbReadyToBootDiagnostic, NULL,
                              &mUsbReadyToBootGuid, &mUsbReadyToBootEvent);
    (VOID)gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_CALLBACK,
                            U3UsbExitBootServicesDiagnostic, NULL,
                            &mUsbExitBootServicesEvent);
  }
}

STATIC BOOLEAN
U3PmicReadUnlocked (UINT16 Address, UINT16 *Value)
{
  UINT32 R, Index;
  if (Value == NULL) return FALSE;
  for (Index = 0; Index < 100000U; ++Index) {
    R = MmioRead32 (U3_PWRAP_WACS2_RDATA);
    mUsbLastWacs = R;
    if ((R & U3_WACS_INIT_DONE) == 0 || (R & U3_WACS_FSM_MASK) == U3_WACS_FSM_WFVLDCLR) return FALSE;
    if ((R & U3_WACS_FSM_MASK) == U3_WACS_FSM_IDLE) break;
  }
  if (Index == 100000U) return FALSE;
  MmioWrite32 (U3_PWRAP_WACS2_CMD, ((UINT32)Address >> 1) << 16);
  for (Index = 0; Index < 100000U; ++Index) {
    R = MmioRead32 (U3_PWRAP_WACS2_RDATA);
    mUsbLastWacs = R;
    if ((R & U3_WACS_INIT_DONE) != 0 && (R & U3_WACS_FSM_MASK) == U3_WACS_FSM_WFVLDCLR) break;
  }
  if (Index == 100000U) return FALSE;
  *Value = (UINT16)(R & 0xFFFFU);
  MmioWrite32 (U3_PWRAP_WACS2_VLDCLR, 1U);
  return TRUE;
}

STATIC BOOLEAN
U3PmicRead (UINT16 Address, UINT16 *Value)
{
  EFI_TPL PreviousTpl;
  BOOLEAN Result;
  /* Keypad WACS2 polling runs at TPL_NOTIFY. Serialize a complete read;
   * never consume an outstanding response from another channel user. */
  PreviousTpl = gBS->RaiseTPL (TPL_NOTIFY);
  Result = U3PmicReadUnlocked (Address, Value);
  gBS->RestoreTPL (PreviousTpl);
  return Result;
}

/* Actual original-kernel path: CONFIG_PHY_MTK_TPHY=y and
 * CONFIG_MTK_MUSB_PHY is not set. generic-tphy-v1 COM=port+0;
 * FM=SIF+0x100. No regulator operation exists in this PHY path. */
STATIC VOID
U3PhyUpdate (UINT32 Offset, UINT32 Clear, UINT32 Set)
{
  MmioWrite32 (U3_USB_PHY_BASE + Offset,
               (MmioRead32 (U3_USB_PHY_BASE + Offset) & ~Clear) | Set);
}

STATIC VOID
U3UsbInitializePhy (VOID)
{
  UINT32 Raw, FmOut, Cal, Index;
  /* u2_phy_instance_init(), generic-tphy-v1 (no RX sensitivity workaround). */
  U3PhyUpdate (0x68U, (1U << 26) | (1U << 18), 1U << 4);
  U3PhyUpdate (0x6CU, 1U << 16, 0);
  U3PhyUpdate (0, 0, 1U << 5);
  U3PhyUpdate (0x14U, 1U << 11, 0);
  U3PhyUpdate (0x20U, (1U << 9) | (1U << 8), 0);
  U3PhyUpdate (0x18U, (1U << 23) | 0xFU, 2U);
  /* FDT nvmem INTR_CAL: efuse@11c50000 + 1ac, mask 1f.
   * mtk-efuse.c reads this word directly; zero means retain trim. */
  Raw = MmioRead32 (0x11C501ACU);
  if (Raw != 0) U3PhyUpdate (4, 0x1FU << 19, (Raw & 0x1FU) << 19);
  /* PHY_MODE_USB_DEVICE, CONFIG_USB_MTK_HDRC force signals. */
  U3PhyUpdate (0x6CU, 0, (1U << 13) | (1U << 12) | (1U << 11) |
               (1U << 10) | (1U << 9) | (1U << 8) | (1U << 1));
  /* u2_phy_instance_power_on(), MT6765 branch. */
  U3PhyUpdate (0x68U, 0, 1U << 18);
  U3PhyUpdate (0x68U, 1U << 3, 0);
  U3PhyUpdate (0x68U, 0, 1U << 3);
  MicroSecondDelay (30);
  U3PhyUpdate (0x68U, 1U << 18, 0);
  U3PhyUpdate (0x68U, (1U << 3) | (1U << 26), 0);
  U3PhyUpdate (0x6CU, 1U << 16, 0);
  U3PhyUpdate (0x68U, (1U << 23) | (1U << 21) | (1U << 20) |
               (1U << 19) | (1U << 18) | (1U << 17) | (15U << 10) |
               (1U << 7) | (1U << 6) | (3U << 4) | (1U << 2), 0);
  U3PhyUpdate (0x18U, 1U << 23, 1U << 20);
  U3PhyUpdate (0x6CU, 1U << 4, (1U << 5) | (1U << 2));
  U3PhyUpdate (0x18U, 3U << 30, 1U << 30);
  MicroSecondDelay (800);
  /* hs_slew_rate_calibrate(), bounded 200us frequency-meter wait. */
  U3PhyUpdate (0x14U, 0, 1U << 15);
  MicroSecondDelay (1);
  MmioWrite32 (0x11CC0110U, MmioRead32 (0x11CC0110U) | (1U << 8));
  Raw = (MmioRead32 (0x11CC0100U) & ~((3U << 26) | 0xFFFFFFU)) | 1024U;
  MmioWrite32 (0x11CC0100U, Raw);
  MmioWrite32 (0x11CC0100U, Raw | (1U << 24));
  for (Index = 0; Index < 20U; ++Index) {
    if ((MmioRead32 (0x11CC0110U) & 1U) != 0) break;
    MicroSecondDelay (10);
  }
  FmOut = MmioRead32 (0x11CC010CU);
  MmioWrite32 (0x11CC0100U, MmioRead32 (0x11CC0100U) & ~(1U << 24));
  MmioWrite32 (0x11CC0110U, MmioRead32 (0x11CC0110U) & ~(1U << 8));
  Cal = (FmOut == 0) ? 4U : (((26U * 28U * 1024U) / FmOut + 500U) / 1000U);
  U3PhyUpdate (0x14U, (7U << 12) | (1U << 15), (Cal & 7U) << 12);
}

/* MT6765 musbhsdma.c channel_release and mtk_qmu.c queue stop.
 * Original kernel CONFIG_MTK_MUSB_QMU_SUPPORT=y, eight RX/TX queues.
 * Stop engines without touching endpoint CSRs, FIFOs or descriptors. */
STATIC EFI_STATUS
U3UsbStopDma (VOID)
{
  UINT32 Channel, Direction, Queue, Address, Poll;
  UINT32 Mask;
  UINT32 Observed;
  BOOLEAN Stopped;

  Stopped = TRUE;
  for (Channel = 0; Channel < 8U; ++Channel) {
    Address = 0x11200204U + 0x10U * Channel;
    MmioWrite16 (Address, 0);
  }
  for (Channel = 0; Channel < 8U; ++Channel) {
    Address = 0x11200204U + 0x10U * Channel;
    for (Poll = 0; Poll < 1000U; ++Poll) {
      Observed = MmioRead16 (Address);
      if ((Observed & 9U) == 0) break;
      MicroSecondDelay (1);
    }
    if (Poll == 1000U) {
      DEBUG ((DEBUG_ERROR, "[U3:USB] fail=hsdma status=%r channel=%u ctrl=%04x\n", EFI_DEVICE_ERROR, Channel, Observed));
      Stopped = FALSE;
    }
  }
  /* QIMSR masks supported done/empty/error summary bits only. */
  Mask = 0x1E03FFFFU;
  MmioWrite32 (0x11200C0CU, Mask);
  Observed = MmioRead32 (0x11200C04U);
  if ((Observed & Mask) != Mask) {
    DEBUG ((DEBUG_ERROR, "[U3:USB] fail=qmu-irq status=%r mask=%08x\n", EFI_DEVICE_ERROR, Observed));
    Stopped = FALSE;
  }
  for (Direction = 0; Direction < 2U; ++Direction) {
    for (Queue = 0; Queue < 8U; ++Queue) {
      Address = (Direction == 0 ? 0x11200810U : 0x11200A00U) + 0x10U * Queue;
      if ((MmioRead16 (Address) & 0x8000U) != 0) {
        MmioWrite32 (Address, 4U);
      }
      for (Poll = 0; Poll < 1000U; ++Poll) {
        Observed = MmioRead32 (Address);
        if ((Observed & 0x8000U) == 0) break;
        MicroSecondDelay (1);
      }
      if (Poll == 1000U) {
        DEBUG ((DEBUG_ERROR, "[U3:USB] fail=qmu-stop status=%r dir=%u queue=%u csr=%08x\n", EFI_DEVICE_ERROR, Direction, Queue + 1U, Observed));
        Stopped = FALSE;
      }
    }
  }
  /* Linux mtk_qmu_disable clears QUCS USBGCSR enable after STOP.  Keep
   * HIF/reserved bits unchanged; no queue address/descriptor is rewritten. */
  Mask = 0x00FF00FFU;
  MmioWrite32 (0x11200B00U, MmioRead32 (0x11200B00U) & ~Mask);
  Observed = MmioRead32 (0x11200B00U);
  if ((Observed & Mask) != 0) {
    DEBUG ((DEBUG_ERROR, "[U3:USB] fail=qmu-enable status=%r gcsr=%08x\n", EFI_DEVICE_ERROR, Observed));
    Stopped = FALSE;
  }
  return Stopped ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

/* Detach stage only: use documented MUSB widths without FIFO/endpoint
 * access. U3UsbStopDma subsequently quiesces HSDMA and QMU engines. */
STATIC EFI_STATUS
U3UsbDetachController (VOID)
{
  UINT8 Power;
  UINT8 Devctl;
  UINT8 Address;
  UINT8 UsbInterrupt;
  UINT16 TxInterrupt;
  UINT16 RxInterrupt;

  Power = MmioRead8 (0x11200001U);
  MmioWrite8 (0x11200001U, (UINT8)(Power & ~0x40U));
  MmioWrite8 (0x1120000BU, 0);
  MmioWrite16 (0x11200006U, 0);
  MmioWrite16 (0x11200008U, 0);
  Devctl = MmioRead8 (0x11200060U);
  MmioWrite8 (0x11200060U, (UINT8)(Devctl & ~1U));
  MmioWrite8 (0x11200000U, 0);
  Power = MmioRead8 (0x11200001U);
  Devctl = MmioRead8 (0x11200060U);
  Address = MmioRead8 (0x11200000U);
  UsbInterrupt = MmioRead8 (0x1120000BU);
  TxInterrupt = MmioRead16 (0x11200006U);
  RxInterrupt = MmioRead16 (0x11200008U);
  if ((Power & 0x40U) != 0 || (Devctl & 1U) != 0 || Address != 0 ||
      UsbInterrupt != 0 || TxInterrupt != 0 || RxInterrupt != 0) {
    DEBUG ((DEBUG_ERROR, "[U3:USB] fail=detach status=%r power=%02x devctl=%02x addr=%02x ie=%02x/%04x/%04x\n",
            EFI_DEVICE_ERROR, Power, Devctl, Address, UsbInterrupt, TxInterrupt, RxInterrupt));
    return EFI_DEVICE_ERROR;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
U3UsbPreparePlatform (VOID)
{
  UINT16 Vusb33;
  UINT32 PllCon0, PllPower, PllPcw, Top, Infra;
  BOOLEAN PmicRead;
  /* Original LK performs no PMIC write or VA12/VIO18 lookup.  The only
   * firmware-side rail observation available here is VUSB33 status; the
   * board analog PHY rail is inherited from the boot power state. */
  Vusb33 = 0;
  PmicRead = U3PmicRead (U3_PMIC_VUSB33_CON1, &Vusb33);
  if (!PmicRead || (Vusb33 & U3_PMIC_RAIL_READY) != U3_PMIC_RAIL_READY) {
    DEBUG ((DEBUG_ERROR, "[U3:USB] fail=vusb33 status=%r read=%u con1=%04x wacs=%08x\n",
            EFI_NOT_READY, PmicRead, Vusb33, mUsbLastWacs));
    return EFI_NOT_READY;
  }
  /* Require inherited enabled/powered/de-isolated UNIV2PLL. Do not
   * reprogram shared PLL frequency or power under other consumers. */
  PllCon0 = MmioRead32 (0x1000C26CU);
  PllPower = MmioRead32 (0x1000C278U);
  PllPcw = MmioRead32 (0x1000C270U);
  if ((PllCon0 & 1U) == 0 || (PllPower & 3U) != 1U ||
      (PllPcw & 0x3FFFFFU) == 0) {
    DEBUG ((DEBUG_ERROR, "[U3:USB] fail=pll status=%r con0=%08x pwr=%08x pcw=%08x\n",
            EFI_NOT_READY, PllCon0, PllPower, PllPcw));
    return EFI_NOT_READY;
  }
  /* Linux clk-mt6765: parent=1; TOP gate bit23=disable; ICUSB CLR
   * enables and STATUS 0=on. Update is TOPCKGEN+4, bit22. */
  MmioWrite32 (U3_TOP_CFG5_CLR, U3_TOP_USB_PARENT | U3_TOP_USB_GATE);
  MmioWrite32 (U3_TOP_CFG5_SET, U3_TOP_USB_PARENT);
  MmioWrite32 (0x10000004U, U3_TOP_USB_UPDATE);
  MmioWrite32 (U3_INFRA_ICUSB_CLR, U3_INFRA_ICUSB);
  Top = MmioRead32 (U3_TOP_CFG5);
  Infra = MmioRead32 (U3_INFRA_ICUSB_STATUS);
  if ((Top & (U3_TOP_USB_PARENT | U3_TOP_USB_GATE)) != U3_TOP_USB_PARENT ||
      (Infra & U3_INFRA_ICUSB) != 0) {
    DEBUG ((DEBUG_ERROR, "[U3:USB] fail=clock status=%r cfg5=%08x infra=%08x\n",
            EFI_DEVICE_ERROR, Top, Infra));
    return EFI_DEVICE_ERROR;
  }
  MicroSecondDelay (50);
  U3UsbInitializePhy ();
  if (EFI_ERROR (U3UsbDetachController ())) return EFI_DEVICE_ERROR;
  return U3UsbStopDma ();
}

EFI_STATUS EFIAPI
RooUsbDeviceEntry (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status;
  (VOID)ImageHandle;
  (VOID)SystemTable;
  DEBUG ((DEBUG_ERROR, "[U3:USB] entry\n"));
  Status = U3UsbPreparePlatform ();
  if (EFI_ERROR (Status)) {
    return Status;
  }
  U3UsbReadOnlyDiagnostic ("initialized");
  U3UsbRunEnumTest ();
  U3UsbInstallDiagnostics ();
  Status = U3UsbPublishDbg2 ();
  if (EFI_ERROR (Status)) DEBUG ((DEBUG_ERROR, "[U3:USB] fail=dbg2 status=%r\n", Status));
  return Status;
}