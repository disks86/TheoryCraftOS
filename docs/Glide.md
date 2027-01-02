# Glide (glide2x.dll)

`glide2x.dll` (src/Windows/glide2x) is 3dfx's Glide 2.x API — the library of Voodoo Graphics and Voodoo2 games — as a user-mode library of this
system. It is built for 64-bit and for 32-bit programs ([Wow64.md](Wow64.md)); most Glide games are 32-bit and import the original's decorated
stdcall names (`_grGlideInit@0`, `_grSstWinOpen@28`, ...), which the 32-bit build exports.

It has no Voodoo hardware behind it: every draw is a Direct3D 9 draw on `d3d9.dll` ([Direct3D9.md](Direct3D9.md)), which in turn runs on the
system's `d3d12.dll` and the kernel's 3D device (`src/Kernel/Dxgkrnl`), so Glide's output is hardware accelerated on the same GPU as the other
Direct3D programs. `glide2x` loads `C:\Windows\System32\d3d9.dll` at run time by its full path, the way `ddraw.dll` does.

The exports are the full list of the real 2.43 `glide2x.dll` (155 names): the `gr*` API, `gu*` utility functions and extensions, the `pci*`
functions, the 3df texture loader (`gu3dfGetInfo`, `gu3dfLoad`), `guTex*` (the utility texture memory manager), the MultiTexture and movie
interfaces, and the Glide 2.1.1 calls (`grSstOpen`, `grSstPassthruMode`, `grLfbBegin`/`grLfbEnd`/..., `guFbReadRegion`/`guFbWriteRegion`). There are
no stub exports that report success: calls that name a capability this system does not have fail the way Glide does.

## How Glide maps onto Direct3D 9

A Glide vertex (`GrVertex`, 60 bytes, `GR_VERTEX_*` offsets) is already in screen pixels with `1/w` (`oow`), 0..255 floating-point colours,
`65535/z` (`ooz`) and per-TMU `s/w, t/w, 1/w` texture coordinates. `glide2x.c` turns it into an `XYZRHW` Direct3D 9 vertex with a diffuse colour,
a specular colour carrying the vertex fog factor in alpha, and three texture-coordinate sets: TMU0, TMU1 and the depth in `t2.x`. The origin
`GR_ORIGIN_LOWER_LEFT` flips y.

