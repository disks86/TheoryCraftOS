# Hardware documentation

Reference documents for writing drivers without reading another driver's source. Each document describes one device family: its
registers, how they are accessed, the order things must happen in, the firmware it needs and the formats it consumes.

The documents are organised as `docs/Hardware/<Vendor>/<Device>.md`. A device that needs more room has companion files next to it,
named `<Device>.<Topic>.md` (for example `AdrenoA6xx.Registers.md`, a register table generated from the machine-readable register
database). Subsystems shared by several devices of one vendor (firmware loaders, display engines, video BIOS, shader instruction
sets) have a document of their own in the vendor's folder, and the device documents link to it.

## Where the facts come from

The documents were written from these source trees, read at these commits:

| Tree | Commit | Version |
|------|--------|---------|
| Mesa (`gitlab.freedesktop.org/mesa/mesa`, `main`) | `3a97c266f80c1b2851ef3390827b0e915b8802db` | 27.0.0-devel |
| Linux (`git.kernel.org`, `torvalds/linux`, `master`) | `21eda3ea57c561749b61dfd15776c6da0dd9dc74` | 7.4-rc7 |

The documents were first written from Mesa and Linux alone. Gaps those two trees do not answer were then closed from other public
driver sources and from published specifications (Intel graphics PRMs, the virtio specification, vendor register documentation).
A fact taken from one of these names its source beside it, because they can disagree with mainline; where they do, the document
gives both and says which the mainline driver follows. The trees read, with the commit each was read at:

