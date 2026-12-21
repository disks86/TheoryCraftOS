# Hardware documentation index

One row per document. *Lines* counts the main document and its companion files together. *Checked* is the number of statements the
independent checker compared with the sources, and *Fixed* how many it corrected. The verdict is the checker's: **sufficient** means it
judged that a driver can be written from the document alone; **gaps** means usable, with the listed gaps open. Each document's own
**Open gaps** section is the authoritative list; the gaps here are the checker's summary.

## Intel

| Document | Covers | Files | Lines | Checked | Fixed | Verdict |
|---|---|---:|---:|---:|---:|---|
| [Gen3](Intel/Gen3.md) | Intel Gen2/Gen3 graphics (i830..i865 kernel side only, i915, i945, G33, Q35, Pineview): render engine, 3D state and commands, fragment program encoding | 2 | 2836 | 175 | 21 | gaps |
| [Gen4Gen5](Intel/Gen4Gen5.md) | Intel Gen4, Gen4.5, Gen5 (i965, G45/GM45, Ironlake): render engine state and commands | 3 | 3844 | 140 | 21 | gaps |
| [Gen6SandyBridge](Intel/Gen6SandyBridge.md) | Intel Gen6 Sandy Bridge render, blitter and video engines | 5 | 5131 | 112 | 20 | gaps |
| [Gen7IvyBridgeHaswell](Intel/Gen7IvyBridgeHaswell.md) | Intel Gen7 and Gen7.5 (Ivy Bridge, Bay Trail, Haswell) | 6 | 9237 | 140 | 15 | gaps |
| [Gen8Broadwell](Intel/Gen8Broadwell.md) | Intel Gen8 (Broadwell, Cherry Trail/Braswell): execlists, 48-bit PPGTT, render state | 7 | 7743 | 175 | 16 | gaps |
| [Gen9Skylake](Intel/Gen9Skylake.md) | Intel Gen9/9.5 (Skylake, Broxton/Apollo Lake, Kaby Lake, Coffee Lake, Gemini Lake, Comet Lake) | 5 | 8451 | 140 | 19 | gaps |
| [Gen11IceLake](Intel/Gen11IceLake.md) | Intel Gen11 (Ice Lake, Elkhart Lake, Jasper Lake) | 6 | 3067 | 160 | 16 | gaps |
| [Gen12XeLP](Intel/Gen12XeLP.md) | Intel Gen12 Xe-LP (Tiger Lake, Rocket Lake, DG1, Alder Lake, Raptor Lake): aux-table/CCS, engines, render state | 5 | 10442 | 265 | 16 | gaps |
| [XeHPG](Intel/XeHPG.md) | Intel Xe-HPG/Xe-LPG, graphics version 12.5-12.7x (DG2/Arc Alchemist, Meteor Lake, Arrow Lake): flat CCS, local memory, ray tracing structures, compute engine | 7 | 12502 | 150 | 11 | gaps |
| [Xe2Xe3](Intel/Xe2Xe3.md) | Intel Xe2 and Xe3 (Lunar Lake, Battlemage, Panther Lake and later) | 5 | 3709 | 165 | 15 | gaps |
| [MemoryAndSubmission](Intel/MemoryAndSubmission.md) | Intel GPU memory and command submission across generations: GGTT/PPGTT entry formats, stolen memory, fences, ring-buffer submission, execlists and logical ring context layout, forcewake domains and tables, RPS/RC6, engine reset, i915 and xe uAPI | 8 | 8959 | 140 | 18 | gaps |
| [GuCHuC](Intel/GuCHuC.md) | Intel GuC, HuC, GSC and DMC-adjacent microcontroller firmware: image format, upload, GuC ADS, CT buffers and H2G/G2H messages, GuC submission, SLPC, GuC log, HuC authentication, GSC proxy | 2 | 2125 | 150 | 13 | gaps |
| [DisplayLegacy](Intel/DisplayLegacy.md) | Intel display engine for Gen2 to Gen8 (pipes, primary/sprite/cursor planes, DPLLs, FDI and PCH, LVDS, CRT, SDVO, TV, HDMI, DP and link training, GMBUS, panel power sequencing, watermarks, FBC, VLV/CHV DPIO and DSI) | 4 | 4062 | 185 | 17 | gaps |
| [DisplaySkylakeAndLater](Intel/DisplaySkylakeAndLater.md) | Intel display engine for Gen9 and later, including Xe (universal planes, scalers, DDI, DPLL manager, combo/MG/Dekel/C10/C20/Snps PHYs, Type-C, power wells, DMC firmware, DBUF and SAGV watermarks, DSC, PSR, VRR, HDCP, MST, DSI, CDCLK, color management, bw params) | 9 | 10577 | 160 | 11 | gaps |
| [ExecutionUnitIsa](Intel/ExecutionUnitIsa.md) | Intel execution unit (EU) shader instruction set for Gen4 to Xe3: instruction encodings (native and compacted), registers and regions, opcodes, message/SEND descriptors for sampler, data port, URB, thread payload layouts per stage | 4 | 6008 | 3100 | 12 | gaps |

## AMD

| Document | Covers | Files | Lines | Checked | Fixed | Verdict |
|---|---|---:|---:|---:|---:|---|
| [R300](AMD/R300.md) | ATI/AMD R300, R400, R500 and the RS4xx-RS7xx integrated parts: registers, CP packets, vertex and fragment program encodings, radeon KMS bring-up for these chips | 4 | 4249 | 140 | 25 | gaps |
| [R600R700](AMD/R600R700.md) | AMD R600 and R700 (HD 2000-4000): registers, PM3 packets, shader bytecode (CF, ALU, TEX, VTX), state, radeon KMS bring-up | 5 | 4582 | 310 | 18 | gaps |
| [EvergreenNorthernIslands](AMD/EvergreenNorthernIslands.md) | AMD Evergreen, Northern Islands/Cayman and Trinity/Richland (HD 5000-6000): registers, packets, bytecode differences from R600, compute, radeon KMS bring-up, DPM | 6 | 6177 | 265 | 28 | gaps |
| [RadeonKmsCore](AMD/RadeonKmsCore.md) | The radeon kernel driver common parts for R300 to Sea Islands: GART, CP ring and IB, command-stream checking, interrupts, legacy and AVIVO/DCE display via ATOM tables, PLLs, I2C, DP, power management, UVD/VCE in radeon | 5 | 8611 | 165 | 27 | gaps |
| [SouthernSeaIslands](AMD/SouthernSeaIslands.md) | AMD GFX6 and GFX7 (Southern Islands, Sea Islands, Kaveri/Kabini): registers, PM4, state, memory, both radeon and amdgpu support | 10 | 12092 | 150 | 14 | gaps |
| [VolcanicIslandsPolaris](AMD/VolcanicIslandsPolaris.md) | AMD GFX8 (Tonga, Fiji, Carrizo, Stoney, Polaris) | 5 | 8319 | 135 | 21 | gaps |
| [Vega](AMD/Vega.md) | AMD GFX9 (Vega 10/12/20, Raven, Picasso, Renoir, Cezanne, Arcturus) | 5 | 5854 | 330 | 21 | gaps |
| [Navi1x](AMD/Navi1x.md) | AMD GFX10 RDNA1 (Navi 10/12/14, Cyan Skillfish): NGG, registers, state | 5 | 7728 | 165 | 22 | gaps |
| [Navi2x](AMD/Navi2x.md) | AMD GFX10.3 RDNA2 (Navi 21/22/23/24, Van Gogh, Rembrandt, Mendocino): ray tracing, VRS, registers, state | 6 | 6302 | 165 | 12 | gaps |
| [Navi3x](AMD/Navi3x.md) | AMD GFX11 and GFX11.5 RDNA3 (Navi 31/32/33, Phoenix, Hawk Point, Strix Point, Strix Halo, Krackan): MES scheduling, registers, state | 7 | 10371 | 165 | 18 | gaps |
| [Navi4x](AMD/Navi4x.md) | AMD GFX12 RDNA4 (Navi 44/48) and newer IP in the tree (gfx13) | 6 | 9416 | 265 | 15 | gaps |
| [AmdgpuCore](AMD/AmdgpuCore.md) | The amdgpu kernel driver common parts: device bring-up order, IP discovery table, register access (direct, PCIE/SMC/UVD/DIDT indirect, RLC-mediated, SR-IOV), GMC and GPU VM page tables and PTE flags, rings and IB submission, PM4 packet encoding, SDMA packets, interrupt handler rings, fences, GPU reset, doorbells, MES, user queues, amdgpu uAPI | 8 | 10129 | 152 | 28 | gaps |
| [FirmwarePspSmu](AMD/FirmwarePspSmu.md) | AMD GPU firmware and power: firmware file names and headers per chip, PSP (ring, commands, TA loading, firmware load order), RLC, CP microcode load, SMU/SMC message protocol and tables per generation (powerplay, swsmu), DPM, fan and thermal, clock and power gating | 5 | 8237 | 135 | 15 | gaps |
| [AtomBios](AMD/AtomBios.md) | AMD ATOM BIOS: ROM location and validation, master command and data tables, the command-table bytecode interpreter (every opcode, addressing mode and IIO), the data tables drivers read (firmware info, object/display path, voltage, powerplay, VRAM, GPIO/I2C), atomfirmware v2 tables | 6 | 15598 | 142 | 14 | gaps |
| [DisplayCore](AMD/DisplayCore.md) | AMD display core (DC) for DCE 6-12 and DCN 1.0 to 4.x: resource pools, OTG/timing generator, HUBP, DPP, MPC, OPP, DSC, DWB, clock sources and DCCG, link encoders, stream encoders, DP link training, HDMI, eDP/backlight/ABM, DMUB firmware and its command interface, bandwidth validation (DML at the level a driver needs), hot plug, register layout per DCN version | 9 | 30849 | 150 | 25 | gaps |
| [VideoCodecs](AMD/VideoCodecs.md) | AMD video engines: UVD, VCE, VCN (1.0 to 5.x) and JPEG: firmware load, rings, message and feedback buffers, decode/encode command formats used by Mesa | 5 | 7828 | 245 | 26 | gaps |
| [GcnShaderIsa](AMD/GcnShaderIsa.md) | AMD GCN/RDNA shader machine instruction set for GFX6 to GFX12 as Mesa ACO emits it: instruction formats and encodings, every opcode and its per-generation encoding, registers, shader ABI per stage (input registers, descriptor and user-data SGPRs, SPI_SHADER_* setup, NGG), shader binary layout and upload | 3 | 5861 | 135 | 16 | gaps |

## Nvidia

| Document | Covers | Files | Lines | Checked | Fixed | Verdict |
|---|---|---:|---:|---:|---:|---|
| [NV30NV40](Nvidia/NV30NV40.md) | NVIDIA NV30 and NV40 families (Rankine, Curie; GeForce FX to 7): PFIFO, PGRAPH and context, 3D object methods, vertex/fragment program encodings, the NV04-style display the kernel uses for them | 6 | 5069 | 180 | 22 | gaps |
| [NV50Tesla](Nvidia/NV50Tesla.md) | NVIDIA NV50 family (Tesla; G80 to GT2xx, MCP7x): PFIFO, PGRAPH context generation, 3D/2D/M2MF class methods, state, video engines | 5 | 5842 | 150 | 17 | gaps |
| [NVC0Fermi](Nvidia/NVC0Fermi.md) | NVIDIA NVC0 family (Fermi; GF100 to GF119): PFIFO playlists, PGRAPH with FUC firmware, class methods, state | 8 | 6697 | 165 | 19 | gaps |
| [NVE0Kepler](Nvidia/NVE0Kepler.md) | NVIDIA NVE0 family (Kepler; GK104 to GK208): runlists, PGRAPH, class methods, clocks and voltage | 6 | 6415 | 140 | 25 | gaps |
| [MaxwellPascal](Nvidia/MaxwellPascal.md) | NVIDIA Maxwell and Pascal (GM107, GM200, GP100, GP10B): signed firmware, secure boot (ACR), PGRAPH and FIFO differences, class methods | 8 | 6394 | 142 | 20 | gaps |
| [TuringAndLater](Nvidia/TuringAndLater.md) | NVIDIA Turing, Ampere, Ada and Blackwell (TU102+, GA100+, AD10x, GB20x) as NVK and nouveau/nova drive them: channels, USERD and work submission, hardware classes and methods NVK uses, MMU, image layouts (NIL), MME macros | 7 | 8234 | 280 | 16 | gaps |
| [GspRm](Nvidia/GspRm.md) | NVIDIA GSP-RM firmware: FWSEC and booter stages, radix-3 firmware mapping, WPR metadata, the libos boot arguments, message queues and RPC framing, the RM alloc/control/event calls nouveau and nova make (per firmware version 535 and 570), display and fifo through RM, suspend/resume, FSP boot on newer chips | 5 | 6016 | 165 | 20 | gaps |
| [Falcon](Nvidia/Falcon.md) | NVIDIA Falcon microcontrollers and the firmware around them: falcon registers and versions, loading code/data (PIO, DMA, HS/LS, boot ROM), PMU, SEC2, NVDEC, ACR load-and-verify flows, message queues, memx scripts, FUC-based PGRAPH/PMU firmware interfaces | 3 | 2391 | 108 | 19 | gaps |
| [VideoBios](Nvidia/VideoBios.md) | NVIDIA video BIOS: locating and shadowing the ROM, PCIR and image chain, BMP and BIT tables, DCB, connector, GPIO, I2C, the init script interpreter (every opcode), PLL limits, performance/voltage/thermal/fan tables, display output and DP tables, timing and memory training tables | 3 | 2711 | 165 | 22 | gaps |
| [DisplayEvo](Nvidia/DisplayEvo.md) | NVIDIA display: NV04-style CRTC/RAMDAC, and the NV50+ display engine (EVO and NVDisplay): core, base, overlay, cursor and window channels, their methods per class, supervisor interrupts and the modeset state machine, DAC/SOR/PIOR, DP link training and AUX, HDMI, I2C, backlight, hot plug | 2 | 2629 | 285 | 29 | gaps |
| [MemoryAndFifo](Nvidia/MemoryAndFifo.md) | NVIDIA memory and channel infrastructure across generations: instance memory, BAR management, MMU page-table formats per generation, VRAM detection and allocation, PFIFO channel structures (RAMFC, RAMHT, RAMIN, USERD), runlists, pushbuffer and method encoding (all header formats), fences/semaphores, fault handling and recovery, nouveau uAPI (legacy and VM_BIND/EXEC) | 3 | 6047 | 310 | 32 | gaps |
| [ShaderIsa](Nvidia/ShaderIsa.md) | NVIDIA shader instruction sets as Mesa emits them: NV50, NVC0/GK110 and GM107+ encodings (every opcode and operand form), register and constant-buffer conventions, shader program headers (SPH), plus NAK specifics for NVK | 8 | 15492 | 165 | 19 | gaps |
| [Tegra](Nvidia/Tegra.md) | NVIDIA Tegra graphics: host1x channels and syncpoints, gr2d, gr3d, VIC, the Tegra display controller, HDMI/DSI/SOR outputs, and the Tegra K1/X1 GPUs (GK20A, GM20B, GP10B) under nouveau | 3 | 3401 | 160 | 23 | gaps |

## Qualcomm

