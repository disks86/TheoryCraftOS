# PowerVR Rogue: firmware services the Linux driver does not use

Companion to [PowerVrRogue.md](PowerVrRogue.md). The Linux `powervr` driver uses only part of the firmware interface. This file
describes the rest: what each service is for, which structures it uses and the host procedure that drives it. Command numbers and
structure layouts come from the Linux headers (`pvr_rogue_fwif.h`, `pvr_rogue_fwif_shared.h`, byte layouts in
[PowerVrRogue.FirmwareInterface.md](PowerVrRogue.FirmwareInterface.md)), because those match the open-source firmware in
linux-firmware. The procedures come from Imagination's own kernel driver, the DDK (TI's copy, branch
`linuxws/wrynose/k6.18/26.1.7036548`; file names below are relative to it). The DDK talks to its own firmware build, whose command
numbers differ (main document, section 2), so a DDK procedure must be re-encoded with the Linux numbers.

None of these services has been tried against the linux-firmware images. Each one is described as the sources give it, and
each is on the hardware-test list in the main document's section 19.

## 1. What the open-source firmware build contains

The DDK builds the linux-firmware images with `SUPPORT_OPEN_SOURCE_DRIVER_FIRMWARE=1` (`build/linux/config/core.mk`; the image
flag `OPEN_SOURCE` in the header confirms it, and `rgx_options.h` reports it as build-option bit 0). With that option the DDK's
interface headers (`include/rogue/rgx_fwif_km.h`, `rgx_fwif_shared.h`) drop these parts of the interface, some of them replaced
by padding words so the layout matches the Linux headers:

| Dropped | Consequence for a host driver |
|---|---|
| PDVFS (firmware-driven DVFS) KCCB payload and runtime fields | The PDVFS commands (`PDVFS_LIMIT_MAX_FREQ` 207, `PDVFS_LIMIT_MIN_FREQ` 212) exist in the Linux numbering but the DDK does not compile their data into this build. Treat PDVFS as unavailable. |
| Workload-estimation data in kick commands | No workload estimation. |
| TBI (thread-based interrupt) buffer, fast-path fence, firmware gcov, security-validation and ICS fault-injection fields | Debug and validation only. |
| PDUMP process-ID filter | Capture tooling only. |

Everything else in this file (ZS buffers, SLC flush, register configuration, clock-speed change, time correlation, HWPerf
control, virtualisation commands) stays in the interface.

## 2. On-demand depth/stencil and MSAA buffers (partial-render buffers)

Purpose: a render whose geometry runs out of parameter memory is split into partial renders. Each partial render must store and
reload depth, stencil and (with MSAA) the multisample buffer. With "on-demand" backing the host allocates the physical pages of
those buffers only when the firmware actually starts a partial render, and can free them afterwards.

Firmware object `rogue_fwif_prbuffer` (one per buffer, firmware-cached, in the firmware heap):

| Field | Meaning |
|---|---|
| `buffer_id` | Host-chosen ID, unique per device. The firmware reports this ID back. |
| `on_demand` | 1: the host backs the buffer on request. 0: always backed. |
| `state` | 0 UNBACKED, 1 BACKED, 2 BACKING_PENDING, 3 UNBACKING_PENDING. The host sets it at creation (BACKED for a buffer that is not on demand, UNBACKED otherwise). |
| `cleanup_sate` | Cleanup control used by the CLEANUP command and by fragment kicks. |
| `prbuffer_flags` | 0. |

Use in jobs: the geometry, fragment and partial-render fragment commands carry `cmd_shared.pr_buffer_fw_addr[0]` (depth/stencil)
and `[1]` (MSAA), the firmware addresses of the two objects, or 0. A fragment kick also lists, for each PR buffer, a cleanup
control (`ROGUE_FWIF_KCCB_CMD_KICK` cleanup array, at most 3 entries: the two PR buffers and the HWRT data set), pointing at the
buffer's `cleanup_sate` field (DDK `rgxta3d.c`).

Backing protocol:

1. The firmware needs a buffer: it sends FWCCB `ZSBUFFER_BACKING` (101) with `zs_buffer_id`.
2. The host looks the ID up, allocates and maps the physical pages into the buffer's GPU virtual range (an MMU cache flush
   follows the mapping as for any page-table change), and replies with KCCB `ZSBUFFER_BACKING_UPDATE` (108) =
   {`zs_buffer_fw_addr`, `done` = 1}. On failure it replies with `done` = 0.
3. Unbacking is the same with FWCCB `ZSBUFFER_UNBACKING` (102): the host unmaps and frees the pages and replies with KCCB
   `ZSBUFFER_UNBACKING_UPDATE` (109).
