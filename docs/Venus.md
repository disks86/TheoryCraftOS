# Venus: the host's Vulkan driver for Windows and Linux programs

When the machine is QEMU with `-device virtio-gpu-gl-pci,venus=on,blob=on,hostmem=<size>` (virglrenderer built with Venus, a host Vulkan driver), Vulkan
programs in this OS run on the host's own driver: every call goes to the host as a command of the [Venus protocol](https://gitlab.freedesktop.org/virgl/venus-protocol),
which virglrenderer's `vkr` decodes and calls the host's Vulkan with. There are two ways in, and one kernel object behind both:

| | What runs in the program | How it reaches the kernel |
|---|---|---|
| Our driver's Venus backend | `vulkan-1.dll` (Windows) and `libvulkan.a` / `libvulkan.so.1` / `libvulkan_tcos.so` (Linux), `src/Vulkan` | Windows: `NtTcosVirtGpu` (service 514); Linux: `/dev/dri/renderD128` |
| Mesa's venus driver, unchanged | a Linux program with Mesa's `libvulkan_virtio.so` (and libdrm) | `/dev/dri/renderD128`, Linux's virtio-gpu DRM interface |

## Kernel

* **The device** (`src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu.*`): negotiates `VIRTIO_GPU_F_RESOURCE_BLOB` and `VIRTIO_GPU_F_CONTEXT_INIT`, reads every
  capability set (`capsets()`, `capset_info()`, `read_capset()`), finds the host-visible shared memory region (virtio PCI capability type 8, id 1:
  `VirtioPciDevice::shared_memory`), and has contexts of a chosen type (`create_context(capset)`), blob resources (`create_blob`, `map_blob` into the window with
  `Utility/RangeAllocator.hpp` handing out its pages, `unmap_blob`), 3D resources with guest backing (`create_resource_3d`, `transfer_3d`) and context submissions
  (`submit`, or `submit_async` with a fence that `fence_signaled` / `wait_fence` look at: 32 slots, descriptors `2 + 2 * slot`, so a fenced submission does not hold the
  control queue that the display also uses). The boot log says `virtio-gpu capsets 0x16, context types, blobs, host-visible window 1024 MiB: Venus (host Vulkan) available`.
* **The session** (`src/Graphics/VirtGpu/VirtGpuSession.*`): one opening of the render node, what Linux's `virtio_gpu_fpriv` is. Every DRM and virtio-gpu ioctl a
  render node answers, with Linux 6.12's checks and error numbers: `VERSION` (`virtio_gpu`), `GET_CAP`, `GEM_CLOSE`, `PRIME_HANDLE_TO_FD` / `PRIME_FD_TO_HANDLE`,
  `VIRTGPU_GETPARAM`, `GET_CAPS`, `CONTEXT_INIT` (capset, rings, poll mask, debug name), `RESOURCE_CREATE_BLOB` (guest, host 3D and host 3D over guest pages; host
  blobs are mapped into the window at creation unless `DEFER_MAPPING`), `RESOURCE_CREATE`, `RESOURCE_INFO`, `TRANSFER_TO/FROM_HOST`, `WAIT`, `MAP` (mmap offsets from
  4 GiB), `EXECBUFFER` (every submission fenced; the buffers it names remember the fence; in and out fence descriptors). A buffer object (`Buffer`) is reference counted
  and is the `SharedMemory` of its mappings, so it lives as long as a handle, a descriptor or a mapping holds it. The device behind it is an `IVirtGpuHost`
  (`VirtioVirtGpuHost` over `VirtioGpu`; host tests have a pretend one), set at boot when the virtio-gpu has 3D (`set_system_host`), as Linux has a render node only then.
* **Windows** (`src/Process/WindowsVirtGpu.*`): `NtTcosVirtGpu(ULONG64 args[8])` with `OPEN`, `CLOSE`, `IOCTL` (any of the ioctls above; the answer is Linux's errno),
  `MAP` and `UNMAP` (`src/Process/VirtGpuDevice.h` has the layout). Sessions belong to the process and go when it ends. The fence and PRIME descriptors have no Windows
  meaning and are `EOPNOTSUPP` there.
* **Linux** (`src/Process/LinuxRenderNode.*`): `/dev/dri` with `renderD128` (character device 226:128; dup, fork and SCM_RIGHTS share the session), mmap of
  buffer objects with the host's cache mode, read()/poll() of ring fence events; sync_file descriptors (poll, `SYNC_IOC_MERGE`, `SYNC_IOC_FILE_INFO`,
  `SYNC_IOC_SET_DEADLINE`, taken back as in fences); dma-buf descriptors (size by lseek, mmap, poll, `DMA_BUF_IOCTL_SYNC`, `SET_NAME`, export/import of sync
  files); and the part of `/sys` libdrm reads to find a PCI DRM device (the PCI function with its config space, `/sys/dev/char/226:128`, `/sys/class/drm`,
  `/sys/bus/pci/devices`, with Linux's links). The boot code hands it the virtio-gpu's PCI function (`set_render_node_pci`).
* **Caching.** A host blob's memory is mapped the way the host says (`map_info`: cached, write-combined or uncached; `MemoryCache` of
  `AddressSpace::map_shared`, the PAT bits in `UserPageTables`): VRAM that a host GPU exports comes back write-combined, and write-back cache lines over it
  read stale data.

