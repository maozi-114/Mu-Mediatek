# U3 USB platform initialization for KDNET

`RooUsbDeviceEntry` prepares the USB PHY and publishes DBG2 only after observed VUSB33 enable/stable status, inherited UNIV2PLL readiness, and USB clock readback pass. Firmware owns platform power/clock/PHY setup only. Windows KDNET owns MUSB SOFTCONN, FADDR, USB enumeration, endpoint state and all FIFOs. No scratch-register handoff magic or fabricated configured connection is used.

## Diagnostic-only standalone EP0 enumeration (default OFF)

Normal builds retain the detached Windows-owned controller contract above. For a
single, explicitly experimental firmware build, append
**`'BLD_*_U3_USB_ENUM_SELF_TEST=1'`** to the existing **`stuart_build`** command
(the quotes prevent shell glob expansion). Do not substitute `--build-config`:
that selects platform configuration rather than setting an EDK II macro.
For a direct BaseTools invocation only, the equivalent is
`build ... -D U3_USB_ENUM_SELF_TEST=1`.

This Stuart translation was checked against the installed edk2toolext:
`VarDict.SetValue('BLD_*_U3_USB_ENUM_SELF_TEST','1',...)` followed by
`GetAllBuildKeyValues('DEBUG')` returns `{'U3_USB_ENUM_SELF_TEST': '1'}`;
`environment/uefi_build.py` appends each such pair as `-D key=value`.
BaseTools `AutoGen/GenMake.py` emits command-line defines as make macros.
The INF deliberately has **no local DEFINE** (the INF parser would substitute it
before make and shadow the command-line value). Instead its GCC/CLANGPDB flags
use `-DU3_USB_ENUM_SELF_TEST=0$(U3_USB_ENUM_SELF_TEST)`: make expands an absent
macro to empty, yielding `0`, while explicit `1` yields `01` (C numeric true).
Use only values `0` and `1`. Remove it or use
`'BLD_*_U3_USB_ENUM_SELF_TEST=0'` to disable; rebuild the module/image when changing
it. Verify the RooUsbDevice generated compile flags contain
`-DU3_USB_ENUM_SELF_TEST=01`, and the module binary contains the unique string
`[U3:USB:ENUM] experimental ffff:0001 EP0 attached, 15s dispatch poll`.
The default-off production module must not contain that marker. Macro plumbing
was source/runtime checked, but no whole-image build was run in this worktree.
Do not deploy the diagnostic image as a normal KDNET image.

After successful normal PHY/detach/DMA preparation, and before publishing DBG2,
`U3UsbRunEnumTest` attaches POWER.SOFTCONN and polls only peripheral EP0 during
DXE driver dispatch. The PC must already be connected and watching USB when the
firmware boots. This intentionally delays dispatch/BDS by up to about 15 seconds;
no timer callback or ExitBootServices loop is involved, so host requests are
serviced even while later boot components have not started. There are no new
UEFI events, allocations, IRQ handlers, DMA transfers, bulk endpoints, or shared
clock/PMIC/resource changes. A performance-counter deadline plus a 150,000-pass
fallback cap (100us delay/pass) prevents waiting forever for an absent host.
Normal counter operation bounds wall time; if the counter is broken, the fallback
bounds iterations rather than guaranteeing exact wall-clock time.

The wire identity is **`ffff:0001`**, deliberately an **unassigned local laboratory
experiment**, not a USB-IF-assigned VID/PID. It must not be shipped or presented as
an assigned identity. Descriptors advertise USB 2.0, 64-byte EP0, a bus-powered
configuration with one vendor-specific interface and **zero non-control
endpoints**, plus English manufacturer/product strings. This is **not MediaTek,
KDNET, CDC or EEM**, and requires no Windows network driver. Windows may show an
unknown/vendor-specific device; lack of a function driver is not an enumeration
failure. Dual-speed device qualifier and other-speed configuration are supplied (the
EP0-only configuration is identical at full/high speed). Unsupported descriptors, class/vendor
requests and malformed standard requests STALL.

