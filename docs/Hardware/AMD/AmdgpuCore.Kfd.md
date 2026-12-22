# amdgpu core: compute (KFD) kernel-to-user interface tables

Generated from the Linux tree at commit `21eda3ea` (7.4-rc7) by a script; see [AmdgpuCore.md](AmdgpuCore.md) section 17.2 for the
prose. Offsets and sizes are in bytes, little-endian, computed from the declarations with natural alignment (x86-64 and AArch64
LP64; the interface refuses 32-bit processes).

Sources: `include/uapi/linux/kfd_ioctl.h` (ioctls, structures, flags) and `include/uapi/linux/kfd_sysfs.h` (topology property
bits).

## Ioctl request codes

The ioctl type character is 'K' (0x4B). A request code is `dir << 30 | size << 16 | 0x4B << 8 | nr`, with dir 1 = write
(user to kernel), 2 = read, 3 = both, 0 = none. All are issued on `/dev/kfd`.

| Name | nr | Direction | Argument | Size | Request code |
|------|---:|-----------|----------|-----:|-------------:|
| `AMDKFD_IOC_GET_VERSION` | 0x01 | out | `kfd_ioctl_get_version_args` | 8 | 0x80084B01 |
| `AMDKFD_IOC_CREATE_QUEUE` | 0x02 | in/out | `kfd_ioctl_create_queue_args` | 96 | 0xC0604B02 |
| `AMDKFD_IOC_DESTROY_QUEUE` | 0x03 | in/out | `kfd_ioctl_destroy_queue_args` | 8 | 0xC0084B03 |
| `AMDKFD_IOC_SET_MEMORY_POLICY` | 0x04 | in | `kfd_ioctl_set_memory_policy_args` | 32 | 0x40204B04 |
| `AMDKFD_IOC_GET_CLOCK_COUNTERS` | 0x05 | in/out | `kfd_ioctl_get_clock_counters_args` | 40 | 0xC0284B05 |
| `AMDKFD_IOC_GET_PROCESS_APERTURES` | 0x06 | out | `kfd_ioctl_get_process_apertures_args` | 400 | 0x81904B06 |
| `AMDKFD_IOC_UPDATE_QUEUE` | 0x07 | in | `kfd_ioctl_update_queue_args` | 24 | 0x40184B07 |
| `AMDKFD_IOC_CREATE_EVENT` | 0x08 | in/out | `kfd_ioctl_create_event_args` | 32 | 0xC0204B08 |
| `AMDKFD_IOC_DESTROY_EVENT` | 0x09 | in | `kfd_ioctl_destroy_event_args` | 8 | 0x40084B09 |
| `AMDKFD_IOC_SET_EVENT` | 0x0A | in | `kfd_ioctl_set_event_args` | 8 | 0x40084B0A |
| `AMDKFD_IOC_RESET_EVENT` | 0x0B | in | `kfd_ioctl_reset_event_args` | 8 | 0x40084B0B |
| `AMDKFD_IOC_WAIT_EVENTS` | 0x0C | in/out | `kfd_ioctl_wait_events_args` | 24 | 0xC0184B0C |
| `AMDKFD_IOC_DBG_REGISTER_DEPRECATED` | 0x0D | in | `kfd_ioctl_dbg_register_args` | 8 | 0x40084B0D |
| `AMDKFD_IOC_DBG_UNREGISTER_DEPRECATED` | 0x0E | in | `kfd_ioctl_dbg_unregister_args` | 8 | 0x40084B0E |
| `AMDKFD_IOC_DBG_ADDRESS_WATCH_DEPRECATED` | 0x0F | in | `kfd_ioctl_dbg_address_watch_args` | 16 | 0x40104B0F |
| `AMDKFD_IOC_DBG_WAVE_CONTROL_DEPRECATED` | 0x10 | in | `kfd_ioctl_dbg_wave_control_args` | 16 | 0x40104B10 |
| `AMDKFD_IOC_SET_SCRATCH_BACKING_VA` | 0x11 | in/out | `kfd_ioctl_set_scratch_backing_va_args` | 16 | 0xC0104B11 |
| `AMDKFD_IOC_GET_TILE_CONFIG` | 0x12 | in/out | `kfd_ioctl_get_tile_config_args` | 40 | 0xC0284B12 |
| `AMDKFD_IOC_SET_TRAP_HANDLER` | 0x13 | in | `kfd_ioctl_set_trap_handler_args` | 24 | 0x40184B13 |
| `AMDKFD_IOC_GET_PROCESS_APERTURES_NEW` | 0x14 | in/out | `kfd_ioctl_get_process_apertures_new_args` | 16 | 0xC0104B14 |
| `AMDKFD_IOC_ACQUIRE_VM` | 0x15 | in | `kfd_ioctl_acquire_vm_args` | 8 | 0x40084B15 |
| `AMDKFD_IOC_ALLOC_MEMORY_OF_GPU` | 0x16 | in/out | `kfd_ioctl_alloc_memory_of_gpu_args` | 40 | 0xC0284B16 |
| `AMDKFD_IOC_FREE_MEMORY_OF_GPU` | 0x17 | in | `kfd_ioctl_free_memory_of_gpu_args` | 8 | 0x40084B17 |
| `AMDKFD_IOC_MAP_MEMORY_TO_GPU` | 0x18 | in/out | `kfd_ioctl_map_memory_to_gpu_args` | 24 | 0xC0184B18 |
| `AMDKFD_IOC_UNMAP_MEMORY_FROM_GPU` | 0x19 | in/out | `kfd_ioctl_unmap_memory_from_gpu_args` | 24 | 0xC0184B19 |
| `AMDKFD_IOC_SET_CU_MASK` | 0x1A | in | `kfd_ioctl_set_cu_mask_args` | 16 | 0x40104B1A |
| `AMDKFD_IOC_GET_QUEUE_WAVE_STATE` | 0x1B | in/out | `kfd_ioctl_get_queue_wave_state_args` | 24 | 0xC0184B1B |
| `AMDKFD_IOC_GET_DMABUF_INFO` | 0x1C | in/out | `kfd_ioctl_get_dmabuf_info_args` | 32 | 0xC0204B1C |
| `AMDKFD_IOC_IMPORT_DMABUF` | 0x1D | in/out | `kfd_ioctl_import_dmabuf_args` | 24 | 0xC0184B1D |
| `AMDKFD_IOC_ALLOC_QUEUE_GWS` | 0x1E | in/out | `kfd_ioctl_alloc_queue_gws_args` | 16 | 0xC0104B1E |
| `AMDKFD_IOC_SMI_EVENTS` | 0x1F | in/out | `kfd_ioctl_smi_events_args` | 8 | 0xC0084B1F |
| `AMDKFD_IOC_SVM` | 0x20 | in/out | `kfd_ioctl_svm_args` | 24 | 0xC0184B20 |
| `AMDKFD_IOC_SET_XNACK_MODE` | 0x21 | in/out | `kfd_ioctl_set_xnack_mode_args` | 4 | 0xC0044B21 |
| `AMDKFD_IOC_CRIU_OP` | 0x22 | in/out | `kfd_ioctl_criu_args` | 56 | 0xC0384B22 |
| `AMDKFD_IOC_AVAILABLE_MEMORY` | 0x23 | in/out | `kfd_ioctl_get_available_memory_args` | 16 | 0xC0104B23 |
| `AMDKFD_IOC_EXPORT_DMABUF` | 0x24 | in/out | `kfd_ioctl_export_dmabuf_args` | 16 | 0xC0104B24 |
| `AMDKFD_IOC_RUNTIME_ENABLE` | 0x25 | in/out | `kfd_ioctl_runtime_enable_args` | 16 | 0xC0104B25 |
| `AMDKFD_IOC_DBG_TRAP` | 0x26 | in/out | `kfd_ioctl_dbg_trap_args` | 32 | 0xC0204B26 |
| `AMDKFD_IOC_CREATE_PROCESS` | 0x27 | none | - | 0 | 0x00004B27 |
| `AMDKFD_IOC_PROFILER` | 0x28 | in/out | `kfd_ioctl_profiler_args` | 16 | 0xC0104B28 |

