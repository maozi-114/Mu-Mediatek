## @file
#
#  Copyright (c) 2011-2015, ARM Limited. All rights reserved.
#  Copyright (c) 2014, Linaro Limited. All rights reserved.
#  Copyright (c) 2015 - 2016, Intel Corporation. All rights reserved.
#  Copyright (c) 2018, Bingxing Wang. All rights reserved.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
#
##

################################################################################
#
# Defines Section - statements that will be processed to create a Makefile.
#
################################################################################
[Defines]
  PLATFORM_NAME                  = U3
  PLATFORM_GUID                  = e8e23574-60b2-4d63-8bce-f1ffad442104
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/U3Pkg-$(ARCH)
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = U3Pkg/U3.fdf
!ifndef $(U3_TOUCH_TEST)
  DEFINE U3_TOUCH_TEST            = 0
!endif

[LibraryClasses.common]
  PlatformMemoryMapLib|U3Pkg/Library/PlatformMemoryMapLib/PlatformMemoryMapLib.inf

[PcdsFixedAtBuild.common]
  # Platform-specific
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x40000000         # Starting address
  gArmTokenSpaceGuid.PcdSystemMemorySize|0xc0000000

  gEfiMdeModulePkgTokenSpaceGuid.PcdFirmwareVendor|L"KeenPlus"   # Device Maintainer

  gArmTokenSpaceGuid.PcdCpuVectorBaseAddress|0x40C40000

  gEmbeddedTokenSpaceGuid.PcdPrePiStackBase|0x40C00000
  gEmbeddedTokenSpaceGuid.PcdPrePiStackSize|0x00040000      # 256K stack

  # SmBios
  gMediatekPkgTokenSpaceGuid.PcdSmbiosSystemVendor|"KeenPlus"
  gMediatekPkgTokenSpaceGuid.PcdSmbiosSystemModel|"U3"
  gMediatekPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"U3"
  gMediatekPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"KeenPlus_U3"
  gMediatekPkgTokenSpaceGuid.PcdSmbiosBoardModel|"U3"

  # Simple FrameBuffer
  gU3TokenSpaceGuid.PcdU3FrameBufferAddress|0x7efe0000
  gU3TokenSpaceGuid.PcdU3FrameBufferWidth|480
  gU3TokenSpaceGuid.PcdU3FrameBufferHeight|640
  gU3TokenSpaceGuid.PcdU3FrameBufferLayers|0
  gMediatekPkgTokenSpaceGuid.PcdMipiFrameBufferWidth|480
  gMediatekPkgTokenSpaceGuid.PcdMipiFrameBufferHeight|640
  gMediatekPkgTokenSpaceGuid.PcdMipiFrameBufferPixelBpp|32

[PcdsDynamicDefault.common]
  gEfiMdeModulePkgTokenSpaceGuid.PcdVideoHorizontalResolution|480
  gEfiMdeModulePkgTokenSpaceGuid.PcdVideoVerticalResolution|640
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoHorizontalResolution|480
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoVerticalResolution|640
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutColumn|60
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutRow|33
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutColumn|60
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutRow|33

[PcdsFixedAtBuild.common]
  gEfiMdePkgTokenSpaceGuid.PcdUartDefaultBaudRate|921600

!include U3Pkg/Include/MT6765.dsc.inc

[LibraryClasses.common]
  PlatformBootManagerLib|U3Pkg/Library/PlatformBootManagerLib/PlatformBootManagerLib.inf
  KeypadDeviceImplLib|U3Pkg/Library/KeypadDeviceImplLib/KeypadDeviceImplLib.inf
  MtkGpioImplLib|U3Pkg/Library/MtkGpioImplLib/MtkGpioImplLib.inf

[Components.common]
  U3Pkg/Drivers/RooGic/ArmGicDxe.inf
  U3Pkg/Drivers/RooGpio/RooGpio.inf
  U3Pkg/Drivers/Storage/RooMsdcSnapshot/RooMsdcSnapshot.inf
  U3Pkg/Drivers/RooSimpleFb/SimpleFbDxe.inf
  U3Pkg/Drivers/RooConsoleClear/RooConsoleClear.inf
  U3Pkg/Drivers/U3AcpiDxe/U3AcpiDxe.inf {
!if $(U3_TOUCH_TEST) == 1
    <BuildOptions>
      GCC:*_*_*_CC_FLAGS = -DU3_TOUCH_TEST=1
      CLANGPDB:*_*_*_CC_FLAGS = -DU3_TOUCH_TEST=1
!endif
  }
  U3Pkg/Drivers/WinBootPatch/WinBootPatch.inf
  U3Pkg/Drivers/RooUsbDevice/RooUsbDevice.inf {
!if $(U3_USB_ENUM_SELF_TEST) == 1
    <BuildOptions>
      GCC:*_*_*_CC_FLAGS = -DU3_USB_ENUM_SELF_TEST=1
      CLANGPDB:*_*_*_CC_FLAGS = -DU3_USB_ENUM_SELF_TEST=1
!endif
  }
