# AMD Southern Islands and Sea Islands (GFX6, GFX7)

Hardware reference for the Radeon HD 7000 / R7 / R9 200 class GPUs and the Kaveri, Kabini and Mullins APU graphics cores. Written from
the Mesa and Linux sources listed in section 2, following the template in [../README.md](../README.md).

Companion files (generated tables):

- [SouthernSeaIslands.Registers.md](SouthernSeaIslands.Registers.md): every register and constant of the kernel register headers.
- [SouthernSeaIslands.StateRegisters.md](SouthernSeaIslands.StateRegisters.md): graphics state registers with all fields and
  enumerations, and PM4 packet body words.
- [SouthernSeaIslands.GoldenRegisters.md](SouthernSeaIslands.GoldenRegisters.md): golden-register, clock-gating, MC I/O and RLC
  save/restore tables.
- [SouthernSeaIslands.ClearState.md](SouthernSeaIslands.ClearState.md): default value of every context register.
- [SouthernSeaIslands.TileModes.md](SouthernSeaIslands.TileModes.md): tile-mode and macro-tile-mode tables per chip.
- [SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md): SMC message identifiers and SMC table layouts.
- [SouthernSeaIslands.Structures.md](SouthernSeaIslands.Structures.md): word-exact memory queue descriptor (MQD) of the GFX7
  compute queues, with the register each word mirrors.
- [SouthernSeaIslands.DefaultState.md](SouthernSeaIslands.DefaultState.md): the radeon driver's start-up default-state packet
  lists, register by register (section 7.12).
- [SouthernSeaIslands.Baco.md](SouthernSeaIslands.Baco.md): BACO enter and exit register sequences of Bonaire and Hawaii
  (section 15.6).
- [SouthernSeaIslands.SdmaPackets.md](SouthernSeaIslands.SdmaPackets.md): every GFX7 SDMA packet, word by word (section 10.9).
- [SouthernSeaIslands.Dpm.md](SouthernSeaIslands.Dpm.md): how the DPM drivers compute the SMC table entries, PowerTune, the
  MC register table, leakage, fan and multimedia levels (section 15.4).
- [SouthernSeaIslands.PowerTune.md](SouthernSeaIslands.PowerTune.md): the per-chip PowerTune constants (CAC register lists,
  leakage coefficients, DTE filters, GFX7 BAPM defaults, DIDT lists), compared with amdgpu (section 15.4).
- [SouthernSeaIslands.ProductNames.md](SouthernSeaIslands.ProductNames.md): product names by device and revision ID (section 1).

Shared subsystems are described once, in their own documents, and only the parts specific to these chips are repeated here:
[AtomBios.md](AtomBios.md) (video BIOS tables and command interpreter), [DisplayCore.md](DisplayCore.md) (display engine),
[VideoCodecs.md](VideoCodecs.md) (UVD, VCE), [GcnShaderIsa.md](GcnShaderIsa.md) (shader instruction set),
[FirmwarePspSmu.md](FirmwarePspSmu.md) (firmware containers and the SMU protocol family), [RadeonKmsCore.md](RadeonKmsCore.md) and
[AmdgpuCore.md](AmdgpuCore.md) (the two Linux driver frameworks and their user interfaces). The previous generation is in
[EvergreenNorthernIslands.md](EvergreenNorthernIslands.md), the next in [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md).

## 1. Scope and identification

Two graphics generations are covered. Mesa calls them GFX6 and GFX7; Linux calls them SI and CIK.

| Generation | Chip (Linux family) | Other names | Kind | Display engine | UVD | VCE |
|---|---|---|---|---|---|---|
| GFX6 | Tahiti | HD 7950/7970, R9 280 | discrete | DCE 6.0, 6 CRTCs | 3.1 | 1.0 |
| GFX6 | Pitcairn | HD 7850/7870, R9 270 | discrete | DCE 6.0, 6 CRTCs | 3.1 | 1.0 |
| GFX6 | Cape Verde (`VERDE`) | HD 7750/7770, R7 250X | discrete | DCE 6.0, 6 CRTCs | 3.1 | 1.0 |
| GFX6 | Oland | HD 8570/8670, R7 240/250 | discrete | DCE 6.4, 2 CRTCs | 3.1 | none |
| GFX6 | Hainan | HD 8500M, R5 M2xx | discrete, mobile only | none | none | none |
| GFX7 | Bonaire | HD 7790, R7 260 | discrete | DCE 8.2, 6 CRTCs | 4.2 | 2.0 |
| GFX7 | Hawaii | R9 290/390 | discrete | DCE 8.5, 6 CRTCs | 4.2 | 2.0 |
| GFX7 | Kaveri | "Spectre" core, A-series APU | integrated | DCE 8.1, 4 CRTCs | 4.2 | 2.0 |
| GFX7 | Kabini | "Kalindi" core | integrated | DCE 8.3, 2 CRTCs | 4.2 | 2.0 |
| GFX7 | Mullins | "Godavari" core | integrated, mobile | DCE 8.3, 2 CRTCs | 4.2 | 2.0 |

The "Other names" column gives typical retail names; the drivers identify a chip by PCI device ID alone, and the full
device-and-revision to product-name table that user space uses (libdrm `data/amdgpu.ids`) is generated into
[SouthernSeaIslands.ProductNames.md](SouthernSeaIslands.ProductNames.md). The core names Spectre, Kalindi and Godavari appear
in the drivers only as prefixes of table names for Kaveri, Kabini and Mullins (golden registers, clock-gating init and RLC
save/restore lists in radeon `cik.c` and amdgpu `cik.c` / `gfx_v7_0.c`; section 7.2); firmware files use the family names. The CRTC counts of the DCE 8
variants are those the Linux drivers configure (`cik.c`, `dce_v8_0.c`).

### 1.1 PCI device IDs

Vendor 0x1002, class display. From `include/drm/drm_pciids.h` (radeon) and `drivers/gpu/drm/amd/amdgpu/amdgpu_drv.c`. "M" marks IDs
flagged as mobility parts.

| Chip | Device IDs |
|---|---|
| Tahiti | 6780 6784 6788 678A 6790 6791 6792 6798 6799 679A 679B 679E 679F |
| Pitcairn | 6800(M) 6801(M) 6802(M) 6806 6808 6809 6810 6811 6816 6817 6818 6819; radeon only: 684C |
| Cape Verde | 6820(M) 6821(M) 6822(M) 6823(M) 6824(M) 6825(M) 6826(M) 6827(M) 682A(M) 682B(M) 682D(M) 682F(M) 6830(M) 6831(M) 6828 6829 682C 6835 6837 6838 6839 683B 683D 683F |
| Oland | 6600(M) 6601(M) 6602(M) 6603(M) 6604(M) 6605(M) 6606(M) 6607(M) 6617(M) 6620(M) 6621(M) 6623(M) 6608 6610 6611 6613 6631 |
| Hainan | 6660 6663 6664 6665 6667 666F (all M) |
| Bonaire | 6640(M) 6641(M) 6646(M) 6647(M) 6649 6650 6651 6658 665C 665D 665F; amdgpu only: 664D |
| Hawaii | 67A0 67A1 67A2 67A8 67A9 67AA 67B0 67B1 67B8 67B9 67BA 67BE |
| Kaveri | 1304(M) 1305 1306(M) 1307 1309(M) 130A(M) 130B(M) 130C(M) 130D(M) 130E(M) 130F 1310 1311 1312 1313 1315 1316 1317(M) 1318(M) 131B 131C 131D |
| Kabini | 9830(M) 9831 9832(M) 9833 9834(M) 9835 9836(M) 9837 9838(M) 9839(M) 983A 983B(M) 983C 983D 983E 983F |
| Mullins | 9850 to 985F (all M) |

### 1.2 Revision identification

- PCI revision ID (configuration space offset 8) selects firmware variants and quirks (sections 8 and 16).
- The amdgpu driver derives an "external revision" that user space uses to tell chips of one family apart
  (`amdgpu/si.c`, `amdgpu/cik.c`). The internal revision `rev` is read from the `CC_DRM_ID_STRAPS` register (0x5564, field `ATI_REV_ID`,
  bits 31:28) on GFX6 and GFX7 alike.

  | Chip | External revision |
  |---|---|
  | Tahiti | 1 if rev = 0; 5 if rev = 1; otherwise 6 |
  | Pitcairn | rev + 20 |
  | Cape Verde | rev + 40 |
  | Oland | 60 |
  | Hainan | 70 |
  | Bonaire | rev + 0x14 |
  | Hawaii | 0x28 |
  | Kaveri | 0x41 for device 0x1312, 0x1316, 0x1317; otherwise 0x1 |
  | Kabini | 0x81 if rev = 0; 0x82 if rev = 1; 0x85 if rev = 2 |
  | Mullins | rev + 0xA1 |

- Memory type is identified from `MC_SEQ_MISC0` (0x2A00): bits 31:28 equal to 5 mean GDDR5 and equal to 0xB mean DDR3 (section
  7.7 uses the latter); bits 11:8 are the memory vendor and bits 15:12 its revision. On GFX6, bits 31:24 equal to 0x58 select the
  `si58` memory-controller firmware (section 8).

### 1.3 Which Linux driver

Both drivers support every chip in the table. radeon (`drivers/gpu/drm/radeon`) is the original driver; amdgpu
(`drivers/gpu/drm/amd/amdgpu`) gained support later and is now the default for both generations when it is built with SI and CIK
support (module parameters `si_support`, `cik_support` on both drivers decide who binds). The hardware programming is the same; the
two differ in firmware file locations (section 8), in tile-mode tables on GFX7 (section 9) and in the user interface (section 17).

## 2. Sources

Linux (`drivers/gpu/drm/`), commit 21eda3ea (7.4-rc7):

- radeon: `radeon/si.c`, `sid.h`, `si_reg.h`, `si_dma.c`, `ni_dma.c` (DMA engine shared with Cayman), `si_smc.c`, `si_dpm.c`,
  `sislands_smc.h`, `cik.c`, `cikd.h`, `cik_reg.h`, `cik_sdma.c`, `ci_smc.c`, `ci_dpm.c`, `kv_smc.c`, `kv_dpm.c`, `smu7.h`,
  `smu7_discrete.h`, `smu7_fusion.h`, `ppsmc.h`, `radeon_ucode.h`, `radeon_ucode.c`, `radeon_asic.c`, `radeon_device.c`, `radeon.h`,
  `clearstate_si.h`, `clearstate_ci.h`, `si_blit_shaders.h`, `cik_blit_shaders.h` (default-state lists), `radeon_uvd.c`,
  `radeon_vce.c`.
- amdgpu: `amd/amdgpu/si.c`, `cik.c`, `gfx_v6_0.c`, `gfx_v7_0.c`, `gmc_v6_0.c`, `gmc_v7_0.c`, `si_ih.c`, `cik_ih.c`, `si_dma.c`,
  `cik_sdma.c`, `sid.h`, `cikd.h`, `clearstate_si.h`, `clearstate_ci.h`, `amdgpu_vm.h`, `amdgpu_doorbell.h`, `amdgpu_ucode.h`,
  `uvd_v3_1.c`, `uvd_v4_2.c`, `vce_v2_0.c`, `dce_v6_0.c`, `dce_v8_0.c`, `amd/pm/legacy-dpm/si_dpm.c`, `kv_dpm.c`,
  `amd/pm/powerplay/smumgr/ci_smumgr.c`, `amd/pm/powerplay/hwmgr/ci_baco.c`, `common_baco.c`, `smu7_baco.c` (BACO),
  `amd/pm/powerplay/inc/smu7_ppsmc.h` (SMC result codes), `amdgpu_drv.c`; `amd/include/cik_structs.h` (MQD),
  `amd/include/asic_reg/gca/gfx_6_0_d.h`, `gfx_7_0_d.h` (register indices); `include/drm/drm_pciids.h`.

Mesa (`src/`), commit 3a97c266 (27.0.0-devel):

- `amd/registers/gfx6.json`, `gfx7.json`, `pkt3.json`, `registers-manually-defined.json`: register and packet database.
- `amd/common/sid.h` (packet opcodes and encodings), `amd_family.h`, `ac_gpu_info.c` (per-chip capabilities and bug flags),
  `ac_cmdbuf.c` (preamble state), `ac_surface.c` and `amd/addrlib/src/r800` (`egbaddrlib.cpp`, `siaddrlib.cpp`,
  `ciaddrlib.cpp`) with `amd/addrlib/src/core/addrlib1.cpp` (legacy tiling, sections 9.8 to 9.10), `ac_descriptors.c` (texture,
  sampler and buffer descriptors), `ac_cmdbuf_sdma.c` (SDMA sub-window copies), `ac_barrier.c`.
- `gallium/drivers/radeonsi`, `amd/vulkan` (radv): users of the above; checked for draw and dispatch packet sequences;
  `si_state_streamout.c`, `si_query.c`, `gfx/si_blit.c`, `si_clear.c` (sections 11.8 to 11.10).

Mesa 19.3.5 (`reference/mesa-19.3`, the last release whose radeonsi still had the GFX6 DMA and GFX7 SDMA copy paths):
`gallium/drivers/radeonsi/si_dma.c`, `cik_sdma.c`, `si_clear.c`, `si_state.c`, `si_texture.c`, `amd/common/sid.h`,
`ac_gpu_info.c` (sections 10.8, 10.9, 11.10). Mesa amber (`r600/evergreen_state.c`) for the Evergreen DMA comparison.

Other Linux files used: `radeon/dce6_afmt.c`, `radeon_audio.c` (12.2), `r600_dpm.c`, `r600_dpm.h`, `trinity_dpm.h`, `si_dpm.h`,
`ci_dpm.h`, `kv_dpm.h`, `ni_dpm.h`, `ni_dpm.c`, `sumo_dpm.c`, `sumo_dpm.h`, `rv770_dpm.c`, `radeon_atombios.c`, `radeon_mode.h`,
`atombios.h` (15.4), `amd/amdgpu/iceland_sdma_pkt_open.h` (SDMA packet fields, shared with GFX7), `amd/amdgpu/amdgpu_device.c`,
`amdgpu_dpm.c`, `amd/pm/powerplay/amd_powerplay.c`, `hwmgr/smu7_hwmgr.c` (15.6).

Other sources (not Mesa or Linux): libdrm commit 92e145c `data/amdgpu.ids` (product names, section 1); linux-firmware
(`radeon/` and `amdgpu/` GFX6/GFX7 images: container headers only were read, for the firmware version words of section 10.1).
AMD's Platform Abstraction Library (PAL, `github.com/GPUOpen-Drivers/pal`, branch `releases/amd-18.40`, the last line with the
GFX6 to GFX8 back ends; shallow clone in `reference/pal-18.40`): `src/core/hw/ossip/oss1/sdma10_pkt_struct.h` and
`oss1DmaCmdBuffer.cpp` (the GFX6 DMA engine, "OSS 1"; section 10.8), `src/core/hw/ossip/oss2/sdma20_pkt_struct.h` and
`oss2DmaCmdBuffer.cpp` (the GFX7 SDMA 2.0 engine; section 10.9 and the SdmaPackets companion). Facts taken from PAL are marked
"(PAL)" where they appear.

Not every file was read in full. Only the parts this document and its companions describe were read. Section 19 lists the
questions that are still open.

## 3. Hardware overview

The GPU is a set of blocks behind one PCI function. All are programmed through one MMIO register BAR.

- **BIF** (bus interface): PCI Express endpoint logic, the framebuffer aperture (BAR 0), interrupt delivery, the doorbell BAR on
  GFX7. Registers around 0x5400.
- **MC** (memory controller) with **VM**: owns video memory, trains the memory PHY on discrete cards with the help of a microcode
  ("MC firmware"), and translates GPU virtual addresses. There are 16 VM contexts: context 0 is a flat page table used by the
  kernel ("GART"), contexts 1 to 15 use two-level page tables and are assigned to processes. On APUs video memory is a slice of
  system RAM and there is no MC firmware.
- **HDP** (host data path): CPU access to video memory through BAR 0.
- **GRBM** and **SRBM**: register bus managers of the graphics block and of the system block. They provide status, soft reset and,
  through `GRBM_GFX_INDEX` and (GFX7) `SRBM_GFX_CNTL`, the selection of the instance that banked registers address.
- **CP** (command processor): parses the PM4 command stream. It contains several microcoded engines: **PFP** (prefetch parser),
  **ME** (micro engine) and **CE** (constant engine) for graphics, and on GFX7 one or two **MEC** (compute micro engines), each
  with 4 pipes of 8 hardware queues. GFX6 has three ring buffers (one graphics, two compute) on the PFP/ME pair; GFX7 has one
  graphics ring and the MEC queues.
- **RLC** (run list controller): a microcoded controller that sequences clock and power gating of the graphics block, saves and
  restores registers across gating and replays the clear state.
- **3D pipeline**: VGT (vertex grouper and tessellator), PA (primitive assembly: clipper, setup), SC (scan converter), SPI (shader
  pipe interpolator), SQ (sequencer, the shader cores executing the GCN instruction set), SX (shader export), TA/TD (texture
  addresser and data), CB (colour buffer), DB (depth buffer). They are replicated per **shader engine** (SE); each SE has one or
  two **shader arrays** (SH), each with a number of **compute units** (CU), and a number of **render backends** (RB).
- **DMA engines**: two asynchronous copy engines. GFX6 has the Cayman-style DMA engine (no firmware); GFX7 has **SDMA** with its own
  microcode.
- **IH** (interrupt handler): collects interrupt sources into a ring buffer in memory.
- **DCE** (display controller), **UVD** (video decoder), **VCE** (video encoder), HD audio endpoints.
- **SMC** (system management controller): a microcontroller with its own RAM and firmware that runs dynamic power management
  (voltage, clocks, fan, thermal). On APUs the SMU of the processor plays this role.
- Clock generators: SPLL (engine clock), MPLL (memory clock, discrete), UPLL (UVD clocks, GFX6), VCEPLL (GFX6), display PLLs.

Per-chip geometry (from the gpu-init tables of `radeon/si.c`, `radeon/cik.c`, `gfx_v6_0.c`, `gfx_v7_0.c`):

| Chip | SEs | Tile pipes | CUs per SH | SHs per SE | RBs per SE | Texture channel caches | `GB_ADDR_CONFIG` |
|---|---|---|---|---|---|---|---|
| Tahiti | 2 | 12 | 8 | 2 | 4 | 12 | 0x12011003 |
| Pitcairn | 2 | 8 | 5 | 2 | 4 | 8 | 0x12011003 |
| Cape Verde | 1 | 4 | 5 | 2 | 4 | 4 | 0x12010002 |
| Oland | 1 | 4 | 6 | 1 | 2 | 4 | 0x12010002 |
| Hainan | 1 | 4 | 5 | 1 | 1 | 2 | 0x02010001 |
| Bonaire | 2 | 4 | 7 | 1 | 2 | 4 | 0x12010001 |
| Hawaii | 4 | 16 | 11 | 1 | 4 | 16 | 0x12011003 |
| Kaveri | 1 | 4 | 8 | 1 | 2 | 4 | 0x12010001 |
| Kabini, Mullins | 1 | 2 | 2 | 1 | 1 | 2 | 0x12010001 |

All chips: 256 shader general-purpose registers, 8 hardware graphics contexts. Other constants of the tables: SC primitive FIFO
0x20 (front end) and 0x100 (back end; 0x40 on Cape Verde, Oland, Hainan), HiZ tile FIFO 0x30, early-Z tile FIFO 0x130, GS vertex
table depth 32 (16 on Oland, Hainan, Kaveri, Kabini, Mullins).

## 4. Bus resources

| Resource | GFX6 | GFX7 |
|---|---|---|
| BAR 0 (64-bit, prefetchable) | Framebuffer aperture: CPU window onto the start of video memory | same |
| BAR 2 (64-bit) | not used | Doorbell aperture: 32-bit doorbell slots, index times 4 |
| Register BAR | BAR 2 on radeon numbering (PCI resource 2), size from the BAR | BAR 5 (PCI resource 5) |
| I/O BAR | BAR 4, legacy VGA and indexed register access | BAR 4 |
| Expansion ROM | video BIOS with AtomBIOS tables (absent on some laptops; then from ACPI or the platform) | same |
| Interrupt | one line; MSI is used when available | same |

The radeon driver maps PCI resource 2 as registers for every chip before Bonaire and resource 5 from Bonaire on, and maps resource 2
as doorbells from Bonaire on (`radeon_device.c`). The amdgpu driver maps resource 5 as registers for Bonaire and later and
resource 2 for the SI chips (`amdgpu_device.c`).

- DMA addressing: the chips accept 40-bit bus addresses (`gmc_v6_0.c`, `gmc_v7_0.c` set a 40-bit DMA mask).
- Video memory size in MiB is read from `CONFIG_MEMSIZE` (0x5428). On GFX6 a value with both the upper and lower 16 bits set is a
  known firmware error and only the lower 16 bits are used (`radeon/si.c`).
- On APUs the physical address of the video memory inside system RAM is `MC_VM_FB_OFFSET` (0x2068) shifted left by 22; when
  BAR 0 is smaller than the video memory the amdgpu driver uses that address as the CPU aperture instead of BAR 0.
- The amdgpu driver tries to resize BAR 0 to cover all video memory on discrete cards.
- Clocks, voltages and resets are internal; the reference clock frequency and the PLL limits come from AtomBIOS
  ([AtomBios.md](AtomBios.md)).

## 5. Register reference

The complete register list is in the companions: [SouthernSeaIslands.Registers.md](SouthernSeaIslands.Registers.md) (system,
memory controller, CP, RLC, DMA, clocks, PCIe, display and UVD glue, with fields) and
[SouthernSeaIslands.StateRegisters.md](SouthernSeaIslands.StateRegisters.md) (3D and compute state). This section explains the
layout and the registers the later sections rely on. All registers are 32 bits wide, little-endian, read/write unless stated.
Offsets are bytes from the start of the register BAR.

### 5.1 Address map

| Range | Block |
|---|---|
| 0x0000 - 0x00FF | Bus interface: index/data pairs for indirect spaces (section 6) |
| 0x0200 - 0x02FF | SMC index/data and message registers |
| 0x0300 - 0x03FF | VGA control |
| 0x0600 - 0x07FF | Clock generator, thermal, power management (GFX6; on GFX7 these moved into the SMC-indirect space) |
| 0x0E00 - 0x0EFF | SRBM |
| 0x1400 - 0x15FF | VM (page-table control, contexts, faults) |
| 0x2000 - 0x2BFF | MC (address map, memory sequencer, arbiter) |
| 0x2C00 - 0x2FFF | HDP |
| 0x3300 - 0x35FF | ATC, GMCON (GFX7) |
| 0x3E00 - 0x3E1F | IH |
| 0x5400 - 0x54FF | BIF |
| 0x5900 - 0x5FFF, 0x6000 - 0x7FFF, 0x10000+ | Audio, display (DCE) |
| 0x8000 - 0x8FFF | GRBM, CP status, SQ, VGT, PA configuration registers |
| 0x9000 - 0x9FFF | SPI, SX, TA, CB, DB, GB (tiling) configuration |
| 0xB000 - 0xBFFF | Shader ("SH") registers: per-stage program and user data |
| 0xC000 - 0xC9FF | CP ring, microcode, interrupt registers; RLC; MEC queue registers (GFX7) |
| 0xCA00 - 0xCAFF | DIDT index/data (GFX7) |
| 0xD000 - 0xD7FF, 0xD800 - 0xDFFF | DMA engine 0 and 1 (GFX6); SDMA engine 0 and 1 (GFX7) |
| 0xEF00 - 0xFFFF | UVD |
| 0x20000 - 0x21FFF | VCE |
| 0x28000 - 0x2FFFF | Context registers: 3D state, shadowed per hardware context |
| 0x30000 - 0x3FFFF | User-configuration ("uconfig") registers, GFX7 only |

GFX7 moved several GFX6 configuration registers into the uconfig range, where a PM4 packet can set them without a pipeline flush.
Examples: `GRBM_GFX_INDEX` 0x802C becomes 0x30800, `SCRATCH_REG0` 0x8500 becomes 0x30100, `CP_SEM_WAIT_TIMER` 0x85BC becomes
0x301BC, `CP_PERFMON_CNTL` 0x87FC becomes 0x36020, `VGT_PRIMITIVE_TYPE` 0x8958 becomes 0x30908, `CGTS_SM_CTRL_REG` 0x9150 becomes
0x3C000. The generation column of the state-register companion gives both.

### 5.2 Bus managers

- `GRBM_CNTL` 0x8000: `GRBM_READ_TIMEOUT` bits 7:0; written 0xFF at init.
- `GRBM_STATUS` 0x8010 (read-only): busy bits per pipeline block. Bits used for hang detection: PA 25, SC 24, BCI 23, SX 20, TA 14,
  VGT 17, DB 26, CB 30, GDS 15, SPI 22, IA 19 and its no-DMA variant 18 (any of these: graphics busy); CP 29, CP_COHERENCY 28,
  CF_RQ_PENDING 7, PF_RQ_PENDING 8 (CP busy); bit 31 `GUI_ACTIVE`. Bits 3:0 are the free entries of the command FIFO.
- `GRBM_STATUS2` 0x8008: GFX6 `RLC_RQ_PENDING` bit 0, `RLC_BUSY` bit 8, `TC_BUSY` bit 9. GFX7 has a different layout with
  request-pending bits per engine pipe and `RLC_BUSY`, `CPF_BUSY`, `CPC_BUSY`, `CPG_BUSY` bits (Registers companion).
- `GRBM_SOFT_RESET` 0x8020: one bit per block. GFX6: CP 0, CB 1, RLC 2, DB 3, GDS 4, PA 5, SC 6, BCI 7, SPI 8, SX 10, TC 11,
  TA 12, VGT 14, IA 15. GFX7: CP 0, RLC 2, GFX 16, CPF 17, CPC 18, CPG 19.
- `GRBM_GFX_INDEX` 0x802C (GFX6) / 0x30800 (GFX7): `INSTANCE_INDEX` bits 7:0, `SH_INDEX` bits 15:8, `SE_INDEX` bits 23:16,
  `SH_BROADCAST_WRITES` bit 29, `INSTANCE_BROADCAST_WRITES` bit 30, `SE_BROADCAST_WRITES` bit 31. Value 0xE0000000 addresses every
  instance; the driver always restores it after selecting one SE/SH.
- `SRBM_STATUS` 0xE50, `SRBM_STATUS2` 0xEC4 (GFX6) / 0xE4C (GFX7): busy bits for IH (17), MC blocks (MCB 9, MCB non-display 10, MCC 11,
  MCD 12, VMC 8), GRBM request pending (5), SEM (14); in STATUS2 the DMA or SDMA engines (bit 5 engine 0, bit 6 engine 1) and,
  GFX7, SDMA request pending.
- `SRBM_SOFT_RESET` 0xE60: BIF 1, DC 5, DMA or SDMA 20, DMA1 or SDMA1 6, GRBM 8, HDP 9, IH 10, MC 11, ROM 14, SEM 15, VMC 17,
  and on GFX7 VCE 24.
- `SRBM_GFX_CNTL` 0xE44 (GFX7 only): selects which MEC pipe, queue and VMID the banked registers address: `PIPEID` bits 1:0,
  `MEID` bits 3:2, `VMID` bits 7:4, `QUEUEID` bits 10:8. MEID 0 is the graphics engine, 1 and 2 the compute engines. Every access
  to a per-queue, per-pipe or per-VMID register must be bracketed by a write selecting the instance and a write restoring 0, under
  a lock.
- `SRBM_INT_CNTL` 0xEA0 bit 0 enables the "register read error" interrupt, `SRBM_INT_ACK` 0xEA8 bit 0 acknowledges it.

### 5.3 Memory controller and VM

Described with their use in sections 7.5 and 9. Key registers: `MC_VM_FB_LOCATION` 0x2024, `MC_VM_SYSTEM_APERTURE_LOW_ADDR`
0x2034, `_HIGH_ADDR` 0x2038, `_DEFAULT_ADDR` 0x203C, `MC_VM_MX_L1_TLB_CNTL` 0x2064, `VM_L2_CNTL` 0x1400, `VM_L2_CNTL2` 0x1404,
`VM_L2_CNTL3` 0x1408, `VM_L2_STATUS` 0x140C, `VM_CONTEXT0_CNTL` 0x1410, `VM_CONTEXT1_CNTL` 0x1414, `VM_CONTEXT0_CNTL2` 0x1430,
`VM_CONTEXT1_CNTL2` 0x1434, `VM_INVALIDATE_REQUEST` 0x1478, `VM_INVALIDATE_RESPONSE` 0x147C, page-table base registers 0x153C
(contexts 0 to 7, 4 bytes apart) and 0x1438 (contexts 8 to 15), start address 0x155C/0x1560, end address 0x157C/0x1580, fault
default address 0x1518/0x151C, fault address 0x14FC, fault status 0x14DC, fault client 0x14E4 (GFX7), `MC_SHARED_CHMAP` 0x2004,
`MC_ARB_RAMCFG` 0x2760, `MC_SEQ_SUP_CNTL` 0x28C8, `MC_SEQ_SUP_PGM` 0x28CC, `MC_SEQ_TRAIN_WAKEUP_CNTL` 0x28E8,
`MC_SEQ_IO_DEBUG_INDEX` 0x2A44, `MC_SEQ_IO_DEBUG_DATA` 0x2A48, `MC_SEQ_MISC0` 0x2A00, `MC_SHARED_BLACKOUT_CNTL` 0x20AC.

### 5.4 Command processor

| Register | GFX6 | GFX7 | Use |
|---|---|---|---|
| `CP_ME_CNTL` | 0x86D8 | 0x86D8 | Halt bits: `CP_CE_HALT` 24, `CP_PFP_HALT` 26, `CP_ME_HALT` 28 |
| `CP_MEC_CNTL` | - | 0x8234 | `MEC_ME2_HALT` bit 28, `MEC_ME1_HALT` bit 30 |
| `CP_RB0_BASE` / `_CNTL` / `_RPTR_ADDR` / `_RPTR_ADDR_HI` / `_WPTR` | 0xC100 / 0xC104 / 0xC10C / 0xC110 / 0xC114 | same | Graphics ring |
| `CP_RB0_RPTR` | 0x8700 | 0x8700 | Read pointer, read-only |
| `CP_RB0_BASE_HI` | - | 0xC2C4 | Upper address bits of the ring |
| `CP_RB1_*`, `CP_RB2_*` | 0xC180.., 0xC194.. (RPTR 0x86FC, 0x86F8) | - | Compute rings on GFX6 |
| `CP_RB_WPTR_DELAY` | 0x8704 | 0x8704 | Written 0 |
| `CP_RB_VMID` | - | 0xC144 | VMID of ring 0, written 0 |
| `CP_INT_CNTL_RING0` (/1 /2) | 0xC1A8 (0xC1AC, 0xC1B0) | 0xC1A8 | Interrupt enables per ring (section 14) |
| `CP_ME1_PIPE0_INT_CNTL` .. `CP_ME2_PIPE3_INT_CNTL` | - | 0xC214 .. 0xC230 | Interrupt enables per MEC pipe |
| `CP_PFP_UCODE_ADDR` / `_DATA` | 0xC150 / 0xC154 | same | PFP microcode load |
| `CP_ME_RAM_RADDR` / `_WADDR` / `_DATA` | 0xC158 / 0xC15C / 0xC160 | same | ME microcode load |
| `CP_CE_UCODE_ADDR` / `_DATA` | 0xC168 / 0xC16C | same | CE microcode load |
| `CP_MEC_ME1_UCODE_ADDR` / `_DATA`, `ME2` | - | 0xC170 / 0xC174, 0xC178 / 0xC17C | MEC microcode load |
| `CP_SEM_WAIT_TIMER`, `CP_SEM_INCOMPLETE_TIMER_CNTL` | 0x85BC, 0x85C8 | 0x301BC, 0x301C8 | Written 0 |
| `SCRATCH_REG0`..`7`, `SCRATCH_UMSK`, `SCRATCH_ADDR` | 0x8500.., 0x8540, 0x8544 | 0x30100.., 0x30140, 0x30144 | Scratch registers and their write-back |
| `CP_QUEUE_THRESHOLDS`, `CP_MEQ_THRESHOLDS` | 0x8760, 0x8764 | -, 0x8764 | FIFO thresholds |
| `CP_MAX_CONTEXT`, `CP_ENDIAN_SWAP`, `CP_DEVICE_ID` | - | 0xC2B8, 0xC140, 0xC12C | Replace the `ME_INITIALIZE` packet of GFX6 |
| `CP_MEM_SLP_CNTL` | 0xC1E4 | 0xC1E4 | CP memory light sleep, bit 0 |
| `CP_CPF_DEBUG`, `CP_PQ_WPTR_POLL_CNTL` | - | 0xC200, 0xC20C | Compute set-up (section 7.10) |
| `CP_HPD_EOP_*`, `CP_MQD_*`, `CP_HQD_*` | - | 0xC904 .. 0xC99C | Per-pipe and per-queue registers, banked by `SRBM_GFX_CNTL` |
| `GPU_HDP_FLUSH_REQ` / `_DONE` | - | 0x54DC / 0x54E0 | HDP flush handshake: bits 0, 1 for graphics, 2 to 9 for the compute pipes, 10 and 11 for SDMA 0 and 1 |

### 5.5 RLC

The RLC register block differs between the generations; offsets of both are in the Registers companion. The registers used are
`RLC_CNTL` 0xC300 (bit 0 enable), the microcode load pair (`RLC_UCODE_ADDR`/`_DATA` 0xC32C/0xC330 on GFX6,
`RLC_GPM_UCODE_ADDR`/`_DATA` 0xC388/0xC38C on GFX7), the load-balancing counters, `RLC_CGCG_CGLS_CTRL` (0xC404 / 0xC424),
`RLC_CGTT_MGCG_OVERRIDE` (0xC400 / 0xC420), the SERDES command registers, `RLC_PG_CNTL` (0xC35C / 0xC40C),
`RLC_AUTO_PG_CTRL` (0xC434 / 0xC454), the always-on CU mask (0xC42C / 0xC44C), `RLC_MAX_PG_CU` (0xC430 / 0xC450) and, on GFX7,
`RLC_GPR_REG2` 0xC4E8 (safe-mode mailbox), `RLC_GPM_STAT` 0xC400 and the scratch pair `RLC_GPM_SCRATCH_ADDR`/`_DATA`
0xC4B0/0xC4B4.

