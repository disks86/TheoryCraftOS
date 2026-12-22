# Arm Mali Midgard: register reference

Companion to [MaliMidgard.md](MaliMidgard.md). All registers are 32 bits wide, little-endian, and must be accessed
with aligned 32-bit loads and stores. Offsets are from the start of the GPU register window (the first memory
resource of the device-tree node; 16 KiB covers every register below). 64-bit quantities are split into _LO/_HI
words; read them with the HI-LO-HI sequence described in the main document. Access: RO read-only, WO write-only
(reads return undefined data), RW read-write.

Sources: Linux panfrost (`panfrost_regs.h`) and Mesa, as listed in the main document, and Arm's own Midgard kernel driver,
kbase r18p0-01rel0 as shipped in the Rockchip vendor kernel (`rockchip-linux/drivers/gpu/arm/midgard/mali_midg_regmap.h`,
`mali_kbase_gpuprops.c`, `backend/gpu/*.c`; written "kbase" below). Facts taken only from kbase, or from the Bifrost kbase in
`rockchip-linux/drivers/gpu/arm/bifrost` ("Bifrost kbase": `hw_access/mali_kbase_hw_access_regmap.h`,
`hw_access/mali_kbase_hw_access_regmap_legacy.h`, `hw_access/regmap/mali_kbase_regmap_jm_macros.h`), say so. kbase reaches every register with 32-bit `readl`/`writel`
only, like panfrost.

## Register map: GPU control (0x0000-0x0FFF)

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x0000 | GPU_ID | RO | Product and revision identification (fields below) |
| 0x0004 | L2_FEATURES | RO | L2 cache geometry (fields below) |
| 0x0008 | SUSPEND_SIZE (Midgard) / CORE_FEATURES (Bifrost) | RO | kbase r18p0 names this register SUSPEND_SIZE (the size of a suspend buffer for fixed-function state), reads it at probe and passes it to user space without using it; for user-space ABIs older than 8.2 it reports 0 there, where those expected L3 cache information. Bifrost kbase and panfrost call the same offset CORE_FEATURES (shader-core variant). A Midgard driver needs neither |
| 0x000C | TILER_FEATURES | RO | Bits [5:0] log2 bin size in bytes (kbase; Mesa masks [4:0]); bits [11:8] max hierarchy levels |
| 0x0010 | MEM_FEATURES | RO | Bit 0 core groups are L2-coherent; bits [11:8] L2 slices minus 1 |
| 0x0014 | MMU_FEATURES | RO | Bits [7:0] virtual address bits; bits [15:8] physical address bits |
| 0x0018 | AS_PRESENT | RO | Bit n set = address space n implemented |
| 0x001C | JS_PRESENT | RO | Bit n set = job slot n implemented |
| 0x0020 | GPU_IRQ_RAWSTAT | RO | Unmasked GPU interrupt status (bits: GPU interrupt table) |
| 0x0024 | GPU_IRQ_CLEAR | WO | Write 1 to clear the corresponding RAWSTAT bit |
| 0x0028 | GPU_IRQ_MASK | RW | Bit set = interrupt enabled |
| 0x002C | GPU_IRQ_STATUS | RO | RAWSTAT AND MASK |
| 0x0030 | GPU_COMMAND | WO | GPU command (GPU command table) |
| 0x0034 | GPU_STATUS | RO | Status bits (fields below) |
| 0x0038 | LATEST_FLUSH_ID | RO | Flush-reduction ID; not used on Midgard (no flush reduction) |
| 0x003C | GPU_FAULT_STATUS | RO | Bits [7:0] exception type, [9:8] access type, [31:16] source id |
| 0x0040 | GPU_FAULT_ADDRESS_LO | RO | Faulting address, low 32 bits |
| 0x0044 | GPU_FAULT_ADDRESS_HI | RO | Faulting address, high 32 bits |
| 0x004C | AFBC_FEATURES | RO | Bifrost register; not part of the Midgard map (kbase r18p0 defines nothing at 0x04C and never reads it). Do not read it on Midgard; AFBC support follows the architecture (v5) |
| 0x0050 | PWR_KEY | WO | Write 0x2968A819 to unlock PWR_OVERRIDE0/1 |
| 0x0054 | PWR_OVERRIDE0 | RW | Power manager override (implementation specific) |
| 0x0058 | PWR_OVERRIDE1 | RW | Power manager override (implementation specific) |
| 0x0060 | PRFCNT_BASE_LO | RW | Performance counter dump GPU VA, low (must be mapped in the AS chosen in PRFCNT_CONFIG) |
| 0x0064 | PRFCNT_BASE_HI | RW | Performance counter dump GPU VA, high |
| 0x0068 | PRFCNT_CONFIG | RW | Bits [3:0] mode (0 off, 1 manual, 2 tile); bits [7:4] AS; bits [9:8] set select |
| 0x006C | PRFCNT_JM_EN | RW | Counter enable mask for the job manager block |
| 0x0070 | PRFCNT_SHADER_EN | RW | Counter enable mask for shader core blocks |
| 0x0074 | PRFCNT_TILER_EN | RW | Counter enable mask for the tiler block |
| 0x007C | PRFCNT_MMU_L2_EN | RW | Counter enable mask for the MMU/L2 blocks |
| 0x0090 | CYCLE_COUNT_LO | RO | GPU cycle counter (runs after CYCLE_COUNT_START), low |
| 0x0094 | CYCLE_COUNT_HI | RO | GPU cycle counter, high |
| 0x0098 | TIMESTAMP_LO | RO | System timestamp, low |
| 0x009C | TIMESTAMP_HI | RO | System timestamp, high |
| 0x00A0 | THREAD_MAX_THREADS | RO | Maximum threads per core (0 = use 256) |
| 0x00A4 | THREAD_MAX_WORKGROUP_SIZE | RO | Maximum threads in one workgroup (0 = use THREAD_MAX_THREADS) |
| 0x00A8 | THREAD_MAX_BARRIER_SIZE | RO | Maximum threads waiting at one barrier |
| 0x00AC | THREAD_FEATURES | RO | Bits [15:0] registers per core; tasks per core in [23:16] (kbase) or [31:24] (Mesa); fields below |
| 0x00B0 | TEXTURE_FEATURES_0 | RO | Bit n set = compressed Format enum value n is supported |
| 0x00B4 | TEXTURE_FEATURES_1 | RO | Bit n set = Format enum value 32 + n is supported (kbase: support flags for format indices 32 to 63) |
| 0x00B8 | TEXTURE_FEATURES_2 | RO | Bit n set = Format enum value 64 + n is supported (formats 64..95) |
| 0x00BC | TEXTURE_FEATURES_3 | RO | Bifrost kbase: support flags for texture orders (layouts); the Midgard kbase reads only TEXTURE_FEATURES_0..2 (three registers), so treat it as absent on Midgard |
| 0x00C0 | JS0_FEATURES | RO | Job types slot 0 accepts (JSn_FEATURES fields below) |
| 0x00C4 | JS1_FEATURES | RO | Job types slot 1 accepts |
| 0x00C8 | JS2_FEATURES | RO | Job types slot 2 accepts |
| 0x00CC | JS3_FEATURES.. | RO | 0x0C0 + 4n for n up to 15; only present slots are meaningful |
| 0x0100 | SHADER_PRESENT_LO | RO | Bit n = shader core n exists (cores may be sparse) |
| 0x0104 | SHADER_PRESENT_HI | RO |  |
| 0x0110 | TILER_PRESENT_LO | RO | Tiler units present (1 on Midgard) |
| 0x0114 | TILER_PRESENT_HI | RO |  |
| 0x0120 | L2_PRESENT_LO | RO | One bit per L2 slice / core group |
| 0x0124 | L2_PRESENT_HI | RO |  |
| 0x0140 | SHADER_READY_LO | RO | Cores powered and ready |
| 0x0144 | SHADER_READY_HI | RO |  |
| 0x0150 | TILER_READY_LO | RO |  |
| 0x0154 | TILER_READY_HI | RO |  |
| 0x0160 | L2_READY_LO | RO |  |
| 0x0164 | L2_READY_HI | RO |  |
| 0x0180 | SHADER_PWRON_LO | WO | Write a bitmap to request power-up |
| 0x0184 | SHADER_PWRON_HI | WO |  |
| 0x0190 | TILER_PWRON_LO | WO |  |
| 0x0194 | TILER_PWRON_HI | WO |  |
| 0x01A0 | L2_PWRON_LO | WO |  |
| 0x01A4 | L2_PWRON_HI | WO |  |
| 0x01C0 | SHADER_PWROFF_LO | WO | Write a bitmap to request power-down |
| 0x01C4 | SHADER_PWROFF_HI | WO |  |
| 0x01D0 | TILER_PWROFF_LO | WO |  |
| 0x01D4 | TILER_PWROFF_HI | WO |  |
| 0x01E0 | L2_PWROFF_LO | WO |  |
| 0x01E4 | L2_PWROFF_HI | WO |  |
| 0x0200 | SHADER_PWRTRANS_LO | RO | Bit set while that unit is changing power state |
| 0x0204 | SHADER_PWRTRANS_HI | RO |  |
| 0x0210 | TILER_PWRTRANS_LO | RO |  |
| 0x0214 | TILER_PWRTRANS_HI | RO |  |
| 0x0220 | L2_PWRTRANS_LO | RO |  |
| 0x0224 | L2_PWRTRANS_HI | RO |  |
| 0x0240 | SHADER_PWRACTIVE_LO | RO | Bit set while that unit is busy |
| 0x0244 | SHADER_PWRACTIVE_HI | RO |  |
| 0x0250 | TILER_PWRACTIVE_LO | RO |  |
| 0x0254 | TILER_PWRACTIVE_HI | RO |  |
| 0x0260 | L2_PWRACTIVE_LO | RO |  |
| 0x0264 | L2_PWRACTIVE_HI | RO |  |
| 0x0300 | COHERENCY_FEATURES | RO | Bifrost-era register; Midgard has none: assume only ACE-Lite (bit 0) |
| 0x0304 | COHERENCY_ENABLE | RW | Bifrost-era; do not write on Midgard |
| 0x0310 | THREAD_TLS_ALLOC | RO | Bifrost register (threads per core needing TLS). Not in the Midgard map: kbase r18p0 neither defines nor reads it; use THREAD_MAX_THREADS |
| 0x0E00 | STACK_PRESENT_LO | RO | Core stacks (Bifrost). kbase r18p0 reads it at probe on every GPU but keeps the value only when built with its core-stack option (a Bifrost feature), otherwise it records 0; a Midgard driver ignores it |
| 0x0E04 | STACK_PRESENT_HI | RO |  |
| 0x0E10 | STACK_READY_LO | RO |  |
| 0x0E20 | STACK_PWRON_LO | WO |  |
| 0x0E30 | STACK_PWROFF_LO | WO |  |
| 0x0E40 | STACK_PWRTRANS_LO | RO |  |
| 0x0F00 | JM_CONFIG | RW | Implementation specific job manager configuration |
| 0x0F04 | SHADER_CONFIG | RW | Implementation specific shader core configuration |
| 0x0F08 | TILER_CONFIG | RW | Implementation specific tiler configuration |
| 0x0F0C | L2_MMU_CONFIG | RW | Implementation specific L2/MMU configuration |

