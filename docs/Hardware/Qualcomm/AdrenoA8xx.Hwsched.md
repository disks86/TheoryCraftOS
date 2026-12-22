# Adreno A8xx: the GMU hardware-scheduler protocol (KGSL gen8 HWSCHED)

Companion of [AdrenoA8xx.md](AdrenoA8xx.md). The main document drives the A8xx the way mainline Linux does: the kernel
writes the ring buffers and the GMU only manages power. Qualcomm's downstream driver (KGSL) never does that on A8xx.
Every gen8 entry in its catalog uses the **hardware scheduler** (HWSCHED). In that mode the GMU firmware owns the rings, the
preemption and the fault detection. The host registers contexts, writes submissions into per-context queues in shared
memory, and handles the GMU's requests. This file describes that protocol end to end, as KGSL's gen8 code uses it, so that
a driver can choose this mode instead of the ring path.

The message ids, the acknowledgement format, the memory-request descriptor, the feature ids and the GET/SET_VALUE types
are the same for every HWSCHED generation. They are tabulated in [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md) (sections 4 to 6
and 9), and this file refers to those tables instead of repeating them. Everything that is specific to gen8, or that
that companion leaves out (the gen8 queue layout, the bring-up order with its data words, booting the GPU through the
GMU, hardware fences, sync-object queries, fault decoding and recovery, slumber, the trace buffer, DCVS hand-off), is
written out here.

**Source.** All facts come from KGSL, not from Mesa or Linux, because mainline has no HWSCHED mode. The tree is
`git.codelinaro.org/clo/la/platform/vendor/qcom/opensource/graphics-kernel`, branch `gfx-kernel.lnx.16.0.r15-rel`, commit
7f4e7b2763c0 (August 2026), read as data from the local copy `reference/qcom-graphics-kernel-lnx16`. Files:
`adreno_hfi.h` (message layouts and constants), `adreno_gen8_hwsched_hfi.c` and `.h` (the gen8 protocol),
`adreno_gen8_hwsched.c` (boot, slumber, reset), `adreno_hwsched.c` and `.h` (the generation-independent dispatcher,
memory requests, faults and replay), `adreno_gen8_hfi.c` (queue reads and writes), `kgsl_gmu_core.h` and `.c` (the
virtual register bank and the trace buffer), `kgsl_sync.c` (the SoC hardware-fence interface), `kgsl.h`, `adreno.h`,
`adreno.c` (memstore layout, priorities, DCVS defaults), `adreno-gpulist.h` (per-chip features) and
`include/uapi/linux/msm_kgsl.h` (context flags, memstore structure). The firmware versions in section 2 were read from
the GMU images in linux-firmware (`qcom/gen80000_gmu.bin`, `gen80100_gmu.bin`, `gen80200_gmu.bin`, `gen81100_gmu.bin`,
linux-firmware commit 69bc1ab), which were inspected as data and never loaded. Two facts come from the commit messages
of the same branch's history (read from a tree-less clone, `reference/qcom-graphics-kernel-lnx16-history`): ca90af4
"Fast context destroy optimization" (the purpose of FAST_CONTEXT_DESTROY, section 6.4) and 717e1cd "Defer preemption
record gmem allocation" (the GMU's contiguity assumption, section 5.3). Unless a statement names another file, it comes
from `adreno_gen8_hwsched_hfi.c` or `adreno_hwsched.c`.

Nothing in this file has run on hardware. Section 18 lists what needs a hardware test.

## 1. When to use this mode

| | Ring path (main document, Linux) | HWSCHED (this file, KGSL) |
|---|---|---|
| Who writes `CP_RB_*`, rings and IBs into the ring | Kernel | GMU firmware |
| Preemption (records, `CP_CONTEXT_SWITCH_YIELD`, `CP_SET_PSEUDO_REG`) | Kernel (main document, section 10) | GMU firmware; the kernel only allocates the records on request |
| Hang and fault detection | Kernel (RBBM interrupts, timeouts) | GMU firmware; reports `CONTEXT_BAD` |
| GPU interrupt line (SPI 300) | Kernel handles all of it | Kernel frees it once the GMU core version is 5.1.6 or later (all public gen8 images are) |
| Completion | `CP_CACHE_FLUSH_TS` interrupt, memstore fences | Memstore end-of-pipe timestamps written by the CP; `TS_RETIRE` from the GMU as a hint |
| Hardware fences (SoC fence controller) | Not supported | Supported |
| Frequency scaling | Kernel, or GMU-based through HFI | Kernel or GMU-based (per chip, section 15) |

Both paths use the same firmware images. The ring path needs nothing in this file. HWSCHED needs all of it, together with
the GMU bring-up of [AdrenoGmu.md](AdrenoGmu.md) and section 8 of the main document up to the point where the HFI queues
are started.

## 2. Per-chip parameters

From `adreno-gpulist.h` (KGSL names chips by generation; the mapping to marketing names is in
[AdrenoA8xx.Kgsl.md](AdrenoA8xx.Kgsl.md)). All entries use `adreno_gen8_hwsched_gpudev`, preemption level 1, "skip
save/restore" and "uses GMEM" set (`adreno_gen8.c`). In the table, a dash means the feature is absent.

| KGSL entry | Warm boot | HW fences | LPAC, AQE | GMU DCVS | DCVS profile | Defer GMEM alloc | Fast ctx destroy | Dynamic ctx priority | MINBW | L3 vote | CL no-FT timeout (ms) | Context record (KiB) |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| gen8_0_0, gen8_0_1 | yes | yes | yes | - | - | - | - | - | - | yes | 6500 | 13536 |
| gen8_2_0, gen8_2_1 | yes | yes | yes | yes | yes | yes | yes | yes | yes | - | 6500 | 19708 |
| gen8_5_0 | yes | yes | yes | yes | yes | yes | - | - | yes | - | 6500 | 19708 |
| gen8_4_0 | yes | yes | yes | - | - | - | - | - | - | yes | 10000 | 13536 |
| gen8_3_0 | - | - | - | - | - | - | - | - | - | - | (not set) | 4558 |
| gen8_6_0 | yes | - | yes | - | - | - | - | - | - | yes | (not set) | 3372 |
| gen8_8_0 | - | yes | - | - | - | - | - | - | - | - | (not set) | 4558 |
| gen8_9_0 | yes | yes | yes | yes | yes | yes | - | - | yes | - | 6500 | 3708 |
| gen8_17_0 | - | - | - | - | - | - | - | - | yes | - | (not set) | 1038 |

All entries have the GMU AB-vote feature, and no gen8 entry has LSR (recurring submissions) or cooperative reset.
gen8_4_0 also has a GBIF client QoS value per ring (one value, 0x33233323, for ring 0), which goes to the GMU as
`RB_GPU_QOS` (section 5.3). "GMU DCVS" absent means the host runs the frequency governor (`adreno.c` sets host-based DCVS
whenever the chip lacks `GMU_BASED_DCVS`).

GMU firmware versions in the public images (core version and HFI version; the gen80200 and gen81100 images carry them as
metadata blocks, the older two in the DTCM version words at DTCM byte offsets 0x3fe0 and 0x3ff0; layout in
[AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), sections 1 and 3):

| Image | Core version | HFI version | COMMON_CAPS block | PLATFORM_CAPS block | KGSL entries using it |
|---|---|---|---|---|---|
| `gen80000_gmu.bin` | 0x50010019 (5.1.25) | 0x20070001 (2.7.1) | none | none | gen8_0_0, gen8_0_1, gen8_4_0 |
| `gen80100_gmu.bin` | 0x50020026 (5.2.38) | 0x20070001 | none | none | none (X2-85 family) |
| `gen80200_gmu.bin` | 0x50030017 (5.3.23) | 0x20070001 | 1 byte, 0x03 | 1 byte, 0xff | gen8_2_0, gen8_2_1, gen8_5_0 |
| `gen81100_gmu.bin` | 0x50060017 (5.6.23) | 0x20070001 | 1 byte, 0x1f | 2 bytes, 0xff 0x3f | none (A850 family) |

