# VMware SVGA: Linux vmwgfx kernel-to-user interface

Companion to [Svga.md](Svga.md). Generated from Linux `include/uapi/drm/vmwgfx_drm.h` (commit 21eda3ea) and the ioctl table in
`drivers/gpu/drm/vmwgfx/vmwgfx_drv.c`. Offsets and sizes are for x86-64 and were computed by compiling the header.

## 1. Ioctls

Command number = DRM_COMMAND_BASE (0x40) + the value below.

| Nr | Ioctl nr | Name | Direction | Argument | DRM flags |
|---|---|---|---|---|---|
| 0 | 0x40 | DRM_VMW_GET_PARAM | IOWR | struct drm_vmw_getparam_arg | DRM_RENDER_ALLOW |
| 1 | 0x41 | DRM_VMW_ALLOC_DMABUF | IOWR | union drm_vmw_alloc_dmabuf_arg | DRM_RENDER_ALLOW |
| 2 | 0x42 | DRM_VMW_UNREF_DMABUF | IOW | struct drm_vmw_unref_dmabuf_arg | DRM_RENDER_ALLOW |
| 3 | 0x43 | DRM_VMW_CURSOR_BYPASS | IOW | struct drm_vmw_cursor_bypass_arg | DRM_MASTER |
| 4 | 0x44 | DRM_VMW_CONTROL_STREAM | IOW | struct drm_vmw_control_stream_arg | DRM_MASTER |
| 5 | 0x45 | DRM_VMW_CLAIM_STREAM | IOR | struct drm_vmw_stream_arg | DRM_MASTER |
| 6 | 0x46 | DRM_VMW_UNREF_STREAM | IOW | struct drm_vmw_stream_arg | DRM_MASTER |
| 7 | 0x47 | DRM_VMW_CREATE_CONTEXT | IOR | struct drm_vmw_context_arg | DRM_RENDER_ALLOW |
| 8 | 0x48 | DRM_VMW_UNREF_CONTEXT | IOW | struct drm_vmw_context_arg | DRM_RENDER_ALLOW |
| 9 | 0x49 | DRM_VMW_CREATE_SURFACE | IOWR | union drm_vmw_surface_create_arg | DRM_RENDER_ALLOW |
| 10 | 0x4A | DRM_VMW_UNREF_SURFACE | IOW | struct drm_vmw_surface_arg | DRM_RENDER_ALLOW |
| 11 | 0x4B | DRM_VMW_REF_SURFACE | IOWR | union drm_vmw_surface_reference_arg | DRM_RENDER_ALLOW |
| 12 | 0x4C | DRM_VMW_EXECBUF | IOW | struct drm_vmw_execbuf_arg | DRM_RENDER_ALLOW |
| 13 | 0x4D | DRM_VMW_GET_3D_CAP | IOW | struct drm_vmw_get_3d_cap_arg | DRM_RENDER_ALLOW |
| 14 | 0x4E | DRM_VMW_FENCE_WAIT | IOWR | struct drm_vmw_fence_wait_arg | DRM_RENDER_ALLOW |
| 15 | 0x4F | DRM_VMW_FENCE_SIGNALED | IOWR | struct drm_vmw_fence_signaled_arg | DRM_RENDER_ALLOW |
| 16 | 0x50 | DRM_VMW_FENCE_UNREF | IOW | struct drm_vmw_fence_arg | DRM_RENDER_ALLOW |
| 17 | 0x51 | DRM_VMW_FENCE_EVENT | IOW | struct drm_vmw_fence_event_arg | DRM_RENDER_ALLOW |
| 18 | 0x52 | DRM_VMW_PRESENT | IOW | struct drm_vmw_present_arg | DRM_MASTER \| DRM_AUTH |
| 19 | 0x53 | DRM_VMW_PRESENT_READBACK | IOW | struct drm_vmw_present_readback_arg | DRM_MASTER \| DRM_AUTH |
| 20 | 0x54 | DRM_VMW_UPDATE_LAYOUT | IOW | struct drm_vmw_update_layout_arg | DRM_RENDER_ALLOW |
| 21 | 0x55 | DRM_VMW_CREATE_SHADER | IOWR | struct drm_vmw_shader_create_arg | DRM_RENDER_ALLOW |
| 22 | 0x56 | DRM_VMW_UNREF_SHADER | IOW | struct drm_vmw_shader_arg | DRM_RENDER_ALLOW |
| 23 | 0x57 | DRM_VMW_GB_SURFACE_CREATE | IOWR | union drm_vmw_gb_surface_create_arg | DRM_RENDER_ALLOW |
| 24 | 0x58 | DRM_VMW_GB_SURFACE_REF | IOWR | union drm_vmw_gb_surface_reference_arg | DRM_RENDER_ALLOW |
| 25 | 0x59 | DRM_VMW_SYNCCPU | IOW | struct drm_vmw_synccpu_arg | DRM_RENDER_ALLOW |
| 26 | 0x5A | DRM_VMW_CREATE_EXTENDED_CONTEXT | IOWR | struct drm_vmw_context_arg | DRM_RENDER_ALLOW |
| 27 | 0x5B | DRM_VMW_GB_SURFACE_CREATE_EXT | IOWR | union drm_vmw_gb_surface_create_ext_arg | DRM_RENDER_ALLOW |
| 28 | 0x5C | DRM_VMW_GB_SURFACE_REF_EXT | IOWR | union drm_vmw_gb_surface_reference_ext_arg | DRM_RENDER_ALLOW |
| 29 | 0x5D | DRM_VMW_MSG | IOWR | struct drm_vmw_msg_arg | DRM_RENDER_ALLOW |
| 30 | 0x5E | DRM_VMW_MKSSTAT_RESET | IO |  | DRM_RENDER_ALLOW |
| 31 | 0x5F | DRM_VMW_MKSSTAT_ADD | IOWR | struct drm_vmw_mksstat_add_arg | DRM_RENDER_ALLOW |
| 32 | 0x60 | DRM_VMW_MKSSTAT_REMOVE | IOW | struct drm_vmw_mksstat_remove_arg | DRM_RENDER_ALLOW |

