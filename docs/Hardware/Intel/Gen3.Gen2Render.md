# Intel Gen2 (i830 class) 3D pipeline

Companion to [Gen3.md](Gen3.md), which covers the kernel side of these chips (GTT, ring, interrupts, reset, quirks). This document
describes the fixed-function 3D engine of the i830M, 845G, 852GM/855GM, 854 and 865G: its state packets, texture and blend
programming, vertex format, the order of emission and a minimal working sequence. Every constant used below, with its value, is
listed in [Gen3.Gen2Commands.md](Gen3.Gen2Commands.md).

## 1. Sources

- mesa-amber 21.3.9 (commit 027ccc8), `src/mesa/drivers/dri/i915/`: `i830_reg.h`, `i830_context.{c,h}`, `i830_state.c`,
  `i830_vtbl.c` (emission order, invariant state, vertex format), `i830_texstate.c` (texture words, LOD rules), `i830_texblend.c`
  (blend stages), `intel_context.h` (comparison, stencil, logic op and blend factor encodings shared with Gen3), `i915_tex_layout.c`
  (mip layout used for Gen2). This is the OpenGL driver for Gen2.
- xf86-video-intel (commit 4a64400): `src/uxa/i830_reg.h` (the most complete constant header), `src/uxa/i830_render.c`,
  `src/uxa/i830_3d.c`, `src/sna/gen2_render.{c,h}` (the accelerated 2D driver, including the i830 buffer-info workaround and the
  830/845 format limits), `src/sna/kgem_debug_gen2.c`.
- igt-gpu-tools 2.7: `lib/rendercopy_i830.c` (a minimal textured copy).
- libdrm: `intel/intel_decode.c` (`decode_3d_i830`: packet lengths of the Gen2-only packets).

Mesa (the reference of [Gen3.md](Gen3.md)) has no Gen2 driver, so all facts here come from the trees above.

## 2. Pipeline overview

- **Input.** Vertices arrive already transformed, lit and clipped, in window coordinates, inline in the command stream or from a
  vertex buffer. A vertex transform stage (viewport transform and perspective divide) exists but every driver disables it
  (section 4.9).
- **Texture coordinates.** Up to four sets per vertex. A binding packet routes vertex sets to the four texture map units; each
  unit has its own coordinate type (cartesian, homogeneous, cube vector), addressing modes and an optional bump-map stream.
- **Texture maps.** Four units. 2D and cube maps up to 2048 x 2048; no volume textures; at most 2x anisotropic filtering.
- **Blend stages.** Up to four texture blend stages, each with a colour pipe and an alpha pipe. Each pipe combines up to three
  arguments (diffuse, specular, texels of maps 0 to 3, the current result, an accumulator, a constant factor) with one of 14
  operations and writes the current result or the accumulator.
- **Per-fragment.** Specular add, fog, alpha test, stencil (one-sided), depth, colour blend or logic op, dither and the colour
  write mask, then one colour buffer and one depth/stencil buffer.
- **No programmability.** There are no fragment programs; the 3D state is the blend stage configuration.

## 3. Packet summary

The command format is that of Gen3 ([Gen3.md](Gen3.md) section 10.1): client 3 in bits 31:29; single-dword packets carry their
opcode in bits 28:24; packets of opcode 0x1c have a sub-opcode in bits 23:19 and are single dwords; packets of opcode 0x1d have a
sub-opcode in bits 23:16 and a length field (total dwords minus 2) in the low bits.

Single-dword packets:

| Opcode | Header base | Packet |
|---|---|---|
| 0x02 | 0x62000000 | Modes 3: depth function, shade modes, cull mode |
| 0x03 | 0x63000000 | Enables 1: logic op, stencil test, depth bias, specular add, fog, alpha test, colour blend, depth test |
| 0x04 | 0x64000000 | Enables 2: stencil write, texture cache, colour mask, dither, colour write, depth write |
| 0x05 | 0x65000000 | Vertex format 1 (VFT0) |
| 0x06 | 0x66000000 | Anti-aliasing line widths |
| 0x07 | 0x67000000 | Raster rules |
| 0x08 | 0x68000000 | Modes 1: colour blend function and factors |
| 0x09 | 0x69000000 | Stencil test |
| 0x0a | 0x6a000000 | Vertex format 2 (VFT1): texture coordinate formats |
| 0x0b | 0x6b000000 | Independent alpha blend |
| 0x0c | 0x6c000000 | Modes 5: cache flushes, fixed point and line widths, sprite points |
| 0x0d | 0x6d000000 + stage << 20 | Map blend operation |
| 0x0e | 0x6e000000 + stage << 20 | Map blend argument |
| 0x0f | 0x6f000000 | Modes 2: global depth bias, alpha test |
| 0x15 | 0x75000000 | Fog colour (R 23:16, G 15:8, B 7:0) |
| 0x16 | 0x76000000 | Modes 4: logic op function, stencil masks |
| 0x1c sub 0x01 | 0x7c080000 | Map coordinate set |
| 0x1c sub 0x02 | 0x7c100000 | Map filter (defined; no driver uses it) |
| 0x1c sub 0x05 | 0x7c280000 | Map texture stream |
| 0x1c sub 0x0a | 0x7c500000 | Map cube |
| 0x1c sub 0x10 | 0x7c800000 | Scissor enable |