`AMDKFD_COMMAND_START` = 0x01.
`AMDKFD_COMMAND_END` = 0x29.

## Constants

In the order the header defines them. Values are as written in the header.

| Name | Value |
|------|-------|
| `KFD_IOCTL_MAJOR_VERSION` | `1` |
| `KFD_IOCTL_MINOR_VERSION` | `23` |
| `KFD_IOC_QUEUE_TYPE_COMPUTE` | `0x0` |
| `KFD_IOC_QUEUE_TYPE_SDMA` | `0x1` |
| `KFD_IOC_QUEUE_TYPE_COMPUTE_AQL` | `0x2` |
| `KFD_IOC_QUEUE_TYPE_SDMA_XGMI` | `0x3` |
| `KFD_IOC_QUEUE_TYPE_SDMA_BY_ENG_ID` | `0x4` |
| `KFD_MAX_QUEUE_PERCENTAGE` | `100` |
| `KFD_MAX_QUEUE_PRIORITY` | `15` |
| `KFD_MIN_QUEUE_RING_SIZE` | `1024` |
| `KFD_IOC_CACHE_POLICY_COHERENT` | `0` |
| `KFD_IOC_CACHE_POLICY_NONCOHERENT` | `1` |
| `KFD_PROC_FLAG_MFMA_HIGH_PRECISION` | `(1 << 0)` |
| `NUM_OF_SUPPORTED_GPUS` | `7` |
| `MAX_ALLOWED_NUM_POINTS` | `100` |
| `MAX_ALLOWED_AW_BUFF_SIZE` | `4096` |
| `MAX_ALLOWED_WAC_BUFF_SIZE` | `128` |
| `KFD_INVALID_FD` | `0xffffffff` |
| `KFD_IOC_EVENT_SIGNAL` | `0` |
| `KFD_IOC_EVENT_NODECHANGE` | `1` |
| `KFD_IOC_EVENT_DEVICESTATECHANGE` | `2` |
| `KFD_IOC_EVENT_HW_EXCEPTION` | `3` |
| `KFD_IOC_EVENT_SYSTEM_EVENT` | `4` |
| `KFD_IOC_EVENT_DEBUG_EVENT` | `5` |
| `KFD_IOC_EVENT_PROFILE_EVENT` | `6` |
| `KFD_IOC_EVENT_QUEUE_EVENT` | `7` |
| `KFD_IOC_EVENT_MEMORY` | `8` |
| `KFD_IOC_WAIT_RESULT_COMPLETE` | `0` |
| `KFD_IOC_WAIT_RESULT_TIMEOUT` | `1` |
| `KFD_IOC_WAIT_RESULT_FAIL` | `2` |
| `KFD_SIGNAL_EVENT_LIMIT` | `4096` |
| `KFD_HW_EXCEPTION_WHOLE_GPU_RESET` | `0` |
| `KFD_HW_EXCEPTION_PER_ENGINE_RESET` | `1` |
| `KFD_HW_EXCEPTION_GPU_HANG` | `0` |
| `KFD_HW_EXCEPTION_ECC` | `1` |
| `KFD_MEM_ERR_NO_RAS` | `0` |
| `KFD_MEM_ERR_SRAM_ECC` | `1` |
| `KFD_MEM_ERR_POISON_CONSUMED` | `2` |
| `KFD_MEM_ERR_GPU_HANG` | `3` |
| `KFD_IOC_ALLOC_MEM_FLAGS_VRAM` | `(1 << 0)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_GTT` | `(1 << 1)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_USERPTR` | `(1 << 2)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_DOORBELL` | `(1 << 3)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_MMIO_REMAP` | `(1 << 4)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_WRITABLE` | `(1 << 31)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_EXECUTABLE` | `(1 << 30)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_PUBLIC` | `(1 << 29)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_NO_SUBSTITUTE` | `(1 << 28)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_AQL_QUEUE_MEM` | `(1 << 27)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_COHERENT` | `(1 << 26)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_UNCACHED` | `(1 << 25)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_EXT_COHERENT` | `(1 << 24)` |
| `KFD_IOC_ALLOC_MEM_FLAGS_CONTIGUOUS` | `(1 << 23)` |
| `KFD_SMI_EVENT_MSG_SIZE` | `96` |
| `KFD_IOCTL_SVM_FLAG_HOST_ACCESS` | `0x00000001` |
| `KFD_IOCTL_SVM_FLAG_COHERENT` | `0x00000002` |
| `KFD_IOCTL_SVM_FLAG_HIVE_LOCAL` | `0x00000004` |
| `KFD_IOCTL_SVM_FLAG_GPU_RO` | `0x00000008` |
| `KFD_IOCTL_SVM_FLAG_GPU_EXEC` | `0x00000010` |
| `KFD_IOCTL_SVM_FLAG_GPU_READ_MOSTLY` | `0x00000020` |
| `KFD_IOCTL_SVM_FLAG_GPU_ALWAYS_MAPPED` | `0x00000040` |
| `KFD_IOCTL_SVM_FLAG_EXT_COHERENT` | `0x00000080` |
| `KFD_EC_MASK_QUEUE` | `(KFD_EC_MASK(EC_QUEUE_WAVE_ABORT) | KFD_EC_MASK(EC_QUEUE_WAVE_TRAP) | KFD_EC_MASK(EC_QUEUE_WAVE_MATH_ERROR) | KFD_EC_MASK(EC_QUEUE_WAVE_ILLEGAL_INSTRUCTION) | KFD_EC_MASK(EC_QUEUE_WAVE_MEMORY_VIOLATION) | KFD_EC_MASK(EC_QUEUE_WAVE_APERTURE_VIOLATION) | KFD_EC_MASK(EC_QUEUE_PACKET_DISPATCH_DIM_INVALID) | KFD_EC_MASK(EC_QUEUE_PACKET_DISPATCH_GROUP_SEGMENT_SIZE_INVALID) | KFD_EC_MASK(EC_QUEUE_PACKET_DISPATCH_CODE_INVALID) | KFD_EC_MASK(EC_QUEUE_PACKET_RESERVED) | KFD_EC_MASK(EC_QUEUE_PACKET_UNSUPPORTED) | KFD_EC_MASK(EC_QUEUE_PACKET_DISPATCH_WORK_GROUP_SIZE_INVALID) | KFD_EC_MASK(EC_QUEUE_PACKET_DISPATCH_REGISTER_INVALID) | KFD_EC_MASK(EC_QUEUE_PACKET_VENDOR_UNSUPPORTED) | KFD_EC_MASK(EC_QUEUE_PREEMPTION_ERROR) | KFD_EC_MASK(EC_QUEUE_NEW))` |
| `KFD_EC_MASK_DEVICE` | `(KFD_EC_MASK(EC_DEVICE_QUEUE_DELETE) | KFD_EC_MASK(EC_DEVICE_RAS_ERROR) | KFD_EC_MASK(EC_DEVICE_FATAL_HALT) | KFD_EC_MASK(EC_DEVICE_MEMORY_VIOLATION) | KFD_EC_MASK(EC_DEVICE_NEW))` |
| `KFD_EC_MASK_PROCESS` | `(KFD_EC_MASK(EC_PROCESS_RUNTIME) | KFD_EC_MASK(EC_PROCESS_DEVICE_REMOVE))` |
| `KFD_EC_MASK_PACKET` | `(KFD_EC_MASK(EC_QUEUE_PACKET_DISPATCH_DIM_INVALID) | KFD_EC_MASK(EC_QUEUE_PACKET_DISPATCH_GROUP_SEGMENT_SIZE_INVALID) | KFD_EC_MASK(EC_QUEUE_PACKET_DISPATCH_CODE_INVALID) | KFD_EC_MASK(EC_QUEUE_PACKET_RESERVED) | KFD_EC_MASK(EC_QUEUE_PACKET_UNSUPPORTED) | KFD_EC_MASK(EC_QUEUE_PACKET_DISPATCH_WORK_GROUP_SIZE_INVALID) | KFD_EC_MASK(EC_QUEUE_PACKET_DISPATCH_REGISTER_INVALID) | KFD_EC_MASK(EC_QUEUE_PACKET_VENDOR_UNSUPPORTED))` |
| `KFD_RUNTIME_ENABLE_MODE_ENABLE_MASK` | `1` |
| `KFD_RUNTIME_ENABLE_MODE_TTMP_SAVE_MASK` | `2` |
| `KFD_DBG_QUEUE_ERROR_BIT` | `30` |
| `KFD_DBG_QUEUE_INVALID_BIT` | `31` |
| `KFD_DBG_QUEUE_ERROR_MASK` | `(1 << KFD_DBG_QUEUE_ERROR_BIT)` |
| `KFD_DBG_QUEUE_INVALID_MASK` | `(1 << KFD_DBG_QUEUE_INVALID_BIT)` |
| `KFD_IOC_PROFILER_VERSION_NUM` | `1` |
| `AMDKFD_COMMAND_START` | `0x01` |
| `AMDKFD_COMMAND_END` | `0x29` |

