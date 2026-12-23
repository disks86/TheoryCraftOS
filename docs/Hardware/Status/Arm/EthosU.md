# Arm Ethos-U55/U65/U85 NPU: state of the driver unit

The unit `src/Hardware/NeuralProcessingUnit/Arm/EthosU` (manifest `Driver.unit`, prefix `EthosU`, namespace `hardware::ethos_u`) is
written from [docs/Hardware/Arm/EthosU.md](../../Arm/EthosU.md) and its companions (`EthosU.Registers.md`, `EthosU.Commands.md`,
`EthosU.Formats.md`, `EthosU.U55.md`). It is meant for the AArch64 kernel (`arch: aarch64`: i.MX93, Corstone-1000/A320, RZ/G3E) and
will offer the NPU upward as an `INeuralProcessingUnit` (quantized convolution and addition, section 4.6 of the contract). **Every item of
the checklist is implemented (five implementation passes and an independent review); it has never run on hardware**; what exists is checked against
register and board models only.

## Status checklist

Bring-up order. An item is ticked when the document's behaviour for it is implemented and covered by a host test. Section numbers are
those of `EthosU.md` unless another file is named.

### Registers and identification

- [x] R1. Generated register maps of U55, U65, U85 (every register, reset value, the fields of the BASE/PMU/ID pages) and the PMU
      event lists, from `EthosU.Registers.md` sections 1, 2, 4 and `EthosU.U55.md` section 6 (`generate_registers.py` ->
      `EthosURegisters.hpp`).