| Tree | Origin | Commit | Date / tag |
|---|---|---|---|
| `asahi-linux` | https://github.com/AsahiLinux/linux.git | `8488d50` | 2026-12-18 asahi-7.3.9-1 |
| `cm-compiler` | https://github.com/intel/cm-compiler.git | `1200b4e` | 2026-12-16 1200b4e |
| `compute-runtime` | https://github.com/intel/compute-runtime.git | `ac13f10` | 2026-12-21 ac13f10 |
| `crosvm` | https://github.com/google/crosvm.git | `af13d78` | 2026-12-21 af13d78 |
| `cyndis-uapi-test` | https://github.com/cyndis/uapi-test | `ad8a69e` | 2026-03-30 ad8a69e |
| `cyndis-vaapi-tegra-driver` | https://github.com/cyndis/vaapi-tegra-driver | `49a56d3` | 2021-10-20 49a56d3 |
| `envytools` | https://github.com/envytools/envytools.git | `f102b82` | 2023-10-26 f102b82 |
| `ethos-u-core-driver` | https://gitlab.arm.com/artificial-intelligence/ethos-u/ethos-u-core-driver.git | `fe89c4a` | 2026-11-16 26.11 |
| `ethos-u-linux-driver-stack` | https://gitlab.arm.com/artificial-intelligence/ethos-u/ethos-u-linux-driver-stack.git | `e8a376e` | 2026-11-13 26.11 |
| `ethos-u-vela` | https://gitlab.arm.com/artificial-intelligence/ethos-u/ethos-u-vela.git | `bf3f0ac` | 2026-12-21 bf3f0ac |
| `gfxstream` | https://github.com/google/gfxstream.git | `d13e5bf` | 2026-12-16 d13e5bf |
| `grate-driver-grate` | https://github.com/grate-driver/grate | `ce8c4d2` | 2026-09-11 ce8c4d2 |
| `grate-driver-libvdpau-tegra` | https://github.com/grate-driver/libvdpau-tegra | `80db4d0` | 2022-02-07 80db4d0 |
| `grate-driver-xf86-video-opentegra` | https://github.com/grate-driver/xf86-video-opentegra | `9be4b4a` | 2021-10-25 9be4b4a |
| `igc-visa` | https://github.com/intel/intel-graphics-compiler.git | `c196c98` | 2026-12-21 c196c98 |
| `igt-gpu-tools` | https://gitlab.freedesktop.org/drm/igt-gpu-tools.git | `fdd72b2` | 2026-12-22 fdd72b2 |
| `img-rogue-ddk-ti` | https://git.ti.com/git/graphics/ti-img-rogue-driver.git | `6570379` | 2026-11-30 6570379 |
| `intel-graphics-compiler` | https://github.com/intel/intel-graphics-compiler.git | `c196c98` | 2026-12-21 c196c98 |
| `intel-media-driver` | https://github.com/intel/media-driver.git | `b8a5644` | 2026-12-21 b8a5644 |
| `intel-vaapi-driver` | https://github.com/intel/intel-vaapi-driver.git | `fd727a4` | 2024-10-29 fd727a4 |
| `kgsl-apq8084` | https://github.com/LineageOS/android_kernel_samsung_apq8084.git | `45470c5` | 2020-04-30 45470c5 |
| `kgsl-gen8` | https://git.codelinaro.org/clo/la/platform/vendor/qcom/opensource/graphics-kernel.git | `7f4e7b2` | 2026-08-09 GRAPHICS.LA.16.1.r10-00300-kaanapali.0 |
| `kgsl-msm8994` | https://github.com/LineageOS/android_kernel_oneplus_msm8994.git | `3499f4e` | 2020-09-26 3499f4e |
| `libdrm` | https://gitlab.freedesktop.org/mesa/libdrm.git | `92e145c` | 2026-11-03 92e145c |
| `limadriver-lima` | https://github.com/limadriver/lima | `d3a1d16` | 2012-02-17 d3a1d16 |
| `linux` | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `21eda3ea5` | 2026-12-18 21eda3ea5 |
| `linux-firmware` | https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git | `69bc1ab` | 2026-12-21 69bc1ab |
| `llvm-amdgpu` | https://github.com/llvm/llvm-project.git | `f872d7e2` | 2026-12-21 f872d7e2 |
| `m1n1` | https://github.com/AsahiLinux/m1n1.git | `1c6e5d8` | 2026-12-05 1c6e5d8 |
| `mesa` | https://gitlab.freedesktop.org/mesa/mesa.git | `3a97c26` | 2026-12-18 3a97c26 |
| `mesa-19.3` | https://gitlab.freedesktop.org/mesa/mesa.git | `4ef9bd0` | 2020-03-09 mesa-19.3.5 |
| `mesa-amber` | https://gitlab.freedesktop.org/mesa/mesa.git | `027ccc8` | 2024-04-23 027ccc8 |
| `msm-3.4-kgsl` | https://github.com/CyanogenMod/android_kernel_google_msm.git | `1eec0b4` | 2016-12-22 1eec0b4 |
| `nvgpu` | https://github.com/OE4T/linux-nvgpu | `7fbefcb` | 2023-11-10 tegra-l4t-r32.7.6_good |
| `nvidia-open-gpu-doc` | https://github.com/NVIDIA/open-gpu-doc.git | `9fdf5c4` | 2026-06-09 9fdf5c4 |
| `nvidia-open-gpu-kernel-modules` | https://github.com/NVIDIA/open-gpu-kernel-modules.git | `f691356` | 2026-12-01 620.85.02 |
| `nvidia-open-gpu-kernel-modules-535.113.01` | https://github.com/NVIDIA/open-gpu-kernel-modules.git | `f59818b` | 2023-09-21 535.113.01 |
| `nvidia-open-gpu-kernel-modules-570.144` | https://github.com/NVIDIA/open-gpu-kernel-modules.git | `8ec351a` | 2025-04-27 570.144 |
| `nxp-linux-imx` | https://github.com/nxp-imx/linux-imx.git | `95410b0` | 2026-11-26 lf-6.18.54-2.2.0 |
| `oe4t-linux-nv-oot` | https://github.com/OE4T/linux-nv-oot | `6e071c0` | 2025-11-25 6e071c0 |
| `oe4t-linux-nv-oot-r38` | https://github.com/OE4T/linux-nv-oot | `3322734` | 2025-12-10 jetson_38.4 |
| `oe4t-linux-nvgpu-r36` | https://github.com/OE4T/linux-nvgpu | `a4145c7` | 2025-09-23 jetson_36.5 |
| `oe4t-linux-tegra-4.9` | https://github.com/OE4T/linux-tegra-4.9 | `30a11c9` | 2024-02-14 30a11c9 |
| `oe4t-t23x-public-dts-r36` | https://github.com/OE4T/t23x-public-dts | `652190d` | 2025-12-04 rel-36_eng_2026-01-04 |
| `oe4t-t264-public-dts-r38` | https://github.com/OE4T/t264-public-dts | `3327810` | 2025-08-08 jetson_38.2.2 |
| `oe4t-tegra-public-dts-r38` | https://github.com/OE4T/tegra-public-dts | `2101ccc` | 2024-07-16 rel-38_2026-02-03 |
| `open-vm-tools-backdoor` | https://github.com/vmware/open-vm-tools.git | `ec3aeb7` | 2026-12-01 ec3aeb7 |
| `pal` | https://github.com/GPUOpen-Drivers/pal.git | `c5e8000` | 2025-04-29 c5e8000 |
| `pal-18.40` | https://github.com/GPUOpen-Drivers/pal.git | `4872345` | 2018-07-26 4872345 |
| `qaic-software-kit` | https://github.com/quic/software-kit-for-qualcomm-cloud-ai-100 | `c9479be` | 2026-09-03 c9479be |
| `qcom-display-drivers` | https://git.codelinaro.org/clo/la/platform/vendor/opensource/display-drivers.git | `cfc9b7f` | 2020-07-05 APSS.FSM.7.6-00088-FSM10056.0 |
| `qcom-display-drivers-12.5` | https://git.codelinaro.org/clo/la/platform/vendor/opensource/display-drivers.git | `7bb6d56` | 2026-09-29 LA_AU.VENDOR.16.0.2.r2-07000-gen5_gvm.0 |
| `qcom-graphics-kernel` | https://git.codelinaro.org/clo/la/platform/vendor/qcom/opensource/graphics-kernel.git | `25f92a7` | 2022-11-15 LA.AU.0.5.1.r1-03800-gen3meta.0 |
| `qcom-graphics-kernel-lnx16` | https://git.codelinaro.org/clo/la/platform/vendor/qcom/opensource/graphics-kernel.git | `7f4e7b2` | 2026-08-09 GRAPHICS.LA.16.1.r10-00300-kaanapali.0 |
| `qcom-graphics-kernel-lnx16-history` | https://git.codelinaro.org/clo/la/platform/vendor/qcom/opensource/graphics-kernel.git | `7f4e7b2` | 2026-08-09 GRAPHICS.LA.16.1.r10-00300-kaanapali.0 |
| `qemu` | https://gitlab.com/qemu-project/qemu.git | `7126e44` | 2026-12-22 7126e44 |
| `qemu-vmware-vga` | https://gitlab.com/qemu-project/qemu.git | `7126e44` | 2026-12-22 7126e44 |
| `raspberrypi-linux` | https://github.com/raspberrypi/linux.git | `ca2c39b` | 2026-12-21 ca2c39b |
| `rockchip-linux` | https://github.com/rockchip-linux/kernel.git | `77168c8` | 2026-07-29 77168c8 |
| `rockchip-linux-kbase-uapi` | https://github.com/rockchip-linux/kernel.git | `77168c8` | 2026-07-29 77168c8 |
| `rutabaga_gfx` | https://github.com/magma-gpu/rutabaga_gfx.git | `481477d` | 2026-12-16 481477d |
| `vbox-vmsvga` | https://github.com/mirror/vbox.git | `74117a1` | 2024-09-17 74117a1 |
| `venus-protocol` | https://gitlab.freedesktop.org/virgl/venus-protocol.git | `c26b440` | 2026-12-04 c26b440 |
| `virglrenderer` | https://gitlab.freedesktop.org/virgl/virglrenderer.git | `3103c75` | 2026-12-18 3103c75 |
| `virtio-spec` | https://github.com/oasis-tcs/virtio-spec.git | `bb1dd2e` | 2026-06-01 bb1dd2e |
| `vmware-svga-sdk` | https://github.com/prepare/vmware-svga.git | `eea7ddc` | 2012-08-24 eea7ddc |
| `xenia` | https://github.com/xenia-project/xenia.git | `95a5c3e` | 2026-02-18 95a5c3e |
| `xf86-video-ati` | https://gitlab.freedesktop.org/xorg/driver/xf86-video-ati.git | `f317c89` | 2026-10-04 f317c89 |
| `xf86-video-ati-6.14.6` | https://gitlab.freedesktop.org/xorg/driver/xf86-video-ati.git | `008eb20` | 2012-06-29 xf86-video-ati-6.14.6 |
| `xf86-video-intel` | https://gitlab.freedesktop.org/xorg/driver/xf86-video-intel.git | `4a64400` | 2025-03-21 4a64400 |
| `xf86-video-intel-2.9.1` | https://anongit.freedesktop.org/git/xorg/driver/xf86-video-intel.git | `9acf107` | 2009-10-26 2.9.1 |
| `xf86-video-nouveau` | https://gitlab.freedesktop.org/xorg/driver/xf86-video-nouveau.git | `4ee596f` | 2025-06-14 4ee596f |
| `xf86-video-nv` | https://gitlab.freedesktop.org/xorg/driver/xf86-video-nv.git | `8234bce` | 2026-05-02 8234bce |