The Voodoo pipeline is programmable at the pixel level (each TMU's texture combiner and the FBI's colour and alpha combiners); Direct3D 9's
fixed function texture stages do not cover it, so `glide2x.dll` builds a `ps_2_0` pixel shader from the current combiner state and caches it by
that state (the tokens are written directly, like d3d9's own fixed-function shaders in `src/Windows/d3d9/ff_stages.h`):

- TMU1 samples its texture and combines the texel as *local* with the iterated colour as *other* (`sw_combine`); TMU0 then combines its texel
  with TMU1's result. `grTexCombine`, `grTexCombineFunction` (DECAL, MULTIPLY, ADD, SUBTRACT, DETAIL, ...), `grTexCombine`'s invert flag, the
  factor selects (local, local alpha, other alpha, texture alpha, ONE and their complements) and all the
  `GR_COMBINE_FUNCTION_SCALE_*`, `..._ADD_LOCAL`, `..._ADD_LOCAL_ALPHA` forms are emitted as shader instructions.
- The FBI's colour and alpha combiners then take the texture result (or the iterated colour) as their operand sources, with constants
  (`grConstantColorValue`/`grConstantColorValue4` in `c0`), depth (`GR_COMBINE_LOCAL_DEPTH`), inversion and clamping. Chroma key
  (`grChromakeyMode`/`grChromakeyValue`) is a `texkill` when RGB equals the key.
- Alpha test (`grAlphaTestFunction`, `grAlphaTestReferenceValue`), fog (`grFogMode`, `grFogTable`, `grFogColorValue`) and colour/alpha masks,
  depth test and mask, depth bias, alpha blending (`grAlphaBlendFunction`, rgb factors in Direct3D 9's blend states and the alpha factors in
  `SeparateAlphaBlend`), culling, clipping (`grClipWindow` as the Direct3D 9 scissor rectangle) and dithering are Direct3D 9 render states / the
  end of the pixel shader (`sm_to_dxbc` in d3d9 appends alpha test and fog).

Depth modes: `GR_DEPTHBUFFER_ZBUFFER*` maps `ooz / 65535` to Direct3D 9's z (D16 depth buffer), `grBufferClear` converts its 16-bit depth the
same way, and `grDepthBiasLevel` becomes `D3DRS_DEPTHBIAS` (level / 65536). `GR_DEPTHBUFFER_WBUFFER*` stores `oow` in z with `D3DZB_USEW`
and clears the W buffer by the reciprocal conversion.

Fog: the table is interpolated per vertex (`glide_fog_for_w`, the 64-entry `guFogTableIndexToW` curve) in `GR_FOG_WITH_TABLE`, from iterated
alpha or iterated z in the other modes; the resulting factor goes in the vertex's specular alpha, which Direct3D 9's fixed vertex stage passes
to the pixel shader and `sm_to_dxbc` uses for the fog blend. Fog is therefore per-vertex (Voodoo2 fog is per-pixel table lookup), and
`GR_FOG_WITH_TABLE` on a large flat polygon differs from the hardware between vertices. Fog table generation (`guFogGenerateExp`,
`guFogGenerateExp2`, `guFogGenerateLinear`) is computed on the host without libm.

## Texture memory

Each TMU has 4 MiB of logical texture memory (`grTexMinAddress` 0, `grTexMaxAddress` 4 MiB - 8). `grTexDownloadMipMap`,
`grTexDownloadMipMapLevel`, `grTexDownloadMipMapLevelPartial` and `ConvertAndDownloadRle` store the downloaded texels and invalidate entries
that overlap the new block. The host dimensions and level sizes follow the Voodoo layout tables (`glide_wh`, `glide_level_texels`), mirrored
for the 1x2/1x4/1x8 aspects, with the hardware's 4-texel minimum levels and 8-byte rounding in `grTexCalcMemRequired` /
`grTexTextureMemRequired`.

Every Glide texture format is converted to `A8R8G8B8` when uploaded (`glide_texel_to_a8r8g8b8`): RGB332, RGB565, ARGB1555, ARGB4444,
ARGB8332, AYIQ8422, alpha/intensity 8 and 44, alpha 8, intensity 8, and P8/AP88 through the TMU's 256-entry palette (`grTexDownloadTable`,
`grTexDownloadTablePartial`, `GR_TEXTABLE_PALETTE`). Uploaded textures are `D3DPOOL_MANAGED` mip chains cached per entry until texel or
palette changes; the TMU's clamp, min/mag/mip filter, trilinear flag and LOD bias become sampler states. `grTexMipMapMode`,
`grTexFilterMode`, `grTexClampMode`, `grTexSource`, `grTexCombine` and the multibase address registers are kept per TMU.

Limitations: YIQ422/AYIQ8422 are converted from Y alone (luminance), since the NCC chroma tables (`grTexNCCTable`, `grTexDownloadTable`
NCC0/NCC1, NCC tables in `.3df` files) are stored but not applied; `grTexMultibase` is stored but draws use the `grTexSource` texture;
detail texture (`grTexDetailControl` and the detail/LOD-factor combine fonts) is approximated by the constant 0.5 in `c3.x`.

## Frame buffer, LFB and utility functions

`grSstWinOpen` creates a Direct3D 9 device on the given window at the requested resolution's back-buffer size (the system's d3d9 creates a
windowed swap chain; `D3DPRESENTFLAG_LOCKABLE_BACKBUFFER` is requested, with a retry without it if the device refuses), a D16 depth/stencil
buffer, and a D3D9 fixed-function vertex stage. `grBufferClear`, `grBufferSwap` (Present), `grRenderBuffer`, `grDepthBufferMode`,
`grDepthMask`, `grColorMask`, `grSstIdle` and the rest follow their Glide meanings.