## Register map: job control (0x1000-0x1FFF)

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x1000 | JOB_IRQ_RAWSTAT | RO | Bit j: slot j finished a chain; bit 16+j: slot j failed |
| 0x1004 | JOB_IRQ_CLEAR | WO | Write 1 to clear; also latches JOB_IRQ_JS_STATE |
| 0x1008 | JOB_IRQ_MASK | RW | Interrupt enable, same layout |
| 0x100C | JOB_IRQ_STATUS | RO | RAWSTAT AND MASK |
| 0x1010 | JOB_IRQ_JS_STATE | RO | Bit j: slot j's current chain is active; bit 16+j: slot j's NEXT registers hold a queued chain (snapshot taken at the last CLEAR write; kbase) |
| 0x1014 | JOB_IRQ_THROTTLE | RW | Number of GPU cycles by which delivery of the job interrupt to the CPU is delayed; JOB_IRQ_STATUS itself is not delayed (kbase). Neither kbase nor panfrost writes it; leave the reset value |

Per-slot registers: base 0x1800 + 0x80 * n for slot n (n = 0, 1, 2 on Midgard; JS_PRESENT says which exist).

| Slot offset | JS0 | JS1 | JS2 | Name | Access | Description |
|---|---|---|---|---|---|---|
| +0x00 | 0x1800 | 0x1880 | 0x1900 | JS_HEAD_LO | RO | GPU VA of the job the slot is executing (current); low |
| +0x04 | 0x1804 | 0x1884 | 0x1904 | JS_HEAD_HI | RO |  |
| +0x08 | 0x1808 | 0x1888 | 0x1908 | JS_TAIL_LO | RO | GPU VA where a stopped chain resumes; low |
| +0x0C | 0x180C | 0x188C | 0x190C | JS_TAIL_HI | RO |  |
| +0x10 | 0x1810 | 0x1890 | 0x1910 | JS_AFFINITY_LO | RO | Shader core mask of the current chain; low |
| +0x14 | 0x1814 | 0x1894 | 0x1914 | JS_AFFINITY_HI | RO |  |
| +0x18 | 0x1818 | 0x1898 | 0x1918 | JS_CONFIG | RO | Configuration of the current chain |
| +0x1C | 0x181C | 0x189C | 0x191C | JS_XAFFINITY | RO | Extended affinity of the current chain (parts with the XAFFINITY feature: v5; fields below) |
| +0x20 | 0x1820 | 0x18A0 | 0x1920 | JS_COMMAND | WO | Command for the current chain (stop commands) |
| +0x24 | 0x1824 | 0x18A4 | 0x1924 | JS_STATUS | RO | Exception code of the current/last chain (exception table) |
| +0x40 | 0x1840 | 0x18C0 | 0x1940 | JS_HEAD_NEXT_LO | RW | GPU VA of the first job of the next chain; low |
| +0x44 | 0x1844 | 0x18C4 | 0x1944 | JS_HEAD_NEXT_HI | RW |  |
| +0x50 | 0x1850 | 0x18D0 | 0x1950 | JS_AFFINITY_NEXT_LO | RW | Shader core mask for the next chain; low |
| +0x54 | 0x1854 | 0x18D4 | 0x1954 | JS_AFFINITY_NEXT_HI | RW |  |
| +0x58 | 0x1858 | 0x18D8 | 0x1958 | JS_CONFIG_NEXT | RW | Configuration for the next chain |
| +0x5C | 0x185C | 0x18DC | 0x195C | JS_XAFFINITY_NEXT | RW | Extended affinity for the next chain (kbase; Bifrost kbase lists it at the same offset). Neither kbase r18p0 nor panfrost writes it |
| +0x60 | 0x1860 | 0x18E0 | 0x1960 | JS_COMMAND_NEXT | RW | Write START to queue the NEXT chain; reads non-zero while queued |
| +0x70 | 0x1870 | 0x18F0 | 0x1970 | JS_FLUSH_ID_NEXT | RW | Flush ID for flush reduction (not on Midgard) |

