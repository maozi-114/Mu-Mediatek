#!/bin/bash
# Packaging is explicit: a device-specific original boot image is required.
if [ -z "${U3_ORIGINAL_BOOT:-}" ]; then
  _warn "U3 firmware built; set U3_ORIGINAL_BOOT to package a boot image."
else
  python3 Platforms/KeenPlus/U3Pkg/package_boot.py "Mu-U3.img" \
    --original "${U3_ORIGINAL_BOOT}" \
    --fd "Build/U3Pkg-AARCH64/${_TARGET_BUILD_MODE}_${TOOL_CHAIN_TAG}/FV/U3_UEFI.fd" \
    || _error "Failed to package U3 boot image."
fi
