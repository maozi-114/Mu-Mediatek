#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/SerialPortLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>

// Register layout and single-block PIO: MT6762 kernel ComboA sd.c/msdc_reg.h.
// This is an inherited, exclusively owned host; never reset or reinitialize it.
#define MSDC_BASE       0x11230000U
#define REG(Offset)     (MSDC_BASE + (Offset))
#define CMD_READY       (1U << 8)
#define CMD_ERRORS      ((1U << 9) | (1U << 10))
#define DATA_DONE       (1U << 12)
#define DATA_ERRORS     ((1U << 14) | (1U << 15))
#define CMD_INTERRUPTS  (CMD_READY | CMD_ERRORS)
#define DATA_INTERRUPTS (DATA_DONE | DATA_ERRORS)
#define R1_ERRORS       0xFFF9A080U
#define MAX_READ_BLOCKS 128U

// Inclusive performance-counter bounds, including a single counter wrap.
typedef struct {
  UINT64 Start, Low, High;
  BOOLEAN Up;
} EMMC_CLOCK;

STATIC EMMC_CLOCK
StartClock (VOID)
{
  EMMC_CLOCK C;
  UINT64 A, B;
  GetPerformanceCounterProperties (&A, &B);
  C.Up = B >= A;
  C.Low = C.Up ? A : B;
  C.High = C.Up ? B : A;
  C.Start = GetPerformanceCounter ();
  return C;
}

STATIC UINT64
ElapsedNs (CONST EMMC_CLOCK *C)
{
  UINT64 Now = GetPerformanceCounter (), Ticks;
  if (C->Up) {
    Ticks = Now >= C->Start ? Now - C->Start :
            (C->High - C->Start) + (Now - C->Low) + 1;
  } else {
    Ticks = Now <= C->Start ? C->Start - Now :
            (C->Start - C->Low) + (C->High - Now) + 1;
  }
  return GetTimeInNanoSecond (Ticks);
}

STATIC UINT64 ReadRequests, ReadBytes, ReadNs, ReadErrors, Cmd17Count, Cmd18Count;
STATIC UINT64 NextStats = 8ULL * 1024 * 1024;

STATIC
BOOLEAN
CardReady (UINT32 R1)
{
  return ((R1 & R1_ERRORS) == 0) && ((R1 & (1U << 8)) != 0) &&
         (((R1 >> 9) & 15U) == 4U);
}

STATIC
BOOLEAN
SendCommand (UINT32 Command, UINT32 Argument, UINT32 *Response)
{
  UINT32 Pending;
  EMMC_CLOCK Clock = StartClock ();

  if ((MmioRead32 (REG (0x3c)) & 3U) != 0 || MmioRead32 (REG (0x0c)) != 0) {
    DEBUG ((DEBUG_WARN, "MSDC0 CMD%u refused: host busy or pending INT\n", Command & 63U));
    return FALSE;
  }
  MmioWrite32 (REG (0x38), Argument);
  MmioWrite32 (REG (0x34), Command);
  Pending = 0;
  for (;;) {
    Pending = MmioRead32 (REG (0x0c)) & CMD_INTERRUPTS;
    if (Pending != 0 || ElapsedNs (&Clock) >= 1000000000ULL) {
      break;
    }
    MicroSecondDelay (1);
  }
  if (Pending == 0) {
    DEBUG ((DEBUG_WARN, "MSDC0 CMD%u timeout INT=%08x STS=%08x\n", Command & 63U,
            MmioRead32 (REG (0x0c)), MmioRead32 (REG (0x3c))));
    return FALSE;
  }
  *Response = MmioRead32 (REG (0x40));
  MmioWrite32 (REG (0x0c), Pending);
  DEBUG (((Pending == CMD_READY && ((*Response & R1_ERRORS) == 0)) ? DEBUG_VERBOSE : DEBUG_WARN, "MSDC0 CMD%u INT=%08x R1=%08x\n", Command & 63U, Pending, *Response));
  return Pending == CMD_READY && ((*Response & R1_ERRORS) == 0);
}