## Register map: MMU (0x2000-0x2FFF)

| Offset | Name | Access | Description |
|---|---|---|---|
| 0x2000 | MMU_IRQ_RAWSTAT | RO | Bit n: page fault in AS n; bit 16+n: bus error in AS n |
| 0x2004 | MMU_IRQ_CLEAR | WO | Write 1 to clear |
| 0x2008 | MMU_IRQ_MASK | RW | Interrupt enable |
| 0x200C | MMU_IRQ_STATUS | RO | RAWSTAT AND MASK |

Per-address-space registers: base 0x2400 + 0x40 * n for AS n (AS_PRESENT says which exist; Midgard parts
have up to 8, typically 4 or 8).

| AS offset | AS0 | AS1 | AS2 | AS3 | Name | Access | Description |
|---|---|---|---|---|---|---|---|
| +0x00 | 0x2400 | 0x2440 | 0x2480 | 0x24C0 | AS_TRANSTAB_LO | RW | Page table base and walk attributes (LPAE fields), low |
| +0x04 | 0x2404 | 0x2444 | 0x2484 | 0x24C4 | AS_TRANSTAB_HI | RW |  |
| +0x08 | 0x2408 | 0x2448 | 0x2488 | 0x24C8 | AS_MEMATTR_LO | RW | Eight 8-bit memory attribute entries, selected by the PTE AttrIndx; low |
| +0x0C | 0x240C | 0x244C | 0x248C | 0x24CC | AS_MEMATTR_HI | RW |  |
| +0x10 | 0x2410 | 0x2450 | 0x2490 | 0x24D0 | AS_LOCKADDR_LO | RW | Lock region: base address OR (log2(size) - 1) in bits [5:0]; low |
| +0x14 | 0x2414 | 0x2454 | 0x2494 | 0x24D4 | AS_LOCKADDR_HI | RW |  |
| +0x18 | 0x2418 | 0x2458 | 0x2498 | 0x24D8 | AS_COMMAND | WO | Address space command (AS command table) |
| +0x1C | 0x241C | 0x245C | 0x249C | 0x24DC | AS_FAULTSTATUS | RO | Fault status (fields below) |
| +0x20 | 0x2420 | 0x2460 | 0x24A0 | 0x24E0 | AS_FAULTADDRESS_LO | RO | Faulting GPU VA, low |
| +0x24 | 0x2424 | 0x2464 | 0x24A4 | 0x24E4 | AS_FAULTADDRESS_HI | RO |  |
| +0x28 | 0x2428 | 0x2468 | 0x24A8 | 0x24E8 | AS_STATUS | RO | Bit 0 AS_ACTIVE: a command is still executing |
| +0x30 | 0x2430 | 0x2470 | 0x24B0 | 0x24F0 | AS_TRANSCFG_LO | RW | Only on parts with the AArch64 MMU feature (Bifrost and later; no Midgard part has it). kbase r18p0 writes it only on such parts; panfrost writes 0 on every part. Do not write it on Midgard (no source says whether the offset is decoded there) |
| +0x34 | 0x2434 | 0x2474 | 0x24B4 | 0x24F4 | AS_TRANSCFG_HI | RW | Bifrost only |
| +0x38 | 0x2438 | 0x2478 | 0x24B8 | 0x24F8 | AS_FAULTEXTRA_LO | RO | Bifrost only |
| +0x3C | 0x243C | 0x247C | 0x24BC | 0x24FC | AS_FAULTEXTRA_HI | RO | Bifrost only |

## Field definitions

### GPU_ID (0x0000)

| Bits | Field | Meaning |
|---|---|---|
| [31:16] | PRODUCT_ID | Product id (per-chip table in the main document). Midgard ids are 0x6956 (T604/T600, treated as 0x0600), 0x0620, 0x0720, 0x0750, 0x0820, 0x0830, 0x0860, 0x0880 |
| [15:12] | VERSION_MAJOR | Revision rN |
| [11:4] | VERSION_MINOR | Revision pN |
| [3:0] | VERSION_STATUS | Release status (0 for most production parts) |

