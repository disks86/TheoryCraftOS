# AMD Evergreen, Northern Islands and Trinity: state of the driver unit

Unit folder `src/Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/`, manifest `Driver.unit`, unit name `AmdEvergreen`,
namespace `hardware::amd_evergreen`. It is written from [docs/Hardware/AMD/EvergreenNorthernIslands.md](../../AMD/EvergreenNorthernIslands.md)
and its seven companions, on top of the wave 1 unit RadeonKmsCore (`hardware::amd_radeon`: register access and its index/data pairs,
identification facts, the ring, VM, submission, UVD/VCE and ATOM layers). It compiles for x86_64, aarch64 and riscv64 (the architectures
of RadeonKmsCore, which it needs). **It has never run on hardware or under QEMU** (QEMU has no Radeon of these generations); everything is
checked against register models built from the document.

State after implementation pass 1 of 6: identification (the 172 device IDs, the per-device rules, the per-chip configuration),
generated register and table headers, golden registers, the indirect windows (including the SMC SRAM window), firmware names, sizes and
loading, the CP and RLC microcode loads, the RLC save/restore and clear-state buffers, the MC sequencer firmware, the SMC upload and
mailbox, `gpu_init` with its topology values (tile_config, backend map, active SIMDs), VRAM sizing, `mc_stop`/`mc_resume`,
`mc_program`, the GART of both paths, the CP start packets and `cp_resume`. Not yet: no `register:` line (no PCI device is bound until
the start-up sequence, interrupts and rings are complete: a `start()` that did part of the bring-up would be a stub), and everything
below marked open in the checklist.

State after implementation pass 2 of 6: the PM4 packet builders (CP_DMA, SET_APPEND_CNT, IB, fence, semaphore, VM flush), the GFX
rings' pointer access, scratch and fence sources, RadeonKmsCore's `IAmdRadeonCpPackets` for all five rings, the DMA engines (every
packet, resume/stop, IB padding, fence, VM flush, page-table update IBs), the ring and IB tests through RadeonKmsCore's scheduler
against command-processor and DMA models, and the interrupts (IH ring set-up, source enables and disable, display acknowledgement,
the 14.3 decode in a lock-free fast routine with the deferred-work split, VM fault decode and clear).

State after implementation pass 3 of 6: the VM-mode command checker (10.7, GFX and DMA), tiling and surface layout (9.5), hang
detection, soft reset, the PCI configuration reset and the reset policy (15.1-15.3, with the soft-reset read-backs of 6.2), PCIe gen 2
and ASPM (15.4, 15.5), the temperature read-out (15.6), the hot-plug pins (12.3), FMT dithering (12.2), and the line-buffer split with
the DMIF allocation (12.5, first part); the page flip of 12.2 with its read-back is RadeonKmsCore's scan-out, checked here on an
Evergreen chip.

State after implementation pass 4 of 6: the GART table in VRAM behind RadeonKmsCore's `AmdRadeonGart` and the VM page-table memory
(VRAM pool, VM updates on the DMA rings), the whole bring-up (7.1 one-time set-up and the 7.2 start-up in order, with every step undone
on failure), suspend and resume (15.8), the INFO values (17), the PCI function (BARs, command register, config reset, PCIe capability,
upstream link speed, expansion ROM) and the registration: the `register:` line is in `Driver.unit`, and a bound GPU is brought up
completely and offered as a probe (VRAM size, temperature). Display, rendering, video and power management are still open (checklist).

State after implementation pass 5 of 6: the display watermarks (12.5: the bandwidth, latency and priority computation in integer fixed
point for DCE4/4.1/5 and DCE6.1, the latency and priority registers, the whole bandwidth update), UVD (13.1: the firmware buffer in the
VRAM window, the cache windows and chip id through RadeonKmsCore's UVD block, the 2.2 and 3.1 packet forms on the UVD ring, the ring
and IB tests in the bring-up, suspend and resume; a UVD that cannot come up stays off and the GPU runs), the UPLL divider search and
sequence, the IGP UVD clocks through ATOM ComputeMemoryEnginePLL, and the Aruba VCE clock. VCE rings, the relocation checker,
rendering, audio, CRTCs and power management are still open.

State after implementation pass 6 of 6: HDMI and DisplayPort audio (12.6) for every chip: the DCE4 set register by register, Aruba through
RadeonKmsCore's DCE6 set, set up in the start-up and torn down at suspend; `AmdEvergreenAudioTest` checks the exact mode-set sequences
against values worked out from the document. Still open (not reached in the six passes, no other cause): the relocation-path checker
(F9), rendering and the shader backend (G1-G8), the CRTCs and encoders with `display()` (H5, L3), the VCE rings (I4) and power
management (K7-K12). For K7 the wave 1 unit AtomBios (`src/Hardware/GraphicsProcessingUnit/AMD/AtomBios/`, `hardware::amd_atom`,
arch all) has the PowerPlay parser (`AmdAtomPowerPlay`) and the power command tables; RadeonKmsCore has the profile tables
(`AmdRadeonPmProfile`) and the clock-change steps (`AmdRadeonPmChange`). The next pass should build K7 on those (a `needs:` line on
AtomBios), which would also remove the x86-64-only interpreter of R1.

