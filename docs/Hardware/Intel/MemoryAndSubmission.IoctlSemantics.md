# Intel GPU memory and submission: ioctl semantics and error codes

Companion to [MemoryAndSubmission.md](MemoryAndSubmission.md), section 17. Written by hand (not generated) from the Linux kernel 7.4-rc7
sources named under each heading; structure layouts and numbers are in [MemoryAndSubmission.UapiI915.md](MemoryAndSubmission.UapiI915.md)
and [MemoryAndSubmission.UapiXe.md](MemoryAndSubmission.UapiXe.md). Execbuffer argument checking is in section 17.1 of the main document;
this file adds what happens after it. Error names are Linux `errno` values, returned negated by the kernel and seen by user space as
`-1` with `errno` set.

"Gen" is the graphics version (section 1 of the main document); 12.55, 12.70 are `GRAPHICS_VER_FULL` values. "Proxy" objects are those
not backed by ordinary pages (imported dma-bufs, userptr, and similar); "discrete" means a part with device-local memory.

## 1. i915

### 1.1 Extension chains (`i915_user_extensions.c`)

Every `*_EXT` ioctl walks a linked list of `struct i915_user_extension` (next pointer, name, flags, reserved):

| Condition | Error |
|---|---|
| more than 512 links | `E2BIG` |
| a link that cannot be read | `EFAULT` |
| `flags` or any reserved word non-zero | `EINVAL` |
| `name` not known to this ioctl | `EINVAL` |
| a `next` pointer that overflows the address space | `EFAULT` |

A pointer of 0 ends the chain.

### 1.2 `GETPARAM` (`i915_getparam.c`)

- Retired parameters `IRQ_ACTIVE`, `ALLOW_BATCHBUFFER`, `LAST_DISPATCH` and `HAS_EXEC_CONSTANTS` return `ENODEV`. An unknown parameter
  returns `EINVAL`. A value that cannot be written back returns `EFAULT`.
- `SUBSLICE_TOTAL`, `EU_TOTAL`, `SLICE_MASK`, `SUBSLICE_MASK` return `ENODEV` when the value is 0. `SLICE_MASK` and `SUBSLICE_MASK`
  return `EINVAL` on 12.55 and later (use the topology query).
- `HAS_CONTEXT_FREQ_HINT` writes the value `-EINVAL` (it does not fail the call) when GuC submission is not in use.
- `MMAP_GTT_VERSION` is 5 (4: `GEM_MMAP_OFFSET` exists; 5: partial maps). `PERF_REVISION` is 7, or 6 on Meteor Lake media GT steppings from A0 up to, not including, C0 when the BIOS left media C6 enabled.
- `CMD_PARSER_VERSION` is 0 when no engine runs the parser, otherwise the parser version (10).
- `HAS_GPU_RESET` is 0 when hang checking is disabled or the part has no reset, 1 for full-GPU reset, 2 when per-engine reset is
  also available.
- `HUC_STATUS` and `PXP_STATUS` fail with the error their status function returns when that is negative.
- `HAS_RESOURCE_STREAMER` is always 0.
- `HAS_SECURE_BATCHES` is 1 only on graphics versions below 6 and only for callers with `CAP_SYS_ADMIN`; 0 otherwise.
- These always return 1: `MMAP_VERSION`, `HAS_GEM`, `HAS_PAGEFLIPPING`, `HAS_EXECBUF2`, `HAS_RELAXED_FENCING`, `HAS_COHERENT_RINGS`,
  `HAS_RELAXED_DELTA`, `HAS_GEN7_SOL_RESET`, `HAS_WAIT_TIMEOUT`, `HAS_PRIME_VMAP_FLUSH`, `HAS_PINNED_BATCHES`, `HAS_EXEC_NO_RELOC`,
  `HAS_EXEC_HANDLE_LUT`, `HAS_COHERENT_PHYS_GTT`, `HAS_EXEC_SOFTPIN`, `HAS_EXEC_ASYNC`, `HAS_EXEC_FENCE`, `HAS_EXEC_CAPTURE`,
  `HAS_EXEC_BATCH_FIRST`, `HAS_EXEC_FENCE_ARRAY`, `HAS_EXEC_SUBMIT_FENCE`, `HAS_EXEC_TIMELINE_FENCES`, `HAS_USERPTR_PROBE`.

### 1.3 `GEM_CREATE`, `GEM_CREATE_EXT` (`gem/i915_gem_create.c`)

