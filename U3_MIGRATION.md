# KeenPlus U3 migration status

This is an incomplete source port, not a validated or flashable firmware. `-d U3` selects `Platforms/KeenPlus/U3Pkg` and `configs/U3.conf`; optional boot-image packaging requires `U3_ORIGINAL_BOOT` and uses a private BootShim. Do not deploy without device-specific hardware validation.

Source reference: `/home/maozi/edk2-mtk/Platform/Nokia/rooPkg` (a different device, unchanged). Copied driver directories: RooGic, RooGpio, RooMsdcSnapshot, RooMsdcSd, RooSimpleFb, RooConsoleClear; copied PlatformBootManagerLib, KeypadDeviceImplLib and PlatformMemoryMapLib. Also copied the MT6765 MtkGpioImplLib, its headers, BootShim source/Makefile and packaging logic. Adaptations include Mu package names, local framebuffer PCDs, keypad device-path GUID, U3 log markers, and U3 DSC/FDF composition. The 480x640, 0x7efe0000 framebuffer and layer-0 configuration are retained as U3-verified values per the migration request; their current configuration is recorded in `Platforms/KeenPlus/U3Pkg/U3.dec` and `U3.dsc`. These files record configuration, not independent raw hardware captures; the underlying U3 validation artifacts have not been located in this offline review. Other inherited memory ranges, GPIO, PMIC, eMMC, SD, timer, boot flow and firmware behavior require U3-specific review. No source DTB, ramdisk or logo was copied.

## Display and console

`RooSimpleFb` consumes the four U3 framebuffer PCDs and exposes GOP through `FrameBufferBltLib`; it preserves the rectangle/overflow checks and opaque-alpha fix. Layer value 0 clears only the first framebuffer. `RooConsoleClear` checks GOP geometry, format, base and framebuffer size before clearing a second, aligned buffer within its inherited `0x7f400000` limit. That second-buffer placement and reserved limit still need independent U3 evidence; the GOP size check alone does not establish ownership of adjacent memory. Logo assets are not copied or changed. The existing FDF logo reference and FrameBufferBltLib binding must be checked when integrating; no DSC/FDF changes are made in this display pass.

## Offline dependency status and limitations

At the time of inspection, all six declared Mu git submodules are uninitialized (`git submodule status` shows a `-` prefix): `Common/Mu`, `Common/Mu_OEM_Sample`, `Common/Mu_Tiano_Plus`, `Features/DFCI`, `Mu_Basecore`, and `Silicon/Arm/Mu_Tiano`. An offline build needs the required Mu sources at their declared revisions, including their own required nested dependencies, plus an already provisioned build toolchain and Python environment. Populate them from a trusted local mirror or offline archive; do not expect this skeleton to download or initialize them. Merely pointing at the existing EDK2 tree does not replace Mu-specific packages. No large Common tree is copied into this workspace, and `/home/maozi/edk2-mtk` remains unchanged.

This is a build skeleton, not a validated port. Syntax/AST and DSC/FDF path checks are not a successful Mu build; missing submodules prevent compilation and unresolved or incompatible dependencies may remain after provisioning. Mu PrePi stack/pool layout and overrides need particular review. No U3 ACPI tables exist here; the inherited ACPI include is disabled, so Windows ACPI/boot support is incomplete. The optional packaging path requires an explicit original boot image and is untested. No downloads, compilation, flashing, or device operations were performed.

## U3 memory / PrePi port status

Local U3Pkg copies of PlatformPrePiLib, MemoryInitPeiLib, ArmPlatformLib and PrePi preserve Mu interfaces; conventional RAM no longer receives an allocation HOB, and the separate stack no longer truncates the DXE heap. Stack PCDs must agree with the UEFI Stack descriptor. PlatformInitialize intentionally does not alter watchdog state pending device validation. DSC/FDF now select these local implementations; their interfaces and resulting build remain unverified.

The existing memory descriptors were copied from roo, not verified U3 evidence. PlatformMemoryMapLib intentionally fails compilation until U3 actual DRAM bounds and all firmware/secure/modem/display carveouts are verified and the map replaced. In particular 0x10000000 is device MMIO, never RAM. MT6765 LK source identifies DRAM physical base 0x40000000, but does not establish U3 capacity or carveouts. Do not remove the build guard merely to make a build pass. No hardware or full Mu compile validation has been performed; local INF sources were checked for existence only.


### GIC / timer / UART / BootShim source staging (static only)

- Drivers/RooGic already matches reference GICv3 C semantically, including EOImode clearing/readback and IRQ-state restoration. ArmGicLib and CPU interrupt registration are external Mu dependencies; local GicV2 helper and GicV3 assembly sources are not listed in the INF and are not automatically linked. Verify selected Mu ArmGicLib implementation and IRQ synchronization.
- Drivers/RooTimer stages reference ArmPkg TimerDxe C/INF. ArmGenericTimerCounterLib, interrupt/timer protocols and PCD bindings require Mu API integration; U3 interrupt numbers and timer frequency remain unverified. Not wired into DSC/FDF.
- Library/MtkUartSerialPortLib stages reference MTK SerialPortLib (base 0x11002000, clock 26 MHz). High-speed 921600 requires PcdUartDefaultBaudRate selection; it is not a hardcoded default. The UART DSC branch selects this local implementation; Mu SerialPortLib ABI, PCD binding and U3 hardware assumptions remain unresolved.
- BootShim source and Makefile already match the reference aside from a newline. AArch64 assembly compiled; linker placement and Mu handoff remain unverified.
- Mu Basecore package sources are absent in this checkout; full C/INF API resolution or build cannot be asserted. No flashing or device testing performed.

## U3 storage integration cleanup

The retained MSDC drivers are `U3Pkg/Drivers/Storage/RooMsdcSnapshot` and `U3Pkg/Drivers/Storage/RooMsdcSd`; U3.dsc references their INFs. The duplicate direct `Drivers` copies were removed. U3.fdf includes `Include/DXE.inc`, which lists the same retained INFs. Internal Roo names remain unchanged. Storage hardware assumptions still require U3 validation.

U3 uses the Mu BootManager design and retains its adapted local PlatformBootManagerLib rather than blindly replacing it with the reference boot flow. The U3 build entry point checks pinned recursive Mu submodules before cleaning outputs and skips setup, update and fetch; toolchain and Stuart dependencies must already be provisioned offline.
