# NVIDIA Falcon: register reference

Companion to [Falcon.md](Falcon.md). Collected from the Linux nouveau driver (`drivers/gpu/drm/nouveau/nvkm/falcon/*.c`,
`nvkm/subdev/pmu/fuc/macros.fuc`, `nvkm/engine/sec2/*.c`, `nvkm/subdev/fsp/`) and nova-core (`drivers/gpu/nova-core/regs.rs`),
completed from three other sources that are named in the "Source" column or the section text:

- **NV**: NVIDIA's open register headers in nvidia-open-gpu-kernel-modules, `src/common/inc/swref/published/`:
  `turing/tu102/dev_falcon_v4.h`, `ampere/ga100/dev_falcon_v4.h`, `ampere/ga102/dev_falcon_v4.h`,
  `ampere/ga102/dev_falcon_second_pri.h`, `turing/tu102/dev_riscv_pri.h`, `ampere/ga102/dev_riscv_pri.h`,
  `nvswitch/lr10/dev_falcon_v4.h`, `nvswitch/ls10/dev_falcon_v4.h`, and `nvswitch/lr10/dev_soe_ip.h` (the SOE falcon of the
  NVSwitch: the fullest copy of the common falcon window); `ampere/ga100/dev_fuse.h`. The GPU headers (`tu102`, `ga100`, `ga102`)
  list only the registers RM uses; the field layouts of IMEMC bits 25..31, DMACTL bits 3..7, IRQDEST, IRQMODE, SCTL, CG2 and the
  priv-level masks come from the NVSwitch copies, which describe the same falcon core.
- **nvgpu**: NVIDIA's Tegra GPU driver, `drivers/gpu/nvgpu/include/nvgpu/hw/gv100/hw_falcon_gv100.h`, `hw_pwr_gv100.h`,
  `hw_pgsp_gv100.h`, `hw_psec_gp106.h` and the code that uses them (`gp106/sec2_gp106.c`, `gv100/gsp_gv100.c`,
  `gk20a/flcn_gk20a.c`).
- **env**: envytools, `rnndb/falcon.xml`, `rnndb/pm/pdaemon.xml` and `docs/hw/falcon/*.rst`. envytools names come from reverse
  engineering of G98..GM107 falcons; where they differ from NVIDIA's names both are given, and the drivers follow NVIDIA's.

All registers are 32 bits wide and are accessed over BAR0 at `falcon_base + offset`. Inside the falcon the same registers are its
I/O space (see [Falcon.Isa.md](Falcon.Isa.md), section 7).

## Falcon register window (offset from the falcon base)

