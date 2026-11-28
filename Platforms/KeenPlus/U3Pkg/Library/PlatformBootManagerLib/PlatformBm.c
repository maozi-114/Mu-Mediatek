/** @file
  Implementation for PlatformBootManagerLib library class interfaces.

  Copyright (C) 2015-2016, Red Hat, Inc.
  Copyright (c) 2014 - 2019, ARM Ltd. All rights reserved.<BR>
  Copyright (c) 2004 - 2018, Intel Corporation. All rights reserved.<BR>
  Copyright (c) 2016, Linaro Ltd. All rights reserved.<BR>

  SPDX-License-Identifier: BSD-2-Clause-Patent

**/

#include <Guid/EventGroup.h>
#include <Guid/FileSystemInfo.h>
#include <Library/MemoryAllocationLib.h>
#include <Protocol/SimpleFileSystem.h>
#include <Guid/SerialPortLibVendor.h>
#include <Guid/TtyTerm.h>
#include <IndustryStandard/Pci22.h>
#include <Library/BootLogoLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/BaseLib.h>
#include <Library/CapsuleLib.h>
#include <Library/DevicePathLib.h>
#include <Library/HobLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/EsrtManagement.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/PciIo.h>
#include <Protocol/PciRootBridgeIo.h>
#include <Protocol/PlatformBootManager.h>
#include <Protocol/AcpiTable.h>

#include "PlatformBm.h"

// Lifecycle notifications consumed by Mu DFCI/Ms policy components.
extern EFI_GUID gMsStartOfBdsNotifyGuid;
extern EFI_GUID gDfciStartOfBdsNotifyGuid;

#include <Device/KeypadDevicePath.h>

#define DP_NODE_LEN(Type)                                                      \
  {                                                                            \
    (UINT8)sizeof(Type), (UINT8)(sizeof(Type) >> 8)                            \
  }

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH         SerialDxe;
  UART_DEVICE_PATH           Uart;
  VENDOR_DEFINED_DEVICE_PATH TermType;
  EFI_DEVICE_PATH_PROTOCOL   End;
} PLATFORM_SERIAL_CONSOLE;
#pragma pack()

STATIC PLATFORM_SERIAL_CONSOLE mSerialConsole = {
    //
    // VENDOR_DEVICE_PATH SerialDxe
    //
    {{HARDWARE_DEVICE_PATH, HW_VENDOR_DP, DP_NODE_LEN(VENDOR_DEVICE_PATH)},
     EDKII_SERIAL_PORT_LIB_VENDOR_GUID},

    //
    // UART_DEVICE_PATH Uart
    //
    {
        {MESSAGING_DEVICE_PATH, MSG_UART_DP, DP_NODE_LEN(UART_DEVICE_PATH)},
        0,                                     // Reserved
        FixedPcdGet64(PcdUartDefaultBaudRate), // BaudRate
        FixedPcdGet8(PcdUartDefaultDataBits),  // DataBits
        FixedPcdGet8(PcdUartDefaultParity),    // Parity
        FixedPcdGet8(PcdUartDefaultStopBits)   // StopBits
    },

    //
    // VENDOR_DEFINED_DEVICE_PATH TermType
    //
    {
        {MESSAGING_DEVICE_PATH, MSG_VENDOR_DP,
         DP_NODE_LEN(VENDOR_DEFINED_DEVICE_PATH)}
        //
        // Guid to be filled in dynamically
        //
    },

    //
    // EFI_DEVICE_PATH_PROTOCOL End
    //
    {END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE,
     DP_NODE_LEN(EFI_DEVICE_PATH_PROTOCOL)}};

#pragma pack(1)
typedef struct {
  USB_CLASS_DEVICE_PATH    Keyboard;
  EFI_DEVICE_PATH_PROTOCOL End;
} PLATFORM_USB_KEYBOARD;
#pragma pack()

STATIC PLATFORM_USB_KEYBOARD mUsbKeyboard = {
    //
    // USB_CLASS_DEVICE_PATH Keyboard
    //
    {
        {MESSAGING_DEVICE_PATH, MSG_USB_CLASS_DP,
         DP_NODE_LEN(USB_CLASS_DEVICE_PATH)},
        0xFFFF, // VendorId: any
        0xFFFF, // ProductId: any
        3,      // DeviceClass: HID
        1,      // DeviceSubClass: boot
        1       // DeviceProtocol: keyboard
    },

    //
    // EFI_DEVICE_PATH_PROTOCOL End
    //
    {END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE,
     DP_NODE_LEN(EFI_DEVICE_PATH_PROTOCOL)}};

/**
  Check if the handle satisfies a particular condition.

  @param[in] Handle      The handle to check.
  @param[in] ReportText  A caller-allocated string passed in for reporting
                         purposes. It must never be NULL.

  @retval TRUE   The condition is satisfied.
  @retval FALSE  Otherwise. This includes the case when the condition could not
                 be fully evaluated due to an error.
**/
typedef BOOLEAN(EFIAPI *FILTER_FUNCTION)(
    IN EFI_HANDLE Handle, IN CONST CHAR16 *ReportText);

