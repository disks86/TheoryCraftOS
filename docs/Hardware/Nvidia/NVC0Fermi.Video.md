# NVC0 Fermi: video decode engines (VP4 and VP5)

Companion of [NVC0Fermi.md](NVC0Fermi.md), section 13.3. It describes the Fermi video decoder (MSVLD, MSPDEC and MSPPP) as the
open drivers program it. The command protocol is the one shared by the VP3, VP4 and VP5 decoders and is written out in full in
[NVE0Kepler.Video.md](NVE0Kepler.Video.md), sections 3 to 9; this file gives what is different or specific on Fermi and points
to those sections for the rest.

Sources:

- Mesa `src/gallium/drivers/nouveau/nvc0/nvc0_video.c`, `nvc0_video_bsp.c`, `nvc0_video_vp.c`, `nvc0_video_ppp.c`,
  `nouveau_vp3_video.c`, `nouveau_vp3_video.h`, `nouveau_vp3_video_bsp.c`, `nouveau_vp3_video_vp.c` (commit 3a97c266).
- Linux `nvkm/engine/msvld/gf100.c`, `mspdec/gf100.c`, `msppp/gf100.c`, `nvkm/engine/falcon.c` (firmware loading, main
  document section 8.5), `nvkm/subdev/mc/gf100.c` (interrupt and reset bits).
- envytools (not mainline; facts from it say so): `docs/hw/vdec/vp3/pvld.rst`, `ppdec.rst`, `pppp.rst` (falcon parameters
  of the VP3/VP4/VP5 engines), `docs/hw/bus/pmc.rst`.

The protocol was reverse-engineered by the Mesa developers; NVIDIA has published no documentation for it. Field names in
quotes are Mesa's.

## 1. Engines and generations

| Chips | Chipset | Decoder generation (Mesa: chipset below 0xd0 is VP4, 0xd0 and above VP5) |
|---|---|---|
| GF100, GF104, GF106, GF108, GF110, GF114, GF116 | 0xc0, 0xc4, 0xc3, 0xc1, 0xc8, 0xce, 0xcf | VP4 |
| GF117, GF119 | 0xd7, 0xd9 | VP5 |

envytools draws the same line: its vµc disassembler names the "VP4" video processor for GT215 up to (not including) GF119 (`docs/envydis/index.rst`), and the falcon versions of the three engines change at GF119 (envytools orders GF117 after GF119, in the GF119 subfamily, `docs/hw/gpu.rst`):

| Engine | Base | Class | Role | Falcon on VP4 (envytools) | Falcon on VP5 (envytools) | PMC interrupt / enable bit | MMU fault engine / hub client | RAMFC context pointer |
|---|---|---|---|---|---|---|---|---|
| MSVLD ("BSP", PVLD) | 0x084000 | 0x90b1 GF100_MSVLD | bitstream parsing (entropy decode) | PVLD v3: falcon version 3, code 0x2000 bytes, data 0x2000 bytes, secret-capable | PVLD v4: falcon version 4, code 0x2000, data 0x1000, secret-capable | 15 / 15 | 0x10 / 0x0d | 0x270 |
| MSPDEC ("VP", PPDEC) | 0x085000 | 0x90b2 GF100_MSPDEC | inverse transform, motion compensation, deblocking (runs the vµc microcode) | PPDEC v2: falcon version 3, code 0x1400, data 0x1000, secret-capable | PPDEC v3: falcon version 4, code 0x1400, data 0x1000, not secret-capable | 17 / 17 | 0x14 / 0x0b | 0x250 |
| MSPPP ("PPP", PPPP) | 0x086000 | 0x90b3 GF100_MSPPP | post-processing: copies the decoded picture into the output surfaces | PPPP v2: falcon version 3, code 0xa00, data 0x800 | PPPP v3: falcon version 4, code 0xa00, data 0x800 | 0 / 1 | 0x11 / 0x0c | 0x260 |

The PMC bits, fault IDs and context pointers agree between nouveau (`mc/gf100.c`, main document sections 13.3 and 14.5) and
envytools. All three falcons are clocked by the video-decoder clock (domain 0x0e in the main document, section 15.2;
envytools "vdec clock").

Engine-specific falcon resources (envytools):

