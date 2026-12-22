# Intel Gen4/Gen4.5/Gen5 graphics: logical context and power context images

Companion to [Gen4Gen5.md](Gen4Gen5.md) (sections 10.5 and 15.2). It describes what a logical rendering context image holds on the
965 family and the 4-series, how the hardware fills it, and the power context of the mobile 965.

Source: Intel "G45: Volume 1a Graphics Core" programmer's reference manual (PRM), section 6.19 "Logical Context Data" (tables 6-25,
6-26, 6-27, the [DevCTG-B]/[DevEL] cacheline tables) and section 8.9.2 (PWRCTXA); the same section 6.19 of "965/G35 Express Chipset
Family PRM Volume 1 Graphics Core" for 965G/965GM. These are public Intel documents (x.org/docs/intel). The PRM itself says the image
format is device dependent and given "for internal documentation"; the mainline Linux driver never reads or writes inside an image and
only allocates it (`CXT_SIZE`), and the reference user-mode driver never relies on its contents either. Use this layout for
diagnosis (decoding a saved image after a hang) and to understand what survives a context switch; do not build an image by hand.

Device names used by the PRM: [DevBW] = 965G family (Broadwater), [DevCL] = 965GM (Crestline), [DevCTG] = GM45 (Cantiga), [DevEL] =
G45/G43/G41/Q45 (Eaglelake), [DevILK] = Ironlake.

## 1. Allocation and switching

- The image is in graphics memory, 256-byte aligned (the PRM's rule; `MI_SET_CONTEXT` takes address bits 31:11, so in practice align
  to 2 KiB, and the reference driver uses a page).
- Size: `CXT_SIZE` (MMIO 0x21A0) holds the image size including extended state, in 64-byte units minus one; reset value 0x13, i.e.
  20 lines = 1280 bytes. `CXT_SIZE_NOEXT` (0x21A4) is the size without the extended state; reset value 0xF, i.e. 1024 bytes. Both are
  writable (debug); never change them. The mainline driver notes that the register size and the documented layout differ by a few
  cache lines and rounds the allocation up to 4 KiB, which covers both.
- `MI_SET_CONTEXT` dword 1: bits 31:11 address; bit 8 memory space (1 = GGTT); bits 7:4 physical address bits 35:32 (only when the
  address is physical); bit 3 extended state save enable; bit 2 extended state restore enable; bit 1 force restore; bit 0 restore
  inhibit.
- "Extended state" is the sampler palette (`3DSTATE_SAMPLER_PALETTE_LOAD`) and the polygon stipple pattern
  (`3DSTATE_POLY_STIPPLE_PATTERN`). They are saved only when the switch away has bit 3 set, and restored only when the switch in has
  bit 2 set.
- Ironlake: the Ironlake PRM ("Intel HD Graphics" Vol. 1 Part 2, section 5.8.1) gives only the 2 KiB-aligned address rule, says the
  format is device dependent and must not be modified, and publishes no layout. Its Vol. 1 Part 3 section 1.1.8.4 shows a `CXT_SIZE`
  with separate power/ring/render/extended/3D fields (reset value 0x1E0CDDD3, write address 0x21A8); that is the Sandy Bridge layout
  carried into the same book. Mainline Linux reads `CXT_SIZE` on Ironlake as on Gen4 (one field, 64-byte units minus one) and follows
  that reading.

## 2. Image layout, 965G, 965GM, and 4-series with per-process GTT off

This is the layout of every image on [DevBW] and [DevCL], and of every image on [DevCTG]/[DevEL] while per-process GTT and run lists
are disabled (which is how every driver of this document runs them). The image is a command stream: on restore the command streamer
executes it. "dw" is the dword index in hex.