## 2. Constants

| Name | Value |
|---|---|
| DRM_VMW_MAX_SURFACE_FACES | 6 |
| DRM_VMW_MAX_MIP_LEVELS | 24 (0x18) |
| DRM_VMW_ALLOC_BO | 1 |
| DRM_VMW_HANDLE_CLOSE | 2 |
| DRM_VMW_PARAM_NUM_STREAMS | 0 |
| DRM_VMW_PARAM_NUM_FREE_STREAMS | 1 |
| DRM_VMW_PARAM_3D | 2 |
| DRM_VMW_PARAM_HW_CAPS | 3 |
| DRM_VMW_PARAM_FIFO_CAPS | 4 |
| DRM_VMW_PARAM_MAX_FB_SIZE | 5 |
| DRM_VMW_PARAM_FIFO_HW_VERSION | 6 |
| DRM_VMW_PARAM_MAX_SURF_MEMORY | 7 |
| DRM_VMW_PARAM_3D_CAPS_SIZE | 8 |
| DRM_VMW_PARAM_MAX_MOB_MEMORY | 9 |
| DRM_VMW_PARAM_MAX_MOB_SIZE | 10 (0xA) |
| DRM_VMW_PARAM_SCREEN_TARGET | 11 (0xB) |
| DRM_VMW_PARAM_DX | 12 (0xC) |
| DRM_VMW_PARAM_HW_CAPS2 | 13 (0xD) |
| DRM_VMW_PARAM_SM4_1 | 14 (0xE) |
| DRM_VMW_PARAM_SM5 | 15 (0xF) |
| DRM_VMW_PARAM_GL43 | 16 (0x10) |
| DRM_VMW_PARAM_DEVICE_ID | 17 (0x11) |
| DRM_VMW_EXECBUF_VERSION | 2 |
| DRM_VMW_EXECBUF_FLAG_IMPORT_FENCE_FD | 1 |
| DRM_VMW_EXECBUF_FLAG_EXPORT_FENCE_FD | 2 |
| DRM_VMW_CURSOR_BYPASS_ALL | 1 |
| DRM_VMW_CURSOR_BYPASS_FLAGS | 1 |
| DRM_VMW_FENCE_FLAG_EXEC | 1 |
| DRM_VMW_FENCE_FLAG_QUERY | 2 |
| DRM_VMW_WAIT_OPTION_UNREF | 1 |
| DRM_VMW_EVENT_FENCE_SIGNALED | 2147483648 (0x80000000) |
| DRM_VMW_FE_FLAG_REQ_TIME | 1 |
| DRM_VMW_HANDLE_LEGACY (enum drm_vmw_handle_type) | 0 |
| DRM_VMW_HANDLE_PRIME (enum drm_vmw_handle_type) | 1 |
| drm_vmw_shader_type_vs (enum drm_vmw_shader_type) | 0 |
| drm_vmw_shader_type_ps (enum drm_vmw_shader_type) | 1 |
| drm_vmw_surface_flag_shareable (enum drm_vmw_surface_flags) | 1 |
| drm_vmw_surface_flag_scanout (enum drm_vmw_surface_flags) | 2 |
| drm_vmw_surface_flag_create_buffer (enum drm_vmw_surface_flags) | 4 |
| drm_vmw_surface_flag_coherent (enum drm_vmw_surface_flags) | 8 |
| drm_vmw_synccpu_read (enum drm_vmw_synccpu_flags) | 1 |
| drm_vmw_synccpu_write (enum drm_vmw_synccpu_flags) | 2 |
| drm_vmw_synccpu_dontblock (enum drm_vmw_synccpu_flags) | 4 |
| drm_vmw_synccpu_allow_cs (enum drm_vmw_synccpu_flags) | 8 |
| drm_vmw_synccpu_grab (enum drm_vmw_synccpu_op) | 0 |
| drm_vmw_synccpu_release (enum drm_vmw_synccpu_op) | 1 |
| drm_vmw_context_legacy (enum drm_vmw_extended_context) | 0 |
| drm_vmw_context_dx (enum drm_vmw_extended_context) | 1 |
| drm_vmw_gb_surface_v1 (enum drm_vmw_surface_version) | 0 |