The capability blocks are the loadable-sized blocks (size > 0) of block type 2 (COMMON_CAPS) and 3 (PLATFORM_CAPS)
that come right after the version metadata ([AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), section 1; KGSL
`gen8_gmu_process_caps`). The two older images have neither capability blocks nor version metadata blocks, so COMMON
bit 0 (VERSION_INFO) is absent and KGSL reads their versions from the DTCM words.

Version-dependent behaviour in KGSL: hardware fences are registered only when the HFI minor version is 7 or more; the
active time in `TS_RETIRE` is computed by the host only when the HFI minor version is below 4; the host gives up the GPU
interrupt when the core version is 5.1.6 (0x50010006) or more. All four images meet all three thresholds.

Capability gating: the gen80200 PLATFORM_CAPS byte 0xff sets bits 0-7, so FAST_CONTEXT_DESTROY (bit 7) is present and
KGSL sends that feature on gen8_2_x (gen8_5_0 does not list it in its catalog entry). Bit 10 (DYNAMIC_CTX_PRI_UPDATE)
lies beyond the one-byte payload and is therefore absent, so dynamic priority updates (section 6.5) are off with this
image. KGSL's test of bit 10 does not check the payload length and reads one byte past its one-byte copy; a driver must
treat a bit beyond the payload as absent. The gen81100 payload sets bits 0-13, so both bits are present there. The
gen8_0_x and gen8_4_0 entries get no capability at all from `gen80000_gmu.bin`.

## 3. Shared memory and HFI queues

### 3.1 The HFI block

One buffer in the GMU non-cached kernel window (0x60000000 upward, [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), section 2),
mapped privileged read/write:

| Offset (bytes) | Contents |
|---|---|
| 0x000 | Queue-table header, 6 dwords: version 0, size 210 (whole table in dwords), offset of the first queue header 6 (dwords), queue-header size 12 (dwords), number of queues 3, number of active queues 3 |
| 0x018 | 17 queue headers of 12 dwords each (room for 3 default and 14 dispatch queues); only the first three are filled |
| 0x350 | Command queue (host to GMU), 4 KiB |
| 0x1350 | Message queue (GMU to host), 4 KiB |
| 0x2350 | Debug queue (GMU to host), 4 KiB |

Total size: 840 + 16 + 3 x 4096 = 13144 bytes. Each queue header: status 1 (enabled), GMU address of the queue,
type = queue id in bits 7:0 and priority 0 in bits 15:8 (rx and tx types 0), size 1024 dwords, message size 0, five
unused dwords, read index, write index (both in dwords).

The gen8 HWSCHED path writes **priority 0** for all three queues and creates **no dispatch queues**. The values 10/10/40
that [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md) section 4 gives belong to the non-HWSCHED paths only (`adreno_a6xx_hfi.c`,
`adreno_gen7_hfi.c`, `adreno_gen8_hfi.c`). Every HWSCHED path writes 0 for the three default queues: the A6xx and gen7
HWSCHED paths (`adreno_a6xx_hwsched_hfi.c`, `adreno_gen7_hwsched_hfi.c`) do the same and additionally fill dispatch
queues 3-16 with priorities 0-3 (gen7: queue 16 has priority 4, for LPAC). Gen8 keeps the 17-header table but marks
only 3 queues present. Submissions go into per-context queues instead (section 6).

Other buffers the host reserves in the same window at initialisation:

| Buffer | Size | Use |
|---|---|---|
| Big-IB list | 2000 x 12 bytes | IB list of a submission with more than 82 IBs (section 7.2) |
| Big-IB list for recurring work | 2000 x 12 bytes | Only with the LSR feature (no gen8 entry has it) |
| Virtual register bank (VRB) | 4 KiB | Section 10 |
| Trace buffer | 16 KiB | Section 13 |
| GMU init scratch, GPU boot scratch | 4 KiB each, GMU cached window | Warm boot (section 4.5) |

### 3.2 Messages

Header (one dword): message id bits 7:0, size in dwords (header included) bits 15:8, type bits 19:16 (0 command, 1
acknowledgement), NOP bit 18, RECORD bit 19, sequence number bits 31:20. Bits 18 and 19 overlap the type field; they are
only set on host-to-GMU commands, whose type is 0, and are masked off when the host compares an acknowledgement with the
command it sent. Largest message: 1 KiB (256 dwords).

The host keeps three independent sequence counters: one for HFI commands on the command queue, one for messages written
into context queues (`ISSUE_CMD`, `ISSUE_SYNCOBJ`), and one for `HW_FENCE_INFO` messages.

Writing a queue (command queue and context queues alike):

1. Compute the free space: `size - (write - read)` if `write >= read`, otherwise `read - write`. Round the message up to
   a multiple of 4 dwords. If the free space is not larger than the rounded size, the queue is full and nothing is
   written.
2. Copy the message dword by dword, wrapping at the end of the queue, and fill the rest up to the rounded size with
   0xfafafafa.
3. Write barrier, then store the new write index.
4. For the command queue only: write 1 to `GMU_HOST2GMU_INTR_SET` (0x1f994). Context queues have their own doorbell
   bits (section 7.3).

Reading the message or debug queue: if read equals write, the queue is empty. Otherwise take the header at the read
index, copy `size` dwords (wrapping), and set the read index to the next multiple of 4 dwords after the message. The
receive buffer is 35 dwords (32 payload dwords plus header and acknowledgement words); `CONTEXT_BAD` is read into a
separate 1 KiB buffer because it can be longer.

Acknowledgements: format and status codes in [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), section 4. The host waits up to
1000 ms (`HFI_RSP_TIMEOUT`) for each acknowledged command. A timeout is a GMU fault (snapshot and recovery). A non-zero
result word (acknowledgement dword 2) fails the command; 0xffffffff there means a fatal GMU error (KGSL can be set to
panic on it). The GMU answers commands in order and the host waits for each one, except
`HW_FENCE_INFO` (section 9.3), so at most one ordinary acknowledgement is outstanding at a time.

### 3.3 Interrupts and the receive thread

GMU-to-host interrupt (`hfi` line, `GMU_GMU2HOST_INTR_INFO` 0x1f992, clear 0x1f991, mask 0x1f993):

| Bit | Meaning | Host action |
|---|---|---|
| 0 | Message queue | Not unmasked until the end of the start sequence (section 4.3); from then on, wake the receive thread |
| 1 | Side message queue | Enabled and cleared, but nothing else: the gen8 handler neither wakes the thread nor reads a side queue for it |
| 2 | Debug queue | Wake the receive thread (and kick the scheduler, as for bit 0) |
| 15 | CM3 fault | GMU fault: snapshot and recovery |
| 31:16 | Out-of-band acknowledgements | Ignored in HWSCHED |

The mask register receives the complement of the enabled bits (0xffff7ff9 at first, bit 0 cleared as well once the
message queue is switched on). The handler writes only the bits it handles back to the clear register.

The receive thread loops while the message queue (when enabled), the trace buffer or the debug queue has data. Each
pass drains the message queue, then the trace buffer (section 13), then the debug queue. Messages it acts on:

| Queue | Message | Action |
|---|---|---|
| Message | Acknowledgement | Match the waiting command; for `HW_FENCE_INFO`, section 9.3 |
| Message | `CONTEXT_BAD` (150) | Section 11 |
| Message | `TS_RETIRE` (133) | Record profiling data, kick the scheduler (section 8) |
| Message | `SYNCOBJ_QUERY` (153) | Section 9.2 |
| Message | `CONTEXT_PRI_UPDATE_DONE` (157) | Section 6.5 |
| Message | `GMU_CNTR_RELEASE` (111) | Release the performance counter and force the next boot to be a cold boot |
| Message | `PLATFORM_LA` (200) | Section 15.4 |
| Message | Anything else | Read and dropped |
| Debug | `ERR` (100) | GMU fault (the error code and text are in [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), section 4) |
| Debug | `LOG_BLOCK` (102) | Print the GMU log entries from the start index to the stop index (4 dwords each, in the GMU log buffer) |
| Debug | `DEBUG` (101) | Logged |

## 4. Bring-up

### 4.1 First boot (once after probe)

In `adreno_gen8_hwsched.c`, after the CX GDSC and the GMU clocks are on:

1. Secure CX register initialisation and the slice mask (main document, section 8).
2. Compute the context-record size (section 5.3) and write VRB indices 10-12 (section 10).
3. AHB timeout detection, the CX timer, load the GMU firmware, shadow the ITCM.
4. Read the number of hardware-fence shadow entries from the device tree (`qcom,hw-fence-table-entries`, default
   8192).
5. Register the GMU log, VRB, GMU interrupt; vote minimum DDR bandwidth.
6. If the HFI minor version is 7 or more: register with the SoC hardware-fence driver (section 9.3).
7. If the core version is 5.1.6 or more: free the GPU interrupt line (the GMU handles all RBBM interrupts).
8. Vote the SOCCP power resource on (hardware-fence builds only; failure disables hardware fences and marks the next
   boot cold).
9. Start the GMU (main document, section 8), read the GPU feature information, and run the HFI start sequence
   (section 4.3).
10. If the chip has the GMU AB feature: `GET_VALUE(GMU_AB_VOTE = 122, 0)`; a reply of 1 (and a DDR channel count in the
    catalog) enables AB votes through the GMU.
11. With GMU-based DCVS: `GET_VALUE(DCVS_TUNING_PARAM = 132, subtype 0 = defaults)`; the reply carries up to 17 values,
    one per tuning key (section 15.2), which the host keeps as defaults.

### 4.2 Later boots (resume from slumber)

CX GDSC on, GMU clocks at the lowest level, thermal-sensor request, AHB timeout detection, CX timer, RSCC wake-up,
firmware reload, register configuration, GMU interrupt, SOCCP vote, clear stale faults, start the GMU, run the HFI
start sequence. Then the GPU boot of section 4.4.

### 4.3 HFI start sequence

1. Set read and write index of all three queues to 0 (the queue table is kept).
2. Start HFI as in the non-HWSCHED path (`HFI_CTRL_INIT`).
3. If a warm boot is possible (section 4.5): `WARMBOOT_CMD(EXEC_SCRATCH)` on the GMU init scratch, enable the message-queue
   interrupt, send the default votes (step 13) and stop here.
4. First boot only: `GET_VALUE(GMU_WARMBOOT = 125, 0)`; 1 enables warm boot for the life of the driver.
5. With warm boot enabled, set the RECORD bit on every following command except `WARMBOOT_CMD`, `START`, `GET_VALUE` and
   `GX_BW_PERF_VOTE`, and send `WARMBOOT_CMD(SET_SCRATCH)` with the GMU init scratch.
6. Tables: GPU performance table (main document, section 8), bandwidth table. With GMU-based DCVS:
   `FEATURE_CTRL(DCVS, 1, 3)` and the DCVS_DATA table, then the GMU_SCALING table when the chip has DDR thresholds for
   GMU clock scaling ([AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), section 6).
7. Features, in this order (enable, data); each is skipped when the chip or the driver state does not call for it:

   | Order | Feature (id) | Enable, data |
   |---|---|---|
   | 1 | ACD (12) | 1, 0, then the ACD table, then `SET_VALUE(LOG_EVENT_ON = 112, 44, 0)` (event 44, the ACD throttle profile) |
   | 2 | BCL (11) | 1, BCL data: bit 0 response type, bits 7:1, 14:8, 21:15 throttle levels 1-3 (gen8_2_x and gen8_5_0: 0x001f4ba7 = levels 83, 75, 62; every other gen8 entry: 1) |
   | 3 | CLX (21) | 1, 0, then the CLX table, `IFF_PCLX` (32) and the limits table (main document, section 8) |
   | 4 | IFPC (9) | 1, hysteresis (0x1680) |
   | 5 | MINBW (20) | 1, bits 15:0 hysteresis, bits 23:16 bandwidth index; default 0x00011e00 (hysteresis 0x1e00, index 1); only when IFPC is on |
   | 6 | THERMAL (28) | 1, 0, then the thermal table |
   | 7 | HWSCHED (1) | 1, 0 (always) |
   | 8 | KPROF (16) | 1, 0 (always) |
   | 9 | LSR (23) | 1, 0 (chips with LSR; none on gen8) |
   | 10 | PERF_NORETAIN (26) | 0, 0 when performance counters are in use |
   | 11 | BAIL_OUT_TIMER (17) | 1, 0 when long-IB detection is on (the default) |
   | 12 | GMU_STATS (18) | 1, data = countable mask in bits 23:0 and interval in bits 31:24 (off by default; mask defaults to the CM3 busy-cycles countable, interval 4) |
   | 13 | `SET_VALUE(LOG_STREAM_ENABLE = 119, 0, 1)` and `SET_VALUE(LOG_GROUP = 111, 0, mask)` | when the log stream or a log-group mask is set (off by default) |
   | 14 | `CORE_FW_START` | handle 0 (always) |
   | 15 | HW_FENCE (25) | 1, 0 when hardware fences are registered; a "no entry" status means the firmware lacks the feature, and the host deregisters from the fence driver |
   | 16 | PREEMPTION (2) | 1, data = level in bits 1:0 (at most 2; 1 on every gen8 entry), "uses GMEM" in bit 2, "skip save/restore" in bit 3 |
   | 17 | `SET_VALUE(RB_GPU_QOS = 123, ring, value)` | for each ring whose QoS value is non-zero (gen8_4_0 ring 0) |
   | 18 | `SET_VALUE(RB_IB_RULE = 124, 0, hint)` | the real-time bus hint, when set |
   | 19 | `SET_VALUE(BIN_TIME = 117, 1, value)` | value bits 31:4 = 10000 (ms), bits 3:0 = 0xf (enabled on all four rings) |
   | 20 | LPAC (24) | 1, 0 when LPAC is enabled |
   | 21 | AQE (29) | 1, 0 when the chip has AQE |
   | 22 | SOFT_RESET (0x10000001) | 1, 0 only when the driver's soft-reset flag is set, which no gen8 path does |
   | 23 | FAST_CONTEXT_DESTROY (0x10000003) | 1, 0 when the chip has the feature and the firmware has PLATFORM_CAPS bit 7 |
   | 24 | DCVS_PROFILE (0x10000002) | 1, 0 when DCVS profiles are enabled (chips with GMU DCVS and the profile feature) |

   Feature ids 0x10000001-0x10000003 are the "extended" feature numbers of `adreno_hfi.h`.
8. `START` (10). The acknowledgement is polled, not interrupt driven: poll the message-queue write index (every
   25-100 us, up to 1000 ms), read the message and serve it, and repeat until the acknowledgement arrives. Messages the
   GMU may send meanwhile: `MEM_ALLOC` (section 5), `GMU_CNTR_REGISTER` ([AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md),
   section 9.4), `PROCESS_TRACE` (drain the trace buffer), `PLATFORM_LA` (section 15.4). Any other message is a start
   failure (snapshot, then error). Afterwards clear bit 0 of `GMU_GMU2HOST_INTR_CLR`.
9. With warm boot enabled: send `START` once more with RECORD and NOP set, so the firmware stores it for replay without
   running it again.
