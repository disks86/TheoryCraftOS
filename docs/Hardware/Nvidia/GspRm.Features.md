# GSP-RM: features beyond the Linux drivers

Companion to [GspRm.md](GspRm.md). It covers what the main document leaves out because neither nouveau nor nova-core uses it:
how NVIDIA's own host driver ("kernel RM") routes control calls to GSP-RM, the serialized control format, and the features built on
that path: MIG, NVLink, vGPU (SR-IOV), confidential computing, performance counters and RM power policy. The full list of control
calls, with how kernel RM dispatches each one, is the generated table [GspRm.ControlCalls.md](GspRm.ControlCalls.md); RPC and event
numbers are in [GspRm.Functions.md](GspRm.Functions.md).

Everything here rests on NVIDIA's open kernel modules at tag 570.144 (**[RM 570]**), with the 535.113.01 tree (**[RM 535]**)
compared where noted, and on inspection of the linux-firmware images (**[linux-firmware]**). The open modules are only the host half:
GSP-RM itself is a binary, so for every feature below the GSP side is known only through the calls the host makes and the
structures it exchanges. Where the host code shows only that a call is made and not what GSP-RM does with it, this document says
so. Section 9 lists what remains unknown.

## Contents

1. Scope
2. Control routing, serialization and RPC families
3. MIG (multi-instance GPU)
4. NVLink
5. vGPU and SR-IOV
6. Confidential computing
7. Performance counters (HWPM, PMA streaming, profiler classes)
8. RM power policy
9. Open gaps for these features
10. Sources

## 1. Scope

| Area | Chips | What a host driver must do | Section |
|---|---|---|---|
| Control routing | all | Know which calls GSP-RM accepts and which the host must implement itself | 2 |
| MIG | GA100, GH100, GB100, GB102, GB10B, GB202..GB207 | Partition the GPU into GPU instances and compute instances; mirror the result on the host | 3 |
| NVLink | Pascal and later with NVLink (GA100, GH100, GB10x, and boards with bridges) | Run the link state machine and topology on the host; let GSP-RM drive the hardware | 4 |
| vGPU | SR-IOV capable data-centre parts | Host: start a per-VF GSP plugin task. Guest: talk to the host through the VF doorbell and shared buffers | 5 |
| Confidential computing | GH100, GB100, GB102 (CC); GH100 (protected PCIe) | SPDM session with GSP, key derivation, encrypted RPC queues and fault buffers, the CC signature | 6 |
| Performance counters | Turing and later (PMA streaming from GH100 on in this form) | Reserve HWPM, set up PMA streams, run register operations | 7 |
| Power policy | all | GC6/RTD3 entry and exit, P-state and boost controls, ACPI platform requests | 8 |

A single-GPU bare-metal graphics and compute driver needs none of this; the main document's checklist (GspRm.md section 18) stands
without it.

## 2. Control routing, serialization and RPC families

### 2.1 Export tables and flags

**[RM 570]** (`src/nvidia/inc/kernel/rmapi/control.h`, `src/nvidia/src/kernel/rmapi/control.c`, `resource.c`,
`src/nvidia/generated/g_*_nvoc.c`). Every control call kernel RM accepts has an entry in the export table of the class that
implements it, giving the method, the parameter size, an access right and a flags word. The flags decide where the call runs:

| Flag | Value | Meaning |
|---|---|---|
| `NO_GPUS_LOCK` | 0x1 | Runs without the GPU lock |
| `NO_GPUS_ACCESS` | 0x2 | Does not touch the GPU |
| `PRIVILEGED` | 0x4 | Caller must be an administrator |
| `NON_PRIVILEGED` | 0x8 | Any client may call it |
| `GPU_LOCK_DEVICE_ONLY` | 0x10 | Takes only the device's GPU lock |
| `PRIVILEGED_IF_RS_ACCESS_DISABLED` | 0x20 | Privileged unless the resource-server access check is on |
| `ROUTE_TO_PHYSICAL` | 0x40 | On a GSP client, forward unchanged to GSP-RM |
| `INTERNAL` | 0x80 | Only RM itself may issue it |
| `API_LOCK_READONLY` | 0x100 | Read-only API lock suffices |
| `ROUTE_TO_VGPU_HOST` | 0x200 | On a vGPU guest, forward to the host |
| `CACHEABLE` | 0x400 | Kernel RM caches the result |
| `COPYOUT_ON_ERROR` | 0x800 | Copy the parameters back even when the call fails |
| `ALLOW_WITHOUT_SYSMEM_ACCESS` | 0x1000 | Allowed while system memory is not accessible |
| `CPU_PLUGIN_FOR_SRIOV` | 0x4000 | Handled by the CPU vGPU plugin (SR-IOV) |
| `CPU_PLUGIN_FOR_LEGACY` | 0x8000 | Handled by the CPU vGPU plugin (legacy vGPU) |
| `GSP_PLUGIN_FOR_VGPU_GSP` | 0x10000 | Handled by the GSP vGPU plugin task |
| `CACHEABLE_BY_INPUT` | 0x20000 | Cached per input parameters |
| `PHYSICAL_IMPLEMENTED_ON_VGPU_GUEST` | 0x40000 | A vGPU guest implements the physical part itself |
| `DUAL_CLIENT_LOCK` | 0x80000 | Locks two clients |
| `RM_TEST_ONLY_CODE` | 0x100000 | Test-only |
| `ALL_CLIENT_LOCK` | 0x200000 | Locks all clients |
| `NO_API_LOCK` | 0x400000 | Runs without the API lock |
| `PERSISTENT_CACHEABLE` | 0x800000 | Cached across GPU state changes |

A call with neither `PRIVILEGED` nor `NON_PRIVILEGED` is kernel-privileged: only kernel-mode clients may make it.

### 2.2 Routing rules

**[RM 570]** (`control.c`, `resource.c`):

1. A call marked `INTERNAL` from an outside client fails with `NV_ERR_NOT_SUPPORTED`; RM issues these calls itself on its internal
   client (`hInternalClient`, `hInternalSubdevice`, `hInternalDevice`).
2. On a GSP client, a call marked `ROUTE_TO_PHYSICAL` is not run on the host: it is serialized if needed (2.3) and sent with
   `GSP_RM_CONTROL` (RPC 76, GspRm.md 10.5). All other calls run in kernel RM, which may itself send other (often `INTERNAL`) calls
   to GSP-RM through the "physical RM API" (`GPU_GET_PHYSICAL_RMAPI`).
3. On a vGPU guest, a `ROUTE_TO_PHYSICAL` call that has neither `ROUTE_TO_VGPU_HOST` nor `PHYSICAL_IMPLEMENTED_ON_VGPU_GUEST` fails with
   `NV_ERR_NOT_SUPPORTED`.
4. When every GPU runs GSP-RM, a `ROUTE_TO_PHYSICAL` call takes only the device's GPU lock and a read-only API lock.
5. `CACHEABLE` results are kept by kernel RM: a repeat of the call is answered from the cache without an RPC. A serialized call is never
   cacheable.

The `GSP_RM_CONTROL` header's `flags` word (GspRm.md 10.5) carries `RMAPI_RPC_FLAGS_*` **[RM 570]** (`inc/kernel/rmapi/rmapi.h`):
bit 0 `COPYOUT_ON_ERROR` (set when the export flags have 0x800: GSP-RM then returns the parameters even when `status` is non-zero) and
bit 1 `SERIALIZED` (the parameters are a FINN stream, 2.3). With neither bit, a failed call returns no parameters (`src/nvidia/src/kernel/vgpu/rpc.c`,
`rpcRmApiControl_GSP`).

[GspRm.ControlCalls.md](GspRm.ControlCalls.md) decodes these flags for all 1530 calls of 570.144. Of them (counting cached and uncached
alike), 448 are handled in kernel RM for any client, 171 go to GSP for any client, 137 go to GSP for administrators, 170 are internal
calls sent to GSP by kernel RM, and 230 have no export entry at all (32 of them named in the open kernel RM, which sends most of those
straight to GSP-RM, 2.4; the others are handled only inside GSP-RM, belong to other operating systems or NVIDIA's closed builds, or
are obsolete); the rest are smaller combinations.

### 2.3 FINN serialization

**[RM 570]** (`src/common/sdk/nvidia/inc/g_finn_rm_api.h`, `src/nvidia/interface/rmapi/src/g_finn_rm_api.c`,
`src/nvidia/src/kernel/rmapi/rmapi_finn.c`). Parameter structures that hold embedded user pointers cannot cross to GSP as flat
memory. Kernel RM marks such a call with `NVOS54_FLAGS_FINN_SERIALIZED` (0x4 in the `NVOS54` control flags; 0x1 is `IRQL_RAISED`, 0x2
`LOCK_BYPASS`) and sends a self-describing stream instead. FINN generator version 1.22.0, stream version 0.

Stream layout:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 8 | `version`: 0 |
| 0x08 | 8 | `payloadSize`: total bytes including this 32-byte header |
| 0x10 | 8 | `interface`: `class << 8 | category` (the top 24 bits of the control number) |
| 0x18 | 8 | `message`: the message ID (low byte of the control number) |
| 0x20 | n | bit stream |

Encoding rules for the bit stream:

1. The stream is a sequence of 64-bit little-endian words, filled from bit 0 upwards; a value that crosses a word boundary continues
   in the next word's low bits.
2. Each field of the structure, in declaration order, is a 1-bit presence flag followed, if present, by the value in its native width
   (8, 16, 32 or 64 bits; `NvBool` is a single bit).
3. An embedded pointer is a 1-bit "non-null" flag followed by the pointed-to elements, each with its own presence bit and value; the
   element count comes from the structure's own count field, which precedes the pointer. A count above the header's table limit is
   refused with `NV_ERR_OUT_OF_RANGE` on both sides.
4. Nested structures and fixed arrays are encoded recursively in the same way, field by field. (No union appears in the 570.144
   serialized set.)
5. The buffer must be 8-byte aligned and is zero-filled to its end. The encoder computes a checksum but does not store it.
6. Decoding checks `version` == 0, that `payloadSize` is at least the 32-byte header and fits the buffer, and afterwards that
   `payloadSize` equals the bytes actually consumed (else `NV_ERR_INVALID_ARGUMENT`); a field whose presence bit is clear where the
   decoder needs it gives `NV_ERR_LIB_RM_VERSION_MISMATCH`.

Example: `NV0080_CTRL_FB_GET_CAPS` has a `capsTblSize` (u32) and a pointer `capsTbl` (u8 elements). Its stream after the header is: 1,
32-bit size; 1 (pointer present); then for each of the `capsTblSize` bytes, 1 and 8 bits.

The serialized calls (the only ones with embedded pointers): `NV0000_CTRL_NVD_GET_DUMP`, `NV0080_CTRL_DMA_UPDATE_PDE_2`,
`NV0080_CTRL_FB_GET_CAPS`, `NV0080_CTRL_FIFO_GET_CAPS`, `NV0080_CTRL_GR_GET_CAPS`, `NV0080_CTRL_HOST_GET_CAPS`,
`NV0080_CTRL_MSENC_GET_CAPS`, `NV0080_CTRL_FIFO_GET_CHANNELLIST`, `NV0080_CTRL_GPU_GET_CLASSLIST`, `NV2080_CTRL_BIOS_GET_NBSI_OBJ`,
`NV2080_CTRL_CE_GET_CAPS`, `NV2080_CTRL_GPU_GET_ENGINES`, `NV2080_CTRL_GPU_GET_ENGINE_CLASSLIST`, `NV2080_CTRL_I2C_ACCESS`,
`NV2080_CTRL_NVD_GET_DUMP`, `NV2080_CTRL_PERF_GET_GPUMON_PERFMON_UTIL_SAMPLES`, `NV2080_CTRL_RC_READ_VIRTUAL_MEM`, `NV402C_CTRL_I2C_INDEXED`, `NV402C_CTRL_I2C_TRANSACTION`,
`NV83DE_CTRL_DEBUG_READ_MEMORY`, `NV83DE_CTRL_DEBUG_WRITE_MEMORY`, `NVB06F_CTRL_GET_ENGINE_CTX_DATA`,
`NVB06F_CTRL_SAVE_ENGINE_CTX_DATA`, `NVB06F_CTRL_RESTORE_ENGINE_CTX_DATA` (24 messages in `g_finn_rm_api.c`). Each has a flat `_V2` or fixed-array alternative that the
Linux drivers use instead where one exists (GspRm.md 10.5); a host driver that never issues these calls never needs the encoder.

