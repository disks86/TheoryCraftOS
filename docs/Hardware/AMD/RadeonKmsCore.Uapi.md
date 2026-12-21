# Radeon KMS core: kernel-to-user interface tables

Generated from `linux/include/uapi/drm/radeon_drm.h`. The explanation of the KMS-era requests is in
[RadeonKmsCore.md](RadeonKmsCore.md) section 17. The header also still carries the structures of the pre-KMS (UMS) interface;
they are listed for completeness, the KMS driver rejects those requests.

## Constants

| Name | Value |
|---|---|
| `RADEON_UPLOAD_CONTEXT` | `0x00000001` |
| `RADEON_UPLOAD_VERTFMT` | `0x00000002` |
| `RADEON_UPLOAD_LINE` | `0x00000004` |
| `RADEON_UPLOAD_BUMPMAP` | `0x00000008` |
| `RADEON_UPLOAD_MASKS` | `0x00000010` |
| `RADEON_UPLOAD_VIEWPORT` | `0x00000020` |
| `RADEON_UPLOAD_SETUP` | `0x00000040` |
| `RADEON_UPLOAD_TCL` | `0x00000080` |
| `RADEON_UPLOAD_MISC` | `0x00000100` |
| `RADEON_UPLOAD_TEX0` | `0x00000200` |
| `RADEON_UPLOAD_TEX1` | `0x00000400` |
| `RADEON_UPLOAD_TEX2` | `0x00000800` |
| `RADEON_UPLOAD_TEX0IMAGES` | `0x00001000` |
| `RADEON_UPLOAD_TEX1IMAGES` | `0x00002000` |
| `RADEON_UPLOAD_TEX2IMAGES` | `0x00004000` |
| `RADEON_UPLOAD_CLIPRECTS` | `0x00008000` |
| `RADEON_REQUIRE_QUIESCENCE` | `0x00010000` |
| `RADEON_UPLOAD_ZBIAS` | `0x00020000` |
| `RADEON_UPLOAD_ALL` | `0x003effff` |
| `RADEON_UPLOAD_CONTEXT_ALL` | `0x003e01ff` |
| `RADEON_EMIT_PP_MISC` | `0` |
| `RADEON_EMIT_PP_CNTL` | `1` |
| `RADEON_EMIT_RB3D_COLORPITCH` | `2` |
| `RADEON_EMIT_RE_LINE_PATTERN` | `3` |
| `RADEON_EMIT_SE_LINE_WIDTH` | `4` |
| `RADEON_EMIT_PP_LUM_MATRIX` | `5` |
| `RADEON_EMIT_PP_ROT_MATRIX_0` | `6` |
| `RADEON_EMIT_RB3D_STENCILREFMASK` | `7` |
| `RADEON_EMIT_SE_VPORT_XSCALE` | `8` |
| `RADEON_EMIT_SE_CNTL` | `9` |
| `RADEON_EMIT_SE_CNTL_STATUS` | `10` |
| `RADEON_EMIT_RE_MISC` | `11` |
| `RADEON_EMIT_PP_TXFILTER_0` | `12` |
| `RADEON_EMIT_PP_BORDER_COLOR_0` | `13` |
| `RADEON_EMIT_PP_TXFILTER_1` | `14` |
| `RADEON_EMIT_PP_BORDER_COLOR_1` | `15` |
| `RADEON_EMIT_PP_TXFILTER_2` | `16` |
| `RADEON_EMIT_PP_BORDER_COLOR_2` | `17` |
| `RADEON_EMIT_SE_ZBIAS_FACTOR` | `18` |
| `RADEON_EMIT_SE_TCL_OUTPUT_VTX_FMT` | `19` |
| `RADEON_EMIT_SE_TCL_MATERIAL_EMMISSIVE_RED` | `20` |
| `R200_EMIT_PP_TXCBLEND_0` | `21` |
| `R200_EMIT_PP_TXCBLEND_1` | `22` |
| `R200_EMIT_PP_TXCBLEND_2` | `23` |
| `R200_EMIT_PP_TXCBLEND_3` | `24` |
| `R200_EMIT_PP_TXCBLEND_4` | `25` |
| `R200_EMIT_PP_TXCBLEND_5` | `26` |
| `R200_EMIT_PP_TXCBLEND_6` | `27` |
| `R200_EMIT_PP_TXCBLEND_7` | `28` |
| `R200_EMIT_TCL_LIGHT_MODEL_CTL_0` | `29` |
| `R200_EMIT_TFACTOR_0` | `30` |
| `R200_EMIT_VTX_FMT_0` | `31` |
| `R200_EMIT_VAP_CTL` | `32` |
| `R200_EMIT_MATRIX_SELECT_0` | `33` |
| `R200_EMIT_TEX_PROC_CTL_2` | `34` |
| `R200_EMIT_TCL_UCP_VERT_BLEND_CTL` | `35` |
| `R200_EMIT_PP_TXFILTER_0` | `36` |
| `R200_EMIT_PP_TXFILTER_1` | `37` |
| `R200_EMIT_PP_TXFILTER_2` | `38` |
| `R200_EMIT_PP_TXFILTER_3` | `39` |
| `R200_EMIT_PP_TXFILTER_4` | `40` |
| `R200_EMIT_PP_TXFILTER_5` | `41` |
| `R200_EMIT_PP_TXOFFSET_0` | `42` |
| `R200_EMIT_PP_TXOFFSET_1` | `43` |
| `R200_EMIT_PP_TXOFFSET_2` | `44` |
| `R200_EMIT_PP_TXOFFSET_3` | `45` |
| `R200_EMIT_PP_TXOFFSET_4` | `46` |
| `R200_EMIT_PP_TXOFFSET_5` | `47` |
| `R200_EMIT_VTE_CNTL` | `48` |
| `R200_EMIT_OUTPUT_VTX_COMP_SEL` | `49` |
| `R200_EMIT_PP_TAM_DEBUG3` | `50` |
| `R200_EMIT_PP_CNTL_X` | `51` |
| `R200_EMIT_RB3D_DEPTHXY_OFFSET` | `52` |
| `R200_EMIT_RE_AUX_SCISSOR_CNTL` | `53` |
| `R200_EMIT_RE_SCISSOR_TL_0` | `54` |
| `R200_EMIT_RE_SCISSOR_TL_1` | `55` |
| `R200_EMIT_RE_SCISSOR_TL_2` | `56` |
| `R200_EMIT_SE_VAP_CNTL_STATUS` | `57` |
| `R200_EMIT_SE_VTX_STATE_CNTL` | `58` |
| `R200_EMIT_RE_POINTSIZE` | `59` |
| `R200_EMIT_TCL_INPUT_VTX_VECTOR_ADDR_0` | `60` |
| `R200_EMIT_PP_CUBIC_FACES_0` | `61` |
| `R200_EMIT_PP_CUBIC_OFFSETS_0` | `62` |
| `R200_EMIT_PP_CUBIC_FACES_1` | `63` |
| `R200_EMIT_PP_CUBIC_OFFSETS_1` | `64` |
| `R200_EMIT_PP_CUBIC_FACES_2` | `65` |
| `R200_EMIT_PP_CUBIC_OFFSETS_2` | `66` |
| `R200_EMIT_PP_CUBIC_FACES_3` | `67` |
| `R200_EMIT_PP_CUBIC_OFFSETS_3` | `68` |
| `R200_EMIT_PP_CUBIC_FACES_4` | `69` |
| `R200_EMIT_PP_CUBIC_OFFSETS_4` | `70` |
| `R200_EMIT_PP_CUBIC_FACES_5` | `71` |
| `R200_EMIT_PP_CUBIC_OFFSETS_5` | `72` |
| `RADEON_EMIT_PP_TEX_SIZE_0` | `73` |
| `RADEON_EMIT_PP_TEX_SIZE_1` | `74` |
| `RADEON_EMIT_PP_TEX_SIZE_2` | `75` |
| `R200_EMIT_RB3D_BLENDCOLOR` | `76` |
| `R200_EMIT_TCL_POINT_SPRITE_CNTL` | `77` |
| `RADEON_EMIT_PP_CUBIC_FACES_0` | `78` |
| `RADEON_EMIT_PP_CUBIC_OFFSETS_T0` | `79` |
| `RADEON_EMIT_PP_CUBIC_FACES_1` | `80` |
| `RADEON_EMIT_PP_CUBIC_OFFSETS_T1` | `81` |
| `RADEON_EMIT_PP_CUBIC_FACES_2` | `82` |
| `RADEON_EMIT_PP_CUBIC_OFFSETS_T2` | `83` |
| `R200_EMIT_PP_TRI_PERF_CNTL` | `84` |
| `R200_EMIT_PP_AFS_0` | `85` |
| `R200_EMIT_PP_AFS_1` | `86` |
| `R200_EMIT_ATF_TFACTOR` | `87` |
| `R200_EMIT_PP_TXCTLALL_0` | `88` |
| `R200_EMIT_PP_TXCTLALL_1` | `89` |
| `R200_EMIT_PP_TXCTLALL_2` | `90` |
| `R200_EMIT_PP_TXCTLALL_3` | `91` |
| `R200_EMIT_PP_TXCTLALL_4` | `92` |
| `R200_EMIT_PP_TXCTLALL_5` | `93` |
| `R200_EMIT_VAP_PVS_CNTL` | `94` |
| `RADEON_MAX_STATE_PACKETS` | `95` |
| `RADEON_CMD_PACKET` | `1` |
| `RADEON_CMD_SCALARS` | `2` |
| `RADEON_CMD_VECTORS` | `3` |
| `RADEON_CMD_DMA_DISCARD` | `4` |
| `RADEON_CMD_PACKET3` | `5` |
| `RADEON_CMD_PACKET3_CLIP` | `6` |
| `RADEON_CMD_SCALARS2` | `7` |
| `RADEON_CMD_WAIT` | `8` |
| `RADEON_CMD_VECLINEAR` | `9` |
| `RADEON_WAIT_2D` | `0x1` |
| `RADEON_WAIT_3D` | `0x2` |
| `R300_CMD_PACKET3_CLEAR` | `0` |
| `R300_CMD_PACKET3_RAW` | `1` |
| `R300_CMD_PACKET0` | `1` |
| `R300_CMD_VPU` | `2` |
| `R300_CMD_PACKET3` | `3` |
| `R300_CMD_END3D` | `4` |
| `R300_CMD_CP_DELAY` | `5` |
| `R300_CMD_DMA_DISCARD` | `6` |
| `R300_CMD_WAIT` | `7` |
| `R300_WAIT_2D` | `0x1` |
| `R300_WAIT_3D` | `0x2` |
| `R300_WAIT_2D_CLEAN` | `0x3` |
| `R300_WAIT_3D_CLEAN` | `0x4` |
| `R300_NEW_WAIT_2D_3D` | `0x3` |
| `R300_NEW_WAIT_2D_2D_CLEAN` | `0x4` |
| `R300_NEW_WAIT_3D_3D_CLEAN` | `0x6` |
| `R300_NEW_WAIT_2D_2D_CLEAN_3D_3D_CLEAN` | `0x8` |
| `R300_CMD_SCRATCH` | `8` |
| `R300_CMD_R500FP` | `9` |
| `RADEON_FRONT` | `0x1` |
| `RADEON_BACK` | `0x2` |
| `RADEON_DEPTH` | `0x4` |
| `RADEON_STENCIL` | `0x8` |
| `RADEON_CLEAR_FASTZ` | `0x80000000` |
| `RADEON_USE_HIERZ` | `0x40000000` |
| `RADEON_USE_COMP_ZBUF` | `0x20000000` |
| `R500FP_CONSTANT_TYPE` | `(1 << 1)` |
| `R500FP_CONSTANT_CLAMP` | `(1 << 2)` |
| `RADEON_POINTS` | `0x1` |
| `RADEON_LINES` | `0x2` |
| `RADEON_LINE_STRIP` | `0x3` |
| `RADEON_TRIANGLES` | `0x4` |
| `RADEON_TRIANGLE_FAN` | `0x5` |
| `RADEON_TRIANGLE_STRIP` | `0x6` |
| `RADEON_BUFFER_SIZE` | `65536` |
| `RADEON_INDEX_PRIM_OFFSET` | `20` |
| `RADEON_SCRATCH_REG_OFFSET` | `32` |
| `R600_SCRATCH_REG_OFFSET` | `256` |
| `RADEON_NR_SAREA_CLIPRECTS` | `12` |
| `RADEON_LOCAL_TEX_HEAP` | `0` |
| `RADEON_GART_TEX_HEAP` | `1` |
| `RADEON_NR_TEX_HEAPS` | `2` |
| `RADEON_NR_TEX_REGIONS` | `64` |
| `RADEON_LOG_TEX_GRANULARITY` | `16` |
| `RADEON_MAX_TEXTURE_LEVELS` | `12` |
| `RADEON_MAX_TEXTURE_UNITS` | `3` |
| `RADEON_MAX_SURFACES` | `8` |
| `RADEON_OFFSET_SHIFT` | `10` |
| `RADEON_OFFSET_ALIGN` | `(1 << RADEON_OFFSET_SHIFT)` |
| `RADEON_OFFSET_MASK` | `(RADEON_OFFSET_ALIGN - 1)` |
| `DRM_RADEON_CP_INIT` | `0x00` |
| `DRM_RADEON_CP_START` | `0x01` |
| `DRM_RADEON_CP_STOP` | `0x02` |
| `DRM_RADEON_CP_RESET` | `0x03` |
| `DRM_RADEON_CP_IDLE` | `0x04` |
| `DRM_RADEON_RESET` | `0x05` |
| `DRM_RADEON_FULLSCREEN` | `0x06` |
| `DRM_RADEON_SWAP` | `0x07` |
| `DRM_RADEON_CLEAR` | `0x08` |
| `DRM_RADEON_VERTEX` | `0x09` |
| `DRM_RADEON_INDICES` | `0x0A` |
| `DRM_RADEON_STIPPLE` | `0x0C` |
| `DRM_RADEON_INDIRECT` | `0x0D` |
| `DRM_RADEON_TEXTURE` | `0x0E` |
| `DRM_RADEON_VERTEX2` | `0x0F` |
| `DRM_RADEON_CMDBUF` | `0x10` |
| `DRM_RADEON_GETPARAM` | `0x11` |
| `DRM_RADEON_FLIP` | `0x12` |
| `DRM_RADEON_ALLOC` | `0x13` |
| `DRM_RADEON_FREE` | `0x14` |
| `DRM_RADEON_INIT_HEAP` | `0x15` |
| `DRM_RADEON_IRQ_EMIT` | `0x16` |
| `DRM_RADEON_IRQ_WAIT` | `0x17` |
| `DRM_RADEON_CP_RESUME` | `0x18` |
| `DRM_RADEON_SETPARAM` | `0x19` |
| `DRM_RADEON_SURF_ALLOC` | `0x1a` |
| `DRM_RADEON_SURF_FREE` | `0x1b` |
| `DRM_RADEON_GEM_INFO` | `0x1c` |
| `DRM_RADEON_GEM_CREATE` | `0x1d` |
| `DRM_RADEON_GEM_MMAP` | `0x1e` |
| `DRM_RADEON_GEM_PREAD` | `0x21` |
| `DRM_RADEON_GEM_PWRITE` | `0x22` |
| `DRM_RADEON_GEM_SET_DOMAIN` | `0x23` |
| `DRM_RADEON_GEM_WAIT_IDLE` | `0x24` |
| `DRM_RADEON_CS` | `0x26` |
| `DRM_RADEON_INFO` | `0x27` |
| `DRM_RADEON_GEM_SET_TILING` | `0x28` |
| `DRM_RADEON_GEM_GET_TILING` | `0x29` |
| `DRM_RADEON_GEM_BUSY` | `0x2a` |
| `DRM_RADEON_GEM_VA` | `0x2b` |
| `DRM_RADEON_GEM_OP` | `0x2c` |
| `DRM_RADEON_GEM_USERPTR` | `0x2d` |
| `DRM_IOCTL_RADEON_CP_INIT` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_CP_INIT, drm_radeon_init_t)` |
| `DRM_IOCTL_RADEON_CP_START` | `DRM_IO( DRM_COMMAND_BASE + DRM_RADEON_CP_START)` |
| `DRM_IOCTL_RADEON_CP_STOP` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_CP_STOP, drm_radeon_cp_stop_t)` |
| `DRM_IOCTL_RADEON_CP_RESET` | `DRM_IO( DRM_COMMAND_BASE + DRM_RADEON_CP_RESET)` |
| `DRM_IOCTL_RADEON_CP_IDLE` | `DRM_IO( DRM_COMMAND_BASE + DRM_RADEON_CP_IDLE)` |
| `DRM_IOCTL_RADEON_RESET` | `DRM_IO( DRM_COMMAND_BASE + DRM_RADEON_RESET)` |
| `DRM_IOCTL_RADEON_FULLSCREEN` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_FULLSCREEN, drm_radeon_fullscreen_t)` |
| `DRM_IOCTL_RADEON_SWAP` | `DRM_IO( DRM_COMMAND_BASE + DRM_RADEON_SWAP)` |
| `DRM_IOCTL_RADEON_CLEAR` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_CLEAR, drm_radeon_clear_t)` |
| `DRM_IOCTL_RADEON_VERTEX` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_VERTEX, drm_radeon_vertex_t)` |
| `DRM_IOCTL_RADEON_INDICES` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_INDICES, drm_radeon_indices_t)` |
| `DRM_IOCTL_RADEON_STIPPLE` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_STIPPLE, drm_radeon_stipple_t)` |
| `DRM_IOCTL_RADEON_INDIRECT` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_INDIRECT, drm_radeon_indirect_t)` |
| `DRM_IOCTL_RADEON_TEXTURE` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_TEXTURE, drm_radeon_texture_t)` |
| `DRM_IOCTL_RADEON_VERTEX2` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_VERTEX2, drm_radeon_vertex2_t)` |
| `DRM_IOCTL_RADEON_CMDBUF` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_CMDBUF, drm_radeon_cmd_buffer_t)` |
| `DRM_IOCTL_RADEON_GETPARAM` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GETPARAM, drm_radeon_getparam_t)` |
| `DRM_IOCTL_RADEON_FLIP` | `DRM_IO( DRM_COMMAND_BASE + DRM_RADEON_FLIP)` |
| `DRM_IOCTL_RADEON_ALLOC` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_ALLOC, drm_radeon_mem_alloc_t)` |
| `DRM_IOCTL_RADEON_FREE` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_FREE, drm_radeon_mem_free_t)` |
| `DRM_IOCTL_RADEON_INIT_HEAP` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_INIT_HEAP, drm_radeon_mem_init_heap_t)` |
| `DRM_IOCTL_RADEON_IRQ_EMIT` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_IRQ_EMIT, drm_radeon_irq_emit_t)` |
| `DRM_IOCTL_RADEON_IRQ_WAIT` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_IRQ_WAIT, drm_radeon_irq_wait_t)` |
| `DRM_IOCTL_RADEON_CP_RESUME` | `DRM_IO( DRM_COMMAND_BASE + DRM_RADEON_CP_RESUME)` |
| `DRM_IOCTL_RADEON_SETPARAM` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_SETPARAM, drm_radeon_setparam_t)` |
| `DRM_IOCTL_RADEON_SURF_ALLOC` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_SURF_ALLOC, drm_radeon_surface_alloc_t)` |
| `DRM_IOCTL_RADEON_SURF_FREE` | `DRM_IOW( DRM_COMMAND_BASE + DRM_RADEON_SURF_FREE, drm_radeon_surface_free_t)` |
| `DRM_IOCTL_RADEON_GEM_INFO` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GEM_INFO, struct drm_radeon_gem_info)` |
| `DRM_IOCTL_RADEON_GEM_CREATE` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GEM_CREATE, struct drm_radeon_gem_create)` |
| `DRM_IOCTL_RADEON_GEM_MMAP` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GEM_MMAP, struct drm_radeon_gem_mmap)` |
| `DRM_IOCTL_RADEON_GEM_PREAD` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GEM_PREAD, struct drm_radeon_gem_pread)` |
| `DRM_IOCTL_RADEON_GEM_PWRITE` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GEM_PWRITE, struct drm_radeon_gem_pwrite)` |
| `DRM_IOCTL_RADEON_GEM_SET_DOMAIN` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GEM_SET_DOMAIN, struct drm_radeon_gem_set_domain)` |
| `DRM_IOCTL_RADEON_GEM_WAIT_IDLE` | `DRM_IOW(DRM_COMMAND_BASE + DRM_RADEON_GEM_WAIT_IDLE, struct drm_radeon_gem_wait_idle)` |
| `DRM_IOCTL_RADEON_CS` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_CS, struct drm_radeon_cs)` |
| `DRM_IOCTL_RADEON_INFO` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_INFO, struct drm_radeon_info)` |
| `DRM_IOCTL_RADEON_GEM_SET_TILING` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GEM_SET_TILING, struct drm_radeon_gem_set_tiling)` |
| `DRM_IOCTL_RADEON_GEM_GET_TILING` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GEM_GET_TILING, struct drm_radeon_gem_get_tiling)` |
| `DRM_IOCTL_RADEON_GEM_BUSY` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GEM_BUSY, struct drm_radeon_gem_busy)` |
| `DRM_IOCTL_RADEON_GEM_VA` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GEM_VA, struct drm_radeon_gem_va)` |
| `DRM_IOCTL_RADEON_GEM_OP` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GEM_OP, struct drm_radeon_gem_op)` |
| `DRM_IOCTL_RADEON_GEM_USERPTR` | `DRM_IOWR(DRM_COMMAND_BASE + DRM_RADEON_GEM_USERPTR, struct drm_radeon_gem_userptr)` |
| `CLEAR_X1` | `0` |
| `CLEAR_Y1` | `1` |
| `CLEAR_X2` | `2` |
| `CLEAR_Y2` | `3` |
| `CLEAR_DEPTH` | `4` |
| `RADEON_CARD_PCI` | `0` |
| `RADEON_CARD_AGP` | `1` |
| `RADEON_CARD_PCIE` | `2` |
| `RADEON_PARAM_GART_BUFFER_OFFSET` | `1` |
| `RADEON_PARAM_LAST_FRAME` | `2` |
| `RADEON_PARAM_LAST_DISPATCH` | `3` |
| `RADEON_PARAM_LAST_CLEAR` | `4` |
| `RADEON_PARAM_IRQ_NR` | `5` |
| `RADEON_PARAM_GART_BASE` | `6` |
| `RADEON_PARAM_REGISTER_HANDLE` | `7` |
| `RADEON_PARAM_STATUS_HANDLE` | `8` |
| `RADEON_PARAM_SAREA_HANDLE` | `9` |
| `RADEON_PARAM_GART_TEX_HANDLE` | `10` |
| `RADEON_PARAM_SCRATCH_OFFSET` | `11` |
| `RADEON_PARAM_CARD_TYPE` | `12` |
| `RADEON_PARAM_VBLANK_CRTC` | `13` |
| `RADEON_PARAM_FB_LOCATION` | `14` |
| `RADEON_PARAM_NUM_GB_PIPES` | `15` |
| `RADEON_PARAM_DEVICE_ID` | `16` |
| `RADEON_PARAM_NUM_Z_PIPES` | `17` |
| `RADEON_MEM_REGION_GART` | `1` |
| `RADEON_MEM_REGION_FB` | `2` |
| `RADEON_SETPARAM_FB_LOCATION` | `1` |
| `RADEON_SETPARAM_SWITCH_TILING` | `2` |
| `RADEON_SETPARAM_PCIGART_LOCATION` | `3` |
| `RADEON_SETPARAM_NEW_MEMMAP` | `4` |
| `RADEON_SETPARAM_PCIGART_TABLE_SIZE` | `5` |
| `RADEON_SETPARAM_VBLANK_CRTC` | `6` |
| `DRM_RADEON_VBLANK_CRTC1` | `1` |
| `DRM_RADEON_VBLANK_CRTC2` | `2` |
| `RADEON_GEM_DOMAIN_CPU` | `0x1` |
| `RADEON_GEM_DOMAIN_GTT` | `0x2` |
| `RADEON_GEM_DOMAIN_VRAM` | `0x4` |
| `RADEON_GEM_NO_BACKING_STORE` | `(1 << 0)` |
| `RADEON_GEM_GTT_UC` | `(1 << 1)` |
| `RADEON_GEM_GTT_WC` | `(1 << 2)` |
| `RADEON_GEM_CPU_ACCESS` | `(1 << 3)` |
| `RADEON_GEM_NO_CPU_ACCESS` | `(1 << 4)` |
| `RADEON_GEM_USERPTR_READONLY` | `(1 << 0)` |
| `RADEON_GEM_USERPTR_ANONONLY` | `(1 << 1)` |
| `RADEON_GEM_USERPTR_VALIDATE` | `(1 << 2)` |
| `RADEON_GEM_USERPTR_REGISTER` | `(1 << 3)` |
| `RADEON_TILING_MACRO` | `0x1` |
| `RADEON_TILING_MICRO` | `0x2` |
| `RADEON_TILING_SWAP_16BIT` | `0x4` |
| `RADEON_TILING_SWAP_32BIT` | `0x8` |
| `RADEON_TILING_SURFACE` | `0x10` |
| `RADEON_TILING_MICRO_SQUARE` | `0x20` |
| `RADEON_TILING_EG_BANKW_SHIFT` | `8` |
| `RADEON_TILING_EG_BANKW_MASK` | `0xf` |
| `RADEON_TILING_EG_BANKH_SHIFT` | `12` |
| `RADEON_TILING_EG_BANKH_MASK` | `0xf` |
| `RADEON_TILING_EG_MACRO_TILE_ASPECT_SHIFT` | `16` |
| `RADEON_TILING_EG_MACRO_TILE_ASPECT_MASK` | `0xf` |
| `RADEON_TILING_EG_TILE_SPLIT_SHIFT` | `24` |
| `RADEON_TILING_EG_TILE_SPLIT_MASK` | `0xf` |
| `RADEON_TILING_EG_STENCIL_TILE_SPLIT_SHIFT` | `28` |
| `RADEON_TILING_EG_STENCIL_TILE_SPLIT_MASK` | `0xf` |
| `RADEON_GEM_OP_GET_INITIAL_DOMAIN` | `0` |
| `RADEON_GEM_OP_SET_INITIAL_DOMAIN` | `1` |
| `RADEON_VA_MAP` | `1` |
| `RADEON_VA_UNMAP` | `2` |
| `RADEON_VA_RESULT_OK` | `0` |
| `RADEON_VA_RESULT_ERROR` | `1` |
| `RADEON_VA_RESULT_VA_EXIST` | `2` |
| `RADEON_VM_PAGE_VALID` | `(1 << 0)` |
| `RADEON_VM_PAGE_READABLE` | `(1 << 1)` |
| `RADEON_VM_PAGE_WRITEABLE` | `(1 << 2)` |
| `RADEON_VM_PAGE_SYSTEM` | `(1 << 3)` |
| `RADEON_VM_PAGE_SNOOPED` | `(1 << 4)` |
| `RADEON_CHUNK_ID_RELOCS` | `0x01` |
| `RADEON_CHUNK_ID_IB` | `0x02` |
| `RADEON_CHUNK_ID_FLAGS` | `0x03` |
| `RADEON_CHUNK_ID_CONST_IB` | `0x04` |
| `RADEON_CS_KEEP_TILING_FLAGS` | `0x01` |
| `RADEON_CS_USE_VM` | `0x02` |
| `RADEON_CS_END_OF_FRAME` | `0x04` |
| `RADEON_CS_RING_GFX` | `0` |
| `RADEON_CS_RING_COMPUTE` | `1` |
| `RADEON_CS_RING_DMA` | `2` |
| `RADEON_CS_RING_UVD` | `3` |
| `RADEON_CS_RING_VCE` | `4` |
| `RADEON_RELOC_PRIO_MASK` | `(0xf << 0)` |
| `RADEON_INFO_DEVICE_ID` | `0x00` |
| `RADEON_INFO_NUM_GB_PIPES` | `0x01` |
| `RADEON_INFO_NUM_Z_PIPES` | `0x02` |
| `RADEON_INFO_ACCEL_WORKING` | `0x03` |
| `RADEON_INFO_CRTC_FROM_ID` | `0x04` |
| `RADEON_INFO_ACCEL_WORKING2` | `0x05` |
| `RADEON_INFO_TILING_CONFIG` | `0x06` |
| `RADEON_INFO_WANT_HYPERZ` | `0x07` |
| `RADEON_INFO_WANT_CMASK` | `0x08` |
| `RADEON_INFO_CLOCK_CRYSTAL_FREQ` | `0x09` |
| `RADEON_INFO_NUM_BACKENDS` | `0x0a` |
| `RADEON_INFO_NUM_TILE_PIPES` | `0x0b` |
| `RADEON_INFO_FUSION_GART_WORKING` | `0x0c` |
| `RADEON_INFO_BACKEND_MAP` | `0x0d` |
| `RADEON_INFO_VA_START` | `0x0e` |
| `RADEON_INFO_IB_VM_MAX_SIZE` | `0x0f` |
| `RADEON_INFO_MAX_PIPES` | `0x10` |
| `RADEON_INFO_TIMESTAMP` | `0x11` |
| `RADEON_INFO_MAX_SE` | `0x12` |
| `RADEON_INFO_MAX_SH_PER_SE` | `0x13` |
| `RADEON_INFO_FASTFB_WORKING` | `0x14` |
| `RADEON_INFO_RING_WORKING` | `0x15` |
| `RADEON_INFO_SI_TILE_MODE_ARRAY` | `0x16` |
| `RADEON_INFO_SI_CP_DMA_COMPUTE` | `0x17` |
| `RADEON_INFO_CIK_MACROTILE_MODE_ARRAY` | `0x18` |
| `RADEON_INFO_SI_BACKEND_ENABLED_MASK` | `0x19` |
| `RADEON_INFO_MAX_SCLK` | `0x1a` |
| `RADEON_INFO_VCE_FW_VERSION` | `0x1b` |
| `RADEON_INFO_VCE_FB_VERSION` | `0x1c` |
| `RADEON_INFO_NUM_BYTES_MOVED` | `0x1d` |
| `RADEON_INFO_VRAM_USAGE` | `0x1e` |
| `RADEON_INFO_GTT_USAGE` | `0x1f` |
| `RADEON_INFO_ACTIVE_CU_COUNT` | `0x20` |
| `RADEON_INFO_CURRENT_GPU_TEMP` | `0x21` |
| `RADEON_INFO_CURRENT_GPU_SCLK` | `0x22` |
| `RADEON_INFO_CURRENT_GPU_MCLK` | `0x23` |
| `RADEON_INFO_READ_REG` | `0x24` |
| `RADEON_INFO_VA_UNMAP_WORKING` | `0x25` |
| `RADEON_INFO_GPU_RESET_COUNTER` | `0x26` |
| `SI_TILE_MODE_COLOR_LINEAR_ALIGNED` | `8` |
| `SI_TILE_MODE_COLOR_1D` | `13` |
| `SI_TILE_MODE_COLOR_1D_SCANOUT` | `9` |
| `SI_TILE_MODE_COLOR_2D_8BPP` | `14` |
| `SI_TILE_MODE_COLOR_2D_16BPP` | `15` |
| `SI_TILE_MODE_COLOR_2D_32BPP` | `16` |
| `SI_TILE_MODE_COLOR_2D_64BPP` | `17` |
| `SI_TILE_MODE_COLOR_2D_SCANOUT_16BPP` | `11` |
| `SI_TILE_MODE_COLOR_2D_SCANOUT_32BPP` | `12` |
| `SI_TILE_MODE_DEPTH_STENCIL_1D` | `4` |
| `SI_TILE_MODE_DEPTH_STENCIL_2D` | `0` |
| `SI_TILE_MODE_DEPTH_STENCIL_2D_2AA` | `3` |
| `SI_TILE_MODE_DEPTH_STENCIL_2D_4AA` | `3` |
| `SI_TILE_MODE_DEPTH_STENCIL_2D_8AA` | `2` |
| `CIK_TILE_MODE_DEPTH_STENCIL_1D` | `5` |

