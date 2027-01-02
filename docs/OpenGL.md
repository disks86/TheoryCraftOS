# OpenGL

TheoryCraftOS has one OpenGL implementation, in the kernel (`src/OpenGl`). Every program personality reaches the same code: a user-mode library only encodes GL commands into
a stream and hands it over. Windows programs use `opengl32.dll` (`src/Windows/opengl32`) with GLU beside it in `glu32.dll` (`src/Windows/glu32`); Linux programs use
`libEGL.so.1` (`src/Linux/libegl`, see [Linux: EGL and OpenGL ES](#linux-egl-and-opengl-es)), with the same client header, generated entry points and service.

```
program ── opengl32.dll ─────────── gdi32 D3DKMT calls ──┐
           GlEntries.inc (generated)  (CreateContextVirtual ClientHint OpenGL,
           + WGL (opengl32.c)         Escape, SubmitCommand, Present)├─ src/OpenGl/WindowsGl.cpp ── GlService ── GlApi ── webgl::GlContext ── webgl::IAccelerator (DxgAccelerator) ── Dxgkrnl adapter (GPU or CPU renderer)
program ── libEGL.so.1 ──────────── /dev/dxg TCOS_DXG_IOCTL_CALL ┘  (hooks + GL submitter)        (contexts,   (desktop GL,   (src/WebGl: objects, draws,   (DXBC, docs/OpenGLOnDxgkrnl.md)
           GlEntries.inc + EGL        (the same D3DKMT services)                                    surfaces)    fixed function, GLSL ES front end)
           (src/Linux/libegl)         (src/Process/DxgDevice.h)                                               OpenGL ES)
```

## The pieces

| File | What it is |
| --- | --- |
| `src/OpenGl/khronos/gl.xml` | Khronos' registry (Apache 2.0), the source of every command signature and enum. |
| `scripts/gen-opengl.py` | Generates `src/OpenGl/generated/*`: the `GlApi` declarations, the stream decoder, opcodes and flags, enums, the client entry points and the `wglGetProcAddress` table, and the families of `glVertex3fv`-style commands. Run it after adding a `GlApi::gl*` method; `--report [-v]` prints coverage per GL version. |
| `src/OpenGl/GlStream.hpp` | The wire format: header word (opcode, length), arguments in words, fixed-size arrays inline. Commands with results or that read program memory are sent at once - but for the values of uniforms (`glUniform*v`, `glUniformMatrix*v`, `glProgramUniform*v`), which the library copies when the command is called (`gl_stream_keep`, 1 MiB a submission; the data of `glBufferData` / `glBufferSubData` and the list of `glDrawBuffers` too) so that it can wait like the others: a program sets several before every draw, and a kernel call each was most of the calls it made; the rest batch in the thread's buffer. |
| `src/OpenGl/GlClient.h` | The user-mode side (C): GL types and the command buffer the generated entries write. |
| `src/OpenGl/GlApi*.cpp` | One context. `GlApiCore` (decoding, display lists, client memory), `GlApiFixed` (matrices, lights, materials, fog, texture environments, enables), `GlApiImmediate` (`glBegin`/`glEnd`), `GlApiDraw` (client arrays, quads/polygons, draws), `GlApiBuffer` (buffers, mapping, VAOs, FBOs, per-buffer state), `GlApiTexture`, `GlApiPixels` (pixel transfer, `glDrawPixels`, `glBitmap`, `glCopyPixels`, accumulation), `GlApiProgram`, `GlApiGet`, `GlApiMisc` (raster position, evaluators, attribute stacks, selection/feedback, queries, sync). |
| `src/OpenGl/FixedFunction.cpp` | The fixed-function pipeline as generated GLSL ES programs, one per state key (lights, texture environments and combiners, texgen, fog, clip planes, two-sided lighting, point attenuation, colour sum), cached per context. |
| `src/OpenGl/GlslDesktop.cpp` | Desktop GLSL 1.10–3.30 to the GLSL ES dialects the front end compiles, compatibility built-ins (`gl_Vertex`, `gl_ModelViewProjectionMatrix`, `gl_TexCoord[]`, `ftransform()` ...) as declared variables the context fills. |
| `src/OpenGl/GlSurface.*` | A window or bitmap drawable: front/back colour, depth/stencil, accumulation. |
| `src/OpenGl/GlService.*` | All processes' contexts, share groups and surfaces; per-process lock; cleaned up at process exit. It is the kernel side of the D3DKMT OpenGL escape and submission path. |
| `src/OpenGl/WindowsGl.cpp` | Connects `GlService` to win32k's D3DKMT services and dxgkrnl: the ClientHint OpenGL context hooks, the GL escapes and presents, and the GL submitter the dxg-worker calls for queued streams. |
| `src/OpenGl/GlTransport.h` | The shared wire layout of the GL transport: `TcosGlCreateData`, the GL escape operations and structures, and the fixed offsets of `D3DKMTSubmitCommand` and `D3DKMTPresent` for an OpenGL context (`opengl32.dll` and `libEGL` include it). |
| `src/Windows/opengl32/opengl32.c` | WGL: contexts, `wglMakeCurrent` (windows and memory DCs), swaps and presenting, `wglShareLists`, `wglCopyContext` (the glPushAttrib state groups, copied in the kernel through `TCOS_GL_OP_COPY_CONTEXT`; the groups include the list base, the texture matrix stacks, evaluator maps and sample coverage), `wglGetProcAddress`, `WGL_ARB_create_context(_profile)`, `WGL_ARB_pixel_format`, `WGL_ARB_extensions_string`, `WGL_ARB_make_current_read`, `WGL_EXT_swap_control`, font bitmaps, and `wglUseFontOutlinesA`/`W` (display lists from the glyph outlines of `GetGlyphOutline` GGO_NATIVE: quadratic and cubic curves subdivided within the chordal deviation; line loops or a non-zero-winding scanline tessellation of front, back and side polygons with extrusion and normals, in em-normalised units, each list advancing the modelview matrix by the cell increment). `glDebugEntry` answers 0 as on Windows. gdi32's `SwapBuffers` calls `wglSwapBuffers` when opengl32 is loaded. |
| `src/Windows/glu32/glu32.c`, `image.inc`, `quadric.inc`, `tess.inc`, `nurbs.inc` | GLU over `opengl32.dll`: error strings (`gluErrorString`, `gluErrorUnicodeStringEXT`) and `gluGetString`; `gluOrtho2D`, `gluPerspective`, `gluLookAt`, `gluPickMatrix`, `gluProject`, `gluUnProject`; `gluScaleImage` and `gluBuild1DMipmaps`/`gluBuild2DMipmaps` with pixel storage modes, common GL formats/types and area filtering; quadric state, callbacks and `gluSphere`/`gluDisk`/`gluPartialDisk`/`gluCylinder`; the polygon tessellator (all winding rules, boundary-only output, holes, intersections with combine callbacks, edge flags and the GLU 1.0 polygon calls); the NURBS renderer (rational B-spline curves and surfaces, trimming curves and PWL trims, sampling methods, outline modes, culling and the GLU 1.3 tessellator callbacks). |

The engine (`src/WebGl/GlContext`) gained, for desktop GL only (WebGL behaviour is unchanged): shared object tables (rebindable for `wglShareLists`), default framebuffer images
owned by a surface, `DesktopState` (optional primitive restart, polygon modes with edge flags, line and polygon stipple, alpha test, logic op, per-draw-buffer blend and masks,
base vertex/instance, flat-shaded ranges, clip distances, depth clamp, a primitive sink for selection/feedback), 1D/rectangle/1D-array/cube-array/buffer/multisample texture targets,
more internal formats (luminance/intensity sizes, 16-bit, sRGB luminance), double/fixed vertex types, BGRA vertex colours and 32 attribute slots.

Presenting: a swap copies the front buffer (rows flipped) under the GL lock and then, outside it, puts it in the window through win32k when the window is a desktop frame; otherwise
opengl32.dll reads it back and draws it with `SetDIBitsToDevice` (also how memory-DC drawing reaches its bitmap). Single-buffered drawables show on `glFlush`/`glFinish`.

What it reports: `GL_VERSION` up to "3.3.0 Compatibility Profile" (with the matching `GL_SHADING_LANGUAGE_VERSION`, down to 2.1 / GLSL 1.20), core profiles up to 3.3 with
`wglCreateContextAttribsARB`, and limits (`GL_MAX_TEXTURE_IMAGE_UNITS`, `GL_MAX_VERTEX_ATTRIBS`, `GL_MAX_VARYING_COMPONENTS`, uniform sizes, sample counts, texture size,
draw buffers) that follow the installed adapter's `AdapterCaps` and `DeviceFeature` bits (`DxgAccelerator::adapter_caps`; the CPU renderer reports its full GL 3.3
capabilities). `GL_EXTENSIONS` lists an extension only when all its commands and state run on that adapter: fixed-function and buffer extensions on every adapter,
capability-dependent ones (tessellation, instancing, texture buffers, layered textures, float/sRGB/integer formats, occlusion queries, uniform storage, ...) only with
the feature they need. Every extension has all its commands (the generator checks; extensions it can only half cover lose their vendor-suffixed names so programs never
find half an extension).

Texture units: 16 for every stage (`GL_MAX_TEXTURE_IMAGE_UNITS`, vertex and combined alike), all a program's. `glDrawPixels` borrows the last two for its
own quad and puts back what they held. The GL 3.0-3.2 commands a 3.3 renderer looks up by name are all there: `glBindFragDataLocation` (a shader's
`layout(location)` first, then the bound colour, then the lowest free colours for the rest), the integer texture-parameter and vertex-attribute queries,
conditional rendering (the draws and clears between glBeginConditionalRender and glEndConditionalRender are discarded while the occlusion query's result is 0
or false), `glSampleMaski` / `glGetMultisamplefv` (four samples a pixel, at (0.25, 0.25), (0.75, 0.25), (0.25, 0.75) and (0.75, 0.75); one at the centre for a single-sample framebuffer),
`glTexImage2D/3DMultisample` and `glRenderbufferStorageMultisample` (up to `GL_MAX_SAMPLES` 4 samples a pixel, kept as a 2 x 2 supersampled image: per-sample coverage, resolve by averaging, `texelFetch` of a sample), `glTexBuffer` and GLSL `sampler2DMS`/`sampler2DMSArray`, `samplerBuffer`
(read by `texelFetch` and `textureSize`) and `GL_ARB_fragment_layer_viewport` (a fragment shader reads `gl_Layer` and `gl_ViewportIndex`, passed from the geometry shader).
Compressed images stay as their blocks and `glGetCompressedTexImage` returns them (to client memory or a pixel pack buffer). Unigine Heaven's GL renderer looks up all of these.

## Submissions and the dxg-worker

An OpenGL context is a virtual `dxgk` context with client hint OpenGL on a `dxgk::Kernel` adapter and device (`src/Kernel/Dxgkrnl`), so the GPU scheduler sees
and charges its work like any Direct3D or Vulkan entity. A program's queued command streams run on the dxg-worker (`Adapter::pump_one`), so the program's thread
works out its next commands while the last ones are drawn.

- **What is handed over.** A stream nothing waits for - the library's buffer is full, the context changes, a swap follows - is sent with `D3DKMTSubmitCommand`:
  the kernel copies its words and the values the library kept for it (`gl_stream_keep`; the kept base and length are fields of the submission), queues the
  copy on the context and returns. The scheduler's worker takes it as one GL submission and calls the submitter (`GlService::execute_handle`) under the
  process's lock in `GlService`, with a memory that is the kept values and nothing else (`KeptMemory`): it never reads the program's address space. When the
  context's queue is full the service refuses the submission and the library runs the stream itself, after the ones already queued (`gl_work_counts().queue_full`).
- **What waits.** Every other operation - a stream with a result or one that reads or writes the program's memory, a swap, making a context current, sharing
  lists - is a `D3DKMTEscape` of the GL op range (`src/OpenGl/GlTransport.h`) or `D3DKMTPresent`, handled by `src/OpenGl/WindowsGl.cpp`. It first runs the
  queued GL submissions of the process (the kernel's queues are pumped), so a program's commands run in the order it gave them and a result is the result of
  everything before it.
- **Which draws wait in the stream.** A draw is sent at once when it may read the program's memory - an array set from a pointer with no array buffer bound,
  indices with no element array buffer - and waits in the stream when it does not. The library follows the bindings that decide it for each context
  (`GlTrack`, `GlClient.h`: `GL_ARRAY_BUFFER`, the bound vertex array object and each object's element array buffer; `scripts/gen-opengl.py` `FOLLOWED`,
  `WAITING_DRAWS`). It errs to the slow side only: once a context has set an array from the program's memory every draw of it is sent at once from then on,
  and once something happened the library does not follow (`glPopClientAttrib`, a persistent buffer mapping, feedback and selection buffers, more than 512
  vertex array objects) every stream of the context is waited for.
- **What the library answers itself.** A call the program waits for stalls it until the worker has caught up, so the frequent ones do not go to the
  kernel at all (`GlClient.h`, `GlTrack`; hooks in `scripts/gen-opengl.py` `FOLLOWED` / `ANSWERED`):
  - `glGetIntegerv` of the framebuffer bindings (and of `GL_ARRAY_BUFFER_BINDING` outside a core profile), from the binds the library saw. `glBindFramebuffer` of a
    name `glGenFramebuffers` did not give fails and leaves the binding, in every profile, as on Windows (`glBindFramebufferEXT` makes the object
    instead): the library remembers the names made.
  - `glCheckFramebufferStatus`: remembered for each set-up of a framebuffer object (attachments, draw buffers, read buffer: followed exactly) while no
    command ran that is not known to leave images and framebuffer objects alone (`STATUS_KEEPERS`; every other command renews `GlTrack.epoch`). A
    framebuffer command the library does not follow turns this off for the context, and so does sharing objects with another context.
    A command that gives a texture new images (`glTexImage*`, `glCompressedTexImage*`, `glCopyTexImage*`, `glTexStorage*`, `glGenerateMipmap`:
    `TEXTURE_DEFINERS`) forgets only the statuses of framebuffer objects that texture is attached to: the library follows the active unit and the texture
    bound to each target of the first 32 units (`gl_track_bind_texture`, as OpenGL takes a bind: not a name first bound as another kind of texture, in a
    core profile not a name `glGenTextures` did not give). Where it does not know the texture (a unit past those, `glBindTextureUnit` and the like) every
    status goes, as before. A program that uploads one texture every few frames no longer asks the kernel for every status in the frame after.
  - `glMapBufferRange` / `glMapBuffer` for writing only (no read, persistent, coherent or explicit-flush bit) of the buffer bound to `GL_ARRAY_BUFFER` or
    `GL_ELEMENT_ARRAY_BUFFER`: a pointer into the library's own copy of the buffer (fetched once; kept right by sending `glBufferSubData` into it too and
    by dropping it on everything else that writes the buffer), and `glUnmapBuffer` queues the mapped range as a `glBufferSubData`. Not for a buffer ever
    bound to a target OpenGL writes by itself, nor in a context that shares its objects. `glBufferData` makes the copy anew from the size and the bytes
    it is given (a program that gives a buffer new storage every frame before mapping it), so the mapping after it asks the kernel nothing - where the
    call cannot fail: a usage OpenGL has, and not a buffer whose storage `glBufferStorage` fixed.
  - `glBufferData`, `glBufferSubData` and `glDrawBuffers` wait in the stream with a copy of their data, like the uniform arrays.
  Unigine Heaven went from about 120 waited-for calls a frame to 13, and then to its own `glGetError` once a frame and a texture upload every few frames.
- **Counts.** At the end of an autorun the kernel logs `autorun: opengl streams run by the worker N, by the programs' own calls M (K for a full queue)`.
- Linux programs (`libEGL.so.1`) hand streams over through the same `D3DKMTSubmitCommand` path; the library follows no bindings (`gl_track_current` is null), so every draw is handed over.

## Tests

- `tests/run_host_tests.sh OpenGlTest`: the generated client entries drive the real stream into `GlApi` (ASan+UBSan): immediate mode, quads/polygons, polygon modes, culling,
  alpha test, logic op, depth/blend, lighting, colour material, fog, textures and environments, client and buffer arrays, mapping, interleaved arrays, display lists (with copied
  client data and padded bitmaps), pixel paths and accumulation, attribute stacks, `glGet`, selection, feedback, ES and desktop GLSL programs, FBOs, evaluators, the core profile,
  share-group moves, the service, random and truncated streams.
- In the OS: `tests/windows/opengltest.c` (pixel formats, contexts, fixed function, textures, lists, VBOs and shaders through `wglGetProcAddress`, font bitmaps,
  outline font lists and their argument checks, `wglCopyContext`, shared contexts, a 3.3 core context, swaps) and Wine's `opengl32` test (`tests/windows/wine/opengl32`, 4111 checks, 299 failing when written).
  Build the program into `build/winetests/opengl32_own.exe` (`x86_64-w64-mingw32-gcc -O1 -o build/winetests/opengl32_own.exe tests/windows/opengltest.c -lopengl32 -lgdi32 -luser32`)
  and run `scripts/winetest.sh opengl32 own opengl` from a short path (a symlink to the checkout, with `build` a symlink to a build directory configured from it).
- piglit's `.shader_test` files (`PiglitShaderTest`, fetched by `tests/fetch_piglit.sh`; run it from the checkout so it finds `tests/data/piglit/shader_test.xfail`).
  `--accel-survey` counts the draws the 3D hardware would take (the CPU still draws). `--accel-machine` draws on the reference device of `tests/TgsiAccel.hpp`:
  the translated TGSI run by `tests/TgsiMachine.hpp`, so a test that passes on the CPU and not there ("differs from the CPU") is a translation bug. It is slow
  (the machine reads the shader text for every pixel), so use `--filter`.

## Linux: EGL and OpenGL ES

`src/Linux/libegl/libegl.c` is EGL 1.5 for glibc programs, built by `src/Linux/libegl/build.sh` against the development machine's glibc and libwayland-client
(x86-64 only for now). It is installed in the Linux tree as `/usr/lib/libEGL.so.1`; `libGLESv2.so.2`, `libGL.so.1` and `libOpenGL.so.0` are empty libraries that
need it, so a program linked against Mesa's (glvnd's) libraries, or one that opens them with `dlopen` and looks commands up with `dlsym` (libepoxy: GTK), reaches
the one copy of the state in `libEGL.so.1`.

