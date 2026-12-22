# AMD GFX8: Tonga, Fiji, Carrizo, Stoney, Polaris ("Volcanic Islands" and "Arctic Islands")

The eighth generation of the AMD graphics core ("GFX8", GCN third and fourth generation). This document describes what is specific
to this family: its register blocks, bring-up order, firmware, command processor queues, memory controller, system DMA engines,
interrupt controller, clock and power gating, and the per-chip tables. Machinery shared by all `amdgpu`-class devices is described in
its own documents and only summarised here.

Companion files (generated from the sources, do not edit by hand):

- [VolcanicIslandsPolaris.Registers.md](VolcanicIslandsPolaris.Registers.md): the graphics/compute state registers with every field and
  enumeration (from Mesa's register database), and the described PM4 body words.
- [VolcanicIslandsPolaris.KernelRegisters.md](VolcanicIslandsPolaris.KernelRegisters.md): the system registers the kernel side touches
  (GRBM, SRBM, CP, RLC, GMC/VM, IH, SDMA, HDP, BIF/PCIE, SMC) with fields; interrupt source IDs; doorbell assignment; the memory
  queue descriptor (MQD) and the context-save metadata layouts.
- [VolcanicIslandsPolaris.GoldenRegisters.md](VolcanicIslandsPolaris.GoldenRegisters.md): the golden-register tables per chip, the
  tile-mode and macro-tile-mode tables per chip, and the clear-state defaults.
- [VolcanicIslandsPolaris.Commands.md](VolcanicIslandsPolaris.Commands.md): PM4 type-3 opcodes and body fields, and every SDMA packet
  layout.
- [VolcanicIslandsPolaris.Baco.md](VolcanicIslandsPolaris.Baco.md): the BACO entry and exit register tables of Topaz, Tonga, Fiji,
  Polaris and VegaM.
- [VolcanicIslandsPolaris.PerfCounters.md](VolcanicIslandsPolaris.PerfCounters.md): the performance-counter event selectors of
  every block (names and numbers from the Linux GFX 8.0 and 8.1 enumeration headers), with the GFX 8.1 differences.

Companion files written by hand:

- [VolcanicIslandsPolaris.Kfd.md](VolcanicIslandsPolaris.Kfd.md): the compute scheduler (user-mode compute and SDMA queues): HIQ
  packets, MQD settings, apertures, direct queue load and removal, context save area sizing.
- [VolcanicIslandsPolaris.Descriptors.md](VolcanicIslandsPolaris.Descriptors.md): image, FMASK, sampler and buffer descriptors,
  format translation, DCC/CMASK/HTILE programming, and the barrier and cache-flush rules.
- [VolcanicIslandsPolaris.Debug.md](VolcanicIslandsPolaris.Debug.md): wave state dumps through the SQ indirect registers, the
  performance counters and the SQ thread trace.

Related documents: [AmdgpuCore.md](AmdgpuCore.md) (driver core, GEM/VM management, scheduler, ioctls),
[FirmwarePspSmu.md](FirmwarePspSmu.md) (SMU firmware and message protocol), [AtomBios.md](AtomBios.md) (video BIOS tables and command
interpreter), [DisplayCore.md](DisplayCore.md) (DCE display engine), [VideoCodecs.md](VideoCodecs.md) (UVD and VCE),
[GcnShaderIsa.md](GcnShaderIsa.md) (shader instruction set), [SouthernSeaIslands.md](SouthernSeaIslands.md) (the GFX6/GFX7 predecessors,
which share the PM4 command set and the legacy tiling scheme) and [Vega.md](Vega.md) (the GFX9 successor).

## 1. Scope and identification

### 1.1 Chips

| Chip | Kind | Products (examples) | GFX | GMC | IH | SDMA | Display | UVD | VCE | SMU |
|---|---|---|---|---|---|---|---|---|---|---|
| Topaz (Iceland) | discrete, no display/video | R7 M260/M265, R5 M3xx | 8.0 | 7.4 | Iceland | 2.4 | none | none | none | SMU7 |
| Tonga | discrete | R9 285, R9 380 | 8.0 | 8.0 | Tonga | 3.0 | DCE 10.0 | 5.0 | 3.0 | SMU7 |
| Fiji | discrete (HBM) | R9 Fury, R9 Nano | 8.0 | 8.5 | Tonga | 3.0 | DCE 10.0 (10.1 in the non-DC driver) | 6.0 | 3.0 | SMU7 |
| Carrizo (incl. Bristol Ridge) | APU | A10/A12/FX-8800P | 8.0 | 8.0 | CZ | 3.0 | DCE 11.0 | 6.0 | 3.1 | SMU8 |
| Stoney Ridge | APU | A9-9410, A6-9220 | 8.1 | 8.0 | CZ | 3.0 (one engine) | DCE 11.0 | 6.2 | 3.4 | SMU8 |
| Polaris 10 (Ellesmere) | discrete | RX 470/480/570/580/590 | 8.0 | 8.1 | Tonga | 3.1 | DCE 11.2 | 6.3 | 3.4 | SMU7 |
| Polaris 11 (Baffin) | discrete | RX 460/560 | 8.0 | 8.1 | Tonga | 3.1 | DCE 11.2 | 6.3 | 3.4 | SMU7 |
| Polaris 12 (Lexa) | discrete | RX 540/550 | 8.0 | 8.1 | Tonga | 3.1 | DCE 11.2 | 6.3 | 3.4 | SMU7 |
| VegaM | discrete, on Intel "Kaby Lake G" package | RX Vega M GH/GL | 8.0 | 8.1 | Tonga | 3.1 | DCE 11.2 | 6.3 | 3.4 | SMU7 |

The block version numbers are the ones the Linux driver registers for the chip (`vi.c`, `vi_set_ip_blocks`). Display versions:
the display core picks DCE 10.0 for Tonga and Fiji, 11.0 for the Carrizo family (Carrizo and Stoney), 11.2 for Polaris 10/11/12
and 11.22 for VegaM (`dc_resource.c`, `resource_parse_asic_id`). The kernel's older non-DC display driver, which is used only when
the display core is not built in, exists only for Tonga (`dce_v10_0` block) and Fiji (registered as block version 10.1, the
`dce_v10_1` block, which runs the same code as 10.0); Carrizo, Stoney, Polaris and VegaM have no non-DC display driver at all.
The two numberings disagree for Fiji (10.1 for the old driver, 10.0 for the display core); the display core, the default, uses
10.0. Topaz has no display, UVD or VCE block. Its GMC 7.4, SDMA 2.4 and Iceland IH are described in section 7.8.

The product names in the table are examples from the PCI ID database (`pci.ids` version 2025.06.09, as installed under
`/usr/share/misc`) and libdrm's `data/amdgpu.ids`; neither Linux nor Mesa names products. Examples per chip from `pci.ids`:
Topaz 6900 "Radeon R7 M260/M265 / M340/M360 / M440/M445 / 530/535 / 620/625 Mobile", 6901 "Radeon R5 M255"; Tonga 6939
"Radeon R9 285/380", 6938 "R9 380X / R9 M295X", 6929 "FirePro S7150"; Fiji 7300 "Radeon R9 FURY / NANO Series"; Carrizo 9874
"Radeon R5/R6/R7 Graphics"; Stoney 98E4 "Radeon R2/R3/R4/R5 Graphics"; Polaris 10 67DF "Radeon RX 470/480/570/570X/580/580X/590";
Polaris 11 67EF "Radeon RX 460/560D / Pro 450/455/460/555/555X/560/560X", 67FF "Radeon RX 550 640SP / RX 560/560X"; Polaris 12
699F "Radeon 540/540X/550/550X / RX 540X/550/550X"; VegaM 694C "Radeon RX Vega M GH", 694E "Radeon RX Vega M GL". The exact
marketing name of a board depends on the PCI revision as well (libdrm's table is keyed by device and revision).

The user-space family order (Mesa `amd_family.h`) is Tonga < Iceland < Carrizo < Fiji < Stoney < Polaris10 < Polaris11 < Polaris12 <
VegaM; all report graphics level GFX8. "GFX8.1" (Stoney) is a register-set variant, not a different level.

### 1.2 PCI IDs

Vendor 0x1002.

| Chip | Device IDs |
|---|---|
| Topaz | 6900 6901 6902 6903 6907 |
| Tonga | 6920 6921 6928 6929 692B 692F 6930 6938 6939 693B |
| Fiji | 7300 730F |
| Carrizo (APU) | 9870 9874 9875 9876 9877 |
| Stoney (APU) | 98E4 |
| Polaris 10 | 67C0 67C1 67C2 67C4 67C7 67C8 67C9 67CA 67CC 67CF 67D0 67D4 67DF 6FDF |
| Polaris 11 | 67E0 67E1 67E3 67E7 67E8 67E9 67EB 67EF 67FF |
| Polaris 12 | 6980 6981 6985 6986 6987 698F 6995 6997 699F |
| VegaM | 694C 694E 694F |

Source: Linux `amdgpu_drv.c` (`pciidlist`).

Device 67FF is listed as Polaris 11, but four of its PCI revisions are Polaris 10 silicon and must be treated as Polaris 10
(firmware names, configuration, golden tables): revisions 0xE3, 0xE7, 0xF3 and 0xF7 (`asic_type_quirks` in `amdgpu_drv.c`).
Apply this override before anything else chip-specific.

### 1.3 Revision

Two revision values are used:

- **PCI revision ID** (configuration space offset 8). Selects marketing variants and "kicker" refreshes (below).
- **Silicon revision (`rev_id`)**. On discrete parts: field `STRAP_BIF_ATI_REV_ID` of register `PCIE_EFUSE4` (direct MMIO, see
  KernelRegisters section BIF). On APUs: SMC indirect register 0xC0014044, bits 12:9.

The driver derives an "external revision" that user space (addrlib) uses to recognise the chip:

| Chip | External revision |
|---|---|
| Topaz | 0x01 (fixed) |
| Carrizo | rev_id + 0x01 |
| Tonga | rev_id + 0x14 |
| Fiji | rev_id + 0x3C |
| Polaris 10 | rev_id + 0x50 |
| Polaris 11 | rev_id + 0x5A |
| Stoney | rev_id + 0x61 |
| Polaris 12 | rev_id + 0x64 |
| VegaM | rev_id + 0x6E |

Variants selected by (device ID, PCI revision):

| Name | Condition | Used for |
|---|---|---|
| Bristol Ridge | Carrizo with PCI revision 0xC8..0xCE or 0xE1..0xE6 | power gating allowed even at rev_id 0 |
| Polaris 10 kicker "P20" | (67DF, rev E3/E4/E5/E7/EF) or (6FDF, rev E7/EF/FF) | SMC firmware choice (see FirmwarePspSmu.md) |
| Polaris 10 kicker "P30" | (67DF, rev E1/F7) | MC firmware `polaris10_k_mc.bin` |
| Polaris 11 kicker "P21" | (67EF, rev E0/E5) or (67FF, rev CF/EF/FF) | MC firmware `polaris11_k_mc.bin` |
| Polaris 11 kicker "P31" | (67EF, rev E2) | MC firmware `polaris11_k_mc.bin` |
| Polaris 12 kicker "P23" | (6987, rev C0/C1/C3/C7) or (6981, rev 00/01/10) | MC firmware `polaris12_k_mc.bin`; PCIe training quirk |
| "P22" | Polaris 10/11/12 with external revision >= 0x6E | PCIe training quirk (section 16) |

### 1.4 Per-chip configuration constants

| Chip | Shader engines | SH per SE | Backends per SE | Tile pipes | CUs per SH | Texture channel caches | GS threads | `GB_ADDR_CONFIG` base |
|---|---|---|---|---|---|---|---|---|
| Topaz | 1 | 1 | 2 | 2 | 6 | 2 | 32 | 0x22010001 |
| Carrizo | 1 | 1 | 2 | 2 | 8 | 2 | 32 | 0x22010001 |
| Stoney | 1 | 1 | 1 | 2 | 3 | 2 | 16 | 0x22010001 |
| Tonga | 4 | 1 | 2 | 8 | 8 | 8 | 32 | 0x22011003 |
| Fiji | 4 | 1 | 4 | 16 | 16 | 16 | 32 | 0x22011003 |
| Polaris 10, VegaM | from BIOS | from BIOS | from BIOS | from BIOS | from BIOS | from BIOS | 32 | 0x22011003 |
| Polaris 11, Polaris 12 | from BIOS | from BIOS | from BIOS | from BIOS | from BIOS | from BIOS | 32 | 0x22011002 |

Common to all: 256 general-purpose registers, 8 hardware contexts, scan-converter FIFO sizes front-end primitive 0x20, back-end
primitive 0x100, HiZ tile 0x30, early-Z tile 0x130. For Polaris and VegaM the engine counts come from the BIOS "GFX info" data table
(see [AtomBios.md](AtomBios.md)). A wave is 64 lanes; each compute unit has 4 SIMDs; LDS is 64 KiB per CU (the driver reports 64 in
units of KiB); 32 scratch slots per CU; 10 waves per SIMD on Tonga/Fiji/Carrizo/Stoney and 8 on Polaris/VegaM (Mesa value; the
kernel reports 10 for all).

## 2. Sources

Linux (`drivers/gpu/drm/amd/`):

- `amdgpu/vi.c`, `vi.h`, `vid.h`: SoC common block: indirect register access, reset, clocks for UVD/VCE, ASPM, clock gating, block list.
- `amdgpu/gfx_v8_0.c`, `clearstate_vi.h`, `clearstate_defs.h`, `include/vi_structs.h`: graphics/compute block.
- `amdgpu/gmc_v8_0.c`: memory controller and GPU virtual memory.
- `amdgpu/sdma_v3_0.c`, `tonga_sdma_pkt_open.h` (and `sdma_v2_4.c`, `iceland_sdma_pkt_open.h` for Topaz): system DMA.
- `amdgpu/tonga_ih.c`, `cz_ih.c` (and `iceland_ih.c`): interrupt handler ring.
- `amdgpu/mxgpu_vi.c`, `mxgpu_vi.h`: SR-IOV guest mailbox (Tonga, Fiji).
- `amdgpu/amdgpu_ucode.h`, `amdgpu_gfx.c`, `amdgpu_device.c`, `amdgpu_doorbell.h`, `amdgpu_vm.h`, `amdgpu_drv.c`, `amdgpu.h`: shared
  definitions referred to (firmware headers, queue selection, register-sequence semantics, doorbells, PTE bits, ID table).
- `include/asic_reg/gca/gfx_8_0_*.h`, `gfx_8_1_*.h`, `gmc/gmc_8_1_*.h`, `gmc_8_2_*.h`, `oss/oss_3_0_*.h`, `oss_3_0_1_*.h`,
  `bif/bif_5_0_*.h`, `bif_5_1_*.h`, `smu/smu_7_1_*_*.h`, `smu_8_0_*.h`: register definitions.
- `include/ivsrcid/ivsrcid_vislands30.h`: interrupt source IDs. `include/kgd_pp_interface.h`: clock-gating message encoding.
- `pm/powerplay/smumgr/smu7_smumgr.c`, `pm/powerplay/inc/smu_ucode_xfer_vi.h`, `smu7_ppsmc.h`: firmware loading through the SMU.
  `pm/powerplay/hwmgr/smu7_clockpowergating.c`, `amd_powerplay.c`: the per-CU power-gating message (section 15.2).
- `amdgpu/gmc_v7_0.c`, `sdma_v2_4.c`, `iceland_ih.c`: the Topaz blocks (section 7.8).
- `amdgpu/amdgpu_amdkfd_gfx_v8.c` and `amdkfd/` (`kfd_device.c`, `kfd_device_queue_manager_vi.c`, `kfd_packet_manager_vi.c`,
  `kfd_pm4_headers_vi.h`, `kfd_mqd_manager_vi.c`, `kfd_flat_memory.c`, `kfd_queue.c`): the compute scheduler
  ([VolcanicIslandsPolaris.Kfd.md](VolcanicIslandsPolaris.Kfd.md)).
- `amdgpu/amdgpu_virt.c`, `mxgpu_vi.c`: SR-IOV detection and the guest mailbox (section 13.5).
- `amdgpu/amdgpu_device.c` (`amdgpu_device_resize_fb_bar`), `amdgpu_doorbell_mgr.c`, `gmc_v8_0.c`: BAR use (section 4).
- `display/dc/core/dc_resource.c`: display version per chip (section 1.1).
- `drivers/gpu/drm/radeon/cik.c`: the GFX7 busy-bit-to-reset mapping, used for comparison in section 15.6.
- `amdgpu/amdkfd/cwsr_trap_handler_gfx8.asm`: the context-save trap handler (save-area layout in the Kfd companion, section 7).
- `include/asic_reg/gca/gfx_8_0_enum.h`, `gfx_8_1_enum.h`: performance-counter event selectors
  ([VolcanicIslandsPolaris.PerfCounters.md](VolcanicIslandsPolaris.PerfCounters.md)).
- `amdgpu/amdgpu_acp.c`, `acp/acp_hw.c`, and outside the DRM tree `sound/soc/amd/acp-pcm-dma.c`, `acp.h`, `include/acp_2_2_*.h`:
  the audio co-processor (section 13.4).
- `pm/powerplay/hwmgr/smu7_baco.c`, `tonga_baco.c`, `fiji_baco.c`, `polaris_baco.c`, `common_baco.c`, `process_pptables_v1_0.c`,
  `pptable_v1_0.h`, `pm/amdgpu_dpm.c`: BACO support test and sequences (section 15.6,
  [VolcanicIslandsPolaris.Baco.md](VolcanicIslandsPolaris.Baco.md)).

Mesa (`src/amd/`):

- `registers/gfx8.json`, `gfx81.json`, `pkt3.json`: register and packet database.
- `common/sid.h`, `ac_cmdbuf.c`, `ac_cmdbuf_cp.c`, `ac_gpu_info.c`, `ac_surface.c`, `ac_descriptors.c`, `ac_formats.c`,
  `ac_barrier.c`, `amd_family.h`: packet encodings, the per-context preamble, chip quirks, surface layout glue.
- `addrlib/src/r800/ciaddrlib.cpp`, `egbaddrlib.cpp`: legacy (GFX6 to GFX8) surface addressing; the GFX8 additions in section 9.7.
- `gallium/drivers/radeonsi`, `vulkan` (RADV): users of the above; consulted for GFX8-conditional behaviour.
- `common/ac_perfcounter.c`, `ac_sqtt.c`, `gallium/drivers/radeonsi/si_perfcounter.c`, `gfx/si_sqtt.c`: performance counters and
  thread trace ([VolcanicIslandsPolaris.Debug.md](VolcanicIslandsPolaris.Debug.md)).

AMD PAL 18.40 (not mainline; `src/core/hw/gfxip/gfx6/chip/si_ci_vi_merged_pm4defs.h`, `gfx6CmdUtil.cpp`): the meaning of bit 31 of
the `SURFACE_SYNC`/`ACQUIRE_MEM` coherence word (Descriptors companion, section 7), where it disagrees with the register database.

Other sources: the PCI ID database `pci.ids` 2025.06.09 and libdrm `data/amdgpu.ids` (product names, section 1.1); hwdata and
libdrm are cited only for names.

## 3. Hardware overview

```
 PCIe/BIF ---- SRBM (system register bus) ---+--- GMC  memory controller, VM contexts 0..15, MC training engine
   |                                         +--- IH   interrupt ring
   | doorbell BAR                            +--- SDMA0, SDMA1  copy/fill/page-table engines
   |                                         +--- HDP  host data path (CPU access to VRAM through the FB BAR)
   |                                         +--- SMC  system management controller (clocks, voltage, thermal, firmware loader)
   |                                         +--- UVD, VCE, DCE, ACP (APU audio)
   +---------- GRBM (graphics register bus) -+--- CP   command processor: PFP + ME (+ CE)  : one graphics ring
                                             |         MEC1, MEC2 (compute micro engines) : 4 pipes x 8 queues each
                                             +--- RLC  run-list controller: save/restore, clock and power gating sequencer
                                             +--- GDS  global data store
                                             +--- shader engines (SE) -> shader arrays (SH) -> compute units (CU) -> 4 SIMDs
                                             +--- PA/SC/DB/CB/SPI/SQ/TA/VGT pipeline blocks, per render backend (RB)
```

- The **CP** front end consists of the prefetch parser (PFP), the micro engine (ME) and the constant engine (CE); together they
  execute PM4 packets from the graphics ring ("ME 0"). Two **MEC** micro engines (one on Stoney and Topaz) run compute queues: each MEC
  has 4 pipes and each pipe 8 hardware queue descriptors (HQD). A queue's state lives in a memory queue descriptor (MQD).
- The **RLC** runs its own firmware. It owns the "safe mode" handshake needed before touching clock-gating registers, the
  save/restore machine used for power gating, the SERDES path to per-CU/per-block gating controllers ("BPM"), and it routes
  the kernel interface queue (KIQ) selection.
- The **SMC** is a microcontroller with its own firmware (SMU7 on discrete parts, SMU8 inside the APU). On this generation the SMC
  **loads the CP, MEC, RLC and SDMA firmware** on the driver's request; the driver does not write those images through CP registers.
- **GMC** provides 16 VM contexts (VMIDs). VMID 0 is the kernel's flat GART mapping; VMIDs 1 to 15 are two-level page tables for user
  address spaces (the kernel reserves 8 to 15 for the compute scheduler).

## 4. Bus resources

| BAR | Content |
|---|---|
| 0 (64-bit, prefetchable) | Frame-buffer aperture: CPU window onto VRAM through HDP. May be smaller than VRAM (resizable BAR, below). On APUs (x86-64, not in pass-through) the driver uses instead the carve-out's physical address `MC_VM_FB_OFFSET << 22` with the VRAM size as the aperture. |
| 2 (64-bit, prefetchable) | Doorbell aperture. Each doorbell is a 32-bit slot; slot index N is at byte offset 4*N. |
| 5 (32-bit, non-prefetchable) | Register MMIO. All `mm` registers: byte offset = dword index * 4. |

- BAR indices (`amdgpu_device.c`, `amdgpu_doorbell_mgr.c`, `gmc_v8_0.c`): registers are BAR 5 on every part from Bonaire
  (GFX7) on, so on all GFX8 parts (BAR 2 holds the registers only on the older GFX6 parts); doorbells BAR 2; VRAM aperture BAR 0.
- Resizable BAR (discrete parts only; never in a virtual function or on APUs; module parameter `rebar`: -1 automatic (the default, treated as on), 0 off, 1 on): after reading
  the VRAM size from `CONFIG_MEMSIZE` (MiB; if the upper 16 bits are non-zero the board is assumed to report garbage there and only
  the low 16 bits are used, unless the low 16 bits are all zero, in which case the whole value is kept), the driver resizes BAR 0 to the VRAM size rounded up to a supported size, limited by the largest size
  the device's resizable-BAR capability offers. It skips the resize when BAR 0 already covers VRAM, when the root bus has no
  64-bit memory window above 4 GiB, and on Dell boards with device 0x731F (a later family) using runtime power management.
  Sequence: disable memory decoding in the PCI command register; release the doorbell mapping; resize BAR 0 while keeping BAR 5
  (the registers) assigned; re-create the doorbell mapping; fail the device if the doorbell or BAR 0 is then unassigned; restore
  the command register. "Not enough space" is reported but not fatal (the old size stays).
- One interrupt: MSI if available, else INTx. All sources are delivered through the IH ring (section 14).
- DMA addressing: 40 bits. The device must be made bus master before the IH ring or any ring is enabled.
- Doorbell slots are assigned as in KernelRegisters ("Doorbell assignment"): KIQ 0x000, compute rings 0x010 to 0x017, graphics ring
  0x020, SDMA engines 0x1E0 and 0x1E1, IH 0x1E8; highest index 0x3FF. On discrete parts the doorbell aperture must be enabled with
  `BIF_DOORBELL_APER_EN.BIF_DOORBELL_APER_EN = 1` (not needed, and not done, on APUs).
- Reference clock ("xclk") used by the graphics engine, in units of 10 kHz: on Stoney always 10000 (100 MHz; the BIOS value is
  wrong); on Carrizo the BIOS SPLL reference frequency; on discrete parts 1000 if SMC `CG_CLKPIN_CNTL_2.MUX_TCLK_TO_XCLK` is set, else
  the BIOS reference divided by 4 if SMC `CG_CLKPIN_CNTL.XTALIN_DIVIDE` is set, else the BIOS reference.

## 5. Register reference

The registers are split over the companions by who uses them:

- State registers written through PM4 packets (context, shader, config, user-config ranges) and readable for debugging:
  [VolcanicIslandsPolaris.Registers.md](VolcanicIslandsPolaris.Registers.md). Offsets there are **byte** offsets.
- System registers written by the kernel through MMIO or an indirect space:
  [VolcanicIslandsPolaris.KernelRegisters.md](VolcanicIslandsPolaris.KernelRegisters.md). Indices there are **dword** indices
  (byte = index * 4), the form the kernel headers use. This document uses the kernel form `mm 0x...` for system registers.

The most important system registers (all fields are in the companion):

| Register | Index (dword) | Purpose |
|---|---|---|
| `GRBM_GFX_INDEX` | 0xC200 | Selects the shader engine, shader array and instance that instanced GRBM registers address; bits 31/30/29 broadcast writes to all SEs / instances / SHs. |
| `SRBM_GFX_CNTL` | 0x391 | Selects the pipe (1:0), micro engine (3:2), VMID (7:4) and queue (10:8) that per-queue (`CP_HQD_*`, `CP_MQD_*`) and per-VMID (`SH_MEM_*`, SDMA virtual-address) registers address. |
| `GRBM_STATUS`, `GRBM_STATUS2`, `GRBM_STATUS_SE0..3` | see companion | Busy bits. Graphics idle = `GRBM_STATUS.GUI_ACTIVE` clear and `GRBM_STATUS2 == 0x8`. |
| `GRBM_SOFT_RESET`, `SRBM_SOFT_RESET` | see companion | Per-block soft resets. |
| `CP_ME_CNTL` | see companion | Halt bits of ME, PFP, CE. |
| `CP_MEC_CNTL` | see companion | Halt bits of MEC1 and MEC2. |
| `CP_RB0_*`, `CP_RB_WPTR_POLL_*`, `CP_RB_DOORBELL_*` | see companion | Graphics ring buffer. |
| `CP_HQD_*`, `CP_MQD_*` | see companion | The selected compute queue; mirrored one-to-one in the MQD. |
| `CP_INT_CNTL_RING0`, `CP_ME1_PIPEn_INT_CNTL`, `CP_ME2_PIPEn_INT_CNTL`, `CPC_INT_CNTL` | see companion | CP interrupt enables. |
| `RLC_CNTL`, `RLC_SAFE_MODE`, `RLC_GPM_STAT`, `RLC_CGCG_CGLS_CTRL`, `RLC_CGTT_MGCG_OVERRIDE`, `RLC_PG_CNTL`, `RLC_SERDES_*` | see companion | Run-list controller. |
| `RLC_CP_SCHEDULERS` | see companion | Low byte selects the KIQ: bits 2:0 queue, 4:3 pipe, 6:5 ME, bit 7 valid. |
| `VM_CONTEXT0_CNTL`, `VM_CONTEXT1_CNTL`, `VM_CONTEXTn_PAGE_TABLE_BASE_ADDR`, `VM_INVALIDATE_REQUEST`, `VM_L2_CNTL*`, `MC_VM_*` | see companion | GPU virtual memory. |
| `IH_RB_CNTL`, `IH_RB_BASE`, `IH_RB_RPTR`, `IH_RB_WPTR`, `IH_RB_WPTR_ADDR_*`, `IH_DOORBELL_RPTR`, `IH_CNTL`, `INTERRUPT_CNTL*` | see companion | Interrupt ring. |
| `SDMA0_*` (SDMA1 = same index + 0x200) | see companion | System DMA engines. |
| `HDP_MEM_COHERENCY_FLUSH_CNTL`, `HDP_DEBUG0`, `GPU_HDP_FLUSH_REQ`, `GPU_HDP_FLUSH_DONE` | see companion | Host data path flush/invalidate. |
| `SMC_IND_INDEX_11` / `SMC_IND_DATA_11`, `SMC_MESSAGE_0`, `SMC_RESP_0`, `SMC_MSG_ARG_0` | see companion | SMC indirect space and message mailbox (discrete parts). |
| `CONFIG_MEMSIZE` | see companion | VRAM size in MiB; reads 0xFFFFFFFF while the chip is in reset. |

Registers used by address only (no name in the headers): dword 0x157A, bit 0, is the light-sleep enable of the "DRM" block
(content protection) on Carrizo and Stoney.

## 6. Access patterns

All register accesses are 32-bit little-endian. `usec_timeout` below is 100 000 polls of 1 microsecond (100 ms).

### 6.1 Indirect spaces

Each indirect space is an (index, data) register pair; the pair must be used under a lock, since the index is shared state.

| Space | Index register | Data register | Notes |
|---|---|---|---|
| SMC (discrete: SMU7) | `SMC_IND_INDEX_11` | `SMC_IND_DATA_11` | 32-bit SMC address in the index. With `SMC_IND_ACCESS_CNTL.AUTO_INCREMENT_IND_11` set the address advances by 4 per data access. |
| SMC (APU: SMU8) | `MP0PUB_IND_INDEX` (mm 0x180) | `MP0PUB_IND_DATA` (mm 0x181) | Same use on Carrizo/Stoney. |
| PCIE | `PCIE_INDEX` | `PCIE_DATA` | Read back the index register after writing it, and the data register after writing it (posting reads). |
| UVD context | `UVD_CTX_INDEX` | `UVD_CTX_DATA` | Index masked to 9 bits. |
| DIDT | `DIDT_IND_INDEX` | `DIDT_IND_DATA` | di/dt throttling controller. |
| GC CAC | `GC_CAC_IND_INDEX` | `GC_CAC_IND_DATA` | Capacitance/leakage accumulators. |
| SQ (wave state) | `SQ_IND_INDEX` (mm 0x2378) | `SQ_IND_DATA` (mm 0x2379) | Index = register index (bits 31:16) with wave ID (3:0), SIMD ID (5:4), thread ID (11:6), `AUTO_INCR` (12), `FORCE_READ` (13). Used to dump wave status, PC, exec mask, GPR allocation, trap state; SGPRs start at index 0x200 (`SQIND_WAVE_SGPRS_OFFSET`, defined in `gfx_8_0_enum.h`, also in `gfx_8_1_enum.h` and `gfx_7_2_enum.h`). Select the SE, SH and CU with `GRBM_GFX_INDEX` first. Index map, register numbers and the dump procedure: [VolcanicIslandsPolaris.Debug.md](VolcanicIslandsPolaris.Debug.md) section 1. |
| MC IO debug | `MC_SEQ_IO_DEBUG_INDEX` | `MC_SEQ_IO_DEBUG_DATA` | Memory PHY pad registers; written from the MC firmware's register list. |
| RLC scratch / SRM ARAM | `RLC_GPM_SCRATCH_ADDR` / `RLC_SRM_ARAM_ADDR` | `RLC_GPM_SCRATCH_DATA` / `RLC_SRM_ARAM_DATA` | Auto-incrementing; used to upload the save/restore lists (section 8.5). |
| Video BIOS ROM (discrete) | SMC `ROM_INDEX` | SMC `ROM_DATA` | Write SMC index = `ROM_INDEX`, data 0; then SMC index = `ROM_DATA` and read the data register repeatedly: each read returns the next 32 bits of the ROM. |

### 6.2 Instance selection

- **Shader engine / shader array / instance**: write `GRBM_GFX_INDEX` with `SE_INDEX`, `SH_INDEX`, `INSTANCE_INDEX`, or set the matching
  broadcast bit instead of an index. Always restore "broadcast all" (0xE0000000) afterwards; other code assumes it. Serialise with a
  mutex.
- **ME / pipe / queue / VMID**: write `SRBM_GFX_CNTL` = pipe | me << 2 | vmid << 4 | queue << 8. ME numbering: 0 = graphics, 1 = MEC1,
  2 = MEC2. Restore 0 afterwards. Serialise with a mutex (the same one protects every `CP_HQD_*` access).

### 6.3 RLC safe mode

Clock-gating and power-gating registers may only be changed while the RLC is in safe mode (if the RLC is running, i.e.
`RLC_CNTL.RLC_ENABLE_F32` is set, and the chip has any of the CG/PG features enabled).

Enter:
1. Read `RLC_CNTL`; into that value set `RLC_SAFE_MODE.CMD` (bit 0) and `MESSAGE` (bits 4:1) = 1; write the result to `RLC_SAFE_MODE`.
   (The value written is built from `RLC_CNTL`'s content; this is what the reference driver does.)
2. Poll up to `usec_timeout` until `RLC_GPM_STAT` has both `GFX_CLOCK_STATUS` and `GFX_POWER_STATUS` set.
3. Poll up to `usec_timeout` until `RLC_SAFE_MODE.CMD` reads 0 (the RLC acknowledged).

Exit: the same write with `MESSAGE` = 0, then poll until `CMD` reads 0.

### 6.4 RLC SERDES commands

Gating controllers inside the CUs and non-CU blocks are reached through a serial path:

1. Wait for the SERDES masters to be idle: for every SE and SH (select with `GRBM_GFX_INDEX`), poll `RLC_SERDES_CU_MASTER_BUSY == 0`;
   then, with broadcast selected, poll `RLC_SERDES_NONCU_MASTER_BUSY` until its SE, GC, TC0 and TC1 busy bits are clear. Each poll
   up to `usec_timeout`.
2. Select broadcast; write 0xFFFFFFFF to `RLC_SERDES_WR_CU_MASTER_MASK` and `RLC_SERDES_WR_NONCU_MASTER_MASK`.
3. Read `RLC_SERDES_WR_CTRL`; clear `WRITE_COMMAND`, `READ_COMMAND`, `P1_SELECT`, `P2_SELECT`, `RDDATA_RESET`, `POWER_DOWN`, `POWER_UP`,
   `SHORT_FORMAT`, `SRBM_OVERRIDE` and, except on Stoney, also `BPM_DATA` and `REG_ADDR`; then OR in `RSVD_BPM_ADDR`,
   `BPM_DATA` = command (1 = set, 0 = clear), `REG_ADDR` = the BPM register, `BPM_ADDR` = 0xFF (all); write it back.

BPM register addresses: 0 = CGLS enable, 1 = CGLS on/off (owned by the RLC firmware), 2 = CGCG override, 3 = MGCG override,
4 = FGCG override.

### 6.5 SMC messages (discrete parts)

1. Poll `SMC_RESP_0.SMC_RESP` until non-zero (previous message finished).
2. For a message with an argument write `SMC_MSG_ARG_0`. Write 0 to `SMC_RESP_0`, then the 16-bit message to `SMC_MESSAGE_0`.
3. Poll `SMC_RESP_0.SMC_RESP` until non-zero. 1 = OK, 0xFE = message not supported, anything else = failure.

The message numbers and the SMU8 (APU) protocol are in [FirmwarePspSmu.md](FirmwarePspSmu.md).

### 6.6 Register writes from a ring

Registers can also be written by the engines, in order with the command stream: PM4 `WRITE_DATA` to a register destination on the
graphics/compute/KIQ rings (section 10.4) and the `SRBM_WRITE` packet on SDMA rings (section 13.1). TLB flushes and page-table
switches are done this way so that they are ordered with the work they belong to.

### 6.7 Golden-register sequences

Tables of (register, mask, value): if mask is 0xFFFFFFFF write value; otherwise write (read & ~mask) | value. (The masking of the
value by the mask only applies to later families.) Hold the `GRBM_GFX_INDEX` mutex while applying the graphics tables: several
tables write `GRBM_GFX_INDEX` themselves to address one instance and restore broadcast at the end.

## 7. Initialization

Blocks are brought up in this order: common, GMC, IH, GFX, SDMA, SMU (power management), display, UVD, VCE (ACP last on APUs).
Because firmware is loaded by the SMC, the SMU block's start-up (which uploads the SMC's own firmware where needed and asks it to
load the others, section 8.3) must have completed before the CP, RLC and SDMA are un-halted; the reference driver arranges this in
its two-phase hardware-init (see [AmdgpuCore.md](AmdgpuCore.md)).

### 7.0 Before anything else

1. Enable the PCI device, map BAR 5, read `rev_id` (section 1.3) and set the chip constants (section 1.4).
2. Find the video BIOS. If the ROM is disabled or absent (discrete parts): save `BUS_CNTL`, `D1VGA_CONTROL`, `D2VGA_CONTROL`,
   `VGA_RENDER_CONTROL` and SMC `ROM_CNTL`; clear `BUS_CNTL.BIOS_ROM_DIS`; clear the VGA mode-enable and timing-select bits of both
   VGA controls and `VGA_RENDER_CONTROL.VGA_VSTATUS_CNTL`; set SMC `ROM_CNTL.SCK_OVERWRITE`; read the ROM; restore everything. The ROM
   can also be read through the SMC `ROM_INDEX`/`ROM_DATA` pair (section 6.1). On APUs the image comes from system firmware (ACPI).
3. Decide whether the chip must be reset before use ("needs reset on init"): yes if (a) subsystem vendor is Apple and
   `MC_VM_FB_LOCATION.FB_BASE` is 0, or (b) the device matches a quirk entry (section 16), or (c) on a discrete part the SMC is
   already running: SMC `SMC_SYSCON_CLOCK_CNTL_0.ck_disable` == 0 and SMC program counter `SMC_PC_C` >= 0x20100.
   If not posted, post through the BIOS `ASIC_Init` command table ([AtomBios.md](AtomBios.md)).

### 7.1 Common block

1. Apply the chip's system clock-gating table from `vi.c` (Topaz: `iceland_mgcg_cgcg_init`; Fiji: `fiji_mgcg_cgcg_init`; Tonga:
   `tonga_mgcg_cgcg_init`; Carrizo: `cz_mgcg_cgcg_init`; Stoney: `stoney_mgcg_cgcg_init`; Polaris and VegaM: none).
2. Program PCIe ASPM (Polaris and VegaM only, and only if the platform allows ASPM): section 15.5.
3. Enable the doorbell aperture (discrete only): `BIF_DOORBELL_APER_EN` bit 0 = 1.

### 7.2 Memory controller (GMC)

1. Apply the GMC tables (GoldenRegisters section "gmc_v8_0.c"). Fiji: `fiji_mgcg_cgcg_init`, `golden_settings_fiji_a10`.
   Tonga: `tonga_mgcg_cgcg_init`, `golden_settings_tonga_a11`. Polaris 11, Polaris 12 and VegaM: `golden_settings_polaris11_a11`. Polaris
   10:
   `golden_settings_polaris10_a11`. Carrizo: `cz_mgcg_cgcg_init`. Stoney: `stoney_mgcg_cgcg_init`, `golden_settings_stoney_common`.
   Topaz: none here.
2. Program the memory controller address map:
   1. Zero the 32 HDP surface-map groups: for i = 0..31 write 0 to dword registers 0xB05 + 6*i through 0xB09 + 6*i.
   2. Write 0 to `HDP_REG_COHERENCY_FLUSH_CNTL`.
   3. Wait for the MC to be idle: poll `SRBM_STATUS` until `MCB_BUSY`, `MCB_NON_DISPLAY_BUSY`, `MCC_BUSY`, `MCD_BUSY`, `VMC_BUSY`,
      `VMC1_BUSY` are all clear (`usec_timeout`).
   4. If the chip has display controllers: set `VGA_HDP_CONTROL.VGA_MEMORY_DISABLE`; clear `VGA_RENDER_CONTROL.VGA_VSTATUS_CNTL`.
   5. `MC_VM_SYSTEM_APERTURE_LOW_ADDR` = VRAM start >> 12; `MC_VM_SYSTEM_APERTURE_HIGH_ADDR` = VRAM end >> 12;
      `MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR` = address of a scratch page in VRAM >> 12. Only in an SR-IOV virtual function, where
      no BIOS has set it up: `MC_VM_FB_LOCATION` = (VRAM end >> 24) << 16 | (VRAM start >> 24) (16 bits each);
      `HDP_NONSURFACE_BASE` = VRAM start >> 8; `HDP_NONSURFACE_INFO` = 2 << 7 | 1 << 30; `HDP_NONSURFACE_SIZE` = 0x3FFFFFFF (the
      driver itself marks these HDP values as needing confirmation).
   6. `MC_VM_AGP_BASE` = 0; `MC_VM_AGP_TOP` = AGP end >> 22; `MC_VM_AGP_BOT` = AGP start >> 22 (default: an empty range with
      bottom above top).
   7. Wait for MC idle again. `BIF_FB_EN` = `FB_READ_EN | FB_WRITE_EN`.
   8. Clear `HDP_MISC_CNTL.FLUSH_INVALIDATE_CACHE`; read `HDP_HOST_PATH_CNTL` and write it back unchanged.
   The VRAM base in the GPU's physical address space is (`MC_VM_FB_LOCATION` & 0xFFFF) << 24 and, outside SR-IOV, is left as
   the BIOS set it.
3. Load and start the MC (memory training) firmware on Tonga and Polaris 10/11/12: section 8.4.
4. Enable the GART and the VM contexts: section 9.2.

VRAM size is `CONFIG_MEMSIZE` in MiB (if any of the upper 16 bits is set the value is suspect: use the low 16 bits if they are
non-zero). VRAM type (discrete parts only; APUs report "unknown") is bits 31:28 of `MC_SEQ_MISC0`; on Fiji **and VegaM** read
dword register 0xA71 (`MC_SEQ_MISC0_FIJI`, not in the headers) instead. Values: 1 GDDR1, 2 DDR2, 3 GDDR3, 4 GDDR4, 5 GDDR5,
6 HBM, 0xB DDR3; anything else unknown (`cikd.h`, `gmc_v8_0.c`). Memory channel width, when the BIOS does not give it:
`MC_ARB_RAMCFG.CHANSIZE` ? 64 : 32 bits, times the channel count from `MC_SHARED_CHMAP.NOOFCHAN` (0 to 8 mean 1, 2, 4, 8, 3, 6, 10, 12,
16 channels).

### 7.3 Interrupt ring

Section 14.1.

### 7.4 Graphics block

Order: golden registers, constants, RLC, CP (KIQ, graphics ring, compute queues), ring tests.

**7.4.1 Golden registers** (tables in GoldenRegisters section "gfx_v8_0.c"), applied under the `GRBM_GFX_INDEX` mutex:

| Chip | Tables, in order | Extra |
|---|---|---|
| Topaz | `iceland_mgcg_cgcg_init`, `golden_settings_iceland_a11`, `iceland_golden_common_all` | |
| Fiji | `fiji_mgcg_cgcg_init`, `golden_settings_fiji_a10`, `fiji_golden_common_all` | |
| Tonga | `tonga_mgcg_cgcg_init`, `golden_settings_tonga_a11`, `tonga_golden_common_all` | |
| VegaM | `golden_settings_vegam_a11`, `vegam_golden_common_all` | |
| Polaris 11, 12 | `golden_settings_polaris11_a11`, `polaris11_golden_common_all` | |
| Polaris 10 | `golden_settings_polaris10_a11`, `polaris10_golden_common_all` | SMC `CG_ACLK_CNTL` (ACLK divider, bits 6:0) = 0x18; board quirk in section 16 |
| Carrizo | `cz_mgcg_cgcg_init`, `cz_golden_settings_a11`, `cz_golden_common_all` | |
| Stoney | `stoney_mgcg_cgcg_init`, `stoney_golden_settings_a11`, `stoney_golden_common_all` | |

**7.4.2 Constants**

1. `GRBM_CNTL.READ_TIMEOUT` = 0xFF.
2. Compute the address config: start from the chip's base value (section 1.4) and replace `ROW_SIZE` (bits 29:28) by 0, 1 or 2 for a
   memory row size of 1, 2 or 4 KiB. Row size: on discrete parts 4 * 2^(8 + `MC_ARB_RAMCFG.NOOFCOLS`) / 1024 KiB, clamped to 4. On
   APUs: read the four DIMM address-map fields from `MC_FUS_DRAM0_BANK_ADDR_MAPPING` and `MC_FUS_DRAM1_BANK_ADDR_MAPPING`
   (`DIMM0ADDRMAP`, `DIMM1ADDRMAP`); treat values 0, 3, 4 and anything above 12 as "absent"; if any present DIMM has value 11 the row
   size is 2 KiB, else 1 KiB.
   Write the result to `GB_ADDR_CONFIG`, `HDP_ADDR_CONFIG` and `DMIF_ADDR_CALC`.
3. Write the chip's tile-mode and macro-tile-mode tables (GoldenRegisters section 7) to `GB_TILE_MODE0..31` and
   `GB_MACROTILE_MODE0..15`, skipping the indices listed as "Not written". Keep the tables: user space reads them (section 17) to
   compute surface layouts.
4. Render-backend setup (section 7.4.3).
5. Compute-unit discovery: for each SE and SH (select with `GRBM_GFX_INDEX`): optionally write a user disable mask to
   `GC_USER_SHADER_ARRAY_CONFIG.INACTIVE_CUS`; active CU bitmap = ~(`CC_GC_SHADER_ARRAY_CONFIG` | `GC_USER_SHADER_ARRAY_CONFIG`)
   `.INACTIVE_CUS`, masked to the chip's CUs per SH. The "always on" CU mask is the first 2 active CUs per SH on APUs, all of them on
   discrete parts, packed as bitmap << (se * 16 + sh * 8) for the first two SEs and SHs.
6. `SH_STATIC_MEM_CONFIG`: `SWIZZLE_ENABLE` = 1, `ELEMENT_SIZE` = 1, `INDEX_STRIDE` = 3.
7. For every VMID 0..15 (select with `SRBM_GFX_CNTL`): `SH_MEM_CONFIG`: VMID 0: default MTYPE = UC, APE1 MTYPE = UC, alignment mode
   unaligned; `SH_MEM_BASES` = 0. Other VMIDs: default MTYPE = NC, APE1 MTYPE = UC, unaligned; `SH_MEM_BASES` = shared aperture start
   >> 48 (the shared aperture starts at 0x2000000000000000 and is 4 GiB long). For all: `SH_MEM_APE1_BASE` = 1, `SH_MEM_APE1_LIMIT` = 0
   (APE1 disabled). Deselect.
8. For the compute-scheduler VMIDs 8..15: `SH_MEM_CONFIG` = 64-bit HSA address mode, unaligned, default MTYPE = CC, `PRIVATE_ATC` set;
   `SH_MEM_APE1_BASE` = 1; `SH_MEM_APE1_LIMIT` = 0; `SH_MEM_BASES` = 0x6000 | 0x6000 << 16.
9. For VMIDs 1..15 write 0 to the GDS base, GDS size, GWS and OA registers (`GDS_VMIDn_BASE`, `GDS_VMIDn_SIZE`, `GDS_GWS_VMIDn`,
   `GDS_OA_VMIDn`).
10. With broadcast selected: `PA_SC_FIFO_SIZE` from the four FIFO sizes of section 1.4; `SPI_ARB_PRIORITY`: `PIPE_ORDER_TS0..3` = 2.

**7.4.3 Render backends and raster configuration**

1. For each SE and SH: disabled backends = (`CC_RB_BACKEND_DISABLE` | `GC_USER_RB_BACKEND_DISABLE`)`.BACKEND_DISABLE`; active =
   ~disabled masked to (backends per SE / SH per SE) bits. Collect all into one bitmap, (se * sh_per_se + sh) * width bits apart.
2. Default raster configuration (fields of `PA_SC_RASTER_CONFIG` / `PA_SC_RASTER_CONFIG_1`, see Registers):

   | Chip | `PA_SC_RASTER_CONFIG` | `PA_SC_RASTER_CONFIG_1` |
   |---|---|---|
   | Fiji, VegaM | RB_MAP_PKR0=2, RB_MAP_PKR1=2, RB_XSEL2=1, PKR_MAP=2, PKR_XSEL=1, PKR_YSEL=1, SE_MAP=2, SE_XSEL=2, SE_YSEL=3 | SE_PAIR_MAP=2, SE_PAIR_XSEL=3, SE_PAIR_YSEL=2 |
   | Tonga, Polaris 10 | RB_MAP_PKR0=2, RB_XSEL2=1, SE_MAP=2, SE_XSEL=1, SE_YSEL=1 | SE_PAIR_MAP=2, SE_PAIR_XSEL=2, SE_PAIR_YSEL=2 |
   | Topaz, Carrizo | RB_MAP_PKR0=2 | 0 |
   | Polaris 11, 12 | RB_MAP_PKR0=2, RB_XSEL2=1, SE_MAP=2, SE_XSEL=1, SE_YSEL=1 | 0 |
   | Stoney | 0 | 0 |

3. If no backend is reported disabled (or the active count is at least min(backends per SE * SEs, 16)), write the two registers
   with broadcast selected. Otherwise ("harvested" parts) write them per SE with the remapping of section 7.4.4.
4. Read back, per SE and SH, `CC_RB_BACKEND_DISABLE`, `GC_USER_RB_BACKEND_DISABLE`, `PA_SC_RASTER_CONFIG`, `PA_SC_RASTER_CONFIG_1` and
   keep them: user space asks for them, and the SE 0 / SH 0 raster configuration is appended to the clear state (section 7.4.6).

**7.4.4 Raster configuration with disabled backends**

Inputs: rb_mask (active backends), num_rb = min(backends per SE * SEs, 16), num_se, sh_per_se (at least 1).
rb_per_pkr = min(num_rb / num_se / sh_per_se, 2); rb_per_se = num_rb / num_se; se_mask[i] = rb_mask bits of SE i (rb_per_se bits each).

1. If num_se > 2 and one SE pair is completely off: in config 1 set `SE_PAIR_MAP` = 3 when SEs 0 and 1 are both off, 0 when SEs 2
   and 3 are both off.
2. For each SE (se): start from the default config.
   - Let idx = (se / 2) * 2. If num_se > 1 and one of se_mask[idx], se_mask[idx+1] is empty: `SE_MAP` = 3 if se_mask[idx] is empty,
     else 0.
   - pkr0 = the first rb_per_pkr backends of this SE, pkr1 = the next rb_per_pkr. If rb_per_se > 2 and one packer has no active
     backend: `PKR_MAP` = 3 if pkr0 is empty, else 0.
   - If rb_per_se >= 2: for the first two backends of the SE, if one is off: `RB_MAP_PKR0` = 3 if the first is off, else 0.
     If rb_per_se > 2: the same for the two backends starting at rb_per_pkr, into `RB_MAP_PKR1`.
   - Select this SE (`GRBM_GFX_INDEX`, SH and instance broadcast) and write both registers.
3. Select broadcast.

**7.4.5 RLC**

1. Stop: clear `RLC_CNTL.RLC_ENABLE_F32`; clear the four idle/busy interrupt enables in `CP_INT_CNTL_RING0` (`CNTX_BUSY`,
   `CNTX_EMPTY`, `CMP_BUSY`, `GFX_IDLE`); wait for SERDES idle (section 6.4 step 1).
2. Reset: set `GRBM_SOFT_RESET.SOFT_RESET_RLC`, wait 50 us, clear it, wait 50 us.
3. Power-gating set-up:
   - Carrizo, Stoney: clear-state pointer (below), save/restore lists (section 8.5), `RLC_SRM_CNTL.SRM_ENABLE` = 1,
     `RLC_JUMP_TABLE_RESTORE` = CP jump-table buffer address >> 8, timing set-up (below), `RLC_PG_ALWAYS_ON_CU_MASK` = always-on CU mask.
   - Polaris 11, Polaris 12, VegaM: clear-state pointer, save/restore lists (section 8.5), `SRM_ENABLE` = 1, timing set-up.
   - Others: nothing.
   Clear-state pointer: build the clear-state buffer (section 7.4.6); `RLC_CSIB_ADDR_HI` = address >> 32, `RLC_CSIB_ADDR_LO` = address
   & 0xFFFFFFFC, `RLC_CSIB_LENGTH` = size.
   Timing set-up: `CP_RB_WPTR_POLL_CNTL.IDLE_POLL_COUNT` = 0x60; `RLC_PG_DELAY`: `POWER_UP_DELAY`, `POWER_DOWN_DELAY`,
   `CMD_PROPAGATE_DELAY`, `MEM_SLEEP_DELAY` all 0x10; `RLC_PG_DELAY_2.SERDES_CMD_DELAY` = 3;
   `RLC_AUTO_PG_CTRL.GRBM_REG_SAVE_GFX_IDLE_THRESHOLD` = 0x55F0.
4. Start: set `RLC_CNTL.RLC_ENABLE_F32`; on discrete parts enable the four idle/busy interrupts again; wait 50 us.

The CP jump-table buffer (Carrizo and Stoney only) has size align(96 * 5 * 4, 2048) + 64 KiB (jump tables of CE, PFP, ME, MEC, and on
Carrizo MEC2: 5 tables on Carrizo, 4 elsewhere; plus GDS backup); it is filled from the `jt_offset`/`jt_size` portion of each CP
firmware image (see [AmdgpuCore.md](AmdgpuCore.md) for the shared copy routine). At software init the RLC SPM VMID field
(`RLC_SPM_VMID`) is set to 0xF.

**7.4.6 Clear-state buffer**

A PM4 stream (little-endian dwords) consisting of:
1. `PREAMBLE_CNTL` (opcode 0x4A, 1 body word) = begin clear state (`PACKET3_PREAMBLE_BEGIN_CLEAR_STATE`, 2 << 28).
2. `CONTEXT_CONTROL` (0x28, 2 body words) = 0x80000000, 0x80000000.
3. One `SET_CONTEXT_REG` packet per extent of the clear-state table (GoldenRegisters section 8): register offset relative to dword
   0xA000, then the values.
4. `SET_CONTEXT_REG` of 2 values at `PA_SC_RASTER_CONFIG`: the SE 0 / SH 0 raster config and raster config 1.
5. `PREAMBLE_CNTL` = end clear state (3 << 28).
6. `CLEAR_STATE` (0x12), body 0.

**7.4.7 Command processor**

1. On discrete parts disable the four idle/busy interrupts for the duration.
2. KIQ (section 10.6): choose the KIQ's (ME, pipe, queue), program `RLC_CP_SCHEDULERS`, initialise and commit its MQD by direct
   register writes.
3. Graphics ring:
   1. `CP_RB_WPTR_DELAY` = 0; `CP_RB_VMID` = 0.
   2. `CP_RB0_CNTL`: `RB_BUFSZ` = log2(ring bytes / 8), `RB_BLKSZ` = `RB_BUFSZ` - 2, `MTYPE` = 3, `MIN_IB_AVAILSZ` = 1 (`BUF_SWAP` = 1 on
      big-endian hosts). Write it once, then again with `RB_RPTR_WR_ENA` set.
   3. `CP_RB0_WPTR` = 0.
   4. `CP_RB0_RPTR_ADDR` / `CP_RB0_RPTR_ADDR_HI` (8 bits) = address of the read-pointer write-back slot.
   5. `CP_RB_WPTR_POLL_ADDR_LO/HI` = address of the write-pointer shadow.
   6. Wait 1 ms; write `CP_RB0_CNTL` again without `RB_RPTR_WR_ENA`.
   7. `CP_RB0_BASE` = ring address >> 8; `CP_RB0_BASE_HI` = upper 32 bits of (ring address >> 8).
   8. Doorbell (not Topaz): `CP_RB_DOORBELL_CONTROL`: `DOORBELL_OFFSET` = 0x20, `DOORBELL_HIT` = 0, `DOORBELL_EN` = 1. On discrete parts
      also `CP_RB_DOORBELL_RANGE_LOWER.DOORBELL_RANGE_LOWER` = 0x20 and `CP_RB_DOORBELL_RANGE_UPPER` = its full field mask.
   9. Fill the ring with NOPs. `CP_MAX_CONTEXT` = 7; `CP_ENDIAN_SWAP` = 0; `CP_DEVICE_ID` = 1.
   10. Un-halt: clear `ME_HALT`, `PFP_HALT`, `CE_HALT` in `CP_ME_CNTL`; wait 50 us.
   11. Submit on the ring: the clear-state stream of section 7.4.6 (items 1 to 6), followed by `SET_BASE` (0x11, 3 body words):
       base index 3 (CE partition), 0x8000, 0x8000 (the CE RAM partition sizes).
4. Compute queues: write 0 to `CP_MEC_CNTL` (un-halt both MECs), wait 50 us. For each compute ring build its MQD (section 10.5).
   Doorbell range (chips after Tonga in the kernel's order, i.e. not Topaz or Tonga): `CP_MEC_DOORBELL_RANGE_LOWER` = 0x000 << 2,
   `CP_MEC_DOORBELL_RANGE_UPPER` = 0x017 << 2. Then `CP_PQ_STATUS.DOORBELL_ENABLE` = 1. Then map the queues through the KIQ (section
   10.6).
5. Ring tests (section 10.8) on the graphics ring, the KIQ and every compute ring. Then enable the four idle/busy interrupts.

**7.4.8 Late steps**

- Enable the privileged-register, privileged-instruction, ECC-error and SQ interrupts (section 14.3).
- Carrizo only: the GPR initialisation workaround (section 16.2).
- Request power gating, then clock gating (sections 15.2, 15.3).

### 7.5 SDMA

Section 13.2. SDMA is used by the kernel for buffer moves, clears and page-table updates, so it must be up before any user VM
is populated.

### 7.6 Shutdown / suspend order

Graphics block: disable the fault and SQ interrupts; unmap the compute queues through the KIQ (section 10.6); enter RLC safe mode;
wait for graphics idle and RLC idle (`GRBM_STATUS2 == 0x8`); halt the CP (set the three halt bits in `CP_ME_CNTL`; write
`CP_MEC_CNTL` = `MEC_ME1_HALT | MEC_ME2_HALT`; wait 50 us each); stop the RLC (section 7.4.5 step 1); leave safe mode.
GMC: disable fault interrupts, then `VM_CONTEXT0_CNTL` = 0, `VM_CONTEXT1_CNTL` = 0, clear `ENABLE_L1_TLB`,
`ENABLE_L1_FRAGMENT_PROCESSING`, `ENABLE_ADVANCED_DRIVER_MODEL` in `MC_VM_MX_L1_TLB_CNTL`, clear `VM_L2_CNTL.ENABLE_L2_CACHE`,
`VM_L2_CNTL2` = 0. Common: disable the doorbell aperture. Resume is the same as first initialisation.

### 7.8 Topaz (Iceland) blocks

Topaz pairs the GFX 8.0 core with GFX7-generation system blocks (`vi.c` registers, in order: common, GMC 7.4, Iceland IH,
GFX 8.0, SDMA 2.4, power play; no display, UVD or VCE; a virtual display only when requested). Its register offsets come from the
`gmc_7_1`, `oss_2_4` and `oss_2_0`-era headers that `gmc_v7_0.c`, `iceland_ih.c` and `sdma_v2_4.c` include.

**GMC 7.4** (`gmc_v7_0.c`, block version 7.4):

1. Golden registers: `MC_MEM_POWER_LS` mask 0xFFFFFFFF = 0x00000104 (`iceland_mgcg_cgcg_init`), then
   `VM_PRT_APERTURE0..3_LOW_ADDR` mask 0x0FFFFFFF = 0x0FFFFFFF (`golden_settings_iceland_a11`). These are the complete tables;
   the GoldenRegisters companion does not list them (it covers `gmc_v8_0.c`, not `gmc_v7_0.c`).
2. Address map (`mc_program`): zero the 32 HDP surface descriptors (dwords 0xB05 + 6 n to 0xB09 + 6 n, n = 0..31) and
   `HDP_REG_COHERENCY_FLUSH_CNTL`; wait for MC idle; release VGA (`VGA_HDP_CONTROL.VGA_MEMORY_DISABLE` = 1,
   `VGA_RENDER_CONTROL.VGA_VSTATUS_CNTL` = 0) only when display controllers exist (never on Topaz);
   `MC_VM_SYSTEM_APERTURE_LOW/HIGH_ADDR` = VRAM start / end >> 12, `MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR` = scratch page >> 12,
   `MC_VM_AGP_BASE` = 0, `MC_VM_AGP_TOP`/`BOT` = AGP end / start >> 22; wait for idle; `BIF_FB_EN` = read and write enable;
   `HDP_MISC_CNTL.FLUSH_INVALIDATE_CACHE` = 0; rewrite `HDP_HOST_PATH_CNTL` with its own value.
3. MC firmware (`topaz_mc.bin`, the `mc_firmware_header_v1_0` format of section 8.2), only if `MC_SEQ_SUP_CNTL.RUN` is 0:
   `MC_SEQ_SUP_CNTL` = 0x8 then 0x10 (reset, make writable); for each (index, data) pair of the I/O debug array write
   `MC_SEQ_IO_DEBUG_INDEX` and `MC_SEQ_IO_DEBUG_DATA`; write every microcode dword to `MC_SEQ_SUP_PGM`; `MC_SEQ_SUP_CNTL` = 0x8,
   0x4, 0x1; wait (up to `usec_timeout`) for `MC_SEQ_TRAIN_WAKEUP_CNTL.TRAIN_DONE_D0`, then `TRAIN_DONE_D1`. A time-out is not
   treated as an error.
4. GART and VM (`gart_enable`): `MC_VM_MX_L1_TLB_CNTL`: `ENABLE_L1_TLB`, `ENABLE_L1_FRAGMENT_PROCESSING`, `SYSTEM_ACCESS_MODE` = 3,
   `ENABLE_ADVANCED_DRIVER_MODEL`, `SYSTEM_APERTURE_UNMAPPED_ACCESS` = 0. `VM_L2_CNTL`: `ENABLE_L2_CACHE`,
   `ENABLE_L2_FRAGMENT_PROCESSING`, `ENABLE_L2_PTE_CACHE_LRU_UPDATE_BY_WRITE`, `ENABLE_L2_PDE0_CACHE_LRU_UPDATE_BY_WRITE`,
   `EFFECTIVE_L2_QUEUE_SIZE` = 7, `CONTEXT1_IDENTITY_ACCESS_MODE` = 1, `ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY`. `VM_L2_CNTL2` =
   `INVALIDATE_ALL_L1_TLBS` | `INVALIDATE_L2_CACHE`. `VM_L2_CNTL3`: `L2_CACHE_BIGK_ASSOCIATIVITY` = 1, `BANK_SELECT` and
   `L2_CACHE_BIGK_FRAGMENT_SIZE` = the VM fragment size. Context 0: page-table start/end = GART start/end >> 12, base = table
   address >> 12, fault default address = dummy page >> 12, `VM_CONTEXT0_CNTL2` = 0, `VM_CONTEXT0_CNTL`: `ENABLE_CONTEXT`,
   `PAGE_TABLE_DEPTH` = 0, `RANGE_PROTECTION_FAULT_ENABLE_DEFAULT`. `VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR`,
   `_HIGH_ADDR` and `VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET` (dwords 0x575 to 0x577) = 0. Contexts 1 to 15: start 0, end = VM size
   in pages - 1, base addresses initially the GART table; `VM_CONTEXT1_PROTECTION_FAULT_DEFAULT_ADDR` = dummy page,
   `VM_CONTEXT1_CNTL2` = 4, `VM_CONTEXT1_CNTL`: `ENABLE_CONTEXT`, `PAGE_TABLE_DEPTH` = 1, `PAGE_TABLE_BLOCK_SIZE` = block size - 9,
   plus the six `*_PROTECTION_FAULT_ENABLE_DEFAULT` bits (range, dummy page, PDE0, valid, read, write) unless faults are set to
   stop always. Then flush the TLB of VMID 0.
5. Sizes: GART 256 MiB (Topaz has no codec engines needing a larger VMID-0 window); 40-bit MC addresses and DMA mask; VM
   address space set up by the common code with a 64 GiB minimum, default fragment size 9 (2 MiB), at most one page-directory
   level and 40 address bits.

The VM PTE/PDE format, TLB flush and fault handling are the GFX7 ones and match sections 9.3 to 9.6 (the GMC 8 code was derived
from them).

**Iceland IH** (`iceland_ih.c`): a whole-file comparison with `cz_ih.c` shows the same code (enable, disable, init, write-pointer
and overflow handling, entry decode, read-pointer update, soft reset), differing only in the register headers (`oss_2_4` against
`oss_3_0_1`, whose IH, `INTERRUPT_CNTL` and `SRBM_SOFT_RESET` offsets are identical except `IH_VERSION`, 0xE42 against 0xE48),
so it behaves as Carrizo's (section 14.1): `IH_CNTL` holds `ENABLE_INTR`, `MC_VMID` and `RPTR_REARM`;
`IH_RB_CNTL` adds `WPTR_OVERFLOW_ENABLE`; no IH doorbell (the read pointer is written to `IH_RB_RPTR`); ring in GTT.

**SDMA 2.4** (`sdma_v2_4.c`), two engines, register offsets SDMA0 / SDMA1 = SDMA0 index + 0x200 as on SDMA 3:

- Firmware `topaz_sdma.bin` and `topaz_sdma1.bin` (loaded through the SMC like the others, section 8.3); burst NOP when the feature
  version is >= 20.
- Golden registers: `SDMA0/1_CHICKEN_BITS` mask 0xFC910007 = 0x00810007, `SDMA0/1_CLK_CTRL` mask 0xFF000FFF = 0
  (`golden_settings_iceland_a11`) and the clock-gating table `SDMA0/1_CLK_CTRL` mask 0xFF000FF0 = 0x100 (`iceland_mgcg_cgcg_init`,
  GoldenRegisters section 5).
- Ring bring-up as section 13.2 steps 2.1 to 2.7 and 2.10, except: no doorbell (the write pointer is published by writing
  `SDMA0_GFX_RB_WPTR` = byte offset), no write-pointer polling, no `SDMA0_CNTL` context-switch or phase-quantum programming, and
  the engine is un-halted (`SDMA0_F32_CNTL.HALT` = 0) after both rings are programmed.
- Packets as SDMA 3 (Commands companion), with no NOP in front of FENCE or POLL_REGMEM (section 13.1). IB padding is to 8 dwords,
  ring padding to 16 (alignment mask 0xF), like SDMA 3.
- The read pointer comes from the write-back slot (byte offset >> 2); the write pointer is read back from `SDMA0_GFX_RB_WPTR`.

**Graphics on Topaz**: one MEC, no graphics-ring doorbell (section 16.1), no clock or power gating (section 15.1), no
texture-compatible HTILE and the SGPR-initialisation workaround (section 16.3).

## 8. Firmware

All images use the common AMD firmware container: a little-endian header followed by the payload. Files live under `amdgpu/`.

### 8.1 Files

| Image | File name pattern | Chips | Header type |
|---|---|---|---|
| CP prefetch parser | `<chip>_pfp.bin` | all | gfx v1.0 |
| CP micro engine | `<chip>_me.bin` | all | gfx v1.0 |
| CP constant engine | `<chip>_ce.bin` | all | gfx v1.0 |
| Compute micro engine 1 | `<chip>_mec.bin` | all | gfx v1.0 (with jump table) |
| Compute micro engine 2 | `<chip>_mec2.bin` | all except Stoney and Topaz; optional (absence is not an error) | gfx v1.0 |
| RLC | `<chip>_rlc.bin` | all | rlc v2.0 |
| SDMA engine 0 / 1 | `<chip>_sdma.bin`, `<chip>_sdma1.bin` | all (Stoney: engine 0 only) | sdma v1.0 / v1.1 |
| MC | `<chip>_mc.bin` | Tonga, Polaris 10/11/12 only | mc v1.0 |
| SMC | see [FirmwarePspSmu.md](FirmwarePspSmu.md) | discrete | smc v1.0 |

`<chip>` is `topaz`, `tonga`, `carrizo`, `fiji`, `stoney`, `polaris10`, `polaris11`, `polaris12`, `vegam`.

Polaris 10/11/12: for PFP, ME, CE, MEC and MEC2 first try the newer image `<chip>_<name>_2.bin` (for example `polaris10_pfp_2.bin`,
`polaris10_mec2_2.bin`); only if that file does not exist fall back to `<chip>_<name>.bin`.

MC file selection: Tonga `tonga_mc.bin`. Polaris 11: `polaris11_k_mc.bin` for the P21 and P31 variants, else `polaris11_mc.bin`.
Polaris 10: `polaris10_k_mc.bin` for P30, else `polaris10_mc.bin`. Polaris 12: `polaris12_k_mc.bin` for P23; otherwise write the
index `MC_IO_DEBUG_UP_159` to `MC_SEQ_IO_DEBUG_INDEX` and read `MC_SEQ_IO_DEBUG_DATA`: if it is 0x05B4DC40 use
`polaris12_32_mc.bin`, else `polaris12_mc.bin`. Fiji, Carrizo, Stoney and VegaM have no MC image.

### 8.2 Container headers

Common header (32 bytes), all fields little-endian:

| Byte | Size | Field |
|---|---|---|
| 0 | 4 | `size_bytes`: whole file (header plus images) |
| 4 | 4 | `header_size_bytes` |
| 8 | 2 | `header_version_major` |
| 10 | 2 | `header_version_minor` |
| 12 | 2 | `ip_version_major` |
| 14 | 2 | `ip_version_minor` |
| 16 | 4 | `ucode_version` |
| 20 | 4 | `ucode_size_bytes`: payload size |
| 24 | 4 | `ucode_array_offset_bytes`: payload offset from the start of the file |
| 28 | 4 | `crc32` of the payload |

Extensions following the common header (4-byte fields, in order):

- **gfx v1.0** (PFP, ME, CE, MEC): `ucode_feature_version`, `jt_offset` (jump-table location, in dwords within the payload),
  `jt_size` (dwords).
- **rlc v2.0**: `ucode_feature_version`, `jt_offset`, `jt_size`, `save_and_restore_offset`, `clear_state_descriptor_offset`,
  `avail_scratch_ram_locations`, `reg_restore_list_size`, `reg_list_format_start`, `reg_list_format_separate_start`,
  `starting_offsets_start`, `reg_list_format_size_bytes`, `reg_list_format_array_offset_bytes`, `reg_list_size_bytes`,
  `reg_list_array_offset_bytes`, `reg_list_format_separate_size_bytes`, `reg_list_format_separate_array_offset_bytes`,
  `reg_list_separate_size_bytes`, `reg_list_separate_array_offset_bytes`. The two `*_array_offset_bytes` fields used here are offsets
  from the start of the file to arrays of 32-bit words.
- **sdma v1.0**: `ucode_feature_version`, `ucode_change_version`, `jt_offset`, `jt_size`. **v1.1** adds `digest_size`.
- **mc v1.0**: `io_debug_size_bytes` (size of an array of (index, data) dword pairs), `io_debug_array_offset_bytes`.
- **smc v1.0**: `ucode_start_addr`.

Feature gates read from the headers: chained indirect buffers under SR-IOV need CE and PFP `ucode_feature_version` >= 46; the
`LOAD_CONTEXT_REG` packet needs ME feature version >= 41 (Mesa); user space also checks PFP feature version >= 49 for one query
path (Mesa `si_query.c`).

### 8.3 Loading through the SMC (CP, MEC, RLC, SDMA)

The driver places the raw payloads in GPU-visible memory and hands the SMC a table of contents. (SMU7, discrete parts. The SMU8
flow on Carrizo/Stoney follows the same idea with its own structures: [FirmwarePspSmu.md](FirmwarePspSmu.md).)

1. Copy each image's payload into one contiguous firmware buffer in GPU memory (each image starts page-aligned; the MEC1 jump table
   is stored as a second, separate entry: `jt_size` * 4 bytes taken from `jt_offset` * 4 into the payload).
2. Fill the table of contents (little-endian):

   | Byte | Size | Field |
   |---|---|---|
   | 0 | 4 | `structure_version` = 1 |
   | 4 | 4 | `num_entries` (at most 12) |
   | 8 | 24 * n | entries |

   Entry (24 bytes): `id` (u16), `version` (u16: the image's `ucode_version` truncated to 16 bits), `image_addr_high` (u32),
   `image_addr_low` (u32), `meta_data_addr_high` (u32, 0), `meta_data_addr_low` (u32, 0), `data_size_byte` (u32), `flags` (u16),
   `num_register_entries` (u16, 0). `flags` = 1 for the RLC and MEC entries, else 0. Under SR-IOV (a virtual function)
   `data_size_byte` is the image size minus 20 bytes, because the guest images end in a digest the SMC must not load.

   Entry order and IDs: RLC_G (10), CP_CE (3), CP_PFP (4), CP_ME (5), CP_MEC (6), CP_MEC_JT1 (7), CP_MEC_JT2 (8), SDMA0 (1),
   SDMA1 (2); under SR-IOV additionally MEC_STORAGE (35). Other IDs of the scheme: SMU 0, GMCON_RENG 9, IH_REG_RESTORE 11, VBIOS 12,
   MISC_METADATA 13, SMU_SK 14, RLC_SCRATCH 32, RLC_SRM_ARAM 33, RLC_SRM_DRAM 34, VBIOS_PARAMETERS 36.
3. Clear the SMC soft register `UcodeLoadStatus` (its SMC address is the firmware's soft-register base plus the field offset; both
   are chip-specific, see FirmwarePspSmu.md).
4. Not on Topaz, and not in a virtual function: send `SMU_DRAM_ADDR_HI` (0x252) and `SMU_DRAM_ADDR_LO` (0x253) with the address of a
   scratch buffer for the SMC.
5. Send `DRV_DRAM_ADDR_HI` (0x250) and `DRV_DRAM_ADDR_LO` (0x251) with the address of the table of contents.
6. Send `LoadUcodes` (0x254) with the mask of images to load: bit n for image ID n. Mask used: RLC_G | SDMA0 | SDMA1 | CP_CE | CP_ME
   | CP_PFP | CP_MEC (0x47E); on Topaz additionally CP_MEC_JT1 | CP_MEC_JT2.
7. Poll the SMC soft register `UcodeLoadStatus` until (value & mask) == mask.

The SMC's own image is uploaded beforehand by writing it through the SMC indirect space: `SMC_IND_INDEX_11` = 0x20000, set
`AUTO_INCREMENT_IND_11`, write the image dword by dword to `SMC_IND_DATA_11`, clear auto-increment (details and the start sequence
in FirmwarePspSmu.md).

### 8.4 MC firmware (memory training)

Skip entirely on boards whose BIOS reports SR-IOV capability. The mc v1.0 file gives a list of (index, data) pairs for the MC IO
debug space and the training program as dwords.

Tonga:
1. If `MC_SEQ_SUP_CNTL.RUN` is already set, do nothing (the BIOS did it).
2. `MC_SEQ_SUP_CNTL` = 0x00000008, then 0x00000010 (reset the engine and make it writable).
3. For each pair: `MC_SEQ_IO_DEBUG_INDEX` = index, `MC_SEQ_IO_DEBUG_DATA` = data.
4. Write every program dword to `MC_SEQ_SUP_PGM`.
5. `MC_SEQ_SUP_CNTL` = 0x00000008, 0x00000004, 0x00000001 (reset, release, run).
6. Poll `MC_SEQ_TRAIN_WAKEUP_CNTL.TRAIN_DONE_D0`, then `TRAIN_DONE_D1`, each up to `usec_timeout`.

Polaris 10/11/12 (always reloads):
1. Clear bit 6 (0x40) of `MC_SEQ_MISC0`.
2. Write the IO debug pairs.
3. `MC_SEQ_SUP_CNTL` = 0x00000008, then 0x00000010; write the program to `MC_SEQ_SUP_PGM`; `MC_SEQ_SUP_CNTL` = 0x00000008,
   0x00000004, 0x00000001.
4. Poll bit 7 (0x80) of `MC_SEQ_MISC0` up to `usec_timeout`.

### 8.5 RLC save/restore lists (chips with power gating set-up)

The RLC image carries two arrays: the *register list format* (direct entries followed by indirect blocks) and the *register
restore list*.

1. Copy the format array. Starting at word 14 (the first 14 words are the direct list), parse indirect blocks until the end: each
   block is a sequence of 3-word entries terminated by a word 0xFFFFFFFF; record the word offset where each block starts (at most
   the number of slots the firmware expects); in each entry replace the third word (an index-register selector) by its position in
   a table of unique selectors that you build while parsing.
2. `RLC_SRM_CNTL.AUTO_INCR_ADDR` = 1; `RLC_SRM_ARAM_ADDR` = 0; write every word of the restore list to `RLC_SRM_ARAM_DATA`.
3. `RLC_GPM_SCRATCH_ADDR` = `reg_list_format_start`; write every word of the (modified) format array to `RLC_GPM_SCRATCH_DATA`.
4. `RLC_GPM_SCRATCH_ADDR` = `reg_restore_list_size`; `RLC_GPM_SCRATCH_DATA` = (restore-list words) / 2.
5. `RLC_GPM_SCRATCH_ADDR` = `starting_offsets_start`; write every recorded block start offset (the whole fixed-size array, unused
   slots 0) to `RLC_GPM_SCRATCH_DATA`.
6. For each unique selector i that is non-zero: `RLC_SRM_INDEX_CNTL_ADDR_0 + i` = selector & 0x3FFFF; `RLC_SRM_INDEX_CNTL_DATA_0 + i`
   = selector >> 20.

The unique-selector table has 8 slots and the block-start table 10 slots, but the reference driver treats a count that reaches the
array size as fatal, so in practice a list may use at most 7 unique selectors and 9 indirect blocks; a firmware list needing more
cannot be loaded.

## 9. Memory management

### 9.1 Address spaces

- **GPU physical ("MC") space**, 40 bits. VRAM sits at the base given by `MC_VM_FB_LOCATION`; the GART window is placed by the
  driver in a free range (best fit); its size is 1 GiB on Tonga, Fiji, Carrizo and Stoney (their UVD/VCE engines cannot use
  per-process VMs, so more must be mapped globally) and 256 MiB on Polaris and VegaM.
- **GPU virtual space per VMID**: GPU page size 4 KiB, at most 40 bits (1 TiB). The driver sizes it from system RAM: VM size in
  GiB = the next power of two of clamp(3 × RAM in GiB, 64, 1024); the page count (`max_pfn`) is that size << 18. Two-level table
  (`num_level` 1): one page directory (the root, PDB0) whose entries point at page tables. With the default parameters the block size
  works out to 10 bits on every GFX8 configuration, so each page table has 1024 entries and maps 4 MiB, and the directory has
  `max_pfn` / 1024 entries (16384 for 64 GiB). Fragment size 9 (the hardware can use 2 MiB "fragments" inside the 4 KiB tables).
  A reserved hole at the bottom (64 KiB) and top is kept unmapped. (`amdgpu_vm_adjust_size(adev, 64, 9, 1, 40)` in `gmc_v8_0.c`;
  `amdgpu_vm.c`.)
- 16 VMIDs. VMID 0: system (GART, single-level). 1 to 7: graphics and kernel-scheduled compute clients. 8 to 15: reserved for the
  compute scheduler (KFD).

### 9.2 Enabling the GART and VM contexts

The GART table is a flat array of 8-byte PTEs, one per 4 KiB page of the GART window, allocated in VRAM.

1. `MC_VM_MX_L1_TLB_CNTL`: `ENABLE_L1_TLB` = 1, `ENABLE_L1_FRAGMENT_PROCESSING` = 1, `SYSTEM_ACCESS_MODE` = 3,
   `ENABLE_ADVANCED_DRIVER_MODEL` = 1, `SYSTEM_APERTURE_UNMAPPED_ACCESS` = 0.
2. `VM_L2_CNTL`: `ENABLE_L2_CACHE` = 1, `ENABLE_L2_FRAGMENT_PROCESSING` = 1, `ENABLE_L2_PTE_CACHE_LRU_UPDATE_BY_WRITE` = 1,
   `ENABLE_L2_PDE0_CACHE_LRU_UPDATE_BY_WRITE` = 1, `EFFECTIVE_L2_QUEUE_SIZE` = 7, `CONTEXT1_IDENTITY_ACCESS_MODE` = 1,
   `ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY` = 1.
3. `VM_L2_CNTL2`: `INVALIDATE_ALL_L1_TLBS` = 1, `INVALIDATE_L2_CACHE` = 1.
4. `VM_L2_CNTL3`: `L2_CACHE_BIGK_ASSOCIATIVITY` = 1, `BANK_SELECT` = fragment size (9), `L2_CACHE_BIGK_FRAGMENT_SIZE` = fragment size.
5. `VM_L2_CNTL4`: clear all twelve `VMC_TAP_CONTEXT{0,1}_{PDE,PTE}_REQUEST_{PHYSICAL,SHARED,SNOOP}` fields.
6. Context 0: `VM_CONTEXT0_PAGE_TABLE_START_ADDR` = GART start >> 12; `VM_CONTEXT0_PAGE_TABLE_END_ADDR` = GART end >> 12;
   `VM_CONTEXT0_PAGE_TABLE_BASE_ADDR` = table address >> 12; `VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR` = dummy page >> 12;
   `VM_CONTEXT0_CNTL2` = 0; `VM_CONTEXT0_CNTL`: `ENABLE_CONTEXT` = 1, `PAGE_TABLE_DEPTH` = 0,
   `RANGE_PROTECTION_FAULT_ENABLE_DEFAULT` = 1.
7. `VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR` = 0; `..._HIGH_ADDR` = 0; `VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET` = 0.
8. Contexts 1 to 15 share the "context 1" control registers: `VM_CONTEXT1_PAGE_TABLE_START_ADDR` = 0;
   `VM_CONTEXT1_PAGE_TABLE_END_ADDR` = (number of GPU pages in a VM) - 1; every page-table base
   (`VM_CONTEXT0_PAGE_TABLE_BASE_ADDR + n` for n = 1..7, `VM_CONTEXT8_PAGE_TABLE_BASE_ADDR + n - 8` for n = 8..15) = GART table
   address >> 12 as a safe default; `VM_CONTEXT1_PROTECTION_FAULT_DEFAULT_ADDR` = dummy page >> 12; `VM_CONTEXT1_CNTL2` = 4;
   `VM_CONTEXT1_CNTL`: `ENABLE_CONTEXT` = 1, `PAGE_TABLE_DEPTH` = 1, the seven `*_PROTECTION_FAULT_ENABLE_DEFAULT` bits (range, dummy
   page, PDE0, valid, read, write, execute) = 1, `PAGE_TABLE_BLOCK_SIZE` = block size - 9 (1 with the default 10-bit block size,
   section 9.1).
9. Flush VMID 0: `VM_INVALIDATE_REQUEST` = 1.

### 9.3 PTE and PDE format (64-bit, little-endian)

| Bits | Field |
|---|---|
| 0 | Valid |
| 1 | System (page is system memory, not VRAM) |
| 2 | Snooped (cacheable system memory) |
| 4 | Executable |
| 5 | Readable |
| 6 | Writeable |
| 11:7 | Fragment: log2 of the number of contiguous, equally mapped 4 KiB pages this entry is part of |
| 39:12 | Physical page frame (GPU physical address >> 12); the address must have bits 63:40 and 11:0 clear |
| 51 | PRT (sparse: an access does not fault; reads return 0) |

A PDE is the page table's address with the Valid bit. GART entries are written Valid | Executable plus System/Snooped/Readable/
Writeable as appropriate for the page. For user mappings the Executable bit follows the mapping's flag and PRT is cleared.

### 9.4 TLB flush and page-directory switch

- Immediate: `VM_INVALIDATE_REQUEST` = 1 << vmid (a bit mask; several VMIDs can be flushed at once). To flush by process: build the
  mask from VMIDs 1..15 whose `ATC_VMID0_PASID_MAPPING + vmid` has `VALID` set and a matching PASID, write it, then read
  `VM_INVALIDATE_RESPONSE`.
- From a ring, when a job runs under a VMID whose page directory changed: write the VMID's page-table base register with
  directory address >> 12, then `VM_INVALIDATE_REQUEST` = 1 << vmid (two register writes from the ring), then wait:
  on PM4 rings a `WAIT_REG_MEM` on `VM_INVALIDATE_REQUEST` with function "always", reference 0, mask 0, poll interval 0x20 (acts as a
  delay), followed on the graphics ring by `PFP_SYNC_ME` (0x42, body 0) so the PFP does not read ahead with stale mappings; on SDMA
  rings a `POLL_REGMEM` on `VM_INVALIDATE_REQUEST << 2` with function 0, reference 0, mask 0, retry count 0xFFF, interval 10.
- PASID of a VMID, for fault reports: write the PASID to `IH_VMID_0_LUT + vmid` (from the ring).

### 9.5 Sparse (PRT) support

Enabling: in `VM_PRT_CNTL` set `CB_DISABLE_READ_FAULT_ON_UNMAPPED_ACCESS`, `CB_DISABLE_WRITE_FAULT_ON_UNMAPPED_ACCESS`,
`TC_DISABLE_READ_FAULT_ON_UNMAPPED_ACCESS`, `TC_DISABLE_WRITE_FAULT_ON_UNMAPPED_ACCESS`, `L2_CACHE_STORE_INVALID_ENTRIES`,
`L1_TLB_STORE_INVALID_ENTRIES` and `MASK_PDE0_FAULT`, and program the four apertures: `VM_PRT_APERTURE0..3_LOW_ADDR` = reserved
bottom of the address space >> 12, `VM_PRT_APERTURE0..3_HIGH_ADDR` = (pages in a VM) - (reserved top >> 12). Disabling: clear the
seven fields, LOW = 0x0FFFFFFF, HIGH = 0. While PRT is enabled the hardware cannot report faults on unmapped accesses for any
context (the setting is global), so fault reporting is lost for all clients.
Not available to user space on Carrizo, Stoney (Mesa); Fiji has a render-to-sparse fault bug (section 16).

### 9.6 Faults

Interrupt sources 146 (page invalid) and 147 (memory protection). Handler: read `VM_CONTEXT1_PROTECTION_FAULT_ADDR` (page number),
`VM_CONTEXT1_PROTECTION_FAULT_STATUS`, `VM_CONTEXT1_PROTECTION_FAULT_MCCLIENT` (four ASCII characters naming the client block), then
acknowledge by setting bit 0 of `VM_CONTEXT1_CNTL2`. Status fields (protections, VMID, read/write, client ID) are in KernelRegisters.
The interrupt enables are the `*_PROTECTION_FAULT_ENABLE_INTERRUPT` bits of `VM_CONTEXT0_CNTL` and `VM_CONTEXT1_CNTL`.

### 9.7 Surface layout (tiling)

GFX8 uses the legacy tiling scheme of GFX6/GFX7: a surface names a *tile mode index* (0 to 31, into `GB_TILE_MODE*`) and, for
macro-tiled modes, a *macro tile mode index* (0 to 15, into `GB_MACROTILE_MODE*`). The tables the kernel programs are the contract:
user space reads them back and computes layouts with the same parameters (Mesa does this with addrlib, `ciaddrlib.cpp`).

- Micro tile: 8 x 8 pixels. Array modes: linear general, linear aligned, 1D tiled (micro tiles in raster order), 2D/3D tiled
  (micro tiles distributed over pipes and banks), thick variants for volume textures, PRT variants.
- Macro tile size in pixels: width = 8 * bank_width * num_pipes * macro_aspect; height = 8 * bank_height * num_banks / macro_aspect.
- Macro mode index for a macro-tiled surface: tile_bytes_1x = bpp * 64 * thickness / 8. For depth-sample-order tile modes
  tile_split = the mode's `TILE_SPLIT` bytes; otherwise tile_split = max(256, sample_split * tile_bytes_1x) where sample_split comes
  from the mode's `SAMPLE_SPLIT`. tile_split is clamped to the memory row size. tile_bytes = min(tile_split, samples *
  tile_bytes_1x) (for FMASK: min(tile_split, tile_bytes_1x)), at least 64. Index = log2(tile_bytes / 64); PRT modes add 8.
- The pipe configuration (`PIPE_CONFIG`) of the chip's modes is P2 (Topaz, Carrizo, Stoney), P4_16x16 (Polaris 11/12), P8_32x32_16x16
  (Tonga, Polaris 10) or P16_32x32_16x16 (Fiji, VegaM); see the tile tables.

The full pixel-to-address computation (pipe and bank equations for every pipe configuration including the P2, P4_16x16,
P8_32x32_16x16 and P16_32x32_16x16 used here, micro-tile element order, macro-tile layout, bank and pipe swizzle, HTILE, CMASK and
FMASK sizes) is given in [SouthernSeaIslands.md](SouthernSeaIslands.md) sections 9.8 to 9.10. It applies unchanged to GFX8:
addrlib serves GFX7 and GFX8 with the same class (`CiLib`, derived from the GFX6 `SiLib`), and the GFX8 differences are only the
following (`ciaddrlib.cpp`, all enabled by its "Volcanic Islands" setting):

- Fallback pipe count before the tile tables are read (addrlib then takes the real value from the tile-mode table): Topaz 2,
  Tonga and Polaris 10 8, Fiji 16, Polaris 11/12 4, VegaM 16, Carrizo and Stoney 2.
- DCC sizing (`HwlComputeDccInfo`), macro-tiled surfaces only: 1 DCC byte per 256 bytes of surface; DCC base alignment = banks ×
  pipes × pipe-interleave bytes; if the size is not a multiple of that, it is rounded up to pipes × interleave, and the levels are
  not separately compressible. For MSAA surfaces whose samples are split over several tile splits (samples per split =
  `TILE_SPLIT` bytes / (bpp × 64 / 8) < samples), the fast-clearable part is the first split's share, set to 0 (no DCC fast clear)
  when that share is not a multiple of pipes × interleave.
- MSAA DCC padding (`HwlPadDimensions`): for a DCC-compatible macro-tiled MSAA base level with more than one tile split, the pitch is
  increased until the bytes of one split (pitch × height × bpp × samples per split / 8) are a multiple of pipes × interleave × 256.
- Fiji only (`dccPipeWorkaround`): a base level that falls back to `PRT_TILED_THIN1` and was marked DCC-unsupported gets its pitch
  alignment raised to 256 and DCC re-allowed (DCC does not work when the pipe configuration switches to P4).
- Metadata base alignment (`HwlComputeMaxMetaBaseAlignments`): the GFX6/7 value multiplied by the largest bank count of the
  macro-tiled modes.
- Texture-compatible HTILE and CMASK addressing: the TC reads metadata at an address computed from the data address
  (`HwlComputeMetadataNibbleAddress`), in nibbles. With I = log2(pipe-interleave bytes), P = log2(pipes), B = log2(banks),
  M = metadata bits per block (32 for HTILE, 4 for CMASK), block = 64 × bpp / 8 bytes, and both bases with their low I+P+B bits
  cleared:
  1. offset = data address - data base + metadata base × block × 8 / M;
  2. bank bits = offset bits [I+P+B-1 : I+P]; pipe bits = offset bits [I+P-1 : I];
  3. remove bits [I+P+B-1 : I] from the offset and divide by the block size: the block index within its bank and pipe;
  4. insert the bank bits into that index at bit position log2(blocks per tile) (blocks per tile = 64 × bpp / 8 × samples per
     split / block; position 0 if that is 0);
  5. metadata address in the pipe = index × 2 × M / 8 (a nibble address);
  6. insert the pipe bits at bit position I + 1; the result is the nibble address (byte = nibble >> 1; for CMASK the odd nibble is
     bits 7:4).
  ciaddrlib only answers this query for GFX8 surfaces flagged texture-compatible.

GFX8 additions on top of GFX7 surfaces: DCC (delta colour compression) metadata for colour targets (`CB_COLOR0_DCC_BASE`,
`CB_COLOR0_DCC_CONTROL`, `CB_DCC_CONTROL`), and texture-compatible HTILE for depth (not on Tonga/Topaz, section 16). Register
programming for both: [VolcanicIslandsPolaris.Descriptors.md](VolcanicIslandsPolaris.Descriptors.md) section 6.

## 10. Command submission

### 10.1 Rings

| Ring | Engine | Count | Packet format | Pointer units | Wake-up |
|---|---|---|---|---|---|
| Graphics | CP (PFP/ME/CE), "ME 0" | 1 | PM4 | dwords | doorbell 0x20 (Topaz: `CP_RB0_WPTR` register) |
| Compute | MEC1/MEC2 pipes and queues | up to 8 | PM4 | dwords | doorbells 0x10 to 0x17 |
| KIQ | one MEC queue reserved for the kernel | 1 | PM4 | dwords | doorbell 0x00 |
| SDMA | SDMA0, SDMA1 | 2 (Stoney 1) | SDMA packets | bytes in registers (dword index << 2) | doorbells 0x1E0, 0x1E1 |

Ring buffers are power-of-two sized, in GPU-visible memory mapped through VMID 0, and are consumed in place. The driver writes
packets, pads to the ring's alignment with NOPs, then publishes the write pointer. The read pointer is written back by the hardware
to a memory slot the driver gave it. All rings execute *indirect buffers* (IBs): user command streams in a client's VM, called
from the ring with the client's VMID.

Compute ring to queue assignment: MEC count is 2 (1 on Topaz and Stoney), 4 pipes per MEC, 8 queues per pipe. The kernel uses only
MEC1 for its own compute rings, spreading up to 8 rings over the pipes (one queue per pipe first when more than one pipe exists);
remaining queues belong to the compute scheduler. The KIQ takes the highest free queue with queue number 0 (searched downwards from
the last MEC, skipping pipes 2 and 3 of MEC2).

### 10.2 PM4 packets

Header word:

| Type | Bits 31:30 | Layout |
|---|---|---|
| 0 | 0 | bits 15:0 register dword index, bits 29:16 count - 1; body = register values (rarely used) |
| 2 | 2 | 0x80000000: one-word filler |
| 3 | 3 | bits 15:8 opcode, bits 29:16 body word count - 1, bit 0 predicate, bit 1 "compute shader" (set for packets that address the compute state on the graphics ring or any compute ring) |

Padding on the graphics and compute rings is the type-3 NOP with the maximum count field (header 0xFFFF1000), which the CP treats as
a one-word NOP. The reference driver pads every submission on the graphics, compute and KIQ rings so that the write pointer is a
multiple of 256 dwords (alignment mask 0xFF, `gfx_v8_0.c`; `gfx_v7_0.c` uses the same value for GFX7). No source states that the
hardware requires it, and the other evidence points to a driver convention: the older `radeon` driver runs the same command
processor generation (GFX7, `cik.c`) with 16-dword alignment, Mesa pads GFX and compute IBs only to 8 dwords, and the kernel
reports a 32-byte IB start and size alignment for these rings to user space. A driver that pads to 256 dwords is safe; whether a
smaller ring alignment (16 dwords, as `radeon` uses on GFX7) also works on GFX8 needs a hardware test (section 19).

Opcodes and body fields are in [VolcanicIslandsPolaris.Commands.md](VolcanicIslandsPolaris.Commands.md). The state-setting packets
take a register offset relative to the start of their range:

| Packet | Opcode | Range (byte offsets) | Base (dword index) |
|---|---|---|---|
| `SET_CONFIG_REG` | 0x68 | 0x8000 to 0xAFFF | 0x2000 |
| `SET_CONTEXT_REG` | 0x69 | 0x28000 to 0x29FFF | 0xA000 |
| `SET_SH_REG` | 0x76 | 0xB000 to 0xBFFF | 0x2C00 |
| `SET_UCONFIG_REG` | 0x79 | 0x30000 to 0x3FFFF | 0xC000 |

Body: first word = (register dword index - base), followed by one value per consecutive register.

`SET_UCONFIG_REG_INDEX` (0x7A) is not a GFX8 packet: Mesa uses it only on GFX9 and later (and there only with ME firmware 26 or
newer; `sid.h`, `ac_cmdbuf.h`). On GFX8 user-config registers are written with plain `SET_UCONFIG_REG`. Mesa (radeonsi and RADV)
nevertheless puts an index value in bits 31:28 of the offset word of the GFX7 and GFX8 `SET_UCONFIG_REG` that writes
`VGT_PRIMITIVE_TYPE` (index 1); its other index uses (2 for `VGT_INDEX_TYPE`, 4 for `IA_MULTI_VGT_PARAM`) are GFX9 only. On GFX8
the index type is set with the `INDEX_TYPE` packet (0x2A) and the instance count with `NUM_INSTANCES` (0x2F), not by register.
Whether the GFX8 CP reads or ignores bits 31:28 of `SET_UCONFIG_REG` is not stated anywhere; the register offset only needs bits
15:0, so writing 0 there is the conservative choice (hardware test in section 19).
Context registers are per hardware context (8 contexts; the CP rolls to a new one when context state changes between draws);
SH and UCONFIG registers are not.

### 10.3 Executing an indirect buffer

Graphics ring, per job, in this order:

1. If the job needs it, a conditional-execution guard (`COND_EXEC`, 0x22, 4 body words: address low, address high, 0, number of
   following dwords to skip when the dword at the address is 0) used for preemption under SR-IOV.
2. If the VMID or its page directory changed: the VM flush of section 9.4, preceded by a pipeline sync (section 10.4).
3. If the previous job belonged to another context, or this is the first: `EVENT_WRITE` `VS_PARTIAL_FLUSH` (event 0xF, index 4) and
   `EVENT_WRITE` `VGT_FLUSH` (event 0x24, index 0), then `CONTEXT_CONTROL` (0x28, 2 body words). The flush events are emitted only on a
   context switch. First body word: 0x80000000 (load enable; without it the packet does nothing) OR'ed, on a context switch, with
   0x8001 (load global config and global user config), 0x01000000 (load compute SH registers), 0x10002 (load per-context state and
   graphics SH registers), and 0x10000000 (load CE RAM) when the job carries a preamble; without a context switch only 0x10000000 is
   added, and only for the first job that carries a preamble. Second body word: 0. Under SR-IOV the CE metadata packet (section
   10.9) precedes it.
4. For a constant-engine IB: `INDIRECT_BUFFER_CONST` (0x33); for a draw-engine IB: `INDIRECT_BUFFER` (0x3F). Three body words:
   address low (bits 31:2), address high (16 bits), control = length in dwords (bits 19:0) | VMID << 24. Under SR-IOV with a
   preemptible IB, bit 21 (`PRE_ENB`) is set and the DE metadata packet (section 10.9) is emitted first.
5. `SWITCH_BUFFER` (0x8B, body 0) twice after the IBs (the CE/DE double buffering needs both) when CE is used.
6. The fence (section 10.4).

Compute rings: when the job asks for it, first reset the wave-ID counters of the ME and GDS for this pipe by writing
`GDS_COMPUTE_MAX_WAVE_ID` (with `SET_CONFIG_REG`) to the value the register had at driver start; then `INDIRECT_BUFFER` with
control = length | VMID << 24 | bit 23 (`INDIRECT_BUFFER_VALID`). At start the driver also records the GDS size from
`GDS_VMID0_SIZE`; the GWS has 64 entries and the OA 16.

### 10.4 Ring-level operations

**Fence (graphics ring)**: two `EVENT_WRITE_EOP` packets (0x47, 5 body words each). The first is a dummy that only flushes caches
and writes sequence - 1 with no interrupt (a hardware requirement on GFX8: the cache flush must complete before the real
timestamp); the second writes the real sequence number and may raise the interrupt.

| Word | Content |
|---|---|
| 1 | event type `CACHE_FLUSH_AND_INV_TS_EVENT` (0x14) \| event index 5 << 8 \| `EOP_TCL1_ACTION_EN` \| `EOP_TC_ACTION_EN` \| `EOP_TC_WB_ACTION_EN` [\| `EOP_EXEC` for the trailing-fence form] |
| 2 | destination address low (bits 31:2) |
| 3 | address high (16 bits) \| `DATA_SEL` << 29 (1 = 32-bit value, 2 = 64-bit value) \| `INT_SEL` << 24 (0 = none, 2 = interrupt after the write is confirmed) |
| 4, 5 | sequence value low, high |

Bit positions in word 1: `EOP_TC_WB_ACTION_EN` bit 15, `EOP_TCL1_ACTION_EN` bit 16, `EOP_TC_ACTION_EN` bit 17, `EOP_EXEC` bit 28;
event type in bits 5:0 and event index in bits 11:8. In word 3, `INT_SEL` occupies bits 26:24 and `DATA_SEL` bits 31:29 (`vid.h`).
Event types used by the kernel: `CS_PARTIAL_FLUSH` 7, `VS_PARTIAL_FLUSH` 0xF, `CACHE_FLUSH_AND_INV_TS_EVENT` 0x14, `VGT_FLUSH` 0x24.

**Fence (compute rings)**: `RELEASE_MEM` (0x49, 6 body words): the same event word; then `DATA_SEL` << 29 | `INT_SEL` << 24;
address low; address high; value low; value high.

**Fence (KIQ)**: `WRITE_DATA` of the sequence to memory (destination 5, write-confirm). When the caller asks for an interrupt, a
second `WRITE_DATA` writes 0x20000000 (`GENERIC2_INT_STATUS`, bit 29) to register `CPC_INT_STATUS` (mm 0x30B5); the driver's
comment calls this "source 178". The current GFX8 driver does not use that interrupt: it registers no handler for source 178 and
enables no generic-2 interrupt, and every KIQ fence it emits is polled in memory (section 14.2). A driver should poll KIQ fences
the same way.

`CPC_INT_STATUS` bits (`gfx_8_0_sh_mask.h`): 12 `CMP_QUERY_STATUS`, 13 `DEQUEUE_REQUEST`, 14 `CP_ECC_ERROR`, 15 `SUA_VIOLATION`,
17 `WRM_POLL_TIMEOUT`, 23 `PRIV_REG`, 24 `OPCODE_ERROR`, 26 `TIME_STAMP`, 27 `RESERVED_BIT_ERROR`, 29 `GENERIC2`, 30 `GENERIC1`,
31 `GENERIC0`.

**`WRITE_DATA`** (0x37): word 1 = control: `DST_SEL` bits 11:8 (0 = register, 5 = memory, 8 = a special metadata target used with
SR-IOV), `ADDR_INCR` bit 16 (1 = do not increment), `WR_CONFIRM` bit 20, `ENGINE_SEL` bits 31:30 (0 = ME, 1 = PFP, 2 = CE);
words 2, 3 = destination (register dword index, or address low/high); then the data. To write one register from a ring: 3 + 1
words: control (graphics ring: PFP engine | confirm; KIQ: no-increment; compute: confirm), register, 0, value.

**Register read through the KIQ**: `COPY_DATA` (0x40, 5 body words): control = source select 0 (register) | destination select
5 << 8 (memory) | bit 20 (confirm); source register; 0; destination address low; high.

**Pipeline sync** (wait for all earlier fences): `WAIT_REG_MEM` (0x3C, 6 body words): control = function 3 (equal) | memory space
(bit 4) | engine PFP (bit 8) on the graphics ring; address low; high; reference = last emitted sequence; mask 0xFFFFFFFF; poll
interval 4.

**`WAIT_REG_MEM` control word**: bits 2:0 function (0 always, 1 <, 2 <=, 3 ==, 4 !=, 5 >=, 6 >), bit 4 memory (1) or register (0),
bits 7:6 operation (0 = wait, 1 = write-wait-write), bit 8 engine (0 ME, 1 PFP).

**HDP flush from a ring** (make CPU writes through the FB aperture visible): `WAIT_REG_MEM` with operation 1, function 3, register
space; `GPU_HDP_FLUSH_REQ`; `GPU_HDP_FLUSH_DONE`; reference = mask = the ring's bit; interval 0x20. The ring's bit: `CP0` for the
graphics ring (use the PFP engine), `CP2` << pipe for MEC1 queues, `CP6` << pipe for MEC2 queues. Direct (no ring): write 1 to
`HDP_MEM_COHERENCY_FLUSH_CNTL` and read it back. HDP read-cache invalidate: write 1 to `HDP_DEBUG0` and read it back.

**Cache flush / memory sync**: graphics ring `SURFACE_SYNC` (0x43, 4 body words): `CP_COHER_CNTL` action bits TCL1 (bit 22) | TC
(bit 23) | SH_KCACHE (bit 27) | SH_ICACHE (bit 29) | TC_WB (bit 18); size 0xFFFFFFFF; base 0; poll interval 0xA. Compute rings
`ACQUIRE_MEM` (0x58, 6 body words): the same action
word, size low 0xFFFFFFFF, size high 0xFF, base low 0, base high 0, interval 0xA.

**GDS partition switch** (when a job uses the global data store): four register writes: `GDS_VMIDn_BASE`, `GDS_VMIDn_SIZE`,
`GDS_GWS_VMIDn` = GWS base | size << 16, `GDS_OA_VMIDn` = (1 << (OA size + OA base)) - (1 << OA base).

**Wave limiting** (throttle a low-priority queue): write `SPI_WCL_PIPE_PERCENT_GFX` = 0x1F to limit (default 0x07FFFFFF) and
`SPI_WCL_PIPE_PERCENT_CS0..3` = 0x1 (default 0x7F) for the compute pipes not exempted.

**Killing the waves of a hung job** ("soft recovery"): `SQ_CMD`: `CMD` = 3, `MODE` = 1, `CHECK_VMID` = 1, `VM_ID` = the job's VMID.

**GPU clock counter**: under a lock, write 1 to `RLC_CAPTURE_GPU_CLOCK_COUNT`, then read `RLC_GPU_CLOCK_COUNT_LSB` and `_MSB`.

### 10.5 Compute queues and the MQD

A queue is described by a 2048-byte MQD (layout `vi_mqd`, KernelRegisters section 15) followed in the same allocation by two
dwords, the dynamic CU mask and the dynamic RB mask (both 0xFFFFFFFF). The MQD mirrors the `CP_MQD_*` and `CP_HQD_*` registers.
Initial content (all other fields 0):

| Field | Value |
|---|---|
| `header` | 0xC0310800 |
| `compute_pipelinestat_enable` | 1 |
| `compute_static_thread_mgmt_se0..3` | 0xFFFFFFFF |
| `compute_misc_reserved` | 3 |
| `dynamic_cu_mask_addr_lo/hi` | address of the mask dwords after the MQD |
| `cp_hqd_eop_base_addr_lo/hi` | EOP buffer address >> 8 (one 4096-byte EOP buffer per queue) |
| `cp_hqd_eop_control` | current register value with `EOP_SIZE` = log2(4096 / 4) - 1 = 9 |
| `cp_mqd_base_addr_lo/hi` | MQD address (low bits 31:2) |
| `cp_mqd_control` | `VMID` = 0 |
| `cp_hqd_pq_base_lo/hi` | ring buffer address >> 8 |
| `cp_hqd_pq_control` | `QUEUE_SIZE` = log2(ring bytes / 4) - 1; `RPTR_BLOCK_SIZE` = log2(4096 / 4) - 1; `UNORD_DISPATCH` = 0; `ROQ_PQ_IB_FLIP` = 0; `PRIV_STATE` = 1; `KMD_QUEUE` = 1 (big-endian hosts: `ENDIAN_SWAP` = 1) |
| `cp_hqd_pq_rptr_report_addr_lo/hi` | read-pointer write-back address (bits 31:2; 16 high bits) |
| `cp_hqd_pq_wptr_poll_addr_lo/hi` | write-pointer shadow address (bits 31:2; 16 high bits) |
| `cp_hqd_pq_doorbell_control` | `DOORBELL_OFFSET` = the queue's doorbell, `DOORBELL_EN` = 1, `DOORBELL_SOURCE` = 0, `DOORBELL_HIT` = 0 |
| `cp_hqd_pq_wptr`, `cp_hqd_pq_rptr` | 0, current `CP_HQD_PQ_RPTR` |
| `cp_hqd_vmid` | 0 |
| `cp_hqd_persistent_state` | current value with `PRELOAD_SIZE` = 0x53 |
| `cp_hqd_ib_control` | `MIN_IB_AVAIL_SIZE` = 3, `MTYPE` = 3 |
| `cp_hqd_iq_timer` | `MTYPE` = 3 |
| `cp_hqd_ctx_save_control` | `MTYPE` = 3 |
| `cp_hqd_quantum` | not for the KIQ: `QUANTUM_EN` = 1, `QUANTUM_SCALE` = 1, `QUANTUM_DURATION` = 10 |
| `cp_hqd_pipe_priority`, `cp_hqd_queue_priority` | compute ring 0 only, and only when more than one compute ring exists: 2 (high) and 15 (maximum); otherwise 0 |
| remaining `cp_hqd_*` (EOP rptr/wptr/events, context-save base/size/offsets, control stack, WG state, IB base, semaphore, error...) | current register values |
| `cp_hqd_active` | 1 for the KIQ only (mapped queues are activated by the CP) |

"Current register value" means read with the queue selected through `SRBM_GFX_CNTL`.

Committing an MQD to the hardware registers directly (needed only for the KIQ itself; other queues are mapped by a KIQ packet),
with the queue selected:
1. Clear `CP_PQ_WPTR_POLL_CNTL.EN`.
2. Write the registers `CP_HQD_VMID` through `CP_HQD_EOP_CONTROL` (consecutive indices) from the corresponding MQD words.
3. Write `CP_HQD_EOP_RPTR`, `CP_HQD_EOP_WPTR` and `CP_HQD_EOP_WPTR_MEM`, **except on Tonga**, where an erratum requires these three
   to be left untouched.
4. Write `CP_HQD_EOP_EVENTS` through `CP_HQD_ERROR`.
5. Write `CP_MQD_BASE_ADDR` through `CP_HQD_ACTIVE` last, so that the queue becomes active only when everything else is in place.

Deactivating a queue directly: with it selected, if `CP_HQD_ACTIVE` bit 0 is set write the request to `CP_HQD_DEQUEUE_REQUEST`
and poll `CP_HQD_ACTIVE` bit 0 until clear (`usec_timeout`); then write 0 to `CP_HQD_DEQUEUE_REQUEST`, `CP_HQD_PQ_RPTR`,
`CP_HQD_PQ_WPTR`. Request values (`amdgpu_amdkfd_gfx_v8.c`, the compute scheduler's names): 0 no action, 1 drain the pipe (let
the dispatched work finish, then stop the queue), 2 reset the waves (kill them). The graphics driver writes 2 before a soft reset;
the compute scheduler uses 1 or 2 and, before either, waits for the queue's instruction queue to be idle (the MEC race workaround
of [VolcanicIslandsPolaris.Kfd.md](VolcanicIslandsPolaris.Kfd.md) section 6).

