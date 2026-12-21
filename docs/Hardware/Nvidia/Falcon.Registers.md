# NVIDIA Falcon: register reference

Companion to [Falcon.md](Falcon.md). Generated from tables collected out of the Linux nouveau driver
(`drivers/gpu/drm/nouveau/nvkm/falcon/*.c`, `nvkm/subdev/pmu/fuc/macros.fuc`, `nvkm/engine/sec2/*.c`, `nvkm/subdev/fsp/`)
and nova-core (`drivers/gpu/nova-core/regs.rs`). All registers are 32 bits wide and are accessed over BAR0 at
`falcon_base + offset`; register names follow the names NVIDIA uses in its open headers where known. "(unverified)" marks a
name or meaning that the sources use without explaining.

## Falcon register window (offset from the falcon base)

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x000 | IRQSSET | W | Set (raise) interrupt bits; writing a bit raises that interrupt (host uses it to signal the falcon) |
| 0x004 | IRQSCLR | W1C | Clear interrupt bits |
| 0x008 | IRQSTAT | R | Pending interrupt status |
| 0x010 | IRQMSET | W | Enable interrupt bits (mask set) |
| 0x014 | IRQMCLR | W | Disable interrupt bits (mask clear); 0xffffffff disables all |
| 0x01c | IRQDEST | RW | Interrupt routing |
| 0x040 | MAILBOX0 | RW | Scratch register shared between host and firmware; HS firmware returns its status here |
| 0x044 | MAILBOX1 | RW | Second scratch register |
| 0x048 | ITFEN | RW | Interface enable |
| 0x04c | IDLESTATE | R | Engine idle state; legacy PMU init waits for 0 before reset |
| 0x050 | CURCTX | R | Current channel context (legacy engines read the faulting instance here) |
| 0x054 | NXTCTX | RW | Next channel context; written to bind an instance block |
| 0x058 | CTXACK | W | Context-switch acknowledge |
| 0x080 | OS | RW | Firmware version / OS register (RISC-V and GSP firmware report here) |
| 0x084 | RM | RW | Written by the host with the PMC_BOOT_0 value (register 0x000000) after every reset |
| 0x090 | DEBUG1 (unverified name) | RW | Bit 16 set before binding an instance (context switch enable) |
| 0x0a4 | unnamed | RW | Bit 3 set before binding an instance (gm200 generic binding) |
| 0x0dc | unnamed (bind status) | R | Instance bind state machine |
| 0x0f4 | HWCFG2 | R | GA102+: hardware configuration 2 |
| 0x100 | CPUCTL | RW | CPU control |
| 0x104 | BOOTVEC | RW | IMEM address the CPU starts at |
| 0x108 | HWCFG | R | Memory sizes |
| 0x10c | DMACTL | RW | DMA control |
| 0x110 | DMATRFBASE | RW | DMA base address bits 39:8 |
| 0x114 | DMATRFMOFFS | RW | Offset in IMEM/DMEM for the transfer |
| 0x118 | DMATRFCMD | RW | DMA command; writing it starts the transfer |
| 0x11c | DMATRFFBOFFS | RW | Byte offset from DMATRFBASE of the external source |
| 0x128 | DMATRFBASE1 | RW | DMA base address bits 48:40 |
| 0x12c | HWCFG1 | R | Core version and security model |
| 0x130 | CPUCTL_ALIAS | RW | Alias of CPUCTL usable when CPUCTL is locked |
| 0x148 | TRACEIDX | RW | PC trace buffer index |
| 0x14c | TRACEPC | R | Trace entry selected by TRACEIDX |
| 0x180 | IMEMC(0) | RW | IMEM PIO control, port n at 0x180 + n*0x10 |
| 0x184 | IMEMD(0) | RW | IMEM PIO data, port n at 0x184 + n*0x10 |
| 0x188 | IMEMT(0) | RW | IMEM tag, port n at 0x188 + n*0x10; write before each 256-byte block |
| 0x1c0 | DMEMC(0) | RW | DMEM PIO control, port n at 0x1c0 + n*8 |
| 0x1c4 | DMEMD(0) | RW | DMEM PIO data, port n at 0x1c4 + n*8 |
| 0x200 | PMU bind query (PMU only) | W | PMU: write 0x30e, then read 0x20c bits 14:12 for the bind state |
| 0x240 | TRACE_SCTL (unverified name) | R | Trace control; read and logged together with TRACEIDX when dumping the PC trace |
| 0x3c0 | ENGINE (reset) | RW | GP102+: falcon engine reset |
| 0x3e8 | INTR_RETRIGGER | W | GA100+: write 1 to re-raise a pending interrupt to the host |
| 0x480 | PMU NXTCTX (PMU only) | RW | PMU: instance bind, same encoding as 0x054 |
| 0x600 | FBIF_TRANSCFG(0) | RW | DMA index n at 0x600 + n*4: memory target of that index |
| 0x604 | FBIF_TRANSCFG(1) | RW | DMA index 1 (VIRT); bits 2:0 cleared before binding |
| 0x618 | FBIF (legacy) | RW | Legacy self-bootstrapping DMA load: 0x04000000 (before Fermi) or 0x00000114 (unverified meaning) |
| 0x624 | FBIF_CTL | RW | FB interface control |
| 0x668 | BCR_CTRL (via PFALCON2 base) | RW | Core select, at PFALCON2 base + 0x668 (GA102+) |
| 0xac0 | EMEMC(0) | RW | GP102+ SEC2/FSP external memory control, port n at 0xac0 + n*8 |
| 0xac4 | EMEMD(0) | RW | EMEM data, port n at 0xac4 + n*8 |
| 0xe00 | PMU DMA index config (PMU only) | RW | PMU: DMA index n configuration at 0xe00 + 4n, TRANSCFG encoding; written 4,0,4,5,6 for n = 0..4 before binding |
| 0xff4 | UPLOAD_DATA (pre-v3) | W | Pre-v3 falcons: data word for code/data upload |
| 0xff8 | UPLOAD (pre-v3) | W | Pre-v3 falcons: 0x00100000 | address selects code upload, address alone data upload |

