# Design: OpenGL through the kernel Direct3D layer

Status: implemented (2026-12-24), except section 7 (limits, version and extensions that follow the adapter). Sections 1-6 and phase 7 are built, and [OpenGL.md](OpenGL.md) describes the system as it is today.

## Why

The intended graphics architecture works like this:

1. A program uses the normal Direct3D, Vulkan or OpenGL library.
2. The library talks to the kernel through its platform's standard system calls.
3. The kernel routes everything through one central service, the kernel Direct3D layer (`src/Kernel/Dxgkrnl`, `dxgk::Kernel`).
4. That service drives the GPU's `graphics::IGraphicsDevice`, or the CPU renderer when the machine has no usable GPU.

Direct3D 8 to 12 and the main Vulkan path already work this way. OpenGL does not:

| | Direct3D, Vulkan | OpenGL before this work |
|---|---|---|
| Windows entry | `D3DKMT*` in gdi32, which becomes the `NtGdiDdDDI*` system calls | `NtTcosOpenGl` (service 509), private to TheoryCraftOS |
| Linux entry | `/dev/dxg`, `TCOS_DXG_IOCTL_CALL` (the same services) | `/dev/dxg`, `TCOS_DXG_IOCTL_GL`, a separate request format |
| Kernel service | `dxgk::Kernel`: adapters, VidMm, contexts, fences, present | `opengl::GlService` with its own process table, locks and `gl-worker` thread |
| GPU | every Dxgkrnl adapter (virgl, Venus, SVGA3D, Intel Gen9, Radeon, CPU renderer) | only `system_graphics.device()`, through `WebGlAccelerator`, and only for devices that take TGSI (virgl, Venus) |
| No GPU / refused work | the adapter's device becomes the CPU renderer (`register_dxg_node`) | GL's own rasterizer and shader interpreter (host tests' reference only; `src/WebGl/GpuRaster.cpp` belongs to WebGPU) |
| Scheduling | each context is a GPU-scheduler entity, charged to its process | the device gate only; charged to the thread that draws |
| Multi-GPU | every adapter, picked by LUID | the display GPU only |

So on real Intel or AMD hardware, an OpenGL program drew on the CPU even when Direct3D on the same machine ran on the GPU. The system also had two
CPU renderers, two shader paths, two schedulers and two ways of presenting to maintain. These are now replaced: OpenGL reaches Dxgkrnl through D3DKMT on Windows
and `/dev/dxg` on Linux, submits GL command streams on Dxgkrnl contexts of any adapter, and uses `graphics::DxgAccelerator` over DXBC for shaders. A refused
hardware pipeline moves the context once to the CPU-renderer adapter; the old GL rasterizer is compiled only as the host tests' reference.

## Goal

- OpenGL reaches the kernel only through the standard Direct3D kernel services: `D3DKMT*` (`NtGdiDdDDI*`) on Windows, and the same services over
  `/dev/dxg` on Linux. `NtTcosOpenGl` and `TCOS_DXG_IOCTL_GL` go away.
- Every GL draw, clear, copy and query becomes a Dxgkrnl command stream, run on a Dxgkrnl context of an adapter. That runs it on the GPU's driver, or on the
  CPU renderer when the adapter has no GPU.
- GL objects (buffers, textures, renderbuffers, default framebuffers) are Dxgkrnl allocations, kept in VidMm with its budgets and residency.
- The GL state machine stays in the kernel. This is a mega-kernel design, and the same engine (`webgl::GlContext`) also serves the built-in
  browser's WebGL. Only its back end and its transport change.
- What GL reports (`GL_VERSION`, limits, extensions) follows the adapter, the way Vulkan's physical devices do. An adapter that cannot do GL 3.3 offers a
  lower version, not a GL 3.3 that half works.

Out of scope for this design:
- Linux programs that bring their own Mesa and talk DRM on `/dev/dri`. That is the separate "DRM on Dxgkrnl" work listed at the end.
- WebGPU's own accelerator path (`GpuAccel.cpp`). It follows the same plan afterwards.

## Options considered

1. **Move GL to user mode, as a Direct3D-style user-mode driver.** `opengl32.dll` and `libEGL` would hold the state machine, compile GLSL to DXBC, and
   submit Dxgkrnl command streams like `d3d11.dll` and `vulkan-1.dll` do. This matches real Windows ICDs most closely. It means moving about 60,000 lines
   (src/OpenGl, src/WebGl, the generated code) out of the kernel. The in-kernel browser would then need a second copy of the engine or a kernel build of
   it. That works against the mega-kernel goal. Rejected.
2. **Keep the engine, add a new `webgl::IAccelerator` over Dxgkrnl.** This is the smallest change: `GlContext` keeps its CPU-side images and its per-draw
   choice. But `IAccelerator` is draw-at-a-time and copy-in, copy-out. Vertices are assembled on the CPU, and textures are hashed and uploaded from system
   memory. The CPU stays the canonical store, so GL never gets the GPU's speed, and the GL-private rasterizer can never be removed. It is only
   acceptable as a stepping stone.
3. **Keep the engine in the kernel; make GL a Dxgkrnl client with GPU-resident objects (chosen).** GL calls arrive as Dxgkrnl services. Each GL context
   is a Dxgkrnl device plus context. Objects are allocations. Draws are recorded into a `CommandStream` and run by the Dxgkrnl worker under the GPU
   scheduler. Option 2's accelerator is used as phase 1 of this option, so the work ships in steps (see "Phases").

## Design

### 1. Transport: standard D3DKMT services

On Windows, a vendor OpenGL ICD talks to the kernel with exactly these calls: it opens the adapter, creates a device and a context, submits DMA buffers,
and uses escapes for private data. GL does the same here.

| GL event | Windows (`opengl32.dll`, via gdi32) | Linux (`libEGL`, `/dev/dxg` `TCOS_DXG_IOCTL_CALL`) |
|---|---|---|
| Pick the adapter | `D3DKMTOpenAdapterFromHdc` of the window's DC (the monitor's GPU); `D3DKMTOpenAdapterFromLuid` for `WGL_NV_gpu_affinity` later | `EnumAdapters2` and `OpenAdapterFromLuid`; the display adapter by default; `EGL_EXT_device_enumeration` / `EGL_EXT_platform_device` pick another |
| Share group | `D3DKMTCreateDevice`: one Dxgkrnl device per GL share group | same service |
| GL context | `D3DKMTCreateContextVirtual` with client hint `D3DKMT_CLIENTHINT_OPENGL`; the private data says profile, version, flags and the share group's device | same service |
| Commands that wait for nothing | `D3DKMTSubmitCommand` / `D3DKMTRender`: the GL stream (`GlStream.hpp` words), plus the kept uniform and buffer bytes, is the command buffer | same service |
| Commands with a result, or that read or write program memory | `D3DKMTEscape` (DRIVERPRIVATE), new GL op range: `GlExecute`, `GlMakeCurrent`, `GlShareLists`, `GlReadFront` | same service |
| `glFenceSync`, `glClientWaitSync`, `glFinish` | `D3DKMTCreateSynchronizationObject2`, `D3DKMTWaitForSynchronizationObjectFromCpu` | same services |
| Swap | `D3DKMTPresent` with `kPresentTcosPicture` (the Direct3D window-picture path); see 6 | the back buffer's allocation, exported once as a dmabuf (`TCOS_DXG_IOCTL_EXPORT`), goes to the compositor; see 6 |

