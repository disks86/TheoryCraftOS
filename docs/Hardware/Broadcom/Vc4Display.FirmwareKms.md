# Broadcom VC4/VC5/VC6 display: firmware-driven mode ("firmware KMS")

Companion to [Vc4Display.md](Vc4Display.md). On every Raspberry Pi the VideoCore firmware can drive the display pipeline itself. An
operating system that does not want to program the HVS, pixel valves and encoders directly (for example on a board revision whose
display hardware it does not support yet) can instead hand each plane and mode to the firmware through mailbox property tags. This is
what the Raspberry Pi kernel calls "firmware KMS" (`vc4_firmware_kms.c`). Mainline Linux has no such driver.

Sources: raspberrypi-linux `drivers/gpu/drm/vc4/vc4_firmware_kms.c` (commit ca2c39bc, rpi-6.12.y line) for the structures, flags and
sequences; the tag numbers come from raspberrypi/linux rpi-6.12.y `include/soc/bcm2835/raspberrypi-firmware.h`, read through a web
fetch (the local sparse tree has no copy of that header). A second, independent fetch of the same file by the checker gave the same ten
values, and FRAMEBUFFER_BLANK (0x00040002) is also in mainline's copy of the header; the other nine are downstream-only.

The mailbox and the property-buffer format are in [VideoCoreIV.md](VideoCoreIV.md) and section 8 of [Vc4Display.md](Vc4Display.md).
In this mode the OS must not touch the HVS, PV, HDMI, DSI, DPI or VEC registers: the firmware owns them.

## 1. Identification

DT compatibles: `raspberrypi,rpi-firmware-kms` (BCM2835/6/7), `raspberrypi,rpi-firmware-kms-2711` (BCM2711),
`raspberrypi,rpi-firmware-kms-2712` (BCM2712). The node has one interrupt, and on BCM2835/6/7 and BCM2711 one register window (the SMI
block, used only as a doorbell, section 5).

## 2. Property tags

| Tag | Id | Request words | Response |
|---|---|---|---|
| FRAMEBUFFER_GET_NUM_DISPLAYS | 0x00040013 | none (1 word buffer) | number of displays; an error means old firmware with one display |
| FRAMEBUFFER_GET_DISPLAY_ID | 0x00040016 | display index | display id (table in section 3) |
| FRAMEBUFFER_SET_DISPLAY_NUM | 0x00048013 | display index | selects the display for the following FRAMEBUFFER_* tags in the same buffer |
| FRAMEBUFFER_BLANK | 0x00040002 | 1 = blank, 0 = unblank | |
| GET_DISPLAY_CFG | 0x00040018 | none (2 words) | maximum pixel clock in Hz of display 0 and display 1 |
| GET_DISPLAY_TIMING | 0x00040017 | `set_timings` with `display` filled in | the current timing in the same structure; clock 0 means no mode |
| SET_TIMING | 0x00048017 | `set_timings` | |
| SET_PLANE | 0x00048015 | `set_plane` | |
| SET_DISPLAY_POWER | 0x00048019 | display id, state (1 on, 0 off) | |
| GET_EDID_BLOCK_DISPLAY | 0x00030023 | block number, display id, then 128 bytes of space | the 128-byte EDID block |

## 3. Display ids

| Id | Display |
|---|---|
| 0 | main LCD (DSI or DPI panel) |
| 1 | auxiliary LCD |
| 2 | HDMI0 |
| 3 | composite (VEC) |
| 4, 5, 6 | forced LCD, forced TV, forced "other" |
| 7 | HDMI1 |
| 8 | forced TV2 |

## 4. Structures

All fields little-endian, packed in the order given (natural alignment, no holes).

`set_plane` (SET_PLANE value buffer):

| Field | Type | Meaning |
|---|---|---|
| display | u8 | display id |
| plane_id | u8 | plane index on that display (8 planes per display) |
| vc_image_type | u8 | pixel format code (table below) |
| layer | s8 | z order; -127 = the bottom (background) layer |
| width, height | u16 each | framebuffer size in pixels |
| pitch | u16 | bytes per line of plane 0; for SAND128 the column height in lines |
| vpitch | u16 | vertical pitch (0) |
| src_x, src_y, src_w, src_h | u32 each | source rectangle in 16.16 fixed point |
| dst_x, dst_y | s16 each | destination position |
| dst_w, dst_h | u16 each | destination size |
| alpha | u8 | plane alpha, 0..255 (DRM alpha >> 8) |
| num_planes | u8 | 1, 2 or 3 |
| is_vu | u8 | 1 when the chroma order is V then U (NV21, YVU420) |
| color_encoding | u8 | YUV matrix code (table below) |
| planes[4] | u32 each | bus address of each plane (base + offset); unused entries 0 |
| transform | u32 | bit 1 rotate 180, bit 16 flip horizontally, bit 17 flip vertically |

To disable a plane, send SET_PLANE with only `display` and `plane_id` set (every other field 0).

