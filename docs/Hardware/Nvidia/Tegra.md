# NVIDIA Tegra graphics: host1x, gr2d/gr3d, VIC, display controller, HDMI/DSI/SOR and the Tegra K1/X1 GPUs

This document describes the graphics and display hardware of NVIDIA Tegra systems-on-chip well enough to write a driver for it. A Tegra
SoC does not put its graphics behind PCI. Instead it has:

- **host1x**, a DMA engine and command processor that feeds every multimedia engine (2D, 3D, VIC, video decode and encode, JPEG,
  camera) through command FIFOs ("channels"), and the **syncpoints** that the engines and the CPU use to synchronise;
- the **engines** on host1x: the fixed-function **gr2d** and **gr3d** of Tegra 2 to Tegra 4, and the Falcon or RISC-V
  micro-controller engines **VIC** (video image compositor), **NVDEC** and **NVJPG** from Tegra K1 onwards;
- the **display controller** (DC, two heads; three heads behind a shared **display hub** on Tegra186/194), with the outputs **RGB**
  (parallel), **HDMI** (Tegra20 to Tegra124), **DSI** (MIPI) and **SOR** (DisplayPort, eDP and HDMI 2.0 from Tegra124), plus
  **DPAUX** for the DisplayPort AUX channel and the **MIPI pad calibration** unit;
- on Tegra K1 (Tegra124/132), X1 (Tegra210) and X2 (Tegra186), a real NVIDIA GPU (**GK20A**, **GM20B**, **GP10B**) on the SoC bus,
  driven like a discrete Kepler, Maxwell or Pascal GPU but without VRAM, VBIOS or PCI, plus a clock (GPCPLL), voltage and firmware
  path of its own.

