# AMD GPU firmware, PSP and SMU

The firmware side of every amdgpu-era AMD GPU: how the microcode files are named and laid out, how they reach the engines (by
the driver, by the SMC, by the RLC or by the Platform Security Processor), the mailbox and ring protocols of the PSP (MP0) and of
the power-management firmware (SMC/SMU, MP1), and the power, thermal, fan, gating and reset services that the SMU offers.

Companion files:

- [FirmwarePspSmu.FirmwareFiles.md](FirmwarePspSmu.FirmwareFiles.md): every firmware file name the Linux driver requests, per
  source file and chip.
- [FirmwarePspSmu.SmuMessages.md](FirmwarePspSmu.SmuMessages.md): the SMU message numbers of every generation (SMU 7 to 15).
- [FirmwarePspSmu.SwsmuMaps.md](FirmwarePspSmu.SwsmuMaps.md): per-chip maps of the swsmu generations (message, clock, feature,
  table, power-source and workload numbers).
- [FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md): PSP command and firmware-type numbers, bootloader commands, container
  descriptor types, driver microcode IDs, RLC autoload IDs and trusted-application interfaces.
- SMU table layouts (power-play, metrics, overdrive, activity-monitor, watermark, DPM-clock, I2C, ECC tables and the SMC RAM
  tables of SMU 7/8), with every offset and size taken from the compiler, and the per-interface constants:
  [FirmwarePspSmu.TablesSmu7.md](FirmwarePspSmu.TablesSmu7.md) (Topaz, Tonga, Fiji, Polaris, VegaM, Carrizo/Stoney),
  [FirmwarePspSmu.TablesSmu9to12.md](FirmwarePspSmu.TablesSmu9to12.md) (Vega 10/12/20, Raven, Navi 1x/2x, Arcturus, Van Gogh,
  Cyan Skillfish, Renoir), [FirmwarePspSmu.TablesSmu13.md](FirmwarePspSmu.TablesSmu13.md) and
  [FirmwarePspSmu.TablesSmu14Smu15.md](FirmwarePspSmu.TablesSmu14Smu15.md).
- [FirmwarePspSmu.Mp15Registers.md](FirmwarePspSmu.Mp15Registers.md): every MP0 (MPASP) and MP1 register of MP 15.0.0, 15.0.3 and
  15.0.8 with segment, offset and fields.

Related documents: [AmdgpuCore.md](AmdgpuCore.md) (device bring-up, IP discovery, register access, reset selection),
[AtomBios.md](AtomBios.md) (the VBIOS power-play table and boot values), the family documents
[SouthernSeaIslands.md](SouthernSeaIslands.md) (SI/CI SMC and its tables in
[SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md)), [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md), [Vega.md](Vega.md),
[Navi1x.md](Navi1x.md), [Navi2x.md](Navi2x.md), [Navi3x.md](Navi3x.md), [Navi4x.md](Navi4x.md) (per-chip CP, RLC, IMU, SDMA and
MES load details and gating registers), [DisplayCore.md](DisplayCore.md) (DMCU/DMCUB), [VideoCodecs.md](VideoCodecs.md)
(UVD/VCE/VCN/JPEG firmware), [GcnShaderIsa.md](GcnShaderIsa.md), and for the pre-amdgpu chips [R300.md](R300.md),
[R600R700.md](R600R700.md), [EvergreenNorthernIslands.md](EvergreenNorthernIslands.md) and [RadeonKmsCore.md](RadeonKmsCore.md).

All multi-byte values in firmware files and in the PSP and SMU shared-memory structures are little-endian, except the SMU7/SI/CI
SMC RAM, which is big-endian (section 6.9).

---

## 1. Scope and identification

### 1.1 Firmware architectures

| Generation | Chips | Power firmware | Who loads CP/RLC/SDMA microcode | Linux power code |
|---|---|---|---|---|
| SI (GFX6) | Tahiti, Pitcairn, Verde, Oland, Hainan | SMC (SMU 6), driver uploads it | driver, through registers | `pm/legacy-dpm/si_*` |
| CI (GFX7) | Bonaire, Hawaii (dGPU) | SMC (SMU 7.0), driver uploads it | driver, through registers | `pm/powerplay` (ci_smumgr) |
| CI APU | Kaveri, Kabini, Mullins | SMU in the APU (started by the BIOS) | driver | `pm/legacy-dpm/kv_*` |
| VI dGPU (GFX8) | Topaz (Iceland), Tonga, Fiji, Polaris 10/11/12, VegaM | SMC (SMU 7.1), driver uploads it | the SMC, from a table of contents | `pm/powerplay` (smu7) |
| VI APU | Carrizo, Stoney | SMU 8 (started by the BIOS) | the SMU, from a job list | `pm/powerplay` (smu8) |
| GFX9 dGPU | Vega 10, Vega 12, Vega 20 | SMU 9 / 11.0.2 on MP1 | the PSP (MP0 9.0.0, 11.0.2) | `pm/powerplay` (vega1x/vega20) |
| GFX9 APU | Raven, Raven2, Picasso, Renoir, Green Sardine | SMU 10 / 12 | the PSP (MP0 10.0.x, 11.0.3, 12.0.1) | Raven: powerplay (smu10); Renoir: swsmu |
| GFX9 compute | Arcturus (MI100), Aldebaran (MI200), MI300 class | SMU 11.0.2, 13.0.2, 13.0.6/12/14 | the PSP | `pm/swsmu` |
| GFX10, GFX10.3 | Navi 1x, Navi 2x, Van Gogh, Yellow Carp, Cyan Skillfish | SMU 11.x, 13.0.1/3/8 | the PSP (direct or RLC backdoor are debug options) | `pm/swsmu` |
| GFX11, GFX11.5 | Navi 3x and the GC 11 APUs | SMU 13.0.0/4/5/7/10/11, 14.0.0/1/4/5 | the PSP; RLC backdoor autoload through the IMU optional | `pm/swsmu` |
| GFX12 and later | Navi 4x (MP1 14.0.2/3), newest APUs and MI350 class (MP1 15.x) | SMU 14.0.2/3, 15.0.0/5/8/9 | the PSP | `pm/swsmu` |

The PSP (Platform Security Processor, an ARM core in the MP0 block; called MPASP on MP0 14/15) appears with Vega 10. Before it,
the SMC (an AMD-proprietary microcontroller) is the root of firmware loading on VI. From Vega 10 on, the PSP verifies and loads
every signed image, including the SMU firmware; the SMU (MP1) is then only a message-driven power manager.

### 1.2 Identifying the versions

On chips with an IP discovery table (Navi 1x and later, Arcturus and later APUs) the MP0, MP1, GC, SDMA and THM versions come from
that table (see [AmdgpuCore.md](AmdgpuCore.md)); the firmware file names and the protocol variants below are selected by these
version numbers. On Vega 10/12/20 and Raven the versions are fixed by the chip type: MP0 9.0.0 (Vega 10, Vega 12), 11.0.2 (Vega 20),
10.0.0/10.0.1 (Raven family); MP1 9.0.0 (Vega 10/12), 11.0.2 (Vega 20), 10.0.0/10.0.1 (Raven).

Legacy file prefixes used for these MP0 versions (anything not listed uses the numeric form `psp_<maj>_<min>_<rev>`):

| MP0 version | Prefix | MP1 version | Prefix |
|---|---|---|---|
| 9.0.0 | `vega10`, `vega12` | 11.0.0 | `navi10_smc` |
| 10.0.0, 10.0.1 | `raven`, `raven2`, `picasso` | 11.0.5 | `navi14_smc` |
| 11.0.0 | `navi10` | 11.0.9 | `navi12_smc` |
| 11.0.2 | `vega20` | 11.0.7 | `sienna_cichlid_smc` |
| 11.0.3 | `renoir` | 11.0.11 | `navy_flounder_smc` |
| 11.0.4 | `arcturus` | 11.0.12 | `dimgrey_cavefish_smc` |
| 11.0.5 | `navi14` | 11.0.13 | `beige_goby_smc` |
| 11.0.7 | `sienna_cichlid` | 11.0.2 (Arcturus only) | `arcturus_smc` |
| 11.0.9 | `navi12` | 13.0.2 | `aldebaran_smc` |
| 11.0.11 | `navy_flounder` | other | `smu_<maj>_<min>_<rev>` |
| 11.0.12 | `dimgrey_cavefish` | | |
| 11.0.13 | `beige_goby` | | |
| 11.5.0, 11.5.2 | `vangogh` | | |
| 12.0.1 | `green_sardine` | | |
| 13.0.1, 13.0.3 | `yellow_carp` | | |
| 13.0.2 | `aldebaran` | | |

The PSP driver variant used per MP0 version, and two flags that change the load order (section 7.2):

| MP0 version | Protocol variant | RLC autoload through PSP | Boot-time TMR |
|---|---|---|---|
| 9.0.0 | v3.1 | no | no |
| 10.0.0, 10.0.1 | v10 | no | no |
| 11.0.2, 11.0.4 | v11 | no | no |
| 11.0.0, 11.0.5, 11.0.7, 11.0.9, 11.0.11, 11.0.12, 11.0.13, 11.5.0, 11.5.2 | v11 | yes | no |
| 11.0.3, 12.0.1 | v12 | no | no |
| 11.0.8 (Cyan Skillfish 2 only) | v11.0.8 | no | no |
| 13.0.2 | v13 | no | no |
| 13.0.6, 13.0.14, 13.0.12, 13.0.15 | v13 | no | yes |
| 13.0.0, 13.0.7, 13.0.10 | v13 | yes | no |
| 13.0.1, 13.0.3, 13.0.5, 13.0.8, 13.0.11, 14.0.0, 14.0.1, 14.0.4 | v13 | yes | no |
| 13.0.4 | v13.0.4 | yes | no |
| 14.0.2, 14.0.3 | v14 | yes | yes |
| 14.0.5 | v14 | yes | no |
| 15.0.0, 15.0.5, 15.0.9 | v15.0.0 | yes | no |
| 15.0.3 | v15.0.3 | yes | yes |
| 15.0.8 | v15.0.8 | yes | yes |

The swsmu back end used per MP1 version (message and table numbers in the companions):

| MP1 version | Back end | Kind |
|---|---|---|
| 11.0.0, 11.0.5, 11.0.9 | navi10 | dGPU |
| 11.0.7, 11.0.11, 11.0.12, 11.0.13 | sienna_cichlid | dGPU |
| 11.0.2 (Arcturus) | arcturus | dGPU |
| 11.0.8 | cyan_skillfish | APU (PCI 0x13DB, 0x13F9, 0x13FA, 0x13FB) |
| 11.5.0, 11.5.2 | vangogh | APU |
| 12.0.0, 12.0.1 | renoir | APU |
| 13.0.1, 13.0.3, 13.0.8 | yellow_carp | APU |
| 13.0.2 | aldebaran | dGPU |
| 13.0.4, 13.0.11 | smu_v13_0_4 | APU |
| 13.0.5 | smu_v13_0_5 | APU |
| 13.0.0, 13.0.10 | smu_v13_0_0 | dGPU |
| 13.0.7 | smu_v13_0_7 | dGPU |
| 13.0.6, 13.0.12, 13.0.14 | smu_v13_0_6 (13.0.12 with its own tables) | dGPU / APU |
| 14.0.0, 14.0.1, 14.0.4, 14.0.5 | smu_v14_0_0 | APU |
| 14.0.2, 14.0.3 | smu_v14_0_2 | dGPU |
| 15.0.0, 15.0.5, 15.0.9 | smu_v15_0_0 | APU |
| 15.0.8 | smu_v15_0_8 | dGPU |

Vega 10, Vega 12, Vega 20 and Raven use the older "powerplay" code with its own SMU managers (section 6.7); the protocol on the
wire is the same mailbox as swsmu.

### 1.3 Firmware variants chosen by PCI ID

- **SMC "kicker" images (CI and VI).** Some board revisions need a different SMC image (`<chip>_k_smc.bin`, or `_k2_smc.bin`):

  | Chip | Kicker condition (device, revision) | File |
  |---|---|---|
  | Bonaire | revision 0x80 or 0x81, or device 0x665F | `bonaire_k_smc.bin` |
  | Hawaii | revision 0x80 | `hawaii_k_smc.bin` |
  | Topaz | 0x6900 rev 0x81/0x83/0xD1/0xD3, 0x6907 rev 0x87 | `topaz_k_smc.bin` |
  | Tonga | 0x6938 or 0x6939 rev 0xF1 | `tonga_k_smc.bin` |
  | Polaris 10 "P20" | 0x67DF rev E3/E4/E5/E7/EF; 0x6FDF rev E7/EF/FF | `polaris10_k_smc.bin` |
  | Polaris 10 "P30" | 0x67DF rev E1/F7 | `polaris10_k2_smc.bin` |
  | Polaris 11 "P21" | 0x67EF rev E0/E5; 0x67FF rev CF/EF/FF | `polaris11_k_smc.bin` |
  | Polaris 11 "P31" | 0x67EF rev E2 | `polaris11_k2_smc.bin` |
  | Polaris 12 "P23" | 0x6987 rev C0/C1/C3/C7; 0x6981 rev 00/01/10 | `polaris12_k_smc.bin` |

  Polaris 10/11 also have a soft-key image `<chip>_smc_sk.bin`, used when the SMC reports that it is not in hard-key mode
  (section 7.4). Fiji, VegaM and the others have no variant. Vega 10 device 0x687F revisions 0xC0/0xC1/0xC3 use
  `vega10_acg_smc.bin`.
- **PSP and SMU kicker images (newer).** Devices 0x744B revision 0x00 and 0x7551 revision 0xC8 load `_sos_kicker`, `_ta_kicker`
  and (for the SMU) `<prefix>_kicker.bin`.
- **PSP 15.0.0 / 15.0.9 signing variants.** `MPASP_SMN_C2PMSG_63` (MP0 segment 0, offset 0x7F) is read once during early init,
  before any firmware is requested: bit 6 set means alternative signing (suffix `_l.bin`), bit 28 set means a pre-production part
  (`_p.bin`). The suffix replaces `.bin` in the name of **every** firmware file the driver requests from then on (PSP, SMU, GFX,
  SDMA, VCN, ...), not only the PSP files. Both bits set is an unknown signing type: every later firmware request then fails. A
  read of 0xFFFFFFFF (register not reachable) only logs a warning and keeps the default names.
- **PSP 15.0.8 revision 0** uses `_toc_1.bin` instead of `_toc.bin`.

---

## 2. Sources

Linux (commit 21eda3ea, 7.4-rc7), `drivers/gpu/drm/amd/`:

- `amdgpu/amdgpu_ucode.c`, `amdgpu_ucode.h`: file naming, container headers, firmware buffer, load-type selection.
- `amdgpu/amdgpu_psp.c`, `amdgpu_psp.h`, `psp_gfx_if.h`, `psp_v3_1.c`, `psp_v10_0.c`, `psp_v11_0.c`, `psp_v11_0_8.c`,
  `psp_v12_0.c`, `psp_v13_0.c`, `psp_v13_0_4.c`, `psp_v14_0.c`, `psp_v15_0.c`, `psp_v15_0_3.c`, `psp_v15_0_8.c`, `ta_ras_if.h`,
  `ta_xgmi_if.h`, `ta_rap_if.h`, `ta_secureDisplay_if.h`.
- `amdgpu/amdgpu_rlc.c`, `amdgpu_rlc.h`, `gfx_v9_0.c` (direct CP/RLC load), `amdgpu_cgs.c` (SMC file choice), `amdgpu.h`.
- `pm/swsmu/smu_cmn.c`, `smu_cmn.h`, `amdgpu_smu.c`, `inc/amdgpu_smu.h`, `inc/smu_types.h`, `inc/smu_v1{1,2,3,4,5}_0.h`,
  `smu11/smu_v11_0.c`, `smu12/smu_v12_0.c`, `smu13/smu_v13_0.c`, `smu13/smu_v13_0_0_ppt.c`, `smu13/smu_v13_0_5_ppt.c`,
  `smu13/smu_v13_0_6_ppt.c`, `smu14/smu_v14_0.c`, `smu14/smu_v14_0_0_ppt.c`, `smu14/smu_v14_0_2_ppt.c`, `smu15/smu_v15_0.c`,
  `smu15/smu_v15_0_0_ppt.c`, `smu15/smu_v15_0_8_ppt.c`, `inc/pmfw_if/*_ppsmc.h`.
- `pm/powerplay/smumgr/smu7_smumgr.c`, `polaris10_smumgr.c`, `smu8_smumgr.c`, `smu9_smumgr.c`, `smu10_smumgr.c`,
  `vega10_smumgr.c`, `vega20_smumgr.c`; `pm/powerplay/hwmgr/smu_helper.c`, `smu7_thermal.c`, `vega10_thermal.c`;
  `pm/powerplay/inc/smu7*.h`, `smu8.h`, `smu_ucode_xfer_cz.h`.
- `include/amd_shared.h`, `include/asic_reg/mp/*` (the MP 15.0.x companion is generated from `mp_15_0_{0,3,8}_offset.h` and
  `_sh_mask.h`), `include/asic_reg/thm/*`, `include/asic_reg/smu/smu_7_1_3_*`, `smu_7_0_0_d.h`, `smu_7_0_0_sh_mask.h`,
  `smu_8_0_d.h`, `include/asic_reg/pwr/pwr_10_0_*`, `include/asic_reg/gc/gc_9_0_*`, `include/*_ip_offset.h`.
- Table layouts: `pm/swsmu/inc/pmfw_if/*_driver_if*.h`, `*_pmfw.h`, `smu_v15_0_0_metrics.h`; `pm/powerplay/inc/smu7{1..5}.h`,
  `smu7{1..5}_discrete.h`, `smu8.h`, `smu8_fusion.h`, `smu9.h`, `smu9_driver_if.h`, `vega12/smu9_driver_if.h`, `smu10.h`,
  `smu10_driver_if.h`, `smu11_driver_if.h`. They were compiled with GCC 14 (x86-64, `-g`) and the layouts read back from the DWARF
  debug information by a script; the `SMU_TABLE_INIT` lists of every `swsmu/*/*_ppt.c` give the buffers.
- Overdrive and workload: the `*_od_edit_dpm_table`, `*_set_default_od_settings`, `*_set_power_profile_mode(_coeff)` functions of
  every `swsmu/*/*_ppt.c`, `smu13/smu_v13_0.c`, `smu14/smu_v14_0.c`, `smu15/smu_v15_0.c`, `smu11/navi10_ppt.h`.
- Powerplay start: `pm/powerplay/smumgr/vega12_smumgr.c`, `vega20_smumgr.c`, `smu9_smumgr.c`, `hwmgr/vega10_hwmgr.c`,
  `vega12_hwmgr.c`, `vega20_hwmgr.c`, `smu10_hwmgr.c`.
- Sea Islands APU DPM: `pm/legacy-dpm/kv_dpm.c`, `kv_dpm.h`, `kv_smc.c`, `ppsmc.h`.

