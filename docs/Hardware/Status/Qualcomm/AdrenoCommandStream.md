# Adreno command stream (all generations): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream` (manifest `Driver.unit`, name `AdrenoCs`, namespace
`hardware::adreno_cs`) is a **library unit**: it registers no driver (no `register` line) and offers nothing upward by itself. The
Adreno family units of wave 2 (`AdrenoA2xx` to `AdrenoA8xx`, and `AdrenoGmu`) include its headers and link its sources through `needs:`.
It is built for the AArch64 kernel image (`arch: aarch64`), the only image that has Adreno GPUs. It is written from
[docs/Hardware/Qualcomm/AdrenoCommandStream.md](../../Qualcomm/AdrenoCommandStream.md) and its companions `.Opcodes.md` and
`.Packets.md`. **Nothing in it has run on hardware or in QEMU**: it is checked against host tests on the shared register model
(`tests/RegisterModel.hpp`), a virtual clock and a fake GPU memory, which are a reading of the same document.

After implementation pass 2 and two independent reviews every checklist item is done or recorded as an open gap with its cause (K2). The
second review checked the register map (5.1-5.6), `CP_ME_INIT` payloads (7.1), the PM4 worked examples (10.2), the kernel ring and
page-table switch sequences (9.3, 10.5), the preemption sizes and record layouts (10.10), the firmware rules (8.2, 8.2.2), the SMMU
constants (5.6, 9.2) and the hang check and recovery (15.2, 15.3) against the document, re-ran the generator (identical output), and
added `[[nodiscard]]` to the remaining status- and `Optional`-returning functions. What the unit cannot
know (family register offsets, per-chip tables, the GPU power cycle) is passed in by the family units through parameters and small interfaces.

## Checklist

In bring-up order. `[x]` done and tested, `[ ]` remaining, `[gap]` recorded under Open gaps with its cause.

### A. Tables and identification (1, 5, companions)
- [x] A1 Generator `generate_tables.py`: opcodes (144, with generation ranges), events, enums and every packet payload field of the
      companions into `AdrenoCsTables.hpp`.
- [x] A2 Generations, chip ID decoding (legacy `core` byte; Qualcomm numbering 0x43/0x44 needs the family table), the per-chip facts this
      document gives (APRIV list 5.2, preemption record sizes 10.10, 64 draw-state groups 11.1), GMEM base parameter (17.1).
- [x] A3 CP register map per generation (5.1, 5.3, 5.4, 5.5).

### B. PM4 framing (10.2, 18.1)
- [x] B1 Odd parity and header encoders for types 0, 2, 3, 4, 7 (worked examples of 10.2).
- [x] B2 Header decoder with the per-generation detection rules (type-1 rejected; reserved bits; parity; A5xx+ accepts only 4/7).
- [x] B3 Stream writer: register writes (type-4 split at 127 registers, type-0 "same register"), type-3/type-7 packets, the kernel packets
      of 10.3 in their per-generation forms, out-of-memory remembered.
- [x] B4 Stream walker and validator: ring and IB levels (RB, IB1, IB2), `CP_INDIRECT_BUFFER(_PFD/_PFE)`, `CP_INDIRECT_BUFFER_CHAIN` last
      packet only, 20-bit IB size, dword alignment, packet past the end of its buffer, unreadable IB memory; truncation and bit-flip tests.
- [x] B5 Text dump of a packet (opcode name by generation) for crash dumps.
- [x] B6 Packets of 10.11: `CP_BOOTSTRAP_UCODE`, `CP_REG_WR_NO_CTXT`, `CP_WIDE_REG_WRITE`, `CP_MEM_TO_REG`, `CP_REG_TO_SCRATCH`,
      `CP_SCRATCH_TO_REG` (A3xx/A4xx vendor form), `CP_COND_EXEC`/`CP_COND_WRITE`/`CP_COND_REG_EXEC`, `CP_INVALIDATE_STATE`,
      `CP_TEST_TWO_MEMS`, `CP_CONTEXT_UPDATE`, and Mesa's `CP_CCHE_INVALIDATE`, `CP_BARRIER`, `CP_SCOPE_CNTL`.