The shared GPU documents cover what the integrated GPUs have in common with their discrete relatives; this document covers only the
Tegra-specific parts. See [NVE0Kepler.md](NVE0Kepler.md) for the Kepler graphics engine (GK20A), [MaxwellPascal.md](MaxwellPascal.md)
for Maxwell and Pascal (GM20B, GP10B), [MemoryAndFifo.md](MemoryAndFifo.md) for the GPU MMU, channels and FIFO,
[Falcon.md](Falcon.md) for the Falcon micro-controller (VIC, NVDEC, NVJPG, and the GPU's FECS, GPCCS and PMU),
[ShaderIsa.md](ShaderIsa.md) for the shader instruction sets, [DisplayEvo.md](DisplayEvo.md) for the discrete-GPU display engine
(the Tegra display up to Tegra194 is a different design; Tegra234 and Tegra264 use that engine through the DCE, see
[Tegra.Display234.md](Tegra.Display234.md)), [GspRm.md](GspRm.md) (used by the Tegra264 GPU and, for its RPC format, by the
Tegra234/264 display) and [VideoBios.md](VideoBios.md) (Tegra has no VBIOS).

Companion files:

- [Tegra.DisplayRegisters.md](Tegra.DisplayRegisters.md): every register and field of the display controller, SOR, HDMI, DSI and
  DPAUX blocks (generated from the register headers).
- [Tegra.Tables.md](Tegra.Tables.md): per-chip constant tables (SOR HDMI and DP drive settings, HDMI TMDS settings, display
  controller features and format lists, the window scaler coefficients, the default output LUT and the host1x stream-ID tables).
- [Tegra.Gr2dGr3d.md](Tegra.Gr2dGr3d.md): the gr2d register set and operations, the gr3d register database, the vertex,
  linker and fragment shader encodings (from the grate reverse-engineering project and the opentegra X driver).
- [Tegra.VideoEngines.md](Tegra.VideoEngines.md): how jobs are sent to VIC, NVDEC, NVJPG and NVENC, their method tables, the
  VIC 3.0-4.2 and 5.x configuration structures and the NVDEC and NVJPG picture-setup structures, with every field's offset
  (generated from NVIDIA's published class headers and the libdrm Tegra tests), and every interrupt and error code those headers
  define.
- [Tegra.Nvenc.md](Tegra.Nvenc.md): the NVENC driver structures (H.264, H.265, VP8, VP9 and AV1 picture set-up, rate control,
  status and statistics) and the magic value of each interface revision (generated from open-gpu-doc `nvenc_drv.h`).
- [Tegra.IntegratedGpus.md](Tegra.IntegratedGpus.md): the Tegra194 (GV11B), Tegra234 (GA10B) and Tegra264 (GB10B) integrated
  GPUs: device-tree resources, power, clocks and static power gating, power-on order, priv ring, interrupt trees, memory path
  (NVLINK, atomics, compression), syncpoint shim, clock gating, firmware and RISC-V secure boot (from NVIDIA's nvgpu driver).
- [Tegra.IntegratedGpuRegisters.md](Tegra.IntegratedGpuRegisters.md): every register, field and value of the GV11B and GA10B
  hardware headers, their clock-gating production lists, the published GB10B registers and the DCE registers (generated).
- [Tegra.Display234.md](Tegra.Display234.md): the Tegra234/Tegra264 display: NVDisplay driven by OpenRM through the Display
  Controller Engine (DCE): SoC resources, chip identification and classes, the DCE boot, admin and IVC protocol, the RPCs and
  events, interrupts, memory and bandwidth.

## 1. Scope and identification

### 1.1 Chips

| SoC | Marketing name | host1x | Display | 2D/3D | Other host1x engines | GPU |
|---|---|---|---|---|---|---|
| Tegra20 | Tegra 2 | HW01 | 2 DCs, HDMI, DSI, RGB | gr2d 0x20, gr3d 0x20 | | |
| Tegra30 | Tegra 3 | HW01 | 2 DCs, HDMI, DSI, RGB | gr2d 0x30, gr3d 0x30 | | |
| Tegra114 | Tegra 4 | HW02 | 2 DCs, HDMI, DSI (x2), RGB | gr2d 0x35, gr3d 0x35 | | |
| Tegra124 | Tegra K1 (32-bit) | HW04 | 2 DCs, HDMI, SOR (eDP/LVDS), DSI (x2) | | VIC 0x40 | GK20A |
| Tegra132 | Tegra K1 (64-bit, Denver) | HW04 | as Tegra124 | | as Tegra124 | GK20A |
| Tegra210 | Tegra X1 | HW05 | 2 DCs, SOR (DP), SOR1 (HDMI/DP), DSI (x2..4) | | VIC 0x21, NVDEC 0x21, NVJPG 0x21 | GM20B |
| Tegra186 | Tegra X2 (Parker) | HW06 | display hub, 3 heads, 6 windows, SOR0-1 | | VIC 0x18, NVDEC 0x18 | GP10B |
| Tegra194 | Xavier | HW07 | display hub, 3 heads, 6 windows, SOR0-3 | | VIC 0x19, NVDEC 0x19 | GV11B (Volta; nvgpu, Tegra.IntegratedGpus.md) |
| Tegra234 | Orin | HW08 | NVDisplay v04_02 through the DCE (Tegra.Display234.md) | | VIC 0x23, NVDEC 0x23 (RISC-V) | GA10B (Ampere; nvgpu) |
| Tegra264 | Thor | HW10 | NVDisplay v05_01 through the DCE (Tegra.Display234.md) | | VIC 0x264 (RISC-V) | GB10B (Blackwell; PCI function, OpenRM) |

The "version" numbers are the values that the Linux driver reports to user space through CHANNEL_OPEN (section 17). The host1x
hardware revisions are named HW01 to HW10 after the Linux register header directories (`host1x0N`).

### 1.2 Identification

- None of these blocks has a PCI ID. They are platform devices found through the device tree by compatible string. The display and
  host1x compatibles are `nvidia,tegraXXX-host1x`, `-dc`, `-display` (Tegra186/194 hub), `-hdmi`, `-dsi`, `-sor`, `-sor1` (Tegra210),
  `-dpaux`, `-gr2d`, `-gr3d`, `-vic`, `-nvdec`, `-nvjpg`, `-mipi`. The GPUs are `nvidia,gk20a`, `nvidia,gm20b`, `nvidia,gp10b`,
  `nvidia,gv11b` and `nvidia,ga10b`; the Tegra234/264 display is `nvidia,tegra234-display` / `nvidia,tegra264-display` with its
  DCE `nvidia,tegra234-dce` / `nvidia,tegra264-dce`. The Tegra264 GPU is a PCI function (10de:2b00 or 10de:3400).
- The integrated GPU has the usual NVIDIA BOOT_0 register at BAR0 offset 0 (see [NVE0Kepler.md](NVE0Kepler.md)); nouveau reads the
  chipset from it: 0xea = GK20A, 0x12b = GM20B, 0x13b = GP10B. NVIDIA's drivers read 0x15B = GV11B, 0x17B = GA10B and
  architecture 0x1A implementation 0xB = GB10B ([Tegra.IntegratedGpus.md](Tegra.IntegratedGpus.md) section 2).
- The Falcon engines identify themselves through the firmware image (section 8); the hardware version is a per-compatible constant.
- The GPU speedo value and speedo id, which select the voltage tables (section 15), come from the SoC fuses (`tegra_sku_info`).

### 1.3 Not covered

- NVENC, OFA, the camera (VI/CSI/ISP) engines and the audio (HDA) controller itself; only their host1x class IDs and MLOCK
  registers are listed.
- HDCP 2.x, and HDCP 1.x on Tegra186 and later, where the keys and the enable go through a trusted-OS application and the TSEC
  firmware that the host operating system cannot drive itself (section 12.13). HDCP 1.x on the Tegra20-124 HDMI block and the
  Tegra124/210 SOR is covered in section 12.13 from NVIDIA's downstream kernel.
- The analogue meaning of the SOR PLL fields (currents, voltages, loop filter values); only their names and positions are known.

## 2. Sources

All paths are relative to the reference trees: Linux at commit 21eda3ea (7.4-rc7) and Mesa at commit 3a97c266.

host1x:

- `linux/drivers/gpu/host1x/dev.c`: per-SoC parameters, stream-ID tables, VM table setup, IOMMU policy, resets and power.
- `linux/drivers/gpu/host1x/hw/host1x0{1,2,4,5,6,7,8}.c`, `host1x10.c`, `hw/host1x*_hardware.h`, `hw/hw_host1x*_{channel,sync,uclass,
  hypervisor,vm,common}.h`: register maps of each revision.
- `linux/drivers/gpu/host1x/hw/opcodes.h`: command stream opcodes.
- `linux/drivers/gpu/host1x/hw/cdma_hw.c`, `cdma.c`: push buffer, DMA start/stop, timeout recovery.
- `linux/drivers/gpu/host1x/hw/channel_hw.c`, `channel.c`, `job.c`: job submission, wait and MLOCK sequences, gather pinning.
- `linux/drivers/gpu/host1x/hw/syncpt_hw.c`, `syncpt.c`, `hw/intr_hw.c`, `intr.c`, `fence.c`: syncpoints and their interrupts.
- `linux/drivers/gpu/host1x/hw/debug_hw*.c`: FIFO peek registers.
- `linux/drivers/gpu/host1x/context.c`, `context_bus.c`, `bus.c`: context devices (stream IDs) and client registration.
- `linux/drivers/gpu/host1x/tegra114-mipi.c`, `mipi.c`: MIPI pad calibration.
- `linux/include/linux/host1x.h`: class IDs.

Tegra DRM:

- `linux/drivers/gpu/drm/tegra/dc.c`, `dc.h`: display controller; `hub.c`, `hub.h`: Tegra186/194 display hub; `plane.c`: formats.
- `linux/drivers/gpu/drm/tegra/rgb.c`: parallel RGB output.
- `linux/drivers/gpu/drm/tegra/hdmi.c`, `hdmi.h`: Tegra20-124 HDMI.
- `linux/drivers/gpu/drm/tegra/sor.c`, `sor.h`: SOR (DP, eDP, HDMI 2.0); `dp.c`: DisplayPort link training helper.
- `linux/drivers/gpu/drm/tegra/dpaux.c`, `dpaux.h`: AUX channel.
- `linux/drivers/gpu/drm/tegra/dsi.c`, `dsi.h`, `mipi-phy.c`: DSI.
- `linux/drivers/gpu/drm/tegra/hda.c`: HDA audio format word.
- `linux/drivers/gpu/drm/tegra/gr2d.c`, `gr3d.c`: 2D and 3D engines.
- `linux/drivers/gpu/drm/tegra/falcon.c`, `falcon.h`, `riscv.c`, `riscv.h`, `vic.c`, `vic.h`, `nvdec.c`, `nvjpg.c`: Falcon/RISC-V engines.
- `linux/drivers/gpu/drm/tegra/drm.c`, `gem.c`, `submit.c`, `uapi.c`, `firewall.c`: memory management, submission, firewall.
- `linux/include/uapi/drm/tegra_drm.h`, `linux/include/uapi/drm/drm_fourcc.h`: user interface and modifiers.

nouveau (integrated GPUs):

- `linux/drivers/gpu/drm/nouveau/nvkm/engine/device/tegra.c`, `nouveau_platform.c`: platform bring-up.
- `linux/drivers/gpu/drm/nouveau/nvkm/engine/device/base.c`: GK20A, GM20B, GP10B unit lists.
- `linux/drivers/gpu/drm/nouveau/nvkm/subdev/clk/gk20a.c`, `gk20a.h`, `gm20b.c`, `gp10b.c`: GPCPLL and DVFS.
- `linux/drivers/gpu/drm/nouveau/nvkm/subdev/volt/gk20a.c`, `gm20b.c`: voltage tables.
- `linux/drivers/gpu/drm/nouveau/nvkm/subdev/instmem/gk20a.c`: instance memory in system memory.
- `linux/drivers/gpu/drm/nouveau/nvkm/subdev/pmu/gk20a.c`, `gm20b.c`, `gp10b.c`: PMU (DVFS on GK20A, ACR on GM20B/GP10B).
- `linux/drivers/gpu/drm/nouveau/nvkm/subdev/acr/gm20b.c`, `gp10b.c`: secure boot.
- `linux/drivers/gpu/drm/nouveau/nvkm/engine/gr/gk20a.c`, `gm20b.c`, `gp10b.c`, `ctxgk20a.c`, `ctxgm20b.c`: graphics init.
- `linux/drivers/gpu/drm/nouveau/nvkm/subdev/{fb,ltc,mc,privring,fault,bar}/gk20a.c`, `gm20b.c`, `gp10b.c` (where present) and
  `subdev/mmu/gk20a.c`, `gm20b.c`, `gp10b.c`, `vmmgk20a.c`, `vmmgm20b.c`, `vmmgp10b.c`: other units.

Mesa:

- `mesa/src/gallium/drivers/tegra/tegra_screen.c`, `tegra_context.c`, `tegra_resource.h`: the gallium "tegra" driver (a wrapper
  around nouveau for scanout).
- `mesa/src/gallium/winsys/tegra/drm/tegra_drm_winsys.c`.

Other sources (each fact taken from one of them names it where it is used):

- **NVIDIA downstream kernel 4.9** (L4T), cloned as `oe4t-linux-tegra-4.9` (OE4T/linux-tegra-4.9, commit 30a11c94, 2024-02-14):
  `nvidia/drivers/video/tegra/host/host1x/hw_host1x0{1,2,3,4}_uclass.h`, `hw_host1x{5,6}_uclass.h`, `hw_host1x0*_sync.h`,
  `hw_host1x0{2,4}_channel.h`, `hw_host1x{5,6}_channel.h` (CHANNELCTRL, gather filter, MLOCK_TIMEOUT),
  `host1x_syncpt.c`, `host1x_channel_t186.c`, `t186/hardware_t186.h`, `t194/hardware_t194.h` (host methods, MLOCK owner registers,
  MLOCK IDs); `nvidia/drivers/video/tegra/dc/dc.c`, `dc_reg.h`, `dc_priv.h`, `window.c` (interrupt set-up, window header),
  `sor_regs.h`, `sor_regs_t19x.h`, `sor_t19x.c`, `sor.c`, `dp.c` (SOR PLL and pad fields, DP MISC1 override, DP watermark), `dsi.c`, `dc.h` (DSI formats and clocks),
  `hdmi_reg.h`, `hdmihdcp.c` (HDMI block, HDCP), `nvdisp/hw_win_nvdisp.h`, `nvdisp/nvdisp_win.c` (nvdisplay window);
  `nvidia/drivers/soc/tegra/fuse/kfuse.c` (KFUSE).
- **NVIDIA out-of-tree modules** for Linux 6.x (L4T r36+), cloned as `oe4t-linux-nv-oot` (OE4T/linux-nv-oot, commit 6e071c06,
  2025-11-25): `drivers/gpu/host1x/hw/hw_host1x08_common.h`, `cdma_hw.c`; `drivers/gpu/drm/tegra/nvdec.c`, `nvenc.c`, `nvjpg.c`,
  `ofa.c`, `vic.c`, `vic.h`, `riscv.c`, `util.c` (engine power gating, actmon and stream-ID set-up).
- **Android Tegra kernel**, `android.googlesource.com/kernel/tegra`, commit a075f8ab, `drivers/video/tegra/dc/lvds.c`, `sor.c`,
  `sor_regs.h` (Tegra124 LVDS through the SOR).
- **nvgpu** (NVIDIA downstream GPU driver, commit 7fbefcbf, 2023-11-10): `drivers/gpu/nvgpu/gp10b/pmu_gp10b.c`,
  `include/nvgpu/pmuif/gpmuif_acr.h`, `common/ltc/ltc_gp10b.c`, `include/nvgpu/hw/gp10b/hw_ltc_gp10b.h`, `gk20a/pmu_gk20a.c`,
  `include/nvgpu/hw/gk20a/hw_pwr_gk20a.h`, `common/pmu/pmu_perfmon.c`.
- **NVIDIA open-gpu-doc** (commit 9fdf5c40, 2026-06-09): `classes/video/clc5b0.h` (NVDEC), `clceb6.h` and `vic_ceb6_types.h`
  (VIC 5.1), `cle7d0.h` (NVJPG), `clc5b7.h` and `nvenc_drv.h` (NVENC), `nvdec_drv.h`, `nvjpg_drv.h`.
- **NVIDIA open-gpu-kernel-modules**: `src/common/inc/swref/published/hopper/gh100/dev_riscv_pri.h` (RISC-V BCR registers).
- **NVIDIA host1x application note** (download.nvidia.com/tegra-public-appnotes/host1x.html, revision 1 of 2013-01-10): syncpoint conditions.
- **grate** (github.com/grate-driver/grate, commit ce8c4d2c): `docs/*.md` (command stream, gr3d units, vertex and fragment shader
  ISA, linker), `include/tgr_3d.xml.h` (gr3d register database), `src/libhost1x/host1x-gr2d.c`.
- **xf86-video-opentegra** (github.com/grate-driver/xf86-video-opentegra, commit 9be4b4aa): `src/exa/copy_2d.c`, `solid_2d.c`,
  `exa.h` (gr2d programming).
- **vaapi-tegra-driver** (Mikko Perttunen, commit 49a56d39): `engine_headers/vic04.h`, `nvdec.h`, `engines/vic.cpp`,
  `engines/nvdec.cpp` (VIC 4.x and NVDEC programming on Tegra210/186/194).
- **host1x uapi-test** (Mikko Perttunen, commit ad8a69e2, 2026-03-30): `src/soc.rs`, `src/tests/vic.rs`, `src/tests/nvdec.rs`
  (VIC 4.x and 5.1 clear, NVDEC MPEG-2 decode, condition shift per SoC).
- **libdrm** (freedesktop.org, commit 92e145c): `tegra/channel.c` (condition shift per engine version) and `tests/tegra/`
  (`vic30.h`-`vic42.h` VIC 3.0-4.2 configuration structures and methods, NVIDIA copyright; `vic*.c` clear, blit and flip tests).
- Patch description and review on the linux-kernel and dri-devel lists: "gpu: host1x: Enable gather filter" (Mikko Perttunen,
  2017; versions 1-3, lkml.iu.edu hypermail 1708.2 and 1709.3).
- **linux-firmware** `nvidia/tegra*/` and `WHENCE`: which engine images exist per SoC (containers inspected only); `nvidia/gv11b/`
  (file names only).
- **nvgpu rel-36** (OE4T/linux-nvgpu branch rel-36, commit a4145c7b, 2025-09-23), cloned as `oe4t-linux-nvgpu-r36`: the GV11B and
  GA10B driver (`drivers/gpu/nvgpu/os/linux/platform_gv11b_tegra.c`, `platform_ga10b_tegra.c`, `module.c`, `nvhost_host1x.c`;
  `common/init/nvgpu_init.c`; `hal/init/hal_gv11b.c`, `hal_ga10b.c`; `hal/mc/mc_intr_ga10b_fusa.c`; `hal/fb/`, `hal/cbc/`,
  `hal/mssnvlink/`, `hal/sync/`; `common/acr/`, `common/riscv/riscv.c`; `include/nvgpu/hw/gv11b/`, `hw/ga10b/`;
  `hal/power_features/cg/*_gating_reglist.c`). Used in [Tegra.IntegratedGpus.md](Tegra.IntegratedGpus.md) and
  [Tegra.IntegratedGpuRegisters.md](Tegra.IntegratedGpuRegisters.md).
- **NVIDIA out-of-tree modules r38.4** (OE4T/linux-nv-oot branch l4t/l4t-r38.4, commit 33227347, 2025-12-10), cloned as
  `oe4t-linux-nv-oot-r38`: the DCE driver `drivers/platform/tegra/dce/` and its interface headers, `include/linux/platform/tegra/dce/`.
  Used in [Tegra.Display234.md](Tegra.Display234.md).
- **L4T device trees**: OE4T/t23x-public-dts (commit 652190df, 2025-12-04; `nv-soc/tegra234-soc-overlay.dtsi`,
  `tegra234-soc-display-overlay.dtsi`) and OE4T/t264-public-dts (l4t/l4t-r38.2.1, commit 33278109, 2025-08-08): the
  Tegra234/264 GPU, display and DCE nodes.
- **NVIDIA open-gpu-kernel-modules 620.85.02** (commit f6913565, 2026-12-01), the Tegra parts: `kernel-open/nvidia/nv-platform.c`,
  `nv-platform-pm.c`, `nv-clk.c`, `nv-imp.c`, `nv-ipc-soc.c`, `nv-tegra-clk.c`; `src/nvidia/src/kernel/gpu/dce_client/`;
  `src/nvidia/inc/kernel/vgpu/rpc_global_enums.h`; `src/nvidia-modeset/src/nvkms*.c`; the published `blackwell/gb10b/` and
  `disp/v04_02`, `v05_01` headers. Used in Tegra.IntegratedGpus.md (Tegra264) and Tegra.Display234.md.

## 3. Hardware overview

### 3.1 Block diagram

```
          CPU (MMIO)                                  memory controller (MC) + SMMU
              |                                                 ^
   +----------+-------------------------------+                 | DMA (IOVA, stream ID)
   | host1x                                   |                 |
   |  channels (push buffer DMA) ----------> per-channel command processor --> class methods --> engine
   |  syncpoints, thresholds, interrupts      |       (SETCLASS selects engine)            gr2d gr3d VIC NVDEC NVJPG
   |  MLOCKs, gather filter (HW04+)           |                                            DC (register writes only)
   +------------------------------------------+
   display: DC0 / DC1 (/ DC2 via hub) --> window blend --> head timing --> RGB | HDMI | DSI | SOR0..3 (+DPAUX) --> pads
   GPU:     BAR0 registers / BAR1 aperture on the SoC bus; system memory only; SMMU through an address bit
```

### 3.2 host1x

host1x is the parent bus of all display and multimedia blocks. Every client (DC, HDMI, DSI, SOR, gr2d, gr3d, VIC, ...) has its own
MMIO aperture that the CPU may write directly, and the engines that execute work can also be programmed through a host1x channel:

- A **channel** fetches 32-bit command words from a ring ("push buffer") in memory between DMASTART and DMAEND, from DMAGET up to
  DMAPUT. A word with opcode GATHER points the fetcher at a separate command buffer (a "gather"), then it returns to the ring.
- The command words write **methods** to a **class**: SETCLASS selects the target (the host class 0x01 or an engine class), INCR,
  NONINCR, MASK and IMM write values to its method offsets. For engine classes the method offsets are the engine's register word
  indices, so a command stream writes engine registers.
- **Syncpoints** are 32-bit counters (32 on HW01/02, 192 on HW04/05, 576 to 1024 later) that an engine increments when a
  condition is met (for example "operation done" or "register write done"). A channel or the CPU waits for a syncpoint to reach
  a threshold. A syncpoint threshold interrupt lets the CPU sleep until a value is reached.
- **MLOCKs** (module locks) serialise channels that share an engine. From HW06 a channel takes the engine's MLOCK around each job.
- From HW06, host1x has a **hypervisor** aperture (global protection, stream-ID tables) and a **VM** aperture (channels and
  syncpoints visible to the guest), and from HW08 a **common** aperture (MLOCK release).

### 3.3 Engines

- **gr2d** (Tegra20-114): blitter, fill, rotate, YUV conversion, classes 0x51 (GR2D) and 0x52 (GR2D_SB, "surface blit").
- **gr3d** (Tegra20-114): the ULP GeForce fixed-pipeline OpenGL ES 2.0 core, class 0x60. Its register map (vertex attributes,
  textures, render targets) is only described by the address register list in this document (section 11); the full method set
  is not in the reference trees.
- **VIC**: Falcon (Tegra124 to Tegra234) or RISC-V (Tegra264) controller with a compositor and scaler; class 0x5D. Its method
  interface is defined by firmware.
- **NVDEC** (class 0xF0, 0xF5 for the second instance), **NVJPG** (0xC0, 0x07 for the second): video decode and JPEG, Falcon or
  RISC-V, firmware-defined interfaces.

### 3.4 Display

- **Legacy display controller** (Tegra20-210): each DC has three windows A, B, C (overlays and primary), a hardware cursor (Tegra124+;
  earlier chips use window C), a blender, timing generator, and selects the outputs it drives. Two DCs.
- **nvdisplay** (Tegra186/194): three heads (DC0-2), six window groups (windows 0-5) in a shared **display hub** that are assigned
  to heads at run time, a cursor per head, an output LUT per head. The DC register layout keeps the legacy command and timing
  registers but adds CORE/COREPVT head registers and moves window registers (section 5.4).
- **Outputs**: RGB (parallel, on the DC's own pins), HDMI block (Tegra20-124, a SOR-like TMDS encoder of its own), DSI controllers
  (MIPI DSI video and command mode, one or two gangs), SOR (serial output resource: DP, eDP, HDMI; Tegra124 SOR has LVDS),
  DPAUX for SOR's AUX channel and its own pad mux (AUX or I2C).
- **Tegra234 and Tegra264**: the discrete GPUs' NVDisplay engine (IP v04_02 and v05_01), programmed by a resource manager that
  runs on the Display Controller Engine (DCE), a Cortex-R5 in the SoC; the CPU talks to it through IVC queues and HSP
  mailboxes. The whole design is in [Tegra.Display234.md](Tegra.Display234.md); this document's display sections stop at
  Tegra194.

### 3.5 Integrated GPUs

- GK20A: one GPC with one TPC (192 CUDA cores) of a Kepler GK10x-class graphics engine, one FBP/LTC, no VRAM.
- GM20B: one GPC, two TPCs (Maxwell SMM), one LTC.
- GP10B: one GPC, two TPCs (Pascal), one LTC, 47-bit VA with a five-level page table layout.
- BAR0 (registers) and BAR1 (aperture) are plain MMIO resources. There is one "stall" interrupt line. The GPU uses only system memory,
  through the SoC memory controller; when the SMMU is used, the GPU sets a high address bit in the page table entries to send the
  access through it (section 9.4).
- GV11B (Tegra194): one GPC, four TPCs (Volta, 8 SMs), one FBP. GA10B (Tegra234): two GPCs of four TPCs (Ampere, 16 SMs), two
  FBPs. Both reach memory through NVLINK-attached memory-controller clients that bypass the SMMU, use physical addresses in the
  GPU page tables, and boot their GR firmware through ACR secure boot (GV11B on the PMU Falcon, GA10B as RISC-V images on the
  GSP). GA10B has four interrupt lines, one per interrupt subtree. GB10B (Tegra264) is a PCI function driven through the GSP.
  All three are described in [Tegra.IntegratedGpus.md](Tegra.IntegratedGpus.md).

## 4. Bus resources

### 4.1 host1x

| Resource | HW01-HW05 | HW06-HW07 | HW08-HW10 |
|---|---|---|---|
| MMIO regions | one: channels at `i*0x4000`, sync block at `sync_offset` (0x3000 HW01/02, 0x2100 HW04/05) | "vm" (channels at `i*0x100`, sync), "hypervisor" | "vm", "hypervisor", "common" |
| Interrupts | syncpoint interrupt: "syncpt0" (or the first unnamed interrupt) | as earlier | "syncpt0".."syncpt7" (up to 8 syncpoint lines) |
| Clocks | "host1x" | "host1x" | "host1x" |
| Resets | "mc", "host1x" | "mc", "host1x" (never asserted on Tegra186) | "mc", "host1x" |
| DMA mask | 32 bits (HW01/02), 34 bits (HW04/05) | 40 bits | 40 bits |

Per-SoC parameters (`dev.c`):

| Version | SoC | Channels | Syncpoints | MLOCKs | Syncpoint bases | sync_offset | Notes |
|---|---|---|---|---|---|---|---|
| HW01 | tegra20, tegra30 | 8 | 32 | 16 | 8 | 0x3000 | syncpoints 26 and 27 reserved for the DC vblank |
| HW02 | tegra114 | 9 | 32 | 16 | 12 | 0x3000 | vblank reservation as HW01 |
| HW04 | tegra124 | 12 | 192 | 16 | 64 | 0x2100 | |
| HW05 | tegra210 | 14 | 192 | 16 | 64 | 0x2100 | |
| HW06 | tegra186 | 63 | 576 | 24 | 16 | 0 | wide gather, hypervisor, reset not asserted |
| HW07 | tegra194 | 63 | 704 | 32 | 0 | 0 | |
| HW08 | tegra234 | 63 | 1024 | 24 | 0 | 0 | common region; VM tables below |
| HW10 | tegra264 | as HW08 | | | | | |

HW08 VM tables (hypervisor offsets): stream-ID table at 0x1004 (128 entries), class-ID table at 0x1404 (25 entries), MMIO table at
0x1504 (25 entries). At init every stream-ID and class-ID entry is written with 0xff and every MMIO entry with 0x1 (every guest may use
every entry).

**Stream-ID override tables** (HW06+). For every engine in the table of [Tegra.Tables.md](Tegra.Tables.md), write the engine's
stream-ID register offset to hypervisor register `base` and the limit to `base + 4`. For example Tegra186 VIC: base 0x1af0, offset
0x30, limit 0x34. This lets host1x replace a channel's stream ID in the engine's THI stream-ID register when the job's SETSTRMID
runs (section 10.6).

**IOMMU policy**: Tegra20 has a GART, not an IOMMU, and host1x does not use it. On chips whose host1x DMA is limited to 32 bits,
host1x uses the IOMMU only when the command firewall is disabled. Before Tegra186, the GATHER opcode carries a 32-bit address, so
gathers must be mapped below 4 GiB.

### 4.2 Display

| Block | Registers | Interrupt | Clocks | Resets | Power and other |
|---|---|---|---|---|---|
| DC | 1 region | 1 | module clock (pixel clock), parent selectable | "dc" | PMC power partition DIS/DISB on Tegra114-210 (`has_powergate`); OPP table on Tegra20/30 |
| Display hub (186/194) | 1 region | | "disp", "dsc" (186 only), "hub", and the "dc" clock of each head (child) node | "misc", "wgrp0".."wgrp5" | |
| HDMI (20-124) | 1 | 1 | module, "parent" | "hdmi" | supplies "hdmi", "pll", "vdd" |
| SOR | 1 | 1 | module, "out" (or older "source"), "parent", "safe", "dp", "pad" | "sor" | supplies "avdd-io-hdmi-dp", "vdd-hdmi-dp-pll", "hdmi" (HDMI only); PMC I/O pad HDMI_DP0+index (nvdisplay) or HDMI/LVDS |
| DPAUX | 1 | 1 | module, "parent" (270 MHz) | "dpaux" | supply "vdd" (optional) |
| DSI | 1 | | module, "lp", "parent" | "dsi" | supply "avdd-dsi-csi" |
| MIPI calibration | 1 | | module | | |

The SOR registers a `sorN_pad_clkout` clock provider (the pad output clock) when the device tree does not provide a "pad" clock.

### 4.3 Engines

| Engine | Clocks | Resets | Power domains | Notes |
|---|---|---|---|---|
| gr2d | 1 | "mc", "2d" | | |
| gr3d | 1 (Tegra20, 114), 2 (Tegra30) | "mc", "3d" (+ "mc2", "3d2" on Tegra30) | "3d0", "3d1" (legacy "3d", "3d2") | |
| VIC | 1 | "vic" | | |
| NVDEC | 1; on Tegra234 also "fuse", "tsec_pka" | "nvdec" | | |
| NVJPG | 1 | | | |

### 4.4 Integrated GPU

- MEM resource 0 = BAR0 (registers, same layout as the discrete GPU's BAR0), MEM resource 1 = BAR1.
- Interrupt named "stall" (the GPU's MC interrupt).
- Reset "gpu"; clocks "gpu" (the GPCPLL reference on GK20A/GM20B, the core clock on GP10B), "ref" (GM20B: the reference for the
  NA-mode PLL), "pwr" (PMU clock, set to 204 MHz).
- Supply "vdd" (GK20A, GM20B; not GP10B, where the power domain handles it).
- DMA mask: `iommu_bit` bits: 34 on GK20A and GM20B, 36 on GP10B.
- GV11B and GA10B resources (BAR0, BAR1, the "stall"/"nonstall" lines, the BPMP clocks, the GPU power domain and the NVLINK
  interconnect paths): [Tegra.IntegratedGpus.md](Tegra.IntegratedGpus.md) section 3. The Tegra234/264 display and DCE
  resources: [Tegra.Display234.md](Tegra.Display234.md) section 3.

## 5. Register reference

Register tables for the display blocks are in [Tegra.DisplayRegisters.md](Tegra.DisplayRegisters.md). All display, host1x and
engine registers are 32 bits wide and are accessed with 32-bit loads and stores. Display block offsets are **word indices**: the
byte offset is the word index times 4. host1x and Falcon offsets below are byte offsets.

### 5.1 host1x channel registers

HW01-HW05 (channel `i` at `i*0x4000` from the start of the host1x aperture):

| Offset | Register | Fields |
|---|---|---|
| 0x00 | FIFOSTAT | CFEMPTY: bit 10 (HW01), bit 11 (HW02+): command FIFO empty |
| 0x14 | DMASTART | start of the push buffer (physical or IOVA) |
| 0x18 | DMAPUT | write pointer |
| 0x1c | DMAGET | read pointer (read-only) |
| 0x20 | DMAEND | end of the push buffer |
| 0x24 | DMACTRL | DMASTOP bit 0, DMAGETRST bit 1, DMAINITGET bit 2 |
| 0x98 | CHANNELCTRL (HW04/05) | KERNEL_FILTER_GBUFFER bit 2: apply the gather filter (section 10.7) |

HW06+ (channel `i` at `i*0x100` in the VM region):

| Offset | Register | Fields |
|---|---|---|
| 0x00 / 0x04 | DMASTART / DMASTART_HI | 64-bit start |
| 0x08 / 0x0c | DMAPUT / DMAPUT_HI | |
| 0x10 / 0x14 | DMAGET / DMAGET_HI | |
| 0x18 / 0x1c | DMAEND / DMAEND_HI | |
| 0x20 | DMACTRL | as HW01 |
| 0x24 | CMDFIFO_STAT | EMPTY bit 13 |
| 0x28 | CMDFIFO_RDATA | |
| 0x30 | CMDP_OFFSET | current method offset |
| 0x34 | CMDP_CLASS | current class |
| 0x38 | CHANNELSTAT | |
| 0x48 | CMDPROC_STOP | write 1 to stop this channel's command processor |
| 0x4c | TEARDOWN | write 1 to tear the channel down (drop its FIFO contents) |
| 0x84 | SMMU_STREAMID | stream ID used for the channel's own fetches (push buffer and gathers) |

### 5.2 host1x sync registers

HW01/HW02 (offsets from the sync block at `sync_offset`):

| Offset | Register | Fields |
|---|---|---|
| 0x040 | SYNCPT_THRESH_CPU0_INT_STATUS(n) | 32 syncpoints per word; write 1 to clear |
| 0x060 | SYNCPT_THRESH_INT_DISABLE(n) | write 1 to disable |
| 0x068 | SYNCPT_THRESH_INT_ENABLE_CPU0(n) | write 1 to enable |
| 0x080 + 4ch | CF_SETUP(ch) | BASE bits 8:0, LIMIT bits 24:16 (9 bits on HW01, 10 bits on HW02+): the channel's slice of the command FIFO RAM |
| 0x0ac | CMDPROC_STOP | bit per channel |
| 0x0b0 | CH_TEARDOWN | bit per channel |
| 0x1a4 | USEC_CLK | host1x clock cycles per microsecond |
| 0x1a8 | CTXSW_TIMEOUT_CFG | |
| 0x1bc | IP_BUSY_TIMEOUT | |
| 0x340 + 4n | MLOCK_OWNER(n) | CHID bits 11:8, CPU_OWNS bit 1, CH_OWNS bit 0 |
| 0x400 + 4id | SYNCPT(id) | current value; writing sets it |
| 0x500 + 4id | SYNCPT_INT_THRESH(id) | interrupt threshold |
| 0x600 + 4n | SYNCPT_BASE(n) | syncpoint base value (for WAIT_SYNCPT_BASE) |
| 0x700 + 4n | SYNCPT_CPU_INCR(n) | write bit `id%32` to increment syncpoint `32n + id%32` |
| 0x720 + 4ch | CBREAD(ch) | |
| 0x74c | CFPEEK_CTRL | ADDR bits 8:0 (HW01) or 9:0, CHANNR bits 18:16 or 19:16, ENA bit 31 |
| 0x750 | CFPEEK_READ | |
| 0x754 | CFPEEK_PTRS | |
| 0x758 + 4ch | CBSTAT(ch) | CBOFFSET bits 15:0, CBCLASS bits 25:16 |

HW04/HW05 move these: SYNCPT 0xf80, INT_STATUS 0xe80, INT_DISABLE 0xf00, INT_ENABLE_CPU0 0xf20, CF_SETUP 0xc00, INT_THRESH 0x1380,
CPU_INCR 0xf60, CBREAD 0xc80, CBSTAT 0xcc0 (the other registers keep their HW01 offsets) (`hw_host1x04_sync.h`, `hw_host1x05_sync.h`).

HW06+ (VM region):

| Register | HW06 | HW07 | HW08/HW10 |
|---|---|---|---|
| SYNCPT_CPU_INCR(n) | 0x6400 | 0x6400 | 0x6400 |
| SYNCPT_THRESH_CPU0_INT_STATUS(n) | 0x6464 | 0x6464 | 0x6600 |
| SYNCPT_INTR_DEST(id) | | | 0x6684 + 4id |
| SYNCPT_THRESH_INT_ENABLE_CPU0(n) | 0x652c | 0x652c | 0x770c |
| SYNCPT_THRESH_INT_DISABLE(n) | 0x6590 | 0x6590 | 0x7790 |
| SYNCPT_BASE(n) | 0x8000 | | |
| SYNCPT(id) | 0x8080 + 4id | 0x8080 + 4id | 0x8080 + 4id |
| SYNCPT_INT_THRESH(id) | 0x8a00 + 4id | 0x9980 + 4id | 0xa088 + 4id |
| SYNCPT_CH_APP(id) | 0x9384 + 4id | 0xa604 + 4id | 0xb090 + 4id |

SYNCPT_CH_APP: CH is a 6-bit field, bits 13:8, naming the channel allowed to increment the syncpoint. To unassign, the driver
writes CH(0xff); the field macro masks this to 0x3f, so the register reads 0x3f00 (all ones in the field). Treat CH = 0x3f as
"no channel".

Hypervisor registers:

| Register | HW06 | HW08 | HW10 |
|---|---|---|---|
| SYNCPT_PROT_EN | 0x1ac4 (CH_EN bit 1) | 0x1724 | 0x172c |
| CH_MLOCK_EN(n) | | 0x1700 | 0x1708 |
| CH_KERNEL_FILTER_GBUFFER(n) | 0x2020 + 4n (bit per channel) | 0x1710 | 0x1718 |
| CMDFIFO_PEEK_CTRL / READ / PTRS | 0x233c / 0x2340 / 0x2344 | | |
| CMDFIFO_SETUP(ch) | 0x2588 | | |
| ICG_EN_OVERRIDE | 0x2aa8 | | |
| SYNCPT_VM(id) | | | 0x0 + 4id |

SYNCPT_PROT_EN.CH_EN turns on the per-syncpoint channel protection that SYNCPT_CH_APP configures: with it set, a channel can
increment only the syncpoints assigned to it. The driver sets it at init when it owns the hypervisor aperture (section 7.1).

HW08 common region MLOCK registers, one per engine: OFA 0x4050, NVJPG1 0x4070, VIC 0x4078, NVENC 0x407c, NVDEC 0x4080, NVJPG 0x4084.
HW10: VIC 0x4060. The timeout path releases a hung engine's MLOCK by writing **0** to its register (`cdma_hw.c`; NVIDIA's
out-of-tree `oe4t-linux-nv-oot/drivers/gpu/host1x/hw/cdma_hw.c` does the same and adds the OFA and NVJPG1 offsets). Neither header
(`hw_host1x08_common.h` in mainline or in nv-oot) defines a field inside these registers, and no driver reads them, so the content
of a read (owner channel, locked flag) is unknown; only "write 0 releases" is documented.

Other common-region registers (nv-oot `hw_host1x08_common.h`): INTR_CPU0_MASK 0x04, THOST_INTRSTATUS 0x1c, THOST_INTRMASK 0x30,
THOST_GLOBAL_INTRMASK 0x44. The per-engine activity-monitor interrupt bits in THOST_INTRSTATUS and THOST_INTRMASK are NVENC 2, VIC 3,
NVDEC 4, NVJPG 5, NVJPG1 6, OFA 7.

MLOCK owner on HW01-HW04 (NVIDIA downstream `hw_host1x01_sync.h`, `hw_host1x04_sync.h`, `host1x_syncpt.c`): MLOCK(n) at sync
offset 0x2c0 + 4n reads **0** when the read has just acquired the lock (non-zero: someone else holds it) and a write of 0 releases
it; MLOCK_OWNER(n) at 0x340 + 4n has CH_OWNS bit 0, CPU_OWNS bit 1 and the owning channel in bits 11:8. MLOCK numbers on
HW06/HW07 (downstream `t186/hardware_t186.h`, `t194/hardware_t194.h`): 24 MLOCKs on Tegra186 and 32 on Tegra194; NVCSI 7, ISP 8,
VI 16, VIC 17, NVENC 18, NVDEC 19, NVJPG 20, TSEC 21, TSECB 22, and on Tegra194 NVENC1 29 and NVDEC1 31. The downstream Tegra186
driver also programs a per-channel MLOCK timeout: host1x clock in kHz times 16 ms (times a per-engine factor) into the channel
register MLOCK_TIMEOUT (channel offset 0x88), after writing 1 to the channel INTRMASK (0x80) (`host1x_channel_t186.c`,
`hw_host1x6_channel.h`; only when it owns the engines).

### 5.3 Host class methods (class 0x01)

| Method | Offset (word) | Fields |
|---|---|---|
| INCR_SYNCPT | 0x00 | COND bits 15:8 (HW01-05) or 17:10 (HW06+); INDX bits 7:0 (HW01-05) or 9:0 (HW06+) |
| WAIT_SYNCPT | 0x08 | INDX bits 31:24, THRESH bits 23:0 |
| WAIT_SYNCPT_BASE | 0x09 | INDX 31:24, BASE_INDX 23:16, OFFSET 15:0 |
| LOAD_SYNCPT_BASE | 0x0b | BASE_INDX 31:24, VALUE 23:0 |
| INCR_SYNCPT_BASE | 0x0c | BASE_INDX 31:24, OFFSET 23:0: adds OFFSET to syncpoint base BASE_INDX (HW01-HW05; NVIDIA downstream `hw_host1x01_uclass.h` and `hw_host1x04_uclass.h`, grate `include/tgr_3d.xml.h`; the HW06 downstream header no longer lists it) |
| INDOFF2 | 0x2c | second indirect-offset method (grate `tgr_3d.xml.h`; no field layout is published) |
| INDOFF | 0x2d | indirect access: INDBE (byte enables) 31:28, AUTOINC 27, INDMODID (module ID) 25:18, INDROFFSET (word offset) 17:2, RWN bit 0 (1 = read). Downstream `hw_host1x01_uclass.h` adds SPOOL bit 26, a frame-buffer form with INDOFFSET in bits 25:2, and ACCTYPE bit 1 (0 = register access through INDMODID/INDROFFSET, 1 = memory access through INDOFFSET) |
| INDDATA | 0x2e | data word for the indirect access set up by INDOFF (downstream `hw_host1x01_uclass.h`) |
| LOAD_SYNCPT_PAYLOAD_32 | 0x4e | 32-bit payload for the next WAIT_SYNCPT_32 (HW02+; not in the HW01 header) |
| WAIT_SYNCPT_32 | 0x50 | syncpoint index; waits until the syncpoint reaches the 32-bit payload (HW02+) |

INDMODID values for INDOFF register access (downstream `hw_host1x01_uclass.h`, Tegra20/30 module numbering): host1x 0, MPE 1, VI 2,
EPP 3, ISP 4, gr2d 5, gr3d 6, display 8, display B 9, HDMI 10, TVO 11, DSI 12, DSI B 16.

The firewalls (section 10.7) treat host-class word offset **0x2b** as an address register, not INDOFF (0x2d). No header (mainline,
downstream HW01-HW06, grate) names a host-class method 0x2b: the downstream lists jump from 0x0c to INDOFF at 0x2d, and grate's
list from 0x0c to INDOFF2 at 0x2c. Word 0x2b is, however, the
gr2d destination base address register DSTBA ([Tegra.Gr2dGr3d.md](Tegra.Gr2dGr3d.md)), and both firewalls are entered from the gr2d
and gr3d clients, so the host-class check probably duplicates the gr2d rule by mistake. Treating it as an address register is safe
either way (it only adds a relocation check).

INCR_SYNCPT conditions (downstream `hw_host1x01_uclass.h` and `hw_host1x6_uclass.h`; grate `tgr_3d.xml.h`; meanings from NVIDIA's
public host1x application note, section "Syncpoints"):

| COND | Name | Increment happens when |
|---|---|---|
| 0 | IMMEDIATE | the method is processed |
| 1 | OP_DONE | every operation the engine was given before this method has completed |
| 2 | RD_DONE | the engine has finished reading the buffers of the previous operations (they may be reused) |
| 3 | REG_WR_SAFE | further register writes to the engine can be accepted without stalling |
| 4 | (no name) | used twice by the mainline (and nv-oot) HW06+ submit path, `channel_hw.c`: after entering the engine class with an invalid stream ID and before switching to the real stream ID, and after the job's gathers and before releasing the MLOCK; both times followed by a host WAIT on that increment |

The condition field is 8 bits wide at bit 8 on HW01-HW05 and at bit 10 on HW06 and later (the host1x uapi-test `src/soc.rs` picks
shift 10 whenever the SoC has more than 255 syncpoints; libdrm's `tegra/channel.c`, commit 92e145c, uses shift 8 for engine
versions 0x20, 0x30, 0x35, 0x40 and 0x21 and shift 10 for 0x18 and 0x19). grate's `tgr_3d.xml.h` gives the field as only 3 bits (mask 0x700, bits 10:8) on Tegra20/30; the
NVIDIA headers give 8 bits; values 0-4 fit either. Condition 4 is not named in any header. The only description is mainline's
comment beside both uses in `channel_hw.c`: the increment is there to make sure the engine is idle (before the stream ID changes,
and before the MLOCK is released), which suggests "engine idle" as opposed to condition 1's "operations done"; that reading is an
inference. The vaapi-tegra-driver (`engines/nvdec.cpp`, commit 49a56d3) and the uapi-test (`src/tests/vic.rs` and `nvdec.rs`,
commit ad8a69e) end their VIC and NVDEC jobs with condition 1 from user space; the uapi-test's SoC table covers chip IDs 0x20 to
0x26 (Tegra20 to Tegra264), the vaapi driver Tegra210 and later; neither records a hardware result.

Class IDs (`include/linux/host1x.h`): HOST1X 0x01, NVJPG1 0x07, NVENC 0x21, NVENC1 0x22, GR2D 0x51, GR2D_SB 0x52, VIC 0x5D, GR3D 0x60,
NVJPG 0xC0, NVDEC 0xF0, NVDEC1 0xF5, OFA 0xF8.

### 5.4 Display controller

Full tables: [Tegra.DisplayRegisters.md](Tegra.DisplayRegisters.md), section "Display controller". Organisation:

| Word range | Contents |
|---|---|
| 0x000-0x0ff | DC_CMD_*: syncpoint increment, interrupt (STATUS 0x037, MASK 0x038, ENABLE 0x039, TYPE 0x03a, POLARITY 0x03b), state access (0x040), state control (0x041), window header select (0x042), display command (0x032), power control (0x036) |
| 0x300-0x3ff | DC_COM_*: pin output, CRC, RG_UNDERFLOW (nvdisplay), spare |
| 0x400-0x4ff | DC_DISP_*: timing (0x405-0x40a), clock control (0x42e), interface control (0x42f), color control (0x430), cursor (0x43e-0x441, 0x4ec), blend background (0x4e4), interlace (0x4e5), output selection DISP_WIN_OPTIONS (0x402); nvdisplay head (CORE, COREPVT, PCALC, IHUB) registers reuse some of these words |
| 0x500-0x638 | window registers, "WINC" (precomp, color conversion, filters) |
| 0x700-0x719 | window registers DC_WIN_* (options, byte swap, color depth, position, size, DDA, blending) |
| 0x800-0x839 | window buffer registers DC_WINBUF_* (addresses, offsets, surface kind) |

**Window apertures.** Window registers are written to the window's private aperture: logical word `w` in 0x500-0x638 is at
`base + (w - 0x500)`, 0x700-0x719 at `base + 0x180 + (w - 0x700)`, 0x800-0x839 at `base + 0x1c0 + (w - 0x800)`, where `base` is
0xa00 + 0x200 x window index on the legacy controller (window A = 0, B = 1, C = 2; the cursor plane of Tegra20-114 is window C) and
0xa00 + 0x300 x window index on nvdisplay (windows 0-5, through the hub; any head's DC aperture reaches every window). On the legacy
controller the same registers are also reachable at their logical offsets after selecting the window in DC_CMD_DISPLAY_WINDOW_HEADER
(0x042). NVIDIA's downstream driver uses only this form (`oe4t-linux-tegra-4.9/nvidia/drivers/video/tegra/dc/window.c`,
`dc_priv.h`): it writes `WINDOW_A_SELECT << index` to 0x042 and then writes DC_WIN_* and DC_WINBUF_* at their logical word offsets.
Select bits (downstream `dc_reg.h`): WINDOW_A_SELECT bit 4, B bit 5, C bit 6, D bit 7, H bit 8 (windows D and H exist on Tegra114
and Tegra124 downstream configurations). The matching DC_CMD_STATE_CONTROL bits for the extra windows are WIN_D_ACT_REQ bit 4,
WIN_H_ACT_REQ bit 5, WIN_D_UPDATE bit 12, WIN_H_UPDATE bit 13 (downstream `dc_reg.h`). Mainline uses only the per-window apertures;
both forms reach the same registers.

**Double buffering.** Most DC registers are "assembly" registers: a write goes to a shadow copy, which becomes "active" when the
matching ACT_REQ bit of DC_CMD_STATE_CONTROL is honoured at the next frame start. DC_CMD_STATE_ACCESS selects which copy is read:
READ_MUX (bit 0) = 1 reads the active copy; WRITE_MUX (bit 2) = 1 writes the active copy directly (not used by the reference driver).

DC_CMD_STATE_CONTROL bits: GENERAL_ACT_REQ 0, WIN_A/B/C_ACT_REQ 1-3 (nvdisplay: windows 0-5 at bits 1-6), CURSOR_ACT_REQ 7, GENERAL_UPDATE
8, WIN_x_UPDATE 9-11 (nvdisplay 9-14), CURSOR_UPDATE 15, NC_HOST_TRIG 24; nvdisplay adds COMMON_ACTREQ (bit 16) and COMMON_UPDATE (bit
17) for the hub.

Interrupt bits (shared by DC_CMD_INT_STATUS, MASK, ENABLE, TYPE and POLARITY; the generated table lists them under POLARITY):
CTXSW 0, FRAME_END 1, VBLANK 2, V_PULSE3 4, V_PULSE2 5, REGION_CRC 6, REG_TMOUT 7, WIN_A_UF 8, WIN_B_UF 9, WIN_C_UF 10, MSF 12,
WIN_A_OF 14, WIN_B_OF 15, WIN_C_OF 16, HEAD_UF 23 (nvdisplay), SD3_BUCKET_WALK_DONE 24, DSC_OBUF_UF 26, DSC_RBUF_UF 27, DSC_BBUF_UF 28,
DSC_TO_UF 29 (`dc.h`). NVIDIA's downstream `dc_reg.h` names more bits: H_BLANK 3, SPI_BUSY 7, SSF 13, GPIO_0/1/2 18-20,
HC_UF 23 (cursor underflow on the legacy controller), WIN_D_UF 24 (SMARTDIM on nvdisplay) and WIN_T_UF 25.

STATUS is write-1-to-clear. ENABLE turns the source on and MASK routes it to the interrupt line. TYPE and POLARITY take one bit
per source with the same layout. Neither mainline nor the downstream header defines what their two values mean (edge or level,
high or low): the headers give the field names only. What the drivers write:

- mainline (`dc.c`), legacy controller: TYPE = POLARITY = the window A-C underflow and overflow bits;
- mainline, nvdisplay: TYPE = the four DSC underflow bits (DSC_TO_UF, DSC_BBUF_UF, DSC_RBUF_UF, DSC_OBUF_UF); POLARITY = those
  four plus SD3_BUCKET_WALK_DONE, HEAD_UF, MSF, REG_TMOUT, REGION_CRC, V_PULSE2, V_PULSE3, VBLANK and FRAME_END;
- downstream Tegra210 `tegra_dc_init` (`oe4t-linux-tegra-4.9/nvidia/drivers/video/tegra/dc/dc.c`): TYPE = 0x00004700 (bits 8, 9,
  10 and 14: windows A-C underflow and window A overflow); POLARITY = windows A-C overflow, windows A-C underflow, WIN_D_UF,
  WIN_T_UF and HC_UF; then MEM_HIGH_PRIORITY = 0x00202020 and MEM_HIGH_PRIORITY_TIMER = 0x00010101; ENABLE = FRAME_END |
  V_BLANK | every underflow bit (plus MSF in one-shot mode); MASK = every underflow bit; STATE_ACCESS = WRITE_MUX_ASSEMBLY |
  READ_MUX_ASSEMBLY.

Copy the values of the driver for the same controller (downstream on Tegra20-210, mainline on nvdisplay). On the legacy controller
both drivers give the underflow sources TYPE = 1 and POLARITY = 1 and leave frame end and blanking at 0; mainline on nvdisplay sets
POLARITY = 1 for frame end and blanking too but TYPE = 1 only for the DSC underflows. So the meaning of either value cannot be
derived from the drivers alone; section 19 lists the hardware test.

### 5.5 SOR

Full table: [Tegra.DisplayRegisters.md](Tegra.DisplayRegisters.md), section "SOR". The SOR register map is the same on Tegra124 to
Tegra194 except for these registers, which move:

| Register | Tegra124/132/210 | Tegra186 | Tegra194 |
|---|---|---|---|
| HEAD_STATE0..5 (+pipe) | 0x05, 0x07, 0x09, 0x0b, 0x0d, 0x0f | 0x151, 0x154, 0x157, 0x15a, 0x15d, 0x160 | 0x151, 0x155, 0x159, 0x15d, 0x161, 0x165 |
| PLL0..PLL3 | 0x17-0x1a | 0x163-0x166 | 0x169-0x16c |
| DP_PADCTL0 / DP_PADCTL2 | 0x5c / 0x73 | 0x168 / 0x16a | 0x16e / 0x16f |

Each HEAD_STATEn register has one copy per head (`+pipe`, word stride 1). Downstream (`sor_regs.h`, `sor_regs_t19x.h`) names the
pad-control words DP_PADCTL(i) = base + i (base 0x5c, 0x168, 0x16e) and adds PLL4 right after PLL3 (0x167 on Tegra186, 0x16d on
Tegra194; on Tegra194 bit 0 is MACROPLL_LOCK_READY). Mainline's DP_PADCTL2 is base + 2 on Tegra186 (0x16a) but base + 1 on
Tegra194 (0x16f); the two sources disagree on which word that is for Tegra194, and mainline is the one this document follows.

SOR_DP_PADCTL0 lane bits:

- PD_TXD: named bits PD_TXD_2 = bit 0, PD_TXD_1 = bit 1, PD_TXD_0 = bit 2, PD_TXD_3 = bit 3. The polarity is inverted relative
  to the name: NVIDIA's downstream `sor_regs.h` defines each PD_TXD_n with YES = 0 (lane powered down) and NO = 1, so **1 = lane
  powered**. That is why the lane sequencer code sets the bits of the lanes in use before a power-up sequence and clears them all
  before a power-down (section 12.11).
- Named versus numbered bits: the driver also uses a numbered form PD_TXD(x) = bit x, indexed by the physical pad lane from
  lane_map. The downstream driver (`sor.c`, `tegra_sor_get_pd_tx_bitmap`) instead sets the **named** bit PD_TXD_{xbar[i]} for each
  logical lane i. Both give the same bits: on the chips whose lane map is 2, 1, 0, 3 the named bit k sits at bit lane_map[k], and
  on Tegra210 (identity lane map) the crossbar default 2, 1, 0, 3 does the same remapping. The named order therefore encodes the
  pad-to-lane wiring of the default crossbar.
- CM_TXD(n) = bit 4+n: lane precharge (common-mode).
- Downstream `sor_regs.h` names the rest of DP_PADCTL0: SPARE bits 31:25, VCO_2X bit 24, PAD_CAL_PD bit 23 (1 = calibration
  power-down), TX_PU_ENABLE bit 22, REG_CTRL bits 21:20, VCMMODE bits 19:16 (0 tristate, 1 test mux, 2 weak pull-down, 4 strong
  pull-down), TX_PU value bits 15:8 (the downstream driver uses 0x10 for RBR/HBR and 0x20 for HBR2). It names bits 7:4 COMODE_TXD
  with the same crossed order as PD_TXD (bit 4 pairs with DP lane 2, bit 5 with lane 1, bit 6 with lane 0, bit 7 with lane 3).
  DP_PADCTL0 is at 0x16e on Tegra194 (downstream `sor_regs_t19x.h`, as mainline).

SOR PLL fields (downstream `sor_regs.h`; Tegra124/210 offsets, Tegra186+ as in the table above; Tegra.DisplayRegisters.md has the
mainline names):

| Register | Bits | Field | Values |
|---|---|---|---|
| PLL0 | 27:24 | ICHPMP (charge pump current) | |
| PLL0 | 19:16 | FILTER (loop filter) | |
| PLL0 | 13:12 | TXREG_LEVEL | V25 0, V15 1, V35 2, V45 3 |
| PLL0 | 11:8 | VCOCAP | |
| PLL0 | 7:6 | PLLREG_LEVEL | as TXREG_LEVEL |
| PLL0 | 5 | PULLDOWN | 1 = enable |
| PLL0 | 4 | RESISTORSEL | 0 = internal, 1 = external |
| PLL0 | 2 | VCOPD | 1 = VCO powered down |
| PLL0 | 0 | PWR | 1 = PLL off |
| PLL1 | 29 | COHERENTMODE | |
| PLL1 | 25:24 | LVDSCM | |
| PLL1 | 23:20 | LOADADJ | |
| PLL1 | 15 | TERM_COMPOUT (read-only) | termination comparator output |
| PLL1 | 12:9 | TMDS_TERMADJ | OHM500 = 8 |
| PLL1 | 8 | TMDS_TERM | 1 = termination on |
| PLL1 | 4:0 | TMDS_IOCURRENT | |
| PLL2 | 31:28 | MDIV | |
| PLL2 | 27:26 | CLKGEN_MODE | LVDS 0, DP_TMDS 1 |
| PLL2 | 25 | AUX9 (LVDSEN) | 0 = allow, 1 = override |
| PLL2 | 24 | AUX8 (SEQ_PLLCAPPD_ENFORCE) | |
| PLL2 | 23 | AUX7 (PORT_POWERDOWN) | |
| PLL2 | 22 | AUX6 (BANDGAP_POWERDOWN) | |
| PLL2 | 19 | AUX3 (ROTATE) | |
| PLL2 | 18 | AUX2 | 0 = override power-down, 1 = allow power-down |
| PLL2 | 17 | AUX1 (SEQ_PLLCAPPD) | 0 = allow, 1 = override |
| PLL2 | 16 | AUX0 (SEQ_PLL_PULLDOWN) | 0 = allow, 1 = override |
| PLL2 | 15:8 | NDIV | |
| PLL2 | 7:4 | PDIV (the header also defines PDIV_MODE with mask bits 5:4 but a shift constant of 2; the driver uses only PDIV) | |
| PLL2 | 0 | DCIR_PLL_RESET | 0 = override, 1 = allow |
| PLL3 | 31:28 | BG_TEMP_COEFF | |
| PLL3 | 27:24 | BG_VREF_LEVEL | |
| PLL3 | 14 | PLL_BYPASS | 1 = enable |
| PLL3 | 13 | PLLVDD_MODE | 0 = 1.8 V, 1 = 3.3 V |
| PLL4 (0x167 on Tegra186, 0x16d on Tegra194 per downstream `sor_regs_t19x.h`) | 21 | LOCKDET | the HDMI 2.0 path polls it for 1 |

Other downstream names: DP_MISC1_OVERRIDE at 0x16d on Tegra186 and 0x173 on Tegra194 (`sor_regs_t19x.h`): ENABLE bit 0,
CNTL_TRIGGER bit 31 (write 1, reads 0 when done); DP_MISC1_BIT6 the next word (0x16e / 0x174), value 1 sets MISC1 bit 6. The
downstream `dp.c` uses them to signal colorimetry through a VSC SDP: poll CNTL_TRIGGER for 0 (100 us steps), write 1 to
DP_MISC1_BIT6, write CNTL_TRIGGER | ENABLE, then enable the generic infoframe in DP_AUDIO_CTRL; to undo, write CNTL_TRIGGER alone.
CSTM (0x1b) has ROTDAT 30:28, ROTCLK 27:24, PLLDIV 21, LVDS_EN 16, LINKACTB 15, LINKACTA 14. The analogue meaning of the numeric fields (current per ICHPMP step, filter values, regulator voltages
of the level codes beyond their names) is not given by any source; program them only with the values the sequences in sections
12.11 and 12.14 use.

Per-SoC SOR constants:

| SoC | LVDS | HDMI | DP | Audio | HDCP | nvdisplay | lane map (lane 0..3 -> register byte) | xbar default |
|---|---|---|---|---|---|---|---|---|
| tegra124, tegra132 | yes | no | yes | no | no | no | 2, 1, 0, 3 | 0, 1, 2, 3, 4 |
| tegra210 "sor" | no | no | yes | no | no | no | 0, 1, 2, 3 | 2, 1, 0, 3, 4 |
| tegra210 "sor1" | no | yes | yes | yes | yes | no | 0, 1, 2, 3 | 2, 1, 0, 3, 4 |
| tegra186 | no | yes | yes | yes | yes | yes | 2, 1, 0, 3 | 0, 1, 2, 3, 4 |
| tegra194 | no | yes | yes | yes | yes | yes | 2, 1, 0, 3 | 2, 1, 0, 3, 4 |

The device tree property `nvidia,xbar-cfg` (5 cells) overrides the crossbar default. Drive tables: voltage swing and pre-emphasis
use the Tegra124 tables on Tegra124/210, the Tegra124 swing with the Tegra132 pre-emphasis on Tegra132, and the Tegra186 tables on
Tegra186/194; post cursor and TX pull-up use the Tegra124 tables everywhere ([Tegra.Tables.md](Tegra.Tables.md)).

SOR index: on nvdisplay chips from the `nvidia,interface` property (0-3); otherwise 0 for the SOR without audio ("sor") and 1 for
the SOR with audio ("sor1").

### 5.6 HDMI (Tegra20-124), DSI, DPAUX

Full tables in [Tegra.DisplayRegisters.md](Tegra.DisplayRegisters.md). Notable fields used by the sequences below:

- HDMI_NV_PDISP_SOR_AUDIO_HDA_CODEC_SCRATCH0 (0x0ba) and SOR_AUDIO_HDA_CODEC_SCRATCH0 (0x10a): VALID bit 30, FMT bits 15:0 (an HDA
  stream format word: bit 15 non-PCM, bit 14 base 44.1 kHz, bits 13:11 multiplier-1, bits 10:8 divider-1, bits 6:4 bits per sample
  code, bits 3:0 channels-1).
- HDMI_NV_PDISP_INT_STATUS/MASK/ENABLE (0x0cc-0x0ce) and SOR_INT_STATUS/MASK/ENABLE (0x11c-0x11e): CODEC_SCRATCH0 bit 0,
  CODEC_SCRATCH1 bit 1, CODEC_CP_REQUEST bit 2 (SOR).
- SOR_HDMI_AUDIO_N (0x13c): LOOKUP bit 28, RESET bit 20, value in the low bits. SOR_HDMI2_CTRL (0x13e): SCRAMBLE bit 0,
  CLOCK_MODE_DIV_BY_4 bit 1.

### 5.7 MIPI pad calibration (`tegra114-mipi.c`, word offsets)

| Word | Register | Fields |
|---|---|---|
| 0x00 | MIPI_CAL_CTRL | NOISE_FILTER bits 29:26, PRESCALE bits 25:24, CLKEN_OVR bit 4, START bit 0 |
| 0x02 | MIPI_CAL_STATUS | DONE bit 16, ACTIVE bit 0 |
| 0x05-0x0a | MIPI_CAL_CONFIG_CSIA..CSIF | SELECT bit 21, HSPDOS bits 20:16, HSPUOS bits 12:8, TERMOS bits 4:0 |
| 0x0e-0x11 | MIPI_CAL_CONFIG_DSIA..DSID | as CSI |
| 0x16 | MIPI_CAL_BIAS_PAD_CFG0 | PDVCLAMP bit 1, E_VCLAMP_REF bit 0 |
| 0x17 | MIPI_CAL_BIAS_PAD_CFG1 | DRV_DN_REF bits 18:16, DRV_UP_REF bits 10:8 |
| 0x18 | MIPI_CAL_BIAS_PAD_CFG2 | VCLAMP bits 18:16, VAUXP bits 6:4, PDVREG bit 1 |
| 0x19-0x1d | MIPI_CAL_CONFIG_CSIAB_CLK, CSICD_CLK, CSIE_CLK, DSIA_CLK, DSIB_CLK (also DSIC/DSID clock pads on Tegra210) | SELECT bit 21, HSCLKPDOSD bits 12:8, HSCLKPUOSD bits 4:0 |

### 5.8 Falcon engine registers (VIC, NVDEC, NVJPG)

Byte offsets in the engine's aperture (`falcon.h`, `vic.h`, `riscv.h`). See [Falcon.md](Falcon.md) for the Falcon core itself.

| Offset | Register | Fields |
|---|---|---|
| 0x0030 | THI_STREAMID0 (VIC) | stream ID for the Falcon's own accesses |
| 0x0034 | THI_STREAMID1 (VIC) | stream ID for the engine's data accesses |
| 0x0040 | UCLASS_METHOD_OFFSET | method offset >> 2 |
| 0x0044 | UCLASS_METHOD_DATA | method data (writing executes the method) |
| 0x1010 | FALCON_IRQMSET | WDTMR bit 1, HALT bit 4, EXTERR bit 5, SWGEN0 bit 6, SWGEN1 bit 7, EXT bits 15:8 |
| 0x101c | FALCON_IRQDEST | HALT bit 4, EXTERR bit 5, SWGEN0 bit 6, SWGEN1 bit 7, EXT bits 15:8 |
| 0x1048 | FALCON_ITFEN | CTXEN bit 0, MTHDEN bit 1 |
| 0x104c | FALCON_IDLESTATE | 0 = idle |
| 0x1094 | FALCON_DEBUGINFO | firmware handshake word |
| 0x1100 | FALCON_CPUCTL | STARTCPU bit 1 |
| 0x1104 | FALCON_BOOTVEC | |
| 0x110c | FALCON_DMACTL | DMEM_SCRUBBING bit 1, IMEM_SCRUBBING bit 2 |
| 0x1110 | FALCON_DMATRFBASE | DMA base address >> 8 |
| 0x1114 | FALCON_DMATRFMOFFS | IMEM/DMEM offset |
| 0x1118 | FALCON_DMATRFCMD | FULL bit 0, IDLE bit 1, IMEM bit 4, SIZE bits 10:8 (6 = 256 bytes), DMACTX bits 14:12 |
| 0x111c | FALCON_DMATRFFBOFFS | offset from DMATRFBASE |
| 0x16d0 | NV_PVIC_MISC_PRI_VIC_CG (VIC) | IDLE_CG_DLY_CNT bits 5:0, IDLE_CG_EN bit 6, WAKEUP_DLY_CNT bits 19:16 |
| 0x071c | VIC_SET_FCE_UCODE_SIZE (method) | |
| 0x072c | VIC_SET_FCE_UCODE_OFFSET (method) | |
| 0x1780 / 0x1784 | RISCV_BOOT_VECTOR_LO / HI | |
| 0x1788 | RISCV_CPUCTL | STARTCPU bit 0, ACTIVE_STAT bit 7 |
| 0x1a68 | RISCV_BCR_CTRL | CORE_SELECT_RISCV bit 4 |
| 0x2044 | VIC_TFBIF_TRANSCFG (0x2244 on Tegra264) | ATT(i, v) = v << 4i; ATT values SID_HW 0, SID_PHY 1, SID_FALCON 2 |
| 0x2c44 | NVDEC_TFBIF_TRANSCFG | as VIC |

RISC-V boot-ROM registers (NVDEC on Tegra234, `riscv.c`):

| Offset | Register | Fields |
|---|---|---|
| 0x4388 | RISCV_CPUCTL | STARTCPU bit 0 |
| 0x465c | RISCV_BR_RETCODE | RESULT bits 1:0 (3 = PASS) |
| 0x4668 | RISCV_BCR_CTRL | CORE_SELECT_RISCV bit 4 |
| 0x466c | RISCV_BCR_DMACFG | TARGET bits 1:0 (0 = LOCAL_FB), LOCK bit 31 |
| 0x4670 / 0x4674 | BCR_DMAADDR_PKCPARAM_LO / HI | manifest address >> 8 |
| 0x4678 / 0x467c | BCR_DMAADDR_FMCCODE_LO / HI | code address >> 8 |
| 0x4680 / 0x4684 | BCR_DMAADDR_FMCDATA_LO / HI | data address >> 8 |
| 0x4694 | RISCV_BCR_DMACFG_SEC | GSCID from bit 16; the driver writes 1 |

The GSCID field width is not published: mainline and NVIDIA's nv-oot `riscv.c` shift without a mask, and the published RISC-V
register manual for the same boot-ROM block (open-gpu-kernel-modules `hopper/gh100/dev_riscv_pri.h`) defines BCR_DMACFG,
the PKCPARAM, FMCCODE and FMCDATA address pairs (high halves 12 bits wide, bits 11:0) and BCR_DMACFG's POINTER_WALKING bit 28,
but not DMACFG_SEC. Writing only the value 1 (as both drivers do) needs no width.

Engine power, clock gating and activity monitor registers (NVIDIA nv-oot `drivers/gpu/drm/tegra/nvdec.c`, `vic.h`, `nvenc.c`,
`nvjpg.c`, `ofa.c`; mainline does not program them):

| Engine | TFBIF_TRANSCFG | ACTMON_ACTIVE_MASK | ACTMON_ACTIVE_BORPS | ACTMON_ACTIVE_WEIGHT |
|---|---|---|---|---|
| VIC | 0x2044 | 0x204c | 0x2050 | 0x2054 |
| NVDEC | 0x2c44 | 0x2c4c | 0x2c50 | 0x2c54 |
| NVENC | 0x1844 | 0x184c | 0x1850 | 0x1854 |
| NVJPG | 0x1444 | 0x144c | 0x1450 | 0x1454 |
| OFA | 0x1444 | 0x144c | 0x1450 | 0x1454 |

ACTIVE_MASK bits: STARVED 0, STALLED 1, DELAYED 2 (the driver sets all three); ACTIVE_BORPS: ACTIVE bit 7. WEIGHT takes the
activity-monitor weight that host1x's actmon computes from the engine clock rate. On the RISC-V NVDEC (Tegra234) these registers
are owned by the firmware: the driver sends them as firmware methods through UCLASS_METHOD_OFFSET/DATA instead, with method
words 0xC9 (weight), 0xCA (mask) and 0xCB (BORPS).

NVDEC on Tegra234 (nv-oot `nvdec.c`): power gating PG 0x2314 (DEEP_ELPG_EN bit 18; the driver writes PG1 0x2318 = 0xff00a725,
then PG = DEEP_ELPG_EN | 9 << 20 | 2 << 27), clock gating CG2..CG12 at 0x2328, 0x232c, 0x2950-0x2970 with the values 0x00000000,
0xfc800000, 0xffffffc0, 0x00000040, 0x04004000, 0xfc000000, 0x00000000, 0x80000000, 0xfffffb00, 0xfff80000, 0xffffff80 in that
order, CG_SLCG_CTRL 0x297c (clear IDLE_SLCG_DIS bit 9), RISCV_CG 0x4398 (SLCG bit 0, CORE_SLCG bit 1, both set). OFA on Tegra234
needs its safety RAM initialised before boot: write 1 to SAFETY_RAM_INIT_REQ 0x3320 and poll SAFETY_RAM_INIT_DONE 0x3324 for 1
(nv-oot `ofa.c`). TRANSCFG is written as ATT(1, SID_FALCON) | ATT(0, SID_HW), and THI_STREAMID0 gets the engine's own stream ID
(nv-oot `util.c`, as mainline).

### 5.9 Integrated GPU registers

The GPU's BAR0 layout is that of the matching discrete GPU ([NVE0Kepler.md](NVE0Kepler.md), [MaxwellPascal.md](MaxwellPascal.md)).
Tegra-specific registers:

GPCPLL (base 0x137000):

| Offset | Register | Fields |
|---|---|---|
| +0x000 | GPCPLL_CFG | ENABLE bit 0, IDDQ bit 1, SYNC_MODE bit 2 (GM20B), LOCK_DET_OFF bit 4, LOCK bit 17 (read-only) |
| +0x004 | GPCPLL_COEFF | M bits 7:0, N bits 15:8, PL bits 21:16 |
| +0x00c | GPCPLL_CFG2 | SDM_DIN bits 7:0, SDM_DIN_NEW bits 22:8 (GM20B), SETUP2 bits from 16, PLL_STEPA bits 31:24 |
| +0x010 | GPCPLL_DVFS0 (GM20B) | DFS_COEFF bits 6:0, DFS_DET_MAX bits 14:8 |
| +0x014 | GPCPLL_DVFS1 (GM20B) | DFS_EXT_DET bits 6:0, DFS_EXT_STRB bit 7, DFS_EXT_CAL bits 14:8, DFS_EXT_SEL bit 15, DFS_CTRL bits 27:16, EN_SDM bit 28, EN_DFS bit 29, EN_DFS_CAL bit 30, DFS_CAL_DONE bit 31 |
| +0x018 | GPCPLL_CFG3 | VCO_CTRL bits 8:0 (GM20B), PLL_STEPB bits 23:16, DFS_TESTOUT bits 30:24 (GM20B) |
| +0x01c | GPCPLL_NDIV_SLOWDOWN | NDIV_LO bits 7:0, NDIV_MID bits 15:8, STEP_SIZE_LO2MID bits from 16, SLOWDOWN_USING_PLL bit 22, EN_DYNRAMP bit 31 |
| +0x100 | SEL_VCO | GPC2CLK_OUT bit 0 (1 = VCO, 0 = bypass) |
| +0x250 | GPC2CLK_OUT | SDIV14 bit 31 (INDIV4 mode), VCODIV bits 13:8 (0 = /1, 2 = /2), BYPDIV bits 5:0 (0x3c = /31) |
| +0x340 | BYPASSCTRL_SYS (GM20B) | GPCPLL bypass select bit 0 |

Broadcast GPC PLL registers (base 0x132800): GPC_BCAST_NDIV_SLOWDOWN_DEBUG at +0xa0 (DYNRAMP_DONE_SYNCED bit 24); GPC_BCAST_GPCPLL_DVFS2
at +0x20 (DFS_EXT_STROBE bit 16, low 7 bits = DFS_EXT_CAL).

GPC2CLK_OUT init value: SDIV14 = 1 (bit 31), VCODIV = 0 (/1), BYPDIV = 0x3c (/31): 0x8000003c.

PMU idle counters (GK20A devfreq; `pmu/gk20a.c`):

| Offset | Register | Use |
|---|---|---|
| 0x10a504 + 16n | PERF_IDLE_MASK(n) | counter 0 (total) mask: none; counter 4 (busy): GR 0x1 \| CE2 0x200000 |
| 0x10a508 + 16n | PERF_IDLE_COUNT(n) | count bits 30:0; write bit 31 to reset |
| 0x10a50c + 16n | PERF_IDLE_CTRL(n) | VALUE bits 1:0 (2 = BUSY, 3 = ALWAYS), FILTER bit 2 (0) |
| 0x10a8a0 + 4n | PERF_IDLE_THRESHOLD(n) | 0x7fffffff for the total counter |
| 0x10a9e8 | PERF_IDLE_INTR | write 0 |
| 0x10a9ec | PERF_IDLE_INTR_STATUS | bit 0; write 1 to clear |

Fuse (`clk/gm20b.c`): FUSE_RESERVED_CALIB0 at fuse offset 0x204: INTERCEPT_FRAC bits 3:0, INTERCEPT_INT bits 13:4, SLOPE_FRAC
bits 23:14, SLOPE_INT bits 29:24, FUSE_REV bits 31:30 (0 = not fused).

## 6. Access patterns

### 6.1 Display register commit (legacy)

1. Write the shadow registers.
2. Write `planes << 8 | GENERAL_UPDATE` to DC_CMD_STATE_CONTROL, where `planes` is the OR of WIN_A_ACT_REQ << window index (so the
   value lands on WIN_x_UPDATE); read it back to post the write.
3. Write `planes | GENERAL_ACT_REQ`; read back.
4. The hardware applies the shadow state at the next frame start and clears the ACT_REQ bits.

A full-head commit is `GENERAL_ACT_REQ << 8` then `GENERAL_ACT_REQ`. The cursor uses window index 6 in this formula (WIN_A_ACT_REQ
<< 6 = CURSOR_ACT_REQ), reached the same way.

### 6.2 Display hub commit (nvdisplay)

- Window update: write `COMMON_UPDATE | WIN_A_UPDATE << window` to DC_CMD_STATE_CONTROL and poll until those bits read 0 (sleep 100-400
  µs between reads, give up after 1 s). Then the same with `COMMON_ACTREQ | WIN_A_ACT_REQ << window`.
- Hub update: clear LATENCY_EVENT (bit 3) in DC_CMD_IHUB_COMMON_MISC_CTL (0x068); write DC_DISP_IHUB_COMMON_DISPLAY_FETCH_METER (0x451)
  = CURS_SLOTS(1) (bits 15:8) | WGRP_SLOTS(1) (bits 7:0); write COMMON_UPDATE, read back; write COMMON_ACTREQ, read back.

### 6.3 SOR state update

SOR head and protocol state is double buffered through SOR_STATE0: write 0, then UPDATE (1), then 0 ("state update"). SUPER_STATE
uses SOR_SUPER_STATE0 the same way ("super update"). Attach and detach (section 12.6) go through these.

### 6.4 Syncpoints

- Read a syncpoint: read SYNCPT(id). The hardware value only moves forward; software keeps a "max" (expected) value per syncpoint.
- CPU increment: write `1 << (id % 32)` to SYNCPT_CPU_INCR(id / 32).
- A value has been reached when `(int32)(current - threshold) >= 0` (the 32-bit difference has bit 31 clear), so wrap-around is
  handled.
- Syncpoint 0 is reserved and never handed out. On HW01/02 syncpoints 26 and 27 are reserved for DC0/DC1 vblank until the DCs are
  reset at init, and are then released (`26 + pipe`).

### 6.5 Falcon method calls

Write the method offset divided by 4 to UCLASS_METHOD_OFFSET (0x40), then the data to UCLASS_METHOD_DATA (0x44). Then wait for idle
(section 7.5).

### 6.6 Pad calibration through MIPI_CAL

DSI and CSI pads share the MIPI calibration block; requests from several clients must be serialised (section 7.6).

## 7. Initialization

### 7.1 host1x

1. Enable the "host1x" clock; deassert the "mc" and "host1x" resets. On Tegra186 the resets are never asserted (boot firmware
   brings host1x out of reset).
2. HW08+: fill the VM tables (stream ID 0xff, class ID 0xff, MMIO 0x1 for each entry). HW06+: write the stream-ID override table
   (section 4.1) when the device is the hypervisor (has the hypervisor aperture).
3. HW01-05: write IP_BUSY_TIMEOUT = 0, CTXSW_TIMEOUT_CFG = 0xff, USEC_CLK = ceil(host1x clock Hz / 1 000 000).
4. HW08+: for each syncpoint, SYNCPT_INTR_DEST(id) = (id / 64) mod (number of syncpoint interrupt lines), spreading the syncpoints
   over the interrupt lines.
5. Disable every syncpoint threshold interrupt (write 0xffffffff to each INT_DISABLE word) and clear every INT_STATUS word.
6. Restore syncpoints (at init and after resume). For each syncpoint the OS owns: HW06+ unassign it (SYNCPT_CH_APP = CH(0x3f),
   so no channel may increment it until it is reassigned), then write SYNCPT from the saved copy (values only increase). Then
   write each SYNCPT_BASE. HW06+ with the hypervisor aperture: SYNCPT_PROT_EN = CH_EN.
7. Request the syncpoint interrupt line(s).
8. At **every job submission**, under the channel's submit lock: HW06+ write SMMU_STREAMID; set the channel's bit in
   CH_KERNEL_FILTER_GBUFFER (HW06+, only with the hypervisor aperture) or CHANNELCTRL.KERNEL_FILTER_GBUFFER (HW04/05); HW06+
   SYNCPT_CH_APP(job syncpoint) = CH(channel). Then begin CDMA (section 10.3) and push the job.

The device tree may restrict the OS to a range of channels and syncpoints: `nvidia,channels = <first count>` and
`nvidia,syncpoints = <first count>`. Without them the OS uses all of them (`dev.c`). Under a hypervisor this is how the guest's
share is described.

Runtime suspend: stop interrupts, save syncpoints, assert reset (not on Tegra186), wait 1-2 ms, disable the clock. Resume: clock on,
deassert reset, VM tables, restore syncpoints, start interrupts.

### 7.2 Display controller (legacy)

Probe: Tegra114-210 DCs sit in a PMC power partition (DIS for DC0, DISB for DC1). Power-up sequence (the PMC "powergate sequence"):
enable the clock, assert reset, remove the partition clamp, deassert reset. Without a power partition: enable the clock, deassert
the "dc" reset. Tegra20 DCs are "coupled": DC1 must be powered with DC0 (`coupled_pm`).

CRTC enable (one head; the order is significant):

1. Choose the DC clock parent and rate (section 12.6) and set them.
2. Resume the DC (clock on, reset deasserted, partition on).
3. If the head has a syncpoint: DC_CMD_GENERAL_INCR_SYNCPT_CNTRL = SYNCPT_CNTRL_NO_STALL (bit 8); DC_CMD_CONT_SYNCPT_VSYNC = enable
   | syncpoint id, where enable is bit 8 (legacy) or bit 31 (nvdisplay). The DC then increments that syncpoint at every vsync.
4. Interrupts, legacy: INT_TYPE = INT_POLARITY = WIN_A/B/C_UF | WIN_A/B/C_OF. DISP_MEM_HIGH_PRIORITY = CURSOR_THRESHOLD(0) |
   WINDOW_A/B/C_THRESHOLD(0x20); DISP_MEM_HIGH_PRIORITY_TIMER = CURSOR_THRESHOLD(0) | WINDOW_A/B/C_THRESHOLD(1). The driver builds this
   value with the THRESHOLD field macros (bits 25:24, 22:16, 14:8, 7:0); the value 1 lands in bits 16, 8 and 0, the low bits of the
   DELAY fields, so each window delay is 1 and the cursor delay 0. INT_ENABLE = VBLANK | WIN_A/B/C_UF | WIN_A/B/C_OF; INT_MASK =
   WIN_A/B/C_UF | WIN_A/B/C_OF. nvdisplay: INT_TYPE = DSC_TO_UF | DSC_BBUF_UF | DSC_RBUF_UF | DSC_OBUF_UF; INT_POLARITY = those |
   SD3_BUCKET_WALK_DONE | HEAD_UF | MSF | REG_TMOUT | REGION_CRC | V_PULSE2 | V_PULSE3 | VBLANK | FRAME_END; INT_ENABLE =
   SD3_BUCKET_WALK_DONE | HEAD_UF | VBLANK | FRAME_END; INT_MASK = HEAD_UF | REG_TMOUT | FRAME_END; DC_CMD_STATE_ACCESS = READ_MUX.
5. Background: DC_DISP_BLEND_BACKGROUND_COLOR = 0 where supported (Tegra124+), otherwise DC_DISP_BORDER_COLOR = 0.
6. Legacy: DC_DISP_DISP_CLOCK_CONTROL = SHIFT_CLK_DIVIDER(div) (bits 7:0) | PIXEL_CLK_DIVIDER_PCD1 (0). The pixel clock is
   `dc_clock * 2 / (div + 2)`, so div = 0 means "pixel clock = DC clock" and the outputs compute div (section 12).
7. Timings (legacy only first: DISP_TIMING_OPTIONS = 0; REF_TO_SYNC = 1 << 16 | 1):
   - SYNC_WIDTH = (vsync_end - vsync_start) << 16 | (hsync_end - hsync_start)
   - BACK_PORCH = (vtotal - vsync_end) << 16 | (htotal - hsync_end)
   - FRONT_PORCH = (vsync_start - vdisplay) << 16 | (hsync_start - hdisplay)
   - ACTIVE = vdisplay << 16 | hdisplay
8. Where interlacing is supported: clear INTERLACE_ENABLE in DC_DISP_INTERLACE_CONTROL.
9. DC_CMD_DISPLAY_COMMAND: DISP_CTRL_MODE = C_DISPLAY (bits 6:5 = 1, continuous display).
10. Legacy: DC_CMD_DISPLAY_POWER_CONTROL |= PW0-PW4 | PM0 | PM1 (pin and PWM power).
11. nvdisplay: DC_COM_RG_UNDERFLOW = UNDERFLOW_MODE_RED | UNDERFLOW_REPORT_ENABLE (underflowing pixels are shown red).
12. RGB output only: DC_DISP_SHIFT_CLOCK_OPTIONS = SC0_H_QUALIFIER_NONE | SC1_H_QUALIFIER_NONE.
13. Commit (section 6.1). Then the output's own enable runs (section 12).

CRTC disable: if DISP_CTRL_MODE read through the active copy is not 0 (STOP), clear DISP_CTRL_MODE and commit, then poll the
active copy every 1-2 ms for up to 100 ms until it reads 0. For RGB, clear PW0-PW4, PM0, PM1. Then suspend: assert reset, power the
partition off, disable the clock.

### 7.3 Display hub (Tegra186/194)

1. Runtime resume: enable "disp", "dsc" (Tegra186), "hub" and each head clock in that order, then deassert the "misc" reset.
2. Each window group `n` has reset "wgrpN"; deassert it on first use and keep a use count. The window group's parent DC is fixed:
   group 0 -> DC0, groups 1-2 -> DC1, groups 3-5 -> DC2 (the DC powers the group). Window `n` is in group `n`.
3. Window assignment: read DC_WIN_CORE_WINDOWGROUP_SET_CONTROL (logical word 0x702) of the window; OWNER is bits 3:0, 0xf =
   unowned. If it is owned by another head, the assignment fails (busy). Write OWNER = head index.
4. Window setup after assignment:
   1. DC_WIN_CORE_IHUB_LINEBUF_CONFIG |= MODE_FOUR_LINES.
   2. DC_WIN_CORE_IHUB_WGRP_FETCH_METER = SLOTS(1).
   3. DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLA: clear LATENCY_CTL_MODE_ENABLE.
   4. DC_WIN_CORE_IHUB_WGRP_LATENCY_CTLB |= WATERMARK_MASK (maximum watermark).
   5. DC_WIN_CORE_PRECOMP_WGRP_PIPE_METER = PIPE_METER_INT(0) | PIPE_METER_FRAC(0).
   6. DC_WIN_CORE_IHUB_WGRP_POOL_CONFIG = MEMPOOL_ENTRIES(0x331).
   7. DC_WIN_CORE_IHUB_THREAD_GROUP: THREAD_NUM = window index, THREAD_GROUP_ENABLE.
   8. Scaler coefficients: for ratio 0..2, row 0..15, column 0..3, write COEFF_INDEX(index) | COEFF_DATA(coeffs[index]) to
      DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_COEFF (0x70f; COEFF_INDEX bits 22:15), index = ratio*64 + row*4 + column
      ([Tegra.Tables.md](Tegra.Tables.md)).
   9. Window update and activate (section 6.2).
5. Release: write OWNER = 0xf.

Runtime suspend: assert "misc", disable head clocks, "hub", "dsc", "disp" in reverse order.

### 7.4 Engines on host1x (gr2d, gr3d)

gr2d: enable the clock; deassert "mc" then "2d". Suspend asserts only the "mc" reset: resetting the 2D engine while it is idle
hangs the command processor, and the HEG power domain resets 2D when it powers down. gr3d: enable clocks; deassert "mc", "3d" (and
"mc2", "3d2" on Tegra30); with power domains, power "3d0"/"3d1" first. Suspend: assert the resets, wait 10-20 µs, disable the clocks.
Both register a channel and their class(es) with host1x.

### 7.5 Falcon engines (VIC, NVDEC, NVJPG)

Load (once per firmware, section 8.2), then on every resume:

1. VIC: enable the clock; wait 10-20 µs; deassert the reset; wait 10-20 µs. NVJPG: the same with a 20-30 µs first wait.
   NVDEC: enable its clocks ("nvdec"; Tegra234 also "fuse" and "tsec_pka") and wait 10-20 µs. The NVDEC driver does not touch a
   reset on the Falcon path; on Tegra234 it pulses the reset during the RISC-V boot (section 8.4).
2. Before boot, on engines with stream IDs (Tegra186+) when the device has one: TRANSCFG = ATT(1, SID_FALCON) | ATT(0, SID_HW), then
   THI_STREAMID0 = THI_STREAMID1 = the engine's stream ID. TRANSCFG sits at 0x2044 for VIC on Tegra186-234, 0x2244 for VIC on
   Tegra264, and 0x2c44 for NVDEC.
3. VIC only, on every chip: NV_PVIC_MISC_PRI_VIC_CG (0x16d0) = IDLE_CG_DLY_CNT(4) | IDLE_CG_EN | WAKEUP_DLY_CNT(4).
4. Boot (section 8.3 or 8.4).

Suspend: stop the host1x channel (wait for its queue to drain). VIC: assert the reset, wait 2-4 ms, disable the clock. NVDEC:
disable the clocks.

VIC context isolation (per-context memory, section 17.2) is available only with stream IDs. Tegra264 always has it. On the other
chips it is available only when the firmware has no separate FCE (FCE data offset 0 or 0xa5a5a5a5), because the kernel-loaded FCE
of older firmware lives in the shared firmware mapping.

### 7.6 MIPI calibration

Power-up (on first client): clear PDVCLAMP in BIAS_PAD_CFG0 and set E_VCLAMP_REF where the SoC needs it; then clear PDVREG in
BIAS_PAD_CFG2. Power-down (last client): set PDVREG, then clear E_VCLAMP_REF and set PDVCLAMP.

Calibration of a set of pads:

1. BIAS_PAD_CFG1 = DRV_DN_REF(pad_drive_down_ref) | DRV_UP_REF(pad_drive_up_ref).
2. BIAS_PAD_CFG2: VCLAMP = pad_vclamp_level, VAUXP = pad_vauxp_level.
3. For each pad of the SoC: the data CONFIG register = SELECT | HSPDOS(hspdos) | HSPUOS(hspuos) | TERMOS(termos) if the pad is
   requested, else 0; where the SoC has clock-lane registers, the pad's clock CONFIG = SELECT | HSCLKPDOSD(hsclkpdos) |
   HSCLKPUOSD(hsclkpuos) if requested, else 0.
4. CTRL: NOISE_FILTER = 0xa, PRESCALE = 0x2, CLKEN_OVR set per SoC.
5. Clear STATUS by writing back the value read.
6. Set CTRL.START.
7. Wait 75-80 µs, then poll STATUS every 50 µs for up to 250 ms until ACTIVE = 0 and DONE = 1.

| SoC | clock-lane regs | CLKEN_OVR | needs VCLAMP_REF | DRV_DN | DRV_UP | VCLAMP | VAUXP | HSPDOS | HSPUOS | TERMOS | HSCLKPDOS | HSCLKPUOS |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| tegra114 | no | 1 | 1 | 2 | 0 | 0 | 0 | 0 | 4 | 5 | 0 | 4 |
| tegra124 | yes | 1 | 1 | 2 | 0 | 0 | 0 | 0 | 0 | 0 | 1 | 2 |
| tegra132 | yes | 0 | 0 | 0 | 3 | 0 | 0 | 0 | 0 | 0 | 3 | 2 |
| tegra210 | yes | 1 | 0 | 0 | 3 | 1 | 1 | 0 | 2 | 0 | 0 | 2 |

Pads: Tegra114 CSIA-E, DSIA-D (no clock registers). Tegra124/132: CSIA and CSIB (clock CSIAB_CLK), CSIC and CSID (CSICD_CLK), CSIE
(CSIE_CLK), DSIA (DSIA_CLK), DSIB (DSIB_CLK). Tegra210: CSIA-F (no clock), DSIA-D (DSIA-D_CLK).

### 7.7 Integrated GPU

1. Enable "vdd" (GK20A, GM20B); enable the "gpu" clock, then "ref" (GM20B), then "pwr" and set "pwr" to 204 MHz; wait 10 µs.
2. Without a PM domain: assert the "gpu" reset; wait 10 µs; remove the PMC clamp of the 3D power partition (POWERGATE_3D); wait 10
   µs; deassert the reset; wait 10 µs. With a PM domain, the domain does this.
3. If the "gpu" clock rate is 0, set it to its maximum.
4. Set the DMA mask to `iommu_bit` bits. If an IOMMU domain is available, attach a paging domain; the IOMMU page size is the CPU page
   size if supported, else the smallest supported size above it; the GPU address space allocator manages (1 << iommu_bit) >> pgshift
   pages.
5. Read speedo and speedo id from the fuses. The GPU is not CPU-cache-coherent (`cpu_coherent = false`).
6. Continue as for a discrete GPU of the family, with the Tegra-specific units of section 7.8.

Power-down: disable the clocks; wait 10 µs; disable "vdd".

### 7.8 Integrated GPU units

nouveau unit lists (`engine/device/base.c`):

| Chip | Units |
|---|---|
| GK20A (0xea) | bar gk20a, bus gf100, clk gk20a, fb gk20a, fuse gf100, imem gk20a, ltc gk104, mc gk20a, mmu gk20a, pmu gk20a, privring gk20a, timer gk20a, top gk104, volt gk20a; ce (mask 0x4) gk104; dma gf119; fifo gk20a; gr gk20a; sw gf100 |
| GM20B (0x12b) | acr gm20b, bar gm20b, bus gf100, clk gm20b, fb gm20b, fuse gm107, imem gk20a, ltc gm200, mc gk20a, mmu gm20b, pmu gm20b, privring gk20a, timer gk20a, top gk104, volt gm20b; ce (0x4) gm200; dma gf119; fifo gm200; gr gm20b; sw gf100 |
| GP10B (0x13b) | acr gp10b, bar gm20b, bus gf100, fault gp10b, fb gp10b, fuse gm107, imem gk20a, ltc gp10b, mc gp10b, mmu gp10b, pmu gp10b, privring gp10b, timer gk20a, top gk104; ce (0x1) gp100; dma gf119; fifo gp100; gr gp10b; sw gf100 |

privring (GK20A, also GM20B) init:

1. 0x137250: clear bits 5:0.
2. 0x000200: clear bit 5, wait 20 µs, set bit 5 (pulse the priv ring reset in PMC_ENABLE).
3. 0x12004c = 4; 0x122204 = 2 and read it back; 0x122354 = 0x800; 0x128328 = 0x800; 0x124320 = 0x800.

privring interrupt: if 0x120058 & 7, re-run init. Then 0x12004c |= 2 and poll 0x12004c & 0x3f until clear (2 s).

mc: GP10B init writes 0x000200 = 0xffffffff (enable every unit) and 0x00020c = 0xffffffff (enable every ELPG unit).

ltc: GP10B init writes 0x17e27c, 0x17e000 and 0x100800 with the number of LTCs, and 0x160000 = stream ID << 2 (the L2's SMMU stream
ID). NVIDIA's nvgpu names the register LTC_LTCA_G_AXI_PCTRL (`include/nvgpu/hw/gp10b/hw_ltc_gp10b.h`) with an 8-bit USER_SID
field in bits 9:2, and writes the GPU's stream ID there at L2 init (`common/ltc/ltc_gp10b.c`): it is the stream ID that the L2
puts on its AXI requests to memory, so the shift is the field position. Mask the ID to 8 bits.

fault: GP10B has one replayable fault buffer of 32-byte entries (class MAXWELL_FAULT_BUFFER_A).

gr: section 11.4. PMU, ACR: section 8.5.

## 8. Firmware

### 8.1 Firmware files

| Engine | Files (under `/lib/firmware/`) | Engine version |
|---|---|---|
| VIC Tegra124 | nvidia/tegra124/vic03_ucode.bin | 0x40 |
| VIC Tegra210 | nvidia/tegra210/vic04_ucode.bin | 0x21 |
| VIC Tegra186 | nvidia/tegra186/vic04_ucode.bin | 0x18 |
| VIC Tegra194 | nvidia/tegra194/vic.bin | 0x19 |
| VIC Tegra234 | nvidia/tegra234/vic.bin | 0x23 |
| VIC Tegra264 | nvidia/tegra264/vic.bin and vic.bin.desc (RISC-V descriptor) | 0x264 |
| NVDEC Tegra210/186/194 | nvidia/tegra210/nvdec.bin, nvidia/tegra186/nvdec.bin, nvidia/tegra194/nvdec.bin | 0x21, 0x18, 0x19 |
| NVDEC Tegra234 | RISC-V images loaded by the boot loader into an MC carveout (no file is loaded by the driver) | 0x23 |
| NVJPG Tegra210 | nvidia/tegra210/nvjpg.bin | 0x21 |
| GK20A gr | nvidia/gk20a/fecs_inst.bin, fecs_data.bin, gpccs_inst.bin, gpccs_data.bin, sw_nonctx.bin, sw_ctx.bin, sw_bundle_init.bin, sw_method_init.bin | |
| GM20B | nvidia/gm20b/acr/bl.bin, acr/ucode_load.bin; gr/fecs_bl.bin, fecs_inst.bin, fecs_data.bin, fecs_sig.bin, gpccs_inst.bin, gpccs_data.bin, sw_*.bin; pmu/desc.bin, image.bin, sig.bin | |
| GP10B | as GM20B under nvidia/gp10b/, plus gr/gpccs_bl.bin and gr/gpccs_sig.bin | |

### 8.2 Falcon engine image format (`falcon.c`)

All fields are little-endian u32. The file starts with a **bin header**:

| Word | Field |
|---|---|
| 0 | magic: 0x10de or 0x10fe |
| 1 | version: 1 |
| 2 | size of the file in bytes |
| 3 | os_header_offset |
| 4 | os_data_offset (start of the code and data payload) |
| 5 | os_size |

At `os_header_offset` the **OS header**: code_offset, code_size, data_offset, data_size (u32 each), relative to os_data_offset.

VIC reads two more words just past the bin header: the FCE header offset at word 6 and the FCE data offset at word 7. Both are
byte offsets from the **start of the image**, not from os_data_offset. The FCE size is the u32 at image + FCE header offset + 8
(`vic.c`). A FCE data offset of 0 or 0xa5a5a5a5 marks firmware without a separate FCE (newer firmware).

Load: copy the whole file into a DMA buffer (contiguous, IOVA reachable by the engine), and keep it for the engine's lifetime.

**RISC-V descriptor** (`<name>.desc`, Tegra264 VIC): 74 reserved u32 words, then data_offset, data_size, code_offset, code_size
(u32 each).

### 8.3 Falcon boot (`falcon.c`)

1. Poll DMACTL every 10 µs for up to 10 ms until DMEM_SCRUBBING and IMEM_SCRUBBING are 0. Write DMACTL = 0.
2. DMATRFBASE = (image IOVA + os_data_offset) >> 8.
3. Data: for offset 0 to data_size in 256-byte steps: wait until DMATRFCMD.FULL = 0 (poll 10 µs, 100 ms timeout); DMATRFMOFFS =
   offset; DMATRFFBOFFS = data_offset + offset; DMATRFCMD = SIZE_256B (6 << 8) | DMACTX(1).
4. Code: the same with DMATRFFBOFFS = code_offset + offset and DMATRFCMD = SIZE_256B | DMACTX(1) | IMEM (bit 4).
5. Wait until DMATRFCMD.IDLE = 1 (10 µs, 100 ms).
6. IRQMSET = EXT(0xff) | SWGEN1 | SWGEN0 | EXTERR | HALT | WDTMR; IRQDEST = EXT(0xff) | SWGEN1 | SWGEN0 | EXTERR | HALT.
7. ITFEN = MTHDEN | CTXEN.
8. BOOTVEC = 0; CPUCTL = STARTCPU.
9. Wait idle: poll IDLESTATE every 10 µs for up to 100 ms until 0.

VIC (Falcon) after boot: if the firmware has a FCE, call method VIC_SET_FCE_UCODE_SIZE (0x71c) with the FCE size and
VIC_SET_FCE_UCODE_OFFSET (0x72c) with (image IOVA + FCE data offset) >> 8, then wait idle.

### 8.4 RISC-V boot

Tegra264 VIC (direct start): FALCON_DEBUGINFO = 0xabcd1234; RISCV_BCR_CTRL = CORE_SELECT_RISCV; BOOT_VECTOR_HI = 0; BOOT_VECTOR_LO =
0x100000; RISCV_CPUCTL = STARTCPU; poll DEBUGINFO every 1 ms for up to 2 s until it reads 0 (the firmware clears it when ready).
Wait idle uses RISCV_CPUCTL.ACTIVE_STAT instead of IDLESTATE.

Tegra234 NVDEC (boot ROM, `riscv.c`): the firmware lives in MC carveout 1 (placed there by the boot loader); the device tree gives the
offsets `nvidia,bl-manifest-offset`, `nvidia,bl-code-offset`, `nvidia,bl-data-offset`, `nvidia,os-manifest-offset`,
`nvidia,os-code-offset`, `nvidia,os-data-offset`; all six zero is an error. Acquire the exclusive "nvdec" reset. Run the steps
below with the boot loader descriptor, pulse the reset (assert then deassert), and run them again with the OS descriptor. Then
release the reset. Nothing resets the engine before the boot loader runs:

1. FALCON_DEBUGINFO = 0xabcd1234.
2. RISCV_BCR_CTRL = CORE_SELECT_RISCV.
3. PKCPARAM (manifest), FMCCODE, FMCDATA LO/HI = (carveout base + offset) >> 8, split in 32-bit halves.
4. RISCV_BCR_DMACFG_SEC = GSCID(1).
5. RISCV_BCR_DMACFG = TARGET_LOCAL_FB | LOCK.
6. RISCV_CPUCTL = STARTCPU.
7. Poll RISCV_BR_RETCODE every 10 µs for up to 100 ms until RESULT = 3 (PASS).
8. Poll DEBUGINFO every 10 µs for up to 100 ms until 0.

### 8.5 Integrated GPU firmware

**gr netlist files** (GK20A; also the `sw_*` files of GM20B/GP10B):

- av list (sw_nonctx, sw_bundle_init): array of {u32 addr, u32 data}, 8 bytes each.
- aiv list (sw_ctx): array of {u32 addr, u32 index, u32 data}, 12 bytes each.
- method av list (sw_method_init): {u32 addr, u32 data} where class = addr & 0xffff and the method offset = (addr & 0xffff0000) >> 14;
  at most 16 distinct classes.
- fecs_inst, fecs_data, gpccs_inst, gpccs_data: raw Falcon code and data (see [Falcon.md](Falcon.md) and
  [MaxwellPascal.Firmware.md](MaxwellPascal.Firmware.md)).

**GM20B/GP10B secure boot.** The GR Falcons (FECS, GPCCS) and the PMU must be loaded by the ACR (access controlled region) HS
ucode into the WPR (write-protected region), which the Tegra boot loader has carved out of system memory:

1. Read the WPR: write 0x100cd4 = 2 and read 0x100cd4: WPR start = (value & 0xffffff00) << 8. Write 3 and read: WPR end =
   ((value & 0xffffff00) << 8) + 0x20000. The ACR image ("ucode blob") must fit inside.
2. Build the LS images (FECS, GPCCS, PMU) with their signatures into the blob, as for discrete Maxwell
   ([MaxwellPascal.md](MaxwellPascal.md)).
3. Load acr/bl.bin (HS boot loader) on the PMU Falcon with a descriptor: ctx_dma = VIRT, code DMA base = address >> 8, non-secure
   code offset and size, secure code offset and size, data DMA base and size. The ACR descriptor in ucode_load.bin points its
   ucode blob base and size at the WPR.
4. Run; the ACR copies and verifies the LS images.

**PMU (GM20B, GP10B)**: pmu/desc.bin (descriptor), image.bin, sig.bin. Boot: write `nv_pmu_args` with secure_mode = 1 at the end
of DMEM (DMEM size - sizeof(args)), and the loader config: dma_idx, code DMA base, total size, load size, entry point, data DMA base
and size, overlay DMA base, argc = 1, argv = DMEM size - sizeof(args), plus the high address words. Then start.

PMU message protocol (GM20B/GP10B, through the PMU queues):

1. The PMU sends an INIT message (unit 0x07, type 0) with queue_info[5] = {u16 size, u16 offset, u8 index}: queue 0 = HPQ (command,
   high priority), 1 = LPQ (command, low priority), 4 = MSGQ (messages to the host).
2. The host sends ACR (unit 0x0a) INIT_WPR_REGION (command 0x00) {region_id = 1, wpr_offset = 0}; the reply carries error_code.
3. For each LS Falcon to reset and boot: BOOTSTRAP_FALCON (command 0x01) {flags = 0 (reset), falcon_id}, 1 s timeout per reply.
   GP10B: BOOTSTRAP_MULTIPLE_FALCONS (command 0x03) {u8 cmd_type, u32 flags, u32 falcon_mask, u32 use_va_mask, u64 wpr virtual
   base (lo, hi)}. The WPR virtual base is used only for the falcons whose bit is set in use_va_mask. NVIDIA's nvgpu sends the
   same command with use_va_mask = 0 and the WPR base 0 (`gp10b/pmu_gp10b.c`, `gp10b_pmu_load_multiple_falcons`; layout in
   `include/nvgpu/pmuif/gpmuif_acr.h`), and flags 0 (RESET_YES; 1 = RESET_NO), so zero is the documented value. It sends the
   command only after the PMU has acknowledged INIT_WPR_REGION.

GK20A has no PMU firmware; its PMU is used only for the idle counters (section 15.6).

## 9. Memory management

### 9.1 Address spaces

- Every engine, the DC and host1x itself reach memory through the SoC memory controller (MC). From Tegra30 to Tegra210 the MC has an
  SMMU with one address space per "swgroup"; from Tegra186 it is an ARM SMMU (MMU-500) that selects the context by **stream ID**.
  Tegra20 has a GART (a 32 MiB remapping window), which the host1x driver does not use.
- Tegra DRM puts all its clients (DCs, gr2d, gr3d, VIC, ...) in one shared IOMMU domain when an IOMMU is available. The usable
  range is the domain aperture masked to the host1x DMA mask. The top 64 MiB of that range is a **carveout** reserved for internal
  allocations made by the kernel (allocated with an IOVA allocator, page granularity); GEM objects use the range below it.
- Without an IOMMU, buffers must be physically contiguous (CMA) and within the DMA mask of every device that uses them.
- Engines on Tegra186+ that support context isolation get per-process **memory contexts**: host1x "context devices", each with its
  own stream ID from the device tree `iommu-map`, so each process's buffers are mapped in a separate SMMU context. The submit sequence
  switches the engine's stream ID per job (section 10.6). Without a context, the engine uses its own stream ID ("fallback"), or
  TEGRA_STREAM_ID_BYPASS (0x7f) if it has none.

### 9.2 Surface layouts

| Layout | Used by | Description |
|---|---|---|
| Pitch (linear) | all | rows at `pitch` bytes. DC pitch alignment: 8 bytes on Tegra20/30, 64 bytes on Tegra114+ (`pitch_align`) |
| Tegra tiled (`DRM_FORMAT_MOD_NVIDIA_TEGRA_TILED`) | Tegra20, 30, 114 (gr2d, gr3d, DC) | 16 x 16-byte tiles (16 bytes wide, 16 rows) |
| Block linear (`16BX2_BLOCK(h)`) | Tegra124+ (DC, VIC, GPU) | NVIDIA GOB-based layout: GOBs of 64 bytes x 8 rows, stacked in blocks of 2^h GOBs vertically, h = 0..5 |
| Sector layout | Tegra194 (`supports_sector_layout`) | block linear with the GPU's sector swizzle (as opposed to the "Tegra" sector order); selected by address bit 39 |

Block linear and its GOB layout are described in [MaxwellPascal.md](MaxwellPascal.md) (kind tables) and the shared modifier
encoding in section 17.4.

**Address bit 39.** On Tegra194, the memory controller interprets bit 39 of a 40-bit address as "this surface uses the GPU sector
layout". The DC sets it in DC_WINBUF_START_ADDR_HI for framebuffers with the SECTOR_LAYOUT modifier bit, and the submit path sets it
in relocated addresses whose buffer has the DRM_TEGRA_SUBMIT_RELOC_SECTOR_LAYOUT flag.

### 9.3 Display memory access

The DC fetches each window from DC_WINBUF_START_ADDR (+_U, +_V for planar YUV; nvdisplay adds the _HI registers). The legacy DC takes
32-bit addresses on Tegra20-114 and 34-bit (with the HI registers) from Tegra124. The cursor address is shifted right by 10 (1 KiB
aligned) into DC_DISP_CURSOR_START_ADDR bits 21:0, with the high bits in DC_DISP_CURSOR_START_ADDR_HI. The nvdisplay output LUT is a
DMA buffer of 1025 entries of 64 bits at DC_DISP_COREPVT_HEAD_SET_OUTPUT_LUT_BASE/_HI (section 12.4).

### 9.4 Integrated GPU memory

- The GPU has no VRAM. nouveau's instance memory (gk20a imem, used by all three chips) allocates its objects in system memory and
  maps them write-combined for the CPU. CPU writes are followed by a write barrier; the GPU L2 must be flushed and invalidated
  around CPU access to objects the GPU caches (the LTC flush is described in [MemoryAndFifo.md](MemoryAndFifo.md)). CPU mappings of
  instance objects are cached and recycled least-recently-used once more than 1 MiB is mapped.
- With an IOMMU, instance memory is built from individual pages mapped contiguously into the GPU's IOMMU address space, and the GPU
  address used in page tables and instance blocks has bit `iommu_bit` set (bit 34 on GK20A/GM20B, bit 36 on GP10B). The GPU's MMU
  sends accesses with that bit through the SMMU; addresses without it are physical.
- Without an IOMMU, instance memory is DMA-coherent contiguous memory (write-combined, weak ordering).
- GPU MMU: GK20A uses the GK104-style two-level page tables with 40-bit addresses, small pages 4 KiB and big pages 128 KiB (fb big
  page shift 17); page table entries use only the "non-coherent system memory" aperture (target 0 is not used). GM20B uses the GM200
  VMM (64 or 128 KiB big pages). GP10B uses the GP100 five-level layout with 47-bit addresses (nouveau option `GP100MmuLayout`,
  default on). See [MemoryAndFifo.md](MemoryAndFifo.md).
- GM20B and GP10B fb init uses the GM200 sequence and needs the sysmem flush page (a page of system memory whose address goes to the
  FB's flush register; [MemoryAndFifo.md](MemoryAndFifo.md)).
- BAR1 is mapped uncached on Tegra (the bar unit uses an uncached I/O mapping).

## 10. Command submission

### 10.1 Command words (`hw/opcodes.h`)

Every command word has the opcode in bits 31:28.

| Opcode | Name | Encoding | Meaning |
|---|---|---|---|
| 0 | SETCLASS | offset bits 27:16, class bits 15:6, mask bits 5:0 | select class; then write the following words to `offset + i` for each set bit i of mask |
| 1 | INCR | offset 27:16, count 15:0 | write `count` following words to offset, offset+1, ... |
| 2 | NONINCR | offset 27:16, count 15:0 | write `count` following words to the same offset |
| 3 | MASK | offset 27:16, mask 15:0 | write following words to offset + i for each set bit i |
| 4 | IMM | offset 27:16, data 15:0 | write the 16-bit immediate to offset |
| 5 | RESTART | address >> 4 in bits 27:0 | continue fetching at that push buffer position |
| 6 | GATHER | offset 27:16, insert bit 15, incr bit 14, count 13:0; next word = address | fetch `count` words from the address; with insert, write them as data to `offset` (incrementing with incr) instead of executing them |
| 7 | SETSTRMID | bits 21:0 | set the engine's stream ID: write the payload (SETPYLD) to the engine register at word offset `value` (HW06+) |
| 8 | SETAPPID | bits 7:0 | application ID (HW06+, unused by the reference) |
| 9 | SETPYLD | bits 15:0 | payload for the following wide opcode |
| 0xa | INCR_W | offset 21:0; count from the payload | wide INCR (HW06+) |
| 0xb | NONINCR_W | offset 21:0; count from the payload | wide NONINCR |
| 0xc | GATHER_W | count 13:0; next words: address low, address high | 64-bit gather (HW06+) |
| 0xd | RESTART_W | offset in words in 27:0 (from the start of the push buffer); next word 0 | wide restart |
| 0xe | EXTEND | subop 27:24 (0 = ACQUIRE_MLOCK, 1 = RELEASE_MLOCK), value 7:0 | acquire or release MLOCK `value` |

NOP is NONINCR with offset 0 and count 0 (0x20000000). On HW06+ the submit path uses the engine's class number as the MLOCK index
(MLOCK 1 for the host class).

### 10.2 Push buffer

- 511 slots of 8 bytes (two words) = 4088 bytes, followed by one more word containing RESTART(0); the DMA END pointer is size + 4, so
  the fetcher always reaches the RESTART and wraps to the start.
- Commands are pushed as pairs (one slot) or as four words (two slots, "wide"). A four-word push must not straddle the end: when fewer
  than 16 bytes remain, fill each remaining slot with the pair (0x50000000 = RESTART(0), 0xdead0000) so the fetcher wraps before the
  wide command.
- The driver keeps a "fence" (the position below which slots are free) from the GET pointer of completed jobs.
- To publish work, write the new position to DMAPUT.

### 10.3 CDMA start, stop and recovery

Start (once per channel):

1. DMACTRL = DMASTOP.
2. DMASTART (and _HI on HW06+) = push buffer bus address. DMAPUT = current position, DMAPUT_HI = 0 (HW06+). DMAEND (and _HI) =
   size + 4. DMAPUT, DMAGET and DMAEND are byte offsets from DMASTART, not addresses: the push buffer position `pos` (0..4088) is
   written as is.
3. DMACTRL = DMASTOP | DMAGETRST | DMAINITGET (load GET from PUT, i.e. GET = PUT).
4. DMACTRL = 0 (run).

Flush (publish new work): if the position moved since the last flush, DMAPUT = position.

Stop: wait until all jobs of the channel completed, then DMACTRL = DMASTOP.

Freeze (on timeout): set the channel's CMDPROC_STOP bit (HW01-05 in the sync block bit per channel; HW06+ the channel register = 1),
DMACTRL = DMASTOP, then teardown (HW01-05 CH_TEARDOWN bit; HW06+ TEARDOWN = 1).

Resume at GET offset `g`: clear CMDPROC_STOP; then

1. DMACTRL = DMASTOP.
2. DMASTART (and _HI) as at start; DMAEND (and _HI) = size + 4.
3. DMAPUT = g.
4. DMACTRL = DMASTOP | DMAGETRST | DMAINITGET (GET = g).
5. DMACTRL = DMASTOP again.
6. DMAPUT = the current position.
7. DMACTRL = 0.

Timeout handling (default job timeout 10 s from user space; section 17):

1. Stop the command processor of the channel.
2. Read the job's syncpoint. If it reached the job's end value, the job finished late: clear CMDPROC_STOP and continue.
3. Otherwise freeze the channel. HW08+ (when the common aperture exists): release the engine's MLOCK by writing **0** to its
   common-region MLOCK register (section 5.2). (Tegra186/194 do not enforce MLOCKs by default.)
4. Find the first job in the queue whose end value the syncpoint has not reached (the hung job). The restart point is the next
   queued job's first GET offset, or the last flushed position if no job follows. Then take **one** of two branches:
   - **Legacy SUBMIT jobs** (the old ioctl sets "syncpoint recovery"): increment the syncpoint from the CPU by `end - current`
     increments, so the waiters are released, and clear the job's timeout. Later jobs run unchanged.
   - **CHANNEL_SUBMIT jobs**: mark the syncpoint **locked** (later submissions on it fail until the user frees it) and mark the hung
     job cancelled. Then overwrite the push buffer slots of each later queued job on the same syncpoint:
     - wide-gather chips (HW06+): the first slot is RESTART_W to the start of the slot after that job, with word 0 =
       (0xd << 28) | next_slot*2 and word 1 = 0. The other slots get 0x1bad0000 in both words.
     - older chips: 0x1bad0000 in both words of every slot. This is an INCR of 0 words to offset 0xbad, a no-op that is easy to
       spot in a dump.
     The hung job's own slots are not overwritten: the restart point already skips it. Its syncpoint is not incremented.
5. Resume at the restart point.

### 10.4 Waits

- HW02+: `SETCLASS(host1x, LOAD_SYNCPT_PAYLOAD_32 (0x4e), mask 0b101)`, threshold, syncpoint id, NOP: writes the payload and then
  WAIT_SYNCPT_32 (0x50 = 0x4e + 2), which stalls the channel until the syncpoint reaches the threshold.
- HW01: `SETCLASS(host1x, WAIT_SYNCPT (0x08), mask 1)`, then `id << 24 | threshold` (24-bit threshold).
- A relative wait (threshold relative to the job's own syncpoint start value) is turned into an absolute value before pushing.

### 10.5 Submit sequence, HW01-HW05

1. If the job must be serialised: `SETCLASS(host1x, WAIT_SYNCPT, 1)`, `WAIT_SYNCPT(id, current max)`.
2. If the syncpoint has a base: `SETCLASS(host1x, LOAD_SYNCPT_BASE, 1)`, `BASE_INDX(base) | VALUE(current max)`.
3. `SETCLASS(class)`, NOP.
4. For each command: a wait (section 10.4, followed by SETCLASS(next class) and NOP), or `GATHER(words)` + 32-bit address.
5. The job's increments come from the command stream (INCR_SYNCPT writes in the gathers). The expected end value is the old max plus
   the job's declared increment count.

### 10.6 Submit sequence, HW06+

1. Pre-fences, emitted only when the job's **first** command is an absolute (non-relative) wait: `ACQUIRE_MLOCK(1)`,
   `SETCLASS(host1x)`, `SETPYLD(0)`, `SETSTRMID(0x1fffff)` (an invalid stream ID), then every leading absolute wait up to the first
   command that is not one, then NOP, `RELEASE_MLOCK(1)`. Otherwise the job starts at step 2 with all its commands.
2. `ACQUIRE_MLOCK(class)`, `SETCLASS(class)`, `SETPYLD(0)`, `SETSTRMID(engine stream-ID register offset / 4)`: the engine runs with
   stream ID 0 until the job's own is set.
3. `NONINCR(INCR_SYNCPT, 1)`, `INDX(syncpt) | COND(4)`; then a wait for that value: the engine is idle.
4. `SETCLASS(class)`, `SETPYLD(stream_id)`, `SETSTRMID(engine stream-ID register offset / 4)`, NOP: switch the engine to the job's
   memory context stream ID (or the fallback).
5. The gathers: `GATHER_W(words)`, address low, address high, NOP when the address is above 4 GiB, else `GATHER(words)`, address. The
   in-job waits are pushed as in section 10.4 followed by step 4's SETCLASS sequence.
6. `NONINCR(INCR_SYNCPT, 1)`, `INDX(syncpt) | COND(4)`; a wait for it.
7. NOP, `RELEASE_MLOCK(class)`.

Before the job: write the channel's SMMU_STREAMID (the host1x device's own stream ID, or 0x7f), enable the gather filter, and assign
the job's syncpoint to the channel (SYNCPT_CH_APP).

### 10.7 Gather filter and firewall

- **Gather filter** (a hardware feature): with the channel's KERNEL_FILTER_GBUFFER bit set, command words fetched from gathers
  may not use the opcodes that are meant only for the kernel's push buffer. Control bits: HW04 channel register CHANNELCTRL
  (0x98) bit 2, KERNEL_FILTER_GBUFFER (downstream `hw_host1x04_channel.h`; HW02 has CHANNELCTRL at the same offset without that
  field); HW05/HW06 a bitmap with one bit per channel at 0x2020 (downstream `hw_host1x5_channel.h`, `hw_host1x6_channel.h`, the
  same register as the hypervisor CH_KERNEL_FILTER_GBUFFER of section 5.2). The patch that enabled it ("gpu:
  host1x: Enable gather filter", 2017, Tegra124 and later; dri-devel/lkml thread of August-September 2017) describes it as
  blocking kernel-reserved commands in gathers. In its review the Tegra TRM was quoted as saying that a filtered command raises
  an "invalid Gbuffer command" interrupt; the author answered that this interrupt is **disabled by default** and that a job
  stopped by the filter is caught by the normal job timeout (so mainline handles no such interrupt). Which opcodes count as
  kernel-only is not written down in any available source. From what the kernel push buffer uses and user gathers never need,
  the candidates are SETSTRMID and SETAPPID, ACQUIRE/RELEASE_MLOCK (EXTEND), GATHER, RESTART and the wide forms (an inference).
  The software firewalls (below) do not reject exactly this set: the host1x firewall rejects GATHER, RESTART, the wide forms and
  SETSTRMID but passes EXTEND; the Tegra DRM firewall rejects all of them. Section 19 lists the test that would settle it.
- There are two software firewalls, and they differ:
  - **host1x firewall** (`host1x/job.c`, Kconfig TEGRA_HOST1X_FIREWALL, default on): used for every legacy SUBMIT job (the
    new CHANNEL_SUBMIT path skips it), with or without an IOMMU. It copies the gathers into a kernel buffer and checks every
    word. Allowed opcodes: SETCLASS, INCR, NONINCR, MASK (0-3), IMM (4) and EXTEND (0xe); anything else is rejected. A
    SETCLASS must select the job's class (or a class the client accepts). Every data word written to an address register must
    have a relocation at exactly that word, with shift 0, consumed in order, so the value is a validated buffer address.
    Address registers: the gr2d and gr3d lists in section 11, and host-class offset 0x2b.
  - **Tegra DRM firewall** (`drm/tegra/firewall.c`, CHANNEL_SUBMIT path, always run on GATHER_UPTR data): also accepts SETPYLD
    (9), INCR_W (0xa) and NONINCR_W (0xb). The wide forms need an earlier SETPYLD for their count and use a 22-bit offset. IMM to
    an address register is rejected. A word written to an address register is accepted only when it falls inside one of the
    job's mapped buffers, at IOVA..IOVA end. EXTEND, GATHER, RESTART and SETSTRMID/SETAPPID are rejected here. A single
    GATHER_UPTR may hold at most 16383 words.

### 10.8 Relocations and limits (user-space interface side)

- A relocation patches gather word `gather_offset_words` with `(buffer IOVA + target_offset) >> shift`, ORing bit 39 for
  SECTOR_LAYOUT. The offset must be inside the gather data.
- One GATHER_UPTR command may carry at most 16383 words (the GATHER count field is 14 bits); the total gather data may not
  overflow; at least one gather is required. Arrays copied from user space (bufs, cmds) are limited to 16 KiB each.

## 11. Rendering and compute state

### 11.1 gr2d (Tegra20-114)

Address registers (word offsets in class GR2D/GR2D_SB; a value written there is a memory address and needs a relocation):
UA 0x1a, VA 0x1b, PAT 0x26, DSTA 0x2b, DSTB 0x2c, DSTC 0x2d, SRCA 0x31, SRCB 0x32, PATBASE 0x47, SRC_SB 0x48, DSTA_SB 0x49,
DSTB_SB 0x4a, UA_SB 0x4b, VA_SB 0x4c. The class has 0x4d registers.

The register set, the operation trigger, solid fill, copy with raster operation and direction, rotation, and the stretch-blit
(SB) class with its scaler and colour conversion are described in [Tegra.Gr2dGr3d.md](Tegra.Gr2dGr3d.md), from the grate and
opentegra projects. Note the naming difference: grate and opentegra call 0x2b DSTBA and 0x31 SRCBA, mainline DSTA and SRCA.

### 11.2 gr3d (Tegra20-114)

Address registers: IDX_ATTRIBUTE(n) = 0x100 + 2n (n = 0..15, attribute base addresses), INDEX_BASE 0x121, QR ZTAG 0x415, CTAG
0x417, CZ 0x419, TEX_ADDR(n) = 0x710 + n (16), DW_MEMORY_OUTPUT_ADDRESS 0x904, SURFADDR(n) = 0xe00 + n (16 render targets),
SPILLSURFADDR 0xe2a, SURFOVERADDR(n) = 0xe30 + n (16), SAMP01(n) = 0xe50 + n (16), SAMP23(n) = 0xe60 + n (16). The class has 0xe88
registers.

The pipeline state (vertex fetch, draw, viewport, depth/stencil, textures, render targets) and the shader formats (the vertex
processor ISA, the vertex-to-fragment linker program, and the PSEQ, MFU, TEX, ALU and DW fragment streams with their FP20 and FX10
number formats) are described in [Tegra.Gr2dGr3d.md](Tegra.Gr2dGr3d.md), from the grate project's reverse-engineered register
database and documents. Those descriptions are reverse-engineered; the open questions they carry are listed there and in
section 19.

### 11.3 VIC, NVDEC, NVJPG

These engines take firmware-defined methods through host1x class writes: user space writes the method's byte offset >> 2 to the
engine's UCLASS_METHOD_OFFSET (class word 0x10) and the value to UCLASS_METHOD_DATA (0x11), normally with one INCR of count 2.
Buffer addresses are written as IOVA >> 8 (the relocation shift is 8). The method sets, the order of a job, and the VIC
configuration and NVDEC/NVJPG picture-setup structures (every field with its offset) are in
[Tegra.VideoEngines.md](Tegra.VideoEngines.md), from NVIDIA's published class headers (open-gpu-doc) checked against the programs
that run them on Tegra (vaapi-tegra-driver, host1x uapi-test), and the VIC 3.0-4.2 structures from libdrm's Tegra tests.

### 11.4 Integrated GPU graphics

The graphics engines are those of GK104-class Kepler, GM200-class Maxwell and GP100-class Pascal; methods, shaders and context
switching follow [NVE0Kepler.md](NVE0Kepler.md), [MaxwellPascal.md](MaxwellPascal.md) and [ShaderIsa.md](ShaderIsa.md). Classes:

| Chip | 2D | Inline to memory | 3D | Compute |
|---|---|---|---|---|
| GK20A | FERMI_TWOD_A (0x902d) | KEPLER_INLINE_TO_MEMORY_A (0xa040) | KEPLER_C (0xa297) | KEPLER_COMPUTE_A (0xa0c0) |
| GM20B | FERMI_TWOD_A | KEPLER_INLINE_TO_MEMORY_B (0xa140) | MAXWELL_B (0xb197) | MAXWELL_COMPUTE_B (0xb1c0) |
| GP10B | FERMI_TWOD_A | KEPLER_INLINE_TO_MEMORY_B | PASCAL_A (0xc097) | PASCAL_COMPUTE_A (0xc0c0) |

GK20A/GM20B graphics init (`gr/gk20a.c`, `gm20b.c`):

1. 0x40802c = 1.
2. Write every (addr, data) of sw_nonctx.
3. Wait for memory scrubbing: 0x40910c & 6 and 0x41a10c & 6 clear (2 s each).
4. Wait for GR idle. GM20B: GPC MMU init (below).
5. 0x503018 |= 1; zcull setup; ROP active FBPs (as the discrete chips).
6. 0x400500 = 0x00010001; 0x400100 = 0xffffffff; 0x40013c = 0xffffffff; 0x409c24 = 0x000f0000; 0x404000 = 0xc0000000; 0x404600 =
   0xc0000000.
7. SM exception masks: GK20A 0x419e44 = 0x001ffffe, 0x419e4c = 0x7f; GM20B 0x419e44 = 0xdffffe, 0x419e4c = 0x5.
8. 0x419d0c = 2; 0x41ac94 = (((1 << total TPCs) - 1) & 0xff) << 16; 0x400108, 0x400138, 0x400118, 0x400130, 0x40011c, 0x400134 =
   0xffffffff (enable all exception sources).
9. ZBC tables; start FECS/GPCCS (ctxctl).

GM20B GPC MMU init: without ACR, 0x100ce4 = 0xffffffff and it must read back 0xffffffff; then 0x418880 = 0x100c80 & 0xf000187f;
0x418890 = 0; 0x418894 = 0; 0x4188b0 = 0x100cc4; 0x4188b4 = 0x100cc8; 0x4188b8 = 0x100ccc; 0x4188ac = 0x100800 (copies of the FB
MMU configuration into the GPC MMU).

Golden context generation (`ctxgk20a.c`, `ctxgm20b.c`):

1. Apply sw_ctx (aiv list).
2. Save 0x404154 and write 0.
3. Attribute buffer, unknown and floorsweeping setup as GK104; zero 0x4064d0..0x4064ec (8 words); 0x405b00 = total TPCs << 8 | GPC
   count; 0x5044b0 |= 0x08000000.
4. Restore 0x404154.
5. Apply sw_method_init methods; bundle icmds (sw_bundle_init); page pool; bundle buffer.

Parameters: GK20A bundle size 0x1800, bundle min GPM fifo depth 0x62, bundle token limit 0x100, page pool 0x8000, attribute CB
0x240, alpha CB 0x648 (max x1.5). GM20B: 0x408908 = 0x410108 | 0x80000000; 0x4041c4 = TPC masks of each GPC packed at 4 bits per
GPC; SM ID configuration; bundle min GPM fifo 0x182, token limit 0x1c0, attribute CB 0x400 (max 0x600), alpha CB 0x800 (max 0xc00).
GP10B uses the GP100-style init with GPC count 1 and TPC count 2.

FIFO: GK20A uses a GK104/GK110-style FIFO (KEPLER_CHANNEL_GPFIFO_A); GM20B GM200, GP10B GP100. Copy engine mask 0x4 (GK20A, GM20B),
0x1 (GP10B).

## 12. Display

This section covers the display of Tegra20 to Tegra194. The Tegra234 and Tegra264 display (NVDisplay through the DCE) is in
[Tegra.Display234.md](Tegra.Display234.md).

### 12.1 Planes and formats

Legacy DC windows A, B, C; nvdisplay windows 0-5. Format and modifier lists per chip are in [Tegra.Tables.md](Tegra.Tables.md). The
DRM fourcc maps to DC_WIN_COLOR_DEPTH and DC_WIN_BYTE_SWAP:

| fourcc | COLOR_DEPTH | value | | fourcc | COLOR_DEPTH | value |
|---|---|---|---|---|---|---|
| ARGB4444 | B4G4R4A4 | 4 | | XRGB8888 | B8G8R8X8 | 37 |
| ARGB1555 | B5G5R5A1 | 5 | | XBGR8888 | R8G8B8X8 | 38 |
| RGB565 | B5G6R5 | 6 | | UYVY | YCbCr422 | 16 |
| RGBA5551 | A1B5G5R5 | 7 | | YUYV | YCbCr422 + BYTE_SWAP SWAP2 (1) | 16 |
| ARGB8888 | B8G8R8A8 | 12 | | YVYU | YCbCr422 + SWAP4 (2) | 16 |
| ABGR8888 | R8G8B8A8 | 13 | | VYUY | YCbCr422 + SWAP4HW (3) | 16 |
| ABGR4444 | R4G4B4A4 | 27 | | YUV420 | YCbCr420P | 18 |
| ABGR1555 | R5G5B5A | 28 | | YUV422 | YCbCr422P | 20 |
| BGRA5551 | AR5G5B5 | 29 | | YUV444 | YCbCr444P | 41 |
| XRGB1555 | B5G5R5X1 | 30 | | NV12 | YCbCr420SP | 43 |
| RGBX5551 | X1B5G5R5 | 31 | | NV21 | YCrCb420SP | 42 |
| XBGR1555 | R5G5B5X1 | 32 | | NV16 | YCbCr422SP | 45 |
| BGRX5551 | X1R5G5B5 | 33 | | NV61 | YCrCb422SP | 44 |
| BGR565 | R5G6B5 | 34 | | NV24 | YCbCr444SP | 49 |
| BGRA8888 | A8R8G8B8 | 35 | | NV42 | YCrCb444SP | 48 |
| RGBA8888 | A8B8G8R8 | 36 | | | | |

On chips with legacy blending (Tegra20-114), an opaque format with an X channel is programmed as its alpha twin so the blender's
alpha logic works: B5G5R5X1 -> B5G5R5A1, X1B5G5R5 -> A1B5G5R5, R8G8B8X8 -> R8G8B8A8, B8G8R8X8 -> B8G8R8A8; B5G6R5 stays; any other
opaque format is rejected for those chips' windows (the window is then "opaque" for the blending in 12.3).

### 12.2 Legacy window programming (Tegra20-210)

For each enabled window (`bpp` = bytes per pixel; YUV: 2 for packed, 1 for planar):

1. DC_WIN_COLOR_DEPTH = format; DC_WIN_BYTE_SWAP = swap.
2. DC_WIN_POSITION = V_POSITION(dst.y) | H_POSITION(dst.x); DC_WIN_SIZE = V_SIZE(dst.h) | H_SIZE(dst.w).
3. h_offset = src.x x bpp, v_offset = src.y; with horizontal reflection add (src.w - 1) x bpp; with vertical reflection add src.h - 1.
4. DC_WIN_PRESCALED_SIZE = V_PRESCALED_SIZE(src.h) | H_PRESCALED_SIZE(src.w x bpp).
5. DDA increments (20.12 fixed point; for planar YUV use bpp = 2 here):
   `inc = (in - 1) / max(out - 1, 1)`, clamped to 15.0 vertically and horizontally to 8.0 (bpp 2) or 4.0 (bpp 4).
   DC_WIN_DDA_INC = V_DDA_INC(v) | H_DDA_INC(h).
6. DC_WIN_H_INITIAL_DDA = fractional part of src.x in 20.12 (0 for integer sources); DC_WIN_V_INITIAL_DDA likewise.
7. DC_WIN_UV_BUF_STRIDE = 0; DC_WIN_BUF_STRIDE = 0.
8. DC_WINBUF_START_ADDR = plane 0 address; for planar: START_ADDR_U, START_ADDR_V (3 planes) and DC_WIN_LINE_STRIDE = stride[1] << 16
   | stride[0]; otherwise LINE_STRIDE = stride[0].
9. DC_WINBUF_ADDR_H_OFFSET = h_offset; DC_WINBUF_ADDR_V_OFFSET = v_offset.
10. Tiling: on chips with block linear (Tegra124+): DC_WINBUF_SURFACE_KIND = PITCH (0), TILED (1) or BLOCK (2) | BLOCK_HEIGHT(h)
    (bits 6:4). Otherwise DC_WIN_BUFFER_ADDR_MODE = LINEAR | LINEAR_UV (0) or TILE (bit 0) | TILE_UV (bit 16).
11. DC_WIN_WIN_OPTIONS = WIN_ENABLE plus:
    - YUV: CSC_ENABLE, with DC_WIN_CSC_YOF = 0x00f0, KYRGB = 0x012a, KUR = 0, KVR = 0x0198, KUG = 0x039b, KVG = 0x032f, KUB = 0x0204,
      KVB = 0 (BT.601 limited range to RGB);
    - RGB below 24 bpp: COLOR_EXPAND;
    - reflections: H_DIRECTION, V_DIRECTION;
    - horizontal scaling (src.w != dst.w, and not window A on Tegra20): H_FILTER, with DC_WIN_H_FILTER_P(0..15) = 0x00008000,
      0x3e087ce1, 0x3b117ac1, 0x591b73aa, 0x57256d9a, 0x552f668b, 0x73385e8b, 0x72435583, 0x714c4c8b, 0x70554393, 0x715e389b,
      0x71662faa, 0x536d25ba, 0x55731bca, 0x387a11d9, 0x3c7c08f1;
    - vertical scaling (src.h != dst.h, not window A on Tegra20, not window C on Tegra20): V_FILTER, with
      DC_WIN_V_FILTER_P(i) = 128 - 8i for i = 0..15.
12. Blending (12.3).
13. Commit the window (section 6.1).

Disable: clear WIN_ENABLE in DC_WIN_WIN_OPTIONS and commit.

### 12.3 Blending

**Legacy (Tegra20-114, `has_legacy_blending`).** Each window has blend registers that apply depending on which other windows overlap
it: DC_WIN_BLEND_NOKEY, DC_WIN_BLEND_1WIN (only this window), DC_WIN_BLEND_2WIN_X and _Y (this window and one other: X is the next
window in A, B, C order, Y the one after), DC_WIN_BLEND_3WIN_XY (all three). Each holds BLEND_WEIGHT0/1 (8 bits each), a colour key
select and BLEND_CONTROL (FIX = fixed weight, ALPHA = per-pixel alpha, DEPENDENT = weight 1 - the upper window's). For three windows
ordered by zpos (0 = bottom):

- NOKEY = WEIGHT1(255) | WEIGHT0(255); 1WIN = WEIGHT1(255) | WEIGHT0(255) | KEY_NONE (plus CONTROL_ALPHA if the window has alpha).
- The "background" value is WEIGHT1(0) | WEIGHT0(0) | KEY_NONE; the "foreground" value is the 1WIN value.
- Opaque window: background for 2WIN_X and 2WIN_Y gets CONTROL_DEPENDENT; for 3WIN_XY: at zpos 0 DEPENDENT if both others have alpha;
  at zpos 1 DEPENDENT.
- Window with alpha: background[i] gets DEPENDENT if the other window i has alpha and is on top; 3WIN_XY at zpos 0 DEPENDENT if both
  others have alpha; at zpos 1 CONTROL_ALPHA if an upper window with alpha exists.
- zpos 0: write background values to 2WIN_X, 2WIN_Y, 3WIN_XY. zpos 1: 2WIN_X/2WIN_Y = foreground for the window pair where this
  window is on top, background otherwise; 3WIN_XY = background. zpos 2 (top): foreground everywhere.

**New (Tegra124+ and the hub).** DC_WIN_BLEND_MATCH_SELECT = DC_WIN_BLEND_NOMATCH_SELECT = DST_ALPHA_ZERO | SRC_ALPHA_K2 |
DST_COLOR_NEG_K1_TIMES_SRC | SRC_COLOR_K1_TIMES_SRC (pre-multiplied "source over"); DC_WIN_BLEND_LAYER_CONTROL = K2(255) | K1(255) |
WINDOW_LAYER_DEPTH(255 - zpos) (smaller depth is on top).

### 12.4 nvdisplay window programming (Tegra186/194)

After assignment (section 7.3):

1. DC_WIN_CORE_ACT_CONTROL = VCOUNTER (latch on the vertical counter).
2. Blend registers as 12.3 (new).
3. Scaler taps: read DC_WINC_PRECOMP_WGRP_PIPE_CAPC: if min(src.w, dst.w) < MAX_PIXELS_5TAP444, 5 taps; otherwise read PIPE_CAPE and
   compare with MAX_PIXELS_2TAP444 for 2 taps; above both limits, reject the plane. Write the result to
   DC_WIN_WINDOWGROUP_SET_CONTROL_INPUT_SCALER (0x70e): 5 taps = H_TAPS_5 (0x20) | V_TAPS_5 (0x4), 2 taps = H_TAPS_2 (0x8) |
   V_TAPS_2 (0x1) (NVIDIA downstream `nvdisp/hw_win_nvdisp.h`, `nvdisp_win.c`; downstream writes the register only when at least
   one direction scales). The reference driver writes the 5-tap value
   unconditionally (section 16).
4. Horizontal scaling (src.w != dst.w): incr = ((src.w << 24) + dst.w / 2) / dst.w with bit 0 cleared (NFB = 24 fractional bits);
   DC_WIN_SET_INPUT_SCALER_HPHASE_INCR = incr; H_START_PHASE = (1 << 23) + incr / 2. Otherwise set INPUT_SCALER_HBYPASS.
   Vertical the same with VPHASE_INCR, V_START_PHASE, VBYPASS. Write the bypass bits to DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_USAGE.
5. DC_WINBUF_CDE_CONTROL = 0.
6. DC_WIN_COLOR_DEPTH = format; DC_WIN_PRECOMP_WGRP_PARAMS = 0.
7. DC_WIN_POSITION, DC_WIN_SIZE (destination); DC_WIN_WIN_OPTIONS = WIN_ENABLE | COLOR_EXPAND; DC_WIN_CROPPED_SIZE = V_SIZE(src.h) |
   H_SIZE(src.w).
8. Addresses (40-bit, bit 39 = sector layout on Tegra194): DC_WINBUF_START_ADDR_HI then START_ADDR; DC_WIN_PLANAR_STORAGE = PITCH(pitch)
   (pitch >> 6). Planar: START_ADDR_HI_U/START_ADDR_U, _V, DC_WIN_PLANAR_STORAGE_UV = PITCH_U | PITCH_V; otherwise those are 0.
9. DC_WIN_SET_PARAMS = CLAMP_BEFORE_BLEND | INPUT_RANGE_FULL, plus for YUV DEGAMMA_YUV8_10 (below 12 bits) or DEGAMMA_YUV12 and
   COLOR_SPACE_YUV_2020; for non-indexed RGB DEGAMMA_SRGB.
10. DC_WINBUF_CROPPED_POINT (0x806) = src.y << 16 | src.x (horizontal offset in bits 15:0, vertical in 31:16, per NVIDIA's
    downstream header). The reference writes the two the other way round (section 16).
11. DC_WINBUF_SURFACE_KIND as legacy (pitch writes BLOCK_HEIGHT(0) | PITCH).
12. DC_WIN_WINDOW_SET_CONTROL: clear CONTROL_CSC_ENABLE.

Disable: clear WIN_ENABLE in DC_WIN_WIN_OPTIONS, release ownership (OWNER = 0xf).

Head colour pipeline (nvdisplay, set by the SOR enable): DC_DISP_COREPVT_HEAD_SET_OUTPUT_LUT_BASE/_HI = LUT buffer address;
DC_DISP_CORE_HEAD_SET_CONTROL_OUTPUT_LUT = OUTPUT_LUT_MODE_INTERPOLATE | OUTPUT_LUT_SIZE_SIZE_1025; DC_DISP_DISP_COLOR_CONTROL |=
CMU_ENABLE. The default LUT (1025 entries, sRGB) and the in-memory entry format are in [Tegra.Tables.md](Tegra.Tables.md).

### 12.5 Cursor

Tegra124+ (and the hub heads):

1. DC_DISP_CURSOR_START_ADDR = (legacy: CURSOR_CLIP_DISPLAY (0)) | size (bits 25:24: 0 = 32x32, 1 = 64x64, 2 = 128x128, 3 =
   256x256) | (address >> 10) & 0x3fffff; DC_DISP_CURSOR_START_ADDR_HI = address >> 32 (masked to the DMA mask).
2. DC_DISP_DISP_WIN_OPTIONS |= CURSOR_ENABLE (bit 16).
3. DC_DISP_BLEND_CURSOR_CONTROL: clear the DST and SRC blend fields; legacy: set CURSOR_MODE_NORMAL (bit 24); nvdisplay: clear
   CURSOR_COMPOSITION_MODE_XOR (bit 25); set DST_BLEND_NEG_K1_TIMES_SRC, SRC_BLEND_K1_TIMES_SRC and CURSOR_ALPHA (0xff, K1).
4. nvdisplay: DC_DISP_PCALC_HEAD_SET_CROPPED_POINT_IN_CURSOR = src.y << 16 | src.x and CROPPED_SIZE_IN_CURSOR = src.h << 16 | src.w.
5. DC_DISP_CURSOR_POSITION = (y & vmask) << 16 | (x & hmask), with hmask = vmask = max size - 1 (4095 legacy, 16383 nvdisplay).
6. Commit with CURSOR_UPDATE / CURSOR_ACT_REQ (index 6 in section 6.1).

The cursor format is RGBA8888 (legacy blending chips, which use window C as cursor instead) or ARGB8888.

### 12.6 Output selection and clocks

DC_DISP_DISP_WIN_OPTIONS (0x402) selects the outputs the head drives: HDMI_ENABLE bit 30, DSI_ENABLE bit 29, SOR1_TIMING_CYA bit 27,
SOR_ENABLE(n) = bit 25 + n for n = 0, 1 and bit 26 + n for n > 1 (bit 25 SOR0, bit 26 SOR1, bit 28 SOR2, bit 29 SOR3 on Tegra194).
On nvdisplay the SOR also needs DC_DISP_CORE_SOR_SET_CONTROL(n) PROTOCOL = SINGLE_TMDS_A (HDMI) or DP.

The DC clock: each output chooses the DC clock parent and the shift divider `div`:

- RGB: parent pll_d_out0 or pll_d2_out0 (if available): DC clock = 2 x pixel clock, div = 2. Otherwise div = DC clock x 2 /
  pixel clock - 2.
- DSI: parent = PLL_D at plld / 2, shift divider = 8 x mul / (div_fmt x lanes) - 2 (section 12.9).
- HDMI and SOR: DC clock = pixel clock, div = 0 (the output's own PLL makes the link clock).

On Tegra20/30, the DC's OPP table sets the core voltage for the pixel clock.

### 12.7 RGB (parallel) output

Enable:

1. Pin setup: DC_COM_PIN_OUTPUT_ENABLE(0..3) = 0; DC_COM_PIN_OUTPUT_POLARITY(0) = 0, (1) = 0x01000000, (2) = 0, (3) = 0;
   DC_COM_PIN_OUTPUT_DATA(0..3) = 0; DC_COM_PIN_OUTPUT_SELECT(0..3) = 0, (4) = 0x00210222, (5) = 0x00002200, (6) = 0x00020000.
2. DC_DISP_DATA_ENABLE_OPTIONS = DE_SELECT_ACTIVE | DE_CONTROL_NORMAL.
3. DC_COM_PIN_OUTPUT_POLARITY(1): set LHS_OUTPUT_POLARITY_LOW for negative hsync and LVS_OUTPUT_POLARITY_LOW for negative vsync
   (clear otherwise).
4. DC_DISP_DISP_INTERFACE_CONTROL = DISP_DATA_FORMAT_DF1P1C | DISP_ALIGNMENT_MSB | DISP_ORDER_RED_BLUE.
5. Commit.

Disable (in this order): SELECT(6..0) = 0; DATA(3..0) = 0xaaaaaaaa; POLARITY(3..0) = 0; OUTPUT_ENABLE(3) = 0x55555555, (2) =
0x55555555, (1) = 0x55150005, (0) = 0x55555555; commit.

More pin-control names from NVIDIA's downstream `dc_reg.h`: POLARITY1 has LSC0_OUTPUT_POLARITY_LOW at bit 24 (the 0x01000000
written above), LVS bit 28 and LHS bit 30; POLARITY3 has LSPI_OUTPUT_POLARITY_LOW bit 8, and bit 8 of the matching OUTPUT_ENABLE
word controls the LSPI pin; DC_COM_PIN_INPUT_ENABLE0..3 are at 0x30e-0x311 (LSPI input enable bit 8) and PIN_INPUT_DATA0/1 at
0x312/0x313; PIN_OUTPUT_SELECT1 bit 28 selects LVS and bit 30 LHS as outputs; PIN_OUTPUT_SELECT5 bits 6:4 choose the LM1 pin's
function (M1 0, LD21 2, PM1 3); DC_COM_PIN_MISC_CONTROL is 0x31b. The per-pin select codes of the other pins are not defined
in any available header (section 19).

### 12.8 HDMI (Tegra20-124)

Constants: audio clock 216 MHz; rekey 56; ELD buffer 96 bytes.

| SoC | fuse override register | fuse value | IO_PEAK_CURRENT | HDA | HBR |
|---|---|---|---|---|---|
| tegra20 | HDMI_NV_PDISP_SOR_LANE_DRIVE_CURRENT | bit 31 | no | no | no |
| tegra30 | SOR_LANE_DRIVE_CURRENT | bit 31 | no | yes | no |
| tegra114 | HDMI_NV_PDISP_SOR_PAD_CTLS0 | bit 31 | yes | yes | yes |
| tegra124 | SOR_PAD_CTLS0 | bit 31 | yes | yes | yes |

TMDS settings: pick the first row of the SoC's TMDS table ([Tegra.Tables.md](Tegra.Tables.md)) with pixel clock <= row clock; write
SOR_PLL0, SOR_PLL1, PE_CURRENT, LANE_DRIVE_CURRENT; then OR the fuse value into the fuse override register (read-modify-write);
write SOR_IO_PEAK_CURRENT where present.

Audio clock regeneration N/CTS search (`afreq = 128 x fs`):

- For N from afreq/1500 to afreq/300 (integer division; ideal N = afreq/1000):
  - aval_f = (24 000 000 << 16) x N / afreq (16.16 fixed point). Skip this N unless the low 16 bits are 0, i.e. unless
    aval = 24 MHz x N / afreq is an integer.
  - cts_f = (pclk << 16) x N / afreq (16.16). Round to the nearest integer, half up: cts = (cts_f & ~0xffff) +
    ((cts_f & 0x8000) << 1).
  - error = |cts_f - cts|, the rounding error of CTS in 16.16 units.
  - Keep the N with the smallest error; on a tie keep the one with the smaller |N - ideal|. The result is N, CTS = cts >> 16 and
    aval = aval_f >> 16. No N found means failure.
- Audio FS window: for each of the seven rates f (32, 44.1, 48, 88.2, 96, 176.4, 192 kHz) eight_half = 8 x 216 MHz / (f x 128);
  delta = 2 if f > 96 kHz, 6 if f > 48 kHz, else 9; HDMI_NV_PDISP_AUDIO_FS(i) = LOW(eight_half - delta) | HIGH(eight_half + delta).

Audio setup:

1. Source: HDA chips write SOR_AUDIO_CNTRL0 with SOURCE_SELECT (AUTO, SPDIF or HDAL), plus INJECT_NULLSMPL for 2 channels; Tegra20
   puts the source into AUDIO_CNTRL0 itself. Asking for the HDA source on Tegra20, which has no HDA, fails setup (and the output
   falls back to DVI). Tegra20 gets its audio over S/PDIF: the driver registers an hdmi-codec whose hw_params gives the sample rate
   and channel count (2 channels by default). HDA chips instead learn the format from the HDA codec through the CODEC_SCRATCH0
   interrupt (section 14.2).
2. HDMI_NV_PDISP_AUDIO_CNTRL0 = FRAMES_PER_BLOCK(0xc0) | ERROR_TOLERANCE(6) (| source on Tegra20).
3. HBR chips: SOR_AUDIO_SPARE0 |= HBR_ENABLE.
4. HDMI_ACR_CTRL = 0.
5. AUDIO_N = RESETF | GENERATE_ALTERNATE | VALUE(N - 1).
6. HDMI_ACR_0441_SUBPACK_HIGH = SUBPACK_N(N) | ENABLE; SUBPACK_LOW = CTS.
7. HDMI_SPARE = HW_CTS | FORCE_SW_CTS | CTS_RESET_VAL(1).
8. AUDIO_N: clear RESETF.
9. HDA chips: write aval to the SOR_AUDIO_AVAL register of the sample rate.
10. Enable: HDMI_NV_PDISP_HDMI_GENERIC_CTRL |= GENERIC_CTRL_AUDIO. If no N/CTS is found, fall back to DVI (no audio).

Enable sequence:

1. INT_ENABLE = INT_MASK = CODEC_SCRATCH0; set the DC performance state for the pixel clock (Tegra20/30).
2. SOR_PLL0: clear PDBG; wait 10-20 µs; clear PWR.
3. DC: DISP_TIMING_OPTIONS = VSYNC_H_POSITION(1); DISP_COLOR_CONTROL = DITHER_DISABLE | BASE_COLOR_SIZE888.
4. H_PULSE2: pulse_start = 1 + hsync width + back porch - 10. First write DISP_SIGNAL_OPTIONS0 = H_PULSE2_ENABLE (a plain write of
   the whole register, not a read-modify-write), then DC_DISP_H_PULSE2_CONTROL = PULSE_LAST_END_A | PULSE_QUAL_VACTIVE |
   PULSE_POLARITY_HIGH | PULSE_MODE_NORMAL, then H_PULSE2_POSITION_A = PULSE_END(start + 8) | PULSE_START(start).
5. HDMI_VSYNC_WINDOW = END(0x210) | START(0x200) | ENABLE.
6. INPUT_CONTROL = HDMI_SRC_DISPLAYA or B by pipe; plus ARM_VIDEO_RANGE_FULL for 720x480 and 720x576 modes, LIMITED otherwise (as
   the reference programs it).
7. div82 = clock rate / 1 MHz x 4; SOR_REFCLK = DIV_INT(div82 >> 2) | DIV_FRAC(div82).
8. If the sink is HDMI (not DVI) and a sample rate is known (> 0, which avoids a division by zero), run the audio setup. If it fails,
   treat the output as DVI from here on. Then, on HDA chips, whatever the mode, write the ELD: (i << 8) | eld[i] to
   SOR_AUDIO_HDA_ELD_BUFWR for i = 0..95 (0 beyond the ELD), then SOR_AUDIO_HDA_PRESENSE = ELDV | PD.
9. HDMI_CTRL = REKEY(56) | MAX_AC_PACKET((hsw + hbp + hfp - 56 - 18) / 32), always written, plus ENABLE only when not DVI.
10. Infoframes (AVI, audio, and the stereo vendor infoframe through GENERIC) — section 12.10.
11. TMDS settings (above).
12. SOR_SEQ_CTL = PU_PC(0) | PU_PC_ALT(0) | PD_PC(8) | PD_PC_ALT(8); SOR_SEQ_INST(0) and (8) = WAIT_TIME(1) | WAIT_UNITS_VSYNC |
    HALT | PIN_A_LOW | PIN_B_LOW | DRIVE_PWM_OUT_LO.
13. SOR_CSTM: ROTCLK(2), PLLDIV, clear LVDS_ENABLE, MODE_TMDS.
14. SOR_PWR = NORMAL_STATE_PU | NORMAL_START_NORMAL | SAFE_STATE_PD | SETTING_NEW_TRIGGER; then the same with SETTING_NEW_DONE; poll
    SETTING_NEW_PENDING clear (up to 1000 reads).
15. SOR_STATE2 = ASY_CRCMODE_COMPLETE | ASY_OWNER_HEAD0 | ASY_SUBOWNER_BOTH | ASY_PROTOCOL_SINGLE_TMDS_A | ASY_DEPOL_POS, plus
    ASY_HSYNCPOL_NEG / ASY_VSYNCPOL_NEG (or _POS) per the mode.
16. SOR_STATE1 = ASY_HEAD_OPMODE_AWAKE | ASY_ORMODE_NORMAL; STATE0 = 0; STATE0 = UPDATE; STATE1 |= ATTACHED; STATE0 = 0.
17. DC DISP_WIN_OPTIONS |= HDMI_ENABLE; commit; enable the infoframes and audio.

Disable: clear HDMI_ENABLE and commit; disable infoframes and audio; INT_ENABLE = INT_MASK = 0.

### 12.9 DSI

Pixel formats. DSI_CONTROL FORMAT (bits 13:12) codes, from NVIDIA's downstream driver (`dc.h` format enum, `dsi.c` bytes-per-pixel
and data-type tables), which agrees with the MIPI DSI data types:

| FORMAT code | Downstream name | Pixel stream | Bytes per pixel (mul/div) | Pixel packet data type | Linux format |
|---|---|---|---|---|---|
| 0 | 16BIT_P | RGB565 | 2/1 | 0x0E | MIPI_DSI_FMT_RGB565 |
| 1 | 18BIT_P | RGB666 packed, 18 bits per pixel | 9/4 | 0x1E | MIPI_DSI_FMT_RGB666_PACKED |
| 2 | 18BIT_NP | RGB666 loosely packed, 24 bits per pixel | 3/1 | 0x2E | MIPI_DSI_FMT_RGB666 |
| 3 | 24BIT_P | RGB888 | 3/1 | 0x3E | MIPI_DSI_FMT_RGB888 |

In Linux (`include/drm/drm_mipi_dsi.h`, `mipi_dsi_pixel_format_to_bpp`), MIPI_DSI_FMT_RGB666 is the loosely packed 24-bit format
and MIPI_DSI_FMT_RGB666_PACKED the 18-bit packed one. The mainline Tegra driver gets this wrong twice (section 16): its header
names code 1 "18NP" and code 2 "18P" (the reverse of the downstream names), and it maps RGB666 to code 1 with 9/4 and
RGB666_PACKED to code 2 with 3/1, which is consistent with the hardware's meaning of the codes but swapped with respect to the Linux
formats. It also always puts data type 0x3E (24-bit) in the pixel packets of the video-mode sequences, where the downstream driver
uses the format's own type. Use the table above: the code, the ratio and the data type of a row go together.

Clocks: byte clock bclk = pclk x mul / (div x lanes); PLL_D rate plld = ceil(bclk x 8) rounded to MHz; bit period = round(1e9 /
plld) ns. The DC parent clock is plld / 2 with shift divider scdiv = 8 x mul / (div x lanes) - 2 (see section 16 for why this
gives the right pixel clock).

Why plld / 2: the clock framework's PLL_D output "pll_d_out0" is a fixed divide-by-2 of PLL_D (`linux/drivers/clk/tegra/
clk-tegra20.c` and `clk-tegra114.c`), and the D-PHY high-speed clock lane runs at PLL_D / 2 with data on both edges (DDR), so
PLL_D itself runs at the per-lane bit rate and pll_d_out0 is the bit clock divided by 2 (NVIDIA downstream `dsi.c` states that the
HS clock is PLL_D / 2). The DC's shift-clock divider counts in half steps: pclk = DC clock x 2 / (n + 2). The downstream driver
computes the register as (real divider - 1) x 2 with real divider = 8 x mul / (2 x div x lanes) relative to pll_d_out0, which is
the same number as mainline's 8 x mul / (div x lanes) - 2. Its Tegra210 clock set-up likewise asks for a base PLL rate of
pclk x shift_mul x 2 / shift_div, the bit rate. So nothing is "halved to make it work": the DC is fed from the ÷2 tap and the
divider formula accounts for it.

D-PHY timing (ns, p = bit period in ns): clkpost = 70 + 52p, clkpre = 8, clkprepare = 65, clksettle = 95, clktrail = 80, clkzero =
260, hsexit = 120, hsprepare = 65 + 5p, hszero = 145 + 5p, hssettle = 85 + 6p, hsskip = 40, hstrail = max(32p, 60 + 16p), init = 100000,
lpx = 60, taget = 5 x lpx, tago = 4 x lpx, tasure = 2 x lpx, wakeup = 1000000. These are checked against the MIPI D-PHY
specification limits (for example clkpost >= 60 + 52p, 40 + 4p <= hsprepare <= 85 + 6p, hsprepare + hszero >= 145 + 10p, hssettle >=
85 + 6p; `mipi-phy.c`).

Register encoding with field(v, hwinc) = (round(v / byte period) - hwinc) & 0xff, byte period = 8 x bit period:

- DSI_PHY_TIMING_0 = field(hsexit, 1) << 24 | field(hstrail, 0) << 16 | field(hszero, 3) << 8 | field(hsprepare, 1)
- DSI_PHY_TIMING_1 = field(clktrail, 1) << 24 | field(clkpost, 1) << 16 | field(clkzero, 1) << 8 | field(lpx, 1)
- DSI_PHY_TIMING_2 = field(clkprepare, 1) << 16 | field(clkpre, 1) << 8 | field(0xff x byte period, 0)
- DSI_BTA_TIMING = field(taget, 1) << 16 | field(tasure, 1) << 8 | field(tago, 1)

Packet sequence (DSI_PKT_SEQ_0_LO + i, i = 0..11, 12 words): a word holds up to three packets: PKT_ID0(id) = (id & 0x3f) << 3 |
bit 9, PKT_LEN0(len) = len & 7; PKT_ID1 = (id & 0x3f) << 13 | bit 19, PKT_LEN1 = (len & 7) << 10; PKT_ID2 = (id & 0x3f) << 23 |
bit 29, PKT_LEN2 = (len & 7) << 20; PKT_LP = bit 30 (go to low power after). The LEN values index the DSI_PKT_LEN registers. Data
types: VSS 0x01, VSE 0x11, HSS 0x21, HSE 0x31, EOT 0x08, BLANKING 0x19, pixel stream (0x0e, 0x1e, 0x2e or 0x3e by format, table
above; the reference always uses 0x3e), DCS_LONG_WRITE 0x39. In the table below "PIXEL" stands for the format's pixel data type.

| Word | Sync pulse mode | Sync event mode | Command mode |
|---|---|---|---|
| 0 | VSS(0), BLANK(1), HSE(0), LP | VSS(0), EOT(7), LP | 0 |
| 1, 3, 5, 9 | 0 | 0 | 0 |
| 2 | VSE(0), BLANK(1), HSE(0), LP | HSS(0), EOT(7), LP | 0 |
| 4, 8 | HSS(0), BLANK(1), HSE(0), LP | HSS(0), EOT(7), LP | 0 |
| 6 | HSS(0), BLANK(1), HSE(0) | HSS(0), BLANK(2), PIXEL(3) | DCS_LONG_WRITE(3), LP |
| 7, 11 | BLANK(2), PIXEL(3), BLANK(4) | BLANK(4) | 0 |
| 10 | HSS(0), BLANK(1), HSE(0) | HSS(0), BLANK(2), PIXEL(3) | DCS_LONG_WRITE(5), LP |

Configuration (video and command mode):

1. DSI_CONTROL = CHANNEL(0) | FORMAT | LANES(n - 1) | SOURCE(pipe); DSI_MAX_THRESHOLD = 1920 (the video FIFO depth in words; the
   host FIFO is 64 words); DSI_HOST_CONTROL = HS.
2. DSI_CONTROL: set HS_CLK_CTRL for a non-continuous clock; clear TX_TRIG_*; DCS_ENABLE only in command mode; VIDEO_ENABLE; clear
   HOST_ENABLE.
3. Write the packet sequence.
4. Video mode: hact, hsw, hbp, hfp = pixels x mul / div (halved when ganged); without sync pulses hbp += hsw; subtract packet
   overhead: hsw -= 10, hbp -= 14, hfp -= 8. DSI_PKT_LEN_0_1 = hsw << 16; PKT_LEN_2_3 = hact << 16 | hbp; PKT_LEN_4_5 = hfp;
   PKT_LEN_6_7 = 0x0f0f << 16.
5. Command mode: bytes = 1 + hdisplay (halved if ganged) x mul / div; PKT_LEN_0_1 = 0; PKT_LEN_2_3 = PKT_LEN_4_5 = bytes << 16;
   PKT_LEN_6_7 = 0; DSI_DCS_CMDS = 0x2c << 8 | 0x3c (write_memory_start, write_memory_continue).
6. DSI_SOL_DELAY: ganged: delay = ceil((4 + 4 + 2) x mul / (div x lanes)) + 6 (start-of-line to valid, valid to FIFO, FIFO write,
   plus the FIFO read delay); bclk = ceil(htotal x mul / (div x lanes)); bclk_g = ceil((bclk x lanes / 2) / lanes); value = bclk -
   bclk_g + delay + 20. Not ganged: 8 x mul / div.
7. Ganged (two controllers driving left/right halves): DSI_GANGED_MODE_START = start pixel of this half; GANGED_MODE_SIZE = size << 16
   | size; GANGED_MODE_CONTROL = ENABLE.

Timeouts: DSI_TIMEOUT_0 = LRX(0x2000) | HTX((bclk / vrefresh) / 512) (one frame of high-speed transmission); DSI_TIMEOUT_1 =
PR(2 x bclk / 512 x 1000) | TA(0x2000) (the reference's "2 ms peripheral timeout"); DSI_TO_TALLY = 0.

Pads: Tegra114+: DSI_PAD_CONTROL_0..4 = 0; PAD_CONTROL_0 = VS1_PULLDN(0) | VS1_PDIO(0); PAD_CONTROL_2 = SLEW_UP(7) | SLEW_DN(7) |
LP_UP(1) | LP_DN(1) | OUT_CLK(0); PAD_CONTROL_3 = PREEMP_PD_CLK(3) | PREEMP_PU_CLK(3) | PREEMP_PD(3) | PREEMP_PU(3). Tegra20/30:
PAD_CONTROL_0 = LPUPADJ(1) | LPDNADJ(1) | PREEMP_EN(1) | SLEWDNADJ(6) | SLEWUPADJ(6) (PDIO, PULLDN 0). Then MIPI calibration of the
DSI pads (section 7.6).

Enable:

1. Resume; enable MIPI calibration; calibrate the pads.
2. If DSI_POWER_CONTROL is already enabled (left on by the boot loader), disable the controller first.
3. Timeouts; PHY timing (from the D-PHY timing above).
4. Panel prepare (panel-specific DCS commands through host transfers).
5. Configuration as above.
6. DC DISP_WIN_OPTIONS |= DSI_ENABLE; commit.
7. DSI_POWER_CONTROL = ENABLE.

Disable: clear VIDEO_ENABLE; clear DSI_ENABLE in the DC and commit; poll DSI_STATUS IDLE (every 1-2 ms, 100 ms); soft reset; ganged
mode off; POWER_CONTROL = 0; wait 5-10 ms; unprepare (suspend). Soft reset: POWER_CONTROL = 0, wait 300-1000 µs, POWER_CONTROL =
ENABLE, wait 300-1000 µs, write DSI_TRIGGER = 0 if it is not 0.

Host transfers (DCS/generic commands through the controller):

1. The packet (header + payload) must be at most 1920 x 4 bytes (video FIFO); above 64 x 4 bytes the video FIFO is used.
2. If DSI_STATUS shows UNDERFLOW or OVERFLOW: DSI_HOST_CONTROL = FIFO_RESET; wait 10-20 µs.
3. DSI_POWER_CONTROL = ENABLE; wait 5-10 ms.
4. DSI_HOST_CONTROL = CRC_RESET | TX_TRIG_HOST | CS | ECC; plus HS unless the message requests low power; plus FIFO_SEL if the size
   exceeds 64 x 4 bytes (host FIFO depth); plus PKT_BTA if a read or an acknowledgement is requested.
5. DSI_CONTROL = LANES(0) | HOST_ENABLE.
6. DSI_WR_DATA = header bytes 0..2 (little-endian word), then the payload as little-endian words.
7. DSI_TRIGGER = HOST; poll until 0 (every 1-2 ms, 250 ms).
8. For a response: poll DSI_STATUS bits 4:0 (word count) for up to 250 ms; read DSI_RD_DATA: first word 0x84 = acknowledge (trigger),
   0x87 = escape mode entry command. Then the response header: data type & 0x3f: ACK_AND_ERROR_REPORT (0x02): error bits 23:8 (the 16
   DSI error flags); DCS short read response 1 byte (0x21): data bits 15:8; DCS 2 bytes (0x22): bits 15:8 and 23:16; DCS or
   generic long read response (0x1c / 0x1a): length bits 23:8 (little-endian word count), then RD_DATA words; the data copied
   is capped at the caller's buffer. Any other type, including the **generic** short read responses 0x11 and 0x12, fails
   with a protocol error in the reference. A complete implementation should decode 0x11/0x12 like 0x21/0x22.

### 12.10 Infoframes

SOR (and HDMI block) infoframe registers hold a header word followed by payload subpack registers:

- Header register = TYPE (bits 7:0) | VERSION (bits 15:8) | LENGTH (bits 23:16): the first three bytes of the packed infoframe.
- Payload: the packed infoframe from byte 3 (the checksum byte, then the data bytes) in 7-byte subpacks written to the registers that
  follow the header in order: subpack k low register (header + 1 + 2k) = bytes 0..3 of the subpack as a little-endian word, high
  register (header + 2 + 2k) = bytes 4..6 (the top byte 0).
- Disable: clear SINGLE, OTHER and ENABLE in the infoframe's CTRL register. Enable: SOR: CTRL |= CHECKSUM_ENABLE | ENABLE (the
  hardware computes the checksum; CHECKSUM_ENABLE is bit 9); HDMI block (Tegra20-124): CTRL |= ENABLE. The HDMI block's infoframe
  CTRL registers have only ENABLE (bit 0), OTHER (bit 4) and SINGLE (bit 8) and no checksum control (NVIDIA downstream
  `dc/hdmi_reg.h`), so software must write the checksum byte itself there, as both the mainline and downstream drivers do.
- SOR registers: AVI header 0x0a1 (CTRL 0x09f), audio header 0x09c (CTRL 0x09a), VSI header 0x125 (CTRL 0x123). Only the AVI, audio
  and vendor-specific types have registers.

### 12.11 SOR

Common sequences:

- Super update: SOR_SUPER_STATE0 = 0, 1, 0. State update: SOR_STATE0 = 0, 1, 0.
- Attach: SUPER_STATE1 |= HEAD_MODE_AWAKE | MODE_NORMAL; super update; SUPER_STATE1 |= ATTACHED; super update; poll SOR_TEST.ATTACHED
  (every 25-100 µs, 250 ms).
- Wake-up: poll SOR_TEST HEAD_MODE == AWAKE (250 ms).
- Power up: SOR_PWR |= TRIGGER | NORMAL_STATE_PU; poll until TRIGGER clears (250 ms).
- Detach: clear MODE_NORMAL (safe mode), super update; poll SOR_PWR.MODE_SAFE (250 ms); clear HEAD_MODE, super update; clear
  ATTACHED, super update; poll SOR_TEST.ATTACHED clear.
- Power down: SOR_PWR: clear NORMAL_STATE_PU, set TRIGGER; poll TRIGGER clear (every 25-100 µs, 250 ms). The intended tail is:
  switch the SOR clock to the "safe" parent; PLL2 |= PORT_POWERDOWN; wait 20-100 µs; PLL0 |= VCOPD | PWR; PLL2 |= SEQ_PLLCAPPD |
  SEQ_PLLCAPPD_ENFORCE; wait 20-100 µs. In the reference the poll loop returns success as soon as TRIGGER clears, so this tail
  never runs (section 16). After power-down the disable paths only power off the PMC I/O pad and suspend the SOR; the DP path
  also switches to the safe clock first. So in the reference the SOR PLL is not explicitly powered down at disable. Run the tail.
- Disable order (HDMI): audio off, SCDC stop, detach, SOR_STATE1 = 0 with a state update, clear SOR_ENABLE (and SOR1_TIMING_CYA on
  legacy DCs) in DISP_WIN_OPTIONS and commit, power down, PMC I/O pad off, suspend. DP: panel disable; DPCD power-down (SET_POWER
  D3) unless disconnected; detach; SOR_STATE1 = 0 and update; clear SOR_ENABLE and commit; clear PROTOCOL, SUBOWNER and OWNER in
  STATE1 and update; safe clock; power down; I/O pad off; DPAUX disable; panel unprepare; suspend.
- Head timing (per head `pipe`, HEAD_STATEn + pipe): STATE1 (= SOR_STATE1) holds CRC_MODE_COMPLETE, OWNER(pipe + 1), HSYNCPOL and
  VSYNCPOL set for negative sync, PIXELDEPTH by bpc (6 -> BPP_18_444, 8 -> 24, 10 -> 30, 12 -> 36, 16 -> 48; default 24) and the
  PROTOCOL. HEAD_STATE1 = (vtotal & 0x7fff) << 16 | (htotal & 0x7fff); HEAD_STATE2 = (vsync_end - vsync_start - 1) << 16 |
  (hsync_end - hsync_start - 1) (sync end); HEAD_STATE3 = sync end + back porch (blank end); HEAD_STATE4 = blank end + active (blank
  start); HEAD_STATE5 = 0x001 (vertical position of the blank). (Each value is per direction: vertical in 30:16, horizontal in 14:0.)
- HEAD_STATE0 + pipe: clear RANGECOMPRESS and DYNRANGE (full range), COLORSPACE = RGB.

**HDMI through the SOR (Tegra210 SOR1, Tegra186/194)**:

1. Resume; switch the SOR clock to the safe parent.
2. div = SOR clock rate / 1 MHz x 4.
3. Enable the PMC I/O pad; wait 20-100 µs.
4. PLL2: clear BANDGAP_POWERDOWN; wait 20-100 µs.
5. PLL3: clear PLL_VDD_MODE_3V3 (1.8 V mode).
6. PLL0: clear VCOPD and PWR.
7. PLL2: clear SEQ_PLLCAPPD_ENFORCE; wait 200-400 µs.
8. PLL2: clear POWERDOWN_OVERRIDE and PORT_POWERDOWN; wait 20-100 µs.
9. DP_PADCTL0: set PD_TXD_3..0, selecting all four lanes for the power-up sequence that follows (see section 5.5 on the naming).
10. Wait while SOR_LANE_SEQ_CTL.STATE_BUSY is set; write LANE_SEQ_CTL = TRIGGER | SEQUENCE_DOWN | POWER_STATE_UP | DELAY(5); wait
    for TRIGGER to clear (both polls sleep 250-1000 µs and have no timeout in the reference).
11. SOR_CLK_CNTRL: LINK_SPEED = G2_70 if the mode clock is below 340 MHz, else G5_40; DP_CLK_SEL = SINGLE_PCLK; wait 250-1000 µs.
12. DP_LINKCTL0: LANE_COUNT = 4.
13. DP_SPARE0: clear DISP_VIDEO_PREAMBLE, PANEL_INTERNAL, SEQ_ENABLE, MACRO_SOR_CLK.
14. SOR_SEQ_CTL = PU_PC(0) | PU_PC_ALT(0) | PD_PC(8) | PD_PC_ALT(8); SOR_SEQ_INST(0) = SOR_SEQ_INST(8) = DRIVE_PWM_OUT_LO | HALT |
    WAIT_VSYNC | WAIT(1).
15. Legacy DC (Tegra210): SOR_REFCLK = DIV_INT(div >> 2) | DIV_FRAC(div & 3).
16. SOR_XBAR_POL = 0; SOR_XBAR_CTRL = for i in 0..4: LINK0_XSEL(i, xbar[i]) | LINK1_XSEL(i, i).
17. Clock parents: SOR clock <- pad clock; output clock <- parent clock; rate = parent rate, halved if the mode clock is >= 340 MHz.
18. Legacy DC: SOR_INPUT_CONTROL = HDMI_SRC_SELECT(pipe), plus ARM_VIDEO_RANGE_LIMITED for clocks below 75 MHz (as the reference does).
19. max_ac = ((htotal - hdisplay) - 0x38 - 18) / 32; SOR_HDMI_CTRL = ENABLE | MAX_AC_PACKET(max_ac) | AUDIO_LAYOUT | REKEY(0x38).
20. Legacy DC: H_PULSE2 as in 12.8 step 4.
21. AVI infoframe (12.10); disable the audio infoframe.
22. STATE1: PROTOCOL = SINGLE_TMDS_A.
23. DP_PADCTL0: clear PAD_CAL_PD.
24. Production settings (first row with max clock >= pixel clock, [Tegra.Tables.md](Tegra.Tables.md)): PLL0 ICHPMP, FILTER, VCOCAP;
    PLL1 LOADADJ, TMDS_TERMADJ, TMDS_TERM; PLL3 BG_TEMP_COEF, BG_VREF_LEVEL, AVDD10_LEVEL, AVDD14_LEVEL; LANE_DRIVE_CURRENT0 =
    drive_current bytes; LANE_PREEMPHASIS0 = preemphasis bytes; DP_PADCTL0 TX_PU_ENABLE | TX_PU(value); DP_PADCTL2 SPAREPLL.
25. DP_PADCTL0: set PAD_CAL_PD.
26. Legacy DC: DC_DISP_DISP_TIMING_OPTIONS = VSYNC_H_POSITION(1).
27. DC_DISP_DISP_COLOR_CONTROL: clear DITHER_CONTROL and BASE_COLOR_SIZE; nvdisplay: output LUT base, OUTPUT_LUT INTERPOLATE |
    SIZE_1025, CMU_ENABLE; BASE_COLOR_SIZE by bpc (6 -> 666, 8 -> 888, 10 -> 101010, 12 -> 121212).
28. STATE1: OWNER(1 + pipe).
29. Power up (above).
30. HEAD_STATE0: full range, RGB.
31. Head timing (above); state update.
32. DP_SPARE0: clear DISP_VIDEO_PREAMBLE.
33. Attach.
34. DC DISP_WIN_OPTIONS |= SOR_ENABLE(index) (plus SOR1_TIMING_CYA on the legacy DC); nvdisplay: DC_DISP_CORE_SOR_SET_CONTROL(index)
    PROTOCOL = SINGLE_TMDS_A.
35. Commit; wake-up; start SCDC; prepare audio.

HDMI 2.0: when the mode clock is >= 340 MHz and the sink supports SCDC: set the sink's high TMDS clock ratio and scrambling (SCDC over
DDC), then SOR_HDMI2_CTRL = SCRAMBLE | CLOCK_MODE_DIV_BY_4; recheck the sink's scrambling status every 5 s and redo it if lost. At
check time a mode at >= 340 MHz uses link speed 20 (5.4 Gbps per lane) and half the pixel clock as the SOR clock, otherwise 10.

HDMI disable: audio unprepare; SCDC stop; detach; STATE1 = 0; state update; clear SOR_ENABLE (and SOR1_TIMING_CYA) and commit; power
down; I/O pad off; suspend.

**Audio through the SOR** (codec side is the HDA controller; the SOR receives the stream format through the codec scratch register):

- Prepare: SOR_INT_ENABLE = SOR_INT_MASK = CODEC_SCRATCH1 | CODEC_SCRATCH0; write the ELD (96 entries of (i << 8) | byte);
  SOR_AUDIO_HDA_PRESENSE = ELDV | PD. Unprepare: PRESENSE = 0, INT_MASK = 0, INT_ENABLE = 0.
- Interrupt: read SOR_INT_STATUS, write it back. On CODEC_SCRATCH0: read SOR_AUDIO_HDA_CODEC_SCRATCH0; if VALID, decode the format
  (section 5.6) and enable audio; otherwise disable it.
- Enable:
  1. SOR_AUDIO_CNTRL: source = HDA, INJECT_NULLSMPL only for 2 channels, AFIFO_FLUSH; then clear AFIFO_FLUSH.
  2. SOR_AUDIO_SPARE = HBR_ENABLE.
  3. SOR_HDMI_ACR_CTRL = 0.
  4. SOR_HDMI_SPARE = ACR_PRIORITY_HIGH | CTS_RESET(1) | HW_CTS_ENABLE.
  5. SOR_HDMI_ACR_0441_SUBPACK_LOW = SB1(0); SUBPACK_HIGH = ENABLE.
  6. SOR_HDMI_AUDIO_N = RESET | LOOKUP.
  7. Write each rate's register pair (AVAL, NVAL), with fs the current sample rate in Hz and integer arithmetic:

     | Pair | NVAL | AVAL |
     |---|---|---|
     | 0320 | 4096 | 24000 x 4096 / (128 x fs / 1000) |
     | 0441 | 4704 | 20000 (constant) |
     | 0882 | 9408 | 20000 (constant) |
     | 1764 | 18816 | 20000 (constant) |
     | 0480 | 6144 | 24000 x 6144 / (128 x fs / 1000) |
     | 0960 | 12288 | 24000 x 12288 / (128 x fs / 1000) |
     | 1920 | 24576 | 24000 x 24576 / (128 x fs / 1000) |

     The 44.1 kHz family's AVALs do not depend on fs. The others are correct only for the rate being played.
  8. SOR_HDMI_AUDIO_N: clear RESET.
  9. Audio infoframe with the channel count; enable it.

**DisplayPort / eDP through the SOR**:

1. Switch to the safe clock; enable the I/O pad; wait 20-100 µs.
2. Enable DPAUX; probe the sink (DPCD capabilities); choose lane count and rate.
3. PLL2: clear BANDGAP_POWERDOWN; wait 20-40 µs.
4. PLL3: set PLL_VDD_MODE_3V3.
5. PLL0: clear VCOPD and PWR.
6. PLL2: clear SEQ_PLLCAPPD_ENFORCE, set SEQ_PLLCAPPD; wait 200-400 µs.
7. PLL2: clear POWERDOWN_OVERRIDE and PORT_POWERDOWN.
8. SOR_CLK_CNTRL DP_CLK_SEL = SINGLE_DPCLK for eDP (panel), DIFF_DPCLK otherwise; wait 200-400 µs.
9. DP_SPARE0: PANEL_INTERNAL for eDP; SEQ_ENABLE.
10. SOR_LVDS = 0.
11. PLL0: ICHPMP(1), VCOCAP(3), RESISTOR_EXT.
12. XBAR as for HDMI; clock parents (SOR clock <- pad clock).
13. STATE1 PROTOCOL = DP_A; DP_LINKCTL0 |= ENABLE.
14. Termination calibration (below).
15. Link training (below). A training failure is logged but does not stop the enable sequence. Then power up the sink: DPCD
    SET_POWER = D0 (DPCD 1.1+).
16. Transfer unit configuration (below) with bpp = 3 x bpc; write it; head timing.
17. eDP: SOR_CSTM = LVDS | LINK_ACT_A | LINK_ACT_B | UPPER; PWM setup (below).
18. State update; power up; attach.
19. nvdisplay: output LUT and CMU enable.
20. DC SOR_ENABLE; commit; wake-up.

DP disable: power the sink down if connected; detach; STATE1 = 0; state update; clear SOR_ENABLE and commit; clear PROTOCOL, SUBOWNER and
OWNER in STATE1 and update; safe clock; power down; pad off; disable DPAUX.

**DP link: rate filter, link choice, sink probe** (`sor.c`, `dp.c`):

- Rates: Tegra supports only RBR, HBR and HBR2 (1.62, 2.7 and 5.4 Gbps per lane). Other entries of the sink's eDP 1.4 rate table are
  dropped. The reference never programs LINK_RATE_SET; it always uses LINK_BW_SET, from the maximum rate.
- Choice: requirement = mode clock (kHz) x bpc x 3. Try lanes 1, 2, 4 (up to the sink's maximum) in the outer loop and symbol rates
  162000, 270000, 540000 kHz (up to the maximum rate) in the inner loop. Take the first pair with lanes x rate x 8 >= requirement.
  This prefers fewer lanes. No fit means the mode is rejected (-ERANGE).
- Probe reads the DPCD receiver capabilities:
  - revision, maximum link rate and lane count;
  - enhanced framing, TPS3 support, fast training (no AUX handshake), 8b/10b channel coding;
  - only when the receiver capabilities advertise alternate scrambler reset (an eDP sink): record that capability and read
    EDP_DPCD_REV. Its values 0-3 mean eDP 1.1-1.4 (0x11-0x14). Larger values are logged and the sink is left as "not eDP"
    (eDP revision 0). Whether the link is eDP for PANEL_INTERNAL comes from this revision;
  - for eDP 1.4: the 16-bit SUPPORTED_LINK_RATES entries, x 200 kHz.
- AUX read interval from TRAINING_AUX_RD_INTERVAL (units of 4 ms, capped at 4):
  - clock recovery waits 100 µs if the field is 0 or DPCD >= 1.4;
  - channel equalisation waits 400 µs if the field is 0;
  - otherwise the reference leaves the wait at **0** and never stores the computed 4 ms x field value (section 16). A correct
    implementation waits 4 ms x field for channel equalisation, and also for clock recovery before DPCD 1.4.
  - The wait is a sleep of min..2 x min before reading the lane status.

**DP link configure** (the SOR hook run at the start of every training attempt, then the DPCD writes):

1. SOR_CLK_CNTRL DP_LINK_SPEED = bandwidth code (0x06 = 1.62, 0x0a = 2.7, 0x14 = 5.4 Gbps). DP_LINKCTL0 LANE_COUNT = lanes, plus
   ENHANCED_FRAME if the sink supports it. Wait 400-1000 µs.
2. PLL1 LOADADJ = 3 (1.62), 4 (2.7) or 6 (5.4 Gbps).
3. DP_SPARE0 PANEL_INTERNAL set for eDP, else cleared (alternate scrambler reset on the source side).
4. Lane power-down: clear PD_TXD_0..3 in DP_PADCTL0, then SOR_LANE_SEQ_CTL = TRIGGER | SEQUENCE_UP | POWER_STATE_DOWN. Poll until
   TRIGGER clears (every 25-100 µs, 250 ms).
5. Lane power-up: in DP_PADCTL0 **set** PD_TXD(lane_map[i]) for each lane i in use and clear it for the unused ones. Then
   LANE_SEQ_CTL = TRIGGER | SEQUENCE_DOWN | POWER_STATE_UP; poll TRIGGER clear (every 250-1000 µs, 250 ms). PD_TXD = 1 means
   "lane powered" (NVIDIA's downstream `sor_regs.h` encodes PD_TXD_n YES, power down, as 0; section 5.5). The downstream
   sequencer also writes a DELAY of 15 for LVDS and 5 for DP into LANE_SEQ_CTL with the trigger.
6. Precharge: set CM_TXD(lane_map[i]) for the lanes in use (clear the others); wait 15-100 µs; clear CM_TXD_0..3.
7. DPCD: LINK_BW_SET = bandwidth code and LANE_COUNT_SET = lanes | ENHANCED_FRAME_EN (one 2-byte write);
   MAIN_LINK_CHANNEL_CODING_SET = 8b/10b if supported, else 0; on eDP with alternate scrambler reset, EDP_CONFIGURATION_SET =
   ALTERNATE_SCRAMBLER_RESET_ENABLE.

**DP termination calibration**: clear DP_PADCTL0 PAD_CAL_PD; set PLL1 TMDS_TERM. Then a binary search over the 4-bit TMDS_TERMADJ,
starting at 0, for mask = 8, 4, 2, 1: set the mask bit, write TERMADJ, wait 100-200 µs, and clear the bit again if PLL1
TERM_COMPOUT reads 1. Write the final value; set PAD_CAL_PD.

**DP link training** (`dp.c`; every write of a training state first runs the SOR "apply" step, then the DPCD writes):

- SOR apply, for each lane i in use, with the sink's requested swing vs, pre-emphasis pe and post-cursor pc, shift = lane_map[i] x 8:
  LANE_DRIVE_CURRENT0 |= voltage_swing[pc][vs][pe] << shift, LANE_PREEMPHASIS0 |= pre_emphasis[...] << shift, LANE_POSTCURSOR0 |=
  post_cursor[...] << shift ([Tegra.Tables.md](Tegra.Tables.md)). LANE_POSTCURSOR0 is written only when the sink supports TPS3. tx_pu
  = the largest tx_pu[pc][vs][pe] over the lanes. SOR_DP_TPG holds one byte per lane, lane 0 ending in the highest used byte: NONE
  with SCRAMBLER_GALIOS when training is off, TRAIN1/2/3 with SCRAMBLER_NONE during training, plus CHANNEL_CODING with 8b/10b.
  DP_PADCTL0: TX_PU field = tx_pu, TX_PU_ENABLE set. Wait 20-100 µs.
- DPCD apply: TRAINING_LANE0_SET.. (one byte per lane: swing level | pre-emphasis level). TRAINING_LANE0_1_SET2 (post-cursor, two
  lanes per byte) only for DPCD >= 1.2 at 5.4 Gbps. TRAINING_PATTERN_SET = pattern, plus SCRAMBLING_DISABLE when a pattern is set.
- Full training:
  1. Start all requests at level 0 and configure the link (above).
  2. Clock recovery: TPS1, up to 4 attempts. Each attempt: apply, wait the CR interval, read the lane status. If every lane in use
     has CR_DONE, it is recovered; otherwise copy the sink's adjust requests into the next request.
  3. Not recovered: downgrade the rate (5.4 to 2.7 to 1.62; failing at 1.62) and go back to step 1. The lane count is never
     reduced.
  4. Channel equalisation: TPS3 if supported, else TPS2, up to 4 attempts. Each attempt: apply, wait the CE interval, read the status.
     If clock recovery is lost, stop. If every lane has CHANNEL_EQ_DONE, SYMBOL_LOCKED and the INTERLANE_ALIGN_DONE status, it is
     equalised; otherwise adjust.
  5. Not equalised: downgrade the rate and go back to step 1.
  6. Always finish with the pattern disabled (apply with TRAINING_PATTERN_DISABLE), also on failure.
- Fast training (TPS1, wait 500-1000 µs, TPS2/3, wait 500-1000 µs, check status) is meant for sinks with the capability and a
  previous valid result. In the reference it never runs: the training state is reset just before the validity check (section 16).

**eDP backlight PWM** (SOR PWM block): SOR_PWM_DIV = 0x400 (period); SOR_PWM_CTL: DUTY_CYCLE = 0x400 (100 %), CLK_SEL cleared (pixel
clock), TRIGGER set. Poll until TRIGGER clears (every 25-100 µs, 250 ms).

**SOR pad clock**: the driver registers its own "sor<n>_pad_clkout" mux, because Tegra186+ BPMP does not expose it. Parents are
pll_d_out0 / pll_dp for SOR0 and pll_d2_out0 / pll_dp for SOR1. Selecting parent 0 writes SOR_CLK_CNTRL DP_CLK_SEL = SINGLE_PCLK,
parent 1 SINGLE_DPCLK; reading DIFF_PCLK / DIFF_DPCLK maps back to 0 / 1.

DP transfer-unit (TU) and watermark calculation (precision f = 100 000; `sor.c`):

1. input = pclk x bpp; output = link_rate x 8 x lanes (link_rate in symbols/s). The mode is impossible if input >= output.
2. ratio = input x f / output; num_clocks = link_rate x hdisplay / pclk; best error starts at 64 x f.
3. For tu_size from 64 down to 32:
   - active_sym = ratio x tu_size; active_count = floor(active_sym / f) x f; frac = active_sym - active_count.
   - If frac >= f / 2: polarity = 1, frac = f - frac; else polarity = 0.
   - If frac != 0: frac = f x f / frac; if frac <= 15 x f: active_frac = frac / f (+1 when polarity = 1); else active_frac = 1 if
     polarity else 15.
   - If active_frac == 1: polarity = 0.
   - approx: polarity 1: active_count + (active_frac x (f - 1)) x f / (active_frac x f) (or active_count + f when active_frac = 0);
     polarity 0: active_count + f / active_frac (or active_count when active_frac = 0).
   - error = (active_sym - approx) / tu_size x num_clocks. Accept when error <= 0 and |error| < best; stop at error == 0.
4. If the chosen active_frac == 0: polarity = 0, active_count -= 1 unless the found polarity was 1, active_frac = 1.
5. Watermark = ratio x tu_size x (f - ratio) / f, then (+ error) / f, then + bpp / 8 + 2; at most 30, and at most hdisplay x bpp x
   lanes x 8 (sic).
6. hblank_symbols = ((htotal - hdisplay) - 7) x link_rate / pclk; minus 3 with enhanced framing; minus 12 / lanes.
7. vblank_symbols = (hdisplay - 25) x link_rate / pclk - (36 / lanes + 4).
8. Write DP_LINKCTL0 TU_SIZE; DP_CONFIG0 WATERMARK, ACTIVE_SYM_COUNT, ACTIVE_SYM_FRAC, ACTIVE_SYM_POLARITY, ACTIVE_SYM_ENABLE,
   DISPARITY_NEGATIVE; SOR_DP_AUDIO_HBLANK_SYMBOLS = hblank & 0xffff; SOR_DP_AUDIO_VBLANK_SYMBOLS = vblank & 0xffff.

CRC: clear the ASY_CRC_MODE field of SOR_STATE1; SOR_CRC_CNTRL |= ENABLE; clear SOR_TEST CRC_POST_SERIALIZE; poll SOR_CRCA.VALID
(sleep 100-200 µs, 100 ms); write SOR_CRCA = RESET; read the CRC from SOR_CRCB.

Connector type: no AUX channel: HDMI (TMDS; LVDS on Tegra124 SOR is not implemented); AUX with an attached panel: eDP; otherwise DP.

### 12.12 DPAUX

- Pad mode (DPAUX_HYBRID_PADCTL): AUX: CMH(cmh) | DRVZ(drvz) | DRVI(drvi) | AUX_INPUT_RCV | MODE_AUX; I2C: I2C_SDA_INPUT_RCV |
  I2C_SCL_INPUT_RCV | CMH | DRVZ | DRVI | MODE_I2C. Then DPAUX_HYBRID_SPARE: clear PAD_POWER_DOWN. Off: set PAD_POWER_DOWN. cmh = 2,
  drvz = 4 on all chips; drvi = 0x18 (Tegra124), 0x30 (Tegra210, 186), 0x2c (Tegra194). The pad is in I2C mode (DDC for HDMI on the
  shared pins) until the SOR enables DP.
- Transfer (at most 16 bytes):
  1. A zero-byte message is allowed only for I2C (address-only: AUXCTL CMD with ADDRESS_ONLY); otherwise CMDLEN = size - 1.
  2. Command: I2C write/read/write-status-update-request (with MOT variants when middle-of-transaction), AUX write, AUX read.
  3. DPAUX_DP_AUXADDR = address; DPAUX_DP_AUXCTL = command | length.
  4. Writes: fill DPAUX_DP_AUXDATA_WRITE(0..3) with little-endian words.
  5. Set AUXCTL.TRANSACTREQ.
  6. Wait for the AUX_DONE interrupt (250 ms).
  7. Read DPAUX_DP_AUXSTAT; write 0xf00 to clear the error bits. TIMEOUT_ERROR -> timeout; RX_ERROR, SINKSTAT_ERROR or NO_STOP_ERROR
     -> I/O error.
  8. Reply type (AUXSTAT bits 19:16): 0 ACK, 1 NACK, 2 DEFER, 4 I2C NACK, 8 I2C DEFER.
  9. Reads: the received byte count (AUXSTAT bits 7:0) must equal the request size (otherwise the transfer is retried); read
     DPAUX_DP_AUXDATA_READ(0..3).
- Interrupts (DPAUX_INTR_AUX, write-1-to-clear; DPAUX_INTR_EN_AUX enables): PLUG_EVENT, UNPLUG_EVENT (hot plug), IRQ_EVENT (sink IRQ,
  ignored by the reference), AUX_DONE. At probe, enable and clear all four.
- Probe: deassert "dpaux"; set the parent clock to 270 MHz; enable "vdd" if present; I2C mode.
- Suspend: assert reset, wait 1-2 ms, clocks off. Resume: clocks on, wait 1-2 ms, deassert, wait 1-2 ms.

### 12.13 HDCP 1.x

Mainline Linux does not implement HDCP on Tegra. This section comes from NVIDIA's downstream kernel
(`oe4t-linux-tegra-4.9/nvidia/drivers/video/tegra/dc/hdmi_reg.h`, `sor_regs.h`, `hdmihdcp.c`, and
`nvidia/drivers/soc/tegra/fuse/kfuse.c`). It covers HDCP 1.x transmitters on the Tegra20-124 HDMI block and on the SOR of
Tegra124/210, where the host loads the keys itself. On Tegra186 and later (nvdisplay) the downstream driver loads the keys and
enables encryption through a trusted-OS application, and checks V' and the revocation list (SRM) through the TSEC firmware; the
host cannot do those steps, so HDCP is out of scope there (section 1.3). HDCP 2.2 also needs TSEC and is out of scope.

**Registers.** Word offsets. The HDMI block and the SOR have the same register set at different offsets:

| Register | HDMI block | SOR (TMDS) | SOR (DP) | Contents |
|---|---|---|---|---|
| AN_MSB / AN_LSB | 0x04 / 0x05 | 0x80 / 0x81 | 0x75 / 0x76 | the 64-bit An generated by the transmitter |
| CN_MSB / CN_LSB | 0x06 / 0x07 | 0x82 / 0x83 | | |
| AKSV_MSB / AKSV_LSB | 0x08 / 0x09 | 0x84 / 0x85 | 0x77 / 0x78 | the transmitter KSV (40 bits) |
| BKSV_MSB / BKSV_LSB | 0x0a / 0x0b | 0x86 / 0x87 | 0x79 / 0x7a | the receiver KSV; MSB bit 31 = REPEATER |
| CKSV_MSB / CKSV_LSB | 0x0c / 0x0d | 0x88 / 0x89 | | |
| DKSV_MSB / DKSV_LSB | 0x0e / 0x0f | 0x8a / 0x8b | | |
| CTRL | 0x10 | 0x8c | 0x7b | control and status, below |
| CMODE | 0x11 | 0x8d | | READ_S 1, READ_M 2 (bits 1:0); TMDS0_LINK0 bit 4 |
| MPRIME_MSB / LSB | 0x12 / 0x13 | 0x8e / 0x8f | | M0 for the repeater check |
| SPRIME_MSB / LSB2 / LSB1 | 0x14 / 0x15 / 0x16 | 0x90 / 0x91 / 0x92 | | S'; MSB bit 6 = STATUS_CS |
| RI | 0x17 | 0x93 | 0x7c | the transmitter's Ri (16 bits) |
| CS_MSB / CS_LSB | 0x18 / 0x19 | 0x94 / 0x95 | | |
| CYA | | | 0x7f | |
| KEY_CTRL | 0x9a | 0xea | | LOCAL_KEYS 0, AUTOINC 1, WRITE16 4, PKEY_RELOAD_TRIGGER 5, PKEY_LOADED 6 |
| KEY_DEBUG0..2 | 0x9b-0x9d | 0xeb-0xed | | |
| KEY_HDCP_KEY_0..3 | 0x9e-0xa1 | 0xee-0xf1 | | key data, four words at a time |
| KEY_HDCP_KEY_TRIG | 0xa2 | 0xf2 | | LOAD_HDCP_KEY bit 8 |
| KEY_SKEY_INDEX | 0xa3 | 0xf3 | | |

CTRL bits: RUN 0, CRYPT_ENABLED 1, ONEONE_ENABLED 3, AN_VALID 8, R0_VALID 9, SPRIME_VALID 10, MPRIME_VALID 11, SROM_ERR 13.

**KFUSE** (the fuse block that holds the HDCP device keys, `kfuse.c`): PD 0x24 (bit 0, 1 = powered down), STATE 0x80 (DONE bit 16,
CRCPASS bit 17), KEYADDR 0x88 (AUTOINC bit 16), KEYS 0x8c, CG1 0x90 (sensing enable on some SoCs). The key data is 144 words.
Read them: enable the KFUSE clock; PD = 0; wait 2 µs; KEYADDR = AUTOINC; poll STATE.DONE every 10 ms, at most 50 times; fail
unless CRCPASS; read 144 words from KEYS; PD = 1.

**Key load** (`hdmihdcp.c`, `load_kfuse`):

1. KEY_CTRL = LOCAL_KEYS; then set PKEY_RELOAD_TRIGGER | LOCAL_KEYS.
2. Poll PKEY_LOADED (up to 100 tries, 1-2 µs apart).
3. KEY_SKEY_INDEX = 0.
4. Wait for KEY_DEBUG0 bit 0 to clear (up to 6 tries, 1 ms apart).
5. For each group of four words of the KFUSE data: write KEY_HDCP_KEY_0..3; KEY_HDCP_KEY_TRIG = 0x100; KEY_CTRL = LOCAL_KEYS |
   WRITE16 (plus AUTOINC after the first group); poll KEY_CTRL until bit 4 clears.

**Authentication** (transmitter side of HDCP 1.4, downstream Tegra124/210 flow). DDC address 0x74 (8-bit form) is the receiver's
HDCP port; its registers are defined by the HDCP 1.4 specification:

1. Write BKSV = 0 with the REPEATER bit as the receiver reports it (BCAPS bit 6).
2. Load the keys (above); wait 20-25 ms.
3. CTRL |= RUN. Poll for AN_VALID or SROM_ERR (13 polls, 10-15 µs apart); SROM_ERR means the keys did not load. Sleep 25 ms.
4. Read AKSV and AN. AKSV must have exactly 20 bits set.
5. Over DDC: write Ainfo (offset 0x15) with the 1.1 features bit if the receiver's BCAPS advertises them, An (0x18, 8 bytes) and
   Aksv (0x10, 5 bytes); read Bksv (0x00, 5 bytes) and check it has 20 bits set.
6. Write BKSV to the transmitter; poll CTRL.R0_VALID; wait 100 ms.
7. Compare R0: read Ri' (0x08, 2 bytes) from the receiver and RI from the transmitter; retry up to 3 times. A value of 0 is a
   failure.
8. CTRL |= CRYPT_ENABLED, plus ONEONE_ENABLED when the receiver supports HDCP 1.1 features.
9. Repeater: poll BCAPS (0x40) for the KSV-list-ready bit, read BSTATUS (0x41), the KSV FIFO (0x43, 5 bytes per device) and V'
   (0x20, five 4-byte words). The transmitter computes M0 for the SHA-1 check: set CMODE = READ_M and poll CTRL.MPRIME_VALID,
   then read MPRIME. The S' check uses CMODE = READ_S and SPRIME_VALID.
10. While the link is up, re-check Ri every 1.5 s; after a failure, retry from step 1 after 1 s. To stop, CTRL = 0.

The SHA-1 of the KSV list with M0 and the revocation (SRM) check are the transmitter software's job (HDCP 1.4 specification).

**DisplayPort HDCP 1.x on the SOR** (downstream `hdcp/dphdcp.c`, DPCD offsets from downstream `dc/dp.h`, which are the DisplayPort
HDCP 1.3 addresses). The transmitter side uses the SOR (DP) registers of the table above and the same key load; the receiver is
reached over AUX instead of DDC: Bksv 0x68000 (5 bytes), R0' 0x68005 (2 bytes), Aksv 0x68007 (5), An 0x6800c (8), V' 0x68014 (20),
Bcaps 0x68028 (bit 0 HDCP capable, bit 1 repeater), Bstatus 0x68029 (bit 0 ready, bit 1 R0' available, bit 2 link integrity
failure, bit 3 re-authentication request), Binfo 0x6802a (2 bytes; bit 7 too many devices, bit 11 too deep a cascade), KSV FIFO
0x6802c, Ainfo 0x6803b. The sequence on Tegra210 (no trusted OS):

1. Read Bcaps. DP_HDCP BKSV = 0 with the REPEATER bit from Bcaps; load the keys; wait 20-25 ms.
2. DP_HDCP_CTRL |= RUN; poll for AN_VALID or SROM_ERR as for HDMI; wait 25 ms; read AKSV (20 bits set) and AN.
3. Write An and Aksv over AUX, then read Bksv (20 bits set).
4. Write BKSV to the transmitter; poll R0_VALID; wait 100 ms (R0' must not be read sooner after Aksv is written).
5. Without a repeater: compare DP_HDCP_RI with R0' up to 3 times; then DP_HDCP_CTRL |= CRYPT_ENABLED (there is no 1.1 mode on DP).
6. Wait 100 ms, read Bstatus; for a repeater wait for READY (the sink raises CP_IRQ, bit 2 of the DPCD device service IRQ vector,
   at DPCD 0x201, which the driver clears by writing 4), then read Binfo, the KSV FIFO in 15-byte AUX reads and V', and check them as for HDMI.

The HDCP 2.2 DPCD block at 0x69000 that the same file uses goes through the trusted OS and TSEC and is out of scope.

### 12.14 LVDS through the SOR (Tegra124)

Mainline declares LVDS support for the Tegra124/132 SOR but has no LVDS code. The Android Tegra kernel
(`android.googlesource.com/kernel/tegra`, commit a075f8ab, `drivers/video/tegra/dc/lvds.c` and `sor.c`) drives it; field names
are from the downstream `sor_regs.h`.

SOR_LVDS register (word 0x1c):

| Bits | Field | Meaning |
|---|---|---|
| 30:28 | ROTDAT | data rotation |
| 27:24 | ROTCLK | clock rotation |
| 21 | PLLDIV | 0 = divide by 7 |
| 19 | BALANCED | |
| 18 | NEW_MODE | |
| 17 | DUP_SYNC | |
| 16 | LVDS_EN | |
| 15 | LINKACTB | link B active |
| 14 | LINKACTA | link A active |
| 13:12 | MODE | 0 = LVDS |
| 11 | UPPER | |
| 9 / 8 | PD_TXCB / PD_TXCA | clock lane of link B / A: 1 = disabled |
| 7:4 | PD_TXDB_3..0 | data lanes of link B: 0 = enabled, 1 = disabled |
| 3:0 | PD_TXDA_3..0 | data lanes of link A |

Other values: STATE1 PROTOCOL (bits 11:8) LVDS_CUSTOM = 0; CLK_CNTRL DP_LINK_SPEED field (from bit 2) = 7 for LVDS; SEQ_INST
LANE_SEQ_RUN bit 18 and HALT bit 15; DP_SPARE SEQ_ENABLE bit 0, PANEL_INTERNAL bit 1, SOR_CLK_SEL bit 2 (1 = macro clock, 0 =
safe clock).

Enable:

1. Start the DC on this head with WRITE_MUX_ACTIVE: DISP_TIMING_OPTIONS = VSYNC_H_POSITION(1), DISPLAY_COMMAND = C_DISPLAY.
2. Configure the SOR head state with protocol LVDS_CUSTOM. CSTM: ROTCLK = 2, LVDS_EN. Backlight PWM 1024/1024.
3. DC STATE_CONTROL = 0x9f00 then 0x9f (update then activate the general, window and cursor state).
4. DC_CMD_DISPLAY_POWER_CONTROL = PW0..PW4 | PM0 | PM1; DC_DISP_DISP_WIN_OPTIONS = SOR_ENABLE.
5. PLL3 PLLVDD_MODE = 1.8 V.
6. PLL1 = TERM_COMPOUT | TMDS_TERM.
7. PLL2: SEQ_PLLCAPPD override set, SEQ_PLLCAPPD_ENFORCE cleared.
8. SOR_LVDS = LINKACTA | UPPER | PD_TXCB | PD_TXDB_0..3 (link B off), data lanes A0-A2 enabled; A3 also enabled except on 18-bit
   panels that do not use the fourth pair.
9. LANE_DRIVE_CURRENT = 0x40404040.
10. Pad power-up: (a) PLL2 PORT_POWERDOWN | BANDGAP_POWERDOWN | SEQ_PLLCAPPD_ENFORCE set; PLL0 PWR off and VCOPD set; DP_PADCTL0
    PAD_CAL_PD set. (b) Release the pad's I/O deep power-down; wait at least 5 µs. (c) Clear BANDGAP_POWERDOWN; wait at least 20 µs.
    (d) PLL0 PWR on, VCOPD cleared; clear SEQ_PLLCAPPD_ENFORCE; wait 200 µs. (e) Clear PORT_POWERDOWN.
11. SEQ_INST(0) = LANE_SEQ_RUN | HALT; DP_SPARE = SEQ_ENABLE | PANEL_INTERNAL | SOR_CLK_SEL macro.
12. Lane sequencer power-up (TRIGGER | SEQUENCE_DOWN | POWER_STATE_UP, DELAY 15); link speed 7.
13. Attach: STATE1 head ownership (SUBOWNER both) and update; SUPER_STATE1 = SLEEP | SAFE | ATTACHED and super-update; poll
    TEST.ATTACHED; then the NORMAL mode, then AWAKE (the same attach sequence as section 12.11).
14. CLK_CNTRL = SINGLE_PCLK | link speed 7; select the SOR clock (1); power state PU (SOR_PWR); poll SOR_PWR MODE = NORMAL.

The DC clock parent is set to the pixel clock (no shift divider). Disable: switch to the safe clock, power the SOR down, turn the
clock off and assert the reset.

## 13. Video and other engines

- **VIC** (all chips from Tegra124): Falcon (RISC-V on Tegra264) compositor; see 7.5 and 8. Context isolation (per-process stream
  IDs) is usable when the chip supports stream IDs and the firmware is RISC-V or a "new" Falcon firmware (FCE data offset 0 or
  0xa5a5a5a5). Engine stream-ID register offset 0x30 (THI_STREAMID0) for the SETSTRMID opcode.
- **NVDEC** (Tegra210+): Falcon (RISC-V on Tegra234). Stream-ID register offset as VIC. TRANSCFG at 0x2c44.
- **NVJPG** (Tegra210): Falcon; clock only (no reset); no context isolation; no stream-ID offset.
- **NVENC** (Tegra210, 186, 194, 234), **OFA** (Tegra234), **NVJPG1** (Tegra234): Falcon engines that mainline does not drive.
  NVIDIA's nv-oot drivers (`nvenc.c`, `ofa.c`, `nvjpg.c`) boot them exactly like VIC/NVDEC on Falcon: TRANSCFG and
  THI_STREAMID0 (where stream IDs are supported, Tegra186+), Falcon boot from `nvidia/tegraNNN/nvenc.bin`, `ofa.bin`,
  `nvjpg.bin` (all present in linux-firmware for the chips listed in section 8.1), wait for idle. OFA first needs its safety RAM
  initialised (section 5.8). Reported versions: 0x21, 0x18, 0x19, 0x23.
- **gr2d/gr3d**: section 11.

The engines are opened through CHANNEL_OPEN with their class (section 17). Their method interfaces (the firmware ABI) are in
[Tegra.VideoEngines.md](Tegra.VideoEngines.md): VIC 4.x (Tegra186-234) and VIC 5.1 (Tegra264) configuration structures, NVDEC
decode for MPEG-1/2, MPEG-4, VC-1, H.264, HEVC, VP8, VP9 and AV1 picture set-up, NVJPG decode, and the NVENC class C5B7 methods.
The NVENC driver structures (`nvenc_drv.h` in open-gpu-doc: picture set-up, rate control and statistics for H.264, H.265, VP8, VP9
and AV1, and the per-revision magic value) are in [Tegra.Nvenc.md](Tegra.Nvenc.md); no program drives NVENC on Tegra, so which
revision a Tegra firmware implements is open (section 19).

**Firmware for the Tegra234 RISC-V NVDEC.** linux-firmware has no `nvidia/tegra234/nvdec.bin` (its Tegra234 directory holds
nvenc, nvjpg, ofa and vic). The boot loader places the NVDEC firmware in memory-controller carveout 1, and both mainline and
nv-oot (`nvdec.c`) read the carveout base from the memory controller and boot the boot-loader and OS images from fixed descriptor offsets in
it (section 8.4). The image itself comes from NVIDIA's L4T boot-loader package; its container format is not published.

## 14. Interrupts

### 14.1 host1x syncpoint interrupts

- Arm: write the threshold to SYNCPT_INT_THRESH(id), then `1 << (id % 32)` to SYNCPT_THRESH_INT_ENABLE_CPU0(id / 32). If the value was
  already reached, handle it directly.
- Service (per interrupt line): for each 32-bit status word `n` that the line serves: v = INT_STATUS(n); if v != 0: write v to
  INT_DISABLE(n), write v to INT_STATUS(n), then handle each set bit (syncpoint 32n + bit) by completing the fences whose threshold has
  been reached, and re-arming for the next pending threshold.
- Which words a line reads:
  - 64-bit CPUs, except HW06/HW07: line `k` reads the word pairs (2m, 2m+1) with one 64-bit read, for m = k, k + lines,
    k + 2 x lines, ... while m < ceil(syncpoints / 64). With one line, that is every pair.
  - 64-bit CPUs on HW06/HW07 (Tegra186/194, one line): the status array is not 64-bit aligned. Read word 0 alone. Then read pairs
    (i, i+1) for i = 1, 3, 5, ... while i < syncpoints/32 - 1. Then read the final word i alone.
  - 32-bit CPUs: line `k` reads single words n = k, k + lines, ...
- Disable a syncpoint: write its bit to INT_DISABLE and to INT_STATUS.

### 14.2 Display

- DC: read DC_CMD_INT_STATUS, write the value back; FRAME_END (frame counter), VBLANK (vblank event), WIN_x_UF (underflow), WIN_x_OF,
  HEAD_UF (nvdisplay underflow). VBLANK is enabled in INT_ENABLE at CRTC enable but left out of INT_MASK. Turning vblank events on
  sets VBLANK in DC_CMD_INT_MASK, and turning them off clears it (`dc.c`).
- HDMI and SOR: INT_STATUS written back; CODEC_SCRATCH0 (audio format change, sections 12.8 and 12.11). The scratch register
  carries the HDA stream format (the standard HDA format word, `hda.c`):
  - the NON_PCM type bit;
  - base 44.1 or 48 kHz, times (MULT + 1), divided by (DIV + 1);
  - BITS code: 0 = 8, 1 = 16, 2 = 20, 3 = 24, 4 = 32 bits; any other code warns and is taken as 8;
  - channels = CHANNELS + 1.

  Quirk: the reference computes base x ((mult + 1) / (div + 1)) with integer division. Any rate with a divider, such as 32 kHz
  (48 x 2/3) or 22.05 kHz, therefore decodes as 0 Hz, and the audio setup then skips it. Compute base x (mult + 1) / (div + 1).
- DPAUX: section 12.12.
- DSI: no interrupt use in the reference; transfers poll.

### 14.3 Integrated GPU

One "stall" line for the whole GPU (the PMC/MC interrupt tree of the discrete chips). GK20A/GM20B privring: 0x120058 (section 7.8).
GV11B adds a "nonstall" line; GA10B has three stalling lines and one non-stalling line, one per subtree of its vector interrupt
tree ([Tegra.IntegratedGpus.md](Tegra.IntegratedGpus.md) section 7).

## 15. Power, clocks, thermal, reset

### 15.1 Runtime power summary

| Block | Suspend | Resume |
|---|---|---|
| host1x | stop interrupts, save syncpoints, assert reset (not Tegra186), 1-2 ms, clock off | clock on, deassert, VM tables, restore syncpoints, interrupts |
| DC | assert reset, power partition off, clock off | power partition sequence (clock, reset, unclamp) or clock on + deassert |
| Hub | assert "misc"; head, hub, dsc, disp clocks off | clocks on (disp, dsc, hub, heads); deassert "misc" |
| HDMI | assert reset, 1-2 ms, clock off | clock on, 1-2 ms, deassert |
| SOR | assert reset, 1-2 ms, clock off | clock on, 1-2 ms, deassert. Init: assert, clock on, 1-3 ms, deassert; enable "safe" and "dp" |
| DPAUX | assert, 1-2 ms, clocks off | clocks on, 1-2 ms, deassert, 1-2 ms |
| DSI | assert reset, 1-2 ms, "lp" and module clocks off, supply off | supply on, clocks on, 1-2 ms, deassert |
| gr2d | assert "mc" only, clock off | clock on, deassert |
| gr3d | assert resets, 10-20 µs, clocks off | power domains, clocks, deassert |
| VIC | assert reset, 2-4 ms, clock off | clock on, 10-20 µs, deassert, 10-20 µs, boot |
| NVJPG | clock off | clock on, 20-30 µs, boot |

### 15.2 GPCPLL (GK20A)

Rate: `rate = parent x N / (M x pl_to_div(PL)) / 2` (the PLL produces GPC2CLK; the GPC clock is half; nouveau reports kHz).

GK20A PL to divider, indexed from PL 0: PL 0..14 -> 1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 12, 16, 20, 24, 32. A PL of 15 or more gives
divider 1. Divider to PL: the first PL (0..13) whose divider is >= the wanted one, otherwise 14. Because PL 10-11 repeat 12 and 16,
the search never returns them.

Limits: GK20A VCO 1000-2064 MHz, U (reference / M) 12-38 MHz, M 1-255, N 8-255, PL 1-32. GM20B VCO 1300-2600 MHz, U 12-38.4 MHz, PL 1-31
with divider = PL.

Coefficient search for a target rate:

1. target = 2 x rate (kHz); target VCO = target + target / 50; max VCO = max(VCO max, target VCO).
2. Divider range: high = ceil(max VCO / target VCO), low = floor(min VCO / target VCO), each clamped to [min PL, max PL] and
   converted from a divider to a PL index.
3. For PL from low to high: target VCO = target x div(PL); for M from min to max: U = parent / M (stop when U < min U, skip when U >
   max U); for N from floor(target VCO x M / parent) to ceil(target VCO x M / parent) within [min N, max N]: VCO = parent x N / M must
   be within [min VCO, max VCO]; result = (VCO + div / 2) / div; keep the smallest |result - target|; stop at an exact match. The
   first candidate is M = max M, N = min N, PL = min PL.

Dynamic ramp ("slide") to a new N with the same M and PL:

1. If N is unchanged, done.
2. NDIV_SLOWDOWN |= SLOWDOWN_USING_PLL; wait 1 µs.
3. Write the new N into COEFF; wait 1 µs. (GM20B: write SDM_DIN_NEW in CFG2 before, and SDM_DIN after.)
4. NDIV_SLOWDOWN |= EN_DYNRAMP.
5. Poll GPC_BCAST_NDIV_SLOWDOWN_DEBUG bit 24 (DYNRAMP_DONE_SYNCED) for up to 500 µs.
6. Clear SLOWDOWN_USING_PLL and EN_DYNRAMP; read back.

Enable (GK20A): CFG |= ENABLE; read back; if LOCK_DET_OFF is set clear it; poll CFG.LOCK (300 µs); SEL_VCO |= GPC2CLK_OUT. Disable:
SEL_VCO clear, CFG ENABLE clear, read back.

Program M/N/PL (GK20A):

1. GPC2CLK_OUT VCODIV = 2 (/2), written twice and read back; wait 2 µs.
2. Disable the PLL; write COEFF; enable.
3. Wait 2 µs; VCODIV = 1 (written twice).

With sliding: if enabled with the same M and PL, slide to the new N. Otherwise slide down to N_lo = ceil(M x min VCO / parent),
program the new M/PL with N_lo, then slide up to N. A failed slide falls back to direct programming.

Ramp step constants (CFG2 PLL_STEPA, CFG3 PLL_STEPB) by parent rate: 12, 12.8 or 13 MHz: 0x2b / 0x0b; 19.2 MHz: 0x12 / 0x08; 38.4 MHz:
0x04 / 0x05.

Init: clear CFG.IDDQ; read back; wait 5 µs; GPC2CLK_OUT = init value; step constants; program performance state 0. Fini: slide to N_lo;
disable; set IDDQ.

Performance states, GK20A (kHz, voltage index 0..14): 72000, 108000, 180000, 252000, 324000, 396000, 468000, 540000, 612000, 648000, 684000,
708000, 756000, 804000, 852000. The parent rate is the Tegra "gpu" clock.

### 15.3 GPCPLL in noise-aware mode (GM20B)

Constants: DFS_DET_RANGE 6, SDM_DIN_RANGE 12; detection coefficient slope -165230 and offset 214007; VCO_CTRL = 0x7 << 3.

- Detection coefficient: coeff = round((round(mV x slope / 1000) + offset) / 1000), at most 0x7f.
- ext_cal = round((uV - uvdet_offs) / uvdet_slope); det_max = 0 (fixed).
- N for a voltage: det_delta = min(round((uV - offs) / slope) - ext_cal, det_max) x coeff; n = (n_eff << 6) - det_delta, clamped to
  [1 << 6, max_N << 6]; n_int = n >> 6; rem = ((n & 0x3f) << 7) - 4096; sdm_din = (rem >> 8) & 0xff.
- Enable: CFG |= ENABLE; read back; wait 40 µs; CFG |= SYNC_MODE; read back; SEL_VCO set (no lock poll).
- Disable: clear SEL_VCO, SYNC_MODE, then ENABLE.
- Program: if only PL changes (same M, N, SDM and the PLL is on) and old PL & new PL == 0, first write the intermediate PL =
  min(old | lowest set bit of new, new | lowest set bit of old), then the new PL (glitchless divider change). Otherwise disable,
  write coefficients, enable; with VCODIV2/VCODIV1 around it as GK20A.
- Change of rate and voltage: if the voltage changes and the current frequency is above safe_fmax_vmin, first slide to a safe PLL
  setting: rate x 0.9 if above safe_fmax, doubled; nsafe = M x rate / parent; raise PL if nsafe is below the minimum N. Then program
  coefficient 0, ext_cal, the new coefficient and DFS detection; slide to the target.
- Program the coefficient: DVFS2 |= EXT_STROBE; DVFS0 COEFF; wait 1 µs; clear EXT_STROBE.
- Program ext_cal: DVFS2 low 7 bits = cal; wait 1 µs; if DVFS1 bit 25 is clear, set bits 25 and 16 of DVFS1.
- DFS detection: strobe; DVFS0 = COEFF | DET_MAX; wait 1 µs; strobe off; ext_cal.
- DVFS init: DVFS1 |= EN_DFS; CFG3 VCO_CTRL. If the calibration is fused: DVFS1 |= EN_DFS_CAL and use the fused slope/offset.
  Otherwise set EN_DFS_CAL, poll CAL_DONE (10 µs), slope = 10000 µV, offset = current µV - DFS_TESTOUT x 10000.
- Init: clear IDDQ; wait 5 µs; GPC2CLK_OUT init; BYPASSCTRL_SYS bit 0 clear; step constants; if (0x021944 & 3) == 0: 0x021944 |= 2 and
  0x021948 |= 1; 0x020160: clear bits 21:16; DVFS init with the current voltage; program pstate 0.
- Fuse calibration: slope = SLOPE_INT x 1000 + SLOPE_FRAC; offset = INTERCEPT_INT x 1000 + INTERCEPT_FRAC x 100 (µV), used when FUSE_REV
  != 0.
- With speedo id != 0: min M = max M = ceil(max U / parent kHz); if that is 0 use the legacy (GK20A) computation.
- safe_fmax_vmin = 0.9 x the highest pstate frequency that runs at the lowest voltage.

Performance states, GM20B (kHz): 76800, 153600, 230400, 307200, 384000, 460800, 537600, 614400, 691200, 768000, 844800, 921600, 998400.
Speedo 0 parts drop the last state and use the plain GK20A calculation.

GP10B: the GPU clock is a Tegra clock ("gpu"); rates are set by rounding and setting that clock. Performance states (kHz): 114750, 216750,
318750, 420750, 522750, 624750, 726750, 828750, 930750, 1032750, 1134750, 1236750, 1300500; init uses the last.

### 15.4 Voltage (GK20A, GM20B)

The "vdd" regulator is set to the voltage of the performance state (maximum 1.2 V). Raise the voltage before raising the frequency
and lower it after lowering the frequency.

Voltage model (`volt/gk20a.c`, T = -10 (temperature in the model's units), coefficients per state c0..c5, speedo from the fuses):

```
cvb_mv = round((round(c2 * speedo / 100) + c1) * speedo / 100) + c0
t      = round(c3 * speedo / 100) + c4 + round(c5 * T / 10)
mv     = round(t * T / 10) + cvb_mv
uV     = max(ceil(mv / 1000) * 1000, vmin)
```

The coefficients give the voltage in µV (c0 = 1209886 is about 1.21 V); the result is rounded up to a whole millivolt. The
rounding helpers are round-to-nearest; speedo is scaled by 100 and the temperature by 10.

GK20A coefficients (one row per performance state):

| kHz | c0 | c1 | c2 | c3 | c4 | c5 |
|---|---|---|---|---|---|---|
| 72000 | 1209886 | -36468 | 515 | 417 | -13123 | 203 |
| 108000 | 1130804 | -27659 | 296 | 298 | -10834 | 221 |
| 180000 | 1162871 | -27110 | 247 | 238 | -10681 | 268 |
| 252000 | 1220458 | -28654 | 247 | 179 | -10376 | 298 |
| 324000 | 1280953 | -30204 | 247 | 119 | -9766 | 304 |
| 396000 | 1344547 | -31777 | 247 | 119 | -8545 | 292 |
| 468000 | 1420168 | -34227 | 269 | 60 | -7172 | 256 |
| 540000 | 1490757 | -35955 | 274 | 60 | -5188 | 197 |
| 612000 | 1599112 | -42583 | 398 | 0 | -1831 | 119 |
| 648000 | 1366986 | -16459 | -274 | 0 | -3204 | 72 |
| 684000 | 1391884 | -17078 | -274 | -60 | -1526 | 30 |
| 708000 | 1415522 | -17497 | -274 | -60 | -458 | 0 |
| 756000 | 1464061 | -18331 | -274 | -119 | 1831 | -72 |
| 804000 | 1524225 | -20064 | -254 | -119 | 4272 | -155 |
| 852000 | 1608418 | -21643 | -269 | 0 | 763 | -48 |

GM20B, speedo id 0 (12 states; c3..c5 = 0; c2 = 1632 for every row), (c0, c1): (1786666, -85625), (1846729, -87525), (1910480,
-89425), (1977920, -91325), (2049049, -93215), (2122872, -95095), (2201331, -96985), (2283479, -98885), (2369315, -100785), (2458841,
-102685), (2550821, -104555), (2647676, -106455).

GM20B noise-aware (speedo id >= 1, 13 states): c0 = 814294, 856185, 898077, 939968, 981860, 1023751, 1065642, 1107534, 1149425, 1191317,
1233208, 1275100, 1316991; c1..c5 = 8144, -940, 808, -21583, 226 for every row.

GM20B minimum voltage by speedo id 0..4: 950000, 840000, 818750, 840000, 810000 µV; other speedo ids are not supported.

### 15.5 GPU frequency scaling (GK20A)

nouveau's GK20A PMU support samples the PMU idle counters: counter 0 (total) with CTRL = ALWAYS and threshold 0x7fffffff, counter 4
(busy) with mask GR | CE2 and CTRL = BUSY. Every 100 ms (starting 2 s after init) it reads both counts (resetting them by writing bit
31), computes the load, and moves towards a target of 70 % (maximum 90 %, smoothing 1). The "devfreq" variant (gk20a clock) uses the
same counters every 50 ms with an "on demand" policy: up threshold 45 %, down differential 5 %; utilisation normalised to 1000
(overflow counts as 1000); the target state is the first performance state at or above the requested frequency.

NVIDIA's nvgpu programs and reads the same counters the same way, which confirms their meaning (`gk20a/pmu_gk20a.c`
`gk20a_pmu_init_perfmon_counter`, `common/pmu/pmu_perfmon.c`, register layout in `include/nvgpu/hw/gk20a/hw_pwr_gk20a.h`; GM20B and
GP10B use the same functions):

| Register | Offset | Fields |
|---|---|---|
| PWR_PMU_IDLE_MASK(i) | 0x10a504 + 16i | GR bit 0, CE_2 bit 21: the units whose busy signal counter i counts |
| PWR_PMU_IDLE_COUNT(i) | 0x10a508 + 16i | VALUE bits 30:0; writing RESET (bit 31) clears the counter |
| PWR_PMU_IDLE_CTRL(i) | 0x10a50c + 16i | VALUE bits 1:0 (BUSY 2 = count cycles when a masked unit is busy, ALWAYS 3 = count every cycle), FILTER bit 2 (0 = disabled) |
| PWR_PMU_IDLE_THRESHOLD(i) | 0x10a8a0 + 4i | VALUE bits 30:0 |
| PWR_PMU_IDLE_INTR | 0x10a9e8 | EN bit 0 |
| PWR_PMU_IDLE_INTR_STATUS | 0x10a9ec | INTR bit 0 (set when counter 0 passes its threshold; write 1 to clear) |
| PWR_PMU_IDLE_MASK_1(i) | 0x10aa34 + 8i | second mask word |
| PWR_PMU_IDLE_MASK_SUPP(i), MASK_1_SUPP(i), CTRL_SUPP(i) | 0x10a9f0 + 8i, 0x10a9f4 + 8i, 0x10aa30 + 8i | the power-gating engine's copies |

nvgpu's assignment: counter 3 = GR | CE2 busy (with MASK_1 copied from MASK_1_SUPP(0)), counter 6 = always (these two feed the
PMU firmware's perfmon), counters 1 and 2 = busy and always for raw readings, counters 4 and 0 = busy and always for the host's
load estimate, with IDLE_INTR disabled and threshold 0x7fffffff on counter 0. Load in 1/1000 = busy(4) x 1000 / total(0), 1000 if
total is 0 or busy > total; both counters are reset after each reading and the interrupt status is cleared if set. All counters
use the BUSY or ALWAYS mode with the filter disabled.

### 15.6 Display clocks and power

- DC power partitions DIS/DISB (Tegra114-210), handled through the PMC "powergate" sequence.
- The SOR needs its I/O pad enabled in the PMC (HDMI_DP0..3 pads on nvdisplay; HDMI or LVDS on older chips) and the "safe" clock
  as parent whenever the PLL is not running.
- DPAUX clock parent at 270 MHz.
- DSI uses PLL_D (and PLL_D2 on some boards) and its "lp" clock for low-power mode.
- Thermal: none of these drivers reads a temperature; the GPU voltage model uses a fixed temperature (section 15.4).

## 16. Quirks and workarounds

- **gr2d reset hang**: asserting the 2D reset while the engine is idle hangs host1x's command processor; only the MC client reset is
  asserted on suspend, and the HEG power domain resets 2D.
- **Tegra20 auto-ack timeout**: CTXSW_TIMEOUT_CFG must be 0xff, or gr2d hangs on Tegra20. IP_BUSY_TIMEOUT = 0 avoids dropped writes.
- **Tegra186 host1x reset**: never asserted (`skip_reset_assert`).
- **Tegra186/194 syncpoint status alignment**: the first INT_STATUS word is not 64-bit aligned; read it with a 32-bit access.
- **MLOCK enforcement**: Tegra186/194 do not enforce MLOCKs by default; on Tegra234+ a hung job must have its MLOCK released through
  the common region, and cancelled jobs must be skipped with RESTART_W rather than 0x1bad0000 no-op writes (which would violate MLOCK
  enforcement).
- **Pre-Tegra186 gathers** use 32-bit addresses: gathers must live below 4 GiB of IOVA.
- **DC vblank syncpoints** 26/27 are in use by the boot loader's DC on HW01/02 until the DC has been reset.
- **Bootloader-enabled DSI**: if DSI_POWER_CONTROL is already set when the output is enabled, disable the controller first;
  otherwise the panel initialisation commands are not sent correctly.
- **DSI clock**: the DC clock is set to plld / 2 and the shift divider to 8 x mul / (div x lanes) - 2, which with the shift-divider
  formula pclk = DC clock x 2 / (divider + 2) yields pclk = plld x div x lanes / (8 x mul), the pixel rate matching the bit clock.
  plld / 2 is the fixed ÷2 output pll_d_out0, and PLL_D runs at the per-lane bit rate (section 12.9).
- **Legacy window filters**: Tegra20 window A has no filters; Tegra20 window C has no vertical filter (`has_win_a_without_filters`,
  `has_win_c_without_vert_filter`). Tegra20/30 window B's vertical filter uses a separate memory client
  (`has_win_b_vfilter_mem_client`) whose bandwidth must be requested.
- **Tiled bandwidth**: Tegra30/114 need twice the memory bandwidth for tiled planes (`plane_tiled_memory_bandwidth_x2`).
- **X formats on legacy blending chips** are programmed as their alpha twins (section 12.1).
- **nvdisplay scaler taps**: the reference computes 2 or 5 taps from PIPE_CAPC/CAPE but always writes 5 taps. NVIDIA's downstream
  driver (`nvdisp/nvdisp_win.c`, `nvdisp/hw_win_nvdisp.h`) uses the capability: 5 taps (H_TAPS_5 = 0x20, V_TAPS_5 = 0x4 in
  register 0x70e) when the scaled width is below PIPE_CAPC's 5-tap 4:4:4 maximum, 2 taps (H_TAPS_2 = 0x8, V_TAPS_2 = 0x1) when it is
  below PIPE_CAPE's 2-tap 4:4:4 maximum, and otherwise rejects the configuration. Follow the downstream rule: 5 taps beyond the
  CAPC limit exceed the line buffer.
- **nvdisplay CROPPED_POINT**: the reference writes src.y into OFFSET_X (bits 15:0) and src.x into OFFSET_Y (bits 31:16). The
  downstream header defines CROPPED_POINT (0x806) with H_OFFSET in bits 15:0 and V_OFFSET in bits 31:16, and the downstream driver
  writes the horizontal offset to bits 15:0, so the mainline driver is wrong. Write x to 15:0 and y to 31:16. With zero offsets
  the two agree, which is why the bug is invisible in normal use.
- **SOR lane polling**: the LANE_SEQ_CTL polls in the HDMI enable have no timeout in the reference; add one.
- **SOR HDMI input range**: ARM_VIDEO_RANGE_LIMITED is set for modes below 75 MHz (HDMI block: FULL for 720x480/576 and LIMITED
  otherwise); these follow the reference, not the CEA rules for the AVI quantisation range.
- **HDA format decode**: the reference computes the sample rate as base x ((mult + 1) / (div + 1)) with integer division. That is
  wrong whenever the multiplier is not a multiple of the divider: 32 kHz (48 kHz x 2/3) and every divided rate decode as 0 Hz, and
  the SOR/HDMI audio setup then skips them. Compute base x (mult + 1) / (div + 1).
- **SOR power-down tail never runs**: `tegra_sor_power_down` returns success as soon as SOR_PWR.TRIGGER clears. So its safe-clock
  switch and the PLL2 PORT_POWERDOWN, PLL0 VCOPD/PWR and PLL2 SEQ_PLLCAPPD writes are unreachable (section 12.11). Run them.
- **DP AUX read interval**: when TRAINING_AUX_RD_INTERVAL is non-zero, the reference computes 4 ms x field but never stores it. So
  channel equalisation (and clock recovery before DPCD 1.4) reads the lane status with no wait at all. Use the computed interval.
- **DP fast training is dead code**: the training state, including its "clock recovered" and "equalised" flags, is reset just before
  the fast-training validity check, so the check always fails and full training runs every time.
- **DP downgrade only lowers the rate**: a failed clock recovery or equalisation retries at the next lower rate, down to 1.62 Gbps,
  and never with fewer lanes. A link with a bad lane therefore fails.
- **DSI generic read responses**: the host-transfer path decodes only DCS short read responses (0x21/0x22), not generic ones
  (0x11/0x12), which fail with -EPROTO.
- **DSI RGB666 formats**: the reference treats Linux's RGB666 (loosely packed, 24 bits) as the packed 18-bit stream (code 1,
  9/4 bytes) and RGB666_PACKED as the loosely packed one (code 2, 3 bytes), names code 1 "18NP" and code 2 "18P" (both the reverse
  of NVIDIA's names), and always sends pixel data type 0x3E. Use the corrected table in section 12.9.
- **HDMI block DISP_SIGNAL_OPTIONS0**: written as a whole (= H_PULSE2_ENABLE), clearing any other signal options.
- **DP watermark**: the reference computes the watermark as (ratio x tu x (f - ratio) / f + error) / f + bpp / 8 + 2, caps it
  at 30, and also caps it at hdisplay x bpp x lanes x 8, which never binds. NVIDIA's downstream `dp.c` uses
  (ratio x tu x (f - ratio) / f + error) / f + bpp / 4 - 1, and its second cap is the number of symbols per line,
  hactive x bpp / (8 x lanes) (a division, not a product); when either cap is exceeded it clamps to the cap and returns false, but both callers (`dp.c`) ignore that result, so in effect it
  clamps too.
  The mainline second cap is a bug (multiplication in place of division). Mainline and downstream also differ in the constant
  terms; the hblank and vblank symbol formulas are the same. Use the downstream formula, which is the one NVIDIA ships.
- **GK20A PMU**: no firmware; only the idle counters are used.
- **GM20B GPC MMU**: without ACR (secure boot), 0x100ce4 must accept 0xffffffff; if it does not read back, the GR init fails.
- **GP10B**: `GP100MmuLayout` must stay on for the GP10B MMU.

## 17. Kernel-to-user interface

### 17.1 Tegra DRM legacy ioctls (`tegra_drm.h`, DRM_COMMAND_BASE + n)

| n | Ioctl | Structure |
|---|---|---|
| 0x00 | GEM_CREATE | {u64 size; u32 flags (TILED bit 0, BOTTOM_UP bit 1); u32 handle (out)} |
| 0x01 | GEM_MMAP | {u32 handle; u32 pad; u64 offset (out)} |
| 0x02 | SYNCPT_READ | {u32 id; u32 value (out)} |
| 0x03 | SYNCPT_INCR | {u32 id; u32 pad} |
| 0x04 | SYNCPT_WAIT | {u32 id; u32 thresh; u32 timeout (ms; 0xffffffff = infinite); u32 value (out)} |
| 0x05 | OPEN_CHANNEL | {u32 client (class); u32 pad; u64 context (out)} |
| 0x06 | CLOSE_CHANNEL | {u64 context} |
| 0x07 | GET_SYNCPT | {u64 context; u32 index; u32 id (out)} |
| 0x08 | SUBMIT | below |
| 0x09 | GET_SYNCPT_BASE | {u64 context; u32 syncpt; u32 id (out)} |
| 0x0a / 0x0b | SET_TILING / GET_TILING | {u32 handle; u32 mode (PITCH 0, TILED 1, BLOCK 2); u32 value (block height log2); u32 pad} |
| 0x0c / 0x0d | SET_FLAGS / GET_FLAGS | {u32 handle; u32 flags (BOTTOM_UP bit 0)} |

SUBMIT: {u64 context; u32 num_syncpts, num_cmdbufs, num_relocs, num_waitchks; u32 waitchk_mask; u32 timeout (ms); u64 syncpts,
cmdbufs, relocs, waitchks (user pointers); u32 fence (out: the syncpoint end value); u32 reserved[5]}. Elements:
cmdbuf {u32 handle, offset, words, pad}; reloc {cmdbuf {u32 handle, offset}, target {u32 handle, offset}, u32 shift, u32 pad};
waitchk {u32 handle, offset, syncpt, thresh}; syncpt {u32 id, incrs}.

### 17.2 New channel interface

| n | Ioctl | Structure |
|---|---|---|
| 0x10 | CHANNEL_OPEN | {u32 host1x_class; u32 flags; u32 context (out); u32 version (out: engine version, section 1.1); u32 capabilities (out: CACHE_COHERENT bit 0); u32 padding} |
| 0x11 | CHANNEL_CLOSE | {u32 context; u32 padding} |
| 0x12 | CHANNEL_MAP | {u32 context; u32 handle; u32 flags (READ bit 0, WRITE bit 1); u32 mapping (out)} |
| 0x13 | CHANNEL_UNMAP | {u32 context; u32 mapping} |
| 0x14 | CHANNEL_SUBMIT | below |
| 0x20 | SYNCPOINT_ALLOCATE | {u32 id (out); u32 padding} |
| 0x21 | SYNCPOINT_FREE | {u32 id; u32 padding} |
| 0x22 | SYNCPOINT_WAIT | {s64 timeout_ns (absolute, CLOCK_MONOTONIC); u32 id; u32 threshold; u32 value (out); u32 padding} |

CHANNEL_SUBMIT: {u32 context; u32 num_bufs; u32 num_cmds; u32 gather_data_words; u64 bufs_ptr; u64 cmds_ptr; u64 gather_data_ptr;
u32 syncobj_in; u32 syncobj_out; syncpt {u32 id; u32 flags; u32 increments; u32 value (out)}}.

- buf: {u32 mapping; u32 flags (SECTOR_LAYOUT bit 0); reloc {u64 target_offset; u32 gather_offset_words; u32 shift}}.
- cmd: {u32 type; u32 flags (must be 0); union of 16 bytes}: type 0 GATHER_UPTR {u32 words; u32 reserved[3] (0)}: take the next
  `words` words of gather data; type 1 WAIT_SYNCPT {u32 id; u32 value; u32 reserved[2]}; type 2 WAIT_SYNCPT_RELATIVE (value relative to
  the job's syncpoint start; only for the job's own syncpoint).
- The kernel copies the gather data, applies relocations, validates with the firewall where used, and submits (section 10). Job
  timeout 10 s; in-fence wait 10 s.

### 17.3 Mesa

Mesa's gallium "tegra" driver does not drive host1x engines. It opens the nouveau render node of the integrated GPU, wraps a nouveau
pipe screen, and forwards all rendering to it. For scanout resources it creates the nouveau resource with the requested modifiers (or
LINEAR if none), exports it as a dma-buf and imports it into the Tegra KMS device with PRIME, so a KMS handle request returns the
Tegra GEM handle. (`tegra_screen.c`; winsys `tegra_drm_winsys.c`.)

### 17.4 Modifiers (`drm_fourcc.h`)

- fourcc_mod_code(vendor, v) = vendor << 56 | v; NVIDIA vendor = 0x03.
- DRM_FORMAT_MOD_NVIDIA_TEGRA_TILED = mod(1): Tegra 2/3/4 16x16-byte tiles.
- DRM_FORMAT_MOD_NVIDIA_BLOCK_LINEAR_2D(c, s, g, k, h) = mod(0x10 | (h & 0xf) | (k & 0xff) << 12 | (g & 3) << 20 | (s & 1) << 22 |
  (c & 7) << 23 | ((s >> 1) & 3) << 26): h = log2 block height in GOBs, k = page kind, g = GOB height/kind generation (0 = Fermi to
  Volta and Tegra K1+, 8-row GOBs), s = sector layout (0 = Tegra, 1 = desktop GPU; bit 22), c = compression.
- DRM_FORMAT_MOD_NVIDIA_16BX2_BLOCK(v) = BLOCK_LINEAR_2D(0, 0, 0, 0, v), v = 0..5 (block height 1..32 GOBs).
- The Tegra driver decodes: LINEAR -> pitch; TEGRA_TILED -> tiled; 16BX2_BLOCK(v) -> block linear, height v; bit 22 (sector layout)
  is masked off first and selects the GPU sector layout (address bit 39) on Tegra194.

### 17.5 nouveau

The integrated GPUs use the normal nouveau user interface (render node, channels, GEM) described for the discrete chips; nouveau's
platform driver binds by compatible string instead of PCI ID.

## 18. Implementation checklist

1. host1x: map the apertures, deassert resets (not Tegra186), program VM/stream-ID tables (HW06+), sync init (USEC_CLK etc. on
   HW01-05, INTR_DEST on HW08+), disable and clear all syncpoint interrupts.
2. Syncpoint allocator (id 0 reserved; 26/27 reserved on HW01/02 until the DCs are reset), CPU increment, threshold interrupts with
   wrap-safe comparison.
3. Channel: push buffer (511 slots + RESTART), CDMA start/stop, submission sequence for the hardware revision (10.5 or 10.6), job
   tracking by syncpoint, timeout recovery with job cancellation.
4. Command validation: relocations, gather size limits, and both firewalls: the host1x one for legacy SUBMIT and the Tegra DRM one
   for CHANNEL_SUBMIT (section 10.7).
5. IOMMU domain shared by the display and engines; carveout for kernel allocations; per-process contexts on Tegra186+.
6. Display controller: clocks, power partition, CRTC enable/disable, timing, windows with DDA scaling and filters, blending (legacy and
   new), cursor, commit; vblank through the interrupt and the vsync syncpoint.
7. Display hub on Tegra186/194: clocks and resets, window ownership, window setup and scaler coefficients, nvdisplay window programming,
   output LUT.
8. Outputs: RGB pin tables; HDMI block (TMDS tables, N/CTS, infoframes, audio via HDA scratch); DSI (D-PHY timing, packet sequences,
   video and command mode, host transfers, MIPI calibration); SOR HDMI (production settings, SCDC) and DP/eDP (DPAUX, link choice,
   link configure with lane sequencer and precharge, termination calibration, link training with rate fallback, TU calculation,
   PWM); DPAUX pad mux. Fix the reference's quirks listed in section 16 (AUX read interval, HDA rate decode, SOR power-down tail,
   DSI generic reads).
9. Falcon/RISC-V engine loader and boot for VIC, NVDEC, NVJPG; stream IDs; context isolation.
10. gr2d/gr3d channel clients with their address register lists (user space programs the methods).
11. Integrated GPU: platform resources and power sequence, GPCPLL (GK20A slide; GM20B NA/DVFS; GP10B clock framework), voltage model,
    instance memory in system memory with the IOMMU address bit, privring init, GR init with netlist files (GK20A) or ACR secure boot
    (GM20B, GP10B), then the shared Kepler/Maxwell/Pascal engine code.
12. User interface: GEM, channel and syncpoint ioctls with their exact layouts; modifiers.
13. Tegra194/234 integrated GPU: the bring-up, interrupt, memory and firmware checklist of
    [Tegra.IntegratedGpus.md](Tegra.IntegratedGpus.md) section 15; Tegra264 GPU through the GSP path.
14. Tegra234/264 display: the DCE bootstrap and the RM-over-DCE checklist of [Tegra.Display234.md](Tegra.Display234.md)
    section 12.

## 19. Open gaps

Each entry says what is unknown, what was searched, and what would settle it, and is labelled with its kind: **needs a hardware
test** (the sources record what to do; only a run can confirm it), **no public source** (nothing public answers it), **not needed
by a driver** (hardware-internal; a driver works without it, as the entry explains) or **not attempted** (outside this document).
Nothing in this document has been run on a Tegra board; everything comes from source code (mainline, NVIDIA's downstream and
out-of-tree drivers, the reverse-engineering projects) and published headers.

- **INCR_SYNCPT condition 4** (needs a hardware test). Conditions 0-3 are named in NVIDIA's headers and the host1x application
  note; 4 is named nowhere (searched: mainline and downstream HW01-HW08 uclass headers, nv-oot, grate, the appnote). Section 5.3
  records how mainline uses it (twice per job, each time followed by a host wait, described as "engine idle"); copy that use.
  Settle it by ending a long VIC job with condition 1 and another with 4 and reading the syncpoint and FALCON_IDLESTATE when each
  increment lands.
- **Gather filter opcode set** (no public source). The enabling registers, the "invalid Gbuffer command" interrupt (disabled by
  default) and the timeout handling are known (section 10.7); the list of filtered opcodes is not (searched: mainline, downstream
  4.9 and nv-oot host1x headers and code, the enabling patch and its review). A driver does not depend on it while it keeps its
  own software firewall on. To find it: enable the filter on one channel and submit a gather with one of each opcode 0x0-0xf
  (and each EXTEND sub-op), noting which stop the channel.
- **DC_CMD_INT_TYPE and INT_POLARITY values** (needs a hardware test). Field layout known; the meaning of 0 and 1 is not
  documented (searched: mainline `dc.h`, downstream `dc_reg.h` and `dc.c`). Section 5.4 records the values each driver writes;
  copy those of the driver for the same controller. Settle it by toggling each bit for FRAME_END and a forced window underflow
  and watching how often INT_STATUS sets and whether the interrupt line stays asserted.
- **Host-class method 0x2b** (not needed by a driver). No header names it (searched: mainline and downstream HW01-HW06 uclass
  headers, grate). Only the firewall refers to it, and treating it as an address register costs nothing (section 5.3).
- **HW08/HW10 common-region MLOCK register contents on read** (not needed by a driver). Only "write 0 releases" is documented
  (searched: mainline and nv-oot `hw_host1x08_common.h` and `cdma_hw.c`); the drivers only ever write 0 there, after a timeout.
- **RISCV_BCR_DMACFG_SEC GSCID width** (not needed by a driver). Shift known (16), mask unknown (searched: mainline and nv-oot
  `riscv.c`, open-gpu-kernel-modules `dev_riscv_pri.h`). Both drivers write only the value 1, which needs no width.
- **SOR PLL analogue meaning** (not needed by a driver). Field names and positions are known (section 5.5); what each ICHPMP,
  FILTER, VCOCAP, LOADADJ or BG_* step means electrically is in no source used here (searched: mainline, downstream `sor_regs.h`
  and `sor.c`, the Android Tegra kernel). A driver programs only the values the sequences in sections 12.11 and 12.14 use.
- **DC pin output select codes** beyond the RGB tables and the few named downstream (section 12.7) (no public source; searched:
  mainline `dc.h`, downstream `dc_reg.h`). Only needed for a panel wired differently from the RGB tables.
- **HDCP on Tegra186 and later, and HDCP 2.2** (no public source). The downstream driver hands the keys, encryption enable, V'
  and SRM checks to a trusted-OS application and the TSEC firmware, whose interfaces are not published in a usable form
  (searched: downstream `hdmihdcp.c`, `dphdcp.c`, `nvhdcp_hdcp22_methods.c`). HDCP 1.x on HDMI and DP for Tegra124/210 is in
  section 12.13.
- **Tegra234 NVDEC firmware image** (no public source). The engine is booted from a boot-loader carveout (section 8.4, section
  13); the image container that the boot loader puts there and where L4T stores it are not published (searched: linux-firmware,
  mainline, nv-oot). Settle it by dumping carveout 1 on a Tegra234 board and comparing it with the descriptor offsets.
- **NVENC and NVJPG class revisions on Tegra** (no public source; needs a hardware test to settle). The desktop interfaces are
  published and reproduced (NVENC C5B7 methods and NVJPG E7D0 in Tegra.VideoEngines.md, the `nvenc_drv.h` structures and the
  per-revision magic values in [Tegra.Nvenc.md](Tegra.Nvenc.md)), but no open program drives either engine through host1x and
  nothing states which revision each Tegra firmware implements (searched: mainline, nv-oot `nvenc.c` and `nvjpg.c`,
  vaapi-tegra-driver, uapi-test, libdrm). Settle it by submitting a minimal NVJPG decode (one baseline JPEG, E7D0 methods) and an
  NVENC job with each magic value on Tegra210 and Tegra234 and checking the status structure.
- **gr3d and gr2d unknowns** (no public source). NVIDIA never published the ULP GeForce interface. grate leaves these undecoded
  (searched: grate `docs/`, `include/tgr_3d.xml.h`, opentegra): most of the PSEQ, TEX and DW instruction words, MFU bits 31:28
  and several multiplier register codes, vertex opcodes TXL, BRA and CLA and 28-31 and scalar opcodes 17-18, the linker's point
  and "constant across" bits, the GSHIM and PIPEALIAS units, the gr2d registers that mainline names DSTB, DSTC, SRCB and PATBASE,
  and CONTROLMAIN bits 27 and 28. The programs grate and opentegra run work without them. Each needs a register-poke experiment
  on a Tegra20/30 board as grate did (render a known primitive, flip the bit, diff the output).
- **Tegra194 and later integrated GPUs, remaining unknowns.** The bring-up is written up in
  [Tegra.IntegratedGpus.md](Tegra.IntegratedGpus.md). Its section 16 lists what remains: who resets the GPU and the GB10B
  identity of the Tegra264 GPU (needs a hardware test); the GM20B/GP10B/GV11B `fuse-overrides` ids, the GA10B encrypted
  firmware format and the chip behind PCI device 0x3400 (no public source); the GA10B `reg` 2 page and the erratum causes (not
  needed by a driver); the step-by-step zero-FB GSP boot of the Tegra264 GPU (not attempted).
- **Tegra234/264 display, remaining unknowns.** The design and the CPU-to-DCE protocol are written up in
  [Tegra.Display234.md](Tegra.Display234.md). Its section 13 lists what no source answers: the DCE firmware's internal handling
  of the RPCs, which boot stage loads the DCE firmware, the register detail of IP v04_02 and the Tegra264 "vdisp" block (no
  public source), and the DCE error codes (not needed by a driver).
- [MaxwellPascal.md](MaxwellPascal.md) and [MemoryAndFifo.md](MemoryAndFifo.md) are referenced for the shared GPU parts.

### Needs a hardware test

Documented by a source, or derived from a specification, but never run in this form:

- DSI generic short read responses 0x11/0x12 decoded like 0x21/0x22 (MIPI DSI specification; section 12.9).
- The DP AUX read interval from TRAINING_AUX_RD_INTERVAL (DisplayPort specification; section 16).
- The corrected DSI RGB666 code, ratio and pixel data type on an 18-bit panel, in both packed and loosely packed forms
  (section 12.9).
- The corrected nvdisplay CROPPED_POINT order with non-zero source offsets, and the 2-tap scaler path on Tegra186/194 (section
  12.4).
- The downstream DP watermark formula in place of mainline's (section 16).
- DC_CMD_DISPLAY_WINDOW_HEADER access to window registers on Tegra20-210 (downstream-only path; section 5.4).
- The HDCP 1.x flow on the Tegra124 HDMI block and the Tegra210 SOR, over HDMI and DisplayPort (downstream-only; section 12.13).
- The SOR DP_MISC1 override (colorimetry through the VSC SDP) on Tegra186/194 (downstream-only; section 5.5).
- LVDS through the Tegra124 SOR (Android-kernel-only; section 12.14).
- NVDEC codecs other than MPEG-2 and H.264 (the only ones a Tegra program has exercised) with the open-gpu-doc structures, and
  VIC 5.x beyond a clear ([Tegra.VideoEngines.md](Tegra.VideoEngines.md)).
- The gr2d stretch-blit (SB) path and the gr3d programming in [Tegra.Gr2dGr3d.md](Tegra.Gr2dGr3d.md) on Tegra114 (grate tested
  mainly on Tegra20/30).
- The GK20A PMU idle-counter assignment from nvgpu on GM20B/GP10B when the PMU firmware also uses counters 3 and 6 (section 15.5).
- The GV11B/GA10B bring-up, the GA10B interrupt subtree wiring and the MRQ_STRAP static power gating
  ([Tegra.IntegratedGpus.md](Tegra.IntegratedGpus.md) section 16).
- The DCE bootstrap, DCE_RM_INIT and an NVKMS mode set on Tegra234, and the Tegra264 HSP offsets
  ([Tegra.Display234.md](Tegra.Display234.md) section 13).