STATIC
BOOLEAN
ReadBlock (UINT32 Opcode, UINT32 Argument, UINT8 *Buffer)
{
  UINT32 Pending, Response, Count, Word, Bytes, Before;
  BOOLEAN Done;
  EMMC_CLOCK Clock;

  if ((MmioRead32 (REG (0x14)) & 0xffffU) != 0) {
    DEBUG ((DEBUG_WARN, "MSDC0 single-block refused: FIFO not empty\n"));
    return FALSE;
  }
  // No reset/FIFO clear: set only PIO and the one-block transfer count.
  MmioOr32 (REG (0x00), 1U << 3);
  MmioWrite32 (REG (0x50), 1);
  DEBUG ((DEBUG_VERBOSE, "MSDC0 single-block PIO begin\n"));
  if (!SendCommand (Opcode | (1U << 7) | (1U << 11) | (512U << 16), Argument, &Response)) {
    return FALSE;
  }
  Done = FALSE;
  Bytes = 0;
  Clock = StartClock ();
  for (;;) {
    if (ElapsedNs (&Clock) >= 1000000000ULL) {
      break;
    }
    Pending = MmioRead32 (REG (0x0c)) & DATA_INTERRUPTS;
    if (Pending != 0) {
      MmioWrite32 (REG (0x0c), Pending);
      if ((Pending & DATA_ERRORS) != 0) {
        DEBUG ((DEBUG_WARN, "MSDC0 single-block data error INT=%08x bytes=%u\n", Pending, Bytes));
        return FALSE;
      }
      Done = Done || ((Pending & DATA_DONE) != 0);
    }
    Before = Bytes;
    Count = MmioRead32 (REG (0x14)) & 0xffU;
    while (Count >= 4 && Bytes < 512) {
      Word = MmioRead32 (REG (0x1c));
      Buffer[Bytes++] = (UINT8)Word;
      Buffer[Bytes++] = (UINT8)(Word >> 8);
      Buffer[Bytes++] = (UINT8)(Word >> 16);
      Buffer[Bytes++] = (UINT8)(Word >> 24);
      Count -= 4;
    }
    if (Done && Bytes == 512) {
      DEBUG ((DEBUG_VERBOSE, "MSDC0 single-block data complete bytes=%u\n", Bytes));
      return TRUE;
    }
    if (Before == Bytes) {
      MicroSecondDelay (1);
    }
  }
  DEBUG ((DEBUG_WARN, "MSDC0 single-block data timeout bytes=%u done=%u INT=%08x STS=%08x FIFO=%08x\n",
          Bytes, Done, MmioRead32 (REG (0x0c)), MmioRead32 (REG (0x3c)), MmioRead32 (REG (0x14))));
  return FALSE;
}

// eMMC CMD23 gives CMD18 an exact block count (JEDEC; LK mmc_core.c
// mmc_set_blk_count). No automatic command, clock, tuning or partition change.
STATIC BOOLEAN
ReadMultiple (UINT32 Lba, UINT32 Blocks, UINT8 *Buffer)
{
  UINT32 Response, Pending, Count, Word, Bytes, Before, Total;
  BOOLEAN Done;
  EMMC_CLOCK Clock;

  if (Blocks < 2 || Blocks > MAX_READ_BLOCKS ||
      (MmioRead32 (REG (0x14)) & 0xffffU) != 0) {
    return FALSE;
  }
  if (!SendCommand (13U | (1U << 7), 1U << 16, &Response) ||
      !CardReady (Response) ||
      !SendCommand (23U | (1U << 7), Blocks, &Response)) {
    return FALSE;
  }
  MmioOr32 (REG (0x00), 1U << 3);
  MmioWrite32 (REG (0x50), Blocks);
  ++Cmd18Count;
  // LK msdc.c: dtype=2 at bit11 for CMD18, R1=1 at bit7.
  if (!SendCommand (18U | (1U << 7) | (2U << 11) | (512U << 16), Lba, &Response)) {
    return FALSE;
  }
  Total = Blocks * 512U;
  Bytes = 0;
  Done = FALSE;
  Clock = StartClock ();
  for (;;) {
    Pending = MmioRead32 (REG (0x0c)) & DATA_INTERRUPTS;
    if (Pending != 0) {
      MmioWrite32 (REG (0x0c), Pending);
      if ((Pending & DATA_ERRORS) != 0) {
        DEBUG ((DEBUG_ERROR, "[U3:EMMC] data error lba=%u blocks=%u bytes=%u int=%08x\n",
                Lba, Blocks, Bytes, Pending));
        return FALSE;
      }
      Done = Done || ((Pending & DATA_DONE) != 0);
    }
    Before = Bytes;
    Count = MmioRead32 (REG (0x14)) & 0xffU;
    while (Count >= 4 && Bytes < Total) {
      Word = MmioRead32 (REG (0x1c));
      Buffer[Bytes++] = (UINT8)Word;
      Buffer[Bytes++] = (UINT8)(Word >> 8);
      Buffer[Bytes++] = (UINT8)(Word >> 16);
      Buffer[Bytes++] = (UINT8)(Word >> 24);
      Count -= 4;
    }
    if (ElapsedNs (&Clock) >= 2000000000ULL) {
      DEBUG ((DEBUG_ERROR, "[U3:EMMC] data timeout lba=%u blocks=%u bytes=%u done=%u\n",
              Lba, Blocks, Bytes, Done));
      return FALSE;
    }
    if (Done && Bytes == Total) {
      break;
    }
    if (Bytes == Before) {
      MicroSecondDelay (1);
    }
  }
  // CMD23 terminates the card transfer. Verify idle and TRAN before reuse;
  // a failed transfer is latched by RooRead, never retried as single-block IO.
  Clock = StartClock ();
  while ((MmioRead32 (REG (0x3c)) & 3U) != 0) {
    if (ElapsedNs (&Clock) >= 1000000000ULL) {
      return FALSE;
    }
    MicroSecondDelay (1);
  }
  return (MmioRead32 (REG (0x14)) & 0xffffU) == 0 &&
         SendCommand (13U | (1U << 7), 1U << 16, &Response) &&
         CardReady (Response);
}