## 3. Structures

### struct drm_vmw_getparam_arg (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | __u64 | value |
| 8 | 4 | __u32 | param |
| 12 | 4 | __u32 | pad64 |

### struct drm_vmw_context_arg (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __s32 | cid |
| 4 | 4 | __u32 | pad64 |

### struct drm_vmw_surface_create_req (48 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | flags |
| 4 | 4 | __u32 | format |
| 8 | 24 | __u32 | mip_levels[6] |
| 32 | 8 | __u64 | size_addr |
| 40 | 4 | __s32 | shareable |
| 44 | 4 | __s32 | scanout |

### struct drm_vmw_surface_arg (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __s32 | sid |
| 4 | 4 | enum drm_vmw_handle_type | handle_type |

### struct drm_vmw_size (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | width |
| 4 | 4 | __u32 | height |
| 8 | 4 | __u32 | depth |
| 12 | 4 | __u32 | pad64 |

### union drm_vmw_surface_create_arg (48 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | struct | rep (struct) |
| 0 | 4 | __s32 | rep.sid |
| 4 | 4 | enum drm_vmw_handle_type | rep.handle_type |
| 0 | 48 | struct | req (struct) |
| 0 | 4 | __u32 | req.flags |
| 4 | 4 | __u32 | req.format |
| 8 | 24 | __u32 | req.mip_levels[6] |
| 32 | 8 | __u64 | req.size_addr |
| 40 | 4 | __s32 | req.shareable |
| 44 | 4 | __s32 | req.scanout |

