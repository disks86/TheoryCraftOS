# AMD GFX10 / RDNA1: Navi 10, Navi 12, Navi 14 and Cyan Skillfish

This document describes the first RDNA generation of AMD graphics processors (graphics core "GC 10.1", called GFX10 in user-mode
drivers): the discrete Navi 10, Navi 12 and Navi 14 chips and the Cyan Skillfish APU. It covers what is specific to this generation: the
chip identification, the register map, the bring-up of the graphics core (RLC, command processor, queues), the SDMA 5.0 engine, the two
address-translation hubs, the IH 5.0 interrupt ring, the NBIO 2.3 bus interface, and the render state of GFX10 including the
next-generation geometry pipeline (NGG), which first appears here.

The parts shared with other amdgpu-era chips are in their own documents and are only summarised here:

- [AmdgpuCore.md](AmdgpuCore.md): device model, IP discovery table, memory manager, command submission interface, scheduler.
- [FirmwarePspSmu.md](FirmwarePspSmu.md): firmware container formats, the PSP boot and load protocol, the SMU message interface.
- [AtomBios.md](AtomBios.md): the video BIOS tables and command interpreter.
- [DisplayCore.md](DisplayCore.md): the DCN display block (Navi1x uses DCN 2.0).
- [VideoCodecs.md](VideoCodecs.md): VCN and JPEG engines (Navi1x uses VCN 2.0 and JPEG 2.0).
- [GcnShaderIsa.md](GcnShaderIsa.md): the shader instruction set.
- [Vega.md](Vega.md) (GFX9, the predecessor) and [Navi2x.md](Navi2x.md) (GFX10.3, the successor) for comparison.

Long lists are in four companion files generated from the reference headers:

- [Navi1x.Registers.md](Navi1x.Registers.md): the 1915 graphics-core registers of GFX10 that user-mode drivers know (privileged,
  config, SH, context and user-config ranges), every bit field and enumerated value, and the buffer, image and sampler descriptor words.
- [Navi1x.KernelRegisters.md](Navi1x.KernelRegisters.md): every register the kernel-side bring-up touches, per IP block (GC 10.1
  including SDMA and GFXHUB, MMHUB 2.0, OSSSYS 5.0, NBIO 2.3, ATHUB 2.0, HDP 5.0, SMUIO 11.0, MP 11.0, THM 11.0), with segment, dword
  index, MMIO byte offset and fields.
- [Navi1x.GoldenRegisters.md](Navi1x.GoldenRegisters.md): the per-chip golden register tables (graphics core, RLC SPM sample delays,
  SDMA) and the clear-state context register defaults.
- [Navi1x.Structures.md](Navi1x.Structures.md): the memory queue descriptors (graphics, compute, SDMA), the context-save metadata
  layouts, every SDMA 5.0 packet and the PM4 type-3 opcode list.

## 1. Scope and identification

### 1.1 Chips covered

All devices have PCI vendor ID `0x1002`.

| Chip | PCI device IDs | Products (typical) | Kind | GC version | User-mode level |
|---|---|---|---|---|---|
| Navi 10 | `0x7310`, `0x7312`, `0x7318`, `0x7319`, `0x731A`, `0x731B`, `0x731E`, `0x731F` | Radeon RX 5600/5700, Pro W5700 | discrete | 10.1.10 | GFX10 |
| Navi 14 | `0x7340`, `0x7341`, `0x7347`, `0x734F` | Radeon RX 5300/5500, Pro W5500 | discrete | 10.1.1 | GFX10 |
| Navi 12 | `0x7360`, `0x7362` | Radeon Pro 5600M, cloud (SR-IOV) parts | discrete | 10.1.2 | GFX10 |
| Cyan Skillfish | `0x13DB`, `0x13F9`, `0x13FA`, `0x13FB`, `0x13FC` | AMD BC-250 and related boards | APU | 10.1.3 | GFX10 ("GFX1013") |
| Cyan Skillfish 2 | `0x13FE`, `0x143F` | same family, later revision | APU | 10.1.3 / 10.1.4 | GFX10 ("GFX1013") |

Cyan Skillfish is a GFX10 core with the ray-tracing shader instructions of GFX10.3 added (image BVH intersection); everything else
behaves as Navi 10. The two device IDs `0x13FE` and `0x143F` are the "2" variant, which has an IP discovery table and loads firmware
through the PSP; the other Cyan Skillfish IDs have no discovery table (section 7.1).

The kernel reports graphics IP version 10.1 for all of these; some kernels report a wrong minor version, so a user-mode driver that
identifies the chip as one of the families above should treat the graphics level as "10.1" whatever is reported.

### 1.2 Revision identification

The silicon revision is the 4-bit field `STRAP_ATI_REV_ID_DEV0_F0` of NBIO register `RCC_DEV0_EPF0_STRAP0` (segment 2 index `0x0011`,
MMIO `0x034C4`); read it with a mask-and-shift using the field position given in
[Navi1x.KernelRegisters.md](Navi1x.KernelRegisters.md). Under SR-IOV on Navi 12 the strap is not readable and the revision is taken as 0.
The "external revision" that user-mode address libraries use to tell the chips apart is derived from it:

| Chip | External revision | Range used to recognise the chip (family `0x8F`, "NV") |
|---|---|---|
| Navi 10 | revision + `0x01` | `0x01 <= x < 0x0A` |
| Navi 12 | revision + `0x0A` | `0x0A <= x < 0x14` |
| Navi 14 | revision + `0x14` | `0x14 <= x < 0x28` |
| Cyan Skillfish | revision + `0x82` | `0x82 <= x < 0x86` |

The PCI revision ID (configuration space offset 8) is a separate value that selects the product variant; it matters in two places:
graphics power-off (GFXOFF) is allowed on Navi 10 only for PCI revisions `0xC2` and `0xC3`, and Navi 14 device `0x7340` with a PCI
revision other than `0x00` uses the plain command-processor firmware set while every other Navi 14 (all other device IDs, and
`0x7340` revision `0x00`) uses the workstation ("wks") set (section 8).

### 1.3 IP block versions

Each chip is a collection of IP blocks; the version of each decides which register layout and sequence applies.

| Block | Navi 10 | Navi 14 | Navi 12 | Cyan Skillfish | Purpose |
|---|---|---|---|---|---|
| GC (graphics core) | 10.1.10 | 10.1.1 | 10.1.2 | 10.1.3 (10.1.4 on some "2" parts) | 3D, compute, RLC, GFXHUB |
| SDMA | 5.0.0 | 5.0.2 | 5.0.5 | 5.0.1 | copy/fill engine, 2 instances |
| MMHUB | 2.0.0 | 2.0.2 | 2.0.x | 2.0.3 | address translation for multimedia |
| ATHUB | 2.0.0 | 2.0.2 | 2.0.x | 2.0.3 | address translation service hub |
| OSSSYS (IH) | 5.0.0 | 5.0.2 | 5.0.x | 5.0.1 | interrupt handler ring |
| HDP | 5.0.0 | 5.0.2 | 5.0.x | 5.0.1 | host data path (BAR access to memory) |
| NBIO | 2.3.0 | 2.3.2 | 2.3.1 | 2.1.1 | PCIe bus interface, doorbells, straps |
| MP0 (PSP) / MP1 (SMU) | 11.0.0 | 11.0.5 | 11.0.9 | 11.0.8 | security processor, power management |
| THM | 11.0.x | 11.0.x | 11.0.x | 11.0.1 | thermal |
| SMUIO | 11.0.0 | 11.0.x | 11.0.x | 11.0.8 | SMU I/O: clock counter, I2C, GPIO |
| DF | 3.5.x | 3.5.x | 3.5.x | 3.5.0 | data fabric |
| UMC | 8.x | 8.x | 8.x | 8.1.1 | memory controller |
| VCN | 2.0.0 | 2.0.2 | 2.0.2 | 2.0.3 (present, not driven) | video decode/encode |
| DCN | 2.0.0 | 2.0.x | 2.0.x | 2.0.3 ("2" variant only; the fixed table of the other variant lists no display block) | display |

Entries written "x" are the minor revisions reported by the chip's discovery table and were not read out of a table in the sources
(unverified); the code paths that depend on them only test the major and minor numbers. The Navi 14 and Navi 12 MP versions are
assigned as listed in the reference sources' comments (unverified against a discovery dump).

## 2. Sources

Linux kernel, `drivers/gpu/drm/amd/` (commit 21eda3ea, 7.4-rc7):

- `amdgpu/amdgpu_drv.c` (PCI ID table), `amdgpu/amdgpu_device.c`, `amdgpu/amdgpu_discovery.c` (IP versions, block list, the fixed
  Cyan Skillfish table), `amdgpu/nv.c` and `nv.h` (SoC bring-up, reset, clock-gating flags, video capabilities),
  `amdgpu/soc15.c` (golden-register write rule), `amdgpu/soc15_common.h`.
- `amdgpu/gfx_v10_0.c` (graphics core), `amdgpu/nvd.h` (PM4 packets), `amdgpu/clearstate_gfx10.h`,
  `include/v10_structs.h` (queue descriptors and context-save metadata).
- `amdgpu/sdma_v5_0.c`, `amdgpu/navi10_sdma_pkt_open.h`.
- `amdgpu/gmc_v10_0.c`, `amdgpu/gfxhub_v2_0.c`, `amdgpu/mmhub_v2_0.c`, `amdgpu/amdgpu_vm.h` (page-table entry bits),
  `amdgpu/athub_v2_0.c`, `amdgpu/hdp_v5_0.c`.
- `amdgpu/navi10_ih.c`, `amdgpu/amdgpu_irq.h`, `include/soc15_ih_clientid.h`, `include/ivsrcid/gfx/irqsrcs_gfx_10_1.h`,
  `include/ivsrcid/sdma0/irqsrcs_sdma0_5_0.h`.
- `amdgpu/nbio_v2_3.c`, `amdgpu/amdgpu_doorbell.h`, `amdgpu/smuio_v11_0.c`, `amdgpu/psp_v11_0.c`, `amdgpu/amdgpu_ucode.c`,
  `amdgpu/amdgpu_vcn.c`, `amdgpu/vcn_v2_0.c`, `amdgpu/jpeg_v2_0.c`, `amdgpu/mxgpu_nv.c`.
- `pm/swsmu/smu11/navi10_ppt.c`, `pm/swsmu/smu11/cyan_skillfish_ppt.c`, `pm/swsmu/smu11/smu_v11_0.c`.
- Register headers `include/asic_reg/gc/gc_10_1_0_{offset,sh_mask}.h`, `mmhub/mmhub_2_0_0_*`, `oss/osssys_5_0_0_*`,
  `nbio/nbio_2_3_*`, `athub/athub_2_0_0_*`, `hdp/hdp_5_0_0_*`, `smuio/smuio_11_0_0_*`, `mp/mp_11_0_*`, `thm/thm_11_0_2_*`,
  and `include/navi10_ip_offset.h`, `navi12_ip_offset.h`, `navi14_ip_offset.h`, `cyan_skillfish_ip_offset.h` (segment bases).

Mesa, `src/amd/` and `src/gallium/drivers/radeonsi/` (commit 3a97c266, 27.0.0-devel):

- `common/amd_family.h`, `common/ac_gpu_info.c` (limits and hardware bug flags), `addrlib/src/amdgpu_asic_addr.h` (revision ranges).
- `registers/gfx10.json`, `registers/gfx10-rsrc.json`, `registers/pkt3.json`, `common/sid.h` (packet header).
- `common/ac_cmdbuf.c` (state preamble), `common/ac_descriptors.c` (descriptors, colour and depth surface registers),
  `common/ac_surface.c` and `addrlib/` (surface layout), `common/ac_shader_util.c` (NGG subgroup sizing),
  `common/ac_shader_args.h` and `common/nir/ac_nir_lower_ngg*.c`, `common/nir/ac_nir_prerast_utils.c` (NGG shader interface).
- `vulkan/radv_shader.c`, `vulkan/radv_shader_graphics.c`, `vulkan/radv_cmd_buffer.c` (shader and stage registers, draw and
  dispatch packets), `vulkan/radv_dgc.c`, `vulkan/radv_queue.c`, `gallium/drivers/radeonsi/gfx/si_state_shaders.cpp`,
  `gallium/drivers/radeonsi/si_state.c`, `gallium/drivers/radeonsi/si_state_draw.cpp`.
- `common/ac_barrier.c`, `common/ac_cmdbuf_cp.c`, `common/ac_cmdbuf.h` (barriers, GCR control, `ACQUIRE_MEM`/`RELEASE_MEM`),
  `common/nir/ac_nir_lower_intrinsics_to_args.c` (NGG input register fields).

## 3. Hardware overview

A Navi1x chip contains:

- **Graphics core (GC 10.1).** Geometry engine (GE), primitive assembly and scan converter (PA, SC), shader processor input (SPI),
  shader engines with compute units arranged as work-group processors (WGP: two compute units sharing one L1 cache), depth block (DB),
  colour block (CB), the texture and data caches (per-WGP L0/L1 called TCP/GL1, per-chip GL2, plus the instruction cache GLI, the
  vertex cache GLV, the constant cache GLK and the metadata cache GLM), and the parameter cache that holds vertex attributes for
  the pixel shader.
- **Command processor (CP).** Micro-coded engines that parse PM4 command streams: PFP (pre-fetch parser), ME (micro engine) and CE
  (constant engine) for graphics, and two MEC (micro engine compute) instances. The first MEC also runs the kernel interface queue
  (KIQ) through which queues are mapped and unmapped.
- **RLC.** A micro-controller that owns power and clock gating of the graphics core, the "safe mode" handshake for register writes
  that must not race gating, the save/restore machine (SRM) and the streaming performance monitor (SPM).
- **GFXHUB (UTCL2 inside GC) and MMHUB.** Two page-table walkers with identical register layouts, one serving graphics, compute and
  SDMA, the other serving video and display. Each has 16 address spaces (VMID 0-15) and 18 TLB invalidation engines.
- **SDMA 5.0.** Two DMA engines for copies, fills and page-table updates, each with its own ring.
- **IH (OSSSYS 5.0).** Collects interrupt vectors from all blocks into a ring in memory.
- **NBIO 2.3.** The PCIe endpoint: configuration straps, doorbell routing, the HDP flush handshake, an index/data pair for the SMN
  (system management network) address space.
- **PSP (MP0) and SMU (MP1).** Security processor that authenticates and loads firmware, and the power-management controller.
- **VCN 2.0 / JPEG 2.0** video engines and the **DCN 2.0** display block.

Hardware limits and layout constants that a driver needs:

| Property | Navi 10 | Navi 12 | Navi 14 | Cyan Skillfish |
|---|---|---|---|---|
| Parameter-cache lines (`pc_lines`) | 1024 | 1024 | 512 | 1024 |
| Binning max allocation count (`pc_lines / 3`) | 341 | 341 | 170 | 341 |
| Hardware contexts | 8 | 8 | 8 | 8 |
| Waves per SIMD (max) | 20 | 20 | 20 | 20 |
| Physical wave64 VGPRs per SIMD | 512 | 512 | 512 | 512 |
| Scalar registers per wave | 108 | 108 | 108 | 108 |
| SIMDs per compute unit | 2 | 2 | 2 | 2 |
| GL2 / shared-memory cache line | 128 bytes | 128 bytes | 128 bytes | 128 bytes |
| Max work groups per shader engine | 128 | 128 | 128 | 128 |
| Image BVH intersect instruction | no | no | no | yes |
| Accelerated dot-product instructions (`V_DOT*`) | no | yes | yes | no |
| SDMA copies of compressed (DCC/HTILE) surfaces | no | yes | yes | no |

VGPR allocation granularity is 4 registers for wave64 (8 for wave32). The number of shader engines, render backends and pipes is not
a constant: read it from `GB_ADDR_CONFIG` (section 5.3) and the render-backend disable registers (section 7.5). Shader-engine
harvesting does not occur on these chips (all shader engines are present), but individual WGPs and render backends can be disabled by
fuses.

## 4. Bus resources

| Resource | Use |
|---|---|
| BAR 0 (64-bit, prefetchable) | Frame-buffer aperture: CPU window onto video memory through HDP |
| BAR 2 (64-bit, prefetchable) | Doorbell aperture: array of 32-bit doorbell slots |
| BAR 4 (I/O) | Legacy I/O ports (not needed) |
| BAR 5 (32-bit memory) | Register aperture (MMIO), at least 512 KiB |
| Expansion ROM | Video BIOS (discrete chips); APU BIOS comes from ACPI/UEFI tables, see [AtomBios.md](AtomBios.md) |
| Interrupt | One MSI or MSI-X vector; all sources arrive through the IH ring |

DMA addressing is 44 bits wide. The chip must be a bus master before the IH ring is enabled. The video-memory size in megabytes is
readable from NBIO `RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE` (MMIO `0x0378C`); a value of `0xFFFFFFFF` means the chip has not come out of
reset yet.

### 4.1 Doorbells

A doorbell is a 32-bit slot in BAR 2; rings use 64-bit doorbells that span two consecutive slots. Assignments are given as 64-bit
doorbell numbers; the slot (dword) index programmed into hardware registers is the number times 2, and the byte offset in BAR 2 is the
number times 8.

| 64-bit doorbell | Owner |
|---|---|
| `0x000` | KIQ |
| `0x001`, `0x002` | HIQ, DIQ (unused by a simple driver) |
| `0x003`-`0x00A` | Compute rings 0-7 |
| `0x00B`, `0x00C` | MES rings (not used on GC 10.1) |
| `0x00D`-`0x08A` | User-mode compute queues |
| `0x08B`, `0x08C` | Graphics rings 0 and 1 |
| `0x08D`-`0x0FF` | User-mode graphics queues |
| `0x100`, `0x10A`, `0x114`, `0x11E` | SDMA engines 0-3 (10 doorbells each; Navi1x has engines 0 and 1) |
| `0x178` | IH ring read pointer |
| `0x188`-`0x18F` | VCN: each 64-bit doorbell holds two 32-bit ring doorbells (low half and high half); Navi1x uses `0x188`-`0x18B` |
| `0x190` | VPE (not present on Navi1x); last assigned |

The first doorbell that does not belong to the command processor is `0x100`. Each block must be told which doorbell range it owns
(`CP_RB_DOORBELL_RANGE_*`, `CP_MEC_DOORBELL_RANGE_*`, the NBIO `BIF_*_DOORBELL_RANGE` registers), or writes are ignored.

## 5. Register reference

### 5.1 Addressing

Registers are 32 bits wide and are named by a **dword index**; the MMIO byte offset in BAR 5 is the dword index times 4. Each IP
block's registers are numbered relative to up to five **segment bases**, so a register is written "segment:offset" and its dword
index is `base[segment] + offset`. The bases come from the IP discovery table ([AmdgpuCore.md](AmdgpuCore.md)); the values for these
chips are:

| Block | Segment bases (dword index) |
|---|---|
| GC (also SDMA0/1 and GFXHUB) | 0: `0x1260`, 1: `0xA000` (Navi 12/14 list a third base `0x02402C00`, unused here) |
| MMHUB | 0: `0x1A000` |
| ATHUB | 0: `0x0C00` (every ATHUB 2.0 register in the headers uses segment 0) |
| HDP | 0: `0x0F20` |
| OSSSYS (IH) | 0: `0x10A0` |
| NBIO | 0: `0x0000`, 1: `0x0014`, 2: `0x0D20`, 3: `0x10400` |
| MP0 / MP1 | 0: `0x16000` |
| THM | 0: `0x16600` |
| SMUIO | 0: `0x16800`, 1: `0x16A00` |
| DF | 0: `0x7000` |
| VCN/UVD | 0: `0x7800`, 1: `0x7E00` |
| DCN/DMU | 0: `0x0012`, 1: `0x00C0`, 2: `0x34C0`, 3: `0x9000` |
| CLK | `0x16C00`, `0x16E00`, `0x17000`, `0x17200`, `0x17E00`, `0x1B000` |
| FUSE | `0x17400` |
| UMC | `0x14000` |

Example: `GRBM_GFX_INDEX` is GC segment 1 offset `0x2200`, dword index `0xA000 + 0x2200 = 0xC200`, MMIO byte `0x30800`.

Registers above the end of BAR 5 (and all SMN addresses) are reached indirectly (section 6.2).

The graphics-core registers have a second, older numbering used in PM4 packets and in user-mode register lists: a **byte address**
such as `0x028A44`. For GC registers the byte address divided by 4 equals the dword index computed above (the GC segment bases were
chosen for that), so [Navi1x.Registers.md](Navi1x.Registers.md) (byte addresses) and
[Navi1x.KernelRegisters.md](Navi1x.KernelRegisters.md) (segment, index, MMIO byte) describe the same space. The ranges are:

| Byte address range | Name | Written with packet | Contents |
|---|---|---|---|
| below `0x8000` | privileged / system | direct MMIO only | SDMA, IH, HDP, NBIO, and so on |
| `0x8000`-`0xAFFF` | config | `SET_CONFIG_REG` (base index `0x2000`) | GRBM, CP global, GB_ADDR_CONFIG, SH_MEM |
| `0xB000`-`0xBFFF` | SH (shader) | `SET_SH_REG` (base `0x2C00`) | per-stage program address, resources, user data, compute dispatch |
| `0xC000`-`0xCFFF` | CP queue / privileged | direct MMIO | HQD, MQD, interrupt control, doorbells |
| `0x28000`-`0x28FFF` | context | `SET_CONTEXT_REG` (base `0xA000`) | render state, 8 hardware copies switched per context |
| `0x30000`-`0x3FFFF` | user config | `SET_UCONFIG_REG` (base `0xC000`) | GE, VGT, CP scratch, RLC, performance counters |