/**
  Process a handle.

  @param[in] Handle      The handle to process.
  @param[in] ReportText  A caller-allocated string passed in for reporting
                         purposes. It must never be NULL.
**/
typedef VOID(EFIAPI *CALLBACK_FUNCTION)(
    IN EFI_HANDLE Handle, IN CONST CHAR16 *ReportText);

/**
  Locate all handles that carry the specified protocol, filter them with a
  callback function, and pass each handle that passes the filter to another
  callback.

  @param[in] ProtocolGuid  The protocol to look for.

  @param[in] Filter        The filter function to pass each handle to. If this
                           parameter is NULL, then all handles are processed.

  @param[in] Process       The callback function to pass each handle to that
                           clears the filter.
**/
STATIC
VOID FilterAndProcess(
    IN EFI_GUID *ProtocolGuid, IN FILTER_FUNCTION Filter OPTIONAL,
    IN CALLBACK_FUNCTION Process)
{
  EFI_STATUS  Status;
  EFI_HANDLE *Handles;
  UINTN       NoHandles;
  UINTN       Idx;

  Status = gBS->LocateHandleBuffer(
      ByProtocol, ProtocolGuid, NULL /* SearchKey */, &NoHandles, &Handles);
  if (EFI_ERROR(Status)) {
    //
    // This is not an error, just an informative condition.
    //
    DEBUG((EFI_D_VERBOSE, "%a: %g: %r\n", __FUNCTION__, ProtocolGuid, Status));
    return;
  }

  ASSERT(NoHandles > 0);
  for (Idx = 0; Idx < NoHandles; ++Idx) {
    CHAR16 *      DevicePathText;
    STATIC CHAR16 Fallback[] = L"<device path unavailable>";

    //
    // The ConvertDevicePathToText() function handles NULL input transparently.
    //
    DevicePathText = ConvertDevicePathToText(
        DevicePathFromHandle(Handles[Idx]),
        FALSE, // DisplayOnly
        FALSE  // AllowShortcuts
    );
    if (DevicePathText == NULL) {
      DevicePathText = Fallback;
    }

    if (Filter == NULL || Filter(Handles[Idx], DevicePathText)) {
      Process(Handles[Idx], DevicePathText);
    }

    if (DevicePathText != Fallback) {
      FreePool(DevicePathText);
    }
  }
  gBS->FreePool(Handles);
}

/**
  This FILTER_FUNCTION checks if a handle corresponds to a PCI display device.
**/
STATIC
BOOLEAN
EFIAPI
IsPciDisplay(IN EFI_HANDLE Handle, IN CONST CHAR16 *ReportText)
{
  EFI_STATUS           Status;
  EFI_PCI_IO_PROTOCOL *PciIo;
  PCI_TYPE00           Pci;

  Status = gBS->HandleProtocol(Handle, &gEfiPciIoProtocolGuid, (VOID **)&PciIo);
  if (EFI_ERROR(Status)) {
    //
    // This is not an error worth reporting.
    //
    return FALSE;
  }

  Status = PciIo->Pci.Read(
      PciIo, EfiPciIoWidthUint32, 0 /* Offset */, sizeof Pci / sizeof(UINT32),
      &Pci);
  if (EFI_ERROR(Status)) {
    DEBUG((EFI_D_ERROR, "%a: %s: %r\n", __FUNCTION__, ReportText, Status));
    return FALSE;
  }

  return IS_PCI_DISPLAY(&Pci);
}

/**
  This CALLBACK_FUNCTION attempts to connect a handle non-recursively, asking
  the matching driver to produce all first-level child handles.
**/
STATIC
VOID EFIAPI Connect(IN EFI_HANDLE Handle, IN CONST CHAR16 *ReportText)
{
  EFI_STATUS Status;

  Status = gBS->ConnectController(
      Handle, // ControllerHandle
      NULL,   // DriverImageHandle
      NULL,   // RemainingDevicePath -- produce all children
      FALSE   // Recursive
  );
  DEBUG(
      (EFI_ERROR(Status) ? EFI_D_ERROR : EFI_D_VERBOSE, "%a: %s: %r\n",
       __FUNCTION__, ReportText, Status));
}

/**
  This CALLBACK_FUNCTION retrieves the EFI_DEVICE_PATH_PROTOCOL from the
  handle, and adds it to ConOut and ErrOut.
**/
STATIC
VOID EFIAPI AddOutput(IN EFI_HANDLE Handle, IN CONST CHAR16 *ReportText)
{
  EFI_STATUS                Status;
  EFI_DEVICE_PATH_PROTOCOL *DevicePath;

  DevicePath = DevicePathFromHandle(Handle);
  if (DevicePath == NULL) {
    DEBUG(
        (EFI_D_ERROR, "%a: %s: handle %p: device path not found\n",
         __FUNCTION__, ReportText, Handle));
    return;
  }

  Status = EfiBootManagerUpdateConsoleVariable(ConOut, DevicePath, NULL);
  DEBUG ((DEBUG_WARN, "[U3:CON] add ConOut handle=%p status=%r\n", Handle, Status));
  if (EFI_ERROR(Status)) {
    DEBUG(
        (EFI_D_ERROR, "%a: %s: adding to ConOut: %r\n", __FUNCTION__,
         ReportText, Status));
    return;
  }

  Status = EfiBootManagerUpdateConsoleVariable(ErrOut, DevicePath, NULL);
  if (EFI_ERROR(Status)) {
    DEBUG(
        (EFI_D_ERROR, "%a: %s: adding to ErrOut: %r\n", __FUNCTION__,
         ReportText, Status));
    return;
  }

  DEBUG(
      (EFI_D_VERBOSE, "%a: %s: added to ConOut and ErrOut\n", __FUNCTION__,
       ReportText));
}

