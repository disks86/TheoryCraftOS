# Intel GuC, HuC and GSC: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/GuCHuC` (manifest `Driver.unit`, name `IntelUc`, namespace `hardware::intel_uc`) is a
**library unit**: it has no `register` line and no `IDriverInstance`, because the GuC, HuC and GSC are parts of an Intel GT, not devices
of their own. The wave 2 Intel family units (Gen8Broadwell, Gen9Skylake, Gen11IceLake, Gen12XeLP, XeHPG, Xe2Xe3) and
MemoryAndSubmission `needs:` it and drive it through the classes below. It is built for the x86-64 and AArch64 images (`arch: x86_64
aarch64`: integrated parts are x86 only, discrete Arc cards also sit in Arm machines). It is written from
[docs/Hardware/Intel/GuCHuC.md](../../Intel/GuCHuC.md) and its companions [GuCHuC.Abi.md](../../Intel/GuCHuC.Abi.md),
[GuCHuC.SrIov.md](../../Intel/GuCHuC.SrIov.md) and [GuCHuC.GscServices.md](../../Intel/GuCHuC.GscServices.md). **It has never run on
hardware**, and no QEMU machine models a GuC: everything is checked against register models and a GuC model written from the document.

State: implementation pass 4 of the third run of six: every checklist item is done (M1e, the last, in this pass). The checklist below is the
plan; ticked items are implemented and tested.

## Checklist

In bring-up order. Each item is done only when the document's behaviour is implemented, tested (register order, failure paths,
truncation and bit flips for parsers) and in `Driver.unit`.

### A. Constants and platform

- [x] A1. `generate_abi.py`: `IntelUcAbi.hpp` from GuCHuC.Abi.md (actions, errors, load and boot ROM status, KLV keys, SLPC
      parameters/events/states, LFD/LIC types, hwconfig keys, memory and cache types) with name lookups.
- [x] A2. `generate_abi.py`: `IntelUcRegisters.hpp` from the register tables of GuCHuC.md 5.1 to 5.4 (offsets, indexed registers
      with their stride and count, every named field).
- [x] A3. `IntelUcPlatform`: the platform description a family unit fills (platform, graphics/media IP and stepping, media GT, Gen9 LP,
      discrete, PCI id and revision, engine presence, VF), 1.2 device identity, the workaround predicates of 16.2 that the WA word,
      the shim and the WOPCM need.
- [x] A4. The remaining 16.2 predicates (KLV and save/restore rows) and 16.3 workaround KLV list builder.

### B. Firmware images and selection (sections 1.2, 8.1 to 8.3; checklist 1)

- [x] B1. CSS header parser and validation (8.2), version fields, `private_data_size`, signature location.
- [x] B2. CPD directory and manifest parser (8.3); HuC file: CPD with `HUCP.man` and `huc_fw` (inner CSS on Meteor Lake+, bare code on
      DG2), plain CSS fallback.
- [x] B3. GSC file: layout pointers, BPDT, `GSC_RBE` entry, CPD, `RBEP.man` release and security version; every bound of 8.3.
- [x] B4. Truncation at every length and every single-bit flip of each of the three formats (host test).
- [x] B5. File tables of 8.1 (xe and i915 candidates, newest first), recommended versions, exact-version names, xe minimum 70.29.2.
- [x] B6. Submission version derivation for files before 70.6 (1.2), v69 selection.
- [x] B7. Fetch through `IFirmwareSource`, copy into a GGTT-pinned buffer (`IntelUcFirmware`: the run-time states of 8.11), through the
      unit's own GGTT interface `IUcGgtt` (`IntelUcGgtt.hpp`; integration request R1 for its adapter).

### C. WOPCM (7.2; checklist 2)

- [x] C1. Sizes per platform, reserved areas (Gen9, Gen9 LP, Gen11+), upload sizes.
- [x] C2. Layout computation, locked registers (xe and i915 rules), validation including the Gen9 checks.
- [x] C3. Register programming with read-back verification; GGTT lower bound and `GUC_GGTT_TOP`.

### D. GuC boot (7.3, 7.4; checklist 3)

- [x] D1. Boot parameter block: `LOG_PARAMS` encoding from section sizes (8.10 field widths), `WA` word (7.3 table), `FEATURE`,
      `DEBUG` from the log level, `ADS`, `DEVID`; written as `SOFT_SCRATCH(0) = 0`, `SOFT_SCRATCH(1..14)`.
- [x] D2. GuC reset through `GDRST` (Gen9 bit 5, Gen11+ bit 3), `MIA_IN_RESET` check, Wa_14025883347 idle-flow sequence.
- [x] D3. Shim preparation (`GUC_SHIM_CONTROL` by IP, MOCS index, `GT_PM_CONFIG` per platform, `PMINTRMSK`, Gen9 `MISCCPCTL` and
      `GUC_ARAT_C6DIS`). `SHIM_CONTROL2.ENABLE_DEBUG_REG` is not set (open gaps).
- [x] D4. RSA signature: 256 bytes to `UOS_RSA_SCRATCH`, larger ones by GGTT address.
- [x] D5. DMA copy (masked `DMA_CTRL`, 100 ms wait, clear) for the GuC and the HuC (7.5 DMA load).
- [x] D6. Boot wait: 10 ms polls, 3 s, the failure codes of 7.4 step 6, decoded result.
- [x] D7. Frequency request before load (15.1 `RP_CONTROL`/`RPNSWREQ` sequence) and forcewake held around the load.

### E. Transports (6.2, 8.5, 8.6; checklist 4, 5)

- [x] E1. HXG header encode/decode (8.5), all types.
- [x] E2. MMIO transport (6.2): Gen9 and Gen11+ registers, primary and media GT, posting read, busy, retry back-off, lost request
      resend, failure decoding, serialised senders.
- [x] E3. CT buffers: layout (i915 and xe), registration with the six self-config KLVs, `CONTROL_CTB`.
- [x] E4. CT send: space, credits, wrap with zero fill, fences (bit 15 untracked), barrier, doorbell.
- [x] E5. CT receive: status check, header validation, wrap, dispatch of responses and events, credit release; broken-channel detection.
- [x] E6. Blocking requests over CT: busy, retry (5 ms x attempt, 50), failure, 1 s timeout; fast requests' failure responses.
- [x] E7. GuC-to-host interrupt enable/disable (14), `SOFT_SCRATCH(15)` read and clear, polling fallback.

### F. ADS and boot data (8.4, 8.8, 8.9, 10.6)

- [x] F1. ADS layout and fill (policies, system info, mapping table, enabled masks, generic sysinfo, golden context pointers and sizes,
      private data, um init params).
- [x] F2. Save/restore register lists per engine; capture lists (15.5) with the null list.
- [x] F3. Workaround KLV list in the ADS (16.3) with version gates.
- [x] F4. Hardware configuration table (8.9) over MMIO: size query, fetch, walk with bounds checks.
- [x] F5. Opt-in feature KLVs (8.8); global scheduling policy KLV (10.6); `GLOBAL_SCHED_POLICY_CHANGE`.

