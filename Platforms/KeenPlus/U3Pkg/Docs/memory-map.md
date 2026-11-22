# U3 memory map evidence

Saved U3 boot FDT: `/mnt/c/Users/Administrator/Desktop/maozi/tmp/u3/fdt`.
`fdtget -t x <fdt> /memory reg` returns `0 40000000 1 0`: 4 GiB at
0x40000000, exclusive end 0x140000000. `python3
Platforms/KeenPlus/U3Pkg/Docs/check_memory_map.py <fdt>` validates all 20
numbered `/reserved-memory/mblock-*` ranges against the static descriptors:
fully covered by MEM_RES/Reserv, no overlap with Conv, no SYS_MEM or Conv
outside FDT RAM, and no descriptor overlaps. The 0xbfff0000..0xbffff000
gap is intentionally unmapped.

This is a scoped static check, not proof of all runtime ownership. LK scratch
and boot buffers are not automatically permanent reservations; runtime handoff
and device behavior still require testing. Other FDT reserved-memory nodes,
including dynamic CMA allocations, are not asserted to be permanent here.
