// U3 diagnostic-only mirror. Does not install any Windows code patch.
#include <Uefi.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>

STATIC EFI_TEXT_STRING mKdOriginalOutput;
STATIC EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *mKdOutput;
STATIC EFI_EVENT mKdExitEvent;
STATIC BOOLEAN mKdMirrorBusy;
STATIC BOOLEAN mKdMirrorEnded;

STATIC VOID
KdMirrorByte (UINT8 Byte)
{
  UINTN Poll;
  for (Poll = 0; Poll < 100000; ++Poll) {
    if ((MmioRead32 (0x11002014) & 0x20) != 0) {
      MmioWrite32 (0x11002000, Byte);
      return;
    }
  }
}

STATIC EFI_STATUS EFIAPI
KdMirrorOutput (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, CHAR16 *String)
{
  STATIC CONST CHAR16 Prefix[] = L"U3KD:F ";
  UINTN Index;
  BOOLEAN Match;

  // Original console status/behaviour is retained even for matching strings.
  if (!mKdMirrorEnded && !mKdMirrorBusy && (This == mKdOutput) && (String != NULL)) {
    Match = TRUE;
    for (Index = 0; Index < 7; ++Index) {
      if (String[Index] != Prefix[Index]) {
        Match = FALSE;
        break;
      }
    }
    if (Match) {
      mKdMirrorBusy = TRUE;
      // Bound UART work even if a caller provides an unterminated string.
      // As with OutputString itself the caller must supply readable CHAR16s.
      for (Index = 0; Index < 80 && String[Index] != 0; ++Index) {
        KdMirrorByte (String[Index] <= 0x7f ? (UINT8)String[Index] : '?');
      }
      mKdMirrorBusy = FALSE;
    }
  }
  return mKdOriginalOutput (This, String);
}

STATIC VOID EFIAPI
KdMirrorExit (EFI_EVENT Event, VOID *Context)
{
  (VOID)Event;
  (VOID)Context;
  mKdMirrorEnded = TRUE;
  if ((mKdOutput != NULL) && (mKdOutput->OutputString == KdMirrorOutput)) {
    mKdOutput->OutputString = mKdOriginalOutput;
  }
}

VOID
U3InstallKdConsoleMirror (VOID)
{
  EFI_STATUS Status;
  if ((mKdOutput != NULL) || (gST->ConOut == NULL) ||
      (gST->ConOut->OutputString == NULL)) {
    return;
  }
  Status = gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY,
                            KdMirrorExit, NULL, &mKdExitEvent);
  if (EFI_ERROR (Status)) {
    return;
  }
  mKdOutput = gST->ConOut;
  mKdOriginalOutput = mKdOutput->OutputString;
  mKdOutput->OutputString = KdMirrorOutput;
}