### union drm_vmw_surface_reference_arg (48 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 48 | struct | rep (struct) |
| 0 | 4 | __u32 | rep.flags |
| 4 | 4 | __u32 | rep.format |
| 8 | 24 | __u32 | rep.mip_levels[6] |
| 32 | 8 | __u64 | rep.size_addr |
| 40 | 4 | __s32 | rep.shareable |
| 44 | 4 | __s32 | rep.scanout |
| 0 | 8 | struct | req (struct) |
| 0 | 4 | __s32 | req.sid |
| 4 | 4 | enum drm_vmw_handle_type | req.handle_type |

### struct drm_vmw_execbuf_arg (40 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | __u64 | commands |
| 8 | 4 | __u32 | command_size |
| 12 | 4 | __u32 | throttle_us |
| 16 | 8 | __u64 | fence_rep |
| 24 | 4 | __u32 | version |
| 28 | 4 | __u32 | flags |
| 32 | 4 | __u32 | context_handle |
| 36 | 4 | __s32 | imported_fence_fd |

### struct drm_vmw_fence_rep (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | handle |
| 4 | 4 | __u32 | mask |
| 8 | 4 | __u32 | seqno |
| 12 | 4 | __u32 | passed_seqno |
| 16 | 4 | __s32 | fd |
| 20 | 4 | __s32 | error |

### struct drm_vmw_alloc_bo_req (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | size |
| 4 | 4 | __u32 | pad64 |

### struct drm_vmw_bo_rep (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | __u64 | map_handle |
| 8 | 4 | __u32 | handle |
| 12 | 4 | __u32 | cur_gmr_id |
| 16 | 4 | __u32 | cur_gmr_offset |
| 20 | 4 | __u32 | pad64 |

### union drm_vmw_alloc_bo_arg (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | struct | req (struct) |
| 0 | 4 | __u32 | req.size |
| 4 | 4 | __u32 | req.pad64 |
| 0 | 24 | struct | rep (struct) |
| 0 | 8 | __u64 | rep.map_handle |
| 8 | 4 | __u32 | rep.handle |
| 12 | 4 | __u32 | rep.cur_gmr_id |
| 16 | 4 | __u32 | rep.cur_gmr_offset |
| 20 | 4 | __u32 | rep.pad64 |

### struct drm_vmw_rect (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __s32 | x |
| 4 | 4 | __s32 | y |
| 8 | 4 | __u32 | w |
| 12 | 4 | __u32 | h |

### struct drm_vmw_control_stream_arg (88 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | stream_id |
| 4 | 4 | __u32 | enabled |
| 8 | 4 | __u32 | flags |
| 12 | 4 | __u32 | color_key |
| 16 | 4 | __u32 | handle |
| 20 | 4 | __u32 | offset |
| 24 | 4 | __s32 | format |
| 28 | 4 | __u32 | size |
| 32 | 4 | __u32 | width |
| 36 | 4 | __u32 | height |
| 40 | 12 | __u32 | pitch[3] |
| 52 | 4 | __u32 | pad64 |
| 56 | 16 | struct | src (struct) |
| 56 | 4 | __s32 | src.x |
| 60 | 4 | __s32 | src.y |
| 64 | 4 | __u32 | src.w |
| 68 | 4 | __u32 | src.h |
| 72 | 16 | struct | dst (struct) |
| 72 | 4 | __s32 | dst.x |
| 76 | 4 | __s32 | dst.y |
| 80 | 4 | __u32 | dst.w |
| 84 | 4 | __u32 | dst.h |

### struct drm_vmw_cursor_bypass_arg (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | flags |
| 4 | 4 | __u32 | crtc_id |
| 8 | 4 | __s32 | xpos |
| 12 | 4 | __s32 | ypos |
| 16 | 4 | __s32 | xhot |
| 20 | 4 | __s32 | yhot |

### struct drm_vmw_stream_arg (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | stream_id |
| 4 | 4 | __u32 | pad64 |

### struct drm_vmw_get_3d_cap_arg (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | __u64 | buffer |
| 8 | 4 | __u32 | max_size |
| 12 | 4 | __u32 | pad64 |