### 10.6 Kernel interface queue (KIQ)

The KIQ is a compute queue on which the kernel sends queue-management packets to the MEC firmware.

Which queues the kernel takes (`amdgpu_gfx.c`): the number of kernel compute rings is the `num_kcq` module parameter, 8 by
default (values outside 0..8 mean 8). On parts with two MECs, except Polaris 11, the rings are spread over the four pipes of MEC1
(ring i on pipe i % 4, queue i / 4); on Polaris 11 (spreading caused performance regressions), Stoney and Topaz all of them sit on
MEC1 pipe 0, queues 0 to 7. The KIQ takes the highest-numbered free queue bit whose queue is 0 and that is not on MEC2 pipe 2 or 3:
in practice MEC2 pipe 1 queue 0 on two-MEC parts and MEC1 pipe 3 queue 0 on Stoney and Topaz.

Bring-up:
1. `RLC_CP_SCHEDULERS`: replace the low byte by queue | pipe << 3 | me << 5, write; then write again with bit 7 set.
2. Select the queue, initialise its MQD (section 10.5), commit it directly, deselect. On resume after reset: restore the saved MQD,
   zero the ring, commit.

Packets (opcodes 0xA0 to 0xA3):

- `SET_RESOURCES` (0xA0, 7 body words): word 1 = VMID mask (bits 15:0) | unmap latency in 100 ms units << 16 | queue type << 29
  (0 KIQ, 1 HIQ, 4 debug interface queue; the whole word is 0 here); words 2, 3 = 64-bit mask of the queues the kernel owns, bit = (me - 1) * 32 + pipe * 8 + queue; words 4,
  5 = GWS mask; word 6 = OAC mask (16 bits); word 7 = GDS heap base (bits 5:0) and size (bits 16:11). All 0 except the queue mask.