10. Unmask the message-queue interrupt (bit 0) and switch to interrupt-driven receive.
11. With warm boot enabled: `WARMBOOT_CMD(QUERY_SCRATCH)` on the GMU init scratch.
12. Mark HFI started.
13. Default votes. With host DCVS: the normal kernel power-level and bus votes (`GX_BW_PERF_VOTE`). With GMU DCVS,
    without the RECORD bit: `SET_VALUE(DCVS_ENABLE = 131, 0, on/off)` when it changed while the GMU was off;
    `SET_VALUE(MAX_GPU_THERMAL_INDEX = 108, 0, n - thermal level)` when a thermal limit applies;
    `SET_VALUE(MIN_GPU_PERF_INDEX = 105, 0, n - min level)` and `SET_VALUE(MAX_GPU_PERF_INDEX = 104, 0, n - max level)`
    when the user limits differ from the full range (n = number of power levels; KGSL's level 0 is the fastest, the
    GMU's index counts upward from the slowest); `SET_VALUE(DCVS_TUNING_PARAM = 132, key, value)` for each tuning key
    the user changed.

### 4.4 Booting the GPU through the GMU

The host does not write the ring buffer, so CP initialisation is sent to the GMU as raw PM4 dwords.

Before the boot, the host programs the microcode bases itself: `CP_SQE_INSTR_BASE` and, on chips with AQE,
`CP_AQE_INSTR_BASE_0` (the AQE that serves BV) and, with LPAC enabled as well, `CP_AQE_INSTR_BASE_1` (the AQE that
serves LPAC), both pointing at the same AQE image (main document, section 7).

Cold boot:

1. `WARMBOOT_CMD(SET_SCRATCH)` with the GPU boot scratch (RECORD still on, so the next steps are recorded).
2. `ISSUE_CMD_RAW` (131) whose payload is the `CP_ME_INIT` packet of the main document (section 7). Wait for the
   acknowledgement, then poll `GMU_AO_GPU_CX_BUSY_STATUS` (0x23b0c) until bit 23 is clear, up to 200 ms.
3. Load the zap shader. If it loaded: `ISSUE_CMD_RAW` with the two dwords `CP_SET_SECURE_MODE` (type-7 header, count 1)
   and 0, then the same idle poll. If there is no zap shader: write `RBBM_SECVID_TRUST_CNTL` (0xf400) = 0 directly.
4. With LPAC: `ISSUE_LPAC_CMD_RAW` (135) with the same `CP_ME_INIT` dwords, then poll `GMU_AO_LPAC_BUSY_STATUS` (0x23b30)
   bit 23 clear, up to 200 ms.
5. `WARMBOOT_CMD(QUERY_SCRATCH)` on the GPU boot scratch; with warm boot enabled, remember that the GPU boot was recorded.
6. Clear the RECORD bitmask so that no later command is recorded.

Warm boot: `WARMBOOT_CMD(EXEC_SCRATCH)` on the GPU boot scratch. The acknowledgement's status (dword 3) is 0 on success.
Status 6 (timeout) means a recorded raw command did not finish, and dword 1 is the header of that command (its id says
whether it was CP init, the secure-mode switch or LPAC CP init). Any failure clears the "recorded" flags so the next
resume is a cold boot.

After either path: program `RB_GC_GMEM_PROTECT` (it is ignored while the GPU is in secure mode, so it must come after
the switch to non-secure), and patch the power-up register list once (main document, section 8). gen8_2_x enables
hardware clock gating after the boot.

### 4.5 Warm boot conditions

A warm boot is possible when warm boot is enabled (step 4 of section 4.3), both the GMU init and the GPU boot were
recorded, and nothing forced a cold boot. A cold boot is forced by: a GMU fault, a performance counter released by the
GMU (`GMU_CNTR_RELEASE`), a hardware-fence registration failure, or an error in either warm-boot step.
[AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), section 9.8, has the `WARMBOOT_CMD` layout.

## 5. Memory requests from the GMU

### 5.1 Algorithm

The descriptor and the memory kinds are in [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), section 9.2. The host keeps a table
of up to 32 entries keyed by (memory kind, GMU handle), so that a repeated request after a resume gets the same buffer
back without a new allocation. For each `MEM_ALLOC`:

1. Kind 30 or more: error.
2. Look up (kind, handle). If found, reuse it.
3. Otherwise:
   - A kind that is not GPU-accessible gets GMU memory only. Kind 19 (IPC core) maps the register block named
     `qcom,ipc-core` in the device tree instead of allocating.
   - Kind 23 (hardware-fence queues) uses the SoC hardware-fence driver's TX/RX queue memory (section 9.3), mapped into
     the GMU.
   - Kind 22 (memstore) uses the driver's memstore (section 6.3).
   - Kinds 4 and 5 (privileged non-secure and secure preemption records) with the deferred-GMEM feature: section 5.3.
   - Anything else: allocate `size` bytes with the requested GPU and GMU mappings; the GMU address is aligned to
     `1 << (align bits 7:0)`, at least 4 KiB.
4. Fill in `gpu_addr`, `gmu_addr`, and `host_mem_handle` = `gmu_mem_handle`, and reply with an acknowledgement-type
   message with id 20: the request header, then the completed descriptor.

Buffers whose descriptor asks the host to zero them are cleared again at every power-down (section 12).

### 5.2 Preemption record sizes

The GMU learns the record sizes from VRB indices 10-12 (section 10): total, AQE part and GMEM part, in KiB. The total is
the per-chip size of section 2 (or `GEN8_CP_CTXRECORD_SIZE_IN_BYTES` when the catalog has none); the GMEM part is the
GMEM size for the enabled slices; the AQE part comes from the SQE image's record table (main document, section 10).

### 5.3 Deferred GMEM allocation

On chips with `DEFER_GMEM_ALLOC` (gen8_2_x, gen8_5_0, gen8_9_0), a request of kind 4 (non-secure) or 5 (secure)
describes the four per-ring records of `total` bytes each in one buffer. The GMU may shrink the request by the GMEM part
when ring 0 does not need it (request size = 4 x total - GMEM). Layout and allocation (`adreno_hwsched.c`,
`alloc_map_non_gmem` and `adreno_hwsched_alloc_preempt_record_gmem`):

1. Reserve GPU virtual space (and, if the descriptor asks for GMU access, GMU virtual space) for the whole request,
   without backing it.
2. The records follow each other in ring order 0, 1, 2, 3. Each record is its non-GMEM part (`total - GMEM` bytes)
   followed directly by its GMEM part (`GMEM` bytes). Record 0 starts at offset 0; record `n` starts at `n x total`, or
   at `n x total - GMEM` when the request was shrunk (ring 0 then has no GMEM part).
3. At the `MEM_ALLOC` request, back and map only the four non-GMEM parts, at those offsets, for the GPU and (when
   requested) the GMU.
4. When the first context of ring level 1, 2 or 3 is created, or a priority change (section 6.5) moves a context to a
   level whose GMEM part is missing, back the GMEM part of that level's record right after its non-GMEM part, mapped for
   the GPU only. LPAC contexts and ring 0 never need one. Secure contexts use the kind-5 buffer. A failure fails the
   context creation.

The commit that introduced this (717e1cd) states that the GMU assumes the records are virtually contiguous, which is
why the whole range is reserved first. The record contents belong to the CP firmware (main document, section 10). At
every power-down the host zeroes the four non-GMEM parts (not the GMEM parts), in addition to the buffers of section
5.1 that ask for zeroing.

## 6. Contexts

### 6.1 Context queue

Each context gets, on its first submission, a 4 KiB queue in the non-cached window (privileged read/write) and, with
hardware fences, a second 4 KiB buffer for its output fences. The queue starts with a 12-dword header:

| Dword | Field | Written by |
|---|---|---|
| 0 | Version (0) | Host |
| 1 | GMU address of the queue data (queue address + 48) | Host |
| 2 | Data size in dwords ((4096 - 48) / 4 = 1012) | Host |
| 3 | Timestamp of the last output hardware fence the GMU sent to the TX queue | GMU |
| 4 | Timestamp of the last sync object the GMU has consumed | GMU |
| 5 | Read index (dwords) | GMU |
| 6 | Write index (dwords) | Host |
| 7 | GMU address of the output-fence buffer | Host |
| 8 | Size of the output-fence buffer (4096) | Host |
| 9-11 | Unused | |

### 6.2 Registration

Sent the first time a context submits after it was created or after the GMU lost it (slumber, reset):

1. `REGISTER_CONTEXT` (128), acknowledged: context id; flags; 64-bit page-table address = TTBR0 of the context's page
   table with the ASID in bits 63:48; context id again; SMMU context bank. Flags = the notify bit (5) ORed with the
   context's own flags. Those are the uAPI context flags, which the HFI flags reuse bit for bit:

   | Bits | uAPI meaning |
   |---|---|
   | 0 | Save GMEM |
   | 1 | No GMEM allocation |
   | 2 | Submit IB list |
   | 3 | Context switch |
   | 4 | Preamble |
   | 5 | Trash state (the HFI notify bit is the same bit) |
   | 6, 7 | Per-context timestamps, user-generated timestamps |
   | 8 | End of frame |
   | 9 | No fault tolerance |
   | 10 | Sync |
   | 11 | Power constraint |
   | 15:12 | Priority (0 highest, 15 lowest; 0 is replaced by 8 at creation) |
   | 16 | IFH NOP |
   | 17 | Secure |
   | 18 | No snapshot |
   | 19 | Sparse |
   | 24:20 | Type: 0 any, 1 GL, 2 CL, 3 C2D, 4 RenderScript, 5 Vulkan, 0x1e unknown |
   | 27:25 | Preemption style: 0 default, 1 ring buffer, 2 fine grain |
   | 28 | Invalidate on fault |
   | 29 | LPAC |
   | 30 | Fault information wanted |

   The HFI header names only bits 0 (HFI: preemption mode), 1 (HFI: internal switch), 3, 5, 9, 11, 12-17, 20-24 and
   25-27. KGSL passes the others unchanged. Nothing in the registration says "LPAC" except bit 29; the only other LPAC
   signal is the doorbell bit used for that context's submissions (section 7.3). Which of the two the firmware uses is
   not public (section 18); a driver sends both, as KGSL does.
2. With DCVS profiles enabled and a profile that user space registered for the process and the GMU accepted
   earlier: `PLATFORM_LA` profile registration again (section 15.4), because the GMU lost it at slumber.
3. `CONTEXT_POINTERS` (134), acknowledged: context id; 64-bit start-of-pipe timestamp address and 64-bit end-of-pipe
   timestamp address in the memstore (section 6.3); 64-bit user context-record address (0 unless user space supplied
   one); version 1; GMU address of the context queue; GMU address of the DCVS profile area (the process's profile buffer
   GMU address plus half its size).
4. With GMU DCVS, a power constraint set on the context and the power-constraint flag: `CONTEXT_RULE` (140), section 15.3.

### 6.3 Memstore

8 pages (32 KiB with 4 KiB pages) of 40-byte slots, one per context id, at `memstore + id x 40`:

| Offset | Field |
|---|---|
| 0 | Start-of-pipe timestamp (written by the CP when a submission starts) |
| 8 | End-of-pipe timestamp (written when it completes) |
| 16 | Preempted flag |
| 24 | Reference wait timestamp (unused) |
| 32 | Current context |

Odd dwords (4, 12, 20, 28, 36) are padding. Slot 0 is the global slot. The number of context slots is 32768 / 40 - 2 - 4
= 813 (2 reserved, 4 ring slots); the last one is reserved for the global context. The memstore is also handed to the
GMU through `MEM_ALLOC` kind 22.

### 6.4 Unregistration

When a context is destroyed:

1. If the context is not registered with the GMU, or the GPU is in slumber, skip to step 3 after handing its pending
   output fences to the CPU path (section 9.3).
2. Take an active-power vote and send `UNREGISTER_CONTEXT` (129): context id and the last timestamp the host submitted
   on that context. The host does not wait for the context's work first; the GMU acknowledges once it is done with
   the context, so the host waits up to 30 s (with the device lock released). A timeout or a failed write is a GMU fault.
   After the acknowledgement, every in-flight output fence must be at or below the queue header's dword 3 (one that is
   not is a hardware-fence fault), and fences never sent to the GMU are sent now, one at a time with acknowledgement,
   with the "skip memstore" flag (section 9.3).