GET_DESCRIPTOR is clamped to wLength; the packet engine includes short/ZLP
termination. SET_ADDRESS and SET_CONFIGURATION are deferred until the MUSB status
handshake finishes (DATAEND and TXPKTRDY clear), not applied on receipt of SETUP.
GET_CONFIGURATION and device/interface/EP0 GET_STATUS report actual local state.
RESET/disconnect clears address/configuration and aborts pending transfers;
SETUPEND/SENTSTALL abort pending changes. Status-only requests use
SVDRXPKTRDY|DATAEND, **not** an incorrectly fabricated TXPKTRDY ZLP. On timeout,
role rejection, or normal exit it clears SOFTCONN, masks MUSB IRQ enables, zeros
FADDR/local configuration, flushes EP0, clears pending interrupt status and
restores INDEX. It never leaves a configured state for Windows or invents host
success. Existing read-only ReadyToBoot/EBS snapshots remain unchanged.

Register offsets, byte/word widths, CSR0 commands, byte FIFO accesses and fixed
64-byte EP0 follow the existing reference
`/home/maozi/repo/win_dll-build/MtkMusbKd/{musb_kd.c,musb_regs.h,musb_descriptors.h}`.
No EPn dynamic FIFO sizing/address programming is inferred or performed. The
fixed EP0 window is INDEX=0, CSR0=0x12, COUNT0=0x18 (byte), FIFO0=0x20; no new
uncertain endpoint register layout is introduced. The reference's EP0 handshake
is used without its KD/EEM identity or bulk paths. Observed DEVCTL=0x98 satisfies
the B-device/non-host guard; no SESSION or role override is guessed. POWER=0x21
is preserved except SOFTCONN, retaining inherited HS enable. Actual cable,
pull-up/host reset response, fixed FIFO behavior and DATAEND status completion on
this silicon remain **hardware validation requirements**; host mocks cannot prove
analog connectivity or guarantee successful physical enumeration.

`python3 Platforms/KeenPlus/U3Pkg/Tests/test_usb_enum.py` compiles the production
source with strict MMIO mocks and UBSan: real descriptors, short replies,
multi-packet/ZLP engine, deferred address/configuration, status, STALL, aborted
SETUP, RESET/disconnect, no-host timeout (up/down/stuck counters), role rejection
and exit cleanup. Run it alongside `test_usb_safe.py` and
`test_usb_dbg2_host.py`. No complete UEFI build is asserted by these host tests.

## Corrected original-hardware evidence

The extracted original kernel configuration has `CONFIG_MACH_MT6765=y`, `CONFIG_USB_MTK_HDRC=y`, `CONFIG_MTK_PLATFORM="mt6765"`, `CONFIG_REGULATOR_MT6357=y`, `CONFIG_PHY_MTK_TPHY=y`, and `CONFIG_MTK_MUSB_PHY` unset. The original FDT selects `mediatek,generic-tphy-v1`: COM is port `0x11cc0800 + 0`; shared frequency meter is SIF `0x11cc0000 + 0x100`; ref clock is fixed `clk26m`.

The previously cited `usb20/mt6765/usb20_phy.c` was not the original kernel's selected PHY implementation. Its `PHY3.3v/1.8v` delay comment does not establish an independent VA12/VIO18 regulator requirement. Actual `drivers/phy/mediatek/phy-mtk-tphy.c` init/power paths have no regulator acquisition/voltage/enable operations. The MUSB platform's separate `regulator_get("va12")` failure only prints and continues; the MT6357 regulator table has no VA12 regulator. The original LK binary's PHY power-on also consists of PHY RMW and settling, without extra PMIC rail writes. The board analog supply is inherited from the boot power state, as in those original paths. The implementation does not infer that VIO18 powers this PHY and performs no unknown PMIC writes.

## Implemented source paths

