# virtio-gpu: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu` (manifest `Driver.unit`, name `Vgpu`, registered as `virtio-gpu`,
namespace `hardware::virtio_gpu`, file and class prefix `Vgpu`) drives the paravirtual virtio-gpu device over both of its transports,
virtio 1.x PCI (1af4:1050) and virtio-mmio (devicetree `virtio,mmio` with device ID 16). It is built for every kernel image (`arch: all`).
It is written from [docs/Hardware/Virtual/VirtioGpu.md](../../Virtual/VirtioGpu.md) and its companions, against the contract of
[docs/Hardware/DriverArchitecture.md](../../DriverArchitecture.md), and is checked against a device model written from the same document
(`tests/FakeVgpuDevice.hpp`). **It has never run on QEMU, crosvm or any other virtio-gpu implementation**: everything below is validated
against the model only. Implementation pass 6 of at most 6, then wave-2 passes 1 and 2, are done: transports with MSI-X on PCI, virtqueues, the command engine, bring-up
and teardown, capset list and GET_CAPSET with its cache, display information, EDID, configuration events, suspend/resume, the 2D resource
commands with the section 9/12 policy, the mode lists of section 12, the hardware cursor, the upper display interface (`display()`: a
`FramebufferGpu` with the scanouts as `IMonitorSource` connectors), 3D contexts with ring fences, 3D resources and transfers, SUBMIT_3D,
blobs with the host-visible window, SET_SCANOUT_BLOB and ASSIGN_UUID, the virgl/Venus/DRM capset layouts, the virgl command-stream
encoder, the section 16 quirks review, the DRM native-context transport with the msm, amdgpu, i915 and asahi request layouts, and the
Venus transport (rings in shared memory, CPU-fence ring 0, queue rings, device-memory blobs) with the Venus command encoding, virgl video
(the codec and buffer commands, the Mesa/host numbering translation, picture descriptors), cross-domain contexts (capset 5) and the
gfxstream address-space-graphics transport (capset 3) with the GLES, renderControl and Vulkan packet encoders are implemented and pass the
unit check. Wave-2 pass 1 added the upper 3D interface: `graphics_device()` returns a `graphics::IGraphicsDevice` over a virgl context
(`VgpuGraphicsDevice`, x86-64 image only, O3). Wave-2 pass 2 added the device side of the DRM uAPI of section 17
(`VgpuVirtGpuHost`, a `graphics::virtgpu::IVirtGpuHost`, O4), through which `graphics::virtgpu::Session` (the render node) and the
kernel's Vulkan (Mesa's Venus driver over a Session) reach the unit; offering it as the system's render-node host is integration request
R5. The rest of the 3D part is reached through `vgpu_parts()` (`VgpuRegistration.hpp`). Every checklist item is done or an open gap.

## Existing code: gap list (contract section 2.2, row "EXISTING DRIVER")

The tree already had a virtio-gpu driver before the unit. It stays where it is and keeps driving the x86-64 boot display through
`GpuPool`'s own vendor table; the unit does not replace or edit it.