- [x] R2. Generated command set of U55, U65, U85 (every opcode, parameter and payload field, per-device masks) from
      `EthosU.Commands.md` (Arm's definitions) and `EthosU.U55.md` section 7 (`EthosUCommands.hpp`).
- [x] R3. 1.3 `ID` / `CONFIG` decode: architecture, product, revision, MACs, SHRAM size (U55/U65), AXI port and weight-decoder
      counts (U85), custom DMA, functional safety; product decided from `CONFIG.product` and checked against `ID.arch_major` and
      `ID.product_major` (16: U55 taken for U65 by Linux); the four U55, two U65 and five U85 configurations (11.8, U55.md 1); the
      Linux-style probe line.
- [x] R4. 5.3 PMU block base (U85 +0x1000), `PMCR.NUM_EVENT_CNT`.

### Reset and configuration (7.2, 7.3, 7.4, 16)

- [x] C1. `ID` and `CONFIG` read before the first reset (16: Linux's first reset with ID = 0).
- [x] C2. `CMD` Q-channel bits written before the soft reset (7.3 step 2) and kept in every later `CMD` write (16: Linux clears them).
- [x] C3. Soft reset: `RESET` with the requested levels (privileged, non-secure by default), `STATUS.reset_status` polled every 1 ms
      for at most 1 s with only `STATUS` read meanwhile; a timeout fails the reset.
- [x] C4. `PROT` checked against both requested levels (Arm's rule; Linux only warns): a mismatch fails the reset.
- [x] C5. U65/U85 memory configuration of 7.2 (`REGIONCFG` 0xaa8a, `AXI_LIMIT0/2` or `MEM_ATTR0/2` + `AXI_SRAM/EXT`), `QCONFIG` = 2
      (16: the stream is in DRAM), U85 `POWER_CTRL` = 0.
- [x] C6. U55 configuration of 7.4/11.9: `AXI_LIMIT0..3` = 0x0f1f0000, `REGIONCFG` 0x5553, `QCONFIG` 2.
- [x] C7. SRAM zeroed after every reset when an `sram` pool is bound (7.2 step 6, 15.1): after the memory configuration, through the CPU window, not
      on a reset that fails before it (`EthosUCore::set_sram`).

### Job start and completion (10.1, 10.7, 14)

- [x] J1. Stream start: idle check, `QBASE` 4-byte aligned, `QSIZE` a multiple of 4, non-zero, at most 16 MiB; 40-bit addresses
      (U55: 32-bit, low words only); `BASEP` low then high for every region the job uses; `QBASE`; U85 `QSIZE` = 0 first; `QSIZE`; a
      barrier; `CMD` = 1 with the Q-channel enables cleared while running.
- [x] J2. Interrupt fast routine: `STATUS.irq_raised` decides ownership; `CMD` clear_irq with the Q-channel bits and
      `clear_irq_history` of the bits seen; `STATUS` read again.
- [x] J3. Job judgement: failed on `bus_status`, `cmd_parse_error`, `ecc_fault`, U55/U65 `wd_fault`, U85 `branch_fault`, or a stop
      with `cmd_end_reached` clear; the fault port/channel kept; an `NPU_OP_IRQ` or PMU interrupt while running is not a completion.
- [x] J4. Polling path: the same routine called from the wait loop when no interrupt line is attached.
- [x] J5. 15.2 progress test: `QREAD` and `STATUS.state` read; while running, `QREAD` polled every 1 ms for up to 100 ms.

### PMU (5.3, 15.3, 16)

- [x] P1. Counter set: event numbers checked against the device's event list, count checked against `NUM_EVENT_CNT`; the 15.3 start
      sequence; read of every counter and the 48-bit cycle counter (high/low/high so a carry is not torn); stop sequence.
- [x] P2. Software totals accumulate across reads; re-programmed after every reset (16: Linux does not).
- [x] P3. Overflow of the 32-bit event counters (and the 48-bit cycle counter) between reads folded into the totals: `PMOVSCLR` and `PMINTSET` with
      the set's mask at start (beyond Linux), `PMOVSSET` read before and after the counters (a wrap between the reads still counts), flags cleared,
      `PMINTCLR` at stop; the overflow interrupt arrives as `STATUS.pmu_irq_raised` and is not a job's end.

### Command stream (10.2-10.6, 17)

- [x] S1. Stream writer (`EthosUStreamWriter`): CMD0 and CMD1 words, 40-bit address payloads (param bits 7:0; 32 bits on U55), every command
      checked against the device's own command list and field masks (generated), sticky-parameter cache with `forget()`, first error kept.
- [x] S2. Validator (`EthosUStreamValidator`, 17): state from "unset" (an operation whose bounds need an unset parameter is refused, stricter
      than Linux), bounds per region of IFM (kernel, stride, padding), IFM2 (broadcast), OFM, every weight stream the device reads (U65-512
      dual-core stream 1, U85 one per weight decoder), scale streams, DMA 1D/2D/3D with signed 40-bit strides (both readings of the U85
      strides covered), internal LUT destinations bounded by the LUT/SHRAM; NHWC/NHCWB16 with TILE2X2 and the Linux reading of TILE3X1;
      the reject list (CMD1 past the end, STOP not last or missing, RESIZE, BRANCH, U85 matmul, indexed DMA, internal DMA source,
      transpose/reverse, U55 custom DMA and user-defined commands, unknown opcodes and reserved bits per device, undefined field values,
      stride 4, U65 NHWC tiles, 9.2 alignment, the U55/U65 SHRAM layout order); written-region set; every truncated prefix and every
      single-bit flip tested.
- [x] S3. Submit-time region checks (`check_submit`, 17): SRAM size, region 2 bound while SRAM is used, every used region bound and large
      enough (region 2 from the SRAM), unused regions refused, the stream bound as a region refused, U55 written regions on the read-only port
      M1 refused.

### Memory (9, 4)

- [x] M1. Region buffers (`allocate_region_buffer`) as physically contiguous DMA memory, page aligned and rounded, inside the device's reach
      (40-bit; U55 below 4 GiB, a block outside is given back). The clean before and the invalidate after a job are D1's.
- [x] M2. The `sram` pool (`find_sram_pool`: the `sram` phandle to an enabled `mmio-sram` node, its first range; `EthosUSram`: the whole pool,
      bounded by the device's reach, with the CPU window used for zeroing); no property: no SRAM, region 2 needs a buffer (S3).

### Device (queue, fences, recovery, power)

- [x] D1. `EthosUDevice` over one core: a software queue of 16 jobs of which one at a time is on the hardware (6), a `FenceTimeline`,
      completion through `DeferredWork` (interrupt) or `poll()` (no line, no thread); the stream copied into device memory and validated
      there (17), `check_submit` on the buffers; the stream copy and every bound region buffer cleaned before the start, the written regions
      invalidated after the job ends (any outcome) and before its fence is signalled (M1's second half).
- [x] D2. 500 ms timeout with the 15.2 progress test (a stream whose `QREAD` moves gets another 500 ms; the offset and command word of an
      abandoned one are kept); recovery by power cycle and reset; the job's fence failed; later jobs run; a recovery that fails gives the
      device up (every queued job failed, `submit()` answers Broken).
- [x] D3. A failed job (error bits or a stop short of the end) recovered by soft reset at once (a power cycle if that reset fails).
- [x] D4. Runtime power: power domain, then clocks `core`, `apb` through `IResourceControl` (Unsupported: left as the firmware set it);
      autosuspend 50 ms after the last job; resume runs the full reset (SRAM zeroed); 7.3 power-down (interrupts acknowledged,
      `power_q_enable`) before the clocks go, in reverse order; a resume that fails turns everything off again and fails the job.
- [x] D5. `suspend()` (queue drained or timed out, powered down) / `resume()`; `start()` failing at each step (domain, either clock, the
      reset timeout, a missing device, PROT, every allocation) with nothing left on, attached or allocated; `stop()` with jobs queued.

### Compiler (11, Formats)

- [x] K1. Feature-map descriptors NHWC and NHCWB16 (9.3), strides and sizes, alignment rules of 9.2 (`EthosUFeatureMap`: packed maps,
      TILE2X2 addresses, `map_end`, `check_map` with the NHWC-tiles rule of U55/U65 and the 32/40-bit limits on bases, strides and the end).
- [x] K2. Scale arithmetic on integers (Formats 5.1-5.4): quantised multipliers, average pooling (exact, 256-bit limbs: no `__int128`
      division in the kernel), copy, elementwise ADD/SUB (U65 advanced, U85 simplified, identity), MUL, every rounding mode, no floating
      point (`EthosUScale`).
- [x] K3. Block configuration (11.2) and U65/U55 SHRAM layout (11.3, U55.md 2); U85 micro-block choice and buffer fit (`EthosUBlock`).
- [x] K4. Bias/scale records (Formats 1), weight ordering (Formats 2.1 U55/U65, 2.2 U85), MLW compressed weight encoder (Formats 3)
      (`EthosUWeights`).
- [x] K5. Stream emission for elementwise ADD, pooling (copy, average, max), convolution and depthwise (10.5), `BLOCKDEP` (11.6) and
      waits (10.6), STOP (`EthosUStreamBuilder`, `plan_convolution`, `plan_addition` in `EthosUCompiler`). Every emitted stream passes the
      unit's validator in `submit()` and runs on the model with results within one step of `hardware::quantized` on U55, U65 and U85.
- [x] K6. LUT activations (11.5, Formats 6): 8-bit tables for sigmoid, tanh, exp, leaky ReLU and a given 256-value table, entry i for the input
      q_min + i, computed as Formats 6 states in IEEE binary64 done in integers (SoftFloat; `soft_exp` range-reduced by ln 2, degree-16 Taylor),
      half away from zero, clamped (`EthosULut`); the slot addresses (U55/U65 SHRAM - 2048 + 256 n, 47104 on 48 KiB; U85 256 n), eight slots;
      `attach_lut` (ACTIVATION, the clamp to the type range, the block chosen again with the LUT banks free, the DMA to 0x103 from region 0 at a
      16-byte aligned offset); the builder's waits: the operation waits for its load (DMA_WAIT), and on 16 KiB U55s a load waits for an earlier
      operation without a table (its accumulators may lie over the LUT banks, U55.md 2). 16-bit and wide tables are an open gap.

### Upper interface and registration

- [x] U1. `INeuralProcessingUnit` (`EthosUNpu`): kept convolutions (standard, depthwise, average pool, planned and streamed once into their own
      region buffers), `add_quantized` (flat views as a 16-channel map, tail filled with the zero points, a buffer kept and grown), refusals kept
      and computed on the CPU (the fallback's own kept convolution, else `quantized::convolve`), failed jobs computed again on the CPU and the
      hardware path given up after three in a row (a job that never reached the NPU, for want of memory or room in the queue, is computed on the
      CPU and not counted), the matrix, float activation and softmax calls passed to the fallback; thread-safe (a table of
      256 kept convolutions with holder counts, one run of a convolution at a time). Results within one step of `hardware::quantized` on U55, U65, U85.
- [x] U2. Registration (`EthosURegistration.cpp`, `register: hardware::ethos_u::register_ethos_u`): `arm,ethos-u65`, `arm,ethos-u85`,
      `fsl,imx93-npu`, `arm,corstone1000-ethos-u85`; `reg` (at least 0x1000, 0x1400 for a U85 compatible; a U85 found behind a 4 KiB window is
      refused before its PMU is read: `CoreError::ShortWindow`), the first interrupt (none or no interrupt service: polled), clocks and domain
      through `DriverServices::resources` (none: as the firmware left them), `sram` (bound before the first reset, so it is zeroed; a pool that
      cannot be had is reported and the NPU runs without it, as Linux does); status texts (the 1.3 probe line plus "interrupts"/"polled", "clocks
      left to the firmware", "no sram: ..."; "no registers: ...", "no power: <step>: <status>", "no device: <core error>", "out of memory");
      suspend/resume/stop through `EthosUDevice`.

### Models and tests

- [x] T1. Register-level device model `tests/FakeEthosUNpu.hpp` (every register of the generated map with its reset value, reset with
      the "only STATUS during reset" rule, the RESET protection rules and PROT, CMD, STATUS, the PMU registers, a stream parser that
      runs STOP/IRQ, accepts the device's other opcodes without interpreting them, and raises parse and bus errors).
- [x] T2. Model executes DMA, elementwise, pooling, convolution (MLW decode) from the stream alone: `tests/FakeEthosUCompute.hpp`, plugged
      into `FakeEthosUNpu` (`compute`), written from the document separately from the compiler: 9.3 addresses, the MLW decoder of Formats
      3.4 as written there, the weight-order walks of 2.1/2.2, the records of Formats 1, rounding of 5.4, clamp, 8-bit LUT, 2D/3D DMA (U65
      skips, U85 strides) and the internal (LUT) destination. Unmodelled (counted, writes nothing): broadcast and scalars, upscaling,
      TILE3X1 and chained storage, transpose, sparse and fast weights, 16-bit LUTs, matmul, resize.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 5 registers, Registers.md, U55.md 6, PMU events | `EthosURegisters.hpp` (generated by `generate_registers.py`) | EthosUCoreTest | complete |
| 10.2 commands, Commands.md, U55.md 7 | `EthosUCommands.hpp` (generated) | EthosUCoreTest (tables) | complete |
| 10.2-10.5 encoding, 17 validator and submit checks | `EthosUStream.hpp/.cpp` | EthosUStreamTest | complete (see the open gaps for what is refused) |
| 4, 9 memory, 7.2 step 6 | `EthosUMemory.hpp/.cpp` | EthosUMemoryTest, EthosUDeviceTest | complete (the cache maintenance around jobs is EthosUDevice's) |
| 1.3 identification, 11.8, U55.md 1 | `EthosUIdentity.hpp/.cpp` | EthosUCoreTest | complete |
| 7.2-7.4 reset, 10.1 start, 14 interrupt, 15.2 progress | `EthosUCore.hpp/.cpp` | EthosUCoreTest, EthosUMemoryTest | complete against the register model |
| 5.3, 15.3 PMU | `EthosUPmu.hpp/.cpp` | EthosUCoreTest | complete against the register model |
| 6, 10.1, 14, 15.1-15.3 device: queue, fences, recovery, runtime power, suspend | `EthosUDevice.hpp/.cpp` | EthosUDeviceTest (threads, also under TSan), EthosUDevicePumpTest (no thread) | complete against the board model |
| the register-level model | `tests/FakeEthosUNpu.hpp` | EthosUCoreTest, EthosUDeviceTest | registers, PMU with overflow, STOP/IRQ, 1D DMA; the rest through `compute` |
| 11.2-11.6, Formats 1-5: the compiler | `EthosUScale`, `EthosUFeatureMap`, `EthosUWeights`, `EthosUBlock`, `EthosUCompiler` (.hpp/.cpp) | EthosUCompilerTest | convolution, depthwise, average/max pool, copy, ADD |
| 11.5, Formats 6: LUT activations | `EthosULut.hpp/.cpp`, `attach_lut` in `EthosUCompiler` | EthosULutTest | 8-bit tables; 16-bit and wide tables not built (open gaps) |
| contract 4.6: the system's NPU interface | `EthosUNpu.hpp/.cpp` | EthosUNpuTest (threads) | complete against the board model |
| contract 3.14: registration | `EthosURegistration.cpp` | EthosURegistrationTest | complete against the board model and a FakePlatformBus |
| what the NPU computes | `tests/FakeEthosUCompute.hpp` | EthosUCompilerTest | conv, depthwise, pool, elementwise, 2D/3D and LUT DMA (T2) |
| the board | `tests/FakeEthosUBoard.hpp` | EthosUDeviceTest | the model powered by `FakeResourceControl` (domain on = hard reset, registers answer only with domain and both clocks on), line 178, SRAM window, cache-maintenance recorder |
| the SRAM window | `tests/FakeEthosUSram.hpp` | EthosUMemoryTest | complete |
| the CPU's unit behind EthosUNpu | `tests/FakeEthosUCpuUnit.hpp` | EthosUNpuTest, EthosURegistrationTest | counts what is passed on |

## Never run on hardware

Nothing has run on an i.MX93, a Corstone-1000/A320 or an RZ/G3E. No QEMU machine models an Ethos-U, and the AArch64 image is built,
not booted, in this workflow. The unit is built only into the AArch64 kernel (`arch: aarch64`), which has no `SystemNeuralProcessingUnit`: there the
NPU is reachable only through `DriverHost::neural_processing_unit()` once the unit is listed in `src/Hardware/Driver/Units.list` (the integrator's
`scripts/driver-unit-integrate.sh`). No caller in `src/Ai` runs convolutions on an NPU yet (contract 4.6).

## Open gaps

| Gap | Cause |
|---|---|
| 16-bit piecewise-linear LUTs (U65 2 KiB, U85 s16 modes) and the wide U85 tables (s8 -> s16 / s32, softmax) not built (`LutError::Unsupported`, `attach_lut` refuses a 16-bit OFM) | Formats 6.1, 19: the rounding of the interpolation is not documented; the model does not model them either, so nothing could check them |
| LUT entries computed in binary64 | decision: Mesa's arithmetic precision is not stated (Formats 6 gives the formula); an entry can differ from another implementation's only where the exact value lies within about 1e-15 of a rounding tie |
| Nothing above the compiler uses the LUTs yet | the system interface has no fused activation for quantized operations (`NpuConvolution` has none; `activate()` takes floats); integration request R1 |
| No U55 compatible bound | 1.2: the binding has none and no tree describes a U55; one is found only under a U65 or U85 compatible (the product always comes from ID/CONFIG) |
| The SRAM pool is bound with the product the compatible names | it must be bound before the first reset (7.2 step 6) and the registers cannot be read before power; the product only decides the reach check, which is 40 bits for both U65 and U85 |
| `add_quantized` of more than 2^30 elements runs on the CPU | the map has at most 65536 rows of 1024 x 16 elements (10.4); splitting into several operations was not needed by any caller |
| A failed hardware run is computed again on the CPU; three in a row give the hardware path up for good | decision (the reference unit's): a device that keeps failing is not retried until the unit is restarted |
| U85 weight order: the IFM block depth is not a register; taken as 16 (part-kernel), 32 (OFM micro-block 16 deep on 128/256 MACs) or 64, and 2 blocks in RAM | Formats 2.2 leaves it to "the block configuration"; the rule was resolved from Mesa (a fact, not code). Needs a hardware test |
| U85 weight order: the first OFM block walks the IFM blocks forwards from 0, the next backwards from the last block start | Formats 2.2 gives `ifm_dir = +ibd` and a flip at every block without saying where the walk starts; resolved from Vela's weight encoder (fact only) |
| MLW `PALSIZE`: 0 = no palette, n > 0 = n + 1 entries; the encoder uses palettes of 2, 4, 8, 16 or 32 only | Formats 3.3 ("palette size - 1, or 0 for no palette") cannot code a palette of 1; read as stated |
| U55/U65 ADD in advanced mode: the operand OPA_SCALE does not apply to is taken as (x - zp) << 19 | Formats 5.3 gives only the scales; the shift is what makes its OFM formula exact. Model and compiler agree with `hardware::quantized` within one step; needs a hardware test |
| U65 identity ADD uses `scale_mode` 0 with 16-bit multipliers 1, OFM multiplier 1 | Formats 5.3 identity text; hardware test pending |
| Padding reads as the IFM zero point for every operation, max pooling included | 10.4 says padding uses the zero point; whether max pooling pads with the type minimum instead is not documented. The planners never max-pool padded inputs |
| U85 configurations with more than one weight decoder (512 MACs and up) refused by the block chooser | Formats 2.2 describes one stream; the split over several decoders is not documented |
| U65-512 driven as one core (`PARALLEL_MODE` 0) | 10.5; the dual-core split of an operation is not documented |
| Output rounding: U85 symmetric (3), U55/U65 natural (2) | `hardware::quantized` rounds half away from zero; the U55/U65 have no symmetric mode, so ties of negative values may differ by one step (within the tolerance) |
| Convolution limits of the U55 TRM (kernel x*y <= 4096, y <= 64, pads 0-31 before / 0-32 after, sum of absolute weights <= 127 * 65536) applied on every device; average pools with padding above 3/4 or kernels above 8x8 run as a depthwise convolution with constant weights | U55.md 3; the U65/U85 limits are not documented separately |
| The bottom/right padding is cut to what the last window needs | the NPU has no IFM width or height register (10.4): it ends the input where the last window ends minus the padding; a description whose input has unused columns would otherwise read real data as padding |
| BLOCKDEP and KERNEL_WAIT/DMA_WAIT computed from address ranges of whole maps (11.6, 10.6), waits clamped to the field maxima | decision: conservative where the document's per-block rules need the hardware's block order (depth, then width, then height, as 11.6 states) |
| The stream is copied into a device buffer at submit and validated there; the caller's bytes are never run | decision (17: Linux copies too); costs one copy per job |
| 15.2 step 3 "log the offset and the command word": kept in `EthosUStatistics::hang_offset`/`hang_word` (and the job's fence failed), not printed | decision: the unit writes no kernel log of its own; the status text and the statistics are what an integrator reads |
| A caller's wait in `EthosUNpu` gives up after 9 x 5 s; the job's buffers stay the kept convolution's until it is dropped | the device's own 500 ms timeout (extended only while `QREAD` moves, and a stream without `NPU_OP_BRANCH` is finite) ends every job long before; the bound is a backstop |
| A failed job is reset at once instead of being given the progress test (Linux, 16) | decision (Arm's drivers): an NPU with an error bit set does not finish the stream |
| Without a resource control, or with every resource Unsupported, the NPU is never powered down at run time (no autosuspend); `clocks_assumed()` is true | nothing could be switched off; the firmware's clocks are taken to be on (contract 3.4) |
| PMU counts collected before every reset and power-down, so a set keeps counting across them; `count_events()` may start a set while a job runs (its counts then begin mid-job) | decision, beyond Linux (which loses them, 15.2/16, and switches sets only between jobs) |
| The bus error on a DMA is modelled with `faulting_channel` 0 | the document gives no DMA channel number for `faulting_channel`; the driver does not depend on it |
| U85 `NPU_OP_CONV 1` (matmul, weights from IFM2) refused by the validator | 17: the IFM2 shape of a matmul is not documented (Linux sizes it from the IFM and OFM depths only); it cannot be bounded |
| U85 indexed DMA (`idx_mode`) refused | 10.4: each row's place comes from an index list in memory; 19: what an index above `DMA0_IDX_MAX` does is not documented |
| U85 OFM transpose and reverse refused | 10.4 says only that the write is "redirected"; the address of each element is not given, so the write cannot be bounded |
| An internal DMA source refused | 10.4: the source "must be external" on U65; Vela uses internal memory only as a destination; nothing describes an internal source |
| U85 DMA strides bounded under both readings | 10.4 calls them strides between rows, Linux's bound (17) treats them as skips after a row (the U65 meaning); the bound covers both, so a buffer may need to be larger than one reading requires |
| U85 TILE3X1 bounded with the Linux reading of `HEIGHT1_M1` | 9.3, 19: the only source; needs a hardware test |
| Upscaled IFMs bounded as if not upscaled | 10.4: the IFM is half as large with upscaling; the bound is the larger, never too small |
| Every weight stream the device reads is bounded (Linux bounds only stream 0) and an operation needing an unset parameter is refused (Linux counts most unset fields as all-ones) | decision: stricter than the reference, never weaker |
| PMU overflow interrupts enabled (`PMINTSET`); Linux leaves them off | decision (P3): a wrap is folded before a counter can wrap twice; the events between the read of a counter and its reset are lost, as in Linux |
| Region memory layout on U65: the Linux layout (7.2, regions other than 2 on configuration 2, port M1) is used although the U65 TRM 3.3.3 wants writes on M0 | the document records the conflict (16, 19); the Linux layout is the only one that has run on an i.MX93 (Mesa CI). Needs a hardware test |
| Reset into privileged, non-secure (`RESET` = 3, Arm's Linux driver) rather than Linux mainline's user level | decision; the document leaves the choice to the SoC's bus firewall (19) |
| A `PROT` mismatch after reset fails the device (Arm's drivers) instead of warning (Linux) | decision: an NPU left secure issues secure transactions whose fate depends on the SoC (16) |
| `ID.product_major` and `ID.arch_major` must agree with `CONFIG.product` | decision from the documented values (1.3); a part reporting other numbers is refused rather than guessed at |

## Integration requests

### R1: a fused activation on the quantized NPU operations (optional)
- File: src/Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp (`NpuConvolution`), src/Hardware/NeuralProcessingUnit/QuantizedOps.hpp/.cpp
  (`hardware::quantized::convolve`), the CPU unit (`SoftwareNeuralProcessingUnit`).
- Change: add `enum class NpuActivation : uint8_t { None, Relu, Relu6, Sigmoid, Tanh, LeakyRelu };` and to `NpuConvolution` the fields
  `NpuActivation activation = NpuActivation::None;`, `uint32_t activation_alpha_bits = 0;` (leaky ReLU alpha as IEEE single bits) and
  `NpuQuantization activated;` (the quantization of the activated output); apply them in `quantized::convolve` (the reference) and so in the CPU unit.
  Optionally the same three parameters on `add_quantized` through a new virtual `add_quantized_activated(...)` whose default says "cannot".
- Why: the unit's 8-bit LUTs (sigmoid, tanh, exp, leaky ReLU: K6, `attach_lut`) and its activation clamp have no caller through the interface.
- Without it: the unit computes convolutions and additions without an activation, as the interface asks; the LUT path is covered by
  `EthosULutTest` (an addition into sigmoid and a convolution into tanh run through the model on U55, U65, U85).

## How to check

```
scripts/driver-unit-check.sh src/Hardware/NeuralProcessingUnit/Arm/EthosU --clean
scripts/driver-unit-check.sh src/Hardware/NeuralProcessingUnit/Arm/EthosU --test EthosUCoreTest
```

Tests: `EthosUDeviceTest` (real threads: start/stop and its failures at every step and allocation, STOP and DMA jobs byte-exact through the
model, the cache maintenance order, every submit refusal, error bits with the soft reset, the timeout with and without progress, a failing
recovery, NPU_OP_IRQ, polling without a line, autosuspend and the resume reset, unswitchable resources, no resource control, suspend/resume,
stop with jobs, PMU totals across a power cycle, four threads submitting DMA jobs; also built with `-fsanitize=thread`: clean);
`EthosUDevicePumpTest` (the same file without threads, `tests/KernelStubs.cpp`: everything through `poll()`); `EthosUCoreTest` (identification, generated tables, reset sequences and failures, job start, interrupt and judgement of every
error bit, NPU_OP_IRQ, progress test, PMU and its overflow, power-down, the routine raced against `disarm()` on threads, against
`tests/FakeEthosUNpu.hpp`); `EthosUStreamTest` (writer words and refusals, validator bounds worked out by hand on U55/U65/U85, the reject
list, DMA, every truncated prefix and bit flip, submit checks; single-threaded with `KernelStubs.cpp`); `EthosUMemoryTest` (region
buffers, the SRAM pool and window, the zeroing after every reset).

`EthosUCompilerTest` (K1-K5, T2): scale values worked out by hand from Formats 5.1-5.3 and 20000 random cases of 5.4 against the model's
rounding; feature-map addresses, tiles and every `check_map` refusal; records byte by byte; the weight order against the model's walk for
every traversal on U55 (also the 32-MAC micro-block), U65 and U85 (backwards IFM walk, stride phases, depthwise padding); MLW round trips
(single value, zeros, every value, ternary, sparse, palettes, several slices, empty) through the model's decoder, every third truncated
prefix and every fifth bit flip of a stream decoded without a sanitizer report; block choices and SHRAM layouts on all three devices;
eleven convolution, depthwise and average-pool cases and three additions compiled, validated, run on the board and compared with
`hardware::quantized` (at most one step) on U55, U65, U85; max pool and copy by hand; a three-operation stream (BLOCKDEP from 11.6,
KERNEL_WAIT for an overwrite); 2D/3D DMA and a LUT load; the planner and builder refusals. A mutation of the bias by 3000 fails 29 checks.

`EthosUNpuTest` (U1, real threads): six kept convolutions on each of U55, U65, U85 run twice through the board and the model (the caller's weights
overwritten after keep) and four sizes of addition (1 to 40000 elements, growing and shrinking), all within one step of `hardware::quantized`; refusals
(stride 4, a scale no shift holds) exact on the CPU, with and without a fallback and with one that will not keep; every passed-on call; bus errors
computed again and the hardware path given up after three in a row (an addition counts), nothing submitted after; a stopped device; bad arguments; a
full table of 256; five threads keeping, running, adding and dropping. Copying the output from one byte off fails 66 checks.
`EthosURegistrationTest` (U2): the i.MX93 and Corstone-1000 nodes through a `DriverHost` (status texts, the SRAM zeroed, the NPU offered and
computing, suspend/resume, stop with everything off and detached), a generic-only node; every start failure (no reg, a short reg, a U85 behind a U65
compatible with a 4 KiB window and no access past it, no window, the domain, a clock, no answer, through a host, a disabled node, the factory's
refusals) with nothing left on; the SRAM problems that are not fatal; no resource control; no interrupt service (polled).
`EthosULutTest` (K6): `soft_exp` against libm (20000 values, relative error at most 1e-15, the special values); eleven tables of every function,
signed and unsigned, equal entry for entry to the formula evaluated with the host's doubles, three worked out by hand, the given table, every refusal;
the slot addresses of U55-32, U55-256, U65, U85; `attach_lut` and its refusals on four configurations; the waits (U55-32 KERNEL_WAIT before a
load, DMA_WAIT before the user); an addition into sigmoid and a convolution into tanh in one stream, two slots, on U55, U65, U85 through the model.
A Taylor series cut to six terms fails the exp and table checks.

Review: `EthosULutTest` also checks U55.md 2 rule 3 (an operation without a LUT after one with a LUT waits for it on U55-32; not on U65).
`EthosUNpuTest` also runs memory out at every allocation index of `keep_convolution`, of a run's submit and of `add_quantized`: the answer is still
right (the CPU's where the NPU could not), nothing stays allocated, and none of it counts as a hardware failure (the review found that three such
failures gave the hardware path up for good; fixed with `EthosUNpu::RunResult`).

Last check (review, `--clean`): `compile aarch64: ok (14 sources, 0 warnings)`, all nine tests passed, `driver-unit-check: EthosU passed`.
TSan (review): `EthosUCoreTest`, `EthosUDeviceTest`, `EthosUNpuTest`, `EthosURegistrationTest` built with `-fsanitize=thread` from
`driver_units.py test-command` (output in `build/hosttmp/EthosU/tsan/`): all passed, no report.

Pass 5: `compile aarch64: ok (14 sources, 0 warnings)`, all nine tests passed (`EthosUCoreTest`, `EthosUStreamTest`, `EthosUMemoryTest`,
`EthosUDeviceTest`, `EthosUDevicePumpTest`, `EthosUCompilerTest`, `EthosUNpuTest`, `EthosURegistrationTest`, `EthosULutTest`), `driver-unit-check: EthosU passed`.
Pass 4 (`--clean`): `compile aarch64: ok (11 sources, 0 warnings)`, all six tests passed (`EthosUCoreTest`, `EthosUStreamTest`,
`EthosUMemoryTest`, `EthosUDeviceTest`, `EthosUDevicePumpTest`, `EthosUCompilerTest`), `driver-unit-check: EthosU passed`. Earlier (pass 3, `--clean`): `compile aarch64: ok (6 sources, 0 warnings)`, `test EthosUCoreTest: passed`, `test EthosUStreamTest: passed`,
`test EthosUMemoryTest: passed`, `test EthosUDeviceTest: passed`, `test EthosUDevicePumpTest: passed`, `driver-unit-check: EthosU passed`.
TSan: `EthosUDeviceTest` built by hand with `-fsanitize=thread` (sources from `driver_units.py test-command`, output in
`build/hosttmp/EthosU/tsan/`): all passed, no report.

`EthosUCore::reset()` now waits for a `reset_status` left by a power-on (7.3 step 1: the NPU clears its RAMs) before it writes `CMD` and
`RESET`; the device test's power cycles found that the earlier version wrote during that window.

On a board, look first at the driver's status text (the boot log's `Driver unit:` line): `running: Ethos-U65 arch v1.0.6, rev r0p0, cmd stream ver0,
256 MACs, 96 KB SRAM, 4 PMU cntrs, interrupts` on an i.MX93 (the 1.3 probe line). A failure names its step: `no registers: ...`, `no power: <step>:
<status>`, `no device: <core error>` (for example `reset did not complete` or `PROT does not show the requested levels after reset`).
