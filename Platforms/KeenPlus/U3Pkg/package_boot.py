#!/usr/bin/env python3
"""Package an existing U3 FD: python3 Platforms/KeenPlus/U3Pkg/package_boot.py OUTPUT.

Requires make, the aarch64 cross toolchain, gzip and magiskboot in PATH.
--original is required; --fd overrides the default FD path.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
DEFAULT_FD = ROOT / 'Build/U3Pkg-AARCH64/RELEASE_CLANG38/FV/U3_UEFI.fd'


def run(*args, cwd=None, stdout=None):
    subprocess.run([str(a) for a in args], cwd=cwd, stdout=stdout, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, help='output boot image (must differ from original)')
    parser.add_argument('--original', type=Path, required=True)
    parser.add_argument('--fd', type=Path, default=DEFAULT_FD)
    args = parser.parse_args()
    original = args.original.resolve(strict=True)
    fd = args.fd.resolve(strict=True)
    output = args.output.absolute()
    if output.is_symlink():
        raise ValueError('output must not be a symlink')
    for source in (original, fd):
        if output.resolve() == source or (output.exists() and os.path.samefile(output, source)):
            raise ValueError('output must not refer to an input file')

    run('make', '-C', ROOT / 'Platforms/KeenPlus/U3Pkg/BootShim', 'clean')
    run('make', '-C', ROOT / 'Platforms/KeenPlus/U3Pkg/BootShim', 'UEFI_BASE=0x50000000', 'UEFI_SIZE=0x00700000')

    # Stage on the output filesystem so the final rename is atomic.
    with tempfile.TemporaryDirectory(prefix='.u3-boot-', dir=output.parent) as temp:
        temp = Path(temp)
        unpack = temp / 'unpack'
        unpack.mkdir()
        original_copy = temp / 'original.img'
        shutil.copyfile(original, original_copy)
        run('magiskboot', 'unpack', original_copy, cwd=unpack)
        payload = temp / 'payload'
        with payload.open('wb') as dest:
            for source in (ROOT / 'Platforms/KeenPlus/U3Pkg/BootShim/BootShim.bin', fd):
                with source.open('rb') as src:
                    shutil.copyfileobj(src, dest)
        # Magiskboot must receive the compressed stream as its kernel file.
        with (unpack / 'kernel').open('wb') as kernel:
            run('gzip', '-n', '-9', '-c', payload, stdout=kernel)
        candidate = temp / 'candidate.img'
        run('magiskboot', 'repack', original_copy, candidate, cwd=unpack)
        os.replace(candidate, output)
    print(f'Wrote {output}')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f'error: {error}', file=sys.stderr)
        sys.exit(1)
