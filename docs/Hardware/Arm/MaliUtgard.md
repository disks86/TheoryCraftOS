# Arm Mali Utgard (Mali-400, Mali-450)

This document describes the Arm Mali Utgard GPUs: the Mali-400 MP and Mali-450 MP, which Mesa drives with the `lima` Gallium driver and
Linux with the `lima` DRM driver. Utgard is a non-unified, tile-based OpenGL ES 2.0 design: a geometry processor (GP) runs vertex
shaders and bins primitives into per-tile lists, and one to eight pixel processors (PP) render the tiles. It shares nothing in its
programming model with the later Midgard and Bifrost generations ([MaliMidgard.md](MaliMidgard.md), [MaliBifrost.md](MaliBifrost.md));
the shared Mali shader document ([MaliShaderIsa.md](MaliShaderIsa.md)) covers the later instruction sets, and this document gives the
Utgard GP and PP instruction sets itself.

Companion files (generated tables):

- [MaliUtgard.Registers.md](MaliUtgard.Registers.md): every register of the GP, PP, MMU, L2 cache, PMU, DLBU and broadcast units with
  their bit fields, the interrupt groupings, and the write-back unit registers.
- [MaliUtgard.Descriptors.md](MaliUtgard.Descriptors.md): bit layouts of the render state word (RSW), texture descriptor, PP frame
  registers, clear values, stencil words and all their enumerations.
- [MaliUtgard.ShaderIsa.md](MaliUtgard.ShaderIsa.md): the GP 128-bit instruction layout with absolute bit positions, the PP control
  word and every PP instruction field layout, and all opcode enumerations.

## 1. Scope and identification

### 1.1 Chips covered

| Product | Processors | Notes |
|---------|------------|-------|
| Mali-400 MP1..MP4 | 1 GP, 1-4 PP, one L2 cache, optional PMU | each PP and the GP have their own MMU; no broadcast or load-balancing unit |
| Mali-450 MP1..MP8 | 1 GP, 1-8 PP, two or three L2 caches, optional PMU, broadcast unit (BCAST), dynamic load-balancing unit (DLBU) | PP groups of four share an L2 cache; PPs can be programmed through broadcast copies of the PP and MMU registers |
| Mali-200, Mali-300 | (product IDs only) | the version register values are known, but no driver supports them; not covered (unverified) |

Only the device-tree compatible selects Mali-400 versus Mali-450 behaviour; the number of PPs is discovered by probing (section 7.2).

### 1.2 Device-tree compatibles

The GPU node has one generic compatible, usually preceded by an SoC-specific one:

| Generic compatible | Driver model | SoC compatibles listed in the binding |
|--------------------|--------------|---------------------------------------|
| `arm,mali-400` | Mali-400 | `allwinner,sun4i-a10-mali`, `allwinner,sun7i-a20-mali`, `allwinner,sun8i-a23-mali`, `allwinner,sun8i-h3-mali`, `allwinner,sun8i-r40-mali`, `allwinner,sun50i-a64-mali`, `rockchip,rk3036-mali`, `rockchip,rk3066-mali`, `rockchip,rk3128-mali`, `rockchip,rk3188-mali`, `rockchip,rk3228-mali`, `samsung,exynos4210-mali`, `st,stih410-mali`, `stericsson,db8500-mali`, `xlnx,zynqmp-mali` |
| `arm,mali-450` | Mali-450 | `allwinner,sun50i-h5-mali`, `amlogic,meson8-mali`, `amlogic,meson8b-mali`, `amlogic,meson-gxbb-mali`, `amlogic,meson-gxl-mali`, `hisilicon,hi6220-mali`, `mediatek,mt7623-mali`, `rockchip,rk3328-mali`, `rockchip,rk3528-mali` |

`arm,mali-300` appears in the binding only as a comment; no driver binds it.

### 1.3 Version registers

Two read-only registers identify the cores. Both have the product ID in bits 31:16, the major revision in bits 15:8 and the minor
revision in bits 7:0 (for example r1p1 = major 1, minor 1).

| Register | Offset | Product ID values |
|----------|--------|-------------------|
| GP `VERSION` | GP base + 0x6C | 0x0A07 Mali-200 GP, 0x0C07 Mali-300 GP, 0x0B07 Mali-400 GP, 0x0D07 Mali-450 GP |
| PP `VERSION` | each PP base + 0x1000 | 0xC807 Mali-200 PP, 0xCE07 Mali-300 PP, 0xCD07 Mali-400 PP, 0xCF07 Mali-450 PP |

The Linux driver only prints these values; it does not change its behaviour on them. Mesa notes that the PP frame's `Origin Y` value
differs between driver releases r4p0 and r7p0 of the vendor blob (section 16), but has no per-revision table.

## 2. Sources

Written from (Mesa 3a97c266, Linux 21eda3ea):

- Linux `drivers/gpu/drm/lima/`: `lima_regs.h` (register map), `lima_device.c` and `lima_device.h` (unit list, offsets, bring-up order,
  clocks, resets, regulator), `lima_gp.c`, `lima_pp.c`, `lima_mmu.c`, `lima_l2_cache.c`, `lima_pmu.c`, `lima_bcast.c`, `lima_dlbu.c`
  (per-unit programming), `lima_vm.c`, `lima_vm.h` (page tables), `lima_sched.c`, `lima_sched.h` (job flow, timeouts, recovery),
  `lima_gem.c` (heap buffers, submission), `lima_devfreq.c`, `lima_drv.c` (ioctls, parameters), `lima_dump.h` (error dump format).
- Linux `include/uapi/drm/lima_drm.h` and `Documentation/devicetree/bindings/gpu/arm,mali-utgard.yaml`.
- Mesa `src/gallium/drivers/lima/`: `genxml/common.xml`, `genxml/gen_pack.py` (structure layouts and value encodings), `lima_gpu.h`
  (frame and write-back layouts), `lima_job.c` (PLBU stream head, PP frame, PLB and DLBU setup, PP tile streams), `lima_draw.c` (VS and
  PLBU commands, render state, attribute and varying descriptors, uniforms), `lima_texture.c`, `lima_format.c`, `lima_resource.c`
  (texture descriptors, formats, surface layout), `lima_screen.c`, `lima_screen.h`, `lima_context.c`, `lima_context.h` (limits, PLB
  sizes, static PP buffer), `lima_blit.c` (reload draws), `lima_state.c` (viewport), `lima_parser.c` (command decoding),
  `lima_program.c`, `lima_bo.c`.
- Mesa `src/gallium/drivers/lima/ir/gp/` (`codegen.h`, `codegen.c`, `disasm.c`, `gpir.h`, `nir.c`, `lower.c`, `scheduler.c`,
  `instr.c`) and `ir/pp/` (`codegen.h`, `codegen.c`, `disasm.c`, `ppir.h`, `node.c`, `node_to_instr.c`, `nir.c`, `regalloc.c`): the GP
  and PP instruction sets and their timing rules.
- Mesa `src/panfrost/shared/pan_tiling.c`: the 16x16 u-interleaved tiled layout that Utgard shares with later Malis.
- Mesa `src/gallium/drivers/lima/standalone/lima_disasm.c`: the offline-compiler binary container (MBS1).

## 3. Hardware overview

```
                 AXI master (32-bit physical addresses)
        +--------------+--------------+--------------+
        |              |              |              |
   L2 cache 0     L2 cache 1     L2 cache 2      (Mali-400: only L2 cache 0)
        |              |              |
   GP + GPMMU     PP0-PP3 +       PP4-PP7 +
                  PPMMU0-3        PPMMU4-7
                         \          /
               BCAST (broadcast), DLBU, PP broadcast, PPMMU broadcast   (Mali-450 only)
   PMU (power domains, optional)
```

- **GP (geometry processor)**: two front ends that share the core. The *vertex shader* (VS) unit executes a VS command list: it loads
  attributes and uniforms through descriptors, runs a GP shader once per vertex and stores varyings and the transformed position into
  memory. The *polygon list builder unit* (PLBU) executes a PLBU command list: it reads the transformed positions and index buffers,
  assembles, culls and scissors primitives and writes per-tile-block polygon lists into the *polygon list buffer* (PLB), growing into a
  *tile heap* for overflow. The two lists synchronise through semaphore commands. See section 10.3 and 10.4.
- **PP (pixel processor)**: renders one 16x16 pixel tile at a time into an on-chip tile buffer, following a per-PP list of tiles
  (the *PLBU array* or *PP tile stream*) or, on Mali-450, tiles handed out by the DLBU. For each tile it walks the polygon lists of
  that tile, rasterises, runs the fragment shader named by each primitive's render state word (RSW), and finally writes the tile buffer
  out through up to three *write-back* (WB) units. Each PP has its own MMU and is programmed with 23 frame registers plus 36 WB
  registers per job.
- **MMU**: one per processor (GPMMU, PPMMU0..7). Two-level page tables with 4 KiB pages, 32-bit virtual and physical addresses.
- **L2 cache**: shared read cache in front of the bus; must be flushed before every job (section 16).
- **PMU**: optional power controller with one bit per power domain.
- **BCAST** (Mali-450): forwards register writes made to the *PP broadcast* region (base 0x16000) and the *PPMMU broadcast* region
  (base 0x15000) to every PP or PP MMU selected in its mask, and merges their interrupts into one line.
- **DLBU** (Mali-450): dynamic load balancer; hands tiles of the frame to the PPs in its enable mask so all PPs can share one job
  without a per-PP tile list.

There is no command processor, no firmware and no ring: the CPU starts each job by writing frame registers and a start command, and
learns of completion through interrupts.

## 4. Bus resources

### 4.1 MMIO region

One MMIO region (the example node on Allwinner A20 uses base 0x01C40000, size 0x10000; a Mali-450 needs at least 0x30000 bytes to reach
PP7). Unit offsets from the region base:

| Unit | Mali-400 | Mali-450 | Required | Interrupt name |
|------|----------|----------|----------|----------------|
| GP | 0x00000 | 0x00000 | yes | `gp` |
| L2 cache 0 | 0x01000 | 0x10000 | yes | - |
| L2 cache 1 | - | 0x01000 | Mali-450: yes | - |
| L2 cache 2 | - | 0x11000 | only if a PP4..7 exists | - |
| PMU | 0x02000 | 0x02000 | optional | `pmu` |
| GPMMU | 0x03000 | 0x03000 | yes | `gpmmu` |
| PPMMU0..3 | 0x04000, 0x05000, 0x06000, 0x07000 | same | PPMMU0 yes | `ppmmu0`..`ppmmu3` |
| PPMMU4..7 | - | 0x1C000, 0x1D000, 0x1E000, 0x1F000 | optional | `ppmmu4`..`ppmmu7` |
| PP0..3 | 0x08000, 0x0A000, 0x0C000, 0x0E000 | same | PP0 yes | `pp0`..`pp3` |
| PP4..7 | - | 0x28000, 0x2A000, 0x2C000, 0x2E000 | optional | `pp4`..`pp7` |
| BCAST | - | 0x13000 | Mali-450: yes | - |
| DLBU | - | 0x14000 | Mali-450: yes | - |
| PPMMU broadcast | - | 0x15000 | Mali-450: yes | - |
| PP broadcast | - | 0x16000 | Mali-450: yes | `pp` (the merged PP interrupt) |

Cache assignment: on Mali-400 the GP and all PPs use L2 cache 0. On Mali-450 the GP uses L2 cache 0 (0x10000), PP0..3 use L2 cache 1
(0x01000) and PP4..7 use L2 cache 2 (0x11000); in general PP *i* uses L2 cache 1 + (*i* >> 2). A PP is usable only when the PP, its MMU
and its L2 cache are all present.

### 4.2 Interrupts

The binding allows 4 to 20 interrupts, named `gp`, `gpmmu`, `pp`, `pp0`..`pp7`, `ppmmu0`..`ppmmu7`, `pmu` and `combined`. Each unit has
its own line, except that on Mali-450 the PP interrupts are taken through the broadcast unit's merged `pp` line (the per-PP lines may
also be listed). The ST-Ericsson DB8500 has a single `combined` line (unverified how a driver demultiplexes it; Linux does not support
it). Lines may be shared, so every handler first reads its unit's status register and returns "not mine" when it is zero.

### 4.3 Clocks, resets, regulators, power domains

| Resource | Name | Use |
|----------|------|-----|
| Clock | `bus` | bus interface clock; enable first |
| Clock | `core` | GPU core clock; enable second; this is the clock that frequency scaling changes |
| Reset | (array, optional) | shared reset lines; deassert after the clocks. Required on several SoCs; HiSilicon Hi6220 needs two (`ao_g3d`, `media_g3d`) |
| Regulator | `mali` | optional core supply; enable after the resets |
| Power domain | (one at most) | SoC power domain around the GPU |
| OPP table | `operating-points-v2` | frequency/voltage pairs for scaling |
| Thermal | `#cooling-cells = 2` | the GPU can be a cooling device |