- **Transport.** The library uses `/dev/dxg`'s `TCOS_DXG_IOCTL_CALL` to reach the D3DKMT services (`src/Process/DxgDevice.h`): `EnumAdapters2` and
  `CreateDevice` for the display's adapter, `CreateContextVirtual` with client hint OpenGL (`TcosGlCreateData`), `Escape` for the GL operations, `SubmitCommand`
  for queued streams, `Present` for swaps and `DestroyContext` for context deletion (`src/OpenGl/GlTransport.h`). For a Linux process, memory handed to the program
  (strings, mapped buffers) comes from its mmap area (`linuxabi::map_user_memory`) and the kernel never shows a window: Present's result is 0 and the library
  reads the picture itself. `DESTROY_SURFACE` and `SURFACE_BUFFER` are GL escape operations: `SURFACE_BUFFER` gives a window surface's front or back colour
  allocation on the GPU device (with the swap fence, size and format). The default framebuffer's images are named device allocations (`IAccelerator` surface
  targets); a Linux client exports the front allocation as a dmabuf with `TCOS_DXG_IOCTL_EXPORT` on `/dev/dxg` (the fence can be exported with
  `TCOS_DXG_IOCTL_EXPORT_SYNC`), so the compositor draws the same image the GL context drew into, with no CPU copy.