## Enumerations

### enum `kfd_smi_event`

| Name | Value |
|------|------:|
| `KFD_SMI_EVENT_NONE` | 0 (0x0) |
| `KFD_SMI_EVENT_VMFAULT` | 1 (0x1) |
| `KFD_SMI_EVENT_THERMAL_THROTTLE` | 2 (0x2) |
| `KFD_SMI_EVENT_GPU_PRE_RESET` | 3 (0x3) |
| `KFD_SMI_EVENT_GPU_POST_RESET` | 4 (0x4) |
| `KFD_SMI_EVENT_MIGRATE_START` | 5 (0x5) |
| `KFD_SMI_EVENT_MIGRATE_END` | 6 (0x6) |
| `KFD_SMI_EVENT_PAGE_FAULT_START` | 7 (0x7) |
| `KFD_SMI_EVENT_PAGE_FAULT_END` | 8 (0x8) |
| `KFD_SMI_EVENT_QUEUE_EVICTION` | 9 (0x9) |
| `KFD_SMI_EVENT_QUEUE_RESTORE` | 10 (0xA) |
| `KFD_SMI_EVENT_UNMAP_FROM_GPU` | 11 (0xB) |
| `KFD_SMI_EVENT_PROCESS_START` | 12 (0xC) |
| `KFD_SMI_EVENT_PROCESS_END` | 13 (0xD) |
| `KFD_SMI_EVENT_ALL_PROCESS` | 64 (0x40) |

### enum `KFD_MIGRATE_TRIGGERS`

| Name | Value |
|------|------:|
| `KFD_MIGRATE_TRIGGER_PREFETCH` | 0 (0x0) |
| `KFD_MIGRATE_TRIGGER_PAGEFAULT_GPU` | 1 (0x1) |
| `KFD_MIGRATE_TRIGGER_PAGEFAULT_CPU` | 2 (0x2) |
| `KFD_MIGRATE_TRIGGER_TTM_EVICTION` | 3 (0x3) |

### enum `KFD_QUEUE_EVICTION_TRIGGERS`

| Name | Value |
|------|------:|
| `KFD_QUEUE_EVICTION_TRIGGER_SVM` | 0 (0x0) |
| `KFD_QUEUE_EVICTION_TRIGGER_USERPTR` | 1 (0x1) |
| `KFD_QUEUE_EVICTION_TRIGGER_TTM` | 2 (0x2) |
| `KFD_QUEUE_EVICTION_TRIGGER_SUSPEND` | 3 (0x3) |
| `KFD_QUEUE_EVICTION_CRIU_CHECKPOINT` | 4 (0x4) |
| `KFD_QUEUE_EVICTION_CRIU_RESTORE` | 5 (0x5) |

### enum `KFD_SVM_UNMAP_TRIGGERS`

| Name | Value |
|------|------:|
| `KFD_SVM_UNMAP_TRIGGER_MMU_NOTIFY` | 0 (0x0) |
| `KFD_SVM_UNMAP_TRIGGER_MMU_NOTIFY_MIGRATE` | 1 (0x1) |
| `KFD_SVM_UNMAP_TRIGGER_UNMAP_FROM_CPU` | 2 (0x2) |

### enum `kfd_criu_op`

| Name | Value |
|------|------:|
| `KFD_CRIU_OP_PROCESS_INFO` | 0 (0x0) |
| `KFD_CRIU_OP_CHECKPOINT` | 1 (0x1) |
| `KFD_CRIU_OP_UNPAUSE` | 2 (0x2) |
| `KFD_CRIU_OP_RESTORE` | 3 (0x3) |
| `KFD_CRIU_OP_RESUME` | 4 (0x4) |

### enum `kfd_mmio_remap`

| Name | Value |
|------|------:|
| `KFD_MMIO_REMAP_HDP_MEM_FLUSH_CNTL` | 0 (0x0) |
| `KFD_MMIO_REMAP_HDP_REG_FLUSH_CNTL` | 4 (0x4) |

### enum `kfd_ioctl_svm_op`

| Name | Value |
|------|------:|
| `KFD_IOCTL_SVM_OP_SET_ATTR` | 0 (0x0) |
| `KFD_IOCTL_SVM_OP_GET_ATTR` | 1 (0x1) |

### enum `kfd_ioctl_svm_location`

| Name | Value |
|------|------:|
| `KFD_IOCTL_SVM_LOCATION_SYSMEM` | 0 (0x0) |
| `KFD_IOCTL_SVM_LOCATION_UNDEFINED` | 4294967295 (0xFFFFFFFF) |

### enum `kfd_ioctl_svm_attr_type`

| Name | Value |
|------|------:|
| `KFD_IOCTL_SVM_ATTR_PREFERRED_LOC` | 0 (0x0) |
| `KFD_IOCTL_SVM_ATTR_PREFETCH_LOC` | 1 (0x1) |
| `KFD_IOCTL_SVM_ATTR_ACCESS` | 2 (0x2) |
| `KFD_IOCTL_SVM_ATTR_ACCESS_IN_PLACE` | 3 (0x3) |
| `KFD_IOCTL_SVM_ATTR_NO_ACCESS` | 4 (0x4) |
| `KFD_IOCTL_SVM_ATTR_SET_FLAGS` | 5 (0x5) |
| `KFD_IOCTL_SVM_ATTR_CLR_FLAGS` | 6 (0x6) |
| `KFD_IOCTL_SVM_ATTR_GRANULARITY` | 7 (0x7) |

### enum `kfd_dbg_trap_override_mode`

| Name | Value |
|------|------:|
| `KFD_DBG_TRAP_OVERRIDE_OR` | 0 (0x0) |
| `KFD_DBG_TRAP_OVERRIDE_REPLACE` | 1 (0x1) |

### enum `kfd_dbg_trap_mask`

| Name | Value |
|------|------:|
| `KFD_DBG_TRAP_MASK_FP_INVALID` | 1 (0x1) |
| `KFD_DBG_TRAP_MASK_FP_INPUT_DENORMAL` | 2 (0x2) |
| `KFD_DBG_TRAP_MASK_FP_DIVIDE_BY_ZERO` | 4 (0x4) |
| `KFD_DBG_TRAP_MASK_FP_OVERFLOW` | 8 (0x8) |
| `KFD_DBG_TRAP_MASK_FP_UNDERFLOW` | 16 (0x10) |
| `KFD_DBG_TRAP_MASK_FP_INEXACT` | 32 (0x20) |
| `KFD_DBG_TRAP_MASK_INT_DIVIDE_BY_ZERO` | 64 (0x40) |
| `KFD_DBG_TRAP_MASK_DBG_ADDRESS_WATCH` | 128 (0x80) |
| `KFD_DBG_TRAP_MASK_DBG_MEMORY_VIOLATION` | 256 (0x100) |
| `KFD_DBG_TRAP_MASK_TRAP_ON_WAVE_START` | 1073741824 (0x40000000) |
| `KFD_DBG_TRAP_MASK_TRAP_ON_WAVE_END` | 2147483648 (0x80000000) |

### enum `kfd_dbg_trap_wave_launch_mode`

| Name | Value |
|------|------:|
| `KFD_DBG_TRAP_WAVE_LAUNCH_MODE_NORMAL` | 0 (0x0) |
| `KFD_DBG_TRAP_WAVE_LAUNCH_MODE_HALT` | 1 (0x1) |
| `KFD_DBG_TRAP_WAVE_LAUNCH_MODE_DEBUG` | 3 (0x3) |

