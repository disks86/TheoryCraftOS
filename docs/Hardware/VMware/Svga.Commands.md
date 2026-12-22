# VMware SVGA: command encodings

Companion to [Svga.md](Svga.md). Generated from the SVGA device headers in Mesa `src/gallium/drivers/svga/include/` (commit 3a97c266) and
Linux `drivers/gpu/drm/vmwgfx/` (commit 21eda3ea). Offsets and sizes were computed by compiling the headers (the command bodies and most
table structures are declared byte-packed), constants by evaluating them. Descriptions that cite another source (the commented VMware
headers, the SVGA SDK) were added by hand from the sources listed in [Svga.md](Svga.md) section 2.

## 1. 2D (FIFO) commands

A 2D command is one 32-bit command id followed by the fixed body below (no length word), followed by the variable data noted. 2D commands
may be placed in the SVGA II FIFO or in a command buffer, mixed with 3D commands. Ids below SVGA_CMD_MAX (47) are 2D commands; every id
from 1000 up is a 3D command with a length header.

| Id | Name | Body | Body bytes | Meaning |
|---|---|---|---|---|
| 0 | SVGA_CMD_INVALID_CMD | - | 0 | Unused / dead id. |
| 1 | SVGA_CMD_UPDATE | `SVGAFifoCmdUpdate` | 16 | Copy a rectangle of the legacy framebuffer / screen to the host display. |
| 3 | SVGA_CMD_RECT_COPY | `SVGAFifoCmdRectCopy` | 24 | Legacy accelerated screen-to-screen copy (SVGA_CAP_RECT_COPY). |
| 14 | SVGA_CMD_RECT_ROP_COPY | `SVGAFifoCmdRectRopCopy` | 28 | Framebuffer-to-framebuffer copy as RECT_COPY; `rop` must be SVGA_ROP_COPY (3); kept for compatibility only (SVGA_CAP_RECT_COPY; VMware `svga_reg.h` (2021)). |
| 19 | SVGA_CMD_DEFINE_CURSOR | `SVGAFifoCmdDefineCursor` | 28 | AND/XOR cursor (SVGA_CAP_CURSOR): AND mask then XOR mask follow; each mask depth is 1 or BITS_PER_PIXEL; every scanline is padded to 32 bits; `id` must be 0 (VMware `svga_reg.h` (2021)). |
| 22 | SVGA_CMD_DEFINE_ALPHA_CURSOR | `SVGAFifoCmdDefineAlphaCursor` | 20 | Define a 32-bit premultiplied ARGB cursor: width*height uint32 pixels follow. |
| 25 | SVGA_CMD_UPDATE_VERBOSE | `SVGAFifoCmdUpdateVerbose` | 20 | UPDATE with a reason code (debugging). |
| 29 | SVGA_CMD_FRONT_ROP_FILL | `SVGAFifoCmdFrontRopFill` | 24 | Hint (FIFO flag ACCELFRONT) that the guest has filled a framebuffer rectangle with one colour (in framebuffer format); `rop` must be SVGA_ROP_COPY (VMware `svga_reg.h` (2021)). |
| 30 | SVGA_CMD_FENCE | `SVGAFifoCmdFence` | 4 | Fence: when the device passes it, SVGA_FIFO_FENCE / SVGA_REG_FENCE becomes `fence` and SVGA_IRQFLAG_ANY_FENCE is raised. |
| 33 | SVGA_CMD_ESCAPE | `SVGAFifoCmdEscape` | 8 | Vendor escape: `size` bytes of payload in namespace `nsid` follow. |
| 34 | SVGA_CMD_DEFINE_SCREEN | `SVGAFifoCmdDefineScreen` | 44 | Create or reconfigure a screen object. |
| 35 | SVGA_CMD_DESTROY_SCREEN | `SVGAFifoCmdDestroyScreen` | 4 | Destroy a screen object. |
| 36 | SVGA_CMD_DEFINE_GMRFB | `SVGAFifoCmdDefineGMRFB` | 16 | Set the current GMR framebuffer used by the two blits below. |
| 37 | SVGA_CMD_BLIT_GMRFB_TO_SCREEN | `SVGAFifoCmdBlitGMRFBToScreen` | 28 | Copy from the GMRFB to a screen (rectangle in screen coordinates). |
| 38 | SVGA_CMD_BLIT_SCREEN_TO_GMRFB | `SVGAFifoCmdBlitScreenToGMRFB` | 28 | Read back a screen rectangle into the GMRFB. |
| 39 | SVGA_CMD_ANNOTATION_FILL | `SVGAFifoCmdAnnotationFill` | 4 | Hint that the next blit is a solid fill of this colour. |
| 40 | SVGA_CMD_ANNOTATION_COPY | `SVGAFifoCmdAnnotationCopy` | 12 | Hint that the next blit is a copy from this screen location. |
| 41 | SVGA_CMD_DEFINE_GMR2 | `SVGAFifoCmdDefineGMR2` | 8 | Create (numPages > 0) or destroy (numPages = 0) GMR `gmrId`. |
| 42 | SVGA_CMD_REMAP_GMR2 | `SVGAFifoCmdRemapGMR2` | 16 | Fill page entries of a GMR: PPN list (32 or 64 bit), a single PPN, or an SVGAGuestPtr, per flags. |
| 43 | SVGA_CMD_DEAD | - | 0 | Unused / dead id. |
| 44 | SVGA_CMD_DEAD_2 | - | 0 | Unused / dead id. |
| 45 | SVGA_CMD_NOP | - | 0 | No operation (no body). |
| 46 | SVGA_CMD_NOP_ERROR | - | 0 | No body. Named in every header but never described; by its name a no-op that completes with an error (Svga.md 12.2). |

SVGA_REMAP_GMR2 flags:

| Flag | Value |
|---|---|
| SVGA_REMAP_GMR2_PPN32 | 0 |
| SVGA_REMAP_GMR2_VIA_GMR | 1 |
| SVGA_REMAP_GMR2_PPN64 | 2 |
| SVGA_REMAP_GMR2_SINGLE_PPN | 4 |

### 2D command bodies

#### SVGAFifoCmdUpdate (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | x |
| 4 | 4 | uint32 | y |
| 8 | 4 | uint32 | width |
| 12 | 4 | uint32 | height |

#### SVGAFifoCmdRectCopy (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | srcX |
| 4 | 4 | uint32 | srcY |
| 8 | 4 | uint32 | destX |
| 12 | 4 | uint32 | destY |
| 16 | 4 | uint32 | width |
| 20 | 4 | uint32 | height |

#### SVGAFifoCmdRectRopCopy (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | srcX |
| 4 | 4 | uint32 | srcY |
| 8 | 4 | uint32 | destX |
| 12 | 4 | uint32 | destY |
| 16 | 4 | uint32 | width |
| 20 | 4 | uint32 | height |
| 24 | 4 | uint32 | rop |

#### SVGAFifoCmdDefineCursor (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | id |
| 4 | 4 | uint32 | hotspotX |
| 8 | 4 | uint32 | hotspotY |
| 12 | 4 | uint32 | width |
| 16 | 4 | uint32 | height |
| 20 | 4 | uint32 | andMaskDepth |
| 24 | 4 | uint32 | xorMaskDepth |

#### SVGAFifoCmdDefineAlphaCursor (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | id |
| 4 | 4 | uint32 | hotspotX |
| 8 | 4 | uint32 | hotspotY |
| 12 | 4 | uint32 | width |
| 16 | 4 | uint32 | height |

#### SVGAFifoCmdUpdateVerbose (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | x |
| 4 | 4 | uint32 | y |
| 8 | 4 | uint32 | width |
| 12 | 4 | uint32 | height |
| 16 | 4 | uint32 | reason |

#### SVGAFifoCmdFrontRopFill (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | color |
| 4 | 4 | uint32 | x |
| 8 | 4 | uint32 | y |
| 12 | 4 | uint32 | width |
| 16 | 4 | uint32 | height |
| 20 | 4 | uint32 | rop |

#### SVGAFifoCmdFence (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | fence |

#### SVGAFifoCmdEscape (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | nsid |
| 4 | 4 | uint32 | size |

#### SVGAFifoCmdDefineScreen (44 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 44 | SVGAScreenObject | screen |

#### SVGAFifoCmdDestroyScreen (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | screenId |

#### SVGAFifoCmdDefineGMRFB (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | SVGAGuestPtr | ptr |
| 8 | 4 | uint32 | bytesPerLine |
| 12 | 4 | SVGAGMRImageFormat | format |

#### SVGAFifoCmdBlitGMRFBToScreen (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | SVGASignedPoint | srcOrigin |
| 8 | 16 | SVGASignedRect | destRect |
| 24 | 4 | uint32 | destScreenId |

#### SVGAFifoCmdBlitScreenToGMRFB (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | SVGASignedPoint | destOrigin |
| 8 | 16 | SVGASignedRect | srcRect |
| 24 | 4 | uint32 | srcScreenId |

#### SVGAFifoCmdAnnotationFill (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAColorBGRX | color |

#### SVGAFifoCmdAnnotationCopy (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | SVGASignedPoint | srcOrigin |
| 8 | 4 | uint32 | srcScreenId |

#### SVGAFifoCmdDefineGMR2 (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | gmrId |
| 4 | 4 | uint32 | numPages |

#### SVGAFifoCmdRemapGMR2 (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | gmrId |
| 4 | 4 | SVGARemapGMR2Flags | flags |
| 8 | 4 | uint32 | offsetPages |
| 12 | 4 | uint32 | numPages |

#### SVGAScreenObject (44 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | structSize |
| 4 | 4 | uint32 | id |
| 8 | 4 | uint32 | flags |
| 12 | 8 | struct | size (struct) |
| 12 | 4 | uint32 | size.width |
| 16 | 4 | uint32 | size.height |
| 20 | 8 | struct | root (struct) |
| 20 | 4 | int32 | root.x |
| 24 | 4 | int32 | root.y |
| 28 | 12 | SVGAGuestImage | backingStore |
| 40 | 4 | uint32 | cloneCount |

#### SVGAGuestPtr (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | gmrId |
| 4 | 4 | uint32 | offset |

#### SVGAGuestImage (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | SVGAGuestPtr | ptr |
| 8 | 4 | uint32 | pitch |

#### SVGAGMRImageFormat (4 bytes)

| Offset | Size | Type | Field | Bits |
|---|---|---|---|---|
| 0 | 4 | union | (anonymous) (union) |  |
| 0 | 4 | struct | (anonymous) (struct) |  |
| 0 |  | uint32 | bitsPerPixel | 7..0 |
| 0 |  | uint32 | colorDepth | 15..8 |
| 0 |  | uint32 | reserved | 31..16 |
| 0 | 4 | uint32 | value |  |

#### SVGASignedRect (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | int32 | left |
| 4 | 4 | int32 | top |
| 8 | 4 | int32 | right |
| 12 | 4 | int32 | bottom |

#### SVGASignedPoint (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | int32 | x |
| 4 | 4 | int32 | y |

#### SVGAColorBGRX (4 bytes)

| Offset | Size | Type | Field | Bits |
|---|---|---|---|---|
| 0 | 4 | union | (anonymous) (union) |  |
| 0 | 4 | struct | (anonymous) (struct) |  |
| 0 |  | uint32 | b | 7..0 |
| 0 |  | uint32 | g | 15..8 |
| 0 |  | uint32 | r | 23..16 |
| 0 |  | uint32 | x | 31..24 |
| 0 | 4 | uint32 | value |  |

#### SVGAGuestMemDescriptor (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | ppn |
| 4 | 4 | uint32 | numPages |

## 2. 3D commands

Every 3D command starts with SVGA3dCmdHeader { uint32 id; uint32 size; } where `size` is the number of body bytes that follow the header
(body plus any trailing arrays), so the next command starts at header + 8 + size. Columns: **Kernel** is how the Linux driver treats the
id when it arrives from user mode: `user` = allowed and checked, `kernel` = only the kernel may emit it, `no-GB` = rejected when the
device has guest-backed objects, `GB` = rejected unless it has them, `-` = absent from the kernel table (rejected).