1. The size is rounded up to the largest minimum page size among the allowed placements (4 KiB for system memory, 64 KiB for
   local memory on parts that need it). Size 0: `EINVAL`. Too large for the placement: `E2BIG`.
2. `GEM_CREATE_EXT` flags other than `I915_GEM_CREATE_EXT_FLAG_NEEDS_CPU_ACCESS`: `EINVAL`.
3. Memory-regions extension: `pad` non-zero, zero regions, or more regions than exist: `EINVAL`; a region that is unknown or private
   to the kernel: `EINVAL`; the same region twice: `EINVAL`; the extension given twice: `EINVAL`; the array unreadable: `EFAULT`.
4. Protected-content extension: `flags` non-zero `EINVAL`; PXP not available `ENODEV`.
5. Set-PAT extension: below 12.70 `ENODEV`; an index above the platform's maximum `EINVAL`.
6. `NEEDS_CPU_ACCESS` with a single placement, or without system memory among the placements: `EINVAL`. Without the flag, an object
   with several placements, or a single non-system placement, is marked GPU-only (its pages may be placed outside the CPU-visible part
   of local memory).
7. With no regions extension the object is placed in system memory.

### 1.4 Mapping (`gem/i915_gem_mman.c`)

`GEM_MMAP` (the old CPU-mapping call):

| Condition | Error |
|---|---|
| discrete part, or graphics version above 12.0 | `EOPNOTSUPP` |
| flags other than `I915_MMAP_WC` | `EINVAL` |
| `WC` on a CPU without PAT | `ENODEV` |
| unknown handle | `ENOENT` |
| object without a shmem backing file | `ENXIO` |
| `offset + size` overflows or exceeds the object | `EINVAL` |

`GEM_MMAP_OFFSET`:

- `pad` and the input `offset` are ignored (kept for ABI reasons).
- Type GTT on a part without a mappable aperture, and types WC or UC without CPU PAT: `ENODEV`. An unknown type: `EINVAL`.
- Objects that may never be mapped: `ENODEV`. Objects that bring their own mapping offset (local-memory objects) accept only type
  `FIXED`; other objects reject `FIXED` with `ENODEV`. A non-GTT type for an object that has neither struct pages nor I/O memory:
  `ENODEV`.

### 1.5 Domains and caching (`gem/i915_gem_domain.c`)

`GEM_SET_DOMAIN`:

1. Discrete: `ENODEV`. GPU domain bits in either mask: `EINVAL`. A write domain that is non-zero and differs from the read domains:
   `EINVAL`. Read domains 0: return 0 at once.
2. Unknown handle: `ENOENT`.
3. Wait for the GPU (interruptibly): for all users when a write domain is given, otherwise only for writers.
4. A userptr object: the pages are (re)acquired and validated (errors such as `EFAULT` pass through), the wait is repeated, and the
   call returns without changing any domain. Any other proxy object: `ENXIO`.
5. Pin the pages; if the object's current write domain already equals the requested read domains, nothing more is done. Otherwise
   move the object to the requested domain: WC if the WC bit is set, else GTT if the GTT bit is set, else CPU (flushing or
   invalidating CPU caches as needed).

`GEM_SET_CACHING`:

| Condition | Result |
|---|---|
| discrete | `ENODEV` |
| 12.70 and later | `EOPNOTSUPP` |
| `CACHED` without LLC or snooping | `ENODEV` |
| `DISPLAY` | write-through where the part has it, otherwise uncached |
| an unknown value | `EINVAL` |
| unknown handle | `ENOENT` |
| PAT index set by user space at creation | `EOPNOTSUPP` |
| proxy object | `ENXIO`, except a userptr object set to `CACHED` |

`GEM_GET_CACHING`: discrete `ENODEV`; PAT set by user `EOPNOTSUPP`. LLC and L3+LLC levels are reported as `CACHED`, write-through as
`DISPLAY`, everything else as `NONE`.

### 1.6 Waiting and busy state (`gem/i915_gem_wait.c`, `i915_gem_busy.c`)

`GEM_WAIT`: `flags` non-zero `EINVAL`; unknown handle `ENOENT`. The wait covers all fences (readers and writers). A negative `timeout_ns`
waits forever; 0 only polls. Only when `timeout_ns` was positive is the time left written back (clamped at 0). Timing out returns
`ETIME`; if the kernel's tick-granular timer expired while some nanoseconds of the request remain (finer than one scheduler tick),
the result is `EAGAIN` instead, and the caller should wait again. A signal interrupts the wait with `ERESTARTSYS` (restarted, or seen
as `EINTR`).

`GEM_BUSY`: unknown handle `ENOENT`. The result word:

| Bits | Meaning |
|---|---|
| 31:16 | one bit per user-visible engine class that is reading the object (bit 16 + class) |
| 15:0 | class + 1 of the engine that last wrote it; 0 = no writer |

The writer's class is also set in the reader bits. A fence from an engine whose class is not known is reported as `0xffff0000` for
readers and `0xffffffff` for a writer. Only i915 fences are considered: fences from other drivers (imported dma-bufs) never make the
object busy here, although `GEM_WAIT` and `SET_DOMAIN` still wait for them. Fence arrays (parallel submission) are looked into only
when every member is a composite i915 request; otherwise the array counts as idle.

### 1.7 `GEM_MADVISE` (`gem/i915_gem.c`)

Values other than `WILLNEED` (0) and `DONTNEED` (1): `EINVAL`. Unknown handle: `ENOENT`. Marking an object `DONTNEED` that has no pages
truncates it at once. `retained` is 1 unless the object's pages were already purged. On parts with the bit-17 swizzle quirk, tiled
objects stay pinned and their pages are not given up.

### 1.8 `GEM_PREAD`, `GEM_PWRITE` (`gem/i915_gem.c`)

Graphics version 12 and later other than Tiger Lake: `EOPNOTSUPP`. Size 0: returns 0. A user pointer that cannot be accessed: `EFAULT`.
Unknown handle: `ENOENT`. `offset + size` overflowing or beyond the object: `EINVAL`. `PWRITE` to a read-only object: `EINVAL`.

### 1.9 `GEM_GET_APERTURE`

`aper_size` = total GGTT size; `aper_available_size` = total minus the reserved ranges minus the sizes of all pinned GGTT bindings.
An interrupted lock: `EINTR`. No other errors.

### 1.10 Tiling (`gem/i915_gem_tiling.c`)

`GEM_SET_TILING`, `GEM_GET_TILING`: parts without fence registers `EOPNOTSUPP`; unknown handle `ENOENT`. `SET_TILING` only: proxy object
`ENXIO` (`GET_TILING` reports proxies like any other object).

Stride rules for `SET_TILING` (failure `EINVAL`; linear always passes, whatever the stride): tiling mode must be none, X or Y; with tiling the stride must be non-zero and a
multiple of the tile width (128 bytes on gen 2 and for 128-byte Y tiles, 512 bytes otherwise); gen 7 and later stride / 128 must not
exceed the gen 7 maximum pitch; gen 4 to 6 stride / 128 must not exceed the 965 maximum; gen 2 and 3 stride at most 8192 bytes and a
power of two.

- Setting the tiling and stride the object already has does nothing. An object used as a framebuffer cannot change tiling: `EBUSY`. Errors from preparing the fence pass through.
- The swizzle reported back: `9_17` is reported as `9`, `9_10_17` as `9_10` (bit 17 is handled by the kernel). When the swizzle is
  unknown, the request is turned into linear and linear is reported.
- `GET_TILING` reports `phys_swizzle_mode` = unknown on parts where pages are swizzled by physical address bit 17.

### 1.11 `GEM_USERPTR` (`gem/i915_gem_userptr.c`)

| Condition | Error |
|---|---|
| no LLC and no snooping | `ENODEV` |
| unknown flags | `EINVAL` |
| size too large | `E2BIG` |
| size 0, or pointer or size not page aligned | `EINVAL` |
| range not accessible | `EFAULT` |
| `UNSYNCHRONIZED` | `ENODEV` |
| `READ_ONLY` when the address space cannot map read-only | `ENODEV` |
| `PROBE`: a hole in the range, or a VMA of type PFN-map or mixed-map | `EFAULT` |
| kernel without MMU-notifier support | `ENODEV` |

### 1.12 Contexts (`gem/i915_gem_context.c`)

`GEM_CONTEXT_CREATE_EXT`:

1. No logical contexts on this part: `ENODEV`. Unknown flags: `EINVAL`. Device terminally wedged: `EIO`. The client is banned: `EIO`.
2. `SINGLE_TIMELINE` without execlists: `EINVAL`. The `CLONE` extension: `EINVAL` (removed). A `SETPARAM` extension with `ctx_id` non-zero:
   `EINVAL`.
3. Above gen 12 the context is created immediately. Up to gen 12 it starts as a "proto-context" that collects parameters and is
   turned into the real context on its first lookup (first execbuffer or getparam).
4. Defaults: bannable, recoverable, persistent if hang checking is on, priority normal (0).

