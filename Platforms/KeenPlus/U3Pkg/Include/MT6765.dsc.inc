## @file
#
#  Copyright (c) 2011-2015, ARM Limited. All rights reserved.
#  Copyright (c) 2014, Linaro Limited. All rights reserved.
#  Copyright (c) 2015 - 2016, Intel Corporation. All rights reserved.
#  Copyright (c) 2018 - 2019, Bingxing Wang. All rights reserved.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
#
##

# U3 shim based on MT6765Pkg/MT6765Pkg.dsc.inc. The upstream include
# pulls in MediatekPkg components unconditionally (including PrePi, GIC and
# SimpleFb), so use U3 component selection until those are parameterized.
# SoC libraries and drivers below still resolve to upstream MT6765Pkg.

# SoC Defines
[Defines]
  USE_PHYSICAL_TIMER          = 1
  PRECOMPILED_CRYPTO_BINARIES = 0

[BuildOptions.common]
  # Replace the upstream SoC flag here, rather than append an earlier flag.
  *_*_AARCH64_CC_FLAGS = -march=armv8-a

[PcdsFixedAtBuild.common]
  gArmTokenSpaceGuid.PcdArmArchTimerFreqInHz|13000000
  gArmTokenSpaceGuid.PcdArmArchTimerSecIntrNum|13
  gArmTokenSpaceGuid.PcdArmArchTimerIntrNum|14
  gArmTokenSpaceGuid.PcdArmArchTimerVirtIntrNum|11
  gArmTokenSpaceGuid.PcdArmArchTimerHypIntrNum|10
  gArmTokenSpaceGuid.PcdGicDistributorBase|0x0c000000
  gArmTokenSpaceGuid.PcdGicRedistributorsBase|0x0c100000
  gArmTokenSpaceGuid.PcdGicInterruptInterfaceBase|0x0c400000

  gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiDefaultOemRevision|0x00006765
  gEmbeddedTokenSpaceGuid.PcdInterruptBaseAddress|0x0c400000

  gMediatekPkgTokenSpaceGuid.PcdSmbiosProcessorModel|"Mediatek (TM) MT6765 @ 2.30 GHz"
  gMediatekPkgTokenSpaceGuid.PcdSmbiosProcessorRetailModel|"MT6765"

  gArmPlatformTokenSpaceGuid.PcdCoreCount|4
  gArmPlatformTokenSpaceGuid.PcdClusterCount|1

[LibraryClasses.common]
  GpioLib|Silicon/Mediatek/MT6765Pkg/Library/GpioLib/GpioLib.inf
  PlatformPeiLib|MT6765Pkg/Library/PlatformPeiLib/PlatformPeiLib.inf
  PlatformPrePiLib|U3Pkg/Library/PlatformPrePiLib/PlatformPrePiLib.inf
  HwResetSystemLib|ArmPkg/Library/ArmSmcPsciResetSystemLib/ArmSmcPsciResetSystemLib.inf
  ResetSystemLib|ArmPkg/Library/ArmSmcPsciResetSystemLib/ArmSmcPsciResetSystemLib.inf

[Components.common]
  MT6765Pkg/Drivers/SmBiosTableDxe/SmBiosTableDxe.inf

!include U3Pkg/Include/Mediatek.dsc.inc
