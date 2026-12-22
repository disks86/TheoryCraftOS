# Qualcomm Adreno GMU: firmware metadata, extended HFI and hardware scheduling

Companion of [AdrenoGmu.md](AdrenoGmu.md). The main document describes the GMU as mainline Linux (`drm/msm`) drives it. This
companion describes what Qualcomm's own downstream kernel driver (KGSL) does in addition: the metadata blocks of the GMU firmware
image, the full HFI message set (including the messages Linux never sends), the GMU virtual register bank, the thermal and
throttling tables, and the hardware-scheduling ("HWSCHED") mode in which the GMU firmware, not the host, feeds the GPU ring
buffers. Everything here is taken from KGSL and is marked with its source; mainline Linux does not use any of it unless the main
document says so.

Sources (all KGSL, read-only copies under `reference/`):

| Tree | Commit | Files |
|---|---|---|
| `kgsl-gen8` (= `qcom-graphics-kernel-lnx16`, same commit) | `7f4e7b2763c099d927ae41f8209fa054a7f6891c` (2026-08) | `kgsl_gmu_core.h`, `kgsl_gmu_core.c`, `adreno_hfi.h`, `adreno_gen8_gmu.c`, `adreno_gen8_hfi.c`, `adreno_gen8_hwsched_hfi.c`, `adreno_gen8_hwsched_hfi.h`, `adreno_gen7_gmu.c`, `adreno_gen7_hfi.c`, `adreno_a6xx_gmu.c`, `adreno_a6xx_hfi.c`, `adreno_hwsched.c`, `adreno-gpulist.h`, `adreno.h`, `adreno.c`, `adreno_debugfs.c`, `adreno_gen8_hwsched.h`, `adreno_gen7_hwsched.c`, `adreno_gen7_hwsched_hfi.c`, `adreno_a6xx_hwsched_hfi.c`, `adreno_a6xx_rgmu.c` |
| `qcom-graphics-kernel` | `25f92a7d331424887557f62bcf9755c353fd2398` (2022-11) | `adreno_hfi.h` (older copy; same queue and interrupt definitions) |

KGSL names chips by generation (`gen7_x_y`, `gen8_x_y`) rather than by the chip ids Linux uses. The correspondences used below,
from the firmware file names both drivers request: gen8_0_x = A830 (`gen80000_*`), gen8_2_x = A840 (`gen80200_*`), gen8_3_0 =
A810 (`gen80300_*`), gen7_9_x = A750 (`gmu_gen70900.bin`), gen7_2_x = A740 family. KGSL also lists chips Linux has no entry for
(gen8_4_0, gen8_5_0, gen8_6_0, gen8_8_0, gen8_9_0, gen8_17_0) and has no entry for the X285 family (`gen80100_*`) or the A850
family (`gen81100_*`, `gen81400_*`).

## 1. GMU firmware image metadata

The non-legacy GMU image (A640 and later) is the block sequence described in section 8.4 of the main document: a 16-byte header
`addr, size, type, value` followed by `size` bytes. KGSL gives `type` and `value` a meaning:

**Blocks with `size` = 0** carry metadata; KGSL (gen8) states they always precede the loadable blocks and parses them before the
load. `type` selects the field and `value` is its data:

| type | Name | Meaning of `addr` / `value` |
|---|---|---|
| 0 | DATA | No action |
| 1 | PREALLOC_REQ | The firmware asks the host to back the GMU virtual range `addr` .. `addr + value` with memory before boot. The host finds the GMU address window (section 2) containing that range; ITCM, DTCM and the "non-cached user" window need nothing; otherwise, if no buffer covers it yet, it allocates `value` bytes, maps them privileged read/write at exactly `addr` in the GMU address space and keeps them |
| 2 | CORE_VER | `value` = core firmware version (MAJOR 31:28, MINOR 27:16, STEP 15:0) |
| 3 | CORE_DEV_VER | `value` = core device version |
| 4 | PWR_VER | `value` = power-management version |
| 5 | PWR_DEV_VER | `value` = power device version |
| 6 | HFI_VER | `value` = HFI protocol version (same MAJOR/MINOR/STEP split). KGSL selects message formats by it (section 4) |
| 7 | PREALLOC_PERSIST_REQ | As 1; KGSL handles both the same way |

A range that lies in no known window is an error (KGSL fails the boot). Older KGSL code (A6xx, gen7) handles only types 1 and 7
and takes the versions from the DTCM instead (section 3).