| Engine | Memory interface ports | Engine-specific falcon interrupts |
|---|---|---|
| PVLD | 1 bitstream input, 2 macroblock ring output, 4 "bucket" (temporary) | 9 memory-interface breakpoint, 10 VLD, 11 crypto (PVLD v1 and later, so both VP4 and VP5) |
| PPDEC | 1 macroblock ring input, 2 motion-vector surfaces, 3 unknown (envytools "UNK640+", used for writes), 4 unknown ("UNK680+", used for reads) | 9 memory-interface breakpoint, 10 vµc, 12 crypto (PPDEC v2 = VP4 only); 11, 13, 14 and 15 unknown |
| PPPP | 1 picture input, 2 picture output, 3 film-grain (reads; envytools marks it uncertain), 5 unknown (envytools "UNK480", writes) | 10 output done, 11 output error, 12 front-end error, 13 VC-1 error, 14 film-grain error |

A driver does not touch these ports or interrupts directly: NVIDIA's firmware owns them. They matter only when decoding a
falcon's own error report.

## 2. Firmware

- The three falcons run NVIDIA's firmware taken from the proprietary driver; the kernel loads it (main document, section 8.5:
  `nouveau/nvXX_fuc084`, `_fuc085`, `_fuc086`, or the separate `...c` code and `...d` data files).
- **VP4 also needs per-codec vµc microcode** for MSPDEC, supplied by user space in a 0x4000-byte VRAM buffer (kind 0xfe, tile
  mode 0x10). Mesa reads it from `/lib/firmware/nouveau/vuc-mpeg12-0` (MPEG-1/2), `vuc-vc1-0` (VC-1) or `vuc-h264-0` (H.264).
  (The `vuc-vp3-*` files with the same layout are for the VP3 chips G98, MCP77/78 and earlier; they are not used on Fermi.)
  - The file must be smaller than 0x4000 bytes and a multiple of 256 bytes, or Mesa refuses it.
  - Mesa strips the trailing run of repeated 32-bit words; the remaining length L must end in the byte 0xe0 (MPEG), 0xac (VC-1)
    or 0x70 (H.264).
  - The image is split into two parts at a fixed offset S = 0x2e0 (MPEG), 0x3ac (VC-1) or 0x370 (H.264), and the "fw_sizes"
    word given to MSPDEC is `S << 16 | (L - S)`.
  - At each MSPDEC submission method 0x070c = fw_sizes and method 0x0728 = buffer address >> 8.
- **VP5** (GF117, GF119) carries the vµc code in the falcon firmware: Mesa allocates no microcode buffer and writes 0 to both
  methods 0x070c and 0x0728, exactly as on Kepler.
- Presence: Mesa creates a channel and a GF100_MSVLD object on it; if that succeeds it assumes the MSVLD, MSPDEC and MSPPP
  firmware are all present. On VP4 it then also requires the codec's `vuc-*` file to exist and be larger than 1000 bytes before it
  offers that codec.

## 3. Channel and objects

This is the main difference from Kepler. On Fermi all three objects live in **one channel** (Mesa creates a single channel with
the Fermi channel arguments, no engine selector) and **one push buffer**:

| Object | Subchannel | Object handle used by Mesa | Class |
|---|---|---|---|
| BSP (MSVLD) | 5 | 0x000390b1 | 0x90b1 |
| VP (MSPDEC) | 6 | 0x000190b2 | 0x90b2 |
| PPP (MSPPP) | 7 | 0x000290b3 | 0x90b3 |

Each object is bound once with method 0x0000 on its subchannel. PFIFO routes a method to the engine whose object is bound on that
subchannel (the RAMFC words 0x0a4/0x0a8 hold the engine of each subchannel, main document section 10.3), so the three engines run
from one channel. Per frame Mesa writes the BSP methods, then the VP methods, then the PPP methods into the same push buffer, kicking
the push buffer after each stage's execute method (0x0300), with no semaphore between the stages. Mesa therefore relies on the channel delivering each stage's work
after the previous stage's, plus the two-deep rotation of the bitstream and intermediate buffers. envytools (`docs/hw/fifo/puller.rst`,
not mainline) states the rule that makes this work: engines run asynchronously, but when the puller has to pass a method to
a different engine than the one the channel used last, it first waits until that last engine has finished this channel's
work; the REF_CNT method (0x0050) likewise waits for the last engine to go idle. envytools marks this as still to be verified
on every card family, and no source tests it on Fermi video (section 6). A driver that wants a guarantee independent of it can release a semaphore from one stage (0x0240-0x0248 with 0x0300 bit 0) and acquire it with the
channel's host semaphore methods before the next stage (main document, section 10.10). (On Kepler each engine has its own
channel, so this ordering must come from semaphores.)

