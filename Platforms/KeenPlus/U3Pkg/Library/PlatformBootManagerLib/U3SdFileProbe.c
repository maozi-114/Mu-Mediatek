#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/SimpleFileSystem.h>

#define U3_SD_MAX_ENTRY_BUFFER  (64U * 1024U)
#define U3_SD_MAX_SCAN_ENTRIES  128U
#define U3_SD_MAX_PRINT_PER_DIR 32U
#define U3_SD_MAX_TOTAL_ENTRIES 64U
#define U3_SD_COPY_LIMIT        (16ULL * 1024ULL * 1024ULL)
#define U3_SD_COPY_CHUNK        (64U * 1024U)
#define U3_SD_PATH_CHARS        96U

STATIC EFI_GUID mU3SdVendorGuid = {
  0xa52e1486, 0x3f79, 0x46cb,
  { 0x9b, 0xb7, 0xc9, 0x58, 0x52, 0x47, 0x01, 0x31 }
};

typedef struct {
  UINT64 Start;
  UINT64 Low;
  UINT64 High;
  BOOLEAN Up;
  BOOLEAN Started;
} U3_SD_TIMER;

STATIC CHAR16
U3SdLower (CHAR16 C)
{
  return (C >= L'A' && C <= L'Z') ? (CHAR16)(C + (L'a' - L'A')) : C;
}

STATIC BOOLEAN
U3SdNameIsBcd (CONST CHAR16 *Name)
{
  return Name != NULL && Name[0] != L'\0' && Name[1] != L'\0' && Name[2] != L'\0' &&
         U3SdLower (Name[0]) == L'b' && U3SdLower (Name[1]) == L'c' && U3SdLower (Name[2]) == L'd';
}

STATIC BOOLEAN
U3SdInfoValid (CONST EFI_FILE_INFO *Info, UINTN Returned, UINTN BufferSize)
{
  UINTN NameBytes;
  UINTN I;

  if (Info == NULL || Returned < SIZE_OF_EFI_FILE_INFO || Returned > BufferSize ||
      Info->Size < SIZE_OF_EFI_FILE_INFO || Info->Size > Returned) {
    return FALSE;
  }
  NameBytes = Returned - OFFSET_OF (EFI_FILE_INFO, FileName);
  if (NameBytes < sizeof (CHAR16) || (NameBytes % sizeof (CHAR16)) != 0) {
    return FALSE;
  }
  for (I = 0; I < NameBytes / sizeof (CHAR16); ++I) {
    if (Info->FileName[I] == L'\0') {
      return TRUE;
    }
  }
  return FALSE;
}

