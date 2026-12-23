# AMD firmware, PSP and SMU: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu` (manifest `Driver.unit`, name `AmdFw`, namespace `hardware::amd_fw`) is
a **library unit**: it has no `register` line and no `DriverDescription` of its own. The AMD family units of wave 2 (SouthernSeaIslands,
VolcanicIslandsPolaris, Vega, Navi1x to Navi4x) and the wave 1 units AmdgpuCore, DisplayCore and VideoCodecs use it to name, parse and
load firmware, to bring up the Platform Security Processor (MP0) and to talk to the power-management firmware (SMU/SMC, MP1). It is built
for every kernel image (`arch: all`, no floating point). It is written from [docs/Hardware/AMD/FirmwarePspSmu.md](../../AMD/FirmwarePspSmu.md)
and its companions. **It has never run on hardware**; what the tests prove is that register sequences, layouts and protocol decisions agree
with the document, against register models and a PSP model written from the same document.

The unit reaches the GPU only through `IAmdFwDevice` (`AmdFwDevice.hpp`): the register BAR as a `driver::IRegisterSpace`, the IP segment
bases (from IP discovery or the fixed Vega tables), SMN access, HDP flush and invalidate, and GPU-visible buffers. AmdgpuCore (same wave)
owns all of these; until its unit exists the integration request R1 below says what it implements, and the tests use `tests/FakeAmdFwGpu.hpp`.

This is pass 8 of the unit (an independent review after pass 7): the checklist below says what is done and what is not.

Last check (pass 8): `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu --clean` passed: 22 sources
compiled for x86_64, aarch64, riscv64 and loongarch64 with no warnings from the unit (loongarch64 counts only the toolchain's ABI notice,
two per source, that every unit gets; see Open gaps); all 23 host tests passed (ASan + UBSan): AmdFwIdentifyTest, AmdFwHeaderTest, AmdFwSmuTest, AmdFwPspTest,
AmdFwPspServicesTest, AmdFwSmcTest, AmdFwSmu8Test, AmdFwAutoloadTest, AmdFwThermalTest, AmdFwSmuControlTest, AmdFwSmuPowerTest,
AmdFwSmuTablesTest, AmdFwFanTest, AmdFwPspLoadTest, AmdFwRuntimeDbTest, AmdFwSmuStartTest, AmdFwSmuOverdriveTest, AmdFwPowerplayTest,
AmdFwGc9LoadTest, AmdFwKvDpmTest, AmdFwSmuMetricsTest, AmdFwTrustedAppsTest, AmdFwMemTrainingTest. The five tests with threads also
passed under `-fsanitize=thread` (g++, no reports).

## Checklist

Derived from the document's section 18 and from every other section, in bring-up order. `[x]` = implemented to the document and tested;
`[ ]` = remaining; `[gap]` = recorded under Open gaps with its cause.

### Identification and names (sections 1, 7.1, 8.1, 16)

- [x] I1. MP0 version to PSP protocol variant, RLC-autoload-through-PSP and boot-time-TMR flags (1.2), centralised PMFW (7.2 step 8),
      bootloader stages per variant (6.2 table). `AmdFwIdentify`.
- [x] I2. MP1 version to swsmu back end and kind (1.2), mailbox register layout (5.2), firmware-flags offset (5.2), MP1_PUB_CTRL.
- [x] I3. Legacy file prefixes for MP0 and MP1 (1.2), numeric `psp_<maj>_<min>_<rev>` / `smu_<maj>_<min>_<rev>` forms; PSP suffixes
      (`_sos`, `_ta`, `_toc`, `_rl`, `_asd`, `_cap`) and SMU names (8.1).
- [x] I4. Kicker and variant images by PCI device and revision (1.3): SMC kickers (CI, VI), Polaris soft-key, Vega 10 ACG, PSP/SMU
      kickers (0x744B rev 0, 0x7551 rev 0xC8), PSP 15.0.0/15.0.9 signing suffix from `C2PMSG_63` (`_l`, `_p`, unknown, unreadable),
      15.0.8 revision 0 `_toc_1`.
- [x] I5. Load type per chip and parameter (7.1).

### Registers and generated tables (sections 5, companions)

- [x] G1. `AmdFwEnums.hpp` generated from FirmwarePspSmu.Enums.md (PSP control and ring commands, firmware types, bootloader commands,
      ring types, register-programming ids, TA types, runtime-database types, container descriptor types, microcode ids, RLC autoload
      ids GC 10/11/12, the three microcode-id to firmware-type maps).
- [x] G2. `AmdFwSwsmuMaps.hpp` generated from FirmwarePspSmu.SwsmuMaps.md (18 back ends: messages with VF/RAS/no-precheck flags,
      clocks, features, tables, power sources, workloads), dense tables indexed by the generic vocabulary.
- [x] G3. `AmdFwSmuMessages.hpp` generated from FirmwarePspSmu.SmuMessages.md for the powerplay interfaces (SMU 7, 8, Vega 10/12/20, Raven).
- [x] G4. PSP C2PMSG layout per MP0 version (5.1) including MP0 15.0.x arrays and segments; SMU mailbox layouts per MP1 version (5.2).
- [x] G5. MP 15.0.x register constants generated from FirmwarePspSmu.Mp15Registers.md (`AmdFwMp15Registers.hpp`: per-version
      namespaces `mp15_0_0`, `mp15_0_3`, `mp15_0_8`, registers with fields, C2PMSG arrays); `AmdFwIdentify.cpp` takes the PSP and SMU
      mailbox registers of 15.0.0/15.0.3/15.0.8/15.0.9 from them. 15.0.5 stays hand-written from section 5.1 (the companion has no 15.0.5).
- [x] G6. `AmdFwRegisters.hpp` generated from the section 5.3 to 5.6 tables: SMU 7 indirect registers and fields (`smu7`), the Kaveri
      access registers and legacy messages (`kv`), SMU 8 registers (`smu8`), THM layouts per version and fields (`thm`), GC 9 direct-load
      registers (`gc9`).

### Firmware files (section 8)

- [x] F1. Common 32-byte header and size validation (8.2).
- [x] F2. SMC v1.0 / v2.0 / v2.1 headers and the power-play table pick by id (8.3, 8.8).
- [x] F3. PSP container v1.0-v1.3 and v2.0/v2.1 including the auxiliary half (8.4); bootloader image size rule (1 B to 1 MiB).
- [x] F4. TA container v1.0 (with its offset quirks) and v2.0 (8.5).
- [x] F5. GFX v1.0 (jump table) / v2.0 (RS64 ucode, data, start address), MES v1.0, RLC v1.0 extensions (8.3).
- [gap] F5b. RLC v2.0-v2.5 and SDMA v1.0/v1.1/v2.0/v3.0 extensions: not parsed yet (the document names their fields but gives no
      offsets for RLC v2.0 and SDMA; see Open gaps).