STATIC
UINT16
PlatformRegisterFvBootOption(
    CONST EFI_GUID *FileGuid, CHAR16 *Description, UINT32 Attributes)
{
  EFI_STATUS                        Status;
  INTN                              OptionIndex;
  EFI_BOOT_MANAGER_LOAD_OPTION      NewOption;
  EFI_BOOT_MANAGER_LOAD_OPTION *    BootOptions;
  UINTN                             BootOptionCount;
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH FileNode;
  EFI_LOADED_IMAGE_PROTOCOL *       LoadedImage;
  EFI_DEVICE_PATH_PROTOCOL *        DevicePath;
  UINT16                            OptionNumber;

  Status = gBS->HandleProtocol(
      gImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage);
  ASSERT_EFI_ERROR(Status);

  EfiInitializeFwVolDevicepathNode(&FileNode, FileGuid);
  DevicePath = DevicePathFromHandle(LoadedImage->DeviceHandle);
  ASSERT(DevicePath != NULL);
  DevicePath =
      AppendDevicePathNode(DevicePath, (EFI_DEVICE_PATH_PROTOCOL *)&FileNode);
  ASSERT(DevicePath != NULL);

  Status = EfiBootManagerInitializeLoadOption(
      &NewOption, LoadOptionNumberUnassigned, LoadOptionTypeBoot, Attributes,
      Description, DevicePath, NULL, 0);
  ASSERT_EFI_ERROR(Status);
  FreePool(DevicePath);

  BootOptions =
      EfiBootManagerGetLoadOptions(&BootOptionCount, LoadOptionTypeBoot);

  OptionIndex =
      EfiBootManagerFindLoadOption(&NewOption, BootOptions, BootOptionCount);

  if (OptionIndex == -1) {
    Status = EfiBootManagerAddLoadOptionVariable(&NewOption, MAX_UINTN);
    ASSERT_EFI_ERROR(Status);
  }
  OptionNumber = NewOption.OptionNumber;
  EfiBootManagerFreeLoadOption(&NewOption);
  EfiBootManagerFreeLoadOptions(BootOptions, BootOptionCount);
  return OptionNumber;
}

STATIC
VOID GetPlatformOptions(VOID)
{
  EFI_STATUS                      Status;
  EFI_BOOT_MANAGER_LOAD_OPTION *  CurrentBootOptions;
  EFI_BOOT_MANAGER_LOAD_OPTION *  BootOptions;
  EFI_INPUT_KEY *                 BootKeys;
  PLATFORM_BOOT_MANAGER_PROTOCOL *PlatformBootManager;
  UINTN                           CurrentBootOptionCount;
  UINTN                           Index;
  UINTN                           BootCount;

  Status = gBS->LocateProtocol(
      &gPlatformBootManagerProtocolGuid, NULL, (VOID **)&PlatformBootManager);
  if (EFI_ERROR(Status)) {
    return;
  }
  Status = PlatformBootManager->GetPlatformBootOptionsAndKeys(
      &BootCount, &BootOptions, &BootKeys);
  if (EFI_ERROR(Status)) {
    return;
  }
  //
  // Fetch the existent boot options. If there are none, CurrentBootCount
  // will be zeroed.
  //
  CurrentBootOptions =
      EfiBootManagerGetLoadOptions(&CurrentBootOptionCount, LoadOptionTypeBoot);
  //
  // Process the platform boot options.
  //
  for (Index = 0; Index < BootCount; Index++) {
    INTN  Match;
    UINTN BootOptionNumber;

    //
    // If there are any preexistent boot options, and the subject platform boot
    // option is already among them, then don't try to add it. Just get its
    // assigned boot option number so we can associate a hotkey with it. Note
    // that EfiBootManagerFindLoadOption() deals fine with (CurrentBootOptions
    // == NULL) if (CurrentBootCount == 0).
    //
    Match = EfiBootManagerFindLoadOption(
        &BootOptions[Index], CurrentBootOptions, CurrentBootOptionCount);
    if (Match >= 0) {
      BootOptionNumber = CurrentBootOptions[Match].OptionNumber;
    }
    else {
      //
      // Add the platform boot options as a new one, at the end of the boot
      // order. Note that if the platform provided this boot option with an
      // unassigned option number, then the below function call will assign a
      // number.
      //
      Status =
          EfiBootManagerAddLoadOptionVariable(&BootOptions[Index], MAX_UINTN);
      if (EFI_ERROR(Status)) {
        DEBUG(
            (DEBUG_ERROR, "%a: failed to register \"%s\": %r\n", __FUNCTION__,
             BootOptions[Index].Description, Status));
        continue;
      }
      BootOptionNumber = BootOptions[Index].OptionNumber;
    }

    //
    // Register a hotkey with the boot option, if requested.
    //
    if (BootKeys[Index].UnicodeChar == L'\0') {
      continue;
    }

    Status = EfiBootManagerAddKeyOptionVariable(
        NULL, BootOptionNumber, 0, &BootKeys[Index], NULL);
    if (EFI_ERROR(Status)) {
      DEBUG(
          (DEBUG_ERROR, "%a: failed to register hotkey for \"%s\": %r\n",
           __FUNCTION__, BootOptions[Index].Description, Status));
    }
  }
  EfiBootManagerFreeLoadOptions(CurrentBootOptions, CurrentBootOptionCount);
  EfiBootManagerFreeLoadOptions(BootOptions, BootCount);
  FreePool(BootKeys);
}