STATIC EFI_STATUS
U3SdGetFileInfo (EFI_FILE_PROTOCOL *File, EFI_FILE_INFO **InfoOut, UINTN *SizeOut)
{
  EFI_STATUS Status;
  EFI_FILE_INFO *Info;
  UINTN Size;
  UINTN Returned;

  if (File == NULL || InfoOut == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *InfoOut = NULL;
  if (SizeOut != NULL) {
    *SizeOut = 0;
  }
  Size = 0;
  Status = File->GetInfo (File, &gEfiFileInfoGuid, &Size, NULL);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return (Status == EFI_SUCCESS) ? EFI_COMPROMISED_DATA : Status;
  }
  if (Size < SIZE_OF_EFI_FILE_INFO || Size > U3_SD_MAX_ENTRY_BUFFER) {
    return EFI_BAD_BUFFER_SIZE;
  }
  Info = AllocatePool (Size);
  if (Info == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Returned = Size;
  Status = File->GetInfo (File, &gEfiFileInfoGuid, &Returned, Info);
  if (EFI_ERROR (Status) || !U3SdInfoValid (Info, Returned, Size)) {
    FreePool (Info);
    return EFI_ERROR (Status) ? Status : EFI_COMPROMISED_DATA;
  }
  *InfoOut = Info;
  if (SizeOut != NULL) {
    *SizeOut = Returned;
  }
  return EFI_SUCCESS;
}

STATIC UINTN
U3SdMakePath (CHAR16 *Out, UINTN Capacity, CONST CHAR16 *Base, CONST CHAR16 *Name)
{
  UINTN N;
  UINTN I;

  if (Out == NULL || Capacity == 0) {
    return 0;
  }
  N = 0;
  if (Base != NULL) {
    while (Base[N] != L'\0' && N + 1 < Capacity) {
      Out[N] = Base[N];
      ++N;
    }
  }
  if (N == 0 || Out[N - 1] != L'\\') {
    if (N + 1 < Capacity) {
      Out[N++] = L'\\';
    }
  }
  I = 0;
  while (Name != NULL && Name[I] != L'\0' && N + 1 < Capacity) {
    Out[N++] = Name[I++];
  }
  Out[N] = L'\0';
  return N;
}

STATIC VOID
U3SdPrintEntry (CONST CHAR16 *Base, CONST EFI_FILE_INFO *Info)
{
  CHAR16 Path[U3_SD_PATH_CHARS + 1];

  U3SdMakePath (Path, ARRAY_SIZE (Path), Base, Info->FileName);
  if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) {
    DEBUG ((DEBUG_WARN, "[U3:SD] file %s dir attr=%Lx\n", Path, Info->Attribute));
  } else {
    DEBUG ((DEBUG_WARN, "[U3:SD] file %s size=%Lu attr=%Lx\n", Path, Info->FileSize, Info->Attribute));
  }
}

