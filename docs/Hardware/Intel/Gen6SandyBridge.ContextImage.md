# Intel Gen6 Sandy Bridge: logical context images

Companion to [Gen6SandyBridge.md](Gen6SandyBridge.md), section 10.5. It gives the layout of the render engine's context image that
MI_SET_CONTEXT saves and restores, the register contexts the PRM defines for the video and blitter engines, and the per-process
hardware status page.

Source: Intel, "Intel OpenSource HD Graphics Programmer's Reference Manual (PRM) for the 2011 Intel Core Processor Family" (May
2011), Volume 1 Part 1 "Graphics Core", sections 7.19.3 to 7.19.11. Linux and Mesa never parse the image: Linux only allocates it
(size from CXT_SIZE), fills it once from the golden state batch ([Gen6SandyBridge.GoldenState.md](Gen6SandyBridge.GoldenState.md))
and copies it. A driver does not need this layout to use contexts; it helps when reading an image in an error dump or deciding which
state survives a switch.

## 1. Overall layout of a render context

- Without the per-process GTT: the image is the register/state context of section 2, with the pipelined 3D state (section 3) stored
  inside it.
- With the per-process GTT enabled: the image is 11 pages of 4 KiB: the register/state context, the probe list, 4 pages of
  pipelined state, 4 pages of ring buffer (commands the pipeline must re-issue), and the per-process hardware status page
  (section 5). Software must never read or write the pipelined-state and ring-buffer pages.

## 2. Register/state context (render engine)

Cache lines of 64 bytes (16 dwords):

| Cache lines | Dwords | Content |
|-------------|--------|---------|
| 0 | 0x00 to 0x0F | ring registers and address-space state; the only dwords software must initialise in a new image |
| 1 to 2 | 0x10 to 0x2F | probe-valid registers (per-process GTT only) |
| 3 to 0xA | 0x30 to 0xAF | non-pipelined 3D state |
| 0xB to 0xD | 0xB0 to 0xDF | media state |
| 0xE | 0xE0 to 0xEF | media persistent-root-thread data |
| 0x10 to 0x30 | 0x100 to 0x30F | sampler palettes (extended state only) |
| 0x31 to 0x33 | 0x310 to 0x33F | polygon stipple pattern (extended state only) |
| 0x34 to 0x39 | 0x340 to 0x39F | image enhancement (film-mode detection, skin-tone detection, ACE histogram) |

"Extended state" is saved and restored only when MI_SET_CONTEXT's extended save and restore bits are set.

Dword by dword. Columns as in the PRM: "Inhibit" = restored even when the switch inhibits restore (R) or not (NR); "PPGTT on" and
"PPGTT off" = saved and restored (S/R), restored only (R) or neither (X) in that mode; "Init" = software must set it before the
image is first used.

| Dword | Content | Inhibit | PPGTT on | PPGTT off | Init |
|-------|---------|---------|----------|-----------|------|
| 0x00 | context control | R | S/R | X | yes |
| 0x01 | ring head pointer | R | S/R | X | yes |
| 0x02 | ring tail pointer | R | R | X | yes |
| 0x03 | batch buffer current head | NR | S/R | X | no |
| 0x04 | batch buffer state | NR | S/R | X | no |
| 0x05 | PPGTT directory-cache valid register | R | R | X | yes |
| 0x06 | reserved (directory-cache valid, high) | NR | X | X | |
| 0x07 | page-directory base | R | R | X | yes |
| 0x08 | read offset in the pipelined-state page, and protected-content flags | NR | S/R | X | no |
| 0x09 | committed vertex number | NR | S/R | X | no |
| 0x0A | committed instance ID | NR | S/R | X | no |
| 0x0B | committed primitive ID | NR | S/R | X | no |
| 0x0C | super-span count | NR | S/R | X | no |
| 0x0D | VDI walker data | NR | S/R | X | no |
| 0x0E | CCID register | NR | X | X | |
| 0x0F | reserved | | | | |
| 0x10 to 0x2F | probe-valid registers (two blocks of 16) | R | S/R | X | yes |

From dword 0x30 on, the state is saved and restored in both modes:

| Dwords | Content |
|--------|---------|
| 0x30 to 0x31 | IA_VERTICES_COUNT |
| 0x32 to 0x33 | IA_PRIMITIVES_COUNT |
| 0x34 to 0x35 | VS_INVOCATION_COUNT |
| 0x36 to 0x37 | GS_INVOCATION_COUNT |
| 0x38 to 0x39 | SO_NUM_PRIMS_WRITTEN |
| 0x3A to 0x3B | SO_PRIM_STORAGE_NEEDED |
| 0x3C to 0x3F | streamed vertex buffer indices 0 to 3 |
| 0x40 to 0x41 | GS_PRIMITIVES_COUNT |
| 0x42 to 0x43 | CL_INVOCATION_COUNT |
| 0x44 to 0x45 | CL_PRIMITIVES_COUNT |
| 0x46 to 0x47 | PS_INVOCATION_COUNT |
| 0x48 to 0x49 | PS_DEPTH_COUNT |
| 0x4A | CACHE_MODE_0 |
| 0x4B | CACHE_MODE_1 |
| 0x4C | reserved |
| 0x4D | INSTPM |
| 0x4E | EXCC |
| 0x4F | MI_MODE |
| 0x50 to 0x53 | maximum streamed vertex buffer indices 0 to 3 |
| 0x54 | render watchdog counter control |
| 0x55 | render watchdog counter threshold |
| 0x56 | frame-buffer compression render-target base address |
| 0x57 | reserved |
| 0x58 | RVSYNC (semaphore mailbox written by the video engine) |
| 0x59 | RBSYNC (semaphore mailbox written by the blitter) |
| 0x5A to 0x5B | gateway timestamp delta |
| 0x5C | TIMESTAMP, low dword |
| 0x5D | VFE debug counter |
| 0x5E | ARB_OFF counter |
| 0x5F | ARB_OFF threshold |
| 0x60 | PIPELINE_SELECT |
| 0x61 to 0x6A | STATE_BASE_ADDRESS (10 dwords) |
| 0x6B to 0x6F | reserved |
| 0x70 to 0x71 | STATE_SIP |
| 0x72 to 0x75 | 3DSTATE_DRAWING_RECTANGLE |
| 0x76 to 0x78 | 3DSTATE_AA_LINE_PARAMETERS |
| 0x79 to 0x7F | 3DSTATE_DEPTH_BUFFER |
| 0x80 to 0x84 | reserved |
| 0x85 to 0x86 | 3DSTATE_POLY_STIPPLE_OFFSET |
| 0x87 to 0x89 | 3DSTATE_LINE_STIPPLE |
| 0x8A to 0x8F | reserved |
| 0x90 to 0x92 | 3DSTATE_HIER_DEPTH_BUFFER |
| 0x93 to 0x95 | 3DSTATE_STENCIL_BUFFER |
| 0x96 to 0x97 | 3DSTATE_CLEAR_PARAMS |
| 0x98 to 0x99 | 3DSTATE_MONOFILTER_SIZE |
| 0x9A to 0x9C | 3DSTATE_MULTISAMPLE |
| 0x9D to 0x9F | reserved |
| 0xA0 to 0xAF | 3DSTATE_CHROMA_KEY 0 to 3 (4 dwords each) |
| 0xB0 to 0xB7 | MEDIA_VFE_STATE |
| 0xB8 to 0xBB | MEDIA_CURBE_LOAD |
| 0xBC to 0xBF | MEDIA_INTERFACE_DESCRIPTOR_LOAD |
| 0xC0 to 0xDF | gateway barrier state |
| 0xE0 to 0xEF | media persistent-root-thread data |
| 0xF0 to 0xFF | reserved |
| 0x100 to 0x200 | 3DSTATE_SAMPLER_PALETTE_LOAD0 (257 dwords) |
| 0x201 to 0x206 | reserved |
| 0x207 to 0x307 | 3DSTATE_SAMPLER_PALETTE_LOAD1 |
| 0x308 to 0x30F | reserved |
| 0x310 to 0x330 | 3DSTATE_POLY_STIPPLE_PATTERN (33 dwords) |
| 0x331 to 0x33F | reserved |
| 0x340 to 0x34F | film-mode detection registers (MMIO 0x5000 to 0x503F) |
| 0x350 to 0x359 | film-mode detection registers (MMIO 0x5040 to 0x5067) |
| 0x35A to 0x35B | skin-tone detection Y minimum / maximum and pixel count (MMIO 0x5070 to 0x5077) |
| 0x35C to 0x35F | reserved |
| 0x360 to 0x39F | ACE histogram, 128 bins (MMIO 0x5080 to 0x517F) |

The PRM prints the start of the ACE histogram as 0x350, which overlaps the film-mode rows; 64 dwords ending at 0x39F after the
reserved 0x35C to 0x35F start at 0x360, as given here.

The statistics counters in dwords 0x30 to 0x49 are the 64-bit query registers of the main document, section 11.10; because they are
in the image, each context keeps its own counts.