| Id | Name | Body | Body bytes | Trailing data | Kernel |
|---|---|---|---|---|---|
| 1040 | SVGA_3D_CMD_SURFACE_DEFINE | `SVGA3dCmdDefineSurface` | 36 | SVGA3dSize per mip level of every face (sum of face[i].numMipLevels entries), face-major | rejected |
| 1041 | SVGA_3D_CMD_SURFACE_DESTROY | `SVGA3dCmdDestroySurface` | 4 |  | rejected |
| 1042 | SVGA_3D_CMD_SURFACE_COPY | `SVGA3dCmdSurfaceCopy` | 24 | SVGA3dCopyBox[] (count from header.size) | user |
| 1043 | SVGA_3D_CMD_SURFACE_STRETCHBLT | `SVGA3dCmdSurfaceStretchBlt` | 76 |  | user |
| 1044 | SVGA_3D_CMD_SURFACE_DMA | `SVGA3dCmdSurfaceDMA` | 28 | SVGA3dCopyBox[], then one SVGA3dCmdSurfaceDMASuffix | user |
| 1045 | SVGA_3D_CMD_CONTEXT_DEFINE | `SVGA3dCmdDefineContext` | 4 |  | rejected |
| 1046 | SVGA_3D_CMD_CONTEXT_DESTROY | `SVGA3dCmdDestroyContext` | 4 |  | rejected |
| 1047 | SVGA_3D_CMD_SETTRANSFORM | `SVGA3dCmdSetTransform` | 72 |  | user |
| 1048 | SVGA_3D_CMD_SETZRANGE | `SVGA3dCmdSetZRange` | 12 |  | user |
| 1049 | SVGA_3D_CMD_SETRENDERSTATE | `SVGA3dCmdSetRenderState` | 4 | SVGA3dRenderState[] (8 bytes each) | user |
| 1050 | SVGA_3D_CMD_SETRENDERTARGET | `SVGA3dCmdSetRenderTarget` | 20 |  | user |
| 1051 | SVGA_3D_CMD_SETTEXTURESTATE | `SVGA3dCmdSetTextureState` | 4 | SVGA3dTextureState[] (12 bytes each) | user |
| 1052 | SVGA_3D_CMD_SETMATERIAL | `SVGA3dCmdSetMaterial` | 76 |  | user |
| 1053 | SVGA_3D_CMD_SETLIGHTDATA | `SVGA3dCmdSetLightData` | 124 |  | user |
| 1054 | SVGA_3D_CMD_SETLIGHTENABLED | `SVGA3dCmdSetLightEnabled` | 12 |  | user |
| 1055 | SVGA_3D_CMD_SETVIEWPORT | `SVGA3dCmdSetViewport` | 20 |  | user |
| 1056 | SVGA_3D_CMD_SETCLIPPLANE | `SVGA3dCmdSetClipPlane` | 24 |  | user |
| 1057 | SVGA_3D_CMD_CLEAR | `SVGA3dCmdClear` | 20 | SVGA3dRect[] clear rectangles | user |
| 1058 | SVGA_3D_CMD_PRESENT | `SVGA3dCmdPresent` | 4 | SVGA3dCopyRect[]: copy rectangles of surface `sid` to the legacy screen (SVGA SDK `svga3d.c`; Svga.md 11.2) | kernel |
| 1059 | SVGA_3D_CMD_SHADER_DEFINE | `SVGA3dCmdDefineShader` | 12 | SM 2/3 shader token stream (uint32 tokens) | user |
| 1060 | SVGA_3D_CMD_SHADER_DESTROY | `SVGA3dCmdDestroyShader` | 12 |  | user |
| 1061 | SVGA_3D_CMD_SET_SHADER | `SVGA3dCmdSetShader` | 12 |  | user |
| 1062 | SVGA_3D_CMD_SET_SHADER_CONST | `SVGA3dCmdSetShaderConst` | 32 | values[] continues for consecutive registers: 16 extra bytes per extra register | user |
| 1063 | SVGA_3D_CMD_DRAW_PRIMITIVES | `SVGA3dCmdDrawPrimitives` | 12 | SVGA3dVertexDecl[numVertexDecls], SVGA3dPrimitiveRange[numRanges], optional SVGA3dVertexDivisor[numVertexDecls] | user |
| 1064 | SVGA_3D_CMD_SETSCISSORRECT | `SVGA3dCmdSetScissorRect` | 20 |  | user |
| 1065 | SVGA_3D_CMD_BEGIN_QUERY | `SVGA3dCmdBeginQuery` | 8 |  | user |
| 1066 | SVGA_3D_CMD_END_QUERY | `SVGA3dCmdEndQuery` | 16 |  | user |
| 1067 | SVGA_3D_CMD_WAIT_FOR_QUERY | `SVGA3dCmdWaitForQuery` | 16 |  | user |
| 1068 | SVGA_3D_CMD_PRESENT_READBACK | (no body struct) |  |  | user |
| 1069 | SVGA_3D_CMD_BLIT_SURFACE_TO_SCREEN | `SVGA3dCmdBlitSurfaceToScreen` | 48 | SVGASignedRect[] clip rectangles, relative to destRect origin | kernel |
| 1070 | SVGA_3D_CMD_SURFACE_DEFINE_V2 | `SVGA3dCmdDefineSurface_v2` | 44 | SVGA3dSize per mip level of every face, as SURFACE_DEFINE | rejected |
| 1071 | SVGA_3D_CMD_GENERATE_MIPMAPS | `SVGA3dCmdGenerateMipmaps` | 8 |  | rejected |
| 1072 | SVGA_3D_CMD_DEAD4 | - |  |  | - |
| 1073 | SVGA_3D_CMD_DEAD5 | - |  |  | - |
| 1074 | SVGA_3D_CMD_DEAD6 | - |  |  | - |
| 1075 | SVGA_3D_CMD_DEAD7 | - |  |  | - |
| 1076 | SVGA_3D_CMD_DEAD8 | - |  |  | - |
| 1077 | SVGA_3D_CMD_DEAD9 | - |  |  | - |
| 1078 | SVGA_3D_CMD_DEAD10 | - |  |  | - |
| 1079 | SVGA_3D_CMD_DEAD11 | - |  |  | - |
| 1080 | SVGA_3D_CMD_ACTIVATE_SURFACE | `SVGA3dCmdActivateSurface` | 4 |  | rejected |
| 1081 | SVGA_3D_CMD_DEACTIVATE_SURFACE | `SVGA3dCmdDeactivateSurface` | 4 |  | rejected |
| 1082 | SVGA_3D_CMD_SCREEN_DMA | `SVGA3dCmdScreenDMA` | 40 |  | rejected |
| 1083 | SVGA_3D_CMD_DEAD1 | - |  |  | rejected |
| 1084 | SVGA_3D_CMD_DEAD2 | - |  |  | rejected |
| 1085 | SVGA_3D_CMD_DEAD12 | - |  |  | rejected |
| 1086 | SVGA_3D_CMD_DEAD13 | - |  |  | rejected |
| 1087 | SVGA_3D_CMD_DEAD14 | - |  |  | rejected |
| 1088 | SVGA_3D_CMD_DEAD15 | - |  |  | rejected |
| 1089 | SVGA_3D_CMD_DEAD16 | - |  |  | rejected |
| 1090 | SVGA_3D_CMD_DEAD17 | - |  |  | rejected |
| 1091 | SVGA_3D_CMD_SET_OTABLE_BASE | `SVGA3dCmdSetOTableBase` | 20 |  | rejected, GB |
| 1092 | SVGA_3D_CMD_READBACK_OTABLE | `SVGA3dCmdReadbackOTable` | 4 |  | rejected, GB |
| 1093 | SVGA_3D_CMD_DEFINE_GB_MOB | `SVGA3dCmdDefineGBMob` | 16 |  | rejected, GB |
| 1094 | SVGA_3D_CMD_DESTROY_GB_MOB | `SVGA3dCmdDestroyGBMob` | 4 |  | rejected, GB |
| 1095 | SVGA_3D_CMD_DEAD3 | - |  |  | - |
| 1096 | SVGA_3D_CMD_UPDATE_GB_MOB_MAPPING | `SVGA3dCmdUpdateGBMobMapping` | 4 |  | rejected, GB |
| 1097 | SVGA_3D_CMD_DEFINE_GB_SURFACE | `SVGA3dCmdDefineGBSurface` | 36 |  | rejected, GB |
| 1098 | SVGA_3D_CMD_DESTROY_GB_SURFACE | `SVGA3dCmdDestroyGBSurface` | 4 |  | rejected, GB |
| 1099 | SVGA_3D_CMD_BIND_GB_SURFACE | `SVGA3dCmdBindGBSurface` | 8 |  | user, GB |
| 1100 | SVGA_3D_CMD_COND_BIND_GB_SURFACE | `SVGA3dCmdCondBindGBSurface` | 16 |  | rejected, GB |
| 1101 | SVGA_3D_CMD_UPDATE_GB_IMAGE | `SVGA3dCmdUpdateGBImage` | 36 |  | user, GB |
| 1102 | SVGA_3D_CMD_UPDATE_GB_SURFACE | `SVGA3dCmdUpdateGBSurface` | 4 |  | user, GB |
| 1103 | SVGA_3D_CMD_READBACK_GB_IMAGE | `SVGA3dCmdReadbackGBImage` | 12 |  | user, GB |
| 1104 | SVGA_3D_CMD_READBACK_GB_SURFACE | `SVGA3dCmdReadbackGBSurface` | 4 |  | user, GB |
| 1105 | SVGA_3D_CMD_INVALIDATE_GB_IMAGE | `SVGA3dCmdInvalidateGBImage` | 12 |  | user, GB |
| 1106 | SVGA_3D_CMD_INVALIDATE_GB_SURFACE | `SVGA3dCmdInvalidateGBSurface` | 4 |  | user, GB |
| 1107 | SVGA_3D_CMD_DEFINE_GB_CONTEXT | `SVGA3dCmdDefineGBContext` | 4 |  | rejected, GB |
| 1108 | SVGA_3D_CMD_DESTROY_GB_CONTEXT | `SVGA3dCmdDestroyGBContext` | 4 |  | rejected, GB |
| 1109 | SVGA_3D_CMD_BIND_GB_CONTEXT | `SVGA3dCmdBindGBContext` | 12 |  | rejected, GB |
| 1110 | SVGA_3D_CMD_READBACK_GB_CONTEXT | `SVGA3dCmdReadbackGBContext` | 4 |  | rejected, GB |
| 1111 | SVGA_3D_CMD_INVALIDATE_GB_CONTEXT | `SVGA3dCmdInvalidateGBContext` | 4 |  | rejected, GB |
| 1112 | SVGA_3D_CMD_DEFINE_GB_SHADER | `SVGA3dCmdDefineGBShader` | 12 |  | rejected, GB |
| 1113 | SVGA_3D_CMD_DESTROY_GB_SHADER | `SVGA3dCmdDestroyGBShader` | 4 |  | rejected, GB |
| 1114 | SVGA_3D_CMD_BIND_GB_SHADER | `SVGA3dCmdBindGBShader` | 12 |  | user, GB |
| 1115 | SVGA_3D_CMD_SET_OTABLE_BASE64 | `SVGA3dCmdSetOTableBase64` | 24 |  | rejected |
| 1116 | SVGA_3D_CMD_BEGIN_GB_QUERY | `SVGA3dCmdBeginGBQuery` | 8 |  | user, GB |
| 1117 | SVGA_3D_CMD_END_GB_QUERY | `SVGA3dCmdEndGBQuery` | 16 |  | user, GB |
| 1118 | SVGA_3D_CMD_WAIT_FOR_GB_QUERY | `SVGA3dCmdWaitForGBQuery` | 16 |  | user, GB |
| 1119 | SVGA_3D_CMD_NOP | (no body struct) |  |  | user, GB |
| 1120 | SVGA_3D_CMD_ENABLE_GART | `SVGA3dCmdEnableGart` | 12 |  | rejected, GB |
| 1121 | SVGA_3D_CMD_DISABLE_GART | (no body struct) |  |  | rejected, GB |
| 1122 | SVGA_3D_CMD_MAP_MOB_INTO_GART | `SVGA3dCmdMapMobIntoGart` | 8 |  | rejected, GB |
| 1123 | SVGA_3D_CMD_UNMAP_GART_RANGE | `SVGA3dCmdUnmapGartRange` | 8 |  | rejected, GB |
| 1124 | SVGA_3D_CMD_DEFINE_GB_SCREENTARGET | `SVGA3dCmdDefineGBScreenTarget` | 28 |  | rejected, GB |
| 1125 | SVGA_3D_CMD_DESTROY_GB_SCREENTARGET | `SVGA3dCmdDestroyGBScreenTarget` | 4 |  | rejected, GB |
| 1126 | SVGA_3D_CMD_BIND_GB_SCREENTARGET | `SVGA3dCmdBindGBScreenTarget` | 16 |  | rejected, GB |
| 1127 | SVGA_3D_CMD_UPDATE_GB_SCREENTARGET | `SVGA3dCmdUpdateGBScreenTarget` | 20 |  | rejected, GB |
| 1128 | SVGA_3D_CMD_READBACK_GB_IMAGE_PARTIAL | `SVGA3dCmdReadbackGBImagePartial` | 40 |  | rejected, GB |
| 1129 | SVGA_3D_CMD_INVALIDATE_GB_IMAGE_PARTIAL | `SVGA3dCmdInvalidateGBImagePartial` | 40 |  | rejected, GB |
| 1130 | SVGA_3D_CMD_SET_GB_SHADERCONSTS_INLINE | `SVGA3dCmdSetGBShaderConstInline` | 16 | 16 bytes (four 32-bit values) per register | user, GB |
| 1131 | SVGA_3D_CMD_GB_SCREEN_DMA | `SVGA3dCmdGBScreenDMA` | 20 |  | rejected, GB |
| 1132 | SVGA_3D_CMD_BIND_GB_SURFACE_WITH_PITCH | `SVGA3dCmdBindGBSurfaceWithPitch` | 12 |  | rejected, GB |
| 1133 | SVGA_3D_CMD_GB_MOB_FENCE | `SVGA3dCmdGBMobFence` | 12 |  | rejected, GB |
| 1134 | SVGA_3D_CMD_DEFINE_GB_SURFACE_V2 | `SVGA3dCmdDefineGBSurface_v2` | 44 |  | rejected, GB |
| 1135 | SVGA_3D_CMD_DEFINE_GB_MOB64 | `SVGA3dCmdDefineGBMob64` | 20 |  | - |
| 1136 | SVGA_3D_CMD_REDEFINE_GB_MOB64 | `SVGA3dCmdRedefineGBMob64` | 20 |  | rejected, GB |
| 1137 | SVGA_3D_CMD_NOP_ERROR | (no body struct) |  |  | user, GB |
| 1138 | SVGA_3D_CMD_SET_VERTEX_STREAMS | `SVGA3dCmdSetVertexStreams` | 8 | SVGA3dVertexStream[numStreams] | - |
| 1139 | SVGA_3D_CMD_SET_VERTEX_DECLS | `SVGA3dCmdSetVertexDecls` | 8 | SVGA3dVertexElement[numElements] | - |
| 1140 | SVGA_3D_CMD_SET_VERTEX_DIVISORS | `SVGA3dCmdSetVertexDivisors` | 8 | SVGA3dVertexDivisor[numDivisors] | - |
| 1141 | SVGA_3D_CMD_DRAW | `SVGA3dCmdDraw` | 16 |  | - |
| 1142 | SVGA_3D_CMD_DRAW_INDEXED | `SVGA3dCmdDrawIndexed` | 28 |  | - |
| 1143 | SVGA_3D_CMD_DX_DEFINE_CONTEXT | `SVGA3dCmdDXDefineContext` | 4 |  | rejected, GB |
| 1144 | SVGA_3D_CMD_DX_DESTROY_CONTEXT | `SVGA3dCmdDXDestroyContext` | 4 |  | rejected, GB |
| 1145 | SVGA_3D_CMD_DX_BIND_CONTEXT | `SVGA3dCmdDXBindContext` | 12 |  | rejected, GB |
| 1146 | SVGA_3D_CMD_DX_READBACK_CONTEXT | `SVGA3dCmdDXReadbackContext` | 4 |  | rejected, GB |
| 1147 | SVGA_3D_CMD_DX_INVALIDATE_CONTEXT | `SVGA3dCmdDXInvalidateContext` | 4 |  | rejected, GB |
| 1148 | SVGA_3D_CMD_DX_SET_SINGLE_CONSTANT_BUFFER | `SVGA3dCmdDXSetSingleConstantBuffer` | 20 |  | user, GB |
| 1149 | SVGA_3D_CMD_DX_SET_SHADER_RESOURCES | `SVGA3dCmdDXSetShaderResources` | 8 | SVGA3dShaderResourceViewId[] | user, GB |
| 1150 | SVGA_3D_CMD_DX_SET_SHADER | `SVGA3dCmdDXSetShader` | 8 |  | user, GB |
| 1151 | SVGA_3D_CMD_DX_SET_SAMPLERS | `SVGA3dCmdDXSetSamplers` | 8 | SVGA3dSamplerId[] | user, GB |
| 1152 | SVGA_3D_CMD_DX_DRAW | `SVGA3dCmdDXDraw` | 8 |  | user, GB |
| 1153 | SVGA_3D_CMD_DX_DRAW_INDEXED | `SVGA3dCmdDXDrawIndexed` | 12 |  | user, GB |
| 1154 | SVGA_3D_CMD_DX_DRAW_INSTANCED | `SVGA3dCmdDXDrawInstanced` | 16 |  | user, GB |
| 1155 | SVGA_3D_CMD_DX_DRAW_INDEXED_INSTANCED | `SVGA3dCmdDXDrawIndexedInstanced` | 20 |  | user, GB |
| 1156 | SVGA_3D_CMD_DX_DRAW_AUTO | `SVGA3dCmdDXDrawAuto` | 4 |  | user, GB |
| 1157 | SVGA_3D_CMD_DX_SET_INPUT_LAYOUT | `SVGA3dCmdDXSetInputLayout` | 4 |  | user, GB |
| 1158 | SVGA_3D_CMD_DX_SET_VERTEX_BUFFERS | `SVGA3dCmdDXSetVertexBuffers` | 4 | SVGA3dVertexBuffer[] | user, GB |
| 1159 | SVGA_3D_CMD_DX_SET_INDEX_BUFFER | `SVGA3dCmdDXSetIndexBuffer` | 12 |  | user, GB |
| 1160 | SVGA_3D_CMD_DX_SET_TOPOLOGY | `SVGA3dCmdDXSetTopology` | 4 |  | user, GB |
| 1161 | SVGA_3D_CMD_DX_SET_RENDERTARGETS | `SVGA3dCmdDXSetRenderTargets` | 4 | SVGA3dRenderTargetViewId[] (colour targets) | user, GB |
| 1162 | SVGA_3D_CMD_DX_SET_BLEND_STATE | `SVGA3dCmdDXSetBlendState` | 24 |  | user, GB |
| 1163 | SVGA_3D_CMD_DX_SET_DEPTHSTENCIL_STATE | `SVGA3dCmdDXSetDepthStencilState` | 8 |  | user, GB |
| 1164 | SVGA_3D_CMD_DX_SET_RASTERIZER_STATE | `SVGA3dCmdDXSetRasterizerState` | 4 |  | user, GB |
| 1165 | SVGA_3D_CMD_DX_DEFINE_QUERY | `SVGA3dCmdDXDefineQuery` | 12 |  | user, GB |
| 1166 | SVGA_3D_CMD_DX_DESTROY_QUERY | `SVGA3dCmdDXDestroyQuery` | 4 |  | user, GB |
| 1167 | SVGA_3D_CMD_DX_BIND_QUERY | `SVGA3dCmdDXBindQuery` | 8 |  | user, GB |
| 1168 | SVGA_3D_CMD_DX_SET_QUERY_OFFSET | `SVGA3dCmdDXSetQueryOffset` | 8 |  | user, GB |
| 1169 | SVGA_3D_CMD_DX_BEGIN_QUERY | `SVGA3dCmdDXBeginQuery` | 4 |  | user, GB |
| 1170 | SVGA_3D_CMD_DX_END_QUERY | `SVGA3dCmdDXEndQuery` | 4 |  | user, GB |
| 1171 | SVGA_3D_CMD_DX_READBACK_QUERY | `SVGA3dCmdDXReadbackQuery` | 4 |  | rejected, GB |
| 1172 | SVGA_3D_CMD_DX_SET_PREDICATION | `SVGA3dCmdDXSetPredication` | 8 |  | user, GB |
| 1173 | SVGA_3D_CMD_DX_SET_SOTARGETS | `SVGA3dCmdDXSetSOTargets` | 4 | SVGA3dSoTarget[] | user, GB |
| 1174 | SVGA_3D_CMD_DX_SET_VIEWPORTS | `SVGA3dCmdDXSetViewports` | 4 | SVGA3dViewport[] | user, GB |
| 1175 | SVGA_3D_CMD_DX_SET_SCISSORRECTS | `SVGA3dCmdDXSetScissorRects` | 4 | SVGASignedRect[] | user, GB |
| 1176 | SVGA_3D_CMD_DX_CLEAR_RENDERTARGET_VIEW | `SVGA3dCmdDXClearRenderTargetView` | 20 |  | user, GB |
| 1177 | SVGA_3D_CMD_DX_CLEAR_DEPTHSTENCIL_VIEW | `SVGA3dCmdDXClearDepthStencilView` | 12 |  | user, GB |
| 1178 | SVGA_3D_CMD_DX_PRED_COPY_REGION | `SVGA3dCmdDXPredCopyRegion` | 52 |  | user, GB |
| 1179 | SVGA_3D_CMD_DX_PRED_COPY | `SVGA3dCmdDXPredCopy` | 8 |  | rejected, GB |
| 1180 | SVGA_3D_CMD_DX_PRESENTBLT | `SVGA3dCmdDXPresentBlt` | 68 |  | - |
| 1181 | SVGA_3D_CMD_DX_GENMIPS | `SVGA3dCmdDXGenMips` | 4 |  | user, GB |
| 1182 | SVGA_3D_CMD_DX_UPDATE_SUBRESOURCE | `SVGA3dCmdDXUpdateSubResource` | 32 |  | user, GB |
| 1183 | SVGA_3D_CMD_DX_READBACK_SUBRESOURCE | `SVGA3dCmdDXReadbackSubResource` | 8 |  | user, GB |
| 1184 | SVGA_3D_CMD_DX_INVALIDATE_SUBRESOURCE | `SVGA3dCmdDXInvalidateSubResource` | 8 |  | user, GB |
| 1185 | SVGA_3D_CMD_DX_DEFINE_SHADERRESOURCE_VIEW | `SVGA3dCmdDXDefineShaderResourceView` | 32 |  | user, GB |
| 1186 | SVGA_3D_CMD_DX_DESTROY_SHADERRESOURCE_VIEW | `SVGA3dCmdDXDestroyShaderResourceView` | 4 |  | user, GB |
| 1187 | SVGA_3D_CMD_DX_DEFINE_RENDERTARGET_VIEW | `SVGA3dCmdDXDefineRenderTargetView` | 28 |  | user, GB |
| 1188 | SVGA_3D_CMD_DX_DESTROY_RENDERTARGET_VIEW | `SVGA3dCmdDXDestroyRenderTargetView` | 4 |  | user, GB |
| 1189 | SVGA_3D_CMD_DX_DEFINE_DEPTHSTENCIL_VIEW | `SVGA3dCmdDXDefineDepthStencilView` | 32 |  | user, GB |
| 1190 | SVGA_3D_CMD_DX_DESTROY_DEPTHSTENCIL_VIEW | `SVGA3dCmdDXDestroyDepthStencilView` | 4 |  | user, GB |
| 1191 | SVGA_3D_CMD_DX_DEFINE_ELEMENTLAYOUT | `SVGA3dCmdDXDefineElementLayout` | 4 | SVGA3dInputElementDesc[] | user, GB |
| 1192 | SVGA_3D_CMD_DX_DESTROY_ELEMENTLAYOUT | `SVGA3dCmdDXDestroyElementLayout` | 4 |  | user, GB |
| 1193 | SVGA_3D_CMD_DX_DEFINE_BLEND_STATE | `SVGA3dCmdDXDefineBlendState` | 104 |  | user, GB |
| 1194 | SVGA_3D_CMD_DX_DESTROY_BLEND_STATE | `SVGA3dCmdDXDestroyBlendState` | 4 |  | user, GB |
| 1195 | SVGA_3D_CMD_DX_DEFINE_DEPTHSTENCIL_STATE | `SVGA3dCmdDXDefineDepthStencilState` | 20 |  | user, GB |
| 1196 | SVGA_3D_CMD_DX_DESTROY_DEPTHSTENCIL_STATE | `SVGA3dCmdDXDestroyDepthStencilState` | 4 |  | user, GB |
| 1197 | SVGA_3D_CMD_DX_DEFINE_RASTERIZER_STATE | `SVGA3dCmdDXDefineRasterizerState` | 32 |  | user, GB |
| 1198 | SVGA_3D_CMD_DX_DESTROY_RASTERIZER_STATE | `SVGA3dCmdDXDestroyRasterizerState` | 4 |  | user, GB |
| 1199 | SVGA_3D_CMD_DX_DEFINE_SAMPLER_STATE | `SVGA3dCmdDXDefineSamplerState` | 44 |  | user, GB |
| 1200 | SVGA_3D_CMD_DX_DESTROY_SAMPLER_STATE | `SVGA3dCmdDXDestroySamplerState` | 4 |  | user, GB |
| 1201 | SVGA_3D_CMD_DX_DEFINE_SHADER | `SVGA3dCmdDXDefineShader` | 12 |  | user, GB |
| 1202 | SVGA_3D_CMD_DX_DESTROY_SHADER | `SVGA3dCmdDXDestroyShader` | 4 |  | user, GB |
| 1203 | SVGA_3D_CMD_DX_BIND_SHADER | `SVGA3dCmdDXBindShader` | 16 |  | user, GB |
| 1204 | SVGA_3D_CMD_DX_DEFINE_STREAMOUTPUT | `SVGA3dCmdDXDefineStreamOutput` | 1052 |  | user, GB |
| 1205 | SVGA_3D_CMD_DX_DESTROY_STREAMOUTPUT | `SVGA3dCmdDXDestroyStreamOutput` | 4 |  | user, GB |
| 1206 | SVGA_3D_CMD_DX_SET_STREAMOUTPUT | `SVGA3dCmdDXSetStreamOutput` | 4 |  | user, GB |
| 1207 | SVGA_3D_CMD_DX_SET_COTABLE | `SVGA3dCmdDXSetCOTable` | 16 |  | - |
| 1208 | SVGA_3D_CMD_DX_READBACK_COTABLE | `SVGA3dCmdDXReadbackCOTable` | 8 |  | - |
| 1209 | SVGA_3D_CMD_DX_BUFFER_COPY | `SVGA3dCmdDXBufferCopy` | 20 |  | user, GB |
| 1210 | SVGA_3D_CMD_DX_TRANSFER_FROM_BUFFER | `SVGA3dCmdDXTransferFromBuffer` | 48 |  | user, GB |
| 1211 | SVGA_3D_CMD_DX_SURFACE_COPY_AND_READBACK | `SVGA3dCmdDXSurfaceCopyAndReadback` | 44 |  | - |
| 1212 | SVGA_3D_CMD_DX_MOVE_QUERY | `SVGA3dCmdDXMoveQuery` | 12 |  | - |
| 1213 | SVGA_3D_CMD_DX_BIND_ALL_QUERY | `SVGA3dCmdDXBindAllQuery` | 8 |  | - |
| 1214 | SVGA_3D_CMD_DX_READBACK_ALL_QUERY | `SVGA3dCmdDXReadbackAllQuery` | 4 |  | - |
| 1215 | SVGA_3D_CMD_DX_PRED_TRANSFER_FROM_BUFFER | `SVGA3dCmdDXPredTransferFromBuffer` | 48 |  | - |
| 1216 | SVGA_3D_CMD_DX_MOB_FENCE_64 | `SVGA3dCmdDXMobFence64` | 16 |  | - |
| 1217 | SVGA_3D_CMD_DX_BIND_ALL_SHADER | `SVGA3dCmdDXBindAllShader` | 8 |  | - |
| 1218 | SVGA_3D_CMD_DX_HINT | `SVGA3dCmdDXHint` | 4 | payload by hintId: none (0), SVGAObjectRef (1, 2), SVGACObjectRef (3, 4) (VMware `svga3d_dx.h` (2021); Svga.md 11.3) | - |
| 1219 | SVGA_3D_CMD_DX_BUFFER_UPDATE | `SVGA3dCmdDXBufferUpdate` | 12 |  | - |
| 1220 | SVGA_3D_CMD_DX_SET_VS_CONSTANT_BUFFER_OFFSET | `SVGA3dCmdDXSetVSConstantBufferOffset` | 8 |  | user, GB |
| 1221 | SVGA_3D_CMD_DX_SET_PS_CONSTANT_BUFFER_OFFSET | `SVGA3dCmdDXSetPSConstantBufferOffset` | 8 |  | user, GB |
| 1222 | SVGA_3D_CMD_DX_SET_GS_CONSTANT_BUFFER_OFFSET | `SVGA3dCmdDXSetGSConstantBufferOffset` | 8 |  | user, GB |
| 1223 | SVGA_3D_CMD_DX_SET_HS_CONSTANT_BUFFER_OFFSET | `SVGA3dCmdDXSetHSConstantBufferOffset` | 8 |  | user, GB |
| 1224 | SVGA_3D_CMD_DX_SET_DS_CONSTANT_BUFFER_OFFSET | `SVGA3dCmdDXSetDSConstantBufferOffset` | 8 |  | user, GB |
| 1225 | SVGA_3D_CMD_DX_SET_CS_CONSTANT_BUFFER_OFFSET | `SVGA3dCmdDXSetCSConstantBufferOffset` | 8 |  | user, GB |
| 1226 | SVGA_3D_CMD_DX_COND_BIND_ALL_SHADER | `SVGA3dCmdDXCondBindAllShader` | 12 |  | - |
| 1227 | SVGA_3D_CMD_SCREEN_COPY | `SVGA3dCmdScreenCopy` | 32 |  | - |
| 1228 | SVGA_3D_CMD_RESERVED1 | - |  |  | - |
| 1229 | SVGA_3D_CMD_RESERVED2 | - |  |  | - |
| 1230 | SVGA_3D_CMD_RESERVED3 | - |  |  | - |
| 1231 | SVGA_3D_CMD_RESERVED4 | - |  |  | - |
| 1232 | SVGA_3D_CMD_RESERVED5 | - |  |  | - |
| 1233 | SVGA_3D_CMD_RESERVED6 | - |  |  | - |
| 1234 | SVGA_3D_CMD_RESERVED7 | - |  |  | - |
| 1235 | SVGA_3D_CMD_RESERVED8 | - |  |  | - |
| 1236 | SVGA_3D_CMD_GROW_OTABLE | `SVGA3dCmdGrowOTable` | 24 |  | - |
| 1237 | SVGA_3D_CMD_DX_GROW_COTABLE | `SVGA3dCmdDXGrowCOTable` | 16 |  | - |
| 1238 | SVGA_3D_CMD_INTRA_SURFACE_COPY | `SVGA3dCmdIntraSurfaceCopy` | 48 |  | user, GB |
| 1239 | SVGA_3D_CMD_DEFINE_GB_SURFACE_V3 | `SVGA3dCmdDefineGBSurface_v3` | 52 |  | - |
| 1240 | SVGA_3D_CMD_DX_RESOLVE_COPY | `SVGA3dCmdDXResolveCopy` | 20 |  | - |
| 1241 | SVGA_3D_CMD_DX_PRED_RESOLVE_COPY | `SVGA3dCmdDXPredResolveCopy` | 20 |  | - |
| 1242 | SVGA_3D_CMD_DX_PRED_CONVERT_REGION | `SVGA3dCmdDXPredConvertRegion` | 64 |  | - |
| 1243 | SVGA_3D_CMD_DX_PRED_CONVERT | `SVGA3dCmdDXPredConvert` | 8 |  | - |
| 1244 | SVGA_3D_CMD_WHOLE_SURFACE_COPY | `SVGA3dCmdWholeSurfaceCopy` | 8 |  | - |
| 1245 | SVGA_3D_CMD_DX_DEFINE_UA_VIEW | `SVGA3dCmdDXDefineUAView` | 36 |  | user, GB |
| 1246 | SVGA_3D_CMD_DX_DESTROY_UA_VIEW | `SVGA3dCmdDXDestroyUAView` | 4 |  | user, GB |
| 1247 | SVGA_3D_CMD_DX_CLEAR_UA_VIEW_UINT | `SVGA3dCmdDXClearUAViewUint` | 20 |  | user, GB |
| 1248 | SVGA_3D_CMD_DX_CLEAR_UA_VIEW_FLOAT | `SVGA3dCmdDXClearUAViewFloat` | 20 |  | user, GB |
| 1249 | SVGA_3D_CMD_DX_COPY_STRUCTURE_COUNT | `SVGA3dCmdDXCopyStructureCount` | 12 |  | rejected, GB |
| 1250 | SVGA_3D_CMD_DX_SET_UA_VIEWS | `SVGA3dCmdDXSetUAViews` | 4 | SVGA3dUAViewId[] | user, GB |
| 1251 | SVGA_3D_CMD_DX_DRAW_INDEXED_INSTANCED_INDIRECT | `SVGA3dCmdDXDrawIndexedInstancedIndirect` | 8 |  | user, GB |
| 1252 | SVGA_3D_CMD_DX_DRAW_INSTANCED_INDIRECT | `SVGA3dCmdDXDrawInstancedIndirect` | 8 |  | user, GB |
| 1253 | SVGA_3D_CMD_DX_DISPATCH | `SVGA3dCmdDXDispatch` | 12 |  | user, GB |
| 1254 | SVGA_3D_CMD_DX_DISPATCH_INDIRECT | `SVGA3dCmdDXDispatchIndirect` | 8 |  | user, GB |
| 1255 | SVGA_3D_CMD_WRITE_ZERO_SURFACE | `SVGA3dCmdWriteZeroSurface` | 4 |  | - |
| 1256 | SVGA_3D_CMD_UPDATE_ZERO_SURFACE | `SVGA3dCmdUpdateZeroSurface` | 4 |  | - |
| 1257 | SVGA_3D_CMD_DX_TRANSFER_TO_BUFFER | `SVGA3dCmdDXTransferToBuffer` | 52 |  | - |
| 1258 | SVGA_3D_CMD_DX_SET_STRUCTURE_COUNT | `SVGA3dCmdDXSetStructureCount` | 8 |  | - |
| 1259 | SVGA_3D_CMD_LOGICOPS_BITBLT | `SVGA3dCmdLogicOpsBitBlt` | 28 |  | - |
| 1260 | SVGA_3D_CMD_LOGICOPS_TRANSBLT | `SVGA3dCmdLogicOpsTransBlt` | 104 |  | - |
| 1261 | SVGA_3D_CMD_LOGICOPS_STRETCHBLT | `SVGA3dCmdLogicOpsStretchBlt` | 100 |  | - |
| 1262 | SVGA_3D_CMD_LOGICOPS_COLORFILL | `SVGA3dCmdLogicOpsColorFill` | 20 |  | - |
| 1263 | SVGA_3D_CMD_LOGICOPS_ALPHABLEND | `SVGA3dCmdLogicOpsAlphaBlend` | 104 |  | - |
| 1264 | SVGA_3D_CMD_LOGICOPS_CLEARTYPEBLEND | `SVGA3dCmdLogicOpsClearTypeBlend` | 68 |  | - |
| 1265 | SVGA_3D_CMD_DX_COPY_COTABLE_INTO_MOB | `SVGA3dCmdDXCopyCOTableIntoMob` | 12 | mainline headers only; id 1265 is RESERVED2_1 in the VMware 2021 header (Svga.md 10.5) | - |
| 1266 | SVGA_3D_CMD_UPDATE_GB_SCREENTARGET_V2 | `SVGA3dCmdUpdateGBScreenTarget_v2` | 24 | mainline headers only; id 1266 is RESERVED2_2 in the VMware 2021 header | - |
| 1267 | SVGA_3D_CMD_DEFINE_GB_SURFACE_V4 | `SVGA3dCmdDefineGBSurface_v4` | 56 |  | rejected, GB |
| 1268 | SVGA_3D_CMD_DX_SET_CS_UA_VIEWS | `SVGA3dCmdDXSetCSUAViews` | 4 | SVGA3dUAViewId[] | user, GB |
| 1269 | SVGA_3D_CMD_DX_SET_MIN_LOD | `SVGA3dCmdDXSetMinLOD` | 8 |  | - |
| 1272 | SVGA_3D_CMD_DX_DEFINE_DEPTHSTENCIL_VIEW_V2 | `SVGA3dCmdDXDefineDepthStencilView_v2` | 32 |  | user, GB |
| 1273 | SVGA_3D_CMD_DX_DEFINE_STREAMOUTPUT_WITH_MOB | `SVGA3dCmdDXDefineStreamOutputWithMob` | 32 |  | user, GB |
| 1274 | SVGA_3D_CMD_DX_SET_SHADER_IFACE | `SVGA3dCmdDXSetShaderIface` | 20 | none: the 20-byte body ends with one SVGA3dIfaceData (VMware `svga3d_dx.h` (2021)); behaviour undescribed (Svga.md 19) | - |
| 1275 | SVGA_3D_CMD_DX_BIND_STREAMOUTPUT | `SVGA3dCmdDXBindStreamOutput` | 16 |  | user, GB |
| 1276 | SVGA_3D_CMD_SURFACE_STRETCHBLT_NON_MS_TO_MS | `SVGA3dCmdSurfaceStretchBltNonMSToMS` | 72 |  | - |
| 1277 | SVGA_3D_CMD_DX_BIND_SHADER_IFACE | `SVGA3dCmdDXBindShaderIface` | 12 |  | - |
| 1278 | SVGA_3D_CMD_UPDATE_GB_SCREENTARGET_MOVE | `SVGA3dCmdUpdateGBScreenTargetMove` | 32 |  | - |
| 1281 | SVGA_3D_CMD_DX_PRED_STAGING_COPY | `SVGA3dCmdDXPredStagingCopy` | 12 |  | - |
| 1282 | SVGA_3D_CMD_DX_STAGING_COPY | `SVGA3dCmdDXStagingCopy` | 12 |  | - |
| 1283 | SVGA_3D_CMD_DX_PRED_STAGING_COPY_REGION | `SVGA3dCmdDXPredStagingCopyRegion` | 56 |  | - |
| 1284 | SVGA_3D_CMD_DX_SET_VERTEX_BUFFERS_V2 | `SVGA3dCmdDXSetVertexBuffers_v2` | 4 | SVGA3dVertexBuffer_v2[] | - |
| 1285 | SVGA_3D_CMD_DX_SET_INDEX_BUFFER_V2 | `SVGA3dCmdDXSetIndexBuffer_v2` | 16 |  | - |
| 1286 | SVGA_3D_CMD_DX_SET_VERTEX_BUFFERS_OFFSET_AND_SIZE | `SVGA3dCmdDXSetVertexBuffersOffsetAndSize` | 4 | SVGA3dVertexBufferOffsetAndSize[] | - |
| 1287 | SVGA_3D_CMD_DX_SET_INDEX_BUFFER_OFFSET_AND_SIZE | `SVGA3dCmdDXSetIndexBufferOffsetAndSize` | 12 |  | - |
| 1288 | SVGA_3D_CMD_DX_DEFINE_RASTERIZER_STATE_V2 | `SVGA3dCmdDXDefineRasterizerState_v2` | 36 |  | user, GB |
| 1289 | SVGA_3D_CMD_DX_PRED_STAGING_CONVERT_REGION | `SVGA3dCmdDXPredStagingConvertRegion` | 68 |  | - |
| 1290 | SVGA_3D_CMD_DX_PRED_STAGING_CONVERT | `SVGA3dCmdDXPredStagingConvert` | 12 |  | - |
| 1291 | SVGA_3D_CMD_DX_STAGING_BUFFER_COPY | `SVGA3dCmdDXStagingBufferCopy` | 24 |  | - |