// LK msdc_reg.h: TXCNT bits 23:16 and TXDATA at 0x18; msdc.c uses
// 128-byte bursts only when TX FIFO is empty. Never reset on failure.
STATIC BOOLEAN
WaitCardReady (VOID)
{
  EMMC_CLOCK Clock = StartClock ();
  UINT32 Response, State;
  for (;;) {
    if (ElapsedNs (&Clock) >= 5000000000ULL) return FALSE;
    if ((MmioRead32 (REG (0x3c)) & 3U) != 0) {
      MicroSecondDelay (10);
      continue;
    }
    if (!SendCommand (13U | (1U << 7), 1U << 16, &Response)) return FALSE;
    if (CardReady (Response)) return TRUE;
    State = (Response >> 9) & 15U;
    if (State != 7U && State != 6U && State != 4U) return FALSE;
    MicroSecondDelay (100);
  }
}

STATIC BOOLEAN
WriteChunk (UINT32 Lba, UINT32 Blocks, CONST UINT8 *Buffer)
{
  UINT32 Response, Pending, Bytes = 0, Total = Blocks * 512U, N, Word;
  BOOLEAN Done = FALSE;
  EMMC_CLOCK Clock;
  if (Blocks == 0 || Blocks > MAX_READ_BLOCKS ||
      (MmioRead32 (REG (0x14)) & 0x00ff00ffU) != 0 || !WaitCardReady ()) return FALSE;
  if (Blocks > 1 && !SendCommand (23U | (1U << 7), Blocks, &Response)) return FALSE;
  MmioOr32 (REG (0x00), 1U << 3);
  MmioWrite32 (REG (0x50), Blocks);
  if (!SendCommand ((Blocks == 1 ? 24U : 25U) | (1U << 7) |
                    ((Blocks == 1 ? 1U : 2U) << 11) | (1U << 13) |
                    (512U << 16), Lba, &Response)) return FALSE;
  Clock = StartClock ();
  for (;;) {
    if (ElapsedNs (&Clock) >= 5000000000ULL) return FALSE;
    Pending = MmioRead32 (REG (0x0c)) & DATA_INTERRUPTS;
    if (Pending != 0) {
      MmioWrite32 (REG (0x0c), Pending);
      if ((Pending & DATA_ERRORS) != 0) return FALSE;
      Done = Done || ((Pending & DATA_DONE) != 0);
      if (Done && Bytes != Total) return FALSE;
    }
    if (Done) break;
    if (Bytes < Total && (MmioRead32 (REG (0x14)) & 0x00ff0000U) == 0) {
      N = Total - Bytes > 128U ? 128U : Total - Bytes;
      while (N != 0) {
        Word = (UINT32)Buffer[Bytes] | ((UINT32)Buffer[Bytes + 1] << 8) |
               ((UINT32)Buffer[Bytes + 2] << 16) | ((UINT32)Buffer[Bytes + 3] << 24);
        MmioWrite32 (REG (0x18), Word);
        Bytes += 4; N -= 4;
      }
    } else MicroSecondDelay (1);
  }
  return WaitCardReady () && (MmioRead32 (REG (0x14)) & 0x00ff00ffU) == 0;
}