### enum `kfd_dbg_trap_address_watch_mode`

| Name | Value |
|------|------:|
| `KFD_DBG_TRAP_ADDRESS_WATCH_MODE_READ` | 0 (0x0) |
| `KFD_DBG_TRAP_ADDRESS_WATCH_MODE_NONREAD` | 1 (0x1) |
| `KFD_DBG_TRAP_ADDRESS_WATCH_MODE_ATOMIC` | 2 (0x2) |
| `KFD_DBG_TRAP_ADDRESS_WATCH_MODE_ALL` | 3 (0x3) |

### enum `kfd_dbg_trap_flags`

| Name | Value |
|------|------:|
| `KFD_DBG_TRAP_FLAG_SINGLE_MEM_OP` | 1 (0x1) |
| `KFD_DBG_TRAP_FLAG_SINGLE_ALU_OP` | 2 (0x2) |
| `KFD_DBG_TRAP_FLAG_LDS_OUT_OF_ADDR_RANGE` | 4 (0x4) |

### enum `kfd_dbg_trap_exception_code`

| Name | Value |
|------|------:|
| `EC_NONE` | 0 (0x0) |
| `EC_QUEUE_WAVE_ABORT` | 1 (0x1) |
| `EC_QUEUE_WAVE_TRAP` | 2 (0x2) |
| `EC_QUEUE_WAVE_MATH_ERROR` | 3 (0x3) |
| `EC_QUEUE_WAVE_ILLEGAL_INSTRUCTION` | 4 (0x4) |
| `EC_QUEUE_WAVE_MEMORY_VIOLATION` | 5 (0x5) |
| `EC_QUEUE_WAVE_APERTURE_VIOLATION` | 6 (0x6) |
| `EC_QUEUE_PACKET_DISPATCH_DIM_INVALID` | 16 (0x10) |
| `EC_QUEUE_PACKET_DISPATCH_GROUP_SEGMENT_SIZE_INVALID` | 17 (0x11) |
| `EC_QUEUE_PACKET_DISPATCH_CODE_INVALID` | 18 (0x12) |
| `EC_QUEUE_PACKET_RESERVED` | 19 (0x13) |
| `EC_QUEUE_PACKET_UNSUPPORTED` | 20 (0x14) |
| `EC_QUEUE_PACKET_DISPATCH_WORK_GROUP_SIZE_INVALID` | 21 (0x15) |
| `EC_QUEUE_PACKET_DISPATCH_REGISTER_INVALID` | 22 (0x16) |
| `EC_QUEUE_PACKET_VENDOR_UNSUPPORTED` | 23 (0x17) |
| `EC_QUEUE_PREEMPTION_ERROR` | 30 (0x1E) |
| `EC_QUEUE_NEW` | 31 (0x1F) |
| `EC_DEVICE_QUEUE_DELETE` | 32 (0x20) |
| `EC_DEVICE_MEMORY_VIOLATION` | 33 (0x21) |
| `EC_DEVICE_RAS_ERROR` | 34 (0x22) |
| `EC_DEVICE_FATAL_HALT` | 35 (0x23) |
| `EC_DEVICE_NEW` | 36 (0x24) |
| `EC_PROCESS_RUNTIME` | 48 (0x30) |
| `EC_PROCESS_DEVICE_REMOVE` | 49 (0x31) |
| `EC_MAX` | 50 (0x32) |

### enum `kfd_dbg_runtime_state`

| Name | Value |
|------|------:|
| `DEBUG_RUNTIME_STATE_DISABLED` | 0 (0x0) |
| `DEBUG_RUNTIME_STATE_ENABLED` | 1 (0x1) |
| `DEBUG_RUNTIME_STATE_ENABLED_BUSY` | 2 (0x2) |
| `DEBUG_RUNTIME_STATE_ENABLED_ERROR` | 3 (0x3) |

### enum `kfd_dbg_trap_operations`

| Name | Value |
|------|------:|
| `KFD_IOC_DBG_TRAP_ENABLE` | 0 (0x0) |
| `KFD_IOC_DBG_TRAP_DISABLE` | 1 (0x1) |
| `KFD_IOC_DBG_TRAP_SEND_RUNTIME_EVENT` | 2 (0x2) |
| `KFD_IOC_DBG_TRAP_SET_EXCEPTIONS_ENABLED` | 3 (0x3) |
| `KFD_IOC_DBG_TRAP_SET_WAVE_LAUNCH_OVERRIDE` | 4 (0x4) |
| `KFD_IOC_DBG_TRAP_SET_WAVE_LAUNCH_MODE` | 5 (0x5) |
| `KFD_IOC_DBG_TRAP_SUSPEND_QUEUES` | 6 (0x6) |
| `KFD_IOC_DBG_TRAP_RESUME_QUEUES` | 7 (0x7) |
| `KFD_IOC_DBG_TRAP_SET_NODE_ADDRESS_WATCH` | 8 (0x8) |
| `KFD_IOC_DBG_TRAP_CLEAR_NODE_ADDRESS_WATCH` | 9 (0x9) |
| `KFD_IOC_DBG_TRAP_SET_FLAGS` | 10 (0xA) |
| `KFD_IOC_DBG_TRAP_QUERY_DEBUG_EVENT` | 11 (0xB) |
| `KFD_IOC_DBG_TRAP_QUERY_EXCEPTION_INFO` | 12 (0xC) |
| `KFD_IOC_DBG_TRAP_GET_QUEUE_SNAPSHOT` | 13 (0xD) |
| `KFD_IOC_DBG_TRAP_GET_DEVICE_SNAPSHOT` | 14 (0xE) |

### enum `kfd_profiler_ops`

| Name | Value |
|------|------:|
| `KFD_IOC_PROFILER_PMC` | 0 (0x0) |
| `KFD_IOC_PROFILER_VERSION` | 2 (0x2) |
| `KFD_IOC_PROFILER_PTL_CONTROL` | 3 (0x3) |

## Structures

### struct `kfd_ioctl_get_version_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `major_version` |
| 0x004 | 4 | __u32 | `minor_version` |

### struct `kfd_ioctl_create_queue_args` (96 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `ring_base_address` |
| 0x008 | 8 | __u64 | `write_pointer_address` |
| 0x010 | 8 | __u64 | `read_pointer_address` |
| 0x018 | 8 | __u64 | `doorbell_offset` |
| 0x020 | 4 | __u32 | `ring_size` |
| 0x024 | 4 | __u32 | `gpu_id` |
| 0x028 | 4 | __u32 | `queue_type` |
| 0x02C | 4 | __u32 | `queue_percentage` |
| 0x030 | 4 | __u32 | `queue_priority` |
| 0x034 | 4 | __u32 | `queue_id` |
| 0x038 | 8 | __u64 | `eop_buffer_address` |
| 0x040 | 8 | __u64 | `eop_buffer_size` |
| 0x048 | 8 | __u64 | `ctx_save_restore_address` |
| 0x050 | 4 | __u32 | `ctx_save_restore_size` |
| 0x054 | 4 | __u32 | `ctl_stack_size` |
| 0x058 | 4 | __u32 | `sdma_engine_id` |
| 0x05C | 4 | __u32 | `metadata_ring_size` |

### struct `kfd_ioctl_destroy_queue_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `queue_id` |
| 0x004 | 4 | __u32 | `pad` |

### struct `kfd_ioctl_update_queue_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `ring_base_address` |
| 0x008 | 4 | __u32 | `queue_id` |
| 0x00C | 4 | __u32 | `ring_size` |
| 0x010 | 4 | __u32 | `queue_percentage` |
| 0x014 | 4 | __u32 | `queue_priority` |

### struct `kfd_ioctl_set_cu_mask_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `queue_id` |
| 0x004 | 4 | __u32 | `num_cu_mask` |
| 0x008 | 8 | __u64 | `cu_mask_ptr` |

### struct `kfd_ioctl_get_queue_wave_state_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `ctl_stack_address` |
| 0x008 | 4 | __u32 | `ctl_stack_used_size` |
| 0x00C | 4 | __u32 | `save_area_used_size` |
| 0x010 | 4 | __u32 | `queue_id` |
| 0x014 | 4 | __u32 | `pad` |

