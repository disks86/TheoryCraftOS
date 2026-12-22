# Intel GPU memory and submission: what Mesa's iris and anv do at run time

Companion to [MemoryAndSubmission.md](MemoryAndSubmission.md), sections 17 and 18. Written by hand (not generated) from Mesa 27.0.0-devel
and Linux 7.4-rc7; the files are named under each heading and in the Sources section at the end. It describes how the two current
user-mode drivers build and chain their batch buffers and how they use fences and sync objects from one frame to the next, so that a
kernel that reimplements the i915 or xe interface can be checked against what those drivers actually send. The first-level ioctl rules
(execbuffer and `EXEC` argument checking, the fence array, the xe sync entries) are in section 17 of the main document and in
[MemoryAndSubmission.IoctlSemantics.md](MemoryAndSubmission.IoctlSemantics.md); iris's batch size, its own chaining and its buffer cache
are in section 3.1 of that companion. This file adds the anv side, the generic DRM sync-object and dma-buf sync-file interfaces both
drivers depend on, and the per-frame pattern of both.

Notation: command encodings are the header dword in hexadecimal; "BBS" is `MI_BATCH_BUFFER_START`, "BBE" `MI_BATCH_BUFFER_END`. Error
names are Linux `errno` values. "Gen 12 and later" includes every Xe part.

## 1. anv: batch buffers of a command buffer

Files: Mesa `src/intel/vulkan/anv_batch_chain.c`, `anv_private.h` (size constants, `anv_cmd_buffer_is_chainable`), `anv_allocator.c`
(`anv_bo_pool_alloc`), `genX_cmd_buffer.c` (`batch_emit_secondary_call`, `batch_emit_return`, `cmd_buffer_begin_companion`),
`genX_cmd_draw_generated_indirect.h`, `genX_cmd_draw_generated_flush.h`; `src/intel/common/mi_builder.h`; command layouts from
`src/intel/genxml/gen90.xml`, `gen120.xml` and `xe2.xml`.

### 1.1 Commands anv uses for chaining

| Command | Header dword | Length | Fields used |
|---|---|---|---|
| BBS, first level, PPGTT | `0x18800101` | 3 dwords | opcode `0x31` in bits 28:23; address-space indicator bit 8 = 1 (PPGTT); second-level bit 22 = 0; predication (bit 15), add-offset (bit 16) and resource-streamer (bit 10) all 0. Dwords 1 and 2: the 64-bit target address in canonical form (bits 63:48 copy bit 47), bits 1:0 zero |
| BBE | `0x05000000` | 1 dword | opcode `0x0a` |
| `MI_NOOP` | `0x00000000` | 1 dword | |
| `MI_STORE_DATA_IMM`, quadword | `0x10000003` | 5 dwords | opcode `0x20`; length field 3 (five dwords); store-qword bit 21 left 0 and use-GGTT bit 22 0 as anv emits it. Dwords 1 and 2: address; dwords 3 and 4: the 64-bit value |
| `MI_ARB_CHECK`, pre-parser off (gen 12 and later) | `0x02800101` | 1 dword | opcode `0x05`; bit 0 pre-parser disable = 1; bit 8 its write-enable mask = 1 |
| `MI_ARB_CHECK`, pre-parser on (gen 12 and later) | `0x02800100` | 1 dword | as above with bit 0 = 0 |
| `MI_MEM_FENCE`, MI-write fence (Xe2 and later) | `0x04800003` | 1 dword | opcode `0x09`; sub-opcode bits 22:17 = 0; fence type bits 1:0: 0 release, 1 acquire, 3 MI write |

The "pre-parser" is the gen 12 command-streamer prefetcher, which decodes commands ahead of execution. Every place where anv jumps
into commands that the GPU itself has just written (a patched return address, generated draw commands) is preceded on gen 12 and
later by the pre-parser-off form and the code reached by the jump turns it back on. On gen 9 to 11 anv emits nothing: it relies on the
prefetcher not following a BBS (anv states this in the generated-draw code; the Skylake and Kaby Lake PRMs say nothing about it, so it
is listed as an open point in section 19 of the main document).

### 1.2 Batch buffer objects and growth

1. Batch buffer objects come from a device-wide pool. A request is rounded up to a power of two, at least 4 KiB; freed objects go to a
   per-size free list and are reused before a new object is created. Pool objects stay allocated (and bound at a fixed GPU address)
   until the device is destroyed, so the kernel sees the same few handles over and over.
2. A command buffer starts with no batch object. The first command allocates one of 8 KiB (the minimum size constant).
3. Every batch object keeps its last 12 bytes (one 3-dword BBS) in reserve: the end pointer used while recording stops 12 bytes short
   of the object's end.
4. When the next command does not fit, anv allocates a new object of size min(max(bytes allocated so far for this command buffer,
   command size + 12, 8 KiB), 16 MiB), rounded up to a power of two by the pool, so each object is about as large as all earlier ones
   together. It then lifts the reserve, writes a BBS to offset 0 of the new object at the current position, records how many bytes
   of the old object are used, and continues in the new one. A single command never straddles two objects; the largest allowed is
   16 MiB.
5. The objects of a command buffer form a list. Every object that the command buffer (and any secondary it calls) uses is also kept
   in a "seen" list, which becomes part of the submission's object list on i915.
6. Reset (`vkResetCommandBuffer`) frees every object but the first, which must be the 8 KiB one, and starts again in it.

### 1.3 Ending a primary command buffer

1. Lift the 12-byte reserve of the current object.
2. Remember the current position as the command buffer's end.
3. If the command buffer is chainable, emit a placeholder BBS (pointing at the start of its own object, to be patched at
   submission); otherwise emit BBE. A command buffer is chainable when it was not recorded with
   `VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT` and is neither a companion render command buffer nor one that owns a companion
   (section 2.4).
4. If the number of dwords written to the object is odd, add an `MI_NOOP`, so every batch ends on a quadword boundary.

### 1.4 Chaining command buffers at submission

Before the ioctl, anv edits the tails of the command buffers it submits together (section 2.1):

1. For each command buffer but the last, the 3 dwords at its end position are overwritten with a BBS (first level, PPGTT) to offset 0
   of the next command buffer's first batch object.
2. The last command buffer's end position gets BBE in its first dword; the two dwords after it keep stale address bits and are never
   reached.
3. Only the first command buffer's first object is named to the kernel as the batch; the hardware follows the jumps through all the
   others.

Because the tails are edited in place, a chained command buffer can be in only one submission at a time, which is what the Vulkan
rules guarantee for command buffers without the simultaneous-use flag. A simultaneous-use command buffer keeps its BBE and is always
submitted alone.