### Bit fields

#### 0x000 IRQSSET

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | bits | Same layout as IRQSTAT |

#### 0x004 IRQSCLR

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | bits | 1 clears the bit in IRQSTAT |

#### 0x008 IRQSTAT

| Bits | Field | Meaning |
|---|---|---|
| 3 | ctxsw/bind | Context-bind request (polled during instance binding) |
| 4 | halt | Falcon executed HALT / stopped |
| 5 | exterr / PMU UAS fault | Engine specific; the PMU firmware uses it for an unaligned access fault (unverified meaning on other engines) |
| 6 | swgen0 | Firmware-generated interrupt: message queue has data / engine notification |
| 7 | swgen1 | Second firmware-generated interrupt (PMU: MMIO trap) |

#### 0x010 IRQMSET

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | bits | 1 enables the bit |

#### 0x014 IRQMCLR

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | bits | 1 disables the bit |

#### 0x01c IRQDEST

| Bits | Field | Meaning |
|---|---|---|
| 15:0 | host | 1 = route this bit to the host |
| 31:16 | target | 1 = route to the falcon itself (bit n+16 for bit n) |

#### 0x048 ITFEN

| Bits | Field | Meaning |
|---|---|---|
| 0 | ctxen | Enable context interface (set before instance binding) |
| 1 | mthden | Enable method (FIFO) interface; legacy engines write 3 at start, clear both on stop |

#### 0x04c IDLESTATE

| Bits | Field | Meaning |
|---|---|---|
| 15:0 | busy | Nonzero while busy |

#### 0x050 CURCTX

| Bits | Field | Meaning |
|---|---|---|
| 29:0 | inst | Instance address >> 12 |
| 31:30 | target | Memory target (unverified) |

#### 0x054 NXTCTX

| Bits | Field | Meaning |
|---|---|---|
| 27:0 | inst | Instance address >> 12 |
| 29:28 | target | 0 VRAM, 2 coherent sysmem, 3 noncoherent sysmem |
| 30 | valid | 1 = valid |

#### 0x058 CTXACK

| Bits | Field | Meaning |
|---|---|---|
| 1 | ack | Written 1 after the bind request to complete the bind |