### 3D command bodies

#### SVGA3dCmdDefineSurface (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 4 | SVGA3dSurface1Flags | surfaceFlags |
| 8 | 4 | SVGA3dSurfaceFormat | format |
| 12 | 24 | SVGA3dSurfaceFace | face[6] |

#### SVGA3dCmdDestroySurface (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |

#### SVGA3dCmdSurfaceCopy (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | src |
| 12 | 12 | SVGA3dSurfaceImageId | dest |

#### SVGA3dCmdSurfaceStretchBlt (76 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | src |
| 12 | 12 | SVGA3dSurfaceImageId | dest |
| 24 | 24 | SVGA3dBox | boxSrc |
| 48 | 24 | SVGA3dBox | boxDest |
| 72 | 4 | SVGA3dStretchBltMode | mode |

#### SVGA3dCmdSurfaceDMA (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGAGuestImage | guest |
| 12 | 12 | SVGA3dSurfaceImageId | host |
| 24 | 4 | SVGA3dTransferType | transfer |

#### SVGA3dCmdDefineContext (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdDestroyContext (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdSetTransform (72 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGA3dTransformType | type |
| 8 | 64 | float | matrix[16] |

#### SVGA3dCmdSetZRange (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 8 | SVGA3dZRange | zRange |

#### SVGA3dCmdSetRenderState (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdSetRenderTarget (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGA3dRenderTargetType | type |
| 8 | 12 | SVGA3dSurfaceImageId | target |