- `MAP_QUEUES` (0xA2, 6 body words): word 1 = queue select (bits 5:4; 0 the slot given in word 2, 1 the firmware chooses), VMID
  (bits 11:8), queue type (bits 23:21; 0 normal compute, 1 debug interface, 2 normal-latency static, 3 low-latency static),
  allocation format (bits 25:24) (VMID and allocation format are defined only in `vid.h`; `kfd_pm4_headers_vi.h` marks those
  bits reserved, and both drivers leave them 0), engine select (bits 28:26; 0 compute, 2 SDMA0, 3 SDMA1), number of queues (bits 31:29): the
  kernel sends queue select 0, queue type 0, engine 0 and number of queues = 1. Word 2 =
  doorbell offset << 2 | queue << 26 | pipe << 29 | ME << 31 where the ME bit is 0 for MEC1 and 1 for MEC2. Words 3, 4 = MQD
  address low, high. Words 5, 6 = write-pointer shadow address low, high.
- `UNMAP_QUEUES` (0xA3, 5 body words): word 1 = action (bits 1:0; 0 preempt with state saved, 1 reset, 2 disable the process's
  queues; 3 is "reserved" in the compute scheduler's `kfd_pm4_headers_vi.h` but "preempt without unmapping" in the graphics
  driver's `vid.h`, and neither driver sends it; the graphics driver uses only 1) | queue select (bits 5:4; 0 the queues named by doorbell offsets, 1 all
  queues of a PASID, 2 all queues, 3 all non-static queues) | engine select (bits 28:26) | number of queues (bits 31:29); word 2 =
  first doorbell offset << 2 (or the PASID in bits 15:0 for queue select 1); words 3 to 5 = further doorbell offsets (0 here).