`set_timings` (SET_TIMING and GET_DISPLAY_TIMING value buffer):

| Field | Type |
|---|---|
| display | u8 |
| padding | u8 |
| video_id_code | u16 (CEA VIC, 0 if none) |
| clock | u32, pixel clock in kHz |
| hdisplay, hsync_start, hsync_end, htotal, hskew | u16 each |
| vdisplay, vsync_start, vsync_end, vtotal, vscan | u16 each |
| vrefresh | u16 |
| padding | u16 |
| flags | u32 |

Timing flags: bit 0 positive hsync, bit 1 positive vsync, bit 2 interlaced, bits [7:4] picture aspect (0 none, 1 4:3, 2 16:9,
3 64:27, 4 256:135), bit 8 limited-range RGB, bit 9 DVI (no HDMI infoframes or audio), bit 10 double clock (pixel repetition).

Pixel format codes (`vc_image_type`) and the DRM formats the Raspberry Pi kernel maps onto them:

| Code | Name | DRM format (modifier) |
|---|---|---|
| 1 | RGB565 | RGB565 (linear) |
| 3 | YUV420 | YUV420, YVU420 (three planes; is_vu set for YVU420) |
| 5 | RGB888 | BGR888 |
| 15 | RGBA32 | ABGR8888 |
| 19 | YUV_UV | NV12 with SAND128 |
| 20 | TF_RGBA32 | ARGB8888 with VC4 T-tiling |
| 21 | TF_RGBX32 | XRGB8888 with VC4 T-tiling |
| 25 | TF_RGB565 | RGB565 with VC4 T-tiling |
| 31 | BGR888 | RGB888 |
| 42 | YUV422PLANAR | YUV422 |
| 43 | ARGB8888 | ARGB8888 |
| 44 | XRGB8888 | XRGB8888 |
| 49 | RGBX32 | XBGR8888 |
| 50 | RGBX8888 | BGRX8888 |
| 51 | BGRX8888 | RGBX8888 |
| 52 | YUV420SP | NV12, NV21 (two planes) |
| 58 | YUV420_S | three-plane YUV420 whose V plane starts exactly one chroma pitch after the U plane (line-interleaved chroma) |
| 59 | YUV10COL | P030 with SAND128 |

Colour encoding codes: 1 BT.601 limited range, 2 BT.709 (limited), 3 JPEG/JFIF (BT.601 full range), 9 BT.2020 (limited). The firmware
interface offers no full-range BT.709 or BT.2020.

## 5. Vertical blanking interrupt

- **BCM2835/6/7 and BCM2711.** The firmware signals through the SMI block (its register window is the node's `reg`). Registers: SMICS at
  0x00 (interrupt bits 9, 10, 11), SMIDSW0 at 0x14, SMIDSW1 at 0x1c.
  1. At start-up write SMICS = 0, then request the interrupt.
  2. In the handler, if SMICS has any of bits 9..11 set, write SMICS = 0 to acknowledge.
  3. Read SMIDSW0. If its upper half is not 0xabcd, the firmware is old: treat the interrupt as a vblank (and flip completion) of every
     display.
  4. Otherwise, if SMIDSW0 bit 0 is set, display 0 had a vblank: write SMIDSW0 = 0xabcd0000 and handle it. Then, if a second display
     exists, read SMIDSW1 the same way for display 1.
- **BCM2712.** A plain interrupt line: every interrupt is a vblank and flip completion of every display. No register access.

## 6. Sequences

Start-up:

1. FRAMEBUFFER_GET_NUM_DISPLAYS (an error means one display). GET_DISPLAY_CFG (failure is fatal): entry 0 limits the pixel clock of
   display id 2 (HDMI0) and entry 1 that of display id 7 (HDMI1); 0 means no limit. The Raspberry Pi kernel also rejects modes above
   85 Hz (a module parameter).
2. For each display index, FRAMEBUFFER_GET_DISPLAY_ID, then create a CRTC with 8 planes.
3. Blank the firmware's console framebuffer on each display: one buffer with FRAMEBUFFER_SET_DISPLAY_NUM(display index) followed by
   FRAMEBUFFER_BLANK(1).
4. Install the vblank interrupt (section 5).

Mode setting:

1. Ask GET_DISPLAY_TIMING first: if it returns a non-zero clock, that is the display's only mode (fixed panels). Otherwise read the
   EDID with GET_EDID_BLOCK_DISPLAY (one 128-byte block per call) and take the modes from it.
2. SET_TIMING with the chosen mode and flags, then SET_DISPLAY_POWER(display id, 1). Disable sends SET_DISPLAY_POWER(display id, 0) and
   blanks every plane.

Plane update: one SET_PLANE per changed plane, sent from the atomic commit; completion is signalled by the next vblank interrupt.
Asynchronous (tearing) flips are refused. Colour matrices, gamma and output-mux programming are not available through this interface.
