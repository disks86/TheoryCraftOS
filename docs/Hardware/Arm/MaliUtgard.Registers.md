# Mali Utgard register tables

Generated from `linux/drivers/gpu/drm/lima/lima_regs.h` (Linux 7.4-rc7) and `mesa/src/gallium/drivers/lima/lima_gpu.h`,
`genxml/common.xml` (Mesa 27.0.0-devel). Companion to [MaliUtgard.md](MaliUtgard.md), which explains how the registers are used.

All registers are 32 bits wide and accessed with 32-bit loads and stores. Offsets are relative to the base of the unit
(see the unit base table in MaliUtgard.md section 4). Access types (R, W, RW) are as the Linux driver uses them. Field
descriptions marked "(vendor)" were added by hand from the Arm vendor driver r5p0-01rel0 (`drivers/gpu/arm/mali400/mali/` in the
Rockchip kernel tree); see MaliUtgard.md section 2. Reset values are known only for the PP frame and write-back registers
(MaliUtgard.md section 11.7 and the write-back table below).

## PMU (Power Management Unit)

| Offset | Register | Fields / command values |
|--------|----------|-------------------------|
| `0x00` | POWER_UP |  |
| `0x04` | POWER_DOWN | POWER_GP0_MASK: bit 0; POWER_L2_MASK: bit 1; POWER_PP_MASK(i): bit (2 + i); POWER_PP0_MASK: bit 1; POWER_PP13_MASK: bit 2; POWER_PP47_MASK: bit 3 |
| `0x08` | STATUS |  |
| `0x0C` | INT_MASK |  |
| `0x10` | INT_RAWSTAT |  |
| `0x18` | INT_CLEAR | INT_CMD_MASK: bit 0 |
| `0x1C` | SW_DELAY |  |

The domain bits listed under POWER_DOWN apply equally to POWER_UP and STATUS (STATUS: 1 = domain off). Mali-400 uses GP0/L2/PP_MASK(i);
Mali-450 uses GP0 (bit 0), PP0 (bit 1), PP1-3 (bit 2), PP4-7 (bit 3). INT_CMD_MASK (bit 0) is the same bit in INT_MASK, INT_RAWSTAT and
INT_CLEAR.

## L2 cache

| Offset | Register | Fields / command values |
|--------|----------|-------------------------|
| `0x0004` | SIZE |  |
| `0x0008` | STATUS | STATUS_COMMAND_BUSY: bit 0; STATUS_DATA_BUSY: bit 1 |
| `0x0010` | COMMAND | COMMAND_CLEAR_ALL: bit 0 |
| `0x0014` | CLEAR_PAGE | (vendor) write a page's physical address to invalidate its lines |
| `0x0018` | MAX_READS |  |
| `0x001C` | ENABLE | ENABLE_ACCESS: bit 0; ENABLE_READ_ALLOCATE: bit 1 |
| `0x0020` | PERFCNT_SRC0 |  |
| `0x0024` | PERFCNT_VAL0 |  |
| `0x0028` | PERFCNT_SRC1 |  |
| `0x002C` | ERFCNT_VAL1 |  |

## GP (geometry processor)