- `QUERY_STATUS` (0xA4, 6 body words): control (context ID bits 27:0, interrupt select bits 29:28, command bits 31:30); word 2 = PASID (bits
  15:0) or doorbell offset << 2 with engine select in bits 27:25; fence address low, high; fence data low, high. Not used by the graphics driver; the compute
  scheduler uses it as its run-list fence.

The values of these fields and the scheduler-only packets (`MAP_PROCESS` 0xA1, `RUN_LIST` 0xA5) are from the compute scheduler's
GFX8 packet definitions (`kfd_pm4_headers_vi.h`); full layouts in [VolcanicIslandsPolaris.Kfd.md](VolcanicIslandsPolaris.Kfd.md)
section 2.

Mapping all compute queues: one `SET_RESOURCES` followed by one `MAP_QUEUES` per ring, then publish the KIQ write pointer and wait
for the KIQ ring test to pass. Unmapping: one `UNMAP_QUEUES` per ring.

### 10.7 Pointers and doorbells

- Graphics ring: read pointer from the write-back slot; write pointer: store the dword index to the wptr shadow, then write it to
  the doorbell (or `CP_RB0_WPTR` followed by a read-back on Topaz).
- Compute and KIQ rings: store the dword index in the wptr shadow slot (the address given in the MQD), then write it to the
  doorbell.