### 1.5 Secondary command buffers

The normal mode is call and return:

1. A secondary starts (gen 12 and later) with the pre-parser-on `MI_ARB_CHECK`, and ends with a BBS whose address is left blank. anv
   remembers the GPU address of that BBS's address field (its dword 1).
2. Where the primary calls the secondary (`vkCmdExecuteCommands`), it emits:
   1. a quadword `MI_STORE_DATA_IMM` whose target is the remembered address field and whose value is filled in at the end of this
      sequence with the address of the primary's next command;
   2. on Xe2 and later, `MI_MEM_FENCE` with the MI-write type, so the store has landed before the command streamer reads that
      memory;
   3. on gen 12 and later, the pre-parser-off `MI_ARB_CHECK`;
   4. a BBS to offset 0 of the secondary's first object.
3. The secondary runs, and its final BBS, rewritten by step 2.1 on the GPU, jumps back to the command after step 2.4.

A secondary can therefore be called several times from one primary and from several primaries, since each call writes its own return
address before jumping. The secondary's batch objects are added to the primary's seen list.

Three older modes remain behind an internal debug flag (`ANV_DEBUG_NO_SECONDARY_CALL`; in this Mesa version the `ANV_DEBUG`
option table has no name for it, so ordinary builds always call and return): copy the commands into the primary (only when the
secondary is one object holding less than 4 KiB of commands), chain (the secondary's tail BBS is patched to return into the primary;
not allowed with simultaneous use), or copy the secondary's objects and chain the copy. A kernel needs nothing extra for any of them.

### 1.6 Indirect-draw generation batch

For indirect draws whose maximum draw count reaches a threshold (configuration option `generated_indirect_threshold`, default 4;
not used when a tessellation control shader is bound on parts needing Wa_1306463417 or Wa_16011107343), anv runs a small shader that
writes 3D draw commands into memory, and executes them. There are two modes:

1. In place (maximum draw count below `generated_indirect_ring_threshold`, default 100). The command buffer has a second list of batch
   objects, the generation batch, which grows like the main one (section 1.2, without the 8 KiB minimum). At the first such draw
   since the last flush the main batch jumps (BBS) into the generation batch; on gen 12 and later the `MI_ARB_CHECK` placed at the
   return point re-enables the pre-parser. Each draw reserves space for its commands in the main batch and adds dispatches of the
   generation shader to the generation batch, which writes the commands into that reserved space. When the generated draws are
   flushed, the generation batch gets a `PIPE_CONTROL` (data-cache flush and command-streamer stall; on gen 9 also render-target
   flush and vertex-fetch cache invalidate), then the pre-parser-off `MI_ARB_CHECK` (gen 12 and later) and a BBS back to the return
   point in the main batch.
2. Ring (maximum draw count at or above that threshold). A ring object from the batch pool holds, in order, a pre-parser-on
   `MI_ARB_CHECK` (gen 12 and later), up to 8192 generated draw commands, one BBS slot, and on gen 9 a draw-ID array. The main batch disables the pre-parser (gen 12 and later) and
   jumps to the ring; the BBS after the generated commands jumps either back to an "increment" point in the main batch (stall, add the
   ring size to the base draw number in memory, invalidate the constant cache, jump back to the generation shader) when more draws
   remain, or to an "end" point when all have run.

### 1.7 Internal and asynchronous batches

anv also submits batches that are not command buffers: an initial state batch per queue at queue creation, timestamp and trace
batches ("utrace"), and others. Each is a list of pool objects: the first is 8 KiB, and each further one is twice the size of all
earlier ones together, chained with the same BBS. Such a batch can carry its own binary sync object to signal; the queue's initial batch
does, and anv frees it at a later submission once a zero-timeout wait on that sync object reports it complete. A device-wide 4 KiB "trivial batch" holds just BBE and `MI_NOOP`: it is submitted whenever a queue submission has fences but no
command buffers.

### 1.8 CPU cache flushing of batches

Batch pool objects are allocated host-cached and coherent, so normally nothing is flushed. On an integrated part whose memory types
include a host-visible type that is not host-coherent, anv flushes the CPU cache lines of every used batch object (fence, `clflush` of
each line, fence) before submission when the pool's objects are cached but not coherent, and also flushes the 8 bytes it patches when
linking batch objects.

## 2. anv: submission paths

Files: Mesa `src/intel/vulkan/anv_batch_chain.c` (`anv_queue_submit`, `anv_queue_exec_locked`), `i915/anv_batch_chain.c`,
`xe/anv_batch_chain.c`, `i915/anv_queue.c`, `xe/anv_queue.c`, `i915/anv_kmd_backend.c`, `anv_device.c`, `anv_queue.c`, `anv_private.h`
(`anv_queue_post_submit`); `src/intel/common/intel_gem.h`, `i915/intel_gem.h`, `xe/intel_gem.h`, `xe/intel_queue.c`,
`intel_bind_timeline.c`.

### 2.1 Splitting a `vkQueueSubmit`

1. Sparse binding submissions take a separate path (VM binds on xe, TR-TT on i915) and are not described here.
2. Command buffers with no batch object (nothing recorded) are dropped.
3. If none remain, one kernel submission is made with the trivial batch, all the waits and all the signals.
4. Otherwise consecutive command buffers are grouped: the next one joins the group if both are chainable (section 1.3) and their
   performance-query pools are the same or one has none. Each group becomes one kernel submission. The waits go only on the first
   submission and the signals only on the last; the kernel's per-queue ordering (one context or exec queue per Vulkan queue) carries the
   dependency between them.
5. The whole step runs under a device mutex, because block pools may be resized and the object list must not change meanwhile.

### 2.2 The i915 execbuffer anv builds

Context and engine:

- When the kernel reports the engines (`DRM_I915_QUERY_ENGINE_INFO`) and allows a context to be created with a VM (`has_vm_control`),
  each queue owns a context with a one-entry engine map for its engine class and the device's shared VM; execbuffer flags select
  engine index 0, and `rsvd1` holds that context. Copy and compute queues get a second such context on the render engine (the
  companion, section 2.4). Queue priority is set on the context.
- Without VM control, one device context has an engine map of all queues and the flags select the queue's index.
- Without engine information, the legacy selectors are used: blitter, render, or the video selector with the first-instance bit.

Object list, in this order (an object appears once; a later request for the write flag adds it):