#### 0x090 DEBUG1 (unverified name)

| Bits | Field | Meaning |
|---|---|---|
| 16 | ctxsw_mode | Set to 1 before instance binding |

#### 0x0a4 unnamed

| Bits | Field | Meaning |
|---|---|---|
| 3 | unknown | Set to 1 |

#### 0x0dc unnamed (bind status)

| Bits | Field | Meaning |
|---|---|---|
| 14:12 | bind_stat | 5 = bind requested, 0 = bound/idle |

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
| 1 | startcpu | Write 1 to start the CPU at BOOTVEC |
| 4 | halted | 1 = CPU halted |
| 6 | alias_en | 1 = CPUCTL is locked; start the CPU through CPUCTL_ALIAS |

#### 0x104 BOOTVEC

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | vec | Byte address in IMEM |

#### 0x108 HWCFG

| Bits | Field | Meaning |
|---|---|---|
| 8:0 | imem_size | IMEM size in 256-byte blocks |
| 17:9 | dmem_size | DMEM size in 256-byte blocks |

#### 0x10c DMACTL

| Bits | Field | Meaning |
|---|---|---|
| 0 | require_ctx | 1 = DMA needs a bound context; write 0 for physical DMA |
| 1 | dmem_scrubbing | 1 while DMEM is being cleared after reset |
| 2 | imem_scrubbing | 1 while IMEM is being cleared after reset |
| 6:3 | dmaq_num | DMA queue count |
| 7 | secure_stat | Secure state |

#### 0x110 DMATRFBASE

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | base | Address >> 8 |

#### 0x114 DMATRFMOFFS

| Bits | Field | Meaning |
|---|---|---|
| 23:0 | offs | Byte offset (256-aligned for IMEM) |

#### 0x118 DMATRFCMD

| Bits | Field | Meaning |
|---|---|---|
| 0 | full | Queue full |
| 1 | idle | 1 = DMA idle (poll after each command) |
| 3:2 | sec | Security level of the loaded IMEM block |
| 4 | imem | 1 = target IMEM, 0 = DMEM |
| 5 | write | 1 = falcon memory to external memory |
| 10:8 | size | log2(bytes) - 2; 6 = 256 bytes |
| 14:12 | ctxdma | DMA index (TRANSCFG slot) |
| 16 | set_dmtag | Set the DMEM tag (unverified use) |

#### 0x11c DMATRFFBOFFS

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | offs | Offset |

#### 0x128 DMATRFBASE1

| Bits | Field | Meaning |
|---|---|---|
| 8:0 | base | Address >> 40 |

#### 0x12c HWCFG1

| Bits | Field | Meaning |
|---|---|---|
| 3:0 | core_rev | Falcon core version 1..7 |
| 5:4 | security_model | 0 none, 2 light secure, 3 heavy secure |
| 7:6 | core_rev_subversion | Sub-version |
| 11:8 | imem_ports | Number of IMEM PIO ports |
| 15:12 | dmem_ports | Number of DMEM PIO ports |

#### 0x130 CPUCTL_ALIAS

| Bits | Field | Meaning |
|---|---|---|
| 1 | startcpu | Write 1 to start |

#### 0x148 TRACEIDX

| Bits | Field | Meaning |
|---|---|---|
| 7:0 | idx | Index to read (write) |
| 23:16 | count | Number of entries (read) |

#### 0x14c TRACEPC

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | pc | Program counter |

#### 0x180 IMEMC(0)

| Bits | Field | Meaning |
|---|---|---|
| 15:2 | offs | Word offset (byte offset; low 2 bits ignored) |
| 24 | aincw | Auto-increment on write |
| 25 | aincr | Auto-increment on read (unverified for IMEM; by analogy with DMEMC) |
| 28 | secure | Mark written blocks secure (HS code) |
| 31 | sec_busy | v1-v3 secret falcons: legacy init waits up to 2 s for this bit to clear before loading (meaning unverified) |

#### 0x184 IMEMD(0)

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | data | Next word |

#### 0x188 IMEMT(0)

| Bits | Field | Meaning |
|---|---|---|
| 15:0 | tag | Virtual block number (address >> 8) |