#### SVGA3dCmdSetTextureState (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdSetMaterial (76 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGA3dFace | face |
| 8 | 68 | SVGA3dMaterial | material |

#### SVGA3dCmdSetLightData (124 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | index |
| 8 | 116 | SVGA3dLightData | data |

#### SVGA3dCmdSetLightEnabled (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | index |
| 8 | 4 | uint32 | enabled |

#### SVGA3dCmdSetViewport (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 16 | SVGA3dRect | rect |

#### SVGA3dCmdSetClipPlane (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | index |
| 8 | 16 | float | plane[4] |

#### SVGA3dCmdClear (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGA3dClearFlag | clearFlag |
| 8 | 4 | uint32 | color |
| 12 | 4 | float | depth |
| 16 | 4 | uint32 | stencil |

#### SVGA3dCmdPresent (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |

#### SVGA3dCmdDefineShader (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | shid |
| 8 | 4 | SVGA3dShaderType | type |

#### SVGA3dCmdDestroyShader (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | shid |
| 8 | 4 | SVGA3dShaderType | type |

#### SVGA3dCmdSetShader (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGA3dShaderType | type |
| 8 | 4 | uint32 | shid |

#### SVGA3dCmdSetShaderConst (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | reg |
| 8 | 4 | SVGA3dShaderType | type |
| 12 | 4 | SVGA3dShaderConstType | ctype |
| 16 | 16 | uint32 | values[4] |