| Offset | Register | Fields / command values |
|--------|----------|-------------------------|
| `0x00` | VSCL_START_ADDR |  |
| `0x04` | VSCL_END_ADDR |  |
| `0x08` | PLBUCL_START_ADDR |  |
| `0x0c` | PLBUCL_END_ADDR |  |
| `0x10` | PLBU_ALLOC_START_ADDR |  |
| `0x14` | PLBU_ALLOC_END_ADDR |  |
| `0x20` | CMD | CMD_START_VS: bit 0; CMD_START_PLBU: bit 1; CMD_UPDATE_PLBU_ALLOC: bit 4; CMD_RESET: bit 5; CMD_FORCE_HANG: bit 6; CMD_STOP_BUS: bit 9; CMD_SOFT_RESET: bit 10 |
| `0x24` | INT_RAWSTAT | (vendor) writable: a 1 sets the raw bit |
| `0x28` | INT_CLEAR |  |
| `0x2C` | INT_MASK |  |
| `0x30` | INT_STAT | IRQ_VS_END_CMD_LST: bit 0; IRQ_PLBU_END_CMD_LST: bit 1; IRQ_PLBU_OUT_OF_MEM: bit 2; IRQ_VS_SEM_IRQ: bit 3; IRQ_PLBU_SEM_IRQ: bit 4; IRQ_HANG: bit 5; IRQ_FORCE_HANG: bit 6; IRQ_PERF_CNT_0_LIMIT: bit 7; IRQ_PERF_CNT_1_LIMIT: bit 8; IRQ_WRITE_BOUND_ERR: bit 9; IRQ_SYNC_ERROR: bit 10; IRQ_AXI_BUS_ERROR: bit 11; IRQ_AXI_BUS_STOPPED: bit 12; IRQ_VS_INVALID_CMD: bit 13; IRQ_PLB_INVALID_CMD: bit 14; IRQ_RESET_COMPLETED: bit 19; IRQ_SEMAPHORE_UNDERFLOW: bit 20; IRQ_SEMAPHORE_OVERFLOW: bit 21; IRQ_PTR_ARRAY_OUT_OF_BOUNDS: bit 22 |
| `0x34` | WRITE_BOUND_LOW |  |
| `0x3C` | PERF_CNT_0_ENABLE |  |
| `0x40` | PERF_CNT_1_ENABLE |  |
| `0x44` | PERF_CNT_0_SRC |  |
| `0x48` | PERF_CNT_1_SRC |  |
| `0x4C` | PERF_CNT_0_VALUE |  |
| `0x50` | PERF_CNT_1_VALUE |  |
| `0x54` | PERF_CNT_0_LIMIT |  |
| `0x68` | STATUS | STATUS_VS_ACTIVE: bit 1; STATUS_BUS_STOPPED: bit 2; STATUS_PLBU_ACTIVE: bit 3; STATUS_BUS_ERROR: bit 6; STATUS_WRITE_BOUND_ERR: bit 8 |
| `0x6C` | VERSION |  |
| `0x80` | VSCL_START_ADDR_READ |  |
| `0x84` | PLBCL_START_ADDR_READ |  |
| `0x94` | CONTR_AXI_BUS_ERROR_STAT |  |

The interrupt bits listed under INT_STAT have the same positions in INT_RAWSTAT, INT_CLEAR and INT_MASK.

## PP (pixel processor)

| Offset | Register | Fields / command values |
|--------|----------|-------------------------|
| `0x0000` | FRAME |  |
| `0x0004` | RSW |  |
| `0x0030` | STACK |  |
| `0x0034` | STACK_SIZE |  |
| `0x0040` | ORIGIN_OFFSET_X |  |
| `0x100 * (i + 1)` | WB(i) | WB_SOURCE_SELECT: value 0x0000; WB_SOURCE_ADDR: value 0x0004 |
| `0x1000` | VERSION |  |
| `0x1004` | CURRENT_REND_LIST_ADDR |  |
| `0x1008` | STATUS | STATUS_RENDERING_ACTIVE: bit 0; STATUS_BUS_STOPPED: bit 4 |
| `0x100c` | CTRL | CTRL_STOP_BUS: bit 0; CTRL_FLUSH_CACHES: bit 3; CTRL_FORCE_RESET: bit 5; CTRL_START_RENDERING: bit 6; CTRL_SOFT_RESET: bit 7 |
| `0x1020` | INT_RAWSTAT | (vendor) writable: a 1 sets the raw bit |
| `0x1024` | INT_CLEAR |  |
| `0x1028` | INT_MASK |  |
| `0x102c` | INT_STATUS | IRQ_END_OF_FRAME: bit 0; IRQ_END_OF_TILE: bit 1; IRQ_HANG: bit 2; IRQ_FORCE_HANG: bit 3; IRQ_BUS_ERROR: bit 4; IRQ_BUS_STOP: bit 5; IRQ_CNT_0_LIMIT: bit 6; IRQ_CNT_1_LIMIT: bit 7; IRQ_WRITE_BOUNDARY_ERROR: bit 8; IRQ_INVALID_PLIST_COMMAND: bit 9; IRQ_CALL_STACK_UNDERFLOW: bit 10; IRQ_CALL_STACK_OVERFLOW: bit 11; IRQ_RESET_COMPLETED: bit 12 |
| `0x1044` | WRITE_BOUNDARY_LOW |  |
| `0x1050` | BUS_ERROR_STATUS |  |
| `0x1080` | PERF_CNT_0_ENABLE |  |
| `0x1084` | PERF_CNT_0_SRC |  |
| `0x1088` | PERF_CNT_0_LIMIT |  |
| `0x108c` | PERF_CNT_0_VALUE |  |
| `0x10a0` | PERF_CNT_1_ENABLE |  |
| `0x10a4` | PERF_CNT_1_SRC |  |
| `0x10a8` | PERF_CNT_1_LIMIT |  |
| `0x10ac` | PERF_CNT_1_VALUE |  |
| `0x10b0` | PERFMON_CONTR | (vendor) heat map: bits 25:16 frame width in tiles; bit 0 enable |
| `0x10b4` | PERFMON_BASE | (vendor) heat-map buffer GPU VA, bits 2:0 zero |