Parameters at creation (proto) and through `GEM_CONTEXT_SETPARAM`:

| Parameter | Rule |
|---|---|
| `NO_ERROR_CAPTURE`, `BANNABLE`, `RECOVERABLE`, `PERSISTENCE` | `size` must be 0 (`EINVAL`) |
| `BANNABLE` = 0 | needs `CAP_SYS_ADMIN` (`EPERM`); also `EPERM` for a protected-content context |
| `RECOVERABLE` = 1 | `EPERM` for a protected-content context |
| `PRIORITY` | `size` non-zero `EINVAL`; no priority support `ENODEV`; outside -1023 to 1023 `EINVAL`; above 0 without `CAP_SYS_NICE` `EPERM` |
| `SSEU` | gen 11 only (`ENODEV` otherwise); size check; `rsvd`/`flags` non-zero `EINVAL`; the gen 11 slice/subslice rules |
| `VM` | proto only; `size` non-zero `EINVAL`; no full PPGTT `ENODEV`; upper bits set or unknown VM `ENOENT` |
| `ENGINES` | proto only; set twice `EINVAL`; size below 8 or not 8 + 8n `EINVAL`; more than 64 engines `EINVAL`; an unknown (class, instance) `ENOENT`; (-1, -1) leaves an invalid slot |
| `PERSISTENCE` | 1 without hang checking `EINVAL`; 0 without preemption or engine reset `ENODEV` |
| `PROTECTED_CONTENT` | proto only; PXP not available `ENODEV`; recoverable or non-bannable context `EPERM` |
| `LOW_LATENCY` | proto only; GuC submission only, otherwise `EINVAL` |
| `RINGSIZE`, `NO_ZEROMAP`, `BAN_PERIOD` | `EINVAL` (rejected by the current kernel in all three paths: create, setparam and getparam) |
| `CONTEXT_IMAGE` | `EINVAL` at creation and while the context is still a proto-context; on a real context only with `CONFIG_DRM_I915_REPLAY_GPU_HANGS_API` and the `enable_debug_only_api` module parameter (`EINVAL` otherwise); `size` below the structure `EINVAL` |

Engine-map extensions:

- Load balance: no execlists `ENODEV`; engine index outside the map `EINVAL`; slot already filled `EEXIST`; must-be-zero fields
  `EINVAL`.
- Bond: gen 12 and later other than Tiger Lake, Rocket Lake and Alder Lake-S `ENODEV`; GuC submission `ENODEV`.
- Parallel submit: without GuC submission, more than one sibling `EINVAL`; slot filled, flags, width below 2, render or compute
  class, siblings of different classes, or logical masks that are not contiguous: `EINVAL`.

`GEM_CONTEXT_GETPARAM`: `GTT_SIZE`, `NO_ERROR_CAPTURE`, `BANNABLE`, `RECOVERABLE`, `PRIORITY`, `SSEU` (size 0 returns the size
needed), `VM` (returns a new VM id that refers to the context's VM; `ENODEV` without full PPGTT), `PERSISTENCE`, `PROTECTED_CONTENT`.
`ENGINES`, `LOW_LATENCY`, `CONTEXT_IMAGE` and the rejected parameters: `EINVAL`. Unknown context: `ENOENT`. Once a context has left
the proto stage, `SETPARAM` of a proto-only parameter (`VM`, `ENGINES`, `PROTECTED_CONTENT`, `LOW_LATENCY`) fails with `EINVAL`.

`GEM_CONTEXT_DESTROY`: `pad` non-zero `EINVAL`; id 0 or unknown `ENOENT`.

`GEM_VM_CREATE`: no full PPGTT `ENODEV`; `flags` non-zero `EINVAL`; no extensions are accepted. The id returned is never 0.
`GEM_VM_DESTROY`: `flags` or `extensions` non-zero `EINVAL`; unknown id `ENOENT`.

`GET_RESET_STATS`: `flags` or `pad` non-zero `EINVAL`. `reset_count` is the global count for `CAP_SYS_ADMIN` callers and 0 for others.
`batch_active` = the number of hangs this context was guilty of; `batch_pending` = the number of times it was an innocent victim.

### 1.13 `QUERY` (`i915_query.c`)

- `flags` non-zero, an item with query id 0, or an item that cannot be read: the whole call fails (`EINVAL`, `EINVAL`, `EFAULT`);
  items before it have already been answered. Otherwise each item is processed separately; an item's error (unknown query id:
  `EINVAL`) is written into that item's `length` as a negative number, and the ioctl itself returns 0.