| Offset | Name (NVIDIA) | envytools name | Access | Description | Source |
|---|---|---|---|---|---|
| 0x000 | IRQSSET | INTR_TRIGGER | W | Set (raise) interrupt bits; the host raises SWGEN0/1 this way to signal the firmware | nouveau, NV |
| 0x004 | IRQSCLR | INTR_ACK | W1C | Clear interrupt bits | nouveau, NV |
| 0x008 | IRQSTAT | INTR | R | Pending interrupt status | nouveau, NV |
| 0x00c | IRQMODE | INTR_MODE | RW | Per bit: 1 = level-triggered, 0 = edge (v3+) | NV, env |
| 0x010 | IRQMSET | INTR_EN_SET | W | Enable interrupt bits (mask set) | nouveau, NV |
| 0x014 | IRQMCLR | INTR_EN_CLR | W | Disable interrupt bits; 0xffffffff disables all | nouveau, NV |
| 0x018 | IRQMASK | INTR_EN | R | Current interrupt enables | NV, env |
| 0x01c | IRQDEST | INTR_ROUTING | RW | Interrupt routing, bits 0..15 | nouveau, NV, env |
| 0x020 / 0x024 / 0x028 | - | PERIODIC_PERIOD / PERIODIC_TIME / PERIODIC_ENABLE | RW | General-purpose periodic timer (interrupt 0, GPTMR) | env |
| 0x02c / 0x030 | - | TIME_LOW / TIME_HIGH | R | Copy of the GPU PTIMER (BAR0 0x9400 / 0x9410) | env |
| 0x034 / 0x038 | - | WATCHDOG_TIME / WATCHDOG_ENABLE | RW | Watchdog timer (interrupt 1, WDTMR) | env, nouveau fuc |
| 0x03c | IRQDEST2 | - | RW | Routing of interrupt bits 16..21 (newer falcons) | NV (lr10 SOE) |
| 0x040 | MAILBOX0 | SCRATCH0 | RW | Scratch shared between host and firmware; HS firmware returns its status here | nouveau, NV |
| 0x044 | MAILBOX1 | SCRATCH1 | RW | Second scratch register | nouveau, NV |
| 0x048 | ITFEN | ACCESS_EN | RW | Interface enable | nouveau, nvgpu, env |
| 0x04c | IDLESTATE | STATUS_BUSY | R | Engine busy bits (engine specific); legacy PMU init waits for 0 before reset | nouveau, env |
| 0x050 | CURCTX | CHANNEL_CUR | R | Current channel context | nouveau, env |
| 0x054 | NXTCTX | CHANNEL_NEXT | RW | Next channel context; written to bind an instance block | nouveau, env |
| 0x058 | CTXACK | CHANNEL_TRIGGER | W | Context-switch acknowledge / trigger | nouveau, env |
| 0x05c | - | STATUS_PAUSE | R | Paused-interrupt mask 15:0, bit 16 faulted, bit 17 paused | env |
| 0x060 | - | VM_SUPERVISOR | RW | Boolean | env |
| 0x064..0x078 | - | FIFO_DATA, FIFO_CMD, FIFO_DATA_WR, FIFO_OCCUPIED, FIFO_ACK, FIFO_LIMIT | | Method FIFO of channel-serving falcons; FIFO_CMD: method bits 10:0 (address >> 2), subchannel 13:11 | env |
| 0x07c | - | SUBENGINE_RESET | W | | env |
| 0x080 | OS | SCRATCH2 | RW | Firmware version / OS register (RISC-V and GSP firmware report here) | nova-core, NV |
| 0x084 | RM | SCRATCH3 | RW | Written by the host with the PMC_BOOT_0 value (BAR0 0x000000) after every reset | nouveau |
| 0x088 / 0x08c | - | PM_SIGNAL / PM_MODE | RW | Performance-counter signals (bit 16 of 0x088: write-cache flush) | env |
| 0x090 | DEBUG1 | UNK090 | RW | Bit 16 CTXSW_MODE: set before binding an instance | nvgpu, nouveau |
| 0x094 | DEBUGINFO | UNK094 | RW | 32-bit debug scratch | NV, nvgpu |
| 0x098 / 0x09c | - | BREAKPOINT[0..1] | RW | Code breakpoints: PC 23:0, bit 30 skip one hit, bit 31 enabled | env |
| 0x0a4 | ENGCTL | ENG_CONTROL | RW | Engine control; bit 3 SWITCH_CONTEXT set before binding an instance | nvgpu, env |
| 0x0a8 | - | PM_SEL_V4 | RW | v4+: performance-counter signal select | env |
| 0x0ac | - | HOST_IO_INDEX_V4 | RW | v4+: index for host access to the falcon I/O space | env |
| 0x0b0..0x0b8 | - | UNK0B0[0..2] (v5) | RW | envytools' guess: three more breakpoints (PC 23:0, bit 30 skip one, bit 31 enabled) | env |
| 0x0d0 | EXCI | - | R | Exception information (trap PC and cause) | NV |
| 0x0dc | (no name in any source) | - | R | Instance bind state machine, bits 14:12 | nouveau |
| 0x0e0 | IRQSCMASK | - | RW | Interrupt mask for the secure context | NV (lr10 SOE) |
| 0x0f4 | HWCFG2 | - | R | GA102+: hardware configuration 2 | nouveau, nova-core |
| 0x0fc | IRQSTAT_ALIAS | - | R | Alias of IRQSTAT | NV |
| 0x100 | CPUCTL | UC_CTRL | RW | CPU control | nouveau, NV |
| 0x104 | BOOTVEC | ENTRY | RW | IMEM address the CPU starts at | nouveau |
| 0x108 | HWCFG | UC_CAPS | R | Memory sizes | nouveau, env |
| 0x10c | DMACTL | UC_BLOCK_ON_FIFO | RW | DMA control | nouveau, NV, env |
| 0x110 | DMATRFBASE | XFER_EXT_BASE | RW | DMA base address bits 39:8 | nouveau, env |
| 0x114 | DMATRFMOFFS | XFER_FALCON_ADDR | RW | Offset in IMEM/DMEM for the transfer | nouveau, env |
| 0x118 | DMATRFCMD | XFER_CTRL | RW | DMA command; writing it starts the transfer | nouveau, NV, env |
| 0x11c | DMATRFFBOFFS | XFER_EXT_ADDR | RW | Byte offset from DMATRFBASE of the external address; also the IMEM tag | nouveau, env |
| 0x120 | - | XFER_STATUS | R | Bit 1 busy, 18:16 stores pending, 26:24 loads pending | env |
| 0x124 | - | CX_STATUS | R | Crypto transfer status | env |
| 0x128 | DMATRFBASE1 | UC_STATUS (v3 only) | RW | DMA base address bits 48:40 on newer falcons; on v3 a CPU status register (below) | nouveau, NV, env |
| 0x12c | HWCFG1 | CAPS2 | R | Core version and security model | nouveau, NV, env |
| 0x130 | CPUCTL_ALIAS | UC_CTRL_ALIAS | RW | Alias of CPUCTL usable when CPUCTL is locked | nouveau, NV |
| 0x134 | CG2 | UNK134 (v5+) | RW | Second-level clock gating (SLCG) disables | NV |
| 0x140 | - | TLB_CMD | W | Code TLB command: parameter 23:0, command 25:24 (1 invalidate, 2 read physical entry, 3 look up virtual) | env |
| 0x144 | IMSTAT | TLB_CMD_RES | R | Result of the TLB command (formats in Falcon.Isa.md section 7) | nvgpu, env |
| 0x148 | TRACEIDX | BRANCH_HISTORY_CTRL | RW | PC trace buffer index | nouveau, nvgpu, env |
| 0x14c | TRACEPC | BRANCH_HISTORY_PC | R | Trace entry selected by TRACEIDX | nouveau, nvgpu, env |
| 0x15c | IMCTL_DEBUG | - | RW | IMEM control for debugging: block address 23:0, command 26:24 | nvgpu |
| 0x160 | - | UAS_IO_WINDOW | RW | v4+ | env |
| 0x164 | - | UAS_CONFIG | RW | v4+: bits 11:0, bit 16 enable | env |
| 0x168 | EXTERRADDR | UAS_FAULT_ADDR | R | Address of the last failed external (priv bus) access | NV, nvgpu, env |
| 0x16c | EXTERRSTAT | UAS_FAULT_STATUS | RW | Status of that access; write 0 to clear | NV, nvgpu, env |
| 0x180 | IMEMC(0) | CODE_INDEX | RW | IMEM PIO control, port n at 0x180 + n*0x10 | nouveau, NV, env |
| 0x184 | IMEMD(0) | CODE | RW | IMEM PIO data, port n at 0x184 + n*0x10 | nouveau, NV, env |
| 0x188 | IMEMT(0) | CODE_VIRT_ADDR | RW | IMEM tag, port n at 0x188 + n*0x10; sampled when word 0 of a block is written | nouveau, env |
| 0x1c0 | DMEMC(0) | DATA_INDEX | RW | DMEM PIO control, port n at 0x1c0 + n*8 (4 ports, 8 on some falcons) | nouveau, NV, env |
| 0x1c4 | DMEMD(0) | DATA | RW | DMEM PIO data, port n at 0x1c4 + n*8 | nouveau, NV, env |
| 0x200 | ICD_CMD | DEBUG_CMD | RW | In-circuit debug command | nvgpu, env |
| 0x204 / 0x208 | - | DEBUG_ADDR / DEBUG_DATA_WR | RW | ICD address and write data | env |
| 0x20c | ICD_RDATA | DEBUG_DATA_RD | R | ICD read data | nvgpu, env |
| 0x240 | SCTL | UNK240, field SEC_MODE (GM204+) | R | Security control / current security mode | NV, nvgpu, env |
| 0x250 | SCTL1 | - | RW | Privilege level masks for CSB and external accesses | NV |
| 0x278 | HWCFG3 | - | R | Total IMEM and DMEM sizes | NV |
| 0x27c | ENGCTL_PRIV_LEVEL_MASK | - | RW | Priv-level protection of ENGCTL | NV |
| 0x28c | EXE_PRIV_LEVEL_MASK | - | RW | Priv-level protection of CPU execution control | NV |
| 0x290 | IRQTMR_PRIV_LEVEL_MASK | - | RW | Priv-level protection of the interrupt and timer registers | NV |
| 0x300..0x33c | COMMON_SCRATCH_GROUP_0..3 | - | RW | Scratch registers shared with the firmware (TU102) | NV |
| 0x3c0 | ENGINE | - | RW | GP102+: falcon engine reset | nouveau, NV |
| 0x3c4 | RESET_PRIV_LEVEL_MASK | - | RW | Priv-level protection of ENGINE | NV |
| 0x3e8 | INTR_RETRIGGER(0) | - | W | GA100+: write 1 to re-raise a pending interrupt to the host; INTR_RETRIGGER(i) at 0x3e8 + 4i, 2 entries | nouveau, NV |
| 0x480 | PMU_NEW_INSTBLK (PMU only) | - | RW | PMU instance bind, see below | nouveau, nvgpu |
| 0x600 + 4n | FBIF_TRANSCFG(n) | MEMIF PORT[n] | RW | DMA index n (0..7): memory target of that index | nouveau, nvgpu, env |
| 0x620 | - | MEMIF CHANNEL | RW | | env |
| 0x624 | FBIF_CTL | MEMIF CTRL | RW | FB interface control | nouveau, nvgpu, env |
| 0x628 / 0x62c | - | MEMIF STATUS / THROTTLE | R / RW | | env |
| 0x630.. | - | MEMIF BREAK | RW | Memory breakpoints | env |
| 0x668 | BCR_CTRL (via PFALCON2 base) | - | RW | Core select, at PFALCON2 base + 0x668 (GA102+) | nouveau, NV |
| 0xac0 | EMEMC(0) | - | RW | GP102+ SEC2/FSP external memory control, port n at 0xac0 + n*8 | nouveau |
| 0xac4 | EMEMD(0) | - | RW | EMEM data, port n at 0xac4 + n*8 | nouveau |
| 0xe00 + 4n | PWR_FBIF_TRANSCFG(n) (PMU only) | - | RW | PMU's DMA index configuration (its FBIF is at 0xe00, not 0x600) | nouveau, nvgpu |
| 0xfe8 | - | PM_SEL | RW | Performance signal select (GF100+) | env |
| 0xfec / 0xff0 | - | SP / PC | R | Pre-v3 falcons: stack pointer and program counter, readable by the host | env |
| 0xff4 | UPLOAD_DATA (pre-v3) | UPLOAD | W | Pre-v3 falcons: data word for code/data upload | nouveau, env |
| 0xff8 | UPLOAD (pre-v3) | UPLOAD_ADDR | W | Pre-v3 falcons: address and segment select for upload | nouveau, env |
| 0xffc | - | HOST_IO_INDEX | RW | Pre-v4 index register for host access to the falcon I/O space | env |