## The driver's Venus backend (`src/Vulkan`)

The driver has two backends and one set of exported entry points:

* `vk_names.h` (generated) renames every function of the Direct3D backend (the existing driver over the kernel's Direct3D layer) and of the platforms to `dx_vk*`.
  The platform includes it before the Khronos headers.
* `vk_venus.inc` is the Venus backend: the protocol's encoder and decoder (`venus-protocol/vn_cs.h`), the ring (`venus-protocol/vn_ring.h` is the interface the generated
  code calls), the render node, the objects, and the commands that need more than forwarding. `vn_commands.inc` (generated) forwards the rest. `venus-protocol/` is
  the generated protocol (venus-protocol v1.1.3, MIT; see its README).
* `vk_dispatch.inc` (generated, included last by the platform) exports every core 1.0 - 1.3, surface and swapchain function: each calls `vn_vk*` when the process runs
  on Venus and `dx_vk*` otherwise. `vn_procaddr.inc` is `vkGetInstanceProcAddr` / `vkGetDeviceProcAddr` for Venus (core functions up to the instance's or device's
  version, extension functions when the extension is offered or enabled).
* `vn_selected()` decides once per process: Venus when the render node opens and its host offers the Venus context type with the wire format this protocol speaks,
  unless `TCOS_VULKAN_BACKEND=dxg` asks for the Direct3D backend.

What the backend does:

* **Transport.** Each instance opens the render node, makes a Venus context (64 rings, as Mesa does), and a ring of 128 KiB in host shared memory (a blob with blob id
  0). Commands are written to the ring; when the host's ring thread has gone idle it is woken with `vkNotifyRingMESA` through `EXECBUFFER`. A command with a reply
  first points the host at the reply stream (`vkSetReplyCommandStreamMESA`, a shared memory blob that grows to the largest reply) and waits until the ring's head has
  passed it; the ring's lock is held until the reply is decoded. A command stream over 8 KiB (a big command buffer, a shader module) goes in the ring's stream memory
  (a blob kept from one such command to the next and grown when one does not fit: making and dropping a blob is a round trip through the device each) and the ring
  carries `vkExecuteCommandStreamsMESA`. The host's ring thread looks for commands for 10 ms before it goes idle (`VN_RING_IDLE_TIMEOUT_NS`): waking it is a virtio
  kick through QEMU's main thread. Commands whose only failures are running out of memory or a lost device are sent without waiting for an answer, as Mesa sends
  them (`ASYNC_RESULT` in `scripts/gen-vulkan-venus.py`: `vkQueueSubmit`/`2`, `vkResetFences`, `vkFreeDescriptorSets`, `vkResetDescriptorPool`, `vkSetEvent`,
  `vkResetEvent`; by hand `vkResetCommandBuffer` and `vkResetCommandPool`); they answer `VK_ERROR_DEVICE_LOST` once the host has stopped the ring, and the next
  wait reports a lost device. Handles go over the wire as ids the guest chooses: the dispatchable objects carry one after the loader's slot,
  most non-dispatchable handles are the id itself, device memory, command pools and descriptor update templates point at the guest's struct.