| Document | Covers | Files | Lines | Checked | Fixed | Verdict |
|---|---|---:|---:|---:|---:|---|
| [AdrenoA2xx](Qualcomm/AdrenoA2xx.md) | Qualcomm Adreno A2xx (A200, A205, A220): registers, command stream, binning, the ir2 shader instruction set | 5 | 3384 | 135 | 19 | gaps |
| [AdrenoA3xx](Qualcomm/AdrenoA3xx.md) | Qualcomm Adreno A3xx (A305, A306, A320, A330) | 4 | 4240 | 160 | 14 | sufficient |
| [AdrenoA4xx](Qualcomm/AdrenoA4xx.md) | Qualcomm Adreno A4xx (A405, A420, A430) | 3 | 3371 | 1830 | 17 | gaps |
| [AdrenoA5xx](Qualcomm/AdrenoA5xx.md) | Qualcomm Adreno A5xx (A505 to A540): registers, preemption, power (GPMU), zap shader, state, LRZ | 5 | 4812 | 2551 | 11 | sufficient |
| [AdrenoA6xx](Qualcomm/AdrenoA6xx.md) | Qualcomm Adreno A6xx (A610 to A690, all sub-generations): registers, hardware init and protect tables, state groups, binning/GMEM/sysmem, LRZ, UBWC, descriptors, preemption | 5 | 4529 | 135 | 15 | gaps |
| [AdrenoA7xx](Qualcomm/AdrenoA7xx.md) | Qualcomm Adreno A7xx (A702, A725, A730, A740, A750, X1-85): differences from A6xx, BV/BR pipes and concurrent binning, registers, init | 4 | 6523 | 165 | 18 | gaps |
| [AdrenoA8xx](Qualcomm/AdrenoA8xx.md) | Qualcomm Adreno A8xx (A830, A840, X2): registers, slices, init, differences from A7xx | 7 | 5853 | 190 | 25 | gaps |
| [AdrenoGmu](Qualcomm/AdrenoGmu.md) | Adreno firmware and power for A6xx and later: SQE and GMU firmware formats and loading, GMU registers and boot, HFI messages and tables, RPMh votes, OOB requests, frequency scaling, zap shader/secure mode, hardware clock gating, IFPC, GMU-wrapper devices, crash dumper | 3 | 3612 | 145 | 20 | gaps |
| [AdrenoCommandStream](Qualcomm/AdrenoCommandStream.md) | Adreno command stream common to all generations: ringbuffer and RPTR/WPTR, PM4 packet types 0/2/3/4/7 and parity, every CP opcode with its payload, CP_SET_DRAW_STATE, visibility streams, IBs, CP_INIT, the msm GEM/submit/VM_BIND uAPI, IOMMU page tables and per-process pagetable switching, fault handling and recovery | 3 | 3060 | 165 | 33 | gaps |
| [Ir3ShaderIsa](Qualcomm/Ir3ShaderIsa.md) | Adreno A3xx-A8xx shader instruction set (ir3): every instruction category and encoding, registers, constants, shader linkage registers and calling conventions per stage, shader object layout and upload | 3 | 2171 | 210 | 26 | gaps |
| [DisplayMdpDpu](Qualcomm/DisplayMdpDpu.md) | Qualcomm display: MDSS, MDP4, MDP5 and DPU (CTL, LM, SSPP, DSPP, INTF, PINGPONG, DSC, WB, VBIF), the hardware catalog per SoC, DSI host and PHYs, HDMI, DisplayPort controller and link training | 10 | 9570 | 175 | 16 | gaps |
| [CloudAi100](Qualcomm/CloudAi100.md) | Qualcomm Cloud AI 100 (AIC100) accelerator: MHI bring-up, boot stages and firmware, control (NNC) and data (DBC) paths, request/response queue formats, uAPI, and what the Mesa earthqaic driver does on top | 2 | 2698 | 140 | 11 | gaps |

## Arm

| Document | Covers | Files | Lines | Checked | Fixed | Verdict |
|---|---|---:|---:|---:|---:|---|
| [MaliUtgard](Arm/MaliUtgard.md) | Arm Mali Utgard (Mali-400, Mali-450): GP and PP processors, L2 cache, MMU, PMU, DLBU/BCAST, job formats, PLBU and render-state commands, the GP and PP shader instruction sets | 4 | 2488 | 590 | 15 | gaps |
| [MaliMidgard](Arm/MaliMidgard.md) | Arm Mali Midgard (T600 to T880; architecture v4, v5): job manager, MMU, job chain descriptors, tiler, framebuffer descriptors, textures/AFBC, quirks | 5 | 4470 | 118 | 18 | gaps |
| [MaliBifrost](Arm/MaliBifrost.md) | Arm Mali Bifrost (G31, G51, G52, G71, G72, G76; architecture v6, v7): job manager, descriptors, tiler heap, IDVS, quirks | 4 | 4979 | 195 | 11 | gaps |
| [MaliValhallJm](Arm/MaliValhallJm.md) | Arm Mali Valhall with the job manager (G57, G77, G78 and similar; architecture v9): descriptors, malloc IDVS, resource tables, differences from Bifrost | 4 | 3952 | 140 | 13 | gaps |
| [MaliValhallCsf](Arm/MaliValhallCsf.md) | Arm Mali Valhall and 5th-gen with the command-stream frontend (G310, G510, G610, G710, G615, G715, G720, G725 and later; architecture v10 to v15): MCU firmware format and boot, global/group/queue interfaces, scheduler, CS instruction set, tiler heaps, MMU and AS, power, panthor and tyr uAPI | 3 | 8054 | 135 | 23 | gaps |
| [MaliShaderIsa](Arm/MaliShaderIsa.md) | Arm Mali shader instruction sets: Midgard (ALU/load-store/texture words, bundles), Bifrost (clauses, tuples, every instruction encoding), Valhall (64-bit instructions, every opcode), shader ABI and varyings/attributes linkage | 10 | 18435 | 135 | 18 | gaps |
| [EthosU](Arm/EthosU.md) | Arm Ethos-U65/U85 NPUs: registers, command stream opcodes, job submission, memory regions, uAPI | 3 | 1481 | 125 | 10 | gaps |

## Broadcom

| Document | Covers | Files | Lines | Checked | Fixed | Verdict |
|---|---|---:|---:|---:|---:|---|
| [VideoCoreIV](Broadcom/VideoCoreIV.md) | Broadcom VideoCore IV 3D (Raspberry Pi 0-3): V3D registers, binner and render control lists (every packet), tile binning memory, shader records, QPU instruction set, texture formats (T-format/LT), validation, uAPI | 3 | 2192 | 145 | 19 | sufficient |
| [VideoCoreVIandVII](Broadcom/VideoCoreVIandVII.md) | Broadcom V3D 3.3, 4.1, 4.2 and 7.1 (Raspberry Pi 4 and 5): registers, MMU, control lists (every packet per version), tile state and allocation, TFU, CSD compute, cache, QPU instruction set, UIF textures, job scheduling, uAPI | 4 | 4657 | 190 | 15 | sufficient |
| [Vc4Display](Broadcom/Vc4Display.md) | Broadcom VC4/VC5/VC6 display pipeline: HVS (display lists, dlist words per generation, scaling, FIFOs, muxing), pixel valves, HDMI (and PHY, audio, CEC), DSI, DPI, VEC, TXP writeback, firmware KMS handover | 3 | 3218 | 152 | 11 | gaps |

## Vivante

| Document | Covers | Files | Lines | Checked | Fixed | Verdict |
|---|---|---:|---:|---:|---:|---|
| [GCSeries](Vivante/GCSeries.md) | Vivante GC series GPUs (GC400 to GC7000, GC8000 variants): chip identification and feature words, hardware database, registers and state map, command stream (FE commands), MMUv1 and MMUv2, reset and clock control, events and interrupts, tile status, resolve/blit engines, texture layouts, the shader instruction set, uAPI | 5 | 4897 | 135 | 13 | gaps |
| [VipNpu](Vivante/VipNpu.md) | Vivante/VeriSilicon VIP NPUs (VIPNano-QI, VIPNano-SI+ and similar) as Mesa etnaviv drives them: NN and TP engine registers, operation descriptors, weight/coefficient compression format, command stream | 3 | 2010 | 135 | 13 | gaps |

## Imagination

| Document | Covers | Files | Lines | Checked | Fixed | Verdict |
|---|---|---:|---:|---:|---:|---|
| [PowerVrRogue](Imagination/PowerVrRogue.md) | Imagination PowerVR Rogue and later (Series6 to IMG B/D-series as supported): registers, firmware image formats and boot (META, MIPS, RISC-V), firmware interface (KCCB, CCBs, HWRT, free lists, contexts), MMU, control stream and PPP/PDS state, PDS programs, geometry/fragment/compute/transfer jobs, the shader instruction set as pco emits it, power, uAPI | 9 | 7399 | 135 | 21 | gaps |

## Apple

| Document | Covers | Files | Lines | Checked | Fixed | Verdict |
|---|---|---:|---:|---:|---:|---|
| [Agx](Apple/Agx.md) | Apple AGX GPUs (G13, G14 and variants in M1/M2-class SoCs) as Mesa asahi drives them: command/control stream structures, descriptors (genxml), tiler and render target layouts, USC/uniform and sampler state, the AGX shader instruction set, texture layouts and compression, the asahi uAPI (the kernel driver is not in mainline; say what the kernel side must do as far as the uAPI and Mesa reveal it) | 4 | 5159 | 165 | 20 | gaps |

## Virtual

| Document | Covers | Files | Lines | Checked | Fixed | Verdict |
|---|---|---:|---:|---:|---:|---|
| [VirtioGpu](Virtual/VirtioGpu.md) | virtio-gpu: device configuration and feature bits, control and cursor queues, every command and response (2D, 3D/virgl, blob resources, context init, capsets), the virgl command stream encoding, Venus and native-context (vdrm) transports, cross-domain, EDID, the virtio-gpu uAPI | 6 | 6177 | 110 | 19 | gaps |

## VMware

| Document | Covers | Files | Lines | Checked | Fixed | Verdict |
|---|---|---:|---:|---:|---:|---|
| [Svga](VMware/Svga.md) | VMware SVGA II / SVGA3 device: PCI resources, registers, capability bits, FIFO and command buffers, every 2D and 3D command (legacy, guest-backed objects, DX), shader bytecode transport, MOBs and OTables, cursor, screen objects/screen targets, interrupts, the vmwgfx uAPI | 8 | 9044 | 6170 | 23 | gaps |

## Rockchip

| Document | Covers | Files | Lines | Checked | Fixed | Verdict |
|---|---|---:|---:|---:|---:|---|
| [RknnNpu](Rockchip/RknnNpu.md) | Rockchip RK3588-class NPU (NVDLA-derived) as the rocket driver drives it: cores, registers, job and task format, register command lists, memory/IOMMU, uAPI, how Mesa compiles operations into register writes | 2 | 1409 | 310 | 10 | sufficient |

## Remaining gaps by document

### Intel/Gen3

- Gen2 (i830-i865) 3D pipeline is not covered (no driver in either reference tree)
- MS2 vertical line stride offset bit position, the meaning of MS2 bit 31, MS4 bit 8 = 1 and MS3 bit 9 are unverified
- Exact MOD opcode semantics and the precision of EXP/LOG/RCP/RSQ are unverified
- Whether the hardware reads the register number of the OC source in the fix-up MOV is unverified
- Whether the MCHBAR mirror works while the MCHBAR window is disabled is unverified
- S3 immediate layout, load-indirect lengths, palette load, fog/chroma key/4x4 filter details, DIB and zone-init behaviour are unverified
- PGTBL_ER, INSTDONE and IPEIR bit layouts; Gen2 X-tile and 915 Y-tile row counts; upper IIR bits on Gen2 are unverified
- MI_OVERLAY_FLIP / MI_LOAD_SCAN_LINES_INCL / MI_DISPLAY_FLIP operand layouts come from header lengths only
- Tiled pitch chosen by libdrm is not in the reference trees
- GTT/PGTBL_CTL survival across GDRST, MSI on G33/Pineview, guard-band behaviour are unverified
- Nothing has been run on hardware

### Intel/Gen4Gen5

- PIPE_CONTROL instruction-cache invalidate bit on Ironlake: the kernel header and the Gen5 XML disagree
- Maximum vertex buffers/elements not confirmed
- BAR 0 size per chip inferred, not sourced
- Whether RING_WAIT kicks a ring stuck in MI_WAIT_FOR_EVENT is unverified; RC6/power context on 965GM/GM45/ILK not implemented by any reference
- Real timestamp width on hardware (the reference assumes 36 bits)
- Context image layout opaque
- G4X stolen-reserved 'address 1' meaning, and whether ILK uses ELK_STOLEN_RESERVED
- The DRPS start point fmax+fmin-fstart is documented as the reference behaves; its intent is unknown
- Failure modes behind the ILK _3D_CHICKEN2 and MI_MODE VS-timer writes are not given by the sources
- Energy-counter wrap not handled
- The URB_FENCE padding rule is in dwords following the erratum; the reference's byte test never fires; not hardware tested
- EU payload and message formats are deferred to ExecutionUnitIsa.md; ILK HiZ/separate stencil not documented; video decode commands not covered
- Nothing tested on hardware

### Intel/Gen6SandyBridge

- Video (MFX) decode and encode programming: scratch sizes, per-codec field values and command order. Neither tree contains a Sandy Bridge video driver; only the command layouts are documented.
- Media pipeline (MEDIA_VFE_STATE etc.) usage on this generation: layouts only.
- Blorp blit, resolve and stencil kernels, and the driver-supplied GS stream-output kernel: shader programs in src/intel/blorp and src/intel/compiler/elk that were not read.
- Hardware semaphore wait semantics and update-form layout (MI_SEMAPHORE_MBOX); current Linux does not use them.
- Context image content (hardware defined); golden-state field values not explained field by field.
- Threads per EU, PCI 0x010A product class, aperture size range, GGTT PTE bit 3, RING_CTL head-report encoding and wait-kick, RPSTAT1 layout disagreement, DCLK on SNB: all marked unverified.
- Blitter rules come from Ironlake-era descriptions and Mesa's gen4/5 blitter code; Y-tiled blits are not covered.
- Nothing has been checked on real Sandy Bridge hardware.

### Intel/Gen7IvyBridgeHaswell

- Nothing has been checked on real hardware.
- The internal layout of the render logical context image is not documented.
- The meaning of the L3 remap table (GEN7_L3LOG) entries is not in the sources.
- Fault register addresses: the kernel's named constants put the blitter at 0x4294 and video enhancement at 0x4394, but its class-indexed accessor gives the reverse. Which one the hardware uses is unresolved.
- Haswell PPGTT PTE bit 11 is shared by physical address bit 39 and cache-control bit 3; which meaning wins for pages above 512 GiB is unverified.
- Video (MFX) decode/encode sequencing, scratch-buffer sizing, and VEBOX command layouts and state are not covered.
- Haswell OA counter configurations and metric equations are not included (they live in Mesa src/intel/perf data files).
- Bay Trail S0ix save-list registers are mostly opaque. Punit power-well control is left to the display document.
- Blitter XY command layouts are taken from Gen4/Gen5 and are unverified for Gen7.
- Bit-level contents of the HiZ and MCS buffers are not covered, and the format table has no chroma-key column.
- The Haswell resource-streamer programming model is not described.
- The Registers companion's field-grouping script can attach a field to a neighbouring register (documented caveat in that file).
- Hang detection policy, the error-state capture format and the heartbeat mechanism are given only as a register list.

### Intel/Gen8Broadwell

- Display engine (only linked to DisplayLegacy.md)
- How to sequence the MFX video commands, scratch sizes and VECS commands (no reference driver in the trees)
- Blitter XY_* encodings on Gen8 (not in genxml; unverified)
- OA performance counters and the perf interface
- GVT-g hooks
- CSB event bits 5-14 and the EXECLIST_STATUS layout come from the GVT model (unverified)
- Name of golden-state command 0x791b: not in any genxml (unverified)
- Cherryview compute thread limit with 8 EUs per subslice (Mesa assumes 6; unverified)
- GGTT surviving a GT reset and display not affected by GT reset: taken from driver behaviour (unverified)
- Gen8 preemption behaviour on a second ELSP write: taken from driver rules only
- Nothing has been run on real Broadwell or Cherryview hardware
- Commands, Structures and MediaCommands companions: checked in full by script (255 items, 2837 fields, 177 headers and lengths, 0 mismatches)
- Formats: checked in full (207 rows, 0 capability mismatches)
- GoldenState: checked in full (83 rows, 0 real mismatches)
- Registers: all 188 offsets and 227 field bits checked against the kernel headers; one row (IDLE_TIME_MASK under RING_MAX_IDLE) is listed under the alias PWRCTX_MAXCNT in the source; correct but not cross-linked