- [x] F6. Firmware buffer layout: 4 KiB-aligned images, MEC1 jump table after the MEC image with SMU loading (8.6.1).
      `FirmwareBufferLayout`.
- [x] F7. RLC backdoor autoload TOC v1/v2: parse (units, stop at id 0 / id count / 64 entries; the id-count check also on GC 12), GC 10
      CP-image page rounding, buffer size and alignment rules (23 MiB minimum on GC 12), copy, GC 11 mask patch, GC 12 dword patch (8.7).
      Truncation and bit-flip runs in AmdFwAutoloadTest.
- [x] F8. CP jump-table buffer for the GFX9/10 RLC (8.7): CE, PFP, ME, MEC, MEC2 tables from `GfxV1::jump_table`, concatenated.

### Access patterns (section 6)

- [x] A1. swsmu message mailbox (6.5): every MP1 register layout, pre-poll unless first message or no-precheck, argument registers,
      response decoding (OK, failed, unknown, prerequisites, busy, debug end, undefined), hung state after an undefined response,
      RAS-priority gating, VF gating, output values read back, timeouts (2 s).
- [x] A2. SMU debug mailbox (6.6).
- [x] A3. Powerplay mailbox (6.7) for Vega 10/12 (one-VF registers named by `smu_traits`), Raven, Vega 20 with "any response but 1
      fails"; SMU 7 mailbox (0xFFFF device gone, argument left alone when there is none); SMU 8 mailbox. `LegacyMailbox`.
- [x] A3b. Kaveri/Kabini/Mullins mailbox (15.3.3): `LegacyKind::Smu7Fusion` (argument, message, poll, 1 OK, every other value a
      failure, no pre-wait or response clear); `kv_query()` reads the result from SMC_SYSCON_MSG_ARG_0; `kv_temperature()`.
- [x] A4. SMC RAM access (6.9): `AmdFwSmc` over the SMU 7 (INDEX_11/DATA_11) and Kaveri (INDEX_0/DATA_0) pairs: registers,
      big-endian byte strings with partial dwords merged by read-modify-write, aligned start on SMU 7 dGPUs and unaligned on Kaveri,
      limits, the raw auto-increment upload; one mutex per pair (several-thread test).
- [x] A5. SMU table transfer (6.8), mailbox side: SetDriverDramAddrHigh/Low, SetToolsDramAddrHigh/Low, `(sub << 16) | table`
      argument, copy + HDP flush before Dram2Smu, HDP invalidate + copy after Smu2Dram, refusal of absent/unknown/non-transferable
      tables and of a table larger than the buffer.
- [x] A5b. Driver-table sizing and placement rule (`driver_table_plan()`: largest non-tool table or the caller's run-time size, page
      rounded; VRAM, or VRAM-or-GTT on the 13.0.6-class APU without tool table), per-transfer size check, metrics 1 ms rate limit
      (`SmuMetricsCache`, forced read, invalidation on failure). The powerplay (Vega/Raven) per-table buffers belong to N6.
- [x] A6. PSP bootloader protocol (6.2): sOS-alive skip, 13.0.6-class C2PMSG_33 wait (implemented, its 3000-retry path not run by a
      test), per-variant ready mask and retries, private-buffer zero + copy (1 B to 1 MiB), C2PMSG_36 = address >> 20, stage command,
      sOS start wait (20 ms, C2PMSG_81 change), sOS version (C2PMSG_58 on v13+), v3.1 20 ms after SYS, stage order of 7.2 step 3.
- [x] A6b. MP0 15.0.3 sign of life (PCRU0 C2PMSG_35 == 0xAAAA from the generated layout); sOS unload wait (v11,
      `wait_tos_unload()`); SPL-to-KDB fallback on 13.0.0/13.0.7 (a timed-out SPL stage is retried with the KDB image;
      `spl_fell_back_to_kdb()`).
- [x] A7. KM ring create / destroy / write pointer, bare metal and SR-IOV (6.3); v3.1 IH reroute (VMC, UMC).
- [x] A8. Ring command submission (6.4): command buffer, frame, slot wrap after 64 frames, HDP flush/invalidate, fence poll
      (20 000 x 150 us), response status/session/firmware address/TMR size; builders LOAD_TOC, SETUP_TMR/VMR (flags, boot-time zeros),
      DESTROY_TMR/VMR, LOAD_IP_FW, AUTOLOAD_RLC. A non-zero status is returned as CommandFailed with the status, so the load sequence
      (N1) can treat TEE_ERROR_CANCEL on a 13.0.2 REG_LIST as "already loaded".
- [x] A9. Register programming without a ring (GBR_IH_SET on SR-IOV v13).

### Initialization (section 7)

- [x] N1. PSP load order (7.2) (`AmdFwPspLoad.hpp/.cpp`, AmdFwPspLoadTest): training, ring memory, bootloader stages in order with the SPL rule (send the SPL image, fall back to
      KDB), interrupt, ring, reservation query (0x50/0x51), LOAD_TOC and TMR sizing/allocation, centralised SMU before SETUP_TMR,
      SETUP_TMR/SETUP_VMR with its skips and flags, LOAD_IP_FW order with every skip, P2S table version gate, AUTOLOAD_RLC, ASD, RL,
      XGMI under SR-IOV, TAs; failure clean-up; suspend (DESTROY_TMR/VMR, ring destroy). Memory training is asked through the hook
      `IPspLoadHooks::train_memory`, which the family unit implements with `AmdFwMemoryTraining` (P1).