### struct drm_vmw_fence_wait_arg (40 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | handle |
| 4 | 4 | __s32 | cookie_valid |
| 8 | 8 | __u64 | kernel_cookie |
| 16 | 8 | __u64 | timeout_us |
| 24 | 4 | __s32 | lazy |
| 28 | 4 | __s32 | flags |
| 32 | 4 | __s32 | wait_options |
| 36 | 4 | __s32 | pad64 |

### struct drm_vmw_fence_signaled_arg (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | handle |
| 4 | 4 | __u32 | flags |
| 8 | 4 | __s32 | signaled |
| 12 | 4 | __u32 | passed_seqno |
| 16 | 4 | __u32 | signaled_flags |
| 20 | 4 | __u32 | pad64 |

### struct drm_vmw_fence_arg (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | handle |
| 4 | 4 | __u32 | pad64 |

### struct drm_vmw_event_fence (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | struct | base (struct) |
| 0 | 4 | __u32 | base.type |
| 4 | 4 | __u32 | base.length |
| 8 | 8 | __u64 | user_data |
| 16 | 4 | __u32 | tv_sec |
| 20 | 4 | __u32 | tv_usec |

### struct drm_vmw_fence_event_arg (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | __u64 | fence_rep |
| 8 | 8 | __u64 | user_data |
| 16 | 4 | __u32 | handle |
| 20 | 4 | __u32 | flags |

### struct drm_vmw_present_arg (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | fb_id |
| 4 | 4 | __u32 | sid |
| 8 | 4 | __s32 | dest_x |
| 12 | 4 | __s32 | dest_y |
| 16 | 8 | __u64 | clips_ptr |
| 24 | 4 | __u32 | num_clips |
| 28 | 4 | __u32 | pad64 |

### struct drm_vmw_present_readback_arg (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | fb_id |
| 4 | 4 | __u32 | num_clips |
| 8 | 8 | __u64 | clips_ptr |
| 16 | 8 | __u64 | fence_rep |

### struct drm_vmw_update_layout_arg (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | num_outputs |
| 4 | 4 | __u32 | pad64 |
| 8 | 8 | __u64 | rects |

### struct drm_vmw_shader_create_arg (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | enum drm_vmw_shader_type | shader_type |
| 4 | 4 | __u32 | size |
| 8 | 4 | __u32 | buffer_handle |
| 12 | 4 | __u32 | shader_handle |
| 16 | 8 | __u64 | offset |

### struct drm_vmw_shader_arg (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | handle |
| 4 | 4 | __u32 | pad64 |

### struct drm_vmw_gb_surface_create_req (48 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | svga3d_flags |
| 4 | 4 | __u32 | format |
| 8 | 4 | __u32 | mip_levels |
| 12 | 4 | enum drm_vmw_surface_flags | drm_surface_flags |
| 16 | 4 | __u32 | multisample_count |
| 20 | 4 | __u32 | autogen_filter |
| 24 | 4 | __u32 | buffer_handle |
| 28 | 4 | __u32 | array_size |
| 32 | 16 | struct | base_size (struct) |
| 32 | 4 | __u32 | base_size.width |
| 36 | 4 | __u32 | base_size.height |
| 40 | 4 | __u32 | base_size.depth |
| 44 | 4 | __u32 | base_size.pad64 |

### struct drm_vmw_gb_surface_create_rep (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | handle |
| 4 | 4 | __u32 | backup_size |
| 8 | 4 | __u32 | buffer_handle |
| 12 | 4 | __u32 | buffer_size |
| 16 | 8 | __u64 | buffer_map_handle |

