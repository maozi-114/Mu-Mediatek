#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>

// Roo original FDT: MSDC1 uses MT6357 VMCH/VMC. MT6765 ComboA
// msdc_cust.c supplies the 3V setup and pinctrl-mtk-mt6765.h the mux.
#define REG(x) (0x11240000U + (x))
#define CMD_BITS 0x700U
#define POLL_LIMIT 100000U
#define R1_ERRORS 0xfff9a080U
#define WRAP_CMD 0x1000dc20U
#define WRAP_RDATA 0x1000dc24U
#define WRAP_CLR 0x1000dc28U
#define WRAP_INIT_DONE (1U << 22)

STATIC BOOLEAN
WrapWait (UINT32 State, UINT32 *Value)
{
  UINT32 I;
  for (I = 0; I < POLL_LIMIT; ++I) {
    *Value = MmioRead32 (WRAP_RDATA);
    if ((*Value & WRAP_INIT_DONE) == 0) return FALSE;
    if (((*Value >> 16) & 7U) == State) return TRUE;
    // An unowned read response must never be consumed or overwritten.
    if (State == 0 && ((*Value >> 16) & 7U) == 6U) return FALSE;
  }
  return FALSE;
}

STATIC BOOLEAN
PmicRead (UINT32 Address, UINT32 *Value)
{
  UINT32 R;
  if (!WrapWait (0, &R)) return FALSE;
  MmioWrite32 (WRAP_CMD, (Address >> 1) << 16);
  if (!WrapWait (6, &R)) return FALSE;
  *Value = R & 0xffffU;
  MmioWrite32 (WRAP_CLR, 1);
  return TRUE;
}

STATIC BOOLEAN
PmicUpdate (UINT32 Address, UINT32 Mask, UINT32 Value)
{
  EFI_TPL OldTpl;
  UINT32 Old, R, New;
  BOOLEAN Success = FALSE;

  // Keypad WACS2 reads run from a TPL_NOTIFY callback. Keep the complete
  // transaction exclusive, including the readback, without logging inside it.
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (!PmicRead (Address, &Old)) goto Done;
  New = (Old & ~Mask) | (Value & Mask);
  if (!WrapWait (0, &R)) goto Done;
  MmioWrite32 (WRAP_CMD, 0x80000000U | ((Address >> 1) << 16) | New);
  // Ordered status read after command submission; idle alone is not proof
  // that the PMIC write completed, so verify with a subsequent PMIC read.
  if (!WrapWait (0, &R) || !PmicRead (Address, &R)) goto Done;
  Success = (R & Mask) == (Value & Mask);
Done:
  gBS->RestoreTPL (OldTpl);
  if (!Success) DEBUG ((DEBUG_WARN, "MSDC1 PMIC update failed %04x\n", Address));
  return Success;
}

STATIC VOID
PinUpdate (UINT32 Address, UINT32 Mask, UINT32 Value)
{
  UINT32 Old = MmioRead32 (Address);
  UINT32 New = (Old & ~Mask) | Value;
  DEBUG ((DEBUG_WARN, "MSDC1 PIN write %08x %08x->%08x\n", Address, Old, New));
  MmioWrite32 (Address, New);
  DEBUG ((DEBUG_WARN, "MSDC1 PIN snapshot %08x=%08x\n", Address, MmioRead32 (Address)));
}