Notes:
- Dxgkrnl's render path splits on the context's client hint. An OpenGL context's command buffer is a GL stream, given to the GL decoder (`GlApi::run_stream`).
  A Direct3D or Vulkan context's buffer is a `CommandStream`, as today. The GL decoder runs on the `dxg-worker` (`pump_one`) as one submission of that
  context. The scheduler sees and charges it like any other entity. This replaces `gl-worker`, `GlStreamQueue` and `wait_idle` with what Dxgkrnl
  already does for Direct3D: a call that needs queued work done runs it first.
- OpenGL contexts get a larger command buffer than the 64 KiB `kCommandBufferBytes` win32k gives Direct3D contexts. They need 64 KiB of words plus up to
  1 MiB of kept bytes, which is what `kMaxStreamBytes` and `gl_stream_keep` allow today. The size comes back in `D3DKMT_CREATECONTEXT.CommandBufferSize`,
  as on Windows.
- The kept bytes stay what they are today: the only memory the worker reads (`KeptMemory`). A queued stream never reads the program's address space.
- Linux streams get the asynchronous hand-over that only Windows has today, because they now take the same path.
- The 64-byte `WindowsOpenGl.hpp` request, service 509, `TCOS_DXG_IOCTL_GL`, `install_windows_gl` and `install_linux_gl` are deleted once both libraries
  have moved. No compatibility shim is kept, because nothing outside this tree uses them.

### 2. Kernel objects