Review after pass 6: the unit check passes clean; 60+ register offsets, fields and sequence steps were checked against the document
(GART values of 9.3/15.8, 10.3/10.4, 9.1/9.2, 12.6, 13.1, 14.1-14.3, 15.6, the SMC window). Fixed in the review: the IH fast routine
could decode records twice when two cores raced for the ring (it walked from a read pointer loaded before it owned the ring; found by
`AmdEvergreenIrqTest`'s two-core case under TSan); the engine models' memory (`tests/FakeAmdEvergreenEngines.hpp`) now stores aligned
dwords atomically as device writes are seen, so `AmdEvergreenDeviceTest` is TSan clean; the instance now takes the interrupt as an
MSI on x86-64 (`allocate_message_line()`, `PciMsi`, IH `RPTR_REARM`), which the earlier passes had listed as an integration request
although the shared layer has it; and it claims and releases the function's DMA (`claim_device_dma`, contract 3.10). Every threaded
test passes under TSan.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Registers companion (all eight sections), GoldenRegisters companion (all five sections), Dpm section 5, main 1.2 | `generate_registers.py` → `AmdEvergreenRegisters.hpp`, `AmdEvergreenTables.hpp` | compiled by every source and test; `AmdEvergreenChipTest` checks the device table against RadeonKmsCore's | complete |
| Constants of the main document that no companion row carries (rv770d.h / r600d.h registers: SMC window, VGA control) | `AmdEvergreenDefs.hpp` | used by the tests below | complete |
| 1.1-1.3, 3.4, 8.1 (names and sizes), 13.1 (UVD chip ids), 7.3 (table choice) | `AmdEvergreenChip.{hpp,cpp}` | `AmdEvergreenChipTest` | complete |
| 6.1 indirect windows, 6.4 READ_REG whitelist | `AmdEvergreenWindows.{hpp,cpp}` | `AmdEvergreenWindowsTest` (threads) | complete |
| 7.3 golden registers, 7.4 HDP surfaces | `AmdEvergreenInit.{hpp,cpp}` | `AmdEvergreenInitTest` | complete |
| 7.2 (max read request), 7.5, 5.3, 9.5 (tile_config) | `AmdEvergreenGpuInit.{hpp,cpp}` | `AmdEvergreenGpuInitTest` | complete |
| 8.1-8.5 firmware loading and the four loaders | `AmdEvergreenFirmware.{hpp,cpp}`, `AmdEvergreenMicrocode.{hpp,cpp}` | `AmdEvergreenFirmwareTest` (truncation and bit flips), `AmdEvergreenMicrocodeTest` | complete |
| 8.3 RLC buffers | `AmdEvergreenRlc.{hpp,cpp}` | `AmdEvergreenRlcTest` (allocation failure at every index) | complete |
| 9.1, 9.2, 12.4 | `AmdEvergreenMc.{hpp,cpp}` | `AmdEvergreenMcTest` | complete |
| 9.3 GART | `AmdEvergreenGart.{hpp,cpp}` | `AmdEvergreenGartTest` | complete |
| 10.3, 10.4 | `AmdEvergreenCp.{hpp,cpp}` | `AmdEvergreenCpTest` | complete |
| 10.2, 10.5, 10.6 (PM4 builders, IB, fence, semaphore, GFX VM flush) | `AmdEvergreenPm4.hpp` | `AmdEvergreenSubmitTest` (exact words) | complete |
| 10.8 DMA engines | `AmdEvergreenDma.{hpp,cpp}` | `AmdEvergreenDmaTest` (exact writes and words; ring and IB tests on the DMA model, `tests/FakeAmdEvergreenEngines.hpp`) | complete |
| 10.1, 10.5, 10.6 ring pointers, scratch and fence sources, `IAmdRadeonCpPackets` | `AmdEvergreenSubmit.{hpp,cpp}` | `AmdEvergreenSubmitTest` (ring and IB tests through RadeonKmsCore's scheduler on the CP model, `tests/FakeAmdEvergreenSubmitBoard.hpp`; lockup) | complete |
| 14, 14.1-14.3, 9.4 (fault decode) | `AmdEvergreenIrq.{hpp,cpp}` | `AmdEvergreenIrqTest` (every source id, overflow, wrap, two cores draining while a producer fills) | complete |
| 10.7 VM-mode checker (GFX opcodes and register whitelist, DMA packet table) | `AmdEvergreenVmCheck.{hpp,cpp}` | `AmdEvergreenVmCheckTest` (every opcode, the 107 registers, truncation at every length, random bit flips) | complete |
| 9.5 tiling and surface layout | `AmdEvergreenSurface.{hpp,cpp}` | `AmdEvergreenSurfaceTest` (hand-worked layouts in every mode, MSAA, stencil plane, codes, constraints, a random sweep) | complete |
| 15.1-15.3, 6.2 (soft-reset read-backs) | `AmdEvergreenReset.{hpp,cpp}` | `AmdEvergreenResetTest` (every status bit on both paths, display hang test, register sequences, PCI reset failures, the policy) | complete |
| 15.4, 15.5, 15.6 | `AmdEvergreenPcie.{hpp,cpp}` | `AmdEvergreenPcieTest` | complete |
| 12.2 (FMT; flip through RadeonKmsCore's scan-out), 12.3, 12.5 (line buffer and DMIF) | `AmdEvergreenDisplay.{hpp,cpp}` | `AmdEvergreenDisplayTest` | complete |
| 12.6 HDMI/DP audio, ACR, AVI, ELD, audio pin | `AmdEvergreenAudio.{hpp,cpp}` | `AmdEvergreenAudioTest` (the exact HDMI-with-audio and DP sequences on Cypress and Barts, every DTO step, deep colour, calculated N/CTS against an independent reduction with the out-of-range count, HDMI without audio, the DCE4.1 DENTIST divider codes, HDMI/DP enables and mute, the shared pin from six threads, refusals: bad encoder, CRTC, an infoframe truncated at every length and with bit flips; Aruba through the DCE6 set's endpoint pair); `AmdEvergreenDeviceTest` (pin off after start and suspend) | complete (no mode set calls it before H5) |
| 12.5 bandwidth, latency, watermarks, priority marks | `AmdEvergreenWatermark.{hpp,cpp}` | `AmdEvergreenWatermarkTest` (a hand-worked 1080p case, a sweep against a double-precision reference, caps and refusals, the register sequences on Barts, Aruba and Sumo, the whole update) | complete (not yet called from a mode set: H5) |
| 13.1 UPLL, IGP UVD clocks, ATOM engine PLL; 13.2 VCE clock; 13.1 UVD ring packets | `AmdEvergreenUvdClocks.{hpp,cpp}`, `AmdEvergreenSubmit.{hpp,cpp}` | `AmdEvergreenUvdClocksTest` (the exact CG_UPLL_FUNC_CNTL sequence, dividers against a search, every failure; ATOM revisions; Palm, Sumo, Aruba clocks; VCE; the packet forms on five chips) | complete; VCE rings open |
| 9.3 GART table in VRAM, 9.4 VM page-table memory and updates | `AmdEvergreenGartTable.{hpp,cpp}` | `AmdEvergreenGartTableTest` (entry encoding, RadeonKmsCore's GART on three chips, flush failure, the VRAM pool with four threads, a VM update executed by the DMA model) | complete |
| 7.1, 7.2, 15.8, 15.6, 17 (INFO facts and state) | `AmdEvergreenDevice.{hpp,cpp}` | `AmdEvergreenDeviceTest` (five chips on `tests/FakeAmdEvergreenBoard.hpp`, where the engines reach memory only through the GART; step order; failure at every step and every allocation; suspend/resume; INFO queries; polling; threads; UVD up on five chips with the UVD model `tests/FakeAmdEvergreenUvd.hpp`, and off for each failure) | complete except the PM and audio steps (their items are open) |
| 4 (BARs), 15.3 config reset, 15.4 link facts, 15.5 capability, 18 steps 1-2 | `AmdEvergreenPci.{hpp,cpp}`, `AmdEvergreenRegistration.{hpp,cpp}` | `AmdEvergreenRegistrationTest` (patterns, BAR sizing, the ROM and a made-up ATOM image whose ASIC_Init posts the card, full start on three chips, failures before the device; the MSI: capability address and data, the line attached and detached, RPTR_REARM, polling without a capability, a message line or an APIC id, a failed start leaving MSI off; DMA ownership claimed and released) | complete; display() open |
| Everything else | - | - | open (checklist) |

## Checklist

Derived from section 18 and from every other section, in bring-up order. `[x]` done and tested; `[ ]` open.

### A. Identification and generated constants
- [x] A1 Family from the PCI device ID (1.2), generated from the document; mobility and IGP flags; cross-check with RadeonKmsCore's table.
- [x] A2 Per-device rules (1.3): Sumo SIMD count, the four Aruba configurations, Devastator/Scrapper golden choice.
- [x] A3 Per-chip configuration (3.4): engines, pipes, SIMDs, backends, GPRs, threads, stack, SX sets, export sizes, contexts, CF
  instructions, FIFO sizes, golden `GB_ADDR_CONFIG`, TCC count; the predicates of 1.1 (DCE4/4.1/5/6.1, Cayman path, UVD, VCE,
  40-bit MC, write-back always on); CRTC count.
- [x] A4 Register constants generated from the Registers companion (sections 1-8).
- [x] A5 Tables generated from the GoldenRegisters companion and Dpm section 5.
- [x] A6 Firmware file names and sizes (8.1); UVD chip ids (13.1).

### B. Register access
- [x] B1 Indirect windows (6.1): CG, PIF PHY0/1, RCU and TN SMC through RadeonKmsCore's pairs; the dGPU SMC SRAM window (byte address,
  `AUTO_INC_DIS`, one lock) with SRAM-limit refusal.
- [x] B2 READ_REG whitelist (6.4), with the DMA1 copy on the Cayman path.
- [x] B3 Posting read-backs (6.2) in every sequence that needs one: interrupt enable (SRBM_STATUS read, J2), the ring WPTR read-back
  (F5), the soft-reset register read-backs (K2, `AmdEvergreenResetTest`) and the flip's low-address read-back (RadeonKmsCore's
  `AmdRadeonScanout::flip`, checked on an Evergreen chip in `AmdEvergreenDisplayTest`).

### C. Initialization
- [x] C1 Golden registers per chip and order (7.3), with the document's apply rule.
- [x] C2 HDP surface registers zeroed (7.4).
- [x] C3 `gpu_init` Evergreen path (7.5 steps 1-24).
- [x] C4 `gpu_init` Cayman-path differences (7.5).
- [x] C5 `tile_config`, render-backend fuse straps (5.3) and `CC_RB_BACKEND_DISABLE` walk, all-disabled rule, backend remap, SIMD
  count, IGP backend-map rule (both senses).
- [x] C6 PCIe maximum read request fix (7.2), through an interface onto the PCI capability.
- [x] C7 Start-up sequence (7.2) and one-time set-up (7.1) as one ordered bring-up with rollback (`AmdEvergreenDevice`). Steps that
  belong to open items are left out and named in the code: PM init (7.1 step 8, K7-K12). UVD (7.2 step 9) joined in pass 5 (I1).

### D. Firmware
- [x] D1 Load PFP/ME/RLC/MC/SMC files through `IFirmwareSource`, size checks, big-endian words (8.1).
- [x] D2 CP microcode load (8.2) for both paths.
- [x] D3 RLC load (8.3): discrete and IGP, Aruba load balancing only with every SIMD active.
- [x] D4 RLC save/restore buffer (8.3).
- [x] D5 RLC clear-state buffer (8.3).
- [x] D6 MC sequencer firmware (8.4): GDDR5 and not-running test, I/O debug table, training wait.
- [x] D7 SMC upload (8.5): reset and clock stop, SRAM clear, big-endian copy with partial dword merge, vectors, start, running test,
  messages, wait for inactive, firmware-header table locations.

### E. Memory
- [x] E1 VRAM sizing (9.1): channel width, channel count, bus width, `CONFIG_MEMSIZE` units, Aruba carve-out offset.
- [x] E2 `mc_stop` / `mc_resume` (12.4), with the DCE5 DP SST stream stop and the EFI CRTC workaround.
- [x] E3 `mc_program` (9.2), with and without AGP; Fusion `MC_FUS_VM_FB_OFFSET`.
- [x] E4 Evergreen GART enable, TLB flush with the failure response, disable (9.3).
- [x] E5 Cayman GART enable (context 0 and contexts 1-7 with the saved bases), flush, disable with the base save (9.3, 15.8).
- [x] E6 VM (9.4): page-directory flush packets of the GFX and DMA rings, the fault interrupt decode (client ids) and clear.
- [x] E7 Tiling and surface layout (9.5): every array mode, 2D parameter choice, stencil plane, constraints.
- [x] E8 GART entry writing through RadeonKmsCore's `IAmdRadeonGartHardware` and the VM page-table memory (`AmdEvergreenGartTable`,
  `AmdEvergreenVramPool`, `submit_vm_update`).

### F. Submission
- [x] F1 Write-back page layout and ring sizes (10.1).
- [x] F2 PM4 packet builders (10.2): headers, CP_DMA copy/clear/GDS load (chunked), SET_APPEND_CNT, PFP_SYNC_ME.
- [x] F3 CP start (10.3): ME_INITIALIZE, release halts, clear state with the default stream, EG extra constants.
- [x] F4 `cp_resume` (10.4) for both paths.
- [x] F5 Indirect buffers (10.5) for both paths.
- [x] F6 Fences, semaphores and the GFX-ring VM flush (10.6).
- [x] F7 VM-mode command checker (10.7): GFX and DMA IBs, the 107-register whitelist.
- [x] F8 DMA engines (10.8): resume, stop, every packet, fence, IB padding, VM flush, page-table updates, ring test.
- [ ] F9 Relocation-path command checker (CommandChecker companion): surfaces, per-register and per-packet rules, DMA rules, safe lists.
- [x] F10 Ring and IB tests through RadeonKmsCore's submission layer.

### G. Rendering and compute (section 11; a 3D device over the CP)
- [ ] G1 Start-of-stream state (11.1, 11.1a) and the GPR allocation modes.
- [ ] G2 Colour buffers, depth/stencil, HTILE (11.2, 11.3).
- [ ] G3 Multisampling (11.4), blend/rasterizer/viewport and scissor workarounds (11.5).
- [ ] G4 Shader stages and the fetch-resource partition (11.6), resources and samplers (11.7), cache flushes (11.8).
- [ ] G5 Compute dispatch (11.9).
- [ ] G6 Shader bytecode (11.10, Opcodes companion): a shader backend for VLIW5 and VLIW4.
- [ ] G7 Queries, conditional rendering, stream-out (11.11); tessellation (11.12); GDS counters (11.13).
- [ ] G8 `graphics::IGraphicsDevice` over the above.

### H. Display
- [x] H1 Primary surface, page flip, FMT dithering (12.2): the surface words and the flip are RadeonKmsCore's `AmdRadeonScanout` (DCE4
  path; the flip sequence is checked here on Cypress), FMT is `program_fmt`.
- [x] H2 Hot-plug detect (12.3).
- [x] H3 Line buffer split, DMIF, watermarks for DCE4/4.1/5 and DCE6.1 (12.5): `line_buffer_adjust`, and `compute_crtc_watermarks`,
  `program_crtc_watermarks`, `bandwidth_update` in `AmdEvergreenWatermark` (integer fixed point; no floating point in kernel code).
- [x] H4 HDMI and DP audio, ACR, AVI, ELD (12.6): `AmdEvergreenAudio` (the DCE4 set on Evergreen, DCE4.1 and DCE5; Aruba handed to
  RadeonKmsCore's DCE6 `AmdRadeonAudio`): both audio DTOs (DCE4.1 DENTIST scaling), ACR (table and calculated N/CTS, out-of-range count,
  deep colour), the AVI infoframe with its quantization range, the audio and VBI packets, deep colour, mute, the HDMI and DP enables
  (DP_SEC_AUD_N base multiple), the ELD on the Azalia pin (speakers, lip sync, descriptors) and the pin's hot-plug enable shared by the
  encoders. Set up at start-up step 13 and torn down at suspend step 1; the mode-set calls wait for H5.
- [ ] H5 CRTCs and encoders through ATOM (RadeonKmsCore's ATOM layer), the display upper interface.

### I. Video
- [x] I1 UVD memory windows, chip id, fence and semaphore forms (13.1) through RadeonKmsCore's UVD block: firmware, buffer, ring in
  the GTT, bring-up with the IB test in the start-up, suspend and resume, every failure leaving UVD off.
- [x] I2 UPLL divider search and sequence (13.1).
- [x] I3 IGP UVD clocks (13.1), through ATOM ComputeMemoryEnginePLL (`AmdEvergreenAtomEnginePll`, crev 2-5).
- [ ] I4 VCE on Aruba: clocks and rings (13.2). The ECLK programming (`set_vce_clocks`) is done and tested; the VCE firmware buffer,
  the two rings and their bring-up through RadeonKmsCore's `AmdRadeonVce` are open.

### J. Interrupts
- [x] J1 IH ring: write pointer, overflow, read pointer (14).
- [x] J2 Source enables and disable (14.1).
- [x] J3 Display acknowledgement (14.2).
- [x] J4 Source-id decode (14.3) and the fast routine / deferred work split.

### K. Power, clocks, thermal, reset
- [x] K1 Hang detection (15.1), with the display hang test.
- [x] K2 Soft reset (15.2).
- [x] K3 PCI configuration reset and the reset policy (15.3).
- [x] K4 PCIe gen 2 (15.4).
- [x] K5 ASPM (15.5).
- [x] K6 Temperature read-out (15.6).
- [ ] K7 Profile method and method selection (15.7).
- [ ] K8 Cypress DPM enable order and state change over the SMC (15.7).
- [ ] K9 BTC state construction, ULV, MC register table, stutter, clock-gating sequences (15.7.1, PowerTables 1, 3).
- [ ] K10 Cayman: firmware header, arbiter sets, SPLL table, power containment, SQ ramping, CAC (15.7.2, PowerTables 2).
- [ ] K11 Sumo/Palm hardware DPM and SMU service requests (15.7.3, 15.7.5).
- [ ] K12 Trinity DPM and SMU messages (15.7.4, 15.7.5).
- [x] K13 Suspend and resume (15.8): idle wait, CP halt with the scratch mask, DMA stop, IH off with the 1 ms wait, display
  acknowledgement, sources off, RLC stop, GART off (Cayman bases saved and restored); resume with the EG-path reset, ASIC_Init, golden
  registers and the start-up, UVD stopped and restarted (I1), the audio pin turned off (H4). The PM steps join with K7-K12.

### L. Upper interfaces and registration
- [x] L1 `AmdEvergreenRegistration.cpp`: the PCI match table, the instance, `start()`/`stop()` with rollback.
- [x] L2 `probe()`: VRAM size and temperature.
- [ ] L3 `display()`.
- [x] L4 INFO values of section 17 (tiling config, backend map, active CU count, pipes, SE count, VA start refusal before Cayman).

## Never run on hardware

Everything. No Evergreen, Northern Islands or Trinity GPU is in the test machines and QEMU emulates none of them. Every register sequence
is checked against `tests/RegisterModel.hpp` models set up from the document; firmware images in the tests are made up.

## Open gaps

| Gap | Cause |
|---|---|
| Golden entries are applied as (old & ~mask) \| value, not RadeonKmsCore's `program_golden` ((old & ~mask) \| (value & mask)) | The GoldenRegisters companion states the rule "clear the mask bits, OR in the value"; the unit follows its document and applies the tables itself. |
| `MC_SEQ_MISC0`, `MC_IO_PAD_CNTL_D0`, `MC_SEQ_SUP_CNTL` and `MC_SEQ_SUP_PGM` are taken from the Cayman section (3) of the Registers companion for BTC too | Section 1 does not list them; 8.4 gives the same offsets for all four chips. |
| SMC window, SMC message and VGA control register offsets are typed by hand in `AmdEvergreenDefs.hpp` | They come from `rv770d.h` / `r600d.h`, which the companions do not cover; the main document gives each offset in the prose (8.5, 12.4). |
| The MC training wait (8.4) ends silently on time-out | As the document says the driver does; what the MC does then is on the document's hardware-test list (19). |
| The Cayman path of `gpu_init` writes no thread or stack resource-management registers | 7.5 lists them only for the Evergreen path; the Cayman-path differences give none, so the unit writes none (an interpretation, to check on hardware). |
| `cp_resume` on the Cayman path checks the CP1/CP2 sizes and writes their registers although no buffer backs them | 10.1/10.4: the radeon driver writes the control, base and pointer registers of all three rings and marks only ring 0 ready; the caller passes the sizes the rings would have. |
| The three registers at 0x15D4, 0x15D8 and 0x15DC written 0 in the Cayman GART enable have no names | 9.3 gives only their offsets. |
| `cp_start` may fail after its first submission | With a ring too small for the 10.3 state stream; the 1 MiB GFX ring of 10.1 always fits it. |
| `CACHE_FLUSH_AND_INV_TS` (0x14) and `CACHE_FLUSH_AND_INV` (0x16) event types are taken from the R600R700 StateRegisters companion | The Evergreen companion writes them as bit ranges ([4:2], [4:1]), which do not give a value. |
| The memory form of the Cayman next-rptr bookkeeping adds 5 + 4 + 8 words | 10.5 gives the scratch form (+3+4) and "+8 on Cayman"; the memory-form sum is derived. Next-rptr values are masked to the ring. |
| DMA PTE_PDE count is 2 dwords per entry, at most 0x7FFFF entries a packet; the flags go into the mask dword | 10.8 gives the packet layout; the count unit is inferred from the 64-bit entries. |
| The DMA VM flush ends with an SRBM_READ of 0x1478 (the poll form) | 10.8 shows both forms; the unit uses the one the document gives for the Cayman path. |
| `DMA_MODE = 1` is written on the whole Evergreen path, Fusion included | 10.8 says "Evergreen/BTC only"; Fusion is read as part of the Evergreen path. |
| The GFX WPTR is read back after the write on the Evergreen path too | From the R600 rule (R600R700.md); 6.2 names it only for Cayman. |
| A refused `IAmdRadeonCpPackets` call (bad argument, constant IB, a VM flush before Cayman, a ring that does not exist) writes nothing and counts in `refused()` | The RadeonKmsCore interface returns `void`; the submission layer sees the missing words through the ring test. |
| The Evergreen semaphore wait uses WAIT_ON_SIGNAL | As on R700 (R600R700.md 10.6); 10.6 does not restate it. |
| `TN_CG_THERMAL_INT_CTRL` (0x738) is accessed through the Trinity SMC window | 14.1 says "SMC space"; the Registers companion lists it among MMIO rows. |
| An IH overflow re-seen at the same write pointer is not handled twice | R600R700.md 14.1 says to set OVERFLOW_CLEAR; the flag may still read as set on the next read of the same pointer. |
| The 107-register VM whitelist is typed in `AmdEvergreenVmCheck.cpp` (92 config offsets; the 15 item-size registers pass as context registers) | 10.7 gives it as prose, not as a companion table the generator reads; `AmdEvergreenVmCheckTest` lists it again from the document and checks that nothing else below 0x28000 passes. |
| A VM-mode packet too short for the dwords its rule reads (COND_WRITE, COPY_DW, CP_DMA, SET_BASE) is refused as truncated | The document says which dwords are checked, not what happens when the packet lacks them; refusing is the safe reading. |
| CP_DMA register checks apply only with source select 0 (SAS) and destination select 0 (DAS) | 10.7 names the register as "SAS, source select 0"; the GDS-load form of 11.13 (DAS with DST_SEL GDS) is therefore not a register write. A register range that wraps past 2^32 is refused (it reaches register 0). |
| Surface layout: non-2D and depth/stencil sanity parameters raise the bank height (then the width) from the stencil tile bytes | 9.5 says the values exist "only so that the sanity check passes"; for a 1D depth/stencil surface the stencil plane needs the raise as well. |
| Surface layout: the levels of a 2D depth/stencil surface that fall back to 1D keep the 2D surface's pitch multiplier | 9.5 gives the multiplier rule per mode of the surface, not per level. |
| Surface layout: 16 samples are accepted only on the Cayman path (colour and depth) | 9.5 gives 16x only for Cayman depth; Evergreen-path chips have 8x at most. |
| The 15.3 clock bypass is SCLK_MUX_SEL = 1 with SCLK_MUX_UPDATE, a 100 ms wait for SPLL_CHG_STATUS, the update bit cleared, and MPLL_MCLK_SEL cleared (skipped on IGPs) | 15.3 names only "the RV770 clock-bypass helper"; the registers and the wait bound are in the Registers companion and RadeonKmsCore.md 7.2, the mux value 1 (bypass) was taken from the reference to resolve the gap. To check on hardware. |
| The PCI configuration reset is the 0x39d5e86b write to offset 0x7c (RadeonKmsCore `power_cycle` constants) through `IAmdEvergreenPciFunction` | 15.3 says "PCI config reset of the function"; RadeonKmsCore's own `pci_config_reset` is limited to SI/CIK, so the unit has its own interface. `AmdEvergreenPciFunction` implements it over `IPciBus`. |
| The BIOS "engine hung" flag is BIOS_SCRATCH_3 (0x1730) bit 29 | AtomBios.md 2 and RadeonKmsCore.md 5.1; typed in `AmdEvergreenDefs.hpp`. |
| `asic_reset` reports failure when the Evergreen path stays hung and the hard-reset option is off | The driver returns success there; the unit says what happened (the BIOS flag stays set, as in the driver). |
| Aruba temperature: value / 8 is an integer division (whole degrees) | 15.6 writes "value / 8 - 49"; the reference truncates. |
| FMT: depths other than 6 and 8 bpc write 0; an unknown depth (0) writes nothing | 12.2 gives 6, 8 and 10 bpc. |
| The PCIe maximum read request is reached through `IAmdEvergreenPcieCapability` | The shared layer has no PCI-capability service in `DriverServices`; `AmdEvergreenPciFunction` implements it over `IPciBus` configuration access. |
| The driver's own buffers (write-back, IH ring, rings, IB pool, RLC buffers) are system memory bound in the GTT at fixed offsets with valid, readable, writable and snooped entries; their bus addresses must be below 2^40 | 9.3 entries hold bits 39:12; the document does not say where these buffers live; system memory through the GART keeps them off the CPU-visible VRAM. A buffer above 2^40 fails the start (out of memory). |
| The GART table, the VRAM scratch page and the VM tables live in a 16 MiB window at the end of the CPU-visible VRAM | Leaves the firmware framebuffer at the start of VRAM alone; the document gives no place. A card that is not posted at bind time has no VRAM size yet, so the window is placed by the BAR0 length then. |
| An IGP keeps VRAM at the base its firmware wrote in MC_VM_FB_LOCATION | R600R700.md 9.1 step 5. |
| The GTT alignment of the driver's buffers is 4 KiB | The GPU page; the document gives none. |
| A TLB flush that fails while the GART is enabled fails the start; failed flushes during later binds are counted (`flush_failures`) | RadeonKmsCore's `IAmdRadeonGartHardware::flush_tlb` returns nothing. |
| The GPU clock counter is RLC_CAPTURE_GPU_CLOCK_COUNT (0x3F40) then LSB 0x3F38 / MSB 0x3F3C | Taken from R600R700.md 8.3; this document does not restate it. |
| Default clocks and the reference clock come from ATOM FirmwareInfo (data table 4: sclk +0x08, mclk +0x0C, reference +0x52) | The INFO clock values need them; a shorter table reports the reference clock as 0 (unknown). |
| The interrupt is an MSI on x86-64 only; AArch64 and RISC-V run by polling (fence waits process the rings) | AArch64 has no message lines (no ITS driver) and RISC-V no external interrupt controller (contract 3.11); a PCI function's legacy INTx line is not in `DriverBindContext` (integration request R2). On x86-64 a function without an MSI capability, or a platform without message lines, polls too. |
| The MSI goes to the boot core (`core_hardware_id(0)`, xAPIC 8-bit destination) and is assumed to survive the 15.3 reset (the 0x7C write) | The document's reset is an ASIC reset that keeps the BARs (CONFIG_MEMSIZE is polled through BAR2 right after it), so the configuration space, the MSI capability included, is taken to stay; to check on hardware. |
| The ATOM interpreter is used on x86-64 only; elsewhere no BIOS is reported and the start stops at its first step | `AtomBios.cpp` is linked into the x86-64 image only; integration request R1. |
| The BIOS comes from the expansion ROM (or, on IGPs, the aperture); ATRM and VFCT are not tried | Both are ACPI objects the bind context does not reach; integration request R3. |
| `virtual_machine` (7.3 posted exception) is always false from the registration | The bind context does not say whether the OS runs under a hypervisor. |
| Pending fences are completed as failed when the engines are halted (stop, suspend, a failed start) | So that no waiter sleeps on a ring that is gone; 15.8 says only that the rings stop. |
| Watermark units: the display clock of the 12.5 formulas is the mode's pixel clock in kHz, yclk and sclk in kHz | 12.5 does not give the units; taken from the reference to resolve the gap. |
| The DCE6 latency adds the driver's DMIF fill term (12288 bytes at the display clock, over 2512) | The document gives the term without its units; the unit uses those of the driver. |
| The DCE6.1 latency/priority pair (`DPG_PIPE_ARBITRATION_CONTROL3`, `DPG_PIPE_LATENCY_CONTROL`) is reached at the CRTC offset; the DCE4/5 `PIPEn_ARBITRATION_CONTROL3`/`PIPEn_LATENCY_CONTROL` pairs at 0x20 per pipe | As 12.5 gives the stride; the reference uses 16 per pipe for the DCE4/5 pair. To check on hardware. |
| The line-buffer vblank lead lines are computed on every DCE generation | 12.5 gives the value without limiting it to one; nothing writes it until the CRTC code (H5). |
| The watermark latency and line time are capped at 65535 ns (the 16-bit fields) | The fields are 16 bits; the document does not say what to do with a larger value. |
| UVD packets: Cypress, Palm, Sumo and BTC use the 2.2 fence and semaphore forms, Cayman and Aruba the 3.1 semaphore | 13.1. RadeonKmsCore's `uvd_version` reports 3.1 for Palm, Sumo and BTC (the windows and chip id are the same in both), so the unit passes the packet form itself (`uvd_packet_form`). |
| Aruba's UVD clocks use the IGP path (CG_DCLK/VCLK_CNTL with ATOM dividers) | 13.1 names Palm, Sumo and Sumo2; Aruba has the same registers and is an IGP. |
| An IGP clock of 0 is passed to ComputeMemoryEnginePLL as 0 (the table's answer is written) | 13.1 does not say how "off" is set on the IGP path. |
| The UVD ring is aligned to 2 words (one register-write pair) | The document gives none; the reference uses none. |
| The 7.2 step 9 UVD resume is part of the step 12 bring-up (RadeonKmsCore's `bring_up` resumes, then starts) | The same writes in the same order relative to the ring start. |
| UVD suspend saves no session state | No sessions are opened by this unit (no video decode interface yet), so the buffer is reloaded from the firmware on resume. |
| A UVD failure (no firmware, buffer, clocks, VCPU, IB test) only disables UVD | As the radeon driver: decode is optional and the rest of the GPU is brought up. A UVD that failed once is not retried on resume. |
| UVD's firmware buffer and the UVD ring must share bits 39:32 with the IB pool | The VCPU takes 32-bit ring and IB addresses with one high byte (UVD_LMI_EXT40_ADDR); a buffer outside that 4 GiB segment leaves UVD off. |
| Audio descriptors: of the sink's descriptors of a type, the one with the most channels is written (the first of equals); every one of the 12 registers is written, 0 for a type the sink lacks, also when it has no descriptor at all | 12.6. RadeonKmsCore's `audio_descriptor_word` stops at the first descriptor of a non-PCM type and its DCE3.2/DCE6 code leaves the registers alone without descriptors; the unit follows its document and has its own word (`dce4_audio_descriptor_word`). |
| Lip sync: 255/255 when the EDID has no latency of the mode's scan (progressive or interlaced) | 12.6. RadeonKmsCore's `audio_lipsync_word` gives 0 there (the DCE6 rule); Aruba keeps that through the DCE6 set. |
| The AVI infoframe is checked (17 bytes, type 0x82, length 13, checksum) and refused otherwise; the quantization range is written into PB3 bits 3:2 (CEA-861 Q1:Q0: 1 limited, 2 full) with a new checksum | 12.6 says the range is set from the colour conversion; the bit position is CEA-861's (the Registers companion's `AFMT_AVI_INFO_Q` [27:26] of INFO0, PB3's bits 3:2). The frame itself is packed by the caller (the shared `Hdmi::avi_infoframe` is linked into BOOTX64 only, like AtomBios.cpp: the H5 code must take it into account, see R1). |
| The DCE4 audio pin is shared: enabled (AUDIO_ENABLED and PIN0..3_AUDIO_ENABLED) while any encoder has a sink with audio, disabled when the last one loses it; a mode set does not need a detect first | 12.6 says only "hot-plug of the audio pin through AZ_HOT_PLUG_CONTROL"; the bits are those R600R700.md 12.3 enables for the codec. |
| The DP DTO source is written as DCCG_AUDIO_DTO_SEL alone (no CRTC select), DTO1_CNTL only gains USE_512FBR_DTO (its other bits are kept) | 12.6 as written. |
| A DP mode set needs the link clock in kHz (`dp_clock_khz`): the DTO module, and the 1.62 Gbit/s test (162000) of the base multiple | 12.6 "module = DP clock", "for a 1.62 Gbit/s link". |
| HDMI mode-set order: mute, ELD (speakers, lip sync, descriptors), DTO, VBI, deep colour, ACR, audio packets, AVI, unmute; DP: ELD, DTO, audio packets, AVI | 12.6 lists the writes without an order; this is RadeonKmsCore's mode-set order (Platform 3.4) applied to the DCE4 registers. |
| The audio format change interrupt (source 44) is not acted on | 12.6 gives no response to it; the event reaches `audio_format`, which ignores it, as before. |
| The VCE rings are not brought up on Aruba | Open item I4 (the firmware file name, buffer and RadeonKmsCore's `AmdRadeonVce` bring-up are not yet wired into the device). |

## Integration requests

### R1: link the ATOM interpreter into the aarch64 and riscv64 images
- File: CMakeLists.txt (the aarch64 and riscv64 kernel image source lists)
- Change: add `src/Hardware/GraphicsProcessingUnit/AMD/AtomBios.cpp` (today in the BOOTX64 list only), then drop the
  `#if defined(__x86_64__)` guards in `AmdEvergreenRegistration.cpp` (`has_atom_bios`, `asic_init`, `clock_info`).
- Why: without the interpreter a card on those machines cannot be posted (ASIC_Init) or its clocks read (FirmwareInfo, engine PLL).
- Without it: on aarch64 and riscv64 no BIOS is reported and the start stops at its first step (`StartStep::Bios`); on x86-64 all
  works. `AmdEvergreenRegistrationTest` (host, which has the interpreter) covers the path the guards enable.

### R2: a PCI function's legacy interrupt line in the bind context
- File: src/Hardware/Driver/DriverRegistry.hpp (`DriverBindContext` or `PciDeviceInfo`)
- Change: add the function's routed INTx line, e.g. `uint32_t intx_line = 0; bool intx_valid = false; bool intx_level = true;
  bool intx_active_high = false;` filled by the PCI bus scan from the platform's routing (ACPI _PRT / the device tree
  interrupt-map).
- Why: AArch64 images have no message lines (no ITS driver), so an Evergreen card there can only interrupt through INTx.
- Without it: on AArch64 the device polls; on x86-64 it uses MSI (done). The device's line path (`AmdEvergreenDeviceSetup::interrupts`,
  `interrupt_line`, `msi = false` for a level line) is tested with `FakeInterruptLines` in `AmdEvergreenDeviceTest`.

### R3: ATRM and VFCT as BIOS sources
- File: src/Hardware/Driver/DriverRegistry.hpp (`DriverServices`) and the kernel's PCI binding code
- Change: an `amd_radeon::IAmdRadeonBiosSources*` (or a narrower `atrm`/`vfct` provider) in the services, backed by the kernel's
  `AmdVbios` (it has both, x86-64 only); `AmdEvergreenPlatform::atrm`/`vfct` forward to it.
- Why: RadeonKmsCore's BIOS order tries ATRM and VFCT before the expansion ROM; laptops (mobility parts, hybrid graphics) often have
  no readable expansion ROM.
- Without it: the BIOS comes from the expansion ROM (and the aperture on IGPs); a board without a ROM fails the start at
  `StartStep::Bios`.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands --test AmdEvergreenChipTest
```

Tests: `AmdEvergreenChipTest`, `AmdEvergreenWindowsTest` (threads), `AmdEvergreenInitTest`, `AmdEvergreenGpuInitTest`,
`AmdEvergreenFirmwareTest`, `AmdEvergreenMicrocodeTest`, `AmdEvergreenRlcTest`, `AmdEvergreenMcTest`, `AmdEvergreenGartTest`,
`AmdEvergreenCpTest`, `AmdEvergreenSubmitTest`, `AmdEvergreenDmaTest`, `AmdEvergreenIrqTest` (threads), `AmdEvergreenVmCheckTest`,
`AmdEvergreenSurfaceTest`, `AmdEvergreenResetTest`, `AmdEvergreenPcieTest`, `AmdEvergreenDisplayTest`, `AmdEvergreenWatermarkTest`,
`AmdEvergreenAudioTest` (threads),
`AmdEvergreenUvdClocksTest`, `AmdEvergreenGartTableTest`
(threads), `AmdEvergreenDeviceTest` (threads), `AmdEvergreenRegistrationTest`. Regenerate the headers with `python3 -I src/Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/generate_registers.py`.

Last check (review after pass 6, `--clean`): `compile x86_64: ok (25 sources, 0 warnings)`, `compile aarch64: ok (25 sources, 0 warnings)`,
`compile riscv64: ok (25 sources, 0 warnings)`, all 24 tests passed, `driver-unit-check: AmdEvergreen passed`.