| dw | Content |
|---|---|
| 00 | `MI_NOOP` |
| 01 | `MI_LOAD_REGISTER_IMM`, length field 0x2B (22 address/data pairs follow) |
| 02-03 | CACHE_MODE_0 address, data |
| 04-05 | CACHE_MODE_1 address, data |
| 06-07 | MI_ARB_STATE address, data |
| 08-09 | INSTPM address, data |
| 0A-0D | IA_VERTICES_COUNT low address, low data, high address, high data |
| 0E-11 | IA_PRIMITIVES_COUNT, same four dwords |
| 12-15 | VS_INVOCATION_COUNT |
| 16-19 | GS_INVOCATION_COUNT |
| 1A-1D | GS_PRIMITIVES_COUNT |
| 1E-21 | CL_INVOCATION_COUNT |
| 22-25 | CL_PRIMITIVES_COUNT |
| 26-29 | PS_INVOCATION_COUNT |
| 2A-2D | PS_DEPTH_COUNT |
| 2E-2F | `MI_NOOP` x 2 |
| 30 | `PIPELINE_SELECT` (the pipeline in use) |
| 31-32 | `CS_URB_STATE` |
| 33-35 | `URB_FENCE` |
| 36-37 | `CONSTANT_BUFFER` with the valid bit clear (frees the constant URB before the fences are restored) |
| 38-3D | `STATE_BASE_ADDRESS` (general, surface, indirect object base; general and indirect object upper bounds) |
| 3E-3F | `STATE_SIP` |
| 40-43 | `3DSTATE_DRAWING_RECTANGLE` |
| 44-48 | `3DSTATE_DEPTH_BUFFER` |
| 49-58 | `3DSTATE_CHROMA_KEY` x 4 (table index 0..3, 4 dwords each) |
| 59-5D | `3DSTATE_CONSTANT_COLOR` (the PRM table prints the colour dwords in the order red, blue, green, alpha; the command itself is red, green, blue, alpha) |
| 5E-5F | `3DSTATE_GLOBAL_DEPTH_OFFSET_CLAMP` |
| 60-61 | `3DSTATE_POLY_STIPPLE_OFFSET` |
| 62-64 | `3DSTATE_LINE_STIPPLE`, saved with the hardware's current repeat counter (dword 1 bits 29:21) and stipple index (bits 19:16) and the "modify enable" bit 31 set, so that a restore continues a stipple pattern mid-line |
| 65-67 | `MEDIA_STATE_POINTERS` (a `MI_NOOP` triple unless the context issued the command) |
| 68-6E | `3DSTATE_PIPELINED_POINTERS` (VS, GS, CLIP, SF, WM, CC; `MI_NOOP`s unless issued) |
| 6F-74 | `3DSTATE_BINDING_TABLE_POINTERS` |
| 75-76 | `CONSTANT_BUFFER` (the real one, with its valid bit and address) |
| 77 | `MI_NOOP` |
| 78-87 | Reserved (left over from an earlier blitter state area; contents undefined) |
| 88-8A | `3DSTATE_INDEX_BUFFER` |
| 8B-CF | `3DSTATE_VERTEX_BUFFERS` for all 17 buffers (length field 0x32: 17 x 4 dwords) |
| D0-F4 | `3DSTATE_VERTEX_ELEMENTS` for all 18 elements (length field 0x23: 18 x 2 dwords) |
| F5 | `3DSTATE_VF_STATISTICS` |
| F6-FF | `MI_NOOP` |
| 100-110 | `3DSTATE_SAMPLER_PALETTE_LOAD` (extended state only) |
| 111-117 | `MI_NOOP` |
| 118-138 | `3DSTATE_POLY_STIPPLE_PATTERN` (extended state only) |
| 139-13F | `MI_NOOP` |

Consequences for a driver:

1. The hardware has exactly **17 vertex buffers (index 0..16) and 18 vertex elements**; the image saves all of them. The same limits
   are stated in the vertex-fetch chapter of the Ironlake PRM (Vol. 2 Part 1, `VERTEX_BUFFER_STATE` "Vertex Buffer Index" range
   [0,16] before Gen6; "up to 18 vertex elements").