#### SVGA3dCmdDrawPrimitives (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | numVertexDecls |
| 8 | 4 | uint32 | numRanges |

#### SVGA3dCmdSetScissorRect (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 16 | SVGA3dRect | rect |

#### SVGA3dCmdBeginQuery (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGA3dQueryType | type |

#### SVGA3dCmdEndQuery (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGA3dQueryType | type |
| 8 | 8 | SVGAGuestPtr | guestResult |

#### SVGA3dCmdWaitForQuery (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGA3dQueryType | type |
| 8 | 8 | SVGAGuestPtr | guestResult |

#### SVGA3dCmdBlitSurfaceToScreen (48 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | srcImage |
| 12 | 16 | SVGASignedRect | srcRect |
| 28 | 4 | uint32 | destScreenId |
| 32 | 16 | SVGASignedRect | destRect |

#### SVGA3dCmdDefineSurface_v2 (44 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 4 | SVGA3dSurface1Flags | surfaceFlags |
| 8 | 4 | SVGA3dSurfaceFormat | format |
| 12 | 24 | SVGA3dSurfaceFace | face[6] |
| 36 | 4 | uint32 | multisampleCount |
| 40 | 4 | SVGA3dTextureFilter | autogenFilter |

#### SVGA3dCmdGenerateMipmaps (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 4 | SVGA3dTextureFilter | filter |

#### SVGA3dCmdActivateSurface (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |

#### SVGA3dCmdDeactivateSurface (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |

#### SVGA3dCmdScreenDMA (40 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | screenId |
| 4 | 12 | SVGAGuestImage | refBuffer |
| 16 | 12 | SVGAGuestImage | destBuffer |
| 28 | 12 | SVGAGuestImage | changeMap |

#### SVGA3dCmdSetOTableBase (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAOTableType | type |
| 4 | 4 | PPN32 | baseAddress |
| 8 | 4 | uint32 | sizeInBytes |
| 12 | 4 | uint32 | validSizeInBytes |
| 16 | 4 | SVGAMobFormat | ptDepth |

#### SVGA3dCmdReadbackOTable (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAOTableType | type |

#### SVGA3dCmdDefineGBMob (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAMobId | mobid |
| 4 | 4 | SVGAMobFormat | ptDepth |
| 8 | 4 | PPN32 | base |
| 12 | 4 | uint32 | sizeInBytes |

#### SVGA3dCmdDestroyGBMob (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAMobId | mobid |

#### SVGA3dCmdUpdateGBMobMapping (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAMobId | mobid |

#### SVGA3dCmdDefineGBSurface (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 4 | SVGA3dSurface1Flags | surfaceFlags |
| 8 | 4 | SVGA3dSurfaceFormat | format |
| 12 | 4 | uint32 | numMipLevels |
| 16 | 4 | uint32 | multisampleCount |
| 20 | 4 | SVGA3dTextureFilter | autogenFilter |
| 24 | 12 | SVGA3dSize | size |

#### SVGA3dCmdDestroyGBSurface (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |

#### SVGA3dCmdBindGBSurface (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 4 | SVGAMobId | mobid |

#### SVGA3dCmdCondBindGBSurface (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 4 | SVGAMobId | testMobid |
| 8 | 4 | SVGAMobId | mobid |
| 12 | 4 | uint32 | flags |

#### SVGA3dCmdUpdateGBImage (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | image |
| 12 | 24 | SVGA3dBox | box |

#### SVGA3dCmdUpdateGBSurface (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |

#### SVGA3dCmdReadbackGBImage (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | image |

#### SVGA3dCmdReadbackGBSurface (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |

#### SVGA3dCmdInvalidateGBImage (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | image |

#### SVGA3dCmdInvalidateGBSurface (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |

#### SVGA3dCmdDefineGBContext (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdDestroyGBContext (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdBindGBContext (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGAMobId | mobid |
| 8 | 4 | uint32 | validContents |

#### SVGA3dCmdReadbackGBContext (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdInvalidateGBContext (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdDefineGBShader (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | shid |
| 4 | 4 | SVGA3dShaderType | type |
| 8 | 4 | uint32 | sizeInBytes |

#### SVGA3dCmdDestroyGBShader (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | shid |

#### SVGA3dCmdBindGBShader (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | shid |
| 4 | 4 | SVGAMobId | mobid |
| 8 | 4 | uint32 | offsetInBytes |

#### SVGA3dCmdSetOTableBase64 (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAOTableType | type |
| 4 | 8 | PPN64 | baseAddress |
| 12 | 4 | uint32 | sizeInBytes |
| 16 | 4 | uint32 | validSizeInBytes |
| 20 | 4 | SVGAMobFormat | ptDepth |

#### SVGA3dCmdBeginGBQuery (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGA3dQueryType | type |

#### SVGA3dCmdEndGBQuery (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGA3dQueryType | type |
| 8 | 4 | SVGAMobId | mobid |
| 12 | 4 | uint32 | offset |

#### SVGA3dCmdWaitForGBQuery (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGA3dQueryType | type |
| 8 | 4 | SVGAMobId | mobid |
| 12 | 4 | uint32 | offset |

#### SVGA3dCmdEnableGart (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAMobId | mobid |
| 4 | 4 | uint32 | mustBeZero |
| 8 | 4 | uint32 | initialized |

#### SVGA3dCmdMapMobIntoGart (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAMobId | mobid |
| 4 | 4 | uint32 | gartOffset |

#### SVGA3dCmdUnmapGartRange (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | gartOffset |
| 4 | 4 | uint32 | numPages |

#### SVGA3dCmdDefineGBScreenTarget (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | stid |
| 4 | 4 | uint32 | width |
| 8 | 4 | uint32 | height |
| 12 | 4 | int32 | xRoot |
| 16 | 4 | int32 | yRoot |
| 20 | 4 | SVGAScreenTargetFlags | flags |
| 24 | 4 | uint32 | dpi |

#### SVGA3dCmdDestroyGBScreenTarget (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | stid |

#### SVGA3dCmdBindGBScreenTarget (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | stid |
| 4 | 12 | SVGA3dSurfaceImageId | image |

#### SVGA3dCmdUpdateGBScreenTarget (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | stid |
| 4 | 16 | SVGA3dRect | rect |

#### SVGA3dCmdReadbackGBImagePartial (40 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | image |
| 12 | 24 | SVGA3dBox | box |
| 36 | 4 | uint32 | invertBox |

#### SVGA3dCmdInvalidateGBImagePartial (40 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | image |
| 12 | 24 | SVGA3dBox | box |
| 36 | 4 | uint32 | invertBox |

#### SVGA3dCmdSetGBShaderConstInline (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | regStart |
| 8 | 4 | SVGA3dShaderType | shaderType |
| 12 | 4 | SVGA3dShaderConstType | constType |

#### SVGA3dCmdGBScreenDMA (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | screenId |
| 4 | 4 | uint32 | dead |
| 8 | 4 | SVGAMobId | destMobID |
| 12 | 4 | uint32 | destPitch |
| 16 | 4 | SVGAMobId | changeMapMobID |

#### SVGA3dCmdBindGBSurfaceWithPitch (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 4 | SVGAMobId | mobid |
| 8 | 4 | uint32 | baseLevelPitch |

#### SVGA3dCmdGBMobFence (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | value |
| 4 | 4 | uint32 | mobId |
| 8 | 4 | uint32 | mobOffset |

#### SVGA3dCmdDefineGBSurface_v2 (44 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 4 | SVGA3dSurface1Flags | surfaceFlags |
| 8 | 4 | SVGA3dSurfaceFormat | format |
| 12 | 4 | uint32 | numMipLevels |
| 16 | 4 | uint32 | multisampleCount |
| 20 | 4 | SVGA3dTextureFilter | autogenFilter |
| 24 | 12 | SVGA3dSize | size |
| 36 | 4 | uint32 | arraySize |
| 40 | 4 | uint32 | pad |

#### SVGA3dCmdDefineGBMob64 (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAMobId | mobid |
| 4 | 4 | SVGAMobFormat | ptDepth |
| 8 | 8 | PPN64 | base |
| 16 | 4 | uint32 | sizeInBytes |

#### SVGA3dCmdRedefineGBMob64 (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAMobId | mobid |
| 4 | 4 | SVGAMobFormat | ptDepth |
| 8 | 8 | PPN64 | base |
| 16 | 4 | uint32 | sizeInBytes |

#### SVGA3dCmdSetVertexStreams (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | numStreams |

#### SVGA3dCmdSetVertexDecls (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | numElements |

#### SVGA3dCmdSetVertexDivisors (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | numDivisors |

#### SVGA3dCmdDraw (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | primitiveCount |
| 8 | 4 | uint32 | startVertexLocation |
| 12 | 1 | uint8 | primitiveType |
| 13 | 3 | uint8 | padding[3] |

#### SVGA3dCmdDrawIndexed (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 1 | uint8 | primitiveType |
| 5 | 4 | uint32 | indexBufferSid |
| 9 | 4 | uint32 | indexBufferOffset |
| 13 | 1 | uint8 | indexBufferStride |
| 14 | 4 | int32 | baseVertexLocation |
| 18 | 4 | uint32 | primitiveCount |
| 22 | 4 | uint32 | pad0 |
| 26 | 2 | uint16 | pad1 |

#### SVGA3dCmdDXDefineContext (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdDXDestroyContext (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdDXBindContext (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGAMobId | mobid |
| 8 | 4 | uint32 | validContents |

#### SVGA3dCmdDXReadbackContext (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdDXInvalidateContext (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdDXSetSingleConstantBuffer (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | slot |
| 4 | 4 | SVGA3dShaderType | type |
| 8 | 4 | SVGA3dSurfaceId | sid |
| 12 | 4 | uint32 | offsetInBytes |
| 16 | 4 | uint32 | sizeInBytes |

#### SVGA3dCmdDXSetShaderResources (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | startView |
| 4 | 4 | SVGA3dShaderType | type |

#### SVGA3dCmdDXSetShader (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dShaderId | shaderId |
| 4 | 4 | SVGA3dShaderType | type |

#### SVGA3dCmdDXSetSamplers (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | startSampler |
| 4 | 4 | SVGA3dShaderType | type |

#### SVGA3dCmdDXDraw (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | vertexCount |
| 4 | 4 | uint32 | startVertexLocation |

#### SVGA3dCmdDXDrawIndexed (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | indexCount |
| 4 | 4 | uint32 | startIndexLocation |
| 8 | 4 | int32 | baseVertexLocation |

#### SVGA3dCmdDXDrawInstanced (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | vertexCountPerInstance |
| 4 | 4 | uint32 | instanceCount |
| 8 | 4 | uint32 | startVertexLocation |
| 12 | 4 | uint32 | startInstanceLocation |

#### SVGA3dCmdDXDrawIndexedInstanced (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | indexCountPerInstance |
| 4 | 4 | uint32 | instanceCount |
| 8 | 4 | uint32 | startIndexLocation |
| 12 | 4 | int32 | baseVertexLocation |
| 16 | 4 | uint32 | startInstanceLocation |

#### SVGA3dCmdDXDrawAuto (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | pad0 |

#### SVGA3dCmdDXSetInputLayout (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dElementLayoutId | elementLayoutId |

#### SVGA3dCmdDXSetVertexBuffers (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | startBuffer |

#### SVGA3dCmdDXSetIndexBuffer (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | SVGA3dSurfaceFormat | format |
| 8 | 4 | uint32 | offset |

#### SVGA3dCmdDXSetTopology (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dPrimitiveType | topology |

#### SVGA3dCmdDXSetRenderTargets (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dDepthStencilViewId | depthStencilViewId |

#### SVGA3dCmdDXSetBlendState (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dBlendStateId | blendId |
| 4 | 16 | float | blendFactor[4] |
| 20 | 4 | uint32 | sampleMask |

