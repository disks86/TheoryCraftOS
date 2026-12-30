# Intel Gen12 Xe-LP (Tiger Lake, Rocket Lake, DG1, Alder Lake, Raptor Lake): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP` (manifest `Driver.unit`, name `IntelXeLp`, namespace
`hardware::intel_xelp`) is the wave 2 family unit for graphics IP 12.0 and 12.10. It is written from
[docs/Hardware/Intel/Gen12XeLP.md](../../Intel/Gen12XeLP.md) and its companions, on top of the wave 1 unit
`Intel/MemoryAndSubmission` (`hardware::intel_mem`: forcewake, uncore, steering, GGTT, PPGTT, PAT, execlists, context images,
interrupts, RC6/RPS, reset, the GT bring-up order), and later `Intel/GuCHuC`, `Intel/DisplaySkylakeAndLater` and `Intel/EuIsa`. What it
adds is what the document has beyond those: the Xe-LP device and stepping tables, fuse decoding, the MOCS tables, the GT, engine and
context workarounds and the whitelist, and (in later passes) the aux table, Gen12 request framing, render state, the platform blocks
(DG1 local memory and HECI2, PXP, OA) and the registration. It is built for the x86-64 and AArch64 kernel images (`arch: x86_64
aarch64`), the architectures of the GuCHuC unit it needs; DG1 is a PCI card that a RISC-V or LoongArch machine could carry, but its
GuC submission needs that unit. It is registered as `intel-xelp` (`register_intel_xelp`, every device ID of 1.1) and offers `probe()`
upward: the instance identifies the part and runs the whole bring-up of 7.1 (DG1 PCODE and local memory, forcewake, fuses, GGTT, PAT,
workarounds, MOCS, every engine in execlist mode, interrupts, the default context images, RC6, RPS) through `IntelXeLpGt` and
`IntelXeLpGtHardware`, with suspend and resume (15.5); step 11 loads the GuC and HuC by section 8's policy through the GuCHuC unit
(`IntelXeLpUc`, item F1 below).
**It has never run on hardware**, and no QEMU machine has an Intel GPU: everything is checked against register models written from the
document.

Implementation pass 6 of 6. Pass 1 wrote this checklist, the table generator (`generate_tables.py`: registers of 5.1 to 5.3 and 14.1,
device IDs, steppings, MOCS tables, aux format codes), identification (A1 to A4), fuse decoding (E1), the MOCS tables (G5), the GT,
engine and context workarounds and the whitelist (N1 to N4), and the GT register model the tests use. Pass 2 added the bus resources
and DG1 local memory (B1, B2), the DG1 PCODE start-up (D3), the Gen12 register commands (D4), the GGTT, PAT, PPGTT and TLB use (G1 to
G3, G8), the aux table (G4, G6, G7), the flush recipes, request framing and indirect-context batch of 10.5 and 10.6 (H3 to H5), the
watchdog counter (K3) and the timestamp frequency (M1). Pass 3 added the forcewake wells of the fused part and the check of the wave 1
range table against 6.1 (D1), steering with the topology (D2), the engine bring-up of 7.3 and the stop of 15.4 (E3), the context set-up,
the generated 10.2 layout with its image check, and the descriptor (H1), submission and the 12-entry CSB on the wave 1 engine (H2), the
scheduling parameters (H6), the interrupt hierarchy with DG1's tile register and GU misc (L1, L2), and RC6 / power gating (M2). Pass 4
added the reset of 15.4 with the fault registers (M4), RPS with the hardware's up/down events (M3), the surface rules and framebuffer
modifiers of 9.7 (G9), L3ALLOC and the URB layout (I2), the pixel-pipe hash tables (I3), the SR-IOV facts (K7) and the remaining quirks of
16.5 (N5), and ran the threaded test under ThreadSanitizer. Pass 5 added the packet, structure and register-field layouts generated
from the three companions (`IntelXeLpPackets.hpp`, accessors in `IntelXeLpFields.hpp`), the context start-up of 11.1 for 3D and compute
(I1), the surface-state and depth/stencil compression fields of 11.4 (I4), the pipeline rules of 11.5 (I5), the blitter packets (K1) and
the i915 facts of 17 (O1). Pass 6 added OA (K6), the DG1 HECI2 interface (K5), the PXP hardware part of 13.3 (K4, without the session
protocol, which needs a MEI client), the GT life-cycle orders of 7.1, 15.4 and 15.5 (`IntelXeLpGt`, items E2, E4, M5 as orders over a
step interface), and the registration with an identifying instance and its probe (P1); the generator now also writes
`IntelXeLpBlocks.hpp` (13.3 to 13.5) and the MI_FORCE_WAKEUP layout.

Wave 2 defect pass 1 (after the review) wrote `IntelXeLpGtHardware` (the steps of `IXeLpGtSteps` on the unit's parts, with the
default-context recording of step 14 through the execlist engine), made the instance build it and run `IntelXeLpGt` (E2, E4, M5), and
added the whole-GPU model `tests/FakeIntelXeLpMachine.hpp` (engines that run a submitted context and post its CSB entries) with
IntelXeLpGtHardwareTest. Still open from the review: F1, I6, J1, K2 and the session part of K4.