### Bit fields

#### 0x000 IRQSSET, 0x004 IRQSCLR, 0x008 IRQSTAT, 0x010 IRQMSET, 0x014 IRQMCLR, 0x018 IRQMASK, 0x0e0 IRQSCMASK, 0x0fc IRQSTAT_ALIAS

All use one bit layout (NV, nvgpu; envytools numbers the same lines):

| Bit | NVIDIA name | envytools | Meaning |
|---|---|---|---|
| 0 | GPTMR | PERIODIC | General-purpose (periodic) timer |
| 1 | WDTMR | WATCHDOG | Watchdog timer expired |
| 2 | MTHD | FIFO (rnndb FIFO_DATA) | Method FIFO has data (level) |
| 3 | CTXSW | CHSW (rnndb CHANNEL_SWITCH) | Context switch / bind request (polled during instance binding) |
| 4 | HALT | EXIT | The CPU stopped (HALT/exit, end of an HS image, double trap) |
| 5 | EXTERR | rnndb PAUSE; `intr.rst` leaves it unknown, "related to 0x0a4" | External (priv bus) access error; details in EXTERRADDR/EXTERRSTAT (0x168/0x16c). nouveau's GT215 PMU handler calls it a UAS fault and reads the same two registers |
| 6 | SWGEN0 | SCRATCH (rnndb USER1) | Firmware-generated: message queue has data / engine notification |
| 7 | SWGEN1 | SCRATCH (rnndb USER2) | Second firmware-generated interrupt (nouveau PMU fuc: MMIO trap) |
| 15:8 | EXT (EXTIRQ1..8) | engine | Engine-specific lines; on v3 lines 8..9 are edge and 10..15 level by default |
| 16 | DMA | - | DMA engine (newer falcons) |
| 17 | SHA | - | SHA engine |
| 18 | MEMERR | - | Memory error |
| 19 | FALCON (lr10) / CTXSW_ERROR (ls10) | - | Falcon core error / context switch error |
| 20 | RISCV | - | RISC-V core |
| 21 | TRACE | - | Trace buffer |
| 22 | ICD | - | In-circuit debug |
| 23 | IOPMP | - | I/O protection |
| 24 | CORE_MISMATCH | - | Core mismatch (ls10) |

Bits 16 and up exist only on the falcons whose NVIDIA headers list them (lr10 SOE, ls10); GPU falcons in nouveau use bits 0..7.

#### 0x00c IRQMODE

| Bits | Field | Meaning |
|---|---|---|
| 0..7, 16..21 | LVL_<name> | 1 = level-triggered, 0 = edge |
| 15:8 | LVL_EXT | Same for the engine lines |

Reset value: NVIDIA (lr10 SOE) gives MTHD (bit 2) and EXTERR (bit 5) level and EXT = 0xfc, so 0x0000fc24. envytools gives 0xfc04
(the same without bit 5) for the G98..GM107 falcons it studied. Neither driver writes IRQMODE.

#### 0x01c IRQDEST (and 0x03c IRQDEST2)

| Bits | Field | Meaning |
|---|---|---|
| 15:0 | HOST_<bit> | 0 = the interrupt goes to the falcon, 1 = it goes to the host |
| 31:16 | TARGET_<bit> (bit n + 16 for interrupt bit n) | For a falcon-routed bit: 0 = falcon interrupt vector 0, 1 = vector 1. For a host-routed bit: 0 = the normal (stalling) host interrupt, 1 = the non-stall host interrupt |

envytools (INTR_ROUTING, `intr.rst`) describes the same two bits per line as one selector, the bit from 15:0 being its low bit and the
bit from 31:16 its high bit: 0 falcon vector 0, 1 the PMC host (or daemon) interrupt, 2 falcon vector 1, 3 the PMC "NRHOST" line
(GF100+, selected engines), which NVIDIA calls the non-stall interrupt. IRQDEST2 (0x03c) holds the HOST bits for interrupt
bits 16..21 in its bits 5:0 and their TARGET bits in 21:16. Reset value: every field 0 (NV `nvswitch/lr10/dev_falcon_v4.h` and `dev_soe_ip.h`), so after reset every interrupt goes
to the falcon's vector 0 and nothing reaches the host until the firmware (or the host) programs IRQDEST.

The host-side "pending for the host" formula used by nouveau, `IRQSTAT & IRQDEST & ~(IRQDEST >> 16)`, therefore selects the
bits routed to the host's normal (stalling) interrupt.

#### 0x048 ITFEN

| Bits | Field | Meaning |
|---|---|---|
| 0 | ctxen | Enable the context (channel switch) interface; set before instance binding |
| 1 | mthden | Enable the method (FIFO) interface; legacy engines write 3 at start and clear both on stop |

#### 0x04c IDLESTATE

| Bits | Field | Meaning |
|---|---|---|
| 15:0 | busy | Nonzero while busy (bit meanings are engine specific) |

#### 0x050 CURCTX

| Bits | Field | Meaning |
|---|---|---|
| 29:0 | inst | Current channel: instance address >> 12 (nouveau uses these bits) |
| 30 | valid | 1 = a channel is loaded (envytools CHANNEL_CUR.VALID) |

#### 0x054 NXTCTX

| Bits | Field | Meaning |
|---|---|---|
| 27:0 | inst | Instance address >> 12 |
| 29:28 | target | 0 VRAM, 2 coherent sysmem, 3 noncoherent sysmem |
| 30 | valid | 1 = valid |

#### 0x058 CTXACK