Products are matched by comparing PRODUCT_ID against the table; if PRODUCT_ID has any bit of 0xF000 set, compare
only the bits in 0xF00F (Bifrost-style ids). The revision key used for erratum lookup is bits [15:0]: walking the
model's revision entries in order, an exact match wins at once; otherwise the last entry equal to the key with its
status nibble cleared is used (main document, 1.2). That is mainline's rule; Arm's kbase requires an exact match of the
whole GPU_ID against its own revision table ([MaliMidgard.Errata.md](MaliMidgard.Errata.md)).

### GPU interrupt bits (GPU_IRQ_RAWSTAT/CLEAR/MASK/STATUS)

| Bit | Name | Meaning |
|---|---|---|
| 0 | GPU_FAULT | A GPU fault was recorded in GPU_FAULT_STATUS/ADDRESS |
| 7 | MULTIPLE_GPU_FAULTS | More than one fault occurred before the first was cleared |
| 8 | RESET_COMPLETED | A SOFT_RESET or HARD_RESET finished |
| 9 | POWER_CHANGED_SINGLE | One power domain changed state |
| 10 | POWER_CHANGED_ALL | All requested power transitions finished |
| 16 | PRFCNT_SAMPLE_COMPLETED | A PRFCNT_SAMPLE dump finished |
| 17 | CLEAN_CACHES_COMPLETED | A CLEAN_CACHES or CLEAN_INV_CACHES finished |

All-bits mask used to clear everything: 0x00030781.

### GPU_COMMAND (0x0030)

| Value | Command | Effect |
|---|---|---|
| 0x00 | NOP | Nothing |
| 0x01 | SOFT_RESET | Reset the GPU after letting outstanding bus transactions drain; raises RESET_COMPLETED |
| 0x02 | HARD_RESET | Immediate reset; use only when SOFT_RESET does not complete |
| 0x03 | PRFCNT_CLEAR | Zero all performance counters |
| 0x04 | PRFCNT_SAMPLE | Write all enabled counters to PRFCNT_BASE; raises PRFCNT_SAMPLE_COMPLETED |
| 0x05 | CYCLE_COUNT_START | Start CYCLE_COUNT (and make TIMESTAMP valid) |
| 0x06 | CYCLE_COUNT_STOP | Stop CYCLE_COUNT |
| 0x07 | CLEAN_CACHES | Write back dirty L2 lines; raises CLEAN_CACHES_COMPLETED |
| 0x08 | CLEAN_INV_CACHES | Write back and invalidate the L2; raises CLEAN_CACHES_COMPLETED |
| 0x09 | SET_PROTECTED_MODE | Enter protected mode (kbase; only on parts with the protected-mode feature, which no Midgard part in kbase r18p0 has) |

CYCLE_COUNT_START starts both the cycle counter and the propagation of the system timestamp; TIMESTAMP_LO/HI only
advance while a CYCLE_COUNT_START is in force (kbase reference counts its own users and issues CYCLE_COUNT_STOP when the
last one leaves).

### GPU_STATUS (0x0034)

| Bit | Field | Meaning |
|---|---|---|
| 0 | GPU_ACTIVE | Panfrost name; the GPU is executing |
| 2 | PRFCNT_ACTIVE | Performance counters are enabled or a dump is in progress (kbase) |
| 6 | CYCLE_COUNT_ACTIVE | The cycle counter runs (Bifrost kbase only; the Midgard kbase does not define it) |
| 7 | PROTECTED_MODE_ACTIVE | The GPU is in protected mode (kbase) |
| 8 | GPU_DBG_ENABLED | The DBGEN input is high (Bifrost kbase only) |

kbase does not poll bit 2 (it waits for PRFCNT_SAMPLE_COMPLETED); it reads bit 7 only on protected-mode parts. The other bits are not described by any source.

### TEXTURE_FEATURES_0..2 (0x00B0-0x00B8)

One bit per Format enum value (main document, section 11): TEXTURE_FEATURES_k bit n set means format 32k + n can be
sampled. kbase only passes the three words to user space; Mesa's panfrost Midgard path does not read them.

### JSn_FEATURES (0x00C0 + 4n)

| Bit | Job type accepted |
|---|---|
| 1 | NULL |
| 2 | SET_VALUE (write value) |
| 3 | CACHE_FLUSH |
| 4 | COMPUTE |
| 5 | VERTEX |
| 6 | GEOMETRY |
| 7 | TILER |
| 8 | FUSED |
| 9 | FRAGMENT |

Bit numbers equal the job type codes of the job header (kbase `JS_FEATURE_*`). Bit 0 is not described.

### GPU_FAULT_STATUS (0x003C) and AS_FAULTSTATUS (AS + 0x1C)

| Bits | Field | Meaning |
|---|---|---|
| [7:0] | EXCEPTION_TYPE | Exception code (table below) |
| [9:8] | ACCESS_TYPE | 0 atomic (or unknown on older parts), 1 execute, 2 read, 3 write |
| 10 | DECODER_FAULT | 1 = fault raised by the address decoder, 0 = by the slave (AS_FAULTSTATUS) |
| [31:16] | SOURCE_ID | Internal id of the requesting unit |

The exception code's bits [5:3] give the MMU fault subclass (kbase): 0 translation, 1 permission, 2 translation-table bus
fault, 3 access flag, 4 address size, 5 memory attributes; bits [2:0] then give the table level. SOURCE_ID values are not
listed by any source. kbase uses one value: in the exception status word of a job header (word 0, bits [31:16]) source id
0x03 identifies the unit that reads the polygon list, which it uses to recognise errata 11020 and 11024 (main document, section 16).

### PRFCNT_CONFIG (0x0068)

| Bits | Field | Meaning |
|---|---|---|
| [3:0] | MODE | 0 off; 1 manual (counters written out only on PRFCNT_SAMPLE); 2 tile (counters written out each time a tile finishes rendering, kbase). No driver uses mode 2 |
| [7:4] | AS | Address space used to translate PRFCNT_BASE |
| [9:8] | SETSEL | Counter set select (Bifrost; write 0 on Midgard) |

### THREAD_FEATURES (0x00AC)

The two sources disagree on this register.