3. Write the context's last timestamp into its memstore start- and end-of-pipe slots, and the last sync-object
   timestamp into queue header dword 4, so that nothing waits on the destroyed context, then mark it unregistered.

With the FAST_CONTEXT_DESTROY feature enabled the host side is the same (KGSL only names the feature in its timeout
message). The KGSL commit that added it (ca90af4) says it shortens context destruction while the GPU is busy on a
higher-priority ring, so that the `UNREGISTER_CONTEXT` acknowledgement does not time out; how the firmware achieves this
is not public, and a driver does not need to know (section 18).

On power-down and before a reset the host does not send `UNREGISTER_CONTEXT`. It sets each context queue's read index
equal to its write index, marks the context unregistered, and resets the context's internal timestamp to 0, so the
next submission registers it again.

### 6.5 Priority changes

Only on chips with dynamic context priority and firmware with PLATFORM_CAPS bit 10 (of the public images only
`gen81100_gmu.bin` has it, section 2). KGSL takes the request from a sysfs node. The ring level is
`priority x 4 / 16`. LPAC contexts, and changes to or from ring 0 (level 0 is kept for real-time work), are refused. While
the GPU is in slumber or the context is unregistered, the change is kept and sent at the next registration.
Otherwise `CONTEXT_PRI_UPDATE` (156): version 1, context id, new priority, 64-bit flags 0 (acknowledged). The GMU later
sends `CONTEXT_PRI_UPDATE_DONE` (157): context id, current priority, new priority. Only then does the host store the new
priority in the context and in bits 15:12 of its flags.

## 7. Submission

### 7.1 `ISSUE_CMD`

Written into the context queue, not acknowledged:

| Dword | Field |
|---|---|
| 0 | Header: id 130, type 0, size, sequence number from the submission counter |
| 1 | Context id |
| 2 | Flags: bit 5 notify (always), bit 4 profiling, bit 8 end of frame, bit 9 indirect, bit 20 NOP submission |
| 3 | Timestamp |
| 4, 5 | GPU address (low, high) of the user profiling buffer entry, when bit 4 is set |
| 6 | Number of IBs |
| 7 | GMU address of the big-IB list, when bit 9 is set |
| 8.. | Per IB, 12 bytes: 64-bit GPU address, then the size in **bytes** (KGSL copies its memory-object size, which is the user's dword count times 4; [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md) section 9.5 says dwords, which KGSL's code does not support) |

A submission that the driver must skip (it was cancelled by a fault) is sent with no IB entries: only the header, so the
GMU retires its timestamp without running anything. A marker (a submission that only carries a timestamp) whose
timestamp has already retired is not sent at all; the host just releases the output hardware fences up to it.

### 7.2 Large IB lists

At most (1024 - 32) / 12 = 82 IBs fit in the message. With more, the IB entries go into the big-IB buffer (up to 2000
entries), its GMU address goes in dword 7, flag bit 9 is set and the message stops after dword 7. Only one such submission
may be in flight: the host does not send another until the GMU has retired it.

### 7.3 Doorbell

After writing the message the host sets one bit in `GMU_HOST2GMU_INTR_SET`:

| Context | Bit, normal | Bit, when a sync object is still pending |
|---|---|---|
| With preemption: ring level `min(priority / 4, 3)` = 0..3 | 2 + level (2..5) | (2 + level) + 5 (7..10) |
| With preemption: LPAC (level 4) | 6 | 11 |
| Without preemption: graphics | 2 | 7 |
| Without preemption: LPAC | 3 | 8 |

"A sync object is still pending" means the context's last sync-object timestamp is newer than dword 4 of its queue
header. Bit 0 of the same register is the command-queue doorbell (section 3.2).

### 7.4 Recurring work (LSR)

`ISSUE_RECURRING_CMD` (141) on the command queue, acknowledged: the same 8-dword layout with flag bit 18 (start) and the
IB list, or bit 19 (stop) with no IBs. It needs the LSR feature, which no gen8 entry has. In this KGSL version the gen8
code builds the IB entries but sends only the 8-dword header (the size it passes covers the header only), so with up to
82 IBs the list never reaches the GMU. This looks like a KGSL defect and is recorded in section 18; it does not matter
for any current gen8 chip.

## 8. Retirement and idle

Completion is read from the memstore: a submission is done when its context's end-of-pipe timestamp has reached its
timestamp (compared with wrap-around). The GMU sends `TS_RETIRE` (133) after a retirement; the host uses it only to
schedule its retire work and to record profiling data (layout in [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), section 9.6). With
an HFI minor version below 4, the host computes the active time as end-of-pipe minus start-of-pipe itself.

The GPU is idle for the host when no submission is in flight. On the first submission after idle the host takes an
active-power vote. Before slumber it drains its own queue for up to 100 ms and waits for every in-flight submission to
retire.

## 9. Sync objects and hardware fences

### 9.1 Input fences (`ISSUE_SYNCOBJ`)

A wait on fences that the SoC hardware-fence controller can signal is passed to the GMU instead of being waited for by
the CPU. `ISSUE_SYNCOBJ` (152) goes into the context queue (not acknowledged):

| Dword | Field |
|---|---|
| 0 | Header: id 152, size, sequence number from the submission counter |
| 1 | Version (0) |
| 2 | Flags (0) |
| 3 | Sync-object timestamp: a per-context counter, incremented once per sync object |
| 4 | Number of fence objects |
| 5.. | Fence objects, 8 dwords each |