The interrupt bits listed under INT_STATUS have the same positions in INT_RAWSTAT, INT_CLEAR and INT_MASK. WB(i) is the base of write-
back unit i (i = 0..2); its 12 words are described in the write-back table below.

## MMU

| Offset | Register | Fields / command values |
|--------|----------|-------------------------|
| `0x0000` | DTE_ADDR |  |
| `0x0004` | STATUS | STATUS_PAGING_ENABLED: bit 0; STATUS_PAGE_FAULT_ACTIVE: bit 1; STATUS_STALL_ACTIVE: bit 2; STATUS_IDLE: bit 3; STATUS_REPLAY_BUFFER_EMPTY: bit 4; STATUS_PAGE_FAULT_IS_WRITE: bit 5; STATUS_BUS_ID(x): value ((x >> 6) & 0x1F); STATUS_STALL_NOT_ACTIVE: bit 31 |
| `0x0008` | COMMAND | COMMAND_ENABLE_PAGING: value 0x00; COMMAND_DISABLE_PAGING: value 0x01; COMMAND_ENABLE_STALL: value 0x02; COMMAND_DISABLE_STALL: value 0x03; COMMAND_ZAP_CACHE: value 0x04; COMMAND_PAGE_FAULT_DONE: value 0x05; COMMAND_HARD_RESET: value 0x06 |
| `0x000C` | PAGE_FAULT_ADDR |  |
| `0x0010` | ZAP_ONE_LINE | (vendor) invalidate one cached mapping; the vendor helper writes (VA >> 22) & 0x3FF, see MaliUtgard.md section 5.3 |
| `0x0014` | INT_RAWSTAT | (vendor) writable: a 1 sets the raw bit |
| `0x0018` | INT_CLEAR |  |
| `0x001C` | INT_MASK | INT_PAGE_FAULT: bit 0; INT_READ_BUS_ERROR: bit 1 |
| `0x0020` | INT_STATUS |  |

The interrupt bits listed under INT_MASK have the same positions in INT_RAWSTAT, INT_CLEAR and INT_STATUS. COMMAND takes one of the
listed values (it is not a bit mask).

## DLBU (dynamic load-balancing unit, Mali-450)

| Offset | Register | Fields / command values |
|--------|----------|-------------------------|
| `0x0000` | MASTER_TLLIST_PHYS_ADDR | (vendor) bits 31:12 working-page physical address; bit 0 enable (turns on the PP-to-L2 router through the DLBU) |
| `0x0004` | MASTER_TLLIST_VADDR | (vendor) bits 31:12 working-page GPU VA |
| `0x0008` | TLLIST_VBASEADDR | (vendor) bits 31:12 PLB GPU VA |
| `0x000C` | FB_DIM | (vendor) bits 23:16 tiles in Y - 1; bits 7:0 tiles in X - 1 |
| `0x0010` | TLLIST_CONF | (vendor) bits 29:28 block size (0 = 128 B, 1 = 256, 2 = 512, 3 = 1024); bits 21:16 log2 tiles per block in Y; bits 5:0 log2 tiles per block in X |
| `0x0014` | START_TILE_POS | (vendor) bits 7:0 group 0 X; 15:8 group 0 Y; 23:16 group 1 X; 31:24 group 1 Y |
| `0x0018` | PP_ENABLE_MASK | (vendor) bit i (i = 0..7) = PP i takes tiles from the DLBU |

## BCAST (broadcast unit, Mali-450)

| Offset | Register | Fields / command values |
|--------|----------|-------------------------|
| `0x0` | BROADCAST_MASK | (vendor) bits 7:0 PPs receiving PP-broadcast writes; bits 23:16 PP MMUs receiving PPMMU-broadcast writes |
| `0x4` | INTERRUPT_MASK | (vendor) bits 7:0 PPs whose interrupts drive the broadcast `pp` line |

## Interrupt groupings used by the Linux driver

- `GP_IRQ_MASK_ALL` = GP_IRQ_VS_END_CMD_LST \| GP_IRQ_PLBU_END_CMD_LST \| GP_IRQ_PLBU_OUT_OF_MEM \| GP_IRQ_VS_SEM_IRQ \|
  GP_IRQ_PLBU_SEM_IRQ \| GP_IRQ_HANG \| GP_IRQ_FORCE_HANG \| GP_IRQ_PERF_CNT_0_LIMIT \| GP_IRQ_PERF_CNT_1_LIMIT \| GP_IRQ_WRITE_BOUND_ERR
  \| GP_IRQ_SYNC_ERROR \| GP_IRQ_AXI_BUS_ERROR \| GP_IRQ_AXI_BUS_STOPPED \| GP_IRQ_VS_INVALID_CMD \| GP_IRQ_PLB_INVALID_CMD \|
  GP_IRQ_RESET_COMPLETED \| GP_IRQ_SEMAPHORE_UNDERFLOW \| GP_IRQ_SEMAPHORE_OVERFLOW \| GP_IRQ_PTR_ARRAY_OUT_OF_BOUNDS