STATIC
VOID PlatformRegisterOptionsAndKeys(VOID)
{
  EFI_STATUS                   Status;
  EFI_INPUT_KEY                Keys[] = {
    { SCAN_UP, CHAR_NULL },
    { SCAN_DOWN, CHAR_NULL },
    { SCAN_NULL, CHAR_CARRIAGE_RETURN }
  };
  CONST CHAR8                 *KeyNames[] = { "UP", "DOWN", "ENTER" };
  EFI_BOOT_MANAGER_LOAD_OPTION BootOption;
  UINTN                        Index;

  GetPlatformOptions();

  Status = EfiBootManagerGetBootManagerMenu(&BootOption);
  if (EFI_ERROR(Status)) {
    DEBUG((DEBUG_WARN, "%a: failed to get Boot Manager menu: %r\n", __FUNCTION__, Status));
    return;
  }

  DEBUG((DEBUG_WARN, "%a: menu BootOption %u available\n", __FUNCTION__, BootOption.OptionNumber));
  for (Index = 0; Index < ARRAY_SIZE(Keys); Index++) {
    Status = EfiBootManagerAddKeyOptionVariable(
        NULL, (UINT16)BootOption.OptionNumber, 0, &Keys[Index], NULL);
    DEBUG((DEBUG_WARN, "%a: %a menu hotkey: %r, BootOption %u\n",
           __FUNCTION__, KeyNames[Index], Status, BootOption.OptionNumber));
  }
  EfiBootManagerFreeLoadOption(&BootOption);
}

//
// BDS Platform Functions
//
/**
  Do the platform init, can be customized by OEM/IBV
  Possible things that can be done in PlatformBootManagerBeforeConsole:
  > Update console variable: 1. include hot-plug devices;
  >                          2. Clear ConIn and add SOL for AMT
  > Register new Driver#### or Boot####
  > Register new Key####: e.g.: F12
  > Signal ReadyToLock event
  > Authentication action: 1. connect Auth devices;
  >                        2. Identify auto logon user.
**/
STATIC VOID
U3ConnectRenderer (VOID)
{
  EFI_HANDLE *Handles = NULL;
  EFI_STATUS Status;
  UINTN Count = 0, Index;

  Status = gBS->LocateHandleBuffer (ByProtocol,
                  (EFI_GUID *)PcdGetPtr (PcdMsGopOverrideProtocolGuid),
                  NULL, &Count, &Handles);
  DEBUG ((DEBUG_WARN, "[U3:CON] override locate=%r count=%u\n", Status, (UINT32)Count));
  if (EFI_ERROR (Status)) return;
  for (Index = 0; Index < Count; Index++) {
    Status = gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
    DEBUG ((DEBUG_WARN, "[U3:CON] renderer handle=%p connect=%r\n", Handles[Index], Status));
  }
  FreePool (Handles);
}

STATIC VOID
U3AddGraphicsOutputs (CONST CHAR8 *Phase)
{
  EFI_HANDLE *Handles = NULL;
  EFI_STATUS Status;
  UINTN Count = 0;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid,
                  NULL, &Count, &Handles);
  DEBUG ((DEBUG_WARN, "[U3:CON] %a stdgop=%r count=%u\n", Phase, Status, (UINT32)Count));
  if (!EFI_ERROR (Status)) FreePool (Handles);
  FilterAndProcess (&gEfiGraphicsOutputProtocolGuid, NULL, AddOutput);
}

VOID U3InstallHandoffProbe (VOID);
VOID U3InstallKdConsoleMirror (VOID);
VOID U3InstallKdProbeHook (VOID);