### 5.6 Per-instance blocks

- GFX6 DMA engines: instance 0 at 0xD000, instance 1 at 0xD800 (add 0x800). Registers: `DMA_RB_CNTL` +0x00, `DMA_RB_BASE` +0x04,
  `DMA_RB_RPTR` +0x08, `DMA_RB_WPTR` +0x0C, `DMA_RB_RPTR_ADDR_HI` +0x1C, `_LO` +0x20, `DMA_IB_CNTL` +0x24, `DMA_CNTL` +0x2C,
  `DMA_STATUS_REG` +0x34 (bit 0 idle), `DMA_TILING_CONFIG` +0xB8, `DMA_PG` +0xD4, `DMA_PGFSM_CONFIG` +0xD8, `DMA_PGFSM_WRITE` +0xDC.
- GFX7 SDMA engines: instance 0 at 0xD000, instance 1 at 0xD800. Registers: `SDMA0_UCODE_ADDR` +0x000, `_DATA` +0x004,
  `SDMA0_CNTL` +0x010, `SDMA0_TILING_CONFIG` +0x018, `SDMA0_SEM_INCOMPLETE_TIMER_CNTL` +0x020, `SDMA0_SEM_WAIT_FAIL_TIMER_CNTL`
  +0x024, `SDMA0_STATUS_REG` +0x034 (bit 0 idle), `SDMA0_ME_CNTL` +0x048 (bit 0 halt), `SDMA0_GFX_RB_CNTL` +0x200, `_RB_BASE` +0x204,
  `_RB_BASE_HI` +0x208, `_RB_RPTR` +0x20C, `_RB_WPTR` +0x210, `_RB_RPTR_ADDR_HI` +0x220, `_LO` +0x224, `SDMA0_GFX_IB_CNTL` +0x228,
  `SDMA0_GFX_VIRTUAL_ADDR` +0x29C, `SDMA0_GFX_APE1_CNTL` +0x2A0.
- Display CRTC blocks, HPD pads, DIG encoders and audio endpoints: see [DisplayCore.md](DisplayCore.md); the instance offsets used
  by the interrupt code are in the Registers companion (`si_reg.h`, `cik_reg.h` sections).

## 6. Access patterns

### 6.1 Direct MMIO

A register below the size of the mapped BAR is read and written directly, 32 bits, little-endian. For offsets beyond the mapped
size the drivers fall back to an index/data pair in the BAR itself: write the offset to `MM_INDEX` (0x0), then read or write
`MM_DATA` (0x4), under a lock. The same pair exists in the I/O BAR.

### 6.2 Indirect register spaces

Each space is an index register and a data register; the pair must be used under a lock, index first. Where a read-back is noted
the driver reads the register back after writing it to make sure the write has landed before the next access.

| Space | Index / data | Notes |
|---|---|---|
| SMC (GFX6 and GFX7) | `SMC_IND_INDEX_0` 0x200 / `SMC_IND_DATA_0` 0x204 | 32-bit address space of the SMC: RAM, and system registers at 0x80000000+ and 0xC0000000+. `SMC_IND_ACCESS_CNTL` (0x228 GFX6, 0x240 GFX7) bit 0 enables auto-increment of the index after each data access |
| PCIE (GFX6) | 0x30 / 0x34 | Endpoint PCIe registers such as `PCIE_CNTL2`, `PCIE_P_CNTL` |
| PCIE port (GFX6) | 0x38 / 0x3C | Link control registers (`PCIE_LC_*`). Index is 8 bits; read back index after writing it and data after writing it |
| PCIE (GFX7) | 0x38 / 0x3C | One 32-bit space for both groups: link control and `PCIE_CNTL2` at 0x100100xx (`PCIE_LC_CNTL` 0x100100A0), `PCIE_P_CNTL` at 0x1400040. Read back index and data |
| PIF PHY0, PHY1 (GFX6) | 0x8 / 0xC, 0x10 / 0x14 | PCIe PHY registers; 16-bit index |
| CG (clock generator, GFX6) | 0x8F8 / 0x8FC | 16-bit index |
| UVD context | 0xF4A0 / 0xF4A4 | Index 9 bits |
| DIDT (GFX7) | 0xCA00 / 0xCA04 | di/dt power-limiting block |
| Audio endpoint | per-endpoint index/data in the display block | see [DisplayCore.md](DisplayCore.md) |
| MC I/O debug | `MC_SEQ_IO_DEBUG_INDEX` 0x2A44 / `_DATA` 0x2A48 | Memory PHY set-up before MC microcode load |
| ROM | GFX6: `ROM_INDEX` 0xA8 / `ROM_DATA` 0xAC, direct. GFX7: `ROM_INDEX` / `ROM_DATA` inside the SMC space | Reads the BIOS image without the PCI ROM BAR: write 0 to the index once, then each read of the data register returns the next 32 bits |

On GFX7 the clock, thermal and power-management registers that GFX6 had at 0x600 to 0x7FF are in the SMC space (for example
`CG_SPLL_FUNC_CNTL` 0xC0500140, `CG_MULT_THERMAL_STATUS` 0xC0300014, `GENERAL_PWRMGT` 0xC0200000).

### 6.3 Banked registers

- Per-SE and per-SH registers (render-backend disables, RLC SERDES busy, shader-array configuration, raster configuration): write
  `GRBM_GFX_INDEX` with the SE and SH index (broadcast bits clear for the selected dimension), access the register, then write
  0xE0000000 back. Hold a lock across the sequence.
- Per-VMID shader memory registers and per-pipe/per-queue compute registers (GFX7): select through `SRBM_GFX_CNTL` as described in
  section 5.2.

### 6.4 SMC message mailbox

To send a message to the SMC firmware (GFX6, Bonaire, Hawaii): the SMC must be running (section 8.4; otherwise the drivers
report failure without writing); write the message identifier to `SMC_MESSAGE_0` (0x22C GFX6, 0x250 GFX7); poll `SMC_RESP_0`
(0x230 GFX6, 0x254 GFX7) once per microsecond until it is non-zero, for at most the driver's register time-out (100000 polls);
then read it once more as the result. GFX6 messages and results are 8 bits (1 = OK, 0xFF = failed). On GFX7 the message and
response fields are 16 bits wide (mask 0xFFFF) and the SMU7 result codes are 1 OK, 2 no more, 3 not now, 0xFD unknown voltage
table, 0xFE unknown command, 0xFF failed (`smu7_ppsmc.h` in amdgpu's powerplay headers; the APU code treats both 0xFE and 0xFF
as errors). A message with a parameter (GFX7) first writes the 32-bit parameter to `SMC_MSG_ARG_0` (0x290). On Kaveri, Kabini and
Mullins the same registers reach the processor's SMU; a reply parameter is read from the SMC-space register
`SMC_SYSCON_MSG_ARG_0` (0x80000068). Message identifiers are in [SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md).

### 6.5 Doorbells (GFX7)

A doorbell is a 32-bit write of the new ring write pointer to slot `index` of the doorbell BAR (byte offset `index * 4`). The
amdgpu driver assigns slot 0x10 + n to compute ring n and 0x1E0, 0x1E1 to the SDMA engines (the SDMA slots are reserved; the SDMA
rings of these chips are driven through the write-pointer register). A queue honours its doorbell only when
`CP_HQD_PQ_DOORBELL_CONTROL` has `DOORBELL_EN` (bit 30) set and `DOORBELL_OFFSET` (bits 22:2) equal to the slot.

### 6.6 Time-outs and delays

The drivers use one register time-out of 100000 iterations of a 1 µs poll for every "wait for bit" loop unless a sequence below says
otherwise. Soft-reset pulses are held 50 µs and followed by 50 µs. Microcode halts are followed by 50 µs.

## 7. Initialization

### 7.1 Order

The bring-up order below is the one both Linux drivers follow (`radeon/si.c`, `radeon/cik.c` start-up paths; amdgpu runs the same
steps as separate IP blocks: common, GMC, IH, GFX, DMA, SMU, display, UVD, VCE).

1. Map the BARs, read the video BIOS, initialise the AtomBIOS interpreter ([AtomBios.md](AtomBios.md)).
2. If the card was not posted by the system firmware, run the AtomBIOS `ASIC_Init` table. A card counts as posted when any CRTC is
   enabled or `CONFIG_MEMSIZE` is non-zero. The amdgpu driver additionally forces a reset before init when the SMC is found
   running on a discrete GFX7 card (SMC clock enabled and SMC program counter `SMC_PC_C` at or above 0x20100), and on Apple
   machines when `MC_VM_FB_LOCATION` reads zero.
3. Apply the golden register tables (7.2).
4. Read clocks and limits from the BIOS, size the memory (section 9), load the firmware files (section 8).
5. Raise the PCIe link speed and program ASPM (7.3).
6. Program the memory controller address map (7.4); on discrete cards load the MC microcode if it is not running (section 8.3).
7. Enable VM context 0 (GART) and prepare contexts 1 to 15 (7.5).
8. Configure the graphics block (7.6).
9. Allocate the RLC buffers, the write-back page, the IH ring, the CP and DMA rings and, on GFX7, the MEC end-of-pipe buffers.
10. Initialise interrupts (section 14) and enable the wanted sources.
11. Load the CP microcode, start the RLC (7.7), start the CP rings (7.8), the compute queues (7.9) and the DMA engines (7.10).
12. Start UVD and VCE ([VideoCodecs.md](VideoCodecs.md)), the display engine and audio ([DisplayCore.md](DisplayCore.md)).
13. Start power management (section 15); with dynamic power management the SMC firmware is loaded here.
14. Run the ring and indirect-buffer tests (7.11).

### 7.2 Golden registers

Each chip has a set of tables in [SouthernSeaIslands.GoldenRegisters.md](SouthernSeaIslands.GoldenRegisters.md), applied in this
order with the mask rule given there:

| Chip | Tables, in order |
|---|---|
| Tahiti | `tahiti_golden_registers`, `tahiti_golden_rlc_registers`, `tahiti_mgcg_cgcg_init`, `tahiti_golden_registers2` |
| Pitcairn | `pitcairn_golden_registers`, `pitcairn_golden_rlc_registers`, `pitcairn_mgcg_cgcg_init` |
| Cape Verde | `verde_golden_registers`, `verde_golden_rlc_registers`, `verde_mgcg_cgcg_init`, `verde_pg_init` |
| Oland | `oland_golden_registers`, `oland_golden_rlc_registers`, `oland_mgcg_cgcg_init` |
| Hainan | `hainan_golden_registers`, `hainan_golden_registers2`, `hainan_mgcg_cgcg_init` |
| Bonaire | `bonaire_mgcg_cgcg_init`, `bonaire_golden_registers`, `bonaire_golden_common_registers`, `bonaire_golden_spm_registers` |
| Kabini | `kalindi_mgcg_cgcg_init`, `kalindi_golden_registers`, `kalindi_golden_common_registers`, `kalindi_golden_spm_registers` |
| Mullins | `kalindi_mgcg_cgcg_init`, `godavari_golden_registers`, `kalindi_golden_common_registers`, `kalindi_golden_spm_registers` |
| Kaveri | `spectre_mgcg_cgcg_init`, `spectre_golden_registers`, `spectre_golden_common_registers`, `spectre_golden_spm_registers` |
| Hawaii | `hawaii_mgcg_cgcg_init`, `hawaii_golden_registers`, `hawaii_golden_common_registers`, `hawaii_golden_spm_registers` |

The tables are reapplied after every reset and resume. The golden tables contain several of the workaround values that
section 7.6 also writes explicitly (for example `CB_HW_CONTROL` 0x9A10 and the `DB_DEBUG` registers 0x9830 to 0x9838).

### 7.3 PCIe link speed and ASPM (discrete cards)

Skip both on APUs and when the card is not on a PCIe bus. The registers are in the PCIE port space of GFX6 (section 6.2); the GFX7
sequence uses the same register names in its single PCIE space. Sequence from `radeon/si.c`, compared line by line with
`radeon/cik.c`; the GFX7 differences are listed after the ASPM steps.

Raising the speed. Skip it when the GPU sits on the root bus, when the `pcie_gen2` module option is 0, on APUs, when the
card is not PCIe, and when the upstream bridge's maximum link speed is neither 5 nor 8 GT/s. Register fields (PCIE port space on
GFX6, the one PCIE space on GFX7): `PCIE_LC_SPEED_CNTL` [0xA4] `LC_FORCE_EN_SW_SPEED_CHANGE` bit 5, `LC_FORCE_DIS_SW_SPEED_CHANGE`
bit 6, `LC_FORCE_DIS_HW_SPEED_CHANGE` bit 8, `LC_INITIATE_LINK_SPEED_CHANGE` bit 9, `LC_CURRENT_DATA_RATE` bits 14:13;
`PCIE_LC_LINK_WIDTH_CNTL` [0xA2] `LC_LINK_WIDTH` bits 2:0, `LC_RECONFIG_NOW` bit 8, `LC_RENEGOTIATION_SUPPORT` bit 9,
`LC_RENEGOTIATE_EN` bit 10, `LC_UPCONFIGURE_SUPPORT` bit 12, `LC_UPCONFIGURE_DIS` bit 13; `PCIE_LC_STATUS1` (PCIE space 0x28)
`LC_OPERATING_LINK_WIDTH` bits 4:2, `LC_DETECTED_LINK_WIDTH` bits 7:5; `PCIE_LC_CNTL4` [0xB6] `LC_REDO_EQ` bit 5,
`LC_SET_QUIESCE` bit 13.

1. Read `PCIE_LC_SPEED_CNTL`; `LC_CURRENT_DATA_RATE` gives the present rate (0 = 2.5, 1 = 5, 2 = 8 GT/s). Stop when the rate the
   bridge supports (2 for 8 GT/s, 1 for 5 GT/s) is already in use. Stop also when the bridge or the GPU is not a PCIe device.
2. For an 8 GT/s bridge (the current rate is then not 2), redo link equalisation:
   1. Set "hardware autonomous width disable" in the PCI Express link control register of the bridge and of the GPU.
   2. If `LC_OPERATING_LINK_WIDTH` is below `LC_DETECTED_LINK_WIDTH` and `PCIE_LC_LINK_WIDTH_CNTL` has
      `LC_RENEGOTIATION_SUPPORT`: clear `LC_LINK_WIDTH` and `LC_UPCONFIGURE_DIS`, set `LC_LINK_WIDTH` to the detected width and
      set `LC_UPCONFIGURE_SUPPORT`, `LC_RENEGOTIATE_EN` and `LC_RECONFIG_NOW`.
   3. Up to 10 times: stop when the GPU's PCI Express device status has "transactions pending" set; save link control and link
      control 2 of bridge and GPU; set `LC_SET_QUIESCE`, then (separate read-modify-write) `LC_REDO_EQ` in `PCIE_LC_CNTL4`;
      wait 100 ms; restore the saved "hardware autonomous width disable" bit of link control on both ends and the saved Enter
      Compliance (bit 4) and Transmit Margin (bits 9:7) fields of link control 2 on both ends; clear `LC_SET_QUIESCE`.
3. In `PCIE_LC_SPEED_CNTL` set `LC_FORCE_EN_SW_SPEED_CHANGE` and `LC_FORCE_DIS_HW_SPEED_CHANGE` and clear
   `LC_FORCE_DIS_SW_SPEED_CHANGE`; write it.
4. Write the target link speed (1, 2 or 3 for 2.5, 5 or 8 GT/s, matching the bridge's maximum) to the target-link-speed field
   (bits 3:0) of the GPU's PCI Express link control 2 register.
5. Read `PCIE_LC_SPEED_CNTL` again, set `LC_INITIATE_LINK_SPEED_CHANGE`, write it, and poll until the bit reads back 0, 1 µs per
   step up to the register time-out.

ASPM programming (skipped when ASPM is disabled for the device). Every step is a read-modify-write that writes only when the
value changes. PCIE port-space indices are given in brackets (GFX6 numbering).

1. `PCIE_LC_N_FTS_CNTL` [0xA3]: `LC_XMIT_N_FTS` = 0x24 and set `LC_XMIT_N_FTS_OVERRIDE_EN`.
2. `PCIE_LC_CNTL3` [0xB5]: set `LC_GO_TO_RECOVERY`.
3. `PCIE_P_CNTL` (PCIE space 0x40): set `P_IGNORE_EDB_ERR` (bit 6).
4. `PCIE_LC_CNTL` [0xA0]: clear `LC_L0S_INACTIVITY` (bits 11:8) and `LC_L1_INACTIVITY` (bits 15:12), set `LC_PMI_TO_L1_DIS`
   (bit 16); with L0s allowed set `LC_L0S_INACTIVITY` = 7. With L1 allowed also set `LC_L1_INACTIVITY` = 7 and clear
   `LC_PMI_TO_L1_DIS` again, write the register, and continue with step 5; without L1 just write the register and go to step 8.
5. Steps 5 to 7 run only with L1 allowed and PLL power-down in L1 allowed (radeon allows L0s, L1, PLL-off-in-L1 and CLKREQ
   unconditionally once ASPM is enabled by the `aspm` option and the card is PCIe). In `PB0_PIF_PWRDOWN_0` [PHY0 0x12] and
   `PB1_PIF_PWRDOWN_0` [PHY1 0x12] set
   `PLL_POWER_STATE_IN_TXS2_0` (bits 9:7) = 7 and `PLL_POWER_STATE_IN_OFF_0` (bits 12:10) = 7; the same for the `_1` fields in
   `PB0_PIF_PWRDOWN_1` / `PB1_PIF_PWRDOWN_1` [0x13]. On chips other than Oland and Hainan clear the `PLL_RAMP_UP_TIME_n` field of
   `PBx_PIF_PWRDOWN_0` to `_3` [0x12, 0x13, 0x17, 0x18] on both PHYs.
6. `PCIE_LC_LINK_WIDTH_CNTL`: `LC_DYN_LANES_PWR_STATE` (bits 22:21) = 3. `PB0_PIF_CNTL` and `PB1_PIF_CNTL` [0x10]: clear
   `LS2_EXIT_TIME` (bits 19:17), and on Oland and Hainan set it to 5.
7. CLKREQ: when the GPU is not on the root bus and the upstream bridge's PCIe link capabilities advertise clock power management:
   set `LC_ALLOW_PDWN_IN_L1` (bit 17) and `LC_ALLOW_PDWN_IN_L23` (bit 18) in `PCIE_LC_CNTL2` [0xB1]; `THM_CLK_CNTL`: `CMON_CLK_SEL`
   (bits 7:0) = 1, `TMON_CLK_SEL` (bits 15:8) = 1; `MISC_CLK_CNTL`: `DEEP_SLEEP_CLK_SEL` (bits 7:0) = 1, `ZCLK_SEL` (bits 15:8) = 1;
   `CG_CLKPIN_CNTL` (0x660): clear `BCLK_AS_XCLK` (bit 2); `CG_CLKPIN_CNTL_2` (0x664): clear `FORCE_BIF_REFCLK_EN` (bit 3);
   `MPLL_BYPASSCLK_SEL`: `MPLL_CLKOUT_SEL` (bits 15:8) = 4; `SPLL_CNTL_MODE`: clear `SPLL_REFCLK_SEL` (bits 27:26). This moves
   the thermal, deep-sleep and memory-PLL bypass clocks off the PCIe reference clock so that it can stop.
8. `PCIE_CNTL2` (PCIE space 0x1C): set `SLV_MEM_LS_EN` (16), `MST_MEM_LS_EN` (18), `REPLAY_MEM_LS_EN` (19).
9. With L0s allowed: if the `LC_N_FTS` field of `PCIE_LC_N_FTS_CNTL` reads all ones and `PCIE_LC_STATUS1` has both
   `LC_REVERSE_XMIT` and `LC_REVERSE_RCVR` set, clear `LC_L0S_INACTIVITY` in `PCIE_LC_CNTL` again.

GFX7 differences (`radeon/cik.c`): ASPM is also skipped on the APUs; the PIF registers of step 5 and 6 are reached through the
one PCIE space instead of separate PHY spaces; the PLL ramp-up clearing and the `LS2_EXIT_TIME` writes are not done; the clock
registers of step 7 are in the SMC space (`MISC_CLK_CTRL` in place of `MISC_CLK_CNTL`) and `SPLL_CNTL_MODE` is not touched. In
the link-speed sequence the GFX7 code reads `PCIE_LC_STATUS1` from the port space. After each equalisation retry the
link-control-2 fields Enter Compliance (bit 4) and Transmit Margin (bits 9:7) of both the upstream bridge and the GPU are
restored from the values saved before the retry. radeon's GFX7 code (`radeon/cik.c`) ORs the field mask into the saved value
instead of ANDing it, which sets Enter Compliance and a transmit margin of 7 on both ends; radeon's GFX6 code and amdgpu's
GFX6 and GFX7 code (`amd/amdgpu/si.c`, `amd/amdgpu/cik.c`) restore the saved bits. Restore the saved bits, as amdgpu does;
the radeon GFX7 form is a defect of that driver.

### 7.4 Memory controller address map

1. Clear the 32 HDP surface slots: for i = 0 to 31 write 0 to 0x2C14, 0x2C18, 0x2C1C, 0x2C20, 0x2C24, each plus 0x18 * i.
2. Write 0 to `HDP_REG_COHERENCY_FLUSH_CNTL` (0x54A0).
3. Stop the display controllers' access to memory and blank them (the "MC stop" of [DisplayCore.md](DisplayCore.md)): save VGA
   state, disable VGA rendering, blank every enabled CRTC and wait for a frame, then put the MC into blackout
   (`MC_SHARED_BLACKOUT_CNTL` blackout mode 1) and block CPU framebuffer access (`BIF_FB_EN` 0x5490 cleared).
4. Wait until `SRBM_STATUS` shows the MC idle (bits 8 to 12 clear), polling 1 µs up to the time-out.
5. On chips with a display, write `VGA_HDP_CONTROL` (0x328) = `VGA_MEMORY_DISABLE` (bit 4) to lock out the VGA aperture.
6. Write `MC_VM_SYSTEM_APERTURE_LOW_ADDR` = start of video memory >> 12, `MC_VM_SYSTEM_APERTURE_HIGH_ADDR` = end of video
   memory >> 12, `MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR` = address of a scratch page in video memory >> 12.
7. Write `MC_VM_FB_LOCATION` = ((end >> 24) << 16) | (start >> 24), where start and end are the first and last byte address of
   video memory in the GPU's physical address space.
8. Write `HDP_NONSURFACE_BASE` = start >> 8, `HDP_NONSURFACE_INFO` = (2 << 7) | (1 << 30), `HDP_NONSURFACE_SIZE` = 0x3FFFFFFF.
9. Write `MC_VM_AGP_BASE` = 0, `MC_VM_AGP_TOP` = 0x0FFFFFFF, `MC_VM_AGP_BOT` = 0x0FFFFFFF (no AGP aperture).
10. Wait for MC idle again, then undo step 3: leave blackout, re-enable `BIF_FB_EN` (read and write enable bits), unblank.
11. On chips with a display, disable the VGA renderer so it cannot overwrite driver memory.

The video memory start address is the value the firmware left in `MC_VM_FB_LOCATION` (low 16 bits << 24); the drivers keep it and
place the GART range in the largest hole before or after it.

### 7.5 Enabling the VM

The kernel's page table for context 0 is a flat array of 64-bit entries in video memory, one per 4 KiB page of the GART range.

1. `MC_VM_MX_L1_TLB_CNTL` = (0xA << 7) | `ENABLE_L1_TLB` | `ENABLE_L1_FRAGMENT_PROCESSING` | `SYSTEM_ACCESS_MODE_NOT_IN_SYS`
   | `ENABLE_ADVANCED_DRIVER_MODEL` | `SYSTEM_APERTURE_UNMAPPED_ACCESS_PASS_THRU`.
2. `VM_L2_CNTL` = `ENABLE_L2_CACHE` | `ENABLE_L2_FRAGMENT_PROCESSING` | `ENABLE_L2_PTE_CACHE_LRU_UPDATE_BY_WRITE`
   | `ENABLE_L2_PDE0_CACHE_LRU_UPDATE_BY_WRITE` | `EFFECTIVE_L2_QUEUE_SIZE` 7 | `CONTEXT1_IDENTITY_ACCESS_MODE` 1.
3. `VM_L2_CNTL2` = `INVALIDATE_ALL_L1_TLBS` | `INVALIDATE_L2_CACHE`.
4. `VM_L2_CNTL3` = `L2_CACHE_BIGK_ASSOCIATIVITY` | `BANK_SELECT` 4 | `L2_CACHE_BIGK_FRAGMENT_SIZE` 4.
   (amdgpu, both generations, differs in steps 1 to 4: it read-modify-writes the registers instead of writing constants, also
   sets `ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY` in `VM_L2_CNTL`, and puts its fragment size, 9 by default, in both
   `BANK_SELECT` and `L2_CACHE_BIGK_FRAGMENT_SIZE`. In step 8 it sets the fault "default" bits only, and the interrupt-enable
   bits later when the VM-fault interrupt source is enabled; with the `vm_fault_stop` = always option it clears the default
   bits so that faulting accesses are not redirected to the dummy page, which halts the client for debugging.)
5. Context 0: `VM_CONTEXT0_PAGE_TABLE_START_ADDR` = GART start >> 12, `_END_ADDR` = GART end >> 12, `_BASE_ADDR` = table address
   >> 12, `VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR` = dummy page >> 12, `VM_CONTEXT0_CNTL2` = 0, `VM_CONTEXT0_CNTL` =
   `ENABLE_CONTEXT` | `PAGE_TABLE_DEPTH` 0 | `RANGE_PROTECTION_FAULT_ENABLE_DEFAULT`.
6. Write 0 to 0x15D4, 0x15D8 and 0x15DC.
7. Contexts 1 to 15 share the start/end registers of context 1: `VM_CONTEXT1_PAGE_TABLE_START_ADDR` = 0, `_END_ADDR` = number of
   pages of the per-process address space minus 1. Initialise each context's page-table base register (0x153C + 4 * n for n < 8,
   0x1438 + 4 * (n - 8) otherwise) with the context-0 table address >> 12 (radeon restores the last value used before a suspend).
8. `VM_CONTEXT1_PROTECTION_FAULT_DEFAULT_ADDR` = dummy page >> 12, `VM_CONTEXT1_CNTL2` = 4, `VM_CONTEXT1_CNTL` = `ENABLE_CONTEXT`
   | `PAGE_TABLE_DEPTH` 1 | `PAGE_TABLE_BLOCK_SIZE` (block size - 9) | the interrupt-enable and default-enable bits of all six fault
   classes (range, dummy page, PDE0, valid, read, write).
9. GFX7 only: on Kaveri clear `BYPASS_VM` in `CHUB_CONTROL` (0x1864). Then, for each VMID 0 to 15 selected through
   `SRBM_GFX_CNTL`: `SH_MEM_CONFIG` (0x8C34) = default (radeon: 0; amdgpu: unaligned access mode and non-cached memory type in
   the default-type field), `SH_MEM_APE1_BASE` (0x8C2C) = 1, `SH_MEM_APE1_LIMIT` (0x8C30) = 0 (an empty second aperture),
   `SH_MEM_BASES` (0x8C28) = 0; with radeon also `SDMA0_GFX_VIRTUAL_ADDR` and `SDMA0_GFX_APE1_CNTL` of both engines = 0. Restore
   `SRBM_GFX_CNTL` to 0.
10. Flush the TLB of context 0 (section 9.4).

To disable: write 0 to `VM_CONTEXT0_CNTL` and `VM_CONTEXT1_CNTL`, clear the L1 TLB enables in `MC_VM_MX_L1_TLB_CNTL` and the
L2 cache enable in `VM_L2_CNTL`.

### 7.6 Graphics block configuration

1. Write 0 to the 32 HDP surface slots as in 7.4 step 1 (the drivers repeat it here). `GRBM_CNTL` = `GRBM_READ_TIMEOUT` 0xFF.
   `SRBM_INT_CNTL` = 1, `SRBM_INT_ACK` = 1. `BIF_FB_EN` = read enable | write enable.
2. Compute the memory row size from `MC_ARB_RAMCFG` (0x2760), field `NOOFCOLS` (bits 7:6): row kilobytes = 4 * 2^(8 + NOOFCOLS)
   / 1024, capped at 4. The `ROW_SIZE` field of `GB_ADDR_CONFIG` (bits 29:28) is set to 0, 1 or 2 for 1, 2 or 4 KiB; all other
   fields come from the per-chip value in section 3.
3. Write that value to `GB_ADDR_CONFIG` (0x98F8), `DMIF_ADDR_CONFIG`, `DMIF_ADDR_CALC`, `HDP_ADDR_CONFIG` (0x2F48), the tiling
   configuration of both DMA engines (GFX6: `DMA_TILING_CONFIG`; GFX7: `SDMA0_TILING_CONFIG` = value & 0x70 on both engines) and
   the three UVD address configuration registers (`UVD_UDEC_ADDR_CONFIG`, `UVD_UDEC_DB_ADDR_CONFIG`, `UVD_UDEC_DBW_ADDR_CONFIG`).
4. Write the tile-mode table for the chip ([SouthernSeaIslands.TileModes.md](SouthernSeaIslands.TileModes.md)) to `GB_TILE_MODE0`
   onwards and, on GFX7, the macro-tile table to `GB_MACROTILE_MODE0` onwards. Keep a copy: user space reads it (section 17).
5. Render-backend set-up. For each SE and SH (select with `GRBM_GFX_INDEX`) read `CC_RB_BACKEND_DISABLE` (0x98F4); use its
   bits 23:16 only when its bit 0 (valid) is set, otherwise take 0. OR in `GC_USER_RB_BACKEND_DISABLE` (0x9B7C) and shift right
   by 16. Keep the low w bits, where w = RBs per SE / SHs per SE (section 3: 2 on Tahiti, Pitcairn, Cape Verde, Oland, Bonaire,
   Kaveri; 4 on Hawaii; 1 on Hainan, Kabini, Mullins), and place them in one mask of disabled RBs at bit position
   (SE * SHs per SE + SH) * slot width, where the slot width is 4 on Hawaii and 2 on every other chip. The enabled mask is the
   complement of the disabled mask over the low (RBs per SE * SEs) bits. Then, for each SE, build `PA_SC_RASTER_CONFIG`
   (0x28350) by consuming the enabled mask two bits per SH (shift right by 2 after each SH, on Hawaii too): pair 1 selects
   `RB_MAP` value 0, pair 2 selects value 3, pair 3 selects value 2, placed at bit position 2 * (SE * SHs per SE + SH). An empty
   pair (0) selects value 2 on GFX6; on GFX7 it instead sets `PKR_MAP` (bits 9:8) to 3 for the first SH and to 0 for the second.
   Write it with only that SE selected (`SH_BROADCAST_WRITES` set). (This is the radeon algorithm. The amdgpu driver and Mesa
   instead start from the per-chip raster configuration of section 11.3 and patch the `SE_MAP`, `SE_PAIR_MAP`, `PKR_MAP` and
   `RB_MAP_PKRn` fields per SE when backends are missing.)
6. Shader-array set-up: for each SE and SH read `CC_GC_SHADER_ARRAY_CONFIG` (0x89BC) OR `GC_USER_SHADER_ARRAY_CONFIG` (0x89C0);
   the inactive CUs are in bits 31:16. The active-CU bitmap per SH is its complement limited to the CU count. GFX6 only (both
   drivers): with that SE and SH selected, read `SPI_STATIC_THREAD_MGMT_3` and clear in it one bit that belongs to an active CU,
   then write it back. The drivers test the bit positions 0, 1, 3, 6, 10 and 15 in that order (the mask is shifted left by 0, 1,
   2, 3, 4, 5 cumulatively) and clear the first one whose CU is active. The sources do not state the purpose.
7. Write the constants:

   | Register | GFX6 | GFX7 |
   |---|---|---|
   | `CP_QUEUE_THRESHOLDS` | ROQ_IB1 start 0x16, ROQ_IB2 start 0x2B | not written |
   | `CP_MEQ_THRESHOLDS` | MEQ1 start 0x30, MEQ2 start 0x60 | MEQ1 start 0x30, MEQ2 start 0x60 |
   | `SX_DEBUG_1` | from golden table | 0x20 |
   | `TA_CNTL_AUX` | - | 0x00010000 |
   | `SPI_CONFIG_CNTL` | - | OR 0x03000000 |
   | `SPI_CONFIG_CNTL_1` | `VTX_DONE_DELAY` 4 | `VTX_DONE_DELAY` 4 |
   | `SQ_CONFIG` | 0 | 1 |
   | `DB_DEBUG` | from golden table | 0 |
   | `DB_DEBUG2` | from golden table | clear 0xF00FFFFF, set 0x00000400 |
   | `DB_DEBUG3` | from golden table | clear 0x0002021C, set 0x00020200 |
   | `CB_HW_CONTROL` | from golden table | clear 0x00010000, set 0x00018208 |
   | `PA_SC_FIFO_SIZE` | the four FIFO sizes of section 3 | same |
   | `VGT_NUM_INSTANCES` | 1 | 1 |
   | `CP_PERFMON_CNTL` | 0 | 0 |
   | `PA_SC_FORCE_EOV_MAX_CNTS` | clock count 4095, rectangle count 255 | same |
   | `VGT_CACHE_INVALIDATION` | `CACHE_INVALIDATION` = VC_AND_TC, `AUTO_INVLD_EN` = ES_AND_GS_AUTO | same |
   | `VGT_GS_VERTEX_REUSE` | 16 | 16 |
   | `PA_SC_LINE_STIPPLE_STATE` | 0 | 0 |
   | `CB_PERFCOUNTER0_SELECT0` .. `3_SELECT1` | 0 | 0 |
   | `HDP_MISC_CNTL` | OR `HDP_FLUSH_INVALIDATE_CACHE` | same |
   | `HDP_HOST_PATH_CNTL` | rewritten with its own value | same |
   | `PA_CL_ENHANCE` | `CLIP_VTX_REORDER_ENA`, `NUM_CLIP_SEQ` 3 | same |
   | `PA_SC_ENHANCE` | - | OR `ENABLE_PA_SC_OUT_OF_ORDER` |