#define PE_FIRST 0x36207c0ULL
#define PE_BLOCKS 0x400000ULL
// Fixed diagnostic limits: no allocation and no unbounded media-controlled reads.
#define GPT_MAX_BYTES 65536U
STATIC EFI_BLOCK_IO_MEDIA Media = {
  .MediaId = 1, .MediaPresent = TRUE, .ReadOnly = TRUE,
  .BlockSize = 512, .IoAlign = 1, .LogicalBlocksPerPhysicalBlock = 1
};
STATIC EFI_BLOCK_IO_PROTOCOL BlockIo;
STATIC EFI_HANDLE BlockHandle;
STATIC BOOLEAN IoBusy;
// A failed transaction may leave controller/card state uncertain until reboot.
STATIC BOOLEAN IoFailed;
STATIC BOOLEAN WriteGate;
STATIC UINT64 WriteRequests, WriteBytes, WriteErrors;
STATIC UINT64 NextWriteStats = 8ULL * 1024 * 1024;
STATIC struct {
  VENDOR_DEVICE_PATH Vendor;
  EFI_DEVICE_PATH_PROTOCOL End;
} DevicePath = {
  { { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 } },
    { 0x3783c129, 0xe3cd, 0x43df, { 0xa7, 0x63, 0x8b, 0x18, 0xd5, 0xe4, 0x8c, 0x61 } } },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

STATIC BOOLEAN ReadSector (UINT32 Lba, UINT8 *Buffer);

STATIC BOOLEAN
AcquireIo (VOID)
{
  EFI_TPL OldTpl;
  BOOLEAN Acquired;
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  Acquired = !IoBusy;
  if (Acquired) IoBusy = TRUE;
  gBS->RestoreTPL (OldTpl);
  return Acquired;
}

STATIC VOID
ReleaseIo (VOID)
{
  EFI_TPL OldTpl;
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  IoBusy = FALSE;
  gBS->RestoreTPL (OldTpl);
}