### 2.4 RPC families

**[RM 570]** (`src/nvidia/src/kernel/vgpu/rpc.c`, `src/nvidia/inc/kernel/vgpu/rpc.h`, `rpc_global_enums.h`). The RPC function numbers
of [GspRm.Functions.md](GspRm.Functions.md) fall into three groups:

| Group | Examples | Used by |
|---|---|---|
| Boot and system | `GSP_SET_SYSTEM_INFO`, `SET_REGISTRY`, `GET_GSP_STATIC_INFO`, `UPDATE_BAR_PDE`, `UNLOADING_GUEST_DRIVER`, `SET_PAGE_DIRECTORY`, `UNSET_PAGE_DIRECTORY`, `CONTINUATION_RECORD` | Kernel RM on bare metal, nouveau, nova |
| Generic object calls | `GSP_RM_ALLOC` (103), `GSP_RM_CONTROL` (76), `DUP_OBJECT`, `FREE` | Kernel RM on bare metal, nouveau, nova |
| Versioned guest calls | `ALLOC_MEMORY`, `MAP_MEMORY_DMA`, `CTRL_*` (for example `CTRL_RESERVE_PM_AREA_SMPC` 128, `CTRL_EXEC_PARTITIONS_CREATE` 184), `DMA_CONTROL` (26) | vGPU guests only |

On a bare-metal GSP client kernel RM sends every control call as `GSP_RM_CONTROL` and every allocation as `GSP_RM_ALLOC`; it never uses
the `CTRL_*` RPCs. Those belong to the vGPU guest-to-host protocol: each carries one control call's parameters in a layout fixed by a
protocol version (the `_v1A_0A`, `_v29_0C` style suffixes of the structure names, major and minor in hexadecimal), so that a guest
driver of one version can talk to a host of another. A guest's generic control goes out as `DMA_CONTROL` when the host has no
`CTRL_*` RPC for it. The many `CTRL_*` entries of [GspRm.Functions.md](GspRm.Functions.md) are therefore not alternative entry points
into bare-metal GSP-RM.

Kernel RM also sends calls that have no export entry of their own (shown `not exported` in [GspRm.ControlCalls.md](GspRm.ControlCalls.md)):
its "physical RM API" (`GPU_GET_PHYSICAL_RMAPI`, `rpcRmApiControl_GSP` in `src/nvidia/src/kernel/rmapi/rpc_common.c`) skips the host
export table and puts the call straight into `GSP_RM_CONTROL`. GSP-RM accepts these; examples are the `INTERNAL_MIGMGR_*` calls of 3.6.

## 3. MIG (multi-instance GPU)

### 3.1 Support

**[RM 570]** (`src/nvidia/generated/g_kernel_mig_manager_nvoc.c`, HAL selection). MIG exists on GA100, GH100, GB100, GB102, GB10B and
GB202, GB203, GB205, GB206, GB207. Turing, GA10x and AD10x have no MIG.

The split of work: GSP-RM owns the partitioning of the hardware (GPCs, engines, memory); kernel RM (`KernelMIGManager`,
`src/nvidia/src/kernel/gpu/mig_mgr/`) decides the layout on request, mirrors it, and gives clients objects to work in.

| Term | Meaning |
|---|---|
| GPU instance (GI) | A slice of the GPU with its own memory partition, copy engines, video engines and some GPCs. Identified by its swizzle ID |
| Compute instance (CI), "exec partition" | A subdivision of a GI's GPCs, each with its own GR engine and VEID range. Identified by its exec-partition ID inside the GI |
| Swizzle ID (`swizzId`) | Names a GI's memory slice and span; 0 is the whole GPU |
| Span | The range of GPU slots (memory and GPC slots) a GI occupies |

### 3.2 MIG mode

**[RM 570]** (`kmigmgr_ga100.c`, `dev_bus.h` and `dev_bus_addendum.h` in `swref/published/ampere/ga100`). On GA100 the MIG enable
bit, set by devinit, lives in `NV_PBUS_SW_SCRATCH(1)` (0x1404; `NV_PBUS_SW_SCRATCH(i)` = 0x1400 + i*4, 64 registers), bit 15
(`SW_SCRATCH1_SMC_MODE`, 1 = on). The host reads the mode through
`NV2080_CTRL_CMD_INTERNAL_GPU_GET_SMC_MODE` (0x20800a4c), which returns:

| Value | Mode |
|---|---|
| 0 | unsupported |
| 1 | enabled |
| 2 | disabled |
| 3 | enable pending (takes effect at the next GPU reset) |
| 4 | disable pending |

`NV2080_CTRL_GPU_GET_INFO` index 0x2a (`GPU_SMC_MODE`) reports the same to clients. Turning MIG mode on or off is a persistent setting
applied at a GPU reset; the open tree shows only the read side (9, gap 1).

### 3.3 Partition flags

**[RM 570]** (`ctrl2080gpu.h`). A GI is requested with a 32-bit partition flag:

| Bits | Field | Values |
|---|---|---|
| 1:0 | `MEMORY_SIZE` | 0 full, 1 half, 2 quarter, 3 eighth |
| 4:2 | `COMPUTE_SIZE` | 0 full, 1 half, 2 mini-half, 3 quarter, 4 mini-quarter, 5 eighth, 6 and 7 reserved |
| 7:5 | `GFX_SIZE` | 0 none, 1 full, 2 half, 3 mini-half, 4 quarter, 5 eighth |
| 30 | `REQ_DEC_JPG_OFA` | Ask for the decoder, JPEG and optical-flow engines |
| 31 | `PLACE_AT_SPAN` | Place the GI at the span given in the request |

Limits: at most 8 partitions (`MAX_PARTITIONS`), 9 partition IDs (`MAX_PARTITION_IDS`), invalid ID 0xFFFFFFFF.

Valid combinations per chip **[RM 570]** (`kmigmgr_ga100.c`, `kmigmgr_gh100.c`, `kmigmgr_gb100.c`, `kmigmgr_gb202.c`, `kmigmgr_gb10b.c`):

| Chip | Memory sizes | Compute sizes | Graphics sizes |
|---|---|---|---|
| GA100 | full, half, quarter, eighth | full .. eighth | none |
| GH100 | full, half, quarter, eighth | full .. eighth | none |
| GB100, GB102 | full, half, quarter, eighth | full .. eighth | none; full only when SMG (graphics under MIG) is enabled |
| GB202 family | full, half, quarter (no eighth) | full, half, mini-half, quarter (no mini-quarter, no eighth) | full, half, mini-half, quarter when SMG is enabled; none always accepted |
| GB10B | full only | full, half, mini-half | full with SMG; otherwise none |

On the GB202 family (`kmigmgrIsGPUInstanceCombinationValid_GB202`) the compute size must match the memory size: full compute with full
memory, half and mini-half with half memory, quarter with quarter memory; a graphics size other than none must equal the compute size
(full with full, half with half, mini-half with mini-half, quarter with quarter). `REQ_DEC_JPG_OFA` is allowed only with the smallest
compute size the chip offers.

### 3.4 Swizzle IDs and spans (GA100)

**[RM 570]** (`kmigmgr_ga100.c`). Swizzle IDs by memory size:

| Memory size | Swizzle IDs | Span |
|---|---|---|
| full | 0 | the whole GPU |
| half | 1, 2 | halves 0 and 1 |
| quarter | 3..6 | quarters 0..3 |
| eighth | 7..14 | single slots 0..7 |

`spanLen` is the number of partitionable GPC slots (GR info index `MAX_PARTITIONABLE_GPCS`, or 4 on a reduced-configuration A100);
halves and quarters scale with it, eighths are the fixed slots 0..7. The largest valid swizzle ID is 2 * `spanLen` - 2, so a reduced
A100 has no eighth-size GIs. A GI with a swizzle ID other than 0 needs its own memory partition.

### 3.5 Creating and destroying a GPU instance

**[RM 570]** (`kernel_mig_manager.c`, `_kmigmgrProcessGPUInstanceEntry`, `kmigmgrSetMIGState`, `kmigmgrCreateGPUInstance`):

1. If this is the first GI, kernel RM switches the host to MIG operation: it frees the global GR context buffers, stops the memory
   scrubber and the watchdog channel, suspends the fabric probe, removes the `NV50_P2P` class and adds `AMPERE_SMC_PARTITION_REF`
   (0xc637).
2. It sends `NV2080_CTRL_CMD_INTERNAL_MIGMGR_SET_GPU_INSTANCES` (0x20800aa5) to GSP-RM with the requested partition flags (and span,
   if placed). GSP-RM partitions the hardware and returns each GI's swizzle ID and UUID.
3. Kernel RM builds its own view of the GI: on the first GI it enables all logical copy engines; it records the instance, allocates
   internal client handles for it, its buffer pools and runlists (`INTERNAL_FIFO_PROMOTE_RUNLIST_BUFFERS`), the memory-partition
   table, the FECS routing for each GR engine, the instance's object pool and a per-GI scrubber.
4. It raises `NV2080_NOTIFIERS_SMC_CONFIG_UPDATE` to clients.

Destruction runs the same steps in reverse; removing the last GI switches the host back out of MIG operation (the global GR buffers,
scrubber and watchdog return).

### 3.6 Client controls for GPU instances

**[RM 570]** (`ctrl2080gpu.h`; dispatch from [GspRm.ControlCalls.md](GspRm.ControlCalls.md)):

| Number | Call | Purpose |
|---|---|---|
| 0x20800174 | `GPU_SET_PARTITIONS` | Create or destroy GIs. Each entry: `swizzId`, `uuid` (`NV_GI_UUID_LEN` bytes), `partitionFlag`, `bValid` (true = create), `placement` span (start aligned to 8). Needs the `SMC_CONFIG` capability or an administrator; not available to vGPU guests |
| 0x20800175 | `GPU_GET_PARTITIONS` | Describe GIs; kernel RM forwards it as `INTERNAL_MIGMGR_GET_GPU_INSTANCES` (0x20800aa6) |
| 0x20800181 | `GPU_GET_PARTITION_CAPACITY` | How many GIs of a given flag still fit, and where |
| 0x20800183 | `GPU_SET_PARTITIONING_MODE` | Bits 1:0 `REPARTITIONING`: 0 legacy, 1 maximum performance, 2 fast reconfiguration |
| 0x20800185 | `GPU_DESCRIBE_PARTITIONS` | The profiles the chip offers |
| 0x2080018b | `GPU_GET_ACTIVE_PARTITION_IDS` | Swizzle IDs in use |

`NV2080_CTRL_GPU_GET_PARTITION_INFO` (one per GI) carries: `swizzId`, `partitionFlag`, `grEngCount`, `veidCount`, `smCount`,
`ceCount`, `nvEncCount`, `nvDecCount`, `nvJpgCount`, `nvOfaCount`, `gpcCount`, `virtualGpcCount`, `gfxGpcCount`, per-GR arrays of GPC,
virtual GPC and VEID counts, `memSize`, `span`, `bValid`, `bPartitionError`, `validCTSIdMask`, `validGfxCTSIdMask`.

Internal controls for MIG **[RM 570]** (`kernel_mig_manager.c`; dispatch from the export tables):