- A doorbell write is a 32-bit write of the pointer to BAR 2 at 4 * index.
- SDMA: section 13.1.

### 10.8 Ring tests

- Graphics/compute ring: write 0xCAFEDEAD to a scratch register (`SCRATCH_REG0`, dword 0xC040), submit `SET_UCONFIG_REG` writing
  0xDEADBEEF to it, publish, poll up to `usec_timeout` for the new value.
- KIQ: the same with the scratch register written through `SET_UCONFIG_REG`.
- IB test: an IB containing `WRITE_DATA` (destination memory, write-confirm) of 0xDEADBEEF to a slot preset to 0xCAFEDEAD; wait
  for the fence, then compare.

### 10.9 SR-IOV preemption metadata

Under SR-IOV (Tonga and Fiji virtual functions) each context has a context-save area (CSA) page. Before a CE IB a `WRITE_DATA` with
engine CE, destination select 8, write-confirm stores a zeroed `vi_ce_ib_state` at the CE payload offset inside the CSA's
`vi_gfx_meta_data`; before a DE IB a `WRITE_DATA` with engine select 1, destination select 8, write-confirm stores a
`vi_de_ib_state` whose GDS backup address points 4096 bytes after the CSA. The chained-IB variants of the structures are used when
both the CE and PFP feature versions are at least 46. Layouts: KernelRegisters section 15.

## 11. Rendering and compute state

GFX8 keeps the GFX7 pipeline model and register layout, with additions. The complete register list with fields is in
[VolcanicIslandsPolaris.Registers.md](VolcanicIslandsPolaris.Registers.md); shader code is described in
[GcnShaderIsa.md](GcnShaderIsa.md); common concepts (hardware shader stages LS/HS/ES/GS/VS/PS and CS, descriptor formats, HTILE,
CMASK/FMASK) in [SouthernSeaIslands.md](SouthernSeaIslands.md). This section lists what a driver must program and where GFX8
differs.

### 11.1 Register map

| Area | Byte range | Set with | Examples (byte offset) |
|---|---|---|---|
| Config | 0x8000 to 0xAFFF | `SET_CONFIG_REG` (privileged ones only by the kernel) | `SQ_BUF_RSRC_WORD0` 0x8F00 (descriptor field definitions only), `GB_ADDR_CONFIG` 0x98F8, `GB_TILE_MODE0` 0x9910, `GB_MACROTILE_MODE0` 0x9990 |
| Shader | 0xB000 to 0xBFFF | `SET_SH_REG` | `SPI_SHADER_PGM_LO_PS` 0xB020, `_VS` 0xB120, `_GS` 0xB220, `_ES` 0xB320, `_HS` 0xB420, `_LS` 0xB520; `SPI_SHADER_USER_DATA_PS_0` 0xB030; `COMPUTE_DISPATCH_INITIATOR` 0xB800; `COMPUTE_PGM_LO` 0xB830; `COMPUTE_USER_DATA_0` 0xB900 |
| Context | 0x28000 to 0x29FFF | `SET_CONTEXT_REG` | `DB_RENDER_CONTROL` 0x28000, `DB_Z_INFO` 0x28040, `CB_TARGET_MASK` 0x28238, `PA_SC_RASTER_CONFIG` 0x28350, `PA_CL_VPORT_XSCALE` 0x2843C, `CB_BLEND0_CONTROL` 0x28780, `DB_DEPTH_CONTROL` 0x28800, `PA_SU_SC_MODE_CNTL` 0x28814, `VGT_SHADER_STAGES_EN` 0x28B54, `CB_COLOR0_BASE` 0x28C60 |
| User config | 0x30000 to 0x3FFFF | `SET_UCONFIG_REG` | `CP_COHER_CNTL` 0x301F0, `VGT_PRIMITIVE_TYPE` 0x30908, `VGT_INDEX_TYPE` 0x3090C, `VGT_NUM_INDICES` 0x30930, `VGT_NUM_INSTANCES` 0x30934 |

Each shader stage has, at fixed offsets from its `PGM_LO`: `PGM_HI` (+4), `PGM_RSRC1` (+8), `PGM_RSRC2` (+0xC), 16 user-data
registers (+0x10 onward) and, below it, `PGM_RSRC3` (CU enable mask and wave limit). The program address is the shader binary's GPU
virtual address >> 8 (binaries are 256-byte aligned). The 16 user-data registers are loaded into scalar registers s0 to s15 at
shader start and carry descriptor-table pointers and small constants.

### 11.2 Per-context preamble (what user space sets once)

Values Mesa programs at context start on GFX8, in addition to the kernel's clear state (`ac_cmdbuf.c`,
`gfx6_init_graphics_preamble_state`; Mesa treats every GFX7 to GFX10.3 part as having clear state, so its "no clear state"
writes are skipped on GFX8):

- `CONTEXT_CONTROL` enabling load and shadow, then `CLEAR_STATE`.
- `PA_SC_GENERIC_SCISSOR_TL` = `WINDOW_OFFSET_DISABLE`; `PA_SC_GENERIC_SCISSOR_BR` = (16384, 16384) (the clear state does not
  restore these correctly).
- `VGT_HOS_MAX_TESS_LEVEL` = 64.0 (as a float bit pattern).
- `TA_BC_BASE_ADDR` = border-colour table address >> 8; `TA_BC_BASE_ADDR_HI` = address >> 40.
- `PA_SU_LINE_STIPPLE_VALUE` = 0, `PA_SC_LINE_STIPPLE_STATE` = 0 (user-config space).
- `SPI_SHADER_PGM_RSRC3_PS`: `CU_EN` = all CUs, `WAVE_LIMIT` = 0x3F.
- `PA_SC_RASTER_CONFIG` / `_1`: taken from the kernel (section 17) unless the Fiji workaround of section 16 applies.
- `VGT_GS_PER_ES` = 128, `VGT_ES_PER_GS` = 0x40. (`VGT_GS_PER_VS` = 2 and a few other context registers are written only when the
  kernel has no clear state, which never happens on GFX8.)
- `VGT_MAX_VTX_INDX` = 0xFFFFFFFF, `VGT_MIN_VTX_INDX` = 0, `VGT_INDX_OFFSET` = 0.
- `SPI_SHADER_PGM_HI_LS` = the high bits of the 32-bit shader address window.
- `SPI_SHADER_PGM_RSRC3_LS` and `_ES`: `CU_EN` = 0xFFFF, `WAVE_LIMIT` = 0x3F. `SPI_SHADER_PGM_RSRC3_HS`: `WAVE_LIMIT` = 0x3F.
  (`CU_EN` is 16 bits and applies per SE/SH when written with broadcast; Mesa masks out CUs reserved for other uses.)
- `VGT_GS_ONCHIP_CNTL`: `ES_VERTS_PER_SUBGRP` = 64, `GS_PRIMS_PER_SUBGRP` = 4. A fixed preamble value, not per draw: Mesa does not
  use on-chip GS on GFX8, and the register must be non-zero (a zero value is known to hang Bonaire, a GFX7 part).
- `VGT_TESS_DISTRIBUTION` (all GFX8): `ACCUM_ISOLINE` = 32, `ACCUM_TRI` = 11, `ACCUM_QUAD` = 11, `DONUT_SPLIT` = 16; on Fiji and
  Polaris 10 and later additionally `TRAP_SPLIT` = 3 (chosen by benchmarking; Mesa does not say why the older chips omit it).
- `VGT_INSTANCE_STEP_RATE_0` = 1.
- Off-chip tessellation (`ac_fill_tess_info`): each work-group buffer holds 8K dwords; work groups per SE = min(4 × CUs per SA ×
  SAs per SE, 127), or at most 63 on Carrizo and Stoney; `VGT_HS_OFFCHIP_PARAM.OFFCHIP_BUFFERING` = (work groups per SE × SEs) - 1,
  `OFFCHIP_GRANULARITY` = the 8K-dword encoding. The off-chip ring is that many buffers × 32 KiB.
- Guard band: the clip guard band is limited by the 16-bit-per-tile scan converter coordinates as on GFX7.

### 11.3 Draws

All draw packets are type-3 on the graphics ring or in a graphics IB:

| Purpose | Packet | Body |
|---|---|---|
| Index type | `INDEX_TYPE` (0x2A) | 0 = 16-bit, 1 = 32-bit (`VGT_INDEX_TYPE_MODE` enumeration; 8-bit indices are not listed for GFX8) |
| Instance count | `NUM_INSTANCES` (0x2F) | count |
| Primitive type | `SET_UCONFIG_REG` on `VGT_PRIMITIVE_TYPE` (Mesa sets index 1 in bits 31:28 of the offset word, section 10.2) | `VGT_DI_PRIM_TYPE` enumeration |
| Index buffer | `INDEX_BASE` (0x26): address low, high; `INDEX_BUFFER_SIZE` (0x13): index count | used by indirect draws |
| Indexed draw | `DRAW_INDEX_2` (0x27) | max index count; index address low; high; index count; draw initiator |
| Non-indexed draw | `DRAW_INDEX_AUTO` (0x2D) | vertex count; draw initiator (`DI_SRC_SEL_AUTO_INDEX` = 2) |
| Indirect | `SET_BASE` (0x11) with base index 1 then `DRAW_INDIRECT` (0x24) / `DRAW_INDEX_INDIRECT` (0x25) / `..._MULTI` (0x2C, 0x38) | data offset; register offsets of the base-vertex and start-instance user-data registers; (multi: draw-id register, count, count buffer address, stride); initiator |
| Events | `EVENT_WRITE` (0x46) | event type \| event index << 8; index 0 general, 1 ZPASS, 2 sample pipeline stats, 3 sample stream-out stats, 4 partial flushes; some events take an address |

The base vertex and start instance of direct draws are ordinary user-data registers of the vertex-stage shader that the driver
writes with `SET_SH_REG`.

Indirect draw packets (Mesa `sid.h`, `si_state_draw`, RADV `radv_cmd_buffer.c`); "register offset" means an SH register's dword
index minus 0x2C00:

| Packet | Body words |
|---|---|
| `DRAW_INDIRECT` (0x24) | 1 data offset (bytes from the `SET_BASE` index-1 base to the arguments); 2 base-vertex register offset; 3 start-instance register offset; 4 draw initiator (`SOURCE_SELECT` = 2, auto index) |
| `DRAW_INDEX_INDIRECT` (0x25) | the same four words, initiator `SOURCE_SELECT` = 0 (DMA); the index buffer is given before with `INDEX_BASE` and `INDEX_BUFFER_SIZE` |
| `DRAW_INDIRECT_MULTI` (0x2C), `DRAW_INDEX_INDIRECT_MULTI` (0x38) | 1 data offset; 2 base-vertex register offset; 3 start-instance register offset; 4 draw-ID register offset (bits 15:0) \| `COUNT_INDIRECT_ENABLE` (bit 30: read the draw count from memory) \| `DRAW_INDEX_ENABLE` (bit 31: write the draw index into the draw-ID register); 5 maximum draw count; 6, 7 count buffer address low, high (used with `COUNT_INDIRECT_ENABLE`); 8 stride between argument records in bytes; 9 draw initiator |

Argument records in memory are those of the graphics APIs: non-indexed vertex count, instance count, first vertex, first
instance; indexed index count, instance count, first index, vertex offset, first instance. The multi-draw packets need recent
firmware on GFX8: Mesa uses them on Polaris 10 and later always, and on the other GFX8 parts only with PFP firmware version >= 121
and ME firmware >= 87 (`has_draw_indirect_multi`); otherwise it loops over single indirect draws.

State a draw depends on, by block (all in Registers): viewport and scissor (`PA_CL_VPORT_*`, `PA_SC_VPORT_SCISSOR_*`,
`PA_SC_SCREEN_SCISSOR_*`), rasteriser (`PA_SU_SC_MODE_CNTL`, `PA_SU_POINT_SIZE`, `PA_SU_LINE_CNTL`, `PA_SC_MODE_CNTL_0/1`,
`PA_SC_AA_CONFIG`, `PA_SC_AA_MASK_*`, sample locations `PA_SC_AA_SAMPLE_LOCS_PIXEL_*`, `PA_SC_CENTROID_PRIORITY_*`), clipping
(`PA_CL_CLIP_CNTL`, `PA_CL_VS_OUT_CNTL`, `PA_CL_VTE_CNTL`, guard bands), depth/stencil (`DB_DEPTH_CONTROL`, `DB_STENCIL_CONTROL`,
`DB_STENCILREFMASK*`, `DB_RENDER_CONTROL`, `DB_RENDER_OVERRIDE*`, `DB_SHADER_CONTROL`, `DB_COUNT_CONTROL`, `DB_EQAA`,
`DB_ALPHA_TO_MASK`), depth target (`DB_Z_INFO`, `DB_STENCIL_INFO`, `DB_DEPTH_INFO`, `DB_Z_READ_BASE`, `DB_Z_WRITE_BASE`,
`DB_STENCIL_READ_BASE`, `DB_STENCIL_WRITE_BASE`, `DB_DEPTH_VIEW`, `DB_DEPTH_SIZE`, `DB_DEPTH_SLICE`, `DB_HTILE_DATA_BASE`,
`DB_HTILE_SURFACE`, `DB_PRELOAD_CONTROL`, clear values), colour targets (`CB_COLORn_BASE`, `_PITCH`, `_SLICE`, `_VIEW`, `_INFO`,
`_ATTRIB`, `_DCC_CONTROL`, `_CMASK`, `_CMASK_SLICE`, `_FMASK`, `_FMASK_SLICE`, `_CLEAR_WORD0/1`, `_DCC_BASE`; n = 0..7 at a stride of
0x3C bytes from 0x28C60), blending (`CB_BLENDn_CONTROL`, `CB_BLEND_RED..ALPHA`, `CB_COLOR_CONTROL`, `CB_TARGET_MASK`, `CB_SHADER_MASK`,
`SX_MRT0_BLEND_OPT` and friends on Stoney for RB+), shader interface (`SPI_VS_OUT_CONFIG`, `SPI_PS_INPUT_CNTL_n`, `SPI_PS_IN_CONTROL`,
`SPI_PS_INPUT_ENA/ADDR`, `SPI_BARYC_CNTL`, `SPI_INTERP_CONTROL_0`, `SPI_SHADER_POS_FORMAT`, `SPI_SHADER_Z_FORMAT`,
`SPI_SHADER_COL_FORMAT`), geometry pipeline (`VGT_SHADER_STAGES_EN`, `VGT_GS_MODE`, `VGT_GS_OUT_PRIM_TYPE`, `VGT_GS_INSTANCE_CNT`,
`VGT_GS_MAX_VERT_OUT`, `VGT_GSVS_RING_*`, `VGT_ESGS_RING_*`, `VGT_LS_HS_CONFIG`, `VGT_TF_PARAM`, `VGT_HOS_MAX/MIN_TESS_LEVEL`,
`VGT_PRIMITIVEID_EN`, `VGT_REUSE_OFF`, `VGT_VTX_CNT_EN`, `VGT_MULTI_PRIM_IB_RESET_*`), stream-out (`VGT_STRMOUT_CONFIG`,
`VGT_STRMOUT_BUFFER_CONFIG`, `VGT_STRMOUT_BUFFER_SIZE_n`, `VGT_STRMOUT_VTX_STRIDE_n`, with `STRMOUT_BUFFER_UPDATE`, 0x34).

Addresses of colour, depth, HTILE, CMASK, FMASK and DCC surfaces are written as GPU virtual address >> 8, with the tile-swizzle
bits OR'ed into the low bits of the base for 2D-tiled surfaces as on GFX7. Texture and buffer descriptors (`SQ_IMG_RSRC_WORD0..7`,
`SQ_BUF_RSRC_WORD0..3`, `SQ_IMG_SAMP_WORD0..3` field layouts at 0x8F00 to 0x8F3C in Registers) live in memory tables the shaders load
from; on GFX8 the image descriptor's word 7 holds the DCC (or texture-compatible HTILE) metadata address >> 8, and word 6 the
enable bit `COMPRESSION_EN` (bit 21) and `ALPHA_IS_ON_MSB` (bit 22). Word 5 holds only the array range. How to fill every word,
the format tables, the DCC/CMASK/HTILE register settings and the barrier rules are in
[VolcanicIslandsPolaris.Descriptors.md](VolcanicIslandsPolaris.Descriptors.md).

### 11.4 Compute