#### SVGA3dCmdDXSetDepthStencilState (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dDepthStencilStateId | depthStencilId |
| 4 | 4 | uint32 | stencilRef |

#### SVGA3dCmdDXSetRasterizerState (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dRasterizerStateId | rasterizerId |

#### SVGA3dCmdDXDefineQuery (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dQueryId | queryId |
| 4 | 4 | SVGA3dQueryType | type |
| 8 | 4 | SVGA3dDXQueryFlags | flags |

#### SVGA3dCmdDXDestroyQuery (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dQueryId | queryId |

#### SVGA3dCmdDXBindQuery (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dQueryId | queryId |
| 4 | 4 | SVGAMobId | mobid |

#### SVGA3dCmdDXSetQueryOffset (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dQueryId | queryId |
| 4 | 4 | uint32 | mobOffset |

#### SVGA3dCmdDXBeginQuery (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dQueryId | queryId |

#### SVGA3dCmdDXEndQuery (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dQueryId | queryId |

#### SVGA3dCmdDXReadbackQuery (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dQueryId | queryId |

#### SVGA3dCmdDXSetPredication (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dQueryId | queryId |
| 4 | 4 | uint32 | predicateValue |

#### SVGA3dCmdDXSetSOTargets (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | pad0 |

#### SVGA3dCmdDXSetViewports (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | pad0 |

#### SVGA3dCmdDXSetScissorRects (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | pad0 |

#### SVGA3dCmdDXClearRenderTargetView (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dRenderTargetViewId | renderTargetViewId |
| 4 | 16 | SVGA3dRGBAFloat | rgba |

#### SVGA3dCmdDXClearDepthStencilView (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 2 | uint16 | flags |
| 2 | 2 | uint16 | stencil |
| 4 | 4 | SVGA3dDepthStencilViewId | depthStencilViewId |
| 8 | 4 | float | depth |

#### SVGA3dCmdDXPredCopyRegion (52 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dstSid |
| 4 | 4 | uint32 | dstSubResource |
| 8 | 4 | SVGA3dSurfaceId | srcSid |
| 12 | 4 | uint32 | srcSubResource |
| 16 | 36 | SVGA3dCopyBox | box |

#### SVGA3dCmdDXPredCopy (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dstSid |
| 4 | 4 | SVGA3dSurfaceId | srcSid |

#### SVGA3dCmdDXPresentBlt (68 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | srcSid |
| 4 | 4 | uint32 | srcSubResource |
| 8 | 4 | SVGA3dSurfaceId | dstSid |
| 12 | 4 | uint32 | destSubResource |
| 16 | 24 | SVGA3dBox | boxSrc |
| 40 | 24 | SVGA3dBox | boxDest |
| 64 | 4 | SVGA3dDXPresentBltMode | mode |

#### SVGA3dCmdDXGenMips (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dShaderResourceViewId | shaderResourceViewId |

#### SVGA3dCmdDXUpdateSubResource (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | uint32 | subResource |
| 8 | 24 | SVGA3dBox | box |

#### SVGA3dCmdDXReadbackSubResource (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | uint32 | subResource |

#### SVGA3dCmdDXInvalidateSubResource (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | uint32 | subResource |

#### SVGA3dCmdDXDefineShaderResourceView (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dShaderResourceViewId | shaderResourceViewId |
| 4 | 4 | SVGA3dSurfaceId | sid |
| 8 | 4 | SVGA3dSurfaceFormat | format |
| 12 | 4 | SVGA3dResourceType | resourceDimension |
| 16 | 16 | SVGA3dShaderResourceViewDesc | desc |

#### SVGA3dCmdDXDestroyShaderResourceView (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dShaderResourceViewId | shaderResourceViewId |

#### SVGA3dCmdDXDefineRenderTargetView (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dRenderTargetViewId | renderTargetViewId |
| 4 | 4 | SVGA3dSurfaceId | sid |
| 8 | 4 | SVGA3dSurfaceFormat | format |
| 12 | 4 | SVGA3dResourceType | resourceDimension |
| 16 | 12 | SVGA3dRenderTargetViewDesc | desc |

#### SVGA3dCmdDXDestroyRenderTargetView (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dRenderTargetViewId | renderTargetViewId |

#### SVGA3dCmdDXDefineDepthStencilView (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dDepthStencilViewId | depthStencilViewId |
| 4 | 4 | SVGA3dSurfaceId | sid |
| 8 | 4 | SVGA3dSurfaceFormat | format |
| 12 | 4 | SVGA3dResourceType | resourceDimension |
| 16 | 4 | uint32 | mipSlice |
| 20 | 4 | uint32 | firstArraySlice |
| 24 | 4 | uint32 | arraySize |
| 28 | 1 | SVGA3DCreateDSViewFlags | flags |
| 29 | 1 | uint8 | pad0 |
| 30 | 2 | uint16 | pad1 |

#### SVGA3dCmdDXDestroyDepthStencilView (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dDepthStencilViewId | depthStencilViewId |

#### SVGA3dCmdDXDefineElementLayout (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dElementLayoutId | elementLayoutId |

#### SVGA3dCmdDXDestroyElementLayout (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dElementLayoutId | elementLayoutId |

#### SVGA3dCmdDXDefineBlendState (104 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dBlendStateId | blendId |
| 4 | 1 | uint8 | alphaToCoverageEnable |
| 5 | 1 | uint8 | independentBlendEnable |
| 6 | 2 | uint16 | pad0 |
| 8 | 96 | SVGA3dDXBlendStatePerRT | perRT[8] |

#### SVGA3dCmdDXDestroyBlendState (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dBlendStateId | blendId |

#### SVGA3dCmdDXDefineDepthStencilState (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dDepthStencilStateId | depthStencilId |
| 4 | 1 | uint8 | depthEnable |
| 5 | 1 | SVGA3dDepthWriteMask | depthWriteMask |
| 6 | 1 | SVGA3dComparisonFunc | depthFunc |
| 7 | 1 | uint8 | stencilEnable |
| 8 | 1 | uint8 | frontEnable |
| 9 | 1 | uint8 | backEnable |
| 10 | 1 | uint8 | stencilReadMask |
| 11 | 1 | uint8 | stencilWriteMask |
| 12 | 1 | uint8 | frontStencilFailOp |
| 13 | 1 | uint8 | frontStencilDepthFailOp |
| 14 | 1 | uint8 | frontStencilPassOp |
| 15 | 1 | SVGA3dComparisonFunc | frontStencilFunc |
| 16 | 1 | uint8 | backStencilFailOp |
| 17 | 1 | uint8 | backStencilDepthFailOp |
| 18 | 1 | uint8 | backStencilPassOp |
| 19 | 1 | SVGA3dComparisonFunc | backStencilFunc |

#### SVGA3dCmdDXDestroyDepthStencilState (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dDepthStencilStateId | depthStencilId |

#### SVGA3dCmdDXDefineRasterizerState (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dRasterizerStateId | rasterizerId |
| 4 | 1 | uint8 | fillMode |
| 5 | 1 | SVGA3dCullMode | cullMode |
| 6 | 1 | uint8 | frontCounterClockwise |
| 7 | 1 | uint8 | provokingVertexLast |
| 8 | 4 | int32 | depthBias |
| 12 | 4 | float | depthBiasClamp |
| 16 | 4 | float | slopeScaledDepthBias |
| 20 | 1 | uint8 | depthClipEnable |
| 21 | 1 | uint8 | scissorEnable |
| 22 | 1 | SVGA3dMultisampleRastEnable | multisampleEnable |
| 23 | 1 | uint8 | antialiasedLineEnable |
| 24 | 4 | float | lineWidth |
| 28 | 1 | uint8 | lineStippleEnable |
| 29 | 1 | uint8 | lineStippleFactor |
| 30 | 2 | uint16 | lineStipplePattern |

#### SVGA3dCmdDXDestroyRasterizerState (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dRasterizerStateId | rasterizerId |

#### SVGA3dCmdDXDefineSamplerState (44 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSamplerId | samplerId |
| 4 | 4 | SVGA3dFilter | filter |
| 8 | 1 | uint8 | addressU |
| 9 | 1 | uint8 | addressV |
| 10 | 1 | uint8 | addressW |
| 11 | 1 | uint8 | pad0 |
| 12 | 4 | float | mipLODBias |
| 16 | 1 | uint8 | maxAnisotropy |
| 17 | 1 | SVGA3dComparisonFunc | comparisonFunc |
| 18 | 2 | uint16 | pad1 |
| 20 | 16 | SVGA3dRGBAFloat | borderColor |
| 36 | 4 | float | minLOD |
| 40 | 4 | float | maxLOD |

#### SVGA3dCmdDXDestroySamplerState (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSamplerId | samplerId |

#### SVGA3dCmdDXDefineShader (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dShaderId | shaderId |
| 4 | 4 | SVGA3dShaderType | type |
| 8 | 4 | uint32 | sizeInBytes |

#### SVGA3dCmdDXDestroyShader (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dShaderId | shaderId |

#### SVGA3dCmdDXBindShader (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | shid |
| 8 | 4 | SVGAMobId | mobid |
| 12 | 4 | uint32 | offsetInBytes |

#### SVGA3dCmdDXDefineStreamOutput (1052 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dStreamOutputId | soid |
| 4 | 4 | uint32 | numOutputStreamEntries |
| 8 | 1024 | SVGA3dStreamOutputDeclarationEntry | decl[64] |
| 1032 | 16 | uint32 | streamOutputStrideInBytes[4] |
| 1048 | 4 | uint32 | rasterizedStream |

#### SVGA3dCmdDXDestroyStreamOutput (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dStreamOutputId | soid |

#### SVGA3dCmdDXSetStreamOutput (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dStreamOutputId | soid |

#### SVGA3dCmdDXSetCOTable (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | mobid |
| 8 | 4 | SVGACOTableType | type |
| 12 | 4 | uint32 | validSizeInBytes |

#### SVGA3dCmdDXReadbackCOTable (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGACOTableType | type |

#### SVGA3dCmdDXBufferCopy (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dest |
| 4 | 4 | SVGA3dSurfaceId | src |
| 8 | 4 | uint32 | destX |
| 12 | 4 | uint32 | srcX |
| 16 | 4 | uint32 | width |

#### SVGA3dCmdDXTransferFromBuffer (48 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | srcSid |
| 4 | 4 | uint32 | srcOffset |
| 8 | 4 | uint32 | srcPitch |
| 12 | 4 | uint32 | srcSlicePitch |
| 16 | 4 | SVGA3dSurfaceId | destSid |
| 20 | 4 | uint32 | destSubResource |
| 24 | 24 | SVGA3dBox | destBox |

#### SVGA3dCmdDXSurfaceCopyAndReadback (44 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | srcSid |
| 4 | 4 | SVGA3dSurfaceId | destSid |
| 8 | 36 | SVGA3dCopyBox | box |

#### SVGA3dCmdDXMoveQuery (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dQueryId | queryId |
| 4 | 4 | SVGAMobId | mobid |
| 8 | 4 | uint32 | mobOffset |

#### SVGA3dCmdDXBindAllQuery (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGAMobId | mobid |

#### SVGA3dCmdDXReadbackAllQuery (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |

#### SVGA3dCmdDXPredTransferFromBuffer (48 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | srcSid |
| 4 | 4 | uint32 | srcOffset |
| 8 | 4 | uint32 | srcPitch |
| 12 | 4 | uint32 | srcSlicePitch |
| 16 | 4 | SVGA3dSurfaceId | destSid |
| 20 | 4 | uint32 | destSubResource |
| 24 | 24 | SVGA3dBox | destBox |

#### SVGA3dCmdDXMobFence64 (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | uint64 | value |
| 8 | 4 | uint32 | mobId |
| 12 | 4 | uint32 | mobOffset |

#### SVGA3dCmdDXBindAllShader (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGAMobId | mobid |

#### SVGA3dCmdDXHint (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGADXHintId | hintId |

#### SVGA3dCmdDXBufferUpdate (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | uint32 | x |
| 8 | 4 | uint32 | width |

#### SVGA3dCmdDXSetVSConstantBufferOffset (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | slot |
| 4 | 4 | uint32 | offsetInBytes |

#### SVGA3dCmdDXSetPSConstantBufferOffset (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | slot |
| 4 | 4 | uint32 | offsetInBytes |

#### SVGA3dCmdDXSetGSConstantBufferOffset (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | slot |
| 4 | 4 | uint32 | offsetInBytes |

#### SVGA3dCmdDXSetHSConstantBufferOffset (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | slot |
| 4 | 4 | uint32 | offsetInBytes |

#### SVGA3dCmdDXSetDSConstantBufferOffset (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | slot |
| 4 | 4 | uint32 | offsetInBytes |

#### SVGA3dCmdDXSetCSConstantBufferOffset (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | slot |
| 4 | 4 | uint32 | offsetInBytes |

#### SVGA3dCmdDXCondBindAllShader (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGAMobId | testMobid |
| 8 | 4 | SVGAMobId | mobid |

#### SVGA3dCmdScreenCopy (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | stid |
| 4 | 12 | SVGA3dSurfaceImageId | dest |
| 16 | 4 | uint32 | statusMobId |
| 20 | 4 | uint32 | statusMobOffset |
| 24 | 4 | uint32 | mustBeInvalidId |
| 28 | 4 | uint32 | mustBeZero |