2. The constant buffer is saved and restored as a command. When restored it is executed, so the address in it must still be valid;
   this is why the drivers set ECOSKPD bit 4 ("constant buffer save/restore disable", main document 7.5) on the 965 and 4-series.
3. Unit states (VS, GS, CLIP, SF, WM, CC), binding tables, surface states, samplers and kernels are **not** in the image: only the
   pointers to them. They must still be in memory, unchanged, when the context is restored.
4. Pipelined state is re-executed on restore, so a context that has never set it must not leave garbage there: a new context uses
   restore inhibit (main document 10.5).

### 2.1 Values for a new context

Table 6-27 of the G45 PRM gives the value each saved field should hold in a context that does not use it (the state current at the
first switch-out becomes the image, so a driver initialises these before the first switch):

| State | Value |
|---|---|
| `URB_FENCE` | CLIP fence 192, GS fence 128, VS fence 64, CS fence 256, VFE fence 0, SF fence 252 (all reallocate bits set) |
| `CS_URB_STATE` | 0 entries |
| `STATE_BASE_ADDRESS` | all bases 0, modify bits set; upper bounds 0 (no check) |
| `3DSTATE_DRAWING_RECTANGLE` | minimum 0,0; maximum 8191,8191; origin 0,0 |
| `3DSTATE_DEPTH_BUFFER` | surface type NULL, Y-major walk, format D32_FLOAT, everything else 0 |
| `3DSTATE_CONSTANT_COLOR` | 1.0 in all four channels |
| `3DSTATE_VERTEX_BUFFERS` | all 17: pitch 0, address 0, per-vertex access, max index 0 |
| `3DSTATE_VERTEX_ELEMENTS` | all 18: not valid, buffer 0, format 0, offset 0, component 0 = store 0, components 1..3 = no store |
| Everything else | 0 (sampler palette and stipple pattern only when the context uses extended save) |

State that has no usable default and must be programmed by every context that draws (G45 PRM table 6-26): for 3D,
`PIPELINE_SELECT` (3D), `CS_URB_STATE` large enough for the constants used, `3DSTATE_PIPELINED_POINTERS` and
`3DSTATE_BINDING_TABLE_POINTERS` pointing at valid structures for every enabled unit, `STATE_BASE_ADDRESS`, `URB_FENCE` giving every
enabled unit enough entries (only VS and CLIP can be disabled), `CONSTANT_BUFFER` if constants are used, `STATE_SIP` if any thread
enables exceptions. For media: `PIPELINE_SELECT` (media), `MEDIA_STATE_POINTERS`, `STATE_BASE_ADDRESS`, `URB_FENCE` with a VFE
section, `CS_URB_STATE` and `CONSTANT_BUFFER` if constants are used.

## 3. Image layout, GM45 B-step and G45 family with per-process GTT and run lists

[DevCTG-B] and [DevEL] can run contexts with a per-process GTT and hardware run lists. In that mode the image is not a command stream
but a register dump, and it is followed by the context's own ring buffer (4 pages, starting at image + 4 KiB) and a per-process
hardware status page. No driver of this document uses this mode (the per-process GTT is kept disabled, main document 5.1), but a hang
dump taken in it looks like this. Cache-line map (64-byte lines):

| Line | Content |
|---|---|
| 0 | Ring registers and per-address-space data; the only part software initialises |
| 1-2 | Probe-valid registers (per-process mode only) |
| 3-8 | Non-pipelined 3D state |
| 9-19 | Sampler palettes (extended state only) |
| 1A-1C | Polygon stipple pattern (extended state only) |
| 1D-1E | Reserved |
| 1F | Media PRT state |
| 20-27 | Pipelined 3D and media state (stored here only when per-process GTT and run lists are **disabled**) |
| 28-3F | Reserved |

Dword map of the register part:

| dw | Content |
|---|---|
| 00 | Context control |
| 01 | Ring head |
| 02 | Ring tail |
| 03 | Batch buffer current head |
| 04 | Batch buffer state |
| 05 | Page-directory cache valid |
| 07 | Page-directory base |
| 08-0D | Miscellaneous ring state |
| 10-2F | Probe-valid registers |
| 30-49 | Pipeline statistics counters (including the stream-output counters at 38-3F) |
| 4A | CACHE_MODE_0 |
| 4B | CACHE_MODE_1 |
| 4C | MI_ARB_STATE |
| 4D | INSTPM |
| 4E | EXCC |
| 4F | MI_MODE |
| 50 | Selected pipeline |
| 51-56 | `STATE_BASE_ADDRESS` fields |
| 57-58 | `STATE_SIP` |
| 59-5C | Drawing rectangle |
| 5D-5F | `3DSTATE_AA_LINE_PARAMS` |
| 60-65 | Depth buffer |
| 66-6A | Constant colour |
| 6B-6C | Polygon stipple offset |
| 6D-6F | Line stipple |
| 70-71 | Global depth offset clamp |
| 80-8F | Chroma keys |
| 90-190 | Sampler palette 0 |
| 197-297 | Sampler palette 1 |
| 2A0-2C0 | Polygon stipple pattern |
| 2F0-2FF | Media PRT state |
| 300-314 | Pipelined pointers, binding table pointers, media state pointers, URB fence, CS URB state, constant buffer, index buffer (header-less) |
| 315-358 | Vertex buffers (68 dwords = 17 x 4) |
| 359-37C | Vertex elements (36 dwords = 18 x 2) |
| 37D | VF statistics enable |

The exact dword-by-dword split of lines 300-314 is in the PRM table; it was not transcribed here because no driver mode uses it.

## 4. Power context (965GM only)

The mobile 965 ([DevCL]) can remove the voltage from the render clock domain when idle. To do so it needs a "power context" in
graphics memory into which it saves the state it would otherwise lose. PWRCTXA (MMIO 0x2088) is marked [DevCL] only in both the 965
and the G45 PRM, and the Ironlake PRM does not list it. Mainline Linux, igt-gpu-tools (`lib/intel_reg.h`) and xf86-video-intel
(`src/legacy/i810/i810_reg.h`) annotate it "965GM+ only", i.e. 965GM and later, which would include GM45 and Ironlake; none of them
writes it. Fields (PRM):

| Bits | Field |
|---|---|
| 31:12 | Power context address, a 4 KiB-aligned GGTT address |
| 11:5 | Reserved, 0 |
| 4:1 | Size in 4 KiB pages, read only; only 0 (= one 4 KiB page) is defined |
| 0 | Enable. While 0 the hardware does not lower the render voltage |

Power context layout (a command stream, like the logical context):

| dw | Content |
|---|---|
| 00 | `MI_NOOP` |
| 01 | `MI_LOAD_REGISTER_IMM`, all bytes enabled, length field 0xA |
| 02-03 | Scratch-pad register address, data |
| 04-05 | EXCC address; data with write mask 0x1F in bits 20:16 and the user condition codes in 4:0 |
| 06-07 | Ring tail register address; tail offset (never saved on a context switch), "in use" bit always saved as 0 |
| 08-09 | Ring start register address; start address |
| 0A-0B | Ring head register address; wrap count and head offset (restored after the start register, because writing the start resets the head) |
| 0C-0D | Ring control register address; length, RB wait (bit 11), arbitration off (10), in time slice (9), disable register access (8), automatic head report (2:1), enable (0) |
| 0E-0F | `MI_SET_CONTEXT` with the address and flags of the current logical context, which the restore then loads |

The PRM refers to the device EDS (not public) for the remaining rules, including the sequence that makes the hardware use the power
context. No driver in the reference trees enables it: mainline Linux only defines the register, and the reference user-mode driver
never touches it. A driver for this document leaves PWRCTXA at 0. Ironlake render standby is described in main document 15.2. See
Open gaps in the main document.