8. Wait 50 µs.

### 7.7 RLC

GFX6:

1. Stop: `RLC_CNTL` = 0; disable the context busy/empty interrupts in `CP_INT_CNTL_RING0`; wait until
   `RLC_SERDES_MASTER_BUSY_0` and `_1` (0xC464, 0xC468) read 0.
2. Reset: set `SOFT_RESET_RLC` in `GRBM_SOFT_RESET`, wait 50 µs, clear it, wait 50 µs.
3. Initialise power gating and clock gating (section 15).
4. `RLC_RL_BASE` = 0, `RLC_RL_SIZE` = 0, `RLC_LB_CNTL` = 0, `RLC_LB_CNTR_MAX` = 0xFFFFFFFF, `RLC_LB_CNTR_INIT` = 0,
   `RLC_LB_INIT_CU_MASK` = 0xFFFFFFFF, `RLC_MC_CNTL` = 0, `RLC_UCODE_CNTL` = 0.
5. Load the microcode: for i = 0 to size - 1 write i to `RLC_UCODE_ADDR` and word i to `RLC_UCODE_DATA`; then `RLC_UCODE_ADDR` = 0.
6. Enable load balancing per watt only with DDR3 memory (`MC_SEQ_MISC0` bits 31:28 = 0xB): set or clear `LOAD_BALANCE_ENABLE` in
   `RLC_LB_CNTL`; when disabling also select all SEs and SHs and write `SPI_LB_CU_MASK` = 0x00FF.
7. `RLC_CNTL` = `RLC_ENABLE`; enable the context busy/empty interrupts again; wait 50 µs.

GFX7 differs as follows. Stopping (step 1) waits, for every SE and SH, until `RLC_SERDES_CU_MASTER_BUSY` (0xC484) reads 0,
then until the SE, GC, TC0 and TC1 master bits of `RLC_SERDES_NONCU_MASTER_BUSY` (0xC488) read 0 (each wait up to the register
time-out). Directly after the stop, and before the reset, clear `CGCG_EN` and `CGLS_EN` (low 2 bits) of `RLC_CGCG_CGLS_CTRL`
(0xC424). Step 4 becomes `RLC_LB_CNTR_INIT` = 0, `RLC_LB_CNTR_MAX` = 0x00008000, then with all instances selected
`RLC_LB_INIT_CU_MASK` = 0xFFFFFFFF, `RLC_LB_PARAMS` = 0x00600408, `RLC_LB_CNTL` = 0x80000004, then `RLC_MC_CNTL` = 0,
`RLC_UCODE_CNTL` = 0. The microcode is written through `RLC_GPM_UCODE_ADDR` / `_DATA` (0xC388 / 0xC38C), the GFX7 way: write 0 to
the address register once, then every word to the data register (it auto-increments), then write the address register again
with 0 for a legacy file or with the header's `ucode_version` for a new-format file. Legacy sizes: 2048 words (Bonaire, Hawaii),
2560 words (Kaveri, Kabini, Mullins). Step 6 always disables load balancing on GFX7 (clear `LOAD_BALANCE_ENABLE`, bit 0 of
`RLC_LB_CNTL`; no `SPI_LB_CU_MASK` write). Bonaire additionally writes `RLC_DRIVER_DMA_STATUS` (0xC378) = 0 before the enable.
On GFX6 the RLC microcode is written with the address register set before every word (step 5), for both file formats.

### 7.8 Command processor

Microcode load (both generations):

1. Halt: `CP_ME_CNTL` = `CP_ME_HALT` | `CP_PFP_HALT` | `CP_CE_HALT`; wait 50 µs. On GFX7 also `CP_MEC_CNTL` = both halt bits.
   On GFX6 write `SCRATCH_UMSK` = 0 as well.
2. PFP: `CP_PFP_UCODE_ADDR` = 0, write every word to `CP_PFP_UCODE_DATA`, then `CP_PFP_UCODE_ADDR` = 0 (GFX7 with a new-format
   file: write the firmware version there instead).
3. CE: the same through `CP_CE_UCODE_ADDR` / `CP_CE_UCODE_DATA`.
4. ME: `CP_ME_RAM_WADDR` = 0, write every word to `CP_ME_RAM_DATA`, then `CP_ME_RAM_WADDR` = 0 (or the version, as above).
   The GFX6 driver finally writes 0 to `CP_PFP_UCODE_ADDR`, `CP_CE_UCODE_ADDR`, `CP_ME_RAM_WADDR` and `CP_ME_RAM_RADDR`.
5. MEC (GFX7): `CP_MEC_ME1_UCODE_ADDR` = 0, data words to `CP_MEC_ME1_UCODE_DATA`, address = 0 (or version). On Kaveri repeat for
   the second engine through the `ME2` pair, using the `mec2` image when a new-format file set is present, otherwise the same image.

Ring set-up, GFX6 (three rings: 0 graphics, 1 and 2 compute):

1. `CP_SEM_WAIT_TIMER` = 0, `CP_SEM_INCOMPLETE_TIMER_CNTL` = 0, `CP_RB_WPTR_DELAY` = 0, `CP_DEBUG` = 0,
   `SCRATCH_ADDR` = (write-back page address + scratch offset) >> 8 (low 32 bits).
2. For each ring n: `CP_RBn_CNTL` = log2(ring size in bytes / 8) | (log2(4096 / 8) << 8) (the second field is the read-pointer
   report block size), OR `RB_RPTR_WR_ENA`; `CP_RBn_WPTR` = 0; `CP_RBn_RPTR_ADDR` = write-back slot address & 0xFFFFFFFC,
   `CP_RBn_RPTR_ADDR_HI` = bits 39:32; for ring 0 `SCRATCH_UMSK` = 0xFF when write-back is used, otherwise set `RB_NO_UPDATE` in
   the control value and `SCRATCH_UMSK` = 0; wait 1 ms; write the control value again without `RB_RPTR_WR_ENA`;
   `CP_RBn_BASE` = ring address >> 8.
3. Start (ring 0, with the CP still halted for the first packet): emit `ME_INITIALIZE` with 6 body words 1, 0, (hardware contexts
   - 1), `DEVICE_ID` 1 (1 << 16), 0, 0; emit `SET_BASE` with base index 3 (CE partition) and data 0xC000, 0xE000; commit; un-halt
   by writing `CP_ME_CNTL` = 0. Then emit the start-up state of 7.12 and commit.
4. On each compute ring emit `CLEAR_STATE` with the compute shader-type bit and one body word 0.
5. Run the ring tests (7.11).

Ring set-up, GFX7 (one graphics ring):

1. `CP_SEM_WAIT_TIMER` = 0, and except on Hawaii `CP_SEM_INCOMPLETE_TIMER_CNTL` = 0; `CP_RB_WPTR_DELAY` = 0; `CP_RB_VMID` = 0;
   `SCRATCH_ADDR` as above.
2. Ring 0 as for GFX6, plus `CP_RB0_BASE_HI` = ring address bits 39:32 (after >> 8, the upper half).
3. Start: write by MMIO `CP_MAX_CONTEXT` = hardware contexts - 1, `CP_ENDIAN_SWAP` = 0, `CP_DEVICE_ID` = 1; un-halt
   (`CP_ME_CNTL` = 0); emit `SET_BASE` (base index 3, CE partition) with 0x8000, 0x8000; then the start-up state of 7.12.

### 7.9 Compute queues (GFX7)

Hardware: one MEC on Bonaire, Hawaii, Kabini and Mullins, two on Kaveri; 4 pipes per MEC; 8 queues per pipe. The Linux drivers use
only a few queues (radeon: MEC 1 pipe 0 queues 0 and 1; amdgpu: up to 8 queues spread over the pipes of MEC 1).

1. Un-halt the MEC: `CP_MEC_CNTL` = 0; wait 50 µs.
2. `CP_CPF_DEBUG` (0xC200) OR (1 << 23) (radeon).
3. For each MEC pipe in use, select it with `SRBM_GFX_CNTL` (MEID 1 or 2, pipe) and program its end-of-pipe (EOP) buffer:
   `CP_HPD_EOP_BASE_ADDR` (0xC904) = address >> 8, `CP_HPD_EOP_BASE_ADDR_HI` (0xC908) = upper 32 bits of the address >> 8,
   `CP_HPD_EOP_VMID` (0xC90C) = 0, `CP_HPD_EOP_CONTROL` (0xC910) = keep other bits, `EOP_SIZE` field = log2(2048 / 8). Each pipe
   has a buffer of 2 * 2048 bytes, cleared to zero.
4. For each queue, allocate one page for its memory queue descriptor (MQD, layout below), select the queue through
   `SRBM_GFX_CNTL` (MEID, pipe, queue) and program:
   1. `CP_PQ_WPTR_POLL_CNTL` (0xC20C): clear `WPTR_POLL_EN` (bit 31).
   2. `CP_HQD_PQ_DOORBELL_CONTROL`: set `DOORBELL_EN` when doorbells are used, else clear it.
   3. If `CP_HQD_ACTIVE` (0xC91C) bit 0 is set, request a dequeue: `CP_HQD_DEQUEUE_REQUEST` (0xC974) = 1, poll until
      `CP_HQD_ACTIVE` bit 0 clears (1 µs steps up to the time-out), then write `CP_HQD_DEQUEUE_REQUEST` = 0, `CP_HQD_PQ_RPTR` = 0,
      `CP_HQD_PQ_WPTR` = 0.
   4. `CP_MQD_BASE_ADDR` (0xC914) = MQD address & 0xFFFFFFFC, `CP_MQD_BASE_ADDR_HI` (0xC918) = upper 32 bits; `CP_MQD_CONTROL`
      (0xC99C): clear the VMID field.
   5. `CP_HQD_PQ_BASE` (0xC934) = ring address >> 8, `CP_HQD_PQ_BASE_HI` (0xC938) = upper half of that.
   6. `CP_HQD_PQ_CONTROL` (0xC958): `QUEUE_SIZE` = log2(ring bytes / 8), `RPTR_BLOCK_SIZE` (bits 13:8) = log2(4096 / 8), clear
      `UNORD_DISPATCH`, `ROQ_PQ_IB_FLIP`, `PQ_VOLATILE`, set `PRIV_STATE` and `KMD_QUEUE`.
   7. `CP_HQD_PQ_WPTR_POLL_ADDR` (0xC948) = write-pointer shadow address & 0xFFFFFFFC, `_HI` (0xC94C) = upper bits & 0xFFFF;
      `CP_HQD_PQ_RPTR_REPORT_ADDR` (0xC940) and `_HI` (0xC944) likewise for the read-pointer shadow.
   8. `CP_HQD_PQ_DOORBELL_CONTROL`: `DOORBELL_OFFSET` = doorbell slot, `DOORBELL_EN` set, `DOORBELL_SOURCE` and `DOORBELL_HIT`
      clear (or the whole register 0 without doorbells).
   9. `CP_HQD_PQ_WPTR` (0xC954) = 0; `CP_HQD_VMID` (0xC920) = 0; `CP_HQD_QUANTUM`: enable, scale 1, duration 10 (amdgpu);
      `CP_HQD_ACTIVE` = 1.
   10. Copy every value written, and the current values of the remaining `CP_HQD_*` registers, into the MQD.
5. Restore `SRBM_GFX_CNTL` = 0 and test each queue's ring.

MQD layout: word-exact in [SouthernSeaIslands.Structures.md](SouthernSeaIslands.Structures.md) (amdgpu `struct cik_mqd` in
`amd/include/cik_structs.h`, radeon `struct bonaire_mqd` in `radeon/cik.c`). Word 0 is the header 0xC0310800; words 1 to 48
mirror the `COMPUTE_*` registers (static thread management words all 0xFFFFFFFF); words 51 to 85 mirror the 35 consecutive queue
registers `CP_MQD_BASE_ADDR` (0xC914) to `CP_MQD_CONTROL` (0xC99C) in register order. The amdgpu driver fills the MQD in memory
first (step 4 values; the registers it does not set are copied from their current contents; `CP_HQD_PQ_CONTROL` also gets
`ENDIAN_SWAP` = 2 on a big-endian host) and then, with the queue selected and `WPTR_POLL_EN` cleared, writes MQD words 54 to 85
to registers `CP_HQD_VMID` (0xC920) through `CP_MQD_CONTROL` in order, and finally words 51 to 53 to `CP_MQD_BASE_ADDR`,
`CP_MQD_BASE_ADDR_HI` and `CP_HQD_ACTIVE`, so that the queue becomes active only after everything else is in place.

### 7.10 DMA engines

GFX6, for each engine:

1. Stop: clear `DMA_RB_ENABLE` (bit 0) of `DMA_RB_CNTL`. Soft-reset both engines once: set the DMA and DMA1 bits of
   `SRBM_SOFT_RESET`, read back, wait 50 µs, clear.
2. `DMA_SEM_INCOMPLETE_TIMER_CNTL` = 0, `DMA_SEM_WAIT_FAIL_TIMER_CNTL` = 0.
3. `DMA_RB_CNTL` = log2(ring bytes / 4) << 1; `DMA_RB_RPTR` = 0; `DMA_RB_WPTR` = 0.
4. `DMA_RB_RPTR_ADDR_HI` = write-back slot address bits 39:32, `DMA_RB_RPTR_ADDR_LO` = low bits & 0xFFFFFFFC; when write-back is
   used set `DMA_RPTR_WRITEBACK_ENABLE` (bit 12) in the control value.
5. `DMA_RB_BASE` = ring address >> 8.
6. `DMA_IB_CNTL` = `DMA_IB_ENABLE` (bit 0) | `CMD_VMID_FORCE` (bit 31).
7. `DMA_CNTL`: clear `CTXEMPTY_INT_ENABLE` (bit 28).
8. `DMA_RB_WPTR` = current write pointer << 2; `DMA_RB_CNTL` = control value | `DMA_RB_ENABLE`.

The ring pointers are byte offsets: pointer in words = (register & 0x3FFFC) >> 2.

GFX7 SDMA:

1. Halt both engines: set `SDMA_HALT` (bit 0) in `SDMA0_ME_CNTL` of each; clear the ring enable (bit 0 of `SDMA0_GFX_RB_CNTL`) and
   the IB enable (bit 0 of `SDMA0_GFX_IB_CNTL`).
2. Soft reset: set the SDMA and SDMA1 bits in `SRBM_SOFT_RESET`, read back, wait 50 µs, clear, read back.
3. Load the microcode into each engine while halted: `SDMA0_UCODE_ADDR` = 0; write every word to `SDMA0_UCODE_DATA`; then write the
   constant 64 (the legacy firmware version) to `SDMA0_UCODE_DATA`. The amdgpu driver uses a separate file for engine 1
   (`_sdma1.bin`), radeon the same image for both.
4. Un-halt: clear `SDMA_HALT`.
5. `SDMA0_CNTL`: clear `AUTO_CTXSW_ENABLE` (context switching off).
6. Per engine: `SDMA0_SEM_INCOMPLETE_TIMER_CNTL` = 0, `SDMA0_SEM_WAIT_FAIL_TIMER_CNTL` = 0; `SDMA0_GFX_RB_CNTL` = log2(ring bytes
   / 4) << 1; `SDMA0_GFX_RB_RPTR` = 0, `_WPTR` = 0; `SDMA0_GFX_RB_RPTR_ADDR_HI` / `_LO` = write-back slot (low & 0xFFFFFFFC), with
   `SDMA_RPTR_WRITEBACK_ENABLE` (bit 12) in the control value; `SDMA0_GFX_RB_BASE` = ring address >> 8, `_BASE_HI` = ring address
   >> 40; `SDMA0_GFX_RB_WPTR` = write pointer << 2; `SDMA0_GFX_RB_CNTL` = control value | enable; `SDMA0_GFX_IB_CNTL` = enable.

### 7.11 Self-tests

- Graphics ring: write 0xCAFEDEAD to a scratch register by MMIO, emit a packet that sets the same register to 0xDEADBEEF
  (`SET_CONFIG_REG` on GFX6, `SET_UCONFIG_REG` on GFX7; one register, one value), commit, and poll the register by MMIO for the
  new value, 1 µs per step up to the time-out.
- Indirect buffer: the same packet placed in an IB that is submitted with a fence; wait for the fence interrupt (1 s), then poll.
- DMA: emit a `WRITE` packet storing 0xDEADBEEF into a word of the write-back page that was preset to 0xCAFEDEAD; poll that word.
  GFX6: header `DMA_PACKET(WRITE, count 1)`, address low & 0xFFFFFFFC, address high & 0xFF, data. GFX7: header `SDMA_PACKET(WRITE,
  LINEAR)`, address low, address high, count 1, data.

### 7.12 Clear-state buffer

The clear-state buffer is given to the RLC (section 15.3), and the amdgpu driver also emits it once on the graphics ring at
start-up. Contents, in order:

1. `PREAMBLE_CNTL` with body `PREAMBLE_BEGIN_CLEAR_STATE` (2 << 28).
2. `CONTEXT_CONTROL` with body 0x80000000, 0x80000000.
3. For every extent of [SouthernSeaIslands.ClearState.md](SouthernSeaIslands.ClearState.md): `SET_CONTEXT_REG` with (count)
   values; the first body word is the extent's first register index minus 0xA000.
4. `SET_CONTEXT_REG` for `PA_SC_RASTER_CONFIG` (index 0xD4): one word on GFX6, two words (`PA_SC_RASTER_CONFIG` and `_1`) on GFX7,
   with the per-chip values of section 11.3.
5. `PREAMBLE_CNTL` with body `PREAMBLE_END_CLEAR_STATE` (3 << 28).
6. `CLEAR_STATE` with body 0.

When emitted on the ring at start-up it is followed by `SET_CONTEXT_REG` index 0x316 with the values 0x0000000E and 0x00000010
(`VGT_VERTEX_REUSE_BLOCK_CNTL` = 14, `VGT_OUT_DEALLOC_CNTL` = 16). The radeon driver emits a similar frame at ring start-up
but replaces steps 3 and 4 with its own default-state list of `SET_CONTEXT_REG` packets (`si_blit_shaders.h`,
`cik_blit_shaders.h`), given register by register in
[SouthernSeaIslands.DefaultState.md](SouthernSeaIslands.DefaultState.md). On GFX6 radeon emits no `CONTEXT_CONTROL` (step 2 is
left out: `PREAMBLE_CNTL` begin, the list, `PREAMBLE_CNTL` end, `CLEAR_STATE` 0, the 0x316 pair); on GFX7 it emits `SET_BASE`
(CE partition 0x8000, 0x8000) first and then steps 1 and 2, the list, steps 5 and 6 and the 0x316 pair. Either way the result is
a hardware context holding sane defaults.

## 8. Firmware

### 8.1 Files

radeon loads from `radeon/`, amdgpu from `amdgpu/`. Lower-case names are the current container format (8.2); radeon falls back
to the upper-case legacy files, which are raw big-endian word arrays without a header.

| Image | Purpose | GFX6 files | GFX7 files |
|---|---|---|---|
| pfp | CP prefetch parser | `<chip>_pfp.bin` | `<chip>_pfp.bin` |
| me | CP micro engine | `<chip>_me.bin` | `<chip>_me.bin` |
| ce | CP constant engine | `<chip>_ce.bin` | `<chip>_ce.bin` |
| mec | compute micro engine | - | `<chip>_mec.bin`; Kaveri also `kaveri_mec2.bin` |
| rlc | run list controller | `<chip>_rlc.bin` | `<chip>_rlc.bin` |
| mc | memory controller sequencer | `<chip>_mc.bin`, or `si58_mc.bin` | `bonaire_mc.bin`, `hawaii_mc.bin` (none on APUs) |
| sdma | SDMA engines | - | `<chip>_sdma.bin` (amdgpu also `<chip>_sdma1.bin`) |
| smc | power management controller | `<chip>_smc.bin`, variants below | `bonaire_smc.bin`, `hawaii_smc.bin`, `_k_` variants (none on APUs) |
| uvd, vce | video | see [VideoCodecs.md](VideoCodecs.md) | see [VideoCodecs.md](VideoCodecs.md) |

`<chip>` is `tahiti`, `pitcairn`, `verde`, `oland`, `hainan`, `bonaire`, `hawaii`, `kaveri`, `kabini` or `mullins`. Legacy radeon
names use `TAHITI`, `PITCAIRN`, `VERDE`, `OLAND`, `HAINAN`, `BONAIRE`, `HAWAII`, `KAVERI`, `KABINI`, `MULLINS`, with an additional
`_mc2.bin` tried before `_mc.bin`.

Variant selection:

- MC, GFX6: use `si58_mc.bin` when `(MC_SEQ_MISC0 & 0xFF000000) >> 24` equals 0x58, else the chip's file.
- SMC, GFX6, by PCI revision and device ID (`radeon/si.c`, `amd/pm/legacy-dpm/si_dpm.c`):

  | Chip | Condition | File |
  |---|---|---|
  | Pitcairn | revision 0x81 and device 0x6810 or 0x6811 | `pitcairn_k_smc.bin` |
  | Cape Verde | device 0x6820 with revision 0x81 or 0x83; device 0x6821 with revision 0x83 or 0x87; revision 0x87 with device 0x6823 or 0x682B | `verde_k_smc.bin` |
  | Oland | revision 0x81 with device 0x6600, 0x6604, 0x6605 or 0x6610; revision 0x83 with device 0x6610 | `oland_k_smc.bin` |
  | Hainan | revision 0x81 with device 0x6660; revision 0x83 with device 0x6660, 0x6663, 0x6665 or 0x6667 | `hainan_k_smc.bin` |
  | Hainan | revision 0xC3 with device 0x6665 | `banks_k_2_smc.bin` |
  | any | otherwise | `<chip>_smc.bin` |

- SMC, GFX7 (radeon): Bonaire with revision 0x80 or 0x81, or device 0x665F, uses `bonaire_k_smc.bin`; Hawaii with revision 0x80
  uses `hawaii_k_smc.bin`.

Rules: all images of one device must be of the same format; a mix of legacy and new files is an error. A missing SMC image is not
fatal (power management is then disabled); a missing MC image is fatal on discrete cards unless the memory controller is already
running.

Legacy image sizes (32-bit words unless noted), used to validate legacy files:

| Image | GFX6 | GFX7 |
|---|---|---|
| PFP, ME, CE | 2144 each | 2144 each |
| MEC | - | 4192 |
| RLC | 2048 | 2048 (Bonaire, Hawaii), 2560 (Kaveri, Kabini, Mullins) |
| MC | 7769; `mc2`: Tahiti 7808, Pitcairn 7775, Cape Verde 7875, Oland and Hainan 7863 | Bonaire 7866 (`mc2` 7948), Hawaii 7933 (`mc2` 8091) |
| SDMA | - | 1050 |
| SMC (bytes) | Tahiti 0xF458, Pitcairn 0xE9F4, Cape Verde 0xEBE4, Oland 0xE7B4, Hainan 0xE67C; load address 0x10000 | Bonaire and Hawaii 0x1FDEC; load address 0x20000 |

Legacy MC files do not carry the MC I/O table; the driver supplies it (`*_io_mc_regs` in the GoldenRegisters companion, 36 pairs).
Legacy CP images of GFX7 carry jump tables of 96 words at word offset 2048 (PFP, ME, CE) and 4096 (MEC), used in section 15.3.

### 8.2 Container format

All fields little-endian. Every new-format file starts with the common header; the driver checks that the file size equals
`size_bytes` and otherwise rejects it.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | `size_bytes`: size of the whole file |
| 4 | 4 | `header_size_bytes` |
| 8 | 2 | `header_version_major` |
| 10 | 2 | `header_version_minor` |
| 12 | 2 | `ip_version_major` |
| 14 | 2 | `ip_version_minor` |
| 16 | 4 | `ucode_version` |
| 20 | 4 | `ucode_size_bytes` |
| 24 | 4 | `ucode_array_offset_bytes`: offset of the payload from the start of the file |
| 28 | 4 | `crc32` |

Type-specific fields follow at offset 32, each 4 bytes, in this order:

| Type | Fields after the common header |
|---|---|
| MC v1.0 | `io_debug_size_bytes`, `io_debug_array_offset_bytes` (pairs of index and data words) |
| SMC v1.0 | `ucode_start_addr` |
| PFP, ME, CE, MEC ("gfx") v1.0 | `ucode_feature_version`, `jt_offset`, `jt_size` (jump table position and length in words inside the payload) |
| RLC v1.0 | `ucode_feature_version`, `save_and_restore_offset`, `clear_state_descriptor_offset`, `avail_scratch_ram_locations`, `master_pkt_description_offset` |
| SDMA v1.0 | `ucode_feature_version`, `ucode_change_version`, `jt_offset`, `jt_size` |

Payload words of new-format files are little-endian; legacy files are big-endian and each word must be byte-swapped. The general
container family is described in [FirmwarePspSmu.md](FirmwarePspSmu.md).

### 8.3 MC microcode load (discrete cards)

Only when the sequencer is not running, that is when `RUN` (bit 0) of `MC_SEQ_SUP_CNTL` (0x28C8) is 0:

1. `MC_SEQ_SUP_CNTL` = 0x00000008, then 0x00000010 (reset the engine, then enable writing).
2. Write each (index, data) pair of the I/O table to `MC_SEQ_IO_DEBUG_INDEX` and `MC_SEQ_IO_DEBUG_DATA`.
3. Quirk, Bonaire device 0x6649 with `(MC_SEQ_MISC0 & 0xFF00) == 0x5600`: additionally index 5 = 0x00000023, index 9 = 0x000001F0.
4. Write every payload word to `MC_SEQ_SUP_PGM` (0x28CC).
5. `MC_SEQ_SUP_CNTL` = 0x00000008, 0x00000004, 0x00000001 (reset, halt cleared, run).
6. Poll `MC_SEQ_TRAIN_WAKEUP_CNTL` (0x28E8) for `TRAIN_DONE_D0` (bit 30), then for `TRAIN_DONE_D1` (bit 31), 1 µs per step up to
   the time-out each. The drivers continue even when training does not complete.

### 8.4 SMC firmware load and start

GFX6 (`radeon/si_smc.c`):

1. Reset the SMC: read `CB_CGTT_SCLK_CTRL` four times (a short delay; the value is discarded), then set `RST_REG` (bit 0) in
   `SMC_SYSCON_RESET_CNTL` (SMC space 0x80000000). Stop its clock: set `CK_DISABLE` (bit 0)
   in `SMC_SYSCON_CLOCK_CNTL_0` (SMC space 0x80000004).
2. Load: check that the size is a multiple of 4. Write the load address to `SMC_IND_INDEX_0`, set auto-increment in
   `SMC_IND_ACCESS_CNTL`, write the image as 32-bit words to `SMC_IND_DATA_0`, each word assembled most significant byte first
   from the byte stream, then clear auto-increment.
3. Write the driver tables (state table, MC register table, arbiter table, SPLL table, CAC, DTE; layouts in
   [SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md)) at the addresses found in the firmware header: the header is at SMC
   address 0x10000, and its words at offsets 0x0C soft registers, 0x10 state table, 0x14 fan table, 0x18 CAC configuration, 0x24
   MC register table, 0x30 arbiter table, 0x38 SPLL table, 0x40 DTE configuration, 0x48 PAPM parameters hold the addresses.
4. Start: write the four bytes 0x0E, 0x00, 0x40, 0x40 to SMC address 0 (a jump to the entry point), enable the clock (clear
   `CK_DISABLE`), release reset (clear `RST_REG`).
5. The SMC is "running" when `RST_REG` is clear and `CK_DISABLE` is clear. Waiting for it to go idle polls
   `SMC_SYSCON_CLOCK_CNTL_0` for `CKEN` (bit 24) to clear.

GFX7 discrete (`radeon/ci_smc.c`, `ci_dpm.c`): wait for `BOOT_SEQ_DONE` in `RCU_UC_EVENTS` (SMC space 0xC0000004); write
`SMC_SYSCON_MISC_CNTL` (0x80000010) = 1; stop the clock; assert reset; load the image at its start address (0x20000 for legacy
files) with auto-increment as above. The firmware header (`SMU7_Firmware_Header`) is at 0x20000. Start with the jump bytes
0xE0, 0x00, 0x80, 0x40 at address 0, clock on, reset released. "Running" means clock enabled and `SMC_PC_C` (0x80000370) at or
above 0x20100.

Byte order: values written to SMC RAM are big-endian. A partial word at the end of a block is merged with the existing contents
of that word. Addresses passed to the word accessors must be multiples of 4 and below the SRAM limit taken from the firmware.

APUs have no SMC image: the SMU firmware is part of the system firmware and only the message interface is used (section 6.4).

### 8.5 Protocol after load

Power management is driven by one-byte messages (section 6.4) such as "enable DPM", "set fan speed", "UVD power on/off",
"switch to software state", listed in [SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md). The RLC, CP and SDMA firmwares have
no message protocol; the RLC is controlled through its registers (section 15), the CP through PM4.

## 9. Memory management

### 9.1 Address spaces

- **GPU physical ("MC") address space**, 40 bits. Video memory occupies the range given by `MC_VM_FB_LOCATION`. The GART range is
  a second range of the same space, placed by the driver next to video memory, and translated by VM context 0.
- **VM contexts 1 to 15**: per-process virtual address spaces, selected per command buffer by a 4-bit VMID. Each has a page
  directory whose address is in that context's page-table base register. Address 0 upwards; the size is set once for all
  contexts with `VM_CONTEXT1_PAGE_TABLE_END_ADDR`.
- radeon defaults: 8 GiB per process (module parameter `vm_size`, a power of two from 1 to 1024 GiB; number of pages = size in
  GiB << 18). With b = log2(size in GiB) + 18 bits translated by directory plus tables, the page-table block size is b - 9 for
  sizes up to 8 GiB (so the directory has 512 entries and fits in one page; 12 bits for the 8 GiB default, a page table then
  maps 2^12 pages = 16 MiB) and (b + 3) / 2 above that. A block size given by parameter must be at least 9.
- amdgpu: at least 64 GiB per process, two levels, default fragment size 9 (2 MiB), address space capped at 40 bits; the block
  size is derived from the address-space size by the common code ([AmdgpuCore.md](AmdgpuCore.md)). The kernel reserves VMIDs: 0 for
  itself, 1 to 7 for graphics clients, 8 to 15 for the compute (KFD) interface.
- GART size: radeon defaults to 2 GiB on these chips (module parameter `gartsize`); amdgpu uses 1 GiB on GFX7 and on Tahiti,
  Pitcairn, Cape Verde and Oland (whose UVD and VCE cannot use per-process address spaces and need GART room), and 256 MiB on
  Hainan.

### 9.2 Page-table entry format

Entries are 64 bits, little-endian, the same for the flat table of context 0, for page-directory entries and for page-table
entries.

| Bits | Name | Meaning |
|---|---|---|
| 0 | VALID | Entry is valid |
| 1 | SYSTEM | Page is system memory (not video memory) |
| 2 | SNOOPED | Use snooped (cache-coherent) bus access for system pages |
| 4 | EXECUTABLE | Defined by the common amdgpu code; not supported on GFX6/GFX7 and always cleared |
| 5 | READABLE | Read permission |
| 6 | WRITEABLE | Write permission |
| 11:7 | FRAGMENT | log2 of the size, in 4 KiB pages, of the contiguous, equally mapped block this entry belongs to (0 = 4 KiB, 4 = 64 KiB, 6 = 256 KiB, 9 = 2 MiB). A hint that lets the TLB cover the block with one entry |
| 39:12 | ADDRESS | Physical page address (bits 39:12 of the MC address) |

A page-directory entry holds the address of a page table with VALID set. Other high bits used by later generations (PRT bit 51,
PDE-as-PTE bit 54 and so on) are not implemented by this hardware and must be zero. GART entries for system pages are written as
address | VALID | SYSTEM | READABLE | WRITEABLE (plus SNOOPED when requested). An unmapped page is written as 0.

The fragment field must describe a block that is aligned to its own size in both virtual and physical address; the drivers use
the largest power of two that fits and that the `BANK_SELECT` / `L2_CACHE_BIGK_FRAGMENT_SIZE` set-up allows (4, that is 64 KiB,
in radeon; the configured fragment size in amdgpu).

### 9.3 Updating page tables

Page tables live in video memory. They can be written by the CPU through the framebuffer aperture, or by the GPU itself, which
the drivers prefer for large updates:

- GFX6 DMA: a `WRITE` packet with the entries as data (at most 0xFFFFE words per packet), a `COPY` packet to copy entries from
  another table (at most 0xFFFF8 bytes), or the page-table generate packet: header (2 << 28) | (1 << 26) | (1 << 21) | (number
  of data words, 2 per entry, at most 0xFFFFE), then destination address low, destination address high & 0xFF, flags low, flags
  high (0), first value low, first value high, increment low, increment high (0). The engine writes count entries, entry i =
  (value + i * increment) | flags.
- GFX7 SDMA: `WRITE` (linear) with destination low, high, word count, data; `COPY` (linear) of at most 0x1FFFF8 bytes; or
  `GENERATE_PTE_PDE` (opcode 12): header, destination low, destination high, flags low, flags high (0), value low, value high,
  increment low, increment high (0), entry count (at most 0x7FFFF).

An IB that holds these packets is padded to a multiple of 8 words with NOP packets.

### 9.4 TLB flush

1. Flush the HDP cache so that CPU writes to the tables have reached memory: write `HDP_MEM_COHERENCY_FLUSH_CNTL` (0x5480) = 1
   (the radeon GFX7 path writes 0; the amdgpu path writes 1 on both generations).
2. Write `VM_INVALIDATE_REQUEST` (0x1478) with bit n set for each context n to flush. amdgpu then reads
   `VM_INVALIDATE_RESPONSE` once; neither driver polls it.