Other sources (not Mesa or Linux):

- linux-firmware (`amdgpu/psp_13_0_*_sos*.bin`, `psp_14_0_*_sos*.bin`, `psp_13_0_4_toc.bin`, `psp_13_0_11_toc.bin`): the PSP
  container headers and descriptor arrays were read with a script (headers only, images not executed) to see which bootloader
  images each chip's published firmware carries (section 7.2).

Mesa does not talk to the PSP or SMU; it only reads firmware versions through the kernel interface (section 17).

---

## 3. Hardware overview

```
              host (driver)                                     VRAM / GTT
                  |  MMIO (BAR5 / BAR2)                    +------------------+
   +--------------+----------------+                       | PSP private 1 MiB|
   |  MP0 = PSP (ARM)              |<-- C2PMSG mailbox --> | ring 4 KiB       |
   |  bootloader -> sOS (TEE)      |    KM (GPCOM) ring -->| cmd buf, fence   |
   |  TAs: ASD, RAS, XGMI, HDCP,.. |                       | TMR (FW images)  |
   +--------------+----------------+                       | firmware buffer  |
          | loads & authenticates                          +------------------+
          v
   +-------------+  +-----+  +-----+  +------+  +-----+  +------+
   | MP1 = SMU   |  | RLC |  | CP  |  | SDMA |  | IMU |  | VCN..|
   | (PMFW)      |  +-----+  +-----+  +------+  +-----+  +------+
   +------+------+
          | mailbox C2PMSG_66/82/90, tables in VRAM
          v
   clocks, voltages, fan (THM), thermal, BACO, resets
```

- **PSP / MP0.** Runs a ROM bootloader, then a chain of signed firmware stages that the driver hands it (key database, system
  driver, SoC driver, ..., secure OS "sOS"). Once the sOS runs, the driver talks to it through a ring in GPU memory (the KM or
  GPCOM ring) and loads every other firmware with "load IP firmware" commands. The sOS also runs trusted applications (TAs) on
  request.
- **SMU / MP1.** Power-management firmware (PMFW). It owns clock and voltage control (DPM), thermal and fan control, power limits,
  BACO and some resets. The driver sends 16-bit messages with 32-bit arguments through MP1 mailbox registers and exchanges larger
  tables through a buffer in VRAM.
- **SMC (SMU 6/7) and SMU 8.** Before the PSP, the SMC runs from its own SRAM, which the driver fills through an indirect index/data
  register pair. On VI the SMC itself copies the CP, RLC and SDMA images into the engines.
- **RLC.** Graphics power and save/restore controller. It must be in "safe mode" while the driver changes clock-gating state
  (section 15.10). With "backdoor autoload" the RLC (with the IMU from GC 11) loads all graphics firmware from one buffer.
- **THM.** Thermal block: temperature sensors, thermal interrupts, fan PWM (FDO) and tachometer. Software normally leaves the fan to
  the SMU and only overrides it.
- **SMUIO.** Hosts the hardware critical-temperature (CTF) interrupt, GPIO and the SVI telemetry registers.

---

## 4. Bus resources

- **MMIO.** All registers below are in the register BAR (see [AmdgpuCore.md](AmdgpuCore.md)). A register is named by (IP, segment
  index, dword offset); its dword address is the segment base plus the offset, its byte address four times that. Segment bases
  come from IP discovery; Vega 10 and Vega 20 have fixed tables with MP0 and MP1 segment 0 at dword 0x16000 and THM segment 0 at
  0x16600 (Vega 10). Example: MP0 `C2PMSG_33` (offset 0x61) is dword 0x16061.
- **SMN.** Some MP1 registers and MP1 SRAM are only reachable through the System Management Network: an SMN byte address written to
  the NBIO PCIE index register and read through the data register (the "PCIE indirect" access of
  [AmdgpuCore.md](AmdgpuCore.md) section 6.2). MP1 public aperture: SMN 0x03B00000. MP1 SRAM: SMN 0x03C00004. MP0 public aperture:
  0x03800000, MP0 SRAM 0x03900000.
- **SMC indirect space (SMU 7).** `SMC_IND_INDEX_11` / `SMC_IND_DATA_11` (dword 0x1AC / 0x1AD) reach SMC RAM, SMC system
  registers (0x80000000 range), the RCU (0xC0000000 range) and the thermal registers (0xC0300000 range). SMU 8 uses
  `MP0PUB_IND_INDEX` / `MP0PUB_IND_DATA` (0x180 / 0x181) with SMN addresses.
- **Interrupts** (IH client and source IDs, section 14): THM client (sources 0 = temperature above high threshold, 1 = below low
  threshold), SMUIO / ROM client (source 83 = GPIO 19, the hardware CTF), MP1 client (source 0xFE = software interrupt from PMFW),
  MP0 client (source 0xFF = software interrupt from PSP 15.0.8).
- **Memory the driver allocates** for the firmware (all sizes are driver choices that the firmware accepts):

  | Buffer | Size, alignment | Placement |
  |---|---|---|
  | PSP private ("fw_pri") | 1 MiB, 1 MiB aligned | GTT; VRAM under SR-IOV, on CPU-connected (XGMI) parts or with the VRAM debug option |
  | PSP KM ring | 4 KiB (0x1000), page aligned | VRAM or GTT (the driver lets the allocator choose) |
  | PSP fence buffer | 4 KiB, page aligned | VRAM or GTT |
  | PSP command buffer | 4 KiB: the 1 KiB command, then the extended response area | VRAM or GTT |
  | TMR (trusted memory region) | 4 MiB (8 MiB on Aldebaran) or the LOAD_TOC size; 1 MiB aligned | VRAM or GTT; none with a boot-time TMR |
  | TA shared memory | 16 KiB, 4 KiB aligned (ASD: none) | VRAM or GTT |
  | Firmware buffer (all non-PSP images) | sum of page-aligned images | GTT (VRAM under SR-IOV) |
  | SMU driver table | the largest SMU table | VRAM |
  | SMU tool table (PMSTATUSLOG) | SMU14/15: 0x19000 | VRAM |
  | SMU memory pool (DRAM log) | optional | VRAM or GTT |
  | SMU7 TOC header buffer | one page | VRAM |
  | SMU7 scratch buffer | 200 pages | VRAM |
  | SMU8 TOC buffer / scratch | 4 KiB / sum of fixed scratch areas (section 8.6.2) | VRAM |

---

## 5. Register reference

### 5.1 PSP (MP0) mailbox

The PSP mailbox is the "C2P message" array. `C2PMSG_n` is at MP0 segment 0, dword offset 0x40 + n, on MP0 9.x to 14.x. MP0 15.x
moves it:

| MP0 version | Array used by the driver | Offset of C2PMSG_n, segment |
|---|---|---|
| 15.0.3 | `MPASP_PCRU0_MPASP_C2PMSG_n` for every register | 0x4240 + n, segment 2 (C2PMSG_35 = 0x4263, _64 = 0x4280, _81 = 0x4291, _101 = 0x42A5) |
| 15.0.0, 15.0.9 bare metal | `MPASP_PCRU1` ring registers (64, 67, 69-71) | 0x4240 + n, segment 3 (C2PMSG_64 = 0x4280) |
| 15.0.5 bare metal | `MPASP_PCRU0` ring registers | 0x4240 + n, segment 2 (C2PMSG_64 = 0x4280) |
| 15.0.0/5/9 under SR-IOV | `MPASP_SMN_C2PMSG_101..103` | 0xA5-0xA7, segment 0 |
| 15.0.0/9 signing register | `MPASP_SMN_C2PMSG_63` | 0x7F, segment 0 |
| 15.0.8 | `MPASP_SMN_C2PMSG_n` | 0x40 + n, segment 1 (33 = 0x61, 35 = 0x63, 36 = 0x64, 58 = 0x7A, 64 = 0x80, 67 = 0x83, 69-71 = 0x85-0x87, 81 = 0x91, 101-103 = 0xA5-0xA7, 115 = 0xB3, 116 = 0xB4, 127 = 0xBF) |

| Register | Direction | Use |
|---|---|---|
| C2PMSG_33 | PSP to host | bit 31 = bootloader ready / VMBX ready (13.0.6 class). Also tested after a v3.1 mode-1 reset. |
| C2PMSG_35 | both | bootloader command (bits 31:16 command, bit 31 response flag) and status; USB-C PD and memory training commands |
| C2PMSG_36 | host to PSP | bootloader argument: buffer address >> 20 |
| C2PMSG_58 | PSP to host | sOS firmware version (v13 and later, valid after the sOS has started) |
| C2PMSG_63 | PSP to host | firmware signing variant (15.0.0/15.0.9, section 1.3) |
| C2PMSG_64 | both | KM ring control: command `ring_type << 16` or a control command ID; bit 31 = done; bits 15:0 status |
| C2PMSG_67 | host to PSP | KM ring write pointer, in dwords |
| C2PMSG_69, C2PMSG_70 | host to PSP | ring address low / high; reused as (id, value) for register programming on v3.1 |
| C2PMSG_71 | host to PSP | ring size in bytes |
| C2PMSG_73 | host to PSP | SPI ROM command doorbell (write 1) |
| C2PMSG_81 | PSP to host | sOS sign of life: non-zero once the sOS runs |
| C2PMSG_92 | PSP to host | per-die bootloader status on multi-die parts |
| C2PMSG_101 | host to PSP | SR-IOV ring control command |
| C2PMSG_102, C2PMSG_103 | host to PSP | SR-IOV ring address low / high; write pointer for CONSUME_CMD; register-programming id / value |
| C2PMSG_115 | both | SPI ROM command (bits 31:16) and status (bits 15:0, bit 31 done) |
| C2PMSG_116 | host to PSP | SPI ROM address argument |
| C2PMSG_127 | PSP to host | RAS capability: bits 23:0 enabled RAS blocks, bit 24 poison mode supported (13.0.6 class dGPU, 15.0.8) |

MP0 15.0.8 software interrupt to the host: `MPASP_SMN_IH_SW_INT` (segment 1, offset 0x141; ID bits 7:0, VALID bit 8) and
`MPASP_SMN_IH_SW_INT_CTRL` (offset 0x142; INT_MASK bit 0, INT_ACK bit 8). MP 15.0.0 has the same pair at segment 0, offsets
0x141/0x142, but the driver does not use the PSP interrupt there.

The registers above are the only MP0 15.0.x registers the driver touches. The register headers define more (the whole
`MPASP_SMN_C2PMSG_n` and `MPASP_PCRUn_MPASP_C2PMSG_n` arrays, the MP1 `C2PMSG`, `FIRMWARE_FLAGS`, `PUB_CTRL` and scratch
registers, and on 15.0.8 the RAS, IFoE and IO microcontroller firmware flags); all of them, with segments, offsets and fields, are
in [FirmwarePspSmu.Mp15Registers.md](FirmwarePspSmu.Mp15Registers.md). For the `C2PMSG` words the meaning is set by the firmware
protocol (sections 6 and 8); the headers name no other use.

### 5.2 SMU (MP1) mailbox

| MP1 version | Message | Argument(s) | Response | Segment, offsets |
|---|---|---|---|---|
| 9.0.0, 10.0.x, 11.x, 12.x, 13.0.0-13.0.3, 13.0.6-13.0.15, 14.0.0/1/4/5 | C2PMSG_66 | C2PMSG_82 | C2PMSG_90 | seg 0: 0x282, 0x292, 0x29A |
| 13.0.4, 13.0.11 | C2PMSG_66 | C2PMSG_82 | C2PMSG_90 | seg 1: 0x282, 0x292, 0x29A |
| 13.0.5 | C2PMSG_2 | C2PMSG_34 | C2PMSG_33 | seg 0: 0xEAE142, 0xEAE262, 0xEAE261 |
| 14.0.2, 14.0.3 | C2PMSG_66 | C2PMSG_82 | C2PMSG_90 | seg 1: 0x82, 0x92, 0x9A |
| 15.0.0, 15.0.5, 15.0.9 | C2PMSG_30 | C2PMSG_32, 33, 34 (three) | C2PMSG_31 | seg 1: 0x5E, 0x60-0x62, 0x5F |
| 15.0.8 | C2PMSG_40 | C2PMSG_42, 43, 44, 45 (four) | C2PMSG_41 | seg 2: 0x68, 0x6A-0x6D, 0x69 |

On MP1 9 to 13 the general rule is `C2PMSG_n` = 0x240 + n in segment 0; on MP1 14.0.2, 15.0.0 and 15.0.8 it is 0x40 + n.

Debug mailbox (13.0.0, 13.0.7, 13.0.10, 14.0.2, 14.0.3): parameter C2PMSG_53, message C2PMSG_75, response C2PMSG_54
(offsets 0x275, 0x28B, 0x276 on MP1 13; 0x75, 0x8B, 0x76 on 14.0.2).

Under one-VF SR-IOV the powerplay SMU 9 manager uses C2PMSG_101 (message), C2PMSG_102 (argument) and C2PMSG_103 (response).

MP1 software interrupt to the host: `MP1_SMN_IH_SW_INT` (MP1 13.0.0: segment 0, offset 0x2C2; ID bits 7:0, VALID bit 8) and
`MP1_SMN_IH_SW_INT_CTRL` (0x2C3; INT_MASK bit 0, INT_ACK bit 8).

**MP1 firmware flags** (SMN, read through the PCIE index pair at `0x03B00000 | offset`): bit 0 INTERRUPTS_ENABLED = PMFW is up.

| MP1 version | Offset |
|---|---|
| 9.0.0 (Vega 10/12), 10.x (Raven), 13.0.4, 13.0.11, 13.0.6, 13.0.12, 13.0.14, 14.0.x APUs | 0x3010028 |
| 13.0.7 | 0x3B10028 (read at `0x03B00000 \| 0x3B10028` like the others) |
| 11.x (incl. Vega 20), 12.x, other 13.x, 14.0.2/3, 15.0.8 | 0x3010024 |
| 15.0.0/5/9 (APUs) | 0x3010024; the common SMU 15 code reads the flags only on APUs and fails the check on other parts |

PSP v3.1 (Vega 10/12) also reads these flags before it decides whether to reload the SMU image (section 16).

`MP1_PUB_CTRL` (reset bit 0): SMN 0x3010B14 on MP1 11 and 13; 0x3010D10 on MP1 14 and 15. `MP1_PUB_SCRATCH0` = SMN 0x3B10090 holds the
PMFW version on 13.0.6-class parts.

### 5.3 SMU 7 registers (CI dGPU, VI dGPU; offsets from SMU 7.1.3)

| Register | Address | Fields |
|---|---|---|
| SMC_IND_INDEX_0 / SMC_IND_DATA_0 | MMIO 0x80 / 0x81 | general indirect pair |
| SMC_IND_ACCESS_CNTL | MMIO 0x92 | AUTO_INCREMENT_IND_11 bit 11 (0x800) |
| SMC_MESSAGE_0 | MMIO 0x94 | message (16 bits) |
| SMC_RESP_0 | MMIO 0x95 | SMC_RESP: 0 busy, 1 OK, 0xFE unknown message, other failure |
| SMC_MSG_ARG_0 | MMIO 0xA4 | argument in, result out |
| SMC_IND_INDEX_11 / SMC_IND_DATA_11 | MMIO 0x1AC / 0x1AD | indirect pair used for SMC RAM and the registers below |
| SMC_SYSCON_RESET_CNTL | ind 0x80000000 | rst_reg bit 0 |
| SMC_SYSCON_CLOCK_CNTL_0 | ind 0x80000004 | ck_disable bit 0 |
| SMC_PC_C | ind 0x80000370 | SMC program counter |
| RCU_UC_EVENTS | ind 0xC0000004 | boot_seq_done bit 7, INTERRUPTS_ENABLED bit 16 |
| SMU_STATUS | ind 0xE0003088 | SMU_DONE bit 0, SMU_PASS bit 1 |
| SMU_FIRMWARE | ind 0xE00030A4 | SMU_MODE bit 16 (1 = protected mode), SMU_SEL bit 17 (1 = hard key) |
| SMU_INPUT_DATA | ind 0xE00030B8 | |
| SMU_EFUSE_0 | ind 0xC0100000 | fuse array; dword 49 bit 0 = hardware AVFS present (Polaris) |
| FIRMWARE_FLAGS | ind 0x3F000 | INTERRUPTS_ENABLED bit 0 |
| CG_THERMAL_CTRL | ind 0xC0300004 | DPM_EVENT_SRC bits 2:0 |
| CG_THERMAL_STATUS | ind 0xC0300008 | FDO_PWM_DUTY bits 16:9 |
| CG_THERMAL_INT | ind 0xC030000C | DIG_THERM_INTH 15:8, DIG_THERM_INTL 23:16, THERM_INT_MASK 27:24 |
| CG_MULT_THERMAL_STATUS | ind 0xC0300014 | ASIC_MAX_TEMP 8:0, CTF_TEMP 17:9 |
| CG_FDO_CTRL0 / 1 / 2 | ind 0xC0300064 / 68 / 6C | as the SOC15 fields in 5.5 |
| CG_TACH_CTRL / CG_TACH_STATUS | ind 0xC0300070 / 74 | |

SMC RAM: the firmware image starts at SMC address 0x20000 (the firmware header location); the RAM limit used for uploads is
0x20000 bytes past that for the image and 0x40000 for table accesses.

### 5.4 SMU 8 registers (Carrizo, Stoney)

| Register | MMIO dword | Use |
|---|---|---|
| MP0PUB_IND_INDEX (= _INDEX_0) | 0x180 | SMN address |
| MP0PUB_IND_DATA (= _DATA_0) | 0x181 | data |
| SMU_MP1_SRBM2P_MSG_0 | 0x1C0 | message |
| SMU_MP1_SRBM2P_RESP_0 | 0x1D0 | response (CONTENT, 0 = busy) |
| SMU_MP1_SRBM2P_ARG_0 | 0x1E0 | argument in, result out |

MP1 SRAM is at SMN 0x10000000; the SMU 8 firmware header is at SRAM offset 0x1FF80 (fields in section 8.6.2).

### 5.5 Thermal block (THM) on SOC15 chips

Dword offsets inside THM segment 0 per THM version (fields below are the same in all versions that have the register):

| Register | THM 9.0 | THM 11.0.2 | THM 13.0.2 | THM 14.0.2 |
|---|---|---|---|---|
| THM_TCON_CUR_TMP | 0x00 | — | 0x00 | 0x00 |
| THM_THERMAL_INT_ENA | 0x0A | 0x0A | 0x0A | 0x0A |
| THM_THERMAL_INT_CTRL | 0x0B | 0x0B | 0x0B | 0x0B |
| CG_MULT_THERMAL_STATUS | 0x5A | 0x5F | 0x83 | 0x0F |
| CG_FDO_CTRL0 | 0x62 | 0x67 | 0x8B | 0x11 |
| CG_FDO_CTRL1 | 0x63 | 0x68 | 0x8C | 0x12 |
| CG_FDO_CTRL2 | 0x64 | 0x69 | 0x8D | 0x13 |
| CG_TACH_CTRL | 0x65 | 0x6A | 0x8E | 0x14 |
| CG_TACH_STATUS | 0x66 | 0x6B | 0x8F | 0x15 |
| CG_THERMAL_STATUS | 0x67 | 0x6C | 0x90 | 0x16 |
| THM_BACO_CNTL | 0x7C | 0x81 | — | 0x2D |