Fence object: dword 0 = size in dwords (8) in bits 15:0, version 0 (KGSL's comment puts the version field at bits 23:15
or 23:16; it is always 0); dword 1 = hash index from the fence driver (external fences); dwords 2-3 = fence context;
dwords 4-5 = sequence number; dwords 6-7 = flags: bit 0 KGSL fence, bit 1 already signalled, bit 2 software status
queried, bit 3 software signalled, bit 4 software pending. For a KGSL fence (one of the GPU's own output fences) the
context is the KGSL context id and the sequence number its timestamp, and no hash index is needed. For an external fence
the host first registers the GMU as a waiter with the fence driver, which returns the hash index. At most
(1024 - 20) / 32 = 31 objects fit in a message.

The GMU reports consumption by writing the sync-object timestamp into dword 4 of the context queue header; a sync object
is done when that value has reached its timestamp.

### 9.2 Fence status queries

When the GMU suspects a missed signal it sends `SYNCOBJ_QUERY` (153): version, context id, sync-object timestamp, and four
32-bit bitmasks, bit `n` asking about fence object `n` (up to 128). The host finds the sync object by (context,
timestamp) and answers with a command (type 0, not an acknowledgement) with the same id 153 on the command queue,
waiting for the GMU's acknowledgement: version, context id, timestamp, and the four bitmasks with a bit set for each
queried fence that has already signalled in software. If the sync object is not found and its timestamp is newer than
queue header dword 4, the host declares a hardware-fence fault. A query for a context that is already bad is ignored.

### 9.3 Output fences (`HW_FENCE_INFO`)

When user space asks for an output fence on a context timestamp, and hardware fences are enabled, the host creates a
hardware fence in the SoC fence driver (which returns a hash index) and tells the GMU to signal it when the timestamp
retires.

`HW_FENCE_INFO` (151), on the command queue: version, context id, error, then 64-bit fence context, 64-bit sequence
number (the timestamp), 64-bit flags (bit 0: skip the memstore check, signal at once) and 64-bit hash index; 48 bytes.

Rules the host follows:

1. A hardware fence is created only for timestamps that increase, and only while the fence driver's TX queue has more free
   entries (computed from its read and write index and packet size) than the fences already pending, and the context has
   fewer than 4096 / 48 - 1 = 84 entries outstanding. Otherwise the fence stays a software fence.
2. A fence whose timestamp has not been submitted to the GMU yet is queued in the context (sorted by timestamp) and sent
   right after the `ISSUE_CMD` that carries the timestamp.
3. Fences are normally sent without waiting for the acknowledgement. The host counts unacknowledged fences; at 20 it
   stops submitting new work, puts fence creators to sleep and starts a 200 ms timer. When the count drops to 10, it
   resumes. If the timer expires first, it is a hardware-fence fault (snapshot and recovery). An acknowledgement whose
   dword 2 is non-zero is a fault as well.
4. Where several fences must go out in a row (context destruction, recovery), each is sent and its acknowledgement
   waited for before the next.
5. When the GMU has placed the fence in the fence controller's TX queue, it writes the fence's timestamp into dword 3 of
   the context queue header. Fences at or below that value are finished and released.
6. While the GPU is in slumber, the CPU signals due fences itself through the fence driver (the SOCCP must be powered).

Power: the SOCCP resource is voted on at every GMU boot and off at slumber. A failed vote disables hardware fences and
forces a cold boot.

## 10. Virtual register bank values on A8xx

The VRB layout is in [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), section 5; its GMU address goes in `GMU_GENERAL_11` (0x1f9cb)
before the GMU starts. Values the gen8 HWSCHED host writes or reads:

| Index | Value on gen8 |
|---|---|
| 0 | Number of dwords (1024) |
| 2 | GMU address of the trace buffer |
| 3 | Hardware-fence shadow entries (device tree, default 8192) |
| 4 | OpenCL no-fault-tolerance timeout from the catalog (section 2) |
| 5-8 | Read by the host for preemption statistics (total, level 0, level 1A, level 1B); older firmware without them answers `GET_VALUE(PREEMPT_COUNT = 120)` instead |
| 10, 11, 12 | Context-record total, AQE and GMEM sizes in KiB (section 5.2) |
| 17 | Non-zero to make CX debug-controller interrupts a fault (error 656) |

## 11. Faults and recovery

### 11.1 `CONTEXT_BAD`

Layout in [AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), section 9.7: version; (context id, fault-tolerance policy, timestamp)
for the graphics queue and for LPAC; error code; payload sections. The policy word uses KGSL's fault-tolerance bits: 0
off, 1 replay, 2 skip IB, 3 skip frame, 4 disable, 5 temporarily disable, 6 throttle, 7 skip command. A section of type 2
(ring buffer) may appear once per ring, keyed by its ring id.

Error codes (`adreno_hfi.h`):

| Code | Meaning | Payload key the host reads |
|---|---|---|
| 600 | CP hardware error | |
| 601 | GPU hardware hang | |
| 602 | Preemption timeout | Section 3 keys 1, 2 (current and next ring), then section 2 read/write pointers of both rings |
| 603 | Software hang (GMU timeout on a context) | |
| 604 / 610 / 615 | CP opcode error on BR / BV / LPAC | Section 1 key 1 / 4 / 7: the opcode |
| 605 / 611 / 618 | Protected-register error on BR / BV / LPAC | Key 2 / 5 / 8: bit 20 = read (else write), bits 17:0 = register offset |
| 606 / 614 / 619 | Illegal instruction BR / BV / LPAC | |
| 607 / 613 / 616 | Microcode error BR / BV / LPAC | |
| 608 / 612 / 617 | Ring hardware fault BR / BV / LPAC | Key 3 / 6 / 9: `CP_HW_FAULT` status |
| 609 | GPC error | |
| 620 | LPAC software hang | |
| 621 | Software fuse violation | Key 10: fuse status |
| 622-625 | AQE0 opcode, microcode, hardware fault, illegal instruction | Keys 11 (opcode), 12 (hardware fault) |
| 626-629 | AQE1, the same four | Keys 13, 14 |
| 630 | Sync-object timeout | The host finds and logs the waiting sync object in the context queue |
| 631-635 | DDE_BR hardware fault, opcode, microcode, protected, illegal instruction | Keys 24, 22, -, 23, - |
| 636-640 | DDE_BV, the same five | Keys 28, 26, -, 27, - |
| 641-643 | BR / BV / LPAC software fault | Keys 15 / 16 / 17 |
| 644, 645 | AQE0 / AQE1 software fault | Keys 18 / 20 |
| 646, 647 | AQE0 / AQE1 protected error | Keys 19 / 21, decoded as for 605 |
| 648, 649 | DDE_BR / DDE_BV software fault | Keys 25 / 29 |
| 650 | CP AHB error (non-fatal) | Key 30: two values, `CP_RL_ERROR_DETAILS_0` and `_1` |
| 651 | ATB asynchronous FIFO overflow (non-fatal) | |
| 652 | RBBM ATB buffer overflow (non-fatal) | |
| 653 | UCHE out-of-bounds access | |
| 654 | UCHE trap interrupt (non-fatal) | |
| 655 | TSB write error (non-fatal) | Key 31: address low; then a word with address high in bits 16:0 and the master id in bits 31:23 |
| 656 | Debug-controller interrupt (only with VRB index 17 set) | |
| 700 | Unknown CP error | |

For the software-fault codes (641-649), bit 12 of the status value means an SMMU fault: the host treats it as an IOMMU
stall and always does a hard reset.

### 11.2 Host reaction

1. Read the whole message into the 1 KiB fault buffer.
2. Errors 650, 651, 652, 654 and 655 are logged and the buffer is cleared: no recovery. 653 is logged and then handled
   as fatal.
3. Otherwise read the reset policy from section 4 key 1: 0 none, 1 soft reset, 2 hard reset. Record a hard fault and
   wake the dispatcher.
4. The dispatcher halts submission, takes a snapshot and finds the faulting submissions by (context id, timestamp) for
   graphics and LPAC. With an SMMU stall the GMU cannot send `CONTEXT_BAD`, so the host takes the oldest in-flight
   submission instead.
5. For each faulting submission: force its timestamp into the context's memstore start- and end-of-pipe slots (so it
   counts as retired), and mark the context guilty if it has "invalidate on fault" or "no fault tolerance", or the error
   is 603 or 621, or the context faulted more than 3 times within 2000 ms. A guilty context is invalidated: its pending
   work is cancelled and later submissions fail.