### G. Submission (10; checklist 7)

- [x] G1. Context id allocator (10.1, parallel ranges).
- [x] G2. Register/deregister context (10.2), context state machine and done events (10.3), 5 s mode-change timeout.
- [x] G3. Per-context policies (10.5) and priority mapping.
- [x] G4. Parallel work queue (10.4): descriptor, no-op wrap, items, space wait.
- [x] G5. Multi-queue groups (10.8).
- [x] G6. v69 interface (10.9): descriptor pool, process descriptor, single-value policy actions.
- [x] G7. Event handling (10.7): reset notification, engine failure, CAT error, uncorrectable error, multi-queue errors.

### H. Memory (9)

- [x] H1. GuC TLB invalidation by MMIO (Gen12..Xe-HPG, PVC/Xe2+) and through the GuC; range normalisation; seqnos; done events.
- [x] H2. Page reclamation pairing (9.1).
- [x] H3. Page fault descriptor decode and reply encoding (9.2); batching.
- [x] H4. Access counter descriptor decode (9.2).

### I. Power (15)

- [x] I1. Fused frequency limits (15.1 table) and unit conversions.
- [x] I2. SLPC shared data, start sequence, parameters, query, limits, workarounds (22019338487, 14022085890), shutdown.
- [x] I3. GuC RC (15.2).
- [x] I4. Suspend/resume/reset (15.3): soft reset (outstanding G2H drained, CT down, `CLIENT_SOFT_RESET` over MMIO, firmware back to
      Loadable, interrupt off), the reload path for resume and GT reset (7.1 step 6 again, the owner re-registers its contexts), runtime
      suspend with the GuC kept (`UcCtChannel::stop()`/`restart()`: host side only, Busy while anything is outstanding, H2G ring cleared).
- [x] I5. Engine activity buffers (15.4) and busyness arithmetic.

### J. Log and capture (8.10, 15.5; checklist 14)

- [x] J1. Log buffer layout and section reading (wrap, full count), flush complete, crash events.
- [x] J2. State-capture output parser.
- [x] J3. LFD wrapper writer (8.10).

### K. HuC (7.5; checklist 11)

- [x] K1. GuC authentication (action, status bits by generation, 100 ms).
- [x] K2. GSC authentication (PXP `NEW_HUC_AUTH` with pending retries, status check, `FWSTS5`).
- [x] K3. HuC status for user space (17).

### L. GSC (7.6, 8.12, 8.13, 14; checklist 12)

- [x] L1. GSC message header and `GSC_HECI_CMD_PKT`/`GSC_FW_LOAD` batches, reply validation with poisoned output.
- [x] L2. Firmware load sequence (Wa_14018094691, `FWSTS1` bit 9), MKHI compatibility query.
- [x] L3. Proxy exchange against a CSME interface; HECI2 interrupt handling; Wa_14015076503 engine reset handshake.
- [x] L4. GSC interrupt enables (14).
- [x] L5. GscServices companion (GuCHuC.GscServices.md), in four parts:
  - [x] L5a. PXP (1): registers, commands to the firmware (4.2 and 4.3), readiness (1.3), ARB session start with the pending
        resubmissions, termination (video batch, KCR_SIP, KCR_GLOBAL_TERMINATE, invalidate, reset-complete interrupt) by request, by
        interrupt and across suspend; key instance counter.
  - [x] L5b. HDCP 2.x through the GSC (2): transport (client 18, random host session per message, pending), every command of 2.2 with its
        reply check, status codes.
  - [x] L5c. Late binding on discrete Xe2 (3): fan count, file name, FPT/CPD/manifest checks, version 1 and chunked version 2 push, busy
        retries, the 20 s component wait.
  - [x] L5d. System controller mailbox on Crescent Island (4): window routing, frame exchange, application status, every RAS command
        with its exact length, the event loop, the recovery policy; the HECI status bits of 5.

### M. SR-IOV companion

- [x] M1. GuCHuC.SrIov.md, in parts:
  - [x] M1a. VF detection and bootstrap (1.1, 2): `VF_CAP_REG`, VF_RESET with retries, version match, the KLV queries and their
        checks, the CT inside the VF's GGTT range, relay handshake, QUERY_RUNTIME pages, re-query after a reset ("remote changed").
  - [x] M1b. PF provisioning: messages, VF configuration KLVs, push order, vGT policies (3); the PF's own configuration; fair shares
        (5) with the PF's spares.
  - [x] M1c. PF/VF relay and run-time registers (4) on both sides (BUSY, RETRY, time-outs, queue, sanitized errors, the debug test
        loop); doorbells and context ids (5) as ranges in the VF configuration.
  - [x] M1d. VF control and FLR sequence with its state machine and timeouts (6): pause, resume, stop, FLR (whole and split per GT),
        VF_STATE_NOTIFY routing, VF_SW_FLAG clearing in the VF's register window, Mismatch and its recovery by FLR.
  - [x] M1e. Memory-based interrupts (7): page layout (one page, MSI-X pages), the LRC dwords of 7.2 step 1, the GuC's self-config
        slots before CT (the VF never touches GUC_SG_INTR), handling of 7.3 with software interrupt 0 kept until handled; LMTT on discrete
        parts (8): both layouts, HAW 35/37/48, LMEM_CFG on every kind of GT, write and invalidation order; migration (9): PF save and
        restore with their time-outs, VF recovery with markers, VF_MIGRATED rounds, the range moving, the pre-1.27 flow, media after primary.

### N. G2G (8.7)

- [x] N1. Slot arithmetic and registration messages.

### O. Unit as a whole

- [x] O1. `IntelUcGuc`: the per-GT object that runs 7.1 (fetch, log, WOPCM and fused limits, minimal load with the minimal ADS and
      minimal parameters, hwconfig, discovery by the owner, sanitize, full load: `MAIN_GAMCTRL_MODE`, HuC DMA then GuC, interrupt, CT,
      golden contexts, opt-in and yield KLVs, SLPC and GuC RC, engine activity, HuC authentication, GSC hand-off), 7.6 with the second HuC
      authentication, event routing, crash/fatal/broken-channel reset requests, unload; against the shim, CT, SLPC, HuC and GSC models.