- `GP_IRQ_MASK_ERROR` = GP_IRQ_PLBU_OUT_OF_MEM \| GP_IRQ_FORCE_HANG \| GP_IRQ_WRITE_BOUND_ERR \| GP_IRQ_SYNC_ERROR \| GP_IRQ_AXI_BUS_ERROR
  \| GP_IRQ_VS_INVALID_CMD \| GP_IRQ_PLB_INVALID_CMD \| GP_IRQ_SEMAPHORE_UNDERFLOW \| GP_IRQ_SEMAPHORE_OVERFLOW \|
  GP_IRQ_PTR_ARRAY_OUT_OF_BOUNDS
- `GP_IRQ_MASK_USED` = GP_IRQ_VS_END_CMD_LST \| GP_IRQ_PLBU_END_CMD_LST \| GP_IRQ_MASK_ERROR
- `PP_IRQ_MASK_ALL` = PP_IRQ_END_OF_FRAME \| PP_IRQ_END_OF_TILE \| PP_IRQ_HANG \| PP_IRQ_FORCE_HANG \| PP_IRQ_BUS_ERROR \| PP_IRQ_BUS_STOP
  \| PP_IRQ_CNT_0_LIMIT \| PP_IRQ_CNT_1_LIMIT \| PP_IRQ_WRITE_BOUNDARY_ERROR \| PP_IRQ_INVALID_PLIST_COMMAND \|
  PP_IRQ_CALL_STACK_UNDERFLOW \| PP_IRQ_CALL_STACK_OVERFLOW \| PP_IRQ_RESET_COMPLETED
- `PP_IRQ_MASK_ERROR` = PP_IRQ_FORCE_HANG \| PP_IRQ_BUS_ERROR \| PP_IRQ_WRITE_BOUNDARY_ERROR \| PP_IRQ_INVALID_PLIST_COMMAND \|
  PP_IRQ_CALL_STACK_UNDERFLOW \| PP_IRQ_CALL_STACK_OVERFLOW
- `PP_IRQ_MASK_USED` = PP_IRQ_END_OF_FRAME \| PP_IRQ_MASK_ERROR

## PP frame registers (offsets 0x0000-0x0058) as a structure

The 23 words at PP offset 0x0000 are written from the `PP Frame` structure. Word *n* is the register at offset
4 * *n*. The field layout is in [MaliUtgard.Descriptors.md](MaliUtgard.Descriptors.md#pp-frame).

## Write-back unit registers

Three write-back units, WB0-WB2, at PP offsets 0x0100, 0x0200 and 0x0300, 12 words each (`LIMA_PP_WB_REG_NUM`).

| Word | Offset in WB | Name | Meaning |
|------|--------------|------|---------|
| 0 | 0x00 | type | 0 = unit disabled, 1 = depth/stencil buffer, 2 = colour buffer |
| 1 | 0x04 | address | GPU virtual address of the target surface (level offset and layer applied) |
| 2 | 0x08 | pixel_format | pixel (render-target) format code, see the pixel format table |
| 3 | 0x0c | downsample_factor | vendor name Target AA Format: downsampling factor on write-back, 0 = none; Mesa writes 0. The codes of the 2x-32x factors are unknown (MaliUtgard.md section 11.9) |
| 4 | 0x10 | pixel_layout | 0 = linear, 1 = interleaved (GX525 errata; not described), 2 = 16x16 block u-interleaved tiled ("interleaved blocks") |
| 5 | 0x14 | pitch | linear: row stride in bytes / 8; tiled: width of the frame in 16-pixel tiles |
| 6 | 0x18 | flags | bit 2 = swap red and blue on write; a big-endian bit and the dirty-bit enable are also here (GX525 errata), positions unknown |
| 7 | 0x1c | mrt_bits | MSAA: bitmask of the samples written (bit i = sample i); 0 without MSAA |
| 8 | 0x20 | mrt_pitch | MSAA: byte distance between the per-sample copies of the surface |
| 9 | 0x24 | unused0 | vendor name Global Test Enable; not written by any driver |
| 10 | 0x28 | unused1 | vendor name Global Test Reference Value; not written |
| 11 | 0x2c | unused2 | vendor name Global Test Compare Function; not written |

All twelve write-back registers reset to 0 (vendor driver `common/mali_pp.c`). Vendor names of words 0-8: Source Select, Target
Address, Target Pixel Format, Target AA Format, Target Layout, Target Scanline Length, Target Flags, MRT Enable, MRT Offset.