### struct `kfd_ioctl_get_available_memory_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `available` |
| 0x008 | 4 | __u32 | `gpu_id` |
| 0x00C | 4 | __u32 | `pad` |

### struct `kfd_dbg_device_info_entry` (128 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `exception_status` |
| 0x008 | 8 | __u64 | `lds_base` |
| 0x010 | 8 | __u64 | `lds_limit` |
| 0x018 | 8 | __u64 | `scratch_base` |
| 0x020 | 8 | __u64 | `scratch_limit` |
| 0x028 | 8 | __u64 | `gpuvm_base` |
| 0x030 | 8 | __u64 | `gpuvm_limit` |
| 0x038 | 4 | __u32 | `gpu_id` |
| 0x03C | 4 | __u32 | `location_id` |
| 0x040 | 4 | __u32 | `vendor_id` |
| 0x044 | 4 | __u32 | `device_id` |
| 0x048 | 4 | __u32 | `revision_id` |
| 0x04C | 4 | __u32 | `subsystem_vendor_id` |
| 0x050 | 4 | __u32 | `subsystem_device_id` |
| 0x054 | 4 | __u32 | `fw_version` |
| 0x058 | 4 | __u32 | `gfx_target_version` |
| 0x05C | 4 | __u32 | `simd_count` |
| 0x060 | 4 | __u32 | `max_waves_per_simd` |
| 0x064 | 4 | __u32 | `array_count` |
| 0x068 | 4 | __u32 | `simd_arrays_per_engine` |
| 0x06C | 4 | __u32 | `num_xcc` |
| 0x070 | 4 | __u32 | `capability` |
| 0x074 | 4 | __u32 | `debug_prop` |
| 0x078 | 4 | __u32 | `capability2` |
| 0x07C | 4 | __u32 | `pad` |

### struct `kfd_ioctl_set_memory_policy_args` (32 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `alternate_aperture_base` |
| 0x008 | 8 | __u64 | `alternate_aperture_size` |
| 0x010 | 4 | __u32 | `gpu_id` |
| 0x014 | 4 | __u32 | `default_policy` |
| 0x018 | 4 | __u32 | `alternate_policy` |
| 0x01C | 4 | __u32 | `misc_process_flag` |

### struct `kfd_ioctl_get_clock_counters_args` (40 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `gpu_clock_counter` |
| 0x008 | 8 | __u64 | `cpu_clock_counter` |
| 0x010 | 8 | __u64 | `system_clock_counter` |
| 0x018 | 8 | __u64 | `system_clock_freq` |
| 0x020 | 4 | __u32 | `gpu_id` |
| 0x024 | 4 | __u32 | `pad` |

### struct `kfd_process_device_apertures` (56 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `lds_base` |
| 0x008 | 8 | __u64 | `lds_limit` |
| 0x010 | 8 | __u64 | `scratch_base` |
| 0x018 | 8 | __u64 | `scratch_limit` |
| 0x020 | 8 | __u64 | `gpuvm_base` |
| 0x028 | 8 | __u64 | `gpuvm_limit` |
| 0x030 | 4 | __u32 | `gpu_id` |
| 0x034 | 4 | __u32 | `pad` |

### struct `kfd_ioctl_get_process_apertures_args` (400 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 392 | struct kfd_process_device_apertures[7] | `process_apertures` |
| 0x188 | 4 | __u32 | `num_of_nodes` |
| 0x18C | 4 | __u32 | `pad` |

### struct `kfd_ioctl_get_process_apertures_new_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `kfd_process_device_apertures_ptr` |
| 0x008 | 4 | __u32 | `num_of_nodes` |
| 0x00C | 4 | __u32 | `pad` |

### struct `kfd_ioctl_dbg_register_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `gpu_id` |
| 0x004 | 4 | __u32 | `pad` |

### struct `kfd_ioctl_dbg_unregister_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `gpu_id` |
| 0x004 | 4 | __u32 | `pad` |

### struct `kfd_ioctl_dbg_address_watch_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `content_ptr` |
| 0x008 | 4 | __u32 | `gpu_id` |
| 0x00C | 4 | __u32 | `buf_size_in_bytes` |

### struct `kfd_ioctl_dbg_wave_control_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `content_ptr` |
| 0x008 | 4 | __u32 | `gpu_id` |
| 0x00C | 4 | __u32 | `buf_size_in_bytes` |

### struct `kfd_ioctl_create_event_args` (32 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `event_page_offset` |
| 0x008 | 4 | __u32 | `event_trigger_data` |
| 0x00C | 4 | __u32 | `event_type` |
| 0x010 | 4 | __u32 | `auto_reset` |
| 0x014 | 4 | __u32 | `node_id` |
| 0x018 | 4 | __u32 | `event_id` |
| 0x01C | 4 | __u32 | `event_slot_index` |

### struct `kfd_ioctl_destroy_event_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `event_id` |
| 0x004 | 4 | __u32 | `pad` |

### struct `kfd_ioctl_set_event_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `event_id` |
| 0x004 | 4 | __u32 | `pad` |

### struct `kfd_ioctl_reset_event_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `event_id` |
| 0x004 | 4 | __u32 | `pad` |

### struct `kfd_memory_exception_failure` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `NotPresent` |
| 0x004 | 4 | __u32 | `ReadOnly` |
| 0x008 | 4 | __u32 | `NoExecute` |
| 0x00C | 4 | __u32 | `imprecise` |

### struct `kfd_hsa_memory_exception_data` (32 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 16 | struct kfd_memory_exception_failure | `failure` |
| 0x000 | 4 | __u32 | `failure.NotPresent` |
| 0x004 | 4 | __u32 | `failure.ReadOnly` |
| 0x008 | 4 | __u32 | `failure.NoExecute` |
| 0x00C | 4 | __u32 | `failure.imprecise` |
| 0x010 | 8 | __u64 | `va` |
| 0x018 | 4 | __u32 | `gpu_id` |
| 0x01C | 4 | __u32 | `ErrorType` |

### struct `kfd_hsa_hw_exception_data` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `reset_type` |
| 0x004 | 4 | __u32 | `reset_cause` |
| 0x008 | 4 | __u32 | `memory_lost` |
| 0x00C | 4 | __u32 | `gpu_id` |

### struct `kfd_hsa_signal_event_data` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `last_event_age` |

### struct `kfd_event_data` (48 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 32 | struct kfd_hsa_memory_exception_data | `memory_exception_data` |
| 0x000 | 16 | struct kfd_memory_exception_failure | `memory_exception_data.failure` |
| 0x000 | 4 | __u32 | `memory_exception_data.failure.NotPresent` |
| 0x004 | 4 | __u32 | `memory_exception_data.failure.ReadOnly` |
| 0x008 | 4 | __u32 | `memory_exception_data.failure.NoExecute` |
| 0x00C | 4 | __u32 | `memory_exception_data.failure.imprecise` |
| 0x010 | 8 | __u64 | `memory_exception_data.va` |
| 0x018 | 4 | __u32 | `memory_exception_data.gpu_id` |
| 0x01C | 4 | __u32 | `memory_exception_data.ErrorType` |
| 0x000 | 16 | struct kfd_hsa_hw_exception_data | `hw_exception_data` |
| 0x000 | 4 | __u32 | `hw_exception_data.reset_type` |
| 0x004 | 4 | __u32 | `hw_exception_data.reset_cause` |
| 0x008 | 4 | __u32 | `hw_exception_data.memory_lost` |
| 0x00C | 4 | __u32 | `hw_exception_data.gpu_id` |
| 0x000 | 8 | struct kfd_hsa_signal_event_data | `signal_event_data` |
| 0x000 | 8 | __u64 | `signal_event_data.last_event_age` |
| 0x020 | 8 | __u64 | `kfd_event_data_ext` |
| 0x028 | 4 | __u32 | `event_id` |
| 0x02C | 4 | __u32 | `pad` |

### struct `kfd_ioctl_wait_events_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `events_ptr` |
| 0x008 | 4 | __u32 | `num_events` |
| 0x00C | 4 | __u32 | `wait_for_all` |
| 0x010 | 4 | __u32 | `timeout` |
| 0x014 | 4 | __u32 | `wait_result` |