1. The workaround object (it carries a driver identification string at its start, which ends up in error states).
2. The shader-printf object, if any.
3. For each command buffer: the objects its surface states reference, every batch object in its seen list, and its dynamic objects.
4. Every object of the device-wide pools: scratch surface states, bindless surface states, indirect push descriptors, internal
   surface states, dynamic state, the shader heap, binding tables, the auxiliary translation table, push-descriptor buffers.
5. Every memory object the application has allocated (descriptor indexing makes per-command-buffer tracking impossible), the TR-TT
   page-table objects, and every image's private object.
6. The real object behind the first batch object is moved to the last slot (anv does not use `BATCH_FIRST`).

Object flags: `PINNED` always (soft-pinning, address in `offset`); `SUPPORTS_48B_ADDRESS` unless the object must be below 4 GiB;
`CAPTURE` for objects requested for error capture (all batch objects); `ASYNC` for every object that has no implicit synchronisation,
which is all of them except imported or exported memory bound to an image outside the window system (end of section 5.3); `WRITE` only for
such images used as colour attachments when a configuration option asks for it. The kernel's implicit read/write tracking therefore
does nothing for almost every object, and the list serves only to keep objects resident.

Execbuffer fields: `batch_start_offset` is the batch object's offset inside its real object (batch objects may be sub-allocations of a
larger one), `batch_len` 0 (to the end of the object; for the trivial batch, 8), flags `NO_RELOC`, `HANDLE_LUT` and the engine
selection. Fences:

- Each wait and each signal becomes a `drm_i915_gem_exec_fence` entry (handle; bit 0 wait, bit 1 signal). A timeline wait or signal
  with value 0 is dropped before it reaches the kernel; a binary sync object always gets value 0.
- If no entry has a timeline value, the array goes in `cliprects_ptr`/`num_cliprects` with `FENCE_ARRAY`.
- If any entry does, a `DRM_I915_GEM_EXECBUFFER_EXT_TIMELINE_FENCES` extension (name 0) with the handle array and a parallel array of
  values is appended to the extension chain in `cliprects_ptr`, with `USE_EXTENSIONS`.
- anv never uses `FENCE_IN`, `FENCE_OUT` or `FENCE_SUBMIT`.

A performance query pass adds one more execbuffer just before the main one: a single object (the query pool object), the batch at the
pass's preamble offset, `HANDLE_LUT` and the engine only. Internal batches (section 1.7) use the workaround object, their own batch
objects, their waits and signals, and the same flags.

### 2.3 The xe exec anv builds

Each queue owns an exec queue (width 1, all instances of its engine class as placements, the device VM, a priority property, and for
render queues the property that disables the state-cache performance fix where the hardware does not need a flush on render-target
changes), plus for copy and compute queues a companion exec queue on the render class, plus for sparse queues a VM-bind queue.

An `EXEC` call carries:

- `address`: the GPU address of the first command buffer's first batch object (or the trivial batch).
- `num_batch_buffer` 1, except for one case: no command buffers, no waits, and a single signal on a sync object that is not shareable
  (how the Vulkan runtime implements `vkQueueWaitIdle`); then 0, which makes the kernel signal the sync object with the queue's last
  fence (IoctlSemantics 2.1, step 5).
- Sync entries: each Vulkan wait and signal as a `drm_xe_sync` of type sync object (value 0) or timeline sync object (value non-zero),
  the signal flag for signals; then one wait on the device's VM-bind timeline sync object at its latest point, so the batch cannot run
  before every earlier VM bind has completed. The bind wait is left out only when there are no command buffers. The bind timeline is a
  sync object created signalled; each bind increments its point, and the device's first binds happen at device creation, so the point
  is non-zero by the first `EXEC` (the kernel rejects a timeline entry with value 0).

`anv` never uses user fences. To wait for an exec queue to go idle (for example before destroying it) it creates a sync object, makes an
`EXEC` with `num_batch_buffer` 0 that signals it, waits on it with no timeout, and destroys it.

### 2.4 Companion render submissions

Copy and compute queues can need render-engine work (blits and clears anv implements with the 3D pipeline). Such work is recorded in a
companion command buffer and submitted to the companion context or exec queue:

1. A command buffer with a companion is never chained (section 1.3) and is submitted alone.
2. The main submission carries the waits but no signals.
3. The companion submission carries the same waits and signals the queue's companion sync object.
4. A third submission on the main queue, with no command buffers (trivial batch), waits on the companion sync object and carries the
   application's signals.

### 2.5 Errors and retries

- Every ioctl goes through a wrapper that repeats it while it fails with `EINTR` or `EAGAIN`.
- Execbuffer and `EXEC` failing with `ENOMEM` are tried up to 80 times in all; after failed attempt n (counted from 0) anv sleeps
  100 x n x n microseconds (so the first retry follows at once; about 17 s in all; a warning when n reaches 40).
- Any other failure of execbuffer or `EXEC` marks the queue lost (`VK_ERROR_DEVICE_LOST`); there is no retry. A kernel must therefore
  not return a transient error other than those three.
- With the debug option that serialises submissions (`INTEL_DEBUG=sync`, the shader-printf option, or BVH dumps) every submission
  also signals a per-queue sync object and anv waits on it with no timeout after the ioctl.

## 3. DRM sync objects and sync files

Both drivers synchronise through the generic DRM sync-object ioctls and, for buffers shared with other processes, through sync files
and the dma-buf sync-file ioctls. These belong to the DRM core and to dma-buf, not to i915 or xe, but neither driver runs without them.
Files: Linux `include/uapi/drm/drm.h`, `drivers/gpu/drm/drm_syncobj.c`, `drm_timeout.c`, `drm_ioctl.c`, `drivers/dma-buf/dma-buf.c`,
`dma-fence-chain.c`, `include/uapi/linux/dma-buf.h`, `include/uapi/linux/sync_file.h`; behaviour cross-checked against igt-gpu-tools
`tests/syncobj_basic.c`, `syncobj_wait.c`, `syncobj_timeline.c`, `syncobj_eventfd.c`.

### 3.1 Model

- A sync object is a kernel object holding at most one fence pointer. A handle names it within one DRM file; handles start at 1. It can
  also be wrapped in its own file descriptor (an "opaque" fd) to pass between processes.
- Binary use: the pointer is replaced as a whole. Signalling it from user space installs a fence that is already signalled; resetting
  sets the pointer to none. A sync object with no fence is "unsubmitted".