Firmware images in `linux-firmware` were only inspected (container headers and tables); none was executed.

Each document lists, under **Sources**, the files it was written from, so a statement can be checked or refreshed against a later
version. The documents state facts about the hardware (offsets, bit fields, values, sequences, formats) in their own words and
tables; they do not reproduce source code.

A statement that could not be confirmed from the sources is marked **(unverified)**, and each document ends with an **Open gaps**
section listing what it does not cover, sorted by why it is open: no public source, needs a hardware test (with the experiment
that would settle it), or hardware-internal detail a driver does not need. Nothing here has been checked against real hardware unless the document says so.

## Scope

Every hardware GPU (and NPU) family that Mesa has a driver for, together with the Linux kernel driver that Mesa driver sits on.
Kernel-only display controllers, and hardware Mesa no longer drives (Radeon R100/R200, Intel i8xx 3D, NVIDIA before NV30 3D), are
out of scope except where a covered device shares their logic.

## Document template

Every device document uses these sections, in this order, leaving out only those that do not apply to the device:

1. **Scope and identification**: the chips covered; PCI IDs, device-tree compatibles, chip-ID registers and how to decode them;
   revisions and how they differ.
2. **Sources**: the Mesa and Linux files the document was written from.
3. **Hardware overview**: the blocks of the device and how they connect.
4. **Bus resources**: BARs and MMIO regions, interrupts, clocks, resets, regulators, power domains.
5. **Register reference**: every register a driver touches: offset, width, access, fields (bit range, meaning, values), reset
   value where known. Long tables go in a generated `<Device>.Registers.md`.