6. Error 630 only produces a GMU snapshot and a hard reset; no submission is blamed.
7. Recover (sections 11.3 and 11.4).

GMU faults (acknowledgement timeout, `ERR` on the debug queue, CM3 fault interrupt, hardware-fence faults, a missing
sync object) skip steps 2-5 and go straight to a hard reset with a GMU snapshot. A watchdog bite interrupt from the GMU
AO block (`GMU_AO_HOST_INTERRUPT_STATUS` bit 0) is masked, an NMI is sent to the GMU
([AdrenoGmu.Hfi.md](AdrenoGmu.Hfi.md), section 7), and it is handled as a GMU fault.

### 11.3 Soft reset

Defined in KGSL but not reachable on gen8: it needs the driver's soft-reset flag, which nothing in the gen8 code sets, so
the GMU never gets the SOFT_RESET feature and should never request policy 1. The sequence, for completeness:

1. Halt the GX side of GBIF (`RBBM_GBIF_HALT` bit 0, wait for the acknowledgement).
2. `RBBM_SW_RESET_CMD` (0x073) = 1, wait 100 us, then re-run the GPU start (main document, section 7, without the CP).
3. Reply to `CONTEXT_BAD`: an acknowledgement-type message with id 150, the `CONTEXT_BAD` header and an error word 0.
4. Poll `GMU_CM3_FW_INIT_RESULT` (0x1f81c) until bits 11:9 read 6, up to 1000 ms.
5. Reprogram the microcode base registers, boot the GPU (section 4.4), then ring the doorbell again for every
   submission still in flight (submissions that need no replay are retired instead).
6. For a guilty context: send its detached output fences, clear the fence throttle, unregister it (section 6.4) and
   write its last timestamp into its memstore slots.

On gen8 the soft-reset routine returns "not supported" at once, and the dispatcher then performs the hard reset.

### 11.4 Hard reset and replay

1. Complete every waiter for a `UNREGISTER_CONTEXT` acknowledgement (the GMU state is being thrown away).
2. Disable the GMU interrupts, stop HFI (drain the queues), force the GMU off (forced power collapse, main document,
   section 15), and reset the context queues as for slumber (section 6.4).
3. Cold boot the GMU and the GPU (sections 4.2-4.4; the fault forced a cold boot).
4. Replay: resubmit every submission that has not retired, in order, through `ISSUE_CMD` (contexts register again on
   the way). Cancelled submissions go out with no IBs (section 7.1).
5. Resend the in-flight output fences of every context, then the fences of contexts destroyed during the fault, each
   with acknowledgement. Clear the hardware-fence throttle.
6. If the recovery itself fails, KGSL stops the kernel (`BUG`); a driver should mark the device lost instead.

## 12. Slumber

1. Wait for the GMU to reach its lowest idle level.
2. `PREPARE_SLUMBER` (33): bandwidth index, and frequency index = number of levels - default level - 1.
3. `POWER_COUNTER_ENABLE` = 0, `GMU_CX_FALNEXT_INTF` (0x1f7ed) = 1.
4. Wait for idle, put RSCC to sleep, halt GBIF (main document, section 15).
5. Stop HFI: drain the message and debug queues, mask the interrupts.
6. Reset the context queues and mark all contexts unregistered (section 6.4) without messages.
7. Clear the GMU buffers whose descriptor asked to be zeroed (section 5.1) and, with deferred GMEM allocation, the
   non-GMEM parts of the preemption records (section 5.3).
8. Vote SOCCP off.

## 13. Trace buffer

A 16 KiB buffer whose GMU address goes in VRB index 2. The GMU writes event packets into it and sends `PROCESS_TRACE`
(155) when it is 80 % full, or when the host has not moved the read index for 5 ms.

Header (dwords):