STATIC EFI_STATUS
U3SdListDirectory (EFI_FILE_PROTOCOL *Directory, CONST CHAR16 *Base, UINTN *Total)
{
  EFI_FILE_INFO *Info;
  EFI_STATUS Status;
  UINTN BufferSize;
  UINTN EntrySize;
  UINTN Printed;
  UINTN Scanned;

  if (Directory == NULL || Total == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  BufferSize = 1024;
  Info = AllocatePool (BufferSize);
  if (Info == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Printed = 0;
  Scanned = 0;
  for (;;) {
    if (Scanned >= U3_SD_MAX_SCAN_ENTRIES || Printed >= U3_SD_MAX_PRINT_PER_DIR || *Total >= U3_SD_MAX_TOTAL_ENTRIES) {
      Status = EFI_SUCCESS;
      break;
    }
    EntrySize = BufferSize;
    Status = Directory->Read (Directory, &EntrySize, Info);
    if (Status == EFI_BUFFER_TOO_SMALL) {
      if (EntrySize <= BufferSize || EntrySize > U3_SD_MAX_ENTRY_BUFFER) {
        Status = EFI_BAD_BUFFER_SIZE;
        break;
      }
      FreePool (Info);
      BufferSize = EntrySize;
      Info = AllocatePool (BufferSize);
      if (Info == NULL) {
        Status = EFI_OUT_OF_RESOURCES;
        break;
      }
      continue;
    }
    if (Status == EFI_END_OF_FILE || Status == EFI_NOT_FOUND || (Status == EFI_SUCCESS && EntrySize == 0)) {
      Status = EFI_SUCCESS;
      break;
    }
    if (EFI_ERROR (Status) || !U3SdInfoValid (Info, EntrySize, BufferSize)) {
      Status = EFI_ERROR (Status) ? Status : EFI_COMPROMISED_DATA;
      break;
    }
    ++Scanned;
    if (Info->FileName[0] == L'\0') {
      Status = EFI_SUCCESS;
      break;
    }
    if (!U3SdNameIsBcd (Info->FileName)) {
      U3SdPrintEntry (Base, Info);
      ++Printed;
      ++*Total;
    }
  }
  FreePool (Info);
  return Status;
}

STATIC VOID
U3SdTimerStart (U3_SD_TIMER *Timer)
{
  UINT64 A;
  UINT64 B;

  GetPerformanceCounterProperties (&A, &B);
  Timer->Up = B >= A;
  Timer->Low = Timer->Up ? A : B;
  Timer->High = Timer->Up ? B : A;
  Timer->Start = GetPerformanceCounter ();
  Timer->Started = TRUE;
}

STATIC UINT64
U3SdTimerElapsedNs (CONST U3_SD_TIMER *Timer)
{
  UINT64 Now;
  UINT64 Ticks;

  if (Timer == NULL || !Timer->Started) {
    return 0;
  }
  Now = GetPerformanceCounter ();
  if (Timer->Up) {
    Ticks = (Now >= Timer->Start) ? Now - Timer->Start : (Timer->High - Timer->Start) + (Now - Timer->Low) + 1;
  } else {
    Ticks = (Now <= Timer->Start) ? Timer->Start - Now : (Timer->Start - Timer->Low) + (Timer->High - Now) + 1;
  }
  return GetTimeInNanoSecond (Ticks);
}

STATIC VOID
U3SdCaseProbe (EFI_FILE_PROTOCOL *Root)
{
  EFI_FILE_PROTOCOL *Upper;
  EFI_FILE_PROTOCOL *Lower;
  EFI_FILE_INFO *UpperInfo;
  EFI_FILE_INFO *LowerInfo;
  EFI_STATUS UpperStatus;
  EFI_STATUS LowerStatus;
  UINT64 UpperSize;
  UINT64 LowerSize;

  Upper = NULL;
  Lower = NULL;
  UpperInfo = NULL;
  LowerInfo = NULL;
  UpperStatus = Root->Open (Root, &Upper, L"\\Boot\\boot.sdi", EFI_FILE_MODE_READ, 0);
  LowerStatus = Root->Open (Root, &Lower, L"\\boot\\BOOT.SDI", EFI_FILE_MODE_READ, 0);
  UpperSize = 0;
  LowerSize = 0;
  if (!EFI_ERROR (UpperStatus)) {
    UpperStatus = U3SdGetFileInfo (Upper, &UpperInfo, NULL);
    if (!EFI_ERROR (UpperStatus)) {
      UpperSize = UpperInfo->FileSize;
    }
  }
  if (!EFI_ERROR (LowerStatus)) {
    LowerStatus = U3SdGetFileInfo (Lower, &LowerInfo, NULL);
    if (!EFI_ERROR (LowerStatus)) {
      LowerSize = LowerInfo->FileSize;
    }
  }
  DEBUG ((DEBUG_WARN, "[U3:SD] CaseMatch=%u size1=%Lu size2=%Lu\n",
          !EFI_ERROR (UpperStatus) && !EFI_ERROR (LowerStatus) && UpperSize == LowerSize,
          UpperSize, LowerSize));
  if (UpperInfo != NULL) FreePool (UpperInfo);
  if (LowerInfo != NULL) FreePool (LowerInfo);
  if (Upper != NULL) Upper->Close (Upper);
  if (Lower != NULL) Lower->Close (Lower);
}

STATIC EFI_STATUS
U3SdCopyBootSdi (EFI_FILE_PROTOCOL *Root)
{
  EFI_FILE_PROTOCOL *File;
  EFI_FILE_INFO *Info;
  EFI_STATUS Status;
  UINT8 *Buffer;
  UINT64 Size;
  UINT64 Done;
  U3_SD_TIMER Timer;
  UINT64 Ns;

  File = NULL;
  Info = NULL;
  Buffer = NULL;
  Done = 0;
  Timer.Started = FALSE;
  Status = Root->Open (Root, &File, L"\\Boot\\boot.sdi", EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "[U3:SD] boot.sdi open=%r\n", Status));
    return Status;
  }
  Status = U3SdGetFileInfo (File, &Info, NULL);
  if (EFI_ERROR (Status)) goto Done;
  Size = Info->FileSize;
  if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0 || Size > U3_SD_COPY_LIMIT || Size > MAX_UINTN) {
    Status = EFI_BAD_BUFFER_SIZE;
    goto Done;
  }
  DEBUG ((DEBUG_WARN, "[U3:SD] boot.sdi copy start actualsize=%Lu\n", Size));
  if (Size != 0) {
    Buffer = AllocatePool ((UINTN)Size);
    if (Buffer == NULL) {
      Status = EFI_OUT_OF_RESOURCES;
      goto Done;
    }
  }
  U3SdTimerStart (&Timer);
  while (Done < Size) {
    UINTN Want;
    UINTN Got;

    Want = (UINTN)((Size - Done) > U3_SD_COPY_CHUNK ? U3_SD_COPY_CHUNK : (Size - Done));
    Got = Want;
    Status = File->Read (File, &Got, Buffer + (UINTN)Done);
    if (EFI_ERROR (Status)) goto Done;
    if (Got > Want) {
      Status = EFI_COMPROMISED_DATA;
      goto Done;
    }
    if (Got == 0) {
      Status = EFI_END_OF_FILE;
      goto Done;
    }
    Done += Got;
  }
  Status = EFI_SUCCESS;
