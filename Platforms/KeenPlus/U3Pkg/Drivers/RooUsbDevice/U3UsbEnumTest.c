/* Diagnostic-only MUSB peripheral EP0. Register layout/CSR0 commands and
 * fixed 64-byte EP0 FIFO follow MtkMusbKd/musb_regs.h and musb_kd.c.
 * No bulk endpoints, dynamic FIFO programming, DMA, interrupts or events. */
#include <Uefi.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/DebugLib.h>

#ifndef U3_USB_ENUM_SELF_TEST
#define U3_USB_ENUM_SELF_TEST 0
#endif
#if U3_USB_ENUM_SELF_TEST
#define BASE 0x11200000U
#define R8(o) MmioRead8 (BASE + (o))
#define R16(o) MmioRead16 (BASE + (o))
#define W8(o,v) MmioWrite8 (BASE + (o), (v))
#define W16(o,v) MmioWrite16 (BASE + (o), (v))
#define RXREADY 0x01U
#define TXREADY 0x02U
#define SENTSTALL 0x04U
#define DATAEND 0x08U
#define SETUPEND 0x10U
#define SENDSTALL 0x20U
#define ACKRX 0x40U
#define ACKSETUP 0x80U
#define FLUSH 0x100U

/* 0xffff:0x0001 is an unassigned, local experiment ONLY, not an allocated
 * USB-IF VID/PID, not MediaTek, KDNET, CDC or EEM. Never ship this identity. */
STATIC CONST UINT8 mDevice[] = {
  18,1,0,2,0,0,0,64,0xff,0xff,1,0,0,1,1,2,0,1
};
/* One vendor-specific interface, zero non-control endpoints, bus powered. */
STATIC CONST UINT8 mConfig[] = {
  9,2,18,0,1,1,0,0x80,50, 9,4,0,0,0,0xff,0,0,0
};
STATIC CONST UINT8 mQualifier[] = {10,6,0,2,0,0,0,64,1,0};
STATIC CONST UINT8 mOtherSpeed[] = {
  9,7,18,0,1,1,0,0x80,50, 9,4,0,0,0,0xff,0,0,0
};
STATIC CONST UINT8 mLanguage[] = {4,3,9,4};
STATIC CONST UINT8 mMaker[] = {6,3,'U',0,'3',0};
STATIC CONST UINT8 mProduct[] = {26,3,'E',0,'P',0,'0',0,' ',0,'L',0,'a',0,'b',0,' ',0,'T',0,'e',0,'s',0,'t',0};

typedef struct {
  CONST UINT8 *Data;
  UINT16 Length;
  UINT16 Offset;
  BOOLEAN Zlp;
  BOOLEAN Sending;
  UINT8 Pending; /* 1 address, 2 configuration; commit after status ACK */
  UINT8 Value;
  UINT8 Configuration;
  UINT8 Reply[2];
  UINT32 Resets;
  UINT32 Setups;
} ENUM_STATE;

STATIC VOID
EnumCancel (ENUM_STATE *S)
{
  S->Sending = FALSE;
  S->Pending = 0;
}

STATIC VOID
EnumStall (ENUM_STATE *S)
{
  EnumCancel (S);
  W16 (0x12, ACKRX | SENDSTALL);
}

STATIC UINT16
EnumWord (CONST UINT8 *P)
{
  return (UINT16)(P[0] | ((UINT16)P[1] << 8));
}

STATIC VOID
EnumReply (ENUM_STATE *S, CONST UINT8 *Data, UINT16 Length, UINT16 Requested)
{
  S->Data = Data;
  S->Length = Length < Requested ? Length : Requested;
  S->Offset = 0;
  S->Zlp = (S->Length < Requested && (S->Length % 64) == 0);
  S->Sending = TRUE;
  W16 (0x12, ACKRX);
}