| Dword | Field | Written by |
|---|---|---|
| 0 | Magic | GMU |
| 1 | Metadata: drop mode 1 in bits 31:30 (drop new packets when full), header version 1 in bits 3:0 | Host |
| 2 | Threshold, percent (80) | Host |
| 3 | Size in bytes (16384) | Host |
| 4 | Read index, dwords, relative to the payload | Host |
| 5 | Write index, dwords | GMU |
| 6 | Payload offset, dwords from the start of the buffer | GMU |
| 7 | Payload size, dwords | GMU |
| 8, 9 | Cookie (64-bit; the host puts the buffer's GMU address here) | Host |
| 10 | Timer, ms (5) | Host |
| 11 | Log type (1 = HWSCHED) | Host |

KGSL's comment on the metadata field names bit 31 for the drop mode while its code writes the value 1 into bits 31:30,
which sets bit 30; this file follows the code.

Packet: header (bits 15:0 sequence number, bits 27:16 size in dwords, bit 30 skip, bit 31 valid), trace id, 64-bit
always-on timestamp, payload. The packet is read at payload offset + read index. A packet without the valid bit is
corruption: move the read index to the write index and ignore the buffer until the next resume. A packet with the skip
bit is stepped over without decoding and without checking its sequence number. Gaps in the sequence numbers mean
dropped packets. Advance the read index by the packet size, modulo the payload size.

| Id | Event | Payload |
|---|---|---|
| 1 | Preemption triggered | current ring, next ring, `CP_CONTEXT_SWITCH_CNTL` value |
| 2 | Preemption done | previous ring, next ring, `CP_CONTEXT_SWITCH_CNTL` value |
| 3 | External hardware fence signalled | 64-bit context, 64-bit sequence number, flags |
| 4 | Sync object retired | context id, timestamp |
| 5 | DCVS power level | new level, previous level, flags (bit 0 vote, 1 strict frame, 2 non-linear up, 3 non-linear down), then 16-bit penalty up, penalty down, first and subsequent step-down counts, minimum and maximum frequency, samples up, samples down, target FPS, modulation percent, average busy, padding |
| 6 | DCVS bus level | GPU level, bus level, AB in MB/s |
| 7 | DCVS power statistics | 64-bit total time, GPU busy time, RAM wait, RAM time; 16-bit aggregated maximum level, padding |
| 8 | Power constraint | type, value, status, owning context |
| 9 | DCVS profile | action (1 register, 2 activate, 3 deactivate), profile, attributes |
| 10 | Preemption information | level information, reason |
| 11 | Context priority update requested | 16-bit context id, 16-bit priorities (new in 15:8, current in 7:0), flags, last submitted timestamp |
| 12 | Context priority update done | 16-bit context id, 16-bit priorities as for 11 |
| 13 | Context priority update deferred | 16-bit context id, 16-bit priorities as for 11, last timestamp |

## 14. Profiling

With profiling on a submission (flag bit 4), the GMU does the user profiling for that submission into the user
profiling buffer entry whose address is in dwords 4-5 (KGSL only sets the flag and the address). The entry is the
uAPI `kgsl_cmdbatch_profiling_buffer`, five 64-bit fields: submit wall-clock seconds and nanoseconds, GPU ticks at
submission, at start and at completion. The host fills the wall-clock and submission fields before it publishes the
write index; which of the tick fields the GMU writes is not stated in KGSL.
`TS_RETIRE` returns the submit-to-ring, start-of-pipe, end-of-pipe and retire times for the kernel's statistics.

## 15. Frequency scaling and power hints

### 15.1 Host DCVS

On chips without GMU DCVS (gen8_0_x, gen8_4_0, gen8_3_0, gen8_6_0, gen8_8_0, gen8_17_0) the kernel governor chooses the
level and sends `GX_BW_PERF_VOTE` (30), as in the non-HWSCHED path. A debugfs switch can force host DCVS on any chip.

### 15.2 GMU DCVS

The firmware runs the governor (algorithm 3, "parity with the host governor"), from the DCVS_DATA table sent at start.
The host limits it with `SET_VALUE` (section 4.3, step 13) whenever user limits or thermal limits change while the GMU is
up, and stores the change for the next boot otherwise. Tuning keys for `DCVS_TUNING_PARAM` (132), subtype = key:

| Key | Parameter | Key | Parameter |
|---|---|---|---|
| 0 | Busy penalty up | 9 | Strict frame |
| 1 | Busy penalty down | 10 | Non-linear ramp up |
| 2 | First step-down count | 11 | Non-linear ramp down |
| 3 | Subsequent step-down count | 12 | Modulation percent |
| 4 | Minimum GPU frequency | 13 | Bus minimum frequency |
| 5 | Maximum GPU frequency | 14 | Bus maximum frequency |
| 6 | Target FPS | 15 | Minimum AB (MB/s) |
| 7 | Samples up | 16 | Maximum AB (MB/s) |
| 8 | Samples down | | |

`GET_VALUE(132, 0)` returns the firmware defaults and `GET_VALUE(132, 1)` the aggregated values in force. 0xffffffff
means "invalid value", and 0xfffffffe in an acknowledgement means "invalid data".

### 15.3 Context power constraints

`CONTEXT_RULE` (140), acknowledged: context id, type, sub-type. Type 0 removes the constraint and type 1 sets a
power-level constraint; the sub-type is the level hint user space gave (0 minimum, 1 maximum). Sent only with GMU DCVS,
when the context is registered and the GPU is on; at registration otherwise (section 6.2). Types 2 and 3 (L3 cache
votes) are handled by the host and never sent.

### 15.4 `PLATFORM_LA`

GMU to host, sub-type 0 "scale GMU": the payload is a GMU frequency index from 1 to the number of GMU frequencies; the
host switches the GMU clock to level index - 1. Host to GMU, sub-type 0 "profile register": version 2, GMU address of
the profile area (profile buffer + half its size) and GMU address of the profile attributes (the buffer's start),
acknowledged; sent only while the GPU is on.

## 16. Summary of message use on gen8

| Id | Name | Queue | Acknowledged | Section |
|---|---|---|---|---|
| 10 | START | command | yes (polled) | 4.3 |
| 11, 12, 13 | FEATURE_CTRL, GET_VALUE, SET_VALUE | command | yes | 4.3, 15 |
| 14 | CORE_FW_START | command | yes | 4.3 |
| 15 | TABLE | command | yes | 4.3 |
| 30 | GX_BW_PERF_VOTE | command | yes | 15.1 |
| 33 | PREPARE_SLUMBER | command | yes | 12 |
| 128, 129 | REGISTER_CONTEXT, UNREGISTER_CONTEXT | command | yes (129 up to 30 s) | 6 |
| 130 | ISSUE_CMD | context | no | 7 |
| 131, 135 | ISSUE_CMD_RAW, ISSUE_LPAC_CMD_RAW | command | yes | 4.4 |
| 134 | CONTEXT_POINTERS | command | yes | 6.2 |
| 140 | CONTEXT_RULE | command | yes | 15.3 |
| 141 | ISSUE_RECURRING_CMD | command | yes | 7.4 |
| 150 | CONTEXT_BAD reply | command | | 11.3 |
| 151 | HW_FENCE_INFO | command | counted, not waited for | 9.3 |
| 152 | ISSUE_SYNCOBJ | context | no | 9.1 |
| 153 | SYNCOBJ_QUERY reply | command | yes | 9.2 |
| 154 | WARMBOOT_CMD | command | yes | 4.3, 4.4 |
| 156 | CONTEXT_PRI_UPDATE | command | yes | 6.5 |
| 201 | PLATFORM_LA | command | yes | 15.4 |
| 20 | MEM_ALLOC (from GMU) | message | host replies | 5 |
| 110 / 111 | GMU_CNTR_REGISTER / RELEASE (from GMU) | message | host replies to 110 | 3.3 |
| 133 | TS_RETIRE (from GMU) | message | no | 8 |
| 155 | PROCESS_TRACE (from GMU) | message | no | 13 |
| 157 | CONTEXT_PRI_UPDATE_DONE (from GMU) | message | no | 6.5 |
| 200 | PLATFORM_LA (from GMU) | message | no | 15.4 |
| 100, 101, 102 | ERR, DEBUG, LOG_BLOCK (from GMU) | debug | no | 3.3 |

## 17. Implementation order

1. GMU bring-up and HFI start without HWSCHED (main document, section 8). Test: `START` is acknowledged.
2. The HWSCHED start sequence with only the HWSCHED and KPROF features, serving `MEM_ALLOC`. Test: `START` is
   acknowledged and every request was answered.
3. GPU boot through `ISSUE_CMD_RAW`. Test: the busy bit clears within 200 ms; with a zap shader, the secure-mode switch
   idles too.
4. One context, one `ISSUE_CMD` with an IB that writes a value. Test: the value appears, the memstore end-of-pipe
   timestamp reaches the submission's timestamp, and `TS_RETIRE` arrives.
5. Preemption feature and four priorities. Test: a high-priority submission completes while a long low-priority one is
   running (trace ids 1 and 2 show the switch).
6. Faults: a protected-register write in an IB. Test: `CONTEXT_BAD` with error 605 and the register offset; the hard
   reset and the replay of the other contexts' work succeed.
7. Slumber and resume, then warm boot. Test: after resume, contexts register again and work runs; with warm boot the
   `EXEC_SCRATCH` acknowledgements report status 0.
8. Sync objects and hardware fences, only where the SoC fence controller is driven as well.

## 18. Open questions and hardware tests

Firmware internals that KGSL does not show and that a driver does not need (searched: every gen8 and shared HWSCHED file
of the KGSL tree named in the header, and the commit messages of its history):

- **Which context-flag bits the firmware reads** (the uAPI-only bits 2, 4, 6-8, 10, 18, 19, 28-30), above all whether
  bit 29 or the LPAC doorbell bit (section 7.3) tells it that a context is LPAC. A driver passes the flags unchanged and
  rings the LPAC doorbell, as KGSL does, and works either way. To find out on hardware: register an LPAC-capable
  context with bit 29 clear and see which ring its work lands on (trace ids 1/2 or the LPAC busy bit).
- **How FAST_CONTEXT_DESTROY works inside the firmware**. Its purpose is stated (section 6.4) and the host protocol is
  unchanged, so a driver needs nothing more. To measure it: time the `UNREGISTER_CONTEXT` acknowledgement for a
  low-priority context while a high-priority ring is busy, with and without the feature (gen80200 or gen81100 image).

Needs a hardware test (the behaviour is recorded from KGSL; only a run can confirm it):

- **Queue priority 0**: every HWSCHED path writes priority 0 for the three default HFI queues (section 3.1). Check that
  the gen8 GMU serves the command and message queues with these headers (`START` is acknowledged).
- **Soft reset**: unreachable in KGSL on gen8 (section 11.3), although the gen80200 and gen81100 images set
  PLATFORM_CAPS bit 6 (SOFT_RESET). Whether the firmware ever answers with policy 1 when the SOFT_RESET feature is not
  sent is unknown. Inject a protected-register fault and read section 4 of the `CONTEXT_BAD` payload.
- **Recurring submissions**: KGSL sends only the 8-dword header with `ISSUE_RECURRING_CMD`, without the inline IB list
  (section 7.4). On a chip whose firmware accepts LSR, check whether the firmware reads IBs past the header (it would
  read stale queue memory) or needs the indirect form.
- **Capability gating**: the public gen80200 image has a one-byte PLATFORM_CAPS payload, so DYNAMIC_CTX_PRI_UPDATE
  (bit 10) is absent although KGSL's gen8_2_x entries list dynamic priority (section 2). Check whether the image
  shipped on those devices has a longer payload, and what the public image answers to `CONTEXT_PRI_UPDATE`.
- **IB size unit in `ISSUE_CMD`**: KGSL writes bytes (section 7.1). Check with an IB whose dword count and byte count
  differ in effect (an IB followed by garbage) that the GMU stops at the byte size.
- **Doorbell bits for LPAC without preemption** (bit 3) and the sync-object variants (bits 7-11): only KGSL's code
  defines them. Submit to an LPAC context with preemption off and check that the work runs.
- **Everything else** in this file: none of it has run on an A8xx.