### struct `kfd_ioctl_set_scratch_backing_va_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `va_addr` |
| 0x008 | 4 | __u32 | `gpu_id` |
| 0x00C | 4 | __u32 | `pad` |

### struct `kfd_ioctl_get_tile_config_args` (40 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `tile_config_ptr` |
| 0x008 | 8 | __u64 | `macro_tile_config_ptr` |
| 0x010 | 4 | __u32 | `num_tile_configs` |
| 0x014 | 4 | __u32 | `num_macro_tile_configs` |
| 0x018 | 4 | __u32 | `gpu_id` |
| 0x01C | 4 | __u32 | `gb_addr_config` |
| 0x020 | 4 | __u32 | `num_banks` |
| 0x024 | 4 | __u32 | `num_ranks` |

### struct `kfd_ioctl_set_trap_handler_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `tba_addr` |
| 0x008 | 8 | __u64 | `tma_addr` |
| 0x010 | 4 | __u32 | `gpu_id` |
| 0x014 | 4 | __u32 | `pad` |

### struct `kfd_ioctl_acquire_vm_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `drm_fd` |
| 0x004 | 4 | __u32 | `gpu_id` |

### struct `kfd_ioctl_alloc_memory_of_gpu_args` (40 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `va_addr` |
| 0x008 | 8 | __u64 | `size` |
| 0x010 | 8 | __u64 | `handle` |
| 0x018 | 8 | __u64 | `mmap_offset` |
| 0x020 | 4 | __u32 | `gpu_id` |
| 0x024 | 4 | __u32 | `flags` |

### struct `kfd_ioctl_free_memory_of_gpu_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `handle` |

### struct `kfd_ioctl_map_memory_to_gpu_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `handle` |
| 0x008 | 8 | __u64 | `device_ids_array_ptr` |
| 0x010 | 4 | __u32 | `n_devices` |
| 0x014 | 4 | __u32 | `n_success` |

### struct `kfd_ioctl_unmap_memory_from_gpu_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `handle` |
| 0x008 | 8 | __u64 | `device_ids_array_ptr` |
| 0x010 | 4 | __u32 | `n_devices` |
| 0x014 | 4 | __u32 | `n_success` |

### struct `kfd_ioctl_alloc_queue_gws_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `queue_id` |
| 0x004 | 4 | __u32 | `num_gws` |
| 0x008 | 4 | __u32 | `first_gws` |
| 0x00C | 4 | __u32 | `pad` |

### struct `kfd_ioctl_get_dmabuf_info_args` (32 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `size` |
| 0x008 | 8 | __u64 | `metadata_ptr` |
| 0x010 | 4 | __u32 | `metadata_size` |
| 0x014 | 4 | __u32 | `gpu_id` |
| 0x018 | 4 | __u32 | `flags` |
| 0x01C | 4 | __u32 | `dmabuf_fd` |

### struct `kfd_ioctl_import_dmabuf_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `va_addr` |
| 0x008 | 8 | __u64 | `handle` |
| 0x010 | 4 | __u32 | `gpu_id` |
| 0x014 | 4 | __u32 | `dmabuf_fd` |

### struct `kfd_ioctl_export_dmabuf_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `handle` |
| 0x008 | 4 | __u32 | `flags` |
| 0x00C | 4 | __u32 | `dmabuf_fd` |

### struct `kfd_ioctl_smi_events_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `gpuid` |
| 0x004 | 4 | __u32 | `anon_fd` |

### struct `kfd_ioctl_criu_args` (56 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `devices` |
| 0x008 | 8 | __u64 | `bos` |
| 0x010 | 8 | __u64 | `priv_data` |
| 0x018 | 8 | __u64 | `priv_data_size` |
| 0x020 | 4 | __u32 | `num_devices` |
| 0x024 | 4 | __u32 | `num_bos` |
| 0x028 | 4 | __u32 | `num_objects` |
| 0x02C | 4 | __u32 | `pid` |
| 0x030 | 4 | __u32 | `op` |

### struct `kfd_criu_device_bucket` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `user_gpu_id` |
| 0x004 | 4 | __u32 | `actual_gpu_id` |
| 0x008 | 4 | __u32 | `drm_fd` |
| 0x00C | 4 | __u32 | `pad` |

### struct `kfd_criu_bo_bucket` (48 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `addr` |
| 0x008 | 8 | __u64 | `size` |
| 0x010 | 8 | __u64 | `offset` |
| 0x018 | 8 | __u64 | `restored_offset` |
| 0x020 | 4 | __u32 | `gpu_id` |
| 0x024 | 4 | __u32 | `alloc_flags` |
| 0x028 | 4 | __u32 | `dmabuf_fd` |
| 0x02C | 4 | __u32 | `pad` |

### struct `kfd_ioctl_svm_attribute` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `type` |
| 0x004 | 4 | __u32 | `value` |

### struct `kfd_ioctl_svm_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `start_addr` |
| 0x008 | 8 | __u64 | `size` |
| 0x010 | 4 | __u32 | `op` |
| 0x014 | 4 | __u32 | `nattr` |
| 0x018 | 0 | struct kfd_ioctl_svm_attribute[] | `attrs` |
| 0x018 | 4 | __u32 | `attrs.type` |
| 0x01C | 4 | __u32 | `attrs.value` |

### struct `kfd_ioctl_set_xnack_mode_args` (4 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __s32 | `xnack_enabled` |

### struct `kfd_runtime_info` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `r_debug` |
| 0x008 | 4 | __u32 | `runtime_state` |
| 0x00C | 4 | __u32 | `ttmp_setup` |

### struct `kfd_ioctl_runtime_enable_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `r_debug` |
| 0x008 | 4 | __u32 | `mode_mask` |
| 0x00C | 4 | __u32 | `capabilities_mask` |

### struct `kfd_queue_snapshot_entry` (64 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `exception_status` |
| 0x008 | 8 | __u64 | `ring_base_address` |
| 0x010 | 8 | __u64 | `write_pointer_address` |
| 0x018 | 8 | __u64 | `read_pointer_address` |
| 0x020 | 8 | __u64 | `ctx_save_restore_address` |
| 0x028 | 4 | __u32 | `queue_id` |
| 0x02C | 4 | __u32 | `gpu_id` |
| 0x030 | 4 | __u32 | `ring_size` |
| 0x034 | 4 | __u32 | `queue_type` |
| 0x038 | 4 | __u32 | `ctx_save_restore_area_size` |
| 0x03C | 4 | __u32 | `reserved` |

### struct `kfd_context_save_area_header` (40 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 16 | struct | `wave_state` |
| 0x000 | 4 | __u32 | `wave_state.control_stack_offset` |
| 0x004 | 4 | __u32 | `wave_state.control_stack_size` |
| 0x008 | 4 | __u32 | `wave_state.wave_state_offset` |
| 0x00C | 4 | __u32 | `wave_state.wave_state_size` |
| 0x010 | 4 | __u32 | `debug_offset` |
| 0x014 | 4 | __u32 | `debug_size` |
| 0x018 | 8 | __u64 | `err_payload_addr` |
| 0x020 | 4 | __u32 | `err_event_id` |
| 0x024 | 4 | __u32 | `reserved1` |

### struct `kfd_ioctl_dbg_trap_enable_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `exception_mask` |
| 0x008 | 8 | __u64 | `rinfo_ptr` |
| 0x010 | 4 | __u32 | `rinfo_size` |
| 0x014 | 4 | __u32 | `dbg_fd` |

### struct `kfd_ioctl_dbg_trap_send_runtime_event_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `exception_mask` |
| 0x008 | 4 | __u32 | `gpu_id` |
| 0x00C | 4 | __u32 | `queue_id` |

### struct `kfd_ioctl_dbg_trap_set_exceptions_enabled_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `exception_mask` |

### struct `kfd_ioctl_dbg_trap_set_wave_launch_override_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `override_mode` |
| 0x004 | 4 | __u32 | `enable_mask` |
| 0x008 | 4 | __u32 | `support_request_mask` |
| 0x00C | 4 | __u32 | `pad` |

