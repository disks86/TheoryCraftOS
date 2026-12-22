# NVIDIA GSP-RM (GPU System Processor resource manager firmware)

Hardware reference for driving an NVIDIA GPU from Turing on through the GSP-RM firmware: the firmware images a driver loads, the
secure boot chain that starts them (FWSEC-FRTS, the booter on SEC2, or the FSP chain of trust and the FMC on Hopper and Blackwell), the
memory layout the firmware expects in video memory (WPR2, the WPR metadata), the radix-3 page tables that describe the firmware image,
the libos boot arguments, the shared command and message queues and their RPC framing, and the resource-manager (RM) objects and
control calls a driver issues to get a device, a VA space, channels, the graphics context, display and copy/video engines. It ends with
suspend/resume and with the differences between firmware 535.113.01 and 570.144, the two versions the Linux drivers support.

GSP-RM is NVIDIA's resource manager (the core of their proprietary kernel driver) built as a RISC-V program that runs on the GSP
microcontroller inside the GPU. Once it is up, the host driver no longer programs most engine registers itself: it sends RPCs that
create RM objects (a client, a device, a subdevice, a VA space, a channel) and control calls on those objects, and the firmware does
the register work. The host still owns its page tables, its instance memory, the push buffers, USERD and the doorbell, and BAR1/BAR2
mappings, so command submission stays a host-only fast path.

Long generated tables live in the companion files:

- [GspRm.Functions.md](GspRm.Functions.md): every RPC function number and every GSP-to-host event number, for 535.113.01 and 570.144
  side by side (the numbering changed above function 200 and above event 0x101a).
- [GspRm.R535Structures.md](GspRm.R535Structures.md): byte layouts of every RPC payload, boot structure, allocation-parameter and
  control-parameter structure the Linux drivers use with 535.113.01.
- [GspRm.R570Structures.md](GspRm.R570Structures.md): the structures whose layout differs in 570.144, and the 570-only ones (FMC boot
  parameters, the extended WPR metadata tail, new control parameters).
- [GspRm.Constants.md](GspRm.Constants.md): every numeric definition and enumeration from the same headers: control-command numbers,
  allocation flags and their bit positions, engine-type and MC engine-index enumerations, display and DP capability values.
- [GspRm.ControlCalls.md](GspRm.ControlCalls.md): all 1530 control calls of 570.144 by class, with their parameter structure, how
  NVIDIA's host driver dispatches each one (handled on the host, forwarded to GSP-RM, internal, vGPU), its 535.113.01 number and whether
  nouveau uses it.
- [GspRm.Features.md](GspRm.Features.md): what neither Linux driver uses: control routing and the serialized control format, MIG,
  NVLink, vGPU, confidential computing (SPDM, key derivation, encrypted queues and fault buffers, the CC signature, protected PCIe),
  performance counters and RM power policy (GC6, boost, rated TDP).

