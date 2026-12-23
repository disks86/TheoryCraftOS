# Radeon KMS core (R100 to Sea Islands common parts): state of the driver unit

Unit folder `src/Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/`, manifest `Driver.unit`, unit name `AmdRadeon`, namespace
`hardware::amd_radeon`. It is a **library unit**: it registers no driver (no `register:` line), because the PCI devices belong to the
family units of wave 2 (R100/R300, R600/R700, Evergreen/Northern Islands, Southern/Sea Islands), which link these sources and build
on them. It compiles for x86_64, aarch64 and riscv64 (`arch:` line); its sources are in no kernel image until a family unit that
uses them is integrated. What it offers upward: chip identification from the 699-entry device table and every per-family rule of
sections 1, 4, 7.1, 14, 15.2 and 16 (`AmdRadeonChip`); register access over an `IRegisterSpace` with MM_INDEX, the PLL pair and its
three errata, the fifteen other index/data pairs and golden tables (`AmdRadeonRegisterAccess`), and an `IAtomHost` for the existing ATOM
interpreter (`AmdRadeonAtomHost`); the video BIOS search, checks, VFCT walk, disabled-ROM procedures, posted test and scratch registers
(`AmdRadeonBios`); firmware headers, UVD/VCE file choice and versions, legacy microcode sizes (`AmdRadeonFirmware`); VRAM/GTT placement
and the GART (`AmdRadeonMemory`); write-back layout, rings and fences (`AmdRadeonRing`); the pixel PLL searches (`AmdRadeonPll`); the
submission structure, relocations and packet walker (`AmdRadeonCs`); the per-client VM page tables and VM IDs (`AmdRadeonVm`); the IB
pool, IB scheduling, semaphores and ring/IB tests (`AmdRadeonSubmit`); the BIOS scratch device bits (`AmdRadeonScratch`); interrupt
reference counts and deferred events (`AmdRadeonIrq`); the INFO request and GEM_VA checks (`AmdRadeonInfo`); the GEM buffer requests and handles (`AmdRadeonGem`); HDMI and DisplayPort audio (`AmdRadeonAudio`); connector detection and the sink's bits per colour (`AmdRadeonConnector`); the COMBIOS tables of
pre-ATOM boards (`AmdRadeonCombios`) and their scripts and memory sizing (`AmdRadeonCombiosScripts`); the legacy CRTCs, surface,
palette, pixel PLLs and panel scaler (`AmdRadeonLegacyCrtc`); the legacy encoders (`AmdRadeonLegacyEncoders`) and TV-out
(`AmdRadeonLegacyTv`); the DDC lines, bit-banged I2C, both hardware I2C engines and the DDC router (`AmdRadeonI2c`); the cursor
(`AmdRadeonCursor`); the native AUX engine, I2C over AUX, link configuration and panel mode (`AmdRadeonDp`); the AVIVO/DCE surface,
flips, LUT and scan-out position (`AmdRadeonScanout`); the PLL choice (`AmdRadeonPllChoice`); scaling and underscan
(`AmdRadeonScaling`); the legacy clocks (`AmdRadeonLegacyClocks`); the power profiles (`AmdRadeonPmProfile`); the UVD decoder block, its UPLL and clock gating (`AmdRadeonUvd`), its stream checker and
sessions (`AmdRadeonUvdCs`) and its CI/KV DPM and power gating (`AmdRadeonUvdDpm`); the VCE encoder block and the video idle timer
(`AmdRadeonVce`), its stream checker and kernel IBs (`AmdRadeonVceCs`); AGP (`AmdRadeonAgp`); ACPI ATIF/ATCS/ATPX/ATRM (`AmdRadeonAcpi`); suspend, resume and reset (`AmdRadeonPowerCycle`); the clock-change procedure and dynpm (`AmdRadeonPmChange`); link training (`AmdRadeonDpTrain`); and generated constant headers (registers, legacy registers, user-interface constants and structure layouts). Written from
[docs/Hardware/AMD/RadeonKmsCore.md](../../AMD/RadeonKmsCore.md) and its companions. Complete against register models and made-up
images in host tests only. **It has never run on hardware or under QEMU** (QEMU has no Radeon of these generations).