- Bounded read-only WACS2 transaction, serialized at TPL_NOTIFY against keypad callbacks. LK `reg_PMIC_WRAP.h` addresses; MT6357 `LDO_VUSB33_CON1` 0x19ac enable/stable bits15/14 from `upmu_hw.h`.
- Inherited UNIV2PLL enabled, powered, de-isolated and nonzero programmed PCW; no shared PLL retuning. Original FDT APMIXED base 0x1000c000 and Linux `clk-mt6765.c` UNIV2PLL offsets 0x26c/270/278.
- USB_TOP_SEL parent1 at CFG5 0x90, active-high disable gate bit23, SET/CLR 0x94/98; TOPCKGEN+4 update bit22. ICUSB group2 CLR0x84 enables, status0x90 bit8 clear confirms. Other clock fields are preserved.
- Actual generic-v1 TPHY `u2_phy_instance_init`, `PHY_MODE_USB_DEVICE`, `u2_phy_instance_power_on` MT6765 path: UART/GPIO handoff, intrinsic calibration enable, BC11 off, SQTH2, forced device ID, suspend pulse, forced-data/pulldown release, VBUS/AVALID and PHY REV6=1, 800us settling. All PHY accesses are aligned 32-bit RMW.
- Original FDT efuse `0x11c501ac & 0x1f` applied to INTR_CAL as `phy_efuse_set` does; zero raw efuse preserves inherited trim.
- Original frequency-meter HS slew calibration with bounded 200us wait, default4 when frequency count is zero, and oscillator/meter cleanup. No optional device-tree eye overrides exist in the original node.

## Event-time diagnostics and limits

Initialization emits one read-only register snapshot. Read-only `ReadyToBoot` and `ExitBootServices` callbacks emit the same bounded snapshot; they do not reinitialize PHY, allocate memory, poll, or modify controller state. This is diagnostic visibility only and cannot make Windows enumerate a device.

## Verification and limits

`python3 Platforms/KeenPlus/U3Pkg/Tests/test_usb_safe.py` compiles and executes production C with UBSan and strict MMIO mocks. It checks PMIC/rail/PLL/gate rejection before PHY access/DBG2, TPL transaction serialization, clock enable polarity/update addresses, original TPHY/device/efuse/slew register results, frequency count and default paths, and successful readiness publication. No complete UEFI build or physical USB/KDNET connection is claimed by this test. Readiness observes inherited register state; it does not measure analog rail voltages or prove USB signal integrity.
## Detached controller handoff

After PHY readiness, firmware clears POWER.SOFTCONN using an 8-bit access, masks INTRUSBE (8-bit) and INTRTXE/INTRRXE (16-bit), clears only DEVCTL.SESSION through an 8-bit RMW, and resets 8-bit FADDR. Other POWER/DEVCTL observations are preserved. Readback failure withholds DBG2. Firmware does not touch endpoint/FIFO/DMA registers. This establishes detached function and IRQ-mask state only; it does not prove any inherited DMA engine has stopped. The Windows owner must address an active inherited DMA engine before buffer reuse if such state is possible.
## DMA engine handoff

Original kernel configuration also enables `CONFIG_MTK_MUSB_QMU_SUPPORT=y`. After detach, the handoff now writes zero to all eight 16-bit HSDMA control registers (`0x204 + 0x10*n`) as Linux `musbhsdma.c:dma_channel_release` does, then bounds the enable/IRQ-enable readback to 1ms per channel. It separately follows `mtk_qmu_stop`: for eight RX and eight TX queues, active bit0x8000 causes a 32-bit STOP4 command, followed by a bounded 1ms inactive check. Supported QIRQ summaries are masked/read back, and QUCS RX/TX queue enable bits are cleared while preserving HIF and unrelated fields. Any failed engine stop or enable/mask readback withholds DBG2. FIFO data, endpoint CSRs and descriptor pointers are untouched; this is engine quiescence, not buffer/descriptor recovery. Host coverage includes inherited active engines and stuck DMA/queue/queue-enable/IRQ-mask failure paths.