## Structure layouts

Offsets and sizes are in bytes, computed with natural alignment (64-bit values aligned to 8). A `-` means the member is a
pointer, an enum or a nested type whose size depends on the ABI (pointers are 4 or 8 bytes); such structures belong to the
old interface.

### `struct drm_radeon_cp_stop` (size 8)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `int` | `flush` |
| 4 | 4 | `int` | `idle` |

### `struct drm_radeon_clear` (size -)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `unsigned int` | `flags` |
| 4 | 4 | `unsigned int` | `clear_color` |
| 8 | 4 | `unsigned int` | `clear_depth` |
| 12 | 4 | `unsigned int` | `color_mask` |
| 16 | 4 | `unsigned int` | `depth_mask` |
| - | - | `drm_radeon_clear_rect_t __user` | `*depth_boxes` |

### `struct drm_radeon_vertex` (size 16)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `int` | `prim` |
| 4 | 4 | `int` | `idx` |
| 8 | 4 | `int` | `count` |
| 12 | 4 | `int` | `discard` |

### `struct drm_radeon_indices` (size 20)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `int` | `prim` |
| 4 | 4 | `int` | `idx` |
| 8 | 4 | `int` | `start` |
| 12 | 4 | `int` | `end` |
| 16 | 4 | `int` | `discard` |