### C. Ring and memory blocks (6, 9.4, 10.1, 10.5)
- [x] C1 Ring arithmetic: free space, wrap, WPTR value, reserve with a poll of RPTR through `ITimeSource` (1000 ms).
- [x] C2 `memptrs` layout (2080 bytes per ring: rptr, fence, bv_rptr, bv_fence, stats[64], ttbr0, context id, perfcounter fence) and the
      wrapping fence comparison.
- [x] C3 `CP_RB_CNTL` value and the RPTR shadow decision (APRIV, `CP_WHERE_AM_I`, `NO_UPDATE`).

### D. Firmware (8)
- [x] D1 Image container: header dword skipped, version words (PM4 dword 1, PFP dword 5, KGSL `get_ucode_version` form).
- [x] D2 Acceptance rules: A5xx PFP `CP_WHERE_AM_I`, `a630_sqe.fw`, `a650_sqe.fw`, `a660`/A7xx/A8xx accepted, other A6xx names refused.
- [x] D3 A8xx preemption-record table inside the SQE image (8.2.2) with bounds checks.
- [x] D4 Upload: A2xx-A4xx through the PFP and ME ports (`CP_DEBUG` before), A5xx+ instruction-base registers (SQE, PFP/ME, AQE).
- [x] D5 A3xx bootstrap with `CP_BOOTSTRAP_UCODE` and jump-table warm start (8.2.1), with the PFP version check and fallback.
- [x] D6 Firmware lookup (8.1): `qcom/<name>` then `<name>` through `IFirmwareSource::read_first`; the SQE names whose acceptance rules
      differ (a630, a650, a660, a702). The per-chip name tables are the family units' (per-generation documents).

### E. CP initialisation (7)
- [x] E1 `CP_ME_INIT` payloads per generation (7.1), A2xx protection variants, A5xx workaround dword, A7xx/A8xx thread-control prefix.
- [x] E2 Protect entries: old and new formats, the programming order (A6xx last slot, A8xx global + per-pipe), `CP_APRIV_CNTL` values.
- [x] E3 CP bring-up sequence (steps 1-9) over `IRegisterSpace` with a CP device model (`tests/FakeAdrenoCsCp.hpp`): halt, protect and
      APRIV, ring and memptrs reset with the fence clamp, firmware, ring registers, start, `CP_ME_INIT`, idle wait, secure-mode decision.
      Steps 6 (`IPreemptionSetup`) and 10 (`emit_preemption_start`) were added with G4. A failure after step 7 halts the CP again
      (`halt_cp`: `CP_ME_CNTL` = HALT on A2xx-A4xx, `CP_SQE_CNTL` = 3 on A6xx and later).
- [x] E4 Fenced WPTR write through the GMU AHB fence (6), deferred while preempting or not current.
- [x] E5 Idle wait (6): RPTR == WPTR, then the generation's busy test (family callback), 1000 ms each.
- [x] E6 Zap shader / secure mode decision (8.3): the unit side (node present, PAS available, `CP_SET_SECURE_MODE 0` vs
      `RBBM_SECVID_TRUST_CNTL` = 0).

### F. Memory management (9)
- [x] F1 LPAE stage-1 page format (9.2) as an `IPageTableFormat`; PTE attribute selection (privileged, read-only, cached-coherent).
- [x] F2 Kernel address space in TTBR1 and per-process address spaces in TTBR0 (9.1): ranges, 4 GiB quirk, `RangeAllocator`.
- [x] F3 SMMU context bank programming (5.6): SCTLR, ACTLR 0x303, TCR (EPD0/EPD1), TTBR1, the switch to split mode.
- [x] F4 TLB maintenance after unmap (9.5).
- [x] F5 PRR page (9.6).