- [x] N2. Trusted applications (8.9): LOAD_TA / LOAD_ASD / INVOKE_CMD / UNLOAD_TA bodies and session handling, BOOT_CFG
      (set, get, invalidate; refused under SR-IOV) in `AmdFwPsp`; the TAs above them in `AmdFwTrustedApps.hpp/.cpp`
      (AmdFwTrustedAppsTest, a TA model on the PSP model's response hook): one 16 KiB shared buffer per TA (4 KiB aligned, VRAM or GTT)
      and one mutex around it; RAS (init flags, the GECC boot-configuration policy, enable/disable features, injection with the
      instance mask in sub-block bits 31:12, MCA/PA address query, the interface-version, ECC-switch, access-denied and fatal-interrupt
      rules, unload of a set-up the TA refused, four threads); XGMI (initialise with the extended-record flag and capabilities, hive and
      node ids, topology with peer links or extended peer links, hop/link/port rules and the hive reflection `xgmi_reflect` through
      `IXgmiHive`, set topology with sharing on, 64-node limits); RAP (initialise, L0 validation with its six outputs, unload and free
      on failure); secure display (no display hardware refused, QUERY_TA must answer success and 0xAB, ROI CRC v1/v2 with PHY < 4 and
      15/16-byte I2C buffers). None is driven under SR-IOV (XGMI only takes the host's extended-link flag there).
- [x] N3. swsmu bring-up (7.3) and resume (`AmdFwSmuStart.hpp/.cpp`, AmdFwSmuStartTest): PMFW check, interface and firmware versions,
      APU EnableGfxImu (asynchronous unless PSP-loaded) and power-up hook, display count, driver/tool/DRAM-log addresses, power-play
      table upload (not with SCPM, not on APUs without the table), BTC, UCLK shadow with WBRF, allowed mask, PCIe override, all features,
      enabled mask, DPM-table hook, thermal range and THM/MP1 interrupts, AllowIHHostInterrupt, DALNotPresent, deep-sleep DCEFCLK;
      quick resume of 11.0.7/11/12 and 11.5.0/2. MP1 15 single-message table addresses (`SetDriverDramAddr`, low/high in ARG0/ARG1).
- [x] N4. SMU 7 start (7.4): `smu7_probe()` (running check, protected mode, hard/soft key) and `smu7_start()` (non-protected: boot
      sequence wait, flags clear, reset, upload, jump 0xE0008040, clock, release, INTERRUPTS_ENABLED; protected: reset, upload, status
      clear, clock, release, RCU interrupts, Test message with 0x20000, SMU_DONE, SMU_PASS, reset pulse, INTERRUPTS_ENABLED);
      `smu7_read_header()`; `UcodeLoadStatus` soft-register offset per chip. `AmdFwSmc.hpp/.cpp`.
- [x] N5. SMU 8 start (7.5) and job list (8.6.2): version read, 4 KiB TOC with job list and tasks in the order of 8.6.2, Stoney remap,
      scratch areas, load sequence and mask (0x17F / 0x13D), MEC instruction-cache base, clock-table exchange. `AmdFwSmu8.hpp/.cpp`.
- [x] N6. Vega 10/12/20 and Raven powerplay (7.6) (`AmdFwPowerplay.hpp/.cpp`, AmdFwPowerplayTest): per-table page-aligned buffers
      (VRAM; Raven VRAM or GTT) with sizes and TABLE_* numbers generated from the TablesSmu9to12 companion (`kPowerplayTables`), the
      transfers with the table's own address before every message (Vega 20 workload bit in 31:16), start checks (flags at 0x3010028 /
      0x3010024, SMU9 interface 0xE with the 0x687F C0/C1/C3 exception, tool table, Raven version >> 8 and the Raven 1 < 0x1E45 GFXOFF
      rule, interface 6 or 7, Vega 20 0x282100 / 0x283200 / 0x282E00 gates), the Vega 10, Vega 12 and Vega 20 enable sequences (PCIe
      override, max sustainable clocks with the DC-mode fallback and the UCLK cap, OD8 check, GetPptLimit), the Raven run time
      (DPMCLOCKS, graphics range, SetGfxCGPG, resume restore, GFXOFF with the PWR_MISC_CNTL_STATUS poll, workload with GFXOFF held
      off, VCN/SDMA/MMHUB, display count, deep-sleep DCEF clock), PPTable thermal limits.
- [x] N7. Direct CP/RLC load on GC 9 (8.7, registers 5.6) (`AmdFwGc9Load.hpp/.cpp`, AmdFwGc9LoadTest): RLC stop / load at 0x2000 /
      start (dGPU GUI-idle interrupt, 50 us steps) / reset (SOFT_RESET_RLC) and the resume order (CGCG_CGLS cleared, power gating);
      PFP, CE, ME through their ports; MEC halt, the image in a 4 KiB-aligned GPU buffer behind CP_CPC_IC_BASE (VMID 0, CACHE_POLICY
      0), the ME1 jump table from jt_offset, MEC2 sharing the image; the PSP un-halt; RLC safe mode (only with the RLC running and
      clock gating supported, poll of CMD). Every image is checked before the engine is halted. The GUI-idle interrupt, the SERDES
      idle wait and the power-gating set-up are the GC family's registers (docs/Hardware/AMD/Vega.md) and come in through
      `IGc9RlcHooks`.

### Other PSP services (section 8.11, 8.12)

- [x] P1. Memory training (8.11) (`AmdFwMemTraining.hpp/.cpp`, `AmdFwPsp::memory_training_command`, AmdFwMemTrainingTest): the
      operation rules in their order, the command (C2PMSG_36 = area >> 20, DRAM long/short train, bit 31 and status 15:0, ready and
      completion waits sharing the 3 s budget; v11, v13, v14, v15.0.3 only), RESTORE of the driver's cache to the 0x1000 bytes at area +
      0x8000, the lowest 32 MiB of VRAM saved to a GTT buffer around a long training and written back also when it fails, SAVE of the
      training data into the cache. CPU access to VRAM through `IAmdFwVramAccess` (R2). The area's place and the PSP-to-host header
      layout are the caller's (Open gaps).
- [x] P2. Runtime database (8.12) (`AmdFwRuntimeDb.hpp/.cpp`, AmdFwRuntimeDbTest with every truncation and bit flip): location, header, directory, boot configuration, SCPM status; training decision.
- [x] P3. USB-C PD firmware load and version, SPI ROM update and dump with the 60 s wait (8.12).
- [x] P4. Mode-1 reset through the PSP (v3.1, v11, v12 waits; others NotSupported), 13.0.10 fatal-error quirk, sOS reload decision
      (13.0.2/6/14), the auxiliary sOS rule (`aux_sos_required`, 13.0.6) and the SMU reload check (`smu_firmware_running`).

### Interrupts (section 14)

- [gap] Q1. Done (`AmdFwThermal.hpp/.cpp`, `AmdFwSmuStart.hpp/.cpp`): THM interrupt enable/disable and thresholds (14.2), MP1 software interrupt enable/disable/ack
      (MP1 13.0.0 and 15.0.x), context decoding into actions (AC/DC re-enable, fan abnormal/recovery threshold), software CTF check.
      `AllowIHHostInterrupt` in the bring-up and `ReenableAcDcInterrupt` / threshold changes in `handle_mp1_event`. Gap: the MP1
      interrupt registers of the other MP1 versions are not in the document (see Open gaps).
- [x] Q2. PSP 15.0.8 interrupt (14.3): enable, disable, ack, event decoding (`AmdFwPsp`).

### Power, clocks, thermal, reset (section 15)

- [x] W1. Feature masks (15.1 policy flags `ppfeature::*`, clock/power gating flags; 15.2 read / enable / disable / allowed / all /
      all-but-one, SCPM refusal). `AmdFwSmuControl`.
- [x] W2. DPM controls (15.3): level count (fine-grained bit), frequencies, DC max, min/max, soft/hard limits with the SMU 13 rounding
      and the automatic values, power limit (SMU 11 and SMU 13/14 encodings), power source, XGMI mode, boot-frequency fallback.
- [x] W3. Workload profiles and custom coefficients per back end (15.3.1): the workload mask per back end (SetWorkloadMask or
      ActiveProcessNotify, Arcturus custom gate, 13.0.0/13.0.10 compute power-saving bit, 14.0.2 deep-sleep toggling) in
      `AmdFwSmuControl`; the custom activity-monitor coefficients of Navi 1x, Sienna Cichlid class, Arcturus, 13.0.0, 13.0.7, 14.0.2
      (`set_custom_profile`, AmdFwSmuOverdriveTest: every field of every layout, partial input, refusals before any transfer). The
      Raven (smu10) workload with GFXOFF held off is `AmdFwPowerplay::raven_set_workload` (N6).
- [x] W4. Overdrive (15.3.1): APU limits (`commit_apu_gfx_limits`, `commit_apu_overdrive` on 13.0.6/13.0.12/15.0.8), Van Gogh CCLK
      limits, Cyan Skillfish GFXCLK request and voltage (`AmdFwSmuControl`); the table overdrive (`AmdFwOverdrive` in
      `AmdFwSmuOverdrive.hpp/.cpp`): Navi 1x (clock limits, the three-point curve in mV x 4, GetVoltageByDpm default) and Sienna Cichlid
      class (UclkFmin, VddGfxOffset with the 11.0.7 firmware gate), upload only on change; 13.0.0/13.0.7/14.0.2 with the PPTable limits,
      offered features (fan-curve rule), the FeatureCtrlMask commit rule, the boot-copy comparison, resume. Vega 20's OD8 check is N6.
- [x] W5. APU clock-limit messages (15.3.2) per back end (`set_apu_clock_limits`).
- [x] W6. Kaveri/Kabini/Mullins legacy DPM (15.3.3, layouts SouthernSeaIslands.Smc.md 4, rules SouthernSeaIslands.Dpm.md 3 and 6)
      (`AmdFwKvDpm.hpp/.cpp`, AmdFwKvDpmTest): IntegratedSystemInfo values (revision 8, HTC defaults and check, NB DPM and DFS bypass
      flags, strictly increasing SCLK map, compacted 2-bit to 7-bit VID map) with every single-bit flip; VID conversions with and
      without the VDDC-on-SCLK table; graphics levels (big-endian SMU7_Fusion_GraphicsLevel, AT 30, throttle, bypass codes, boot
      level, high-voltage stop), UVD/VCE/SAMU/ACP levels (dividers, bypass, counts, intervals), the enable sequence (voting, activity
      monitor, table bytes, ULV, GLOBAL_PWRMGT_EN, DPM_Enable, DIDT through the hook, CAC, ACP level forgotten, DisableBAPM, FPS cap);
      the state change (BAPM by source, floor 10000, stable P-state 75 % snapped down, VCE floor, valid range with the closer-side
      rule, DFS bypass write, deep-sleep dividers, NB settings and NB_DPM_CONFIG_1 per chip, watermark, the Kabini/Mullins force /
      upload / mask order and the Kaveri freeze / upload / unfreeze / mask order, VCE start/stop, Kaveri ACP boot level once,
      LowSclkInterruptT, NB DPM on for Kaveri and Mullins); forced levels per chip; UVD/VCE/SAMU/ACP gating in both orders with
      the stable-state and no-UVD-DPM masks (ACP a no-op on Kabini/Mullins, a failed message keeps the old state); thermal range
      and interrupt bits; the disable sequence (best effort, first failure returned); SCLK level, voltage and temperature read-backs;
      four threads on one instance.
- [x] W7. CTF temperature (SOC15 THM and SMU 7 through the SMC), VDDGFX from SVI telemetry, fan PWM/RPM set (static modes) and
      read-back, the FAN_CONTROL toggle and mode selection with the 0 RPM rule before Sienna Cichlid (`AmdFwFan`); the metrics readers
      (`AmdFwSmuMetrics.hpp/.cpp`, AmdFwSmuMetricsTest): the metrics layout of every back end chosen by MP1, firmware and interface
      version (Navi 1x legacy/new, Sienna Cichlid class V1/V2/V3, Van Gogh legacy/new, 13.0.6 V0/V1/V2, 13.0.12 V2/static), edge,
      hotspot, memory, VR GFX/SOC/MEM temperatures in millidegrees (degrees, hundredths on the APUs, Q10 on 13.0.6/13.0.12/15.0.8, the
      15.0.8 HBM maximum over the fully active UMC stacks), fan RPM and PWM (percent to 0-255 on 13.0.0/13.0.7/14.0.2); `AmdFwFan` takes
      RPM and PWM from the metrics where the PMFW reports them (Sienna Cichlid class and later, Navi 1x / Arcturus in automatic mode).
      The layouts named by firmware version (13.0.6 MetricsTableV0/V1/V2, 13.0.12 static, 15.0.8, Van Gogh legacy) are generated into
      `kNamedLayouts`. 15.0.0 has no metrics layout in the companions (Open gaps).
- [x] W8. GFXOFF (15.6) and thermal limits (15.7): GFXOFF by message per MP1 version (`set_gfxoff`), Raven's in N6; interrupt
      thresholds and the 50 ms software-shutdown check in `AmdFwThermal`; the PPTable thermal range (edge, hotspot, memory) of every
      back end the companions lay out: `pptable_thermal_limits` (13.0.0, 13.0.7, 14.0.2, Sienna Cichlid class by TEMP_e; Navi 1x,
      Arcturus, Aldebaran by name) and `powerplay_thermal_limits` (Vega 10/12/20).
- [x] W9. BACO / BAMACO / ArmD3 (15.8): entry plan per MP1, exit with BIOS scratch clear and the MP1 11 exit poll, Arcturus 0xA7, ArmD3
      and its exit. `AmdFwSmuPower`.
- [x] W10. Resets (15.9: BACO reset, mode 1 by message or debug mailbox with the RAS bit gates and waits, mode 2 on 13.0.6/13.0.12, MP1
      notices) and suspend/resume decisions (15.10, `suspend_plan`).

### Tables (section 6.8 and the table companions)

- [x] T1. Table sizes, structures and fields per swsmu interface generated from the table companions (`AmdFwSmuTableLayouts.hpp` by
      `generate_tables.py`), checked against every transfer (`check_table_transfer`); fields reached by dotted path with up to three
      indices (`swsmu_table_field`) and read/written with sign, range and bit-field rules (`read_field`/`write_field`).

### Upper interface

- [x] U1. Library unit: no registration; the family units offer `probe()` / `graphics_device()` and use this unit underneath (decided
      from the contract, section 2.2: FirmwarePspSmu has no PCI function of its own).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1.2, 1.3, 5.1, 5.2, 7.1, 8.1, 16 (names) | `AmdFwIdentify.hpp/.cpp` | AmdFwIdentifyTest | complete |
| Enums, SwsmuMaps, SmuMessages companions | `AmdFwEnums.hpp`, `AmdFwSwsmuMaps.hpp`, `AmdFwSmuMessages.hpp` (generated by `generate_tables.py`) | AmdFwIdentifyTest, AmdFwSmuTest | complete; unresolved numbers in the companion: see gaps |
| 8.2-8.5, 8.8 (containers and headers) | `AmdFwHeader.hpp/.cpp` | AmdFwHeaderTest (with truncation and bit-flip runs) | complete except F5b (gap) |
| 4 (device services), SMN index pair | `AmdFwDevice.hpp` | all | interface; implemented by AmdgpuCore (R1) |
| 5.2 flags, 6.5-6.8 mailboxes and transfers | `AmdFwSmu.hpp/.cpp` | AmdFwSmuTest | complete against the register model |
| 6.2-6.4, 7.2 command builders; 8.9 TA commands; 8.12 services; mode-1; 14.3 | `AmdFwPsp.hpp/.cpp` | AmdFwPspTest, AmdFwPspServicesTest | complete against the PSP model |
| 5.1, 5.3-5.6 register tables | `AmdFwMp15Registers.hpp`, `AmdFwRegisters.hpp` (generated by `generate_tables.py`) | all | complete |
| 6.9, 7.4, 15.3.3 (SMC, SMU 7 start, Kaveri access) | `AmdFwSmc.hpp/.cpp` | AmdFwSmcTest (with `tests/FakeAmdFwSmc.hpp`) | done against the SMC model |
| 15.3.3 Kaveri/Kabini/Mullins legacy DPM | `AmdFwKvDpm.hpp/.cpp` | AmdFwKvDpmTest (with `tests/FakeAmdFwSmc.hpp`, bit flips of the platform values, threads) | complete against the SMC model |
| 7.5, 8.6.2 (SMU 8) | `AmdFwSmu8.hpp/.cpp` | AmdFwSmu8Test | done against the register model |
| 8.6.1, 8.7 (firmware buffer, jump tables, autoload TOC) | `AmdFwAutoload.hpp/.cpp` | AmdFwAutoloadTest (with truncation and bit-flip runs) | complete |
| 5.5, 14.1-14.2, 15.4-15.5 (thermal, MP1 interrupt) | `AmdFwThermal.hpp/.cpp` | AmdFwThermalTest | done (Q1: gap) |
| 7.3 step 9, 15.1-15.3.2, 15.6 (features, DPM, workloads, APU limits, GFXOFF) | `AmdFwSmuControl.hpp/.cpp` | AmdFwSmuControlTest | complete against the PMFW model |
| 15.8-15.10 (BACO, resets, suspend) | `AmdFwSmuPower.hpp/.cpp` | AmdFwSmuPowerTest | done against the PMFW model |
| 7.2 load order, suspend, resume | `AmdFwPspLoad.hpp/.cpp` | AmdFwPspLoadTest (with `tests/FakeAmdFwPsp.hpp`) | done against the PSP model |
| 8.11 memory training | `AmdFwMemTraining.hpp/.cpp`, `AmdFwPsp::memory_training_command` | AmdFwMemTrainingTest (PSP and BIST model, every failure path) | complete against the model; area place and P2C header from the caller |
| 8.12 runtime database | `AmdFwRuntimeDb.hpp/.cpp` | AmdFwRuntimeDbTest (truncation, bit flips) | complete |
| 7.3, 14.2 swsmu bring-up, resume, MP1 events | `AmdFwSmuStart.hpp/.cpp` | AmdFwSmuStartTest | done against the PMFW model |
| 15.5 fan modes, metrics-based fan read-back | `AmdFwFan.hpp/.cpp` | AmdFwFanTest | complete |
| 15.4-15.5 metrics temperatures and fan (W7) | `AmdFwSmuMetrics.hpp/.cpp` | AmdFwSmuMetricsTest (every layout's offsets, truncation, bit flips) | complete (15.0.0: gap) |
| 8.9 RAS, XGMI, RAP, secure-display TAs | `AmdFwTrustedApps.hpp/.cpp` | AmdFwTrustedAppsTest (TA model on `tests/FakeAmdFwPsp.hpp`, threads) | complete against the PSP model |
| 15.3.1 custom profile and table overdrive, 15.7 PPTable limits | `AmdFwSmuOverdrive.hpp/.cpp` | AmdFwSmuOverdriveTest | complete |
| 5.6, 8.7 GC 9 direct CP/RLC load | `AmdFwGc9Load.hpp/.cpp` | AmdFwGc9LoadTest (with truncation and bit-flip runs) | complete |
| 7.6 powerplay managers (Vega 10/12/20, Raven) | `AmdFwPowerplay.hpp/.cpp`; tables in `AmdFwSmuTableLayouts.hpp` (`kPowerplayTables`) | AmdFwPowerplayTest | complete |
| 6.8, table companions | `AmdFwSmuTables.hpp/.cpp`, `AmdFwSmuTableLayouts.hpp` (generated) | AmdFwSmuTablesTest (truncation, bounds) | done |
| the PMFW model | `tests/FakeAmdFwSmu.hpp` | AmdFwSmuControlTest, AmdFwSmuPowerTest, AmdFwFanTest, AmdFwSmuTablesTest | - |
| the PSP model | `tests/FakeAmdFwPsp.hpp` | AmdFwPspTest | - |
| the GPU fake (registers, SMN, memory) | `tests/FakeAmdFwGpu.hpp` | all | - |

Existing code (the "Reuses" column of the contract): `AMD/Soc21/AmdPsp13` drives the PSP ring of the SOC21 APUs over `IVcnRegisters`,
`AmdCarveOut` and `IClock`; `AMD/AmdSmu7Ucode`, `AMD/AmdGfx8Firmware`, `VideoCodec/AMD/AmdSmu7` and `AmdVcnFirmware` do the SMU 7 TOC
load and the VCN/GFX8 headers for the existing Polaris/Strix drivers. Gap list against them: AmdPsp13 has no bootloader stages, no
variant other than 13.0.x/14.0.x APU, no SR-IOV, TA or TMR sizing from LOAD_TOC beyond the APU case, a fixed 16-bit status check; it is
built on interfaces (`IVcnRegisters`, `AmdCarveOut`) that the unit contract does not use. The unit therefore implements the protocols on
`IRegisterSpace` / `ITimeSource` / `IAmdFwDevice` and does not include those files; moving the existing drivers onto the unit is family
work (wave 2: VolcanicIslandsPolaris, Navi3x), not a change to the existing files.

## Never run on hardware

Nothing has been tried on an AMD GPU. The x86-64 QEMU machine has no AMD GPU model. The kernel reaches the unit only through the family
units that include it (none yet).

## Open gaps

| Gap | Cause |
|---|---|
| Checklist items marked `[gap]` | F5b (RLC v2.x / SDMA extension offsets not in the document), Q1 rest (MP1 interrupt registers of other versions); each has its row below |
| MP1 15.0.0 metrics | the table companion lists no SMU_METRICS table for 15.0.0 (its PMFW keeps two-sample accumulators in an IOD `MetricsTable_t` not laid out there): `select_metrics_layout` returns `None` and every metrics reading of 15.0.0 is NotSupported |
| Facts of pass 7 taken from the reference driver (read only, not copied) | Metrics (W7): (a) layout thresholds: Navi 11.0.9 firmware above 0x00341C00, 11.0.5 above 0x00351F00, 11.0.0 above 0x002A3B00 use the new Navi layout (Navi 12 layout for 11.0.9), else the legacy one; Sienna Cichlid 11.0.7 V3 from 0x3A4900, V2 from 0x3A4300; 11.0.11 V2 from 0x412D00; 11.0.12 V2 from 0x3B2300; 11.0.13 V2 from 0x491100; Van Gogh interface below 3 is the legacy layout; 13.0.6 APU with firmware up to 0x4556900 is V1, else V0, V2 on 13.0.12 before 0x00561E00, the static layout after; (b) temperatures are reported in millidegrees (1000 per degree), the APU fields in hundredths, 13.0.6/13.0.12/15.0.8 fields in Q10; (c) 13.0.0/13.0.7/14.0.2 report PWM in percent (scaled to 255, saturated); (d) Sienna Cichlid class and later read the RPM from the metrics, Navi 1x / Arcturus only in automatic mode; (e) the 15.0.8 HBM temperature is the maximum over the stacks whose four UMC bits are all active. TAs (N2): (f) RAS shared memory: cmd_id +0, resp_id +4, ras_status +8, if_version +12, input union +16 (1 KiB), output union +1040; init flags poison +0, dGPU +1, xcc mask (16 bits) +2, channel_dis_num +4, NPS mode +5, active UMC mask low +8, VRAM type +12, UMC mask high +16; enable/disable block +0, error type +4; injection block +0, type +4, sub-block +8, address +16, value +24, instance mask (mask << 12) & 0xFFFFF000 in the sub-block; address query type +0, MCA {address +8, channel +16, UMC +20, node +24, socket +28}, PA {address +32, bank +40, channel index +44}, the same in the output, output flags bytes +0..+2 (init success, injection switch disabled, register access failed); host interface version 0; an injection switch that is off turns the status into RAS_NOT_AVAILABLE; after a RAS fatal interrupt the status checks are skipped; the GECC rule (Get, default 0xFF when it fails; enable when ECC is the default or forced and UMC RAS exists, unless on; left on when on and not the default; disable otherwise unless off); (g) XGMI shared memory: cmd_id +0, resp_id +4, status +8, extended-record flag +12, capability flags +13 (bit 0 extended peer links), input union +16, output union +1048; node info 16 bytes (id +0, hops +8, sharing +9, SDMA engine +12), topology count +0 and nodes from +8, 64 nodes, 8 ports; peer link records 16 bytes (id +0, links +8), extended ones 32 bytes with {dst, src} port pairs from +9; the link query takes the node ids in the output union; peer links on MP0 13.0.2 with TA 0x2000000B or later and on 13.0.6 and later; reflection on 13.0.6/13.0.14, SR-IOV, or extended data on 13.0.2 without a CPU link; under SR-IOV the extended-link capability is the host's; SET_TOPOLOGY forces sharing on; (h) RAP shared memory: cmd_id +0, validation method +4 (method A = 1), resp_id +8, status +12, input +16, output +24 (last subsection, total, valid, last address, value, expected); success is status 1; (i) secure display: cmd_id +0, status +4 (pre-filled GENERIC_FAILURE), input +16 (PHY +0, ROI index +4 on v2), output +32 (query answer 0xAB, I2C buffer 15 or 16 bytes); 4 PHYs; (j) a non-zero PSP status on a TA command is only a warning on bare metal (some PSP firmware never writes 0): the TA's own status decides |
| Decisions of pass 7 | (a) the APU metrics temperatures keep their hundredths (value x 10 millidegrees) instead of dropping them; (b) 15.0.8 with no fully active HBM stack reports NotSupported instead of 0; (c) a RAS set-up the TA answers with a non-zero status is unloaded again; (d) an XGMI command whose TA status is non-zero fails with CommandFailed (the reference ignores that status); (e) an XGMI TA answer of more than 64 nodes is refused; (f) the secure-display QUERY_TA also checks the 0xAB answer (document 8.9); a secure-display load with any non-zero PSP status is unloaded and not used; (g) the hive reflection is an interface (`IXgmiHive`) implemented by the family unit, which owns the topologies of all devices of a hive; the TA needs `node_id()` first |
| Kaveri DPM inputs owned by other units | the IntegratedSystemInfo bytes and the power-play dependency tables are parsed by the AtomBios unit and handed over as `KvSystemInfoValues` / `KvTables`; the engine-PLL post divider (COMPUTE_ENGINE_PLL_PARAM), the DIDT space inside RLC safe mode and the VCE clock gating come through `IKvDpmHooks` (GC 7 family / AtomBios / VideoCodecs) |
| Decisions of pass 6 (Kaveri DPM) | (a) the 2-bit to 7-bit VID map: each listed index takes its entry's 7-bit VID, then the indices with a non-zero VID are kept in index order (the document says only "compacted"); an index above 3 or a VID above 0xFF is refused; (b) the stable P-state floor is the dependency entry actually found at or below 75 % of the AC maximum (SouthernSeaIslands.Dpm.md section 7 notes that the old driver ends up at entry 0; not copied); (c) an empty enabled mask forces level 0 (the old driver would force level 8); (d) the 49 + degrees thermal fields saturate at 255 instead of wrapping; (e) the high-voltage cap of the state change caps clocks at the highest level that passed the limit; (f) a dependency table with more than 8 entries is refused instead of written past the 8 level slots; (g) "NB PS3 disabled on battery" counts as force-high on Kaveri whenever the capability is set, as SouthernSeaIslands.Dpm.md 6.6 states; (h) the disable sequence runs every step and returns the first failure |
| Decisions of pass 5 | (a) Vega 20 OD8: a field of the firmware's overdrive table outside its capability range is clamped into it before the upload and reported (`od_clamped`), the document says only "check"; (b) Vega 20 maximum sustainable DISPCLK, PHYCLK and PIXCLK start from the boot DCEF clock; (c) the Raven GFXOFF poll is bounded by the powerplay count of 6.1 (1 000 000 polls of 1 us), the document gives no bound; (d) the Vega 10 enable steps the document names without a message (AVFS and ACG enable, thermal protection, VR hot, deep-sleep master switch, LED display, ACDC, DIDT, power containment, power-control level, ULV) are carried by the feature mask of `EnableSmuFeatures` the family unit passes; building the SMC table from the VBIOS is the Vega family unit's; (e) Vega 12's PCIe override uses the Vega 20 ranges (Gen1..Gen4, x1..x16) of 7.6 step 6; (f) the Sienna Cichlid class power-play table is run-time sized; its fields are looked up through `PPTable_t` (Beige Goby's `PPTable_beige_goby_t` agrees up to TemperatureLimit, the only field read through it); (g) the classic (Navi 1x / Sienna) overdrive limits come from the caller (the VBIOS overdrive settings), since 15.3.1's "PPTable OD limits" of those chips are not in the table companions; (h) FeatureMask overdrive features without a clearing rule in 15.3.1 (TEMPERATURE, 14.0.2 FCLK, GFX/SOC VMAX, TDC, full control, EDC) keep their bit once set; (i) the GC 9 RLC safe-mode wait is bounded by the caller's poll count (default 100 000 polls of 1 us, the usec_timeout of 6.1); (j) the MEC instruction-cache image is placed in VRAM or GTT, the document gives only the 4 KiB alignment |
| Facts of pass 4 taken from the reference driver (read only, not copied) | (a) FB_FW_RESERV_ADDR response: address high at +64, low at +68, size at +72 of the response frame; PSP_ERR_UNKNOWN_COMMAND 0x100 means nothing reserved; the query is not made under SR-IOV. (b) Runtime database directory: entries start at +8 (2 bytes of alignment after the count); entry offsets count from the database start; the database sits at the end of the VRAM size. (c) MP1 15 `SetDriverDramAddr` / `SetToolsDramAddr` carry the low half in ARG0 and the high half in ARG1. (d) A TA load answered with a non-zero status keeps its session id. (e) The v3.1 SMU reload check reads SMN 0x3010028 bit 0 |
| Decisions of pass 4 | (a) a refused LOAD_TOC keeps the default TMR size (warning); (b) a TOC size of 0 fails the load; (c) a P2S timeout fails the load (mainline ignores the result); (d) SDMA 1..7 are skipped on the chips 7.2 names (mainline skips only 1..3, only with autoload); (e) the reservation query is skipped under SR-IOV; (f) the swsmu bring-up skips the power-play upload, the allowed mask and all-features on back ends whose map has no such table/message (the APUs), instead of failing |
| Facts of pass 3 taken from the reference driver (read only, not copied) | (a) 13.0.6-class UCLK/FCLK maximum goes through the common SetSoftMaxByFreq; (b) the 14.0.2 deep-sleep feature list toggled with the compute profile; (c) MP1 14/15 BACO follows MP1 13 (argument 0 / 2); (d) MP1 13 soft range sends the maximum before the minimum |
| Power-limit encoding on MP1 12 and 15 | not in the document: `set_power_limit` returns NotSupported there |
| `WifiBandEntryTable_t` (WIFIBAND on 13.0.0 / 13.0.7) | the companion lists the table but not the structure: generated as Undocumented, so the driver-table plan needs a run-time size and transfers of it are not size-checked |
| `DRIVER_IF_VERSION` of Arcturus, Navi 1x, 14.0.x, 15.0.0, 15.0.8 | not given by the companions: `check_driver_if_version` returns Unknown for them |
| BIOS_SCRATCH_0 location for the BACO exit clear | from the caller (AtomBios document 5.1), passed to `AmdFwSmuPower` |
| Van Gogh RLC notify and RLC stop around BACO / suspend | GC work of the family unit |
| Decisions of pass 3 | (a) MP1 13.0.12 shares the 13.0.6 table list and interface; (b) the generated layout header is 265 KB of constant data, kept in one translation unit (`AmdFwSmuTables.cpp`) |
| Facts the document leaves open, taken from the reference driver (read only, not copied) | (a) MP0 15.0.3: PCRU0 C2PMSG_35 == 0xAAAA is only the "sOS already running" check; the sOS start still waits for C2PMSG_81 to change. (b) v11 sOS unload is a wait on C2PMSG_81 (no command), used on S3/S4 of a dGPU. (c) BOOT_CFG body = {timestamp, sub-command, config, config_valid}; its response at +64 of the response frame. (d) SMC byte strings are packed MSB first, and a partial tail keeps the low bytes of the SMC word; the upload writes the image dwords as stored (little-endian load). (e) SMU 8 `InitJobs` and the clock-table transfer messages carry no argument. (f) The SMU 7 protected-mode start sends the Test message with 0x20000 and judges the start only by SMU_STATUS |
| SPI ROM update | the image size limit (the reference's VBIOS maximum) is not in the document: the caller's buffer is sent as is |
| Memory training (P1): what the document leaves open | 8.11 places the training data area only "near the top of VRAM" and does not lay out the PSP-to-host header (where the cache signature 0x54534942 and the cache-match data sit): the family unit, which reserves the area, passes its VRAM offset (1 MiB aligned) and the three validity answers (`TrainingCacheState`). Decisions: (a) "implies" in the rules adds the operation and keeps the others (so SHORT + LONG yields LONG, SAVE and RESTORE; RESTORE is ignored with LONG); (b) the 0x1000 bytes at area + 0x8000 are both the data RESTORE writes and SAVE reads; (c) the ready wait before the command and the completion wait share the 3 s; the completion is polled every 1 ms; (d) the BIST save buffer is a 32 MiB GTT buffer from `IAmdFwDevice::allocate`, given back on every path. Never run on a GDDR6 board |
| SMU 7 below-range CTF reading | 15.4 says "bit 9 of the field" means below range; the generated CTF_TEMP field is 9 bits wide (17:9), so that bit never shows (the reference driver has the same unreachable test). Kept as the document states it |
| Decisions of pass 2 | (a) the SPL-to-KDB fallback is taken when the SPL stage times out; (b) a software CTF check with no hotspot reading powers off rather than dropping the event; (c) VDDGFX below 0 mV (VID above 248) reads 0; (d) the fan-abnormal threshold offset is the caller's (14.2 names no value); (e) MP1 15.0.5 and 15.0.9 use the 15.0.0 interrupt registers, MP1 15.0.3 its own companion namespace |
| MP1 software-interrupt registers other than MP1 13.0.0 and 15.0.x | not in the document; `AmdFwMp1Interrupt` returns NotSupported for them |
| swsmu table numbers `PMSTATUSLOG`, `SMU_METRICS`, `I2C_COMMANDS` of 13.0.6 and 15.0.8, and the power-source numbers of Sienna Cichlid | the SwsmuMaps companion prints `?` (macro not resolved); generated as `kUnknown` and refused by the mailbox helpers. The table companions give `TABLE_*` numbers per interface header; to be cross-checked and the companion fixed (not the unit's file) |
| RLC v2.0 and SDMA v1.x-v3.0 header extension fields | section 8.3 names them ("jump table, save/restore and register-list sizes and offsets") without offsets; the parser checks only the common header for these and returns the payload. Family documents may lay them out |
| SPL stage on MP0 13.0.0 / 13.0.7 | the document's own hardware test (19): the unit sends the SPL image (the document's recommendation); whether the PSP accepts it, and the KDB fallback, need the hardware |
| Decisions where the document is silent | (a) a Polaris soft-key image is used only when no kicker image applies; (b) MP0 12.0.1 names `renoir_*` for the Renoir chip and `green_sardine_*` otherwise; (c) the MP1 14.0.2/14.0.3 debug mailbox is taken to be in segment 1, like the message mailbox; (d) the fence poll sleeps 150 us, the low end of 150-300 us; (e) a swsmu message the VF may not send returns `Dropped` (mainline reports success), so the caller sees it was not sent |
| loongarch64 compile "warnings" | the check counts the toolchain's own `triple-implied ABI conflicts` notice (two per source file); there are no warnings from the unit's code |
| PSP and SMU models | written from the same document as the driver: they prove agreement with the document, not with silicon |

## Integration requests

### R1: AmdgpuCore implements `hardware::amd_fw::IAmdFwDevice`
- File: `src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/` (the AmdgpuCore unit), interface in
  `src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp`
- Change: an adapter class in AmdgpuCore deriving from `IAmdFwDevice`: `registers()` returns its register-BAR space; `segment_base(ip,
  instance, segment)` from IP discovery (fixed tables on Vega 10/20); `smn_read32/smn_write32` through the PCIE index pair of
  AmdgpuCore section 6.2 under its lock; `hdp_flush/hdp_invalidate` as AmdgpuCore 6.9; `allocate(bytes, alignment, placement, &buffer)`
  returning a CPU view, the GPU address (GART or VRAM aperture, VMID 0) and for VRAM the physical offset; `release(buffer)`.
- Why: the unit must reach MMIO, SMN, HDP and GPU memory without owning the device.
- Without it: the unit compiles and its tests pass against `tests/FakeAmdFwGpu.hpp`; no family unit can use it on hardware.

### R2: AmdgpuCore (or the family unit) implements `hardware::amd_fw::IAmdFwVramAccess`
- File: `src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/` (the AmdgpuCore unit), interface in
  `src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwMemTraining.hpp`
- Change: an adapter deriving from `IAmdFwVramAccess`: `read_vram(offset, out)` / `write_vram(offset, in)` copy between a CPU view and
  VRAM at that physical offset through the visible VRAM aperture (BAR0), returning false for a range outside visible VRAM; then the
  family unit's `IPspLoadHooks::train_memory` builds `AmdFwMemoryTraining(psp, device, vram)` and calls `run()` with the reserved
  training area offset, `memory_training_operations()` of its request, and its 0x1000-byte cache.
- Why: memory training (8.11) saves and restores the lowest 32 MiB of VRAM and copies the training data area, neither of which is a
  buffer the unit allocated.
- Without it: no memory training on a GDDR6 dGPU (the load runs without step 1); AmdFwMemTrainingTest covers the unit's side with a
  VRAM model.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu --test AmdFwSmuTest
```

Tests: the 23 tests listed at the top, each with its sources in `Driver.unit`. Those built with `tests/KernelStubs.cpp` have no
threads; AmdFwSmuTest, AmdFwPspTest, AmdFwSmcTest, AmdFwKvDpmTest and AmdFwTrustedAppsTest (`tests/HostThreads.cpp`) each have a test of
four threads at once, and were also built with `g++ -std=c++20 -O1 -g -fsanitize=thread -I src -I tests` and the sources of their
`test:` line into `build/hosttmp/AmdFw/tsan/` and run there (no reports; the check script itself runs only ASan and UBSan).

On hardware, look first at the `PspStatus` / `SmuStatus` the calls return (`psp_status_name`, `smu_status_name`), and for a ring command
at `PspResponse::status`.