#### 0x1c0 DMEMC(0)

| Bits | Field | Meaning |
|---|---|---|
| 15:2 | offs | Byte offset |
| 24 | aincw | Auto-increment on write |
| 25 | aincr | Auto-increment on read |

#### 0x1c4 DMEMD(0)

| Bits | Field | Meaning |
|---|---|---|
| 31:0 | data | Next word |

#### 0x3c0 ENGINE (reset)

| Bits | Field | Meaning |
|---|---|---|
| 0 | reset | Write 1, wait 10 us, write 0 |

#### 0x3e8 INTR_RETRIGGER

| Bits | Field | Meaning |
|---|---|---|
| 0 | trigger | 1 |

#### 0x600 FBIF_TRANSCFG(0)

| Bits | Field | Meaning |
|---|---|---|
| 1:0 | target | 0 local FB, 1 coherent sysmem, 2 noncoherent sysmem |
| 2 | mem_type | 0 virtual (through bound instance), 1 physical |

#### 0x624 FBIF_CTL

| Bits | Field | Meaning |
|---|---|---|
| 7 | allow_phys_no_ctx | 1 = physical DMA without a bound context |

#### 0x668 BCR_CTRL (via PFALCON2 base)

| Bits | Field | Meaning |
|---|---|---|
| 0 | valid | Selection valid |
| 4 | core_select | 0 falcon, 1 RISC-V |
| 8 | br_fetch | Boot ROM fetch |

#### 0xac0 EMEMC(0)

| Bits | Field | Meaning |
|---|---|---|
| 7:2 | offs | Word offset in block |
| 15:8 | blk | 256-byte block |
| 24 | aincw | Auto-increment on write |
| 25 | aincr | Auto-increment on read |

## PFALCON2 window (GA102+ and the RISC-V capable falcons)

Base = falcon base + 0x1000 (SEC2, GSP, FSP) or + 0x1c00 (NVDEC on GA102).

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x180 | BROM_MOD_SEL | W | GA102+: signature algorithm for the boot ROM |
| 0x198 | BROM_CURR_UCODE_ID | W | Ucode ID of the HS image (from its metadata) |
| 0x19c | BROM_ENGIDMASK | W | Engine ID mask of the HS image |
| 0x210 | BROM_PARAADDR(0) | W | DMEM offset of the PKC signature |
| 0x240 | RISCV_CPUCTL (TU102) | R | TU102/GA100: bit 0 = RISC-V active |
| 0x2b4 | RISCV_IRQMASK (TU102/GA100) | RW | RISC-V interrupt mask |
| 0x2b8 | RISCV_IRQDEST (TU102/GA100) | RW | RISC-V interrupt routing |
| 0x388 | RISCV_CPUCTL (GA102+) | R | Bit 7 = active, bit 4 = halted |
| 0x528 | RISCV_IRQMASK (GA102+) | RW | RISC-V interrupt mask |
| 0x52c | RISCV_IRQDEST (GA102+) | RW | RISC-V interrupt routing |
| 0x668 | BCR_CTRL | RW | Core select (see main table) |

## Firmware queue head/tail registers (offset from the falcon base)

Queue index `i` comes from the RTOS init message.

| Falcon | Command queue head | Command queue tail | Message queue head | Message queue tail |
|---|---|---|---|---|
| PMU (GM20B/GP10B LS RTOS) | 0x4a0 + 4*i | 0x4b0 + 4*i | 0x4c8 | 0x4cc |
| SEC2 GP102..GV100 | 0xa00 + 8*i | 0xa04 + 8*i | 0xa30 + 8*i | 0xa34 + 8*i |
| SEC2 TU102, GA102 | 0xc00 + 8*i | 0xc04 + 8*i | 0xc80 + 8*i | 0xc84 + 8*i |
| FSP (GH100+, absolute) | 0x8f2c00 + 8*i | 0x8f2c04 + 8*i | 0x8f2c80 | 0x8f2c84 |

## PMU registers used by the nouveau fuc firmware (falcon I/O space, also at 0x10a000 + offset over BAR0)

