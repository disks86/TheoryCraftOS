# AMD Navi 4x: GFX12 surface swizzle equations

Companion to [Navi4x.md](Navi4x.md), generated from the address library tables in Mesa
(`src/amd/addrlib/src/gfx12/gfx12SwizzlePattern.h`).

For a swizzled surface, the byte offset of an element inside its block is formed bit by bit from the element coordinates:
offset bit *n* is the listed coordinate bit (`X3` is bit 3 of x, `Y`, `Z` likewise, `S` is the sample index). x and y are in
elements (for block-compressed formats, in compressed blocks), z is the slice (3D modes). A `0` in the lowest log2(bytes per
element) positions stands for the byte index inside the element: offset bit *i* there is bit *i* of the byte being addressed (zero
for the element's first byte). Only as many offset bits as the block size has are used: 8 for 256 B, 12 for 4 KiB, 16 for 64 KiB
and 18 for 256 KiB. The tables contain no pipe or bank XOR terms; a per-surface "tile swizzle" value may be ORed into the base
address bits above bit 8 (see [Navi4x.md](Navi4x.md), section 11.4).

Full address of an element (x, y, sample) in slice `s` and mip level `m` (from the GFX12 address library,
`addrlib/src/gfx12/gfx12addrlib.cpp`):

1. Block extent (`bw` x `bh` x `bd`) of the mode, sample count and element size (section 11.3 of the main document).
2. `hw_slice = s / bd`; the surface repeats every `hw_slice_size = slice_size * bd` bytes, where `slice_size` is the size of one
   slice of the whole mip chain.
3. If level `m` is in the mip tail, add the tail origin of the level to the coordinates: `x += tail_x[m]`, `y += tail_y[m]`
   (and `z += 0`); otherwise both are 0.
4. `block_index = (y / bh) * (pitch[m] / bw) + (x / bw)`, where `pitch[m]` is the level's pitch in elements (aligned to `bw`).
5. `address = hw_slice * hw_slice_size + level_offset[m] + block_index * block_size + equation(x, y, s, sample)`.

The mip levels are stored smallest first: the mip tail block (if any) is at offset 0, then the levels outside the tail from the
smallest (highest index) up to level 0, which comes last. `level_offset` and the tail origins are computed as in section 11.3 of
the main document.

| Mode | Samples | Bytes per element | Offset bits 0..17 |
|---|---|---|---|
| 256B_2D | 1 | 1 | X0 X1 Y0 X2 Y1 Y2 X3 Y3 |
| 256B_2D | 1 | 2 | 0 X0 Y0 X1 Y1 X2 Y2 X3 |
| 256B_2D | 1 | 4 | 0 0 X0 Y0 X1 Y1 X2 Y2 |
| 256B_2D | 1 | 8 | 0 0 0 X0 Y0 X1 X2 Y1 |
| 256B_2D | 1 | 16 | 0 0 0 0 X0 Y0 X1 Y1 |
| 256B_2D | 2 | 1 | S0 X0 Y0 X1 Y1 X2 Y2 X3 |
| 256B_2D | 2 | 2 | 0 S0 X0 Y0 X1 Y1 X2 Y2 |
| 256B_2D | 2 | 4 | 0 0 S0 X0 Y0 X1 Y1 X2 |
| 256B_2D | 2 | 8 | 0 0 0 S0 X0 Y0 X1 Y1 |
| 256B_2D | 2 | 16 | 0 0 0 0 S0 X0 Y0 X1 |
| 256B_2D | 4 | 1 | S0 S1 X0 Y0 X1 Y1 X2 Y2 |
| 256B_2D | 4 | 2 | 0 S0 S1 X0 Y0 X1 Y1 X2 |
| 256B_2D | 4 | 4 | 0 0 S0 S1 X0 Y0 X1 Y1 |
| 256B_2D | 4 | 8 | 0 0 0 S0 S1 X0 Y0 X1 |
| 256B_2D | 4 | 16 | 0 0 0 0 S0 S1 X0 Y0 |
| 256B_2D | 8 | 1 | S0 S1 S2 X0 Y0 X1 Y1 X2 |
| 256B_2D | 8 | 2 | 0 S0 S1 S2 X0 Y0 X1 Y1 |
| 256B_2D | 8 | 4 | 0 0 S0 S1 S2 X0 Y0 X1 |
| 256B_2D | 8 | 8 | 0 0 0 S0 S1 S2 X0 Y0 |
| 256B_2D | 8 | 16 | 0 0 0 0 S0 S1 S2 X0 |
| 4KB_2D | 1 | 1 | X0 X1 Y0 X2 Y1 Y2 X3 Y3 Y4 X4 Y5 X5 |
| 4KB_2D | 1 | 2 | 0 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 |
| 4KB_2D | 1 | 4 | 0 0 X0 Y0 X1 Y1 X2 Y2 Y3 X3 Y4 X4 |
| 4KB_2D | 1 | 8 | 0 0 0 X0 Y0 X1 X2 Y1 Y2 X3 Y3 X4 |
| 4KB_2D | 1 | 16 | 0 0 0 0 X0 Y0 X1 Y1 Y2 X2 Y3 X3 |
| 4KB_2D | 2 | 1 | S0 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 |
| 4KB_2D | 2 | 2 | 0 S0 X0 Y0 X1 Y1 X2 Y2 Y3 X3 Y4 X4 |
| 4KB_2D | 2 | 4 | 0 0 S0 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 |
| 4KB_2D | 2 | 8 | 0 0 0 S0 X0 Y0 X1 Y1 Y2 X2 Y3 X3 |
| 4KB_2D | 2 | 16 | 0 0 0 0 S0 X0 Y0 X1 Y1 X2 Y2 X3 |
| 4KB_2D | 4 | 1 | S0 S1 X0 Y0 X1 Y1 X2 Y2 Y3 X3 Y4 X4 |
| 4KB_2D | 4 | 2 | 0 S0 S1 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 |
| 4KB_2D | 4 | 4 | 0 0 S0 S1 X0 Y0 X1 Y1 Y2 X2 Y3 X3 |
| 4KB_2D | 4 | 8 | 0 0 0 S0 S1 X0 Y0 X1 Y1 X2 Y2 X3 |
| 4KB_2D | 4 | 16 | 0 0 0 0 S0 S1 X0 Y0 Y1 X1 Y2 X2 |
| 4KB_2D | 8 | 1 | S0 S1 S2 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 |
| 4KB_2D | 8 | 2 | 0 S0 S1 S2 X0 Y0 X1 Y1 Y2 X2 Y3 X3 |
| 4KB_2D | 8 | 4 | 0 0 S0 S1 S2 X0 Y0 X1 Y1 X2 Y2 X3 |
| 4KB_2D | 8 | 8 | 0 0 0 S0 S1 S2 X0 Y0 Y1 X1 Y2 X2 |
| 4KB_2D | 8 | 16 | 0 0 0 0 S0 S1 S2 X0 Y0 X1 Y1 X2 |
| 64KB_2D | 1 | 1 | X0 X1 Y0 X2 Y1 Y2 X3 Y3 Y4 X4 Y5 X5 Y6 X6 Y7 X7 |
| 64KB_2D | 1 | 2 | 0 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 Y6 X7 |
| 64KB_2D | 1 | 4 | 0 0 X0 Y0 X1 Y1 X2 Y2 Y3 X3 Y4 X4 Y5 X5 Y6 X6 |
| 64KB_2D | 1 | 8 | 0 0 0 X0 Y0 X1 X2 Y1 Y2 X3 Y3 X4 Y4 X5 Y5 X6 |
| 64KB_2D | 1 | 16 | 0 0 0 0 X0 Y0 X1 Y1 Y2 X2 Y3 X3 Y4 X4 Y5 X5 |
| 64KB_2D | 2 | 1 | S0 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 Y6 X7 |
| 64KB_2D | 2 | 2 | 0 S0 X0 Y0 X1 Y1 X2 Y2 Y3 X3 Y4 X4 Y5 X5 Y6 X6 |
| 64KB_2D | 2 | 4 | 0 0 S0 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 |
| 64KB_2D | 2 | 8 | 0 0 0 S0 X0 Y0 X1 Y1 Y2 X2 Y3 X3 Y4 X4 Y5 X5 |
| 64KB_2D | 2 | 16 | 0 0 0 0 S0 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 |
| 64KB_2D | 4 | 1 | S0 S1 X0 Y0 X1 Y1 X2 Y2 Y3 X3 Y4 X4 Y5 X5 Y6 X6 |
| 64KB_2D | 4 | 2 | 0 S0 S1 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 |
| 64KB_2D | 4 | 4 | 0 0 S0 S1 X0 Y0 X1 Y1 Y2 X2 Y3 X3 Y4 X4 Y5 X5 |
| 64KB_2D | 4 | 8 | 0 0 0 S0 S1 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 |
| 64KB_2D | 4 | 16 | 0 0 0 0 S0 S1 X0 Y0 Y1 X1 Y2 X2 Y3 X3 Y4 X4 |
| 64KB_2D | 8 | 1 | S0 S1 S2 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 |
| 64KB_2D | 8 | 2 | 0 S0 S1 S2 X0 Y0 X1 Y1 Y2 X2 Y3 X3 Y4 X4 Y5 X5 |
| 64KB_2D | 8 | 4 | 0 0 S0 S1 S2 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 |
| 64KB_2D | 8 | 8 | 0 0 0 S0 S1 S2 X0 Y0 Y1 X1 Y2 X2 Y3 X3 Y4 X4 |
| 64KB_2D | 8 | 16 | 0 0 0 0 S0 S1 S2 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 |
| 256KB_2D | 1 | 1 | X0 X1 Y0 X2 Y1 Y2 X3 Y3 Y4 X4 Y5 X5 Y6 X6 Y7 X7 Y8 X8 |
| 256KB_2D | 1 | 2 | 0 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 Y6 X7 Y7 X8 |
| 256KB_2D | 1 | 4 | 0 0 X0 Y0 X1 Y1 X2 Y2 Y3 X3 Y4 X4 Y5 X5 Y6 X6 Y7 X7 |
| 256KB_2D | 1 | 8 | 0 0 0 X0 Y0 X1 X2 Y1 Y2 X3 Y3 X4 Y4 X5 Y5 X6 Y6 X7 |
| 256KB_2D | 1 | 16 | 0 0 0 0 X0 Y0 X1 Y1 Y2 X2 Y3 X3 Y4 X4 Y5 X5 Y6 X6 |
| 256KB_2D | 2 | 1 | S0 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 Y6 X7 Y7 X8 |
| 256KB_2D | 2 | 2 | 0 S0 X0 Y0 X1 Y1 X2 Y2 Y3 X3 Y4 X4 Y5 X5 Y6 X6 Y7 X7 |
| 256KB_2D | 2 | 4 | 0 0 S0 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 Y6 X7 |
| 256KB_2D | 2 | 8 | 0 0 0 S0 X0 Y0 X1 Y1 Y2 X2 Y3 X3 Y4 X4 Y5 X5 Y6 X6 |
| 256KB_2D | 2 | 16 | 0 0 0 0 S0 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 |
| 256KB_2D | 4 | 1 | S0 S1 X0 Y0 X1 Y1 X2 Y2 Y3 X3 Y4 X4 Y5 X5 Y6 X6 Y7 X7 |
| 256KB_2D | 4 | 2 | 0 S0 S1 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 Y6 X7 |
| 256KB_2D | 4 | 4 | 0 0 S0 S1 X0 Y0 X1 Y1 Y2 X2 Y3 X3 Y4 X4 Y5 X5 Y6 X6 |
| 256KB_2D | 4 | 8 | 0 0 0 S0 S1 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 |
| 256KB_2D | 4 | 16 | 0 0 0 0 S0 S1 X0 Y0 Y1 X1 Y2 X2 Y3 X3 Y4 X4 Y5 X5 |
| 256KB_2D | 8 | 1 | S0 S1 S2 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 Y6 X7 |
| 256KB_2D | 8 | 2 | 0 S0 S1 S2 X0 Y0 X1 Y1 Y2 X2 Y3 X3 Y4 X4 Y5 X5 Y6 X6 |
| 256KB_2D | 8 | 4 | 0 0 S0 S1 S2 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 Y5 X6 |
| 256KB_2D | 8 | 8 | 0 0 0 S0 S1 S2 X0 Y0 Y1 X1 Y2 X2 Y3 X3 Y4 X4 Y5 X5 |
| 256KB_2D | 8 | 16 | 0 0 0 0 S0 S1 S2 X0 Y0 X1 Y1 X2 Y2 X3 Y3 X4 Y4 X5 |
| 4KB_3D | 1 | 1 | X0 X1 Z0 Y0 Y1 Z1 X2 Z2 Y2 X3 Z3 Y3 |
| 4KB_3D | 1 | 2 | 0 X0 Z0 Y0 X1 Z1 Y1 Z2 Y2 X2 Z3 Y3 |
| 4KB_3D | 1 | 4 | 0 0 X0 Y0 X1 Z0 Y1 Z1 Y2 X2 Z2 Y3 |
| 4KB_3D | 1 | 8 | 0 0 0 X0 Y0 Z0 X1 Z1 Y1 X2 Z2 Y2 |
| 4KB_3D | 1 | 16 | 0 0 0 0 X0 Z0 Y0 Z1 Y1 X1 Z2 Y2 |
| 64KB_3D | 1 | 1 | X0 X1 Z0 Y0 Y1 Z1 X2 Z2 Y2 X3 Z3 Y3 X4 Z4 Y4 X5 |
| 64KB_3D | 1 | 2 | 0 X0 Z0 Y0 X1 Z1 Y1 Z2 Y2 X2 Z3 Y3 X3 Z4 Y4 X4 |
| 64KB_3D | 1 | 4 | 0 0 X0 Y0 X1 Z0 Y1 Z1 Y2 X2 Z2 Y3 X3 Z3 Y4 X4 |
| 64KB_3D | 1 | 8 | 0 0 0 X0 Y0 Z0 X1 Z1 Y1 X2 Z2 Y2 X3 Z3 Y3 X4 |
| 64KB_3D | 1 | 16 | 0 0 0 0 X0 Z0 Y0 Z1 Y1 X1 Z2 Y2 X2 Z3 Y3 X3 |
| 256KB_3D | 1 | 1 | X0 X1 Z0 Y0 Y1 Z1 X2 Z2 Y2 X3 Z3 Y3 X4 Z4 Y4 X5 Z5 Y5 |
| 256KB_3D | 1 | 2 | 0 X0 Z0 Y0 X1 Z1 Y1 Z2 Y2 X2 Z3 Y3 X3 Z4 Y4 X4 Z5 Y5 |
| 256KB_3D | 1 | 4 | 0 0 X0 Y0 X1 Z0 Y1 Z1 Y2 X2 Z2 Y3 X3 Z3 Y4 X4 Z4 Y5 |
| 256KB_3D | 1 | 8 | 0 0 0 X0 Y0 Z0 X1 Z1 Y1 X2 Z2 Y2 X3 Z3 Y3 X4 Z4 Y4 |
| 256KB_3D | 1 | 16 | 0 0 0 0 X0 Z0 Y0 Z1 Y1 X1 Z2 Y2 X2 Z3 Y3 X3 Z4 Y4 |

