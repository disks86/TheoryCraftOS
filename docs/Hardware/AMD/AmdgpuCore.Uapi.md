# amdgpu core: kernel-to-user interface tables

Generated from the Linux tree at commit `21eda3ea` (7.4-rc7) by a script; see [AmdgpuCore.md](AmdgpuCore.md) for the prose. Offsets and sizes are in bytes, little-endian, computed from the declarations with natural alignment.

Source: `include/uapi/drm/amdgpu_drm.h`. The meaning of each ioctl is described in
[AmdgpuCore.md](AmdgpuCore.md), section 17.

## Constants

In the order the header defines them, grouped by name prefix. Ioctl numbers `DRM_AMDGPU_*` are offsets from
`DRM_COMMAND_BASE` (0x40); the `DRM_IOCTL_AMDGPU_*` request codes combine them with direction and argument size.

### `DRM_AMDGPU*`

| Name | Value |
|------|-------|
| `DRM_AMDGPU_GEM_CREATE` | `0x00` |
| `DRM_AMDGPU_GEM_MMAP` | `0x01` |
| `DRM_AMDGPU_CTX` | `0x02` |
| `DRM_AMDGPU_BO_LIST` | `0x03` |
| `DRM_AMDGPU_CS` | `0x04` |
| `DRM_AMDGPU_INFO` | `0x05` |
| `DRM_AMDGPU_GEM_METADATA` | `0x06` |
| `DRM_AMDGPU_GEM_WAIT_IDLE` | `0x07` |
| `DRM_AMDGPU_GEM_VA` | `0x08` |
| `DRM_AMDGPU_WAIT_CS` | `0x09` |
| `DRM_AMDGPU_GEM_OP` | `0x10` |
| `DRM_AMDGPU_GEM_USERPTR` | `0x11` |
| `DRM_AMDGPU_WAIT_FENCES` | `0x12` |
| `DRM_AMDGPU_VM` | `0x13` |
| `DRM_AMDGPU_FENCE_TO_HANDLE` | `0x14` |
| `DRM_AMDGPU_SCHED` | `0x15` |
| `DRM_AMDGPU_USERQ` | `0x16` |
| `DRM_AMDGPU_USERQ_SIGNAL` | `0x17` |
| `DRM_AMDGPU_USERQ_WAIT` | `0x18` |
| `DRM_AMDGPU_GEM_LIST_HANDLES` | `0x19` |
| `DRM_AMDGPU_PROC_OPTIONS` | `0x1A` |
| `DRM_AMDGPU_UALINK_HANDLE` | `0x1B` |

### `DRM_IOCTL_AMDGPU*`