kbase (Arm's driver for Midgard and Bifrost job-manager parts, `mali_kbase_gpuprops.c`):

| Bits | Field | Meaning |
|---|---|---|
| [15:0] | MAX_REGISTERS | Work registers per core; kbase uses 1024 (0x400) if the field reads 0 |
| [23:16] | MAX_TASK_QUEUE | Tasks per core; kbase uses 4 if 0 |
| [29:24] | MAX_THREAD_GROUP_SPLIT | Thread-group split levels; kbase uses 10 if 0 |
| [31:30] | IMPLEMENTATION_TECHNOLOGY | 0 not specified, 1 silicon, 2 FPGA, 3 Arm software model |

Mesa panfrost (`panfrost_kmod` property query, `pan_props.c`) takes the tasks-per-core count from bits [31:24], which is
the layout of the later CSF parts, and uses the same value for its thread-local storage sizing (main document, 15.1). A Midgard driver should follow kbase,
which is the layout of the register on job-manager parts. When the register reads 0, kbase uses its three defaults above and Mesa
assumes four registers per thread (registers per core = 4 x threads per core) on v4 and v5; when THREAD_MAX_THREADS,
THREAD_MAX_WORKGROUP_SIZE or THREAD_MAX_BARRIER_SIZE reads 0, kbase uses 256 for it.

### L2_FEATURES / TILER_FEATURES / MEM_FEATURES / MMU_FEATURES

| Register | Bits | Meaning |
|---|---|---|
| L2_FEATURES | [7:0] | log2(cache line size in bytes) (kbase) |
| L2_FEATURES | [15:8] | Associativity (kbase) |
| L2_FEATURES | [23:16] | log2(cache size in bytes) (kbase) |
| L2_FEATURES | [31:24] | log2(external bus width in bits) (kbase; Mesa `pan_props.c` reads [27:24], which gives the same value for widths up to 2^15) |
| TILER_FEATURES | [5:0] | log2(bin size in bytes) (kbase, 6 bits; Mesa masks 5 bits; Mesa's comment gives 9, 512 bytes, as the old default) |
| TILER_FEATURES | [11:8] | Maximum active hierarchy levels (default 8) |
| MEM_FEATURES | 0 | GROUPS_L2_COHERENT: the shader cores that share an L2 slice are coherent with each other through it, so a coherent group is the set of cores of one L2 slice (L2_PRESENT bits mark where each group starts); when 0, kbase treats every shader core as a coherent group of its own (kbase `mali_kbase_gpuprops.c`) |
| MEM_FEATURES | [11:8] | Number of L2 slices minus 1 (field added with the T760; earlier parts read 0, one slice) |
| MMU_FEATURES | [7:0] | Virtual address bits (input to the MMU) |
| MMU_FEATURES | [15:8] | Physical address bits (output; use as the DMA mask) |

### JM_CONFIG (0x0F00)

| Bits | Field | Meaning |
|---|---|---|
| 0 | TIMESTAMP_OVERRIDE | Implementation specific |
| 1 | CLOCK_GATE_OVERRIDE | Keep the job manager clock running |
| 2 | JOB_THROTTLE_ENABLE | Enable job throttling |
| [8:3] | JOB_THROTTLE_LIMIT | Throttle limit, maximum 0x3F. T860 and T880 with revision >= r2p0 need the register written as 0x3F << 3 (limit 0x3F, throttling bit left clear) |
| [3:2] | FORCE_COHERENCY_FEATURES | Bifrost G71 only (overlaps bits 2-3 above); not for Midgard |
| [21:16] | IDVS_GROUP_SIZE | Bifrost IDVS group size; not for Midgard |

kbase writes JM_CONFIG after every reset. On T860 and T880 at r2p0 or later it builds the value from a four-entry device
tree property `jm_config` (timestamp override, clock gate override, throttle enable, throttle limit; each of the first three
sets its bit when non-zero, the limit is clamped to 63) and, without the property, uses 0, 0, 0, 63, which gives
0x3F << 3 = 0x1F8. On every other Midgard part it writes back the value it read.

### SHADER_CONFIG (0x0F04)

kbase computes SHADER_CONFIG from the rules below and writes it after every reset; if no rule applies it writes back
the value it read.

| Bit | Field | Set when |
|---|---|---|
| 3 | ALT_COUNTERS | Select the secondary hardware counter set (kbase sets it only when built with the secondary counter set option, and only for Midgard-format GPU ids). The secondary set's counter names are not in any source |
| 4 | OVERRIDE_FWD_PIXEL_KILL | Never set by kbase or panfrost; its effect is not described |
| 6 | SDC_DISABLE_OQ_DISCARD | Erratum 10327 |
| 16 | LS_PAUSEBUFFER_DISABLE / LS_ALLOW_ATTR_TYPES | Errata 8443 or 11035 (pause-buffer meaning); also set for product ids 0x750 to 0x880 (T760 to T880) when GPUCORE_1619 is absent (attribute-type meaning). The same bit carries both names |
| 17 | TLS_HASH_ENABLE | Bifrost TLS hashing feature only |
| 18 | LS_ATTR_CHECK_DISABLE | Product id below 0x750, or the T600 id 0x6956 (T600, T620, T720), when GPUCORE_1619 is absent |
| 25 | ENABLE_TEXGRD_FLAGS | Erratum 10797 |
| 29 | VAR_ALGORITHM | Bifrost erratum TTRX_2968 only |

### TILER_CONFIG (0x0F08)

| Bit | Field | Set when |
|---|---|---|
| 0 | TC_CLOCK_GATE_OVERRIDE | Erratum T76X_3953 (T760 and later Midgard). Read-modify-write: keep the other bits |

### L2_MMU_CONFIG (0x0F0C)

| Bits | Field | Meaning |
|---|---|---|
| 23 | ALLOW_SNOOP_DISPARITY | kbase sets it when the GPU is connected with full ACE coherency; its effect is not described |
| [25:24] | LIMIT_EXTERNAL_READS | Limit on AXI read IDs: 0 all 32 IDs (5 ID bits, no limit), 1 four IDs (one eighth), 2 eight IDs (one quarter), 3 sixteen IDs (one half) |
| [27:26] | LIMIT_EXTERNAL_WRITES | Same encoding for AXI write IDs |

Panfrost does not write L2_MMU_CONFIG on Midgard. kbase reads it, replaces both limit fields with the platform's limits
(default 0, no limit), sets ALLOW_SNOOP_DISPARITY when ACE coherency is in use, and writes it back after every reset
(`backend/gpu/mali_kbase_pm_driver.c`, `mali_kbase_config_defaults.h`). With the defaults on a non-coherent system this
only clears the two limit fields, so leaving the reset value is equivalent unless the platform firmware set a limit.

### JOB_IRQ_* (0x1000-0x100C) and JOB_IRQ_JS_STATE (0x1010)

| Bits | Meaning |
|---|---|
| [15:0] | Bit j: slot j completed a chain (DONE) |
| [31:16] | Bit 16+j: slot j stopped with an exception; JS_STATUS holds the code (FAILED) |

Enable mask for three slots: 0x00070007. JOB_IRQ_JS_STATE has the same layout: bit j set means slot j's current
chain is still active, bit 16+j set means slot j's NEXT registers still hold a queued chain (kbase). When both read 0
the slot has neither a running nor a queued chain. kbase reads the register right after writing JOB_IRQ_CLEAR for the slot's
bits and relies on that write updating the snapshot atomically. kbase counts finished chains on slot j as (chains it submitted) minus bit j minus bit 16+j.

### JS_XAFFINITY / JS_XAFFINITY_NEXT (slot + 0x1C / + 0x5C)

| Bit | Field | Meaning |
|---|---|---|
| 0 | XAFFINITY_ENABLE | Use the extended affinity fields below |
| 8 | TILER_ENABLE | The chain may use the tiler |
| 16 | CACHE_ENABLE | The chain may use the L2 |

Only on parts with the XAFFINITY feature (T760 and later Midgard). kbase never writes these registers; on such parts the
tiler is enabled by default, so a tiler-only chain may be started with JS_AFFINITY_NEXT = 0. Without the feature a
chain that uses the tiler must include shader core 0 in its affinity (kbase `mali_kbase_js_affinity.c`).

### JS_CONFIG / JS_CONFIG_NEXT (slot + 0x18 / + 0x58)

| Bits | Field | Meaning |
|---|---|---|
| [3:0] | ADDRESS_SPACE | AS number the chain runs in |
| [9:8] | START_FLUSH | Cache maintenance before the chain: 0 none, 1 clean, 3 clean and invalidate |
| 10 | START_MMU | Invalidate the MMU TLBs before the chain (erratum 10649 parts) |
| 11 | JOB_CHAIN_FLAG | Tag that lets SOFT_STOP_n/HARD_STOP_n pick the chain (v5 job-chain disambiguation) |
| [13:12] | END_FLUSH | Cache maintenance after the chain: 0 none, 1 clean, 3 clean and invalidate |
| 14 | ENABLE_FLUSH_REDUCTION | Bifrost only |
| 15 | DISABLE_DESCRIPTOR_WR_BK | Do not write status back into job headers; kbase sets it only for chains run in protected mode |
| [23:16] | THREAD_PRIORITY | Shader thread priority, starting at bit 16. kbase writes 8 and calls it medium priority; panfrost also writes 8. No source gives the field's width or the meaning of other values; the table shows the bits up to the next defined field |

### JS_COMMAND / JS_COMMAND_NEXT (slot + 0x20 / + 0x60)

| Value | Command | Meaning |
|---|---|---|
| 0x0 | NOP | Cancel (written to COMMAND_NEXT it removes a queued chain) |
| 0x1 | START | Start the chain described by the NEXT registers (COMMAND_NEXT only) |
| 0x2 | SOFT_STOP | Stop at a job boundary; status becomes STOPPED and JS_TAIL holds the resume point |
| 0x3 | HARD_STOP | Stop as soon as possible; status becomes TERMINATED |
| 0x4 | SOFT_STOP_0 | SOFT_STOP only if the running chain has JOB_CHAIN_FLAG = 0 |
| 0x5 | HARD_STOP_0 | HARD_STOP only if JOB_CHAIN_FLAG = 0 |
| 0x6 | SOFT_STOP_1 | SOFT_STOP only if JOB_CHAIN_FLAG = 1 |
| 0x7 | HARD_STOP_1 | HARD_STOP only if JOB_CHAIN_FLAG = 1 |

Commands 4-7 exist only on parts with job-chain disambiguation (v5: T760 and later).

### AS_COMMAND (AS + 0x18)

| Value | Command | Meaning |
|---|---|---|
| 0x0 | NOP | |
| 0x1 | UPDATE | Load TRANSTAB and MEMATTR into every MMU (activate the AS) |
| 0x2 | LOCK | Lock the region in AS_LOCKADDR (stall translations in it) |
| 0x3 | UNLOCK | Flush TLB entries in the locked region and unlock |
| 0x4 | FLUSH_PT | Flush the L2, then flush TLBs for the locked region and unlock (called FLUSH on T600) |
| 0x5 | FLUSH_MEM | Wait for outstanding accesses, flush L1 and L2, flush TLBs for the region and unlock |

### AS_TRANSTAB (AS + 0x00, Mali LPAE format)

| Bits | Field | Meaning |
|---|---|---|
| [1:0] | ADRMODE | 0 unmapped (every access faults; kbase disables an address space by writing TRANSTAB with this mode), 2 identity, 3 translate through tables. 1 is not defined |
| 2 | READ_INNER | Table walks are inner-cacheable reads (always set) |
| 4 | SHARE_OUTER | Table walks are outer-shareable (set when the walk is IO-coherent) |
| [63:12] | BASE | Physical address of the level-0 table (4 KiB aligned) |

### AS_MEMATTR (AS + 0x08)

Eight 8-bit entries; entry i is bits [8i+7:8i] and is selected by PTE AttrIndx = i. The encodings used on Midgard
(Mali LPAE format) are:

The two drivers program different values.

Mainline Linux (panfrost through `io-pgtable-arm` ARM_MALI_LPAE format):

| Entry | Value | Use |
|---|---|---|
| 0 | 0x88 | Implementation-defined caching policy; used for "non-cacheable" mappings (Mali has no true non-cacheable type) |
| 1 | 0x8D | Write-allocate cacheable; used for cacheable mappings |
| 2 | 0x88 | Same as entry 0; reserved for device mappings, which a GPU driver never needs |
| 3-7 | 0x00 | Unused |

Full register value: 0x0000000000888D88.

kbase r18p0 in LPAE mode (`mali_midg_regmap.h`, `mali_kbase_mmu_mode_lpae.c`):

| Entry | Value | kbase name | Use in kbase |
|---|---|---|---|
| 0 | 0x48 | IMPL_DEF_CACHE_POLICY | Default index for allocations without a cache attribute |
| 1 | 0x4F | FORCE_TO_CACHE_ALL | Not used for mappings |
| 2 | 0x4D | WRITE_ALLOC | Normal GPU memory |
| 3 | 0x88 | OUTER_IMPL_DEF | Default index when the GPU is ACE coherent |
| 4 | 0x8D | OUTER_WA | Coherent memory shared with the CPU over ACE |
| 5-7 | 0x00 | | Unused |

Full register value: 0x0000008D884D4F48. In kbase's naming the low nibble chooses the policy (0x8 implementation
defined, 0xD write-allocate, 0xF force cache all) and the high nibble 0x4 or 0x8 selects inner-only or outer attributes,
with 0x88 and 0x8D the outer forms; no source decodes the individual bits further. The mainline driver uses only the
outer forms 0x88 and 0x8D and works on every Midgard part it supports; kbase's choice of 0x4D for normal memory is
equally valid on the same hardware. A new driver can follow mainline.

LPAE page-table entries (kbase `mali_kbase_mmu_mode_lpae.c`, agreeing with `io-pgtable-arm`): bits [1:0] are 3 for a
table entry at levels 0 to 2, 1 for a page at level 3 (kbase calls it ATE), 2 for an invalid entry; bits [4:2] the
MEMATTR index, bit 6 read permission, bit 7 write permission, bits [9:8] shareability (2 inner and outer shareable,
3 inner shareable), bit 10 access flag, bit 54 execute never. kbase maps only 4 KiB level-3 pages and never block
entries.

### AS_LOCKADDR (AS + 0x10)

| Bits | Field | Meaning |
|---|---|---|
| [5:0] | SIZE | log2(region size in bytes) minus 1; minimum region 32 KiB (value 14) |
| [63:12] | BASE | Region base, aligned down to the region size |

## Exception codes (JS_STATUS, job header word 0, FAULT_STATUS [7:0])

Codes up to 0x3F are status values; codes above 0x3F are faults.

| Code | Name | Class | Notes |
|---|---|---|---|
| 0x00 | NOT_STARTED / OK | status | No exception |
| 0x01 | DONE | status | Chain completed |
| 0x02 | INTERRUPTED | status |  |
| 0x03 | STOPPED | status | Soft-stopped; resume from JS_TAIL |
| 0x04 | TERMINATED | status | Hard-stopped; chain abandoned |
| 0x05 | KABOOM | status |  |
| 0x06 | EUREKA | status |  |
| 0x08 | ACTIVE | status | Slot still running |
| 0x40 | JOB_CONFIG_FAULT | job fault | Invalid job descriptor contents |
| 0x41 | JOB_POWER_FAULT | job fault | Job needs a unit that is powered off |
| 0x42 | JOB_READ_FAULT | job fault | Bus read error fetching descriptors |
| 0x43 | JOB_WRITE_FAULT | job fault | Bus write error writing descriptors |
| 0x44 | JOB_AFFINITY_FAULT | job fault | Affinity selects no powered core |
| 0x48 | JOB_BUS_FAULT | job fault |  |
| 0x50 | INSTR_INVALID_PC | shader fault |  |
| 0x51 | INSTR_INVALID_ENC | shader fault |  |
| 0x52 | INSTR_TYPE_MISMATCH | shader fault |  |
| 0x53 | INSTR_OPERAND_FAULT | shader fault |  |
| 0x54 | INSTR_TLS_FAULT | shader fault |  |
| 0x55 | INSTR_BARRIER_FAULT | shader fault |  |
| 0x56 | INSTR_ALIGN_FAULT | shader fault |  |
| 0x58 | DATA_INVALID_FAULT | shader fault | Bad descriptor data (texture, attribute, ...) |
| 0x59 | TILE_RANGE_FAULT | shader fault |  |
| 0x5A | ADDR_RANGE_FAULT | shader fault |  |
| 0x5B | IMPRECISE_FAULT | shader fault |  |
| 0x60 | OUT_OF_MEMORY | tiler | Tiler heap exhausted |
| 0x61 | OUT_OF_MEMORY_AFBC | tiler |  |
| 0x7F | UNKNOWN | other |  |
| 0x80 | DELAYED_BUS_FAULT | GPU fault |  |
| 0x88 | GPU_SHAREABILITY_FAULT | GPU fault |  |
| 0x89 | SYSTEM_SHAREABILITY_FAULT | GPU fault |  |
| 0x8A | GPU_CACHEABILITY_FAULT | GPU fault |  |
| 0xC0 | TRANSLATION_FAULT_0 | MMU | No valid entry at level 0 (low 2 bits = level) |
| 0xC1 | TRANSLATION_FAULT_1 | MMU |  |
| 0xC2 | TRANSLATION_FAULT_2 | MMU |  |
| 0xC3 | TRANSLATION_FAULT_3 | MMU |  |
| 0xC4 | TRANSLATION_FAULT_4 | MMU |  |
| 0xC7 | TRANSLATION_FAULT_IDENTITY | MMU |  |
| 0xC8 | PERMISSION_FAULT_0 | MMU | 0xC8-0xCB, level in low 2 bits |
| 0xD0 | TRANSTAB_BUS_FAULT_0 | MMU | 0xD0-0xD3 |
| 0xD8 | ACCESS_FLAG_0 | MMU | 0xD8-0xDB |
| 0xE0 | ADDRESS_SIZE_FAULT_IN0 | MMU | 0xE0-0xE3 |
| 0xE4 | ADDRESS_SIZE_FAULT_OUT0 | MMU | 0xE4-0xE7 |
| 0xE8 | MEMORY_ATTRIBUTES_FAULT_0 | MMU | 0xE8-0xEB |
| 0xEC | MEMORY_ATTRIBUTES_NONCACHEABLE_0 | MMU | 0xEC-0xEF |

## Hardware errata by model

Issue numbers are Arm's internal identifiers. This table follows mainline Linux (`panfrost_issues.h`). The "Meaning"
column paraphrases the one-line description in that list; "No workaround in the reference" means mainline lists the issue
but does nothing for it. Arm's kbase implements workarounds for most of those (main document, section 16), and its own
per-revision issue sets, which list more issues, are in [MaliMidgard.Errata.md](MaliMidgard.Errata.md).

| Issue | Affected | Meaning | Workaround |
|---|---|---|---|
| 6367 | T600 | No way to guarantee that all memory accesses translated earlier have been committed | No workaround in the reference |
| 6787 | T600 | When a job completes with a status other than DONE, the cache is not flushed | No workaround in the reference |
| 8186 | T600 r0p0_15dev0 | Writing manual mode to PRFCNT_CONFIG triggers a counter dump if PRFCNT_TILER_EN is non-zero | Write PRFCNT_TILER_EN = 0 before PRFCNT_CONFIG, then enable it (main document 15.4) |
| 8245 | T600 r0p0_15dev0 | Tile buffer reports faults from a virtual tile not yet allocated | No workaround in the reference |
| 8316 | T600 r0p0_15dev0 | uTLB deadlock when an invalid page and a valid page in the same 16 KiB block (4 PTEs) are accessed together | No workaround in the reference |
| 8394 | T600 r0p0_15dev0 | A terminate request for a running command is ignored while a previous descriptor load is still executing | No workaround in the reference |
| 8401 | T600 r0p0_15dev0 | A TERMINATED response is sent for a task that should not have been terminated | No workaround in the reference |
| 8408 | T600 | Repeated soft stops of a chain of vertex, cache-flush and tiler jobs cause DATA_INVALID_FAULT on the tiler job | No workaround in the reference |
| 8443 | T600 r0p0_15dev0 | The load/store pipe pause buffer must be disabled | SHADER_CONFIG.LS_PAUSEBUFFER_DISABLE (bit 16) |
| 8987 | T600 r0p0_15dev0 | Changing the set of RMUs in use upsets the core's SDC | No workaround in the reference (the disabled slot-2 code would route compute to job slot 2) |
| 9435 | all Midgard | The compute endpoint queues four tasks, so a soft stop completes only after all four finish | No workaround in the reference |
| 9510 | T600 | The tiler returns TERMINATED for a command that was not terminated | No workaround in the reference |
| 9630 | T600 r0p0_15dev0 | Several page faults may be raised for the same address before the new page-table entry is read | Treat a fault on an already-backed heap chunk as handled (main document 9.5) |
| 10327 | T620 r0p1 | A load request returns a wrong "load ignore", corrupting the colour buffer | SHADER_CONFIG.SDC_DISABLE_OQ_DISCARD (bit 6) |
| 10649 | T600, T620, T720 | MMU TLB invalidation hazards | JS_CONFIG.START_MMU (bit 10) on every chain |
| 10676 | T600, T620 r0p1 | A cache flush is missing in configurations with several core groups | No workaround in the reference (it uses only the first core group) |
| 10797 | T720 | Chicken bit for a workaround implemented in the shader compiler | SHADER_CONFIG.ENABLE_TEXGRD_FLAGS (bit 25) |
| 10817 | T620 r0p1 | Soft-stopping a fragment job may fail with TILE_RANGE_FAULT | No workaround in the reference |
| 10883 | T600..T880 | A job-completion interrupt is occasionally missing | No workaround in the reference (the job watchdog recovers) |
| 10959 | T620 | Like 10817: soft-stopped fragment jobs may fail with a tile range fault | No workaround in the reference |
| 10969 | T600 r0p0_15dev0 | A soft-stopped fragment job can restart with an out-of-range restart index | No workaround in the reference |
| 11020 | T600, T620 r0p1/r1p0, T760 r0p0-r0p2 | A race can corrupt the tile list | No workaround in the reference |
| 11024 | T620 r0p1/r1p0, T760 r0p0-r0p2 | The write buffer can corrupt the tile list | No workaround in the reference |
| 11035 | T600, T620 r0p1 | The pause buffer can hang a fragment job | Same as 8443: LS_PAUSEBUFFER_DISABLE |
| 11056 | T600, T620, T720 | Dynamic core scaling is not supported | None needed in the reference, which never changes the core mask |
| GPUCORE_1619 | T600 r0p0_15dev0 | SHADER_CONFIG.LS_ATTR_CHECK_DISABLE / LS_ALLOW_ATTR_TYPES must not be set | When absent, set the bit given in the SHADER_CONFIG table |
| T76X_3542 | T760 r0p0-r0p3 (description: r0p0, r0p1, r0p1_50rel0) | A hard-stopped fragment job that writes AFBC leaves encoder state that must be cleared by a GPU soft reset | Not implemented in the reference |
| T76X_3953 | T760..T880 | Keep the tiler clock on to prevent a GPU stall | TILER_CONFIG.TC_CLOCK_GATE_OVERRIDE (bit 0), read-modify-write |
| TMIX_8438 | all Midgard | A hard stop that closely follows a soft stop may report STOPPED instead of TERMINATED | No workaround in the reference |

### Errata sets per model and revision

| Model | Revision | Issues |
|---|---|---|
| T600 | r0p0_15dev0 (rev 0x0001, exact match only) | 9435, 6367, 6787, 8408, 9510, 10649, 10676, 10883, 11020, 11035, 11056, TMIX_8438, 8186, 8245, 8316, 8394, 8401, 8443, 8987, 9630, 10969, GPUCORE_1619 |
| T600 | others | 9435, 6367, 6787, 8408, 9510, 10649, 10676, 10883, 11020, 11035, 11056, TMIX_8438 |
| T620 | r0p1 (0x0010-0x001F) | 9435, 10649, 10883, 10959, 11056, TMIX_8438, 10327, 10676, 10817, 11020, 11024, 11035 |
| T620 | r1p0 (0x1000-0x100F) | 9435, 10649, 10883, 10959, 11056, TMIX_8438, 11020, 11024 |
| T620 | others | 9435, 10649, 10883, 10959, 11056, TMIX_8438 |
| T720 | all | 9435, 10649, 10797, 10883, 11056, TMIX_8438 |
| T760 | r0p0 (0x0000), r0p1 (0x0010), r0p2 (0x0020), and 0x0021-0x002F | 9435, 10883, T76X_3953, TMIX_8438, 11020, 11024, T76X_3542 |
| T760 | 0x0001-0x000F (r0p0 with a status) | same as r0p0 |
| T760 | r0p1_50rel0: stored as 0x0010 like r0p1, so reached only by 0x0011-0x001F (r0p1 with a non-zero status). Arm's kbase identifies r0p1_50rel0 as 0x0019 (status 9) exactly, and its r0p0-r0p3 parts all have status 1; r0p3 (0x0030-0x003F) | 9435, 10883, T76X_3953, TMIX_8438, T76X_3542 |
| T760 | others | 9435, 10883, T76X_3953, TMIX_8438 |
| T820, T830, T860, T880 | all | 9435, 10883, T76X_3953, TMIX_8438 |

## Feature flags per model

| Feature | T600 | T620 | T720 | T760 | T820 | T830 | T860 | T880 |
|---|---|---|---|---|---|---|---|---|
| Architecture v4 (SFBD, no AFBC) | yes | yes | yes | no | no | no | no | no |
| THREAD_GROUP_SPLIT | yes | yes | yes | yes | yes | yes | yes | yes |
| JOBCHAIN_DISAMBIGUATION (stop commands 4-7, two queued chains) | no | no | no | yes | yes | yes | yes | yes |
| PWRON_DURING_PWROFF_TRANS | no | no | no | yes | yes | yes | yes | yes |
| XAFFINITY | no | no | no | yes | yes | yes | yes | yes |
| AArch64 MMU format | no | no | no | no | no | no | no | no |
| COHERENCY_FEATURES register | no | no | no | no | no | no | no | no |
| Flush reduction | no | no | no | no | no | no | no | no |