VOID EFIAPI PlatformBootManagerBeforeConsole(VOID)
{
  U3InstallHandoffProbe ();
  U3InstallKdConsoleMirror ();
  U3InstallKdProbeHook ();
  //
  // Signal EndOfDxe PI Event
  //
  EfiEventGroupSignal(&gEfiEndOfDxeEventGroupGuid);

  //
  // Dispatch deferred images after EndOfDxe event.
  //
  EfiBootManagerDispatchDeferredImages();

  //
  // Locate the PCI root bridges and make the PCI bus driver connect each,
  // non-recursively. This will produce a number of child handles with PciIo on
  // them.
  //
  FilterAndProcess(&gEfiPciRootBridgeIoProtocolGuid, NULL, Connect);

  //
  // Find all display class PCI devices (using the handles from the previous
  // step), and connect them non-recursively. This should produce a number of
  // child handles with GOPs on them.
  //
  FilterAndProcess(&gEfiPciIoProtocolGuid, IsPciDisplay, Connect);

  //
  // Now add the device path of all handles with GOP on them to ConOut and
  // ErrOut.
  //
  // The override holds the physical GOP until RenderingEngine is connected.
  U3ConnectRenderer ();
  U3AddGraphicsOutputs ("before-console");

  //
  // Add the hardcoded short-form USB keyboard device path to ConIn.
  //
  EfiBootManagerUpdateConsoleVariable(
      ConIn, (EFI_DEVICE_PATH_PROTOCOL *)&mUsbKeyboard, NULL);

  EFI_STATUS                Status;

  // The keypad controller may not be bound yet; its path must be in ConIn
  // before BDS connects the consoles, not discovered by an early protocol scan.
  Status = EfiBootManagerUpdateConsoleVariable (
      ConIn, (EFI_DEVICE_PATH_PROTOCOL *)&mInternalKeypadDevicePath, NULL);
  DEBUG ((DEBUG_WARN, "[U3:KEY] keypad ConIn path: %r\n", Status));

  EFI_HANDLE                *Handles;
  UINTN                     HandleCount;
  UINTN                     HandleIndex;
  EFI_DEVICE_PATH_PROTOCOL  *DevicePath;

  Handles     = NULL;
  HandleCount = 0;
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleTextInputExProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (!EFI_ERROR (Status)) {
    for (HandleIndex = 0; HandleIndex < HandleCount; HandleIndex++) {
      DevicePath = DevicePathFromHandle (Handles[HandleIndex]);
      if (DevicePath != NULL) {
        EfiBootManagerUpdateConsoleVariable (ConIn, DevicePath, NULL);
      }
    }

    FreePool (Handles);
  }

  // Keep serial input and SerialPortLib diagnostics.  Serial text output's
  // 80x25 modes have no common mode with the real 60x33 portrait console.
  // Remove old persisted output instances as well as avoiding new ones.
  //
  ASSERT(FixedPcdGet8(PcdDefaultTerminalType) == 4);
  CopyGuid(&mSerialConsole.TermType.Guid, &gEfiTtyTermGuid);

  EfiBootManagerUpdateConsoleVariable(
      ConIn, (EFI_DEVICE_PATH_PROTOCOL *)&mSerialConsole, NULL);
  Status = EfiBootManagerUpdateConsoleVariable (
      ConOut, NULL, (EFI_DEVICE_PATH_PROTOCOL *)&mSerialConsole);
  DEBUG ((DEBUG_WARN, "[U3:CON] remove serial ConOut=%r\n", Status));
  Status = EfiBootManagerUpdateConsoleVariable (
      ErrOut, NULL, (EFI_DEVICE_PATH_PROTOCOL *)&mSerialConsole);
  DEBUG ((DEBUG_WARN, "[U3:CON] remove serial ErrOut=%r\n", Status));

  //
  // Register platform-specific boot options and keyboard shortcuts.
  //
  PlatformRegisterOptionsAndKeys();
}

STATIC
VOID HandleCapsules(VOID)
{
  ESRT_MANAGEMENT_PROTOCOL *EsrtManagement;
  EFI_PEI_HOB_POINTERS      HobPointer;
  EFI_CAPSULE_HEADER *      CapsuleHeader;
  BOOLEAN                   NeedReset;
  EFI_STATUS                Status;

  DEBUG((DEBUG_INFO, "%a: processing capsules ...\n", __FUNCTION__));

  Status = gBS->LocateProtocol(
      &gEsrtManagementProtocolGuid, NULL, (VOID **)&EsrtManagement);
  if (!EFI_ERROR(Status)) {
    EsrtManagement->SyncEsrtFmp();
  }

  //
  // Find all capsule images from hob
  //
  HobPointer.Raw = GetHobList();
  NeedReset      = FALSE;
  while ((HobPointer.Raw =
              GetNextHob(EFI_HOB_TYPE_UEFI_CAPSULE, HobPointer.Raw)) != NULL) {
    CapsuleHeader = (VOID *)(UINTN)HobPointer.Capsule->BaseAddress;

    Status = ProcessCapsuleImage(CapsuleHeader);
    if (EFI_ERROR(Status)) {
      DEBUG(
          (DEBUG_ERROR, "%a: failed to process capsule %p - %r\n", __FUNCTION__,
           CapsuleHeader, Status));
      return;
    }

    NeedReset      = TRUE;
    HobPointer.Raw = GET_NEXT_HOB(HobPointer);
  }

  if (NeedReset) {
    DEBUG(
        (DEBUG_WARN, "%a: capsule update successful, resetting ...\n",
         __FUNCTION__));

    gRT->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);
    CpuDeadLoop();
  }
}

