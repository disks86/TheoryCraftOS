# AMD Southern Islands and Sea Islands (GFX6, GFX7): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands` (manifest `Driver.unit`, name `AmdSi`, registered as `amd-si`
through `hardware::amd_si::register_amd_si`, built for every architecture) is written from
[docs/Hardware/AMD/SouthernSeaIslands.md](../../AMD/SouthernSeaIslands.md) and its companion files. It links the firmware container
parsers of the wave 1 unit `FirmwarePspSmu` (`needs`). Pass 1 built the bottom of the stack: the generated register, PCI ID, product
name and golden-register tables, chip identification and the per-chip facts of sections 1, 3 and 4, the register access paths of
section 6 (direct, MM_INDEX fallback, every index/data space, the GFX6 ROM pair, the banked selections), the golden-register and MC
I/O tables, the firmware names, variants and both file formats of section 8, the SMC (RAM, upload, start, mailbox, running state),
the temperature of 15.5, the MC microcode load of 8.3 and the memory sizing of 9.7. Pass 5 added the surface layout of 9.8-9.10, PCIe link speed and ASPM (7.3) and BACO. Pass 6 added the rectangle copies of the copy engines (10.8 0x41 / 0x49 / 0x4D, 10.9 sub-opcodes 4 / 5 / 6) and the GFX7 compute queues of 7.9 (MEC start, EOP buffers, MQD, HQD programming, doorbells). Wave 2 pass 1 added the fence driver of 10.4 (per-ring sequence words in the write-back page, signalled from the IH sources, abandonment, the semaphore pool), the CE / DE counter and constant-RAM packets of 10.6, the GFX7 per-VMID GDS / GWS / OA switch, and the RLC buffers of 15.3 (save/restore list, clear-state buffer, CP jump-table buffer, GFX7 gating set-up). Pass 2 added the GFX7 SMU7 firmware header and
the timer reference clock rule (15.5), the posting decisions of 7.1, the MC address map of 7.4, the VM block of 7.5 and 9 (GART, two-level
per-process tables in video memory, TLB flush, faults, VMIDs) and the interrupt handler of section 14 (ring, decode, sources). Wave 2
pass 2 wrote the device bring-up: `AmdSiEngines` runs steps 3 to 11 and 14 of 7.1 on those libraries (golden registers, memory
sizing, PCIe, MC address map and microcode, GART and VM, graphics configuration, RLC with its buffers, the IH on an MSI line or
polled, the SRBM read-error self-test of 18.6, CP microcode and rings, GFX7 MEC and two compute queues, the copy engines, the IB tests
waiting for their fences through the IH), undoes everything in the order of 15.7 on failure, on stop and on suspend, and runs it all
again on resume. `AmdSiDevice` loads the firmware before writing anything, reads the video BIOS and posts the card when needed (D4b), maps
video memory and the GFX7 doorbells, attaches the MSI and hands its interrupts to the engines' deferred work. A chip with a display
engine gets the display half of the MC stop from `AmdSiDisplay` (I1a, over the DisplayCore unit's DCE 6 / DCE 8 register maps, which
the manifest now `needs`), so every chip brings the engines up; a caller may still give its own `IAmdSiDisplayStop`. Wave 3 pass 1
added that display engine (stop / resume, the posting CRTC test, the display interrupts of 14.2 / 14.3) and the line-buffer, DMIF and
watermark programming of 12.1 (`AmdSiDisplayBandwidth`, I1b). Wave 2 implementation pass 2 added clock and power gating (15.1, 15.2: `AmdSiGating`, run in the RLC's gating step of the
bring-up and torn down on stop). Wave 2 implementation pass 4 added the video BIOS (D4b, `AmdSiVbios` over the AtomBios unit, which
the manifest now `needs`): the interpreter's host over the register access and PCI configuration space, every image source of amdgpu's
order the unit can reach (VRAM copy, ROM BAR, ROM port on both generations, disabled ROM; ATRM, VFCT and the platform ROM through the
caller's `IAmdSiPlatformVbios`), FirmwareInfo (reference and boot clocks), the PowerPlay BACO capability, the 7.5 scratch plan, the
interpreter, the full-reset method of 15.6 and the reset before init, ASIC_Init at start and on a resume that lost the post, and VBIOS
SIZE / IMAGE / INFO in `AmdSiInfo`; the GFX7 ROM read through the SMC space (B3b) came with it. Wave 2 implementation pass 5 added the draw side of section 11 (H4a: `AmdSiDraw`, `AmdSiQuery`, `AmdSiDescriptors` over the generated StateRegisters companion): stage programs and rings, raster configuration, every draw form, render targets, the per-context defaults, stream-out, queries, the compression passes and the resource descriptors. Wave 2 implementation pass 6 added the video-engine clocks of 13.2 and 13.3 (I2a: `AmdSiVideoClocks`, the GFX6 UPLL and VCEPLL, the GFX7 dividers from the video BIOS). Wave 2 implementation pass 2 (second series) added the HDMI / DisplayPort audio endpoints of 12.2 (I1c: `AmdSiAudio`, built by the device with the display engine, every endpoint off after start and resume and at suspend and stop) the DPM clock limits and switching rules of section 16 (J5a: `AmdSiDpmLimits`), the GFX6 DPM timing registers of Dpm.md 1.2 (J5b: `AmdSiDpmTiming`) and the GFX6 per-level arithmetic of Dpm.md 1.4-1.7 (J5c: `AmdSiDpmLevels`). Wave 2 implementation pass 3 (second series) added the Kaveri / Kabini / Mullins DPM of Dpm.md section 6 (J5f: `AmdSiKvDpm`, started by the device on the APUs) and the generated SMC messages and table layouts of the Smc companion. A later pass added the watermark clocks of 12.1 from the DPM state (J5g: `AmdSiBandwidthClocks`, `AmdSiDevice::watermark_clocks()`) and the fan and thermal controller of both discrete generations (J5h: `AmdSiThermal`, Dpm.md 4.11 / 5.11). Wave 2 implementation pass 1 (fourth series) added the GFX7 discrete DPM start-up, shut-down, state changes and forced levels of Dpm.md 5.9 (J5e2: `AmdSiCiPower`, started by the device on Bonaire and Hawaii). Wave 2 implementation pass 3 added the GFX6 discrete DPM tables of Dpm.md 1.3-1.9 (J5d2a: `AmdSiSiDpm`). Wave 2 implementation pass 4 (fourth series) added their upload, the GFX6 start-up, shut-down, state changes and forced levels of 15.4 / Dpm.md 4.8 (J5d2b: `AmdSiSiPower`, started by the device on Tahiti, Pitcairn, Cape Verde, Oland and Hainan) and the DPM sensors of the INFO query (`IAmdSiDpmSensors`). Wave 2 implementation pass 6 (fourth series) added the INFO device the bring-up hands over (H4b1: `AmdSiDevice::info()`, the facts of the running engines, the VBIOS image and strings, the sensors of whichever DPM runs, with `AmdSiCiPower` and `AmdSiKvDpm` now sensor sources too) and the device-level runs of both discrete DPM start-ups on boards whose video BIOS has a full PowerPlay table. **Nothing has run on hardware or in QEMU.** The
tests compare the code with register models written from the same document, so they show agreement with the document, not with
silicon.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Registers companion: every register, constant and field (GFX6 and GFX7) | `AmdSiRegisters.hpp` (generated by `generate_tables.py`) | AmdSiChipTest | complete |
| 1.1 PCI IDs, ProductNames companion, GoldenRegisters companion | `AmdSiTables.hpp` (generated by `generate_tables.py`) | AmdSiChipTest, AmdSiGoldenTest | complete |
| 1 chips, 1.2 revisions and memory type, 3 per-chip geometry, 4 bus resources and memory size, 9.7 memory sizing | `AmdSiChip.hpp/.cpp` | AmdSiChipTest | complete |
| 6.1 direct and MM_INDEX access, 6.2 indirect spaces and the ROM pair (GFX6 direct, GFX7 in the SMC space per AtomBios.md 5.2), the ROM lock for the AtomBios unit's port reads, 6.3 banked registers, 6.6 time-outs | `AmdSiRegisterAccess.hpp/.cpp` | AmdSiRegisterAccessTest (threads) | complete against the register model |
| 7.2 golden registers, 8.1 MC I/O tables, 15.3 RLC save/restore lists | `AmdSiGolden.hpp/.cpp` | AmdSiGoldenTest | complete against the register model |
| 8.1 files and variants, 8.2 container, legacy files and sizes, jump tables | `AmdSiFirmware.hpp/.cpp` | AmdSiFirmwareTest | complete (parser with truncation and bit-flip cases) |
| 6.4 SMC mailbox, 8.4 SMC load and start, SMU7 firmware header (Smc companion), 15.5 temperature and timer reference clock | `AmdSiSmc.hpp/.cpp` | AmdSiSmcTest (threads) | complete against `tests/FakeAmdSiGpu.hpp` |
| 8.3 MC microcode load (with the Bonaire quirk) | `AmdSiMc.hpp/.cpp` | AmdSiMcTest | complete against `tests/FakeAmdSiGpu.hpp` |
| 4 video memory through the BAR 0 window: allocator, 32/64-bit access, bounds | `AmdSiVram.hpp/.cpp` | AmdSiPageTablesTest | complete against `tests/FakeAmdSiVram.hpp` |
| 7.5 VM enable and disable, 9.1 space sizes, 9.2 entry format and fragments, 9.4 TLB flush by MMIO, 9.5 faults, GART placement | `AmdSiVm.hpp/.cpp` | AmdSiVmTest | complete against the register model; PRT (9.6) open gap; ring forms of the flush with F6/G |
| 9.1 / 9.2 context-0 GART table and per-process two-level tables, VMID allocation | `AmdSiPageTables.hpp/.cpp` | AmdSiPageTablesTest (threads) | complete; tables read back through the model's own walker |
| 7.1 step 2 posting decisions, 7.4 MC address map | `AmdSiMcMap.hpp/.cpp` | AmdSiVmTest | complete against the register model; the display half is the `IAmdSiDisplayStop` interface, implemented by `AmdSiDisplay` |
| 7.4 steps 3 / 10 / 11 display stop and resume, 7.1 step 2 CRTC test, 14.2 / 14.3 display interrupts (vertical blank / line, page flip, HPD with RX), the DCE version per chip | `AmdSiDisplay.hpp/.cpp` (over DisplayCore's `AmdDisplayRegisterMap`) | AmdSiDisplayTest, AmdSiDeviceTest | complete against a CRTC model (frame counters, vertical blank status): the write order of stop and resume, an already blanked CRTC, every time-out, a second stop, masks, enables, acknowledgements, refusals, threads |
| 12.1 line buffer, DMIF buffers, latency watermarks A / B, DCE 6 priority marks | `AmdSiDisplayBandwidth.hpp/.cpp` | AmdSiDisplayTest | complete against hand values and a floating-point model of the formulas (grid and 4000 random modes), both DCE generations' register writes, the DMIF poll and its time-out, every refusal writing nothing; not called by the device until a mode set exists (I1d) |
| 12.2 audio endpoints: endpoint index/data pairs, pin discovery and assignment, AUDIO_ENABLED, AFMT routing, speaker / lip-sync / descriptors from the EDID, the audio DTOs (DCE 8 DENTIST scaling) | `AmdSiAudio.hpp/.cpp` (routing and DTO source through DisplayCore's `AmdDisplayAudio`) | AmdSiAudioTest (threads; also under `-fsanitize=thread`), AmdSiDeviceTest | complete against an endpoint model (index-then-data per thread, DCE 6 write enable, DCE 8 none): every word by hand and from a parsed EDID with truncation and bit flips, init / attach / detach / shutdown, the mode set of both DCE generations over HDMI and DP, every refusal writing nothing, four threads; not called by a mode set until I1d |
| Dpm.md section 6 Kaveri / Kabini / Mullins DPM through the SMU, Smc companion messages and SMU7_Fusion layouts | `AmdSiKvDpm.hpp/.cpp`, `AmdSiSmcLayouts.hpp` (generated), `AmdSiSmc.cpp` (`write_ram_bytes`, APU RAM), `AmdSiDevice.cpp` (`start_dpm`) | AmdSiKvDpmTest (threads), AmdSiDeviceTest | complete against an SMU model; the UVD / VCE engine hooks (stop, start, clock gating around the power-gating messages) are null until I2c |
| Dpm.md 5.9 / 5.1 GFX7 discrete DPM start-up and shut-down, rail control and voltage tables from the voltage objects, GPIO_Pin_LUT pins, PowerPlay states with PCIe capabilities, state adjustment, level masks, overdrive top level with freeze / unfreeze, forced levels, display gap, UVD / VCE | `AmdSiCiPower.hpp/.cpp`, `AmdSiCiDpm.hpp/.cpp` (`upload_levels`, `set_enabled_masks`, `write_soft_register`, per-rail VDDCI / MVDD control), `AmdSiDevice.cpp` (`start_ci_dpm`) | AmdSiCiPowerTest (threads), AmdSiCiDpmTest, AmdSiDeviceTest | complete against an SMC model: every message and register of the start-up and shut-down in order, the arbiter switch to F1 and back, every start-up failure leaving the SMC stopped, voltage object and PowerPlay truncations and bit flips; the device-level run on a Bonaire board whose video BIOS has the full PowerPlay, PLL, memory-clock and memory-settings tables (AmdSiDeviceTest `test_ci_dpm`: DPM running, the SMC tables, sensors, watermarks, suspend / resume / stop) |
| 12.1 watermark A / B clocks from the DPM state or the current clocks | `AmdSiBandwidthClocks.hpp/.cpp` | AmdSiBandwidthClocksTest, AmdSiDeviceTest | complete against the document; `AmdSiDevice::watermark_clocks()` picks the source; used by the mode set (I1d) |
| Dpm.md 4.11 / 5.11 fan and thermal controller (fan inputs, SMC fan table, start / stop, manual fan control) | `AmdSiThermal.hpp/.cpp` | AmdSiThermalTest (threads) | complete against the document and both SMC fan-table layouts; started by both discrete start-ups (J5e2, J5d2b) |
| Dpm.md 4.10 / 5.6 MC register table of dynamic AC timing (shadows, driver table, special registers, Hawaii sequencer patch, valid mask, SMC_SIslands_MCRegisters and SMU7_Discrete_MCRegisters, uploads and per-level rewrites) | `AmdSiMcRegisters.hpp/.cpp` (BIOS table read by the AtomBios unit's `read_mc_register_table`) | AmdSiMcRegistersTest (threads) | complete against the document: hand values, every bound, 20000 random tables encoded on both layouts and decoded back, SMC RAM read back, every truncation and bit flip of a VRAM_Info 2.1 table; called by the DPM start orders of J5d / J5e2 |
| Dpm.md 4.9 / 5.5 leakage voltages and the patching of the dependency tables (GFX6 and GFX7 discrete) | `AmdSiLeakage.hpp/.cpp` (video BIOS calls of the AtomBios unit) | AmdSiLeakageTest | complete against the document and a reference of the GFX6 patch; called by the DPM start orders of J5d / J5e2 |
| Section 16 DPM clock caps, switching rules, stutter threshold and memory density (Dpm.md 1.1, 1.3 items 1-2) | `AmdSiDpmLimits.hpp/.cpp` | AmdSiDpmLimitsTest | complete against the section 16 table: hand values, every (chip, device 0x6600-0x66FF, revision) for both rule sets against the rows written out again, every display combination, every MC_ARB_RAMCFG value and both widths through the MC_SEQ_IO_DEBUG pair; used by the state adjustment of J5d |
| Dpm.md 4.1-4.8 GFX6 PowerTune (CAC lists, CAC / leakage table, DTE, TDP limits, containment, SQ ramping, enable order) | `AmdSiPowerTune.hpp/.cpp`, generated `AmdSiSiPowerTune.hpp` | AmdSiPowerTuneTest | complete against the document; called by the GFX6 start order and state change (J5d2b) |
| Dpm.md 1.3-1.9 GFX6 discrete DPM tables (state adjustment, levels, states, arbiter sets, SPLL table, ULV, initial / ACPI states, SISLANDS_SMC_STATETABLE) | `AmdSiSiDpm.hpp/.cpp` (GFX6 video BIOS services `AmdSiAtomSiPmBios`) | AmdSiSiDpmTest (threads) | complete against the document and a reference model of 1.3; uploaded by the GFX6 start order (J5d2b) |
| 15.4 / Dpm.md 1.3 and 4.8 GFX6 discrete DPM start-up and shut-down, voltage tables from the voltage objects (GPIO LUT, SVI2 with its pins, MVDD, phase LUT), PowerPlay states (leakage ids, boot patch, ACPI, ULV, AC level), the 13-step state change with UVD / VCE / lane hooks, forced levels, display gap, the arbiter-set copy shared with GFX7, the SENSOR source | `AmdSiSiPower.hpp/.cpp`, `AmdSiMcRegisters.cpp` (`mc_copy_and_switch_arbiter_set`), `AmdSiDpmSensors.hpp`, `AmdSiInfo.cpp` (dpm / SENSOR), `AmdSiDevice.cpp` (`start_si_dpm`) | AmdSiSiPowerTest (threads), AmdSiInfoTest (threads), AmdSiDeviceTest | complete against an SMC model: registers, SMC RAM (state table decoded against `si_build_state_table`, arbiter sets, response times, display values, lane width), message order of the start-up, state change and shut-down, the GFX6 message argument in SMC_SCRATCH0, every start-up failure leaving the SMC stopped, voltage-object and PowerPlay truncations and bit flips; the device-level run on a Tahiti board whose video BIOS has GFX6 PowerPlay states, a VDDC GPIO LUT and the PLL tables (AmdSiDeviceTest `test_si_dpm`: DPM running, sensors, watermarks, suspend / resume / stop) |
| 17 kernel-to-user facts (INFO query: DEV_INFO, READ_MMR_REG, HW_IP, FW_VERSION, TIMESTAMP, MEMORY, VBIOS, SENSOR) and the INFO device the bring-up hands over | `AmdSiInfo.hpp/.cpp`, `AmdSiDevice.cpp` (`info()`, `publish_info()`, `info_facts()`), `AmdSiDpmSensors.hpp` (implemented by `AmdSiSiPower`, `AmdSiCiPower`, `AmdSiKvDpm`), `AmdSiPageTables.cpp` (`AmdSiGart::free_bytes`) | AmdSiInfoTest (threads), AmdSiDeviceTest, AmdSiCiPowerTest, AmdSiKvDpmTest | complete against the AmdgpuCore INFO interface and the device's own state; no render node reaches it yet (H4b2) |
| Dpm.md 1.2 GFX6 DPM timing registers and the display gap | `AmdSiDpmTiming.hpp/.cpp` | AmdSiDpmTimingTest | complete against the document: calculate_u_and_p against its loop (200000 random inputs) and by hand, the exact write sequence with the untouched bits kept, every CRTC mask and slow-select value of a six-CRTC chip, the SMC message and its refusal, GFX7 and bad inputs writing nothing; called by the DPM start-up of J5d |
| Dpm.md 1.4 steps 2-5, 1.5, 1.6 refresh rate, 1.7 entries (GFX6 per-level arithmetic) | `AmdSiDpmLevels.hpp/.cpp` | AmdSiDpmLevelsTest | complete against hand values and a floating-point model of r600_calculate_at (100000 random pairs), the ratio-index formulas at every 50th clock, every refusal; the AtomBIOS divider and memory-PLL calls and the table assembly are J5d's |
| 14.1 IH ring, 14.2 entry and source decode, 14.3 enables and disable-all | `AmdSiIh.hpp/.cpp` | AmdSiIhTest (threads) | complete against an IH model that writes through the GART; attaching the MSI line is the device's (E1b) |
| 10.1 PM4 encoder: headers, padding, register packets by range, start-up packets, IBs, cache flushes, fences, waits, semaphores, WRITE_DATA, HDP flush, CP DMA, 9.4 ring TLB flush, 10.6 CE / DE counters and constant RAM, GFX7 per-VMID GDS / GWS / OA | `AmdSiPm4.hpp/.cpp` | AmdSiPm4Test | complete; every packet checked word by word, overflow at every buffer size |
| 7.7 RLC stop, reset, load and start (GFX6, GFX7, Bonaire DMA status, load balancing) | `AmdSiRlc.hpp/.cpp` | AmdSiCpTest | complete against the register model; the gating step is the `IAmdSiRlcGating` hook (the engines run `AmdSiGating` there) |
| 7.8 CP microcode load (PFP, CE, ME, MEC, Kaveri MEC2) and the halts | `AmdSiCp.hpp/.cpp` | AmdSiCpTest | complete against the register model |
| 7.6 graphics configuration, TileModes companion, RB and CU discovery, 11.3 raster configuration | `AmdSiGfx.hpp/.cpp`, `AmdSiTileModes.hpp` (generated) | AmdSiGfxTest | complete against a banked register model |
| 7.12 clear-state buffer and start-up frames (ClearState and DefaultState companions) | `AmdSiClearState.hpp/.cpp`, `AmdSiContextState.hpp` (generated) | AmdSiClearStateTest | complete; checked against the companions parsed by the test itself |
| 10.4 fence driver: sequence words per ring (GFX6 CP 0-2, GFX7 graphics and two compute queues, both copy engines) in the write-back page, 32-bit words widened against the timeline, IH sources 176 / 177 / 181 / 224 / 244 mapped to rings, abandonment as failed, 10.4 semaphore slots | `AmdSiFence.hpp/.cpp` | AmdSiFenceTest (threads) | complete against a write-back page the test writes as the GPU; signalled from the IH once the device attaches it (E1b) |
| 15.3 RLC buffers: save/restore list (GFX6 base, GFX7 scratch RAM 0x90 and base), clear-state buffer (GFX6 descriptor, GFX7 scratch 0x3D triple), GFX7 CP table (CE, PFP, ME, MEC, Kaveri MEC2 jump tables), GFX7 gating set-up (idle poll, PG delays, always-on CU mask, CU count) | `AmdSiRlcBuffers.hpp/.cpp` | AmdSiRlcBuffersTest | complete; buffers read back through the GART, exact register writes, failure at every allocation; called from the RLC start by the device (bring-up) |
| 15.1 clock gating (graphics MGCG / CGCG with CP and RLC light sleep and CGTS, MC, DMA / SDMA, BIF, HDP, UVD and its dynamic clock mode, VCE 2.0 dynamic and software modes, GFX7 RLC safe mode), 15.2 feature flags of both drivers and the Cape Verde power gating (DMA PGFSM, graphics CGPG, always-on CUs) | `AmdSiGating.hpp/.cpp` | AmdSiGatingTest, AmdSiDeviceTest | complete against the register model; run in the RLC's gating step at bring-up and torn down after the RLC stop; also the reset hook of 15.6 |
| 7.8 ring set-up and start, 10.2 rings, write-back page, 7.11 ring and IB tests | `AmdSiRing.hpp/.cpp` | AmdSiRingTest (threads) | complete against a CP model that runs the rings through the GART |
| 10.8 DMA packets, 10.9 SDMA packets (SdmaPackets companion, SDMA 2.0 differences), 9.3 page-table packets, 9.4 DMA TLB flush, 10.5 SDMA HDP flush | `AmdSiDmaPackets.hpp/.cpp`, `AmdSiSdmaPackets.hpp` (generated) | AmdSiDmaPacketsTest | complete; every packet checked word by word for both generations, with refusals and buffer-size sweeps |
| 7.10 DMA / SDMA bring-up with microcode and soft reset, DMA rings, 7.11 DMA ring and IB tests | `AmdSiDma.hpp/.cpp` | AmdSiDmaTest (threads) | complete against a DMA engine model that runs GFX6 and GFX7 packets through the GART and the video-memory window |
| 15.6 hang detection, reset masks, soft reset, PCI configuration reset; the device's recovery (soft reset, section 7 again, then the full reset of step 1 and section 7 again) | `AmdSiReset.hpp/.cpp`, `AmdSiDevice.cpp` (`recover()`) | AmdSiResetTest, AmdSiDeviceTest (`test_recover`) | complete against the register model and a PCI configuration-space model; gating off is the `IAmdSiResetHooks` hook (`AmdSiGating` implements it); the recovery against the board model (Hainan: nothing hung, a CP hang the soft reset clears, one only the configuration reset clears, one nothing clears; Kaveri: an SDMA hang with no full reset on the APU). Who calls `recover()` when a ring stops moving is the submission path's (H4b2): the kernel's own waits only time out |
| 9.8 tile modes, 9.9 tiled addressing (micro-tile order, tile split, macro tiles, pipe and bank functions, swizzles, mip chains, thick degrade, PRT shapes), 9.10 HTILE / CMASK / FMASK layouts | `AmdSiSurface.hpp/.cpp` | AmdSiSurfaceTest | complete against hand values and a loop model of the alignment rules; every chip table checked for a one-to-one address map; HTILE linear form refused (open gaps). Used by the rectangle copies (G4); not called by the device yet (H4b2) |
| 7.3 PCIe link speed (5 and 8 GT/s, equalisation with the link-control-2 restore) and ASPM (GFX6 PIF PHY and GFX7 forms) | `AmdSiPcie.hpp/.cpp` | AmdSiPcieTest | complete against a PCI configuration-space model (GPU and bridge) and the PCIE / PCIE port / PIF / SMC spaces; run by the engines' bring-up at 7.1 step 5 on discrete cards (`EngineOptions::pcie`, result in `EngineReport::pcie_speed` / `pcie_aspm`; AmdSiDeviceTest `test_error_sources` checks it ran) |
| 10.8 sub-rectangle copies 0x41, 0x49, 0x4D with the width defect; 10.9 sub-window copies 4, 5, 6 with Mesa's GFX7 requirements, the chip edge rules and the linear-access granularity | `AmdSiDmaSubwindow.hpp/.cpp` | AmdSiDmaSubwindowTest | complete; word by word for both generations, every refusal, buffer-size sweeps, and round trips of real chip surfaces (Cape Verde, Tahiti, Pitcairn, Bonaire, Hawaii, Kabini; 1D and 2D; 1 to 16 bytes per element; two slices) through a copy-engine model that moves elements by the 9.9 addresses |
| 11.1-11.10 draw state, draws, render targets, per-context defaults, stream-out, queries, compression passes; 11.6 descriptors; StateRegisters companion (sections 1-6, enumerations) | `AmdSiDraw.hpp/.cpp`, `AmdSiQuery.hpp/.cpp`, `AmdSiDescriptors.hpp/.cpp`, `AmdSiStateRegisters.hpp` (generated) | AmdSiDrawTest | complete against a CP model written from 10.1 / 11.1 with per-SE context registers; every refusal, buffer-size sweeps, random calls; not called by a submission path yet (H4b2) |
| 10.10 GFX6 user command validation: type 0 and type 1 refused, header lengths and truncation, the allowed opcodes per IB kind (CE, graphics, compute), the config-register allow list, register targets in the bodies of WRITE_DATA, COPY_DATA, COND_WRITE, COPY_DW and CP_DMA, the SET_CONFIG_REG / SET_SH_REG / SET_SH_REG_OFFSET ranges | `AmdSiCommandCheck.hpp/.cpp` | AmdSiCommandCheckTest | complete against an independent model in the test, a Mesa-like stream, per-packet cases and 4000 random streams with truncations and bit flips; not called by a user submission path yet (H4b2) |
| 11.5 compute dispatch: program and resource registers, scratch, user data, thread masks per shader engine, border-colour base, DISPATCH_DIRECT / DISPATCH_INDIRECT (ring form and the GFX7 queue form), the workgroup limits and the section-16 register-allocation hang, submission with a fence on a GFX6 CP ring or a GFX7 compute queue | `AmdSiDispatch.hpp/.cpp`, `AmdSiEngines.hpp/.cpp` (`dispatch()`) | AmdSiDispatchTest (threads) | complete; word by word for both generations, every refusal, buffer-size sweeps, board runs on Hainan (CP 0-2) and Bonaire (CP 0, both compute queues), four threads on one ring, ring full then drained |
| 7.9 compute queues: MEC un-halt, CP_CPF_DEBUG, EOP buffers per pipe, MQD (Structures companion, generated), HQD programming in amdgpu's order, dequeue, doorbells (6.5), submission through the shadow and the doorbell (10.2), compute ring test (7.11) | `AmdSiCompute.hpp/.cpp`, `AmdSiMqdLayout.hpp` (generated) | AmdSiComputeTest (threads) | complete against an MEC model with SRBM-banked queue registers that runs the queue on its doorbell; not called by the device yet (with E1b) |
| BACO (Baco companion, 15.6 step 2) for Bonaire and Hawaii | `AmdSiBaco.hpp/.cpp`, `AmdSiBacoTables.hpp` (generated) | AmdSiBacoTest | complete against a BACO_CNTL handshake model; chosen by `full_reset_method()` (15.6 step 1) once PowerPlay runs (J5), with the capability the VBIOS gives |
| 7.1 steps 3-11 and 14 (bring-up in the order of 18), 14 interrupts through the deferred work, 18.6 self-test, 15.7 stop / suspend / resume of the driven blocks | `AmdSiEngines.hpp/.cpp` | AmdSiDeviceTest, AmdSiDevicePumpTest | complete against the board model; step 12's display stop and display interrupts are `AmdSiDisplay`; UVD / VCE are `AmdSiVideo` (I2b, started by the device after the engines, sources 124 / 167 through `IAmdSiVideoInterrupts`) and step 13 (power management) J5; the audio endpoints (I1c) are turned off by the device after the bring-up; clock and power gating (J4) run in the RLC's gating step |
| 13.1 UVD 3.1 / 4.2 and VCE 1.0 / 2.0 (VideoCodecs.md 7.2, 7.5, 9.1, 10, 18), 14.2 sources 124 / 167 | `AmdSiVideo.hpp/.cpp`, `AmdSiPageTables.cpp` (aligned `map_buffer`), `AmdSiEngines.cpp` (the video sink), `AmdSiDevice.cpp` (`start_video`) | AmdSiVideoTest (threads), AmdSiDeviceTest | complete against the engine model; the codec device on top is I2c |
| test model | `tests/FakeAmdSiVideo.hpp`: UVD 3.1 / 4.2 and VCE 1.0 / 2.0 blocks (VCPU boot, key and signature checks, the decode ring's PACKET0 / GPCOM commands and IBs with their messages, the VCE ring's NOP / END / IB / FENCE / TRAP, the IB packets), reading memory through the GART, posting sources 124 / 167, with knobs for every failure | AmdSiVideoTest, AmdSiDeviceTest | written from the documents |
| registration, instance start (identification, posting decision, firmware first, windows, MSI or polling), `IGpuProbe`, suspend / resume | `AmdSiRegistration.cpp`, `AmdSiDevice.hpp/.cpp` | AmdSiRegistrationTest, AmdSiDeviceTest (threads), AmdSiDevicePumpTest (no thread) | complete against the board model; the device builds its own `AmdSiDisplay` unless the caller gives a stop |
| 7.1 steps 1-2 and 4 (video BIOS, posting, reset before init), 15.5 reference clock, 15.6 full-reset method, AtomBios.md 6.1 host, 7.1.1-7.1.3 sources, 7.5 scratch, 7.6 legacy ASIC_Init | `AmdSiVbios.hpp/.cpp`, `AmdSiReset.hpp/.cpp` (`full_reset_method`), `AmdSiDevice.cpp` (`bring_up_vbios`, `boot_reset`, `post_card`) | AmdSiVbiosTest, AmdSiDeviceTest, AmdSiDevicePumpTest | complete against the register, configuration-space and board models and images built from the AtomBios layouts (truncation at every length, 3000 bit-flip images, every allocation failing) |
| test model | `tests/FakeAmdSiBoard.hpp`: a whole card for the device tests: PCI configuration space with the command register and a 64-bit MSI capability, the BARs as register spaces, a posted card with a running MC, a CP that runs the rings and IBs through the GART and turns EOP interrupts into IH entries (181), the GFX7 MEC with banked HQD registers and doorbells, the copy engines (`FakeAmdSiDma`, whose TRAP becomes 224 / 244), the IH ring with its write-back mirror, the SRBM read error (96) for 0xEFC, the MSI raised on `FakeInterruptLines` after every model lock is released, amdgpu firmware files, a display stop | - | - |
| test model | `tests/FakeAmdSiVbios.hpp`: a legacy video BIOS built with the AtomBios unit's image builder (`tests/FakeAmdAtomImage.hpp`): FirmwareInfo 2.2 with chosen clocks, an ASIC_Init that sets `CONFIG_MEMSIZE` and echoes its parameter space, an optional PPLib table with chosen platform caps; the board carries it behind the ROM port (both generations) and, on the APUs, at the start of the carve-out | - | - |
| test model | `tests/FakeAmdSiVram.hpp`: the BAR 0 video-memory window over a byte array (bounds-checked, garbage until written) with a two-level table walker of 9.1 / 9.2 written independently of the driver | - | - |
| test model | `tests/FakeAmdSiDma.hpp`: a DMA / SDMA engine model (ring registers, microcode port, soft reset) that executes the packets of 10.8 and 10.9 and records polls, semaphores, traps and IB placement; `tests/FakeAmdSiFirmware.hpp`: container and legacy firmware files in memory | - | - |
| test model | `tests/FakeAmdSiGpu.hpp`: the 256 KiB register BAR (a `RegisterModel`) with MM_INDEX beyond it, every index/data space of 6.2 with its index width (each with an optional store hook that changes the value kept), the GFX6 ROM pair, the SMC space with auto-increment and read/write hooks, a mailbox that answers after a set number of polls; a test allocator with failure injection | - | - |

The unit drives one PCI function. On GFX6 the registers are BAR 2, on GFX7 BAR 5 (section 4); the window mapped is the 256 KiB of the
address map of section 5.1, since `IPciBus` gives a BAR's base and not its size.

## Checklist

Bring-up order of section 18, with every other section of the document placed where the bring-up needs it. `[x]` done and tested on
the host, `[ ]` open, `[gap]` recorded below as an open gap.

### A. Identification and bus (1, 3, 4, 18.1)

- [x] A1 Generated tables: Registers companion (GFX6 629 rows, GFX7 752 rows), PCI IDs of 1.1 (151, mobility flags, radeon-only and
      amdgpu-only IDs), product names (165), golden, clock-gating, PG, MC I/O and RLC save/restore tables (44).
- [x] A2 Identify by vendor and device ID; chip facts of section 1 (generation, APU, DCE version and CRTC count, UVD and VCE versions)
      and the per-chip geometry of section 3 (SEs, tile pipes, CUs per SH, SHs per SE, RBs per SE, texture channel caches,
      `GB_ADDR_CONFIG`, FIFO sizes, GS vertex table depth).
- [x] A3 Revisions (1.2): internal revision from `CC_DRM_ID_STRAPS`, external revision per chip; product name by device and revision.
- [x] A4 Memory type from `MC_SEQ_MISC0` (GDDR5, DDR3, vendor, revision, the `si58` byte); video memory from `CONFIG_MEMSIZE` with the
      GFX6 both-halves quirk; the video memory range from `MC_VM_FB_LOCATION`; APU carve-out address from `MC_VM_FB_OFFSET`.
- [x] A5 Bus resources (4): register BAR 2 / 5, doorbell BAR 2 on GFX7, framebuffer BAR 0, 40-bit DMA.
- [x] A6 Registration (`amd-si`, every ID of 1.1), instance start: map the register BAR, refuse a device that reads all ones, read the
      identification registers; `IGpuProbe` with name, video memory and temperature; stop, suspend, resume.
- [x] A7 Device bring-up (7.1, 18): `AmdSiDevice::start()` identifies, decides posting (and posts, D4b), loads every
      firmware image before the first write (a machine without the files, before the file system is mounted, is left untouched and the
      start is offered again), maps BAR 0 (or the APU carve-out at `MC_VM_FB_OFFSET`, 256 MiB at most) and the GFX7 doorbells, attaches
      the MSI, and runs `AmdSiEngines::start()` (steps 3-11, 14). Every failure undoes everything (memory, line, MSI, bus mastering,
      engines halted, VM off): AmdSiDeviceTest fails every allocation in turn on Hainan and Bonaire and each hardware step (MC busy, MC
      dead, CP stalled, scratch dropped, fence dropped, DMA stalled, MEC stalled, no interrupts, display that will not stop).

### B. Register access (5, 6, 18.3)

- [x] B1 Direct access, MM_INDEX / MM_DATA beyond the mapped window, one lock.
- [x] B2 Indirect spaces with their own locks and read-backs: SMC (with auto-increment control), PCIE (GFX6 0x30/0x34; GFX7 0x38/0x3C
      with index and data read back), PCIE port (GFX6, 8-bit index, read-backs), PIF PHY0/PHY1 (GFX6), CG (GFX6), UVD context (9-bit
      index), DIDT (GFX7), MC I/O debug; GFX6/GFX7 clock registers through the right space.
- [x] B3 ROM read without the ROM BAR, GFX6 (`ROM_INDEX` 0xA8 / `ROM_DATA` 0xAC, index 0 once, one dword per read).
- [x] B3b ROM read on GFX7: ixROM_INDEX 0xC0600010 / ixROM_DATA 0xC0600014 through `SMC_IND_INDEX_0` / `SMC_IND_DATA_0` under the SMC
      pair's lock (the addresses are in AtomBios.md 5.2 and 7.1.2, a document of this unit's row); `RomLock` holds the same lock for the
      AtomBios unit's own port and disabled-ROM sequences (AmdSiRegisterAccessTest, AmdSiVbiosTest).
- [x] B4 Banked registers: `GRBM_GFX_INDEX` select with broadcast restore, `SRBM_GFX_CNTL` select (GFX7) restored to 0, under a lock.
- [x] B5 Register wait: 1 µs polls up to 100000 (6.6) through `ITimeSource`.

### C. Firmware and power-management controller (8, 6.4, 15.5, 18.3)

- [x] C1 File names per chip and image (8.1), legacy upper-case names, `_mc2` before `_mc`, MC `si58` variant, GFX6 SMC `_k_` and
      `banks_k_2` variants, GFX7 SMC `_k_` variants, Kaveri `mec2`, amdgpu `sdma1`.
- [x] C2 Container format (8.2): common header, size check, gfx / RLC / SMC / MC / SDMA v1.0 type fields; payload words little-endian.
- [x] C3 Legacy files: big-endian words, size validation per image and chip, jump tables of the GFX7 CP images (96 words at 2048 / 4096),
      the format-mix rule, missing-SMC and missing-MC rules.
- [x] C4 SMC RAM access (8.4): big-endian, partial words merged, alignment and limit checks.
- [x] C5 SMC load and start GFX6 (reset, clock stop, MSB-first upload with auto-increment, jump bytes, start, running state, idle wait).
- [x] C6 SMC load and start GFX7 discrete (boot sequence wait, `SMC_SYSCON_MISC_CNTL`, upload at 0x20000, running = clock on and
      `SMC_PC_C` >= 0x20100).
- [x] C7 SMC mailbox (6.4): refuse when not running, message, 100000 polls of 1 µs, GFX6 8-bit and GFX7 16-bit results with the SMU7
      codes, the parameter register, the APU reply parameter.
- [x] C8 Firmware header table addresses, GFX6 (header at 0x10000, the offsets of 8.4 step 3), bounded by the loaded image.
- [x] C8b GFX7 `SMU7_Firmware_Header` at 0x20000 (layout in the Smc companion): `smu7_header_word()` for every field of the header,
      bounded by the loaded image; refused on GFX6 and on the APUs (no SMC image).
- [x] C9 Temperature (15.5): GFX6 `CG_MULT_THERMAL_STATUS`, GFX7 discrete (SMC space), APUs (0xC0300E0C / 8 - 49).
- [x] C10 Timer reference clock rule of 15.5 (`MUX_TCLK_TO_XCLK` gives the 10 MHz TCLK, `XTALIN_DIVIDE` /4, GFX7 APU `GPU_COUNTER_CLK`
      /2), GFX6 direct and GFX7 in the SMC space. The reference clock itself comes from the VBIOS firmware-info table (D4b:
      `VbiosFacts::reference_khz()`).

### D. Memory controller (7.1-7.5, 8.3, 9, 18.4-18.5)

- [x] D1 Golden registers per chip in the order of 7.2, with the mask rule, under the `GRBM_GFX_INDEX` lock and ending at broadcast.
      (Calling it at start-up, after reset and on resume belongs to F3, J1 and J6.)
- [x] D2 MC microcode load (8.3) when the sequencer does not run: reset/enable sequence, I/O table (legacy: from the companion), the
      Bonaire 0x6649 quirk, the payload, run, training-done polls (time-outs do not fail).
- [x] D3 Memory sizing (9.7): channels from `MC_SHARED_CHMAP`, channel width from `MC_ARB_RAMCFG`, row size of 7.6 step 2.
- [x] D4 "Posted" test and reset-before-init decisions of 7.1 step 2 (`card_posted`: CRTC enabled or `CONFIG_MEMSIZE`; `post_action`:
      SMC running on GFX7 discrete, Apple boards with `MC_VM_FB_LOCATION` 0).
- [x] D4b The video BIOS through the AtomBios unit (`AmdSiVbios`): `AmdSiAtomHost` (registers by dword index with MM_INDEX beyond the
      window, no PLL / MC space as on amdgpu, configuration space of 1 / 2 / 4 bytes inside a dword with read-modify-write); amdgpu's
      source order for discrete cards and APUs (AtomBios.md 7.1.1) over the VRAM copy (posted cards), the ROM BAR (sized, decoded,
      copied up to 1 MiB, BAR and command register put back), the ROM port (SI and CIK forms of 7.1.2 under the ROM lock), the
      disabled-ROM sequence of 7.1.3, and ATRM / VFCT / platform ROM through the caller's `IAmdSiPlatformVbios`; open (7.2, 7.3);
      FirmwareInfo (legacy revisions only: usCoreReferenceClock, usMemoryReferenceClock, ulDefaultEngineClock / MemoryClock, the firmware
      revision; refused without a reference clock); the firmware VRAM block (AtomBios.md 9.1); the PPLib platform caps for the BACO
      capability; the 7.5 plan at amdgpu's legacy scratch base 0x5C9, the interpreter (Linux workspace sizing), the S2 / S6 scratch
      set-up; ASIC_Init in the legacy form with the boot clocks. In the device: the VBIOS is read after the firmware files (nothing is
      written before them) and a GPU without one is refused as amdgpu does; `PostAction::ResetAndPost` runs the reset of
      `full_reset_method()` first (APUs none, GFX6 the configuration reset, GFX7 BACO only when PowerPlay runs, so the configuration
      reset until J5); ASIC_Init runs for `Post` / `ResetAndPost`, then the facts are read again (CONFIG_MEMSIZE must be set) and the
      firmware is chosen again when MC_SEQ_MISC0 changed (the si58 variant); resume posts when the 7.1 test says the card lost its post.
      AmdSiVbiosTest (host, ROM BAR, every source on both generations, the orders, load facts, PowerPlay caps, every refusal, every
      allocation failing, truncated and bit-flipped images), AmdSiDeviceTest (posting at start on Hainan, Bonaire and Kaveri, the reset
      before init on Bonaire with the SMC running, no VBIOS, no FirmwareInfo, ASIC_Init missing, a post that does not take, re-posting
      on resume).
- [x] D5 MC address map (7.4): HDP surface slots and register coherency, display "MC stop" and resume through `IAmdSiDisplayStop`,
      MC blackout, `BIF_FB_EN`, idle waits (failure leaves the blackout and resumes the display), VGA lock-out, system apertures,
      `MC_VM_FB_LOCATION`, HDP non-surface, AGP off, VGA renderer off; GART placement in the larger hole beside video memory, 2 MiB aligned.
      The display side of the interface is implemented with I1 (DisplayCore unit's DCE 6 / DCE 8 register maps).
- [x] D6 VM enable (7.5) and disable; context 0 flat GART table (9.2 entry format, fragment field), contexts 1-15 set-up with the 12 fault
      enables and the block size, GFX7 `SH_MEM_*` and SDMA virtual-address registers per VMID, Kaveri `CHUB_CONTROL`.
- [x] D7 TLB flush by MMIO (9.4): HDP flush, `VM_INVALIDATE_REQUEST`, response read.
- [x] D7b TLB flush from a ring: the CP form (WRITE_DATA, `SH_MEM_*` on GFX7, HDP flush, WAIT_REG_MEM, PFP_SYNC_ME) in
      `AmdSiPm4Writer::vm_flush` (AmdSiPm4Test); the DMA form (SRBM_WRITE of the directory and the invalidate) and the SDMA form (with
      the `SH_MEM_*` reset through `SRBM_GFX_CNTL`, the HDP flush and the invalidate poll) in `AmdSiDmaWriter::vm_flush` (AmdSiDmaPacketsTest,
      AmdSiDmaTest). GFX6 DMA has no poll packet (open gaps).
- [x] D8 VM faults (9.5): status decode (protections, client with the Hawaii width, read/write, VMID), address, GFX7 `MCCLIENT` name,
      acknowledge.
- [gap] D8b PRT apertures (9.6): see open gaps.
- [x] D9 Per-process page tables (9.1 sizes and block size by the radeon rule, two levels, fragments up to the 7.5 limit) in video
      memory, built by the unit rather than `PageTableBuilder` (integration request R2); VMID allocation (1-7 graphics, 8-15 compute).
- [x] D10 PCIe link speed and ASPM (7.3) through `IPciBus` and the PCIE spaces, GFX6 and GFX7 forms, amdgpu's link-control-2 restore:
      the upstream bridge, the skips (APU, option, root bus, not PCIe, bridge below 5 GT/s), current-rate test, the 8 GT/s equalisation
      (HAWD on both ends, width renegotiation, 10 rounds stopped by a pending transaction, quiesce / redo, the link-control-2 restore),
      speed control, target speed, initiate and poll; ASPM steps 1-9 for GFX6 (PIF PHY spaces, ramp-up except Oland / Hainan, LS2 exit)
      and GFX7 (SMC-space clocks), writing only what changes. (Calling it from the bring-up belongs to the device, with E1b.)

### E. Interrupts (14, 18.6)

- [x] E1 IH ring set-up (14.1 steps 1 and 3-8) in system memory mapped through the GART, entry decode, overflow handling, read-pointer
      update, re-read loop, write-back mirror, one CPU at a time.
- [x] E1b MSI line through `allocate_message_line()` and `PciMsi` (to the APIC of core 0, or `DeviceOptions::msi_destination`), polling
      when no line attaches (no lines, no MSI capability, `options.interrupts` off): the fast routine only signals `DeferredWork`; its
      thread runs `process_interrupts()` (IH entries, VM faults read and acknowledged, SRBM read errors acknowledged, then the fence words
      of the rings the entries named). Waits block on the fence timelines when a thread delivers, and process the IH themselves otherwise
      (AmdSiDevicePumpTest, kernel stubs). IB tests of every CP ring and copy engine wait for their fence through this path (7.11: a fence
      that arrives without its interrupt does not pass). The RLC starts before the IH (14.1 step 2), bus mastering before the ring.
- [x] E2 Source decode (14.2, every source of both generations) and enables (14.3: CP rings, GFX7 privileged and MEC pipes, DMA / SDMA
      traps, thermal in all three places, SRBM read error and its acknowledgement); disable-all with the HPD polarity kept. Sources
      184 / 185 (privileged register / instruction), GFX7 241 / 247 (SDMA privileged / illegal) and 230 / 231 (thermal) are counted
      by the deferred work with the decoded event kept (`AmdSiEngines::privileged_faults()`, `sdma_illegal_faults()`,
      `thermal_events()`, `last_error_event()`; AmdSiDeviceTest `test_error_sources`, Bonaire and Hainan). Resetting the user context
      that raised 184 / 185 / 241 is the user submission path's (H4b2): no kernel ring raises them.
- [x] E2b SRBM read-error test of 18.6 at bring-up: `SRBM_INT_CNTL` on, a read of 0xEFC (a dword of the SRBM range of 5.1 the
      Registers companion lists for neither generation), source 96 waited for 100 ms through the IH, acknowledged, the enable off again.
      The result is reported (`EngineReport::interrupt_test_passed`), not fatal: the IB tests that follow fail the start when the
      interrupts do not arrive.

### F. Graphics block (7.6-7.9, 15.3, 18.7-18.9)

- [x] F1 RLC stop/reset/load/start GFX6 and GFX7 (7.7), load balancing rule, Bonaire `RLC_DRIVER_DMA_STATUS`.
- [x] F2 CP microcode load (7.8), PFP/ME/CE/MEC, version words for new-format files.
- [x] F3 Graphics block configuration (7.6): HDP surfaces, row size, `GB_ADDR_CONFIG` and its copies, constants table.
- [x] F4 Tile-mode and macro-tile tables (TileModes companion, generated), with the run-time row-size split.
- [x] F5 Render-backend discovery and raster configuration (7.6 step 5, 11.3), shader-array discovery, GFX6
      `SPI_STATIC_THREAD_MGMT_3` bit.
- [x] F6 PM4 encoder for GFX6/GFX7 (10.1, StateRegisters companion section 7), padding rules.
- [x] F7 Graphics ring set-up GFX6 (three rings) and GFX7 (7.8); `ME_INITIALIZE` / MMIO start; write-back page and scratch.
- [x] F8 Clear-state buffer (7.12, ClearState companion) and the radeon default-state lists (DefaultState companion).
- [x] F9 Ring test, IB test with fence and interrupt (7.11, 10.3, 10.4: GFX6 EVENT_WRITE_EOP, GFX7 doubled EOP).
- [x] F10 Compute queues GFX7 (7.9): MEC un-halt and `CP_CPF_DEBUG`, EOP buffers per pipe (Kaveri's second MEC included), the MQD
      generated from the Structures companion and filled from step 4 and the registers' current contents, the HQD programming with
      words 54-85 then 51-53, the dequeue of a queue left active (and before the memory goes back), doorbells (6.5), submission through
      the write-pointer shadow and the doorbell, read pointer from its report, the compute ring test. The MEC pipe interrupt enables are
      E2's (`AmdSiIh`); choosing the queues and calling this at bring-up belongs to the device (with E1b).
- [x] F11 RLC buffers (15.3): the chip's save/restore list in a GART buffer (GFX6 `RLC_SAVE_AND_RESTORE_BASE`; GFX7 the list into
      scratch RAM from 0x90 then the base), the clear-state buffer of 7.12 (GFX6 descriptor at `RLC_CLEAR_STATE_RESTORE_BASE`, GFX7
      scratch 0x3D: address high, low, size), the GFX7 CP table (CE, PFP, ME, MEC and Kaveri's MEC2 jump tables at
      `RLC_CP_TABLE_RESTORE`), the GFX7 gating set-up (`CP_RB_WPTR_POLL_CNTL` idle poll 0x60, `RLC_PG_DELAY`, `RLC_PG_DELAY_2`, the
      always-on CU mask, `RLC_MAX_PG_CU`). Called from the RLC start's gating step by the device (bring-up).

### G. DMA engines (7.10, 9.3, 10.8, 10.9, 18.10)

- [x] G1 GFX6 DMA engine start/stop, packets of 10.8 (WRITE, COPY in word and byte form, IB with the 8-word end rule, FENCE, TRAP,
      SEMAPHORE, SRBM_WRITE, CONSTANT_FILL, PTE generate), splitting of large copies, fills and writes, ring test and IB test.
- [x] G2 GFX7 SDMA start/stop with microcode (UCODE_ADDR, words, version), halt and soft reset, packets of 10.9 and the SdmaPackets
      companion (field table generated, SDMA 2.0 differences applied), POLL_REG_MEM, COND_EXE, TIMESTAMP, HDP flush, ring and IB tests;
      engine 1 only with its firmware (amdgpu `sdma1`) or the shared image.
- [x] G3 Page-table updates through DMA/SDMA (9.3): generate, write and copy forms split to the packet limits, checked by walking the
      tables built in video memory; IB padding with NOPs to 8 words.
- [x] G4 Tiled and sub-window copies: GFX6 0x41 (linear sub-rectangle), 0x49 (linear/tiled, both directions), 0x4D (tiled to tiled)
      with PAL's alignment rules and the width-defect split; GFX7 sub-opcodes 4, 5, 6 with every requirement of 10.9 (field limits,
      16384 edge rules on Bonaire / Kaveri / Kabini, the 16-byte pitch rule, multiples of 4 / bpe, no rotated micro mode, tile split at
      most 4 KiB, the mapped linear range widened to the granularity, the tile-to-tile rounding at the destination's edge); the tiling
      words from the level's TileInfo (H3). 0x08, the broadcast / frame-to-field / tile-unit forms and COPY_STRUCT are not emitted (10.8,
      10.9: unsafe or undocumented; 0x41, 0x49 and 0x4D cover every copy).

### H. Submission and rendering (10, 11, 18.11-18.13)

- [x] H1 Fences, semaphores, HDP flush from rings (10.4, 10.5), CP DMA (10.7), context control and CE (10.6): the packets (earlier
      passes), the fence driver `AmdSiFences` (per-ring sequence words in the write-back page, signalling from the IH sources 176, 177,
      181, 224, 244 per generation, wait with time-out through `FenceTimeline`, abandonment as failed, a pool of 16 semaphore slots),
      the CE / DE counter packets (`INCREMENT_CE_COUNTER`, `WAIT_ON_CE_COUNTER`, `INCREMENT_DE_COUNTER`, `WAIT_ON_DE_COUNTER_DIFF`) and
      `WRITE_CONST_RAM`, `LOAD_CONST_RAM`, `DUMP_CONST_RAM`, and the GFX7 per-VMID GDS / GWS / OA switch with
      `GDS_COMPUTE_MAX_WAVE_ID`. Hooking the IH to the fences is the device's (E1b).
- [x] H2 User command validation for GFX6 (10.10): `check_gfx6_user_commands()` walks a user IB of a given kind (CE, graphics,
      compute) and refuses type 0 and type 1 packets, truncated and over-long packets, opcodes outside the kind's list, and every register
      target outside the allow list (config registers by list, SH registers in their range, context registers allowed), including the
      register destinations in the bodies of WRITE_DATA, COPY_DATA, COND_WRITE, COPY_DW and CP_DMA; the result names the word, opcode and
      register refused. Calling it from a user submission path is H4b2's.
- [x] H3 Surface layout and tiled addressing (9.8-9.10): tile-mode, macro-tile and `GB_ADDR_CONFIG` decode, tile info per generation
      (GFX6 thick degrade, GFX7 tile split), linear-aligned / 1D / 2D / 3D / PRT pitch, height and size alignment, mip chains, the
      degrade to 1D, element address of every array mode (micro-tile index, pipe and bank XOR functions, base and slice swizzles), HTILE
      and CMASK (tiled forms), FMASK formats, layouts and tile indices, PRT tile shapes and indices.
- [x] H4a Draw state and commands (11.1-11.7), stream-out, queries, compression (11.8-11.10), resource descriptors (11.6), as encoders
      over `AmdSiPm4Writer` with the StateRegisters companion generated into `AmdSiStateRegisters.hpp` (sections 1-6 and the
      enumerations): the six graphics stages (program address, RSRC1 / RSRC2 and user data in one SET_SH_REG run, GFX7 RSRC3 with Mesa's
      PS / LS / ES / HS values), VGT_SHADER_STAGES_EN / VGT_GS_MODE / VGT_TF_PARAM (reserved stage values refused), the GS ring sizes and
      item sizes after VS_PARTIAL_FLUSH and VGT_FLUSH, the tessellation ring and off-chip buffers (GFX6 7-bit / GFX7 9-bit buffering,
      Mesa's 8K / Hawaii 4K granularity); the raster configuration per shader engine through GRBM_GFX_INDEX or broadcast, GFX7
      PA_SC_RASTER_CONFIG_1; primitive type (config / uconfig), INDEX_TYPE with swap, NUM_INSTANCES, primitive restart,
      IA_MULTI_VGT_PARAM with the one-SE GFX6 primitive-ID rule and Hawaii's WD_SWITCH_ON_EOP, DRAW_INDEX_2 (GFX6 index buffer at 0
      refused), DRAW_INDEX_AUTO, the indirect draws (SET_BASE, INDEX_BASE, INDEX_BUFFER_SIZE, DRAW_INDIRECT / DRAW_INDEX_INDIRECT) and
      multi draws as single indirect draws, predication bit, the Hawaii VGT_STREAMOUT_SYNC after every draw with stream-out on; the
      colour targets (BASE..ATTRIB and CMASK..CLEAR_WORD1 runs, tile-max pitch and slice, view, INFO and ATTRIB builders), CB_TARGET_MASK /
      CB_SHADER_MASK, the depth target (DB_DEPTH_INFO..DB_DEPTH_SLICE, view, HTILE base and FULL_CACHE, the 11.10 Z / stencil HTILE bits,
      DECOMPRESS_Z_ON_FLUSH from 4 samples); every once-per-context default of 11.7; stream-out configuration, flush (CP_STRMOUT_CNTL,
      SO_VGTSTREAMOUT_FLUSH, wait on OFFSET_UPDATE_DONE), begin from the packet or from the saved filled size, end with the filled sizes
      stored and the sizes cleared, the draw from stream-out (COPY_DATA, USE_OPAQUE); occlusion counting (DB_COUNT_CONTROL of both
      generations, ZPASS_DONE begin / end, the slot with the disabled backends pre-filled, the result over every backend with the valid
      bits), pipeline statistics (sample, start / stop, the 11 counters), stream-out statistics per stream with overflow, timestamps
      (EOP on GFX6 and the GFX7 graphics ring, RELEASE_MEM on GFX7 compute), SET_PREDICATION; the depth fast clear, decompression and
      copy passes, the CB fast-clear elimination and FMASK decompression passes with the CB metadata flushes around them, the fast-clear
      decisions, the flush before texture reads; buffer, image and sampler descriptors with every field checked. AmdSiDrawTest (a CP
      model with per-SE context registers, word-by-word packets, every refusal leaving the buffer untouched, every function swept over
      every buffer size, 20000 random calls). Not yet used by a submission path (H4b2).
- [x] H4b1 The INFO device of section 17 created by the device (`AmdSiDevice::info()`, `publish_info()`): made once the engines run
      (none for a probe) with `InfoFacts` from the bring-up (identity and revisions, MC_SEQ_MISC0 memory facts, MC_ARB_RAMCFG /
      MC_SHARED_CHMAP of the engine report, the 7.6 GFX configuration, the 9.1 VM layout of the options, the 15.5 timer inputs read per
      generation (GFX6 CG_CLKPIN_CNTL / _2, GFX7 APU GENERAL_PWRMGT, GFX7 discrete CG_CLKPIN_CNTL) with the VBIOS reference and default
      clocks, video memory and the CPU-visible window with what the kernel's buffers hold (window less the allocator's free space), the
      GART range less what `map_buffer()` has not handed out (`AmdSiGart::free_bytes()`), the rings of a start that passed every ring and
      IB test); the VBIOS image, strings and firmware revision; the sensors of whichever DPM runs (`AmdSiSiPower`, now also
      `AmdSiCiPower`: CURR_SCLK_INDEX / CURR_MCLK_INDEX of TARGET_AND_CURRENT_PROFILE_INDEX into the DPM tables the SMC runs, and
      `AmdSiKvDpm`: CURR_SCLK_INDEX into the graphics levels, the boot UMA clock; both the SMC's temperature), cleared before DPM stops.
      Suspend marks it not running; each resume counts a loss of video memory (`vram_lost`) and refreshes it; stop releases it first.
      AmdSiDeviceTest `test_info` (Bonaire, Hainan, Kaveri: every fact against the engines and the VBIOS, the queries' memory and counters,
      suspend / resume twice, a probe without one), `test_kv_dpm` / `test_ci_dpm` / `test_si_dpm` (SENSOR through the INFO device on each
      DPM, every level and an index past the tables), AmdSiCiPowerTest and AmdSiKvDpmTest (the sensors before, during and after DPM).
- [ ] H4b2 `graphics_device()` over the GcnShaderIsa unit's GFX6/GFX7 backend and the user submission path (render node reaching
      `AmdSiDevice::info()`, the H2 checker on user IBs).
- [x] H5 Compute dispatch on GFX6 ring 0 and GFX7 MEC queues (11.5): the encoders of `AmdSiDispatch` (preamble with the per-SE
      thread masks, program / resource / scratch / user-data state, direct and indirect dispatch in the ring and the GFX7 queue forms),
      the checks (1 to 1024 threads per group, non-zero grid, 256-byte program alignment, 32-byte indirect arguments on GFX7 queues, the
      register-allocation hang of section 16 above 256 threads on async compute of GFX6, Bonaire and Kabini / Mullins), and
      `AmdSiEngines::dispatch()`, which writes the HDP flush, cache flush, state and dispatch with a fence to the ring asked for, takes no
      fence when it refuses or the ring is full, and keeps per-ring submission order with a lock per ring.

### I. Display, video, audio (12, 13)

- [x] I1a The display half of the MC stop (7.4 steps 3, 10, 11) in `AmdSiDisplay` over the DisplayCore unit's DCE 6 / DCE 8 register
      maps (Dce60 for Tahiti / Pitcairn / Cape Verde, Dce64 Oland, Dce80 Bonaire / Hawaii, Dce81 Kaveri, Dce83 Kabini / Mullins, none
      for Hainan; CRTC offsets from the map, the update locks at the section 12 block offsets): VGA_RENDER_CONTROL and VGA_HDP_CONTROL
      saved, the VGA renderer off, each enabled CRTC blanked at a vertical blank under CRTC_UPDATE_LOCK (an already blanked one left
      alone), a frame waited, the surface and master update locks; resume clears the master update mode, the locks, waits for no
      pending surface update, unblanks under the update lock, waits a frame, restores VGA_HDP_CONTROL, 1 ms, VGA_RENDER_CONTROL. Time-outs
      are counted, not fatal (as in the drivers). The posting test of 7.1 step 2 reads CRTC_MASTER_EN of every CRTC. 14.2 / 14.3:
      vertical blank / line enables (INT_MASK / LB_INTERRUPT_MASK), page flip (GRPH_INTERRUPT_CONTROL), HPD with RX, the polarity set
      from the sense and re-armed after each hot-plug, the acknowledgements of sources 1-6, 8-18 and 42, per-source counters; the engines'
      IH dispatch hands them over. `AmdSiDevice` builds it for every chip with a display, so no chip stays a probe. AmdSiDisplayTest,
      AmdSiDeviceTest (Bonaire without a caller's stop reaches `running`).
- [x] I1b Line buffer, DMIF and watermarks (12.1) in `AmdSiDisplayBandwidth`: the DCE 6 split by the paired CRTC (half / whole,
      DC_LB_MEMORY_SPLIT, one or two DMIF buffers) and the DCE 8 choice by width (LB_MEMORY_CTRL config and size 0x6B0, two or four DMIF
      buffers, two on APUs), off CRTCs set to config 0 / 1 with no buffers; DMIF_BUFFERS_ALLOCATED and the completion poll; the latency
      watermark of the Evergreen 12.5 formulas with the DCE 6 / DCE 8 DMIF request differences in integer bytes-per-ms and ns (A from
      the highest clocks, B the lowest), the line time, both written through the select register (restored), the DCE 6 priority marks
      with PRIORITY_ALWAYS_ON / PRIORITY_OFF; refusals (no display, a bad mode, zero clocks, an unknown channel count) write nothing.
      AmdSiDisplayTest. Called by the mode set of I1d with the DPM clocks of J5 (the current clocks until then).
- [x] I1c Audio endpoints (12.2) in `AmdSiAudio`: the endpoints and streams per chip (Tahiti / Pitcairn / Cape Verde 6, Oland 2,
      Bonaire / Hawaii 7 with 6 streams, Kaveri 7 / 4, Kabini / Mullins 3 / 2, Hainan none), the index/data pair of endpoint i at
      0x5E00 + 0x18 * i under the endpoint lock (DCE 6 writes with AZ_ENDPOINT_REG_WRITE_EN, DCE 8 without), pin discovery
      (PORT_CONNECTIVITY 1 is "not connected"), each encoder given the first connected endpoint no other encoder holds (`attach`, which
      enables it; `detach` disables and frees it; `NoEndpoint` when none is left), AUDIO_ENABLED by read-modify-write, the routing
      (AFMT_AUDIO_SRC_SELECT of the encoder's DIG block, over DisplayCore's `AmdDisplayAudio::route_endpoint`), from the sink's parsed EDID
      (`EdidAudio::Info`) the speaker allocation (5 without a speaker block) with HDMI_CONNECTION or DP_CONNECTION and the other bits kept,
      lip-sync of the mode's scan, the 12 descriptors the drivers write (8 and 12 left alone; the SAD of the type with the most channels,
      the first of equals; descriptor 0 with every LPCM rate as the stereo rates), and the audio clock: the DTO source with the CRTC and
      DTO0 (HDMI) or DTO1 (DP) selected through `AmdDisplayAudio::select_dto`, phase 24000, module = the pixel clock (HDMI) or the DP
      reference clock (DCE 6 at 0x05C0 / 0x05C4; DCE 8 at 0x05B8 / 0x05BC scaled by 100 / the decoded DENTIST_DPREFCLK_WDIVIDER). Every
      argument is checked before a write. `AmdSiDevice` builds it with a usable display engine and turns every endpoint off after start
      and resume and at suspend and stop. AmdSiAudioTest, AmdSiDeviceTest. The call from a hot-plug with an EDID and from the mode set
      is I1d's.
- [ ] I1d Display output: scanout and mode set through DisplayCore (DCE 6 / DCE 8 scanout, the AtomBIOS display tables), then the
      12.1 programme after each mode set.
- [x] I2a Video-engine clocks (13.2, 13.3) in `AmdSiVideoClocks`: the divider search of 13.2 (`search_upll_dividers`, VCO 125000 to
      250000 in steps of 100, factor 16384, mask 0x03FFFFFF, post dividers up to 128 and even above 5, the early stops, the lowest
      score kept, stop at score 0); the GFX6 UPLL sequence for VCLK / DCLK (direct registers) and the VCEPLL sequence for EVCLK /
      ECCLK (SMC space 0xC0030600..) with every step of 13.2: bypass sources and bypass, the zero-clock bypass (VCEPLL also asleep),
      anti-mux, VCO mode, sleep (VCEPLL set then cleared), reset, the control-request handshake (100 polls 10 ms apart, request cleared
      also on time-out), spread spectrum off, feedback / reference / post dividers, the UPLL spare bit at fb_div >= 307200 (none on the
      VCEPLL), the 15 ms waits, the second handshake and the PLL sources (2 / 16) with the 100 ms wait; GFX7 VCLK / DCLK / ECLK
      dividers from the video BIOS (`AmdSiAtomClockDividers`: ComputeMemoryEnginePLL with the default-GPU-clock input, crev 4 / 6 / 7
      post-divider fields) written into CG_VCLK_CNTL / CG_DCLK_CNTL / CG_ECLK_CNTL with the direct-control enable and divider cleared,
      the status polls (ECLK's before and after). Refusals: no UVD (Hainan) / no VCE engine, reference 0, no divider, handshake and
      status time-outs. AmdSiVideoClocksTest (the search against an exhaustive scorer over 1400 target pairs and four references,
      register models of both PLLs that acknowledge the request, every final register value with the bits outside the fields kept,
      the step order and waits, both handshake time-outs, the GFX7 polls and time-outs, the video BIOS source over a fake image
      with crev 4 and 6 tables, a failing and a missing table). Called by the UVD / VCE engine of I2b.
- [x] I2b UVD/VCE engines through the VideoCodecs document (13.1: GART-only buffers, the first 256 MiB segment, the UDEC address
      configuration, IH sources 124 and 167), using I2a's clocks and the VCE gating of J4. `AmdSiVideo.hpp/.cpp`: the platform hooks
      over the register access, UVD 3.1 / 4.2 and VCE 1.0 / 2.0 through the AmdVideo library's sequences, one GART-mapped block per engine
      (power-of-two aligned: one segment; IBs below 4 GiB or AddressRange), the firmware copies (UVD key select, VCE 1.0 signature
      buffer), the boot clocks, UVD 4.2 ungating / gating, the ring tests, the semaphore set-up and the create / destroy IB tests with
      fences, GFX7 VCE MGCG after the start, the IH hook (`IAmdSiVideoInterrupts` in `AmdSiEngines`), and the device's start, stop,
      suspend and resume (`DeviceOptions::video`). AmdSiVideoTest (Tahiti, Bonaire, Kaveri, Oland, Hainan; missing / bad firmware, no
      chip entry, clocks, boot, key and signature rejects, stalled rings, dropped fences, GART above 4 GiB, allocation failures at each
      step and a full GART, a dead device, VCE busy at its stop, interrupt counters from threads), AmdSiDeviceTest `test_video` (the
      traps through the board's IH, suspend / resume, a failing UVD, video off).
- [ ] I2c The codec device (`video_codec()`) over the running engines: decode / encode sessions, idle power-down after 1 s and the
      lowered clocks, the KV DPM engine hooks (`IAmdSiKvEngineHooks`) and the GFX6 DPM video clocks (`IAmdSiSiPowerHooks`). Blocked on
      R8 (AmdVideoRing allocates its own memory and emits bus addresses, which these GART-only engines cannot use).

### J. Reset, power and quirks (15, 16, 18.15-18.16)

- [x] J1 Hang detection from the status registers (15.6, 5.2: GRBM_STATUS, GRBM_STATUS2, SRBM_STATUS, SRBM_STATUS2, the DMA / SDMA
      status registers, VM_L2_STATUS; MC busy alone is no hang), the reset masks of both generations (no MC reset on GFX7 APUs), the soft
      reset (gating hook, RLC stop, CP / MEC / engine halts, MC stop of 7.4, GRBM then SRBM pulses, MC resume). `AmdSiDevice::recover()`
      runs it: the stuck blocks from the registers (plus the caller's), audio / DPM / video / the fast routine stopped, the soft reset
      with the engines' memory still mapped, the engines stopped and section 7 run again through the resume path (posting a card that
      lost its post); when the soft reset could not run, the initialisation failed or a block is still stuck, the full reset of 15.6
      step 1 (DPM is off by then: the configuration reset on the discrete parts, none on the APUs) and section 7 again; still stuck,
      the device stops. AmdSiDeviceTest `test_recover`.
- [x] J2 PCI configuration reset GFX6 and GFX7: the same stops, GFX6's SCLK bypass and SPLL power-down, the APU GMCON save, bus mastering
      off, the magic word at 0x7C, the `CONFIG_MEMSIZE` wait, the GMCON power state machine programme and the restore.
- [x] J3 BACO for Bonaire and Hawaii (Baco companion): the seven tables generated, the board test, enter (skip when in BACO), exit (skip
      when out, the 20 ms regulator rule), the reset's enter-then-exit, SMC accesses through the SMC pair, poll time-outs that stop the
      sequence. The PowerPlay BACO capability comes from the VBIOS (D4b); `full_reset_method()` picks BACO when it is supported.
- [x] J4 Clock gating (15.1) per the feature flags of 15.2 (`gating_features()`, radeon and amdgpu sets): graphics MGCG and CGCG of both
      generations (RLC halted and restored around the SERDES commands, CGTS, CP / RLC light sleep, the GUI-idle bracket with GFX6's
      RLC_STAT wait, GFX7 safe mode when the RLC runs), MC (not on GFX7 APUs), DMA / SDMA with SDMA light sleep, BIF, HDP, UVD with
      its dynamic clock mode, VCE 2.0 (initial set-up, dynamic and software modes); power gating on Cape Verde (DMA PGFSM and
      enable, graphics CGPG set-up and enable, always-on CU mask). The bring-up runs power then clock gating in the RLC's gating step
      (`EngineOptions::clock_gating` / `power_gating` / `gating_driver`), stop() tears them down after the RLC stop, and
      `AmdSiGating` is the `IAmdSiResetHooks` of 15.6. GFX7 RLC graphics power gating: open gap (below). The VCE gating is called
      by the video engine (I2).
- [x] J5a The clock limits of section 16 (`AmdSiDpmLimits`): the Hainan and Oland board caps in the table's row order (a later row
      replaces an earlier one), amdgpu's Oland 0x6611 revision 0x87 row (780 MHz, TDP 32 W / near-TDP 28 W) against radeon's 750 MHz
      (`DpmRules`), the caps applied to every level above them; memory-clock switching off with more than one active display, a
      display above 297 MHz or a short vertical blank, engine-clock switching off on Oland with more than one such display, both off
      while UVD runs (Dpm.md 1.3 item 2); the 0x6819 GDDR5 stutter-threshold quirk (Dpm.md 1.1's 40000 otherwise, 0 without stutter
      mode) with the memory density from MC_ARB_RAMCFG and MC I/O debug register 0xB. AmdSiDpmLimitsTest.
- [x] J5b GFX6 DPM timing registers of Dpm.md 1.2 (`AmdSiDpmTiming`): calculate_u_and_p, CG_BSP (dsp; psp kept for the tables),
      CG_GIT's CG_GICST, the 15 CG_FFCT entries (0x24, then 0x22) and FIR_FORCE_TREND_SEL cleared, CG_TPC, CG_SSP, the display-gap
      defaults (VBI timer fields kept), CG_FTV = VRC, DYN_SPREAD_SPECTRUM_EN with engine spread; at a display change DISP1 / DISP2_GAP
      by the active CRTC count, DCCG_DISP1_SLOW_SELECT kept on an active CRTC or moved to the lowest one, HasDisplay (0x5E) / NoDisplay
      (0x5D) to the SMC; CG_FTV cleared at stop; GFX7 refused. AmdSiDpmTimingTest.
- [x] J5c GFX6 per-level arithmetic (`AmdSiDpmLevels`): the engine-PLL words of 1.4 step 2 from given AtomBIOS dividers (fbdiv in
      64 bits, SPLL_REF_DIV / PDIV_A / SCLK_MUX_SEL / FB_DIV / DITHEN, the spread's CLK_S / SSEN / CLK_V, every field checked), mcFlags,
      the frequency-ratio indices and strobeMode, the DLL state (1.4 steps 3-5); 1.5's aT of neighbouring levels with the fallback,
      bSP, displayWatermark with and without power containment, arbRefreshState, the level-0 deep-sleep flag, watermark_threshold; the
      arbiter refresh rate of 1.6; the SPLL table entry of 1.7 with its fits. AmdSiDpmLevelsTest.
- [x] J5d1 GFX6 PowerTune (Dpm.md 4.1-4.8, PowerTune companion sections 2-4, `AmdSiPowerTune`): the CAC weight / LCAC / override lists,
      the six PowerTune data sets and the 16 DTE sets generated into `AmdSiSiPowerTune.hpp` (`generate_tables.py`, entry counts checked
      against the headings); the 4.1 selection by chip and device id (every row, PL2, DTE from the set or forced on the 0x6798 copy of
      tahiti, max_cu 10 / 8 on the listed Cape Verde ids); the hardware CAC manager of 4.2 (LCAC, override, weights, every entry its own
      read-modify-write, CGIND at 0xC0030000 + offset only below 0xC0040000, MMR by dword index); the CAC table of 4.3 (CAC_WINDOW written
      and read back, WinTime, the voltage range with the 12 % cut and every refusal, Vstep, the 16 x 32 leakage lookup table computed in
      signed 32.32 fixed point with an exp of its own (range reduction by ln 2 in Q62 and the series), leakage / 4 clamped to 0xFFFF and
      stored column 31 - j, R_LL, l2numWin_TDP, lts_truncate_n, SHIFT_N, calculation_repeats 2, dc_cac 0, log2_PG_LKG_SCALE 12, cac_temp,
      T0 60, Tstep 4) into the header's CacConfig and `ticks_per_us` (soft register 0xA8) = xclk / 100; the DTE table of 4.4 (K clamped to
      5, Tdep_count to 16, K - 1 stages with temperature entries, k = 0 refused) and the PL2 rescale (t_split, tdep_count 3, tdep_r[1] =
      2 r[4], tdep_r[2..15] = r[4], data unchanged unless 0 < p2 <= p1); the adjusted TDP limits of 4.5 (both forms, every refusal), the
      DPM2 parameters (TDP, near TDP, safe power * 1000) at the state table's dpm2Params, PAPM when enable_ppm, the `_2` variant from
      near_tdp_limit_adjusted; the per-level containment values of 4.6 (MaxPS with the 99 % pulse skip and the level-0 floor, NearTDPDec
      10, AboveSafeInc 5, BelowSafeInc 20, PwrEfficiencyRatio with the 10 per mille margin) and their 16-byte encoding; SQ ramping of 4.7
      (the five fields, all-ones without ramping, ramping off with a threshold of 0); the 4.8 order (PL2, CAC table, CAC manager, DTE
      table, TDP limits; a failure turns its features off and the rest goes on), CAC enable (CACLongTermAvgEnable dropping LTA when
      refused, EnableCac, EnableDTE) and disable (DisableDTE, DisableCac, CACLongTermAvgDisable), TDPClampingActive / Inactive, the
      video-state exception for disable_uvd_powertune. GFX7 refused. AmdSiPowerTuneTest (threads; every 4.1 row, the generated tables,
      the fixed point against long double over the whole exp range, the leakage and the whole CAC table of every data set against a long
      double reference and 20000 random inputs with every refusal, the DTE and PL2 by hand, TDP / containment / SQ by hand with every
      refusal, the start on a board with the SMC image: tables read back from SMC RAM, the CAC manager's read-modify-writes, each
      missing table address, the messages in order with the SMC refusing each). Called by the start order of J5d2b.
- [x] J5d2a GFX6 discrete DPM tables (Dpm.md 1.3-1.9, Smc companion section 2, `AmdSiSiDpm`): the AC / DC limits from the
      PowerPlay performance state and MaxOnDc; the state adjustment of 1.3 items 1-7 in the document's order (VDDC non-increasing from
      the top, the DC clamps on battery, the dependency-table and board caps, the switching rules of section 16 with UVD and VCE, the
      non-decreasing walk or one clock for all levels, the 4:1 ratio and 150 MHz delta rules, the VCE minimum VDDC, the VDDC-on-SCLK,
      VDDCI / VDDC-on-MCLK and display-clock dependencies, the 200 mV VDDC / VDDCI delta, the DC-compatible flag); one level of 1.4 /
      1.5 (the SPLL words with the GFX6 ComputeMemoryEnginePLL crev 3 / 5 dividers and the engine spread, the MPLL words of step 6 with
      the memory spread's CLKV / CLKS for GDDR5 and DDR3, mcFlags, strobeMode, the DLL, VDDC / VDDCI / MVDD and phase-shedding lookups,
      standard VDDC in both CAC formats, PCIe generation, max CU); a state of 1.5 (DC / UVD flags, the MC slots, the arbiter sets,
      watermarks with and without containment, bSP / pbsp, aT of 1.4 from `AmdSiDpmLevels`, deep-sleep bypass, J5d1's 4.6 / 4.7
      values through `si_apply_level_values`); the arbiter sets of 1.6 and the MC_CG_ARB_FREQ_F1 index word; the SPLL table of 1.7
      (256 entries from 0, all or nothing); ULV of 1.8 (its state, its compatibility test, CG_ULV_CONTROL / PARAMETER and the soft
      registers); the initial and ACPI states of 1.9; the state-table header (thermal protection type, system and extra flags, the
      highest VDDC index, the SMIO patterns and masks) and its soft-register writes, encoded big-endian into the 3012-byte
      SISLANDS_SMC_STATETABLE (static_asserts against the generated layouts). The video BIOS services are `AmdSiAtomSiPmBios`.
      `sclk_params` of J5c now takes an engine clock of 0 (the first SPLL table entry). AmdSiSiDpmTest (threads; the rules at every
      boundary, the adjustment by hand and 20000 random states against a reference model written from the document's items, every
      field of a level and every failure of each BIOS call and field width, the SPLL table entry by entry and a failure leaving it
      untouched, ULV, initial, ACPI and the table by hand and decoded byte by byte, every wrong buffer size, 5000 random facts under the
      sanitizers).
- [x] J5d2b GFX6 discrete DPM start-up and integration (15.4, Dpm.md 1.3 / 4.8, `AmdSiSiPower`): the voltage tables from
      VOLTAGE_OBJECT_INFO (`si_voltage_setup`: VDDC by its GPIO LUT, else SVI2 from the VDDC-on-memory-clock table with the SVD / SVC pins of
      the SVID2 object, else refused; VDDCI by GPIO LUT or SVI2; MVDD by GPIO LUT, an empty one refused; the VDDC phase LUT, dropped when
      empty; `si_apply_voltage_setup` with the phase-shedding check); the PowerPlay states of GFX6 (`si_power_states`: up to five levels,
      the leakage ids of 4.9 replaced through `si_leakage_vddc`, the boot state patched with FirmwareInfo's boot clocks and voltages, the
      ACPI, ULV and AC levels, the highest VDDC, the link width of each state, the UVD defaults of version-1 entries;
      `si_apply_power_states`); the dependency tables patched with `si_patch_dependency_table`; the boot clock registers, the boot link and
      the system's PCIe generations; the start order (`enable`: STATIC_PM_EN, voltage control, the MC register table (dynamic AC timing off
      when it cannot be prepared), thermal protection, the 1.2 timing registers, the firmware load and header, the arbiter F0 -> F1, the
      state table with its soft registers, arbiter sets and ULV registers, the SPLL table, the arbiter index, `si_mc_upload`, PowerTune's
      `initialize()`, the response times, deep sleep, the SMC start, NoDisplay, engine-clock control, GLOBAL_PWRMGT_EN, the digital
      auto-throttle source, the thermal controller; any failure stops the SMC again); the shut-down (`disable`, in the drivers' order, the
      arbiter back on F0 from the set the table's index names); the 13 steps of 4.8 (`set_power_state`: ULV off, restricted levels, the UVD
      clocks before or after by the top engine clock, containment and CAC off, halt, the driver state with the 4.6 / 4.7 level values and
      the watermark threshold, the first CRTC's block values, ULV, `si_mc_update_levels`, the arbiter sets 3 + i, the lane width through
      `IAmdSiSiPowerHooks`, resume and switch, VCE, ULV again when compatible, CAC and containment on, the TDP limits with the SMC halted,
      the forced level again); `force_level` and `display_changed`; the device's `start_si_dpm` (the performance state, the battery one
      without it), `si_power()`, the watermark clocks of 12.1 from the GFX6 state and `stop_dpm`. The BACO choice needs nothing on GFX6:
      15.6 step 1 gives GFX6 the configuration reset whatever PowerPlay does. `AmdSiInfo` dpm / SENSOR through `IAmdSiDpmSensors`
      (`set_dpm_sensors`; `AmdSiSiPower` is one: the level CURRENT_STATE_INDEX names, the SMC's temperature), handed to
      the INFO device with the rest of `AmdSiInfo` by the device (H4b1). The GFX6 SMC takes a message's argument in SMC_SCRATCH0 (`AmdSiSmc::send`). The arbiter-set copy is
      shared with J5e2 (`mc_copy_and_switch_arbiter_set`). AmdSiSiPowerTest (threads; every failure path), AmdSiInfoTest (sensors with
      readers on four threads while the source is swapped), AmdSiSmcTest, AmdSiDeviceTest (Hainan runs the start-up and stops at the board's
      missing PowerPlay table).
- [x] J5e1 GFX7 discrete DPM tables and SMC operations (Dpm.md sections 2 and 5, `AmdSiCiDpm`): the PowerPlay facts (VDDC on SCLK,
      VDDCI / VDDC / MVDD on MCLK, the DC limit (engine and memory clock, VDDC, VDDCI), phase shedding, CAC leakage in both formats, UVD / VCE / SAMU / ACP limits, PowerTune
      revisions 0 and 1, PPM, the fan output sensitivity, the ULV voltage and the ULV class of the states), the default DPM tables and
      the six PCIe levels of 2.2 (Bonaire's first lane count), the SVI2 / GPIO voltage tables with the SIDD values from the CAC table, the
      graphics levels (SPLL feedback divider with DITHEN, the engine spread's CLK_S / SSEN / CLK_V, SclkDid, deep-sleep ids of 2.3 on levels
      0 and 1, phases, watermarks), the memory levels (MPLL words, the memory spread's CLKS / CLKV in 64 bits, strobe, EDC, stutter with its
      display / UVD conditions, the DLL of strobe and non-strobe GDDR5 and DDR3, the Hawaii 0x67B0 / 0x67B1 revision 0 copy), link levels
      with the lane encoding, the ACPI levels, ULV (VID or mV offset), the VCE / ACP (unscaled, section 7) / SAMU / UVD levels with the
      video BIOS post dividers, the arbiter table with the 2.4 Hawaii patch, the boot levels of 5.9, the header fields of 2.5, BAPM (5.3,
      the generated PowerTune defaults `AmdSiCiPowerTune.hpp` of PowerTune.md section 5) and PmFuses (5.2), all big-endian into the
      SMU7_Discrete layouts; the upload into SMC RAM at the SMU7 header's DpmTable (from SystemFlags on, the PID controllers left to the
      firmware), McArbDramTimingTable and PmFuseTable (LPMLTemperatureMin / Max / Reserved kept from the firmware), CG_ULV_PARAMETER;
      ULV, CAC, power containment (DTE / TDC / package limit with the 5.4 limit) on and off, the TDP adjustment, and the UVD / VCE
      DPM sequences of 5.10 with the AC / DC voltage masks, DPM_TABLE_475 boot levels and the memory level 0 mask while UVD runs. The video
      BIOS services are `AmdSiAtomCiPmBios` (ComputeMemoryEnginePLL crev 6, ComputeMemoryClockParam, the internal spread table,
      DynamicMemorySettings with the MC_ARB timing registers read back). AmdSiCiDpmTest (threads; every field of the levels, every failure
      of each BIOS call and multimedia divider, fields beyond their widths, unusable spreads, every truncation and bit flip of the
      PowerPlay table, the SMC RAM read back word by word, every message and argument in order, the SMC refusing).
- [x] J5h The fan and thermal controller of both discrete generations (Dpm.md 4.11 and 5.11, `AmdSiThermal`), the step that J5d's
      and J5e2's start orders run after DPM has started: the fan inputs from the PPLib fan table (formats 1-3, t_max 10900 before format
      2, cycle delay 100000, the format 3 control mode / maximum PWM / sensitivity with 4836 as the default, a fan table turns SMC fan
      control on) and the thermal controller's no-fan bit and pulses; the SMC fan table (fdo_min, both slopes with 16-bit differences,
      temperatures rounded, hysteresis, response limit 5, refresh period = cycle delay * xclk / 1600, fdo_max = duty100, TEMP_SEL) in
      both 36-byte layouts big-endian at the firmware header's FanTable (GFX6 header 8.4, GFX7 SMU7 header), not built (SMC fan control
      off) for a table address of 0, duty100 0, a zero temperature step or an upload the SMC RAM refuses; the start (EDGE_PER_REV =
      pulses - 1, TACH_PWM_RESP_RATE 0x28, the 90..120 degree range clamped to 0..255 with GFX6's DIG_THERM_DPM, the alert masks
      cleared and EnableThermalInterrupt 0x16 / Thermal_Cntl_Enable 0x10A, the fan table with the GFX6 SMC halted and resumed,
      StartFanControl (GFX7 with FAN_CONTROL_TABLE, or FUZZY then SetFanPwmMax with the BIOS maximum when fuzzy control is asked for)
      and the static mode 1 that saves FDO_PWM_MODE / TMIN once); stop (StopFanControl, the default mode back, the alert masked,
      Thermal_Cntl_Disable on GFX7); manual control (percent from FDO_PWM_DUTY held at 100, FDO_STATIC_DUTY refused while the SMC
      controls the fan or above 100 %, a manual mode stops SMC fan control, automatic restarts it or restores the default mode, the mode
      read back, RPM from TACH_PERIOD and the target period for an RPM with the static RPM mode 5). Refusals: APUs, no fan, duty100 0, no
      xclk, no tachometer period, bad mode / RPM / range, each SMC message. AmdSiThermalTest (threads; the fan inputs with every cut and
      bit flip of the fan table, the table by hand and 20000 random inputs against a reference, both byte layouts, the start and stop of
      both generations with every message and argument in order and every field written with the bits around it kept, the table read
      back from SMC RAM, every message refused in turn, an SMC that never goes idle or does not run). Not yet started by a DPM start order
      (J5d, J5e2: the caller passes FanParameters from `fan_parameters_from_powerplay()` and xclk = `timer_reference_khz() / 10`).