// Counter properties describe the inclusive range and direction. Deadlines are
// elapsed-time based, including time spent in higher-TPL callbacks. The timer
// must not wrap more than once during an individual deadline.
typedef struct { UINT64 Start, Low, High, LimitNs; BOOLEAN Up; } SD_DEADLINE;
STATIC SD_DEADLINE Deadline (UINT64 Ns) {
  SD_DEADLINE D;
  UINT64 A, B;
  GetPerformanceCounterProperties (&A, &B);
  D.Up = (B >= A); D.Low = D.Up ? A : B; D.High = D.Up ? B : A;
  D.Start = GetPerformanceCounter (); D.LimitNs = Ns;
  return D;
}
STATIC UINT64 ElapsedNs (CONST SD_DEADLINE *D) {
  UINT64 Now = GetPerformanceCounter (), Ticks;
  if (D->Up)
    Ticks = Now >= D->Start ? Now - D->Start : (D->High - D->Start) + (Now - D->Low) + 1;
  else
    Ticks = Now <= D->Start ? D->Start - Now : (D->Start - D->Low) + (D->High - Now) + 1;
  return GetTimeInNanoSecond (Ticks);
}
STATIC BOOLEAN Expired (CONST SD_DEADLINE *D) { return ElapsedNs (D) >= D->LimitNs; }
#define CMD_NS 100000000ULL
#define READY_NS 1000000000ULL
// 64 KiB needs ~20 ms on the 4-bit 6.5 MHz wire; 2 seconds allows
// substantial card latency, PIO and callback overhead without an unbounded wait.
#define DATA_NS 2000000000ULL
STATIC UINT32 TraceLba, TraceBytes, TraceOp, TraceArg, TraceR1, TraceInt;
STATIC BOOLEAN TraceReported;
STATIC VOID Failure (CONST CHAR8 *Phase) {
  if (!TraceReported) {
    TraceReported = TRUE;
    DEBUG ((DEBUG_WARN, "[U3:SD] fail phase=%a lba=%u cmd=%u arg=%08x r1=%08x int=%08x bytes=%u sts=%08x\n",
            Phase, TraceLba, TraceOp, TraceArg, TraceR1, TraceInt, TraceBytes, MmioRead32 (REG (0x3c))));
  }
}
STATIC BOOLEAN
CommandUntil (UINT32 Op, UINT32 Arg, UINT32 ResponseType, UINT32 Extra, UINT32 *Response, CONST SD_DEADLINE *Outer)
{
  UINT32 Int;
  SD_DEADLINE D = Deadline (CMD_NS);
  TraceOp = Op; TraceArg = Arg; TraceR1 = 0; TraceInt = 0;
  *Response = 0;
  DEBUG (((Op == 12 || Op == 13 || Op == 17 || Op == 18) ? DEBUG_VERBOSE : DEBUG_WARN, "MSDC1 CMD%u enter sts=%08x int=%08x\n", Op, MmioRead32 (REG (0x3c)), MmioRead32 (REG (0x0c))));
  while ((MmioRead32 (REG (0x3c)) & 3U) != 0) {
    if (Expired (&D) || (Outer != NULL && Expired (Outer))) { Failure ("cmd-busy"); return FALSE; }
    MicroSecondDelay (1);
  }
  if (Expired (&D) || (Outer != NULL && Expired (Outer))) { Failure ("cmd-busy"); return FALSE; }
  MmioWrite32 (REG (0x0c), CMD_BITS); // W1C command status only
  MmioWrite32 (REG (0x38), Arg);
  DEBUG (((Op == 12 || Op == 13 || Op == 17 || Op == 18) ? DEBUG_VERBOSE : DEBUG_WARN, "MSDC1 CMD%u issue arg=%08x raw=%08x\n", Op, Arg, Op | (ResponseType << 7) | Extra));
  MmioWrite32 (REG (0x34), Op | (ResponseType << 7) | Extra);
  Int = 0;
  for (;;) {
    Int = MmioRead32 (REG (0x0c)) & CMD_BITS;
    if (Expired (&D) || (Outer != NULL && Expired (Outer))) { TraceInt = Int; Failure ("cmd-timeout"); return FALSE; }
    if (Int != 0) break;
    MicroSecondDelay (1);
  }
  if (Int != 0) MmioWrite32 (REG (0x0c), Int);
  *Response = MmioRead32 (REG (0x40));
  TraceInt = Int; TraceR1 = *Response;
  DEBUG (((Int != 0x100U || ((Op == 12 || Op == 13 || Op == 17 || Op == 18 || Op == 7 || Op == 55) && (*Response & R1_ERRORS))) ? DEBUG_WARN :
          ((Op == 12 || Op == 13 || Op == 17 || Op == 18) ? DEBUG_VERBOSE : DEBUG_WARN),
          "MSDC1 CMD%u int=%03x rsp=%08x\n", Op, Int, *Response));
  if (Int != 0x100U) { Failure ("cmd-status"); return FALSE; }
  return TRUE;
}
STATIC BOOLEAN CommandRaw (UINT32 Op, UINT32 Arg, UINT32 Type, UINT32 Extra, UINT32 *Response) {
  return CommandUntil (Op, Arg, Type, Extra, Response, NULL);
}

STATIC BOOLEAN
Command (UINT32 Op, UINT32 Arg, UINT32 Type, UINT32 *Response)
{
  return CommandRaw (Op, Arg, Type, 0, Response);
}