STATIC VOID
EnumSetup (ENUM_STATE *S, CONST UINT8 *P)
{
  UINT16 Value = EnumWord (P + 2);
  UINT16 Index = EnumWord (P + 4);
  UINT16 Length = EnumWord (P + 6);
  CONST UINT8 *D = NULL;
  UINT16 N = 0;
  EnumCancel (S);
  ++S->Setups;
  if (P[0] == 0x80 && P[1] == 6 && Length != 0) {
    if (Value == 0x100 && Index == 0) { D = mDevice; N = sizeof mDevice; }
    if (Value == 0x200 && Index == 0) { D = mConfig; N = sizeof mConfig; }
    if (Value == 0x600 && Index == 0) { D = mQualifier; N = sizeof mQualifier; }
    if (Value == 0x700 && Index == 0) { D = mOtherSpeed; N = sizeof mOtherSpeed; }
    if (Value == 0x300 && Index == 0) { D = mLanguage; N = sizeof mLanguage; }
    if (Value == 0x301 && Index == 0x409) { D = mMaker; N = sizeof mMaker; }
    if (Value == 0x302 && Index == 0x409) { D = mProduct; N = sizeof mProduct; }
    if (D != NULL) { EnumReply (S, D, N, Length); return; }
  } else if (P[0] == 0 && Index == 0 && Length == 0 &&
             ((P[1] == 5 && Value <= 127 && S->Configuration == 0) ||
              (P[1] == 9 && Value <= 1 && R8 (0) != 0))) {
    S->Pending = P[1] == 5 ? 1 : 2;
    S->Value = (UINT8)Value;
    /* MUSB generates status IN ZLP: do NOT set TXPKTRDY here. */
    W16 (0x12, ACKRX | DATAEND);
    return;
  } else if (P[0] == 0x80 && P[1] == 8 && Value == 0 && Index == 0 &&
             Length == 1 && R8 (0) != 0) {
    S->Reply[0] = S->Configuration;
    EnumReply (S, S->Reply, 1, Length); return;
  } else if (P[1] == 0 && Value == 0 && Length == 2 &&
             ((P[0] == 0x80 && Index == 0) ||
              (P[0] == 0x81 && Index == 0 && S->Configuration == 1) ||
              (P[0] == 0x82 && (Index == 0 || Index == 0x80)))) {
    S->Reply[0] = S->Reply[1] = 0;
    EnumReply (S, S->Reply, 2, Length); return;
  }
  EnumStall (S);
}

/* MediaTek MUSB status is W1C, not generic MUSB read-to-clear.
 * Linux drivers/usb/musb/mediatek.c:mtk_musb_clearb/clearw reads then
 * writes the observed bits back using the matching access width. */
STATIC VOID
EnumClearInterrupts (UINT8 Usb)
{
  UINT16 Tx = R16 (2);
  UINT16 Rx = R16 (4);
  W8 (0x0a, Usb);
  W16 (2, Tx);
  W16 (4, Rx);
}

