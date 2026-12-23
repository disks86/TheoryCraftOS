# AMD ATOM BIOS: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/AMD/AtomBios` (manifest `Driver.unit`, name `AmdAtom`, namespace `hardware::amd_atom`) is a
**library unit**: it has no device of its own, so it has no `register` line and no `<Prefix>Registration.cpp`, and it builds for every
architecture (`arch: all`). It is in a kernel image only when a unit that names it in `needs` is (integration request R2). It offers the
AMD family units (RadeonKmsCore, AmdgpuCore, DisplayCore, FirmwarePspSmu, the chip units) fetching, validating and parsing the video BIOS,
the bytecode interpreter for its command tables, the posting, suspend/resume and reset sequences, readers for every data table the
document describes, and the call protocols of the display and power command tables. It is written from
[docs/Hardware/AMD/AtomBios.md](../../AMD/AtomBios.md) and its companions (CommandParams, DataTables, FirmwareTables, PowerPlay,
Constants) and is complete against that document, tested against synthetic images built by `tests/FakeAmdAtomImage.hpp` and the register,
flash, I2C, AUX and DP-sink models of the tests. **It has never run on hardware or against a real VBIOS image.** What remains needs one:
the recorded-trace comparison, the section 19 image-scan answers, and asic_internal_ss_info 4.1 (no layout in any source the document
gives).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 8.2-8.5 and companions: master tables, constants, structure layouts (generated) | `generate_tables.py` -> `AmdAtomMasterTables.hpp`, `AmdAtomConstants.hpp`, `AmdAtomLayout{Legacy,Firmware,PowerPlay}.hpp`; `AmdAtomOpcodes.hpp` | all | complete |
| 1.2, 7.1 fetch (VFCT, ATRM, ROM port, disabled-ROM sequences, source order) | `AmdAtomFetch.hpp/.cpp` | AmdAtomFetchTest | complete against the flash/ATRM/ROM BAR models |
| 7.2, 7.3, 7.7, 8.1-8.4, 8.6 index: validation, ROM header, master tables, strings | `AmdAtomImage.hpp/.cpp`, `AmdAtomTableReader.hpp`, `AmdAtomField.hpp` | AmdAtomImageTest | complete (truncation and bit flips) |
| 6.1, 6.2, 8.5, 8.6, 16 (interpreter rows): bytecode interpreter, IIO, locking | `AmdAtomInterpreter.hpp/.cpp`, `AmdAtomParams.hpp`, `AmdAtomError.hpp` | AmdAtomInterpreterTest, AmdAtomThreadsTest | complete; trace comparison: gap |
| 7.4, 7.5, 7.6, 15 (suspend/resume/reset), 18 items 4 and 8 | `AmdAtomPost.hpp/.cpp` | AmdAtomPostTest | complete against the register model |
| 9.1-9.4, 15.1, FirmwareInfo / firmware_info | `AmdAtomFirmwareInfo.hpp/.cpp`, `AmdAtomMemoryInfo.hpp/.cpp` | AmdAtomDataTablesTest | complete |
| 11 GFX_Info / gfx_info, 13 multimedia_info | `AmdAtomGfxInfo.hpp/.cpp` | AmdAtomPowerTablesTest | complete |
| 15.3 spread spectrum (legacy tables and programming) | `AmdAtomSpreadSpectrum.hpp/.cpp` | AmdAtomPowerTablesTest | complete; asic_internal_ss_info 4.1: gap |
| 15.4, 15.7 PowerPlay (pre-PPLib, PPLib 4-6, sub-tables, thermal, fan) | `AmdAtomPowerPlay.hpp/.cpp` | AmdAtomPowerTablesTest | complete |
| 15.5, 15.6, 15.8 voltage objects, MC register table, profiling and efuses | `AmdAtomVoltage.hpp/.cpp` | AmdAtomPowerTablesTest | complete |
| 15.2 and the power command tables | `AmdAtomPowerCommands.hpp/.cpp` | AmdAtomPowerCommandsTest | complete against echoing command tables |
| 12.1-12.4 Object_Header, GPIO_I2C_Info, GPIO_Pin_LUT, bit-banged DDC | `AmdAtomDisplayObjects.hpp/.cpp` | AmdAtomDisplayObjectsTest | complete |
| 12.2.1, 12.15 SupportedDevicesInfo and board quirks | `AmdAtomBoardConnectors.hpp/.cpp` | AmdAtomBoardConnectorsTest | complete |
| 12.5, 12.16 path records: displayobjectinfo 1.4/1.5 | `AmdAtomDisplayInfo.hpp/.cpp` | AmdAtomDisplayInfoTest | complete |
| 12.16 rest: dce_info, display clocks, integrated_info display fields, HDMI retimers; 15.3 atomfirmware SS | `AmdAtomDceInfo.hpp/.cpp` | AmdAtomDceInfoTest | complete against the I2C model |
| Legacy IntegratedSystemInfo (all revisions with a layout) | `AmdAtomIntegratedInfo.hpp/.cpp` | AmdAtomIntegratedInfoTest | complete |
| 12.6, 12.7, 8.8 DP AUX and HW I2C through the FB scratch | `AmdAtomChannel.hpp/.cpp` | AmdAtomChannelTest, AmdAtomThreadsTest | complete against fake AUX/I2C tables |
| 12.8 DP link configuration and training | `AmdAtomDpLink.hpp/.cpp` | AmdAtomDpLinkTest | complete against the DP sink model |
| 12.9, 12.17 CRTC tables | `AmdAtomCrtc.hpp/.cpp` | AmdAtomCrtcTest | complete |
| 12.10, 12.13, 12.17 encoders, transmitters, backlight | `AmdAtomEncoder.hpp/.cpp` | AmdAtomEncoderTest | complete; transmitter 1.7 and lvtmacontrol: gaps |
| 12.11, 12.17 pixel clock, PLLs, DCE clock | `AmdAtomPixelClock.hpp/.cpp` | AmdAtomPixelClockTest | complete |
| 12.12, 12.14 LCD panel, TV, DAC, TMDS | `AmdAtomPanel.hpp/.cpp` | AmdAtomPanelTest | complete |
| 19 image scan tool | `AmdAtomScan.hpp/.cpp` | AmdAtomScanTest (also the host tool) | complete; running it over shipped images: gap |
| 17 kernel-to-user interface | `AmdAtomImage::strings()`, `firmware_revision()` | AmdAtomImageTest | the fields; the ioctl and sysfs files are AmdgpuCore's |
| Upper interface (contract section 4) | none: a library unit; its callers are the AMD units | - | not applicable |
| Registration | none (no `register` line, contract section 5) | - | not applicable |
| Models the tests rely on | `tests/FakeAmdAtomImage.hpp` (image builder, `FakeAtomHost`), `tests/FakeAmdAtomFetch.hpp` (SPI flash behind each ROM port, ATRM, ROM BAR), `tests/RegisterModel.hpp` | - | written from the document |