- Timeline use: the pointer is a chain of points, each a fence tagged with a 64-bit value. Adding a point links a new chain node in
  front; the newest node's value is the timeline's last submitted point. Looking up point P walks from the newest node to the oldest
  node whose value is still at least P: P = 0 means the whole current fence; P above the newest value means "not submitted yet"; a P
  whose node has signalled and been collected yields an already-signalled fence. Points should be added in increasing order (an
  out-of-order point is accepted, only logged, and can make the query below return 0).
- A sync file is a file descriptor wrapping one fence (possibly a merge of several). It is what crosses to other drivers and processes.
- A submission (execbuffer, `EXEC`) that signals a binary sync object replaces its fence at the time of the ioctl, before returning;
  one that signals a timeline point adds the point then. So any wait or export issued after the ioctl returns sees the new fence.

### 3.2 Ioctls

All are allowed on render nodes. A driver without the sync-object feature returns `EOPNOTSUPP` from every one; a driver without the
timeline feature returns it from those marked (T). i915 and xe have both features; `GET_CAP` `DRM_CAP_SYNCOBJ` (`0x13`) and
`DRM_CAP_SYNCOBJ_TIMELINE` (`0x14`) report them.

| Ioctl | Number | Request code | Argument (bytes) |
|---|---|---|---|
| `SYNCOBJ_CREATE` | `0xbf` | `0xc00864bf` | `drm_syncobj_create` (8) |
| `SYNCOBJ_DESTROY` | `0xc0` | `0xc00864c0` | `drm_syncobj_destroy` (8) |
| `SYNCOBJ_HANDLE_TO_FD` | `0xc1` | `0xc01864c1` | `drm_syncobj_handle` (24) |
| `SYNCOBJ_FD_TO_HANDLE` | `0xc2` | `0xc01864c2` | `drm_syncobj_handle` (24) |
| `SYNCOBJ_WAIT` | `0xc3` | `0xc02864c3` | `drm_syncobj_wait` (40) |
| `SYNCOBJ_RESET` | `0xc4` | `0xc01064c4` | `drm_syncobj_array` (16) |
| `SYNCOBJ_SIGNAL` | `0xc5` | `0xc01064c5` | `drm_syncobj_array` (16) |
| `SYNCOBJ_TIMELINE_WAIT` (T) | `0xca` | `0xc03064ca` | `drm_syncobj_timeline_wait` (48) |
| `SYNCOBJ_QUERY` (T) | `0xcb` | `0xc01864cb` | `drm_syncobj_timeline_array` (24) |
| `SYNCOBJ_TRANSFER` (T) | `0xcc` | `0xc02064cc` | `drm_syncobj_transfer` (32) |
| `SYNCOBJ_TIMELINE_SIGNAL` (T) | `0xcd` | `0xc01864cd` | `drm_syncobj_timeline_array` (24) |
| `SYNCOBJ_EVENTFD` (T) | `0xcf` | `0xc01864cf` | `drm_syncobj_eventfd` (24) |

Request codes are the Linux `_IOWR('d', number, size)` encoding.

Structure layouts (byte offset: field):

| Structure | Layout |
|---|---|
| `drm_syncobj_create` | 0 `handle` (out), 4 `flags` (bit 0 create signalled) |
| `drm_syncobj_destroy` | 0 `handle`, 4 `pad` |
| `drm_syncobj_handle` | 0 `handle`, 4 `flags`, 8 `fd` (signed), 12 `pad`, 16 `point` (64-bit) |
| `drm_syncobj_wait` | 0 `handles` (pointer to a u32 array), 8 `timeout_nsec` (signed 64-bit, absolute), 16 `count_handles`, 20 `flags`, 24 `first_signaled` (out), 28 `pad`, 32 `deadline_nsec` |
| `drm_syncobj_timeline_wait` | 0 `handles`, 8 `points` (pointer to a u64 array), 16 `timeout_nsec`, 24 `count_handles`, 28 `flags`, 32 `first_signaled` (out), 36 `pad`, 40 `deadline_nsec` |
| `drm_syncobj_array` | 0 `handles`, 8 `count_handles`, 12 `pad` |
| `drm_syncobj_timeline_array` | 0 `handles`, 8 `points`, 16 `count_handles`, 20 `flags` |
| `drm_syncobj_transfer` | 0 `src_handle`, 4 `dst_handle`, 8 `src_point`, 16 `dst_point`, 24 `flags`, 28 `pad` |
| `drm_syncobj_eventfd` | 0 `handle`, 4 `flags`, 8 `point`, 16 `fd` (an eventfd), 20 `pad` |

Flag values: handle-to-fd bit 0 export a sync file, bit 1 use `point`; fd-to-handle bit 0 import a sync file, bit 1 use `point`; wait
bit 0 wait for all (otherwise any), bit 1 wait for submit, bit 2 wait for available (timeline wait and eventfd only), bit 3 apply
`deadline_nsec` as a deadline hint to the fences; query bit 0 return the last submitted point instead of the last signalled one.

### 3.3 Rules and error codes

Handle arrays: more than 1048576 handles `EINVAL`; unreadable array `EFAULT`; any unknown handle `ENOENT` (nothing is done).

1. `CREATE`: flags other than bit 0 `EINVAL`. With bit 0 the new object holds a signalled fence; without it, no fence.
2. `DESTROY`: `pad` non-zero `EINVAL`; unknown handle `EINVAL` (not `ENOENT`). Destroying the handle drops one reference; the object
   lives on while an fd or another handle refers to it.
3. `HANDLE_TO_FD`: `pad` non-zero or unknown flags `EINVAL`.
   - With bit 0: look up the fence (at `point` when bit 1 is set, else the whole fence) without waiting; if there is none (unsubmitted,
     or a point above the newest) `EINVAL`; unknown handle `ENOENT`. Otherwise a new sync file (close-on-exec) is returned in `fd`.
   - Without bit 0: `point` must be 0 (`EINVAL`); unknown handle `EINVAL`; returns an opaque fd (close-on-exec) for the object itself.
4. `FD_TO_HANDLE`: `pad` non-zero or unknown flags `EINVAL`.
   - With bit 0: `fd` must be a sync file (`EINVAL`); `handle` must name an existing object (`ENOENT`). With bit 1 and `point`
     non-zero, the sync file's fence is added as that timeline point; otherwise it replaces the object's fence.
   - Without bit 0: `point` must be 0 (`EINVAL`); `fd` must be a sync-object fd (`EINVAL`); returns a new handle to the same object.
5. `RESET`: `pad` non-zero or `count_handles` 0 `EINVAL`. Each object's fence is set to none.
6. `SIGNAL`: same checks. Each object gets an already-signalled fence (binary signal).
7. `TIMELINE_SIGNAL` (T): `flags` non-zero or `count_handles` 0 `EINVAL`. For each object a point with the given value (0 if `points`
   is null) is added, backed by an already-signalled fence.