4. Destroying the buffer: KCCB `CLEANUP` with type 3 (`ZSBUFFER`) and the object's address, retried while the firmware reports it
   busy, as for the other cleanup types.

Linux never creates a PR buffer, so it sets both addresses to 0 and drops these FWCCB commands.

## 3. SLC flush and invalidate

KCCB `SLCFLUSHINVAL` (105), payload `rogue_fwif_slcflushinvaldata`: `context_fw_addr` (u32), `inval` (bool, 4 bytes),
`dm_context` (bool, 4 bytes), `address` (u64), `size` (u64).

- `dm_context` = 1: flush the SLC lines that belong to the data-master context at `context_fw_addr`; `address` and `size` are
  ignored.
- `dm_context` = 0: flush the range `address`..`address + size`.
- `inval` = 1 also invalidates the lines.

The DDK uses it to make compute results visible to the CPU (`rgxfwutils.c`: `dm_context` = 1, `inval` = 0, the compute context's
address), then waits on the command's return slot and treats the "poll failure" flag in it as an error. The Linux driver never
needs it because every buffer it shares with the CPU is mapped uncached in the SLC.

## 4. Register configuration lists

The host can give the firmware lists of register writes to apply at fixed points. Storage is the firmware object
`rogue_fwif_reg_cfg`, whose firmware address goes in `sysinit.reg_cfg_fw_addr` (Linux writes 0 there):

| Part | Layout |
|---|---|
| `num_regs_type[8]` | u8 count of records per type, padded to 8 bytes |
| `reg_configs[512]` | records of 24 bytes: u64 register address (the Linux field is spelled `sddr`), u64 mask, u64 value |

Types: 0 PWR_ON (applied at every power-up), 1 DUST_CHANGE, 2 GEOM, 3 FRAG, 4 CDM, 5 TLA, 6 TDM (before a job of that data master),
7 ALL (marks the end of the types).

KCCB `REGCONFIG` (200), payload `rogue_fwif_regconfig_data` {`cmd_type`, `reg_config_type`, record}:

| `cmd_type` | Meaning |
|---|---|
| 101 ADD | Append the record to the list of `reg_config_type`. |
| 102 CLEAR | Empty all lists. |
| 103 ENABLE | Start applying the lists. |
| 104 DISABLE | Stop applying them. |

Rules from the DDK (`services/server/devices/rgxregconfig.c`): records may be added only while the lists are disabled, at
most 512 records in total, and in non-decreasing type order (all PWR_ON records before any GEOM record and so on).

## 5. Core clock change and time correlation

### Time correlation

The firmware time-stamps events with the GPU `TIMER` register (main document, section 5: 48-bit value, one tick per 256 core
clocks). To convert these to the host's clock the host keeps a ring of 256 correlation entries in the GPU-utilisation control
object (`rogue_fwif_gpu_util_fwcb.time_corr[]`, sequence counter `time_corr_seq_count`). Each entry:

| Field | Value written by the host |
|---|---|
| `os_timestamp` | host clock, ns |
| `os_mono_timestamp` | host monotonic clock, ns |
| `cr_timestamp` | `TIMER` value read at the same moment (wrap-safe read, main document section 6) |
| `cr_delta_to_os_delta_kns` | K = (256 x 10^6 x 2^20) / (core clock in kHz, rounded to the nearest kHz), so that a timer delta d is d x K >> 20 ns |
| `core_clock_speed` | core clock, Hz |

Procedure (DDK `rgxtimecorr.c`): write the new entry at index `(seq + 1) % 256`, issue a write barrier, then increment
`time_corr_seq_count`. The DDK adds an entry at every power-up, after a clock change and periodically. The Linux driver never
writes an entry.

### Changing the core clock

DDK order (`rgxtimecorr.c`, `rgxpower.c`):

1. If the GPU is powered, optionally force it idle (`POW` FORCED_IDLE_REQ, main document section 15).
2. End the current time-correlation period (a final entry with the old clock).
3. Change the clock in the SoC.
4. Write the new rate to `runtime_cfg.core_clock_speed`.
5. If powered: add a new correlation entry with the new clock and send KCCB `CORECLKSPEEDCHANGE` (204) {`new_clock_speed`} with
   the power-sync handshake.
6. Cancel forced idle if it was requested.

The firmware can also report that it changed the clock itself (FWCCB `CORE_CLK_RATE_CHANGE`, payload `core_clk_rate`); this comes
from PDVFS, which the open-source build does not have.

## 6. Multicore GPUs

Cores with `GPU_MULTICORE_SUPPORT` can be built into a system of several GPU cores that share one firmware. Registers (DDK
`rgx_cr_defs_km.h`, `rgxmulticore.c`):