THM 10.0 (Raven) has only the temperature and interrupt registers plus `CG_MULT_THERMAL_STATUS` (0x5A); THM 15.0.0 has
`THM_TCON_CUR_TMP` (0x00) and `CG_MULT_THERMAL_STATUS` (0x08). Arcturus uses `THM_BACO_CNTL` at 0xA7.

| Register | Fields |
|---|---|
| THM_THERMAL_INT_ENA | THERM_INTH_SET 0, THERM_INTL_SET 1, THERM_TRIGGER_SET 2, THERM_INTH_CLR 3, THERM_INTL_CLR 4, THERM_TRIGGER_CLR 5 |
| THM_THERMAL_INT_CTRL | DIG_THERM_INTH 7:0, DIG_THERM_INTL 15:8, TEMP_THRESHOLD 23:16, THERM_INTH_MASK 24, THERM_INTL_MASK 25, THERM_TRIGGER_MASK 26, THERM_PROCHOT_MASK 27, THERM_IH_HW_ENA 28, MAX_IH_CREDIT 31:29 |
| CG_MULT_THERMAL_STATUS | ASIC_MAX_TEMP 8:0, CTF_TEMP 17:9 (degrees C; bit 9 of the field set = below range on SMU 7) |
| CG_FDO_CTRL0 | FDO_STATIC_DUTY 7:0, FAN_SPINUP_DUTY 15:8, FDO_PWM_MANUAL 16, FDO_PWM_HYSTER 22:17, FDO_PWM_RAMP_EN 23, FDO_PWM_RAMP 31:24 |
| CG_FDO_CTRL1 | FMAX_DUTY100 7:0, FMIN_DUTY 15:8, M 23:16; TACH_IN_MAX 31:24 on THM 13.0.2/14.0.2. THM 9.0: bits 29:24 reserved, 31:30 not listed; SMU 7: bits 29:24 reserved, FDO_PWRDNB bit 30, bit 31 not listed; the THM 11.0.2 header lists only FMAX_DUTY100. The driver reads only FMAX_DUTY100 (section 15.5) and never writes this register. |
| CG_THERMAL_STATUS | FDO_PWM_DUTY 16:9 (current duty, read back for the PWM value) |
| CG_FDO_CTRL2 | TMIN 7:0, FAN_SPINUP_TIME 10:8, FDO_PWM_MODE 13:11 (1 = static duty, 5 = static RPM), TMIN_HYSTER 16:14, TMAX 24:17, TACH_PWM_RESP_RATE 31:25 |
| CG_TACH_CTRL | EDGE_PER_REV 2:0, TARGET_PERIOD 31:3 |
| CG_TACH_STATUS | TACH_PERIOD 31:0 (reference-clock ticks per tach period) |
| THM_BACO_CNTL | bit 8 = BACO exit in progress (polled); bit 31 set before BACO entry on MP1 11 without RAS (section 15.8) |

### 5.6 Graphics microcode registers (direct load; GC 9.0 offsets as example)

| Register | Segment, offset | Use |
|---|---|---|
| GRBM_SOFT_RESET | 0, 0x0008 | SOFT_RESET_RLC to reset the RLC |
| CP_MEC_CNTL | 0, 0x008D | MEC_INVALIDATE_ICACHE 4, ME1 pipe 0-3 reset 16-19, ME2 pipe 0-1 reset 20-21, ME2_HALT 28, ME1_HALT 30 |
| CP_ME_CNTL | 0, 0x01B6 | CE/PFP/ME_INVALIDATE_ICACHE 4/6/8, CE pipe resets 16-17, PFP 18-19, ME 20-21, CE_HALT 24, PFP_HALT 26, ME_HALT 28 |
| CP_CPC_IC_BASE_LO / HI / CNTL | 0, 0x10B9 / 0x10BA / 0x10BB | MEC instruction cache base (4 KiB aligned); CNTL: VMID 3:0, CACHE_POLICY 24 |
| CP_PFP_UCODE_ADDR / DATA | 1, 0x5814 / 0x5815 | PFP microcode port |
| CP_ME_RAM_WADDR / DATA | 1, 0x5816 / 0x5817 | ME microcode port |
| CP_CE_UCODE_ADDR / DATA | 1, 0x5818 / 0x5819 | CE microcode port |
| CP_MEC_ME1_UCODE_ADDR / DATA | 1, 0x581A / 0x581B | MEC1 jump-table port |
| CP_MEC_ME2_UCODE_ADDR / DATA | 1, 0x581C / 0x581D | MEC2 jump-table port |
| RLC_GPM_UCODE_ADDR / DATA | 1, 0x583C / 0x583D | RLC microcode port |
| RLC_CNTL | 1, 0x4C00 | RLC_ENABLE_F32 bit 0 |
| RLC_SAFE_MODE | 1, 0x4C05 | CMD bit 0, MESSAGE bits 4:1, RESPONSE bits 11:8 |
| RLC_CGCG_CGLS_CTRL | 1, 0x4C49 | coarse-grain gating control (cleared before an RLC load) |

Other GC generations use the same scheme with their own offsets and add RS64 instruction-cache registers; see the family
documents.

---

## 6. Access patterns

### 6.1 Polling conventions

- PSP waits: up to `usec_timeout` (100 000) iterations of a 1 µs delay, comparing `(value & mask) == expected`; a variant waits
  until the value changes from a given one. SPI-ROM and USB-C PD waits sleep 1 ms (or 1 s) per poll.
- PSP ring fence wait: up to 20 000 polls with a 150 to 300 µs sleep between them (about 3 to 6 s).
- swsmu: the default per-message timeout is 20 x `usec_timeout` = 2 000 000 polls of 1 µs (2 s).
- powerplay (SMU 7/8/9/10): up to 1 000 000 polls of 1 µs.

### 6.2 PSP bootloader protocol (C2PMSG_35 / C2PMSG_36)

Used before the sOS runs, to hand the PSP each boot stage.

1. If `C2PMSG_81` is non-zero the sOS already runs (for example after a warm driver reload): skip all bootloader stages.
2. 13.0.6-class parts first wait for `C2PMSG_33` bit 31 (mask 0xFFFFFFFF, up to 3000 retries of the basic wait).
3. Wait until the bootloader is ready: `C2PMSG_35` bit 31 set. The mask and the retry count differ:

   | Variant | Mask / expected | Retries |
   |---|---|---|
   | v11 | 0x8000FFFF = 0x80000000 (bit 31 set and status bits 15:0 zero) | 20 |
   | v13 | 0xFFFFFFFF = 0x80000000 (all other bits clear); bits 7:0 are an error code on 13.0.6 and later | 10; 3000 on 13.0.6/12/14/15 |
   | v13.0.4, v14, v15.0.3 | 0x80000000 | 10 |
   | v3.1, v12 | 0x80000000 | none: one basic wait (100 000 x 1 µs) |

   Each retry is one basic wait of section 6.1. v10 (Raven), v11.0.8, v15.0.0/5/9 and v15.0.8 have no bootloader stages: the
   boot firmware already started the sOS and the driver begins at the ring (section 7.2).

4. Zero the 1 MiB private buffer and copy the image into it (size must be 1 to 1 MiB).
5. Write `C2PMSG_36` = buffer GPU address >> 20.
6. Write `C2PMSG_35` = command (section 8.10 and [FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md) section 7). v12 uses the
   fixed values 0x10000 (system driver) and 0x20000 (sOS).
7. Wait again for bit 31 (step 3).
8. For the sOS only: wait 20 ms, then wait until `C2PMSG_81` changes from its previous value (the sOS has started). On v13 and later
   read the sOS version from `C2PMSG_58`.

On MP0 15.0.3 the sign of life is `PCRU0 C2PMSG_35` == 0xAAAA instead of `C2PMSG_81`. v3.1 waits 20 ms after the system-driver
command before it continues.

**Unloading the sOS (v11, S3/S4 of a dGPU in reset).** The driver tells the bootloader to unload the trusted OS and then polls
`C2PMSG_81`: read it, sleep 1 to 2 ms, read it again; two equal reads mean the PSP has settled. Up to 20 tries.

**Stages each PSP variant runs, and optional services it implements:**

| Variant (MP0) | Bootloader stages loaded by the driver | Other services |
|---|---|---|
| v3.1 (9.0) | system driver, sOS | SMU reload quirk, PSP mode-1 reset, IH reroute |
| v10 (10.0) | none | ring only; mode 1 not supported |
| v11 (11.0.x) | KDB, SPL, system driver, sOS | mode 1, memory training, USB-C PD firmware |
| v11.0.8 | none | ring only |
| v12 (12.0) | system driver, sOS | mode 1 |
| v13 (13.0.x) | KDB, SPL, system driver, SoC driver, interface driver, debug driver, RAS driver, SPDM, sOS | memory training, USB-C PD, SPI ROM, fatal-error quirk, RAS capability, aux sOS, sOS reload, register programming without a ring |
| v13.0.4 | KDB, SPL, system driver, SoC driver, interface driver, debug driver, sOS | |
| v14 (14.0.x) | KDB, SPL, system driver, SoC driver, interface driver, debug driver, RAS driver, IP key manager, sOS | memory training, USB-C PD, SPI ROM |
| v15.0.0/5/9 | none | ring only (TOC and TA files) |
| v15.0.3 | as v14 | as v14 |
| v15.0.8 | none | ring, RAS capability, PSP-to-host interrupt (section 14.3) |

### 6.3 PSP KM ring

**Create (bare metal):**

1. Wait for `C2PMSG_64 & 0x8000FFFF == 0x80000000` (the sOS accepts ring commands).
2. `C2PMSG_69` = ring address bits 31:0, `C2PMSG_70` = bits 63:32, `C2PMSG_71` = ring size (0x1000).
3. `C2PMSG_64` = ring type << 16 (KM ring type = 2).
4. Wait 20 ms, then wait for `C2PMSG_64 & 0x8000FFFF == 0x80000000`. A non-zero status in bits 15:0 is a failure.

**Create (SR-IOV VF):** stop the ring first (below), then `C2PMSG_102` = address low, `C2PMSG_103` = address high, `C2PMSG_101` =
0x20000 (INIT_GPCOM_RING; ring type << 16 on v3.1), wait for `C2PMSG_101` bit 31.

**Destroy:** `C2PMSG_64` = 0x30000 (DESTROY_RINGS), or `C2PMSG_101` = 0xC0000 (DESTROY_GPCOM_RING) under SR-IOV; wait 20 ms; wait for
bit 31 of the same register.

**Write pointer:** `C2PMSG_67` = new write pointer in dwords. Under SR-IOV: `C2PMSG_102` = write pointer, then `C2PMSG_101` =
0x90000 (CONSUME_CMD).

**Register programming without a ring** (v13 SR-IOV, IH reroute): `C2PMSG_101` = 0x80000 (GBR_IH_SET), `C2PMSG_102` = id,
`C2PMSG_103` = value, wait for bit 31.

**IH reroute (v3.1 bare metal, before every ring create).** The PSP programs two IH client-config registers for the driver, so
that VM-fault and UMC interrupts land on IH ring 1. For each: `C2PMSG_69` = id, `C2PMSG_70` = value, `C2PMSG_64` = 0x80000
(GBR_IH_SET), wait 20 ms, wait for `C2PMSG_64 & 0x8000FFFF == 0x80000000`.

| Id | Client | Value | CREDIT_RETURN_ADDR 16:0 | CLIENT_TYPE 19:18 | RING_ID 21:20 |
|---|---|---|---|---|---|
| 3 | VMC | 0x0015244B | 0x1244B | 1 | 1 |
| 4 | UMC | 0x0011216B | 0x1216B | 0 | 1 |

The value is an `IH_CLIENT_CFG_DATA` word: CREDIT_RETURN_ADDR 16:0, CLIENT_TYPE 19:18, RING_ID 21:20, VF_RB_SELECT 23:22,
OVERWRITE_RING_ID 24.

### 6.4 PSP ring command submission

Ring frame (64 bytes):

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | command buffer address low |
| 4 | 4 | command buffer address high |
| 8 | 4 | command buffer size |
| 12 | 4 | fence address low |
| 16 | 4 | fence address high |
| 20 | 4 | fence value |
| 24 | 8 | session id low / high (0 for ring commands) |
| 32 | 1 | VMID |
| 33 | 1 | frame type |
| 34 | 30 | reserved |

Command buffer (1024 bytes):

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | buffer size (1024) |
| 4 | 4 | buffer version (1) |
| 8 | 4 | command ID ([FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md) section 2) |
| 12 | 16 | response-buffer address and offset/size (RBI ring only; 0 on the KM ring) |
| 28 | — | command body (union, section 8.9) |
| 864 | 96 | response: status (u32), session id, firmware address low/high, TMR size, 11 reserved dwords, command-specific response at +64 |

Sequence:

1. Zero the command buffer and fill it. Increment the fence counter.
2. The frame slot is write pointer / 16 dwords (wrap to slot 0 when the write pointer is a multiple of the ring size in dwords).
   Zero the frame; fill the command and fence fields; flush the HDP.
3. Write pointer = (write pointer + 16) modulo (ring size / 4); write it (section 6.3).
4. Poll the fence dword (invalidate the HDP before each read) until it equals the fence value.
5. Read the response status. Non-zero is only a warning on bare metal for most commands; a fence timeout is an error.
   `TEE_ERROR_CANCEL` (0xFFFF0002) from a REG_LIST load on 13.0.2 means "already loaded".

### 6.5 SMU message mailbox (swsmu, MP1 11 and later)

Per message (all under one lock):

1. **Pre-poll.** Unless this is the first message after load (the firmware state starts as "init") or the message is flagged as
   needing no pre-check, poll the response register until non-zero. A zero (still busy) or an undefined value aborts.
2. Write the response register = 0.
3. Write every argument register: the arguments in order, unused ones 0.
4. Write the message register = message index (16 bits, chip-specific, see
   [FirmwarePspSmu.SwsmuMaps.md](FirmwarePspSmu.SwsmuMaps.md)).
5. Poll the response register until non-zero (unless the message is sent asynchronously, for example mode-2 reset).
6. Decode the response:

   | Value | Meaning | Driver result |
   |---|---|---|
   | 0x00 | still executing | timeout |
   | 0x01 | OK | success |
   | 0xFF | command failed | I/O error |
   | 0xFE | unknown command | not supported |
   | 0xFD | valid command, prerequisites not met | invalid argument |
   | 0xFC | busy with other commands, retry in 10 µs | busy |
   | 0xFB | debug end | treated as undefined |
   | anything else, 0xFFFFFFFF | undefined; with 0xFFFFFFFF possibly a bus error | firmware marked hung |

7. On success, read the output values back from the argument registers.

After an undefined response the driver refuses further messages (firmware considered hung) until the next reload. On parts with
RAS priority messaging (13.0.6 class), after a fatal RAS error only messages flagged as RAS-priority are sent, and they skip the
pre-poll when the response register reads 0. Messages not marked as VF-allowed are silently dropped on an SR-IOV VF.

### 6.6 SMU debug mailbox

Write `C2PMSG_53` = parameter, `C2PMSG_75` = message, `C2PMSG_54` = 0. No response is awaited. Used for mode-1 reset on 13.0.0,
13.0.10 and 14.0.2/14.0.3 (message 2).

### 6.7 Older mailboxes

- **Powerplay SMU 9 / 10 / 11 (Vega 10/12/20, Raven).** Same registers as swsmu (C2PMSG_66 message, C2PMSG_82 argument, C2PMSG_90
  response; the Vega 10/12 manager uses 101/102/103 in one-VF mode, the Raven and Vega 20 managers have no one-VF path). Sequence:
  wait for response non-zero, write response = 0, write argument, write message, wait for response non-zero; the result is read back
  from C2PMSG_82. Response 1 = OK. What happens otherwise differs: the Vega 10/12 manager (`smu9_smumgr`) logs any response other
  than 1 and reports success; the Raven manager (`smu10_smumgr`) logs only a timeout (response still 0) and also reports success;
  the Vega 20 manager logs any response other than 1 and fails the call with an I/O error. A new driver should treat any response
  other than 1 as a failure, as Vega 20 and swsmu do.
- **SMU 7 (CI, VI dGPU).** Wait for `SMC_RESP_0.SMC_RESP` != 0; write `SMC_MSG_ARG_0` (if there is an argument); write
  `SMC_RESP_0` = 0; write `SMC_MESSAGE_0` = message; wait for `SMC_RESP` != 0; 1 = OK, 0xFE = not supported, 0xFFFF = device gone,
  other = failure. The result is read from `SMC_MSG_ARG_0`.
- **SMU 8 (Carrizo, Stoney).** Wait for `SMU_MP1_SRBM2P_RESP_0` != 0; write `SMU_MP1_SRBM2P_ARG_0`, then `RESP_0` = 0, then
  `MSG_0` = message; wait for `RESP_0` != 0. Result in `ARG_0`.
- **SI and CI with the radeon-era SMC.** See [SouthernSeaIslands.md](SouthernSeaIslands.md) section 8 and
  [SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md).

Message numbers for all of these: [FirmwarePspSmu.SmuMessages.md](FirmwarePspSmu.SmuMessages.md).

### 6.8 SMU table transfer (SMU 9 and later)

Tables (power-play table, metrics, watermarks, overdrive, activity monitor coefficients, ...) move between a driver buffer in VRAM
and SMU-internal memory:

1. Once, after the SMU starts: `SetDriverDramAddrHigh` / `SetDriverDramAddrLow` with the driver table buffer address (SMU 11+;
   the powerplay Vega managers send the two messages before every transfer with that table's own buffer).
2. Driver to SMU: copy the table into the buffer, flush the HDP, send `TransferTableDram2Smu` with argument
   `(argument << 16) | table_id` (argument is 0 for most tables; it selects a sub-table, for example a workload profile).
3. SMU to driver: send `TransferTableSmu2Dram` with the same argument format, invalidate the HDP, copy the table out.
4. The metrics table is re-read at most once per millisecond unless forced.

Table IDs per chip: [FirmwarePspSmu.SwsmuMaps.md](FirmwarePspSmu.SwsmuMaps.md). Table layouts are firmware-interface structures
(`smu*_driver_if*.h`) and change with every PMFW interface version; the driver checks the interface version (section 7.3). The
layouts of every interface the driver knows, with field offsets, array sizes and the table numbers, are in the table companions
(SMU 7.0, Sea Islands: [SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md) sections 3 and 4; SMU 7.1 to 7.5 and 8:
[FirmwarePspSmu.TablesSmu7.md](FirmwarePspSmu.TablesSmu7.md); SMU 9 to 12:
[FirmwarePspSmu.TablesSmu9to12.md](FirmwarePspSmu.TablesSmu9to12.md); SMU 13:
[FirmwarePspSmu.TablesSmu13.md](FirmwarePspSmu.TablesSmu13.md); SMU 14 and 15:
[FirmwarePspSmu.TablesSmu14Smu15.md](FirmwarePspSmu.TablesSmu14Smu15.md)). Each swsmu back end's table list (table, size,
memory domain it accepts) is given there at the start of its header section.