STATIC EFI_STATUS EFIAPI
RooReset (EFI_BLOCK_IO_PROTOCOL *This, BOOLEAN ExtendedVerification)
{
  UINT32 Response;
  BOOLEAN Ready;
  if (This != &BlockIo) return EFI_INVALID_PARAMETER;
  if (!Media.MediaPresent) return EFI_NO_MEDIA;
  if (!AcquireIo ()) return EFI_NOT_READY;
  Ready = !IoFailed && SendCommand ((1U << 7) | 13U, 1U << 16, &Response) && CardReady (Response);
  if (!Ready) IoFailed = TRUE;
  ReleaseIo ();
  return Ready ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

STATIC EFI_STATUS EFIAPI
RooRead (EFI_BLOCK_IO_PROTOCOL *This, UINT32 MediaId, EFI_LBA Lba,
         UINTN BufferSize, VOID *Buffer)
{
  UINTN Blocks, Index;
  UINT32 Chunk;
  EMMC_CLOCK Clock;
  EFI_STATUS Status;
  if (This != &BlockIo) return EFI_INVALID_PARAMETER;
  if (!Media.MediaPresent) return EFI_NO_MEDIA;
  if (MediaId != Media.MediaId) return EFI_MEDIA_CHANGED;
  if (BufferSize == 0) return EFI_SUCCESS;
  if (Buffer == NULL) return EFI_INVALID_PARAMETER;
  if (BufferSize % Media.BlockSize != 0) return EFI_BAD_BUFFER_SIZE;
  Blocks = BufferSize / Media.BlockSize;
  if (Lba > Media.LastBlock || Blocks - 1 > Media.LastBlock - Lba)
    return EFI_INVALID_PARAMETER;
  if (!AcquireIo ()) return EFI_NOT_READY;
  Clock = StartClock ();
  ++ReadRequests;
  Status = IoFailed ? EFI_DEVICE_ERROR : EFI_SUCCESS;
  Index = 0;
  while (!EFI_ERROR (Status) && Index < Blocks) {
    Chunk = (UINT32)((Blocks - Index > MAX_READ_BLOCKS) ? MAX_READ_BLOCKS : Blocks - Index);
    if (Lba + Index > 0xffffffffULL || Chunk - 1U > 0xffffffffULL - (Lba + Index)) {
      Status = EFI_INVALID_PARAMETER;
      break;
    }
    if (Chunk == 1) {
      ++Cmd17Count;
    }
    if (!(Chunk == 1 ?
          ReadSector ((UINT32)(Lba + Index), (UINT8 *)Buffer + Index * Media.BlockSize) :
          ReadMultiple ((UINT32)(Lba + Index), Chunk, (UINT8 *)Buffer + Index * Media.BlockSize))) {
      IoFailed = TRUE;
      Status = EFI_DEVICE_ERROR;
      ++ReadErrors;
      DEBUG ((DEBUG_ERROR, "[U3:EMMC] read failed lba=%Lu blocks=%u sts=%08x int=%08x\n",
              Lba + Index, Chunk, MmioRead32 (REG (0x3c)), MmioRead32 (REG (0x0c))));
      break;
    }
    Index += Chunk;
    ReadBytes += (UINT64)Chunk * 512;
  }
  ReadNs += ElapsedNs (&Clock);
  if (ReadBytes >= NextStats || EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "[U3:EMMC] req=%Lu bytes=%Lu cmd17=%Lu cmd18=%Lu errors=%Lu ms=%Lu KiB/s=%Lu\n",
            ReadRequests, ReadBytes, Cmd17Count, Cmd18Count, ReadErrors,
            ReadNs / 1000000, ReadNs < 1000 ? 0 :
            (ReadBytes * 1000000ULL) / (ReadNs / 1000) / 1024));
    NextStats = ReadBytes + 8ULL * 1024 * 1024;
  }
  ReleaseIo ();
  return Status;
}

STATIC EFI_STATUS EFIAPI
RooWrite (EFI_BLOCK_IO_PROTOCOL *This, UINT32 MediaId, EFI_LBA Lba,
          UINTN BufferSize, VOID *Buffer)
{
  if (This != &BlockIo) return EFI_INVALID_PARAMETER;
  if (!Media.MediaPresent) return EFI_NO_MEDIA;
  if (MediaId != Media.MediaId) return EFI_MEDIA_CHANGED;
  if (BufferSize == 0) return EFI_SUCCESS;
  if (Buffer == NULL) return EFI_INVALID_PARAMETER;
  if (BufferSize % Media.BlockSize != 0) return EFI_BAD_BUFFER_SIZE;
  UINTN Blocks, Index;
  UINT32 Chunk;
  EFI_STATUS Status;
  Blocks = BufferSize / Media.BlockSize;
  if (!WriteGate || Media.ReadOnly || Lba < PE_FIRST || Lba >= PE_FIRST + PE_BLOCKS ||
      Blocks > PE_FIRST + PE_BLOCKS - Lba) return EFI_WRITE_PROTECTED;
  if (Lba > Media.LastBlock || Blocks - 1 > Media.LastBlock - Lba) return EFI_WRITE_PROTECTED;
  if (!AcquireIo ()) return EFI_NOT_READY;
  ++WriteRequests;
  Status = IoFailed ? EFI_DEVICE_ERROR : EFI_SUCCESS;
  for (Index = 0; !EFI_ERROR (Status) && Index < Blocks; Index += Chunk) {
    Chunk = (UINT32)(Blocks - Index > MAX_READ_BLOCKS ? MAX_READ_BLOCKS : Blocks - Index);
    if (!WriteChunk ((UINT32)(Lba + Index), Chunk, (CONST UINT8 *)Buffer + Index * 512)) {
      IoFailed = TRUE;
      Status = EFI_DEVICE_ERROR;
      break;
    }
    WriteBytes += (UINT64)Chunk * 512;
  }
  if (EFI_ERROR (Status)) ++WriteErrors;
  if (WriteBytes >= NextWriteStats || EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "[U3:EMMC] write req=%Lu bytes=%Lu errors=%Lu\n", WriteRequests, WriteBytes, WriteErrors));
    NextWriteStats = WriteBytes + 8ULL * 1024 * 1024;
  }
  ReleaseIo ();
  return Status;
}