| Number | Call | How kernel RM uses it |
|---|---|---|
| 0x20800a43 | `INTERNAL_MIGMGR_PROMOTE_GPU_INSTANCE_MEM_RANGE` | no export entry; not used by the open kernel RM (it sends 0x20800a44) |
| 0x20800a44 | `INTERNAL_KMIGMGR_PROMOTE_GPU_INSTANCE_MEM_RANGE` | to GSP, internal |
| 0x20800a51 | `INTERNAL_MEMSYS_SET_PARTITIONABLE_MEM` | to GSP, internal |
| 0x20800a63 | `INTERNAL_STATIC_KMIGMGR_GET_PROFILES` | to GSP, internal |
| 0x20800a65 | `INTERNAL_STATIC_KMIGMGR_GET_PARTITIONABLE_ENGINES` | to GSP, internal |
| 0x20800a66 | `INTERNAL_STATIC_KMIGMGR_GET_SWIZZ_ID_FB_MEM_PAGE_RANGES` | to GSP, internal |
| 0x20800a6b | `INTERNAL_MEMSYS_GET_MIG_MEMORY_PARTITION_TABLE` | to GSP, internal |
| 0x20800aa2 | `INTERNAL_STATIC_GRMGR_GET_SKYLINE_INFO` | no export entry; sent directly to GSP-RM (physical RM API, 2.4) |
| 0x20800aa3 | `INTERNAL_MIGMGR_SET_PARTITIONING_MODE` | no export entry; sent directly to GSP-RM |
| 0x20800aa4 | `INTERNAL_MIGMGR_CONFIGURE_GPU_INSTANCE` | no export entry; not used by the open kernel RM |
| 0x20800aa5 | `INTERNAL_MIGMGR_SET_GPU_INSTANCES` | no export entry; sent directly to GSP-RM to create (`bValid` = 1) or destroy a GI |
| 0x20800aa6 | `INTERNAL_MIGMGR_GET_GPU_INSTANCES` | no export entry; sent directly to GSP-RM by `GPU_GET_PARTITIONS` |
| 0x20800aa7 | `INTERNAL_KMIGMGR_EXPORT_GPU_INSTANCE` | internal, handled in kernel RM (its own mirror) |
| 0x20800aa8 | `INTERNAL_MIGMGR_EXPORT_GPU_INSTANCE` | no export entry; sent directly to GSP-RM to read back a GI just created |
| 0x20800aa9 | `INTERNAL_KMIGMGR_IMPORT_GPU_INSTANCE` | internal, handled in kernel RM |
| 0x20800aaa | `INTERNAL_MIGMGR_IMPORT_GPU_INSTANCE` | no export entry; sent directly to GSP-RM |
| 0x20800aba | `INTERNAL_STATIC_KMIGMGR_GET_COMPUTE_PROFILES` | to GSP, internal |

The pattern for the export and import pair: the `KMIGMGR_*` call is the host's half (kernel RM handles it against its mirror), and its
`MIGMGR_*` twin is GSP-RM's half, which kernel RM issues straight to GSP-RM through the physical RM API without an export entry (2.4).
A host driver that partitions the GPU sends 0x20800aa3, 0x20800aa5, 0x20800aa6, 0x20800aa8 and 0x20800aaa to GSP-RM in
`GSP_RM_CONTROL`, and 0x20800a44 for the memory-range promotion.

### 3.7 Objects inside a GPU instance

**[RM 570]** (`clc637.h`, `clc638.h`, `ctrlc637.h`):

| Class | Name | Parent | Allocation parameters |
|---|---|---|---|
| 0xc637 | `AMPERE_SMC_PARTITION_REF` | subdevice | `u64 capDescriptor` (the GI's access capability from the OS), `u32 swizzId` (0xFFFFFFFE = device profiling, the whole GPU) |
| 0xc638 | `AMPERE_SMC_EXEC_PARTITION_REF` | 0xc637 object | `u64 capDescriptor`, `u32 execPartitionId` |

A client subscribes to a GI by allocating 0xc637, and to a CI by allocating 0xc638 under it; later channel and memory allocations under
that device then land in the partition.

Compute-instance controls on the 0xc637 object:

| Number | Call | Notes |
|---|---|---|
| 0xc6370101 | `EXEC_PARTITIONS_CREATE` | `bQuery`, `flags` (bit 0 request a given ID, bit 1 request at a span), `execPartCount`, `execPartInfo[8]`, `execPartId[8]` (out) |
| 0xc6370102 | `EXEC_PARTITIONS_DELETE` | |
| 0xc6370103 | `EXEC_PARTITIONS_GET` | |
| 0xc6370104 | `EXEC_PARTITIONS_GET_ACTIVE_IDS` | |
| 0xc6370105 | `EXEC_PARTITIONS_EXPORT` | |
| 0xc6370106 | `EXEC_PARTITIONS_IMPORT` | internal |
| 0xc63701a9 | `GET_PROFILE_CAPACITY` | |
| 0xc63701aa | `GET_UUID` | |

`NVC637_CTRL_EXEC_PARTITIONS_INFO`: `gpcCount`, `gfxGpcCount`, `veidCount`, `ceCount`, `nvEncCount`, `nvDecCount`, `nvJpgCount`,
`ofaCount`, `sharedEngFlag` (bit 0 CE, 1 NVDEC, 2 NVENC, 3 OFA, 4 NVJPG: the engine is shared with other CIs of the GI),
`veidStartOffset`, `smCount`, `spanStart`, `computeSize`. At most 8 CIs per GI.

Creation flow: kernel RM sends `EXEC_PARTITIONS_CREATE` to GSP-RM on its own internal subscription to the GI, then
`EXEC_PARTITIONS_EXPORT` to read back the result and builds its mirror of the CI (GR engine, VEIDs, engines). On a vGPU host, GSP-RM
reports CI changes made inside a guest's GI with the `MIG_CI_CONFIG_UPDATE` event (0x101e in 535.113.01, 0x101d in 570.144): exec
partition count (at most 8), IDs, the GFID and whether they were deleted.

### 3.8 Interactions

- MIG needs NVLink down: the link must be shut down, or peer-to-peer overridden, before the first GI is created, and `NV50_P2P` is
  not available under MIG (4.6).
- The extra GR engines of GspRm.md 17.1 (GR1..GR7) exist only inside GIs; without MIG only GR0 is used.
- `PERF_RATED_TDP_SET_CONTROL` is refused to non-administrators while MIG is on (8.3).

## 4. NVLink

### 4.1 Division of work

**[RM 570]** (`src/nvidia/src/kernel/gpu/nvlink/`, `src/common/nvlink/`). Kernel RM runs NVIDIA's NVLink core library (link state
machine, training sequencing, topology discovery) on the host; GSP-RM owns the NVLink registers (DL, TL, PHY, minion). Every time the
core library needs to touch hardware it calls back into the GPU driver, and on a GSP client that callback becomes
`NV2080_CTRL_CMD_INTERNAL_NVLINK_CORE_CALLBACK` (0x20800a24; **[RM 535]** names it `NV2080_CTRL_CMD_NVLINK_CORE_CALLBACK` at
0x20803019 in the NVLink interface, with the same callback types, while 0x20800a24 there is `INTERNAL_BSP_GET_CAPS`). The register-level view therefore is not visible in the open tree; this
section documents the host-to-GSP interface.

### 4.2 Core callback types

The callback control carries a type and a union of arguments:

| Type | Callback |
|---|---|
| 0x00 | `GET_DL_LINK_MODE` |
| 0x01 | `SET_DL_LINK_MODE` |
| 0x02 | `GET_TL_LINK_MODE` |
| 0x03 | `SET_TL_LINK_MODE` |
| 0x04 | `GET_TX_SUBLINK_MODE` |
| 0x05 | `SET_TX_SUBLINK_MODE` |
| 0x06 | `GET_RX_SUBLINK_MODE` |
| 0x07 | `SET_RX_SUBLINK_MODE` |
| 0x08 | `GET_RX_SUBLINK_DETECT` |
| 0x09 | `SET_RX_SUBLINK_DETECT` |
| 0x0A | `WRITE_DISCOVERY_TOKEN` |
| 0x0B | `READ_DISCOVERY_TOKEN` |
| 0x0C | `TRAINING_COMPLETE` |
| 0x0D | `GET_UPHY_LOAD` |

### 4.3 Link and sublink states

Link (DL) modes, as the core library numbers them:

| Value | State | Value | State |
|---|---|---|---|
| 0x00 | OFF | 0x10 | LANE_DISABLE |
| 0x01 | HS (high speed, active) | 0x11 | LANE_SHUTDOWN |
| 0x02 | SAFE | 0x12 | TRAFFIC_SETUP |
| 0x03 | FAULT | 0x13 | INITPHASE1 |
| 0x04 | RECOVERY | 0x14 | INITNEGOTIATE |
| 0x05 | FAIL | 0x15 | POST_INITNEGOTIATE |
| 0x06 | DETECT | 0x16 | INITOPTIMIZE |
| 0x07 | RESET | 0x17 | POST_INITOPTIMIZE |
| 0x08 | ENABLE_PM | 0x18 | DISABLE_HEARTBEAT |
| 0x09 | DISABLE_PM | 0x19 | CONTAIN |
| 0x0A | SLEEP | 0x1A | INITTL |
| 0x0B | SAVE_STATE | 0x1B | INITPHASE5 |
| 0x0C | RESTORE_STATE | 0x1C | ALI |
| 0x0E | PRE_HS | 0x1D | ACTIVE_PENDING |
| 0x0F | DISABLE_ERR_DETECT | 0x1E | TRAINING_CCI (still training) |
| | | 0xFF | INVALID |

(0x0D is unused.) Source: `src/common/nvlink/interface/nvlink.h` **[RM 570]**.

TX sublink modes: 0 HS, 4 single lane (low power), 5 TRAIN, 6 SAFE, 7 OFF, 8 COMMON_MODE, 9 COMMON_MODE_DISABLE, 0xA DATA_READY, 0xB EQ,
0xC PRBS_EN, 0xD POST_HS. RX sublink modes: 0 HS, 4 single lane, 5 TRAIN, 6 SAFE, 7 OFF, 8 RXCAL, 9 INIT_TERM.

### 4.4 Bring-up order

**[RM 570]** (`kernel_nvlinkstate.c`, `knvlinkStateLoad`):

1. Read the link masks and the VBIOS NVLink information from GSP-RM; filter the discovered links and IOCTRLs (disabled by fuse,
   registry or VBIOS).
2. Set the power features (link-level power management).
3. Check whether the chip and firmware support ALI (autonomous link initialization, Hopper and later).
4. Register the device with the core library; process links that start disabled.
5. Program the link speed; apply registry overrides of the configuration; filter links that lead to a bridge.
6. Register each link with the core library.
7. Send `INTERNAL_NVLINK_ENABLE_LINKS_POST_TOPOLOGY`; detect an NVSwitch proxy configuration; set up system-memory NVLink (on
   coherent CPU links).

Training on Hopper and later uses ALI: the host sends `PRE_LINK_TRAIN_ALI`, then `LINK_TRAIN_ALI`, reads the link mask after receiver
detection, and polls `ARE_LINKS_TRAINED` until every requested link reports active. Earlier chips train link by link through the core
callbacks (SAFE, then the sublinks to HS, then the DL to HS). Arch-specific host files exist for Pascal, Volta, Turing, Ampere, Hopper
and Blackwell.

### 4.5 Controls and events

The full NVLink control set (94 `NV2080_CTRL_CMD_NVLINK_*` user calls and the internal ones) is listed with its dispatch in
[GspRm.ControlCalls.md](GspRm.ControlCalls.md), interface `NV20_SUBDEVICE_0_NVLINK`. Internal calls kernel RM sends include
`INTERNAL_NVLINK_ENABLE_NVLINK_PEER` (0x20800a21, `peerMask`, `bEnable`) and the calls at 0x20800a25, a29, a42, a4e, a50, a5f, a62,
a64, a78, a7d, a82..a97, aab, aad, aae, ac7, ac8, aea and b01.

GSP-RM reports link events to the host (numbers in [GspRm.Functions.md](GspRm.Functions.md)):

| Event | Host action |
|---|---|
| `NVLINK_FAULT_UP` | Handle a link fault interrupt for the given link ID |
| `NVLINK_INBAND_RECEIVED_DATA_256/512/1024/2048/4096` | An in-band message from the fabric manager arrived (4.7); the suffix is the buffer size |
| `NVLINK_IS_GPU_DEGRADED` | If the flag is set, mark the link's GPU as degraded |
| `NVLINK_FATAL_ERROR_RECOVERY` (570 only) | Start fatal-error recovery, with `bRecoverable` and `bLazy` |

### 4.6 NVLink and other features

- Peer-to-peer over NVLink uses the `NV50_P2P` class; MIG removes it (3.8).
- With confidential computing on and protected PCIe off, NVLink peer access and fabric memory are refused (6.11).
- GSP proxy registry bit 5 (`NVLINK_ENCRYPTION`, GspRm.md 8.7.2) enables NVLink encryption on chips that have it.

### 4.7 In-band messages to the fabric manager

**[RM 570]** (`src/common/nvlink/inband/interface/nvlink_inband_msg.h`, `nvlink_inband_drv_header.h`). On NVSwitch systems the GPU
and the fabric manager exchange messages over the NVLink in-band channel. GSP-RM moves the bytes; kernel RM builds and parses them.
All structures are packed (no padding). Maximum message 5120 bytes. The driver moves a message in pieces of at most 0x100 bytes, at
most 4 pieces at once, each preceded by a one-byte driver header: bit 0 first piece, bit 1 middle piece, bit 2 last piece.