### union drm_vmw_gb_surface_create_arg (48 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 24 | struct | rep (struct) |
| 0 | 4 | __u32 | rep.handle |
| 4 | 4 | __u32 | rep.backup_size |
| 8 | 4 | __u32 | rep.buffer_handle |
| 12 | 4 | __u32 | rep.buffer_size |
| 16 | 8 | __u64 | rep.buffer_map_handle |
| 0 | 48 | struct | req (struct) |
| 0 | 4 | __u32 | req.svga3d_flags |
| 4 | 4 | __u32 | req.format |
| 8 | 4 | __u32 | req.mip_levels |
| 12 | 4 | enum drm_vmw_surface_flags | req.drm_surface_flags |
| 16 | 4 | __u32 | req.multisample_count |
| 20 | 4 | __u32 | req.autogen_filter |
| 24 | 4 | __u32 | req.buffer_handle |
| 28 | 4 | __u32 | req.array_size |
| 32 | 16 | struct | req.base_size (struct) |
| 32 | 4 | __u32 | req.base_size.width |
| 36 | 4 | __u32 | req.base_size.height |
| 40 | 4 | __u32 | req.base_size.depth |
| 44 | 4 | __u32 | req.base_size.pad64 |

### struct drm_vmw_gb_surface_ref_rep (72 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 48 | struct | creq (struct) |
| 0 | 4 | __u32 | creq.svga3d_flags |
| 4 | 4 | __u32 | creq.format |
| 8 | 4 | __u32 | creq.mip_levels |
| 12 | 4 | enum drm_vmw_surface_flags | creq.drm_surface_flags |
| 16 | 4 | __u32 | creq.multisample_count |
| 20 | 4 | __u32 | creq.autogen_filter |
| 24 | 4 | __u32 | creq.buffer_handle |
| 28 | 4 | __u32 | creq.array_size |
| 32 | 16 | struct | creq.base_size (struct) |
| 32 | 4 | __u32 | creq.base_size.width |
| 36 | 4 | __u32 | creq.base_size.height |
| 40 | 4 | __u32 | creq.base_size.depth |
| 44 | 4 | __u32 | creq.base_size.pad64 |
| 48 | 24 | struct | crep (struct) |
| 48 | 4 | __u32 | crep.handle |
| 52 | 4 | __u32 | crep.backup_size |
| 56 | 4 | __u32 | crep.buffer_handle |
| 60 | 4 | __u32 | crep.buffer_size |
| 64 | 8 | __u64 | crep.buffer_map_handle |

### union drm_vmw_gb_surface_reference_arg (72 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 72 | struct | rep (struct) |
| 0 | 48 | struct | rep.creq (struct) |
| 0 | 4 | __u32 | rep.creq.svga3d_flags |
| 4 | 4 | __u32 | rep.creq.format |
| 8 | 4 | __u32 | rep.creq.mip_levels |
| 12 | 4 | enum drm_vmw_surface_flags | rep.creq.drm_surface_flags |
| 16 | 4 | __u32 | rep.creq.multisample_count |
| 20 | 4 | __u32 | rep.creq.autogen_filter |
| 24 | 4 | __u32 | rep.creq.buffer_handle |
| 28 | 4 | __u32 | rep.creq.array_size |
| 32 | 16 | struct | rep.creq.base_size (struct) |
| 32 | 4 | __u32 | rep.creq.base_size.width |
| 36 | 4 | __u32 | rep.creq.base_size.height |
| 40 | 4 | __u32 | rep.creq.base_size.depth |
| 44 | 4 | __u32 | rep.creq.base_size.pad64 |
| 48 | 24 | struct | rep.crep (struct) |
| 48 | 4 | __u32 | rep.crep.handle |
| 52 | 4 | __u32 | rep.crep.backup_size |
| 56 | 4 | __u32 | rep.crep.buffer_handle |
| 60 | 4 | __u32 | rep.crep.buffer_size |
| 64 | 8 | __u64 | rep.crep.buffer_map_handle |
| 0 | 8 | struct | req (struct) |
| 0 | 4 | __s32 | req.sid |
| 4 | 4 | enum drm_vmw_handle_type | req.handle_type |

### struct drm_vmw_synccpu_arg (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | enum drm_vmw_synccpu_op | op |
| 4 | 4 | enum drm_vmw_synccpu_flags | flags |
| 8 | 4 | __u32 | handle |
| 12 | 4 | __u32 | pad64 |

### union drm_vmw_extended_context_arg (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | enum drm_vmw_extended_context | req |
| 0 | 8 | struct | rep (struct) |
| 0 | 4 | __s32 | rep.cid |
| 4 | 4 | __u32 | rep.pad64 |