8. `QUERY` (T): flags other than bit 0, or `count_handles` 0, `EINVAL`. For each object the value written is: 0 if it holds no chain
   (a binary object, or none); with bit 0, the newest point's value; otherwise the highest point that has signalled, found by walking
   the chain from the newest node while the nodes belong to the same chain.
9. `TRANSFER` (T): `pad` non-zero `EINVAL`; unknown destination `ENOENT`; `flags` other than wait-for-submit (bit 1) `EINVAL`. The
   source fence at `src_point` is looked up (waiting for it to be submitted, for at most 5 seconds, `ETIME` after that, when bit 1 is
   set; otherwise an unsubmitted source is `EINVAL`). With `dst_point` non-zero it is added to the destination as that point (with any
   chain flattened into one fence); with 0 it replaces the destination's fence.
10. `WAIT` and `TIMELINE_WAIT` (T): flags other than those listed `EINVAL` (wait-for-available is not allowed in `WAIT`); `count_handles`
    0 returns success at once. The timeout is an absolute `CLOCK_MONOTONIC` time in nanoseconds: 0 or a time already past means poll
    once; the largest values are clamped to the longest possible sleep. For each handle the fence at its point (0 for `WAIT`) is looked
    up first:
    - If any is unsubmitted and neither wait-for-submit nor wait-for-available is set: `EINVAL` immediately, even if others are ready.
    - With either flag, an unsubmitted entry is waited for until a submission installs its fence (or point).
    - With wait-for-available, an entry counts as done as soon as its fence exists; it need not have signalled.
    - Otherwise an entry is done when its fence has signalled.
    - Without wait-all, the call returns when any entry is done and stores its index in `first_signaled`; with wait-all it returns when
      all are. On timeout `ETIME`; on a signal `ERESTARTSYS` (restarted by the C library or seen as `EINTR`).
11. `EVENTFD` (T): flags other than wait-for-available, or `pad` non-zero, `EINVAL`; unknown handle `ENOENT`; a bad eventfd fails with
    the eventfd lookup error. The eventfd is incremented once when the point becomes available (with the flag) or signals (without it),
    immediately if that has already happened. Neither driver uses it.

### 3.4 Sync files and dma-buf implicit fences

| Ioctl (on the fd it names) | Request code | Argument |
|---|---|---|
| `SYNC_IOC_MERGE` (sync file) | `0xc0303e03` | `sync_merge_data` (48 bytes): 0 `name[32]`, 32 `fd2`, 36 `fence` (out), 40 `flags`, 44 `pad` |
| `DMA_BUF_IOCTL_EXPORT_SYNC_FILE` (dma-buf) | `0xc0086202` | `dma_buf_export_sync_file` (8 bytes): 0 `flags`, 4 `fd` (out) |
| `DMA_BUF_IOCTL_IMPORT_SYNC_FILE` (dma-buf) | `0x40086203` | `dma_buf_import_sync_file` (8 bytes): 0 `flags`, 4 `fd` |

- Merge returns a new sync file (in `fence`, close-on-exec) that signals when both inputs have. `flags` or `pad` non-zero `EINVAL`;
  `fd2` not a sync file `ENOENT`; the last byte of `name` is forced to zero.
- Export: `flags` must be read (bit 0), write (bit 1) or both, else `EINVAL`. With write (alone or with read) the sync file waits for
  every fence on the buffer, readers and writers; with read alone, only for writers. A buffer with no fences yields an
  already-signalled sync file. The fd is close-on-exec.
- Import: same flag rule; `fd` must be a sync file (`EINVAL`). The fence (each component of a merged one) is added to the buffer's
  reservation as a write fence when the write bit is set, otherwise as a read fence. Fences already there stay; import adds, it does not
  replace.
- These two are how user space joins explicit synchronisation (sync objects) with the implicit fences that compositors, display
  drivers and media drivers rely on.

## 4. iris: synchronisation and the per-frame pattern

Files: Mesa `src/gallium/drivers/iris/iris_fence.c`, `iris_fine_fence.c`, `iris_fine_fence.h`, `iris_batch.c`, `iris_batch.h`,
`iris_bufmgr.c` (`iris_bo_export_sync_state`, `iris_bo_import_sync_state`, `iris_bo_wait_syncobj`, `iris_bo_busy`), `iris_screen.c`
(`iris_detect_kernel_features`), `iris_context.c`, `i915/iris_kmd_backend.c`, `xe/iris_kmd_backend.c`; `src/intel/common/intel_gem.c`
(`intel_gem_supports_syncobj_wait`); `src/gallium/frontends/dri/dri_drawable.c` (`dri_flush`).

### 4.1 One sync object per batch

iris keeps up to three batches per context (render, compute, and from gen 12 a blitter batch), each with its own i915 context or xe exec
queue. Every batch has a list of fences in exactly the i915 `drm_i915_gem_exec_fence` layout (handle, bit 0 wait, bit 1 signal):

1. When a batch is started, iris creates a new binary sync object (`SYNCOBJ_CREATE`, no flags) and puts it first in the list as the
   batch's signal. So every batch flush creates one sync object; it is destroyed when the last reference (fences, other batches,
   buffer tracking) goes away. A kernel sees a steady stream of create and destroy calls, several per frame.
2. Waits are added behind it (sections 4.2 to 4.4). Before a new wait is added from a GL wait call, waits whose sync object a
   zero-timeout `SYNCOBJ_WAIT` reports signalled are dropped from the list.
3. At flush: i915 passes the list with `FENCE_ARRAY`; xe turns each entry into a binary sync-object `drm_xe_sync` (the signal flag
   for the signal entry) and adds a wait on the VM-bind timeline at its latest point, as anv does (section 2.3).

### 4.2 Buffer dependency tracking

iris does not rely on the kernel's implicit tracking between its own batches (non-shared objects are `ASYNC` on i915, and xe has none).
For each buffer object it keeps, per screen and per batch kind, the sync object of the last batch that read it and of the last that
wrote it. At submission, under one lock for the whole buffer manager:

1. For every object in the batch and every batch kind: if another batch has written it, wait on that batch's sync object; if this batch
   writes it, also wait on the last readers'. Each such sync object is added at most once, then dropped from the object's record.
2. The object's read (or write) record for this batch kind is set to this batch's signal sync object.