#define VERSION_STRING_PREFIX L"Tianocore/EDK2 firmware version "

/**
  Do the platform specific action after the console is ready
  Possible things that can be done in PlatformBootManagerAfterConsole:
  > Console post action:
    > Dynamically switch output mode from 100x31 to 80x25 for certain scenario
    > Signal console ready platform customized event
  > Run diagnostics like memory testing
  > Connect certain devices
  > Dispatch additional option roms
  > Special boot: e.g.: USB boot, enter UI
**/
STATIC EFI_STATUS EFIAPI
RooKeyNotify (IN EFI_KEY_DATA *KeyData)
{
  STATIC BOOLEAN Reported;
  if (!Reported) {
    Reported = TRUE;
    DEBUG ((DEBUG_WARN, "[U3:KEY] ConIn notify scan=%x char=%x\n",
            KeyData->Key.ScanCode, KeyData->Key.UnicodeChar));
  }
  return EFI_SUCCESS;
}

STATIC VOID
RooTraceConsoleKeys (VOID)
{
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *Input;
  EFI_KEY_DATA Keys[] = {
    { { SCAN_UP, CHAR_NULL }, { 0, 0 } },
    { { SCAN_DOWN, CHAR_NULL }, { 0, 0 } },
    { { SCAN_NULL, CHAR_CARRIAGE_RETURN }, { 0, 0 } }
  };
  EFI_STATUS Status;
  VOID *NotifyHandle;
  UINTN Index;

  Status = gBS->HandleProtocol (gST->ConsoleInHandle,
              &gEfiSimpleTextInputExProtocolGuid, (VOID **)&Input);
  DEBUG ((DEBUG_WARN, "[U3:KEY] active ConInEx: %r\n", Status));
  if (EFI_ERROR (Status)) return;
  for (Index = 0; Index < ARRAY_SIZE (Keys); Index++) {
    Status = Input->RegisterKeyNotify (Input, &Keys[Index], RooKeyNotify, &NotifyHandle);
    DEBUG ((DEBUG_WARN, "[U3:KEY] ConIn notify registration %u: %r\n", Index, Status));
  }
}

VOID EFIAPI U3WinProbe (VOID);

STATIC VOID
RooReportSdFileSystems (VOID)
{
  STATIC EFI_GUID SdGuid = { 0xa52e1486, 0x3f79, 0x46cb, { 0x9b, 0xb7, 0xc9, 0x58, 0x52, 0x47, 0x01, 0x31 } };
  EFI_STATUS Status, OpenStatus, InfoStatus;
  EFI_HANDLE *Handles = NULL;
  UINTN Count = 0, Matches = 0, Index, Size, AllocSize, LabelIndex;
  EFI_DEVICE_PATH_PROTOCOL *Path;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL *Root;
  EFI_FILE_SYSTEM_INFO *Info;
  CHAR16 *Text;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (!EFI_ERROR (Status)) {
    for (Index = 0; Index < Count; ++Index) {
      Path = DevicePathFromHandle (Handles[Index]);
      if (Path == NULL || !IsDevicePathValid (Path, 0) ||
          DevicePathType (Path) != HARDWARE_DEVICE_PATH ||
          DevicePathSubType (Path) != HW_VENDOR_DP ||
          DevicePathNodeLength (Path) < sizeof (VENDOR_DEVICE_PATH) ||
          !CompareGuid (&((VENDOR_DEVICE_PATH *)Path)->Guid, &SdGuid)) continue;
      ++Matches;
      Text = ConvertDevicePathToText (Path, FALSE, FALSE);
      Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
      Root = NULL;
      OpenStatus = EFI_ERROR (Status) ? Status : Fs->OpenVolume (Fs, &Root);
      DEBUG ((DEBUG_WARN, "[U3:SD:FS] path=%s OpenVolume=%r\n", Text != NULL ? Text : L"<unavailable>", OpenStatus));
      if (Text != NULL) FreePool (Text);
      if (!EFI_ERROR (OpenStatus)) {
        Size = 0;
        InfoStatus = Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &Size, NULL);
        if (InfoStatus == EFI_BUFFER_TOO_SMALL && Size >= SIZE_OF_EFI_FILE_SYSTEM_INFO + sizeof (CHAR16)) {
          AllocSize = Size;
          Info = AllocatePool (AllocSize);
          if (Info != NULL) {
            InfoStatus = Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &Size, Info);
            if (!EFI_ERROR (InfoStatus)) {
              if (Size < SIZE_OF_EFI_FILE_SYSTEM_INFO + sizeof (CHAR16) || Size > AllocSize ||
                  Info->Size < SIZE_OF_EFI_FILE_SYSTEM_INFO + sizeof (CHAR16) || Info->Size > Size) {
                InfoStatus = EFI_COMPROMISED_DATA;
              } else {
                for (LabelIndex = 0; LabelIndex < (Info->Size - SIZE_OF_EFI_FILE_SYSTEM_INFO) / sizeof (CHAR16); ++LabelIndex) {
                  if (Info->VolumeLabel[LabelIndex] == 0) break;
                }
                if (LabelIndex == (Info->Size - SIZE_OF_EFI_FILE_SYSTEM_INFO) / sizeof (CHAR16)) {
                  InfoStatus = EFI_COMPROMISED_DATA;
                } else {
                  DEBUG ((DEBUG_WARN, "[U3:SD:FS] label=%s size=%Lu free=%Lu readonly=%u\n", Info->VolumeLabel, Info->VolumeSize, Info->FreeSpace, Info->ReadOnly));
                }
              }
            }
            FreePool (Info);
          } else InfoStatus = EFI_OUT_OF_RESOURCES;
        }
        if (EFI_ERROR (InfoStatus)) DEBUG ((DEBUG_WARN, "[U3:SD:FS] GetInfo=%r\n", InfoStatus));
        Root->Close (Root);
      }
    }
    FreePool (Handles);
    Status = EFI_SUCCESS;
  }
  DEBUG ((DEBUG_WARN, "[U3:SD:FS] count=%u locate=%r\n", (UINT32)Matches, Status));
}