The GPU masters the bus with 32-bit physical addresses only: every page table, page and buffer must be below 4 GiB.

## 5. Register reference

All registers are 32-bit and must be accessed with 32-bit reads and writes. The complete tables, with every bit, are in
[MaliUtgard.Registers.md](MaliUtgard.Registers.md). The registers a driver uses, by unit:

### 5.1 GP (base 0x00000)

| Offset | Name | Access | Use |
|--------|------|--------|-----|
| 0x00 | VSCL_START_ADDR | RW | GPU VA of the first VS command |
| 0x04 | VSCL_END_ADDR | RW | GPU VA one past the last VS command |
| 0x08 | PLBUCL_START_ADDR | RW | GPU VA of the first PLBU command |
| 0x0C | PLBUCL_END_ADDR | RW | GPU VA one past the last PLBU command |
| 0x10 | PLBU_ALLOC_START_ADDR | RW | tile heap start (GPU VA) |
| 0x14 | PLBU_ALLOC_END_ADDR | RW | tile heap end (GPU VA, exclusive) |
| 0x20 | CMD | W | bit 0 START_VS, bit 1 START_PLBU, bit 4 UPDATE_PLBU_ALLOC, bit 5 RESET, bit 6 FORCE_HANG, bit 9 STOP_BUS, bit 10 SOFT_RESET |
| 0x24 | INT_RAWSTAT | R | raw interrupt status |
| 0x28 | INT_CLEAR | W | write 1 to clear |
| 0x2C | INT_MASK | RW | 1 = enabled |
| 0x30 | INT_STAT | R | RAWSTAT & MASK |
| 0x34 | WRITE_BOUND_LOW | RW | write-bound check limit (not used by Linux; unverified) |
| 0x3C, 0x40 | PERF_CNT_0/1_ENABLE | RW | performance counter enables |
| 0x44, 0x48 | PERF_CNT_0/1_SRC | RW | counter event select (event numbers unknown) |
| 0x4C, 0x50 | PERF_CNT_0/1_VALUE | R | counter values |
| 0x54 | PERF_CNT_0_LIMIT | RW | counter 0 limit; also used as a scratch register to detect the end of a hard reset |
| 0x68 | STATUS | R | bit 1 VS_ACTIVE, bit 2 BUS_STOPPED, bit 3 PLBU_ACTIVE, bit 6 BUS_ERROR, bit 8 WRITE_BOUND_ERR |
| 0x6C | VERSION | R | section 1.3 |
| 0x80 | VSCL_START_ADDR_READ | R | current VS command pointer |
| 0x84 | PLBCL_START_ADDR_READ | R | current PLBU command pointer |
| 0x94 | CONTR_AXI_BUS_ERROR_STAT | R | bus error details |

GP interrupt bits (same positions in RAWSTAT, CLEAR, MASK, STAT):

| Bit | Name | Class |
|-----|------|-------|
| 0 | VS_END_CMD_LST | completion |
| 1 | PLBU_END_CMD_LST | completion |
| 2 | PLBU_OUT_OF_MEM | error (recoverable: tile heap exhausted) |
| 3 | VS_SEM_IRQ | not used |
| 4 | PLBU_SEM_IRQ | not used |
| 5 | HANG | not used |
| 6 | FORCE_HANG | error |
| 7, 8 | PERF_CNT_0/1_LIMIT | not used |
| 9 | WRITE_BOUND_ERR | error |
| 10 | SYNC_ERROR | error |
| 11 | AXI_BUS_ERROR | error |
| 12 | AXI_BUS_STOPPED | not used |
| 13 | VS_INVALID_CMD | error |
| 14 | PLB_INVALID_CMD | error |
| 19 | RESET_COMPLETED | soft reset done |
| 20 | SEMAPHORE_UNDERFLOW | error |
| 21 | SEMAPHORE_OVERFLOW | error |
| 22 | PTR_ARRAY_OUT_OF_BOUNDS | error |

`MASK_ALL` = all bits above; `MASK_ERROR` = bits 2, 6, 9, 10, 11, 13, 14, 20, 21, 22; `MASK_USED` = bits 0, 1 and `MASK_ERROR`.

### 5.2 PP (bases in section 4.1; Mali-450 broadcast copy at 0x16000)

| Offset | Name | Access | Use |
|--------|------|--------|-----|
| 0x0000-0x0058 | frame registers (23 words) | RW | the PP frame (section 10.6); word 0 FRAME (tile list address), word 1 RSW, word 12 (0x30) STACK, word 13 (0x34) STACK_SIZE, word 16 (0x40) ORIGIN_OFFSET_X |
| 0x0100, 0x0200, 0x0300 | WB0, WB1, WB2 (12 words each) | RW | write-back units (section 11.9) |
| 0x1000 | VERSION | R | section 1.3 |
| 0x1004 | CURRENT_REND_LIST_ADDR | R | current tile-list pointer |
| 0x1008 | STATUS | R | bit 0 RENDERING_ACTIVE, bit 4 BUS_STOPPED |
| 0x100C | CTRL | W | bit 0 STOP_BUS, bit 3 FLUSH_CACHES, bit 5 FORCE_RESET, bit 6 START_RENDERING, bit 7 SOFT_RESET |
| 0x1020 | INT_RAWSTAT | RW | raw status (Linux also writes it, see section 7.5) |
| 0x1024 | INT_CLEAR | W | write 1 to clear |
| 0x1028 | INT_MASK | RW | 1 = enabled |
| 0x102C | INT_STATUS | R | RAWSTAT & MASK |
| 0x1044 | WRITE_BOUNDARY_LOW | RW | not used by Linux |
| 0x1050 | BUS_ERROR_STATUS | R | bus error details |
| 0x1080-0x108C | PERF_CNT_0_ENABLE, _SRC, _LIMIT, _VALUE | RW | counter 0; LIMIT doubles as the hard-reset scratch register |
| 0x10A0-0x10AC | PERF_CNT_1_ENABLE, _SRC, _LIMIT, _VALUE | RW | counter 1 |
| 0x10B0 | PERFMON_CONTR | RW | not used |
| 0x10B4 | PERFMON_BASE | RW | not used |

PP interrupt bits: 0 END_OF_FRAME, 1 END_OF_TILE, 2 HANG, 3 FORCE_HANG, 4 BUS_ERROR, 5 BUS_STOP, 6 CNT_0_LIMIT, 7 CNT_1_LIMIT,
8 WRITE_BOUNDARY_ERROR, 9 INVALID_PLIST_COMMAND, 10 CALL_STACK_UNDERFLOW, 11 CALL_STACK_OVERFLOW, 12 RESET_COMPLETED.
`MASK_ALL` = bits 0-12; `MASK_ERROR` = bits 3, 4, 8, 9, 10, 11; `MASK_USED` = bit 0 and `MASK_ERROR`.

### 5.3 MMU (GPMMU, PPMMUn; Mali-450 broadcast copy at 0x15000)

| Offset | Name | Access | Use |
|--------|------|--------|-----|
| 0x00 | DTE_ADDR | RW | physical address of the page directory (bits 31:12; low 12 bits read back as 0) |
| 0x04 | STATUS | R | bit 0 PAGING_ENABLED, 1 PAGE_FAULT_ACTIVE, 2 STALL_ACTIVE, 3 IDLE, 4 REPLAY_BUFFER_EMPTY, 5 PAGE_FAULT_IS_WRITE, 10:6 BUS_ID (which master faulted), 31 STALL_NOT_ACTIVE |
| 0x08 | COMMAND | W | value, not a mask: 0 ENABLE_PAGING, 1 DISABLE_PAGING, 2 ENABLE_STALL, 3 DISABLE_STALL, 4 ZAP_CACHE (invalidate TLB), 5 PAGE_FAULT_DONE, 6 HARD_RESET |
| 0x0C | PAGE_FAULT_ADDR | R | faulting virtual address |
| 0x10 | ZAP_ONE_LINE | W | invalidate the TLB entry of one address (not used by Linux; unverified) |
| 0x14 | INT_RAWSTAT | R | |
| 0x18 | INT_CLEAR | W | |
| 0x1C | INT_MASK | RW | |
| 0x20 | INT_STATUS | R | bit 0 PAGE_FAULT, bit 1 READ_BUS_ERROR |

### 5.4 L2 cache

| Offset | Name | Access | Use |
|--------|------|--------|-----|
| 0x04 | SIZE | R | bits 31:24 log2(external bus width in bits), 23:16 log2(cache size in bytes), 15:8 log2(associativity), 7:0 log2(line size in bytes) |
| 0x08 | STATUS | R | bit 0 COMMAND_BUSY, bit 1 DATA_BUSY |
| 0x10 | COMMAND | W | bit 0 CLEAR_ALL (invalidate the whole cache) |
| 0x14 | CLEAR_PAGE | W | invalidate one page (not used by Linux; unverified) |
| 0x18 | MAX_READS | RW | maximum outstanding reads; Linux writes 0x1C |
| 0x1C | ENABLE | RW | bit 0 ACCESS, bit 1 READ_ALLOCATE |
| 0x20, 0x28 | PERFCNT_SRC0/1 | RW | counter event select |
| 0x24, 0x2C | PERFCNT_VAL0/1 | R | counter values |

### 5.5 PMU (base 0x02000)

| Offset | Name | Access | Use |
|--------|------|--------|-----|
| 0x00 | POWER_UP | W | write a domain mask to power those domains up |
| 0x04 | POWER_DOWN | W | write a domain mask to power those domains down |
| 0x08 | STATUS | R | 1 = domain powered off |
| 0x0C | INT_MASK | RW | bit 0 = command done |
| 0x10 | INT_RAWSTAT | R | bit 0 = command done |
| 0x18 | INT_CLEAR | W | bit 0 = command done |
| 0x1C | SW_DELAY | RW | power switch delay in cycles; Linux writes 0xFFFF |

Domain masks:

| Bit | Mali-400 | Mali-450 |
|-----|----------|----------|
| 0 | GP | GP |
| 1 | L2 cache | PP0 (and its L2 cache) |
| 2 | PP0 | PP1-PP3 |
| 3 | PP1 | PP4-PP7 |
| 4 | PP2 | - |
| 5 | PP3 | - |

On Mali-400 the PP *i* bit is 2 + *i*. On Mali-450 each domain brings up its own L2 cache, so there is no separate L2 bit.

### 5.6 BCAST (Mali-450, base 0x13000)

| Offset | Name | Use |
|--------|------|-----|
| 0x0 | BROADCAST_MASK | bits 15:0: PPs (bit *i* = PP *i*) that receive writes made to the PP and PPMMU broadcast regions. Linux writes `present_mask << 16` at initialisation and later sets the low half per job keeping the upper half; the meaning of bits 31:16 is unverified |
| 0x4 | INTERRUPT_MASK | bits 7:0: PPs whose interrupts are merged onto the broadcast `pp` line; Linux writes the present-PP mask |

### 5.7 DLBU (Mali-450, base 0x14000)

| Offset | Name | Use |
|--------|------|-----|
| 0x00 | MASTER_TLLIST_PHYS_ADDR | physical address of a 4 KiB working page owned by the DLBU, OR 1 (bit 0 = enable; unverified) |
| 0x04 | MASTER_TLLIST_VADDR | GPU VA at which that page is mapped in every address space (0xFFF00000) |
| 0x08 | TLLIST_VBASEADDR | GPU VA of the PLB (polygon list buffer) of the job |
| 0x0C | FB_DIM | bits 31:16 = frame height in tiles - 1, bits 15:0 = frame width in tiles - 1 (as Mesa encodes it) |
| 0x10 | TLLIST_CONF | bits 31:28 = log2(PLB block bytes) - 7 (2 for 512-byte blocks), bits 23:16 = block shift in Y, bits 15:0 = block shift in X |
| 0x14 | START_TILE_POS | Mesa writes ((height in tiles - 1) << 24) \| ((width in tiles - 1) << 16) (meaning unverified) |
| 0x18 | PP_ENABLE_MASK | bit *i* = PP *i* takes tiles from the DLBU; 0 = DLBU unused |

## 6. Access patterns

- Every register is directly memory mapped; there is no index/data window, no mailbox and no forcewake. The PMU (when present) must have
  powered a unit's domain before its registers are touched.