- [x] O2. Concurrency: IntelUcGucTest runs three senders and an interrupt thread while the GuC is runtime-suspended and resumed under
      them (host clock: `tests/FakeIntelUcRealTime.hpp`); IntelUcCtTest and IntelUcSubmissionTest have their own thread tests. All three
      were run under TSan by hand (no reports; commands under "How to check").

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Abi companion, 5 registers | `IntelUcAbi.hpp`, `IntelUcRegisters.hpp` (generated by `generate_abi.py`) | IntelUcAbiTest | complete |
| 1.2 identification, 16.2 workaround predicates (boot rows) | `IntelUcPlatform.hpp/.cpp` | IntelUcBootTest (through the WA word) | complete |
| 8.2, 8.3 image formats | `IntelUcFirmwareImage.hpp/.cpp` | IntelUcFirmwareImageTest | complete |
| 8.1 files, 1.2 versions | `IntelUcFirmwareTable.hpp/.cpp` | IntelUcFirmwareImageTest | complete |
| 7.2 WOPCM | `IntelUcWopcm.hpp/.cpp` | IntelUcWopcmTest | complete against the register model |
| 7.3 boot parameters | `IntelUcBootParams.hpp/.cpp` | IntelUcBootTest | complete |
| 7.4 GuC upload and boot, 7.5 HuC DMA | `IntelUcLoader.hpp/.cpp` | IntelUcBootTest | complete against the register model (frequency and forcewake: `IntelUcFrequency`) |
| 8.5 HXG | `IntelUcMessage.hpp` (header only) | IntelUcAbiTest | complete |
| 6.2 MMIO transport | `IntelUcMmio.hpp/.cpp` | IntelUcMmioTest (four threads) | complete against the GuC model |
| GGTT memory for shared objects | `IntelUcGgtt.hpp` (`IUcGgtt`, `UcGgttAllocation`, `UcSharedDwords`) | every test below that shares memory | interface; the adapter is R1 |
| 8.11 run-time states, 8.1 fetch | `IntelUcFirmware.hpp/.cpp` | IntelUcFirmwareTest | complete against `MemoryFirmwareSource` and the GGTT fake |
| 15.1 fused limits, frequency request; forcewake around the load | `IntelUcFrequency.hpp/.cpp` (`IUcForcewake`, `uc_boot_guc`) | IntelUcFrequencyTest | complete against the register and GuC models |
| 8.6 CT channel | `IntelUcCt.hpp/.cpp` | IntelUcCtTest (threads; TSan run by hand) | complete against the CT GuC model |
| 14 GuC-to-host interrupt, `SOFT_SCRATCH(15)` | `IntelUcInterrupts.hpp/.cpp` | IntelUcInterruptTest | complete (Gen9: polling, see gaps) |
| 16.2 workaround predicates (KLV rows), 16.3 KLV list | `IntelUcWorkarounds.hpp/.cpp` | IntelUcWorkaroundTest | complete; F3 puts the list into the ADS |
| 8.9 hardware configuration table | `IntelUcHwconfig.hpp/.cpp` | IntelUcHwconfigTest (prefixes, bit flips) | complete against the GuC model |
| 8.8 opt-in KLVs, 10.6 global policies, compute yield | `IntelUcFeatures.hpp/.cpp` | IntelUcFeaturesTest | complete against the CT GuC model |
| 8.4 ADS, save/restore lists, 15.5 capture lists, 16.3 KLVs in the ADS, um queues | `IntelUcAds.hpp/.cpp` | IntelUcAdsTest (LNL read back field by field; TGL, ICL, DG2, Xe3p) | complete against the GGTT fake |
| 10 submission: guc_id allocator, contexts, policies, work queue, multi-queue groups, v69, events, timeouts | `IntelUcSubmission.hpp/.cpp` | IntelUcSubmissionTest (exact dwords; four threads) | complete against the CT GuC model |
| 9.1 TLB invalidation (MMIO and GuC), range normalisation, page reclamation | `IntelUcTlb.hpp/.cpp` | IntelUcMemoryTest | complete against the CT GuC model |
| 9.2 page faults (decode, reply, batches of 16), access counters | `IntelUcPageFault.hpp/.cpp`, `UcCtChannel::send_fast_batch` | IntelUcMemoryTest (128 bit flips) | complete against the CT GuC model |
| 15.1 SLPC, 15.2 GuC RC | `IntelUcSlpc.hpp/.cpp` | IntelUcSlpcTest (SLPC model: start order on MTL, PTL, BMG) | complete against the SLPC model |
| 15.4 engine activity | `IntelUcActivity.hpp/.cpp` | IntelUcActivityTest | complete against GuC-written buffers |
| 8.10 log buffer, flush, crash events, LFD; 15.5 capture output | `IntelUcLog.hpp/.cpp` | IntelUcLogTest (LFD header-page bit flips, capture truncation at every length, bit flips, stream split at every point) | complete against GuC-written buffers |
| 7.6 GSC load, 8.12 messages, 8.13 proxy, 14 GSC interrupts, Wa_14015076503/Wa_14018094691 | `IntelUcGsc.hpp/.cpp` | IntelUcGscTest | complete against the GSC model (`tests/FakeIntelUcGsc.hpp`) and a fake CSME |
| 7.5 HuC authentication (GuC, GSC), 17 HuC status | `IntelUcHuc.hpp/.cpp` | IntelUcGscTest | complete against the CT GuC model and the GSC model |
| GscServices 1 PXP | `IntelUcPxp.hpp/.cpp` | IntelUcPxpTest (KCR and PXP model `tests/FakeIntelUcServices.hpp`, the GSC model, threads; TSan run by hand) | complete against the models; 4.2 against a fake mei client |
| GscServices 2 HDCP | `IntelUcHdcp.hpp/.cpp`, `UcGsc::exchange_message` | IntelUcPxpTest (firmware model, reply truncation and bit flips, GSC transport) | complete against the HDCP firmware model and the GSC model |
| GscServices 3 late binding | `IntelUcLateBind.hpp/.cpp` | IntelUcLateBindTest (FPT truncation and bit flips, v1/v2 against the CSC model, allocation failure at every index) | complete against the CSC model |
| GscServices 4 system controller, 5 HECI bits | `IntelUcSysctrl.hpp/.cpp` | IntelUcSysctrlTest (mailbox model, payload truncation and bit flips, policy, threads; TSan run by hand) | complete against the mailbox model |
| 8.7 GuC-to-GuC channels | `IntelUcG2g.hpp/.cpp` | IntelUcG2gTest (every topology up to 8 GuCs) | complete against the CT GuC model; never enabled by a driver |
| SrIov 1.1, 4.4 tables: SR-IOV platforms, `VF_CAP_REG`, VF ABI versions, run-time register lists (generated by `generate_sriov.py`) | `IntelUcSriov.hpp`, `IntelUcSriovTables.hpp` | IntelUcSriovTest | complete |
| SrIov 4 relay (both sides) | `IntelUcRelay.hpp/.cpp` (`UcRelay`, `IUcRelayService`) | IntelUcSriovTest (four threads and an interrupt thread) | complete against the CT GuC model |
| SrIov 2 VF bootstrap, 4.3 run-time registers on the VF | `IntelUcVf.hpp/.cpp` (`UcVfGuc`, `IUcVfOwner`) | IntelUcSriovTest (TGL, LNL, BMG, media GT; end to end with the PF) | complete against the MMIO and CT GuC models |
| SrIov 3 provisioning, 4.2 PF relay services, 5 fair shares | `IntelUcPf.hpp/.cpp` (`UcPfSriov`, `uc_pf_build_vf_config`, `uc_pf_fair_share`) | IntelUcSriovTest (exact KLV dwords) | complete against the CT GuC model |
| SrIov 6 VF control and FLR | `IntelUcPfControl.hpp/.cpp` (`UcPfVfControl`, `IUcPfControlOwner`) | IntelUcPfControlTest (every time-out, TGL/LNL/media windows, four threads) | complete against the CT GuC model |
| SrIov 7 memory-based interrupts | `IntelUcMemirq.hpp/.cpp` (`UcMemirq`, `uc_memirq_program_lrc`, `IUcMemirqEngines`); `UcVfGuc::handle_memirq()` and the slots in `start_ct()` | IntelUcMemirqTest (exact LRC dwords, every handling path, unexpected values, four CPUs on one page; TSan run by hand) | complete against the CT GuC model and GuC/hardware writes into the page |
| SrIov 8 LMTT | `IntelUcLmtt.hpp/.cpp` (`UcLmtt`, `IUcLmttOwner`) | IntelUcLmttTest (a walker written from 8; both layouts, every LMEM_CFG case, allocation failure at every index, four threads; TSan run by hand) | complete against a VRAM model |
| SrIov 9 migration, PF side | `IntelUcPfMigration.hpp/.cpp` (`UcPfMigration`, `IUcPfMigrationOwner`) | IntelUcPfMigrationTest (exact SAVE_RESTORE_VF messages, the order of 9.1 and 9.2, every time-out) | complete against the CT GuC model |
| SrIov 9.2 steps 4 to 7, VF side | `UcVfGuc::recover_migration()` | IntelUcMemirqTest (markers, moved range, VF_MIGRATED rounds and their limit, ABI 1.26, media after primary, every failure) | complete against the MMIO and CT GuC models |
| 7.1 bring-up order, 7.6 hand-off, 14 interrupt routing, 15.3 suspend/resume/reset/runtime suspend | `IntelUcGuc.hpp/.cpp` (`UcGuc`, `IUcGucOwner`); `UcCtChannel::stop()/restart()`; minimal ADS (`UcAdsConfig::minimal`) | IntelUcGucTest (Tiger Lake, Meteor Lake media with the GSC, Lunar Lake hwconfig, Xe3p queues; GGTT failure at every allocation; threads), IntelUcCtTest, IntelUcAdsTest | complete against the shim, CT, SLPC, HuC and GSC models |