- [x] J5i The MC register table of dynamic AC timing for both generations (Dpm.md 4.10 and 5.6, `AmdSiMcRegisters`), which J5d's and
      J5e2's start orders run: step 1 (the 14 live registers into their `_LP` shadows, the six more pairs of 5.6 on GFX7), step 2 through
      the AtomBios unit's `read_mc_register_table` (VRAM_Info 2.1, module from `BIOS_SCRATCH_4` bits 23:16), step 3 (at most 16 registers
      and 16 ranges; a module without a range is refused), step 4 (s0 = the shadow or the register, s1 = the register, dword indices),
      the Hawaii 0x67B0 / 0x67B1 revision 0 sequencer patch of 5.6 on the 125000 / 137500 ranges before the special registers, with the
      `MC_SEQ_IO_DEBUG` write (index 3, data bits 18:16 = 1), step 5 (`MC_SEQ_MISC1`: EMRS and MRS from the live upper halves, bit 8 and
      `MC_PMG_AUTO_CMD` without GDDR5; `MC_SEQ_RESERVE_M`: MRS1; a check for room before each added register), step 6 (the valid mask,
      only valid registers given to the SMC), step 7 (`SMC_SIslands_MCRegisters`: slot 0 the boot level 0 clock's range, 1 range 0, 2 the
      ULV range or 0, 3 + i the state's levels; `seq_index` soft register 0x5C = 1 and the whole table to the header's MC register table;
      `SMU7_Discrete_MCRegisters`: set i for memory level i, the whole table to the SMU7 header's McRegisterTable), step 8 (GFX6 slots 3
      and up only; GFX7 the memory levels' sets after overdrive). Refusals write nothing. AmdSiMcRegistersTest (hand values, every bound,
      the patch on its boards only, 20000 random tables encoded on both layouts and decoded back, SMC RAM read back with the untouched
      slots kept, every header refusal, the whole preparation from a video BIOS with every truncation and bit flip, a failing allocator,
      threads). A failure turns dynamic AC timing off (every level's ACIndex 0): that choice is the start orders' (J5d, J5e2).
- [x] J5j Leakage voltages of both discrete generations (Dpm.md 4.9 and 5.5, `AmdSiLeakage`): GFX6 `si_leakage_vddc` (ids 0xFF01..0xFF04;
      SetVoltage revision 2's maximum VDDC for every id, revision 3's voltage of each id; 0 and the id itself dropped), the 4.9 id test,
      the per-table patch that stops at an id the list lacks and otherwise makes the table non-decreasing from the top, the VCE minimum;
      GFX7 `ci_leakage_voltages` (ids 0xFF01..0xFF08: with the EVV cap GetVoltageInfo's EVV voltage at the engine clock of the
      VDDC-on-engine-clock entry carrying the id, else the die's leakage id and the ASIC_ProfilingInfo bins for VDDC and VDDCI) and
      `ci_patch_leakage` over every table 5.5 names (VDDC on engine and memory clock, UVD, VCE, SAMU, ACP, phase shedding, the DC maximum,
      the CAC leakage vddc; VDDCI on memory clock and the DC maximum VDDCI); the video BIOS calls through `AmdSiAtomLeakageBios` over the AtomBios unit's
      `max_vddc`, `voltage_of_id`, `leakage_id`, `leakage_voltage` and `evv_voltage`. AmdSiLeakageTest (every 16-bit value through the id
      test, 20000 random tables against a reference, both GFX7 paths with every call checked, every table patched, the adapter with no
      interpreter and no tables). Called by the start orders of J5d (before the state adjustment) and J5e2 (before the tables are built).
- [x] J5e2 GFX7 discrete DPM start-up and integration (5.9 start-up order, `AmdSiCiPower`): the rail control of VDDC, VDDCI and MVDD from
      VOLTAGE_OBJECT_INFO 3.1 (GPIO LUT first, then SVID2; no object clears the VDDCI / MVDD caps), the GPIO voltage tables with their SMIO
      patterns and masks (the eight / four highest entries, a pattern or mask past 8 bits refused), the SVI2 tables from the dependency
      tables, the GPIO_Pin_LUT pins (VR hot, AC/DC, PCC; the REGULATOR_HOT and HARDWAREDC caps), the PCC field of CNB_PWRMGT_CNTL, the
      PowerPlay states (boot patched with the boot clocks and link, battery and performance, two levels each, PCIe generation clamped to
      the system's, lanes from the table else the boot link) and the PCIe capability ranges they give; the start-up: VOLT_PWRMGT_EN,
      spread spectrum, thermal protection held off, CG_SSP, the display gap, the voltage controller defaults, the SMC load, the arbiter
      timings F0 to F1, the tables (J5e1) and the arbiter index, the MC register table (J5i) when dynamic AC timing applies, the SMC start
      and its interrupts-enabled wait, the VR hot interrupt, NoDisplay, ULV, deep sleep, GLOBAL_PWRMGT_EN / DYNAMIC_PM_EN, the
      voltage-change time-out soft register, BIF_LNCNT_RESET, Voltage_Cntl_Enable, DPM_Enable, MCLKDPM_Enable with the MC CAC and LCAC
      sequence, PCIeDPM_Enable, CAC, DTE / TDC / package power containment, power level 0, the digital thermal event source, the thermal
      protection setting and the fan and thermal controller (J5h); the shut-down in the reverse order (UVD off, thermal, containment, CAC,
      spread, DPM disables, deep sleep, ULV, controller defaults off, ResetToDefaults, SMC stop, the arbiter back on F0 from the set
      SMC_SCRATCH9 names); state changes (the adjustment of 5.4 with the DC clocks, more than one display and short blanks, VCE; the
      overdrive top level replacing the table's with SCLK / MCLK freeze and unfreeze around the level upload, the memory levels rebuilt
      when the display count changes, the MC register sets rewritten on a memory overdrive, VCE following the state, the level masks of the
      state's range with later duplicate PCIe levels dropped, UVD keeping memory level 0 off); forced levels (high / low / auto through
      PCIeDPM_ForceLevel and single-level masks, confirmed in TARGET_AND_CURRENT_PROFILE_INDEX(_1)); the display gap programme
      (CG_DISPLAY_GAP_CNTL / CNTL2, PreVBlankGap, VBlankTimeout, HasDisplay / NoDisplay); and `AmdSiDevice` building the inputs (PowerPlay,
      leakage patch, voltage objects, pins, options, FirmwareInfo boot values, the clock registers, memory facts, the PCIe boot link and the
      system's link speed through the upstream bridge, the MC register table, the thermal type and fan) and starting it on Bonaire / Hawaii,
      then the performance state; `stop()` and suspend shut it down, `watermark_clocks()` takes the current state's levels, a failure
      leaves the card at the firmware's clocks with `dpm_status()` naming it. AmdSiCiPowerTest (threads; every helper by hand, voltage
      objects and PowerPlay states with every truncation and bit flip, the full message and register order of start-up and shut-down, every
      start-up failure with the SMC stopped afterwards, the options off, the MC table, overdrive, display counts, forced levels and their
      time-out, the display gap, UVD / VCE) and AmdSiDeviceTest (Bonaire stops at its BIOS without a PowerPlay table, Hainan says GFX6 DPM is
      not implemented).
- [x] J5f Kaveri / Kabini / Mullins DPM through the SMU (Dpm.md section 6, `AmdSiKvDpm`): the platform facts of IntegratedSystemInfo
      1.8 (VID mapping, engine-clock list, NB P-states, NB DPM and DFS bypass, HTC limits), the PowerPlay tables (VDDC on SCLK, UVD, VCE
      with its states, SAMU, ACP; at most 8 entries each, as the SMU7_Fusion table holds), the 6.1 options (BAPM, the subsystem quirks),
      the graphics levels of 6.3 (VID conversion, deep-sleep divider, DFS bypass codes, the engine-PLL post divider from the video BIOS)
      written big-endian into the SMU7_Fusion_DpmTable in SMC RAM (APU SMU RAM to 0x40000, firmware header at 0x20000), the UVD / VCE /
      SAMU / ACP level tables and boot levels, the start-up order of 6.2 (CG_FTV_0, the activity monitor of SCLK_PWRMGT_CNTL, the
      threshold bytes, ULV, GLOBAL_PWRMGT_EN, DPM_Enable, CAC, the ACP boot level, BAPM), late enable (thermal range into
      CG_THERMAL_INT_CTRL, ACP / SAMU / VCE / UVD gated), disable in its order, the state adjustment and valid range of 6.4, the
      Kabini / Mullins and Kaveri state-change sequences, forcing high / low / auto through SCLKDPM_GetEnabledMask, the NB DPM of 6.5 and
      the power-gating messages. The SMC message numbers and table layouts are generated from the Smc companion
      (`AmdSiSmcLayouts.hpp`, `generate_tables.py`; they serve J5d / J5e too). `AmdSiDevice` starts it on the APUs after the engines
      (IntegratedSystemInfo, the PowerPlay tables, the performance state or the boot state) and stops it before suspend and stop; a
      failure leaves the firmware's clocks and is reported by `dpm_status()`. AmdSiKvDpmTest (threads: an SMU model answering the
      mailbox and the enabled mask, every message and argument checked in order, the table bytes read back big-endian, every
      truncation and bit flip of the PowerPlay table, 50000 random level tables and states against a valid-range reference written from 6.4) and
      AmdSiDeviceTest (Kaveri with the tables, an SMU that refuses, a video BIOS without them, a discrete card, DPM switched off).
- [x] J5g The watermark A / B clocks of 12.1 (`AmdSiBandwidthClocks`): watermark A from the highest DPM state's engine and memory clock,
      B from the lowest, 10 kHz times 10 to kHz (refused when the kHz value leaves 32 bits), into I1b's `BandwidthInputs`
      (`bandwidth_inputs()`); the sources: a state's levels (first and last), the APUs' adjusted state (`AmdSiKvDpm::snapshot()` under its
      lock) with the boot UMA clock for both memory clocks (the APUs have no memory-clock levels: the only system-memory clock the platform
      facts give), the GFX7 discrete DPM tables (the lowest and highest enabled engine and memory level), and without DPM the current
      clocks (the video BIOS's default engine and memory clocks ASIC_Init set). `AmdSiDevice::watermark_clocks()` picks the source: the
      APU DPM while it runs, the GFX6 (J5d2b) and GFX7 (J5e2) discrete DPM's current state while it runs, else the video BIOS clocks, ZeroClock for a probe. Refusals write nothing. AmdSiBandwidthClocksTest (the 32-bit boundary, every refusal, every KV
      level count and the counts past it, enabled levels at both ends of the CI tables and a count past the array, 20000 random level sets
      and CI tables against a reference, watermark B never below A through compute_watermark on both generations) and AmdSiDeviceTest
      (Kaveri with DPM running, suspended, a discrete card, a probe). The caller with a mode is I1d.
- [x] J6 Suspend and resume (15.7) of the driven blocks: suspend abandons every fence as failed, masks every source and turns the IH off,
      halts CP / MEC (queues dequeued) / DMA, stops the RLC, turns the VM off, gives every buffer back (video memory is assumed lost) and
      bus mastering as it was; resume re-reads the facts, runs ASIC_Init when the card lost its post (D4b), and runs 7.1 again from the golden
      registers, IB tests included (AmdSiDeviceTest on Hainan and Bonaire). Power management and display state are J5 and I1.
- [x] J7 Kernel-to-user facts of 17 through the AmdgpuCore unit's INFO interface: `AmdSiInfo` is the `IAmdInfoDevice` and the
      READ_MMR_REG `IReadMmrSource` over a snapshot (`InfoFacts`) the device hands over after the bring-up and each resume. DEV_INFO:
      family SI / CI / KV, internal and external revision, SE / SH counts, enabled RB mask and RB count, CU bitmaps per SE / SH, the
      always-on CUs (first two per SH) and their mask, CE RAM size (GFX7), memory type (MC_SEQ_MISC0) and bus width (9.7), the 9.1 VM
      size and the 7.5 fragment limit, the 15.5 timer clock, the default clocks, the GCN constants (wave 64, 256 VGPRs, 8 contexts,
      CUs per SH, TCCs, GS table depth). READ_MMR_REG: an allow list per generation (GB_ADDR_CONFIG, MC_ARB_RAMCFG, the 32 tile words and
      on GFX7 the 16 macro-tile words, the 5.2 status registers of each generation) and the banked CC_RB_BACKEND_DISABLE,
      GC_USER_RB_BACKEND_DISABLE and PA_SC_RASTER_CONFIG read under the GRBM_GFX_INDEX selection (broadcast restored). HW_IP_INFO /
      COUNT: GFX (6 / 7) and DMA (1.0 / SDMA 2.0, two engines) valid while the engines run, with the rings that passed their tests; UVD
      and VCE listed but not valid (zeros, EINVAL for the count) until I2. FW_VERSION from the loaded images (8.2 versions, engine 1's
      own SDMA image or the shared one). TIMESTAMP: RLC capture, then LSB / MSB under a lock. The queries of parts that do not run yet
      answer as the reference does without them (SENSOR ENOENT with DPM off, no CRTC, no codec table, no VBIOS / ATOM context, no RAS,
      no GDS partition) (AmdSiInfoTest, through `amd_info_ioctl`, with readers on four threads while the snapshot is replaced). VBIOS
      SIZE / IMAGE (from an offset, EINVAL past the end) / INFO (name, part number, version string, date, FirmwareInfo revision) from
      `set_vbios()`, empty and zeros without a VBIOS (AmdSiInfoTest). The device creates and feeds it (H4b1); reaching it from a render
      node belongs to the user submission path (H4b2).

## Never run on hardware

Everything. No GFX6 or GFX7 card or APU is attached to the test machines, and QEMU emulates none of these chips. The unit is
validated against `tests/FakeAmdSiGpu.hpp` and the register models in the tests, written from the document. On x86-64 the kernel
reaches the unit through `GpuPool::bind_native_drivers()` for an AMD adapter its own table leaves without a driver (once the unit is
listed); on the other architectures through `DriverHost::bind_pci` when a PCI host is wired there.

## Open gaps

| Gap | Cause |
|---|---|
| The register BAR is mapped as 256 KiB, the size of the address map of 5.1 | `IPciBus` gives no BAR size; registers past the mapped window go through MM_INDEX, which is what the drivers do |
| The `MM_INDEX` pair, `CC_DRM_ID_STRAPS`, `ROM_INDEX` / `ROM_DATA`, the GFX6 PCIE pairs and other registers named only in the main document are typed from the main document in `AmdSiRegisterAccess.hpp` / `AmdSiChip.hpp` | The Registers companion does not list them |
| `CG_VCLK_CNTL` / `CG_VCLK_STATUS` (13.3) are written with the field layout of `CG_DCLK_CNTL` / `CG_DCLK_STATUS` (divider bits 6:0, direct-control enable bit 8, status bit 0) | The Registers companion lists the two VCLK registers without fields; 13.3 programs both clocks "the same way" |
| The VCEPLL's `RESET_ANTI_MUX` (13.2, `CG_VCEPLL_FUNC_CNTL_5`) is taken as bit 9, the UPLL's bit | 13.2 names the field without a bit for the VCEPLL; the companion lists `CG_VCEPLL_FUNC_CNTL_5` without fields |
| SMC RAM limit: `write_ram()` and the word accessors accept addresses below the end of the loaded image | 8.4 says "below the SRAM limit taken from the firmware" without saying where the firmware gives it; the end of the image is the narrowest safe bound |
| `godavari_golden_registers` (Mullins) has an entry at 0x98302, unaligned and beyond the register window | The companion keeps the Linux table as it is; the unit applies it as written, through MM_INDEX (3 accesses), as the Linux drivers do. Tested in AmdSiGoldenTest |
| `hawaii_io_mc_regs` has 22 pairs, not the 36 that 8.1 says the tables have | The companion's table; the unit writes the 22 the companion lists |
| 15.5 `CTF_TEMP` clamp: "bit 9 of the field" can never be set in a 9-bit field, so the 255 clamp never triggers | Implemented as the document gives it (`decode_thermal_status`) |
| Kabini external revision for internal revisions above 2 is 0 | 1.2 lists revisions 0 to 2 only |
| loongarch64 compile shows 102 warnings (two per source, 51 sources), all "triple-implied ABI conflicts with provided target-abi 'lp64s'" | The toolchain flags of build-loongarch64 (two per source), not the unit's code; x86_64, aarch64 and riscv64 compile with 0 warnings |
| VM context-0 fault default and `INTERRUPT_CNTL2` are given the bus address of a system dummy page | 7.5 and 14.1 name "the dummy page" without saying whether it is in video or system memory; both Linux drivers use a system page, so the unit does the same |
| `MC_SHARED_BLACKOUT_CNTL` blackout mode is written to bits 2:0 | 7.4 names the field (mode 1) without its position, and the Registers companion does not list the register's fields |
| The display stop does not clear CRTC_MASTER_EN nor rewrite the surface addresses (EvergreenNorthernIslands.md 12.4 step 4 and the resume's address writes) | Section 7.4 asks only for blanking; the MC map keeps the firmware's framebuffer location (7.4 step 6), so the scanout addresses stay valid |
| CRTC_UPDATE_LOCK (0x6ED4), CRTC_MASTER_UPDATE_LOCK (0x6EF4), CRTC_MASTER_UPDATE_MODE (0x6EF8) and VGA_RENDER_CONTROL bits 17:16 are taken from EvergreenNorthernIslands.md 12.4 and AtomBios.md, at the section 12 CRTC block offsets | The DisplayCore DCE 6 / DCE 8 tables give these registers no instances (R7) and the SouthernSeaIslands document names them only by function; the Evergreen offsets are the same register file |
| Watermark arithmetic is integer (bytes per ms, ns, thousandths) with truncation at each step | The AArch64 kernel has no floating point; the test compares with a floating-point model of the formulas within a few ns. The last unit of a mark may differ from the drivers' 20.12 fixed point |
| 12.2 is written in the unit (`AmdSiAudio`), not taken from RadeonKmsCore's `AmdRadeonAudio`, which covers DCE 6 / DCE 8 too | That unit's manifest leaves out loongarch64 while this one is built for every architecture, and it works over its own register access and chip enum; the info frames, ACR and channel status stay DisplayCore's (12.11), so nothing is duplicated beyond the endpoint registers of 12.2 |
| Oland's audio stream count is taken as 2, its endpoint count | 12.2 gives Oland's endpoints (2) but no stream count; the count is reported only (`stream_count()`), no register depends on it |
| SUPPORTED_FREQUENCIES_STEREO of descriptor 0 is the union of every LPCM descriptor's rates | 12.2 says only that descriptor 0 "also gets" the field; every LPCM descriptor with at least two channels allows stereo at its rates |
| A descriptor whose coding type the sink lacks is written 0, also when the sink has no short audio descriptor at all; 8 (one-bit audio) and 12 (DST) are never written | 12.2 ("left 0", "unused by the drivers") does not say whether an empty sink skips the writes; writing 0 leaves no stale capability of an earlier sink |
| Lip-sync is 0 ("invalid") when the EDID has no latency of the mode's scan | 12.2 gives the field's meanings (0 invalid, 255 not supported) without saying which one a missing EDID value becomes |
| When more encoders have sinks with audio than there are connected endpoints the extra encoder gets `NoEndpoint`; no endpoint is shared | 12.2's rule ("the first connected endpoint not yet used by another encoder") names no fallback |
| SINK_INFO0-8 and RESPONSE_HBR are not written | 12.2 lists the registers but its programme names no value for them |
| The DP DTO1 module input (`AudioStream::dp_reference_clock_khz`) comes from the caller | 12.2 says "the DP reference clock" without naming its source; the mode set (I1d) supplies it |
| Hainan device 0x666F revision 0 ends with the 800 MHz / 950 MHz caps although the first row (750 MHz) also matches it | Section 16 lists the rows without an order of application beyond "applied after the row above" for the second; the unit applies them in table order |
| r600_calculate_at and the 1.6 / 1.7 arithmetic run in 64 bits | Dpm.md gives the formulas without widths; the drivers' 32-bit `a = 1000 * (100 * h + t1) / ...` wraps for clock ratios above about 9 at t = 5000 (pair 4), where the unit's result is the formula's and theirs is not |
| The 1.6 refresh rate is refused (not wrapped) when the formula goes negative or past the 8-bit mc_arb_rfsh_rate | Dpm.md gives no bounds; the drivers store the value in a uint8 without a check. No real level reaches either bound (an engine clock under about 65 MHz with 16384 rows, or far above 10 GHz) |
| Memory types other than GDDR5 (`MC_SEQ_MISC0` bits 31:28 = 5) follow the DDR3 rules of 1.4 (ratio index, DLL) | 1.4 names only GDDR5 and DDR3; the GFX6 boards carry one of the two |
| `DPG_PIPE_STUTTER_CONTROL` of 1.4 step 3 is the caller's value (CRTC 0's register at 0x6CD4) | 1.4 gives the register at 0x6CD4 without a CRTC offset |
| The 12.1 programme is not yet run by the device | It needs the modes of a mode set (I1d) and, for watermark A / B, the DPM levels (J5) |
| D8b PRT apertures (9.6) not programmed | 9.6 names `VM_PRT_APERTURE*` and `VM_PRT_CNTL` without the field positions of `VM_PRT_CNTL` |
| `SH_MEM_CONFIG` is written 0 for every VMID (GFX7) | 7.5 gives radeon's value 0 and amdgpu's alignment-mode setting; the unit follows radeon, the simpler of the two |
| The fragment size of per-process mappings is capped at 4 (64 KiB) | 7.5 gives radeon's context 1 `PAGE_TABLE_BLOCK_SIZE` / fragment limit; larger fragments are not described for GFX6 / GFX7 |
| `DMIF_ADDR_CONFIG` is written on GFX6 only (7.6 step 3) | 7.6 names it among the copies of `GB_ADDR_CONFIG`, but the GFX7 Registers companion has no such register; GFX7 gets `DMIF_ADDR_CALC` only |
| The GFX7 CB performance-counter selects of the radeon constants list are not written | The constants table of 7.6 step 7 does not list them and the Registers companion gives no values |
| The UVD copies of `GB_ADDR_CONFIG` are written only on chips with UVD (not Hainan) | The UVD registers do not exist without the block; 7.6 does not say |
| GFX7 RLC graphics power gating (CP / GDS gating, static and dynamic per-CU gating, the SMU clock slow-down bits of `RLC_PG_CNTL`) is not switched on: only the RLC buffers and the set-up of 15.3 are written | 15.2 says no Linux driver sets a GFX7 graphics power-gating flag on any chip (all commented out), and the document gives only the buffers of 15.3, not the enable sequences; there is no reference behaviour to follow or test against. amdgpu's UVD / VCE power gating on the APUs is SMU messages (J5 / I2) |
| GFX6 `DMA_PGFSM_*` and `DMA_PG` are written at their engine-0 offsets only | 15.2 says "per engine"; radeon `si_init_dma_pg` / `si_enable_dma_pg` (consulted for this) write them once without an engine offset. Document fix requested (R5) |
| GFX7 UVD clock gating writes no `CG_CGTT_LOCAL_*` | 15.1 says GFX7 radeon makes "the same `CG_CGTT_LOCAL` writes"; radeon `cik_enable_uvd_mgcg` (consulted) does not, and on disable it clears 0xFFF from `UVD_CGC_MEM_CTRL`, which 15.1 does not state. Document fix requested (R5) |
| GFX6 turning the context busy / empty interrupts off reads `DB_DEPTH_INFO` and waits for `RLC_STAT` (clock and power on, RLC busy and light sleep off); switching graphics CGPG off reads `DB_RENDER_CONTROL` after clearing `AUTO_PG_EN`; the UVD dynamic clock mode is radeon's hardware mode (`CG_DT` 1, `CLK_OD` 4, bits 30:11 set, `UVD_CGC_CTRL2` 0) | 15.1 / 15.2 do not describe these steps; taken from radeon `si_enable_gui_idle_interrupt`, `si_enable_gfx_cgpg` and `si_set_uvd_dcm` (consulted). Document fix requested (R5) |
| The RLC safe-mode bracket is applied to graphics gating on GFX7 whenever the RLC runs (amdgpu); radeon does not use it | 15.1 gives it for amdgpu; at bring-up the RLC is stopped, so it changes nothing there, and at run time it keeps the RLC out of the way of the SERDES commands |
| The unit follows radeon's register sequences for UVD and VCE; amdgpu's differences (no `CG_CGTT_LOCAL` writes, an empty UVD callback, `VCE_UENC_REG_CLOCK_GATING` = 0 after the dynamic mode) are not offered | 15.1 lists them as the only driver differences; one sequence per block is enough, and radeon's is the one with every write documented |
| The write-back page layout (scratch 0, read-pointer reports from 1024 in 256-byte slots, fences from 2048) is the unit's choice | 7.8 names a write-back page and a scratch offset without fixing the layout |
| GFX6 DMA ring set-up skips the `DMA_SEM_INCOMPLETE_TIMER_CNTL` / `DMA_SEM_WAIT_FAIL_TIMER_CNTL` writes of 7.10 step 3 | Neither the document nor the Registers companion gives their offsets (integration request R4) |
| The GFX6 DMA TLB flush ends at the invalidate write, without the wait | 10.8 gives no POLL_REG_MEM layout for the GFX6 DMA engine (R4); the CP and SDMA forms wait |
| SDMA CONSTANT_FILL is written with fill size 2 (dword), and fills are split at the copy limit 0x1FFFF8 | 10.9 gives neither the fill-size encoding the drivers use nor a fill limit |
| DMA ring submissions are padded to 8 words with NOPs | 10.8 / 10.9 give the 8-word rule for IBs only; padding the ring as well is harmless and keeps every IB packet placed as required |
| The DMA write-back slots (read pointers at 512, test words at 768, 128 bytes apart) are the unit's choice | 7.10 names a write-back address without fixing the layout |
| Compute and display hangs are not read from the status registers; the caller adds `kHangCompute` / `kHangDisplay` | 15.6 names the blocks but the status registers of 5.2 have no bits for them (a compute queue that stops moving and DisplayCore's own state show them) |
| `PCI_COMMAND` is written as a 32-bit word with the status half 0 | `IPciBus` has only 32-bit accessors; writing 0 to the status half clears no write-one-to-clear bit |
| P4_32x32 and P8_32x64_32x32 2D modes with bank width 1 or 2 do not give a one-to-one address map under the formulas of 9.9 (bank width 2 leaves x bit 4 unused; the bank bit-0 rule for bank width 1 is implemented as the document gives it) | No chip's table uses these combinations (checked for all seven tile-mode tables); the test skips them |
| HTILE linear layout (`TC_COMPATIBLE` off, linear form) is refused | 9.10 does not give the HTILE cache size the linear form is aligned to |
| `P8_16x16_8x16` is refused for macro modes | 9.9 gives no pipe function for it |
| Surface mip padding to powers of two applies to levels above 0 only, and only when there is more than one level; PRT mip tails are not laid out | 9.9 gives the padding rule without saying whether level 0 is padded, and does not describe PRT mip tails |
| The degrade of a macro mode to 1D compares with the adjusted bank width and height; the bank-height minimum uses the original bank width | 9.9 lists the adjustments and the degrade test without fixing their order; resolved by reading AMD's address library (fact only, not code) |
| GFX7 FMASK tile split uses the FMASK selection bits; the EQAA FMASK rule | Resolved from AMD's address library because 9.10 leaves the bits per element of FMASK under EQAA open |
| Stencil 1D alignment uses the sample count | 9.9 does not say which count applies to stencil |
| Bridge maximum link speed is read from `LNKCAP2`'s speed vector when present, else `LNKCAP`; a 16 GT/s bridge is treated as 8 GT/s | 7.3 gives the 5 / 8 GT/s cases only |
| The upstream bridge is found by searching for the type-1 header whose secondary bus is the GPU's bus | `IPciBus` gives no parent link; a GPU on the root bus is skipped (7.3 says to skip it) |
| PCIe link-control registers (16 bits) are written as dwords with the status half 0 | `IPciBus` has 32-bit accessors only; the status half's bits are write-one-to-clear |
| Surface layout and the rectangle copies are libraries not yet called by the device; BACO is never chosen yet | They serve the user submission path (H4b2) and buffer moves, not written yet; BACO is "supported" only with PowerPlay active (15.6 step 1), which is J5 |
| With a caller's own `IAmdSiDisplayStop` the posting decision reads `CONFIG_MEMSIZE` only | The interface has no CRTC query; the device's `AmdSiDisplay` (the default) does the CRTC test |
| ATRM, VFCT and the platform ROM are read only when the caller gives an `IAmdSiPlatformVbios` | `DriverServices` has no ACPI method call, ACPI table or EFI PCI ROM service for units (integration request R6); without one the unit falls back to the VRAM copy, the ROM BAR, the ROM port and the disabled ROM, which every discrete card has. An APU whose VBIOS is only in VFCT is refused ("no video BIOS image") |
| The ROM BAR copy is at most 1 MiB, and the ROM BAR, VRAM and ROM mappings made for the copy stay mapped | `IRegisterMapper` has no unmap; the unit's other windows stay mapped the same way. The VBIOS images of these boards are 64 KB |
| The ROM-shadow / boot-VGA and hot-plug facts of 7.1.1 are taken as false | `IPciBus` does not say whether the ROM resource is a shadow copy, whether the device is the boot VGA device, or whether it sits behind a hot-plug bridge; the order then keeps ATRM and tries the platform ROM before the ROM BAR |
| The interpreter sizes a command table's workspace in dwords (`workspace_in_dwords`) | AtomBios.md 19: the header names bytes, but both Linux interpreters allocate dwords and real images are written for that |
| On resume ASIC_Init runs only when the 7.1 test says the card lost its post | SouthernSeaIslands.md 15.7 says "run ASIC_Init" (radeon does it always); AtomBios.md 15.7 says amdgpu does it only when the test says so; the unit follows amdgpu, whose order it uses throughout |
| A GFX6 or discrete GFX7 card posted by the driver has its MC_SEQ_MISC0 read again and the firmware chosen again; the memory size and FB range are read again after every post | 7.1 orders the BIOS before the firmware, but the unit loads the files before its first write (contract section 12); the second choice gives the files the post's memory vendor |
| The APU memory type is still reported unknown | Neither SouthernSeaIslands.md nor AmdgpuCore.md says which VBIOS field gives the memory type of the GFX7 APUs |
| The SRBM read-error self-test reads 0xEFC | 18.6 says "a non-existent register" without naming one; 0xEFC is the last dword of the SRBM range (5.1) and is in neither generation's Registers companion |
| The bring-up keeps the first 64 MiB of the video-memory window (at most half of it) out of its allocator | The document does not say where the firmware framebuffer is; the VBIOS gives its own block (`VbiosFacts::firmware_vram`, AtomBios.md 9.1) but the scanout the firmware set up is DisplayCore's to find (I1) |
| The video-memory window is BAR 0 mapped for at most 256 MiB | `IPciBus` gives no BAR size; the GART table, scratch page and engine buffers fit in the first part |
| The bring-up uses MEC 1 pipe 0 queues 0 and 1 (doorbells 0x10, 0x11) as the two compute rings, and the CP rings 1 / 2 on GFX6 | 7.9 leaves the choice of queues to the driver; these are the queues the fence driver of 10.4 names |
| 7.1 step 5 (PCIe speed and ASPM) is skipped when the GPU has no PCIe capability; failures there are reported, not fatal | 7.3 lists the skips; the drivers carry on with the link as it is |
| GFX7 linear sub-window (sub-opcode 4) asks no address alignment | 10.9 gives none for it; the field limits and the edge rule are applied |
| GFX7 tiled sub-window refuses thick micro tiles | 10.9 gives the linear-access granularity for display, thin and depth modes only; the range the engine touches cannot be bounded otherwise |
| The 10.9 Kabini rules are applied to Mullins as well | Mullins is the Kabini family's SDMA 2.0 engine (it shares Kabini's tile tables, 7.6); 10.9 names Kabini only |
| GFX6 tile-to-tile copies (0x4D) need x, y, width and height in multiples of 8 | 10.8 places them as tile units; the rounding at a surface edge is given for GFX7 only |
| The compute descriptor page layout (MQD at 0, read-pointer report at 2048, write-pointer shadow at 2304) is the unit's choice | 7.9 names the addresses without placing them |
| `CP_HQD_QUANTUM` is written whole as 0x0A11 (QUANTUM_EN, QUANTUM_SCALE_1MS, QUANTUM_DURATION(10)) | The Registers companion gives the three as constants, not as fields of a register whose other bits could be kept |
| Compute queues need a doorbell space; there is no submission without one | 10.2 / 6.5 give the doorbell as the way the MEC learns of a new write pointer, and 7.9 step 4.1 turns write-pointer polling off |
| A big-endian host is refused at compile time for the compute queues | 7.9 needs `ENDIAN_SWAP` = 2 there but the field position is not given; every target of the kernel is little-endian |
| The packet bodies of `INCREMENT_CE_COUNTER` (bit 0), `INCREMENT_DE_COUNTER` (one dummy word), `WAIT_ON_CE_COUNTER` (bit 0 conditional surface sync, bit 1 force sync), `WAIT_ON_DE_COUNTER_DIFF` (the difference), `WRITE_CONST_RAM` / `LOAD_CONST_RAM` / `DUMP_CONST_RAM` (offset, count and address words, 32-byte alignment, counts in multiples of 8 up to 15 bits) | 10.6 names the packets without their bodies; resolved from AMD's PAL packet definitions (facts only). Needs a document fix |
| GFX7 GDS registers `GDS_VMID0_BASE` 0xCC00 / `GDS_VMID0_SIZE` 0xCC04 (8 bytes per VMID), `GDS_GWS_VMID0` 0xCC80, `GDS_OA_VMID0` 0xCCC0 (4 per VMID), `GDS_COMPUTE_MAX_WAVE_ID` 0xCD20, written with WRITE_DATA | Not in the Registers companion; resolved from the Linux GFX7 register header. The document says `SET_CONFIG_REG` for the compute wave limit, but 0xCD20 is outside the config range of 10.1, so the unit writes it with WRITE_DATA. GFX6 has no per-VMID GDS (refused) |
| The GFX6 clear-state descriptor is three words (data address bits 39:32, bits 31:0, size in bytes) with the data 256 bytes after it | 15.3 says only that "a small descriptor block precedes" the GFX6 clear-state buffer; the triple is the one GFX7 writes to scratch RAM |
| The always-on CU mask covers shader engines 0 and 1 only (bit SE x 16 + SH x 8); Hawaii's engines 2 and 3 fall outside the register | 15.3 gives the formula without saying what happens beyond 32 bits; the APUs that power-gate have one engine |
| The fence words are 32 bits and are widened against the timeline's last signalled value; a word above the last created fence is ignored | 10.4 writes 32 or 64 bits; the unit asks for 32 so that the DMA FENCE packet (32-bit) and the CP EOP packets share one slot format |
| The 10.10 opcode lists per IB kind, the config-register allow list and the body layouts of the register-writing packets (WRITE_DATA destination select bits 11:8 and one-address bit 16; COPY_DATA destination select 0 and address word 3; COND_WRITE bit 8 = memory, address word 5; COPY_DW bit 1 = memory, address word 3; CP_DMA SAS / DAS bits 26 / 27 and select fields 30:29 / 21:20) | 10.10 names the checks without the packet bodies; resolved from the radeon GFX6 checker (facts only, not code). The radeon GFX6 checker tests the COND_WRITE and COPY_DW space bits with the opposite polarity to the packet layout (it checks the destination when the bit selects memory); the unit checks the destination when the bit selects a register (its Evergreen predecessor's reading). Needs a document fix |
| CP_DMA register addresses are checked both as dword indices (shifted by 2) and as byte offsets, and the count as the byte count (one register when the address does not increment) | 10.10 does not say which unit the register form of CP_DMA uses |
| SET_SH_REG must stay inside 0xB000-0xBFFF (the whole range, not only its start) | 10.10 says SH registers are allowed; a range that runs out of the SH space would write config registers, so it is refused |
| The user command check is not yet called on a submission path | Only the kernel's own submissions exist; user IBs arrive with H4b2 (the user-mode interface) |
| Mullins is treated as Kabini for the register-allocation hang of section 16 | Section 16 names Kabini; Mullins is the same GFX7 core (shared tables, 7.6) |
| Kernel dispatches run in VMID 0 with the GART addresses | Per-process dispatch needs the user submission path (H4b2) and the INFO interface (J7) |
| J7 READ_MMR_REG allow list (which registers user space may read) | AmdgpuCore.md 17.1 says "an allow list per SoC" without listing the GFX6 / GFX7 one; the unit allows the registers whose facts section 17 names plus the status registers of 5.2 that the Registers companion lists for the generation (GFX6 has no CP_STAT family there, GFX7 has no PA_SC_RASTER_CONFIG_1). Needs a document fix |
| J7 GPU clock counter read: write 1 to `RLC_CAPTURE_GPU_CLOCK_COUNT`, then read LSB and MSB | The Registers companion names the three registers without the sequence; resolved from amdgpu `gfx_v6_0` / `gfx_v7_0` (fact only). Needs a document fix |
| J7 DEV_INFO fields the document does not give and that are reported 0: GFX6 CE RAM size, `gs_prim_buffer_depth`, `max_gs_waves_per_vgt`, `gc_double_offchip_lds_buf`, the PCIe gen / lane masks, the GFX and DMA block minor versions | 10.6 gives the CE RAM size for GFX7 only; the others are not in the document; the PCIe result of 7.3 is not in the CAIL mask form AmdgpuCore expects |
| J7 GDS_CONFIG answers 0 for GDS, GWS and OA | The document gives no GDS / GWS / OA sizes for these chips, and no user submission can use GDS yet (H4b2); 0 says that none is offered |
| J7 / H4b1: `AmdSiDevice::info()` exists but no render node reaches it yet | The render node is the user submission path (H4b2). The unit includes AmdgpuCore headers only (no AmdgpuCore code is called), so `Driver.unit` does not list AmdgpuCore under `needs` |
| H4b1: the GFX7 discrete and APU SENSOR clocks are read from TARGET_AND_CURRENT_PROFILE_INDEX (SMC 0xC0200014: CURR_SCLK_INDEX 20:16, CURR_MCLK_INDEX 11:8) into the DPM tables the SMC runs, not from the SMC's PPSMC_MSG_API_GetSclkFrequency / GetMclkFrequency (0x200 / 0x201) | The Smc companion lists the two messages without saying where the answer goes; the index register and the tables are in the Registers companion and Dpm.md. The register is taken to be the same on the APUs, as the KV DPM's other SMC registers are |
| H4b1: the APUs' SENSOR memory clock is the boot UMA clock of IntegratedSystemInfo | The APUs have no memory-clock DPM (Dpm.md 6); the same clock the 12.1 watermarks use |
| H4b1: VRAM usage is the CPU-visible window less the allocator's free space (the firmware reservation counted), the visible usage the same; GTT usage is the GART range less what `map_buffer()` has not handed out | Every kernel buffer lives in the window or the GART; there is no user buffer manager yet (H4b2) |
| H4b1: every resume counts as a loss of video memory (`vram_lost`) | 15.7: the engines give every buffer back at suspend and video memory is assumed lost |
| The GS ring sizes are written, not ring addresses | 11.2 names `VGT_ESGS_RING_BASE` / `VGT_GSVS_RING_BASE`, but the StateRegisters companion has no such registers on GFX6 / GFX7; the shaders reach the rings through buffer descriptors in user data (11.6), which the caller builds |
| The tessellation ring registers are written after VS_PARTIAL_FLUSH and VGT_FLUSH | 11.2 asks for the pair before the GS ring sizes only; 11.1 says configuration registers need an idle pipeline, and these are configuration (GFX6) / user-configuration (GFX7) registers too |
| `PRIMGROUP_SIZE` of IA_MULTI_VGT_PARAM is written as the caller gives the field | 11.4 names the field without saying whether it holds the size or the size - 1 |
| DRAW_INDIRECT_MULTI / DRAW_INDEX_INDIRECT_MULTI are not emitted; multi draws are a SET_BASE and one single indirect draw per draw (no count buffer) | 11.4 gives the 9 words but not the bit positions of the draw-ID and count-indirect enables, nor which GFX6 / GFX7 CP firmware accepts the packets |
| The 11.7 defaults are written whether or not the context came from a clear state | 11.7 lists some of them as "without clear state"; section 16 says user-space CLEAR_STATE hangs GFX6 (and GFX7 with radeon), so every value is written and a value equal to the clear state's changes nothing |
| GFX7 PA_SC_RASTER_CONFIG_1 is the chip's 11.3 value, broadcast | `RbConfig` (7.6 step 5) computes PA_SC_RASTER_CONFIG per SE only; a Hawaii part with a dead SE pair would need SE_PAIR_MAP, which the bring-up does not compute either |
| The begin of a stream-out append reads the saved filled size with the byte data type (bit 7) | 11.8 gives bit 7 for the end, where the CP stores bytes, and does not say which data type the memory source of the begin uses; reading with the type it was written with is the consistent choice |
| COPY_DATA of the stream-out draw: source select 1 (memory) in bits 3:0, destination select 0 (register) in bits 11:8, write confirm bit 20, destination register as a dword offset in word 3 | 11.8 names COPY_DATA memory-to-register without its control word; the positions are AMD's PM4 definitions (facts only, as for the 10.10 gap above). Needs a document fix |
| Timestamps on the GFX7 graphics ring use EVENT_WRITE_EOP; RELEASE_MEM only on GFX7 compute queues | 11.9 says "RELEASE_MEM (GFX7)"; 10.4 uses EVENT_WRITE_EOP on the GFX7 graphics ring and RELEASE_MEM on the compute queues, and the unit keeps 10.4's ring rule |
| The flush before texture reads ends with CACHE_FLUSH_AND_INV_EVENT (event index 7) and the shader-cache SURFACE_SYNC / ACQUIRE_MEM; the FLUSH_AND_INV_*_META events use index 0 | 11.10 says "then the cache-flush events of section 10.4", and 10.4 gives the colour / depth action bits of SURFACE_SYNC only as "the remaining bits"; 11.4 assigns index 7 to cache flushes and 0 to other events |
| An occlusion result is "not ready" until every backend's begin and end carry the valid bit | 11.9 says a pair is used only when both have it; with the disabled backends pre-filled as valid, a missing bit means the backend has not written yet |
| Image descriptors take a 40-bit base (word 1 bits 7:0 = address bits 47:40, always 0); colour and depth bases are addresses >> 8 in 32 bits | 11.6 / 11.7 give the fields; on GFX7 a target above 2^40 has no register bits and is refused |
| The DB_DEPTH_CLEAR value is passed as IEEE single-precision bits | The kernel is built without floating point; the value is the float the API gives |
| J5f: the APU firmware header is read at SMC 0x20000 and SMU RAM is reachable to 0x40000 | Dpm.md 6.2 says "the firmware header" without its address on the APUs; the SMU7 header location of `smu7.h` is the one both Linux drivers use for KV (fact only). Needs a document fix |
| J5f: a 7-bit VID that no 2-bit mapping entry matches takes the last entry; entries with a zero clock in the engine-clock list are dropped before the mapping | 6.3 gives the conversion one way only; this is the drivers' behaviour (fact only) |
| J5f: a PowerPlay table with more than 8 entries per clock table keeps the first 8 | The SMU7_Fusion_DpmTable holds 8 levels per engine (Smc companion section 4) |
| J5f: section 7 quirks follow the hardware intent: the stable P-state snaps to the matched entry, the VCE boot level is held at the last entry, an empty enabled mask is refused (BadState) instead of forcing level 0 | Section 7 lists them as driver mistakes; the THERM_INT mask bits follow the driver as 7 says |
| J5f: the UVD power OFF / ON messages are sent only with the UVD power-gating capability | 6.2 sends them in the power-gating path only, which the capability chooses |
| J5f: the device does not program the thermal interrupt range (`thermal_interrupt` false) and asks for the PowerPlay performance state (else the boot state) on AC power with no CRTC counted; sources 230 / 231 are only counted (`AmdSiEngines::thermal_events()`) | Section 14.2 says only "power management" for 230 / 231 and Dpm.md gives no response to them (which state to switch to, when to return), and the power source and active displays come from the platform and the mode set (I1d); the SMU's own HTC limits still apply |
| J5f: Kaveri's engine PLL post divider comes from ComputeMemoryEnginePLL through `AmdSiAtomClockDividers`; a BIOS without it fails DPM with NoDivider | 6.3 names COMPUTE_ENGINE_PLL_PARAM as the source |
| J5e1: facts the document leaves open, taken from the radeon `ci_dpm.c` behaviour (fact only, not code): the SPLL FB_DIV is ulFbDiv of ComputeMemoryEnginePLL crev 6 (bits 25:0, integer << 16 \| fraction); SclkDid is the clock dword's ucPostDiv and the VCO for the spread lookup is sclk * ucPllPostDiv; the engine spread CLK_S = ref * 5 / ((1 + ref_div) * rate), CLK_V = 4 * percentage * fbdiv / (CLK_S * 10000); the memory spread nominal = mclk * (QDR ? 4 : 2) * 2^post_div, CLKS = ref * 5 / rate, CLKV = (131 * percentage * rate / 100) * (nominal / ref)^2 / nominal; the SIDD voltages of a voltage-table entry come from the CAC record of the VDDC-on-engine-clock entry with that voltage (exact, then the first above; the last record when the index is past the table); phases are the first phase-shedding entry above the clock (1 when none); the ACPI engine level runs the SPLL reference clock with SPLL_PWRON cleared, SPLL_RESET set and SCLK_MUX_SEL 4; the SVI2 VDDC / VDDCI / MVDD voltage tables are the VDDC / VDDCI / MVDD-on-memory-clock tables trimmed to their highest entries; the UVD / VCE masks run from the top level down within the AC / DC VDDC limit (UVD: one level without UVD DPM) and UVD masks memory level 0 off while it runs; the VCE boot level is the first evclk of at least 30000 | Dpm.md sections 2 and 5 give the fields and the order but not these formulas; needs a document fix |
| J5e1: radeon leaves the fb_div of crev 6 at 0 for the graphics levels (it reads only the fields of older revisions); the unit takes the crev 6 value as amdgpu does | Writing 0 as the SPLL feedback divider would be wrong on hardware |
| J5e1: SmioMask* hold the GPIO pin mask of each rail under GPIO control (radeon leaves them 0); the ACPI memory level's MinMvdd is the first MVDD-on-memory-clock entry (radeon's lookup for clock 0 always fails and writes 0); MinVddci of the ACPI level is MinVddc when VDDCI is not controlled (amdgpu) | Hardware intent over the driver mistakes; no GPIO-controlled board has been seen |
| J5e1: `IAmdSiClockDividers::post_divider` of crev 6 (`AmdSiAtomClockDividers`, I2a) returns ucPllPostDiv while the CI multimedia dividers of radeon take the clock dword's ucPostDiv | The multimedia levels use whatever I2a returns; which field the SMC wants for VclkDivider / DclkDivider / Divider on GFX7 needs the document or a board to settle |
| J5h: facts 4.11 leaves open, taken as the drivers behave (fact only): "halt the SMC" is PPSMC_MSG_Halt then the 8.4 idle wait, "resume" is PPSMC_FlushDataCache then PPSMC_MSG_Resume; xclk is the 15.5 timer reference in 10 kHz units; the static RPM mode 5 is used on GFX6 too | 4.11 gives the steps without the messages or the unit; 5.11 names mode 5 only among the GFX7 differences |
| J5h: the slope differences wrap as 16-bit values and a zero temperature step refuses the fan table (SMC fan control off) | 4.11 gives the formula without saying what a falling PWM or an equal temperature does; the drivers' 16-bit arithmetic wraps and would divide by zero |
| J5h: a StartFanControl the SMC refuses leaves the fan in its default mode and the start fails | 4.11 does not say; setting the static mode with TMIN 0 while nobody drives the fan would pin it at the static duty |
| J5h: no message turns the GFX6 alert off (only the masks are set) | 4.11 names EnableThermalInterrupt and no disable message for GFX6 |
| J5h: the RPM target is not checked against the thermal controller's fan minimum / maximum RPM | 4.11 gives no such check; the RPM functions are compiled out in radeon |
| J5g: the APUs' watermark memory clocks are the boot UMA clock of IntegratedSystemInfo for both watermarks | 12.1 says "the highest / lowest DPM state's memory clock"; the APU states have no memory clock and the platform facts give only that one |
| J5g / J5e2: GFX7 discrete watermark clocks come from the current state's first and last level while DPM runs | 12.1 names the highest / lowest DPM state; the current state's levels are what the SMC moves between |
| MC register table special registers (Dpm.md 4.10 step 5, 5.6): room is checked before each register added, so a BIOS list of 16 registers without `MC_SEQ_MISC1` or `MC_SEQ_RESERVE_M` is accepted | Dpm.md section 7: the drivers check before each source register (a 16-register list always fails) and CI's last checks use `>`; the intent of the bound is followed |
| The Hawaii sequencer patch of 5.6 is applied to the registers it names on the 125000 / 137500 ranges | Dpm.md section 7: radeon compares the wrong index and patches none of them, amdgpu has no patch; no Hawaii 0x67B0 / 0x67B1 revision 0 board was available to see which the memory needs |
| An MC register table whose module has no range is refused (`NoRanges`), so dynamic AC timing is off | The document does not say what slot values an empty table gives; with no range there is nothing to switch to |
| J5e2: facts Dpm.md 5.9 leaves open, taken from the radeon `ci_dpm.c` behaviour (fact only, not code; needs a document fix): the voltage controller defaults CG_FTV_0..7 = 0x3FFFC000, 0x400, 0xC00080, 0xC00200, 0xC01680, 0xC00033, 0xC00033, 0x3FFFC000; the VoltageChangeTimeout soft register 0x1000; CG_SSP SST 0xC8 / SSTU 0; the display gap codes (IGNORE 3, VBLANK_OR_WM 0, VBLANK 1); the arbiter set registers of F1..F3 (MC_ARB_DRAM_TIMING_1..3 at 0x27F0..0x27F8, _2_1..3 at 0x27FC..0x2804), MC_CG_CONFIG 0x25BC (OR 0xF) and MC_ARB_CG 0x27E8 (CG_ARB_REQ bits 7:0); the current arbiter set in SMC_SCRATCH9 bits 15:8; LCAC_MC0 / MC1 / CPL_CNTL 5 / 5 / 0x100005, 10 us, then 0x400005 / 0x400005 / 0x500005; the digital thermal event source 2; PreVBlankGap 0x64, a 200 us margin, 60 Hz and 500 us when no display is given; memory-clock switching off for a blank under 450 us (GDDR5) / 300 us or a refresh above 120 Hz; thermal-driven engine DPM off; the internal sensor for thermal type CISLANDS (and the two WITH_INTERNAL controllers) | 5.9 gives the order and the names, not these values |
| J5e2: radeon passes the PCIe lanes where the generation belongs (and the reverse) when it reads a level, and forces PCIe with an enum that does not match the level; the unit clamps the table generation to the system's and takes the table lanes (else the boot link), and forces the level the mask names | Hardware intent over the driver mistakes |
| J5e2: the VddC request of the display clock (VddC_Request) is not sent | There is no display-clock dependency table reader and no current display clock until the mode set (I1d) |
| J5e2: the device starts DPM with no display counted, on AC power, and does not call `display_changed()` | The power source and the active displays come from the platform and the mode set (I1d) |
| J5e2: a later arbiter-table upload (state change) writes the arbiter index byte back to the table's value, as radeon does | 5.9 does not say whether the SMC reads it again after start-up |
| J5e2: the ACPI VDDC / VDDCI of the tables are 0, as radeon leaves them | The document gives no ACPI voltage source |
| J5e2: a frame shorter than the blank plus 200 us gives a zero pre-blank time instead of an unsigned wrap | The drivers' arithmetic wraps |
| J5d1: the 32.32 leakage arithmetic rounds every product and quotient to nearest and computes exp by range reduction (ln 2 in Q62) and its series, so its last bits may differ from drm's own `drm_fixp_exp` / `drm_fixp_mul` | Dpm.md 4.3 says "drm 32.32 fixed point" without the algorithm; the host test holds it within 2e-9 relative of long double, the table cells within one count |
| J5d1: a CAC leakage range whose Vstep makes VDDCmin (VDDCmax - 31 * Vstep) 0 or negative is refused like the other range failures; a negative leakage would be stored as 0 | Dpm.md 4.3 does not say; neither happens with real voltages and the tables' positive coefficients |
| J5d1: the PL2 rescale is skipped (data unchanged) when max_t is below t0 / 1000 or a value leaves 32 bits | Dpm.md 4.4 gives no bounds; the drivers' unsigned arithmetic would wrap |
| J5d1: a containment state whose level-0 clock is above a later level's minimum is refused (containment off) | Dpm.md 4.6 lists only "prev above max" and "min 0"; MaxPS would go negative |
| J5d1: CAC disable sends DisableDTE only with DTE on and CACLongTermAvgDisable only while the long-term average is supported | Dpm.md 4.8 lists the three messages in order; sending the disable of a feature never enabled has no meaning |
| J5d2a: facts Dpm.md section 1 leaves open, taken from the radeon / amdgpu `si_dpm.c` behaviour (fact only, not code; needs a document fix): the AC limits are the last level of the PowerPlay performance state and the DC limits MaxOnDc, replaced by the AC ones when its engine or memory clock is 0; GFX6 has no valid engine / memory clock lists, so the clock combination clamps to the limit; a clock past the last dependency entry raises the voltage to the limit; the delta rule takes the first table voltage at or above the target, else the last; the new-format CAC leakage reads its second voltage as standard VDDC; MVDD 1350 / 1500 split at 300 MHz; the soft registers watermark_threshold 0x78, phase_shedding_delay 0x88, ulv_volt_change_delay 0x8C, non_ulv_pcie_link_width 0xF4, vr_hot_gpio 0x100, svi_rework_plat_type 0x118 (value 2), gpio_id_svd 0x11C, gpio_id_svc 0x120; the header system flags (GPIO_DC from HARDWAREDC, REGULATOR_HOT except devices 0x6818 / 0x6819, STEPVDDC, GDDR5, REGULATOR_HOT_PROG_GPIO with VRHOT_GPIO_CONFIGURABLE and its back-bias response time, default 1000), the GPIO5 polarity extra flag, maxVDDCIndexInPPTable as the first VDDC entry at or above the table's highest VDDC, the thermal protection type 0 / 1 / 0xFF; the UVD state flag only with both video clocks and the SMU UVD handshake, which GFX6 does not use; deep sleep bypass on level 0 only; the phase-shedding validity check (2^n LUT entries and 2^n - 1 limits for n mask bits) | Dpm.md 1.3-1.9 gives the order and the field names, not these values |
| J5d2a: ULV is off by default (`SiDpmOptions::ulv`), as both radeon and amdgpu leave it ("disable for A0 tahiti") | The document does not say; the option turns the 1.8 path on and the test exercises it |
| J5d2a: the ULV state keeps the SQ throttle words at their "off" all-ones values where the reference drivers leave them 0 | 4.7 defines all-ones as ramping off; 0 would ramp at every threshold |
| J5d2a: the PCIe generation of a level is the table's, clamped to the system's mask, where radeon's `r600_get_pcie_gen_support` returns the boot generation for every level | Hardware intent over the driver mistake, as in J5e2 |
| J5d2a: the ACPI VDDCI is looked up even without VDDCI control, as the reference does | 1.9 does not say; the value is not used without control |
| J5d2a: the memory spread's CLKV is computed in 64 bits with an overflow check, refused (DoesNotFit) when it leaves the field | The drivers' 32-bit arithmetic wraps for high memory clocks |
| J5d2b: facts Dpm.md sections 1 and 4 and 15.4 leave open, taken from the radeon / amdgpu `si_dpm.c` behaviour (fact only, not code; needs a document fix): the GFX6 SMC takes a message's parameter in SMC_SCRATCH0 (0x884); the soft registers mclk_chg_timeout 0x00, delay_vreg 0x0C, delay_acpi 0x28, mvdd_chg_time 0x60, mc_block_delay 0x98, crtc_index 0xC4, mclk_change_block_cp_min 0xC8, mclk_change_block_cp_max 0xCC; the response times (voltage usVoltageTime or 1000 us, ACPI 15000 us, vertical-blank time-out 100000 us, each time * xclk / 100; mc_block_delay 0xAA; mvdd_chg_time 1); DEEP_SLEEP_CLK_SEL 1 and AUTOSCALE_ON_SS_CLEAR; the digital DPM event source 2; the forced-level message pairs (SetEnabledLevels / SetForcedLevels); the UVD clocks of a version-1 non-clock entry 53300 / 40000 (10 kHz); the F1..F3 arbiter timing pairs (0x27F0 / 0x27FC, 0x27F4 / 0x2800, 0x27F8 / 0x2804), MC_CG_CONFIG 0x25BC and MC_ARB_CG 0x27E8; the SENSOR answers of si_dpm_read_sensor (the current level's clocks, 0 past the state's levels, the temperature; the rest unsupported) | The document names the steps and fields, not these values |
| J5d2b: the lowest VDDC of the ACPI fallback is the lowest entry of the VDDC voltage table, where radeon's `min_vddc_in_table` starts at 0 and is never lowered | Hardware intent over the driver mistake (Dpm.md 1.9 names the minimum of the table) |
| J5d2b: a level's PCIe generation follows the table's, limited by the system's mask (`ci_level_pcie_gen`), where radeon passes the boot generation as the ASIC's | As in J5d2a and J5e2 |
| J5d2b: no PCIe performance request (4.8 steps 2 and 10) is made | The requests go through ACPI (ATCS), which units do not have; a radeon kernel without ACPI makes none either |
| J5d2b: without `IAmdSiSiPowerHooks` (the device gives none yet) the UVD and VCE clocks and the lane width are not changed by a state change | The video engines run (I2b) but are not wired to DPM (I2c), nor is the PCIe lane control of 7.3; the states the device runs carry no video clocks |
| J5d2b: the device starts DPM with no display counted, on AC power, and does not call `display_changed()` | The power source and the active displays come from the platform and the mode set (I1d) |
| I2b: facts the documents leave open, taken from the Linux register headers (fact only, needs a document fix): SRBM_STATUS2.VCE_BUSY is bit 7 (GFX6 0xEC4, GFX7 0xE4C); CURRENT_PG_STATUS is SMC 0xC020029C (APUs 0xD020029C) with UVD_PG_STATUS bit 2; SRBM_SOFT_RESET.SOFT_RESET_UVD is bit 18 | VideoCodecs.md names the hooks (`AmdVideoPlatform`) but not these bits for SI / CIK |
| I2b: the UVD 3.1 / 4.2 ring test writes UVD_CONTEXT_ID (0x3DBD), seeded with 0xCAFEDEAD, where later UVD uses GP_SCRATCH9 | These versions have no GP_SCRATCH9 in their register tables (VideoCodecs.md 18.6 names scratch9 only) |
| I2b: VCE runs at EVCLK 53300 / ECCLK 40000 (10 kHz) without DPM, set once at the start | VideoCodecs.Legacy.md 1.10 (radeon's in-use clocks); the idle lowering belongs to the codec device (I2c) |
| I2b: the clocks stay at their boot values while the engines run (no lowering after the tests, no idle power-down) | The idle power-down of VideoCodecs.md 7.1 step 8 is the codec device's (I2c), which is not there yet |
| I2b: the VCE IB test runs on ring 0 only; ring 1 has its ring test | As amdgpu (18 leaves it open) |
| I2b: an engine whose start or test fails is stopped and its memory given back, and the device runs on without it | As DPM (the device's other parts do not need the video engines) |
| I2b: a VCE 1.0 / 2.0 stop that finds the engine busy leaves its block mapped and refuses a new start; the block goes with the object, after bus mastering is off | VideoCodecs.md 7.5 leaves the engine running then; freeing memory the engine still reads is not safe |
| I2b: an allocation failure while reading a firmware file reports NoFirmware | `IFirmwareSource::read` answers only false; the unit cannot tell the two apart |
| I2c: no `video_codec()`; the KV DPM UVD / VCE hooks and the GFX6 DPM video clocks stay null | R8: AmdVideoRing / AmdVideoUvdCodecDevice allocate their rings and fences themselves and emit bus addresses, which UVD 3.1 / 4.2 and VCE 1.0 / 2.0 cannot reach (GART only, 7.4 step 9) |
| Everything not ticked in the checklist (H4b2, I1d, I2c) | not implemented yet: the unit is incomplete, see the checklist |

## Integration requests

### R1: point the GFX7 ROM row of 6.2 at AtomBios.md 5.2
- File: docs/Hardware/AMD/SouthernSeaIslands.md (section 6.2, the ROM row)
- Change: add "ixROM_INDEX 0xC0600010 / ixROM_DATA 0xC0600014 through SMC_IND_INDEX_0 / SMC_IND_DATA_0 (AtomBios.md 5.2, 7.1.2)".
- Why: the document says only that the pair is "inside the SMC space"; the addresses are in the AtomBios document.
- Without it: nothing breaks (the unit uses the AtomBios document's addresses); the next reader has to look there.

### R2: let PageTableBuilder take a caller-supplied table allocator
- File: src/Hardware/Driver/PageTableBuilder.hpp
- Change: add a hook through which the caller supplies each table (a device address and a CPU writer for it), alongside the current
  system-memory allocation.
- Why: GFX6 / GFX7 per-process tables must live where the VM walker reads them, in video memory through BAR 0 (7.5, 9.1).
- Without it: the unit keeps its own two-level builder (`AmdSiAddressSpace`, AmdSiPageTablesTest), duplicating the shared one.

### R3: list the unit in Units.list
- File: src/Hardware/Driver/Units.list
- Change: add the line `src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands` after
  `src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu`.
- Why: the unit `needs` FirmwarePspSmu and is built into the kernel only from the list.
- Without it: the unit is not in any kernel image; driver-unit-check.sh still compiles and tests it.

### R4: give the GFX6 DMA semaphore timer offsets and the GFX6 DMA poll packet
- File: docs/Hardware/AMD/SouthernSeaIslands.md (sections 7.10 and 10.8) and docs/Hardware/AMD/SouthernSeaIslands.Registers.md (GFX6)
- Change: give the offsets of `DMA_SEM_INCOMPLETE_TIMER_CNTL` and `DMA_SEM_WAIT_FAIL_TIMER_CNTL` of each GFX6 DMA engine, and the GFX6
  DMA POLL_REG_MEM packet layout (9.4 names "a poll packet" without one).
- Why: 7.10 step 2 writes the timers by name only, and 9.4 asks for a wait after the invalidate.
- Without it: the timers keep their reset values and the GFX6 DMA TLB flush ends at the invalidate write (AmdSiDmaPacketsTest
  checks that form).


### R5: complete the clock- and power-gating steps of 15.1 / 15.2
- File: docs/Hardware/AMD/SouthernSeaIslands.md (sections 15.1 and 15.2)
- Change: 15.2 DMA power gating: `DMA_PGFSM_WRITE`, `DMA_PGFSM_CONFIG` and `DMA_PG` are written once (engine 0 offsets), not per engine. 15.1 UVD, radeon GFX7: no `CG_CGTT_LOCAL_*` writes, and the disable clears 0xFFF from `UVD_CGC_MEM_CTRL` (GFX6 clears 0x3FFF). 15.1 graphics, GFX6: after clearing the context busy / empty enables, read `DB_DEPTH_INFO` and wait for `RLC_STAT` & 0xF == 0x6. 15.2 graphics CGPG disable on GFX6: clear `AUTO_PG_EN`, then read `DB_RENDER_CONTROL`; CGPG set-up also clears `PG_AFTER_GRBM_REG_ST`. The UVD dynamic clock mode both drivers program at start (`CG_DT` 1, `CLK_OD` 4, radeon's hardware mode with bits 30:11 set and `UVD_CGC_CTRL2` 0).
- Why: the unit implements these from radeon (consulted to resolve them); the document should say so, so that the next reader does not need the reference.
### R6: give units the platform's video BIOS copies
- File: src/Hardware/Driver/DriverRegistry.hpp (`DriverServices`) and the platform code behind it
- Change: a service that returns, for a PCI function, the image of the ACPI ATRM method (the 4 KB-piece calls), the matching ACPI VFCT
  image, and the ROM image the EFI PCI I/O protocol handed over (`RomImage`).
- Why: AtomBios.md 7.1.1 puts these first in amdgpu's order, and some laptops and most APUs have no other copy.
- Without it: `AmdSiVbiosSources` reads them only through a caller's `IAmdSiPlatformVbios`; the registration gives none, so an APU or a
  laptop without a ROM BAR image is refused with "no video BIOS image".

### R7: give the DCE 6 / DCE 8 register tables the CRTC update locks
- File: src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore (the DCE 6 / DCE 8 register tables) and DisplayCore.RegistersDce.md
- Change: resolve `CrtcMasterUpdateLock` and `CrtcMasterUpdateMode` (and add `CrtcUpdateLock`) for Dce60 / Dce64 / Dce80 / Dce81 / Dce83,
  at 0x6EF4 / 0x6EF8 / 0x6ED4 plus the CRTC block offsets.
- Why: the tables give them no instance; 7.4 step 3 and the resume need them.
- Without it: `AmdSiDisplay` uses its own constants (open gaps), checked by AmdSiDisplayTest.

### R8: let the AmdVideo rings use memory the family unit supplies
- File: src/Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp/.cpp (and AmdVideoUvdCodecDevice)
- Change: a ring and fence memory supplier (a CPU view plus the device address the engine uses), so that a family unit can hand over
  GART-mapped memory instead of the ring allocating `DmaBuffer`s and emitting their bus addresses.
- Why: SI / CIK UVD and VCE reach system memory only through the GART (SouthernSeaIslands.md 7.4 step 9, VideoCodecs.md 13.1); a bus
  address is not an address these engines can use.
- Without it: the engines are brought up and tested by `AmdSiVideo` (I2b), but there is no codec device (I2c). Also: the unit's
  Driver.unit names the library sources its engines use on each test line, as the Vega unit does, since `needs:` would link the whole
  library (whose codec device needs the software codecs) into every test.

## Last check

Wave 2 review pass, 2026-12-30: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands --clean`
passed at the start (56 sources, x86_64, aarch64 and riscv64 with 0 warnings, loongarch64 with the 112 lines of the toolchain's lp64s
ABI notes, the open gap; all 50 tests under ASan / UBSan). The review added the 14.2 error sources (184 / 185, 241 / 247, 230 / 231
counted with the event kept), the 15.6 recovery of the device (`AmdSiDevice::recover()`), the idle DMA status of the board model, and
AmdSiDeviceTest `test_error_sources` / `test_recover`; the check passed again afterwards (56 sources, 0 warnings on x86_64, aarch64 and
riscv64, all 50 tests) and AmdSiDeviceTest passed under
`-fsanitize=thread` (build/hosttmp/AmdSi/tsan/run.sh, `setarch -R`): no report.

Wave 2 implementation pass 6 (fourth series, H4b1 and the full-PowerPlay device runs), 2026-12-30:
`scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands` passed in full: 56 sources, x86_64, aarch64 and
riscv64 with 0 warnings, loongarch64 with 112 lines of the toolchain's lp64s ABI notes (the open gap), all 50 tests passed under ASan /
UBSan, the changed AmdSiDeviceTest / AmdSiDevicePumpTest (`test_info`, `test_ci_dpm`, `test_si_dpm`, the sensors in `test_kv_dpm`),
AmdSiCiPowerTest and AmdSiKvDpmTest among them.

Wave 2 implementation pass 5 (I2b), 2026-12-30: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands`
passed in full: 56 sources, x86_64, aarch64 and riscv64 with 0 warnings (after removing an unused field the first run reported),
loongarch64 with 112 lines of the toolchain's lp64s ABI notes (the open gap), all 50 tests passed under ASan / UBSan, the new
AmdSiVideoTest and the changed AmdSiDeviceTest (`test_video`) among them; AmdSiVideoTest, AmdSiDeviceTest, AmdSiVideoClocksTest and
AmdSiPageTablesTest run again after that change.

Wave 2 implementation pass 4 (fourth series, J5d2b), 2026-12-30: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands`
passed in full: 55 sources, x86_64, aarch64 and riscv64 with 0 warnings, loongarch64 with 110 lines of the toolchain's lp64s ABI notes
(the open gap; two more for the new source), all 49 tests passed under ASan / UBSan, the new AmdSiSiPowerTest and the changed
AmdSiSmcTest, AmdSiInfoTest, AmdSiDeviceTest, AmdSiCiPowerTest, AmdSiMcRegistersTest and AmdSiBandwidthClocksTest among them.

Wave 2 implementation pass 3 (J5d2a), 2026-12-30: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands`
passed in full: 54 sources, x86_64, aarch64 and riscv64 with 0 warnings, loongarch64 with 108 lines of the toolchain's lp64s ABI notes
(the open gap; two more for the new source), all 48 tests passed under ASan / UBSan, AmdSiSiDpmTest and the changed AmdSiDpmLevelsTest
among them.

Wave 2 implementation pass 2 (J5d1), 2026-12-30: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands`
passed in full: 53 sources, x86_64, aarch64 and riscv64 with 0 warnings, loongarch64 with 106 lines of the toolchain's lp64s ABI notes
(the open gap; two more for the new source), all 47 tests passed under ASan / UBSan, AmdSiPowerTuneTest among them. The generator was
run again: every other generated header came out unchanged.

Wave 2 implementation pass 1 (fourth series, J5e2), 2026-12-30: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands`
passed in full: 52 sources, x86_64, aarch64 and riscv64 with 0 warnings, loongarch64 with 104 lines of the toolchain's lp64s ABI notes
(the open gap; two more for the new source), all 46 tests passed under ASan / UBSan, AmdSiCiPowerTest among them.

Independent review, 2026-12-29: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands --clean` passed
in full (51 sources; x86_64, aarch64 and riscv64 with 0 warnings; loongarch64 with the 102 toolchain ABI notes of the open gaps; all
45 tests passed). The review compared all 620 register offsets and constants of `AmdSiRegisters.hpp` that the Registers companion
names with the companion (no difference) and the hand-typed constants of the MC register table, the leakage patch, the IH set-up and
the GFX6 / SMU7 firmware headers with the document. It added the MaxOnDc limit's VDDCI, engine and memory clock to `CiPowerPlay` and the
DC maximum VDDCI patch of 5.5 to `ci_patch_leakage` (AmdSiCiDpmTest, AmdSiLeakageTest), and made `dpm_status()` of a discrete card
with DPM asked for say that discrete DPM is not implemented instead of "off" (AmdSiDeviceTest); the targeted re-run after those edits:

```
compile x86_64: ok (51 sources, 0 warnings)
compile aarch64: ok (51 sources, 0 warnings)
compile riscv64: ok (51 sources, 0 warnings)
compile loongarch64: ok (51 sources, 102 warnings)   (toolchain ABI notes, see open gaps)
test AmdSiCiDpmTest: passed
test AmdSiLeakageTest: passed
test AmdSiThermalTest: passed
test AmdSiDeviceTest: passed
driver-unit-check: AmdSi passed
```

Earlier runs:

Wave 2 implementation pass 6 of the second series, 2026-12-29. A full run before the pass's changes (49 sources, every test below but the
two new ones, passed), then, after `AmdSiMcRegisters` and `AmdSiLeakage` were added, `scripts/driver-unit-check.sh
src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands --test AmdSiMcRegistersTest --test AmdSiLeakageTest`, which compiles all 51 sources
with the kernel flags of every architecture:

```
compile x86_64: ok (51 sources, 0 warnings)
compile aarch64: ok (51 sources, 0 warnings)
compile riscv64: ok (51 sources, 0 warnings)
compile loongarch64: ok (51 sources, 102 warnings)   (toolchain ABI notes, see open gaps)
test AmdSiMcRegistersTest: passed
test AmdSiLeakageTest: passed
driver-unit-check: AmdSi passed
```

The full run:

```
compile x86_64: ok (49 sources, 0 warnings)
compile aarch64: ok (49 sources, 0 warnings)
compile riscv64: ok (49 sources, 0 warnings)
compile loongarch64: ok (49 sources, 98 warnings)   (toolchain ABI notes, see open gaps)
test AmdSiChipTest: passed
test AmdSiRegisterAccessTest: passed
test AmdSiGoldenTest: passed
test AmdSiFirmwareTest: passed
test AmdSiSmcTest: passed
test AmdSiMcTest: passed
test AmdSiRegistrationTest: passed
test AmdSiVmTest: passed
test AmdSiPageTablesTest: passed
test AmdSiIhTest: passed
test AmdSiPm4Test: passed
test AmdSiCommandCheckTest: passed
test AmdSiCpTest: passed
test AmdSiGfxTest: passed
test AmdSiClearStateTest: passed
test AmdSiRingTest: passed
test AmdSiDmaPacketsTest: passed
test AmdSiDmaTest: passed
test AmdSiResetTest: passed
test AmdSiSurfaceTest: passed
test AmdSiPcieTest: passed
test AmdSiBacoTest: passed
test AmdSiDmaSubwindowTest: passed
test AmdSiComputeTest: passed
test AmdSiFenceTest: passed
test AmdSiRlcBuffersTest: passed
test AmdSiGatingTest: passed
test AmdSiDispatchTest: passed
test AmdSiDeviceTest: passed
test AmdSiDevicePumpTest: passed
test AmdSiInfoTest: passed
test AmdSiVbiosTest: passed
test AmdSiDrawTest: passed
test AmdSiVideoClocksTest: passed
test AmdSiDisplayTest: passed
test AmdSiThermalTest: passed
test AmdSiBandwidthClocksTest: passed
test AmdSiAudioTest: passed
test AmdSiDpmLimitsTest: passed
test AmdSiDpmTimingTest: passed
test AmdSiDpmLevelsTest: passed
test AmdSiKvDpmTest: passed
test AmdSiCiDpmTest: passed
driver-unit-check: AmdSi passed
```

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands --test AmdSiIhTest
```

Tests (50, all in `Driver.unit`; AmdSiSiPowerTest (threads), AmdSiSiDpmTest (threads), AmdSiPowerTuneTest (threads), AmdSiCiPowerTest (threads), AmdSiMcRegistersTest (threads), AmdSiLeakageTest, AmdSiThermalTest (threads), AmdSiBandwidthClocksTest, AmdSiCiDpmTest (threads), AmdSiKvDpmTest (threads), AmdSiDpmTimingTest, AmdSiDpmLevelsTest, AmdSiAudioTest (threads; also built with `-fsanitize=thread` under `setarch -R` in build/hosttmp/amdsi-scratch, this pass: no report), AmdSiDpmLimitsTest, AmdSiCommandCheckTest, AmdSiGatingTest, AmdSiDispatchTest, AmdSiInfoTest, AmdSiVbiosTest, AmdSiDrawTest, AmdSiVideoClocksTest and AmdSiDisplayTest (threads; also built with `-fsanitize=thread` under `setarch -R` in build/hosttmp/amdsi-tsan, wave 3 pass 1: no report) besides the ones named here): AmdSiChipTest, AmdSiRegisterAccessTest, AmdSiGoldenTest, AmdSiFirmwareTest, AmdSiSmcTest,
AmdSiMcTest, AmdSiRegistrationTest, AmdSiVmTest, AmdSiPageTablesTest, AmdSiIhTest, AmdSiPm4Test, AmdSiCpTest, AmdSiGfxTest,
AmdSiClearStateTest, AmdSiRingTest, AmdSiDmaPacketsTest, AmdSiDmaTest, AmdSiResetTest, AmdSiSurfaceTest, AmdSiPcieTest,
AmdSiBacoTest, AmdSiDmaSubwindowTest, AmdSiComputeTest, AmdSiFenceTest (threads), AmdSiRlcBuffersTest, AmdSiDeviceTest (threads:
the work thread delivers the fences) and AmdSiDevicePumpTest (the same file with the kernel stubs: no thread, every wait processes the
IH). AmdSiDeviceTest and AmdSiFenceTest were also built with `-fsanitize=thread` and run under `setarch -R` with no report
(2026-12-23, wave 2 pass 2). The seven that run several threads (AmdSiRegisterAccessTest, AmdSiSmcTest,
AmdSiPageTablesTest, AmdSiIhTest, AmdSiRingTest, AmdSiDmaTest, AmdSiComputeTest) were also built with `-fsanitize=thread` (the
sources and flags of `scripts/driver_units.py test-command`, run under `setarch -R`) and pass with no report (2026-12-23). The IH
write-pointer mirror is read with an acquire load and the IH model writes it with a release store; before that, TSan reported the
mirror and the entries as racing. The review of 2026-12-29 ran AmdSiRegisterAccessTest, AmdSiFenceTest, AmdSiInfoTest (readers on
four threads), AmdSiIhTest and AmdSiDeviceTest under `-fsanitize=thread` again (build/hosttmp/amdsi-tsan): no report. It also
regenerated every table header from the companions into a scratch tree and compared them: all eight are byte-identical.

On real hardware look first at the instance status: `running`; `identified` (a probe: no firmware source or the engines switched
off; `identified (display registers unknown)`: DisplayCore gave no CRTC registers for the chip's DCE); or the reason start failed: `no register BAR`, `not answering`, a firmware error with the file name (`not found:
amdgpu/<chip>_pfp.bin`: the files are not installed yet), `not posted (ASIC_Init needs AtomBios)`, or the bring-up step
(`memory controller busy`, `RLC start failed`, `CP ring test failed`, `CP IB test failed`: the fence interrupt did not come, ...). Then
`AmdSiEngines::report()`: the 18.6 self-test result, every ring and IB test, the MC microcode state, the GART placement.

Regenerate the tables (also `AmdSiMqdLayout.hpp` from the Structures companion and `AmdSiStateRegisters.hpp` from the StateRegisters companion) after a change of the document: `python3 -I src/Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/generate_tables.py`.
