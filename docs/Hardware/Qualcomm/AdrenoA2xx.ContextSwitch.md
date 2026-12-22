# Adreno A2xx context save and restore

Companion to [AdrenoA2xx.md](AdrenoA2xx.md). The mainline Linux driver keeps one context and never switches GPU state between
processes; it relies on every user command buffer re-emitting all state (Mesa's restore sequence, main document Section 7).
The vendor KGSL driver instead switches contexts in the ring with command sequences built once per context. This file
describes that mechanism, which is the only documented way to save and restore the A2xx on-chip state (context registers,
constant files, instruction store and GMEM).

Source: msm-3.4 KGSL (`github.com/CyanogenMod/android_kernel_google_msm`, commit 1eec0b48, files
`drivers/gpu/msm/adreno_a2xx.c`, `adreno_drawctxt.c`, `adreno_drawctxt.h`, `adreno_ringbuffer.c`, `adreno.h`,
`adreno_pm4types.h`). Nothing here was tested on hardware for this document; the sequences are as KGSL builds them.

## 1. What has to be saved

| State | Size | How it is reached |
|---|---|---|
| Context registers | 0x2000-0x23ff, but only the ranges listed in Section 4 are switched | `CP_SET_CONSTANT` type 4; read back with `CP_REG_TO_MEM` or shadowed by the CP |
| ALU constants | 2048 dwords (512 vec4) at 0x4000-0x47ff | `CP_SET_CONSTANT` type 0 |
| Fetch constants | 192 dwords (32 slots of 6 dwords) at 0x4800-0x48bf | `CP_SET_CONSTANT` type 1 |
| Boolean constants | 8 dwords (256 bits) at 0x4900-0x4907 | `CP_SET_CONSTANT` type 2 |
| Loop constants | KGSL saves 56 dwords from 0x4908 (Section 6 discusses the size) | `CP_SET_CONSTANT` type 3 |
| Separately handled registers | `SQ_GPR_MANAGEMENT` (0x0d00), `TP0_CHICKEN` (0x0e1e); on A22x also 0x0c01-0x0c1d (`A220_VSC_BIN_SIZE` to `VSC_PIPE_DATA_LENGTH_7`) | type-0 writes, `CP_REG_TO_MEM` |
| Instruction store | A20x/A220: 512 instructions; A225: 1536 (3 dwords each) | `CP_IM_STORE` / `CP_IM_LOAD` |
| Shader partition | `SQ_INST_STORE_MANAGMENT` (0x0d02) and the `CP_SET_SHADER_BASES` value | type 0 / type 3 |
| GMEM | 128-512 KiB | resolve copy (save) and a textured draw (restore) |

## 2. Per-context state buffer

Each context owns one GPU buffer ("gpustate") laid out as follows. Offsets are from its start; the start is 8 KiB
aligned because `CP_LOAD_CONSTANT_CONTEXT` takes an 8 KiB-aligned base.

| Offset | Size | Contents |
|---|---|---|
| 0x0000 | 0x2000 (8 KiB) | ALU constant shadow: image of 0x4000-0x47ff (constant dword n at byte 4 x n) |
| 0x2000 | 0x1000 (4 KiB) | Context register shadow: image of 0x2000-0x23ff (register r at byte 4 x (r - 0x2000)) |
| 0x3000 | 0x3000 (12 KiB); 0x9000 (36 KiB) when shadow writes are disabled | Command buffers built at context creation (save, restore, fixup sequences, quad vertices), including the bool and loop constant shadows, which live inside the restore commands |
| 0x6000 (0xc000 with the 36 KiB command area) | 768 bytes | Fetch constant shadow: 192 dwords. Its `CP_LOAD_CONSTANT_CONTEXT` base is this address rounded down to 8 KiB, so the image must start exactly on an 8 KiB boundary |
| (fetch shadow + 768 + 32) & ~31, i.e. 0x6320 | 3 x istore bytes | Shader shadows, 32-byte aligned: vertex, pixel, shared, each istore_size x 3 x 4 bytes (6 KiB on A20x/A220, 18 KiB on A225) |

A separate buffer, the GMEM shadow, holds the saved GMEM contents (Section 8).

## 3. CP register and constant shadowing

`CP_LOAD_CONSTANT_CONTEXT` (0x2e) has two roles. Payload: [base address, `shadow << 24 | type << 16 | start`, count] for
the constant files, and for registers [base, `shadow << 24 | 4 << 16`, then a list of (`CP_REG(start)`, count) pairs]:

- It loads `count` dwords of the target space from memory, reading the dword for target offset o at base + 4 x o (the
  memory is an image of the target space, as in the main document, Section 10).
- With bit 24 (shadow enable) set, the CP keeps the image current afterwards: every later `CP_SET_CONSTANT` to an
  enabled range is also written to the image in memory. Saving a context then needs no register reads.
- A count of 0 turns shadowing off for that type. KGSL does this at the start of a save so that the next context's
  writes do not land in the old context's image.
- Bit 0 of the base address set forces the CP to treat the image as different from the loaded state ("force mismatch");
  KGSL sets it when it disables shadow writes (configuration option) and re-reads the registers at every save instead.
- The base must be 8 KiB aligned; for types 0 and 1 the type number selects the target space as in `CP_SET_CONSTANT`
  (0 ALU, 1 fetch, 4 registers).

Without shadowing (the `CONFIG_MSM_KGSL_DISABLE_SHADOW_WRITES` variant) the save sequence copies each register and
constant with one `CP_REG_TO_MEM` per dword (CP_CONTEXT_UPDATE first, so the hardware context holds the current values).

## 4. Register ranges switched (inclusive)

The CP is given these ranges (per chip) in the restore packet:

| Range | A20x | A220 | A225 |
|---|---|---|---|
| RB_SURFACE_INFO .. | 0x2000-0x2002 | 0x2000-0x2002 | 0x2000-0x2005 (to `A225_RB_COLOR_INFO3`) |
| COHER_DEST_BASE_0 .. PA_SC_SCREEN_SCISSOR_BR | 0x2006-0x200f | same | same |
| PA_SC_WINDOW_OFFSET .. PA_SC_WINDOW_SCISSOR_BR | 0x2080-0x2082 | same | same |
| VGT_MAX_VTX_INDX .. | 0x2100-0x2109 (to `RB_FOG_COLOR`) | 0x2100-0x2102, 0x2104-0x2109 | 0x2100-0x2103, 0x2104-0x2109 |
| RB_STENCILREFMASK_BF .. PA_CL_VPORT_ZOFFSET | 0x210c-0x2114 | same | same |
| SQ_PROGRAM_CNTL .. SQ_WRAPPING_1 | 0x2180-0x2184 | same | same |
| RB_DEPTHCONTROL .. | 0x2200-0x2208 (to `RB_MODECONTROL`) | 0x2200-0x2202, 0x2204-0x2206, 0x2208-0x220a | same as A220 |
| PA_SU_POINT_SIZE .. | 0x2280-0x2283 (to `PA_SC_LINE_STIPPLE`) | 0x2280-0x2282 | 0x2280-0x2282 |
| PA_SC_VIZ_QUERY | 0x2293 | - | - |
| PA_SC_LINE_CNTL .. SQ_PS_CONST | 0x2300-0x2308 | same | same |
| PA_SC_AA_MASK | 0x2312 | same | same |
| VGT_VERTEX_REUSE_BLOCK_CNTL .. RB_DEPTH_CLEAR | 0x2316-0x231d | 0x2316, 0x2318-0x231d | same as A220 |
| RB_SAMPLE_COUNT_CTL .. RB_COLOR_DEST_MASK | 0x2324-0x2326 | same | same |
| PA_SU_POLY_OFFSET_FRONT_SCALE .. BACK_OFFSET | 0x2380-0x2383 | same | same |
| A225 user clip planes | - | - | 0x2340-0x2357 (`A225_GRAS_UCP0X`..`UCP5W`), 0x2360 (`A225_GRAS_UCP_ENABLED`) |

The register shadow is the whole 4 KiB image of 0x2000-0x23ff; only these ranges are loaded and kept current.

## 5. Save sequence (old context)

Issued in the ring when the GPU switches away from a context (skipped for "preamble" contexts, whose command buffers
re-emit all state):

1. Register save IB (protected mode left on):
   1. `CP_WAIT_FOR_IDLE` twice. The second wait is a hang fix: the CP timed out reading the SQ boolean constants while the
      SQ was busy (the hardware blocks that read until the SQ is idle).
   2. `CP_LOAD_CONSTANT_CONTEXT` [register image base, 4 << 16, 0], [ALU image base, 0, 0], [fetch image base, 1 << 16, 0]:
      stop shadowing (the images are already current).
   3. `CP_REG_TO_MEM` of `SQ_GPR_MANAGEMENT` and `TP0_CHICKEN`, and on A22x of each register 0x0c01-0x0c1d, into the
      value dword of the matching type-0 write in the restore IB (the restore IB patches itself this way).
   4. `CP_REG_TO_MEM` of each boolean constant (8) and loop constant (56) into the payload of the `CP_SET_CONSTANT`
      packets of the restore IB.
2. Shader save IB, only if the context loaded shaders since the last save (run with protected mode off):
   `CP_WAIT_FOR_IDLE`; `CP_REG_TO_MEM` of `SQ_INST_STORE_MANAGMENT` twice (into the restore IB's type-0 payload and into
   the fixup IB); `CP_IM_STORE` [vertex shadow | 0, address of the restore IB's vertex `CP_IM_LOAD` start/size dword],
   the same for pixel (| 1) and shared (| 2); `CP_WAIT_FOR_IDLE`. `CP_IM_STORE` copies the stage's instructions to memory and
   writes the `start << 16 | size` value that `CP_IM_LOAD` needs to the second address.
3. Fixup IB (protection on): type-0 `CP_SCRATCH_REG2` = saved partition; `CP_REG_RMW` [`CP_SCRATCH_REG2`, AND 0x0fff0fff,
   OR istore size code]; `CP_REG_TO_MEM` [`CP_SCRATCH_REG2`, address of the restore IB's `CP_SET_SHADER_BASES` payload]. It is a
   separate IB so that the CP has not prefetched the patched dword before it is written.
4. GMEM save IB if the context asked for GMEM preservation (protection off), then the `TP0_CHICKEN` restore IB
   (`CP_WAIT_FOR_IDLE`, type-0 `TP0_CHICKEN` = saved value). Otherwise the draw workaround of Section 9.

## 6. Restore sequence (new context)

1. Context identifier: `CP_NOP` [0x2eadbeef] (a marker for post-mortem dumps), `CP_MEM_WRITE` of the context id to the
   driver's memstore.
2. GMEM restore IB if a GMEM save happened (protection off), then the `TP0_CHICKEN` restore IB.
3. Register restore IB:
   1. `CP_WAIT_FOR_IDLE`.
   2. `CP_LOAD_CONSTANT_CONTEXT` [register image base, `1 << 24 | 4 << 16`, then (`CP_REG(start)`, count) for every range of
      Section 4]: load and re-enable shadowing.
   3. Type-0 `SQ_GPR_MANAGEMENT` = saved value (0x00040400 before the first save), `CP_WAIT_FOR_IDLE`, type-0 `TP0_CHICKEN`
      = saved value, on A22x type-0 writes of 0x0c01-0x0c1d.
   4. `CP_LOAD_CONSTANT_CONTEXT` [ALU image base, `1 << 24 | 0 << 16 | 0`, 2048] and [fetch image base, `1 << 24 | 1 << 16 | 0`,
      192].
   5. `CP_SET_CONSTANT` [2 << 16 | 0, 8 boolean dwords] and [3 << 16 | 0, 56 loop dwords] (the shadows written by step 1.4
      of the save).
4. Shader restore IB if shaders were saved: `CP_INVALIDATE_STATE` [0x300] (0x100 = vertex, 0x200 = pixel program address and
   size); `CP_SET_SHADER_BASES` [patched value]; type-0 `SQ_INST_STORE_MANAGMENT` = saved partition; `CP_IM_LOAD`
   [vertex shadow | 0, start/size], pixel (| 1), shared (| 2).
5. A20x only: `CP_SET_BIN_BASE_OFFSET` [the context's bin base offset] (opcode 0x4b; see Commands companion).

Loop constants: KGSL saves and restores 56 dwords starting at 0x4908 (0x4908-0x493f), while Xenia's register table
(xenia, `src/xenia/gpu/register_table.inc`) and the shader ISA (5-bit loop index, so 32 loop constants) give 32 loop
constants at 0x4908-0x4927. The extra 24 dwords that KGSL copies fall in the space after the loop constants; whether they
hold state on A2xx is a hardware question (main document, Open gaps).

## 7. Instruction store packets

| Packet | Payload |
|---|---|
| `CP_IM_LOAD` (0x27) | [GPU address \| stage, `start << 16 \| size`]; stage 0 vertex, 1 pixel, 2 shared; address 4-byte aligned (the stage is in bits 1:0) |
| `CP_IM_LOAD_IMMEDIATE` (0x2b) | [stage, `start << 16 \| size`, then size dwords of instructions] |
| `CP_IM_STORE` (0x2c) | [GPU address \| stage, address where the CP writes `start << 16 \| size`]; copies the stage's current program to memory |
| `CP_SET_SHADER_BASES` (0x4a) | [istore size code in bits 31:29 \| vertex base [27:16] \| pixel base [11:0]] (same encoding as `CP_ME_INIT` dword 11) |
| `CP_INVALIDATE_STATE` (0x3b) | [mask]; 0x100 vertex program, 0x200 pixel program; KGSL also uses 0x7fff (everything) after a page-table switch and 0x3f00 before loading its own shaders |

Sizes are in dwords; the start is an instruction index. KGSL's own programs are always loaded at start 0.

## 8. GMEM save and restore

GMEM is saved as one 32-bit-per-pixel surface regardless of what the context rendered:

- Shadow size: start at 64 x 64 pixels and double the height, then the width, alternately, until width x height is at
  least the GMEM size in dwords. 128 KiB gives 128 x 256, 256 KiB 256 x 256, 512 KiB 256 x 512. Format COLORX_8_8_8_8, pitch
  = width. The shadow buffer is zeroed at context creation.
- Bytes per pixel used for the COLORX formats (KGSL table): 4_4_4_4, 1_5_5_5, 5_6_5, 8_8, 16_FLOAT: 2; 8: 1; 8_8_8_8,
  S8_8_8_8, 16_16_FLOAT, 32_FLOAT: 4; 16_16_16_16_FLOAT, 32_32_FLOAT: 8; 32_32_32_32_FLOAT: 16. The matching texture
  formats: FMT_4_4_4_4, FMT_1_5_5_5, FMT_5_6_5, FMT_8, FMT_8_8, FMT_8_8_8_8 (also for S8_8_8_8), FMT_16_FLOAT,
  FMT_16_16_FLOAT, FMT_16_16_16_16_FLOAT, FMT_32_FLOAT, FMT_32_32_FLOAT, FMT_32_32_32_32_FLOAT.

Save (GMEM to memory) IB:

1. `CP_REG_TO_MEM` `TP0_CHICKEN` to the chicken-restore IB, `CP_WAIT_FOR_IDLE`; type-0 `TP0_CHICKEN` = 0 and
   `PA_SC_AA_CONFIG` = 0.
2. `CP_SET_CONSTANT` [1 << 16 | 69 (11 x 6 + 3), 0, quad vertex buffer | 3, 0x30]: fetch dwords 69-71, so the vertex fetch
   constant used is slot 11, sub-slot 2 (dwords 70-71: address | VALID_BUFFER, size 0x30 bytes = 12 dwords);
   `TC_CNTL_STATUS` = 1.
3. `VGT_MAX_VTX_INDX` = 0x00ffffff, `VGT_MIN_VTX_INDX` = 0, `VGT_INDX_OFFSET` = 0, `PA_SC_AA_MASK` = 0xffff,
   `RB_COLORCONTROL` = 0x0c20.
4. Type-0 `SQ_INST_STORE_MANAGMENT` = pixel start; `CP_INVALIDATE_STATE` [0x3f00]; `CP_SET_SHADER_BASES`
   [size code | pixel start]; load a position-only vertex program (18 dwords) and a constant-colour pixel program
   (12 dwords) with `CP_IM_LOAD_IMMEDIATE`.
5. `SQ_PROGRAM_CNTL` = 0x10018001 on A22x, 0x10010001 on A20x; `SQ_CONTEXT_MISC` = 8; `PA_CL_VTE_CNTL` = 0x0b00 (no
   viewport transform, X/Y/Z pre-multiplied by W); `RB_SURFACE_INFO` = shadow pitch; `RB_COLOR_INFO` = format << 0 |
   GMEM base (4 KiB aligned); `RB_DEPTHCONTROL` = 8 (EARLY_Z only) on A22x, 0 on A20x; `PA_SU_SC_MODE_CNTL` = 0x00080240
   (triangles front and back, provoking vertex last); screen scissor (0, 0)-(0x1fff, 0x1fff); window scissor TL
   = 0x80000000 (window offset disabled), BR = (0x1fff, 0x1fff); `PA_CL_VPORT_ZSCALE` = -1.0, `ZOFFSET` = 0;
   `RB_COLOR_MASK` = 0xf; `RB_COLOR_DEST_MASK` = 0xffffffff; `SQ_WRAPPING_0/1` = 0.
6. `RB_COPY_CONTROL` = 0, `RB_COPY_DEST_BASE` = shadow address & ~0xfff, `RB_COPY_DEST_PITCH` = pitch / 32,
   `RB_COPY_DEST_INFO` = 0x0003c008 | format << 4 (linear, all four write bits), `RB_COPY_DEST_OFFSET` = (shadow address &
   0xfff) / bytes per pixel; `RB_MODECONTROL` = 6 (EDRAM copy); `PA_CL_CLIP_CNTL` = 0x00010000.
7. Draw a RECTLIST of the quad: A22x `A220_RB_LRZ_VSC_CONTROL` = 0, `CP_DRAW_INDX` [0, 0x00004088, 3]; A20x `CP_DRAW_INDX`
   [0, 0x00030088] (count 3 in the A20x initiator).

Restore (memory to GMEM) IB: the inverse: a vertex program with position and texture coordinate (24 dwords), a pixel
program sampling texture 0 (15 dwords), `SQ_PROGRAM_CNTL` = 0x10030002 (two exports), a texture constant built from a
template ([TYPE 2 | (pitch / 32) << 22], [address | FMT | 0x800 (OGL clamp policy)], [(width - 1) | (height - 1) << 13],
[0 << 1 | 1 << 4 | 2 << 7 | 3 << 10 | 2 << 23 (identity swizzle, point filters, BASEMAP mip filter)], [0], [1 << 9
(dimension 2D)]), `RB_MODECONTROL` = 4 (colour/depth render), and the same draw.

## 9. Workarounds tied to switching

| Chip | Problem | KGSL action |
|---|---|---|
| A225 | The primitive-construction (PC) block has a cache that is only flushed by draws; many idles without a draw overflow it and hang the GPU | After more than 50 switches without a GMEM save (which draws), issue `CP_SET_CONSTANT` `PA_SU_SC_MODE_CNTL` = 0, `CP_DRAW_INDX` [0, 1 << 14, 0, scratch address, 0], `CP_WAIT_FOR_IDLE` (protection off) |
| A20x, A220 | If the CP drops the "shader space reuse" events it waits forever | On every switch without a GMEM save, issue `CP_SET_SHADER_BASES` [size code \| pixel start] |
| All | Reading the SQ boolean constants while the SQ is busy can hang the CP | Two `CP_WAIT_FOR_IDLE` before the save `CP_REG_TO_MEM`s |
| All | GMEM copies need `TP0_CHICKEN` = 0 | Save it, write 0, restore it afterwards |
| A20x | Bin base offset is per context | `CP_SET_BIN_BASE_OFFSET` after every restore |

## 10. Use in a new driver

A driver that, like mainline Linux and Mesa, makes every command buffer self-contained needs none of this. A driver that
wants preemption-free time slicing between processes with persistent GPU state (for example, to run command streams that
do not re-emit state) needs Sections 2-8. The shadowing method requires firmware that implements `CP_LOAD_CONSTANT_CONTEXT`
with the shadow bit (all six A2xx files in linux-firmware are the KGSL-era microcode, see the main document Section 8).