## Never run on hardware

Nothing here has been tried on an Intel GPU. The x86-64 kernel will reach the unit only through the Intel family units of wave 2.

## Open gaps

| Gap | Cause |
|---|---|
| SrIov fact from xe: memirq is used from graphics IP 12.50 inside a VF (engines and GuC) and on a PF with MSI-X for the engines only (the PF's GuC keeps its interrupt registers) | 7 says "the PF uses the same scheme when it runs with MSI-X on Xe2 and later" |
| SrIov fact from xe: the engines' RING_INT_STATUS_RPT_PTR/RING_INT_SRC_RPT_PTR get the page's status base and source base (the hardware adds its unit); with MSI-X engine instance n reports into page n | 7.2 says "the engine's status and source slots" |
| SrIov fact from xe: the LRC commands are MI_LOAD_REGISTER_MEM (4 dwords, GGTT, CS MMIO relative, upper address dword 0) and MI_LOAD_REGISTER_IMM (CS MMIO relative, force posted) of 2 registers, 3 with MSI-X; the enable mask is GT_MI_USER_INTERRUPT (1), not an IMR-style inverted mask | 7.2 names the registers and dwords, not the command flags or the mask's polarity |
| SrIov fact from xe: the GuC's memirq slots are registered over MMIO before the CT channel; software interrupt 0 is cleared only after its handler ran | 7.2 and 7.3 give the KLVs and "clear it after handling" |
| SrIov fact from xe: RESFIX_START and RESFIX_DONE go over MMIO and their answer carries no data (data is a protocol error); markers are 1..256 | 9.2 gives the actions and "a non-zero marker" |
| SrIov: a moved GGTT range rebuilds the CT buffers and the memirq pages inside it and registers them again over MMIO before RESFIX_DONE; the relay handshake is not repeated | 9.2 step 5 says only that GGTT mappings and context-image addresses are shifted; the unit's choice for objects it owns |
| SrIov: the recovery gives up after 16 rounds of VF_MIGRATED (`MigrationLoop`) | 9.2 step 7 says "start again"; xe re-queues without a limit |
| SrIov fact from xe: SAVE_RESTORE_VF answering 0 dwords is "no data", more than the buffer a protocol error; the save buffer is zeroed first; a restore that uses fewer dwords than sent is accepted | 9.1 gives the message and "the size needed" |
| SrIov: a PF save requires the VF to be Paused already; the restore's 20 s covers GGTT, registers, memory and the GuC state; on any failure after the pause the VF stays paused (an FLR cleans it) | 6.3 and 9 give the time-outs and steps, not their scope or the failure state |
| SrIov fact from xe: LMEM_CFG on Xe2 is written by multicast on the primary GT and directly on the media GT (read back from media version 35); Crescent Island also writes 0x48b0 besides MERT_LMEM_CFG | 8 names the three registers |
| SrIov: LMTT tables are always whole (the two-level page table covers the HAW, the last level-0 table 32 GiB), so an access past a VF's size meets invalid entries; tables are kept when the invalidation after a drop fails | 8 gives the layouts, not the table sizes or the failure handling |
| SrIov: LMTT entries are invalidated after prepare, populate and drop alike | 8: "after changing entries" |
| SrIov fact from xe: VF_RESET is tried 10 times in all, and retried only when the GuC does not answer | 2 says "retry"; the count and the condition are xe's |
| SrIov fact from xe: a repeated version handshake asks for the version agreed before and needs an exact match; a refused request is repeated with every field "any" | 2 gives the fields only |
| SrIov fact from xe: QUERY_SINGLE_KLV with bits 27:16 set, or a length other than the key's, is refused (overflow or no data) | 2 gives the reply layout only |
| SrIov fact from xe: a failed GMD_ID query is not fatal; GMD_ID is asked for from graphics IP 12.70; group scheduling needs VF ABI 1.26, paging engines 1.36 | 2 lists the keys without these conditions |
| SrIov fact from xe: the Arc Pro (ATS-M) ids 0x56C0-0x56C2 are the only DG2 parts with SR-IOV; 64 KiB GGTT alignment on DG2 and PVC | 1.1 says "ATS-M" without ids |
| SrIov fact from xe: relay version negotiation (base = latest = 1.0; "any" and a newer major get 1.0, an older major EPERM); errno values in relay failures: EACCES 13, ERANGE 34, EPROTO 71, EMSGSIZE 90, EOPNOTSUPP 95, ECONNREFUSED 111, EHWPOISON 133; test loop BUSY window 2 x 2.5 s | 4 names the errors, not their numbers |
| SrIov fact from xe: a configuration KLV is sent only when it is not the default (begin ids only with a non-zero count, priority only when it differs, the multi-LRC threshold from GuC 70.53); the PF keeps 64 MiB of GGTT, 256 contexts, 0 doorbells and 128 MiB of local memory | 3 gives the KLVs, 5 the idea of spares |
| SrIov: a request that finds the PF's relay queue (8 entries) full is answered at once with a fast RETRY; a VF retries at most 50 times | the unit's own choices; 4 gives no queue size or retry limit |
| SrIov: relay failures are sent as "undisclosed" (hint 0) unless `UcPfOptions::disclose_relay_errors` | xe does the same in production builds |
| SrIov: the tile mask KLV goes after local memory in the push order | 3's push order does not place it |
| SrIov fair shares: GGTT, contexts and local memory are split evenly after the PF's spares, doorbells are not shared out | 5 leaves the policy to the PF; this layout is the unit's choice |
| SrIov fact from xe: a GuC "busy" answer to a VF control command keeps it waiting (the CT channel retries it); a failure moves the VF to Mismatch, from which only an FLR recovers | 6.3 names the states, not the transitions on failure |
| SrIov: resume and stop wait 1 s for their answer and no notification; the "FLR done" before the clean-up and "pause done" are the only notifications waited for | 6.3 lists those two notifications only |
| SrIov fact from xe: VF n's register window sits at n x 0x400 in the PF BAR from graphics IP 12.50 (n x 0x1000 on 12.00) | 6.2 names the window, not the stride |
| GscServices: nothing was tried on hardware or against real GSC, CSME, CSC or system-controller firmware | no QEMU machine has them; the models' assumptions are at the top of `tests/FakeIntelUcServices.hpp` |
| PXP: "pending" is resubmitted until 40 submissions in all (HDCP: 20), 50 ms apart | 1.4 and 2.1 say "up to 40 (20) times"; read as the total, as for NEW_HUC_AUTH |
| PXP: xe's 300 ms activation wait is not used: a start waits for a running termination on the PXP mutex instead | the termination itself is bounded (250 ms per GSC submission, 250 us KCR_SIP, 500 ms reset-complete) |
| PXP: the video-engine termination batch is waited for at most 500 ms | 1.4 gives timeouts only for GSC submissions and the termination interrupt |
| PXP: `MI_FLUSH_DW_USE_GTT` (bit 2) goes in the address dword; every one-dword command (MFX_WAIT, MI_SET_APPID, CRYPTO_KEY_EXCHANGE, MI_BATCH_BUFFER_END) is followed by MI_NOOP | 1.5 lists bit 2 with the header bits, whose bits 5:0 are the length; the padding keeps the batch in whole qwords (unit's choice) |
| PXP: a failed termination leaves the state Broken (start refused) until resume() re-enables KCR_INIT and terminates again | 1.5 gives no recovery; xe marks PXP as in error |
| PXP: the 4.2 path (Tiger Lake, Alder Lake, DG2) is ready when the mei client is bound; no HuC condition is applied on DG2 | 1.3 gives xe's prerequisites only; i915's are not in the document |
| PXP: a 4.3 reply's PXP length must cover the documented output (32 bytes for init, 4 for invalidate) only on success; a 4.2 reply may be the header alone | 1.2 gives the outputs; failure replies are not described |
| PXP: only the ARB session (0xF), sub-session and init flags 0 | 6, first open question |
| HDCP: host session handles also have bits 63:56 zero | 2.1 says "random"; 1.4 gives the rule for PXP's handle |
| HDCP: every reply must be exactly the documented length (verify certificate: 36 or 132 bytes after the port, matching its km-stored flag); a failure reply may be header and port alone | 2.2 gives the layouts, not what a failure reply holds |
| HDCP: the transmitter state machine with the sink (DDC/AUX, the HDCP messages) is the display unit's; this unit offers the firmware calls | 2.2: "the driver shuttles data between the sink and the GSC"; integration request R9 |
| Late binding: the FPT header is 32 bytes (u32 marker, u32 entry count, u8 header version, u8 entry version, u8 header length >= 32, ...) and an entry holds name (0), offset from the file start (8) and length (12) | 3.1 and GuCHuC.md 8.3 give the marker and the 32-byte entries only; the layout is xe's `uc_fw_abi.h`, consulted to resolve it |
| Late binding: version 2 chunks are MTU - 28 bytes | 3.2 says "MTU - 24", but the request header it lists is 28 bytes (as in mei's `mei_lb2_req`); 24 would overrun the MTU |
| Late binding: "busy" is the transport's answer (mei EBUSY), not a firmware status; 30 busy answers also end pushing for this boot; the 20 s component wait polls every 100 ms | 3.2 names "busy" without a status code |
| Late binding: a non-zero MKHI result (version 1) is reported as firmware_status() | 3.2 gives the MKHI result without values |
| Sysctrl: a reply's length is (frames x 16) - 4, cut at the command's length; frames beyond the buffer are read and dropped; RAS replies shorter than their command's length are refused | 4.2 has no length field; 4.4 "exactly the length above" |
| Sysctrl: "response ready" is cleared by writing MB_CTRL with bit 29 clear; frame indexes must arrive 0, 1, ... with one last index | 4.1/4.2 say "clear"; the order is the unit's check |
| Sysctrl: every wait is 500 ms, polled every 10 us; "get application status" sends one byte | 4.2 gives 500 ms as the default only; 4.3 "u8 application id" |
| Sysctrl: actions rank None < Reset < Wedge < Survivability for "the strongest wins" | 4.4 does not order wedge and survivability against each other |
| GscServices constants (PXP and HDCP command ids and status codes, late-binding statuses, RAS sizes) are typed in, not generated | they are short inline lists in the prose of the companion, not tables `generate_abi.py` can read |
| Section 5 HECI bits are read by helpers only; mei's power-gating and D0i3 handling belong to the mei driver | 5 describes what mei does with them |
| Minimal ADS: every one of the 16 classes' golden context address points at one zeroed page, engine-state size 0 | 7.1 step 4 names "golden context addresses" for the minimal ADS but not their target; no engines are known yet |
| suspend() waits at most 1 s for outstanding G2H, then soft-resets anyway | 15.3 says "wait for outstanding G2H" with no bound; the CT response timeout is used |
| Before `CLIENT_SOFT_RESET` the CT channel is only marked down on the host (no `CONTROL_CTB(0)`) | 15.3 says "stop submission and CT" then the soft reset, which makes the GuC forget all host state |
| SLPC (and with it GuC RC) is started only where the fused limits can be read (Gen12 and later); Gen9/Gen11 keep the host's frequency request | 15.1 gives the fused-limit registers from Tiger Lake on only; `UcSlpc::start` needs RP0/RPn |
| Engine activity is registered only on xe platforms (0x550C); i915's `SET_ENG_UTIL_BUFF` (0x550A) is not implemented | 15.4 names 0x550A without its layout |
| `MAIN_GAMCTRL_MODE` is written as a plain register (value `QUEUE_SELECT` = 1) | 5.2 does not mark it masked; 7.1 step 6.2 says "write `MAIN_GAMCTRL_MODE = QUEUE_SELECT`" |
| Runtime resume moves the H2G tail to the GuC's head: anything the GuC had not taken before the stop is dropped | 15.3 says "clear the H2G ring contents"; stop() is refused while anything is outstanding, so only fire-and-forget requests can be lost |
| After a GT reset the GSC worker runs again; the HuC's GSC authentication is repeated only when `HECI_FWSTS5` bit 19 is no longer set | 15.3 says the GSC survives a GT reset; whether bit 19 survives a HuC reload is not documented (hardware test) |
| Log: the log init config block is looked for after the three state headers, walking 36-byte entries until a zero marker | 8.10 only says it "precedes" the sections; the placement is xe's reader (`xe_guc_log.c`), consulted to resolve it |
| LFD: the events record starts with one dword, the event section's `version`; the OS id record is the os id (4, "other") then the build string NUL-padded to whole dwords; the unread events end at `wrap_offset` when it lies inside the section | the document names the records and fields but not their inner layout or `wrap_offset`'s meaning; taken from xe's LFD writer |
| Log flush after an overrun (full count changed, or nonsense pointers): the whole section is handed over and `read_ptr` becomes the GuC's sampled write pointer (0 when that is out of range) | 8.10 step 2 says `wr = size` and step 4 `read_ptr = wr`; writing `size` would lose the GuC's real position |
| `FORCE_LOG_BUFFER_FLUSH` and `UK_LOG_ENABLE_LOGGING` are sent as blocking requests; `TEST_G2G_SEND` too | 8.7 and 8.10 do not give their kind |
| Capture stream: an overrun capture section, or a malformed group, drops the bytes kept so far (no resynchronisation inside a stream); a group of 0 captures is malformed; bits above 9:0 of `num_mmio_entries` are ignored | 15.5 gives no recovery rule and no marker to resynchronise on |
| MKHI reply: only the group id and the result byte are checked, not the command byte | 7.6 does not give the reply's command value |
| GSC "pending" replies are resubmitted only for NEW_HUC_AUTH; anywhere else they end the request with `Pending` | 8.12 describes resubmission for the HuC authentication only |
| One proxy exchange stops after 64 rounds (`kGscProxyMaxRounds`, `ProxyProtocol`) | 8.13 gives no bound; an endless relay would hold the proxy mutex for ever |
| GSC register waits poll every 1 ms; the wait for the mei component every 10 ms | the document gives the bounds (500 ms, 1 s, 100 ms, 20 s), not the intervals |
| `GUNIT_GSC_INTR_MASK` is written as `~(engine bits | GSC_ER_COMPLETE)` (low half), `HECI2_RSVD_INTR_MASK` as `~(bit 14 << 16)`, DG1/DG2/PVC `~bit 14` | 14 says "unmask"; the halves are xe's (`xe_irq.c`), consulted to resolve it |
| Battlemage has no GSC kind (`UcGscKind::None`): no GSC interrupt is enabled there | 14 lists only DG1, DG2 and PVC for the bit-14 routing, and 7.6 only integrated parts for the driver load |
| i915's GSC release checks (Meteor Lake major 102, Arrow Lake minimum builds) are not made | xe policy from graphics 12.00 (7.6, last paragraph) |
| A GSC found dead after an engine reset (`GSCI_TIMER_STATUS` = 1) is marked LoadFailed; nothing recovers it | only a bus reset does (8.13); no bus reset path exists in this unit |
| `AUTHENTICATE_HUC` carries the 32-bit GGTT address; a HuC copy above 4 GiB in the GGTT is refused (`NotReady`) | 7.5 gives one parameter; the GuC's GGTT ends at 0xFEE00000 anyway |
| HuC user status is given as the i915 getparam values with Linux errno numbers | section 17 is "for reference"; the OS's own interface to user space is not designed yet |
| GSC firmware load, MKHI, NEW_HUC_AUTH and the proxy were checked only against the GSC model and a fake CSME | no QEMU machine has a GSC; the model's assumptions are at the top of `tests/FakeIntelUcGsc.hpp` |
| G2G channels | never enabled by any driver; the slot layout needs the hardware test of GuCHuC.md 19 |
| Policy: xe's behaviour on graphics IP 12.00 and later, i915's below (`uc_follows_i915`) | the two drivers differ in places; the document lists both. Where they disagree on the same platform, xe wins from 12.00 |
| WA bit 16 `RCS_CCS_SWITCHOUT` is never set | only i915 sets it, on 12.70..12.74, which xe drives (policy above) |
| `SHIM_CONTROL2.ENABLE_DEBUG_REG` is never set | only i915 sets it; xe does not (policy above) |
| WA bit 21 `RCS_REGS_IN_CCS_REGS_LIST` follows 7.3 ("PVC without a render engine") | 16.2 words Wa_18020744125 differently; 7.3 is the more specific text. Not checked on hardware |
| GuC minimum 70.29.2 is applied to major-only file names only | the document gives the minimum for xe's table; i915's exact-version fallback names (e.g. `adlp_guc_70.1.1.bin`) are older by design and accepted when they match exactly |
| MMIO "retry" answers end after 50 (`kMmioMaxRetries`) with `RetryExhausted` | the document sets no limit; an unbounded loop would hang the caller on a broken GuC |
| Media-only workaround rows match the single GT on platforms without a standalone media GT | the document's media rows name media IPs that only exist on a media GT; before Meteor Lake media IP equals graphics IP |
| HuC and GSC candidates are listed only for the media GT on Meteor Lake and later | the HuC and GSC live on the media GT there (5.4) |
| DG2's HuC is loaded by the GSC through the mei PXP driver: reported as `huc_loaded_by_gsc`, never loaded | the OS has no mei PXP driver |
| Wa_14025883347's waits (idle flow 100 ms, SRAM idle 5 ms) are waits, not conditions: the reset follows either way | as the document describes it; the test checks the reset still happens when SRAM never goes idle |
| The CSS parser also rejects `ucode_size == 0` and signatures shorter than 256 bytes | not in 8.2's rules, but such an image cannot be uploaded (no code; the boot ROM reads 256 bytes) |
| `load_guc()` does not reset the GuC | so a HuC copied by DMA just before stays in the WOPCM; the caller runs `reset_guc()`, `upload_huc()`, `load_guc()` (7.1 order) |
| The GuC model's behaviour (GDRST clearing on the next read, DMA completing at once, boot ROM status values for a bad WOPCM) | assumptions written at the top of `tests/FakeIntelUcGuc.hpp`; no hardware to compare with |
| On a platform with a standalone media GT, `UcGucInterrupts::disable()` sets only this GT's `GUC_SG_INTR_MASK` bit and leaves the shared `GUC_SG_INTR_ENABLE` alone (one GT alone keeps the document's "0 to the enable, all ones to the mask") | 14 gives the disable for one GuC; the two GuCs share both registers (one enable bit, one mask half each, as the enable step says), so the literal disable on one GT's reset or suspend would silence the other GuC |
| Gen9 GuC-to-host interrupt routing is not set up; `UcGucInterrupts::supported()` is false there and the caller polls `receive()` | the document gives the routing registers only from Gen11 (section 14) |
| The CT H2G buffer always lives in system memory | xe moves it to device-local memory on discrete parts; `UcMemoryPlace::DeviceLocal` exists but CT asks for `System` until the R1 adapter can place it |
| The second `GET_HWCONFIG` answer's DATA0 is not compared with the size | 8.9 does not say what it holds after the copy; the table is validated by walking it instead |
| G2H zero dwords are skipped as empty headers; credit underflows are clamped to the total and counted (`credit_underflows`) | 8.6 describes the zero fill for H2G only; a GuC that returned more credit than taken would otherwise wrap the counter |
| Only the H2G descriptor's head is checked when sending, not its status word | 8.6 sending step 1 names the head; the status is checked on the receive path |
| The i915-only workaround KLVs 0x9001 and 0x9006 are never sent | xe policy from 12.00; the platforms below 12.00 do not use KLVs |
| Blocking CT requests answered "retry" give up after 50 retries (`RetryExhausted`) | the document gives the 5 ms x attempt back-off but no limit |
| The CT GuC model's behaviour (immediate processing at the doorbell, reply placement, credit accounting) | assumptions written at the top of `tests/FakeIntelUcCtGuc.hpp`; no hardware to compare with |
| Fused frequency registers for Gen9 and Gen11 | 15.1 gives none; `uc_read_fused_frequencies` returns false and `uc_boot_guc` then makes no frequency request |
| The frequency request waits 100 us (the low end of "100..300 us") | the document gives a range; the request is a hint the hardware may take later |
| A GuC file is copied whole into GGTT memory; xe's move of the copy to device memory on discrete parts is not done | needs the R1 adapter's device-local placement |
| ADS capture lists are placed 64-byte aligned after a shared null list | 15.5 gives no alignment; any aligned placement is valid for the GuC's pointer |
| VF-owner capture lists are all the null list; steered capture registers (per slice/subslice) are supplied by the caller | 15.5 lists the steered registers per platform topology, which the family unit knows |
| 64-bit capture registers are listed low dword first, then high | the document lists the pairs without an order |
| Golden context sizes must be known at `UcAds::create` (no 256 KiB slack); the um init `base_dpa` is always 0 | the document leaves the slack to the driver; um queues live in system memory |
| Save/restore lists are sorted by offset and de-duplicated; a duplicate with different flags is refused (`BadConfig`) | the GuC binary-searches the list (8.4); the conflict rule is the unit's choice |
| `INDIRECT_RING_STATE` is captured on every platform that has the register | as the document's table lists it |
| Multi-queue group: the primary queue is written at CGP position 0; the CGP sync request reserves 3 credits | assumptions; 10.8 does not say where the primary goes or how much credit its done event takes |
| v69: `engine_presence` is 0 in the process descriptor and the v69 work queue uses the i915 layout | 10.9 gives the fields without values for these |
| TLB seqnos skip 0 and wrap at 0xFFFFF; 3 credits are reserved for every TLB request, also those without a seqno | the document gives the range, not the wrap; seqno wrap is not exercised in the test |
| No TLB request timeout | the document gives none; `reset()` cancels every pending request (listeners see `cancelled`) |
| The per-context TLB invalidation form is unverified | the document's section 19 lists it as unconfirmed |
| SLPC: Panther Lake's duty-cycle parameters are sent as "enable 0, disable 1" | 15.1 step 3 names both parameters for turning DCC off |
| SLPC: the user's limits are re-applied maximum first, then minimum; `finish_load()` restores Wa_22019338487's saved limits the same way | the order keeps min <= max at every step; the document gives no order |
| SLPC: the L2-flush cap's 100 ms wait polls every 20 us and reports `FrequencyTimeout` instead of continuing | the document gives the 100 ms bound only |
| GuC RC on PVC returns `NotSupported` without a message | xe sends nothing there (15.2) |
| Engine activity: entries are cached per `global_change_num` for the device-wide buffer only; per-function buffers are read every time | 15.4 describes the cache for the device buffer |
| TSan: IntelUcCtTest was built by hand with `-fsanitize=thread -Wno-tsan` (GCC warns about `atomic_thread_fence`) and ran clean | `scripts/driver-unit-check.sh` has no TSan mode |

## Integration requests

- **R1 (MemoryAndSubmission):** an adapter implementing `hardware::intel_uc::IUcGgtt` (`IntelUcGgtt.hpp`) over the GT's GGTT: `allocate()`
  returns a pinned, zeroed, 4 KiB-aligned block mapped for the CPU, placed in system or device-local memory as asked, at a GGTT address
  at or above the WOPCM size and wholly below `GUC_GGTT_TOP` (0xFEE00000); `release()` unmaps and frees it; `cpu_wrote()` and
  `device_wrote()` do the cache maintenance (flush before the GuC reads, invalidate before the CPU reads) on non-coherent parts.
  The unit checks alignment and range itself and refuses a block that breaks them.
- **R1 additions:** Wa_22016122933 needs the CT and ADS buffers mapped uncached for the CPU on the affected platforms; the ADS um
  queues must be physically contiguous and uncached.
- **R2 (MemoryAndSubmission):** an implementation of `IUcForcewake` (`IntelUcFrequency.hpp`): `get_all()` wakes every forcewake domain
  and waits for the acknowledgements, `put_all()` releases them.
- **R1 addition (GSC):** `UcMemoryPlace::Stolen`: the GSC firmware's 4 MiB load buffer must come from graphics stolen memory (7.6 step 2).
- **R3 (Intel family units with a GSCCS, Meteor Lake and later; MemoryAndSubmission):** an implementation of
  `hardware::intel_uc::IUcGscEngine` (`IntelUcGsc.hpp`): run a batch of GSCCS commands from a kernel context with GGTT addressing and wait
  for it, reporting a timeout or an engine error.
- **R4 (the mei / CSME driver, when one exists):** an implementation of `hardware::intel_uc::IUcCsmeProxy` over the mei GSC-proxy
  component (`send(buf, size)`, `recv(buf, size)`, bound or not). Until then the GSC loads but its proxy cannot start (state stays 4 or
  below; protected content depends on it; the HuC's second authentication, 7.6 step 7, comes before the proxy and does not).
- **R6 (Intel family units, MemoryAndSubmission):** create one `hardware::intel_uc::UcGuc` per GT (`IntelUcGuc.hpp`) with the GT's
  register space, time source, allocator, the R1 GGTT adapter, the R2 forcewake and a firmware source, and implement `IUcGucOwner`:
  engine discovery (engines, golden sizes, workaround/tuning registers per engine for the ADS), recording the golden contexts, the full GT
  reset (GDRST all domains), re-registering contexts after a reload (`UcSubmission::reset_all_contexts()` first), routing the remaining
  GuC events to `UcSubmission`/`UcTlbInvalidation`/page faults, and the reset, log and GSC workers. Route the GuC interrupt vector
  (class "other", instance 0 or 16) to `UcGuc::handle_interrupt()`; on Gen9 poll it every `kCtSafeModePollUs`.
- **R5 (family units):** call `UcGsc::enable_interrupts()` with the GSCCS engine bits and route class "other" instance 3 (HECI2) to
  `UcGsc::proxy_exchange()` on a worker, instance 6 vector bit 5 to `UcGsc::finish_engine_reset()`.

- **R7 (Intel family units with PXP, MemoryAndSubmission):** an implementation of `hardware::intel_uc::IUcPxpEngines` (`IntelUcPxp.hpp`):
  `run_gsc()` on a GSCCS kernel queue whose commands run from a private PPGTT, with two 4 KiB pages mapped uncached at known PPGTT
  addresses (`UcPxpBuffers`); `run_video()` on a video decode engine in a context whose per-process HWSP takes the scratch store at byte
  0x100. Route class "other" instance 4 (KCR) to `UcPxp::handle_interrupt()` and run `process_events()` on a worker when it returns true;
  call `suspend()`/`resume()`; check protected objects against `key_instance()`.
- **R8 (the mei PXP driver, when one exists):** `IUcPxpMeiClient` for API 4.2 (CSME on Tiger Lake/Alder Lake, the GSC HECI on DG2).
- **R9 (display units of display version 14 and later; the mei HDCP driver before):** drive the HDCP 2.x transmitter state machine with
  the sink through `UcHdcp` over `UcHdcpGscTransport` (or an `IUcHdcpTransport` over the mei HDCP component before display version 14).
- **R10 (Battlemage family unit):** `IUcPcodeMailbox::read()` over the pcode mailbox (command 0x7D, sub-command 4: number of fans).
- **R11 (the mei late-binding component, when one exists):** `IUcLateBindMei` over the CSC's MKHI and late-binding clients; call
  `UcLateBind::push()` at boot and after every resume.
- **R12 (Crescent Island family unit):** a `UcSysctrl` over BAR 0: `map()` at probe and resume, `unmap()` before suspend; route
  `GFX_MSTR_IRQ` bit 11 to `drain_events()`; run `process_errors()` at the end of probe and from the PCIe error handler and act on its
  `UcRasAction`.
- **R13 (MemoryAndSubmission, VF and MSI-X builds):** a tile-level `hardware::intel_uc::UcMemirq` (`IntelUcMemirq.hpp`) initialised inside
  the VF's GGTT range (one page, or one per engine instance with MSI-X), passed to each GT's `UcVfGuc` in `UcVfResources::memirq`; write
  the memirq dwords of every engine's LRC with `uc_memirq_program_lrc(regs, memirq.engine_lrc(page, msix, vector))`; on the tile's interrupt
  call `handle_engines()` for the engines and `UcVfGuc::handle_memirq()` per GT; turn the mask on with `set_enabled(true)` at postinstall.
- **R14 (VF owner, MemoryAndSubmission):** `IUcVfOwner::migration_fixups()`: shift the GGTT mappings by the given amount and rewrite each
  LRC's status-page pointer (and the memirq dwords when told they moved); stop submitting on `migrated()` and call `recover_migration()` on a
  worker, primary GT before media GT.
- **R15 (discrete family units, PF):** `IUcLmttOwner` over the tile's VRAM (64 KiB-aligned tables, write-combining flush), multicast steering
  for `multicast_write32()`, and `invalidate_lmtt()` as `UcTlbInvalidation` full invalidations on every GuC of the tile; call
  `UcLmtt::program()` on every GT after each reset, `prepare()`/`populate()` when provisioning a VF's LMEM and `drop()` at its FLR/unprovision.
- **R16 (PF owner):** `IUcPfMigrationOwner` (GGTT entries and local-memory chunks to and from the migration stream, a copy engine for the
  memory) for `UcPfMigration`, one object per GT.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/GuCHuC --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/GuCHuC --test IntelUcWopcmTest
```

Tests: IntelUcAbiTest, IntelUcFirmwareImageTest, IntelUcWopcmTest, IntelUcBootTest, IntelUcMmioTest (threads), IntelUcCtTest (threads),
IntelUcInterruptTest, IntelUcWorkaroundTest, IntelUcHwconfigTest, IntelUcFeaturesTest, IntelUcFirmwareTest, IntelUcFrequencyTest,
IntelUcAdsTest, IntelUcSubmissionTest (threads), IntelUcMemoryTest, IntelUcSlpcTest, IntelUcActivityTest, IntelUcLogTest, IntelUcGscTest,
IntelUcG2gTest, IntelUcGucTest (threads), IntelUcPxpTest (threads), IntelUcLateBindTest, IntelUcSysctrlTest (threads),
IntelUcSriovTest (threads), IntelUcPfControlTest (threads), IntelUcMemirqTest (threads), IntelUcLmttTest (threads), IntelUcPfMigrationTest.

IntelUcPxpTest and IntelUcSysctrlTest were also built by hand with `-fsanitize=thread -Wno-tsan` (sources as in `Driver.unit`, output in
`build/hosttmp/IntelUc/tsan/`) and ran clean.

IntelUcMemirqTest and IntelUcLmttTest were built the same way in pass 4 (sources as in `Driver.unit`) and ran clean.

TSan (by hand, outside the unit check):

```
U=src/Hardware/GraphicsProcessingUnit/Intel/GuCHuC; S=$(for f in Platform FirmwareImage FirmwareTable Firmware Wopcm BootParams Loader Mmio Ct Interrupts Workarounds Hwconfig Features Frequency Ads Slpc Activity Log Gsc Huc Guc; do echo $U/IntelUc$f.cpp; done)
g++ -std=c++20 -O1 -g -fsanitize=thread -pthread -I src -I tests -o build/hosttmp/IntelUc/tsan/IntelUcGucTestTsan tests/IntelUcGucTest.cpp tests/HostThreads.cpp $S
```

Last run (review after pass 4 of the third run, `--clean`): x86_64 and aarch64 compile 36 sources with 0 warnings and all twenty-nine tests pass
(ASan/UBSan).
Earlier (end of pass 5 of the first run): x86_64 and aarch64 compile 25 sources with 0 warnings, all twenty-one tests pass (ASan/UBSan), and pass 24 at a
time on a loaded host; IntelUcGucTest, IntelUcCtTest and IntelUcSubmissionTest pass under TSan with no reports.