Wave 2 defect pass 2 found the unit not compiling (the previous pass was cut off while wiring the GuC in: `record_default_context` had
its new declaration and the old definition, `IntelXeLpUc.cpp` was not in the manifest). It finished step 11 on the hardware steps
(`load_firmware`, `unload_firmware`, `firmware_in_use`, `suspend_firmware`, `resume_firmware`, the golden contexts recorded through the
GuC, the GuC's GT reset), `start_engine_guc` under GuC submission, GuC RC and SLPC in step 15, the firmware source handed from the
instance, and IntelXeLpGtHardwareTest `test_firmware_policy`.

Wave 2 pass 3 found the unit passing its check (25 tests) and added the scan-out hand-over of section 12 (`IntelXeLpScanout`, J1 without
the display device and two-plane media compression: R10, R11).

Wave 2 pass 4 found the unit passing its check (26 tests). It added kernel batches on a running GT (`IntelXeLpGt::run_kernel_batch`
over the new step `IXeLpGtSteps::run_kernel_batch`, `IntelXeLpGtHardware::run_kernel_batch`: a context from the class's default image,
the batch started from the ring as a privileged GGTT batch, waited for as step 14 does, with that wait shared through `submit_and_wait`)
and the PXP arbitration session of 13.3 in this unit (`IntelXeLpPxp`: `XeLpPxpSession` over the unit's `XeLpPxpHardware` and
`emit_pxp_termination`, the GuCHuC unit's API 4.2 message encoders and its `IUcPxpMeiClient` transport, and `XeLpGtPxpEngine` running the
termination batch through the GT), with IntelXeLpPxpTest (K4). The whole-GPU model now keeps each run's ring and the batch it starts.

Wave 2 implementation pass 1 (after review 7) wrote the 3D device (I6): `IntelXeLpGraphicsDevice` (`graphics::IGraphicsDevice`) on the
render queue `IntelXeLpGraphicsQueue` (device memory mapped into the GT's kernel PPGTT, batches run through `IntelXeLpGt::run_kernel_batch`),
the state encoders `IntelXeLp3d` and the EU shader back end, with the render-engine model `tests/FakeIntelXeLp3d.hpp` and
IntelXeLpGraphicsDeviceTest; the instance offers it as `graphics_device()` on x86-64. The generator gained the 3D packets, structures,
enumerations and the surface formats the device uses. K2 and J1 stay open with their causes outside the unit (R9; R10, R11).

## Checklist

Section numbers are those of the hardware document. An item is ticked only when the document's behaviour for it is implemented in
full and covered by a host test (exact register sequences, every timeout, all-ones devices, failure paths). Bring-up order.

### A. Identification (1, 8)

- [x] A1 Device ID table of 1.1 (generated): sub-platform, GT size, the Tiger Lake "UY" IDs; unknown IDs refused.
- [x] A2 Revision to stepping (1.2, generated), with "the next higher listed revision" for revisions not in a table.
- [x] A3 Feature summary of 1.3 per sub-platform: IP version (12.0 / 12.10), possible engines, PPGTT bits (47 on DG1), LLC, local
      memory, MOCS table, L3 configuration kind, URB size, PXP or GSC, SR-IOV (13.6), DSS / L3-bank / thread / URB-entry limits, DMA
      bits, the `intel_mem::Platform` the wave 1 unit is given, the i915 default GuC/HuC policy of section 8.
- [x] A4 Firmware file names of section 8: taken from the GuCHuC unit's table (`intel_uc::uc_firmware_candidates`), checked by a test
      against section 8 for every sub-platform.

### B. Bus resources (4)

- [x] B1 BAR 0 register window (2 MiB integrated, 4 MiB DG1), the GGTT half at 8 MiB (write-combined), GMCH control (config `0x50`) and
      the data-stolen base (config `0xC0`/`0xC4`) through the wave 1 stolen probe.
- [x] B2 DG1 local memory: GSM base (`0x108100`) and DSM base (`0x1080c0`) masked to bits 63:20, LMEM from 1 MiB to the GSM base,
      stolen from DSM to the BAR end rounded down to 1 MiB; refusal of inconsistent values.

### C. Registers (5)

- [x] C1 `generate_tables.py`: `IntelXeLpRegisters.hpp` (sections 5.1, 5.2, 5.3, 14.1) and `IntelXeLpTables.hpp` (1.1, 1.2, 9.4, 9.5).

### D. Access patterns (6)

- [x] D1 Forcewake for Xe-LP through `IntelMemForcewake`/`IntelMemUncore` with the fused engine mask (only present boxes' wells),
      checked against the 6.1 table and the shadowed registers. *Test of checklist 2:* `RING_MODE` of each engine reads back after a
      masked write.
- [x] D2 Steering (6.3) through `IntelMemMcr` with the topology of E1: default selector, L3-bank reads steered to a present bank.
- [x] D3 DG1 PCODE start-up (6.4): busy clear within 10 s, status command `0x7e` until DATA0 bit 0 within the same limit, the 180 s
      retry, "defer" when both fail; the "request until acknowledged" transaction.
- [x] D4 MMIO remap and engine-relative register loads (6.5): LRI/LRM/SRM/LRR with bits 19 and 17 (and LRR's 16/18), the context-restore
      `0x1000` limit.

### E. Initialization (7)

- [x] E1 Fuse decoding (7.2): one slice, DSS mask, EUs per DSS, L3 bank pairs, video boxes against the platform's possible engines, SFC
      access of every box; all-ones (dead) and impossible values refused; pixel-pipe DSS counts for 11.3.
- [x] E2 The bring-up order of 7.1 on `IntelMemGt` with this unit's hooks (GuC/HuC, engines, workarounds, golden contexts), DG1 steps,
      every step failing with nothing left enabled.
      *Pass 6:* the order is `IntelXeLpGt` (the wave 1 `IntelMemGt` runs reset, workarounds and MOCS in another order than 7.1, so the
      unit runs 7.1 itself over `IXeLpGtSteps`): steps 2 to 15 with DG1's PCODE and LMEM, the step 5 reset only when an engine was left
      running (after RC6 and interrupts off), the wells held from step 3 and released at the end, and the undo of every step, tested with
      every step failing (IntelXeLpGtTest). **Remaining:** `XeLpGtHardware`, the implementation of the steps on the unit's parts (the
      functions exist: `read_topology`, `IntelMemGgtt`, `IntelMemPat::program`, `apply_gt_workarounds`, `program_mocs`, `start_engine`,
      `IntelXeLpInterrupts`, `reset_full`, `enable_rc6`, `IntelXeLpRps`), the default-context recording of step 14 (an empty request per
      class through the execlist engine) and the GuC/HuC load of step 11 (F1); then the instance runs the GT.
      *Defect pass 1:* `IntelXeLpGtHardware.hpp/.cpp` implements every step on the unit's parts: forcewake rebuilt for the fused wells
      after step 4 (the hold moved over), the memory probe (DG1 at step 2, integrated parts at step 7), the GGTT on a scratch page,
      PAT, steering and GT workarounds, MOCS (verified), a status page per engine in the GGTT and `start_engine` on the wave 1 execlist
      engine, the interrupts, step 14 (per class, on its first engine: a restore-inhibited image on the kernel's PPGTT, the context
      workarounds of 16.3 in its ring, submitted, waited for on the CSB for the class's preemption timeout, the saved image checked
      against 10.2 and kept as the class's golden image), RC6 and RPS (the ring table skipped on DG1), the full reset and sanitise of
      15.4/15.5, idle wait and wedge. `engines_running()` (step 5) is the gap listed below. `IntelXeLpInstance` builds it, maps both
      halves of BAR 0, turns bus mastering on (INTx masked: the unit polls) and runs `IntelXeLpGt`; a failure gives a status naming
      the step. Tested on the whole-GPU model (IntelXeLpGtHardwareTest: Tiger Lake and DG1 up, a GT left running reset first, DG1
      PCODE deferred, a default context hanging or preempted, every allocation failing in turn, a dead device, recover, suspend and
      resume; IntelXeLpRegistrationTest through `DriverHost`). *Defect pass 2:* step 11 is F1's load; a DG1 through the instance
      without firmware is now deferred at step 11 (IntelXeLpRegistrationTest), DG1 on execlists is tested with `execlists_only`.
- [x] E3 Engine bring-up in execlist mode (7.3 steps 1 to 9), exact write order, ESR non-zero handling.
- [x] E4 Re-initialisation after reset, resume and RC6 context loss (steps 8 to 13).
      *Pass 6:* `IntelXeLpGt::reinitialize` (8 to 13 with the wells held) and `recover` (15.4 full reset, then step 5 of 15.4), tested
      for order and for every step failing. *Defect pass 1:* the steps on the hardware are `IntelXeLpGtHardware` (E2); `recover` after
      a hang tested on the whole-GPU model (GDRST, engines started again, images kept).

### F. Firmware (8)

- [x] F1 GuC and HuC through the GuCHuC unit with the policy of A3: HuC authentication only on ADL-S, GuC submission on DG1, ADL-P/N and
      Raptor Lake, none on TGL/RKL; the two GuC workaround flags (Wa_22012773006, Wa_1607983814).
      *State:* the policy is `XeLpFeatures::guc_policy` (A3) and the GuCHuC unit sets both flags from `uc_platform()` (graphics 12.0/12.10
      for Wa_1607983814, 11.0 to 12.50 for Wa_22012773006). **Remaining:** the load itself (step 11 of `IXeLpGtSteps`) through the GuCHuC
      loader, which needs the GT's hardware steps (E2). *Defect pass 1:* the hardware steps exist; `load_firmware` reports no firmware
      in use and every part runs with execlist submission until this item is done.
      *Defect pass 2:* `IntelXeLpUc` (discovery with the engine workaround and whitelist save/restore lists, the ADS golden sizes,
      `run_once` for a context through GuC submission, the GuC's events) is in the manifest, and step 11 runs it from
      `IntelXeLpGtHardware::load_firmware`: no GuC object on Tiger Lake / Rocket Lake (or with `execlists_only`); on Alder Lake S a missing
      or failing GuC leaves the GT on execlists without the HuC; on DG1, ADL-P/N and Raptor Lake a missing file defers the bring-up
      (NotReady, "no GuC firmware: probe deferred") and a failed load fails step 11 (Invalid). Under GuC submission the golden images
      are recorded inside the load (GuCHuC.md 7.1 step 6.5: `uc_record_golden` starts the class's first engine with `start_engine_guc`,
      runs a restore-inhibited context with the 16.3 workarounds and a breadcrumb store to status-page dword 0x40 through `run_once`,
      checks the saved image against 10.2, keeps it and copies it into the ADS; a reload copies the kept images); step 12 uses
      `start_engine_guc`; step 15 sets only RC_CONTROL bit 18 when the GuC controls RC6 and skips the host's RPS when SLPC runs; the
      GuC's GT reset is the 15.4 full reset unless one was just done; suspend-to-idle suspends and resumes the GuC, S3 unloads and
      loads it. Tested (IntelXeLpGtHardwareTest `test_firmware_policy`): DG1 without a source or without the files (deferred, nothing
      enabled, no memory kept), DG1 with files that are not GuC images (Invalid at step 11), Alder Lake S without and with bad files
      (running on execlists with the host's RC6 and RPS, through a suspend and resume), Tiger Lake reading no file.
      **Remaining:** the paths with a GuC that boots (golden contexts through `run_once`, `start_engine_guc` in step 12, GuC RC and
      SLPC, reload after a reset) are written but run on no model: the whole-GPU model has no GuC (the GuCHuC unit's
      `tests/FakeIntelUcGuc.hpp` models the shim and the boot ROM, not CT and submission on this machine). They need that model joined
      to FakeIntelXeLpMachine.
      *Wave 2 pass 6:* joined. `tests/FakeIntelXeLpGuc.hpp` puts the GuCHuC unit's shim and CT models (and its FakeIntelUcGgtt for the
      GuC's memory, through `XeLpGtHardwareConfig::uc_ggtt`) behind one register space with the machine (the GuC's registers to the
      shim, the rest to the machine, GDRST to both: a full reset resets the GuC and clears the HuC's authentication), and adds the
      GuC's submission side of GuCHuC.md 10.2/10.3 (REGISTER_CONTEXT with its 11 parameters checked, an enable runs the context on the
      machine's engine of that class and logical instance through `FakeIntelXeLpMachine::run_context`, which now carries out the ring's
      MI_STORE_DWORD_IMM breadcrumb, then MODE_DONE; DEREGISTER_CONTEXT_DONE), SLPC's reset event and HUC_AUTH. IntelXeLpGucTest: DG1
      comes up under GuC submission with the GuC and HuC loaded (minimal load, then the full one with the HuC first), one context per
      class run through `run_once` in engine order and deregistered, each image checked against 10.2 and copied byte for byte into the
      ADS at the size of `xelp_golden_size`, every engine started by `start_engine_guc` (status page, no execlist mode), RC6 handed to the
      GuC (RC_CONTROL bit 18) and SLPC in place of the host's RPS; a kernel batch (13.3) through GuC submission from the default image;
      a full reset (15.4) reloads the GuC with the kept images and runs nothing again; suspend-to-idle (soft reset over MMIO, then
      resume) and S3 (unload, load); failures inside the load (a context that never writes its breadcrumb, an enable never confirmed, a
      context the GuC resets instead of running, a deregistration that never completes) fail step 11 with nothing started, no GGTT
      block and no memory kept; without the HuC file, with SLPC not starting (host RPS) and with the HuC not authenticated the GT still
      submits through the GuC; Alder Lake S loads the GuC for the HuC only, records the images on the CSB, keeps execlists and the
      host's RC6 and RPS, and its ADS has no golden image. *Defect found and fixed:* a load that failed after the golden recording had
      started the render engine left it started; `load_firmware` now stops the engines on every failed load.

### G. Memory (9)

- [x] G1 GGTT on Xe-LP: entry bits (present, local memory, address 45:12), no cache bits, scratch page, `GFX_FLSH_CNTL` after updates.
- [x] G2 Private PAT values of 9.2 (wave 1 table) and the cache-level choice (uncached 3, cached 0, display 2; Mesa 0 and 1).
- [x] G3 PPGTT: four levels, 48 bits, 47 on DG1 (Wa_16011227922), PTE bits of 9.3 including local memory, 64 KiB (PDE bit 6) and 2 MiB.
- [x] G4 Aux table encoding: format codes (generated) and bits-per-pixel codes, the L1 entry (tile mode, chroma bit), L3/L2 entry
      layouts.
- [x] G5 MOCS (9.5): the TGL/RKL, ADL/RPL and DG1 tables with the "unused" rule, all 64 global and 32 `LNCFCMOCS` writes, read-back
      verification, the uncached index for `CMD_CCTL`/`BLIT_CCTL`.
- [x] G6 Aux table maintenance: L3 allocated with the address space, L2/L1 on demand from pinned memory, map with 64 KiB steps and
      undo on failure, reference counts per L1 entry, conflicting content refused, unmap clears only bit 0, the generation number rules.
- [x] G7 Aux table in use: base load (2-register LRI per engine, 32 KiB alignment), aux-TLB invalidation sequence (PIPE_CONTROL, LRI,
      MI_SEMAPHORE_WAIT register poll), placement rules.
- [x] G8 TLB invalidation (9.6) with Wa_2207587034 (`0xceec`) and the poll schedule (wave 1 `IntelMemTlb`).
- [x] G9 Surface rules of 9.7: CCS only on Y/Ys, 64 KiB alignment, 512-byte pitch for scan-out, 3D restrictions, depth/stencil
      alignments, framebuffer modifiers 6, 7 and 8 (plane layout, CCS pitch, clear-colour block).

### H. Submission (10)

- [x] H1 Context image initial values and descriptor of 10.2 (wave 1 layouts): restore inhibit for the first image, ring, PDPs,
      indirect context offset `0x0d`, render `R_PWR_CLK_STATE`/`MI_MODE`/`BB_OFFSET`; descriptor fields and context IDs below `0x7ff`.
- [x] H2 ELSQ submission and the 12-entry CSB (10.3, 10.4): promotion/completion rules, all-ones entries with the 10 us poll and the
      MMIO copy (Tiger Lake HSDES 22011248461/22011327657).
- [x] H3 Flush and invalidate recipes of 10.5 for render and the other engines (pre-parser disable, aux-TLB invalidation with bit 17,
      blitter CCS flush, video bit 7).
- [x] H4 Request start and end markers, batch start with arbitration, the preemption busy-wait (status page dwords `0x32`, `0x40`).
- [x] H5 Indirect-context batch (10.6) for render and the other engines, padded to 64 bytes.
- [x] H6 Scheduling parameters (10.7): heartbeat, preemption timeouts (render 7500 ms), stop timeout, timeslice.

### I. Rendering and compute (11)

- [x] I1 Render context start-up sequence (11.1) and the compute variant.
      *Pass 5:* `emit_context_startup` (steps 1 to 12, all or nothing) with its parts `emit_pipeline_select`, `emit_state_base_address`,
      `emit_sample_pattern`, `emit_push_constant_alloc`, and Wa_1508744258's `emit_rhwo_optimization` for resolves.
- [x] I2 `L3ALLOC` configurations and URB allocation (11.2): validated lists, DG1 full-way, chunks, entry limits, SF deref block size.
- [x] I3 Pixel-pipe hash tables (11.3): `3DSTATE_SUBSLICE_HASH_TABLE` and `3DSTATE_3D_MODE` from the DSS counts.
- [x] I4 `RENDER_SURFACE_STATE` aux fields and compression modes (11.4), clear-colour block, fast-clear and resolve restrictions.
      *Pass 5:* `apply_surface_aux` for every usage of 11.4, the depth/HiZ/stencil compression bits, the null stencil that mirrors the
      depth buffer, the post-sync PIPE_CONTROL and Wa_1808121037 after depth/stencil state (`IntelXeLpSurfaceState`); the clear-colour
      block, fast-clear and resolve rules were in `IntelXeLpSurface` (G9, N5).
- [x] I5 Pipeline-state rules of 11.5 (CONSTANT_ALL, new packets, PIPE_CONTROL rules, preemption toggles).
      *Pass 5:* `IntelXeLpPipeline`: the three PIPE_CONTROL workarounds, CONSTANT_ALL, DEPTH_BOUNDS, PRIMITIVE_REPLICATION,
      SO_BUFFER_INDEX_0..3, VF_SGVS_2, vertex buffers with L3 bypass disable, the CS_CHICKEN1 toggles, the protected-session
      PIPE_CONTROLs around MI_SET_APPID, Wa_16011107343's rule. The shader-compiler rules of 11.5 belong to the EuIsa unit.
- [x] I6 The 3D device (`graphics::IGraphicsDevice`) on the EuIsa shader backend: a first triangle without compression, then compressed
      render targets.
      *Wave 2 implementation pass 1:* `IntelXeLpGraphicsDevice` with `IntelXeLpGraphicsQueue` (`XeLpRenderQueue`: zeroed device memory
      mapped write-back into a window of the kernel PPGTT; `XeLpGtBatchRunner` over `IntelXeLpGt::run_kernel_batch`; the aux table's
      blocks mapped through it) and `IntelXeLp3d` (RENDER_SURFACE_STATE for 2D Y-tiled surfaces with the aux fields of 11.4, null
      surfaces, SAMPLER_STATE, SF_CLIP/CC viewports, scissor, BLEND_STATE and PS_BLEND, vertex elements, compare functions; floats as
      bit patterns through `emulation::softfloat`). Each batch is a fresh context: the 11.1 start-up, the 9.6 invalidation with the aux
      TLB, the URB split of 11.2 for an 18-slot VUE, the disabled HS/TE/DS/GS/SO stages; per draw STATE_BASE_ADDRESS and the binding
      table (render target 0, null targets 1 to 7, textures from 8) when the surfaces change, depth/HiZ/stencil with the 11.4 post-sync,
      the push constants through CONSTANT_ALL (11.5), every 3D state packet and 3DPRIMITIVE; full batches run and the next one starts.
      Kernels are compiled for Gen12 (VS and PS SIMD8), linked through 3DSTATE_SBE/SBE_SWIZ, with per-thread scratch when they spill.
      Colour images (B8G8R8A8/R8G8B8A8 UNORM) and D32 depth are Y-tiled; colour attachments are CCS_E (FCV_CCS_E where Wa_1607794140
      applies) compressed where 9.7 allows, 64 KiB aligned, their CCS mapped in the aux table; the CPU's read_pixels/write_pixels run a
      full resolve first (RenderTargetResolveType FULL over a RECTLIST, inside Wa_1508744258's RHWO toggles). Clears are rectangle
      draws of two internal kernels. Tested in IntelXeLpGraphicsDeviceTest on `tests/FakeIntelXeLp3d.hpp` (the real queue, PPGTT, aux
      table and back end; the EU model runs the compiled kernels): a triangle into an uncompressed and into a compressed target (the
      CCS non-zero and the memory unreadable until the resolve, all CCS zero after it), perspective interpolation, depth LEQUAL in both
      orders, back-face culling, source-over blending, push constants, 16-bit indices, the scissor, a texture (surface state, sampler
      state and binding table entry 8 checked; the model's sampler answers the coordinates), refusals, a batch the GPU does not finish,
      batch splitting, and memory running out at every allocation with nothing left behind. **Not offered** (DeviceInfo has no feature
      bits): lines and points, other vertex formats, instancing, more than one vertex buffer or colour target, stencil, MSAA, mipmaps,
      compute, queries; HiZ and fast clears are not used. `present()` is refused (R11). On AArch64 the device is not built: the interface
      header needs floating-point registers the AArch64 kernel is built without (R12), as for the Adreno units.

### J. Display (12)

- [ ] J1 CCS-modifier framebuffers handed to the DisplaySkylakeAndLater unit (planes, MOCS 61, PAT 2/1).
      *Wave 2 pass 3:* `IntelXeLpScanout`: `scanout_caching` (MOCS 61, DG1's displayable index 5; PAT 2 for the kernel's mappings, 1 for
      Mesa's), `scanout_modifier` (Intel modifiers 6, 7, 8 to the display's Gen12 CCS modifiers), `scanout_format` (every display pixel
      format to this unit's layout kind), and `scanout_plane_state`, which checks a framebuffer against 9.7 (`check_framebuffer`), a
      64 KiB-aligned GGTT address with every plane below 4 GiB, a CCS plane a whole number of pages after its main plane (AUX_DIST bits
      31:12), and for modifier 8 the 32-byte clear-colour block, then fills the display unit's `PlaneState` (surface, pitch, the CCS as
      the separate AUX distance with no aux table, the converted clear colour for PLANE_CC_VAL). Tested in IntelXeLpScanoutTest with the
      display unit's own `check_plane` and `plane_regs` (PLANE_CTL decompression, AUX_DIST, CC_VAL), every refusal, truncated and
      bit-flipped clear-colour blocks. **Remaining:** two-plane YUV with modifier 7 is refused (Unsupported) until the display's plane
      state can carry the Y plane's CCS distance (R10); and the instance builds no `IntelDisplaySklDisplayDevice` to hand the planes to,
      because the display unit is built for x86-64 only while this unit is x86-64 and AArch64, so it cannot be listed under `needs`
      (contract section 5: a needed unit must be built for the same architectures) (R11).

### K. Video and other engines (13)

- [x] K1 Blitter: `XY_BLOCK_COPY_BLT`, `XY_FAST_COLOR_BLT` encoders and their 12.0 limits; `BLIT_CCTL` MOCS.
      *Pass 5:* `IntelXeLpBlitter`; the pitch unit is an open gap (below).
- [ ] K2 Video boxes: `MI_FORCE_WAKEUP` well requests, the AV1 dummy tile (Wa_1508208842), Rocket Lake's single box; the VideoCodec reuse.
      *Pass 6:* the MI_FORCE_WAKEUP layout is generated (`pkt::mi_force_wakeup`). *Review:* `emit_force_wakeup` and
      `emit_decode_force_wakeup` in `IntelXeLpCommands` (MFX well for AVC, MPEG-2, VC-1, JPEG, VP8; HEVC well for HEVC, VP9; only the
      requested well's mask bit; video decode engines only), tested in IntelXeLpCommandsTest. Rocket Lake's single box is A3 (1.3
      engines). *Pass 2 (wave 2):* the AV1 dummy tile is an open gap (the document gives none of its contents, "AV1 dummy tile"
      below) and the use in the decode sessions is request R9. **Remaining:** nothing in this unit until the document has the dummy
      tile's facts; the item stays unticked because the workaround is not applied.
- [x] K3 Watchdog counter (13.2): the stop/threshold/start/stop emission per engine base and the media thresholds.
- [x] K4 PXP (13.3): KCR registers, session start (arbitration session `0xf`), the termination batch, the interrupt events; the MEI
      transport is an open question.
      *Pass 6:* `IntelXeLpSecurity`: the KCR registers (generated, checked against the GuCHuC unit's), KCR_INIT, the 250 ms session
      waits, KCR_GLOBAL_TERMINATE, the termination batch exactly as 13.3's table, the crypto interrupt bank and its three events
      (IntelXeLpSecurityTest). *Wave 2 pass 4:* the session itself is this unit's `XeLpPxpSession` (`IntelXeLpPxp`), with 13.3's values
      rather than the GuCHuC unit's `UcPxp` (which waits 250 us and builds another batch, see the gap "PXP session protocol"): start
      (KCR_INIT bit 14, "initialise session" 0x1e with protection mode 2 and session 0xf, KCR_SIP bit 15 within 250 ms), the
      termination (13.3's batch on VCS0 through `IntelXeLpGt::run_kernel_batch`, bit 15 clear within 250 ms, KCR_GLOBAL_TERMINATE,
      "invalidate stream key" with its one-dword reply, the reset-complete event), events 1 and 2 (inactive at once in the interrupt
      routine, the key instance moved, the termination on the worker or the next start), every firmware status of 13.3 (KF1 problems
      disable PXP for good), suspend and resume. Tested in IntelXeLpPxpTest: message bytes, every start and termination failure, replies
      cut at every length and with every header bit flipped, a two-thread case, and the termination batch run on the whole-GPU model
      (VCS0, from the default image, privileged GGTT batch, the batch exactly 13.3's; a hang stops the engine and asks for the reset of
      15.4). Open gap (not in this unit): the transport. No driver in this OS provides the MEI "PXP" client (`IUcPxpMeiClient`), and the
      driver bind context offers none, so the instance builds no session (R8); `XeLpPxpSession` is ready for one.
- [x] K5 DG1 GSC HECI2 (13.4): interface registers, host reset and ready handshake, interrupt forwarding.
      *Pass 6:* `XeLpGscHeci` and `heci2_device` in `IntelXeLpSecurity`; the registers generated into `IntelXeLpBlocks.hpp`.
- [x] K6 OA (13.5): enable and disable sequences, buffer programming order, report decoding, the metric-set register allow list.
      *Pass 6:* `IntelXeLpOa` (registers and the allow list generated from 13.5), IntelXeLpOaTest with truncated and bit-flipped reports.
- [x] K7 SR-IOV capability and `VF_CAP_REG` (13.6).

### L. Interrupts (14)

- [x] L1 Disable and enable sequences of 14.2 (execlist and GuC variants), DG1 master tile register, GU misc.
- [x] L2 The handler: master disable/read, banks, selector/identity handshake with its 100 us poll, dispatch, write-back.

### M. Power, clocks, reset (15)

- [x] M1 Timestamp frequency (15.1): crystal and divide-logic paths.
- [x] M2 RC6 and power gating values of 15.2 (DG1 without video gates), disable.
- [x] M3 RPS (15.3): limits from `0x145998`/`0x145ef0`, RPe through pcode `0x1a`, the ring table, interval units, power-mode
      transitions, interrupt limits and `PMINTRMSK`.
      *Pass 4:* the wave 1 `IntelMemRps` emulates gen 12 with a sampling timer; 15.3 describes the hardware events for these parts, so
      the unit's `IntelXeLpRps` programs them itself and uses the wave 1 class only for the limits and the ring table (R7).
- [x] M4 Reset (15.4): engine stop with Wa_22011802037, engine reset with the SFC locks and Wa_14010733141, GDRST twice, full reset with
      retries, fault registers.
      *Wave 2 review 7:* Wa_14010733141 now adds the SFC bit only when the paired enhancement box still holds the SFC
      (`base + 0x2014` bit 0) after the acknowledgement, as 15.4 says ("if that box holds it"); tested both ways in IntelXeLpResetTest.
      *Pass 4:* engine reset steps 1 to 4, the full reset with its 3 attempts and the 3 retries after a hang (10, 20, 30 ms), the
      escalation, and the fault registers are in `IntelXeLpReset`; step 5 (re-initialisation) is E4. The wave 1 `IntelMemReset` differs
      from 15.4 in its waits and order (R6), so the unit does not call it.
- [x] M5 Suspend and resume (15.5) in the document's order, DG1 local memory not preserved.
      *Pass 6:* `IntelXeLpGt::suspend`/`resume` in the order of 15.5 (idle within 0.5 s or wedged, DG1 local memory saved first, the GuC
      suspended, RPS then RC6 off, sanitise; resume: sanitise, RC6 off, GGTT from the record, PAT, workarounds, PPGTT, GuC/HuC, MOCS,
      RPS, engines, interrupts, RC6, the GuC resumed; suspend-to-idle keeps the state), tested. *Defect pass 1:* on the hardware steps
      (E2), Tiger Lake and DG1 suspended and resumed on the whole-GPU model and through the instance. Every object the GT places is in
      system memory, so DG1's local-memory save has nothing of the driver's to evict.

### N. Quirks and workarounds (16)

- [x] N1 GT workarounds of 16.1, applied by read-modify-write (steered ones through `IntelMemMcr`) and verified, Wa_14015795083 not
      verified.
- [x] N2 Engine workarounds of 16.2 per engine, merged per register, applied and verified.
- [x] N3 Context workarounds of 16.3 as commands for the default-image request: masked ones in one `MI_LOAD_REGISTER_IMM`, the
      read-modify-write ones (`BLIT_CCTL`, `WM_CHICKEN2`) through `MI_MATH`, `FF_MODE2` as a plain write, GPRs cleared afterwards.
- [x] N4 Whitelist of 16.4: the 12 `FORCE_TO_NONPRIV` slots per engine, unused slots `NOPID`, read back.
- [x] N5 Other quirks of 16.5 not covered by another item (Wa_1607794140 FCV choice, Wa_18012660806, DG1 rules, Wa_1407528679 note).
      *Pass 4:* FCV in `color_ccs_usage`, the GS limit in `urb_layout`, no CCS where atomics may run (`ccs_allowed`), Wa_14013111325 in
      `resolve_before_sampling`; DG1's rules are in D3, B2, M2, A3/M3 (no ring table) and G5; ADL-N's GuC image in A4; Wa_1508744258 is
      step 7 of I1; Wa_1407528679 is a shader-compiler rule of the ExecutionUnitIsa unit (not this unit's code).

### O. Kernel-to-user (17)

- [x] O1 `I915DeviceFacts` for the wave 1 i915/xe interfaces: topology (one slice, DSS as subslices, EUs from fuses), engines,
      regions (DG1), MOCS ABI.
      *Pass 5:* `make_xelp_i915_facts`; the MOCS indices user space uses are `mocs_usage` (G5), frozen by the generated table.

### P. Unit

- [x] P1 `IntelXeLpRegistration.cpp`: PCI matches from the generated table, the instance (`start`, `stop`, `suspend`, `resume`,
      `status`), `probe()`, and the upper interfaces as far as they are implemented.
      *Pass 6:* `IntelXeLpInstance` (7.1 steps 1 to 4 and the memory probe, then `probe()`; the command register given back on stop and on
      every failure) and `IntelXeLpRegistration.cpp`, tested through `DriverHost` (IntelXeLpRegistrationTest). The GT bring-up is E2's.
      *Defect pass 1:* the instance runs the GT (E2) and suspends and resumes it.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 5.1 to 5.3, 14.1 register offsets; 1.1, 1.2, 9.4, 9.5 tables | `generate_tables.py`, `IntelXeLpRegisters.hpp`, `IntelXeLpTables.hpp` (generated) | IntelXeLpPlatformTest (table checks) | generated |
| 1 identification, 1.3 features, 8 firmware names | `IntelXeLpPlatform.hpp/.cpp` | IntelXeLpPlatformTest | complete |
| 7.2 fuse decoding, 11.3 pipe counts | `IntelXeLpTopology.hpp/.cpp` | IntelXeLpTopologyTest | complete against the GT model |
| 9.5 MOCS | `IntelXeLpMocs.hpp/.cpp` | IntelXeLpMocsTest | complete against the GT model |
| 16.1 to 16.4 workarounds and whitelist | `IntelXeLpWorkarounds.hpp/.cpp` | IntelXeLpWorkaroundsTest | complete against the GT model |
| GT register model (wells, masked and steered registers, fuses, power domains) | `tests/FakeIntelXeLpGt.hpp` | (used by the tests above) | assumptions listed in its header |
| 4 bus resources, 4.x DG1 local memory, 9.1 to 9.3 GGTT/PAT/PPGTT, 9.6 TLB, 15.1 timestamp | `IntelXeLpMemory.hpp/.cpp` | IntelXeLpMemoryTest | complete against the register and GTT models |
| 6.4 DG1 PCODE start-up | `IntelXeLpPcode.hpp/.cpp` | IntelXeLpPcodeTest | complete against the mailbox model |
| 6.5 register commands, 9.4 aux base/invalidation, 10.5 recipes and request framing, 10.6 indirect-context batch, 13.2 watchdog | `IntelXeLpCommands.hpp/.cpp` | IntelXeLpCommandsTest | exact dwords from the document |
| 9.4 aux table encoding, maintenance, placement | `IntelXeLpAuxTable.hpp/.cpp` | IntelXeLpAuxTableTest | complete; walked from table memory as the hardware does |
| 6.1 wells, 6.3 steering, 7.3 engine bring-up, 15.4 engine stop, 10.2 context set-up / image check / descriptor, 10.3-10.4 submission, 10.7 | `IntelXeLpEngine.hpp/.cpp`, `IntelXeLpContextState.hpp` (generated from 10.2) | IntelXeLpEngineTest | complete against the GT model; CSB MMIO fallback offsets: R3 |
| 14 interrupts | `IntelXeLpInterrupts.hpp/.cpp` (on wave 1 `IntelMemInterrupts`) | IntelXeLpInterruptsTest (own model of the 14.1 registers and the identity handshake) | complete against the model |
| 15.2 RC6 and power gating | `IntelXeLpPower.hpp/.cpp` (on wave 1 `IntelMemRc6`) | IntelXeLpPowerTest | complete against the GT model; GuC max idle written by the unit (R5) |
| 15.4 reset, 5.3 fault registers | `IntelXeLpReset.hpp/.cpp` (on the unit's `stop_engine`) | IntelXeLpResetTest | complete against the GT model (RESET_CTL, SFC locks, GDRST models) |
| 15.3 RPS | `IntelXeLpRps.hpp/.cpp` (limits and ring table from wave 1 `IntelMemRps`) | IntelXeLpRpsTest (with a PCODE mailbox; one threaded case, run once under TSan) | complete against the GT model |
| 11.2 L3ALLOC and URB, 11.3 pixel hashing | `IntelXeLpRender.hpp/.cpp` | IntelXeLpRenderTest | exact dwords worked out by hand |
| 9.7 surface rules, framebuffer modifiers 6/7/8, clear-colour block; 16.5 FCV, atomics, Wa_14013111325 | `IntelXeLpSurface.hpp/.cpp` | IntelXeLpSurfaceTest (truncated and bit-flipped clear-colour blocks) | complete |
| 12 scan-out caching and the plane state handed to the display | `IntelXeLpScanout.hpp/.cpp` (display unit's `PlaneState`, header only) | IntelXeLpScanoutTest (with the display unit's plane code) | complete for single-plane formats; two-plane MC (R10) and the display device (R11) open |
| 13.6 SR-IOV facts | `IntelXeLpVirtualization.hpp/.cpp` | IntelXeLpVirtualizationTest | complete; provisioning is the GuCHuC unit's |
| Companion layouts of the packets, structures and registers the unit encodes | `generate_tables.py`, `IntelXeLpPackets.hpp` (generated), `IntelXeLpFields.hpp` | IntelXeLpPipelineTest (`test_fields`, `test_generated_layouts`) | generated |
| 11.1 context start-up, 11.5 pipeline rules | `IntelXeLpPipeline.hpp/.cpp` | IntelXeLpPipelineTest | exact dwords worked out by hand |
| 11.4 surface-state and depth/stencil compression fields | `IntelXeLpSurfaceState.hpp/.cpp` | IntelXeLpSurfaceStateTest | complete |
| 13.1 blitter packets, BLIT_CCTL | `IntelXeLpBlitter.hpp/.cpp` | IntelXeLpBlitterTest | complete; pitch unit from the reference (gap) |
| 17 i915 facts | `IntelXeLpI915.hpp/.cpp` (on wave 1 `make_i915_facts`) | IntelXeLpI915Test (through `i915_getparam_value`) | complete |
| 13.5 OA | `IntelXeLpOa.hpp/.cpp`, `IntelXeLpBlocks.hpp` (generated) | IntelXeLpOaTest (truncated and bit-flipped reports) | complete against the OA register model |
| 13.3 PXP hardware part, 13.4 DG1 HECI2 | `IntelXeLpSecurity.hpp/.cpp`, `IntelXeLpBlocks.hpp` (generated) | IntelXeLpSecurityTest | complete against their models |
| 13.3 PXP arbitration session; kernel batches on a running GT | `IntelXeLpPxp.hpp/.cpp`; `IntelXeLpGt::run_kernel_batch`, `IntelXeLpGtHardware::run_kernel_batch` | IntelXeLpPxpTest (KCR and MEI models, the whole-GPU model), IntelXeLpGtTest `test_kernel_batch` | complete against the models; no MEI PXP client in the OS (R8); kernel batches under GuC submission in IntelXeLpGucTest |
| 7.1, 15.4 step 5, 15.5 orders | `IntelXeLpGt.hpp/.cpp` (over `IXeLpGtSteps`) | IntelXeLpGtTest (recording steps, every step failing) | complete |
| 7.1 steps on the hardware, 7.1 step 14 default contexts | `IntelXeLpGtHardware.hpp/.cpp` | IntelXeLpGtHardwareTest (whole-GPU model `tests/FakeIntelXeLpMachine.hpp`) | complete against the model; the GuC paths in IntelXeLpGucTest |
| 8 GuC and HuC, 7.1 step 11 | `IntelXeLpUc.hpp/.cpp` (on GuCHuC `UcGuc`, `UcSubmission`) | IntelXeLpGtHardwareTest `test_firmware_policy`; IntelXeLpGucTest (whole-GPU model with the GuC joined, `tests/FakeIntelXeLpGuc.hpp`) | complete against the models |
| 11 the 3D device: render queue, state encoders, draws, compression and resolves | `IntelXeLpGraphicsQueue.hpp/.cpp`, `IntelXeLp3d.hpp/.cpp`, `IntelXeLpGraphicsDevice.hpp/.cpp` | IntelXeLpGraphicsDeviceTest (render-engine model `tests/FakeIntelXeLp3d.hpp`, its assumptions in its header) | complete for the base interface on x86-64; AArch64 R12, present R11 |
| registration, instance, probe (4.1 of the contract) | `IntelXeLpInstance.hpp/.cpp`, `IntelXeLpRegistration.cpp` | IntelXeLpRegistrationTest (through `DriverHost`, with a configuration-space model and the whole-GPU model) | runs the GT; polls (no interrupt line yet) |
| status codes | `intel_mem::MemStatus` (wave 1) | | |
| section 8 firmware names | `uc_platform()` in `IntelXeLpPlatform.cpp`, names from the GuCHuC unit | IntelXeLpPlatformTest | complete |

## Never run on hardware

Nothing in this unit has run on an Xe-LP GPU. QEMU has no Intel GPU model; the register model in the tests is written from the
document. The unit is registered (`intel-xelp`); once `Units.list` names it, the x86-64 kernel offers every Xe-LP adapter to it through
`GpuPool::bind_native_drivers()` / `DriverHost::bind_pci`, and the AArch64 kernel through a PCI bus if one is ever given to the host (the
AArch64 host starts platform devices only). On hardware the boot log line to look at is the instance's status: `identified`, or the
step that failed (`PCODE not initialised: probe deferred`, `forcewake timed out`, `fuses out of range`, `memory layout invalid`).

## Open gaps

| Gap | Cause |
|---|---|
| Raptor Lake U stepping | 1.2 has no Raptor Lake U row. The unit uses the Raptor Lake P table (both are Alder Lake P sub-platforms, 1.1). |
| Revisions above every listed one | 1.2 says an unlisted revision takes the next higher listed one, but not what a revision above all of them is. The unit uses the highest listed stepping and reports `stepping_beyond_table`. |
| SR-IOV on Raptor Lake | 13.6 names Tiger Lake and Alder Lake S, P and N; Raptor Lake S and U/P are taken as their Alder Lake family (1.1 drives them alike). |
| Firmware versions | The minimum versions of section 8 are the GuCHuC unit's checks (`uc_check_version`); this unit only checks the names. |
| `FF_MODE2` context workaround | 16.3 says "plain write" of TDS timer 4 and GS timer 224; the other fields (HS, VS timers) are written as 0. |
| Read-modify-write context workarounds | 16.3 gives `BLIT_CCTL` and `WM_CHICKEN2` as read-modify-write in the context image but no command form. The unit uses `MI_LOAD_REGISTER_REG` into `CS_GPR0`, `MI_MATH` AND/OR with GPR1/GPR2, and back, then clears GPR0 to GPR2 so the default image holds zeros there. Not checked on hardware. |
| Steered read-modify-write workarounds | 16.1/16.2 do not say how a non-masked steered register is read for its read-modify-write; the unit reads the default-steered replica (the DSS of 6.3 step 1) and writes all replicas (multicast). |
| Verification of masked registers | A masked register's bits 31:16 are taken to read as 0; only bits 15:0 named by the workaround are compared. |
| GLOBAL_MOCS / LNCFCMOCS read-back | The document does not say these read back; the unit verifies them like workarounds (a mismatch is Invalid). |
| FORCE_TO_NONPRIV read-back | 16.4 does not say the slots read back; the unit reads each back and treats a difference as Invalid. |
| `FF_THREAD_MODE` | 16.2 names `0x20a0` bit 19, but section 5's register tables do not list the register, so it is not in the generated header; the unit has one named constant for it in `IntelXeLpWorkarounds.cpp`. |
| DG1 MOCS usage indices | 9.5 gives DG1's internal and displayable index (5) and its uncached and blitter index (1), but no data-port index (48 on TGL/ADL). The unit reports 5 for internal and displayable as 9.5 says, 1 for uncached, and also 5 for the data port (DG1's index 48 is "HDC L1 + L3", the same L3 write-back as 5 plus the HDC L1, which 9.5 does not tell the unit to use there). |
| 16.3 items outside the image request | `CS_DEBUG_MODE2` (Wa_18022495364) and the context timestamp fix-up (Wa_16010904313) go in the indirect-context batch (item H5); the depth stall with every depth-cache flush (Wa_1409600907) is part of the flush recipes (item H3). |
| DG1 local memory and stolen overlap | 4 gives LMEM as [1 MiB, GSM base) and stolen as [DSM base, BAR end) but not which wins if DSM is below GSM. The unit allocates only below min(GSM, DSM) and refuses a DSM above the BAR end or a GSM below 1 MiB. |
| DG1 stolen size | The wave 1 stolen probe does not round the DG1 stolen size down to 1 MiB (4); the unit overrides `stolen_bytes` with the rounded value. |
| PCODE mailbox-free poll interval | 6.4 gives the 10 s and 180 s limits but no poll interval while waiting for the mailbox busy bit to clear; the unit polls every 1 ms. |
| Read-only PPGTT mappings | 9.3 says bit 1 clear makes a page read-only, but the wave 1 `IntelMemPpgtt::map` refuses `read_only` from graphics version 11 on; the unit offers no read-only mapping (integration request R1). |
| PIPE_CONTROL dword 0 on 12.0 | The wave 1 `pipe_control` refuses `header_flags` below 12.50, but 10.5 needs the HDC pipeline flush (dword 0 bit 9) on 12.0; the unit encodes its own 6-dword PIPE_CONTROL (`emit_pipe_control`). |
| Wave 1 request framing and timestamp restore | The wave 1 `emit_i915_request` and `emit_timestamp_restore` differ from 10.5 and 10.6 (no flush enable on the sequence PIPE_CONTROL, a direct LRM into `CMD_BUF_CCTL`, an MI_BATCH_BUFFER_END the indirect-context batch does not have); the unit writes the document's sequences itself (`emit_request`, `emit_indirect_context`). |
| Aux table failure undo | 9.4 step 3 says to undo the steps already mapped when a mapping fails part-way. The unit makes every missing table and checks every entry before it writes one, so a failed `map` writes no entry; tables already made stay (step 4 never frees them). |
| Aux table reference counts | 9.4 gives no width; the unit keeps 16 bits per L1 entry and refuses the 65536th reference (NoSpace). |
| Aux table blocks | Mesa's 1 MiB carving (9.4 step 1) is followed; how the blocks get their fixed graphics addresses is the address space's (`IXeLpAuxMemory`), and a block address not 64 KiB aligned is refused (Invalid). |
| Watchdog overflow | 13.2 does not say what the hardware does when the counter passes its threshold (interrupt, reset, which register reports it); the unit only emits the counter programming. The media driver's 19.2 MHz assumption is `kWatchdogCountsPerMs`; `watchdog_counts` takes the real frequency (M1) instead. |
| Request framing ring alignment | 10.5 does not say the request is padded; the unit pads it to an even dword count with MI_NOOP (the ring tail is qword aligned, 10.3). |
| CSB MMIO copy offsets | 5.2 places CSB entries 0 to 5 at `base + 0x370 + 8i` and 6 to 11 at `base + 0x3c0 + 8(i - 6)`; the wave 1 engine reads `base + 0x3c0 + 8i` for all twelve when an entry stays all-ones past 10 us (the Tiger Lake race). The status-page path and the 10 us re-read are right; the MMIO fallback reads the wrong registers until R3 is applied. `csb_mmio_offset()` has the document's offsets. |
| Submit-queue write order | 10.3 writes port 1, then port 0 (low then high), then `EXECLIST_CONTROL`; the wave 1 engine writes port 0 first. The hardware loads both on the control write, so the order is taken to be harmless; not checked on hardware (R4). |
| Context image size | 10.2 gives 14 pages (render) and 2 (others) "excluding the extra pages"; the wave 1 layout counts them with the status page included, and the test checks that reading (16 and 4 pages with the two batch pages). |
| Engine bring-up failure | 7.3 does not say what to undo when a step fails. The unit sets `STOP_RING` again (masked) after any failure past step 2, so the engine is left not running; ESR non-zero after the clear is reported as Invalid with the ESR value (the caller resets the engine). `RING_MODE` bit 3 not reading back after step 3 (18 item 2) is Invalid. |
| Engine stop accepted on head == tail | 15.4 step 3 compares head and tail; the unit compares the ring offset bits 20:2 and ignores the wrap count of the head register. |
| Interrupt masks of absent instances | 14.2 writes `~0x09090909` to whole mask registers and `0x09090909` to `0x190034`; the wave 1 class unmasks and enables only the fields of present engines (VCS1/VCS3 and absent boxes stay masked). Taken as equivalent: those fields have no source. |
| DG1 master enable | 14.2 enables the DG1 tile register (`0x190008`) instead of `0x190010`; the wave 1 enable also sets `0x190010` bit 31 on DG1 (it does not know the tile register). The unit then enables the tile register and posts it; the handler writes the read master value back as 14.2 says. |
| GU misc on disable | 14.2's "disable everything" does not name GU misc; the unit disables it (IER 0, IMR all-ones, IIR cleared) so nothing is left enabled. |
| GuC max idle count | 15.2 step 1 writes `0xc3e4` = 10; the wave 1 gen 11/12 column does not. The unit writes it before the wave 1 enable (RC6 is off then), not between the per-engine max idle and RC sleep (R5). |
| RC6 disable order | The wave 1 disable writes RC_CONTROL, RC_STATE, PG_ENABLE; the unit's `disable_rc6` writes PG_ENABLE, RC_CONTROL, RC_STATE as 15.5 resume step 2 lists them. |
| Steering of L3 bank reads | 6.3 step 2 steers only when the default DSS's bank is fused off; the wave 1 class always steers L3-bank reads to the lowest present bank (the same copy whenever 6.3 would steer, an equally valid one otherwise). |
| Reset: catastrophic-error clear | 15.4 says to write `0x00040004` and wait for bit 2 to clear, with no limit; the unit waits the same 700 us as for ready and fails the step (Timeout, escalation) after it. |
| Reset: engines not ready in a full reset | 15.4 does not say; the unit goes on with GDRST bit 0 (it resets every engine whatever RESET_CTL says) and reports them (`not_ready`). |
| Reset: what one full-reset attempt repeats | "retry the whole reset up to 3 times": each attempt repeats step 1 for every engine and the GDRST write-and-poll; the engine stop runs once per full reset (each of the up to 4 full resets after a hang stops the engines again). Reset requests are released after each attempt. |
| Reset: enhancement-box SFC without acknowledgement | 15.4 says to add the SFC bit when the box uses it, without making it depend on the acknowledgement (as it does for the decode box); the unit follows that. |
| Reset: Wa_14010733141 without the paired box | VCS2's pair would be VECS1, which no part here has; the unit then leaves the SFC out of the reset (the HCP lock cannot be taken). |
| Fault engine ID | 5.3 gives RING_FAULT_REG bits 16:12 (engine ID) but no table of IDs; `clear_fault` clears the EIR of every engine it is given. |
| RPS: PMINTRMSK bit 31 | 15.3 names the bits to unmask; bit 31 (redirect to the GuC) is kept 0 as the wave 1 document says it must be; every other bit is masked. |
| RPS: the PM events enabled | The GT interrupt delivers up-threshold, down-threshold, down-timeout and up-interval-expired (the bits PMINTRMSK unmasks); the step algorithm ignores the last. |
| RPS: overclocking | 15.3 does not mention it; the software maximum is RP0. The wave 1 ring table runs from its overclock maximum (equal to RP0 unless PCODE reports overclocking). |
| URB size | 1.3 lists 512 KiB for the integrated parts, 11.2 computes the URB from the L3 ways (1 MiB on a TGL GT2 with the default configuration). The unit uses 11.2 for the validated configurations and 1.3's value (768 KiB) only with DG1's full-way allocation; the L3 bank count is the device table's (1.3), not the fused bank pairs. |
| URB algorithm | 11.2 gives the chunks, the order, the start rule and the limits but not how the space is shared; the unit uses the Gen9 algorithm (Gen9Skylake.md 11.1: granularity 8 below 9 rows, minimum rounded up, proportional share of the rest in stage order). HS has no minimum in 11.2 and gets one granule. Push constants take the 4 chunks the start rule implies. |
| Slice hash control | 11.3 says "slice-hash control = table 0"; the unit sets element 0 of the 8-element array (one slice) and leaves the others 0 (computed). |
| Framebuffer plane placement | 9.7 gives the pitches and the CCS ratio but no plane alignment. The unit places main planes at 64 KiB (the CCS-capable surface alignment), CCS planes at 4 KiB, the clear-colour block at 64 bytes; the check of a given layout requires 64 KiB for main planes and a 64-byte CCS line for the CCS planes. |
| Media compression padding | 11.4's "pitch + 1 tile" rule is marked unverified for Gen12 by the document; the media modifier layout does not add it. |
| SR-IOV provisioning | 13.6 refers to GuCHuC.SrIov.md (VF bootstrap, relay, KLVs, VIRTUAL_CTRL_REG); this unit gives the capability, VF detection and the GGTT function id only. |
| Sample positions | 11.1 asks for "the standard 1x, 2x, 4x and 8x positions" without a table; the unit takes them from Gen9Skylake.md 11.4 (the same standard positions) and writes that table's 16x positions too, instead of leaving them zero. |
| Start-up flush on 12.0 | 11.1 step 1 names an "untyped data-port cache flush", which has no bit in the 12.0 PIPE_CONTROL of the Commands companion (it is a 12.5 field); the unit emits CS stall + HDC pipeline flush. |
| End-of-pipe sync | 11.1 step 3 does not define it; the unit uses the flushes with CS stall and a post-sync immediate write of 0 to a caller-given scratch qword (the meaning MemoryAndSubmission and Gen11IceLake give it), with Wa_1607156449's CS stall before it in an ADL/RPL compute pipeline. |
| Bindless bases | 11.1 says "all base addresses" but gives none for the bindless surface and sampler state; the defaults are the surface-state and dynamic-state bases (`XeLpStateBases`, overridable). |
| Compute variant's "common chicken writes" | Taken to be steps 4 to 8 (GT_MODE, CS_DEBUG_MODE2, FF_MODE2, COMMON_SLICE_CHICKEN1, HIZ_CHICKEN): 11.1 does not list them. |
| Push-constant split | 11.1 step 11 gives no split; the unit's default is the Gen8/Gen9 split (6 KiB to each geometry stage, 8 KiB to PS) of the 32 KiB that 11.2's 4 chunks hold; callers may give another. |
| Wa_14010840176 | "Use HDC pipeline flush where a constant-cache invalidate would have been used": the unit adds the HDC flush and keeps the invalidate bit (a superset) rather than dropping it. |
| Protected sessions | 11.5 says the session is "entered and left with a PIPE_CONTROL (protected memory disable/enable + CS stall + RT cache flush) around MI_SET_APPID"; the unit enters with disable, MI_SET_APPID, enable, and leaves with disable. The companion's bit 27 is "Protected Memory Disable", which the main document's 9.4 calls L3 fabric flush (the earlier passes' `kPcL3FabricFlush`); the companion puts L3 fabric flush at bit 30. Not resolved: both documents are taken as written where they are used. |
| MCS pitch and QPitch units | 11.4 gives the fields but not their units; the unit writes pitch / 128 - 1 (Y tiles minus one, the surface-pitch convention) and QPitch / 4. |
| Blitter pitch unit | The Commands companion gives 18-bit pitch fields without a unit. The unit writes bytes - 1 for linear and dwords - 1 for Y-tiled surfaces: Gen9Skylake.Blitter.md's "linear in bytes, tiled in dwords" with the "minus one" of the reference user-mode driver (Mesa's blorp), which the document does not state. X2/Y2 are taken as exclusive and a Y-tiled surface as 4 KiB aligned on the same basis. |
| GuC scheduler capabilities | With `guc_submission` the i915 facts keep the wave 1 execlist scheduler capabilities; section 17 does not say what the GuC scheduler reports. |
| OA timer field width | 13.5 says the period exponent is in OAG_OAGLBCTXCTRL "bits from 2" with no upper bit; the unit accepts exponents 0 to 29 (the field to bit 31). |
| NOA settle wait | 13.5 step 6 asks for "a short wait for the NOA network to settle" without a duration; the unit waits 500 us after the metric-set batch (the value the Linux driver uses by default, a fact taken from the reference, not its code). Not checked on hardware. |
| OA high bytes of the 40-bit A counters | 13.5 says the high bytes of A0 to A31 are "packed in dwords 40-47" without the byte order; the unit takes byte i % 4 of dword 40 + i / 4 (little-endian). |
| OA buffer | Step 1 (16 MiB, 16 MiB aligned in the GGTT, cleared) is the caller's: the unit refuses a buffer that is not 16 MiB aligned and always programs size code 7. |
| PXP termination batch end | 13.3's table ends with "MFX_WAIT, then a zero dword"; a batch must end, so the unit adds MI_BATCH_BUFFER_END and a MI_NOOP (16 dwords). |
| PXP session protocol | The GuCHuC unit's `UcPxp` (API 4.2) waits 250 us for KCR_SIP where 13.3 says 250 ms and builds a 22-dword batch with a scratch store to byte 0x100 where 13.3 stores to status-page dword 0x60 (`0x184`), so this unit runs the session itself (`XeLpPxpSession`) with 13.3's values and uses only that unit's message encoders and transport interface. |
| PXP transport | No driver in this OS provides the MEI "PXP" client (`IUcPxpMeiClient`: the CSME's PXP component over the MEI bus), and `DriverBindContext` offers none, so the instance builds no `XeLpPxpSession` and no protected session can be started on hardware (R8). |
| PXP termination timeout | 13.3 gives no limit for the termination batch. The unit gives it the video class's preemption timeout of 10.7 (`XeLpPxpSession::batch_timeout_us`), as step 14 does for its contexts. |
| PXP reset-complete wait | 13.3 says event 3 "completes" the termination but gives no time limit. The termination returns after "invalidate stream key"; a start after it waits up to 13.3's session timeout (250 ms) for the event and reports NotReady if it has not come (it may be retried). |
| PXP across suspend | 13.3 says the keys are lost across a power transition (event 1) but not what the firmware keeps. A session active at suspend is invalidated at once, and the resume runs the termination (batch, KCR_GLOBAL_TERMINATE, invalidate) before the next start so the CSME forgets it too. |
| HECI2 reset handshake | 13.4 gives the H_CSR and ME_CSR_HA bits but neither the sequence nor time limits; the unit resets with H_RST + H_IG, waits for the firmware's ready bit to clear, releases the reset, waits for ready, then sets H_RDY + H_IE (the standard MEI host interface use), 2 s for each wait. The MEI protocol above it is the separate MEI driver's, which this OS does not have: the interrupt is forwarded to an attached `IXeLpHeciClient` and dropped otherwise. |
| GT step 5 detection | 7.1 step 5 resets "if the previous owner left engines running" without saying how to tell; `IntelXeLpGtHardware::engines_running()` counts an engine as running when its legacy ring is valid with head != tail, or EXECLIST_STATUS shows a valid queue or an active context (bits 3, 4, 7), or a register cannot be read. |
| Default context timeout | 7.1 step 14 does not say how long the empty request may take; the unit waits the class's preemption timeout of 10.7 (render 7.5 s, others 640 ms), then stops the engine and fails the bring-up. |
| Interrupt line | The GT's interrupt sources are programmed (14), but the instance takes no MSI yet (the bring-up and step 14 poll the CSB, as DriverArchitecture.md allows); INTx is masked in the command register while the GT runs. |
| Resume order of MOCS | 15.5 resume step 3 lists "workarounds, PPGTT set-up, GuC/HuC load, MOCS tables" where 7.1 puts MOCS before the firmware; `IntelXeLpGt::resume` follows 15.5, and puts 7.1 step 13 (interrupts on) after the engines, which 15.5 does not mention. |
| Suspend failures | 15.5 does not say what a failed GuC suspend or sanitise does to the suspend; the unit records the step (`failed_step()`) and completes the suspend (the device loses power). A failed DG1 local-memory save fails the suspend with the GT still running. |
| Instance and the GT | The instance runs the GT with section 8's policy and the host's firmware source (`DriverServices::firmware`): a DG1, ADL-P/N or Raptor Lake U/P without its GuC file is deferred. It gives the command register back on stop and on every failure. |
| GuC memory on DG1 | GuCHuC asks for device-local memory for some blocks on DG1; `IntelXeLpUcGgtt` gives system memory (snooped, 9.1) bound into the GGTT with the GuC placement, which the GuC reaches the same way. |
| HuC-only load failure | Section 8 makes the HuC optional; on Alder Lake S a missing or failing GuC is not an error: the GuC is released and the GT runs without the HuC (`uc_load_state()` reports Missing or Failed). |
| BAR 2 length | The memory probe needs BAR 2's length (aperture or LMEM); the instance sizes it the standard PCI way (all-ones written with memory decode off, then restored) because the bus interface reports only base addresses. |
| AV1 power well | 13.1 names the MI_FORCE_WAKEUP well for MFX and HEVC codecs only; which well (if any) the AVP (AV1) pipe needs is in no source the document read, so `XeLpDecodeCodec` has no AV1 entry. |
| AV1 dummy tile (Wa_1508208842) | 13.1 says only that a dummy AV1 tile decode is needed before real tiles on TGL/RKL/DG1/ADL. It gives neither the dummy bitstream, the frame and tile sizes, the AVP packet values nor when it must be repeated (per context, per session or per frame), and the media companion has the AVP packet layouts only. An invented dummy decode could hang the AVP pipe, so the unit emits none; the decode itself is the VideoCodec/Intel AV1 session's (request R9). Needs a document update with those facts. |
| DG1 scan-out caching | 12 gives MOCS 61 and PAT 2 or 1 "on integrated parts". DG1's index 61 (9.5) is "reserved by hardware", so `scanout_caching` gives DG1 its displayable index (5, which 9.5 names for DG1's displayable buffers) and the same PAT indices as the integrated parts. |
| Two-plane media-compressed scan-out | 9.7 gives NV12/P0xx with modifier 7 four planes (Y, UV, Y CCS, UV CCS). The display unit's `PlaneState` has one `aux_distance`, and its Gen12 path programs a semi-planar plane without any AUX distance, so `scanout_plane_state` refuses these framebuffers (Unsupported) rather than scanning them out without the Y plane's CCS (R10). |
| Rocket Lake's odd video box | The SFC rule for an odd decode box (access only when the even box before it is fused off) is implemented but cannot occur on these parts: only boxes 0 and 2 can exist (1.3). |
| Binding table pointer format | GT_MODE bits 18:8 select how 3DSTATE_BINDING_TABLE_POINTERS_* are read, and 11.5 does not say which form the start-up leaves. The device sidesteps it: the PS binding table is always at offset 0 of the surface-state base, so the pointer is 0 in either form, and every draw whose surfaces differ re-emits STATE_BASE_ADDRESS with a fresh surface sub-heap. The model reads the pointer as (field << 5) from the surface-state base. |
| Minus-one size fields | The Structures companion gives Width, Height and Surface Pitch of RENDER_SURFACE_STATE and 3DSTATE_DEPTH_BUFFER without saying they hold the value minus one (the Gen9 document says it for the pitch); the device writes value - 1 for all three, as the model reads them. |
| Depth tiling | 3DSTATE_DEPTH_BUFFER has no tile-mode field on these parts; the device lays D32 depth out Y-tiled (the model reads it so). |
| Payload placement | ExecutionUnitIsa.md 11.12 gives the payload; where the push constants of a VS land (r2, with the URB data at the Dispatch GRF Start Register) and the PS's (at Dispatch GRF Start Register for Constant/Setup Data 0, the setup data after them) is how the device programs and the model reads them. |
| Front winding | RASTER FrontWinding CCW is taken as counter-clockwise on screen (Y down, the interface's convention); the model assumes the same. |
| CCS block encoding | The device never interprets the CCS; the model's stand-in (one nibble per 128 bytes, low nibble first, scrambled bytes for compressed blocks) only checks that compressed targets are resolved before the CPU sees them and that the aux table maps them. |
| Sampling in the model | The EU model's sampler answers the message parameters, not texels: texture contents through the sampler are not checked, only the surface and sampler states the message is pointed at. |
| Render-queue unmap failure | When `IntelMemPpgtt::unmap` fails, `XeLpRenderQueue` keeps the GPU range reserved (no later object is placed there) but still frees the system memory behind it, so the stale PTEs point at freed pages. No batch the device builds addresses that range afterwards; a GPU prefetch past the end of a neighbouring object could still read the freed pages. The unmap only fails on a page-table walk the PPGTT itself made, which the tests never see. |

## Integration requests

In the format of DriverArchitecture.md section 9. The unit builds, passes its tests and passes the check script without any of them.

### R1: Read-only PPGTT mappings on Xe-LP
- File: MemoryAndSubmission (`IntelMemPpgtt::map`)
- Change: Allow `read_only` on graphics version 12.0 and 12.10 by clearing PTE bit 1 (9.3).
- Why: Xe-LP's PTE has the read/write bit (9.3); the wave 1 unit refuses read-only mappings from version 11, so Vulkan/i915 read-only objects cannot be honoured.
- Without it: The unit builds and passes; it offers no read-only mapping (open gap "Read-only PPGTT mappings").

### R2: PIPE_CONTROL HDC pipeline flush from graphics 12.0
- File: MemoryAndSubmission (`pipe_control`)
- Change: Accept `header_flags` (dword 0 bit 9, HDC pipeline flush) from 12.0 instead of 12.50.
- Why: 10.1 and 10.5 use it on 12.0.
- Without it: The unit encodes its own 6-dword PIPE_CONTROL (`emit_pipe_control`, IntelXeLpCommandsTest); nothing is lost.

### R3: Xe-LP MMIO copies of the 12 CSB entries
- File: MemoryAndSubmission (`IntelMemExeclistEngine::read_entry`, `IntelMemExeclist.cpp`)
- Change: For graphics versions 1200 and 1210 read the MMIO copy of CSB entry i at `base + (i < 6 ? 0x370 + 8i : 0x3c0 + 8(i - 6))` (the unit's `intel_xelp::csb_mmio_offset(i)`) instead of `base + 0x3c0 + 8i`.
- Why: Gen12XeLP.md 5.2 and 10.4 step 2; without it the Tiger Lake race fallback reads `0x3a0` (CONTEXT_STATUS_PTR) and beyond.
- Without it: Every other CSB path works and is tested (IntelXeLpEngineTest `test_submission`).

### R4: Submit-queue write order of 10.3
- File: MemoryAndSubmission (`IntelMemExeclistEngine::submit_locked`)
- Change: On gen 11 and later write the submit queue as port 1 low, port 1 high, port 0 low, port 0 high, then EXECLIST_CONTROL.
- Why: Gen12XeLP.md 10.3 step 2.
- Without it: The ports are written 0 then 1 (both before the load, which the test checks).

### R5: GuC max idle count in the RC6 enable
- File: MemoryAndSubmission (`IntelMemRc6::write_column`, column Gen11)
- Change: Write `0xc3e4` (GuC max idle count) = 10 after the per-engine RING_MAX_IDLE writes on graphics version 12.
- Why: Gen12XeLP.md 15.2 step 1.
- Without it: The unit writes it itself before `IntelMemRc6::enable` (IntelXeLpPowerTest).

### R6: Xe-LP engine reset values and order of 15.4
- File: MemoryAndSubmission (`IntelMemReset`)
- Change: For graphics versions 1200 and 1210: the stop's second idle wait 100 ms (not 10 ms), the MI_FORCE_WAKEUP wait on `PWRGT_DOMAIN_STATUS` (1 us, up to 5 ms, 1 us) instead of polling the idle-message register for 500 us, RESET_CTL before the SFC locks, the locks released before RESET_CTL, and an unacknowledged SFC lock leaving the SFC out of the mask instead of failing.
- Why: Gen12XeLP.md 15.4.
- Without it: The unit uses its own `IntelXeLpReset` (IntelXeLpResetTest) and does not call `IntelMemReset` on these parts.

### R7: RPS with the hardware up/down events on Xe-LP
- File: MemoryAndSubmission (`IntelMemRps`)
- Change: On graphics version 12.0 / 12.10 without SLPC, program the hardware up/down events (RP_UP_EI, thresholds, RP_CONTROL, the power-mode hysteresis of 15.3) instead of the sampling timer, or document why the timer is needed.
- Why: Gen12XeLP.md 15.3 describes the hardware events for these parts.
- Without it: The unit uses its own `IntelXeLpRps` (IntelXeLpRpsTest) with the wave 1 class only for the limits and the ring table.

### R8: A MEI PXP client handed to graphics instances
- File: The MEI bus (a MEI "PXP" client driver) and `src/Hardware/Driver/` (`DriverBindContext`)
- Change: Provide the CSME's PXP component as an `intel_uc::IUcPxpMeiClient` and hand it to graphics instances through the bind context; then `IntelXeLpInstance` builds an `XeLpPxpSession` over its GT (`XeLpGtPxpEngine`) after the bring-up and forwards the KCR interrupt (class "other", instance 4) to `handle_interrupt`. Separately, for the GuCHuC unit (`IntelUcPxp.cpp`): on API 4.2 parts wait 250 ms (not 250 us) for KCR_SIP and use 13.3's batch (`intel_xelp::emit_pxp_termination`), for any other user of `UcPxp` on these parts.
- Why: Gen12XeLP.md 13.3.
- Without it: The unit builds and passes; `XeLpPxpSession` is tested against a model of the client (IntelXeLpPxpTest), and no session can start on hardware.

### R9: AV1 dummy tile and MI_FORCE_WAKEUP in the Intel decode sessions
- File: VideoCodec/Intel (`IntelAv1Session`, existing code) and the Gen12XeLP document
- Change: Once Gen12XeLP.md 13.1 gives the dummy tile's contents (open gap "AV1 dummy tile"), have the AV1 session on graphics 12.0/12.10 decode it before the first real tile, and issue `intel_xelp::emit_decode_force_wakeup` at the start of each MFX/HCP decode batch on these parts.
- Why: Gen12XeLP.md 13.1 (Wa_1508208842, the media driver's MI_FORCE_WAKEUP use). The decode sessions live outside this unit (contract 2.2 lists VideoCodec/Intel as reused code).
- Without it: The unit builds and passes; AV1 decode on these parts may return corrupt first tiles.

### R10: Y-plane CCS distance for two-plane media-compressed scan-out
- File: DisplaySkylakeAndLater (`PlaneState`, `plane_regs` in `IntelDisplaySklPlane.cpp`)
- Change: Add the Y plane's CCS distance for semi-planar media-compressed framebuffers (`YTiledGen12McCcs` with NV12/P01x on version 12): AUX_DIST of the UV plane from the UV surface to the UV CCS, AUX_DIST of the linked Y plane from the Y surface to the Y CCS.
- Why: Gen12XeLP.md 9.7 and 12.
- Without it: `intel_xelp::scanout_plane_state` refuses such framebuffers (IntelXeLpScanoutTest).

### R11: The display unit on AArch64 (or an architecture-restricted needs line)
- File: DisplaySkylakeAndLater (`Driver.unit` `arch:`), or the build (`driver-unit-check.sh`, contract section 5)
- Change: Build the display unit for AArch64 as well (its plane, platform and workaround files build and run on the x86-64 host in IntelXeLpScanoutTest; the AArch64 kernel build of the whole unit is not checked here), or allow a `needs` line restricted to one architecture.
- Why: J1: this unit is x86-64 and AArch64 (its GuCHuC dependency), so it cannot list the x86-64-only display unit under `needs`, and its instance cannot construct `IntelDisplaySklDisplayDevice` and hand it the planes of `scanout_plane_state`.
- Without it: The unit uses only the display's `PlaneState` type and its test links the display's plane sources directly.

### R12: IGraphicsDevice.hpp usable under -mgeneral-regs-only
- File: `src/Graphics/Graphics3D/IGraphicsDevice.hpp` (shared header) or the AArch64 kernel flags
- Change: Make the interface header usable in AArch64 kernel code built with `-mgeneral-regs-only` (float fields of the value structs and the Vec4-returning virtuals are refused by the AAPCS without FP registers), or build graphics drivers with FP registers saved.
- Why: I6 on AArch64: `IntelXeLp3d` and `IntelXeLpGraphicsDevice` compile to nothing there (as the Adreno units' devices do), so the instance offers no `graphics_device()` on AArch64.
- Without it: The unit builds and passes on both architectures.

## How to check

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP --clean
```

compiles the unit with the kernel flags of every architecture whose compiler is installed and runs its host tests under ASan and UBSan.
One test by name: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP --test IntelXeLpPlatformTest`.
Regenerate the tables after a change of the document: `python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/generate_tables.py`
(writes `IntelXeLpRegisters.hpp`, `IntelXeLpTables.hpp`, `IntelXeLpContextState.hpp`, `IntelXeLpPackets.hpp` and `IntelXeLpBlocks.hpp`).

Tests (wave 2 implementation pass 1 adds IntelXeLpGraphicsDeviceTest, and every test now also links `TgsiParse.cpp` and `SoftFloat.cpp` for the EuIsa unit it needs; wave 2 pass 6 adds IntelXeLpGucTest; wave 2 pass 4 adds IntelXeLpPxpTest, with a two-thread case: the interrupt routine's events against starts and terminations;
defect pass 1 adds IntelXeLpGtHardwareTest; pass 6 adds IntelXeLpOaTest, IntelXeLpGtTest, IntelXeLpSecurityTest, IntelXeLpRegistrationTest): IntelXeLpPlatformTest, IntelXeLpTopologyTest, IntelXeLpMocsTest, IntelXeLpWorkaroundsTest, IntelXeLpMemoryTest,
IntelXeLpPcodeTest, IntelXeLpCommandsTest, IntelXeLpAuxTableTest, IntelXeLpEngineTest, IntelXeLpInterruptsTest, IntelXeLpPowerTest,
IntelXeLpResetTest, IntelXeLpRenderTest, IntelXeLpSurfaceTest, IntelXeLpVirtualizationTest, IntelXeLpRpsTest, IntelXeLpPipelineTest,
IntelXeLpSurfaceStateTest, IntelXeLpBlitterTest, IntelXeLpI915Test, IntelXeLpScanoutTest (wave 2 pass 3; it also links the display
unit's `IntelDisplaySklPlane.cpp`, `IntelDisplaySklWorkarounds.cpp` and `IntelDisplaySklPlatform.cpp`). All are linked with
`tests/HostThreads.cpp`. The only object of the unit with its own lock is `IntelXeLpRps`; IntelXeLpRpsTest has a two-thread case (the
interrupt thread's events against a client's requests), and was run once under `-fsanitize=thread` (2026-12-23, pass 4): clean. The
command (the unit check has no TSan mode): the sources from `python3 -I scripts/driver_units.py test-command IntelXeLpRpsTest --unit
src/Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP`, built with `g++ -std=c++20 -O1 -g -fsanitize=thread -I src ... -pthread` into
`build/hosttmp/IntelXeLp/tsan/`.

IntelXeLpPxpTest's two-thread case was run under `-fsanitize=thread` in wave 2 pass 4 (2026-12-29, the same command with
IntelXeLpPxpTest, into `build/hosttmp/IntelXeLp-tsan-pxp/`): clean.

IntelXeLpGtTest also has a two-thread case (re-initialisation against full-reset recovery on one GT); it runs under ASan/UBSan in the
unit check and was run under `-fsanitize=thread` in the review after pass 6 (2026-12-23, the same command, into
`build/hosttmp/IntelXeLp-tsan/`): clean.

The three threaded tests (IntelXeLpGtTest, IntelXeLpRpsTest, IntelXeLpPxpTest) were built again with `-fsanitize=thread` in the
review after wave 2 implementation pass 1 (2026-12-29, the same command, into `build/hosttmp/IntelXeLp-tsan-review/`): all passed, no
ThreadSanitizer report.

Last check (review after wave 2 implementation pass 1, 2026-12-29, `--clean`; IntelXeLpGraphicsDeviceTest's line `submit: batch failed`
is its expected case of a batch the GPU does not finish):

```
compile x86_64: ok (32 sources, 0 warnings)
compile aarch64: ok (32 sources, 0 warnings)
test IntelXeLpPlatformTest .. IntelXeLpGraphicsDeviceTest (all 29): passed
driver-unit-check: IntelXeLp passed
```