Inside the falcon these are reached through the I/O space: on GT215 and GF100 the I/O address is the offset shifted left by 6;
on GF119 and later it is the offset itself.

| Offset | Name / use |
|---|---|
| 0x000 | INTR_TRIGGER |
| 0x004 | INTR_ACK |
| 0x008 | INTR: bit 1 WATCHDOG, bit 5 PAUSE (the host handler treats it as the UAS fault), bit 6 USER0 (SWGEN0), bit 7 USER1 (SWGEN1), bit 11 SUBINTR |
| 0x010 | INTR_EN_SET |
| 0x014 | INTR_EN_CLR |
| 0x01c | INTR_ROUTE |
| 0x02c | TIMER_LOW |
| 0x034 | WATCHDOG_TIME |
| 0x038 | WATCHDOG_ENABLE |
| 0x108 | CAPS |
| 0x164 | UAS_CONFIG |
| 0x168 | UAS_FAULT_ADDR |
| 0x16c | UAS_FAULT_STATUS (bit31 pending) |
| 0x450 | DSCRATCH (GK208+) |
| 0x5d0 | DSCRATCH (before GK208) |
| 0x4a0 | FIFO_PUT(0..3) = 0x4a0 + 4i |
| 0x4b0 | FIFO_GET(0..3) = 0x4b0 + 4i |
| 0x4c0 | FIFO_INTR |
| 0x4c4 | FIFO_INTR_EN |
| 0x4c8 | RFIFO_PUT |
| 0x4cc | RFIFO_GET |
| 0x4d0 | H2D (host-to-device queue base[15:0]/size[31:16]) |
| 0x4dc | D2H (device-to-host queue base/size) |
| 0x504 | COUNTER_MASK(slot) = 0x504 + 0x10*slot |
| 0x508 | COUNTER_COUNT(slot) = 0x508 + 0x10*slot |
| 0x50c | COUNTER_MODE(slot) = 0x50c + 0x10*slot |
| 0x580 | MUTEX (DMEM queue lock; host writes owner id 1..3 and reads back) |
| 0x688 | SUBINTR (bit 1 FIFO) |
| 0x78c | PGOB control (GK104/GK110/GK208) |
| 0x7a0 | MMIO_ADDR |
| 0x7a4 | MMIO_DATA |
| 0x7ac | MMIO_CTRL: op [1:0] (1 read, 2 write), byte mask [7:4], status [14:12] (0 idle), trigger bit 16 |
| 0x7c0 | OUTPUT (bit 2 FB_PAUSE) |
| 0x7c4 | INPUT |
| 0x7e0 | OUTPUT_SET |
| 0x7e4 | OUTPUT_CLR |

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
| SEC2 (bit 0) | 0x824140 + (ucode_id - 1) * 4 | 16, value in bits 15:0 |
| NVDEC (bit 2) | 0x824100 + (ucode_id - 1) * 4 | 16 |
| GSP (bit 10) | 0x8241c0 + (ucode_id - 1) * 4 | 16 |

The fuse version is the index of the highest set bit plus one (0 when the value is 0).

## Related system registers

| Register | Use |
|---|---|
| 0x000000 PMC_BOOT_0 | Chip ID; copied to falcon RM (0x084) after reset |
| 0x000200 PMC_ENABLE | Engine enables: GT215 PMU via 0x022210 bit 0; GF100+ PMU bit 13 (0x2000), MSPDEC bit 17, MSVLD bit 15, MSPPP bit 1, CE0 bit 6, CE1 bit 7 |
| 0x022210 | GT215 PMU reset (bit 0 toggled) |
| 0x100cd4 | GM200..TU1xx WPR query: write 2 then read start (bits 31:8 << 8); write 3 then read end (same decode, add 0x20000) |
| 0x1fa81c / 0x1fa820 | GA100+ WPR2 start / end, same decode as 0x100cd4 |
| 0x100cd0 | GP102 VPR: write 2, bit 4 of the read-back = scrub still needed |
| 0x1fa80c | TU102+ VPR: bit 4 = scrub still needed |
| 0x10a040 | GM200 devinit: host writes 0x5000 before running the VBIOS DEVINIT app on the PMU; bit 13 (0x2000) set when done |