### struct `kfd_ioctl_dbg_trap_set_wave_launch_mode_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `launch_mode` |
| 0x004 | 4 | __u32 | `pad` |

### struct `kfd_ioctl_dbg_trap_suspend_queues_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `exception_mask` |
| 0x008 | 8 | __u64 | `queue_array_ptr` |
| 0x010 | 4 | __u32 | `num_queues` |
| 0x014 | 4 | __u32 | `grace_period` |

### struct `kfd_ioctl_dbg_trap_resume_queues_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `queue_array_ptr` |
| 0x008 | 4 | __u32 | `num_queues` |
| 0x00C | 4 | __u32 | `pad` |

### struct `kfd_ioctl_dbg_trap_set_node_address_watch_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `address` |
| 0x008 | 4 | __u32 | `mode` |
| 0x00C | 4 | __u32 | `mask` |
| 0x010 | 4 | __u32 | `gpu_id` |
| 0x014 | 4 | __u32 | `id` |

### struct `kfd_ioctl_dbg_trap_clear_node_address_watch_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `gpu_id` |
| 0x004 | 4 | __u32 | `id` |

### struct `kfd_ioctl_dbg_trap_set_flags_args` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `flags` |
| 0x004 | 4 | __u32 | `pad` |

### struct `kfd_ioctl_dbg_trap_query_debug_event_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `exception_mask` |
| 0x008 | 4 | __u32 | `gpu_id` |
| 0x00C | 4 | __u32 | `queue_id` |

### struct `kfd_ioctl_dbg_trap_query_exception_info_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `info_ptr` |
| 0x008 | 4 | __u32 | `info_size` |
| 0x00C | 4 | __u32 | `source_id` |
| 0x010 | 4 | __u32 | `exception_code` |
| 0x014 | 4 | __u32 | `clear_exception` |

### struct `kfd_ioctl_dbg_trap_queue_snapshot_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `exception_mask` |
| 0x008 | 8 | __u64 | `snapshot_buf_ptr` |
| 0x010 | 4 | __u32 | `num_queues` |
| 0x014 | 4 | __u32 | `entry_size` |

### struct `kfd_ioctl_dbg_trap_device_snapshot_args` (24 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 8 | __u64 | `exception_mask` |
| 0x008 | 8 | __u64 | `snapshot_buf_ptr` |
| 0x010 | 4 | __u32 | `num_devices` |
| 0x014 | 4 | __u32 | `entry_size` |

### struct `kfd_ioctl_dbg_trap_args` (32 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `pid` |
| 0x004 | 4 | __u32 | `op` |
| 0x008 | 24 | struct kfd_ioctl_dbg_trap_enable_args | `enable` |
| 0x008 | 8 | __u64 | `enable.exception_mask` |
| 0x010 | 8 | __u64 | `enable.rinfo_ptr` |
| 0x018 | 4 | __u32 | `enable.rinfo_size` |
| 0x01C | 4 | __u32 | `enable.dbg_fd` |
| 0x008 | 16 | struct kfd_ioctl_dbg_trap_send_runtime_event_args | `send_runtime_event` |
| 0x008 | 8 | __u64 | `send_runtime_event.exception_mask` |
| 0x010 | 4 | __u32 | `send_runtime_event.gpu_id` |
| 0x014 | 4 | __u32 | `send_runtime_event.queue_id` |
| 0x008 | 8 | struct kfd_ioctl_dbg_trap_set_exceptions_enabled_args | `set_exceptions_enabled` |
| 0x008 | 8 | __u64 | `set_exceptions_enabled.exception_mask` |
| 0x008 | 16 | struct kfd_ioctl_dbg_trap_set_wave_launch_override_args | `launch_override` |
| 0x008 | 4 | __u32 | `launch_override.override_mode` |
| 0x00C | 4 | __u32 | `launch_override.enable_mask` |
| 0x010 | 4 | __u32 | `launch_override.support_request_mask` |
| 0x014 | 4 | __u32 | `launch_override.pad` |
| 0x008 | 8 | struct kfd_ioctl_dbg_trap_set_wave_launch_mode_args | `launch_mode` |
| 0x008 | 4 | __u32 | `launch_mode.launch_mode` |
| 0x00C | 4 | __u32 | `launch_mode.pad` |
| 0x008 | 24 | struct kfd_ioctl_dbg_trap_suspend_queues_args | `suspend_queues` |
| 0x008 | 8 | __u64 | `suspend_queues.exception_mask` |
| 0x010 | 8 | __u64 | `suspend_queues.queue_array_ptr` |
| 0x018 | 4 | __u32 | `suspend_queues.num_queues` |
| 0x01C | 4 | __u32 | `suspend_queues.grace_period` |
| 0x008 | 16 | struct kfd_ioctl_dbg_trap_resume_queues_args | `resume_queues` |
| 0x008 | 8 | __u64 | `resume_queues.queue_array_ptr` |
| 0x010 | 4 | __u32 | `resume_queues.num_queues` |
| 0x014 | 4 | __u32 | `resume_queues.pad` |
| 0x008 | 24 | struct kfd_ioctl_dbg_trap_set_node_address_watch_args | `set_node_address_watch` |
| 0x008 | 8 | __u64 | `set_node_address_watch.address` |
| 0x010 | 4 | __u32 | `set_node_address_watch.mode` |
| 0x014 | 4 | __u32 | `set_node_address_watch.mask` |
| 0x018 | 4 | __u32 | `set_node_address_watch.gpu_id` |
| 0x01C | 4 | __u32 | `set_node_address_watch.id` |
| 0x008 | 8 | struct kfd_ioctl_dbg_trap_clear_node_address_watch_args | `clear_node_address_watch` |
| 0x008 | 4 | __u32 | `clear_node_address_watch.gpu_id` |
| 0x00C | 4 | __u32 | `clear_node_address_watch.id` |
| 0x008 | 8 | struct kfd_ioctl_dbg_trap_set_flags_args | `set_flags` |
| 0x008 | 4 | __u32 | `set_flags.flags` |
| 0x00C | 4 | __u32 | `set_flags.pad` |
| 0x008 | 16 | struct kfd_ioctl_dbg_trap_query_debug_event_args | `query_debug_event` |
| 0x008 | 8 | __u64 | `query_debug_event.exception_mask` |
| 0x010 | 4 | __u32 | `query_debug_event.gpu_id` |
| 0x014 | 4 | __u32 | `query_debug_event.queue_id` |
| 0x008 | 24 | struct kfd_ioctl_dbg_trap_query_exception_info_args | `query_exception_info` |
| 0x008 | 8 | __u64 | `query_exception_info.info_ptr` |
| 0x010 | 4 | __u32 | `query_exception_info.info_size` |
| 0x014 | 4 | __u32 | `query_exception_info.source_id` |
| 0x018 | 4 | __u32 | `query_exception_info.exception_code` |
| 0x01C | 4 | __u32 | `query_exception_info.clear_exception` |
| 0x008 | 24 | struct kfd_ioctl_dbg_trap_queue_snapshot_args | `queue_snapshot` |
| 0x008 | 8 | __u64 | `queue_snapshot.exception_mask` |
| 0x010 | 8 | __u64 | `queue_snapshot.snapshot_buf_ptr` |
| 0x018 | 4 | __u32 | `queue_snapshot.num_queues` |
| 0x01C | 4 | __u32 | `queue_snapshot.entry_size` |
| 0x008 | 24 | struct kfd_ioctl_dbg_trap_device_snapshot_args | `device_snapshot` |
| 0x008 | 8 | __u64 | `device_snapshot.exception_mask` |
| 0x010 | 8 | __u64 | `device_snapshot.snapshot_buf_ptr` |
| 0x018 | 4 | __u32 | `device_snapshot.num_devices` |
| 0x01C | 4 | __u32 | `device_snapshot.entry_size` |

### struct `kfd_ioctl_pmc_settings` (12 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `gpu_id` |
| 0x004 | 4 | __u32 | `lock` |
| 0x008 | 4 | __u32 | `perfcount_enable` |

### struct `kfd_ioctl_ptl_control` (8 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `gpu_id` |
| 0x004 | 4 | __u32 | `enable` |