Multi-dword packets (lengths from the emitting drivers and libdrm's decoder):

| Sub-opcode | Header base | Packet | Total dwords |
|---|---|---|---|
| 0x00 | 0x7d000003 | Map info (an older texture-map packet; no driver uses it) | 5 |
| 0x01 | 0x7d010000 | Colour factor (global blend constant) | 2 |
| 0x02 | 0x7d020000 | Map coordinate set bindings | 2 |
| 0x03 | 0x7d030000 | Load state immediate 2 (texture maps and blend stages) | 1 + words |
| 0x04 | 0x7d040000 | Load state immediate 1 (S2, S3, S7, S8) | 1 + words |
| 0x80 | 0x7d800003 | Drawing rectangle | 5 |
| 0x81 | 0x7d810001 | Scissor rectangle | 3 |
| 0x83 | 0x7d830000 | Stipple pattern | 2 |
| 0x85 | 0x7d850000 | Destination buffer variables | 2 |
| 0x88 | 0x7d880000 | Constant blend colour | 2 |
| 0x89 | 0x7d890002 | Fog mode | 4 |
| 0x8b | 0x7d8b0000 / 0x7d8b0006 | Vertex transform (without / with matrices) | 2 / 8 |
| 0x8c | 0x7d8c0000 | Map coordinate transform | 2 |
| 0x8d | 0x7d8d0001 | W state | 3 |
| 0x8e | 0x7d8e0001 | Buffer info | 3 |
| 0x90 + stage | 0x7d900000 + stage << 16 | Colour factor of one blend stage | 2 |
| 0x98 | 0x7d980000 | Default Z | 2 |
| 0x99 | 0x7d990000 | Default diffuse | 2 |
| 0x9a | 0x7d9a0000 | Default specular | 2 |

Primitives: `0x7f000000 | type | (vertex dwords - 1)` with the Gen3 primitive types ([Gen3.md](Gen3.md) section 11.11): 0 triangle
list, 1 strip, 2 reversed strip, 3 fan, 4 polygon, 5 line list, 6 line strip, 7 rectangle list, 8 point list, 9 DIB, 0xa clear
rectangle, 0xd zone init, in bits 22:18.

`MI_FLUSH` on Gen2 is the same as on Gen3; Mesa emits `MI_FLUSH` with the render-cache flush inhibited before changing the
drawing rectangle.

## 4. State words

Comparison functions (0 always, 1 never, 2 less, 3 equal, 4 less or equal, 5 greater, 6 not equal, 7 greater or equal), stencil
operations (0 keep, 1 zero, 2 replace, 3 increment with saturation, 4 decrement with saturation, 5 increment, 6 decrement,
7 invert), logic operations (16 codes, 0 clear to 0xf set) and blend factors (1 zero, 2 one, 3 source colour, 4 inverse source
colour, 5 source alpha, 6 inverse source alpha, 7 destination alpha, 8 inverse destination alpha, 9 destination colour,
0xa inverse destination colour, 0xb source alpha saturate, 0xc constant colour, 0xd inverse constant colour, 0xe constant alpha,
0xf inverse constant alpha) use the Gen3 encodings; mesa-amber translates them with the same functions for both generations.

Many single-dword packets use "modify enable" bits: a field is changed only when its enable bit is set, so one packet can change
one field and leave the others. In the "enable/disable" pairs below the higher bit is the modify enable and the lower bit the
value (for example Enables 1 bits 1:0: 3 = depth test on, 2 = depth test off, 0 = leave unchanged).

### 4.1 Modes and enables

| Packet | Bits | Field |
|---|---|---|
| Modes 1 (0x08) | 21, 18:16 | Colour blend function modify enable; function: 0 add, 1 subtract, 2 reverse subtract, 3 min, 4 max |
| Modes 1 | 11, 9:6 | Source blend factor modify enable; factor |
| Modes 1 | 5, 3:0 | Destination blend factor modify enable; factor |
| Modes 2 (0x0f) | 22, 21:14 | Global depth bias modify enable; bias |
| Modes 2 | 13, 11:9 | Alpha test function modify enable; function |
| Modes 2 | 8, 7:0 | Alpha reference modify enable; reference value (8 bits) |
| Modes 3 (0x02) | 20, 19:16 | Depth test function modify enable; function |
| Modes 3 | 11/10, 9/8, 7/6, 5/4 | Shade mode modify enable and value (0 linear, 1 flat) for alpha, fog, specular and colour |
| Modes 3 | 3, 2:0 | Cull mode modify enable; mode: 0 both, 1 none, 2 clockwise, 3 counter-clockwise |
| Modes 4 (0x16) | 23, 21:18 | Logic op modify enable; function |
| Modes 4 | 17, 15:8 | Stencil test mask modify enable; mask |
| Modes 4 | 16, 7:0 | Stencil write mask modify enable; mask |
| Modes 5 (0x0c) | 23/22 | Sprite point texture coordinates: modify enable / value |
| Modes 5 | 18 | Flush the render cache (pipelined) |
| Modes 5 | 16 | Flush the texture cache |
| Modes 5 | 15, 15:10 | Fixed line width enable (bit 15, shared with the top of the field as the header defines it); width |
| Modes 5 | 9, 9:0 | Fixed point width enable (bit 9, likewise overlapping); width |
| Enables 1 (0x03) | 23/22 | Logic op |
| Enables 1 | 21/20 | Stencil test |
| Enables 1 | 11/10 | Depth bias |
| Enables 1 | 9/8 | Specular add |
| Enables 1 | 7/6 | Fog |
| Enables 1 | 5/4 | Alpha test |
| Enables 1 | 3/2 | Colour blend |
| Enables 1 | 1/0 | Depth test |
| Enables 2 (0x04) | 21/20 | Stencil write |
| Enables 2 | 17/16 | Texture cache |
| Enables 2 | 10 | Colour write mask modify enable, with the channel write-disable bits: 7 alpha, 6 red, 5 green, 4 blue (1 = do not write) |
| Enables 2 | 9/8 | Dither |
| Enables 2 | 3/2 | Colour write |
| Enables 2 | 1/0 | Depth write |
| Stencil test (0x09) | 23 | Stencil operations modify enable |
| Stencil test | 22:20, 19:17, 16:14 | Operation on stencil fail, on depth fail, on depth pass |
| Stencil test | 13, 11:9 | Stencil function modify enable; function |
| Stencil test | 8, 7:0 | Reference modify enable; reference |
| Independent alpha (0x0b) | 23/22 | Separate alpha blend: modify enable / enable |
| Independent alpha | 21, 18:16 | Alpha blend function modify enable; function (as Modes 1) |
| Independent alpha | 11, 9:6 / 5, 3:0 | Alpha source and destination factor modify enables and factors |
| Raster rules (0x07) | 15 | Point rasterisation rule modify enable (value as on Gen3) |
| Raster rules | 8, 7:6 | Line strip provoking vertex modify enable; vertex |
| Raster rules | 5, 4:3 | Triangle fan provoking vertex modify enable; vertex |
| Raster rules | 2, 1:0 | Triangle strip provoking vertex modify enable; vertex (Gen2 only) |
| Anti-aliasing (0x06) | 16, 15:14 / 8, 7:6 / 1/0 | End-cap region width, region width (0 = 0.5, 1 = 1.0, 2 = 2.0, 3 = 4.0 pixels) and AA line enable |

Mesa sends the raster rules with the OpenGL point rule, line strip provoking vertex 1, triangle fan provoking vertex 2 and
triangle strip provoking vertex 2.

### 4.2 Load state immediate 1 (0x1d, 0x04)

Header `0x7d040000 | mask | (words - 1)`; mask bit (4 + n) says word Sn follows, in ascending n. Gen2 uses S2, S3, S7 and S8:

| Word | Bits | Field |
|---|---|---|
| S2 | 12 and up | Number of texture coordinate sets in the vertex (drivers write 0 to 2 at bit 12; the field width, 14:12 if it matches VFT0, is (unverified)) |
| S3 | 31:23 | Point width |
| S3 | 22:19 | Line width |
| S3 | 18, 17, 16, 15 | Flat shading for alpha, fog, specular, colour (1 = flat) |
| S3 | 14:13 | Cull mode: 0 both, 1 none, 2 clockwise, 3 counter-clockwise |
| S3 | 12, 11, 10, 9 | Vertex has point width, specular/fog, diffuse, depth offset |
| S3 | 8:6 | Position: 1 XYZ, 2 XYZW, 3 XY, 4 XYW |
| S3 | 5, 4, 3, 1, 0 | Specular add, fog, local depth bias, sprite points, anti-aliasing enables |
| S7 | 0 | Logic op enable (xf86-video-intel `sna/gen2_render.h`) |
| S8 | 31, 30:28, 27:20 | Alpha test enable, function, reference |
| S8 | 19, 18:16 | Depth test enable, function |
| S8 | 15, 14:12 | Colour blend enable, function (0 add, 1 subtract, 2 reverse subtract, 3 min, 4 max) |
| S8 | 11:8, 7:4 | Source and destination blend factors |
| S8 | 3, 2 | Depth write enable, colour write enable |

S3 and the VFT0 packet both describe the vertex; drivers keep them consistent. Mesa drives the vertex description through VFT0/VFT1
and the per-fragment state through the single-dword packets; the X driver and igt use S2, S3 and S8.

### 4.3 Load state immediate 2 (0x1d, 0x03)

Header `0x7d030000 | mask | (words - 1)`. The words follow in this order:

| Mask bit | Words |
|---|---|
| 6 | Global colour factor (one ARGB word) |
| 7 + n, n = 0..3 | Blend stage n: TBnC (colour) then TBnA (alpha) |
| 11 + n, n = 0..3 | Texture map n: TMnS0 to TMnS4 (five words) |

Blend stage words (a compact form of the map blend packets of section 4.4; positions from xf86-video-intel `sna/gen2_render.h`,
identical in igt `lib/rendercopy_i830.c`):

| Word | Bits | Field |
|---|---|---|
| TBnC | 31 | Last stage |
| TBnC | 30:29 | Result scale: 0 = 1x, 1 = 2x, 2 = 4x |
| TBnC | 28:25 | Operation (the codes of section 4.4; 1 = ARG1, 3 = MODULATE) |
| TBnC | 24 | Write the accumulator (1) or the current result (0) |
| TBnC | 23, 22 | Argument 3 (ARG0 of the operation): replicate alpha, invert |
| TBnC | 17, 16, 15:12 | Argument 2: replicate alpha, invert, select |
| TBnC | 11, 10, 9:6 | Argument 1: replicate alpha, invert, select |
| TBnC | 5 | Argument 0 replicate alpha |
| TBnA | 31 | Counter stage enable |
| TBnA | 30:29, 28:25, 24 | Scale, operation, output as in TBnC |
| TBnA | 17, 16, 15:12 | Argument 3 invert, argument 2 invert, argument 2 select (bit 17 is argument 3 invert in TBnA but argument 2 replicate alpha in TBnC, as both headers give it; no driver sets it) |
| TBnA | 10, 9:6 | Argument 1 invert, select |

Argument selects: 0 one, 1 factor, 3 diffuse, 4 specular, 6 to 9 texel of map 0 to 3. The select field of argument 3/0 and the
counter-stage select bits are named in the headers without a position (section 10).

Texture map words:

| Word | Bits | Field |
|---|---|---|
| TMnS0 | 31:2 | GGTT address of the image (of the base level used) |
| TMnS0 | 1 | Use fence register for tiling |
| TMnS1 | 31:21 | Height - 1 |
| TMnS1 | 20:10 | Width - 1 |
| TMnS1 | 9 | Palette select |
| TMnS1 | 8:6 | Surface format (section 5) |
| TMnS1 | 5:3 | Texel format inside the surface format |
| TMnS1 | 2 | YUV to RGB colour space conversion |
| TMnS1 | 1 | Tiled surface |
| TMnS1 | 0 | Tile walk: 0 = X, 1 = Y |
| TMnS2 | 31:21 | Pitch in dwords - 1 |
| TMnS2 | 15 | Cube face enable |
| TMnS2 | 14 | Map format: 0 = 2D, 1 = 3D or cube |
| TMnS2 | 13, 12 | Vertical line stride, vertical line stride offset |
| TMnS2 | 11:10 | Output channel select |
| TMnS2 | from bit 1 | Base mip level (mesa-amber header gives the shift only; the width, at most bits 9:1, is (unverified); Mesa writes 0) |
| TMnS2 | 0 | LOD pre-clamp (855GM and 865G) |
| TMnS3 | 31:30 | Mip filter: 0 none, 1 nearest, 3 linear |
| TMnS3 | 29:28 | Magnification filter: 0 nearest, 1 linear, 2 anisotropic |
| TMnS3 | 27:26 | Minification filter, same codes |
| TMnS3 | 25:17 | LOD bias, signed, in 1/16 (Mesa clamps to -64..63, that is -4.0 to +3.94) |
| TMnS3 | 16:9 | Minimum LOD, unsigned 4.4 (the headers name this field "max mip") |
| TMnS3 | 8:3 | Maximum LOD on 855GM and 865G, unsigned 4.2 (header name "min mip") |
| TMnS3 | 10:5 | Maximum LOD on i830 and 845G, an integer level (mesa-amber `MIN_MIP_SHIFT_830`) |
| TMnS3 | 2, 1, 0 | Kill pixel on chroma key, keyed filter, chroma key enable |
| TMnS4 | 31:0 | Border (default) colour, ARGB8888 |

LOD rules (mesa-amber `i830_texstate.c`): minimum LOD = API minimum clamped to 0..11 in 4.4. On 855GM/865G the maximum LOD is
clamped to 0..11.75 in 4.2, raised to at least the minimum LOD rounded up, and the LOD pre-clamp bit is set; on i830/845G it is
clamped to 0..11, rounded to a whole level, and raised to at least the minimum rounded up. When anisotropic filtering is on, both
filters are set to anisotropic and the mip filter to nearest. The i830/845G maximum-LOD field overlaps bits 10:9 of the minimum-LOD
field; Mesa writes both, so a non-zero minimum LOD with a large maximum LOD sets overlapping bits (section 10).

Base level: Mesa points TMnS0 at the base level image (the address plus the level's offset in the mip tree) instead of using a
base-level field, and takes width and height from that level.

### 4.4 Map blend packets (single dword)

Map blend operation, `0x6d000000 | stage << 20`:

| Bits | Field |
|---|---|
| 21:20 | Stage 0 to 3 |
| 19:18 | Pipe: 0 colour, 1 alpha, 2 kill (alpha-based pixel kill) |
| 17 | Output write select modify enable |
| 15 | Output: 0 current result, 1 accumulator |
| 12/11 | Texture control stage: modify enable / value |
| 10:9 | Result scale: 0 = 1x, 1 = 2x, 2 = 4x |
| 8 | Modify enable for scale, last stage and operation |
| 7 | Last stage |
| low bits | Operation |

Operations (result for arguments a1, a2 and a0 = argument 3/0):

| Code | Operation | Result |
|---|---|---|
| 1 | ARG1 | a1 |
| 2 | ARG2 (on the kill pipe: kill pixel) | a2 |
| 3 | MODULATE | a1 x a2 |
| 6 | ADD | a1 + a2 |
| 7 | ADDSIGNED | a1 + a2 - 0.5 (the OpenGL ADD_SIGNED rule, which mesa-amber maps to it) |
| 8 | BLEND | a1 x a0 + a2 x (1 - a0) (mesa-amber maps the OpenGL interpolate operation to it with a0 as the interpolant) |
| 9 | BLEND_AND_ADD | blend variant (named only) |
| 0xa | SUBTRACT | a1 - a2 |
| 0xb | DOT3 | 4 x ((a1 - 0.5) . (a2 - 0.5)) over RGB, replicated to RGB: the OpenGL DOT3_RGB rule, which mesa-amber maps to it |
| 0xc | DOT4 | the same sum taken over R, G, B and A (mesa-amber uses it for DOT3_RGBA, see below) |
| 0xd | MODULATE_AND_ADD | named only |
| 0xe | MODULATE_2X_AND_ADD | named only |
| 0xf | MODULATE_4X_AND_ADD | named only |

Map blend argument, `0x6e000000 | stage << 20`:

| Bits | Field |
|---|---|
| 21:20 | Stage |
| 19:18 | Pipe (as above) |
| 16:15 | Argument slot: 0 = ARG0, 1 = ARG1, 2 = ARG2, 3 = ARG3 |
| 6 | Modify enable |
| 5 | Replicate alpha into the colour channels |
| 4 | Invert (1 - x) |
| 3:0 | Source: 0 one, 1 factor, 2 accumulator, 3 diffuse, 4 specular, 5 current, 6 to 9 texel of map 0 to 3, 0xe stage factor |

The factor is the global colour factor (packet 0x1d/0x01 or immediate-2 mask bit 6); the stage factor is the per-stage colour
factor (packet 0x1d/0x90 + stage).

Mesa's stage programming (`i830_texblend.c`), which fixes how the hardware arguments relate to the OpenGL combiner: OpenGL source 0
goes to hardware ARG1, source 1 to ARG2 and source 2 to ARG0. With that mapping REPLACE = ARG1, MODULATE = MODULATE, ADD = ADD,
ADD_SIGNED = ADDSIGNED, INTERPOLATE = BLEND (so BLEND is ARG1 x ARG0 + ARG2 x (1 - ARG0)), SUBTRACT = SUBTRACT, DOT3_RGB = DOT3,
and DOT3_RGBA = DOT4 on the colour pipe with DOT4 of three "factor" arguments on the alpha pipe: the global factor is 0x80808080
(0.5 in every channel), so the alpha dot product of (0.5 - 0.5) terms is 0, which the OpenGL rule needs. The OpenGL constant colour
becomes the stage factor argument (0xe) with a per-stage colour factor packet. Scale 2 and 4 go to the scale field (not for the EXT
form of DOT3). Each enabled texture unit gets one stage, emitted as map blend operation and argument packets; the last enabled
stage has the last-stage bit; with no texture a single stage passes the diffuse colour.

### 4.5 Texture coordinate routing

| Packet | Bits | Field |
|---|---|---|
| Coordinate set bindings (0x1d/0x02, 2 dwords) | dword 1, 4 bits per map unit n at 4n | Source of the unit's coordinates: 0 keep, 1 default, 8 + k = vertex coordinate set k |
| Map coordinate set (0x1c/0x01) | 18:16 | Map unit |
| | 15 | Parameters modify enable |
| | 14 | Normalised coordinates (1) or texel units (0) |
| | 13:11 | Type: 0 cartesian (2 floats), 1 homogeneous (3 floats u, v, w with divide), 2 vector (cube map direction) |
| | 7, 6:4 | V addressing modify enable; mode |
| | 3, 2:0 | U addressing modify enable; mode. Modes: 0 wrap, 1 mirror, 2 clamp to edge, 3 wrap shortest, 4 clamp to border |
| Map texture stream (0x1c/0x05) | 18:16 | Map unit |
| | 12/11 | Bump mapping modify enable / enable |
| | 8 | Modify the unit |
| | 7, 6:4 | Coordinate set modify enable; set |
| | 3, 2:0 | Map index modify enable; index |
| Map cube (0x1c/0x0a) | 18:16 | Map unit |
| | 5, 4, 3, 2, 1, 0 | Face enables -X, +X, -Y, +Y, -Z, +Z (set all six for a cube map, none otherwise) |
| Map coordinate transform (0x1d/0x8c, 2 dwords) | dword 1 bit 28 | Disable the coordinate transform; bits 31:29 select the set |

Mesa's OpenGL clamp mode GL_CLAMP becomes clamp to edge (mode 2); cube maps use vector coordinates and set the cube face enable in
TMnS2 for every texture.

### 4.6 Vertex format

VFT0 (0x05): bit 12 point width present, bits 10:8 number of texture coordinate sets, bit 7 specular/fog present, bit 6 diffuse
present, bit 5 depth offset present, bits 3:1 position (1 XYZ, 2 XYZW, 3 XY, 4 XYW).

VFT1 (0x0a): two bits per coordinate set k at bit 2k: 0 = 2 floats, 1 = 3 floats, 2 = 4 floats, 3 = 1 float.

Vertex layout, in dwords, in this order (mesa-amber `i830_vtbl.c`):

1. Position: X, Y, then Z and/or W as VFT0 says (floats, window coordinates; W = 1/w for perspective-correct texturing).
2. Point width (float), if present.
3. Diffuse colour, one dword, B G R A bytes from low to high (ARGB8888).
4. Specular and fog, one dword: specular B, G, R in the low three bytes and the fog factor in the high byte.
5. Texture coordinate sets in set order, with the sizes of VFT1. Mesa sends 2D coordinates as 2 floats, projective coordinates as
   3 floats (u, v, q) with the homogeneous type, and cube coordinates as 3 floats with the vector type.

The position of the depth-offset dword is not given by any source; no driver sets that bit.

### 4.7 Buffers and drawing rectangle

The buffer info, destination buffer variables, drawing rectangle, scissor and stipple packets have the Gen3 layouts
([Gen3.md](Gen3.md) section 11.4) with these Gen2 values:

- Buffer info: buffer id 3 colour, 7 depth; tiling bits 22 (tiled) and 21 (Y walk); bit 23 use fence; pitch in bytes (multiple
  of 4) in bits 13:2. Maximum pitch 8192 bytes, maximum surface 2048 x 2048.
- Destination variables: horizontal and vertical bias in bits 23:20 and 19:16 (drivers use 8 = 0.5); colour formats in bits 11:8:
  0 8-bit, 1 RGB555, 2 RGB565, 3 ARGB8888, 8 ARGB4444, 9 ARGB1555; depth formats in bits 3:2: 0 16-bit fixed, 2 24-bit fixed with
  8 bits of stencil; bit 6 depth holds W.
- Drawing rectangle: 5 dwords, as on Gen3 (mesa-amber sends it as part of a 5-dword group whose last dword is an `MI_NOOP`).

### 4.8 Fog

Fog colour: packet 0x15 with R, G, B in bits 23:0. Fog mode (4 dwords): dword 1 bit 31 enable fog function, bits 30:28 function
(0 per-vertex, 1 per-pixel exponential, 2 exponential squared, 3 linear), bit 27 (with bit 25) source Z (bit 27) or W (bits 27 and
25), bit 24 linear constants modify enable, bit 23 density modify enable; the first linear constant C1 sits in dword 1 from bit 4
up, dword 2 holds C2 and dword 3 the density (mesa-amber and xf86-video-intel `i830_reg.h`: `FOG_CONST_1` shifts by 4,
`FOG_CONST_2` and `FOG_DENSITY` by 0). The Gen2 headers give no scale; the Gen3 headers, which describe the same packet with
the same bit positions, give C1 as a 16-bit field in bits 19:4 with 1.0 = 1 << 13, and C2 and the density with 1.0 = 1 << 16
([Gen3.md](Gen3.md) section 11.6). That the Gen2 scale is the same is (unverified). Mesa uses only per-vertex fog (the fog factor
in the high byte of the specular dword) and sends the fog mode packet with zero constants; the signedness of the constants is not
given by any source (section 10).

### 4.9 Transform and W state

Vertex transform (0x1d/0x8b): dword 1 bits 31/30 viewport transform modify enable / enable, bits 29/28 perspective divide modify
enable / enable; with matrices the packet is 8 dwords and dword 1 holds the load code 0x7421. Every driver disables both (the
vertices are already in window coordinates). W state (0x1d/0x8d, 3 dwords): dword 1 = 8, dword 2 = the far W value as a float,
1.0 in every driver.

## 5. Texture formats

| Surface format (TMnS1 8:6) | Texel formats (TMnS1 5:3) |
|---|---|
| 0: 8-bit indexed | Palette entry format: 0 RGB565, 1 ARGB1555, 2 ARGB4444, 3 AY88, 4 ABGR8888, 5 bump 88 DVDU, 6 bump 655 LDVDU, 7 ARGB8888 |
| 1: 8-bit | 0 I8, 1 L8, 4 A8 |
| 2: 16-bit | 0 RGB565, 1 ARGB1555, 2 ARGB4444, 3 AY88, 4 DIB ARGB1555 to 8888, 5 bump 88 DVDU, 6 bump 655 LDVDU, 7 DIB RGB565 to 8888 |
| 3: 32-bit | 0 ARGB8888, 1 ABGR8888, 2 XRGB8888, 3 XBGR8888, 6 bump XLDVDU 8888, 7 DIB 8888 |
| 4: 4:1:1 | 0 YUV 4:1:1 |
| 5: 4:2:2 | 0 swap Y (UYVY), 1 normal (YUYV), 2 swap UV, 3 swap UV and Y |
| 6: compressed | 0 DXT1, 1 DXT2/3, 2 DXT4/5, 3 FXT1 |
| 7: 4-bit indexed | Palette entry format 7 ARGB8888 |

Limits and chip differences:

- 830 and 845G cannot sample XRGB8888 and XBGR8888. The X driver samples such surfaces as ARGB8888/ABGR8888 and forces alpha to
  one in the blend stage (alpha argument select "one" instead of the texel); its format check also leaves these formats out on
  855GM and accepts them only on 865G (`sna/gen2_render.c`).
- No volume textures; 2D and cube maps only. Maximum size 2048 x 2048, 12 levels; cube maps 11 levels (mesa-amber limits).
- Mip-map layout: the 915 ("legacy") layout of [Gen3.md](Gen3.md) section 11.13; mesa-amber uses the same layout code for Gen2 and
  the 915.
- Four texture units, four coordinate sets, four blend stages.
- How a palette is loaded on Gen2 and what the palette select bit chooses is not described by any source; no driver uses indexed
  formats (section 10).

## 6. Emission order and invariant state

Invariant state (mesa-amber `i830_emit_invarient_state`, xf86-video-intel `gen2_emit_invariant`, igt `rendercopy_i830.c`), sent
once per batch by a client that cannot prove it was the last user:

1. Default diffuse 0, default specular 0, default Z 0.
2. Fog mode packet: function enable, linear constants and density flags, constants 0 (mesa-amber).
3. For each map unit 0 to 3: map texture stream with bump mapping off, coordinate set = unit, map index = unit; map coordinate
   transform disabled for set = unit; map cube with no faces.
4. Coordinate set bindings: unit n from vertex set n.
5. Raster rules (section 4.1), scissor disabled, vertex transform with viewport transform and perspective divide disabled, W state
   (8, 1.0).
6. Independent alpha blend disabled (with function add), constant blend colour 0, Modes 1 (add, one, zero).
7. Enables 1: logic op, stencil test, depth bias, specular add, fog, alpha test and depth test off, colour blend on (X driver) or
   off; Enables 2: stencil write, dither and depth write off, colour mask enable with no channels masked, colour write on, texture
   cache on.
8. Stipple 0. Colour factor 0x80808080 (mesa-amber).
9. Blend stage 0: colour and alpha pipes pass the diffuse colour (operation ARG1, argument 1 = diffuse, last stage).

Per draw (mesa-amber order): raster rules; context state (Modes 1 to 5, independent alpha, stencil test, Enables 1 and 2,
anti-aliasing, fog colour, constant blend colour, VFT0, VFT1, coordinate set bindings); buffers (colour buffer info, depth buffer
info, destination variables, scissor rectangle and enable, drawing rectangle); stipple; for each enabled unit the immediate-2
texture map words, the map coordinate set and the map cube packet; then the blend stage words; then the primitives.

## 7. Minimal textured copy (igt `rendercopy_i830.c`)

1. Invariant state (section 6).
2. Independent alpha blend off; Enables 1 with every test and blend off.
3. Load state immediate 2 with blend stage 0: TB0C = last stage | operation ARG1 | argument 1 = texel 0; TB0A = operation ARG1 |
   argument 1 = texel 0.
4. Colour buffer info, destination variables (format of the destination, biases 8), drawing rectangle covering the destination.
5. Load state immediate 2 with texture map 0: address, size and format, pitch, nearest filters, border 0; then map coordinate set
   for unit 0 with normalised cartesian coordinates and clamp-to-border addressing.
6. Load state immediate 1 with S2 = 1 << 12 (one coordinate set), S3 = cull none | position XY, S8 = colour write enable.
7. VFT1 with set 0 = 2 floats.
8. `PRIM3D_INLINE | PRIM3D_RECTLIST | (3 * 4 - 1)`, then three vertices (bottom-right, bottom-left, top-left), each X, Y, U, V as
   floats.

## 8. Quirks

| Chips | Problem | Remedy |
|---|---|---|
| i830 (0x3577) | The buffer info packet must not straddle a 32-byte line of the batch | Pad with `MI_NOOP` so that it starts at an 8-dword aligned batch offset; the X driver reserves 7 extra dwords for it |
| 830, 845G | No XRGB8888/XBGR8888 sampling | Section 5 |
| 830, 845G | Different maximum-LOD field | Section 4.3 |
| 85x class (852GM, 855GM, 854) | Cannot render to Y-tiled surfaces | Use X tiling or linear for render targets ([Gen3.md](Gen3.md) section 16) |
| 865G | A batch must not cross a page | Keep batches within one 4 KiB page ([Gen3.md](Gen3.md) section 16) |
| 830, 845G | Command-streamer TLB | [Gen3.md](Gen3.md) section 16 |
| all Gen2 | Changing the drawing rectangle origin needs a pipeline flush | Mesa emits `MI_FLUSH` with the render-cache flush inhibited first |

## 9. Implementation order

1. Buffer info, destination variables and drawing rectangle with the i830 alignment; test with a clear rectangle primitive.
2. Invariant state and blend stage 0 passing diffuse; inline rectangle list with diffuse colour.
3. Texture map 0 through load state immediate 2, coordinate set, cube and stream packets; textured rectangle copy compared with a
   blitter copy (section 7).
4. All texture formats of section 5 and the LOD fields per chip; cube maps; mip maps in the 915 layout.
5. The four blend stages with all operations and argument modifiers (the OpenGL texture environment).
6. Depth, stencil, alpha test, blend, logic op, fog, specular, dither, scissor, stipple, points and lines.

## 10. Open gaps

No public source answers any of these; a driver that uses only the documented fields (as mesa-amber, the X driver and igt do) does
not need them. Behaviour the sources document but that has not been observed on hardware is listed in [Gen3.md](Gen3.md)
section 19.

- The width of the S2 texture coordinate count (drivers write 0 to 2 at bit 12) and of the TMnS2 base mip level field (shift 1,
  Mesa writes 0).
- The select field of argument 3/0 in the immediate-2 blend words, the counter-stage select bits of TBnA and the exact meaning of
  BLEND_AND_ADD and the three MODULATE_AND_ADD operations: the headers name them without positions or formulas, and no driver
  uses them.
- The overlap of the i830/845G maximum-LOD field (bits 10:5) with the minimum-LOD field (bits 16:9): whether the minimum-LOD field
  is narrower on those chips is not described.
- Palette loading for the indexed formats and the meaning of the palette select bit on Gen2; the map info (0x1d/0x00) and map
  filter (0x1c/0x02) packets; the bump-map stream; the DIB formats and primitive; the zone-init primitive.
- Fog mode constants: whether Gen2 uses the Gen3 scale for C1, C2 and the density, and whether they are signed.
- The position of the depth-offset dword in the vertex.
- The binner (zone renderer) of these chips: INSTDONE and PGTBL_ER have binner bits and Linux names `MI_FLUSH` bits for it, but no
  source programs it (no binner register or command is defined anywhere searched).
- Searched: mesa-amber, xf86-video-intel (uxa, sna, legacy i810), libdrm, igt-gpu-tools, Linux, Mesa, the public Intel PRM index on
  x.org (no Gen2 3D volume is published). Hardware experiments: for each named-only operation, render a two-stage blend of known
  constant colours on an 855GM and read back the result; for the LOD fields, draw a mip-mapped quad with distinct level colours
  and sweep the fields.