#define DATA_BITS ((1U << 12) | (1U << 14) | (1U << 15))
#define DATA_ERRORS ((1U << 14) | (1U << 15))
STATIC UINT32 Rca;
STATIC EFI_BLOCK_IO_MEDIA Media = {
  .MediaId = 1, .RemovableMedia = TRUE, .MediaPresent = TRUE,
  .ReadOnly = TRUE, .BlockSize = 512, .IoAlign = 1,
  .LogicalBlocksPerPhysicalBlock = 1
};
STATIC EFI_BLOCK_IO_PROTOCOL BlockIo;
STATIC EFI_HANDLE BlockHandle;
STATIC BOOLEAN IoBusy;
// An unsuccessful data transfer leaves card/controller state uncertain.
STATIC BOOLEAN IoFailed;
STATIC UINT64 ReadRequests, ReadBytes, ReadErrors, Cmd17Count, Cmd18Count, MaxChunkNs, NextStats = 1048576;
STATIC struct {
  VENDOR_DEVICE_PATH Vendor;
  EFI_DEVICE_PATH_PROTOCOL End;
} DevicePath = {
  { { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 } },
    { 0xa52e1486, 0x3f79, 0x46cb, { 0x9b, 0xb7, 0xc9, 0x58, 0x52, 0x47, 0x01, 0x31 } } },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