STATIC VOID
U3TraceGops (CONST CHAR8 *Phase, EFI_GUID *Guid)
{
  EFI_HANDLE *Handles = NULL;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
  EFI_STATUS Status;
  UINTN Count = 0, Index;
  Status = gBS->LocateHandleBuffer (ByProtocol, Guid, NULL, &Count, &Handles);
  DEBUG ((DEBUG_WARN, "[U3:FB] %a guid=%g locate=%r count=%u ConOutHandle=%p ConOut=%p\n", Phase, Guid, Status, (UINT32)Count, gST->ConsoleOutHandle, gST->ConOut));
  if (EFI_ERROR (Status)) return;
  for (Index = 0; Index < Count; Index++) {
    Status = gBS->HandleProtocol (Handles[Index], Guid, (VOID **)&Gop);
    if (!EFI_ERROR (Status) && Gop != NULL && Gop->Mode != NULL && Gop->Mode->Info != NULL) {
      DEBUG ((DEBUG_WARN, "[U3:FB] handle=%p sameConOut=%u gop=%p blt=%p base=%lx size=%lx res=%ux%u stride=%u fmt=%u\n",
        Handles[Index], Handles[Index] == gST->ConsoleOutHandle, Gop, Gop->Blt,
        Gop->Mode->FrameBufferBase, (UINT64)Gop->Mode->FrameBufferSize,
        Gop->Mode->Info->HorizontalResolution, Gop->Mode->Info->VerticalResolution,
        Gop->Mode->Info->PixelsPerScanLine, Gop->Mode->Info->PixelFormat));
    }
  }
  FreePool (Handles);
}

STATIC VOID
U3TextProbe (CONST CHAR8 *Name, EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *Text)
{
  EFI_STATUS Status;
  UINTN Columns = 0, Rows = 0;
  if (Text == NULL || Text->Mode == NULL) {
    DEBUG ((DEBUG_WARN, "[U3:CON] %a text unavailable\n", Name));
    return;
  }
  Status = Text->QueryMode (Text, Text->Mode->Mode, &Columns, &Rows);
  DEBUG ((DEBUG_WARN, "[U3:CON] %a mode=%d query=%r size=%ux%u\n",
          Name, Text->Mode->Mode, Status, (UINT32)Columns, (UINT32)Rows));

}

STATIC VOID
U3ProbeGraphicsText (VOID)
{
  EFI_HANDLE *Handles = NULL;
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *Text;
  EFI_STATUS Status;
  UINTN Count = 0, Index;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid,
                  NULL, &Count, &Handles);
  if (!EFI_ERROR (Status)) {
    for (Index = 0; Index < Count; Index++) {
      Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleTextOutProtocolGuid, (VOID **)&Text);
      DEBUG ((DEBUG_WARN, "[U3:CON] physical handle=%p text=%r\n", Handles[Index], Status));
      if (!EFI_ERROR (Status)) U3TextProbe ("physical", Text);
    }
    FreePool (Handles);
  }
  U3TextProbe ("splitter", gST->ConOut);
}