STATIC EFI_STATUS EFIAPI
RooFlush (EFI_BLOCK_IO_PROTOCOL *This)
{
  if (This != &BlockIo) return EFI_INVALID_PARAMETER;
  if (!Media.MediaPresent) return EFI_NO_MEDIA;
  BOOLEAN Ready;
  if (!AcquireIo ()) return EFI_NOT_READY;
  // Writable media is exposed only with CACHE_CTRL disabled. No CMD6 is
  // issued: cards with enabled or unknown cache remain strictly read-only.
  Ready = !IoFailed && WaitCardReady ();
  if (!Ready) IoFailed = TRUE;
  ReleaseIo ();
  return Ready ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}
STATIC UINT8 GptEntries[GPT_MAX_BYTES];
STATIC UINT8 GptHeader[512];

STATIC UINT32 Le32 (CONST UINT8 *P) {
  return (UINT32)P[0] | ((UINT32)P[1] << 8) | ((UINT32)P[2] << 16) | ((UINT32)P[3] << 24);
}
STATIC UINT64 Le64 (CONST UINT8 *P) {
  return (UINT64)Le32 (P) | ((UINT64)Le32 (P + 4) << 32);
}
STATIC BOOLEAN ReadSector (UINT32 Lba, UINT8 *Buffer) {
  UINT32 Response;
  return SendCommand (13U | (1U << 7), 1U << 16, &Response) && CardReady (Response) &&
         ReadBlock (17, Lba, Buffer);
}
STATIC BOOLEAN ReportGpt (UINT32 Sectors) {
  UINT32 HeaderSize, SavedCrc, Crc, Count, Size, Bytes, Blocks, I, J;
  UINT64 ArrayLba, FirstUsable, LastUsable, First, Last;
  UINT8 *Entry;
  CHAR16 Name[37];
  STATIC CONST UINT8 Signature[8] = { 'E','F','I',' ','P','A','R','T' };

  if (!ReadSector (1, GptHeader)) goto Invalid;
  for (I = 0; I < 8; ++I) if (GptHeader[I] != Signature[I]) goto Invalid;
  HeaderSize = Le32 (GptHeader + 12);
  if (Le32 (GptHeader + 8) != 0x00010000U || HeaderSize < 92 || HeaderSize > 512 ||
      Le32 (GptHeader + 20) != 0 || Le64 (GptHeader + 24) != 1 ||
      Le64 (GptHeader + 32) != (UINT64)Sectors - 1) goto Invalid;
  SavedCrc = Le32 (GptHeader + 16);
  for (I = 16; I < 20; ++I) GptHeader[I] = 0;
  if (EFI_ERROR (gBS->CalculateCrc32 (GptHeader, HeaderSize, &Crc)) || Crc != SavedCrc) goto Invalid;
  FirstUsable = Le64 (GptHeader + 40); LastUsable = Le64 (GptHeader + 48);
  ArrayLba = Le64 (GptHeader + 72); Count = Le32 (GptHeader + 80); Size = Le32 (GptHeader + 84);
  if (Count == 0 || Count > 128 || Size < 128 || Size > 512 || (Size & 7) != 0) goto Invalid;
  Bytes = Count * Size; Blocks = (Bytes + 511) / 512;
  if (FirstUsable < 2 || FirstUsable > LastUsable || LastUsable >= (UINT64)Sectors - 1 ||
      ArrayLba < 2 || ArrayLba >= Sectors || Blocks > Sectors - ArrayLba ||
      ArrayLba + Blocks > FirstUsable) goto Invalid;
  for (I = 0; I < Blocks; ++I)
    if (!ReadSector ((UINT32)ArrayLba + I, GptEntries + I * 512)) goto Invalid;
  if (EFI_ERROR (gBS->CalculateCrc32 (GptEntries, Bytes, &Crc)) || Crc != Le32 (GptHeader + 88)) goto Invalid;
  // Validate all entries before printing, so partial lists are never reported.
  for (I = 0; I < Count; ++I) {
    Entry = GptEntries + I * Size;
    for (J = 0; J < 16 && Entry[J] == 0; ++J) {}
    if (J == 16) continue;
    First = Le64 (Entry + 32); Last = Le64 (Entry + 40);
    if (First < FirstUsable || First > Last || Last > LastUsable) goto Invalid;
  }
  if (Count >= 48) {
    STATIC CONST UINT8 PeName[] = { 'U',0,'3',0,'_',0,'P',0,'E',0 };
    Entry = GptEntries + 47 * Size;
    for (J = 0; J < 16 && Entry[J] == 0; ++J) {}
    if (J != 16 && Le64 (Entry + 32) == PE_FIRST &&
        Le64 (Entry + 40) == PE_FIRST + PE_BLOCKS - 1) {
      for (J = 0; J < sizeof (PeName) && Entry[56 + J] == PeName[J]; ++J) {}
      if (J == sizeof (PeName)) {
        for (J = sizeof (PeName); J < 72 && Entry[56 + J] == 0; ++J) {}
        if (J == 72) WriteGate = TRUE;
      }
    }
  }
  DEBUG ((DEBUG_WARN, "MSDC0 GPT validated entries=%u\n", Count));
  for (I = 0; I < Count; ++I) {
    Entry = GptEntries + I * Size;
    for (J = 0; J < 16 && Entry[J] == 0; ++J) {}
    if (J == 16) continue;
    for (J = 0; J < 36; ++J) Name[J] = (CHAR16)(Entry[56 + J * 2] | ((UINT16)Entry[57 + J * 2] << 8));
    Name[36] = 0;
    DEBUG ((DEBUG_WARN, "MSDC0 GPT %u name=%s first=%Lu last=%Lu\n", I + 1, Name,
            Le64 (Entry + 32), Le64 (Entry + 40)));
  }
  DEBUG ((DEBUG_WARN, "MSDC0 GPT end\n"));
  return TRUE;
Invalid:
  DEBUG ((DEBUG_WARN, "MSDC0 GPT unavailable or invalid; no partition list\n"));
  return FALSE;
}