Header (28 bytes):

| Offset | Size | Field |
|---|---|---|
| 0 | 2 | `magicId`: 0xadbc |
| 2 | 8 | `requestId` (a response carries the request's ID) |
| 10 | 4 | `status` (`NV_STATUS`) |
| 14 | 2 | `type` |
| 16 | 4 | `length` of the body |
| 20 | 8 | reserved, 0 |

Types: 0 GPU probe request, 1 GPU probe response (also the probe-replay response), 2 multicast team setup request, 3 multicast team
setup response (also the replay response), 4 multicast team release request, 5 team setup request version 2, 6 probe update request, 7
probe replay request, 8 team setup replay request.

GPU probe request body (77 bytes): `pciInfo` u64 at 0 (domain bits 63:32, bus 15:8, device 7:0; debug only), `moduleId` u8 at 8,
`gpuUuid` 16 bytes at 9, `discoveredLinkMask` u64 at 25, `enabledLinkMask` u64 at 33, `gpuCapMask` u32 at 41 (bit 0 SR-IOV enabled,
1 probe update, 2 EGM, 3 ATS), `bwMode` u8 at 45 (0 full, 1 off, 2 minimum, 3 half, 4 three quarters), `rbmRequested` u8 at 46,
`rbmLinkCount` u8 at 47, 29 reserved bytes at 48.

GPU probe response body (102 bytes): `gpuHandle` u64 at 0, `gfId` u32 at 8, `fmCaps` u64 at 12 (bit 0 team setup v1, 1 team release
v1, 2 bandwidth mode minimum, 3 half, 4 three quarters, 5 team setup v2, 6 EGM, 7 ATS), `clusterUuid` 16 bytes at 20,
`fabricPartitionId` u16 at 36, `gpaAddress` u64 at 38, `gpaAddressRange` u64 at 46, `flaAddress` u64 at 54, `flaAddressRange` u64 at
62, `linkMaskToBeReduced` u32 at 70, `cliqueId` u32 at 74, `fabricHealthMask` u32 at 78, `gpaAddressEGMHi` u32 at 82, `maxRbmLinks` u8
at 86, 15 reserved bytes at 87.

`fabricHealthMask` holds four 2-bit fields (0 not supported, 1 true, 2 false): bits 1:0 degraded bandwidth, 3:2 route update, 5:4
connection unhealthy, 7:6 link mask changed.

Probe update request body: `gpuHandle` u64, `cliqueId` u32, `fabricHealthMask` u32, `epoch` u32 (peer access between GPUs requires the
same epoch), 28 reserved bytes (48 bytes). Probe replay request body (89 bytes): `gpuHandle` u64 at 0 (the handle from before the
migration), then the probe request fields `pciInfo` at 8, `moduleId` at 16, `gpuUuid` at 17, `discoveredLinkMask` at 33,
`enabledLinkMask` at 41, `gpuCapMask` at 49, `bwMode` at 53, 31 reserved bytes at 54; its response has the probe response layout.

Multicast team messages:

| Type | Body |
|---|---|
| 2 setup request | `mcAllocSize` u64 at 0, `flags` u32 at 8 (0), 8 reserved bytes at 12, `numGpuHandles` u16 at 20, then that many u64 GPU handles from 22 |
| 5 setup request v2 | as type 2 up to `numGpuHandles`, then `numKeys` u16 at 22, then u64 entries from 24: first all GPU handles grouped by node (the exporting node's first), then one key (request ID) per node for the responses |
| 3 setup response | `mcTeamHandle` u64 at 0, `flags` u32 at 8, 8 reserved bytes at 12, `mcAddressBase` u64 at 20 (FLA of the multicast slot), `mcAddressSize` u64 at 28 (= the requested size); 36 bytes |
| 4 release request | `mcTeamHandle` u64 at 0, `flags` u32 at 8, 8 reserved bytes at 12; 20 bytes |
| 8 setup replay request | `mcTeamHandle` u64 at 0, `mcAddressBase` u64 at 8, `mcAddressSize` u64 at 16 (the values to replay), then the v2 request fields: `mcAllocSize` u64 at 24, `flags` u32 at 32, 8 reserved bytes at 36, `numGpuHandles` u16 at 44, `numKeys` u16 at 46, handles and keys from 48; answered with type 3 |

## 5. vGPU and SR-IOV

### 5.1 Roles

**[RM 570]** (`src/nvidia/src/kernel/vgpu/`, `src/nvidia/src/kernel/gpu/gsp/kernel_gsp.c`, `inc/kernel/vgpu/dev_vgpu.h`,
`interface/nv_sriov_defines.h`, `arch/ampere/rpcga102.c`). With GSP, vGPU has three parties:

| Party | Runs | Talks to |
|---|---|---|
| Host kernel RM | on the physical function (PF) | GSP-RM through the normal queues; starts a plugin task per VM |
| GSP vGPU plugin task | inside GSP, one per virtual function (VF) | the guest through the VF's buffers; GSP-RM |
| Guest kernel RM | in the VM, on a VF | the plugin through the VF doorbell and shared buffers (5.4) |

### 5.2 Host side: the VGPU_MGR_INTERNAL controls

Kernel RM manages plugin tasks with the internal controls 0x20804001..0x2080400e (interface `NV20_SUBDEVICE_0_VGPU_MGR_INTERNAL`):

| Number | Call |
|---|---|
| 0x20804001 | `BOOTLOAD_GSP_VGPU_PLUGIN_TASK` |
| 0x20804002 | `SHUTDOWN_GSP_VGPU_PLUGIN_TASK` |
| 0x20804003 | `PGPU_ADD_VGPU_TYPE` |
| 0x20804004 | `ENUMERATE_VGPU_PER_PGPU` |
| 0x20804005 | `CLEAR_GUEST_VM_INFO` |
| 0x20804006 | `GET_VGPU_FB_USAGE` |
| 0x20804007 | `SET_VGPU_ENCODER_CAPACITY` |
| 0x20804008 | `VGPU_PLUGIN_CLEANUP` |
| 0x20804009 | `GET_PGPU_FS_ENCODING` |
| 0x2080400a | `GET_PGPU_MIGRATION_SUPPORT` |
| 0x2080400b | `SET_VGPU_MGR_CONFIG` |
| 0x2080400c | `FREE_STATES` |
| 0x2080400d | `GET_FRAME_RATE_LIMITER_STATUS` |
| 0x2080400e | `SET_VGPU_HETEROGENEOUS_MODE` |

`BOOTLOAD_GSP_VGPU_PLUGIN_TASK` parameters: `dbdf` (the VF's PCI address), `gfid`, `vgpuType`, `vmPid`, `swizzId` (the GI when MIG is
on), `numChannels`, `numPluginChannels`, `chidOffset[NV2080_GPU_MAX_ENGINES]`, `bDisableDefaultSmcExecPartRestore`,
`numGuestFbSegments`, `guestFbPhysAddrList` and `guestFbLengthList` (`NV2080_CTRL_MAX_VMMU_SEGMENTS` entries each),
`pluginHeapMemoryPhysAddr` and `Length`, `ctrlBuffOffset`, the offsets and sizes of the init, vGPU-task and kernel log buffers,
`migRmHeapMemoryPhysAddr` and `Length`, and `bDeviceProfilingEnabled`.

GSP-RM reports plugin events with `VGPU_GSP_PLUGIN_TRIGGERED` and `VGPU_CONFIG` (event numbers in [GspRm.Functions.md](GspRm.Functions.md)).
The number of VFs with their own GFID is at most 32, or 7 with MIG.

### 5.3 VF register window

**[RM 570]** (`nv_sriov_defines.h`, `dev_vgpu.h`, `dev_vm.h`). A VF's own register window starts at offset 0 of its BAR0; the PF sees
the same window at BAR0 0xB80000..0xBBFFFF (`NV_VIRTUAL_FUNCTION_FULL_PHYS_OFFSET`).

| Offset in the window | Register |
|---|---|
| 0x2100 + i*4 | `MAILBOX_SCRATCH(i)` |
| 0x2200 | `PRIV_DOORBELL` |

Scratch indices: 0 FECS trace write pointer, 1 FECS trace read pointer, 2 guest RPC buffer address low, 3 guest RPC buffer address high.

Doorbell tokens (the value written to `PRIV_DOORBELL`):

| Token | Meaning |
|---|---|
| 0 | Setup: the control buffer address is in scratch 2/3 |
| 1 | RPC message pending |
| 2 | Lockless operation |
| 3 | Timer |
| 16 | Non-replayable fault |
| 17 | VF CPU plugin |

### 5.4 Guest transport

**[RM 570]** (`rpcga102.c`, `rpc.c`, `dev_vgpu.h`). Buffer addresses passed in the control buffer use this 64-bit format:

| Bits | Field |
|---|---|
| 0 | Valid |
| 2:1 | Aperture: 1 system memory, 2 video memory |
| 4:3 | Size (version 2): 0 4 KiB, 1 128 KiB |
| 63:12 | Page frame number |

Control buffer (`VGPU_GSP_CTRL_BUF_V1`, 4096 bytes, written by the guest):

| Offset | Size | Field |
|---|---|---|
| 0x000 | 4 | `version`: 1 or 2; kernel RM 570.144 writes 2 |
| 0x004 | 4 | `requestId` |
| 0x008 | 16 | `responseBuf` {u64 `addr`, u64 `bar2Offset`} |
| 0x018 | 16 | `msgBuf` |
| 0x028 | 16 | `sharedMem` |
| 0x038 | 16 | `eventBuf` |
| 0x048 | 4 | `getEventBuf` (guest's read index into the event ring) |
| 0x04C | 4 | `guestEccStatus` |
| 0x050 | 8 | `sysmemBitMapTablePfn` (dirty-page bitmap root, for migration) |
| 0x058 | 4 | `guestOsType` |
| 0x05C | 4 | `requestedGspCaps` (bit 0 debug buffer supported) |
| 0x060 | 16 | `debugBuf` |

Response buffer (`VGPU_GSP_RESPONSE_BUF_V1`, 4096 bytes, written by the plugin): `responseId` u32 at 0, `putEventBuf` u32 at 4,
`hostEccStatus` u32 at 8, `usmType` u32 at 0xC, `enabledGspCaps` u32 at 0x10.

`guestOsType`: bits 2:0 architecture (1 AArch64, 2 x86-64), bits 7:3 OS (1 Linux, 2 Windows 7, 3 Windows 10), bits 15:8 page size.

Sequences:

1. Setup: write the control buffer's address (format above) to scratch 3 (high) and 2 (low), write token 0 to the doorbell, and wait
   until `responseId` equals `requestId`.
2. Each request: put the RPC in `msgBuf`, increment `requestId`, issue a store fence, write token 1 to the doorbell, and wait for
   `responseId` to match. The RPC format is that of GspRm.md section 10 with the versioned guest RPCs of 2.4.
3. Events: the plugin writes entries into the event ring and advances `putEventBuf`; the guest consumes entries up to it and writes
   its position to `getEventBuf`.

Event entry (`VGPU_EVENT_BUF_ENTRY`, ten u32, 40 bytes; a 4 KiB ring holds 102): `hClient`, `hObject`, `notifyIndex`, `flags`,
`timestampLo`, `timestampHi`, `info32`, `info16`, `status`, `rcChid`. `flags`: bits 3:0 who allocated the notifier (0 guest, 1 plugin),
bit 4 notifier data present, bits 31:16 type (0 RC, 1 interrupt method, 2 VBLANK, 3 VNC, 4 P-state, 5 ECC, 6 NVENC reporting, 7 in-band
response, 8 tracing).

Shared memory page offsets (the guest reads them):

| Offset | Field |
|---|---|
| 0x90 | Current P-state |
| 0x94 | ECC error type |
| 0x98 | ECC unit |
| 0x9c | ECC error count |
| 0xa0 | VNC state (1 enabled) |
| 0xa4 | VNC support (1 enabled) |
| 0xa8 | ECC poison error |
| 0xac | NVENC statistics reporting (0 disabled, 1 enabled, 2 not supported) |
| 0xb0 | NVLink in-band response pending: bit 0 probe, bit 1 multicast setup |

Dirty-page bitmap (migration, `vgpu_util.c`): the root page (its frame number in `sysmemBitMapTablePfn`) holds `nodeCount` (u16), 6
bytes of padding and 511 node entries in the buffer-address format above. Each node tracks 16 Mi guest page frames (64 GiB) with a
2 MiB bitmap, one bit per 4 KiB page; behind the bitmap the node keeps one extra 4 KiB page listing the 512 frame numbers of the
bitmap's pages, and the root entry points at that page. So the table has three levels: root, per-node page list, bitmap pages.

The vGPU device ID's chip field is 0xf00 (the guest sees a vGPU device rather than the physical chip ID).

## 6. Confidential computing

### 6.1 Modes and how they are enabled

**[RM 570]** (`conf_compute.c`, `arch/hopper/kern_gpu_gh100.c`, `swref/published/hopper/gh100/dev_gc6_island_addendum.h`,
`dev_fuse.h`, `gsp_proxy_reg.h`). Three modes share one code path in kernel RM:

| Mode | Chips | Meaning |
|---|---|---|
| CC ("HCC") | GH100, GB100, GB102 | The GPU runs inside a confidential VM's trust boundary: all CPU-GPU traffic is encrypted |
| APM | GA100, GA102..GA107, AD102..AD107 (`PDB_PROP_GPU_APM_FEATURE_CAPABLE`, `g_gpu_nvoc.c`) | An older single-GPU protected mode; development tools are forced off |
| Protected PCIe ("PPCIE", multi-GPU mode) | GH100 | Several GPUs in one trust domain; kernel RM uses the CC paths internally |

The CC capability property is set for GH100, GB100, GB102, GB10B and GB202..GB207, but the hardware check that turns CC on
(`gpuIsCCEnabledInHw`) exists only for GH100 and GB100/GB102; on GB10B and GB20x 570.144 reports "off" and CC can only be forced
with the registry key of step 4 below (6.3 shows why that would fail on GB20x).

The mode is set before the driver loads and read from a secure scratch register:

| Register | Address | Bits |
|---|---|---|
| `NV_PGC6_AON_SECURE_SCRATCH_GROUP_20` (CC view), GH100 | 0x001182cc | 0 CC mode enabled; 1 CC developer mode; 6:5 multi-GPU mode (0 none, 1 protected PCIe) |
| `NV_PMC_SCRATCH_RESET_2(4)` (CC view), GB100 and GB102 | 0x00000590 (`NV_PMC_SCRATCH_RESET_2(i)` = 0x580 + i*4, 16 registers) | 0 CC mode enabled; 1 CC developer mode (no multi-GPU field) |

The GB100 register is from `swref/published/blackwell/gb100/dev_boot.h` and `dev_boot_addendum.h`, read by
`gpuIsCCEnabledInHw_GB100` and `gpuIsDevModeEnabledInHw_GB100` (`kern_gpu_gb100.c`). Protected PCIe is checked only on GH100.

Decision on GH100 (GB100/GB102 follow steps 1 and 3..6 with their own register):

1. If bit 0 is set, CC is on.
2. Else if bits 6:5 = 1 and the registry key `RmEnableProtectedPcie` is 1, protected PCIe is on: kernel RM turns on CC internally,
   marks multi-GPU protected PCIe, and sets GSP proxy registry bits 4:3 to 1.
3. Bit 1 sets developer mode (debugging and profiling allowed).
4. The registry key `RmConfidentialCompute` with its enable bit forces CC on (and sets proxy bit 0); its developer-mode bit adds proxy
   bit 2.
5. Unless forced by the registry, CC requires the operating system to report a confidential VM; otherwise kernel RM refuses to
   initialize.
6. The GPU must be CC-capable (6.2). APM-capable parts get APM; CC-capable parts get CC and the fast-path sequencer.

GSP proxy registry bits (passed to GSP-RM; GspRm.md 8.7.2): bit 0 CC enable, bit 1 CC early init, bit 2 developer mode, bits 4:3
multi-GPU mode (1 protected PCIe), bit 5 NVLink encryption.

For protected PCIe kernel RM also sets bit 2 (`GSP_FW_FLAGS_PPCIE_ENABLED`) of the WPR metadata `flags` (GspRm.md 8.5.2) on GH100
(`kernel_gsp_gh100.c`).

### 6.2 CC-capable check (GH100)

**[RM 570]** (`conf_compute_gh100.c`, `confComputeIsGpuCcCapable_GH100`, gh100 `dev_fuse.h`). On the Blackwell chips the open tree
has no fuse check: `confComputeIsGpuCcCapable` simply returns true there (and the separate debug-board query returns "debug"; it is
consulted only by the GH100 capability check).

| Fuse | Address | Required value |
|---|---|---|
| `NV_FUSE_OPT_SECURE_GSP_DEBUG_DIS` | 0x0082074C | bit 0 = 1 (debugging disabled; a debug board cannot run CC) |
| `NV_FUSE_SPARE_BIT_0` | 0x00824E04 | bit 0 = 1 |
| `NV_FUSE_SPARE_BIT_1` | 0x00824E08 | bit 0 = 1 |
| `NV_FUSE_SPARE_BIT_2` | 0x00824E0C | bit 0 = 0 |

### 6.3 The CC firmware signature

**[RM 570]** (`g_kernel_gsp_nvoc.c`/`.h`, `kernel_gsp_gh100.c`, `kernel_gsp_gb100.c`), **[linux-firmware]** (`nvidia/ga102/gsp/gsp-570.144.bin`,
inspected). When CC is on, kernel RM takes the RM image's signature from section `.fwsignature_cc_<family>` instead of
`.fwsignature_<family>` (GspRm.md 8.4.1). The choice is made on GH100 and on every Blackwell chip (GB100, GB102, GB10B, GB202..GB207);
other chips always use the normal section, and a VF never loads a signature.

The 570.144 ga10x image carries `.fwsignature_cc_gh100` and `.fwsignature_cc_gb10x` (4 KiB each) and no `.fwsignature_cc_gb20x`, so a
GB20x with CC turned on would find no signature and fail to load. This matches kernel RM 570.144, which never turns CC on from the
hardware on GB20x (6.1); only the `RmConfidentialCompute` override could, and then the image lookup fails. A driver must not enable CC
on GB20x with this firmware. Each CC section has the same first 20 bytes as its non-CC
counterpart and different contents after them. The format of the blob after that prefix is not public; a driver passes the
whole section on unchanged, exactly as it does the non-CC signature (GspRm.md 8.4).

### 6.4 SPDM transport between kernel RM and GSP

**[RM 570]** (`arch/nvalloc/common/inc/spdm/rmspdmtransport.h`, `rmspdmvendordef.h`, `src/kernel/gpu/spdm/spdm.c`,
`arch/hopper/spdm_gh100.c`, `ctrl2080spdm.h`). Kernel RM is an SPDM requester (it links libspdm) and GSP-RM is the responder. Messages
travel through a system-memory surface:

| Item | Value |
|---|---|
| Surface size | 0x2000 bytes, page-aligned |
| Usable payload | 0x1200 bytes |
| Alignment | 256 bytes |

Each message starts with `NV_SPDM_DESC_HEADER` (12 bytes, packed): `msgType` u32 (0 normal, 1 secured, 2 application), `msgSizeByte`
u32, `version` u32 = 0x10.

Mailbox tokens (in GSP's falcon `MAILBOX0`):

| Token | Meaning |
|---|---|
| 0x59D3B007 | Partition boot succeeded |
| 0x59D35DED | Requester secrets derived |
| 0x00000000 | No message |
| 0xAFAFAFAF | Requester message pending |
| 0xFAFAFAFA | Responder message pending |
| 0x59D35EDE | Teardown succeeded |
| 0x59D35EFA | Teardown failed |
| 0x59D35EAC | Teardown acknowledged |

Two ways to send a message:

1. Polling (before RPCs work, during boot): copy the request into the surface, write 0xAFAFAFAF to `MAILBOX0`, and poll until it reads
   0xFAFAFAFA; the response is then in the surface.
2. RPC: send `NV2080_CTRL_CMD_INTERNAL_SPDM_PARTITION` (0x20800ad9) with {u8 index, `RM_GSP_SPDM_CMD`, `RM_GSP_SPDM_MSG`}.
   `RM_GSP_SPDM_MSG` = {u8 `msgType`, u32 `status`, five reserved u32}.

`RM_GSP_SPDM_CMD` command IDs: 1 `CC_INIT`, 2 `CC_DEINIT`, 3 `CC_CTRL`, 4 `CC_INIT_RM_DATA`, 5 `CC_HEARTBEAT_CTRL` ({`bEnable`}),
6 `FIPS_SELFTEST` ({`isEnc`, a `CC_KMB`, `text[16]`, `authTag[16]`}), 0xFF invalid.
`NV2080_CTRL_CMD_INTERNAL_SPDM_RETRIEVE_TRANSCRIPT` (0x20800ada) returns the session transcript (up to 0x2400 bytes, and its size);
kernel RM answers it from the transcript it logged itself, without asking GSP. The largest SPDM payload is the usable surface size
minus the 12-byte header (0x11F4 bytes).

### 6.5 SPDM session

**[RM 570]** (`spdm_gh100.c`, `spdm.c`). Parameters kernel RM negotiates on GH100:

| Item | Value |
|---|---|
| SPDM version | 1.1 |
| Responder capabilities required | CERT, MEAS_SIG, MEAS_FRESH, ENCRYPT, MAC, KEY_EX, KEY_UPD, ENCAP, MUT_AUTH, HBEAT |
| Measurement hash | SHA-384 |
| Responder signature | ECDSA P-384 |
| Hash | SHA-384 |
| Key exchange (DHE) | secp384r1 |
| AEAD | AES-256-GCM |
| Key schedule | HMAC |
| Requester signature (mutual authentication) | RSASSA-PSS 3072 |
| Certificate slot | 0 |
| Measurement blocks | up to 64 |
| Encapsulated certificate | 578 bytes |
| Heartbeat period | 4 s by default |
| Key update threshold | 0x10000000 messages (checked on two triggers: 1 get measurements, 2 heartbeat) |

Sequence: initialize the connection (version, capabilities, algorithms), then start a secured session (key exchange, finish); the
GPU's certificate and measurements are retrieved over it. From the session, the 32-byte export master secret is taken and handed to the
key store (6.6); then it is cleared.

### 6.6 Key store and key derivation

**[RM 570]** (`conf_compute.c`, `arch/hopper/conf_compute_keystore_gh100.c`, `arch/hopper/conf_compute_gh100.c`,
`arch/nvalloc/common/inc/conf_compute/cc_keystore.h`). Every key is

  key = HKDF-SHA256-Expand(export master secret, info = the key's name in ASCII without terminator, length 32)

and a key update replaces it with HKDF-SHA256-Expand(SHA-256(old key), same name, 32). A derived copy-engine key that is all zero is
rejected (the copy engine would fault on it).

Global key ID = keyspace << 16 | local ID. Keyspaces: 0 GSP, 1 SEC2, 2..9 LCE0..LCE7, 10..17 LCE10..LCE17 (as the header numbers
them); GH100 uses up to LCE7.

| Keyspace | Local ID | Name (the HKDF label) | Use |
|---|---|---|---|
| GSP | 0 | `cpu_gsp_locked_rpc` | CPU-to-GSP RPC queue |
| GSP | 1 | `gsp_cpu_locked_rpc` | GSP-to-CPU RPC queue |
| GSP | 2 | `cpu_gsp_dma` | CPU-to-GSP DMA |
| GSP | 3 | `gsp_cpu_dma` | GSP-to-CPU DMA |
| GSP | 4 | (reserved) | |
| GSP | 5 | `gsp_cpu_replayable_fault` | Replayable fault buffer |
| GSP | 6 | (reserved) | |
| GSP | 7 | `gsp_cpu_non_replayable_fault` | Non-replayable fault buffer |
| GSP | 8 | (SEC2-to-GSP locked RPC) | GSP-internal |
| GSP | 9 | (GSP-to-SEC2 locked RPC) | GSP-internal |
| SEC2 | 0 | `cpu_sec2_data_user` | User work submission data |
| SEC2 | 1 | `cpu_sec2_hmac_user` | User work submission HMAC |
| SEC2 | 2 | `cpu_sec2_data_kernel` | Kernel |
| SEC2 | 3 | `cpu_sec2_hmac_kernel` | Kernel |
| SEC2 | 4 | `cpu_sec2_data_scrubber` | Scrubber |
| SEC2 | 5 | `cpu_sec2_hmac_scrubber` | Scrubber |
| LCE n | 0 | `LceNN_h2d_user` | Host-to-device user copies (NN = two decimal digits) |
| LCE n | 1 | `LceNN_d2h_user` | Device-to-host user copies |
| LCE n | 2 | `LceNN_h2d_kernel` | Kernel |
| LCE n | 3 | `LceNN_d2h_kernel` | Kernel |
| LCE n | 4 | `LceNN_h2d_p2p` | Peer-to-peer |
| LCE n | 5 | `LceNN_d2h_p2p` | Peer-to-peer |

Keys come in pairs: an even slot (encrypt direction from the CPU) and the odd slot after it (decrypt direction). The GSP keys are
derived on the host without asking GSP (GSP derives its own copy). For SEC2 and each secure copy engine, kernel RM first asks GSP-RM
(`INTERNAL_CONF_COMPUTE_DERIVE_SWL_KEYS` with engine SEC2, or `INTERNAL_CONF_COMPUTE_DERIVE_LCE_KEYS` with the copy engine), which
returns the 12-byte IV masks; kernel RM stores the masks and derives the keys. The GSP keyspace receives no IV mask, so its masks stay
zero. Once all keys are derived the export master secret is erased.

Key-slot types: GSP slots have no channel counter; SEC2 slots alternate data (encryption counter) and HMAC (counter); LCE slots all
carry an encryption counter.

### 6.7 Crypto bundles

**[RM 570]** (`src/common/sdk/nvidia/inc/cc_drv.h`):

| Constant | Bytes |
|---|---|
| AES-256-GCM IV | 12 |
| AES-256-GCM key | 32 |
| HMAC nonce | 32 |
| HMAC key | 32 |

`CC_AES_CRYPTOBUNDLE` = {u32 `iv[3]`, u32 `key[8]`, u32 `ivMask[3]`}. `CC_HMAC_CRYPTOBUNDLE` = {u32 `nonce[8]`, u32 `key[8]`}.
`CC_KMB` = {`encryptBundle`, a union of `hmacBundle` or `decryptBundle`, `bIsWorkLaunch`}: the SEC2 keyspace has data and HMAC keys,
the LCE keyspaces only data keys (6.6). A channel gets its key material with `NVC56F_CTRL_CMD_GET_KMB` (0xc56f010b).

IV rotation selectors (`ROTATE_IV_TYPE`): 0 encrypt bundle, 1 decrypt bundle, 2 HMAC bundle, 3 every valid bundle of the KMB.
`bIsWorkLaunch` is false when the union holds the decrypt bundle.

### 6.8 Encrypted CPU-GSP traffic (CCSL)

**[RM 570]** (`ccsl.c`, `conf_compute.c`, `message_queue_cpu.c`). With CC on, kernel RM opens four CCSL contexts on GSP keys:

| Context | Key pair | Used for |
|---|---|---|
| RPC | `cpu_gsp_locked_rpc` / `gsp_cpu_locked_rpc` | Command and message queues |
| DMA | `cpu_gsp_dma` / `gsp_cpu_dma` | Bulk data GSP-RM fetches |
| Replayable fault | `gsp_cpu_replayable_fault` | Replayable fault shadow buffer |
| Non-replayable fault | `gsp_cpu_non_replayable_fault` | Non-replayable fault shadow buffer |

These contexts use a 64-bit message counter. Each encryption or decryption first increments the context's counter by one (the IV's
bytes 0..7 as a little-endian u64; channel contexts use a 32-bit counter in bytes 0..3) and uses IV = counter XOR IV mask; AES-256-GCM
with a 16-byte tag. Running out of counter values returns `NV_ERR_INSUFFICIENT_RESOURCES`, which kernel RM treats as fatal (the CC
error state).

Queue elements (GspRm.md 10.2) change as follows:

1. The sequence number (`seqNum`, u32) is copied into the first 4 bytes of `aadBuffer`; the other 12 bytes stay zero. The 16-byte
   `aadBuffer` is the GCM additional data.
2. Everything after the 0x30-byte element header, for the whole element (`elemCount` * 4096 - 0x30 bytes, including the zero padding
   after the RPC), is encrypted in place; the tag goes into `authTagBuffer`.
3. The checksum is computed after encryption, over all `elemCount` * 4096 bytes (without CC it covers only the used length).
4. A received element is checked by sequence number and checksum, then decrypted in place with its own `aadBuffer` and tag. A failed
   decryption is fatal: no retry.

Key rotation of these contexts is checked before each encryption (`ccslEncryptWithRotationChecks`); a rotation that has already
replaced the key cannot be undone if the encryption then fails.

### 6.9 Encrypted fault buffers

**[RM 570]** (`arch/hopper/kern_gmmu_gh100.c`, `g_kern_gmmu_nvoc.h`). With CC, the hardware fault buffer is not visible to the client;
the RM instance that owns it copies each packet, encrypted, into a client-visible shadow buffer. The open tree's copy routine
(`kgmmuCopyFaultPacketToClientShadowBuffer_GH100`) takes this path only when CC is on and the fault buffers are GSP-owned; otherwise it
falls back to the plain Volta copy. The shadow buffer is
`n` 32-byte packets followed by `n` 32-byte metadata records (the metadata pages start at `metadataStartIndex`; GspRm.md 9.6 gives
the sizes, reported by `INTERNAL_GMMU_GET_STATIC_INFO`).

Metadata record (32 bytes):

| Offset | Size | Field |
|---|---|---|
| 0 | 16 | GCM authentication tag of the packet |
| 16 | 1 | Valid (1 = an entry is present; the consumer clears it) |
| 17 | 15 | unused |

Producer steps:

1. For the replayable buffer only: clear the hardware packet, fence, and advance the hardware GET pointer by one at once; if the shadow
   buffer is full the packet is dropped (the replayable shadow buffer may overflow by design).
2. Refuse the slot if its valid byte is not 0 (the client has not consumed the previous entry).
3. Encrypt the 32-byte packet with the fault context, AAD = the 1-byte valid value (1), into the packet slot; the tag goes to bytes
   0..15 of the metadata. An IV overflow puts CC into its error state.
4. Fence, then write the valid byte.

Consumer **[RM 570]** (NVIDIA's UVM driver in the same tree: `kernel-open/nvidia-uvm/uvm_volta_fault_buffer.c`,
`uvm_pascal_fault_buffer.c`, `uvm_conf_computing.c`, `uvm_gpu_replayable_faults.c`):

1. An entry is present when the metadata valid byte is non-zero (with CC the valid bit inside the encrypted packet is not used).
2. Decrypt the 32-byte packet in a private copy with the replayable-fault CSL context (`gsp_cpu_replayable_fault`, decrypt direction,
   next IV of its counter), AAD = the metadata valid byte, tag = metadata bytes 0..15. A failure is a global fatal error.
3. Parse the plaintext packet, then clear the metadata valid byte.
4. An entry that is flushed without being parsed still advances the decrypt IV by one, so the two counters stay in step, and then its
   valid byte is cleared.

### 6.10 Key rotation

**[RM 570]** (`conf_compute.c`, `conf_compute_key_rotation_gh100.c`, `cc_keyrotation.h`, `ctrlc56f.h`). Defaults: attacker advantage
60 (`SECURITY_POLICY_ATTACKER_ADVANTAGE_DEFAULT`, from which the per-key threshold is computed), threshold delta 1000000000, timeout 5
seconds, internal-key threshold 24296003999. States per keyspace (`KEY_ROTATION_STATUS`): 0 idle, 1 pending, 2 in progress, 3 failed
(timeout), 4 failed (threshold), 5 failed (rotation), 6 pending with the timer suspended. With protected PCIe the rotation path differs
(it is coordinated across the GPUs).

### 6.11 Controls and other effects

Controls on the `NV_CONFIDENTIAL_COMPUTE` object (class 0xcb33, handled in kernel RM):

| Number | Call | Notes |
|---|---|---|
| 0xcb330101 | `SYSTEM_GET_CAPABILITIES` | CPU capability (0 none, 1 AMD SEV, 2 Intel TDX, 3 AMD SEV-SNP, 4 AMD SNP vTOM), GPU capability (0 none, 1 APM, 2 HCC), environment (0 unavailable, 1 simulation, 2 production), CC feature (0 off, 1 APM, 2 HCC), developer mode (0/1), multi-GPU mode (0 none, 1 protected PCIe) |
| 0xcb330104 | `SYSTEM_GET_GPUS_STATE` | |
| 0xcb330105 | `SYSTEM_SET_GPUS_STATE` | administrator |
| 0xcb330106 / 0xcb330107 | `GPU_GET_VIDMEM_SIZE` / `GPU_SET_VIDMEM_SIZE` | set: administrator |
| 0xcb330109 | `GET_GPU_CERTIFICATE` | certificate chain up to 0x1000 bytes, attestation chain up to 0x1400 |
| 0xcb33010a | `GET_GPU_ATTESTATION_REPORT` | report up to 0x2000 bytes, CEC report up to 0x1000, 32-byte nonce |
| 0xcb33010b | `GPU_GET_NUM_SECURE_CHANNELS` | |
| 0xcb33010c | `GPU_GET_KEY_ROTATION_STATE` | 570 only |

Other effects of CC: NVLink peer access and fabric memory are refused unless protected PCIe is on; the CC teardown is checked on
unload (`UNLOADING_GUEST_DRIVER` is followed by a check that GSP-RM cleared its CC state).

## 7. Performance counters (HWPM, PMA streaming, profiler classes)

### 7.1 Classes

**[RM 570]** (`clb0cc.h`, `clb1cc.h`, `clb2cc.h`, `ctrl/ctrlb0cc/*.h`, `src/kernel/gpu/hwpm/`):

| Class | Name | Allocation parameters |
|---|---|---|
| 0xb0cc | `MAXWELL_PROFILER` | (base class of the two below; controls are made on 0xb1cc or 0xb2cc objects with the 0xb0cc numbers) |
| 0xb1cc | `MAXWELL_PROFILER_CONTEXT` | `hSubDevice` |
| 0xb2cc | `MAXWELL_PROFILER_DEVICE` | `hClientTarget`, `hContextTarget` (a channel or channel group for context-level operations; 0 for device-level) |

The older `GF100_PROFILER` (0x90cc) remains in the headers.

### 7.2 Controls

| Number | Call | Dispatch |
|---|---|---|
| 0xb0cc0101 | `RESERVE_HWPM_LEGACY` | kernel RM, internal call to GSP |
| 0xb0cc0102 | `RELEASE_HWPM_LEGACY` | to GSP |
| 0xb0cc0103 / 0104 | `RESERVE_` / `RELEASE_PM_AREA_SMPC` | to GSP |
| 0xb0cc0105 | `ALLOC_PMA_STREAM` | kernel RM (7.3) |
| 0xb0cc0106 | `FREE_PMA_STREAM` | kernel RM |
| 0xb0cc0107 / 0108 | `BIND_` / `UNBIND_PM_RESOURCES` | kernel RM, then internal call |
| 0xb0cc0109 | `PMA_STREAM_UPDATE_GET_PUT` | to GSP |
| 0xb0cc010a | `EXEC_REG_OPS` | to GSP |
| 0xb0cc010b / 010c | `RESERVE_` / `RELEASE_PM_AREA_PC_SAMPLER` | to GSP |
| 0xb0cc010d / 010e / 010f | `GET_TOTAL_HS_CREDITS`, `SET_HS_CREDITS`, `GET_HS_CREDITS` | to GSP |
| 0xb0cc0113 / 0114 | `RESERVE_` / `RELEASE_HES` | to GSP |
| 0xb0cc0115 / 0116 | `GET_CHIPLET_HS_CREDIT_POOL`, `GET_HS_CREDITS_MAPPING` | to GSP (570 only) |
| 0xb0cc0117 / 0118 | `DISABLE_DYNAMIC_MMA_BOOST`, `GET_DYNAMIC_MMA_BOOST_STATUS` | to GSP (570 only) |
| 0xb0cc0119 / 011a | `RESERVE_` / `RELEASE_CCU_PROF` | to GSP (570 only) |
| 0xb0cc0201, 0203 | `INTERNAL_QUIESCE_PMA_CHANNEL`, `INTERNAL_PERMISSIONS_INIT` | to GSP (not marked internal) |
| 0xb0cc0202 | `INTERNAL_SRIOV_PROMOTE_PMA_STREAM` | kernel RM (vGPU guest implements it) |
| 0xb0cc0204, 0206..020a | `INTERNAL_ALLOC_PMA_STREAM`, `_FREE_PMA_STREAM`, `_GET_MAX_PMAS`, `_BIND_PM_RESOURCES`, `_UNBIND_PM_RESOURCES`, `_RESERVE_HWPM_LEGACY` | to GSP, internal |
| 0xb0cc0301 / 0302 | `POWER_REQUEST_FEATURES` / `POWER_RELEASE_FEATURES` | to GSP |

Register operations use `NV2080_CTRL_GPU_REG_OP` (32 bytes): `regOp` u8 (0 read 32, 1 write 32, 2 read 64, 3 write 64, 4 read 8, 5 write
8), `regType` u8 (0 global, 1 GR context, 2 GR context TPC, 4 GR context SM, 8 GR context CROP, 0x10 GR context ZROP, 0x20 FB, 0x40 GR
context quad, 0x80 device), `regStatus` u8 (0 success, bits: 1 invalid op, 2 invalid type, 4 invalid offset, 8 unsupported op, 0x10
invalid mask, 0x20 no access), `regQuad` u8, `regGroupMask`, `regSubGroupMask`, `regOffset`, `regValueHi`, `regValueLo`,
`regAndNMaskHi`, `regAndNMaskLo` (u32 each).

### 7.3 PMA streams

**[RM 570]** (`ctrlb0ccprofiler.h`, `kern_hwpm_streamout.c`, `kern_hwpm.c`, `profiler_v2/kern_profiler_v2_ctrl.c`). The PMA unit streams
counter records into memory. `ALLOC_PMA_STREAM` parameters:

| Field | Direction | Meaning |
|---|---|---|
| `hMemPmaBuffer` | in | Memory object (read-write) for the records |
| `pmaBufferOffset`, `pmaBufferSize` | in | Region inside it; size at most 0xffe00000 (4 GiB minus 2 MiB) |
| `hMemPmaBytesAvailable` | in | Memory object for the "bytes available" word; must be read-only to the user; at least offset + 0x1000 bytes |
| `pmaBytesAvailableOffset` | in | Offset of that word |
| `ctxsw` | in | Switch the stream with the context |
| `pmaChannelIdx` | out | PMA channel assigned |
| `pmaBufferVA` | out | The record buffer's address in the PMA's own address space |

Kernel RM's steps:

1. Create, once per channel block, a dedicated "perf" virtual address space (a `FERMI_VASPACE_A` with the HWPM flag) from 4 GiB up to
   1 TiB, and an instance block pointing at it.
2. For each stream reserve a 4 GiB-aligned 4 GiB window in it, map the record buffer at its start and the bytes-available buffer right
   after it (each rounded up to the big-page size).
3. Map the bytes-available page into the kernel to read it.
4. Send `INTERNAL_ALLOC_PMA_STREAM` to GSP-RM with the addresses; GSP-RM programs the PMA channel.

`PMA_STREAM_UPDATE_GET_PUT`: `bytesConsumed` (u64, in: bytes the client consumed since the last call), `bUpdateAvailableBytes` (ask the
PMA to write the current count to the bytes-available word; RM first sets it to 0xFFFFFFFF), `bWait` (wait until the word changes from
0xFFFFFFFF), `bytesAvailable` (out; filled only when both `bUpdateAvailableBytes` and `bWait` are set), `bReturnPut` and `putPtr` (the
PMA's current write pointer, `MEM_HEAD`), `pmaChannelIdx`, `bOverflowStatus` (out: the record buffer overflowed).

PMA channel counts (channel blocks x channels per block x PMA units):

| Chips | Blocks | Channels per block | PMA units | Channels |
|---|---|---|---|---|
| TU10x .. AD10x | 1 | 1 | 1 | 1 |
| GH100 | 9 (`NV_PERF_PMMSYSROUTER_NUM_USER_STREAMING_CHANNELS`) | 1 | 1 | 9 |
| GB100 | 5 | 2 | 2 | 20 |
| GB102, GB20x (same HAL as GB100) | 5 | 2 | 1 | 10 |
| GB10B | 3 | 2 | 1 | 6 |

### 7.4 RPCs on vGPU

A vGPU guest sends the profiler calls as the versioned RPCs `CTRL_RESERVE_PM_AREA_SMPC` (128), `CTRL_RESERVE_HWPM_LEGACY` (129),
`CTRL_B0CC_EXEC_REG_OPS` (130), `CTRL_BIND_PM_RESOURCES` (131), `CTRL_ALLOC_PMA_STREAM` (140), `CTRL_PMA_STREAM_UPDATE_GET_PUT` (141),
`CTRL_FREE_PMA_STREAM` (153), `CTRL_INTERNAL_QUIESCE_PMA_CHANNEL` (167), `CTRL_INTERNAL_SRIOV_PROMOTE_PMA_STREAM` (173),
`CTRL_PM_AREA_PC_SAMPLER` (199) and, in 570.144, `CTRL_RESERVE_HES` 219, `CTRL_RELEASE_HES` 220, `CTRL_RESERVE_CCU_PROF` 221,
`CTRL_RELEASE_CCU_PROF` 222. On full SR-IOV the guest allocates the buffers, and the host promotes them to the PF context
(`INTERNAL_SRIOV_PROMOTE_PMA_STREAM`). A bare-metal driver uses `GSP_RM_CONTROL` instead.

The meaning of individual counters, the HWPM register map and the record format are not in the open tree (9, gap 2).

## 8. RM power policy

### 8.1 Division of work

**[RM 570]** (`src/kernel/gpu/perf/`, `src/kernel/gpu/kern_gpu_power.c`). Clocks, voltages, P-states, power capping and thermal policy
run inside GSP-RM (with the PMU on chips that have one); the host sees them only through controls. Kernel RM keeps the pieces that
need the operating system: GC6/RTD3 power-off and the ACPI platform calls, and a few calls that add host policy before forwarding.

### 8.2 P-states and boost

| Number | Call | Dispatch |
|---|---|---|
| 0x2080200a | `PERF_BOOST` | kernel RM: forwards as `INTERNAL_PERF_BOOST_SET_2X` (0x20800a9a) with the same `flags` and `duration` |
| 0x2080200b | `PERF_GET_LEVEL_INFO_V2` | to GSP |
| 0x2080205a / 205b | `PERF_GET_POWERSTATE` / `PERF_SET_POWERSTATE` | to GSP / kernel RM |
| 0x2080205d | `PERF_NOTIFY_VIDEOEVENT` | to GSP |
| 0x20802068 | `PERF_GET_CURRENT_PSTATE` | to GSP |
| 0x2080206e / 206f | `PERF_RATED_TDP_GET_CONTROL` / `SET_CONTROL` | to GSP / kernel RM (8.3) |
| 0x20802087 | `PERF_GET_VID_ENG_PERFMON_SAMPLE` | to GSP |
| 0x20802092 | `PERF_SET_AUX_POWER_STATE` | kernel RM (8.4) |
| 0x20802093 | `PERF_RESERVE_PERFMON_HW` | kernel RM, using `INTERNAL_PERF_PERFMON_CLIENT_RESERVATION_CHECK`/`SET` |
| 0x20802609 | `PMGR_GET_MODULE_INFO` | to GSP |

`PERF_BOOST` `flags`: bits 1:0 command (0 clear, 1 boost one level, 2 boost to maximum), bit 4 CUDA, bit 5 asynchronous, bit 6 CUDA
priority high. `duration` in seconds, at most 3600, or 0xffffffff for "until cleared".

P-state masks: `PSTATES_P0` = 0x1 through `P15` = 0x8000 (one bit each); 0 means undefined or "clear forced"; 0x10000 skips an entry;
0xffff all.

Power source values: 0 AC, 1 battery.

### 8.3 Rated TDP

`NV2080_CTRL_PERF_RATED_TDP_CONTROL_PARAMS` = {`client`, `input` (action), `vPstateType`}. Clients: 0 RM, 1 a workaround client, 2
global, 3 OS, 4 profile. Actions: 0 default, 1 force exceed, 2 force limit, 3 force lock, 4 force floor. Virtual P-state types: 0 rated
TDP, 1 turbo boost. Kernel RM refuses `SET_CONTROL` to non-administrators while MIG is on, and refuses the turbo-boost type to
clients without the profiling capability when profiling is restricted; otherwise it forwards the call unchanged.

### 8.4 Auxiliary power state and ACPI

`PERF_SET_AUX_POWER_STATE` {u32 `powerState`, 0..3 for P0..P3}: kernel RM forwards it, then reads the result back with
`INTERNAL_PERF_GET_AUX_POWER_STATE` (0x20800a81), reports it to the platform with the ACPI `_DSM` callbacks function (post-power-state
notify with the current state), and raises `NV2080_NOTIFIERS_AUX_POWER_EVENT`.

The platform power-management request handler ("PFM_REQ_HNDLR": notebook power budgets, EDPp, TGP and turbo configuration, virtual
P-states) runs in kernel RM, which owns the ACPI calls, and pushes its decisions to GSP-RM with internal calls
0x20800a18, 0x20800acc..0x20800ad6 and 0x20800afd ([GspRm.ControlCalls.md](GspRm.ControlCalls.md)); GSP-RM asks for a resync with the
`PFM_REQ_HNDLR_STATE_SYNC_CALLBACK` event. GPU Boost synchronisation across bridged or bridgeless GPUs uses
`INTERNAL_PERF_GPU_BOOST_SYNC_*` (0x20800a7e..0x20800a80) and the events `PERF_GPU_BOOST_SYNC_LIMITS_CALLBACK` and
`PERF_BRIDGELESS_INFO_UPDATE`. CUDA clock limits per client use `INTERNAL_PERF_CUDA_LIMIT_*`.

### 8.5 GC6 and RTD3

**[RM 570]** (`kern_gpu_power.c`, `ctrl2080power.h`, `src/common/inc/jt.h`, `kernel_gsp.c`, `kernel_gsp_booter_tu102.c`,
`kernel_gsp_gh100.c`). GC6 powers the GPU off while keeping video memory in self-refresh; RTD3 is the PCIe runtime-D3 form of it.

`GC6_ENTRY` (0x2080270d, kernel clients only) parameters: `flavorId` (0 MSHybrid, 1 Optimus), `stepMask` (bit 0 self-refresh entry, bit
1 GPU off), and `bIsRTD3Transition`, `bIsRTD3CoreRailPowerCut`, `bSkipPstateSanity`. `GC6_EXIT` (0x2080270e): `flavorId`,
`bIsGpuSelfWake`, `bIsRTD3Transition`, `bIsRTD3HotTransition` (out).

Entry (with the GPU-off step):

1. Check: RTD3 requested only if the chip supports it (`bIsGc6Rtd3Allowed` from `GspStaticConfigInfo`, GspRm.md 7.5); not already in GC6;
   wait until the GPU is ready for GC6.
2. Record the flavor (MSHybrid) and RTD3 in the GPU's state; state = entering.
3. Unload the GPU state as for standby, with the P-state forced to the VBIOS level. On a GSP client this unloads GSP-RM with
   `UNLOADING_GUEST_DRIVER` (`bInPMTransition` = 1, `bGc6Entering` = 1, the new power level). On Turing to Ada the booter-unload ucode then
   runs with mailboxes 0xdeaddead (instead of the suspend metadata address), and WPR2 must still be up afterwards (on a normal unload it
   must be gone): the protected region survives GC6.
4. Check the P-state; on failure leave GC6 entry.
5. Power off: unless this is RTD3 under OS power management without SBIOS support (then the OS cuts power), call the ACPI JT
   power-control function with command word 0x134c02.
6. State = entered; remember that the GPU-off step ran.

Exit:

1. Power on: for MSHybrid, issue JT power control 0x8000; then poll JT power control 0 until bit 3 of the reply (`GPU_POWER_STATE`) is 1
   (PWOK), and wait until the device answers PCI config reads. (Skipped for OS-managed RTD3 without SBIOS support.)
2. State = exiting; reload the GPU state. GSP-RM is booted in mode "GC6 exit" (boot mode 2; 0 is a normal boot, 1 a resume): on Hopper
   and later FSP is told to skip the video-memory FRTS (it stays in WPR2); on Turing to Ada the booter restores it.
3. State = exited; restore the software state; clear the executed-step mask.

JT `_DSM` (`jt.h`): revision 0x103; functions 1 capabilities, 2 policy select, 3 power control, 4 platform policy, 5 display status, 6
display toggle list. Capability bits: 0 JT enabled; 2:1 NVSR (0 enabled); 4:3 panel power rail (0 GC6, 2 GC6 S3 SR); 5 SR power rail (0
panel, 1 suspend); 7:6 FB power rail (0 GC6 on, 2 GC6 S3); 9:8 GPU power rail (0 combined, 1 per GPU); 10 GC control (0 external, 1
integrated); 11 PTH (0 yes); 12 notify (0 GC6 done, 1 link change); 13 MSHybrid enabled; 14 RPC (0 default, 1 fine-grain); 16:15
GC6 variant (0 GC6E, 1 GC6A, 2 GC6R); 17 GEI; 18 GSW; 31:20 revision (0x100, 0x101, 0x103, 0x200). Power-control reply: bits 2:0 GC
state (0 transition, 1 on, 2 off, 3 GC6), bit 3 power state (0 off, 1 PWOK).

### 8.6 Low-power controls

`LPWR_DIFR_CTRL` (0x20802801, administrator) and `LPWR_DIFR_PREFETCH_RESPONSE` (0x20802802, kernel) go to GSP: display idle frame
refresh, where the display engine prefetches a frame into L2 so video memory can sleep. `INTERNAL_GCX_ENTRY_PREREQUISITE` (0x2080a7d7)
asks GSP-RM whether GCx entry is possible. `NV2080_CTRL_INTERNAL_GPU_CLIENT_LOW_POWER_MODE_ENTER` (0x20800ae9) tells GSP-RM that a client
is entering a low-power mode.

## 9. Open gaps for these features

Closed in the checking pass: the consumer side of the encrypted fault buffers (6.9, from `kernel-open/nvidia-uvm`), and whether
570.144 supports CC on GB20x (6.1 and 6.3: kernel RM never enables it from the hardware there, and the image has no CC signature for
it, so a driver must leave CC off).

No public source (the open tree and the public documents do not contain it):

1. The MIG mode switch. The open tree reads the MIG mode (3.2; on GA100 the devinit-owned bit 15 of `NV_PBUS_SW_SCRATCH(1)`) but
   no control call, registry key or RPC in it sets the mode; `nvidia-smi -mig` is closed and the mode is applied by devinit at the
   next reset. Searched: `kernel_mig_manager.c`, `kmigmgr_*.c`, `ctrl2080gpu.h`, `ctrl2080internal.h`, `ctrl0000*.h`, `nvrm_registry.h`
   (only `RMSetMIGAutoOnlineMode`, `RmMIGBootConfigurationFeatureFlags` and `RmEnableMIGGfx`, which act once the mode is on). Settling
   it needs a trace of the control calls on a GA100 or GH100 while the closed tool toggles the mode.
2. The performance-counter register map and the PMA record format: the published `dev_perf.h` headers hold only counts (channel blocks,
   channels). Searched: `src/common/inc/swref/published/*/dev_perf.h`, `src/nvidia/src/kernel/gpu/hwpm/`, envytools (which covers
   only the pre-Turing PCOUNTER). Settling it needs NVIDIA's profiling documentation or reverse engineering.
3. The field meaning of the ACPI JT power-control command word 0x134c02 that kernel RM sends on GC6 entry: `jt.h` defines only the
   reply fields and the low command field (0 = get status); the JT specification is not public. Searched: `jt.h`, `kern_gpu_power.c`,
   `arch/nvalloc/unix/src/os.c`, envytools, the Linux tree. A driver can send the word as given.

Not needed by a driver (internal to the firmware; the host side above is complete without it):

4. GSP-RM's own work behind each host call: how it partitions GPCs and memory for MIG, the NVLink register programming behind the core
   callbacks, how the vGPU plugin task schedules VFs, and the SPDM responder. Only the firmware binary contains it; a host driver uses
   the calls and structures of sections 3 to 6.
5. The contents of the CC signature sections (6.3) after their shared 20-byte prefix: a driver passes the section to the firmware
   unchanged.

Not attempted:

6. Byte offsets of the 570-only internal parameter structures used here (MIG, NVLink, vGPU, SPDM, HWPM): this document gives field
   lists and sizes; the offsets follow from the C layout of the named 570.144 headers (natural alignment, `NV_DECLARE_ALIGNED`
   members 8-byte aligned) but were not generated into [GspRm.R570Structures.md](GspRm.R570Structures.md).

Needs a hardware test (behaviour documented by the source, not observed):

7. CC queue encryption (6.8): on a GH100 in CC mode, confirm that the first element's IV counter value is 1 (the counter is incremented
   before use from a zeroed store) and that the AAD is the 4-byte sequence number padded with zeros to 16 bytes.
8. GC6 entry on Turing to Ada (8.5): confirm that WPR2 stays up after the booter unload with mailboxes 0xdeaddead and that GSP-RM resumes
   with boot mode 2 without FRTS being rerun.
9. MIG creation on GA100 (3.5): confirm that `INTERNAL_MIGMGR_SET_GPU_INSTANCES` returns the swizzle ID ranges of 3.4 for each memory
   size.
10. PMA channel counts (7.3) on GB102 and GB20x, which share the GB100 HAL and its `dev_perf.h` constants but not its two PMA units:
    confirm 10 channels.

## 10. Sources

All **[RM 570]** paths are relative to `reference/nvidia-open-gpu-kernel-modules-570.144` (tag 570.144, commit `8ec351ae`); the
535.113.01 tree (commit `f59818b7`) was compared for numbering through the generated table.

- Routing and serialization: `src/nvidia/inc/kernel/rmapi/control.h`, `src/nvidia/inc/kernel/rmapi/rmapi.h`,
  `src/nvidia/src/kernel/rmapi/control.c`, `resource.c`, `rmapi_finn.c`, `src/common/sdk/nvidia/inc/g_finn_rm_api.h`,
  `src/nvidia/interface/rmapi/src/g_finn_rm_api.c`, `src/nvidia/src/kernel/vgpu/rpc.c`, `src/nvidia/inc/kernel/vgpu/rpc.h`,
  `src/nvidia/generated/g_*_nvoc.c` (export tables), `src/nvidia/src/kernel/rmapi/rpc_common.c` (physical RM API).
- MIG: `src/nvidia/src/kernel/gpu/mig_mgr/kernel_mig_manager.c`, `arch/*/kmigmgr_*.c`, `src/nvidia/generated/g_kernel_mig_manager_nvoc.c`,
  `src/common/sdk/nvidia/inc/ctrl/ctrl2080/ctrl2080gpu.h`, `ctrl2080internal.h`, `ctrl/ctrlc637.h`, `class/clc637.h`, `class/clc638.h`,
  `src/common/inc/swref/published/ampere/ga100/dev_bus.h`, `dev_bus_addendum.h`, `src/nvidia/interface/nvrm_registry.h` (MIG keys).
- NVLink: `src/nvidia/src/kernel/gpu/nvlink/kernel_nvlink*.c`, `kernel_nvlinkstate.c`, `arch/*/`, `src/common/nvlink/interface/nvlink.h`,
  `src/common/nvlink/inband/interface/nvlink_inband_msg.h`, `nvlink_inband_drv_header.h`, `ctrl2080nvlink.h`.
- vGPU: `src/nvidia/inc/kernel/vgpu/dev_vgpu.h`, `src/nvidia/interface/nv_sriov_defines.h`, `src/nvidia/src/kernel/vgpu/rpc.c`,
  `src/nvidia/src/kernel/vgpu/arch/ampere/rpcga102.c`, `src/common/inc/swref/published/*/dev_vm.h`, `ctrl2080vgpumgrinternal.h`,
  `src/nvidia/src/kernel/gpu/gsp/kernel_gsp.c` (event handlers), `src/nvidia/src/kernel/vgpu/vgpu_util.c`,
  `src/nvidia/inc/kernel/vgpu/vgpu_events.h` (dirty-page bitmap).
- Confidential computing: `src/nvidia/src/kernel/gpu/conf_compute/conf_compute.c`, `ccsl.c`, `conf_compute_api.c`,
  `arch/hopper/conf_compute_gh100.c`, `conf_compute_keystore_gh100.c`, `conf_compute_key_rotation_gh100.c`,
  `src/nvidia/arch/nvalloc/common/inc/conf_compute/cc_keystore.h`, `cc_keyrotation.h`, `src/common/sdk/nvidia/inc/cc_drv.h`,
  `src/nvidia/src/kernel/gpu/spdm/spdm.c`, `arch/hopper/spdm_gh100.c`, `src/nvidia/arch/nvalloc/common/inc/spdm/rmspdmtransport.h`,
  `rmspdmvendordef.h`, `ctrl2080spdm.h`, `ctrlcb33.h`, `ctrlc56f.h`, `src/nvidia/src/kernel/gpu/arch/hopper/kern_gpu_gh100.c`, `arch/blackwell/kern_gpu_gb100.c`,
  `src/common/inc/swref/published/blackwell/gb100/dev_boot.h`, `dev_boot_addendum.h`, `src/nvidia/generated/g_gpu_nvoc.c`,
  `g_conf_compute_nvoc.c`, `g_conf_compute_nvoc.h` (per-chip CC and APM selection),
  `src/common/inc/swref/published/hopper/gh100/dev_gc6_island_addendum.h`, `dev_gc6_island.h`, `dev_fuse.h`,
  `src/nvidia/arch/nvalloc/common/inc/gsp/gsp_proxy_reg.h`, `gsp_fw_wpr_meta.h`, `src/nvidia/interface/nvrm_registry.h`,
  `src/nvidia/src/kernel/gpu/gsp/message_queue_cpu.c`, `src/nvidia/inc/kernel/gpu/gsp/message_queue_priv.h`,
  `src/nvidia/src/kernel/gpu/mmu/arch/hopper/kern_gmmu_gh100.c`, `src/nvidia/generated/g_kern_gmmu_nvoc.h`,
  `src/nvidia/src/kernel/gpu/gsp/arch/hopper/kernel_gsp_gh100.c`, `arch/blackwell/kernel_gsp_gb100.c`,
  `src/nvidia/generated/g_kernel_gsp_nvoc.c`, `g_kernel_gsp_nvoc.h`. **[linux-firmware]** `69bc1ab2`: section table and the first
  bytes of `.fwsignature_cc_gh100` and `.fwsignature_gh100` in `nvidia/ga102/gsp/gsp-570.144.bin`, read with `readelf` and `od`. Fault-buffer consumer: `kernel-open/nvidia-uvm/uvm_volta_fault_buffer.c`,
  `uvm_pascal_fault_buffer.c`, `uvm_conf_computing.c`, `uvm_gpu_replayable_faults.c` (same 570.144 tree).
- Performance counters: `src/common/sdk/nvidia/inc/class/clb0cc.h`, `clb1cc.h`, `clb2cc.h`, `cl90cc.h`,
  `ctrl/ctrlb0cc/ctrlb0ccbase.h`, `ctrlb0ccprofiler.h`, `ctrlb0ccinternal.h`, `ctrlb0ccpower.h`, `ctrl2080gpu.h` (register operations),
  `src/nvidia/src/kernel/gpu/hwpm/kern_hwpm.c`, `kern_hwpm_streamout.c`, `profiler_v2/kern_profiler_v2_ctrl.c`, `arch/*/kern_hwpm_*.c`,
  `src/nvidia/generated/g_kern_hwpm_nvoc.c`, `g_kern_hwpm_nvoc.h`, `src/common/inc/swref/published/*/dev_perf.h`.
- Power policy: `src/nvidia/src/kernel/gpu/perf/kern_perf.c`, `kern_perf_boost.c`, `kern_perf_pwr.c`, `kern_perf_pm.c`,
  `kern_perf_gpuboostsync.c`, `kern_cuda_limit.c`, `src/nvidia/src/kernel/gpu/kern_gpu_power.c`, `ctrl2080perf.h`, `ctrl2080power.h`,
  `ctrl2080lpwr.h`, `src/common/inc/jt.h`, `src/nvidia/src/kernel/gpu/gsp/kernel_gsp.c` (`kgspUnloadRm`),
  `arch/turing/kernel_gsp_booter_tu102.c`, `src/nvidia/generated/g_kernel_gsp_nvoc.h` (boot and unload modes).