### struct drm_vmw_handle_close_arg (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 4 | __u32 | handle |
| 4 | 4 | __u32 | pad64 |

### struct drm_vmw_gb_surface_create_ext_req (72 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 48 | struct | base (struct) |
| 0 | 4 | __u32 | base.svga3d_flags |
| 4 | 4 | __u32 | base.format |
| 8 | 4 | __u32 | base.mip_levels |
| 12 | 4 | enum drm_vmw_surface_flags | base.drm_surface_flags |
| 16 | 4 | __u32 | base.multisample_count |
| 20 | 4 | __u32 | base.autogen_filter |
| 24 | 4 | __u32 | base.buffer_handle |
| 28 | 4 | __u32 | base.array_size |
| 32 | 16 | struct | base.base_size (struct) |
| 32 | 4 | __u32 | base.base_size.width |
| 36 | 4 | __u32 | base.base_size.height |
| 40 | 4 | __u32 | base.base_size.depth |
| 44 | 4 | __u32 | base.base_size.pad64 |
| 48 | 4 | enum drm_vmw_surface_version | version |
| 52 | 4 | __u32 | svga3d_flags_upper_32_bits |
| 56 | 4 | __u32 | multisample_pattern |
| 60 | 4 | __u32 | quality_level |
| 64 | 4 | __u32 | buffer_byte_stride |
| 68 | 4 | __u32 | must_be_zero |

### union drm_vmw_gb_surface_create_ext_arg (72 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 24 | struct | rep (struct) |
| 0 | 4 | __u32 | rep.handle |
| 4 | 4 | __u32 | rep.backup_size |
| 8 | 4 | __u32 | rep.buffer_handle |
| 12 | 4 | __u32 | rep.buffer_size |
| 16 | 8 | __u64 | rep.buffer_map_handle |
| 0 | 72 | struct | req (struct) |
| 0 | 48 | struct | req.base (struct) |
| 0 | 4 | __u32 | req.base.svga3d_flags |
| 4 | 4 | __u32 | req.base.format |
| 8 | 4 | __u32 | req.base.mip_levels |
| 12 | 4 | enum drm_vmw_surface_flags | req.base.drm_surface_flags |
| 16 | 4 | __u32 | req.base.multisample_count |
| 20 | 4 | __u32 | req.base.autogen_filter |
| 24 | 4 | __u32 | req.base.buffer_handle |
| 28 | 4 | __u32 | req.base.array_size |
| 32 | 16 | struct | req.base.base_size (struct) |
| 32 | 4 | __u32 | req.base.base_size.width |
| 36 | 4 | __u32 | req.base.base_size.height |
| 40 | 4 | __u32 | req.base.base_size.depth |
| 44 | 4 | __u32 | req.base.base_size.pad64 |
| 48 | 4 | enum drm_vmw_surface_version | req.version |
| 52 | 4 | __u32 | req.svga3d_flags_upper_32_bits |
| 56 | 4 | __u32 | req.multisample_pattern |
| 60 | 4 | __u32 | req.quality_level |
| 64 | 4 | __u32 | req.buffer_byte_stride |
| 68 | 4 | __u32 | req.must_be_zero |