A `SET_*_REG` packet carries `(dword index - base index)` in its first payload dword followed by consecutive register values.

### 5.2 SDMA and second instances

SDMA registers use the GC segment bases. Instance 1 is at instance 0's offset plus `0x600` dwords, except the hypervisor-owned block
at segment 1 offsets `0x5880`-`0x5893` (microcode address/data and related), where instance 1 is at plus `0x20`. Cyan Skillfish follows
the same rule.

GFXHUB registers have prefix `GCVM_`/`GCMC_`; MMHUB has the same registers with prefix `MMVM_`/`MMMC_` at the MMHUB base. Per-context
registers are arrays with a fixed stride:

| Register family | Stride (dwords) per VMID |
|---|---|
| `*VM_CONTEXTn_CNTL` | 1 |
| `*VM_CONTEXTn_PAGE_TABLE_BASE_ADDR_LO32/HI32` | 2 |
| `*VM_CONTEXTn_PAGE_TABLE_START_ADDR_LO32/HI32`, `..._END_ADDR_...` | 2 |
| `*VM_INVALIDATE_ENGn_REQ`, `_ACK`, `_SEM` | 1 (18 engines) |
| `*VM_INVALIDATE_ENGn_ADDR_RANGE_LO32/HI32` | 2 |

### 5.3 The registers that matter most

Full field lists are in the companions; this is the set every driver ends up touching, with the MMIO byte offset.

| Register | MMIO | Fields and use |
|---|---|---|
| `GRBM_STATUS` | `0x08010` | Busy bits per block; bit 31 `GUI_ACTIVE` is the overall "graphics busy" flag |
| `GRBM_STATUS2` | `0x08008` | `RLC_BUSY` [24], `SDMA_BUSY` [21], `CPF/CPC/CPG_BUSY` [28..30] |
| `GRBM_SOFT_RESET` | `0x08020` | `SOFT_RESET_CP` [0], `RLC` [2], `GFX` [16], `CPF` [17], `CPC` [18], `CPG` [19], `SDMA0` [23], `SDMA1` [24] |
| `GRBM_GFX_CNTL` | `0x08088` | Queue selector for banked CP registers: `PIPEID` [1:0], `MEID` [3:2], `VMID` [7:4], `QUEUEID` [10:8] |
| `GRBM_GFX_INDEX` | `0x30800` | Instance selector: `INSTANCE_INDEX` [7:0], `SA_INDEX` [15:8], `SE_INDEX` [23:16], broadcast bits [29] SA, [30] instance, [31] SE |
| `GB_ADDR_CONFIG` | `0x098F8` | `NUM_PIPES` [2:0] (log2), `PIPE_INTERLEAVE_SIZE` [5:3] (256 bytes << n), `MAX_COMPRESSED_FRAGS` [7:6] (log2), `NUM_SHADER_ENGINES` [20:19] (log2), `NUM_RB_PER_SE` [27:26] (log2) |
| `CC_RB_BACKEND_DISABLE`, `GC_USER_RB_BACKEND_DISABLE` | `0x098F4`, `0x09B7C` | `BACKEND_DISABLE` [23:16]: fused-off and user-disabled render backends of the selected SE/SA |
| `CC_GC_SHADER_ARRAY_CONFIG` | `0x089BC` | `INACTIVE_WGPS` [31:16] of the selected SE/SA (also a user copy, `GC_USER_SHADER_ARRAY_CONFIG`) |
| `CP_ME_CNTL` | `0x086D8` | `CE_HALT` [24], `PFP_HALT` [26], `ME_HALT` [28] |
| `CP_MEC_CNTL` | `0x08234` | `MEC_ME2_HALT` [28], `MEC_ME1_HALT` [30] |
| `CP_STAT` | `0x08680` | Zero when the command processor is idle and its microcode is running |
| `RLC_CNTL` | `0x3B000` | `RLC_ENABLE_F32` [0] |
| `RLC_SAFE_MODE` | `0x3B014` | `CMD` [0], `MESSAGE` [4:1], `RESPONSE` [11:8] |
| `RLC_PG_CNTL` | `0x3B10C` | `GFX_POWER_GATING_ENABLE` [0]; bit 23 (`0x00800000`) disables the RLC-SMU handshake |
| `RLC_CGCG_CGLS_CTRL` | `0x3B124` | `CGCG_EN` [0], `CGLS_EN` [1], `CGLS_REP_COMPANSAT_DELAY` [7:2], `CGCG_GFX_IDLE_THRESHOLD` [26:8] |
| `RLC_CP_SCHEDULERS` | `0x3B2A8` | Byte 0 selects the KIQ: bits [2:0] queue, [4:3] pipe, [6:5] ME, [7] valid |
| `RLC_RLCS_BOOTLOAD_STATUS` | `0x3BA34` | `BOOTLOAD_COMPLETE` [31] |
| `CP_HQD_*`, `CP_MQD_*` | `0x0C82C`... | Banked compute queue state, selected by `GRBM_GFX_CNTL` |
| `CP_GFX_HQD_*`, `CP_GFX_MQD_*` | `0x0C380`... | Banked graphics queue state |
| `SCRATCH_REG0` | `0x30100` | Free register for ring tests |
| `GCVM_CONTEXT0_CNTL` | `0x0A200` | VM context enable and page-table depth (section 9) |
| `GCVM_INVALIDATE_ENG0_REQ` / `_ACK` / `_SEM` | `0x0A28C` / `0x0A2D4` / `0x0A244` | TLB invalidation (section 9.5) |
| `GCVM_L2_PROTECTION_FAULT_STATUS` | `0x0A130` | Fault details (section 9.6) |
| `SDMA0_CNTL` | `0x049F0` | `TRAP_ENABLE` [0], `UTC_L1_ENABLE` [1], `MIDCMD_PREEMPT_ENABLE` [5], `AUTO_CTXSW_ENABLE` [18] |
| `SDMA0_F32_CNTL` | `0x04A28` | `HALT` [0] |
| `SDMA0_GFX_RB_CNTL` | `0x04B80` | `RB_ENABLE` [0], `RB_SIZE` [5:1], `RPTR_WRITEBACK_ENABLE` [12], `RB_PRIV` [23], `RB_VMID` [27:24] |
| `IH_RB_CNTL` | `0x04480` | Interrupt ring control (section 14) |
| `IH_RB_RPTR` / `IH_RB_WPTR` | `0x0448C` / `0x04490` | Interrupt ring pointers, in bytes |
| `BIF_BX_PF_GPU_HDP_FLUSH_REQ` / `_DONE` | `0x03898` / `0x0389C` | HDP flush handshake, one bit per engine: `CP0`-`CP9` [0..9], `SDMA0` [10], `SDMA1` [11] |
| `PCIE_INDEX2` / `PCIE_DATA2` | `0x00038` / `0x0003C` | Index/data pair for SMN addresses |
| `RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE` | `0x0378C` | Video memory size in MiB |
| `HDP_READ_CACHE_INVALIDATE` | `0x03FC4` | Write 1 (then read back) to flush the HDP read cache |
| `GOLDEN_TSC_COUNT_UPPER` / `_LOWER` | `0x5AC08` / `0x5AC0C` | Free-running GPU clock counter (SMUIO) |
| `MP0_SMN_C2PMSG_81` | `0x58244` | PSP "sign of life": non-zero once the boot loader has run |

## 6. Access patterns

### 6.1 Direct MMIO

Read or write the 32-bit little-endian word at BAR 5 + 4 × dword index. This works for every register whose byte offset is inside
the BAR.

### 6.2 Indirect (SMN / PCIE) access

For a register outside the BAR, or an SMN address such as the PCIe link-control registers in section 15:

1. Take the lock that guards the pair (the pair is shared state).
2. Write the address to `PCIE_INDEX2` (MMIO `0x38`) and read `PCIE_INDEX2` back.
3. Read or write `PCIE_DATA2` (MMIO `0x3C`); after a write, read `PCIE_DATA2` back.

The SMN addresses used by the NBIO sequences are listed in section 15.5. The SMU and PSP mailboxes (`MP1_SMN_C2PMSG_*`,
`MP0_SMN_C2PMSG_*`) are ordinary MMIO registers in the MP segment; their protocol is in [FirmwarePspSmu.md](FirmwarePspSmu.md).

### 6.3 Banked registers: queue select

The `CP_HQD_*`, `CP_MQD_*`, `CP_GFX_HQD_*`, `CP_GFX_MQD_*` and per-VMID `SH_MEM_*` registers are banked. Select the bank by writing
`GRBM_GFX_CNTL` = `PIPEID | MEID << 2 | VMID << 4 | QUEUEID << 8`, access the registers, then write `GRBM_GFX_CNTL` = 0. `MEID` 0 is
the graphics micro engine, 1 and 2 are the two compute micro engines. Hold one lock around select-access-deselect.

### 6.4 Banked registers: instance select

Registers that exist once per shader engine (SE) and shader array (SA), such as the render-backend and WGP disable registers and the
clock-gating controls, are selected by `GRBM_GFX_INDEX`:

- broadcast to all: `0xE0000000`;
- one instance: `INSTANCE_INDEX | SA_INDEX << 8 | SE_INDEX << 16`, with the matching broadcast bit set for any coordinate that is
  "all".

Always restore the broadcast value afterwards; every user-mode state write assumes it.

### 6.5 RLC safe mode

A register that the RLC also manipulates while it gates clocks (all clock-gating controls, and the golden-register writes named in
section 7.4) must be written with the RLC in safe mode:

1. Skip if the RLC is not running (`RLC_CNTL.RLC_ENABLE_F32` = 0) or no gating feature is enabled.
2. Write `RLC_SAFE_MODE` = `CMD | (1 << 1)` (value 3: command bit plus message 1, "enter").
3. Poll `RLC_SAFE_MODE` every microsecond until `CMD` reads 0 (limit 100 ms).
4. Do the register writes.
5. Write `RLC_SAFE_MODE` = `CMD` (value 1: message 0, "exit"). No wait is needed.

### 6.6 Register access through a ring

Once the KIQ is running, a privileged register can be read or written from the command stream; this is mandatory for a virtual
function and is also used for TLB flushes:

- write: `WRITE_DATA` to a register (section 10.4);
- read: `COPY_DATA` from the register to a memory slot, followed by a fence, then read the slot;
- write-then-wait: a write followed by `WAIT_REG_MEM` on another register (the TLB request/acknowledge pair).

Write-then-wait in one packet pair is reliable only with microcode at least: ME version `0x46`, PFP `0x68`, MEC `0x5B`, each with
feature version 27 or higher. With older microcode emit the write and the wait separately.

### 6.7 Remapped user-mode registers (GRBM CAM)

Seven privileged registers (six geometry ring registers and `SPI_CONFIG_CNTL`) must be writable from user-mode command streams.
The GRBM contains a small content-addressable memory that redirects a write to a user-config alias onto the real register. The pairs are:

| Alias (user config) | Real register |
|---|---|
| `VGT_TF_RING_SIZE_UMD` | `VGT_TF_RING_SIZE` |
| `VGT_TF_MEMORY_BASE_UMD` | `VGT_TF_MEMORY_BASE` |
| `VGT_TF_MEMORY_BASE_HI_UMD` | `VGT_TF_MEMORY_BASE_HI` |
| `VGT_HS_OFFCHIP_PARAM_UMD` | `VGT_HS_OFFCHIP_PARAM` |
| `VGT_ESGS_RING_SIZE_UMD` (MMIO `0x30900`) | `VGT_ESGS_RING_SIZE` (MMIO `0x088C8`) |
| `VGT_GSVS_RING_SIZE_UMD` | `VGT_GSVS_RING_SIZE` |
| `SPI_CONFIG_CNTL_REMAP` (MMIO `0x31100`) | `SPI_CONFIG_CNTL` (MMIO `0x09100`) |

Check whether firmware already programmed the CAM: save `VGT_ESGS_RING_SIZE`, write 0 to it, write `0xDEADBEEF` to
`VGT_ESGS_RING_SIZE_UMD`, and read `VGT_ESGS_RING_SIZE`. If it reads `0xDEADBEEF` the remap is active (restore the saved value through
the alias); otherwise restore it directly and program the CAM:

1. Write `GRBM_CAM_INDEX` (MMIO `0x3E810`) = 0.
2. For each pair in the order above: write `GRBM_CAM_DATA_UPPER` = 0, then `GRBM_CAM_DATA` (MMIO `0x3E814`) =
   `alias dword index` (bits 15:0, `CAM_ADDR`) `| real dword index << 16` (`CAM_REMAPADDR`). Both indices are the low 16 bits of the
   dword index. The CAM index advances by itself after each data write.

## 7. Initialization

### 7.1 Overall order

1. Map BAR 5 and BAR 2; read the IP discovery table from the top of video memory ([AmdgpuCore.md](AmdgpuCore.md)). Cyan Skillfish
   (not the "2" variant) has no table: use the versions of section 1.3 and the segment bases of section 5.1, two SDMA instances.
2. Decide whether a reset is needed before touching anything (section 15.1): on a discrete chip, if `MP0_SMN_C2PMSG_81` is non-zero
   the chip was already initialised by someone else (for example a previous kernel) and must be reset first.
3. Post the card through the video BIOS if it has not been posted ([AtomBios.md](AtomBios.md)).
4. Bring up the blocks in this order: common (NBIO), memory controller (GMC: both hubs, page tables), interrupt handler (IH),
   PSP (loads all firmware), SMU, display, graphics core (GFX), SDMA, VCN, JPEG. On a virtual function the PSP comes before the IH.
   With direct firmware loading (Cyan Skillfish non-"2") there is no PSP or SMU step here: the graphics core loads the SMU
   firmware itself (section 7.3), and an SMU block, if power management is wanted, comes after SDMA; the non-"2" Cyan Skillfish
   reference adds no SMU block at all.
5. Late: enable clock gating and power gating per the feature table of section 15.3.

### 7.2 Common (NBIO) hardware init

In this order (details and registers in section 15.5):

1. PCIe link workaround for 8 GT/s speed-change mode (Navi 10, 12, 14).
2. PCIe L1 link-width reconfiguration workaround (Navi 10 only).
3. Program ASPM if it is to be used.
4. NBIO init registers: in SMN register `PCIE_CONFIG_CNTL` (`0x11180044`) set `CI_SWUS_MAX_READ_REQUEST_SIZE_MODE` = 1 and
   `CI_SWUS_MAX_READ_REQUEST_SIZE_PRIV` = 1 (write only if the value changes).
5. Bare metal only (a virtual function skips this): remap the two HDP flush registers into a page that user mode can map: write
   `REMAP_HDP_MEM_FLUSH_CNTL` (NBIO segment 2 offset `0x12D`, MMIO `0x03934`) = `0x7F000` and `REMAP_HDP_REG_FLUSH_CNTL` (the next
   register) = `0x7F004` (byte offsets: the last 4 KiB page below 512 KiB; the reference uses this hole only when the host page size
   is 4 KiB, otherwise it uses `BIF_BX_DEV0_EPF0_VF0_HDP_MEM_COHERENCY_FLUSH_CNTL` directly and exposes no page). After this a write
   of any value to MMIO `0x7F000` flushes the HDP write path.
6. Enable the doorbell aperture: set `BIF_DOORBELL_APER_EN` in `RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN`.
7. Late: enable the doorbell self-ring aperture: write the doorbell BAR's bus address to
   `BIF_BX_PF_DOORBELL_SELFRING_GPA_APER_BASE_LOW/HIGH`, then `..._APER_CNTL` with `DOORBELL_SELFRING_GPA_APER_EN` = 1,
   `..._MODE` = 1, `..._SIZE` = 0.

### 7.3 Graphics core bring-up

1. Apply the golden registers of the chip (section 7.4). (Skipped only on a pre-silicon emulator.)
2. With direct firmware loading only: load the SMU firmware first (the RLC microcode depends on it), then turn off "GPA mode" so
   that the command processor fetches microcode through GPU virtual addresses: read-modify-write bit 3 (`GPA_OVERRIDE`, mask `0x8`)
   into `CPC_PSP_DEBUG` (GC segment 1 offset `0x5C11`, MMIO `0x3F044`) and into `CPG_PSP_DEBUG` (segment 1 offset `0x5C10`, MMIO
   `0x3F040`). With PSP loading neither step is done.
3. (Optional) upload the cleaner shader, if the driver uses one (section 8).
4. Check and, if needed, program the GRBM CAM (section 6.7). Not done on a virtual function: the host owns the CAM.
5. Program the constants (section 7.5).
6. Start the RLC (section 7.6).
7. Apply the texture-cache harvest fix-up (section 7.7; Navi 10, 12, 14).
8. Start the command processor and its queues (section 7.8).
9. Enable the privileged-register, privileged-instruction and bad-opcode interrupts (section 14.3).

### 7.4 Golden registers

Each golden entry is (register, AND mask, OR value). Apply it as: if the mask is `0xFFFFFFFF` write the value; otherwise read the
register, clear the mask bits, OR in `value & mask`, and write the result. Entries for `PA_SC_BINNER_EVENT_CNTL_3`, `PA_SC_ENHANCE`,
`PA_SC_ENHANCE_1` and `SH_MEM_CONFIG` are written inside RLC safe mode (and, on a virtual function, through the RLC-guarded register
interface).

Tables to apply, in order (contents in [Navi1x.GoldenRegisters.md](Navi1x.GoldenRegisters.md)):

| Chip | Graphics core | SPM sample delays | SDMA |
|---|---|---|---|
| Navi 10 | `gc_10_1`, then `gc_10_0_nv10` (empty) | `gc_rlc_spm_10_0_nv10` | `sdma_5`, `sdma_nv10` |
| Navi 14 | `gc_10_1_1`, then `gc_10_1_nv14` (empty) | `gc_rlc_spm_10_1_nv14` | `sdma_5`, `sdma_nv14` |
| Navi 12 | `gc_10_1_2`, then `gc_10_1_2_nv12` (empty) | `gc_rlc_spm_10_1_2_nv12` | `sdma_5` (bare metal) or `sdma_5_sriov` (virtual function), then `sdma_nv12` |
| Cyan Skillfish | `gc_10_0_cyan_skillfish` | none | `sdma_cyan_skillfish` |

The SPM tables program the sample-delay RAM of the streaming performance monitor through index/data pairs
(`RLC_SPM_GLB_SAMPLEDELAY_IND_ADDR`/`_DATA` for global counters, `RLC_SPM_SE_SAMPLEDELAY_IND_ADDR`/`_DATA` for per-SE counters, with
`GRBM_GFX_INDEX` selecting the SE); a driver that does not expose SPM may skip them.

### 7.5 Constants

1. `GRBM_CNTL.READ_TIMEOUT` = `0xFF`.
2. Read `GB_ADDR_CONFIG` (Cyan Skillfish: use the constant `0x00100044` instead of the register) and decode: pipes = `1 << NUM_PIPES`,
   compressed fragments = `1 << MAX_COMPRESSED_FRAGS`, render backends per SE = `1 << NUM_RB_PER_SE`, shader engines =
   `1 << NUM_SHADER_ENGINES`, pipe interleave bytes = `1 << (8 + PIPE_INTERLEAVE_SIZE)`. (`NUM_PKRS` exists only from GFX10.3.)
   Fixed FIFO sizes used for the scan converter: primitive FIFO front end `0x20`, back end `0x100`, HiZ tile FIFO `0` (`0x30` on Cyan
   Skillfish), early-Z tile FIFO `0x4C0`.
3. Render-backend map: for every SE and SA, select it with `GRBM_GFX_INDEX`, read `CC_RB_BACKEND_DISABLE | GC_USER_RB_BACKEND_DISABLE`,
   take the `BACKEND_DISABLE` field, and invert it within (backends per SE / arrays per SE) bits to get the active backends; gather
   them into one bitmap. Restore broadcast.
4. Compute the tile-steering value for the clear state (used in section 7.8): `PA_SC_TILE_STEERING_OVERRIDE` =
   `log2(num_sc) << 12 | log2(rb_per_sc) << 16 | log2(packers_per_sc) << 20`, where `num_sc` = shader engines × arrays per SE × scan
   converters per array, and `rb_per_sc` = active backends per array / scan converters per array; `log2` rounds up. Scan converters
   per array = `gc_num_sc_per_se / gc_num_sa_per_se` and packers per scan converter = `gc_num_packer_per_sc`, both from the GC
   information record of the IP discovery table (or of the `gpu_info` firmware file on chips that use one, section 8). The
   per-chip numbers themselves are in that table, not in the sources (unverified). The active-backend count is the one of the array
   left selected in `GRBM_GFX_INDEX` (broadcast, after the map of step 3).
5. `DB_RING_CONTROL.COUNTER_CONTROL` selects where occlusion counters go when there are several graphics pipes (0 split between
   pipes, 1 all to pipe 0, 2 all to pipe 1). GC 10.1 has one graphics pipe per micro engine, so write 1 (also the power-up value).
   This is the graphics-pipe count, not `GB_ADDR_CONFIG.NUM_PIPES`.