### struct `kfd_ioctl_profiler_args` (16 bytes)

| Offset | Size | Type | Field |
|-------:|-----:|------|-------|
| 0x000 | 4 | __u32 | `op` |
| 0x004 | 12 | struct kfd_ioctl_pmc_settings | `pmc` |
| 0x004 | 4 | __u32 | `pmc.gpu_id` |
| 0x008 | 4 | __u32 | `pmc.lock` |
| 0x00C | 4 | __u32 | `pmc.perfcount_enable` |
| 0x004 | 8 | struct kfd_ioctl_ptl_control | `ptl` |
| 0x004 | 4 | __u32 | `ptl.gpu_id` |
| 0x008 | 4 | __u32 | `ptl.enable` |
| 0x004 | 4 | __u32 | `version` |

## Topology property bits (`kfd_sysfs.h`)

| Name | Value |
|------|-------|
| `HSA_CAP_HOT_PLUGGABLE` | `0x00000001` |
| `HSA_CAP_ATS_PRESENT` | `0x00000002` |
| `HSA_CAP_SHARED_WITH_GRAPHICS` | `0x00000004` |
| `HSA_CAP_QUEUE_SIZE_POW2` | `0x00000008` |
| `HSA_CAP_QUEUE_SIZE_32BIT` | `0x00000010` |
| `HSA_CAP_QUEUE_IDLE_EVENT` | `0x00000020` |
| `HSA_CAP_VA_LIMIT` | `0x00000040` |
| `HSA_CAP_WATCH_POINTS_SUPPORTED` | `0x00000080` |
| `HSA_CAP_WATCH_POINTS_TOTALBITS_MASK` | `0x00000f00` |
| `HSA_CAP_WATCH_POINTS_TOTALBITS_SHIFT` | `8` |
| `HSA_CAP_DOORBELL_TYPE_TOTALBITS_MASK` | `0x00003000` |
| `HSA_CAP_DOORBELL_TYPE_TOTALBITS_SHIFT` | `12` |
| `HSA_CAP_DOORBELL_TYPE_PRE_1_0` | `0x0` |
| `HSA_CAP_DOORBELL_TYPE_1_0` | `0x1` |
| `HSA_CAP_DOORBELL_TYPE_2_0` | `0x2` |
| `HSA_CAP_AQL_QUEUE_DOUBLE_MAP` | `0x00004000` |
| `HSA_CAP_TRAP_DEBUG_SUPPORT` | `0x00008000` |
| `HSA_CAP_TRAP_DEBUG_WAVE_LAUNCH_TRAP_OVERRIDE_SUPPORTED` | `0x00010000` |
| `HSA_CAP_TRAP_DEBUG_WAVE_LAUNCH_MODE_SUPPORTED` | `0x00020000` |
| `HSA_CAP_TRAP_DEBUG_PRECISE_MEMORY_OPERATIONS_SUPPORTED` | `0x00040000` |
| `HSA_CAP_RESERVED_WAS_SRAM_EDCSUPPORTED` | `0x00080000` |
| `HSA_CAP_MEM_EDCSUPPORTED` | `0x00100000` |
| `HSA_CAP_RASEVENTNOTIFY` | `0x00200000` |
| `HSA_CAP_ASIC_REVISION_MASK` | `0x03c00000` |
| `HSA_CAP_ASIC_REVISION_SHIFT` | `22` |
| `HSA_CAP_SRAM_EDCSUPPORTED` | `0x04000000` |
| `HSA_CAP_SVMAPI_SUPPORTED` | `0x08000000` |
| `HSA_CAP_FLAGS_COHERENTHOSTACCESS` | `0x10000000` |
| `HSA_CAP_TRAP_DEBUG_FIRMWARE_SUPPORTED` | `0x20000000` |
| `HSA_CAP_TRAP_DEBUG_PRECISE_ALU_OPERATIONS_SUPPORTED` | `0x40000000` |
| `HSA_CAP_PER_QUEUE_RESET_SUPPORTED` | `0x80000000` |
| `HSA_CAP_RESERVED` | `0x000f8000` |
| `HSA_CAP2_PER_SDMA_QUEUE_RESET_SUPPORTED` | `0x00000001` |
| `HSA_CAP2_TRAP_DEBUG_LDS_OUT_OF_ADDR_RANGE_SUPPORTED` | `0x00000002` |
| `HSA_CAP2_RESERVED` | `0xfffffffc` |
| `HSA_DBG_WATCH_ADDR_MASK_LO_BIT_MASK` | `0x0000000f` |
| `HSA_DBG_WATCH_ADDR_MASK_LO_BIT_SHIFT` | `0` |
| `HSA_DBG_WATCH_ADDR_MASK_HI_BIT_MASK` | `0x000003f0` |
| `HSA_DBG_WATCH_ADDR_MASK_HI_BIT_SHIFT` | `4` |
| `HSA_DBG_DISPATCH_INFO_ALWAYS_VALID` | `0x00000400` |
| `HSA_DBG_WATCHPOINTS_EXCLUSIVE` | `0x00000800` |
| `HSA_DBG_RESERVED` | `0xfffffffffffff000ull` |
| `HSA_MEM_HEAP_TYPE_SYSTEM` | `0` |
| `HSA_MEM_HEAP_TYPE_FB_PUBLIC` | `1` |
| `HSA_MEM_HEAP_TYPE_FB_PRIVATE` | `2` |
| `HSA_MEM_HEAP_TYPE_GPU_GDS` | `3` |
| `HSA_MEM_HEAP_TYPE_GPU_LDS` | `4` |
| `HSA_MEM_HEAP_TYPE_GPU_SCRATCH` | `5` |
| `HSA_MEM_FLAGS_HOT_PLUGGABLE` | `0x00000001` |
| `HSA_MEM_FLAGS_NON_VOLATILE` | `0x00000002` |
| `HSA_MEM_FLAGS_RESERVED` | `0xfffffffc` |
| `HSA_CACHE_TYPE_DATA` | `0x00000001` |
| `HSA_CACHE_TYPE_INSTRUCTION` | `0x00000002` |
| `HSA_CACHE_TYPE_CPU` | `0x00000004` |
| `HSA_CACHE_TYPE_HSACU` | `0x00000008` |
| `HSA_CACHE_TYPE_RESERVED` | `0xfffffff0` |
| `HSA_IOLINK_TYPE_UNDEFINED` | `0` |
| `HSA_IOLINK_TYPE_HYPERTRANSPORT` | `1` |
| `HSA_IOLINK_TYPE_PCIEXPRESS` | `2` |
| `HSA_IOLINK_TYPE_AMBA` | `3` |
| `HSA_IOLINK_TYPE_MIPI` | `4` |
| `HSA_IOLINK_TYPE_QPI_1_1` | `5` |
| `HSA_IOLINK_TYPE_RESERVED1` | `6` |
| `HSA_IOLINK_TYPE_RESERVED2` | `7` |
| `HSA_IOLINK_TYPE_RAPID_IO` | `8` |
| `HSA_IOLINK_TYPE_INFINIBAND` | `9` |
| `HSA_IOLINK_TYPE_RESERVED3` | `10` |
| `HSA_IOLINK_TYPE_XGMI` | `11` |
| `HSA_IOLINK_TYPE_XGOP` | `12` |
| `HSA_IOLINK_TYPE_GZ` | `13` |
| `HSA_IOLINK_TYPE_ETHERNET_RDMA` | `14` |
| `HSA_IOLINK_TYPE_RDMA_OTHER` | `15` |
| `HSA_IOLINK_TYPE_OTHER` | `16` |
| `HSA_IOLINK_FLAGS_ENABLED` | `(1 << 0)` |
| `HSA_IOLINK_FLAGS_NON_COHERENT` | `(1 << 1)` |
| `HSA_IOLINK_FLAGS_NO_ATOMICS_32_BIT` | `(1 << 2)` |
| `HSA_IOLINK_FLAGS_NO_ATOMICS_64_BIT` | `(1 << 3)` |
| `HSA_IOLINK_FLAGS_NO_PEER_TO_PEER_DMA` | `(1 << 4)` |
| `HSA_IOLINK_FLAGS_RESERVED` | `0xffffffe0` |