### `struct drm_radeon_vertex2` (size -)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `int` | `idx` |
| 4 | 4 | `int` | `discard` |
| 8 | 4 | `int` | `nr_states` |
| - | - | `drm_radeon_state_t __user` | `*state` |
| - | - | `int` | `nr_prims` |
| - | - | `drm_radeon_prim_t __user` | `*prim` |

### `struct drm_radeon_cmd_buffer` (size -)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `int` | `bufsz` |
| - | - | `char __user` | `*buf` |
| - | - | `int` | `nbox` |
| - | - | `struct drm_clip_rect __user` | `*boxes` |

### `struct drm_radeon_tex_image` (size -)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `unsigned int` | `x` |
| 4 | 4 | `unsigned int` | `y` |
| 8 | 4 | `unsigned int` | `width` |
| 12 | 4 | `unsigned int` | `height` |
| - | - | `const void __user` | `*data` |

### `struct drm_radeon_texture` (size -)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `unsigned int` | `offset` |
| 4 | 4 | `int` | `pitch` |
| 8 | 4 | `int` | `format` |
| 12 | 4 | `int` | `width` |
| 16 | 4 | `int` | `height` |
| - | - | `drm_radeon_tex_image_t __user` | `*image` |

### `struct drm_radeon_stipple` (size -)