| GL | Dxgkrnl |
|---|---|
| Share group (`ShareGroup`, `GlObjects`, name tables) | one `dxgk` device; the GL objects stay in the share group, each holding allocation handles |
| Context (`GlApi`, `GlContext`) | one `dxgk` context on that device (a scheduler entity of the process) |
| Buffer object | one allocation (`kAllocVertexBuffer` / `kAllocIndexBuffer` / `kAllocConstantBuffer` / stream-output usage, from the targets it was bound to; re-created with more usages when it is bound to a new kind of target) |
| Texture, renderbuffer | one allocation per texture (all levels and layers), in GL's format where the adapter has it; formats it lacks are converted on upload, as VidMm does for BC |
| Default framebuffer (`GlSurface`) | colour (front and back), depth-stencil, and accumulation allocations; the back buffer is a render target and texture so that present can share it |
| Program | one `dxgk` pipeline per (program, vertex layout, fixed state) key, cached on the program; shaders are DXBC (see 3) |
| Sync object, query | a `dxgk` sync object (fence); `BeginQuery` / `EndQuery` on the context |

Rules carried over from the rest of the system:
- `GlService` keeps one entry per process for the GL names. Its `Process` list moves into an `RcuReader`-read table, because it is read on every request
  and changed only when a process opens or closes GL. Each process's own state stays behind its `kernel::Mutex`.
- An allocation that a queued submission uses is never freed in place. A GL object's delete releases its handles through `dxgk`, which keeps an
  allocation until the work using it has run.
- `process_exited` closes the process's `dxgk` devices, and Dxgkrnl's own process cleanup frees the rest.

### 3. Shaders: GLSL to DXBC

DXBC (`ShaderKind::Dxbc`) is the one shader form every Dxgkrnl adapter takes. Dxgkrnl turns it into the device's form: native functions for the CPU
renderer, TGSI for virgl and Venus, D3D9 tokens for SVGA3D, GCN for Radeon. `ShaderKind::Tgsi` is not used, because the CPU renderer and SVGA3D cannot
run it.

New: `src/WebGl/DxbcTranslator.{hpp,cpp}`, `translate_to_dxbc(const shader::Module& vs, const shader::Module& fs, const DxbcStages&, links, DxbcProgram*,
why, const DxbcLimits&)`. It mirrors `translate_program_to_tgsi` and takes the same inputs: the GLSL front end's `shader::Module`, the generated
fixed-function programs, and desktop GLSL after `GlslDesktop.cpp`. It emits SM 5.0 containers for the vertex, hull, domain, geometry and pixel stages.

Most of the TGSI translator's structure carries over: inlining, the return/continue guards, varyings matched by name, the per-stage copy of inputs, and
the tessellation control-point handling. Things that change because DXBC is a better target:
- Integers and booleans are real 32-bit integers. The 2^24 limit and the "draw goes to the CPU" rule for big integers go away.
- Shifts, `~`, and unsigned arithmetic are native instructions.
- Dynamic indexing uses indexable temporaries (`x#[r]`), not compare-and-select chains.
- `switch` with `continue`, `inverse` of 4x4 matrices, and structure varyings between stages become possible.