/* One non-blocking service pass: never wait for host ACK inside EP0. */
STATIC VOID
EnumPoll (ENUM_STATE *S)
{
  UINT8 Events = R8 (0x0a);
  UINT16 Csr, Count, I, Chunk;
  UINT8 Setup[8];
  EnumClearInterrupts (Events);
  W8 (0x0e, 0);
  if ((Events & (4U | 0x20U)) != 0) {
    EnumCancel (S);
    S->Configuration = 0;
    W8 (0, 0);
    W16 (0x12, FLUSH); W16 (0x12, 0);
    if ((Events & 4) != 0) ++S->Resets;
    return;
  }
  Csr = R16 (0x12);
  if ((Csr & SENTSTALL) != 0) {
    EnumCancel (S);
    W16 (0x12, (UINT16)(Csr & ~SENTSTALL));
    Csr = R16 (0x12);
  }
  if ((Csr & SETUPEND) != 0) {
    EnumCancel (S);
    W16 (0x12, ACKSETUP);
    Csr = R16 (0x12);
  }
  /* DATAEND remains set while the peripheral status handshake is pending.
   * TXPKTRDY alone is not sufficient: no-data status does not set it. */
  if (S->Pending && (Csr & (DATAEND | TXREADY)) == 0) {
    if (S->Pending == 1) W8 (0, S->Value);
    else S->Configuration = S->Value;
    S->Pending = 0;
  }
  if ((Csr & RXREADY) != 0) {
    Count = R8 (0x18); /* COUNT0 is 8-bit, unlike RXCOUNT for EPn */
    if (Count == 8) {
      for (I = 0; I < 8; ++I) Setup[I] = R8 (0x20);
      EnumSetup (S, Setup);
    } else if (Count == 0 && !S->Sending) {
      W16 (0x12, ACKRX); /* OUT status ZLP, normally handled by DATAEND */
    } else EnumStall (S);
    return;
  }
  if (!S->Sending || (Csr & (TXREADY | DATAEND)) != 0) return;
  Chunk = S->Length - S->Offset;
  if (Chunk > 64) Chunk = 64;
  for (I = 0; I < Chunk; ++I) W8 (0x20, S->Data[S->Offset++]);
  if (S->Offset == S->Length && (!S->Zlp || Chunk == 0)) {
    S->Sending = FALSE;
    W16 (0x12, TXREADY | DATAEND);
  } else W16 (0x12, TXREADY);
}

STATIC VOID
EnumCleanup (ENUM_STATE *S, UINT8 SavedIndex)
{
  W8 (1, (UINT8)(R8 (1) & ~0x40U));
  W8 (0x0b, 0); W16 (6, 0); W16 (8, 0);
  W8 (0, 0);
  W8 (0x0e, 0); W16 (0x12, FLUSH); W16 (0x12, 0);
  EnumClearInterrupts (R8 (0x0a));
  W8 (0x0e, SavedIndex);
  EnumCancel (S); S->Configuration = 0;
}
#endif

VOID
U3UsbRunEnumTest (VOID)
{
#if U3_USB_ENUM_SELF_TEST
  ENUM_STATE S = {0};
  UINT8 SavedIndex = R8 (0x0e);
  UINT64 Start, Now, First, Last, Elapsed;
  BOOLEAN Down;
  UINT32 Budget;
  /* Platform preparation has already detached and verified DMA/QMU stopped.
   * Refuse host mode or a non-B-device; do not guess role/session overrides. */
  if ((R8 (0x60) & 0x84U) != 0x80U) {
    EnumCleanup (&S, SavedIndex);
    DEBUG ((DEBUG_ERROR, "[U3:USB:ENUM] refused non-device role\n"));
    return;
  }
  (VOID)GetPerformanceCounterProperties (&First, &Last);
  Down = First > Last;
  Start = GetPerformanceCounter ();
  EnumCleanup (&S, SavedIndex);
  W8 (1, (UINT8)(R8 (1) | 0x40U));
  DEBUG ((DEBUG_ERROR, "[U3:USB:ENUM] experimental ffff:0001 EP0 attached, 15s dispatch poll\n"));
  /* Synchronous DXE dispatch deliberately services host before BDS. No timer
   * event can be starved by dispatch TPL; no EBS callback contains this loop.
   * Independent iteration cap also bounds a broken performance counter. */
  for (Budget = 0; Budget < 150000U; ++Budget) {
    Now = GetPerformanceCounter ();
    if (Down) Elapsed = Start >= Now ? Start - Now : (Start - Last) + (First - Now) + 1;
    else Elapsed = Now >= Start ? Now - Start : (Last - Start) + (Now - First) + 1;
    if (GetTimeInNanoSecond (Elapsed) >= 15000000000ULL) break;
    EnumPoll (&S);
    MicroSecondDelay (100);
  }
  DEBUG ((DEBUG_ERROR, "[U3:USB:ENUM] timeout resets=%u setups=%u configuration=%u; detach\n",
          S.Resets, S.Setups, S.Configuration));
  EnumCleanup (&S, SavedIndex);
#endif
}