| Offset | Size | Type | Member |
|---|---|---|---|
| - | - | `unsigned int __user` | `*mask` |

### `struct drm_radeon_indirect` (size 16)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `int` | `idx` |
| 4 | 4 | `int` | `start` |
| 8 | 4 | `int` | `end` |
| 12 | 4 | `int` | `discard` |

### `struct drm_radeon_getparam` (size -)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `int` | `param` |
| - | - | `void __user` | `*value` |

### `struct drm_radeon_mem_alloc` (size -)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `int` | `region` |
| 4 | 4 | `int` | `alignment` |
| 8 | 4 | `int` | `size` |
| - | - | `int __user` | `*region_offset` |

### `struct drm_radeon_mem_free` (size 8)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `int` | `region` |
| 4 | 4 | `int` | `region_offset` |

### `struct drm_radeon_mem_init_heap` (size 12)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `int` | `region` |
| 4 | 4 | `int` | `size` |
| 8 | 4 | `int` | `start` |

### `struct drm_radeon_irq_emit` (size -)

| Offset | Size | Type | Member |
|---|---|---|---|
| - | - | `int __user` | `*irq_seq` |

### `struct drm_radeon_irq_wait` (size 4)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `int` | `irq_seq` |

### `struct drm_radeon_setparam` (size 16)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `unsigned int` | `param` |
| 8 | 8 | `__s64` | `value` |