Related documents: [Falcon.md](Falcon.md) (the falcon and RISC-V microcontroller cores, IMEM/DMEM loading, the heavy-secure boot ROM,
the signature patching that FWSEC, the booter and the GSP bootloader all go through), [VideoBios.md](VideoBios.md) (the VBIOS image,
its PMU lookup table and the FWSEC ucode inside it), [TuringAndLater.md](TuringAndLater.md) (the chip document: interrupt tree, USERMODE
doorbell, runlists, the register-level FIFO and MMU that GSP-RM programs on the host's behalf), [MemoryAndFifo.md](MemoryAndFifo.md)
(page-table formats, USERD, GPFIFO entries, instance blocks and RAMFC), [DisplayEvo.md](DisplayEvo.md) (the display engine: core,
window and cursor channel methods, the user areas the host still writes), [ShaderIsa.md](ShaderIsa.md) (the shader instruction set),
[MaxwellPascal.md](MaxwellPascal.md) (the pre-GSP chips and their host-driven boot), [Tegra.md](Tegra.md) (the integrated parts, which
do not use GSP-RM).

## 1. Scope and identification

### 1.1 Chips covered

Every discrete NVIDIA GPU from Turing on can run GSP-RM; for Hopper and later it is the only way to drive the GPU. The table gives the
chip ID (`NV_PMC_BOOT_42` bits 29:20, see 1.2), the variant of the boot path, the firmware versions the Linux drivers load, the name of
the signature section to take from the RM image (section 8.3), and the RM interface level the driver must speak.

| Chips | Chip ID | Architecture | Boot path | Firmware | RM ELF signature section | libos | Display |
|---|---|---|---|---|---|---|---|
| TU102, TU104, TU106 | 0x162, 0x164, 0x166 | Turing | FWSEC-FRTS through the generic falcon bootloader, booter on SEC2 | 535.113.01, 570.144 | `.fwsignature_tu10x` | 2 | yes |
| TU116, TU117 | 0x168, 0x167 | Turing | as TU102 | 535.113.01, 570.144 | `.fwsignature_tu11x` | 2 | yes |
| GA100 | 0x170 | Ampere (compute) | booter on SEC2, no FRTS (empty region) | 535.113.01, 570.144 | `.fwsignature_ga100` | 2 | no |
| GA102, GA103, GA104, GA106, GA107 | 0x172..0x177 | Ampere | FWSEC-FRTS by the boot ROM (no bootloader), booter on SEC2 | 535.113.01, 570.144 | `.fwsignature_ga10x` | 3 | yes |
| AD102, AD103, AD104, AD106, AD107 | 0x192..0x197 | Ada | as GA102 | 535.113.01, 570.144 | `.fwsignature_ad10x` | 3 | yes |
| GH100 | 0x180 | Hopper | FSP chain of trust, FMC | 570.144 only | `.fwsignature_gh100` | 3 | no |
| GB100, GB102 | 0x1a0, 0x1a2 | Blackwell (data centre) | FSP chain of trust, FMC | 570.144 only | `.fwsignature_gb10x` | 3 | no |
| GB202, GB203, GB205, GB206, GB207 | 0x1b2..0x1b7 | Blackwell (consumer) | FSP chain of trust, FMC | 570.144 only | `.fwsignature_gb20x` | 3 | yes |

GA100, GH100 and GB10x have no display engine. On the others display can still be fused off; check the display fuse before using it
(section 4.3). The architecture field of `NV_PMC_BOOT_42` is 0x16 Turing, 0x17 Ampere, 0x18 Hopper, 0x19 Ada, 0x1a Blackwell GB10x and
0x1b Blackwell GB20x.

Nouveau prefers 570.144 when both versions are installed and falls back to 535.113.01; without either it falls back to its own
host-driven code (the GV100 paths) on Turing (TU10x, TU11x) and GA10x only. GA100, Ada, Hopper and Blackwell have no such fallback
and cannot run without GSP-RM. nova-core speaks 570.144
only. The firmware version is not negotiable at run time: the RPC function numbers, the event numbers, several structures and several
control-command numbers differ between the versions (section 17.3), so a driver binds a table set to the version it loaded.

### 1.2 Identification registers

| Register | BAR0 offset | Fields |
|---|---|---|
| `NV_PMC_BOOT_0` | 0x000000 | 28:24 architecture low bits, 23:20 implementation, 8:8 architecture high bit, 7:4 major revision, 3:0 minor revision |
| `NV_PMC_BOOT_42` | 0x000a00 | 29:24 architecture, 23:20 implementation, 19:16 major revision, 15:12 minor revision. The chip ID used above is bits 29:20 |

## 2. Sources

Linux 7.4-rc7 (`21eda3ea`), under `drivers/gpu/drm/nouveau/`:

- `nvkm/subdev/gsp/base.c`, `priv.h`, `fwsec.c`, `tu102.c`, `tu116.c`, `ga100.c`, `ga102.c`, `ad102.c`, `gh100.c`, `gb100.c`, `gb202.c`
- `nvkm/subdev/gsp/rm/` : `rm.h`, `gpu.h`, `handles.h`, `rpc.h`, `engine.c`, `engine.h`, `gr.c`, `gr.h`, `nvdec.c`, `nvenc.c`, `client.c`,
  `tu1xx.c`, `ga100.c`, `ga1xx.c`, `ad10x.c`, `gh100.c`, `gb10x.c`, `gb20x.c`
- `nvkm/subdev/gsp/rm/r535/`: `gsp.c`, `rpc.c`, `rm.c`, `alloc.c`, `client.c`, `ctrl.c`, `device.c`, `event.c`, `vmm.c`, `bar.c`,
  `fifo.c`, `ce.c`, `nvdec.c`, `nvenc.c`, `nvjpg.c`, `ofa.c`, `gr.c`, `fbsr.c`, `disp.c`, and the header excerpts `nvrm/*.h`
- `nvkm/subdev/gsp/rm/r570/`: `gsp.c`, `rm.c`, `client.c`, `fifo.c`, `gr.c`, `ofa.c`, `fbsr.c`, `disp.c`, and `nvrm/*.h`
- `nvkm/subdev/fsp/base.c`, `gh100.c`, `gb100.c`, `gb202.c`, `priv.h`
- `nvkm/falcon/` (falcon reset, PIO/DMA load and HS boot used by FWSEC and the booter)
- `include/nvfw/fw.h`, `include/nvfw/hs.h`, `include/nvfw/flcn.h`, `include/nvrm/nvtypes.h`, `include/nvhw/ref/gh100/`,
  `include/nvhw/ref/gb202/`, `include/nvif/class.h`
- `nvkm/engine/fifo/tu102.c`, `gb202.c` (doorbell token)

Linux 7.4-rc7, under `drivers/gpu/nova-core/`:

- `gsp.rs`, `gsp/boot.rs`, `gsp/hal.rs`, `gsp/hal/tu102.rs`, `gsp/hal/ga102.rs`, `gsp/hal/gh100.rs`, `gsp/fw.rs`,
  `gsp/fw/r570_144/bindings.rs`, `gsp/cmdq.rs`, `gsp/cmdq/continuation.rs`, `gsp/commands.rs`, `gsp/sequencer.rs`, `gsp/regs.rs`
- `firmware/tlv.rs`, `firmware/booter.rs`, `firmware/fwsec.rs`, `firmware/fwsec/bootloader.rs`, `firmware/gsp.rs`, `firmware/gsp_fmc.rs`,
  `firmware/radix3.rs`, `firmware/riscv.rs`
- `fsp.rs`, `fsp/hal/*.rs`, `mctp.rs`, `falcon/fsp.rs`, `falcon/gsp.rs`, `falcon/hal/ga102.rs`
- `fb.rs`, `fb/regs.rs`, `fb/hal/*.rs`, `regs.rs`, `gpu.rs`, `gpu/regs.rs`
- `include/uapi/drm/nova_drm.h` (chip and architecture IDs)

The generated companion files were produced from `nvkm/subdev/gsp/rm/r535/nvrm/*.h`, `nvkm/subdev/gsp/rm/r570/nvrm/*.h` and
`include/nvrm/nvtypes.h`. Mesa is not involved: no user-space driver talks to GSP-RM directly on Linux (section 17).

Sources other than mesa and linux (marked **[RM 570]**, **[RM 535]** or **[linux-firmware]** where a statement rests on them):

- NVIDIA's own open kernel driver, `github.com/NVIDIA/open-gpu-kernel-modules`, at the tags that match the two firmware versions:
  `570.144` (commit `8ec351ae`) and `535.113.01` (commit `f59818b7`), shallow-cloned under `reference/nvidia-open-gpu-kernel-modules-570.144`
  and `-535.113.01`. This is the host half ("kernel RM") that the firmware was built and tested against, so where it and nouveau or
  nova differ, it is the reference behaviour. Files read: `src/nvidia/src/kernel/gpu/gsp/kernel_gsp.c`, `message_queue_cpu.c`,
  `arch/turing/kernel_gsp_tu102.c`, `arch/ampere/kernel_gsp_ga102.c`, `arch/ada/kernel_gsp_ad102.c`, `arch/hopper/kernel_gsp_gh100.c`;
  `src/nvidia/src/kernel/gpu/gpu_suspend.c`; `src/nvidia/src/kernel/gpu/fsp/arch/hopper/kern_fsp_gh100.c`;
  `src/nvidia/src/kernel/gpu/fifo/kernel_fifo_init.c`; `src/nvidia/src/kernel/gpu/mem_mgr/arch/maxwell/fbsr_gm107.c`;
  `src/nvidia/src/kernel/gpu/mmu/kern_gmmu.c`; `src/nvidia/src/kernel/gpu/disp/inst_mem/disp_inst_mem.c` and
  `arch/v03/disp_inst_mem_0300.c`; `src/nvidia/inc/kernel/gpu/gsp/gsp_fw_heap.h`; `src/nvidia/arch/nvalloc/common/inc/gsp/gsp_proxy_reg.h`;
  `src/nvidia/arch/nvalloc/unix/src/osinit.c`; `src/nvidia/generated/g_gpu_nvoc.h`, `g_kernel_gsp_nvoc.c/.h`, `g_gpu_class_list.c`,
  `g_disp_inst_mem_nvoc.c`, `rmconfig.h`; `src/common/uproc/os/common/include/libos_log.h`, `liblogdecode.h` and
  `src/common/uproc/os/libos-v3.1.0/lib/liblogdecode.c`; `src/common/inc/swref/published/disp/v03_00/dev_disp.h`,
  `src/common/inc/swref/published/ada/ad102/dev_gc6_island*.h`; `src/common/sdk/nvidia/inc/ctrl/ctrl2080/ctrl2080internal.h`;
  `kernel-open/common/inc/nv-firmware.h`, `kernel-open/nvidia/nv-pci.c`.
  Read in the gap-closing pass (all 570.144 unless marked; the 535.113.01 counterparts were compared where a value differs):
  `src/nvidia/src/kernel/gpu/gsp/kernel_gsp_booter.c`, `arch/turing/kernel_gsp_booter_tu102.c`, `arch/turing/kernel_gsp_tu102.c`
  (FB layout, boot, teardown, CORE_RESUME, suspend metadata), `arch/hopper/kernel_gsp_gh100.c` (FMC arguments, boot, resume);
  `src/nvidia/arch/nvalloc/common/inc/gsp/gsp_fw_wpr_meta.h` (both versions);
  `src/nvidia/src/kernel/gpu/conf_compute/conf_compute.c`, `src/nvidia/src/kernel/gpu/nvlink/kernel_nvlinkoverrides.c` (FMC regkeys);
  `src/nvidia/src/kernel/rmapi/nv_gpu_ops.c`, `src/nvidia/inc/libraries/containers/queue.h`, `src/nvidia/src/libraries/containers/queue.c`,
  `src/common/sdk/nvidia/inc/class/clc369.h` (fault buffers); `src/common/uproc/os/libos-v3.1.0/lib/libelf.c` (log decoding);
  `src/common/inc/swref/published/ada/ad102/dev_gc6_island.h` (scrubber hand-off register); `src/nvidia/generated/g_kernel_gsp_nvoc.h`
  (both versions: heap bounds, pre-scrubbed size, section names); `src/nvidia/src/kernel/gpu/sec2/arch/ampere/kernel_sec2_ga100.c`
  (SEC2 fuse word per ucode ID); `src/nvidia/src/kernel/gpu/bif/arch/blackwell/kernel_bif_gb202.c` and
  `src/common/inc/swref/published/blackwell/gb202/dev_xtl_ep_pcfg_gpu.h` (BAR firewall); `src/nvidia/arch/nvalloc/common/inc/gsp/gspifpub.h`
  (`GSP_FMC_BOOT_PARAMS`, `GSP_DMA_TARGET`); `src/nvidia/inc/kernel/vgpu/rpc_global_enums.h` (event numbers).
  Read in the pass that covers the features beyond the Linux drivers (control routing, MIG, NVLink, vGPU, confidential computing,
  performance counters, power policy): the files listed in [GspRm.Features.md](GspRm.Features.md) section 10, and for
  [GspRm.ControlCalls.md](GspRm.ControlCalls.md) every `src/common/sdk/nvidia/inc/ctrl/**.h` header of both trees and the export
  tables in `src/nvidia/generated/g_*_nvoc.c` of 570.144.
- `linux-firmware` at commit `69bc1ab2` (2026-12-21): `WHENCE` and the images under `nvidia/*/gsp/` and `nvidia/tu102/acr/bl.bin`,
  inspected (ELF headers and sections, ELF notes, `nvfw_bin_hdr`, `hs_header_v2` and `nvfw_bl_desc` fields, CRC-32 and SHA-384 of the
  FMC sections) with a parsing script; nothing was executed.

## 3. Hardware overview

The pieces of the GPU that take part in running GSP-RM:

- **GSP**: a falcon with a RISC-V core (a "Peregrine" falcon) at BAR0 0x110000. In heavy-secure falcon mode it runs FWSEC on Turing,
  Ampere and Ada. In RISC-V mode it runs the GSP bootloader, then libos (NVIDIA's small RISC-V kernel), then GSP-RM as a libos task.
  The host talks to it through its mailboxes, its SWGEN0 interrupt, a doorbell register and shared system memory.
- **SEC2**: a second falcon (BAR0 0x840000) that runs the booter on Turing, Ampere and Ada. The booter is a heavy-secure ucode that
  checks the GSP bootloader and the RM image against their signatures, copies them into the protected region, and starts the GSP
  RISC-V core. During resume SEC2 also takes part in the sequencer's RESUME step (section 8.10).
- **FSP** (Hopper and later): a falcon at BAR0 0x8f2000 that boots first from the chip's own ROM, runs NVIDIA's security firmware, and
  starts GSP on request through a chain-of-trust (COT) message. The host sends it messages through EMEM and two pointer pairs.
- **WPR2**: a write-protected region at the top of video memory. Only signed microcode can write it; the host cannot read it. It holds
  the GSP bootloader, the RM image, the RM heap and the FRTS area (a verified copy of part of the VBIOS). Its bounds are visible in
  `NV_PFB_PRI_MMU_WPR2_ADDR_LO/HI`.
- **VBIOS / FWSEC**: the VBIOS contains a falcon ucode, FWSEC, signed by NVIDIA. Its FRTS command carves out WPR2 and copies the
  VBIOS data GSP-RM needs into it; its SB command loads the pre-OS PMU applications back during teardown.
- **Host system memory**: the RM image (mapped to GSP through radix-3 tables), the bootloader copy, the WPR metadata, the libos
  argument page, three log buffers, the RM argument page and the shared command/message queues all live in DMA memory the host
  allocates. GSP reads them by physical address, so they must stay pinned and at the same address while the firmware runs.

The boot chain:

| Generation | Stage 1 | Stage 2 | Stage 3 | Stage 4 |
|---|---|---|---|---|
| Turing | Host loads the generic falcon bootloader into GSP IMEM; it DMA-loads FWSEC from system memory and runs FWSEC-FRTS (heavy secure) | Host puts GSP into RISC-V mode and loads booter_load on SEC2, which verifies and starts the GSP bootloader | GSP bootloader (RISC-V) verifies and starts libos | libos starts GSP-RM, which runs the sequencer RPC and reports INIT_DONE |
| GA100 | (no FRTS) | as Turing | as Turing | as Turing |
| GA10x, AD10x | Host loads FWSEC directly into GSP and boots it through the boot ROM (BROM registers) | as Turing | as Turing | as Turing |
| GH100, GB10x, GB20x | FSP (already running after reset) waits for a COT message | FSP verifies and starts the FMC on GSP | FMC sets up WPR2 from the WPR metadata sizes and starts libos | as above |

## 4. Bus resources

### 4.1 BARs

- **BAR0** (MMIO, 16 MiB): all registers in this document. The GSP falcon is at 0x110000 (falcon registers) and 0x111000 (the RISC-V
  and falcon2 registers). SEC2 is at 0x840000 / 0x841000. FSP is at 0x8f2000 / 0x8f3000.
- **BAR1**: the host's aperture onto video memory through its BAR1 page tables. With GSP-RM, RM owns the BAR1 page directory and
  reports its address in the static info (`bar1PdeBase`); see section 9.4.
- **Instance-memory aperture** (PCI BAR3 in the header's numbering, "BAR2" in NVIDIA's and nouveau's naming): the kernel's own window
  onto VRAM for page tables and instance blocks. Its page tables are host-owned; the host tells RM where they are with the
  `UPDATE_BAR_PDE` RPC.

GSP-RM also needs to know the physical BAR addresses (they are passed in `GspSystemInfo`, section 7.6) and the PCI config-space mirror
in BAR0 (`pciConfigMirrorBase` 0x088000, size 0x1000).

### 4.2 Interrupts

GSP-RM does not take over the GPU's interrupt line. The host keeps its MSI/MSI-X vector and services the interrupt tree itself. Which
leaf vectors belong to which engine is not hard-coded: after boot the host asks RM for the table (control
`NV2080_CTRL_CMD_INTERNAL_INTR_GET_KERNEL_TABLE`, 0x20800a5c, section 14). The GSP's own vector carries the "message queue has data"
signal (SWGEN0, falcon interrupt bit 6) and the GSP fault causes.

### 4.3 Display fuse

| Register | Offset | Field |
|---|---|---|
| `NV_FUSE_STATUS_OPT_DISPLAY` (Turing) | 0x021c04 | bit 0 set: display disabled |
| `NV_FUSE_STATUS_OPT_DISPLAY` (GA100 and later) | 0x820c04 | bit 0 set: display disabled |

The fuse matters for the WPR layout: the VGA workspace register below is read only when display is present.

## 5. Register reference

All offsets are BAR0 offsets. "falcon +x" means the GSP falcon base 0x110000 plus x, unless another falcon is named. The falcon
registers are described in full in [Falcon.md](Falcon.md); the table lists the ones the GSP-RM boot and run time touch, with the
meaning they have in this context.

### 5.1 GSP falcon and RISC-V registers

| Register | Offset | Access | Use |
|---|---|---|---|
| `IRQSCLR` | falcon +0x004 | W | Write a bit set to clear that interrupt latch. Bit 6 SWGEN0 (message queue), bit 4 HALT |
| `IRQSTAT` | falcon +0x008 | R | Latched causes. Bit 6 SWGEN0. Host-routed causes = IRQSTAT & IRQMASK & IRQDEST |
| `IRQMCLR` | falcon +0x014 | W | Interrupt mask clear: a set bit disables that cause. Nouveau writes any cause other than SWGEN0 here (and to +0x004), so a GSP fault is reported once and then masked |
| `MAILBOX0` | falcon +0x040 | RW | Before boot: libos argument address bits 31:0. After unload: 0x80000000 (bit 31, "processor suspended"). During FMC boot: FMC error codes |
| `MAILBOX1` | falcon +0x044 | RW | Libos argument address bits 63:32 |
| `OS` | falcon +0x080 | RW | Application version of the GSP bootloader (`appVersion` from its descriptor). Written by the host before the RM can start |
| `RM` | falcon +0x084 | RW | Not written by the Linux drivers |
| `HWCFG2` | falcon +0x0f4 | R | 31 reset ready (GA102+), 13 RISC-V branch-privilege lockdown, 12 memory scrubbing busy, 10 RISC-V present. Reads 0xbadf41xx while the PRIV target mask still locks the host out (Hopper+) |
| `CPUCTL` | falcon +0x100 | RW | 6 alias enable, 4 halted, 1 start CPU |
| `DMACTL` | falcon +0x10c | RW | 7 secure status, 6:3 DMA queue count, 2 IMEM scrubbing, 1 DMEM scrubbing, 0 require context |
| `CPUCTL_ALIAS` | falcon +0x130 | W | 1 start CPU (used when CPUCTL alias enable is set) |
| `ENGINE` | falcon +0x3c0 | RW | Bit 0 engine reset (assert, wait 10 us, deassert) |
| `INTR_RETRIGGER(0)` | falcon +0x3e8 | W | Bit 0: re-emit host-routed causes into the interrupt tree (GA100+; Turing has none) |
| `FBIF_TRANSCFG(i)` | falcon +0x600 + 4i | RW | DMA index i: 1:0 target (0 local FB, 1 coherent sysmem, 2 noncoherent sysmem), 2 memory type (1 physical) |
| `FBIF_CTL` | falcon +0x624 | RW | Bit 7 allow physical DMA without a context |
| `EMEMC` | falcon +0xac0 | RW | EMEM port control (FSP): 7:2 word offset, 15:8 block, 24 auto-increment on write, 25 auto-increment on read |
| `EMEMD` | falcon +0xac4 | RW | EMEM data |
| `QUEUE_HEAD` (doorbell) | 0x110c00 | W | Write 0 after placing a command in the command queue: GSP is notified |
| `RISCV_CORE_SWITCH_RISCV_STATUS` | falcon2 +0x240 (0x111240) | R | Turing, GA100: bit 0 RISC-V active |
| `RISCV_IRQMASK` / `RISCV_IRQDEST` | 0x1112b4 / 0x1112b8 | R | Turing, GA100: enabled causes / causes routed to the host |
| `RISCV_CPUCTL` | 0x111388 | R | GA102+: bit 7 active, bit 4 halted |
| `RISCV_IRQMASK` / `RISCV_IRQDEST` | 0x111528 / 0x11152c | R | GA102+ offsets of the same two registers |
| `RISCV_BCR_CTRL` | 0x111668 | RW | GA102+: 8 branch fetch, 4 core select (0 falcon, 1 RISC-V), 0 valid. Nouveau sets 0x111 after a GA102 reset (RISC-V, fetch, valid) |
| `BROM_PARAADDR(0)` | falcon2 +0x210 | W | GA102+ heavy-secure boot: DMEM offset of the patched signature (PKC data) |
| `BROM_ENGIDMASK` | falcon2 +0x19c | W | GA102+: engine ID mask from the ucode descriptor |
| `BROM_CURR_UCODE_ID` | falcon2 +0x198 | W | GA102+: ucode ID (7:0) |
| `MOD_SEL` | falcon2 +0x180 | W | GA102+: 7:0 signature algorithm, 1 = RSA-3K |

### 5.2 Other registers

| Register | Offset | Fields and use |
|---|---|---|
| `NV_PBUS_SW_SCRATCH(0x0e)` | 0x001438 | 31:16 FWSEC-FRTS error code (0 = success) |
| `NV_PBUS_SW_SCRATCH(0x15)` | 0x001454 | 15:0 FWSEC-SB error code (0 = success) |
| `NV_THERM_I2CS_SCRATCH` (GH100, GB10x) | 0x0200bc | FSP secure-boot status: 0xff complete |
| `NV_THERM_I2CS_SCRATCH` (GB20x) | 0xad00bc | as above |
| `NV_PFB_NISO_FLUSH_SYSMEM_ADDR` | 0x100c10 | Sysmem flush page, address bits 39:8 (Turing to Ada) |
| `NV_PFB_NISO_FLUSH_SYSMEM_ADDR_HI` | 0x100c40 | 23:0 address bits 63:40 (GA100 to Ada) |
| `NV_PFB_FBHUB_PCIE_FLUSH_SYSMEM_ADDR_LO/HI` (GH100) | 0x100a34 / 0x100a38 | Raw address split in halves; bits 7:0 ignored; write HI first, LO triggers |
| `NV_PFB_HSHUB_PCIE_FLUSH_SYSMEM_ADDR_LO/HI` (GB10x) | 0x870e50 / 0x870e54 | As GH100, primary pair |
| `NV_PFB_HSHUB_EG_PCIE_FLUSH_SYSMEM_ADDR_LO/HI` (GB10x) | 0x8706c0 / 0x8706c4 | Egress pair, must hold the same address |
| `NV_PFB_FBHUB0_PCIE_FLUSH_SYSMEM_ADDR_LO/HI` (GB20x) | 0x8a1d58 / 0x8a1d5c | As GH100 |
| `NV_PFB_PRI_MMU_LOCAL_MEMORY_RANGE` | 0x100ce0 | Turing, GA100 VRAM size: 30 ECC enabled, 9:4 magnitude, 3:0 scale. Size = (mag << scale) MiB, times 15/16 with ECC |
| `NV_USABLE_FB_SIZE_IN_MB` (`PGC6_AON_SECURE_SCRATCH_GROUP_42`) | 0x1183a4 | GA102 and later: usable VRAM in MiB |
| `NV_PGC6_BSI_SECURE_SCRATCH_14` | 0x1180f8 | Bit 26: boot stage 3 hand-off complete (GSP resume done) |
| `NV_PGC6_AON_SECURE_SCRATCH_GROUP_05_PRIV_LEVEL_MASK` | 0x118128 | Bit 0: host may read GROUP_05 (set after FWSEC lowers its protection) |
| `NV_PGC6_AON_SECURE_SCRATCH_GROUP_05(0)` | 0x118234 | 7:0 GFW boot progress; 0xff = the VBIOS's own boot (devinit) completed |
| `NV_PFB_PRI_MMU_WPR2_ADDR_LO` | 0x1fa824 | 31:4 WPR2 start >> 12 |
| `NV_PFB_PRI_MMU_WPR2_ADDR_HI` | 0x1fa828 | 31:4 WPR2 end (exclusive) >> 12; 0 means WPR2 not set |
| `MMU_LOCK` control (GA100) | 0x1fa7c8 | Bit 0: an MMU lock range is set |
| `MMU_LOCK_ADDR_LO/HI` (GA100) | 0x1fa82c / 0x1fa830 | Locked range: (value >> 4) << 12 |
| `NV_PDISP_VGA_WORKSPACE_BASE` | 0x625f04 | 31:8 base >> 16, 3 valid |
| `NV_FUSE_OPT_FPF_SEC2_UCODE1_VERSION(i)` | 0x824140 + 4i | 15:0 fuse version bitmap for SEC2 ucode ID i+1 |
| `NV_FUSE_OPT_FPF_NVDEC_UCODE1_VERSION(i)` | 0x824100 + 4i | the same for NVDEC |
| `NV_FUSE_OPT_FPF_GSP_UCODE1_VERSION(i)` | 0x8241c0 + 4i | the same for GSP |
| `NV_PFSP_QUEUE_HEAD(i)` / `QUEUE_TAIL(i)` | 0x8f2c00 + 8i / 0x8f2c04 + 8i | Host-to-FSP queue pointers (EMEM byte offsets) |
| `NV_PFSP_MSGQ_HEAD(i)` / `MSGQ_TAIL(i)` | 0x8f2c80 + 8i / 0x8f2c84 + 8i | FSP-to-host queue pointers |
| `NV_CE_GRCE_MASK` (GB20x) | 0x1040d8 | 9:0 mask of copy engines that are graphics copy engines (read-only, reset 0x00f); see 10.6 |

## 6. Access patterns

- **GSP registers after FSP boot.** On Hopper and later, the GSP's PRIV target mask is held by FSP until the FMC releases it. While it
  is locked, any GSP register read returns 0xbadf41xx (top 24 bits 0xbadf41, low byte varies) or 0. Treat such a value as "not yet
  readable" and poll `HWCFG2` until it is neither, before reading mailboxes or `CPUCTL`.
- **Polling.** The drivers poll with sleeps of 1 to 10 ms. Timeouts used: RISC-V active 5 s; GSP_INIT_DONE 5 s (nova) or the RPC
  receive timeout; unload completion (mailbox0 bit 31) 2 s (nouveau) or 5 s (nova); FSP secure boot 4000 x 1-2 ms or 5 s; FSP message
  reply 2 s; GSP lockdown release after COT 30 s (nova) or 4000 x 1-2 ms (nouveau); RISC-V halt after an FMC unload 5 s; resume hand-off
  (scratch 14 bit 26) 2 s; sequencer POLL default 4 s.
- **Shared memory ordering.** Every queue update is: write the data, write barrier, write the pointer, full barrier, then ring the
  doorbell. Every read is: read the pointer, read barrier, read the data, then update the read pointer after another barrier.
- **Command queue lock.** The command queue has one producer: the host serialises all senders with a mutex. The RPC sequence number is
  per queue.
- **Interrupt handling and the queue.** The message queue may be drained both from the interrupt path and by a thread waiting for a
  reply. Use one lock around draining. Clear SWGEN0 before reading the queue, so a message posted during the drain raises it again.

## 7. Initialization

The sequences below assume the PCI device is enabled, bus mastering is on, and the VBIOS's own initialisation has finished
(`NV_PGC6_AON_SECURE_SCRATCH_GROUP_05(0)` bits 7:0 == 0xff, readable once bit 0 of the GROUP_05 priv-level mask is set; see
[VideoBios.md](VideoBios.md)).

### 7.1 Common preparation (all chips)

1. Register a sysmem flush page: allocate one page of DMA memory and write its address to the chip's flush registers (section 5.2).
   This must happen before any falcon reset, because the falcon reset handshake writes to system memory and needs the flush.
2. Read the VRAM size: `NV_PFB_PRI_MMU_LOCAL_MEMORY_RANGE` on Turing and GA100, `NV_USABLE_FB_SIZE_IN_MB` x 1 MiB on GA102 and later.
3. Load the firmware files (section 8.1) and build the radix-3 table for the RM image (section 8.4).
4. Allocate and fill the libos argument page, the three log buffers, the RM argument page and the shared queue memory (sections 8.6,
   10.1).
5. Queue, without waiting for replies, the `GSP_SET_SYSTEM_INFO` (72) and `SET_REGISTRY` (73) RPCs (section 7.6). GSP-RM reads them
   as soon as it starts. Both are sent with sequence 0 ("no sequence").
6. Compute the WPR2 layout and fill `GspFwWprMeta` (section 8.5).

### 7.2 Turing, GA100, GA10x and AD10x (booter boot)

1. If `NV_PFB_PRI_MMU_WPR2_ADDR_HI` (0x1fa828) is non-zero, a previous instance left WPR2 set: the GPU must be reset (function-level
   or secondary bus reset) before going on. nova refuses to continue; the unload sequence in 15.2 is what clears it.
2. Parse the FWSEC ucode out of the VBIOS and prepare the FRTS command (section 8.2).
3. Unless the FRTS size is 0 (GA100), run FWSEC-FRTS on the GSP falcon:
   - Turing: reset the GSP falcon, load the generic bootloader by PIO, set `FBIF_TRANSCFG(ctx_dma)` to coherent sysmem, physical
     (value 5 in bits 2:0), write the bootloader descriptor to DMEM 0, and start it with mailbox0 = 0 (section 8.2.4).
   - GA10x, AD10x: reset the GSP falcon, select the falcon core (`RISCV_BCR_CTRL` core select 0, wait for valid up to 10 ms), load
     FWSEC's IMEM and DMEM, program the BROM registers (PKC offset, engine mask, ucode ID, RSA-3K), and start it.
   - Wait for the falcon to halt, then read `SW_SCRATCH(0x0e)` 31:16. Non-zero is a FWSEC error.
   - Check that WPR2 now exists (0x1fa828 non-zero) and that its start (0x1fa824 31:4 << 12) equals the FRTS address computed in 8.5.
4. Reset the GSP falcon again and switch it to the RISC-V core (on GA102 and later, set `RISCV_BCR_CTRL` to 0x111). Write the libos
   argument page address to `MAILBOX0` (bits 31:0) and `MAILBOX1` (bits 63:32). Do not start the core: the booter does.
   AD10x only, when the GSP reservation exceeds the top 256 MiB of VRAM: run the scrubber ucode on SEC2 here (8.5.4).
5. Reset SEC2, load `booter_load` onto it (section 8.3), set `MAILBOX0/1` of SEC2 to the WPR metadata address (low, high), and boot it.
   When SEC2 halts, its mailbox0 must read 0; anything else is a booter error code.
6. Write the bootloader `appVersion` to GSP `OS` (falcon +0x080).
7. Poll until the GSP RISC-V core is active: `RISCV_CORE_SWITCH_RISCV_STATUS` bit 0 (Turing, GA100) or `RISCV_CPUCTL` bit 7 (GA102+).
8. Service the message queue: GSP-RM first sends `GSP_RUN_CPU_SEQUENCER` (event 0x1002) with a register script; execute it (section
   8.10) and continue. Then wait for `GSP_INIT_DONE` (event 0x1001).
9. Post-init (section 7.5).

### 7.3 GH100, GB10x and GB20x (FSP boot)

1. Wait for FSP's own secure boot: poll `NV_THERM_I2CS_SCRATCH` (0x0200bc on GH100 and GB10x, 0xad00bc on GB20x) until it reads 0xff.
2. Load and validate the FMC image (section 8.7) and copy its "image" section into DMA memory.
3. Fill `GspFwWprMeta` with sizes only (section 8.5.3); WPR2 offsets are chosen by the ACR inside the FMC.
4. Fill `GSP_FMC_BOOT_PARAMS` (section 8.7.2) in DMA memory: WPR metadata address and the libos argument address.
5. Send the COT message to FSP (section 8.8) and check the reply.
6. Wait for GSP lockdown release: poll until `HWCFG2` is readable (not 0 and not 0xbadf41xx), then read the GSP mailboxes:
   - if mailbox0 is non-zero and mailbox1:mailbox0 still equals the FMC boot-parameter address, keep polling (the FMC has not taken
     the arguments yet);
   - if mailbox0 is non-zero and different, it is an FMC error code: fail;
   - if mailbox0 is 0, wait until `HWCFG2` bit 13 (RISC-V branch-privilege lockdown) is clear.
7. Continue with step 6 of 7.2 (OS version, RISC-V active, INIT_DONE). There is no sequencer step on these chips in practice, but the
   host must still handle the event if it comes.
8. Post-init (section 7.5).

### 7.4 What can fail and how it shows

| Symptom | Meaning |
|---|---|
| FRTS error code non-zero, or WPR2 not created | FWSEC rejected the command (wrong descriptor, wrong signature, VBIOS mismatch) |
| WPR2 created at a different address than computed | The FB layout computation disagrees with FWSEC's; GSP-RM would not find its image |
| SEC2 mailbox0 non-zero after booter_load | Booter rejected the WPR metadata or the signatures |
| RISC-V never becomes active | The booter or FMC did not start GSP; check the WPR metadata and signature section |
| FMC mailbox0 error after COT | FMC or ACR error; nouveau and nova only report the value |
| No INIT_DONE within the timeout | GSP-RM crashed early: read the LOGINIT buffer (section 8.6) |

### 7.5 Post-initialisation

1. Send `GET_GSP_STATIC_INFO` (65) and wait for the reply (`GspStaticConfigInfo`). Take from it:
   - `hInternalClient`, `hInternalDevice`, `hInternalSubdevice`: RM's own handles. Internal control calls (`NV2080_CTRL_CMD_INTERNAL_*`)
     are sent on these.
   - `bar1PdeBase`, `bar2PdeBase`: the page directory bases RM uses for BAR1/BAR2.
   - `fbRegionInfoParams`: up to 16 FB regions with `base`, `limit`, `reserved`, `performance`, `supportCompressed`, `supportISO`,
     `bProtected` and per-type flags. Usable memory for the host is every region that is neither reserved nor protected.
   - GPC/TPC information, `gpuNameString`, `fb_length`, `l2_cache_size`, the GR capability bits and display-less limits.
2. With 570.144, also ask `NV2080_CTRL_CMD_GPU_GET_FERMI_GPC_INFO` (0x20800137) and `NV2080_CTRL_CMD_GPU_GET_FERMI_TPC_INFO` (0x20800138)
   per GPC, and `NV2080_CTRL_CMD_INTERNAL_MEMSYS_GET_STATIC_CONFIG` (0x20800a1c) for the memory-system flags.
3. Ask for the interrupt table (`INTERNAL_INTR_GET_KERNEL_TABLE`, 0x20800a5c). Each entry maps an engine index (`MC_ENGINE_IDX_*`, see
   GspRm.Constants.md) to a stall and a non-stall leaf vector. Hook the GSP stall vector to the message-queue handler (section 14).
4. Write 0x40 to `IRQSCLR` (0x110004) to clear a SWGEN0 latched during boot.
5. Free the memory needed only for boot: nouveau releases the DMA copy of the GSP bootloader and the libos argument page here and
   does not build them again for a resume (it then passes address 0 where the libos page address goes; see 15.3). Keep the
   radix-3 RM image, the signatures, the log buffers, the RM argument page and the queues for as long as GSP-RM runs, and keep the
   FWSEC-SB and booter_unload images for the unload (15.1).
6. Create the host's RM objects (section 17.2): root client, device, subdevice, then the per-engine objects as they are needed.

### 7.6 The system-information and registry RPCs

`GSP_SET_SYSTEM_INFO` carries `GspSystemInfo` (layouts in the structure companions). The fields a driver must fill:

| Field | Value |
|---|---|
| `gpuPhysAddr`, `gpuPhysFbAddr`, `gpuPhysInstAddr` | Physical addresses of the register aperture (BAR0), the VRAM aperture (BAR1) and the instance-memory aperture (the third memory BAR, which the PCI header numbers BAR3 because BAR1 is 64-bit) |
| `nvDomainBusDeviceFunc` | NVIDIA's encoding **[RM 570, RM 535]**: bits 63:32 PCI domain (segment), bits 15:8 bus, bits 7:0 the PCI **device** number (slot, `PCI_SLOT(devfn)`, 0..31); the function number is not carried. The Linux drivers instead pass `(bus << 8) \| devfn` (`devfn` = slot << 3 \| function) and no domain, which equals NVIDIA's value only for slot 0, function 0 on domain 0 (the usual place of a GPU behind a PCIe port). Use NVIDIA's encoding |
| `simAccessBufPhysAddr` | 0 |
| `pcieAtomicsOpMask`, `pcieAtomicsCplDeviceCapMask` | 0 unless atomics are enabled |
| `maxUserVa` | The host's top of user virtual address space (nouveau passes the kernel's TASK_SIZE) |
| `pciConfigMirrorBase`, `pciConfigMirrorSize` | 0x088000, 0x1000 |
| `acpiMethodData` | The results of the ACPI methods RM would call itself: `_DOD` display list, the JT `_DSM` capabilities, the NVOP `_DSM` subfunction 0x1a capabilities, and with 535.113.01 also the MXDM/MXDS mux data (nouveau's 570.144 path leaves the mux data empty). Status fields carry 0 for success or an error when the method is absent |
| `bIsPrimary` (570) | The GPU is the boot VGA device |
| `PCIDeviceID` (570) | `(device << 16) \| vendor` |
| `PCISubDeviceID` (570) | `(subsystem device << 16) \| subsystem vendor` |
| `PCIRevisionID` (570) | PCI revision |
| `bPreserveVideoMemoryAllocations` (570) | 0 |

`SET_REGISTRY` carries a `PACKED_REGISTRY_TABLE`: `size` (total bytes), `numEntries`, then `numEntries` 16-byte entries
{`nameOffset` from the start of the table, `type` (1 DWORD, 2 BINARY, 3 STRING), `data` (the DWORD, or an offset for the other types),
`length`}, then the NUL-terminated names and any binary or string data. The Linux drivers send three DWORD keys:
`RMSecBusResetEnable` = 1 (RM may use a secondary bus reset), `RMForcePcieConfigSave` = 1 (RM saves and restores PCI config space
across its own resets), `RMDevidCheckIgnore` = 1 (boot even if the PCI device ID is not in the firmware's list). Nouveau lets the
user add DWORD keys through its `NVreg_RegistryDwords` module option (`key=value;key=value`).

## 8. Firmware

### 8.1 Files

The files come from the `linux-firmware` tree, under `nvidia/<chip>/gsp/`, where `<chip>` is the lower-case chip name (`tu102`, `ga104`,
`ad107`, `gb202`, ...). Nouveau loads these, with `<ver>` either `535.113.01` or `570.144`:

| File | Chips | Content | Loaded onto |
|---|---|---|---|
| `gsp-<ver>.bin` | all | The GSP-RM image: an ELF64 file whose `.fwimage` section is the RM program (tens of MiB) and whose `.fwsignature_<family>` sections hold the signatures for each chip family | GSP, through radix-3 tables (8.4) |
| `bootloader-<ver>.bin` | all | The GSP RISC-V bootloader: `nvfw_bin_hdr`, a `RM_RISCV_UCODE_DESC` and the bootloader image | GSP, copied into WPR2 by the booter or FMC |
| `booter_load-<ver>.bin` | Turing to Ada | Heavy-secure SEC2 ucode that verifies and starts GSP | SEC2 |
| `booter_unload-<ver>.bin` | Turing to Ada | Heavy-secure SEC2 ucode that tears WPR2 down | SEC2 |
| `fmc-<ver>.bin` | GH100, GB10x, GB20x | The GSP FMC (first mutable code), an ELF32 with hash, signature, public key and image sections | GSP, through FSP (8.8) |
| `nvidia/<chip>/acr/bl.bin` (TU10x, TU11x only) | Turing | The generic falcon DMA bootloader used to load FWSEC | GSP falcon IMEM, by PIO |
| `gen_bootloader-570.144.bin` **[linux-firmware]** | TU10x, TU11x, GA100 | The same generic falcon bootloader, repackaged: `nvfw_bin_hdr` with `header_offset` 0x18 and `data_offset` 0x30, `data_size` 0x300; the header is an `nvfw_bl_desc` (`start_tag` 0xfd, code at 0 size 0x200, data at 0x200 size 0x100). Its 0x300-byte payload is byte-identical to the payload of `acr/bl.bin` (which has its header at 0x100 and payload at 0x200). Not loaded by nouveau | as `acr/bl.bin` |
| `scrubber-570.144.bin` **[linux-firmware]** | AD10x | Heavy-secure SEC2 ucode that scrubs VRAM below the pre-scrubbed top 256 MiB (8.5.4). Same container as the booter (8.3): `hs_header_v2` at 0x18, two signatures, metadata {fuse version 1, engine mask 1 (SEC2), ucode ID 0x0d}. Not loaded by nouveau or nova | SEC2 |

nova-core loads repackaged versions of the same images in a TLV container (section 8.9): `gsp.tlv` (which names the RM ELF file to
load with it), `gsp_bootloader.tlv`, `booter_load.tlv` and `booter_unload.tlv` (Turing to Ada), `gen_bootloader.tlv` (Turing and GA100,
the falcon DMA bootloader for FWSEC) and `fmc.tlv` (Hopper and Blackwell). **[linux-firmware]** linux-firmware at `69bc1ab2` carries
none of them: `WHENCE` lists no `.tlv` file and the tree has no file with that extension under `nvidia/`; only the `.bin` files above
(and `gsp-<ver>.bin`) are published. A driver that wants to use linux-firmware as distributed must read the `.bin` containers.

NVIDIA's own driver also loads, when firmware logging is enabled, a log-format file per RM image (`gsp_log_tu10x.bin` for TU10x, TU11x
and GA100, `gsp_log_ga10x.bin` for GA10x and later) **[RM 570]** (`kernel-open/common/inc/nv-firmware.h`, `osinit.c`). It is not in
linux-firmware; section 8.6.1 explains what it is needed for.

FWSEC is not a file: it is part of the VBIOS image ([VideoBios.md](VideoBios.md)).

The container header shared by the `.bin` files, `nvfw_bin_hdr`, is six little-endian u32: `bin_magic` (0x10de), `bin_ver`, `bin_size`,
`header_offset` (where the format-specific header is), `data_offset` and `data_size` (the payload).

### 8.2 FWSEC (Turing, GA10x, AD10x)

#### 8.2.1 Finding it

1. Find the PMU lookup table in the VBIOS and walk its entries ([VideoBios.md](VideoBios.md)). The FWSEC ucode is the entry with type
   0x85; the entry's data pointer is the offset of the ucode descriptor in the VBIOS image.
2. Read the descriptor's first u32, `Hdr`. Bit 0 must be set (descriptor valid). Bits 31:16 are the descriptor size in bytes, bits
   15:8 the descriptor version (2 or 3).
3. The ucode image (IMEM image followed by DMEM image) starts right after the descriptor, at descriptor + size.

#### 8.2.2 Descriptors

Version 2 (Turing), fifteen u32:

| Offset | Field | Use |
|---|---|---|
| 0x00 | `Hdr` | as above |
| 0x04 | `StoredSize` | image size |
| 0x08 | `UncompressedSize` | |
| 0x0c | `VirtualEntry` | |
| 0x10 | `InterfaceOffset` | DMEM offset of the application-interface table (8.2.3) |
| 0x14 | `IMEMPhysBase` | IMEM address of the non-secure code |
| 0x18 | `IMEMLoadSize` | total code size; non-secure part = `IMEMLoadSize - IMEMSecSize` from image offset 0 |
| 0x1c | `IMEMVirtBase` | |
| 0x20 | `IMEMSecBase` | IMEM address of the secure code |
| 0x24 | `IMEMSecSize` | secure code size |
| 0x28 | `DMEMOffset` | offset of the DMEM image inside the ucode image |
| 0x2c | `DMEMPhysBase` | DMEM load address |
| 0x30 | `DMEMLoadSize` | DMEM size |
| 0x34 | `altIMEMLoadSize` | |
| 0x38 | `altDMEMLoadSize` | |

Version 3 (GA10x, AD10x), 0x2c bytes:

| Offset | Size | Field | Use |
|---|---|---|---|
| 0x00 | 4 | `Hdr` | as above |
| 0x04 | 4 | `StoredSize` | |
| 0x08 | 4 | `PKCDataOffset` | DMEM offset where the chosen signature is patched in |
| 0x0c | 4 | `InterfaceOffset` | DMEM offset of the application-interface table |
| 0x10 | 4 | `IMEMPhysBase` | IMEM load address |
| 0x14 | 4 | `IMEMLoadSize` | code size; the DMEM image follows the code at this offset |
| 0x18 | 4 | `IMEMVirtBase` | |
| 0x1c | 4 | `DMEMPhysBase` | DMEM load address |
| 0x20 | 4 | `DMEMLoadSize` | DMEM size; load `ALIGN(DMEMLoadSize, 256)` bytes |
| 0x24 | 2 | `EngineIdMask` | bit 10 (0x400) GSP; bit 0 SEC2; bit 2 NVDEC |
| 0x26 | 1 | `UcodeId` | 1..16, selects the fuse register |
| 0x27 | 1 | `SignatureCount` | number of 384-byte RSA-3K signatures |
| 0x28 | 2 | `SignatureVersions` | bitmap: bit n set means a signature exists for fuse version n |
| 0x2a | 2 | `Reserved` | |

The `SignatureCount` signatures (384 bytes each) follow immediately at descriptor + 0x2c, in increasing order of the set bits of
`SignatureVersions`.

**Choosing the signature (v3).** Read the GSP fuse register `NV_FUSE_OPT_FPF_GSP_UCODE1_VERSION(UcodeId - 1)` (0x8241c0 +
4 x (UcodeId - 1)). Let `f` be the position of its highest set bit plus one (0 if the register is 0), and `want = 1 << f`. If
`SignatureVersions & want` is 0, no signature matches and FWSEC cannot run. Otherwise the index is the number of set bits of
`SignatureVersions` below bit `f`. Copy that 384-byte signature into the DMEM image at `PKCDataOffset`.

#### 8.2.3 The application interface and the FRTS/SB command

The DMEM image contains an application-interface table at `InterfaceOffset`:

- Header (4 bytes): `version` (u8, must be 1), `header_size` (u8), `entry_size` (u8), `entry_count` (u8).
- `entry_count` entries of `entry_size` bytes from `header_size`: {`id` u32, `dmem_base` u32}.

The entry with id 4 (DMEMMAPPER) points (`dmem_base`, a DMEM offset) at the DMEM mapper, version 3, a packed structure of u32 fields
except where noted: `signature`, `version` (u16), `size` (u16), `cmd_in_buffer_offset`, `cmd_in_buffer_size`, `cmd_out_buffer_offset`,
`cmd_out_buffer_size`, `nvf_img_data_buffer_offset`, `nvf_img_data_buffer_size`, `printf_buffer_hdr`, `ucode_build_time_stamp`,
`ucode_signature`, `init_cmd`, `ucode_feature`, `ucode_cmd_mask0`, `ucode_cmd_mask1`, `multi_tgt_tbl`. `init_cmd` is at byte 0x2c.

Patch it:

1. Set `init_cmd` to 0x15 (FRTS) or 0x19 (SB).
2. At `cmd_in_buffer_offset` in DMEM write the command (packed, little-endian):

| Offset | Size | Field | FRTS | SB |
|---|---|---|---|---|
| 0x00 | 4 | read_vbios.ver | 1 | 1 |
| 0x04 | 4 | read_vbios.hdr | 24 (size of this sub-structure) | 24 |
| 0x08 | 8 | read_vbios.addr | 0 | 0 |
| 0x10 | 4 | read_vbios.size | 0 | 0 |
| 0x14 | 4 | read_vbios.flags | 2 | 2 |
| 0x18 | 4 | frts_region.ver | 1 | not written |
| 0x1c | 4 | frts_region.hdr | 20 | |
| 0x20 | 4 | frts_region.addr | FRTS address >> 12 | |
| 0x24 | 4 | frts_region.size | FRTS size >> 12 | |
| 0x28 | 4 | frts_region.type | 2 (FB) | |

#### 8.2.4 Running it

- **Turing (descriptor v2).** FWSEC is too large to PIO-load and is DMA-loaded by the generic falcon bootloader:
  1. Put the patched FWSEC image (non-secure code, secure code, DMEM) in DMA memory, laid out so that the code at offset `x` is the
     code that goes to IMEM address `x` ("mirror image").
  2. Reset the GSP falcon. Load the bootloader code by PIO into IMEM so that it ends at 64 KiB (`IMEM 0x10000 - code size`), tagged
     from `start_tag`, the bootloader's descriptor field (nouveau's `acr/bl.bin` descriptor: `start_tag`, `dmem_load_off`, `code_off`,
     `code_size`, `data_off`, `data_size`). Its boot vector is `start_tag << 8`.
  3. Write the bootloader DMEM descriptor (packed, 0x54 bytes) to DMEM offset 0: `reserved[4]` (u32, 0x00), `signature[4]` (0x10, 0),
     `ctx_dma` (0x20) = 4 (physical noncoherent sysmem index), `code_dma_base` (u64 at 0x24) = DMA address of the image,
     `non_sec_code_off` (0x2c) and `non_sec_code_size` (0x30), `sec_code_off` (0x34) and `sec_code_size` (0x38), `code_entry_point`
     (0x3c) = 0, `data_dma_base` (u64 at 0x40) = image address + DMEM image offset, `data_size` (0x48), `argc` (0x4c) = 0, `argv`
     (0x50) = 0.
  4. Program `FBIF_TRANSCFG(ctx_dma)`: target coherent sysmem, memory type physical (bits 2:0 = 5).
  5. Start the falcon with mailbox0 = 0 and wait for it to halt.
- **GA10x, AD10x (descriptor v3).** Reset the GSP falcon and select its falcon core, DMA- or PIO-load IMEM (`IMEMLoadSize` bytes to
  `IMEMPhysBase`) and DMEM (aligned size to `DMEMPhysBase`), program the BROM registers (`BROM_PARAADDR(0)` = `PKCDataOffset`,
  `BROM_ENGIDMASK` = `EngineIdMask`, `BROM_CURR_UCODE_ID` = `UcodeId`, `MOD_SEL` = 1), set the boot vector to 0, start with mailbox0
  = 0 and wait for halt. The details of the heavy-secure load are in [Falcon.md](Falcon.md).

Result: FRTS writes its status to `SW_SCRATCH(0x0e)` bits 31:16, SB to `SW_SCRATCH(0x15)` bits 15:0; 0 is success.

### 8.3 The booter (Turing to Ada)

`booter_load-<ver>.bin` and `booter_unload-<ver>.bin` have the same layout:

1. `nvfw_bin_hdr` at file offset 0. The ucode image is `data_size` bytes at `data_offset`.
2. At `header_offset`, `hs_header_v2`, nine u32: `sig_prod_offset`, `sig_prod_size`, `patch_loc`, `patch_sig`, `meta_data_offset`,
   `meta_data_size`, `num_sig`, `header_offset`, `header_size`. `patch_loc`, `patch_sig` and `num_sig` are **file offsets of u32 values**,
   not the values: read `loc = u32 at patch_loc`, `sig = u32 at patch_sig`, `cnt = u32 at num_sig`.
3. The signatures are `cnt` chunks of `sig_prod_size / cnt` bytes starting at file offset `sig_prod_offset + sig`.
4. At the second `header_offset`, `hs_load_header_v2`: `os_code_offset`, `os_code_size`, `os_data_offset`, `os_data_size`, `num_apps`,
   then `num_apps` entries {`offset`, `size`, `data_offset`, `data_size`}. Only app 0 is used.
5. On GA10x and AD10x, `meta_data_offset` points to three u32: the signature fuse version, the engine ID mask and the ucode ID.

Signature choice:

- Turing, GA100: one production signature (index 0); a falcon in debug mode would take the debug one, which the files do not carry.
- GA10x, AD10x: read the SEC2 fuse register `NV_FUSE_OPT_FPF_SEC2_UCODE1_VERSION(ucode_id - 1)` (0x824140 + 4 x (id - 1)); if it is 0
  use the last signature, otherwise index = file fuse version - (highest set bit position + 1). The index must not be negative.

Patch the chosen signature into the image at `loc` (an offset inside the DMEM image: DMEM offset `loc - os_data_offset`).

Load layout on SEC2:

| | Turing, GA100 | GA10x, AD10x |
|---|---|---|
| Non-secure IMEM | image [0, `os_code_size`) to IMEM `os_code_offset` | none |
| Secure IMEM | app 0: `app[0].size` bytes from image offset `os_code_size` (equal to `app[0].offset` in nova's reading) to IMEM `app[0].offset` | `app[0].size` bytes from image offset `app[0].offset` to IMEM 0 |
| DMEM | `os_data_size` bytes from `os_data_offset` to DMEM 0 | same |
| Boot vector | `os_code_offset` | `app[0].offset` |
| BROM registers | not used | PKC offset = `loc - os_data_offset`, engine mask, ucode ID from the metadata, RSA-3K |

Mailboxes: booter_load takes the WPR metadata address (mailbox0 low, mailbox1 high); on resume it takes the suspend/resume metadata
address instead (section 15.3). booter_unload takes 0xff/0xff for a full unload, or the suspend/resume metadata address when suspending.
Mailbox0 = 0 after the halt means success.

### 8.4 The RM image and its radix-3 table

1. Parse `gsp-<ver>.bin` as ELF64 and find the section `.fwimage`: that is the image GSP-RM runs. Find the signature section for the
   chip family (table in 1.1) and copy it into DMA memory aligned to 256 bytes.
2. Copy `.fwimage` into page-granular DMA memory (it need not be physically contiguous).
3. Build a three-level table of 64-bit physical page addresses, 512 per 4 KiB page:
   - level 2: as many pages as needed to list every 4 KiB page of the image, in order;
   - level 1: one page listing the level-2 pages;
   - level 0: one page whose first entry is the address of the level-1 page.
   One level-1 page limits the image to 512 x 512 x 4 KiB = 1 GiB.
4. `sysmemAddrOfRadix3Elf` in the WPR metadata is the address of the level-0 page; `sizeOfRadix3Elf` is the image size in bytes.

The same structure (level 0, 1, 2 over a page list) describes the suspend/resume buffer (15.3).

#### 8.4.1 Layout of the `gsp-<ver>.bin` container

**[linux-firmware]**, inspected; section names as NVIDIA's driver looks them up **[RM 570]** (`g_kernel_gsp_nvoc.h`, `kernel_gsp.c`):

- ELF64, little-endian, `e_type` 1 (relocatable), `e_machine` 243 (RISC-V), no program headers. It is a wrapper made with a binary-to-object
  tool: nothing in it is linked or relocated by the host.
- Sections, in file order: the null section; `.fwimage` (type PROGBITS, flags WRITE|ALLOC, file offset 0x40) holding the RM image;
  in 570.144 only, `.note.gnu.build-id`; `.fwversion`; one `.fwsignature_<family>` per supported family (4 KiB each) and, in the ga10x
  image, `.fwsignature_cc_gh100` and (570.144) `.fwsignature_cc_gb10x`; `.symtab`; `.strtab`; `.shstrtab`.
- `.fwversion`: the driver version as a NUL-terminated ASCII string (`"535.113.01"` 11 bytes, `"570.144"` 8 bytes). NVIDIA's driver
  refuses an image whose `.fwversion` is not exactly its own version string with its terminator; a driver binding to one RPC table set
  (17.3) should do the same check.
- `.note.gnu.build-id` (570.144): a standard ELF note, name size 4, descriptor size 20, type 3 (`NT_GNU_BUILD_ID`), name `"GNU"`, then a
  20-byte build ID. NVIDIA's driver keeps it to match the log-format file (8.6.1); booting does not need it.
- `.fwsignature_cc_<family>`: the signature to use instead of `.fwsignature_<family>` when the GPU runs in confidential-computing mode
  ([GspRm.Features.md](GspRm.Features.md) 6.3).
- `.symtab` holds only the wrapper's `_binary_..._start/_end/_size` symbols (the start and end of `.fwimage` and its size) and, in the
  535.113.01 images, one section symbol per section; ignore it.
- The `.fwimage` contents differ by family. In the tu10x image (TU10x, TU11x, GA100, libos 2) it is itself an ELF64 RISC-V executable
  (entry point 0x4009000) whose sections are the libos kernel, the per-chip `.tu10x_*`/`.ga100_*` code and data, a `.manifest`, and
  the init and RM task images; in the ga10x image (GA10x and later, libos 3) it is a flat binary that starts with RISC-V code. The host
  never parses `.fwimage`: it maps the bytes through the radix-3 table, and the bootloader and libos interpret them.

### 8.5 WPR2 layout and the WPR metadata

`GspFwWprMeta` is a 256-byte structure in DMA memory (full layout in the structure companions). `magic` = 0xdc3aae21371a60b3,
`revision` = 1.

#### 8.5.1 Heap size

The RM heap inside WPR2 is sized from the VRAM size:

`heap = os_carveout + base_rm + ALIGN(96 KiB x ceil(VRAM / 1 GiB), 1 MiB) + ALIGN(96 MiB, 1 MiB)`

| Term | Turing, GA100 (libos 2) | GA10x, AD10x (libos 3) | GH100, GB10x, GB20x |
|---|---|---|---|
| `os_carveout` | 0 | 20 MiB with 535.113.01, 22 MiB with 570.144 | 22 MiB |
| `base_rm` | 8 MiB | 8 MiB | 14 MiB |
| per-GB overhead | 96 KiB (0x18000) per GiB of VRAM, rounded up to 1 MiB | same | same |
| one client | 96 MiB (0x6000000) | same | same |
| clamp (nova) | [64 MiB, 256 MiB) | [88 MiB, 280 MiB) for 570.144 | same as libos 3 |

The minimum differs between the Linux sources: the 535.113.01 headers give 84 MiB for libos 3; the 570.144 headers as excerpted by
nouveau give 170 MiB (88 plus two deltas of 12 and 70), while nova's 570.144 bindings give 88 MiB and a maximum of 280 MiB. Nouveau
compares the byte count against the MiB figure, so in practice its minimum never applies. For an 8 GiB Ada board the formula gives
22 + 8 + 1 + 96 = 127 MiB, which both drivers use.

NVIDIA's own driver settles it **[RM 570, RM 535]** (`gsp_fw_heap.h`, `kernel_gsp.c` `_kgspCalculateFwHeapSize` and
`kgspGetFwHeapSize`, `g_kernel_gsp_nvoc.h`):

- The 170 MiB figure belongs to a code-coverage ("Bullseye") build of GSP-RM only; the released firmware is built without it
  (`RMCFG_FEATURE_GSPRM_BULLSEYE` = 0), so the minimum for 570.144 is 88 MiB. Nouveau's header excerpt took the wrong branch.
- How the host computes the heap: `heap = MAX(formula, minimum)`, then `heap = MIN(heap, pre-scrubbed limit)` (8.5.4). The maximum
  in the table below is applied only to a size forced by the `RmGspFirmwareHeapSizeMB` registry override, never to the formula.

| Bound (MiB) | Turing, GA100 | GA10x and later, 535.113.01 | GA10x and later, 570.144 |
|---|---|---|---|
| minimum, bare metal | 64 | 84 | 88 |
| minimum, vGPU | 64 | 549 | 581 |
| maximum of an override, bare metal | 256 | 276 | 280 |
| maximum of an override, vGPU | 256 | 1024 | 1040 |

The vGPU heap is not computed: it is a fixed 581 MiB (570.144) and the OS carve-out is 36 MiB instead of 22 MiB. nova's clamp to
[88, 280) MiB gives the same result as NVIDIA's driver for every bare-metal board, because the formula never exceeds 280 MiB (96 KiB
per GiB would need over 1.5 TiB of VRAM).

#### 8.5.2 Booter chips (Turing to Ada)

The host computes the whole layout, from the top of VRAM downwards:

1. `fb_size` = VRAM size (7.1 step 2).
2. VGA workspace: default base = `fb_size - 1 MiB`. If display is present, read `NV_PDISP_VGA_WORKSPACE_BASE` (0x625f04); if bit 3 is set,
   the workspace base is `(value & 0xffffff00) << 8` (bits 31:8 hold the base >> 16). If that base is below the default, use
   `fb_size - 128 KiB` instead. The workspace runs to `fb_size`.
3. VBIOS address = VGA workspace base. On GA100 only, if bit 0 of 0x1fa7c8 is set, read the MMU lock range (lo = (0x1fa82c >> 4) << 12,
   hi = (0x1fa830 >> 4) << 12); if hi >= lo, lower the VBIOS address to lo if lo is smaller.
4. FRTS: size 1 MiB (0 on GA100). Start = ALIGN_DOWN(VBIOS address, 128 KiB) - size.
5. Bootloader: start = ALIGN_DOWN(FRTS start - bootloader image size, 4 KiB).
6. RM image: start = ALIGN_DOWN(bootloader start - RM image size, 64 KiB).
7. WPR2 heap: start = ALIGN_DOWN(RM image start - heap size, 1 MiB); end = ALIGN_DOWN(RM image start, 1 MiB).
8. WPR2: start = ALIGN_DOWN(heap start - 256 (the metadata size), 1 MiB); end = FRTS end.
9. Non-WPR heap: 1 MiB directly below WPR2.

Fill the metadata:

| Field | Value |
|---|---|
| `sysmemAddrOfRadix3Elf`, `sizeOfRadix3Elf` | level-0 page address, image size |
| `sysmemAddrOfBootloader`, `sizeOfBootloader` | DMA address and size of the bootloader image |
| `bootloaderCodeOffset`, `bootloaderDataOffset`, `bootloaderManifestOffset` | `monitorCodeOffset`, `monitorDataOffset`, `manifestOffset` from the bootloader's `RM_RISCV_UCODE_DESC` |
| `sysmemAddrOfSignature`, `sizeOfSignature` | DMA address and size of the chip's signature section |
| `gspFwRsvdStart`, `nonWprHeapOffset`, `nonWprHeapSize` | non-WPR heap start, start, size |
| `gspFwWprStart` | WPR2 start |
| `gspFwHeapOffset`, `gspFwHeapSize` | WPR2 heap start, size |
| `gspFwOffset` | RM image start |
| `bootBinOffset` | bootloader start |
| `frtsOffset`, `frtsSize` | FRTS start, size |
| `gspFwWprEnd` | ALIGN_DOWN(VBIOS address, 128 KiB) |
| `fbSize` | VRAM size |
| `vgaWorkspaceOffset`, `vgaWorkspaceSize` | VGA workspace start, size |
| `bootCount` | 0 |
| `gspFwHeapVfPartitionCount` | 0 (the vGPU VF count when vGPU is enabled) |
| `pmuReservedSize` (570) | 0 on these chips |
| `sysmemAddrOfCrashReportQueue`, `sizeOfCrashReportQueue` | 0, or a system-memory CrashCat queue if the host provides one **[RM 570]** (optional; the Linux drivers pass 0) |
| `flags` (570, u8) | **[RM 570]** (`gsp_fw_wpr_meta.h`): bit 0 `CLOCK_BOOST` (boot GSP-RM with boosted clocks; NVIDIA's driver sets it by default on Turing to Ada), bit 1 `RECOVERY_MARGIN_PRESENT` (a margin was left above WPR2 after a failed boot attempt, see below), bit 2 `PPCIE_ENABLED` (protected-PCIe confidential computing, Hopper and later). The Linux drivers leave the byte 0 |
| `verified` | 0. The value 0xa0a0a0a0a0a0a0a0 means "verified" (structure definition); which firmware stage writes it, and into which copy, no source shows, and no host driver reads it back |
| everything else | 0 |

**[RM 570]** NVIDIA's driver, when retrying a boot that failed, lowers `gspFwWprEnd` by a margin (by default the previous WPR size,
times the number of attempts) and sets flag bit 1; on a first boot the margin is 0 and the layout is exactly the one above.

#### 8.5.3 FMC chips (GH100, GB10x, GB20x)

Only sizes and system-memory addresses are filled; the ACR in the FMC places the regions and writes the offsets:

| Field | Value |
|---|---|
| radix-3, bootloader and signature fields | as above |
| `nonWprHeapSize` | 2 MiB (GH100, GB10x), 2 MiB + 128 KiB (GB20x) |
| `gspFwHeapSize` | the heap formula |
| `frtsSize` | 1 MiB |
| `vgaWorkspaceSize` | 128 KiB |
| `pmuReservedSize` | 0 (GH100), ALIGN(8 MiB + 16 MiB + 4 KiB, 128 KiB) = 0x1820000 (GB10x, GB20x) |

After boot, the static info of 570.144 reports where the regions ended up (`fwWprLayoutOffset`: the non-WPR heap offset and the FRTS
offset); a driver needs them for suspend (15.2). **[RM 570]** NVIDIA's driver copies the two values into its own `GspFwWprMeta`
(`nonWprHeapOffset`, `frtsOffset`) right after `GET_GSP_STATIC_INFO`, so that the suspend size formula of 15.2 works unchanged on
these chips. On these chips the heap is never limited by the pre-scrubbed area (8.5.4): the FMC scrubs what it needs.

#### 8.5.4 The pre-scrubbed area and the scrubber ucode (Turing to Ada)

**[RM 570, RM 535]** (`kernel_gsp.c` `kgspGetFwHeapSize`, `_kgspPrepareScrubberImageIfNeeded`; `arch/turing/kernel_gsp_tu102.c`
`kgspCalculateFbLayout_TU102`, `kgspBootstrap_TU102`; `arch/ada/kernel_gsp_ad102.c`; `g_kernel_gsp_nvoc.c/.h`):

On TU10x, TU11x, GA10x and AD10x the boot firmware scrubs (clears) only the top 256 MiB of VRAM before the driver loads. Nothing in
WPR2 or the non-WPR heap may lie below that, because GSP-RM may not use unscrubbed memory until it has scrubbed the rest itself.
GA100 has no such limit (its pre-scrubbed size is unlimited), nor do Hopper and Blackwell.

1. Heap limit. On TU10x, TU11x and GA10x (no scrubber ucode), when computing the heap in 8.5.2 step 7, cap it at
   `256 MiB - (pre + post)`, where `pre` = ALIGN(256, 1 MiB) + ALIGN(non-WPR heap size, 1 MiB) (the metadata and the non-WPR heap below
   the heap) and `post` = ALIGN(`fb_size` - RM image start, 1 MiB) (everything above the heap). NVIDIA's 535.113.01 driver uses the
   looser `256 MiB - (fb_size - RM image start)` (no `pre`, no alignment). The cap is applied after the minimum
   of 8.5.1, so it wins if the two conflict. For any normal board the formula is far below the cap (an 8 GiB board needs about
   127 + 1 + 1 + 64 MiB), but an RM image or heap override that pushes `fb_size - nonWprHeapOffset` past 256 MiB would leave GSP-RM in
   unscrubbed memory.
2. AD10x instead has the scrubber ucode (`scrubber-570.144.bin`, 8.1). After computing the layout, if `fb_size - gspFwRsvdStart` (the
   whole GSP reservation) exceeds 256 MiB, load the scrubber and run it during the cold boot, after FWSEC-FRTS and after the GSP has
   been reset into RISC-V mode with the libos address in its mailboxes (7.2 step 4), and before booter_load:
   - If `NV_PGC6_BSI_SECURE_SCRATCH_15` (BAR0 0x1180fc, `dev_gc6_island.h`; called `BSI_VPR_SECURE_SCRATCH_15` in the AD102 addendum
     header) bits 31:29 (`SCRUBBER_HANDOFF`) already read 3 or more, the scrubber has run
     since the last reset: skip it.
   - Otherwise reset SEC2 and run the scrubber on it as a heavy-secure ucode exactly like booter_load (signature chosen with the SEC2
     fuse for ucode ID 0x0d, i.e. the word at 0x824140 + 4 x (0x0d - 1) = 0x824170, `NV_FUSE_OPT_FPF_SEC2_UCODE1_VERSION` plus 4 per
     ucode ID above 1, **[RM 570]** `kernel_sec2_ga100.c`; no mailbox arguments), wait for the halt, and
     check that the hand-off field now reads 3 or more. Anything else is a failed boot.
   It is not run on resume or GC6 exit. 535.113.01 has the same mechanism, but linux-firmware ships no 535.113.01 scrubber image, so
   with that version the heap must stay within the 256 MiB limit of step 1.

### 8.6 Libos arguments and the log buffers

The libos argument page is one 4 KiB page of `LibosMemoryRegionInitArgument` entries (32 bytes each: `id8` u64, `pa` u64, `size` u64,
`kind` u8, `loc` u8, 6 bytes padding), terminated by a zero entry. Its physical address goes to the GSP mailboxes (Turing to Ada) or to
`GSP_RM_PARAMS.bootArgsOffset` (FMC chips). The drivers fill four entries:

| Index | Name (`id8`) | Size | Content |
|---|---|---|---|
| 0 | `LOGINIT` | 64 KiB | log of early initialisation and exception dumps |
| 1 | `LOGINTR` | 64 KiB | log of the interrupt task |
| 2 | `LOGRM` | 64 KiB | the RM log |
| 3 | `RMARGS` | 4 KiB | `GSP_ARGUMENTS_CACHED` |

`id8` is the name's ASCII bytes packed into a u64 with the first character in the most significant used byte ("LOGRM" = 0x4c4f47524d).
`kind` = 1 (contiguous), `loc` = 1 (system memory).

Each log buffer is self-describing: its first u64 is the "put" pointer, written by GSP (0 while nothing has been logged). Before boot
the host fills the u64s from byte 8 onwards with the physical address of every 4 KiB page of the buffer itself (libos reads them to map
the buffer); once logging starts, the same words are reused as log storage (8.6.1).

#### 8.6.1 Log record format

**[RM 570]** (`src/common/uproc/os/common/include/libos_log.h`, `liblogdecode.h`, `libos-v3.1.0/lib/liblogdecode.c` and `libelf.c`;
`kernel_gsp.c` `_kgspInitLibosLoggingStructures`):

- The buffer is an array of u64 words. Word 0 is `put`; words 1 to N, N = buffer size / 8 - 1, are a ring. `put` is a running count
  of words ever written: it is not wrapped, and the word for running index k is `1 + (k mod N)`. A reader keeps the `put` it saw last;
  if the new `put` exceeds the old one by more than N, the oldest records were overwritten.
- GSP appends each record as: its arguments (one u64 each, in order), then a u64 **metadata pointer**, then a u64 **timestamp**, and
  advances `put` past them. Records are therefore read backwards from `put`: timestamp at `put - 1`, metadata pointer at `put - 2`,
  then `argumentCount` arguments below that, the last argument first. The timestamp is only used to merge the three buffers in order.
  (This replaces the reading in a nouveau comment that `put` is an index below the buffer size; NVIDIA's decoder, which this follows,
  treats it as a running count.)
- The metadata pointer is a GSP virtual address of a `libosLogMetadata` record stored in the firmware's logging sections: `filename`
  pointer (u64), `format` pointer (u64), `lineNumber` (u32, padded to 8 bytes), `argumentCount` (u8), `printLevel` (u8: 1 info, 2
  notice, 3 warning, 4 error), `specialType` (u8). An extended form starts with `versionExtended` = 0x8000000000000000 (read where
  `filename` would be) followed by a pointer to the ELF section name of the task whose symbols the record refers to, then the normal
  metadata. `format` is a printf-style string; `%s` arguments are again GSP addresses of strings in the logging sections.
- The metadata, format strings and file names are not in the host's memory or in `gsp-<ver>.bin`: they live in the log-format ELF
  (`gsp_log_<family>.bin`, 8.1), whose `.fwversion` must match and whose `.fwlogging` section is itself an ELF (or an ELF container
  with one ELF per task, sections `.fwlogging_init`, `.fwlogging_rm`, `.fwlogging_kernel_<family>`, ...). A pointer is resolved by
  finding the program header (or, failing that, the section) whose address range contains it and reading at the matching file offset.
  Which task ELF a buffer uses: LOGINIT `.fwlogging_init`, LOGINTR and LOGRM `.fwlogging_rm`.
- Without that file the records cannot even be delimited, because `argumentCount` is part of the metadata. A driver without it can
  only check `put` (non-zero proves GSP ran) and save the raw buffers for offline decoding, as nouveau does through debugfs.

Buffer sizes in NVIDIA's driver **[RM 570]**: LOGINIT 64 KiB, LOGINTR and LOGRM 64 KiB each (256 KiB in debug builds), plus a 64 KiB
LOGMNOC buffer on configurations that have it; the Linux drivers' three 64 KiB buffers match the release sizes.

`GSP_ARGUMENTS_CACHED` (RMARGS):

| Field | 535.113.01 offset | 570.144 offset | Value |
|---|---|---|---|
| `messageQueueInitArguments.sharedMemPhysAddr` | 0x00 | 0x00 | address of the shared queue memory (10.1), i.e. of its PTE array |
| `.pageTableEntryCount` | 0x08 | 0x08 | number of 4 KiB pages of the shared memory (PTE pages included) |
| `.cmdQueueOffset` | 0x10 | 0x10 | byte offset of the command queue from the start of the shared memory |
| `.statQueueOffset` | 0x18 | 0x18 | byte offset of the message ("status") queue |
| `.locklessCmdQueueOffset`, `.locklessStatQueueOffset` | 0x20, 0x28 | absent | 0 |
| `srInitArguments.oldLevel` | 0x30 | 0x20 | 0 at boot; 3 on resume |
| `srInitArguments.flags` | 0x34 | 0x24 | 0 at boot; on resume 570.144 sets bit 0 (preserving) and bit 2 (PM transition) |
| `srInitArguments.bInPMTransition` | 0x38 | 0x28 | 0 at boot; 1 on resume |
| `gpuInstance` | 0x3c | 0x2c | 0 |
| `bDmemStack` | absent | 0x30 | 1 |
| `profilerArgs.pa`, `.size` | 0x40, 0x48 | 0x38, 0x40 | 0 |

### 8.7 The FMC image (GH100, GB10x, GB20x)

#### 8.7.1 Validation

`fmc-<ver>.bin` is an ELF32 file. Check the header strictly before trusting any offset in it: `e_ehsize` = 52, `e_shentsize` = 40,
`e_shnum` = 6, `e_shstrndx` = 1, `e_type` = 0, `e_machine` = 0, `e_version` = 1, `e_shoff` = 52. Section 1 is the string table
(`SHT_STRTAB`, flags `SHF_STRINGS`); every other section is `SHT_PROGBITS` with flags ALLOC | MASKOS | MASKPROC | OS_NONCONFORMING.
Every section must lie inside the file, and (as nouveau checks) start at or after the end of the section header table
(`e_shoff` + `e_shnum` x `e_shentsize`). When a section's `sh_info` is non-zero it is the standard CRC-32 of the section's bytes, and must
match.

**[linux-firmware]** The three published images (GH100, GB100, GB202) contain exactly these six sections and nothing else, in this
order: null, `.shstrtab` (at file offset 0x124, 0x2a bytes), `hash`, `signature`, `publickey`, `image` (the last ending at the end of
the file); every section after the string table has a non-zero CRC-32 in `sh_info`, and every one matches. The flags value of the four
data sections is 0xfff00102. Checked properties of the contents:

- `hash` is the SHA-384 digest of the `image` section (recomputed: equal in all three files).
- GH100 (COT version 1): `publickey` and `signature` are 384 bytes each, the size of an RSA-3072 modulus and signature.
- GB10x and GB20x (COT version 2): `publickey` is 97 bytes starting with 0x04 and `signature` is 96 bytes, the sizes of an uncompressed
  NIST P-384 point and an ECDSA P-384 signature (r and s, 48 bytes each). GB100 and GB202 carry the same public key.
- `image` is opaque to the host; it is copied as a whole and its integrity is FSP's business.

Sections by name:

| Section | Size GH100 | Size GB10x, GB20x | Use |
|---|---|---|---|
| `image` | any | any | The FMC program; copy to DMA memory, its address goes in the COT message |
| `hash` | 48 | 48 | SHA-384 of the image, copied into the COT message |
| `publickey` | 384 | 97 | Copied into the COT message |
| `signature` | 384 | 96 | Copied into the COT message |

The COT version is 1 on GH100 and 2 on GB10x and GB20x; the key and signature sizes follow from it.

#### 8.7.2 `GSP_FMC_BOOT_PARAMS`

80 bytes in DMA memory, read by the FMC:

| Offset | Field | Value |
|---|---|---|
| 0x00 | `initParams.regkeys` | 0 without confidential computing or NVLink encryption (bits below) |
| 0x08 | `bootGspRmParams.target` | DMA target of the metadata: 1 (`GSP_DMA_TARGET_COHERENT_SYSTEM`) for cached (snooped) memory, 2 for uncached |
| 0x0c | `bootGspRmParams.gspRmDescSize` | 256, the size of `GspFwWprMeta` (or of `GspFwSRMeta` on resume). NVIDIA's driver passes the structure size; nouveau passes the size of the DMA buffer holding it |
| 0x10 | `bootGspRmParams.gspRmDescOffset` | DMA address of the WPR metadata; on resume, of the suspend/resume metadata (15.2, 15.3) |
| 0x18 | `bootGspRmParams.wprCarveoutOffset` | 0 (the ACR chooses) |
| 0x20 | `bootGspRmParams.wprCarveoutSize` | 0 |
| 0x24 | `bootGspRmParams.bIsGspRmBoot` | 1 |
| 0x28 | `gspRmParams.target` | DMA target of the libos argument page: 2 (`GSP_DMA_TARGET_NONCOHERENT_SYSTEM`) when it is uncached, as in both NVIDIA's driver and nouveau |
| 0x30 | `gspRmParams.bootArgsOffset` | DMA address of the libos argument page |
| 0x38 | `gspSpdmParams.target` | 0; with confidential computing 1 (coherent system memory) |
| 0x40 | `gspSpdmParams.payloadBufferOffset` | 0; with confidential computing the DMA address of the SPDM payload buffer |
| 0x48 | `gspSpdmParams.payloadBufferSize` | 0; with confidential computing its size |

`GSP_DMA_TARGET`: 0 local FB, 1 coherent system memory, 2 noncoherent system memory. **[RM 570]** NVIDIA's driver derives each target
from the memory it allocated (`_kgspMemdescToDmaTarget`): cached system memory is 1, uncached system memory 2, VRAM 0. It allocates the
WPR metadata cached (target 1) and the suspend/resume metadata uncached, so on resume `bootGspRmParams.target` is 2 in NVIDIA's driver
while nouveau keeps 1; both name memory the FMC can read on a cache-coherent host.

`initParams.regkeys` **[RM 570]** (`gsp_proxy_reg.h`, `conf_compute.c`, `kernel_nvlinkoverrides.c`, `kernel_gsp_gh100.c`): settings
the FMC applies before GSP-RM starts, as an OR of the confidential-computing and NVLink settings:

| Bits | Name | Values |
|---|---|---|
| 0 | `CONFIDENTIAL_COMPUTE` | 1: boot in confidential-computing mode |
| 1 | `CONF_COMPUTE_EARLY_INIT` | 1: early initialisation of confidential computing |
| 2 | `CONF_COMPUTE_DEV_MODE` | 1: confidential-computing development mode |
| 4:3 | `CONF_COMPUTE_MULTI_GPU_MODE` | 0 none, 1 protected PCIe |
| 5 | `NVLINK_ENCRYPTION` | 1: encrypt NVLink traffic |

A driver that does not support confidential computing passes 0, and then `gspSpdmParams` stays 0 as well. With confidential computing
the host first sets up SPDM communication buffers and, after the PRIV target mask is released (7.3 step 6), runs an SPDM session with
GSP before waiting for the lockdown release; that protocol is described in [GspRm.Features.md](GspRm.Features.md) 6.4 and 6.5.

### 8.8 FSP messages (GH100, GB10x, GB20x)

#### 8.8.1 Transport

FSP's EMEM channel 0 (1 KiB) carries one message at a time in each direction. All sizes are multiples of 4 bytes.

Send:
1. Wait until `NV_PFSP_QUEUE_HEAD(0)` == `NV_PFSP_QUEUE_TAIL(0)` (FSP has consumed the previous message).
2. Write `EMEMC` (FSP falcon +0xac0) = auto-increment on write (bit 24), block 0, offset 0; then write the message one u32 at a time to
   `EMEMD` (+0xac4).
3. Write `QUEUE_TAIL(0)` = message size - 4 (the offset of the last word), then `QUEUE_HEAD(0)` = 0.

Receive:
1. Poll until `NV_PFSP_MSGQ_HEAD(0)` != `NV_PFSP_MSGQ_TAIL(0)` (2 s).
2. Size = tail - head + 4. Reject anything above 1 KiB.
3. Write `EMEMC` = auto-increment on read (bit 25), offset 0, and read the words from `EMEMD`.
4. Write `MSGQ_TAIL(0)` = 0, then `MSGQ_HEAD(0)` = 0.

#### 8.8.2 Framing

Every message starts with an MCTP transport header and an NVDM message header, both u32:

| Word | Bits | Field | Value |
|---|---|---|---|
| MCTP header | 31 | SOM (start of message) | 1 |
| | 30 | EOM (end of message) | 1 |
| | 29:28 | packet sequence | 0 |
| | 27 | tag owner | 0 |
| | 26:24 | message tag | 0 |
| | 23:16 | source endpoint ID | 0 |
| | 15:8 | destination endpoint ID | 0 |
| | 7:4 | reserved | 0 |
| | 3:0 | header version | 0 |
| NVDM header | 6:0 | MCTP message type | 0x7e (vendor-defined, PCI) |
| | 7 | integrity check | 0 |
| | 23:8 | PCI vendor ID | 0x10de |
| | 31:24 | NVDM type | 0x13 PRC (configuration knobs), 0x14 COT, 0x15 response |

A response has NVDM type 0x15 and a 12-byte payload {`taskId`, `commandNvdmType`, `errorCode`}. Check SOM = EOM = 1, the message type,
the vendor ID, NVDM type 0x15, `commandNvdmType` == the type sent, and `errorCode` == 0.

#### 8.8.3 The COT message

Payload `NVDM_PAYLOAD_COT` (packed, 860 bytes; 868 with the two headers):

| Offset | Size | Field | Value |
|---|---|---|---|
| 0x000 | 2 | `version` | 1 (GH100) or 2 (GB10x, GB20x) |
| 0x002 | 2 | `size` | 860 |
| 0x004 | 8 | `gspFmcSysmemOffset` | DMA address of the FMC `image` section |
| 0x00c | 8 | `frtsSysmemOffset` | 0 |
| 0x014 | 4 | `frtsSysmemSize` | 0 |
| 0x018 | 8 | `frtsVidmemOffset` | FRTS position measured from the end of VRAM, see below; 0 on resume |
| 0x020 | 4 | `frtsVidmemSize` | 1 MiB; 0 on resume |
| 0x024 | 48 | `hash384` | `hash` section |
| 0x054 | 384 | `publicKey` | `publickey` section (zero-padded) |
| 0x1d4 | 384 | `signature` | `signature` section (zero-padded) |
| 0x354 | 8 | `gspBootArgsSysmemOffset` | DMA address of `GSP_FMC_BOOT_PARAMS` |

`frtsVidmemOffset` = end-of-VRAM reservation, then, if a PMU reservation exists, ALIGN(reservation + `pmuReservedSize`, 2 MiB). The
end-of-VRAM reservation is 2 MiB on GH100. For GB10x and GB20x nova uses 2 MiB + 128 KiB and nouveau uses the non-WPR heap size (2 MiB
on GB10x, 2 MiB + 128 KiB on GB20x); after the 2 MiB alignment both give 28 MiB with the 0x1820000 PMU reservation.

The PRC message (NVDM type 0x13) reads a configuration knob: payload {`sub_message_id` u8 = 0x0c (read), `flags` u8 (bit 1: the value
active for this boot), `object_id` u8 (0x29 = vGPU mode), reserved u8}; the reply payload after the response header is {value low u8,
value high u8, 2 reserved}. nova uses it to learn whether vGPU is enabled (value 1).

### 8.9 nova's TLV container

The `.tlv` files start with the four bytes `NVFW`, followed by blocks: a four-byte ASCII tag, a little-endian u32 length, and the value,
padded to a multiple of 4. The blocks must exactly fill the file. Tags used:

| Tag | Type | Meaning | Files |
|---|---|---|---|
| `VERS` | string | firmware version | all |
| `BLOB` | bytes | the ucode image | booter, bootloaders, FMC |
| `SIGN`, `NSIG` | bytes, u32 | the signatures, and how many (equal-sized chunks) | booter, gsp, FMC (`SIGN` only) |
| `DAOF`, `DASZ`, `CDOF`, `CDSZ` | u32 | data offset/size, code offset/size | booter, bootloader |
| `PLOC` | u32 | signature patch location | booter |
| `FUSE`, `ENID`, `UCID` | u32 | fuse version, engine ID mask, ucode ID | booter |
| `A0CO`, `A0CS` | u32 | app 0 code offset and size | booter |
| `MFOF`, `APPV` | u32 | manifest offset, application version | GSP bootloader |
| `STRT` | u32 | start tag | generic falcon bootloader |
| `SIZE`, `FILE` | u32, string | RM image size and the file name of the RM image | gsp |
| `HASH`, `PKEY` | bytes | FMC hash and public key | FMC |

### 8.10 The CPU sequencer

On Turing to Ada, GSP-RM sends event `GSP_RUN_CPU_SEQUENCER` (0x1002) during boot and resume: a small register program the host runs on
its behalf. Payload: `bufferSizeDWord`, `cmdIndex` (number of used u32 in the buffer), `regSaveArea[8]`, then the command buffer. Each
command is an opcode u32 followed by its payload:

| Opcode | Name | Payload u32 | Host action |
|---|---|---|---|
| 0 | REG_WRITE | addr, val | write BAR0 `addr` |
| 1 | REG_MODIFY | addr, mask, val | read-modify-write: `(old & ~mask) \| val` |
| 2 | REG_POLL | addr, mask, val, timeout (us, 0 = 4 s), error | poll until `(read & mask) == val` |
| 3 | DELAY_US | val | busy-wait |
| 4 | REG_STORE | addr, index | read `addr` into `regSaveArea[index]` (host copy) |
| 5 | CORE_RESET | none | reset the GSP falcon, set `FBIF_CTL` bit 7, write `DMACTL` = 0 |
| 6 | CORE_START | none | if `CPUCTL` bit 6 (alias enable) is set write 2 to `CPUCTL_ALIAS`, otherwise write 2 to `CPUCTL` |
| 7 | CORE_WAIT_FOR_HALT | none | poll `CPUCTL` bit 4 (2 s) |
| 8 | CORE_RESUME | none | see below |

CORE_RESUME: reset the GSP falcon (with the RISC-V core selected), write the libos argument address to GSP `MAILBOX0/1`, start SEC2 (it
holds booter_load, loaded with the suspend/resume metadata address, 15.3), poll `NV_PGC6_BSI_SECURE_SCRATCH_14` bit 26 (2 s), check
SEC2 mailbox0 == 0, write `appVersion` to GSP `OS`, and check that the RISC-V core is active. **[RM 570]** NVIDIA's driver writes the
address of the libos argument page it allocated at first boot (it keeps the page until the driver unloads) here; see 15.3 for nouveau's
deviation.

No reply is sent for the sequencer event; GSP-RM continues by itself.

## 9. Memory management

The page-table formats are those of the chip ([MemoryAndFifo.md](MemoryAndFifo.md)). What changes with GSP-RM is who owns which tables.

### 9.1 VA spaces

Every channel needs an RM VA-space object (class `FERMI_VASPACE_A`, 0x90f1) under the device. Parameters (`NV_VASPACE_ALLOCATION_
PARAMETERS`): `index` = 0 (`NV_VASPACE_ALLOCATION_INDEX_GPU_NEW`), `flags`. There are two ways to use it:

- **Host-owned page tables (nouveau's user VMs).** Allocate with flag bit 3 (`IS_EXTERNALLY_OWNED`). Then send
  `NV0080_CTRL_CMD_DMA_SET_PAGE_DIRECTORY` (0x801813) on the device: `physAddress` = the host's top-level page directory, `numEntries` =
  number of entries of the top level, `flags` bits 1:0 aperture (0 VIDMEM, 1 coherent sysmem, 2 noncoherent sysmem), `hVASpace` = the
  VA-space handle. RM then uses the host's tables. Before freeing, send `NV0080_CTRL_CMD_DMA_UNSET_PAGE_DIRECTORY` (0x801814).
- **RM-shared VA space (nouveau's kernel VM).** Allocate without the flag. RM needs a reserved window at VA 0x1_0000_0000, size 512 MiB
  (`SPLIT_VAS_SERVER_RM_MANAGED_VA_START/SIZE`). The host reserves that range in its own tables at the 512 MiB page size (page shift 29),
  then sends `NV90F1_CTRL_CMD_VASPACE_COPY_SERVER_RESERVED_PDES` (0x90f10106) on the VA space: `pageSize` = 512 MiB, `virtAddrLo/Hi` =
  the window, `numLevelsToCopy`, and per level from the top: `physAddress` of the level's first table, `size` (entries x entry size),
  `aperture` = 1 (video memory), `pageShift` of that level. RM fills its PDEs under the window.

### 9.2 BAR2 (instance-memory aperture)

The host builds its own BAR2 page tables and then tells RM where they are with RPC `UPDATE_BAR_PDE` (70), payload
`UpdateBarPde_v15_00` {`barType` u32, `entryValue` u64, `entryLevelShift` u64}: `barType` = 1 (`NV_RPC_UPDATE_PDE_BAR_2`; 0 is BAR1),
`entryValue` = the 64-bit content of entry 0 of the host's BAR2 root page directory (the PDE that points at the next level),
`entryLevelShift` = the VA shift one root entry covers (47 with the Turing-and-later 5-level layout, where the root PD3 has 4 entries
of 2^47 bytes). On teardown send it again with `entryValue` = 0, and wait for the reply both times. Afterwards RM reports its own
BAR2 page-directory base in `bar2PdeBase`.

BAR2 writes are posted: to flush them, read a word back through a write-combined BAR2 mapping (nouveau maps the first VRAM page for
this; before BAR2 is up it reads the first page of the raw BAR2 aperture instead), with a full memory barrier before the read.

### 9.3 BAR1

RM owns the BAR1 page directory; its address is `bar1PdeBase` in the static info. Nouveau maps its BAR1 VMM onto RM's directory at
that address instead of allocating its own.

### 9.4 Usable VRAM

Use only the FB regions of the static info that are neither reserved nor protected. The space between the end of the last usable region
and the WPR2 non-WPR heap is RM's (nouveau records it as `rsvd_size` and must preserve it on suspend).

### 9.5 Memory objects

When RM needs to know about host memory (suspend buffers, display instance memory) the host describes it:

- RPC `ALLOC_MEMORY` (4), `rpc_alloc_memory_v13_01`: `hClient`, `hDevice`, `hMemory`, `hClass` (`NV01_MEMORY_LIST_SYSTEM` 0x81 for
  scattered system memory, `NV01_MEMORY_LIST_FBMEM` 0x82 for VRAM), `flags` (NVOS02 bits: physicality contiguous/noncontiguous, location
  PCI or VIDMEM, coherency, mapping NO_MAP), `pteAdjust` = 0, `format` (6 for VRAM lists), `length`, `pageCount`, then a PTE list
  descriptor {`idr`:2, reserved:14, `length`:16} followed by `pageCount` page frame numbers (address >> 12).
- `NV_MEMORY_DESC_PARAMS` inside channel allocations: {`base` u64, `size` u64, `addressSpace` (1 sysmem, 2 vidmem), `cacheAttrib` (0
  uncached, 1 cached)}.

### 9.6 MMU fault buffers

**[RM 570, RM 535]** (`kern_gmmu.c`, `nv_gpu_ops.c`, `containers/queue.h`, `queue.c`, `ctrl2080internal.h`, `clc369.h`; the controls
and structures are identical in both versions). The Linux drivers do not use fault buffers with GSP-RM.

A driver needs this only for demand paging or shared virtual memory (replayable faults) or to see the details of non-replayable faults
itself. Without it, a non-replayable fault still kills the channel through `RC_TRIGGERED` and is logged through `OS_ERROR_LOG` (14.2,
15.4). The fault-buffer entry is the hardware's 32-byte packet (`NVC369_BUF_SIZE` = 32), described in
[MemoryAndFifo.md](MemoryAndFifo.md) section 14.5 and [TuringAndLater.md](TuringAndLater.md) section 9.7.

Sizes. Ask `NV2080_CTRL_CMD_INTERNAL_GMMU_GET_STATIC_INFO` (0x20800a59) on the internal subdevice. Reply, four u32:
`replayableFaultBufferSize`, `replayableShadowFaultBufferMetadataSize`, `nonReplayableFaultBufferSize`,
`nonReplayableShadowFaultBufferMetadataSize` (bytes; the metadata sizes are non-zero only with confidential computing).

Replayable faults (the hardware buffer is host memory, RM programs it):

1. Allocate `replayableFaultBufferSize` bytes of cached system memory (VRAM only with confidential computing), page-granular, at most
   256 pages (`NV2080_CTRL_INTERNAL_GMMU_FAULT_BUFFER_MAX_PAGES`).
2. Send `NV2080_CTRL_CMD_INTERNAL_GMMU_REGISTER_FAULT_BUFFER` (0x20800a9b) on the internal subdevice. Parameters (0x810 bytes):
   `hClient` u32 @0x00 and `hObject` u32 @0x04 (in NVIDIA's driver, the client and handle of the `MMU_FAULT_BUFFER` (0xc369) object
   whose creation triggered the registration), `faultBufferSize` u32 @0x08, then at @0x10
   `faultBufferPteArray[256]` u64, the physical address of each 4 KiB page in order. RM programs the buffer address, size and enable.
3. The host then services the buffer directly: it reads the buffer's PUT register and writes its GET register in the fault-buffer
   register block (TuringAndLater.md 5.2), as it would without GSP-RM; NVIDIA's driver hands these register addresses to its UVM module.
4. Teardown: `NV2080_CTRL_CMD_INTERNAL_GMMU_UNREGISTER_FAULT_BUFFER` (0x20800a9c), no parameters, then free the memory.

The two handles **[RM 570]** (`kern_gmmu.c` `subdeviceCtrlCmdInternalGmmuRegisterFaultBuffer` and `kgmmuFaultBufferReplayableSetup`,
`arch/volta/kern_gmmu_gv100.c`; internal controls are executed by the physical RM, which under GSP is GSP-RM): the handler only stores
them, and the fault-servicing code later uses them to look up event notifications registered on that object in the physical RM's own
client database, to signal fault-buffer overflow (`NVC369_NOTIFIER_MMU_FAULT_ERROR`) and non-replayable faults in privileged contexts
(`NVC369_NOTIFIER_MMU_FAULT_NON_REPLAYABLE_IN_PRIV`). When the pair names no object with notifications there, as is the case for an
object that exists only on the host, the lookup fails and nothing is signalled; the buffer itself works regardless. A driver may pass
its own client and object handles (or 0) and rely on the buffer's PUT pointer and the `MMU_FAULT_QUEUED` event instead.

Non-replayable faults (the hardware buffer belongs to GSP-RM, which copies each packet into a host "shadow" buffer):

1. Allocate the shadow buffer: `nonReplayableFaultBufferSize` bytes of system memory (plus the metadata size), page-granular, at most
   3000 pages. Allocate separately one page for the queue header below.
2. Initialise the queue header (a ring of 32-byte entries kept in the shadow buffer's pages, entry i at byte i x 32):

   | Offset | Size | Field | Initial value |
   |---|---|---|---|
   | 0x00 | 8 | `capacity` | number of slots = buffer size / 32 (one slot is always left empty, so `capacity - 1` faults fit) |
   | 0x08 | 8 | allocator pointer | 0 (host-private in NVIDIA's driver) |
   | 0x10 | 8 | data pointer | 0 (host-private) |
   | 0x18 | 8 | `msgSize` | 32 |
   | 0x40 | 8 | `getIdx` | 0; written by the host (consumer), on its own 64-byte line |
   | 0x80 | 8 | `putIdx` | 0; written by GSP-RM (producer), on its own 64-byte line |

3. Send `NV2080_CTRL_CMD_INTERNAL_GMMU_REGISTER_CLIENT_SHADOW_FAULT_BUFFER` (0x20800a9d) on the internal subdevice. Parameters:
   `shadowFaultBufferQueuePhysAddr` u64 @0x00 (the header page), `shadowFaultBufferSize` u32 @0x08, `shadowFaultBufferMetadataSize`
   u32 @0x0c, `shadowFaultBufferPteArray[3000]` u64 @0x10 (the shadow buffer's pages), `shadowFaultBufferType` u32 @0x5dd0
   (0 non-replayable, 1 replayable), `faultBufferSharedMemoryPhysAddr` u64 @0x5dd8 (0; used only for the replayable buffer under
   confidential computing); 0x5de0 bytes in all.
4. On every `MMU_FAULT_QUEUED` event (0x1005, 14.2), drain the ring: while `getIdx` != `putIdx`, copy the 32-byte entry at
   `getIdx` x 32, then (after a read barrier, so the copy completes first) write `getIdx` = (`getIdx` + 1) mod `capacity`.
5. Teardown: `NV2080_CTRL_CMD_INTERNAL_GMMU_UNREGISTER_CLIENT_SHADOW_FAULT_BUFFER` (0x20800a9e) with `shadowFaultBufferType` u32.

The same shadow mechanism exists for the replayable buffer (type 1) and is what NVIDIA's driver uses under confidential computing,
where GSP-RM owns both hardware buffers and the shadow entries are encrypted (each with a metadata record holding a valid flag and an
authentication tag); [GspRm.Features.md](GspRm.Features.md) 6.9 gives the record layout and the encryption.

## 10. Command submission

There are two levels: the host-to-GSP RPC queue (this section) and the GPU's own channels (GPFIFO, unchanged from the host-driven
case, [MemoryAndFifo.md](MemoryAndFifo.md)), whose creation goes through RM (section 10.6).

### 10.1 Shared queue memory

One DMA allocation, 4 KiB pages:

| Offset | Size | Content |
|---|---|---|
| 0x00000 | 4 KiB (rounded up to whole pages) | PTE array: the physical address (u64) of every page of this allocation, including the PTE pages |
| 0x01000 | 256 KiB | Command queue (host writes): page 0 header, 63 pages of entries |
| 0x41000 | 256 KiB | Message queue (GSP writes): page 0 header, 63 pages of entries |

The drivers use 0x40000 bytes per queue, so the allocation is 129 pages, `pageTableEntryCount` = 129, `cmdQueueOffset` = 0x1000,
`statQueueOffset` = 0x41000.

Page 0 of each queue holds the transmit header of the side that writes it, immediately followed by the receive header of that same
side:

| Offset in page 0 | Field | Value written by the owner at init |
|---|---|---|
| 0x00 | `version` | 0 |
| 0x04 | `size` | queue size in bytes (0x40000) |
| 0x08 | `msgSize` | 4096 (entry size) |
| 0x0c | `msgCount` | (size - 4096) / 4096 = 63 |
| 0x10 | `writePtr` | 0; index of the next entry to write |
| 0x14 | `flags` | 1 |
| 0x18 | `rxHdrOff` | 0x20, the offset of the receive header in this page |
| 0x1c | `entryOff` | 4096, the offset of entry 0 from the queue start |
| 0x20 | `readPtr` (receive header) | 0; the reader's position **in the other queue** |

So: the host's command write pointer is cmdq page 0 +0x10; the GSP's read pointer for the command queue is in the message queue at
+0x20; the GSP's message write pointer is msgq +0x10; the host's message read pointer is in the command queue at +0x20. Each side writes
only its own queue's page 0. The host initialises only the command queue header; GSP initialises the message queue.

### 10.2 Queue elements

An element occupies one or more consecutive 4 KiB entries. Layout of an element:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 16 | `authTagBuffer` (0; for confidential-compute modes) |
| 0x10 | 16 | `aadBuffer` (0) |
| 0x20 | 4 | `checkSum` |
| 0x24 | 4 | `seqNum` (queue sequence number) |
| 0x28 | 4 | `elemCount` (number of 4 KiB entries this element uses) |
| 0x2c | 4 | padding |
| 0x30 | 32 | RPC header |
| 0x50 | n | RPC payload |

RPC header (`rpc_message_header_v03_00`):

| Offset | Field | Value |
|---|---|---|
| 0x00 | `header_version` | 0x03000000 |
| 0x04 | `signature` | 0x43505256 ("VRPC" read as a little-endian u32) |
| 0x08 | `length` | 32 + payload length |
| 0x0c | `function` | RPC or event number ([GspRm.Functions.md](GspRm.Functions.md)) |
| 0x10 | `rpc_result` | host sets 0xffffffff; the reply carries an `NV_STATUS` (0 success) |
| 0x14 | `rpc_result_private` | host sets 0xffffffff |
| 0x18 | `sequence` | RPC sequence number; 0 for RPCs sent without a sequence |
| 0x1c | `spare` / `cpuRmGfid` | 0 |

An element is at most 16 entries (64 KiB) including the 0x30-byte element header, so one RPC carries at most 65536 - 48 bytes of RPC
header plus payload.

### 10.3 Sending

1. Build the RPC: header, then payload. If header + payload exceeds 65488 bytes, split it: the first element carries the real function
   and as much payload as fits; each following element is a separate RPC with function `CONTINUATION_RECORD` (71) whose payload is the
   next chunk. GSP reassembles them.
2. For each element: `len` = ALIGN(48 + RPC length, 4 KiB); `elemCount` = len / 4096; `seqNum` = the command queue's running counter
   (incremented per element); `checkSum` = 0 while computing, then the XOR of all u64 words of the `len` bytes, folded to 32 bits (high
   half XOR low half).
3. Wait for space: free entries = (GSP read pointer + 63 - write pointer - 1) mod 63. Nouveau retries up to a million times with short
   sleeps.
4. Copy the element into entries starting at `writePtr`, wrapping from entry 62 to entry 0 (entry n is at queue offset 4096 x (n + 1)).
5. Write barrier, set `writePtr` = (old + elemCount) mod 63, full barrier.
6. Ring the doorbell: write 0 to 0x110c00.

### 10.4 Receiving

1. Used entries = (GSP write pointer - host read pointer) mod 63. Wait until the element header is there, read its RPC header and from
   `length` the number of entries the element uses; wait until all are written.
2. Copy the element out, wrapping at the end of the queue as above.
3. Advance the host read pointer by `elemCount` (mod 63) after a barrier.
4. If the RPC's `length` exceeds what one element can carry, the following elements are `CONTINUATION_RECORD`s: append their payloads
   until the expected size is reached.
5. If `function` is the reply the caller waits for, return it. Otherwise it is an event (or a late reply): dispatch it (section 14.2)
   and keep reading.
6. A non-zero `rpc_result` in the RPC header is a transport-level failure; nouveau treats every such value as "invalid" and drops the
   message. For `GSP_RM_CONTROL` and `GSP_RM_ALLOC` replies the RM status is the `status` field inside the payload (10.5); nouveau
   maps it as 0x55 (`NV_ERR_NOT_READY`) and 0x66 (`NV_ERR_TIMEOUT_RETRY`) to "busy, try again", 0x51 (`NV_ERR_NO_MEMORY`) to
   out-of-memory, and everything else to "invalid".

Replies come in order for RPCs that expect them. The drivers use four wait policies: send and wait for the reply; send and do not wait
(the reply, if any, is drained later as an unexpected message); send and poll the queue until the reply arrives without processing
events; and "no sequence" (sequence 0), used only for the two boot RPCs.

### 10.5 The object and control RPCs

| RPC | Function | Payload |
|---|---|---|
| `GSP_RM_ALLOC` | 103 | `hClient`, `hParent`, `hObject`, `hClass`, `status`, `paramsSize`, `flags`, `reserved[4]` (32 bytes), then `paramsSize` bytes of the class's allocation parameters. The reply carries the same with `status` and the parameters as RM updated them |
| `GSP_RM_CONTROL` | 76 | `hClient`, `hObject`, `cmd`, `status`, `paramsSize`, `flags` (24 bytes), then the parameters. The reply carries the output parameters |
| `FREE` | 10 | `NVOS00_PARAMETERS`: `hRoot` (client), `hObjectParent` (0), `hObjectOld` (the object), `status` |
| `ALLOC_MEMORY` | 4 | section 9.5 |
| `UPDATE_BAR_PDE` | 70 | section 9.2 |
| `UNLOADING_GUEST_DRIVER` | 47 | `bInPMTransition` (u8), `bGc6Entering` (u8), `newLevel` (u32 at offset 4) |
| `GSP_SET_SYSTEM_INFO` | 72 | `GspSystemInfo` (7.6) |
| `SET_REGISTRY` | 73 | `PACKED_REGISTRY_TABLE` (7.6) |
| `GET_GSP_STATIC_INFO` | 65 | empty request; reply `GspStaticConfigInfo` |

A control command number encodes `(class << 16) | (category << 8) | message`: for example 0x20800a5c is class 0x2080 (subdevice),
category 0x0a (internal), message 0x5c. `status` in the inner header is the RM status of the call itself; the outer `rpc_result` reports
transport-level failure. Check both.

### 10.6 Channels through RM

1. Allocate the host's instance block (inst), USERD and RAMFC in VRAM and a GPFIFO ring in the channel's VA space, as for a host-driven
   channel.
2. Ask the copy-engine fault method-buffer size once: `NV2080_CTRL_CMD_CE_GET_FAULT_METHOD_BUFFER_SIZE` (0x20802a08); allocate a method
   buffer of that size (system memory).
3. Allocate the channel object under the device, class per chip (section 17.1), handle `0xf1f00000 | chid`, with
   `NV_CHANNEL_ALLOC_PARAMS`:

| Field | Value |
|---|---|
| `gpFifoOffset` | GPU VA of the GPFIFO ring |
| `gpFifoEntries` | ring length in bytes / 8 |
| `flags` | `NVOS04_FLAGS`: `CHANNEL_TYPE` (bits 1:0) = 0 physical, `GROUP_CHANNEL_RUNQUEUE` (bit 4) = the channel's runqueue (0 or 1), `PRIVILEGED_CHANNEL` (bit 5) = 1 for a kernel (privileged) channel, `CHANNEL_USERD_INDEX_VALUE` (bits 10:8) = chid % 8, `CHANNEL_USERD_INDEX_FIXED` (bit 11) = 0, `CHANNEL_USERD_INDEX_PAGE_VALUE` (bits 20:12) = chid / 8, `CHANNEL_USERD_INDEX_PAGE_FIXED` (bit 21) = 1; every other field 0 (`GROUP_CHANNEL_THREAD` 29:28 default, `MAP_CHANNEL` bit 30 false, all other flags false) |
| `hVASpace` | the VA-space object |
| `engineType` | `NV2080_ENGINE_TYPE_*` of the runlist's engine (GR0 1, COPY0 9 + n, NVDEC0 0x13 + n, NVENC0 0x1b + n, NVJPEG0 0x2b + n, OFA0 0x33). This is **not** the `RM_ENGINE_TYPE` number that the device-info table reports (below): translate by name (RM `NVDEC0` = 0x1d becomes 0x13, RM `NVJPEG0` 0x35 (535) / 0x36 (570) becomes 0x2b, and so on; both enumerations are in [GspRm.Constants.md](GspRm.Constants.md)) |
| `instanceMem` | {inst address, inst size, addressSpace 2, cacheAttrib 1} |
| `userdMem` | {USERD address, USERD size, 2, 1} |
| `ramfcMem` | {inst address, 0x200, 2, 1} |
| `mthdbufMem` | {method buffer address, size, addressSpace 1, cacheAttrib 0} |
| `internalFlags` | privilege (bits 1:0: 0 user, 1 admin) and error notifier type NONE (1) in bits 3:2 and 5:4 |
| everything else | 0 |

4. Bind it to its engine: `NVA06F_CTRL_CMD_BIND` (0xa06f0104) on the channel with `engineType`.
5. Enable scheduling: `NVA06F_CTRL_CMD_GPFIFO_SCHEDULE` (0xa06f0103) with `bEnable` = 1.
6. Allocate the engine objects the channel uses (3D/compute, copy, video) with the channel as parent (section 13).
7. Submit work as usual: write GPFIFO entries, update `GPPut` in USERD, then write the doorbell token to the USERMODE "notify channel
   pending" register. The token is `(runlist ID << 16) | chid`; on GB20x bit 30 is also set ([TuringAndLater.md](TuringAndLater.md)).

Runlists and engines come from `NV2080_CTRL_CMD_FIFO_GET_DEVICE_INFO_TABLE` (0x20801112). Each entry has `engineData[]` indexed by:
0 engine descriptor, 1 FIFO tag, 2 RM engine type, 3 runlist ID, 4 MMU fault ID, 5 RC mask, 6 reset ID, 7 interrupt ID, 8 MC index,
9 device type, 10 instance, 11 runlist PRI base, 12 host-driven, 13 runlist engine ID, 14 CHRAM PRI base. Build the runlists from
entries 3 (runlist ID) and 11 (runlist PRI base), then attach each engine by its RM engine type (entry 2, an `RM_ENGINE_TYPE_*` value)
translated to the NV2080 engine type and kept with its engine descriptor (entry 0), which is the key for the falcon context sizes in
10.7. Skip the SW engine (RM type 0x2c on 535.113.01) and any RM engine type the driver does not know. Channel IDs run to 2048; with
570.144, chid 0 is reserved by RM and the host must not use it. On GB20x, read `NV_CE_GRCE_MASK` (BAR0 0x1040d8, bits 9:0, a set bit
n means copy engine n is a graphics copy engine; reset value 0x00f) and skip a graphics copy engine whose runlist carries no GR engine.

Freeing a channel: free the engine objects, then free the channel object (`FREE`).

### 10.7 Context-switched engines other than GR

Before allocating an engine object on a falcon-based engine (NVDEC, NVENC, NVJPG, OFA) the host gives RM the engine's context
buffer for that channel:

1. Once at start-up, ask `NV2080_CTRL_CMD_INTERNAL_GET_CONSTRUCTED_FALCON_INFO` (0x20800a42, 535.113.01) or
   `NV2080_CTRL_CMD_GPU_GET_CONSTRUCTED_FALCON_INFO` (0x208001b0, 570.144) on the internal subdevice. It returns
   `numConstructedFalcons` entries of {`engDesc`, `ctxAttr`, `ctxBufferSize`, `addrSpaceList`, `registerBase`}. Match each entry's
   `engDesc` against the engine descriptor (device-info `engineData[0]`, 10.6) of the engines found in the device-info table, and
   keep its `ctxBufferSize` as that engine's context size. An engine without a size cannot be used.
2. Per channel: allocate a zeroed buffer of that size in VRAM, map it into the channel's VA space with 4 KiB pages.
3. Send `NV2080_CTRL_CMD_GPU_PROMOTE_CTX` (0x2080012b) on the subdevice of the client that owns the channel, using the single-buffer
   form of the parameters: `engineType` = the engine's NV2080 engine type, `hClient` = `hChanClient` = that client, `hObject` = the
   channel, `ChID` = the channel ID, `virtAddress` = the buffer's VA, `size` = the buffer size, `entryCount` = 0 (no entry list).
4. Then allocate the engine object (section 13) on the channel.

The GR engine uses the entry-list form of the same control instead (11.1). Keep the GR context buffers mapped until the channel
object itself has been freed: RM still uses them while it tears the channel down.

## 11. Rendering and compute state

The graphics engine's methods, golden context contents and shader ISA are as without GSP-RM ([TuringAndLater.md](TuringAndLater.md),
[ShaderIsa.md](ShaderIsa.md)). What RM requires is that the host provides the context buffers.

### 11.1 GR context buffers

1. Query `NV2080_CTRL_CMD_INTERNAL_STATIC_KGR_GET_CONTEXT_BUFFERS_INFO` (0x20800a32) on the internal subdevice. The reply is an array
   per GR engine (`engineContextBuffersInfo[]`, use element 0) of {`size` u32, `alignment` u32}, indexed by
   `NV0080_CTRL_FIFO_GET_ENGINE_CONTEXT_PROPERTIES_ENGINE_ID_*`. Keep the entries of the table below and ignore the others.
2. Work out each buffer's size, page size and VA alignment: MAIN is rounded up to 4 KiB and grows by 64 pages (256 KiB) for the
   per-subcontext headers; the page size is 2 MiB if the size is at least 2 MiB, 64 KiB if at least 64 KiB, else 4 KiB; the VA
   alignment is the page size, except ATTRIBUTE_CB, which is aligned to its size rounded up to a power of two. PRIV_ACCESS_MAP is
   listed twice: a second entry with the same size and properties uses the promote ID UNRESTRICTED_PRIV_ACCESS_MAP (11).

| Buffer | Properties engine ID (index in step 1) | Promote buffer ID | Global | Initialise | Read-only |
|---|---|---|---|---|---|
| MAIN (graphics context) | 0x00 `GRAPHICS` | 0 | no | yes | no |
| PATCH | 0x10 | 2 | no | yes | no |
| BUNDLE_CB | 0x11 | 3 | yes | no | no |
| PAGEPOOL | 0x0d | 4 | yes | no | no |
| ATTRIBUTE_CB | 0x13 | 5 | yes | no | no |
| RTV_CB_GLOBAL | 0x14 | 6 | yes | no | no |
| FECS_EVENT | 0x17 | 9 | yes | yes | no |
| PRIV_ACCESS_MAP | 0x18 | 10, and again as 11 | yes | yes | yes |

3. Promote the buffers to RM with `NV2080_CTRL_CMD_GPU_PROMOTE_CTX` (0x2080012b), sent on the subdevice of the client that owns the
   channel's VA space: `engineType` = 1 (GR0), `hChanClient` = that client, `hObject` = the channel, then one entry per buffer
   {`bufferId`, `gpuPhysAddr`, `gpuVirtAddr`, `size`, `physAttr`, `bInitialize`, `bNonmapped`}, `entryCount` = number of entries.
   - The first time (the golden channel below) every buffer, global ones included, is allocated in VRAM with the computed size and
     page size; the global ones are kept and shared with every later channel. Buffers marked "initialise" must keep their contents
     across suspend; the others may be lost.
   - For each later channel, allocate only the non-global buffers (MAIN, PATCH); reuse the kept global ones, and leave the
     UNRESTRICTED_PRIV_ACCESS_MAP entry out.
   - `bInitialize` = 1 for a buffer marked "initialise" that was allocated for this promote; then `gpuPhysAddr` = its VRAM address,
     `size` = its size and `physAttr` = 4. Otherwise these three are 0.
   - A PRIV_ACCESS_MAP that was allocated for this promote is passed with `bNonmapped` = 1 and no VA. Every other entry is mapped into
     the channel's VA space as a privileged mapping (read-only for the read-only buffers) at the computed alignment, and
     `gpuVirtAddr` = that VA.
4. Allocate the 3D class (and compute) object on the channel. RM builds the golden context the first time.

At boot, before any user channel exists, create one throw-away golden channel so that RM generates the golden context early:
allocate 0x12000 bytes of instance memory, an RM-shared VA space (9.1, not externally owned), and a privileged GR channel (handle
0xf1f00000, chid = the first non-reserved channel ID: 0 with 535.113.01, 1 with 570.144) with instance block at +0, USERD at
+0x1000, method buffer at +0x2000, a 4 KiB GPFIFO at VA 0; promote all buffers (step 3, first time), allocate the 3D object
(handle 0x97000000), free it and the channel. RM caches the golden context; the global buffers stay allocated.

**TU10x with 570.144 (chip IDs 0x162, 0x164, 0x166): the scrubber channel.** At every GR init (boot and resume) RM needs a second
channel it can use to scrub GR state (NVIDIA bug 4208224):

1. Take a free channel ID (not the reserved one) and keep it across suspend.
2. Allocate 0x2000 + method-buffer-size bytes of instance memory and an RM-shared VA space with handle 0xdada0042.
3. Allocate a non-privileged GR0 channel with handle 0xdada0045 (instance at +0, USERD at +0x1000, method buffer at +0x2000, 4 KiB
   GPFIFO at VA 0), promote its context buffers (step 3, per-channel case) and allocate the 3D object with handle 0xdada0046.
4. Send `NV2080_CTRL_CMD_INTERNAL_KGR_INIT_BUG4208224_WAR` (0x20800a46) with `bTeardown` = 0 on that VA space's subdevice.

At GR fini (unload and suspend), send the same control with `bTeardown` = 1, then free the 3D object, the channel and the buffers.

### 11.2 GR information

`grCapsBits` in the static info, and with 570.144 `NV2080_CTRL_CMD_GR_GET_ZCULL_INFO` (0x20801206) for the ZCULL parameters. The number
of GPCs and TPCs per GPC (`NV2080_CTRL_CMD_GPU_GET_FERMI_GPC_INFO`, `..._TPC_INFO`) feeds the user-space "units" query: (TPCs << 8) | GPCs.

## 12. Display

On chips with a display engine, RM owns display setup: OR (output resource) assignment, link training, HDMI and DP configuration, the
display interrupt. The host keeps the channel push buffers and writes methods and PUT pointers itself; the method sets are those of
[DisplayEvo.md](DisplayEvo.md).

### 12.1 Display classes

| Chips | Root | Caps | Core | Window | Window immediate | Cursor |
|---|---|---|---|---|---|---|
| TU10x, TU11x | 0xc570 `TU102_DISP` | 0xc373 `GV100_DISP_CAPS` | 0xc57d | 0xc57e | 0xc57b | 0xc57a |
| GA10x | 0xc670 `GA102_DISP` | 0xc373 | 0xc67d | 0xc67e | 0xc67b | 0xc67a |
| AD10x | 0xc770 `AD102_DISP` | 0xc373 | 0xc77d | 0xc67e | 0xc67b | 0xc67a |
| GB20x | 0xca70 `GB202_DISP` | 0xca73 `GB202_DISP_CAPS` | 0xca7d | 0xca7e | 0xca7b | 0xca7a |

### 12.2 Bring-up

1. Allocate 64 KiB of VRAM for display instance memory and tell RM: `NV2080_CTRL_CMD_INTERNAL_DISPLAY_WRITE_INST_MEM` (0x20800a49) with
   the address, size, aperture FBMEM and write-combined cache attribute.
2. Allocate `NV04_DISPLAY_COMMON` (0x73) under the device, handle 0x00730000.
3. `NV2080_CTRL_CMD_INTERNAL_DISPLAY_GET_STATIC_INFO` (0x20800a01): `feHwSysCap`, `windowPresentMask` (which windows exist), and flags.
4. Backlight: `NV2080_CTRL_CMD_INTERNAL_INIT_BRIGHTC_STATE_LOAD` (0x20800ac6) with the ACPI NBCI/NVHG `_DSM` subfunction 0x14 backlight
   table if the platform has one; status 0x56 (`NV_ERR_NOT_SUPPORTED`) means no RM-managed backlight.
5. `NV0073_CTRL_CMD_DP_SET_MANUAL_DISPLAYPORT` (0x731365): the host drives DP link policy (MST topology, link rates) itself.
6. Heads: `NV0073_CTRL_CMD_SYSTEM_GET_NUM_HEADS` (0x730102), then `NV0073_CTRL_CMD_SPECIFIC_GET_ALL_HEAD_MASK` (0x730287).
7. SORs: four (mask 0xf).
8. Displays: `NV0073_CTRL_CMD_SYSTEM_GET_SUPPORTED` gives the display-ID mask (0x730120 on 535.113.01, 0x730107 on 570.144). For each
   display ID: `NV0073_CTRL_CMD_SPECIFIC_OR_GET_INFO` (0x73028b: OR type, index, protocol, location),
   `NV0073_CTRL_CMD_SPECIFIC_GET_CONNECTOR_DATA` (0x730250: connector type and location), and for DP `NV0073_CTRL_CMD_DP_GET_CAPS`
   (0x731369: max link rate, DP versions, DSC caps).
9. Events: allocate `NV01_EVENT_KERNEL_CALLBACK_EX` objects on the subdevice for `NV2080_NOTIFIERS_HOTPLUG` (1) and
   `NV2080_NOTIFIERS_DP_IRQ` (7), and enable them (section 14.3).
10. Allocate the root display object (class per chip, handle `class << 16`) at init time.
11. Hook the display interrupt: its leaf vector comes from the interrupt table (DISP; on GB20x the low-latency vector is DISP instance 1).

### 12.3 Channels

For each core, window, window-immediate or cursor channel:

1. Tell RM where the channel's push buffer is with `NV2080_CTRL_CMD_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER` (0x20800a58) on the internal
   subdevice. This is sent for every channel type, the cursor included:
   - push buffer in noncoherent system memory: `addressSpace` = 1 (`ADDR_SYSMEM`), `cacheSnoop` = 0; coherent (snooped) system
     memory: `addressSpace` = 1, `cacheSnoop` = 1; VRAM: `addressSpace` = 2 (`ADDR_FBMEM`);
   - `physicalAddr` = its address, `limit` = size - 1 (both left 0 for the cursor, which has no push buffer);
   - `hclass` = the channel class, `channelInstance` = head or window index, `valid` = 1, or 0 for the cursor class (low byte 0x7a);
   - 570.144 adds `pbTargetAperture` (`PBTARGETAPERTURE`: 1 `PHYS_NVM` for VRAM, 2 `PHYS_PCI` for noncoherent and 3
     `PHYS_PCI_COHERENT` for coherent system memory) and `subDeviceId` = 1 (one-hot subdevice mask).
2. Allocate the channel object under the root display object, handle `(class << 16) | instance`:
   - core, window and window-immediate channels with `NV50VAIO_CHANNELDMA_ALLOCATION_PARAMETERS`: `channelInstance` (head or window
     index), `offset` = the initial PUT (0 at first allocation, the PUT read back at the last teardown on resume); 570.144 adds
     `subDeviceId` = 1;
   - the cursor with `NV50VAIO_CHANNELPIO_ALLOCATION_PARAMETERS`: `channelInstance` = head, everything else 0.
3. The channel's user area (where the host writes PUT and reads GET) is at BAR0 0x680000 (core, 64 KiB), 0x690000 + 0x1000 x window
   (windows), 0x6b0000 + 0x1000 x window (window immediate), 0x6d8000 + 0x1000 x head (cursor). Before freeing a core, window or
   window-immediate channel (teardown or suspend), read its PUT from the first word of its user area (0x680000 for the core,
   0x690000 + 0x1000 x (user channel ID - 1) for the others, where the user channel ID is 1 + window for windows and 33 + window for
   window-immediate channels) and pass it as `offset` when the channel is allocated again. Then free the channel object.
4. RAMHT entries for display objects (the core and window channels bind ctxdma and other objects) are written by the host into the
   display RAMHT, keyed by the user channel ID. Each entry is two u32: the object handle, then the context word. The context word's
   fields **[RM 570]** (`src/common/inc/swref/published/disp/v03_00/dev_disp.h` `NV_UDISP_HASH_TBL_*`, `disp_inst_mem_0300.c`):

   | Bits | Field | Value |
   |---|---|---|
   | 13:0 | `CLIENT_ID` | low 14 bits of the RM client handle that owns the object (nouveau: its display client's handle & 0x3fff) |
   | 24:14 | `INSTANCE` | where the 32-byte ctxdma object is in display instance memory; 0 = invalid entry. Unit (unverified): nouveau writes byte offset / 32; see below |
   | 31:25 | `CHN` | display channel number: 0 core, 1 + w window w, 33 + w window-immediate w, 73 + h cursor h |

   Nouveau writes `(user channel ID << 25) | (client handle & 0x3fff) | (object byte offset << 9)`, which is the same encoding (it
   also uses it without GSP-RM on GV100 and later, [DisplayEvo.md](DisplayEvo.md) 6.5). A removed entry is handle 0 and context 0.
   The table is 0x2000 bytes (1024 entries) at the start of display instance memory; object memory follows from 0x2000 to 0xffff.
   NVIDIA's hash (the entry index to try first) is the XOR of: handle bits 9:0, handle bits 19:10, handle bits 29:20,
   `(client bits 7:0 << 2) | handle bits 31:30`, `(channel bits 3:0 << 6) | client bits 13:8`, and channel bits 6:4, all 10-bit values.
   Nouveau's hash is the same fold of the handle XOR `channel << 6`, which equals NVIDIA's only when the client bits are 0 and the
   channel is below 16; both probe linearly from the hash slot on a collision. Use NVIDIA's hash (see the hardware test list in 19).

   The unit of `INSTANCE` differs between the sources. Nouveau (`r535/disp.c`, `gv100.c` through `nvkm_ramht_insert` with a shift of
   9) stores byte offset / 32. NVIDIA's driver **[RM 570, RM 535]** (`disp_inst_mem.c`, `disp_inst_mem_0300.c`) allocates ctxdma
   objects from a heap counted in 16-byte blocks (two blocks per object, two-block aligned, the heap starting at 0x2000 / 16), writes
   the object at block x 16, and stores the block number itself in `INSTANCE`, i.e. byte offset / 16; yet its own validity check of
   that value multiplies it by 32. Only 32-byte units let the 11-bit field reach all of the 64 KiB instance memory, and nouveau's
   encoding is the one exercised on GV100 and later without GSP-RM as well, so the mainline driver follows byte offset / 32 and so
   should a new driver; the disagreement is listed in the hardware test of 19.

### 12.4 Output control

| Task | Control | Notes |
|---|---|---|
| Assign a SOR to a display | `NV0073_CTRL_CMD_DFP_ASSIGN_SOR` (0x731152) | `sorExcludeMask`, audio flag; the reply `sorAssignListWithTag` gives the SOR per display |
| Which displays are active | `NV0073_CTRL_CMD_SYSTEM_GET_ACTIVE` (0x730126 / 0x73010c) | |
| Connect state | `NV0073_CTRL_CMD_SYSTEM_GET_CONNECT_STATE` (0x730122 / 0x730108) | |
| DFP info | `NV0073_CTRL_CMD_DFP_GET_INFO` (0x731140) | |
| DP AUX transfers | `NV0073_CTRL_CMD_DP_AUXCH_CTRL` (0x731341) | retry up to 3 times on deferral |
| Link training | `NV0073_CTRL_CMD_DP_CTRL` (0x731343) | command and data words (lane count, link rate, enhanced framing, LTTPR); `retryTimeMs`; retry 3 times; train from the LTTPR count down to 0 |
| Lane drive levels | `NV0073_CTRL_CMD_DP_SET_LANE_DATA` (0x731346) | |
| Indexed link rates (eDP 1.4) | `NV0073_CTRL_CMD_DP_CONFIG_INDEXED_LINK_RATES` (0x731377) | each entry = rate in 10 kHz units x 10 / 200 |
| Stream configuration | `NV0073_CTRL_CMD_DP_CONFIG_STREAM` (0x731362) | SST (TU size 64) or MST (slots, PBN) |
| MST display IDs | `NV0073_CTRL_CMD_DP_TOPOLOGY_ALLOCATE_DISPLAYID` (0x73135b), `..._FREE_DISPLAYID` (0x73135c) | |
| Audio | `NV0073_CTRL_CMD_DFP_SET_ELD_AUDIO_CAPS` (0x731144), `NV0073_CTRL_CMD_DFP_SET_AUDIO_ENABLE` (0x731150), `NV0073_CTRL_CMD_DP_SET_AUDIO_MUTESTREAM` (0x731359), `NV0073_CTRL_CMD_SPECIFIC_SET_HDMI_AUDIO_MUTESTREAM` (0x730275) | |
| HDMI | `NV0073_CTRL_CMD_SPECIFIC_SET_HDMI_ENABLE` (0x730273), `..._SET_HDMI_SINK_CAPS` (0x730293), `..._SET_OD_PACKET` (0x730288) | the OD packet is 10 bytes; byte 3 = 0x10 to enable, 0x01 to disable the packet |
| EDID | `NV0073_CTRL_CMD_SPECIFIC_GET_EDID_V2` (0x730245) | |
| Backlight | `NV0073_CTRL_CMD_SPECIFIC_GET_BACKLIGHT_BRIGHTNESS` (0x730291), `..._SET_BACKLIGHT_BRIGHTNESS` (0x730292) | 570.144 adds `brightnessType` (PERCENT100) |

DP link rates in `DP_GET_CAPS` and in the link-training command use the DPCD encoding: 1.62 Gbps = 0x06, 2.70 = 0x0a, 5.40 = 0x14,
8.10 = 0x1e. The field layouts of every control are in the structure companions; the bit fields (`NV0073_CTRL_DP_CMD_*`,
`NV0073_CTRL_DP_DATA_*`, capability bits) are in [GspRm.Constants.md](GspRm.Constants.md).

## 13. Video and other engines

Engine objects are allocated with `GSP_RM_ALLOC` under the channel. Allocation parameters:

| Engine | Classes | Parameters |
|---|---|---|
| Copy (CE) | 0xc5b5 Turing, 0xc6b5 GA100, 0xc7b5 GA10x/AD10x, 0xc8b5 GH100, 0xc9b5 GB10x, 0xcab5 GB20x | `NVC0B5_ALLOCATION_PARAMETERS`: `version` = 1, `engineType` = COPY0 + instance |
| NVDEC | 0xc4b0 TU, 0xc6b0 GA100, 0xc7b0 GA10x, 0xc9b0 AD10x, 0xb8b0 GH100, 0xcdb0 GB10x, 0xcfb0 GB20x | `NV_BSP_ALLOCATION_PARAMETERS`: `size`, `prohibitMultipleInstances`, `engineInstance` |
| NVENC | 0xc4b7 TU, 0xc7b7 GA10x, 0xc9b7 AD10x, 0xcfb7 GB20x | `NV_MSENC_ALLOCATION_PARAMETERS`: `size`, `prohibitMultipleInstances`, `engineInstance` |
| NVJPG | 0xb8d1 GH100, 0xcdd1 GB10x, 0xcfd1 GB20x | `NV_NVJPG_ALLOCATION_PARAMETERS`: `size`, `prohibitMultipleInstances`, `engineInstance` |
| OFA | 0xc7fa GA10x, 0xc9fa AD10x, 0xb8fa GH100, 0xcdfa GB10x, 0xcffa GB20x | `NV_OFA_ALLOCATION_PARAMETERS`: `size`, `prohibitMultipleInstances`; 570.144 adds `engineInstance` |
| 3D | 0xc597 TU, 0xc697 GA100, 0xc797 GA10x, 0xc997 AD10x, 0xcb97 GH100, 0xcd97 GB10x, 0xce97 GB20x | none |
| Compute | 0xc5c0, 0xc6c0, 0xc7c0, 0xc9c0, 0xcbc0, 0xcdc0, 0xcec0 (same order) | none |

`size` is the size of the parameter structure. The falcon engines need their context buffer promoted first (10.7).

## 14. Interrupts

### 14.1 The GSP vector

The GSP's interrupt is one leaf in the GPU interrupt tree (vector from the RM interrupt table, `MC_ENGINE_IDX_GSP`). Handler:

1. `stat` = `IRQSTAT` (falcon +0x008) & `RISCV_IRQMASK` & `RISCV_IRQDEST`. If 0, not ours.
2. If bit 6 (SWGEN0) is set: write 0x40 to `IRQSCLR`, then drain the message queue (in a thread; it may sleep).
3. Any other bit is a GSP fault: report it, write the bits to `IRQMCLR` (+0x014) and `IRQSCLR` (+0x004).
4. On GA100 and later write `INTR_RETRIGGER(0)` = 1 once all host causes are clear, so a cause raised meanwhile is delivered again.

### 14.2 Events (GSP to host)

Events arrive in the message queue with function numbers 0x1000 and up ([GspRm.Functions.md](GspRm.Functions.md)). The ones the Linux
drivers handle:

| Event | Number | Payload and action |
|---|---|---|
| `GSP_INIT_DONE` | 0x1001 | boot finished |
| `GSP_RUN_CPU_SEQUENCER` | 0x1002 | section 8.10 |
| `POST_EVENT` | 0x1003 | `hClient`, `hEvent`, `notifyIndex`, `data`, `info16`, `status`, `eventDataSize`, `bNotifyList`, then event data. Route by client (`hClient & 0xffff` is the host's client index) and `hEvent` to the event object (14.3) |
| `RC_TRIGGERED` | 0x1004 | a channel fault and recovery: engine type, chid, exception type, scope, partition; 570.144 adds GFID, exception level, MMU fault address and type, and a journal. The host must recover or kill the channel |
| `MMU_FAULT_QUEUED` | 0x1005 | no payload structure is defined and NVIDIA's handler reads none **[RM 570]**: GSP-RM copied fault packets into a registered shadow fault buffer; drain it (9.6). Ignore it if none is registered |
| `OS_ERROR_LOG` | 0x1006 | `exceptType` (the Xid number), `runlistId`, `chid`, `errString[256]`: log it |
| `UCODE_LIBOS_PRINT` | 0x100c | a print from another engine's libos (class 0xf3d722 is the PMU); log it |
| `PERF_BRIDGELESS_INFO_UPDATE` | 0x100f | ignore |
| `GSP_SEND_USER_SHARED_DATA` (535 only) | 0x101b | ignore |
| `GSP_POST_NOCAT_RECORD`, `GSP_LOCKDOWN_NOTICE` (570) | 0x1020, 0x101c | ignore |

Unknown events can be discarded after logging.

### 14.3 Event objects

To receive an RM notification (hotplug, DP IRQ, others):

1. Allocate class `NV01_EVENT_KERNEL_CALLBACK_EX` (0x7e) under the object that raises it (the subdevice for `NV2080_NOTIFIERS_*`), with
   `NV0005_ALLOC_PARAMETERS`: `hParentClient` = client, `hSrcResource` = 0, `hClass` = 0x7e, `notifyIndex` = 0x04000000 | index (the
   "with data" flag), `data` = a host cookie.
2. Enable it: `NV2080_CTRL_CMD_EVENT_SET_NOTIFICATION` (0x20800301) with `event` = index and `action` = 2 (repeat).
3. The event then arrives as `POST_EVENT` with the event object's handle. Hotplug data: plug and unplug display-ID masks. DP IRQ data:
   the display ID.

## 15. Power, clocks, thermal, reset

Clocks, voltages, thermal limits and power gating are RM's business on GSP chips; the host does not program them. This section covers
teardown, suspend and resume.

### 15.1 Unload (driver removal, GPU reset)

1. Free all RM objects the host created (in reverse order).
2. Send `UNLOADING_GUEST_DRIVER` (47) with `bInPMTransition` = 0, `newLevel` = 0, and wait for the reply.
3. Poll GSP `MAILBOX0` until it reads 0x80000000 (bit 31, libos "processor suspended") (2 s nouveau, 5 s nova).
4. Turing to Ada: reset the GSP falcon, run FWSEC-SB (8.2), then, if WPR2 is set, run booter_unload on SEC2 with mailboxes 0xff/0xff;
   SEC2 mailbox0 must be 0 and `NV_PFB_PRI_MMU_WPR2_ADDR_HI` must read 0 afterwards. Run booter_unload even if FWSEC-SB failed.
5. Hopper and Blackwell: wait (5 s) for the GSP RISC-V core to halt (`RISCV_CPUCTL` bit 4, read only once `HWCFG2` is readable); FSP and
   the FMC do the rest.

If a driver loads while WPR2 is still set (a previous driver crashed), it cannot boot GSP: it needs a GPU reset first.

### 15.2 Suspend

Common to both versions, in this order:

1. Allocate the suspend/resume (S/R) buffer: page-granular system memory with its own radix-3 table (8.4). Size: with 535.113.01,
   `gspFwWprEnd - gspFwWprStart` from the WPR metadata; with 570.144, (`frtsOffset` + `frtsSize`) - (`nonWprHeapOffset` +
   `nonWprHeapSize`), with the values in the host's WPR metadata (8.5).
2. Fill `GspFwSRMeta` (256 bytes, its own DMA page): `magic` = 0x8a3bb9e6c6c39d93, `revision` = 2,
   `sysmemAddrOfSuspendResumeData` = the level-0 address of the S/R buffer's radix-3 table, `sizeOfSuspendResumeData` = its size;
   everything else 0 (535.113.01 has hash fields there, 570.144 has `internal[32]`, `flags` and `subrevision`). **[RM 570]** NVIDIA's
   driver allocates this page uncached, 256-byte aligned, and in 570.144 copies the WPR metadata's `flags` byte (8.5.2) into
   `flags`; with the Linux drivers' WPR `flags` of 0 the two agree.
3. Hand RM a system-memory buffer for the VRAM it must preserve (the FBSR step, which differs per version, below).
4. Wait 200 ms (nouveau). The reason is empirical: nouveau found that without the delay Turing resets every channel after resume and
   runtime suspend becomes unreliable on the other architectures, and marks it as a workaround to replace. **[RM 570]** NVIDIA's driver
   has no such delay (`gpu_suspend.c` `gpuPowerManagementEnter`, `kernel_gsp.c`): before the unload message it unloads the state of
   every engine with the "preserve" and "PM transition" flags, which idles and saves the channels through RM, and then sends the
   unload message at once (its only delay, 250 ms, is after the unload and only for an SR-IOV reset under one hypervisor). So the
   delay most likely stands in for idling the channels; whether it can be dropped once the host idles them is in the hardware test
   list (19).
5. Send `UNLOADING_GUEST_DRIVER` with `bInPMTransition` = 1, `bGc6Entering` = 0, `newLevel` = 3, wait for its reply, then poll GSP
   `MAILBOX0` for 0x80000000 (2 s).
6. Turing to Ada: reset the GSP falcon, run FWSEC-SB, then run booter_unload with the S/R metadata address in SEC2 mailbox0 (low) and
   mailbox1 (high) instead of 0xff/0xff. Hopper and Blackwell: wait for the RISC-V core to halt (15.1 step 5).

Booter_unload arguments by mode **[RM 570]** (`kgspExecuteBooterUnloadIfNeeded_TU102`, `kgspTeardown_TU102`):

| Mode | SEC2 `MAILBOX0` / `MAILBOX1` | FWSEC-SB before it | WPR2 afterwards |
|---|---|---|---|
| driver unload | 0xff / 0xff | yes | must be down |
| suspend (S3, hibernate) | S/R metadata address, low / high | yes | must be down |
| GC6 entry | 0xdeaddead / 0xdeaddead | no | must still be up |

NVIDIA's driver skips booter_unload entirely when WPR2 is already down (`NV_PFB_PRI_MMU_WPR2_ADDR_HI` reads 0), for example after a
failed boot.

FBSR with 535.113.01 (the host lists the regions):

1. Collect the VRAM regions to preserve: every host instance-memory object marked "preserve", every boot object (the host's BAR2
   page tables and other objects created before BAR2 was up), and the GSP non-WPR heap (8.5.2).
2. Allocate a system-memory buffer of (sum of the region sizes + RM-reserved size (9.4) + VGA workspace size) bytes.
3. Create a temporary client and device. Describe the buffer to RM with `ALLOC_MEMORY` (9.5) as an `NV01_MEMORY_LIST_SYSTEM` list
   (noncontiguous, PCI, no map) with handle 0xcaf00003, and poll for the reply. Send `NV2080_CTRL_CMD_INTERNAL_FBSR_INIT` (0x20800ac2)
   on the internal subdevice: `fbsrType` = DMA, `numRegions`, `hClient` = the temporary client, `hSysMem` = 0xcaf00003,
   `gspFbAllocsSysOffset` = the sum of the region sizes (RM puts its own data after the host's regions). Then free the list object.
4. For each region, with handles 0xcaf00004, 0xcaf00005, ...: describe it with `ALLOC_MEMORY` as an `NV01_MEMORY_LIST_FBMEM` list
   (contiguous, VIDMEM, no map, format 6), send `NV2080_CTRL_CMD_INTERNAL_FBSR_SEND_REGION_INFO` (0x20800ac3): `fbsrType` = DMA,
   `hClient`, `hVidMem` = the list handle, `vidOffset` = 0, `sysOffset` = running offset in the buffer (starting at 0), `size`; then
   free the list object and advance the offset.
5. Free the temporary client. RM copies the regions out during the unload and back during resume.

FBSR with 570.144 (RM saves VRAM itself; the host saves its own objects):

1. Stop scheduling: `NV2080_CTRL_CMD_INTERNAL_FIFO_TOGGLE_ACTIVE_CHANNEL_SCHEDULING` (0x20800ac3 in this version) with
   `bDisableActiveChannels` = 1.
2. On Ampere and Ada (chip IDs 0x170..0x17f and 0x190..0x19f) when the memory-system static config (7.5) reported
   `bUseRawModeComptaglineAllocation`, turn raw compression mode off: `NV2080_CTRL_CMD_INTERNAL_MEMSYS_PROGRAM_RAW_COMPRESSION_MODE`
   (0x20800a6f) with `bRawMode` = 0, so that the restore does not corrupt compressed surfaces (NVIDIA bug 3172217).
3. Get the compression backing-store size: `NV0080_CTRL_CMD_FB_GET_COMPBIT_STORE_INFO` (0x801306) on the internal device, field
   `Size`.
4. Copy every preserved host instance-memory object and every boot object to system memory itself, then stop using BAR2.
5. Allocate a system-memory buffer of (non-WPR heap size + RM-reserved size + VGA workspace size + compbit store size) bytes. Describe
   it with `ALLOC_MEMORY` as a system-memory list, handle 0xcaf00003, under RM's internal client and device, and send
   `NV2080_CTRL_CMD_INTERNAL_FBSR_INIT` (0x20800ac2) on the internal subdevice: `hClient` = the internal client, `hSysMem` =
   0xcaf00003, `bEnteringGcoffState` = 1, `sysmemAddrOfSuspendResumeData` = the DMA address of `GspFwSRMeta` (step 2 above). Free the
   list object.

Readiness for GC6/GCOFF (deep power states with VRAM in self refresh or off) is asked with `NV2080_CTRL_CMD_INTERNAL_GCX_ENTRY_PREREQUISITE`
(0x2080a7d7), which reports whether the GC6 and GCOFF prerequisites are met.

### 15.3 Resume

1. Keep the shared queue memory, the RM argument page and the log buffers from before, and do not reinitialise the queues or reset
   their read and write pointers: GSP-RM restores its queue state itself on resume and GC6 exit, and the host links and initialises
   the status queue only on a cold boot **[RM 570]** (`kgspBootstrap_TU102`, `kgspBootstrap_GH100`). Nouveau does the same. Rewrite the
   RM argument page (`GSP_ARGUMENTS_CACHED`) with the same queue fields and `srInitArguments` for resume: `oldLevel` = 3,
   `bInPMTransition` = 1, `flags` = 0 with 535.113.01 and bits 0 and 2 with 570.144 (8.6). NVIDIA's driver also reprograms the
   system-memory flush buffer address and waits for the GFW boot to complete (register 0x118234 bits 7:0 = 0xff, section 5) before this step.
2. Turing to Ada: run booter_load on SEC2 with the S/R metadata address in SEC2 mailbox0 (low) and mailbox1 (high) in place of the WPR
   metadata address (for GC6 exit NVIDIA's driver passes 0). FWSEC-FRTS is not run again: the booter restores the FRTS region on
   resume and GC6 exit **[RM 570]** (`kgspBootstrap_TU102`). The libos argument page: NVIDIA's driver keeps it allocated from first
   boot to driver unload, and the sequencer's CORE_RESUME (8.10) writes its real address into the GSP mailboxes **[RM 570]**
   (`kgspExecuteSequencerCommand_TU102`, `kgspFreeBootArgs`). Nouveau frees it after boot (7.5), so it writes 0 there, and resumes
   successfully on the hardware its developers tested; keep the page and write its address, as NVIDIA's driver does. Hopper and
   Blackwell: reuse the
   `GSP_FMC_BOOT_PARAMS` page with `bootGspRmParams.gspRmDescOffset`/`gspRmDescSize` = the S/R metadata address and size, and send
   the COT message again with `frtsVidmemOffset` = `frtsVidmemSize` = 0 (the message has no resume flag; the zero FRTS fields and the
   S/R descriptor are the only differences from a cold boot), then wait for the lockdown release (7.3). **[RM 570]**
   (`kgspSetupGspFmcArgs_GH100`, `kgspBootstrap_GH100`) NVIDIA's driver does exactly this, with `gspRmDescSize` = 256 and, because
   its S/R metadata is uncached, `bootGspRmParams.target` = 2 (8.7.2).
   Blackwell GB20x, before the first BAR0 access after power returns **[RM 570]** (`gpu_suspend.c` `_gpuPollCFGAndCheckD3Hot`,
   `kernel_bif_gb202.c`, `dev_xtl_ep_pcfg_gpu.h`): poll PCI configuration space until the device answers on the bus (vendor ID
   readable), then poll the configuration register `NV_EP_PCFG_GPU_VSEC_DEBUG_SEC_2` (config offset 0x2b8) until bit 24
   (`BAR_FIREWALL_ENGAGE`) reads 0, every 100 us for at least 500 ms: FSP lifts the BAR firewall around the end of its reset
   handling (about 800 ms after reset), and register reads before that fail. NVIDIA's driver polls this only on the resume path
   (S3, GC6 and GCOFF exit); at first probe the firmware has long finished.
3. Write `appVersion` to GSP `OS`, check the RISC-V core is active, then service the message queue until `GSP_INIT_DONE`. On Turing to
   Ada the sequencer event comes first and includes CORE_RESUME (8.10). RM restores VRAM from the FBSR buffer.
4. 570.144: copy the host's boot objects (BAR2 page tables) back through the BAR0 window (PRAMIN), re-enable BAR2 and flush the BAR2
   VMM, copy the remaining preserved objects back through BAR2 (this includes the BAR1 page tables) and flush the BAR1 VMM, turn raw
   compression mode back on if it was turned off, and re-enable scheduling (`TOGGLE_ACTIVE_CHANNEL_SCHEDULING` with 0).
5. Free the FBSR buffer, the S/R metadata and the S/R buffer with its radix-3 table. Do not repeat the post-init steps of 7.5.

### 15.4 Channel errors

A channel error ends in `RC_TRIGGERED` and, for logging, `OS_ERROR_LOG`. The host marks the channel dead and frees it; RM has already
removed it from the runlist.

## 16. Quirks and workarounds

| Condition | Quirk |
|---|---|
| GA100 | FRTS region exists but is empty (size 0): skip FWSEC-FRTS. Clamp the VBIOS address to the MMU lock range (8.5.2) |
| GA102 and later | After resetting the GSP falcon for RISC-V, set `RISCV_BCR_CTRL` (falcon2 +0x668) to 0x111 |
| Turing | FWSEC needs the generic bootloader (`acr/bl.bin`, `gen_bootloader-570.144.bin` or `gen_bootloader.tlv`; same payload) |
| AD10x | VRAM below the top 256 MiB is not scrubbed at boot; run the scrubber ucode when the GSP reservation is larger (8.5.4). TU10x, TU11x, GA10x: keep the reservation inside the top 256 MiB |
| GB20x | After resume, poll the BAR firewall in PCI config space before any BAR0 access (15.3) |
| Suspend (nouveau) | A 200 ms delay before the unload message, empirical; NVIDIA's driver unloads engine state instead (15.2) |
| Turing, TU10x with 570.144 (0x162, 0x164, 0x166) | RM needs a scrubber channel: `NV2080_CTRL_CMD_INTERNAL_KGR_INIT_BUG4208224_WAR` (0x20800a46) with `bTeardown` = 0 at init and 1 at teardown, using an RM-shared VA space (handle 0xdada0042), a GR channel (0xdada0045) and a 3D object (0xdada0046); see 11.1 |
| 570.144 | chid 0 is reserved |
| GB20x | skip GRCE copy engines without a GR engine; doorbell token bit 30 |
| Hopper+ | GSP registers read 0xbadf41xx until the FMC releases the PRIV target mask |
| WPR2 left set | A previous driver did not unload: GSP cannot boot until the GPU is reset |
| `nvDomainBusDeviceFunc` (nouveau) | Nouveau passes `(bus << 8) \| devfn` with no domain; NVIDIA's driver encodes domain, bus and slot (7.6). Use NVIDIA's encoding |
| Nouveau WPR heap minimum | compared in the wrong units, so it never applies; nouveau's 570.144 header also gives the coverage-build minimum of 170 MiB instead of 88 MiB (8.5.1) |
| Nouveau resume | writes libos page address 0 in CORE_RESUME because it freed the page (15.3) |

## 17. Kernel-to-user interface

### 17.1 Per-chip host classes

| Chips | USERMODE | GPFIFO | 2D | Inline-to-memory |
|---|---|---|---|---|
| TU10x, TU11x | 0xc461 `TURING_USERMODE_A` | 0xc46f `TURING_CHANNEL_GPFIFO_A` | 0x902d | 0xa140 |
| GA100 | 0xc561 `AMPERE_USERMODE_A` | 0xc56f `AMPERE_CHANNEL_GPFIFO_A` | 0x902d | 0xa140 |
| GA10x, AD10x | 0xc561 | 0xc56f | 0x902d | 0xa140 |
| GH100 | 0xc661 `HOPPER_USERMODE_A` | 0xc86f `HOPPER_CHANNEL_GPFIFO_A` | 0x902d | 0xa140 |
| GB10x | 0xc661 | 0xc96f `BLACKWELL_CHANNEL_GPFIFO_A` | 0x902d | 0xcd40 |
| GB20x | 0xc761 `BLACKWELL_USERMODE_A` | 0xca6f `BLACKWELL_CHANNEL_GPFIFO_B` | 0x902d | 0xcd40 |

The 2D (`FERMI_TWOD_A` 0x902d) and inline-to-memory (`KEPLER_INLINE_TO_MEMORY_B` 0xa140, `BLACKWELL_INLINE_TO_MEMORY_A` 0xcd40)
classes run on the graphics engine. Like the 3D and compute classes, each one a channel uses is an RM object: allocate it with
`GSP_RM_ALLOC` on the channel (parent = the channel object), with the class number and no allocation parameters (`paramsSize` 0).
The class numbers are those nouveau registers for each chip (`include/nvif/class.h`).

**[RM 570]** NVIDIA's per-chip class list (`src/nvidia/generated/g_gpu_class_list.c`) confirms every entry of the table: 0x902d on
all chips; 0xa140 on Turing, Ampere, Ada and GH100; 0xcd40 on GB100, GB102, GB10B and GB20x; GB10x has `HOPPER_USERMODE_A` and no
`BLACKWELL_USERMODE_A`, which only GB20x lists. The list also shows what else GSP-RM accepts:

- Older host classes stay valid: every chip lists `VOLTA_USERMODE_A` (0xc361) and `VOLTA_CHANNEL_GPFIFO_A` (0xc36f) and the Turing
  classes; Ampere and later also list the Ampere ones, and Blackwell also the Hopper ones (and GB20x `BLACKWELL_CHANNEL_GPFIFO_A`
  0xc96f). A driver may therefore use the newest class of the table or any older one the chip lists.
- Graphics engine instances: on GB20x the 2D, inline-to-memory and 3D classes are listed on GR0..GR3 and compute on GR0..GR7; on
  GA100, GH100, GB100 and GB102 compute is listed on GR0..GR7, on GB10B on GR0..GR1; on the other chips everything is on GR0. Extra GR instances serve partitioned (MIG)
  use, described in [GspRm.Features.md](GspRm.Features.md) section 3.
- Copy-engine instances listed: 5 on Turing, GA10x and AD10x; 10 on GA100, GH100 and GB102; 20 on GB100; 8 on GB20x; 4 on GB10B.
  The copy engines a given board really has come from the device info and the static info (10.6), not from this list.

### 17.2 RM objects a driver creates

| Object | Class | Parent | Handle (nouveau) | Parameters |
|---|---|---|---|---|
| Client | `NV01_ROOT` 0x0000 | none (`hParent` = `hObject` = the client handle) | `0xc1d00000 \| index` | `NV0000_ALLOC_PARAMETERS`: `hClient`, `processID` = 0xffffffff, `processName[100]`; 570.144 adds an 8-aligned `pOsPidInfo` (0) |
| Device | `NV01_DEVICE_0` 0x0080 | client | 0xde1d0000 | `NV0080_ALLOC_PARAMETERS`: `hClientShare` = client, rest 0 |
| Subdevice | `NV20_SUBDEVICE_0` 0x2080 | device | 0x5d1d0000 | `NV2080_ALLOC_PARAMETERS`: `subDeviceId` = 0 |
| VA space | `FERMI_VASPACE_A` 0x90f1 | device | 0x90f10000 | section 9.1 |
| Channel | per chip (17.1) | device | `0xf1f00000 \| chid` | section 10.6 |
| 3D / compute | per chip (13) | channel | 0x97000000 | none |
| Event | 0x7e | subdevice | 0x007e0000 + n | section 14.3 |
| Display common | 0x73 | device | 0x00730000 | none |
| Display root, channels | 12.1 | device / root | `(class << 16) \| instance` | section 12.3 |
| Suspend memory | 0x81 / 0x82 | device | 0xcaf00003 onwards | section 15.2 |

Each host client is independent; nouveau creates one RM client per user-space client plus internal ones, so many objects share the same
handle values under different clients.

### 17.3 Version differences (535.113.01 to 570.144)

| Area | Change |
|---|---|
| RPC numbers | identical up to 200; 201..226 renumbered/added ([GspRm.Functions.md](GspRm.Functions.md)) |
| Event numbers | identical to 0x101a; 0x101b..0x1022 renumbered/added |
| `GspFwWprMeta` | tail: `flags` (u8 at 0xf1), 2 bytes padding, `pmuReservedSize` (u32 at 0xf4) instead of 7 bytes padding |
| `GspFwSRMeta` | `internal[32]`, `flags`, `subrevision` instead of HMAC and hashes |
| `MESSAGE_QUEUE_INIT_ARGUMENTS` | lockless queue offsets removed (32 bytes instead of 48) |
| `GSP_ARGUMENTS_CACHED` | `bDmemStack` added |
| `GspSystemInfo` | PCI IDs, `bIsPrimary`, `bPreserveVideoMemoryAllocations` added |
| `NV0000_ALLOC_PARAMETERS` | `pOsPidInfo` added |
| libos 3 carve-out | 20 MiB to 22 MiB |
| Display controls | `SYSTEM_GET_SUPPORTED`, `GET_CONNECT_STATE`, `GET_ACTIVE` renumbered; pushbuffer and channel-allocation parameters extended |
| Suspend | RM saves VRAM itself (FBSR_INIT with the S/R metadata), host stops scheduling first |
| 0x20800ac3 | 535.113.01 `FBSR_SEND_REGION_INFO`, 570.144 `FIFO_TOGGLE_ACTIVE_CHANNEL_SCHEDULING` |
| Falcon context sizes | 0x20800a42 to 0x208001b0 |
| Engine types | `NV2080_ENGINE_TYPE_LAST` 0x3e to 0x54 (COPY10..19, NVENC3, OFA1, compression copy engines added); the internal `RM_ENGINE_TYPE` enumeration also grew |

### 17.4 User space

On Linux no user-space driver talks to GSP-RM: nouveau and nova expose their usual DRM interfaces and translate to RM calls in the
kernel. The proprietary NVIDIA driver instead forwards many of its user-space control calls (`NV_ESC_RM_CONTROL` and friends) to GSP-RM
nearly unchanged inside `GSP_RM_CONTROL`. The large number of `CTRL_*` RPC functions in the RPC table is a different matter: they
belong to the vGPU guest-to-host protocol, and a bare-metal driver never sends them. How NVIDIA's driver decides which calls run on the
host and which go to GSP-RM is in [GspRm.Features.md](GspRm.Features.md) section 2 **[RM 570]**; every call is listed in
[GspRm.ControlCalls.md](GspRm.ControlCalls.md).

## 18. Implementation checklist

1. Identify the chip (1.2), read the VRAM size and the display fuse, check `GFW_BOOT` completion, register the sysmem flush page.
2. Load and validate firmware files; build the radix-3 table; parse the bootloader descriptor. Test: the section names and sizes match
   1.1 and 8.1; the radix-3 table maps the image (walk it back and compare bytes).
3. Turing to Ada: compute the WPR2 layout (8.5.2) and log it; parse FWSEC from the VBIOS, patch it and run FRTS. Test: WPR2 registers
   match the computed FRTS start; FRTS error 0.
4. Build libos arguments, log buffers, RM arguments and the shared queues; queue the two boot RPCs. Test: dump the queue page 0 and the
   first element and check header, checksum and sizes by hand.
5. Run booter_load (or the FSP COT path). Test: SEC2 mailbox0 0 / FMC lockdown released; the RISC-V core goes active.
6. Implement the queue receiver and the sequencer. Test: the sequencer event arrives and completes; INIT_DONE arrives; the LOGINIT
   buffer's put pointer is non-zero (proof that GSP runs even if something later fails).
7. Static info, interrupt table, GSP vector hook. Test: a `NOP`-style control round trip (e.g. `GET_GSP_STATIC_INFO` again) works
   from the interrupt-driven path.
8. Client, device, subdevice; a VA space with host-owned page tables; a channel on a copy engine with its CE object. Test: a copy
   through the GPFIFO completes (semaphore release in memory).
9. GR context buffers, the golden-context channel, a 3D channel. Test: clear a surface.
10. Display: instance memory, common object, static info, displays and connectors, events, core channel; then a mode set on one head.
    Test: hotplug events arrive; an EDID is read; a mode is lit.
11. Video engines: context promotion, NVDEC object.
12. Unload (15.1) and reload without a reboot. Test: WPR2 cleared after unload; the second boot succeeds.
13. Suspend and resume (15.2, 15.3). Test: display and a GPU job survive an S3 cycle.

## 19. Open gaps

### Not needed by a driver

- The log-format database. Decoding the LOGINIT, LOGINTR and LOGRM records (8.6.1) needs `gsp_log_tu10x.bin` / `gsp_log_ga10x.bin`
  of the matching driver version, which are distributed only inside NVIDIA's driver package; neither the reference trees nor
  linux-firmware `69bc1ab2` contain them, so the format strings, and therefore the meaning of any given record, are not documented
  here. Searched: linux-firmware `WHENCE` and `nvidia/`, the RM 535.113.01 and 570.144 trees, nouveau and nova-core. A driver does not
  need it: booting and running only require that `put` advances, and the raw buffers can be saved for offline decoding (8.6.1).
  Settling it needs the file from the driver package of the same version, not a hardware test.

### Features beyond the Linux drivers

NVLink, MIG, vGPU, confidential computing (SPDM, encrypted queues and fault buffers, `.fwsignature_cc_*`, protected PCIe), performance
counters, RM power policy and the control calls neither Linux driver uses are described in [GspRm.Features.md](GspRm.Features.md)
and [GspRm.ControlCalls.md](GspRm.ControlCalls.md), as far as NVIDIA's open kernel modules show them. GspRm.Features.md section 9 has
the searches made and the test that would settle each point; in short:

- No public source: the request that switches MIG mode on or off (only reading the mode is in the open tree); the performance-counter
  register map and PMA record format; the field meaning of the ACPI JT power-control command word sent on GC6 entry.
- Not needed by a driver (inside the firmware): GSP-RM's own handling behind each host call (MIG partitioning of GPCs and memory,
  NVLink register programming behind the core callbacks, vGPU plugin scheduling, the SPDM responder); the contents of the CC
  signature sections after their 20-byte prefix, which a driver passes on unchanged.
- Not attempted: byte offsets of the 570-only internal parameter structures those features use (field lists and sizes are given;
  the offsets follow from the 570.144 headers but were not generated).
- Settled: CC on GB20x is not supported with 570.144 (kernel RM never enables it from the hardware there and the image has no
  `.fwsignature_cc_gb20x`); the consumer side of the encrypted fault buffers is documented from NVIDIA's UVM driver.

### Needs a hardware test

Nothing in this document has been run on hardware; it is written from the nouveau, nova-core and NVIDIA open kernel module sources
and from inspection of the linux-firmware images. The following points have a documented expected behaviour but differ between the
drivers or depend on firmware behaviour the sources do not show:

1. The 200 ms delay before the suspend unload (15.2). Expected (NVIDIA's driver): not needed once every engine's state has been
   unloaded and the channels idled. Test: on a Turing board, idle and disable all channels, send `UNLOADING_GUEST_DRIVER` without the
   delay, resume, and check that no channel is reset (no `RC_TRIGGERED`) and that a GPU job submitted before suspend completes; repeat
   twenty runtime-suspend cycles on an Ampere or Ada board.
2. The display RAMHT `INSTANCE` unit and hash (12.3 step 4). Unit: nouveau's byte offset / 32 against NVIDIA's byte offset / 16
   (expected: / 32, which nouveau uses on real hardware). Test: write a ctxdma at byte offset 0x3000 of display instance memory, bind it
   once with `INSTANCE` = 0x180 and once with 0x300, and check which binding lets a method that uses it complete. Hash: expected
   NVIDIA's hash, which mixes in the client ID bits and all 7 channel bits; nouveau's
   omits the client bits and the channel bits above 3. Both probe linearly on collisions, so either may work if the display engine
   searches the whole table, which no source states. Test: bind a ctxdma to a window channel numbered 16 or higher (window 15 or
   later, or any window-immediate or cursor channel) under a client handle whose low 14 bits are non-zero, at the slot each hash
   gives, and check which placement the display engine finds (a method that uses the ctxdma completes instead of raising an
   error).
3. The libos page address in CORE_RESUME (15.3). Expected (NVIDIA's driver): the real address of the kept page. Nouveau's 0 works on
   its developers' hardware. Test: optional; resume with the address 0 and with the kept page and compare (only the latter is
   recommended).
4. The AD10x scrubber (8.5.4). Expected: with the GSP reservation larger than 256 MiB (for example a heap override of 280 MiB on a
   24 GiB board), the scrubber runs, sets `NV_PGC6_BSI_SECURE_SCRATCH_15` bits 31:29 to 3 or more, and GSP-RM boots; without it the
   boot fails or GSP-RM reads stale data. Test: boot with an override, with and without the scrubber step, and read the scratch register.
5. The Blackwell BAR firewall after resume (15.3): poll limits (500 ms) are from NVIDIA's driver only; confirm on a GB20x board that
   BAR0 reads fail before bit 24 of config offset 0x2b8 clears and succeed after.
6. Suspend and resume on Hopper and Blackwell (15.3): the path follows NVIDIA's driver and nouveau, but nova-core does not implement it
   and neither Linux driver's resume path has been checked against NVIDIA's on these chips in a test log.
7. The features of [GspRm.Features.md](GspRm.Features.md) (its section 9 has the details): the IV counter start and AAD padding of the
   encrypted RPC queues on a GH100 in CC mode; WPR2 surviving GC6 entry on Turing to Ada and GSP-RM coming back in boot mode 2; the MIG
   swizzle-ID ranges GSP-RM returns on GA100; the PMA channel count on GB102 and GB20x.