| Bits | Field | Meaning |
|---|---|---|
| 0 | unload | envytools: trigger a context unload |
| 1 | load / ack | Written 1 after the bind request to complete the bind (envytools: trigger a context load) |

#### 0x090 DEBUG1

| Bits | Field | Meaning |
|---|---|---|
| 15:0 | - | envytools: present, meaning unknown |
| 16 | CTXSW_MODE | Context switch mode: set to 1 before instance binding (nvgpu `falcon_falcon_debug1_ctxsw_mode`, reset 0) |

#### 0x0a4 ENGCTL

| Bits | Field | Meaning |
|---|---|---|
| 0 | - | envytools ENG_CONTROL UNK0 (meaning unknown) |
| 1 | pause trigger | envytools ENG_CONTROL |
| 2 | unpause trigger | envytools |
| 3 | SWITCH_CONTEXT | Write 1 before instance binding (nvgpu `pgsp_falcon_engctl_switch_context_true_f` = 0x8, used by the GV100 GSP and GP106 SEC2 bind code) |
| 8 | pause request | envytools |
| 9 | pause done | envytools |

#### 0x0d0 EXCI (NV)

| Bits | Field | Meaning |
|---|---|---|
| 19:0 | EXPC | PC of the exception |
| 24:20 | EXCAUSE | 0..3 TRAP0..3, 8 ILL_INS, 9 INV_INS, 0xa MISS_INS (code TLB miss), 0xb DHIT_INS (code TLB multiple hit), 0xd SP_OVERFLOW, 0xf BRKPT_INS, 0x10 DMEM_MISS_INS, 0x11 DMEM_DHIT_INS, 0x12 DMEM_PAFAULT_INS, 0x13 DMEM_PERMISSION_INS, 0x15 BROM_CALL_INS, 0x16 KMEM_VIOLATION_INS, 0x17 BMEM_PERMISSION_INS |
| 31:28 | EXPC_HIGH | High bits of the exception PC |

The causes 0..0xf match the envytools `$tstatus` trap reasons (Falcon.Isa.md section 6); 8 is envytools' "invalid opcode".

#### 0x0dc bind status (unnamed)

| Bits | Field | Meaning |
|---|---|---|
| 14:12 | bind_stat | 5 = bind requested, 0 = bound/idle (nouveau gm200 falcon code) |

#### 0x0f4 HWCFG2

| Bits | Field | Meaning |
|---|---|---|
| 10 | riscv | 1 = core has a RISC-V CPU |
| 12 | mem_scrubbing | 1 while IMEM/DMEM scrubbing is in progress |
| 13 | riscv_br_priv_lockdown | 1 = boot ROM holds the PRIV lockdown |
| 31 | reset_ready | 1 = engine ready for reset (polled up to 150 us) |

#### 0x100 CPUCTL

| Bits | Field | Meaning |
|---|---|---|
| 0 | IINVAL | Invalidate the code TLB (envytools: RESET_TLB) |
| 1 | STARTCPU | Write 1 to start the CPU at BOOTVEC |
| 2 | SRESET | Soft reset |
| 3 | HRESET | Hard reset |
| 4 | HALTED | 1 = CPU halted |
| 5 | STOPPED | 1 = CPU stopped (envytools: 4 STOPPED and 5 SLEEPING on v0..v4) |
| 6 | ALIAS_EN | 1 = CPUCTL is locked; start the CPU through CPUCTL_ALIAS |

Bits 0, 2, 3, 5: NV and nvgpu. envytools numbers the v0..v4 status bits differently (bit 4 stopped, bit 5 sleeping); the drivers
only use bits 1, 4 and 6.

#### 0x104 BOOTVEC

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | vec | Byte address in IMEM |

#### 0x108 HWCFG

| Bits | Field | Meaning |
|---|---|---|
| 8:0 | imem_size | IMEM size in 256-byte blocks |
| 17:9 | dmem_size | DMEM size in 256-byte blocks |
| 25:18 | fifo_size | envytools: method FIFO depth |
| 31:26 | xfer_slots | envytools: number of DMA transfer slots |

#### 0x10c DMACTL

| Bits | Field | Meaning |
|---|---|---|
| 0 | REQUIRE_CTX | 1 = DMA needs a bound context (reset value 1); write 0 for physical DMA |
| 1 | DMEM_SCRUBBING | 1 while DMEM is being cleared after reset |
| 2 | IMEM_SCRUBBING | 1 while IMEM is being cleared after reset |
| 6:3 | DMAQ_NUM | Number of the DMA queue entries (read only; no driver uses it) |
| 7 | SECURE_STAT | 1 = the DMA engine is in secure state (read only; no driver uses it) |

Bits 6:3 and 7 and the reset value 1 of bit 0: NV `nvswitch/lr10/dev_falcon_v4.h`. envytools calls this register UC_BLOCK_ON_FIFO on G98..GF100 falcons; NV and every driver use the DMACTL layout.

#### 0x110 DMATRFBASE

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | base | Address >> 8 |

#### 0x114 DMATRFMOFFS

| Bits | Field | Meaning |
|---|---|---|
| 23:0 | offs | Byte offset in IMEM/DMEM (256-aligned for IMEM) |

#### 0x118 DMATRFCMD

| Bits | Field | Meaning |
|---|---|---|
| 0 | FULL | Queue full; do not write the DMATRF* registers while it is set (RM `s_dmaTransfer_GA102` polls it) |
| 1 | IDLE | 1 = DMA idle (poll after each command) |
| 3:2 | SEC | Security level of the loaded IMEM block (RM writes 1 for HS code) |
| 4 | IMEM | 1 = target IMEM, 0 = DMEM |
| 5 | WRITE | 1 = falcon memory to external memory |
| 10:8 | SIZE | log2(bytes) - 2; 6 = 256 bytes |
| 14:12 | CTXDMA | DMA index (TRANSCFG slot) |
| 16 | SET_DMTAG | DMEM transfer: also set the tag of the DMEM block to the virtual address given by DMATRFFBOFFS, as IMEM transfers always do |

SET_DMTAG use: NVIDIA RM (`src/nvidia/src/kernel/gpu/gsp/arch/ampere/kernel_gsp_falcon_ga102.c`) sets it only when an image has
a DMEM virtual address; it then programs DMATRFBASE = source - virtual address and DMATRFFBOFFS = the virtual address, the same
trick nouveau uses for IMEM tags. RM waits for DMA idle after every load because GA10x and later falcons have no TCM tagging and
a following access could overtake the transfer. envytools gives the older XFER_CTRL layout of the same register: bit 0 pending,
bit 2 secret, bits 5:4 mode (0 data load, 1 code load, 2 data store), bits 10:8 size, bits 14:12 port.

#### 0x11c DMATRFFBOFFS

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | offs | Offset from DMATRFBASE; for IMEM (and DMEM with SET_DMTAG) also the virtual tag of the block |

#### 0x128 DMATRFBASE1

| Bits | Field | Meaning |
|---|---|---|
| 8:0 | base | Address >> 40 |