- `MULTICORE_SYSTEM` (0xF308) bits 3:0 give the number of cores.
- Core i's register bank starts at `i << XPU_MAX_REGBANKS_ADDR_WIDTH` from the register base (19 on BXM-4-64 and BXS-4-64, so
  0x80000 apart). The DDK reads `MULTICORE_GPU` (0xF300) in each bank: `ID` 2:0 and capability bits `PRIMARY` 3, `COMPUTE` 4,
  `GEOMETRY` 5, `FRAGMENT` 6, and reports them to user space, which chooses the cores per job.
- `MULTICORE_FRAGMENT_CTRL_COMMON` (0xF310), `MULTICORE_GEOMETRY_CTRL_COMMON` (0xF320), `MULTICORE_COMPUTE_CTRL_COMMON` (0xF330)
  select which cores take each kind of work; the firmware programs them.

The DDK reads these registers only on cores with `GPU_MULTICORE_SUPPORT` (BXM-4-64 and BXS-4-64 in the supported set, in both the DDK and Mesa tables); the count for a given
SoC is whatever `MULTICORE_SYSTEM` reports.

## 7. HWPerf (hardware performance events)

The firmware can record events (job start and end, power changes, counter samples) into an HWPerf ring buffer. Interface
fields present in the Linux headers:

| Where | Field |
|---|---|
| `sysinit.hw_perf_filter` | u64 mask of event types to record (Linux writes 0: nothing) |
| `sysinit.hwperf_ctl_fw_addr` | counter-block configuration object |
| `runtime_cfg.hwperf_buf_fw_addr` | firmware address of the ring buffer, allocated on demand |
| `sysdata.hw_perf_ridx`, `hw_perf_widx`, `hw_perf_wrap_count`, `hw_perf_size`, `hw_perf_drop_count`, `hw_perf_ut` | ring state |

KCCB commands: `HWPERF_UPDATE_CONFIG` (201; opcode 0 TOGGLE, 1 SET, 2 EMIT_FEATURES_EV, with a u64 event mask),
`HWPERF_CTRL_BLKS` (203), `HWPERF_CONFIG_ENABLE_BLKS` (217), `HWPERF_SELECT_CUSTOM_CNTRS` (218), `HWPERF_CONFIG_BLKS` (220).
The packet format is not in Linux. The DDK (`include/rgx_hwperf_common.h`, DDK 26.1) frames every packet in the ring the same way:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | signature: 0x48575032 ("HWP2"), or the later versions 0x48575041, 0x48575042, 0x48575043 ("HWPA"/"HWPB"/"HWPC") |
| 0x04 | 4 | packet size in bytes including this 24-byte header (bits 15:0) |
| 0x08 | 4 | type word: event type bits 14:0, META thread bit 15, stream bits 18:16, META DMA bit 19, multicore bit 20, pipelined-DM bit 21, OS ID bits 28:24 |
| 0x0C | 4 | ordinal (running packet number) |
| 0x10 | 8 | time stamp |

Event types (DDK numbering): firmware 0x01-0x06 (background start/end, IRQ start/end, debug start/end); hardware 0x07 PM
out-of-memory TA pause, 0x08/0x09 TA kick/finish, 0x0A/0x17 3D transfer kick/finish, 0x0B/0x0C 3D kick/finish, 0x0D/0x0E CDM,
0x0F/0x10 TLA, 0x11/0x18 3D SPM, 0x28/0x29 TDM, 0x2A null kick; 0x1A clock change, 0x1B GPU state change, 0x21/0x22 power
estimate, 0x23 power state change, 0x2B GPU work period, 0x30/0x31 context store start/finish, 0x32 DVFS, 0x38 UFO, 0x39 firmware
activity. The per-event payloads and the counter-block IDs (`include/rogue/rgx_hwperf.h`) are not described here: HWPerf is a
profiling aid, a driver runs without it, and whether the open-source firmware's packets use the same layouts is untested.

## 8. Virtualisation

Cores with `GPU_VIRTUALISATION` and `NUM_OSIDS` > 1 have one copy of the kick and interrupt registers per OS ID (main document,
section 5: OS n at + n x 0x10000) so that several operating systems can share the GPU through one firmware. The DDK drives this
with `OS_ONLINE_STATE_CONFIGURE` and its own `VZ_*` commands; the Linux interface keeps `OS_ONLINE_STATE_CONFIGURE` (118) but the
Linux driver runs as the only OS (OS ID 0). The DDK's virtualisation set-up (firmware heaps per OS, the host/guest split) is
outside this document.