### G. Submission (9.3, 10)
- [x] G1 Page-table switch sequences: A6xx, A7xx/A8xx (9.3), the 3-dword KGSL form, A5xx/A6xx without APRIV (9.3.1), A3xx/A4xx register
      sequence (9.3.2).
- [x] G2 Kernel ring sequences per submit: A2xx-A4xx, A5xx, A6xx, A7xx/A8xx (10.5) with skipping rules and `CP_WHERE_AM_I` cadence.
- [x] G3 Event write encodings (10.6), waits and conditional execution (10.7), thread control (10.9).
- [x] G4 Preemption records (A5xx and A6xx+ layouts), SMMU-info block, the kernel postamble, record sizes (10.10, 10.5 step 3); bring-up
      steps 6 and 10 (7).
- [x] G5 Rings, priorities and in-flight limit (8 per ring), retire on the fence interrupt.

### H. Rendering helpers (11)
- [x] H1 `CP_SET_DRAW_STATE` group encoding (11.1) with the GROUP_ID width per chip.
- [x] H2 `CP_SET_MARKER` values (11.2).
- [x] H3 Binning: VSC stream sizing, `CP_SET_BIN_DATA5`, overflow check packets and overflow word decoding (11.3).
- [x] H4 Draw initiators and load-state headers (11.4); amble registration (11.5).

### I. Interrupts, faults, recovery (5.4, 14, 15)
- [x] I1 CP interrupt status decoding (AXXX, A5xx, A6xx/A7xx incl. BV/LPAC, A8xx global/pipe), `CP_PROTECT_STATUS`, `CP_SQE_STAT_DATA`.
- [x] I2 Hang check with progress detection (15.2) and the IFPC rule.
- [x] I3 Recovery steps (15.3): fence advance, fault counts, resubmission order.
- [x] I4 SMMU fault capture and decoding (FSR, FSYNR0/1 block IDs, UCHE client lists), stall-on-fault policy and terminate (15.4).
- [x] I5 Always-on counter conversion (15.1).

### J. Kernel-to-user interface (17)
- [x] J1 Parameters, GEM flags and `gem_info` operations.
- [x] J2 Submit validation (flags, bos, cmds, relocations, VM_BIND mode).
- [x] J3 Submit queues and priorities.
- [x] J4 VM_BIND operation validation and execution.
- [x] J5 Performance-counter configuration validation.