## 3. Pipelined 3D state

Stored in the register/state context without the per-process GTT, in the separate pipelined-state pages with it. Dword offsets are
from the start of this section (the PRM's table does not give a usable cache-line number for its position in the non-PPGTT image).

| Dwords | Content |
|--------|---------|
| 0x000 to 0x002 | 3DSTATE_INDEX_BUFFER |
| 0x003 to 0x087 | 3DSTATE_VERTEX_BUFFERS (133 dwords) |
| 0x088 to 0x0CC | 3DSTATE_VERTEX_ELEMENTS (69 dwords) |
| 0x0CD | 3DSTATE_VF_STATISTICS |
| 0x0CE to 0x0CF | reserved |
| 0x0D0 to 0x0D3 | 3DSTATE_BINDING_TABLE_POINTERS |
| 0x0D4 to 0x0D6 | 3DSTATE_URB |
| 0x0D7 to 0x0DA | 3DSTATE_CC_STATE_POINTERS |
| 0x0DB to 0x0DE | 3DSTATE_SAMPLER_STATE_POINTERS |
| 0x0DF to 0x0E2 | 3DSTATE_VIEWPORT_STATE_POINTERS |
| 0x0E3 to 0x0E4 | 3DSTATE_SCISSOR_STATE_POINTERS |
| 0x0E5 to 0x0EA | 3DSTATE_VS |
| 0x0EB to 0x0F1 | 3DSTATE_GS |
| 0x0F2 to 0x0F5 | 3DSTATE_CLIP |
| 0x0F6 to 0x109 | 3DSTATE_SF |
| 0x10A to 0x112 | 3DSTATE_WM |
| 0x113 to 0x114 | 3DSTATE_SAMPLE_MASK |
| 0x115 to 0x119 | 3DSTATE_CONSTANT_VS |
| 0x11A to 0x11E | 3DSTATE_CONSTANT_GS |
| 0x11F to 0x123 | 3DSTATE_CONSTANT_PS |
| 0x124 to 0x1FF | reserved |

Each block holds the command as it was last executed, header included; this is why the golden state batch emits every one of these
commands once: the first save then writes a complete, valid set.

## 4. Video and blitter engine register contexts

The PRM lists a 16-dword register/state context for the video engine and for the blitter, valid only with the per-process GTT; the
"power context" column marks them as saved in the power context (RC6). MI_SET_CONTEXT is a render-engine command, and neither Linux
nor any other driver gives the video or blitter engine a context image on this generation, so a driver re-emits their state in every
batch.

Video engine:

| Dword | Content | Inhibit | PPGTT on | Init |
|-------|---------|---------|----------|------|
| 0x00 | context control | R | S/R | yes |
| 0x01 | ring head | R | S/R | yes |
| 0x02 | ring tail | R | R | yes |
| 0x03 | batch buffer current head | NR | S/R | no |
| 0x04 | batch buffer state | NR | S/R | no |
| 0x05 | PPGTT directory-cache valid | R | R | yes |
| 0x07 | page-directory base | R | R | yes |
| 0x08 to 0x0B | MFX_STATE_POINTER 0 to 3 | NR | S/R | yes |
| 0x0C | media watchdog counter control | NR | S/R | no |
| 0x0D | media watchdog counter threshold | NR | S/R | no |
| 0x0E | current context ID | NR | S/R | no |

Blitter: dwords 0x01, 0x02, 0x05 and 0x07 as for the video engine (0x00, 0x03, 0x04 reserved), dword 0x06 = BCS_SWCTRL (the Y-tiling
select, [Gen6SandyBridge.Blitter.md](Gen6SandyBridge.Blitter.md) section 4), saved and restored; the rest reserved.

## 5. Per-process hardware status page

With the per-process GTT enabled each context has its own status page (the last page of the render image). Dwords:

| Dword | Content |
|-------|---------|
| 0x04 | ring head, written by MI_REPORT_HEAD or the automatic head report (RING_CTL bits 2:1) |
| 0x10 to 0x11 | probe-list slot fault register |
| 0x18 | timestamp of the last switch |
| 0x19 | timestamp when a preemption request was received |
| 0x1A | timestamp when the context restore completed |
| 0x1B | timestamp when the context save finished |
| 0x20 to 0x3FF | free for MI_STORE_DATA_INDEX / MI_STORE_DATA_IMM |

Accesses to the page are always snooped: it must not be in memory where snooping is not allowed, such as stolen memory. The PRM's
status-page tables for the video and blitter engines define only dword 0x04 and the general-purpose range.