Below, per section of the document, what each part does and how it is tested (legend: [x] done and tested on the host; [gap] cannot be
done here, with the cause under "Open gaps").

### A. Generated tables (sections 8.2, 9-15, companions)
- [x] `generate_tables.py` (in the unit folder) reads the companion documents and writes `AmdAtomMasterTables.hpp` (81 command, 35 data
      entries, offsets checked against 4 + 2 x index), `AmdAtomConstants.hpp` (atombios.h, ObjectID.h, atomfirmware.h, atomfirmwareid.h,
      displayobject.h, pptable constants), `AmdAtomLayoutLegacy.hpp`, `AmdAtomLayoutFirmware.hpp`, `AmdAtomLayoutPowerPlay.hpp`
      (422 + 174 + 59 structures as `AtomField`/`AtomBits` offsets). Rerun: `python3 -I src/Hardware/GraphicsProcessingUnit/AMD/AtomBios/generate_tables.py`.

### B. Fetch (7.1, 18 item 1) - `AmdAtomFetch.hpp/.cpp`, AmdAtomFetchTest
- [x] 7.1.1 source order as a policy (`fetch_order`: amdgpu APU, amdgpu discrete with the removable / posted / BAR 0 / shadow-or-boot-VGA
      conditions, radeon with the IGP and posted conditions) and `fetch_image` with each driver's acceptance rule (amdgpu: every candidate
      through `AmdAtomImage::validate`, next source on failure; radeon: 55 AA per source, the 7.2 check once on the chosen image, dropped
      with no further source when it fails). The chip unit reads each source through `IAtomImageSources`.
- [x] VFCT walk (`find_vfct_image`): ACPI length capped to the bytes given, `VBIOSImageOffset`, 28-byte headers, bus/device/function/vendor/
      device match, a header or image past the table stops the walk (TableMalformed); every truncated prefix and every bit flip tested.
- [x] ATRM (`read_atrm` over `IAtomAtrm`): 4 KB pieces from offset 0 up to 256 KB, stops at the first short piece or failing call, a piece
      longer than asked is cut; reports the full-piece count radeon's acceptance needs.
- [x] VRAM BAR / SPM copy (`copy_vram_image`): first 256 KB of a caller-mapped region.
- [x] 7.1.2 ROM port (`read_rom_port`): SI ROM_INDEX/ROM_DATA, CIK/VI SMC indirect (ixROM_INDEX, 0, ixROM_DATA), SOC15 SMUIO with the
      register offsets of every SMUIO version in 5.2 (`smuio_rom_port_offsets`, none for the APU-style versions) and the start address from
      REGS_ROM_OFFSET_CTRL on the NBIO/NBIF versions that have it (6.3.2 adds 1) (`rom_port_soc15`); header check, byte 2 x 512 length, 7.2
      validation; registers outside the BAR refused before any access. Tested against a flash model with auto-increment.
- [x] 7.1.3 disabled-ROM sequences: amdgpu SI/CIK/VI (with and without display controllers, ROM_CNTL through SMC indirect on CIK/VI) and
      radeon BARTS+, R700 (RV730: VGA bits, SPLL bypass, bounded SPLL_CHG_STATUS wait, then ROM_CNTL; restore SPLL first and wait again),
      R600, AVIVO and legacy (PCI/PCIe, dual CRTC, the QY device); every register read first, changed, and written back whatever the outcome.
      Exact write orders, restore, a ROM BAR that decodes only in the document's register state, the RV730 timeout, all tested.
- [x] 1.2 identification: declared length (byte 2 x 512), PCI data structure code type.

### C. Validate and parse (7.2, 7.3, 8.1-8.4, 8.6, 7.7, 18 item 2)
- [x] 7.2 rules 1-4 (`AmdAtomImage::validate`), and the parser's ATI signature check.
- [x] 8.1 ROM header 1.x and 2.x (`atomfirmware_header`, PSP directory offset of 2.1/2.2, subsystem ids).
- [x] 8.2 master command and data tables, entry counts from their declared sizes; 8.3/8.4 table headers (size, frev, crev, WS, PS bytes,
      updated-by-utility bit), every table checked to lie inside the image.