### `struct drm_radeon_surface_alloc` (size 12)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `unsigned int` | `address` |
| 4 | 4 | `unsigned int` | `size` |
| 8 | 4 | `unsigned int` | `flags` |

### `struct drm_radeon_surface_free` (size 4)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `unsigned int` | `address` |

### `struct drm_radeon_gem_info` (size 24)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 8 | `__u64` | `gart_size` |
| 8 | 8 | `__u64` | `vram_size` |
| 16 | 8 | `__u64` | `vram_visible` |

### `struct drm_radeon_gem_create` (size 32)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 8 | `__u64` | `size` |
| 8 | 8 | `__u64` | `alignment` |
| 16 | 4 | `__u32` | `handle` |
| 20 | 4 | `__u32` | `initial_domain` |
| 24 | 4 | `__u32` | `flags` |

### `struct drm_radeon_gem_userptr` (size 24)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 8 | `__u64` | `addr` |
| 8 | 8 | `__u64` | `size` |
| 16 | 4 | `__u32` | `flags` |
| 20 | 4 | `__u32` | `handle` |

### `struct drm_radeon_gem_set_tiling` (size 12)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `handle` |
| 4 | 4 | `__u32` | `tiling_flags` |
| 8 | 4 | `__u32` | `pitch` |

### `struct drm_radeon_gem_get_tiling` (size 12)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `handle` |
| 4 | 4 | `__u32` | `tiling_flags` |
| 8 | 4 | `__u32` | `pitch` |