GL conventions are handled in the translated code:
- **Y direction.** A GL image keeps row 0 as its bottom row (GL's own storage). The vertex stage before the rasterizer writes `-y` to `SV_Position`, and
  the pipeline's front face is swapped. With that, `gl_FragCoord.y`, `dFdy`, viewport, scissor, `glReadPixels` and texture coordinates are all GL's
  without any further change. The Vulkan driver uses the same trick for its Y-down space. Present shows the image `rows_up`.
- **Depth range.** Clip z of -1..1 becomes `z' = (z + w) / 2` (unless `glClipControl` says zero-to-one).
- **Flat varyings** use the last vertex (GL's provoking vertex) through a new pipeline flag (see 5).
- **`gl_PointSize`, `gl_ClipDistance`, `gl_ClipVertex`** use new Dxgkrnl support (see 5).
- **Alpha test, two-sided colour, fog, user clip planes** are already GLSL in the generated fixed-function programs. They need nothing new.

Uniforms:
- The default block is placed in `cb0` and each uniform block in its own `cbN`, with `std140` layout.
- `glUniform*` writes the context's copy of the default block. It is sent with the draw: as `PushConstants` when it fits the adapter's
  `max_push_constant_bytes`, otherwise as a constant-buffer allocation (see 5).

Tests: `tests/DxbcTranslatorTest.cpp`.
- It runs the translated programs on the Dxgkrnl interpreter (`D3d9Program`) and compares against `shader::Machine` on the same GLSL. This is the
  reference GL uses today.
- Truncation and bit-flip cases for the containers it produces, as the memory-safety rules require for anything Dxgkrnl decodes.
- The piglit shader set (`PiglitShaderTest.cpp`) run through DXBC.

### 4. Draws and command streams

Each GL context records into a `dxgk::CommandWriter` instead of calling `run_draw`:
- Framebuffer changes, `glClear` and the end of a frame end the pass (`BeginPass` / `EndPass`, with clear flags).
- `BindPipeline`, `BindVertexBuffer` / `BindIndexBuffer` (GL buffer objects used in place, with no CPU assembly), `BindTexture` (sampler state inline),
  `SetViewport`, `SetScissor`, `SetTopology` (primitive restart as the strip cut), and `Draw*` / `DrawIndexed*` / `*Instanced`.
- The stream is submitted on `glFlush`, on swap, when a result is needed, and when it is full.

Not every GL draw maps directly onto a Dxgkrnl stream:

| GL draw input | How it is handled |
|---|---|
| Client-memory arrays and indices (no buffer bound) | Copied into the per-binding ring allocation when the draw is recorded (`DxgAccelerator`'s vertex ring). GL's semantics already let the library copy at the call. |
| `glBegin`/`glEnd`, display lists | Already become client arrays in `GlApiImmediate`; same path. Compiled display lists keep their vertices in an allocation. |
| Quads, quad strips, polygons | Triangulated into the ring (as `GlApiDraw` does today), or an index buffer made once per count. |
| Formats the adapter's vertex fetch lacks (doubles, BGRA colours) | Converted into the ring. |
| Selection and feedback modes | Stay on the CPU, which is what every GL implementation does. They only need vertex shading, so `shader::Machine` and the vertex part of `GlStages` stay for them. No rasterizer. |
| Accumulation buffer | A pass that blends from a float allocation. |
| `glDrawPixels`, `glBitmap`, `glCopyPixels` | Textured quads (`glDrawPixels` already borrows two texture units). |
| Line stipple | Shader and geometry-stage emulation; polygon stipple is a fragment `KILL_IF` in the GL accelerator, and wide lines use the device's quadrilateral line mode (polygon `GL_POINT` and front/back fill modes use the device's fill modes). |

### 5. What Dxgkrnl must gain

Under the compatibility-layer rule, these are built as part of the work, in Dxgkrnl and its devices (CPU renderer first, then virgl/Venus, then the
others where their hardware can). Each one is also something Direct3D 10/11/12 or Vulkan needs or can use.

| Missing piece | Why GL needs it | Notes |
|---|---|---|
| **Constant-buffer bindings** (`BindConstantBuffer` op: slot, allocation, offset, size) and per-stage blocks above 128 bytes on every adapter | GL 3.3 requires 1024 default-block components per stage and 12 uniform blocks of 16 KiB. Today the push-constant block is the only constant storage: 4 KiB on the CPU renderer and virgl, 128 B elsewhere. | Direct3D 11 needs the same: 14 buffers of 64 KiB per stage. |
| **Clip distances**: `PipelineDesc::clip_distances`, `SV_ClipDistance` in the DXBC front end, and `kFeatureClipDistances` on the CPU renderer | `gl_ClipDistance`, user clip planes | virgl already has the device bit. |
| **Provoking vertex**: a pipeline flag for "last vertex" | GL's flat shading. `ShaderModuleDesc::tgsi_gl` does this only for raw TGSI today. | Implemented in the GL accelerator: `AccelLimits::provoking_last` follows `kFeature3ProvokingVertexLast`; also Vulkan's `VK_EXT_provoking_vertex`. |
| **Point size**: `SV_PointSize`-style output and point sprites (`gl_PointCoord`) | `gl_PointSize`, `glPointSize`, `GL_POINT_SPRITE` | Implemented in the GL accelerator: `kFeature3PointSize`, vertex `PSIZE` output, fragment `PCOORD` input and `AccelState` point range/origin. |
| **Fill mode `Point`, separate front/back fill modes** | `glPolygonMode(GL_POINT)`, `glPolygonMode(GL_FRONT_AND_BACK)` apart | Implemented in the GL accelerator: `FillMode::Point` (`kFeature3PolygonModes`) and `separate_back_fill` (`kFeature3SeparateFillModes`). |
| **Stream output without a geometry shader** | Transform feedback from the vertex stage | Dxgkrnl can make the pass-through geometry stage itself. |
| **Depth-clip control** | `GL_DEPTH_CLAMP` | Depth clamp is already in 'RST1'. |
| **Kernel clients for in-kernel GL** | The browser's WebGL and the 3D Test window are kernel threads | Reserved process ids, as `CubeRenderer` and the self test already use. The scheduler client is the drawing thread (`kThreadClient`). The `query_sync` cache's pid < 2^32 limit applies. |

### 6. Presentation

- **Windows, a desktop window.** Swap ends the back buffer's pass. It then presents the way Direct3D 11 swap chains do: on the GPU, copy into the window's
  shared render target and texture, raise a fence, and call `D3DKMTPresent` with `kPresentTcosPicture`. The desktop draws the image on the GPU, with no
  read-back.
  - This removes `GlService::swap`'s `ShownPicture` path, `present_shown_locked`, `present_gl_frame`, `set_gl_window_present*` and
    `GlSurface::sync_front`.
  - Presenting into GDI-drawn windows goes through `materialize_locked`, as Direct3D's does.
- **Windows, memory DCs and windows that are not desktop frames.** `opengl32.dll` keeps reading the front buffer, but through `D3DKMTLock` of the
  front allocation, then `SetDIBitsToDevice` as today.
- **Linux.** EGL's window surfaces are dmabufs of `/dev/dxg` already. The default framebuffer's colour allocation is exported as the dmabuf
  (`TCOS_DXG_IOCTL_EXPORT`, as `vk_external.inc` exports Vulkan images, with `TCOS_DXG_IOCTL_EXPORT_SYNC` for the fence). Swap then flips buffers with no CPU copy. `FRONT_TO_BUFFER` is deleted.
- **Single-buffered drawables** present on `glFlush` / `glFinish`, as now.

### 7. GL limits and version follow the adapter

**Implemented (2026-12-25).** `GlApiGet` reads the installed adapter's `AdapterCaps` and `DeviceFeature` bits through `IAccelerator::adapter_caps`
(`DxgAccelerator` copies its `dxgk::AdapterCaps`; the open tests describe a fake adapter's caps), and `GlApiGet` reports the version, limits and
extension list they give (the helper is `src/OpenGl/GlReport.hpp`). Without a described adapter the CPU renderer reports its full GL 3.3 capabilities.

`GlApiGet` reads the adapter's `AdapterCaps` and `DeviceFeature` bits:
- `GL_MAX_TEXTURE_IMAGE_UNITS`, `GL_MAX_VERTEX_ATTRIBS`, `GL_MAX_VARYING_COMPONENTS`, uniform sizes, sample counts, formats.
- The context version: GL 3.3 core and compatibility where the adapter has geometry shaders, instancing, integer and sRGB formats, multiple render
  targets, stream output, occlusion queries and the constant storage from 5. Otherwise the highest version it satisfies, down to 2.1.
- `GL_EXTENSIONS` lists an extension only when every command and every state of it runs on the adapter. The generator already checks the command side.

The CPU renderer satisfies GL 3.3, so a machine with no usable GPU still gets GL 3.3, now on the same software path as Direct3D.

### 8. What is deleted at the end

- `WebGlAccelerator`, `GlAccel.cpp` and `IAccelerator`'s GL users, once WebGL in the browser has moved (done for `WebGlAccelerator`; `GlAccel.cpp` remains as the hardware glue around `IAccelerator`).
  - `IAccelerator` stays only for WebGPU until that moves.
  - `TgsiTranslator.cpp` stays only for WebGPU and `translate_wgsl_to_tgsi`.
- GL's rasterizer (`Raster.cpp`, `FragmentPipeline`, `GlSampler.cpp` for rasterizing). (Isolated to the host tests' `TCOS_TEST_GL_CPU_REFERENCE` reference; WebGPU owns `GpuRaster.cpp` and `GpuSampler.cpp`.) GL's CPU geometry and tessellation stage machines remain for transform feedback capture (and the test reference).
  - `shader::Machine` stays for selection and feedback, and as the test reference.
- The GL-specific `NtTcosOpenGl` service, `TCOS_DXG_IOCTL_GL`, `gl-worker` and `GlStreamQueue`.
- The second scheduler path for GL: GL work becomes Dxgkrnl entity work charged to its process, as `docs/GpuScheduling.md` already wants.

## Phases

Each phase is one change that builds, passes the existing GL tests, and leaves GL no worse on any machine.

1. **Dxgkrnl prerequisites.** Constant-buffer bindings, clip distances, provoking vertex, point size and sprites, point fill, vertex-stage stream output
   (section 5), on the CPU renderer and virgl/Venus, with `DxgkrnlTest` cases and the Direct3D conformance scenes.
2. **GLSL to DXBC.** `DxbcTranslator` with `DxbcTranslatorTest` and the piglit set, run against the Dxgkrnl interpreter.
3. **`DxgAccelerator`: option 2 as a bridge.** An `IAccelerator` over `dxgk::Kernel` with DXBC shaders, installed on the adapter of the display GPU in
   place of `WebGlAccelerator`.
   - GL now runs on Intel Gen9, SVGA3D and Radeon as far as their Dxgkrnl back ends go.
   - The per-draw CPU fallback of today still covers whatever they refuse.
   - This phase alone fixes "OpenGL on real hardware draws on the CPU".
   - Measure Unigine Heaven GL and the 3D Test window before and after.
4. **Transport.** `opengl32.dll` and `libEGL` move to the D3DKMT services and the OpenGL client hint (section 1). Dxgkrnl gains the GL submission type.
   `gl-worker` and the private entries are deleted. Wine's `opengl32` tests and the Linux EGL tests must pass unchanged.
5. **GPU-resident objects and recorded streams.** Sections 2 and 4. Implemented on `DxgAccelerator`: GL buffers are allocations (`create_buffer` /
   `write_buffer` / `destroy_buffer`) bound in place (`AccelStreams`), textures and renderbuffers allocate when their storage is defined, draws and clears record
   into a `dxgk::CommandWriter` stream submitted on flush / result needed / swap / when full, and the `GlService` process list is an `RcuReader` table.
   - GL contexts are tied to the transport's dxgk device and context: `DxgWork` calls the `bind_context` hook after `create_context`, `GlService::bind_context`
     binds a `DxgAccelerator::Bound` view for that process/device/context through `IAccelerator::bind_transport_context`, and the context's draws and streams
     are recorded and submitted there. The GL context is deleted before its transport context is destroyed, so its stream flushes first.
   - Default framebuffer images are named allocations of the surface's accelerator target (`IAccelerator::create_surface` / `swap_surface` / `destroy_surface`):
     `GlSurface::hw_target` creates the front/back colour, depth-stencil and accumulation allocations and `GlContext` draws into that target instead of one of
     its own (`set_default_surface_target`). `DxgAccelerator` enables `AccelLimits::depth_transfer` where the adapter has `kFeature2DepthCopies` and moves target
     depth and stencil and Depth / DepthStencil image planes through Dxgkrnl's depth copy layouts, so CPU and device depth agree after device clears and draws.
     `DxgAcceleratorTest::test_depth_stencil_transfer` covers the transfers and a GL clear-and-draw sequence with CPU fallback draws.
     Where the adapter also has `kFeatureTextureKinds`, `kFeature2DepthTextures` and `kFeature2LayeredTargets`, `DxgAccelerator` enables `AccelLimits::layered_depth`: Depth arrays are
     one allocation (`create_image_layers`, `write_image_layer` / `read_image_layer` through the depth copy layouts), a pass draws or clears one layer with `begin_pass_layers`
     (`AccelAttachments::depth_layer`), and a shadow sampler reads all layers in place.      `DxgAcceleratorTest::test_layered_depth_arrays` covers layer transfers, a per-layer clear,
     a device draw into one layer and a shadow sampler over both layers. Where the adapter also has `kFeatureTextureKinds` and `kFeature2LayeredTargets`,
     `DxgAccelerator` enables `AccelLimits::layered_colors`: colour arrays from `create_image_layers` draw and clear a layer at a time (`AccelAttachments::color_layers`)
     or as a layered pass (`color_layer_counts`, using `begin_pass_layers` for every colour target and the depth buffer), transfer layers through
     `write_image_layer` / `read_image_layer`, and sample as a 2D array. `DxgAcceleratorTest::test_layered_color_arrays` covers layer transfers and clears,
     a single-layer GL clear and draw, a layered GL draw through `gl_Layer`, and array sampling of the layers.
     Mixed-format colour targets and draw-buffer gaps run through `BeginPass`: colour indices of `kNoAllocation` are gaps (`RenderPassBegin::color_target_count`),
     target 0 included, and the kernel accepts them where `kFeature4ColorTargetGaps` is set (the software, virgl, Venus and SVGA3D devices advertise it).
     `DxgAccelerator` sets `AccelLimits::draw_buffer_gaps` and encodes `kNoAllocation` for a null colour target; only a depth-only pass (no colour image) still uses
     an internal blank colour allocation. A legacy `gl_FragColor` broadcast is translated to `COLOR[0 .. image_colors - 1]`. The colour-target limit is the full
     `kMaxColorTargets` (eight) through `AccelLimits::image_colors`, `DxgAccelerator`'s `BeginPass` encoding and the DXBC translator. `DxgAcceleratorTest` checks the
     conformance scenes for mixed targets, gaps, eight draw buffers and `gl_FragColor` stay on the device; `DxgkrnlTest`, `VenusHostTest` and `VmwSvgaGraphicsTest`
     cover leading and interior gaps on the devices.
   - GL sync objects and queries use dxgk fences (`IAccelerator::create_fence` / `signal_fence` / `query_fence` / `wait_fence` / `wait_fence_gpu`): the end of a
     query signals its fence on the context, and `glFenceSync` signals one after the recorded stream. A fence that cannot be made falls back to the previous
     always-signalled behavior.
   - Deleted object handles are released through dxgk; queued submissions hold their allocations, so the queued work still finishes. `process_exited` calls
     `IAccelerator::release_process`, which closes the process's dxgk devices and contexts.
   - CPU-laid-out vertex data (client-memory arrays, quads and polygons) is written into a reusable vertex ring allocation per binding: a wrap
     flushes the stream that reads it, and a larger draw replaces it with a larger ring.
   - Remaining for later phases: share-group default-framebuffer images as exports/present pictures, and removing all CPU
     fallback paths (image copies and texture hashing for layouts the accelerator refuses remain until phase 7).
6. **Presentation** (section 6): the window-picture present on Windows, dmabuf export on Linux.
   - `IAccelerator` gains `surface_buffers` (front/back colour allocation handles, size, format and swap fence), `present_surface` and `read_front`; the old
     `ShownPicture`, `show_target`, `hw_show`, `sync_front`, `GlService::swap`'s picture path, `present_shown_locked`, `present_gl_frame` and `GlPresent` are
     gone. Surface colour allocations are shared (`kAllocShared`) so the window picture and `/dev/dxg` can export them.
   - `DxgAccelerator`: a target's surface keeps a per-surface swap fence and a cached shared window picture allocation (render target + texture, A8R8G8B8) with
     a fence signalled after each copy; `present_surface` records the device copy, flushes, signals the picture fence and calls the window-picture callback.
     `GlService::swap` flips device allocations with no CPU sync and presents the picture for Windows processes; only when the window refuses (or the surface has
     no device allocations) does it read the front back and present pixels. Single-buffered surfaces present on `glFlush`/`glFinish`.
   - Windows: `Win32k::install` registers `pictures::install_gl_present`, which routes the picture through `present_locked` (the D3DKMTPresent
     `kPresentTcosPicture` path). `opengl32.dll` reads a front buffer that is not a shown window picture through `D3DKMTLock` of the front allocation (named
     by the `SURFACE_BUFFER` escape) and `SetDIBitsToDevice`, with the `READ_FRONT` escape as fallback.
   - Linux: `libEGL` gets the front allocation with `SURFACE_BUFFER`, exports it as a dmabuf with `TCOS_DXG_IOCTL_EXPORT` and makes a `wl_buffer` with
     `create_immed`; `libgbm` imports the exported dmabuf into a `gbm_surface` buffer (`tcos_gbm_surface_take_fd`). `FRONT_TO_BUFFER` and
     `DxgBufferFile::copy_image`'s use for GL frames are deleted. `DxgAllocations` lock/unlock and `Win32kDxg` export ioctls accept the GL accelerator's kernel
     allocations/fences.
7. **Retire GL's rasterizer** (section 8).
   - The fallback for a pipeline a hardware adapter refuses becomes Dxgkrnl's: the context is re-created on the CPU-renderer adapter and its objects are
     copied once, and the switch is logged with the reason.
   - The browser's WebGL contexts move in this phase too, as kernel clients.
   - Implemented: `DxgAccelerator` finds the CPU-renderer adapter and, per binding, `IAccelerator::ensure_fallback` creates a Dxgkrnl device and OpenGL
     context on it, copies the binding's targets (colour, depth, front, back, accumulation), images, buffers, shaders and fences once (a depth image cannot
     be locked, so its new allocation starts empty), and logs the reason through `webgl::set_fallback_log`. `GlContext` asks for the switch when the hardware
     adapter refuses a shader, stage or draw. Browser WebGL contexts and the 3D Test's context open a reserved kernel-client process and bind a Dxgkrnl
     device and OpenGL context on the installed accelerator through `IAccelerator::bind_kernel_client`.
   - Implemented: `DxbcTranslator` maps geometry, hull and domain stages (including the device's +Y-down position convention), `DxgAccelerator`
     compiles and binds all five stages and accepts patch and adjacency topologies, and `WebGlAccelerator` is removed; `main.cpp` installs
     `DxgAccelerator` on the display adapter (else the first adapter). A production GL draw no longer falls back per draw to the CPU rasterizer:
     a refusal moves the context once to the CPU-renderer adapter. The host tests compile the old CPU rasterizer only as their reference
     (`TCOS_TEST_GL_CPU_REFERENCE`). Hull shaders that read their own control outputs before `barrier()` use the DXBC hull shadow temporaries;
     reads of output registers after `barrier()` (cross-invocation reads) and user patch outputs written from several invocations are refused by the
     translator (they need cross-invocation storage DXBC hull stages do not have). The exact refusal reason is carried in
     `DxgAccelerator::last_failure()` (with its stage), into the context's `last_refusal` and fallback log, and into `accelerator_log()`; the
     conformance scenes and host tests check the hull refusal reasons and that a refusal on the CPU-renderer adapter does not switch again. The private `NtTcosOpenGl` path was already absent
     (`WindowsGl.cpp` uses D3DKMT and `GlService`).
   - Source isolation: the production build no longer compiles GL's CPU rasterizer. `FragmentPipeline` and the CPU rasterization calls in `GlDraw.cpp`
     compile only with `TCOS_TEST_GL_CPU_REFERENCE` (the host tests' reference). `GlStages.cpp` stays for CPU transform feedback capture (geometry and
     tessellation stages included) and the reference; production rasterization uses DxgAccelerator's stages. `Raster.cpp` is now
     WebGPU's `GpuRaster.cpp`, and `GlSampler.cpp` is split into WebGPU's `GpuSampler.cpp` and the GL host's `GlSamplerHost.cpp` (needed by the hardware
     completeness check and by `shader::Machine` for selection and feedback). `GlAccel.cpp` stays as the hardware glue; only its CPU draw sync helper is
     test-reference-only. Selection and feedback still run the vertex stage on the CPU. Production transform feedback runs the shader machines on the CPU
     for its capture (including geometry and tessellation stages), then draws the captured primitives on the hardware unless rasterizer discard is on.

## Testing

- **Host tests (ASan and UBSan):** `OpenGlTest`, `GlTest`, `GlAccelTest`, `PiglitShaderTest`, `DxgkrnlTest` (also with `DXGK_SLICES=1`), and the new
  `DxbcTranslatorTest`.
- **Concurrency:** a new multi-threaded host test for GL submissions on several contexts and processes through the `dxg-worker`, as the concurrency rules
  require.
- **Conformance:** Wine's `opengl32` conformance tests (`scripts/winetest.sh`), the Linux EGL/GLES tests, and piglit where it runs.
- **QEMU:** the 3D Test window's OpenGL cube, Unigine Heaven's GL renderer, and a GL program on the standard VGA (CPU-renderer adapter), with
  `scripts/qemu-run.py`.
- **Hardware:** the Framework Desktop (Radeon, through `scripts/hil-run.py`, when the user asks for a hardware run) and an Intel Gen9 machine, where GL
  should now leave the CPU.

## Open questions

- **Per-draw fallback after phase 7.** Today a draw the device refuses runs on the CPU with the same result. After phase 7, the unit of fallback is the
  context (it moves to the CPU-renderer adapter). Recommendation: accept this. Programs pick their shaders up front, and Vulkan already refuses at
  pipeline creation. The alternative is to keep `IAccelerator`'s dual storage for ever.
- **Intel Gen9 and V3D** run only fixed shader kernels in Dxgkrnl today. GL on them stays on the CPU renderer until their DXBC back ends grow. That is
  the same limit Direct3D 11 has on them, and this design does not change it.

## Related work, not in this design

- **DRM on Dxgkrnl for Linux.** Real Linux graphics libraries (Mesa, libdrm) use DRM ioctls on `/dev/dri/card*` and `renderD*`. Today a render node exists
  only on virtio-gpu, and it passes straight to the host. Answering DRM, plus a TheoryCraftOS Mesa driver over Dxgkrnl, would let unmodified Mesa
  programs run on every adapter.
- **Venus.** The Vulkan driver's Venus backend and Mesa's venus driver reach the virtio-gpu device without Dxgkrnl (`NtTcosVirtGpu`, `/dev/dri`). Either
  make Venus a Dxgkrnl adapter feature or keep it as a deliberate, documented bypass.