6. **Access patterns**: how registers are reached (direct, indexed/indirect, through a mailbox, forcewake or power gating first),
   required ordering, locking, delays, polling with timeouts.
7. **Initialization**: the ordered bring-up sequence, with every register write, value, wait and failure check.
8. **Firmware**: file names, container formats, how each image is validated and loaded, and the protocol spoken with it afterwards.
9. **Memory management**: address spaces, page-table and PTE formats, TLB flushes, buffer placement and tiling/layout rules.
10. **Command submission**: ring or queue layout, packet encodings, contexts and context switching, synchronisation, fences.
11. **Rendering and compute state**: the pipeline state the hardware consumes, draw and compute commands, texture and surface
    layouts, the shader instruction set and calling conventions (or a link to the vendor's ISA document).
12. **Display**: the display engine, if the same driver owns it: planes, pipes, encoders, PLLs, link training, hot plug.
13. **Video and other engines**: codecs, copy engines, NPUs.
14. **Interrupts**: sources, status/mask/ack registers, the handling order.
15. **Power, clocks, thermal, reset**: frequency scaling, power gating, suspend/resume, hang detection and recovery.
16. **Quirks and workarounds**: per chip and revision, with the condition that triggers each.
17. **Kernel-to-user interface**: the ioctls and parameters the Linux driver exposes, for reference when designing ours.
18. **Implementation checklist**: the order to bring a new driver up in, and what to test at each step.
19. **Open gaps**: what the document does not cover, and what is marked unverified.

## Index

See [Index.md](Index.md).

Drivers are written from these documents as described in [DriverArchitecture.md](DriverArchitecture.md).