### `struct drm_radeon_gem_mmap` (size 32)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `handle` |
| 4 | 4 | `__u32` | `pad` |
| 8 | 8 | `__u64` | `offset` |
| 16 | 8 | `__u64` | `size` |
| 24 | 8 | `__u64` | `addr_ptr` |

### `struct drm_radeon_gem_set_domain` (size 12)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `handle` |
| 4 | 4 | `__u32` | `read_domains` |
| 8 | 4 | `__u32` | `write_domain` |

### `struct drm_radeon_gem_wait_idle` (size 8)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `handle` |
| 4 | 4 | `__u32` | `pad` |

### `struct drm_radeon_gem_busy` (size 8)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `handle` |
| 4 | 4 | `__u32` | `domain` |

### `struct drm_radeon_gem_pread` (size 32)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `handle` |
| 4 | 4 | `__u32` | `pad` |
| 8 | 8 | `__u64` | `offset` |
| 16 | 8 | `__u64` | `size` |
| 24 | 8 | `__u64` | `data_ptr` |

### `struct drm_radeon_gem_pwrite` (size 32)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `handle` |
| 4 | 4 | `__u32` | `pad` |
| 8 | 8 | `__u64` | `offset` |
| 16 | 8 | `__u64` | `size` |
| 24 | 8 | `__u64` | `data_ptr` |