- An item with `length` 0 gets the size it needs; a length that is too small gives `EINVAL` in that item.
- Topology: `flags` non-zero `EINVAL`.
- Geometry subslices: 12.55 and later only (`ENODEV` otherwise); the item `flags` carry the engine class and instance; only the render
  class is accepted.
- Engine info: `flags` and reserved fields must be 0 (`EINVAL`); every engine is reported with the "has logical instance" flag.
- Memory regions: `flags` and reserved fields must be 0 (`EINVAL`).
- Hardware-config blob: `ENODEV` when the firmware did not provide one.
- GuC submission version: `ENODEV` without GuC submission; the input structure must be zero.
- Performance configurations: subtypes list, data for a UUID, data for an id.

### 1.14 `REG_READ` (`i915_ioctl.c`)

The whitelist has one entry: the render `RING_TIMESTAMP` (`0x2358`, upper half `0x235c`), 8 bytes, gen 4 to 12 only. Bit 0 of the
offset (`I915_REG_READ_8B_WA`) asks for the value to be read as two 32-bit halves (upper, lower, upper again, repeated until the upper
half is stable) instead of as one 64-bit read. Any other offset, or other low offset bits: `EINVAL`.

### 1.15 Execbuffer after validation (`gem/i915_gem_execbuffer.c`)

Fence array (execbuffer flag bit 19, count in `num_cliprects`): a count that would overflow `EINVAL`; unreadable `EFAULT`; unknown fence
flags `EINVAL`; unknown sync object `ENOENT`; waiting on a sync object that has no fence `EINVAL`. Signalling replaces the sync
object's fence (or adds a point to a timeline). Bit 19 and bit 21 together: `EINVAL`; bit 21 with `num_cliprects` non-zero: `EINVAL`.

Order of work after the checks in section 17.1 of the main document:

1. With bit 17, create the output sync file (close-on-exec).
2. Create one request per batch (several for a parallel context).
3. Attach the input fences to the last request: the context's own sync object (if it has one), the bit 16 input fence (with bit 20, a
   "submit fence": wait only until the other work starts executing), and the fence array or timeline waits. A parallel context gets a
   composite fence array.