Shader state (field positions from Mesa's `gfx8.json`; units from radeonsi and RADV):

| Register | Fields |
|---|---|
| `COMPUTE_PGM_LO/HI` | shader address >> 8 |
| `COMPUTE_PGM_RSRC1` | `VGPRS` 5:0 = (VGPRs - 1) / 4; `SGPRS` 9:6 = (SGPRs - 1) / 8; `PRIORITY` 11:10; `FLOAT_MODE` 19:12; `PRIV` 20; `DX10_CLAMP` 21; `DEBUG_MODE` 22; `IEEE_MODE` 23; `BULKY` 24; `CDBG_USER` 25 |
| `COMPUTE_PGM_RSRC2` | `SCRATCH_EN` 0; `USER_SGPR` 5:1 (count of user-data SGPRs loaded); `TRAP_PRESENT` 6; `TGID_X/Y/Z_EN` 7..9; `TG_SIZE_EN` 10; `TIDIG_COMP_CNT` 12:11 (how many thread-ID components are loaded into VGPRs: 0 X, 1 XY, 2 XYZ); `EXCP_EN_MSB` 14:13; `LDS_SIZE` 23:15 in 512-byte units (128 dwords); `EXCP_EN` 30:24 |
| `COMPUTE_NUM_THREAD_X/Y/Z` | `NUM_THREAD_FULL` 15:0 (threads per group in that dimension), `NUM_THREAD_PARTIAL` 31:16 (size of a partial last group, used with `PARTIAL_TG_EN`) |
| `COMPUTE_START_X/Y/Z` | first group ID |
| `COMPUTE_RESOURCE_LIMITS` | `WAVES_PER_SH` 9:0 (0 = no limit), `TG_PER_CU` 15:12, `LOCK_THRESHOLD` 21:16, `SIMD_DEST_CNTL` 22, `FORCE_SIMD_DIST` 23, `CU_GROUP_COUNT` 26:24 |
| `COMPUTE_STATIC_THREAD_MGMT_SE0..3` | CU enable masks per SE (SE2 and SE3 used by the 4-SE chips) |
| `COMPUTE_TMPRING_SIZE` | `WAVES` 11:0 (scratch waves), `WAVESIZE` 24:12 (scratch bytes per wave in 1024-byte units) |
| `COMPUTE_USER_DATA_0..15` | loaded into s0..s15 |

Dispatch: `DISPATCH_DIRECT` (0x15): group counts X, Y, Z, then the dispatch initiator `COMPUTE_DISPATCH_INITIATOR`:
`COMPUTE_SHADER_EN` 0, `PARTIAL_TG_EN` 1, `FORCE_START_AT_000` 2, `ORDERED_APPEND_ENBL` 3, `ORDERED_APPEND_MODE` 4,
`USE_THREAD_DIMENSIONS` 5 (the counts are threads, not groups; see section 16.3), `ORDER_MODE` 6, `DISPATCH_CACHE_CNTL` 9:7,
`SCALAR_L1_INV_VOL` 10, `VECTOR_L1_INV_VOL` 11, `DATA_ATC` 12, `RESTORE` 14. `DISPATCH_INDIRECT` (0x16): on a compute ring the body
is the argument buffer address low, high and the initiator; on the graphics ring it is a data offset (relative to `SET_BASE`
index 1) and the initiator. All compute packets in a graphics-ring IB must have header bit 1 set.

### 11.5 Clears, copies and resolves the hardware helps with

- `DMA_DATA` (0x50, 6 body words): CP memory copy/fill, the form Mesa uses from GFX7 on (`CP_DMA`, 0x41, is still in the GFX8
  packet database but Mesa uses it only on GFX6). Words (`pkt3.json` `DMA_DATA_WORD0_cik`, `CP_DMA_COMMAND`):
  1. control: `ENGINE` bit 0 (0 ME, 1 PFP), `SRC_CACHE_POLICY` 14:13, `DST_SEL` 21:20 (0 address, 1 GDS, 3 address through L2),
     `DST_CACHE_POLICY` 26:25, `SRC_SEL` 30:29 (0 address, 1 GDS, 2 immediate data, 3 address through L2), `CP_SYNC` 31 (wait for
     the copy before continuing);
  2. source address low, or the 32-bit fill value;
  3. source address high;
  4. destination address low;
  5. destination address high;
  6. command: `BYTE_COUNT` 20:0, `DISABLE_WR_CONFIRM` 21, `SRC_SWAP` 23:22, `DST_SWAP` 25:24, `SAS` 26 and `DAS` 27 (source and
     destination address space: 0 memory, 1 register/GDS), `SAIC` 28 and `DAIC` 29 (do not increment the source / destination
     address), `RAW_WAIT` 30 (wait for earlier writes before reading).
  Used for small buffer copies and clears and as a synchronisation point. For the GFX8 restrictions (no prefetch use, alignment,
  unbacked sparse pages) see section 16.3.
- Fast colour clear through CMASK/DCC with the clear colour in `CB_COLORn_CLEAR_WORD0/1`; eliminate-fast-clear, FMASK decompress and
  DCC decompress passes selected with `CB_COLOR_CONTROL.MODE`; depth/stencil decompress and resummarise through
  `DB_RENDER_CONTROL` bits; HTILE clears through `DB_RENDER_CONTROL.DEPTH_CLEAR_ENABLE`/`STENCIL_CLEAR_ENABLE` and
  `DB_DEPTH_CLEAR`/`DB_STENCIL_CLEAR`.

### 11.6 Limits and capabilities by chip (from Mesa)

| Property | Value on GFX8 |
|---|---|
| SGPR allocation | 16 to 102 in steps of 16 per wave (800 physical SGPRs per SIMD); Tonga and Topaz must always allocate 96 (section 16) |
| Waves per SIMD | 10; Polaris and VegaM 8 |
| RB+ (reduced blend state on small formats) | Stoney only |
| ETC2 texture formats in hardware | Stoney only |
| DCC | all GFX8 |
| Texture-compatible HTILE | all but Tonga and Topaz, with the Z-clear restriction of section 16 |
| Sparse (PRT) resources | all but Carrizo and Stoney |
| Out-of-order rasterisation, distributed tessellation | chips with at least 2 shader engines |
| `LOAD_CONTEXT_REG` for stream-out/query state | ME firmware feature version >= 41 |
| Shader trap handler (`SPI_SHADER_TBA_*`, `TMA`) | available |
| LDS banks | 32; Stoney 16 |
| L2 cache per TCC (memory channel) block | 64 KiB on Tonga and Stoney; 128 KiB on Topaz, Carrizo, Fiji, Polaris 12 and VegaM; 256 KiB on Polaris 10 and 11 (Mesa's table; the kernel does not report it) |
| Vector L1 (TCP) per CU | 16 KiB (Mesa) |

## 12. Display

The display controllers (DCE 10 on Tonga and Fiji, DCE 11.0 on Carrizo and Stoney, DCE 11.2 on Polaris, DCE 11.22 on VegaM; none on
Topaz) are described in [DisplayCore.md](DisplayCore.md), and the BIOS tables that describe connectors, encoders and PLLs in
[AtomBios.md](AtomBios.md). What the blocks in this document need from the display side:

- VGA must be released before the memory controller is reprogrammed: `VGA_HDP_CONTROL.VGA_MEMORY_DISABLE` = 1 and
  `VGA_RENDER_CONTROL.VGA_VSTATUS_CNTL` = 0 (section 7.2), and the two `DxVGA_CONTROL` mode-enable bits cleared before reading a
  disabled ROM (section 7.0).
- `DMIF_ADDR_CALC` receives the same value as `GB_ADDR_CONFIG` so the display memory interface decodes tiled scan-out surfaces the
  same way; scan-out surfaces use tile modes from the same tables (linear aligned or the 2D "display" modes).
- Display interrupts (vertical blank, page-flip, hot-plug) arrive through the IH ring with the source IDs listed in KernelRegisters
  section 13 (for example V-update sources 7, 9, 11, 13, 15, 17 for controllers 1 to 6; vertical interrupts 19 to 24; hot-plug 42).

## 13. Video and other engines

### 13.1 SDMA ring and packets

Two identical engines (one on Stoney); the second engine's registers are at the first's dword index + 0x200. Each has one kernel
("GFX") ring. Register pointers (`SDMA0_GFX_RB_RPTR`, `_WPTR`) hold byte offsets (dword index << 2); the doorbell also receives
index << 2. Submissions are padded with NOPs to a multiple of 16 dwords.

Header word: bits 7:0 opcode, bits 15:8 sub-opcode, upper bits packet-specific. Every packet's layout is in
[VolcanicIslandsPolaris.Commands.md](VolcanicIslandsPolaris.Commands.md) section 3. Opcodes: 0 NOP, 1 COPY, 2 WRITE, 4 INDIRECT,
5 FENCE, 6 TRAP, 7 SEMAPHORE, 8 POLL_REGMEM, 9 COND_EXEC, 10 ATOMIC, 11 CONST_FILL, 12 GEN_PTEPDE, 13 TIMESTAMP, 14 SRBM_WRITE,
15 PRE_EXE.

Operations as the kernel issues them:

| Operation | Packet sequence |
|---|---|
| NOP padding | NOP header; if the firmware supports "burst NOP" (SDMA feature version >= 20), one NOP whose header count field (bits 29:16) = n - 1 skips n - 1 following dwords; otherwise n single NOPs |
| Run an IB | NOPs so that the 6-dword packet ends on an 8-dword boundary: (2 - wptr) & 7 of them; then INDIRECT with VMID in header bits 19:16; IB address low (bits 31:5; IBs are 32-byte aligned); address high; length in dwords; 0; 0. IBs are themselves padded to a multiple of 8 dwords |
| Fence | one NOP (hang workaround); FENCE; address low; address high; sequence low. For a 64-bit sequence another NOP and a second FENCE at address + 4 with the high half. Then TRAP with interrupt context 0 |
| Wait for earlier fences | one NOP; POLL_REGMEM with function 3 (equal) and the memory-poll bit; address low (bits 31:2); high; reference = sequence; mask 0xFFFFFFFF; retry count 0xFFF << 16 \| interval 4 |
| HDP flush | one NOP; POLL_REGMEM with the HDP-flush bit and function 3; `GPU_HDP_FLUSH_DONE` byte offset; `GPU_HDP_FLUSH_REQ` byte offset; reference = mask = the engine's bit (`SDMA0` or `SDMA1`); retry 0xFFF, interval 10 |
| Register write | SRBM_WRITE with byte-enable 0xF (header bits 31:28); register dword index; value |
| VM flush | the two register writes of section 9.4, then one NOP and POLL_REGMEM function 0 on `VM_INVALIDATE_REQUEST` byte offset, 0, 0, 0, retry 0xFFF, interval 10 |
| Linear copy | COPY with sub-opcode LINEAR (0); byte count; 0 (source/destination endian swap); source low; high; destination low; high. At most 0x3FFFE0 bytes per packet |
| Fill | CONST_FILL header with only the opcode set (fill-size field, bits 31:30, left 0); destination low; high; 32-bit pattern; byte count. At most 0x3FFFE0 bytes |
| Write PTEs (copy from another table) | COPY LINEAR of count * 8 bytes |
| Write PTEs (explicit) | WRITE with sub-opcode LINEAR (0); destination low; high; number of dwords (2 per PTE); then the 64-bit values |
| Generate PTEs | GEN_PTEPDE; destination low; high; flag mask low; high; first value low; high; increment low; 0; count. Each entry = first value + n * increment, OR flags |

The kernel puts a single NOP header in front of every FENCE and every POLL_REGMEM it emits on SDMA 3.0/3.1 (`sdma_v3_0.c`: fence,
pipeline sync, HDP flush, VM flush); the driver calls this a hang workaround without saying which hang. The same packets are
emitted without the NOP on Topaz's SDMA 2.4 (`sdma_v2_4.c`) and on the GFX7 SDMA (`cik_sdma.c`, and `radeon`'s `cik_sdma.c`). The
reference trees are shallow copies without history, and a web search for the change that introduced the NOP found nothing, so the
condition is unknown. Emit the NOP on SDMA 3.x; it costs one dword (hardware test in section 19).

The SDMA firmware has a 128-dword MQD of its own (`vi_sdma_mqd`), used only for user-mode queues by the compute scheduler.

### 13.2 SDMA bring-up

1. Apply the SDMA tables (GoldenRegisters sections 4 and 5): Fiji `fiji_mgcg_cgcg_init`, `golden_settings_fiji_a10`; Tonga
   `tonga_mgcg_cgcg_init`, `golden_settings_tonga_a11`; Polaris 11/12/VegaM `golden_settings_polaris11_a11`; Polaris 10
   `golden_settings_polaris10_a11`; Carrizo `cz_mgcg_cgcg_init`, `cz_golden_settings_a11`; Stoney `stoney_mgcg_cgcg_init`,
   `stoney_golden_settings_a11` (assignment by table name).
2. With each engine halted (`SDMA0_F32_CNTL.HALT` = 1) and its firmware loaded by the SMC, per engine:
   1. For each VMID 0..15 (select through `SRBM_GFX_CNTL`): `SDMA0_GFX_VIRTUAL_ADDR` = 0, `SDMA0_GFX_APE1_CNTL` = 0. Deselect.
   2. `SDMA0_TILING_CONFIG` = `GB_ADDR_CONFIG` & 0x70 (the pipe-count field).
   3. `SDMA0_SEM_WAIT_FAIL_TIMER_CNTL` = 0.
   4. `SDMA0_GFX_RB_CNTL`: `RB_SIZE` = log2(ring bytes / 4) (big-endian: `RB_SWAP_ENABLE`, `RPTR_WRITEBACK_SWAP_ENABLE`).
   5. `SDMA0_GFX_RB_RPTR` = 0, `SDMA0_GFX_RB_WPTR` = 0, `SDMA0_GFX_IB_RPTR` = 0, `SDMA0_GFX_IB_OFFSET` = 0.
   6. `SDMA0_GFX_RB_RPTR_ADDR_HI/LO` = write-back slot address (low bits 31:2); set `RB_CNTL.RPTR_WRITEBACK_ENABLE`.
   7. `SDMA0_GFX_RB_BASE` = ring address >> 8; `SDMA0_GFX_RB_BASE_HI` = ring address >> 40.
   8. `SDMA0_GFX_RB_WPTR` = 0 again; `SDMA0_GFX_DOORBELL`: `OFFSET` = the engine's doorbell, `ENABLE` = 1.
   9. `SDMA0_GFX_RB_WPTR_POLL_ADDR_LO/HI` = wptr shadow address; `SDMA0_GFX_RB_WPTR_POLL_CNTL.ENABLE` = 1 only under SR-IOV
      (pointer polled from memory; also write `SDMA0_GFX_RB_WPTR` = 0 again), else 0. Under SR-IOV the ring has no doorbell
      (step 8 then writes `ENABLE` = 0) and the write pointer is published only through the polled shadow.
   10. Set `RB_CNTL.RB_ENABLE`; `SDMA0_GFX_IB_CNTL.IB_ENABLE` = 1 (big-endian: `IB_SWAP_ENABLE`).
3. Un-halt: clear `SDMA0_F32_CNTL.HALT` on each engine.
4. Context switching: `SDMA0_CNTL.AUTO_CTXSW_ENABLE` = 1 and `ATC_L1_ENABLE` = 1. Optionally a time slice:
   `SDMA0_PHASE0_QUANTUM` and `SDMA0_PHASE1_QUANTUM` = value | unit << shift, where value is halved (rounding up) and unit incremented
   until value fits its field. The value is the `sdma_phase_quantum` module parameter in units of 1K clocks, 32 by default (0 turns
   the time slice off).
5. Ring test per engine: submit WRITE LINEAR of one dword 0xDEADBEEF to a slot preset to 0xCAFEDEAD and poll for it.

Stop: clear `RB_ENABLE` and `IB_ENABLE` on each engine; halt with `SDMA0_F32_CNTL.HALT` = 1.
Trap interrupt enable: `SDMA0_CNTL.TRAP_ENABLE` per engine. Soft reset: `SRBM_SOFT_RESET.SOFT_RESET_SDMA` / `SOFT_RESET_SDMA1`: halt
the engine, set, read back, wait 50 us, clear, read back, wait 50 us. Busy: `SRBM_STATUS2.SDMA_BUSY` / `SDMA1_BUSY`.

Topaz (SDMA 2.4): see section 7.8.

### 13.3 UVD and VCE

The codec engines are described in [VideoCodecs.md](VideoCodecs.md). Capabilities:

| Chip | Decode (UVD) | Encode (VCE) |
|---|---|---|
| Topaz | none | none |
| Tonga | MPEG-2 and MPEG-4 1920x1088; H.264 4096x4096 level 5.2; VC-1 1920x1088 | H.264 4096x2304 |
| Fiji, Carrizo, Stoney | as Tonga plus HEVC 4096x4096 level 6.2 (reported as 186) and JPEG 4096x4096 | H.264 4096x2304 |
| Polaris 10/11/12, VegaM | as Fiji | H.264 and HEVC 4096x4096 |

On Tonga, Fiji, Carrizo and Stoney the codec engines address memory only through VMID 0 (the reason for the larger GART).

Codec clocks are set by the common block. Dividers come from the BIOS clock-divider query ([AtomBios.md](AtomBios.md)).

- UVD on discrete parts, for VCLK (SMC `CG_VCLK_CNTL` / `CG_VCLK_STATUS`) and then DCLK (SMC `CG_DCLK_CNTL` / `CG_DCLK_STATUS`):
  clear `DCLK_DIR_CNTL_EN` and the `DCLK_DIVIDER` field, OR in the post divider, write; poll the status register's `DCLK_STATUS` bit
  up to 100 times at 10 ms.
- UVD on APUs: the same using `GNB_CLK2_DFS_CNTL` (0xD8220110) / `GNB_CLK2_STATUS` (0xD822012C) for VCLK and `GNB_CLK1_DFS_CNTL`
  (0xD82200F0) / `GNB_CLK1_STATUS` (0xD822010C) for DCLK (SMC indirect addresses), except that only the divider field (bits 6:0)
  is cleared before the post divider is OR'ed in (no direct-control bit), and the done bit is 0x10000 of the status register.
- VCE: ECLK through SMC `CG_ECLK_CNTL` / `CG_ECLK_STATUS` on discrete parts and `GNB_CLK3_DFS_CNTL` (0xD8220130) /
  `GNB_CLK3_STATUS` (0xD822014C) on APUs: wait for the status bit (`ECLK_STATUS` on discrete parts, 0x10000 on APUs; up to 100
  polls at 10 ms), read-modify-write the control register (clear the divider field, and on discrete parts also
  `ECLK_DIR_CNTL_EN`; OR in the post divider), then wait for the status bit again with the same limit.

### 13.4 ACP

Carrizo and Stoney contain the audio co-processor (ACP 2.2: `amdgpu_acp.c` registers it as IP block version 2.2.0, and `vi.c`
adds it on these two chips only). Sources: `amdgpu/amdgpu_acp.c`, `acp/acp_hw.c`, `sound/soc/amd/acp-pcm-dma.c`, `sound/soc/amd/acp.h` and the register headers `sound/soc/amd/include/acp_2_2_*.h`.
The ACP registers sit in the GPU's own register BAR: the dword index of an `mmACP_*` register times 4 is its byte offset from the
start of BAR 5 (for example `ACP_DMA_CNTL_0` at index 0x5000 is byte 0x14000). The GPU driver only powers the block, resets it and
creates child devices; the audio driver programs the DMA engine and the I2S controllers.

**Audio path selection.** Read `ACP_AZALIA_I2S_SELECT` (index 0x51D4). 0 means the board routes audio through the ACP's I2S ports;
any other value means it uses the ordinary HD-audio (Azalia) controller. In the second case the GPU driver does not create the audio
devices and asks the SMU to power the ACP off (`PPSMC_MSG_ACPPowerOFF`, 0xB on SMU8; the same request is made at start-up when the
kernel is built without ACP support). The GPU driver also refuses to set the block up if the register BAR is smaller than 0x5289.

**Registers used by the GPU side** (dword indices):

| Register | Index | Use |
|---|---|---|
| `ACP_CONTROL` | 0x5131 | bit 0 `ClkEn`: ACP clock enable |
| `ACP_STATUS` | 0x5133 | bit 0: the clock is running |
| `ACP_SOFT_RESET` | 0x5134 | bit 8 `SoftResetAud` (request), bit 24 `SoftResetAudDone` (acknowledge) |
| `ACP_PGFSM_RETAIN_REG`, `ACP_PGFSM_CONFIG_REG`, `ACP_PGFSM_READ_REG_0` | 0x51C9, 0x51CA, 0x51CC | power-tile state machine; defined in `amdgpu_acp.c` but not used by the current driver |
| `ACP_MEM_SHUT_DOWN_REQ_LO`/`_HI`, `_STS_LO`/`_HI` | 0x51F8, 0x51F9, 0x51FA, 0x51FB | SRAM bank power (below) |

**Bring-up** (both the GPU driver's `hw_init` and the audio driver's `acp_init`): set `SoftResetAud`; poll `ACP_SOFT_RESET` every
100 µs, at most 255 times, until `SoftResetAudDone` is set; set `ClkEn`; poll `ACP_STATUS` bit 0 every 100 µs, at most 255 times,
until it is 1; clear `SoftResetAud`. **Shut-down** (`hw_fini` and `acp_deinit`): set `SoftResetAud` and wait for the acknowledge
as above, clear `ClkEn`, then wait (same limits) for `ACP_STATUS` bit 0. The audio driver waits for the bit to become 0; the GPU
driver's `hw_fini` waits for it to be 1, which looks like a copy of the bring-up test, so do not rely on that variant.

Power is switched through the SMU, not through the PGFSM registers: a generic power domain named `ACP_AUDIO` turns the ACP on and
off with `PPSMC_MSG_ACPPowerON`/`ACPPowerOFF` (0xC/0xB on SMU8; the SMU7 numbers 0x138/0x137 exist but the ACP is APU-only).
When audio goes through HD-audio, the GPU driver powers the ACP on before system suspend and off again after resume.

**Child devices.** The GPU driver creates an `acp_audio_dma` platform device (register window from the BAR start to byte
0x146C0, plus interrupt source 162, see section 14) and Synopsys DesignWare I2S devices: speaker playback at bytes 0x14840 to
0x148B4, capture at 0x148B8 to 0x1496C and Bluetooth at 0x14970 to 0x14A24. The DesignWare component-parameter registers sit at
non-standard offsets in these windows (`COMP1`/`COMP2` at 0x6C/0x68 for playback and 0xAC/0xA8 for capture and Bluetooth). Stoney's
I2S needs the 16-bit-resolution index override quirk. On one Stoney board family (DMI product name "Jadeite") only the DMA device
and one combined playback/capture I2S device are created. Supported rates are 8 to 96 kHz for playback and 8 to 48 kHz for capture.

**Audio DMA engine** (from `acp-pcm-dma.c`; indices relative to the BAR start):

| Register | Index | Fields used |
|---|---|---|
| `ACP_DMA_CNTL_0` + n | 0x5000 + n | bit 0 `DMAChRst`, 1 `DMAChRun`, 2 `DMAChIOCEn` (interrupt on completion), 3 `Circular_DMA_En`, 4 `DMAChGracefulRstEn` |
| `ACP_DMA_DSCR_STRT_IDX_0` + n | 0x5010 + n | first descriptor index, bits 9:0 |
| `ACP_DMA_DSCR_CNT_0` + n | 0x5020 + n | descriptor count, bits 9:0 |
| `ACP_DMA_PRIO_0` + n | 0x5030 + n | bit 0: high priority |
| `ACP_DMA_CUR_DSCR_0` + n | 0x5040 + n | descriptor in progress |
| `ACP_DMA_DESC_BASE_ADDR`, `ACP_DMA_DESC_MAX_NUM_DSCR` | 0x5070, 0x5071 | descriptor table base (ACP address 0x4000000) and limit (4 written) |
| `ACP_DMA_CH_STS` | 0x5072 | bits 15:0: channel active |
| `ACP_AXI2DAGB_ONION_CNTL`, `ACP_AXI2DAGB_GARLIC_CNTL` | 0x50E7, 0x50F3 | written 0xFB4 each |
| `ACP_DAGB_PAGE_SIZE_GRP_1`, `ACP_DAGB_BASE_ADDR_GRP_1` | 0x50FF, 0x5100 | page size 2 (4 KiB); base bits 27:0, bit 29 snoop, 30 target memory, 31 group enable |
| `ACP_DAGB_ATU_CTRL` | 0x510F | written 1 before each channel start |
| `ACP_EXTERNAL_INTR_ENB`, `_CNTL`, `_STAT` | 0x5157, 0x5158, 0x515E | enable bit 0; `DMAIOCMask` bits 31:16; status bits 31:16 per channel, written back to acknowledge |
| `ACP_SRBM_Targ_Idx_Addr`, `_Data` | 0x519F, 0x51A0 | index/data window into ACP SRAM (descriptors and page table) |
| `ACP_BT_UART_PAD_SEL` | 0x51D7 | bit 0 set when the Bluetooth UART pads are not wanted |
| `ACP_I2S_16BIT_RESOLUTION_EN` | 0x5209 | Stoney: bit 0 microphone, 1 speaker, 2 Bluetooth |
| Byte counters | 0x51B1/0x51B2 speaker out, 0x51F4/0x51F5 capture, 0x51B3/0x51B4 BT out, 0x51B5/0x51B6 BT in, 0x51F6/0x51F7 second speaker out | high and low halves of a 64-bit running byte count |

Set-up after reset: write the two AXI-to-DAGB controls, point page-table group 1 at ACP address 0x4001000 with the snoop, target and
enable bits, select 4 KiB pages, set the descriptor base and limit, write the IOC mask to `ACP_EXTERNAL_INTR_CNTL`, and on Carrizo
power down SRAM banks 1 to 47 (Stoney keeps them on). A bank is switched by setting (off) or clearing (on) its bit in
`MEM_SHUT_DOWN_REQ_LO` (banks 0 to 31) or `_HI` (32 to 47) and waiting until the matching status register reads all ones (0xFFFFFFFF
for LO, 0xFFFF for HI). Before streaming, bank 0 and the stream's banks (1 to 4 for playback, 5 to 8 for capture, Carrizo only) are
powered on.

The ACP reaches system memory through its own page table in SRAM, starting at SRAM offset 0x1000: one 8-byte entry per 4 KiB page,
low address word then high word with bit 31 set as the valid flag. A descriptor is four dwords (source, destination, transfer
word, reserved) written into SRAM through the index/data pair at index × 16. The transfer word carries the byte count in its low
bits and an attribute in bits 19:16: system memory to ACP SRAM uses 8 (through the "onion", coherent path) on Carrizo and 9
("garlic") on Stoney; SRAM to system memory uses 0 and 1 respectively; SRAM to or from an I2S port sets bit 22 and puts the port
code (2 speaker, 4 second speaker, 3 Bluetooth out, 0xA microphone, 0xB Bluetooth in) in bits 19:16. System memory is addressed
through aperture window 0 at ACP address 0 plus the stream's page-table offset × 4 KiB; the SRAM banks are at 0x4002000,
0x4004000, ... in steps of 0x2000.

Each stream uses two channels, each with two descriptors (one per half of a double buffer): speaker playback channels 12 (memory
to SRAM) and 13 (SRAM to I2S), capture 14 (I2S to SRAM) and 15 (SRAM to memory), Bluetooth 8, 9, 10, 11, second speaker 4 and 5. A
channel is configured by clearing `DMAChRun`, writing the start index, count and priority; started by writing 1 to
`ACP_DAGB_ATU_CTRL` and setting `DMAChRun`, with `DMAChIOCEn` on the I2S-side channels only and `Circular_DMA_En` for streaming;
stopped by clearing `DMAChRun` and `DMAChIOCEn`, setting `DMAChRst` if the channel is still active in `ACP_DMA_CH_STS`, and
polling (100 µs, up to 10000 times) until it is idle, then clearing `DMAChRst`. On capture, each completion interrupt of the
I2S-to-SRAM channel starts a single, non-circular SRAM-to-memory transfer of the half that was just filled. The playback position is
the 64-bit byte counter minus its value at start, modulo the buffer size. Buffers are two periods of 1 to 16 KiB (Carrizo) or 1
to 4 KiB (Stoney).

### 13.5 SR-IOV guest mailbox (Tonga, Fiji)

**Detection** (`amdgpu_virt.c`): on Tonga and Fiji read `BIF_IOV_FUNC_IDENTIFIER` (mm 0x1503). Bit 0 (`FUNC_IDENTIFIER`) set:
this is a virtual function (VF). Bit 31 (`IOV_ENABLE`) set: SR-IOV is enabled on the device. A value of 0 inside a virtual machine
means PCI pass-through (whole device) instead. No other GFX8 chip supports SR-IOV in the driver; they read as 0.

**Registers** (`bif_5_0`), accessed directly with MMIO (never through the KIQ):

| Register | mm | Fields |
|---|---|---|
| `MAILBOX_MSGBUF_TRN_DW0..3` | 0x14C8..0x14CB | message to the host; the driver uses dword 0 (`MSGBUF_DATA`, all 32 bits) |
| `MAILBOX_MSGBUF_RCV_DW0..3` | 0x14CC..0x14CF | message from the host; dword 0 holds the event code |
| `MAILBOX_CONTROL` | 0x14D0 | `TRN_MSG_VALID` bit 0, `TRN_MSG_ACK` bit 1, `RCV_MSG_VALID` bit 8, `RCV_MSG_ACK` bit 9 |
| `MAILBOX_INT_CNTL` | 0x14D1 | `VALID_INT_EN` bit 0 (interrupt when the host posts a message), `ACK_INT_EN` bit 1 (interrupt when the host acknowledges) |

Codes: requests (guest to host) 1 request init access, 2 release init access, 3 request fini access, 4 release fini access,
5 request reset access, 200 log a VF error (not sent by the GFX8 code); events (host to guest) 0 clear buffer, 1 ready to access
the GPU, 2 function-level-reset (FLR) notification, 3 FLR complete, 255 text message.

**Sending a request**:

1. Write the request code to `MAILBOX_MSGBUF_TRN_DW0`; set `TRN_MSG_VALID`.
2. Poll `TRN_MSG_ACK` every 5 ms; fail after 12 s.
3. Clear `TRN_MSG_VALID`.
4. For requests 1, 3 and 5 only, wait for event 1 ("ready to access") with the receive procedure, polled every 5 ms for up to
   12 s. Release requests (2, 4) need no answer.

**Receiving event E**: unless E is 3 (the host does not set `RCV_MSG_VALID` for "FLR complete", so it is not checked for that
event), `RCV_MSG_VALID` must be set; `MAILBOX_MSGBUF_RCV_DW0` must equal E (otherwise "nothing yet"). Acknowledge: set
`RCV_MSG_ACK`, then poll every 1 ms (up to 12 s) until the host clears `RCV_MSG_VALID`.

**State machine of a guest**:

1. Driver load: request init access (1) and wait for "ready"; the guest now has exclusive access to initialise. Run the
   initialisation (with the guest golden tables below); release init access (2).
2. Driver unload, suspend: request fini access (3), wait for "ready", tear down, release fini access (4).
3. Guest-initiated reset (a hang the guest detected): request reset access (5), wait for "ready"; the host resets the function;
   then wait for event 3 ("FLR complete") and re-initialise as after load.
4. Host-initiated reset: the mailbox "valid" interrupt (IH source 135, enabled by `VALID_INT_EN`) arrives; if the received code is
   event 2 (FLR notification) the guest schedules its recovery work, which performs a GPU recovery flagged as a host FLR (no reset
   of its own), waiting for event 3 before re-initialising. The driver only handles this interrupt when its own hang recovery
   (`gpu_recovery`) is disabled; otherwise its time-out handling requests the reset itself. The "ack" interrupt (IH source 138,
   `ACK_INT_EN`) is enabled but does nothing.

**Guest differences**: the guest golden tables `xgpu_fiji_mgcg_cgcg_init`, `xgpu_fiji_golden_settings_a10`,
`xgpu_fiji_golden_common_all` (Fiji) and `xgpu_tonga_mgcg_cgcg_init`, `xgpu_tonga_golden_settings_a11`,
`xgpu_tonga_golden_common_all` (Tonga) replace the native ones, applied in that order
([VolcanicIslandsPolaris.GoldenRegisters.md](VolcanicIslandsPolaris.GoldenRegisters.md) section 6); MC firmware, clock gating and
power gating are skipped; UVD and VCE are not registered; the resizable-BAR step is skipped; SDMA write pointers are polled from
memory (section 13.2); CE/DE metadata is written for preemption (section 10.9). The host side (the GPU-IOV manager that answers
these messages and switches between functions) is not part of Linux and is not described here.

## 14. Interrupts

### 14.1 The IH ring

All interrupt sources write a 16-byte entry into a ring; the single interrupt line means "ring not empty".

Entry (four little-endian dwords):

| Dword | Bits | Field |
|---|---|---|
| 0 | 7:0 | source ID |
| 1 | 27:0 | source data |
| 2 | 7:0 | ring ID (source-specific) |
| 2 | 15:8 | VMID |
| 2 | 31:16 | PASID |
| 3 | | unused |

Memory placement (`amdgpu_ih_ring_init`):

- Tonga, Fiji, Polaris, VegaM: the 64 KiB ring is ordinary DMA-coherent system memory addressed by its bus address, allocated 8 bytes
  larger than the ring; the write-pointer shadow is the dword at ring end and the read-pointer shadow the dword after it.
- Carrizo, Stoney, Topaz: the 64 KiB ring is a kernel buffer object in GTT (addressed through the GART), and the two pointer
  shadows are slots of the driver's general write-back page.

Bring-up, Tonga / Fiji / Polaris / VegaM:

1. Disable: clear `IH_RB_CNTL.RB_ENABLE` and `ENABLE_INTR`; `IH_RB_RPTR` = 0; `IH_RB_WPTR` = 0.
2. `INTERRUPT_CNTL2` = dummy page address >> 8.
3. `INTERRUPT_CNTL`: `IH_DUMMY_RD_OVERRIDE` = 0, `IH_REQ_NONSNOOP_EN` = 0.
4. `IH_RB_BASE` = ring address >> 8.
5. `IH_RB_CNTL` = `WPTR_OVERFLOW_CLEAR` = 1, `RB_SIZE` = log2(ring bytes / 4), `WPTR_WRITEBACK_ENABLE` = 1, `MC_VMID` = 0, and
   `RPTR_REARM` = 1 when MSI is in use.
6. `IH_RB_WPTR_ADDR_LO` = write-back address low; `IH_RB_WPTR_ADDR_HI` = bits 39:32.
7. `IH_RB_RPTR` = 0; `IH_RB_WPTR` = 0.
8. `IH_DOORBELL_RPTR`: `OFFSET` = 0x1E8, `ENABLE` = 1 (or `ENABLE` = 0 to use the register).
9. Make the device bus master; enable: set `IH_RB_CNTL.RB_ENABLE` and `ENABLE_INTR`.

Carrizo / Stoney (and Topaz): step 5 also sets `WPTR_OVERFLOW_ENABLE`, and steps 5 and 6 are swapped (the write-back address
is programmed before `IH_RB_CNTL`); `MC_VMID` = 0 and `RPTR_REARM` are fields of `IH_CNTL` instead, written after step 7; the
interrupt enable is `IH_CNTL.ENABLE_INTR` (with `IH_RB_CNTL.RB_ENABLE`); there is no IH doorbell: the read pointer is always
written to `IH_RB_RPTR`.

Handling:

1. Read the write pointer from the write-back slot. If its `RB_OVERFLOW` bit is set, confirm by reading the `IH_RB_WPTR`
   register (the overflow may already have been cleared; if the register's bit is clear, use that value as is). If it is still
   set: clear the bit in the local copy, set the read pointer to (wptr + 16) & mask (drop everything but the newest entries), and
   pulse `IH_RB_CNTL.WPTR_OVERFLOW_CLEAR`: write it set, then at once write it clear so later overflows are still reported (all
   three IH variants).
2. For each entry up to the write pointer: decode, dispatch by source ID, advance by 16 bytes.
3. Write the read pointer (doorbell 0x1E8, or `IH_RB_RPTR`). Re-read the write pointer; if it moved, repeat.

### 14.2 Source IDs

The full list is in KernelRegisters section 13. Those of the blocks in this document:

| ID | Source | Data / ring ID |
|---|---|---|
| 96 (0x60) | SRBM read timeout | |
| 124 (0x7C) | UVD system message | |
| 146 (0x92), 147 (0x93) | GPU VM fault: page invalid, protection | section 9.6 |
| 162 (0xA2) | ACP | |
| 167 (0xA7) | VCE trap | data 0 general purpose, 1 low latency, 2 real time |
| 135 (0x87), 138 (0x8A) | SR-IOV mailbox: message valid, acknowledge (virtual functions only, section 13.5) | |
| 178 (0xB2) | named "CP IB2 interrupt" in `ivsrcid_vislands30.h`. The GFX8 driver's KIQ fence comment says a write of 0x20000000 (generic 2) to `CPC_INT_STATUS` raises this source, but the current driver registers no handler for it and never enables generic-2 interrupts (KIQ fences are polled); not used | |
| 181 (0xB5) | CP end of pipe (fence) | ring ID: bits 1:0 pipe, bits 3:2 ME (0 graphics, 1 MEC1, 2 MEC2), bits 6:4 queue |
| 183 (0xB7) | CP bad opcode | |
| 184 (0xB8) | CP privileged register access | same ring ID layout |
| 185 (0xB9) | CP privileged instruction | same ring ID layout |
| 197 (0xC5) | CP ECC error | |
| 224 (0xE0) | SDMA trap (fence) | ring ID bits 1:0 engine, bits 3:2 queue (0 = kernel ring) |
| 230, 231 (0xE6, 0xE7) | thermal low-to-high, high-to-low | |
| 239 (0xEF) | SQ interrupt message | section 14.4 |
| 247 (0xF7) | SDMA illegal register write (privileged) | engine in ring ID bits 1:0 |
| 248 (0xF8) | thermal trip | |

### 14.3 Graphics interrupt enables

| Interrupt | Enable |
|---|---|
| Graphics ring end-of-pipe | `CP_INT_CNTL_RING0.TIME_STAMP_INT_ENABLE` |
| Compute end-of-pipe | `CP_ME1_PIPE0..3_INT_CNTL.TIME_STAMP_INT_ENABLE` for MEC1 pipe 0..3 (the kernel's rings are all on MEC1); `CP_ME2_PIPEn_INT_CNTL` for MEC2 |
| KIQ generic-2 (not used by the reference driver, see section 14.2) | the field exists as `CPC_INT_CNTL.GENERIC2_INT_ENABLE` and in each `CP_MEn_PIPEm_INT_CNTL`; the GFX8 driver never sets it |
| Compute-scheduler queues | `CPC_INT_CNTL` `TIME_STAMP_INT_ENABLE` and `OPCODE_ERROR_INT_ENABLE`, per pipe ([VolcanicIslandsPolaris.Kfd.md](VolcanicIslandsPolaris.Kfd.md) section 4) |
| Privileged register / instruction | `CP_INT_CNTL_RING0.PRIV_REG_INT_ENABLE`, `PRIV_INSTR_INT_ENABLE` |
| CP ECC error | `CP_ECC_ERROR_INT_ENABLE` in `CP_INT_CNTL`, `CP_INT_CNTL_RING0..2`, `CPC_INT_CNTL`, and all eight `CP_ME1/ME2_PIPE0..3_INT_CNTL` |
| SQ messages | `SQ_INTERRUPT_MSG_CTRL.STALL` = 0 enables, 1 disables |
| Idle/busy (needed by coarse clock gating) | `CP_INT_CNTL_RING0`: `CNTX_BUSY_INT_ENABLE`, `CNTX_EMPTY_INT_ENABLE`, `CMP_BUSY_INT_ENABLE`, `GFX_IDLE_INT_ENABLE` |

A privileged-register or privileged-instruction fault means the offending job must be cancelled and the ring recovered.

### 14.4 SQ interrupt word

The 28-bit source data of source 239 is `SQ_INTERRUPT_WORD_*` (three encodings sharing a 2-bit `ENCODING` field at bits 27:26):

- Encoding 0 ("auto"): a bit mask of conditions: bit 0 thread trace, 1 WLT, 2 thread-trace buffer full, 3 register timestamp,
  4 command timestamp, 5 host command overflow, 6 host register overflow, 7 immediate overflow; `SE_ID` in bits 25:24.
- Encoding 1 (wave): a shader executed an interrupt instruction: fields `DATA`, `SH_ID`, `PRIV`, `VM_ID`, `WAVE_ID`, `SIMD_ID`,
  `CU_ID`, `SE_ID`.
- Encoding 2 (error): EDC/ECC error in a wave: same location fields. To find the memory at fault, select the SE, SH and instance
  (`GRBM_GFX_INDEX` with instance = CU) and read `SQ_EDC_INFO.SOURCE`: 0 invalid, 1 instruction, 2 SGPR, 3 VGPR, 4 LDS, 5 GDS,
  6 TA. Do this outside interrupt context, since it needs the GRBM index lock.

Exact bit positions: `SQ_INTERRUPT_WORD_AUTO`, `SQ_INTERRUPT_WORD_WAVE`, `SQ_INTERRUPT_WORD_CMN` in KernelRegisters.

## 15. Power, clocks, thermal, reset

Frequency and voltage management (engine and memory clock states, fan, thermal limits, power-play tables) is done by the SMC
firmware under the driver's control: [FirmwarePspSmu.md](FirmwarePspSmu.md). This section covers the gating the blocks of this
document implement.

### 15.1 Feature matrix

Clock gating features enabled per chip (reference driver defaults):

| Chip | Graphics | System |
|---|---|---|
| Topaz | none | none |
| Tonga | MGCG, CGCG, CGLS | SDMA MGCG+LS, BIF LS, HDP MGCG+LS, ROM MGCG, MC MGCG+LS, DRM LS, UVD MGCG |
| Fiji | MGCG, MGLS, RLC LS, CP LS, CGTS, CGTS LS, CGCG, CGLS | SDMA MGCG+LS, BIF LS, HDP MGCG+LS, ROM MGCG, MC MGCG+LS, UVD MGCG |
| Polaris 10/11/12 | MGCG, RLC LS, CP LS, CGCG, CGLS, 3D CGCG, 3D CGLS | SDMA MGCG+LS, BIF MGCG+LS, HDP MGCG+LS, ROM MGCG, MC MGCG+LS, DRM LS, UVD MGCG, VCE MGCG |
| VegaM | none | none |
| Carrizo | MGCG, MGLS, RLC LS, CP LS, CGTS, CGTS LS, CGCG, CGLS | BIF LS, HDP MGCG+LS, SDMA MGCG+LS, UVD MGCG, VCE MGCG |
| Stoney | as Carrizo without CGCG | as Carrizo |

Power gating: none on discrete parts by default except the per-CU gating set-up below on Polaris 11/12/VegaM. Carrizo: graphics
static per-CU gating ("SMG"), pipeline gating, CP gating, UVD, VCE, but only when rev_id is not 0 or the part is Bristol Ridge. Stoney: full
graphics power gating, SMG, pipeline gating, CP, UVD, VCE.

(MGCG = medium-grain clock gating, CGCG = coarse-grain, LS = memory light sleep, CGTS = tree-shade gating.)

### 15.2 Graphics power gating

`RLC_PG_CNTL` bits (`gfx_8_0_sh_mask.h`):

| Bit | Field |
|---|---|
| 0 | `GFX_POWER_GATING_ENABLE` (coarse: the whole graphics block) |
| 1 | `GFX_POWER_GATING_SRC` |
| 2 | `DYN_PER_CU_PG_ENABLE` (dynamic per-CU, "DMG") |
| 3 | `STATIC_PER_CU_PG_ENABLE` (static per-CU, "SMG") |
| 4 | `GFX_PIPELINE_PG_ENABLE` |
| 13:5 | reserved |
| 14 | `PG_OVERRIDE` |
| 15 | `CP_PG_DISABLE` |
| 16 | `CHUB_HANDSHAKE_ENABLE` |
| 17 | `SMU_CLK_SLOWDOWN_ON_PU_ENABLE` |
| 18 | `SMU_CLK_SLOWDOWN_ON_PD_ENABLE` |
| 19 | `SMU_HANDSHAKE_ENABLE` |
| 20 | `QUICK_PG_ENABLE` |
| 23:21 | reserved |

Set-up (once, `gfx_v8_0_init_pg`, during RLC start): Carrizo and Stoney: clear-state buffer, save/restore list, enable the
save/restore machine, `RLC_JUMP_TABLE_RESTORE` = CP jump table address >> 8, the power-gating delays of section 7.4.5, and
`RLC_PG_ALWAYS_ON_CU_MASK` = the always-on CU mask. Polaris 11/12 and VegaM: the same without the jump table and always-on mask.

Gating and ungating (`gfx_v8_0_set_powergating_state`; nothing at all in a virtual function). The sequence runs inside RLC safe
mode when any of the static per-CU (SMG), RLC-SMU handshake, CP or dynamic per-CU (DMG) features is enabled. Feature flags are
the `AMD_PG_SUPPORT_*` set of section 15.1.

- Carrizo, Stoney, in this order:
  1. RLC-SMU handshake feature: set bits 17 and 18 (clock slow-down on power-up and power-down), else clear them.
  2. CP feature: clear bit 15 (allow CP gating), else set it. This does not depend on gating or ungating.
  3. Gating with the GFX power-gating feature: set bit 0, and bit 4 too with the pipeline feature. Otherwise (ungating, or the
     feature is off) clear bits 0 and 4 and read `DB_RENDER_CONTROL` once to wake the block.
  4. Bit 3 set when gating with the SMG feature, else clear.
  5. Bit 2 set when gating with the DMG feature, else clear.
- Polaris 11, Polaris 12, VegaM:
  1. Static per-CU: first send the SMU message, then set (or clear) bit 3. The message (`smu7_clockpowergating.c`, which the
     driver comments as Polaris 11 only, the SMU handling only static per-CU gating and the RLC the dynamic one): gating sends
     `PPSMC_MSG_GFX_CU_PG_ENABLE` (0x280) with the number of active CUs as argument; ungating sends `PPSMC_MSG_GFX_CU_PG_DISABLE`
     (0x281) without argument. The message goes through the SMC mailbox ([FirmwarePspSmu.md](FirmwarePspSmu.md)).
  2. Bit 2 for DMG.
  3. Bit 20 when gating with the quick per-CU feature, else clear.
- With the default feature set of these three chips (empty, section 15.1) the driver therefore clears bits 2, 3 and 20 and sends
  `PPSMC_MSG_GFX_CU_PG_DISABLE` whenever the gating state is set.
- No GFX power-gating message is sent on Carrizo and Stoney (the SMU8 power-play code has no graphics power-gating hook).

The save/restore lists and delays of section 7.4.5 must have been programmed first.

### 15.3 Graphics clock gating

Order: enable MGCG first, then CGCG; disable CGCG first, then MGCG. All inside RLC safe mode.

**Direct sequence (Fiji, Carrizo, Stoney)**

Enable MGCG:
1. If MGLS: if RLC LS, set `RLC_MEM_SLP_CNTL.RLC_MEM_LS_EN`; if CP LS, set `CP_MEM_SLP_CNTL.CP_MEM_LS_EN`.
2. `RLC_CGTT_MGCG_OVERRIDE`: clear the CPF (bit 0), RLC (bit 1), MGCG (bit 2) overrides, and on discrete parts the GRBM override
   (bit 5) too.
3. Wait for SERDES idle; send SERDES command "clear" to `BPM_REG_MGCG_OVERRIDE` (section 6.4).
4. If CGTS: `CGTS_SM_CTRL_REG`: `SM_MODE` = 2, `SM_MODE_ENABLE` = 1, clear `OVERRIDE`; clear `LS_OVERRIDE` if both MGLS and CGTS LS
   are enabled; `ON_MONITOR_ADD_EN` = 1, `ON_MONITOR_ADD` = 0x96.
5. Wait 50 us; wait for SERDES idle.

Disable MGCG: set the override bits in `RLC_CGTT_MGCG_OVERRIDE`; clear `RLC_MEM_LS_EN` and `CP_MEM_LS_EN`; in `CGTS_SM_CTRL_REG` set
`OVERRIDE` and `LS_OVERRIDE`; wait for SERDES idle; SERDES command "set" to `BPM_REG_MGCG_OVERRIDE`; 50 us; wait for SERDES idle.

Enable CGCG:
1. `RLC_CGTT_MGCG_OVERRIDE`: clear the CGCG override (bit 3).
2. Wait for SERDES idle; SERDES "clear" `BPM_REG_CGCG_OVERRIDE`; wait for SERDES idle; SERDES "set" `BPM_REG_CGLS_EN`.
3. If CGLS: clear the CGLS override (bit 4) in `RLC_CGTT_MGCG_OVERRIDE`.
4. `RLC_CGCG_CGLS_CTRL`: set `CGCG_EN`; set `CGLS_EN` if CGLS, clear it otherwise.
5. Enable the idle/busy interrupts (section 14.3); wait for SERDES idle.

Disable CGCG:
1. Disable the idle/busy interrupts.
2. `RLC_CGTT_MGCG_OVERRIDE`: set the CGCG and CGLS override bits (3 and 4).
3. Read `CB_CGTT_SCLK_CTRL` four times (forces the clocks to run).
4. Wait for SERDES idle; SERDES "set" `BPM_REG_CGCG_OVERRIDE`; wait for SERDES idle; SERDES "clear" `BPM_REG_CGLS_EN`.
5. `RLC_CGCG_CGLS_CTRL`: clear `CGCG_EN` and `CGLS_EN`.
6. Re-enable the idle/busy interrupts; wait for SERDES idle.

**Through the SMC (Tonga, Polaris 10/11/12)**

The driver sends a clock-gating request word to the SMC; the SMC firmware performs the register sequence:

word = group << 28 | block << 8 | supported-states | requested-states

- group: 1 graphics, 2 system.
- block (graphics): 0x01 CG (coarse), 0x02 MG (medium), 0x04 3D, 0x08 RLC, 0x10 CP. Block (system): 0x01 BIF, 0x02 MC, 0x04 ROM,
  0x08 DRM, 0x10 HDP, 0x20 SDMA.
- supported-states: 0x10 clock gating supported, 0x20 light sleep supported. Requested-states: 0x01 clock gating on, 0x02 light
  sleep on (0 = both off).

Tonga sends, for graphics: block CG (supported/requested built from the CGCG and CGLS features), then block MG (from MGCG and MGLS).
Polaris sends: CG, 3D (from the 3D CGCG / 3D CGLS features), MG, RLC (light sleep only), CP (light sleep only). When ungating, the
requested-states are 0 with the same supported-states. For the system blocks (Tonga and Polaris): MC, SDMA, HDP (clock gating
and/or light sleep by feature), BIF light sleep, BIF clock gating, DRM light sleep, ROM clock gating, each sent only when the
feature is enabled. How the word reaches the SMC (message number) is in [FirmwarePspSmu.md](FirmwarePspSmu.md).

### 15.4 System clock gating by direct register writes

- Fiji: BIF light sleep: `PCIE_CNTL2` (PCIE indirect) `SLV_MEM_LS_EN`, `MST_MEM_LS_EN`, `REPLAY_MEM_LS_EN`. HDP clock gating:
  `HDP_HOST_PATH_CNTL.CLOCK_GATING_DIS` = 0 to gate. HDP light sleep: `HDP_MEM_POWER_LS.LS_ENABLE`. ROM clock gating: SMC
  `CGTT_ROM_CLK_CTRL0`: clear `SOFT_OVERRIDE0` and `SOFT_OVERRIDE1` to gate.
- Carrizo, Stoney: BIF light sleep, HDP clock gating, HDP light sleep as above; DRM light sleep: bit 0 of dword register 0x157A.
- MC (Fiji only by direct writes): clock gating = bit `ENABLE`, light sleep = bit `MEM_LS_ENABLE`, in each of `MC_HUB_MISC_HUB_CG`,
  `MC_HUB_MISC_SIP_CG`, `MC_HUB_MISC_VM_CG`, `MC_XPB_CLK_GAT`, `ATC_MISC_CG`, `MC_CITF_MISC_WR_CG`, `MC_CITF_MISC_RD_CG`,
  `MC_CITF_MISC_VM_CG`, `VM_L2_CG`.
- SDMA (Fiji, Carrizo, Stoney), per engine: clock gating: clear `SOFT_OVERRIDE0..7` in `SDMA0_CLK_CTRL` to gate, set them to ungate.
  Light sleep: set `SDMA0_POWER_CNTL.MEM_POWER_OVERRIDE` to enable, clear to disable.

Write a register only if its value changes.

### 15.5 PCIe ASPM (Polaris, VegaM)

All registers are in the PCIE indirect space unless noted.

Phase 1 (always, when ASPM is to be configured):
1. `PCIE_LC_CNTL`: clear `LC_L1_INACTIVITY` and `LC_L0S_INACTIVITY`; set `LC_PMI_TO_L1_DIS`.
2. `PCIE_LC_N_FTS_CNTL`: `LC_XMIT_N_FTS` = 0x24, `LC_XMIT_N_FTS_OVERRIDE_EN` = 1.
3. `PCIE_LC_CNTL3`: set `LC_GO_TO_RECOVERY`.
4. `PCIE_P_CNTL`: set `P_IGNORE_EDB_ERR`.
5. Detect L1 sub-states: read index 0x100100C6 (`PCIE_LC_L1_PM_SUBSTATE`) and PCI configuration offset 0x378 (the L1 PM sub-states
   control). Sub-states are in use if the first has bit 0 (override enable) set together with any of bits 1 to 4 (PCI-PM L1.2,
   PCI-PM L1.1, ASPM L1.2, ASPM L1.1 overrides), or else if the second has any of its four enable bits set.
6. `PCIE_LC_CNTL6`: set `LC_L1_POWERDOWN` (bit 21). `PCIE_LC_LINK_WIDTH_CNTL`: set all bits of `LC_DYN_LANES_PWR_STATE`.
7. If the device's PCIe link capabilities (configuration offset 0x64) have the clock power management bit (bit 18) set:
   - SMC `THM_CLK_CNTL`: `CMON_CLK_SEL` = 1, `TMON_CLK_SEL` = 1.
   - SMC `MISC_CLK_CTRL`: `DEEP_SLEEP_CLK_SEL` = 1, `ZCLK_SEL` = 1, `DFT_SMS_PG_CLK_SEL` = 0x20 (field values as programmed).
   - SMC `CG_CLKPIN_CNTL`: set `XTALIN_DIVIDE`. Then the reference driver reads SMC `CG_CLKPIN_CNTL_2`, sets `ENABLE_XCLK` in that
     value and writes the result to `CG_CLKPIN_CNTL` (not to `CG_CLKPIN_CNTL_2`), and only if the value changed. The same step on
     GFX6/GFX7 (`radeon/cik.c`, `amdgpu/cik.c`, `amdgpu/si.c`) instead clears `FORCE_BIF_REFCLK_EN` in `CG_CLKPIN_CNTL_2` and
     writes it back to `CG_CLKPIN_CNTL_2`, and the GFX8 BACO tables also clear `FORCE_BIF_REFCLK_EN` there (section 15.6). The
     GFX8 write therefore looks like a slip, but mainline does it this way and no source says which is meant: settled only by a
     hardware test (section 19).
   - SMC `MPLL_BYPASSCLK_SEL`: `MPLL_CLKOUT_SEL` = 4.
   - PCIE index 0x1400118 (`CPM_CONTROL`): set `REFCLK_XSTCLK_ENABLE` and bit 24 (ungate TX clock on CLKREQ#).
   - `PCIE_CONFIG_CNTL`: `DYN_CLK_LATENCY` = 0xE. `BIF_CLK_CTRL` (direct MMIO): set `BIF_XSTCLK_READY`.
   - PCIE index 0x100100BC (`PCIE_LC_CNTL7`): set bit 10 (power down on side-band CLKREQ in L1). `PCIE_HW_DEBUG`: set `HW_01_DEBUG`.
   - `PCIE_LC_CNTL2`: set `LC_ALLOW_PDWN_IN_L23`; set `LC_ALLOW_PDWN_IN_L1` unless L1 sub-states are in use (then clear it).

Phase 2 (enable):
1. `PCIE_LC_CNTL`: OR 7 into `LC_L0S_INACTIVITY` and 9 into `LC_L1_INACTIVITY` (both fields were cleared in phase 1, so the result
   is 7 and 9), clear `LC_PMI_TO_L1_DIS`, set `LC_DELAY_L1_EXIT`.
2. If `PCIE_LC_N_FTS_CNTL.LC_N_FTS` is all ones and **`PCIE_LC_STATUS1`** (PCIE index 0x1400028) has both lane-reversal bits set
   (`LC_REVERSE_RCVR` bit 0, `LC_REVERSE_XMIT` bit 1), clear `LC_L0S_INACTIVITY` (L0s is unreliable there).
3. Polaris 12 that is not a P23 kicker, or any P22 part: clear `PCIE_LC_TRAINING_CNTL.LC_DISABLE_TRAINING_BIT_ARCH`.

### 15.6 Reset

**Graphics idle test**: the block is idle when `GRBM_STATUS.GUI_ACTIVE` is clear and `GRBM_STATUS2` reads exactly 0x8; the RLC
alone is idle when `GRBM_STATUS2` reads 0x8. Waits poll every 1 us up to `usec_timeout`.

**Graphics soft reset** (the current reference driver no longer inspects the busy bits first: `gfx_v8_0.c` has no
`check_soft_reset` step, and `gfx_v8_0_soft_reset` always sets the same reset bits). For comparison only, the `radeon` driver's
GFX7 code (`cik_gpu_check_soft_reset`) maps busy bits to blocks like this: any of `GRBM_STATUS` `PA_BUSY`, `SC_BUSY`, `BCI_BUSY`,
`SX_BUSY`, `TA_BUSY`, `VGT_BUSY`, `DB_BUSY`, `CB_BUSY`, `GDS_BUSY`, `SPI_BUSY`, `IA_BUSY`, `IA_BUSY_NO_DMA` → graphics;
`CP_BUSY` or `CP_COHERENCY_BUSY` → CP; `GRBM_STATUS2.RLC_BUSY` → RLC; SDMA not idle (`SDMAn_STATUS_REG.IDLE` clear or
`SRBM_STATUS2.SDMA_BUSY`/`SDMA1_BUSY`) → that SDMA engine; `SRBM_STATUS` `IH_BUSY` → IH, `SEM_BUSY` → semaphore, `GRBM_RQ_PENDING`
→ GRBM, `VMC_BUSY` → VM hub, MC busy bits → MC (then dropped, "most likely just busy"). The GFX8 sequence:
1. For every kernel compute queue, with it selected through `SRBM_GFX_CNTL`: deactivate it with dequeue request 2 (section 10.5);
   deselect; wait 50 us.
2. Ungate clocks and power (section 15.2, 15.3).
3. Run the graphics shutdown (section 7.6): unmap the kernel compute queues through the KIQ (`UNMAP_QUEUES` action 1 per queue,
   then a KIQ ring test so the packets are known to be processed); enter RLC safe mode; halt the graphics CP (`CP_ME_CNTL` halt
   bits) and the MECs (`CP_MEC_CNTL` = `MEC_ME1_HALT` | `MEC_ME2_HALT`, wait 50 us); stop the RLC; leave safe mode. The idle waits
   of the normal shutdown are skipped during a reset.
4. `GMCON_DEBUG`: set `GFX_STALL` and `GFX_CLEAR`; wait 100 us.
5. `GRBM_SOFT_RESET`: OR in `SOFT_RESET_RLC`, `_GFX`, `_CP`, `_CPF`, `_CPC`, `_CPG`, read back, wait 100 us, clear them, read back,
   wait 100 us.
6. `SRBM_SOFT_RESET`: the same for `SOFT_RESET_GRBM` and `SOFT_RESET_SEM`.
7. `GMCON_DEBUG`: clear `GFX_STALL` and `GFX_CLEAR`; wait 100 us.
8. Re-initialise: the full graphics bring-up of section 7.4 (RLC, CP, KIQ, graphics ring, compute queues, ring tests), then the
   late-init step (the Carrizo GPR initialisation of section 16.2 runs again, with the preemption condition set so its IB executes),
   then re-enable clock and power gating.

**Memory controller soft reset**: stop MC access (blank displays), `SRBM_SOFT_RESET.SOFT_RESET_MC` (and `SOFT_RESET_VMC` when only
the VM hub is busy; MC only on discrete parts), set, read, 50 us, clear, read, 50 us; reprogram.

**Whole-device reset**:
- APUs (Carrizo, Stoney): there is no whole-device reset; the request returns success without doing anything, so only the
  per-block soft resets are available.
- Topaz, Tonga, Fiji, Polaris 10/11/12, when BACO is supported: a BACO (bus active, chip off) cycle, entry followed at once by
  exit. The `reset_method` module parameter can force BACO or the legacy method; any other value falls back to automatic.
  BACO is supported when the PowerPlay table's platform caps have the BACO bit (0x20000, `ATOM_TONGA_PP_PLATFORM_CAP_BACO` in
  the v1 table of these chips; `ATOM_PP_PLATFORM_CAP_BACO` in the older table) and `CC_BIF_BX_FUSESTRAP0` (0x14D7) bit 1
  (`STRAP_BIF_PX_CAPABLE`) is set. The state is `BACO_CNTL` (0x14E5) bit 6 (`BACO_MODE`): 1 = in BACO. The sequences are host
  register writes, not SMC messages (`tonga_baco.c` serves Topaz and Tonga, `fiji_baco.c` Fiji, `polaris_baco.c` Polaris and
  VegaM; every table, with resolved offsets, is in [VolcanicIslandsPolaris.Baco.md](VolcanicIslandsPolaris.Baco.md)):
  1. If `BACO_MODE` already shows the wanted state, do nothing.
  2. Entry: the GPIO table (pads to inputs: `GPIOPAD_EN`/`PD_EN`/`PU_EN` = 0, `GPIOPAD_MASK` = 0xFF77FFFF; Tonga, Fiji and
     Polaris also the DC GPIO DVO, generic and sync-A pads; Topaz only the first four writes), then reject frame-buffer requests
     (SMC address 0xC0300024 bit 0 = 1, `BIF_FB_EN` = 0), switch clocks to the bus clock (SPLL bypass, then per chip the SPLL and
     MPLL bypass steps), turn off the PLLs and put memory into self-refresh/reset (chip-specific table), on Fiji and Polaris the
     `clk_req_b` table (reference-clock and thermal-monitor clock selects), and finally the BACO entry table on `BACO_CNTL`:
     set `BACO_EN` (bit 0); set `BACO_BIF_SCLK_SWITCH` (bit 18) and wait for it; set `BACO_BCLK_OFF` (bit 1) and wait; clear
     `BACO_ISO_DIS` (bit 2) and wait; clear `BACO_ANA_ISO_DIS` (bit 7) and wait; set `BACO_POWER_OFF` (bit 3) and wait; wait for
     `BACO_MODE` (bit 6) = 1. VegaM uses its own bus-clock and PLL tables.
  3. Exit: wait at least 20 ms after entry (regulator off-to-on time). Set `BACO_RESET_EN` (bit 4); clear `BACO_BCLK_OFF` and
     `BACO_POWER_OFF`; (Topaz: wait 20 ms more); wait for `PWRGOOD_BF` (bit 9); set `BACO_ISO_DIS`; wait for `PWRGOOD_GPIO`,
     `PWRGOOD_MEM` and `PWRGOOD_DVO` (bits 10 to 12 = 0x1C00); set `BACO_ANA_ISO_DIS`; clear `BACO_BIF_SCLK_SWITCH`; clear
     `BACO_RESET_EN`; wait for `RCU_BIF_CONFIG_DONE` (bit 8); clear `BACO_EN`; wait for `BACO_MODE` = 0.
  4. Clear BIOS scratch registers so the next post starts clean: `BIOS_SCRATCH_6` and `_7` (Tonga, Polaris), only `_7` (Topaz),
     all of `BIOS_SCRATCH_0` to `_15` (Fiji).
  5. Every wait polls each 1 ms, at most 5000 times. Only the result of the final entry table, and of the exit and scratch tables,
     is checked: a failed wait there makes the reset fail; failures in the GPIO, clock and PLL tables are ignored. The blocks are
     then re-initialised as after any whole-device reset.

  VegaM has BACO tables but the VI reset selection does not list it, so it always takes the configuration reset.
- Otherwise (always on VegaM) PCI configuration reset:
  1. Set `ATOM_S3_ASIC_GUI_ENGINE_HUNG` (0x20000000) in BIOS scratch register 3 (`BIOS_SCRATCH_0` + 3) so the BIOS knows the
     engine was hung.
  2. Disable bus mastering; write 0x39D5E86B to PCI configuration offset 0x7C; wait 100 us.
  3. Poll `CONFIG_MEMSIZE` every 1 us, up to `usec_timeout`, until it is not 0xFFFFFFFF; then re-enable bus mastering.
  4. Clear the scratch bit again (also on timeout).
  5. Re-post through the BIOS `ASIC_Init` table and re-initialise every block.

### 15.7 Suspend and resume

Suspend runs the shutdown of section 7.6 for each block in reverse bring-up order, after saving the MQDs of all queues (they are
restored verbatim on resume instead of being rebuilt). Resume is the full initialisation of section 7, including firmware loading
through the SMC and, on discrete parts whose power was removed, BIOS posting and MC firmware.

## 16. Quirks and workarounds

### 16.1 Kernel side

| Chips | Condition | Action |
|---|---|---|
| Tonga | committing an MQD by register writes | do not write the EOP read pointer, write pointer and write-pointer-memory registers |
| Topaz, Tonga | MEC doorbell range | `CP_MEC_DOORBELL_RANGE_LOWER/UPPER` are not programmed |
| Topaz | graphics ring | no doorbell; write pointer through `CP_RB0_WPTR` |
| Stoney | reference clock | fixed 100 MHz regardless of BIOS |
| Stoney | SERDES command | keep the existing `BPM_DATA` and `REG_ADDR` fields out of the clear mask (section 6.4) |
| Carrizo | first init | GPR ECC initialisation workaround (section 16.2) |
| Carrizo | rev_id 0, not Bristol | no power gating |
| Polaris 10 | always | SMC `CG_ACLK_CNTL` divider field = 0x18 |
| Polaris 10 | device 67DF revision C7 with subsystem 1002:0B37, 1043:04A8 or 1680:9480 | two I2C writes on BIOS I2C line 0x10, slave address 0x96: register 0x1E = 0xDD, register 0x1F = 0xD0 (voltage regulator configuration) |
| Polaris 12 (not P23), P22 parts | ASPM enable | clear `LC_DISABLE_TRAINING_BIT_ARCH` |
| Polaris 11 device 67EF, Apple subsystem vendor, (subsystem device, revision) = (0190, E3), (018F, C2) or (017A, C7) | boot | force a reset before initialisation |
| Apple subsystem vendor | `MC_VM_FB_LOCATION` base field is 0 | force a reset before initialisation |
| Discrete | SMC already running at load | force a reset before initialisation |
| All with SR-IOV-capable BIOS | | skip MC firmware loading |
| All | PRT enabled | VM fault reporting is lost globally |

### 16.2 Carrizo GPR initialisation

On Carrizo the shader register files have ECC (EDC) and must be written once before first use, or reads raise false errors. After
the rings work, once per power-up:

1. Save `GB_EDC_MODE`; write 0 to it.
2. Build one IB with three compute dispatches. Each consists of: `SET_SH_REG` writes of the register list, `SET_SH_REG` of
   `COMPUTE_PGM_LO/HI` = shader address >> 8, `DISPATCH_DIRECT` with dimensions 8, 1, 1 and initiator `COMPUTE_SHADER_EN`, then
   `EVENT_WRITE` with event type 7 (`CS_PARTIAL_FLUSH`), index 4.

   | Register | VGPR pass | SGPR pass 1 | SGPR pass 2 |
   |---|---|---|---|
   | `COMPUTE_STATIC_THREAD_MGMT_SE0` | 0xFFFFFFFF | 0x0F | 0xF0 |
   | `COMPUTE_RESOURCE_LIMITS` | 0x1000000 | 0x1000000 | 0x1000000 |
   | `COMPUTE_NUM_THREAD_X` | 256 * 4 | 256 * 5 | 256 * 5 |
   | `COMPUTE_NUM_THREAD_Y`, `_Z` | 1 | 1 | 1 |
   | `COMPUTE_PGM_RSRC1` | 0x100004F (64 VGPRs) | 0x240 (80 SGPRs) | 0x240 |
   | `COMPUTE_PGM_RSRC2` | 20 | 20 | 20 |
   | `COMPUTE_USER_DATA_0..9` | 0xEDCEDC00 to 0xEDCEDC09 | same | same |

   The VGPR shader copies user-data SGPRs into every vector register v0 to v63 in turn, then waits and ends; the SGPR shader
   copies SGPRs among the allocated scalar registers (and a few special ones) the same way. Within the IB the command words come
   first, the VGPR shader at the next 256-byte boundary and the SGPR shader at the 256-byte boundary after it. The exact
   instruction words are in `gfx_v8_0.c` (`vgpr_init_compute_shader`, `sgpr_init_compute_shader`); any
   shader that writes all 64 VGPRs (respectively all allocated SGPRs) of each wave serves.
3. Run the IB on the first compute ring and wait for its fence.
4. `GB_EDC_MODE`: `DED_MODE` = 2, `PROP_FED` = 1 (OR'ed into the saved value); `CC_GC_EDC_CONFIG`: `DIS_EDC` = 0 (written with bit 0
   set in the reference driver: value | 1 after clearing the field).
5. Read the EDC error counters once to clear them: `CPC_EDC_ATC_CNT`, `CPC_EDC_SCRATCH_CNT`, `CPC_EDC_UCODE_CNT`, `CPF_EDC_ATC_CNT`,
   `CPF_EDC_ROQ_CNT`, `CPF_EDC_TAG_CNT`, `CPG_EDC_ATC_CNT`, `CPG_EDC_DMA_CNT`, `CPG_EDC_TAG_CNT`, `DC_EDC_CSINVOC_CNT`,
   `DC_EDC_RESTORE_CNT`, `DC_EDC_STATE_CNT`, `GDS_EDC_CNT`, `GDS_EDC_GRBM_CNT`, `GDS_EDC_OA_DED`, `SPI_EDC_CNT`, `SQC_ATC_EDC_GATCL1_CNT`,
   `SQC_EDC_CNT`, `SQ_EDC_DED_CNT`, `SQ_EDC_INFO`, `SQ_EDC_SEC_CNT`, `TCC_EDC_CNT`, `TCP_ATC_EDC_GATCL1_CNT`, `TCP_EDC_CNT`,
   `TD_EDC_CNT` (25 registers, each read once with the default broadcast selection; the driver does not walk SE/SH instances).

This runs in the graphics block's late-init step, after the IB pool exists; if the first compute ring is not ready the step fails
with a busy error. During a GPU reset the ring's preemption condition is set first (and HDP flushed) so the IB is not skipped.

### 16.3 User-space side (Mesa)

| Chips | Problem | Workaround |
|---|---|---|
| Tonga, Topaz | SGPR initialisation bug | always allocate 96 SGPRs per wave |
| Tonga, Topaz | texture-compatible HTILE unsupported | decompress depth before sampling |
| All GFX8 (`has_htile_tc_z_clear_bug_without_stencil` and `_with_stencil`) | in a fast-cleared HTILE tile whose samples are all discarded by a draw (fragment discard, alpha-to-coverage), the tile stays "cleared" but the depth test still widens its Z range, which can flip the top bit of the encoded maximum Z (depth-only encoding) or base Z (depth+stencil encoding); a texture read through TC-compatible HTILE then returns the inverted clear value (1.0 instead of 0.0) | use the depth+stencil HTILE encoding (`DB_STENCIL_INFO.TILE_STENCIL_DISABLE` = 0) even for depth-only surfaces, where Z is stored as base and delta, and set `DB_Z_INFO.ZRANGE_PRECISION` (bit 31) = 0 (base is the minimum) after a fast clear to 0.0 and 1 (base is the maximum) after a clear to 1.0, so that only the delta widens and the base, which carries the clear value, stays. RADV keeps the last clear value per mip level in a 4-byte metadata word; its default `DB_Z_INFO` has `ZRANGE_PRECISION` = 1, and when the value is unknown at record time it emits a `COND_EXEC` on that word guarding a 3-dword `SET_CONTEXT_REG` that writes `DB_Z_INFO` with the bit cleared (radeonsi decides on the CPU). Mesa cites AMD's PAL (`DepthStencilView::UpdateZRangePrecision`) for the rule (`ac_gpu_info.c`) |
| Hawaii (GFX7), Tonga, Fiji (`has_streamout_vgt_hang_bug`) | the VGT can hang when draws run with stream-out enabled | after every draw while stream-out is enabled, emit `EVENT_WRITE` `VGT_STREAMOUT_SYNC` (event 8, index 0); not needed on Polaris, Carrizo, Stoney, Topaz |
| Polaris 10/11/12 | the small-primitive filter misbehaves with programmed sample locations | disable the filter (`PA_SU_SMALL_PRIM_FILTER_CNTL`) when sample locations are non-default |
| Up to Polaris 12 | small-primitive filter and lines | set `LINE_FILTER_DISABLE` |
| Tonga, Topaz (`has_async_compute_threadgroup_bug`) | on a compute queue (not the graphics ring), dispatches with large thread groups misbehave (Mesa's comment in `ac_gpu_info.c` names thread groups above 4096 threads) | on compute queues, issue the dispatch in thread units: multiply each group count by the group size in that dimension and set `COMPUTE_DISPATCH_INITIATOR.USE_THREAD_DIMENSIONS` (bit 5), with `PARTIAL_TG_EN` for partial groups |
| Fiji | rendering to a sparse target faults on unmapped pages | sparse render targets not offered |
| Carrizo, Stoney | Vulkan conformance tests hang on Stoney in Mesa's CI (the hardware itself has PRT, section 9.5) | sparse resources not offered on these APUs (Mesa `has_sparse`) |
| All but Stoney | vertex attribute alpha of 2_10_10_10 signed formats is not adjusted by hardware | fix up in the vertex shader |
| All but Stoney (`has_unpacked_d16`) | the shader's 16-bit-data buffer and image memory instructions (`*_FORMAT_D16_*`, "d16" loads and stores) use one 32-bit VGPR per 16-bit component, data in the low half ("unpacked"); Stoney (GFX8.1) and GFX9 pack two components per VGPR. This concerns shader memory operations, not depth surfaces | the shader compiler must emit unpacked d16 operands on these chips |
| Tonga, Topaz, Carrizo, Stoney (not Fiji, Polaris, VegaM) | CP DMA copies with unaligned addresses or sizes are very slow | align: copy the unaligned head and tail separately |
| All GFX8 | a CP DMA "prefetch" (copy with no real destination) writes memory | do not use CP DMA to prefetch shader or buffer data into the caches |
| All GFX8 | CP DMA on unmapped sparse pages neither reads zero nor discards writes, and can hang | never run `CP_DMA`/`DMA_DATA` over unbacked PRT ranges |
| Fiji | some boards report macro-tile mode 0 as 0xE8 (an early-BIOS table) | use raster config 0x16000012 and raster config 1 0x0000002A instead of the kernel's values |
| Carrizo, Stoney | fewer off-chip tessellation buffers | at most 63 work-group buffers per SE (127 on the other GFX8 chips); the buffer size stays 8K dwords |
| Stoney | 16 LDS banks | LDS size limits halve |

## 17. Kernel-to-user interface

The GFX8 parts use the common amdgpu interface ([AmdgpuCore.md](AmdgpuCore.md)): buffer objects, per-process VM with explicit
map/unmap, contexts, command submission of IB chunks to a ring type (GFX, COMPUTE, DMA, UVD, VCE), fences and sync objects, and an
INFO query. What user space needs from the kernel that is specific to this family:

| Information | Source in the hardware |
|---|---|
| Family (`AMDGPU_FAMILY_VI` = 130 for discrete, `AMDGPU_FAMILY_CZ` = 135 for the APUs), external revision, PCI device and revision | section 1.3 |
| `GB_ADDR_CONFIG`; `GB_TILE_MODE0..31`; `GB_MACROTILE_MODE0..15` | section 7.4.2; user space cannot read these itself |
| `PA_SC_RASTER_CONFIG`, `PA_SC_RASTER_CONFIG_1` and the backend-disable registers per SE/SH; enabled RB mask | section 7.4.3 |
| CU bitmap per SE/SH, CUs active, always-on CU mask, wave/SIMD/LDS figures | section 7.4.2 step 5 |
| Shader engines, SH per SE, backends, tile pipes, GPRs, hardware contexts, GS thread count, texture channel caches | section 1.4 |
| Firmware versions and feature versions: PFP, ME, CE, MEC, MEC2, RLC, SDMA0/1, UVD, VCE, SMC | file headers (section 8.2) |
| VRAM type and width, VRAM and GTT sizes, GPU virtual address range and alignment | sections 7.2, 9.1 |
| A register read ioctl limited to an allow-list | `GRBM_STATUS`, `GRBM_STATUS2`, `GRBM_STATUS_SE0..3`, `SRBM_STATUS`, `SRBM_STATUS2`, `SRBM_STATUS3`, `SDMA0_STATUS_REG` and SDMA1's, `CP_STAT`, `CP_STALLED_STAT1..3`, `CP_CPF_BUSY_STAT`, `CP_CPF_STALLED_STAT1`, `CP_CPF_STATUS`, `CP_CPC_BUSY_STAT`, `CP_CPC_STALLED_STAT1`, `CP_CPC_STATUS`, `GB_ADDR_CONFIG`, `MC_ARB_RAMCFG`, the tile and macro-tile tables, and per SE/SH (through the GRBM index) `CC_RB_BACKEND_DISABLE`, `GC_USER_RB_BACKEND_DISABLE`, `PA_SC_RASTER_CONFIG`, `PA_SC_RASTER_CONFIG_1` |
| Video capabilities | section 13.3 |

Rules user space relies on: IBs are dword streams of PM4 (GFX/COMPUTE) or SDMA packets (DMA), padded by user space to the ring's
IB alignment (8 dwords on SDMA; type-2 or type-3 NOPs on PM4); a GFX submission may carry a CE IB and a preamble IB flagged as
such; the kernel may skip a preamble IB when no context switch happened; privileged registers and packets fault (sources 184, 185)
rather than being filtered by parsing.

## 18. Implementation checklist

1. **Probe**: match the PCI ID, map BAR 5, read the revision, pick the chip constants. Test: `CONFIG_MEMSIZE` reads a plausible size.
2. **BIOS**: fetch the ROM (section 7.0), parse the tables ([AtomBios.md](AtomBios.md)), post the card if needed. Test: ROM checksum,
   BIOS scratch registers show posted.
3. **Indirect access**: implement the SMC, PCIE, and instance-select helpers with locks. Test: read `PCIE_EFUSE4`, SMC rev register.
4. **GMC**: golden tables, address map, MC firmware (Tonga, Polaris), VRAM size/type. Test: write and read back VRAM through BAR 0
   with an HDP flush.
5. **GART**: allocate the table, enable contexts 0 and 1 (section 9.2). Test: map a system page, read it through a GPU-side copy
   later; no VM fault interrupts.
6. **IH**: ring, enable, handler (section 14.1). Test: provoke a known interrupt (for example an SDMA trap later) and see one entry.
7. **SMC firmware and loader**: start the SMC, hand over the table of contents, wait for the load status (section 8.3). Test: the
   status mask matches.
8. **SDMA**: bring-up and ring test (section 13.2), then fence + trap interrupt, then copy, fill and PTE packets. Test: copy between
   two buffers and compare; fill pattern check.
9. **GFX constants, RLC, graphics ring**: sections 7.4.1 to 7.4.7 step 3. Test: scratch-register ring test; clear-state submission
   completes (read pointer reaches write pointer); idle status reached.
10. **KIQ and compute queues**: sections 10.5, 10.6. Test: KIQ ring test, then ring test on each mapped queue.
11. **Fences and IBs**: `EVENT_WRITE_EOP` / `RELEASE_MEM` with interrupts; IB test with `WRITE_DATA`. Test: sequence numbers appear
    in memory, one interrupt per fence with the right ring ID.
12. **User VMs**: two-level tables, page-directory switch and flush from the ring (section 9.4), fault reporting. Test: an IB in a
    non-zero VMID writes memory; an unmapped access produces source 146/147 with the right address and VMID.
13. **First triangle**: preamble, one colour target (linear or 1D-tiled first, then 2D macro-tiled with the kernel's tile table),
    a trivial VS/PS, `DRAW_INDEX_AUTO`. Then depth with HTILE, then DCC/CMASK fast clears, MSAA with FMASK.
14. **Compute dispatch**: `DISPATCH_DIRECT` on a compute ring writing a buffer.
15. **Carrizo GPR workaround**, then EDC interrupts.
16. **Clock gating**, then **power gating** (APUs, Polaris 11/12), each checked by running the ring and IB tests again and by a
    long idle/busy alternation.
17. **Reset paths**: soft reset after a deliberately hung IB (infinite loop shader; kill with `SQ_CMD`, then soft reset), then whole
    device reset, then suspend/resume.
18. **Display, UVD, VCE**: per their documents.
19. **Whole-device reset**: BACO cycle where supported, else configuration reset (section 15.6). Test: `BACO_CNTL.BACO_MODE`
    goes to 1 and back to 0, `CONFIG_MEMSIZE` reads valid afterwards, and the ring tests pass again.
20. **User compute queues**: HIQ, `SET_RESOURCES`, `MAP_PROCESS`, `MAP_QUEUES`, CWSR
    ([VolcanicIslandsPolaris.Kfd.md](VolcanicIslandsPolaris.Kfd.md)). Test: a user queue runs a dispatch through its doorbell, is
    preempted with `UNMAP_QUEUES` and resumes with the same result.
21. **Debug and profiling**: wave dumps and performance counters
    ([VolcanicIslandsPolaris.Debug.md](VolcanicIslandsPolaris.Debug.md)). Test: a hung shader's PC and SGPRs read back match the
    shader; `SQ_PERFCOUNTER` for waves counts the dispatched wave count.

## 19. Open gaps

Nothing in this document has been checked against real hardware. Areas that earlier versions listed as missing are now written:
surface addressing (section 9.7), Topaz blocks (7.8), the audio co-processor (13.4), SR-IOV guest (13.5), BACO (15.6 and the Baco
companion), descriptors and barriers including bit 31 of the coherence word (Descriptors companion), the compute scheduler and the
context-save area layout (Kfd companion), wave dumps, performance counters and the thread-trace set-up (Debug companion), and the
performance-counter event names (PerfCounters companion). The SMU7 and SMU8 firmware interfaces, PowerPlay tables, DPM and thermal
control are in [FirmwarePspSmu.md](FirmwarePspSmu.md) and [FirmwarePspSmu.TablesSmu7.md](FirmwarePspSmu.TablesSmu7.md), and the
UVD, VCE and DCE programming sequences in [VideoCodecs.md](VideoCodecs.md) and [DisplayCore.md](DisplayCore.md); they are not
repeated here.

No public source (searched; nothing found):

- **SR-IOV host side**: the physical-function driver (VF creation and scheduling, the host end of the mailbox) is not in mainline
  Linux. A search of the reference trees for the mailbox message codes and registers found only the guest driver and the register
  headers. Only the guest side is described (section 13.5). AMD once published a separate host driver for the FirePro S7150
  (Tonga), which was not available here.
- **SPM (streaming performance monitor) on GFX8**: the registers exist (Debug companion 2.3), but neither Mesa driver enables SPM
  below GFX10 and no other source read programs it on GFX8, so no tested sequence is known.

Hardware internals a driver does not need:

- **What each performance-counter event counts**: the names and numbers are in the PerfCounters companion; one-line descriptions
  are not in Linux, Mesa or PAL 18.40. Tools that need them use AMD's GPUPerfAPI tables.
- **The SQ thread-trace token format**: the buffer is written by hardware and decoded by external tools (Radeon GPU Profiler); the
  driver only sets the trace up, starts, stops and copies it (Debug companion 2.4).
- **The CWSR control-stack entry format**: the control stack is written and read only by the CP; the driver sizes it and points the
  MQD at it (Kfd companion, section 7).

Needs a hardware test (behaviour documented, but only hardware can settle it):

1. Ring and IB padding (section 10.2): whether 16-dword alignment (the `radeon` GFX7 value) suffices instead of the 256-dword
   convention. Test: submit graphics and compute IBs padded to 8, 16 and 256 dwords under load and compare hangs.
2. `SET_UCONFIG_REG` bits 31:28 on GFX8 (section 11.3): whether the CP reads or ignores the index Mesa writes for
   `VGT_PRIMITIVE_TYPE`. Test: draw with index 0 and index 1 and compare the primitive type the VGT uses.
3. Source 178 and `GENERIC2` (sections 10.4, 14.2): whether a KIQ write of 0x20000000 to `CPC_INT_STATUS` with
   `CPC_INT_CNTL.GENERIC2_INT_ENABLE` set raises IH source 178. Test: enable the bit, issue the write, watch the IH ring.
4. The SDMA NOP before FENCE and POLL_REGMEM (section 13.1): which SDMA 3.x condition it avoids. Test: run SDMA 3 fences and
   register polls without the NOP under stress on Tonga, Fiji and Polaris and watch for hangs.
5. `CG_CLKPIN_CNTL` versus `CG_CLKPIN_CNTL_2` in the ASPM clock-request step (section 15.5): read both SMC registers before and
   after the step, with and without the GFX7-style write, and check link power states and the reference clock.
6. VGPR read-back on GFX8 (Debug companion 1): no GFX8 header defines a VGPR window in the SQ indirect space and the GFX8 driver
   reads none. Test: on a halted wave, write `SQ_IND_INDEX` with the GFX9 VGPR offset layout and see whether `SQ_IND_DATA`
   returns VGPR contents that a test shader wrote.

Known limits of the companions: the kernel-register companion is generated by matching register names used in the driver sources
against the headers, so a register the drivers never name is absent; the Mesa register companion lists a register as "8, 8.1" only
by presence in the two JSON databases.