Done:
  Ns = U3SdTimerElapsedNs (&Timer);
  if (Timer.Started && Ns == 0) Ns = 1;
  if (Timer.Started) {
    DEBUG ((DEBUG_WARN, "[U3:SD] boot.sdi copy end status=%r bytes=%Lu ns=%Lu KiB/s=%Lu\n",
            Status, Done, Ns, (Done * 1000000000ULL / Ns) / 1024ULL));
  } else {
    DEBUG ((DEBUG_WARN, "[U3:SD] boot.sdi copy end status=%r bytes=%Lu\n", Status, Done));
  }
  if (Buffer != NULL) FreePool (Buffer);
  if (Info != NULL) FreePool (Info);
  if (File != NULL) File->Close (File);
  return Status;
}

VOID EFIAPI
U3SdFileProbe (VOID)
{
  EFI_HANDLE *Handles;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL *Root;
  EFI_FILE_PROTOCOL *Directory;
  EFI_DEVICE_PATH_PROTOCOL *Path;
  EFI_STATUS Status;
  UINTN Count;
  UINTN Index;
  UINTN Total;
  CONST CHAR16 *Directories[] = { L"", L"\\Boot", L"\\sources" };
  UINTN I;

  Handles = NULL;
  Count = 0;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) return;
  for (Index = 0; Index < Count; ++Index) {
    Path = DevicePathFromHandle (Handles[Index]);
    if (Path == NULL || !IsDevicePathValid (Path, 0) || DevicePathType (Path) != HARDWARE_DEVICE_PATH ||
        DevicePathSubType (Path) != HW_VENDOR_DP || DevicePathNodeLength (Path) < sizeof (VENDOR_DEVICE_PATH) ||
        !CompareGuid (&((VENDOR_DEVICE_PATH *)Path)->Guid, &mU3SdVendorGuid)) continue;
    Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR (Status)) continue;
    Root = NULL;
    Status = Fs->OpenVolume (Fs, &Root);
    if (EFI_ERROR (Status) || Root == NULL) continue;
    Total = 0;
    for (I = 0; I < ARRAY_SIZE (Directories) && Total < U3_SD_MAX_TOTAL_ENTRIES; ++I) {
      Directory = Root;
      if (Directories[I][0] != L'\0') {
        Status = Root->Open (Root, &Directory, (CHAR16 *)Directories[I], EFI_FILE_MODE_READ, 0);
        if (EFI_ERROR (Status)) continue;
      }
      (VOID)U3SdListDirectory (Directory, Directories[I], &Total);
      if (Directory != Root) Directory->Close (Directory);
    }
    U3SdCaseProbe (Root);
    (VOID)U3SdCopyBootSdi (Root);
    Root->Close (Root);
  }
  if (Handles != NULL) FreePool (Handles);
}