On v3 falcons (GT215..GF100) envytools reads the same offset as UC_STATUS: 0 FIFO idle, 1 context-switch idle, 2 transfer idle,
3 crypto idle, 6/7 copies of ie0/ie1, 8 trap active, 18 data-store idle, 19 data-load idle, 20 store queue full, 21 load queue
full. v4 and later moved that information to the debug port and reuse the offset.

#### 0x12c HWCFG1

| Bits | Field | Meaning |
|---|---|---|
| 3:0 | CORE_REV | Falcon core version 1..7 |
| 5:4 | SECURITY_MODEL | 0 none, 2 light secure, 3 heavy secure |
| 7:6 | CORE_REV_SUBVERSION | Sub-version |
| 11:8 | IMEM_PORTS | Number of IMEM PIO ports |
| 15:12 | DMEM_PORTS | Number of DMEM PIO ports |
| 20:16 | TAG_WIDTH | Width of the IMEM tag (NV); envytools: bits 19:16 = log2 of the code VM page count |
| 25:21 | DMEM_TAG_WIDTH | Width of the DMEM tag (NV) |
| 27 | DBG_PRIV_BUS | Debug priv bus present (NV; envytools "priv debug") |
| 28 | CSB_SIZE_16M | Internal CSB space is 16 MiB (NV) |
| 29 | PRIV_DIRECT | Direct priv access (NV). envytools: bits 29:28 IO_ADDR_TYPE 0 indexed, 2 simple, 3 full |
| 30 | DMEM_APERTURES | DMEM apertures present (NV); envytools: UAS present |
| 31 | IMEM_AUTOFILL | IMEM autofill present (NV); envytools: autofill |

#### 0x130 CPUCTL_ALIAS

| Bits | Field | Meaning |
|---|---|---|
| 1 | STARTCPU | Write 1 to start |

#### 0x134 CG2 (NV)

Bits 17:1 are per-unit SLCG disables (1 = clock gating disabled): 1 DMA, 2 GC6 state-restore FSM, 3 pipe, 4 divider, 5 ICD,
6 config, 7 context switch, 8 PMB, 9 register file, 10 multiplier, 11 load/store, 12 TSYNC, 13 GPTMR, 14 WDTMR, 15 IRQSTAT,
16 TOP, 17 FBIF; bit 18 SHA lies outside the 17:1 group. Production value of bits 17:1 = 0x10004 (lr10 SOE header).

#### 0x148 TRACEIDX

| Bits | Field | Meaning |
|---|---|---|
| 7:0 | idx | Index to read (write) |
| 23:16 | maxidx | Number of entries (read) (nvgpu `falcon_falcon_traceidx_maxidx`) |
| 31:24 | cnt | Trace count (NV `nvswitch/lr10/dev_falcon_v4.h`) |

#### 0x14c TRACEPC

| Bits | Field | Meaning |
|---|---|---|
| 23:0 | pc | Program counter of the traced branch (nvgpu `falcon_falcon_tracepc_pc`) |

#### 0x16c EXTERRSTAT

| Bits | Field | Meaning |
|---|---|---|
| 23:0 | PC | Falcon PC of the failing access |
| 27:24 | STAT | 0 ACK_POS (the target acknowledged with an error), 1 ACK_TOUT (timeout) (NV); envytools: bits 26:24 type |
| 31 | VALID | 1 = an error was recorded; write 0 to clear |

#### 0x180 IMEMC(0)

| Bits | Field | Meaning |
|---|---|---|
| 7:2 | OFFS | Word in the 256-byte block |
| 23:8 | BLK | Block number (so bits 23:0 are the byte address). NV `turing/tu102` gives 15:8, `ampere/ga100` and lr10 23:8; envytools gives only 15:2 on its chips |
| 24 | AINCW | Auto-increment on write |
| 25 | AINCR | Auto-increment on read (NV, envytools READ_AUTOINCR) |
| 28 | SECURE | Mark written blocks secure (HS code) |
| 29 | SEC_ATOMIC | Read only. NV name; envytools SECRET_LOCKDOWN: while set, a secret page upload is in progress and IMEMC can only auto-increment |
| 30 | SEC_WR_VIO | Read only. NV: secure write violation; envytools SECRET_FAIL: the secret upload did not start at a page boundary |
| 31 | SEC_LOCK | Read only. NV name; envytools SECRET_SCRUBBER_ACTIVE: set while the crypto reset scrubber runs after reset on secret (v0..v3) falcons, which is why nouveau's legacy init waits up to 2 s for it to clear before loading |

Bits 25 and 29..31: NV `nvswitch/lr10/dev_falcon_v4.h`; envytools `rnndb/falcon.xml` CODE_INDEX and `docs/hw/falcon/vm.rst`. Reading a
secret IMEM page through IMEMD returns 0xdead5ec1 (envytools).

#### 0x184 IMEMD(0)

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | data | Next word |

#### 0x188 IMEMT(0)

| Bits | Field | Meaning |
|---|---|---|
| 15:0 | tag | Virtual block number (address >> 8); applied when word 0 of the block is written |

#### 0x1c0 DMEMC(0)

| Bits | Field | Meaning |
|---|---|---|
| 7:2 | OFFS | Word in the block |
| 23:8 | BLK | Block (bits 23:0 = byte address) |
| 24 | AINCW | Auto-increment on write |
| 25 | AINCR | Auto-increment on read |
| 26 | SETTAG | Set the DMEM block tag (NV) |
| 27 | SETLVL | Set the block's security level (NV) |
| 28 | VA | Address is virtual (NV) |
| 29 | MISS | Tag miss (NV) |
| 30 | MULTIHIT | Multiple tag hits (NV) |
| 31 | LVLERR | Level error (NV) |

#### 0x1c4 DMEMD(0)

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | data | Next word |

#### 0x200 ICD_CMD

| Bits | Field | Meaning |
|---|---|---|
| 3:0 | OPC | 0 stop (break), 1 continue at PC, 2 continue at address, 3/4 a second continue variant (meaning unknown to envytools), 5/6 single step (from PC / from address), 7 set break mask, 8 RREG (read register), 9 write register, 0xa/0xb DMEM read/write, 0xc/0xd I/O read/write, 0xe RSTAT (read status word) |
| 7:6 | size | Data size |
| 12:8 | IDX | Register or status-word index |
| 14 | error | 1 = command failed |
| 15 | done | 1 = command completed |
| 31:16 | mask | Break mask (command 7) |

Opcodes 8 and 0xe and the IDX field: nvgpu `falcon_falcon_icd_cmd_*`; the other opcodes and bits: envytools DEBUG_CMD. The result
of a read is in ICD_RDATA (0x20c). nouveau's PMU bind-state read (write 0x30e, read 0x20c) is RSTAT of status word 3.

#### 0x240 SCTL

| Bits | Field | Meaning |
|---|---|---|
| 0 | LSMODE | 1 = running light secure |
| 1 | HSMODE | 1 = running heavy secure (nvgpu tests this bit) |
| 5:4 | UCODE_LEVEL | Privilege level of the running code |
| 9:8 | DEBUG_PRIV_LEVEL | Privilege level of debug accesses |
| 12 | RESET_LVLM_EN | |
| 13 | STALLREQ_CLR_EN | |
| 14 | AUTH_EN | Code authentication enabled |