6. For VMID 0 and the graphics VMIDs 1-7 (select with `GRBM_GFX_CNTL.VMID`): write `SH_MEM_CONFIG` = `ADDRESS_MODE` 0 (64-bit;
   1 would be 32-bit) | `ALIGNMENT_MODE` 3 (unaligned) << 2 | `RETRY_MODE` 0 (all) << 12 | `INITIAL_INST_PREFETCH` 3 << 14, that
   is `0x0000C00C`; for VMID 1-7 also write `SH_MEM_BASES` with `PRIVATE_BASE` [15:0] = bits 63:48 of the private (scratch) aperture
   start `0x1000000000000000` and `SHARED_BASE` [31:16] = bits 63:48 of the shared (LDS) aperture start `0x2000000000000000`, that
   is `0x20001000`. Each aperture is 4 GiB. VMID 0 keeps its reset `SH_MEM_BASES`. Deselect.
7. For compute VMIDs 8-15 write `SH_MEM_CONFIG` = `0x0000C00C` and `SH_MEM_BASES` = `0x60006000` (both apertures at
   `0x6000000000000000`: LDS at +0, scratch at +4 GiB), clear their GDS/GWS/OA allocation as in step 8, and arm the debugger trap:
   `SPI_GDBG_TRAP_CONFIG` = `VMID_SEL` (bit mask of VMIDs 8-15, `0xFF00`) | `TRAP_EN`, `SPI_GDBG_TRAP_MASK` = 0,
   `SPI_GDBG_TRAP_DATA0` = 0, `SPI_GDBG_TRAP_DATA1` = 0.
8. For VMID 1-15 clear the global data store: `GDS_VMIDn_BASE` = 0, `GDS_VMIDn_SIZE` = 0, `GDS_GWS_VMIDn` = 0, `GDS_OA_VMIDn` = 0
   (base and size are interleaved, two dwords per VMID, starting at `GDS_VMID0_BASE`, MMIO `0x0CC00`).

### 7.6 RLC

Primitive operations:

- **Stop:** clear `RLC_CNTL.RLC_ENABLE_F32`.
- **Reset:** set `GRBM_SOFT_RESET.SOFT_RESET_RLC`, wait 50 µs, clear it, wait 50 µs.
- **Start:** if graphics power-off is not going to be used, set bit 23 of `RLC_PG_CNTL` (handshake disable); set
  `RLC_CNTL.RLC_ENABLE_F32`; wait 50 µs.
- **Clear-state buffer pointer:** write `RLC_CSIB_ADDR_HI` = high 32 bits of the buffer's GPU address, `RLC_CSIB_ADDR_LO` = low 32
  bits with bits 1:0 cleared, `RLC_CSIB_LENGTH` = buffer size in bytes. (On Navi 12 these go through the RLC-guarded write path.)
- **Save/restore machine:** `RLC_SRM_CNTL` |= `AUTO_INCR_ADDR | SRM_ENABLE`.
- **SPM address space:** set `RLC_SPM_MC_CNTL.RLC_SPM_VMID` = `0xF`.

Bring-up when the PSP has loaded the firmware (normal case):

1. Poll, every microsecond up to 100 ms, until `CP_STAT` reads 0 and `RLC_RLCS_BOOTLOAD_STATUS.BOOTLOAD_COMPLETE` reads 1. This
   confirms that the RLC has loaded every graphics microcode image ("autoload").
2. Program the clear-state buffer pointer.
3. Set the SPM VMID.
4. Enable the save/restore machine.

Bring-up with direct loading (Cyan Skillfish without PSP, emulation):

1. Program the clear-state buffer pointer.
2. Stop the RLC; write `RLC_CGCG_CGLS_CTRL` = 0 (clock gating off) and `RLC_PG_CNTL` = 0 (power gating off).
3. Load the RLC microcode: write `RLC_GPM_UCODE_ADDR` (MMIO `0x3ED84`) = `0x2000` (load address), write every little-endian dword of
   the image to `RLC_GPM_UCODE_DATA` (MMIO `0x3ED88`), then write `RLC_GPM_UCODE_ADDR` = the firmware version number.
4. Program the clear-state buffer pointer again, set the SPM VMID, start the RLC.

The clear-state buffer is a small PM4 stream in video memory that the RLC replays after power gating; it has the same content as the
clear-state sequence of section 7.8 step 3: preamble begin, context control, one `SET_CONTEXT_REG` per extent of the clear-state
table, the tile-steering register, preamble end, `CLEAR_STATE`.

### 7.7 Texture-cache (TCP) harvest fix-up

On Navi 10, 12 and 14 some WGPs can be fused off, and the cache units that belong to them must be excluded from cache-refill
targets and from TLB invalidation requests. Let `W` = compute units per shader array / 2 (WGPs per array). For each SE and SA:

1. Select it with `GRBM_GFX_INDEX`.
2. Read the active-WGP bitmap: `~(CC_GC_SHADER_ARRAY_CONFIG | GC_USER_SHADER_ARRAY_CONFIG)`, field `INACTIVE_WGPS` (bits 31:16),
   limited to `W` bits.
3. Build two masks, starting from 0; for every WGP position `k` (0 to `W`-1) that is not active:
   - refill mask: set bits `2k` and `2k+1` (its two texture-cache units) and bit `2W + k` (its shader instruction cache);
   - invalidate mask: set bits `2k`, `2k+1` and bits `2(W+k)`, `2(W+k)+1`.
4. `UTCL1_UTCL0_INVREQ_DISABLE` (segment 0 index `0x158A`): keep the bits at and above position `4W`, replace the low bits with the
   invalidate mask limited to `4W + 5` bits.
5. `GCRD_SA_TARGETS_DISABLE` (segment 0 index `0x158B`): keep the bits at and above position `3W`, replace the low bits with the
   refill mask limited to `3W + 4` bits.

Restore the broadcast value at the end.

### 7.8 Command processor

**Halting and releasing.** Graphics: write `CP_ME_CNTL` with `ME_HALT`, `PFP_HALT` and `CE_HALT` all set (halt) or all clear (run),
then when releasing poll `CP_STAT` until 0. Compute: write `CP_MEC_CNTL` = 0 (run) or `MEC_ME1_HALT | MEC_ME2_HALT` (halt) and wait
50 µs.

**Queue layout on GC 10.1.** One graphics micro engine with one pipe and 8 queues (one kernel graphics ring is used); two compute
micro engines with 4 pipes each and 8 queues per pipe (the driver uses ME 1 only: up to 8 kernel compute rings spread across the
pipes, plus the KIQ). Each compute queue needs a 2048-byte end-of-pipe (EOP) buffer in video memory, a 4 KiB-aligned memory queue
descriptor (MQD), a ring buffer, and two 8-byte slots in a writeback page for the read pointer and the polled write pointer.

**Sequence** (firmware already loaded by the PSP):