| Existing file | What it has | What it lacks against the document (what the unit adds) |
|---|---|---|
| `Hardware/Bus/Virtio/VirtioPciDevice` | PCI capability walk, status handshake, queue setup, x86 MSI-X | Bound to raw x86 MMIO and the local APIC (not `IRegisterSpace`, cannot be driven by `tests/RegisterModel.hpp`); a 32-bit accepted-feature word (bits 33+ such as ACCESS_PLATFORM cannot be accepted); reset is not polled back to 0; no virtio-mmio at all (the transport of every Arm and RISC-V virtual machine); no shared-memory region bounds check against the BAR; no configuration-generation retry. The unit has its own transport (`VgpuTransport`) over the shared layer. |
| `Hardware/Bus/Virtio/Virtqueue` | Split ring with fixed descriptor numbering chosen by the caller | No descriptor free list (callers reserve descriptor numbers by hand), memory from `allocate_dma_view` instead of `DmaBuffer`, a used entry is checked only against the ring size (not against the chains in flight, so a device answering a head twice or a non-head index is not caught), no NO_NOTIFY handling. The unit has `VgpuVirtqueue`. |
| `Virtio/VirtioGpu`, `VirtioGpuProtocol` | 2D screen, scanout layout over several monitors, EDID read, capset list, virgl context, Venus/blob contexts, MAP_BLOB window, async submissions, MSI-X on x86 | Display-change events (configuration interrupt, `events_read`/`events_clear`), GET_EDID at bring-up, the mode-list rules of section 12, the cursor queue (UPDATE_CURSOR / MOVE_CURSOR), capset validation (ID 0 or above 63 discards all), BLOB_ALIGNMENT and RESOURCE_UUID negotiation, RESOURCE_ASSIGN_UUID, per-timeline fence ordering (FLAG_INFO_RING_IDX rings per context), suspend/resume and hibernation re-creation (section 15), the native-context transport (vdrm), cross-domain, gfxstream, the Venus ring protocol at the device level, virtio-mmio, every non-x86 architecture. |
| `Graphics/VirtGpu/*` (`IVirtGpuHost`, `VirtGpuSession`) | The DRM uAPI (section 17) for Linux programs over the existing driver: the ioctl checks and error numbers live in `Session` | Reused, not rewritten: the unit implements the interface below the Session (`VgpuVirtGpuHost`, O4); integration request R5 makes it the system host when the unit binds the device. |
| `Graphics/Graphics3D/Virgl`, `Venus` | virgl and Venus 3D devices over the existing driver | Not reusable: `graphics::VirglDevice` takes the pre-existing driver's concrete `hardware::VirtioGpu&` (`command`, `allocate_resource_id`, `show_resource`, `work_sent/work_done`, its `virgl_*` caps). The unit has its own `VgpuGraphicsDevice` over `VgpuContexts`, `VgpuResources` and `VgpuVirglStream` (O3), written from the document; the in-tree device was read only for the Graphics3D conventions (see Open gaps). |

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 4, 5, 6 (ring constants), Structures companion: wire constants and layouts (generated) | `generate_protocol.py` -> `VgpuProtocol.hpp`, `VgpuTransportRegisters.hpp` | all | complete |
| 4 virtio-mmio, 5 common configuration, 7 steps 2-6: transports | `VgpuTransport.hpp/.cpp` | VgpuDeviceTest | complete |
| 4, 14: MSI-X on PCI (table entries 0-2, config and per-queue vectors, fallbacks) | `VgpuMessages.hpp/.cpp` (over `Bus/Pci/PciMsix`), `VgpuDevice.cpp` | VgpuMsixTest | complete against the model (x86-64 only: see Open gaps) |
| 9 resource IDs (one never-reused counter per device), context IDs (reused after an answered destroy) | `VgpuIds.hpp` | VgpuContextsTest, VgpuBlobsTest | complete |
| 6 virtqueues | `VgpuVirtqueue.hpp/.cpp`, `VgpuShared.hpp` | VgpuControlTest | complete |
| 6 command engine, responses, fences, 14 interrupts | `VgpuControl.hpp/.cpp`, `VgpuCommands.hpp` | VgpuControlTest, VgpuDevicePumpTest | complete |
| 7 initialization and teardown, 10 capset list, 12 display info and EDID, 14 events, 15 suspend (device part) | `VgpuDevice.hpp/.cpp` | VgpuDeviceTest, VgpuDevicePumpTest | complete against the model (hotplug reaches the upper layer by `refresh_connectors()`, G2; suspend's display part is `VgpuDisplay`, M1/M2a) |
| 9, 10, 12: 2D resource commands and their policy (creation queued back to back, UNREF after the scanout is off, all-zero disable, fenced DETACH) | `VgpuResources.hpp/.cpp` | VgpuResourcesTest, VgpuControlTest | complete against the model |
| 12: mode lists (EDID or standard modes, preferred mode, filter, limits) | `VgpuModes.hpp/.cpp` (EDID through `Hardware/Monitor/Edid`) | VgpuModesTest | complete against the document (standard sizes: see Open gaps) |
| 10, 12: hardware cursor | `VgpuCursor.hpp/.cpp` | VgpuDisplayTest | complete against the model; no upper interface carries a cursor (R3) |
| 10, 17 (GET_CAPS): GET_CAPSET and its cache | `VgpuCapsets.hpp/.cpp` | VgpuCapsetsTest | complete against the model; no consumer until the 3D layer (later pass) |
| Upper interface (contract 4.2): display | `VgpuDisplay.hpp/.cpp` (`FramebufferGpu` + `IMonitorSource`) | VgpuDisplayTest, VgpuRegistrationTest | complete against the model for 2D resources (blob dumb buffers: K) |
| 15: suspend/resume of the display (scanouts and cursor off, same IDs re-created, picture and cursor back, failed suspend restores) | `VgpuDisplay.cpp`, `VgpuRegistration.cpp` | VgpuDisplayTest | complete against the model |
| 6, 9, 10, 17: 3D contexts, 3D resources, 3D transfers, SUBMIT_3D with ring fences | `VgpuContexts.hpp/.cpp`, `VgpuResources.cpp` (`create_3d*`) | VgpuContextsTest | complete against the model |
| 9, 10, 12, 15, 17: blobs, host-visible window, MAP/UNMAP, SET_SCANOUT_BLOB, ASSIGN_UUID, GUEST blobs restored | `VgpuBlobs.hpp/.cpp`, `VgpuResources.cpp` | VgpuBlobsTest | complete against the model |
| VirglCaps, VirglProtocol and NativeContext companions: constants, bit fields and structure layouts (generated) | `generate_companions.py` -> `VgpuVirglCapsTables.hpp`, `VgpuVirglTables.hpp`, `VgpuNativeTables.hpp` | VgpuCapsetLayoutsTest, VgpuVirglStreamTest | complete (the companions' *_H index rows that are missing are derived, see Open gaps) |
| 10, 11: virgl caps v1/v2, Venus capset, DRM native-context capset (msm, amdgpu, i915 parts) | `VgpuCapsetLayouts.hpp/.cpp` | VgpuCapsetLayoutsTest | complete against the companions (asahi, panfrost, panthor parts: see Open gaps) |
| 11: virgl command stream (header dword, SET_SUB_CTX, transfer area and END_TRANSFERS, every opcode's shape, capability gating, shader packets, validator rules 1-3, double-buffered DMA submission) | `VgpuVirglStream.hpp/.cpp` | VgpuVirglStreamTest | complete against the companion; no consumer until `graphics_device()` |
| 9, 13: host-visible memory for the CPU (MAP_BLOB ranges mapped by their map_info caching; word-wise copies on uncached and write-combined mappings) | `VgpuHostMemory.hpp/.cpp` (over `IRegisterMapper`) | VgpuNativeTest | complete against the model |
| 10, 17, NativeContext companion: DRM native contexts (capset 6): control page, request batching on ring 0, seqno, response slots, synchronous waits, BOs through blob_id, GPU submissions on their ring, async_error | `VgpuNative.hpp/.cpp` | VgpuNativeTest | complete against the host model; no consumer until `graphics_device()` |
| NativeContext companion: request builders and response decoders of msm, amdgpu, i915 and asahi | `VgpuNativeRequests.hpp/.cpp` | VgpuNativeTest | complete for every request with a documented layout (i915 EXECBUFFER2 V2/V3: see Open gaps) |
| Venus companion: command types (349, with aliases), return types, Venus structure types, flags, Mesa's ring layout (generated) | `generate_venus.py` -> `VgpuVenusTables.hpp` | VgpuVenusTest | complete |
| Venus companion: stream framing, encoding rules, pNext chains, object IDs, every VK_MESA_venus_protocol command with the host's ring checks, reply decoding | `VgpuVenusEncoding.hpp/.cpp` | VgpuVenusTest | complete for what the document defines (Vulkan registry structures: see Open gaps) |
| 10 Venus: capset-4 context, shared memory (blob_id 0), ring 0 CPU fences, queue rings 1..63, device-memory blobs, the Venus ring (steps 1-9: create, submit with wrap, room, IDLE notify, FATAL, indirect streams, replies, ordering both ways, queue submissions, extra area, monitor, destroy) | `VgpuVenus.hpp/.cpp` | VgpuVenusTest, VgpuVenusThreadsTest | complete against the host model; no consumer until `graphics_device()` |
| VirglVideo companion: video enums (both numberings), encode-stat flags, the 29 picture-descriptor structures (generated) | `generate_companions.py` -> `VgpuVirglVideoTables.hpp` | VgpuVirglVideoTest | complete |
| 11, 13, VirglVideo companion: CREATE/DESTROY_VIDEO_CODEC and _BUFFER, BEGIN/END_FRAME, DECODE/ENCODE_BITSTREAM (caps gating, the host's codec checks, 7 or 8 dwords by feature-check version), the section 16 profile/entrypoint/chroma numbering translation, picture descriptors by family, encode feedback, the per-codec frame order | `VgpuVirglVideo.hpp/.cpp`, `VgpuVirglStream.hpp` | VgpuVirglVideoTest | complete against the companion |
| HostProtocols companion (cross-domain constants and layouts, the ASG blob and ring_buffer, the 386 Vulkan opcodes) and GfxstreamGl companion (renderControl, GLES 1, GLES 2/3: 806 opcodes with return size, parameter signature and flags) (generated) | `generate_host_protocols.py` -> `VgpuHostProtocolTables.hpp`, `VgpuGfxstreamGlTables.hpp` | VgpuCrossDomainTest, VgpuGfxstreamTest | complete |
| 10, HostProtocols section 1: cross-domain contexts (capset 5, 2 rings, GUEST or shareable HOST3D rings, INIT, image requirements, blobs from items, SEND with read-pipe prediction, WRITE, POLL/RECEIVE/READ, sentinels, virtio-fs, socket UUIDs) | `VgpuCrossDomain.hpp/.cpp` | VgpuCrossDomainTest | complete against the host model; no consumer until `graphics_device()` / the uAPI |
| GfxstreamGl companion, HostProtocols section 2: GL/renderControl packets with the version-1 checksum and reply checks; Vulkan packets (seqno, dropped command-buffer handle, big-endian optionals and strings, pNext chains) | `VgpuGfxstreamEncoding.hpp/.cpp` | VgpuGfxstreamTest | complete against the companions (pNext size and seqno start: see Open gaps) |
| HostProtocols section 2: the ASG stream (capset 3, HOST3D blob, CONTEXT_CREATE, configuration, small transfers with chunk cycling and the descriptor limit, large transfers, doorbell rules, replies, in_error) | `VgpuGfxstream.hpp/.cpp` | VgpuGfxstreamTest | complete against the host model; no consumer until `graphics_device()` |
| 17: the device side of the DRM uAPI (GETPARAM answers, GET_CAPS, contexts of every type, RESOURCE_CREATE with and without VIRGL, attach/detach per context, blobs and MAP, fenced transfers with readback invalidation, SUBMIT_3D inline / empty / from 32 submission buffers, fences) | `VgpuVirtGpuHost.hpp/.cpp` (over `Graphics/VirtGpu/IVirtGpuHost`) | VgpuVirtGpuHostTest | complete against the model; reached by the Session once R5 is applied |
| Registration | `VgpuRegistration.hpp/.cpp` | VgpuRegistrationTest, VgpuBlobsTest | complete for start/stop/suspend/resume, `display()` and `vgpu_parts()` (pass 5: `VgpuParts::mapper`, the mapper native contexts and rings need) |
| Model the tests rely on | `tests/FakeVgpuDevice.hpp`, `tests/FakeVgpuNativeHost.hpp`, `tests/FakeVgpuCrossDomainHost.hpp`, `tests/FakeVgpuGfxstreamHost.hpp` | all | written from the document (pass 2: cursor state, assumption 10, and the UNREF-while-shown count, 11; pass 3: MSI-X, 12, 3D contexts and resources, 13, a stand-in allocation stream, 14, blobs with a real window, 15; pass 5: submit and blob hooks, cached/uncached window mappings, 16, and the vdrm host of virglrenderer's drm_context with its checks 1-7; pass 6: `tests/FakeVgpuVenusHost.hpp`, a Venus host with ring checks 2-6, a host thread on the test clock, IDLE/FATAL/ALIVE, replies, indirect streams, virtqueue and ring seqno waits; wave 2: `write_blob_locked`, `attached_locked`, `refuse_this_submit` in the device model, a cross-domain host with INIT/SEND/POLL checks and an ASG host that consumes on the doorbell) |

Structural decision: the display owns its `VgpuResources` and `VgpuCursor`; the instance owns the device, the capsets and the display, and
stops them in the order display shutdown (UNREF answered), device reset, display destroyed, so that memory the device held is freed only
once it cannot read it. With VIRGL or RESOURCE_BLOB the instance also owns a second `VgpuResources` for 3D resources and blobs, the
contexts and the blobs, all sharing the device's resource-ID counter; on stop the blobs (mapped ones unmapped) and contexts are destroyed
before the reset, and they are freed after it. A buffer whose command timed out is "retired" into `VgpuResources` and freed at the next device reset; every
operation that might have to retire one checks first that there is room (`can_retire`).

## Checklist (bring-up order)

Legend: [x] implemented and tested on the host against the model; [ ] remaining; [gap] cannot be done here, cause under "Open gaps".

### A. Generated tables
- [x] A1 `generate_protocol.py`: device-protocol and uAPI constants and every structure offset from VirtioGpu.Structures.md; the
      virtio-mmio registers, PCI capability layout, common configuration, status bits, transport feature bits and ring flags from
      VirtioGpu.md sections 4-6 (with asserts on the document's text so that a changed document stops the script).

### B. Transport (sections 4, 5, 7 steps 2-6, 18 item 1)
- [x] B1 virtio-mmio: MagicValue "virt", Version 2 or 3 (1 legacy refused), DeviceID 16 (other IDs refused so another unit can claim the
      node), reset (Status 0, polled back to 0 every 1 ms, bounded), ACKNOWLEDGE | DRIVER.
- [x] B2 virtio-mmio: 64-bit feature read through DeviceFeaturesSel 0/1, driver features written through DriverFeaturesSel, FEATURES_OK
      written and read back.
- [x] B3 (ConfigGeneration retry implemented; the model never changes the generation in the middle of one read, so the retry loop
      itself is not exercised) virtio-mmio: queue setup (QueueSel, QueueNumMax 0 = absent, QueueNum, descriptor/driver/device addresses low then high,
      QueueReady 1), QueueNotify with the queue index, InterruptStatus read and InterruptACK, shared-memory lookup (SHMSel, length all
      ones = absent), ConfigGeneration retry around configuration reads.
- [x] B4 PCI: capability walk of the vendor capabilities (ID 0x09, cfg_type 1-4 and 8), first capability of each type wins, BAR windows
      through `driver_register_space`, notify_off_multiplier, a capability whose window lies outside its BAR refused (BAR size by the
      standard sizing probe with memory decode off).
- [x] B5 PCI: device_status handshake, 64-bit features through device_feature_select, queue setup through queue_select (size,
      MSI-X vector 0xffff when polling, desc/driver/device as two dwords, queue_enable), notify address = notify base + queue_notify_off x
      multiplier with a 16-bit write of the queue index, ISR byte read (clears) for INTx/polling.
- [x] B6 PCI shared-memory region 1: 64-bit offset/length (offset_hi, length_hi), rejected on overflow or when it does not fit its BAR.
- [x] B7 Feature policy (section 5, 7 step 3, 16): VERSION_1 required; VIRGL only on little-endian builds; EDID, RESOURCE_UUID,
      RESOURCE_BLOB, CONTEXT_INIT, BLOB_ALIGNMENT and ACCESS_PLATFORM accepted when offered; INDIRECT_DESC and EVENT_IDX not used.
- [x] B8 MSI-X on PCI through `IVgpuMessageTarget` (kernel side `VgpuPciMessages` over `PciMsix`, destination the boot core's APIC
      ID): three message lines from `allocate_message_line` for configuration, control and cursor (table entries 0, 1, 2), or two with
      both queues on entry 1; config_msix_vector and queue_msix_vector written and read back (0xffff = refused); a refused queue vector
      redoes the bring-up without messages. Lines are allocated once per instance and reused after resume (they cannot be freed). Every
      step that fails falls back to polling the ISR (no capability, one entry, no line, attach refused, APIC ID above 255); a masked entry
      still completes through the polled ISR. The platform interrupt line of a virtio-mmio node, polling when none attaches. PCI INTx is
      not used: the interrupt services number no PCI INTx pins (the ISR is polled from the wait loops instead).

### C. Virtqueues (section 6)
- [x] C1 Split ring in one `DmaBuffer`: descriptor table, available ring, used ring on its own cache-line pair (driver-written and
      device-written lines apart), size the largest power of two not above QueueNumMax and 256.
- [x] C2 Descriptor free list, chains of command / optional data / response, available entry published with release order, batched
      index update, NO_NOTIFY respected.
- [x] C3 Used walk with acquire order; a used id that is not a chain head in flight, a repeated id, or a written length beyond the
      chain's writable bytes is counted as a device error and not trusted.

### D. Command engine (sections 6, 10, 14, 18 item 2)
- [x] D1 Command slots (request and response buffers in DMA memory), 24-byte header encoding, response type check (>= 0x1200 error,
      specific OK type checked before payload use), timeouts per section 6 (5 s), a timed-out command's buffers kept until the device
      answers.
- [x] D2 Fences: one monotonically increasing 64-bit counter assigned when queued, FLAG_FENCE, FLAG_INFO_RING_IDX with ring_idx for a
      context ring; a completed fence signals every lower fence of the same timeline (global, or one ring of one context).
- [x] D3 Ring full: kick and wait for completions, bounded by the command timeout.
- [x] D4 Interrupt fast routine (reads and acknowledges InterruptStatus / ISR, signals `DeferredWork`), completion work, and the
      polling path when no line attaches or no thread starts.

### E. Bring-up and teardown (section 7)
- [x] E1 Steps 2-10 in order (reset, ACKNOWLEDGE | DRIVER, features, FEATURES_OK, shared memory region, blob_alignment, queues,
      num_scanouts clamped to 16, num_capsets, scanout 0 enabled at 1024x768 before display info, DRIVER_OK).
- [x] E2 Step 11 capsets: GET_CAPSET_INFO for every index with 5 s each; ID 0 or above 63 or a timeout discards all; mask of IDs.
- [x] E3 Step 12: GET_EDID for every scanout (EDID negotiated), GET_DISPLAY_INFO with 5 s; a timeout fails start and resets the device.
- [x] E4 Teardown: pending work finished, reset, buffers reclaimed, queues freed, shared-memory window released; failed start at
      every step leaves the device reset and nothing allocated.

### F. 2D resources and scanout (sections 9, 10, 12, 18 item 3)
- [x] F1 Resource IDs from a counter that never reuses (section 9 `virglhack`; the unit's counter starts at 1, which the device accepts:
      the document only requires non-zero, never-reused IDs).
- [x] F2 RESOURCE_CREATE_2D then ATTACH_BACKING (one entry per contiguous run; inline up to 32 entries, a DMA table up to 16384) queued
      back to back, both fenced, without waiting between them (`create_2d_backed`; the test holds the device's answers and finds both
      queued); a failed attach after a successful create unreferences the resource; UNREF frees the backing only after the device answered
      (otherwise the backing is retired until the reset).
- [x] F3 SET_SCANOUT (resource 0 with the mode size for a configured scanout without framebuffer, the all-zero command with only the
      scanout_id to disable), TRANSFER_TO_HOST_2D with offset y x pitch + x x 4, RESOURCE_FLUSH; `unref()` turns off every scanout that
      shows the resource first (the model counts UNREFs of shown resources: always 0).
- [x] F4 DETACH_BACKING fenced and waited.
- [x] F5 Upper interface: `VgpuDisplay` is a `FramebufferGpu` (B8G8R8X8 picture in one DMA block, present() of the damaged rectangle) and
      an `IMonitorSource` (connectors "Virtual-N", EDID, device modes, layouts over several scanouts, set_display_mode); a mode change
      shows the new resource before the old one is unreferenced. Offered as `display()` by the instance when num_scanouts > 0.

### G. Display management (sections 12, 14, 18 item 4)
- [x] G1 Mode list (`VgpuModes`): EDID modes, or the standard modes up to 8192x8192 when there is no EDID or it gives none; a 60 Hz
      mode at the reported size marked preferred (1024x768 at 0x0); every preferred mode dropped unless 1024x768 or within 16 pixels below
      the reported size; 32x32 to 8192x8192. Tested with hand-built EDIDs, every truncated prefix and every bit flip.
- [x] G2 Configuration-change interrupt: events_read, EVENT_DISPLAY -> GET_EDID for every scanout, GET_DISPLAY_INFO (5 s), events_clear
      with the handled bits; the hotplug reaches the upper layer through `IMonitorSource::refresh_connectors()` (true once per change,
      connectors and mode lists rebuilt). The interface is polled by its consumer: there is no push notification (see Open gaps).
- [x] G3 Connected = `enabled` non-zero; EDID used up to min(size, 1024).

### H. Cursor (sections 10, 12, 18 item 5)
- [x] H1 64x64 B8G8R8A8 (ARGB8888) cursor resource, fenced TRANSFER_TO_HOST_2D waited before UPDATE_CURSOR, UPDATE_CURSOR / MOVE_CURSOR
      (always with the current resource ID, 0 while hidden) on queue 1, signed positions in two's complement, hide/show, the image kept
      for resume. Reached through `VgpuDisplay::set_cursor/move_cursor/hide_cursor` (no upper interface has a cursor: R3).

### I. Capsets and their layouts (sections 10, 11, 18 item 7)
- [x] I1 GET_CAPSET (`VgpuCapsets`): version check against max_version and unknown IDs refused before sending, response sized from
      max_size (a response larger than the command slot is received into a DMA buffer chained after the slot: `VgpuRequest::response_tail`),
      5 s timeout with the buffer kept for the device, cache per (id, version), min(size, max_size) copied, the GET_CAPS error cases.
- [x] I2 virgl caps v1 and v2 parsing (VirglCaps companion, generated: limits, bool caps, capability words, format masks, renderer string,
      video caps), Venus capset (wire format version and the three required features, extension mask), DRM capset (head, msm, amdgpu and
      i915 parts); capset 2 at its max_version preferred, capset 1 (v1 size) otherwise or when capset 2 cannot be read (section 16); a
      field the device did not send in full reads 0; truncation and bit-flip tests of every layout.

### J. 3D contexts (sections 10, 18 item 8)
- [x] J1 CTX_CREATE (VIRGL required; context_init capset bits 7:0 only with CONTEXT_INIT and a capset the device reported, at most 63;
      up to 64 rings only with CONTEXT_INIT; debug name up to 64 bytes and nlen), CTX_DESTROY (the ID reused only after the device
      answered; a timed-out create or destroy keeps it until the reset), CTX_ATTACH/DETACH_RESOURCE.
- [x] J2 RESOURCE_CREATE_3D alone or with ATTACH_BACKING queued back to back (target up to 8, nonzero sizes), TRANSFER_TO_HOST_3D
      (optionally fenced) and TRANSFER_FROM_HOST_3D (always fenced, then the backing invalidated), SUBMIT_3D from an inline copy or from
      the caller's DMA segments (at most 4 MiB, read-only, non-empty), every submission fenced on the global timeline or on ring N with
      FLAG_INFO_RING_IDX; fences of different rings complete in any order. The SUBMIT_3D answer only says the stream was taken.

### K. Blobs (sections 9, 18 item 9)
- [x] K1 Host-visible window allocator (`RangeAllocator` over shared-memory region 1), offsets aligned to max(4096, blob_alignment),
      sizes rounded up; a full window refuses the map before sending; an unanswered MAP or UNMAP keeps its range until the reset.
- [x] K2 CREATE_BLOB (RESOURCE_BLOB required; GUEST with entries covering the size and blob_id 0; HOST3D and HOST3D_GUEST with an existing
      context and no entries, HOST3D_GUEST and HOST3D only with VIRGL; size a multiple of blob_alignment; only the three upstream flags),
      MAP_BLOB of MAPPABLE host blobs with map_info's caching (NONE mapped cached), UNMAP_BLOB before UNREF on destroy.
- [x] K3 SET_SCANOUT_BLOB (format, sizes, rectangle at least 16x16 inside, stride at least width x 4 and at most 0x7FFFFFFF, plane 0 inside
      the blob; the scanout turned off before UNREF), RESOURCE_ASSIGN_UUID at creation of CROSS_DEVICE blobs (RESOURCE_UUID required; a
      failed assignment destroys the blob again).

### L. Context-type protocols (sections 10, 11, 13)
- [x] L1 virgl stream encoder (VirglProtocol companion, generated): header dword (payload up to 65532), SET_SUB_CTX first in every buffer,
      the 1024-dword transfer area with END_TRANSFERS (length remaining-1) only with CAP_TRANSFER, an empty buffer not submitted (unless a
      fence is wanted), typed encoders for every opcode with their shape and value checks, the capability gating of section 11, sampler
      views without the target in bits 31:24 without TEXTURE_VIEW, shader packets with continuation offsets and +1 token per BARRIER,
      PIPE_RESOURCE_CREATE for CREATE_BLOB, the host validator's rules 1-3 (`check()`), and flush() through SUBMIT_3D from two DMA buffers
      (inline up to the slot size), each reused only after its fence (5 s, then Busy).
- [x] L2 Venus transport (`VgpuVenusContext`, `VgpuVenusRing`): open needs VIRGL, CONTEXT_INIT, RESOURCE_BLOB and the window, capset 4
      version 0 usable (wire_format_version, supports_blob_id_0, allow_vk_wait_syncs, supports_multiple_timelines), CTX_CREATE capset 4
      with 64 rings; shared memory as HOST3D + MAPPABLE blob_id-0 blobs attached and mapped by map_info; the unit's own commands by
      SUBMIT_3D on ring 0 (CPU fences); queue rings 1..63 (the 64th bind fails); device-memory blobs (the allocation stream sent right
      before CREATE_BLOB HOST3D with blob_id = the memory's object ID, MAPPABLE/SHAREABLE/CROSS_DEVICE, size rounded to blob_alignment,
      attached). The ring in one blob with Mesa's layout (head 0x00, tail 0x40, status 0x80, buffer 0xc0, 4-byte extra): head, tail,
      status and extra zeroed before vkCreateRingMESA (check 5) with the monitor and priority chain (priority only with spec version 2),
      the fence waited; submission waits for room (5 s, then Timeout), copies at tail with wrap, stores tail sequentially consistent,
      reads status (FATAL: the context is fatal for good, every later call Fatal; IDLE: vkNotifyRingMESA on ring 0 at most once per
      idle timeout, and again from a wait once the period passed); completion by head with the wrap-around rule of step 4; waits back
      off from 160 us doubling to 10 ms, with a monitor clear ALIVE at the start and give up (Lost) at a warning point (3.5 s of sleep)
      where ALIVE is still clear (monitor refused on non-cacheable mappings: the guest's read-modify-write of ALIVE needs them);
      commands above buffer_size >> direct_order go into a blob of their own named by vkExecuteCommandStreamsMESA and freed once head
      passed it; the SUBMIT_3D-only commands refused as a ring submission; replies through vkSetReplyCommandStreamMESA and a per-ring
      reply blob (replaced only when head passed the last call); step 7 (vkSubmitVirtqueueSeqnoMESA with a per-ring counter from 1 on
      ring 0, vkWaitVirtqueueSeqnoMESA in the ring), step 8 (vkWaitRingSeqnoMESA for a SUBMIT_3D unless head passed it), queue
      submissions (the vkQueueSubmit in the ring, the wait on the queue's virtio ring, its fence the out-fence), vkWriteRingExtraMESA
      and the extra area, vkDestroyRingMESA waited before the memory goes (step 9); close() destroys every ring and memory blob.
- [x] L3 Venus command encoding (`VgpuVenusEncoding`, generated `VgpuVenusTables.hpp`): stream framing (assigned type, GENERATE_REPLY only),
      every encoding rule (8/16-bit padded, 64-bit, floats as bits, size_t, handles as object IDs, pointer and array counts with padding
      once, strings with their NUL, blobs, unions, pNext in nested order), the object-ID counter from 1, typed encoders for every
      VK_MESA_venus_protocol command (set/seek reply stream, execute streams, create/destroy/notify ring, write ring extra, memory
      resource properties, fence and semaphore resources, virtqueue and ring seqnos, the two MESA host image copies) with the host's ring
      checks 2-4 and 6 and the no-bits-defined flags enforced, and the reply decoder (type, result, counts bounded, sTypes, blobs) with
      truncation and bit-flip tests.
- [x] L4 DRM native-context transport (`VgpuNativeContext`): open needs VIRGL, CONTEXT_INIT, RESOURCE_BLOB and the window, reads capset 6
      and refuses another driver's device (OtherDriver), creates the context with capset 6 and 64 rings; the control page is a HOST3D,
      exactly-MAPPABLE, blob_id 0 blob of 0x4000 bytes (rounded to blob_alignment), attached and mapped by its map_info (cached refused
      -> fail, not uncached); rsp_mem_offset is checked (>= 8, room for a response, multiple of 4) else BadHost; every request gets the
      next seqno, is padded to the driver's alignment (amdgpu 8) and batched into a 0x4000-byte buffer flushed on ring 0 (inline up to the
      slot, else from two staging DMA buffers reused after their fence, a larger request sent alone from a one-off buffer kept until its
      fence); responses take round-robin slots (rounded to 8, wrap when they would reach the end, the slot of a waiting request never
      reused), their len pre-written; a synchronous request flushes, waits for the fence, then for the seqno (signed difference, 5 s:
      RequestFailed when the host refused it) and copies at most the pre-written len; BOs: the new-BO request sent before CREATE_BLOB of the
      same blob_id, then CTX_ATTACH_RESOURCE; close_bo flushes, detaches, unmaps and unrefs; GPU submissions go alone on the caller's ring
      (0..63) after the buffered requests; lost() reads the driver's async_error counter (none on i915); close() waits for every fence,
      destroys BOs, the page and the context.
- [x] L5 Native-context request layouts (`VgpuNativeRequests`): msm (NOP, IOCTL_SIMPLE, GEM_NEW, GEM_SET_IOVA, GEM_CPU_PREP, GEM_SET_NAME,
      GEM_SUBMIT, GEM_UPLOAD, SUBMITQUEUE_QUERY, WAIT_FENCE, SET_DEBUGINFO), amdgpu (QUERY_INFO, GEM_NEW, BO_VA_OP, CS_SUBMIT, SET_METADATA,
      BO_QUERY_INFO, CREATE_CTX/destroy, RESERVE_VMID, SET_PSTATE, CS_QUERY_FENCE_STATUS), i915 (IOCTL_SIMPLE, GETPARAM, QUERYPARAM,
      GEM_CREATE, GEM_CREATE_EXT, GEM_CONTEXT_CREATE, GEM_EXECBUFFER2, GEM_SET_MMAP_MODE, GEM_BUSY), asahi (NOP, IOCTL_SIMPLE, GET_PARAMS,
      GEM_NEW, VM_BIND, GEM_BIND_OBJECT, SUBMIT with its extres); every response decoder checks the response's own len against its structure
      and bounds payloads by what was copied (truncation and bit-flip tests).
- [x] L6 Cross-domain (`VgpuCrossDomain`, generated `VgpuHostProtocolTables.hpp`): capset 5 (20 bytes, version at least 1, the channel's
      bit), a context with capset 5 and 2 rings, the query ring and (with a channel) the channel ring as one-block GUEST blobs, or HOST3D
      MAPPABLE blob_id-0 blobs mapped by their caching when use_shareable_ring_blob is 1 and a window exists, attached before INIT (36-byte
      form, UUID only for INTERNAL_SOCKET) waited on ring 0; GET_IMAGE_REQUIREMENTS waited on ring 0 and its 64-byte answer checked (item at
      least 2, a size, a known caching and access bits); HOST3D blobs from requirement or received items (size rounded to blob_alignment,
      attached); SEND with at most 28 identifiers (blobs of the context, imported virtio-fs items consumed once, READ_PIPE IDs predicted from
      the 0x80000000 counter and committed only when the host took the SEND); WRITE; POLL on ring 1 with a fence and RECEIVE/READ decoded
      within the 4096-byte limit (a timed-out poll stays outstanding); the sentinel (0x40000000-0x7fffffff), READ_CREATE_EVENT,
      IMPORT_VIRTIOFS_HANDLE and ASSIGN_SOCKET_UUID commands; commands above the inline limit from a DMA staging buffer, waited; refused
      submissions reported (crosvm answers ERR_UNSPEC); close destroys blobs, rings, context (truncation and bit-flip tests of RECEIVE/READ).
- [x] L7 gfxstream (`VgpuGfxstreamEncoding`, `VgpuGfxstream`, generated `VgpuGfxstreamGlTables.hpp`, `VgpuHostProtocolTables.hpp`): GL,
      GLES 1 and renderControl packets checked parameter by parameter against the generated signature (scalars 1/2/4/8 bytes unpadded, in
      pointers with count, NULL only where nullAllowed, out pointers as counts, inout, DMA addresses), unsupported commands refused, the reply
      size (buffers, return value, checksum), checksum version 1 (bit-reversed size before it, packet and reply counters, min(N, 1) from the
      host-extensions string) with mismatches fatal; Vulkan packets for the 386 opcodes (seqno only with QUEUE_SUBMIT_WITH_COMMANDS and not on
      vkCmd*, the command-buffer handle left out with it, big-endian optional pointers, strings and string arrays, pNext chains with a
      big-endian size and terminating 0); the ASG stream: Vulkan capset (ringSize at least the three ring pages, bufferSize a power of two),
      a capset-3 context, a HOST3D MAPPABLE blob of ringSize + bufferSize rounded to max(blobAlignment, 4096, blob_alignment), CONTEXT_CREATE
      waited, MAP_BLOB, transfer_mode 1, host configuration checked; small transfers through cycling flush_interval chunks with at most
      chunks - 1 descriptors, large transfers in mode 3 through quarter pieces with wrap, the doorbell rules, replies from the from-host view
      after the host consumed everything, in_error ending the stream, bounded waits.
- [x] L8 virgl video (`VgpuVirglVideo`, generated `VgpuVirglVideoTables.hpp`): the eight video commands encoded by `VgpuVirglStream` (gated on
      a reported video capability, the host's CREATE_VIDEO_CODEC checks, the caps entry and its maximum size, 8 dwords only from
      feature-check version 14), the Mesa/host numbering translation of profiles, entrypoints and chroma formats (section 16), picture
      descriptors per codec family at the companion's offsets, encode feedback decoding, and the section 13 order per codec (begin once, decode
      only a bitstream codec on its frame buffer, encode only an encode codec, no destroy inside a frame).

### M. Power (section 15, 18 item 6)
- [x] M1 suspend(): cursor and scanouts off, completion work finished, each queue drained (5 s), reset, queues freed; a queue that does
      not drain fails the suspend and the display (scanouts and cursor) is restored.
- [x] M2a resume(): queues again, DRIVER_OK, the framebuffer and cursor resources re-created with their old IDs from the unit's own
      records and memory, the layout and the cursor re-sent, the whole picture presented again.
- [x] M2b GUEST blobs re-created on resume with their IDs, entries and UUIDs (a refused one is dropped and resume reports it); since the
      unit resets the device on every suspend, suspend is refused while a 3D context or a host blob exists (they cannot be re-created:
      status "suspend refused: 3D contexts or host blobs cannot be re-created").

### N. Quirks (section 16)
- [x] N1 every row of section 16 reviewed against the unit (pass 4):

| Row | Where | Test |
|---|---|---|
| virglrenderer 0.7.0: resource IDs never reused | `VgpuIds` (one counter per device, F1) | VgpuResourcesTest, VgpuBlobsTest |
| Reset read back as 0 before re-initialising | `VgpuTransport` reset poll (1 s bound, see Open gaps) | VgpuDeviceTest |
| CONTEXT_INIT EEXIST treated as success | DRM uAPI level (section 17), not the device: `VgpuGraphicsDevice` creates its one context once (`initialize()` is idempotent and never re-sends CTX_CREATE); the uAPI (O4) is where EEXIST arises | VgpuGraphicsDeviceTest (bring-up) |
| No TEXTURE_VIEW: sampler view without the target | `VgpuVirglStream::create_sampler_view` | VgpuVirglStreamTest |
| host_feature_check_version below 14: CREATE_VIDEO_CODEC with 7 dwords | `VgpuVirglStream::command` (8 dwords only from version 14, 7 only below) | VgpuVirglStreamTest |
| Big-endian guest: VIRGL not offered | feature policy (B7) | VgpuDeviceTest |
| virtio-vga: firmware framebuffer, legacy VGA | does not arise: units are offered only non-boot adapters (DriverArchitecture.md, "Upper layers not wired"), the boot display keeps its firmware framebuffer and the pre-existing driver; see Open gaps | - |
| GET_CAPSET_INFO ID 0, above 63 or timeout: discard all | `VgpuDevice` (E2) | VgpuDeviceTest |
| CAPSET_QUERY_FIX: capset 1 with the v1 size, fallback when capset 2 fails | `vgpu_read_virgl_caps` | VgpuCapsetLayoutsTest |
| Host page larger than the guest's: blob_alignment | `VgpuBlobs` (K1, K2) | VgpuBlobsTest |
| Downstream GETPARAM 9 / blob_mem 4 | uAPI level; at the device the unit sends only the three upstream blob_mem values (K2) | VgpuBlobsTest |
| Venus needs supports_blob_id_0 | `VgpuVenusCapset::usable`, checked by `VgpuVenusContext::open` (shared memory is a HOST3D + MAPPABLE blob_id-0 blob) | VgpuCapsetLayoutsTest, VgpuVenusTest |
| +1 token per BARRIER | `VgpuVirglStream::create_shader`, `barrier_count` | VgpuVirglStreamTest |
| GETPARAM writes 32 bits | uAPI level, not the device | - |
| QEMU has no CROSS_DEVICE / RESOURCE_UUID | CROSS_DEVICE blobs need RESOURCE_UUID (K3) | VgpuBlobsTest |
| Video profile numbering | `vgpu_video_profile_to_host` / `_to_mesa` (and entrypoint, chroma): the unit takes and sends host numbers; `VgpuVirglStream::create_video_codec` refuses what the host would refuse | VgpuVirglVideoTest |
| MOVE_CURSOR carries the current resource ID | `VgpuCursor` (H1) | VgpuDisplayTest |
| SUBMIT_3D result not trusted | `VgpuContexts::submit` reports only that the stream was taken (J2) | VgpuContextsTest |
| Bochs registers region 1 vs BAR 2 | the unit uses neither | - |
| msm structures 4-byte packed, 32-byte gem_set_iova | `vgpu_native::msm_gem_set_iova` (32 bytes, generated `MsmCcmdGemSetIovaReq`) | VgpuNativeTest |

### O. Upper interfaces and registration
- [x] O3 `graphics_device()` over the virgl part (wave-2 pass 1). `VgpuGraphicsDevice` (`VgpuGraphicsDevice.hpp/.cpp`, contract 4.3)
      derives from `graphics::IGraphicsDevice` and implements every mandatory method over one virgl context (capset 0, debug name
      "tcos-graphics") with sub-context 1, 3D resources with one contiguous backing each (`VgpuResources::create_3d_backed`, attached to the
      context) and `VgpuVirglStream`:
      - `info()`: `DeviceKind::VirtualGpu`, accelerated, 128 push-constant bytes, `kFeatureBlendState` and the blend constant; every other
        feature bit clear and the base `DeviceLimits` (4 attributes, 4 varyings, 2 texture units, 1 vertex buffer, no stencil);
        `max_image_dimension()` from the caps (`max_texture_2d_size`, capped at 16384).
      - Buffers (vertex and/or index, up to 256 MiB): PIPE_BUFFER R8_UNORM with VERTEX/INDEX binds; `map()` is the backing,
        `unmap()`/`unmap_range()` send TRANSFER_TO_HOST_3D of the range, `write()` checks the range.
      - Images (2D, one level, one sample, B8G8R8A8 / R8G8B8A8 colour, D32 depth as the only depth attachment): the caps' sampler, render and
        depth-stencil format masks decide; a SURFACE for attachments, a SAMPLER_VIEW for sampled images; `read_pixels` / `write_pixels` /
        `write_rect` through TRANSFER_FROM/TO_HOST_3D with the 0xAARRGGBB conversion; refused: mips, MSAA, arrays, cubes, 3D, storage,
        stencil, sampled depth, sizes above the caps.
      - Shader modules: TGSI text (vertex and fragment) with its NUL, the token bound of section 16 (text bytes + 32), long texts split into
        continuation packets over several buffers; refused: other stages, empty text, sampler constants, interpolation overrides, storage
        bindings.
      - Pipelines: BLEND (alpha blend, or the custom state of `kFeatureBlendState`: factors, ops, write mask, constant colour), DSA (depth
        test/write, LEQUAL or the custom compare), RASTERIZER (cull, front face, scissor, depth clip, half-z, half-pixel centres) and
        VERTEX_ELEMENTS (Float1-4, one buffer, locations 0..n-1); refused: instancing, other vertex formats, stencil, wireframe, multisample,
        clip distances, dual-source blending, several colour targets, modules of another device.
      - `submit()`: render passes (SET_FRAMEBUFFER_STATE, full viewport and scissor, CLEAR of colour and depth), pipelines, vertex and index
        buffers, push constants (constant buffer 0 of both stages), textures with cached SAMPLER_STATE objects (64 kept), viewport, scissor
        (clamped), triangle lists, `draw` and `draw_indexed` (one instance); the buffer is fenced and waited for (5 s). Anything else is
        refused with a reason in `last_submit_failure()` (`VgpuGraphicsFailure`), and the context stays usable.
      - `present()`: the image is read back and copied into the display's picture (`VgpuDisplay::blit` + `present`); images without
        `kImagePresent` or a device without a display refuse.
      - Teardown releases every object and resource; a resource whose UNREF times out keeps its backing (retired, never freed while the host
        may still write it). `device_reset()` forgets the host state without sending anything.
      `VgpuRegistration` builds it lazily on the first `graphics_device()` call (null without VIRGL or caps, and after a failed bring-up)
      and drops it in `stop()`. VgpuGraphicsDeviceTest checks it against the device model and a virgl renderer model
      (`tests/FakeVgpuVirglHost.hpp`, written from section 11). Integration request R4 lets `RenderNode` use it.
- [x] O4 The DRM uAPI of section 17 over the unit (wave-2 pass 2). The ioctls themselves (argument checks, error numbers, the EEXIST rule
      of CONTEXT_INIT, handles, MAP offsets, EXECBUFFER's in/out fences and syncobjs, WAIT's 15 s and NOWAIT, poll-ring events) are the
      existing `graphics::virtgpu::Session` (reused, not rewritten: contract 2.2); the unit supplies what it calls, `VgpuVirtGpuHost`
      (`VgpuVirtGpuHost.hpp/.cpp`, a `graphics::virtgpu::IVirtGpuHost`), owned by the instance with VIRGL or RESOURCE_BLOB and offered as
      `VgpuParts::virtgpu_host`:
      - GETPARAM: 3D_FEATURES = VIRGL, RESOURCE_BLOB, HOST_VISIBLE = a managed window, CROSS_DEVICE = RESOURCE_UUID, CONTEXT_INIT (and
        EXPLICIT_DEBUG_NAME), SUPPORTED_CAPSET_IDs = the device's mask, BLOB_ALIGNMENT (9) = `blob_alignment()` (false, ENOENT, without the
        feature; the Session does not ask for it until R6); GET_CAPS through `VgpuCapsets` (cached, versions above
        max_version and unknown IDs give nothing, min(size, max_size) bytes).
      - Contexts of every reported type (`VgpuContexts`' rules), the name cut to 64 bytes; with CONTEXT_INIT all 64 rings are allowed (the
        interface carries no ring count and the count is not on the wire; the Session checks NUM_RINGS).
      - RESOURCE_CREATE: with VIRGL RESOURCE_CREATE_3D + ATTACH_BACKING back to back, every field passed through; without VIRGL only
        target 2 with depth, nr_samples, last_level and array_size at most 1 and a known 2D format, as RESOURCE_CREATE_2D + backing.
      - Every resource and blob made on a context, and every `attach_resource()` (PRIME import), is attached to that context; before UNREF
        it is detached from each (Linux: attach on handle open, detach on close); a destroyed context takes its attachments with it. A failed
        attach after the create takes the resource away again.
      - Blobs through `VgpuBlobs` (its rules, window, caching); MAP refuses a size beyond the blob's range (unmapped again), UNMAP checks
        the address MAP gave; the interface's default `retire_mapped_blob` (fence, UNMAP, UNREF) is used.
      - Transfers are fenced and not waited for (`VgpuContexts::transfer_async`; TRANSFER_TO_HOST_2D without VIRGL via
        `VgpuResources::transfer_to_host_2d_async`, from-host, z and levels then refused); the backing is cleaned before a transfer to the
        host, and a transfer from the host is remembered (at most 256) and its backing invalidated when its fence is seen done
        (`fence_signaled`/`wait_fence`).
      - SUBMIT_3D: up to 4064 bytes inline, larger streams (to 4 MiB) copied into one of 32 DMA submission buffers kept until their fence is
        done or the device is reset (all busy: the oldest is waited for, 5 s); an empty stream is a SUBMIT_3D of size 0 (`VgpuContexts`
        now accepts it, as EXECBUFFER with size 0 sends one); ring ~0u is the global timeline, 0..63 FLAG_INFO_RING_IDX.
      - Fences are done when answered, error answers included (Linux signals them whatever the response).
      - Stop drops it after the reset (submission buffers freed then); suspend keeps the records of GUEST blobs, which come back with
        their IDs.
      The Venus (Vulkan) path is this host too: the kernel's Vulkan (`Graphics3D/Venus/KernelVulkanOs.cpp`) opens a `Session` on
      `graphics::virtgpu::system_host()`, and Mesa's Venus driver speaks the ring protocol through capset-4 contexts, HOST3D blobs and
      SUBMIT_3D, all of which the host carries; no second adapter over `VgpuVenusContext` is needed (that class stays the unit-level
      transport for kernel clients that use the unit directly). VgpuVirtGpuHostTest checks it against the device model (9 cases: the three
      feature sets, contexts with and without CONTEXT_INIT, 3D and 2D resources, blobs, submissions with every buffer busy and a stream never
      answered, allocation failures, reset, the instance).
- [x] O1 `VgpuRegistration.cpp`: PCI 1af4:1050 and `virtio,mmio`; a virtio-mmio node of another device ID is refused in start().
- [x] O2 `IDriverInstance` start/stop/suspend/resume, status texts naming the failed step.

## Never run on hardware

Nothing in the unit has run against QEMU's, crosvm's or any other virtio-gpu. The x86-64 boot display is still the pre-existing
`Virtio/VirtioGpu` driver (GpuPool's table binds it first), so the unit's PCI path is offered only adapters that driver left; the AArch64
and RISC-V kernels reach the unit through `arch::driver_units_bringup` and the devicetree's `virtio,mmio` nodes once it is listed in
`Units.list`.

## Open gaps

| Gap | Cause |
|---|---|
| Cache maintenance on the rings and command buffers | Not done, by decision: virtio devices without ACCESS_PLATFORM see guest memory through the host's coherent view (QEMU TCG and KVM alike), and the Linux virtio ring uses plain cached pages in that case. With ACCESS_PLATFORM the memory still comes from `allocate_dma`/`allocate_device`. |
| MSI-X on AArch64, RISC-V and LoongArch PCI | `PciMsix` and `allocate_message_line()` exist only in the x86-64 kernel; `VgpuPciMessages` reports no slots there, so PCI instances on those machines poll the ISR from their wait loops. virtio-mmio nodes (the usual transport there) use their platform interrupt line. |
| PCI INTx | The interrupt services number no PCI INTx pins, so a PCI instance without MSI-X polls the ISR instead of attaching INTx. |
| Companion *_H index rows | The VirglProtocol companion gives `*_D` but no `*_H` rows for RESOURCE_COPY_REGION, BLIT, RESOURCE_IW and the transfer box; the unit takes H as the dword before D (the box order x, y, z, w, h, d of every other command). |
| virgl capability gating | Section 11 names the capability of most optional commands; the unit's table (`kGates` in `VgpuVirglStream.cpp`) maps the rest by the companion's names (LAUNCH_GRID to COMPUTE_SHADER, TWEAKS to APP_TWEAK_SUPPORT, the v2 commands to their v2 bits). Draw indirect and LINK_SHADER are not gated: no capability is documented for them. Video commands need a reported video capability. DECODE_MACROBLOCK is refused (no payload is documented). |
| Compute shader continuations | The companion does not say what the shared-memory dword holds in a continuation packet; the unit repeats the shader's value. |
| virgl caps version | Capset 2 is read at the max_version the device reported for it (the document gives the layout of version 2 only; a larger version is read with the v2 size and its extra bytes ignored). |
| DRM capset parts of asahi, panfrost, panthor | The NativeContext companion documents only the head, msm, amdgpu and i915 parts; `driver_part_complete()` is false for the others and their bytes are not interpreted. |
| virtio-vga takeover | Units are offered only non-boot adapters, so the unit never meets the firmware framebuffer of a VGA-class boot device. When the boot display choice uses units, the firmware framebuffer has to be removed before start(): a request against `SystemGpu`, to be written then. |
| Native-context facts the companion leaves open | Resolved from the reference trees (virglrenderer drm_context, Mesa), recorded here: amdgpu's sparse mapping is bit 0 of BO_VA_OP `flags2` (the host refuses other `flags2` bits); msm SET_DEBUGINFO's comm_len and cmdline_len count the terminating NUL, which the unit appends; the amdgpu host always writes a bare `{len, ret}` response for BO_VA_OP, SET_METADATA, CS_SUBMIT and RESERVE_VMID, so the unit gives them an 8-byte slot even when the caller does not wait; the host sets rsp_mem_offset to the size of the driver's shared structure (msm/i915/asahi 16, amdgpu 88). |
| i915 EXECBUFFER2_V2 / _V3 | The companion gives no layout for them; the unit refuses commands 10 and 11 (BadRequest) instead of guessing. |
| Native-context payloads | The kernel uAPI structures inside requests (submit BO and command entries, CS chunks, VM_BIND ops, ext chains, drm_amdgpu_info) are the caller's bytes: the unit checks only their counts and sizes against the request's fields. panfrost and panthor native contexts do not exist upstream; vgpu_native_driver_info() refuses those context types. |
| Native-context waits | A synchronous request waits at most 5 s for the fence and 5 s for the seqno (then Timeout or RequestFailed); a refused request leaves the context usable, as on the host, which skips the rest of that buffer. Mapping the page uncached or write-combined copies it a 32-bit word at a time (Device memory on Arm forbids wider or unaligned accesses). |
| uAPI host: memory of a resource whose UNREF was not answered | `IVirtGpuHost::unref_resource()` and a failed `create_resource_3d()` give the Session no way to keep its guest pages: the Session frees them when the call returns. When the device never answers the UNREF (or the create's attach), the unit cannot hold those pages back as it does for its own (`VgpuResources::retire`). Changing that needs an interface change in `Graphics/VirtGpu` (a "keep the backing" result), outside the unit. |
| uAPI host: blobs share `VgpuParts::render` with the graphics device | `VgpuBlobs` makes its entry tables and UNREFs through the instance's render `VgpuResources`, which `VgpuGraphicsDevice` (O3) also uses and which has one owner by design. Both only touch its failure-path state (retired buffers, entry tables of timed-out commands) concurrently; the uAPI host's own 3D and 2D resources use a `VgpuResources` of its own under a lock. A lock inside `VgpuResources` would serialize the display's frame path too and was not added. |
| uAPI host: ring count of a context | `IVirtGpuHost::create_context()` carries no NUM_RINGS, so a context made with CONTEXT_INIT negotiated accepts every ring 0..63 at the unit; the Session enforces the count the program asked for. The count is not on the wire (CTX_CREATE has only the capset), so the device sees the same commands. |
| uAPI host: GETPARAM 9 BLOB_ALIGNMENT | Section 17 lists parameter 9 (blob_alignment, ENOENT without the feature), and Venus asks for it when HOST_VISIBLE is reported (section 16). The shared `Session` answers 9 with EINVAL because `IVirtGpuHost` has no call for it. The unit's side exists and is tested (`VgpuVirtGpuHost::blob_alignment`); R6 adds the interface call and the Session's case. |
| Background unmapping of blobs | The pre-existing host unmaps dropped blobs on a thread of its own (`BlobRetirer`, QEMU takes about 0.1 s per UNMAP_BLOB); `VgpuVirtGpuHost` uses the interface's synchronous default. Correct, slower when many mapped blobs are dropped at once; `BlobRetirer` needs a kernel thread the unit's host test cannot start. |
| `graphics_device()` only in the x86-64 image | `Graphics/Graphics3D` (CommandRecorder, IGraphicsDevice) is built only into the x86-64 kernel, and the AArch64 kernel is compiled with `-mgeneral-regs-only` (the device converts floats for viewports and clear colours). `VgpuGraphicsDevice` is guarded by `__x86_64__`; on the other architectures `graphics_device()` keeps the default (null). |
| Graphics3D facts the document leaves open | The Gallium values the document does not tabulate (blend factor and function numbers, PIPE_FUNC_LEQUAL, PIPE_PRIM_TRIANGLES, wrap and filter modes, the clear buffer bits, the face bits, the texture targets) were taken from the in-tree `Graphics/Graphics3D/Virgl/VirglProtocol.hpp`, and the rasterizer conventions (depth clip, half-z, half-pixel centres, flat-shade-first, images stored top row first so the viewport y scale is +h/2) from the in-tree `VirglDevice`, so that a pipeline draws the same picture as the existing virgl device. That SET_SUB_CTX of a sub-context that does not exist is ignored (the first buffer sends SET_SUB_CTX 1 before CREATE_SUB_CTX 1) is the host's behaviour (virglrenderer `vrend_renderer_set_sub_ctx`), which the document does not state. |
| `graphics_device()` present path | `present()` reads the image back (TRANSFER_FROM_HOST_3D) and copies it into the 2D display picture, a round trip per frame; showing the 3D resource on the scanout directly (SET_SCANOUT of a 3D resource) needs the display to give up its scanout, which `VgpuDisplay` does not offer yet. |
| `graphics_device()` texture formats | Images are B8G8R8A8 / R8G8B8A8 colour and D32 depth only, with one mip level: the base contract (`DeviceInfo` with no optional bits) needs no more, and every other format, sampled depth, stencil, MSAA and arrays are refused rather than half-done. |
| Suspend with 3D state | Refused (see M2b). The document's S3 path (no reset, objects kept) needs to know the suspend kind, which `IDriverInstance::suspend()` does not say. |
| "The standard modes up to 8192x8192" (section 12) | The document does not list them. The unit uses the VESA DMT sizes from 640x480 to 8192x8192 at 60 Hz (`kStandard` in `VgpuModes.cpp`, 31 sizes). |
| The CVT mode with EDID (section 12) | The document's sentence can be read as adding the preferred mode only without EDID. The unit adds it (or marks the EDID's mode of that size) in both cases, so that the reported size is always offered; the filter then applies to all preferred modes as the document says. Refresh rates within 0.6 Hz of 60 Hz count as the same mode. |
| Hotplug is pulled, not pushed | `IMonitorSource` has no callback; the monitor layer learns of a change by calling `refresh_connectors()`. The unit never resizes the picture on its own. |
| Panic output (section 12, DRM panic) | Not implemented: `take_over_for_panic()` keeps the default. The command engine takes a `kernel::Mutex` that a stopped core may hold; a lock-free panic path (a reserved slot and descriptors written without the lock) is needed first. |
| Suspend kinds | `IDriverInstance::suspend()` does not say whether it is S3 or S4. The unit resets the device on every suspend (as section 15 does for freeze) and therefore re-creates its resources on every resume; it does not send UNREF before the reset (the reset drops them). |
| Dumb buffers as GUEST blobs (section 12) | With RESOURCE_BLOB and without VIRGL, Linux makes the dumb buffer a GUEST blob. The unit's display always uses a 2D resource with attached backing, which every device accepts; blobs and SET_SCANOUT_BLOB exist (K) but the display does not use them. |
| Large framebuffers | The picture is one contiguous DMA block (8192x8192 needs 256 MiB). When it cannot be had, `initialize()` tries the next (smaller) mode. Scattered pages would need the allocator to hand out page lists. |
| TSan | The threaded tests (VgpuDeviceTest, VgpuControlTest, VgpuRegistrationTest, VgpuResourcesTest, VgpuMsixTest; VgpuVenusThreadsTest in pass 6) were built by hand with `-fsanitize=thread` in build/hosttmp/Vgpu/tsan and pass with no report (pass 4, pass 6). GCC warns that `atomic_thread_fence` is not modelled by TSan (`VgpuShared.hpp` full_barrier); the ring's ordering is carried by the acquire/release accesses as well. The other tests run with no thread. |
| loongarch64 compile warnings | The warnings of that stage (two per source) are the cross toolchain's own note ("triple-implied ABI conflicts with provided target-abi 'lp64s'"), two per source, printed for every unit; the unit's code adds none (x86_64, aarch64, riscv64: 0 warnings). |
| Venus: Vulkan registry structures | The companion tabulates only the Venus structures; the members of the Vulkan core and extension structures the other 330 commands take are "those of the Vulkan registry", which the document does not reproduce. The unit encodes those commands' framing and gives every primitive; the structures themselves are the caller's (the upper Vulkan layer), and vkWriteSamplerDescriptorMESA / vkWriteResourceDescriptorMESA (VkSamplerCreateInfo, VkResourceDescriptorInfoEXT) have no typed encoder for that reason. |
| Venus: SUBMIT_3D-only commands | A command's length follows only from its type and parameters, so the unit cannot walk a caller's multi-command buffer: it refuses a ring submission whose first command is one of the five SUBMIT_3D-only commands; later commands in the same buffer are the caller's responsibility. |
| Venus: waits | Mesa aborts the process after about 895 s; the kernel cannot wait that long, so every wait takes the caller's timeout (5 s by default) and returns Timeout, the ring staying usable. The host model checks rule 1 of vkCreateRingMESA only as "a host blob" (it cannot see the context's attachments from inside the device model's hook). |
| gfxstream capset IDs | Only the Vulkan capset has a documented ID (3); the GLES, composer and magma capsets have layouts but no ID in the hardware document, so `VgpuGfxstream` always opens with capset 3 (GLES and renderControl packets share the stream). |
| gfxstream facts the document leaves open | The start value of the Vulkan sequence number (the unit starts at 1), whether a pNext extension's size word counts its sType (the unit counts everything after the size word), and whether the guest updates `guest_write_pos` after initialising it (the unit only sets it to 0) are not in the document; none was taken from the reference trees. The optional-pointer marker is written as 1 (the document only requires non-zero). |
| gfxstream replies and the data buffer | The document puts the from-host view in the same data buffer as the small chunks; the unit therefore reads replies only after the host consumed every write (`flush()` first), so a reply never meets a chunk still being read. |
| Cross-domain host messages | The document does not say whether the host fills `cmd_size` of RECEIVE/READ; the unit accepts 0 and otherwise requires it to cover the message. It treats the received identifier types 1-7 as valid. |
| Reset read-back has no timeout in Linux | The unit bounds it at 1 s (1 ms interval) and fails start: an unbounded wait would hang the boot. |

## Integration requests

### R1: list the unit
- File: src/Hardware/Driver/Units.list
- Change: `scripts/driver-unit-integrate.sh src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu --apply` (adds the folder).
- Why: the unit is built only by the check script until it is listed.
- Without it: nothing of the unit is in any image; every test runs through `scripts/driver-unit-check.sh`.

### R2: EDID parser in the non-x86 images
- Files: cmake/aarch64.cmake, cmake/riscv64.cmake, cmake/loongarch64.cmake (the kernel source lists that already hold
  `src/Hardware/GraphicsProcessingUnit/FramebufferGpu.cpp`)
- Change: add `src/Hardware/Monitor/Edid.cpp` next to `FramebufferGpu.cpp` in each list (it has no includes beyond its header and no
  floating point).
- Why: the unit is `arch: all` and `VgpuModes.cpp` calls `parse_edid()` (contract 4.2: reuse `Hardware/Monitor/Edid`). Only the x86-64
  image links Edid.cpp today, so the AArch64, RISC-V and LoongArch kernels would not link once the unit is listed.
- Without it: the unit compiles on every architecture (the check only compiles); the tests link Edid.cpp themselves.

### R4: use the unit's graphics device in RenderNode
- File: src/Graphics/RenderNodeAccel.cpp (`graphics::RenderNode::build_accelerated`, and the call that chooses its arguments)
- Change: when the render node's GPU is a driver unit (`GpuNode::unit` set), take `unit->graphics_device()`; when it is non-null and passes
  the existing `self_test()` (and `drawing_test()`), use it as `gpu_device_`/`active_` the way the SVGA branch does, and keep the current
  `VirtioGpu*` branch for the pre-existing driver.
- Why: `VgpuGraphicsDevice` (O3) is reached only through `IDriverInstance::graphics_device()`; no caller asks a unit for it yet.
- Without it: the unit's 3D device is used by its host test only; a virtio-gpu bound by the unit renders in software.

### R5: the unit's DRM uAPI host as the system's render-node host
- File: src/main.cpp (the block that makes `render_node_host` and calls `graphics::virtgpu::set_system_host`, around line 1465), or
  wherever driver units are bound on each architecture.
- Change: when the virtio-gpu is bound by the unit rather than by the pre-existing `hardware::VirtioGpu`, take its instance's
  `hardware::virtio_gpu::vgpu_parts(instance, &parts)` and, when `parts.virtgpu_host` is non-null and `has_3d()`, call
  `graphics::virtgpu::set_system_host(parts.virtgpu_host)` and publish the render node (`RenderNodePci` from the instance's PCI
  address) as is done for the pre-existing driver. Clear the system host (`set_system_host(nullptr)`) before the instance is stopped:
  the host is destroyed by `stop()`.
- Why: `VgpuVirtGpuHost` (O4) is the unit's implementation of `IVirtGpuHost`; Linux programs' `/dev/dri/renderD128`, Windows'
  NtTcosVirtGpu and the kernel's Vulkan (`KernelVulkanOs.cpp`) find the device only through `system_host()`.
- Without it: the unit's uAPI host is used by its host test only; the render node exists only over the pre-existing driver.

### R6: GETPARAM 9 (BLOB_ALIGNMENT) through IVirtGpuHost
- Files: src/Graphics/VirtGpu/IVirtGpuHost.hpp, src/Graphics/VirtGpu/VirtGpuSession.cpp (the GETPARAM switch),
  src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirtGpuHost.hpp (add `override`)
- Change: add `virtual bool blob_alignment(uint32_t* alignment) const { return false; }` to `IVirtGpuHost`; in the Session's GETPARAM add
  `case 9:` that writes the value when the call returns true and fails with ENOENT otherwise; mark the unit's `blob_alignment()` `override`
  (the pre-existing `VirtioVirtGpuHost` can override it from `hardware::VirtioGpu`'s own blob alignment).
- Why: section 17 defines parameter 9; Mesa's Venus driver reads it when HOST_VISIBLE is reported (section 16) to align its blob sizes,
  and the Session answers EINVAL today.
- Without it: GETPARAM 9 is EINVAL for every program; the unit's answer is covered by VgpuVirtGpuHostTest only.

### R3: a hardware cursor on IGraphicsProcessingUnit
- File: src/Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp
- Change: three virtuals with "cannot" defaults:
  `virtual bool set_cursor_image(const uint32_t* argb, uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y) { return false; }`
  (64x64 0xAARRGGBB rows), `virtual bool move_cursor(uint32_t connector, int32_t x, int32_t y) { return false; }`,
  `virtual void hide_cursor() {}`; the desktop uses them when set_cursor_image() returns true and draws its own cursor otherwise.
- Why: section 12's cursor plane exists in the unit (`VgpuDisplay::set_cursor/move_cursor/hide_cursor`) but no upper interface carries a
  cursor, so the desktop cannot use it.
- Without it: the cursor is drawn into the picture by the desktop as on every other framebuffer GPU; VgpuDisplayTest covers the unit's side.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu --test VgpuDeviceTest
python3 -I src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/generate_protocol.py     # regenerates the two device tables
python3 -I src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/generate_companions.py   # regenerates the four companion tables
python3 -I src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/generate_venus.py        # regenerates the Venus tables
python3 -I src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/generate_host_protocols.py   # cross-domain, ASG, Vulkan and GL opcode tables
```

Tests: VgpuDeviceTest, VgpuControlTest, VgpuRegistrationTest, VgpuResourcesTest, VgpuMsixTest and VgpuVenusThreadsTest run with real threads
(`tests/HostThreads.cpp`); VgpuDevicePumpTest, VgpuDisplayTest, VgpuCapsetsTest, VgpuContextsTest, VgpuBlobsTest, VgpuCapsetLayoutsTest, VgpuVirglStreamTest, VgpuNativeTest, VgpuVenusTest, VgpuVirglVideoTest, VgpuCrossDomainTest, VgpuGfxstreamTest and VgpuGraphicsDeviceTest run with no thread (`tests/KernelStubs.cpp`, the completion work pumped from the
wait loops) and no interrupt line; VgpuModesTest is pure. On a real machine look first at the instance's status text ("running", or the
step that failed: "no display information within 5 s", "no display mode could be set", ...).

Last result (wave-2 review, after R6's unit side and the VgpuVenusThreadsTest clock fix):

```
compile x86_64: ok (26 sources, 0 warnings)
compile aarch64: ok (26 sources, 0 warnings)
compile riscv64: ok (26 sources, 0 warnings)
compile loongarch64: ok (26 sources, 51 warnings)   (the toolchain's lp64s note, see Open gaps)
test VgpuDeviceTest .. VgpuVirtGpuHostTest: passed (21 tests)
driver-unit-check: Vgpu passed
```

VgpuVenusThreadsTest failed once under a loaded host (submissions timed out): the test clock ran the host model's round inside one
thread's wait, unlocked, while the other threads' waits moved the shared clock 5 s ahead. The test now gives the driver a clock that runs
one wait at a time (`SerializedTime` in the test); 36 runs, 12 at once on a loaded host, passed. The driver was not changed.