Busy checks and CPU waits (`iris_bo_busy`, `iris_bo_wait`) collect every recorded sync object of the object and do one `SYNCOBJ_WAIT`
with wait-all and an absolute timeout (now for a busy check, so `ETIME` means busy); on success all records are cleared. On i915 a
shared (external) object uses `GEM_BUSY` and `GEM_WAIT` instead; on xe a shared object's dma-buf fences are exported (section 4.4) and
added to the wait.

### 4.3 Fences seen by GL

- At the end of every batch iris emits a `PIPE_CONTROL` that flushes the render-target, tile, depth and data caches (on the compute
  batch only the data cache) and writes a 32-bit sequence number to a per-batch slot in a mapped buffer; the batch's last such
  "fine fence" pairs that sequence number with the batch's sync object.
- `flush` with an output fence (`glFenceSync`, `glFlush` from the window system): every batch with commands is submitted, and the fence
  records, per batch, the last fine fence (if not already passed). With a deferred flush (allowed only when the kernel supports
  wait-for-submit) nothing is submitted: a fine fence is written into the current batch and the fence remembers the context.
- `fence_finish` (`glClientWaitSync`, `eglClientWaitSync`): fine fences whose sequence number has already appeared in memory are skipped
  without a system call. If the fence was deferred by this context, the batches it covers are submitted now. Then one `SYNCOBJ_WAIT`
  on the remaining sync objects with wait-all, the timeout converted to absolute time, and wait-for-submit added only when the fence was
  deferred by another context (which may submit later from its own thread).
- `fence_get_fd` (`EGL_ANDROID_native_fence_sync` export): each sync object still pending is exported as a sync file
  (`HANDLE_TO_FD` bit 0) and the files are merged with `SYNC_IOC_MERGE`. If none is pending, iris creates a signalled sync object, exports
  it and destroys it. Deferred fences cannot be exported.
- `create_fence_fd`: a sync file is imported by creating a signalled sync object and replacing its fence with `FD_TO_HANDLE` bit 0; an
  opaque sync-object fd is imported with `FD_TO_HANDLE` without flags. Such fences have no sequence number and are always waited on
  through the sync object.
- `fence_server_sync` (`glWaitSync`, semaphore waits): for an imported fence, first a `SYNCOBJ_TIMELINE_WAIT` with wait-for-available and
  an infinite timeout, so that the later submission cannot fail with `EINVAL` on an unsubmitted sync object; then every batch is flushed
  and gets a wait entry on the fence's sync objects.
- `fence_server_signal` (semaphore signal): the render batch acts as a join. Other batches with commands are flushed and their sync
  objects become waits of the render batch; for idle ones the last unfinished sync object is used. The fence's sync objects are added
  as signal entries of the render batch, which is flushed at once, even if it has no commands (the "contains fence signal" case: the
  batch is just the closing commands).

### 4.4 Buffers shared with other processes

- i915: shared objects (imported or exported) are listed without `ASYNC`, so the kernel's implicit synchronisation applies: the batch
  waits for the object's existing fences, and its own fence is added to the object as a read or, with `WRITE`, a write fence.
- xe has no implicit synchronisation, so iris does it around each `EXEC`, under the same lock:
  1. For every shared object in the batch: `DMA_BUF_IOCTL_EXPORT_SYNC_FILE` with read and write on its dma-buf fd, then import that sync
     file into a new sync object (`FD_TO_HANDLE` bit 0) and add it as a wait of the batch.
  2. Submit.
  3. Export the batch's signal sync object as a sync file (`HANDLE_TO_FD` bit 0) and import it into every shared object's dma-buf with
     `DMA_BUF_IOCTL_IMPORT_SYNC_FILE` and the write flag (every shared object is treated as written).
  This relies on rule 3.1, last item: the sync object already holds the new job's fence when `EXEC` returns.

### 4.5 Per frame

What `eglSwapBuffers` or `glXSwapBuffers` amounts to on the DRI path:

1. The window-system front end flushes the context with the end-of-frame flag and asks for an output fence. Shared buffers marked dirty
   are resolved first (the auxiliary surface data a consumer cannot read). Every batch with commands is submitted (section 4.1).
2. Throttling (on unless disabled by configuration): the front end waits with an infinite timeout (`fence_finish`, section 4.3) on the
   fence it got at the previous swap of this drawable, then keeps the new one. So the CPU runs at most one frame ahead of the GPU per
   drawable.
3. The buffer itself is handed to the compositor (DRI3 or Wayland), with synchronisation through the buffer's implicit fences: on i915
   because the kernel attached the batch's fence to the shared object, on xe because iris imported it (section 4.4).

A typical frame therefore produces, per batch used: one `SYNCOBJ_CREATE`, one execbuffer or `EXEC`, a few `SYNCOBJ_WAIT` calls with
zero or absolute timeouts, and, on xe with shared buffers, the export/import pairs of section 4.4; plus one `SYNCOBJ_WAIT` with an
infinite timeout for the throttle, and `SYNCOBJ_DESTROY` calls as old sync objects lose their last reference.

### 4.6 Failures

- Kernel feature probe at start-up: create a sync object without a fence and wait on it with wait-for-submit and timeout 0 (the handle
  array is the create structure, whose first field is the handle). `ETIME` means wait-for-submit is supported (deferred flushes are then
  enabled); any other result means it is not. A kernel must return `ETIME` here, not `EINVAL`.
- If a batch submission fails, iris signals the batch's sync object with `SYNCOBJ_SIGNAL`, because later batches that wait on it would
  otherwise fail with `EINVAL` (waiting on a sync object without a fence).
- `EIO` from i915 or `ECANCELED` from xe means the context or exec queue was banned after a hang: iris asks the kernel for the reset
  status, replaces the context, reports the loss to the application and carries on. Any other failure aborts the process.

## 5. anv: synchronisation and the per-frame pattern

Files: Mesa `src/vulkan/runtime/vk_drm_syncobj.c`, `vk_device.c` (`get_timeline_mode`), `vk_queue.c`; `src/util/u_sync_provider.c`;
`src/vulkan/wsi/wsi_common.c` (`wsi_common_queue_present`, `wsi_signal_semaphore_for_image`, `wsi_signal_fence_for_image`),
`wsi_common_drm.c`; `src/intel/vulkan/anv_physical_device.c`, `anv_device.c`, `anv_wsi.c`, `anv_queue.c`.

### 5.1 One sync-object type for everything