1. Halt compute and graphics. Set up the KIQ: choose a queue (the reference uses ME 1, the last pipe's queue 0, or any free queue),
   write `RLC_CP_SCHEDULERS` byte 0 = `ME << 5 | pipe << 3 | queue`, then write the same value with bit 7 set.
2. Release compute. Initialise the KIQ's MQD (section 10.2) and commit it to the hardware registers directly (section 10.3).
3. Release graphics and send the clear state on the legacy graphics ring registers if a legacy ring is used: write
   `CP_MAX_CONTEXT` = 7 (8 contexts), `CP_DEVICE_ID` = 1, then submit:

   | Packet | Payload |
   |---|---|
   | `PREAMBLE_CNTL` (count 0) | `0x20000000` (begin clear state) |
   | `CONTEXT_CONTROL` (count 1) | `0x80000000`, `0x80000000` |
   | `SET_CONTEXT_REG` per extent | first register minus `0xA000`, then the default values (8 extents, see the golden companion) |
   | `SET_CONTEXT_REG` (1 value) | `PA_SC_TILE_STEERING_OVERRIDE` index, value from section 7.5 |
   | `PREAMBLE_CNTL` (count 0) | `0x30000000` (end clear state) |
   | `CLEAR_STATE` (count 0) | 0 |
   | `SET_BASE` (count 2) | 3 (`CE_PARTITION_BASE`), `0x8000`, `0x8000` |

4. Through the KIQ: `SET_RESOURCES` with the mask of compute queues in use, then one `MAP_QUEUES` per compute ring and per graphics
   ring (section 10.5). Wait for the KIQ ring to drain (ring test).
5. Test every ring (section 10.6).

**Direct microcode loading** (only without PSP). For the graphics engines the microcode is placed in video memory and the engine's
instruction cache is pointed at it. Shown for PFP; CE, ME and MEC are the same with their own registers:

1. Halt the engine. Copy the image (code section only, without the header) into a 4 KiB-aligned buffer in video memory.
2. Set `CP_PFP_IC_OP_CNTL.INVALIDATE_CACHE` = 1 and poll until `INVALIDATE_CACHE_COMPLETE` is set (limit 50 ms).
3. Write `CP_PFP_IC_BASE_CNTL` with `VMID` 0, `CACHE_POLICY` 0, `EXE_DISABLE` 0, `ADDRESS_CLAMP` 1 (clamp only on some engines;
   keep the other bits as read).
4. Write `CP_PFP_IC_BASE_LO` = buffer address & `0xFFFFF000`, `CP_PFP_IC_BASE_HI` = address >> 32.
5. Write `CP_HYP_PFP_UCODE_ADDR` = 0, then stream the jump table (the `jt_size` dwords at dword offset `jt_offset` of the image)
   to `CP_HYP_PFP_UCODE_DATA`, then write `CP_HYP_PFP_UCODE_ADDR` = firmware version.

| Engine | Cache registers | Jump-table registers |
|---|---|---|
| PFP | `CP_PFP_IC_OP_CNTL`, `CP_PFP_IC_BASE_CNTL`, `CP_PFP_IC_BASE_LO/HI` (MMIO `0x3E100`...) | `CP_HYP_PFP_UCODE_ADDR/DATA` (MMIO `0x3E050`...) |
| CE | `CP_CE_IC_*` | `CP_HYP_CE_UCODE_ADDR/DATA` |
| ME | `CP_ME_IC_*` | `CP_HYP_ME_UCODE_ADDR/DATA` |
| MEC | `CP_CPC_IC_*` (MMIO `0x3E130`...) | `CP_MEC_ME1_UCODE_ADDR/DATA` |

### 7.9 Legacy graphics ring registers

When the graphics ring is driven by register writes instead of an MQD mapped through the KIQ (the reference driver's fallback):

1. `CP_RB_WPTR_DELAY` = 0; `CP_RB_VMID` = 0.
2. `CP_RB0_CNTL`: `RB_BUFSZ` = log2(ring bytes / 8), `RB_BLKSZ` = `RB_BUFSZ` - 2.
3. Write pointer: `CP_RB0_WPTR` = 0, `CP_RB0_WPTR_HI` = 0.
4. `CP_RB0_RPTR_ADDR` = read-pointer slot address & `0xFFFFFFFC`, `CP_RB0_RPTR_ADDR_HI` = high bits & `0xFFFF`;
   `CP_RB_WPTR_POLL_ADDR_LO/HI` = write-pointer slot address.
5. Wait 1 ms; write `CP_RB0_CNTL` again.
6. `CP_RB0_BASE` = ring address >> 8, `CP_RB0_BASE_HI` = ring address >> 40.
7. Doorbell: `CP_RB_DOORBELL_CONTROL` (MMIO `0x0C3B4`) with `DOORBELL_OFFSET` [27:2] = slot index and `DOORBELL_EN` [30];
   `CP_RB_DOORBELL_RANGE_LOWER` (MMIO `0x0C168`) = the ring's slot index placed in the `DOORBELL_RANGE_LOWER` field;
   `CP_RB_DOORBELL_RANGE_UPPER` = all bits of its `DOORBELL_RANGE_UPPER` field set (the widest range).
8. `CP_RB_ACTIVE` = 1.

## 8. Firmware

Container formats, signature handling and the PSP load commands are in [FirmwarePspSmu.md](FirmwarePspSmu.md). Device-specific facts:

| Image | File name (under `amdgpu/`) | Loaded into |
|---|---|---|
| PSP secure OS, system driver, key database | `navi10_sos.bin`, `navi14_sos.bin`, `navi12_sos.bin` | PSP |
| PSP ASD | `navi10_asd.bin`, `navi14_asd.bin`, `navi12_asd.bin` | PSP |
| PSP trusted applications | `navi10_ta.bin`, `navi14_ta.bin`, `navi12_ta.bin` | PSP |
| PSP capability table (SR-IOV) | `navi12_cap.bin` | PSP |
| SMU | `navi10_smc.bin`, `navi14_smc.bin`, `navi12_smc.bin` | MP1 |
| Graphics PFP, ME, CE | `<chip>_pfp.bin`, `<chip>_me.bin`, `<chip>_ce.bin` | CP graphics engines |
| Compute MEC, MEC2 | `<chip>_mec.bin`, `<chip>_mec2.bin` | CP compute engines |
| RLC | `<chip>_rlc.bin` | RLC (plus its save/restore lists) |
| SDMA | `<chip>_sdma.bin`, `<chip>_sdma1.bin` | SDMA instance 0 and 1 |
| VCN | `navi10_vcn.bin`, `navi14_vcn.bin`, `navi12_vcn.bin` | VCN |
| Display micro-controller | `navi12_dmcu.bin` (Navi 12 only) | DMCU |
| GPU information table | `navi12_gpu_info.bin`, `cyan_skillfish_gpu_info.bin` | parsed by the driver (chips whose discovery table lacks it) |

`<chip>` is `navi10`, `navi14` or `navi12`; for every Cyan Skillfish (GC 10.1.3 and 10.1.4, with or without a discovery table) it
is `cyan_skillfish2` (graphics and SDMA images: `cyan_skillfish2_pfp.bin`, `_me`, `_ce`, `_mec`, `_mec2`, `_rlc`, `_sdma`,
`_sdma1`). Navi 14 uses `navi14_pfp_wks.bin`, `navi14_me_wks.bin`, `navi14_ce_wks.bin`, `navi14_mec_wks.bin`,
`navi14_mec2_wks.bin` instead of the plain names, except on device `0x7340` with a PCI revision other than `0x00`, which uses the
plain names; the RLC image has no "wks" variant. The `mec2` image is optional: if it is missing the second MEC is simply not
loaded. A virtual function does not load the RLC image (the host owns the RLC).

Load paths:

- **PSP (default on all discrete chips and Cyan Skillfish 2).** The driver hands every image to the PSP, which authenticates it and
  loads it; the RLC then copies the graphics images into the engines ("autoload"), and the driver only waits for
  `RLC_RLCS_BOOTLOAD_STATUS.BOOTLOAD_COMPLETE` (section 7.6). The SDMA engines are likewise started by the PSP.
- **Direct (Cyan Skillfish without discovery table).** The driver writes each image itself: RLC as in section 7.6, CP engines as in
  section 7.8, SDMA as in section 10.8. Real SDMA 5.0 silicon is documented as needing the PSP path; direct SDMA load is for
  emulation.
- **RLC backdoor autoload.** A third path where the driver assembles all images into one table of contents in video memory and
  asks the RLC to load them; not needed when the PSP is available and not described here (see Open gaps).

Version requirements:

| Feature | Requirement |
|---|---|
| Combined write-then-wait register packet (section 6.6) | ME >= `0x46`, PFP >= `0x68`, MEC >= `0x5B`, each with feature version >= 27 |
| 32-bit predication | ME feature version >= 32 |
| Cleaner shader (clears state between processes) | ME >= 101, PFP >= 158, MEC >= 151 (decimal firmware versions) |

## 9. Memory management

### 9.1 Address spaces

- GPU virtual addresses are 48 bits; 16 address spaces (VMID 0-15) per hub. VMID 0 belongs to the kernel and maps the GART; VMIDs
  1-15 are per-process (the reference reserves 8-15 for compute clients). Total virtual size is 256 TB, with the usual hole between
  `0x0000_8000_0000_0000` and `0xFFFF_8000_0000_0000`.
- Physical ("MC") addresses are 48 bits; the page-frame field of a table entry is bits 47:12 (mask `0x0000FFFFFFFFF000`).
- Page tables have 4 levels with 512 entries each (9 bits per level, "block size" 9): PDB2, PDB1, PDB0, PTB. A context's depth
  field is 3 (number of directory levels). Entries are 64 bits, pages are 4 KiB.
- The GART is a single-level table in VMID 0, 512 MB by default, 8 bytes per 4 KiB page.
- Video memory base: `GCMC_VM_FB_LOCATION_BASE.FB_BASE` (bits 23:0) << 24. Offset of video memory inside the physical space:
  `GCMC_VM_FB_OFFSET` << 24 (matters on the APU).

### 9.2 Page-table entry

| Bits | Name | Meaning |
|---|---|---|
| 0 | VALID | Entry is valid |
| 1 | SYSTEM | Page is system memory (not video memory) |
| 2 | SNOOPED | Cache-snooped access |
| 3 | TMZ | Encrypted (trusted memory zone) |
| 4 | EXECUTABLE | Shader code may be fetched |
| 5 | READABLE | |
| 6 | WRITEABLE | |
| 11:7 | FRAG | Fragment size: the mapping is contiguous over `2^FRAG` pages |
| 47:12 | address | Physical page frame |
| 50:48 | MTYPE | Memory type: 0 NC (non-cached), 1 WC (write-combined), 2 CC (cached), 3 UC (uncached) |
| 51 | PRT | Sparse ("partially resident") page: access is tolerated without a fault |
| 54 | PDE_PTE | In a directory entry: this entry is itself a leaf (huge page) |
| 55 | LOG | Log accesses |
| 56 | TF | Translate further: in a leaf-level position, continue to another level |
| 58 | NOALLOC | Do not allocate in the last-level cache |
| 63:59 | BFS | In a directory entry: block fragment size of the level below |

Rules: a directory entry is `address of next table | VALID`. A 2 MiB mapping is a PDB0 entry with `PDE_PTE`. With "translate
further" enabled (an extra level of small tables), PDB1 entries that are not leaves get BFS = 9, and PDB0 entries that are leaves
have `PDE_PTE` cleared and `TF` set. A sparse page is `PRT | SNOOPED | LOG | SYSTEM` without `VALID`. GART entries use
`MTYPE` UC plus `EXECUTABLE`, `READABLE`, `WRITEABLE`, `VALID`.

### 9.3 Hub programming (GFXHUB; MMHUB identical with `MMVM_`/`MMMC_` names)

Enable order for the whole memory controller: GFXHUB, MMHUB, HDP init (set `HDP_MISC_CNTL.FLUSH_INVALIDATE_CACHE`), flush HDP,
enable fault handling defaults, flush the VMID 0 TLB on both hubs.

Per hub:

1. **GART aperture (context 0).** `CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32/HI32` = GART table physical address `| VALID`;
   `CONTEXT0_PAGE_TABLE_START_ADDR_LO32` = `gart_start >> 12`, `_HI32` = `gart_start >> 44`; `..._END_ADDR_LO32/HI32` likewise from
   `gart_end`.
2. **System aperture.** `GCMC_VM_AGP_BASE` = 0, `GCMC_VM_AGP_BOT` = `agp_start >> 24`, `GCMC_VM_AGP_TOP` = `agp_end >> 24` (with no
   AGP-style aperture, bottom > top disables it). `GCMC_VM_SYSTEM_APERTURE_LOW_ADDR` = min(video memory start, agp start) >> 18;
   `GCMC_VM_SYSTEM_APERTURE_HIGH_ADDR` = max(video memory end, agp end) >> 18.
   `GCMC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB/MSB` = scratch page address >> 12 / >> 44.
   `GCVM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32/HI32` = dummy page address >> 12 / >> 44.
   In `GCVM_L2_PROTECTION_FAULT_CNTL2` set `ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY` = 1 and `ENABLE_RETRY_FAULT_INTERRUPT` = 1.
   (A virtual function skips the AGP and system-aperture writes, and the whole of steps 4 and the L2 part of the disable sequence:
   the host programs them.)
3. **L1 TLB.** `GCMC_VM_MX_L1_TLB_CNTL`: `ENABLE_L1_TLB` = 1, `SYSTEM_ACCESS_MODE` = 3, `ENABLE_ADVANCED_DRIVER_MODEL` = 1,
   `SYSTEM_APERTURE_UNMAPPED_ACCESS` = 0, `MTYPE` = 3 (UC).
4. **L2 cache.** `GCVM_L2_CNTL`: `ENABLE_L2_CACHE` = 1, `ENABLE_L2_FRAGMENT_PROCESSING` = 0,
   `ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY` = 1, `L2_PDE0_CACHE_TAG_GENERATION_MODE` = 0, `PDE_FAULT_CLASSIFICATION` = 0,
   `CONTEXT1_IDENTITY_ACCESS_MODE` = 1, `IDENTITY_MODE_FRAGMENT_SIZE` = 0.
   `GCVM_L2_CNTL2`: `INVALIDATE_ALL_L1_TLBS` = 1, `INVALIDATE_L2_CACHE` = 1.
   `GCVM_L2_CNTL3`: start from the register's reset default, `BANK_SELECT` = 9 and `L2_CACHE_BIGK_FRAGMENT_SIZE` = 6 (12 and 9 with
   translate-further).
   `GCVM_L2_CNTL4`: `VMC_TAP_PDE_REQUEST_PHYSICAL` = 0, `VMC_TAP_PTE_REQUEST_PHYSICAL` = 0.
   `GCVM_L2_CNTL5`: `L2_CACHE_SMALLK_FRAGMENT_SIZE` = 0.
5. **Context 0.** `GCVM_CONTEXT0_CNTL`: `ENABLE_CONTEXT` = 1, `PAGE_TABLE_DEPTH` = 0,
   `RETRY_PERMISSION_OR_INVALID_PAGE_FAULT` = 0.
6. **Identity aperture off.** `GCVM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32` = `0xFFFFFFFF`, `_HI32` = `0x0000000F`; the
   `HIGH_ADDR` pair = 0; `GCVM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32/HI32` = 0.
7. **Contexts 1-15.** For each: `GCVM_CONTEXTn_CNTL` with `ENABLE_CONTEXT` = 1, `PAGE_TABLE_DEPTH` = 3 (number of directory
   levels), every `*_PROTECTION_FAULT_ENABLE_DEFAULT` bit = 1 (range, dummy page, PDE0, valid, read, write, execute),
   `PAGE_TABLE_BLOCK_SIZE` = block size - 9 = 0, `RETRY_PERMISSION_OR_INVALID_PAGE_FAULT` = 1 unless retry faults are disabled.
   `PAGE_TABLE_START_ADDR_LO32/HI32` = 0; `PAGE_TABLE_END_ADDR_LO32` = low 32 bits of (last page number), `_HI32` = high bits.
   The page-table base of each context is written when a process is bound to the VMID (section 9.5).
8. **Invalidation engines.** For each of the 18 engines: `INVALIDATE_ENGn_ADDR_RANGE_LO32` = `0xFFFFFFFF`,
   `_HI32` = `0x1F`.

To disable a hub: write 0 to all 16 `CONTEXTn_CNTL`, clear `ENABLE_L1_TLB` and `ENABLE_ADVANCED_DRIVER_MODEL`, clear
`ENABLE_L2_CACHE`, write `L2_CNTL3` = 0.

**Fault defaults.** In `GCVM_L2_PROTECTION_FAULT_CNTL` set the `*_ENABLE_DEFAULT` bits for range, PDE0, PDE1, PDE2, translate-further,
NACK, dummy-page, valid, read, write and execute faults (the faulting access is then redirected to the dummy page and the engine
continues). To make a fault stop the engine instead, clear those bits and set `CRASH_ON_NO_RETRY_FAULT` and `CRASH_ON_RETRY_FAULT`.
Per-context interrupt enables are the `*_PROTECTION_FAULT_ENABLE_INTERRUPT` bits of
each `CONTEXTn_CNTL` (bits 9, 11, 13, 15, 17, 19, 21).

MMHUB additionally has its own clock gating (`MM_ATC_L2_MISC_CG` `ENABLE` and `MEM_LS_ENABLE` bits, and the `DAGB*_CNTL_MISC2`
per-port gating disables which are cleared to gate and set to un-gate; not available on MMHUB versions that lack those registers).
The MMHUB register names and offsets are in [Navi1x.KernelRegisters.md](Navi1x.KernelRegisters.md).

### 9.4 HDP (CPU access to video memory)

After the CPU writes to video memory through BAR 0 and before the GPU reads it, flush the HDP: either write any value to the
remapped flush register (MMIO `0x7F000`, section 7.2) or, from a ring, use the request/done handshake in section 10.4. To invalidate
the HDP read cache write 1 to `HDP_READ_CACHE_INVALIDATE` (MMIO `0x03FC4`) and read it back. HDP clock gating and memory light-sleep
are controlled through `HDP_CLK_CNTL` and `HDP_MEM_POWER_CTRL` (fields in the companion).

### 9.5 TLB invalidation and binding a page table

The kernel uses invalidation engine 17 of each hub for its own flushes; engines 0-16 are available to rings (one per ring, assigned
at ring creation, so that concurrent flushes do not collide).

Request value: `PER_VMID_INVALIDATE_REQ` = `1 << vmid` | `FLUSH_TYPE` << 16 (0 = legacy full flush) | `INVALIDATE_L2_PTES` |
`INVALIDATE_L2_PDE0` | `INVALIDATE_L2_PDE1` | `INVALIDATE_L2_PDE2` | `INVALIDATE_L1_PTES` (bits 19-23), with
`CLEAR_PROTECTION_FAULT_STATUS_ADDR` = 0. For flush type 0 and one VMID this is `0x00F80000 | (1 << vmid)`.

**Direct (MMIO) flush:**

1. MMHUB only: acquire the engine's semaphore: read `INVALIDATE_ENG17_SEM` until bit 0 reads 1 (reading takes it), 1 µs between
   tries, limit 100 ms. The GFXHUB needs no semaphore.
2. Write the request to `INVALIDATE_ENG17_REQ`.
3. GFXHUB only, GC before 10.3: read `INVALIDATE_ENG17_REQ` back once (hardware workaround; the read value is discarded).
4. Poll `INVALIDATE_ENG17_ACK` until bit `vmid` is set (1 µs steps, limit 100 ms).
5. MMHUB only: release the semaphore by writing 0 to `INVALIDATE_ENG17_SEM`.

Whenever the KIQ ring is ready (bare metal, or a virtual function at run time), the request is issued as a KIQ write-then-wait
(request register, acknowledge register, value, mask `1 << vmid`) instead of the direct path; this is required for GFXOFF to work,
since the graphics core may be powered off when the CPU writes its registers. The direct path is used only before the KIQ is up.

**Flush from a ring (binding a page table to a VMID):** emitted before the first command of a process on a ring:

1. MMHUB rings only: wait on the engine's semaphore register (wait-register packet: semaphore register, reference 1, mask 1).
2. Write `CONTEXTn_PAGE_TABLE_BASE_ADDR_LO32` and `_HI32` (n = VMID) with the root directory address `| VALID`.
3. Write-then-wait: request register = request value; wait for acknowledge register bit `vmid`.
4. MMHUB rings only: write 0 to the semaphore register.
5. On a graphics ring follow with `PFP_SYNC_ME` so the pre-fetcher does not run ahead with stale translations.

**SDMA invalidation workaround (GFXHUB of GC 10.1).** The SDMA 5.0 engine can corrupt memory if a GFXHUB TLB invalidation
arrives while it is translating an address. So, once the SDMA ring used for kernel buffer moves is running, a flush of VMID 0 (the
GART) on the GFXHUB is not done by MMIO or the KIQ: instead submit an (otherwise empty, NOP-padded) job on that SDMA ring whose
VM-flush preamble binds the GART root (`CONTEXT0` base) and performs the write-then-wait invalidation from the SDMA itself, and wait
for its fence. Flushes of other VMIDs, of the MMHUB, and any flush before the SDMA ring is ready use the direct path above. For
the same reason only one SDMA engine may run kernel (VMID 0) copy work at a time on these chips.

**PASID mapping.** The IH tags each interrupt with a PASID looked up by VMID: write the 16-bit PASID to `IH_VMID_0_LUT + vmid`
(MMIO `0x04280 + 4 × vmid`) for the GFXHUB and to `IH_VMID_0_LUT_MM + vmid` (MMIO `0x042C0 + 4 × vmid`) for the MMHUB. The ATHUB
has a second copy, `ATC_VMID0_PASID_MAPPING + vmid` (MMIO `0x03030 + 4 × vmid`; PASID [15:0], `NO_INVALIDATION` [30], `VALID` [31]),
used for PASID-wide flushes: a PASID flush walks VMIDs 1-15, and flushes (on the GFXHUB, or on every hub) each VMID whose entry is
valid and holds that PASID.

### 9.6 Page faults

A fault raises an interrupt from client VMC (`0x12`, MMHUB) or UTCL2 (`0x1B`, GFXHUB). The vector's source data gives the address:
`address = src_data[0] << 12 | (src_data[1] & 0xF) << 44`; in `src_data[1]`, bit 7 (`0x80`) marks a retry fault, bit 6 (`0x40`)
a read, bit 5 (`0x20`) a write and bit 4 (`0x10`) an instruction fetch. The handler then:

1. Reads `L2_PROTECTION_FAULT_STATUS` of the hub. On the GFXHUB of GC before 10.3 the first read returns stale data: read it twice
   and use the second value.
2. Acknowledges by setting bit 0 of `L2_PROTECTION_FAULT_CNTL` (read, OR 1, write).
3. Decodes: `MORE_FAULTS` [0], `WALKER_ERROR` [3:1], `PERMISSION_FAULTS` [7:4], `MAPPING_ERROR` [8], `CID` [17:9] (client id inside
   the hub), `RW` [18] (1 = write), `ATOMIC` [19], `VMID` [23:20].

For a retry fault the faulting engine keeps retrying until the page is mapped; the handler should map a page (or a dummy page) and
flush the TLB, otherwise the engine stalls.

## 10. Command submission

### 10.1 PM4

Command streams are PM4 type-3 packets: header `0xC0000000 | (count << 16) | (opcode << 8) | flags`, where `count` is the number of
payload dwords minus one, flag bit 1 selects compute (1) or graphics (0) shader type, and bit 0 enables predication. Padding is the
type-3 NOP: `0xFFFF1000` is a one-dword NOP; a longer NOP has count = dwords - 2. The opcode list with the sub-fields the kernel uses
is in [Navi1x.Structures.md](Navi1x.Structures.md). The packets used for bring-up are described below with their payloads.

Rings are power-of-two buffers of dwords; read and write pointers are 64-bit dword counts that the driver masks with the ring size.
Any power-of-two size that the control-register field can express works (the reference driver uses 1024 dwords for its kernel
rings). The reference driver pads every submission on graphics, compute and KIQ rings to a multiple of 256 dwords with the one-dword
NOP above; the hardware itself only needs whole packets.

### 10.2 Memory queue descriptors

An MQD is a 4 KiB structure (512 dwords) in GART-mapped memory holding the image of a queue's registers; layouts are in
[Navi1x.Structures.md](Navi1x.Structures.md) (`v10_compute_mqd`, `v10_gfx_mqd`).

**Compute MQD initial values:**

| Field | Value |
|---|---|
| `header` | `0xC0310800` |
| `compute_pipelinestat_enable` | 1 |
| `compute_static_thread_mgmt_se0..3` | `0xFFFFFFFF` each |
| `compute_misc_reserved` | 3 |
| `cp_hqd_eop_base_addr_lo/hi` | EOP buffer address >> 8, >> 40 |
| `cp_hqd_eop_control` | `EOP_SIZE` = log2(2048 / 4) - 1 = 8 |
| `cp_hqd_pq_doorbell_control` | `DOORBELL_OFFSET` = slot index, `DOORBELL_EN` = 1, `DOORBELL_SOURCE` = 0, `DOORBELL_HIT` = 0 (all 0 if no doorbell) |
| `cp_hqd_dequeue_request`, `cp_hqd_pq_rptr`, `cp_hqd_pq_wptr_lo/hi` | 0 |
| `cp_mqd_base_addr_lo/hi` | MQD address & `0xFFFFFFFC`, high 32 bits |
| `cp_mqd_control` | `VMID` = 0 |
| `cp_hqd_pq_base_lo/hi` | ring address >> 8, >> 40 |
| `cp_hqd_pq_control` | `QUEUE_SIZE` = log2(ring bytes / 4) - 1, `RPTR_BLOCK_SIZE` = log2(4096 / 4) - 1 = 9, `UNORD_DISPATCH` = 1, `TUNNEL_DISPATCH` = 1 only for a high-priority compute queue (else 0), `PRIV_STATE` = 1, `KMD_QUEUE` = 1 |
| `cp_hqd_pq_rptr_report_addr_lo/hi` | read-pointer slot address & `0xFFFFFFFC`, high & `0xFFFF` |
| `cp_hqd_pq_wptr_poll_addr_lo/hi` | write-pointer slot address & `0xFFFFFFFC`, high & `0xFFFF` |
| `cp_hqd_vmid` | 0 |
| `cp_hqd_persistent_state` | reset default with `PRELOAD_SIZE` = `0x53` |
| `cp_hqd_ib_control` | reset default with `MIN_IB_AVAIL_SIZE` = 3 |
| `cp_hqd_quantum` | `QUANTUM_EN` = 1, `QUANTUM_SCALE` = 1, `QUANTUM_DURATION` = 1 (set by the queue-priority setup) |
| `cp_hqd_pipe_priority`, `cp_hqd_queue_priority` | 0 and 0 for a normal queue; 2 (high) and 15 (maximum) for a high-priority queue |
| `cp_hqd_active` | 1 for the KIQ (committed by register writes, section 10.3); 0 for a queue mapped with `MAP_QUEUES` (the CP activates it) |

**Graphics MQD initial values:**

| Field | Value |
|---|---|
| `cp_mqd_base_addr`, `_hi` | MQD address & `0xFFFFFFFC`, high 32 bits |
| `cp_gfx_mqd_control` | `VMID` = 0, `PRIV_STATE` = 1, `CACHE_POLICY` = 0 |
| `cp_gfx_hqd_vmid` | 0 |
| `cp_gfx_hqd_queue_priority` | `PRIORITY_LEVEL` = 0 |
| `cp_gfx_hqd_quantum` | `QUANTUM_EN` = 1 |
| `cp_gfx_hqd_base`, `_hi` | ring address >> 8, >> 40 |
| `cp_gfx_hqd_rptr_addr`, `_hi` | read-pointer slot & `0xFFFFFFFC`, high & `0xFFFF` |
| `cp_rb_wptr_poll_addr_lo/hi` | write-pointer slot & `0xFFFFFFFC`, high & `0xFFFF` |
| `cp_gfx_hqd_cntl` | `RB_BUFSZ` = log2(ring bytes / 4) - 1, `RB_BLKSZ` = `RB_BUFSZ` - 2 |
| `cp_rb_doorbell_control` | `DOORBELL_OFFSET` = slot index, `DOORBELL_EN` = 1 |
| `cp_gfx_hqd_rptr` | 0 (reset by the hardware when mapped) |
| `cp_gfx_hqd_active` | 1 |

Keep a backup copy of each initialised MQD: after a reset the driver restores the MQD from the backup, zeroes the ring and its
pointers, and maps the queue again.

### 10.3 Committing the KIQ by register writes

The KIQ cannot map itself, so its MQD is written to the hardware registers. With `GRBM_GFX_CNTL` selecting the KIQ's ME, pipe and
queue:

1. Clear `CP_PQ_WPTR_POLL_CNTL.EN`. (A virtual function first writes `CP_HQD_ACTIVE` = 0.)
2. If `CP_HQD_ACTIVE` bit 0 is set: write `CP_HQD_DEQUEUE_REQUEST` = 1 and poll `CP_HQD_ACTIVE` bit 0 until clear (1 µs steps, limit
   100 ms); then write `CP_HQD_DEQUEUE_REQUEST`, `CP_HQD_PQ_RPTR`, `CP_HQD_PQ_WPTR_LO` and `_HI` from the MQD (all zero).
3. Write `CP_HQD_PQ_DOORBELL_CONTROL` = 0 (doorbell off while programming).
4. Write from the MQD, in this order: `CP_HQD_EOP_BASE_ADDR`, `_HI`, `CP_HQD_EOP_CONTROL`; `CP_MQD_BASE_ADDR`, `_HI`,
   `CP_MQD_CONTROL`; `CP_HQD_PQ_BASE`, `_HI`, `CP_HQD_PQ_CONTROL`; `CP_HQD_PQ_RPTR_REPORT_ADDR`, `_HI`;
   `CP_HQD_PQ_WPTR_POLL_ADDR`, `_HI`.
5. If doorbells are used: `CP_MEC_DOORBELL_RANGE_LOWER` (MMIO `0x0C170`) = (KIQ doorbell × 2) << 2, `CP_MEC_DOORBELL_RANGE_UPPER` =
   (last user-queue doorbell `0x08A` × 2) << 2.
6. `CP_HQD_PQ_DOORBELL_CONTROL` from the MQD; `CP_HQD_PQ_WPTR_LO/HI`; `CP_HQD_VMID`; `CP_HQD_PERSISTENT_STATE`; `CP_HQD_ACTIVE`
   (1); if doorbells are used set `CP_PQ_STATUS.DOORBELL_ENABLE`.
7. Deselect (`GRBM_GFX_CNTL` = 0).

### 10.4 Packets used by the kernel side

Values are the payload dwords after the header; "(n)" is the header count field.

| Purpose | Packet | Payload |
|---|---|---|
| Write a register | `WRITE_DATA` (3) | control, register dword index, 0, value. Control: `DST_SEL` << 8 (0 = register, 5 = memory, 8 = context-save area), `WR_ONE_ADDR` bit 16, `WR_CONFIRM` bit 20, `ENGINE_SEL` << 30 (0 = ME/MEC, 1 = PFP, 2 = CE). Graphics ring: `ENGINE_SEL` 1 with `WR_CONFIRM`; KIQ: bit 16 only; compute: `WR_CONFIRM` |
| Write memory | `WRITE_DATA` (2 + n) | control with `DST_SEL` 5, address low (& `0xFFFFFFFC`), address high, n data dwords |
| Wait for a value | `WAIT_REG_MEM` (5) | control, address 0, address 1, reference, mask, poll interval. Control: `FUNCTION` [2:0] (3 = equal), `MEM_SPACE` [5:4] (0 = register, 1 = memory), `OPERATION` [7:6] (0 = wait, 1 = write address 0 then wait on address 1), `ENGINE` [9:8] (0 = ME, 1 = PFP). For a register wait address 0 is the dword index and address 1 is 0; for memory they are the low (& `0xFFFFFFFC`) and high address |
| Read a register | `COPY_DATA` (4) | control = source register (0) `| 5 << 8` (destination memory) `| 1 << 20` (confirm); register index; 0; destination address low; high |
| HDP flush | `WAIT_REG_MEM` (5) | `OPERATION` 1, `FUNCTION` 3, engine PFP on graphics / ME on compute; address 0 = `BIF_BX_PF_GPU_HDP_FLUSH_REQ` index, address 1 = `..._DONE` index; reference = mask = the ring's bit (graphics pipe p: `CP0 << p`; compute pipe p: `CP2 << p`; KIQ: `CP9`); interval `0x20` |
| Run an indirect buffer | `INDIRECT_BUFFER` (2) | address low (& `0xFFFFFFFC`), address high, control = size in dwords [19:0] `| vmid << 24` (`| PRE_ENB` bit 21 on a preemptible buffer, `| PRE_RESUME` bit 30 when resuming). On compute rings also set `VALID` bit 23. Constant-engine buffers use `INDIRECT_BUFFER_CNST` (opcode `0x33`) |
| Fence | `RELEASE_MEM` (6) | dword 1: event type `0x14` (cache flush and invalidate, timestamp) `| EVENT_INDEX` 5 << 8 `| GCR_GLM_WB | GCR_GLM_INV | GCR_GL2_WB | GCR_SEQ | CACHE_POLICY` 3 << 25; dword 2: `DATA_SEL` << 29 (1 = 32-bit value, 2 = 64-bit value) `| INT_SEL` << 24 (2 = interrupt after write confirm, 0 = none); address low (& `0xFFFFFFFC`), high; sequence low, high; 0 |
| Wait for a fence (pipeline sync) | `WAIT_REG_MEM` (5) | memory space, function equal, fence address, reference = sequence, mask `0xFFFFFFFF`, interval 4 |
| Sync PFP with ME | `PFP_SYNC_ME` (0) | 0 |
| Context control | `CONTEXT_CONTROL` (1) | dword 1 = `0x80000000` \| load bits; dword 2 = 0 (in the clear-state sequence: `0x80000000`). On a context switch the load bits are `0x01018003` (bits 0 and 15: global config and global user config; bit 24: compute SH registers; bits 1 and 16: per-context state and graphics SH registers, bit 1 being per-context state and bit 16 graphics SH by the older Radeon packet definitions (unverified in these sources)), plus `0x10000000` (bit 28, load constant-engine RAM) when the submission carries its own state preamble; with no context switch the load bits are 0, except bit 28 on the first submission that carries a preamble. Bit 31 (`0x80000000`, load enable) must always be set or the packet does nothing |
| Conditional execution | `COND_EXEC` (3) | condition address low, high, 0, number of dwords to skip if the dword at the address is 0 |
| Frame boundary / TMZ | `FRAME_CONTROL` (0) | `FRAME_CMD` << 28 (0 = begin, 1 = end) `| FRAME_TMZ` bit 0 |
| Switch buffer | `SWITCH_BUFFER` (0) | 0 |
| Flush GPU caches | `ACQUIRE_MEM` (6) | 0 (coherency control), `0xFFFFFFFF` (size), `0xFFFFFF` (size high), 0 (base), 0 (base high), `0x0000000A` (poll interval), GCR control = `GL2_INV | GL2_WB | GLM_INV | GLM_WB | GL1_INV | GLV_INV | GLK_INV | GLI_INV` (bit positions in the companion) |
| Compute wave limit | `SET_SH_REG` (1) | `COMPUTE_RESOURCE_LIMITS`-style per-queue wave throttling, optional |

The event type code for the fence is the `CACHE_FLUSH_AND_INV_TS_EVENT` value of the `VGT_EVENT_TYPE` enumeration (`0x14`).

Context-save metadata: before a preemptible graphics buffer the driver writes two small records into the per-context save area
(CSA) with `WRITE_DATA`, `DST_SEL` 8 and `WR_CONFIRM`: the constant-engine record (`v10_ce_ib_state`, `ENGINE_SEL` 2) at the
`ce_payload` offset of `v10_gfx_meta_data`, and the draw-engine record (`v10_de_ib_state`, `ENGINE_SEL` 1) at the `de_payload`
offset, whose GDS backup address fields point at the page-aligned tail of the CSA. Layouts are in
[Navi1x.Structures.md](Navi1x.Structures.md).

### 10.5 KIQ packets

| Packet | Payload |
|---|---|
| `SET_RESOURCES` (6) | `VMID_MASK` 0 `| QUEUE_TYPE` 0 << 29; queue mask low; queue mask high (one bit per compute queue handed to the kernel scheduler); cleaner-shader address low, high (address >> 8; 0 if none); OAC mask 0; GDS heap base/size 0 |
| `MAP_QUEUES` (5) | dword 1: `QUEUE_SEL` 0 << 4, `VMID` 0 << 8, `QUEUE` << 13, `PIPE` << 16, `ME` << 18 (0 for ME 1, 1 for ME 2; for a graphics queue 0), `QUEUE_TYPE` 0 << 21, `ALLOC_FORMAT` 0 << 24, `ENGINE_SEL` << 26 (0 compute, 4 graphics), `NUM_QUEUES` 1 << 29; dword 2: doorbell slot index << 2; MQD address low, high; write-pointer slot address low, high |
| `UNMAP_QUEUES` (4) | dword 1: `ACTION` [1:0] (0 = preempt and unmap, 1 = reset, 2 = disable process queues, 3 = preempt without unmapping), `QUEUE_SEL` 0 << 4, `ENGINE_SEL` << 26, `NUM_QUEUES` 1 << 29; dword 2: doorbell slot index << 2; then for action 3: fence address low, high, sequence number; otherwise 0, 0, 0 |
| `QUERY_STATUS` (5) | `CONTEXT_ID` 0 `| INTERRUPT_SEL` 0 << 28 `| COMMAND` 2 << 30; doorbell slot index << 2 `| ENG_SEL` << 25; address low, high; value low, high (written to the address when the queue is idle) |
| `INVALIDATE_TLBS` (0) | `DST_SEL` [3:0] (1), `ALL_HUB` bit 4, `PASID` << 5, `FLUSH_TYPE` << 29 |

A KIQ fence is a `WRITE_DATA` to memory of the sequence number, followed (when an interrupt is wanted) by a `WRITE_DATA` to register
`CPC_INT_STATUS` of value `0x20000000`, which raises the "generic 2" interrupt (source 178).

### 10.6 Ring and indirect-buffer tests

- **Ring test:** write `0xCAFEDEAD` to `SCRATCH_REG0` by MMIO; submit `SET_UCONFIG_REG` (1) with offset
  `SCRATCH_REG0 index - 0xC000` and value `0xDEADBEEF`; ring the doorbell; poll the register for the new value (1 µs steps, limit
  100 ms).
- **Indirect-buffer test:** allocate a memory slot holding `0xCAFEDEAD`, run a buffer containing `WRITE_DATA` (`DST_SEL` 5,
  `WR_CONFIRM`) that stores `0xDEADBEEF` to it, wait for the fence, compare.

Submitting work: copy packets to the ring at the write pointer, pad to the ring's alignment with NOPs, store the new write pointer
(64-bit dword count) in the ring's write-pointer slot, then write the same value to the ring's 64-bit doorbell. Without doorbells
write `CP_RB0_WPTR`/`CP_RB0_WPTR_HI` (legacy graphics) instead. The read pointer is the first dword of the read-pointer slot.

### 10.7 Queue reset, preemption and soft reset

- **Compute queue reset:** select the queue with `GRBM_GFX_CNTL`; write `CP_HQD_DEQUEUE_REQUEST` = 2 and
  `SPI_COMPUTE_QUEUE_RESET` = 1; poll `CP_HQD_ACTIVE` bit 0 until clear; deselect; then unmap, re-initialise and re-map the queue.
- **Graphics queue reset:** set `GRBM_GFX_INDEX` to SE broadcast; write `CP_VMID_RESET` with `RESET_REQUEST` = `1 << vmid` of the
  hung job and `PIPE0_QUEUES` (or `PIPE1_QUEUES`) = `1 << queue`; select the queue and poll `CP_GFX_HQD_ACTIVE` bit 0 until clear;
  re-initialise and re-map.
- **Preemption (graphics):** through the KIQ send `UNMAP_QUEUES` action 3 with a trailing fence address and sequence; ring the KIQ
  doorbell; poll the fence slot for the sequence (limit 100 ms). The resumed buffers carry `PRE_RESUME`.
- **Soft reset of the graphics core:** read `GRBM_STATUS`; if any of the PA, SC, BCI, SX, TA, DB, CB, GE, SPI, CP or coherency busy
  bits are set, plan `SOFT_RESET_CP | SOFT_RESET_GFX`; if `GRBM_STATUS2.RLC_BUSY`, plan `SOFT_RESET_RLC` as well. If anything is
  planned: stop the RLC, halt graphics and compute engines, set the planned bits in `GRBM_SOFT_RESET`, read back, wait 50 µs, clear
  them, read back, wait 50 µs.
- **Wait for idle:** poll `GRBM_STATUS` until `GUI_ACTIVE` (bit 31) is clear.

### 10.8 SDMA 5.0

Each SDMA instance has one kernel ring ("gfx" queue) addressed in bytes: the hardware read and write pointer registers hold byte
offsets (dword index << 2) as 64-bit values split over `_RPTR`/`_RPTR_HI` and `_WPTR`/`_WPTR_HI`. The doorbell is 64 bits and carries
the write pointer in bytes.

**Start.** Before the per-instance steps, for every instance (bare metal): with direct loading load the microcode (below); clear
`SDMA0_F32_CNTL.HALT` (un-halt); set `SDMA0_CNTL.AUTO_CTXSW_ENABLE` = 1 and write `SDMA0_PHASE0_QUANTUM`, `PHASE1` and `PHASE2` =
`VALUE` 32 with `UNIT` 0 (a quantum of 32 thousand clocks; a larger request is halved into `VALUE` with `UNIT` incremented until it
fits the field). A virtual function instead first disables context switching and halts, and does the un-halt and context-switch
enable at the end of each instance's start (the host owns the other registers it skips).

Per instance:

1. `SDMA0_SEM_WAIT_FAIL_TIMER_CNTL` = 0.
2. `SDMA0_GFX_RB_CNTL`: `RB_SIZE` = log2(ring bytes / 4). Write.
3. `SDMA0_GFX_RB_RPTR`, `_RPTR_HI`, `_WPTR`, `_WPTR_HI` = 0.
4. `SDMA0_GFX_RB_WPTR_POLL_ADDR_LO/HI` = write-pointer slot address; `SDMA0_GFX_RB_WPTR_POLL_CNTL.F32_POLL_ENABLE` = 1.
5. `SDMA0_GFX_RB_RPTR_ADDR_HI` = high 32 bits of the read-pointer slot address, `SDMA0_GFX_RB_RPTR_ADDR_LO` = low bits &
   `0xFFFFFFFC`; set `RPTR_WRITEBACK_ENABLE` in `SDMA0_GFX_RB_CNTL`.
6. `SDMA0_GFX_RB_BASE` = ring address >> 8, `SDMA0_GFX_RB_BASE_HI` = ring address >> 40.
7. `SDMA0_GFX_MINOR_PTR_UPDATE` = 1; write `SDMA0_GFX_RB_WPTR`/`_HI` = current write pointer in bytes; set
   `SDMA0_GFX_DOORBELL.ENABLE` (bit 28) and `SDMA0_GFX_DOORBELL_OFFSET.OFFSET` = doorbell slot index; program the NBIO range
   `BIF_SDMAn_DOORBELL_RANGE` with `OFFSET` = slot index and `SIZE` = 20; `SDMA0_GFX_MINOR_PTR_UPDATE` = 0.
8. `SDMA0_CNTL`: `UTC_L1_ENABLE` = 1 and `MIDCMD_PREEMPT_ENABLE` = 1.
9. `SDMA0_UTCL1_CNTL`: `RESP_MODE` = 3, `REDO_DELAY` = 9.
10. `SDMA0_UTCL1_PAGE`: keep the register masked with `0x00FF0FFF` and OR in `0xE000`: L2 read policy (bits 13:12) = 2
    (no-allocate), L2 write policy (bits 15:14) = 3 (bypass).
11. `SDMA0_F32_CNTL.HALT` = 0 (un-halt again; bare metal, whatever the load path).
12. `SDMA0_GFX_RB_CNTL.RB_ENABLE` = 1; `SDMA0_GFX_IB_CNTL.IB_ENABLE` = 1.
13. (Context switching was enabled before the per-instance steps, see above.)
14. Ring test: write `0xCAFEDEAD` to a memory slot, submit a `WRITE` packet storing `0xDEADBEEF` there, poll.

Under SR-IOV the kernel-mode virtual function skips the engine enable steps that the host owns.

**Direct firmware load (emulation only):** halt (`SDMA0_F32_CNTL.HALT` = 1), write `SDMA0_UCODE_ADDR` = 0, stream the image dwords
to `SDMA0_UCODE_DATA`, write `SDMA0_UCODE_ADDR` = firmware version.

**Packets.** Every SDMA packet starts with a header dword: opcode in bits 7:0, sub-opcode in bits 15:8, packet-specific bits above.
All layouts are in [Navi1x.Structures.md](Navi1x.Structures.md). The ones a driver needs:

| Operation | Opcode / sub-opcode | Dwords |
|---|---|---|
| NOP | 0 | header only; bits 29:16 of the header hold the number of extra NOP dwords that follow |
| Linear copy | 1 / 0 | header (bit 18 = TMZ), byte count - 1, 0, source low, source high, destination low, destination high. Maximum `0x400000` bytes per packet |
| Write data | 2 / 0 | header, destination low, high, dword count - 1, data... |
| Indirect buffer | 4 | header `| vmid << 16` (4 bits), buffer address low & `0xFFFFFFE0`, high, length in dwords, context-save address low, high |
| Fence | 5 | header with memory type 3 in bits 18:16, address low, high, 32-bit value. A 64-bit sequence needs two fence packets (address, then address + 4) |
| Trap (interrupt) | 6 | header, interrupt context value (0) |
| Poll register/memory | 8 | header (`HDP_FLUSH` bit 26, `FUNC` bits 30:28 with 3 = equal, `MEM_POLL` bit 31), address low, address high, reference, mask, `interval | retry count << 16` |
| Constant fill | 11 / 0 | header (fill size code in bits 31:30; the reference leaves it 0), destination low, high, 32-bit pattern, byte count - 1. Maximum `0x400000` bytes |
| Generate PTE/PDE | 12 / 0 | header, table address low, high, flags low, high, first value low, high, increment, 0, entry count - 1 (10 dwords): entry i = (first value + i × increment) \| flags |
| Copy PTEs | 1 / 0 | the linear copy with byte count = entries × 8 |
| Register write | 14 | header with byte-enable `0xF` in bits 31:28, register dword index, value |
| Cache flush (GCR) | 17 | see the companion for the five dwords |

Usage patterns:

- **Indirect buffer:** the 6-dword indirect packet must end on an 8-dword boundary, so first emit `(2 - write pointer) & 7` NOP
  dwords. The buffer itself is padded to a multiple of 8 dwords with one NOP whose count field covers the rest. Ring submissions
  are padded to a multiple of 16 dwords with single NOPs.
- **Fence with interrupt:** fence packet(s), then a trap packet.
- **HDP flush:** poll packet with `HDP_FLUSH` = 1, `FUNC` = 3, address low = `GPU_HDP_FLUSH_DONE` index << 2, address high =
  `GPU_HDP_FLUSH_REQ` index << 2, reference = mask = `SDMA0 << instance` (bits 10, 11), retry `0xFFF`, interval 10.
- **Pipeline sync:** poll packet with `MEM_POLL` = 1, `FUNC` = 3, fence address, reference = sequence, mask `0xFFFFFFFF`, retry
  `0xFFF`, interval 4.
- **Register wait:** poll packet with register index << 2, 0, value, mask, retry `0xFFF`, interval 10.
- **Page-table flush:** register writes of the context's page-table base, then write of the invalidate request and a wait on the
  acknowledge (section 9.5).

**Stopping and resetting a queue.** Disable the ring (`RB_ENABLE` = 0, `IB_ENABLE` = 0); set `SDMA0_FREEZE.FREEZE`; poll for
`SDMA0_FREEZE.FROZEN` (fall back to checking that `SDMA0_STATUS1_REG & 0x3FF == 0x3FF`); set `SDMA0_F32_CNTL.HALT`; clear
`SDMA0_CNTL.UTC_L1_ENABLE`; pulse `GRBM_SOFT_RESET.SOFT_RESET_SDMA0 << instance` (set, 50 µs, clear, 50 µs); clear `FREEZE`; start
the instance again as above, restoring the saved pointers.

**Preemption.** Emit a trailing fence, write `SDMA0_GFX_PREEMPT` = 1 (MMIO `0x04C40`, plus `0x1800` for instance 1), poll the fence
slot, write 0.

## 11. Rendering and compute state

Register addresses in this section are the byte addresses of [Navi1x.Registers.md](Navi1x.Registers.md), where every field and
enumerated value is listed. State is written with `SET_CONTEXT_REG` (`0x28000` range), `SET_SH_REG` (`0xB000` range) and
`SET_UCONFIG_REG` (`0x30000` range); see section 5.1 for the offset encoding.

### 11.1 Geometry pipeline configurations

GFX10 has two geometry pipelines, chosen per draw by `VGT_SHADER_STAGES_EN` (`0x028B54`):

- **Legacy:** hardware stages LS, HS, ES, GS, VS. The vertex stage of the API runs in hardware VS (or LS with tessellation, ES with
  a geometry shader); a geometry shader writes its output to the GSVS ring in memory and a separate "copy shader" in hardware VS
  reads it back.
- **NGG (next-generation geometry):** hardware stages HS and a single merged "primitive shader" that occupies the ES and GS slots
  ("GS" program registers). It receives whole subgroups of vertices and primitives in one wave group, keeps intermediate data in
  LDS instead of memory rings, and exports positions, parameters and the primitive connectivity itself. NGG is the default on Navi1x
  for every case; the legacy pipeline remains available (and is required for some cases, for example legacy streamout-heavy paths
  in older drivers).

`VGT_SHADER_STAGES_EN` composition:

| Pipeline | Value |
|---|---|
| Tessellation (any) | `LS_EN` = on (1), `HS_EN` = 1, `DYNAMIC_HS` = 1; plus the rest of the row that applies |
| Tessellation + legacy GS | `ES_EN` = DS (1), `GS_EN` = 1, `VS_EN` = copy shader (2) |
| Tessellation + NGG | `ES_EN` = DS (1), `PRIMGEN_EN` = 1 |
| Tessellation, legacy, no GS | `VS_EN` = DS (1) |
| Legacy GS, no tessellation | `ES_EN` = real (2), `GS_EN` = 1, `VS_EN` = copy shader (2) |
| NGG (with or without an API geometry shader), no tessellation | `ES_EN` = real (2), `PRIMGEN_EN` = 1; plus `GS_EN` = 1 when there is an API geometry shader |
| Legacy VS only | 0 (hardware VS runs the vertex shader) |

Always OR in `MAX_PRIMGRP_IN_WAVE` = 2, and the wave-size bits `HS_W32_EN`, `GS_W32_EN`, `VS_W32_EN` for stages compiled for 32-lane
waves (legacy GS supports only 64-lane waves). For NGG also set `PRIMGEN_PASSTHRU_EN` when the primitive shader neither culls nor
changes the primitive count (one output primitive per input primitive, no geometry shader, no streamout), and `NGG_WAVE_ID_EN` when
the shader needs the ordered wave id (streamout, primitive-id ordering). `PRIMGEN_PASSTHRU_NO_MSG` does not exist on Navi1x (it
starts with Navi 23).

### 11.2 Shader program registers

Each hardware stage has a program address (`PGM_LO` = address >> 8, `PGM_HI` = address >> 40), two resource words and 32 user-data
registers that are loaded into the first scalar registers of each wave.

| Hardware stage | `PGM_LO` | `RSRC1` | `RSRC2` | User data 0 |
|---|---|---|---|---|
| PS | `0x00B020` | `0x00B028` | `0x00B02C` | `0x00B030` |
| VS (legacy) | `0x00B120` | `0x00B128` | `0x00B12C` | `0x00B130` |
| GS (legacy GS, and the NGG primitive shader; address goes in the ES slot) | `0x00B320` | `0x00B228` | `0x00B22C` | `0x00B230` |
| HS (merged LS+HS; address goes in the LS slot) | `0x00B520` | `0x00B428` | `0x00B42C` | `0x00B430` |
| Compute | `0x00B830` | `0x00B848` | `0x00B84C` | `0x00B900` |

`RSRC1` holds: VGPR count as `(n - 1) / 4` for 64-lane waves or `(n - 1) / 8` for 32-lane, SGPR count as `(n - 1) / 8`, float mode,
`DX10_CLAMP`, `MEM_ORDERED`, and per stage `WGP_MODE` (HS, GS, compute), `GS_VGPR_COMP_CNT` / `LS_VGPR_COMP_CNT` /
`VGPR_COMP_CNT` (how many input VGPRs the hardware pre-loads), and for PS `LOAD_PROVOKING_VTX`. `RSRC2` holds the user-SGPR count
(low 5 bits, with the sixth bit in `USER_SGPR_MSB`), exception enables, `SCRATCH_EN`, `OC_LDS_EN` (off-chip tessellation LDS),
`LDS_SIZE` (in 512-byte units for the merged stages), `ES_VGPR_COMP_CNT` (GS), `SHARED_VGPR_CNT` (blocks of 8 shared VGPRs for
32-lane waves), and for compute the `TGID_X/Y/Z_EN`, `TIDIG_COMP_CNT`, `TG_SIZE_EN` and `LDS_SIZE` fields. Compute also has `RSRC3`
at `0x00B8A0`.

Per-stage compute-unit masks and wave limits: `SPI_SHADER_PGM_RSRC3_PS/VS/GS/HS` (`CU_EN` 16 bits, `WAVE_LIMIT` 6 bits = `0x3F` for
no limit) and `SPI_SHADER_PGM_RSRC4_GS/VS` (upper `CU_EN` bits and, for GS, `SPI_SHADER_LATE_ALLOC_GS`). When the kernel reports a
restricted compute-unit mask, AND every `CU_EN` field with it.

**Late allocation** (letting position-only geometry waves start before parameter-cache space is granted):

- no late allocation (limit 0, all compute units enabled) if the chip has 2 or fewer good compute units per shader array, if the
  shader uses scratch memory, or for NGG on Navi 14 (hardware bug);
- otherwise the limit, in 64-lane waves per shader array, is `good CUs per array × 10` for a culling NGG shader and
  `good CUs per array × 4` otherwise, capped at 64 for NGG on GFX10 (hardware hang above that);
- with late allocation on GFX10, compute units 2 and 3 must be removed from the stage's `CU_EN` mask (hardware deadlock otherwise).

The limit goes in `SPI_SHADER_LATE_ALLOC_VS.LIMIT` (`0x00B11C`, legacy VS) or `SPI_SHADER_PGM_RSRC4_GS.SPI_SHADER_LATE_ALLOC_GS`
(NGG). `GE_PC_ALLOC` (`0x030980`) then gets `OVERSUB_EN` = 1 and `NUM_PC_LINES` = `oversubscribed lines - 1`, where the
oversubscribed line count is `pc_lines / 4` when late allocation is on (0, disabled, otherwise), multiplied for a culling NGG shader
by 2 (up to 2 parameter exports), 3 (3 or 4) or 4 (more).

### 11.3 NGG registers

| Register | Value |
|---|---|
| `SPI_VS_OUT_CONFIG` (`0x0286C4`) | `VS_EXPORT_COUNT` = max(parameter exports, 1) - 1, `PRIM_EXPORT_COUNT` = per-primitive parameter exports, `NO_PC_EXPORT` = 1 when there are no parameter exports at all |
| `SPI_SHADER_IDX_FORMAT` (`0x028708`) | `IDX0_EXPORT_FORMAT` = 1 component; 2 components when the shader exports per-primitive layer, viewport or shading rate |
| `SPI_SHADER_POS_FORMAT` (`0x02870C`) | `POS0` = 4 components; `POS1..3` = 4 components when 2, 3, 4 position exports exist, else none |
| `PA_CL_VS_OUT_CNTL` (`0x02881C`) | `USE_VTX_POINT_SIZE`, `USE_VTX_RENDER_TARGET_INDX`, `USE_VTX_VIEWPORT_INDX` as written by the shader; `VS_OUT_MISC_VEC_ENA` and `VS_OUT_MISC_SIDE_BUS_ENA` = any of those; `VS_OUT_CCDIST0_VEC_ENA` / `CCDIST1_VEC_ENA` = any clip or cull distance in 0-3 / 4-7; cull mask in bits 15:8, clip mask in bits 7:0 |
| `VGT_PRIMITIVEID_EN` (`0x028A84`) | `PRIMITIVEID_EN` when the next stage reads the primitive id; `NGG_DISABLE_PROVOK_REUSE` = 1 when a vertex-stage primitive shader exports the primitive id |
| `GE_MAX_OUTPUT_PER_SUBGROUP` (`0x0287FC`) | `MAX_VERTS_PER_SUBGROUP` = maximum output vertices (section 11.4) |
| `GE_NGG_SUBGRP_CNTL` (`0x028B4C`) | `PRIM_AMP_FACTOR` = maximum output primitives per input primitive (1 without a geometry shader), `THDS_PER_SUBGRP` = 0 |
| `VGT_GS_INSTANCE_CNT` (`0x028B90`) | `CNT` = geometry shader invocations (1 without), `ENABLE` = invocations > 1, `EN_MAX_VERT_OUT_PER_GS_INSTANCE` per section 11.4 |
| `VGT_GS_ONCHIP_CNTL` (`0x028A44`) | `ES_VERTS_PER_SUBGRP` = max ES vertices, `GS_PRIMS_PER_SUBGRP` = max GS primitives, `GS_INST_PRIMS_IN_SUBGRP` = max GS primitives × invocations |
| `VGT_GS_MAX_VERT_OUT` (`0x028B38`) | vertices the geometry shader may emit per invocation |
| `GE_CNTL` (`0x03096C`) | `PRIM_GRP_SIZE` = max GS primitives, `VERT_GRP_SIZE` = max ES vertices, `BREAK_WAVE_AT_EOI` = 1 when a tessellation stage or the following stage uses the primitive id. Hang workaround on GFX10: without tessellation, and unless max ES vertices is 256, set `VERT_GRP_SIZE` = max ES vertices - 5 (0 if that is not positive) |
| `VGT_ESGS_RING_ITEMSIZE` (`0x028AAC`) | 1 in the preamble; ES-to-GS vertex stride in dwords when a geometry shader is present |
| `PA_CL_NGG_CNTL` (`0x028838`) | `INDEX_BUF_EDGE_FLAG_ENA` = 1 when the rasteriser draws polygons as points or lines (so that the edge flags of decomposed primitives are honoured), else 0; `VERTEX_REUSE_DEPTH` = 0 on GFX10 (30 starts with GFX10.3). It is rasteriser state, written with the other `PA_*` registers. Vertex reuse of the provoking vertex is turned off through `VGT_PRIMITIVEID_EN.NGG_DISABLE_PROVOK_REUSE` (row above), not here |

For the legacy pipeline, `GE_CNTL` is instead `PRIM_GRP_SIZE` = 128 (no GS, no tessellation), the number of patches per draw group
(tessellation) or the GS primitives per subgroup (legacy GS); `VERT_GRP_SIZE` = 256 (vertex grouping off); `BREAK_WAVE_AT_EOI` as
above. A legacy VS after tessellation uses `VGT_GS_ONCHIP_CNTL` = ES vertices 250, GS primitives 126, instanced primitives 126.
Legacy GS additionally programs `VGT_GSVS_RING_OFFSET_1..3` (cumulative per-stream sizes: components of stream × max vertices),
`VGT_GSVS_RING_ITEMSIZE` (total), `VGT_GS_VERT_ITEMSIZE_0..3` (components per stream), `VGT_GS_MAX_PRIMS_PER_SUBGROUP`,
`VGT_ESGS_RING_ITEMSIZE`, and the ESGS/GSVS ring base and size through the remapped registers of section 6.7.

### 11.4 NGG subgroup sizing

Inputs: the input primitive type (vertices per primitive `vpp`, adjacency or not), whether an API geometry shader exists, its
maximum output vertices `gs_out` and invocation count `inv` (at least 1), the wave size, the ES-to-GS vertex stride and the per-vertex
LDS size of the output in bytes, and the scratch LDS size. The work-group target and limit are 256 lanes. LDS budget is
`16 × 1024` dwords minus the scratch size and padding, in dwords.

1. Minimum ES vertices per subgroup on GFX10: `24 - 1 + vpp` (hardware requirement).
2. Start with max ES vertices = max GS primitives = 256.
3. With a geometry shader: let `out_per_prim` = `gs_out × inv`. If it fits in 256 lanes, limit max GS primitives to
   `256 / out_per_prim`. Otherwise use one geometry-shader instance per subgroup: set the "max vertices out per GS instance" flag,
   max GS primitives = 1 and `out_per_prim` = `gs_out`. LDS per ES vertex = stride / 4 dwords; LDS per GS primitive =
   (output vertex size / 4) × `out_per_prim`. If one primitive's output does not fit the LDS budget and the input is not
   tessellation, fall back to the per-instance mode.
4. Without a geometry shader: LDS per ES vertex = output vertex size / 4, none per primitive.
5. Clamp max ES vertices to budget / LDS-per-vertex and max GS primitives to budget / LDS-per-primitive; then max ES vertices to
   max GS primitives × `vpp`; then max GS primitives to what the vertices can feed (with a geometry shader: vertices / `vpp`, halved
   again for adjacency types; without: vertices).
6. If the two together exceed the budget, scale both down proportionally and repeat the clamps.
7. Unless in per-instance mode, round both up to a multiple of the wave size and re-apply all clamps (including "at least the
   minimum ES vertices") until nothing changes. In per-instance mode just raise max ES vertices to the minimum.
8. Maximum output vertices = `gs_out` (per-instance mode), max GS primitives × `inv` × `gs_out` (geometry shader), or max ES
   vertices (none). It must not exceed 256.
9. LDS to request = min(max ES vertices, max GS primitives × `vpp`) × LDS-per-vertex + max GS primitives × LDS-per-primitive +
   scratch.

### 11.5 NGG shader interface

Inputs to the primitive shader (scalar registers set up by the hardware, in addition to user data):

- **Group info:** bits 11:0 ordered wave id, bits 20:12 number of vertices in the subgroup, bits 30:22 number of primitives.
- **Merged wave info:** bits 7:0 number of ES-phase lanes (vertices) in this wave, bits 15:8 number of GS-phase lanes (primitives)
  (in a merged LS+HS wave the same two bytes hold the LS and HS lane counts), bits 23:16 the GS wave id used by the legacy geometry
  pipeline, bits 27:24 the index of this wave within the subgroup, bits 31:28 the number of waves in the subgroup.
- **Vertex indices:** in the normal mode three registers hold six 16-bit vertex offsets (two per register), relative to the subgroup.
  In passthrough mode one register holds the whole primitive already in export format: bits 8:0 index 0, bit 9 edge flag 0,
  bits 18:10 index 1, bit 19 edge flag 1, bits 28:20 index 2, bit 29 edge flag 2, bit 31 = 0.
- Primitive id and invocation id as for a legacy geometry shader.

What the shader must do:

1. In the first wave of the subgroup (wave index 0), before any export: send the "GS allocation request" message (message type 9)
   with payload `vertex count | primitive count << 12` (vertex count in bits 10:0, primitive count in bits 22:12). Without culling
   these are the input counts; with culling, the surviving counts.
2. Export each primitive to the primitive export target with the connectivity word in the format above; bit 31 set marks the
   primitive as culled ("null primitive"). The last export carries the "done" flag.
3. Export positions to the position targets and parameters to the parameter targets, the last of each with "done".
4. A geometry shader ends with the message "GS done" (type 3); emit and cut use message 2 with op 2 (emit), 1 (cut) or 3 (both) in
   bits 5:4 for the legacy pipeline.

The interior sequencing of waves, the exact layout of the merged-wave-info wave-count bits, and the LDS layouts used for culling,
streamout and geometry-shader output are conventions of the shader compiler rather than hardware and are in
[GcnShaderIsa.md](GcnShaderIsa.md) where they affect instruction encoding.

### 11.6 State preamble

Written once per context (or at the start of every command buffer). Values that apply to GFX10 only (not GFX10.3 or later) are
marked.

Compute:

| Register | Value |
|---|---|
| `CP_COHER_START_DELAY` | `0x20` (GFX10 default) |
| `TA_CS_BC_BASE_ADDR`, `_HI` | compute border-colour table address >> 8, >> 40 |
| `COMPUTE_PGM_HI` | high bits (>> 40) of the 32-bit-addressable shader region |
| `COMPUTE_STATIC_THREAD_MGMT_SE0..3` | compute-unit enable mask per shader engine (0 for absent engines) |
| `COMPUTE_USER_ACCUM_0..3` | 0 |
| `COMPUTE_DISPATCH_TUNNEL` | 0 |

Graphics:

| Register | Value |
|---|---|
| `SPI_SHADER_PGM_RSRC3_PS` | `CU_EN` = all, `WAVE_LIMIT` = `0x3F` |
| `SPI_SHADER_REQ_CTRL_PS` | `SOFT_GROUPING_EN` = 1, `NUMBER_OF_REQUESTS_PER_CU` = 3 |
| `SPI_SHADER_USER_ACCUM_PS_0..3` | 0 |
| `SPI_SHADER_PGM_RSRC4_VS` (GFX10 only) | `CU_EN` = `0xFFFF` |
| `SPI_SHADER_REQ_CTRL_VS`, `SPI_SHADER_USER_ACCUM_VS_0..3` (GFX10 only) | 0 |
| `SPI_SHADER_PGM_RSRC4_PS`, `SPI_SHADER_PGM_RSRC4_HS` (GFX10 only) | `CU_EN` = `0xFFFF` (compute units 16-31) |
| `SPI_SHADER_USER_ACCUM_ESGS_0..3` | 0 |
| `SPI_SHADER_PGM_HI_ES`, `SPI_SHADER_PGM_HI_LS` | high bits of the shader region |
| `SPI_SHADER_PGM_RSRC3_HS` | `CU_EN` = `0xFFFF`, `WAVE_LIMIT` = `0x3F` |
| `SPI_SHADER_USER_ACCUM_LSHS_0..3` | 0 |
| `DB_DFSM_CONTROL` (GFX10 only) | `PUNCHOUT_MODE` = force off |
| `DB_RMI_L2_CACHE_CONTROL` | cache policies for Z, stencil, HTILE: stream for writes and no-allocate for reads unless the surfaces are meant to stay in GL2 |
| `CB_RMI_GL2_CACHE_CONTROL` | colour and FMASK: stream writes / no-allocate reads; CMASK and DCC: LRU writes and reads when the chip has 4 or fewer render backends, otherwise stream writes / no-allocate reads |
| `TA_BC_BASE_ADDR`, `_HI` | border-colour table address >> 8, >> 40 |
| `PA_SU_SMALL_PRIM_FILTER_CNTL` | `SMALL_PRIM_FILTER_ENABLE` = 1 |
| `VGT_HOS_MAX_TESS_LEVEL` | 64.0 (float bits) |
| `VGT_ESGS_RING_ITEMSIZE` | 1 |
| `VGT_TESS_DISTRIBUTION` | `ACCUM_ISOLINE` 12, `ACCUM_TRI` 30, `ACCUM_QUAD` 24, `DONUT_SPLIT` 24, `TRAP_SPLIT` 6 |
| `PA_SC_BINNER_CNTL_1` | `MAX_ALLOC_COUNT` = `pc_lines / 3 - 1`, `MAX_PRIM_PER_BATCH` = 1023 |
| `PA_SC_NGG_MODE_CNTL` | `MAX_DEALLOCS_IN_WAVE` = 512 |
| `VGT_VERTEX_REUSE_BLOCK_CNTL` | 14 (only affects the legacy pipeline) |
| `GE_INDX_OFFSET` | 0 |
| `GE_MIN_VTX_INDX`, `GE_MAX_VTX_INDX` | 0 and `0xFFFFFFFF` |
| `VGT_INSTANCE_BASE_ID`, `GE_STEREO_CNTL`, `GE_USER_VGPR_EN` | 0 |
| `PA_SU_LINE_STIPPLE_VALUE`, `PA_SC_LINE_STIPPLE_STATE` | 0 |

### 11.7 Render targets

Colour target `n` (registers repeat every `0x3C` bytes from `CB_COLOR0_BASE` at `0x028C60`, with the GFX10 extensions in separate
arrays):

| Register | Value |
|---|---|
| `CB_COLORn_BASE` | (address + surface offset) >> 8, OR the tile-swizzle value in the low bits |
| `CB_COLORn_BASE_EXT` | address >> 40 |
| `CB_COLORn_VIEW` | `SLICE_START` = first layer, `SLICE_MAX` = last layer (13 bits each on GFX10), `MIP_LEVEL` = level |
| `CB_COLORn_INFO` | `FORMAT`, `NUMBER_TYPE`, `COMP_SWAP`, `ENDIAN`, blend controls, `COMPRESSION` = 1 with FMASK, `FAST_CLEAR`, `DCC_ENABLE` |
| `CB_COLORn_ATTRIB` | `NUM_SAMPLES` = log2(samples), `NUM_FRAGMENTS` = log2(stored samples), `FORCE_DST_ALPHA_1` |
| `CB_COLORn_ATTRIB2` | `MIP0_WIDTH` = width - 1, `MIP0_HEIGHT` = height - 1, `MAX_MIP` = levels - 1 |
| `CB_COLORn_ATTRIB3` | `MIP0_DEPTH` = layers (or depth) - 1 as given by the surface, `RESOURCE_TYPE`, `RESOURCE_LEVEL` = 1, `COLOR_SW_MODE`, `FMASK_SW_MODE` = swizzle modes, `CMASK_PIPE_ALIGNED` = 1, `DCC_PIPE_ALIGNED` per surface |
| `CB_COLORn_DCC_CONTROL` | `MAX_UNCOMPRESSED_BLOCK_SIZE` = 256 bytes, `MAX_COMPRESSED_BLOCK_SIZE`, `MIN_COMPRESSED_BLOCK_SIZE`, `INDEPENDENT_64B_BLOCKS`, `INDEPENDENT_128B_BLOCKS` per surface |
| `CB_COLORn_DCC_BASE` (+`_EXT`) | (address + DCC offset) >> 8, OR the tile swizzle limited to the DCC alignment |
| `CB_COLORn_CMASK`, `CB_COLORn_FMASK` (+`_EXT`) | metadata addresses >> 8 (FMASK with its own tile swizzle) |

Depth-stencil:

| Register | Value |
|---|---|
| `DB_Z_READ_BASE`, `DB_Z_WRITE_BASE` (+ `_HI`) | address >> 8 |
| `DB_STENCIL_READ_BASE`, `DB_STENCIL_WRITE_BASE` (+ `_HI`) | (address + stencil offset) >> 8 |
| `DB_DEPTH_VIEW` | `SLICE_START`, `SLICE_MAX` (low 11 bits) with `SLICE_START_HI`, `SLICE_MAX_HI` (bits above 11), `Z_READ_ONLY`, `STENCIL_READ_ONLY`, `MIPID` = level |
| `DB_Z_INFO` | `FORMAT`, `NUM_SAMPLES` = log2, `SW_MODE`, `MAXMIP` = levels - 1; with HTILE: `TILE_SURFACE_ENABLE` = 1, `ALLOW_EXPCLEAR`; `DECOMPRESS_ON_N_ZPLANES` per section 16 |
| `DB_STENCIL_INFO` | `FORMAT`, `SW_MODE`; with HTILE: `TILE_STENCIL_DISABLE` if HTILE has no stencil, `ALLOW_EXPCLEAR` |
| `DB_DEPTH_SIZE_XY` | `X_MAX` = width - 1, `Y_MAX` = height - 1 |
| `DB_HTILE_DATA_BASE` (+ `_HI`) | (address + HTILE offset) >> 8 |
| `DB_HTILE_SURFACE` | `FULL_CACHE` = 1, `PIPE_ALIGNED` = 1 |

Surface layout (offsets, pitches, metadata sizes, tile swizzle) follows AMD's address library version 2. The swizzle-mode codes used
in `SW_MODE` fields and descriptors are:

| Code | Mode | Code | Mode | Code | Mode |
|---|---|---|---|---|---|
| 0 | linear | 9 | 64 KiB S | 22 | 4 KiB D, XOR |
| 1 | 256 B S | 10 | 64 KiB D | 23 | 4 KiB R, XOR |
| 2 | 256 B D | 11 | 64 KiB R | 24 | 64 KiB Z, XOR |
| 3 | 256 B R | 16-19 | 64 KiB Z/S/D/R, T variant | 25 | 64 KiB S, XOR |
| 4 | 4 KiB Z | 20 | 4 KiB Z, XOR | 26 | 64 KiB D, XOR |
| 5-7 | 4 KiB S / D / R | 21 | 4 KiB S, XOR | 27 | 64 KiB R, XOR |
| 8 | 64 KiB Z | | | | |

S is standard, D display, R render-target (rotated), Z depth micro-tiling. On GFX10 render targets normally use 64 KiB R XOR
(27), depth and MSAA metadata 64 KiB Z XOR (24), and displayable linear or 64 KiB S/D/R XOR surfaces are exchanged with the display
through format modifiers. The equations that turn (x, y, sample) into a byte offset for each mode, and the DCC/HTILE/CMASK address
equations, are not reproduced here (see Open gaps).

### 11.8 Resource descriptors

Shaders read buffers, images and samplers through descriptors in memory; the word layouts are at the end of
[Navi1x.Registers.md](Navi1x.Registers.md).

**Buffer (4 dwords):** word 0 = address low; word 1 = address high (16 bits) and stride; word 2 = number of records (in elements
when a stride is used, bytes otherwise); word 3 = component swizzle, `FORMAT` (GFX10 combined format code), `RESOURCE_LEVEL` = 1,
`OOB_SELECT` (how out-of-bounds is detected: structured with offset, indexed, or raw), `TYPE` = buffer.

**Image (8 dwords), GFX10:**

| Word | Contents |
|---|---|
| 0 | (address >> 8) OR tile swizzle in the low bits |
| 1 | address >> 40 (low byte), `MIN_LOD` (8.8 fixed point of the clamped minimum level), `FORMAT` (9-bit GFX10 image format), `WIDTH_LO` = low 2 bits of width - 1 |
| 2 | `WIDTH_HI` = (width - 1) >> 2, `HEIGHT` = height - 1, `RESOURCE_LEVEL` = 1 |
| 3 | `DST_SEL_X/Y/Z/W` (component swizzle: 0 zero, 1 one, 4-7 X/Y/Z/W), `BASE_LEVEL`, `LAST_LEVEL`, `SW_MODE`, `BC_SWIZZLE`, `TYPE` (1D, 2D, 3D, cube, arrays, MSAA) |
| 4 | `DEPTH` (depth - 1 for 3D, last layer for arrays), `BASE_ARRAY` = first layer |
| 5 | `ARRAY_PITCH` (set for 3D images viewed as a 2D array of slices), `MAX_MIP` = levels - 1, `PERF_MOD` = 4 |
| 6 | With DCC: `COMPRESSION_EN` = 1, `MAX_UNCOMPRESSED_BLOCK_SIZE` = 256 bytes, `MAX_COMPRESSED_BLOCK_SIZE`, `ALPHA_IS_ON_MSB`, and the low part of the metadata address |
| 7 | Metadata (DCC or HTILE) address >> 16 |

For multisampled images `BASE_LEVEL` = 0 and `LAST_LEVEL` = `MAX_MIP` = log2(samples). A depth image that the hardware stores with
upgraded precision uses the "32-bit float, clamped" format code instead of plain 32-bit float. With DCC or texture-compatible HTILE
the metadata address is (surface address + metadata offset), with the tile swizzle shifted left by 8 and limited to the metadata
alignment ORed in.

**Sampler (4 dwords):** wrap modes, anisotropy ratio, depth compare function, LOD range and bias (8.8 fixed point), filters,
border-colour type and pointer (index into the border-colour table set by `TA_BC_BASE_ADDR`). On GFX10 anisotropic filtering needs
the filter fields to be set to the anisotropic variants explicitly.

**FMASK** is a second image descriptor (format code chosen by sample and fragment count) on chips that use FMASK; GFX10 does.

### 11.9 Draw and dispatch packets

All are PM4 type-3 packets (header: bits 31:30 = 3, bits 29:16 = payload dwords - 1, bits 15:8 opcode, bit 1 shader type (1 =
compute, required on packets that the compute path must see, such as `DISPATCH_*` and a compute `SET_BASE`), bit 0 predicate (the
packet is skipped when the current predication result says so)). Payload dwords are listed in order; addresses are byte addresses
split into a low and a high dword.

Per-draw state packets:

| Opcode | Packet | Payload |
|---|---|---|
| `0x7A` | `SET_UCONFIG_REG_INDEX` (needs CP microcode feature 26 or later) | register offset in the user-config range with the index in bits 31:28; then the value. `VGT_PRIMITIVE_TYPE` (`0x030908`, field `PRIM_TYPE` [5:0], values of `VGT_DI_PRIM_TYPE` in the companion) is written with index 1, `VGT_INDEX_TYPE` (`0x03090C`, `INDEX_TYPE` [1:0]: 0 = 16-bit, 1 = 32-bit, 2 = 8-bit) with index 2 |
| `0x26` | `INDEX_BASE` | index-buffer address low (2-byte aligned), address high |
| `0x13` | `INDEX_BUFFER_SIZE` | number of indices that may be fetched from the index base (reads beyond it return 0) |
| `0x2F` | `NUM_INSTANCES` | instance count |
| `0x11` | `SET_BASE` | base index 1 (draw/dispatch indirect argument base), address low, address high. Set the shader-type bit for the dispatch base |

Draws:

| Opcode | Packet | Payload |
|---|---|---|
| `0x2D` | `DRAW_INDEX_AUTO` | vertex count; draw initiator = `SOURCE_SELECT` 2 (auto index) `| USE_OPAQUE` [6] when the count comes from streamout |
| `0x27` | `DRAW_INDEX_2` | maximum index count past the start address; start address low; start address high; index count; draw initiator = `SOURCE_SELECT` 0 (DMA) `| NOT_EOP` [5] |
| `0x35` | `DRAW_INDEX_OFFSET_2` | maximum index count; offset in indices from `INDEX_BASE`; index count; draw initiator |
| `0x24` / `0x25` | `DRAW_INDIRECT` / `DRAW_INDEX_INDIRECT` | byte offset of the argument record from the `SET_BASE` address; SH register (dword offset from `0xB000`) that receives the base vertex; SH register that receives the start instance (0 = none); draw initiator |
| `0x2C` / `0x38` | `DRAW_INDIRECT_MULTI` / `DRAW_INDEX_INDIRECT_MULTI` | data offset; base-vertex register; start-instance register; draw-id register in the low bits with the "draw index enable" and "count indirect enable" flags in high bits (unverified positions: bits 31 and 30 by analogy with the mesh variant); maximum draw count; count address low, high (used when count indirect is on); stride in bytes between records; draw initiator |
| `0x15` | `DISPATCH_DIRECT` | group counts X, Y, Z; dispatch initiator |
| `0x16` | `DISPATCH_INDIRECT` | graphics ring: byte offset from the `SET_BASE` address, dispatch initiator. Compute queue: address low, address high, dispatch initiator |

Indirect argument records in memory, one dword per field: non-indexed draw = vertex count, instance count, first vertex, first
instance; indexed draw = index count, instance count, first index, vertex offset, first instance; dispatch = X, Y, Z group counts.
The command processor writes "first vertex"/"vertex offset" and "first instance" into the two SH registers named in the packet, which
the vertex shader reads as user data; it does not add them to the vertex index itself.

`NOT_EOP` lets consecutive indexed draws share waves; only legal when only user data changes between them and never on the last
draw. The dispatch initiator (`COMPUTE_DISPATCH_INITIATOR`, `0x00B800`) is `COMPUTE_SHADER_EN` = 1, `CS_W32_EN` for 32-lane waves,
`FORCE_START_AT_000` when no base work-group offset is used, `PARTIAL_TG_EN` when the last group is partial, and
`USE_THREAD_DIMENSIONS` when the counts are in threads instead of groups.

`EVENT_WRITE` (`0x46`): dword 1 = `EVENT_TYPE` [5:0] (values `VGT_EVENT_TYPE` in the companion) `| EVENT_INDEX` [11:8]; for the
sampling events (`ZPASS_DONE`, `SAMPLE_PIPELINESTAT`, streamout statistics) two more dwords give the destination address. The event
index is 4 for `VS_PARTIAL_FLUSH`, `PS_PARTIAL_FLUSH` and `CS_PARTIAL_FLUSH`, 1 for `ZPASS_DONE` and `PIXEL_PIPE_STAT_CONTROL`, 0 for
the other plain events (`VGT_FLUSH`, `SQ_NON_EVENT`, `FLUSH_AND_INV_*_META`). In `RELEASE_MEM` the index is 5 for timestamp
(`*_TS`) events and 6 for `CS_DONE`/`PS_DONE`.

### 11.10 Barriers and cache flushes (GCR)

GFX10 replaces the older coherency bits with a **GCR control word** that names each cache. In `ACQUIRE_MEM` it has this layout:

| Bits | Field | Meaning |
|---|---|---|
| 1:0 | `GLI_INV` | instruction cache: 0 none, 1 all, 2 range, 3 first and last line |
| 3:2 | `GL1_RANGE` | 0 all, 2 range, 3 first and last |
| 4 | `GLM_WB` | write back the metadata cache |
| 5 | `GLM_INV` | invalidate the metadata cache (GLM does not support write-back alone: set both) |
| 6 | `GLK_WB` | write back the scalar cache |
| 7 | `GLK_INV` | invalidate the scalar (constant) cache |
| 8 | `GLV_INV` | invalidate the vector L0 |
| 9 | `GL1_INV` | invalidate the per-array GL1 |
| 10 | `GL2_US` | GL2 unsequenced |
| 12:11 | `GL2_RANGE` | 0 all, 1 volatile lines only, 2 range, 3 first and last |
| 13 | `GL2_DISCARD` | discard dirty GL2 lines |
| 14 | `GL2_INV` | invalidate GL2 lines that reflect memory |
| 15 | `GL2_WB` | write back dirty GL2 lines (with `GL2_INV`: write back and invalidate) |
| 17:16 | `SEQ` | 0 parallel, 1 forward (L0 then L1 then L2), 2 reverse |
| 18 | `RANGE_IS_PA` | range addresses are physical |

`RELEASE_MEM` (`0x49`) carries the same operations in its first dword at different positions: `GLM_WB` 12, `GLM_INV` 13,
`GLV_INV` 14, `GL1_INV` 15, `GL2_US` 16, `GL2_RANGE` 18:17, `GL2_DISCARD` 19, `GL2_INV` 20, `GL2_WB` 21, `SEQ` 23:22 (there is no
instruction- or scalar-cache operation in `RELEASE_MEM`), together with `EVENT_TYPE` [5:0] and `EVENT_INDEX` [11:8].

`ACQUIRE_MEM` (`0x58`) on GFX10 has 7 payload dwords: engine select (graphics ring only: 0 = micro engine, 1 = pre-fetch parser; 0
on compute), size `0xFFFFFFFF`, size high `0xFF`, base 0, base high 0, poll interval `0x0A`, GCR control word. It flushes and
invalidates without waiting for idle.

A barrier on GFX10 is built as follows:

1. Collect the cache operations: instruction cache → `GLI_INV` = 1; scalar reads → `GLK_INV`; vector reads → `GLV_INV`; either of
   those also → `GL1_INV`; full L2 invalidate → `GL2_INV | GL2_WB`; L2 write-back only → `GL2_WB`; any L2 operation, or an L2
   metadata invalidate → also `GLM_INV | GLM_WB`.
2. If colour or depth data must be flushed (or a bottom-of-pipe wait is wanted), pick the end-of-pipe event: both CB and DB →
   `CACHE_FLUSH_AND_INV_TS_EVENT` (20); CB only → first an `EVENT_WRITE` `FLUSH_AND_INV_CB_META` (46), then
   `FLUSH_AND_INV_CB_DATA_TS` (45); DB only → first `FLUSH_AND_INV_DB_META` (44), then `FLUSH_AND_INV_DB_DATA_TS` (43); otherwise
   `BOTTOM_OF_PIPE_TS` (40). Set `SEQ` = forward. Move every GCR operation except `GLI_INV`/`GLK_INV` into the `RELEASE_MEM` of
   that event (event index 5, `DATA_SEL` 1 = 32-bit value, `INT_SEL` 3 = send after write confirm, `DST_SEL` 0 = memory) that writes
   an incremented counter to a memory slot, and follow it with `WAIT_REG_MEM` (memory space, function "equal", mask `0xFFFFFFFF`)
   on that slot. The event also waits for all shader stages.
3. Without a CB/DB flush, wait for shaders with `EVENT_WRITE`: `VS_PARTIAL_FLUSH` (15) for geometry work (on GFX10
   `PS_PARTIAL_FLUSH` does not wait for primitive-shader waves that sent a zero-size allocation request, so use the VS flush whenever
   geometry must finish), `PS_PARTIAL_FLUSH` (16) for pixel work, `CS_PARTIAL_FLUSH` (7) for compute.
4. If any GCR bits remain (other than the range and sequence modifiers), emit `ACQUIRE_MEM` with them; choose the pre-fetch parser
   engine when the parser must also wait (index or indirect arguments written by the GPU). Otherwise, when only the parser must
   wait, emit `PFP_SYNC_ME`.

### 11.11 User-readable status registers

The kernel lets user mode read these registers by MMIO for hang diagnosis and configuration: `GRBM_STATUS`, `GRBM_STATUS2`,
`GRBM_STATUS_SE0..3`, `SDMA0_STATUS_REG`, `SDMA1_STATUS_REG`, `CP_STAT`, `CP_STALLED_STAT1..3`, `CP_CPF_BUSY_STAT`,
`CP_CPF_STALLED_STAT1`, `CP_CPF_STATUS`, `CP_CPC_BUSY_STAT`, `CP_CPC_STALLED_STAT1`, `CP_CPC_STATUS`, `GB_ADDR_CONFIG`.

## 12. Display

Navi 10, 12 and 14 use the DCN 2.0 display block (up to 6 pipes on Navi 10/12, 5 on Navi 14 (unverified counts)), with display stream
compression; all programming is in [DisplayCore.md](DisplayCore.md). Device-specific points:

- The DCN register segment bases are in section 5.1.
- Navi 12 has an optional display micro-controller image (`navi12_dmcu.bin`).
- Cyan Skillfish uses DCN 2.0.3 (the "DCN 2.01" variant in the display code).
- Display interrupts arrive through the IH ring with client id DCE (`0x04`).
- Display surfaces must use a displayable swizzle mode (linear, or the S/D/R 64 KiB XOR modes exposed as modifiers; section 11.7).

## 13. Video and other engines

VCN 2.0 (one instance, with dynamic power gating "DPG" on the discrete chips) and JPEG 2.0 are described in
[VideoCodecs.md](VideoCodecs.md). Capability limits for Navi1x:

| Codec | Decode limit | Encode limit |
|---|---|---|
| MPEG-2 | 1920×1088, level 3 | - |
| MPEG-4 | 1920×1088, level 5 | - |
| VC-1 | 1920×1088, level 4 | - |
| H.264 | 4096×4096, level 5.2 | 4096×4096 |
| HEVC | 8192×4352, level 6.2 (code 186) | 4096×4096 |
| VP9 | 8192×4352 | - |
| JPEG | 8192×8192 | - |

Under SR-IOV Navi 12 exposes the same list. VCN doorbells are 64-bit doorbells `0x188`-`0x18B`; the NBIO range register for them is
`BIF_MMSCH0_DOORBELL_RANGE` with `OFFSET` = slot index and `SIZE` = 8. Cyan Skillfish contains a VCN block (version 2.0.3) that the
reference driver does not enable.

## 14. Interrupts

### 14.1 IH ring

All interrupt sources write 32-byte vectors into one ring in memory (ring 0; rings 1 and 2 exist in the register map but are not
used on Navi1x). The reference ring size is 256 KiB. The ring lives in GPU-visible memory: addressed by bus address when the chip is
discrete and firmware is loaded directly, and by GPU virtual address (GART) on an APU or when the PSP loads firmware.

Vector layout (8 dwords, little-endian):

| Dword | Bits | Field |
|---|---|---|
| 0 | 7:0 | client id |
| 0 | 15:8 | source id |
| 0 | 23:16 | ring id |
| 0 | 27:24 | VMID |
| 0 | 31 | VMID source (1 = MMHUB, 0 = GFXHUB) |
| 1 | 31:0 | timestamp low |
| 2 | 15:0 | timestamp high |
| 2 | 31 | timestamp source |
| 3 | 15:0 | PASID |
| 3 | 23:16 | node id |
| 4-7 | | source data 0-3 |

Client ids: IH `0x00`, ATHUB `0x02`, BIF `0x03`, DCE `0x04`, PCIE0 `0x06`, RLC `0x07`, SDMA0 `0x08`, SDMA1 `0x09`, SE0SH-SE3SH
`0x0A`-`0x0D`, THM `0x0F`, VCN `0x10`, VMC `0x12`, GRBM_CP `0x14`, ATS `0x15`, ROM_SMUIO `0x16`, DF `0x17`, PWR `0x19`, UTCL2 `0x1B`,
EA `0x1C`, UTCL2LOG `0x1D`, MP0 `0x1E`, MP1 `0x1F`.

### 14.2 IH bring-up

1. Disable: clear `RB_ENABLE` and `ENABLE_INTR` in `IH_RB_CNTL`; write `IH_RB_RPTR` = 0 and `IH_RB_WPTR` = 0.
2. NBIO interrupt control: `INTERRUPT_CNTL2` (MMIO `0x03848`) = dummy page bus address >> 8; in `INTERRUPT_CNTL` (MMIO `0x03844`)
   clear `IH_DUMMY_RD_OVERRIDE` and `IH_REQ_NONSNOOP_EN`.
3. `IH_RB_BASE` (MMIO `0x04484`) = ring address >> 8; `IH_RB_BASE_HI` = (ring address >> 40) & `0xFF`.
4. `IH_RB_CNTL` (MMIO `0x04480`): `MC_SPACE` [30:28] = 4 for a GPU virtual address or 1 for a bus address;
   `WPTR_OVERFLOW_CLEAR` = 1; `WPTR_OVERFLOW_ENABLE` = 1; `RB_SIZE` [5:1] = log2(ring bytes / 4); `WPTR_WRITEBACK_ENABLE` = 1;
   `MC_SNOOP` = 1; `MC_RO` = 0; `MC_VMID` = 0; `RPTR_REARM` = 1 when MSI is in use, else 0. With a bus address and direct firmware
   loading also set `IH_CHICKEN.MC_SPACE_GPA_ENABLE` (MMIO `0x048B0`); with PSP loading the PSP boot loader programs that bit, and the
   reference driver therefore uses a GPU virtual address for the ring whenever the PSP loads firmware or the chip is an APU. On a
   virtual function whose host protects the IH registers, every `IH_RB_CNTL` write in this section must instead go through the PSP's
   register-programming command ([FirmwarePspSmu.md](FirmwarePspSmu.md)); bare metal writes the register directly.
5. `IH_RB_WPTR_ADDR_LO` = write-pointer writeback slot address low; `IH_RB_WPTR_ADDR_HI` = high & `0xFFFF`.
6. `IH_RB_WPTR` = 0; `IH_RB_RPTR` = 0.
7. `IH_DOORBELL_RPTR` (MMIO `0x0449C`): `OFFSET` [25:0] = slot index (`0x178 × 2`), `ENABLE` [28] = 1.
8. NBIO `BIF_IH_DOORBELL_RANGE` (MMIO `0x03BC8`): `OFFSET` = slot index, `SIZE` = 2 (0 to disable).
9. Make the device a PCI bus master.
10. Enable: read `IH_RB_CNTL`, set `RB_ENABLE` = 1 and `RB_GPU_TS_ENABLE` = 1; write it with `WPTR_OVERFLOW_CLEAR` = 0, then with
    `WPTR_OVERFLOW_CLEAR` = 1 (the 0-to-1 edge clears a stale overflow), then a final write with `WPTR_OVERFLOW_CLEAR` = 0 and
    `ENABLE_INTR` = 1 (same PSP rule as step 4). Disabling writes `RB_ENABLE` = 0 and `ENABLE_INTR` = 0 (keeping `RB_GPU_TS_ENABLE` =
    1) and then zeroes `IH_RB_RPTR` and `IH_RB_WPTR`.

IH clock gating: in `IH_CLK_CTRL` the five soft-override bits (`DBUS_MUX_CLK`, `OSSSYS_SHARE_CLK`, `LIMIT_SMN_CLK`, `DYN_CLK`,
`REG_CLK`) are cleared to allow gating and set to force the clocks on.

### 14.3 Servicing

1. Read the write pointer from the writeback slot (little-endian dword). If its `RB_OVERFLOW` bit (bit 0) is set, re-read
   `IH_RB_WPTR` from the register; if the bit is still set, clear it in the value, move the read pointer to `(wptr + 32) & mask`
   (dropping the oldest entries), and pulse `IH_RB_CNTL.WPTR_OVERFLOW_CLEAR`: write it as 1, then as 0.
2. While read pointer != write pointer: decode the 8 dwords at the read pointer, dispatch by (client id, source id), advance by 32
   bytes modulo the ring size.
3. Write the read pointer (bytes) to the IH doorbell (32-bit doorbell at slot `0x178 × 2`), or to `IH_RB_RPTR` if doorbells are off.
   Also store it in the ring's read-pointer writeback slot. On a virtual function with doorbells, guard against a lost doorbell
   write: up to 10 times, read `IH_RB_RPTR`; if it is below the ring size and differs from the value just written, write the doorbell
   again (stop at the first read that matches).
4. Re-read the write pointer and repeat if more entries arrived.

### 14.4 Sources

Graphics core (client GRBM_CP `0x14`):

| Source id | Meaning | Enable |
|---|---|---|
| 181 | End of pipe (fence reached) | `TIME_STAMP_INT_ENABLE` in the ring's interrupt control register |
| 183 | Bad opcode in the command stream | `OPCODE_ERROR_INT_ENABLE` |
| 184 | Privileged register access from an unprivileged stream | `PRIV_REG_INT_ENABLE` |
| 185 | Privileged instruction | `PRIV_INSTR_INT_ENABLE` |
| 177 | Generic interrupt | `GENERIC0/1_INT_ENABLE` |
| 178 | Generic 2: raised by the KIQ fence write to `CPC_INT_STATUS` | `GENERIC2_INT_ENABLE` |
| 197 | ECC error | `CP_ECC_ERROR_INT_ENABLE` |
| 201 | Fatal uncorrectable error | |

The ring id of the vector identifies the queue: bits 1:0 pipe, bits 3:2 micro engine (0 = graphics, 1 and 2 = compute), bits 6:4
queue. The interrupt control register is `CP_INT_CNTL_RING0` (MMIO `0x0C1A8`) for graphics pipe 0 (`CP_INT_CNTL_RING1` for pipe 1),
`CP_ME1_PIPEn_INT_CNTL` (MMIO `0x0C214` + 4n) for compute pipe n of ME 1, and for the KIQ's generic-2 interrupt both the pipe's
register and `CPC_INT_CNTL` (MMIO `0x0C2D0`). The idle-state interrupts used by clock gating are `CNTX_BUSY_INT_ENABLE`,
`CNTX_EMPTY_INT_ENABLE`, `CMP_BUSY_INT_ENABLE` and `GFX_IDLE_INT_ENABLE` in `CP_INT_CNTL_RING0`.

SDMA (clients `0x08`, `0x09`): source 224 is the trap from a `TRAP` packet (fence); enable with `SDMA0_CNTL.TRAP_ENABLE`. The
ring id selects the queue (0 = the kernel "gfx" queue). Illegal-instruction and other SDMA error sources exist but only log.

Memory faults: client VMC (`0x12`) and UTCL2 (`0x1B`), source 0 (section 9.6). Thermal: client THM (`0x0F`). Display: client DCE
(`0x04`). VCN: client `0x10`. SMU-to-driver messages: client MP1 (`0x1F`).

## 15. Power, clocks, thermal and reset

### 15.1 Reset

- **Detection:** on a discrete chip, a non-zero `MP0_SMN_C2PMSG_81` (MMIO `0x58244`) before the driver has done anything means the
  PSP is already up from an earlier owner and the chip must be reset before initialisation.
- **Method:** BACO reset (bus active, chip off: the SMU power-cycles the chip while the PCIe link stays up) when the SMU supports
  it, otherwise SMU "mode 1" reset (full chip reset through MP1). A PCI configuration-space reset is the last resort. The SMU
  messages are in [FirmwarePspSmu.md](FirmwarePspSmu.md).
- **Sequence for mode 1:** disable bus mastering, save PCI configuration, send the reset message, restore configuration, then poll
  `RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE` until it no longer reads `0xFFFFFFFF` (1 µs steps, limit 100 ms).
- **BACO:** if RAS is active, disable the doorbell interrupt first (it can hang the bus interface during the reset); enter BACO,
  leave BACO, re-enable.
- After any reset: re-post, reload firmware and redo the whole of section 7.
- **Per-engine soft resets** are in sections 10.7 (graphics, compute queues) and 10.8 (SDMA).

### 15.2 GPU clock counter

A free-running 64-bit counter of the graphics clock is in SMUIO: `GOLDEN_TSC_COUNT_UPPER` (24 valid bits; MMIO `0x5AC08`) and
`GOLDEN_TSC_COUNT_LOWER` (MMIO `0x5AC0C`). Read upper, lower, upper again; if the two upper reads differ, read lower again and use
the second upper value. On Cyan Skillfish the same registers are at SMUIO segment 1 offsets `0x0105` and `0x0106`.

### 15.3 Clock- and power-gating features per chip

| Feature | Navi 10 | Navi 14 | Navi 12 | Cyan Skillfish |
|---|---|---|---|---|
| Graphics medium-grain clock gating (MGCG) | yes | yes | yes | no |
| Graphics medium-grain light sleep (MGLS) | no | no | yes | no |
| Graphics coarse-grain clock gating (CGCG) | yes | yes | yes | no |
| CP light sleep, RLC light sleep | no | no | yes | no |
| IH clock gating | yes | yes | yes | no |
| HDP MGCG and light sleep | yes | yes | yes | no |
| SDMA MGCG and light sleep | yes | yes | yes | no |
| MC (MMHUB) MGCG and light sleep | yes | yes | yes | no |
| ATHUB MGCG and light sleep | yes | yes | yes | no |
| VCN MGCG, JPEG MGCG | yes | yes | yes | no |
| BIF MGCG and light sleep | yes | yes | no | no |
| Power gating: VCN, VCN dynamic, JPEG | yes | yes | yes | no |
| Power gating: ATHUB | yes | no | yes | no |
| Graphics power-off (GFXOFF, through the SMU) | PCI revisions `0xC2`/`0xC3` only | yes | yes | no |

### 15.4 Graphics clock gating sequences

All of these run inside RLC safe mode (section 6.5). Enabling order: fine-grain, medium-grain, 3D coarse-grain, coarse-grain, then
the workaround below; disabling runs the reverse order.

**Medium-grain enable** (only when MGCG is supported):

1. `GRBM_GFX_INDEX` = `0xE0000000`; write `0xFF000000` to `CGTT_WD_CLK_CTRL`, `CGTT_VGT_CLK_CTRL` and `CGTT_IA_CLK_CTRL` (keeps
   gating off in those blocks).
2. In `RLC_CGTT_MGCG_OVERRIDE` (MMIO `0x3B120`) clear `GRBM_CGTT_SCLK_OVERRIDE`, `RLC_CGTT_SCLK_OVERRIDE`, `GFXIP_MGCG_OVERRIDE`,
   `GFXIP_MGLS_OVERRIDE`, `GFXIP_FGCG_OVERRIDE` and `ENABLE_CGTS_LEGACY` (write only if changed).
3. Only if MGLS is supported: set `RLC_MEM_SLP_CNTL.RLC_MEM_LS_EN` when RLC light sleep is supported, and
   `CP_MEM_SLP_CNTL.CP_MEM_LS_EN` when CP light sleep is supported (both only on Navi 12 per section 15.3).

**Medium-grain disable:** set all six override bits of step 2 again (including `GFXIP_FGCG_OVERRIDE` and `ENABLE_CGTS_LEGACY`), then
clear `CP_MEM_SLP_CNTL.CP_MEM_LS_EN` and `RLC_MEM_SLP_CNTL.RLC_MEM_LS_EN` if they are set.

**Coarse-grain enable:**

1. In `RLC_CGTT_MGCG_OVERRIDE` clear `GFXIP_CGCG_OVERRIDE` (and `GFXIP_CGLS_OVERRIDE` with light sleep).
2. `RLC_CGCG_CGLS_CTRL` (MMIO `0x3B124`) = `CGCG_GFX_IDLE_THRESHOLD` `0x36` << 8 `| CGCG_EN`; with light sleep also
   `CGLS_REP_COMPANSAT_DELAY` `0xF` << 2 `| CGLS_EN`.
3. `CP_RB_WPTR_POLL_CNTL`: `POLL_FREQUENCY` = `0x100`, `IDLE_POLL_COUNT` = `0x90`.
4. Enable the idle interrupts (section 14.4): `CNTX_BUSY`, `CNTX_EMPTY`, `CMP_BUSY`, `GFX_IDLE`.

**Coarse-grain disable:** clear `CGCG_EN` and `CGLS_EN` in `RLC_CGCG_CGLS_CTRL`.

**3D coarse-grain:** the same with `RLC_CGCG_CGLS_CTRL_3D` and the override bit `GFXIP_GFX3D_CG_OVERRIDE`; thresholds `0x36`
(idle) and `0xF` (delay) in the reference.

**Fine-grain:** `RLC_CGTT_MGCG_OVERRIDE.GFXIP_FGCG_OVERRIDE` cleared to enable; `RLC_CLK_CNTL.RLC_SRAM_CLK_GATER_OVERRIDE` likewise.
None of the Navi1x chips advertises fine-grain gating.

**Medium-grain workaround (Navi 10, 12, 14), applied after enabling:** read-modify-write each register (no instance select is
done; the registers are addressed directly):

- set `TCPI_LS_OVERRIDE` in `CGTS_SAs_WGPw_CUc_TCP_CTRL_REG` for shader arrays s = 0, 1, WGP positions w = 00, 01, 02, 10, 11, 12 and
  compute units c = 0, 1 (24 registers). On Navi 12 the WGP12 position is left out (20 registers: positions 00, 01, 02, 10, 11);
- set `SM_MODE` = 2 (clear the field, then OR in 2) in `CGTS_SA0_QUAD0_SM_CTRL_REG`, `CGTS_SA0_QUAD1_SM_CTRL_REG`,
  `CGTS_SA1_QUAD0_SM_CTRL_REG` and `CGTS_SA1_QUAD1_SM_CTRL_REG`; no other bit of those registers is changed.

Register offsets are in [Navi1x.KernelRegisters.md](Navi1x.KernelRegisters.md).

The whole graphics clock-gating update (enable or disable) is wrapped in RLC safe mode, and at its end the four idle interrupts of
`CP_INT_CNTL_RING0` (`CNTX_BUSY`, `CNTX_EMPTY`, `CMP_BUSY`, `GFX_IDLE`) are set on enable and cleared on disable.

**Graphics power-off:** on GC 10.1 the driver only tells the SMU to allow or disallow GFXOFF and, when allowed, leaves the RLC-SMU
handshake enabled (bit 23 of `RLC_PG_CNTL` clear) and sets `RLC_PG_CNTL.GFX_POWER_GATING_ENABLE`. While GFXOFF may be active, any
MMIO access to the graphics core must be bracketed by a "disallow GFXOFF" / "allow GFXOFF" pair of SMU requests.
`RLC_PERFMON_CLK_CNTL.PERFMON_CLOCK_STATE` = 1 keeps performance-counter clocks running while counters are sampled.

**SDMA:** to gate, clear `SOFT_OVERRIDE0..7` in `SDMA0_CLK_CTRL` of each instance; to un-gate set them. Light sleep (SDMA 5.0.0,
5.0.2, 5.0.5): `SDMA0_POWER_CNTL.MEM_POWER_OVERRIDE` = 1 to enable.

**ATHUB:** `ATHUB_MISC_CNTL.CG_ENABLE` for clock gating and `ATHUB_MISC_CNTL.CG_MEM_LS_ENABLE` for light sleep (ATHUB 2.0.0 and
2.0.2; unverified for the Navi 12 revision).

### 15.5 NBIO: PCIe link, ASPM, bus-interface gating

SMN addresses (use section 6.2):

| Register | SMN address |
|---|---|
| `PCIE_CONFIG_CNTL` | `0x11180044` |
| `CPM_CONTROL` | `0x11180460` |
| `PCIE_CNTL2` | `0x11180070` |
| `PCIE_LC_CNTL` | `0x11140280` |
| `PCIE_LC_LINK_WIDTH_CNTL` | `0x11140288` |
| `PSWUSP0_PCIE_LC_CNTL2` | `0x111402C4` |
| `PCIE_LC_CNTL3` | `0x111402D4` |
| `PCIE_LC_CNTL6` | `0x111402EC` |
| `PCIE_LC_CNTL7` | `0x111402F0` |
| `BIF_CFG_DEV0_EPF0_DEVICE_CNTL2` | `0x1014008C` |
| `BIF_CFG_DEV0_EPF0_PCIE_LTR_CAP` | `0x10140324` |
| `RCC_EP_DEV0_0_EP_PCIE_TX_LTR_CNTL` | `0x10123538` |
| `NBIF_MGCG_CTRL_LCLK` | `0x1013A21C` |

- **Link workarounds.** Navi 10, 12, 14: read SMN `PCIE_LC_LINK_WIDTH_CNTL` (`0x11140288`); if `LC_LINK_WIDTH_RD` (bits 6:4)
  is 3 (x4 link), set `LC_SPC_MODE_8GT` (bits 5:4) of SMN `PCIE_LC_CNTL6` (`0x111402EC`) to 2 (four symbols per clock), keeping
  the other bits. Navi 10 only: set `LC_L1_RECONFIG_EN` (bit 17, `0x00020000`) in the same SMN `PCIE_LC_LINK_WIDTH_CNTL`
  (`0x11140288`) by read-modify-write.
- **Bus-interface MGCG:** in `CPM_CONTROL` set (enable) or clear `LCLK_DYN_GATE_ENABLE`, `TXCLK_DYN_GATE_ENABLE`,
  `TXCLK_LCNT_GATE_ENABLE`, `TXCLK_REGS_GATE_ENABLE`, `TXCLK_PRBS_GATE_ENABLE`, `REFCLK_REGS_GATE_ENABLE`.
- **Bus-interface light sleep:** in `PCIE_CNTL2` set or clear `SLV_MEM_LS_EN`, `MST_MEM_LS_EN`, `REPLAY_MEM_LS_EN`.
- **ASPM enable/disable** (`PCIE_LC_CNTL`: `LC_L0S_INACTIVITY` [11:8], `LC_L1_INACTIVITY` [15:12], `LC_PMI_TO_L1_DIS` [16]):
  enable = clear both inactivity fields, set `LC_L0S_INACTIVITY` = 0 (L0s stays off), `LC_L1_INACTIVITY` = `0xA` (about 4 ms; `0xE`,
  about 400 ms, when the device is removable, for example behind Thunderbolt), clear `LC_PMI_TO_L1_DIS`; disable = clear both
  inactivity fields and set `LC_PMI_TO_L1_DIS`. Write only on change.
- **ASPM programming** (once, at init, when ASPM is wanted), each step a read-modify-write that writes only on change, in this
  order:
  1. `PCIE_LC_CNTL`: clear `LC_L1_INACTIVITY` and `LC_L0S_INACTIVITY`, set `LC_PMI_TO_L1_DIS` (ASPM off while programming).
  2. `PCIE_LC_CNTL7`: set `LC_NBIF_ASPM_INPUT_EN`.
  3. `NBIF_MGCG_CTRL_LCLK`: set `NBIF_MGCG_REG_DIS_LCLK` (it is left set; the sequence does not clear it again).
  4. `PCIE_LC_CNTL3`: set `LC_DSC_DONT_ENTER_L23_AFTER_PME_ACK`.
  5. NBIO MMIO `RCC_BIF_STRAP3`: clear `STRAP_VLINK_ASPM_IDLE_TIMER` and `STRAP_VLINK_PM_L1_ENTRY_TIMER`.
  6. NBIO MMIO `RCC_BIF_STRAP5`: clear `STRAP_VLINK_LDN_ENTRY_TIMER`.
  7. `BIF_CFG_DEV0_EPF0_DEVICE_CNTL2`: clear `LTR_EN`.
  8. `BIF_CFG_DEV0_EPF0_PCIE_LTR_CAP` = `0x10011001` (plain write).
  9. `PSWUSP0_PCIE_LC_CNTL2`: set `LC_ALLOW_PDWN_IN_L1` and `LC_ALLOW_PDWN_IN_L23`, clear `LC_RCV_L0_TO_RCV_L0S_DIS`.
  10. `PCIE_LC_CNTL6`: set `LC_L1_POWERDOWN` and `LC_RX_L0S_STANDBY_EN`.
  11. Only if LTR is enabled on the whole PCIe path to the root: write `RCC_EP_DEV0_0_EP_PCIE_TX_LTR_CNTL` = `0x75EB`; clear
      `STRAP_LTR_IN_ASPML1_DIS` in `RCC_BIF_STRAP2`; clear `LTR_PRIV_MSG_DIS_IN_PM_NON_D0` in `RCC_EP_DEV0_0_EP_PCIE_TX_LTR_CNTL`; set
      `LTR_EN` in `BIF_CFG_DEV0_EPF0_DEVICE_CNTL2`.
  12. `RCC_BIF_STRAP3`: OR in `STRAP_VLINK_ASPM_IDLE_TIMER` = `0x5DE0` and `STRAP_VLINK_PM_L1_ENTRY_TIMER` = `0x0010`.
  13. `RCC_BIF_STRAP5`: OR in `STRAP_VLINK_LDN_ENTRY_TIMER` = `0x0010`.
  14. `PCIE_LC_CNTL`: OR in `LC_L0S_INACTIVITY` = 0 and `LC_L1_INACTIVITY` = `0xA` (`0xE` if removable), clear `LC_PMI_TO_L1_DIS`.
  15. `PCIE_LC_CNTL3`: clear `LC_DSC_DONT_ENTER_L23_AFTER_PME_ACK`.
- **Frame-buffer access enable:** `BIF_FB_EN` (MMIO `0x0387C`) = `FB_READ_EN | FB_WRITE_EN` to allow CPU access through BAR 0, 0 to
  block it.

### 15.6 SMU and thermal

Power management on the discrete chips is done entirely by SMU 11 firmware through the message interface in
[FirmwarePspSmu.md](FirmwarePspSmu.md): power-play table upload, feature enable masks, frequency and voltage limits, fan control,
temperature readout, GFXOFF and BACO. Cyan Skillfish uses a reduced SMU 11.0.8 interface (clock and voltage query and set only).
The Navi1x-specific message numbers, feature-bit assignments, table layouts (power-play table, SMC driver interface tables, metrics
tables) and temperature limits were not transcribed for this document (see Open gaps). Thermal interrupts come from client THM.

## 16. Quirks and workarounds

Kernel side:

| Condition | Workaround |
|---|---|
| Navi 10, PCI revision other than `0xC2`/`0xC3` | Do not enable GFXOFF |
| Navi 14, except device `0x7340` with PCI revision != `0x00` | Use the "wks" CP firmware images |
| GC before 10.3, GFXHUB | Read the invalidate request register back once after writing it (section 9.5) |
| GC before 10.3, GFXHUB | Read the fault status register twice; the first value is stale (section 9.6) |
| GFXHUB with SDMA | Flush GFXHUB VMID 0 from the SDMA buffer-move ring (an empty job with a VM flush) once that ring runs; one SDMA engine for kernel copies (section 9.5) |
| Navi 10, 12, 14 | Texture-cache harvest fix-up (section 7.7) |
| Navi 10, 12, 14 | Medium-grain clock-gating workaround registers (section 15.4) |
| Navi 10, 12, 14 | `LC_SPC_MODE_8GT` link workaround; Navi 10 also L1 reconfiguration enable (section 15.5) |
| Navi 12 | `CP_ME_CNTL`, clear-state buffer pointer and several golden registers are written through the RLC-guarded path (required under SR-IOV) |
| Cyan Skillfish | `GB_ADDR_CONFIG` is not read from the chip: use `0x00100044`; HiZ tile FIFO size `0x30`; no clock or power gating; no discovery table on the non-"2" variant |
| Discrete chip found with `MP0_SMN_C2PMSG_81` != 0 at start | Reset before initialising |
| RAS active during BACO reset | Disable the doorbell interrupt around the reset |
| CP firmware older than ME `0x46` / PFP `0x68` / MEC `0x5B` (feature 27) | Do not use the combined write-then-wait packet |

User-mode (render state) side, all GFX10:

| Hardware bug | Workaround |
|---|---|
| NGG draw in which every primitive is culled hangs | When the surviving primitive count is 0, request 1 vertex and 1 primitive and have lane 0 export one null primitive and a position of all NaN (all bits set) |
| NGG hang with certain vertex group sizes | `GE_CNTL.VERT_GRP_SIZE` = ES vertices per subgroup - 5 (section 11.3) |
| NGG late allocation hangs on Navi 14 | No late allocation for NGG on Navi 14 |
| Late allocation above 64 waves hangs with NGG | Cap `SPI_SHADER_LATE_ALLOC_GS` at 64 |
| Late allocation deadlock | Remove compute units 2 and 3 from `CU_EN` when late allocation is on |
| Switching from NGG to the legacy pipeline | Emit a `VGT_FLUSH` event when the pipeline changes from NGG to legacy |
| Primitive restart synchronisation | Emit an `SQ_NON_EVENT` event after draws that change primitive-restart state between draws |
| Zero-size index buffer | Never bind an index buffer of size 0; bind a dummy buffer instead |
| HTILE with stencil and mipmaps | Do not use HTILE for mipmapped depth-stencil surfaces that have stencil |
| 4-sample depth-stencil with two Z planes iterating 256 | Set `DB_Z_INFO.DECOMPRESS_ON_N_ZPLANES` to 2 for 4-sample depth-stencil surfaces |
| Performance counters | Never stop the SQ performance counters once started |
| Navi 10, Cyan Skillfish | SDMA cannot copy DCC/HTILE-compressed surfaces; decompress first or copy with a shader |
| 32-bit predication | Needs ME feature version 32 or higher |

## 17. Kernel-to-user interface

The ioctl interface (context, buffer, virtual-address, command-submission and information queries) is common to all amdgpu-era
chips and is in [AmdgpuCore.md](AmdgpuCore.md). What a Navi1x kernel driver must report for user-mode drivers to work:

- Family "NV" (`0x8F`) and the external revision of section 1.2; the PCI device and revision ids.
- Graphics IP version 10.1 (user mode treats Navi 10/12/14 and Cyan Skillfish as 10.1 regardless).
- Firmware versions and feature versions of ME, PFP, CE, MEC, RLC, SDMA, VCN, SMC.
- `GB_ADDR_CONFIG`, the active render-backend bitmap, number of shader engines and arrays, compute units per array and the
  per-array compute-unit bitmaps (after harvest), the number of hardware contexts (8).
- Virtual address range (48-bit with the hole), page size 4 KiB, alignment requirements; video-memory and GART sizes.
- Ring capabilities: one graphics ring, the compute rings, two SDMA rings, VCN decode/encode and JPEG rings, each with its
  indirect-buffer alignment (graphics/compute: 32 bytes start alignment and 8-dword size alignment in the reference; SDMA: 8 dwords).
- The readable status registers of section 11.11.
- The remapped HDP flush page (MMIO offset `0x7F000`) when user-mode queues are offered.
- Video capabilities of section 13.

Command streams from user mode are validated only by the hardware: the buffer runs unprivileged in the process's VMID, and
privileged registers or packets raise interrupts 183-185 (section 14.4). The kernel prepends, per submission: an optional
conditional-execution header for preemption, the page-table bind and TLB flush when the VMID or page table changed, the context
control packet, the context-save metadata writes, and it appends the fence.

## 18. Implementation checklist

1. Match the PCI ids of section 1.1; map BAR 5, BAR 2, BAR 0.
2. Read the discovery table (or use the fixed Cyan Skillfish values); compute segment bases; read the revision strap.
3. Check `MP0_SMN_C2PMSG_81`; reset if needed (section 15.1). Post through the video BIOS if required.
4. NBIO init (section 7.2): link workarounds, `PCIE_CONFIG_CNTL`, HDP remap, doorbell aperture.
5. Read video-memory size and location; build the GART table; program GFXHUB and MMHUB (section 9.3); flush VMID 0.
6. Allocate and program the IH ring; install the interrupt handler; enable (section 14.2).
7. Load firmware through the PSP (or directly on Cyan Skillfish); bring up the SMU.
8. Graphics core: golden registers, GPA-mode off, GRBM CAM, constants, RLC wait/start, texture-cache harvest, KIQ, clear state, map
   queues, ring tests (sections 7.3-7.8, 10).
9. SDMA: golden registers, per-instance start, ring tests (section 10.8).
10. Display, VCN, JPEG per their documents.
11. Enable interrupts for faults, privileged access, end-of-pipe and SDMA trap.
12. Enable clock gating and power gating per the feature table (sections 15.3-15.5) and tell the SMU whether GFXOFF is allowed.
13. Implement submission: per-process VMID and page tables, TLB flush on bind, indirect-buffer packets, fences, HDP flush.
14. Implement recovery: queue reset, engine soft reset, full reset.
15. User-mode driver: preamble (section 11.6), shader registers (11.2), NGG (11.1, 11.3-11.5), targets and descriptors (11.7, 11.8),
    all workarounds of section 16.

## 19. Open gaps

Not covered, or covered only by reference to another document:

- **SMU 11 for Navi1x** (`navi10_ppt.c`, `cyan_skillfish_ppt.c`): message numbers, feature bits, power-play and metrics table
  layouts, fan and thermal limits, BACO sequencing. Only the fact that these go through the common SMU interface is stated.
- **RLC backdoor autoload** (assembling the table of contents and triggering the RLC to load all graphics firmware without the PSP)
  is not described; the RLC save/restore list contents shipped in the RLC firmware are not described either.
- **VCN 2.0, JPEG 2.0 and DCN 2.0** programming is left entirely to [VideoCodecs.md](VideoCodecs.md) and
  [DisplayCore.md](DisplayCore.md); no device-specific register values from `vcn_v2_0.c`, `jpeg_v2_0.c` or the DCN 2.0 resource
  files were extracted here.
- **SR-IOV** on Navi 12 (`mxgpu_nv.c`): the host-guest mailbox, the RLC-guarded register write protocol (scratch registers, spare
  interrupt) and the virtual-function init differences are only mentioned.
- **User-mode queues / KFD**: compute wave save-restore (CWSR) area sizes, trap handler set-up and the debug-trap registers are not
  covered.
- **Surface addressing**: the address-library equations for each swizzle mode, pipe/XOR bank computation, DCC, CMASK, FMASK and HTILE
  layout and the modifier encoding were not transcribed (Mesa `ac_surface.c`, `addrlib/src/gfx10/`).
- **Streamout, queries, performance counters, binning (PBB) state and the per-draw state registers** (viewport, scissor, blend,
  depth-stencil control, rasteriser) are listed in [Navi1x.Registers.md](Navi1x.Registers.md) but their programming rules are not
  written out. Draw, dispatch and barrier packets are in sections 11.9 and 11.10.
- **Cleaner shader** binary and its use between processes; **RAS/ECC** handling; **SPM/performance-monitor** use beyond the golden
  sample delays.
- **MMHUB 2.0 power gating** (`mmhub_v2_0.c` power-gating update and its DAGB/ATC registers) and HDP clock/memory power sequences are
  summarised, not given step by step.
- **Graphics rings beyond one**, pipe/queue priorities and the high-priority compute queue set-up are not detailed.

Marked "(unverified)" in the text:

- Minor IP revisions shown as "x" in section 1.3, and the MP/NBIO revisions of Navi 12 and Navi 14 (not read from a discovery dump).
- The numeric scan-converter and packer counts per shader array for each chip, used in the tile-steering value (section 7.5): the
  formula and its inputs (discovery GC info or the gpu_info firmware) are confirmed, but no per-chip discovery table was read.
- Display pipe counts per chip (section 12).
- ATHUB clock-gating register applicability on Navi 12's ATHUB revision (section 15.4).
- Which of `CONTEXT_CONTROL` load bits 1 and 16 is per-context state and which is graphics SH state (section 10.4).
- The bit positions of the "draw index enable" and "count indirect enable" flags in the multi-draw indirect packets (section 11.9):
  the reference uses generated definitions that are not in the source tree.
- That SDMA enables no interrupt source other than the trap (224, confirmed in the source-id header) was not checked against every
  SDMA error source.
- No statement in this document was tested on hardware; everything is derived from the reference sources named in section 2.