**Blocks with `size` > 0** are loaded: KGSL finds the window containing `addr .. addr + size` and writes the payload into the
ITCM or DTCM through the register window, or copies it into the host buffer that backs that GMU address. A block outside every
window, or inside a window with no backing buffer, fails the load (`-EINVAL`); Linux only logs it. On gen8 KGSL additionally
copies the payload of a loadable block whose `type` is 2 (COMMON_CAPS) or 3 (PLATFORM_CAPS) into a host-side "firmware
capabilities" blob, which it queries for optional features (for example a capability that replaces the DTCM version words).
Block ids 0 (REGISTER) and 1 (ALLOCATION) are also named but not acted on. Only the first COMMON_CAPS and the first
PLATFORM_CAPS block are kept.

The capability payload is a little-endian bit array (KGSL `kgsl_gmu_core.c`, `gmu_core_capabilities_enabled`; ids in
`kgsl_gmu_core.h`): capability `n` is present when bit `n % 8` of payload byte `n / 8` is set; a missing block, or a bit beyond
the payload, means "not present". Capability numbers:

| Blob | Bit | Name | Use |
|---|---|---|---|
| COMMON_CAPS | 0 | VERSION_INFO | KGSL gen8 takes the five version words from the metadata blocks and skips the DTCM read (section 3) |
| PLATFORM_CAPS | 0 | TRACE_BUFFER | Named only |
| PLATFORM_CAPS | 1 | VRB_HW_FENCE_SHADOW_NUM_ENTRIES | Named only (relates to VRB index 3, section 5) |
| PLATFORM_CAPS | 2 | VRB_CL_NO_FT_TIMEOUT | Named only (VRB index 4) |
| PLATFORM_CAPS | 3 | VRB_PREEMPT_COUNT | Named only (VRB indices 5-8) |
| PLATFORM_CAPS | 4 | RBBM_INTERRUPTS_HANDLE_ALL | Named only |
| PLATFORM_CAPS | 5 | FORCE_RETIRE_COMMAND | KGSL gen7 enables GMU force-retire when it is set, testing it in the COMMON blob (an inconsistency in KGSL) |
| PLATFORM_CAPS | 6 | SOFT_RESET | Named only |
| PLATFORM_CAPS | 7 | FAST_CONTEXT_DESTROY | KGSL gen8 sends FEATURE_CTRL(FAST_CONTEXT_DESTROY) only when it is set |
| PLATFORM_CAPS | 8 | POWER_CONTROL_WA | Named only |
| PLATFORM_CAPS | 9 | SYNX | Named only |
| PLATFORM_CAPS | 10 | DYNAMIC_CTX_PRI_UPDATE | KGSL allows CONTEXT_PRI_UPDATE (message 156) only when it is set |

"Named only": KGSL defines the bit but never tests it, so its effect is known only from the name.

A driver that does not use KGSL's scheduling mode needs only COMMON bit 0, and only to know where to read the version words.

## 2. GMU virtual address windows

KGSL describes the GMU's private address space as fixed windows ("VMAs"). Buffers without a fixed address are allocated upward
from the start of a window (`next_va`).

| Window | A6xx before the A650 family (A630, A640 families) | A650 family, gen7, gen8 |
|---|---|---|
| ITCM | 0x00000000, 16 KiB | 0x00000000, 16 KiB |
| ICACHE / CACHE | 0x00004000, 256 KiB - 16 KiB | 0x00004000, 16 MiB - 16 KiB |
| DTCM | 0x00040000, 16 KiB | 0x10004000, 16 KiB |
| DCACHE | 0x00044000, 256 KiB - 16 KiB | none (size 0) |
| Non-cached kernel | 0x60000000, 512 MiB | 0x60000000, 512 MiB |
| Non-cached kernel, extended | none | 0xc0000000, 512 MiB (gen7, gen8) |

This matches Linux's buffer placement (main document, section 9.1). On firmware that issues no PREALLOC blocks, KGSL A6xx
reserves the whole ICACHE window (and, except on the A650 family, the whole DCACHE window), as Linux does with its fixed
buffers.

KGSL buffers in the non-cached window: HFI memory (queue table plus queues), the log (64 KiB, `GMU_LOG_SIZE`, against 16 KiB in
Linux), the virtual register bank (4 KiB), the trace buffer (16 KiB) and, in HWSCHED mode, the per-context queues and the
"big IB" lists.

## 3. Registers KGSL programs that Linux does not