VOID EFIAPI PlatformBootManagerAfterConsole(VOID)
{
  EFI_STATUS                    Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *GraphicsOutput;
  UINTN                         FirmwareVerLength;
  UINTN                         PosX;
  UINTN                         PosY;

  RooTraceConsoleKeys ();
  FirmwareVerLength = StrLen(PcdGetPtr(PcdFirmwareVersionString));

  //
  // Show the splash screen.
  //
  Status = BootLogoEnableLogo();
  DEBUG ((DEBUG_WARN, "[U3:FB] BootLogoEnableLogo=%r\n", Status));
  if (EFI_ERROR(Status)) {
    if (FirmwareVerLength > 0) {
      Print(VERSION_STRING_PREFIX L"%s\n", PcdGetPtr(PcdFirmwareVersionString));
    }
    Print(L"Press side key during countdown for Boot Options");
  }
  else if (FirmwareVerLength > 0) {
    Status = gBS->HandleProtocol(
        gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid,
        (VOID **)&GraphicsOutput);
    if (!EFI_ERROR(Status)) {
      PosX = (GraphicsOutput->Mode->Info->HorizontalResolution -
              (StrLen(VERSION_STRING_PREFIX) + FirmwareVerLength) *
                  EFI_GLYPH_WIDTH) /
             2;
      PosY = 0;

      PrintXY(
          PosX, PosY, NULL, NULL, VERSION_STRING_PREFIX L"%s",
          PcdGetPtr(PcdFirmwareVersionString));
    }
  }

  //
  // Connect the rest of the devices.
  //
  U3TraceGops ("standard-before-connect", &gEfiGraphicsOutputProtocolGuid);
  DEBUG ((DEBUG_WARN, "[U3:FB] connect-all begin\n"));
  EfiBootManagerConnectAll();
  DEBUG ((DEBUG_WARN, "[U3:FB] connect-all end\n"));
  // Recover if the override or renderer was not available before consoles.
  U3ConnectRenderer ();
  U3AddGraphicsOutputs ("after-connect-all");
  Status = EfiBootManagerConnectConsoleVariable (ConOut);
  DEBUG ((DEBUG_WARN, "[U3:CON] reconnect ConOut=%r\n", Status));
  Status = EfiBootManagerConnectConsoleVariable (ErrOut);
  DEBUG ((DEBUG_WARN, "[U3:CON] reconnect ErrOut=%r\n", Status));
  U3TraceGops ("standard-after", &gEfiGraphicsOutputProtocolGuid);
  U3TraceGops ("override-after", (EFI_GUID *)PcdGetPtr (PcdMsGopOverrideProtocolGuid));
  U3ProbeGraphicsText ();
  RooReportSdFileSystems ();
  U3WinProbe ();

  //
  // On ARM, there is currently no reason to use the phased capsule
  // update approach where some capsules are dispatched before EndOfDxe
  // and some are dispatched after. So just handle all capsules here,
  // when the console is up and we can actually give the user some
  // feedback about what is going on.
  //
  HandleCapsules();

  //
  // Enumerate all possible boot options.
  //
  EfiBootManagerRefreshAllBootOption();

  //
  // Register UEFI Shell
  //
  PlatformRegisterFvBootOption(
      &gUefiShellFileGuid, L"UEFI Shell", LOAD_OPTION_ACTIVE);
}

/**
  This function is called each second during the boot manager waits the
  timeout.

  @param TimeoutRemain  The remaining timeout.
**/
VOID EFIAPI PlatformBootManagerWaitCallback(UINT16 TimeoutRemain)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL_UNION Black;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL_UNION White;
  UINT16                              Timeout;
  EFI_STATUS                          Status;

  Timeout = PcdGet16(PcdPlatformBootTimeOut);

  if (Timeout != 0 && TimeoutRemain <= 0) {
    gST->ConOut->ClearScreen(gST->ConOut);
    BootLogoEnableLogo ();
    return;
  }

  Black.Raw = 0x00000000;
  White.Raw = 0x00FFFFFF;

  Status = BootLogoUpdateProgress(
      White.Pixel, Black.Pixel,
      L"Press side key during countdown for Boot Options",
      White.Pixel, (Timeout - TimeoutRemain) * 100 / Timeout, 0);
  if (EFI_ERROR(Status)) {
    Print(L".");
  }
}

/**
  The function is called when no boot option could be launched,
  including platform recovery options and options pointing to applications
  built into firmware volumes.

  If this function returns, BDS attempts to enter an infinite loop.
**/
VOID EFIAPI PlatformBootManagerUnableToBoot(VOID) {
  DEBUG ((DEBUG_WARN, "[U3:BOOT] No boot option succeeded; returning to BDS\n"));
  Print (L"Windows boot failed; press side keys during countdown for menu.\n");
}

// Signal Mu lifecycle notifications before FrontPage is entered.  The
// SettingsManager publishes gDfciSettingAccessProtocolGuid from the DFCI
// StartOfBds callback; omitting this signal leaves FrontPage without its
// required settings protocol.
VOID EFIAPI PlatformBootManagerBdsEntry (VOID) {
  EfiEventGroupSignal (&gMsStartOfBdsNotifyGuid);
  EfiEventGroupSignal (&gDfciStartOfBdsNotifyGuid);
  DEBUG ((DEBUG_WARN, "[U3:DFCI] BDS lifecycle signals sent\\n"));
}
VOID EFIAPI PlatformBootManagerProcessBootCompletion (IN EFI_BOOT_MANAGER_LOAD_OPTION *BootOption) { (VOID)BootOption; }
VOID EFIAPI PlatformBootManagerPriorityBoot (UINT16 **BootNext) { (VOID)BootNext; }
VOID EFIAPI PlatformBootManagerOnDemandConInConnect (VOID) {}