### struct drm_vmw_gb_surface_ref_ext_rep (96 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 72 | struct | creq (struct) |
| 0 | 48 | struct | creq.base (struct) |
| 0 | 4 | __u32 | creq.base.svga3d_flags |
| 4 | 4 | __u32 | creq.base.format |
| 8 | 4 | __u32 | creq.base.mip_levels |
| 12 | 4 | enum drm_vmw_surface_flags | creq.base.drm_surface_flags |
| 16 | 4 | __u32 | creq.base.multisample_count |
| 20 | 4 | __u32 | creq.base.autogen_filter |
| 24 | 4 | __u32 | creq.base.buffer_handle |
| 28 | 4 | __u32 | creq.base.array_size |
| 32 | 16 | struct | creq.base.base_size (struct) |
| 32 | 4 | __u32 | creq.base.base_size.width |
| 36 | 4 | __u32 | creq.base.base_size.height |
| 40 | 4 | __u32 | creq.base.base_size.depth |
| 44 | 4 | __u32 | creq.base.base_size.pad64 |
| 48 | 4 | enum drm_vmw_surface_version | creq.version |
| 52 | 4 | __u32 | creq.svga3d_flags_upper_32_bits |
| 56 | 4 | __u32 | creq.multisample_pattern |
| 60 | 4 | __u32 | creq.quality_level |
| 64 | 4 | __u32 | creq.buffer_byte_stride |
| 68 | 4 | __u32 | creq.must_be_zero |
| 72 | 24 | struct | crep (struct) |
| 72 | 4 | __u32 | crep.handle |
| 76 | 4 | __u32 | crep.backup_size |
| 80 | 4 | __u32 | crep.buffer_handle |
| 84 | 4 | __u32 | crep.buffer_size |
| 88 | 8 | __u64 | crep.buffer_map_handle |

### union drm_vmw_gb_surface_reference_ext_arg (96 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 96 | struct | rep (struct) |
| 0 | 72 | struct | rep.creq (struct) |
| 0 | 48 | struct | rep.creq.base (struct) |
| 0 | 4 | __u32 | rep.creq.base.svga3d_flags |
| 4 | 4 | __u32 | rep.creq.base.format |
| 8 | 4 | __u32 | rep.creq.base.mip_levels |
| 12 | 4 | enum drm_vmw_surface_flags | rep.creq.base.drm_surface_flags |
| 16 | 4 | __u32 | rep.creq.base.multisample_count |
| 20 | 4 | __u32 | rep.creq.base.autogen_filter |
| 24 | 4 | __u32 | rep.creq.base.buffer_handle |
| 28 | 4 | __u32 | rep.creq.base.array_size |
| 32 | 16 | struct | rep.creq.base.base_size (struct) |
| 32 | 4 | __u32 | rep.creq.base.base_size.width |
| 36 | 4 | __u32 | rep.creq.base.base_size.height |
| 40 | 4 | __u32 | rep.creq.base.base_size.depth |
| 44 | 4 | __u32 | rep.creq.base.base_size.pad64 |
| 48 | 4 | enum drm_vmw_surface_version | rep.creq.version |
| 52 | 4 | __u32 | rep.creq.svga3d_flags_upper_32_bits |
| 56 | 4 | __u32 | rep.creq.multisample_pattern |
| 60 | 4 | __u32 | rep.creq.quality_level |
| 64 | 4 | __u32 | rep.creq.buffer_byte_stride |
| 68 | 4 | __u32 | rep.creq.must_be_zero |
| 72 | 24 | struct | rep.crep (struct) |
| 72 | 4 | __u32 | rep.crep.handle |
| 76 | 4 | __u32 | rep.crep.backup_size |
| 80 | 4 | __u32 | rep.crep.buffer_handle |
| 84 | 4 | __u32 | rep.crep.buffer_size |
| 88 | 8 | __u64 | rep.crep.buffer_map_handle |
| 0 | 8 | struct | req (struct) |
| 0 | 4 | __s32 | req.sid |
| 4 | 4 | enum drm_vmw_handle_type | req.handle_type |

### struct drm_vmw_msg_arg (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | __u64 | send |
| 8 | 8 | __u64 | receive |
| 16 | 4 | __s32 | send_only |
| 20 | 4 | __u32 | receive_len |

### struct drm_vmw_mksstat_add_arg (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | __u64 | stat |
| 8 | 8 | __u64 | info |
| 16 | 8 | __u64 | strs |
| 24 | 8 | __u64 | stat_len |
| 32 | 8 | __u64 | info_len |
| 40 | 8 | __u64 | strs_len |
| 48 | 8 | __u64 | description |
| 56 | 8 | __u64 | id |

### struct drm_vmw_mksstat_remove_arg (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 8 | __u64 | id |