Buffer rules common to all swsmu back ends: the size of a table is its structure size (for `*External_t` structures, the
internal structure plus the padding the firmware writes past it); the combo power-play table (13.0.0, 13.0.7, 14.0.2) is 0x4000
bytes. The tables do not get buffers of their own: the driver allocates **one** driver-table buffer, page aligned, as large as
the largest table (the tool table excluded from the size). It goes in VRAM if any table of the chip, the tool table included,
accepts only VRAM, otherwise in VRAM or GTT. In practice that leaves GTT possible only on the 13.0.6-class APU, which has no tool
table: every other back end, 15.0.8 and the 13.0.6-class dGPUs included, has at least one VRAM-only table (on those two, the tool
table). Its address is sent with `SetDriverDramAddrHigh/Low`, and
every transfer copies through it. `PMSTATUSLOG` (the tool table) has a separate buffer of `SMU11_TOOL_SIZE` /
`SMU13_TOOL_SIZE` / `SMU14_TOOL_SIZE` / `SMU15_TOOL_SIZE` = 0x19000 bytes whose address goes to `SetToolsDramAddrHigh/Low`.

The activity-monitor table is one table per workload profile: the transfer argument's high 16 bits select the workload bit
(`WORKLOAD_PPLIB_*_BIT` of the interface header), for example `(WORKLOAD_PPLIB_CUSTOM_BIT << 16) | TABLE_ACTIVITY_MONITOR_COEFF`
(section 15.3.1). Vega 20 (powerplay) uses the same encoding.

### 6.9 SMC RAM access (SMU 7)

1. The address must be 4-byte aligned and below the limit.
2. Write `SMC_IND_INDEX_11` = SMC address; clear `SMC_IND_ACCESS_CNTL.AUTO_INCREMENT_IND_11`.
3. Read or write `SMC_IND_DATA_11`.

Byte strings are stored most-significant byte first: four source bytes b0..b3 form the dword (b0 << 24) | (b1 << 16) | (b2 << 8)
| b3. A tail of 1 to 3 bytes is merged into the existing dword (read, keep the low bytes, write). All SMU 7 tables in SMC RAM are
therefore big-endian.

---

## 7. Initialization

### 7.1 Who loads the firmware

| Chip | Load type |
|---|---|
| SI, CI | driver ("direct"), through the engines' microcode ports |
| Topaz, Tonga, Fiji, Carrizo, Stoney, Polaris 10/11/12, VegaM | SMU |
| Cyan Skillfish | PSP only on Cyan Skillfish 2 and only if the load type parameter is non-zero; else direct |
| everything later | by parameter: 0 = direct, 3 = RLC backdoor autoload, anything else (default) = PSP |

"Direct" on SOC15 chips is a bring-up mode; production firmware is signed and expects the PSP.

### 7.2 PSP bring-up and load order

At hardware init (and resume):

1. Memory training (dGPU with GDDR6 and a long-training request, section 8.11).
2. Ring buffers: on bare metal (and on SR-IOV outside a reset) zero the fence buffer and set up the ring memory; an SR-IOV VF in
   reset only stops the existing ring (section 6.3) and keeps its memory.
3. Bootloader stages (bare metal only), each only if its image is present in the container and the PSP variant supports it, in
   this order: key database (KDB), security patch level table (SPL), system driver (SYS), SoC driver, interface driver, debug
   driver, RAS driver, IP key manager, SPDM driver, sOS (section 6.2). The SPL stage runs only when the container has an SPL
   image (descriptor type 5). v14 and v15.0.3 then send the SPL image with command 0x10000000. v13 and v13.0.4 send the **KDB**
   image (its address and size) with the SPL command instead. What the published firmware carries (linux-firmware, container
   headers read by script):

   | Container | KDB (type 3) | SPL (type 5) | Effect of the v13 behaviour |
   |---|---|---|---|
   | `psp_13_0_0_sos.bin`, `_sos_kicker.bin` (Navi 31) | 5888 / 6560 bytes | 672 bytes, version 0x010031C0 | the 672-byte SPL table is never sent; the KDB is sent twice (KDB command, then SPL command) |
   | `psp_13_0_7_sos.bin` (Navi 33) | 4880 bytes | 672 bytes, version 0x010033C0 | as for 13.0.0 |
   | `psp_13_0_6/10/12/14/15_sos.bin` | present | absent | SPL stage skipped; no effect |
   | 13.0.4 / 13.0.11 / other v13 APUs | no `_sos` file (only `_toc` and `_ta`) | — | no bootloader stages run; no effect |
   | `psp_14_0_2/3_sos.bin` (v14) | 6816 bytes | 832 bytes (versions 0x01003B00 / 0x01003A00) | correct SPL image sent |

   So the difference matters only for MP0 13.0.0 and 13.0.7. Mainline Linux brings these chips up with the KDB-as-SPL behaviour,
   and the v13 bootloader wait after each command fails the load unless `C2PMSG_35` reads exactly 0x80000000; so on a cold boot
   (sOS not yet alive) the PSP evidently answers success to it, but whether it then applies a security patch level is not
   visible. A new driver should send the SPL image, as v14 does, and fall back to the mainline behaviour only if the PSP rejects
   it (section 19, hardware test).
4. Enable the PSP interrupt (15.0.8: section 14.3).
5. Create the KM ring (section 6.3).
6. Firmware reservation query, skipped during a reset or resume (14.0.2 with sOS >= 0x3B0E0D, 14.0.3 with sOS >= 0x3A0E14): ring
   commands 0x50 / 0x51 return a reserved VRAM address and size; the address must equal (usable VRAM size - reserved size); round
   to 1 MiB.
7. TMR init, done when there is no boot-time TMR or autoload is supported, and skipped for an SR-IOV VF in reset:
   - LOAD_TOC (0x20), bare metal only and only if the container has a TOC image: copy the TOC into the private buffer; body =
     TOC address low, high, size. The response's `tmr_size` replaces the default TMR size.
   - Allocate the TMR (that size, 1 MiB aligned, VRAM or GTT) unless the TMR exists already or is boot-time.
8. If the PMFW is "centralised" (MP0 11.0.0/4/5/7/9/11/12/13 and 13.0.0/2/7, not SR-IOV): load the SMU firmware now, **before**
   the TMR is set up (DF C-state management lives in the PMFW and must run before the TMR is armed).
9. SETUP_TMR (5), or SETUP_VMR (9) on an SR-IOV VF, unless skipped: skipped when (SR-IOV and MP0 >= 11.0.7) or (bare metal,
   boot-time TMR and autoload supported). Body: buffer address low, high (GPU address), size, flags, system physical address low,
   high. Flags: bit 0 = SR-IOV enabled, bit 1 `virt_phy_addr`, **always set** by the driver. The system physical address is the
   TMR's VRAM physical address, sent for every chip. With a boot-time TMR there is no buffer: address, size and physical address
   are 0.