### K. Other engines (13)
- [x] K1 AQE image loading (A8xx, A750 offsets, `CP_AQE_APRIV_CNTL`).
- [gap] K2 Host-driven LPAC ring: no source describes it (document 19).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Companion tables (opcodes, events, enums, packet fields) | `AdrenoCsTables.hpp` (generated by `generate_tables.py`) | AdrenoCsPm4Test | complete |
| 1.1 generations, chip facts, 5 CP registers | `AdrenoCsGeneration.hpp/.cpp` | AdrenoCsPm4Test | complete |
| 10.2 headers, 10.3 kernel packets, 10.11 vendor and Mesa packets | `AdrenoCsPm4.hpp/.cpp`, `AdrenoCsWriter.hpp/.cpp` | AdrenoCsPm4Test | complete |
| 10.4 indirect buffers, 18.1 walker for dumps | `AdrenoCsWalker.hpp/.cpp` | AdrenoCsWalkerTest | complete |
| 6, 10.1 ring, 9.4 memptrs, 10.5 fence comparison, 5.2 RB_CNTL | `AdrenoCsRing.hpp/.cpp` | AdrenoCsRingTest | complete |
| 8 firmware images, 8.2.1 bootstrap, 8.2.2 A8xx record table | `AdrenoCsFirmware.hpp/.cpp` | AdrenoCsFirmwareTest | complete |
| 7.1 `CP_ME_INIT`, 5.5 protection and APRIV | `AdrenoCsInit.hpp/.cpp` | AdrenoCsInitTest | complete |
| 6 doorbell and idle wait, 7 bring-up (steps 1-10, CP halted again on failure), 8.3 secure-mode decision | `AdrenoCsCp.hpp/.cpp` | AdrenoCsCpTest (`tests/FakeAdrenoCsCp.hpp`) | complete against the CP model |
| 9.1 address spaces, 9.2 LPAE format, 5.6 context bank, 9.5 TLB, 9.6 PRR, 15.1 always-on, 15.4 SMMU faults | `AdrenoCsSmmu.hpp/.cpp` | AdrenoCsSmmuTest (4 threads; TSan clean) | complete |
| 9.3 page-table switch, 10.5 kernel ring sequences, 10.7 conditionals, 10.10 preemption records, 17.4 ring schedule | `AdrenoCsSubmit.hpp/.cpp` | AdrenoCsSubmitTest (threads; TSan clean) | complete |
| 11 draw-state groups, markers, binning, draws, load state, ambles | `AdrenoCsState.hpp/.cpp` | AdrenoCsStateTest (fuzz) | complete |
| 5.4/14 CP error status, 15.2 hang check, 15.3 recovery | `AdrenoCsFault.hpp/.cpp` | AdrenoCsFaultTest | complete |
| 17 render-node interface checks, VM_BIND execution | `AdrenoCsUapi.hpp/.cpp` | AdrenoCsUapiTest (truncation, bit flips, fuzz) | complete |
| 13 AQE loading | `AdrenoCsFirmware.hpp/.cpp` (`program_instruction_bases`) | AdrenoCsFirmwareTest | complete |
| 12 display, suspend/resume, runtime power, registration, upper interface | - | - | not applicable: a library unit (no `register` line, no device); the CP does not drive the display (12); the GPU power cycle, suspend and resume are the family units' (`IRecoveryHost::reinitialize`) |
| CP device model | `tests/FakeAdrenoCsCp.hpp` | AdrenoCsCpTest | consumes the ring on WPTR writes, decodes headers, answers `CP_WHERE_AM_I`; a reading of sections 6, 7, 10.2 |

Every register offset in this unit is a **dword offset** as the document gives it; `IRegisterSpace` accesses use offset × 4.

## Never run on hardware

No Adreno GPU and no QEMU machine with one is available (no QEMU machine models an Adreno). Everything is checked against the document
through host tests: the register model, `tests/FakeAdrenoCsCp.hpp` (the CP), a virtual clock and fake GPU memory. Only the AArch64 kernel
image builds the unit (`arch: aarch64`); it reaches the kernel through the Adreno family units of wave 2, which link it with `needs:`. On real
hardware look first at the family unit's bring-up result (`bring_up_error_name()`: "CP not idle" means the firmware or the ring registers
are wrong), then at the walker dump of the ring (`format_stream_packet`) and the decoded CP error status.

## Open gaps