State after the next round's implementation pass 6 of 6: pass 6 added the GEM buffer requests (L2: CREATE, USERPTR, MMAP, SET_DOMAIN,
WAIT_IDLE, BUSY, SET/GET_TILING, OP, GEM_INFO and the handle table, `AmdRadeonGem`), HDMI and DisplayPort audio on DCE3.2 and
DCE6/DCE8 (Platform 3, `AmdRadeonAudio`) and connector detection with the maximum bits per colour (Platform 5, `AmdRadeonConnector`),
which completes the checklist. Pass 5 added the ATOM encoders (G20): encoder modes, DIG assignment and the
DIG blocks, every revision of DIGxEncoderControl, the UNIPHY/LVTMA transmitter, ExternalEncoderControl, the DAC/TV/DVO/LVDS/TMDS
encoder tables, the OutputControl tables, EnableYUV, the encoder side of SelectCRTC_Source, the eDP panel power, the DPMS orders of
every generation, prepare (with the scratch output lock), mode set, commit, disable, init, analog and bridge load detection, and the
DisplayPort training tables over the runner (`AmdRadeonAtomDpTables`), plus the backlight level through the scratch and the tables, and the backlight policy of Platform 4 (`AmdRadeonBacklight`).
Pass 4 added the ATOM table-call layer (a locked runner over the shared
interpreter, bounds-checked parameter blocks, the parameter structures, table indexes and constants generated from the AtomBios
companions), the CRTC tables and sequences (G12), PLL programming through ATOM with spread spectrum and the display-engine clock (G18)
and the ATOM I2C channel (G22b). Pass 3 added the VCE stream checker and kernel IBs (H12), the clock-change procedure and dynpm (J3), suspend, resume, GPU reset and the PCI reset (J4, J5), AGP (K1), ACPI (K2) and DisplayPort link training (G27). Pass 2 added the UVD block in full (H1 to H8) and VCE firmware placement,
resume, start, rings and ring test (H9 to H11). Before that, pass 1 had done identification, register access (with the I/O-port path), BIOS (with the
scratch device bits), firmware, memory placement, GART and VM, rings, fences, IB scheduling, semaphores, ring/IB tests,
command-stream parsing, interrupts, INFO and the GEM_VA checks, the PLL searches, every COMBIOS table and script, the whole legacy
display path (CRTCs, encoders, TV-out), the I2C methods other than the ATOM table, the cursor, the AVIVO/DCE scan-out, the PLL choice,
scaling, DisplayPort AUX (both paths) and link configuration, the legacy clocks and the power profiles (see the checklist at
the end of this file).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1, 4, 7.1, 7.4 (rules), 14, 15.2, 16: families, device table, bus flags, quirks, MSI, DPM choice, VM/GART sizes | `AmdRadeonFamily.{hpp,cpp}`, `AmdRadeonPciIds.inc` (generated) | `AmdRadeonFamilyTest` | complete |
| PciIds, Combios, Registers, LegacyRegisters, Uapi companions | `generate_tables.py` → `AmdRadeonPciIds.inc`, `AmdRadeonCombiosTables.inc`, `AmdRadeonRegisters.hpp`, `AmdRadeonLegacyRegisters.hpp`, `AmdRadeonUapi.hpp` | compiled by every unit source and test | complete (20 UMS-only ioctl numbers not generated, see Open gaps) |
| 5, 6.1 to 6.3: direct and indexed access, the I/O-port path, PLL errata, index/data pairs, golden tables | `AmdRadeonRegisterAccess.{hpp,cpp}` | `AmdRadeonRegisterAccessTest` (threads) | complete (the kernel-side port space is integration request R1) |
| ATOM host (AtomBios.md interface) | `AmdRadeonRegisterAccess.{hpp,cpp}` (`AmdRadeonAtomHost`) | `AmdRadeonRegisterAccessTest` | complete for registers, MC, PLL, delays; IIO accesses offered as `read_io`/`write_io` (the interpreter reaching them is integration request R2) |
| 7.2, 7.3, 7.5 (scratch save/restore) | `AmdRadeonBios.{hpp,cpp}` | `AmdRadeonBiosTest` (truncation and bit flips) | complete |
| 7.5, 12.5, Combios 7: scratch start-up values, output lock, connected/active/CRTC/DPMS device bits (ATOM and COMBIOS) | `AmdRadeonScratch.{hpp,cpp}` | `AmdRadeonScratchTest` (threads) | complete |
| 8.1 to 8.4 | `AmdRadeonFirmware.{hpp,cpp}` | `AmdRadeonFirmwareTest` (truncation and bit flips) | complete |
| 9.1, 9.2 | `AmdRadeonMemory.{hpp,cpp}` | `AmdRadeonMemoryTest` | complete (family table writes and TLB flush behind `IAmdRadeonGartHardware`) |
| 7.4 (write-back layout), 10.1, 10.3 | `AmdRadeonRing.{hpp,cpp}` | `AmdRadeonRingTest` (threads) | complete (family packets behind `IAmdRadeonRingHardware`) |
| 12.2 | `AmdRadeonPll.{hpp,cpp}` | `AmdRadeonPllTest` | complete |
| 9.3 (VM geometry, entry flags, update primitive, fragments, mapping, VM IDs) | `AmdRadeonVm.{hpp,cpp}` | `AmdRadeonVmTest` (allocation failure at every step, eight threads on the IDs) | complete (family packets through `AmdRadeonVmUpdate` ops) |
| 9.4, 10.2, 10.4, 10.6: domains, IB pool, UVD segment, IB scheduling, semaphores and CPU fallback, ring and IB tests | `AmdRadeonSubmit.{hpp,cpp}` | `AmdRadeonSubmitTest` (made-up CP in `tests/FakeAmdRadeonCp.hpp`, four threads) | complete (family packets behind `IAmdRadeonCpPackets`) |
| 10.5, 17 (CS): chunks, FLAGS, ring selection, relocations and priorities, validation order, packet headers, NOP relocation | `AmdRadeonCs.{hpp,cpp}` | `AmdRadeonCsTest` (truncation and bit flips) | complete (per-family packet checkers are the family units') |
| 14: interrupt sources, reference counts, clear-all, deferred hot-plug/DP/audio/thermal, IH write pointer | `AmdRadeonIrq.{hpp,cpp}` | `AmdRadeonIrqTest` (threads) | complete (registers behind `IAmdRadeonIrqHardware`) |
| 17: INFO (every request, inputs, grants, READ_REG whitelist), GEM_VA checks | `AmdRadeonInfo.{hpp,cpp}` | `AmdRadeonInfoTest` (truncation, bit flips, threads) | complete (the other GEM requests are `AmdRadeonGem`) |
| Combios 1 to 5, 9 to 12: ROM header, table pointers, DDC/I2C, PLL/clock info, DAC/TV/LCD/DFP, external TMDS tables, connectors and the 38 built-in board tables, POWERPLAY, OVERDRIVE, hard-coded EDID | `AmdRadeonCombios.{hpp,cpp}`, `AmdRadeonCombiosTables.inc` (generated) | `AmdRadeonCombiosTest` (made-up ROMs from `tests/FakeAmdRadeonCombios.hpp`; truncation and bit flips) | complete |
| Combios 4, 6, 8: MMIO/PLL/RAM-reset scripts, memory size and probe, board initialisation order, external TMDS initialisation | `AmdRadeonCombiosScripts.{hpp,cpp}` | `AmdRadeonCombiosScriptsTest` (made-up PLL, VRAM and I2C; truncation and bit flips) | complete (the I2C transfer is the caller's `IAmdRadeonCombiosI2c`) |
| 12.3, LegacyDisplay 1 to 4: timing, CRTC control, on/off, surface, palette, P1PLL/P2PLL, RMX | `AmdRadeonLegacyCrtc.{hpp,cpp}` | `AmdRadeonLegacyCrtcTest` (exact register and PLL write sequences, bounded waits, refusals) | complete |
| 12.4, LegacyDisplay 5 to 8: LVDS with power sequence and backlight, primary DAC and load detection, TV DAC routing and CRT/TV/R200 probes, internal and external TMDS, output lock | `AmdRadeonLegacyEncoders.{hpp,cpp}` | `AmdRadeonLegacyEncodersTest` | complete |
| LegacyDisplay 9: TV-out timing sets, code tables, derived registers, TV PLL lock test, host FIFO, CRTC and PLL values | `AmdRadeonLegacyTv.{hpp,cpp}` | `AmdRadeonLegacyTvTest` | complete |
| 12.11, LegacyDisplay 10: line records, bit-banged I2C, I2C_CNTL engine, R500 DC_I2C engine, method choice, DDC router, COMBIOS buses | `AmdRadeonI2c.{hpp,cpp}` | `AmdRadeonI2cTest` (four threads on the shared engine; `tests/FakeAmdRadeonI2c.hpp`) | complete (the ATOM table method is `AmdRadeonAtomI2c`) |
| 12.13: cursor, all three layouts, clipping, out-of-view hiding, AVIVO width quirk | `AmdRadeonCursor.{hpp,cpp}` | `AmdRadeonCursorTest` (four threads on one cursor) | complete |
| 12.12: native AUX engine with the DP retry rules, DPCD and I2C over AUX; ATOM AUX hot-plug argument; link configuration, DP 1.2 test, mode validation, panel mode | `AmdRadeonDp.{hpp,cpp}` | `AmdRadeonDpTest` (made-up engine and sink in `tests/FakeAmdRadeonAux.hpp`, four threads) | complete |
| 12.6: AVIVO and DCE surface base, format, swap, tiling, viewport; page flip; LUT and DCE5+ colour pipeline; scan-out position (also legacy) | `AmdRadeonScanout.{hpp,cpp}` | `AmdRadeonScanoutTest` (two CRTCs loading LUTs at once) | complete |
| 12.7, 12.6 (PLL off at CRTC disable) | `AmdRadeonPllChoice.{hpp,cpp}` | `AmdRadeonPllChoiceTest` | complete |
| 12.9: ratios, scaler mode, underscan borders, DATA_FORMAT interleave | `AmdRadeonScaling.{hpp,cpp}` | `AmdRadeonScalingTest` | complete (the table calls are in `AmdRadeonAtomCrtc`) |
| 15.1: legacy clock read-back and engine clock change | `AmdRadeonLegacyClocks.{hpp,cpp}` | `AmdRadeonLegacyClocksTest` | complete |
| 15.2: profile tables and profile selection; 15.3: the hwmon fan PWM conversion (percent * 255 / 100 and back) | `AmdRadeonPmProfile.{hpp,cpp}` | `AmdRadeonPmProfileTest` | complete (sensors and fan registers are the family units', 15.3) |
| 13.1: UVD generations, chip ids, buffer and cache windows, resume, start/stop with the bounded VCPU wait, chip fixes, ring packets, ring test, init, kernel messages, IB test, UPLL search and handshake, clock gating | `AmdRadeonUvd.{hpp,cpp}` | `AmdRadeonUvdTest` (made-up block in `tests/FakeAmdRadeonUvd.hpp`, four threads sending messages) | complete |
| 13.1: UVD stream checker (message parsing, DPB minimum, buffer sizes and segments, patching), the 30-slot session table, client close | `AmdRadeonUvdCs.{hpp,cpp}` | `AmdRadeonUvdCsTest` (truncation and bit flips, four threads on the sessions); `AmdRadeonUvdTest` (close) | complete |
| 13.1, 15: UVD DPM on Sea Islands (boot level, enabled mask, MCLK level 0) and KV power gating | `AmdRadeonUvdDpm.{hpp,cpp}` | `AmdRadeonUvdTest` | complete |
| 13.2: VCE versions, buffer size, VCE 1.0 signature block, 1.0/2.0 resume with the signature check, start with the bounded firmware wait, ring commands, END ring test, MGCG; the video idle timer of 13.1/13.2 | `AmdRadeonVce.{hpp,cpp}` | `AmdRadeonVceTest` (made-up block in `tests/FakeAmdRadeonVce.hpp`; truncation and bit flips of the signature block; five threads on the idle timer) | complete |
| 13.2: VCE stream checker (packet walk, session table of 16, relocations, image size, slot clean-up), kernel create/destroy IBs, IB test, client close | `AmdRadeonVceCs.{hpp,cpp}` | `AmdRadeonVceCsTest` (truncation and bit flips, four threads on the sessions, executing VCE ring) | complete |
| Platform 1: AGP mode, rate defaults and forced rates, the 27 quirks (generated), aperture check, resume | `AmdRadeonAgp.{hpp,cpp}`, `AmdRadeonAgpQuirks.inc` (generated) | `AmdRadeonAgpTest` | complete (the bridge is the caller's `IAmdRadeonAgpBridge`) |
| 7.5, 4, 15.4: suspend, resume, GPU reset with ring backup, replay and the retry, PCI configuration reset | `AmdRadeonPowerCycle.{hpp,cpp}` | `AmdRadeonPowerCycleTest` (exact step orders, every failure, locked-up ring, wrap-around backup, two threads) | complete (family steps behind `IAmdRadeonPowerHooks`) |
| 15.2: profile clock-change procedure, BTC memory rule, dynpm state machine | `AmdRadeonPmChange.{hpp,cpp}` | `AmdRadeonPmChangeTest` | complete (clock calls behind `IAmdRadeonPmHooks`) |
| Platform 2: ATIF, ATCS, ATPX, ATRM, the size-field rule and lists | `AmdRadeonAcpi.{hpp,cpp}` | `AmdRadeonAcpiTest` (truncation and bit flips of every reply) | complete (evaluation behind `IAmdRadeonAcpi`) |
| 12.12: link training (source path, pattern 3, table calls, retrain test) | `AmdRadeonDpTrain.{hpp,cpp}` over `hardware::DpLinkTrainer` | `AmdRadeonDpTrainTest` (exact DPCD and table order, waits, every failure) | complete |
| AtomBios companions (CommandParams, DataTables, Constants) | `generate_tables.py` → `AmdRadeonAtomParams.hpp` (59 parameter structures with offsets and bit fields, 114 table indexes with the atombios.h aliases, 1939 constants) | compiled by the ATOM sources and tests | complete (114 constants whose value is an expression of other names or a macro are not representable; none is used) |
| 12.5, AtomBios.md 12.7: table runner (one lock around the shared interpreter, the 64-byte parameter block as dwords, scratch copy-out, revision lookup), parameter block with field and width checks | `AmdRadeonAtomCall.{hpp,cpp}` | `AmdRadeonAtomCallTest` (the real `hardware::AtomBios` running made-up tables; four threads on one interpreter) | complete |
| 12.5, 12.6, 12.9: EnableCRTC, EnableCRTCMemReq, BlankCRTC (DCE8 VGA bit), EnableDispPowerGating, UpdateCRTC_DoubleBufferRegisters, SetCRTC_UsingDTDTiming, SetCRTC_Timing, SetCRTC_OverScan, EnableScaler, SelectCRTC_Source v1 to v3, EnableYUV; DPMS, prepare, commit, the timing table per generation; overscan values | `AmdRadeonAtomCrtc.{hpp,cpp}` | `AmdRadeonAtomCrtcTest` (bytes of every table, register and table order, bit flips of the timing) | complete |
| 12.6 to 12.8: search flags, deep colour, AdjustDisplayPll v1.1 to v1.3, SetPixelClock v1.1/1.2/1.3/1.5/1.6, SS amount and step, the five EnableSpreadSpectrumOnPPLL forms and the register clear, the set-up sequence, display-engine clock, PLL off, the SS source of each output | `AmdRadeonAtomPll.{hpp,cpp}` | `AmdRadeonAtomPllTest` | complete (reading the SS entries out of the BIOS data tables is the family unit's) |
| 12.11: ProcessI2cChannelTransaction as an `II2cBus` (write chunks of 3, read chunks of 255, the probe) | `AmdRadeonAtomI2c.{hpp,cpp}` | `AmdRadeonAtomCallTest` (real interpreter, four threads on one bus) | complete |
| 12.10: encoder modes, DIG assignment and DIG blocks, DIGxEncoderControl v1 to v5, UNIPHY/LVTMA transmitter v1 to v6, ExternalEncoderControl, DAC/TV/DVO/LVDS/TMDS encoder tables, OutputControl tables, EnableYUV routing, SelectCRTC_Source as the encoder fills it, DPEncoderService, eDP panel power, backlight, DPMS orders, prepare/mode set/commit/disable/init, DAC and bridge load detection; the DP training tables | `AmdRadeonAtomEncoder.{hpp,cpp}` (with `AmdRadeonBiosScratch::set_backlight_level`/`exchange_s3`) | `AmdRadeonAtomEncoderTest` (bytes of every revision, the DPMS orders per generation, the quirks, refusals, a failing step, eight threads on the DIG blocks, four on DPMS) | complete |
| Platform 4: the backlight owner (native legacy or ATOM, ACPI video, Apple gmux) and the ATOM start-up level | `AmdRadeonBacklight.{hpp,cpp}` (setting the level: `AmdRadeonAtomEncoder::set_backlight`, `AmdRadeonLegacyEncoders`) | `AmdRadeonBacklightTest` (four threads on the scratch) | complete |
| 17 (GEM): GEM_INFO, CREATE (alignment, size, domain retry, flag masking), USERPTR (checks and order), MMAP, SET_DOMAIN, WAIT_IDLE, BUSY, SET/GET_TILING (Evergreen field checks), OP, PREAD/PWRITE refusal, per-client handles and close | `AmdRadeonGem.{hpp,cpp}` | `AmdRadeonGemTest` (allocation failure at every step, eight threads, a close during a blocked wait) | complete (buffer placement, mapping and fences behind `IAmdRadeonGemBackend`) |
| Platform 3: audio engine per chip, pins and endpoints, pin choice and sharing, descriptors, speaker allocation, lip-sync, DCE3.2/DCE6/DCE8 DTOs, ACR table and formula, audio and AVI packets, deep colour, mute, HDMI and DP mode-set orders, HDMI/DP enable | `AmdRadeonAudio.{hpp,cpp}` | `AmdRadeonAudioTest` (exact register sequences of DCE3.2, DCE6 and DCE8, four threads on one endpoint pair) | complete (the R600 and DCE4 sets are the family units', as the header says) |
| Platform 5: EDID sink facts, HPD trust rule, VGA/DVI-A, DVI-I/DVI-D/HDMI, LVDS, eDP, DisplayPort and bridges, TV, shared DDC, 1 s re-probe, RS690 floating bus, load-detection defaults, analogue conflict, BIOS EDID fallback, polling, audio decision, maximum bpc | `AmdRadeonConnector.{hpp,cpp}` | `AmdRadeonConnectorTest` (EDID truncation, every single-bit flip, random extensions; four threads detecting) | complete (hardware steps behind `IAmdRadeonConnectorProbe`) |
| Registration | none: library unit | | the family units register |
| Test models | `tests/RegisterModel.hpp`, `tests/FakeDriverTime.hpp`, `tests/DmaArena.hpp` (shared); `tests/FakeAmdRadeonBios.hpp` (made-up 512-byte BIOS image, recording source object); `tests/FakeAmdRadeonCombios.hpp` (COMBIOS image builder, a PLL behind CLOCK_CNTL_INDEX/DATA, aliasing VRAM, a recording I2C bus); `tests/FakeAmdRadeonCp.hpp` (made-up command processor: its own packet encoding, executes semaphores, fences, scratch writes and IBs); `tests/FakeAmdRadeonI2c.hpp` (GPIO I2C slave, I2C_CNTL and DC_I2C engines); `tests/FakeAmdRadeonAux.hpp` (native AUX engine with a DPCD and an EDID behind it); `tests/FakeAmdRadeonUvd.hpp` (UVD register file, VCPU, a ring controller executing type-0 writes, IBs, messages and fences); `tests/FakeAmdRadeonVce.hpp` (VCE registers, signature check, VCPU load, rings whose read pointer follows); `tests/FakeAmdRadeonAtom.hpp` (a video BIOS that knows table revisions, records every run's bytes into the event log, answers runs and fails the n-th); `tests/AtomBiosImage.hpp` (shared ATOM image builder, for the real interpreter) | | |

Structural decisions: the family-specific parts sit behind small interfaces the family units implement (`IAmdRadeonBiosSources` for
ATRM/VFCT/expansion ROM/platform ROM/aperture reads, `IAmdRadeonGartHardware`, `IAmdRadeonRingHardware`, `AmdRadeonFenceRing::ISource`,
`IAmdRadeonCpPackets` for the semaphore/VM flush/IB/fence packets, `IAmdRadeonVmTables`/`IAmdRadeonVmGart` for page-table memory,
`IAmdRadeonIrqHardware`/`IAmdRadeonIrqEvents`, `IAmdRadeonInfoState`, `IAmdRadeonUserMemory` for copies from and to the caller).
Each index/data pair has its own `kernel::Mutex` (thread context only, as section 6 allows), MM_INDEX has one, and a misaligned offset
is never put on the bus (counted in `rejected()`). Ring fences are numbered on the shared `driver::FenceTimeline`.

## Never run on hardware

Everything. No Radeon of R100 to Sea Islands is in the test machines, and QEMU emulates none of them (its `ati-vga` model is a
Rage 128 / Radeon 7000 2D subset without the BIOS, PLL or command processor these paths use). The register sequences, the errata
workarounds, the disabled-ROM procedures, the GART and ring behaviour were checked only against register models built from the
document. Nothing reaches the kernel yet: the unit has no `register:` line, and the family units that will register the PCI devices
(through `DriverRegistry` on every architecture with PCI) are not written.

## Open gaps

| Gap | Cause |
|---|---|
| I/O-port path served through a second `IRegisterSpace` (`set_io_space`) | The shared driver layer has no port-I/O space; the unit takes any `IRegisterSpace` whose offsets are port offsets from the I/O BAR, and the kernel side of it is integration request R1. Without one, `io_read`/`io_write` fail and the ATOM IIO accesses use the memory aperture (as the reference driver does when it found no I/O BAR). |
| ATOM IIO programs still reach the memory aperture | The existing interpreter (`AtomBios.hpp`, not this unit's) routes IIO reads and writes through `IAtomHost::read_register`/`write_register`; `AmdRadeonAtomHost::read_io`/`write_io` exist for it (integration request R2). On every chip of this unit the registers the IIO programs touch are also in the memory aperture, so the result is the same apart from the bus used. |
| COMBIOS TV DAC values: only the low nibble of each byte is used; an all-zero PS/2 entry falls back to the default table | From the reference (`radeon_legacy_get_tv_dac_info_from_table`); the companion gives the byte layout only. |
| COMBIOS PLL_INFO revision 10 and older: engine and memory PLL input range 40 to 500 (10 kHz) | The companion lists the fields of newer revisions only; values of the reference driver. |
| COMBIOS RAM reset SDRAM mode: the second write re-reads the register | The companion says "write twice"; the reference reads MEM_SDRAM_MODE_REG back between the writes, and the unit does too. |
| COMBIOS panel from registers: the post-divider code is converted to the divider value | The reference keeps the raw code in one place and the value in another; the unit always stores the divider. |
| COMBIOS external TMDS command 0 skips its 4-byte argument | As the companion says; the reference driver does not skip it (a parser bug there that desynchronises later commands). |
| COMBIOS script commands or wait selectors the companion does not define stop the script with `Malformed`; so do a PLL byte read-modify-write with shift 4 or more and an I2C register number above 0xff | The companion lists the defined ones only; continuing past an unknown command would execute data as commands. |
| COMBIOS OVERDRIVE revisions above 2 read as the revision 1/2 layout | No later layout is documented. |
| COMBIOS board matches for X800 Mac and SAM440EP only on PowerPC Mac kernels; RN50 board on powerpc64 | The reference compiles these matches only on those platforms (`#ifdef CONFIG_PPC_PMAC` / `CONFIG_PPC64`); the caller passes the platform. |
| COMBIOS Generic built-in table connector ids 0, 1, 2 | The companion lists the connectors of the Generic table without ids; inferred from the order. |
| COMBIOS memory probe cannot see aliasing that keeps the pattern readable | The companion's probe writes at the top of each size and reads back; memory that wraps at a size where the write lands on an address the probe does not re-read passes (test `memory_size` shows a 32 MiB-wrapping fake reading 64 MiB). Real boards report their size through MEM_CONFIG or CONFIG_MEMSIZE first. |
| COMBIOS DETECTED_MEM of 4096 MiB or more is rejected | The register field cannot describe it on these chips; taken as a corrupt table. |
| COMBIOS POWERPLAY: lanes default 16 below revision 7; a voltage settle selector above 4 reads as 0 | From the reference; the companion lists the newer fields. |
| COMBIOS connector table: a DVI-D entry with bit 4 clear is a single-link DVI-I object | As the companion's table states; not cross-checked against a board. |
| Legacy pixel PLL: the first atomic-update wait is bounded at 10 ms and both waits go on after a time-out (reported in `LegacyPllResult`) | As 12.3 step 8 and LegacyDisplay 4 recommend; the reference waits without bound. The hardware's real time is unknown (section 19). |
| Legacy pixel PLL: the R300-class reference divider always goes into bits 27:18 | 12.3 step 6 adds "if the value being restored already has bits in that field, it is written whole"; the unit programs new modes only, never restores a saved word, so the field update is the whole rule. |
| Legacy CRTC: a mode whose timing does not fit its fields, a surface outside the 128 MiB scan-out window or micro-tiled, a pitch above 0x7ff units, a palette that is not 256 entries, a post divider the PLL lacks: refused, nothing written | The document gives the field widths; the reference truncates silently. |
| DPM quirk list refuses only the automatic choice | The document lists the boards without saying whether an explicit request overrides; resolved from the reference driver (`radeon_pm_init` checks the quirk only when the module option is "auto"). |
| RS690/RS740/RS780 MC index parked at 0x1ff after a read and 0x7f after a write | The document says "clear the address"; the values are those of the reference driver (the inverted address field). RS400 parks 0xff, RV515 writes 0, RS600 nothing. |
| R600 PCIE port pair: index, read index back, data (no data read-back); CIK PCIE also reads the data back after a write | Followed the document literally; the reference driver does the same. |
| RV730 SPLL waits bounded at 100 ms and the read goes on after a time-out (`spll_timeouts` counts them) | As section 7.2 recommends; the real time needed is unknown (document section 19, hardware test 5). |
| Disabled-ROM class boundaries | Section 7.2's table says "RV770 to Cayman (before BARTS)"; the unit uses the family order (RV770 up to SUMO2 is the R700 procedure, BARTS and later, Cayman included, the NI procedure), which is what the reference driver does. |
| Firmware header extensions | Section 8.3 lists the extension fields in order without sizes; each is taken as a 32-bit word (as in the reference driver's headers). |
| SMC image sizes | Section 8.4 gives byte sizes that are not multiples of 4 (e.g. RV770 0x410d); the files on disk are padded to dwords (the reference driver checks the size aligned up to 4), so both are accepted. |
| BTC (Barts, Turks, Caicos) PFP/ME/RLC sizes | Section 8.4 names "Evergreen" and "Cayman" only; BTC uses the Evergreen sizes and Aruba the Cayman PFP/ME sizes, as in the reference driver. |
| VCE version digits | Section 8.2 says two digits each; the parser accepts one or two (the reference scans with `%2u`), so "50.0.1" and "50.00.01" both parse. |
| Legacy PLL search rounding | Section 12.2 writes the VCO and candidate clock as plain divisions; the reference driver rounds both to nearest (`radeon_div`), and the unit does too. |
| AVIVO PLL search arithmetic | Done in 64-bit integers; the reference uses 32-bit arithmetic, where `nom * ref_div * post_div` can wrap for large ratios. Results are identical where no wrap happens (checked by the exact cases). |
| AVIVO search accuracy | For some clocks the document's steps land up to about 0.6 % off without fractional feedback (221.409 MHz → 222.75 MHz); the unit gives the same answer as the document. |
| Fan PWM: a hwmon value above 255 is refused, a speed above 100 % reads as 255 | Section 15.3 gives only the percent * 255 / 100 scale; the reference multiplies an unchecked 32-bit value, which can wrap. |
| Fence reset bookkeeping | `force_complete_failed()` marks each outstanding fence failed; the shared `FenceTimeline` remembers the last 32 failures, so with more than 32 outstanding the oldest answer Done. |
| 20 UMS-only ioctl numbers not generated | Their argument types (`drm_radeon_*_t` typedefs of the user-mode-setting interface) have no layout in the Uapi companion; KMS rejects these ioctls anyway (section 17). |
| GART entries are written by the family encoder | The common flags → hardware bits mapping is per family; only the R600+ 64-bit entry is provided (`r600_pte`). |
| CS limits: at most 64 chunks and 262144 words (1 MiB) per chunk | The document gives no limit; the reference allocates whatever the caller asks. Chosen so a request cannot exhaust kernel memory; no known user space exceeds them. |
| A CS request with zero chunks succeeds and submits nothing | The document does not say; the reference returns 0 for it. |
| Unknown chunk ids are ignored; a repeated chunk id keeps the last one; zero-length IB, CONST_IB or FLAGS chunks fail | Resolved from the reference parser (`radeon_cs_parser_init`); the document lists the ids only. |
| The constant IB is dropped unless the request is VM and the chip Tahiti or later | Same source as above. |
| Relocation bounds: the unit checks that the whole 4-word entry lies in the relocation chunk | The reference checks only the index against the chunk length; the unit is stricter (a partial entry would read past the chunk). |
| A ring the request selects but that is not running is refused (-EINVAL) | The document says "ring not present"; the reference also refuses a ring that is present but not ready. |
| Semaphore fallback: when the other ring has no room for the signal, the submission waits for the fence on the CPU | The reference fails the submission instead; the document asks for the CPU fallback whenever a semaphore cannot be used. |
| Semaphores of a failed submission are released after the signalling ring's next fence | The document does not say; a signal may already be in that ring, so the slot is not reused before it has run. |
| VM ID stealing across rings: when no free ID and none of the same ring, the oldest of the lowest-numbered other ring | The document says "the one with the oldest fence"; fences of different rings are not comparable, so the order across rings is a choice (the reference compares fence sequence numbers across rings, which is meaningless). |
| ATOM scratch bits: S0 connected, S3 active (device bits), S6 accelerator request (device bits << 16); S3 CRTC bits (16 + device bit) and S2 DPMS state only before DCE4; TV/CV type bits not set on connection | The document names the registers (12.5) but not every bit; taken from the ATOM constants companion and the reference driver's `radeon_atombios_*_scratch_regs`. |
| COMBIOS CRTC-2 bits of BIOS_5 (bits 14:8 in the order LCD1, CRT1, TV1, DFP1, CRT2, CV, DFP2) and DPMS-on requests in BIOS_6 | From the Combios companion section 7; devices COMBIOS does not know (LCD2, DFP3 to DFP6) change nothing. |
| INFO values that come from the family (tile configuration, backends, pipes, tile mode arrays, clocks) | Read at start by the family units into `AmdRadeonInfoFacts`; this unit only answers. |
| INFO with a value pointer that cannot be read or written | -EFAULT, as the reference. |
| Hyper-Z / CMASK grants are released when the client closes | The document says "grants exclusive use"; release on close is the reference's `radeon_driver_postclose_kms`. |
| GEM: the buffer objects themselves (placement, eviction, CPU mapping, fences, the MMU notifier of user pointers) | Behind `IAmdRadeonGemBackend`, which the family units implement over the shared memory manager; the unit owns the request rules and the handle table. |
| GEM: alignment taken as the low 32 bits (signed; below 4096 means a page), size and alignment rounded to pages; a size above GTT size minus pinned GTT is -ENOMEM; a VRAM-only create that fails is retried with GTT added unless interrupted; WC and UC are cleared on non-PCIe RV610 to RV635 (and RV670), on 32-bit x86 and x86 without PAT, and WC when the platform cannot write-combine; a lockup (-EDEADLK) resets the GPU and returns -EAGAIN | Resolved from the reference (`radeon_gem_create_ioctl`, `radeon_bo_create`); Uapi gives the structures only. |
| GEM USERPTR: the order of checks (page alignment, unknown flags, READONLY before R600, a writable mapping needs ANONONLY and REGISTER else -EACCES) and of steps (create in CPU, attach, register, VALIDATE into GTT); SET_DOMAIN: the write domain else the read one, a CPU domain waits up to 30 s (0 left: -EBUSY), VRAM for a buffer shared through PRIME is -EINVAL; WAIT_IDLE waits 30 s and flushes HDP for VRAM placements; MMAP of a user pointer -EPERM; SET_TILING Evergreen bank width/height and macro aspect in {0,1,2,4,8}, tile splits up to 6; OP value masked to 3 bits | Resolved from the reference (`radeon_gem.c`). |
| GEM PREAD and PWRITE answer -EINVAL | They are not in the Linux 7.4 radeon ioctl table, so the DRM core refuses them; the request numbers stay reserved. |
| GEM handles: the lowest free number from 1 per client (the IDR rule); closing an unknown handle -EINVAL | From the DRM core (`drm_gem_handle_create`, `drm_gem_handle_delete`). |
| Audio: the DCE3.2 engine starts at RV730 (RV770 uses the R600 set) | Platform 3.1 lists RV770 under DCE3.2; section 1 and the reference (`ASIC_IS_DCE32`) start DCE3.2 at RV730, and the unit follows them. |
| Audio: own ACR table and formula (Platform 3.5) | The shared `Hdmi::acr` table differs from the radeon one in the 74.176 and 148.352 MHz rows, so the unit implements 3.5 itself. An N outside 128 fs/1500 to 128 fs/300 is reported in `n_out_of_range` and still used, as the reference warns and continues. |
| Audio: descriptor registers 8 (DSD) and 12 (DST) are never written; with no short audio descriptors none is written; PCM takes the descriptor with most channels and the union of all PCM stereo rates, other formats their first descriptor; speakers 5 (stereo) without an allocation block; lip-sync on DCE6 only | From the reference (`dce3_2_afmt_write_sad_regs`, `dce6_afmt_write_*`); 3.2 names the registers. |
| Audio: pin choice takes the first connected pin no other encoder uses, else shares the last connected pin; a pin is disabled when the last encoder lets go | From the reference (`dce6_audio_get_pin`); the release rule is the unit's (the reference disables a shared pin under the other encoder). |
| Audio: a mode set with audio but no pin does the video parts (deep colour, AVI) and returns NoPin; DisplayPort without audio writes nothing; DCE3.2 has no deep colour, no pin select and no enable writes (the ATOM encoder enables the HDMI block) | From the reference mode-set orders; the NoPin result is the unit's. |
| Audio: DP_SEC_CNTL 0x7280 and DP_SEC_TIMESTAMP 0x72a4 (with the DIG offsets), DCE8 DTO1 at 0x5b8/0x5bc and the DENTIST divider decode | From the EvergreenNorthernIslands and DisplayCore register companions and the reference (`dce6_dp_audio_set_dto`); 3.3 names them. |
| Connectors: the sink facts follow the DRM core (header with 6 of 8 bytes, base checksum, version 1, only digital EDIDs of revision 3 and later read CTA extensions of revision 3 and later; HDMI VSDB payload 5+, deep colour 6+, TMDS clock 7+; HDMI Forum VSDB/SCDB clock only above 340 MHz; EDID 1.3 DFP 8 bits; EDID 1.4 depth overrides the HDMI value); blobs up to 512 bytes (three extensions), DisplayID CTA blocks not read | From the reference (`drm_edid.c`); section 5 says "the EDID value". Sinks with the CTA block past the third extension or only in DisplayID get no HDMI facts. |
| Connectors: the decision code follows `radeon_connectors.c` step by step, including its quirks: a DVI-I sink last seen as digital with a broken EDID skips load detection; the analogue conflict uses the connector's one analogue encoder; HPD without a pin senses nothing; no report to the scratch registers on the cached and re-probe paths | Section 5 gives the decisions; the ordering is the reference's. |
| Connectors: deep colour is allowed by default (`ConnectorPlatform::deep_color`) | radeon's `deep_color` option defaults off; the project's rule is hardware features on unless known unsafe, and the family unit may turn it off. Never tried on a sink. |
| ATOM AUX: reply status 2 ("flags not zero") is retried as busy | The existing `AmdAux` maps it to busy (amdgpu); 12.12 says I/O error. The difference is up to `kTries` extra table runs before the same failure; integration request R3. |
| Native AUX: the poll interval is 100 us (the document says 100 to 200 us); a reply with a byte count of 0 (no reply code) is an I/O error | The document does not say what an empty reply means; with no reply code there is nothing to interpret. |
| Native AUX: DEFER and I2C DEFER retry counts and the 500 us interval are those of `AmdAux` (the DP helper's) | The document gives the engine's transaction only; the retry rules are DisplayPort's. |
| Cursor: the largest cursor is 64 x 64, 128 x 128 on DCE8 | The document says "maximum cursor size" without the number; values of the reference driver (CURSOR_WIDTH, CIK_CURSOR_WIDTH). |
| Cursor: legacy CRTCs test "out of view" against the CRTC (pan 0), since their position is CRTC-relative | 12.13 gives the test with the pan for AVIVO and later. |
| Cursor: a show before the first move programs (0, 0) without the out-of-view test | The document does not order show and move. |
| Cursor: AVIVO and later need a 4 KiB-aligned image; legacy images must lie within 2 GiB above the CRTC's display base | CUR_SURFACE_ADDRESS has no bits 11:0 (Registers companion); CUR_OFFSET bit 31 is the lock. Refused instead of truncated. |
| Scan-out: DCE4 and later surfaces and flips need a 256-byte-aligned address; a viewport outside the frame buffer, a pitch below the width or above the chip's limit is refused | The surface registers take bits 31:8; the document gives no checks, the reference writes whatever it gets. |
| Scan-out: R5xx 2D-tiled surfaces set both the macro address mode and the tiled bit | The document says the two bits are set "independently" from the buffer's macro and micro flags; the unit's tiling input has one mode, and a 2D (macro) surface on those chips is micro-tiled too. |
| Scan-out position: "in vertical blank" is anything outside [blank end, blank start) | The document gives the fields only; the active region is between the two values. |
| PLL choice: "free" ignores the CRTC being set and disabled CRTCs; sharing at equal clock compares the adjusted pixel clock only | The reference also compares spread-spectrum and encoder settings for sharing; the document names the clock only. |
| Underscan: "on" uses the computed borders when the user gave none; borders that leave no picture are refused | The document says "user values or, in automatic mode, ..." without saying what "on" with no user value does; the reference computes them in both cases. |
| Power profiles: a state the table names but the BIOS lacks becomes the default state, a clock mode past the state's last becomes its last | The reference indexes its arrays without checking (RV6xx with fewer than 3 states, states with fewer than 3 clock modes); the unit never reads outside the BIOS table. |
| UVD on Southern Islands: cache window base taken as 0xf4d8 (like 2.2/3.1) | 13.1 does not give the SI window registers separately; the reference uses the 2.2 layout there. |
| UVD: SRBM soft reset bit 18 is cleared on every family; the UVD soft-reset bit positions are those of the R600R700 companion | 13.1 names the bits without positions for the later families. |
| UVD: the 64-bit cache offsets are written as the low 32 bits of address >> 3 | 13.1 gives the shift only. |
| UVD ring: no VM flush (a VM submission on the UVD ring is refused and counted) | 13.1 lists no VM packet for UVD. |
| UVD stream checker: every CMD needs a fresh DATA0 and DATA1 pair; the whole 4-word relocation entry must lie in the chunk; an empty range is refused also for code 0x100 | Stricter than the reference, which reuses the last pair and checks the index only; the document does not say. |
| UVD stream checker: a create on an in-use handle or with the table full and a decode of another client's handle are Invalid, an unknown handle NotFound, an unreadable message Fault | The document says "reject" without the error. |
| UVD bring-up: resume first; a failure to switch the clocks off after the tests stops the block and reports ClockFailed | The document orders the steps without saying what a failure there means. |
| UVD IB test: clocks raised to 53300/40000 and each message waited for | As 13.1's clock rule for decoding; the reference does the same. |
| UPLL register for Aruba and later reported as none | The SI document mentions 0x634; the unit leaves SI UPLL to the family unit's SMC path. |
| CI UVD DPM: UVDDPM_Enable/Disable (0x154/0x155) and MCLKDPM_SetEnabledMask (0x146) | Message numbers from the SMU messages companion and EvergreenNorthernIslands.Dpm; 13.1 names the steps only. KV sends the UVD level mask with 0x12d. |
| UVD ring alignment | Chosen by the family unit (the fake uses 16 words). |
| VCE start: VCE_STATUS is updated read-modify-write, so the loaded bit read back is written with the busy bit | As the reference (`WREG32_P`); the bit is read-only status. |
| VCE: on a failed start or ring test the VCPU clock is switched off again | 13.2 says nothing about failure; the reference leaves it running. |
| VCE 1.0 signature block: a code length that puts the signature past the 256 KiB window, a code image larger than the window, more than 8 entries: BadFirmware | The document gives the layout without checks. |
| VCE idle timer: clocks raised on the first submission after idle, lowered after 1 s without one and with no fence outstanding | From VideoCodecs.Legacy 1.10 (radeon_vce_note_usage); the clock values are applied by the family unit. |
| VCE stream checker: handle 0 refused; a relocation dword position outside its packet gives Invalid; an empty IB is accepted | 13.2 does not say; the reference behaves so for the last two. |
| VCE close: the destroy IBs are sent on Vce1 and the slots freed even if a send fails | The document says the sessions are destroyed; it gives no failure path. |
| AGP: resume re-enables the bridge with the saved mode only (no quirk walk again); the AGP_STATUS bit 3 rule applies before RV380 | Platform 1 says "resume"; the RV380 boundary is from the reference. |
| Power cycle: VCE sessions refuse suspend before any step; a failed IB test after resume is reported only; family_suspend's result is ignored on reset; the drain waits 10 s per ring | From the reference; 7.5 lists the steps without these limits. |
| dynpm: a plan acts after 200 ms, the opposite load cancels a plan, more than one CRTC pauses it and none goes to the minimum | From the reference; 15.2 names the states only. |
| PM change: nothing differing returns Unchanged without waiting; a default clock of 0 is no clamp | Not in 15.2. |
| ATIF: flags masked by the valid mask; notification mode 3 gives no notifications; BIOS requests need only the pending field. ATCS: an unknown performance-request answer is Refused. ATPX: hot-plug pins above 6 and DDC lines above 8 are Malformed; a failed parameters call fails the init. Lists: an entry past the data is Malformed. ATRM: a failure after the first piece keeps what was read and then checks it | Platform 2 is silent on these; several from the reference. |
| ACPI: the AC-adapter event is not handled here | It changes the power profile, which is the family unit's (it calls AmdRadeonPmProfile). |
| DP training: the DPEncoderService path has no pattern 3 (only pre-DCE4 chips use it, which are never DCE5); a chip without DIG and with a service revision above 1 takes the DIG path | 12.12 step 0; the revision boundary is from the reference. Link training on the TRAVIS/NUTMEG bridges was never tried. |
| ATOM table calls: `AmdAux` (the existing ATOM AUX transport) runs the interpreter without the runner's lock | It calls `AtomBios` directly; a family unit using both must hold `AmdRadeonAtomRunner::mutex()` around `AmdAux` calls (integration request R4). |
| ATOM calls: a field value wider than its structure field, a field outside the structure, or a scratch read outside the scratch is refused (BadArgument, nothing run) | The reference truncates silently. |
| SetPixelClock: v1.1 and v1.2 set ucRefDivSrc = 1; v1.3 misc CRTC 2 select and REF_DIV_SRC for external SS; v1.5 HDMI depth codes 10 bpc = "32BPP" (0x08) and 12 bpc = "30BPP" (0x04) as named in atombios.h, v1.6 10 bpc 0x04, 12 bpc 0x08, 16 bpc 0x0c; v1.1 cannot turn a PLL off (zero clock: nothing run); other revisions refused | 12.8 step 6 gives the fields without the codes; values from the reference (`atombios_crtc_program_pll`). |
| AdjustDisplayPll: run on DCE3 and later only; without the table the mode clock (DVO1 doubled, deep colour not applied) is searched; v1.3 output dividers set USE_FRAC_FB_DIV with USE_REF_DIV / USE_POST_DIV | From the reference (`atombios_adjust_pll`); 12.8 step 3 states the outputs. |
| PLL set-up: DCE5 and later with HDMI above 8 bpc give SetPixelClock the adjusted clock, others the mode clock; TV outputs take the legacy search on AVIVO too; "no PLL" (12.7 DP from the external clock) programs nothing | From the reference (`atombios_crtc_set_pll`). 12.8 step 4's "for DisplayPort the dividers are not searched" is the AdjustDisplayPll answer (the link clock) being searched for; DP on an internal PPLL still runs the search, as in the reference. |
| Spread spectrum: off is skipped while another enabled CRTC uses the PLL, on for a zero or external entry; DCE4 and later off goes through the table (v2/v3, enable 0), the register clear is for AVIVO before DCE3 and for `atom_disable_ss_registers`; the r4xx ATOM path cannot turn it off | 12.8 step 5 also names the DCE4 SS register for off; the reference uses the table on DCE3 and later and the register clear only on the pre-DCE3 AVIVO path (`atombios_crtc_program_ss`, `atombios_disable_ss`), and the unit follows it. |
| Display-engine clock: on DCE4 and DCE5 the DCPLL spread spectrum is turned off around SetPixelClock and on again (when the caller has the ASIC_INTERNAL_SS_ON_DCPLL entry); DCE6 and later only SetPixelClock | From the reference (`atombios_crtc_set_disp_eng_pll` callers); 12.8 step 8 gives the PLL ids only. |
| CRTC: EnableCRTCMemReq on DCE3 up to before DCE6; the DCE8 BlankCRTC VGA-control registers 0x330, 0x338, 0x3e0, 0x3e4, 0x3e8, 0x3ec; SetCRTC_Timing on r4xx ATOM chips and AVIVO TV/component outputs, the DTD table elsewhere (r4xx CRTC 0 both); the r4xx scaler sends "disabled" as "centre" and has only CRTC 0's | From the reference (`atombios_crtc.c`); 12.5/12.6 name the tables. The RV515 to R580 TV scaler force writes (`atom_rv515_force_tv_scaler`) and the r4xx legacy fix-ups (`radeon_legacy_atom_fixup`) are not in the document and are left to the family unit. |
| ATOM I2C: speed 50 kHz; a write sends its first byte in ucRegIndex and up to two more in lpI2CDataOut (3 per run), a read up to 255 per run from the scratch; an empty single message is a probe write; an address above 0x7f or no messages refused; success is status 1 in byte 1 | From the reference (`atombios_i2c.c`); 12.11 names the table. |
| ATOM encoders: the DIGxEncoderControl field fills of v1 to v4 (v1: the V2 transmitter select UNIPHY 0x0, UNIPHY1/LVTMA 0x8, UNIPHY2 0x10, link B 0x4, then the 2.7 Gbit/s bit 0x1; v2 and v3 the V3 layout; v4 rate codes 1.62 = 0, 2.70 = 1, 5.40 = 2, 3.24 = 3 and HPD id = pin + 1); the transmitter fills of v1 to v5 (IGP lane bits, the reference clocks: v3 2 for DP with an external clock, v4 DCPLL 2 or EXTCLK 3 for DP, the PLL otherwise; v5 PHY ids and HPD select); INIT with the connector object id; SETUP_VSEMPH with lane select and lane set in the first word | 12.10 names the tables and the steps; field values from the reference (`atombios_encoders.c`). DIGxEncoderControl v5 and transmitter v6 are from AtomBios.md only (the reference has neither); the v5 encoder has no ENABLE/DISABLE form and refuses it. |
| ATOM encoders: DPEncoderService codes (GET_SINK_TYPE 1, START 2, COMPLETE 3, PATTERN_SEL 4; config DIG2 0x1, link B 0x4; the sink type answered in ucStatus) | From the reference's atombios.h; 12.12 names the table only. |
| ATOM encoders: DP audio is its own mode (DP_AUDIO) on DCE4 only; a DVI-I/HDMI-B sink in "auto" with an HDMI monitor gets HDMI even when analog; Component is TV; a DVO or DAC asked for a DIG on DCE4+ gets DIG 0; UNIPHY3 before DCE6 is refused | From the reference (`atombios_get_encoder_mode`, `radeon_atom_pick_dig_encoder`); the last two are the unit's choice. |
| ATOM encoders: the DAC standard of a TV output (PAL, PAL-M, PAL-CN and SECAM use the PAL levels, NTSC, NTSC-J, PAL-60 and PAL-N the NTSC levels); an unknown TV standard is NTSC; SelectCRTC_Source v1 picks LCD1 or DFP3 for the LVDS/LVTM1 encoders by the LCD1 device; revisions above 3 are refused (the reference treats them as v1) | From the reference; the refusal is the unit's choice. |
| ATOM encoders: quirks: Apple (subsystem 0x106b) DCE3.2 LCDs re-enable the LVTMA power sequencer (0x7b0c: PWRSEQ_EN, SYNCEN_OVRD, DIGON) when off; iMac11,1 needs DP video on before DCE4; the 0x71c5 board 106b:0080 clears LVTMA truncation and spatial dither; RS690 DDI enables with BIOS_3 DFP2I active cleared; the Travis bridge on an LCD before DCE5 takes the sink's D3 after the transmitter is off; the DATA_FORMAT interleave is written on every AVIVO chip (the document says DCE3 and later) | From the reference (`atombios_encoders.c`). The iMac board identity (DMI) is the family unit's (`AppleBoard`). |
| ATOM encoders: the sink's D3 (DPCD 0x600 = 2) is written only for DPCD 1.1 and later, with a 1 ms wait; the eDP panel power-on polls the hot-plug pin every 1 ms for up to 300 ms and fails if it never rises | From the reference (`radeon_dp_set_rx_power_state`, `atombios_set_edp_panel_power`). |
| Backlight: the iMac12,1/iMac12,2 identity (DMI) and the PowerPC Mac backlight type are inputs from the family unit; the gmux and the ACPI video backlight are other drivers' | Platform 4 names the rules, not where the identity comes from. |
| Performance | Not measured: no hardware. |

## Integration requests

Nothing outside the unit was added for it; the unit builds and passes without these. The family units of wave 2 will link these
sources; their `Driver.unit` files list them.

### R1: a port-I/O register space over a PCI I/O BAR
- File: `src/Hardware/Driver/` (shared layer, next to the MMIO `driver::IRegisterSpace` implementations)
- Change: a `driver::IRegisterSpace` whose `read32`/`write32`/`read8`/`write8` reach a PCI I/O BAR (x86: `in`/`out` at base +
  offset; other architectures: the host bridge's I/O window as MMIO), constructed from the BAR a family unit found.
- Why: section 6.1 step 5 (the I/O-port access path) and the ATOM IIO accesses need a port space; the unit takes one through
  `AmdRadeonRegisterAccess::set_io_space`.
- Without it: `io_read`/`io_write` fail and ATOM IIO accesses use the memory aperture (as the reference does without an I/O BAR);
  every register these chips' IIO programs touch is also in the memory aperture. `AmdRadeonRegisterAccessTest` covers the unit's
  side with a model port space.

### R2: IIO opcodes of the ATOM interpreter through the host
- File: `src/Hardware/GraphicsProcessingUnit/AMD/AtomBios/AtomBios.hpp` (`IAtomHost`) and the interpreter's `iio_execute`
- Change: add `virtual uint32_t read_io(uint32_t port)` and `virtual void write_io(uint32_t port, uint32_t value)` to `IAtomHost`,
  defaulting to `read_register`/`write_register`, and call them for the IIO read and write opcodes.
- Why: `AmdRadeonAtomHost` already implements `read_io`/`write_io` over the I/O space (R1); the interpreter never calls them.
- Without it: IIO programs reach the memory aperture (same result on every chip of this unit, other bus). Covered by
  `AmdRadeonRegisterAccessTest`.

### R3: Radeon reply rules in the shared AUX helper
- File: `src/Hardware/GraphicsProcessingUnit/AMD/AmdAux.{hpp,cpp}`
- Change: (a) make the reply status 2 ("flags not zero") of ProcessAuxChannelTransaction configurable, so a Radeon caller gets an
  I/O error (section 12.12) where amdgpu retries as busy; (b) split the DP retry/DPCD/I2C-over-AUX rules from the ATOM transport.
- Why: `AmdRadeonDpAux` repeats those rules over the native AUX engine; with (b) both paths share one implementation.
- Without it: the unit's own AUX code (both paths) is complete and tested in `AmdRadeonDpTest`; `AmdAux` keeps amdgpu's status-2 rule.

### R4: one lock around the shared ATOM interpreter
- File: `src/Hardware/GraphicsProcessingUnit/AMD/AmdAux.{hpp,cpp}`
- Change: let `AmdAux` run its table through an injected runner, or take a `kernel::Mutex&` held around `execute_table`.
- Why: the interpreter has no lock of its own; runs of `AmdAux` and of `AmdRadeonAtomRunner` could interleave on it.
- Without it: a family unit must not use `AmdAux` and `AmdRadeonAtomRunner` on one BIOS at once; the unit's own table runs are
  serialised (`AmdRadeonAtomCallTest`, four threads).

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore --clean
tests/run_host_tests.sh AmdRadeonPllTest      # one test by name
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/generate_tables.py   # regenerate the tables from the companions
```

Tests: `AmdRadeonFamilyTest`, `AmdRadeonRegisterAccessTest` (four threads on the MM, PLL, RCU and SMC pairs; the I/O-port path), `AmdRadeonBiosTest`,
`AmdRadeonFirmwareTest`, `AmdRadeonMemoryTest`, `AmdRadeonRingTest` (four waiters and a completion thread), `AmdRadeonPllTest`,
`AmdRadeonCsTest`, `AmdRadeonVmTest` (eight threads on the VM IDs), `AmdRadeonSubmitTest` (four submitting threads),
`AmdRadeonScratchTest` (four threads), `AmdRadeonIrqTest` (six raising and four counting threads), `AmdRadeonInfoTest` (six clients
racing for a grant), `AmdRadeonCombiosTest`, `AmdRadeonCombiosScriptsTest`, `AmdRadeonLegacyCrtcTest`, `AmdRadeonLegacyEncodersTest`, `AmdRadeonLegacyTvTest`,
`AmdRadeonI2cTest` (four threads), `AmdRadeonCursorTest` (four threads), `AmdRadeonDpTest` (four threads), `AmdRadeonScanoutTest` (two threads),
`AmdRadeonPllChoiceTest`, `AmdRadeonLegacyClocksTest`, `AmdRadeonScalingTest`, `AmdRadeonPmProfileTest`, `AmdRadeonUvdTest` (four
threads sending messages), `AmdRadeonUvdCsTest` (four threads on the sessions), `AmdRadeonVceTest` (five threads on the idle timer), `AmdRadeonVceCsTest` (four threads on the sessions), `AmdRadeonAgpTest`, `AmdRadeonPowerCycleTest` (two threads), `AmdRadeonPmChangeTest`, `AmdRadeonAcpiTest`, `AmdRadeonDpTrainTest`, `AmdRadeonAtomCallTest` (four threads on one interpreter, four on one I2C bus), `AmdRadeonAtomCrtcTest`, `AmdRadeonAtomPllTest`, `AmdRadeonAtomEncoderTest` (eight threads on the DIG blocks, four on DPMS), `AmdRadeonBacklightTest` (four threads), `AmdRadeonGemTest` (eight threads, allocation failure at every step), `AmdRadeonAudioTest` (four threads on one endpoint pair), `AmdRadeonConnectorTest` (four threads; EDID truncation and bit flips). All run under AddressSanitizer and UndefinedBehaviorSanitizer through the check script. In pass 2 every test was
also built with `-fsanitize=thread` (the run_host_tests flags without ASan/UBSan, output under `build/hosttmp`) and passed with no report; the review after pass 6 built and ran all 43 tests the same way, again with no report. On real
hardware, look first at the family unit's boot-log line for the BIOS source and check (`bios_source_name`, `bios_check_name`) and the
posted decision.

## Checklist

Derived from section 18 of [RadeonKmsCore.md](../../AMD/RadeonKmsCore.md) and from every other section and companion, in bring-up order.
`[x]` done (implemented, tested against register models, in `Driver.unit`), `[ ]` remaining, `[gap]` an open gap with its cause (see
"Open gaps").

### A. Identification and configuration (sections 1, 4, 7.1, 14, 15.2, 16)
- [x] A1 Generated device table (699 IDs, family, flags) from the PciIds companion; lookup by device ID.
- [x] A2 Bus flags at probe (AGP, PCIE, PCI; IGP of RS400 and later never AGP); PX and the ATPX quirk list (16).
- [x] A3 Display generation predicates (legacy, AVIVO, DCE2 to DCE8.3, no DCE), RN50, RV100 class, R300 class, X2, Lombok.
- [x] A4 CRTC count, UVD and VCE presence per family and device (RS780/RS880 exceptions).
- [x] A5 Bus resources: register BAR (2 or 5), doorbell BAR, DMA address bits, GPU address mask, first I/O BAR.
- [x] A6 GART size default; VM size and page-table block size (7.1 steps 2 and 3).
- [x] A7 MSI rules (14); DPM selection and its quirk list (15.2); write-back rules (7.4).

### B. Register access (sections 5, 6)
- [x] B1 Direct and MM_INDEX/MM_DATA access (mapped-size rule, below 0x10000 always direct), cursor show/hide through MM_INDEX, locking.
- [x] B2 PLL index/data with the three errata (RV200/RS200 dummy reads, RV100/RS100/RS200 5 ms delay, R300 A11 clock gating).
- [x] B3 Every other index/data pair of 5.2 (PCIE, five MC variants, PCIE port, RCU, UVD context, SMC, CG, PIF PHY0/1, CIK PCIE, DIDT), one lock each.
- [x] B4 Golden register sequences (6.3).
- [x] B5 The I/O-port register path (6.1 step 5) and ATOM "IIO" port access.
- [x] B6 The ATOM BIOS host (`IAtomHost` of the existing interpreter) over these paths: registers, MC, PLL, delays.
- [x] B7 Generated register constants (Registers and LegacyRegisters companions) and the user-interface constants and layouts (Uapi).

### C. Video BIOS (7.2, 7.3, Combios companion)
- [x] C1 Image validation and ATOM/COMBIOS classification.
- [x] C2 VFCT record walk for this device.
- [x] C3 Source order (ATRM, VFCT, IGP aperture, expansion ROM, disabled ROM, platform image).
- [x] C4 Disabled-ROM register sequences for the five chip classes with the RV730 SPLL waits (100 ms bound); everything restored.
- [x] C5 Is the card posted (7.3) with its exceptions.
- [x] C6 BIOS scratch registers: save and restore, lock bit, connected/active device bits.
- [x] C7 COMBIOS: ROM header, table pointers, DDC/I2C tables (Combios 1 to 3).
- [x] C8 COMBIOS: PLL_INFO, INTEGRATED_SYSTEM_INFO, MEM_CONFIG and memory size (Combios 4).
- [x] C9 COMBIOS: CRT_INFO, TV_INFO, LCD_INFO, DFP_INFO (Combios 5).
- [x] C10 COMBIOS: external TMDS tables and scripts; board-initialisation scripts and their order (Combios 6, 8).
- [x] C11 COMBIOS: connector table and the built-in board tables; POWERPLAY; OVERDRIVE; hard-coded EDID (Combios 9 to 12).

### D. Firmware (section 8)
- [x] D1 Common header of new-format files (8.3) and its per-kind extensions.
- [x] D2 UVD firmware file choice, new-format acceptance, version and session count (8.1).
- [x] D3 VCE firmware choice, the two version markers, the accepted versions (8.2).
- [x] D4 Legacy microcode sizes (8.4) as a size check for the family loaders.

### E. Memory (section 9)
- [x] E1 VRAM and GTT placement in the GPU address space (9.1), with the AGP aperture case.
- [x] E2 GART: shadow, dummy page, bind/unbind with barrier and flush, resume rewrite, entry flags and the 64-bit entry bits (9.2).
- [x] E3 VM page directory and table geometry, the update primitive choice, fragments, entry flags, the reserved 8 MiB (9.3).
- [x] E4 VM IDs: 16 contexts, reuse and stealing by oldest fence, flush decision, page-directory address change (9.3).
- [x] E5 Buffer domains and placement rules, the IB pool (9.4).

### F. Command submission (sections 7.4, 10)
- [x] F1 Write-back page layout (7.4).
- [x] F2 Rings: free space, allocate, emit, pad, commit, undo, lockup test (10.1).
- [x] F3 Fences: 32-to-64-bit extension, slots, waits with the half-second check, deadlock (10.3).
- [x] F4 IB scheduling and the VM IB address (10.2).
- [x] F5 Cross-ring synchronization with semaphores and the CPU fallback (10.4).
- [x] F6 Submission chunks, FLAGS, ring selection (10.5).
- [x] F7 Relocation priorities and domains (10.5 rule 2).
- [x] F8 Packet header parsing and the NOP relocation reference (10.5).
- [x] F9 Ring and IB tests (10.6).

### G. Display (section 12, LegacyDisplay and Platform companions)
- [x] G1 PLL limits and BIOS fallbacks; the AVIVO divider search (12.2).
- [x] G2 The legacy divider search and post-divider encoding (12.2).
- [x] G3 Legacy CRTC timing packing and CRTC on/off (12.3, LegacyDisplay 1).
- [x] G4 Legacy surface base, pitch, tiling offsets (LegacyDisplay 2).
- [x] G5 Legacy LUT load.
- [x] G6 Legacy P1PLL/P2PLL programming sequence (12.3, LegacyDisplay 4).
- [x] G7 Legacy RMX panel scaling (LegacyDisplay 3).
- [x] G8 Legacy LVDS, primary DAC and its load detection (LegacyDisplay 5, 6).
- [x] G9 Legacy TV DAC and its load detection (LegacyDisplay 7).
- [x] G10 Legacy internal and external TMDS, output lock (LegacyDisplay 8).
- [x] G11 Legacy TV-out (LegacyDisplay 9).
- [x] G12 ATOM display table calls and argument forms (12.5), BIOS scratch lock (`AmdRadeonAtomCall`, `AmdRadeonAtomCrtc`; the scratch output lock is `AmdRadeonBiosScratch::output_lock`, taken by the encoder prepare of G20).
- [x] G13 DCE4+ and AVIVO surface base, format table, tiling, viewport (12.6).
- [x] G14 Page flip, DCE4+ and AVIVO (12.6).
- [x] G15 LUT load AVIVO, DCE4, DCE5+ colour pipeline (12.6).
- [x] G16 Scan-out position (12.6).
- [x] G17 PLL choice per generation (12.7).
- [x] G18 PLL programming through ATOM: flags, deep colour, AdjustDisplayPll, spread spectrum amounts and forms, DCPLL (12.8) (`AmdRadeonAtomPll`).
- [x] G19 Scaling and underscan (12.9): ratios, scaler mode, borders, DATA_FORMAT interleave (`AmdRadeonScaling`); the EnableScaler and SetCRTC_OverScan calls that carry them are G12.
- [x] G20 Encoder modes, DIG assignment, encoder and transmitter arguments, DPMS orders, encoder init, analog detection (12.10) (`AmdRadeonAtomEncoder`; the DP training tables are `AmdRadeonAtomDpTables`).
- [x] G21 Bit-banged I2C (12.11).
- [x] G22a Hardware I2C: I2C_CNTL engine, R500 DC_I2C engine, method choice (12.11, LegacyDisplay 10; `AmdRadeonI2c`).
- [x] G22b ATOM ProcessI2cChannelTransaction (12.11): a table call, with G12 (`AmdRadeonAtomI2c`).
- [x] G23 DDC router (12.11).
- [x] G24 DisplayPort AUX through ATOM (12.12): the existing `hardware::AmdAux` runs the table; `atom_aux_hpd()` gives the Radeon hot-plug argument (gap list in Open gaps, request R3).
- [x] G25 DisplayPort native AUX engine (12.12).
- [x] G26 DisplayPort link configuration, DP 1.2 capability, mode validation, panel mode (12.12).
- [x] G27 DisplayPort link training (12.12): `AmdRadeonDpTrain` (source path, pattern 3 rule, Radeon source behind `hardware::DpLinkTrainer`; the table calls behind `IAmdRadeonDpTables`).
- [x] G28 Cursor: all generations, clipping, AVIVO width quirk (12.13).
- [x] G29 Connector detection, backlight, HDMI/DP audio (Platform 3 to 5). Backlight (Platform 4) in pass 5 (`AmdRadeonBacklight`, the ATOM actions in `AmdRadeonAtomEncoder`); audio (`AmdRadeonAudio`) and connector detection (`AmdRadeonConnector`) in pass 6.

### H. Video engines (section 13)
- [x] H1 UVD firmware buffer, cache windows, chip IDs (13.1).
- [x] H2 UVD start and stop sequences, MC workaround (13.1).
- [x] H3 UVD ring packets: ring test, init, IB, fence, semaphore (13.1).
- [x] H4 UVD stream checker, message parsing, DPB minimum (13.1).
- [x] H5 UVD kernel messages (create, destroy) and IB test (13.1).
- [x] H6 UPLL divider search and the control handshake (13.1).
- [x] H7 UVD clock gating (13.1).
- [x] H8 UVD power gating and UVD DPM messages (13.1).
- [x] H9 VCE 1.0 firmware signature placement (13.2).
- [x] H10 VCE 1.0 and 2.0 resume (13.2).
- [x] H11 VCE start, ring commands, ring test (13.2).
- [x] H12 VCE stream checker and the kernel's create/destroy IBs (13.2): `AmdRadeonVceCs`.

### I. Interrupts (section 14)
- [x] I1 Reference-counted sources and the family "set interrupts" call.
- [x] I2 Clear-all before enable and after reset; hot-plug, DP short pulse, audio and thermal work outside the handler.
- [x] I3 IH ring write pointer through the write-back page.

### J. Power, clocks, reset (sections 7.5, 15)
- [x] J1 Legacy clock read-back and engine clock change (15.1).
- [x] J2 Profile tables (15.2).
- [x] J3 Profile clock-change procedure, BTC memory rule and dynpm (15.2): `AmdRadeonPmChange`.
- [x] J4 Suspend and resume (7.5): `AmdRadeonPowerCycle` (the family steps behind `IAmdRadeonPowerHooks`).
- [x] J5 GPU reset with ring replay (7.5); PCI configuration reset (4, 15.4): `AmdRadeonPowerCycle`.

### K. Platform (Platform companion)
- [x] K1 AGP and its mode quirks (Platform 1): `AmdRadeonAgp`, `AmdRadeonAgpQuirks.inc` (generated, 27 entries).
- [x] K2 ACPI ATIF, ATCS, ATPX, ATRM (Platform 2): `AmdRadeonAcpi` (the method evaluation behind `IAmdRadeonAcpi`).

### L. User interface (section 17)
- [x] L1 INFO values and the READ_REG whitelist.
- [x] L2 GEM requests and GEM_VA validation (GEM_VA request checks in `AmdRadeonInfo`, the buffer requests in `AmdRadeonGem`).
- [x] L3 Submission structure parsing (CS ioctl).

### M. Unit
- [x] M1 `Driver.unit`, the check script passing without warnings, this status file.