- [x] 7.3 step 3 firmware revision; 8.6 IIO program index (bounded by the table's declared size).
- [x] 7.7 strings: name, part number (with the `ATOMBIOS` search), version, date, build.
- [x] Fuzzing: every truncated prefix and every single-bit flip of a full image (AmdAtomImageTest).

### D. Interpreter (8.5, 8.6, 6.1, 6.2, 18 item 3)
- [x] Every opcode of 8.5.4 with all six destinations; the alignment merge table (all 32 source alignment/selector pairs checked against
      the document's tables); SHIFT_LEFT/RIGHT versus SHL/SHR; CLEAR; MUL/DIV, MUL32/DIV32 (PS and WS forms); COMPARE/TEST and all seven
      jumps on the four-valued state; SWITCH with dword and byte cases; SET_DATA_BLOCK (0, 255, entry) and ID operands; WS specials
      0x40-0x48; FB with SET_FB_BASE; PS/WS/FB bounds; CALL_TABLE with the PS window, a missing table, a failing table and the nesting
      limit; delays through `ITimeSource`; the 20 s loop watchdog; CTB_DS, POST_CARD, DEBUG; invalid and undefined opcodes.
- [x] 6.1 register access: MMIO (index 0 written as value << 2), IIO read/write programs (8.6), PCI port mode (own configuration space,
      width from the source alignment), system I/O refused and counted, PLL/MC spaces through the host with unavailability counted.
- [x] 6.2 locking: one mutex per context, `Session` holding it across scratch copy-in, execute and copy-out (AmdAtomThreadsTest, 6 threads,
      clean under `-fsanitize=thread`).
- [x] Allocation failure at every index of `initialize`; bit flips of a table's code (AmdAtomInterpreterTest).
- [gap] Recorded-trace comparison against Linux with ATOM debugging: needs a real VBIOS image and an AMD card running Linux with ATOM
      debugging, neither of which this environment has (see "Never run on hardware" and "Open gaps").

### E. Scratch, post detection, ASIC_Init (7.4, 7.5, 7.6, 18 item 4) - `AmdAtomPost.hpp/.cpp`
- [x] 7.5 scratch plan: legacy VRAM_UsageByFirmware (default 20 KB, size in KB, SR-IOV message reservation), atomfirmware firmware_info
      scratch base and capability, vram_usagebyfirmware 2.1 and 2.2 (VF reservations, no-reservation flag).
- [x] 7.5 S2/S6 setup of legacy images (DPMS bit by flag: amdgpu always, radeon from DCE4).
- [x] 7.4 register tests: BIOS_SCRATCH_7 bit 9, CONFIG_MEMSIZE 0/all ones (amdgpu rules 6-7), and radeon's steps 2-3
      (`radeon_is_posted`: DCE4+ CRTC_CONTROL 0x6E70 + the six CRTC offsets bit 0, AVIVO D1/D2CRTC_CONTROL 0x6080/0x6880 bit 0, older
      CRTC_GEN_CNTL 0x50 / CRTC2_GEN_CNTL 0x3F8 bit 25, then CONFIG_MEMSIZE 0x5428 or 0xF8 non-zero; exact read order tested). The chip
      rules of 7.4 (SR-IOV VF, AID APUs, Fiji SMC version, XGMI, reset-on-init, radeon's VM guest / Apple EFI rule) are the chip unit's:
      they need knowledge this unit does not have.
- [x] 7.6 legacy ASIC_Init (16-dword PS, boot clocks must be non-zero, optional SpeedFanControl with a zeroed PS) and v2.1 (revision 2.1+,
      `asic_init_ps_allocation_v2_1`, memflag). The PSP bootloader wait of v2.1 step 1 is FirmwarePspSmu's.

### F. Data tables (9, 15, 18 item 5)
- [x] FirmwareInfo 1.1, 1.2, 1.3, 1.4, 2.1, 2.2 and firmware_info 3.1-3.5 (`read_firmware_info`): every field the document and the layouts
      name per revision (boot clocks and voltages, capability, scratch base, MC base, board I2C, RAS EEPROM, pptable id, power limits,
      fw_reserved, PSP bootloader fields, 3.5's protect region, SPI ROM size, ...); fields beyond a short declared size read as absent with the
      `truncated` flag (every declared-size prefix tested). `AmdAtomFirmwareInfo.hpp/.cpp`, AmdAtomDataTablesTest.
- [x] 12.11 PLL limits from legacy FirmwareInfo (`legacy_clocks`): pixel/engine/memory references, min/max input and output with the 64800
      and 40000 defaults, LCD limits x 100, the driver divider ranges, amdgpu's display-clock adjustment, DP external clock.
- [x] 15.1 reference clocks of atomfirmware images: smu_info core_refclk, umc_info mem_refclk, gfx_info GPU timer reference (2.2+, 3.x).
- [x] 9.1 VRAM reserved by firmware (`read_firmware_vram`): the VBIOS block of VRAM_UsageByFirmware (legacy and 2.1) with its flags, and
      firmware_info 3.4/3.5 `fw_reserved_size_in_kb` at the top of VRAM.
- [x] 9.2 memory width and type (`AmdAtomMemoryInfo.hpp/.cpp`): legacy IntegratedSystemInfo 1.8/1.9; integratedsysteminfo 1.11, 1.12,
      2.1-2.3 (0 channels = 1, LPDDR5 32-bit channels); umc_info 4.0; vram_info 2.3/2.6 (v9 modules), 2.4 (v10), 2.5 (v11) with the module
      walk by `vram_module_size` and the module-id rule, 3.0; the type-code to memory-kind mapping.
- [x] 9.3 ECC from umc_info 3.1/3.2/3.3/4.0, SRAM ECC (capability bit 9), RAS EEPROM address (firmware_info 3.4+).
- [x] 9.4 APU UMA carve-out options of integratedsysteminfo 2.3 (count checked against the 20 the table holds).
- [x] Section 11 GFX_Info 2.1/2.3 (legacy) and gfx_info 2.2, 2.3, 2.4, 2.7, 3.0 (`read_gfx_config`, `AmdAtomGfxInfo.hpp/.cpp`): shader
      engines, tile pipes (absent on 2.4/2.7), CUs, SH, RBs, TCCs, the GC parameters of 2.4/2.7, active CU/RB/WGP/SE, GPU timer reference;
      the 2.3 layout chosen by the image format; every declared-size prefix tested (AmdAtomPowerTablesTest).
- [x] Section 13 multimedia_info 2.1 (`read_multimedia_info`, `AmdAtomGfxInfo.hpp/.cpp`): UVD/VCE IP version ranges, encoder input
      limits and bandwidths, as a cross-check only (the document: no driver reads it). Legacy MultimediaCapabilityInfo/ConfigInfo are not
      read (BadRevision): the document says no driver uses them and gives no use for their fields. Every declared-size prefix, bit flips
      and truncation tested (AmdAtomPowerTablesTest).
- [x] Section 17: the VBIOS info query's fields come from `AmdAtomImage::strings()` (name, part number, version, date, build) and
      `firmware_revision()`; the `DRM_IOCTL_AMDGPU_INFO` / sysfs interface itself is AmdgpuCore's.
- [x] The rest of IntegratedSystemInfo. Legacy (`read_legacy_integrated_info`, `AmdAtomIntegratedInfo.hpp/.cpp`, frev 1 crev 1, 2, 5,
      6-10): the common fields (boot engine clock, UMA clock, dentist VCO, system_config with the NB voltage/DPM/DFS-bypass helpers, CPU cap,
      memory type and channels, NB voltages), the IGP fields of crev 1, 2 and 5, and the Fusion fields of crev 6-10 (DISPCLK voltages and the
      V2 mapping, TDP, the VBIOS message, the available SCLKs, SB MMIO base, min engine clock and NClk, boost, LVDS sequencing, the NB P-state
      memory/NClk clocks, FIDs and voltages per revision, PSP version, eDP 1.4 VS mode, ext HDMI redriver, CSR_M3_ARB, ext display
      connection info with the fix-swing byte). Atomfirmware 1.11/1.12/2.1-2.3 (`read_integrated_display`, `AmdAtomDceInfo.hpp/.cpp`): the
      caps, SS, panel power sequence, eDP x2, ext display info, the DP/TMDS PHY tuning sets (14 nm layout on 1.11, DCN layout on 1.12/2.1),
      the camera data (1.11/1.12), the 2.3 package id/CPUID/VRAM width, the retimer sets. Every field checked at its revision's offset with
      a byte-pattern table, short tables, bad revisions, bit flips and truncation (AmdAtomIntegratedInfoTest, AmdAtomDceInfoTest). The memory
      and UMA fields stay in `AmdAtomMemoryInfo` (9.2, 9.4).
- [x] 15.2 clock dividers (`AmdAtomPowerCommands.hpp/.cpp`): ComputeMemoryEnginePLL crev 2/3/5 (V3 engine, V5 memory with the strobe flag),
      4, 6, 7 and compute_gpu_clock 1.8; ComputeMemoryClockParam 2.1 with its control flags; DynamicMemorySettings in the engine, memory and
      MC-DPM forms; SetEngineClock/SetMemoryClock; getsmuclockinfo 3.1 (Hz versus 10 kHz by query). Inputs checked by register through
      echoing command tables, outputs by field, revision gates and failing tables (AmdAtomPowerCommandsTest).
- [x] 15.3 ASIC_InternalSS_Info frev 1-3 (`find_internal_ss`: capability gate for engine/memory, kHz versus 10 Hz, the /100 rule, the
      3.x /1000 percentage mode), the IntegratedSystemInfo 1.6-1.9 override, PPLL_SS_Info and the DP id fallback (0xF2 then 0xF1);
      12.11 step 5 / 15.3 step 5: the decision per display generation (`ss_action`), the amount and step (`ss_amount`), the parameter
      dwords of ENABLE_LVDS_SS(_V2) and ENABLE_SPREAD_SPECTRUM_ON_PPLL (V1, V2, V3) and the AVIVO register clear (`program_ss`), tested
      against the interpreter and a register model.
- [x] 15.3 atomfirmware spread spectrum as the document gives it (`find_fw_display_ss`, `read_smu_spread`): DVI/HDMI/DP from dce_info (DP
      on 4.2-4.4 from smu_info's GPU clock SS, on 4.5 from integrated_info's), XGMI from smu_info's WAFL fields, smu_info 3.1-3.6 sclk/gpuclk
      SS; percentage divider 1000, rate in 10 Hz, type = mode (AmdAtomDceInfoTest).
- [gap] asic_internal_ss_info 4.1: neither the document nor its companions mention a 4.1 revision or give a layout for it (15.3 covers
      frev 1-3; the DataTables companion has ATOM_ASIC_INTERNAL_SS_INFO V1-V3 only); without one it cannot be written from the document.
      See "Open gaps".
- [x] 15.4 pre-PPLib PowerPlay V1/V2/V3 with rules 1-5 (`read_legacy_power_modes`); PPLib frev 4/5/6 (`AmdAtomPowerPlay`): header revision
      from usTableSize, states (fixed and STATE_V2 variable-length), non-clock info, clock info of every family layout, extended header,
      clock/voltage dependency, limit and phase-shedding tables, SAMU/ACP, CAC leakage (both formats); the default state from FirmwareInfo.
- [x] 15.4 PPLib VCE, UVD, PPM, PowerTune and VQ budgeting sub-tables (`vce_table`, `uvd_table`, `ppm_table`, `power_tune_table`,
      `vq_budgeting_table`): the revision byte, the VCE/UVD clock arrays with the limit and state tables that index them (an index past the
      array is malformed), PowerTune with the V1 fields from revision 1, the PPM fields, the VQ records; missing offsets, every truncation,
      bad indices and an unopened table tested (AmdAtomPowerTablesTest).
- [x] 15.5 voltage objects of VoltageObjectInfo 3.1 and voltageobject_info 4.1 (`AmdAtomVoltage.hpp/.cpp`): the walk, GPIO LUT (32 max),
      SVID2, I2C (init sequence), leakage LUTs, EVV, merged rail; SetVoltage crev 1-3 and 1.4 (set, maximum VDDC, voltage of an id, leakage
      id); GetVoltageInfo 1.2 EVV.
- [x] 15.6 MC register table of VRAM_Info 2.1 (`read_mc_register_table`: module from BIOS_SCRATCH_4, placeholder, DATA_FROM_TABLE /
      DATA_EQU_PREV, 32-register and 20-range limits, end marker).
- [x] 15.7 thermal controller entry and fan table of PPLib (formats 2-5); the pre-PPLib overdrive thermal controller.
- [x] 15.8 ASIC_ProfilingInfo 2.1 leakage bins (`leakage_voltage`), the VDDC ranges of 3.3/3.6/4.1/4.2, ReadEfuseValue (legacy and 3.1,
      masked to the length; failure gives 0), GetVoltageInfo EVV.

### G. Display (12, 18 item 6)
- [x] 12.1 object ids (`decode_object_id`, reserved bits 11 and 15 make an id invalid) and the connector-type table (`connector_type_of`).
- [x] 12.2 Object_Header display paths (`read_display_paths`, crev 2+): device-tag filtering (usDeviceSupport, TV1/CV), connector types,
      encoders with their capability record and link B, routers with the connector's destination position, DDC/clock-data mux states (bounded
      by each record's size) and I2C line/address, connector I2C and HPD records; record lists end as 12.2 says; every count, size and offset
      bounded (bit flips of the table and truncated images tested). `AmdAtomDisplayObjects.hpp/.cpp`, AmdAtomDisplayObjectsTest.
- [x] 12.3 GPIO_I2C_Info entries and lookup by line id (valid when the clock mask register is non-zero), and bit-banged DDC
      (`AmdAtomGpioI2c`: DDC pad bit, A/enable cleared, mask set; drive by enable; sense by Y; masks cleared afterwards) as an exact register
      sequence.
- [x] 12.4 GPIO_Pin_LUT HPD pins (`hpd_pin_of`: bits 0/8/16/24/26/28 of the caller's HPD register, anything else none).
- [x] 12.2.1 SupportedDevicesInfo (`read_supported_devices`, `AmdAtomBoardConnectors.hpp/.cpp`): frev 1 and the `_2`/`_2d1` layouts with the
      entry count min(10 or 16, what the size holds) and the interrupt bitmaps after the entries; steps 1-9 (CV skipped, the nibble table,
      TV pseudo lines 50/51, the GPIO_I2C_Info lookup, HPD from the bitmaps (frev and crev > 1) or by device, CRT typed VGA, the quirks, the
      step 7 encoder table for pre-AVIVO, AVIVO, RS300-class and RS600-class, LCD line sharing (53), DFP + CRT merged into DVI-I with the
      DFP's HPD, the XTMDS dual-link rule for DFP2 on discrete boards). Bit flips and truncation tested (AmdAtomBoardConnectorsTest).
- [x] 12.15 board quirks: every connector row (`apply_connector_quirks`, per device and over Object_Header paths) and the three
      GPIO_I2C_Info fix-ups (`AtomI2cFixup` on `i2c_line_at` / `find_i2c_line`), each row tested with matching and other boards.
- [x] 12.5 and the path records of 12.16 (`read_display_object_info`, `AmdAtomDisplayInfo.hpp/.cpp`): 1.4 and 1.5 paths, other revisions
      refused; searches by connector and encoder; the record walk (0xFF, size 0, 256-record limit, a record used only when its size covers
      the structure); I2C, HPD, connector caps, connector speed, HPD and AUX/DDC LUTs, forced TMDS, encoder caps, bracket layouts v1/v2; the
      gpio_pin_lut lookup of an I2C record (`fw_i2c_pin`). Bit flips and truncation tested (AmdAtomDisplayInfoTest).
- [x] The rest of 12.16 (`AmdAtomDceInfo.hpp/.cpp`): dce_info 4.1-4.5 (caps, clocks, DVI/HDMI/DP SS, hardcode fields, chip id, VCO,
      dp_ref_clk, latencies, the golden table of 4.4 by offset and of 4.5 inline), the display clocks across firmware_info/dce_info/smu_info
      revisions (`read_display_clocks`), integrated_info's display fields (above), and the HDMI retimer/redriver programming
      (`program_hdmi_ext_chip` over `IAtomI2cBus`, with `AtomHwI2cBus` over ProcessI2cChannelTransaction): the SN65DP159 retimer from the
      board's table set (with the 0x0A read-modify-write and the 6G pairs above 340 MHz) or the default sequence, the VGA 640x480 fix-up, the
      PI3EQX1204 redriver buffer; tested against an I2C model and a fake I2C command table.
- [x] 12.6 DP AUX (`aux_transaction`, `AmdAtomChannel.hpp/.cpp`): request bytes (address, request nibble, size/transmit nibbles,
      address-only form), V1 and V2 layouts (ucHPD_ID 0-5), delay in 10 us units, the four reply statuses and the reply code, reply bytes from
      FB offset 20 cut to 16 and to the caller's buffer; copy-in, execute and copy-out under one Session (AmdAtomThreadsTest runs AUX
      transactions from six threads). AmdAtomChannelTest.
- [x] 12.7 hardware I2C (`hw_i2c_transfer`, `hw_i2c_register_write`): 3-byte write chunks, read chunks of 255 cut to the scratch, the
      zero-length probe, status checked per chunk, the one-shot register write.
- [x] 12.8 DP link configuration and training (`AmdAtomDpLink.hpp/.cpp`): the rate/lane search (`dp_link_config`, NUTMEG 2.70 only, 5.40
      only with a DP 1.2 source), DPEncoderService GET_SINK_TYPE, the panel mode and SETUP_PANEL_MODE with DPCD 0x10A for DP2, sink power
      (DPCD 1.1+), the DPCD over ProcessAuxChannelTransaction (`AtomAuxDpcd`: 16-byte pieces, DEFER retried 7 x 400 us, NACK / short reply /
      AUX error = AuxFailed, AUX timeout = Timeout), and steps 1-5 of training (`dp_link_train`): capabilities, D0, downspread, lane count with
      enhanced framing, LINK_BW_SET, TRAINING_START, clock recovery (pattern 1, lane set 0, the highest request across lanes, 5 tries at one
      voltage, max swing), equalization (TPS3 when the sink has it, 6 adjustments), then 400 us, pattern off and TRAINING_COMPLETE whatever
      the outcome. Tested against a model of a DP sink and an AUX command table (AmdAtomDpLinkTest).
- [x] 12.9 legacy CRTC tables (`AmdAtomCrtc.hpp/.cpp`): SetCRTC_OverScan with centring / aspect / border overscan, EnableScaler,
      UpdateCRTC_DoubleBufferRegisters, EnableCRTC, BlankCRTC, EnableDispPowerGating (with INIT), SetCRTC_UsingDTDTiming (border arithmetic)
      and SetCRTC_Timing (misc with double scan and replication, borders as overscan). AmdAtomCrtcTest.
- [x] 12.10 encoder and transmitter tables (`AmdAtomEncoder.hpp/.cpp`): encoder modes, dual link, lane counts, bpc codes, the DCE6 DIG to
      PHY map and PHY ids; DIGxEncoderControl crev 1-5 (V1/V2 transmitter select and link B with the rate bit kept, V3 DIG and bpc, V4 rate
      codes and HPD, V5 panel-mode / stream-setup / generic forms), UNIPHY/LVTMA TransmitterControl crev 1-6 (INIT with the connector id,
      SETUP_VSEMPH, reference clock per revision, V5 PHY/connector/DIG mode/HPD, V6 32-bit symbol clock and the DC DIG front end),
      ExternalEncoderControl 1.x/2.1/2.2/2.3 with ENCODER_INIT, SelectCRTC_Source 1-3, DAC1/DAC2EncoderControl, DAC_LoadDetection with the
      BIOS_SCRATCH_0 result, DVOOutputControl, the connection scratch bits, eDP panel power with the 300 ms HPD poll, and the enable/disable
      sequences of a DIG output (training, backlight and sink power behind hooks). 12.13: `set_backlight_level` (scratch, then
      BL_BRIGHTNESS_CONTROL and LCD_BLON, or LCD_BLOFF). AmdAtomEncoderTest.
- [x] 12.11 the pixel-clock call sequence (`AmdAtomPixelClock.hpp/.cpp`): the SS request per signal, the PLL input clock (HDMI deep
      colour, 12-bit DVO), AdjustDisplayPll crev 1-3 (DP by link rate, the V3 config and outputs), SetPixelClock crev 1, 2, 3, 5, 6, 7 (deep
      colour flags with the V5 name swap of section 16, external SS reference, V7 100 Hz clock and colour ratio), `program_pixel_clock`
      (adjust, dividers through the chip unit, SS off, SetPixelClock, SS on), the display engine clock (crev 5/6) and SetDCEClock 2.1.
      AmdAtomPixelClockTest.
- [x] 12.12 LCD panel (`AmdAtomPanel.hpp/.cpp`): LVDS_Info crev 1-3 (native DTD, off delay, misc, SS id, the patch records with absolute or
      relative offsets, fake EDID lengths, panel size, unknown types ending the walk) and lcd_info 2.1. AmdAtomPanelTest.
- [x] 12.13 backlight ownership (`gpu_controls_backlight`) and the level in BIOS_SCRATCH_2 bits 15:8 (written only on a change).
- [x] 12.14 TV, DAC and TMDS: AnalogTV_Info crev 1 (PAL totals less one) and 2, TVEncoderControl, CompassionateData packing per standard,
      TMDS_Info entries with the no-limit entry, selection and the R300-class register merge.
- [x] 12.17 DC command-table forms with a host path: SetPixelClock 1.7, DIGxEncoderControl 1.5, UNIPHYTransmitterControl 1.6 (DIG front end
      0 in the DC convention), SetCRTC_UsingDTDTiming in the atomfirmware layout (`set_crtc_dtd_timing_dc`), SetDCEClock 2.1. Not done:
      transmitter 1.7 (HPO instance) and lvtmacontrol, see "Open gaps".

### H. Power, suspend/resume, reset (15, 18 items 7-8) - `AmdAtomPost.hpp/.cpp`
- [x] `post_on_resume`: the 7.4 test again (BIOS_SCRATCH_7 or CONFIG_MEMSIZE), ASIC_Init only when it says so (legacy or v2.1 form,
      memflag 0); `post_after_reset`: ASIC_Init unconditionally with memflag 0, then ATOM_S3_ASIC_GUI_ENGINE_HUNG cleared (`mark_engine_hung`
      sets and clears it, writing only on a change); `save_scratch_registers` / `restore_scratch_registers` for the eight (radeon) or sixteen
      scratch registers. Failing ASIC_Init leaves the hung bit set and reports the run (AmdAtomPostTest).

### I. Image scan tool (19)
- [x] `AmdAtomScanner` (`AmdAtomScan.hpp/.cpp`) decodes every command table of an image with the 8.5 encoding (the opcode map is shared
      with the interpreter through `AmdAtomOpcodes.hpp`), following fall-through, jumps and SWITCH cases, never executing; it counts
      opcodes, source and destination operand spaces, REPEAT/BEEP/SAVE_REG/RESTORE_REG, SET_PCI_PORT/SET_SYSIO_PORT, CTB_DS, calls of absent
      tables, how each path ended, undecoded bytes, the revision of every command and data table, and the firmware_info 3.5 reserved words.
      The host tool is the test binary itself: `build/hosttmp/AmdAtom/tests/AmdAtomScanTest <image>...` prints the counts per image and in
      total (no arguments: the self test, with every instruction form, the control flow, every path end, truncation and bit flips).
- [gap] Running it over shipped images to answer the section 19 questions: this environment has no VBIOS image (linux-firmware carries none
      for discrete GPUs, and no card is present).

## Never run on hardware

Nothing in this unit has run on an AMD GPU or against a real VBIOS image: this environment has neither an AMD card nor a VBIOS image
(linux-firmware carries none for discrete GPUs). All tests use synthetic images built by `tests/FakeAmdAtomImage.hpp` and models written
from the document, so they prove that the code agrees with the document, not that the document agrees with shipped images. The unit has
no QEMU path either: no QEMU machine models an AMD GPU with an ATOM BIOS. On every architecture the kernel reaches the unit only through
the AMD units that name it in `needs` (R2). The first hardware steps: read the VBIOS of a card through sysfs or VFCT, open it, compare the
strings with what Linux reports, run `AmdAtomScanTest <image>` over it, run ASIC_Init on an un-posted secondary GPU, and compare an
interpreter trace with Linux's ATOM debugging output.

## Open gaps

| Gap | Cause |
|---|---|
| Recorded-trace comparison of the interpreter against Linux (18 item 3) | Needs a real VBIOS image and an AMD card under Linux with ATOM debugging; neither is here. Every opcode is unit-tested with synthetic tables instead. |
| Section 19 answers (opcodes without defined behaviour, PCI/SYSIO in shipped images, PLL/MC on R600+, CTB_DS on radeon-era chips, firmware_info 3.5 boot clock words, SupportedDevicesInfo questions, PowerPlay V1/V2 numbering) | Need real images; the scan tool exists (`AmdAtomScanTest <image>...`) and counts every one of them. |
| Section 19 "needs a hardware test" items (AUX `ucDelay` unit, `ucI2CSpeed` unit, PCI-port semantics, the scratch race, the DIGxEncoderControl 1.1 rate bit) | Need hardware; the unit follows the document's stated choice for each and takes one lock around copy-in, execute and copy-out (AmdAtomThreadsTest). |
| asic_internal_ss_info 4.1 | Neither the document nor its companions mention a 4.1 revision or give its layout (15.3 covers frev 1-3; DataTables has V1-V3 only). Not read; atomfirmware SS comes from dce_info, smu_info and integrated_info, which the document describes. |
| TransmitterControl crev 7 (12.17 HPO instance) | No layout in the companion: returns BadRevision. |
| lvtmacontrol and the DMCUB forwarding of the DC tables | The document gives no host path (DMCUB only); DisplayCore's. |
| DVOEncoderControl | Not described by the document; not implemented. |
| Legacy MultimediaCapabilityInfo / MultimediaConfigInfo | Section 13: no driver uses them and the document gives no use for their fields; `read_multimedia_info` returns BadRevision on legacy images. |
| Chip rules of 7.4 (SR-IOV VF, AID APUs, Fiji SMC version, XGMI, reset-on-init, radeon VM guest / Apple EFI) and the PSP bootloader wait of 7.6 v2.1 | Need chip knowledge this unit does not have; the chip units and FirmwarePspSmu apply them before calling the unit's post tests and ASIC_Init. |
| What the chip unit supplies for fetching | Finding the ATRM method, mapping the ROM BAR and platform ROM, the SR-IOV "dynamic critical region" source, the SMC indirect lock and the IP discovery segment bases are the chip unit's; the fetch helpers take them as interfaces or values. |
| MM_DATA offset | The document does not give it; an index beyond the BAR goes to the host (`IAmdAtomHost::read_register/write_register`), which knows the chip's indirect space. |
| Disagreements with the existing `hardware::AtomBios` (`src/Hardware/GraphicsProcessingUnit/AMD/AtomBios.cpp`) | The contract row marks it EXISTING and the unit may not change it, so the unit has its own interpreter written from 8.5.6's native column. Where the old one differs: unknown opcodes end a table successfully (here: InvalidOpcode); REPEAT/BEEP/SAVE_REG/RESTORE_REG are ignored (here: NotImplemented); SET_PCI_PORT/SET_SYSIO_PORT are 2 bytes (here 1); no PCI configuration access; two comparison flags instead of the four-valued state; a bad SWITCH case returns instead of failing; WS sized in dwords; out-of-range PS/WS/FB accesses ignored (here they fail the table); nesting limit and watchdog clock differ. See R1. |
| Workspace size: 8.4 versus 8.5.6 | 8.4 says the WS byte counts dwords (Linux); 8.5.6's native column says bytes rounded up to a dword. The default follows 8.5.6; `Config::workspace_in_dwords` gives the Linux sizing. Only a trace can say which one tables rely on. |
| Operation budget | The document's watchdog sees only a loop with one jump target; the interpreter also caps a top-level run at `Config::max_operations` (200 million). The number is this unit's choice. |
| Choices of the interpreter and image where the document leaves room | CLEAR of MMIO index 0 writes 0 (AMD parser); the IIO index is bounded by the table's declared size and a later program with the same id replaces the earlier one; the part-number NUL skip is applied after the `ATOMBIOS` search; the name stops at the first NUL. The scanner decodes SET_PCI_PORT/SET_SYSIO_PORT as one byte, like the interpreter, and cannot decode past REPEAT/BEEP/SAVE_REG/RESTORE_REG, whose operands no source defines. |
| Object_Header sub-tables and the declared size | The document does not say whether the declared size covers the sub-tables and records; the walk bounds them by the image and each record's own size. |
| umc_info 3.1/3.2 ECC capability | The document gives only "on by default"; a board with ECC on by default is reported capable. |
| VRAM_Info module id equal to the module count | 9.2 resets the id only when greater (as amdgpu); an equal id selects the module after the last, and the reader fails with TableMalformed unless the table has room. |
| Default display clock | `legacy_clocks` applies amdgpu's rule (below 539 MHz -> 600, 539-600 -> 625, section 16); radeon's per-DCE substitution is the chip unit's (the raw value is reported too). |
| FirmwareInfo 2.2 PLL limits | 2.2 reuses those fields as reserved; the limits read as absent and get the 12.11 defaults. The document does not say where a 2.2 driver takes them from. |
| Pass 3 choices (power tables) | ASIC_InternalSS_Info entries are counted as (declared size - 4) / 12 for every frev; ENABLE_SPREAD_SPECTRUM_ON_PPLL_V3 `usSpreadSpectrumAmountFrac` left 0 (no value given); the DCE4 V2 form fills the percentage as well as the amount; the amount field formula of 12.11 is taken literally; the PPLib header revision comes from `usTableSize`; extended-header fields read only when `usSize` covers them; fan-table fields by the format byte; the frev 6 STATE_V2 field order from the structure layout; the frev 6 non-clock stride fixed at 24 bytes; an I2C voltage object's entry count from its object size; the 4.1/4.2 VDDC range reported raw (no unit given); leakage arrays bounded by the declared size; an MC register whose low nibble is neither 4 nor 0 reads 0; power command calls hand the tables a 48-byte zeroed PS and EnableSpreadSpectrumOnPPLL 8 dwords. |
| Pass 4 choices (channels, connectors, panel, CRTC) | AUX byte 3's transmit nibble keeps the low four bits of the count; a read with a payload is refused; the reply is cut to 16 bytes; the AUX table revision is not checked (the caller passes `kAuxNoHpdId` before DCE4). HW I2C: every zero-length message is a probe write; reads are cut to the FB scratch. SupportedDevicesInfo: interrupt bytes right after the entries the declared size holds; DFPs for the merge are ATOM_DEVICE_DFP_SUPPORT without bit 6; step 9's table is not in the document, so each connector type maps to the ObjectID.h connector of the same name with enum 1; quirk rows that name a device test its bit; a quirk's line id is radeon's line_mux slot, written back to `connector_object` on the object-table path. displayobjectinfo: a bracket layout record is taken from any of a path's record lists; FRL rates are not decoded (no thresholds). LVDS_Info crev 3 uses the V13 off delay (4 ms units); a non-empty fake EDID record is 3 + EDID bytes long. SetCRTC_Timing: double scan sets ATOM_DOUBLE_CLOCK_MODE and a pixel-doubled mode the replication bits; the aspect overscan compares source.v x target.h with target.v x source.h. |
| Pass 5 choices (encoders, pixel clock, DP) | DIGxEncoderControl crev 2 uses the crev-1 layout; 5.40 and 3.24 Gb/s refused on crev 1-3; LINK_SETUP refused on crev 5; the crev 5 stream setup passes the HDMI deep-colour clock; IGP lane-select bits left 0; LVTMA uses transmitter select 0; the crev 5/6 clock source is 3 for DP with an external clock; DAC load detection sets the YPrPb flag for CV and TV1; the connection scratch sets the CRT colour and TV1 composite bits and clears the S6 request bit; SETUP_PANEL_MODE runs for DP and external encoders; ExternalEncoderControl SETUP is 0x0F on every revision; SetPixelClock crev 7 passes the mode clock with the ratio; crev 2 misc left 0; the link search takes rates outer, lanes inner; DP training writes the pattern without the scrambling-disable bit, takes delays from the DP standard, bounds clock recovery at 32 loops (this unit's number) and runs the finishing steps after a failure; DEFER retried 7 x 400 us. The DC SetCRTC_UsingDTDTiming field mapping is not spelled out by 12.17; it was resolved by reading the reference DC source's description and written from it. |
| Pass 6 choices (dce_info, integrated_info, retimers) | dce_info, smu_info WAFL and integrated_info SS percentages use divider 1000; HDMI/DVI SS on dce 4.2-4.5 from dce_info; DP SS on 4.5 falls back to dce_info without integrated_info, on 4.2-4.4 is "not found" without smu_info; a percentage of 0 is "not found"; the 4.4 golden table must have version 1 and its 36 bytes inside the image; smu_info 3.4's WAFL fields are not read (no fields at those offsets); `dp_ss_control` has no field in the layouts; the 1.11 `dp_tuningset` is reported as the RBR set; `fix_dp_voltage_swing` read for the legacy table and 2.2+; the retimer sequence stops at the first I2C failure; a retimer set is unusable with address 0, more than 9/3 pairs or an index above 0x20. The PI3EQX1204 byte 6 (0x4E above 340 MHz, else 0x4A) is not in the document; taken as a fact from the reference DC source and written from that description. The VCE state's `ucClockInfoIndex` is reported as stored. Legacy integrated-info HTC defaults and per-chip revision demands stay with the consumer units. |
| loongarch64 compiler warnings | The loongarch64 compile shows 46 times the toolchain's "triple-implied ABI conflicts with provided target-abi 'lp64s'" warning (one per file and pass). It comes from the shared kernel flags of `scripts/driver-unit-check.sh`/cmake and appears for every unit (AdrenoIr3 28, AmdCore 52, ...), not from this unit's code; x86_64, aarch64 and riscv64 compile with 0 warnings. See R3. |

## Integration requests

### R1: Move the existing ATOM BIOS callers to the unit, or retire `AtomBios.cpp`
- File: src/Hardware/GraphicsProcessingUnit/AMD/AtomBios.cpp/.hpp and its users AmdVbios, AtomConnectors, AtomI2c and the AMD GPU driver;
  tests/AtomBiosTest.cpp, AtomConnectorsTest.cpp, AtomI2cTest.cpp.
- Change: point the users at `hardware::amd_atom::AmdAtomImage` / `AmdAtomInterpreter` through an `IAmdAtomHost` adapter over their
  register access (read_register/write_register by dword index, PLL/MC/config space returning `false` when unavailable), and the
  connector/I2C users at `read_display_paths` / `read_display_object_info` / `hw_i2c_transfer`; then retire `AtomBios.cpp`. (Or apply
  the 8.5.6 rules listed under "Open gaps" to `AtomBios.cpp`.)
- Why: the old interpreter differs from the document on the points listed under "Open gaps"; two interpreters for one image is a
  maintenance and correctness risk.
- Without it: the unit works and is tested on its own; the old callers keep the old behaviour.

### R2: Link the unit into the kernel through its users
- File: the `Driver.unit` of RadeonKmsCore, AmdgpuCore, DisplayCore, FirmwarePspSmu and the AMD chip units.
- Change: add the line `needs: AmdAtom`.
- Why: a library unit with no `register` line is built only when a dependent unit names it.
- Without it: the unit compiles and passes its tests under `scripts/driver-unit-check.sh`, but is in no kernel image.

### R3: Silence the loongarch64 target-abi warning in the shared kernel flags
- File: cmake/loongarch64.cmake (`target_compile_options(BOOTLOONGARCH64 ...)`, `-march=loongarch64 -mabi=lp64s -mfpu=none`), whose
  flags scripts/driver-unit-check.sh takes for the loongarch64 compile, and the toolchain's target triple.
- Change: make the target triple agree with the soft-float ABI (a triple whose implied ABI is lp64s, such as a `...-gnusf`/soft-float
  LoongArch triple), or add the flag that suppresses this warning class for that target, so that "triple-implied ABI conflicts with
  provided target-abi 'lp64s'" is no longer emitted.
- Why: contract section 8 item 6 asks for no warnings; this one comes from the shared flags for every unit, and a unit may not edit them.
- Without it: the loongarch64 compile reports 46 warnings for this unit, all of this one kind; code generation is unaffected.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/AtomBios --clean
```

It compiles the twenty-three sources with the kernel flags of every architecture and runs AmdAtomImageTest, AmdAtomInterpreterTest,
AmdAtomPostTest, AmdAtomThreadsTest, AmdAtomFetchTest, AmdAtomDataTablesTest, AmdAtomDisplayObjectsTest, AmdAtomPowerTablesTest,
AmdAtomPowerCommandsTest, AmdAtomChannelTest, AmdAtomBoardConnectorsTest, AmdAtomDisplayInfoTest, AmdAtomPanelTest, AmdAtomCrtcTest,
AmdAtomEncoderTest, AmdAtomPixelClockTest, AmdAtomDpLinkTest, AmdAtomDceInfoTest, AmdAtomIntegratedInfoTest and AmdAtomScanTest under
ASan and UBSan; the binaries are in `build/hosttmp/AmdAtom/tests/`, so one test runs again by name as
`build/hosttmp/AmdAtom/tests/AmdAtomPostTest`. AmdAtomThreadsTest runs six threads (interpreter sessions, AUX transactions) and was
also built with `-fsanitize=thread` (the flags of `tests/run_host_tests.sh` with `thread` in place of `address,undefined`) into
`build/hosttmp/AmdAtom/tsan/`: clean (re-run in the review of 2026-12-22). The register sequences of the fetch path are checked against
`tests/RegisterModel.hpp` and the device models in `tests/FakeAmdAtomFetch.hpp`, which were written from the document; they validate the
code against the document, not against hardware. Regenerate the headers with
`python3 -I src/Hardware/GraphicsProcessingUnit/AMD/AtomBios/generate_tables.py`. On real hardware, look first at the result of
`AmdAtomImage::open` and the strings (they must match what Linux reports), then at the `AtomRun` of ASIC_Init and the interpreter's
event counters (`iio_bad_program`, PCI/SYSIO and PLL/MC accesses).