From a command stream (after changing a process's page directory), on the graphics or compute ring:

1. `WRITE_DATA` (engine select as in section 10.4, destination "register") writing the new directory address >> 12 to the
   context's page-table base register.
2. GFX7 only: select the VMID through a register write to `SRBM_GFX_CNTL`, write `SH_MEM_BASES` = 0, `SH_MEM_CONFIG` = 0,
   `SH_MEM_APE1_BASE` = 1, `SH_MEM_APE1_LIMIT` = 0, then `SRBM_GFX_CNTL` = 0 (radeon; amdgpu sets these once at init instead).
3. HDP flush (section 10.5).
4. `WRITE_DATA` to `VM_INVALIDATE_REQUEST` with value 1 << vmid.
5. `WAIT_REG_MEM` on `VM_INVALIDATE_REQUEST`: function "always", reference 0, mask 0, poll interval 0x20, which acts as a short
   delay.
6. On the graphics ring: `PFP_SYNC_ME` with body 0, so that the prefetch parser does not read stale data.

On the DMA ring the same is done with register-write packets: GFX6 `SRBM_WRITE` (header 9 << 28; then (0xF << 16) | (register
offset >> 2); then the value), followed by a poll packet on `VM_INVALIDATE_REQUEST`; GFX7 `SRBM_WRITE` (opcode 14, extra bits
0xF000 = byte enables), body (register offset >> 2), value, followed by `POLL_REG_MEM` with body: register >> 2, 0, 0 (reference),
0 (mask), (0xFFF << 16) | 10 (retry count and interval).

### 9.5 Faults

A protection fault in contexts 1 to 15 raises interrupt source 146 or 147 (section 14). Read `VM_CONTEXT1_PROTECTION_FAULT_ADDR`
(0x14FC, the faulting page number), `VM_CONTEXT1_PROTECTION_FAULT_STATUS` (0x14DC) and, on GFX7,
`VM_CONTEXT1_PROTECTION_FAULT_MCCLIENT` (0x14E4, four ASCII characters naming the block that made the access). Status fields:
`PROTECTIONS` (low bits, one per violated fault class), `MEMORY_CLIENT_ID` bits 19:12 (20:12 on Hawaii), read/write bit 24
(1 = write), `FAULT_VMID` bits 28:25. Then acknowledge by setting bit 0 of `VM_CONTEXT1_CNTL2`, which clears the address and
status registers. The access itself is redirected to the dummy page when the fault class has its "default" enable set, so the GPU
does not hang.

### 9.6 Partially resident textures

On GFX7 with amdgpu, sparse ("PRT") mappings are supported through four aperture register pairs rather than a PTE bit:
`VM_PRT_APERTURE0..3_LOW_ADDR` (0x14B0 onwards), `VM_PRT_APERTURE0..3_HIGH_ADDR` (0x14C0 onwards) and `VM_PRT_CNTL` (0x14D0).
To enable, set in `VM_PRT_CNTL` the fields `CB_DISABLE_READ_FAULT_ON_UNMAPPED_ACCESS`, `CB_DISABLE_WRITE_FAULT_ON_UNMAPPED_ACCESS`,
`TC_DISABLE_READ_FAULT_ON_UNMAPPED_ACCESS`, `TC_DISABLE_WRITE_FAULT_ON_UNMAPPED_ACCESS`, `L2_CACHE_STORE_INVALID_ENTRIES`,
`L1_TLB_STORE_INVALID_ENTRIES` and `MASK_PDE0_FAULT`, and write all four apertures to cover the whole usable address space (low =
first usable page, high = last usable page). To disable, clear the fields and write low = 0x0FFFFFFF, high = 0. Unmapped reads in
the aperture then return zero instead of faulting (but see the shader-memory bug in section 16). The same registers exist on GFX6
(`gmc_v6_0.c`).

### 9.7 Memory sizing

- Video memory size: `CONFIG_MEMSIZE` in MiB (section 4).
- Memory channels: `MC_SHARED_CHMAP` (0x2004) field `NOOFCHAN` (bits 15:12): 0 = 1 channel, 1 = 2, 2 = 4, 3 = 8, 4 = 3, 5 = 6,
  6 = 10, 7 = 12, 8 = 16. Channel width is 64 bits when `CHANSIZE` is set in `MC_ARB_RAMCFG`, otherwise 32 (16 with the GFX6
  override bit). Their product is the memory bus width used for bandwidth estimates only.
- Row size for tiling: section 7.6 step 2.

### 9.8 Surface tiling

Render targets, depth buffers and textures are stored tiled. A surface names its layout by an index into the tile-mode table
programmed at init ([SouthernSeaIslands.TileModes.md](SouthernSeaIslands.TileModes.md)); GFX7 adds a second index into the
macro-tile table. Fields of a tile-mode word:

| Field | Bits | Values |
|---|---|---|
| `MICRO_TILE_MODE` (GFX6) | 1:0 | 0 display, 1 thin, 2 depth, 3 rotated |
| `ARRAY_MODE` | 5:2 | 0 linear general, 1 linear aligned, 2 1D tiled thin1, 3 1D tiled thick, 4 2D tiled thin1, 5 PRT tiled thin1, 6 PRT 2D tiled thin1, 7 2D tiled thick, 8 2D tiled xthick, 9 PRT tiled thick, 10 PRT 2D tiled thick, 11 PRT 3D tiled thin1, 12 3D tiled thin1, 13 3D tiled thick, 14 3D tiled xthick, 15 PRT 3D tiled thick |
| `PIPE_CONFIG` | 10:6 | 0 P2, 4 P4_8x16, 5 P4_16x16, 6 P4_16x32, 7 P4_32x32, 8 P8_16x16_8x16, 9 P8_16x32_8x16, 10 P8_32x32_8x16, 11 P8_16x32_16x16, 12 P8_32x32_16x16, 13 P8_32x32_16x32, 14 P8_32x64_32x32, 16 P16_32x32_8x16, 17 P16_32x32_16x16 |
| `TILE_SPLIT` | 13:11 | 0 = 64 bytes, each step doubles, 6 = 4 KiB |
| `BANK_WIDTH` (GFX6) | 15:14 | 0, 1, 2, 3 = 1, 2, 4, 8 |
| `BANK_HEIGHT` (GFX6) | 17:16 | 0, 1, 2, 3 = 1, 2, 4, 8 |
| `MACRO_TILE_ASPECT` (GFX6) | 19:18 | 0, 1, 2, 3 = 1, 2, 4, 8 |
| `NUM_BANKS` (GFX6) | 21:20 | 0, 1, 2, 3 = 2, 4, 8, 16 banks |
| `MICRO_TILE_MODE_NEW` (GFX7) | 24:22 | 0 display, 1 thin, 2 depth, 3 rotated, 4 thick |
| `SAMPLE_SPLIT` (GFX7) | 26:25 | 0, 1, 2, 3 = 1, 2, 4, 8 samples per split |

GFX7 macro-tile word (`GB_MACROTILE_MODE`): `BANK_WIDTH` bits 1:0, `BANK_HEIGHT` 3:2, `MACRO_TILE_ASPECT` 5:4, `NUM_BANKS` 7:6, same
encodings.

Layout rules, as far as they are needed to allocate a surface (from the r800 address library used by Mesa):

- A micro tile is 8 x 8 pixels (thin modes, thickness 1); thick modes are 4 slices deep, xthick 8.
- Linear general: no alignment beyond the element size (base aligned to bytes per element). Not usable as a render target.
- Linear aligned: base aligned to the pipe interleave size (256 bytes); pitch aligned to max(8, 64 / bytes per element) pixels;
  then the pitch is increased by that alignment until pitch * height * samples is a multiple of max(64, 256 / bytes per element)
  pixels, so that every slice starts on a 256-byte boundary.
- 1D tiled: base aligned to the pipe interleave size; pitch and height aligned to 8; micro tiles are stored in row order. The
  pitch is then increased by 8 until a slice (times the thickness) is a multiple of the base alignment, and for a depth buffer
  with stencil also until the 1-byte-per-pixel stencil slice is.
- 2D tiled: micro tiles are grouped into macro tiles of width 8 * bank width * pipes * macro aspect pixels and height
  8 * bank height * banks / macro aspect pixels. Pitch and height are aligned to those; the base address alignment is
  pipes * bank width * banks * bank height * tile bytes, where tile bytes = min(tile split, 64 * thickness * bytes per element *
  samples). Before that the parameters of the tile-mode entry are adjusted: bank height is raised to at least
  256 / (tile bytes * bank width), for single-sample surfaces the macro aspect to at least 256 / (tile bytes * pipes * bank width)
  (all rounded to powers of two), and if tile bytes * bank width * bank height exceeds the DRAM row size, bank width and then
  bank height are halved until it fits (bank height not below its minimum; depth with 64 or more bits per element skips the
  bank-height reduction). Tile split limits how many bytes of one tile (all samples) are kept together: when a multisampled or
  wide tile exceeds it, the samples are split into slices.
- Mip levels: a 2D thin level whose pitch or height is below the macro-tile alignment, or for which 256 bytes exceeds tile bytes
  * pipes * bank width * macro aspect or tile bytes * bank width * bank height, is stored 1D tiled instead (thick modes degrade to
  1D thick on the first two conditions only). On GFX6 a thick level with fewer slices than its thickness degrades to the thin
  mode of the same class (xthick with 4 to 7 slices to thick); on GFX7 the address library keeps the thick mode.
- The pixel-to-address mapping is in 9.9. A driver that only renders to and samples from surfaces through the GPU needs only the
  sizes; a driver that reads or writes tiled surfaces from the CPU needs 9.9 or a copy through a linear surface with the DMA
  engine's tiled copy (10.9).
- Which index to use: depth and stencil buffers use the depth micro-tile entries (indices 0 to 7 on GFX6, 0 to 7 on GFX7 with tile
  split chosen by sample count and bytes per sample), scan-out buffers the display entries (GFX6 index 9 to 12, GFX7 index 8 to
  12), ordinary textures and render targets the thin entries (13 onwards), 3D textures the thick entries (GFX7). The choice is made
  by user space; Mesa's rules are in `ac_surface.c`.

`GB_ADDR_CONFIG` fields: `NUM_PIPES` bits 2:0 (0, 1, 2, 3 = 1, 2, 4, 8 pipes; the 16-pipe Hawaii reports 8 here together
with its P16 pipe configurations), `PIPE_INTERLEAVE_SIZE` 6:4 (0 = 256 bytes, 1 = 512), `BANK_INTERLEAVE_SIZE` 10:8,
`NUM_SHADER_ENGINES` 13:12, `SHADER_ENGINE_TILE_SIZE` 18:16, `NUM_GPUS` 22:20, `MULTI_GPU_TILE_SIZE` 25:24, `ROW_SIZE` 29:28,
`NUM_LOWER_PIPES` 30.

The radeon driver also publishes a packed "tile configuration" word to user space: bits 3:0 pipe code (0 = P2, 1 = P4, 2 = P8,
3 = P16 by pipe configuration), bits 7:4 bank code, bits 11:8 pipe interleave (bytes >> 8, log), bits 15:12 row size code.

Tile parameters of an entry, as the address library derives them (`siaddrlib.cpp`, `ciaddrlib.cpp`, Mesa `ac_surface.c`):

- Pipes p: from `PIPE_CONFIG` (P2 = 2, P4_* = 4, P8_* = 8, P16_* = 16). Note that the encoding of `PIPE_CONFIG` in the register
  is the address library's enumeration minus one (register value 0 = P2).
- GFX6: banks, bank width, bank height and macro aspect come from the tile-mode word; tile split bytes = 64 << `TILE_SPLIT`.
- GFX7: those four come from the macro-tile table. Tile split bytes = 64 << `TILE_SPLIT` for depth micro-tiling entries;
  for other entries the word holds a sample split s = 1 << `SAMPLE_SPLIT` and tile split bytes = min(row size, max(256,
  s * 64 * thickness * bytes per element)). The macro-tile index is log2(tile bytes / 64) with tile bytes = max(64,
  min(tile split bytes, samples * 64 * thickness * bytes per element)) (for FMASK, without the sample factor); PRT surfaces add
  8 to the index.
- Mesa's choice of tile index (when it is not given by a modifier): GFX6 1D display 9, 1D thin 13; 2D display 10/11/12 for up
  to 8/16/more bits per element, 2D thin 14/15/16/17 for up to 8/16/32/more bits per element. GFX7 1D display 9, 1D thin 13,
  2D display 10, 2D thin 14. Depth entries are chosen by the address library from sample count and element size.
- Linear general is the pseudo-index "linear general" with 2 banks, bank width and height 1, aspect 1, tile split 64, P2.

### 9.9 Tiled address computation

The byte address of element (x, y, slice z, sample s) of a surface relative to its base, for a surface whose pitch P and height
H (in elements) have already been aligned as in 9.8. Definitions: bpp = bits per element; N = samples; T = thickness (1 thin,
4 thick, 8 xthick); I = pipe interleave bytes (256 on every chip of these families); bank interleave is 1 on these chips. A
"micro tile" is 8 x 8 elements (x T slices).

Linear (general or aligned): bit address = ((z + s * slices) * P * H + y * P + x) * bpp; byte = bit address / 8.

Element index inside a micro tile (9 bits, bit k below is bit k of the index; xn, yn, zn are bit n of the coordinates):

| Micro-tile type | bpp | Index bits 0..5 |
|---|---|---|
| Display | 8 | x0 x1 x2 y1 y0 y2 |
| Display | 16 | x0 x1 x2 y0 y1 y2 |
| Display | 32 | x0 x1 y0 x2 y1 y2 |
| Display | 64 | x0 y0 x1 x2 y1 y2 |
| Display | 128 | y0 x0 x1 x2 y1 y2 |
| Thin (non-display), depth | any | x0 y0 x1 y1 x2 y2 |
| Rotated | 8 | y0 y1 y2 x1 x0 x2 |
| Rotated | 16 | y0 y1 y2 x0 x1 x2 |
| Rotated | 32 | y0 y1 x0 y2 x1 x2 |
| Rotated | 64 | y0 x0 y1 x1 x2 y2 |
| Thick | 8, 16 | x0 y0 x1 y1 z0 z1 |
| Thick | 32 | x0 y0 x1 z0 y1 z1 |
| Thick | 64, 128 | x0 y0 z0 x1 y1 z1 |

For non-thick micro-tile types used with a thick array mode, index bits 6 and 7 are z0 and z1; for the thick micro-tile type bits
6 and 7 are x2 and y2; with thickness 8 bit 8 is z2.

Element offset inside the micro tile, in bits: for the depth micro-tile type (samples of one pixel stored together) pixel
index * bpp * N + s * bpp; otherwise (sample planes) pixel index * bpp + s * (64 * T * bpp). The byte offset is that / 8, the
remainder the bit position (for formats below 8 bits).

1D tiled (micro-tiled): micro tile bytes = 64 * T * bpp * N / 8; slice bytes = P * H * T * bpp * N / 8; address = (z / T) *
slice bytes + ((y / 8) * (P / 8) + x / 8) * micro tile bytes + element byte offset.

2D and 3D tiled (macro-tiled), with p pipes, b banks, bank width bw, bank height bh, macro aspect a, tile split bytes ts, pipe
swizzle ps and bank swizzle bs (0 unless the surface uses a base swizzle, see below):

1. Compute the element byte offset e as above and micro tile bytes m = 64 * T * bpp * N / 8.
2. Tile split: if m > ts and T = 1, then slices per tile k = m / ts, split slice q = e / ts, e = e mod ts, m = ts; otherwise
   k = 1, q = 0.
3. Macro tile: width W = 8 * bw * p * a, height Hm = 8 * bh * b / a, bytes M = m * (W / 8) * (Hm / 8) / (p * b).
4. Macro tile offset = ((y / Hm) * (P / W) + x / W) * M. Slice bytes = (P / W) * (H / Hm) * M. Slice offset = slice bytes *
   (q + k * (z / T)).
5. Tile offset inside the bank: row = (y / 8) mod bh, column = ((x / 8) / p) mod bw, tile offset = (row * bw + column) * m.
6. Total = slice offset + macro tile offset + tile offset + e.
7. For the PRT modes without rotation (array modes 5 and 9) use x mod W and y mod Hm in the next two steps.
8. Pipe: with tx = x / 8 and ty = y / 8, let xn / yn be bit (n - 3) of tx / ty (so x3 is bit 0 of tx). Pipe bits by
   `PIPE_CONFIG`:

   | Pipe config | bit 0 | bit 1 | bit 2 | bit 3 |
   |---|---|---|---|---|
   | P2 | x3^y3 | | | |
   | P4_8x16 | x4^y3 | x3^y4 | | |
   | P4_16x16 | x3^y3^x4 | x4^y4 | | |
   | P4_16x32 | x3^y3^x4 | x4^y5 | | |
   | P4_32x32 | x3^y3^x5 | x5^y5 | | |
   | P8_16x16_8x16 | x4^y3^x5 | x3^y5 | | |
   | P8_16x32_8x16 | x4^y3^x5 | x3^y4 | x4^y5 | |
   | P8_16x32_16x16 | x3^y3^x4 | x5^y4 | x4^y5 | |
   | P8_32x32_8x16 | x4^y3^x5 | x3^y4 | x5^y5 | |
   | P8_32x32_16x16 | x3^y3^x4 | x4^y4 | x5^y5 | |
   | P8_32x32_16x32 | x3^y3^x4 | x4^y6 | x5^y5 | |
   | P8_32x64_32x32 | x3^y3^x5 | x6^y5 | x5^y6 | |
   | P16_32x32_8x16 | x4^y3 | x3^y4 | x5^y6 | x6^y5 |
   | P16_32x32_16x16 | x3^y3^x4 | x4^y4 | x5^y6 | x6^y5 |

   P8_16x16_8x16 (register value 8) is programmed by no tile-mode table of any chip in these families (TileModes companion),
   so a driver never meets it. The address library is inconsistent about it: the forward pipe computation
   (`ComputePipeFromCoord` in `siaddrlib.cpp`) sets only bits 0 and 1 and leaves bit 2 zero, while the inverse
   (`ComputeTileCoordFromPipeAndElemIdx`) recovers y4 as pipe bit 2 XOR x4, which only works if bit 2 is x4^y4. Treat the mode
   as unsupported. For the 3D array modes add max(1, p / 2 - 1) * (z / T) to ps. Pipe = pipe bits XOR (ps mod p).
9. Bank: with tx = x / 8 / (bw * p) and ty = y / 8 / bh, and xn / yn again bit (n - 3) of those:

   | Banks | bit 0 | bit 1 | bit 2 | bit 3 |
   |---|---|---|---|---|
   | 2 | x3^y3 | | | |
   | 4 | x3^y4 | x4^y3 | | |
   | 8 | x3^y5 | x4^y4^y5 | x5^y3 | |
   | 16 | x3^y6 | x4^y5^y6 | x5^y4 | x6^y3 |

   With pipe config P4_32x32 or P8_32x64_32x32 and bw = 1, bank bit 0 is then ORed with (bank bit 0 XOR bit 1 of (x / 8)
   XOR bit 2 of (x / 8)). Slice rotation: 2D modes ((b / 2) - 1) * (z / T); 3D modes max(1, p / 2 - 1) * (z / T) / p; otherwise
   0. Tile-split rotation for the thin 2D, 3D and PRT 2D/3D modes: ((b / 2) + 1) * q. Bank = ((bank XOR (bs + slice rotation))
   XOR tile-split rotation) mod b.
10. Address = (Total mod I) | (pipe << log2 I) | (bank << (log2 I + log2 p)) | ((Total / I) << (log2 I + log2 p + log2 b)).

Base swizzle: Mesa may give 2D surfaces a "tile swizzle" so that equal surfaces start on different channels. It is a value
XORed into the base address above bit 8: pipe swizzle in the low log2 p bits of (base / 256) and bank swizzle in the next
log2 b bits. A driver that keeps the swizzle at zero needs none of it. Successive slices of a cube map or 3D texture use a
slice swizzle: for 2D modes bank swizzle += slice * ((b / 2) - 1) mod b; for 3D modes pipe swizzle += slice * max(1, p / 2 - 1)
mod p and bank swizzle += slice * rotation / p mod b.

### 9.10 HTILE, CMASK and FMASK sizes

- HTILE (depth compression metadata): 32 bits per 8 x 8 pixel block. The HTILE "macro tile" covers 8 * w x 8 * h * p pixels,
  where starting from w = 512, h = 1 the pair is halved/doubled while w > 2 * h * p (p = pipes of the depth surface's tile
  mode): 256 x 256 for 2 pipes, 512 x 256 for 4, 512 x 512 for 8, 1024 x 512 for 16 (computed from that rule). The depth
  surface's pitch and height are aligned to it; slice bytes = pitch * height / 16, each slice aligned to 2048 * (chip pipe count)
  bytes; base alignment 256 * p. A TC-compatible HTILE (GFX8 and later only in Mesa) differs.
- CMASK (colour fast-clear metadata): 4 bits per 8 x 8 tile. Pitch and height (in elements) are aligned to 8 * cl_width and
  8 * cl_height with (cl_width, cl_height) = (32, 16) for 2 pipes, (32, 32) for 4, (64, 32) for 8, (64, 64) for 16, where the
  pipe count p is the chip's number of tile pipes (section 3). Slice bytes = pitch * height / 128, aligned to p * 256; base
  alignment max(256, p * 256). `CB_COLORn_CMASK_SLICE` = slice bytes / 128 - 1.
  Not used for depth, linear surfaces, or multisampled surfaces without FMASK.
- FMASK (multisample compression): a separate tiled surface, described below.

FMASK (`HwlComputeFmaskInfo`, `HwlComputeFmaskBits` in `siaddrlib.cpp` and `ciaddrlib.cpp`; Mesa `ac_surface.c`):

1. Element size and sample count of the FMASK surface. Mesa always asks for the unresolved form.

   GFX6, samples = fragments (normal MSAA):

   | Samples | Unresolved: bits per element, samples | Resolved: bits per element, samples |
   |---|---|---|
   | 2 | 1, 8 | 8, 1 |
   | 4 | 2, 4 | 8, 1 |
   | 8 | 4, 8 | 32, 1 |

   GFX6, fewer fragments than samples (EQAA), unresolved: 1 fragment gives 1 bit with 8 samples (16 with 16 samples); 2
   fragments 2 bits; 4 fragments 4 bits; 8 fragments (16 samples only) 4 bits; the sample count is kept. Resolved: 1 fragment
   gives 8 bits (16 with 16 samples); 2 fragments samples * 2; 4 fragments samples * 4; 8 fragments 64; all with 1 sample.

   GFX7 lays the FMASK out with the same element sizes and sample counts as GFX6 (the GFX7 library class inherits the GFX6
   `HwlComputeFmaskBits`). It computes a second value only to choose the macro-tile entry (step 2): bits = log2(fragments),
   plus 1 when samples > fragments, a result of 3 becomes 4, then max(8, bits * samples).
2. Tile mode. GFX6: the non-displayable (thin) entry of the tile-mode table chosen by the FMASK pixel size bits * samples:
   8 bits index 14, 16 index 15, 32 index 16, 64 index 17. GFX7: index 14 for 2D thin1 or 15 for 3D thin1, with the macro-tile
   index computed as in 9.8 from the selection value of step 1 (tile bytes = min(tile split, 64 * value / 8), without the
   sample factor). Only thin 2D modes are used for FMASK
   (multisampled surfaces are never thick).
3. Size: lay the FMASK out as an ordinary surface (9.8) of the same width, height and slices with that element size and tile
   mode. Slice bytes = size / slices; `slice_tile_max` = pitch * height / 64 - 1. A non-zero base swizzle is optional.
4. Registers: `CB_COLORn_ATTRIB.FMASK_TILE_MODE_INDEX` = the FMASK tile index; `CB_COLORn_FMASK` = FMASK base >> 8;
   `CB_COLORn_FMASK_SLICE.TILE_MAX` = `slice_tile_max`; GFX7 also `CB_COLORn_PITCH.FMASK_TILE_MAX` = FMASK pitch / 8 - 1. On
   GFX6 `CB_COLORn_ATTRIB.FMASK_BANK_HEIGHT` must hold the FMASK bank height (Mesa sets it even when there is no FMASK, for fast
   clears). When a surface has no FMASK, Mesa points `CB_COLORn_FMASK` at the colour base and the FMASK tile index at the colour
   tile index.
5. Sampling: a texture descriptor for the FMASK uses the FMASK base, its tile index in word 3 (`TILING_INDEX`), depth - 1 and
   pitch - 1 in word 4, and the last array slice in word 5.

HTILE and CMASK element address (`HwlComputeXmaskAddrFromCoord` in `siaddrlib.cpp`). For pixel (x, y) in slice s, with
tx = x / 8 and ty = y / 8 (tile coordinates) and tx0, tx1, ty0, ty1 their low bits:

1. Element index and shift by pipe configuration:

   | Pipe config | Shift | Index bits | Index (bit 2, bit 1, bit 0) |
   |---|---|---|---|
   | P2 | 3 | 3 | tx1, tx1^ty1, tx1^ty0 |
   | P4_8x16 | 2 | 2 | tx1, tx1^ty1 |
   | P4_16x16 | 2 | 2 | tx1, tx1^ty0 |
   | P4_16x32 | 2 | 2 | tx1^ty1, tx1^ty0 |
   | P4_32x32 | 2 | 3 | tx1, tx1^ty1, tx1^ty0 |
   | P8_16x16_8x16 | 1 | 1 | tx1 |
   | P8_16x32_8x16 | 1 | 1 | tx0 |
   | P8_32x32_8x16 | 1 | 2 | tx1, tx1^ty1 |
   | P8_16x32_16x16 | 1 | 1 | tx0 |
   | P8_32x32_16x16 | 1 | 2 | tx1, tx1^ty0 |
   | P8_32x32_16x32 | 1 | 2 | tx1^ty1, tx1^ty0 |
   | P8_32x64_32x32 | 1 | 3 | tx1, tx1^ty1, tx1^ty0 |
   | P16_32x32_8x16 | 0 | 2 | tx1, tx1^ty1 |
   | P16_32x32_16x16 | 0 | 2 | tx1, tx1^ty0 |

2. Element bits e: 4 for CMASK, 32 for HTILE. Tiles per pipe per macro tile n: 256 for CMASK, 512 for HTILE. Let W x H be the
   macro tile of the metadata (the CMASK cache-line size or the HTILE macro tile above) and P x Hs the pitch and height after
   the alignment above.
3. Tiled layout: macro number m = x / W + (y / H) * (P / W) + s * (P / W) * (Hs / H); macro offset = m * n * e bits;
   micro number u = ((x mod W) / 32 + ((y mod H) / 32) * (W / 32)) << shift.
   Linear layout (`isLinear`, used when the surface itself is linear): u = (tx / 4 + (ty / 4) * (P / 32)) << shift and macro
   offset = s * (P / 8 * Hs / 8 / p) * e, where for HTILE the per-slice tile count P / 8 * Hs / 8 is first aligned to
   (HTILE cache bytes * p / e).
4. Replace the low "index bits" bits of u by the element index (when index bits equal the shift, just add it). Offset in bits
   o = e * u + macro offset.
5. Pipe = the 2D thin1 pipe of (x, y) from 9.9 without swizzle or slice rotation. With I = the pipe interleave in bytes and
   p pipes: bit address = (o mod 8I) + pipe * 8I + (o / 8I) * 8I * p. Byte = bit address / 8, bit = bit address mod 8.

   The linear-layout metadata macro tile (`HwlComputeTileDataWidthAndHeightLinear`) is 32 x 32 pixels, or 64 x 64 for: on
   GFX6 P8_32x64_32x32, P16_32x32_8x16 and P8_32x32_16x16 only (the library notes that more configurations need it but GFX6
   has a defect that this list matches); on GFX7 P16_32x32_8x16, P16_32x32_16x16, P8_32x64_32x32, P8_32x32_16x32,
   P8_32x32_16x16, P8_32x32_8x16 and P4_32x32 (`ciaddrlib.cpp`).

Partially resident textures (PRT) and 64 KiB alignment:

- PRT tile shape in pixels (`ComputePrtInfo` in `addrlib1.cpp`). The 2D shape applies when the base level is more than one
  pixel high or more than one slice deep; 24, 48, 96 and fewer than 8 bits per element are rejected:

  | Bits per element | Uncompressed | Block-compressed |
  |---|---|---|
  | 8 | 256 x 256 | |
  | 16 | 256 x 128 | |
  | 32 | 128 x 128 | |
  | 64 | 128 x 64 | 512 x 256 (BC1/BC4, 4 x 4 blocks of 64 bits) |
  | 128 | 64 x 64 | 256 x 256 (BC2/3/5/6/7) |

  With fragments: 2 halves the width; 4 halves width and height; 8 quarters the width and halves the height. A
  one-dimensional base level gets tiles 65536, 32768, 16384, 8192, 4096 elements wide and 1 high for 8, 16, 32, 64, 128 bits.
- GFX6, mip level 0 of a PRT surface: if the macro tile in bytes (macro width * macro height * samples * bits / 8) is below
  64 KiB, pitch alignment and base alignment are multiplied by 64 KiB / macro tile bytes, so that each PRT tile is a whole
  64 KiB page.
- GFX7: the PRT macro-tile entries (macro index + 8) are 64 KiB tiles. With 8 or more pipes, when the selected entry's macro
  tile is not 64 KiB the next tile-mode entry is used instead, which must be. Base alignment of a PRT surface is at least
  64 KiB. The PRT thick array modes use the non-displayable micro mode on Bonaire and the thick one on the other chips.
- PRT tile-mode indices on GFX6: depth 16 bits 3, depth 32 bits 6; colour 8 bits 21, 16 bits 22, 32 bits 23, 64 bits 24, 128
  bits 25.

96-bit elements (three 32-bit channels): the address library treats them as 32-bit elements with three times the width, and
allows only linear aligned. The generic library form (Evergreen family, `addrlib1.cpp`) divides a level-0 pitch by 3 before
power-of-two padding, rounds it up to a power of two and multiplies by 3 again. The GFX6/GFX7 overrides
(`HwlPreHandleBaseLvl3xPitch`, `HwlPostHandleBaseLvl3xPitch` in `siaddrlib.cpp`) do not: they call the generic helper but drop
its result, so the three-times-wide pitch (in 32-bit units) is padded directly; with power-of-two padding (requested only for
surfaces with more than one level) it becomes a power of two in 32-bit units, which is not a whole number of 96-bit pixels.
Mesa (`ac_surface.c`) only creates single-level 96-bit linear surfaces
with the width aligned to 16 pixels (192 bytes, the least common multiple of 12 and 64), so each row starts on a 64-byte
boundary.

## 10. Command submission

### 10.1 PM4 packets

The CP consumes 32-bit little-endian words. Bits 31:30 of a header select the packet type.

| Type | Header | Body |
|---|---|---|
| 0 | bits 31:30 = 0; bits 29:16 = count - 1; bits 15:0 = register offset >> 2 | count words written to consecutive registers. Only for kernel use; rejected in user buffers |
| 2 | 0x80000000 | none; a one-word filler |
| 3 | bits 31:30 = 3; bits 29:16 = body words - 1; bits 15:8 = opcode; bit 1 = shader type (0 graphics, 1 compute); bit 0 = predicate (obey the current predication) | opcode specific |

Padding: GFX6 pads with type-2 words. GFX7 pads with a type-3 `NOP` whose count field is 0x3FFF, which the microcode treats as
a header-only packet; an ordinary `NOP` with count n skips n + 1 words.

Opcodes (GFX6 / GFX7 where they differ):

| Opcode | Name | | Opcode | Name |
|---|---|---|---|---|
| 0x10 | NOP | | 0x40 | COPY_DATA |
| 0x11 | SET_BASE | | 0x41 | CP_DMA (GFX6) |
| 0x12 | CLEAR_STATE | | 0x42 | PFP_SYNC_ME |
| 0x13 | INDEX_BUFFER_SIZE | | 0x43 | SURFACE_SYNC |
| 0x15 | DISPATCH_DIRECT | | 0x44 | ME_INITIALIZE (GFX6) |
| 0x16 | DISPATCH_INDIRECT | | 0x45 | COND_WRITE |
| 0x1B, 0x1C | ALLOC_GDS, WRITE_GDS_RAM (GFX6) | | 0x46 | EVENT_WRITE |
| 0x1D | ATOMIC_GDS | | 0x47 | EVENT_WRITE_EOP |
| 0x1E | ATOMIC (GFX6) / ATOMIC_MEM (GFX7) | | 0x48 | EVENT_WRITE_EOS |
| 0x1F | OCCLUSION_QUERY | | 0x49 | RELEASE_MEM (GFX7) |
| 0x20 | SET_PREDICATION | | 0x4A | PREAMBLE_CNTL |
| 0x21 | REG_RMW | | 0x50 | DMA_DATA (GFX7) |
| 0x22 | COND_EXEC | | 0x57 | ONE_REG_WRITE (GFX6) |
| 0x23 | PRED_EXEC | | 0x58 | ACQUIRE_MEM (GFX7) |
| 0x24 | DRAW_INDIRECT | | 0x59 | REWIND (GFX7) |
| 0x25 | DRAW_INDEX_INDIRECT | | 0x5E | LOAD_UCONFIG_REG (GFX7) |
| 0x26 | INDEX_BASE | | 0x5F | LOAD_CONFIG_REG (GFX6) / LOAD_SH_REG (GFX7) |
| 0x27 | DRAW_INDEX_2 | | 0x60 | LOAD_CONTEXT_REG (GFX6) / LOAD_CONFIG_REG (GFX7) |
| 0x28 | CONTEXT_CONTROL | | 0x61 | LOAD_SH_REG (GFX6) / LOAD_CONTEXT_REG (GFX7) |
| 0x2A | INDEX_TYPE | | 0x68 | SET_CONFIG_REG |
| 0x2C | DRAW_INDIRECT_MULTI | | 0x69 | SET_CONTEXT_REG |
| 0x2D | DRAW_INDEX_AUTO | | 0x73 | SET_CONTEXT_REG_INDIRECT |
| 0x2E | DRAW_INDEX_IMMD (GFX6) | | 0x76 | SET_SH_REG |
| 0x2F | NUM_INSTANCES | | 0x77 | SET_SH_REG_OFFSET |
| 0x30 | DRAW_INDEX_MULTI_AUTO | | 0x78 | SET_QUEUE_REG (GFX7) |
| 0x31 / 0x33 | INDIRECT_BUFFER_CONST | | 0x79 | SET_UCONFIG_REG (GFX7) |
| 0x32 / 0x3F | INDIRECT_BUFFER | | 0x7D, 0x7E | SCRATCH_RAM_WRITE, SCRATCH_RAM_READ |
| 0x34 | STRMOUT_BUFFER_UPDATE | | 0x80 | LOAD_CONST_RAM |
| 0x35 | DRAW_INDEX_OFFSET_2 | | 0x81 | WRITE_CONST_RAM |
| 0x36 | DRAW_INDEX_MULTI_ELEMENT (GFX6) / DRAW_PREAMBLE (GFX7) | | 0x83 | DUMP_CONST_RAM |
| 0x37 | WRITE_DATA | | 0x84, 0x85 | INCREMENT_CE_COUNTER, INCREMENT_DE_COUNTER |
| 0x38 | DRAW_INDEX_INDIRECT_MULTI | | 0x86 | WAIT_ON_CE_COUNTER |
| 0x39 | MEM_SEMAPHORE | | 0x88 | WAIT_ON_DE_COUNTER_DIFF |
| 0x3B | COPY_DW | | 0x8B | SWITCH_BUFFER |
| 0x3C | WAIT_REG_MEM | | 0x3A, 0x3D | MPEG_INDEX, MEM_WRITE (GFX6) |

Indirect-buffer opcodes on GFX6: radeon emits `INDIRECT_BUFFER` 0x32 and `INDIRECT_BUFFER_CONST` 0x31; the amdgpu GFX6 code
emits 0x3F for the draw-engine IB (the GFX7 opcode) and 0x31 for the constant-engine IB. Mesa's header names 0x32 "GFX6 only"
and gives 0x33 as the constant-engine IB for every generation, but Mesa itself never emits a constant-engine IB. Mesa uses
0x3F inside its own buffers only for IB chaining, which it enables from GFX7 on (`has_chaining` in the amdgpu winsys, radv's
`chain_ib`); its IB parser accepts 0x32 and 0x3F as the same packet.

The two kernel drivers load different GFX6 command-processor images (linux-firmware `radeon/` and `amdgpu/` directories,
inspected as files only: both are amdgpu-style v1 containers with 8576-byte payloads). Their `ucode_version` header words
differ: Tahiti and Hainan PFP 0x4F (radeon) and 0x54 (amdgpu); Tahiti and Oland ME 0x8E and 0x91; Tahiti CE 0x39 and 0x3D,
and the payloads differ. So the amdgpu images accept 0x3F, which amdgpu emits on every GFX6 ring. A driver should pair the
opcodes with the image it loads: 0x32 and 0x31 with the radeon images, 0x3F and 0x31 with the amdgpu images. Whether the older
radeon images accept 0x3F, and whether any GFX6 image accepts 0x33, has no source; see the hardware-test list in section 19.

Body layouts and field encodings of the common packets are in section 7 of
[SouthernSeaIslands.StateRegisters.md](SouthernSeaIslands.StateRegisters.md) and in the `Packet 3 types` groups of
[SouthernSeaIslands.Registers.md](SouthernSeaIslands.Registers.md).

Register-setting packets: `SET_CONFIG_REG`, `SET_SH_REG`, `SET_CONTEXT_REG`, `SET_UCONFIG_REG` take as first body word the register
offset minus the start of their range (0x8000, 0xB000, 0x28000, 0x30000), divided by 4, followed by one value per consecutive
register. A register outside the packet's range cannot be set by it.

### 10.2 Rings

- A ring is a power-of-two sized buffer in GPU-visible memory. Software writes packets at the write pointer (in words), pads the
  submission to a 16-word boundary with filler, and then writes the new pointer to `CP_RBn_WPTR` (and reads it back to post the
  write). The CP reports its read pointer in `CP_RBn_RPTR` and, when write-back is enabled, at the address given in
  `CP_RBn_RPTR_ADDR`.
- GFX6: ring 0 runs graphics and compute; rings 1 and 2 are meant for compute and are scheduled alongside ring 0. All three accept
  the same packets.
- GFX7: ring 0 runs graphics (and compute dispatches issued by graphics contexts). Compute queues live on the MEC: software
  stores the new write pointer in the queue's shadow word (the address programmed as `CP_HQD_PQ_WPTR_POLL_ADDR`) and writes it to
  the queue's doorbell. Reading the queue's pointers by MMIO requires selecting the queue through `SRBM_GFX_CNTL`
  (`CP_HQD_PQ_RPTR`, `CP_HQD_PQ_WPTR`); normally the read pointer is taken from the report address instead.
- Ring sizes used by Linux: graphics and compute 1 MiB (radeon) or 1024 * 4 KiB words rounded by the scheduler (amdgpu), DMA
  64 KiB, IH 64 KiB. These are choices, not limits; the size fields allow 2^n * 8 bytes.

### 10.3 Indirect buffers

Command buffers from user space are executed through `INDIRECT_BUFFER` (draw engine) and `INDIRECT_BUFFER_CONST` (constant
engine), 3 body words:

| Word | Content |
|---|---|
| 1 | buffer address bits 31:2 (low 2 bits zero; on big-endian hosts bits 1:0 = 2 select byte swapping) |
| 2 | buffer address bits 47:32 (16 bits) |
| 3 | length in words (bits 19:0) with the VMID in bits 27:24; on GFX7 compute rings also `VALID` (bit 23) |

An IB must be padded to a multiple of 8 words. An IB may chain to another IB with the same packet as its last packet; GFX6 cannot
chain inside a second-level IB (Mesa `ac_gpu_info.c`).

Sequence around an IB, GFX6 radeon:

1. Optionally record the expected read pointer after the IB: `SET_CONFIG_REG` to a scratch register, or `WRITE_DATA` to the
   write-back page (destination memory, 64-bit address, one data word).
2. The `INDIRECT_BUFFER` packet.
3. For a draw-engine IB: `SET_CONFIG_REG` `CP_COHER_CNTL2` (0x85E8) = VMID, then `SURFACE_SYNC` with coherency control =
   TCL1 | TC | SH_KCACHE | SH_ICACHE action bits, size 0xFFFFFFFF, base 0, poll interval 10. This flushes the texture and
   shader caches of that address space.

GFX7 radeon and amdgpu: before a draw-engine IB on the graphics ring, a `SWITCH_BUFFER` (body 0) is emitted when the previous
submission used the constant engine, and a `CONTEXT_CONTROL` packet (10.6) when the context changes; the IB follows; cache
flushing is done as part of the fence (10.4) or with `SURFACE_SYNC` / `ACQUIRE_MEM` when explicitly requested:

- Graphics: `SURFACE_SYNC`, 4 body words: TCL1 | TC | SH_KCACHE | SH_ICACHE action bits, 0xFFFFFFFF (size), 0 (base), 0xA
  (poll interval).
- Compute: `ACQUIRE_MEM`, 6 body words: the same action bits, 0xFFFFFFFF (size), 0xFF (size high), 0 (base), 0 (base high), 0xA.

### 10.4 Fences and synchronisation

A fence writes a sequence number to memory when everything before it has finished, and can raise an interrupt.

GFX6, graphics and compute rings (`EVENT_WRITE_EOP`, 5 body words):

1. `SET_CONFIG_REG` `CP_COHER_CNTL2` = 0, then the `SURFACE_SYNC` of 10.3 (flush for VMID 0).
2. `EVENT_WRITE_EOP`: word 1 = event type `CACHE_FLUSH_AND_INV_TS_EVENT` (0x14) | event index 5 (<< 8); word 2 = address low;
   word 3 = address bits 39:32 | `DATA_SEL` 1 (<< 29, write 32-bit data) | `INT_SEL` 2 (<< 24, interrupt when the write is
   confirmed); word 4 = sequence number; word 5 = 0.

GFX7 graphics ring: two `EVENT_WRITE_EOP` packets. Word 1 of each = `EOP_TCL1_ACTION_EN` | `EOP_TC_ACTION_EN` | event type
0x14 | event index 5; word 2 = address & 0xFFFFFFFC; word 3 = address bits 47:32 | `DATA_SEL` (1 = 32-bit, 2 = 64-bit data) |
`INT_SEL`; words 4 and 5 = data low and high. The first packet writes sequence - 1 with `INT_SEL` 0, the second writes the
sequence with `INT_SEL` 2. The doubled packet works around a hardware problem where the cache flush of a single end-of-pipe event
may happen after its data write.

GFX7 compute queues: `RELEASE_MEM`, 6 body words: word 1 as above; word 2 = `DATA_SEL` | `INT_SEL`; word 3 = address &
0xFFFFFFFC; word 4 = address high; words 5 and 6 = data low and high.

Field positions in `EVENT_WRITE_EOP` word 3 and `RELEASE_MEM` word 2: `INT_SEL` bits 25:24 (0 none, 1 interrupt only, 2
interrupt when data write is confirmed), `DATA_SEL` bits 31:29 (0 none, 1 32-bit data, 2 64-bit data, 3 GPU clock counter).
Action bits in word 1 (GFX7): `EOP_TCL1_ACTION_EN` bit 16, `EOP_TC_ACTION_EN` bit 17. The `SURFACE_SYNC` / `ACQUIRE_MEM` action
bits are TCL1 bit 22, TC (L2) bit 23, SH_KCACHE bit 27, SH_ICACHE bit 29; the remaining bits select colour and depth targets.

Other synchronisation packets:

- `WAIT_REG_MEM` (6 body words): word 1 = function (bits 2:0: 0 always, 1 <, 2 <=, 3 ==, 4 !=, 5 >=, 6 >) | memory space
  (bit 4: 0 register, 1 memory) | operation (bits 7:6: 0 wait for one register/memory value, 1 write-wait-write: write the mask
  to the first register and wait for the second to match) | engine (bit 8: 0 ME, 1 PFP); word 2 = address low or register
  offset >> 2; word 3 = address high or second register; word 4 = reference; word 5 = mask; word 6 = poll interval (units of 16
  clocks).
- Pipeline sync (wait for a previous fence value before continuing): `WAIT_REG_MEM` memory space 1, function 3, engine PFP on the
  graphics ring; address of the fence word; reference = sequence; mask 0xFFFFFFFF; interval 4.
- `MEM_SEMAPHORE` (2 body words: address low & 0xFFFFFFF8; address bits 39:32 | mailbox mode (bit 16) | client code (from bit
  24: 0 CP, 1 CB, 2 DB, 3 reserved) | select in bits 31:29: 6 signal, 7 wait): cross-ring semaphores (radeon only; amdgpu uses
  fences).
- `PFP_SYNC_ME` (1 word, 0): make the prefetch parser wait for the micro engine.
- `COND_EXEC`: skip the next n words when a memory word is zero; amdgpu uses it to skip stale state on context preemption
  (4 body words on GFX7: address low, address high, 0, count).

`WRITE_DATA` (used throughout): word 1 = destination select (bits 11:8: 0 register, 1 memory synchronous, 2 TC L2, 3 GDS,
5 memory asynchronous) | address increment disable (bit 16) | write confirm (bit 20) | engine select (bits 31:30: 0 ME, 1 PFP,
2 CE); word 2 = register offset >> 2 or address low; word 3 = address high (0 for a register); then the data words.

### 10.5 HDP flush from a ring

Needed before the GPU reads memory that the CPU wrote through the framebuffer aperture.

- GFX6: `SET_CONFIG_REG` / `WRITE_DATA` writing 1 to `HDP_MEM_COHERENCY_FLUSH_CNTL` (0x5480).
- GFX7: `WAIT_REG_MEM` with operation 1 (write, wait, write), function 3 (equal), engine PFP on the graphics ring and ME on compute:
  word 2 = `GPU_HDP_FLUSH_REQ` >> 2, word 3 = `GPU_HDP_FLUSH_DONE` >> 2, reference = mask = the requester's bit, interval 0x20.
  Requester bits: graphics ring bit 0 (CP0); compute pipe p of MEC 1 bit 2 + p; of MEC 2 bit 6 + p; SDMA 0 bit 10; SDMA 1 bit 11.
- SDMA: `POLL_REG_MEM` with extra bits operation 1 (<< 10) and function 3 (<< 12): body `GPU_HDP_FLUSH_DONE` >> 2,
  `GPU_HDP_FLUSH_REQ` >> 2, reference, mask (the engine's bit), (0xFFF << 16) | 10.

### 10.6 Contexts and the constant engine

- The graphics block has 8 hardware contexts for context registers; the CP rolls to a new one when context registers are written
  after a draw. `CONTEXT_CONTROL` (2 body words: load enables, shadow enables) tells the CP which register groups to load from
  shadow memory. The drivers write 0x80000000, 0x80000000 (no loads, no shadowing: state is always re-emitted by user space).
  amdgpu on GFX7 writes the pair (0x80000000, 0) normally and, on a context switch, (0x80000000 | 0x8001 | 0x01000000 |
  0x10002, 0) (load the global configuration, per-context state, shader registers and CE RAM), after flushing the VGT with two
  `EVENT_WRITE` packets (`VS_PARTIAL_FLUSH` with event index 4, then `VGT_FLUSH` with index 0).
- `CLEAR_STATE` resets the current context to the clear state. Mesa does not use it on GFX6 because its mere presence in an IB
  causes random hangs there, and uses it on GFX7 only with amdgpu (`ac_gpu_info.c`).
- `PREAMBLE_CNTL` brackets the clear-state definition (7.12).
- The constant engine (CE) runs ahead of the draw engine (DE) and prepares constant data in its own RAM (`WRITE_CONST_RAM`,
  `DUMP_CONST_RAM` to memory, `LOAD_CONST_RAM`). CE RAM size is 0x8000 bytes on GFX7 (amdgpu). The two engines are kept in step
  with counters: the CE IB ends with `INCREMENT_CE_COUNTER`, the DE IB begins with `WAIT_ON_CE_COUNTER` and ends with
  `INCREMENT_DE_COUNTER`; `WAIT_ON_DE_COUNTER_DIFF` throttles the CE. `SET_BASE` with base index 3 sets the CE RAM partition
  bases at start-up (7.8). Using the CE is optional; current Mesa does not use it.
- GDS (global data store, used for ordered append and stream-out bookkeeping): per-VMID base and size registers written with
  `WRITE_DATA` when a VMID is assigned (amdgpu): memory base, memory size, GWS (size << 16 | base), OA mask
  ((1 << (size + base)) - (1 << base)). On GFX7, `GDS_COMPUTE_MAX_WAVE_ID` can be reset before a compute IB with a
  `SET_CONFIG_REG`.

### 10.7 CP DMA

The CP can copy or fill memory itself, used for small copies and clears and for prefetching:

- GFX6 `CP_DMA` (0x41), 5 body words: source address low or fill data; word 2 = source address high (bits 7:0) | control bits
  (`CP_SYNC` bit 31, source select bits 30:29: 0 address, 1 GDS, 2 data; destination select bits 21:20: 0 address, 1 GDS;
  engine bit 27); destination address low; destination address high (bits 7:0); command = byte count (bits 20:0) and flags
  (bit 21 disable write confirm, 23:22 source swap, 25:24 destination swap, 26 source is a register (SAS), 27 destination is a
  register (DAS), 28 and 29 no address increment for source and destination, 30 raw wait).
- GFX7 `DMA_DATA` (0x50), 6 body words: control (engine bit 0, source cache policy 14:13, destination select 21:20, destination
  cache policy 26:25, source select 30:29, `CP_SYNC` bit 31); source address low or data; source address high; destination low;
  destination high; command = byte count (bits 20:0) and the same flag bits 21 to 30 as on GFX6.

At most 0x1FFFFF bytes per packet. The radeon driver splits larger copies and sets `CP_SYNC` on the last packet so that following
packets wait for the copy.

### 10.8 DMA engine packets (GFX6)

Header: command in bits 31:28, flag b bit 26, flag t bit 23, flag s bit 22, count in bits 19:0. Commands: 2 WRITE, 3 COPY,
4 INDIRECT_BUFFER, 5 SEMAPHORE, 6 FENCE, 7 TRAP, 9 SRBM_WRITE, 0xD CONSTANT_FILL, 0xE POLL_REG_MEM, 0xF NOP.

| Packet | Words |
|---|---|
| NOP | header only (0xF0000000) |
| WRITE | header (count = data words); destination low & 0xFFFFFFFC; destination high & 0xFF; data words |
| COPY, word aligned | header (b = 0, count = words, at most 0xFFFFF); destination low & 0xFFFFFFFC; source low & 0xFFFFFFFC; destination high & 0xFF; source high & 0xFF |
| COPY, byte aligned | header (b = 1, count = bytes, at most 0xFFFFF); destination low; source low; destination high & 0xFF; source high & 0xFF |
| INDIRECT_BUFFER | header (4 << 28) \| (VMID << 20); IB address low & 0xFFFFFFE0; (IB length in words << 12) \| (address high & 0xFF). The packet must end on an 8-word boundary: pad with NOP until (write pointer & 7) == 5 before it. IBs are aligned to 32 bytes |
| FENCE | header (6 << 28); address low & 0xFFFFFFFC; address high & 0xFF; sequence number |
| TRAP | header (7 << 28): raises the engine's trap interrupt; emitted after a fence |
| SEMAPHORE | header (5 << 28) with s = 0 wait, s = 1 signal; address low & 0xFFFFFFFC; address high & 0xFF |
| SRBM_WRITE | header (9 << 28); (0xF << 16) \| (register offset >> 2); value |
| CONSTANT_FILL | header (count = words); destination low & 0xFFFFFFFC; fill value; destination address bits 39:32 placed in bits 23:16 of the fourth word (address high << 16) |

A copy of n bytes is split into packets of at most 0xFFFFF bytes (radeon), 0xFFFF8 bytes (amdgpu, which also limits fills to
0xFFFF8 bytes) or 0xFFFE0 bytes / 0x3FFFE0 with word alignment (Mesa's limits for user-space copies). After the engine's fence
the radeon driver also flushes HDP with an `SRBM_WRITE` of 1 to `HDP_MEM_COHERENCY_FLUSH_CNTL`.

The COPY header's bits 27:20 are a sub-command byte; the b and t flags above are its bits 0x40 and 0x08. PAL's header for this
engine (`DMA_CMD_HEADER_CAYMAN`, used for GFX6) splits the byte further: bit 26 "r8xx command" (0x40), bit 23 tiling (0x08) and
bits 22:20 a 3-bit command id (0x07); PAL uses id 1 for the partial (sub-rectangle) copies and id 5 for the tiled-to-tiled copy
(PAL). The radeon command checker (`evergreen_dma_cs_parse`, shared by GFX6) accepts these sub-commands, with the packet length
in words and the positions of the address words it relocates:

| Sub-command | Copy | Words | Address words |
|---|---|---|---|
| 0x00 | linear, word aligned | 5 | destination 1 low, source 2 low; destination 3 high, source 4 high |
| 0x08 | linear to tiled or tiled to linear (bit 31 of word 2 = to linear) | 9 | tiled 1 (>> 8); linear 7 low, 8 high |
| 0x40 | linear, byte aligned | 5 | as 0x00 |
| 0x41 | linear sub-rectangle ("partial") | 9 | source 1 low, 2 high; destination 4 low, 5 high |
| 0x44 | linear broadcast to two destinations | 7 | destination 1, destination 2, source low in 1 to 3; highs in 4 to 6 |
| 0x48 | linear to tiled, frame to field | 10 | destinations 1, 2 (>> 8); source 8 low, 9 high |
| 0x49 | linear/tiled sub-rectangle | 12 | tiled 1 (>> 8); linear 7 low, 8 high |
| 0x4B | linear to tiled broadcast | 10 | destinations 1, 2 (>> 8); source 8 low, 9 high |
| 0x4C | linear/tiled in tile units | 9 | tiled 1 (>> 8); linear 7 low, 8 high |
| 0x4D | tiled to tiled sub-rectangle (tile units) | 13 | source 1, destination 4 (>> 8) |
| 0x4F | linear to tiled broadcast in tile units | 10 | destinations 1, 2 (>> 8); source 8 low, 9 high |

The 0x44 broadcast is fully described by its address words (count in the header as for 0x00). The tiled copies use these
words. Field widths are from PAL's `sdma10_pkt_struct.h` (the `si_bits` variants where GFX6 differs from Cayman); Mesa 19.3
`si_dma.c` (0x08 only) puts every field it writes at the same shift.

Tiled copy 0x08, 9 words (Mesa 19.3 and PAL):

| Word | Content |
|---|---|
| 0 | header: command 3, sub-command 0x08, count = dwords copied by this packet |
| 1 | tiled surface address bits 39:8 |
| 2 | 17:16 `MACRO_TILE_ASPECT`; 19:18 `BANK_WIDTH`; 22:21 `BANK_HEIGHT`; 26:24 log2(bytes per element); 30:27 `ARRAY_MODE`; 31 direction (1 tiled to linear, 0 linear to tiled); other bits reserved |
| 3 | 10:0 pitch in tiles - 1 (pitch in elements / 8 - 1); 29:16 tiled height in elements - 1 |
| 4 | 21:0 slice size in tiles - 1 (pitch * height / 64 - 1); 30:26 `PIPE_CONFIG` |
| 5 | 13:0 tiled x; 28:18 tiled z |
| 6 | 13:0 tiled y; 23:21 log2(tile split bytes / 64); 26:25 `NUM_BANKS`; 28:27 `MICRO_TILE_MODE`; 31:30 tiled-surface swap mode |
| 7 | linear address bits 31:2 (the address of the first copied element; bits 1:0 ignored) |
| 8 | 7:0 linear address bits 39:32; 31:30 linear-surface swap mode |

The tile-mode fields take the hardware encodings of the GFX6 tile-mode word (9.8). Mesa split a copy into packets of at most
0x3FFFE0 bytes, whole rows each, advancing tiled y and the linear address per packet, and required the pitch, x, y and height to
be multiples of 8, equal pitches, x = 0 and the full width and height of the level. Mesa 19.3 disabled this path for
everything but buffer copies after random GPU lock-ups were reported (freedesktop.org bugs 85647 and 83500); the cause was
never found. PAL never emits 0x08; it uses 0x49 for all linear/tiled copies. Evergreen and Cayman use the same packet without
`PIPE_CONFIG` in word 4 and with the non-displayable flag at bit 28 of word 6 (Mesa amber `r600/evergreen_state.c`; PAL's
Evergreen variant also has a "virtual address" bit 29 there).

Linear sub-rectangle 0x41, 9 words (PAL `DMA_CMD_PACKET_L2L_PARTIAL_COPY`, `oss1DmaCmdBuffer.cpp`):

| Word | Content |
|---|---|
| 0 | header: command 3, sub-command 0x41; PAL leaves the count field 0 |
| 1 | source address bits 31:2 (the first element of the rectangle) |
| 2 | 7:0 source address bits 39:32; 9:8 swap mode; 10 virtual-address flag (PAL writes 0); 31:13 source row pitch (PAL writes it in bytes) |
| 3 | source slice pitch (PAL writes it in bytes) |
| 4 to 6 | destination, as words 1 to 3 |
| 7 | 13:0 width, 29:16 height, in elements (not minus one) |
| 8 | 10:0 depth (not minus one); 31:29 log2(bytes per element) |

PAL requires both addresses and the row width in bytes to be multiples of 4.

Linear/tiled sub-rectangle 0x49, 12 words (PAL `DMA_CMD_PACKET_L2TT2L_PARTIAL_COPY`): words 1 to 6 are those of 0x08 (tiled
base, tiling word, pitch/height, slice/`PIPE_CONFIG`, x/z, y/tile split/banks/micro mode/swap); word 7 the linear address bits
31:2 of the rectangle's first element; word 8 as word 2 of 0x41 (address high, swap, row pitch in 31:13); word 9 the linear
slice pitch; word 10 width (13:0) and height (29:16); word 11 depth (10:0). PAL leaves the header count and the element-size
field of word 11 at 0 (the element size is in word 2) and requires tiled x times bytes per element and the width in bytes to be
multiples of 4.

Tiled-to-tiled sub-rectangle 0x4D, 13 words (PAL `DMA_CMD_PACKET_T2T_PARTIAL_COPY`, `WriteCopyImageTiledToTiledCmd`):

| Word | Content |
|---|---|
| 0 | header: command 3, sub-command 0x4D, count 0 |
| 1 | source tiled base bits 39:8 |
| 2 | source: 10:0 pitch in tiles - 1, 29:16 height - 1 |
| 3 | source: 21:0 slice in tiles - 1, 30:26 `PIPE_CONFIG` |
| 4 to 6 | destination, as words 1 to 3 |
| 7 | tiling word for both surfaces: 2:1 source swap; 5:3 log2(tile split / 64); 8:7 `NUM_BANKS`; 10:9 `MICRO_TILE_MODE`; 13:12 destination swap; 17:16 `MACRO_TILE_ASPECT`; 19:18 `BANK_WIDTH`; 22:21 `BANK_HEIGHT`; 26:24 log2(bytes per element); 30:27 `ARRAY_MODE`; 31 direction (PAL writes 0) |
| 8 | destination x / 8 in 13:3, source x / 8 in 29:19 (x in elements, a multiple of 8) |
| 9 | destination y / 8 in 13:3, source y / 8 in 29:19 |
| 10 | 10:0 destination z, 26:16 source z |
| 11 | width / 8 in 13:3, height / 8 in 29:19 |
| 12 | 10:0 depth |

PAL fills word 7 from the source surface only, so both surfaces must have the same tiling parameters.

Width defect of the sub-rectangle copies (PAL `GetNextExtentAndOffset`, `CalcBadModValue`, which describes it as a hardware
shift defect): a width in elements that is a multiple of 0x4000 >> log2(bytes per element) does not copy correctly. PAL then
copies all but the last 8 elements in one packet and the last 8 in a second, with x and the linear address advanced.

The tiling words of the frame-to-field (0x48), broadcast (0x4B, 0x4F) and tile-unit (0x4C) sub-commands have no source; no
driver uses them, and 0x41, 0x49 and 0x4D cover every copy a driver makes (section 19).

### 10.9 SDMA packets (GFX7)

Header: opcode in bits 7:0, sub-opcode in bits 15:8, extra bits in 31:16. Opcodes: 0 NOP, 1 COPY, 2 WRITE, 4 INDIRECT_BUFFER,
5 FENCE, 6 TRAP, 7 SEMAPHORE, 8 POLL_REG_MEM, 9 COND_EXEC, 11 CONSTANT_FILL, 12 GENERATE_PTE_PDE, 13 TIMESTAMP, 14 SRBM_WRITE.
COPY sub-opcodes: 0 linear, 1 tiled, 3 structure of arrays, 4 linear sub-window, 5 tiled sub-window, 6 tiled-to-tiled sub-window.
WRITE sub-opcodes: 0 linear, 1 tiled.

| Packet | Words |
|---|---|
| NOP | header only (0) |
| COPY linear | header; byte count (at most 0x1FFFFF; Mesa uses at most 0x3FFF00 on these chips); 0; source low; source high; destination low; destination high |
| WRITE linear | header; destination low; destination high; word count; data words |
| INDIRECT_BUFFER | header with extra bits = VMID & 0xF; IB address low & 0xFFFFFFE0; address high; length in words. The packet (4 words) must end on an 8-word boundary: pad with NOP until (write pointer & 7) == 4 before it |
| FENCE | header; address low; address high; sequence number |
| TRAP | header only (1 word on GFX7: radeon and amdgpu `cik_sdma.c`, PAL `sdma20_pkt_struct.h`; SDMA 2.4 and later add an interrupt-context word) |
| SEMAPHORE | header with extra bits: bit 13 (O) 0 = increment, 1 = write 1; bit 14 (S) 1 = signal, 0 = wait; bit 15 (M) mailbox mode; address low & 0xFFFFFFF8; address high |
| POLL_REG_MEM | header with extra bits: operation << 10 (0 poll, 1 write-wait-write), function << 12 (as `WAIT_REG_MEM`), bit 15 = memory instead of register; address or register >> 2; second register or address high; reference; mask; (retry count << 16) \| poll interval |
| CONSTANT_FILL | header (extra bits: fill element size << 14, 0 = byte fill, 2 = dword fill; the amdgpu driver passes 0); destination low; destination high; fill value; byte count |
| GENERATE_PTE_PDE | section 9.3 |
| SRBM_WRITE | header with extra bits = byte enable << 12 (0xF000 for all four); register offset >> 2; value |
| TIMESTAMP | sub-opcode 0 set local, 1 get local, 2 get global |
| COND_EXEC | header; address low; address high; bits 13:0 = number of following words whose execution depends on the value at the address. 4 words on SDMA 2.0 (PAL, which uses it for boolean predication of DMA work); SDMA 2.4 inserts a reference word before the count. No Linux GFX7 code emits it, and the sources read do not state the polarity of the test, so a driver should not rely on it |

After a fence, the radeon driver emits TRAP and then an HDP flush (10.5).

Sub-window copies (SDMA 2.0 as on GFX7, from Mesa `ac_cmdbuf_sdma.c`; x, y, z offsets and sizes are in elements, pitches in
elements, slice pitches in elements per slice; the GFX7 forms take width, height and depth as plain values, not minus one):

| Packet | Words |
|---|---|
| COPY linear sub-window (sub-opcode 4), 13 words | 0: header, log2(bytes per element) in bits 31:29; 1-2: source address low, high; 3: source x (15:0), y (31:16); 4: source z (11:0) and source pitch - 1 (29:16, pitch at most 16384); 5: source slice pitch - 1; 6-7: destination address low, high; 8: destination x, y; 9: destination z and pitch - 1 as word 4; 10: destination slice pitch - 1; 11: width (15:0) and height (31:16); 12: depth |
| COPY tiled sub-window (sub-opcode 5), 14 words | 0: header, bit 31 = direction (1 tiled to linear, 0 linear to tiled); 1-2: tiled surface address low, high (base, 256-byte aligned); 3: tiled x, y; 4: tiled z (11:0) and pitch in tiles - 1 (27:16, pitch in tiles = pitch / 8); 5: slice pitch in tiles - 1 (slice size in elements / 64 - 1); 6: tiling information (below); 7-8: linear address low, high; 9: linear x, y; 10: linear z (11:0) and linear pitch - 1 (29:16); 11: linear slice pitch - 1; 12: width (15:0), height (31:16); 13: depth |

Every field of every SDMA packet, with exact bit ranges, is in
[SouthernSeaIslands.SdmaPackets.md](SouthernSeaIslands.SdmaPackets.md) (generated from the SDMA 2.4 packet header of the
amdgpu driver, compared field by field with PAL's SDMA 2.0 header `sdma20_pkt_struct.h`; the differences are listed at the
top of the companion). The field ranges that matter for the copies above: x and y 13:0 and 29:16; z 11:0 on SDMA 2.0 (PAL;
10:0 in the SDMA 2.4 header); linear pitch - 1 29:16 and linear slice pitch - 1 27:0; tiled pitch in tiles - 1 27:16 (12 bits;
Mesa keeps it below 2^11) and slice in tiles - 1 21:0; rectangle width 13:0, height 29:16 and depth 11:0 (PAL; 10:0 in SDMA
2.4). Mesa 19.3 keeps depth below 2048, inside both.

Tiling-information word (word 6 of the tiled sub-window copy, words 6 and 12 of the tile-to-tile copy):

| Bits | Field | Value |
|---|---|---|
| 2:0 | `element_size` | log2(bytes per element). In the destination word of a tile-to-tile copy PAL's SDMA 2.0 header names the field `dst_element_size` and the SDMA 2.4 header leaves it reserved; Mesa writes 0 there |
| 6:3 | `array_mode` | `ARRAY_MODE` of the tile-mode entry |
| 10:8 | `mit_mode` | `MICRO_TILE_MODE_NEW` |
| 13:11 | `tilesplit_size` | log2(tile split bytes / 64) |
| 16:15 | `bank_w` | `BANK_WIDTH` of the macro-tile entry (2-bit encoding) |
| 19:18 | `bank_h` | `BANK_HEIGHT` |
| 22:21 | `num_bank` | `NUM_BANKS` |
| 25:24 | `mat_aspt` | `MACRO_TILE_ASPECT` |
| 30:26 | `pipe_config` | `PIPE_CONFIG` |

Requirements Mesa 19.3 (`cik_sdma.c`, the last version with a GFX7 SDMA texture-copy path) checks before using these packets
on GFX7:

- Linear sub-window: pitches at most 16384, slice pitches at most 2^28, width and height below 16384 and depth below 2048 (GFX7
  rejects the maximum value itself). On Bonaire and Kaveri, x + width and y + height must not equal 16384.
- Tiled sub-window: tiled base 256-byte aligned; linear address 4-byte aligned; linear pitch, linear x, tiled x and width
  multiples of max(1, 4 / bytes per element); not the rotated micro mode; tile split at most 4 KiB; pitch in tiles - 1 below
  2^11; slice in tiles - 1 below 2^22. Width, height and depth below 16384, 16384 and 2048. Bonaire and Kaveri: not with a
  linear pitch of 16384 at 16 bytes per element. Bonaire, Kaveri and Kabini: tiled x + width and tiled y + height must not
  equal 16384. The engine reads the linear surface in units of a granularity, so the first linear access starts
  (tiled x mod g) elements before the linear start and the last one is rounded up to g; the driver must make sure that range is
  mapped. g in elements: display micro mode 64 / (8 * bpe) for 1 byte per element, else 128 / (8 * bpe); thin and depth micro
  modes 64 / (8 * bpe) up to 2 bytes, 128 / (8 * bpe) up to 8 bytes, 256 / (8 * bpe) above (bpe in bytes; Mesa computes
  these in integer arithmetic).
- Tile-to-tile (sub-opcode 6), 15 words: 0 header; 1-2 source address (256-byte aligned); 3 source x | y << 16; 4 source z |
  source pitch in tiles - 1 << 16; 5 source slice in tiles - 1; 6 source tiling information (with `element_size`); 7-8
  destination address; 9 destination x | y << 16; 10 destination z | pitch in tiles - 1 << 16; 11 destination slice in tiles -
  1; 12 destination tiling information (`element_size` 0); 13 width | height << 16; 14 depth. Source and destination x and y,
  width and height multiples of 8 (a region that ends at the surface edge may be rounded up to 8); equal micro tile modes; tile
  splits at most 4 KiB; the GFX7 size limits above; on Bonaire, Kaveri and Kabini x + width and y + height must not equal
  16384. GFX7 takes width, height and depth as plain values; GFX8 and later take width - 8, height - 8 and depth - 1 here (and
  minus 1 in the other sub-window copies).
- Structure-of-arrays copy (COPY_STRUCT, sub-opcode 3, PAL `SDMA_SUBOP_COPY_SOA`), 8 words: 0 header; 1-2 structure buffer
  address; 3 start index; 4 element count; 5 `stride` (10:0) with `struct_sw` (17:16), `struct_ha` (22), `linear_sw` (25:24)
  and `linear_ha` (30); 6-7 linear address. Bit 31 of the header is named `detile`. The SDMA 2.0 header in PAL gives the same
  layout. No Linux, Mesa or PAL code emits this packet. The GFX6 DMA engine's counterpart in PAL is named a linear-to-structure /
  structure-to-linear copy with a one-bit `d` field, which suggests that `detile` selects the direction, but no source states
  it, nor the unit of `stride` (section 19). A driver does not need the packet: buffer copies use COPY linear.

SDMA 1.0 to 3.x cannot ignore page faults on unmapped sparse pages (Mesa `ac_gpu_info.c`).

### 10.10 User command validation

The radeon driver parses every GFX6 user command buffer even though it runs in a per-process address space: only type-3 packets
from a fixed list are allowed (type-0 packets are rejected, type-2 fillers accepted), and register-setting packets may only touch
context registers (0x28000 and above), shader registers (0xB000 to 0xBFFF) and these configuration registers: `GRBM_GFX_INDEX`,
`CP_STRMOUT_CNTL`, `VGT_VTX_VECT_EJECT_REG`, `VGT_CACHE_INVALIDATION`, `VGT_ESGS_RING_SIZE`, `VGT_GSVS_RING_SIZE`,
`VGT_GS_VERTEX_REUSE`, `VGT_PRIMITIVE_TYPE`, `VGT_INDEX_TYPE`, `VGT_NUM_INDICES`, `VGT_NUM_INSTANCES`, `VGT_TF_RING_SIZE`,
`VGT_HS_OFFCHIP_PARAM`, `VGT_TF_MEMORY_BASE`, `PA_CL_ENHANCE`, `PA_SU_LINE_STIPPLE_VALUE`, `PA_SC_LINE_STIPPLE_STATE`,
`PA_SC_ENHANCE`, `SQC_CACHES`, `SPI_STATIC_THREAD_MGMT_1` to `_3`, `SPI_PS_MAX_WAVE_ID`, `SPI_CONFIG_CNTL`, `SPI_CONFIG_CNTL_1`,
`TA_CNTL_AUX`, `TA_CS_BC_BASE_ADDR`. Packets that write registers or memory through an address (`WRITE_DATA`, `COPY_DATA`,
`COND_WRITE`, `COPY_DW`, `CP_DMA`) are checked so that a register destination is in the same set. GFX7 relies on the VM for
isolation: user IBs always run in a VMID from 1 to 15 and cannot reach kernel memory; privileged register writes from them raise
the privileged-register interrupt.

## 11. Rendering and compute state

The state registers, with every field and enumeration, are in
[SouthernSeaIslands.StateRegisters.md](SouthernSeaIslands.StateRegisters.md). The shader instruction set and calling conventions
are in [GcnShaderIsa.md](GcnShaderIsa.md). This section gives the structure a driver needs to emit a draw.

### 11.1 Register groups

| Group | Range | Set with | Contents |
|---|---|---|---|
| Configuration | 0x8000 - 0xAFFF | `SET_CONFIG_REG` | Global, not per context. Changing them needs an idle pipeline |
| Shader | 0xB000 - 0xBFFF | `SET_SH_REG` | Per stage: program address, resources, user data |
| Context | 0x28000 - 0x2FFFF | `SET_CONTEXT_REG` | Per hardware context: render targets, depth, blend, raster, viewport, VGT, SPI |
| User configuration | 0x30000 - 0x3FFFF | `SET_UCONFIG_REG` | GFX7: primitive type, index type, instance count, ring sizes, border colour base for compute |

### 11.2 Shader stages

The pipeline has up to six hardware stages; which ones run is set by `VGT_SHADER_STAGES_EN` (0x28B54), `VGT_GS_MODE` (0x28A40) and
`VGT_TF_PARAM` (0x28B6C).

| Stage | Role | Program address LO / HI | RSRC1 / RSRC2 | User data 0 |
|---|---|---|---|---|
| PS | pixel shader | 0xB020 / 0xB024 | 0xB028 / 0xB02C | 0xB030 |
| VS | vertex shader (or the last geometry stage: copy shader after GS, domain shader after tessellation) | 0xB120 / 0xB124 | 0xB128 / 0xB12C | 0xB130 |
| GS | geometry shader | 0xB220 / 0xB224 | 0xB228 / 0xB22C | 0xB230 |
| ES | "export" shader feeding the GS (vertex or domain shader) | 0xB320 / 0xB324 | 0xB328 / 0xB32C | 0xB330 |
| HS | hull (tessellation control) shader | 0xB420 / 0xB424 | 0xB428 / 0xB42C | 0xB430 |
| LS | "local" shader feeding the HS (vertex shader) | 0xB520 / 0xB524 | 0xB528 / 0xB52C | 0xB530 |
| CS | compute | 0xB830 / 0xB834 | 0xB848 / 0xB84C | 0xB900 |

- Program address: LO = address >> 8 (code is 256-byte aligned), HI = address bits 47:40.
- RSRC1: number of vector registers ((n - 1) / 4), scalar registers ((n - 1) / 8), priority, float mode, privilege, DX10 clamp,
  debug, IEEE mode, plus stage-specific fields (for VS the number of clip/cull outputs and the position-output count are in
  other registers; for CS the bulky and CDBG fields). RSRC2: scratch enable, user SGPR count (how many user-data registers are
  loaded into s-registers at start), trap enable, and stage-specific fields (PS: wave count per interpolant; VS: stream-out
  enables and offsets; CS: thread-group ID enables, TID component count, LDS size in 512-byte units (GFX6: bits differ; see the
  companion)).
- User data: 16 registers per stage, loaded into scalar registers s0 upwards before the shader runs. Drivers pass pointers to
  descriptor tables and small constants through them. HI address parts of 32-bit pointers come from the stage's
  program-address HI or from a fixed 32-bit "address32" window.
- On GFX7, `SPI_SHADER_PGM_RSRC3_*` (per stage, at LO - 4) holds a CU enable mask and a wave limit; Mesa writes CU enable all
  ones and wave limit 0x3F for PS, LS and ES and a wave limit of 0x3F for HS.
- GS output goes through two memory rings whose base and size are global: ES-to-GS ring (`VGT_ESGS_RING_BASE` / `_SIZE`) and
  GS-to-VS ring (`VGT_GSVS_RING_BASE` / `_SIZE`); sizes are in units of 256 bytes. On GFX6 the size registers are configuration
  registers (0x88C8, 0x88CC), on GFX7 uconfig (0x30900, 0x30904). Changing them requires `VS_PARTIAL_FLUSH` and `VGT_FLUSH`
  events first. Item sizes: `VGT_ESGS_RING_ITEMSIZE`, `VGT_GSVS_RING_ITEMSIZE`, `VGT_GS_VERT_ITEMSIZE` (in words).
- Tessellation uses off-chip buffers for HS output: `VGT_HS_OFFCHIP_PARAM` (0x89B0 / 0x3093C) and `VGT_TF_MEMORY_BASE`
  (0x89B8 / 0x30940, address >> 8), with `VGT_TF_RING_SIZE`. Mesa uses 8192-word buffers (4096 on Hawaii).

### 11.3 Raster configuration

`PA_SC_RASTER_CONFIG` (0x28350) and, on GFX7, `PA_SC_RASTER_CONFIG_1` (0x28354) tell the scan converter how screen tiles map to
packers, render backends and shader engines. Values used when all backends are present (Mesa `ac_gpu_info.c`; the kernel's
clear-state code uses the same except where noted):

| Chip | `PA_SC_RASTER_CONFIG` | `PA_SC_RASTER_CONFIG_1` |
|---|---|---|
| Hainan, Kabini, Mullins | 0x00000000 | 0x00000000 |
| Cape Verde | 0x0000124A | - |
| Oland | 0x00000082 | - |
| Kaveri | 0x00000002 (kernel clear state: 0; Mesa uses 0 with the radeon kernel driver, see section 16) | 0x00000000 |
| Bonaire | 0x16000012 | 0x00000000 |
| Tahiti, Pitcairn | 0x2A00126A | - |
| Hawaii | 0x3A00161A | 0x0000002E |

When render backends are disabled (harvested parts), the value is adjusted per shader engine and written with that engine
selected in `GRBM_GFX_INDEX` (rule in Mesa `ac_get_harvested_configs`): with rb_per_se = RBs / SEs and rb_per_pkr = min(RBs /
SEs / SHs, 2): if a whole SE of a pair has no backends, set `SE_MAP` to 0 or 3 to route to the surviving one (and on GFX7 with
more than two SEs, `SE_PAIR_MAP` likewise for a dead pair); if a packer has no backends, set `PKR_MAP` to 0 or 3; within each
packer, if one of its two backends is missing, set that packer's `RB_MAP_PKRn` to 0 or 3 to select the surviving one. Value 0
selects the first of the two, 3 the second.

### 11.4 Draw commands

A minimal indexed draw, after all state is set:

1. Primitive type: `VGT_PRIMITIVE_TYPE` (GFX6 `SET_CONFIG_REG` 0x8958; GFX7 `SET_UCONFIG_REG` 0x30908).
2. `INDEX_TYPE` packet (1 word: 0 = 16-bit, 1 = 32-bit indices; bits 3:2 select byte swapping) and `NUM_INSTANCES` packet (1 word).
3. Vertex buffers are not hardware state: the vertex shader fetches attributes itself through buffer descriptors reached from
   user data. The base vertex and start instance are passed in two user-data registers of the vertex stage.
4. `DRAW_INDEX_2` (5 body words): maximum index count (for bounds clamping); index buffer address low; address high; index count;
   draw initiator (`VGT_DRAW_INITIATOR` layout: source select bits 1:0 = 0 DMA (index buffer); major mode bits 3:2;
   bit 5 not-end-of-packet (unsupported on these chips)).
   Without indices: `DRAW_INDEX_AUTO` (2 words): vertex count; draw initiator with source select 2 (auto index), optionally bit 6
   "use opaque" for stream-out driven draws.
5. Indirect draws: `SET_BASE` (base index 1, then address low and high of the argument buffer), then `DRAW_INDIRECT` or
   `DRAW_INDEX_INDIRECT` (4 words: offset into the buffer; the shader-register index, relative to 0xB000 >> 2, that receives the
   base vertex; the one that receives the start instance; draw initiator), with `INDEX_BASE` (address low, high) and
   `INDEX_BUFFER_SIZE` (count) set before for the indexed form. `DRAW_INDIRECT_MULTI` / `DRAW_INDEX_INDIRECT_MULTI` (9 words)
   add: draw-ID register and enables; draw count; count-buffer address low and high; stride; initiator.
6. Primitive restart: `VGT_MULTI_PRIM_IB_RESET_EN` (0x28A94) and `VGT_MULTI_PRIM_IB_RESET_INDX` (0x2840C).
7. `IA_MULTI_VGT_PARAM` (0x28AA8) controls how primitives are split between the two (or four) VGT/SE halves: `PRIMGROUP_SIZE`,
   `PARTIAL_VS_WAVE_ON`, `SWITCH_ON_EOP`, `PARTIAL_ES_WAVE_ON`, `SWITCH_ON_EOI`, and on Hawaii `WD_SWITCH_ON_EOP`. Several
   hardware bugs constrain it (section 16).

Events: `EVENT_WRITE` (1 word, or 3 with an address for query events): event type in bits 5:0, event index in bits 11:8
(0 other, 1 ZPASS_DONE, 2 SAMPLE_PIPELINESTAT, 3 SAMPLE_STREAMOUTSTATS, 4 partial flush such as `PS_PARTIAL_FLUSH` /
`VS_PARTIAL_FLUSH` / `CS_PARTIAL_FLUSH`, 5 end-of-pipe timestamps, 7 cache flushes). The event-type enumeration is in the
StateRegisters companion (`VGT_EVENT_INITIATOR`).

### 11.5 Compute

1. Set `COMPUTE_PGM_LO` / `_HI`, `COMPUTE_PGM_RSRC1` / `_RSRC2`, user data, `COMPUTE_RESOURCE_LIMITS` (0xB854; waves per SH limit
   and similar), `COMPUTE_TMPRING_SIZE` (0xB860; scratch: wave count bits 11:0, wave size in 1 KiB units bits 24:12).
2. Preamble state (Mesa): `COMPUTE_PGM_HI` for the 32-bit code window, `COMPUTE_STATIC_THREAD_MGMT_SE0` / `SE1` (0xB858, 0xB85C;
   on GFX7 also `SE2` / `SE3` 0xB864, 0xB868) = CU enable masks for both shader arrays (zero for engines the chip lacks), and the
   compute border-colour base (`TA_CS_BC_BASE_ADDR`: 0x950C on GFX6; 0x30E00 and `_HI` 0x30E04 on GFX7; address >> 8).
3. `COMPUTE_NUM_THREAD_X/Y/Z` (0xB81C..0xB824): threads per group in each dimension (bits 15:0; bits 31:16 hold the partial-group
   size when partial groups are enabled). `COMPUTE_START_X/Y/Z` (0xB810..0xB818): first group.
4. `DISPATCH_DIRECT` with the compute shader-type bit (4 body words): group counts X, Y, Z; dispatch initiator
   (`COMPUTE_DISPATCH_INITIATOR` layout: bit 0 compute shader enable, bit 1 partial thread groups, bit 2 force start at 000,
   bit 3 ordered append enable, bit 4 ordered append mode, bit 5 use thread dimensions, bit 6 order mode; higher bits in the
   companion). `DISPATCH_INDIRECT`: on the graphics ring (2 words: offset, initiator) after
   `SET_BASE` (base index 1); on GFX7 compute queues (3 words: address low, address high, initiator).
5. Thread groups of more than 256 threads hang some chips unless handled (section 16).

### 11.6 Resource descriptors

Shaders address resources through in-memory descriptors loaded with scalar-memory instructions; the hardware interprets them in
the texture and buffer instructions. Field layouts are in the StateRegisters companion under the register names below (the
"offsets" 0x8F00 onwards are only labels for the descriptor words).

- Buffer descriptor, 4 words (`SQ_BUF_RSRC_WORD0..3`): word 0 base address low; word 1 base address high (bits 15:0), stride
  (bits 29:16), cache swizzle, swizzle enable; word 2 number of records (in units of stride, or bytes when stride is 0); word 3
  destination swizzle X/Y/Z/W, number format, data format, element size, index stride, add-thread-ID enable, ATC, hash enable,
  heap, memory type, resource type (bits 31:30).
- Image descriptor, 8 words (`SQ_IMG_RSRC_WORD0..7`): word 0 base address >> 8; word 1 base address high (bits 7:0), minimum LOD
  (bits 19:8, 4.8 fixed point), data format (bits 25:20), number format (bits 29:26); word 2 width - 1 (bits 13:0), height - 1
  (bits 27:14), performance modulation; word 3 swizzle, base level, last level, `TILING_INDEX` (bits 24:20), power-of-two
  padding, resource type (bits 31:28: 8 1D, 9 2D, 10 3D, 11 cube, 12 1D array, 13 2D array, 14 2D MSAA, 15 2D MSAA array);
  word 4 depth - 1 (bits 12:0), pitch - 1 (bits 26:13); word 5 base array slice, last array slice; word 6 minimum LOD
  warning and LOD counter fields; word 7 unused. The FMASK of a multisampled texture is bound as a second image descriptor.
- Sampler descriptor, 4 words (`SQ_IMG_SAMP_WORD0..3`): clamp modes, maximum anisotropy, depth compare function, forced
  unnormalised coordinates, filter mode; minimum and maximum LOD (4.8 fixed point); LOD bias, magnification / minification / Z /
  mip filters; border colour pointer (index into the border colour table at `TA_BC_BASE_ADDR`, 0x28080, address >> 8; entries
  are 4 floats) and border colour type.

### 11.7 Render targets and depth

- Colour buffer n (0 to 7) registers start at 0x28C60 + 0x3C * n: `CB_COLORn_BASE` (address >> 8), `_PITCH` (tile-max pitch:
  pitch / 8 - 1), `_SLICE` (pitch * height / 64 - 1), `_VIEW` (first and last slice), `_INFO` (format, number type, component
  swap, endian, fast clear, compression, blend clamp/bypass, simple float, round mode), `_ATTRIB` (tile mode index, FMASK tile
  mode index, samples, fragments, force-destination-alpha-1), `_CMASK`, `_CMASK_SLICE`, `_FMASK`, `_FMASK_SLICE`,
  `_CLEAR_WORD0/1`. `CB_TARGET_MASK` (0x28238) and `CB_SHADER_MASK` (0x2823C) hold 4 write-enable bits per target.
  `CB_COLOR_CONTROL` (0x28808): mode (normal, eliminate fast clear, resolve, FMASK decompress) and ROP3.
  `CB_BLENDn_CONTROL` (0x28780 + 4 * n).
- Depth: `DB_DEPTH_INFO` (0x2803C; address-format fields on GFX7), `DB_Z_INFO` (0x28040: format, samples, tile mode index, HiZ
  enables), `DB_STENCIL_INFO` (0x28044), `DB_Z_READ_BASE` / `DB_STENCIL_READ_BASE` / `DB_Z_WRITE_BASE` / `DB_STENCIL_WRITE_BASE`
  (0x28048 onwards, address >> 8), `DB_DEPTH_SIZE` (0x28058: pitch and height in tile units), `DB_DEPTH_SLICE`, `DB_DEPTH_VIEW`
  (0x28008), `DB_HTILE_DATA_BASE` (0x28014), `DB_HTILE_SURFACE` (0x28ABC), `DB_DEPTH_CONTROL` (0x28800: tests, functions, write
  enable), `DB_SHADER_CONTROL` (0x2880C), `DB_RENDER_CONTROL` (0x28000), `DB_RENDER_OVERRIDE` (0x2800C).
- Raster and viewport: `PA_SU_SC_MODE_CNTL` (0x28814: cull, front face, polygon mode, offsets), `PA_CL_CLIP_CNTL` (0x28810),
  `PA_CL_VTE_CNTL` (0x28818), viewport transform `PA_CL_VPORT_XSCALE` onwards (0x2843C, 6 floats per viewport, 16 viewports),
  viewport scissors (0x28250 + 8 * n), `PA_SC_AA_CONFIG` (0x28BE0), `PA_SC_MODE_CNTL_0` (0x28A48).
- Shader interface: `SPI_VS_OUT_CONFIG` (0x286C4: number of VS outputs - 1), `SPI_PS_INPUT_CNTL_0..31` (0x28644: per PS input the
  VS output it reads, flat shading, default value), `SPI_PS_INPUT_ENA` / `_ADDR` (0x286CC: which barycentrics and built-ins the
  PS receives), `SPI_PS_IN_CONTROL` (0x286D8: number of interpolants), `SPI_BARYC_CNTL` (0x286E0), `SPI_SHADER_POS_FORMAT`
  (0x2870C), `SPI_SHADER_Z_FORMAT` (0x28710), `SPI_SHADER_COL_FORMAT` (0x28714: export format per target).

Defaults Mesa establishes once per context on these chips (`ac_cmdbuf.c`): generic scissor = window-offset disabled, bottom-right
16384 x 16384; `VGT_HOS_MAX_TESS_LEVEL` = 64.0; without clear state also `VGT_HOS_MIN_TESS_LEVEL` 0, `PA_CL_NANINF_CNTL` 0,
`DB_SRESULTS_COMPARE_STATE0/1` 0, `DB_PRELOAD_CONTROL` 0, `VGT_PRIMITIVEID_RESET` 0, `VGT_STRMOUT_BUFFER_CONFIG` 0,
`VGT_GS_PER_VS` 2, `VGT_VTX_CNT_EN` 0; `TA_BC_BASE_ADDR` (and `_HI` on GFX7); on GFX6 `PA_CL_ENHANCE` = `NUM_CLIP_SEQ` 3 |
`CLIP_VTX_REORDER_ENA`; line stipple value and state 0; `VGT_VERTEX_REUSE_BLOCK_CNTL` 14, `VGT_OUT_DEALLOC_CNTL` 16, window
scissor top-left = window-offset disabled, screen scissor top-left 0; the raster configuration of 11.3; `VGT_GS_PER_ES` 128,
`VGT_ES_PER_GS` 0x40, `VGT_MAX_VTX_INDX` 0xFFFFFFFF, `VGT_MIN_VTX_INDX` 0, `VGT_INDX_OFFSET` 0; `VGT_INSTANCE_STEP_RATE_0` 1.

### 11.8 Stream-out (transform feedback)

On these chips stream-out is done by the last geometry stage (the VS hardware stage) writing to ordinary buffers with buffer
store instructions; the VGT only counts primitives, checks for overflow and tells each wave where to write. Sequence from
radeonsi (`si_state_streamout.c`, `ac_cmdbuf.c`) and the shader lowering in `ac_nir_prerast_utils.c`:

1. Registers per buffer n (0 to 3), 16 bytes apart from `VGT_STRMOUT_BUFFER_SIZE_0` (0x28AD0): `BUFFER_SIZE_n` = (buffer offset
   + size) / 4 (in words, counted from the start of the buffer object); `VTX_STRIDE_n` (0x28AD4, bits 9:0) = stride in words;
   `BUFFER_OFFSET_n` (0x28ADC) is written by the packet in step 3. `VGT_STRMOUT_CONFIG` (0x28B94): `STREAMOUT_0_EN` to
   `_3_EN` (bits 0 to 3), `RAST_STREAM` (6:4), `RAST_STREAM_MASK` (11:8), `USE_RAST_STREAM_MASK` (31).
   `VGT_STRMOUT_BUFFER_CONFIG` (0x28B98): four bits per stream (stream k at bits 4k+3:4k) saying which buffers it writes. Mesa
   enables all four streams whenever stream-out or a primitives-generated query is active, and sets the buffer mask to the bound
   buffers repeated for each stream (the shader decides what goes where).
2. Shader side: `SPI_SHADER_PGM_RSRC2_VS` `SO_EN` (bit 12) and `SO_BASE0_EN` to `SO_BASE3_EN` (bits 8 to 11, one per buffer
   with a non-zero stride). The hardware then loads, after the user SGPRs, a stream-out configuration SGPR (bits 22:16 = number
   of vertices this wave may write; bits 25:24 = stream index, used by a GS copy shader), a write-index SGPR (first vertex
   index of this wave in the buffers) and one offset SGPR per enabled buffer (buffer offset in words). Thread t of the wave, if
   t < that vertex count, writes its outputs at byte (write index + t) * stride + offset * 4 of each buffer, through a buffer
   descriptor the driver passes in user data. The descriptor's size covers the whole buffer from its start.
3. Begin (each time stream-out is resumed): flush the VGT stream-out state: write 0 to `CP_STRMOUT_CNTL` (GFX6 0x84FC with
   `SET_CONFIG_REG`, GFX7 0x300FC with `SET_UCONFIG_REG`); `EVENT_WRITE` `SO_VGTSTREAMOUT_FLUSH` (event 31); `WAIT_REG_MEM`
   until bit 0 (`OFFSET_UPDATE_DONE`) of `CP_STRMOUT_CNTL` equals 1, polling interval 4. Then for each buffer write
   `BUFFER_SIZE_n` and `VTX_STRIDE_n` and emit `STRMOUT_BUFFER_UPDATE` (opcode 0x34, 5 body words): control word = bit 0
   store-filled-size, bits 2:1 offset source (0 from the packet, 1 from the VGT's filled size, 2 from memory, 3 none), bit 7
   data type (1 = offsets in bytes), bits 9:8 buffer select; then two destination words, two source words. To start from the
   beginning: source = packet, source word 1 = buffer offset / 4. To append after a pause: source = memory, source words =
   address of the saved filled size.
4. End (pause or unbind): the same flush as step 3, then per buffer `STRMOUT_BUFFER_UPDATE` with store-filled-size set, offset
   source none, data type 1 and the destination words = address of a 4-byte slot; the CP writes the buffer's filled size (in
   bytes) there. Then `BUFFER_SIZE_n` = 0, so that a primitives-written query does not count while no buffer is bound.
5. Draw from stream-out (`DrawTransformFeedback`): `VGT_STRMOUT_DRAW_OPAQUE_VERTEX_STRIDE` (0x28B30) = stride in bytes; copy the
   saved filled size into `VGT_STRMOUT_DRAW_OPAQUE_BUFFER_FILLED_SIZE` (0x28B2C) with `COPY_DATA` (memory to register);
   `VGT_STRMOUT_DRAW_OPAQUE_OFFSET` (0x28B28) = 0; `DRAW_INDEX_AUTO` with the draw initiator's `USE_OPAQUE` bit (bit 6).
6. Before stream-out writes, finish all readers of the buffers (pixel, compute and PFP-to-ME synchronisation, section 10.4).

### 11.9 Queries

All query results are written by the GPU into a buffer the driver allocates, as begin/end pairs that the driver subtracts. The
64-bit values carry a "valid" flag in bit 63 on the counters written by the render backends and the VGT; a pair is used only
when both values have it set. Sequences from radeonsi `si_query.c`:

- Occlusion (samples passed, and the any-samples-passed predicates). Enable counting with `DB_COUNT_CONTROL` (0x28004): GFX6
  `PERFECT_ZPASS_COUNTS` (bit 1, for exact counts) and `SAMPLE_RATE` (6:4) = log2(samples), with `ZPASS_INCREMENT_DISABLE`
  (bit 0) clear; GFX7 additionally `ZPASS_ENABLE` (11:8) = 1, `SLICE_EVEN_ENABLE` (27:24) = 1, `SLICE_ODD_ENABLE` (31:28) = 1.
  To stop counting: GFX6 `ZPASS_INCREMENT_DISABLE` = 1, GFX7 the whole register 0. Begin: `EVENT_WRITE` (2 body words of
  address) with event `ZPASS_DONE` (21), event index 1, address = slot. Every render backend writes its 64-bit count at
  slot + 16 * RB index; the end event uses slot + 8, so each RB has begin at +0 and end at +8 of its 16 bytes. The slot is
  16 * (maximum RB count) bytes plus 16 for a fence. Before use, the driver fills the high words of the entries of RBs that are
  disabled on this chip with 0x80000000 (valid, zero), because those never write. Result = sum over RBs of end - begin.
- Pipeline statistics: `EVENT_WRITE` `SAMPLE_PIPELINESTAT` (30), index 2, address = slot (begin) and slot + 88 (end). Eleven
  64-bit counters in this order: PS invocations, clipper primitives out, clipper invocations, VS invocations, GS invocations,
  GS primitives, input-assembler primitives, input-assembler vertices, HS invocations, DS invocations, CS invocations. These
  have no valid bit. Counting is switched on and off with the events `PIPELINESTAT_START` (25) and `PIPELINESTAT_STOP` (26),
  which radeonsi emits while any pipeline-statistics or stream-out query is active and around internal blits.
- Stream-out statistics (primitives generated, primitives written, overflow): `EVENT_WRITE` with event
  `SAMPLE_STREAMOUTSTATS` (32), `_STATS1` (1), `_STATS2` (2) or `_STATS3` (3) for streams 0 to 3, index 3; begin at slot,
  end at slot + 16. Each sample is two 64-bit values: primitives needed (generated) at +0 and primitives written at +8. Overflow
  = written differs from needed. Stream-out must be enabled in `VGT_STRMOUT_CONFIG` for the generated count to advance (11.8).
- Timestamps and elapsed time: `EVENT_WRITE_EOP` (GFX6) or `RELEASE_MEM` (GFX7) with event `BOTTOM_OF_PIPE_TS` (40), data
  select = 64-bit GPU clock, interrupt none (section 10.4).
- Predicated rendering: `SET_PREDICATION` (0x20, 2 body words): address low (16-byte aligned), then bits 7:0 address bits
  39:32, bit 8 draw when visible (1) or when not visible (0), bit 12 hint (0 wait for the final result, 1 draw if it is not
  yet written), bits 18:16 operation (0 clear, 1 occlusion result, 2 primitive count, 3 64-bit boolean), bit 31 continue (combine
  with the previous predicate, for results spread over several buffers). Values from Mesa 19.3 `sid.h`.

### 11.10 Depth and colour compression

HTILE (9.10) holds, per 8 x 8 depth tile, hierarchical depth (HiZ) and stencil (HiS) summaries and the compression state; CMASK
holds per-tile fast-clear state of a colour buffer; FMASK the per-pixel sample-to-fragment mapping. Sequences from radeonsi
(Mesa 19.3 `si_clear.c`, `si_texture.c`, `si_state.c`; current `gfx/si_blit.c`):

- Enabling HTILE: `DB_Z_INFO.TILE_SURFACE_ENABLE` = 1 and `ALLOW_EXPCLEAR` = 1; for a depth-only surface
  `DB_STENCIL_INFO.TILE_STENCIL_DISABLE` = 1 (all of HTILE used for depth); with stencil, `DB_STENCIL_INFO.ALLOW_EXPCLEAR` only
  for single-sample surfaces (Mesa saw corruption on Cape Verde and Bonaire with multisampled fast stencil clears);
  `DB_HTILE_DATA_BASE` = HTILE address >> 8; `DB_HTILE_SURFACE` (0x28ABC) = `FULL_CACHE` (bit 1). `DB_Z_INFO.ZRANGE_PRECISION`
  = 1 unless the last depth clear value was 0. `DB_RENDER_OVERRIDE2` (0x28010): `DECOMPRESS_Z_ON_FLUSH` (bit 8) with 4 or more
  samples. TC-compatible HTILE (readable by the texture unit) is a GFX8 feature; on these chips a depth surface must be
  decompressed before it is sampled.
- Initial contents: HTILE is cleared to 0 when the surface is created; CMASK of a multisampled surface with FMASK to 0xCCCCCCCC.
- Fast depth/stencil clear: only when the whole surface (all layers of the level) is cleared. Set `DB_DEPTH_CLEAR` (0x2802C,
  float) and `DB_STENCIL_CLEAR` (0x28028, bits 7:0) to the new values; when the value differs from the previous fast clear,
  set `DISABLE_ZMASK_EXPCLEAR_OPTIMIZATION` (bit 5) / `DISABLE_SMEM_EXPCLEAR_OPTIMIZATION` (bit 6) of `DB_RENDER_OVERRIDE2`
  for this clear. Set `DB_RENDER_CONTROL` (0x28000) `DEPTH_CLEAR_ENABLE` (bit 0) / `STENCIL_CLEAR_ENABLE` (bit 1), draw a
  full-surface rectangle with depth/stencil writes enabled, then clear those bits again. Only HTILE is written.
- Depth decompression (in place, before sampling or CPU access): `DB_RENDER_CONTROL` `DEPTH_COMPRESS_DISABLE` (bit 6) and/or
  `STENCIL_COMPRESS_DISABLE` (bit 5); draw a full-surface rectangle per level and layer with a depth-stencil state that tests and
  writes nothing; clear the bits. Depth copy to a colour surface instead: `DEPTH_COPY` (bit 2), `STENCIL_COPY` (bit 3),
  `COPY_CENTROID` (bit 7) = 1, `COPY_SAMPLE` (11:8) = sample index, with the colour target bound, one draw per sample.
- Colour fast clear: needs a tiled surface and the whole of mip level 0 (`FAST_CLEAR` is masked off for other levels). Mesa
  19.3 allowed CMASK and HTILE on 1D-tiled surfaces only with the amdgpu kernel driver (`htile_cmask_support_1d_tiling`, set
  in the amdgpu query path, not by the radeon winsys). Write the clear colour into `CB_COLORn_CLEAR_WORD0/1` (in the surface
  format), clear CMASK of the level to 0 with a buffer fill, and set `CB_COLORn_INFO.FAST_CLEAR`. Mesa skips it for single-sample surfaces whose width times height is at most 512 * 512 pixels, where
  the elimination pass costs more than it saves. After a fast clear the surface must be "eliminated" before anything but the
  colour block reads it.
- Fast-clear elimination: `CB_COLOR_CONTROL.MODE` (0x28808, bits 6:4; values 0 disable, 1 normal, 2 eliminate fast clear,
  3 resolve, 4 decompress, 5 FMASK decompress) = 2, blend disabled, colour write mask
  0xF on target 0, bind the surface as target 0 and draw a full-surface rectangle per level and layer. The CB writes the clear
  colour into every tile that CMASK marks cleared.
- FMASK decompression (multisampled colour, before sampling): the same with `MODE` = `CB_FMASK_DECOMPRESS`; it also eliminates
  fast clears. Flush and invalidate the CB caches (`FLUSH_AND_INV_CB_META`, event 46) before and immediately after each FMASK
  decompress draw: on GFX6 to GFX8 the CB's FMASK cache can write corrupt data if its lines are flushed after their context has
  been retired.
- Before the texture unit reads a depth or colour surface written by the DB or CB, flush and invalidate the DB/CB caches and
  their metadata (`FLUSH_AND_INV_DB_META` 44, `FLUSH_AND_INV_CB_META` 46, then the cache-flush events of section 10.4).

## 12. Display

The display engine is DCE 6.0 / 6.4 on GFX6 and DCE 8.x on GFX7 (table in section 1); Hainan has none. Mode setting is done almost
entirely through AtomBIOS command tables ([AtomBios.md](AtomBios.md)); the register-level engine (CRTC timing, scalers, colour
pipeline, DIG encoders, DisplayPort link training, hot-plug pads, audio endpoints, display PLLs) is described in
[DisplayCore.md](DisplayCore.md). Only what the GPU driver proper touches is listed here.

- CRTC register blocks: the six blocks are at the offsets `CRTC0..5_REGISTER_OFFSET` of the Registers companion (0x0, 0xC00,
  0x9800, 0xA400, 0xB000, 0xBC00 relative to the first block at 0x6DF8 + ...; use the table, not this summary).
- Memory-controller stop for reprogramming the address map (section 7.4) must blank the CRTCs first.
- The tiling configuration is mirrored into `DMIF_ADDR_CONFIG` and `DMIF_ADDR_CALC` (section 7.6); scan-out surfaces must use a
  display micro-tile mode, and the primary surface register `GRPH_CONTROL` repeats the bank width, bank height, macro-tile aspect,
  bank count, tile split and array mode of the surface (fields `SI_GRPH_*` / `CIK_GRPH_*` in the Registers companion), plus on
  GFX7 the pipe configuration. These must match the tile-mode entry the surface was allocated with.
- Display interrupts (vertical blank, vertical line, page flip, hot plug, DisplayPort short pulse) arrive through the IH ring
  (section 14) with their own status and acknowledge registers per CRTC and per HPD pad.
- Display watermarks and the line-buffer split: 12.1. Audio endpoints: 12.2.
- The amdgpu driver can use either its legacy DCE code (`dce_v6_0.c`, `dce_v8_0.c`) or the common display core.

### 12.1 Line buffer, DMIF and latency watermarks

Run for every CRTC after each mode set and whenever the set of active CRTCs or the power state changes. The bandwidth and latency
formulas are those of Evergreen ([EvergreenNorthernIslands.md](EvergreenNorthernIslands.md) section 12.5: DRAM bandwidth with
efficiency 0.7, display share 0.3, data-return bandwidth 32 * sclk * 0.8, the latency sum, source lines per destination line,
latency hiding, line time). Inputs: pixel clock, horizontal total and active width, scaling, interlace, 4 bytes per pixel, the
number of active CRTCs ("heads"), the memory channel count of 9.7 (`MC_SHARED_CHMAP.NOOFCHAN` with the SI/CI decoding: codes
0 to 8 = 1, 2, 4, 8, 3, 6, 10, 12, 16 channels), and the clocks: watermark A uses the highest DPM state's engine and memory clock,
watermark B the lowest (the DPM clocks are in 10 kHz units and are multiplied by 10 to kHz; without DPM both use the current
clocks). Differences of these chips (radeon `si.c` `dce6_*`, `cik.c` `dce8_*`; amdgpu `dce_v6_0.c`, `dce_v8_0.c` are the same):

| Item | DCE 6 (GFX6) | DCE 8 (GFX7) |
|---|---|---|
| DMIF request bandwidth (MHz) | min(16 * dispclk, 32 * sclk) * 0.8 | 32 * dispclk * 0.8 |
| Line-buffer fill bandwidth | min(available / heads, 12288 * dispclk / (2000 + 512), dispclk * bytes per pixel / 1000) | same |
| Line-buffer register | `DC_LB_MEMORY_SPLIT` (0x6B0C + CRTC offset), `DC_LB_MEMORY_CONFIG` bits 21:20 | `LB_MEMORY_CTRL` (0x6B04 + CRTC offset): `LB_MEMORY_SIZE` bits 11:0 = 0x6B0, `LB_MEMORY_CONFIG` bits 21:20 |
| Line-buffer choice | CRTCs are paired (0/1, 2/3, 4/5); config 0 (half, 4096 * 2 pixels) if the partner is active, 2 (whole, 8192 * 2) otherwise | config 1 (1920 * 2) for active width < 1920, 2 (2560 * 2) for < 2560, else 0 (4096 * 2); a disabled CRTC gets config 1 |
| DMIF buffers (`PIPEn_DMIF_BUFFER_CONTROL`, 0x0CA0 + 0x20 * n, bits 2:0; poll bit 4 in 1 µs steps) | 1 for half, 2 for whole, 0 when off | 2, or 4 for widths of 2560 and more on discrete chips (2 on APUs); 0 when off |
| Watermark select register | `DPG_PIPE_ARBITRATION_CONTROL3` (0x6CC8 + CRTC offset), `LATENCY_WATERMARK_MASK` bits 17:16 | `DPG_WATERMARK_MASK_CONTROL` (0x6CC8 + CRTC offset), `LATENCY_WATERMARK_MASK` bits 9:8 |
| Watermark value register | `DPG_PIPE_LATENCY_CONTROL` (0x6CCC + CRTC offset; amdgpu calls it `DPG_PIPE_URGENCY_CONTROL`): bits 15:0 latency watermark, bits 31:16 line time | `DPG_PIPE_LATENCY_CONTROL` (0x6CCC), same fields |
| Priority marks | `PRIORITY_A_CNT` (0x6B18) / `PRIORITY_B_CNT` (0x6B1C) + CRTC offset: mark bits 14:0, `PRIORITY_OFF` bit 16 (disabled CRTC), `PRIORITY_ALWAYS_ON` bit 20, computed as for Evergreen | not written |

Programming order for each CRTC: save the select register; select watermark A (mask value 1) and write latency watermark A
with the line time; select B (value 2) and write watermark B; restore the select register; on DCE 6 write the two priority
registers. Latencies and the line time (`htotal * 1 000 000 / pixel clock in kHz`, ns) are capped at 65535. The drivers keep the
line time and both watermarks for the SMC (display gap, section 15.4) and record ceil(line-buffer size / active width) as the
number of lines the line buffer holds ahead of the active area, for vertical-blank timing.

### 12.2 Audio endpoints (DCE 6 and DCE 8)

HDMI and DisplayPort audio is served by the Azalia controller of the GPU's audio PCI function, whose codec sees one pin widget
per audio endpoint; the general HDMI/DP audio programming (info frames, ACR, channel status) is in [DisplayCore.md](DisplayCore.md)
section 12.11. What these chips add (radeon `dce6_afmt.c`, `radeon_audio.c`; amdgpu `dce_v6_0.c`, `dce_v8_0.c`):

- Endpoints: Tahiti, Pitcairn, Cape Verde 6 (6 streams); Oland 2; Bonaire and Hawaii 7 (6 streams); Kaveri 7 (4 streams);
  Kabini and Mullins 3 (2 streams). Endpoint i has its index/data register pair at 0x5E00 + 0x18 * i:
  `AZ_F0_CODEC_ENDPOINT_INDEX` (+0) and `AZ_F0_CODEC_ENDPOINT_DATA` (+4). Access: write the endpoint register number to the
  index register (bits 7:0), then read or write the data register, under a lock. On DCE 6 a write also sets
  `AZ_ENDPOINT_REG_WRITE_EN` (bit 8) in the index register; DCE 8 does not.
- Endpoint registers:

  | Number | Name | Fields |
  |---|---|---|
  | 0x25 | `PIN_CONTROL_CHANNEL_SPEAKER` | `SPEAKER_ALLOCATION` 6:0, `HDMI_CONNECTION` bit 16, `DP_CONNECTION` bit 17 |
  | 0x28 to 0x35 | `PIN_CONTROL_AUDIO_DESCRIPTOR0` to `13` | `MAX_CHANNELS` 2:0, `SUPPORTED_FREQUENCIES` 15:8, `DESCRIPTOR_BYTE_2` 23:16, `SUPPORTED_FREQUENCIES_STEREO` 31:24 (descriptor 0 only) |
  | 0x37 | `PIN_CONTROL_RESPONSE_LIPSYNC` | `VIDEO_LIPSYNC` 7:0, `AUDIO_LIPSYNC` 15:8 (0 invalid, 255 not supported, otherwise the latency value) |
  | 0x38 | `PIN_CONTROL_RESPONSE_HBR` | |
  | 0x3A to 0x42 | `PIN_CONTROL_SINK_INFO0` to `8` | |
  | 0x54 | `PIN_CONTROL_HOT_PLUG_CONTROL` | `AUDIO_ENABLED` bit 31 |
  | 0x56 | `PIN_CONTROL_RESPONSE_CONFIGURATION_DEFAULT` | `PORT_CONNECTIVITY` 31:30 |

  Descriptor n holds the audio format: 0 LPCM, 1 AC-3, 2 MPEG-1, 3 MP3, 4 MPEG-2, 5 AAC, 6 DTS, 7 ATRAC, 8 one-bit audio
  (left 0), 9 Dolby Digital Plus, 10 DTS-HD, 11 MAT (MLP), 12 DTS (unused by the drivers), 13 WMA Pro. Frequency bits: bit 0
  32 kHz, 1 44.1, 2 48, 3 88.2, 4 96, 5 176.4, 6 192 kHz.
- Pin discovery: an endpoint is connected unless `PORT_CONNECTIVITY` reads 1. Give each digital encoder the first connected
  endpoint not yet used by another encoder.
- Routing: `AFMT_AUDIO_SRC_CONTROL` (0x713C + encoder offset) `AFMT_AUDIO_SRC_SELECT` (bits 2:0) = endpoint number.
- From the sink's EDID: lip-sync = the video and audio latency of the EDID (the interlaced pair for interlaced modes);
  speaker allocation = the EDID speaker block, or 5 (front left/right) when there is none, with `HDMI_CONNECTION` or
  `DP_CONNECTION` set; for each descriptor format, the short audio descriptor of that format with the most channels gives
  `MAX_CHANNELS` (channels - 1), `SUPPORTED_FREQUENCIES` and byte 2; descriptor 0 also gets `SUPPORTED_FREQUENCIES_STEREO`.
- Enable or disable the endpoint with `AUDIO_ENABLED`.
- Audio clock: `DCCG_AUDIO_DTO_SOURCE` (0x05AC): `DCCG_AUDIO_DTO0_SOURCE_SEL` from bit 0 = CRTC number (0 to 5), `DCCG_AUDIO_DTO_SEL` bit 4 (0 DTO0,
  1 DTO1). HDMI uses DTO0: `DCCG_AUDIO_DTO0_PHASE` (0x05B0) = 24000, `DCCG_AUDIO_DTO0_MODULE` (0x05B4) = pixel clock in kHz.
  DisplayPort uses DTO1 with phase 24000 and module = the DP reference clock: on DCE 6 at 0x05C0 / 0x05C4; on DCE 8 at 0x05B8 /
  0x05BC, and the clock is first scaled by 100 / divider, where the divider comes from `DENTIST_DISPCLK_CNTL` (0x0490)
  `DENTIST_DPREFCLK_WDIVIDER` (bits 30:24) decoded as: 8 to 63 give (d - 8) * 25 + 200, 64 to 95 give (d - 64) * 50 + 1600,
  96 to 127 give (d - 96) * 100 + 3200, anything else 0 (no scaling).

## 13. Video and other engines

### 13.1 UVD and VCE

UVD 3.1 (GFX6 except Hainan) and UVD 4.2 (GFX7) decode; VCE 1.0 (Tahiti, Pitcairn, Cape Verde) and VCE 2.0 (GFX7) encode. Firmware,
message protocol, ring and register programming are in [VideoCodecs.md](VideoCodecs.md). Specific to these chips:

- On both generations the UVD and VCE engines cannot use per-process address spaces (amdgpu states this for Tahiti, Pitcairn,
  Cape Verde, Oland and every GFX7 chip when it sizes the GART); their buffers must be mapped in the GART range, and UVD buffers must lie
  within the first 256 MiB segment relative to the firmware (see the shared document).
- The tiling configuration is mirrored into the three `UVD_UDEC_*ADDR_CONFIG` registers (section 7.6).
- UVD and VCE interrupts are IH sources 124 and 167.

### 13.2 UVD clocks on GFX6 (UPLL)

The UVD video clock (VCLK) and decode clock (DCLK) come from a dedicated PLL programmed through `CG_UPLL_FUNC_CNTL` (0x634),
`_2` (0x638), `_3` (0x63C), `_4` (0x644), `_5` (0x648) and `CG_UPLL_SPREAD_SPECTRUM` (0x650). Frequencies are in units of 10 kHz.

Divider search (inputs: wanted vclk and dclk, reference clock from AtomBIOS; constants for these chips: VCO range 125000 to
250000, feedback factor 16384, feedback mask 0x03FFFFFF, minimum post divider 0, maximum 128, even post dividers required above 5):

1. For vco from max(125000, vclk, dclk) to 250000 in steps of 100:
2. fb_div = vco * 16384 / reference (64-bit arithmetic). If fb_div exceeds the mask, stop the search.
3. For each of the two clocks compute a post divider: div = vco / target; raise it to the minimum if below; if vco / div is
   above the target, add 1; if div is above 5 and odd, add 1. If either divider exceeds 128, stop the search (higher vco values
   only make it larger).
4. score = (vclk - vco / vclk_div) + (dclk - vco / dclk_div). Keep the candidate with the lowest score; stop at score 0.
5. Fail if no candidate was found.

Fields used (all from `sid.h`): `CG_UPLL_FUNC_CNTL` `UPLL_RESET` bit 0, `UPLL_SLEEP` bit 1, `UPLL_BYPASS_EN` bit 2,
`UPLL_CTLREQ` bit 3, `UPLL_VCO_MODE` bits 10:9, `UPLL_REF_DIV` bits 21:16, `UPLL_CTLACK` bit 30, `UPLL_CTLACK2` bit 31;
`CG_UPLL_FUNC_CNTL_2` `UPLL_PDIV_A` bits 6:0, `UPLL_PDIV_B` bits 14:8, `VCLK_SRC_SEL` bits 24:20, `DCLK_SRC_SEL` bits 29:25;
`CG_UPLL_FUNC_CNTL_3` `UPLL_FB_DIV` bits 24:0; `CG_UPLL_FUNC_CNTL_4` `UPLL_SPARE_ISPARE9` bit 17; `CG_UPLL_FUNC_CNTL_5`
`RESET_ANTI_MUX` bit 9; `CG_UPLL_SPREAD_SPECTRUM` `SSEN` bit 0. Every write is a read-modify-write of the named field.

Programming sequence:

1. Select the bypass clock for both outputs: `VCLK_SRC_SEL` = 1 and `DCLK_SRC_SEL` = 1 in `CG_UPLL_FUNC_CNTL_2`.
2. Set `UPLL_BYPASS_EN` in `CG_UPLL_FUNC_CNTL`.
3. If either wanted clock is 0: stop here, leaving the PLL in bypass with both clocks on the bypass clock (the GFX6 UPLL code
   does not set `UPLL_SLEEP`).
4. Run the divider search.
5. Clear `RESET_ANTI_MUX` in `CG_UPLL_FUNC_CNTL_5`; set `UPLL_VCO_MODE`; clear `UPLL_SLEEP`; clear `UPLL_RESET`; wait 1 ms.
6. Control-request handshake: clear `UPLL_CTLREQ`; wait 10 ms; set `UPLL_CTLREQ`; poll up to 100 times, 10 ms apart, until both
   `UPLL_CTLACK` and `UPLL_CTLACK2` are set; clear `UPLL_CTLREQ`; fail on time-out.
7. Set `UPLL_RESET`.
8. Clear `SSEN` in `CG_UPLL_SPREAD_SPECTRUM` (spread spectrum off).
9. Write fb_div to `UPLL_FB_DIV` in `CG_UPLL_FUNC_CNTL_3`; clear `UPLL_REF_DIV` in `CG_UPLL_FUNC_CNTL` (reference divider 1).
10. `UPLL_SPARE_ISPARE9` in `CG_UPLL_FUNC_CNTL_4`: set when fb_div >= 307200, else clear.
11. Write the post dividers: `UPLL_PDIV_A` = vclk divider, `UPLL_PDIV_B` = dclk divider in `CG_UPLL_FUNC_CNTL_2`.
12. Wait 15 ms; clear `UPLL_RESET`; wait 15 ms; clear `UPLL_BYPASS_EN`.
13. Repeat the handshake of step 6.
14. Select the PLL outputs: `VCLK_SRC_SEL` = 2, `DCLK_SRC_SEL` = 2; wait 100 ms.

The VCE clocks of GFX6 (EVCLK and ECCLK) come from a second PLL of the same design, VCEPLL, whose registers are in the
SMC-indirect space at the addresses `CG_VCEPLL_FUNC_CNTL` 0xC0030600, `_2` 0xC0030601, `_3` 0xC0030602, `_4` 0xC0030603, `_5`
0xC0030604 and `CG_VCEPLL_SPREAD_SPECTRUM` 0xC0030606 (the values written to `SMC_IND_INDEX_0` as given in the header;
consecutive registers differ by 1, not 4). Fields: `FUNC_CNTL` reset bit 0, sleep bit 1, bypass bit 2, control request bit 3,
VCO mode bits 10:9, reference divider bits 21:16, control acknowledge bits 30 and 31; `FUNC_CNTL_2` post divider A (EVCLK) bits
6:0, post divider B (ECCLK) bits 14:8, `EVCLK_SRC_SEL` bits 24:20, `ECCLK_SRC_SEL` bits 29:25; `FUNC_CNTL_3` feedback divider
bits 24:0; `FUNC_CNTL_5` `RESET_ANTI_MUX`; `SPREAD_SPECTRUM` bit 0 enable. The divider search is the UPLL one with the same
constants (VCO 125000 to 250000, factor 16384, mask 0x03FFFFFF, post divider 0 to 128, even above 5). Sequence (radeon
`si_set_vce_clocks`):

1. `EVCLK_SRC_SEL` = 1 and `ECCLK_SRC_SEL` = 1 (bypass clock); set the bypass bit.
2. If either target is 0: set the sleep bit and stop.
3. Divider search; clear `RESET_ANTI_MUX`; set VCO mode (both bits); set then clear the sleep bit; clear reset; wait 1 ms.
4. Handshake as for the UPLL (clear request, wait 10 ms, set request, poll both acknowledge bits up to 100 times 10 ms apart,
   clear request).
5. Set reset; clear spread spectrum; write the feedback divider; clear the reference divider; write post dividers A and B.
6. Wait 15 ms; clear reset; wait 15 ms; clear bypass; handshake again.
7. `EVCLK_SRC_SEL` = 16 and `ECCLK_SRC_SEL` = 16 (PLL outputs); wait 100 ms.

Unlike the UPLL sequence, no spare bit is programmed in `FUNC_CNTL_4`.

### 13.3 UVD and VCE clocks on GFX7

There is no UPLL; the clocks are divided from the system PLL. For each of VCLK and DCLK: ask AtomBIOS for the divider of the
wanted frequency (clock-divider table, default GPU clock input), then in the SMC-space register `CG_VCLK_CNTL` (0xC05000A4) or
`CG_DCLK_CNTL` (0xC050009C) clear the direct-control enable and divider field and write the post divider; poll the matching
status register (`CG_VCLK_STATUS` 0xC05000A8, `CG_DCLK_STATUS` 0xC05000A0) for its status bit, up to 100 times 10 ms apart.
For VCE only ECLK is programmed: poll `CG_ECLK_STATUS` (0xC05000B0) for the status bit first, write the divider to
`CG_ECLK_CNTL` (0xC05000AC) the same way, poll again.

### 13.4 Copy engines

The DMA (GFX6) and SDMA (GFX7) engines are covered in sections 7.10, 9.3, 10.8 and 10.9. There is no other accelerator block.

## 14. Interrupts

### 14.1 The IH ring

All sources deliver into one ring buffer in memory; the PCI interrupt fires when the ring is non-empty and interrupts are enabled.

Set-up:

1. Disable: clear `ENABLE_INTR` (bit 0) in `IH_CNTL` (0x3E18) and the ring enable (bit 0) in `IH_RB_CNTL` (0x3E00); write
   `IH_RB_RPTR` = 0, `IH_RB_WPTR` = 0. Mask every source (14.3).
2. Start the RLC if it is not running (it is needed for interrupts to be generated).
3. `INTERRUPT_CNTL2` (0x546C) = address of a dummy page >> 8. In `INTERRUPT_CNTL` (0x5468) clear `IH_DUMMY_RD_OVERRIDE` (bit 0)
   and `IH_REQ_NONSNOOP_EN` (bit 3).
4. `IH_RB_BASE` (0x3E04) = ring address >> 8.
5. `IH_RB_CNTL` = `IH_WPTR_OVERFLOW_ENABLE` (bit 16) | `IH_WPTR_OVERFLOW_CLEAR` (bit 31) | (log2(ring bytes / 4) << 1), plus
   `IH_WPTR_WRITEBACK_ENABLE` (bit 8) when the write pointer is to be mirrored to memory; then `IH_RB_WPTR_ADDR_LO` (0x3E14) =
   mirror address & 0xFFFFFFFC and `IH_RB_WPTR_ADDR_HI` (0x3E10) = bits 39:32.
6. `IH_RB_RPTR` = 0, `IH_RB_WPTR` = 0.
7. `IH_CNTL` = `MC_WRREQ_CREDIT` 0x10 (field from bit 15) | `MC_WR_CLEAN_CNT` 0x10 (from bit 20) | `MC_VMID` 0 (from bit 25),
   that is 0x01080000, plus `RPTR_REARM` (bit 4) when MSI is used. `ENABLE_INTR` (bit 0) stays clear here; `IH_MC_SWAP`
   (bits 2:1) is 0 (no swap).
8. Enable PCI bus mastering; set `ENABLE_INTR` and the ring enable.

Each entry is 16 bytes, four little-endian words:

| Word | Bits | Field |
|---|---|---|
| 0 | 7:0 | source ID |
| 1 | 27:0 | source data |
| 2 | 7:0 | ring ID (which CP ring, MEC pipe or queue raised it) |
| 2 | 15:8 | VMID (amdgpu) |
| 2 | 31:16 | PASID (GFX7, amdgpu) |
| 3 | | unused |

Handling:

1. Read the write pointer from the memory mirror, or from `IH_RB_WPTR` (0x3E0C).
2. If bit 0 (`RB_OVERFLOW`) is set, entries were lost: continue from write pointer + 16 (the oldest entry not overwritten),
   masked to the ring size, and set `IH_WPTR_OVERFLOW_CLEAR` in `IH_RB_CNTL`. Clear bit 0 from the pointer value.
3. Process entries from the read pointer to the write pointer, 16 bytes at a time.
4. Write the new read pointer to `IH_RB_RPTR` (0x3E08).
5. Read the write pointer again; if it moved, repeat. Only one CPU may process the ring at a time.

### 14.2 Sources

| Source ID | Source data | Meaning | Handling |
|---|---|---|---|
| 1 to 6 | 0 vertical blank, 1 vertical line | CRTC 1 to 6 | acknowledge in the CRTC's status register ([DisplayCore.md](DisplayCore.md)) |
| 8, 10, 12, 14, 16, 18 | | page flip done, CRTC 1 to 6 | acknowledge in the CRTC's `GRPH_INT_STATUS` |
| 42 | 0 to 5 hot plug pad 1 to 6; 6 to 11 DisplayPort short pulse (RX) pad 1 to 6 | HPD | acknowledge in `DC_HPDn_INT_CONTROL` |
| 96 | | SRBM read error (access to a missing register) | write 1 to `SRBM_INT_ACK` |
| 124 | | UVD | [VideoCodecs.md](VideoCodecs.md) |
| 146, 147 | | VM protection fault | section 9.5 |
| 167 | 0, 1 | VCE (GFX7) | [VideoCodecs.md](VideoCodecs.md) |
| 176, 177, 178 | | GFX6: CP ring 0, 1, 2 interrupt (`CP_INT`). GFX7: 176 and 177 are the graphics ring and graphics IB `CP_INT`; both mean the graphics ring | fence processing of that ring (radeon) |
| 181 | ring ID selects the ring | CP end of pipe (fence) | GFX6: ring ID 0, 1, 2 = ring. GFX7: engine = (ring ID & 0x60) >> 5 (0 graphics, 1 and 2 MEC), pipe = (ring ID & 0x18) >> 3, queue = ring ID & 0x7 |
| 184 | | Privileged register access from a user IB (GFX7 in both drivers, GFX6 in amdgpu); engine = (ring ID & 0x60) >> 5 on GFX7 | report, reset the offending context |
| 185 | | Privileged instruction (same generations as 184) | same |
| 224 | | GFX6: DMA engine 0 trap. GFX7: SDMA trap, engine = ring ID & 3, queue = (ring ID & 0xC) >> 2 | fence processing |
| 244 | | GFX6: DMA engine 1 trap | fence processing |
| 230 | | thermal, low to high | power management |
| 231 | | thermal, high to low | power management |
| 233 | | GUI idle | wake waiters |
| 241 | | GFX7: SDMA privileged or illegal instruction (both drivers handle 241 and 247 identically); engine = ring ID & 3, queue = (ring ID & 0xC) >> 2 | report, reset |
| 247 | | GFX7: SDMA privileged instruction, decoded as 241 | report, reset |

### 14.3 Enables

- CP rings, GFX6: `CP_INT_CNTL_RING0` (0xC1A8), `_RING1` (0xC1AC), `_RING2` (0xC1B0): `TIME_STAMP_INT_ENABLE` (bit 26) enables the
  fence interrupt of that ring; `CNTX_BUSY_INT_ENABLE` (bit 19) and `CNTX_EMPTY_INT_ENABLE` (bit 20) on ring 0 feed the RLC and
  are kept set while the RLC runs.
- CP, GFX7: `CP_INT_CNTL_RING0`: `TIME_STAMP_INT_ENABLE` (26), `PRIV_REG_INT_ENABLE` (23), `PRIV_INSTR_INT_ENABLE` (22),
  context busy/empty (19, 20). Compute: `CP_ME1_PIPE0_INT_CNTL` (0xC214) to `CP_ME2_PIPE3_INT_CNTL` (0xC230), one register per
  MEC pipe, `TIME_STAMP_INT_ENABLE` (26).
- DMA, GFX6: `TRAP_ENABLE` (bit 0) in `DMA_CNTL` of each engine. SDMA, GFX7: `TRAP_ENABLE` (bit 0) in `SDMA0_CNTL` of each engine.
- `GRBM_INT_CNTL` (0x8060) is written 0.
- Display: per CRTC `INT_MASK` (vertical blank bit 0, vertical line bit 4), per CRTC `GRPH_INT_CONTROL` (page flip), per pad
  `DC_HPDn_INT_CONTROL` (`DC_HPDx_INT_EN` bit 16, RX interrupt enable bit 24, polarity bit 8, acknowledge bit 0).
- Thermal: GFX6 `CG_THERMAL_INT` (0x708): `THERM_INT_MASK_HIGH` (bit 24) and `THERM_INT_MASK_LOW` (bit 25) mask the two
  directions (1 = masked); thresholds `DIG_THERM_INTH` / `DIG_THERM_INTL` in the same register. GFX7 discrete: the same register in
  the SMC space (0xC030000C). APUs: `CG_THERMAL_INT_CTRL` in the SMC space.
- GUI idle: GFX6 bit 19 of `CP_INT_CNTL_RING0`... the driver toggles the context busy/empty bits instead (see first item).

Disabling all sources before set-up and at teardown: write the CP interrupt registers with only the context busy/empty bits
kept, clear the DMA/SDMA trap enables, `GRBM_INT_CNTL` = 0, `SRBM_INT_CNTL` = 0, clear the CRTC masks and page-flip enables, and
keep only the polarity bit of each `DC_HPDn_INT_CONTROL`.

## 15. Power, clocks, thermal, reset

### 15.1 Clock gating

Feature flags per chip decide what is enabled. In current Linux, coarse-grain clock gating of the graphics block (CGCG) is
disabled on every chip of both generations; medium-grain gating (MGCG) and the memory light-sleep modes are enabled.

Graphics MGCG, GFX6. Enable:

1. `CGTS_SM_CTRL_REG` (0x9150) = 0x96940200.
2. With CP light sleep: set `CP_MEM_LS_EN` (bit 0) in `CP_MEM_SLP_CNTL` (0xC1E4).
3. `RLC_CGTT_MGCG_OVERRIDE` (0xC400): clear the low 6 bits (value & 0xFFFFFFC0).
4. Halt the RLC (clear `RLC_CNTL`, wait for the SERDES masters, remembering the old value); `RLC_SERDES_WR_MASTER_MASK_0` and
   `_1` (0xC454, 0xC458) = 0xFFFFFFFF; `RLC_SERDES_WR_CTRL` (0xC45C) = 0x00D000FF; restore `RLC_CNTL`.

Disable: `RLC_CGTT_MGCG_OVERRIDE` OR 3; clear `CP_MEM_LS_EN`; `CGTS_SM_CTRL_REG` OR `LS_OVERRIDE` | `OVERRIDE`; SERDES sequence
with 0x00E000FF.

Graphics CGCG, GFX6 (when enabled): `RLC_GCPM_GENERAL_3` (0xC478) = 0x00000080; halt the RLC; SERDES masks all ones;
`RLC_SERDES_WR_CTRL` = 0x00B000FF; wait for SERDES idle; restore the RLC; `RLC_SERDES_WR_CTRL` = 0x007000FF; set `CGCG_EN` and
`CGLS_EN` in `RLC_CGCG_CGLS_CTRL` (0xC404). Disable: read `CB_CGTT_SCLK_CTRL` four times (a delay), clear the two bits.

GFX7 uses the same structure with these differences: the SERDES command is written to `RLC_SERDES_WR_CTRL` (0xC47C) after
`RLC_SERDES_WR_CU_MASTER_MASK` and `RLC_SERDES_WR_NONCU_MASTER_MASK` = 0xFFFFFFFF with all instances selected, and is composed
from fields (`BPM_ADDR_MASK`, `CGCG_OVERRIDE_0`, `CGLS_ENABLE`, `MGCG_OVERRIDE_0` / `_1`, `BPM_ADDR` 0xFF) rather than a constant;
`CGTS_SM_CTRL_REG` is at 0x3C000 and is programmed with `SM_MODE` 2, `SM_MODE_ENABLE`, `ON_MONITOR_ADD` 0x96 and
`ON_MONITOR_ADD_EN` when CGTS is used; entering or leaving clock gating on GFX7 with amdgpu is bracketed by the RLC safe-mode
handshake: write `RLC_GPR_REG2` (0xC4E8) = request bit | message (1 enter, 0 exit), wait until `RLC_GPM_STAT` (0xC400) shows the
graphics power and clock status bits set (for enter), then wait until the request bit in `RLC_GPR_REG2` reads 0.

Other blocks (both generations; a set bit enables, clear disables, written only when the value changes):

- MC: light sleep bit `MC_LS_ENABLE` (bit 19) and clock-gate bit `MC_CG_ENABLE` (bit 18) in each of these nine registers
  (same offsets on GFX6 and GFX7): `MC_HUB_MISC_HUB_CG` 0x20B8, `MC_HUB_MISC_SIP_CG` 0x20C0, `MC_HUB_MISC_VM_CG` 0x20BC,
  `MC_XPB_CLK_GAT` 0x2478, `ATC_MISC_CG` 0x3350, `MC_CITF_MISC_WR_CG` 0x264C, `MC_CITF_MISC_RD_CG` 0x2648,
  `MC_CITF_MISC_VM_CG` 0x2650, `VM_L2_CG` 0x15C0.
- DMA, GFX6: enable = clear `MEM_POWER_OVERRIDE` in `DMA_POWER_CNTL` and write `DMA_CLK_CTRL` = 0x00000100 per engine; disable =
  set the override and write 0xFF000000. SDMA, GFX7: enable writes `SDMA0_CLK_CTRL` = 0x00000100; disable reads the register
  and ORs in 0xFF000000 (both drivers), so the low bits are kept. Light sleep: bit 8 (0x100) of `SDMA0_POWER_CNTL`.
- BIF: `PCIE_CNTL2` `SLV_MEM_LS_EN` (16), `MST_MEM_LS_EN` (18), `REPLAY_MEM_LS_EN` (19) and `SLV_MEM_AGGRESSIVE_LS_EN` (17).
- HDP: `HDP_HOST_PATH_CNTL` (0x2C00) clock-gating disable bit (bit 23) and `HDP_MEM_POWER_LS` (0x2F50) light-sleep enable (bit 0).
- UVD, radeon: GFX6 enable ORs 0x3FFF into `UVD_CGC_MEM_CTRL` (UVD context space), sets `DCM` in `UVD_CGC_CTRL` and writes 0 to
  the SMC-space `CG_CGTT_LOCAL_0` / `_1` (0xFFFFFFFF on disable); GFX7 writes `UVD_CGC_MEM_CTRL` = 0xFFF (a plain write) with
  the same `DCM` and `CG_CGTT_LOCAL` writes.
- UVD, amdgpu: `uvd_v3_1` (GFX6) ORs 0x3FFF into `UVD_CGC_MEM_CTRL` and sets the dynamic clock mode once at engine start and
  never writes `CG_CGTT_LOCAL_*`; `uvd_v4_2` (GFX7) ORs 0xFFF at engine start. Its dynamic clock mode set-up writes
  `UVD_CGC_CTRL` with `CLK_GATE_DLY_TIMER` = 1, `CLK_OFF_DELAY` = 4 and clears the software-gating bits (mask 0x7FFFF800),
  and sets the ramp bits and `GATER_DIV_ID` = 7 in `UVD_CGC_CTRL2`. Both amdgpu UVD blocks have an empty clock-gating callback:
  gating state changes are not applied to UVD at run time.
- VCE 2.0 (GFX7): the same in both drivers, except that amdgpu's dynamic mode also writes `VCE_UENC_REG_CLOCK_GATING` = 0 at
  the end. Initial set-up: `VCE_CLOCK_GATING_A` low 12 bits = 0x040 (delay 4 in bits 7:4) and OR 0x40000;
  `VCE_UENC_CLOCK_GATING` low 12 bits = 0x040; `VCE_CLOCK_GATING_B` OR 0x10 and clear 0x100000. Ungate first writes
  `VCE_CGTT_CLK_OVERRIDE` = 7.
  Software mode, gate: `VCE_CLOCK_GATING_B` OR 0xE70000; `VCE_UENC_CLOCK_GATING` OR 0xFF000000; `VCE_UENC_REG_CLOCK_GATING`
  clear 0x3FC; `VCE_CGTT_CLK_OVERRIDE` = 0. Software mode, ungate: `VCE_CLOCK_GATING_B` OR 0xE7 and clear 0xE70000;
  `VCE_UENC_CLOCK_GATING` OR 0x1FE000 and clear 0xFF000000; `VCE_UENC_REG_CLOCK_GATING` OR 0x3FC.
  Dynamic mode: `VCE_CLOCK_GATING_B` clear 0x00060006, then gate OR 0xE10000 / ungate OR 0xE1 and clear 0xE10000;
  `VCE_UENC_CLOCK_GATING` clear 0x1FE000 and 0xFF000000; `VCE_UENC_REG_CLOCK_GATING` clear 0x3FC (amdgpu then writes 0);
  on gate `VCE_CGTT_CLK_OVERRIDE` = 0.

The clock-gating init tables (`*_mgcg_cgcg_init`) in the GoldenRegisters companion establish the per-block defaults at start-up.

radeon and amdgpu compared, block by block (radeon `si.c`, `cik.c`; amdgpu `gfx_v6_0.c`, `gfx_v7_0.c`, `gmc_v6_0.c`,
`gmc_v7_0.c`, `si_dma.c`, `cik_sdma.c`, `uvd_v3_1.c`, `uvd_v4_2.c`, `vce_v2_0.c`, `si.c`, `cik.c`): the graphics MGCG and
CGCG sequences, the MC, BIF, HDP and DMA/SDMA sequences are register for register the same, including the order (GFX7: the GUI
idle interrupt off, MGCG then CGCG to gate and the reverse to ungate, the GUI idle interrupt on). The GFX7 MGCG enable ORs bit
0 into `RLC_CGTT_MGCG_OVERRIDE` and clears bit 1, sends the SERDES command with `BPM_ADDR` and `MGCG_OVERRIDE_0`; the disable
sends `MGCG_OVERRIDE_1` and also clears `RLC_MEM_LS_EN` in `RLC_MEM_SLP_CNTL`. In amdgpu the MC, BIF and HDP gating is done by
the GMC block (not on APUs for MC); the common `si`/`cik` blocks' clock-gating callbacks do nothing. The only differences are the
UVD and VCE points above and the feature flags of 15.2.

### 15.2 Power gating

- GFX6: only Cape Verde has power gating code, and Linux enables none of the graphics gating there (radeon enables only the DMA
  flag in its feature set, and that path is also guarded). The sequences: DMA power gating writes `DMA_PGFSM_WRITE` = 0x00002000,
  `DMA_PGFSM_CONFIG` = 0x100010FF, then `DMA_PGFSM_WRITE` = 0 five times, per engine, and sets or clears the enable in `DMA_PG`.
  Graphics power gating writes `RLC_TTOP_D` (0xC414) with 0x10 in each of its four delay fields, sets `GFX_PG_ENABLE` (and the
  source bit) in `RLC_PG_CNTL` (0xC35C), sets `AUTO_PG_EN` in `RLC_AUTO_PG_CTRL` (0xC434) with a `GRBM_REG_SGIT` idle threshold
  of 0x700.
- GFX7: Kaveri, Kabini and Mullins have graphics power gating through the RLC (the sequences of 15.3) and UVD/VCE power gating
  through the SMU (messages UVD/VCE power on and off). Discrete GFX7 chips have none.

Feature flags set by Linux at commit 21eda3ea (radeon `radeon_asic.c`, amdgpu `si.c`/`cik.c`). Power gating:

| Chip | radeon | amdgpu |
|---|---|---|
| Cape Verde | SDMA (DMA engine gating) | none |
| other GFX6 | none | none |
| Kaveri | none (graphics, UVD, VCE, CP, GDS, RLC-SMU handshake, ACP, SAMU all commented out) | UVD, VCE |
| Kabini, Mullins | none (likewise commented out) | UVD |
| Bonaire, Hawaii | none | none |

In amdgpu the graphics gating flags (`GFX_PG`, `GFX_SMG`, `GFX_DMG`) and `CP`, `GDS`, `RLC_SMU_HS`, `ACP`, `SAMU` are commented out
for every GFX7 APU, so no current kernel enables RLC graphics power gating on these chips.

Clock gating (both drivers enable MGCG and light sleep, never CGCG, which is commented out everywhere):

| Chip | Flags |
|---|---|
| Tahiti | MGCG, MGLS, CGLS, CGTS, CP_LS, MC_MGCG, SDMA_MGCG, BIF_LS, VCE_MGCG, UVD_MGCG, HDP_LS, HDP_MGCG |
| Pitcairn | as Tahiti plus RLC_LS and MC_LS |
| Cape Verde | radeon: as Pitcairn. amdgpu: as Tahiti plus MC_LS, CGTS_LS and SDMA_LS (no RLC_LS) |
| Oland | as Pitcairn without VCE_MGCG |
| Hainan | as Pitcairn without VCE_MGCG and UVD_MGCG |
| Bonaire, Hawaii | MGCG, MGLS, CGLS, CGTS, CGTS_LS (Bonaire only), CP_LS, MC_LS, MC_MGCG, SDMA_MGCG, SDMA_LS, BIF_LS, VCE_MGCG, UVD_MGCG, HDP_LS, HDP_MGCG |
| Kaveri, Kabini, Mullins | as Bonaire without MC_LS and MC_MGCG |

### 15.3 RLC buffers for power gating and clear state

The RLC needs three memory areas when any graphics power gating or the clear-state replay is used:

- **Save/restore list**: the chip's `*_rlc_save_restore_register_list` (GoldenRegisters companion), copied into a buffer. GFX6
  (Cape Verde): buffer address >> 8 written to `RLC_SAVE_AND_RESTORE_BASE` (0xC310). GFX7 (APUs): the list is written into RLC
  scratch RAM instead: `RLC_GPM_SCRATCH_ADDR` = 0x90, then each word to `RLC_GPM_SCRATCH_DATA`; the buffer address >> 8 goes to
  `RLC_SAVE_AND_RESTORE_BASE` (0xC374).
- **Clear-state buffer** of section 7.12. GFX6: a small descriptor block precedes it and its address >> 8 goes to
  `RLC_CLEAR_STATE_RESTORE_BASE` (0xC320). GFX7: write `RLC_GPM_SCRATCH_ADDR` = 0x3D, then three data words: buffer address high,
  address low, size in bytes.
- **CP table** (GFX7): the jump tables of the CE, PFP, ME and MEC microcode (and MEC2 on Kaveri), concatenated in that order,
  each `jt_size` words taken from `jt_offset` of its image (legacy images: 96 words at word offset 2048, or 4096 for MEC);
  buffer address >> 8 written to `RLC_CP_TABLE_RESTORE` (0xC378). The RLC uses it to restore CP state after gating.

Additional GFX7 set-up for gating: `CP_RB_WPTR_POLL_CNTL` idle poll count field = 0x60; `RLC_PG_DELAY` (0xC434) = 0x10101010;
`RLC_PG_DELAY_2` (0xC37C) low byte = 3; always-on CU mask: for each SE and SH, the first two active CUs, placed at bit
SE * 16 + SH * 8 of `RLC_PG_AO_CU_MASK`; `RLC_MAX_PG_CU` = number of active CUs.

### 15.4 Dynamic power management

Performance states (engine clock, memory clock, voltages, PCIe speed, fan, thermal limits) are run by the SMC on discrete cards
and by the SMU on APUs. The driver's job is to translate the BIOS PowerPlay tables into the SMC tables of
[SouthernSeaIslands.Smc.md](SouthernSeaIslands.Smc.md), upload them, and send messages. Start-up order on GFX6 (radeon
`si_dpm.c`): enable voltage control; read the MVDD configuration; build voltage tables; build the MC register table; enable
spread spectrum and thermal protection; program the timing parameters (BSP, GIT, TP, TPP, SSTP), display gap and the voltage
change control; upload the firmware (section 8.4) and read its header; switch the memory arbiter set from F0 to F1; build and
upload the state table, SPLL table, arbiter index, MC register table, CAC and DTE tables and TDP limits; program response times
and deep-sleep registers; start the SMC; notify the display configuration; enable engine clock control; start DPM; enable the
thermal throttle source and the thermal controller with its temperature range. GFX7 discrete follows the same outline with the
SMU7 tables. How each per-level field is computed from the BIOS tables (engine and memory PLL words with spread spectrum, the
strobe/DLL/EDC/stutter flags, voltage lookup, aT and BSP, arbiter timings, the SPLL table, ULV, the CI default DPM and PCIe
tables and table header, the Kaveri/Kabini graphics levels and DFS bypass) is in
[SouthernSeaIslands.Dpm.md](SouthernSeaIslands.Dpm.md). The same companion also describes:

- GFX6 (its section 4): PowerTune, meaning the CAC register lists, the leakage lookup table, DTE, TDP limits, per-level power
  containment, SQ ramping and the enable order. It also covers the leakage-voltage patching of the dependency tables, the MC
  register table that memory-clock switching needs, and the fan table and thermal controller.
- GFX7 discrete (its section 5): PmFuses and BAPM, containment, CAC and DIDT, leakage voltages, the MC register table, the ACPI,
  ULV and boot levels, the UVD/VCE/ACP/SAMU levels with `DPM_TABLE_475`, and the fan.
- Kaveri, Kabini and Mullins (its section 6): the remaining SMU fields, the multimedia tables and power gating, the valid level
  range, deep sleep, the NB P-states and the enable order.

Its section 7 lists places where the Linux code does not do what it evidently intends. The per-chip PowerTune constants are in
[SouthernSeaIslands.PowerTune.md](SouthernSeaIslands.PowerTune.md). Without DPM the card runs at the clocks and voltages the BIOS
set at boot.

### 15.5 Temperature

- GFX6: `CG_MULT_THERMAL_STATUS` (0x714), field `CTF_TEMP` (bits 17:9): if bit 9 of the field is set the reading is clamped to
  255 degrees C, otherwise the low 9 bits are degrees C.
- GFX7 discrete: the same register and decoding in the SMC space (0xC0300014).
- APUs: SMC-space register 0xC0300E0C: temperature in degrees C = value / 8 - 49 (0 if the value is 0).
- The reference clock seen by the timers: GFX6 uses a fixed 10 MHz TCLK when `MUX_TCLK_TO_XCLK` is set in `CG_CLKPIN_CNTL_2`,
  the reference clock / 4 when `XTALIN_DIVIDE` is set in `CG_CLKPIN_CNTL`, else the reference clock. GFX7 APUs use the
  reference clock / 2 when `GPU_COUNTER_CLK` is set in `GENERAL_PWRMGT`; discrete parts / 4 with `XTALIN_DIVIDE`.

### 15.6 Hang detection and reset

Detection: a ring is considered hung when its read pointer has not moved for the driver's time-out while work is queued and the
relevant busy bits are set. Which blocks are stuck is derived from `GRBM_STATUS` (section 5.2 lists the graphics and CP bits),
`GRBM_STATUS2` (RLC), `DMA_STATUS_REG` / `SDMA0_STATUS_REG` of each engine (idle bit clear), `SRBM_STATUS` (IH, SEM, GRBM request,
VMC, MC blocks) and `SRBM_STATUS2`, and `VM_L2_STATUS` (bit 0: L2 busy). MC busy is ignored when it is the only symptom.

Soft reset (radeon `si_gpu_soft_reset`, `cik_gpu_soft_reset`):

1. Disable power gating and clock gating; stop the RLC (7.7 step 1); halt the CP (`CP_ME_CNTL` = the three halt bits; on GFX7
   also `CP_MEC_CNTL` = both MEC halt bits, and set `SDMA_HALT` in `SDMA0_ME_CNTL` of each engine being reset); on GFX6 clear
   `DMA_RB_ENABLE` of each DMA engine being reset; wait 50 µs.
2. Stop the MC as in section 7.4 step 3 and wait for MC idle.
3. Build the reset masks. `GRBM_SOFT_RESET`, GFX6: a graphics, compute or CP hang sets CB | DB | GDS | PA | SC | BCI | SPI | SX |
   TC | TA | VGT | IA; a CP hang adds CP and VGT (and `SOFT_RESET_GRBM` in `SRBM_SOFT_RESET`); an RLC hang adds RLC. GFX7
   (radeon): a graphics, compute or CP hang sets CP | GFX; a CP hang also sets `SOFT_RESET_GRBM` in `SRBM_SOFT_RESET`; an RLC
   hang adds RLC (amdgpu also sets CPF, CPC and CPG). `SRBM_SOFT_RESET`: DMA / DMA1 (SDMA / SDMA1), DC (display), SEM, IH, GRBM,
   VMC for the hung blocks, and MC only for an MC hang (never on GFX7 APUs).
4. Write `GRBM_SOFT_RESET` OR mask, read it back, wait 50 µs, write it with the mask cleared, read it back. Then the same for
   `SRBM_SOFT_RESET`.
5. Wait 50 µs; resume the MC; wait 50 µs. Then run the full initialisation again from the golden registers.

Full reset through PCI configuration space (when the soft reset did not help; radeon `si_gpu_pci_config_reset`,
`cik_gpu_pci_config_reset`):

1. Disable power and clock gating; halt CP (and on GFX7 the MEC and both SDMA engines); on GFX6 clear the ring enable of both DMA
   engines; stop the RLC; wait 50 µs; stop memory access by the display (7.4 step 3) and wait for MC idle.
2. GFX6 only: switch the engine clock to bypass: set `SPLL_BYPASS_EN` (bit 3) in `CG_SPLL_FUNC_CNTL` (0x600); set
   `SPLL_CTLREQ_CHG` (bit 23) in `CG_SPLL_FUNC_CNTL_2` (0x604); poll `SPLL_STATUS` (0x614) for `SPLL_CHG_STATUS` (bit 1), 1 µs per
   step up to the time-out; clear `SPLL_CTLREQ_CHG` and `SCLK_MUX_UPDATE` (bit 26); clear `MPLL_MCLK_SEL` (bit 11) in
   `MPLL_CNTL_MODE` (0x2BB0). Then power the SPLL down: set `SPLL_SW_DIR_CONTROL` (bit 0) in `SPLL_CNTL_MODE` (0x618), set
   `SPLL_RESET` (bit 0) then `SPLL_SLEEP` (bit 1) in `CG_SPLL_FUNC_CNTL`, clear `SPLL_SW_DIR_CONTROL`. GFX7 radeon does not
   touch the clocks here.
3. GFX7 APUs (Kaveri, Kabini, Mullins): save `GMCON_RENG_EXECUTE` (0x3508), `GMCON_MISC` (0x350C) and `GMCON_MISC3` (0x3544);
   write `GMCON_RENG_EXECUTE` = saved value with `RENG_EXECUTE_ON_PWR_UP` (bit 0) cleared, and `GMCON_MISC` = saved value with
   `RENG_EXECUTE_ON_REG_UPDATE` (bit 11) and `STCTRL_STUTTER_EN` (bit 16) cleared.
4. Clear PCI bus mastering.
5. Write the magic value 0x39D5E86B to PCI configuration space offset 0x7C (both drivers).
6. GFX7: wait 100 µs. Then poll `CONFIG_MEMSIZE` until it no longer reads 0xFFFFFFFF, 1 µs per step up to the time-out.
7. GFX7 APUs: reprogram the memory-controller power state machine through `GMCON_PGFSM_WRITE` (0x353C) and `GMCON_PGFSM_CONFIG`
   (0x3538). Each group below is: write the data word to `GMCON_PGFSM_WRITE`, write the config word to `GMCON_PGFSM_CONFIG`,
   then write 0 to `GMCON_PGFSM_WRITE` five times (the last group has no trailing zeros):

   | Group | Data | Config |
   |---|---|---|
   | 1 | 0x00000000 | 0x200010FF |
   | 2 | 0x00000000 | 0x300010FF |
   | 3 | 0x00210000 | 0xA00010FF |
   | 4 | 0x00021003 | 0xB00010FF |
   | 5 | 0x00002B00 | 0xC00010FF |
   | 6 | 0x00000000 | 0xD00010FF |
   | 7 | 0x00420000 | 0x100010FF |
   | 8 | 0x00120202 | 0x500010FF |
   | 9 | 0x003E3E36 | 0x600010FF |
   | 10 | 0x00373F3E | 0x700010FF |
   | 11 | 0x003E1332 | 0xE00010FF |

   Then restore `GMCON_MISC3`, `GMCON_MISC` and `GMCON_RENG_EXECUTE`, in that order, from the saved values.
8. Run the full initialisation again.

Bonaire and Hawaii with amdgpu use BACO (bus active, chip off: the chip core is powered down and up while the PCIe interface
stays alive) as the full-reset method when the board supports it, and the PCI configuration reset above otherwise; the `reset_method`
module option can force either. A BACO reset is "enter BACO" followed by "exit BACO". The register sequences (GPIO pads, framebuffer
request rejection, bypass clocks, PLL and memory-PHY power-down, the `BACO_CNTL` handshake and the exit clean-up), and the test for
board support, are in [SouthernSeaIslands.Baco.md](SouthernSeaIslands.Baco.md). The amdgpu driver performs no full reset on the
APUs (the reset request returns success without touching the hardware).

How amdgpu sequences a full reset around these register sequences (amdgpu `cik.c` `cik_asic_reset_method`, `cik_asic_reset`,
`si.c`, `amdgpu_device.c`, `amdgpu_dpm.c`, `amd_powerplay.c`, `smu7_hwmgr.c`):

1. Method: GFX6 uses the PCI configuration reset, unless the `reset_method` option asks for a PCI reset, in which case
   amdgpu asks the PCI core for a function reset of the device (`amdgpu_device_pci_reset`); any other value falls back to the
   configuration reset. GFX7 uses BACO when
   `reset_method` asks for it, or by default on Bonaire and Hawaii when BACO is supported; otherwise the PCI configuration
   reset. "Supported" requires PowerPlay to be active, the device not to be a virtual function, the system not to be entering
   S3, and the board test of the BACO companion (BACO capability in the PowerPlay table and `STRAP_BIF_PX_CAPABLE`).
2. BACO reset: under the power-management lock, request BACO enter (state 1), and only if that succeeded request exit
   (state 0). PowerPlay maps both to the CI BACO sequences. If PowerPlay is disabled the request does nothing and reports
   success, so the method test in step 1 must be honoured. Around enter and exit amdgpu turns the RAS doorbell interrupt off and
   on (no effect on these chips, which have no RAS).
3. After either full reset amdgpu treats video memory as lost and re-initialises: run the AtomBIOS `ASIC_Init` table (post the
   card), resume the early blocks (common, memory controller, interrupt handler), restore the GART and buffer contents that
   must survive, load firmware, resume the remaining blocks in their normal order (section 7), then run the late initialisation
   (clock and power gating, section 15.1). Ring and page-table contents are rewritten.
4. Reset at load time (`need_reset_on_init`): both GFX6 and GFX7 reset the card before initialising it when it is an Apple
   board and `MC_VM_FB_LOCATION` reads 0 in its base field; a discrete GFX7 card is also reset when the SMC is already running
   (`SMC_SYSCON_CLOCK_CNTL_0`, SMC address 0x80000004, bit 0 `ck_disable` clear, and `SMC_PC_C` at or above 0x20100), for
   example after a previous driver left it running (section 7.1).

### 15.7 Suspend and resume

Suspend: stop power management, disable interrupts and the IH ring, halt CP/MEC/DMA/SDMA, stop the RLC, tear down gating, disable
the VM contexts (section 7.5), save nothing else: all register state is rebuilt. Resume: run the AtomBIOS `ASIC_Init` table,
then the whole of section 7 from the golden registers. Page tables and ring contents in video memory must be assumed lost on a
discrete card and are rewritten.

## 16. Quirks and workarounds

Kernel side:

| Chip / condition | Quirk |
|---|---|
| All GFX6, memory vendor byte `MC_SEQ_MISC0[31:24]` = 0x58 | Different MC firmware (`si58_mc.bin`) |
| GFX6 SMC firmware variants | Revision and device ID table in section 8.1 |
| Bonaire 0x6649 with `(MC_SEQ_MISC0 & 0xFF00) == 0x5600` | Two extra MC I/O writes before MC microcode (section 8.3) |
| Bonaire revision 0x80 / 0x81, device 0x665F; Hawaii revision 0x80 | `_k_smc` firmware |
| Hawaii | `CP_SEM_INCOMPLETE_TIMER_CNTL` is not written at CP start; RB bitmap is 4 bits per SH; only new-format firmware gives a usable graphics ring NOP (the radeon driver uses type-2 fillers with legacy Hawaii firmware and the type-3 NOP otherwise) |
| Bonaire | `RLC_DRIVER_DMA_STATUS` = 0 written before RLC enable |
| Kaveri | `CHUB_CONTROL` `BYPASS_VM` must be cleared; second MEC; `num_rb_pipes` reported wrongly by the kernel (user space assumes 2 render backends) |
| GFX6 with DDR3 (`MC_SEQ_MISC0[31:28]` = 0xB) | RLC load balancing enabled only here |
| `CONFIG_MEMSIZE` with both halves set (GFX6) | Use only the low 16 bits |
| GFX7 end-of-pipe | Fence emitted as two `EVENT_WRITE_EOP` packets (section 10.4) |
| DMA IB alignment | GFX6 IB packet must end on an 8-word boundary ((wptr & 7) == 5 before it); SDMA (wptr & 7) == 4 |
| Oland, Hainan | PCIe PHY: PLL ramp-up fields left alone, `LS2_EXIT_TIME` = 5 (section 7.3) |
| Hainan | No display, UVD or VCE: skip VGA lock-out, display interrupts and DMIF/UVD address configuration |
| Apple subsystem vendor, GFX6, `MC_VM_FB_LOCATION` base = 0 | Force a reset before init (amdgpu) |
| Discrete GFX7 with SMC already running at load | Reset before init (amdgpu) |
| Clear-state on radeon | The kernel's own start-up state is used; user-space `CLEAR_STATE` hangs (below) |
| GFX6 SMC reset | Read `CB_CGTT_SCLK_CTRL` four times before setting the SMC reset bit (section 8.4) |
| GFX7 APUs, PCI configuration reset | Save and clear the `GMCON` re-execute and stutter bits, reprogram the memory power state machine after (15.6) |

Clock limits applied by the dynamic power management code (radeon and amdgpu `si_dpm.c`, in `si_apply_state_adjust_rules`;
clock values in 10 kHz units as the drivers keep them, so 75000 = 750 MHz). The caps replace the highest engine (sclk) and
memory (mclk) clocks of every power level that exceeds them:

| Chip / condition | Limit |
|---|---|
| Hainan revision 0x81 or 0xC3, or device 0x6660, 0x6664, 0x6665, 0x6667, 0x666F | sclk 750 MHz |
| Hainan revision 0xC3 or device 0x6665 (applied after the row above) | sclk 600 MHz, mclk 800 MHz |
| Hainan device 0x666F revision 0x00 | sclk 800 MHz, mclk 950 MHz |
| Oland revision 0xC7, 0x80, 0x81, 0x83 or 0x87, or device 0x6604, 0x6605 | sclk 750 MHz (amdgpu excludes 0x6611 revision 0x87) |
| Oland device 0x6611 revision 0x87 (amdgpu only) | sclk 780 MHz; TDP limit 32 W and near-TDP limit 28 W in place of the BIOS values |
| More than one active display, a display with a pixel clock above 297 MHz, or a vertical blank too short for a memory clock change | Memory clock switching disabled (highest mclk kept) |
| Oland with more than one such display | Engine clock switching disabled as well |
| UVD active (non-zero video clocks) | Memory and engine clock switching disabled |
| Device 0x6819, GDDR5 (`MC_SEQ_MISC0` bits 31:28 = 5), memory vendor 3 (bits 11:8) and revision 1 (bits 15:12), and density 0x400 | Memory-clock stutter threshold 0 (stutter mode off) instead of the strobe threshold 40000 |

The density in the last row is (1 << (rows + columns − 20 + banks)) × width, with rows = `MC_ARB_RAMCFG` (0x2760) bits 5:3 + 10,
columns = bits 7:6 + 8, banks = bits 1:0 + 2, and width 16 when bit 1 of MC I/O debug register 0xB (`MC_SEQ_IO_DEBUG_INDEX`
0x2A44 / `MC_SEQ_IO_DEBUG_DATA` 0x2A48) is set, else 32.

User-space (Mesa `ac_gpu_info.c`) hardware bug flags relevant to a driver that builds command streams:

| Condition | Workaround |
|---|---|
| GFX6, GFX7: scalar memory loads (`SMEM`) access memory when the record count is 0 or the offset is out of range | Never bind a null buffer descriptor that a shader may read; point unused descriptors at valid memory |
| GFX6 to GFX8: scalar loads from an unmapped sparse page return garbage, not zero | Avoid, or accept |
| GFX6, GFX7 except Hawaii: the colour buffer does not clamp integer outputs narrower than 16 bits | Clamp in the pixel shader |
| Tahiti, Pitcairn, Cape Verde: multiple-render-target export bug | Mesa orders or pads colour exports (flag `has_gfx6_mrt_export_bug`) |
| GFX6 with one shader engine: primitive ID with instancing | `IA_MULTI_VGT_PARAM`: set `SWITCH_ON_EOI` / partial VS wave when primitive ID is used with instancing |
| GFX6 with DDR3: load balancing per watt and tessellation | Smaller tessellation-control work groups |
| GFX6, Bonaire, Kabini: compute shader register allocation hang with thread groups over 256 threads | Limit `COMPUTE_RESOURCE_LIMITS` waves per SH, or the group size to 256 when asynchronous compute is used |
| GFX6: index buffer at address 0 causes wrong clamping | Never place an index buffer at offset 0 of the address space |
| GFX7: asynchronous compute needs indirect dispatch arguments aligned to 32 bytes | Align them |
| Hawaii (also Tonga, Fiji of the next generation): VGT hang with stream-out enabled | After every draw while stream-out is enabled, emit `EVENT_WRITE` with event type `VGT_STREAMOUT_SYNC` (8) (flag `has_streamout_vgt_hang_bug`) |
| GFX6: `CLEAR_STATE` in an IB causes random hangs; with radeon also on GFX7 | Emit all default state explicitly |
| GFX6: second-level IBs cannot chain | Do not chain inside IB2 |
| GFX6: IB padding | Pad with type-2 words, not type-3 NOP |
| Kaveri with the radeon kernel driver | Use raster configuration 0 (one render backend) |
| Kabini: LDS bank count | 16 LDS banks instead of 32 (flag `has_lds_bank_count_16`) |
| Tahiti, Hawaii: fast 32-bit FMA | Only these two of the family have fast `fma` (optimisation hint) |
| Sparse textures | GFX6: no PRT tile modes, mip sizes must be aligned; GFX7: PRT tile modes, 3D sparse supported; Mesa leaves sparse disabled on Kabini and Kaveri |
| Texture cache sizes | L2 texture cache = TCC blocks * 64 KiB on Tahiti, Pitcairn, Oland, Hawaii, Kabini; a different size class on Cape Verde, Hainan, Bonaire, Kaveri (value in `ac_gpu_info.c`) |
| Maximum IBs per submission | 144 on GFX6, 192 on GFX7 (kernel limit as assumed by Mesa) |

## 17. Kernel-to-user interface

Both drivers expose their framework's generic interface; see [RadeonKmsCore.md](RadeonKmsCore.md) (GEM, `RADEON_CS`, `RADEON_INFO`,
virtual-address ioctl) and [AmdgpuCore.md](AmdgpuCore.md) (contexts, BO lists, `AMDGPU_CS`, `AMDGPU_INFO`). What is specific to
these chips:

- radeon rings selectable by a command submission: graphics, compute (GFX6: CP ring 1 or 2; GFX7: the two MEC queues), DMA, UVD,
  VCE. Per-process VM is mandatory from GFX6 on; the IB chunk carries no relocations for VM submissions, only the buffer list.
- radeon information queries used by Mesa for these chips: tiling configuration word (section 9.8), the 32-entry tile-mode
  array (`RADEON_INFO_SI_TILE_MODE_ARRAY`), the 16-entry macro-tile array on GFX7 (`RADEON_INFO_CIK_MACROTILE_MODE_ARRAY`),
  backend map and enabled render-backend mask, maximum SEs and SHs per SE, number of tile pipes, active CU count, clock crystal
  frequency, VA start and size, IB VM maximum size, firmware feature versions.
- amdgpu: device information returns the same hardware facts in one structure (family, external revision, enabled RB mask,
  tile-mode and macro-tile arrays, `gb_addr_config`, backend disables per SE, shader-array counts, CU bitmaps, memory sizes,
  virtual address range and alignment, clock ranges). GFX6 and GFX7 report families "SI", "CI" (Bonaire, Hawaii) and "KV"
  (Kaveri, Kabini, Mullins).
- GFX7 compute for the HSA/KFD interface uses VMIDs 8 to 15, the remaining MEC queues, `ATC_VMID0_PASID_MAPPING` (0x339C + 4 * vmid)
  and `IH_VMID_0_LUT` (0x3D40 + 4 * vmid) to bind a PASID to a VMID; not needed for graphics.

## 18. Implementation checklist

1. Probe by PCI ID; map BAR 0 and the register BAR (2 on GFX6, 5 on GFX7), and the doorbell BAR on GFX7. Test: read
   `CONFIG_MEMSIZE`, `MC_VM_FB_LOCATION`, `CC_DRM_ID_STRAPS`; values plausible.
2. Read the video BIOS and bring up the AtomBIOS interpreter; post the card if needed. Test: the firmware-set display stays alive.
3. Indirect accessors (SMC, PCIE, UVD context) with locking. Test: read `CG_MULT_THERMAL_STATUS` and decode a sane temperature.
4. Golden registers; memory sizing; MC address map; MC microcode on discrete cards if not running. Test: `MC_SEQ_SUP_CNTL` run
   bit set, training-done bits set; CPU writes through BAR 0 read back.
5. GART table and VM context 0; TLB flush. Test: map a system page into the GART range and read it through a DMA or CP copy later.
6. IH ring and interrupt handler with all sources masked. Test: enable the SRBM read-error interrupt and read a non-existent
   register.
7. Firmware loader for both container formats. Load RLC, start it. Load PFP, ME, CE (and MEC). Test: no halt bits, RLC status.
8. Graphics block configuration, tile-mode tables, render-backend and shader-array discovery.
9. Graphics ring; ring test with the scratch register; then the clear-state / default-state emission; then an IB test with a
   fence and its interrupt (source 181).
10. DMA or SDMA rings; ring test; page-table update packets; use them for VM context 1 to 15 page tables.
11. Per-process VM: allocate a VMID, write page directory and tables, flush from the ring (section 9.4), run an IB in that VMID.
    Test: a deliberate access to an unmapped address raises source 146/147 with the right VMID and does not hang the GPU.
12. First triangle: colour buffer on a 1D-tiled or linear surface, minimal context state, vertex and pixel shader, `DRAW_INDEX_AUTO`.
    Then 2D-tiled targets with the tile-mode index, depth, textures and samplers, indexed and indirect draws.
13. Compute: on GFX6 a dispatch on ring 0; on GFX7 the MEC queues (EOP buffers, MQD, doorbell), then `DISPATCH_DIRECT`.
14. Display hand-over from the firmware mode to driver-controlled mode setting; vertical blank and page-flip interrupts.
15. Hang detection, soft reset and full re-initialisation. Test with a deliberately broken IB.
16. Clock gating (MGCG and light sleep only), then power management through the SMC; UVD/VCE clocks and engines last.

## 19. Open gaps

Not needed by a driver (no public source describes them, and no driver uses them):

- GFX6 DMA engine (10.8): the tiling words of the frame-to-field (0x48), broadcast (0x4B, 0x4F) and tile-unit (0x4C)
  sub-commands. Searched: radeon `evergreen_cs.c` (address words only), Mesa 19.3 `si_dma.c`, Mesa amber r600, amdgpu
  `si_dma.c`, PAL `sdma10_pkt_struct.h` and `oss1DmaCmdBuffer.cpp` (which define 0x08, 0x41, 0x49 and 0x4D only). Linear and
  tiled copies of every kind are done with 0x00, 0x40, 0x41, 0x49 and 0x4D.
- SDMA COPY_STRUCT (10.9): the meaning of header bit 31 (`detile`) and the unit of the 11-bit stride (and the same for the
  GFX6 DMA linear/structure copy in PAL). No Linux, Mesa or PAL code emits either packet; buffer copies use COPY linear.
- Endian-swap fields (`*_sw` of the SDMA packets, the swap-mode fields of the GFX6 DMA packets): every driver writes 0 (no
  swap) on little-endian hosts and no source gives the non-zero encodings.
- SDMA COND_EXEC (10.9): the polarity of the test. No Linux GFX7 code emits it.

Needs a hardware test (behaviour is documented, but only by code that was not run against the hardware):

- Indirect buffers on GFX6 (10.1): whether the radeon linux-firmware CP images (PFP version 0x4F) accept `INDIRECT_BUFFER`
  0x3F, which the amdgpu images (PFP 0x54) and amdgpu use, and whether any GFX6 image accepts `INDIRECT_BUFFER_CONST` 0x33.
  Test: submit one IB with each opcode on a Tahiti with each firmware set and check that the IB's fence is written.
- GFX6 DMA tiled copy 0x08 (10.8): Mesa 19.3 turned it off after lock-ups (fdo bugs 85647, 83500); whether the lock-ups come
  from the packet form or from the surfaces used. Test: run the 0x08 copy on 1D- and 2D-tiled surfaces of several sizes, and
  the PAL forms 0x41, 0x49 and 0x4D (whose row-pitch unit and width defect are taken from PAL alone).
- GFX7 PCIe link-control-2 restore (7.3): radeon `cik.c` ORs the saved bits instead of restoring them; whether that changes
  the link behaviour after a gen-3 retrain.
- Address computations of 9.8 to 9.10 (tile modes, FMASK, HTILE/CMASK addressing, PRT padding, 96-bit pitch): transcribed from
  the address library's code paths and not checked by a test program or on hardware. Test: render with a known pattern, read
  back the raw surface and compare with the documented address function.
- The DPM computations of [SouthernSeaIslands.Dpm.md](SouthernSeaIslands.Dpm.md) and the watermarks of 12.1 are transcribed
  from the drivers, not checked on hardware. This includes the PowerTune, MC register table, leakage, fan, multimedia-level and
  APU sections (4 to 6), and the constants of [SouthernSeaIslands.PowerTune.md](SouthernSeaIslands.PowerTune.md).
- Behaviour of the Linux DPM code that contradicts its own intent (Dpm companion section 7) needs a hardware check before an
  implementation picks a side. Examples are the Hawaii MC sequencer patches that never apply, the GFX7 PmFuses read at a
  header address, and the unscaled ACP voltage. Test: build both variants and compare the SMC's behaviour, for example the
  memory-clock switch stability on Hawaii 0x67B0 revision 0 and the reported power on Bonaire.

Nothing in this document has been tested on hardware.