STATIC BOOLEAN AcquireIo (VOID) {
  EFI_TPL Tpl = gBS->RaiseTPL (TPL_NOTIFY);
  BOOLEAN Acquired = !IoBusy;
  if (Acquired) IoBusy = TRUE;
  gBS->RestoreTPL (Tpl);
  return Acquired;
}
STATIC VOID ReleaseIo (VOID) {
  EFI_TPL Tpl = gBS->RaiseTPL (TPL_NOTIFY);
  IoBusy = FALSE;
  gBS->RestoreTPL (Tpl);
}
STATIC BOOLEAN CardReadyUntil (CONST SD_DEADLINE *D) {
  UINT32 R;
  for (;;) {
    if (Expired (D)) { Failure ("card-ready-timeout"); return FALSE; }
    if (!CommandUntil (13, Rca, 1, 0, &R, D)) return FALSE;
    if (R & R1_ERRORS) { Failure ("card-ready-r1"); return FALSE; }
    if ((R & (1U << 8)) && ((R >> 9) & 15U) == 4U) return TRUE;
    MicroSecondDelay (1000);
  }
}
STATIC BOOLEAN CardReady (VOID) {
  SD_DEADLINE D = Deadline (READY_NS);
  return CardReadyUntil (&D);
}
// Timer is checked once per outer FIFO batch, not per word.
STATIC BOOLEAN Drain (UINT8 *Buffer, UINT32 Total) {
  SD_DEADLINE D = Deadline (DATA_NS);
  UINT32 Pending, Count, Word;
  BOOLEAN Done = FALSE;
  TraceBytes = 0;
  for (;;) {
    Pending = MmioRead32 (REG (0x0c)) & DATA_BITS;
    TraceInt = Pending;
    if (Pending) MmioWrite32 (REG (0x0c), Pending);
    if (Pending & DATA_ERRORS) { Failure ("data-status"); return FALSE; }
    if (Expired (&D)) { Failure (Done ? "data-short" : "data-timeout"); return FALSE; }
    if (Pending & (1U << 12)) Done = TRUE;
    Count = MmioRead32 (REG (0x14)) & 0xffU;
    while (Count >= 4 && TraceBytes < Total) {
      Word = MmioRead32 (REG (0x1c));
      Buffer[TraceBytes++] = (UINT8)Word;
      Buffer[TraceBytes++] = (UINT8)(Word >> 8);
      Buffer[TraceBytes++] = (UINT8)(Word >> 16);
      Buffer[TraceBytes++] = (UINT8)(Word >> 24);
      Count -= 4;
    }
    if (Done && TraceBytes == Total) {
      if (Expired (&D)) { Failure ("data-timeout"); return FALSE; }
      return TRUE;
    }
    MicroSecondDelay (1);
  }
}
STATIC BOOLEAN ReadBlocksRaw (UINT32 Lba, UINT32 Blocks, UINT8 *Buffer) {
  UINT32 R, Op = Blocks == 1 ? 17 : 18;
  SD_DEADLINE Stop;
  TraceReported = FALSE; TraceLba = Lba; TraceBytes = 0;
  TraceOp = Op; TraceArg = Lba; TraceR1 = 0; TraceInt = 0;
  if (Blocks < 1 || Blocks > 128) { Failure ("block-count"); return FALSE; }
  if (!CardReady ()) return FALSE;
  TraceOp = Op; TraceArg = Lba; TraceR1 = 0;
  TraceInt = MmioRead32 (REG (0x0c));
  if ((MmioRead32 (REG (0x14)) & 0xffffU) || (TraceInt & DATA_BITS)) {
    Failure ("data-preflight"); return FALSE;
  }
  MmioOr32 (REG (0), 1U << 3);
  MmioWrite32 (REG (0x50), Blocks);
  if (!CommandRaw (Op, Lba, 1, ((Blocks == 1 ? 1U : 2U) << 11) | (512U << 16), &R)) return FALSE;
  if (R & R1_ERRORS) { Failure ("read-r1"); return FALSE; }
  if (!Drain (Buffer, Blocks * 512U)) return FALSE;
  if (Blocks == 1) return TRUE;
  // CMD12 R1b busy and subsequent TRAN share one wall-clock budget.
  Stop = Deadline (READY_NS);
  if (!CommandUntil (12, 0, 7, 1U << 14, &R, &Stop)) return FALSE;
  if (R & R1_ERRORS) { Failure ("stop-r1"); return FALSE; }
  return CardReadyUntil (&Stop);
}
STATIC BOOLEAN ReadSector (UINT32 Lba, UINT8 *Buffer) {
  return ReadBlocksRaw (Lba, 1, Buffer);
}
STATIC BOOLEAN ReadMultiple (UINT32 Lba, UINT32 Blocks, UINT8 *Buffer) {
  return ReadBlocksRaw (Lba, Blocks, Buffer);
}
// CLK_CFG_3 MSDC1 mux only: Linux clk-mux setclr/update sequence.
STATIC BOOLEAN Select26M (VOID) {
  UINT32 V = MmioRead32 (0x10000070U);
  if (V & (1U << 23)) return FALSE;
  if (V & (7U << 16)) {
    MmioWrite32 (0x10000078U, 7U << 16);
    MmioWrite32 (0x10000004U, 1U << 14);
  }
  return (MmioRead32 (0x10000070U) & ((7U << 16) | (1U << 23))) == 0;
}
STATIC BOOLEAN SetClock (UINT32 Divider) {
  UINT32 I, Cfg = MmioRead32 (REG (0));
  Cfg = (Cfg & ~0x7fff00U) | (Divider << 8) | 1U;
  MmioWrite32 (REG (0), Cfg);
  for (I = 0; I < POLL_LIMIT; ++I) {
    Cfg = MmioRead32 (REG (0));
    if ((Cfg & 0x80U) && (Cfg & 0x7fff00U) == (Divider << 8)) return TRUE;
    MicroSecondDelay (1);
  }
  return FALSE;
}
// SCR big endian: SD_BUS_WIDTHS is bits 51:48.
STATIC BOOLEAN ReadScr (UINT8 Scr[8]) {
  UINT32 R;
  if (!CardReady () || (MmioRead32 (REG (0x14)) & 0xffffU) ||
      (MmioRead32 (REG (0x0c)) & DATA_BITS)) { Failure ("scr-preflight"); return FALSE; }
  if (!Command (55, Rca, 1, &R)) return FALSE;
  if ((R & R1_ERRORS) || !(R & (1U << 5))) { Failure ("scr-app-r1"); return FALSE; }
  MmioOr32 (REG (0), 1U << 3);
  MmioWrite32 (REG (0x50), 1);
  if (!CommandRaw (51, 0, 1, (1U << 11) | (8U << 16), &R)) return FALSE;
  if (R & R1_ERRORS) { Failure ("scr-r1"); return FALSE; }
  return Drain (Scr, 8);
}
// An ambiguous response fails closed: never expose mismatched card/host.
STATIC BOOLEAN SetWidth (UINT32 Arg, UINT32 HostWidth) {
  UINT32 R, V;
  if (!Command (55, Rca, 1, &R) || (R & R1_ERRORS) || !(R & (1U << 5))) return FALSE;
  if (!Command (6, Arg, 1, &R) || (R & R1_ERRORS)) return FALSE;
  V = MmioRead32 (REG (0x30));
  MmioWrite32 (REG (0x30), (V & ~(3U << 16)) | (HostWidth << 16));
  return ((MmioRead32 (REG (0x30)) >> 16) & 3U) == HostWidth && CardReady ();
}
STATIC EFI_STATUS EFIAPI SdReset (EFI_BLOCK_IO_PROTOCOL *This, BOOLEAN Extended) {
  BOOLEAN Ready;
  if (This != &BlockIo) return EFI_INVALID_PARAMETER;
  if (!Media.MediaPresent) return EFI_NO_MEDIA;
  if (!AcquireIo ()) return EFI_NOT_READY;
  Ready = !IoFailed && CardReady ();
  ReleaseIo ();
  return Ready ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}