envytools (GM204+) names bits 1:0 SEC_MODE: 0 non-secure, 1 LS, 2 HS. nouveau only reads and logs it with the PC trace.

#### 0x250 SCTL1

| Bits | Field | Meaning |
|---|---|---|
| 1:0 | CSBLVL_MASK | Levels allowed on the internal CSB bus (reset 3) |
| 3:2 | EXTLVL_MASK | Levels allowed for external accesses (reset 3) |

#### 0x278 HWCFG3

| Bits | Field | Meaning |
|---|---|---|
| 11:0 | IMEM_TOTAL_SIZE | Total IMEM in 256-byte blocks |
| 27:16 | DMEM_TOTAL_SIZE | Total DMEM in 256-byte blocks |

#### Priv-level masks (0x27c, 0x28c, 0x290, 0x3c4)

Two layouts exist. NV `nvswitch/ls10/dev_falcon_v4.h` (0x28c EXE, 0x3c4 RESET):

| Bits | Field | Meaning |
|---|---|---|
| 3:0 | READ_PROTECTION | Bit n = level n may read |
| 7:4 | WRITE_PROTECTION | Bit n + 4 = level n may write |
| 8 | READ_VIOLATION | 1 report an error on a refused read, 0 continue silently |
| 9 | WRITE_VIOLATION | Same for writes |
| 10 / 11 | SOURCE_READ_CONTROL / SOURCE_WRITE_CONTROL | 1 = blocked, 0 = lowered |
| 31:12 | SOURCE_ENABLE | Which bus sources the mask applies to |

The older layout of NV `nvswitch/lr10/dev_soe_ip.h` (0x27c ENGCTL, 0x28c EXE, 0x290 IRQTMR): bits 2:0 READ_PROTECTION (bit n = level
n may read), bit 3 READ_VIOLATION, bits 6:4 WRITE_PROTECTION, bit 7 WRITE_VIOLATION. Neither driver writes these registers; the
firmware owns them.

#### 0x3c0 ENGINE (reset)

| Bits | Field | Meaning |
|---|---|---|
| 0 | RESET | Write 1, wait 10 us, write 0 |

#### 0x3e8 INTR_RETRIGGER

| Bits | Field | Meaning |
|---|---|---|
| 0 | trigger | 1 |

#### 0x480 PMU_NEW_INSTBLK (PMU)

| Bits | Field | Meaning |
|---|---|---|
| 27:0 | ptr | Instance address >> 12 |
| 29:28 | target | 0 VRAM, 2 coherent system memory, 3 non-coherent system memory |
| 30 | valid | 1 |

Name and fields: nvgpu `pwr_pmu_new_instblk_*`; nouveau writes the same encoding as NXTCTX.

#### 0x600 FBIF_TRANSCFG(n) (0xe00 + 4n on the PMU)

| Bits | Field | Meaning |
|---|---|---|
| 1:0 | target | 0 local FB, 1 coherent sysmem, 2 noncoherent sysmem |
| 2 | mem_type | 0 virtual (through bound instance), 1 physical |

On G80..GF100 falcons envytools describes the same registers as MEMIF ports in another layout: before GF100, bits 15:0 instance
address >> 4, bits 26:24 type (0 DMA object, 4 VRAM, 5 system RAM, 6 system RAM without snooping), bit 30/31 enable
request/acknowledge, and port 7 hardwired to the channel context; from GF100, bits 2:0 type (0 virtual, 4 VRAM, 5 system RAM,
6 system RAM without snooping), bits 5:4 and 9:8 request options for writes and reads, bits 15:12 breakpoint enables.
nouveau's legacy self-bootstrapping engines write port 6 (0x618): 0x04000000 (type 4, VRAM) before Fermi and 0x00000114 (type 4,
VRAM, with the two request-option fields = 1) on Fermi.

#### 0x624 FBIF_CTL

| Bits | Field | Meaning |
|---|---|---|
| 7 | allow_phys_no_ctx | 1 = physical DMA without a bound context |

envytools' older MEMIF CTRL layout of the same offset: 0 flush, 1 disable all, 2 deactivate, 3 counter clear, 4 enable, 6 reset,
7 ignore activation, 8 idle.

#### 0x668 BCR_CTRL (via PFALCON2 base)

| Bits | Field | Meaning |
|---|---|---|
| 0 | VALID | Core selection is valid (read back after a write) |
| 4 | CORE_SELECT | 0 falcon, 1 RISC-V |
| 8 | BRFETCH | 1 = the RISC-V core fetches its first instructions from the boot ROM |

Fields: NV `ampere/ga102/dev_riscv_pri.h`. nouveau's GA102 GSP reset writes 0x111 = VALID + RISC-V + boot-ROM fetch, the same
value RM's `kflcnResetIntoRiscv` uses. A read of 0xbadf.... (priv error) means the register is locked; RM then assumes RISC-V.

#### 0xac0 EMEMC(0)

| Bits | Field | Meaning |
|---|---|---|
| 7:2 | offs | Word offset in block |
| 15:8 | blk | 256-byte block |
| 24 | aincw | Auto-increment on write |
| 25 | aincr | Auto-increment on read |

## PFALCON2 window (GA102+ and the RISC-V capable falcons)