| Gap | Cause |
|---|---|
| Type-1 PM4 headers are refused by the decoder and never emitted | The sources disagree on the field positions and length (document 10.2, 19); type 0 does the same job. |
| The decoder refuses type 0/3 on A5xx and later and type 4/7 on A2xx to A4xx | What the CP does with them is in no source ("Needs a hardware test", 19). |
| A type-7 header with bit 14 set is refused | No source assigns the bit (19). |
| A packet that runs past the end of its IB is reported as malformed | The CP's behaviour is undocumented; KGSL's parser rejects it (10.4, 19). |
| Host-driven LPAC ring | No source shows how the host initialises it (13, 19). |
| No `CP_DEBUG` value is written on A4xx before the microcode upload | The document gives values for A2xx (0x02000000) and A3xx (0x0a000000) only (5.3); writing a guessed value could change clocking. |
| `CP_WHERE_AM_I` support of a650 and later SQE images is reported by the patched-image test only | The document ties the version rule for `CP_WHERE_AM_I` to a630 alone (8.2); on those chips the RPTR shadow comes from APRIV (5.2). |
| A3xx/A4xx `CP_MEM_TO_REG` is written in the [KGSL-8994] form (count in bits 31:16 of dword 0) | The Packets companion's field layout and the vendor driver's use disagree; the vendor form is the one known to run (10.8). |
| The bring-up's idle wait reads RPTR through the reader the caller passes; the fake CP writes WPTR as the `CP_WHERE_AM_I` value | What RPTR a real CP reports for `CP_WHERE_AM_I` (the fetch position or the packet's own) is not stated (6); during bring-up the GPU is powered and `MmioRptrReader` is exact. |
| A8xx per-pipe registers (protect, APRIV) are reached through `IPipeAperture`, implemented by the A8xx unit | The pipe aperture is described in the A8xx document, not in this one (5.5). |
| `CP_SET_DRAW_STATE` group IBs are followed by the walker only when their count is non-zero and neither DISABLE bit is set | Groups with LOAD_IMMED or the other flags are entered the same way; what the CP does with their other flags is irrelevant to the IB rules (11.1). |
| Global SMMU-500 set-up (SMR, S2CR, CBAR, CBA2R, CB_TCR2, sCR0) is not programmed | The document gives only the context-bank registers (5.6); the global part belongs to the SMMU driver or firmware. |
| `CB_MAIR0/1` offsets (0x38/0x3c) and the TCR fields other than EPD0/EPD1 (T0SZ/T1SZ, TG, IRGN/ORGN/SH, IPS) come from the ARM VMSAv8-64 and SMMU architecture, not from the document | 5.6 names the registers and the EPD bits only. |
| NS and NSTable descriptor bits are left 0 | The document does not say which security state the GPU tables live in; they keep the non-secure default. |
| The TLB flush waits at most 1 s for `TLBSTATUS` | The document gives no timeout (9.5). |
| A TLB flush invalidates the whole context (`TLBIALL`), never one ASID | The document gives no by-ASID or by-VA invalidate offset (9.3.2, 9.5). |
| Fault block 2 of the A660 family decodes as Unknown; client names of the A6xx/A660/A7xx/A8xx blocks beyond the UCHE list are numbers only | The names live in the per-generation documents (15.4). |
| Soft-pinned ranges are kept as a hole list beside the `RangeAllocator` | `RangeAllocator` cannot give a reserved range back (integration request below). |
| `mask_fault_interrupt()` writes SCTLR without the space's mutex (it runs from the fault interrupt) | A writer holding the mutex at the same moment may restore CFIE; the interrupt then fires again and is masked again. |
| A2xx/A3xx 8-bit indices (`pc_di_index_size` 2) are refused by `draw_initiator()` | The 1-bit INDEX_SIZE field of `vgt_draw_initiator` cannot hold 2, and no source says whether SMALL_INDEX carries the second bit (Packets companion). |
| `CP_SET_BIN_DATA5` is written with 7 (8 with the absolute mask) payload dwords; the two extra A7xx addresses are not emitted | Their meaning is unknown (11.3, Packets companion). |
| `CP_DRAW_INDX_OFFSET` is always written in its full form (with index fields, zero for auto-index draws) | No source gives a short form for non-indexed draws (11.4). |
| A3xx/A4xx `CP_PROTECT_STATUS` is not decoded (raw value only) | Its bit layout is in no source this unit uses (5.4). |
| A8xx `CP_SQE_STAT_ADDR_PIPE` / `_DATA_PIPE` offsets are passed in by the A8xx unit | They are in the A8xx Registers companion, reached through its pipe aperture (5.4). |
| The A5xx opcode read uses `CP_PFP_STAT_ADDR` / `_DATA` offsets passed in by the A5xx unit | They are in the A5xx document (section 14), not in this one. |
| In VM_BIND mode a command of fewer than 4 bytes is dropped instead of submitted | The kernel does not check the size (17.3); a zero-dword IB has nothing to run. |
| Syncobj arrays need a stride of at least 16 bytes; COMM/CMDLINE strings are not length-limited here | The document does not give the kernel's stride or length rules (17.1, 17.3); the caller copies the strings. |
| The bin-preamble trigger at BV `CP_THREAD_CONTROL` synchronisation is a firmware event the host never sees | `amble_runs()` covers context switches only (11.5). |
| `CP_REG_TO_SCRATCH` / `CP_SCRATCH_TO_REG` are written in the A3xx/A4xx [KGSL-8994] form only; A5xx and later refuse them (`NotInGeneration`) | The Packets companion's layout has a 3-bit CNT whose meaning (count or count - 1) no source states (10.11), and no A5xx-and-later driver emits them. |
| `CP_TEST_TWO_MEMS` is written for A2xx-A4xx only; which comparison ends its wait is not modelled | The document gives only the 32-bit vendor form and says the exact test is not described (10.11). |
| `CP_PREEMPT_TOKEN`, `CP_RECORD_PFP_TIMESTAMP`, `CP_SET_STATE`, `CP_SET_UNK_BIN_DATA` have no writer (only the generic `packet()`) | No payload layout is given and no driver emits them (10.11, 16, 19). |
| A failed bring-up on A5xx leaves the PFP/ME released | The document gives only the release value (0) of `CP_PFP_ME_CNTL`, no halt value (5.3, 7); `halt_cp` returns false there and the A5xx unit power-cycles the GPU. |
| The spurious BV `RTWROVF` interrupt of the A845/A850 family is not masked here | The BV interrupt mask register is in the A8xx document (16); `decode_a8xx_pipe_status` reports it as `RenderTargetOverflow` and the A8xx unit masks it. |
| The R600-style host RPTR reset through `CP_RB_RPTR_WR` is not used | No Adreno driver uses it and the document lists it under "Needs a hardware test" (5.2); the ring is reset by halting and reprogramming (7). |
| Zap-shader loading (MDT/MBN segments, the PAS 13 secure-world calls) is not in this unit | It is the family units' (A5xx document; the per-chip file names and the SCM interface); this unit takes the outcome (`ZapResult`) and applies step 9 (8.3). |