### Intel/Gen9Skylake

- 2 MiB PPGTT pages on Gen9: the format has them, but the reference never enables them (unverified)
- Field meaning of the MEDIA_POOL_STATE configuration word 0x00777000 (only the effective values per fusing case are known)
- Skylake GT4 PIPE_CONTROL post-sync workaround: marked not implemented in iris; only a CS stall on query writes is known
- Device ID GT-classification discrepancies between Mesa and Linux (0x1913/15/17, 0x192A, 0x593B) are left as documented
- Media capability table and codec per-frame sequences, OA performance counters, GuC submission mode and GVT-g are not covered
- Yf/Ys swizzle tables and HiZ/CCS/MCS bit encodings are not documented by the sources
- Blitter 2D packets are absent from gen90.xml, so they are missing from the Commands companion
- Registers companion Part A is filtered by name prefix and includes some registers inert on Gen9 (offsets in a 20-row sample all matched)
- Nothing was tested on real hardware

### Intel/Gen11IceLake

- Device 0x8A70 is only in the kernel's ID list: its GT level and EU count are unknown
- Which timestamp clock real devices use (CTC vs fixed 13.75 MHz vs Mesa's 12.5 MHz) for the CS TIMESTAMP register is not resolved
- BLIT_CCTL on Gen11 and the less common XY_* blitter fields (clipping, colour key, 8/16 bpp) are unconfirmed (marked unverified in §11.8)
- Hardware-level PCODE spacing requirements and whether the RPS down-timeout event works on Gen11 are not in the sources
- Register reset values and access types are not in the sources
- MG PHY lane programming order, FIA ownership and lane-reversal details, DSI, DSC, HDR planes, gamma LUT, DBUF slice assignment and SAGV/QGV are left to the common display document
- MG PLL spread-spectrum formulas were not carried over (the reference never enables SSC)
- Codec programming beyond the command layouts, and GuC submission on Gen11, are not described
- Nothing was tested on hardware

### Intel/Gen12XeLP

- Aux-table base offsets for VE0 (0x4230), BCS (0x4240) and VD2 (0x4290) on 12.0 are still unverified. Only 0x4240 appears in a source, and that source is the 12.5 genxml. Whether the blitter honours anv's write to the VD0 register is not stated anywhere.
- GT size of Rocket Lake ID 4C80 (in the kernel only, not in Mesa).
- Some context-image register slots are known only by offset.
- RPS limits (RP-state capability decoding, PCODE frequency-table queries) are not transcribed.
- The hardware's built-in allow list for unprivileged LRI register writes is not in either source.
- The CCS data encoding itself (per-block codes, FCV at the bit level) and the media CCS encoding are not in either source tree.
- Registers.md parts 2 and 3 are filtered by name only and still include some fields from other generations.
- Many semantic claims rest on a single driver's behaviour (i915 or Mesa), not on a hardware specification.

### Intel/XeHPG

- Nothing was tested on hardware; everything was checked against the Linux (21eda3ea) and Mesa (3a97c266) source only
- Video-enhance aux table base register 0x4230 is inferred and appears in no source
- DG2 per-unit GT/SoC hardware-error registers are unknown (xe defines them for BMG/PVC only)
- Suspend/resume order is from xe only; i915 was not compared
- GuC flag/KLV numeric values, SLPC parameters and the pcode frequency table are not given
- XY_CTRL_SURF_COPY_BLT and XY_FAST_COPY_BLT are described only from the fields the kernel sets
- Media GuC half of the GuC interrupt registers is from i915 only
- Ray-tracing details listed in Open gaps (BTD buffer size codes, private traversal stack layout, etc.)
- Context image: only the register-state part, with sizes as Linux allocates them
- Video codec programming sequences, OA, PXP, SR-IOV and hwmon are not covered
- MSI vs MSI-X not verified against the PCI capabilities
- Mesa's 'ARL_U[a0..b0]' entries on DG2 workarounds may be an artefact of the database
- i915 stepping conditions in the workaround companion were compiled by hand (only Wa_16014892111 was re-checked here)
- Display (versions 13/14) is deferred to the display document

### Intel/Xe2Xe3

- GuC/HuC/GSC protocols, the display engine, the EU ISA and video codec sequences remain covered only by reference to the other documents.
- Mesa workaround actions are listed by identifier only (companion); what most of them do is not transcribed.
- Surface layout rules beyond the swizzle and mip-tail tables: selection of the mip-tail start level, QPitch, HiZ and MCS sizing.
- Context-based TLB invalidation is enabled by no platform in Linux 7.4-rc7; the platform that will use it is unknown.
- PRL entry size-code semantics, the RESOURCE_BARRIER UAV type and the AMFS bit are undocumented in the sources (marked unverified).
- R_PWR_CLK_STATE dword: 0x41 by the encoding vs 0x47 in a source comment (marked unverified).
- The IP-version-to-platform mapping for 30.03 to 30.05 and media 30.02/35.00 is still marked unverified.
- Nothing has been checked against real hardware.

### Intel/MemoryAndSubmission

- No hardware run confirmed any sequence; everything is from reading i915/xe/mesa
- Sandy Bridge FORCEWAKE 0xa18c masked-write decoding unverified
- Gen 2 hardware reset mechanism unknown (driver has none)
- Execlist SQ depth beyond two elements and CSB wait-detail encoding undocumented
- Several i915/xe ioctl semantics and error codes taken from the uAPI header only (context, mman, query, xe exec/sync/madvise paths not read line by line)
- Registers companion sections for intel_gt_regs.h, i915_reg.h, intel-agp.h, intel_gtt.h, intel_lrc_reg.h are topical subsets (noted in Open gaps); a few registers used in the main doc are absent from the companion (listed in section 1)
- Xe_LP DSS-per-group fallback disagreement between i915 and xe unresolved
- GuC-mediated paths not re-verified (delegated to GuCHuC.md)

### Intel/GuCHuC

- The pre-v70 (v69) GuC interface that i915 still supports is not described.
- SR-IOV PF/VF provisioning, relay messages, memory-based interrupts and VF migration are listed by number only.
- G2G slot layout comes from xe code that is never enabled; whether the firmware accepts it is unverified.
- Context-selective TLB invalidation (type 2) is coded but no platform enables it; behaviour on hardware is unverified.
- Access-counter granularity units are unverified (no driver consumes the event); generic_gt_sysinfo and control_data are known by name only.
- The arguments of SLPC events 1-4 (shutdown, platform info, display mode, flip complete) are unverified; no driver sends them.
- The GuC log event stream is opaque; only the container is described.
- HECI_FWSTS2..6 contents other than FWSTS5 bit 19 are firmware-defined and not in the sources.
- PXP sessions, HDCP, late-binding firmware and the xe_sysctrl mailbox are out of scope.
- Platform names next to IP versions in 16.2 are a reading aid; the drivers key workarounds on IP version only.
- Nothing was checked against real hardware.

### Intel/DisplayLegacy

- (unverified) Which Gen2/Gen3 parts accept the BGRA555 primary format; the reference defines the encoding but no platform offers it
- (unverified) Implemented bit width of the 16-bit timing register fields per platform
- (unverified) Sign encoding of negative pipe CSC pre/post offsets
- Overlay register image, filter coefficients, colour key and gamma (Gen2-Gen4) not transcribed
- Cherryview CGM and sprite CSC coefficient encodings not transcribed
- TV encoder mode tables and TV DAC detection not transcribed
- DVO encoder chips (SiI164, CH7xxx, TFP410, IVCH, NS2501) not covered
- SDVO phase select value 9 meaning, full opcode argument layouts, HDMI audio and TV over SDVO not covered
- VBT MIPI sequence block interpreter, DSI command-mode memory writes and PMIC panel power/backlight not covered
- DP MST, PSR, HD audio codec (ELD, N/CTS) and HDCP not covered
- eDP DPCD backlight not covered
- HDMI 12 bpc on VLV/CHV not offered by the reference
- Gen2 IIR/IMR/IER: the reference uses 32-bit access; whether i830/i845 have more than 16 bits is not stated
- Whether PCH_PORT_HOTPLUG survives HSW/BDW package C8 (the reference re-programs it)
- No sequence has been tried on real hardware

### Intel/DisplaySkylakeAndLater

- The DMC firmware's internal behaviour (event handler programs, what it saves and restores) is not in the sources.
- Multi-tile discrete parts: only tile 0 is described.
- Bspec is not available, so register fields the reference driver does not use are not described.
- Still marked unverified: a separate JSL/EHL DMC firmware file; DMC payload authentication; whether the remapped stride with 90/270 rotation is a hardware requirement; combo PHY procmon fallback rows; CSC offset field encoding; HDCP_REP_CTL M0 select for DDI E before v12; DSI_CMD_RXCTL reads; maximum AUX timeout length; BMG CHICKEN_MISC_2 bit 27 versus bit 0; DC3CO on versions 12-13; hot-plug wake from runtime D3; BMG-class scanline offset.
- LSPCON vendors other than MCA and Parade, and AVI read-back, are not covered.
- PllTables LT PHY states were compared only by eye (the automatic comparison could not parse their address layout); C10, C20 and Snps states matched the source automatically.
- Not every paragraph of 12.4 (MG/Dekel PLL arithmetic), 12.13 colour and 12.14 HDCP was re-checked line by line; spot checks there found no errors.
- Nothing has been tested on hardware.

### Intel/ExecutionUnitIsa

- Instruction semantics of SAD2/SADA2/SMOV/DIM/MADM/SRND/MULLH and the DPAS sub-byte modes, and integer division by zero, come from public descriptions, not from the sources.
- JMPI unit and base after Gen5; CALL/CALLA/RET/BRD/BRC/GOTO/JOIN operand details (no reference compiler emits them).
- Gen12.5 long-pipe SWSB code: Mesa's encoder writes 0x20+d but its decoder reads 0x50+d.
- SYNC fence and host behaviour; the register form of the Gen9-11 SENDS extended descriptor (SFID and EOT bits); the Gen9-11 non-split SEND ex_desc bits that overlap the source 0 region.
- Xe3 gather-send s0 list format; sr0.0/sr0.1 layout; FFTID width; Xe3 register count; a0 width before Gen8; tm0 width; size of s0.
- LSC: compare-exchange operand order; TGM U/V/R offset fields and offset-scale codes of the Xe3P 64-bit descriptor; the full 2D block field list.
- Gen4-7 4x2/vec4 kernels: URB block write headers, FF_SYNC, per-stage payloads in detail, and payloads of the Gen4/5 clip, strips-and-fans and Gen6 transform-feedback kernels.
- Xe2 fragment per-polygon W-coefficient doublewords and the multi-polygon layout beyond the first polygon.
- Mesh-pipeline workarounds Wa_16020916187 and Wa_18019110168; the full condition of Wa_16012383669.
- Xe3P is a preview encoding taken only from the encoder tables; nothing has been run on hardware.

### AMD/R300

- CP DMA copy registers 0x0720-0x0728 and flag bits 31/30 are unnamed in the sources (unverified).
- Register 0x20C8 written at the end of the R500 ring start has no name or stated purpose.
- GA_US_VECTOR_INDEX index width above 8 bits is unverified.
- Vertex input vector numbering in TCL-bypass mode (11.2) was not re-checked.
- CND/CMP operand order, R500 sin/cos input scaling, R500 inline-constant format, and the order of the R500 loop integer-constant fields are unverified.
- Mirror-once texture wrap codes 3/5/7 are inferred.
- Display watermark arithmetic, power-management misc steps and AGP mode negotiation are not transcribed.
- Legacy COMBIOS parsing and the legacy CRTC/PLL mode-set are deferred to DisplayCore.md/AtomBios.md.
- Marketing names are from general knowledge.
- Sections 11.12-11.18 (textures, render targets, blending, MSAA, HyperZ, queries, layout) were only spot-checked: register offsets were verified by script, but field-level encodings were not all verified.
- R300.KernelRegisters.md shows R300_MC_IND_ADDR_MASK=0x3f as radeon_reg.h defines it (faithful to the source); the R420 index really uses bits 6:0, as stated in R300.md and in the r420d.h row.
- Nothing was tested on hardware.

### AMD/R600R700

- Dynamic power management is not covered: RV6xx/RS780/R7xx DPM state programming and how the SMC state table is filled from the BIOS PowerPlay tables (r600_dpm.c, rv6xx_dpm.c, rv770_dpm.c, rv730_dpm.c, rv740_dpm.c, rs780_dpm.c were not read). Register names are in the companion; the procedures are not.
- The mapping from API pixel and vertex formats to FORMAT/DATA_FORMAT/COMP_SWAP/NUMBER_TYPE codes and swizzles is not reproduced. The hardware codes are in StateRegisters.md.
- Display engine (CRTC, PLL, encoders, cursor, LUT) is deferred to DisplayCore.md and AtomBios.md.
- UVD decode message protocol is deferred to VideoCodecs.md. Why UVD 1.0 window 0 starts 128 bytes into the image is unverified.
- Whether Mesa's divisor of 4 for stack entries is exact on the chips with 8 elements per entry is unverified.
- Loop-constant field split, the DX9 constant-file split between stages, and the fetch-shader buffer-id to resource-slot mapping are inferred (marked unverified).
- Which chips need MM_INDEX/MM_DATA for high register offsets (depends on BAR 2 size) is unverified.
- The reading of MMIO 0x4088 as PCIe Link Control 2 is inferred.
- The kernel safe-register list for user streams (reg_srcs/r600) is not reproduced.
- The meaning of the golden values, CP_DEBUG bits 27/28, the ME_INITIALIZE words, the HDP slot registers at 0x2C14 and register 0x541C is undocumented in the sources.
- Nothing has been tested on hardware.

### AMD/EvergreenNorthernIslands

- Evergreen non-VM command-stream checker (per-register track rules, surface size checks) not transcribed
- CONSTANT_FILL DMA packet fill value/count fields and tiled DMA copy parameter dwords not given by sources (unverified)
- DPM state-table population rules for BTC, NI (CAC/power tune, SPLL, MC arbiter), Sumo and Trinity, ULV and fan control not described
- Tessellation set-up beyond start state, GDS atomics/append counters, stream-out, queries and predication not re-read in Mesa
- DCE6 watermark/line-buffer code used by Aruba not described here
- HDMI AVI infoframe packing and ACR CTS/N computation not re-read
- Resource slot 992 for vertex buffers is Mesa layout, unverified as hardware requirement
- Cayman CP_DMA, ME_WRITE and WRITE_DATA never emitted by radeon; behaviour from field definitions only
- MC sequencer training timeout is ignored by the driver; hardware consequence unknown
- Cayman compute rings 1/2 unused by radeon
- Nothing verified on real hardware

### AMD/RadeonKmsCore

- COMBIOS and ATOM data-table layouts and ATOM command-table argument structures are not reproduced (deferred to AtomBios.md)
- Legacy TV-out, the legacy encoder step details and some legacy CRTC tiling, interlace and sync-offset arithmetic are only summarized
- Hardware I2C prescale formulas and the DDC pin mapping for R100-R500 are not covered
- PLL flag selection per chip and encoder, and the DCE4+ spread-spectrum formulas, are only summarized
- UVD clock and power gating for 2.2 to 4.2 are not covered. The UVD cache-window register range differs between driver headers for the same generations (unverified)
- The purpose of register 0x6940, written by the DCE5+ LUT load, is unverified
- The INFO READ_REG whitelist per family is not reproduced
- HDMI audio and infoframes, AGP and its quirks, ACPI/ATPX/ATIF, DP MST, backlight and connector detection are not covered
- Family-specific parts (GART, IRQ registers, CP packets, MC, DPM, thermal) are deferred to the family documents and were not checked here
- Mesa's radeon winsys was not read
- Companion tables were checked by script against the headers: PciIds all 699 entries match drm_pciids.h; Registers has 1496 rows, all but 4 exactly matching (the 4 are header names whose leading whitespace or tab was parsed differently); LegacyRegisters has 3516 rows, 2 differing only in whitespace; Uapi struct layouts and constants match. The header counts match the stated entry counts to within one define per header (an include guard)

### AMD/SouthernSeaIslands

- DPM table computation (si_dpm/ci_dpm/kv_dpm state, MC, arbiter, CAC, fan and power-containment tables) is still not described; only the protocol, the start-up order, the table layouts and the clock-cap quirks are given
- Whether the GFX6 CP microcode accepts INDIRECT_BUFFER 0x3F and Mesa's 0x33 (radeon uses 0x32/0x31) is unverified
- How amdgpu wraps BACO in a reset (PowerPlay call path) was not followed; only the register tables are documented
- FMASK/HTILE/CMASK layout, PRT padding and 96-bit pitch of the address library
- GFX6 DMA tiled-copy tiling words and SDMA T2T/SOA copies; widths of the SDMA tiling-info word not stated
- Stream-out, queries, HiZ/HiS and fast-clear sequences
- Display watermarks (in DisplayCore.md)
- Which GFX7 graphics power-gating flags current kernels set per APU
- The GFX7 link-control-2 restore form (forces Enter Compliance/Transmit Margin to all ones) is a source oddity, not checked on hardware
- P8_16x16_8x16 pipe equation with two bits
- The address computation of 9.8 to 9.10 was transcribed, not tested; nothing was tested on hardware
- Marketing names in section 1 are unverified

### AMD/VolcanicIslandsPolaris

- Meaning of CP_HQD_DEQUEUE_REQUEST value 1 (the driver only writes 2)
- Which hang the SDMA NOP before every FENCE/POLL_REGMEM avoids
- Whether 256-dword padding of PM4 submissions is a hardware need or a driver convention
- UNMAP_QUEUES action values other than 1
- SET_UCONFIG_REG_INDEX selectors, multi-draw indirect layouts, DCC descriptor words
- Source 178 as the KIQ fence interrupt is inferred from handler registration
- RLC_PG_CNTL bit-to-feature mapping and the SMU messages for power gating
- SQIND_WAVE_SGPRS_OFFSET 0x200 taken from a later family's header
- Topaz SDMA 2.4 / GMC 7.4 / Iceland IH only compared in outline
- SR-IOV host side and full mailbox state machine not examined; the HDP_NONSURFACE values are flagged by the driver itself
- Descriptor encoding rules, barrier rules, KFD queues, thread trace/SPM procedures not transcribed
- Mesa workaround column for some flags (TC-compat HTILE Z-clear, streamout VGT hang, async compute, unpacked D16) still summarised (unverified)
- BAR index and resizable-BAR remark, product names and DCE versions noted as unverified

### AMD/Vega

- GC 9.4.3/9.4.4/9.5.0 (MI300) partitions and per-XCC access not covered
- Aldebaran MMHUB 1.7, UMC 6.7 RAS, XGMI 6.1, SMU 13.0.2, SQ watchdog status decoding
- Arcturus RAS (gfx_v9_4) counters
- Renoir/Green Sardine IP versions other than GC/SDMA/MP come from the discovery table; OSSSYS 4.3.0 and NBIO 7.0.x stay inferred (unverified)
- DCC/HTILE/CMASK/FMASK addressing equations and bit-level swizzle equation tables only in outline
- Cleaner shader binary (90 dwords) and EDC/GPR init shaders not reproduced (code blobs); their behaviour undocumented
- PTE bit 52 meaning on GC 9
- SR-IOV: MMSCH 1.0 init table, PSP register-programming IDs for IH, exact RLCG-protected register list; which registers a hypervisor traps
- NBIO 7.4.0/7.4.1 init details beyond AmdgpuCore.md
- UMC 6.x RAS register lists and error counting
- GPU clock read path on APUs with GFXOFF
- ISP 2.0 block on Raven-family APUs
- GFXOFF on Vega 10/20/Arcturus SMU firmware (unverified)
- Nothing checked on hardware

### AMD/Navi1x

- SMU 11 messages, feature bits, tables, fan control and BACO for Navi1x are not covered
- RLC backdoor autoload and the contents of the save/restore list
- VCN 2.0, JPEG 2.0 and DCN 2.0 register values are deferred to other documents
- SR-IOV mailbox and the RLC-guarded write protocol
- KFD/CWSR area sizes and trap-handler setup
- Addrlib swizzle equations, DCC/HTILE layouts and modifiers
- Programming rules for streamout, queries, performance counters and binning
- MMHUB 2.0 power gating and HDP memory power, step by step
- Minor IP revisions marked 'x', and the MP/NBIO revisions for Navi 12/14 (unverified)
- Numeric scan-converter and packer counts per chip (the formula is confirmed, the values are not)
- Display pipe counts per chip (unverified)
- Applicability of ATHUB clock gating to the Navi 12 revision (unverified)
- CONTEXT_CONTROL bit 1 vs bit 16 assignment (unverified)
- Bit positions of the multi-draw indirect flags (unverified)
- Nothing was tested on hardware
- Companion checks: the Registers.md count matches (1915 registers in the JSON, all present; 1931 rows because some registers appear more than once) and 40 random rows match field for field; KernelRegisters had 61 random rows checked across 5 blocks, plus a full match for ATHUB; GoldenRegisters was checked in full (all 16 tables, including the SPM tables in their compact form); for Structures, 505 MQD dword offsets and 120/128 PM4 opcodes were checked (the 8 missing entries are register-range constants, not opcodes); the SDMA packet bitfields were not checked row by row

### AMD/Navi2x

- Which chips report HDP 5.2.1 rather than 5.2.0
- Which UTCL2 harvest register location (0x0A560 or 0x0A568) Van Gogh actually decodes
- Graphics-core, SDMA and firmware sides of S0ix were not traced
- Per-chip minor IP versions and SDMA instance counts for Navi 22/23/24 were not read from a discovery dump; segment bases of Navi 22, GC 10.3.6 and GC 10.3.7; the GOLDEN_TSC MMIO address on GC 10.3.6
- NBIO 7.x (APU) sequences; MMHUB 2.4 differences; MMHUB client-ID lists for Navi 24 writes and the MMHUB 2.4 APUs
- Whether writing the CAM on the APUs is safe; the RLC-busy bit used by soft reset on GC 10.3.7; the power-brake disable sequence
- RT A16 operand layout, the name of descriptor bit 127, hardware NaN and watertightness rules; the VRS 2-bit HTILE encoding and saturate-combiner semantics
- SMU/PSP message maps, UMC ECC, DCN/VCN register programming, KFD/CWSR and SR-IOV are out of scope or covered elsewhere
- Navi2x.Packets.md: PM4 opcodes, SDMA opcodes and MQD sizes were checked automatically; per-field packet layouts were not checked

### AMD/Navi3x

- PCI device IDs not in the source trees; Hawk Point 1/2 to GC revision mapping and the LLVM target of GC 11.5.4 unverified
- Which GC revisions carry NBIO 7.11.4 / 7.11.5 not stated in the sources; reset-default CP doorbell routing on NBIO 7.7 / 7.11.0-7.11.3 assumed, not checked
- Hardware meaning of S2A AWID values, RANGE_SIZE 0 in the CP entries, and the IMU RLC RAM address flags not documented
- TCP harvest no-op: whether harvested APUs need it is unknown
- Hardware cause of the GFX11 export-conflict bug not described (only the driver rule)
- Per-chip DCN versions not listed (come from IP discovery)
- Nothing checked on hardware

### AMD/Navi4x

- The Navi 44 PCI device ids and the full Navi 4x board list are not in either tree. The pairing of Navi 44 with MP 14.0.2 and Navi 48 with 14.0.3 is inferred from the kicker table (unverified).
- Segment bases other than the first two GC segments must come from the IP discovery table; the tree has no static table for this generation.
- No cleaner shader binary exists for GFX12, so what RUN_CLEANER_SHADER runs is unknown. The SET_Q_PREEMPTION_MODE layout is known only from GFX11.
- Not covered: UMC 8.14, RAS, SR-IOV virtual-function paths, DF.
- SMU 14.0.2/14.0.3, DCN 4.0.1 and VCN 5.0.0 internals are left to the shared documents.
- GC 12.1.0 has only a summary: PSP/SMU 15.0.8, MMHUB 4.2.0, NPS, UALink/XGMI, SDMA/LSDMA 7.1 and register offsets are not transcribed. GFX13 is documented only on the Mesa side.
- Not covered: performance counters, thread trace and SPM for GFX12, and the per-format capability rules.
- The mip-tail rules and the Swizzle companion come from addrlib and were not re-derived in this pass.
- In the Structures companion, the PM4, SDMA-packet and MES-message tables were only spot-checked; the MQD tables were checked fully by script.
- Nothing was tested on hardware.

### AMD/AmdgpuCore

- Whether each hub really decodes every DMA-mask bit is not stated in the sources (the driver values are confirmed)
- RCC_HW_DEBUG field layout on a VF is unknown; the driver uses the whole register as MiB
- Meaning of the GC12 PTE bit 57 ('G'), and the hardware meaning of bit 58 on GC 12.0 (NOALLOC vs DCC), are not stated
- SET_HW_RESOURCES_1 fields that the driver leaves unfilled are unknown
- GFX9 PTE 'T' bit at 52 vs PRT at 51 conflict (the code is followed)
- PRT page behaviour (reads zero, writes dropped) is untested intent
- The KFD (compute) ioctl interface is not covered
- When the gc_11_7 _mes_2_l/_mes_2_p firmware variants are used is not stated
- The long generated-list lines in Packets.md/IpBlocks.md/Uapi.md headers exceed 140 columns (generated content, left as is)
- Nothing has been tested on hardware

### AMD/FirmwarePspSmu

- Per-chip SMU table layouts (power-play, metrics, overdrive, activity monitor) are not documented and need a generated companion from pm/swsmu/inc/pmfw_if.
- The overdrive and custom-workload coefficient sequences of each swsmu back end are only summarised. The DPM, power-limit and PCIe argument layouts were checked for the SMU 11, 13 and 14 common code, not for every chip-specific override.
- Vega 12/20 and Raven powerplay start sequences are only summarised, as are SMU 10 table IDs.
- SI and KV legacy DPM is covered only by a link to SouthernSeaIslands.md.
- Register-level clock- and power-gating sequences are left to the family documents.
- The v13 and v13.0.4 SPL stage receives the KDB descriptor. This is a source observation; which image the firmware expects is unconfirmed.
- The SMU 7 UcodeLoadStatus offsets are computed from the structure layouts; two independent computations agree, but they are not read from a constant.
- CG_FDO_CTRL1 bits 31:24 on THM 9.0 and 11.0.2 have no known meaning.
- Nothing has been checked on hardware.

### AMD/AtomBios

- PCI/SYSIO port modes, REPEAT, SAVE_REG and RESTORE_REG are not implemented in either reference interpreter; their semantics are unknown
- IIO write-index mask (0xFF vs 0x7F): which behaviour shipping images need is unverified
- Whether radeon-era images use opcodes 121-126; what amdgpu-era images expect from the PLL/MC operand spaces
- Internal behaviour of individual command tables (opaque firmware)
- SupportedDevicesInfo output discovery, TV/multimedia tables, radeon connector quirks
- Pre-PPLib V2/V3 numbering: format revision (radeon) vs content revision (header comments)
- DC's use of dce_info, lcd_info, connector caps records and PHY tuning tables; call protocols of DC-only command tables
- No disabled-ROM read on NV/SOC15/SOC21; APUs and some SMUIO versions have no ROM port
- Units of AUX ucDelay and HW I2C speed; what the AUX table does with a wrong ucHPD_ID
- firmware_info 3.5 reserves the boot-clock dwords that amdgpu still passes to ASIC_Init
- amdgpu FB scratch is not serialised across AUX/I2C channels; impact unverified
- Identity of the device behind the Polaris10 board I2C quirk; ASIC_ProfilingInfo and multimedia_info meaning; which R4xx/R5xx boards carry ATOM images; impact of the lost DIG 1.1 link-rate bit
- No real-hardware testing of anything in the documents

### AMD/DisplayCore

- IP discovery version reported by GC 11.0.3 parts (fallback maps to DCN 3.2) unverified
- Meaning of OTG_DISABLE_POINT_CNTL = 2 not in sources
- Firmware-side REGION6 base (0xC0000000 defined but unused by the driver) unverified
- HDMI FRL DSC PPS transport (EMP) unverified; HPO DP/FRL encoder sequences, DWB, shaper/3D LUT, PSR/Replay/IPS payload semantics, FAMS/SubVP, USB4 DPIA only summarised
- AUX_SW_DONE_MASK polarity unconfirmed (driver polls)
- CURSOR0_CHUNK_HDL_ADJUST unit not given in sources
- Per-field register access types are inferred from names
- DML bandwidth/watermark formulas not reproduced
- DCN 6.0 out of scope beyond identification
- Nothing tested on hardware

### AMD/VideoCodecs

- MMSCH table contents are given for VCN 4.0 only; UVD7/VCE4, VCN 2.x, 3.0, 4.0.3 and 5.0.1 entries and the JPEG header entries are not listed
- VCN 4.0.3/5.0.1 ring-reset hooks and the 4.0.5/5.x sequences were read only for their differences
- Register 0x3D49 (UVD 3.1/4.2 stop) has no name in any source
- UVD_POWER_STATUS states 2/3, the UVD_STATUS idle mask outside VCN 2.0, firmware behaviour on an unknown encoder interface version, and duplicate DPG SRAM entries remain unverified
- JPEG 2.5/3.0/4.0.5/5.x SR-IOV doorbells not checked
- VCN 2.6 register headers are not tabulated separately in the Registers companion
- The HEVC 10-bit and AV1 context-size formulas and per-generation encoder surface alignments are not reproduced
- Companion spot-checks: Registers 72 rows (0 errors); DecodeMessages 45 offsets plus all struct sizes compiled against Mesa (0 errors); EncodeCommands 8 identifiers plus 3 packet layouts (0 errors); SharedMemory 9 struct sizes plus 10 offsets compiled against the kernel header (0 errors). These were samples, not row-by-row comparisons
- Nothing was tested on hardware

### AMD/GcnShaderIsa

- Field widths taken only from ACO shift amounts: GFX12 SMEM cpol/opcode, GFX12 VBUFFER rsrc width and typed-opcode bit 21, MUBUF opcode bit 25 on GFX10, VOP3P opcode width on GFX10+
- GFX10 VINTRP-to-VOP3 offset 0x270 is confirmed only by ACO (Linux confirms GFX9)
- LDS_DIRECT operand 254 on GFX10 not confirmed
- ds_swizzle FFT mode encoding; meaning of GFX12 atomic th bit 2
- VOPD bank/parity rules beyond the vdstY encoding; packed 16-bit inline constants on GFX11+
- Why FLAT_SCRATCH_HI[31:16] is set to all ones; M0 and other register state at wave launch; whether PGM_HI is used for stages RADV does not write
- Whether GFX12 NGG has a second primitive-export dword
- SQ interrupt layout not checked for GFX10 or GFX12.1; SQ_CMD layout only from GFX9; GFX12.1 apertures not checked
- GFX11.7 product mapping, GFX13 and CDNA are out of scope
- Nothing has been checked on hardware; no encoder exists in TheoryCraftOS

### Nvidia/NV30NV40

- Nothing has been tested on hardware; all content comes from Linux nouveau and Mesa sources.
- Meaning of PFB 0x100210 bit 31 (written before memory probing), 0x001850, 0x001700-0x00170c, 0x600808 bits other than 16, 0x600830/834, CR1C bit 5 and CR17 bit 7.
- Which depth format each Rankine ZCOMP value actually selects (the driver's labels look swapped).
- Curie instance memory across suspend: the NV40 instmem code has no save hook.
- Fragment-program field widths (destination scale, address index), precision value 3, the perspective-disable and texture-expand bits, and the Rankine VP word 3 bit 11.
- Encoding of the raw C51 arbitration values; C51/C61 RAM type; NV45 vertex-unit count; identity of chipset 0x48.
- TV encoder (PTV/CTV), MPEG command-stream format, PVIDEO on Curie chips after NV40, fan tachometer, clock/power gating.
- ContextNV40 companion spot-checked only in part: the first NV40 image rows and the vertex-unit counts against ctxnv40.c. Generated image sizes and program word counts for the other chips were not re-derived.
- Methods2D companion: only the M2MF rows were spot-checked; the 2D object rows were not checked row by row.

### Nvidia/NV50Tesla

- Memory reclocking (ramnv50 HWSQ scripts, ramgt215 PMU MEMX scripts and training) and MCP77/79 clock code are not documented.
- GOB/byte layout inside a tile and the bank-swizzle effect of kinds are not in the sources; software de-tiling cannot be written from them.
- Many UNKnnnn registers and methods are known only by the values drivers write (0x250c, UNK0FDC, UNK19C0, UNK02A0, UNK0290, UNK0384, falcon 0x010/0x01c, xtensa regs).
- Meaning of ctxprog flags UNK01/03/0B/1D/20. WAIT semantics are inferred from use. The purpose of the 0x400-word context pad is unknown.
- VP2/VP3/VP4 video decode method interfaces, PCRYPT/SEC methods, and PMU process message formats are not documented.
- Whether 0x640 exists on GT215/MCP89 and whether their hardware thermal alarm interrupt works is unverified.
- That the compute class executes from the 3D FP code segment is inferred from Mesa. The meanings of TIC word 3 0x20000000 and word 6 values are unknown.
- IB entry bit 9 and USERD 0x48 meanings are unverified. The PCI device ID to chip ranges are unverified (BOOT_0 is authoritative).
- Whole-GPU reset, suspend/resume, runtime power gating and PCOUNTER are not covered. Nothing was tested on hardware.
- Context companion was spot-checked against ctxnv50.c (generator structure) rather than mechanically compared line by line.

### Nvidia/NVC0Fermi

- Video decode engines (MSVLD/MSPDEC/MSPPP): NVIDIA firmware and the 0x90b1/0x90b2/0x90b3 command interface are not in the sources.
- NVIDIA's own CE firmware is not available, so the cl90b5 method layout cannot be used. The built-in firmware's tiled-address formula and TILE_MODE bits 11:8 are known only from its code.
- PMC non-stall tree (0x104/0x644) bit assignment is undocumented.
- Trap 0x407020 (SKED names) presence on Fermi is unverified. PFFB/PBFB status registers and PCOUNTER are undocumented.
- MME BFE/LOAD_SET_MADDR semantics come from Mesa's simulator only; the instruction RAM size is unknown.
- GDDR5 training tables, MEMX scripts and INFO_TRAIN on Fermi are not reproduced. The mixed-memory upper offset follows nouveau's layout only.
- GF117 has no PMU support in the sources.
- Alpha/beta tables are missing TPC counts 3,5,6,9,10,12,13.
- FermiZS depth GOB layout is not described.
- The PCI ID to chip column is by ID range (marked unverified). Fermi-range IDs not listed belong to GT218/GK208.
- MethodsOther.md line 4 (the generated header) is 150 columns wide.
- Not checked in this pass: FECS firmware internals in 8.4 beyond the command dispatcher, the display summary (section 12), and the 9.8 training arrays.
- Nothing was checked on real hardware.

### Nvidia/NVE0Kepler

- GDDR5/DDR3 reclock: only an outline is given. The conditional ramcfg and timing steps and the meaning of the 0x10f2xx-0x10f8xx fields are not reproduced.
- Command and firmware interfaces of the video engines (MSVLD/MSPDEC/MSPPP/MSENC) are not in the sources. MSENC is not driven by the reference.
- The internal FECS/GPCCS context layout and the NVIDIA firmware's header words 0x1c-0x2c and 0xf4/0xf8 are unverified.
- Unverified register meanings: MC_UNK260, PCI 0x41c bits 6:5, PBDMA +0x12c/+0x13c, PTIMER 0x009220, the IFB fault touch of 0x001718, context pointer bit 2, and the gk104 RAM-init registers and rammap script-pointer guesses.
- The TSG runlist entry timeslice encoding is unverified.
- PCIe speed-change timing and retraining waits are unverified.
- The semantics of SET_CWD_REF_COUNTER and of SET_SPA_VERSION relative to the SM model are unverified.
- The payload meaning of the HDMI registers 0x690080 and 0x6900c0/0x6900cc is unverified.
- ACQ_GEQ wrap-around and the exact ACQ_AND condition are unverified.
- The upper limit of the PTE tag field (bit 60) is unverified.
- How the page pool, bundle and attribute buffer sizes are derived from the hardware is unverified; the doc gives only the reference values.
- Thermal interrupts and hardware slowdown are not documented; the reference polls instead.
- NVIDIA's Kepler PMU firmware interface is not documented; nouveau's own PMU program is required for MEMX.
- The PCI ID to chip mapping in PciIds is inferred and marked unverified. All 121 device rows and 17 subsystem rows match the Linux table exactly.
- Whether busy channels resume exactly after suspend, and whether the global buffers need more than the mmio lists, is unverified.
- The KEPLER_C class and GK20A are out of scope.

### Nvidia/MaxwellPascal

- Pascal PCI ID-to-chip mapping is inferred from ID ranges (unverified); product names in 1.1 unverified
- No firmware for NVDEC/NVENC or dGPU PMU (clocks, power, Pascal tag RAM); Pascal compression tag RAM set-up unknown
- Pascal replayable fault buffer entry layout not decoded
- GM200..GP108 clock/voltage control not covered; thermal alarm thresholds never programmed by nouveau
- Unexplained registers and values: 0x000260, GP100 0x1fac80/0x10ecc0/0x9a065c/0x9a0584/0x9a0160, PBDMA 0x80600008, RAMFC 0xf8/0xfc, ring writes, GP10B 0x009080, context pointer bit 2, PTE v1 bit 60 hardware meaning, PTE v2 bit 4 and tag width
- GP102+ 0x100-byte sub-WPR reserve, SEC2 v1 extra message words, unload success value 0x1d unexplained
- flcn_bl_dmem_desc_v2 argc/argv for SEC2 v1; GM200 devinit args slots +0x08/+0x10
- NVIDIA SM numbering on GM200+; QMD 0.6 vs 1.7 acceptance; hardware texture size limits; SET_PRIV_REG/FECS protocol
- Falcon CPUCTL bit 6 alias condition; which chips report PTOP 0x0f / IOCTRL
- Display register and default details beyond nouveau's paths (GP102 channel registers only partly checked)
- Not tested on real hardware

### Nvidia/TuringAndLater

- TU102 MMU engine IDs 8 and 9 (perf versus IFB) conflict between dev_fault.h and nouveau
- Fault buffer index-to-role mapping, info0 bits above 7, and whether VALID must be cleared are unverified
- The meaning of the 0x1fac80/0x1facc4/0x1facc8/0x1faccc copies is unverified
- The names and meaning of individual non-GSP GR bring-up writes (0x419bd8, 0x4188a4, 0x40a790, per-TPC values) are unverified
- The meaning of RAMFC constants, the TSG entry word, 0xb65000, Ampere runlist +0x094/+0x300, runlist INTR bits 8/9, and PBDMA +0x0ac bits 17:16 is unverified
- BAR2 bit 30 semantics and the runlist base target encoding are unverified
- GOB arrangement for FermiZS and BlackwellZ24, x ordering of GOBs inside a block when x_log2 > 0, and the 4x4 sample layout are unknown
- No reclocking or power management without GSP-RM. Non-GSP Turing suspend beyond instance memory is unverified
- SET_TEXTURE_HEADER_VERSION value mapping, PS watermark effects, and CHECK_SPH_VERSION 3 versus SPH v4 are unverified
- Blackwell host class headers in Mesa are partial; NVENC/NVJPG/OFA methods and NVDEC picture structures are not covered
- Companions were spot-checked (about 65 rows; entry counts match for kinds 243, formats 228, texture-header and QMD field counts) and none needed edits. Commands and Registers were sampled, not exhaustively compared

### Nvidia/GspRm

- Log-buffer record format (LOGINIT/LOGINTR/LOGRM) needs NVIDIA's decoder; not in the sources
- Whether GSP-RM expects the shared queue pointers reset on resume, and whether it ignores the libos address on Turing-Ada resume, is only inferred from nouveau
- The reason for the 200 ms delay before UNLOADING_GUEST_DRIVER on suspend is unknown (empirical in nouveau)
- Low bits of the display RAMHT context value remain unverified
- GH100/Blackwell suspend/resume: only nouveau implements it; nova does not
- Fault buffer servicing (MMU_FAULT_QUEUED), NVLink, MIG, vGPU, confidential computing, perf counters out of scope
- Sections 14 (interrupt/event table) and 12.2/12.4 display control numbers were spot-checked only via the Functions/Constants companions, not re-derived line by line from disp.c

### Nvidia/Falcon

- Falcon ISA (fuc0..fuc6) and the RISC-V Peregrine core are not described (envyas tables are not in the reference trees)
- Meanings of the magic registers 0x090 bit 16, 0x0a4 bit 3, 0x0dc, 0x240, 0x618, PMU 0xe00..0xe10/0x200/0x20c/0x480, MC 0x000260, and BCR_CTRL bits 0x111 are unknown
- IMEMC bits 25/31, DMATRFCMD bit 16, and DMACTL bits 6:3/7 are known only by name
- BROM_MOD_SEL AES mode (0) is never used, so it is untested
- SEC2 v1 BOOTSTRAP_FALCON extra fields and the extra bytes of the GA102 SEC2 init message have no known meaning
- ACR descriptor mmu_mem_range, wpr_offset and vpr_desc semantics are unknown
- Required WPR header order (RTOS first or not) is not stated by the sources
- PGOB and GK20A DVFS register meanings are unknown; only the sequences are documented
- The FSP boot-complete THERM scratch register is named only through the GH100 open headers; the COT payload is left to GspRm.md
- NVDEC/NVENC decode firmware and protocols are not covered
- Mesa VUC loading (13.1) and the MC enable-bit table (section 4) were not re-checked in this pass
- Nothing is hardware-tested

### Nvidia/VideoBios

- Nothing was checked against hardware. The only sources are Linux nouveau and nova-core at 21eda3ea; Mesa has no VBIOS code.
- DCB above 4.1 is undescribed; the CCB 4.2+ entry format is only assumed to be PMGR. XPIO usage is unknown.
- PLL types 0x03 and 0x40-0x42 are unidentified. The BMP 5.24+ PLL table shape is the reference's assumption.
- The PRAMIN fall-back address is unverified.
- The NV04-NV4x PLL register sequences and the NV04-NV2x memory sizing are only summarised. They are delegated to NV30NV40.md, which this check did not verify.
- Not understood: IED byte +4, the bits of the MXM flag bytes, connector DI/SR, the macro-index and function tables, the TMDS table's empty scripts, and the meaning of the NV17 HWSQ words.
- TMDS v2.0 and the NV28 'pidt' table are not handled.
- FWSEC: the v2 DMEM-offset disagreement between nouveau and nova; when the 0x45 debug image is needed; the SB command arguments; app type 0x05; the GH100+ FSP path.
- Many rammap/ramcfg/timing fields are unnamed. The power budget unit is assumed to be microwatts. The P0260 register meanings are unknown.
- Probable reference bugs are flagged, not copied: ZM_REG_INDIRECT; I2C_IF address and its truncated error; the devinit IED link value; head -1 port access before NV50; the CONDITION_TIME 2 s cap.
- PerfTables: spot-checked only (P token, perf header, volt, therm, cstep, boost, vpstate, power budget, ramcfg/M0203). The vmap formulas, iccsense, P0260, rammap and timing field lists and the GK104 training upload were not re-derived.
- Not every row of the InitOpcodes companion was checked one by one. Its opcode list matches the reference dispatch table (68 opcodes), and about 40 opcodes were checked.

### Nvidia/DisplayEvo

- Meaning of 0x610078 and 0x64000c in the NVDisplay init sequences
- NV04 third I2C port CR50/CR51 known only from the DCB
- Whether NV50 fini must also clear the interrupt enable registers
- NV17 TEST_CONTROL bits 28:26 per-channel assignment
- Field breakdown of HEAD_SET_CONTROL constant 0x31ec6000 (cl907d.h defines only bit 0)
- Meaning of CHAN_CTRL bit 12 set when stopping EVO non-core channels
- G94 workaround: meaning of 0x614300 bits 17:16 and 25:24 and the 0xe840 bit; meaning of 0x1f000000 in the G84-GF116 HDMI control
- GF100 ctxdma flags5 'unknown' field value 2
- GM200 output routing register indexing and readback location
- DP watermark formula (the source calls it approximate) and the SST watermark 'increased' trigger/limit semantics
- ANX9805 training status register
- Meaning of the NV50 GPIO reset bits at 0xe100/0xe28c
- NV04 cursor address bit layout in CR2F/CR30/CR31
- No class headers in the source for c57a/c57b, c67a/c67b, ca7a/ca7b; clc97b.h holds only the push header format
- Companion: all 347 method rows match header offsets and strides by script, but field encodings were checked by hand only for a sample
- Not covered in detail: GSP-RM display RPCs, TV encoders, CRC capture, writeback, DSC, HDMI FRL, VRR; nothing tested on hardware

### Nvidia/MemoryAndFifo

- Meaning of init/RAMFC constants: NV50 0x00250c, GF100 0x002204/0x002a04, RAMFC 0x30/0x84/0x94/0xf8, NV44 0x100850/0x10082c, NV40 0x10033c, PBDMA 0x04012c/0x04013c, TU102 0xb65000.
- NV40 0x002230 = 1 on chipsets 0x47/0x49/0x4b is copied, not understood.
- What the hardware does with the RAMHT placeholder instance 0x40 for software objects.
- GF100 DMA-object word 5 field; the real GF119 display DMA object for non-VRAM targets.
- The NV50 engine-context record: the meaning of 0x00190000, and whether word 3 should carry the start's upper bits.
- The NV50/G84 instance-block offsets are derived from the allocation order, not stated in the sources.
- What each MCP77-MCP89 NISO poller does.
- The hardware meaning of PTE bit 60 in GM20x 64 KiB compression.
- TU102: how the invalidate PDB aperture is conveyed. The 0x002b00 runlist base, the 0x003200 CTXSW info and the fault-buffer field layouts are assumed equal to the GA100/GV100 hwref.
- Fault-buffer entry: only nouveau-decoded fields are known; the instance low bits other than the aperture at 9:8 are not.
- GPFIFO FETCH_CONDITIONAL and END_PB_SEGMENT behaviour; the DMA-object semaphore ACQUIRE compare; the GF100 16-byte release layout.
- The purpose of the 0x1fac80 mirror registers on GP100+.
- GA100 runlist hwref registers nouveau never programs are known only by name.
- GH100+: the GSP-RM-owned paths (channel allocation, runlists, invalidates) are only reachable through RPCs (GspRm.md).
- Nothing was checked on hardware. NV1A/NV1F and NV4x IGP memory sizing are unverified on boards.

### Nvidia/ShaderIsa

- Nothing has been checked on real hardware; all facts come from Mesa 3a97c266 and Linux 21eda3ea
- Meaning of the Kepler scheduling byte 0x80 is unverified
- Reason for the stall-2 NOP after long-latency instructions is unknown
- Blackwell HMMA/IMMA padding for WAR/WAW and on SM 10.x is extrapolated
- Volta and Hopper latencies are NAK's conservative guesses
- Purpose of the per-patch count copy into reserved SPH bits is unverified, as is the hardware meaning of the v3 IMAP tessellation-level bits 164-169
- Whether SHADER_LOCAL_MEMORY_HIGH_SIZE holds bits 55:32 or 47:24 is unverified
- SM exception-enable register meanings (0x644/0x64c/0x610/0x72c) and INVOCATION_INFO bytes are inferred
- The codegen GV100 emitter's suitability for Turing/Ampere/Ada is not established
- TMA, tensor memory and cluster instructions (Hopper/Blackwell) are not covered; neither are NV50 encodings that codegen does not use
- The 16-entry CRS depth is inferred
- Codegen companion tables keep some expression-style rows, and rows that modify an already-encoded word after the fact (e.g. FADD OP_SUB toggling bit 45) may be missing
- Template sections 4, 8, 10, 12, 13 and 15 are omitted because they do not apply to an ISA document

### Nvidia/Tegra

- Nothing has been checked on real Tegra hardware; every fact comes from the Linux/nouveau reference sources.
- Not verified this pass: hub.c window/scaler details, plane formats and blending, Mesa tegra, and the GM20B NAPLL/ACR/PMU/instmem/privring sections. Only the GK20A/GM20B PLL limits, ramp constants, the CVB tables and vmin were spot-checked.
- Unverified (marked in the doc): the polarity of PD_TXD, and why its named and numbered bit layouts differ.
- Unverified (marked in the doc): the correct DSI FORMAT codes for the two RGB666 variants.
- Unverified (marked in the doc): the INCR_SYNCPT_BASE method offset and the name of host-class offset 0x2b.
- Unverified (marked in the doc): the contents of the HW08/HW10 common-region MLOCK registers beyond 'write 0 releases'.
- Unverified (marked in the doc): the width of the RISCV_BCR_DMACFG_SEC GSCID field.
- The hardware reason for halving PLL_D on the DSI path; the reference says only that the display fails otherwise.
- Gather-filter opcode set, INCR_SYNCPT condition codes other than 4, gr2d/gr3d method sets and VIC/NVDEC firmware methods are not in the reference trees.
- The corrected behaviour for generic DSI reads, the DP AUX interval and the HDA rate decode follows the specs, not tested code.

### Qualcomm/AdrenoA2xx

- Which Qualcomm SoCs carry A200, A205 and A220 is not in the sources
- A205 firmware names and chip-ID patch level
- Meaning of the 0x0580-0x0587 registers and the GPU interrupt trigger type
- The protected register set, the T0_PACKET_IN_IB trigger, and bit 0 of the type-3 header
- Field meanings of RBBM_CNTL, RBBM_DEBUG, MH_CLNT_INTF_CTRL_CONFIG1, SQ_FLOW_CONTROL, TP0_CHICKEN, UNKNOWN_2010, A220_RB_LRZ_VSC_CONTROL and others
- Firmware header word 0; shader-base split encoding; the A225 kernel/Mesa shader-base conflict
- Binning export constants 0x4b00d000/0x4b000000, the relative_addr meaning, the source of VS R2.x, and the bin-data byte format
- Tiled surface address layout (Mesa uses it only behind a debug option)
- ALLOC size semantics for memory exports; force_call/predicated_jmp interaction
- A22x visibility-stream hardware binning, occlusion queries, MSAA, compute
- Semantics of ALU opcodes no driver emits, and of LOOP_START/END
- Nothing was verified on hardware

### Qualcomm/AdrenoA3xx

- RBBM_HW_VERSION/HW_RELEASE/HW_CONFIGURATION encodings are unknown; the chip ID comes from the device tree
- CP_ME_INIT payload meanings, the firmware header dword and the microcode RAM sizes are unverified
- Field meanings of RBBM_AHB_CTL1, RBBM_RBBM_CTL, RBBM_GPR0_CTL, RBBM_INTERFACE_HANG_INT_CTL, CP_PROTECT_CTRL and the VBIF limit/arbitration registers are unknown; the extra bits of CP_QUEUE_THRESHOLDS=0x003e2008 are unverified
- No A3xx source states the CP_PROTECT encoding directly; it comes from the shared bitset and the A4xx/A5xx helper, and the A3xx values agree with it
- OCMEM PSGSC_CTL address for regions 1 and 2 on MSM8974 is unverified
- Second register context bank (0x2400-0x27ff) and how contexts roll are unverified
- UNKNOWN_0C3D/0E43/0EE0/0F03, GRAS_TSE_DEBUG_ECO and VFD_PERFCOUNTER0_SELECT writes: values known, meaning unknown
- TILE_4X4/TILE_32X32 swizzles and the VSC visibility stream format are undocumented
- Exact hardware rule for 3D texture layer sizes (Mesa's approximation documented)
- NUM_INSTANCES=count-1 and packets straddling the ring wrap come from what the drivers do, not from a stated hardware rule
- BUFFER/CACHE instruction-mode thresholds come from observing the proprietary driver
- Compute dispatch, MSAA rendering/resolve and fast clears are not described by any open source
- RB_STENCILREFMASK top-byte 0xff is unexplained; stencil texturing is unsupported
- A3xx microcode support for type-3 opcodes no A3xx driver uses is unverified
- A305 (revn 305) SoC unconfirmed; upstream A330 on MSM8974 has its IOMMU commented out
- Nothing checked on real hardware

### Qualcomm/AdrenoA4xx

- Device tree details (register window, IRQ, clocks, OPPs, OCMEM wiring) for A420 (APQ8084) and A430 (MSM8992/8994) are not in the Linux tree; upstream OCMEM driver does not match APQ8084
- Whether A430 GMEM is internal or in a system cache
- Meaning of ME_INIT payload, CP_DEBUG bit 29, RB_RENDER_CONTROL bits 1/3, RB_MODE_CONTROL 0x00c00000, VFD_CONTROL_0 0xa0000, HLSQ_CONTROL_4 0x00fcfcfc, SP_SP_CTRL_REG values, CP_INVALIDATE_STATE 0x1000, GRAS_CL_CLIP_CNTL 0x80000/0x280000, UNKNOWN_* batch-start registers
- CP_PROTECT MASK_LEN as log2 is inferred
- CP_MEM_TO_MEM, CP_SET_BIN, CP_SET_CONSTANT A4xx payload rules beyond Mesa's use; CP_DRAW_AUTO and CP_RUN_OPENCL behaviour
- MSAA not exposed by Mesa; tiled system-memory layouts unverified
- UBO state types / state blocks 6-7 known only from database notes
- Border-colour bytes 8-15 and 24-31
- VMIDMT and XPU blocks undocumented
- Real SP core count per part
- GRAS_CL_GB_CLIP_ADJ guard band (Mesa writes 0)
- OCMEM PSGSC_CTL register stride (Linux writes 0x3c + i)
- A430 SP/TP collapse write order relative to clock-off
- Compute: whether the hardware writes the work-group id constant itself; HLSQ_CL UNK0 fields

### Qualcomm/AdrenoA5xx

- Nothing has been tested on hardware.
- The individual bits of CP_PROTECT_CNTL (7), CP_ME_INIT dword 0 (0x2F) and the dword 5 workaround mask are undocumented. The CP_PROTECT BASE_ADDR width in the database ([16:0]) conflicts with the kernel's 20-bit byte-address encoding.
- GPMU: the A530 sequence registers (0xB9A1-0xB9BA, 0xB8xx, 0xACxx) have no known meaning. The AGC protocol beyond the init message and the GPMU firmware internals are unknown. The 5448 max-power unit is assumed to be mW.
- Zap shader and secure-mode internals (what secure mode guards, the PAS/TrustZone side) are not described.
- The preemption record beyond its 48-byte header and the layout of the 64-byte counter area are CP-internal.
- The meaning of the UNKNOWN_* registers is not known; only the values written to them are given. The register database records no access types (RO/WO).
- The TILE5_3 micro-tile arrangement and address swizzle are not described. UBWC/flag buffers on A5xx are unused by Mesa and not described.
- The sRGB border-colour entry encoding is unverified. The CP_WAIT_REG_MEM decode comes from database field names only.
- The SMMU (ARM SMMU-v2 page tables and TLB maintenance) and the msm-iommu-v2 used on MSM8953/MSM8976 are out of scope.
- A510 on MSM8956/MSM8976 has no HBB unless SMEM supplies one, and Linux then stops with a BUG; whether real A510 systems provide it is unknown.
- Mesa's A505/A506/A510 parameters were not measured on hardware. The A506 SoC assignment to SDM450/SDM632 and the A510 assignment to MSM8956 are inferred.
- What a register read returns while its block or power domain is off is undocumented.
- Display (MDP5) is covered by DisplayMdpDpu.md. Video (Venus) is not covered.

### Qualcomm/AdrenoA6xx

- Whether A6xx preemption works when forced on (the reference A6xx submit path lacks pseudo-reg/amble/yield packets)
- Hardware state after a bus-halt ack timeout and whether recovery should escalate
- Whether Gallium's CP_BLIT resolves overlapping CCU space in GMEM mode are safe
- SM7150 A618 entry has no revn, so it gets generic CGC delay/hysteresis; unclear whether intended
- Hardware causes of the Mesa quirks indirect_draw_wfm, indirect_multi_binning, draw_auto_stale_stride, predicated_binning, depth_bounds_require_depth_test
- Meaning of the raw magic register values and of CP_ME_INIT dwords beyond the named ones; SQE microcode internals
- FLAG_BUFFER_ARRAY_PITCH unit: register database says >>4, Mesa effectively writes bytes>>6
- GMU-wrapper register block layout (A610/A702/holi) only partly described; GMU details are deferred to AdrenoGmu.md
- Display and video engines are out of scope (sections 12-13 point elsewhere)

### Qualcomm/AdrenoA7xx

- No hardware test: everything here comes from reading the sources.
- CP_ME_INIT dwords 3 and 6, the CP_CONTEXT_SWITCH_YIELD payload, the power-up list lock protocol and the CP save area in the preemption record are unverified.
- GPU_GMU_CX_GMU_RPMH_POWER_STATE (0x1f8ec) is declared in Mesa for A6XX only; it applies to A7xx only on the evidence of Linux's use.
- The A730 fixed bandwidth levels have undocumented meaning, and the A722 fallback table uses sdm845 command-database addresses.
- The GBIF performance-counter selector packing is unknown, and no open driver programs these counters.
- A710, A720, A725, A32, A740v3 and A753 have no kernel parameters (GMU chip ID, firmware, BCMs, lists).
- LPAC submission model, full pipe-banked register set, fenced-range coverage, and eliza (A722) UBWC parameters are unknown.
- Companion spot-checks passed. Registers.md: 1026/1026 A7XX registers and 40 field rows. PerfCounters.md: 28/28 groups and 18 enums of countables. Commands.md: 92 opcodes (the 2 source opcodes not listed are commented out or limited to A2XX-A4XX), 40/40 events and 30 payload layouts (118 fields). These were automated checks against Mesa 3a97c266.

### Qualcomm/AdrenoA8xx

- Purpose of the chicken-bit and ECO values in the non-context lists is undocumented
- HALT_SQE_RANGE semantics and slice-specific (USESLICEID) writes are unverified
- DDE_BR/DDE_BV and AQE pipe roles are not described by the sources
- GBIF_CX_CONFIG final value on A850 (0x20023020 vs 0x20023000) is unclear
- Whether A8xx needs a non-zero GMU CGC mode (Linux writes 0) is unverified
- Linux builds the initial postamble with A6xx offsets 0x50e/0x50f; the effect on A8xx is unknown (likely a driver bug)
- min_acc_len_64b is always 0 on A8xx; correctness for UBWC 1.0 is unverified
- LRZ per-slice metadata stride (64 or 128 bytes) is an assumption in Mesa
- Mesa-only chips (A812, A825, A829, A831, X2-45) have no Linux firmware names, lists or GMU chip IDs; Linux-only A845/A850 have no Mesa entry
- Meaning of the Mesa magic registers and of the QCTDD workaround flags is unknown
- Crash-dump register lists, debug bus and CP_SQE_UCODE_DBG space were not covered
- The context-save area layout after the preemption record header is firmware-managed and undocumented
- Nothing was tested on hardware; all checks are scripted comparisons with the Mesa XML/Python and Linux C sources
- The generator and checker scripts remain in scratch directories, not in the repository

### Qualcomm/AdrenoGmu

- Meaning of the GMU firmware block header type/value dwords
- How an RGMU (A612) boots its own firmware, and whether it honours the fence and keepalive Linux still uses
- HFI queue table size field: 168 bytes vs dwords
- HFI INIT seg_id, CORE_FW_START handle, most feature data words and reply formats
- RSCC/PDC microcode and TCS values (opaque vendor programming)
- AHB_FENCE_RANGE_0 field meaning and coverage per generation
- A8xx CGC_MODE_CNTL written 0 when enabling
- A8xx hang path writes the A6xx keepalive offset; A8xx IRQ handler takes no keepalive or fence poll
- A850 family GBIF_CX_CONFIG list value overwritten by 0x20023000
- Whether A610/A702 wrappers need their GBIF CX list
- Meaning of individual SCID fields in the system-cache registers
- Meaning of the DTCM word at +0xff8 used for the handshake choice
- A8xx TCM_RET_CNTL never written by the host
- Power-up list lock protocol beyond zeroing
- A6xx CP_ME_INIT first-word bits partly unnamed; CP_SQE_UCODE_DBG sections 1-3 and 6 unknown
- QRisc control/pipe register maps and exact (peek)/(sdsN)/jumpd semantics not reproduced
- Legacy warm-boot retained state
- Thermal: TSENSE/BCL behaviour and the THERMAL/LM features beyond the request-bit names
- Failures that Linux only logs (unmatched firmware block, bus-halt timeout, CX busy at slumber): correct recovery untested
- Nothing tried on hardware

### Qualcomm/AdrenoCommandStream

- Nothing has been tested on hardware
- Meanings of the A3xx/A4xx ME_INIT values, the A5xx/A6xx mask/workaround bits, and the A7xx/A8xx operation-mode value 2 (unverified)
- Old-format CP_PROTECT_CTRL value 7 bit meanings; old-format base as a byte address is inferred from the tables, not confirmed on hardware
- Many opcodes have no known payload semantics (CP_SET_STATE, CP_CONTEXT_UPDATE, CP_BARRIER, CP_SET_UNK_BIN_DATA and others); CP_SCOPE_CNTL effect
- Visibility-stream binary format; the extra A7xx ABS_MASK addresses; behaviour on stream overflow within the same batch
- CP_SET_MODE effect, the DIRTY bit, GROUP_ID width on A750+, amble trigger points, type-7 bit 14, RB_CNTL POLL_EN
- A8xx per-pipe aperture, LPAC ring use and the AQE protocol beyond the opcode numbers
- Whether CP_SMMU_TABLE_UPDATE flushes old TLB entries; the SMMU resume/terminate path; the FSYNR1 bits above 7:0; the UCHE_CLIENT_PF value 0x81
- Whether the A3xx/A4xx ME is halted after reset without an explicit HALT
- Preemption trigger/restore sequences are deferred to the per-generation documents

### Qualcomm/Ir3ShaderIsa

- Hardware meaning of cat1 DM, (ul), (last), cat5 bit 17, .rck, flow_rev, bkt, brax, conv/convm, rgetpos/rgetinfo, setrm, madsh.u16, cmpv result, sel.s*/sel.f* condition, mova.r ranges, lock/unlock (only the compiler's usage is known)
- Instructions with no isaspec encoding: prefetch, resfmt, pipr, pipc, emit2, endls, stks, stkr, xset, xclr, dbg
- A3xx (nopN) encoding unconfirmed
- A8xx instruction-cache size inherited from A7xx, not confirmed; texture-prefetch status on A8xx other than 810/812 unknown
- A3xx reg_size_vec4 (96) and A4xx (48), A4xx wave size, and A3xx-A5xx fibers_per_sp are empirical or unconfirmed in the source
- Root causes of the vendor QCTDD quirks, the THREAD128 compute rule and the samgq split are not given
- Geometry vertex-flag bits beyond the stream number and bit 2
- Compute system values supplied by A3xx/A4xx hardware
- Minimum SP_xS_BASE alignment (32 B per the register database vs 128 B used by Mesa), bindless set-address alignment, and whether padding after end is needed
- Nothing verified on hardware; the Linux tree was used only for the crash-dump shader-block list

### Qualcomm/DisplayMdpDpu

- DP PHYs (QMP combo/eDP PHY sequences) are not covered
- DSI 14/20/28nm and 28nm-8960 PHY/PLL sequences are only summarised
- HDMI PHYs other than 8996 (8x60, 8960, 8x74, 8998) and HDCP are not covered
- DP MST and DP DSC are not covered (the TU DSC branch is unused in Linux)
- CDM down-sampler, HDMI packer and writeback registers beyond format/address are not covered
- C-PHY 7nm analog values come from a Linux code path that may be incomplete
- 10nm rescode offsets are board-specific (defaults 0 / 400 mV); non-zero software pixel-extension values are unverified
- QSEED version encoding (major<<16|minor vs the 1.2 checks) is likely a Linux quirk; behaviour on real 1.2 hardware is unverified
- The LTTPR training order and training delays come from Linux DRM helpers and are not checked against the DP spec text
- Exact blend-op modifier bits for premultiplied/coverage blending are summarised, not transcribed
- Nothing was checked on hardware; Mesa 3a97c266 has no display driver to cross-check

### Arm/MaliUtgard

- Nothing was checked on hardware; every fact comes from Linux lima and Mesa lima.
- Mali-200 and Mali-300 are covered only by their product IDs.
- BCAST BROADCAST_MASK bits 31:16; what reads from the PP and PPMMU broadcast regions return (Linux's Mali-450 MMU recovery depends on such a read).
- DLBU: what START_TILE_POS means, what bit 0 of MASTER_TLLIST_PHYS_ADDR does, and what the working page contains.
- PP tile-list opcodes 0xB8/0xE0/0xB0/0xBC are inferred from values Mesa emits; the polygon-list format inside PLB blocks and the tile heap is undocumented.
- Not understood: the PLBU/VS commands UNKNOWN1/UNKNOWN2, the semaphore operands, primitive mode 0xF, the 4-byte index-size encoding, ARRAY_ADDRESS bit 0, and varying descriptor low bits 0x20/0x21.
- Tile-heap growth range may run past the backed pages (unverified whether the PLBU uses it).
- GP ISA: temporary store/load addressing, source codes 8-11, store source 5, unknown_1 values other than 12/13.
- PP ISA: what opcodes 1-7 scale and how; which operand a mov reads; cube-coordinate vs gl_FragCoord encoding; registers $6-$11; register precision; framebuffer-read details; unknown sub-fields.
- RSW: depth bit 0 semantics, word 2 bits 27:24, word 14 bit 16, what the uniform count code means.
- Unused by Linux and undocumented: MMU ZAP_ONE_LINE and PAGE_FAULT_DONE, L2 CLEAR_PAGE, write-bound registers, performance-counter event numbers, PERFMON registers, the GP HANG interrupt, WB downsample_factor and flag bits other than bit 2.
- Whether the fp16 clear colour is read as unorm16 or float16; the Origin Y value that varies by vendor release.
- How the DB8500 'combined' interrupt is demultiplexed; register reset values; whether the MMU bus ID and write flag live in STATUS or INT_STATUS.

### Arm/MaliMidgard

- Nothing has been checked on real hardware. All content comes from Linux 21eda3ea and Mesa 3a97c266.
- Not decoded in any source: JS_FEATURES, TEXTURE_FEATURES_1..3, CORE_FEATURES, most L2_FEATURES fields, GPU_STATUS bits other than bit 2, JOB_IRQ_THROTTLE, PWR_OVERRIDE0, SHADER_CONFIG bits 3/4, JM_CONFIG bits 0/1, the width of the JS_CONFIG thread-priority field, and the FAULTSTATUS source-id encoding.
- Which JOB_IRQ_JS_STATE bit (j or 16+j) means the current chain and which the queued one. Whether JS_XAFFINITY_NEXT exists.
- MMU: AS_TRANSTAB ADRMODE values other than 2/3, AS_MEMATTR byte semantics, 1 GiB blocks, and whether AS_TRANSCFG is decoded on Midgard.
- Hardware reason for the 4 GiB / 16 MiB rules on executable buffers.
- Tiler: internal polygon-list and heap formats, the 0xA0000000 word on flat-tiling parts, how many bytes the write-value ZERO job clears, the meaning of Polygon List Size, and the 8-vs-16-pixel decode in flat sizing.
- Workarounds for the errata that only have a one-line description (e.g. 6367, 6787, 8408, 10817, 11020, 11024). Which errata set T760 r0p1 with a non-zero status really needs.
- Performance counters: the v4 block order, indices 0-3 of each block, and counter names for T600/T620. Mesa and the kernel size the core blocks differently (popcount vs fls).
- AFBC chunk size 9, absence of solid-colour superblocks on v5, CRC with multiple render targets on v5, and the v5 RSD legacy blend-shader word.
- Behaviour the reference never uses: cache-flush jobs, tiled-linear block format, geometry/fused jobs, job slot 2, and the second core group.
- The Midgard shader ISA and blend-shader ABI are in MaliShaderIsa.md and MaliShaderIsa.Midgard.md. These now exist, and the links resolve.

### Arm/MaliBifrost

- Nothing in the document has been checked on real hardware
- PWR_OVERRIDE0/1 field meanings: only the Amlogic value 0x00200FFF is known
- 3-bit L2_MMU_CONFIG read/write limit encoding (G31, G76): the header's masks and shifts disagree, and Linux never writes the register
- JS slot 2, JS_XAFFINITY, JOB_INT_THROTTLE and the JS_FEATURES bits are not decoded by the sources
- JOB_INT_JS_STATE: Linux confirms the two bits per slot are the current and queued chain, but not which bit is which
- Whether COHERENCY_ENABLE must be written (Linux never writes it)
- Whether FLUSH_PT/FLUSH_MEM release a LOCK without an UNLOCK
- Core-mask formula for multi-core-group parts is untested (no supported Bifrost part has more than one group)
- Protected mode and TGOX_R1_1234 (G31 r1p0) are not implemented; TMIX_8463 and TMIX_8438 (G71) are listed but not worked around
- Semantics of the IDVS group size, the TLS hashing scheme, the Tiler Context State and Weights words, and polygon-list initialisation without a write-value job
- Why executable buffers must also avoid the 16 MiB below a 4 GiB boundary
- GPU model of MT8183, MT8186, MT8370, Renesas RZ and Allwinner H616 is not named in the sources
- Address-space count per chip (AS_PRESENT) must be read at run time
- Shader-core counter block placement for a sparse SHADER_PRESENT (Linux uses fls, Mesa popcount); what counter set 1 and ALT_COUNTERS select
- Which body slot the GPU writes a given AFBC superblock payload to
- v6 row-stride alignment for formats whose byte-sized channels have different widths (Mesa checks only the first channel)
- Width of the G71 FORCE_COHERENCY_FEATURES field in JM_CONFIG
- L2_FEATURES bus-width field: Linux comments say [31:24], Mesa reads [27:24]
- Display and video do not apply: they are separate SoC blocks

### Arm/MaliValhallJm

- Mali-G77/G78 GPU_IDs (0x9000, 0x9002) are inferred; no errata are known for them
- The G68 arch_rev nibble (assumed 0, giving 0x9204) is unverified
- TTRX_3485 dummy-job workaround (G57 r0p0, G68 r1p0) is not implemented in Linux, so the required dummy job is unknown
- HW_ISSUE_9435 has no v9 action; what it covers is unknown
- Protected mode is not covered
- Multi-core-group semantics: Linux powers only the first group
- JS2, JS_XAFFINITY, START_MMU and DISABLE_DESCRIPTOR_WR_BK are unused by Linux and their behaviour is unverified
- PWR_OVERRIDE0/1, GPU_STATUS bits other than 2, the lower L2_FEATURES fields and JOB_IRQ_JS_STATE bits 16+n are unverified
- JM_CONFIG bit-2 overlap; the 3-bit L2_MMU_CONFIG masks in the Linux header use the 2-bit shifts
- Whether COHERENCY_ENABLE must be written for ACE; whether FLUSH_PT/FLUSH_MEM release the AS lock without an UNLOCK
- Usage of indexed vertex (type 10) and plain tiler (type 7) jobs on v9
- Resource tables the hardware reserves other than 61; hierarchy bin size per bit; the TILER_FEATURES bin-size field width
- AS_TRANSCFG INA/OUTA field widths; whether a v9 blend shader must share the upper 32 address bits with its fragment shader; the meaning of CLEAN_ONLY_SAFE
- Meaning of counters 0..3 in each performance-counter block
- Nothing has been tested on real hardware

### Arm/MaliValhallCsf

- Nothing tested on hardware
- Protected mode beyond field names
- Perfcnt encodings and sampling protocol
- CONFIG/FUTF_TEST/TRACE_BUFFER/TIMELINE_METADATA firmware entry formats
- Heap context contents, PWR_OVERRIDE0/1 and PWR_KEY, AS_FAULTEXTRA fields, OUTA_BITS encoding, most GPU_FEATURES bits, exact L2_FEATURES layout (unverified)
- Upper 32 bits of endpoint_req2
- arch10.10 users and the G310 firmware path
- Per-chip doorbell count (not readable from a register)
- Multi-core-group L2 configurations
- Whether v14 keeps GPU_CONTROL PRESENT/READY/PWRON/PWRTRANS
- Whether v10-13 firmware always powers down shader/tiler before host L2 off
- v15 has no kernel support; the MMIO read of the 64-bit GPU ID is unverified
- panthor's L2 READY poll is satisfied immediately; the stricter wait is untested
- Mesa model table lacks G510/G620/G625

### Arm/MaliShaderIsa

- Midgard control-word bits 16/18/20/22/24, texture word unknown fields, 8-bit swizzles, 8/64-bit inline immediates, extended branch condition bit order, tags 6 and 7 (unverified)
- Midgard LD_SPECIAL selectors other than 1, 16, 96, 97 and the PACK/UNPACK_COLOUR format specifier fields
- Bifrost clause header bits 45 to 63; M1=6 and M2=1/3 meaning; job_management message type for DOORBELL/EUREKA; message preload result registers (Mesa assumption r0 to r7); cause of DISCARD.f32 fault; pixel-index sample value 128
- Bifrost constant top-nibble selection when both constants of a pair need specific M1/M2 markers
- Valhall destination byte 0xC0, program start alignment, purpose of small constant 21 on v11+
- v15 9-bit source encoding, which registers v15 preloads (descriptor says r0 to r15, compiler still uses r55 to r63), chip names/GPU IDs, warp size; no decoder exists past v14
- Nothing verified on hardware; all from Mesa, Linux and Arm's machine-readable XML
- Per-instruction numeric semantics (rounding, NaN, denormals, precision) not specified
- Some table rows in the main document exceed 140 columns (pre-existing tables)

### Arm/EthosU

- No bit fields are given for AXILIMIT0..3, MEM_ATTR0..3, AXI_SRAM, AXI_EXT and QCONFIG. Only the raw values Linux writes are known.
- Not described (unverified): STATUS bits above 5, CMD bits above 1, PROT bit 0, CONFIG bits above 7, ID.product_major and version_status. Reset values of all registers are unknown.
- The PMU event list is missing apart from 0x11 (cycles), 0x20 (idle) and 35 (active). The meaning of PMCCNTR_CFG and the cycle-counter width are unverified. It is also unknown whether a reset or clock/power gating clears the PMU.
- The parameters and behaviour of NPU_OP_IRQ, NPU_OP_PMU_MASK and NPU_OP_RESIZE, and the meaning of the NPU_OP_STOP mask, are unverified. The resize parameter commands are absent from both trees.
- The 'at most n outstanding' meaning of KERNEL_WAIT and DMA_WAIT is derived from how Mesa computes n.
- Unverified values: U65 IFM_PRECISION round_mode, U85 OFM_SCALE round_mode values other than 1, ACC_FORMAT values other than 0, transpose values 3-6, WEIGHT_FORMAT.format = 1, KERNEL_STRIDE bit 5, and the 2:4 sparse packing.
- The meaning of HEIGHT1_M1 in TILE3X1 is known only from the Linux validator. The U85 LUT memory size, QBASE alignment and the hardware alignment rules for regions and streams are not stated (Mesa uses 16 bytes).
- MAC configurations other than 256 are not covered (buffer sizes, SHRAM banks, micro-blocks, BLOCKDEP maxima). Secure mode and privilege levels are not covered.
- The U85 block-configuration search (area fitting and reapportioning in ethosu_sched_u85.c) is only summarised by its fit constraints. The MLW decoder and weight-ordering loops were spot-checked, not re-derived line by line.
- Nothing has been checked on real hardware.

### Broadcom/VideoCoreIV

- Nothing has been checked on real hardware.
- Not defined by the sources: the fields of IDENT2, CTnCS (beyond bit positions), CTnLC/CTnPC, BXCF, the SRQ/SQ user-program registers, VPACNTL, DBGE, FDBG*, ERRSTAT; the VPMSZ and VPMBASE units; BFC/RFC write behaviour; INT_SPILLUSE.
- The tile-list encoding the binner writes (compressed primitive packets 48/49, block links) and the NV/VG shader records (65/66) are not described.
- Whether FLUSH_ALL raises INT_FLDONE, and whether a tile with no store hangs.
- The VPM setup bit decomposition, the load-immediate 2-bit lane mapping, the ms_flags layout, stencil write-mask bits above 15, the width of the FS-number-of-uniforms field, and whether the hardware uses bits 7:0 of the extended-stride word.
- General-purpose compute through user QPU programs.
- Clock rates (250/300 MHz) and DVFS are firmware policy; the meaning of the PM_GRAFX ENAB bit; whether stopping the inrush loop early is safe.
- S16F/RGBA64 filtering; TMU1 behaviour is assumed to match TMU0; behaviour of register reads while powered off.

### Broadcom/VideoCoreVIandVII

- V3D 3.3 and 4.1: no control list packet layouts or QPU encodings, because Mesa at 3a97c266 no longer contains them. Only kernel-side registers, reset and interrupts are covered.
- VPM size unit: Linux's header says 1 KiB units, Mesa multiplies by 8 KiB. The document follows Mesa; not checked on hardware.
- Multicore: the per-core windows and the meaning of 'number of bin tile lists' are unverified.
- GMP: the table format, TABLE_ADDR/CLEAR_LOAD/PRESERVE_LOAD, VIO_TYPE and the bit position of PGCRSEN are unknown. The 128 KiB granularity comes only from a Linux comment.
- CSD: CFG7 (7.1), MAX_SG_ID and OVERLAP_WITH_PREV are unknown.
- Undocumented register fields: CTnCS, PCS, BFC/RFC, TFBC, TFIT, CT1CFG, CT1TILECT, CT1TSKIP, CT1PTCT, CTnSYNC, CTnLC/PC, CT1QCFG MCDIS/ETSFLUSH, BPCA/BPCS, HUB_IDENT0, UIFCFG layout (and whether UIFCFG is at 0x004 on 7.1).
- Unverified meanings: NHOSTS, MSO, TSY, IPIDX, IDENT2.BCG_INT, MISCCFG.QRMAXCNT, and the never-enabled interrupt bits.
- TFU: CCOL0-3 offsets on 7.1 are unknown. The SU fields and the 4.x CRC register are unused. The unit of the sand column stride is unverified.
- No performance counter source list for 3.3/4.1.
- MMU: the ADDR_CAP unit, SHOOT_DOWN, BYPASS_START/END and the EXCEPTION bits are unverified.
- SMS mode, lock, SVP and INTERRUPT fields are unverified.
- BCM2712: whether PM 0x10c controls the GRAFX island is unverified.
- V3D clock rates on Pi 4 and Pi 5 are set by the firmware and are not in the sources.
- QPU: full branch-condition semantics, the ucb and rot signals, and waddr 55 on 7.1 are unverified.
- GFXH-1559 failure mode unknown. Errata descriptions come from Mesa comments only.
- That tile-buffer stores and TFU output bypass the L2T is inferred from Linux's cleaning policy, not stated in the sources.
- Nothing has been tested on hardware or in an emulator.

### Broadcom/Vc4Display

- No public datasheet; field meanings used only by Linux stay unconfirmed and are marked (unverified)
- GEN6 LBM allocation unit and halving rule, GEN6 EOF interrupt ack registers, GEN6 trailing END word, UPM/LBM/COB ISO and BAD_* registers
- D0 PI_CMP_CSC coefficient format; GEN5/GEN6 gamma and histogram hardware
- VEC FREQ3_2/FREQ1_0 half-word order (code and description disagree)
- BCM2835 HDMI_HOTPLUG use without hpd-gpios
- BCM2711/2712 HDMI BT.2020 limited-range CSC values (Linux uses the BT.601 ones)
- DSI0 RX FIFO offset and STAT ULPS/STOP bit positions (Linux uses DSI1 values)
- System suspend: whether HVS SRAM/LBM/COB state survives; Linux has no display suspend handlers
- Event completion for a writeback commit without a job
- BCM2712 D0 async flip correct behaviour (Linux writes a 32-bit PTR0)
- SMI, Cygnus outputs and the BCM2712 RP1 display engines are not covered
- BCM2835 power-domain ids, identification register values, BCM2711 HVS address reach
- Nothing was tested on hardware; all checks are against Linux drivers/gpu/drm/vc4 only

### Vivante/GCSeries

- 2D engine (PIPE_2D) registers and programming: not in the sources; needs state_2d.xml
- VG pipe (PIPE_VG): command format and states unknown
- SUPER_TILED_NEW layout on CACHE128B256BPERLINE cores is not described anywhere. The classic super-tile texel formula is derived from the modifier description.
- DRAW_INDIRECT parameter layout is inferred from the graphics API. Synchronisation for GPU-written indirect buffers is unknown.
- CALL/RETURN, WAIT_FENCE, CHIP_SELECT, SNAP_PAGES and COMPUTE_INDIRECT: only their encodings are known
- Why the sync-point restart at FE_DMA_ADDRESS + 2 works is not explained
- BLT copies into TS-enabled destinations are never used by Mesa. The meaning of BLT_MIPMAP_CONFIG.UNK5 is unknown, and GEN_MIPMAPS with a non-zero base level is untested.
- Many UNK states and magic values are copied from vendor traces (PA_VIEWPORT_UNK00A80, BLT_UNK140A0/1409C/14058/1405C, PE_LOGIC_OP 0x000E4000, GL_FLUSH_CACHE UNK10/11/14, 0x444051F0, the CO and WD blocks)
- GL_STALL_TOKEN FLIP0/FLIP1; the minimum alignment of memory-resident shader code; PM_PULSE_EATER unknown bits; exact FSCALE_VAL semantics
- DEC400 compression: only the TS clear value is known
- ASTC hardware decoding is disabled in Mesa; the ASTC0 settings are untested
- Linux re-enables module clock gating after perf sampling even on cores where it was left off; whether this matters is unverified
- Nothing was tested on hardware. Every value comes from the Linux and Mesa sources and the vendor hardware databases.

### Vivante/VipNpu

- Nothing has been verified on hardware; Mesa reports only the A311D (0x7120) and the i.MX 8M Plus (0x8002) as working
- NN v6 cores are not supported or documented
- Many descriptor fields are unused by Mesa (pooling, PReLU, brick mode, circular buffers, TP ALU features beyond LUT); data types other than uint8 are unknown
- NN descriptor words 23-33 and word 18 bits 29-30 are of uncertain meaning
- Unknown registers: PS_UNK10A4, GL_TP_CONFIG, GL_UNK03950, SRAM remap, multi-cluster registers; the meaning of the instruction-address low-bit values
- Whether the FE blocks on an instruction-address LOAD_STATE, and whether the hang check's primitive-ID counter moves during NN/TP jobs (a long layer may look like a hang)
- Purpose of the first 0x800 bytes of VIP SRAM; partial kernel-cache semantics; v8 partial caching
- NN v8 ZRL mode and the customer-0x99 v8 coder variant
- Meaning of the TP_BFLOAT16 LUT trailer; ReLU and abs block-swap needs
- Non-square shapes in TP transpose/reshuffle; the reshuffle Y-split offset uses the height where the width is expected
- Requantiser and TP output rounding are modelled, not documented
- A523 database match and its 4 KiB window; the ST SoC DT is not in the tree
- SH_EU quirk names revision 0x7200, not 0x7120
- Flop-reset values are unexplained
- No NN/TP performance counters
- LOAD_STATE COUNT=0 meaning
- MMUv2_SEC_STATUS field width (2 vs 4 bits)
- v8 coefficient header layout for more than 9 NN cores (chips C16/C18/C20 have 12)
- Per-channel v8 depthwise kernel_z_size=1 vs C
- v7 depthwise widths 6-7: reshuffle and lowering rules disagree in Mesa
- v8 addition reshape cases (width 4/3) are unexplained
- Whether a soft reset clears the MMUv2 control bit (the kernel assumes it)
- No system-sleep callbacks in the kernel; C1 VIP SRAM of 512 B may be a database error

### Imagination/PowerVrRogue

- Nothing has been tested on hardware; everything is derived from the Linux 7.4-rc7 and Mesa source trees
- Section 11 Mesa-derived prose was checked only for VDM block types, PPP/PDS state words and PPP size limits. The viewport formula, render-target sizing, ISP merge constants, CDM block flow and USC group order were not re-derived (the companion tables they rely on were checked mechanically)
- The watchdog sends HEALTH_CHECK only when no queue is active, which looks inverted in the source; the intent is unverified
- BRN47217: the FRAG extension header valid mask lacks the must-have bit, so such a core cannot submit fragment jobs (no supported core has it)
- Meaning of each META feature value, the SoC-to-BVNC mapping, and firmware internals (POW handling, partial-render policy) are unverified
- Whether 64-bit registers may be written as two 32-bit halves on registers with side effects is unverified
- META TRIGVECT2 clear: the write semantics of the other status bits are not stated in the sources
- Volcanic cores have no kernel or firmware-interface description; HWPerf, PDVFS, virtualisation, multicore, ZS-buffer backing, TDM/2D transfer and SLC flush commands are not documented in working detail
- UscIsa.md was checked only for bit-piece positions (298 pieces); instruction semantics are not given
- DeviceInfo.md presence and value checks were done per source file, not per core inside multi-core files (gx6250.h, ge8300.h, bxm-4-64.h); the values sampled for those files were checked by hand

### Apple/Agx

- GPU sgx MMIO register offsets and the firmware-side control registers: in neither tree
- GPU firmware RTKit application protocol (initdata, rings, command structures, fault and power messages): in neither tree
- UAT page-table/TTB formats and TLB invalidation: in neither tree
- GPU ASC start/reset registers: only the NVMe ASC CPU_CONTROL is known; unverified for the GPU
- Meaning of many unknown bits (barrier bits, USC Unk fields, Fragment word 3, ISP_BGOBJVALS 0x300, Index list Unk 1/Unk 2 words, sparse folio second half, compression modes other than uncompressed and solid, cache-field bits)
- isp_merge_upper_x/y: the uAPI says multiply, Mesa divides
- What the firmware does with cdm_ctrl_stream_end (the two Mesa drivers pass different values)
- Indirect draw record layout, control-stream call depth, VDM Tessellate block
- G15 and later are not covered; nothing was verified on hardware
- Agx.Opcodes.md: every one of the 136 AGX2.xml instruction names appears and the sampled encodings match, but not every field row was compared

### Virtual/VirtioGpu

- No virtio specification is in either tree, so these remain unverified: the GET_DISPLAY_INFO 'flags' meaning, device behaviour when a resource still on a scanout is destroyed, MAP_BLOB caching NONE, negative cursor coordinates, accepted cursor sizes, and whether memory entries may share a descriptor with the command.
- The BAR that holds the virtio-vga VGA framebuffer is unverified.
- DECODE_MACROBLOCK (58) has no payload definition in the trees.
- The video profile/entrypoint numbering for CREATE_VIDEO_CODEC (Gallium pipe_video_* enums) is not tabulated.
- The Venus command encoding, the VkRingStatusFlagBitsMESA values and the vkCreateRingMESA argument layout are not in the trees (venus-protocol is not checked out in Mesa's src/virtio).
- The cross-domain (capset 5) protocol, and the gfxstream address-space-graphics ring and Vulkan encoding, are not in the trees.
- The amdgpu_buffer_size_alignments and amdgpu_heap_info layouts in the NativeContext companion are unverified (libdrm is not in the trees).
- Host renderer error handling, and the conditions that trigger the virgl error enums, are not described.
- vtest/vpipe socket transports are not documented.
- Companion structure layouts are x86-64 GCC only; 32-bit and big-endian ABIs were not checked.
- Nothing has been run against QEMU, crosvm or a real host.

### VMware/Svga

- Nothing has been run on a VMware host. The device headers have no comments, so semantics are inferred from how Linux and Mesa use them.
- Fence-goal registers: never programmed by Linux; the compare semantics are unknown.
- MOB fences (GB_MOB_FENCE, DX_MOB_FENCE_64, MobFenceWithFlags with no command id), CAP2_MOBFMT_16K_PT64, the MOB page size on guests with 16K/64K pages
- OTable page-table depth 2 with CAP2_OTABLE_PTDEPTH_2; GROW_OTABLE, DX_GROW_COTABLE, REDEFINE_GB_MOB64, UPDATE_GB_MOB_MAPPING, MOBFMT_RANGE/EMPTY
- Command-buffer context 1 scheduling, and whether it stops on errors; semantics of START_QUEUE, ASYNC_STOP_QUEUE and EMPTY_CONTEXT_QUEUE
- Which interrupt flag goes to which MSI-X vector
- Surface flag bits 41 and up (RESTRICT_UPDATE, BIND_TENSOR, LO_STAGING): undefined in both headers
- Screen-target formats beyond P8/R5G6B5/X8R8G8B8/B8G8R8X8_UNORM; an LDU framebuffer at a non-zero FB_OFFSET
- Legacy fixed-function 3D commands, DX_VIDEO_*, and the shader interface commands: only their layouts are documented
- Overlay pitch alignment and colour-key semantics; the TDX backdoor path; the meaning of the arm64 X7 bits beyond Linux's usage
- The QEMU SVGA II subset is described from general knowledge only
- Registers unused by any driver (GMR v1, CMD_PREPEND, BLANK_SCREEN_TARGETS, DEVEL_CAP, SCREENDMA, MSHINT, DIRTY_TRACKING, FIFO DEAD, etc.)

### Rockchip/RknnNpu

- Nothing was checked on real hardware. The facts come only from the Linux rocket driver, the Mesa rocket driver and the device tree.
- The values PC_VERSION and PC_VERSION_NUM read on an RK3588 are not recorded.
- Not explained in the sources: PC_SEL (writing 0x1 to PC_BASE_ADDRESS first), bit 14 of PC_TASK_CON, PC_TASK_DMA_BASE_ADDR, multi-task mode and PC_TASK_STATUS.
- The per-core reserved bit (bit 28 or 29) written to CNA_S_POINTER and CORE_S_POINTER is copied from the vendor driver without explanation.
- The tail words with targets 0x0041 and 0x0081 rest on one TRM quote; reading the 0x0081 value as a block mask is an inference.
- Unknown whether the PC follows Mesa's chained next-list words, and why Mesa's fetch amount differs from the kernel's.
- The ping-pong group semantics are taken from NVDLA by analogy.
- Enumerated values are missing for precision fields, CONV_MODE, OUTPUT_MODE, the ALU_ALGO fields, EW_DATA_MODE, EDATA_SIZE, COMB_USE, BRDMA_DATA_USE, burst lengths, ARGB_IN, and all PPU, LUT, BN, DCOMP, FC, deconvolution and dilation fields.
- CORE 0x3030 and DPU 0x40C4 are written by Mesa, are not in the database, and their meaning is unknown.
- The units of the CNA_DMA_CON1/CON2 strides and of DATA_ENTRIES are inferred from Mesa's formulas only.
- Many Mesa constants are empirical (FEATURE_GRAINS, the extra weight bank, the special widths, the padding values, the truncation scale list, the 7/5 bank split), and several CI models still fail.
- Non-square tensors are untested: Mesa's input and output converters disagree on which spatial axis is innermost. Unequal x/y strides are never programmed.
- The DDMA/SDMA registers and the vendor bandwidth counters are never programmed. The core-0 +0x9000 page conflicts with SDMA's place in the database, and why core 0 has two IOMMU instances is not explained.
- No DVFS or OPP table, and no NPU clock other than the fixed 200 MHz SCMI rate. How the npu-leakage OTP cell would be used is unverified.
- The NPU's Cortex-M0 MCU is not used by either driver and is not documented.
- Other Rockchip NPUs are not covered, and whether every RK3582 has three working cores is unverified.
- Unverified whether the DPU reads bias entries for the padded channels beyond the real channel count.
- Linux submit ignores errors in individual jobs, and a timed-out job's fence is left to the scheduler.

### Qualcomm/CloudAi100

- Nothing has been checked on hardware.
- Not documented in the sources: SOC_HW_VERSION field decode, MHI DEBUGOFF block, BHI_MSMHWID/OEMPKHASH word counts.
- Not documented in the sources: linked-list DBC transfer mode, DBC response status codes, force-MSI enablement, semaphore/fence scope.
- No protocol is given for LOOPBACK/DIAG/QDSS/TELEMETRY/DEBUG/IPCR channels.
- NNC command semantics beyond the structure layouts are unknown: reservations, resource groups, attestation, decryption, VALIDATE_PARTITION, the partition model, activate options bit 16.
- Card address map, firmware image formats and the NSP ISA / network ELF are out of scope of both trees.
- AIC200 is covered only for BARs, channels, BHIe, streaming Sahara and the image table. AIC080 is assumed to be the same as AIC100.
- The QShim symbol addresses belong to the network.elf shipped with that Mesa build and change with it.
- Spot-checked but not exhaustively re-read: debugfs/sysfs details, Mesa metadata.rs md_struct layout (only the 88-byte header split was confirmed).