LFB reads (`grLfbReadRegion`, `grLfbLock` read-only, `grLfbGetReadPtr`, `guFbReadRegion`) copy the back buffer into a system-memory surface with
`GetRenderTargetData` and convert to RGB565; depth reads copy the D16 depth surface. Writes (`grLfbWriteRegion`, `guFbWriteRegion`) write
into a lockable back buffer (D3D9's lockable back buffer is requested at open); a depth-buffer write fails (`FXFALSE`) as does a write-mode
`grLfbLock`.

`guTex*` is the Glide utility texture manager: `guTexAllocateMemory` bump-allocates in the TMU's logical memory and returns a mipmap id
(1..64), `guTexDownloadMipMap(Level)`, `guTexSource`, `guTexChangeAttributes`, `guTexCombineFunction`, `guTexGetCurrentMipMap`,
`guTexGetMipMapInfo`, `guTexMemQueryAvail`, `guTexMemReset`. `gu3dfGetInfo` and `gu3dfLoad` parse the 4-line 3df text header (numeric LOD
sizes and aspect ratios, the format names I8/A8/AI44/YIQ/RGB332/RGB565/ARGB8332/ARGB1555/AYIQ8422/ARGB4444/AI88/P8/AP88), read the NCC table
of YIQ formats, the 256-entry palette of P8/AP88, and convert 16-bit texels from big-endian file order.

`guAlphaSource` and `guColorCombineFunction` map to the `grAlphaCombine`/`grColorCombine` calls as the reference `gu.c` does.
`guTexCreateColorMipMap` allocates the reference's 9-level RGB565 colour chain; `guEncodeRLE16` encodes rows as `(length << 16) | pixel`
words (runs up to 255, rows not crossing); `guEndianSwapWords`/`guEndianSwapBytes` swap in a value. The MultiTexture (`guMP*`) calls set the
two TMUs' combiners and sources, and the movie (`guMovie*`) calls keep their state.

## What is not a Voodoo

- **PCI and MTRRs**: `pciOpen`/`pciFindCard`/`pciMapCard` fail (no Voodoo PCI device exists on this system); `pciGetConfigData` returns
  `0xFFFFFFFF`; config writes and `pciSetMTRR` fail; `pciMapPhysicalToLinear` fails. A game that tries to program a Voodoo's registers
  through PCI finds no card, as Glide does on a machine without one.
- **Video mode / passthrough**: `grSstVidMode`, `grSstConfigPipeline` and `grSstPassthruMode` fail or do nothing (the display belongs to
  the system's compositor/GDI).
- **Gamma** (`grGammaCorrectionValue`) is recorded but not applied to the output; the Voodoo's 3df gamma tables are not emulated.
- **Dithering** (`grDitherMode`) is recorded; Direct3D 9's dithering is left off.
- **W buffer**: Direct3D 9 depth is a 16-bit z buffer, so W mode maps the 1/w value into it and Direct3D 9 does not apply Voodoo's exact
  W-plane compare semantics.
- **RLE16 write region** (`GR_LFB_SRC_FMT_RLE16`) and depth-buffer LFB writes fail with `FXFALSE`.
- **Alpha blending alpha factors**: Glide's alpha source/destination factors for the alpha channel are accepted only as ONE/ZERO (the Voodoo
  writes alpha with that subset), as the reference does.
- Not done: a Linux `libglide2x.so` and Glide 3.x (`glide3x.dll`/`libglide3.so`).

## Tests

- `tests/GlideCoreTest.cpp` (host, ASan/UBSan) checks the shared layout/conversion code in `glide_core.h`: the texture memory tables and memory
  sizes, every texel format's `A8R8G8B8` conversion including palettes, the fog table index-to-W curve and interpolation, line and triangle
  clipping, RLE16 encoding and the 3df header parser.
- `tests/windows/glidetest.c` runs on the kernel with QEMU and the real GPU (`tests/d3d12_qemu.sh glidetest`): it loads `glide2x.dll`, checks
  the version and hardware query, opens a 640x480 window, clears to red and reads it back with `grLfbReadRegion`, draws a flat triangle and
  reads green, downloads a 2x2 RGB565 texture and draws a textured quad with decal combine and reads red, green and blue texels, exercises
  the LFB lock read snapshot and swaps/closes.

`glide2x.dll` imports only `kernel32.dll`, `user32.dll` and `gdi32.dll`; `d3d9.dll` is loaded at run time by path, like `ddraw.dll`'s
Direct3D. The 32-bit build keeps the decorated exports in `glide2x.def` (the WoW64 build script skips `--kill-at` for this library only).