#### SVGA3dCmdGrowOTable (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAOTableType | type |
| 4 | 8 | PPN64 | baseAddress |
| 12 | 4 | uint32 | sizeInBytes |
| 16 | 4 | uint32 | validSizeInBytes |
| 20 | 4 | SVGAMobFormat | ptDepth |

#### SVGA3dCmdDXGrowCOTable (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | uint32 | mobid |
| 8 | 4 | SVGACOTableType | type |
| 12 | 4 | uint32 | validSizeInBytes |

#### SVGA3dCmdIntraSurfaceCopy (48 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | surface |
| 12 | 36 | SVGA3dCopyBox | box |

#### SVGA3dCmdDefineGBSurface_v3 (52 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 8 | SVGA3dSurfaceAllFlags | surfaceFlags |
| 12 | 4 | SVGA3dSurfaceFormat | format |
| 16 | 4 | uint32 | numMipLevels |
| 20 | 4 | uint32 | multisampleCount |
| 24 | 4 | SVGA3dMSPattern | multisamplePattern |
| 28 | 4 | SVGA3dMSQualityLevel | qualityLevel |
| 32 | 4 | SVGA3dTextureFilter | autogenFilter |
| 36 | 12 | SVGA3dSize | size |
| 48 | 4 | uint32 | arraySize |

#### SVGA3dCmdDXResolveCopy (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dstSid |
| 4 | 4 | uint32 | dstSubResource |
| 8 | 4 | SVGA3dSurfaceId | srcSid |
| 12 | 4 | uint32 | srcSubResource |
| 16 | 4 | SVGA3dSurfaceFormat | copyFormat |

#### SVGA3dCmdDXPredResolveCopy (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dstSid |
| 4 | 4 | uint32 | dstSubResource |
| 8 | 4 | SVGA3dSurfaceId | srcSid |
| 12 | 4 | uint32 | srcSubResource |
| 16 | 4 | SVGA3dSurfaceFormat | copyFormat |

#### SVGA3dCmdDXPredConvertRegion (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dstSid |
| 4 | 4 | uint32 | dstSubResource |
| 8 | 24 | SVGA3dBox | destBox |
| 32 | 4 | SVGA3dSurfaceId | srcSid |
| 36 | 4 | uint32 | srcSubResource |
| 40 | 24 | SVGA3dBox | srcBox |

#### SVGA3dCmdDXPredConvert (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dstSid |
| 4 | 4 | SVGA3dSurfaceId | srcSid |

#### SVGA3dCmdWholeSurfaceCopy (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | srcSid |
| 4 | 4 | uint32 | destSid |

#### SVGA3dCmdDXDefineUAView (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dUAViewId | uaViewId |
| 4 | 4 | SVGA3dSurfaceId | sid |
| 8 | 4 | SVGA3dSurfaceFormat | format |
| 12 | 4 | SVGA3dResourceType | resourceDimension |
| 16 | 20 | SVGA3dUAViewDesc | desc |

#### SVGA3dCmdDXDestroyUAView (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dUAViewId | uaViewId |

#### SVGA3dCmdDXClearUAViewUint (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dUAViewId | uaViewId |
| 4 | 16 | SVGA3dRGBAUint32 | value |

#### SVGA3dCmdDXClearUAViewFloat (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dUAViewId | uaViewId |
| 4 | 16 | SVGA3dRGBAFloat | value |

#### SVGA3dCmdDXCopyStructureCount (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dUAViewId | srcUAViewId |
| 4 | 4 | SVGA3dSurfaceId | destSid |
| 8 | 4 | uint32 | destByteOffset |

#### SVGA3dCmdDXSetUAViews (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | uavSpliceIndex |

#### SVGA3dCmdDXDrawIndexedInstancedIndirect (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | argsBufferSid |
| 4 | 4 | uint32 | byteOffsetForArgs |

#### SVGA3dCmdDXDrawInstancedIndirect (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | argsBufferSid |
| 4 | 4 | uint32 | byteOffsetForArgs |

#### SVGA3dCmdDXDispatch (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | threadGroupCountX |
| 4 | 4 | uint32 | threadGroupCountY |
| 8 | 4 | uint32 | threadGroupCountZ |

#### SVGA3dCmdDXDispatchIndirect (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | argsBufferSid |
| 4 | 4 | uint32 | byteOffsetForArgs |

#### SVGA3dCmdWriteZeroSurface (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |

#### SVGA3dCmdUpdateZeroSurface (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |

#### SVGA3dCmdDXTransferToBuffer (52 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | srcSid |
| 4 | 4 | uint32 | srcSubResource |
| 8 | 24 | SVGA3dBox | srcBox |
| 32 | 4 | SVGA3dSurfaceId | destSid |
| 36 | 4 | uint32 | destOffset |
| 40 | 4 | uint32 | destPitch |
| 44 | 4 | uint32 | destSlicePitch |
| 48 | 4 | SVGA3dTransferToBufferFlags | flags |

#### SVGA3dCmdDXSetStructureCount (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dUAViewId | uaViewId |
| 4 | 4 | uint32 | structureCount |

#### SVGA3dCmdLogicOpsBitBlt (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | src |
| 12 | 12 | SVGA3dSurfaceImageId | dst |
| 24 | 2 | SVGA3dLogicOp | logicOp |
| 26 | 2 | SVGA3dLogicOpRop3 | logicOpRop3 |

#### SVGA3dCmdLogicOpsTransBlt (104 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | src |
| 12 | 12 | SVGA3dSurfaceImageId | dst |
| 24 | 4 | uint32 | color |
| 28 | 4 | uint32 | flags |
| 32 | 24 | SVGA3dBox | srcBox |
| 56 | 24 | SVGA3dSignedBox | dstBox |
| 80 | 24 | SVGA3dBox | clipBox |

#### SVGA3dCmdLogicOpsStretchBlt (100 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | src |
| 12 | 12 | SVGA3dSurfaceImageId | dst |
| 24 | 2 | uint16 | mode |
| 26 | 2 | uint16 | flags |
| 28 | 24 | SVGA3dBox | srcBox |
| 52 | 24 | SVGA3dSignedBox | dstBox |
| 76 | 24 | SVGA3dBox | clipBox |

#### SVGA3dCmdLogicOpsColorFill (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | dst |
| 12 | 4 | uint32 | color |
| 16 | 2 | SVGA3dLogicOp | logicOp |
| 18 | 2 | SVGA3dLogicOpRop3 | logicOpRop3 |

#### SVGA3dCmdLogicOpsAlphaBlend (104 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | src |
| 12 | 12 | SVGA3dSurfaceImageId | dst |
| 24 | 4 | uint32 | alphaVal |
| 28 | 4 | uint32 | flags |
| 32 | 24 | SVGA3dBox | srcBox |
| 56 | 24 | SVGA3dSignedBox | dstBox |
| 80 | 24 | SVGA3dBox | clipBox |

#### SVGA3dCmdLogicOpsClearTypeBlend (68 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | tmp |
| 12 | 12 | SVGA3dSurfaceImageId | dst |
| 24 | 12 | SVGA3dSurfaceImageId | gammaSurf |
| 36 | 12 | SVGA3dSurfaceImageId | alphaSurf |
| 48 | 4 | uint32 | gamma |
| 52 | 4 | uint32 | color |
| 56 | 4 | uint32 | color2 |
| 60 | 4 | int32 | alphaOffsetX |
| 64 | 4 | int32 | alphaOffsetY |

#### SVGA3dCmdDXCopyCOTableIntoMob (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGACOTableType | type |
| 8 | 4 | uint32 | mobid |

#### SVGA3dCmdUpdateGBScreenTarget_v2 (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | stid |
| 4 | 16 | SVGA3dRect | rect |
| 20 | 4 | SVGA3dFrameUpdateType | type |

#### SVGA3dCmdDefineGBSurface_v4 (56 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 8 | SVGA3dSurfaceAllFlags | surfaceFlags |
| 12 | 4 | SVGA3dSurfaceFormat | format |
| 16 | 4 | uint32 | numMipLevels |
| 20 | 4 | uint32 | multisampleCount |
| 24 | 4 | SVGA3dMSPattern | multisamplePattern |
| 28 | 4 | SVGA3dMSQualityLevel | qualityLevel |
| 32 | 4 | SVGA3dTextureFilter | autogenFilter |
| 36 | 12 | SVGA3dSize | size |
| 48 | 4 | uint32 | arraySize |
| 52 | 4 | uint32 | bufferByteStride |

#### SVGA3dCmdDXSetCSUAViews (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | startIndex |

#### SVGA3dCmdDXSetMinLOD (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | float | minLOD |

#### SVGA3dCmdDXDefineDepthStencilView_v2 (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dDepthStencilViewId | depthStencilViewId |
| 4 | 4 | SVGA3dSurfaceId | sid |
| 8 | 4 | SVGA3dSurfaceFormat | format |
| 12 | 4 | SVGA3dResourceType | resourceDimension |
| 16 | 4 | uint32 | mipSlice |
| 20 | 4 | uint32 | firstArraySlice |
| 24 | 4 | uint32 | arraySize |
| 28 | 1 | SVGA3DCreateDSViewFlags | flags |
| 29 | 1 | uint8 | pad0 |
| 30 | 2 | uint16 | pad1 |

#### SVGA3dCmdDXDefineStreamOutputWithMob (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dStreamOutputId | soid |
| 4 | 4 | uint32 | numOutputStreamEntries |
| 8 | 4 | uint32 | numOutputStreamStrides |
| 12 | 16 | uint32 | streamOutputStrideInBytes[4] |
| 28 | 4 | uint32 | rasterizedStream |

#### SVGA3dCmdDXSetShaderIface (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dShaderType | type |
| 4 | 4 | uint32 | numClassInstances |
| 8 | 4 | uint32 | index |
| 12 | 4 | uint32 | iface |
| 16 | 4 | SVGA3dIfaceData | data |

#### SVGA3dCmdDXBindStreamOutput (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dStreamOutputId | soid |
| 4 | 4 | uint32 | mobid |
| 8 | 4 | uint32 | offsetInBytes |
| 12 | 4 | uint32 | sizeInBytes |

#### SVGA3dCmdSurfaceStretchBltNonMSToMS (72 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | SVGA3dSurfaceImageId | src |
| 12 | 12 | SVGA3dSurfaceImageId | dest |
| 24 | 24 | SVGA3dBox | boxSrc |
| 48 | 24 | SVGA3dBox | boxDest |

#### SVGA3dCmdDXBindShaderIface (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | cid |
| 4 | 4 | SVGAMobId | mobid |
| 8 | 4 | uint32 | offsetInBytes |

#### SVGA3dCmdUpdateGBScreenTargetMove (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | stid |
| 4 | 16 | SVGA3dRect | rect |
| 20 | 4 | SVGA3dFrameUpdateType | type |
| 24 | 8 | SVGAUnsignedPoint | srcPoint |

#### SVGA3dCmdDXPredStagingCopy (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dstSid |
| 4 | 4 | SVGA3dSurfaceId | srcSid |
| 8 | 1 | uint8 | readback |
| 9 | 1 | uint8 | unsynchronized |
| 10 | 2 | uint8 | mustBeZero[2] |

#### SVGA3dCmdDXStagingCopy (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dstSid |
| 4 | 4 | SVGA3dSurfaceId | srcSid |
| 8 | 1 | uint8 | readback |
| 9 | 1 | uint8 | unsynchronized |
| 10 | 2 | uint8 | mustBeZero[2] |

#### SVGA3dCmdDXPredStagingCopyRegion (56 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dstSid |
| 4 | 4 | uint32 | dstSubResource |
| 8 | 4 | SVGA3dSurfaceId | srcSid |
| 12 | 4 | uint32 | srcSubResource |
| 16 | 36 | SVGA3dCopyBox | box |
| 52 | 1 | uint8 | readback |
| 53 | 1 | uint8 | unsynchronized |
| 54 | 2 | uint8 | mustBeZero[2] |

#### SVGA3dCmdDXSetVertexBuffers_v2 (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | startBuffer |

#### SVGA3dCmdDXSetIndexBuffer_v2 (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | SVGA3dSurfaceFormat | format |
| 8 | 4 | uint32 | offset |
| 12 | 4 | uint32 | sizeInBytes |

#### SVGA3dCmdDXSetVertexBuffersOffsetAndSize (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | startBuffer |

#### SVGA3dCmdDXSetIndexBufferOffsetAndSize (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceFormat | format |
| 4 | 4 | uint32 | offset |
| 8 | 4 | uint32 | sizeInBytes |

#### SVGA3dCmdDXDefineRasterizerState_v2 (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dRasterizerStateId | rasterizerId |
| 4 | 1 | uint8 | fillMode |
| 5 | 1 | SVGA3dCullMode | cullMode |
| 6 | 1 | uint8 | frontCounterClockwise |
| 7 | 1 | uint8 | provokingVertexLast |
| 8 | 4 | int32 | depthBias |
| 12 | 4 | float | depthBiasClamp |
| 16 | 4 | float | slopeScaledDepthBias |
| 20 | 1 | uint8 | depthClipEnable |
| 21 | 1 | uint8 | scissorEnable |
| 22 | 1 | SVGA3dMultisampleRastEnable | multisampleEnable |
| 23 | 1 | uint8 | antialiasedLineEnable |
| 24 | 4 | float | lineWidth |
| 28 | 1 | uint8 | lineStippleEnable |
| 29 | 1 | uint8 | lineStippleFactor |
| 30 | 2 | uint16 | lineStipplePattern |
| 32 | 4 | uint32 | forcedSampleCount |