STATIC VOID
DirectMark (IN CONST CHAR8 *Text)
{
  UINTN Length = 0;
  while (Text[Length] != '\0') ++Length;
  SerialPortWrite ((UINT8 *)Text, Length);
}

EFI_STATUS
EFIAPI
RooMsdcSnapshotEntry (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  UINT32 Cfg, Int, Inten, SdcSts, Response, Sectors;
  UINT8 ExtCsd[512];
  EFI_STATUS Status;

  DirectMark ("[U3:MSDC:ENTRY]\r\n");
  DEBUG ((DEBUG_WARN, "MSDC0 snapshot begin (inherited clock/access state unknown)\n"));
  Cfg = MmioRead32 (REG (0x00));
  Int = MmioRead32 (REG (0x0c));
  Inten = MmioRead32 (REG (0x10));
  SdcSts = MmioRead32 (REG (0x3c));
  DEBUG ((DEBUG_WARN, "MSDC0 CFG=%08x IOCON=%08x PS=%08x INT=%08x INTEN=%08x\n",
          Cfg, MmioRead32 (REG (0x04)), MmioRead32 (REG (0x08)), Int, Inten));
  DEBUG ((DEBUG_WARN, "MSDC0 FIFOCS=%08x SDC_CFG=%08x SDC_STS=%08x\n",
          MmioRead32 (REG (0x14)), MmioRead32 (REG (0x30)), SdcSts));
  if (((Cfg & ((1U << 0) | (1U << 7))) != ((1U << 0) | (1U << 7))) ||
      (Int != 0) || (Inten != 0) || ((SdcSts & 3U) != 0)) {
    DEBUG ((DEBUG_WARN, "MSDC0 probe skipped: host not idle/stable or interrupts pending/enabled\n"));
    DirectMark ("[U3:MSDC:EXIT:HOST]\r\n");
    return EFI_SUCCESS;
  }
  DEBUG ((DEBUG_WARN, "MSDC0 CMD13 RCA=1 begin\n"));
  if (!SendCommand ((1U << 7) | 13U, 1U << 16, &Response) || !CardReady (Response)) {
    DEBUG ((DEBUG_WARN, "MSDC0 CMD13 failed or card not ready in TRAN; no BlockIo/GPT\n"));
    DirectMark ("[U3:MSDC:EXIT:CMD13]\r\n");
    return EFI_SUCCESS;
  }
  DEBUG ((DEBUG_WARN, "MSDC0 CMD13 RCA=1 state=%u ready=%u\n", (Response >> 9) & 15U, (Response >> 8) & 1U));
  if (!ReadBlock (8, 0, ExtCsd)) {
    DEBUG ((DEBUG_WARN, "MSDC0 EXT_CSD unavailable; no BlockIo/GPT\n"));
    DirectMark ("[U3:MSDC:EXIT:EXTCSD]\r\n");
    return EFI_SUCCESS;
  }
  Sectors = (UINT32)ExtCsd[212] | ((UINT32)ExtCsd[213] << 8) |
            ((UINT32)ExtCsd[214] << 16) | ((UINT32)ExtCsd[215] << 24);
  DEBUG ((DEBUG_WARN, "MSDC0 EXT_CSD SEC_COUNT=%u PARTITION_CONFIG=%02x access=%u\n",
          Sectors, ExtCsd[179], ExtCsd[179] & 7U));
  if (!SendCommand ((1U << 7) | 13U, 1U << 16, &Response) || !CardReady (Response)) {
    DEBUG ((DEBUG_WARN, "MSDC0 post-single-block status invalid; no BlockIo/GPT\n"));
    DirectMark ("[U3:MSDC:EXIT:POST13]\r\n");
    return EFI_SUCCESS;
  }
  // Linux mmc_decode_ext_csd: revision >= 2 and density > 2 GiB imply
  // sector addressing (JEDEC); smaller cards are ambiguous without OCR.
  // LK observed OCR bit 30 set, consistent with this criterion. Require
  // 512-byte data sectors and leave the current partition access unchanged.
  if (ExtCsd[192] < 2 || ExtCsd[192] > 8 || Sectors <= 0x400000U ||
      (ExtCsd[179] & 7U) != 0 || ExtCsd[61] != 0) {
    DEBUG ((DEBUG_WARN, "MSDC0 ambiguous EXT_CSD rev=%u data_sector=%u; GPT withheld\n", ExtCsd[192], ExtCsd[61]));
    DirectMark ("[U3:MSDC:EXIT:AMBIG]\r\n");
    return EFI_SUCCESS;
  }
  if (ReportGpt (Sectors)) {
    // CACHE_CTRL exists from EXT_CSD rev 6. Avoid CMD6/FLUSH_CACHE unless
    // its busy and SWITCH_ERROR semantics can be guaranteed on this host.
    if (ExtCsd[192] < 6 || ExtCsd[33] != 0) WriteGate = FALSE;
    Media.ReadOnly = !WriteGate;
    DEBUG ((DEBUG_WARN, "[U3:EMMC] PE write gate=%u cache_ctrl=%02x\n", WriteGate, ExtCsd[33]));
    Media.LastBlock = (EFI_LBA)Sectors - 1;
    BlockIo.Revision = EFI_BLOCK_IO_PROTOCOL_REVISION2;
    BlockIo.Media = &Media;
    BlockIo.Reset = RooReset;
    BlockIo.ReadBlocks = RooRead;
    BlockIo.WriteBlocks = RooWrite;
    BlockIo.FlushBlocks = RooFlush;
    Status = gBS->InstallMultipleProtocolInterfaces (
                    &BlockHandle,
                    &gEfiDevicePathProtocolGuid, &DevicePath,
                    &gEfiBlockIoProtocolGuid, &BlockIo,
                    NULL);
    if (EFI_ERROR (Status)) {
      Media.MediaPresent = FALSE;
      DEBUG ((DEBUG_WARN, "MSDC0 BlockIo install failed: %r\n", Status));
      DirectMark ("[U3:MSDC:BLOCKIO_FAIL]\r\n");
    } else {
      DirectMark ("[U3:MSDC:BLOCKIO_READY]\r\n");
    }
  } else {
    DirectMark ("[U3:MSDC:EXIT:GPT_FAIL]\r\n");
  }
  return EFI_SUCCESS;
}