### `struct drm_radeon_gem_op` (size 16)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `handle` |
| 4 | 4 | `__u32` | `op` |
| 8 | 8 | `__u64` | `value` |

### `struct drm_radeon_gem_va` (size 24)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `handle` |
| 4 | 4 | `__u32` | `operation` |
| 8 | 4 | `__u32` | `vm_id` |
| 12 | 4 | `__u32` | `flags` |
| 16 | 8 | `__u64` | `offset` |

### `struct drm_radeon_cs_chunk` (size 16)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `chunk_id` |
| 4 | 4 | `__u32` | `length_dw` |
| 8 | 8 | `__u64` | `chunk_data` |

### `struct drm_radeon_cs_reloc` (size 16)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `handle` |
| 4 | 4 | `__u32` | `read_domains` |
| 8 | 4 | `__u32` | `write_domain` |
| 12 | 4 | `__u32` | `flags` |

### `struct drm_radeon_cs` (size 32)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `num_chunks` |
| 4 | 4 | `__u32` | `cs_id` |
| 8 | 8 | `__u64` | `chunks` |
| 16 | 8 | `__u64` | `gart_limit` |
| 24 | 8 | `__u64` | `vram_limit` |

### `struct drm_radeon_info` (size 16)

| Offset | Size | Type | Member |
|---|---|---|---|
| 0 | 4 | `__u32` | `request` |
| 4 | 4 | `__u32` | `pad` |
| 8 | 8 | `__u64` | `value` |