STATIC EFI_STATUS EFIAPI SdRead (EFI_BLOCK_IO_PROTOCOL *This, UINT32 Id, EFI_LBA Lba, UINTN Size, VOID *Buffer) {
  UINTN Blocks, I, Chunk;
  SD_DEADLINE Timing;
  UINT64 Ns;
  EFI_STATUS Status = EFI_SUCCESS;
  if (This != &BlockIo) return EFI_INVALID_PARAMETER;
  if (!Media.MediaPresent) return EFI_NO_MEDIA;
  if (Id != Media.MediaId) return EFI_MEDIA_CHANGED;
  if (!Size) return EFI_SUCCESS;
  if (!Buffer || (UINTN)Buffer > MAX_UINTN - Size) return EFI_INVALID_PARAMETER;
  if (Size % 512) return EFI_BAD_BUFFER_SIZE;
  Blocks = Size / 512;
  if (Lba > Media.LastBlock || Blocks - 1 > Media.LastBlock - Lba ||
      Lba > MAX_UINT32 || Blocks - 1 > MAX_UINT32 - Lba) return EFI_INVALID_PARAMETER;
  if (!AcquireIo ()) return EFI_NOT_READY;
  ++ReadRequests;
  if (IoFailed) {
    STATIC BOOLEAN ReportedLocked;
    if (!ReportedLocked) {
      ReportedLocked = TRUE;
      DEBUG ((DEBUG_WARN, "[U3:SD] read locked lba=%Lu size=%Lu\n", Lba, (UINT64)Size));
    }
    Status = EFI_DEVICE_ERROR;
  }
  for (I = 0; Status == EFI_SUCCESS && I < Blocks; I += Chunk) {
    Chunk = Blocks - I > 128 ? 128 : Blocks - I;
    Timing = Deadline (0);
    if (Chunk == 1) ++Cmd17Count; else ++Cmd18Count;
    if (!(Chunk == 1 ? ReadSector ((UINT32)(Lba + I), (UINT8 *)Buffer + I * 512) :
          ReadMultiple ((UINT32)(Lba + I), (UINT32)Chunk, (UINT8 *)Buffer + I * 512))) {
      DEBUG ((DEBUG_WARN, "[U3:SD] read failed lba=%Lu blocks=%u; locking IO\n", Lba + I, (UINT32)Chunk));
      IoFailed = TRUE;
      Status = EFI_DEVICE_ERROR;
    } else {
      ReadBytes += Chunk * 512;
    }
    Ns = ElapsedNs (&Timing);
    if (Ns > MaxChunkNs) MaxChunkNs = Ns;
  }
  if (Status != EFI_SUCCESS) ++ReadErrors;
  if (ReadBytes >= NextStats || (Status != EFI_SUCCESS && ReadErrors == 1)) {
    DEBUG ((DEBUG_WARN, "[U3:SD] stats req=%Lu bytes=%Lu cmd17=%Lu cmd18=%Lu errors=%Lu max_chunk_ns=%Lu\n",
            ReadRequests, ReadBytes, Cmd17Count, Cmd18Count, ReadErrors, MaxChunkNs));
    NextStats = ReadBytes + 1048576;
  }
  ReleaseIo ();
  return Status;
}
STATIC EFI_STATUS EFIAPI SdWrite (EFI_BLOCK_IO_PROTOCOL *This, UINT32 Id, EFI_LBA Lba, UINTN Size, VOID *Buffer) {
  if (This != &BlockIo) return EFI_INVALID_PARAMETER;
  if (!Media.MediaPresent) return EFI_NO_MEDIA;
  if (Id != Media.MediaId) return EFI_MEDIA_CHANGED;
  if (!Size) return EFI_SUCCESS;
  if (!Buffer || (UINTN)Buffer > MAX_UINTN - Size) return EFI_INVALID_PARAMETER;
  if (Size % 512) return EFI_BAD_BUFFER_SIZE;
  if (Lba > Media.LastBlock || Size / 512 - 1 > Media.LastBlock - Lba) return EFI_INVALID_PARAMETER;
  return EFI_WRITE_PROTECTED;
}
STATIC EFI_STATUS EFIAPI SdFlush (EFI_BLOCK_IO_PROTOCOL *This) {
  if (This != &BlockIo) return EFI_INVALID_PARAMETER;
  if (!Media.MediaPresent) return EFI_NO_MEDIA;
  if (!AcquireIo ()) return EFI_NOT_READY;
  ReleaseIo ();
  return EFI_SUCCESS;
}
STATIC UINT32 Le32 (CONST UINT8 *P) {
  return (UINT32)P[0] | ((UINT32)P[1] << 8) | ((UINT32)P[2] << 16) | ((UINT32)P[3] << 24);
}
STATIC UINT8 FirstSector[512];
STATIC UINT8 Baseline[3][512], Verify[512];
#if defined (ROO_SD_RAW_BENCH) && ROO_SD_RAW_BENCH
STATIC UINT8 BenchBuffer[128 * 512];
#endif
EFI_STATUS EFIAPI
RooMsdcSdEntry (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  UINT32 Hclk, Clock, Cfg, SdCfg, R, Ocr, I, Csd[4], CSize;
  UINT32 Lbas[3], Width = 1;
  UINT8 Scr[8];
#if defined (ROO_SD_RAW_BENCH) && ROO_SD_RAW_BENCH
  UINT64 Start, End, Freq, Elapsed, CounterStart, CounterEnd;
#endif
  UINT64 Sectors;
  EFI_STATUS Status;
  DEBUG ((DEBUG_WARN, "MSDC1 ENTRY\n"));
  Hclk = MmioRead32 (0x10001094U);
  Clock = MmioRead32 (0x100010c8U);
  // clk-mt6765.c ifr3/ifr5 CLR registers, MSDC1 bits only.
  MmioWrite32 (0x1000108cU, 1U << 4);
  MmioWrite32 (0x100010c4U, 1U << 10);
  if ((MmioRead32 (0x10001094U) & (1U << 4)) ||
      (MmioRead32 (0x100010c8U) & (1U << 10))) {
    DEBUG ((DEBUG_WARN, "MSDC1 INIT FAIL gates BLOCKIO_FAIL\n"));
    return EFI_SUCCESS;
  }
  Cfg = MmioRead32 (REG (0));
  SdCfg = MmioRead32 (REG (0x30));
  DEBUG ((DEBUG_WARN, "MSDC1 gates=%08x/%08x cfg=%08x sdc=%08x\n", Hclk, Clock, Cfg, SdCfg));
  if ((MmioRead32 (REG (0x3c)) & 3U) != 0 || (SdCfg & (3U << 16)) != 0) {
    DEBUG ((DEBUG_WARN, "MSDC1 INIT FAIL host busy or not 1-bit BLOCKIO_FAIL\n"));
    return EFI_SUCCESS;
  }
  // Fixed 26 MHz: legacy divider 17 gives 382353 Hz enumeration.
  // After selection divider 1 gives 6.5 MHz, below 25 MHz default speed.
  if (!Select26M () || !SetClock (17)) {
    DEBUG ((DEBUG_WARN, "MSDC1 INIT FAIL clock unstable BLOCKIO_FAIL\n"));
    return EFI_SUCCESS;
  }
  // Polling owns MSDC1 interrupts; ComboA/LK default data timeout is 40.
  MmioWrite32 (REG (0x10), 0);
  MmioWrite32 (REG (0x30), (SdCfg & ~(0xffU << 24)) | (40U << 24));
  if (MmioRead32 (REG (0x10)) != 0 ||
      (MmioRead32 (REG (0x30)) >> 24) != 40U) goto Fail;
  // Roo FDT default drive strength 3; ComboA 3V TDSEL/RDSEL and pulls.
  PinUpdate (0x10002400U, 0x1ffU, 0xdbU);
  PinUpdate (0x100024d0U, 0xfffU, 0);
  PinUpdate (0x10002490U, 0x3ffffU, 0);
  PinUpdate (0x10002450U, 0x3fU, 1);
  PinUpdate (0x10002470U, 0x3fU, 0x3eU);
  PinUpdate (0x10002480U, 0x3fU, 1);
  // pinctrl-mtk-mt6765.h: GPIO29..34, function 1; preserve other pins.
  PinUpdate (0x10005330U, 0x77700000U, 0x11100000U);
  PinUpdate (0x10005340U, 0x00000777U, 0x00000111U);
  if ((MmioRead32 (0x10005330U) & 0x77700000U) != 0x11100000U ||
      (MmioRead32 (0x10005340U) & 0x777U) != 0x111U) goto Fail;
  // MT6357 regulator driver: VMCH selector 3, VMC selector 0xb00,
  // enable bit 0. Follow ComboA's VMCH-first 3 ms sequence.
  if (!PmicUpdate (0x1c38, 0x700, 0x300) ||
      !PmicUpdate (0x1ac4, 1, 1)) goto Fail;
  MicroSecondDelay (3000);
  if (!PmicUpdate (0x1c3c, 0xf00, 0xb00) ||
      !PmicUpdate (0x1ab0, 1, 1)) goto Fail;
  MicroSecondDelay (1000);
  DEBUG ((DEBUG_WARN, "MSDC1 INIT diagnostic\n"));
  if (!Command (0, 0, 0, &R) || !Command (8, 0x1aa, 1, &R) || (R & 0xfffU) != 0x1aaU) goto Fail;
  Ocr = 0;
  for (I = 0; I < 100; ++I) {
    if (!Command (55, 0, 1, &R) || (R & 0xfff9a080U) || !(R & (1U << 5))) goto Fail;
    if (!Command (41, 0x40ff8000U, 3, &Ocr)) goto Fail;
    if (Ocr & 0x80000000U) break;
    { UINT32 J; for (J = 0; J < POLL_LIMIT; ++J) (VOID)MmioRead32 (REG (0x3c)); }
  }
  DEBUG ((DEBUG_WARN, "MSDC1 OCR=%08x RCA=unknown\n", Ocr));
  if (!(Ocr & 0x80000000U)) goto Fail;
  if (!(Ocr & (1U << 30))) {
    DEBUG ((DEBUG_WARN, "MSDC1 SDSC unsupported\n"));
    goto Fail;
  }
  if (!Command (2, 0, 2, &R) || !Command (3, 0, 1, &R)) goto Fail;
  if ((R & 0xe000U) || !(R & 0xffff0000U)) goto Fail;
  Rca = R & 0xffff0000U;
  if (!Command (9, Rca, 2, &R)) goto Fail;
  Csd[0] = MmioRead32 (REG (0x4c));
  Csd[1] = MmioRead32 (REG (0x48));
  Csd[2] = MmioRead32 (REG (0x44));
  Csd[3] = MmioRead32 (REG (0x40));
  if ((Csd[0] >> 30) != 1) goto Fail;
  CSize = ((Csd[1] & 0x3fU) << 16) | (Csd[2] >> 16);
  Sectors = ((UINT64)CSize + 1) * 1024;
  Media.LastBlock = Sectors - 1;
  DEBUG ((DEBUG_WARN, "MSDC1 RCA=%08x CSD=%08x %08x %08x %08x sectors=%Lu\n", Rca, Csd[0], Csd[1], Csd[2], Csd[3], Sectors));
  if (!Command (7, Rca, 1, &R) || (R & R1_ERRORS) || !CardReady ()) goto Fail;
  if (!ReadSector (0, FirstSector)) goto Fail;
  DEBUG ((DEBUG_WARN, "MSDC1 CMD17 READ_OK lba=0 bytes=512 signature=%02x%02x\n", FirstSector[510], FirstSector[511]));
  Lbas[0] = 0; Lbas[1] = 1; Lbas[2] = (UINT32)(Sectors - 1);
  CopyMem (Baseline[0], FirstSector, 512);
  for (I = 1; I < 3; ++I) if (!ReadSector (Lbas[I], Baseline[I])) goto Fail;
  // A failed data transfer can leave FIFO/data state uncertain: fail closed.
  if (!ReadScr (Scr)) goto Fail;
  DEBUG ((DEBUG_WARN, "MSDC1 SCR=%02x%02x%02x%02x%02x%02x%02x%02x widths=%x\n",
          Scr[0], Scr[1], Scr[2], Scr[3], Scr[4], Scr[5], Scr[6], Scr[7], Scr[1] & 15));
  if ((Scr[0] >> 4) != 0 || !(Scr[1] & 1)) goto Fail;
  if (Scr[1] & 4) {
    if (!SetWidth (2, 1)) goto Fail;
    Width = 4;
  }
  if (!SetClock (1)) goto Fail;
  for (I = 0; I < 3; ++I) {
    if (!ReadSector (Lbas[I], Verify)) goto Fail;
    if (CompareMem (Baseline[I], Verify, 512) != 0) {
      DEBUG ((DEBUG_WARN, "MSDC1 verify mismatch lba=%u; fail closed\n", Lbas[I]));
      goto Fail;
    }
  }
  DEBUG ((DEBUG_WARN, "MSDC1 SPEED parent=26000000 clock=%u max=25000000 width=%u READ_OK verified=3\n",
          (MmioRead32 (REG (0)) & 0x7fff00U) == (17U << 8) ? 382352U : 6500000U, Width));
#if defined (ROO_SD_RAW_BENCH) && ROO_SD_RAW_BENCH
  Freq = GetPerformanceCounterProperties (&CounterStart, &CounterEnd);
  Start = GetPerformanceCounter ();
  for (I = 0; I < 128 && I < Sectors; ++I) {
    if (!ReadSector (I, Verify)) goto Fail;
    if (I < 2 && CompareMem (Baseline[I], Verify, 512)) goto Fail;
  }
  End = GetPerformanceCounter ();
  if (CounterEnd >= CounterStart)
    Elapsed = End >= Start ? End - Start : (CounterEnd - Start) + (End - CounterStart) + 1;
  else
    Elapsed = Start >= End ? Start - End : (Start - CounterEnd) + (CounterStart - End) + 1;
  Elapsed = GetTimeInNanoSecond (Elapsed);
  DEBUG ((DEBUG_WARN, "MSDC1 BENCH single bytes=%u ns=%Lu counter_hz=%Lu READ_OK\n", I * 512, Elapsed, Freq));
  Start = GetPerformanceCounter ();
  if (!ReadMultiple (0, 128, BenchBuffer)) goto Fail;
  End = GetPerformanceCounter ();
  if (CompareMem (Baseline[0], BenchBuffer, 512) ||
      CompareMem (Baseline[1], BenchBuffer + 512, 512)) goto Fail;
  if (CounterEnd >= CounterStart)
    Elapsed = End >= Start ? End - Start : (CounterEnd - Start) + (End - CounterStart) + 1;
  else
    Elapsed = Start >= End ? Start - End : (Start - CounterEnd) + (CounterStart - End) + 1;
  DEBUG ((DEBUG_WARN, "MSDC1 BENCH multi bytes=65536 ns=%Lu counter_hz=%Lu READ_OK\n",
          GetTimeInNanoSecond (Elapsed), Freq));
#endif

  for (I = 0; I < 4; ++I) {
    UINT8 *P = FirstSector + 446 + I * 16;
    UINT32 Start = Le32 (P + 8), Count = Le32 (P + 12);
    DEBUG ((DEBUG_WARN, "MSDC1 MBR%u type=%02x start=%u count=%u in_range=%u\n", I, P[4], Start, Count,
            Count != 0 && (UINT64)Start + Count <= Sectors));
  }
  BlockIo.Revision = EFI_BLOCK_IO_PROTOCOL_REVISION2;
  BlockIo.Media = &Media;
  BlockIo.Reset = SdReset;
  BlockIo.ReadBlocks = SdRead;
  BlockIo.WriteBlocks = SdWrite;
  BlockIo.FlushBlocks = SdFlush;
  Status = gBS->InstallMultipleProtocolInterfaces (&BlockHandle,
    &gEfiDevicePathProtocolGuid, &DevicePath, &gEfiBlockIoProtocolGuid, &BlockIo, NULL);
  DEBUG ((DEBUG_WARN, "MSDC1 BlockIo install status=%r\n", Status));
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "MSDC1 BlockIo install failed %r\n", Status));
    goto Fail;
  }
  DEBUG ((DEBUG_WARN, "MSDC1 BLOCKIO_READY readonly removable; no hotplug until reboot\n"));
  return EFI_SUCCESS;
Fail:
  DEBUG ((DEBUG_WARN, "MSDC1 INIT failed BLOCKIO_FAIL\n"));
  return EFI_SUCCESS;
}