## Integration requests

### R1: `RangeAllocator::unreserve` to give a soft-pinned range back
- File: src/Utility/RangeAllocator.hpp (class `RangeAllocator`)
- Change: add `[[nodiscard]] bool unreserve(uint64_t start, uint64_t bytes);` that returns a range taken with `reserve(start, bytes)` to the
  free list (false when it was not reserved with exactly that start and size), merging it with free neighbours like `release()`.
- Why: soft-pin (`MSM_INFO_SET_IOVA`, 17.2) must give its address range back when the buffer goes away.
- Without it: `AdrenoCsAddressSpace::map_pinned` keeps released pins as a hole list beside the allocator and reuses the holes for later pins;
  the holes are never handed out by `map()`. AdrenoCsSmmuTest covers the hole list (split, reuse, OOM).

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream --test AdrenoCsPm4Test
```

Tests: AdrenoCsPm4Test, AdrenoCsWalkerTest, AdrenoCsRingTest, AdrenoCsFirmwareTest, AdrenoCsInitTest, AdrenoCsCpTest, AdrenoCsSmmuTest,
AdrenoCsSubmitTest, AdrenoCsStateTest, AdrenoCsFaultTest, AdrenoCsUapiTest. The threaded tests (AdrenoCsSmmuTest: 4 threads mapping and
unmapping; AdrenoCsSubmitTest: threads on the ring schedule) were also built (re-run in the review pass) with `g++ -fsanitize=thread` under `build/hosttmp/AdrenoCs/tsan`
(the clang on the host has no TSan runtime) and pass with no report.

Last result (review pass, `--clean`):

```
compile aarch64: ok (13 sources, 0 warnings)
test AdrenoCsPm4Test: passed
test AdrenoCsWalkerTest: passed
test AdrenoCsRingTest: passed
test AdrenoCsFirmwareTest: passed
test AdrenoCsInitTest: passed
test AdrenoCsCpTest: passed
test AdrenoCsSmmuTest: passed
test AdrenoCsSubmitTest: passed
test AdrenoCsStateTest: passed
test AdrenoCsFaultTest: passed
test AdrenoCsUapiTest: passed
driver-unit-check: AdrenoCs passed
```