- Polling: the Linux driver uses two poll styles. *Busy poll* (no sleep) with a 100 us timeout for MMU commands, GP/PP soft-reset
  completion and L2 flush (1000 us); *sleeping poll* (10 us step, 100 us timeout) for hard-reset steps; *PMU command* poll with a 100 us
  step and a 100 ms timeout.
- Ordering: frame registers must all be written before the start command; writes to one unit are not reordered by the GPU, and plain
  MMIO write ordering (device memory) is enough. No barrier beyond a normal write barrier before the start command is needed (the
  driver writes buffer contents through write-combined or uncached CPU mappings and relies on the cache flush in section 10.1).
- Mali-450 broadcast: a write to the PP broadcast region (0x16000 + offset) or the PPMMU broadcast region (0x15000 + offset) is
  repeated to every PP or PP MMU whose bit is set in BCAST `BROADCAST_MASK`. Reads from the broadcast regions are not used (unverified
  what they return); read each PP's own registers instead.
- One job runs per pipe at a time: one GP job, and one PP job spread over all PPs. GP and PP jobs of different frames may run
  concurrently.

## 7. Initialization

### 7.1 Power, clocks and resets

1. Set the DMA mask to 32 bits; all GPU-visible memory must have physical addresses below 4 GiB.
2. Enable clock `bus`, then clock `core`.
3. Deassert the reset lines (if any).
4. Enable regulator `mali` (if any).
5. Bring up the units in this order, each only if present: PMU, GPMMU, PPMMU0..7, GP, PP0..7, L2 cache 0..2, DLBU, BCAST, PP broadcast,
   PPMMU broadcast. (The L2 caches are initialised after the processors in Linux; nothing runs until a job is submitted, so the order
   among processors and caches only matters for the PMU, which must be first.)

Power-down runs the same list in reverse, then disables the regulator, asserts the resets and stops `core` then `bus`.

### 7.2 Discovering which units exist

The optional units cannot be detected by reading an ID. The probe is:

- **MMU**: write 0xCAFEBABE to `DTE_ADDR`; the unit exists if it reads back 0xCAFEB000 (the low 12 bits are not stored).
- **PP *i***: present if its interrupt (`pp<i>`) and its MMU are present and its L2 cache exists.
- **PMU**: present if the `pmu` interrupt is listed; Linux treats a missing PMU as "domains always on".
- The required units of section 4.1 missing is a probe failure.

The number of PPs used = the count of PPs that passed the check. The bitmask of present PPs is used for BCAST and DLBU.

### 7.3 PMU

1. `INT_MASK` = 0 (the driver polls `INT_RAWSTAT` instead).
2. `SW_DELAY` = 0xFFFF. A smaller value makes the GPU unstable at high clock rates.
3. Read `STATUS`. If it is non-zero (some domain off), write that value to `POWER_UP`, then poll `INT_RAWSTAT` bit 0 (100 us step,
   100 ms timeout), then write 1 to `INT_CLEAR`.

Power-down (suspend): mask = all present domains; `stat` = ~`STATUS` & mask (domains now on); if non-zero write `stat` to `POWER_DOWN`.
On Mali-400 do not wait: the PMU raises no completion when every domain goes off (this is how Linux handles it); just write 1 to
`INT_CLEAR`. On Mali-450 poll `INT_RAWSTAT` bit 0 as above, then clear it.

### 7.4 L2 cache

1. Flush: write 1 (CLEAR_ALL) to `COMMAND`, then busy-poll `STATUS` bit 0 clear (timeout 1000 us).
2. `ENABLE` = 3 (ACCESS | READ_ALLOCATE).
3. `MAX_READS` = 0x1C.

On Mali-400, when the PMU exists, power the L2 domain first (the PMU step above already powered everything). `SIZE` is informative only.

### 7.5 GP and PP

GP:

1. Read and log `VERSION`.
2. Soft reset (below) and wait for it.

GP soft reset:

1. `INT_MASK` = 0.
2. `INT_CLEAR` = RESET_COMPLETED (bit 19).
3. `CMD` = SOFT_RESET (bit 10).
4. Busy-poll `INT_RAWSTAT` bit 19 set (timeout 100 us). Linux starts the reset after each job and only waits for it before starting the
   next one.
5. `INT_CLEAR` = `MASK_ALL`; `INT_MASK` = `MASK_USED`.

PP (at probe and resume each present PP individually; after a job, on Mali-450, Linux issues steps 1-3 once through the PP
broadcast region, so they reach every PP selected in BCAST `BROADCAST_MASK`, and then performs step 4-5 on each PP of the job
individually through its own registers):

1. Read and log `VERSION`.
2. Soft reset:
   1. `INT_MASK` = 0.
   2. Write `MASK_ALL` to `INT_RAWSTAT` (Linux writes the raw register here, not `INT_CLEAR`; unverified whether it has an effect).
   3. `CTRL` = SOFT_RESET (bit 7).
   4. Busy-poll (timeout 100 us) until `STATUS` bit 0 (RENDERING_ACTIVE) is clear and `INT_RAWSTAT` equals exactly RESET_COMPLETED
      (0x1000).
   5. `INT_CLEAR` = `MASK_ALL`; `INT_MASK` = `MASK_USED`.

Hard reset (recovery after a hang or timeout), the same shape for GP and PP:

1. `PERF_CNT_0_LIMIT` = 0xC0FFE000 (scratch marker).
2. `INT_MASK` = 0.
3. GP: `CMD` = STOP_BUS (bit 9); PP: `CTRL` = STOP_BUS (bit 0).
4. Poll `STATUS` BUS_STOPPED (GP bit 2, PP bit 4) set, 10 us step, 100 us timeout. On timeout Linux logs the error and abandons the
   hard reset at this point (steps 5-7 are not performed and the interrupt mask stays 0).
5. GP: `CMD` = RESET (bit 5); PP: `CTRL` = FORCE_RESET (bit 5).
6. Poll, 10 us step, 100 us timeout: write 0xC01A0000 to `PERF_CNT_0_LIMIT` and read it back; the reset is over when the read value
   equals what was written (while in reset the register does not hold values). On timeout Linux logs and abandons the reset as in
   step 4.
7. `PERF_CNT_0_LIMIT` = 0; `INT_CLEAR` = `MASK_ALL`; `INT_MASK` = `MASK_USED`. Any soft reset that was pending for this processor is
   considered done (do not wait for it before the next job).

### 7.6 MMU

For each present MMU (GPMMU, PPMMU*n*; on Mali-450 the PPMMU broadcast copy only receives later VM switches):

1. `COMMAND` = HARD_RESET (6). (Linux writes it twice in a row; one write is expected to suffice, unverified.)
2. Busy-poll until `DTE_ADDR` reads 0 (100 us).
3. `INT_MASK` = 3 (PAGE_FAULT | READ_BUS_ERROR).
4. `DTE_ADDR` = physical address of an empty page directory (a VM with nothing mapped except, on Mali-450, the DLBU page).
5. `COMMAND` = ENABLE_PAGING (0); busy-poll `STATUS` bit 0 set.

### 7.7 Mali-450 BCAST and DLBU

BCAST: `BROADCAST_MASK` = present_pp_mask << 16; `INTERRUPT_MASK` = present_pp_mask. Reset of the BCAST is the same two writes.
To silence the broadcast interrupt write 0 to both registers.

DLBU:

1. Allocate one 4 KiB page of DMA memory below 4 GiB (the DLBU's working page; contents managed by hardware).
2. Map it at GPU VA 0xFFF00000 in every address space (section 9.4).
3. `MASTER_TLLIST_PHYS_ADDR` = page physical address | 1.
4. `MASTER_TLLIST_VADDR` = 0xFFF00000.

## 8. Firmware

None. Utgard has no microcontroller and loads no firmware; shaders are plain memory buffers referenced from commands and render state.

## 9. Memory management

### 9.1 Address spaces

Each MMU translates 32-bit GPU virtual addresses to 32-bit physical addresses with 4 KiB pages. All MMUs used by a job point at the same
page directory, so one process has one address space for GP and PP. Usable VA range: 0x00000000 to 0xFFFFFFFF on Mali-400; on Mali-450
0x00000000 to 0xFFEFFFFF, because 0xFFF00000 and up is reserved for the DLBU page. Linux keeps an empty address space to point idle
MMUs at.

### 9.2 Page directory and page tables

- Page directory: one 4 KiB page of 1024 32-bit entries, indexed by VA bits 31:22. Entry = physical address of a page table (bits
  31:12) | bit 0 PRESENT.
- Page table: one 4 KiB page of 1024 32-bit entries, indexed by VA bits 21:12. Entry = physical page address (bits 31:12) | flags.

Page-table entry flags:

| Bit | Name | Meaning |
|-----|------|---------|
| 0 | PRESENT | entry valid |
| 1 | READ_PERMISSION | readable |
| 2 | WRITE_PERMISSION | writable |
| 3 | OVERRIDE_CACHE | use bits 4-8 instead of the default bus attributes |
| 4 | WRITE_CACHEABLE | |
| 5 | WRITE_ALLOCATE | |
| 6 | WRITE_BUFFERABLE | |
| 7 | READ_CACHEABLE | |
| 8 | READ_ALLOCATE | |

Linux maps every page with 0x1DF (PRESENT, READ, WRITE, OVERRIDE_CACHE, WRITE_CACHEABLE, WRITE_BUFFERABLE, READ_CACHEABLE,
READ_ALLOCATE; WRITE_ALLOCATE clear). The uncached combination 0x7 (PRESENT | READ | WRITE) is defined but unused. No execute or
privilege bits exist. Linux allocates page tables eight at a time as one 32 KiB block (covering 32 MiB of VA) and frees them with the
address space.

### 9.3 TLB maintenance

- After changing a mapping that a running job might use: `COMMAND` = ZAP_CACHE on every MMU of the address space. Linux only changes
  mappings while no job of that address space runs, and zaps on every address-space switch.
- Address-space switch (before each job, on the MMUs of that pipe):
  1. `COMMAND` = ENABLE_STALL (2); busy-poll `STATUS` bit 2 set.
  2. `DTE_ADDR` = new page directory.
  3. `COMMAND` = ZAP_CACHE (4).
  4. `COMMAND` = DISABLE_STALL (3); busy-poll `STATUS` bit 2 clear.

  On Mali-450 the PP side does this once through the PPMMU broadcast region (with BROADCAST_MASK selecting the PPs).
- During tile-heap growth (section 10.5) the GPU is not stalled: flush the L2 caches and zap the MMU TLBs before letting it resume.

### 9.4 The DLBU page (Mali-450)

Every address space maps the DLBU's 4 KiB working page at 0xFFF00000 with the normal page flags. It must exist before any PP job using
the DLBU runs.

### 9.5 Buffer placement and alignment

| Object | Alignment | Source |
|--------|-----------|--------|
| VS and PLBU command lists | 8 bytes (commands are 64-bit) | |
| PP tile streams (PLBU array) | 0x20 per PP stream (Mesa) | |
| PLB blocks | 512 bytes each | |
| RSW | 64 bytes (address stored >> 6) | |
| Fragment shader | 32 bytes (address stored >> 5) | |
| Vertex shader, uniform and varying descriptors | 16 bytes | |
| Texture descriptor list and descriptors | 64 bytes | |
| Texture mip levels | 64 bytes (address stored >> 6) | |
| Render targets (WB address) | 8 bytes; 64 for anything that may also be sampled (reload) | |
| Linear surface row stride | multiple of 8 bytes (WB pitch is stride / 8) | |
| Fragment stack | 64 bytes | |

### 9.6 Surface layouts

Two layouts exist, linear and *16x16 block u-interleaved* (Linux format modifier `DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED`):

- The surface is cut into 16x16-pixel tiles stored in row-major tile order. A tile occupies 256 x bytes-per-pixel bytes. The distance
  between two rows of tiles is 16 x the linear row stride of the (16-pixel-aligned) width.
- Inside a tile, the pixel (x, y) with x, y in 0..15 is at index
  `i = interleave(y) XOR spread(x)`, where `spread(x)` puts x bit *k* at bit 2*k* (x0 -> bit 0, x1 -> bit 2, x2 -> bit 4, x3 -> bit 6) and
  `interleave(y)` puts y bit *k* at both bits 2*k* and 2*k*+1 (y0 -> bits 0 and 1, y1 -> bits 2 and 3, and so on). The byte offset is
  i x bytes-per-pixel.
- Block-compressed formats (ETC1) use the same scheme on 4x4 blocks: a "tile" is 16x16 blocks (64x64 pixels), and the formula applies
  to block coordinates.

Miptree as Mesa lays it out (the hardware only needs each level address and, for linear, the stride):

1. For each level, width and height are aligned up to 16 when the surface may be tiled or rendered to.
2. Level size = stride x rows x array layers x depth, aligned up to 64 bytes; levels are packed one after another from offset 0.
3. Layer stride of a level = stride(align16(width)) x align16(height) (divided by 4 for compressed formats).
4. MSAA (4 samples): the whole miptree is repeated per sample; `mrt_pitch` = size of one copy.

Render targets used for scan-out are linear. Textures and render targets that are not shared are tiled.

## 10. Command submission

### 10.1 Job flow

A frame is one GP job followed by one PP job that consumes the PLB written by the GP job. For each job the driver:

1. Waits for the job's dependencies.
2. Flushes (CLEAR_ALL) every L2 cache the pipe uses: GP: L2 cache 0; PP: all PP L2 caches (Mali-400: cache 0; Mali-450: caches 1 and 2).
   Skipping it makes jobs read stale data and hang or fault.
3. Switches the pipe's MMUs to the job's address space (section 9.3).
4. Starts the job (section 10.2 / 10.6).
5. Arms a timeout (Linux default 10 s).

When the job ends successfully (interrupt) the driver starts an asynchronous soft reset (section 7.5) of the processors of the pipe,
which must complete before the next start: the GP; on Mali-400 each PP; on Mali-450 one soft reset written through the PP broadcast
region. A failed job is not soft reset; it goes through the recovery of section 15.3.

### 10.2 GP job start

The GP job is six words: VS list start, VS list end, PLBU list start, PLBU list end, tile heap start, tile heap end.

1. Validate: each start <= end; not both lists empty.
2. If the tile heap is a growable buffer, tile heap end = tile heap start + its current backed size.
3. `cmd` = START_VS if the VS list is not empty, | START_PLBU if the PLBU list is not empty.
4. Wait for a pending GP soft reset (section 7.5).
5. Write the six words to GP 0x00, 0x04, 0x08, 0x0C, 0x10, 0x14.
6. `CMD` = UPDATE_PLBU_ALLOC (bit 4), to latch the heap range.
7. `CMD` = `cmd`.

Completion (interrupt handler): read `INT_STAT` and `STATUS`. Zero `INT_STAT` = not ours. If any `MASK_ERROR` bit is set, write 0 to
`INT_MASK` in every case (no further GP interrupts until the GP is resumed or hard reset), then: when PLBU_OUT_OF_MEM is the only error
bit and the job's tile heap is a growable buffer (step 2 above found one), the job is resumable (section 10.5); otherwise the job has
failed and goes to recovery (section 15.3). Without error bits the job is done when VS_END_CMD_LST or PLBU_END_CMD_LST is set and
`STATUS` shows neither VS_ACTIVE nor PLBU_ACTIVE (one list may end before the other; wait for the second interrupt). In all cases write
the `INT_STAT` value read to `INT_CLEAR`.

### 10.3 VS command list

A list of 64-bit commands (two little-endian words, *w0* then *w1*); the command is identified by the top bits of *w1*. The values below
are those Mesa emits; field meanings are from Mesa.

| Command | w0 | w1 |
|---------|----|----|
| SEMAPHORE_BEGIN_1 | 0x00028000 | 0x50000000 |
| SEMAPHORE_BEGIN_2 | 0x00000001 | 0x50000000 |
| SEMAPHORE_END | 0x00018000 if indexed draw, else 0 | 0x50000000 |
| UNIFORMS_ADDRESS | GPU VA of the GP uniform buffer | 0x30000000 \| (size in bytes, rounded up to 16) << 12 |
| SHADER_ADDRESS | GPU VA of the vertex shader | 0x40000000 \| (size in bytes) << 12 |
| SHADER_INFO | (prefetch << 20) \| ((instructions - 1) << 10) | 0x10000040 |
| VARYING_ATTRIBUTE_COUNT | ((varyings - 1) << 8) \| ((attributes - 1) << 24) | 0x10000042 |
| UNKNOWN1 | 0x00000003 | 0x10000041 |
| ATTRIBUTES_ADDRESS | GPU VA of the attribute descriptors | 0x20000000 \| (attributes << 17) |
| VARYINGS_ADDRESS | GPU VA of the varying descriptors | 0x20000008 \| (varyings << 17) |
| DRAW | (vertex count << 24) \| (1 if indexed) | vertex count >> 8 |
| UNKNOWN2 | 0 | 0x60000000 |
| CONTINUE (decoders only) | GPU VA of the next command | top byte 0xF0 (unverified for the GP lists) |

Per draw, Mesa emits: [SEMAPHORE_BEGIN_1, SEMAPHORE_BEGIN_2 for non-indexed draws only], UNIFORMS_ADDRESS, SHADER_ADDRESS, SHADER_INFO,
VARYING_ATTRIBUTE_COUNT, UNKNOWN1, ATTRIBUTES_ADDRESS, VARYINGS_ADDRESS, DRAW, UNKNOWN2, SEMAPHORE_END. The list ends where
`VSCL_END_ADDR` says; there is no end command.

Field notes:

- *prefetch* is the index of the last instruction that loads an attribute (`register0_attribute` set), 0 if none.
- The vertex count is up to 65535 per DRAW (16 bits split 8/8 across the words); larger draws are split. For indexed draws the count is
  max_index - min_index + 1 and attributes are offset so that min_index is vertex 0.
- The number of varyings counts gl_Position and gl_PointSize descriptors.

### 10.4 PLBU command list

Also 64-bit commands. Commands with *w1* = 0x100001*xx* set a single state value in *w0*.

| Command | w0 | w1 |
|---------|----|----|
| BLOCK_STEP | (shift_min << 28) \| (shift_h << 16) \| shift_w | 0x1000010C |
| TILED_DIMENSIONS | ((tiles_w - 1) << 24) \| ((tiles_h - 1) << 8) | 0x10000109 |
| BLOCK_STRIDE | block_w & 0xFF | 0x30000000 |
| ARRAY_ADDRESS | GPU VA of the PLB pointer array | 0x28000000 \| (block_w x block_h - 1) \| 1 (see note below) |
| VIEWPORT_BOTTOM / TOP / LEFT / RIGHT | float, pixels | 0x10000105 / 0x10000106 / 0x10000107 / 0x10000108 |
| ARRAYS_SEMAPHORE_BEGIN | 0x00010002 | 0x60000000 |
| ARRAYS_SEMAPHORE_END | 0x00010001 | 0x60000000 |
| PRIMITIVE_SETUP | see below | 0x1000010B |
| UNKNOWN2 | 0x00000200 | 0x1000010B |
| RSW_VERTEX_ARRAY | GPU VA of the RSW | 0x80000000 \| (GPU VA of the transformed positions >> 4) |
| SCISSORS | (minx << 30) \| ((maxy - 1) << 15) \| miny | 0x70000000 \| ((maxx - 1) << 13) \| (minx >> 2) |
| UNKNOWN1 | 0 | 0x1000010A |
| LOW_PRIM_SIZE | float: point size or line width when not from the shader | 0x1000010D |
| DEPTH_RANGE_NEAR / FAR | float | 0x1000010E / 0x1000010F |
| INDEXED_DEST | GPU VA of the transformed positions | 0x10000100 |
| INDICES | GPU VA of the first index | 0x10000101 |
| INDEXED_PT_SIZE | GPU VA of the per-vertex point sizes | 0x10000102 |
| DRAW_ARRAYS | (count << 24) \| first | ((mode & 0x1F) << 16) \| (count >> 8) |
| DRAW_ELEMENTS | (count << 24) \| first (min index) | 0x00200000 \| ((mode & 0x1F) << 16) \| (count >> 8) |
| CONTINUE | GPU VA of the next command | top nibble 0xF |
| END | 0 | 0x50000000 |

Decoding: *w1* & 0xFFE00000 == 0 is DRAW_ARRAYS and == 0x00200000 is DRAW_ELEMENTS; *w1* & 0xFF000FFF identifies the 0x100001*xx* state
commands; top byte 0x28 is ARRAY_ADDRESS; otherwise the top nibble (0x3 BLOCK_STRIDE, 0x6 semaphore, 0x7 SCISSORS, 0x8
RSW_VERTEX_ARRAY, 0xF CONTINUE) or the exact value 0x50000000 (END).

PRIMITIVE_SETUP *w0* = 0x2200 | (0x1000 if forced primitive size) | cull bits | (index size in bytes << 9):

- Bit 12 (0x1000), "force point size": the point size or line width comes from the LOW_PRIM_SIZE command, not from the per-vertex
  array. Mesa sets it for points when the vertex shader does not write gl_PointSize, and for all line modes.
- Bits 17 (0x20000) and 18 (0x40000): cull. Mesa culls the front face with 0x40000 when front = counter-clockwise, else 0x20000; the
  back face with the opposite bit.
- Index size in bytes (0, 1, 2 or 4) shifted left by 9 and ORed in. Bit 9 is already part of the 0x2200 base, so 1-byte indices do
  not change the value, 2-byte indices set bit 10 and 4-byte indices bit 11 (Mesa's encoding; unverified what the hardware decodes).

Mode (5 bits): 0 points, 1 lines, 2 line loop, 3 line strip, 4 triangles, 5 triangle strip, 6 triangle fan. Mesa's reload and clear
draws use 0xF with three indices (a screen-aligned rectangle from three vertices; unverified semantics).

Viewport: left = translate_x - |scale_x|, right = translate_x + |scale_x|, bottom = translate_y - |scale_y|, top = translate_y +
|scale_y|. Depth range near/far are 0 and 1 when depth clipping is disabled.

Lines: when the primitive is a line list (mode 1) and the line width is not 1.0, Mesa widens the viewport sent with the VIEWPORT
commands by half the line width on every side (left - w/2, right + w/2, bottom - w/2, top + w/2), presumably so that wide lines
touching the viewport edge are not culled (unverified reason).

ARRAY_ADDRESS *w1*: Mesa's decoder reads the block count as (*w1* bits 23:0) + 1. Mesa always ORs 1 into the value it writes, so an
even block count is written as itself rather than count - 1; the effect of this is unverified (the PLB pointer array always has
*max_blocks* entries, so an over-count of one stays in bounds whenever block_w x block_h < *max_blocks*).

Scissor rectangle fields (bit ranges as Mesa's decoder reads them): minx bits 1:0 in *w0* bits 31:30 and minx bits 14:2 in *w1* bits
12:0; maxx - 1 in *w1* bits 27:13; miny in *w0* bits 13:0; maxy - 1 in *w0* bits 29:15. Mesa clips the scissor to the viewport and the
framebuffer first, and skips the draw entirely when the clipped rectangle is empty (minx = maxx or miny = maxy).

Per job, Mesa's PLBU list starts with UNKNOWN2, BLOCK_STEP, TILED_DIMENSIONS, BLOCK_STRIDE, ARRAY_ADDRESS, then any reload draws
(section 11.10), then per draw: VIEWPORT_LEFT, RIGHT, BOTTOM, TOP; [ARRAYS_SEMAPHORE_BEGIN for non-indexed draws]; PRIMITIVE_SETUP;
RSW_VERTEX_ARRAY; SCISSORS; UNKNOWN1; DEPTH_RANGE_NEAR; DEPTH_RANGE_FAR; [LOW_PRIM_SIZE for points without per-vertex size and for
lines]; then for indexed draws INDEXED_DEST, [INDEXED_PT_SIZE], INDICES (address of index *start*), else DRAW_ARRAYS;
ARRAYS_SEMAPHORE_END; [DRAW_ELEMENTS(mode, min_index, count) for indexed draws]. The list ends with END.

The VS and PLBU semaphores order the two front ends: for non-indexed draws the PLBU must not read positions before the VS has written
them (unverified exact semantics; follow the sequence above). Indexed draws use the INDEXED_DEST path instead.

### 10.5 Tiling, the PLB and the tile heap

Frame geometry (computed per job):

1. tiles_w = ceil(width / 16), tiles_h = ceil(height / 16).
2. block_w = tiles_w, block_h = tiles_h, shift_w = shift_h = 0.
3. While block_w x block_h > *max_blocks*, or block_w > 255, or block_h > 255: if width >= height or block_w > 255, block_w =
   ceil(block_w / 2) and shift_w += 1; otherwise block_h = ceil(block_h / 2) and shift_h += 1. (A block covers 2^shift_w x 2^shift_h
   tiles.)
4. shift_min = min(shift_w, shift_h, 2).

*max_blocks* per chip: Mali-400 512; Mali-450 4096; Allwinner H5 (Mali-450) 2048 (Mesa allows an override).

Buffers:

- PLB: *max_blocks* x 512 bytes; block *j* (row-major, block_w per row) starts at PLB + 512 x *j*.
- PLB pointer array ("gp stream"): *max_blocks* 32-bit words, word *j* = PLB VA + 512 x *j*. Its address goes in ARRAY_ADDRESS.
- Tile heap: overflow space for polygon lists, 16 MiB growable (heap buffer) or 1 MiB fixed in Mesa.

Mesa rotates two (configurable 1-4) PLB / tile-heap sets so the next frame's GP job can run while the PP job reads the previous PLB.

Tile-heap growth: when the GP raises PLBU_OUT_OF_MEM (only that error bit):

1. Flush the GP's L2 cache and send ZAP_CACHE to the GPMMU.
2. Compute the size of the range that ran out (`PLBU_ALLOC_END_ADDR` - `PLBU_ALLOC_START_ADDR` as last programmed). If it equals the
   current backed heap size, grow the heap: back more pages (Linux doubles the backed size, starting from 8 pages = 32 KiB, up to the
   buffer size) and map them; if the buffer is already fully backed, fail the job.
3. `INT_MASK` = `MASK_USED`.
4. `PLBU_ALLOC_START_ADDR` = the previous end; `PLBU_ALLOC_END_ADDR` = the new start + the (new) backed heap size. This is what Linux
   writes; the new range can extend past the backed part of the buffer, so a later fault there is possible (unverified whether the
   PLBU uses the whole range).
5. `CMD` = UPDATE_PLBU_ALLOC; the PLBU resumes.

### 10.6 PP job start

A PP job is the 23 frame words, 3 x 12 WB words, and per PP a tile-list address and a fragment-stack address.

Mali-400 (each PP separately):

1. For PP *i*: frame word 0 (FRAME) = tile stream address of PP *i*; frame word 12 (STACK) = stack address of PP *i*.
2. Wait for that PP's soft reset.
3. Write the 23 frame words to PP 0x0000-0x0058 and the three WB blocks to 0x0100, 0x0200, 0x0300.
4. `CTRL` = START_RENDERING (bit 6).

The job is done when every PP has signalled END_OF_FRAME (or an error).

Mali-450 (through the broadcast unit):

1. With the DLBU: `DLBU PP_ENABLE_MASK` = mask of the PPs used; frame word 0 = 0xFFF00000 (the DLBU page); DLBU `TLLIST_VBASEADDR`,
   `FB_DIM`, `TLLIST_CONF`, `START_TILE_POS` = the four DLBU words of the job. Without it: `DLBU PP_ENABLE_MASK` = 0.
2. BCAST `BROADCAST_MASK` = (current value & 0xFFFF0000) | mask of the PPs used.
3. Wait for the soft reset of every PP.
4. Write frame and WB words to the PP broadcast region (0x16000 + offset).
5. For each PP *i*, write directly to that PP: STACK (frame word 12) = its stack address, and without the DLBU FRAME (word 0) = its tile
   stream address.
6. `CTRL` = START_RENDERING through the PP broadcast region.

Mali-450 completion: on the merged interrupt (not ours when no PP job is running), for each PP of the job not yet done read `STATUS`
first, then `INT_STATUS` (in this order, so a change between the reads is not lost). If `INT_STATUS` is non-zero, handle it like a
Mali-400 PP interrupt and mark the PP done; if it is zero and RENDERING_ACTIVE is set, leave the PP for a later interrupt; if it is
zero and the PP is idle, mark it done. The job ends when all its PPs are done.

Mesa uses the DLBU on Mali-450 whenever the whole frame is rendered (no damage region, damage rectangle = full frame); otherwise it
builds per-PP tile streams as on Mali-400.

### 10.7 PP tile streams (the PLBU array)

Each PP gets a list of 16-byte entries, one per tile it must render:

| Word | Value |
|------|-------|
| 0 | 0 |
| 1 | 0xB8000000 \| tile_x \| (tile_y << 8) |
| 2 | 0xE0000002 \| ((block_va >> 3) & ~0xE0000003) |
| 3 | 0xB0000000 |

block_va = PLB VA + ((tile_y >> shift_h) x block_w + (tile_x >> shift_w)) x 512. The list ends with {0, 0xBC000000, 0, 0}. Tiles are
assigned to PPs round-robin in Hilbert-curve order (standard Hilbert d-to-(x, y) mapping over a square of side 2^ceil(log2(max(tiles_w,
tiles_h))), skipping points outside the frame), so each PP gets nearby tiles. Stream *i* starts at offset off[*i*]: off[0] = 0, and
off[*i*+1] = align(off[*i*] + (tiles_w x tiles_h / num_pp) x 16 + 16 + (16 if *i* < remainder), 0x20), where remainder =
(tiles_w x tiles_h) mod num_pp.

The opcodes B8 (set tile position), E0 (call polygon list at address), B0 (end of tile) and BC (end of list) are inferred from these
values (unverified; no list of PP list opcodes exists in the sources).

### 10.8 Synchronisation

There are no GPU-side fences or semaphores between jobs: the driver orders jobs (GP job of a frame before its PP job) and signals
completion from the interrupt handler. Inside a GP job the VS and PLBU semaphore commands order the two front ends.

## 11. Rendering and compute state

### 11.1 Attribute and varying descriptors

Attribute descriptor (8 bytes, one per vertex attribute, array addressed by ATTRIBUTES_ADDRESS):

| Word | Bits | Meaning |
|------|------|---------|
| 0 | 31:0 | GPU VA of the attribute of the first vertex (buffer + offset + first x stride) |
| 1 | 31:11 | stride in bytes |
| 1 | 10:2 | type (table below) |
| 1 | 1:0 | components - 1 |

Types: 0 float32, 1 int32, 2 uint32, 3 float16, 4 int16, 5 uint16, 6 int8, 7 uint8, 8 int8 normalized, 9 uint8 normalized, 0xA int16
normalized, 0xB uint16 normalized, 0xD int32 normalized, 0xE uint32 normalized, 0x101 fixed 16.16.

Varying descriptor (8 bytes, array addressed by VARYINGS_ADDRESS); descriptor *n* receives GP shader stores to varying *n*:

| Output | Word 0 | Word 1 |
|--------|--------|--------|
| gl_Position (index 0) | GPU VA of the position array (16 bytes per vertex) | 0x8020 (stride 16 in bits 31:11; low bits Mesa's fixed value) |
| gl_PointSize | GPU VA of the point-size array (4 bytes per vertex) | 0x2021 (stride 4; low bits Mesa's fixed value) |
| other varyings | GPU VA of the varying's first element | (stride << 11) \| (components - 1) \| (0x0C if stored as float16) |

The varying word-1 low bits do not follow the attribute type table: 0x0C marks float16 storage, and the bits 0x20/0x21 used for the
position and point size are not explained by the sources (unverified).

GP output buffer layout used by Mesa, per draw of *n* vertices: positions (16 x *n* bytes) at offset 0; varyings from align(16 x *n*,
0x40), interleaved, stride = sum of varying sizes aligned to 16 (float32 vectors 16-byte aligned, float16 vectors 8-byte); point sizes
(4 x *n* bytes) after the varyings, aligned to 0x40. The PP reads varyings with the same stride (RSW word 13) and the type per varying
in RSW words 10, 11, 15.

### 11.2 GP uniform buffer

One buffer addressed by UNIFORMS_ADDRESS, in vec4 slots: the application uniforms first, then two vec4 holding the viewport scale and
translate (each x, y, z, 0), then the compiler's literal constants. The shader computes screen-space position itself: it writes
gl_Position = (x/w x scale_x + translate_x, y/w x scale_y + translate_y, z/w x scale_z + translate_z, 1/w); the GP has no fixed-function
viewport stage.

### 11.3 GP instruction set

The GP runs one 128-bit instruction per cycle; a program is an array of instructions (maximum 512). The exact bit positions of all 39
fields and the opcode tables are in [MaliUtgard.ShaderIsa.md](MaliUtgard.ShaderIsa.md#gp-vertex-shader-instruction-128-bits).

Units in one instruction:

| Unit | Operation | Sources |
|------|-----------|---------|
| 2 x multiplier (mul0, mul1) | `mul_op` shared: 0 mul (src0 x src1), 1 complex1, 3 complex2, 4 select | two each, `mul0_neg`/`mul1_neg` negate the result |
| 2 x accumulator (acc0, acc1) | `acc_op` shared: 0 add, 1 floor, 2 sign, 4 ge (1.0/0.0), 5 lt, 6 min, 7 max | two each, each with its own negate bit |
| complex | `complex_op`: 2 exp2, 3 log2, 4 rsqrt, 5 rcp, 9 pass, 12 set temp-store address, 13-15 set load address register 0-2 | one (`complex_src`) |
| pass | `pass_op`: 2 pass, 4 preexp2, 5 postlog2, 6 clamp | one (`pass_src`) |
| register load 0 | 4 components of attribute `register0_addr` (if `register0_attribute`) or register `register0_addr` | |
| register load 1 | 4 components of register `register1_addr` | |
| memory load | 4 components of uniform vec4 `load_addr` (+ address register per `load_offset`: 1-3 = address register 0-2, 7 none) | |
| 2 x store unit | store0 writes x, y; store1 writes z, w; each component selects one unit's result (`store_src`: 0 acc0, 1 acc1, 2 mul0, 3 mul1, 4 pass, 6 complex, 7 none) into register, varying (`storeN_varying`) or temporary memory (`storeN_temporary`) at `storeN_addr` | |

Source operand codes (5 bits): 0-3 register-load-0 x, y, z, w (attribute or register); 4-7 register-load-1 x-w; 12-15 memory load
x-w; 16-20 previous instruction's acc0, acc1, mul0, mul1, pass results; 22 is the constant 0 when used as an accumulator src1 and 1
when used as a multiplier src1 (`ident`), and the previous instruction's complex result elsewhere; 23-27 results from two instructions
ago (pass, acc0, acc1, mul0, mul1); 28-31 the previous instruction's register-load-0 x-w. 8-11 are unknown and 21 is unused.

Rules (from Mesa's scheduler):

- Results are only available through the pipeline sources for one (complex) or two (all others) instructions; anything needed later
  must be stored to a register and loaded again.
- Load lifetimes: a uniform/temporary (memory) load and a register-load-1 value can only be consumed by the instruction that loads them;
  a register-load-0 or attribute load can also be consumed by the next instruction through sources 28-31. A store unit can only store
  an ALU result (acc, mul, pass, complex), never a load directly, so a loaded value that must be stored is first moved through an ALU.
- After a complex op 13-15 sets a load address register, a memory load that uses it (`load_offset` 1-3) must be at least four
  instructions later.
- Source 22 means `ident` only in the src1 position of a multiplier (1.0) or accumulator (0.0). When the previous complex result is
  needed as a multiplier src1, swap the two multiplier sources (multiplication is commutative) so that it goes in src0.
- Empty units: a unit with nothing to do gets source 21 (unused) in its source fields; an unused store component gets `store_src` 7;
  an unused memory load gets `load_offset` 7; an unused pass unit gets `pass_op` 2 with `pass_src` 21; an unused complex unit gets
  `complex_src` 21 (`complex_op` 0). All other fields are 0. A mov on the accumulator is encoded as add with src1 = 22 and the src1
  negate bit set.
- A register store is visible to register loads three instructions later; a temporary store to loads four instructions later. Do not
  store registers in the last two instructions of a block.
- 16 vec4 registers ($0-$15). One register-load-0 vec4 and one register-load-1 vec4 per instruction.
- mov = multiply by `ident` (1), or add `ident` (0) on an accumulator. Missing operations: eq = min(ge(a,b), ge(b,a)), ne =
  max(lt(a,b), lt(b,a)), abs = max(a, -a), not = 1 - a. select: result = mul0_src1 (condition) ? mul1_src0 : mul0_src0.
- Transcendental sequence for exp2, log2, rsqrt, rcp: instruction N runs the complex op on x and complex2 on mul0 with both sources = x;
  instruction N+1 runs complex1 on mul0 with src0 = complex result, src1 = complex2 result, and mul1 src0 = x, mul1 src1 = the
  previous mul1 result. exp2 needs preexp2 on the pass unit before, log2 needs postlog2 after. The complex1 result takes two cycles and
  cannot be stored directly; move it first.
- Clamp: pass_op 6 clamps to bounds taken from the memory load's x (low) and y (high).
- Branch: `branch` = 1, `unknown_1` = 13, target instruction = `branch_target` (8 bits) with `branch_target_lo` set when the target is
  below 256 (9-bit target space; unverified bit meaning); the branch is taken when the pass unit result of the same instruction is true.
  An unconditional branch passes the constant 1.0.
- Temporary store: `storeN_temporary` = 1 and `unknown_1` = 12; the address comes from the complex unit's temp-store-address op.
  Mesa never emits temporaries; their addressing is unverified.

The vertex program size in SHADER_ADDRESS/SHADER_INFO is in bytes and 16-byte instructions respectively. The offline compiler container
(MBS1: chunks of 4-byte tag + 32-bit size; CVER for vertex, CFRA for fragment, code in DBIN) only matters for importing blob binaries.

### 11.4 PP instruction set

PP instructions are variable length. Each begins with a 32-bit control word:

| Bits | Field | Meaning |
|------|-------|---------|
| 4:0 | count | instruction length in 32-bit words, control word included |
| 5 | stop | last instruction of the program |
| 6 | sync | wait for outstanding texture/derivative results (set on texture loads and dFdx/dFdy) |
| 18:7 | fields | which fields follow (bit per field, below) |
| 24:19 | next_count | length of the next instruction (0 for the last) |
| 25 | prefetch | set when next_count is valid |
| 31:26 | unknown | 0 |

Fields, in packing order and their encoded size in bits: 0 varying (34), 1 sampler (62), 2 uniform (41), 3 vec4 multiplier (43), 4
scalar multiplier (30), 5 vec4 adder (44), 6 scalar adder (31), 7 combiner (30), 8 temporary write / framebuffer read (41), 9 branch
(73), 10 vector constant 0 (64), 11 vector constant 1 (64). The present fields are packed bit-contiguously after the control word and
padded with zeros to a whole word: count = ceil(field bits / 32) + 1. Each constant is four float16 values. The RSW gives the length of
the first instruction (control word & 0x1F).

Registers: 4-bit vector operands select $0-$11 (vec4 float16-or-float32 registers; Mesa uses only $0-$5), 12 constant 0, 13 constant 1,
14 the texture (sampler) result, 15 the uniform/temporary load result (as a destination of the varying field, 15 means the discard
pipeline register). Scalar operands are 6 bits: register x 4 + component, with the same special registers. Swizzles are 2 bits per
component; write masks 4 bits. The vec4 and scalar multiplier results feed the corresponding adder through `mul_in`.

Opcodes:

- vec4/scalar multiplier: 0 multiply, 8 not, 9 and, 10 or, 11 xor, 12 ne, 13 gt, 14 ge, 15 eq, 16 min, 17 max, 31 mov
  (Mesa writes the operand to arg0, while its header names arg1 as the result; unverified which the hardware uses). Opcodes 1-7 are
  also multiplies with a power-of-two scale: Mesa's encoder maps a signed shift of -3..+3 to the opcode as shift (1-3) or shift + 8
  (5-7), and its disassembler prints them as arg0 shifted left by the opcode value. Mesa never emits a non-zero shift, so whether the
  scale applies to arg0 or to the product, and whether 5-7 mean right shifts, is unverified. Opcode 4 is unused.
- vec4/scalar adder: 0 add, 4 fract, 8 ne, 9 gt, 10 ge, 11 eq, 12 floor, 13 ceil, 14 min, 15 max, 16 sum3 (vec4 only), 17 sum4 (vec4
  only), 20 dFdx, 21 dFdy, 23 select (multiplier result ? arg0 : arg1), 31 mov. Mesa writes the mov operand into arg0 for both adders
  (the scalar-adder header names arg1 as the mov operand; unverified which the hardware uses when the two differ). The scalar adder's
  add takes the same shift encoding in opcodes 1-3/5-7 as the multiplier (Mesa encodes it the same way, always with shift 0).
- combiner (scalar): 0 rcp, 1 mov, 2 sqrt, 3 rsqrt, 4 exp2, 5 log2, 6 sin, 7 cos, 8 atan, 9 atan2; with `dest_vec` = `src_vec` = 1 it
  is a scalar x vec4 multiply; `dest_vec` = 0, `src_vec` = 1 is the second step of atan2.
- output modifiers: 0 none, 1 clamp to [0, 1], 2 clamp to [0, inf), 3 round.

Loads:

- varying field, immediate form (as Mesa encodes it): `alignment` = 0 scalar, 1 vec2, 2 vec4, 3 vec3; `index` = the varying's
  component index (4 x varying + component) shifted right by `alignment` (by 2 for vec3), i.e. in units of the loaded size; `dest` =
  destination register, `mask` = write mask already shifted to the destination component; `offset_vector`/`offset_scalar` = a scalar
  register added to the index (`offset_vector` = 0xF when there is none). `source_type` and `perspective`:
  - `source_type` 0: a varying; `perspective` 0 = none, 2 = divide by z, 3 = divide by w (texture coordinates).
  - `source_type` 2, `perspective` 3: gl_FragCoord.
  - `source_type` 2 with the coordinate perspective: cube-map coordinates from a varying (unverified how this is told apart from
    gl_FragCoord when the perspective is 3).
  - `source_type` 3, `perspective` 0: gl_PointCoord; `source_type` 3, `perspective` 1: gl_FrontFacing.
- varying field, register form: `source_type` 1 = texture coordinates taken from register `source` (with `swizzle`, `negate`,
  `absolute`, `normalize`) and `perspective` 0/2/3 as above; `source_type` 2 with `perspective` 1 = cube-map coordinates from a
  register.
- sampler field: sample texture `index` (+ `index_offset` register if `offset_en`; Mesa always writes `offset_en` = 0), type 0 =
  generic (2D, 3D, rectangle, external), 0x1F = cube. `lod_bias_en` = 1 adds a LOD bias read from the scalar register whose 6-bit
  index (register x 4 + component) is in `lod_bias`; `explicit_lod` = 1 makes that value an explicit LOD. `unknown_2` must be 0x39001.
  The result appears in register 14 in a later instruction after a `sync`.
- uniform field: `source` 0 = uniform, 3 = temporary (the fragment stack); `alignment` = 2 (Mesa always loads whole vec4s); `index` in
  vec4 units; `offset_en` = 1 adds scalar register `offset_reg` to the index. The result is register 15.
- temporary write field: stores a register to the temporary area (spill slots, addressed with negative indices from the stack
  pointer). The same field with `unknown` = 7 is a framebuffer read (`source` 0 depth, 1 colour) into a register.

Branch field: two scalar sources (6-bit scalar register indices), condition bits lt/eq/gt (all three set with both sources 0 =
unconditional), a signed 27-bit target in 32-bit words relative to the start of the current instruction, and a 5-bit `next_count`
= length in words of the instruction at the target (it plays the role of the control word's `next_count` when the branch is taken).
Discard is the branch field with the first 64 bits = 0x00000000007F0003 (word 0 = 0x007F0003, word 1 = 0) and
the last 9 bits 0.

Program end: the colour output must be in a register at the `stop` instruction; the RSW names that register (section 11.5). Mesa
places the output's producing instruction last and sets `stop` there, or adds a final mov.

### 11.5 Render state word (RSW)

The RSW is 64 bytes (16 words), referenced by the PLBU's RSW_VERTEX_ARRAY per draw; full layout in
[MaliUtgard.Descriptors.md](MaliUtgard.Descriptors.md#render-state). Summary:

| Word | Contents |
|------|----------|
| 0, 1 | blend constant colour (B, G in word 0 bits 7:0 and 23:16; R, A in word 1), unorm8 |
| 2 | blend equation: bits 2:0 colour function, 5:3 alpha function (0 subtract, 1 reverse subtract, 2 add, 3 logic op, 4 min, 5 max); 10:6 colour source factor (or logic op), 15:11 colour destination factor, 19:16 alpha source factor, 23:20 alpha destination factor; 27:24 unknown (Mesa 0xC for draws, 0 for blits); 31:28 colour write mask |
| 3 | bit 0 depth test, 3:1 depth function, 4 near clip off, 5 far clip off, 9:6 register holding shader depth, 10 shader writes depth and stencil, 11 shader writes depth, 12 shader writes stencil, 23:16 polygon offset factor x 4 (s8), 31:24 units x 2 (s8) |
| 4 | depth range: 15:0 near, 31:16 far (unorm16) |
| 5, 6 | stencil front, back: 2:0 function, 5:3 fail op, 8:6 depth-fail op, 11:9 pass op, 23:16 reference, 31:24 mask |
| 7 | 7:0 front write mask, 15:8 back write mask, 23:16 alpha reference (unorm8) |
| 8 | 2:0 alpha test function, 6:3 multisample (0xD for 4x), 7 alpha to coverage, 8 alpha to one, 11:10 draw mode (0 points, 1 lines, 2 triangles), 15:12 sample mask, then 4-bit colour output registers 0-3 at 19:16, 23:20, 27:24, 31:28 |
| 9 | 4:0 length of the first shader instruction, 31:5 shader address >> 5 |
| 10, 11, 15 | varying types (3 bits each, varyings 0-11, split across words) |
| 11 | 3:0 uniform count code, 31:4 uniform-pointer address >> 4 |
| 12 | 31:4 texture list address >> 4 |
| 13 | 4:0 varying stride >> 3, 5 has samplers, 7 has uniforms, 9 early Z, 12 pixel kill, 27:14 sampler count, 31:28 colour output register 1 |
| 14 | 12 front face is counter-clockwise, 13 dithering, 16 uniform flag (Mesa sets it with uniforms) |
| 15 | bit 0 high bit of varying type 10, 3:1 type 11, 31:4 varying address >> 4 |

Encodings:

- Compare functions: 0 never, 1 less, 2 equal, 3 less-or-equal, 4 greater, 5 not-equal, 6 greater-or-equal, 7 always.
- Stencil operations: 0 keep, 1 replace, 2 zero, 3 invert, 4 increment-wrap, 5 decrement-wrap, 6 increment-saturate, 7
  decrement-saturate.
- Blend factors (5 bits colour): bits 2:0 select (0 source colour, 1 destination colour, 2 constant colour, 3 zero, 4 source-alpha
  saturate, 5 second source colour), bit 3 inverts (one-minus), bit 4 uses the alpha channel of that operand. ZERO = 3, ONE = 0xB.
  Alpha factors are 4 bits (bit 4 implied). MIN and MAX require source = ONE and destination = ZERO.
- Varying types: 0 vec4 fp32, 1 vec2 fp32, 2 vec4 fp16, 3 vec2 fp16, 4 vec2 snorm16, 5 vec2 unorm16, 6 vec3 lowp, 7 vec4 unorm8.
- Uniform count code: Mesa computes it from the size *s* in bytes of the fp16 uniform block (2 bytes per float): 0 if *s* < 8;
  otherwise *c* = floor(log2(*s* / 8)), plus 1 if any of the low *c* + 3 bits of *s* are set, clamped to 0xF. The result is the
  smallest *c* with *s* <= 8 x 2^*c*, so the code reads as log2 of the block size in 8-byte units, rounded up (meaning unverified).
- Uniforms: the PP reads float16 uniforms. Word 11's address points to a 4-byte array holding the GPU VA of the uniform block.
- Early Z and pixel kill must be off when the shader discards, writes depth, uses alpha test or alpha to coverage; pixel kill must also be
  off with blending, logic op or a partial colour mask.

How Mesa fills the RSW for a normal draw (the values a driver needs when it has no better information):

- Word 3 bit 0 ("depth test") is set only when depth testing is enabled *and* depth writes are enabled; the compare function is the
  application's when depth testing is enabled, otherwise ALWAYS. So bit 0 behaves as a depth-write enable and the function alone
  does the testing (inferred from Mesa's use; unverified). When the shader writes gl_FragDepth: bit 0 = 1, bit 11 = 1, bits 9:6 = the
  register holding the depth.
- Word 3 bit 4 (near clip off) is set when near depth clipping is disabled or the near depth is 0.0; bit 5 (far clip off) when far
  clipping is disabled or the far depth is 1.0. Word 4 holds the depth range (near/far, unorm16) that the PLBU DEPTH_RANGE commands
  also carry. Polygon offset: factor x 4 and units x 2, each clamped to -128..127 and stored as two's complement bytes.
- Blending disabled: colour and alpha function ADD, source factor ONE, destination factor ZERO. Logic op enabled: both functions 3
  (logic op) and the logic-op code in the colour-source-factor and alpha-source-factor positions. An alpha factor of
  SRC_ALPHA_SATURATE is replaced by ONE. MIN and MAX compute op(src x S + dst x D, dst), so they need S = ONE, D = ZERO.
- Word 2 bits 27:24 = 0xC for draws, 0 for the reload draw; bits 31:28 = colour write mask (bit 0 R .. bit 3 A).
- Stencil disabled: function ALWAYS, mask 0xFF, write mask 0xFF. A disabled back face copies the front-face word and write mask.
- Alpha test disabled: function ALWAYS. Draw mode: points 0, any line mode 1, any triangle mode 2. MSAA field = 0xD whenever the
  framebuffer has samples. Sample mask = the application's.
- The colour output register goes in all four 4-bit fields of word 8; the second (dual-source) colour register in word 13 bits 31:28.
- Varying types: only the non-position, non-point-size outputs are listed, in order; Mesa uses vec4/vec2 fp32 (types 0/1) for 32-bit
  varyings and vec4/vec2 fp16 (types 2/3) for 16-bit ones, choosing vec2 when the varying has at most two components.

### 11.6 Texture descriptors

A texture list is an array of 32-bit descriptor pointers (64 bytes reserved) followed by 64-byte descriptors; RSW word 12 points at the
array. Layout in [MaliUtgard.Descriptors.md](MaliUtgard.Descriptors.md#texture-descriptor). Main fields: format (6 bits), reverse
component order, swap R/B, range (unorm, snorm-half, snorm, inverted unorm), stride (linear only, with `has stride`), unnormalised
coordinates, cube, dimension (1D/2D/3D), min/max LOD (u4.4), LOD bias (s5.4), log2 maximum anisotropy, mip filter (0 nearest, 3
linear), min/mag nearest, wrap S/T/R (0 repeat, 1 clamp-to-edge, 2 clamp, 3 border, 4 mirror repeat, 5 mirror clamp-to-edge, 6 mirror
clamp, 7 mirror border), width/height/depth (13 bits each), border colour (unorm16 x 4), layout (0 linear, 3 tiled), and eleven mip
addresses (26 bits each, address >> 6) that run across word boundaries.

Texel formats: 0x09 L8, 0x0A A8, 0x0B I8, 0x0E BGR565, 0x0F BGRA5551, 0x10 BGRA4444, 0x11 L8A8, 0x12 L16, 0x13 A16, 0x14 I16, 0x15
RGB888, 0x16 RGBA8888, 0x17 RGBX8888, 0x20 ETC1, 0x22 L16F, 0x23 A16F, 0x24 I16F, 0x25 L16A16F, 0x26 RGBA16F, 0x2C Z24X8, 0x2F
RGB16F, 0x32 Z24S8 for depth/stencil reload. Mesa samples RGBA8 as RGBA8888 with R/B swapped, BGRA8 as RGBA8888 unswapped, Z16 as L16,
R8 as L8 and RG8 as L8A8 with swizzles.

How Mesa fills a descriptor:

- Width, height and depth are the real size of the first level used (not size - 1).
- Dimension: 1D = 0, 2D and rectangle = 1, 3D = 2; a cube map sets `Cube Map` and dimension 2 (3D). Cube sampling in the shader uses
  sampler type 0x1F.
- Linear textures set `Has Stride` and `Stride` = the row stride in bytes of the first level used; tiled textures set layout 3.
- Mip address *i* = buffer VA + offset of level (first + *i*), for up to 11 levels; mip 0 additionally adds first_layer x layer stride
  (array/cube layer) and, for the reload of an MSAA surface, sample x `mrt_pitch`.
- Min LOD = the sampler's; max LOD = min(sampler max LOD, min LOD + number of levels - 1); with no mip filter, max LOD = min LOD.
- Border colour: four unorm16 values; for sRGB formats the R, G, B values are converted from linear to sRGB first.
- LOD bias = sampler bias + delta, where delta = +0.5 when the minification filter is nearest, but -1/16 instead when both filters are
  nearest, the mip filter field is 0 (nearest or none) and min LOD != max LOD.

Sampler quirks (Mesa): GL_CLAMP with nearest minification is programmed as clamp-to-edge (mirror clamp as mirror clamp-to-edge),
because GL_CLAMP misbehaves with nearest filtering. Maximum texture size 4096 (13 mip levels, but only 11 mip addresses fit in the
descriptor).

### 11.7 PP frame registers

The 23 frame words are written to PP offsets 0x00-0x58; layout in [MaliUtgard.Descriptors.md](MaliUtgard.Descriptors.md#pp-frame).

| Word | Contents | Mesa value |
|------|----------|------------|
| 0 | tile list address (>> 3 in bits 31:3) | per PP, or 0xFFF00000 with the DLBU |
| 1 | address of the "background" RSW (>> 6) | static RSW (section 11.10) |
| 2 | vertex address (>> 6) | 0 |
| 3 | bit 0 fp16 tile buffer, 1 early Z, 3 early-Z test 1 off, 4 early-Z test 2 off, 5 origin lower-left, 6 quad cover summation | early Z on; fp16 for float render targets |
| 4 | clear depth (24 bits, Z24 unorm) | |
| 5 | clear stencil (8 bits) | |
| 6-9 | clear colour: four identical unorm8 RGBA words, or words 6-7 = unorm16 RGBA for an fp16 tile buffer | |
| 10 | bits 13:0 bounding box right (width - 1), 19:16 bounding box left | |
| 11 | bits 13:0 bounding box bottom (height - 1) | |
| 12 | fragment stack address (>> 6) | per PP |
| 13 | bits 15:0 stack size, 31:16 initial stack pointer | both = spill slots used |
| 16 | origin X | 1 |
| 17 | origin Y (stored - 1) | 2 x height (stored 2 x height - 1) |
| 18 | subpixel specifier | 0x77 |
| 19 | tiebreak mode | 1 |
| 20 | 5:0 polygon tile amount X, 21:16 amount Y, 29:28 polygon tile size (0 1x1, 1 2x2, 2 4x4) | shift_w, shift_h, shift_min |
| 21 | 0 scale points/lines, 1 scale dither, 2 scale fragcoord, 3 scale derivatives, 8 flip sprites, 9 flip dither, 10 flip fragcoord, 11 flip derivatives, 18:16 scale factor X, 22:20 scale factor Y | bits 2, 3, 9, 10, 11 |
| 22 | 15:0 tile buffer channel layout: 4 bits each R, G, B, A (bits per channel) | 8/8/8/8, or the render target's layout |

Fragment stack: per PP, stack size x 0x400 bytes; PP *i*'s stack = base + *i* x stack size x 0x400.

### 11.8 Render-target pixel formats

| Code | Format | Used for (Mesa) | Swap R/B (WB flags bit 2) | Tile-buffer layout R/G/B/A |
|------|--------|-----------------|---------------------------|----------------------------|
| 0x00 | B5G6R5 | B5G6R5 | no | 5/6/5/8 |
| 0x01 | B5G5R5A1 | B5G5R5A1 | no | 5/6/5/8 (as Mesa programs it) |
| 0x02 | B4G4R4A4 | B4G4R4A4 | no | 4/4/4/8 |
| 0x03 | B8G8R8A8 | BGRA8/BGRX8 (and sRGB) | no | 8/8/8/8 |
| 0x03 | B8G8R8A8 | RGBA8/RGBX8 (and sRGB) | yes | 8/8/8/8 |
| 0x04 | B8 | R8, L8, I8 | yes | 8/8/8/8 |
| 0x05 | G8B8 | RG8 | yes | 0/0/0/0 (all fields zero) |
| 0x06 | B16G16R16A16 float | RGBA16F | yes | 0/0/0/0 (fp16 tile buffer) |
| 0x07 | B16 float | R16F | yes | 0/0/0/0 (fp16 tile buffer) |
| 0x08 | G16B16 float | RG16F | yes | 0/0/0/0 (fp16 tile buffer) |
| 0x0E | Z16 | depth 16 | no | - |
| 0x0F | Z24S8 | Z24S8, Z24X8 | no | - |

The tile-buffer layout (frame word 22) is taken from the colour buffer's format when the colour buffer is written; otherwise
it stays 8/8/8/8. The fp16 tile buffer (frame word 3 bit 0) is selected whenever the colour buffer format is a float format.

### 11.9 Write-back units

Each of WB0-WB2 writes the tile buffer to one surface at the end of each tile. Mesa uses WB0 for the colour buffer and the next free
unit for depth/stencil, and writes a unit only for buffers that must be stored. Registers (offset within the unit):

| Offset | Name | Value |
|--------|------|-------|
| 0x00 | type | 0 disabled, 1 depth/stencil, 2 colour |
| 0x04 | address | GPU VA of the level/layer |
| 0x08 | pixel format | section 11.8 |
| 0x0C | downsample factor | 0 (unverified) |
| 0x10 | pixel layout | 0 linear, 2 16x16 u-interleaved tiled |
| 0x14 | pitch | linear: stride / 8; tiled: frame width in tiles |
| 0x18 | flags | bit 2 swap R/B |
| 0x1C | MRT bits | MSAA: mask of samples written (0xF for 4x) |
| 0x20 | MRT pitch | MSAA: bytes between per-sample copies |
| 0x24-0x2C | unused | 0 |

### 11.10 Clears and tile-buffer reload

The PP clears the tile buffer to the frame's clear values at the start of every tile, so a clear costs nothing. To keep old contents,
the tile buffer is reloaded by drawing the old surface as a texture first:

- Static PP buffer (4 KiB, uncached, created once): 0x000 background RSW (all zero except word 8 = 0x0000F008, word 9 = address of the
  clear program, word 13 = 0x100); 0x040 clear program (words 0x00020425, 0x0000000C, 0x01E007CF, 0xB0000000, 0x000005F5, 0, 0, 0);
  0x080 reload program (0x000005E6, 0xF1003C20, 0, 0x39001000, 0x00000E4E, 0x000007CF, 0, 0: load varying 0 as vec2, sample texture
  0, move the texture result to $0, sync, stop); 0x0C0 three index bytes 0, 1, 2; 0x100 three positions (4096, 0, 1, 1), (0, 0, 1, 1),
  (0, 4096, 1, 1).
- Reload draw (per buffer to reload, emitted at the head of the PLBU list): an RSW using the reload program, one sampler, varying 0 type
  vec2 fp32 with stride 8, blend ONE/ZERO, depth and stencil functions always; positions (x+w, y), (x, y), (x, y+h); texture
  coordinates matching; a texture descriptor with unnormalised coordinates, 2D, nearest filtering, clamp-to-edge. For depth/stencil:
  colour mask 0, "shader writes depth and stencil" (not for Z16), depth test with depth write, stencil replace for all three ops with
  write masks 0xFF, texel format Z24S8_RLD. PLBU commands: VIEWPORT (full frame), RSW_VERTEX_ARRAY, [SCISSORS], UNKNOWN2, UNKNOWN1,
  INDICES = static buffer + 0xC0, INDEXED_DEST = the positions, DRAW_ELEMENTS(mode 0xF, first 0, count 3).
- MSAA reload: one draw per sample with RSW sample mask 1 << sample.

### 11.11 Limits (as exposed by Mesa)

Vertex shader constants 304 vec4; fragment uniforms 2048 vec4; 13 varyings including gl_Position; 16 samplers; maximum point size and
line width 100; anisotropy 16; LOD bias 15; texture size 4096; MSAA 4x; at most 2500 draws per job (Mesa limit).

## 12. Display

Not applicable: Utgard is a render-only GPU. Scan-out is done by the SoC's display controller with linear buffers (or tiled buffers where
that controller supports the u-interleaved modifier).

## 13. Video and other engines

Not applicable: there are no video, copy or compute engines.

## 14. Interrupts

| Unit | Line | Status register | Clear | Handling |
|------|------|-----------------|-------|----------|
| GP | `gp` | `INT_STAT` (0x30) + `STATUS` | `INT_CLEAR` | section 10.2 |
| PP *i* (Mali-400) | `pp<i>` | `INT_STATUS` (0x102C) | `INT_CLEAR` | below |
| PPs (Mali-450) | `pp` (broadcast) | each PP's `STATUS`, `INT_STATUS` | each PP's `INT_CLEAR` | section 10.6 |
| GPMMU, PPMMU*n* | `gpmmu`, `ppmmu<n>` | `INT_STATUS` (0x20) | `INT_CLEAR` | below |
| PMU | `pmu` | `INT_RAWSTAT` | `INT_CLEAR` | polled, the line is not used |

PP handler (per PP): read `INT_STATUS`; zero = not ours. If any `MASK_ERROR` bit is set, log `STATUS`, mark the job failed and write 0 to
`INT_MASK` (it stays masked until the hard reset). Write the status to `INT_CLEAR`. Any handled interrupt (END_OF_FRAME or an error,
the only enabled sources) means this PP has finished; when the last PP of the job has finished, complete the job.

MMU handler: read `INT_STATUS`; zero = not ours. For PAGE_FAULT read `PAGE_FAULT_ADDR` and `STATUS` (bus ID bits 10:6, write bit 5) for
the log. (Linux decodes the bus ID and the write flag from the `INT_STATUS` value instead of `STATUS`; the register definitions place
those fields in `STATUS`, so reading `STATUS` is the consistent choice, unverified on hardware.) Write 0 to `INT_MASK` (no more interrupts
until the MMU is reset), write the status to `INT_CLEAR`, and fail the job running on that pipe. A faulting MMU stays stalled with
PAGE_FAULT_ACTIVE set until it is reset (section 15.3).

All lines may be shared with other devices (and with each other on some SoCs), so handlers must check their own status first.

## 15. Power, clocks, thermal, reset

### 15.1 Runtime power management

Linux suspends the GPU 200 ms after it goes idle (autosuspend) and refuses to suspend while jobs are in flight. Suspend: power down the
units in reverse order (PMU last, which powers the domains off), then regulator, reset, `core` and `bus` clocks off. Resume: section 7.

### 15.2 Frequency scaling

The `core` clock is scaled through the OPP table (voltage from regulator `mali`). Linux uses a utilisation governor (on-demand, up
threshold 30%, down differential 5%, 50 ms polling interval), with busy time measured from job start to job end.

### 15.3 Hang detection and recovery

Each job has a timeout (Linux default 10 000 ms). On timeout or fatal error:

1. Ignore the timeout if the job has in fact finished (its interrupt may be pending): wait for in-flight interrupt handlers and check the
   job state.
2. Mask the interrupts of every processor of the pipe (`INT_MASK` = 0) so a late completion cannot race the reset; on Mali-450 the
   PP side also silences the broadcast unit (write 0 to `BROADCAST_MASK` and `INTERRUPT_MASK`, section 7.7).
3. Hard reset each processor (section 7.5): the GP, or every present PP (all of them, not only those of the job).
4. Mali-450 PP side: re-initialise the BCAST (`BROADCAST_MASK` = present_pp_mask << 16, `INTERRUPT_MASK` = present_pp_mask).
5. For each MMU of the pipe in the page-fault state (`STATUS` bit 1): `INT_MASK` = 0; write 0xCAFEBABE to `DTE_ADDR`; `COMMAND` =
   HARD_RESET; busy-poll until `DTE_ADDR` reads 0; `INT_MASK` = 3; `DTE_ADDR` = the empty page directory; `COMMAND` = ENABLE_PAGING
   and busy-poll `STATUS` bit 0. On Mali-450 Linux does this for the PP MMUs only once, through the PPMMU broadcast region (it reads
   `STATUS` from the broadcast region and writes the sequence there); what a read of the broadcast `STATUS` returns is unverified, so a
   new driver should test and reset each PP MMU through its own registers.
6. Forget the pipe's current address space (the next job switches all MMUs again, section 9.3).
7. Resubmit the queued jobs; a job that hangs more than a limit (Linux parameter, default 0 resubmissions) is dropped with an error.

Linux quirk: on Mali-450 the two broadcast-unit writes of steps 2 and 4 are in fact issued with the PP broadcast unit's base (0x16000)
rather than the BCAST base (0x13000), so they land on PP frame words 0 and 1 of the selected PPs and the BCAST registers keep their
values. The intended effect, and the one to implement, is the BCAST writes described above.

The GP/PP `FORCE_HANG` command bits are not used by Linux.

### 15.4 Thermal

No on-GPU sensor; the GPU node can be a cooling device (`#cooling-cells`) that limits the OPP.

## 16. Quirks and workarounds

| Condition | Workaround |
|-----------|------------|
| All chips | Flush every L2 cache the pipe uses before each job; without it jobs read stale data and hang or fault. |
| PMU `SW_DELAY` | Must be large (Linux 0xFFFF); small values make the GPU unstable at high clocks. |
| Mali-400 PMU power-down | No completion when all domains turn off; do not wait for it. |
| Mali-400 / Mali-450 PLB size | `max_blocks` 512 on Mali-400, 4096 on Mali-450, but 2048 on the Allwinner H5 (Mali-450) (Mesa's per-SoC choice, overridable). |
| PLB block dimensions | block_w and block_h must not exceed 255 (BLOCK_STRIDE is 8 bits). |
| Wide lines | Mesa widens the PLBU viewport by half the line width for line lists (section 10.4). |
| MMU hard reset | Linux issues HARD_RESET twice; detect the end by `DTE_ADDR` reading 0. |
| GP/PP hard reset | Completion is detected by the counter-limit register accepting writes again (0xC01A0000 read back), not by a status bit. |
| PP soft reset | Wait for RENDERING_ACTIVE clear and RAWSTAT == RESET_COMPLETED exactly. |
| Origin Y | Mesa writes 2 x height and notes the correct value is related to MSAA and differed between vendor releases r4p0 and r7p0 (unverified). |
| GL_CLAMP / mirror clamp with nearest | Program clamp-to-edge variants. |
| Nearest minification | Add 0.5 to the LOD bias; but when both filters are nearest, the mip filter field is 0 and min LOD != max LOD, add -1/16 instead (section 11.6). |
| GP/PP hard reset bus stop | If the bus does not stop within 100 us Linux gives up the hard reset (section 7.5). |
| Mali-450 BCAST in recovery | Linux writes the BCAST reset/mask values to the PP broadcast base by mistake (section 15.3); write them to BCAST. |
| Mali-450 PP soft reset | After a job it is issued once through the PP broadcast region and waited for on each PP (section 7.5). |
| Imported render targets | Linear stride at least the stride of the 16-aligned width; tiled stride exactly that (Mesa's import check). |
| B5G5R5A1 tile-buffer layout | Mesa programs 5/6/5/8 like B5G6R5 (copied as is; unverified). |
| Imported buffers | Offset must be 64-byte aligned for anything sampled or rendered; linear stride a multiple of 8. |
| Mali-450 VA space | Ends at 0xFFF00000 (DLBU page above). |
| Physical addresses | 32-bit only; allocate GPU memory (and page tables) below 4 GiB. |

## 17. Kernel-to-user interface

Linux DRM driver `lima` (version 1.1.0; minor 1 added heap buffers), render-node ioctls (`DRM_COMMAND_BASE` +):

| Nr | Ioctl | Arguments |
|----|-------|-----------|
| 0x00 | GET_PARAM | param: 0 GPU_ID (1 = Mali-400, 2 = Mali-450), 1 NUM_PP, 2 GP_VERSION, 3 PP_VERSION (register values); returns u64 value |
| 0x01 | GEM_CREATE | size, flags (bit 0 HEAP: growable tile heap, initially 8 pages, cannot be mmapped/pinned); returns handle |
| 0x02 | GEM_INFO | handle; returns GPU VA (u32) and mmap offset |
| 0x03 | GEM_SUBMIT | context, pipe (0 GP, 1 PP), BO list (handle, flags READ=1/WRITE=2), frame pointer and size, flags (bit 0 EXPLICIT_FENCE: skip implicit sync), out syncobj, two in syncobjs |
| 0x04 | GEM_WAIT | handle, op (READ 1, WRITE 2), absolute timeout (ns) |
| 0x05 | CTX_CREATE | returns context ID |
| 0x06 | CTX_FREE | context ID |

Every buffer gets a GPU VA in the process address space when it is first opened (the kernel allocates the VA, not user space).

Frame layouts submitted with GEM_SUBMIT (all u32):

- GP: 6 words = the GP job registers (section 10.2).
- Mali-400 PP: frame[23], num_pp, wb[36], plbu_array_address[4], fragment_stack_address[4].
- Mali-450 PP: frame[23], num_pp, wb[36], use_dlbu, padding, then either plbu_array_address[8] or dlbu_regs[4] (TLLIST_VBASEADDR,
  FB_DIM, TLLIST_CONF, START_TILE_POS) in the same space, then fragment_stack_address[8].

Module parameters: `sched_timeout_ms` (10000), `heap_init_nr_pages` (8), `max_error_tasks` (number of failed jobs kept for dumping),
`job_hang_limit`.

Error dump (sysfs `error`, binary): header {magic 0x414D494C ("LIMA"), u16 version major 1, u16 minor 0, number of tasks, total size,
4 reserved words}; per task {pipe 0 GP / 1 PP, size, number of chunks, reserved}; chunks {type: 0 frame registers, 1 buffer (with its
GPU VA), 2 process name, 3 process ID; size; data}.

## 18. Implementation checklist

1. Probe: map the region, enable clocks/resets/regulator, initialise the PMU, detect MMUs with the DTE_ADDR test, count PPs, read and
   log the GP and PP versions. Test: versions decode to Mali-400/450 and the PP count matches the SoC.
2. L2 caches and MMUs: initialise, build an empty address space, map a test page, run a VM switch. Test: no MMU interrupt; `STATUS`
   shows paging enabled.
3. GP soft reset and an empty-ish GP job: a PLBU list with only the job head (UNKNOWN2, BLOCK_STEP, TILED_DIMENSIONS, BLOCK_STRIDE,
   ARRAY_ADDRESS) and END. Test: PLBU_END_CMD_LST interrupt, no error bits.
4. PP clear job: background RSW and clear program from section 11.10, per-PP tile streams for a small frame, one colour WB unit. Test:
   the surface is filled with the clear colour on every PP (check tile assignment by giving each PP a different frame).
5. Mali-450: the same clear through the broadcast unit, then with the DLBU.
6. First triangle: a GP shader that passes positions (with the viewport uniforms), VS and PLBU lists from sections 10.3 and 10.4, an RSW
   with a constant-colour fragment shader. Test against a reference image.
7. Textures (linear then tiled), blending, depth/stencil WB and reload, MSAA.
8. Tile-heap growth: draw many large triangles until PLBU_OUT_OF_MEM fires and verify resumption.
9. Fault and hang recovery: submit a job touching an unmapped address and a job that never ends; verify the recovery sequence of
   section 15.3 and that the next job runs.
10. Runtime PM and frequency scaling: suspend/resume while idle; verify jobs after resume.

## 19. Open gaps

- Nothing here was checked on hardware.
- Mali-200 and Mali-300: only their version IDs are known; no register differences are documented.
- BCAST `BROADCAST_MASK` bits 31:16 (Linux writes the present-PP mask there at initialisation): meaning unverified. Reads from the
  broadcast regions: unverified.
- DLBU: meaning of `START_TILE_POS` as Mesa encodes it, of bit 0 in `MASTER_TLLIST_PHYS_ADDR`, and the contents of the DLBU working page.
- PP tile-list opcodes (0xB8, 0xE0, 0xB0, 0xBC) and the polygon-list format the PLBU writes into PLB blocks and the tile heap: only the
  values Mesa emits are known.
- PLBU and VS commands named UNKNOWN1/UNKNOWN2, the semaphore command operands, PLBU primitive mode 0xF, 4-byte index encoding, and
  the exact meaning of PRIMITIVE_SETUP bit 12.
- GP: branch target encoding (`branch_target_lo`), temporary store/load addressing, source codes 8-11, `unknown_1` values other than
  12 and 13, store source 5.
- PP: registers $6-$11 (Mesa never allocates them), the precision of registers, framebuffer-read details, `unknown` fields of every
  instruction field, the uniform count code in RSW word 11, RSW word 2 bits 27:24, word 14 bit 16.
- MMU `ZAP_ONE_LINE` and `PAGE_FAULT_DONE` (Linux never resumes a faulting MMU; it resets it), L2 `CLEAR_PAGE`, GP/PP write-bound
  registers, performance-counter event numbers, `PERFMON_*` registers, GP `HANG` interrupt.
- WB `downsample_factor`, flags bits other than 2.
- The fp16 tile-buffer clear colour is packed as unorm16 by Mesa; whether the hardware reads it as float16 is unverified.
- PP multiplier/scalar-adder opcodes 1-7 (power-of-two scale): never emitted by Mesa; which operand is scaled and the sign of 5-7.
- PP mov opcodes (multipliers and scalar adder): Mesa puts the operand in arg0 while its header names arg1.
- PP varying field: how cube-map coordinates from a varying (`source_type` 2) are told apart from gl_FragCoord when perspective is 3.
- PLBU ARRAY_ADDRESS: the effect of the extra bit 0 that Mesa always sets in the block count.
- RSW word 3 bit 0: Mesa's use suggests it is a depth-write enable rather than a test enable.
- Reads of `STATUS` through the PPMMU broadcast region (Linux relies on them during recovery); and whether the MMU bus ID / write flag
  are in `STATUS` (as the register map says) or in `INT_STATUS` (as Linux decodes them).
- Why Mesa widens the viewport for wide lines.
- How a combined interrupt (`combined`, DB8500) is demultiplexed.
- Reset values of all registers.