10. Non-PSP firmware (all other images), each with LOAD_IP_FW (6): body = firmware address low/high (inside the firmware buffer),
    size, firmware type ([FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md) sections 5 and 29). Order and rules:
    - The SMU image first if autoload is supported and the PMFW is not centralised.
    - Then the P2S table whenever the container has one; on 13.0.6/13.0.14 only with sOS >= 0x36003C (dGPU) or >= 0x36013D
      (APU).
    - Then every present image in driver microcode-ID order ([FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md) section 15), with
      these skips: images the chip loads otherwise; SDMA instances other than 0 on 11.0.7/11/12 and 15.0.0/3/5/8/9 (one image
      serves all); the IMU on 15.0.8; MEC jump tables when autoload is supported; the SMU if already loaded, or when the v3.1
      SMU-reload quirk says the PMFW still runs (section 16).
    - The SMU and P2S images are also skipped while the device is in runtime power management with BACO or BAMACO (the PMFW kept
      running).
    - On MP0 11.0.2/11.0.4 during a reset with RAS enabled, `PrepareMp1ForUnload` is sent to the SMU before its image is reloaded.
    - After the RLC_G image (or, under SR-IOV, after the chip's autoload ID) send AUTOLOAD_RLC (0x21) when autoload is supported.
    The response's firmware address field returns where the PSP placed the image in the TMR.
11. ASD TA (skipped when there is no display hardware and MP0 >= 13.0.10).
12. The RLC register list (`_rl.bin`) as LOAD_IP_FW with type REG_LIST (67).
13. XGMI TA here only for an SR-IOV VF in reset on a hive. On bare metal the XGMI TA is started later, by the hive code, and again
    on resume after the RL load.
14. If the TA container is present: RAS, HDCP, DTM, RAP and secure-display TAs, in that order (section 8.9). A failure is logged
    and does not fail the load.

A failure from step 10 on frees the TA shared buffers; every failure destroys the KM ring.

Suspend: unload the TAs, the ASD and the TMR (DESTROY_TMR 7 / DESTROY_VMR 10), disable the interrupt, destroy the ring.

### 7.3 SMU bring-up (swsmu)

1. Firmware: under PSP loading the SMU image was loaded in 7.2. With direct loading on MP1 < 11 the driver uploads it (unused
   on current chips).
2. Check the PMFW is running: MP1 firmware flags bit 0 (section 5.2). APUs on MP1 15 read the flags; the 15.0 common code returns
   failure for non-APUs, and 15.0.8 has its own check that reads SMN 0x3010024.
3. Version: `GetDriverIfVersion` (interface version, compared with the version the table layouts were written for) and
   `GetSmuVersion` (program 31:24, major 23:16, minor 15:8, debug 7:0).
4. APUs: enable the GFX IMU (`EnableGfxImu`, argument 1 = GFXOFF enabled; sent asynchronously unless PSP loading), power up VCN and
   JPEG, MALL and GFX power gating.
5. Display count 0 (`NumOfDisplays` / the chip's equivalent, where the back end implements it), then `SetDriverDramAddr`,
   `SetToolsDramAddr` (PMSTATUSLOG table), `DramLogSetDramAddrHigh/Low/Size` (memory pool, if any).
6. Power-play table: from the SMU firmware (header v2.0/v2.1, section 8.8) when the VBIOS boot values give a non-zero
   pptable ID, else the VBIOS `powerplayinfo` data table ([AtomBios.md](AtomBios.md)). Upload it with `TransferTableDram2Smu`
   unless SCPM is enabled (then the PSP delivered it).
7. `RunBtc` (where supported), `EnableUclkShadow` (when WBRF is supported).
8. Allowed features: `SetAllowedFeaturesMaskHigh` / `Low` (not with SCPM).
9. PCIe parameters: generation index (0 = Gen1 .. 4 = Gen5) and width index (1 = x1, 2 = x2, 3 = x4, 4 = x8, 5 = x12, 6 = x16,
   7 = x32), sent per link DPM level with `OverridePcieParameters`, argument = (level << 16) | (generation << 8) | width (the same
   on Navi 10, Sienna Cichlid, SMU 13 and 14.0.2). The driver first caps each level of the firmware's PCIe table to what the slot
   supports. Without PCIe DPM in the feature mask (section 15.1) every level is overridden with the capped maximum; with PCIe DPM
   only the levels the cap changed are sent.
10. `EnableAllSmuFeatures`.
11. Read the enabled feature mask (section 15.2).
12. Build the DPM tables, read the thermal range, enable thermal interrupts (section 14.2), `DALNotPresent` if there is no display
    driver, `SetMinDeepSleepDcefclk` (boot value / 100).

On resume from suspend with DPM still running (11.0.7/11/12, 11.5.0/2) only `EnableAllSmuFeatures` and the thermal interrupts are
redone.

### 7.4 SMU 7 start (VI dGPU)

1. If the SMC is already running (`SMC_SYSCON_CLOCK_CNTL_0.ck_disable` = 0 and `SMC_PC_C` >= 0x20100) skip to step 5.
2. Read `SMU_FIRMWARE`: SMU_MODE (protected mode) and SMU_SEL (hard key; selects `_smc.bin` when 1, `_smc_sk.bin` when 0).
3. **Non-protected mode:**
   1. Wait for `RCU_UC_EVENTS.boot_seq_done`.
   2. `FIRMWARE_FLAGS` = 0. Assert `SMC_SYSCON_RESET_CNTL.rst_reg`.
   3. Upload the image: `SMC_IND_INDEX_11` = 0x20000, set auto-increment, write every image dword to `SMC_IND_DATA_11` (raw from the
      file), clear auto-increment. The image must be a multiple of 4 and at most 0x20000 bytes.
   4. Write the jump at SMC address 0: bytes E0 00 80 40.
   5. Clear `ck_disable`, de-assert reset, wait for `FIRMWARE_FLAGS.INTERRUPTS_ENABLED`.
4. **Protected mode:**
   1. Assert reset; upload the image (as above); `SMU_STATUS` = 0; clear `ck_disable`; de-assert reset.
   2. Wait for `RCU_UC_EVENTS.INTERRUPTS_ENABLED`.
   3. Send message `Test` (see SmuMessages) with argument 0x20000 to start the firmware.
   4. Wait for `SMU_STATUS.SMU_DONE`; `SMU_PASS` must be 1, else the start failed.
   5. `FIRMWARE_FLAGS` = 0; pulse reset (assert, de-assert); wait for `FIRMWARE_FLAGS.INTERRUPTS_ENABLED`.
5. Polaris with AVFS: set up the graphics-level tables and run BTC (chip detail, see
   [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md)).
6. Read the soft-register base: dword at SMC 0x20000 + 0x30 (firmware header field `SoftRegisters`). The DPM table base is at
   header offset 0x34.
7. Load the CP/RLC/SDMA images through the SMC ([VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md) section 8.3). The
   `UcodeLoadStatus` soft register is at soft-register base + 0x68 (Topaz, `SMU71_SoftRegisters`) or + 0x6C (Tonga
   `SMU72_SoftRegisters`, Fiji `SMU73_`, Polaris `SMU74_`, VegaM `SMU75_`). The driver names the field, not the offset; the
   offsets were read from the compiled headers (the full soft-register layouts are in
   [FirmwarePspSmu.TablesSmu7.md](FirmwarePspSmu.TablesSmu7.md)).

SMU 7 firmware header (at SMC 0x20000, big-endian dwords): Digest[5] (0x00), Version (0x14), HeaderSize (0x18), Flags (0x1C),
EntryPoint (0x20), CodeSize (0x24), ImageSize (0x28), Rtos (0x2C), SoftRegisters (0x30), DpmTable (0x34), FanTable (0x38),
CacConfigTable (0x3C), CacStatusTable (0x40), mcRegisterTable (0x44), mcArbDramTimingTable (0x48), PmFuseTable (0x4C), Globals
(0x50), then chip-specific table pointers, ending with a Signature dword.

### 7.5 SMU 8 start (Carrizo, Stoney)

The SMU is started by the system BIOS. The driver:

1. Reads the firmware version: SMN 0x10000000 + 0x1FF80 + 0 through `MP0PUB_IND_INDEX` / `DATA` (version bytes 23:16 major, 15:8
   minor, 7:0 patch).
2. Loads the graphics firmware with the job list of section 8.6.2.

### 7.6 Vega 10/12/20 and Raven (powerplay)

The PSP loads the SMU image (Vega 10/12/20) or the SMU is part of the APU firmware (Raven). Mailbox: section 6.7. Table
layouts: [FirmwarePspSmu.TablesSmu9to12.md](FirmwarePspSmu.TablesSmu9to12.md) (`smu9_driver_if.h` for Vega 10,
`vega12/smu9_driver_if.h` for Vega 12, `smu11_driver_if.h` for Vega 20, `smu10.h` / `smu10_driver_if.h` for Raven).

**Table numbers** (the low 16 bits of a `TransferTableSmu2Dram` / `TransferTableDram2Smu` argument):

| ID | Vega 10 | Vega 12 | Vega 20 | Raven (`smu10.h`) |
|---|---|---|---|---|
| 0 | PPTABLE | PPTABLE | PPTABLE | BIOS_IF |
| 1 | WATERMARKS | WATERMARKS | WATERMARKS | WATERMARKS |
| 2 | AVFS | AVFS | AVFS | CUSTOM_DPM |
| 3 | AVFS_PSM_DEBUG | AVFS_PSM_DEBUG | AVFS_PSM_DEBUG | PMSTATUSLOG |
| 4 | AVFS_FUSE_OVERRIDE | AVFS_FUSE_OVERRIDE | AVFS_FUSE_OVERRIDE | DPMCLOCKS |
| 5 | PMSTATUSLOG | PMSTATUSLOG | PMSTATUSLOG | MOMENTARY_PM |
| 6 | — | SMU_METRICS | SMU_METRICS | — |
| 7 | — | DRIVER_SMU_CONFIG | DRIVER_SMU_CONFIG | — |
| 8 | — | ACTIVITY_MONITOR_COEFF | ACTIVITY_MONITOR_COEFF | — |
| 9 | — | OVERDRIVE | OVERDRIVE | — |

Buffers the driver allocates (each its own page-aligned VRAM buffer; unlike swsmu every table has its own buffer and the
transfer sends `SetDriverDramAddrHigh` / `Low` with **that** table's address before every `TransferTable*` message):

- Vega 10: PPTABLE, WATERMARKS, AVFS, PMSTATUSLOG (0x19000 bytes), AVFS_FUSE_OVERRIDE.
- Vega 12: PPTABLE, WATERMARKS, PMSTATUSLOG (0x19000), AVFS_FUSE_OVERRIDE, OVERDRIVE, SMU_METRICS.
- Vega 20: PPTABLE, WATERMARKS, PMSTATUSLOG (0x19000), OVERDRIVE, SMU_METRICS, ACTIVITY_MONITOR_COEFF (no AVFS_FUSE_OVERRIDE
  buffer, unlike Vega 12); its transfers put the workload bit in bits 31:16 (section 6.8).
- Raven: WATERMARKS and DPMCLOCKS (VRAM or GTT).

The Vega tool buffer's address goes to `SetToolsDramAddrHigh` / `Low` once at start.

**Start (all four):**

1. Check the PMFW runs: MP1 firmware flags bit 0 (`INTERRUPTS_ENABLED`) must be set, else fail the start. Vega 10/12 read
   SMN 0x03B00000 | 0x3010028, Vega 20 reads SMN 0x03B00000 | 0x3010024 (the MP1 9.0 / 11.0 firmware-flags addresses). Raven
   does not check.
2. Vega 10: `GetDriverIfVersion` must return `SMU9_DRIVER_IF_VERSION` 0xE, except on device 0x687F revisions 0xC0, 0xC1 and 0xC3,
   where the check is skipped. Vega 12 (0x10) and Vega 20 do not check. Raven: `GetDriverIfVersion` must return 0x6 or 0x7.
3. Vega 10/12/20: set the tool-table address. Raven has no tool table.
4. Raven (done before its step 2 check): `GetSmuVersion`; the firmware version is the result >> 8. On Raven 1 (not Raven 2 /
   Picasso) with firmware < 0x1E45, GFXOFF must stay off.
5. Vega 20: `GetSmuVersion` (raw, for example 0x282100 = 40.33). Below 0x282100 the ECC feature is disallowed; DF C-state control
   (`DFCstateControl`) needs >= 0x283200; firmware 0x282E00 is the only one whose metrics table carries the average socket power.

**Vega 10 enable sequence:** `ConfigureTelemetry` (VBIOS telemetry value), build the voltage tables, init the SMC table (DPM
levels for graphics, memory, SoC, display, VCE, UVD, link; ULV; clock stretcher; AVFS parameters and the fuse override;
`SetFloorSocVoltage` when the boot state locks the SoC voltage; `SetMinDeepSleepDcefclk`; upload PPTABLE; enable AVFS and ACG),
thermal protection, VR hot, deep-sleep master switch, start DPM (`EnableSmuFeatures` with the 32-bit mask of every supported
feature; then LED display, `SetFloorSocVoltage` 0 to release the lock, ACDC, and `DisableSmuFeatures` for link DPM if PCIe DPM is
off), DIDT, power containment, power-control level, ULV.

**Vega 12 enable sequence:**

1. `NumOfDisplays` 0.
2. `SetAllowedFeaturesMaskHigh`, then `Low` (64-bit allowed mask).
3. Init the SMC table: `SetMinDeepSleepDcefclk` (boot DCEF clock / 100), upload PPTABLE.
4. `RunAcgBtc`.
5. `EnableAllSmuFeatures`, then read the enabled mask back (`GetEnabledSmuFeaturesHigh/Low`).
6. PCIe override (as Vega 20 step 6).
7. With power containment: `OverDriveSetPercentage` with the TDP adjustment.
8. For each clock, `GetMaxDpmFreq` and `GetMinDpmFreq` with `clock id << 16` to learn the range.
9. Default DPM tables from the boot values / 100.

**Vega 20 enable sequence:**

1. `NumOfDisplays` 0.
2. `SetAllowedFeaturesMaskHigh`, then `Low`.
3. Init the SMC table: `SetMinDeepSleepDcefclk` (boot DCEF clock / 100), upload PPTABLE.
4. `RunBtc`, then `RunAfllBtc`.
5. `EnableAllSmuFeatures`, read the enabled mask back.
6. `OverridePcieParameters` with `(level << 16) | (gen << 8) | width` (gen 0..3 = Gen1..Gen4, width 1..6 = x1, x2, x4, x8, x12,
   x16), sent only for the levels the platform cap lowered. If PCIe DPM is disabled every level gets the maximum and the link DPM
   feature is disabled.
7. `SetUclkFastSwitch` 1 if UCLK DPM is enabled.
8. `SetFclkGfxClkRatio` (the driver's default argument is 0).
9. Mark UVD and VCE as power gated (driver state only, no message).
10. Default DPM tables.
11. Maximum sustainable clocks: start from the boot UCLK, SOCCLK and DCEFCLK / 100; for each clock whose DPM feature is enabled
    (UCLK, SOCCLK; DCEFCLK together with DISPCLK, PHYCLK and PIXCLK) ask `GetDcModeMaxDpmFreq` with `clock id << 16`, and if that
    returns 0 `GetMaxDpmFreq` with the same argument; cap UCLK at SOCCLK.
12. With power containment: `OverDriveSetPercentage` with the TDP adjustment (as Vega 12 step 7).
13. Read the OVERDRIVE table, check it against the OD8 capabilities of the PPTable, upload it.
14. `GetPptLimit` with `POWER_SOURCE_AC << 16`.

**Raven run time:**

- Back-end init: read DPMCLOCKS, `GetMinGfxclkFrequency`, `GetMaxGfxclkFrequency`.
- ASIC setup: `SetGfxCGPG` 1 if graphics power gating is supported.
- DPM enable does nothing at first start; on resume it restores `SetHardMinGfxClk` and `SetSoftMaxGfxClk`.
- GFXOFF: `EnableGfxOff` / `DisableGfxOff`. After disabling, poll `PWR_MISC_CNTL_STATUS` (PWR segment 0, offset 0x183) until
  bits 2:1 (`PWR_GFXOFF_STATUS`) read 2.
- Other messages: `SetDisplayCount`, `SetMinDeepSleepDcefclk`, `PowerUpVcn` / `PowerDownVcn` (argument 0),
  `PowerUpSdma` / `PowerDownSdma`, `PowerGateMmHub`, `ActiveProcessNotify(1 << workload)`.

---

## 8. Firmware

### 8.1 File names

All files live in `amdgpu/` (radeon-era files in `radeon/`). A name is `<prefix>_<suffix>.bin` where the prefix is the legacy
codename (section 1.2) or `<ip>_<maj>_<min>_<rev>` with ip one of `gc`, `sdma`, `psp`, `smu`, `vcn`, `vpe`, `isp` (the full list
of requested names is in [FirmwarePspSmu.FirmwareFiles.md](FirmwarePspSmu.FirmwareFiles.md)). PSP suffixes:

| Suffix | Content |
|---|---|
| `_sos` (`_sos_kicker`) | PSP container: bootloader stages and sOS (section 8.4) |
| `_asd` | application security driver TA (older chips; newer chips carry it in `_ta`) |
| `_ta` (`_ta_kicker`) | TA container (section 8.5) |
| `_toc` (`_toc_1`) | table of contents for the TMR |
| `_rl` | RLC register list |
| `_cap` | SR-IOV capability firmware (optional, VF only) |

SMU: `<prefix>.bin` or `<prefix>_kicker.bin` (MP1 13 and later), `<chip>_smc.bin` and variants before.

### 8.2 Common header and validation

Every amdgpu firmware file starts with this 32-byte header:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | `size_bytes`: total file size |
| 4 | 4 | `header_size_bytes` |
| 8 | 2 | header version major |
| 10 | 2 | header version minor |
| 12 | 2 | IP version major |
| 14 | 2 | IP version minor |
| 16 | 4 | `ucode_version` |
| 20 | 4 | `ucode_size_bytes`: payload size |
| 24 | 4 | `ucode_array_offset_bytes`: payload offset from the file start |
| 28 | 4 | `crc32` (not checked by the driver) |

Validation: the file size must equal `size_bytes`. The signature inside the payload is checked by the PSP, not the driver.

### 8.3 Header extensions

Offsets are from the file start; every extension follows the 32-byte common header.

| Header | Fields after the common header (u32 unless noted) |
|---|---|
| MC v1.0 | io_debug_size_bytes, io_debug_array_offset_bytes |
| SMC v1.0 | ucode_start_addr |
| SMC v2.0 | v1.0 + ppt_offset_bytes, ppt_size_bytes |
| SMC v2.1 | v1.0 + pptable_count, pptable_entry_offset; entries {id, ppt_offset_bytes, ppt_size_bytes} |
| PSP v1.0 | ucode_feature_version; sOS descriptor {fw_version, offset_bytes, size_bytes} (the legacy layout: sys image first) |
| PSP v1.1 | v1.0 + TOC descriptor, KDB descriptor |
| PSP v1.2 | v1.0 + reserved descriptor, KDB descriptor |
| PSP v1.3 | v1.1 + SPL, RL, sys_drv_aux, sos_aux descriptors |
| PSP v2.0 | psp_fw_bin_count; descriptors {fw_type, fw_version, offset_bytes, size_bytes} |
| PSP v2.1 | v2.0 + psp_aux_fw_bin_index |
| TA v1.0 | per TA, in this order XGMI, RAS, HDCP, DTM, secure display, a {fw_version, offset_bytes, size_bytes} descriptor |
| TA v2.0 | ta_fw_bin_count; descriptors as PSP v2.0 |
| GFX v1.0 | ucode_feature_version, jt_offset (dwords), jt_size (dwords) |
| GFX v2.0 (RS64) | ucode_feature_version, ucode_size_bytes, ucode_offset_bytes, data_size_bytes, data_offset_bytes, ucode_start_addr_lo/hi |
| MES v1.0 | ucode version/size/offset, data version/size/offset, start address lo/hi |
| RLC v1.0 | ucode_feature_version, save_and_restore_offset, clear_state_descriptor_offset, avail_scratch_ram_locations, master_pkt_description_offset |
| RLC v2.0 | jump table, save/restore and register-list sizes and offsets |
| RLC v2.1 | v2.0 + direct register-list length, then version, feature version, size and offset of the save/restore list CNTL, GPM and SRM images |
| RLC v2.2 | v2.1 + IRAM size/offset, DRAM size/offset |
| RLC v2.3 | v2.2 + RLCP and RLCV images (version, feature version, size, offset each) |
| RLC v2.4 | v2.3 + tap-delay images: global, SE0, SE1, SE2, SE3 (size, offset each) |
| RLC v2.5 | v2.2 + a second RLC instance's IRAM and DRAM images (size, offset each) |
| SDMA v1.0 / v1.1 / v2.0 / v3.0 | feature version, jump table; v1.1 adds digest size; v2.0 splits context/control thread images; v3.0 single RS64 image |
| VPE, UMSCH, IMU, DMCU, DMCUB, gpu_info | see the family and display documents |

The header union is 256 bytes; a PSP v2 container can hold at most 26 descriptors ((256 - 32 - 4) / 16, doubled because the
descriptor array may run past the union; computed). RS64 start address default: 0x3000.

### 8.4 PSP container (`_sos`)

**v1.x layout.** The payload (at `ucode_array_offset_bytes`) begins with the system driver; its size is the sOS offset. The sOS
image is at payload + sOS offset with the sOS size. TOC and KDB offsets are relative to the system-driver start in v1.1/v1.2 and
to the payload start in v1.3. On 13.0.2 without CPU XGMI the `_aux` system-driver and sOS images are used instead.

**v2.x layout.** Each descriptor's image starts at file + `ucode_array_offset_bytes` + descriptor offset. A count of 26 or more
is rejected. With v2.1, when the auxiliary images are required (13.0.6 whose PMFW version in `MP1_PUB_SCRATCH0` is below
0x557300), walk descriptors from the auxiliary index to the end; otherwise walk descriptors 0 to (count - auxiliary index - 1).
The driver therefore assumes the auxiliary set is the second half of the array. Descriptor types:
[FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md) section 13.

**Version 1 and 2 headers of other major numbers** fail the load. Every bootloader image must be 1 byte to 1 MiB, because it is
copied into the 1 MiB private buffer (which is zeroed first).

### 8.5 TA container (`_ta`)

v1.0 quirks: RAS image start = XGMI image start + RAS offset; HDCP start = payload start; DTM and secure-display starts = HDCP start +
their offsets. v2.0: per descriptor, as in 8.4 ([FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md) section 14). On 13.0.6 APUs
the XGMI_AUX image is used when the XGMI TA version's low byte is >= 0x14.

### 8.6 Firmware buffer and microcode transfer

#### 8.6.1 Firmware buffer (PSP and SMU load types)

All images that are not loaded by the bootloader are copied into one buffer (GTT; VRAM under SR-IOV). Each image starts 4 KiB
aligned. With SMU (non-PSP) loading, MEC1's jump table (jt_size dwords from jt_offset) is placed right after the MEC image at
ALIGN(ucode size, page). The size and start of the copied part per image are fixed by the image type (for CP v1 images the
payload minus the jump table, for MEC the code before the jump table, RLC sub-images from the RLC v2.x fields, RS64 code and data
separately); see the family documents for the engine side.

#### 8.6.2 SMU 8 job list (Carrizo, Stoney)

A 4 KiB TOC buffer:

| Offset | Size | Field |
|---|---|---|
| 0 | 32 | JobList: one byte per job, the index of the job's first task, 0xFF = no job |
| 32 | 16 * n | tasks |

Task (16 bytes): type (u8: 0 none, 1 ucode load, 2 ucode save, 3 register load, 4 register save, 5 initialise), argument (u8),
next task index (u16, 0xFFFF = end), address high (u32), address low (u32), size in bytes (u32).

Firmware IDs (task argument for loads, and the bit in the load mask): SDMA0 0, SDMA1 1, CP_CE 2, CP_PFP 3, CP_ME 4, CP_MEC_JT1 5,
CP_MEC_JT2 6, GMCON_RENG 7, RLC_G 8, RLC_SCRATCH 9, RLC_SRM_ARAM 10, RLC_SRM_DRAM 11, DMCU_ERAM 12, DMCU_IRAM 13. Initialise
arguments: 0 = multimedia power log, 1 = clock table. Register arguments: 0 SMC indirect, 1 MMIO, 2 FCH, 3 UNB.

Scratch areas (each 32-byte aligned in one buffer): RLC scratch 132 bytes, RLC SRM ARAM 8192, RLC SRM DRAM 4096, multimedia power
log, clock table.

Tasks built, in this order:

1. ARAM save: one task (save RLC_SRM_ARAM).
2. Job 0 (GFX save, VDDGFX off): save RLC_SCRATCH, save RLC_SRM_DRAM.
3. Job 1 (GFX restore, VDDGFX on): load CE, PFP, ME, MEC_JT1, MEC_JT2 (Stoney: MEC_JT1 twice), RLC_G, then load RLC scratch,
   SRM ARAM, SRM DRAM.
4. Power profiling: initialise argument 0.
5. Boot-up: load SDMA0, SDMA1 (not Stoney), CE, PFP, ME, MEC_JT1, MEC_JT2 (not Stoney), RLC_G.
6. Clock table: initialise argument 1.

On Stoney the SDMA1 and MEC_JT2 IDs map to SDMA0 and MEC_JT1.

Load sequence: clear `UcodeLoadStatus` (SMU 8 header offset 0x18, so SMN 0x1001FF98); `DriverDramAddrHi` / `Lo` = TOC buffer
address; `InitJobs`; `ExecuteJob` with the ARAM-save task index, then the power-profiling index, then the boot-up index; poll
`UcodeLoadStatus` until all of SDMA0, SDMA1, CE, ME, PFP, MEC_JT1, MEC_JT2, RLC_G (mask 0x17F, Stoney without SDMA1 and JT2) are
set. Finally point the MEC at its image: halt ME1/ME2 in `CP_MEC_CNTL`; `CP_CPC_IC_BASE_CNTL` VMID 0, ATC 0, CACHE_POLICY 0,
MTYPE 1; `CP_CPC_IC_BASE_LO/HI` = MEC image address.

Clock table exchange: `SetClkTableAddrHi/Lo`, `ExecuteJob` with the clock-table task, then `ClkTableXferToDram` (read) or
`ClkTableXferToSmu` (write).

SMU 8 header (SRAM 0x1FF80): Version (0x00), ImageSize, CodeSize, HeaderSize, EntryPoint, Rtos, UcodeLoadStatus (0x18), DpmTable,
FanTable, PmFuseTable, Globals, 20 reserved dwords, Signature.

### 8.7 CP and RLC microcode

**Direct load (GC 9 example; GC 10-12 differ, see the family documents).**

- RLC: stop the RLC (`RLC_ENABLE_F32` = 0, disable GUI-idle interrupt, wait for the SERDES masters to go idle), clear
  `RLC_CGCG_CGLS_CTRL`, set up power gating, then `RLC_GPM_UCODE_ADDR` = 0x2000, write every payload dword to
  `RLC_GPM_UCODE_DATA`, `RLC_GPM_UCODE_ADDR` = RLC firmware version. Start: `RLC_ENABLE_F32` = 1, wait 50 µs; dGPUs then enable the
  GUI-idle interrupt and wait 50 µs. RLC reset: `GRBM_SOFT_RESET.SOFT_RESET_RLC` 1, 50 µs, 0, 50 µs.
- Gfx CP: halt (`CP_ME_CNTL` with all invalidate, reset and halt bits set, 50 µs). For PFP, CE and ME: ADDR = 0, write the payload
  dwords to DATA, ADDR = firmware version (ME uses `CP_ME_RAM_WADDR` / `CP_ME_RAM_DATA`).
- MEC: halt (`CP_MEC_CNTL` with invalidate, all pipe resets and both halts). `CP_CPC_IC_BASE_CNTL` VMID 0, CACHE_POLICY 0;
  `CP_CPC_IC_BASE_LO` = MEC image address & 0xFFFFF000, `HI` = bits 63:32; `CP_MEC_ME1_UCODE_ADDR` = jt_offset, write jt_size
  dwords taken from payload + jt_offset to `CP_MEC_ME1_UCODE_DATA`, `ADDR` = firmware version. MEC2 uses the same image.
- Under PSP loading none of this is done; the engines are only un-halted.

**RLC safe mode.** Only when the RLC runs (`RLC_ENABLE_F32` = 1). Enter: write `RLC_SAFE_MODE` = CMD | (1 << 1) and poll until CMD
reads 0 (1 µs steps, `usec_timeout`). Leave: write `RLC_SAFE_MODE` = CMD. The driver enters it only when CGCG, MGCG or 3D-CGCG is
supported.

**CP jump-table buffer (GFX9/10 RLC).** The RLC keeps a copy of the CE, PFP, ME, MEC and MEC2 jump tables, concatenated in that
order, each jt_size dwords taken from its file at jt_offset.

**RLC backdoor autoload TOC (GC 10 to 12).** The TOC file is a list of entries, at most 64; version 1 entries are 16 bytes,
version 2 entries 8 bytes:

| Dword | Version 1 (GC 10, GC 11) | Version 2 (GC 12) |
|---|---|---|
| 0 | offset 24:0, id 31:25 | offset 24:0, id 31:25 |
| 1 | load_at_boot 0, vddgfx 1, reset 2, mem_dest 4:3, vfflr 8:5, direct 9, save_vddgfx 10, save_vfflr 11, signed 13, size 31:14 | mem_dest 4:3, vfflr 8:5, size_x16 12, size 31:14 |
| 2 | indirect address register 15:0, index 31:16 | none (the entry ends after dword 1) |
| 3 | indirect data register 15:0, start offset 31:16 | none |

The driver walks the TOC until an entry has id 0 (invalid); GC 10 and 11 also stop at an id at or above the chip's
firmware-ID count, while the GC 12 walk has no upper check (a new driver should add one). For each id it records a byte offset
and size:

| GC | Entry | Offset unit | Size unit | Autoload buffer |
|---|---|---|---|---|
| 10 | v1 | dwords (x 4 bytes) | dwords | page aligned; the CP images (CE, PFP, ME, MEC, MES) have their offset rounded up to a page |
| 11 | v1 | dwords | dwords | GTT, 64 KiB aligned |
| 12 | v2 | units of 8 dwords (x 32 bytes) | dwords, or 1024-dword units when size_x16 is set | VRAM, 64 KiB aligned, at least 23 MiB |

The driver copies each image into the autoload buffer at the TOC entry's offset for its ID
([FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md) sections 16 to 18). The buffer is at least the sum of the image sizes, at
least the last ID's offset plus size, and on GC 12 at least 23 MiB. The TOC itself is copied in as the RLC TOC image, and the
copy is then patched:

- GC 11: a 64-bit mask with bit 0 always set and bit n set for every loaded firmware ID is written into the last 8 bytes of the
  TOC image.
- GC 12: the dword two before the end of the TOC image is set to (165 << 24) | 1.

The start sequence (RLC bootload registers, IMU) is in [Navi1x.md](Navi1x.md), [Navi3x.md](Navi3x.md) and
[Navi4x.md](Navi4x.md).

### 8.8 SMU firmware

- SMC v1.0 header: `ucode_start_addr` is where the image runs (SMU 7). The PSP loads the payload for SMU 9 and later
  (LOAD_IP_FW type SMU = 18).
- Power-play table inside the SMU file: header v2.0 gives one table (ppt_offset/size from the file start); v2.1 gives an array of
  `pptable_count` entries {id, offset, size} at `pptable_entry_offset`; pick the entry whose id equals the pptable ID (module
  parameter, else the VBIOS boot value; ID 0 means "use the VBIOS table"). Reject offsets or sizes outside the file. Only header
  major 2 carries tables.
- With SCPM (secure power management) the PSP gets the chosen power-play table as microcode ID PPTABLE (type PPTABLE 40) and the
  driver must not upload it; 13.0.0, 13.0.7 and 13.0.10 never do this.

### 8.9 Trusted applications

LOAD_TA (1, or LOAD_ASD 4 for the ASD) body: TA image address low/high (the image is copied into the 1 MiB private buffer first),
image length, shared-buffer address low/high, shared-buffer length (16 KiB; 0 for the ASD). The response session ID identifies the
TA. INVOKE_CMD (3): session ID, TA command ID (the TA reads and writes the shared buffer). UNLOAD_TA (2): session ID.

- **RAS TA.** Shared buffer: command ID, response ID, RAS status, interface version, input union (1 KiB), output union. Commands 0
  to 5 (enable, disable, trigger error, query address, ...; [FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md) sections 19 to
  22). Status codes 0xA001 to 0xA01A. On init the driver may set the GECC boot configuration through BOOT_CFG (0x22; sub-command
  1 set, 2 get, 3 invalidate; feature bit GECC = 1).
- **XGMI TA.** Commands 0x0 to 0x4, 0xB, 0xC (initialise, get node ID, get hive ID, get topology, set topology, ...).
- **RAP TA.** Command 1 initialise, 2 validate L0.
- **Secure display TA.** Commands 1 to 3; the query command returns 0xAB when the TA is present.
- **HDCP and DTM TAs** serve the display driver ([DisplayCore.md](DisplayCore.md)).

### 8.10 Bootloader commands

`C2PMSG_35` values: SYSDRV 0x10000, SOSDRV 0x20000, KEY_DATABASE 0x80000, SOCDRV 0xB0000, DBGDRV 0xC0000, INTFDRV 0xD0000,
RASDRV 0xE0000, IPKEYMGRDRV 0xF0000, DRAM long train 0x100000, DRAM short train 0x200000, SPL table 0x10000000, SPDMDRV
0x20000000 (also in [FirmwarePspSmu.Enums.md](FirmwarePspSmu.Enums.md) section 7).

### 8.11 Memory training (GDDR6 dGPUs)

The PSP trains the memory on request; the driver supplies a host-to-PSP / PSP-to-host data area near the top of VRAM.

- Command: `C2PMSG_36` = offset of the training data >> 20, `C2PMSG_35` = command (long or short train); wait for bit 31, at most
  3 s in total.
- Operations: LONG 1, SAVE 2, RESTORE 4, SHORT 8. Rules: SHORT implies RESTORE; RESTORE without a valid cache signature
  (0x54534942) implies SAVE; a valid PSP-to-host header whose cache does not match implies SAVE; SAVE without a valid header implies
  LONG; LONG clears SHORT and sets SAVE.
- GDDR6 data: 0x1000 bytes at offset 0x8000. The memory BIST overwrites the lowest 0x2000000 bytes of VRAM; save and restore them.

### 8.12 Other PSP services

- **Runtime database** (dGPU only; skipped on APUs and on 13.0.6, 13.0.12, 13.0.14 and 13.0.15): at VRAM size - 0x100000
  (15.0.3: discovery offset + 0x10000). Header (4 bytes): cookie 0x0ED5, version 0x0100. The directory follows the header: u16
  entry count (must be below 0x40), then entries {u32 type, u16 offset, u16 size}. Entry types: 1 test, 2 mGPU common, 3 WAFL,
  4 XGMI, 5 boot configuration (8 bytes: u32 bitmask with bit 0 GECC and bit 1 two-stage DRAM training, u32 reserved), 6 power-play
  table error status, used as the SCPM status (4 bytes: 0 disabled, 1 enabled, 2 enabled with an SCPM error; any non-zero value
  turns SCPM handling on, section 8.8). If no valid boot-configuration entry is found (no database, bad cookie or version, or no
  type-5 entry), or the entry has the two-stage DRAM training bit, the driver enables memory training and runs a cold-boot
  (long) training at software init, before the 1 MiB private buffer is allocated (section 8.11).
- **USB-C PD firmware** (11.0.0, 11.0.7 dGPU): `C2PMSG_36` = image address >> 20, wait for `C2PMSG_35` bit 31, `C2PMSG_35` =
  0x480 << 16; poll every 1 s for up to 240 s; bits 15:0 non-zero = failure. Version: `C2PMSG_35` = 0x2000000, wait, read
  `C2PMSG_36`.
- **SPI ROM (IFWI) update** (13.0.0/7/10/12/15, 14.0.2/3): wait for `C2PMSG_115` bit 31; `C2PMSG_116` = address low, execute
  command 2; address high, command 3; then command 4 (update flash). Execute = `C2PMSG_115` = command << 16, `C2PMSG_73` = 1, wait
  for bit 31 (commands 4 and 0x11: polled up to 60 s; the others: one basic wait), then status bits 15:0 must be 0. Dump
  commands 0xF (address low), 0x10 (address high), 0x11 (read the flash image).
- **Mode-1 reset through the PSP** (v3.1, v11, v12): wait for `C2PMSG_64 & 0x8000FFFF == 0x80000000` (sOS ready), write
  `C2PMSG_64` = 0x70000 (MODE1_RST), sleep 500 ms. v3.1 then waits for `C2PMSG_33` bit 31 (mask 0x80000000), v12 for
  `C2PMSG_33 & 0x8000FFFF == 0x80000000`; v11 does no further wait. v10 reports "not supported"; v13 and later have no PSP
  mode-1 entry and reset through the SMU (section 15.9).
- **Fatal-error quirk (13.0.10):** `C2PMSG_67` += 0x10, then sleep 1000 ms.
- **sOS reload** (13.0.2, 13.0.6, 13.0.14): reload when the container's sOS version differs from `C2PMSG_58`.
- **13.0.6 auxiliary sOS:** needed when `MP1_PUB_SCRATCH0` < 0x557300 (PMFW 85.115.0).
- **TOS unload wait** (v11, S3/S4 on dGPU): read `C2PMSG_81`, sleep 1 to 2 ms, read again; equal twice means done; up to 20 tries.
- **SMU reload check** (v3.1): SMN 0x3010028 | 0x03B00000, bit 0 (v11/v12: 0x3010024).

---

## 9. Memory management

Not applicable beyond the buffers in section 4. Firmware buffers use GPU addresses in the GART or VRAM aperture, never user VMIDs
(VMID 0 in ring frames and instruction-cache base registers). See [AmdgpuCore.md](AmdgpuCore.md).

## 10. Command submission

Not applicable; the PSP ring (section 6.4) is the only ring here. Engine rings are in the family documents and
[AmdgpuCore.md](AmdgpuCore.md).

## 11. Rendering and compute state

Not applicable. Firmware feature versions that gate user-visible features are listed in the family documents.

## 12. Display

Not applicable. DMCU/DMCUB firmware is in [DisplayCore.md](DisplayCore.md); the display driver tells the SMU about display
configuration (minimum DCEF clock, watermarks table, `DALNotPresent`, display count).

## 13. Video and other engines

Not applicable. VCN/JPEG/VPE power-up and power-down are SMU messages (`PowerUpVcn`, `PowerDownVcn`, `PowerUpJpeg`, ...; numbers in
[FirmwarePspSmu.SmuMessages.md](FirmwarePspSmu.SmuMessages.md)); firmware loading is in [VideoCodecs.md](VideoCodecs.md).

---

## 14. Interrupts

### 14.1 Sources

| IH client | Source ID | Meaning | Action |
|---|---|---|---|
| THM | 0 | temperature rose above `DIG_THERM_INTH` | software CTF check 50 ms later (below) |
| THM | 1 | temperature fell below `DIG_THERM_INTL` | log |
| ROM_SMUIO | 83 | hardware critical temperature (GPIO 19) | orderly power-off of the system |
| MP1 | 0xFE | PMFW to driver software interrupt | ack, then dispatch on the context ID |
| MP0 (15.0.8) | 0xFF | PSP to driver software interrupt | ack, then dispatch on the event (section 14.3) |

**Software CTF check.** 50 ms after the THM high-threshold interrupt the driver reads the hotspot temperature (the sensor reports
millidegrees; divide by 1000). If it is below the software shutdown temperature the event is dropped as a spike; otherwise the
driver starts an orderly system power-off. The extra delay filters out short spikes that the PMFW recovers from.

MP1 context IDs (first source-data dword): 2 BACO, 3 switched to AC, 4 switched to DC, 5 audio D0, 6 audio D3, 7 thermal throttling,
8 fan abnormal, 9 fan recovery.

### 14.2 Enable and acknowledge (SMU 13 example)

Enable:

1. Thermal: compute low = max(0, minimum of the thermal range in °C) and high = min(255, software shutdown temperature).
   `THM_THERMAL_INT_CTRL`: MAX_IH_CREDIT = 5, THERM_IH_HW_ENA = 1, THERM_INTH_MASK = 0, THERM_INTL_MASK = 0, DIG_THERM_INTH = high,
   DIG_THERM_INTL = low, THERM_TRIGGER_MASK = 0. `THM_THERMAL_INT_ENA` = INTH_CLR | INTL_CLR | TRIGGER_CLR (bits 3, 4, 5).
2. MP1: `MP1_SMN_IH_SW_INT` ID = 0xFE, VALID = 0; `MP1_SMN_IH_SW_INT_CTRL.INT_MASK` = 0.
3. If the board's AC/DC change is signalled by GPIO and the AC/DC feature is enabled, send `AllowIHHostInterrupt` (SMU 13, 14
   and 15).

Disable: `THERM_INTH_MASK` = `THERM_INTL_MASK` = 1, `THM_THERMAL_INT_ENA` = 0, `MP1_SMN_IH_SW_INT_CTRL.INT_MASK` = 1.

Acknowledge an MP1 interrupt: set `MP1_SMN_IH_SW_INT_CTRL.INT_ACK` = 1. After AC/DC context 3 or 4 the driver sends
`ReenableAcDcInterrupt`. Fan abnormal (8): lower `DIG_THERM_INTH` to (software shutdown + offset, at most 255); fan recovery (9):
restore it to the software shutdown temperature.

### 14.3 PSP interrupt (MP0 15.0.8)

Registers: `MPASP_SMN_IH_SW_INT` (MP0 segment 1, offset 0x141) and `MPASP_SMN_IH_SW_INT_CTRL` (0x142). The interrupt arrives
on the MP0 IH client with source ID 0xFF.

Enable: `MPASP_SMN_IH_SW_INT` ID = 0xFE, VALID = 0; `MPASP_SMN_IH_SW_INT_CTRL.INT_MASK` = 0. Acknowledge: `INT_ACK` = 1.

Events (first source-data dword): 0x01000001 = UAL configuration update, 0x01000002 = UAL pause, 0x01000003 = UAL resume
(UAL commands from the PSP to the driver). Bits 31:24 are the category (0x01 command, 0x02 notification), bits 7:0 the command
ID within the category.

---

## 15. Power, clocks, thermal, reset

### 15.1 Feature masks the driver uses

Power-play feature mask (driver-side policy, module parameter `ppfeaturemask`):

| Bit | Feature | Bit | Feature |
|---|---|---|---|
| 0x1 | SCLK DPM | 0x800 | overdrive fuzzy fan control |
| 0x2 | MCLK DPM | 0x1000 | SOCCLK DPM |
| 0x4 | PCIe DPM | 0x2000 | DCEFCLK DPM |
| 0x8 | SCLK deep sleep | 0x4000 | overdrive |
| 0x10 | power containment | 0x8000 | GFXOFF |
| 0x20 | UVD handshake | 0x10000 | ACG |
| 0x40 | SMC voltage control | 0x20000 | stutter mode |
| 0x80 | VBI time support | 0x40000 | AVFS |
| 0x100 | ULV | 0x80000 | GFX DCS |
| 0x200 | GFX clock gating through the SMU | | |
| 0x400 | clock stretch | | |

Clock-gating support flags (per chip, decide which gating the driver turns on): GFX_MGCG 0, GFX_MGLS 1, GFX_CGCG 2, GFX_CGLS 3,
GFX_CGTS 4, GFX_CGTS_LS 5, GFX_CP_LS 6, GFX_RLC_LS 7, MC_LS 8, MC_MGCG 9, SDMA_LS 10, SDMA_MGCG 11, BIF_LS 12, UVD_MGCG 13,
VCE_MGCG 14, HDP_LS 15, HDP_MGCG 16, ROM_MGCG 17, DRM_LS 18, BIF_MGCG 19, GFX_3D_CGCG 20, GFX_3D_CGLS 21, DRM_MGCG 22, DF_MGCG 23,
VCN_MGCG 24, HDP_DS 25, HDP_SD 26, IH_CG 27, ATHUB_LS 28, ATHUB_MGCG 29, JPEG_MGCG 30, GFX_FGCG 31, REPEATER_FGCG 32,
GFX_PERF_CLK 33 (bit numbers).

Power-gating support flags: GFX_PG 0, GFX_SMG 1, GFX_DMG 2, UVD 3, VCE 4, CP 5, GDS 6, RLC_SMU_HS 7, SDMA 8, ACP 9, SAMU 10,
GFX_QUICK_MG 11, GFX_PIPELINE 12, MMHUB 13, VCN 14, VCN_DPG 15, ATHUB 16, JPEG 17, IH_SRAM_PG 18, JPEG_DPG 19.

The register-level gating sequences are per block and per generation; they are in the family documents:
[SouthernSeaIslands.md](SouthernSeaIslands.md) 15.1 to 15.3, [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md) 15.2 to
15.4, [Vega.md](Vega.md) 15.2 and 15.3, [Navi1x.md](Navi1x.md) 15.3 and 15.4, [Navi2x.md](Navi2x.md) 15.3 and 15.4,
[Navi3x.md](Navi3x.md) 15.3, [Navi4x.md](Navi4x.md) 15.1 and 15.2.

### 15.2 SMU features

The PMFW has a 64-bit feature mask; bit numbers are chip-specific ([FirmwarePspSmu.SwsmuMaps.md](FirmwarePspSmu.SwsmuMaps.md)).

- Read: if the chip has `GetEnabledSmuFeatures`, send it with argument 0 (low 32 bits) and 1 (high 32 bits); otherwise
  `GetEnabledSmuFeaturesHigh` and `GetEnabledSmuFeaturesLow`.
- Enable / disable: `EnableSmuFeaturesLow` (bits 31:0), then `EnableSmuFeaturesHigh` (bits 63:32); likewise `Disable...`.
- All: `EnableAllSmuFeatures` / `DisableAllSmuFeatures` (not permitted with SCPM).
- Disable all but one (BACO kept for BACO-based resets): disable mask = all ones without that bit.

### 15.3 DPM controls (SMU 13 encoding; 11 and 14 use the same layout)

| Operation | Message | Argument |
|---|---|---|
| level count, fine-grained flag | `GetDpmFreqByIndex` | (clock ID << 16) \| 0xFF; result bit 31 = fine-grained, bits 30:0 = count |
| frequency of a level | `GetDpmFreqByIndex` | (clock ID << 16) \| level; result & 0x7FFFFFFF in MHz |
| maximum / minimum | `GetMaxDpmFreq` (`GetDcModeMaxDpmFreq` on DC) / `GetMinDpmFreq` | clock ID << 16 |
| soft max | `SetSoftMaxByFreq` | (clock ID << 16) \| MHz, MHz + 1 on SMU 13 (rounding); 0xFFFF = automatic |
| soft min | `SetSoftMinByFreq` | (clock ID << 16) \| MHz; 0 = automatic |
| hard min / max | `SetHardMinByFreq` / `SetHardMaxByFreq` | (clock ID << 16) \| MHz (SMU 11, 14, 15 common code; max sent first) |
| power limit, SMU 11 | `SetPptLimit` / `GetPptLimit` | (controller 0 << 24) \| (power source << 16) \| watts (15:0); get: same without watts |
| power limit, SMU 13 / 14 | `SetPptLimit` / `GetPptLimit` | set: watts; get: power source << 16 |
| power source | `NotifyPowerSource` | chip power-source index (AC/DC) |
| workload profile | `SetWorkloadMask` | bit n set for each chip workload index n mapped from the requested generic profiles |
| XGMI power state | `SetXgmiMode` | 1 = D0, 0 = D3 |

When a clock's DPM feature is off, the boot frequency from the VBIOS (in 10 kHz units, divided by 100) is reported instead. Clock
IDs, power-source and workload indices: [FirmwarePspSmu.SwsmuMaps.md](FirmwarePspSmu.SwsmuMaps.md). SMU 7 DPM is programmed through
the DPM table in SMC RAM plus level-mask messages; see [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md) section 15. The
APU back ends use their own messages for clock limits (15.3.2), and overdrive and workload profiles differ per back end (15.3.1).

#### 15.3.1 Workload profiles and overdrive per back end

**Workload profile.** The driver maps each generic profile (bootup default, 3D fullscreen, power saving, video, VR, compute,
custom, window 3D) to the chip's workload bit ([FirmwarePspSmu.SwsmuMaps.md](FirmwarePspSmu.SwsmuMaps.md)); the back-end mask is
the OR of `1 << bit` over the requested profiles.

- dGPUs (Navi 1x, Sienna Cichlid class, Arcturus, 13.0.0, 13.0.7, 14.0.2): send `SetWorkloadMask` with the back-end mask. Arcturus
  refuses the custom profile on SMU firmware < 0x360D00 (the other profiles are accepted).
- 13.0.0 with the compute profile: also set the power-saving bit when MP1 13.0.0 firmware is 0x004E6601 or >= 0x004E7300, or MP1
  13.0.10 firmware is >= 0x00504500.
- 14.0.2: with the compute profile, deep sleep is turned off (`DeepSleep` feature control); turned back on otherwise.
- APUs (Renoir, Van Gogh, Raven/smu10): send `ActiveProcessNotify` with the back-end mask. smu10 disallows GFXOFF around a change
  to a non-zero workload.

**Custom profile coefficients.** For the custom profile the driver edits the activity-monitor table of the custom workload:

1. Read the table with `TransferTableSmu2Dram`, argument `(WORKLOAD_PPLIB_CUSTOM_BIT << 16) | TABLE_ACTIVITY_MONITOR_COEFF`.
2. Write the user's values into the fields below for the selected clock.
3. Write the table back with `TransferTableDram2Smu` and the same argument.
4. Send `SetWorkloadMask` with the mask that includes the custom bit.

The user input per clock is a list whose first value says whether that clock's parameters are given; the rest go in order into
the activity-monitor fields of that clock (field names as in the table structures of the table companions, prefixed by the clock,
for example `Gfx_FPS`):

| Back end | Values per clock | Clocks | Fields after the "given" flag, in order |
|---|---|---|---|
| Navi 1x | 10 | Gfx, Soc, Mem | FPS, MinFreqStep, MinActiveFreqType, MinActiveFreq, BoosterFreqType, BoosterFreq, PD_Data_limit_c, PD_Data_error_coeff, PD_Data_error_rate_coeff |
| Sienna Cichlid class | 10 | Gfx, Fclk, Mem | as Navi 1x |
| Arcturus | 10 | Gfx, Mem (UCLK) | FPS, UseRlcBusy, MinActiveFreqType, MinActiveFreq, BoosterFreqType, BoosterFreq, PD_Data_limit_c, PD_Data_error_coeff, PD_Data_error_rate_coeff |
| 13.0.0, 14.0.2 | 9 | Gfx, Fclk | FPS, MinActiveFreqType, MinActiveFreq, BoosterFreqType, BoosterFreq, PD_Data_limit_c, PD_Data_error_coeff, PD_Data_error_rate_coeff |
| 13.0.7 | 8 | Gfx, Fclk | ActiveHystLimit, IdleHystLimit, FPS, MinActiveFreqType, BoosterFreqType, MinActiveFreq, BoosterFreq |

**Overdrive, Navi 1x and Sienna Cichlid class.** The overdrive table (`TABLE_OVERDRIVE`) is read at init (not on resume) into a
boot copy and a user copy.

- Edits: graphics clock minimum and maximum (`GfxclkFmin`, `GfxclkFmax`), memory maximum (`UclkFmax`); each checked against the
  PPTable OD limits.
- Navi 1x also has a three-point voltage curve: `GfxclkFreq1..3` and `GfxclkVolt1..3`; the voltage field holds mV × 4. With no
  user voltage the driver asks the firmware for the default: `GetVoltageByDpm` with `(PPCLK_GFXCLK << 16) | MHz`.
- Sienna Cichlid class adds `UclkFmin` and `VddGfxOffset` (signed 16-bit mV); on 11.0.7 the offset needs SMU firmware
  >= 0x003A2900.
- Commit: upload the table with `TransferTableDram2Smu` only if it differs from what was last sent.

**Overdrive, 13.0.0, 13.0.7, 14.0.2.** The overdrive table starts with a `FeatureCtrlMask`; the firmware applies only the parts
whose bit is set. Bits on 13.0.0/13.0.7: GFX_VF_CURVE 0, PPT 2, FAN_CURVE 3, GFXCLK 7, UCLK 8, ZERO_FAN 9, TEMPERATURE 10; 14.0.2
uses the `PP_OD_FEATURE_*_BIT` numbers of its own header (table companion).

1. Init: read the table into the boot copy and the user copy, with the mask cleared.
2. Limits: from the PPTable, `SkuTable.OverDriveLimitsMin` and `OverDriveLimitsBasicMax`. A feature is offered when its bit is set
   in `OverDriveLimitsBasicMax.FeatureCtrlMask`; the fan curve also needs non-zero temperature and PWM limits.
3. Commit: build the mask as the OR of the mask last committed and the bits each edit since then set (every edit sets the bit of its
   feature), keep only the features offered (step 2), then clear the bit of each feature whose fields equal the boot copy (GFXCLK:
   `GfxclkFmin`/`Fmax`; UCLK: `UclkFmin`/`Fmax`; GFX_VF_CURVE: `VoltageOffsetPerZoneBoundary`; FAN_CURVE and ZERO_FAN: their fan
   fields; PPT: cleared when `Ppt` is 0). Upload when the bytes from `VoltageOffsetPerZoneBoundary` to the end differ from what was
   sent, or the mask changed. Then clear `FeatureCtrlMask` in both local copies.
4. Resume: upload the user copy again.

**Overdrive, APUs.** No table; the commit sends clock limits:

- Renoir, Van Gogh, Yellow Carp, 13.0.4, 13.0.5, 14.0.0, Raven: `SetHardMinGfxClk` (minimum MHz), then `SetSoftMaxGfxClk`
  (maximum MHz). 15.0.0 uses `SetSoftMinGfxclk` for the minimum.
- Van Gogh also sets per-core CPU limits with `SetSoftMinCclk` / `SetSoftMaxCclk`, argument `(core << 20) | MHz`, on firmware
  >= 0x43F1B00, and only in the manual performance level.
- Cyan Skillfish: `RequestGfxclk` (MHz, 1000 to 2000). Voltage: `ForceGfxVid` with VID = (1550 - mV) × 160 / 1000 for 700 to
  1129 mV; the special value 5118 means "no override" and sends `UnforceGfxVid`.
- Aldebaran: the common soft range (`SetSoftMinByFreq` / `SetSoftMaxByFreq`, `(clock id << 16) | MHz`).
- 13.0.6 class and 15.0.8: `SetSoftMinGfxclk` / `SetSoftMaxGfxClk`, plus maximum UCLK and FCLK.

#### 15.3.2 APU clock-limit messages

The APU back ends do not use `SetSoftMinByFreq` / `SetSoftMaxByFreq`. Per clock (argument = MHz unless noted):

| Back end | GFXCLK min / max | FCLK min / max | SOCCLK min / max | VCLK, DCLK min / max |
|---|---|---|---|---|
| Renoir | `SetHardMinGfxClk` / `SetSoftMaxGfxClk` | `SetHardMinFclkByFreq` / `SetSoftMaxFclkByFreq` (also for MCLK and UCLK) | `SetHardMinSocclkByFreq` / `SetSoftMaxSocclkByFreq` | VCLK only: `SetHardMinVcn` / `SetSoftMaxVcn`, MHz unshifted (no DCLK limit) |
| Van Gogh | `SetHardMinGfxClk` / `SetSoftMaxGfxClk` | `SetHardMinFclkByFreq` / `SetSoftMaxFclkByFreq` | `SetHardMinSocclkByFreq` / `SetSoftMaxSocclkByFreq` | `SetHardMinVcn` / `SetSoftMaxVcn`: VCLK as MHz << 16, DCLK as MHz |
| Yellow Carp, 13.0.4 | `SetHardMinGfxClk` / `SetSoftMaxGfxClk` | `SetHardMinFclkByFreq` / `SetSoftMaxFclkByFreq` | `SetHardMinSocclkByFreq` / `SetSoftMaxSocclkByFreq` | `SetHardMinVcn` / `SetSoftMaxVcn`: VCLK as MHz << 16, DCLK as MHz |
| 13.0.5 | `SetHardMinGfxClk` / `SetSoftMaxGfxClk` | — | — | as Yellow Carp |
| 14.0.0 | `SetSoftMinGfxclk` / `SetSoftMaxGfxClk` | `SetHardMinFclkByFreq` / `SetSoftMaxFclkByFreq` | `SetHardMinSocclkByFreq` / `SetSoftMaxSocclkByFreq` | instance 0: `SetHardMinVcn0` / `SetSoftMaxVcn0`; instance 1: `...Vcn1`; ISP: `SetHardMinIspiclkByFreq`, `SetHardMinIspxclkByFreq` (min only) |
| 15.0.0 | `SetSoftMinGfxclk` / `SetSoftMaxGfxClk` | `SetSoftMinFclk` / `SetSoftMaxFclkByFreq` | `SetSoftMinSocclkByFreq` / `SetSoftMaxSocclkByFreq` | `SetSoftMinVcn` / `SetSoftMaxVcn` |

14.0.0 and 15.0.0 send VCLK and DCLK limits unshifted, both through the same message pair. 14.0.0 skips a message
whose value is 0; the others always send minimum then maximum. Message numbers per chip:
[FirmwarePspSmu.SmuMessages.md](FirmwarePspSmu.SmuMessages.md).

#### 15.3.3 Kaveri, Kabini, Mullins (legacy DPM, SMU 7 fusion)

These APUs use the SMU 7 big-endian SMC RAM (`SMU7_Fusion_DpmTable`, 788 bytes, and the fusion `SMU7_SoftRegisters`, from
`smu7_fusion.h`; their layouts are in [SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md) section 4, and the graphics-level
computation also in [SouthernSeaIslands.Dpm.md](SouthernSeaIslands.Dpm.md) section 3) and the legacy message set.

**Access** (registers in the SMU 7.0.0 block, `smu_7_0_0_d.h`):

| Register | MMIO dword | Use |
|---|---|---|
| `SMC_IND_INDEX_0` / `SMC_IND_DATA_0` | 0x80 / 0x81 | SMC RAM and SMC-space register access (index = byte address) |
| `SMC_IND_ACCESS_CNTL` | 0x90 | bit 0 `AUTO_INCREMENT_IND_0` |
| `SMC_MESSAGE_0` | 0x94 | message |
| `SMC_RESP_0` | 0x95 | response |
| `SMC_MSG_ARG_0` | 0xA4 | argument |

SMC-space registers used: `SMC_SYSCON_MSG_ARG_0` 0x80000068 (result of a query message), `GENERAL_PWRMGT` 0xC0200000 (bit 0
`GLOBAL_PWRMGT_EN`), `SCLK_PWRMGT_CNTL` 0xC0200008 (bit 4 `RESET_BUSY_CNT`, bit 5 `RESET_SCLK_CNT`, bit 21 `DYNAMIC_PM_EN`),
`TARGET_AND_CURRENT_PROFILE_INDEX` 0xC0200014 (bits 20:16 current SCLK level), `SMU_VOLTAGE_STATUS` 0xC0200094 (bits 8:1 current
voltage level), `CG_FREQ_TRAN_VOTING_0` 0xC02001A8, `CG_THERMAL_INT_CTRL` 0xC2100028 (bits 7:0 `DIG_THERM_INTH`, 15:8
`DIG_THERM_INTL`), `NB_DPM_CONFIG_1` 0x3F9E8 (bits 7:0 `Dpm0PgNbPsLo`, 15:8 `Dpm0PgNbPsHi`, 23:16 `DpmXNbPsLo`, 31:24 `DpmXNbPsHi`).

**Message:** write the argument to `SMC_MSG_ARG_0` (for messages with one), write the message to `SMC_MESSAGE_0` (no wait and no
response clear first), poll `SMC_RESP_0` every 1 µs until non-zero; 0xFF and 0xFE are failures, 1 is OK (the driver treats any other
value, a timeout's 0 included, as success; a new driver should not). SMC RAM is accessed one dword at a time with
`AUTO_INCREMENT_IND_0` cleared, at dword-aligned addresses only. The enabled SCLK level mask is the result of
`SCLKDPM_GetEnabledMask` read from `SMC_SYSCON_MSG_ARG_0`.

**SMC RAM copy:** big-endian; the RAM ends at 0x40000. Unaligned starts and ends are handled by read-modify-write of the
containing dword. The firmware header is at 0x20000 (as SMU 7, section 7.4): read `DpmTable` (offset 0x34) and `SoftRegisters`
(0x30).

Message numbers (`legacy-dpm/ppsmc.h`):

| Message | Number | Message | Number |
|---|---|---|---|
| DPM_ForceState | 0x104 | SCLKDPM_SetEnabledMask | 0x145 |
| VCEPowerOFF / ON | 0x10E / 0x10F | DPM_Enable / Disable | 0x14E / 0x14F |
| EnableBAPM / DisableBAPM | 0x120 / 0x121 | UVDDPM_Enable / Disable | 0x154 / 0x155 |
| UVDDPM_SetEnabledMask | 0x12D | SAMUDPM_Enable / Disable | 0x156 / 0x157 |
| VCEDPM_SetEnabledMask | 0x12E | ACPDPM_Enable / Disable | 0x158 / 0x159 |
| ACPDPM_SetEnabledMask | 0x12F | VCEDPM_Enable / Disable | 0x15A / 0x15B |
| SAMUDPM_SetEnabledMask | 0x130 | SCLKDPM_GetEnabledMask | 0x162 |
| ACPPowerOFF / ON | 0x137 / 0x138 | SCLKDPM_FreezeLevel / UnfreezeLevel | 0x189 / 0x18A |
| SAMPowerOFF / ON | 0x139 / 0x13A | NoForcedLevel | 0x41 |
| NBDPM_Enable / Disable | 0x140 / 0x141 | EnableCac / DisableCac | 0x53 / 0x54 |
| UVDPowerOFF / ON | 0x60 / 0x61 | EnableULV / DisableULV | 0x62 / 0x63 |

**Platform data** (VBIOS `IntegratedSystemInfo`, content revision 8 required): boot SCLK, boot UMA clock, boot NB voltage index,
HTC temperature limit (0 means 203) and hysteresis (0 means 5), NB DPM enabled = `ulSystemConfig` bit 3, the four NB p-state memory
and N clocks, DFS bypass allowed (`ulGPUCapInfo` flag), the available SCLK list (SCLK-to-voltage map and 2-bit to 7-bit VID map).
VID to mV: 6200 - 25 × VID (7-bit). A 2-bit VID becomes 7-bit through the VDDC-on-SCLK dependency table entry of that index (last
entry if beyond), or, without that table, through the VID map. The UVD/VCE/SAMU/ACP dependency tables carry voltage indices and
are converted to voltages the same way at init.

**Defaults:** activity threshold 30 for each of the five levels, voltage drop 0, thermal range 90 to 120 °C, deep-sleep and
spread-spectrum divider index 5 for every power-play level when SCLK deep sleep is supported.

**Enable sequence:**

1. Read the firmware header (`DpmTable`, `SoftRegisters`).
2. Graphics levels: for each VDDC-on-SCLK dependency entry (stop at the first above the high-voltage limit, if one is set):
   `SclkFrequency` (10 kHz, big-endian), `SclkDid` = the post divider the VBIOS computes for that clock, `MinVddNb` (mV of the
   entry's voltage index), `AT` = activity threshold, `VoltageDownH` = voltage drop (0), `EnabledForThrottle` = 1, and with DFS
   bypass `ClkBypassCntl` (below). Then clear `EnabledForActivity` on every level and set it only on the boot level (the highest
   level whose clock equals the VBIOS boot SCLK, else level 0). Upload `GraphicsLevel[]` and `GraphicsDpmLevelCount`.
3. DFS bypass code (only when the VBIOS allows DFS bypass, else 0), for a clock within 2 MHz of one of these values (else 0):
   graphics levels 400 → 3, 300 → 2, 266 → 7, 200 → 6, 100 → 8; UVD (VCLK and DCLK), VCE and SAMU levels 400 → 3, 300 → 2,
   200 → 7, 150 → 6, 100 → 8. ACP levels have no bypass field.
4. UVD, VCE, SAMU, ACP levels from their dependency tables (frequency, minimum voltage, bypass, VBIOS post divider; UVD has VCLK
   and DCLK with their dividers), each with its level count and interval 1. UVD, VCE and SAMU levels stop at the first entry above
   the high-voltage limit (if one is set); ACP takes every entry.
5. `CG_FREQ_TRAN_VOTING_0` = 0x3FFFC100 (enable voting clients).
6. `SCLK_PWRMGT_CNTL`: clear `RESET_SCLK_CNT` and `RESET_BUSY_CNT`, set `DYNAMIC_PM_EN`.
7. In the DPM table: `GraphicsThermThrottleEnable` = 1, `GraphicsVoltageChangeEnable` = 1, `GraphicsInterval` = 1,
   `GraphicsBootLevel` = boot level.
8. `EnableULV`.
9. `GENERAL_PWRMGT.GLOBAL_PWRMGT_EN` = 1, then `DPM_Enable`.
10. DIDT: set or clear bit 0 (`DIDT_CTRL_EN`) of `DIDT_SQ_CTRL0`, `DIDT_DB_CTRL0`, `DIDT_TD_CTRL0`, `DIDT_TCP_CTRL0` (DIDT space)
    for the ramping capabilities present; the driver leaves them off by default. Then `EnableCac`.
11. ACP boot level 0xFF (unforced); `DisableBAPM`.
12. Thermal interrupt range: `DIG_THERM_INTH` = 49 + high °C, `DIG_THERM_INTL` = 49 + low °C.

Temperature: SMC register 0xC0300E0C / 8 - 49 °C.

**Changing the power state:**

1. BAPM: `EnableBAPM` on AC, `DisableBAPM` on battery.
2. Level rules: if VCE is active, raise every level to at least the VCE state's SCLK; minimum SCLK 100 MHz (10000 in 10 kHz); with
   the stable-power-state capability use 75 % of the maximum SCLK rounded down to a dependency entry; levels above the high-voltage
   limit are capped.
3. Valid range: lowest valid = the first graphics level whose clock is ≥ the state's lowest clock (or the last level);
   highest valid = the last level whose clock is ≤ the state's highest clock (or level 0). If lowest > highest, both become
   whichever of the two is closer to the request. With DFS bypass, write the boot level's `ClkBypassCntl` (or 0 when not needed)
   into that level in SMC RAM.
4. Deep-sleep divider per valid level (`DeepSleepDivId`): 0 without SCLK deep sleep or when SCLK < 10000; otherwise the largest
   i ≤ 5 with SCLK >> i ≥ 10000 (10 kHz units; the 800 floor is below it).
5. Per valid level: `GnbSlow` = 1, `ForceNbPs1` = 0, `UpH` = 0, `DisplayWatermark` = 1 on the highest valid level only.
   - Kabini/Mullins with NB DPM: if "force high" (maximum memory clock ≥ NB p-state 3 memory clock, three or more displays, or
     video active) `GnbSlow` = 0 on every valid level; otherwise `GnbSlow` = 0 on levels 1 to 4, and on battery `ForceNbPs1` = 1
     on level 0.
   - Kaveri with NB DPM on battery: on the lowest valid level `UpH` = 0x28, `GnbSlow` = 0, and `ForceNbPs1` = 1 if more than one
     level is valid.
6. State NB p-state indices (Kaveri only, written to `NB_DPM_CONFIG_1` when NB DPM is enabled): Dpm0PgNbPsLo / Hi / DpmXNbPsLo /
   Hi = 3, 0, 3, 0; with NB DPM, Lo = 2 if "force high" (as above, or NB PS3 disabled on battery) else 3, and Hi = 2.
7. Kabini / Mullins: force the lowest level (`SCLKDPM_GetEnabledMask`, then `DPM_ForceState` with the lowest set bit), set
   `EnabledForActivity` on the valid levels, upload the levels, `NoForcedLevel`, `SCLKDPM_SetEnabledMask` (bits lowest..highest
   valid), force lowest again, `NoForcedLevel`.
8. Kaveri: `SCLKDPM_FreezeLevel`, upload the levels, write `NB_DPM_CONFIG_1`, `SCLKDPM_UnfreezeLevel`,
   `SCLKDPM_SetEnabledMask`.
9. VCE: when VCE starts, write `VceBootLevel` (lowest VCE level whose clock is ≥ the requested one; last level with the stable
   power state) to SMC RAM, `VCEDPM_SetEnabledMask` with 1 << level when the stable power state is used, `VCEDPM_Enable`; when VCE
   stops, `VCEDPM_Disable`.
10. Kaveri: ACP boot level update (`ACPDPM_SetEnabledMask` with 1 << level when it changed, not with the stable power state).
11. With the low-SCLK notification capability, write `LowSclkInterruptT` (big-endian) to the DPM table.
12. `NBDPM_Enable` (Kaveri and Mullins; once, if NB DPM is enabled by policy).

**Engine power gating:** `UVDPowerOFF` / `ON`, `VCEPowerOFF` / `ON`, `SAMPowerOFF` / `ON`, `ACPPowerOFF` / `ON` (ACP not on
Kabini or Mullins). Ungate order: power message ON (when that block's power gating is supported), DPM update, then the engine's
own ungating; gate order: engine gated, `*DPM_Disable`, power message OFF. UVD DPM update: boot level = last UVD level, written
to `UvdBootLevel`; `UVDDPM_SetEnabledMask` with 0x1F, or 1 << boot level when UVD DPM is not supported or the stable power state
is used; then `UVDDPM_Enable`. SAMU and ACP: write the boot level into `SamuBootLevel` / `AcpBootLevel` of the DPM table (SMC RAM),
`*_SetEnabledMask` with 1 << boot level when the stable power state is used, then `*_Enable`; the reverse with `*_Disable` before
gating.

**Disable sequence:** `DisableBAPM`; on Mullins `NBDPM_Disable`; ungate ACP, SAMU, VCE, UVD; `DisableCac`; DIDT off;
`CG_FREQ_TRAN_VOTING_0` = 0; `DPM_Disable`; `DisableULV`; set `RESET_SCLK_CNT` and `RESET_BUSY_CNT` in `SCLK_PWRMGT_CNTL`.

Southern Islands DPM (`si_dpm.c`) belongs to the family document: the start-up order is in
[SouthernSeaIslands.md](SouthernSeaIslands.md) section 15.4, the SISLANDS SMC state-table, MC-register, CAC and fan-table layouts
and the SI message numbers in [SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md) sections 1 and 2, and the per-level
conversion, arbiter timing, SPLL table and ULV in [SouthernSeaIslands.Dpm.md](SouthernSeaIslands.Dpm.md) section 1. What that
document does not yet compute (the MC register table contents, CAC and leakage tables, DTE, TDP limits) is listed in section 19.

### 15.4 Temperature

- SOC15 dGPUs with swsmu: temperatures come from the metrics table.
- Powerplay Vega and SMU 7: `CG_MULT_THERMAL_STATUS.CTF_TEMP` (degrees C; on SMU 7, bit 9 of the field set means below range and
  the reading is reported as 255).
- `SMUSVI0_TEL_PLANE0.SVI0_PLANE0_VDDCOR` (bits 24:16) gives the graphics voltage VID on SMU 11 and SMU 13:
  mV = (6200 - 25 * VID) / 4. The register is SMUIO segment 0, offset 0x0004 on SMUIO 9.0, 11.0.0 and 13.0.2, and segment 1,
  offset 0x520E on SMUIO 10.0.2. The field is 9 bits wide, but the driver keeps only the low 8 bits.

### 15.5 Fan control (SOC15 THM registers; SMU 7 uses the indirect copies)

- Mode: automatic = the SMU's FAN_CONTROL feature enabled; manual = that feature disabled; "none" = 100 % PWM.
- Set PWM (0 to 255): disable FAN_CONTROL; duty100 = `CG_FDO_CTRL1.FMAX_DUTY100` (fail if 0); duty = pwm * duty100 / 255; write
  `CG_FDO_CTRL0.FDO_STATIC_DUTY` = duty; `CG_FDO_CTRL2.TMIN` = 0; `CG_FDO_CTRL2.FDO_PWM_MODE` = 1 (static).
- Set RPM: disable FAN_CONTROL; target period = 60 * 2500 * 10000 / (8 * rpm) (2500 = reference clock in 10 kHz units; rpm
  must be 1 to 2^32/8); `CG_TACH_CTRL.TARGET_PERIOD` = period; `FDO_PWM_MODE` = 5 (static RPM).
- Read PWM (SMU 11): `CG_THERMAL_STATUS.FDO_PWM_DUTY` * 255 / duty100.
- Read RPM (SMU 11): 2500 * 60 * 10000 / `CG_TACH_STATUS` (0 if the status is 0). From Sienna Cichlid on, fan readings come from
  the metrics table.
- Before Sienna Cichlid, 0 RPM is not reliably visible in the registers; the driver reports 0 if the user set 0.
- `CG_FDO_CTRL1` is only read (FMAX_DUTY100); the upper byte is undefined on THM 9.0 and 11.0.2 (section 5.5, section 19).

### 15.6 GFXOFF

The SMU may power off the graphics core when idle. Allowed with `AllowGfxOff`, forbidden with `DisallowGfxOff` (MP1 11.0.0/5/7/9/
11/12/13, 11.5.0, 11.5.2, 13.0.0/1/3/4/5/7/8/10/11; other chips manage it through their own back end or the RLC). Hold GFXOFF disallowed
while touching graphics registers from the CPU ([Navi3x.md](Navi3x.md)).

### 15.7 Thermal limits

The thermal range (minimum, hotspot and memory limits, software shutdown temperature) is read from the power-play table by the chip
back end; the driver only programs the THM interrupt thresholds (section 14.2) and reacts to them. The software shutdown handling is
scheduled 50 ms after a THM high interrupt.

### 15.8 BACO, BAMACO and D3 arming

BACO = bus active, chip off (used for runtime power-down and as a reset). BAMACO additionally keeps memory alive (MACO).

- **SMU 11 enter:** on 11.0.7/11/12/13 send `EnterBaco` with 0 (BACO) or 2 (BAMACO). On others: without RAS, set bit 31 of
  `THM_BACO_CNTL` (Arcturus: offset 0xA7) and send `EnterBaco` 0; with RAS send `EnterBaco` 1. Wait 10 ms.
- **SMU 11 exit:** `ExitBaco`; clear BIOS scratch registers 6 and 7; poll `THM_BACO_CNTL` bit 8 every 1 ms until clear (up to 100
  times).
- **SMU 13 enter:** `EnterBaco` with sequence 0 (BACO) or 2 (BAMACO), wait 10 ms. **Exit:** `ExitBaco`, clear BIOS scratch 6 and 7.
- **Runtime PM with audio active:** instead of entering directly, send `ArmD3` with the sequence (0 BACO, 1 MSR, 2 BAMACO, 3 ULPS);
  PMFW then performs the transition when the PCI device enters D3. On exit wait 10 ms and send `ArmD3` with 3 (ULPS).
- BACO is usable only when the platform supports it and, if the BACO feature exists, it is enabled.

### 15.9 Resets

| Reset | How | Wait |
|---|---|---|
| Mode 1 (whole GPU), PSP | `C2PMSG_64` = 0x70000 (v3.1, v11, v12; section 8.12) | 500 ms, then `C2PMSG_33` bit 31 on v3.1 and v12 |
| Mode 1, SMU 11 / 13 | `Mode1Reset` | 500 ms; MMIO is off-limits meanwhile |
| Mode 1, 13.0.0 / 13.0.10 / 14.0.2 / 14.0.3 | debug mailbox message 2; argument bit 16 = RAS fatal-error reset (13.0.0 PMFW >= 0x004E4D00, 13.0.10 >= 0x00501C00) | 500 ms (13.x), 1000 ms (14.0.2) |
| Mode 2 (graphics and multimedia only) | `GfxDeviceDriverReset` with 2 (13.0.6: sent asynchronously, wait 200 ms, restore PCI config space) | per chip |
| BACO reset | BACO enter then exit (15.8) | |
| After reset | `GfxDriverResetRecovery` waits for the PMFW (SMU 13) | |

Before unload, shutdown or reset tell the PMFW with `PrepareMp1ForUnload`, `PrepareMp1ForShutdown` or `PrepareMp1ForReset`.

### 15.10 Suspend and resume

Disabling DPM on suspend is skipped (PMFW handles it) on 13.0.0, 13.0.7, 13.0.10, 14.0.2, 14.0.3; on Navi 1x/2x while uploading a
custom power-play table; on 11.0.0/5/7/9 and 13.0.7 when entering BACO; on GC 11+ APUs for reset and S0ix; and on Van Gogh for
S0ix. Otherwise: with BACO in use keep only the BACO feature (15.2), else `DisableAllSmuFeatures` (not with SCPM). Then notify
the RLC state (Van Gogh) and stop the RLC on GC >= 9.4.2, except on APUs with an IMU and on SR-IOV VFs.

---

## 16. Quirks and workarounds

| Condition | Quirk |
|---|---|
| CI/VI kicker boards (1.3) | different SMC image |
| Polaris 10/11 soft-key | `_smc_sk.bin` when `SMU_FIRMWARE.SMU_SEL` = 0 |
| Polaris with AVFS fuse (SMU_EFUSE dword 49 bit 0) and AVFS in the feature mask | AVFS BTC at SMC start; BTC parameter > 1 needs a CP MEC halt (`CP_MEC_CNTL` = 0x50000000) and a full `GRBM_SOFT_RESET` pulse afterwards |
| Stoney | one SDMA and one MEC jump table: IDs remapped (8.6.2) |
| SMU 7 under SR-IOV | the 20-byte digest is excluded from image sizes; MEC_STORAGE entry added |
| Vega 10 0x687F rev C0/C1/C3 | `vega10_acg_smc.bin` |
| 0x744B rev 0, 0x7551 rev 0xC8 | kicker PSP and SMU images |
| MP0 13.0.2 without CPU XGMI | auxiliary sys/sOS images |
| MP0 13.0.6 with PMFW < 85.115.0 | auxiliary sOS |
| MP0 13.0.10 fatal error | `C2PMSG_67` += 0x10, wait 1 s |
| MP0 15.0.8 rev 0 | `_toc_1.bin` |
| 13.0.2 REG_LIST returns 0xFFFF0002 | already loaded, not an error |
| MP1 11 before Sienna Cichlid | 0 RPM read-back unreliable |
| MP1 13.0.6 class after a fatal RAS error | only RAS-priority SMU messages |
| v13 / v13.0.4 SPL stage | the driver sends the KDB image under the SPL command; with published firmware this matters only for MP0 13.0.0 and 13.0.7, whose containers carry a separate 672-byte SPL image (section 7.2) |
| Raven 1 SMU firmware < 0x1E45 | GFXOFF disabled (section 7.6) |
| Vega 10 0x687F rev C0/C1/C3 | driver-interface version not checked (section 7.6) |
| Vega 20 SMU firmware < 0x282100 | ECC feature disallowed; DF C-state control needs >= 0x283200 |
| Sienna Cichlid class, MP1 11.0.7 | overdrive `VddGfxOffset` needs SMU firmware >= 0x003A2900 (15.3.1) |
| Arcturus SMU firmware < 0x360D00 | custom power profile refused (15.3.1) |
| 13.0.0 compute profile | power-saving workload bit added on PMFW 0x004E6601, >= 0x004E7300 (13.0.0) or >= 0x00504500 (13.0.10) (15.3.1) |
| PSP v3.1 SMU reload | the SMU image is not reloaded while MP1 firmware flags (SMN 0x03B00000 \| 0x3010028) bit 0 is set |
| PSP v3.1 IH | VMC and UMC interrupts rerouted to IH ring 1 through the PSP before each ring create (section 6.3) |
| MP0 11.0.2 / 11.0.4 reset with RAS | `PrepareMp1ForUnload` before the SMU image is reloaded |
| Runtime PM with BACO or BAMACO | SMU and P2S images are not reloaded on resume (PMFW kept running) |
| PSP 15.0.0 / 15.0.9 signing | every firmware file name gets `_l` or `_p` (section 1.3) |
| GC 12 RLC TOC walk | no upper bound on the id (section 8.7) |

---

## 17. Kernel-to-user interface

For reference when designing our own interface:

- Firmware versions: `AMDGPU_INFO_FW_VERSION` query with a firmware type (VCE, UVD, GMC, GFX ME/PFP/CE/RLC/MEC, SMC, SDMA, SOS, ASD,
  TA, DMCU, ...) returning (version, feature); Mesa uses the CP feature versions to enable features. Detailed list in
  [AmdgpuCore.Uapi.md](AmdgpuCore.Uapi.md).
- sysfs power interface per device: `power_dpm_force_performance_level`, `pp_dpm_sclk`/`mclk`/`socclk`/`fclk`/`dcefclk`/`pcie`,
  `pp_od_clk_voltage`, `pp_power_profile_mode`, `pp_features`, `gpu_metrics`, `pp_table`, `gpu_busy_percent`; hwmon `temp*_input`,
  `power1_cap`, `pwm1`, `pwm1_enable`, `fan1_input`, `fan1_target`, `in0_input` (graphics voltage).
- Firmware-related module parameters: `fw_load_type` (0 direct, 3 RLC backdoor, anything else PSP), `ppfeaturemask`, `smu_pptable_id`,
  `dpm`, `runpm` (BACO/BAMACO), `psp_*` debug options.
- debugfs: `amdgpu_firmware_info` (all versions), PSP SPI-ROM update through sysfs (`psp_vbflash`).

---

## 18. Implementation checklist

1. **Register access.** MMIO with per-IP segment bases; SMN through the PCIE index pair. Test: read `C2PMSG_33` bit 31 and `C2PMSG_81`.
2. **Firmware files.** Load and validate the container headers (8.2 to 8.5); unit-test the parsers with truncated and corrupted
   files (size field, offsets past the end, descriptor counts).
3. **PSP bootloader.** Stages in order (7.2); test by reading `C2PMSG_81` != 0 and the sOS version.
4. **KM ring.** Create, submit a no-op-like command (for example a LOAD_TOC or SETUP_TMR), wait on the fence; check the response
   status.
5. **TMR and IP firmware.** LOAD_TOC and TMR allocation; on centralised-PMFW chips the SMU image before SETUP_TMR, otherwise
   SETUP_TMR then the SMU image; then the graphics images in microcode-ID order (7.2); check that the CP and RLC un-halt and run.
6. **SMU mailbox.** `GetSmuVersion`, `GetDriverIfVersion`; refuse to continue on an interface mismatch.
7. **Tables.** Driver table address, power-play table upload, read the metrics table (temperature, clocks). Take the structure
   layouts for the PMFW interface version the firmware reports from the table companions (6.8) and check the size of each buffer
   against them.
8. **Features.** Allowed mask, enable all, read back the enabled mask.
9. **Thermal and fan.** Program THM interrupts, read temperature; manual fan PWM and back to automatic.
10. **DPM controls.** Soft min/max for graphics and memory clocks (APUs: 15.3.2); confirm in metrics. Then a workload profile and,
    where offered, an overdrive edit (15.3.1); read the table back.
11. **GFXOFF.** Allow, then disallow around register access; check engines stay responsive.
12. **Suspend/resume, BACO, reset.** Suspend order (15.10), resume (7.2 again), BACO enter/exit, mode-1/mode-2 reset.
13. **Older generations.** SMU 7: SMC upload and start (7.4), TOC load, `UcodeLoadStatus`. SMU 8: job list (8.6.2). Vega/Raven
    powerplay: 7.6. Kaveri/Kabini/Mullins: 15.3.3.

---

## 19. Open gaps

- **Southern Islands DPM computations not yet written out (not attempted in this document).** The SI DPM state-table layouts, SI
  messages, start-up order, per-level conversion, arbiter timing, SPLL table and ULV are covered by the family document
  ([SouthernSeaIslands.md](SouthernSeaIslands.md) 15.4, [SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md),
  [SouthernSeaIslands.Dpm.md](SouthernSeaIslands.Dpm.md)). Not covered anywhere yet: how `si_dpm.c` fills the MC register table
  (`si_initialize_mc_reg_table`), the CAC and leakage tables and the leakage patching of the dependency tables, DTE, and the TDP
  and power-containment limits (`si_populate_smc_tdp_limits`). The Linux source answers them; they belong in
  [SouthernSeaIslands.Dpm.md](SouthernSeaIslands.Dpm.md), whose own section 19 lists them. A DPM driver for Tahiti, Pitcairn,
  Cape Verde, Oland or Hainan needs them; without DPM those chips run at the boot clocks.
- **`CG_FDO_CTRL1` bits 31:24 on THM 9.0 and THM 11.0.2 (not needed by a driver).** THM 13.0.2 and 14.0.2 name them
  `TACH_IN_MAX`; the THM 9.0 header marks 29:24 reserved and does not list 31:30; the THM 11.0.2 header lists only
  `FMAX_DUTY100`. No driver writes this register or reads anything but `FMAX_DUTY100` (searched: all of
  `linux/drivers/gpu/drm/amd`, mesa, mesa-amber, libdrm, igt, xf86-video-amdgpu, xf86-video-ati, envytools), so a driver works
  without knowing them: read `FMAX_DUTY100` and leave the rest of the register as the firmware set it. If the meaning is ever
  wanted: on a Vega 10 or Vega 20 with the fan in static-RPM mode, write 0x00..0xFF to bits 31:24, read them back and watch
  `CG_TACH_STATUS` and the fan, with a Navi 31 (THM 13.0.2) as reference.

### Needs a hardware test

- **SPL stage on MP0 13.0.0 / 13.0.7 (section 7.2).** Documented: the v14 driver sends the type-5 SPL image with bootloader command
  0x10000000; the mainline v13 driver sends the KDB image with that command and stops the load unless `C2PMSG_35` then reads
  0x80000000, so on the chips mainline supports the PSP evidently accepts it. Test on Navi 31 and Navi 33 at a cold boot
  (`C2PMSG_81` = 0, sOS not alive): run the bootloader once with the 672-byte type-5 image for the SPL stage and once with the KDB
  image; compare `C2PMSG_35` after the stage, whether the sOS starts (`C2PMSG_81` != 0), and the sOS version and any SPL value the
  sOS reports.
- **Everything else.** Nothing in this document has been checked on hardware; the sequences and layouts are those of the Linux
  driver and the published firmware containers.