#### SVGA3dCmdDXPredStagingConvertRegion (68 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dstSid |
| 4 | 4 | uint32 | dstSubResource |
| 8 | 24 | SVGA3dBox | destBox |
| 32 | 4 | SVGA3dSurfaceId | srcSid |
| 36 | 4 | uint32 | srcSubResource |
| 40 | 24 | SVGA3dBox | srcBox |
| 64 | 1 | uint8 | readback |
| 65 | 1 | uint8 | unsynchronized |
| 66 | 2 | uint8 | mustBeZero[2] |

#### SVGA3dCmdDXPredStagingConvert (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dstSid |
| 4 | 4 | SVGA3dSurfaceId | srcSid |
| 8 | 1 | uint8 | readback |
| 9 | 1 | uint8 | unsynchronized |
| 10 | 2 | uint8 | mustBeZero[2] |

#### SVGA3dCmdDXStagingBufferCopy (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | dest |
| 4 | 4 | SVGA3dSurfaceId | src |
| 8 | 4 | uint32 | destX |
| 12 | 4 | uint32 | srcX |
| 16 | 4 | uint32 | width |
| 20 | 1 | uint8 | readback |
| 21 | 1 | uint8 | unsynchronized |
| 22 | 2 | uint8 | mustBeZero[2] |

## 3. Structures used inside command bodies

#### SVGA3dCmdHeader (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | id |
| 4 | 4 | uint32 | size |

#### SVGA3dSurfaceImageId (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 4 | uint32 | face |
| 8 | 4 | uint32 | mipmap |

#### SVGA3dSize (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | width |
| 4 | 4 | uint32 | height |
| 8 | 4 | uint32 | depth |

#### SVGA3dBox (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | x |
| 4 | 4 | uint32 | y |
| 8 | 4 | uint32 | z |
| 12 | 4 | uint32 | w |
| 16 | 4 | uint32 | h |
| 20 | 4 | uint32 | d |

#### SVGA3dSignedBox (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | int32 | x |
| 4 | 4 | int32 | y |
| 8 | 4 | int32 | z |
| 12 | 4 | int32 | w |
| 16 | 4 | int32 | h |
| 20 | 4 | int32 | d |

#### SVGA3dCopyBox (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | x |
| 4 | 4 | uint32 | y |
| 8 | 4 | uint32 | z |
| 12 | 4 | uint32 | w |
| 16 | 4 | uint32 | h |
| 20 | 4 | uint32 | d |
| 24 | 4 | uint32 | srcx |
| 28 | 4 | uint32 | srcy |
| 32 | 4 | uint32 | srcz |

#### SVGA3dCopyRect (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | x |
| 4 | 4 | uint32 | y |
| 8 | 4 | uint32 | w |
| 12 | 4 | uint32 | h |
| 16 | 4 | uint32 | srcx |
| 20 | 4 | uint32 | srcy |

#### SVGA3dRect (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | x |
| 4 | 4 | uint32 | y |
| 8 | 4 | uint32 | w |
| 12 | 4 | uint32 | h |

#### SVGA3dPoint (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | x |
| 4 | 4 | uint32 | y |
| 8 | 4 | uint32 | z |

#### SVGA3dSurfaceFace (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | numMipLevels |

#### SVGA3dCmdSurfaceDMASuffix (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | suffixSize |
| 4 | 4 | uint32 | maximumOffset |
| 8 | 4 | SVGA3dSurfaceDMAFlags | flags |

#### SVGA3dSurfaceDMAFlags (4 bytes)

| Offset | Size | Type | Field | Bits |
|---|---|---|---|---|
| 0 |  | uint32 | discard | 0 |
| 0 |  | uint32 | unsynchronized | 1 |
| 0 |  | uint32 | reserved | 31..2 |

#### SVGA3dRenderState (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dRenderStateName | state |
| 4 | 4 | union | (anonymous) (union) |
| 4 | 4 | uint32 | uintValue |
| 4 | 4 | float | floatValue |

#### SVGA3dTextureState (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | stage |
| 4 | 4 | SVGA3dTextureStateName | name |
| 8 | 4 | union | (anonymous) (union) |
| 8 | 4 | uint32 | value |
| 8 | 4 | float | floatValue |

#### SVGA3dArray (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | surfaceId |
| 4 | 4 | uint32 | offset |
| 8 | 4 | uint32 | stride |

#### SVGA3dArrayRangeHint (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | first |
| 4 | 4 | uint32 | last |

#### SVGA3dVertexArrayIdentity (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dDeclType | type |
| 4 | 4 | SVGA3dDeclMethod | method |
| 8 | 4 | SVGA3dDeclUsage | usage |
| 12 | 4 | uint32 | usageIndex |

#### SVGA3dVertexDecl (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 16 | SVGA3dVertexArrayIdentity | identity |
| 16 | 12 | SVGA3dArray | array |
| 28 | 8 | SVGA3dArrayRangeHint | rangeHint |

#### SVGA3dPrimitiveRange (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dPrimitiveType | primType |
| 4 | 4 | uint32 | primitiveCount |
| 8 | 12 | SVGA3dArray | indexArray |
| 20 | 4 | uint32 | indexWidth |
| 24 | 4 | int32 | indexBias |

#### SVGA3dVertexElement (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 2 | uint16 | streamOffset |
| 2 | 1 | uint8 | stream |
| 3 | 1 | uint8 | type |
| 4 | 1 | uint8 | method |
| 5 | 1 | uint8 | usage |
| 6 | 1 | uint8 | usageIndex |
| 7 | 1 | uint8 | padding |

#### SVGA3dVertexStream (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | sid |
| 4 | 4 | uint32 | stride |
| 8 | 4 | uint32 | offset |

#### SVGA3dZRange (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | float | min |
| 4 | 4 | float | max |

#### SVGA3dMaterial (68 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 16 | float | diffuse[4] |
| 16 | 16 | float | ambient[4] |
| 32 | 16 | float | specular[4] |
| 48 | 16 | float | emissive[4] |
| 64 | 4 | float | shininess |

#### SVGA3dLightData (116 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dLightType | type |
| 4 | 4 | SVGA3dBool | inWorldSpace |
| 8 | 16 | float | diffuse[4] |
| 24 | 16 | float | specular[4] |
| 40 | 16 | float | ambient[4] |
| 56 | 16 | float | position[4] |
| 72 | 16 | float | direction[4] |
| 88 | 4 | float | range |
| 92 | 4 | float | falloff |
| 96 | 4 | float | attenuation0 |
| 100 | 4 | float | attenuation1 |
| 104 | 4 | float | attenuation2 |
| 108 | 4 | float | theta |
| 112 | 4 | float | phi |

#### SVGA3dQueryResult (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | totalSize |
| 4 | 4 | SVGA3dQueryState | state |
| 8 | 4 | union | (anonymous) (union) |
| 8 | 4 | uint32 | result32 |
| 8 | 4 | uint32 | queryCookie |

#### SVGA3dShaderConstFloat (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 16 | float | value[4] |

#### SVGA3dVertexBuffer (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | uint32 | stride |
| 8 | 4 | uint32 | offset |

#### SVGA3dVertexBuffer_v2 (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | uint32 | stride |
| 8 | 4 | uint32 | offset |
| 12 | 4 | uint32 | sizeInBytes |

#### SVGA3dVertexBufferOffsetAndSize (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | stride |
| 4 | 4 | uint32 | offset |
| 8 | 4 | uint32 | sizeInBytes |

#### SVGA3dSoTarget (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGA3dSurfaceId | sid |
| 4 | 4 | uint32 | offset |
| 8 | 4 | uint32 | sizeInBytes |

#### SVGA3dViewport (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | float | x |
| 4 | 4 | float | y |
| 8 | 4 | float | width |
| 12 | 4 | float | height |
| 16 | 4 | float | minDepth |
| 20 | 4 | float | maxDepth |

#### SVGA3dInputElementDesc (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | inputSlot |
| 4 | 4 | uint32 | alignedByteOffset |
| 8 | 4 | SVGA3dSurfaceFormat | format |
| 12 | 4 | SVGA3dInputClassification | inputSlotClass |
| 16 | 4 | uint32 | instanceDataStepRate |
| 20 | 4 | uint32 | inputRegister |

#### SVGA3dShaderResourceViewDesc (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 16 | union | (anonymous) (union) |
| 0 | 16 | struct | buffer (struct) |
| 0 | 4 | uint32 | buffer.firstElement |
| 4 | 4 | uint32 | buffer.numElements |
| 8 | 4 | uint32 | buffer.pad0 |
| 12 | 4 | uint32 | buffer.pad1 |
| 0 | 16 | struct | tex (struct) |
| 0 | 4 | uint32 | tex.mostDetailedMip |
| 4 | 4 | uint32 | tex.firstArraySlice |
| 8 | 4 | uint32 | tex.mipLevels |
| 12 | 4 | uint32 | tex.arraySize |
| 0 | 16 | struct | bufferex (struct) |
| 0 | 4 | uint32 | bufferex.firstElement |
| 4 | 4 | uint32 | bufferex.numElements |
| 8 | 4 | SVGA3dBufferExFlags | bufferex.flags |
| 12 | 4 | uint32 | bufferex.pad0 |

#### SVGA3dRenderTargetViewDesc (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 12 | union | (anonymous) (union) |
| 0 | 12 | struct | buffer (struct) |
| 0 | 4 | uint32 | buffer.firstElement |
| 4 | 4 | uint32 | buffer.numElements |
| 8 | 4 | uint32 | buffer.padding0 |
| 0 | 12 | struct | tex (struct) |
| 0 | 4 | uint32 | tex.mipSlice |
| 4 | 4 | uint32 | tex.firstArraySlice |
| 8 | 4 | uint32 | tex.arraySize |
| 0 | 12 | struct | tex3D (struct) |
| 0 | 4 | uint32 | tex3D.mipSlice |
| 4 | 4 | uint32 | tex3D.firstW |
| 8 | 4 | uint32 | tex3D.wSize |

#### SVGA3dUAViewDesc (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 20 | union | (anonymous) (union) |
| 0 | 20 | struct | buffer (struct) |
| 0 | 4 | uint32 | buffer.firstElement |
| 4 | 4 | uint32 | buffer.numElements |
| 8 | 4 | SVGA3dUABufferFlags | buffer.flags |
| 12 | 4 | uint32 | buffer.padding0 |
| 16 | 4 | uint32 | buffer.padding1 |
| 0 | 20 | struct | tex (struct) |
| 0 | 4 | uint32 | tex.mipSlice |
| 4 | 4 | uint32 | tex.firstArraySlice |
| 8 | 4 | uint32 | tex.arraySize |
| 12 | 4 | uint32 | tex.padding0 |
| 16 | 4 | uint32 | tex.padding1 |
| 0 | 20 | struct | tex3D (struct) |
| 0 | 4 | uint32 | tex3D.mipSlice |
| 4 | 4 | uint32 | tex3D.firstW |
| 8 | 4 | uint32 | tex3D.wSize |
| 12 | 4 | uint32 | tex3D.padding0 |
| 16 | 4 | uint32 | tex3D.padding1 |

#### SVGA3dDXBlendStatePerRT (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 1 | uint8 | blendEnable |
| 1 | 1 | uint8 | srcBlend |
| 2 | 1 | uint8 | destBlend |
| 3 | 1 | uint8 | blendOp |
| 4 | 1 | uint8 | srcBlendAlpha |
| 5 | 1 | uint8 | destBlendAlpha |
| 6 | 1 | uint8 | blendOpAlpha |
| 7 | 1 | SVGA3dColorWriteEnable | renderTargetWriteMask |
| 8 | 1 | uint8 | logicOpEnable |
| 9 | 1 | uint8 | logicOp |
| 10 | 2 | uint16 | pad0 |

#### SVGA3dStreamOutputDeclarationEntry (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | outputSlot |
| 4 | 4 | uint32 | registerIndex |
| 8 | 1 | uint8 | registerMask |
| 9 | 1 | uint8 | pad0 |
| 10 | 2 | uint16 | pad1 |
| 12 | 4 | uint32 | stream |

#### SVGA3dIfaceData (4 bytes)

| Offset | Size | Type | Field | Bits |
|---|---|---|---|---|
| 0 | 4 | struct | (anonymous) (struct) |  |
| 0 |  | uint32 | cbOffset | 11..0 |
| 0 |  | uint32 | cbId | 15..12 |
| 0 |  | uint32 | baseSamp | 19..16 |
| 0 |  | uint32 | baseTex | 26..20 |
| 0 |  | uint32 | reserved | 31..27 |
| 0 | 4 | uint32 | value |  |

#### SVGA3dRGBAFloat (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 16 | struct | (anonymous) (struct) |
| 0 | 4 | float | r |
| 4 | 4 | float | g |
| 8 | 4 | float | b |
| 12 | 4 | float | a |
| 0 | 16 | float | value[4] |

#### SVGA3dRGBAUint32 (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 16 | struct | (anonymous) (struct) |
| 0 | 4 | uint32 | r |
| 4 | 4 | uint32 | g |
| 8 | 4 | uint32 | b |
| 12 | 4 | uint32 | a |
| 0 | 16 | uint32 | value[4] |

#### SVGAObjectRef (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGAOTableType | type |
| 4 | 4 | uint32 | id |

#### SVGACObjectRef (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | SVGACOTableType | type |
| 4 | 4 | uint32 | cid |
| 8 | 4 | uint32 | id |

#### SVGA3dFraction64 (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | uint32 | numerator |
| 4 | 4 | uint32 | denominator |