4. Move objects to the GPU: flush dirty CPU cache lines (which cancels the object's async flag for this call), wait for implicit
   dependencies unless the object is async, mark each object active, and flush the chipset write buffer.
5. Emit into the ring: for bit 8 (gen 7 render only; `EINVAL` elsewhere) an `MI_LOAD_REGISTER_IMM` of four registers that zeroes
   `GEN7_SO_WRITE_OFFSET(n)` (`0x5280 + 4n`, n = 0 to 3) followed by `MI_NOOP`; the start breadcrumb; `MI_BATCH_BUFFER_START` of the
   batch (or of the parser's shadow); with the gen 7 parser, the trampoline (section 17.1) at shadow + length.
6. Queue the requests. A context that was closed meanwhile gets its request skipped with `ENOENT`.
7. Signal the fence array, timeline points and the context sync object.
8. Install the output sync-file fd only if everything succeeded.

Ring throttling: when the context's ring has less than one page free, the call waits for an older request of that ring to finish
before building the new one. With `O_NONBLOCK` on the DRM file it fails with `EWOULDBLOCK` instead; an interrupted wait returns `EINTR`.

## 2. xe

### 2.1 `EXEC` (`xe_exec.c`)

1. `extensions`, `pad` or reserved non-zero: `EINVAL`. `num_syncs` above 1024: `EINVAL`. Unknown queue: `ENOENT`. A VM-bind queue:
   `EINVAL`. `num_batch_buffer` non-zero and not the queue width: `EINVAL`. Queue reset or banned: `ECANCELED`.
2. 1000 or more jobs of this queue in flight: `EAGAIN`. More than one user fence among the syncs: `EINVAL`. For a parallel queue the
   address array cannot be read: `EFAULT`.
3. Exec mode is switched per engine group (dma-fence and long-running work do not share an engine group at once).
4. Userptr ranges of the VM are re-pinned if the CPU side changed.
5. `num_batch_buffer` 0: signal the out-syncs with the queue's last fence and return. Not allowed in long-running mode; input fences in
   this case: `EOPNOTSUPP`.
6. Lock the VM, validate and re-bind evicted objects. A VM that is closed or banned: `ECANCELED`. Protected-content objects are
   validated against the current PXP session.
7. Dependencies: the fences in the VM's reservation with kernel usage, plus the input syncs. If a re-pin is found necessary at this
   point the kernel returns `EAGAIN` internally and retries the whole call.
8. Create the job; add its fence to every object as a bookkeeping (not implicit-sync) fence; record it as the queue's last fence.
   A user fence is written by the GPU at the job's end to a PPGTT address.

Sync entries (`xe_sync.c`):

| Type | Rule |
|---|---|
| any | flags other than `SIGNAL`, or reserved non-zero: `EINVAL`; unknown type `EINVAL` |
| sync object | signalling in long-running mode `EOPNOTSUPP`; upper 32 bits of the address field non-zero `EINVAL`; unknown handle `ENOENT`; waiting on one without a fence `EINVAL` |
| timeline sync object | `timeline_value` 0 `EINVAL`; a missing point returns the lookup error |
| user fence | where not allowed (a bind with no binds) `EOPNOTSUPP`; without `SIGNAL` (waiting) `EOPNOTSUPP`; address not 8-byte aligned `EINVAL` |

For `VM_BIND` the user fence is written by a CPU worker into user memory, not by the GPU.

### 2.2 `WAIT_USER_FENCE` (`xe_wait_user_fence.c`)

1. `extensions`, `pad`, `pad2` or reserved non-zero: `EINVAL`. Flags other than `ABSTIME`: `EINVAL`. `op` above `LTE`: `EINVAL`. Address
   not 8-byte aligned: `EINVAL`.
2. An `exec_queue_id` that is unknown: `ENOENT`; a queue that was reset while waiting: `EIO`.
3. `timeout` negative waits forever (written back as the maximum value); 0 checks once. On timeout `ETIME`; on a signal `ERESTARTSYS`
   (restarted by the C library or seen as `EINTR`). For a relative timeout the remaining time is written back. A failed read of the
   fence value: `EFAULT`.
4. The test is `(value & mask) op (argument & mask)`.

### 2.3 `DEVICE_QUERY` (`xe_query.c`)

- `extensions` or reserved non-zero: `EINVAL`; unknown query: `EINVAL`. `size` 0 returns the size; any other size that is not exactly
  the size: `EINVAL`.
- Engine cycles: on an SR-IOV virtual function `EOPNOTSUPP`. Clock ids accepted: `CLOCK_MONOTONIC`, `CLOCK_MONOTONIC_RAW`,
  `CLOCK_REALTIME`, `CLOCK_BOOTTIME`, `CLOCK_TAI`; others `EINVAL`. Unknown GT or engine: `EINVAL`. Forcewake failure: `EIO`. Width of
  the engine timestamp: 64 bits on graphics 20 and later, 36 before. The kernel reads the high half, then in a loop samples the CPU
  clock, reads the low half and the high half again, and repeats (at most three passes) while the high half changed; the CPU sample
  and the time the low read took (`cpu_delta`) come from the last pass.
- Memory regions: devices restricted to administrators report zeros for used sizes to others. System memory is region instance 0 with a
  minimum page size of 4 KiB; VRAM regions follow with sequential instances and a minimum page of 64 KiB on parts that need 64 KiB
  pages. A failed copy to user space: `ENOSPC`.
- GT list: `near_mem_regions` is `0x1` on integrated parts, `1 << (vram id + 1)` on discrete; `far_mem_regions` is the region mask
  without the near ones; the IP version fields come from `GMD_ID`.
- Topology: per GT, the geometry DSS mask, compute DSS mask, L3 bank mask (where reported) and EU-per-DSS mask (type SIMD16 EUs where
  applicable).
- uC firmware version: GuC (with GuC submission) or HuC (only when running); otherwise `ENODEV`; pads non-zero `EINVAL`.
- PXP status: supported types is the HWDRM bit.
- EU stall: `ENODEV` if the part does not support it.

### 2.4 Exec-queue properties (`xe_exec_queue.c`)

| Property | Rule |
|---|---|
| priority | above `HIGH` (2) `EINVAL`; above `NORMAL` without `CAP_SYS_NICE` `EPERM` |
| timeslice (us) | must lie within the engine class's sysfs minimum and maximum (by default 1 us and 10 s, from `Kconfig.profile`), else `EINVAL`. A `CAP_SYS_NICE` caller is checked against the fixed Kconfig limits instead when `DRM_XE_ENABLE_SCHEDTIMEOUT_LIMIT` is set (the default) and not checked at all when it is not; default 1 ms |
| job timeout, preemption timeout | engine-class sysfs settings, not queue properties: job timeout 1 to 10000 ms, default 5 s; preemption timeout 1 us to 10 s, default 640 ms (`Kconfig.profile`) |
| PXP type | 0 none or HWDRM, others `EINVAL`; PXP not available `ENODEV` |
| hang-replay state | may be set once (`EINVAL` the second time); copies the replay image size |
| multi-queue group | unsupported `ENODEV`; no microcontroller `EOPNOTSUPP`; parallel queue or a queue already in a group `EINVAL`. Value with only bit 63 set makes this queue a group primary; otherwise bits 31:0 name the primary queue, which must exist (`ENOENT`) and have the same VM and logical mask (`EINVAL`). At most 64 queues per group (`EINVAL` when full) |
| multi-queue priority | at most `HIGH` (2) |
| disable state-cache performance fix | render only, else `EOPNOTSUPP` |

Extension chains are at most 16 deep (`E2BIG`); a property set twice `EINVAL`. A secondary queue of a group may set only the group
and group-priority properties. Group together with PXP: `EINVAL`. Group priority without group: `EINVAL`.

`EXEC_QUEUE_SET_PROPERTY` accepts only multi-queue priority. `EXEC_QUEUE_GET_PROPERTY` only ban. `EXEC_QUEUE_DESTROY`: `pad` or
reserved non-zero `EINVAL`; unknown `ENOENT`; the queue is killed (running work is stopped) and freed when its jobs are done.

### 2.5 `MADVISE` (`xe_vm_madvise.c`)

- Unknown VM: `EINVAL`. `start` and `range` must be 4 KiB aligned and `range` at least 4 KiB.
- Preferred location: `devmem_fd` at least the "default system" value; the device/system defaults require region instance 0; migration
  policy at most "only system pages".
- Atomic: value at most `CPU`.
- PAT: index below the number of entries and the entry's coherency field non-zero.
- Purgeable: `WILLNEED` or `DONTNEED`; `retained_ptr` is optional (0 = none), and when given must point to a zero `u32` (`EINVAL` otherwise, `EFAULT` if unreadable); 1 is written back unless an object in the range was purged. A closed or banned VM: `ENOENT`.
- Violations of the above: `EINVAL`. A closed VM: `ENOENT`.
- On integrated parts a PAT entry without coherency is refused for objects with WB or unset CPU caching and for userptr and CPU-mirror
  ranges. The per-object placement rules for atomics apply.
- Page-table entries of the range are invalidated afterwards, except for purgeable advice.

### 2.6 `VM_BIND` execution (`xe_vm.c`)

After the argument checks in section 17.2 of the main document:

1. Unknown VM: `EINVAL`. Unknown queue: `ENOENT`; a queue that is not a VM-bind queue or belongs to another VM: `EINVAL`. A closed VM:
   `ENOENT`.
2. `addr` + `range` beyond the VM's size: `EINVAL`. Unknown object handle: `ENOENT`.
3. Per object: a PAT entry that enables compression on an object created without compression `EINVAL`; `range` larger than the object
   or `obj_offset` beyond object size - `range` `EINVAL`; on parts that need 64 KiB pages for local memory, an object with that
   requirement needs `obj_offset`, `addr` and `range` 64 KiB aligned (`EINVAL`); a PAT entry without coherency on an object with WB
   CPU caching, or on an object with no CPU caching set, `EINVAL`; an imported dma-buf with a compressing PAT entry `EINVAL`, and on
   parts with the L2-flush optimisation an imported dma-buf needs PAT index 19 or a two-way-coherent entry (`EINVAL`); with the
   check-PXP flag, a protected object whose key is no longer valid fails a map with `ENOEXEC`.
4. More than one user fence among the syncs: `EINVAL`.
5. `num_binds` 0, or operations that turn out to do nothing: the syncs are only signalled (with the queue's last fence as their
   fence) and the call returns.
6. Otherwise all operations are created and parsed first, then executed as one unit with one fence. If any fails, every operation
   is unwound and the VM is left as it was.

## 3. What the older Mesa drivers need at start-up

These complete the table in section 17.3 of the main document.

| Driver | Requirement |
|---|---|
| crocus (gen 4 to 7, and Cherryview; Broadwell only with `CROCUS_GEN8`) | `GETPARAM` `CHIPSET_ID` and the device-info queries common to all drivers; graphics version 4 to 8; `GEM_GET_APERTURE` (the result sets the aperture budget, three quarters of `aper_size`; failure is not checked) |
| hasvk (Vulkan, Ivy Bridge, Bay Trail, Haswell, Broadwell, Cherryview) | `CMD_PARSER_VERSION` readable and not -1 on gen 7; non-zero `HAS_WAIT_TIMEOUT`, `HAS_EXECBUF2`, `HAS_EXEC_FENCE_ARRAY`, `HAS_EXEC_ASYNC`, `HAS_EXEC_CAPTURE`, `HAS_EXEC_TIMELINE_FENCES`; `MMAP_VERSION` >= 1 without LLC; `HAS_EXEC_SOFTPIN` on Broadwell (relocations are used on gen 7 and Cherryview); dma-buf sync-file import/export ioctls; context priority probed by setting it |
| i915g (gen 3) | `GETPARAM` `CHIPSET_ID` only, through libdrm's buffer manager, which itself needs `GEM_GET_APERTURE` (uses `aper_available_size`, less 256 MiB on gen 3 when above 256 MiB; falls back to 128 MiB on failure) and a `HAS_EXECBUF2` call that succeeds (refuses to start if the ioctl fails). `HAS_BSD`, `HAS_BLT`, `HAS_RELAXED_FENCING`, `HAS_EXEC_ASYNC` and `HAS_WAIT_TIMEOUT` count as present whenever the call succeeds, whatever the value; `HAS_VEBOX` and `HAS_EXEC_SOFTPIN` need a value above 0; a failing `HAS_LLC` is replaced by "gen 6 or 7"; `NUM_FENCES_AVAIL` is read on gen 2 and 3 (two fences are kept back). Also calls `GEM_THROTTLE` after each batch |

Sources for this section: Mesa `src/gallium/drivers/crocus/crocus_screen.c` and `crocus_bufmgr.c`,
`src/intel/vulkan_hasvk/anv_device.c`, `src/gallium/winsys/i915/drm/i915_drm_winsys.c` and `i915_drm_batchbuffer.c`, and libdrm
`intel/intel_bufmgr_gem.c` (`drm_intel_bufmgr_gem_init`).

crocus uses the execbuffer flags `HANDLE_LUT`, `NO_RELOC`, `BATCH_FIRST`, `FENCE_ARRAY` (wait and signal), the render selector, and the
object flags `WRITE`, `PINNED`, `SUPPORTS_48B_ADDRESS`, `CAPTURE` and `NEEDS_GTT`; context parameters `PRIORITY` and `RECOVERABLE`; and
the ioctls `GEM_BUSY`, `GEM_MADVISE`, `GEM_CREATE`, `GEM_SET_DOMAIN`, `GEM_SET_CACHING`, `GEM_USERPTR`, `GEM_MMAP`, `GEM_MMAP_OFFSET`,
`GEM_MMAP_GTT`, `GEM_WAIT`, `GEM_SET_TILING`, `GEM_GET_TILING`, and the generic flink, PRIME and close calls.

### 3.1 iris at run time

What the kernel sees from iris after start-up, from Mesa `src/gallium/drivers/iris/iris_batch.c`, `iris_batch.h` and `iris_bufmgr.c`.
iris's fences and sync objects from frame to frame, anv's batch chaining and submission, and the generic sync-object and dma-buf
sync-file ioctls both drivers use are in [MemoryAndSubmission.MesaSubmission.md](MemoryAndSubmission.MesaSubmission.md):

- Batches: iris flushes a batch at about 128 KiB (less 60 bytes kept for the closing commands). When a single draw does not fit, it
  ends the buffer with a 3-dword `MI_BATCH_BUFFER_START` (PPGTT, header bit 8) to a fresh batch object, which is also in the
  submission's object list; the kernel only ever starts the first one. iris assumes the kernel accepts batches up to 256 KiB.
- Buffer-object cache: freed objects go to size buckets (powers of two from 4 KiB to 4 MiB, 6 MiB, then four sizes per power of two
  from 8 MiB up to 64 MiB). An object idle in the cache for more than about one second is marked `DONTNEED` with `GEM_MADVISE` (i915)
  or the purgeable advice of `MADVISE` (xe, only where the device reports purgeable support; otherwise objects count as retained), and freed (`GEM_CLOSE`) on the next pass or when the advice fails. Reuse takes the most
  recently freed idle object of the bucket, checks that it is not busy, and marks it `WILLNEED`; if the kernel reports it purged
  (`retained` = 0) it is closed and the search continues. A kernel must therefore implement purging and the `retained` result
  exactly.
- Synchronisation uses DRM sync objects (`SYNCOBJ_CREATE`, `WAIT`, `TIMELINE_WAIT`, `SIGNAL`, `HANDLE_TO_FD`, `FD_TO_HANDLE`, `DESTROY`)
  in addition to the i915 fence array or the xe sync entries.