- **OpenGL ES.** A context made with the ES flag (8) reports `OpenGL ES 3.0` / `OpenGL ES GLSL ES 3.00`, 3.0 for `GL_MAJOR_VERSION`/`GL_MINOR_VERSION` and a list of
  `GL_OES_*`/`GL_EXT_*` extensions; its shaders are always GLSL ES (one without `#version` is 1.00, not desktop 1.10). Otherwise it is the compatibility context, which
  allows what ES allows (client arrays with the default vertex array). ES 2.0 and 3.0 are given (a 3.0 context for both), not 1.x or 3.1+.
- **Desktop OpenGL** through EGL (`EGL_OPENGL_API`): up to 3.3, core (the default from 3.2, as EGL says) or compatibility.
- **Displays.** Wayland (`EGL_KHR_platform_wayland`, `EGL_EXT_platform_wayland`, and `eglGetDisplay` of a `wl_display`, recognised by its interface pointer as Mesa
  does), GBM (`EGL_KHR_platform_gbm`, `EGL_MESA_platform_gbm`, and `eglGetDisplay` of a `gbm_device` of our `libgbm.so.1`) and surfaceless (`EGL_MESA_platform_surfaceless`, and `EGL_DEFAULT_DISPLAY`): pbuffers and contexts without a surface (`EGL_KHR_surfaceless_context`). Six
  configs: RGBA8 or RGB8 (`'AR24'` / `'XR24'` as the native visual), with depth 24 + stencil 8, depth 24, or neither, each for windows and pbuffers and every API.
  An `eglChooseConfig` that does not name a renderable type matches every config (EGL's default, ES 1.x, would match none).
- **Window surfaces** are `wl_egl_window`s (libwayland-egl): the library takes `driver_private` and the resize and destroy callbacks. `eglSwapBuffers` swaps the
  kernel's images and puts the new front image into a buffer that it attaches, damages (`damage_buffer` from version 4; the rectangles of `EGL_KHR/EXT_swap_buffers_with_damage` flipped to the buffer's rows) and commits it. With
  a swap interval of 1 (the default) a swap first waits for the frame callback of the one before; 0 does not wait. Each window surface keeps up to three buffers and
  its own event queue and wrappers of the `wl_surface` and `wl_shm`, so the program's queues never see its events and two threads swapping two windows never share
  one. `wl_egl_window_resize` takes effect at once when the surface is current on the calling thread (the kernel's images are remade), else at the next swap; its
  `dx`/`dy` move the next buffer (`wl_surface.offset` from version 5).
  - *GPU buffers* when the compositor has `zwp_linux_dmabuf_v1` (version 2 or 3 is bound): a swap flips the GL surface's front and back device allocations and
    exports the front allocation as a dmabuf (`TCOS_DXG_IOCTL_EXPORT`), made a `wl_buffer` with `create_immed` (`'AR24'` or `'XR24'`, linear, one plane at offset
    0); the compositor draws that image in place (on virgl, on the GPU). No pixels pass through the program. When the surface has no device allocation or the
    export fails, the surface goes over to `wl_shm`.
  - *`wl_shm` buffers* otherwise, or with `TCOS_EGL_SHM=1` in the environment: the front image (top row first, B G R A) is read straight into the buffer
    (`ARGB8888`, or `XRGB8888` for a config without alpha; one copy through the program, and the compositor's).
  - `EGL_EXT_present_opaque` (`EGL_PRESENT_OPAQUE_EXT` as a window surface attribute, queried back by `eglQuerySurface`; `EGL_FALSE` on pbuffers): an opaque
    surface gets `XRGB8888` buffers and dmabufs (its alpha is ignored by the compositor), and `eglCopyBuffers` answers `EGL_BAD_ACCESS` as the extension says.
  - `EGL_EXT_buffer_age` (`EGL_BUFFER_AGE_EXT`): the kernel's swap exchanges the front and back images, so a window's back buffer after a swap holds the frame
    before it: the age is 1 after the first swap and 0 before it (and on a pbuffer).
- **GBM window surfaces** are `gbm_surface`s: one EGL surface each, of the `gbm_surface`'s fixed size. A swap exports the GL front allocation as a dmabuf and
  imports it into a buffer of the surface that nobody holds (`tcos_gbm_surface_take_fd`, `src/Linux/libgbm/tcos_gbm.h`: the private functions libEGL uses), which
  `gbm_surface_lock_front_buffer` then gives the program; when there is no device allocation the front pixels are read back into a plain surface buffer. With all
  three buffers held (locked, or queued and not yet locked) the swap is `EGL_BAD_ALLOC`; locking the newest frame lets go of older queued ones.
- **Images** (`EGL_KHR_image_base`, `EGL_EXT_image_dma_buf_import`, `EGL_EXT_image_dma_buf_import_modifiers`, `EGL_MESA_image_dma_buf_export`, `GL_OES_EGL_image`). `eglCreateImage(KHR)` takes
  `EGL_LINUX_DMA_BUF_EXT` with one plane: `'AR24'`, `'XR24'`, `'AB24'` or `'XB24'`, linear (or no modifier), a pitch of at least the width's bytes, the plane inside
  the descriptor's bytes (checked with `lseek`), no context. The image holds a duplicate of the descriptor. `glEGLImageTargetTexture2DOES` maps it (between
  `DMA_BUF_IOCTL_SYNC` start and end), converts it to RGBA and gives it to the bound 2D texture with `glTexImage2D`: a copy made at that call, so later changes of
  the image are not seen until it is called again. An unknown image is `GL_INVALID_OPERATION`. `eglQueryDmaBufFormatsEXT` lists the four formats,
  `eglQueryDmaBufModifiersEXT` the linear layout only. `eglExportDMABUFImageQueryMESA` and `eglExportDMABUFImageMESA` give an image's format, one plane (linear
  modifier), stride, offset and a duplicate of its descriptor (`EGL_BAD_PARAMETER` for an image that is not this display's).
- **Objects.** Handles are pointers checked against their display's lists, so a stale or made-up one is an EGL error. A context or surface destroyed while current
  goes when it is released (EGL's "marked for deletion"); `eglTerminate` marks everything. A context current on another thread is `EGL_BAD_ACCESS` (the kernel's
  `STATUS_RESOURCE_IN_USE`). Each thread's command buffer is allocated on first use (only a pointer is in thread-local storage, as a library opened with `dlopen`
  must keep it small) and goes, with what it had current, when the thread ends.