* **Instances and devices.** The host's instance has no extensions (surfaces are the driver's) and at least Vulkan 1.1. The backend offers Vulkan 1.3 at most
  (`VN_API_VERSION`; 1.4's host image copy needs host pointers the guest cannot hand over), the host's device extensions that the protocol carries and that need
  nothing the guest cannot do (`kVnDeviceExtensions`, from `DENIED_EXTENSIONS` in `scripts/gen-vulkan-venus.py`: no external handles, host pointers, display or
  present-timing extensions, deferred host operations, ray tracing, descriptor buffers, calibrated timestamps), plus `VK_KHR_swapchain`. `driverID` is
  `VK_DRIVER_ID_MESA_VENUS`, `driverName` "TheoryCraftOS Venus", `driverInfo` names the host's driver, the conformance version is 0. External memory, fence and
  semaphore queries answer "no handle types".
* **Waits** are polled (`vkWaitForFences`, `vkWaitSemaphores`, `vkQueueWaitIdle` with an empty submission and a fence, `vkDeviceWaitIdle`, `vkGetQueryPoolResults`
  with `WAIT`): a blocking call would stop the one ring every thread's commands go through. A waiter (`vn_relax`) yields its CPU and looks again for the first 250 µs
  (`VN_SPIN_NS`), and only then sleeps, 10 µs growing to 1 ms: a reply takes tens of microseconds, and the kernel's shortest sleep lasts most of a millisecond - with
  sleeps from the start, Unigine Heaven's 1200 calls a second spent 8 of every 10 seconds asleep.
* **Memory.** Host-visible allocations are rounded up to pages; on the first map the memory becomes a blob of the context (blob id = its id, mappable and shareable:
  the host exports it and QEMU maps it into the window) and is mapped into the process. It stays mapped until it is freed. Memory the host cannot see does not map
  (`VK_ERROR_MEMORY_MAP_FAILED`). Unmapping a blob costs 50 to 100 ms (QEMU 9.2 to 10.0 hold back every virtio-gpu command until the mapping is gone), so freed
  memory that is mapped and was allocated plainly (no dedicated, imported, exported, zero-initialized or capture-replay allocation; `VkMemoryAllocateFlagsInfo`'s
  device mask and device address bits are kept as part of the key) is kept by the device, still mapped, and taken over whole by the next plain allocation of the
  same memory type, page-rounded size and flags (`vn_memory_keep`): at most 16 allocations and 64 MiB, none over 16 MiB, the oldest freed for real first. An
  allocation the host refuses for want of memory frees what is kept and is tried again; `vkDestroyDevice` frees the rest. Freeing such memory went from about
  57 ms to under 1 µs (venustest's memory churn).
* **Command buffers** are recorded into a stream of their own and sent at `vkEndCommandBuffer`.
* **Descriptor update templates** are the guest's: `vkUpdateDescriptorSetWithTemplate` and the push-descriptor variants become the writes they stand for.
* **Private data** of objects the host knows goes to the host by id; swapchains keep theirs in the guest.
* **Presentation.** A surface is the platform's (the same object on both backends). A Venus swapchain has the host's images (`TRANSFER_SRC` added) and, behind them, a
  swapchain of the Direct3D backend on the same surface, on a hidden instance and device of that backend. Acquire takes the Direct3D swapchain's next image and
  signals the program's semaphore or fence with an empty submission. Present copies the image on the host into a buffer the guest maps (waiting for the program's
  semaphores), then the guest copies it into the Direct3D swapchain's image and presents that. So every surface kind works (Win32, Wayland, X11, headless) with one
  copy of each frame through guest memory.
* **The device's LUID.** `VkPhysicalDeviceIDProperties` / `VkPhysicalDeviceVulkan11Properties` report `deviceLUID` = the LUID of the kernel's adapter the device is (the
  virtio-gpu: the first accelerated adapter of PCI vendor 0x1AF4, else the first accelerated one, else the first; `vn_adapter_luid`), `deviceLUIDValid` and node mask 1 - not the
  host's, which names a GPU nothing in the guest knows. DXGI's adapters and Direct3D 12's devices have the same LUID, so a program's bundled DXVK or vkd3d-proton (its own dxgi.dll
  over Vulkan, or this system's dxgi.dll) matches a DXGI adapter to its Vulkan device as on Windows. The Direct3D backend is Vulkan 1.0 without
  `VK_KHR_get_physical_device_properties2`, so it has no `deviceLUID` to report; the kernel's own Vulkan (`VN_NO_PRESENT`) keeps the host's.

## The kernel's 3D device on Venus

Everything in the kernel that draws goes through one `graphics::IGraphicsDevice` per GPU (the render node, `src/Graphics/RenderNode.hpp`): the Direct3D layer
(`src/Kernel/Dxgkrnl`, so Direct3D 9 / 10 / 11 / 12 and DXGI), OpenGL and WebGL / WebGPU (`DxgAccelerator`, whose DXBC shaders Dxgkrnl turns into each device's form: TGSI for virgl), the desktop's 2D renderer and
compositor, the windows of Wayland and X11 clients, and the Vulkan driver's Direct3D backend. On QEMU's virtio-gpu that device is now **`VenusDevice`**
(`src/Graphics/Graphics3D/Venus`) when the device offers Venus, and `VirglDevice` (virglrenderer's OpenGL, TGSI) when it does not.

* **The kernel's own Vulkan** (`KernelVulkan.h`, `KernelVulkan.c`, `KernelVulkanOs.cpp`): the driver's Venus backend, `vk_venus.inc`, compiled into the kernel without
  presentation (`VN_NO_PRESENT`), over a render-node session of the kernel's own (`graphics::virtgpu::Session`, the same object `/dev/dri/renderD128` hands a program; its
  ioctls take kernel pointers, its host blobs are where the kernel already maps the host-visible window). The kernel calls it through one table (`tcos_kernel_vulkan()`,
  the list is `TCOS_KVK_PROCS`). `VenusContext` makes the instance, picks the first Vulkan 1.3 device with a graphics and compute queue, and enables what the host has of
  Vulkan 1.0 - 1.3 and of transform feedback, conditional rendering, custom border colours, conservative rasterization, depth clip, 8-bit indices, line rasterization,
  vertex attribute divisors, the provoking vertex, robustness2 (null descriptors), depth bias control and sample locations.
* **Shaders**: TGSI is the language every hardware path of the kernel writes (the Direct3D layer's `D3d9Tgsi.cpp`, the GL translator, the built-in shaders), so the device
  compiles TGSI to SPIR-V 1.5 (`TgsiText.*` reads it, `TgsiSpirv.*` with `Spirv.*` writes the module). Registers are untyped vec4s of 32-bit words bit-cast per opcode;
  immediates keep their bits; comparisons give TGSI's ~0 / 0 or 1.0 / 0.0; structured control flow maps onto SPIR-V's; `KILL` is a demote (derivatives after it work).
  One descriptor set: the constant buffer at binding 0, texture units as sampled images and samplers, and each stage's storage buffers, images and typed buffer views at
  bindings of its own (the Direct3D layer numbers them per shader). The things virgl's GL host does by itself are told explicitly: `ShaderModuleDesc::tgsi_gl` (the GL
  translator's images are GL's rows bottom first: DDY runs up, flat varyings take the last vertex) and `DeviceInfo::d3d_sample_order` (Vulkan's standard sample positions
  are Direct3D's, so the Direct3D layer's TGSI does not turn 4x sample indexes around as it does for virgl).
* **Pipelines** keep a variant per binding shape (`VenusVariantKey`: the value types of the bound textures and typed views - a SPIR-V sampled type must match the format -,
  the storage images' formats, the attachments' formats and samples, the topology, the patch size). The Vulkan state is VirglDevice's semantics (`alpha_blend` is
  SrcAlpha / InvSrcAlpha with alpha One / InvSrcAlpha, independent blend falls back to no blending, a depth write without a test passes everything, the hull's tessellator
  settings rule the domain's, the tessellation domain origin is GL's lower left, all sixteen viewports are set with the ones past those given repeating the first).
  A pipeline without multisampling on a multisampled target puts every sample at the pixel centre (VK_EXT_sample_locations): "all or nothing by its centre".
  A normalised depth format's bias on the D32F buffer is a float bias of 1 / (2^n - 1) (VK_EXT_depth_bias_control).
* **Resources**: buffers are host-visible coherent memory the kernel maps (IBuffer::map is that memory); images are device-local, optimal and always in the GENERAL layout;
  CPU transfers go through a staging buffer, 0xAARRGGBB words or WidePixels' Vec4s, rows top first (Vulkan's own order: there are no flips anywhere). R8G8B8A8 images and
  8-bit storage images are RGBA with red and blue turned around on the CPU, as on virgl.
* **A command buffer writes the host's commands as it is recorded** (`VenusCommands`, `VenusSubmit.cpp`). There is no list of recorded commands and no
  second pass over them: a bind is kept as state, and a draw writes its pipeline, descriptor set, dynamic state and draw call into the Vulkan command
  buffer of the recording's **slot** (`VenusSlot`: that command buffer and one that runs ahead of it, a fence, the chunks of constant blocks, the query
  pools and where their results are copied, the stream output counters). The first command takes the slot (`VenusDevice::acquire_slot`), `submit()` ends
  the command buffer and gives it to the queue (`finish_slot`), and the slot is the device's until the GPU is through with it. Four submits may be pending
  (`kSubmitSlots`: the recording after that waits for the oldest); recordings open at the same time - each thread's - have a slot each, up to `kMaxSlots`.
  A command the device refuses (VirglDevice's refusals) fails the submit as before: the first refusal's line is kept, the commands after it are dropped,
  and `submit()` runs what came before and returns false. Before this a draw was written four times on its way to the host - by d3d11, by d3d12 into the
  kernel's stream, by the kernel into a `CommandRecorder` list, and by a replay thread from that list into Vulkan -; the last two are one step now, and
  the replay thread (with the hand-over, the waits for it and its copy of every command and constant block) is gone. The other devices still record with
  `CommandRecorder`. What follows from writing at once: state the recording reads is read when the command is called, not at the submit (a buffer's
  stream output fill, so two open recordings must not append to one buffer); a recording that uses up its eight chunks of constant blocks or the
  descriptor sets runs what it has before going on (`flush_midway`), so that part has run even if the recording is given up afterwards; a recording given
  up still names its pipelines until `begin()` or its destruction, so they outlive it; and a 33rd recording open at the same time is refused.
* **What recordings on several threads share** is locked where it is kept, since recording is no longer one thread's work under the queue's lock: the
  pipelines' variants and descriptor sets and the descriptor pools (`VenusDevice::pipeline_lock`), an image's views and the samplers (`objects_lock`), the
  resolve pipelines, scratch images and the shading-rate attachment (made once under a lock of their own, and kept), the slots and the device's memory
  window (the queue's lock, taken only for the moment a slot or memory is asked for). A bound texture's view and sampler are looked up by the first draw
  that uses the binding and kept while it stays bound.
* **Descriptor sets are kept by what they hold** (`VenusPipeline::set_for`, `SetCache`): a variant's sets are found by a hash of their writes - views,
  samplers, the constants' ring -, so a draw whose bindings some set already holds (the material of an earlier draw, or of the frame before) gets that
  set and nothing is written; only a set no recording and no pending submit uses (`users`, a bit a slot) is written again, and only once the variant has
  1024 (`kKept`). A set that names a buffer view or a storage buffer is written for its draw alone (those live no longer than the recording, or may be
  destroyed while the set is kept), and when an image destroys its views the device's set epoch moves on (`views_destroyed`), which takes every set
  written before out of the lookup - a view's handle may be given to another view. Heaven's Direct3D 11 wrote 377 sets a frame (3 770 descriptors,
  each a command the host decodes); it writes 1.4 now and finds the rest written. The frame rate did not change with it (141.7 and 140.7 FPS as a pair):
  the program's own thread is what limits Heaven, not the kernel's stream thread or the host.
* **What the device did** is counted (`venus_work_counts`, printed by the autorun: draws, sets written and found written, descriptors, sets bound,
  constant blocks, submits, waits for a slot and for a fence).
* **Vertex reads are bounded by the host** (`robustBufferAccess`, enabled when the host has it): the device says so (`kFeature3BoundedVertexReads`), and the
  Direct3D layer then does not read a draw's indices to check them against the vertex buffers.
* **submit()** ends the recording's command buffer (nothing outlives a submit; a pass resets the pipeline) and submits it, with a command buffer ahead of it that
  resets the query pools the recording counts in and copies in the buffer and image writes that did not wait for the submits before (`stage_write`). A caller
  that waits (`submit_finish`, outside the scheduler's gate) waits for the submit's number in the feedback word, so it is as synchronous as the interface says -
  unless the command buffer allows otherwise (`ICommandBuffer::defer_completion`, which the
  Direct3D layer's command buffers do: it reaches allocations only through `map()`, `read_back()` and the images' calls). A submit without stream output or a
  disjoint-clock query is left running: whoever takes the queue's lock waits for it (`settle_locked`: the next submit, an upload or readback, `map()`,
  `read_back()`, the destroys, a count asked of its command buffer), then counts its queries into its command buffer (`VenusQueryReadback`, before the next submit
  resets the pools) and lets go of its buffer views and descriptor sets. What the GL translator needs is offered as on virgl (`DeviceLimits::depth_bias` - glPolygonOffset as
  Vulkan's depth bias, for the polygon mode the pipeline draws in -, `sampled_depth`, `stencil` with D32_SFLOAT_S8_UINT), and the kernel's choice of Venus
  compares those limits too. The GPU works while the CPU records the next list. The device's format properties are asked
  for once when it opens (`VenusContext::format_properties`). Each pass, dispatch and storing draw is fenced off by a full memory barrier (what GL gives virgl
  implicitly). Constants go into the slot's chunks of constant blocks (8 MiB each, up to eight, made as recordings need them) bound with a dynamic offset (960 rows of push block, then the samplers' comparison rows, the rasterizer's row and
  the system row: more than any push constant range); of each block only the rows the pipeline's stages declare (`declared_constant_rows`, shared with virgl) and the device's rows are written. Bound constant buffers (`kFeature3BoundConstantBuffers`: TGSI's `CONST[n + 1]`, the Direct3D layer's and OpenGL's uniform blocks) are uniform-buffer
  descriptors of their own per stage and slot (`binding_bound_constant`), written from the storage slot `constant_buffer_base + n` (a zero buffer where nothing is bound). A recording
  that fills all eight chunks, or finds the host out of descriptor sets, runs what it has at that point (`flush_midway`) and goes on. Queries are segmented per kind as on virgl (one query of a kind at a time), timestamps are
  host ticks times `timestampPeriod`; stream output is transform feedback whose counter is seeded with the binding's offset, so appends across draws and pipelines work;
  resolves are vkCmdResolveImage (through a scratch image and a blit when the formats differ), a rendering resolve from sample 0 for depth, and an internal TGSI pipeline
  for the least or greatest sample.
* **Gap pass 4** (Direct3D's later state): the planes of depth images and whole subresources of depth and multisampled images (`kFeature2DepthCopies`: copies of
  each aspect through the staging buffer, `vkCmdCopyImage`), copies of samples (`kFeature2SampleCopies`), a magnification filter of its own
  (`kFeature2SeparateFilters`), min / max reductions (`kFeature2SamplerReductions`, samplerFilterMinmax), Direct3D's line modes (`kFeature2LineModes`:
  VK_EXT_line_rasterization's smooth lines for alpha-antialiased ones, rectangular lines 1.4 and 1.0 pixels wide for the quadrilateral ones), the depth bounds test
  (`kFeature2DepthBounds`, dynamic state), a stream output binding's end (the transform feedback binding's size), and pipeline statistics that leave out a
  stand-in pixel shader (`stand_in_fragment`: the draw has a statistics segment of its own whose PsInvocations are not added).
* **Gap pass 5** (Direct3D 12's optional rasterizer features and tiled resources), each offered only where the host's Vulkan has what it takes (`VenusCaps`):
  * programmable sample positions (`kFeature2SamplePositions`, ProgrammableSamplePositionsTier 2): VK_EXT_sample_locations' dynamic locations - Direct3D's sixteenths
    from the centre as Vulkan's 0 .. 15/16 from the corner, a quad's patterns as a 2 x 2 grid - in a variant of the pipeline (`kVariantSampleLocations`) for the draws
    whose pass has the positions' sample count; it needs variableSampleLocations, a 2 x 2 grid for one sample and every offered count, and depth images are made
    SAMPLE_LOCATIONS_COMPATIBLE_DEPTH;
  * view instancing (`kFeature2ViewInstancing`, tier 2): the CPU renderer's draw loop (the kernel draws once for each view). The view, and what is added to the
    primitives' viewport and layer, are the constant block's system row (`kVenusSystemRow`, after the samplers' comparison rows): SV_ViewID is `DCL SV[7], VIEWINDEX`
    in every stage, and with offsets (`kVariantViewOffsets`) the last stage before the rasterizer adds them to the layer and viewport it writes, or writes them;
  * barycentrics (`kFeature2Barycentrics`): VK_KHR_fragment_shader_barycentric - `BARYCENTRIC, PERSPECTIVE / LINEAR` inputs (BaryCoordKHR / BaryCoordNoPerspKHR),
    and GetAttributeAtVertex as per-vertex fragment inputs (`DCL IN[][a]`, PerVertexKHR; the input's other reads are vertex 0's, which a nointerpolation input is);
  * coordinates in texels (`kFeature2UnnormalizedCoordinates`): not Vulkan's unnormalized samplers (no offsets, no array views, no gathers): a normalised sampler of
    the view's first level alone (min and max level 0), and the shaders divide the coordinates - and a TXD's gradients - by that level's size (`CompileOptions::
    unnormalized_units`, from the variant key's bound samplers);
  * residency feedback (`kFeature2TileResidency`: Direct3D 12's tiled resources tier 4, Direct3D 11's tier 3): `IImage::set_residency` makes the image a sparse one
    the first time (VK_IMAGE_CREATE_SPARSE_RESIDENCY, the host's standard block shapes, which must be Direct3D's tiles and whose mip tail must start at Direct3D's
    packed levels) and binds each tile's block - and each slice's tail - where the memory manager says it is mapped (vkQueueBindSparse, waited for); unbound texels
    read zero (residencyNonResidentStrict). The memory manager now pushes the residency before it uploads the contents, so the tiles bound anew get them. The shaders'
    lookups between `SPARSE_BEGIN [clamp]` and `SPARSE_END status` are OpImageSparse* ones, with the clamp as MinLod (the larger of it and an explicit level), and
    the status is 1 when every texel was resident (OpImageSparseTexelsResident);
  * coarse shading (`kFeature2ShadingRate`): VK_KHR_fragment_shading_rate with the pipeline's, the primitive's (`SHADINGRATE` output: PrimitiveShadingRateKHR) and an
    attachment's rate, the combiners as Direct3D's (SUM is MUL), SV_ShadingRate in the pixel shader (ShadingRateKHR), the shading-rate image's 16-pixel tiles blitted
    into an R8_UINT attachment of the host's texel size before each rendering that reads it (`VenusDevice::rate_attachment`, one image for the largest target). On a host
    whose coarse pixels stop below 4x4 (RADV: 2x2) the device also says `kFeature3CoarsePixels2x2Only` (DeviceFeature3 bit 23), and d3d12.dll reports tier 2 with
    AdditionalShadingRatesSupported FALSE: the host makes 2x4, 4x2 and 4x4 into 2x2, as Direct3D does then.
  Results after gap pass 5 (RADV RX 9070 XT): emulator `VENUS=1` and QEMU Venus d3d12test 6286/0 (with coarse shading), d3d11test 530/530, d3d9test 166/166; QEMU virgl unchanged
  (5821/0, 520, 166); VenusHostTest 122 Direct3D scenes the same (the coordinates-in-texels scene is no longer refused) and the shading-rate checks; TgsiSpirvTest 450/0.
* **present()** copies the image, on the GPU, into a buffer of host-visible memory. That memory is a blob resource of the virtio-gpu already (it is mapped), so
  the scanouts are pointed at it (`SET_SCANOUT_BLOB`, B8G8R8X8, rows a width apart; each monitor of a layout at its rectangle) and a frame is one
  `RESOURCE_FLUSH`: no pixel comes through the guest, which is what a swapchain gives DXVK and zink (`VirtioGpu::show_host_pixels`, the boot log says "the
  screen shows the 3D device's memory"). The 2D screen takes the scanouts back when something draws on it (the console, a panic) or the buffer goes
  (`forget_host_pixels`), and the next frame points them at the blob again. Where that cannot be - an image whose red and blue are turned around, an image
  that is not the screen's size, a host that has no dma-buf of the memory (QEMU answers the command with an error: said once, and not tried again for that
  buffer) - the frame is copied into the virtio-gpu's 2D screen as before (`blit` + `present` of the display driver), one copy through guest memory per frame.
  It is one buffer, drawn into while it is shown: a host window that repaints in the middle of the copy shows part of the new frame early.
* **Which device** (`RenderNode::build_venus`): with `TCOS_GPU_BACKEND=AUTO` (the default) the Venus device is used when it opens, draws the self-test picture and offers
  every feature and limit that a virgl device on the same host would (a virgl device is made for the comparison and given back) and the host has every extension the
  device needs to do those features as virgl does (`VenusDevice::parity_gaps`: robustness2 null descriptors, the last-vertex provoking mode, depth bias control's float
  representation, sample locations for every offered sample count, custom border colours, vertex attribute divisors including zero, depth clamp); the boot log says
  which and why ("chosen (it does everything virgl does here)", or "virgl kept (Venus lacks features ... / ..., extensions ...)").
  `TCOS_GPU_BACKEND=VENUS` takes Venus whenever it works, `VIRGL` never. The scripts take `GPU_BACKEND=` (`tests/venus_qemu.sh`) or `GPU=venus` (`tests/d3d12_qemu.sh`).

What stays on virgl, and why:

* **Everything, on a virtio-gpu without the Venus capset** (QEMU without `venus=on`, or a virglrenderer built without Venus): `VirglDevice` is the only 3D device there.
* **Everything, when AUTO finds Venus short of virgl** on that host (a missing feature, limit or one of the extensions above; the boot log names it), or with
  `TCOS_GPU_BACKEND=VIRGL`.
* With Venus chosen, no path draws through virgl: Direct3D 9 - 12, OpenGL, WebGL / WebGPU, the desktop and compositor, Wayland and X11 windows and the Vulkan driver's
  Direct3D backend all use `VenusDevice`, and user-mode Vulkan programs use Venus directly through the driver's Venus backend, as before. Two things remain of the virgl
  side: the AUTO comparison makes a `VirglDevice` for a moment (no context, nothing drawn) to read its `info()`, and the screen is still the virtio-gpu's 2D scanout
  resource that `present()` copies into (2D virtio-gpu commands, not virgl).

Testing:
* `tests/run_host_tests.sh TgsiSpirvTest`: every TGSI text of the built-in shaders, the GL conformance scenes and the Direct3D conformance scenes is read and compiled, and
  each module passes `spirv-val --target-env vulkan1.3`; damaged texts are refused without reading out of bounds.
* `tests/run_host_tests.sh VenusHostTest`: the Venus device on the **build host's** Vulkan (the table filled from the host's loader, `tests/VenusHostVulkan.inc` from
  `tests/gen_venus_host_vulkan.py`) runs the Direct3D and GL conformance scenes against the CPU renderer, in seconds and without QEMU (`VENUS_SCENE=`, `VENUS_DUMP=1`).
* `tests/venus_qemu.sh` and `GPU=venus tests/d3d12_qemu.sh <program>` run in the guest, where the boot's conformance runs on the device as well.
  (`GPU_BACKEND=AUTO` tests the choice; `GPU=virgl` the same programs on virgl.)
* Results (QEMU 11.1, virglrenderer 1.3, host RADV on an RX 9070 XT): on the Venus device d3d12test 4816/0, d3d11test 465/465, d3d9test 166/166, d3dsharetest
  across processes 594/0, opengltest 51/0, vulkantest 2520/0, venustest 133/0, the Linux vulkantest 143/0, and the desktop draws; on virgl with the same tree
  d3d12test 4831/0, d3d11test 462/462, d3d9test 166/166, opengltest 51/0 (the counts differ where a test checks what only one device offers). The emulator with
  `VENUS=1 tests/emulated_dx.sh` runs the Direct3D video, encode and sharing tests on the device: all pass.

## Regenerating

* The protocol: `scripts/gen-venus-protocol.sh <venus-protocol checkout>` (python with mako).
* The command layer: `scripts/gen-vulkan-venus.py <venus-protocol checkout>` (reads its `xmls/vk.xml`), after adding or removing a Direct3D-backend function too (the
  rename header lists them), then `scripts/gen-vulkan-exports.py`.

## Testing

* `tests/venus_qemu.sh [program]` boots the kernel under QEMU with Venus and runs `tests/windows/<program>.c` (default `venustest`: the host's devices, memory, big
  command buffers, waits, compute through a template, images, timestamps, private data, the proc-address rules); run it through a short symlink to the checkout.
* `tests/run_host_tests.sh LinuxRenderNodeTest`: the render node and the session over a pretend device.
* `VENUS=off` runs the same machine without Venus (the Direct3D backend), `LINUX=1` a Linux program (`tests/linux/<program>.c` over `libvulkan.a`).
* Results (QEMU 11.1, virglrenderer 1.3, host RADV on an RX 9070 XT and a Ryzen 7800X3D's iGPU): `venustest` 133/0, `vulkantest` (Windows) 2520/0 on Venus,
  the Linux `vulkantest` 143/0 on Venus; `LinuxRenderNodeTest` 5813/0. With Venus off `vulkantest` is 2520/6 since the Direct3D gap-pass merges (the `cs_add`
  dispatch's submit fails on the virgl and the software adapter alike; it was 2520/0 before them and is not a Venus matter).
* The host's log (virglrenderer's `vkr: ...` lines, which name a command the host could not decode) is QEMU's standard error: `$TMPDIR/tcos-venus-qemu/qemu-err.txt`.

Host facts learned on the way: `vkGetDeviceQueue2` must carry `VkDeviceQueueTimelineInfoMESA` with a ring index of its own (1 .. 63) or the host stops the
context; virglrenderer 1.3's `vkr` has no private data at all (the guest keeps it, as Mesa does); `vkr` adds the export information to host-visible
allocations itself.

## Gaps

* Mesa's own venus driver has not been run in the guest yet (no Mesa build for this OS here): the render node, `/sys` and the descriptors are checked by the host
  test and by our driver's Linux backend, not by Mesa.
* `libvulkan.so.1` / `libvulkan_tcos.so` need lld to link, which this build host does not have now; `libvulkan.a` is what the QEMU test uses.

* No DRM sync objects (`DRM_CAP_SYNCOBJ` is 0; the syncobj ioctls answer `EOPNOTSUPP`, `EXECBUFFER` with sync objects `EINVAL`): Mesa uses its simulated ones over the
  fence descriptors then.
* Linux differences of the render node: `chdir()` into `/sys` or `/dev/dri` is `ENOENT` (open, stat, getdents and `openat` work); `PRIME_FD_TO_HANDLE` of a
  closed descriptor is `EINVAL` (Linux: `EBADF`); a sync_file's `timestamp_ns` is when the guest first saw the fence signaled; a buffer keeps one fence, so
  several pending in fences are waited for on the spot; `/sys` attributes are read-only (no synthetic uevents), the PCI path has no bridge levels; a
  `CONTEXT_INIT` that fails part way keeps none of its parameters.
* No cross-device resource sharing (`RESOURCE_ASSIGN_UUID` is not negotiated: QEMU has no other virtio device to share with).
* The driver's backend: Vulkan 1.4 and the denied extensions above are not offered; one ring per instance (Mesa has one per thread); creation calls and
  `vkAllocateDescriptorSets` wait for their reply (Mesa sends some of them without waiting, keeping the pools' room itself); a waited-for command reaches the host
  only after the commands before it, through the one ring; presentation copies each frame through guest memory instead of handing the host's image to the display.
* The application's allocation callbacks are not used (as in the Direct3D backend).
* The host's memory window limits host-visible memory that is mapped at once (QEMU's `hostmem`).

Gaps of the kernel's Venus device:

* Only one submit is left running at a time (one main command buffer): the next submit waits for the last, so the CPU and the GPU overlap but two submits never
  queue up. A command buffer that does not allow it (`defer_completion`), and one with stream output, is waited for in submit(). `map()` waits for a running submit
  even for a buffer it does not use. Every creation call (images, pipelines, descriptor sets) is a round trip to the host. A pipeline's first draw with a new binding
  shape compiles a variant on the host.
* present() shows the frame from the host GPU's memory (a blob scanout of the staging buffer) only when the host's display is known to show such a scanout:
  QEMU answers `SET_SCANOUT_BLOB` with success for every display, but its SDL window then shows nothing and keeps its last picture, and the guest cannot see
  which display it has. Whoever starts QEMU says so with the fw_cfg file `opt/org.theorycraftos/blob-scanout` holding `1` (`hardware::QemuDisplay`): the run
  targets pass it for the GTK, egl-headless and D-Bus displays, and `scripts/qemu-run.py` when it swaps the window for egl-headless. Without the file (the SDL
  window, QEMU started by hand) the frame is copied through guest memory into the virtio-gpu's 2D screen, which every display shows.
* Images are always in the GENERAL layout (no compression a driver keeps for attachment layouts); barriers are full memory barriers at every pass, dispatch and storing
  draw, not the narrow ones Vulkan allows.
* As on virgl: depth resolves to the least or greatest sample are not offered (`kFeatureResolveModes`).
* Coarse shading at 8 samples: RADV shades every pixel (its coarse pixels take 4 samples at most), where Direct3D's rule allows 2x1.
* Residency feedback is the host's footprint (the texels the hardware reads, which may include ones a linear filter weighs 0 - the CPU renderer leaves those out); an
  image whose format's block is not Direct3D's tile, or whose mip tail does not begin at Direct3D's packed levels, keeps no residency (`set_residency` is false: its
  lookups report everything resident); sparse volumes cannot be render targets (no 2D-array view of a sparse 3D image).
* What the host's Vulkan lacks is not offered (each feature follows `VenusCaps`); a host without `VK_EXT_sample_locations` refuses pipelines that turn multisampling off on
  a multisampled target, one without `VK_EXT_depth_bias_control`'s float representation the depth bias of normalised depth formats, one without
  `VK_EXT_provoking_vertex` the GL translator's flat varyings. AUTO keeps virgl on such a host (`parity_gaps`); `TCOS_GPU_BACKEND=VENUS` takes Venus anyway.