Base = falcon base + 0x1000 (SEC2, GSP, FSP) or + 0x1c00 (NVDEC on GA102). NV `dev_falcon_second_pri.h` gives the FALCON2 bases
GSP 0x111000, SEC 0x841000, NVDEC0 0x849c00.

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x180 | BROM_MOD_SEL (NV name FALCON_MOD_SEL) | W | GA102+: signature algorithm for the boot ROM, bits 7:0 (ALGO). NV defines only value 1 RSA3K; nova-core names 0 AES |
| 0x198 | BROM_CURR_UCODE_ID | W | Ucode ID of the HS image (from its metadata) |
| 0x19c | BROM_ENGIDMASK | W | Engine ID mask of the HS image |
| 0x210 | BROM_PARAADDR(0) | W | DMEM offset of the PKC signature |
| 0x240 | RISCV_CORE_SWITCH_RISCV_STATUS (TU102) | R | TU102/GA100: bit 0 ACTIVE_STAT = RISC-V active |
| 0x268 | RISCV_CPUCTL (TU102) | RW | TU102 RISC-V CPU control (fields not given by NV tu102) |
| 0x2b4 | RISCV_IRQMASK (TU102/GA100) | RW | RISC-V interrupt mask |
| 0x2b8 | RISCV_IRQDEST (TU102/GA100) | RW | RISC-V interrupt routing |
| 0x300 | RISCV_ICD_CMD (TU102) | RW | RISC-V debug command: opcode 4:0 (0 stop, 8 read register, 0xa read memory, 0xe read status, 0x10 read CSR, 0x12 read PC), size 7:6, index 12:8, error 14, busy 15, parameter 31:16 (NV tu102) |
| 0x304 / 0x310 / 0x30c / 0x318 | RISCV_ICD_ADDR0 / ADDR1 / RDATA0 / RDATA1 (TU102) | RW / R | Debug address and read data (NV tu102) |
| 0x344 / 0x348 / 0x34c | RISCV_TRACECTL / TRACE_RDIDX / TRACE_WTIDX (TU102) | RW | Same fields as the GA102 registers below |
| 0x350 / 0x354 | RISCV_TRACEPC_HI / LO (TU102) | R | Trace entry (note: HI below LO, the reverse of GA102) |
| 0x360 / 0x364 / 0x368 / 0x36c | RISCV_PRIV_ERR_STAT / INFO / ADDR, RISCV_HUB_ERR_STAT (TU102) | R | Priv-bus and hub errors |
| 0x388 | RISCV_CPUCTL (GA102+) | R | Bit 7 = active, bit 4 = halted |
| 0x3d0 / 0x3d4 / 0x3d8 | RISCV_ICD_CMD / ADDR0 / ADDR1 (GA102+) | RW | RISC-V debug command and address (NV ga102) |
| 0x3e4 / 0x3e8 | RISCV_ICD_RDATA0 / RDATA1 (GA102+) | R | Debug read data |
| 0x3ec | RISCV_RPC (GA102+) | R | RISC-V program counter |
| 0x400 | RISCV_TRACECTL (GA102+) | RW | Trace control; bit 30 full |
| 0x404 | RISCV_TRACE_RDIDX (GA102+) | RW | Read index 7:0, buffer size 23:16 |
| 0x408 | RISCV_TRACE_WTIDX (GA102+) | R | Write index 31:24 |
| 0x40c / 0x410 | RISCV_TRACEPC_LO / HI (GA102+) | R | Trace entry |
| 0x500 / 0x504 / 0x508 / 0x50c | RISCV_PRIV_ERR_STAT / INFO / ADDR / ADDR_HI (GA102+) | R | Last priv-bus error of the RISC-V core |
| 0x510 | RISCV_HUB_ERR_STAT (GA102+) | R | Memory hub error |
| 0x528 | RISCV_IRQMASK (GA102+) | RW | RISC-V interrupt mask |
| 0x52c | RISCV_IRQDEST (GA102+) | RW | RISC-V interrupt routing |
| 0x534 | RISCV_IRQDELEG (GA102+) | RW | RISC-V interrupt delegation |
| 0x668 | BCR_CTRL | RW | Core select (see main table) |

## Firmware queue head/tail registers (offset from the falcon base)

Queue index `i` comes from the RTOS init message.

| Falcon | Command queue head | Command queue tail | Message queue head | Message queue tail |
|---|---|---|---|---|
| PMU (GM20B/GP10B LS RTOS) | 0x4a0 + 4*i | 0x4b0 + 4*i | 0x4c8 | 0x4cc |
| SEC2 GP102..GV100 | 0xa00 + 8*i | 0xa04 + 8*i | 0xa30 + 8*i | 0xa34 + 8*i |
| SEC2 TU102, GA102 | 0xc00 + 8*i | 0xc04 + 8*i | 0xc80 + 8*i | 0xc84 + 8*i |
| FSP (GH100+, absolute) | 0x8f2c00 + 8*i | 0x8f2c04 + 8*i | 0x8f2c80 | 0x8f2c84 |

nvgpu's GV100 PMU names: queue head `pwr_pmu_queue_head_r(i)` = 0x10a800 + 4i and tail 0x10a820 + 4i (8 queues), message queue
head/tail 0x10a4c8/0x10a4cc.

## PMU registers used by the nouveau fuc firmware (falcon I/O space, also at 0x10a000 + offset over BAR0)

Inside the falcon these are reached through the I/O space: on GT215 and GF100 the I/O address is the offset shifted left by 6;
on GF119 and later it is the offset itself.

| Offset | Name / use | NVIDIA / envytools name |
|---|---|---|
| 0x000 | INTR_TRIGGER | IRQSSET |
| 0x004 | INTR_ACK | IRQSCLR |
| 0x008 | INTR: bit 1 WATCHDOG, bit 5 PAUSE (the host handler treats it as the UAS fault), bit 6 USER0 (SWGEN0), bit 7 USER1 (SWGEN1), bit 11 SUBINTR | IRQSTAT; bit 5 is EXTERR (NV) |
| 0x010 | INTR_EN_SET | IRQMSET |
| 0x014 | INTR_EN_CLR | IRQMCLR |
| 0x01c | INTR_ROUTE | IRQDEST |
| 0x02c | TIMER_LOW | env TIME_LOW |
| 0x034 | WATCHDOG_TIME | env |
| 0x038 | WATCHDOG_ENABLE | env |
| 0x108 | CAPS | HWCFG |
| 0x164 | UAS_CONFIG | env |
| 0x168 | UAS_FAULT_ADDR | EXTERRADDR |
| 0x16c | UAS_FAULT_STATUS (bit31 pending) | EXTERRSTAT |
| 0x450 | DSCRATCH (GK208+) | nvgpu PMU_MAILBOX(i) = 0x10a450 + 4i |
| 0x5d0 | DSCRATCH (before GK208) | |
| 0x4a0 | FIFO_PUT(0..3) = 0x4a0 + 4i | |
| 0x4b0 | FIFO_GET(0..3) = 0x4b0 + 4i | |
| 0x4c0 | FIFO_INTR | |
| 0x4c4 | FIFO_INTR_EN | |
| 0x4c8 | RFIFO_PUT | nvgpu PMU_MSGQ_HEAD |
| 0x4cc | RFIFO_GET | nvgpu PMU_MSGQ_TAIL |
| 0x4d0 | H2D (host-to-device queue base[15:0]/size[31:16]) | |
| 0x4dc | D2H (device-to-host queue base/size) | |
| 0x488 / 0x48c | - | nvgpu PMU_MUTEX_ID / PMU_MUTEX_ID_RELEASE: acquire and release a mutex owner ID |
| 0x504 | COUNTER_MASK(slot) = 0x504 + 0x10*slot | nvgpu PMU_IDLE_MASK(i): bit 0 GR, bit 21 CE2 |
| 0x508 | COUNTER_COUNT(slot) = 0x508 + 0x10*slot | nvgpu PMU_IDLE_COUNT(i): bits 30:0 count, bit 31 reset |
| 0x50c | COUNTER_MODE(slot) = 0x50c + 0x10*slot | nvgpu PMU_IDLE_CTRL(i): bits 1:0 value (2 busy, 3 always), bit 2 filter |
| 0x580 | MUTEX (DMEM queue lock; host writes owner id 1..3 and reads back) | nvgpu PMU_MUTEX(i) = 0x10a580 + 4i, 16 mutexes |
| 0x5c0 | - | nvgpu PMU_DEBUG(i) = 0x10a5c0 + 4i, 4 entries |
| 0x688 | SUBINTR (bit 1 FIFO) | |
| 0x78c | PGOB control (GK104/GK110/GK208) | PPWR_PMU_PG_PSW_MASK (see below) |
| 0x7a0 | MMIO_ADDR | env: address 25:0, bit 27 access point (0 root, 1 IBUS) on GF119+ |
| 0x7a4 | MMIO_DATA | env MMIO_VAL |
| 0x7ac | MMIO_CTRL: op [1:0] (1 read, 2 write), byte mask [7:4], status [14:12] (0 idle), trigger bit 16 | |
| 0x7c0 | OUTPUT (bit 2 FB_PAUSE) | |
| 0x7c4 | INPUT | |
| 0x7e0 | OUTPUT_SET | |
| 0x7e4 | OUTPUT_CLR | |
| 0x8a0 | - | nvgpu PMU_IDLE_THRESHOLD |
| 0x9e8 / 0x9ec | - | nvgpu PMU idle interrupt enable / status |
| 0xc08 | debug-mode register | nvgpu PWR_SCPCTL_STAT: bit 20 DEBUG_MODE (the debug/production signature choice of Falcon.md 8.3) |
| 0xe00 + 4i | - | nvgpu PWR_FBIF_TRANSCFG(i) |