anv's only synchronisation primitive is the DRM sync object: Vulkan fences and binary semaphores are binary sync objects, timeline
semaphores are timeline sync objects, and no other kind exists. At start-up the Vulkan runtime probes the device: it reads
`DRM_CAP_SYNCOBJ_TIMELINE`, creates a signalled sync object, and checks that a zero-timeout `SYNCOBJ_WAIT` with wait-all succeeds on it.
anv assumes timeline support and CPU waits (it asserts both) and has no fallback.

Because the type has timelines but cannot wait before signal inside the kernel, the runtime runs in "assisted" mode: submissions go
straight to the kernel from the calling thread, but before each one it checks, with a zero-timeout `SYNCOBJ_TIMELINE_WAIT` using
wait-for-available, wait-for-submit and wait-all, whether every point the submission waits on already has a fence. If one does not
(`ETIME`; the application submitted a wait before the matching signal), the queue switches to a submission thread for good. That thread
waits for each submission's points to become available (the same ioctl with an infinite timeout) before calling execbuffer or `EXEC`,
so the kernel never sees a wait on an unsubmitted point. (The environment variable `MESA_VK_ENABLE_SUBMIT_THREAD`, when set, replaces
this on-demand choice: true always uses the thread, false never does.) Binary semaphore waits are moved into temporary sync objects first (section
5.2, move) so that later signals of the same semaphore do not race with the thread.

### 5.2 Vulkan operations and the ioctls they become

| Vulkan operation | Kernel calls |
|---|---|
| Create a fence or binary semaphore | `SYNCOBJ_CREATE` (signalled flag for a fence created signalled) |
| Create a timeline semaphore with an initial value | `SYNCOBJ_CREATE`, then `TIMELINE_SIGNAL` of that value |
| `vkQueueSubmit` | execbuffer or `EXEC` with the waits and signals (sections 2.2, 2.3); in threaded mode, after the wait-for-available wait |
| `vkWaitForFences`, `vkWaitSemaphores` | `SYNCOBJ_WAIT` (all binary) or `TIMELINE_WAIT` (any timeline), always with wait-for-submit, with wait-all unless "any" was asked; timeline waits for value 0 are dropped; the absolute timeout clamped to the largest signed value; `ETIME` becomes `VK_TIMEOUT` |
| `vkGetFenceStatus` | the same wait with a timeout of 0 |
| `vkResetFences` | `SYNCOBJ_RESET` |
| `vkSignalSemaphore` | `TIMELINE_SIGNAL` |
| `vkGetSemaphoreCounterValue` | `SYNCOBJ_QUERY` without flags |
| Export or import an opaque fd | `HANDLE_TO_FD` / `FD_TO_HANDLE` without flags; an import replaces the object's handle with the new one and destroys the old |
| Export or import a sync fd | `HANDLE_TO_FD` / `FD_TO_HANDLE` with bit 0 |
| Move one binary payload into another (temporary imports, threaded waits) | both private: `SYNCOBJ_RESET` of the destination, then the two handles are swapped in user space; either shared: export the source as a sync file, import it into the destination, reset the source |
| Copy payloads (signal some sync objects when others complete, without a GPU submission) | one wait: `SYNCOBJ_TRANSFER` from it into each signal (into point 0 for binary, the signal value for timeline); several waits: create a temporary sync object, transfer wait i into its point i + 1, transfer its point 0 into each signal, destroy it |
| Wait for a binary sync object to become pending (rare) | `TIMELINE_WAIT` with wait-for-available even for binary objects; on a kernel without timelines the runtime instead retries `HANDLE_TO_FD` with bit 0 until it stops failing |

### 5.3 Per frame

What one iteration of a typical render loop costs (`vkAcquireNextImageKHR`, `vkQueueSubmit`, `vkQueuePresentKHR`), with the common
window-system code in `wsi_common.c`:

1. **Acquire.** The window-system backend picks a free image. The application's semaphore and fence for the acquire get a temporary
   payload:
   - With implicit synchronisation (no explicit-sync protocol), export the image's dma-buf fences with
     `DMA_BUF_IOCTL_EXPORT_SYNC_FILE` (read and write: wait for the compositor's reads to finish) and import that sync file into a new
     sync object (`FD_TO_HANDLE` bit 0), which becomes the semaphore's or fence's temporary payload.
   - With explicit synchronisation (Wayland `linux-drm-syncobj`), the image has two timeline sync objects shared with the compositor,
     an acquire timeline and a release timeline. The release point of the last present (and the acquire point) are each transferred
     into a temporary binary sync object (`TRANSFER`, which fails if the compositor has not yet materialised the point), exported as
     sync files, merged, and imported as the temporary payload. If no release point exists yet, the payload is simply a signalled one.
   - If the kernel lacks the dma-buf sync-file ioctls, the payload is a dummy that is always signalled: no synchronisation with the
     compositor happens at all. The runtime detects this once per device by exporting and re-importing a sync file on a 4 KiB
     exportable memory object; `ENOTTY`, `EBADF` or `ENOSYS` from either ioctl means "not supported".
2. **Submit.** The application's command buffers go to the kernel with the acquire semaphore as a wait and its render-done semaphore as
   a signal (section 2).
3. **Present.** For each swapchain:
   1. Throttle: each image has its own fence. If the image has been presented before, wait on its fence with no timeout and reset it
      (`SYNCOBJ_WAIT`, then `SYNCOBJ_RESET`); otherwise create it.
   2. One queue submission waits on the application's present semaphores and signals the image's fence, plus the per-swapchain dma-buf
      semaphore (implicit synchronisation) or the next acquire-timeline point (explicit synchronisation), plus the present-id timeline
      point when present-wait is in use, plus any fence the application passed with the present. The command buffers are only those of
      a copy into a linear or foreign-GPU buffer, when the swapchain needs one; otherwise there are none, so anv submits the trivial
      batch (section 1.7).
   3. Implicit synchronisation: export the dma-buf semaphore as a sync file (`HANDLE_TO_FD` bit 0) and import it into the image's
      dma-buf with `DMA_BUF_IOCTL_IMPORT_SYNC_FILE` (read and write). This adds the GPU's completion to the buffer's fences, so the
      compositor and the display driver wait for it.
   4. Hand the image to the compositor or the display.

Window-system images are allocated with the scanout flag and without implicit synchronisation (on i915 they are `ASYNC`); all of their
synchronisation goes through the steps above. Other imported or exported memory that is bound to an image (for example a video
surface shared with VA-API) is created with implicit synchronisation, so on i915 it is listed without `ASYNC` and the kernel orders it;
on xe anv does nothing for it.

A steady-state frame therefore costs, besides the application's own submission: two `SYNCOBJ_WAIT`/`RESET` calls for the throttle, one
present submission (execbuffer or `EXEC` with the trivial batch), and per image either one export, one import and one sync-object
creation on acquire plus one export and one import on present (implicit), or two transfers, two exports and a merge on acquire
(explicit); plus the destruction of the temporary sync objects.

## 6. What a kernel must provide for these drivers

1. Batches that chain: BBS (first level, PPGTT, 64-bit canonical address) from one user object to another and back, with only the first
   object named in the submission; BBE anywhere; the call-and-return pattern of 1.5 (a GPU store into the batch that a later jump
   reads), which on gen 12 and later depends on the pre-parser control of `MI_ARB_CHECK` and on Xe2 and later on `MI_MEM_FENCE`. All of
   this is hardware behaviour: the kernel only has to start the first object and keep every object of the list resident.
2. i915: `batch_len` 0 meaning "to the end of the object", `batch_start_offset` inside a larger object, the batch last in the list
   (anv) or first with `BATCH_FIRST` (iris), soft-pinned objects at fixed addresses submitted hundreds at a time, `ASYNC` honoured,
   implicit synchronisation for objects without it.
3. Fence array (bit 19) and the timeline-fences extension, with binary entries carrying value 0; xe binary and timeline sync entries,
   and `num_batch_buffer` 0 signalling with the queue's last fence.
4. Every sync-object ioctl of 3.2 except `EVENTFD` with the exact error codes of 3.3; in particular `ETIME` (not `EINVAL`) for a
   zero-timeout wait-for-submit wait on an object with no fence, wait-for-available, and signalled fences installed before the
   submission ioctl returns.
5. Sync files with merge, and the dma-buf export/import sync-file ioctls, on every buffer the driver exports, including buffers
   allocated by the same driver.
6. Error discipline: only `EINTR`, `EAGAIN` and `ENOMEM` (retried) as transient errors from execbuffer and `EXEC`; `EIO` (i915) or
   `ECANCELED` (xe) for a banned context, which iris recovers from.

## 7. Verifying a reimplementation

- igt-gpu-tools `syncobj_basic`, `syncobj_wait`, `syncobj_timeline` and `syncobj_eventfd` test every rule of 3.3 (for example
  `invalid-single-wait-unsubmitted` expects `EINVAL`, the wait-for-submit variants `ETIME`), against any DRM driver.
- Run `vkcube` and `glxgears` or `eglgears` under `strace -e ioctl` on a Linux machine with the same GPU and compare the sequence of
  calls per frame with sections 4.5 and 5.3; then run them on the reimplementation and compare again.
- For the chaining of section 1: Mesa's `INTEL_DEBUG=bat` decodes every batch it submits, including the jumps, which makes a wrong
  address in a patched BBS visible without a hang.

## Sources

| Source | What it gave |
|---|---|
| Mesa `src/intel/vulkan/anv_batch_chain.c`, `i915/anv_batch_chain.c`, `xe/anv_batch_chain.c` | anv batch growth, chaining, secondaries, submission grouping, execbuffer and `EXEC` construction (sections 1, 2) |
| Mesa `src/intel/vulkan/anv_private.h`, `anv_allocator.c`, `anv_device.c`, `anv_physical_device.c`, `anv_queue.c`, `i915/anv_queue.c`, `xe/anv_queue.c`, `i915/anv_kmd_backend.c`, `anv_wsi.c` | Size constants, pool rounding, object flags, contexts and exec queues, sync-object type, debug sync (sections 1, 2, 5) |
| Mesa `src/intel/vulkan/genX_cmd_buffer.c`, `genX_cmd_draw_generated_indirect.h`, `genX_cmd_draw_generated_flush.h`, `src/intel/common/mi_builder.h` | Secondary call and return, generation batch, pre-parser and memory-fence use (1.5, 1.6) |
| Mesa `src/intel/genxml/gen90.xml`, `gen120.xml`, `xe2.xml` | Field positions of `MI_BATCH_BUFFER_START`, `MI_STORE_DATA_IMM`, `MI_ARB_CHECK`, `MI_MEM_FENCE` (1.1) |
| Mesa `src/intel/common/intel_gem.h`, `intel_gem.c`, `i915/intel_gem.h`, `xe/intel_gem.h`, `xe/intel_queue.c`, `intel_bind_timeline.c` | ioctl retry rules, wait-for-submit probe, idle-wait exec, VM-bind timeline (2.3, 2.5, 4.6) |
| Mesa `src/gallium/drivers/iris/iris_fence.c`, `iris_fine_fence.c`, `iris_fine_fence.h`, `iris_batch.c`, `iris_batch.h`, `iris_bufmgr.c`, `iris_context.c`, `iris_screen.c`, `i915/iris_kmd_backend.c`, `xe/iris_kmd_backend.c` | iris sync objects, dependency tracking, fences, implicit synchronisation on xe, failure handling (section 4) |
| Mesa `src/gallium/frontends/dri/dri_drawable.c` | Swap-time flush and throttle (4.5) |
| Mesa `src/vulkan/runtime/vk_drm_syncobj.c`, `vk_device.c`, `vk_queue.c`, `src/util/u_sync_provider.c` | Mapping of Vulkan sync operations to ioctls, assisted timeline mode and submission thread (5.1, 5.2) |
| Mesa `src/vulkan/wsi/wsi_common.c`, `wsi_common_drm.c` | Acquire and present synchronisation, dma-buf sync-file probe, explicit sync (5.3) |
| Linux `include/uapi/drm/drm.h`, `drivers/gpu/drm/drm_syncobj.c`, `drm_timeout.c`, `drm_ioctl.c`, `drivers/dma-buf/dma-fence-chain.c` | Sync-object interface, semantics and error codes (3.1 to 3.3) |
| Linux `include/uapi/linux/dma-buf.h`, `include/uapi/linux/sync_file.h`, `drivers/dma-buf/dma-buf.c` | dma-buf sync-file import/export and sync-file merge (3.4) |
| Linux `drivers/gpu/drm/i915/gem/i915_gem_execbuffer.c`, `drivers/gpu/drm/xe/xe_sync.c`, `i915/i915_driver.c`, `xe/xe_device.c` | Fence lookups in the submission ioctls (no wait-for-submit inside the kernel), timeline value 0 rejected by xe, both drivers' sync-object features (2.3, 3.2) |
| igt-gpu-tools `tests/syncobj_basic.c`, `syncobj_wait.c`, `syncobj_timeline.c`, `syncobj_eventfd.c` | Cross-check of the error codes in 3.3, and the conformance tests of section 7 |