- **Fences** (EGL 1.5, `EGL_KHR_fence_sync`): every command has run when the call that sent it returns, so a fence is signalled when it is made.
- **libgbm.** `src/Linux/libgbm/libgbm.c` (`/usr/lib/libgbm.so.1`, built by its `build.sh`, which libEGL's runs first; the same ABI as Mesa's `gbm.h`) is the
  Generic Buffer Manager over the Direct3D layer: `gbm_create_device` on a descriptor of `/dev/dxg` (other descriptors fail: the system has no `/dev/dri`) makes a
  D3DKMT device on the first adapter. A buffer object is a shareable allocation (texture, render target) exported once as a dmabuf
  (`TCOS_DXG_IOCTL_EXPORT`), in `ARGB8888`, `XRGB8888`, `ABGR8888` or `XBGR8888` (also the old `GBM_BO_FORMAT_*` numbers), linear, one plane, up to 4096 x 4096.
  `gbm_bo_get_fd` duplicates the dmabuf, `gbm_bo_get_handle` is the allocation handle, `gbm_bo_import` takes a dmabuf of `/dev/dxg` (`GBM_BO_IMPORT_FD`, or
  `_FD_MODIFIER` with one plane at offset 0) whose size, format (an alpha channel the format ignores is fine) and stride must be the image's. `gbm_bo_map` maps the
  dmabuf (the kernel's CPU copy of the image) between `DMA_BUF_IOCTL_SYNC` start and end, so CPU writes reach the image at `gbm_bo_unmap`; `gbm_bo_write` is a map,
  a copy and an unmap. No cursors, protected memory, tiled modifiers, YUV or several planes, and no `wl_buffer` or `EGLImage` imports.
- **Test.** `tests/linux_egl_wayland_emulated.sh` runs `tests/linux/eglwayland.c` (86 checks: strings, configs and their order, ES 2.0/3.0 yes and 1.x/3.1 no, a
  window surface on a decorated xdg-shell toplevel, GLSL ES 1.00 and 3.00 programs read back, swaps with interval 1 and 0 and with damage, a resize, a fence, a pbuffer
  with a shared context, a second thread refused the busy context and drawing with its own, `dlopen`/`dlsym` of `libGLESv2.so.2` and `libGL.so.1`, a desktop 3.3 core
  context, `eglGetProcAddress`) on the kernel's CPU emulator with the compositor and the kernel's GL (`-DTCOS_EMU_GL`); the window must reach the stand-in desktop with
  the last frame's colour, and its frames must have been GPU buffers the desktop drew in place. It runs it again with `TCOS_EGL_SHM=1` (`wl_shm` buffers, none
  GPU), then `tests/linux/eglgbm.c` (91 checks: the GBM device and buffer objects - formats, modifiers, mapping, `gbm_bo_write`, imports and their checks, user data -
  EGL on a `gbm_surface` with the frame's colour read through `gbm_bo_map` and the swap that has no free buffer, and dmabuf EGL images of a picture the CPU wrote and
  of one the GPU drew, read back through a framebuffer object, with the attribute checks). `tests/run_host_tests.sh OpenGlTest` covers ES contexts and surface destruction in the service. On the real kernel in QEMU (the program
  as the autorun, with `hold` as its argument to keep the window four seconds) it passed its 86 checks with standard VGA (the CPU renderer) and on virgl (its draws
  on the GPU), and the framed window showed the last frame. (It needed `clock_nanosleep`, Linux system call 230, which glibc's `nanosleep` makes: added.) With the
  GPU buffers, the same: 86 on VGA (the desktop drew the window's 19 GPU buffers from their CPU view, the VGA path) and on virgl (19 drawn in place, none from
  the CPU), and `eglgbm` passed its 91 on both.
- **Not done.** No GLX (X11 programs), images of anything but dmabufs (textures, renderbuffers:
  `EGL_KHR_gl_texture_2D_image`), `GL_OES_EGL_image_external` (`samplerExternalOES`), YUV or multi-plane images, sRGB window
  surfaces, multisampled configs, OpenGL ES 1.x or 3.1+, a read surface other than the draw surface (the context reads where it draws), or binding pbuffers to
  textures. The kernel's GL does not draw into a GPU buffer itself: its frame is read from its own images and copied into the buffer's image by the CPU (one copy
  in the kernel, none through the program; on virgl a read back from the GPU and an upload). An EGL image is a copy made when it is bound to a texture, not
  the texture's memory. Only x86-64 (the development machine has no other C library), and not yet tried with GTK, Qt or a KMS program inside the OS.

## The 3D hardware

OpenGL draws go through the kernel Direct3D layer (`docs/OpenGLOnDxgkrnl.md`): `main.cpp` installs `graphics::DxgAccelerator`
(`src/Graphics/Graphics3D/DxgAccelerator.cpp`) on a Dxgkrnl adapter - the display GPU's adapter when it has one, else the first adapter. Every draw, clear, copy and
query is recorded into a `dxgk::CommandWriter` stream and run on a Dxgkrnl context of that adapter, on the GPU's device or on the CPU-renderer device. GLSL is translated
to TGSI once (`GlAccel.cpp`, `TgsiTranslator.cpp`) and the TGSI text to DXBC (`DxbcTranslator.cpp`); Dxgkrnl turns the DXBC into the form each device takes (virgl's
TGSI, Venus's SPIR-V, Direct3D 9 tokens, or native functions for the CPU renderer).

On `DxgAccelerator` GL buffer objects are device allocations bound in place by the draw (`AccelLimits::resident_buffers`, `AccelStreams`), textures and renderbuffers
get their device allocation when their storage is defined, and draws are recorded in `dxgk::CommandWriter` streams, submitted on flush, a result needed, swap, or when
full. If the hardware adapter refuses a shader, stage or draw, `DxgAccelerator::ensure_fallback` moves that context once to the CPU-renderer adapter: it creates a
Dxgkrnl device and OpenGL context there, copies the binding's targets, images, buffers, shaders and fences, logs the reason (`webgl::set_fallback_log`) and retries.
On the CPU-renderer adapter there is no further fallback. The production build does not compile GL's CPU rasterizer: the host tests compile it only as their reference
(`TCOS_TEST_GL_CPU_REFERENCE`) and compare it with the device.

GL contexts are bound to the transport's `dxgk` device and context (`GlService::bind_context`), the default framebuffer's front/back colour, depth-stencil and
accumulation images are named allocations of the surface's accelerator target (`IAccelerator::create_surface`), GL sync objects and queries are `dxgk` sync objects
(fences), and deleted object handles are released through `dxgk` so queued work finishes; `process_exited` closes the process's `dxgk` devices.

- The program's shaders become TGSI once (`translate_to_tgsi`, with the device's `AccelLimits`: virgl takes 256 constant rows, 16 attributes, 14 varyings and 16
  textures), including the generated fixed-function ones. The vertices are assembled on the CPU (the draw's modes, restart index and base vertex) and sent as one list.
- What the translator takes: loops (`for`, `while`, `do`, with break and continue), `switch`, user functions (inlined at each call, in / out / inout parameters,
  returns anywhere: a flag the statements after a return or continue are guarded by), integers and booleans (integers as their raw 32-bit patterns in the registers,
  with the integer instructions, so they wrap, compare, divide and shift over the full range; booleans as float 0.0 / 1.0), `&&` and `||` whose right side has effects (an assignment, `++`, a call) run it only
  under an IF on the left side, local arrays and uniform arrays indexed by variables (a chain of selects, and the address register),
  matrix and array varyings (a register per column), flat varyings (the GL provoking vertex: the device selects last or first where it can, and a device
  that can only take the first vertex gets the last vertex's primitives rotated under `GL_LAST_VERTEX_CONVENTION`), `gl_FragCoord`, `gl_FrontFacing`,
  `gl_FragData[0]`, discard, initialised globals, the trigonometric, hyperbolic, comparison and matrix built-ins
  (`inverse` and `determinant` of 2 x 2 and 3 x 3), texture lookups with a level, bias, gradients or projection (the device's textures have one level), and
  constants the decimal form cannot say (as their bits). Conditionals choose with CMP, so an infinity on the side not taken stays out of the result.
- Geometry and tessellation stages go to the device as stages of their own (`translate_program_to_tgsi`, `AccelStages`, `IAccelerator::create_program_stages`;
  the device's geometry, hull and domain modules). Each stage copies its per-vertex inputs (`IN[v][r]`, the position in register 0) into variables at its start, so
  they index like any array. Varyings between stages are GENERIC registers matched by name (`gl_in[].x` is the stage before's `x`, or the control stage's
  `gl_out[].x`), per-patch ones PATCH registers. The last stage before the rasterizer converts the position to the device's clip space. `EmitVertex()` writes the
  outputs and EMITs, `EndPrimitive()` is ENDPRIM. A control shader keeps its own control point's outputs in variables and writes them at the end, the control point
  chosen by a test of the invocation number for each (a register's vertex cannot be a variable). Its patch outputs and levels start each component as a marker value
  (`kUnwrittenBits`, a finite float) and it puts out only the components it changed, so invocations that write different levels or components
  (`gl_TessLevelOuter[gl_InvocationID] = ...`, `v[gl_InvocationID] = ...`) do not overwrite each other's. `barrier()` puts all of that out first, marks the patch
  outputs unwritten again and then waits (TGSI BARRIER), so what an invocation reads of another's control point after it
  (`gl_out[j].x`, `x[j]`) is in that point's output register, chosen by `j`; a patch output component it reads is its own value when it wrote one, else the register.
  Outputs the evaluation stage does not read get registers too, and other invocations' positions are read from a copy in a GENERIC register (virgl does not give
  back another invocation's POSITION output). When the evaluation shader reads the levels, they also go to it as two PATCH registers, because virgl cannot
  take TESSOUTER / TESSINNER as inputs. An evaluation stage without a control shader gets a generated one that passes the vertices on, with the default levels
  of `glPatchParameterfv` in two constant rows. The geometry stage's `gl_PrimitiveIDIn` is a PRIM_ID input; the others' `gl_PrimitiveID` and
  `gl_InvocationID` are system values. The draw's primitives are assembled on the CPU, as the CPU path assembles them (`GlAssemble.hpp`): patches, adjacency
  lists, and adjacency strips made lists. A program with a control stage is translated again when `GL_PATCH_VERTICES` changes. Arrays of arrays per vertex
  (`in vec4 v[][2]`, a block member array, `gl_in[].gl_ClipDistance`) put each vertex's elements in consecutive registers; the front end's flat index
  `i * inner + j` is decomposed again for a control stage's own point (`x[gl_InvocationID][j]`, `j` a variable too). `gl_in[].X` of any other built-in or
  compatibility varying (`gl_ClipVertex`, `gl_FrontColor`, `gl_TexCoord[]`: `tcos_*`) is the stage before's `X`. A per-vertex input holds only the vertices of
  the primitive or patch (a control stage's `gl_in[]` is `gl_MaxPatchVertices` long). Structures per vertex or per control point (`out S s;` into a geometry
  stage, `out S ts[]` of a control stage) take a register per column of each member, unpacked. The geometry stage's `gl_Layer` and
  `gl_ViewportIndex` outputs become TGSI `LAYER` / `VIEWPORT_INDEX` outputs, and the fragment stage reads them as flat linked varyings. Refused and left to
  the CPU: flat varyings from a geometry or tessellation stage with `GL_LAST_VERTEX_CONVENTION` on a device that can only take the first vertex.
- Varying packing: when a boundary's links take more registers than the device has, the links of scalars and vec2 share registers (four scalars or two vec2 to
  one, `IoLink::pack`, `spot_of`), written and read at their channels. Between the control and the evaluation stage the device has more room
  (`DeviceLimits::control_varyings`, 30 on a GL 4 virgl host). Structure varyings to the fragment shader take a register per column of each member.
- Fragment derivatives are DDX and DDY; TGSI's DDY runs down the window (the upper-left origin, as virgl showed), so `dFdy` is its negation. `gl_FragDepth` is
  the z of a POSITION output (on DXBC, `SV_Depth` in component x through `D3d9Program::writes_depth`; the software device clamps it to [0, 1] and runs the depth test after shading). `gl_VertexID` is an attribute the context fills with each vertex's number (`kTgsiVertexId`, its bits). Bitwise `&`, `|`, `^` and `~` are the device's integer instructions on the raw bits. A
  uniform array the shader uses whole (passed to a function, compared, copied) is copied into a variable at the start; the item lists that index by a variable
  are on the heap, so arrays of up to 128 elements are taken.
- Arrays of 32 plain values or more (not structures or samplers) are TGSI arrays: their temporaries are one range declared `DCL TEMP[a..b], ARRAY(n)`
  (`kIndexedArray`, `write_temps`), and an index the shader computes is clamped as the CPU clamps it and goes through the address register
  (`TEMP[ADDR[0].x+a](n)`, one MOV per column, also for `a[i].xz = ...`), so they may have up to 2048 elements. virgl makes each range an array of its own,
  so the other temporaries stay registers.
- Samplers are values the translation follows: a sampler parameter, a member of a uniform structure (also nested, also passed whole to a function), an
  element of a sampler array (by a constant index, as GLSL wants) are all one uniform slot, known when the shader is translated (`Val` kind 5, `Var::sampler`).
  Texture lookups work in every stage; the stages but the fragment one use `TXL` of level 0, and each stage declares the samplers it reads (the textures
  are bound to every stage the pipeline has). `textureSize(s, 0)` is the size row of the sampler's constant rows (another level's size is the CPU's).
- Shadow maps of a cascade: a depth 2D array texture whose layers are framebuffer attachments (`glFramebufferTextureLayer`) and that a
  `sampler2DArrayShadow` then compares against. The device keeps one image of all the layers (`IAccelerator::create_image_layers`,
  `AccelLimits::layered_depth`: a device that samples depth, moves depth to and from the CPU, has texture kinds and layered targets - Venus and
  `DxgAccelerator` when the adapter has `kFeature2DepthCopies`, `kFeatureTextureKinds` and `kFeature2LayeredTargets`), a clear or a
  draw goes into one of them (`AccelAttachments::depth_layer`), and the lookup is translated like `sampler2DShadow`'s - the comparison and its four-tap
  filtering are the shader's - with the layer as the third coordinate and the reference as the fourth. Before a layer is first drawn on the device the CPU's
  layers are written up (the other layers are still the CPU's), and they come back a layer at a time when the CPU needs them. Colour 2D arrays are framebuffer
  targets too (`AccelLimits::layered_colors`, `AccelAttachments::color_layers` and `color_layer_counts`): a layer of one is cleared or drawn on the device and
  a layered framebuffer object draws each primitive into its geometry stage's `gl_Layer`, and both are sampled as a 2D array. Not on the device: depth arrays
  of one layer, layered cube framebuffer objects, cube and cube-array shadow samplers, `textureSize` of an array.
- `continue` inside a `switch`: a flag of the switch, set before it leaves the switch, and after the switch a continue of the loop around. A conditional
  whose sides have effects (calls, assignments, `++`) runs only the side it takes (IF / ELSE), also with sides of no value (`b ? f() : g();`).
  `.length()` is the array's size. A fragment shader without a colour output draws with every channel masked (the CPU writes none). A varying that no
  stage before writes reads zero, as the CPU's vertices start (and an output that is declared but never written is written as zero, the flat link the
  CPU makes of it).
- `src/WebGl/AccelConformance.cpp` has 80 scenes that draw a picture with the accelerator and without, 22 of them desktop GL with geometry and tessellation
  stages (two invocations and `gl_PrimitiveIDIn`, adjacency, points made quads, triangles and quads at equal and odd spacing, patch varyings, an evaluation stage
  alone, tessellation and geometry together, outputs read across `barrier()`, clip distances and planes, no attributes, legacy shadow lookups, a rectangle texture,
  arrays per vertex and per control point, packed control-point arrays, `gl_ClipVertex` through `gl_in[]`, structures per vertex and per control point), plus a
  uniform block, shadow samplers, structures, derivatives, `gl_FragDepth`, `gl_VertexID`, bitwise operators, whole uniform arrays, structure varyings, packed
  varyings, samplers as parameters and members, TGSI arrays, a vertex-stage lookup with `textureSize`, `continue` in a switch and an unwritten varying in GLSL
  ES, a cube map, a 3D texture, a 2D array texture with `textureLod`, a framebuffer object drawn and then sampled, two draw buffers of which one floats, two draw buffers with leading and interior gaps and mixed formats, `gl_FragColor` into two draw buffers, a depth texture drawn and then sampled, instances with
  `gl_InstanceID`, and polygon offset (a scene may have a second draw: `Scene::finish`).
  `tests/GlAccelTest.cpp` runs them on a TGSI interpreter (`tests/TgsiMachine.hpp`, shared with DxgkrnlTest, with per-vertex registers and EMIT; the test's
  device runs the tessellator of `Software/Tessellator.hpp`). `PiglitShaderTest --accel-survey` counts which piglit draws the hardware would take and why the others not (`SURVEY_REASON=text` lists
  the tests): 1052 of 1223 tests draw only on the device (222 before the translator work, 709 before the geometry and tessellation stages, 755 before
  barriers, uniform blocks and clip planes, 825 before shadow samplers and structures, 923 before derivatives, arrays per vertex and packing, 1002 before
  samplers as values, TGSI arrays, lookups in every stage and the colour upload, 1052 after primitive-id divisors); most of the draws left are the
  variable-indexing stress tests of 31 vec3 / vec4 per vertex, more than any of virgl's stages take, then point sizes and shifts past 23 bits.
- Shadow samplers (`sampler1DShadow`, `sampler2DShadow`, `sampler2DRectShadow`; `texture`, `textureProj`, legacy `shadow1D` / `shadow2D` and their `Proj`
  forms): the depth texture goes to the device as a float texture with the depth in R (`IAccelerator::create_texture_float`, virgl's R32G32B32A32Float), read
  with nearest filtering, and the comparison is the shader's: three weights (reference below, equal to, above the depth) from the compare function, and with
  linear filtering four compared taps weighted as the CPU's percentage-closer filtering weighs them. `shadow1D` / `shadow2D`'s vec4 is `r * M + N` for
  `GL_DEPTH_TEXTURE_MODE`. These come from four constant rows of the sampler (`TgsiSampler::params`, filled at each draw from the texture and sampler state), so
  one translation serves every state. 1D textures are w x 1 device textures read at t = 0.5; rectangle textures divide their texel coordinates by the size.
- Structures: arrays of structures and structures with arrays, constructors of both, constant arrays of structures, whole-structure copies and `==` / `!=`
  (also of arrays and matrices), uniform structures with array and integer members, uniform arrays of structures, and assignments into an element chosen by a
  variable at any depth (`a[i].b[j] = ...`: each place it may be, stored where its index matches).
- Uniform blocks: their members are read like any uniform, from the stage's uniforms that the context fills from the bound buffers before each draw
  (`load_uniform_blocks`). A program without vertex attributes gets a placeholder one, sent as zeros (`kTgsiNoAttribute`).
- Clip planes (`GL_CLIP_DISTANCEi` / `GL_CLIP_PLANEi`): the last stage puts out eight distances (CLIPDIST, `GraphicsPipelineDesc::clip_distances` and
  `kFeatureClipDistances` on the device, virgl's rasterizer enables), computed as the CPU path computes them: its `gl_ClipDistance`, or the user planes (eight constant
  rows, `kTgsiClipPlanes`) against its `gl_ClipVertex`, or in the compatibility profile its `gl_Position`. A program is translated again
  with them the first time it is drawn with clip planes on.
- State the device has goes with the draw: blend factors and equations, the colour mask and the depth function (`AccelState::custom_blend`), culling, scissor and
  viewport, lines and points one pixel wide, each draw buffer's own blending and mask (`glBlendFunci`, `glColorMaski`, `glEnablei`: `AccelState::per_target`, the
  device's independent blend), `glPolygonOffset` (`AccelState::depth_bias_*`, the device's polygon offset for triangles, lines or points: virgl's rasterizer
  offset, or the Dxgkrnl pipeline's `depth_bias_modes` / `depth_bias_units` / `depth_bias_factor`), instanced draws (`gl_InstanceID` is the INSTANCEID
  system value; attributes with a divisor go after the vertices, one value per instance: `AccelState::instanced`), the stencil test on framebuffer objects
  and on the default framebuffer when it has a stencil plane (`GlSurface` uses a D24S8 target; stencil clears and transfers use the device's stencil copy),
  alpha test (a fragment `KILL_IF` against the constant row `kTgsiAlphaRef`), logic ops (`AccelState::logic_op_enable` / `logic_op`, replacing blending),
  polygon fill modes (`AccelState::fill_mode` / `back_fill_mode`, separate front and back through `AccelLimits::separate_fill_modes`, point fill through
  `AccelLimits::polygon_point`), constant blend colours (`glBlendColor` through `AccelLimits::blend_constant`), wide lines (`AccelState::line_mode`: when
  `AccelLimits::line_modes` is set any width above one pixel becomes the device's 1.4 pixel quadrilateral line), point sizes and point sprites
  (`AccelLimits::point_size`: the vertex `PSIZE` output, fragment `PCOORD` input and the point origin and range in `AccelState`), flat shading with
  last or first provoking vertex (`AccelLimits::provoking_last`, first vertex in the compatibility profile), polygon stipple (a fragment `KILL_IF` against
  the 32 pattern rows `kTgsiPolygonStipple` and the target scale `kTgsiStippleScale`, translated again when stipple turns on or off), two-sided colour
  (`TgsiBackColor`: the back colours as extra varyings, selected in the fragment stage by `FACE`, translated again when two-sided colour turns on or off),
  depth clamp (`AccelLimits::depth_clamp`, `AccelState::depth_clamp`: `GL_DEPTH_CLAMP` turns off near/far clipping on the device), fragment
  `gl_PrimitiveID` (`PRIM_ID` input), and occlusion queries (`GL_SAMPLES_PASSED`, `GL_ANY_SAMPLES_PASSED`, `GL_ANY_SAMPLES_PASSED_CONSERVATIVE`:
  `AccelLimits::occlusion_queries`, `IAccelerator::begin_query` / `end_query` / `query_result`; DxgAccelerator records Dxgkrnl `BeginQuery` / `EndQuery`
  commands into the stream, splitting an open query across a flush with `kQueryAccumulate`, and combines its count with samples from any CPU draw),
  and conditional rendering (`AccelLimits::conditional_render`, `IAccelerator::begin_conditional_render` / `end_conditional_render`: DxgAccelerator writes
  Dxgkrnl `SetPredication` commands that reference the query-result allocation, so the kernel leaves the predicated draws and clears out when the result is zero
  or false, and counts results a stream or an earlier stream left pending before it reads the value; GlContext also evaluates the condition for clears and CPU
  draws so the CPU image state stays exact),
  and time queries (`GL_TIME_ELAPSED` and `GL_TIMESTAMP` through `glQueryCounter`: `AccelLimits::time_queries`, `IAccelerator::begin_time_query` / `end_query` /
  `query_result`; DxgAccelerator records a device `Timestamp` query at the start and end of an elapsed query and one at a counter, in nanoseconds, or GlContext
  uses the host clock when the device has no timestamp queries).
  What it has not (primitive and time queries outside the cases above, integer textures with filtering or swizzles ...) refuses the draw; on a hardware adapter that moves the context once to the CPU-renderer adapter.
- Framebuffer objects draw on the device too (`GlAccel.cpp`). Every texture and renderbuffer image can have a copy on the device (`Image::hw`, an
  `AccelImage`: `IAccelerator::create_image` of RGBA8, sRGB RGBA8, RGBA32F or depth; signed-normalised and integer formats need
  `AccelLimits::snorm_images` / `snorm_textures` and `integer_images` / `integer_textures`, with nearest filtering and the full 32-bit integer range), which draws render into (`draw_images`, up to 8 colour images, fragment
  output n to draw buffer n: the translator puts out `COLOR[n]` by the program's output locations, `TgsiStages::outputs`) and later draws sample - a texture a
  framebuffer object drew is read straight from the device. A copy is either the image's pixels at `Image::version()` (every write of the pixels changes the
  version; a copy that is behind is written up before a draw uses it) or *ahead*: the device drew into it since, and whatever on the CPU reads or writes the
  pixels brings them back first (`hw_sync_image`; `resolve_target` for reads, blits and CPU draws into the framebuffer, `bound_texture_for` /
  `texture_for_target` for glTexSubImage, glGenerateMipmap, glGetTexImage and the like, every draw the device refuses for all the share group's images:
  `hw_sync_images`). A whole clear of a framebuffer object is the device's (`hw_fbo_clear`; a stencil plane the device has not is cleared on the CPU). With
  `AccelLimits::depth_transfer` the device's depth is written up with the colour and read back before a CPU draw needs it; `DxgAccelerator` sets it when the adapter
  has `kFeature2DepthCopies` and moves target depth and depth-image planes through Dxgkrnl's depth copy layouts (`write_depth` / `read_depth`, `write_image` /
  `read_image`). Without depth transfer the device keeps its depth after draws: after a device clear only, the CPU repeats the clear; after device draws, the CPU
  goes on with its older depth until the CPU writes the image ("depth the device drew that the CPU then needed" in the statistics). Devices with sampled depth sample depth images
  (`DeviceLimits::sampled_depth`: a depth texture a draw rendered is the shadow or depth map the next draw reads). Multisampled framebuffer objects are
  images of four samples a pixel kept as supersampled images (`Image::ss == 2`, `Image::samples == 4`); the CPU rasterizes them at double size and averages
  the samples. With `AccelLimits::multisample` the device allocates real multisampled images (`create_image_samples`, `AccelState::multisample`,
  `PipelineDesc::multisample`) and resolves them (`resolve_image`), sampling their samples through `2D_MSAA` / `2D_ARRAY_MSAA` views when
  `AccelLimits::multisample_textures` (and `multisample_arrays`, `multisample_depth_textures`) allow it. A multisampled depth or depth-stencil attachment alone
  (no colour image) is still cleared and drawn on the device through a blank colour image of the same sample count. Layers of 3D and 2D array colour textures
  are framebuffer targets on devices with `AccelLimits::layered_colors`: one layer (`glFramebufferTextureLayer`) or a layered object whose primitives
  `gl_Layer` selects (`AccelAttachments::color_layers` and `color_layer_counts`, encoded as Dxgkrnl `kPassLayers`), cleared and drawn whole or layer by layer
  and sampled as a 2D array. Not taken: layered cube framebuffer objects (their faces are separate images), images of different sizes, 8-bit images
  without alpha (their alpha must stay 1), integer targets from a float shader output (the output type must match the target). Mixed-format colour targets are
  taken, a gap between or before draw buffers is taken on devices with `AccelLimits::draw_buffer_gaps` (`AccelAttachments::colors[i]` 0: the output is discarded;
  Dxgkrnl passes `kNoAllocation` for the gap, and the software, virgl, Venus and SVGA3D devices set `kFeature4ColorTargetGaps`), and a legacy `gl_FragColor`
  writes every draw buffer the device has (`TgsiStages::frag_color_broadcast` puts the same value in `COLOR[0 .. limits.colors - 1]`). A depth-only pass (no colour
  image) still uses the device's blank colour image.
- Mipmapped textures are one device image with all their levels (`Texture::hw_mips`, `hw_mip_texture`; 8-bit RGBA), each level written up when its version
  changes; the filter within and between levels, LOD range and bias go with the sampler (`textureLod` is TXL, a bias TXB). Mirrored repeat is the device's too.
  3D, cube and 2D array textures are layered device textures (`IAccelerator::create_layered`, `Texture::hw_layers`, `hw_layered_texture`; 8-bit RGBA, their
  base level only - a mipmapped filter reads it with the filter it has within a level), looked up with 3D, CUBE and 2D_ARRAY targets. A device without images
  (`AccelLimits::image_colors` 0) keeps the old per-context texture cache, which compares the texels at each use.
- The picture stays on the device between draws. A clear of the whole window is done there only, and the CPU's depth and stencil clears wait until the CPU needs
  them (`hw_fast_clear`, `hw_apply_pending_clears`). The picture comes back to the CPU image when something on the CPU reads it (`GlService::sync_hardware`,
  `glReadPixels`, a framebuffer transfer, the host-test CPU reference); a device swap does not read it back when the window shows a picture or exports a dmabuf.
  A swap keeps the device target for the next frame, which starts again at its clear.
- `GL_RENDERER` names the installed adapter. Each context counts its device draws and its refused draws, with why each refusal happened (`GlContext::HardwareStats`;
  a refused built-in or assignment says which: "a built-in variable: gl_PointCoord", "assignment of a vec3 to 4 channels"); the kernel logs it every 30 frames
  (`GlService::kReportFrames`) and when a context goes ("OpenGL: process N: N draws on the device..." and a line per reason).

### What a draw costs

A scene is a thousand draws a frame, so what the kernel does for each one sets the frame rate (Unigine Heaven on Venus: 10.9 µs a draw before the items
below, 5.4 µs after; 55 to 74 frames a second). Work whose answer is the same as last time is not done again:

- **Vertex data.** A draw's vertices as the device takes them are kept (`GlContext::HwVertexEntry`), found by the stamps of the buffers it reads, else by
  the bytes. Vertices that are new every frame (a buffer the program fills again each frame) would be read to look for an entry that is never there, and their
  entries would push the others out: after `kHwDynamicMisses` draws in a row from the same buffers whose bytes had no entry, the next are not looked for by
  their bytes (`hw_dynamic_`). They are still kept by their stamps, because a frame draws the same vertices in several passes (shadow, depth, colour), and
  sending vertex data with a draw is what the device's write queue is slowest at. Every `kHwDynamicRetry`-th such draw is looked for again. Room is made
  for many entries at once (everything not taken in the oldest eighth of the time the entries span), not one entry per draw. The device's copy of kept
  vertices is written without waiting for the submits still running (`IBuffer::write`).
- **Textures.** Which device texture a sampler reads, with which sampler state, takes a walk over every level of the texture. The answer is kept in the
  texture (`Texture::hw_resolved`, two answers) until the time of the textures moves on (`webgl::hw_textures_changed`). The time moves when a device copy
  of an image is made ahead of the CPU's, brought back or given up, when a draw runs on the CPU, and for every command `GlApi::run_stream` runs except those
  the generator marks as leaving textures alone (`KEEPS_TEXTURES` in `scripts/gen-opengl.py`, flag 8 of `kOpFlags`: draws, uniforms, bindings, fixed state,
  attaching to a framebuffer, buffer data). A command missing from that list costs speed; a wrong one in it would show stale textures, so it holds only what
  is certain, and `tests/OpenGlTest.cpp` (`test_texture_changes_reach_the_device`) changes textures in every way between draws. A caller that does not
  follow its commands (WebGL) keeps nothing (`GlContext::set_texture_changes_followed`).
- **Uniforms.** The CONST rows stay in the program from draw to draw (`ProgramObj::hw_constants`) and are filled a stretch at a time: constants that are
  floats taken as they are and follow each other in the words and in the rows are one copy (`hw_const_runs`: about a hundred constants of a Heaven program
  in a handful of copies).
- **Compressed blocks.** Whether an RGB DXT1 image has a texel the device would show transparent is read from its blocks once per version of the image.
- **Command buffers.** The accelerator records into a `dxgk::CommandWriter` stream and `DxgAccelerator::flush_stream` submits it on the bound Dxgkrnl context
  (`kernel_.render`); Dxgkrnl queues it as that context's work and the dxg-worker runs it. A stream is flushed when it is full, on `glFlush`/`glFinish`, before a
  result is read, at a swap and when the bound context changes.

- **Changing geometry and textures.** Timing every command on the worker showed that the many instanced draws were cheap (2.5 µs) and the time
  was in what a program changes every frame (Heaven: 82 to 108 frames a second):
  - *Pixels in.* An upload of 8-bit channels into an image of 8-bit channels is stored byte for byte (`GlApi::pixels_direct`), not through four
    floats a texel and back: a 128 x 128 x 16 volume Heaven fills eleven times a second took 10.7 ms an upload, now under 1 ms.
  - *The same image again.* `glTexImage*` of the format and size an image already has keeps the storage and the device's copy (`texture_image`):
    giving the copy up waits for everything that still draws with it, and it was made anew at the next draw.
  - *To the device.* A level or layer of a texture allocation is written through the Dxgkrnl allocation lock (`DxgAccelerator::upload_level`), converting
    8-bit RGBA to the allocation's B, G, R, A memory order or encoding wide texels with `graphics::encode_wide_pixel`.
  - *Vertex data laid out anew.* The loops that turn an array into four floats a vertex copy a fixed number of bytes for each number of components,
    take a normalized byte's float from a table and a half float's bits inline, and choose between vertices and instances once a loop
    (`GlAccel.cpp`, `float_lanes`, `half_lanes`, `kByteFloats`); the bytes of a draw are hashed 32 at a time in four sums (`LayoutHash::bytes`).

- **What a draw tells the device.** A draw records a render pass around its pipeline, vertex and index buffers (when resident streams are used), pushed constants,
  every texture unit with its sampler state, the viewport, the scissor and the topology, then the draw command (`DxgAccelerator::draw_pass`).
- **Index ranges.** The least and largest index of a draw's indices are kept in a table of 8192 places, two for each question
  (`GlContext::index_range`); 1024 places were fewer than a scene's draws, and a draw that lost its place read its indices again every frame.
- **Showing the frame.** A window's picture is copied into the screen by `FramebufferGpu::blit`, four pixels at a time (GCC vector types: SSE2 or
  NEON, whatever the kernel's optimization level) with one bounds check a row instead of one a pixel: Heaven's whole 1280 x 720 window on a 1920 x 1080 screen went from
  105 to 107 frames a second (111-114 on a 1024 x 768 screen, where part of the window is off the screen and not copied).
- Tried and not kept: laying each vertex of a re-built draw out once and copying it for each index that names it (no faster: those draws are
  bound by memory traffic either way).

What sets the frame time now (Heaven, 9 ms a frame): the program does its own work first, then sends the whole frame and calls `glGetError`, which must
wait until the worker has drawn it (about 6.7 ms); nothing of the two overlaps. On top of that a thread that had to wait - for a lock, for the worker -
often gets a core late: about 7 wake-ups a frame take over 0.2 ms (0.6 ms on average) although cores are idle, because a woken thread that finds no
core marked idle queues behind a busy one until a tick (`kernel::enqueue_ready`). The swap's `WindowFromDC` waits about 1.5 ms a frame that way.

Measured on virgl (QEMU, egl-headless): the 3D Test's GL cube went from 4.7 ms a frame on the CPU to 2.8 ms, of which 0.2 ms submitting and 2.6 ms bringing the
picture back. `tests/windows/opengltest.c` passes on virgl as on the CPU (`WINETEST_GPU=virgl scripts/winetest.sh opengl32 own`).

## The 3D Test window

The desktop's 3D Test can draw its cube through the kernel GL path (the command stream opengl32.dll writes, run by `GlService`), next to Direct3D; see [Direct3DKernelMode.md](Direct3DKernelMode.md#the-3d-test-window).
Its capability lines come from the GL itself (`glGetString` for the version and renderer, `glGetIntegerv` for the limits and `GL_NUM_EXTENSIONS`), it draws the
same 1/16/64/256-cube grid as the other APIs, and its GPU time comes from a `GL_TIME_ELAPSED` query read with `glGetQueryObjectui64v`.

## Shader stages

- The GLSL front end (`src/WebGl/Glsl.cpp`) has a desktop mode (`GlslOptions::desktop`): GLSL 1.10-1.20 by the ES 1.00 rules, 1.30 and later by the 3.00 ones, plus what desktop
  GLSL adds. `GlslDesktop.cpp` only declares the compatibility built-ins (`tcos_*`), including the structure-valued uniform state that `GlApi` fills before each draw.
- Several shaders per stage link as one translation unit (`parse_glsl_units`), each preprocessed on its own; a function is visible only in the shaders declaring it.
- Geometry and tessellation (`GL_ARB_tessellation_shader`) stages: the front end has their layouts, built-ins (`gl_in[]`, `gl_out[]`, `gl_InvocationID`, `gl_TessCoord`, the levels),
  per-vertex arrays (and arrays of arrays inside them, flattened), `patch` varyings and `EmitVertex`/`EndPrimitive`/`barrier`. `GlStages.cpp` runs them between the vertex stage and
  the rasterizer: the control stage's invocations side by side to each `barrier()` with the patch's outputs in its shared region, the primitive generator of
  `Graphics/Graphics3D/Software/Tessellator.hpp` (the Direct3D 11 reference tessellator, also OpenGL's), then the evaluation and geometry stages. Adjacency primitives draw their
  inner primitive without a geometry stage.
- Compatibility varyings in those stages: the desktop translation renames `gl_FrontColor`, `gl_TexCoord[]`, ... to the `tcos_*` names the vertex and fragment stages use, and
  the front end gives `gl_in[]`/`gl_out[]` the matching members (only those a shader names). A compatibility program with such a stage and no fragment shader gets the
  fixed-function one. The colours the last stage writes are clamped to [0, 1] while `GL_CLAMP_VERTEX_COLOR` is on (`VaryingLink::clamp`; on the 3D device, a
  saturating move, with the translation made again when clamping turns on or off).
  Two-sided colour (`GL_VERTEX_PROGRAM_TWO_SIDE`): the back colours travel as extra vertex values past the interpolated ones (`ProgramObj::back_colors`), and a
  back-facing triangle's vertices take them in place of the front ones before it is rasterized (the CPU path); the 3D device carries the back colours as extra
  varyings (`TgsiBackColor`) and selects them in the fragment shader by `FACE`.
- Transform feedback captures from the last vertex-processing stage. At link time the outputs become a plan: slot ranges, each at a byte offset of its buffer's per-vertex
  stride, with its vertex stream. The plan comes from the shader's own `xfb_buffer`/`xfb_offset`/`xfb_stride` layouts when it has them, else from the
  glTransformFeedbackVaryings names (`name`, `name[i]`, `Block.member`, `gl_SkipComponents1..4` leaving a gap, `gl_NextBuffer`). Each draw has a `GlContext::TfRecorder`: the stage that ends vertex processing hands it each vertex of a primitive, and the
  primitive is written whole or, when a buffer has no room, not at all. Strips go out as separate primitives, wound as they are drawn. The recorder also counts
  `GL_PRIMITIVES_GENERATED` and `GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN`, per stream (`glBeginQueryIndexed`). A geometry shader's `EmitStreamVertex(n)` on streams 1..3
  makes a point for those buffers and queries only (several streams need `points` output; only stream 0 is rasterized). Transform feedback objects keep their
  bindings, and they can be paused and drawn from (`glDrawTransformFeedbackStream`). WebGL 2 has the same objects, pause/resume and `getTransformFeedbackVarying`.
  On the 3D device (DxgAccelerator and Dxgkrnl) capture draws run as stream output: the translator adds a raw output link for each captured value and maps
  contiguous record components to device stream output entries; the draw writes the device buffer and reads the written bytes back into the GL buffer. A layout
  with gaps (`gl_SkipComponents`, or `xfb_offset` gaps), more than 16 entries, or a stride above 2048 bytes falls back to the CPU path. Each buffer takes one stream (0..3):
  the translator emits the geometry shader's `EMIT` / `ENDPRIM` stream, DXBC declares `dcl_stream` and uses `emit_stream` / `cut_stream`, and the device's stream output and queries count each stream.
  The primitive queries `GL_PRIMITIVES_GENERATED` and `GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN` use the device's stream queries while the capture draw runs on
  the device; a primitive query without a capture draw stays on the CPU.
- `gl_PrimitiveID` in a fragment shader with no geometry stage: the draw counts its primitives per instance (`FragmentPipeline::next_primitive`), a quad drawn as two
  triangles counting once (`DesktopState::primitive_id_divisor`, which the TGSI fragment shader applies by dividing `PRIM_ID`), a polygon as one, and a
  tessellated patch's primitives taking the patch's number.
- A `gl_PerVertex` redeclaration's array sizes (`float gl_ClipDistance[2];`) are what `.length()` says (`Global::declared_length`); the built-in keeps its slots.
- Layered rendering: `glFramebufferTexture` of a 3D, 2D array or cube texture attaches every layer (`Attachment::layered`; a cube's faces are layers 0..5), and the
  geometry stage's `gl_Layer` (the first vertex's, `GL_LAYER_PROVOKING_VERTEX`) picks the layer each primitive draws to; past the last layer it is the last. Clears reach
  every layer. Mixing layered and non-layered attachments is `GL_FRAMEBUFFER_INCOMPLETE_LAYER_TARGETS`.
- `GL_ARB_program_interface_query` (`GlApiResource.cpp`): uniforms with the block members after them, uniform blocks, vertex inputs, fragment outputs, transform
  feedback varyings (`ProgramObj::tf_resources`, also what `glGetTransformFeedbackVarying` reads: with xfb layouts, the captured outputs) and their buffers. Storage
  blocks, atomic counters and subroutines are valid interfaces with no resources. `glGetFragDataLocation` goes through the same code.
- piglit's `.shader_test` files: `tests/run_host_tests.sh PiglitShaderTest` (pinned piglit, fetched by `tests/fetch_piglit.sh`; tens of minutes), expected failures in
  `tests/data/piglit/shader_test.xfail`.

## Not done

- OpenGL goes through the kernel Direct3D layer ([OpenGLOnDxgkrnl.md](OpenGLOnDxgkrnl.md)): Dxgkrnl contexts, allocations, command streams, presentation and the
  CPU-renderer adapter fallback are built. What is not done from that plan is section 7: GL still reports version 3.3 and fixed limits and extension lists instead
  of following each adapter's `AdapterCaps` and `DeviceFeature` bits. Client-memory arrays, quads and polygons still go into a fresh vertex allocation for each
  draw (no ring allocation yet).

- GLSL: doubles (so none in transform feedback either), compute shaders, subroutines, SSBOs/images, implicit conversions beyond prototypes; viewport arrays,
  layered 1D array textures; unnamed blocks' members captured by xfb layouts are reported as `Block.member`. Fragment `gl_Layer` / `gl_ViewportIndex` reads are
  passed from the geometry stage as flat varyings (the TGSI/DXBC device path links them and declares the outputs), and `samplerBuffer` draws translate to typed buffer
  views (`SVIEW, BUFFER` / DXBC `dcl_resource_buffer`) on devices with `kFeature2TexelBuffers` and `kFeature2StorageImagesInDraws`; formats the device path has no
  typed view for, or devices without those features, stay on the CPU.
- Clip distances (`gl_ClipDistance` with `GL_CLIP_DISTANCEi`, a compatibility shader's `gl_ClipVertex` against the user planes, or `gl_Position` when it writes neither) are
  tested per fragment, as interpolated varyings, like the fixed-function clip planes; a primitive is not cut geometrically.
- The device path takes only part of GL (see "The 3D hardware"): the translator has no samplers in structures, texture kinds other than 1D / 2D / rectangle in some
  combinations, vertex-shader textures, recursion, `continue` inside a `switch` or 4 x 4 `inverse`; mipmaps of 3D, cube or array textures are limited to what the
  adapter takes, and so are shadow lookups of them; for layouts the adapter's vertex fetch cannot express (integer-converted, BGRA, client arrays, quads/polygons)
  vertices are still assembled on the CPU and sent to the device. Dxgkrnl adapters take DXBC converted by `DxbcTranslator.cpp` (from the GL translator's TGSI), which
  Dxgkrnl's back ends turn into each device's form: virgl TGSI, Venus SPIR-V, SVGA3D tokens, and the CPU renderer's native functions. Intel Gen9 and V3D still take
  only fixed shader kernels in Dxgkrnl, so GL on them uses the CPU-renderer adapter. Selection and feedback stay on the CPU; the picture is read back only for GDI
  bitmaps, memory DCs and other windows that cannot show a device picture (desktop windows and Wayland/GBM surfaces present the device image without a CPU copy).
- No `KHR_debug` callbacks (a kernel cannot call into the program), no multisampling, overlay planes (the layer-plane functions answer as a driver without
  overlays), the legacy GLS metafile functions (`Glmf*`: the kernel's GDI metafiles have no GLS records), GL 4.x beyond the few 4.3/4.5
  queries programs call unconditionally. `wglUseFontOutlines` works with the production TrueType font provider behind GDI's `GetGlyphOutline` (`IGdiFontProvider::outline`)
  and the bundled system fonts. It still fails with `ERROR_GEN_FAILURE` on a font without outlines, or when no font service is installed (the built-in bitmap font
  then answers `GDI_ERROR` for the outline formats), as Windows fails on a raster font.
- Wine's test still fails on rendering into DIBs (bitmap formats' read-back of GDI contents), some pixel-format choice details, and object-name expectations after sharing.