| Name | Value |
|------|-------|
| `DRM_IOCTL_AMDGPU_GEM_CREATE` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_GEM_CREATE, union drm_amdgpu_gem_create)` |
| `DRM_IOCTL_AMDGPU_GEM_MMAP` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_GEM_MMAP, union drm_amdgpu_gem_mmap)` |
| `DRM_IOCTL_AMDGPU_CTX` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_CTX, union drm_amdgpu_ctx)` |
| `DRM_IOCTL_AMDGPU_BO_LIST` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_BO_LIST, union drm_amdgpu_bo_list)` |
| `DRM_IOCTL_AMDGPU_CS` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_CS, union drm_amdgpu_cs)` |
| `DRM_IOCTL_AMDGPU_INFO` | `DRM_IOW(DRM_COMMAND_BASE + DRM_AMDGPU_INFO, struct drm_amdgpu_info)` |
| `DRM_IOCTL_AMDGPU_GEM_METADATA` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_GEM_METADATA, struct drm_amdgpu_gem_metadata)` |
| `DRM_IOCTL_AMDGPU_GEM_WAIT_IDLE` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_GEM_WAIT_IDLE, union drm_amdgpu_gem_wait_idle)` |
| `DRM_IOCTL_AMDGPU_GEM_VA` | `DRM_IOW(DRM_COMMAND_BASE + DRM_AMDGPU_GEM_VA, struct drm_amdgpu_gem_va)` |
| `DRM_IOCTL_AMDGPU_WAIT_CS` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_WAIT_CS, union drm_amdgpu_wait_cs)` |
| `DRM_IOCTL_AMDGPU_GEM_OP` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_GEM_OP, struct drm_amdgpu_gem_op)` |
| `DRM_IOCTL_AMDGPU_GEM_USERPTR` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_GEM_USERPTR, struct drm_amdgpu_gem_userptr)` |
| `DRM_IOCTL_AMDGPU_WAIT_FENCES` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_WAIT_FENCES, union drm_amdgpu_wait_fences)` |
| `DRM_IOCTL_AMDGPU_VM` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_VM, union drm_amdgpu_vm)` |
| `DRM_IOCTL_AMDGPU_FENCE_TO_HANDLE` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_FENCE_TO_HANDLE, union drm_amdgpu_fence_to_handle)` |
| `DRM_IOCTL_AMDGPU_SCHED` | `DRM_IOW(DRM_COMMAND_BASE + DRM_AMDGPU_SCHED, union drm_amdgpu_sched)` |
| `DRM_IOCTL_AMDGPU_USERQ` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_USERQ, union drm_amdgpu_userq)` |
| `DRM_IOCTL_AMDGPU_USERQ_SIGNAL` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_USERQ_SIGNAL, struct drm_amdgpu_userq_signal)` |
| `DRM_IOCTL_AMDGPU_USERQ_WAIT` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_USERQ_WAIT, struct drm_amdgpu_userq_wait)` |
| `DRM_IOCTL_AMDGPU_GEM_LIST_HANDLES` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_GEM_LIST_HANDLES, struct drm_amdgpu_gem_list_handles)` |
| `DRM_IOCTL_AMDGPU_PROC_OPTIONS` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_PROC_OPTIONS, struct drm_amdgpu_proc_options)` |
| `DRM_IOCTL_AMDGPU_UALINK_HANDLE` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_UALINK_HANDLE, union drm_amdgpu_ualink_handle)` |

### `AMDGPU_GEM*`

| Name | Value |
|------|-------|
| `AMDGPU_GEM_DOMAIN_CPU` | `0x1` |
| `AMDGPU_GEM_DOMAIN_GTT` | `0x2` |
| `AMDGPU_GEM_DOMAIN_VRAM` | `0x4` |
| `AMDGPU_GEM_DOMAIN_GDS` | `0x8` |
| `AMDGPU_GEM_DOMAIN_GWS` | `0x10` |
| `AMDGPU_GEM_DOMAIN_OA` | `0x20` |
| `AMDGPU_GEM_DOMAIN_DOORBELL` | `0x40` |
| `AMDGPU_GEM_DOMAIN_MMIO_REMAP` | `0x80` |
| `AMDGPU_GEM_DOMAIN_NPA` | `0x100` |
| `AMDGPU_GEM_DOMAIN_MASK` | `(AMDGPU_GEM_DOMAIN_CPU \| AMDGPU_GEM_DOMAIN_GTT \| AMDGPU_GEM_DOMAIN_VRAM \| AMDGPU_GEM_DOMAIN_GDS \| AMDGPU_GEM_DOMAIN_GWS \| AMDGPU_GEM_DOMAIN_OA \| AMDGPU_GEM_DOMAIN_DOORBELL)` |
| `AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED` | `(1 << 0)` |
| `AMDGPU_GEM_CREATE_NO_CPU_ACCESS` | `(1 << 1)` |
| `AMDGPU_GEM_CREATE_CPU_GTT_USWC` | `(1 << 2)` |
| `AMDGPU_GEM_CREATE_VRAM_CLEARED` | `(1 << 3)` |
| `AMDGPU_GEM_CREATE_VRAM_CONTIGUOUS` | `(1 << 5)` |
| `AMDGPU_GEM_CREATE_VM_ALWAYS_VALID` | `(1 << 6)` |
| `AMDGPU_GEM_CREATE_EXPLICIT_SYNC` | `(1 << 7)` |
| `AMDGPU_GEM_CREATE_CP_MQD_GFX9` | `(1 << 8)` |
| `AMDGPU_GEM_CREATE_VRAM_WIPE_ON_RELEASE` | `(1 << 9)` |
| `AMDGPU_GEM_CREATE_ENCRYPTED` | `(1 << 10)` |
| `AMDGPU_GEM_CREATE_PREEMPTIBLE` | `(1 << 11)` |
| `AMDGPU_GEM_CREATE_DISCARDABLE` | `(1 << 12)` |
| `AMDGPU_GEM_CREATE_COHERENT` | `(1 << 13)` |
| `AMDGPU_GEM_CREATE_UNCACHED` | `(1 << 14)` |
| `AMDGPU_GEM_CREATE_EXT_COHERENT` | `(1 << 15)` |
| `AMDGPU_GEM_CREATE_GFX12_DCC` | `(1 << 16)` |

### `AMDGPU_BO*`

| Name | Value |
|------|-------|
| `AMDGPU_BO_LIST_OP_CREATE` | `0` |
| `AMDGPU_BO_LIST_OP_DESTROY` | `1` |
| `AMDGPU_BO_LIST_OP_UPDATE` | `2` |

### `AMDGPU_CTX*`

| Name | Value |
|------|-------|
| `AMDGPU_CTX_OP_ALLOC_CTX` | `1` |
| `AMDGPU_CTX_OP_FREE_CTX` | `2` |
| `AMDGPU_CTX_OP_QUERY_STATE` | `3` |
| `AMDGPU_CTX_OP_QUERY_STATE2` | `4` |
| `AMDGPU_CTX_OP_GET_STABLE_PSTATE` | `5` |
| `AMDGPU_CTX_OP_SET_STABLE_PSTATE` | `6` |
| `AMDGPU_CTX_NO_RESET` | `0` |
| `AMDGPU_CTX_GUILTY_RESET` | `1` |
| `AMDGPU_CTX_INNOCENT_RESET` | `2` |
| `AMDGPU_CTX_UNKNOWN_RESET` | `3` |
| `AMDGPU_CTX_QUERY2_FLAGS_RESET` | `(1<<0)` |
| `AMDGPU_CTX_QUERY2_FLAGS_VRAMLOST` | `(1<<1)` |
| `AMDGPU_CTX_QUERY2_FLAGS_GUILTY` | `(1<<2)` |
| `AMDGPU_CTX_QUERY2_FLAGS_RAS_CE` | `(1<<3)` |
| `AMDGPU_CTX_QUERY2_FLAGS_RAS_UE` | `(1<<4)` |
| `AMDGPU_CTX_QUERY2_FLAGS_RESET_IN_PROGRESS` | `(1<<5)` |
| `AMDGPU_CTX_PRIORITY_UNSET` | `-2048` |
| `AMDGPU_CTX_PRIORITY_VERY_LOW` | `-1023` |
| `AMDGPU_CTX_PRIORITY_LOW` | `-512` |
| `AMDGPU_CTX_PRIORITY_NORMAL` | `0` |
| `AMDGPU_CTX_PRIORITY_HIGH` | `512` |
| `AMDGPU_CTX_PRIORITY_VERY_HIGH` | `1023` |
| `AMDGPU_CTX_STABLE_PSTATE_FLAGS_MASK` | `0xf` |
| `AMDGPU_CTX_STABLE_PSTATE_NONE` | `0` |
| `AMDGPU_CTX_STABLE_PSTATE_STANDARD` | `1` |
| `AMDGPU_CTX_STABLE_PSTATE_MIN_SCLK` | `2` |
| `AMDGPU_CTX_STABLE_PSTATE_MIN_MCLK` | `3` |
| `AMDGPU_CTX_STABLE_PSTATE_PEAK` | `4` |

### `AMDGPU_USERQ*`

| Name | Value |
|------|-------|
| `AMDGPU_USERQ_OP_CREATE` | `1` |
| `AMDGPU_USERQ_OP_FREE` | `2` |
| `AMDGPU_USERQ_CREATE_FLAGS_QUEUE_PRIORITY_MASK` | `0x3` |
| `AMDGPU_USERQ_CREATE_FLAGS_QUEUE_PRIORITY_SHIFT` | `0` |
| `AMDGPU_USERQ_CREATE_FLAGS_QUEUE_PRIORITY_NORMAL_LOW` | `0` |
| `AMDGPU_USERQ_CREATE_FLAGS_QUEUE_PRIORITY_LOW` | `1` |
| `AMDGPU_USERQ_CREATE_FLAGS_QUEUE_PRIORITY_NORMAL_HIGH` | `2` |
| `AMDGPU_USERQ_CREATE_FLAGS_QUEUE_PRIORITY_HIGH` | `3` |
| `AMDGPU_USERQ_CREATE_FLAGS_QUEUE_SECURE` | `(1 << 2)` |

### `AMDGPU_VM*`

| Name | Value |
|------|-------|
| `AMDGPU_VM_OP_RESERVE_VMID` | `1` |
| `AMDGPU_VM_OP_UNRESERVE_VMID` | `2` |

### `AMDGPU_SCHED*`

| Name | Value |
|------|-------|
| `AMDGPU_SCHED_OP_PROCESS_PRIORITY_OVERRIDE` | `1` |
| `AMDGPU_SCHED_OP_CONTEXT_PRIORITY_OVERRIDE` | `2` |

### `AMDGPU_GEM*`

| Name | Value |
|------|-------|
| `AMDGPU_GEM_USERPTR_READONLY` | `(1 << 0)` |
| `AMDGPU_GEM_USERPTR_ANONONLY` | `(1 << 1)` |
| `AMDGPU_GEM_USERPTR_VALIDATE` | `(1 << 2)` |
| `AMDGPU_GEM_USERPTR_REGISTER` | `(1 << 3)` |

### `AMDGPU_TILING*`

| Name | Value |
|------|-------|
| `AMDGPU_TILING_ARRAY_MODE_SHIFT` | `0` |
| `AMDGPU_TILING_ARRAY_MODE_MASK` | `0xf` |
| `AMDGPU_TILING_PIPE_CONFIG_SHIFT` | `4` |
| `AMDGPU_TILING_PIPE_CONFIG_MASK` | `0x1f` |
| `AMDGPU_TILING_TILE_SPLIT_SHIFT` | `9` |
| `AMDGPU_TILING_TILE_SPLIT_MASK` | `0x7` |
| `AMDGPU_TILING_MICRO_TILE_MODE_SHIFT` | `12` |
| `AMDGPU_TILING_MICRO_TILE_MODE_MASK` | `0x7` |
| `AMDGPU_TILING_BANK_WIDTH_SHIFT` | `15` |
| `AMDGPU_TILING_BANK_WIDTH_MASK` | `0x3` |
| `AMDGPU_TILING_BANK_HEIGHT_SHIFT` | `17` |
| `AMDGPU_TILING_BANK_HEIGHT_MASK` | `0x3` |
| `AMDGPU_TILING_MACRO_TILE_ASPECT_SHIFT` | `19` |
| `AMDGPU_TILING_MACRO_TILE_ASPECT_MASK` | `0x3` |
| `AMDGPU_TILING_NUM_BANKS_SHIFT` | `21` |
| `AMDGPU_TILING_NUM_BANKS_MASK` | `0x3` |
| `AMDGPU_TILING_SWIZZLE_MODE_SHIFT` | `0` |
| `AMDGPU_TILING_SWIZZLE_MODE_MASK` | `0x1f` |
| `AMDGPU_TILING_DCC_OFFSET_256B_SHIFT` | `5` |
| `AMDGPU_TILING_DCC_OFFSET_256B_MASK` | `0xFFFFFF` |
| `AMDGPU_TILING_DCC_PITCH_MAX_SHIFT` | `29` |
| `AMDGPU_TILING_DCC_PITCH_MAX_MASK` | `0x3FFF` |
| `AMDGPU_TILING_DCC_INDEPENDENT_64B_SHIFT` | `43` |
| `AMDGPU_TILING_DCC_INDEPENDENT_64B_MASK` | `0x1` |
| `AMDGPU_TILING_DCC_INDEPENDENT_128B_SHIFT` | `44` |
| `AMDGPU_TILING_DCC_INDEPENDENT_128B_MASK` | `0x1` |
| `AMDGPU_TILING_SCANOUT_SHIFT` | `63` |
| `AMDGPU_TILING_SCANOUT_MASK` | `0x1` |
| `AMDGPU_TILING_GFX12_SWIZZLE_MODE_SHIFT` | `0` |
| `AMDGPU_TILING_GFX12_SWIZZLE_MODE_MASK` | `0x7` |
| `AMDGPU_TILING_GFX12_DCC_MAX_COMPRESSED_BLOCK_SHIFT` | `3` |
| `AMDGPU_TILING_GFX12_DCC_MAX_COMPRESSED_BLOCK_MASK` | `0x3` |
| `AMDGPU_TILING_GFX12_DCC_NUMBER_TYPE_SHIFT` | `5` |
| `AMDGPU_TILING_GFX12_DCC_NUMBER_TYPE_MASK` | `0x7` |
| `AMDGPU_TILING_GFX12_DCC_DATA_FORMAT_SHIFT` | `8` |
| `AMDGPU_TILING_GFX12_DCC_DATA_FORMAT_MASK` | `0x3f` |
| `AMDGPU_TILING_GFX12_DCC_WRITE_COMPRESS_DISABLE_SHIFT` | `14` |
| `AMDGPU_TILING_GFX12_DCC_WRITE_COMPRESS_DISABLE_MASK` | `0x1` |
| `AMDGPU_TILING_GFX12_SCANOUT_SHIFT` | `63` |
| `AMDGPU_TILING_GFX12_SCANOUT_MASK` | `0x1` |
| `AMDGPU_TILING_SET(field, value)` | `(((__u64)(value) & AMDGPU_TILING_##field##_MASK) << AMDGPU_TILING_##field##_SHIFT)` |
| `AMDGPU_TILING_GET(value, field)` | `(((__u64)(value) >> AMDGPU_TILING_##field##_SHIFT) & AMDGPU_TILING_##field##_MASK)` |

### `AMDGPU_GEM*`

| Name | Value |
|------|-------|
| `AMDGPU_GEM_METADATA_OP_SET_METADATA` | `1` |
| `AMDGPU_GEM_METADATA_OP_GET_METADATA` | `2` |
| `AMDGPU_GEM_OP_GET_GEM_CREATE_INFO` | `0` |
| `AMDGPU_GEM_OP_SET_PLACEMENT` | `1` |
| `AMDGPU_GEM_OP_GET_MAPPING_INFO` | `2` |
| `AMDGPU_GEM_LIST_HANDLES_FLAG_IS_IMPORT` | `(1 << 0)` |

### `AMDGPU_VA*`

| Name | Value |
|------|-------|
| `AMDGPU_VA_OP_MAP` | `1` |
| `AMDGPU_VA_OP_UNMAP` | `2` |
| `AMDGPU_VA_OP_CLEAR` | `3` |
| `AMDGPU_VA_OP_REPLACE` | `4` |

### `AMDGPU_VM*`

| Name | Value |
|------|-------|
| `AMDGPU_VM_DELAY_UPDATE` | `(1 << 0)` |
| `AMDGPU_VM_PAGE_READABLE` | `(1 << 1)` |
| `AMDGPU_VM_PAGE_WRITEABLE` | `(1 << 2)` |
| `AMDGPU_VM_PAGE_EXECUTABLE` | `(1 << 3)` |
| `AMDGPU_VM_PAGE_PRT` | `(1 << 4)` |
| `AMDGPU_VM_MTYPE_MASK` | `(0xf << 5)` |
| `AMDGPU_VM_MTYPE_DEFAULT` | `(0 << 5)` |
| `AMDGPU_VM_MTYPE_NC` | `(1 << 5)` |
| `AMDGPU_VM_MTYPE_WC` | `(2 << 5)` |
| `AMDGPU_VM_MTYPE_CC` | `(3 << 5)` |
| `AMDGPU_VM_MTYPE_UC` | `(4 << 5)` |
| `AMDGPU_VM_MTYPE_RW` | `(5 << 5)` |
| `AMDGPU_VM_PAGE_NOALLOC` | `(1 << 9)` |

### `AMDGPU_HW*`

| Name | Value |
|------|-------|
| `AMDGPU_HW_IP_GFX` | `0` |
| `AMDGPU_HW_IP_COMPUTE` | `1` |
| `AMDGPU_HW_IP_DMA` | `2` |
| `AMDGPU_HW_IP_UVD` | `3` |
| `AMDGPU_HW_IP_VCE` | `4` |
| `AMDGPU_HW_IP_UVD_ENC` | `5` |
| `AMDGPU_HW_IP_VCN_DEC` | `6` |
| `AMDGPU_HW_IP_VCN_ENC` | `7` |
| `AMDGPU_HW_IP_VCN_JPEG` | `8` |
| `AMDGPU_HW_IP_VPE` | `9` |
| `AMDGPU_HW_IP_NUM` | `10` |
| `AMDGPU_HW_IP_INSTANCE_MAX_COUNT` | `1` |

### `AMDGPU_CHUNK*`

| Name | Value |
|------|-------|
| `AMDGPU_CHUNK_ID_IB` | `0x01` |
| `AMDGPU_CHUNK_ID_FENCE` | `0x02` |
| `AMDGPU_CHUNK_ID_DEPENDENCIES` | `0x03` |
| `AMDGPU_CHUNK_ID_SYNCOBJ_IN` | `0x04` |
| `AMDGPU_CHUNK_ID_SYNCOBJ_OUT` | `0x05` |
| `AMDGPU_CHUNK_ID_BO_HANDLES` | `0x06` |
| `AMDGPU_CHUNK_ID_SCHEDULED_DEPENDENCIES` | `0x07` |
| `AMDGPU_CHUNK_ID_SYNCOBJ_TIMELINE_WAIT` | `0x08` |
| `AMDGPU_CHUNK_ID_SYNCOBJ_TIMELINE_SIGNAL` | `0x09` |
| `AMDGPU_CHUNK_ID_CP_GFX_SHADOW` | `0x0a` |

### `AMDGPU_IB*`

| Name | Value |
|------|-------|
| `AMDGPU_IB_FLAG_CE` | `(1<<0)` |
| `AMDGPU_IB_FLAG_PREAMBLE` | `(1<<1)` |
| `AMDGPU_IB_FLAG_PREEMPT` | `(1<<2)` |
| `AMDGPU_IB_FLAG_TC_WB_NOT_INVALIDATE` | `(1 << 3)` |
| `AMDGPU_IB_FLAG_RESET_GDS_MAX_WAVE_ID` | `(1 << 4)` |
| `AMDGPU_IB_FLAGS_SECURE` | `(1 << 5)` |
| `AMDGPU_IB_FLAG_EMIT_MEM_SYNC` | `(1 << 6)` |

### `AMDGPU_FENCE*`

| Name | Value |
|------|-------|
| `AMDGPU_FENCE_TO_HANDLE_GET_SYNCOBJ` | `0` |
| `AMDGPU_FENCE_TO_HANDLE_GET_SYNCOBJ_FD` | `1` |
| `AMDGPU_FENCE_TO_HANDLE_GET_SYNC_FILE_FD` | `2` |

### `AMDGPU_CS*`

| Name | Value |
|------|-------|
| `AMDGPU_CS_CHUNK_CP_GFX_SHADOW_FLAGS_INIT_SHADOW` | `0x1` |

### `AMDGPU_IDS*`

| Name | Value |
|------|-------|
| `AMDGPU_IDS_FLAGS_FUSION` | `0x01` |
| `AMDGPU_IDS_FLAGS_PREEMPTION` | `0x02` |
| `AMDGPU_IDS_FLAGS_TMZ` | `0x04` |
| `AMDGPU_IDS_FLAGS_CONFORMANT_TRUNC_COORD` | `0x08` |
| `AMDGPU_IDS_FLAGS_GANG_SUBMIT` | `0x10` |
| `AMDGPU_IDS_FLAGS_MODE_MASK` | `0x300` |
| `AMDGPU_IDS_FLAGS_MODE_SHIFT` | `0x8` |
| `AMDGPU_IDS_FLAGS_MODE_PF` | `0x0` |
| `AMDGPU_IDS_FLAGS_MODE_VF` | `0x1` |
| `AMDGPU_IDS_FLAGS_MODE_PT` | `0x2` |

### `AMDGPU_INFO*`

| Name | Value |
|------|-------|
| `AMDGPU_INFO_ACCEL_WORKING` | `0x00` |
| `AMDGPU_INFO_CRTC_FROM_ID` | `0x01` |
| `AMDGPU_INFO_HW_IP_INFO` | `0x02` |
| `AMDGPU_INFO_HW_IP_COUNT` | `0x03` |
| `AMDGPU_INFO_TIMESTAMP` | `0x05` |
| `AMDGPU_INFO_FW_VERSION` | `0x0e` |
| `AMDGPU_INFO_FW_VCE` | `0x1` |
| `AMDGPU_INFO_FW_UVD` | `0x2` |
| `AMDGPU_INFO_FW_GMC` | `0x03` |
| `AMDGPU_INFO_FW_GFX_ME` | `0x04` |
| `AMDGPU_INFO_FW_GFX_PFP` | `0x05` |
| `AMDGPU_INFO_FW_GFX_CE` | `0x06` |
| `AMDGPU_INFO_FW_GFX_RLC` | `0x07` |
| `AMDGPU_INFO_FW_GFX_MEC` | `0x08` |
| `AMDGPU_INFO_FW_SMC` | `0x0a` |
| `AMDGPU_INFO_FW_SDMA` | `0x0b` |
| `AMDGPU_INFO_FW_SOS` | `0x0c` |
| `AMDGPU_INFO_FW_ASD` | `0x0d` |
| `AMDGPU_INFO_FW_VCN` | `0x0e` |
| `AMDGPU_INFO_FW_GFX_RLC_RESTORE_LIST_CNTL` | `0x0f` |
| `AMDGPU_INFO_FW_GFX_RLC_RESTORE_LIST_GPM_MEM` | `0x10` |
| `AMDGPU_INFO_FW_GFX_RLC_RESTORE_LIST_SRM_MEM` | `0x11` |
| `AMDGPU_INFO_FW_DMCU` | `0x12` |
| `AMDGPU_INFO_FW_TA` | `0x13` |
| `AMDGPU_INFO_FW_DMCUB` | `0x14` |
| `AMDGPU_INFO_FW_TOC` | `0x15` |
| `AMDGPU_INFO_FW_CAP` | `0x16` |
| `AMDGPU_INFO_FW_GFX_RLCP` | `0x17` |
| `AMDGPU_INFO_FW_GFX_RLCV` | `0x18` |
| `AMDGPU_INFO_FW_MES_KIQ` | `0x19` |
| `AMDGPU_INFO_FW_MES` | `0x1a` |
| `AMDGPU_INFO_FW_IMU` | `0x1b` |
| `AMDGPU_INFO_FW_VPE` | `0x1c` |
| `AMDGPU_INFO_FW_MP5` | `0x1d` |
| `AMDGPU_INFO_NUM_BYTES_MOVED` | `0x0f` |
| `AMDGPU_INFO_VRAM_USAGE` | `0x10` |
| `AMDGPU_INFO_GTT_USAGE` | `0x11` |
| `AMDGPU_INFO_GDS_CONFIG` | `0x13` |
| `AMDGPU_INFO_VRAM_GTT` | `0x14` |
| `AMDGPU_INFO_READ_MMR_REG` | `0x15` |
| `AMDGPU_INFO_DEV_INFO` | `0x16` |
| `AMDGPU_INFO_VIS_VRAM_USAGE` | `0x17` |
| `AMDGPU_INFO_NUM_EVICTIONS` | `0x18` |
| `AMDGPU_INFO_MEMORY` | `0x19` |
| `AMDGPU_INFO_VCE_CLOCK_TABLE` | `0x1A` |
| `AMDGPU_INFO_VBIOS` | `0x1B` |
| `AMDGPU_INFO_VBIOS_SIZE` | `0x1` |
| `AMDGPU_INFO_VBIOS_IMAGE` | `0x2` |
| `AMDGPU_INFO_VBIOS_INFO` | `0x3` |
| `AMDGPU_INFO_NUM_HANDLES` | `0x1C` |
| `AMDGPU_INFO_SENSOR` | `0x1D` |
| `AMDGPU_INFO_SENSOR_GFX_SCLK` | `0x1` |
| `AMDGPU_INFO_SENSOR_GFX_MCLK` | `0x2` |
| `AMDGPU_INFO_SENSOR_GPU_TEMP` | `0x3` |
| `AMDGPU_INFO_SENSOR_GPU_LOAD` | `0x4` |
| `AMDGPU_INFO_SENSOR_GPU_AVG_POWER` | `0x5` |
| `AMDGPU_INFO_SENSOR_VDDNB` | `0x6` |
| `AMDGPU_INFO_SENSOR_VDDGFX` | `0x7` |
| `AMDGPU_INFO_SENSOR_STABLE_PSTATE_GFX_SCLK` | `0x8` |
| `AMDGPU_INFO_SENSOR_STABLE_PSTATE_GFX_MCLK` | `0x9` |
| `AMDGPU_INFO_SENSOR_PEAK_PSTATE_GFX_SCLK` | `0xa` |
| `AMDGPU_INFO_SENSOR_PEAK_PSTATE_GFX_MCLK` | `0xb` |
| `AMDGPU_INFO_SENSOR_GPU_INPUT_POWER` | `0xc` |
| `AMDGPU_INFO_NUM_VRAM_CPU_PAGE_FAULTS` | `0x1E` |
| `AMDGPU_INFO_VRAM_LOST_COUNTER` | `0x1F` |
| `AMDGPU_INFO_RAS_ENABLED_FEATURES` | `0x20` |
| `AMDGPU_INFO_RAS_ENABLED_UMC` | `(1 << 0)` |
| `AMDGPU_INFO_RAS_ENABLED_SDMA` | `(1 << 1)` |
| `AMDGPU_INFO_RAS_ENABLED_GFX` | `(1 << 2)` |
| `AMDGPU_INFO_RAS_ENABLED_MMHUB` | `(1 << 3)` |
| `AMDGPU_INFO_RAS_ENABLED_ATHUB` | `(1 << 4)` |
| `AMDGPU_INFO_RAS_ENABLED_PCIE` | `(1 << 5)` |
| `AMDGPU_INFO_RAS_ENABLED_HDP` | `(1 << 6)` |
| `AMDGPU_INFO_RAS_ENABLED_XGMI` | `(1 << 7)` |
| `AMDGPU_INFO_RAS_ENABLED_DF` | `(1 << 8)` |
| `AMDGPU_INFO_RAS_ENABLED_SMN` | `(1 << 9)` |
| `AMDGPU_INFO_RAS_ENABLED_SEM` | `(1 << 10)` |
| `AMDGPU_INFO_RAS_ENABLED_MP0` | `(1 << 11)` |
| `AMDGPU_INFO_RAS_ENABLED_MP1` | `(1 << 12)` |
| `AMDGPU_INFO_RAS_ENABLED_FUSE` | `(1 << 13)` |
| `AMDGPU_INFO_VIDEO_CAPS` | `0x21` |
| `AMDGPU_INFO_VIDEO_CAPS_DECODE` | `0` |
| `AMDGPU_INFO_VIDEO_CAPS_ENCODE` | `1` |
| `AMDGPU_INFO_MAX_IBS` | `0x22` |
| `AMDGPU_INFO_GPUVM_FAULT` | `0x23` |
| `AMDGPU_INFO_UQ_FW_AREAS` | `0x24` |
| `AMDGPU_INFO_MMR_SE_INDEX_SHIFT` | `0` |
| `AMDGPU_INFO_MMR_SE_INDEX_MASK` | `0xff` |
| `AMDGPU_INFO_MMR_SH_INDEX_SHIFT` | `8` |
| `AMDGPU_INFO_MMR_SH_INDEX_MASK` | `0xff` |

### `AMDGPU_VRAM*`

| Name | Value |
|------|-------|
| `AMDGPU_VRAM_TYPE_UNKNOWN` | `0` |
| `AMDGPU_VRAM_TYPE_GDDR1` | `1` |
| `AMDGPU_VRAM_TYPE_DDR2` | `2` |
| `AMDGPU_VRAM_TYPE_GDDR3` | `3` |
| `AMDGPU_VRAM_TYPE_GDDR4` | `4` |
| `AMDGPU_VRAM_TYPE_GDDR5` | `5` |
| `AMDGPU_VRAM_TYPE_HBM` | `6` |
| `AMDGPU_VRAM_TYPE_DDR3` | `7` |
| `AMDGPU_VRAM_TYPE_DDR4` | `8` |
| `AMDGPU_VRAM_TYPE_GDDR6` | `9` |
| `AMDGPU_VRAM_TYPE_DDR5` | `10` |
| `AMDGPU_VRAM_TYPE_LPDDR4` | `11` |
| `AMDGPU_VRAM_TYPE_LPDDR5` | `12` |
| `AMDGPU_VRAM_TYPE_HBM3E` | `13` |
| `AMDGPU_VRAM_TYPE_HBM4` | `14` |

### `AMDGPU_VCE*`

| Name | Value |
|------|-------|
| `AMDGPU_VCE_CLOCK_TABLE_ENTRIES` | `6` |

### `AMDGPU_INFO*`

| Name | Value |
|------|-------|
| `AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_MPEG2` | `0` |
| `AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_MPEG4` | `1` |
| `AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_VC1` | `2` |
| `AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_MPEG4_AVC` | `3` |
| `AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_HEVC` | `4` |
| `AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_JPEG` | `5` |
| `AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_VP9` | `6` |
| `AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_AV1` | `7` |
| `AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_COUNT` | `8` |

### `AMDGPU_VMHUB*`

| Name | Value |
|------|-------|
| `AMDGPU_VMHUB_TYPE_MASK` | `0xff` |
| `AMDGPU_VMHUB_TYPE_SHIFT` | `0` |
| `AMDGPU_VMHUB_TYPE_GFX` | `0` |
| `AMDGPU_VMHUB_TYPE_MM0` | `1` |
| `AMDGPU_VMHUB_TYPE_MM1` | `2` |
| `AMDGPU_VMHUB_IDX_MASK` | `0xff00` |
| `AMDGPU_VMHUB_IDX_SHIFT` | `8` |

### `AMDGPU_FAMILY*`

| Name | Value |
|------|-------|
| `AMDGPU_FAMILY_UNKNOWN` | `0` |
| `AMDGPU_FAMILY_SI` | `110` |
| `AMDGPU_FAMILY_CI` | `120` |
| `AMDGPU_FAMILY_KV` | `125` |
| `AMDGPU_FAMILY_VI` | `130` |
| `AMDGPU_FAMILY_CZ` | `135` |
| `AMDGPU_FAMILY_AI` | `141` |
| `AMDGPU_FAMILY_RV` | `142` |
| `AMDGPU_FAMILY_NV` | `143` |
| `AMDGPU_FAMILY_VGH` | `144` |
| `AMDGPU_FAMILY_GC_11_0_0` | `145` |
| `AMDGPU_FAMILY_YC` | `146` |
| `AMDGPU_FAMILY_GC_11_0_1` | `148` |
| `AMDGPU_FAMILY_GC_10_3_6` | `149` |
| `AMDGPU_FAMILY_GC_10_3_7` | `151` |
| `AMDGPU_FAMILY_GC_11_5_0` | `150` |
| `AMDGPU_FAMILY_GC_11_5_4` | `154` |
| `AMDGPU_FAMILY_GC_12_0_0` | `152` |

### `AMDGPU_PROC*`

| Name | Value |
|------|-------|
| `AMDGPU_PROC_OPTIONS_OP_KFD_SIGBUS_DELAY` | `0` |
| `AMDGPU_PROC_OPTIONS_KFD_SIGBUS_DELAY_DISABLED` | `0xFFFFFFFFu` |

### `DRM_AMDGPU*`

| Name | Value |
|------|-------|
| `DRM_AMDGPU_UALINK_HANDLE_OP_EXPORT` | `0` |
| `DRM_AMDGPU_UALINK_HANDLE_OP_IMPORT` | `1` |

## Structures

### struct `drm_amdgpu_gem_create_in` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `bo_size` |  |
| 0x008 | 8 | __u64 | `alignment` |  |
| 0x010 | 8 | __u64 | `domains` |  |
| 0x018 | 8 | __u64 | `domain_flags` |  |

### struct `drm_amdgpu_gem_create_out` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `handle` |  |
| 0x004 | 4 | __u32 | `_pad` |  |

### union `drm_amdgpu_gem_create` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 32 | struct drm_amdgpu_gem_create_in | `in` |  |
| 0x000 | 8 | __u64 | `in.bo_size` |  |
| 0x008 | 8 | __u64 | `in.alignment` |  |
| 0x010 | 8 | __u64 | `in.domains` |  |
| 0x018 | 8 | __u64 | `in.domain_flags` |  |
| 0x000 | 8 | struct drm_amdgpu_gem_create_out | `out` |  |
| 0x000 | 4 | __u32 | `out.handle` |  |
| 0x004 | 4 | __u32 | `out._pad` |  |

### struct `drm_amdgpu_bo_list_in` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `operation` |  |
| 0x004 | 4 | __u32 | `list_handle` |  |
| 0x008 | 4 | __u32 | `bo_number` |  |
| 0x00C | 4 | __u32 | `bo_info_size` |  |
| 0x010 | 8 | __u64 | `bo_info_ptr` |  |

### struct `drm_amdgpu_bo_list_entry` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `bo_handle` |  |
| 0x004 | 4 | __u32 | `bo_priority` |  |

### struct `drm_amdgpu_bo_list_out` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `list_handle` |  |
| 0x004 | 4 | __u32 | `_pad` |  |

### union `drm_amdgpu_bo_list` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 24 | struct drm_amdgpu_bo_list_in | `in` |  |
| 0x000 | 4 | __u32 | `in.operation` |  |
| 0x004 | 4 | __u32 | `in.list_handle` |  |
| 0x008 | 4 | __u32 | `in.bo_number` |  |
| 0x00C | 4 | __u32 | `in.bo_info_size` |  |
| 0x010 | 8 | __u64 | `in.bo_info_ptr` |  |
| 0x000 | 8 | struct drm_amdgpu_bo_list_out | `out` |  |
| 0x000 | 4 | __u32 | `out.list_handle` |  |
| 0x004 | 4 | __u32 | `out._pad` |  |

### struct `drm_amdgpu_ctx_in` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `op` |  |
| 0x004 | 4 | __u32 | `flags` |  |
| 0x008 | 4 | __u32 | `ctx_id` |  |
| 0x00C | 4 | __s32 | `priority` |  |

### union `drm_amdgpu_ctx_out` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | struct | `alloc` |  |
| 0x000 | 4 | __u32 | `alloc.ctx_id` |  |
| 0x004 | 4 | __u32 | `alloc._pad` |  |
| 0x000 | 16 | struct | `state` |  |
| 0x000 | 8 | __u64 | `state.flags` |  |
| 0x008 | 4 | __u32 | `state.hangs` |  |
| 0x00C | 4 | __u32 | `state.reset_status` |  |
| 0x000 | 8 | struct | `pstate` |  |
| 0x000 | 4 | __u32 | `pstate.flags` |  |
| 0x004 | 4 | __u32 | `pstate._pad` |  |

### union `drm_amdgpu_ctx` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 16 | struct drm_amdgpu_ctx_in | `in` |  |
| 0x000 | 4 | __u32 | `in.op` |  |
| 0x004 | 4 | __u32 | `in.flags` |  |
| 0x008 | 4 | __u32 | `in.ctx_id` |  |
| 0x00C | 4 | __s32 | `in.priority` |  |
| 0x000 | 16 | union drm_amdgpu_ctx_out | `out` |  |
| 0x000 | 8 | struct | `out.alloc` |  |
| 0x000 | 4 | __u32 | `out.alloc.ctx_id` |  |
| 0x004 | 4 | __u32 | `out.alloc._pad` |  |
| 0x000 | 16 | struct | `out.state` |  |
| 0x000 | 8 | __u64 | `out.state.flags` |  |
| 0x008 | 4 | __u32 | `out.state.hangs` |  |
| 0x00C | 4 | __u32 | `out.state.reset_status` |  |
| 0x000 | 8 | struct | `out.pstate` |  |
| 0x000 | 4 | __u32 | `out.pstate.flags` |  |
| 0x004 | 4 | __u32 | `out.pstate._pad` |  |

### struct `drm_amdgpu_userq_in` (72 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `op` |  |
| 0x004 | 4 | __u32 | `queue_id` |  |
| 0x008 | 4 | __u32 | `ip_type` |  |
| 0x00C | 4 | __u32 | `doorbell_handle` |  |
| 0x010 | 4 | __u32 | `doorbell_offset` |  |
| 0x014 | 4 | __u32 | `flags` |  |
| 0x018 | 8 | __u64 | `queue_va` |  |
| 0x020 | 8 | __u64 | `queue_size` |  |
| 0x028 | 8 | __u64 | `rptr_va` |  |
| 0x030 | 8 | __u64 | `wptr_va` |  |
| 0x038 | 8 | __u64 | `mqd` |  |
| 0x040 | 8 | __u64 | `mqd_size` |  |

### struct `drm_amdgpu_userq_out` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `queue_id` |  |
| 0x004 | 4 | __u32 | `_pad` |  |

### union `drm_amdgpu_userq` (72 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 72 | struct drm_amdgpu_userq_in | `in` |  |
| 0x000 | 4 | __u32 | `in.op` |  |
| 0x004 | 4 | __u32 | `in.queue_id` |  |
| 0x008 | 4 | __u32 | `in.ip_type` |  |
| 0x00C | 4 | __u32 | `in.doorbell_handle` |  |
| 0x010 | 4 | __u32 | `in.doorbell_offset` |  |
| 0x014 | 4 | __u32 | `in.flags` |  |
| 0x018 | 8 | __u64 | `in.queue_va` |  |
| 0x020 | 8 | __u64 | `in.queue_size` |  |
| 0x028 | 8 | __u64 | `in.rptr_va` |  |
| 0x030 | 8 | __u64 | `in.wptr_va` |  |
| 0x038 | 8 | __u64 | `in.mqd` |  |
| 0x040 | 8 | __u64 | `in.mqd_size` |  |
| 0x000 | 8 | struct drm_amdgpu_userq_out | `out` |  |
| 0x000 | 4 | __u32 | `out.queue_id` |  |
| 0x004 | 4 | __u32 | `out._pad` |  |

### struct `drm_amdgpu_userq_mqd_gfx11` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `shadow_va` |  |
| 0x008 | 8 | __u64 | `csa_va` |  |

### struct `drm_amdgpu_userq_mqd_sdma_gfx11` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `csa_va` |  |

### struct `drm_amdgpu_userq_mqd_compute_gfx11` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `eop_va` |  |

### struct `drm_amdgpu_userq_signal` (56 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `queue_id` |  |
| 0x004 | 4 | __u32 | `pad` |  |
| 0x008 | 8 | __u64 | `syncobj_handles` |  |
| 0x010 | 2 | __u16 | `num_syncobj_handles` |  |
| 0x012 | 2 | __u16 | `pad0` |  |
| 0x014 | 4 | __u32 | `pad1` |  |
| 0x018 | 8 | __u64 | `bo_read_handles` |  |
| 0x020 | 8 | __u64 | `bo_write_handles` |  |
| 0x028 | 4 | __u32 | `num_bo_read_handles` |  |
| 0x02C | 4 | __u32 | `num_bo_write_handles` |  |
| 0x030 | 8 | __u64 | `syncobj_points` |  |

### struct `drm_amdgpu_userq_fence_info` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `va` |  |
| 0x008 | 8 | __u64 | `value` |  |

### struct `drm_amdgpu_userq_wait` (72 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `waitq_id` |  |
| 0x004 | 4 | __u32 | `pad` |  |
| 0x008 | 8 | __u64 | `syncobj_handles` |  |
| 0x010 | 8 | __u64 | `syncobj_timeline_handles` |  |
| 0x018 | 8 | __u64 | `syncobj_timeline_points` |  |
| 0x020 | 8 | __u64 | `bo_read_handles` |  |
| 0x028 | 8 | __u64 | `bo_write_handles` |  |
| 0x030 | 2 | __u16 | `num_syncobj_timeline_handles` |  |
| 0x032 | 2 | __u16 | `num_fences` |  |
| 0x034 | 2 | __u16 | `num_syncobj_handles` |  |
| 0x036 | 2 | __u16 | `pad0` |  |
| 0x038 | 4 | __u32 | `num_bo_read_handles` |  |
| 0x03C | 4 | __u32 | `num_bo_write_handles` |  |
| 0x040 | 8 | __u64 | `out_fences` |  |

### struct `drm_amdgpu_vm_in` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `op` |  |
| 0x004 | 4 | __u32 | `flags` |  |

### struct `drm_amdgpu_vm_out` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `flags` |  |

### union `drm_amdgpu_vm` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | struct drm_amdgpu_vm_in | `in` |  |
| 0x000 | 4 | __u32 | `in.op` |  |
| 0x004 | 4 | __u32 | `in.flags` |  |
| 0x000 | 8 | struct drm_amdgpu_vm_out | `out` |  |
| 0x000 | 8 | __u64 | `out.flags` |  |

### struct `drm_amdgpu_sched_in` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `op` |  |
| 0x004 | 4 | __u32 | `fd` |  |
| 0x008 | 4 | __s32 | `priority` |  |
| 0x00C | 4 | __u32 | `ctx_id` |  |

### union `drm_amdgpu_sched` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 16 | struct drm_amdgpu_sched_in | `in` |  |
| 0x000 | 4 | __u32 | `in.op` |  |
| 0x004 | 4 | __u32 | `in.fd` |  |
| 0x008 | 4 | __s32 | `in.priority` |  |
| 0x00C | 4 | __u32 | `in.ctx_id` |  |

### struct `drm_amdgpu_gem_userptr` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `addr` |  |
| 0x008 | 8 | __u64 | `size` |  |
| 0x010 | 4 | __u32 | `flags` |  |
| 0x014 | 4 | __u32 | `handle` |  |

### struct `drm_amdgpu_gem_metadata` (288 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `handle` |  |
| 0x004 | 4 | __u32 | `op` |  |
| 0x008 | 280 | struct | `data` |  |
| 0x008 | 8 | __u64 | `data.flags` |  |
| 0x010 | 8 | __u64 | `data.tiling_info` |  |
| 0x018 | 4 | __u32 | `data.data_size_bytes` |  |
| 0x01C | 256 | __u32[64] | `data.data` |  |

### struct `drm_amdgpu_gem_mmap_in` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `handle` |  |
| 0x004 | 4 | __u32 | `_pad` |  |

### struct `drm_amdgpu_gem_mmap_out` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `addr_ptr` |  |

### union `drm_amdgpu_gem_mmap` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | struct drm_amdgpu_gem_mmap_in | `in` |  |
| 0x000 | 4 | __u32 | `in.handle` |  |
| 0x004 | 4 | __u32 | `in._pad` |  |
| 0x000 | 8 | struct drm_amdgpu_gem_mmap_out | `out` |  |
| 0x000 | 8 | __u64 | `out.addr_ptr` |  |

### struct `drm_amdgpu_gem_wait_idle_in` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `handle` |  |
| 0x004 | 4 | __u32 | `flags` |  |
| 0x008 | 8 | __u64 | `timeout` |  |

### struct `drm_amdgpu_gem_wait_idle_out` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `status` |  |
| 0x004 | 4 | __u32 | `domain` |  |

### union `drm_amdgpu_gem_wait_idle` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 16 | struct drm_amdgpu_gem_wait_idle_in | `in` |  |
| 0x000 | 4 | __u32 | `in.handle` |  |
| 0x004 | 4 | __u32 | `in.flags` |  |
| 0x008 | 8 | __u64 | `in.timeout` |  |
| 0x000 | 8 | struct drm_amdgpu_gem_wait_idle_out | `out` |  |
| 0x000 | 4 | __u32 | `out.status` |  |
| 0x004 | 4 | __u32 | `out.domain` |  |

### struct `drm_amdgpu_wait_cs_in` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `handle` |  |
| 0x008 | 8 | __u64 | `timeout` |  |
| 0x010 | 4 | __u32 | `ip_type` |  |
| 0x014 | 4 | __u32 | `ip_instance` |  |
| 0x018 | 4 | __u32 | `ring` |  |
| 0x01C | 4 | __u32 | `ctx_id` |  |

### struct `drm_amdgpu_wait_cs_out` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `status` |  |

### union `drm_amdgpu_wait_cs` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 32 | struct drm_amdgpu_wait_cs_in | `in` |  |
| 0x000 | 8 | __u64 | `in.handle` |  |
| 0x008 | 8 | __u64 | `in.timeout` |  |
| 0x010 | 4 | __u32 | `in.ip_type` |  |
| 0x014 | 4 | __u32 | `in.ip_instance` |  |
| 0x018 | 4 | __u32 | `in.ring` |  |
| 0x01C | 4 | __u32 | `in.ctx_id` |  |
| 0x000 | 8 | struct drm_amdgpu_wait_cs_out | `out` |  |
| 0x000 | 8 | __u64 | `out.status` |  |

### struct `drm_amdgpu_fence` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `ctx_id` |  |
| 0x004 | 4 | __u32 | `ip_type` |  |
| 0x008 | 4 | __u32 | `ip_instance` |  |
| 0x00C | 4 | __u32 | `ring` |  |
| 0x010 | 8 | __u64 | `seq_no` |  |

### struct `drm_amdgpu_wait_fences_in` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `fences` |  |
| 0x008 | 4 | __u32 | `fence_count` |  |
| 0x00C | 4 | __u32 | `wait_all` |  |
| 0x010 | 8 | __u64 | `timeout_ns` |  |

### struct `drm_amdgpu_wait_fences_out` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `status` |  |
| 0x004 | 4 | __u32 | `first_signaled` |  |

### union `drm_amdgpu_wait_fences` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 24 | struct drm_amdgpu_wait_fences_in | `in` |  |
| 0x000 | 8 | __u64 | `in.fences` |  |
| 0x008 | 4 | __u32 | `in.fence_count` |  |
| 0x00C | 4 | __u32 | `in.wait_all` |  |
| 0x010 | 8 | __u64 | `in.timeout_ns` |  |
| 0x000 | 8 | struct drm_amdgpu_wait_fences_out | `out` |  |
| 0x000 | 4 | __u32 | `out.status` |  |
| 0x004 | 4 | __u32 | `out.first_signaled` |  |

### struct `drm_amdgpu_gem_vm_entry` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `addr` |  |
| 0x008 | 8 | __u64 | `size` |  |
| 0x010 | 8 | __u64 | `offset` |  |
| 0x018 | 8 | __u64 | `flags` |  |

### struct `drm_amdgpu_gem_op` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `handle` |  |
| 0x004 | 4 | __u32 | `op` |  |
| 0x008 | 8 | __u64 | `value` |  |
| 0x010 | 4 | __u32 | `num_entries` |  |
| 0x014 | 4 | __u32 | `padding` |  |

### struct `drm_amdgpu_gem_list_handles` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `entries` |  |
| 0x008 | 4 | __u32 | `num_entries` |  |
| 0x00C | 4 | __u32 | `padding` |  |

### struct `drm_amdgpu_gem_list_handles_entry` (40 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `gem_handle` |  |
| 0x004 | 4 | __u32 | `flags` |  |
| 0x008 | 8 | __u64 | `size` |  |
| 0x010 | 8 | __u64 | `preferred_domains` |  |
| 0x018 | 8 | __u64 | `alloc_flags` |  |
| 0x020 | 8 | __u64 | `alignment` |  |

### struct `drm_amdgpu_gem_va` (64 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `handle` |  |
| 0x004 | 4 | __u32 | `_pad` |  |
| 0x008 | 4 | __u32 | `operation` |  |
| 0x00C | 4 | __u32 | `flags` |  |
| 0x010 | 8 | __u64 | `va_address` |  |
| 0x018 | 8 | __u64 | `offset_in_bo` |  |
| 0x020 | 8 | __u64 | `map_size` |  |
| 0x028 | 8 | __u64 | `vm_timeline_point` |  |
| 0x030 | 4 | __u32 | `vm_timeline_syncobj_out` |  |
| 0x034 | 4 | __u32 | `num_syncobj_handles` |  |
| 0x038 | 8 | __u64 | `input_fence_syncobj_handles` |  |

### struct `drm_amdgpu_cs_chunk` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `chunk_id` |  |
| 0x004 | 4 | __u32 | `length_dw` |  |
| 0x008 | 8 | __u64 | `chunk_data` |  |

### struct `drm_amdgpu_cs_in` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `ctx_id` |  |
| 0x004 | 4 | __u32 | `bo_list_handle` |  |
| 0x008 | 4 | __u32 | `num_chunks` |  |
| 0x00C | 4 | __u32 | `flags` |  |
| 0x010 | 8 | __u64 | `chunks` |  |

### struct `drm_amdgpu_cs_out` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `handle` |  |

### union `drm_amdgpu_cs` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 24 | struct drm_amdgpu_cs_in | `in` |  |
| 0x000 | 4 | __u32 | `in.ctx_id` |  |
| 0x004 | 4 | __u32 | `in.bo_list_handle` |  |
| 0x008 | 4 | __u32 | `in.num_chunks` |  |
| 0x00C | 4 | __u32 | `in.flags` |  |
| 0x010 | 8 | __u64 | `in.chunks` |  |
| 0x000 | 8 | struct drm_amdgpu_cs_out | `out` |  |
| 0x000 | 8 | __u64 | `out.handle` |  |

### struct `drm_amdgpu_cs_chunk_ib` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `_pad` |  |
| 0x004 | 4 | __u32 | `flags` |  |
| 0x008 | 8 | __u64 | `va_start` |  |
| 0x010 | 4 | __u32 | `ib_bytes` |  |
| 0x014 | 4 | __u32 | `ip_type` |  |
| 0x018 | 4 | __u32 | `ip_instance` |  |
| 0x01C | 4 | __u32 | `ring` |  |

### struct `drm_amdgpu_cs_chunk_dep` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `ip_type` |  |
| 0x004 | 4 | __u32 | `ip_instance` |  |
| 0x008 | 4 | __u32 | `ring` |  |
| 0x00C | 4 | __u32 | `ctx_id` |  |
| 0x010 | 8 | __u64 | `handle` |  |

### struct `drm_amdgpu_cs_chunk_fence` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `handle` |  |
| 0x004 | 4 | __u32 | `offset` |  |

### struct `drm_amdgpu_cs_chunk_sem` (4 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `handle` |  |

### struct `drm_amdgpu_cs_chunk_syncobj` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `handle` |  |
| 0x004 | 4 | __u32 | `flags` |  |
| 0x008 | 8 | __u64 | `point` |  |

### union `drm_amdgpu_fence_to_handle` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 32 | struct | `in` |  |
| 0x000 | 24 | struct drm_amdgpu_fence | `in.fence` |  |
| 0x000 | 4 | __u32 | `in.fence.ctx_id` |  |
| 0x004 | 4 | __u32 | `in.fence.ip_type` |  |
| 0x008 | 4 | __u32 | `in.fence.ip_instance` |  |
| 0x00C | 4 | __u32 | `in.fence.ring` |  |
| 0x010 | 8 | __u64 | `in.fence.seq_no` |  |
| 0x018 | 4 | __u32 | `in.what` |  |
| 0x01C | 4 | __u32 | `in.pad` |  |
| 0x000 | 4 | struct | `out` |  |
| 0x000 | 4 | __u32 | `out.handle` |  |

### struct `drm_amdgpu_cs_chunk_data` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 32 | struct drm_amdgpu_cs_chunk_ib | `ib_data` |  |
| 0x000 | 4 | __u32 | `ib_data._pad` |  |
| 0x004 | 4 | __u32 | `ib_data.flags` |  |
| 0x008 | 8 | __u64 | `ib_data.va_start` |  |
| 0x010 | 4 | __u32 | `ib_data.ib_bytes` |  |
| 0x014 | 4 | __u32 | `ib_data.ip_type` |  |
| 0x018 | 4 | __u32 | `ib_data.ip_instance` |  |
| 0x01C | 4 | __u32 | `ib_data.ring` |  |
| 0x000 | 8 | struct drm_amdgpu_cs_chunk_fence | `fence_data` |  |
| 0x000 | 4 | __u32 | `fence_data.handle` |  |
| 0x004 | 4 | __u32 | `fence_data.offset` |  |

### struct `drm_amdgpu_cs_chunk_cp_gfx_shadow` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `shadow_va` |  |
| 0x008 | 8 | __u64 | `csa_va` |  |
| 0x010 | 8 | __u64 | `gds_va` |  |
| 0x018 | 8 | __u64 | `flags` |  |

### struct `drm_amdgpu_query_fw` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `fw_type` |  |
| 0x004 | 4 | __u32 | `ip_instance` |  |
| 0x008 | 4 | __u32 | `index` |  |
| 0x00C | 4 | __u32 | `_pad` |  |

### struct `drm_amdgpu_info` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `return_pointer` |  |
| 0x008 | 4 | __u32 | `return_size` |  |
| 0x00C | 4 | __u32 | `query` |  |
| 0x010 | 8 | struct | `mode_crtc` |  |
| 0x010 | 4 | __u32 | `mode_crtc.id` |  |
| 0x014 | 4 | __u32 | `mode_crtc._pad` |  |
| 0x010 | 8 | struct | `query_hw_ip` |  |
| 0x010 | 4 | __u32 | `query_hw_ip.type` |  |
| 0x014 | 4 | __u32 | `query_hw_ip.ip_instance` |  |
| 0x010 | 16 | struct | `read_mmr_reg` |  |
| 0x010 | 4 | __u32 | `read_mmr_reg.dword_offset` |  |
| 0x014 | 4 | __u32 | `read_mmr_reg.count` |  |
| 0x018 | 4 | __u32 | `read_mmr_reg.instance` |  |
| 0x01C | 4 | __u32 | `read_mmr_reg.flags` |  |
| 0x010 | 16 | struct drm_amdgpu_query_fw | `query_fw` |  |
| 0x010 | 4 | __u32 | `query_fw.fw_type` |  |
| 0x014 | 4 | __u32 | `query_fw.ip_instance` |  |
| 0x018 | 4 | __u32 | `query_fw.index` |  |
| 0x01C | 4 | __u32 | `query_fw._pad` |  |
| 0x010 | 8 | struct | `vbios_info` |  |
| 0x010 | 4 | __u32 | `vbios_info.type` |  |
| 0x014 | 4 | __u32 | `vbios_info.offset` |  |
| 0x010 | 4 | struct | `sensor_info` |  |
| 0x010 | 4 | __u32 | `sensor_info.type` |  |
| 0x010 | 4 | struct | `video_cap` |  |
| 0x010 | 4 | __u32 | `video_cap.type` |  |

### struct `drm_amdgpu_info_gds` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `gds_gfx_partition_size` |  |
| 0x004 | 4 | __u32 | `compute_partition_size` |  |
| 0x008 | 4 | __u32 | `gds_total_size` |  |
| 0x00C | 4 | __u32 | `gws_per_gfx_partition` |  |
| 0x010 | 4 | __u32 | `gws_per_compute_partition` |  |
| 0x014 | 4 | __u32 | `oa_per_gfx_partition` |  |
| 0x018 | 4 | __u32 | `oa_per_compute_partition` |  |
| 0x01C | 4 | __u32 | `_pad` |  |

### struct `drm_amdgpu_info_vram_gtt` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `vram_size` |  |
| 0x008 | 8 | __u64 | `vram_cpu_accessible_size` |  |
| 0x010 | 8 | __u64 | `gtt_size` |  |

### struct `drm_amdgpu_heap_info` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `total_heap_size` |  |
| 0x008 | 8 | __u64 | `usable_heap_size` |  |
| 0x010 | 8 | __u64 | `heap_usage` |  |
| 0x018 | 8 | __u64 | `max_allocation` |  |

### struct `drm_amdgpu_memory_info` (96 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 32 | struct drm_amdgpu_heap_info | `vram` |  |
| 0x000 | 8 | __u64 | `vram.total_heap_size` |  |
| 0x008 | 8 | __u64 | `vram.usable_heap_size` |  |
| 0x010 | 8 | __u64 | `vram.heap_usage` |  |
| 0x018 | 8 | __u64 | `vram.max_allocation` |  |
| 0x020 | 32 | struct drm_amdgpu_heap_info | `cpu_accessible_vram` |  |
| 0x020 | 8 | __u64 | `cpu_accessible_vram.total_heap_size` |  |
| 0x028 | 8 | __u64 | `cpu_accessible_vram.usable_heap_size` |  |
| 0x030 | 8 | __u64 | `cpu_accessible_vram.heap_usage` |  |
| 0x038 | 8 | __u64 | `cpu_accessible_vram.max_allocation` |  |
| 0x040 | 32 | struct drm_amdgpu_heap_info | `gtt` |  |
| 0x040 | 8 | __u64 | `gtt.total_heap_size` |  |
| 0x048 | 8 | __u64 | `gtt.usable_heap_size` |  |
| 0x050 | 8 | __u64 | `gtt.heap_usage` |  |
| 0x058 | 8 | __u64 | `gtt.max_allocation` |  |

### struct `drm_amdgpu_info_firmware` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `ver` |  |
| 0x004 | 4 | __u32 | `feature` |  |

### struct `drm_amdgpu_info_vbios` (200 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 64 | __u8[64] | `name` |  |
| 0x040 | 64 | __u8[64] | `vbios_pn` |  |
| 0x080 | 4 | __u32 | `version` |  |
| 0x084 | 4 | __u32 | `pad` |  |
| 0x088 | 32 | __u8[32] | `vbios_ver_str` |  |
| 0x0A8 | 32 | __u8[32] | `date` |  |

### struct `drm_amdgpu_info_device` (440 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `device_id` |  |
| 0x004 | 4 | __u32 | `chip_rev` |  |
| 0x008 | 4 | __u32 | `external_rev` |  |
| 0x00C | 4 | __u32 | `pci_rev` |  |
| 0x010 | 4 | __u32 | `family` |  |
| 0x014 | 4 | __u32 | `num_shader_engines` |  |
| 0x018 | 4 | __u32 | `num_shader_arrays_per_engine` |  |
| 0x01C | 4 | __u32 | `gpu_counter_freq` |  |
| 0x020 | 8 | __u64 | `max_engine_clock` |  |
| 0x028 | 8 | __u64 | `max_memory_clock` |  |
| 0x030 | 4 | __u32 | `cu_active_number` |  |
| 0x034 | 4 | __u32 | `cu_ao_mask` |  |
| 0x038 | 64 | __u32[16] | `cu_bitmap` |  |
| 0x078 | 4 | __u32 | `enabled_rb_pipes_mask` |  |
| 0x07C | 4 | __u32 | `num_rb_pipes` |  |
| 0x080 | 4 | __u32 | `num_hw_gfx_contexts` |  |
| 0x084 | 4 | __u32 | `pcie_gen` |  |
| 0x088 | 8 | __u64 | `ids_flags` |  |
| 0x090 | 8 | __u64 | `virtual_address_offset` |  |
| 0x098 | 8 | __u64 | `virtual_address_max` |  |
| 0x0A0 | 4 | __u32 | `virtual_address_alignment` |  |
| 0x0A4 | 4 | __u32 | `pte_fragment_size` |  |
| 0x0A8 | 4 | __u32 | `gart_page_size` |  |
| 0x0AC | 4 | __u32 | `ce_ram_size` |  |
| 0x0B0 | 4 | __u32 | `vram_type` |  |
| 0x0B4 | 4 | __u32 | `vram_bit_width` |  |
| 0x0B8 | 4 | __u32 | `vce_harvest_config` |  |
| 0x0BC | 4 | __u32 | `gc_double_offchip_lds_buf` |  |
| 0x0C0 | 8 | __u64 | `prim_buf_gpu_addr` |  |
| 0x0C8 | 8 | __u64 | `pos_buf_gpu_addr` |  |
| 0x0D0 | 8 | __u64 | `cntl_sb_buf_gpu_addr` |  |
| 0x0D8 | 8 | __u64 | `param_buf_gpu_addr` |  |
| 0x0E0 | 4 | __u32 | `prim_buf_size` |  |
| 0x0E4 | 4 | __u32 | `pos_buf_size` |  |
| 0x0E8 | 4 | __u32 | `cntl_sb_buf_size` |  |
| 0x0EC | 4 | __u32 | `param_buf_size` |  |
| 0x0F0 | 4 | __u32 | `wave_front_size` |  |
| 0x0F4 | 4 | __u32 | `num_shader_visible_vgprs` |  |
| 0x0F8 | 4 | __u32 | `num_cu_per_sh` |  |
| 0x0FC | 4 | __u32 | `num_tcc_blocks` |  |
| 0x100 | 4 | __u32 | `gs_vgt_table_depth` |  |
| 0x104 | 4 | __u32 | `gs_prim_buffer_depth` |  |
| 0x108 | 4 | __u32 | `max_gs_waves_per_vgt` |  |
| 0x10C | 4 | __u32 | `pcie_num_lanes` |  |
| 0x110 | 64 | __u32[16] | `cu_ao_bitmap` |  |
| 0x150 | 8 | __u64 | `high_va_offset` |  |
| 0x158 | 8 | __u64 | `high_va_max` |  |
| 0x160 | 4 | __u32 | `pa_sc_tile_steering_override` |  |
| 0x164 | 4 | __u32 | `pad` |  |
| 0x168 | 8 | __u64 | `tcc_disabled_mask` |  |
| 0x170 | 8 | __u64 | `min_engine_clock` |  |
| 0x178 | 8 | __u64 | `min_memory_clock` |  |
| 0x180 | 4 | __u32 | `tcp_cache_size` |  |
| 0x184 | 4 | __u32 | `num_sqc_per_wgp` |  |
| 0x188 | 4 | __u32 | `sqc_data_cache_size` |  |
| 0x18C | 4 | __u32 | `sqc_inst_cache_size` |  |
| 0x190 | 4 | __u32 | `gl1c_cache_size` |  |
| 0x194 | 4 | __u32 | `gl2c_cache_size` |  |
| 0x198 | 8 | __u64 | `mall_size` |  |
| 0x1A0 | 4 | __u32 | `enabled_rb_pipes_mask_hi` |  |
| 0x1A4 | 4 | __u32 | `shadow_size` |  |
| 0x1A8 | 4 | __u32 | `shadow_alignment` |  |
| 0x1AC | 4 | __u32 | `csa_size` |  |
| 0x1B0 | 4 | __u32 | `csa_alignment` |  |
| 0x1B4 | 4 | __u32 | `userq_ip_mask` |  |

### struct `drm_amdgpu_info_hw_ip` (40 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `hw_ip_version_major` |  |
| 0x004 | 4 | __u32 | `hw_ip_version_minor` |  |
| 0x008 | 8 | __u64 | `capabilities_flags` |  |
| 0x010 | 4 | __u32 | `ib_start_alignment` |  |
| 0x014 | 4 | __u32 | `ib_size_alignment` |  |
| 0x018 | 4 | __u32 | `available_rings` |  |
| 0x01C | 4 | __u32 | `ip_discovery_version` |  |
| 0x020 | 4 | __u32 | `userq_num_slots` |  |

### struct `drm_amdgpu_info_num_handles` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `uvd_max_handles` |  |
| 0x004 | 4 | __u32 | `uvd_used_handles` |  |

### struct `drm_amdgpu_info_vce_clock_table_entry` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `sclk` |  |
| 0x004 | 4 | __u32 | `mclk` |  |
| 0x008 | 4 | __u32 | `eclk` |  |
| 0x00C | 4 | __u32 | `pad` |  |

### struct `drm_amdgpu_info_vce_clock_table` (104 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 96 | struct drm_amdgpu_info_vce_clock_table_entry[6] | `entries` |  |
| 0x060 | 4 | __u32 | `num_valid_entries` |  |
| 0x064 | 4 | __u32 | `pad` |  |

### struct `drm_amdgpu_info_video_codec_info` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `valid` |  |
| 0x004 | 4 | __u32 | `max_width` |  |
| 0x008 | 4 | __u32 | `max_height` |  |
| 0x00C | 4 | __u32 | `max_pixels_per_frame` |  |
| 0x010 | 4 | __u32 | `max_level` |  |
| 0x014 | 4 | __u32 | `pad` |  |

### struct `drm_amdgpu_info_video_caps` (192 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 192 | struct drm_amdgpu_info_video_codec_info[8] | `codec_info` |  |

### struct `drm_amdgpu_info_gpuvm_fault` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | __u64 | `addr` |  |
| 0x008 | 4 | __u32 | `status` |  |
| 0x00C | 4 | __u32 | `vmhub` |  |

### struct `drm_amdgpu_info_uq_metadata_gfx` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `shadow_size` |  |
| 0x004 | 4 | __u32 | `shadow_alignment` |  |
| 0x008 | 4 | __u32 | `csa_size` |  |
| 0x00C | 4 | __u32 | `csa_alignment` |  |

### struct `drm_amdgpu_info_uq_metadata_compute` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `eop_size` |  |
| 0x004 | 4 | __u32 | `eop_alignment` |  |

### struct `drm_amdgpu_info_uq_metadata_sdma` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `csa_size` |  |
| 0x004 | 4 | __u32 | `csa_alignment` |  |

### struct `drm_amdgpu_info_uq_metadata` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 16 | struct drm_amdgpu_info_uq_metadata_gfx | `gfx` |  |
| 0x000 | 4 | __u32 | `gfx.shadow_size` |  |
| 0x004 | 4 | __u32 | `gfx.shadow_alignment` |  |
| 0x008 | 4 | __u32 | `gfx.csa_size` |  |
| 0x00C | 4 | __u32 | `gfx.csa_alignment` |  |
| 0x000 | 8 | struct drm_amdgpu_info_uq_metadata_compute | `compute` |  |
| 0x000 | 4 | __u32 | `compute.eop_size` |  |
| 0x004 | 4 | __u32 | `compute.eop_alignment` |  |
| 0x000 | 8 | struct drm_amdgpu_info_uq_metadata_sdma | `sdma` |  |
| 0x000 | 4 | __u32 | `sdma.csa_size` |  |
| 0x004 | 4 | __u32 | `sdma.csa_alignment` |  |

### struct `drm_amdgpu_proc_options` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `op` |  |
| 0x004 | 4 | struct | `kfd_sigbus_delay` |  |
| 0x004 | 4 | __u32 | `kfd_sigbus_delay.value` |  |

### struct `drm_amdgpu_ualink_handle_in` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | __u32 | `op` |  |
| 0x004 | 4 | __u32 | `flags` |  |
| 0x008 | 4 | __u32 | `gem_handle` |  |
| 0x008 | 16 | __u64[2] | `import_ualink_handle` |  |

### union `drm_amdgpu_ualink_handle_out` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 16 | __u64[2] | `export_ualink_handle` |  |
| 0x000 | 4 | __u32 | `import_dmabuf_handle` |  |

### union `drm_amdgpu_ualink_handle` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 24 | struct drm_amdgpu_ualink_handle_in | `in` |  |
| 0x000 | 4 | __u32 | `in.op` |  |
| 0x004 | 4 | __u32 | `in.flags` |  |
| 0x008 | 4 | __u32 | `in.gem_handle` |  |
| 0x008 | 16 | __u64[2] | `in.import_ualink_handle` |  |
| 0x000 | 16 | union drm_amdgpu_ualink_handle_out | `out` |  |
| 0x000 | 16 | __u64[2] | `out.export_ualink_handle` |  |
| 0x000 | 4 | __u32 | `out.import_dmabuf_handle` |  |