### 0x78c PG_PSW_MASK (PMU)

Fields from nvidia-open-gpu-doc `gk104-disable-graphics-power-gating/gk104-disable-graphics-power-gating.txt` (NVIDIA name
NV_PPWR_PMU_PG_PSW_MASK; envytools `pm/pdaemon.xml` gives the same bits as MASK_0/VAL_0, GF108+):

| Bits | Field | Meaning |
|---|---|---|
| 0 | CLAMPMSK_0 | 1 = override (mask) the graphics clamp-enable signal with CLAMPVAL_0 |
| 1 | CLAMPVAL_0 | Value of the clamp-enable signal while CLAMPMSK_0 is set |

## Engine falcon bases (BAR0)

| Falcon | Chips | Base | PFALCON2 | Notes |
|---|---|---|---|---|
| PMU (PPWR) | GT215 .. Ampere (dGPU), GK20A/GM20B/GP10B | 0x10a000 | - | Absent from the driver when GSP-RM runs |
| SEC (crypt) | G98, MCP77/79 ("VP3" family) | 0x087000 | - | Legacy secret-key engine; the only pre-GT215 falcon with secret = 1 |
| SEC2 | GP102 .. GV100 (from PTOP) | 0x087000 (from PTOP) | - | Address read from the device topology table |
| SEC2 | TU102 .. GA10x | 0x840000 | +0x1000 | PTOP reports a stale address; use 0x840000 |
| GSP | GV100 .. Blackwell | 0x110000 | 0x111000 | GSP-lite on Turing ACR; RISC-V GSP-RM from TU102 |
| FSP | GH100 and later | 0x8f2000 | 0x8f3000 | EMEM message queues |
| NVDEC | GM107 .. TU1xx (from PTOP) | PTOP | - | Also runs the VPR scrubber on GP102+ |
| NVDEC0 | GA102 .. GA107 | 0x848000 | +0x1c00 | DMA loading |
| MSVLD | G98 .. GK1xx | 0x084000 | - | Video bitstream decoder |
| MSPDEC | G98 .. GK1xx | 0x085000 | - | Picture decoder |
| MSPPP | G98 .. GK1xx | 0x086000 | - | Post-processor |
| CE (PCOPY) | GT215 .. GF1xx | 0x104000 + 0x1000*inst | - | Copy-engine falcon (two instances on GF100) |
| FECS | GF100 and later | 0x409000 | - | Graphics front-end context switch |
| GPCCS (broadcast) | GF100 and later | 0x41a000 | - | Writes reach every GPC |
| GPCCS (per GPC) | GF100 and later | 0x502000 + 0x8000*gpc | - |  |

## Fuse registers for HS firmware versions (GA100+)

| Engine (engine_id bit) | Register | Entries |
|---|---|---|
| SEC2 (bit 0) | 0x824140 + (ucode_id - 1) * 4 | 16 (UCODE1..UCODE16), value in bits 15:0 |
| NVDEC (bit 2) | 0x824100 + (ucode_id - 1) * 4 | 16, bits 15:0 |
| GSP (bit 10) | 0x8241c0 + (ucode_id - 1) * 4 | 16, bits 15:0 |

The fuse version is the index of the highest set bit plus one (0 when the value is 0). Entry count and field width: NV
`ampere/ga100/dev_fuse.h` (`NV_FUSE_OPT_FPF_{NVDEC,SEC2,GSP}_UCODE<n>_VERSION`, n = 1..16, DATA 15:0); RM
`kernel_sec2_ga100.c` reads index ucode_id - 1 and refuses an ID above 16.

## Related system registers

| Register | Use |
|---|---|
| 0x000000 PMC_BOOT_0 | Chip ID; copied to falcon RM (0x084) after reset |
| 0x000200 PMC_ENABLE | Engine enables: GT215 PMU via 0x022210 bit 0; GF100+ PMU bit 13 (0x2000), MSPDEC bit 17, MSVLD bit 15, MSPPP bit 1, CE0 bit 6, CE1 bit 7; bit 12 PGRAPH, bit 27 BLG (block-level power/clock gating controllers of graphics; nvidia-open-gpu-doc PGOB note) |
| 0x000260 | GF100+: one of six single-bit registers (0x260 + 4i) that envytools (`docs/hw/bus/pmc.rst`, FIFO_ENG_UNK260) lists as related to the PFIFO engines; nouveau writes 0 before and 1 after loading FECS/GPCCS. No source gives its function |
| 0x020004 THERM_CTRL_1 | Bit 30 PGOB_OVERRIDE (1 enabled), bit 31 PGOB_OVERRIDE_VALUE (1 on, 0 off) (nvidia-open-gpu-doc PGOB note; envytools `pm/ptherm.xml`) |
| 0x022210 | GT215 PMU reset (bit 0 toggled) |
| 0x100cd4 | GM200..TU1xx WPR query: write 2 then read start (bits 31:8 << 8); write 3 then read end (same decode, add 0x20000) |
| 0x100ce4 | nvgpu `falcon_falcon_mmu_phys_sec` / `pwr_falcon_mmu_phys_sec` (named only; no field or use in the sources) |
| 0x1fa81c / 0x1fa820 | GA100+ WPR2 start / end, same decode as 0x100cd4 |
| 0x100cd0 | GP102 VPR: write 2, bit 4 of the read-back = scrub still needed |
| 0x1fa80c | TU102+ VPR: bit 4 = scrub still needed |
| 0x10a040 | GM200 devinit: host writes 0x5000 before running the VBIOS DEVINIT app on the PMU; bit 13 (0x2000) set when done |
| 0x0200bc / 0xad00bc THERM_I2CS_SCRATCH | FSP boot status: 0xff = boot complete, 0 = failed. 0x0200bc on GH100 (Linux `include/nvhw/ref/gh100/dev_therm.h`, nova-core `regs.rs`), 0x00ad00bc on GB202 (nova-core) |