| Register | When | Value and meaning |
|---|---|---|
| GENERAL_11 (0x1f9d0 on A6xx and gen7, 0x1f9cb on gen8) | Before releasing CM3_SYSRESET | GMU address of the virtual register bank (section 5) if one is allocated |
| GENERAL_9 (gen7/gen8), PWR_COL_CP_RESP (A6xx) | Before boot | The log write index saved at the last stop (KGSL reads it back from GENERAL_9 when it stops the GMU), so the log continues across slumber; Linux writes 0 |
| GENERAL_8 / PWR_COL_CP_MSG | Before boot | Log address bits 31:12 and (log size / 4 KiB - 1) in bits 7:0, as in Linux, but for a 64 KiB log the low byte is 0x0f |
| GENERAL_10 (gen8) | Before boot | GMU chip id in the "rev" form: major 31:24, minor 23:16, patch 15:8 of KGSL's GPU revision code |
| HFI_SFR_ADDR (A6xx) | Before boot | GMU chip id `core 31:24, major 23:16, minor 15:12, patch 11:8`; on the A660 variant "shima" the core field shrinks to bits 27:24 and the high nibble of the patch level goes to bits 31:28 (the firmware uses it to tell the variant from the A660) |
| GMUCX_RPMH_POWER_STATE (gen8) | Before boot | 0xf, so the first idle check does not see a stale level |
| GBIF_HALT (gen8) | Before boot | Bit 3 (KGSL's comment: clears a halt left by a reset whose GDSC did not collapse; other A6xx write 0) |
| AO_INTERRUPT_EN (A6xx) | Before boot, chips with LSR | Bit 1 (the GMU AO line combines the IPC and doorbell interrupts on bit 1) |
| POWER_COUNTER_SELECT_0 bits 31:8 | Before boot, LM or BCL enabled | Throttle counters on XOCLK1..3: BCL 0x13 (25 % throttle), 0x17 (58 %), 0x19 (75 %); LM 0x10, 0x15 (0x16 on A620/A650), 0x19 (0xf on A620/A650); then AO_SPARE_CNTL = 1 (A6xx) |

GMU boot handshake: KGSL gen8 always polls CM3_FW_INIT_RESULT bits 8:0 for 0x100; KGSL A6xx uses the 0xbabeface form when the
core version (DTCM word 0xff8) is at most 0x20010004, as Linux does. Bits 11:9 of CM3_FW_INIT_RESULT non-zero mean the firmware
has entered its NMI/reset path; KGSL aborts any register poll early when it sees them. Bit 11 (0x800) is the "snapshot ready"
answer to a cooperative reset (section 7).

DTCM version words (A6xx, gen7, and gen8 without the capability): five consecutive dwords at CM3_DTCM_START + 0xff8 .. 0xffc hold
core version, core device version, power version, power device version and HFI version. gen7 and gen8 KGSL refuse to run a firmware
whose core version is below a per-chip minimum (`gmu_fw_version` in its catalog).

## 4. HFI message set

The header is the one of section 10.1 of the main document. KGSL adds two flag bits used in HWSCHED warm boot: bit 18 (NOP:
the firmware records the message but does not execute it now) and bit 19 (RECORD: the firmware records the message for replay at
warm boot). Both are cleared when the header is compared with an acknowledgement.

| Id | Direction | Name | Payload after the header |
|---|---|---|---|
| 0 | H2F | INIT (v1) | seg_id, debug buffer address, debug buffer size, boot state. KGSL always sends seg_id 0 and boot state 1 (cold) |
| 1 | H2F | FW_VER (v1) | supported version |
| 2 | H2F | LM_CFG | not sent by either driver |
| 3 | H2F | BW_VOTE_TBL | section 10.6 of the main document |
| 4 | H2F | PERF_TBL | section 10.5 of the main document; the second dword of each GX entry is the dependency vote (formerly ACD level) |
| 5 | H2F | TEST (v1) | one data dword |
| 7 | H2F | ACD_TBL | section 10.8 |
| 8 | H2F | CLX_TBL | section 10.9 |
| 9 | H2F | THERM_TBL | section 8 |
| 10 | H2F | START | none |
| 11 | H2F | FEATURE_CTRL | feature, enable, data (section 6) |
| 12 | H2F | GET_VALUE | type, subtype; the reply carries up to 16 data dwords |
| 13 | H2F | SET_VALUE | type, subtype, data |
| 14 | H2F | CORE_FW_START | handle; both drivers send 0 |
| 15 | H2F | TABLE | version, type, entries (count, stride, data) |
| 20 | F2H | MEM_ALLOC | memory request (section 9.2) |
| 30 | H2F | GX_BW_PERF_VOTE | ack type (0 non-blocking, 1 blocking), perf index, bandwidth index |
| 32 | H2F | FW_HALT | en_halt |
| 33 | H2F | PREPARE_SLUMBER | bandwidth, frequency |
| 100 | F2H | ERR | error code (bits 31:16 and 15:0 are two codes), then 16 dwords that KGSL prints as a text string of at most 16 characters; KGSL treats it as a fatal GMU fault |
| 101 | F2H | DEBUG | type, timestamp, data (logged only) |
| 102 | F2H | LOG_BLOCK | version, start index, stop index |
| 110 | F2H | GMU_CNTR_REGISTER | group id, countable (section 9.4) |
| 111 | F2H | GMU_CNTR_RELEASE | group id, countable |
| 126 | F2H | ACK (v1 only) | |
| 127 | H2F | ACK (v1 only) | |
| 128 | H2F | REGISTER_CONTEXT | section 9.3 |
| 129 | H2F | UNREGISTER_CONTEXT | context id, timestamp |
| 130 | H2F | ISSUE_CMD | section 9.5 |
| 131 | H2F | ISSUE_CMD_RAW | raw PM4 dwords for the GMU to put on a ring |
| 132 | H2F | TS_NOTIFY | context id, timestamp |
| 133 | F2H | TS_RETIRE | section 9.6 |
| 134 | H2F | CONTEXT_POINTERS | section 9.3 |
| 135 | H2F | ISSUE_LPAC_CMD_RAW | as 131, for the LPAC ring |
| 140 | H2F | CONTEXT_RULE | context id, type, sub-type |
| 141 | H2F | ISSUE_RECURRING_CMD | recurring (LSR) submission |
| 150 | F2H | CONTEXT_BAD | section 9.7 |
| 151 | H2F | HW_FENCE_INFO | version, GMU context id, error, then 64-bit context id, timestamp, flags (bit 0 = do not check the memstore), hash index |
| 152 | H2F | ISSUE_SYNCOBJ | version, flags, timestamp, number of objects, then the objects (section 9.5) |
| 153 | F2H | SYNCOBJ_QUERY | version, GMU context id, sync-object timestamp, four 32-bit query bitmasks |
| 154 | H2F | WARMBOOT_CMD | section 9.8 |
| 155 | F2H | PROCESS_TRACE | the GMU trace buffer needs draining |
| 156 | H2F | CONTEXT_PRI_UPDATE | version, context id, new priority, 64-bit flags |
| 157 | F2H | CONTEXT_PRI_UPDATE_DONE | context id, current priority, new priority |
| 200 | F2H | PLATFORM_LA | sub-type, then data; sub-type 0 = "scale GMU" with the GMU power-level index to switch to |
| 201 | H2F | PLATFORM_LA | sub-type 0 = profile register: version, GMU address for the DCVS profile, address of shared attributes |
| 202, 203 | | PLATFORM_WIN | reserved |

**Acknowledgement format (HFI v2).** An acknowledgement is a message whose header type field is 1 and whose id echoes the
command. Dword 1 is the command's header (sequence number included); dword 2 is the result. For HFI minor versions up to 4 a
non-zero dword 2 is an error. From HFI minor version 5 on, dword 2 is the return value (for GET_VALUE the value itself), dword 3 a
status code:

| Status | Meaning | KGSL handling |
|---|---|---|
| 0 | success | return dword 2 |
| 1 | fatal | error |
| 2 | memory failure | error |
| 3 | invalid parameter | error |
| 4 | null pointer | error |
| 5 | out of bounds | error |
| 6 | timeout | error, no snapshot |
| 7 | not supported | error |
| 8 | no entry | "message not known to this firmware", returned to the caller so an optional feature can be skipped |

A dword 2 of 0xffffffff in an HWSCHED acknowledgement makes KGSL treat the GMU as hung.

**Queues.** KGSL uses the same three queues as Linux (command id 0, message id 1, debug id 2, legacy ids 4 and 5 on the A630
family). Differences in the table KGSL writes:

- Queue table `size` is in dwords and covers the whole table structure, which KGSL declares with room for 17 queue headers
  (3 default plus 14 dispatch queues): 6 + 17 x 12 = 210, written even when only 3 queues are used. Linux writes 168, the byte
  size of the header plus three queue headers. Both drivers work with the shipped firmware, so the firmware evidently does not
  validate the field.
- Queue header dword 2 (`type`) is `id | priority << 8 | rx type << 16 | tx type << 24`, with priority 10 for the command and
  message queues and 40 for the debug queue (1 is the highest); rx and tx types are 0. Linux writes priority 10 for all three.
- Queue header dwords 5-9 are unused (KGSL zeroes them); Linux's "dropped", "watermark" and "request" fields there are ignored
  by the firmware as far as KGSL is concerned.
- Queues start at `align16(sizeof(table))` and are 4 KiB apart (0x350, 0x1350, 0x2350 in KGSL's layout); the firmware takes each
  queue's address from its header, so Linux's 0x1000/0x2000/0x3000 placement is equally valid.
- Message size limit: 1 KiB (256 dwords). Received messages are read into a 35-dword buffer (32 payload dwords).
- HWSCHED queues are written with 0xfafafafa padding to a 4-dword boundary, as Linux's HFI v2 path does.

**GMU-to-host interrupt bits (KGSL).** MSGQ bit 0 (polled), SIDEMSGQ bit 1, DBGQ bit 2, CM3_FAULT bit 15, OOB acknowledgements
bits 31:16. KGSL unmasks bits 1, 2 and 15 (mask 0xffff7ff9). Linux and its register database put CM3_FAULT at bit 23 instead (the
main document, section 14). Settling the difference needs a hardware test (main document, section 19).

## 5. GMU virtual register bank (VRB)

A 4 KiB buffer in the non-cached window whose GMU address goes to GENERAL_11 before boot. Dword indices:

| Index | Contents |
|---|---|
| 0 | Number of dwords the VRB supports |
| 1 | Address of the warm-boot scratch buffer |
| 2 | GMU address of the trace buffer |
| 3 | Number of hardware-fence shadow table entries |
| 4 | OpenCL "no fault tolerance" timeout (ms) |
| 5 | Total GPU preemptions (written by the GMU) |
| 6, 7, 8 | Level-0, level-1A and level-1B preemptions |
| 9 | GMU address of the power-limits trace buffer |
| 10 | Total context-record size (KiB) |
| 11 | AQE part of the context record (KiB) |
| 12 | GMEM part of the context record (KiB) |
| 17 | Non-zero: fault on CX debug-controller interrupts |

## 6. Feature data words

Feature ids are listed in section 10.7 of the main document. Data words KGSL sends:

| Feature | Data |
|---|---|
| IFPC (9) | Hysteresis in XO (19.2 MHz) cycles, bits 15:0; default 0x1680 (300 us); KGSL's debugfs override is clamped to at least 0x0f00 (200 us). On A6xx and the RGMU KGSL writes the same value to PWR_COL_INTER_FRAME_HYST instead, with a 0xa-cycle (0.5 us) short hysteresis in bits 31:16 |
| BCL (11) | Bit 0 response type; bits 7:1, 14:8 and 21:15 three optional throttle levels (percent). gen8_2_x uses 0x001f4ba7 (83 % in bits 7:1, 75 % in bits 14:8, 62 % in bits 21:15, bit 0 set); others send 1 |
| MINBW (20) | Bits 15:0 hysteresis in XO cycles (default 0x1e00, 400 us), bits 23:16 the bandwidth index to drop to (default 1). Only with IFPC |
| GMU_STATS (18) | Sampling interval in units of 50 us (default 4) |
| THERMAL (28) | 0, followed by THERM_TBL (section 8) |
| ACD (12) | 0, followed by ACD_TBL; KGSL then sends SET_VALUE(LOG_EVENT_ON = 112, 44, 0) to log ACD throttling |
| CLX (21), IFF_PCLX (32) | 0, as in the main document |
| HWSCHED (1), KPROF (16), LSR (23), BAIL_OUT_TIMER (17), AQE (29), PREEMPTION (2), LPAC (24), HW_FENCE (25), SOFT_RESET, FAST_CONTEXT_DESTROY, DCVS_PROFILE | enable 1, data 0 in KGSL's HWSCHED start |

GET_VALUE / SET_VALUE types:

| Type | Name | Type | Name |
|---|---|---|---|
| 100 | FT_POLICY | 115 | LM_CS0 |
| 101 | RB_MAX_CMDS | 116 | DBG |
| 102 | CTX_MAX_CMDS | 117 | BIN_TIME |
| 103 | ADDRESS | 119 | LOG_STREAM_ENABLE |
| 104 | MAX_GPU_PERF_INDEX | 120 | PREEMPT_COUNT |
| 105 | MIN_GPU_PERF_INDEX | 121 | CONTEXT_QUEUE |
| 106 | MAX_BW_PERF_INDEX | 122 | GMU_AB_VOTE (GET returns 1 if the firmware accepts AB votes) |
| 107 | MIN_BW_PERF_INDEX | 123 | RB_GPU_QOS |
| 108 | MAX_GPU_THERMAL_INDEX | 124 | RB_IB_RULE |
| 109 | GPUCLK | 125 | GMU_WARMBOOT (GET returns 1 if warm boot is supported) |
| 110 | CLK_TIME | 131 | DCVS_ENABLE |
| 111 | LOG_GROUP | 132 | DCVS_TUNING_PARAM |
| 112 | LOG_EVENT_ON | 133 | RB_GPULEVEL_RULE |
| 113 | LOG_EVENT_OFF | 0xffffffff | GLOBAL_TOKEN |
| 114 | DCVS_OBJ | | |

TABLE (15) types are listed in section 10.3 of the main document; KGSL (`adreno_gen8_hwsched_hfi.c`) uses GPU_PERF (1),
LIMITS_MITIGATION (10) and, for GMU-based DCVS:

- DCVS_DATA (7), version 0, three entries: a config entry (count 1, stride 4: number of GPU levels including the 0 Hz level,
  GMU index of the default level, bus width, number of DDR channels); a DDR-level entry (count = levels + 1, stride 3: default,
  minimum and maximum bus index per level, all 0 for the 0 Hz level, then the levels from lowest to highest); and the DDR
  frequency table (count 1, stride = number of DDR levels).
- GMU_SCALING_DATA (9), version 0, two entries: the initial GMU power level (count 1, stride 1, value 1), and per GMU level the
  DDR threshold that level must cross to scale the GMU clock up (count 1, stride = GMU levels + 1; 0 = no scaling up from that
  level). Sent only when the chip has DDR thresholds for GMU scaling.

Data words of the remaining features that KGSL sends:

| Feature | Data |
|---|---|
| DCVS (0) | DCVS algorithm: 0 off, 1 deprecated, 2 "old school", 3 parity with the host governor; KGSL sends enable 1, data 3, followed by the DCVS_DATA table, only when the host does not run its own governor (gen8 HWSCHED) |
| LM (7) | A6xx: the throttle mask, a bit per GPU power level that limits management may throttle (the highest levels, from the `qcom,throttle-pwrlevel` device-tree value up); followed by SET_VALUE(LM_CS0 = 115, 0, `isense_slope` fuse) |
| PERF_NORETAIN (26) | Sent with enable 0, data 0 when perf counters are in use, to turn off the firmware's default of not retaining perf counters across collapse |
| DMS (27) | Enable 1, data 0 (gen7 HWSCHED); a "not found" status (section 4) means the firmware lacks DMS and is not an error |

## 7. Faults, NMI and cooperative reset (KGSL)

- **Cooperative reset (A6xx)**: write GMU_CX_GMU_WDOG_CTRL = 0, set HOST2GMU_INTR_SET bit 17, and poll CM3_FW_INIT_RESULT bit 11
  for up to 2 ms; if it does not set, fall back to the NMI.
- **NMI**: skip if a CM3 fault interrupt was already received or CM3_FW_INIT_RESULT bits 11:9 are non-zero; otherwise mask all
  GMU2HOST interrupts, (on chips that use register-based HFI) write NMI_CONTROL_STATUS = 0, set bit 9 of CM3_CFG, and wait 200 us.
  The firmware saves its state to memory for the snapshot. This is why CM3_CFG must be rewritten to 0x4052 before the next boot.
- **RGMU halt (A612)**: write RGMU_CX_PCC_CTRL = 0, then AO_AHB_FENCE_CTRL = 0 (section 10).

## 8. Thermal table (gen8, HWSCHED)

FEATURE_CTRL(THERMAL, 1, 0) then THERM_TBL (message 9): version 1, then the profile:

| Dword | Field |
|---|---|
| 0 | bits 15:0 feature enable, bits 31:16 feature revision |
| 1 | sensor enable mask: `(1 << n) - 1` with `n = sensors per slice x enabled slices + sensors in the unslice` (n must be below 32) |
| 2 | junction temperature limit, deci-degrees C |
| 3, 4 | skin sensor address and limit (unused, 0) |
| 5 | number of sensor configurations (1) |
| 6-9 | sensor configuration: upper trigger, lower trigger, upper margin, lower margin (deci-degrees C) |
| 10 | throttle hysteresis between levels (us) |
| 11 | number of throttle levels (at most 3) |
| 12-14 | throttle levels, percent of the original clock |

Values KGSL uses on gen8_0_x and gen8_2_x: enable 1, revision 1, Tj limit 900 (90.0 C), trigger 1130/10, margins 30/20,
hysteresis 250 us, levels 50, 37, 20 percent. gen8_0_x has 2 sensors per slice and 2 in the unslice, gen8_2_x 3 per slice and 2 in the unslice (gen8_5_0 and gen8_9_0
reuse the gen8_2_x configuration). KGSL also defines a gen8_9_0 profile with a fixed sensor mask 0xff, but no chip entry uses it. The feature is only sent when the chip's KGSL catalog enables GMU thermal mitigation.

KGSL also uses secure-init request bit 4 (TSENSE_MEASURE_DEFAULT_DISABLE) on chips with a dynamic sensor period: the request
`TSENSE_EN | bit 4` asks the secure world to set the sensor measurement period to a long value, and `TSENSE_EN` alone restores
the default.

## 9. Hardware scheduling (HWSCHED)

In HWSCHED mode the host never writes ring buffers. It registers contexts with the GMU and puts submissions in per-context
queues in shared memory; the GMU firmware schedules them onto the rings, handles preemption and reports retirement. Linux has no
such mode.

### 9.1 Start sequence (gen8)

1. Reset the HFI queue indices, start HFI (HFI_CTRL_INIT, as in the main document).
2. If a warm boot is possible, run the warm-boot path (section 9.8) instead and stop.
3. On first boot, GET_VALUE(GMU_WARMBOOT); a reply of 1 enables warm boot.
4. WARMBOOT_CMD(SET_SCRATCH) with the scratch buffer.
5. PERF table (TABLE type 1), BW table, then, if the GMU runs DCVS, FEATURE_CTRL(DCVS, 1, 3) with the DCVS_DATA table (type 7)
   and the GMU_SCALING_DATA table (type 9) (section 6).
6. Feature controls: ACD (+ table), BCL, CLX (+ tables), IFPC, MINBW, THERMAL (+ table), HWSCHED, KPROF, LSR if supported,
   perf-counter features, BAIL_OUT_TIMER if long-IB detection is on, GMU_STATS, log stream / log group SET_VALUEs,
   CORE_FW_START(0), HW_FENCE, PREEMPTION, LPAC, AQE, SOFT_RESET, FAST_CONTEXT_DESTROY, DCVS_PROFILE.
7. START. While waiting for its acknowledgement the host must serve every message the GMU sends on the message queue: MEM_ALLOC
   (section 9.2), GMU_CNTR_REGISTER (section 9.4), PROCESS_TRACE and PLATFORM_LA. Any other message id is an error.
8. With warm boot enabled, a second START with RECORD|NOP set (recorded for replay, not executed).
9. Switch to interrupt-driven message processing; WARMBOOT_CMD(QUERY_SCRATCH).
10. Default frequency and bandwidth votes.

### 9.2 Memory requests

MEM_ALLOC (F2H 20) carries a version dword and a descriptor (the pre-HFI-2 form has a padding dword instead of the version and no
`align` field):

| Field | Size | Meaning |
|---|---|---|
| gpu_addr | 8 | Filled by the host: GPU virtual address |
| flags | 4 | Bit 0 GPU accessible, 1 GPU privileged (APRIV), 2 GPU writable, 3 GMU accessible, 4 GMU privileged, 5 GMU writable, 6 GMU non-cached bufferable window, 7 GMU cacheable window, 8 host accessible, 9 host zero-initialises, 12 GPU secure |
| mem_kind | 4 | What the memory is for (table below) |
| host_mem_handle | 4 | Filled by the host: set equal to `gmu_mem_handle` to report success |
| gmu_mem_handle | 4 | The firmware's handle for the request |
| gmu_addr | 4 | Filled by the host: GMU virtual address |
| size | 4 | Bytes |
| align | 4 | Bits 7:0 log2 alignment of the GMU address, bits 15:8 log2 alignment of the mapping size |

Memory kinds: 0 generic, 1 ring buffer, 2 scratch, 3 context-switch SMMU info, 4 privileged non-secure preemption record, 5
privileged secure preemption record, 6 per-context non-privileged preemption buffer, 7 preemption perf-counter save/restore, 8
preemption counter, 9 system log, 10 crash dumper, 11 display (DPU) MMIO, 12 TCSR (SoC doorbells) MMIO, 13 QDSS STM MMIO, 14
kernel profiling, 15 user profiling IBs, 16 command buffer, 17 GPU-busy data, 18 GPU-busy command buffer, 19 IPC core MMIO, 20
IPCC AOSS MMIO, 21 LPAC privileged non-secure preemption record, 22 memstore, 23 hardware-fence queues, 24 preemption scratch,
25 AQE sandbox, 26 hardware-fence shadow, 27 frequency-manager scratch, 28 and 29 the dummy context's preemption record and
counter buffer.

The host allocates (or finds) the buffer, maps it for the GPU and/or the GMU as the flags say, fills `gpu_addr`, `gmu_addr` and
`host_mem_handle`, and answers with an acknowledgement-type message (header type 1, id 20) containing the request header and the
completed descriptor. MMIO kinds map the named register block into the GMU address space instead of allocating memory.

### 9.3 Contexts

Before the first submission of a context:

- REGISTER_CONTEXT (128): context id, flags, 64-bit page-table address (TTBR0 with the ASID in bits 63:48), context id again,
  SMMU context bank. Flags: bit 0 per-process mode, 1 internal switch, 3 switch, 5 notify (always set by KGSL), 9 no fault
  tolerance, 11 power rule, 15:12 priority, 16 IFH NOP, 17 secure, 24:20 type (0 any, 1 GL, 2 CL, 3 C2D, 4 RenderScript, 5
  Vulkan, 0x1e unknown), 27:25 preemption style (0 any, 1 ring-buffer level, 2 fine grain).
- CONTEXT_POINTERS (134): context id, 64-bit start-of-pipe and end-of-pipe timestamp addresses (in the memstore), 64-bit user
  context-record address, version (1), GMU address of the context queue, GMU address of the DCVS profile buffer.

Each context has a 4 KiB queue in the non-cached window, starting with a 12-dword header: version, queue start address (GMU),
size in dwords, last hardware-fence timestamp sent, last sync-object timestamp the GMU has consumed, read index, write index,
hardware-fence buffer address and size, three unused dwords. The data follows the header.

### 9.4 Performance counters requested by the firmware

GMU_CNTR_REGISTER (F2H 110) asks the host to reserve a counter (group id, countable). The host answers (header type 1, id 110)
with the request header, group, countable and the byte offsets of the counter's low and high registers; 0 and 0 mean the
allocation failed, which is not fatal.

### 9.5 Submission

ISSUE_CMD (130), written into the context queue (not the HFI command queue), padded with 0xfafafafa to a multiple of 4 dwords:

| Dword | Field |
|---|---|
| 1 | context id |
| 2 | flags: bit 4 profiling, 8 end of frame, 9 indirect (IB list in the big-IB buffer), 18/19 recurring start/stop, 20 NOP submission, plus the notify flag |
| 3 | timestamp |
| 4, 5 | profiling buffer address low, high |
| 6 | number of IBs |
| 7 | GMU address of the big-IB list, when the IBs do not fit in the message |
| 8.. | per IB: 64-bit GPU address, size in dwords (3 dwords each), at most (1024 - 32) / 12 = 82 inline |

The header's sequence number comes from a separate submission counter. After the write the host rings the GMU through
HOST2GMU_INTR_SET bit `2 + q`, where `q` is the context's ring level (with preemption), 1 for LPAC or 0; if the context still
has an unconsumed sync object, it uses bit `(2 + q) + 5` instead. Up to 2000 IBs fit in the big-IB list.

ISSUE_SYNCOBJ (152) carries hardware-fence dependencies: each object is a header (bits 15:0 size in dwords, 23:16 version),
hash index, 64-bit fence context id, 64-bit sequence number and 64-bit flags (bit 0 KGSL fence, 1 signalled, 2 software status
queried, 3 software signalled, 4 software pending).

### 9.6 Retirement

TS_RETIRE (F2H 133): context id, timestamp, type, then 64-bit submitted-to-ring, start-of-pipe, end-of-pipe, retired-on-GMU and
active times (always-on ticks), and a version dword. Type values (KGSL's command-batch codes): 0 success, 1 retired, 2 error, 3 skipped.

### 9.7 Faults

CONTEXT_BAD (F2H 150), current form: version, then (context id, policy, timestamp) for the graphics queue and for LPAC, an error
code, then payload sections. A section is a 16-bit type, a 16-bit dword count and key/value dword pairs:

| Section type | Keys |
|---|---|
| 1 fault registers | 1 CP opcode error, 2 CP protected error, 3 CP hardware fault, 4-6 the same for BV, 7-9 for LPAC, 10 soft-fuse violation, 11/12 AQE0 opcode error / hardware fault, 13/14 AQE1, 15/16/17 BR/BV/LPAC software fault, 18/19 AQE0 software fault / protected error, 20/21 AQE1, 22-25 DDE_BR opcode/protected/hardware/software, 26-29 DDE_BV, 30 CP AHB error, 31 TSB write error |
| 2 ring buffer | 1 ring id, 2 read pointer, 3 write pointer, 4 size in dwords, 5 queued timestamp, 6 retired timestamp, 7/8 GPU address low/high |
| 3 preemption timeout | 1 current ring id, 2 next ring id |
| 4 reset policy | 1 GPU reset policy |

The legacy form is context id, policy, timestamp, error, payload. The host answers CONTEXT_BAD with a reply message: header, the CONTEXT_BAD header, an error word.

### 9.8 Warm boot

WARMBOOT_CMD (154): version, flags (0 set scratch, 1 execute scratch, 2 query scratch), scratch GMU address, scratch size. On a
cold boot every message sent with the RECORD bit is stored in the scratch; a later warm boot sends EXEC_SCRATCH and the firmware
replays the recorded sequence (memory allocations, task setup) without the host resending it. START, GET_VALUE,
GX_BW_PERF_VOTE and WARMBOOT_CMD itself are never recorded.

## 10. RGMU (A612) protocol

The A612 "reduced GMU" runs firmware without HFI. Its register interface is in section 15.12 of the main document. Messages are
OOB bits only: request `n` (0 = GPU, 1 = perf counter) sets HOST2GMU_INTR_SET bit `16 + n`, the RGMU acknowledges in
GMU2HOST_INTR_INFO bit `16 + n`, and the host releases with HOST2GMU_INTR_SET bit `24 + n`. GMU2HOST_INTR_INFO bits 31:24 are
error messages (bit 24 = RGMU error, which KGSL treats as a GMU fault).