Setup sequence on the channel, as Mesa does it:

1. Bind the three objects (subchannels 5, 6, 7, method 0x0000).
2. Methods 0x0200-0x0204 on each subchannel: codec, then timeout 0. BSP and VP codec: 1 MPEG-1/2, 2 VC-1, 3 H.264. PPP codec: 3 for
   MPEG-1/2 and H.264, 2 for VC-1.
3. Optional fence check (Mesa's debug build): on each subchannel, methods 0x0240-0x0248 = fence address high, low, sequence
   number (BSP at fence buffer + 0, VP at + 0x10, PPP at + 0x20), then method 0x0304 = 0 (release only).

## 4. Buffers and per-frame protocol

Identical to [NVE0Kepler.Video.md](NVE0Kepler.Video.md):

- Buffers (bitstream, intermediate, reference, bit-plane), their sizes and the reference-picture layout: section 4. All are VRAM,
  kind 0xfe, tile mode 0x10.
- Bitstream buffer layout: BSP picture parameters at 0x000, stream parameters at 0x100, VP picture parameters at 0x200, status area
  at 0x500, raw bitstream from 0x700; end sequence markers 0xb7010000 (MPEG), 0x0a010000 (VC-1), 0x0b010000 (H.264).
- MSVLD stream and picture parameters, command word (method 0x0700: bits 3:0 stream type, 15:4 slice count, 17 watchdog, 20 bit
  12 of the slice count for H.264) and submission: section 5.
- MSPDEC command words (MPEG-1 0x1010, MPEG-2 0x1011, VC-1 0x12, H.264 0x1113), picture parameters and submission: section 6. On
  VP4 the two microcode words of section 2 above go in methods 0x070c and 0x0728; on VP5 they are 0.
- Status area: section 7.
- MSPPP: section 8 (mode 0x1410 MPEG-1, 0x1411 MPEG-2, 0x1412 VC-1, 0x1413 H.264; VC-1 method 0x0400 = PQUANT << 11; 0x0734 =
  sequence number, 0x0738 = 0x10).
- Execute: method 0x0300 on each subchannel (bit 0 = also release the 0x0240 semaphore).

## 5. Limits Mesa reports

| Codec | VP4 max width x height | VP4 max macroblocks | VP5 max width x height | VP5 max macroblocks |
|---|---|---|---|---|
| MPEG-1, MPEG-2 | 2048 x 2048 | 8192 | 4032 x 4048 | 65536 |
| VC-1 (main and advanced) | 2048 x 2048 | 8190 | 2048 x 2048 | 8190 |
| H.264 | 2048 x 2048 | 8192 | 4032 x 4080 | 65536 |

Only interlaced (field-split) NV12 output is offered (Mesa reports no progressive support); see section 8 of the Kepler
companion. MPEG-4 part 2, HEVC, 4:2:2, 4:4:4 and high bit depths are not handled by this protocol in Mesa.

## 6. What only hardware can confirm

- The meaning of the vµc split offsets (0x2e0, 0x3ac, 0x370) and of the two halves: Mesa takes them as fixed per codec and
  checks only the low byte of the length. Whether other `vuc-*` builds would need other values is not known; a test with the
  files Mesa expects, decoding a short clip of each codec on a VP4 board (GF106 or GF108) and comparing the output with a
  software decoder, would confirm the documented behaviour.
- Mesa's VP5 limits for GF117/GF119 equal the Kepler ones; no source states them for these two chips separately.
- Ordering across the three engines of one channel (section 3): documented by envytools' puller description (wait for the
  previous engine on an engine change), with its own note that it is unverified on all families. Test: submit BSP, VP and PPP for one frame without semaphores, with a BSP job made long (a large
  H.264 frame), and check whether VP ever starts before BSP's status area (bitstream buffer + 0x500) reports the frame
  finished.
