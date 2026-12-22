# Hardware documentation index

One row per document. *Lines* counts the main document and its companion files together. The verdict is the last independent
checker's: **sufficient** means it judged that a complete driver can be written from the document and its companions alone, with the
remaining gaps limited to things a driver does not need or that only a run on hardware can confirm; **gaps** means usable, with gaps
that matter still open. The gap columns count what remains open: *HW* needs a hardware test (the documented behaviour is recorded),
*None* has no public source, *Skip* is hardware-internal detail a driver does not need, *Left* was not attempted.
Each document's own **Open gaps** section is the authoritative list; the lists at the end of this file are the checkers' summaries.

## Intel

| Document | Covers | Files | Lines | Verdict | HW | None | Skip | Left |
|---|---|---:|---:|---|---:|---:|---:|---:|
| [Gen3](Intel/Gen3.md) | Intel Gen2/Gen3 graphics (i830..i865 kernel side only, i915, i945, G33, Q35, Pineview): render engine, 3D state and commands, fragment program encoding | 5 | 4795 | sufficient | 9 | 12 | 2 | 0 |
| [Gen4Gen5](Intel/Gen4Gen5.md) | Intel Gen4, Gen4.5, Gen5 (i965, G45/GM45, Ironlake): render engine state and commands | 5 | 4916 | sufficient | 7 | 5 | 5 | 0 |
| [Gen6SandyBridge](Intel/Gen6SandyBridge.md) | Intel Gen6 Sandy Bridge render, blitter and video engines | 8 | 6495 | gaps | 8 | 2 | 3 | 0 |
| [Gen7IvyBridgeHaswell](Intel/Gen7IvyBridgeHaswell.md) | Intel Gen7 and Gen7.5 (Ivy Bridge, Bay Trail, Haswell) | 8 | 11179 | gaps | 1 | 1 | 8 | 1 |
| [Gen8Broadwell](Intel/Gen8Broadwell.md) | Intel Gen8 (Broadwell, Cherry Trail/Braswell): execlists, 48-bit PPGTT, render state | 9 | 13755 | sufficient | 9 | 0 | 2 | 0 |
| [Gen9Skylake](Intel/Gen9Skylake.md) | Intel Gen9/9.5 (Skylake, Broxton/Apollo Lake, Kaby Lake, Coffee Lake, Gemini Lake, Comet Lake) | 9 | 13926 | gaps | 4 | 1 | 4 | 0 |
| [Gen11IceLake](Intel/Gen11IceLake.md) | Intel Gen11 (Ice Lake, Elkhart Lake, Jasper Lake) | 9 | 4963 | sufficient | 9 | 0 | 5 | 0 |
| [Gen12XeLP](Intel/Gen12XeLP.md) | Intel Gen12 Xe-LP (Tiger Lake, Rocket Lake, DG1, Alder Lake, Raptor Lake): aux-table/CCS, engines, render state | 7 | 11792 | gaps | 5 | 2 | 3 | 0 |
| [XeHPG](Intel/XeHPG.md) | Intel Xe-HPG/Xe-LPG, graphics version 12.5-12.7x (DG2/Arc Alchemist, Meteor Lake, Arrow Lake): flat CCS, local memory, ray tracing structures, compute engine | 9 | 14384 | sufficient | 11 | 0 | 3 | 0 |
| [Xe2Xe3](Intel/Xe2Xe3.md) | Intel Xe2 and Xe3 (Lunar Lake, Battlemage, Panther Lake and later) | 10 | 8219 | gaps | 5 | 5 | 3 | 2 |
| [MemoryAndSubmission](Intel/MemoryAndSubmission.md) | Intel GPU memory and command submission across generations: GGTT/PPGTT entry formats, stolen memory, fences, ring-buffer submission, execlists and logical ring context layout, forcewake domains and tables, RPS/RC6, engine reset, i915 and xe uAPI | 11 | 10528 | sufficient | 1 | 1 | 2 | 0 |
| [GuCHuC](Intel/GuCHuC.md) | Intel GuC, HuC, GSC and DMC-adjacent microcontroller firmware: image format, upload, GuC ADS, CT buffers and H2G/G2H messages, GuC submission, SLPC, GuC log, HuC authentication, GSC proxy | 4 | 2927 | sufficient | 6 | 0 | 7 | 0 |
| [DisplayLegacy](Intel/DisplayLegacy.md) | Intel display engine for Gen2 to Gen8 (pipes, primary/sprite/cursor planes, DPLLs, FDI and PCH, LVDS, CRT, SDVO, TV, HDMI, DP and link training, GMBUS, panel power sequencing, watermarks, FBC, VLV/CHV DPIO and DSI) | 9 | 6667 | gaps | 7 | 3 | 1 | 0 |
| [DisplaySkylakeAndLater](Intel/DisplaySkylakeAndLater.md) | Intel display engine for Gen9 and later, including Xe (universal planes, scalers, DDI, DPLL manager, combo/MG/Dekel/C10/C20/Snps PHYs, Type-C, power wells, DMC firmware, DBUF and SAGV watermarks, DSC, PSR, VRR, HDCP, MST, DSI, CDCLK, color management, bw params) | 10 | 11103 | sufficient | 4 | 9 | 2 | 0 |
| [ExecutionUnitIsa](Intel/ExecutionUnitIsa.md) | Intel execution unit (EU) shader instruction set for Gen4 to Xe3: instruction encodings (native and compacted), registers and regions, opcodes, message/SEND descriptors for sampler, data port, URB, thread payload layouts per stage | 6 | 8254 | gaps | 13 | 4 | 2 | 0 |

## AMD

| Document | Covers | Files | Lines | Verdict | HW | None | Skip | Left |
|---|---|---:|---:|---|---:|---:|---:|---:|
| [R300](AMD/R300.md) | ATI/AMD R300, R400, R500 and the RS4xx-RS7xx integrated parts: registers, CP packets, vertex and fragment program encodings, radeon KMS bring-up for these chips | 8 | 5489 | gaps | 4 | 4 | 2 | 1 |
| [R600R700](AMD/R600R700.md) | AMD R600 and R700 (HD 2000-4000): registers, PM3 packets, shader bytecode (CF, ALU, TEX, VTX), state, radeon KMS bring-up | 9 | 7728 | sufficient | 3 | 3 | 2 | 0 |
| [EvergreenNorthernIslands](AMD/EvergreenNorthernIslands.md) | AMD Evergreen, Northern Islands/Cayman and Trinity/Richland (HD 5000-6000): registers, packets, bytecode differences from R600, compute, radeon KMS bring-up, DPM | 8 | 9488 | sufficient | 9 | 4 | 1 | 0 |
| [RadeonKmsCore](AMD/RadeonKmsCore.md) | The radeon kernel driver common parts for R300 to Sea Islands: GART, CP ring and IB, command-stream checking, interrupts, legacy and AVIVO/DCE display via ATOM tables, PLLs, I2C, DP, power management, UVD/VCE in radeon | 8 | 10229 | gaps | 8 | 2 | 1 | 0 |
| [SouthernSeaIslands](AMD/SouthernSeaIslands.md) | AMD GFX6 and GFX7 (Southern Islands, Sea Islands, Kaveri/Kabini): registers, PM4, state, memory, both radeon and amdgpu support | 14 | 16226 | sufficient | 2 | 0 | 0 | 1 |
| [VolcanicIslandsPolaris](AMD/VolcanicIslandsPolaris.md) | AMD GFX8 (Tonga, Fiji, Carrizo, Stoney, Polaris) | 10 | 12796 | gaps | 6 | 2 | 3 | 0 |
| [Vega](AMD/Vega.md) | AMD GFX9 (Vega 10/12/20, Raven, Picasso, Renoir, Cezanne, Arcturus) | 9 | 9886 | sufficient | 1 | 0 | 1 | 0 |
| [Navi1x](AMD/Navi1x.md) | AMD GFX10 RDNA1 (Navi 10/12/14, Cyan Skillfish): NGG, registers, state | 10 | 11771 | gaps | 5 | 1 | 1 | 0 |
| [Navi2x](AMD/Navi2x.md) | AMD GFX10.3 RDNA2 (Navi 21/22/23/24, Van Gogh, Rembrandt, Mendocino): ray tracing, VRS, registers, state | 7 | 6883 | sufficient | 7 | 1 | 5 | 0 |
| [Navi3x](AMD/Navi3x.md) | AMD GFX11 and GFX11.5 RDNA3 (Navi 31/32/33, Phoenix, Hawk Point, Strix Point, Strix Halo, Krackan): MES scheduling, registers, state | 8 | 10753 | sufficient | 7 | 0 | 2 | 0 |
| [Navi4x](AMD/Navi4x.md) | AMD GFX12 RDNA4 (Navi 44/48) and newer IP in the tree (gfx13) | 13 | 15730 | gaps | 3 | 7 | 2 | 0 |
| [AmdgpuCore](AMD/AmdgpuCore.md) | The amdgpu kernel driver common parts: device bring-up order, IP discovery table, register access (direct, PCIE/SMC/UVD/DIDT indirect, RLC-mediated, SR-IOV), GMC and GPU VM page tables and PTE flags, rings and IB submission, PM4 packet encoding, SDMA packets, interrupt handler rings, fences, GPU reset, doorbells, MES, user queues, amdgpu uAPI | 9 | 11664 | sufficient | 3 | 1 | 2 | 0 |
| [FirmwarePspSmu](AMD/FirmwarePspSmu.md) | AMD GPU firmware and power: firmware file names and headers per chip, PSP (ring, commands, TA loading, firmware load order), RLC, CP microcode load, SMU/SMC message protocol and tables per generation (powerplay, swsmu), DPM, fan and thermal, clock and power gating | 10 | 26449 | gaps | 2 | 0 | 1 | 1 |
| [AtomBios](AMD/AtomBios.md) | AMD ATOM BIOS: ROM location and validation, master command and data tables, the command-table bytecode interpreter (every opcode, addressing mode and IIO), the data tables drivers read (firmware info, object/display path, voltage, powerplay, VRAM, GPIO/I2C), atomfirmware v2 tables | 6 | 16143 | gaps | 1 | 10 | 3 | 0 |
| [DisplayCore](AMD/DisplayCore.md) | AMD display core (DC) for DCE 6-12 and DCN 1.0 to 4.x: resource pools, OTG/timing generator, HUBP, DPP, MPC, OPP, DSC, DWB, clock sources and DCCG, link encoders, stream encoders, DP link training, HDMI, eDP/backlight/ABM, DMUB firmware and its command interface, bandwidth validation (DML at the level a driver needs), hot plug, register layout per DCN version | 13 | 35352 | gaps | 4 | 2 | 2 | 1 |
| [VideoCodecs](AMD/VideoCodecs.md) | AMD video engines: UVD, VCE, VCN (1.0 to 5.x) and JPEG: firmware load, rings, message and feedback buffers, decode/encode command formats used by Mesa | 9 | 10097 | gaps | 7 | 3 | 1 | 1 |
| [GcnShaderIsa](AMD/GcnShaderIsa.md) | AMD GCN/RDNA shader machine instruction set for GFX6 to GFX12 as Mesa ACO emits it: instruction formats and encodings, every opcode and its per-generation encoding, registers, shader ABI per stage (input registers, descriptor and user-data SGPRs, SPI_SHADER_* setup, NGG), shader binary layout and upload | 6 | 8763 | gaps | 2 | 3 | 1 | 0 |

## Nvidia

| Document | Covers | Files | Lines | Verdict | HW | None | Skip | Left |
|---|---|---:|---:|---|---:|---:|---:|---:|
| [NV30NV40](Nvidia/NV30NV40.md) | NVIDIA NV30 and NV40 families (Rankine, Curie; GeForce FX to 7): PFIFO, PGRAPH and context, 3D object methods, vertex/fragment program encodings, the NV04-style display the kernel uses for them | 8 | 6484 | gaps | 4 | 0 | 1 | 1 |
| [NV50Tesla](Nvidia/NV50Tesla.md) | NVIDIA NV50 family (Tesla; G80 to GT2xx, MCP7x): PFIFO, PGRAPH context generation, 3D/2D/M2MF class methods, state, video engines | 7 | 7100 | sufficient | 5 | 3 | 8 | 0 |
| [NVC0Fermi](Nvidia/NVC0Fermi.md) | NVIDIA NVC0 family (Fermi; GF100 to GF119): PFIFO playlists, PGRAPH with FUC firmware, class methods, state | 9 | 7151 | gaps | 14 | 4 | 5 | 0 |
| [NVE0Kepler](Nvidia/NVE0Kepler.md) | NVIDIA NVE0 family (Kepler; GK104 to GK208): runlists, PGRAPH, class methods, clocks and voltage | 8 | 7675 | gaps | 7 | 5 | 7 | 0 |
| [MaxwellPascal](Nvidia/MaxwellPascal.md) | NVIDIA Maxwell and Pascal (GM107, GM200, GP100, GP10B): signed firmware, secure boot (ACR), PGRAPH and FIFO differences, class methods | 8 | 6736 | gaps | 13 | 4 | 5 | 0 |
| [TuringAndLater](Nvidia/TuringAndLater.md) | NVIDIA Turing, Ampere, Ada and Blackwell (TU102+, GA100+, AD10x, GB20x) as NVK and nouveau/nova drive them: channels, USERD and work submission, hardware classes and methods NVK uses, MMU, image layouts (NIL), MME macros | 10 | 16461 | gaps | 7 | 4 | 8 | 0 |
| [GspRm](Nvidia/GspRm.md) | NVIDIA GSP-RM firmware: FWSEC and booter stages, radix-3 firmware mapping, WPR metadata, the libos boot arguments, message queues and RPC framing, the RM alloc/control/event calls nouveau and nova make (per firmware version 535 and 570), display and fifo through RM, suspend/resume, FSP boot on newer chips | 7 | 9622 | gaps | 4 | 3 | 2 | 1 |
| [Falcon](Nvidia/Falcon.md) | NVIDIA Falcon microcontrollers and the firmware around them: falcon registers and versions, loading code/data (PIO, DMA, HS/LS, boot ROM), PMU, SEC2, NVDEC, ACR load-and-verify flows, message queues, memx scripts, FUC-based PGRAPH/PMU firmware interfaces | 4 | 3365 | gaps | 1 | 1 | 7 | 0 |
| [VideoBios](Nvidia/VideoBios.md) | NVIDIA video BIOS: locating and shadowing the ROM, PCIR and image chain, BMP and BIT tables, DCB, connector, GPIO, I2C, the init script interpreter (every opcode), PLL limits, performance/voltage/thermal/fan tables, display output and DP tables, timing and memory training tables | 4 | 3602 | gaps | 9 | 5 | 4 | 0 |
| [DisplayEvo](Nvidia/DisplayEvo.md) | NVIDIA display: NV04-style CRTC/RAMDAC, and the NV50+ display engine (EVO and NVDisplay): core, base, overlay, cursor and window channels, their methods per class, supervisor interrupts and the modeset state machine, DAC/SOR/PIOR, DP link training and AUX, HDMI, I2C, backlight, hot plug | 5 | 10584 | gaps | 3 | 8 | 2 | 1 |
| [MemoryAndFifo](Nvidia/MemoryAndFifo.md) | NVIDIA memory and channel infrastructure across generations: instance memory, BAR management, MMU page-table formats per generation, VRAM detection and allocation, PFIFO channel structures (RAMFC, RAMHT, RAMIN, USERD), runlists, pushbuffer and method encoding (all header formats), fences/semaphores, fault handling and recovery, nouveau uAPI (legacy and VM_BIND/EXEC) | 3 | 6322 | sufficient | 8 | 3 | 12 | 0 |
| [ShaderIsa](Nvidia/ShaderIsa.md) | NVIDIA shader instruction sets as Mesa emits them: NV50, NVC0/GK110 and GM107+ encodings (every opcode and operand form), register and constant-buffer conventions, shader program headers (SPH), plus NAK specifics for NVK | 9 | 17243 | gaps | 9 | 2 | 7 | 0 |
| [Tegra](Nvidia/Tegra.md) | NVIDIA Tegra graphics: host1x channels and syncpoints, gr2d, gr3d, VIC, the Tegra display controller, HDMI/DSI/SOR outputs, and the Tegra K1/X1 GPUs (GK20A, GM20B, GP10B) under nouveau | 9 | 16678 | gaps | 3 | 7 | 3 | 1 |

## Qualcomm

| Document | Covers | Files | Lines | Verdict | HW | None | Skip | Left |
|---|---|---:|---:|---|---:|---:|---:|---:|
| [AdrenoA2xx](Qualcomm/AdrenoA2xx.md) | Qualcomm Adreno A2xx (A200, A205, A220): registers, command stream, binning, the ir2 shader instruction set | 6 | 4007 | sufficient | 6 | 3 | 1 | 0 |
| [AdrenoA3xx](Qualcomm/AdrenoA3xx.md) | Qualcomm Adreno A3xx (A305, A306, A320, A330) | 4 | 4240 | sufficient | 0 | 0 | 0 | 16 |
| [AdrenoA4xx](Qualcomm/AdrenoA4xx.md) | Qualcomm Adreno A4xx (A405, A420, A430) | 4 | 4172 | gaps | 5 | 5 | 12 | 0 |
| [AdrenoA5xx](Qualcomm/AdrenoA5xx.md) | Qualcomm Adreno A5xx (A505 to A540): registers, preemption, power (GPMU), zap shader, state, LRZ | 5 | 4812 | sufficient | 0 | 0 | 0 | 13 |
| [AdrenoA6xx](Qualcomm/AdrenoA6xx.md) | Qualcomm Adreno A6xx (A610 to A690, all sub-generations): registers, hardware init and protect tables, state groups, binning/GMEM/sysmem, LRZ, UBWC, descriptors, preemption | 6 | 5202 | gaps | 1 | 3 | 3 | 1 |
| [AdrenoA7xx](Qualcomm/AdrenoA7xx.md) | Qualcomm Adreno A7xx (A702, A725, A730, A740, A750, X1-85): differences from A6xx, BV/BR pipes and concurrent binning, registers, init | 5 | 7367 | gaps | 1 | 4 | 9 | 0 |
| [AdrenoA8xx](Qualcomm/AdrenoA8xx.md) | Qualcomm Adreno A8xx (A830, A840, X2): registers, slices, init, differences from A7xx | 10 | 11550 | gaps | 2 | 1 | 2 | 1 |
| [AdrenoGmu](Qualcomm/AdrenoGmu.md) | Adreno firmware and power for A6xx and later: SQE and GMU firmware formats and loading, GMU registers and boot, HFI messages and tables, RPMh votes, OOB requests, frequency scaling, zap shader/secure mode, hardware clock gating, IFPC, GMU-wrapper devices, crash dumper | 5 | 4655 | sufficient | 11 | 0 | 6 | 0 |
| [AdrenoCommandStream](Qualcomm/AdrenoCommandStream.md) | Adreno command stream common to all generations: ringbuffer and RPTR/WPTR, PM4 packet types 0/2/3/4/7 and parity, every CP opcode with its payload, CP_SET_DRAW_STATE, visibility streams, IBs, CP_INIT, the msm GEM/submit/VM_BIND uAPI, IOMMU page tables and per-process pagetable switching, fault handling and recovery | 3 | 3357 | gaps | 10 | 6 | 9 | 0 |
| [Ir3ShaderIsa](Qualcomm/Ir3ShaderIsa.md) | Adreno A3xx-A8xx shader instruction set (ir3): every instruction category and encoding, registers, constants, shader linkage registers and calling conventions per stage, shader object layout and upload | 3 | 2362 | gaps | 10 | 1 | 8 | 0 |
| [DisplayMdpDpu](Qualcomm/DisplayMdpDpu.md) | Qualcomm display: MDSS, MDP4, MDP5 and DPU (CTL, LM, SSPP, DSPP, INTF, PINGPONG, DSC, WB, VBIF), the hardware catalog per SoC, DSI host and PHYs, HDMI, DisplayPort controller and link training | 12 | 12303 | gaps | 12 | 4 | 1 | 0 |
| [CloudAi100](Qualcomm/CloudAi100.md) | Qualcomm Cloud AI 100 (AIC100) accelerator: MHI bring-up, boot stages and firmware, control (NNC) and data (DBC) paths, request/response queue formats, uAPI, and what the Mesa earthqaic driver does on top | 3 | 3457 | gaps | 8 | 7 | 9 | 0 |

## Arm

| Document | Covers | Files | Lines | Verdict | HW | None | Skip | Left |
|---|---|---:|---:|---|---:|---:|---:|---:|
| [MaliUtgard](Arm/MaliUtgard.md) | Arm Mali Utgard (Mali-400, Mali-450): GP and PP processors, L2 cache, MMU, PMU, DLBU/BCAST, job formats, PLBU and render-state commands, the GP and PP shader instruction sets | 5 | 3047 | gaps | 13 | 13 | 3 | 0 |
| [MaliMidgard](Arm/MaliMidgard.md) | Arm Mali Midgard (T600 to T880; architecture v4, v5): job manager, MMU, job chain descriptors, tiler, framebuffer descriptors, textures/AFBC, quirks | 6 | 6158 | sufficient | 2 | 1 | 17 | 0 |
| [MaliBifrost](Arm/MaliBifrost.md) | Arm Mali Bifrost (G31, G51, G52, G71, G72, G76; architecture v6, v7): job manager, descriptors, tiler heap, IDVS, quirks | 4 | 5442 | sufficient | 6 | 2 | 11 | 0 |
| [MaliValhallJm](Arm/MaliValhallJm.md) | Arm Mali Valhall with the job manager (G57, G77, G78 and similar; architecture v9): descriptors, malloc IDVS, resource tables, differences from Bifrost | 4 | 4355 | gaps | 3 | 2 | 10 | 0 |
| [MaliValhallCsf](Arm/MaliValhallCsf.md) | Arm Mali Valhall and 5th-gen with the command-stream frontend (G310, G510, G610, G710, G615, G715, G720, G725 and later; architecture v10 to v15): MCU firmware format and boot, global/group/queue interfaces, scheduler, CS instruction set, tiler heaps, MMU and AS, power, panthor and tyr uAPI | 3 | 8492 | gaps | 1 | 4 | 6 | 0 |
| [MaliShaderIsa](Arm/MaliShaderIsa.md) | Arm Mali shader instruction sets: Midgard (ALU/load-store/texture words, bundles), Bifrost (clauses, tuples, every instruction encoding), Valhall (64-bit instructions, every opcode), shader ABI and varyings/attributes linkage | 10 | 18684 | gaps | 9 | 1 | 9 | 0 |
| [EthosU](Arm/EthosU.md) | Arm Ethos-U65/U85 NPUs: registers, command stream opcodes, job submission, memory regions, uAPI | 5 | 4022 | sufficient | 4 | 2 | 1 | 0 |

## Broadcom

| Document | Covers | Files | Lines | Verdict | HW | None | Skip | Left |
|---|---|---:|---:|---|---:|---:|---:|---:|
| [VideoCoreIV](Broadcom/VideoCoreIV.md) | Broadcom VideoCore IV 3D (Raspberry Pi 0-3): V3D registers, binner and render control lists (every packet), tile binning memory, shader records, QPU instruction set, texture formats (T-format/LT), validation, uAPI | 3 | 2192 | sufficient | 0 | 0 | 0 | 8 |
| [VideoCoreVIandVII](Broadcom/VideoCoreVIandVII.md) | Broadcom V3D 3.3, 4.1, 4.2 and 7.1 (Raspberry Pi 4 and 5): registers, MMU, control lists (every packet per version), tile state and allocation, TFU, CSD compute, cache, QPU instruction set, UIF textures, job scheduling, uAPI | 4 | 4657 | sufficient | 0 | 0 | 0 | 17 |
| [Vc4Display](Broadcom/Vc4Display.md) | Broadcom VC4/VC5/VC6 display pipeline: HVS (display lists, dlist words per generation, scaling, FIFOs, muxing), pixel valves, HDMI (and PHY, audio, CEC), DSI, DPI, VEC, TXP writeback, firmware KMS handover | 6 | 4420 | sufficient | 10 | 1 | 7 | 0 |

## Vivante

| Document | Covers | Files | Lines | Verdict | HW | None | Skip | Left |
|---|---|---:|---:|---|---:|---:|---:|---:|
| [GCSeries](Vivante/GCSeries.md) | Vivante GC series GPUs (GC400 to GC7000, GC8000 variants): chip identification and feature words, hardware database, registers and state map, command stream (FE commands), MMUv1 and MMUv2, reset and clock control, events and interrupts, tile status, resolve/blit engines, texture layouts, the shader instruction set, uAPI | 6 | 5475 | gaps | 11 | 5 | 9 | 0 |
| [VipNpu](Vivante/VipNpu.md) | Vivante/VeriSilicon VIP NPUs (VIPNano-QI, VIPNano-SI+ and similar) as Mesa etnaviv drives them: NN and TP engine registers, operation descriptors, weight/coefficient compression format, command stream | 4 | 2656 | gaps | 6 | 7 | 7 | 0 |

## Imagination

| Document | Covers | Files | Lines | Verdict | HW | None | Skip | Left |
|---|---|---:|---:|---|---:|---:|---:|---:|
| [PowerVrRogue](Imagination/PowerVrRogue.md) | Imagination PowerVR Rogue and later (Series6 to IMG B/D-series as supported): registers, firmware image formats and boot (META, MIPS, RISC-V), firmware interface (KCCB, CCBs, HWRT, free lists, contexts), MMU, control stream and PPP/PDS state, PDS programs, geometry/fragment/compute/transfer jobs, the shader instruction set as pco emits it, power, uAPI | 16 | 12707 | gaps | 5 | 5 | 2 | 0 |

## Apple

| Document | Covers | Files | Lines | Verdict | HW | None | Skip | Left |
|---|---|---:|---:|---|---:|---:|---:|---:|
| [Agx](Apple/Agx.md) | Apple AGX GPUs (G13, G14 and variants in M1/M2-class SoCs) as Mesa asahi drives them: command/control stream structures, descriptors (genxml), tiler and render target layouts, USC/uniform and sampler state, the AGX shader instruction set, texture layouts and compression, the asahi uAPI (the kernel driver is not in mainline; say what the kernel side must do as far as the uAPI and Mesa reveal it) | 5 | 10100 | gaps | 9 | 6 | 6 | 1 |

## Virtual

| Document | Covers | Files | Lines | Verdict | HW | None | Skip | Left |
|---|---|---:|---:|---|---:|---:|---:|---:|
| [VirtioGpu](Virtual/VirtioGpu.md) | virtio-gpu: device configuration and feature bits, control and cursor queues, every command and response (2D, 3D/virgl, blob resources, context init, capsets), the virgl command stream encoding, Venus and native-context (vdrm) transports, cross-domain, EDID, the virtio-gpu uAPI | 9 | 9134 | sufficient | 7 | 0 | 0 | 0 |

## VMware

| Document | Covers | Files | Lines | Verdict | HW | None | Skip | Left |
|---|---|---:|---:|---|---:|---:|---:|---:|
| [Svga](VMware/Svga.md) | VMware SVGA II / SVGA3 device: PCI resources, registers, capability bits, FIFO and command buffers, every 2D and 3D command (legacy, guest-backed objects, DX), shader bytecode transport, MOBs and OTables, cursor, screen objects/screen targets, interrupts, the vmwgfx uAPI | 8 | 9627 | sufficient | 6 | 2 | 13 | 0 |

## Rockchip

| Document | Covers | Files | Lines | Verdict | HW | None | Skip | Left |
|---|---|---:|---:|---|---:|---:|---:|---:|
| [RknnNpu](Rockchip/RknnNpu.md) | Rockchip RK3588-class NPU (NVDLA-derived) as the rocket driver drives it: cores, registers, job and task format, register command lists, memory/IOMMU, uAPI, how Mesa compiles operations into register writes | 2 | 1409 | sufficient | 0 | 0 | 0 | 18 |

## Remaining gaps by document

### Intel/Gen3

**No public source**

- IPEIR (0x2088) field layout on Gen2/Gen3
- MOD sign handling; EXP/LOG/RCP/RSQ precision and rounding
- Fog constants: signedness and out-of-range behaviour (scale known); whether Gen2 uses the Gen3 scale
- Field layouts of chroma key, 4x4 filter coefficients, 6x5 mono filter, map palette load; Gen3 palette selection
- Bump-map texel use, DIB and zone-init primitives, 4:2:2 render-target write behaviour
- MS2 bit 31 untrusted surface and MS4 bit 8 'right' mip layout geometry
- Guard band beyond the 2048 coordinate range
- Gen2 PGTBL_ER clearing method
- Gen2 PGTBL_ER layout: igt and i810_reg.h decodings disagree
- 865G single-page limit for chained batch targets
- Gen3 MPEG: macroblock advance, skipped macroblocks, program selection/retain, slice-level VLD/IDCT, abort/mismatch/subsample fields, 5-vector form, tff=0 behaviour (Gen3.MpegMC.md section 7)
- Gen2 3D: arg3/0 and counter-stage select positions, BLEND_AND_ADD/MODULATE_*_AND_ADD formulas, 830/845G LOD field overlap, palettes, map info/filter packets, depth-offset vertex dword, S2 and TMnS2 base-level field widths (Gen3.Gen2Render.md section 10)

**Needs a hardware test**

- MCHBAR mirror with window disabled
- MSI on G33/Pineview
- BBADDR validity on Gen2
- GTT entries surviving GDRST
- Load indirect header length total-2 (emitters) vs total-1 (libdrm decoder)
- Output-swizzle MOV OC register number 0 (headers, MPEG client) vs Mesa's 8
- MI_FLUSH bit 3/4 naming (Linux vs xf86-video-intel)
- Row/byte order inside Gen2 Y tiles
- Nothing in the document has been run on hardware

**Not needed by a driver**

- INSTPM bits other than 5/9/11/12, CACHE_MODE_0, i830 DEBUG_RESET and D_STATE reset bit
- Gen2/Gen3 binner (zone renderer) registers and commands

### Intel/Gen4Gen5

**No public source**

- G4X/ILK stolen-reserved 'address 1' field and whether ILK uses ELK_STOLEN_RESERVED (driver needs only the base)
- Ironlake DRPS start point fmax+fmin-fstart vs fstart (mainline formula works)
- Ironlake energy counter width
- Render standby enabling sequence on 965GM (power context) and Ironlake (RSTDBYCTL); drivers leave it off
- Ironlake logical context image layout (hang-dump decoding only)

**Needs a hardware test**

- BAR 0 size on G4X/ILK (PRM 1 MiB vs mainline 4 MiB)
- RING_WAIT release by writing CTL bit 11
- TIMESTAMP rate and width (PRM, mainline, Mesa disagree)
- URB_FENCE 64-byte crossing erratum
- PWRCTXA presence on GM45/Ironlake
- CACHE_MODE_0 bit 8 (PRM reserved, mainline sets) and bit 5 on 965
- Nothing in the document or companions tested on hardware

**Not needed by a driver**

- INSTPS encoding (implementation specific)
- _3D_CHICKEN 0x2084 bits (reserved in PRM maps)
- GM45 per-process context layout dwords 300-314 (mode never used)
- VC-1 decode and AVC-IT/AVC-MC/VC1-IT per-macroblock data and payloads (only for writing new decode kernels)
- Media interface descriptor GRF-block field contradiction (15 always valid)

**Covered by another document**

- VS/pixel thread payloads, URB write header, FF_SYNC, shared-function messages (ExecutionUnitIsa.md 11.11, 11.12.8-11.12.9 verified to cover Gen4/5)

### Intel/Gen6SandyBridge

**No public source**

- VME message format (motion-estimation unit messages, search controls, write-back); only partial use in intel-vaapi-driver shaders/vme/*.asm
- MFD_IT_OBJECT (IT decode level) and interlaced VC-1 programming; only command layouts known, no MFX chapter in the published PRM, no driver uses them

**Needs a hardware test**

- RPSTAT1 0xA01C field layout (Linux 14:8 vs Mesa/igt 14:7 + 6:0)
- Integer-format border colour behaviour
- VCS HWS_PGA 0x14080 (Linux) vs 0x4180 (PRM)
- Semaphore signalling command (LRI vs MBOX update), strict greater-than compare, RING_CTL bit 10 release
- Per-context PPGTT directories on SNB
- VCS/BCS timestamp rate (80 ns vs 640 ns)
- Blitter 29-bit base address limit vs 2 GiB GTT
- Threads per EU (PRM 4/5 vs Mesa 6)

**Not needed by a driver**

- Golden-state pixel-shader kernel not disassembled (never runs)
- DCLK MCHBAR 0x145E04 existence on SNB
- Aperture (BAR2) sizes per board/firmware option vs PRM 64-512 MiB table

**Covered by another document**

- Shader ISA, payloads and messages other than VME
- Display engine, MI_DISPLAY_FLIP/MI_WAIT_FOR_EVENT flipping, FBC (DisplayLegacy.md)

### Intel/Gen7IvyBridgeHaswell

**Not attempted**

- Registers companion generator groups some fields under a neighbouring register (tooling defect; the main document takes precedence)

**No public source**

- Bay Trail-specific video engine differences (the VA driver uses Ivy Bridge paths)

**Needs a hardware test**

- Whole document unrun on Ivy Bridge, Bay Trail and Haswell; BCS/VECS fault register 0x4294 vs 0x4394; Haswell PPGTT bit 11; MI_RS_CONTROL in an unprivileged batch; VEBOX field widths; JPEG_HUFF_TABLE_STATE length 53 vs 831; triggers of the Gen7 concurrent-MMIO hang

**Not needed by a driver**

- Render logical context image internal layout (only size known)
- HiZ buffer bit contents
- MCS per-sample bit assignment (0 and all-ones known; sampler decodes the rest)
- Bay Trail S0ix saved-register meanings (saved/restored as opaque values)
- Haswell resource streamer programming model, pool sizing, BINDING_TABLE_EDIT_ENTRY pointer unit/base. Linux disables the feature. The mesa-dev 2013-2015 i965 patches could not be fetched (403/Anubis).
- VEBOX DN/DI, STD/STE, ACE, TCC field semantics; gamut/vertex tables; statistics layout. The driver's defaults work.
- Cause of the Ivy Bridge JPEG workaround (the sequence itself is fully documented)
- L3 rows above 2047 / banks above 3 not expressible in the remap table

### Intel/Gen8Broadwell

**Needs a hardware test**

- CSB write-pointer dword in status page: PRM 0x1e vs Linux 0x1f (Linux followed)
- EXECLIST_STATUS fields other than 15:14 and context ID (GVT-g model only)
- GGTT entries surviving a full GDRST reset
- Preemption on ELSP write at an arbitration point on Gen8
- Cherryview 56 vs 42 compute threads per subslice on 16-EU parts
- VEBOX_SURFACE_STATE length 6 (vaapi) vs 7 (media driver, DW6 reserved)
- Blitter lengths, XY_PAT_BLT_IMMEDIATE and BCS_SWCTRL Y-tiling never run in this project
- Derived EU_PERF_CNT_CTL positions confirmed by programming one event by hand
- Nothing run on real Broadwell/Cherryview hardware; checklist in section 18 is the test plan

**Not needed by a driver**

- MFX_PIPE_MODE_SELECT DW2 non-zero bit meanings (media driver layout and vaapi comments disagree; both drivers write 0)
- EU_PERF_CNT_CTL field widths beyond 4 bits and bits 31:24 (PRM Vol 2c not readable; every metric set fits the derived fields)

### Intel/Gen9Skylake

**No public source**

- Media EU kernels (VME, scaling, HEVC/VP9/MPEG-2/VP8 VME encode, BRC): binary blobs in both media drivers with no source; only their interfaces are implied by the drivers' C structures. Decode, VDEnc AVC, JPEG encode, VEBOX and SFC are fully described.

**Needs a hardware test**

- 2 MiB/1 GiB PPGTT pages with the GTT cache off, and which of the PRM's two conflicting entry tables is right
- SKL GT4 query workaround fix 2 (flush-enable on the following PIPE_CONTROL)
- Yf/Ys surfaces, MSAA Ys swizzle and Ys/Yf mip tails (layout recorded from PRM Vol 5; no reference driver uses them on Gen9 outside display)
- Media decode/encode/VEBOX/SFC sequences as written in Gen9Skylake.Media.md, and the document as a whole: nothing has run on real hardware

**Not needed by a driver**

- Pooled EU MEDIA_POOL_STATE dword 2 field layout: a driver always writes 0x00777000 and the hardware derives the fused setups itself. Searched again: Linux, Mesa, mesa-amber, both media drivers, compute-runtime, IGC, SKL/KBL/LKF PRMs.
- HiZ block and lossless-compressed cache-line formats: drivers only create, clear and resolve these through the hardware, and those operations are documented.
- HuC firmware kernel set and BRC tuning-table meaning: defined by the firmware build. The descriptor numbers and DMEM layouts are documented.
- Registers companion Part A: 148 rows tagged 'none' (later/earlier-platform, debug and unused chicken registers); every register a Gen9 code path uses is documented and tagged.

### Intel/Gen11IceLake

**Needs a hardware test**

- CTX_TIMESTAMP rate: 13.75 MHz (Linux) vs 12.5 MHz (igt) vs TIMESTAMP/8 (ICL PRM Vol 2c)
- Device 0x8A70 topology (GT level, EUs, L3 banks), to be read from the fuse registers
- PCODE mailbox minimum request spacing, and whether RP_DOWN_TIMEOUT raises its event on Gen11
- MG PLL spread-spectrum modulation: formulas documented, never run by any driver
- XY_FAST_COPY_BLT with Tile-X on Gen11 (igt says unsupported; SKL/LKF PRMs and the Linux selftest say supported)
- Chroma-key transparency range mode: the Gen4 encoding has not been confirmed on Gen11
- Wa_1209644611 height boundary for fast copy
- RESET_CTL bit 2: reserved in the PRM, catastrophic error in Linux
- Nothing in the document has been run on Gen11 hardware by this project

**Not needed by a driver**

- Device 0x8A70 product identity: absent from Mesa, mesa-amber, intel-media-driver, intel-vaapi-driver and compute-runtime. A driver takes the topology from the fuses.
- Which MOCS entry XY_FAST_COPY_BLT uses on Gen11 (no BLIT_CCTL); defined in practice because every entry of the blitter MOCS table is programmed
- Units of the CXT_EL_OFFSET ring-context and CSFE sizes (Vol 8 suggests cache lines); the register must not be written
- HuC kernel DMEM structures, encoder rate-control algorithms, unnamed status-register bits
- Bit patterns behind the ten XY_MONO_PAT_FIXED_BLT fixed patterns

### Intel/Gen12XeLP

**No public source**

- Gen12XeLP.Registers.md parts 2-3 are filtered by name only, and the GFX_MODE Privilege Check Disable bit position is unknown. TGL PRM Vol 2c is published, but no copy could be read here: the TGL parts are over the size limit and the DG1 copy returned HTTP 403.
- Workaround IDs 14010755945, 1409392000, 14018126777 have no code anywhere and are not in Vol 14

**Needs a hardware test**

- Which aux table the blitter walks on 12.0 (it has invalidate 0x4248 but no base register). Also searched compute-runtime, which has dropped gen12lp.
- What happens when PR_CTR_THRSH expires (interrupt and/or reset)
- PRM inconsistencies in the non-render context image: blitter offsets 0x02200/0x02204, the two-dword offset of the aux section, and whether the saved MI_FORCE_WAKEUP is re-issued on restore
- Whether the 'pitch + 1' media-compression allocation applies to Gen12
- Mesa unprivileged writes (FF_MODE2, CS_CHICKEN1, CS_DEBUG_MODE2, copy-queue 0x4210) dropped; context layouts beyond the kernel's list; MMIO remap 0x4210->0x4290 on VCS2; RPS/OA/PXP/HECI2 sequences never run

**Not needed by a driver**

- Unnamed registers in four render-image LRI groups (0x0d1, 0x43a, 0x78d, 0x7b9)
- Code-level difference of FCV CCS_E and the compressed-data format
- DG1 MEI bus protocol above the HECI2 registers (spoken by the separate MEI driver)

### Intel/XeHPG

**Needs a hardware test**

- MSI-X capability presence on DG2/ATS-M/MTL/ARL (xe MSI-X + memory-based interrupts vs i915 MSI)
- Copy/compute context image register lists (xe vs i915) and hardware-saved context size vs hwconfig key 62
- i915 vs xe choices: DG2 TLB invalidation path, CCS mode/count, ARL stepping-limited workarounds
- Multi-quad BVH leaves (IGC 'last' bit semantics; Mesa writes one quad per leaf)
- Trace-ray control 'instance' behaviour (documented from IGC only)
- Video sequences from the media driver (never run by this project)
- VEBOX IECP state 115 vs 133 dword layout (Xe_HPM header comments vs its structs)
- VP8 decode error count bits of MFX_MB_COUNT (31:18 vs 15:0)
- 35-bit LMTT tables on ATS-M below 32 GiB / 37-bit above
- OA, PXP and SR-IOV documented from xe only
- No part of the document has been tested on hardware

**Not needed by a driver**

- DG2 per-unit GT/SoC hardware error registers (only device error source registers known); both Linux drivers run DG2 by logging and clearing the source bits, as 14.3 says
- MemHit hit-group record pointer units (IGC 16 B vs Mesa comment 32 B for the high half); no driver or compiler reads it
- Media-driver HuC error mask 0xfffe: defined, read nowhere

### Intel/Xe2Xe3

**Not attempted**

- 19.2: VVC short-format (S2L) HuC DMEM block. Its layout is public as C structures in intel-media-driver decode_vvc_s2l_packet.h (about 400 lines of packed bit fields) but is not transcribed. Long-format VVC decode does not need it
- 19.2 (pre-existing): iris only checked for shared state layout and workaround actions

**No public source**

- 19.3: VVCP/AQM status registers, AQM_HIST_STATE / AQM_HIST_BUFF_ADDR_STATE / AQM_HIST_FLUSH dword layouts and AQM_PIC_STATE DW2-11 meanings (intel-media-driver internal build only; Mesa genxml names only the AVP_PIC_STATE DW64 VDAQM enable bit). Decode histograms therefore cannot be implemented
- 19.3: Crescent Island PMT telemetry (remapper telemetry flag set, no PMT region registered by any source)
- 19.3: whether the CRI system controller or firmware retires VRAM pages after double-bit ECC (Linux only logs and resets; reservation only from debugfs)
- 19.3: DEV_ERR_STAT bits other than 0/16/17, unnamed ERR_STAT_GT bits, GT error vectors 4 and 5
- 19.3 (pre-existing): platform using context-based TLB invalidation, CS_ACC_CTR_THOLD fields, RESOURCE_BARRIER UAV type and AMFS bit

**Needs a hardware test**

- 19.5: media and MERT OA report counter offsets on Xe2+ (from igt only)
- 19.5: EU stall IP unit (8 bytes) and base (Instruction Base Address), assumed only by Mesa's intel_monitor
- 19.5: OA/EU stall/MERT programming, CRI RAS path, device UID, BMG telemetry offsets, all from Linux only
- 19.5: whether Battlemage implements the PVC GT/SoC error registers
- 19.5: VVC, AQM and AV1 4:4:4 sequences from intel-media-driver source only; AV1 4:2:2 tables exist but no feature switch enables them

**Not needed by a driver**

- 19.4: last 32 bytes of the 576-byte PEC64u64 report (no consumer reads them; whole-report copy plus header/counter decode suffices)
- 19.4: order of named PES selectors inside 0x13000-0x137FC (drivers replay metric-file address/value pairs)
- 19.4: unit of VVCP/AV1 row-store cache addresses (memory row-store buffers are always valid; fixed public address values given)

**Covered by another document**

- 19.1: GuC/HuC/GSC protocols, SR-IOV/LMTT, PXP and the CRI system-controller mailbox (checked: GuCHuC.GscServices.md 4.3/4.4 carries the RAS command codes and payloads), display, EU ISA

### Intel/MemoryAndSubmission

**No public source**

- Xe3p (graphics 35.x) beyond what xe sources mention; gen 2 reset (pre-existing)

**Needs a hardware test**

- Execlist submission queue depth beyond two elements (pre-existing)

**Not needed by a driver**

- Gen 9 to 11 command-streamer prefetch across MI_BATCH_BUFFER_START. anv assumes the prefetch does not follow a jump into GPU-written commands; only a code comment says so, and the SKL/KBL PRM volumes 2a, 6 and 7 are silent. A kernel driver never patches batches and does not need the answer.
- Sandy Bridge FORCEWAKE mask half, MTL_STEER_SEMAPHORE re-read, 12.50+ CSB wait detail (pre-existing)

**Covered by another document**

- GuC-mediated paths and SR-IOV; MOCS tables; Ironlake DRPS (pre-existing, linked to GuCHuC.md, GuCHuC.SrIov.md, Gen4Gen5.md and the per-generation documents)

### Intel/GuCHuC

**Needs a hardware test**

- G2G channels: the self-test exchange on a part with two GuCs
- Context-selective TLB invalidation (type 2), which no platform enables
- Access-counter units on discrete Xe2, from the removed 6.8 code
- SLPC shutdown reaching global_state 0 within 5 ms
- v69 interface boot on Alder Lake with the 69.0.3 files
- Nothing in GuCHuC.md or its companions has been checked against real hardware

**Not needed by a driver**

- GuC log event stream: per-build encoding, and the LFD schema (type 0x6000) is not published. A driver only allocates, flushes and saves the log
- SLPC events 2..4 (platform info, display mode, flip complete): the word layout is only in the unmerged 2016 series (patch 13), which lore.kernel.org and patchwork.kernel.org block for automated fetching. No merged driver sends these events
- ADS control_data (0x1010): both drivers write 0 and no source gives a meaning
- HECI_FWSTS3, FWSTS4, FWSTS6 and the FWSTS2 bits other than 3 and 7 are not documented for the GSC
- SLPC hint fields (slpm_perf_mode_hint, slpm_freq_hint in the v69 descriptor) are always written 0; their meaning is unknown
- SR-IOV: the pre-70.12 meaning of SCHED_IF_IDLE (xe requires 70.29.2 or later) and the GuC's internal time division between VFs
- GSC services: PXP non-ARB session types and the sub-session and init-flags fields (drivers write 0); the late-binding OCODE (type 3) payload, which no driver sends

### Intel/DisplayLegacy

**No public source**

- VBT DSI SPI element: target controller and payload semantics
- DSI command-mode frame memory refresh sequence on Valleyview/Cherryview (register fields documented, usage unknown)
- HDCP on Haswell/Broadwell: whether the Skylake per-DDI registers and procedure apply

**Needs a hardware test**

- BGRA555 (DSPCNTR format 3) on Gen2/Gen3: whether it scans out and whether bit 15 is alpha
- Timing register field widths on Gen3, Valleyview/Cherryview and Haswell (no PRM obtainable; Haswell assumed equal to Broadwell)
- HDMI 12 bpc on Valleyview/Cherryview
- Gen2 (i830/i845) IIR/IMR/IER implemented width above bit 15
- Hardware ELD buffer write procedure on Ironlake to Ivy Bridge and Valleyview/Cherryview (fields known; the Broadwell procedure is documented; the audio-component route makes it optional)
- PSR workaround 0479: Linux writes TP2/TP3 code 3, the document follows the intended code 1
- No sequence in DisplayLegacy.md has been run on hardware (DVO, TV, SDVO TV/audio, overlay, DSI interpreter/GPIO/PMIC backlights, eDP DPCD backlight, PSR, MST, audio, C8)

**Not needed by a driver**

- SDVO phase select field meaning (driver writes 9 on Gen3 and 0 on Gen4+ as the reference does)

### Intel/DisplaySkylakeAndLater

**No public source**

- HDCP_REP_CTL M0 select for DDI E before version 12 (Linux 6, its comment says spec 5): the public SKL/ICL register volumes leave out all HDCP registers
- Bit position of the DC3CO 'Display Clock Off Enable' bit on version 12 (TGL register volume returns 404 on Intel's forum; DG1 volume on the xorg mirror returns 403)
- Length of the AUX 'maximum' time-out on display version 13 and 14+
- Battlemage CHICKEN_MISC_2 bit 27 vs bit 0 (the Linux read-modify-write looks swapped)
- POT stride remap for DPT on ADL-P and version 14+
- Combo PHY procmon values for dot-4 / 0.85 V dot-1 and for RKL, DG1, ADL, JSL/EHL
- LSPCON chips other than MCA/Parade, and LSPCON AVI read-back
- Scan-line counter offset on Battlemage-class discrete parts
- Display versions after 35; CMTG beyond Linux's version 35 use

**Needs a hardware test**

- DC3CO behaviour on versions 12-13 (TGL PRM sequence documented)
- PCH hot-plug PME from D3 (live-state recovery documented)
- DSI_CMD_RXCTL bit 16 polarity (register volume describes it both ways)
- DG2 38.4 MHz/SSC PLL tables and the UHBR13.5 div32 disagreement between Linux and the PRM

**Not needed by a driver**

- SNPS_PHY_MPLLB_STATUS/AUX_CNFG/I2C_CNFG/TX_COMMON/TYPEC_STATUS fields (DG2)
- DMC firmware internal save lists and handler programs

**Covered by another document**

- Pre-Skylake display engines (covered by DisplayLegacy.md, Gen2-Gen8, checked)

### Intel/ExecutionUnitIsa

**No public source**

- Gateway functions other than barrier on Gen7.5+ and Gen6/7 codes 3,5,6
- Root/child thread spawning on Gen6 and later
- VME on Gen6/Gen7 (universal fields, wb5/wb6), CRE type 0 on Gen11 in igt, signedness of search-path steps, per-field meaning of the Gen7 VME state cost doublewords
- Width of a0 on Gen4-Gen7

**Needs a hardware test**

- SMOV with a register source 1 (Gen8-Gen11)
- Integer division by zero results (MATH 11-13)
- Gen9-Gen11 non-split SEND bits 88:80 meaning
- Register extended descriptor bit 5 (legacy EOT) on Gen9-Gen11
- SYNC.flush, SYNC.fence and the NoAccSBSet SWSB token semantics
- Xe2 fragment payload W plane coefficients and r1 DW1 bits 3:0
- Xe2 per-polygon r1 fields for third and fourth polygon
- Gen4 negative-1/W flag bit: Mesa tests bit 20, while the 965/Ironlake PRMs say bit 21 (pre-E0) or bit 12 (G45+)
- Media block header FFTID placement on Gen7.5 and later (vaapi DW5 vs igt DW4)
- Media block descriptor bits 10:8 on Gen6 and later (PRM-confirmed only for G45/Gen5)
- Media block widths 33-64 bytes (vISA only)
- Math-macro (mme) operand positions taken from GED only, never run
- All encoding/compaction tables, Xe3 variable GRF count, Gen12.5 long-pipe RegDist, Xe3P encodings, Xe2 64-byte straddle, Skylake register-descriptor bug, JMPI/branch operand forms, sr0.0 layouts, Gen4/5 gateway and spawn payloads, clip/SF/GS kernel headers: documented from source but never run

**Not needed by a driver**

- Gen11 GED mme oddities (source-0 immediate mme combination, 3-src dst subreg 55:54 vs Mesa 55:53)
- Size of s0 on Xe3

### AMD/R300

**Not attempted**

- R300/R400 compiler internals (native-swizzle legalisation, pair scheduling, register allocation). This is software, not hardware; pointers to the Mesa files are given.

**No public source**

- Register 0x20C8 written as 0 at the end of the R500 ring start: no name or purpose in any source (kernel, Mesa, xf86-video-ati and 6.14.6, mesa-amber, libdrm). The AMD R5xx documents could not be fetched: x.org/freedesktop returned 403, the web archive was blocked and the Scribd copy has no body text. A driver reproduces the write.
- US_FC_INT_CONST KG and KB field meanings (R500 loop start and step). Named in the Mesa header, never written by any source.
- Usage of 3D_DRAW_128, VAP_VTX_STATE_IND_REG_*, hardware fog (FG_FOG_*, GB_SELECT fog fields, GA_FOG_SCALE/OFFSET), texture chroma key, triangle stipple and the FIFO sizing registers. Bit fields are known; usage appears in no available source (AMD docs refused, old classic r300 driver not available). A GL/D3D driver does these in the shader, as Mesa does.
- R500 US_FC_BOOL_CONST, REP operations, predicates and status writes, relative addressing; PVS jump/subroutine flow control and address-register modes. Encodings are defined but no source generates them.

**Needs a hardware test**

- Whether RS600/RS690/RS740 need the PLL 0x0D pipe-mask write that RV515 and the R520 group get.
- CMASK: the hardware reason for the 5120-dword one-pipe limit, and whether R300/R350/RV380/R420 really have CMASK (Mesa says 'guessed').
- BITBLT_MULTI clip-word order; line-stipple factor vs factor-1 scaling; watermark source defects (unassigned sclk_w, RV515 /16 vs /16000, line-buffer end-address mask); AVIVO DYN_SCLK_VOL_CNTL delay encoding (raw microseconds vs index); COMBIOS ext-TMDS script op 0 not advancing.
- Nothing in the R300 documents was tested on hardware.

**Not needed by a driver**

- CP DMA registers 0x0720/0x0724/0x0728 and bits 31/30 of the count word (RS690/RS740): names and flag meanings are unknown. The working layout and values are documented in 10.8, so a driver does not need the names.
- GA_US_VECTOR_INDEX index width above bit 7. A driver uploads from index 0 through the auto-incrementing port, so it does not need direct addressing at 256 or above.

### AMD/R600R700

**No public source**

- COMP_SWAP values Mesa never uses (1-channel ALT/STD_REV, 3-channel ALT/ALT_REV) and the general rule. R6xx and Cayman 3D register PDFs return HTTP 403 on x.org, docs.amd.com needs a login, and Mesa's GCN code uses the same subset. A driver does not need them.
- Scaled number types (NUMBER_TYPE 2/3, texture NUM_FORMAT_ALL 2): no driver uses them
- Subroutine (CALL/RETURN) stack element use

**Needs a hardware test**

- Device id 994E vs 944E golden table, BAR 2 size, PCIe capability offset 0x58, stack sizing divisor, DPM evident-intent variants
- Whether UVD 1.0/2.2 firmware reads dt_surf_tile_config bank fields for a linear decode target
- Whether the R6xx/R7xx vertex range check drops the last element of a three-channel 8/16-bit vertex buffer, since Mesa adds the width correction only from Evergreen

**Not needed by a driver**

- Component-order convention of format code names (all mappings tabulated in R600R700.Formats.md)
- Register 0x541C, CP_DEBUG bits 27/28, ME_INITIALIZE payload, HDP surface registers, golden values, UVD 1.0 firmware header, tiled DMA WRITE words 2-4

**Covered by another document**

- AGP set-up and mode quirks (covered by RadeonKmsCore.Platform.md sections 1 and 1.1, checked)

### AMD/EvergreenNorthernIslands

**No public source**

- WRITE_DATA (0x37) and ME_WRITE (0x7A) body layout on Evergreen/Cayman (driver uses MEM_WRITE/EOP instead)
- Cayman compute rings CP1/CP2 scheduling, priority and fence behaviour (compute runs on the GFX ring)
- Async DMA tiled sub-commands 0x48, 0x49, 0x4B, 0x4D, 0x4F and tiled WRITE parameter dwords (only 0x08 needed)
- SMC fan table layout and fan registers (boards keep default fan behaviour)

**Needs a hardware test**

- MC sequencer training behaviour after an ignored MEM_FALL_OUT_CMD timeout
- CONSTANT_FILL fill-value position (from amdgpu SI)
- CP_DMA swap-field positions (kernel bit 22 vs Mesa bit 23)
- EVENT_WRITE_EOS data-select meanings 0/1/2 on Evergreen/Cayman
- L2T/T2L parameter field widths beyond Mesa's values
- Fetch-resource partition for the HS block and GS buffer use
- Cayman SPLL feedback-divider constant 16834
- DCE6 watermark rules on Aruba and HDMI ACR/AVI packing
- Every DPM procedure and clock-gating sequence; nothing verified on hardware

**Not needed by a driver**

- VGT_HS_OFFCHIP_PARAM, VGT_OFFCHIP_LDS_BASE, VGT_TF_RING_SIZE and TF ring base fields on Evergreen/Cayman (Mesa tessellates fully in LDS without them)

### AMD/RadeonKmsCore

**No public source**

- External SiI 1178 DVO transmitter set-up sequence
- Meaning of most legacy TV encoder fields (modulator levels, code-table words, VSCALER bits, UV_ADR)

**Needs a hardware test**

- Hardware I2C engine on RS600/RS690/RS740 and R600/RV610/RV630/RV670
- Bus frequency produced by the 128-based I2C prescale formula (RV380 to R580)
- DENORM_CONTROL (0x6940) fields on DCE5
- Southern Islands UVD cache-window aliasing 0xf4d8 vs 0xf608
- RV730 SPLL_CHG_STATUS settle time around the disabled-ROM read
- Legacy PPLL/P2PLL atomic-update bit clear time and R300 revisions that never clear it
- TV-out flicker-filter entry for non-standard vertical totals
- TV load detection reliability on RS400/RS480

**Not needed by a driver**

- COMBIOS AGP_CNTL bits 19:17 meaning

**Covered by another document**

- Family-specific GART, interrupt, CP/VM packets, memory controller, DPM, thermal (R300.md, R600R700.md, EvergreenNorthernIslands.md, SouthernSeaIslands.md)

### AMD/SouthernSeaIslands

**Not attempted**

- The generator script for SouthernSeaIslands.PowerTune.md is not in the repository (the rules allow edits to the docs only). The tables were checked independently against the source, so the content is verified; only regenerating it needs a new parse.

**Needs a hardware test**

- All DPM computations in Dpm.md sections 4-6 and the PowerTune constants are transcribed from radeon and amdgpu and have not been run on SI/CI/KV hardware (main doc section 19, 'Needs a hardware test').
- Dpm.md section 7: places where the Linux code does not do what it evidently intends. The Hawaii 0x67B0/0x67B1 rev 0 MC sequencer patches never apply (s1>>2 compared with byte addresses; amdgpu has no such patch either). radeon reads PmFuses TdcWaterfallCtl from a header address. The ACP MinVoltage is not scaled by 4. radeon and amdgpu use opposite fuzzy-fan sensitivity logic. Empty multimedia tables fail the radeon SMC table. The KV VCE boot level can go out of range. Searched amdgpu powerplay/legacy-dpm again: no corrected variant exists, so only a hardware run can pick a side.

### AMD/VolcanicIslandsPolaris

**No public source**

- SR-IOV host (physical-function) side: VF creation/scheduling and the host end of the mailbox; not in mainline Linux or any reference tree
- SPM (streaming performance monitor) programming sequence on GFX8: registers exist but no source enables SPM below GFX10

**Needs a hardware test**

- VGPR read-back through SQ_IND_INDEX/SQ_IND_DATA on GFX8
- Ring/IB padding: whether 16-dword alignment suffices versus the 256-dword convention (section 10.2)
- SET_UCONFIG_REG bits 31:28 index on GFX8 for VGT_PRIMITIVE_TYPE (section 11.3)
- IH source 178 raised by KIQ write of 0x20000000 to CPC_INT_STATUS with GENERIC2_INT_ENABLE (sections 10.4, 14.2)
- Which SDMA 3.x condition the NOP before FENCE/POLL_REGMEM avoids (section 13.1)
- CG_CLKPIN_CNTL versus CG_CLKPIN_CNTL_2 in the ASPM clock-request step (section 15.5)

**Not needed by a driver**

- Per-event descriptions of what each performance-counter selector counts (names and numbers are documented)
- SQ thread-trace token/data format (decoded by external tools, not by the driver)
- CWSR control-stack entry format (written and read only by the CP)

**Covered by another document**

- UVD 5/6, VCE 3 and DCE 10/11 programming sequences

### AMD/Vega

**Needs a hardware test**

- Nothing in Vega.Mi300.md (per-XCC RLC/MEC/KIQ, MMHUB 1.8, IH node routing, SDMA 4.4.2 and NBIO 7.9 doorbells, MTYPE rules) has been checked on an MI300. This is covered by the 'Nothing in this document or its companions was checked on hardware' item in Vega.md 19.

**Not needed by a driver**

- Whether MI300 AIDs 1-3 have their own OSSSYS (IH) instance, and the absolute segment bases of every MI300 instance. No MI300 IP discovery image is in linux-firmware (only Vega10/12/20, Raven, Picasso, Arcturus, Aldebaran). Linux has no ip_offset header for the family and uses only OSSSYS instance 0. A driver works with the single IH (node-ID routing) and reads the bases from the on-chip discovery table at run time. This is stated in Vega.md 19 'Hardware internals a driver does not need' and in Vega.Mi300.md 10.

### AMD/Navi1x

**No public source**

- Cyan Skillfish gpu_info firmware (cyan_skillfish_gpu_info.bin is not in linux-firmware; GC values of parts without a discovery table)

**Needs a hardware test**

- Minor IP revisions shown as 'x' in section 1.3, Navi 12 MMHUB/ATHUB 2.0.0 vs 2.0.2, and the note-5 unverified Navi 10/14 non-GC minors (needs a discovery-table dump)
- SDMA0_CNTL/SDMA1_CNTL reset values of the interrupt-enable bits
- Navi 10/14 gpu_info firmware values compared with discovery GC info and PA_SC_TILE_STEERING_OVERRIDE
- RLC backdoor-autoload TOC 256-byte header skip (fw_load_type=3)
- No statement in the document was tested on hardware

**Not needed by a driver**

- Format of the RLC save/restore list data inside the RLC firmware (the driver passes the bytes through unread)

### AMD/Navi2x

**No public source**

- GC version of PCI ID 0x1435 (libdrm 'Custom GPU 0932' only); driver binds by discovery GC version

**Needs a hardware test**

- Segment bases of GC 10.3.6 and GC 10.3.7 (and thus their GOLDEN_TSC MMIO address); driver takes them from discovery
- Mendocino VCN version 3.1.1 (kernel hardware list) vs 3.1.2; same driver code either way
- GC 10.3.7 RLC_BUSY bit 26 vs 24
- Van Gogh GCUTCL2_HARVEST_BYPASS_GROUPS location 0x0A560 vs 0x0A568
- CAM probe on the APUs
- RB mask read of a fused-off SA on GC 10.3.1/2/4/5/7
- Power-brake disable sequence

**Not needed by a driver**

- Minor IP versions (MMHUB 2.1.0 vs 2.1.1 on Navi 22/23, NBIO 7.5.0 vs 7.5.1, SMUIO/HDP/OSSSYS minors of later APUs, which chips report HDP 5.2.1): driver selects by the discovery-table version
- SPM sample-delay tables for GFX10.3 (no reference driver programs any)
- Ray tracing watertightness/precision, exact box-growing effect, hardware result for node types 6/7, NaN-box handling (drivers leave growing 0, never pass 6/7, use 0xFFFFFFFF)
- Packing of the two VRS rates in HTILE bits 11:10 for the 2-bit encoding; full semantics of CMASK_RATE_HINT_FORCE_ZERO (use 4-bit encoding, leave bit 0)
- Cleaner shader clearing semantics beyond its machine code

**Covered by another document**

- SMU message maps/power-play, DCN 3.x and VCN 3.x programming, KFD/CWSR, SR-IOV, RLCG (checked: FirmwarePspSmu.md, DisplayCore.md, VideoCodecs.md, AmdgpuCore.md, AmdgpuCore.Kfd.md cover them)

### AMD/Navi3x

**Needs a hardware test**

- GC revision reported by Hawk Point devices 0x1900/0x1901 (expected 11.0.1/11.0.4)
- GC revision of device 0x1902 'Krackan2'
- Whether GC 11.5.4 also carries VCN 5.3.0 (11.7.x does, per the commit history)
- NBIO version per GC revision (expected 7.11.2/11.5.3, 7.11.4/11.5.4, 7.11.5 with 11.5.6 or 11.7.x)
- Bit positions of the GFX11 IMU RLC RAM address flags (expected GRBM_GFX_INDEX broadcast layout)
- Whether the RLC programs GCRD_SA0/1_TARGETS_DISABLE and UTCL1_UTCL0_INVREQ_DISABLE on harvested chips
- Direct confirmation of CP doorbell routing on NBIO 7.7 and 7.11.0-7.11.3 (no register exists to program)

**Not needed by a driver**

- Hardware meaning of S2A doorbell entry RANGE_SIZE 0 and of the AWID values (the driver rule of writing 0x30000007 / 0x3000000D is complete)
- Cause of the GFX11 export conflict behind the DB_SHADER_CONTROL OVERRIDE_INTRINSIC_RATE workaround (the driver state rule is complete)

**Covered by another document**

- DCN, VCN/JPEG/VPE, PSP and SMU programming (checked: DisplayCore.md, VideoCodecs.md and FirmwarePspSmu.md cover the GFX11-era versions)

### AMD/Navi4x

**No public source**

- OSSSYS (IH) version reported by GC 12.1.0 (7.1.0 or 8.0.1). The driver selects ih_v7_0 or ih_v8_0 from the discovery table, so a driver that supports both, as documented, does not need the answer. The Linux tree here is a shallow clone with no history, and a web search found no patch description that names it.
- UMC, XGMI and HDP IP versions reported by GC 12.1.0. They decide the RAS UMC address functions, the XGMI code and HDP 7.0 or 8.0.1. Settled only by an IP-discovery dump; linux-firmware has no discovery binary for this part.
- Segment base of the 47 AID registers in the gc_12_1_1 header (no driver file includes it)
- GFX 12.1.0 and NBIO 6.3.2 RAS functions, which the uniras layer marks TBD
- GC 12.1.0 memory width comes from a driver constant (HBM4, 384x64); the meaning of the SDMA 7.1 COPY_LINEAR npd bit is undocumented (not in Mesa, PAL or Linux)
- SMU table fields without a unit suffix. The driver passes them through unchanged.
- GFX13 kernel side (no kernel driver in any tree; Mesa register database only)

**Needs a hardware test**

- GC 12.1.0 sequences: partition switch, NPS change across reload, MMHUB instance 1 extended access, NBIO doorbell routing, LSDMA error clearing, mode-2 reset, UALink metadata load
- Per-format features in Navi4x.Formats.md compared with vkGetPhysicalDeviceFormatProperties on Navi 44 and Navi 48
- Earlier Needs-a-hardware-test entries: MP0/MP1 version of Navi 44, segment bases and DF version, mip tail layout, GFX12 perf-counter/SPM addressing, PC counter halves, SPM select mode, RAS on Navi 48

**Not needed by a driver**

- MPNHT (UALink) firmware internals: what the firmware does with the ring metadata. The driver needs only the documented mailbox and metadata layout.
- Cleaner shader contents. The driver only enables the shader and emits RUN_CLEANER_SHADER.

### AMD/AmdgpuCore

**No public source**

- RCC_HW_DEBUG field layout on an SR-IOV VF. No header in linux, mesa, PAL or the other trees defines its fields, and no web source was found. A driver can use the whole register as MiB, as mainline does.

**Needs a hardware test**

- DMA width above 44 bits on GC 9 before 9.4.2 and on GC 10, 11 and 12.0. Mainline uses 44 bits; the documented widths are SI 40 bits and Aldebaran 48 bits.
- Null-PRT page behaviour per generation. Documented sources: Mesa for SMEM, CP DMA and the Fiji colour-write fault; Mesa and PAL for vector memory reading zero and dropping writes.
- Nothing in the AmdgpuCore documents has been run on hardware by this project.

**Not needed by a driver**

- GC 12 PTE bit 57 'G' and PDE bit 56 'A'. They are named by one letter only. The driver never sets them, and Mesa, libdrm and PAL never use them. A driver leaves them at 0.
- Contents and layout of the MES debug and info contexts. The info context is read only by the host, and the debug context is never enabled. A guest driver only allocates the info area and reports where it is.

### AMD/FirmwarePspSmu

**Not attempted**

- How si_dpm.c fills the SI MC register table (si_initialize_mc_reg_table), the CAC and leakage tables with the leakage patching of the dependency tables, DTE, and the TDP / power-containment limits. Linux answers it, and it belongs in SouthernSeaIslands.Dpm.md, whose own section 19 lists it.

**Needs a hardware test**

- SPL stage on MP0 13.0.0 / 13.0.7: whether the 672-byte type-5 SPL image or the KDB image (what mainline v13 sends) is right. Both behaviours are recorded, with the linux-firmware container contents I re-parsed and the cold-boot C2PMSG_35/C2PMSG_81 test.
- Nothing in the document has been checked on hardware.

**Not needed by a driver**

- CG_FDO_CTRL1 bits 31:24 on THM 9.0 and 11.0.2: they are reserved or not listed in the headers. No driver writes the register or reads anything but FMAX_DUTY100. The document now tells a driver to read only that field and leave the rest as set.

### AMD/AtomBios

**No public source**

- REPEAT/SAVE_REG/RESTORE_REG operands and meaning (only an image scan or an option-ROM trace settles it)
- Whether any shipped table uses SET_PCI_PORT/SET_SYSIO_PORT (Linux and the AMD parser disagree on opcode length)
- PLL (space 6) and MC (space 7) operand use in R6xx-NI and SI+ images
- Opcode 122 (CTB_DS) in R6xx-CIK images
- Which images carry both SupportedDevicesInfo and an object table, and whether they agree
- SupportedDevicesInfo frev 2 crev 1 entry count (10 vs 16); a driver can use the table size
- SupportedDevicesInfo device index 6: TV2 or DFP6 in shipped images
- Pre-PPLib PowerPlay V1 vs V2 numbering (format vs content revision)
- firmware_info 3.5 bootup_clk_reserved dwords: whether images fill them and ASIC_Init 2.1 reads them
- Disabled-ROM read path on NV/SOC15/SOC21

**Needs a hardware test**

- ucDelay in 10 us steps, ucI2CSpeed in kHz, PCI-port semantics, the amdgpu FB scratch race, DIGxEncoderControl 1.1 on SI+; nothing checked on real hardware

**Not needed by a driver**

- Registers programmed inside each command table (opaque bytecode)
- AUX ucHPD_ID values outside 0-5 (drivers only pass 0-5)
- Polaris10 board I2C device part number and register meanings (the writes themselves are fully given). The list archive and commit mirrors could not be fetched

### AMD/DisplayCore

**Not attempted**

- Rest of the DML model (prefetch scheduling, DET/swath sizing, ODM/MPC decisions, clock selection) is summarised only, not restated formula by formula

**No public source**

- DCN 6.0 static SoC bounding box and IP capabilities (all zero in Linux 7.4). Real values are supplied at run time by DMUB, PMFW DalInitTable and the VBIOS.
- HDMI FRL audio N above 12 Gb/s (HDMI 2.1 specification is licensed)

**Needs a hardware test**

- DCN 6.0 register segment 3 base. Every earlier DCN with a published base uses 0x9000, so it is recorded as likely but unverified. A driver that parses IP discovery does not need the constant.
- Units of DALSMC Get*Freq/Set*Freq return values: dalsmc.h says MHz, the driver code assumes kHz
- No DCN 6.0 hardware run of any documented sequence; no DML formula compared with hardware-captured register values
- Field access types for DCN 6.0 registers not encoded (same as the existing access-type gap)

**Not needed by a driver**

- PMFW (DALSMC) internal behaviour and UTM table contents on real parts
- Whether DMUB uses fams2 otg_vline_time_ticks (no Linux path writes it)

### AMD/VideoCodecs

**Not attempted**

- VPE pipeline register map (about 315 VPCDC/VPDPP/VPCNVC/VPDSCL/VPCM/VPMPC/VPMPCC/VPOPP/VPFMT registers) and the configuration-descriptor programming vpelib computes. A user-mode VPE driver needs them; the sources are public, but they were not transcribed

**No public source**

- VPE 6.1.2: known to Mesa, but the kernel creates no block for it and there is no firmware file
- VPE 3.0: user-mode formats, no Mesa support, no firmware; linux-firmware also has no vpe_2_2_0.bin
- Register 0x3D49 (UVD 3.1/4.2 stop), encoder parameter semantics, PACKETJ types 2/4/7 (main document)

**Needs a hardware test**

- Opcode 0xB predicated execute in collaborate mode on 6.1.1
- VPE 2.0 configuration-descriptor reuse bit (bit 5 emitted, bit 4 in an unused header mask)
- VPE DPM mailbox semantics (scratch-register names only)
- How the firmware responds to the VPE new-context message
- radv fixed encoder interface versions against older firmware
- radeon VCE path, exercised only by the kernel IB test (Mesa r600 VCE cannot be created); needs a run on Aruba/SI
- Nothing has been run on hardware (UVD_POWER_STATUS state 3, MMSCH RMW order, JPEG fence write, DPG SRAM duplicates, unified-queue checksum, VCN 4.0.3/5.0.1 reset thresholds)

**Not needed by a driver**

- Products carrying each VPE version (only the SDMA column of the APU table suggests the pairing; the Strix Halo VPE threads on LKML/amd-gfx name no IP version)

### AMD/GcnShaderIsa

**No public source**

- What the GFX13 rsrcidx index selects (table base register, stride, bounds checking): not in LLVM, Mesa (gfx13.json has no table or heap register), Linux (no GC 13 driver) or PAL
- GFX13 flat apertures and SH_MEM_* programming: no GC 13.0 kernel driver in Linux 7.4-rc7, and Mesa does not program them
- Names of the four flag bits [127:124] of the GFX12.5 buffer descriptor (LLVM sets them from make.buffer.rsrc flags without naming them; reading them as SWIZZLE_ENABLE/OOB_SELECT/TYPE as on GFX13 is marked unverified)

**Needs a hardware test**

- End of the GFX12.1 private aperture derived from the 6-bit PRIVATE_BASE (Linux records 2^57 bytes); flat-load experiment described
- gfx1250 s_set_vgpr_msb dropped after s_setreg MODE; s_set_vgpr_msb waiting for xcnt=0; hardware applying a following s_set_vgpr_msb before a trap is taken; GFX13 CFS 32B treated as 64B and ignored on stores; s_wait_xcnt 0 atomicity across XNACK replay (all documented only by LLVM or inferred from the Linux trap handler)

**Not needed by a driver**

- Product names of gfx1250, gfx1251, gfx1250-strict, gfx1260, gfx1310 and gfx1170-1172 (TBA in all sources). A driver identifies the chip by its GC IP version

### Nvidia/NV30NV40

**Not attempted**

- Conexant/Brooktree (DCB encoder IDs 0x00-0x07) and Philips (0x80-0x88) external TV encoders: register sets, mode tables and programming. No driver for them exists in any reference tree; I searched again for cx2587x/bt869/saa710x across all local trees, xf86-video-nv included. The GPL tool nvtv was not obtained or written up. Recorded in section 19 'Not covered here'. A driver can still work without TV-out on those boards (Linux drops the output).

**Needs a hardware test**

- CH7006 PAL-N subcarrier: Linux uses 4.43361875 MHz; the datasheet's PAL-N column matches 3.58205625 MHz (Linux's PAL-Nc).
- CH7006 PLLCAP and N/M choice: Linux searches its own N/M and sets PLLCAP when N < 108. In datasheet modes 2, 6, 7 and 10 this gives a different PLLCAP from the datasheet's.
- SiI 164 registers 0x0d and 0x0e, and 0x0c bit 6: Linux uses them for dual-link pairing; the data sheet marks them reserved and read-only.
- SiI 164 de-skew enable and MSEN source: Linux writes 0x80/0x21, the data-sheet sample sequence 0x90/0x30.

**Not needed by a driver**

- CH7006 register 0x3d: Linux writes 0; it is absent from the datasheet. Recorded in section 19 'Not needed by a driver' (a driver writes 0 as Linux does), with an experiment.

### Nvidia/NV50Tesla

**No public source**

- Whole-GPU function-level reset (re-POST documented as the only path)
- G80 external NVIO chip registers
- Per-chip file list of the extracted NVIDIA video microcode (extract_firmware.py not in the reference trees)

**Needs a hardware test**

- PLAYLIST_LEN pending bit 8 vs 12 on G84+
- IB entry word 1 bit 8; bit 31 NO_PREFETCH vs size bit before GF100
- GT215+ PTHERM alarm interrupt via PMC bit 19
- Z16 kinds 0x68-0x6f on G80-G98
- ZETA_ARRAY_MODE bit 16, CP_ADDRESS segment, linear-surface overfetch, 2D DATA_ERROR alignment, which binding points auto-size blocks

**Not needed by a driver**

- Raw VRAM bank swizzle / intra-GOB reordering per kind
- Registers known only by written value: 0x250c, BAR1 remapper 0x1900, xtensa +0x104/+0x108/+0x10c/+0x110, 0x1534, 0x1610, 0x100700-0x10071c, 0x111100, CFG0 bits 11/12, DBI 17:16, P2P transfer semantics
- 3D UNK0FDC, UNK19C0, UNK1400_LANES meaning (Mesa values used)
- Ctxprog flag 0x0b, trailing area-1 save, 0x400-word pad
- Texture/PROP trap detail words
- VP2 parameter constants and VP2/VP3 parameter-structure field meanings (microcode interface; Mesa values used)
- PCOUNTER signal meanings, CTR_CYCLES_ALT, CTRL bits 16/30, SPEC_SRC UNK8
- Kind 0x7e and BLOCKLINEAR_24 chip ranges (no mainline path creates them)

**Covered by another document**

- Display EVO, VBIOS tables/scripts, shader ISA, falcon generalities

### Nvidia/NVC0Fermi

**No public source**

- PBFB per-unit interrupt status and PFFB interrupt reasons
- PCOUNTER signal numbers marked unknown in envytools
- Trap bit 8 / 0x407020 on Fermi
- Alpha/beta tables for 3, 5, 6, 9, 10, 12, 13 TPCs (nouveau linear fallback works)

**Needs a hardware test**

- PCI IDs 0x109a/0x109b chip (GF110 vs GF100)
- FECS reply to methods 0x38/0x39 with the built-in firmware
- Falcon MEMIF port L2 attribute bits 5:4 and 9:8 on Fermi
- Mixed-density VRAM upper-region address formula
- GDDR5 training patterns
- Memory reclocking sequence (ramgf100.c not enabled by default; not given as a recipe)
- MME LOAD_SET_MADDR and increment width (envytools vs Mesa)
- GPC clock vs shader clock ratio
- Non-stall interrupt routing via 0x002528/0x000644
- GF117 display presence (0x022500, 0x612004, 0x022448)
- GF117 PMU with the GF119 image
- Video stage ordering on one channel (envytools puller rule)
- TEXHEADV2 word 7 honoured
- CE firmware TILE_MODE depth

**Not needed by a driver**

- PMC 0x000260-0x000274 meaning (a driver copies nouveau's toggling)
- RAMFC 0x054 value 2 and 0x0b8 UNKB8 meaning (a driver writes nouveau's values)
- Low-level FermiZS GOB arrangement (hidden by kinded mappings)
- BAR binding bit 30 (NvBar2Halve) meaning
- Reason for nouveau's double BAR flush

**Covered by another document**

- Display programming beyond the Fermi split (covered by DisplayEvo.md sections 1.3 and on, and VideoBios.md)

### Nvidia/NVE0Kepler

**No public source**

- gk104 RAM init: rammap header bytes 0x10/0x14 (script pointer/count) are Linux guesses, reserved in NVIDIA's Memory Clock Table spec; FBIO_DELAY, 0x10f584, 0x10ecc0, 0x10f160 and the 0x10f900-0x10f968 training upload are unnamed; M0205/M0209 unpublished
- Memory reclock: most 0x10f4xx-0x10f9xx, 0x1007xx, 0x1373ec-f4, 0x132028/0x132040, 0x62c000 controls unnamed; NVIDIA's choice of memory-PLL reference frequency unknown (the Linux sequence itself is fully recorded)
- MSENC method interface and firmware protocol
- NVIDIA Kepler PMU firmware interface (a driver must supply its own PMU program, e.g. nouveau's design)
- Which chips accept QMD 01_07 and the SET/CHECK_QMD_VERSION encoding (not needed with 00_06)

**Needs a hardware test**

- PBDMA +0x12c TIMEOUT microsecond unit (Volta) confirmed on Kepler
- KEPLER_C 0xa297 rejected on discrete chips
- GP106 PCIe speed-change steps (XP_DL_MGR, XVE PRIV_XV) on Kepler
- Thermal threshold interrupts and FSRM slowdown on Kepler
- TSG timeslice unit (1024 ns per Volta / 1 us per nvgpu) on Kepler
- nvgpu-style preempt-and-unbind suspend on a discrete Kepler
- Discrete-chip PGRAPH global buffer constants (Linux only) and whether their contents must survive suspend

**Not needed by a driver**

- MC_UNK260 (0x000260) meaning: driver repeats the Linux toggle
- PCI config 0x41c bits 6:5 on Kepler (inside NUM_NPT_VC1 on Volta); driver clears them as Linux does
- 0x001718 (IFB fault-recovery rewrite): driver repeats the Linux read-and-rewrite
- PBDMA INTR_0 bit 28 meaning: named nowhere (nvgpu GK20A-GV100, Volta manual, envytools); driver clears it from INTR_STALL as Linux does
- FECS/GPCCS internal context layout beyond the 0x100-byte headers and NVIDIA's FECS method set
- CWD reference counter limit behaviour (unused by 00_06 QMDs)
- PTIMER INTERNAL_DIV width 11:8 vs 12:8 (driver writes 0)

### Nvidia/MaxwellPascal

**No public source**

- NVDEC/NVENC firmware and the dGPU PMU firmware (clocks, voltage, power) are not in linux-firmware, and the PMU interface is undocumented
- PMC interrupt bit 27 (0x08000000) is unnamed (GV100 dev_master leaves it undefined too)
- SEC2 v1 bootstrap command: the two extra words
- FECS-side protocol of SET_FALCON04 / SET_PRIV_REG

**Needs a hardware test**

- Pascal dGPU compression tag-store base (0x17e278): who programs it
- GP102+ HS unload mailbox 0x1d
- PTOP type 0x0f (NVENC1) and GP100 IOCTRL reporting
- SM numbering on GP100 (two SMs per TPC)
- SET_SELECT_MAXWELL_TEXTURE_HEADERS reset value on MAXWELL_B/Pascal
- Whether the hardware reads the QMD version fields
- Texture/render/copy unit size limits versus the header encoding
- g84 thermal alarm registers on GM200..GP108
- GP102 display exception words against the GV100 layout
- Who sets CPUCTL_ALIAS_EN
- Whether the WPR LSF entry order matters
- nouveau's VGA CRTC posted-check fallback
- PBDMA TIMEOUT unit and ring command 4 name, taken by analogy from GV100/LR10: confirm on these chips

**Not needed by a driver**

- Meaning of register 0x000260 (not used on these chips)
- GP100 0x10ecc0 / 0x9a0584 / 0x9a0160 (end of the RAM scripts, written as recorded)
- RAMFC word 46 (0xb8) = 0xf8000000 (nvgpu leaves it 0)
- Bit 21 of the PBDMA method reset value 0x80600008 (both values give a NOP)
- Name of DECODE_CONFIG value 2

### Nvidia/TuringAndLater

**No public source**

- OFA (optical flow) method set and memory structures
- NVENC and NVJPG driver sequences (method order, encode buffer sizes); methods and structures are published
- Effect of colour-key texture header fields COLOR_KEY_OP/COLOR_KEY_VALUE
- FermiZS and BlackwellZ24 GOB byte arrangement and the 4x4 (16-sample) sample layout

**Needs a hardware test**

- Non-GSP suspend on Turing: state beyond instance memory to save
- TU102 fault engine IDs 8/9 (RM/NVIDIA headers vs nouveau)
- GOB order inside a block with x_log2 > 0 on Turing and later
- ETC2/EAC/ASTC decode on discrete GPUs
- QMD 2.3 on TURING_COMPUTE_A
- GA102 post-L2 compression page rule (RM bug 3046774, 24- to 48-slice parts)
- Out-of-order fault buffer entries and VALID clearing

**Not needed by a driver**

- Populated engine counts of individual Hopper, Ada and Blackwell chips (driver reads the device information table)
- PCI device ID blocks of Ampere and later (identification uses BOOT_42)
- Names of non-GSP GR registers 0x4188a4, 0x40a790, 0x41bcbc, 0x41bc38, 0x41a610, 0x41a614, 0x4181d0, 0x41bcb4, 0x41bcec, TPC+0x610, bits 21:16 of TPC+0x430 and bit 0 of 0x409c24 (values to write are recorded)
- Meaning of the PS/VTG warp and register watermark methods (NVK values work)
- SET_TEXTURE_HEADER_VERSION values other than 1 and CHECK_SPH_VERSION semantics
- MME EXTENDED sub-operations other than the DMA FIFO barrier, JAL immediate bit 15
- Whether Blackwell still decodes host methods missing from the published headers (SEMAPHOREA..D)
- BAR2 DEBUG_CYA: extent of the VBIOS aperture and effect of ON

**Covered by another document**

- Clocks, power, thermal, display programming and GSP-RM protocol (GspRm.md, DisplayEvo.md, VideoBios.md)

### Nvidia/GspRm

**Not attempted**

- Byte offsets of 570-only internal parameter structures used by MIG/NVLink/vGPU/SPDM/HWPM (field lists and sizes given; offsets derivable from headers but not generated into GspRm.R570Structures.md)

**No public source**

- MIG mode switch (setting SMC mode, applied by devinit at reset): no control, RPC or registry key in the open tree sets it; nvidia-smi is closed
- Performance-counter register map and PMA record format (published dev_perf.h holds only counts; envytools covers only pre-Turing PCOUNTER)
- Field meaning of ACPI JT power-control command word 0x134c02 sent on GC6 entry (jt.h defines only reply fields and command bits 2:0; JT spec not public)

**Needs a hardware test**

- CC RPC queue IV counter start value (1) and AAD zero padding on GH100 in CC mode
- WPR2 surviving GC6 entry on Turing-Ada (booter unload mailboxes 0xdeaddead) and GSP-RM resume in boot mode 2 without FRTS rerun
- Swizzle-ID ranges GSP-RM returns from INTERNAL_MIGMGR_SET_GPU_INSTANCES on GA100
- PMA channel count on GB102 and GB20x (host code gives 10: GB100 HAL constants with one PMA unit)

**Not needed by a driver**

- GSP-RM's internal handling behind host calls (MIG GPC/memory partitioning, NVLink register programming behind core callbacks, vGPU plugin scheduling, SPDM responder)
- Contents of .fwsignature_cc_* after the shared 20-byte prefix (driver passes the section on unchanged)

### Nvidia/Falcon

**No public source**

- NVDEC/NVENC firmware loading and boot protocol on discrete GPUs (GM107..TU1xx) without GSP-RM. Only the channel classes are public.

**Needs a hardware test**

- Points to confirm on hardware: IRQDEST reset value 0 and routing programmed by the RTOS; IRQMODE reset 0xfc24 (NVIDIA) vs 0xfc04 (envytools); WPR header order accepted both ways; DMATRFCMD SET_DMTAG DMEM tagging; IMEMC bits 29..31 meaning; MINION LSF ID 9 (RM) vs 10 (nouveau); GA102 SEC2 LSB flags = 0; GK104/GK106 PGOB sequence. Nothing in the documents was run on hardware.

**Not needed by a driver**

- Register 0x0dc: no name and no description of bits other than 14:12. A driver needs only the bind state in bits 14:12, which 7.2 gives.
- GA102 SEC2 BOOTSTRAP_FALCON v1 extra words, the extra reply word and the 32 unnamed bytes of the init message. nouveau sends 0 and ignores the rest, and the bootstrap works.
- ACR descriptor mmu_mem_range has no description in any source. Every driver writes 0.
- BAR0 0x000260 (GF100..GK1xx) function is unknown. The 0/1 write sequence is known.
- PGOB registers 0x00c800..0x00c808, 0x0206b4 and 0x020520..0x020530 are unnamed. nouveau's sequence gives every value and wait.
- BROM_MOD_SEL value 0 (AES per nova-core) is never used.
- Falcon ISA details not known: v4+ $flags bits 26..31, the v4.1 changes, v6 opcodes fa/7 and fe/5, exact crypto command semantics, and RISC-V CSRs and memory map. Only needed to write new falcon firmware.

**Covered by another document**

- FSP COT payload layout. GspRm.md section 8.8.3 covers it (checked).
- VBIOS falcon ucode table. VideoBios.md section 8 covers it (checked).

### Nvidia/VideoBios

**No public source**

- DCB and CCB versions above 4.1 (no published layout; a driver must treat them as unusable)
- INIT_FUNCTION (0x35) routines: x86 code in the PC-AT image, undocumented; a driver stops the script
- Boot-script data buffer source table ('TBD' in the devinit spec)
- NV25-NV28 'pidt' panel-id table
- Perf companion names: hubk01/06/07 clock domains, M0203 +5 pointer, M0205 frequency, M0209 flags, unnamed rammap/ramcfg/timing fields (nouveau's bit-level handling is recorded)

**Needs a hardware test**

- PRAMIN fall-back address (0x001700 << 16) + 0xf0000 when the VGA window address is 0 (only nouveau has it; a wrong guess only costs a failed source score)
- CCB default bus index 2 for DCB below 3.0 (nouveau behaviour recorded)
- nouveau's 0x3c3 display-reset sequence around INIT_IO on NV50+
- PLL limits v0x20/0x21 input-frequency word order (nouveau vs envytools)
- Voltage table v0x50 PWM frequency unit and power budget unit (nouveau: Hz, uW)
- GPIO direction bit polarity on NV10-NV4x (DCB spec: 1 = input; envytools calls the register bit OE)
- Real encoding of opcodes 0x34, 0x59 and 0x5a (spec vs nouveau/envytools), to be settled by parse-only walks of VBIOS dumps
- CONDITION_TIME timing, vpstate base clock index (+0x11 vs +0x0f), XPIO expander pins, I2C device types 0x02/0x42, FWSEC debug selection on a debug-fused part
- Nothing in the documents has been checked against hardware

**Not needed by a driver**

- Bit positions of the display-method opcode flags (spec: never in driver-visible scripts)
- INIT_NV_REG_ARRAY_REITERATE (0xaf) address/data split (implemented only by the PMU devinit engine)
- TMDS table +7/+9 scripts (nouveau never runs them) and TMDS 2.0 entries (replaced by IED on NV50+)
- Why the ROM carries two FWSEC (0xE0) images (all drivers treat them as one section)

**Covered by another document**

- NV30-NV4x PLL programming and NV30-family memory probing (checked: NV30NV40.md sections 7, 12 'Pixel clock' and 15 'PLLs'/'Writing a PLL' cover them; linked)

### Nvidia/DisplayEvo

**Not attempted**

- Generator scripts for the companions are not kept in the repository

**No public source**

- Writeback: no class, method set, notifier or surface format is published (only the WRBK channel type and push-buffer registers, a WBOR mention, and the RM DFP signal type WRBK)
- Host-side DP FEC enable register (RM-only NV0073_CTRL_CMD_DP_CONFIGURE_FEC). Without it, DP DSC cannot be enabled without RM
- NVIDIA FRL transmitter-side programming order (FRL_LINKCTL, FRL_TPG, CMGR FRL bypass/link speed, SF_HDMI_FRL_FLUSH) inside GSP-RM
- RM FRL capacity computation rounding versus the public HDMI 2.1 formulas
- RM side of VRR on NVDisplay (lightweight supervisor, ELV block, pstate switch) and G-SYNC unstall on EVO
- PIOR operating-mode register encoding (clock polarity, SDR/DDR, phase, delays, data muxing) is RM-only
- Whether GF119 to GV100 boards wire any PIOR
- PIOR power register bit 8 meaning

**Needs a hardware test**

- PIOR state register 0x610b80 (Linux) versus envytools 0x610b88 / DAC naming
- PIOR clock doubling and the ANX9805 DDC/AUX/link-training sequences on hardware
- CRC notifier-flip frame loss, c37d controlling-channel choice (head*4 vs head<<1), HDMI DSC hblank delay formula

**Not needed by a driver**

- PIOR capability bits 2/3/16/24, the fourth ANX9805 I2C address and the ANX9805 GPIO pins (driver works without them)
- PIOR-connected TV encoders on NV50+ (DCB says none exist; RM marks the mode unsupported)

**Covered by another document**

- NV04-era CH7006 / SiI 164 external encoders and the NV17-NV4x TV encoder (NV30NV40.md, NV30NV40.I2cDevices.md, NV30NV40.TvEncoder.md); GSP-RM display path (GspRm.md section 12). Checked that the sibling documents cover these

### Nvidia/MemoryAndFifo

**No public source**

- GF100 engine status 0x002640 bits 14 and 12 (used unnamed, as nouveau does)
- GF119-GP10x display DMA-object target encoding for system memory
- AMPERE_CHANNEL_GPFIFO_B (0xc76f): which chips accept it

**Needs a hardware test**

- NV50 engine-context word 3 (envytools form vs nouveau's)
- GM20x PTE bit 60 numbering (nvgpu physical-address rule vs nouveau counter)
- GK104+ LPT 0x2 small-page-table marker consequence
- BAR1 de-swizzling per kind
- METHOD0 recovery value bit 21 (0x80600008 vs 0x80400008)
- GV100+ display DMA-object target 2/3 (hwref and RM vs nouveau)
- NV1A/NV1F stolen memory and NV4x IGP (C51-C73) VRAM sizing
- Nothing in the document has been run on hardware

**Not needed by a driver**

- NV50 0x00250c CHSW_DEBUG_1 bits (write 0x6f3cfc34)
- NV40 0x10033c bit 15, NV44 0x10082c and 0x100850 (write the listed values)
- NV40 0x002220/0x002230 meaning on chipsets 0x47/0x49/0x4b (write the per-chip values)
- GF100 RAMFC 0x54 = 2 and 0xb8 = 0xf8000000 (0xb8 is its reset value)
- GF100 DMA-object word 5 field (write nouveau's value)
- NV50 BAR1 remapper 0x001900-0x00197f field layout (cleared at init)
- BAR2 binding bit 30 (DEBUG_CYA in open-rm, RESERVED in the TU104 manual): effect
- PIO method submission protocol (DMA mode is used instead)
- MCP77-MCP89 NISO poller function (programmed as documented)
- GA100 runlist IDLE_FILTER and CONFIG semaphore-strength bits: no prose (left at reset)
- PBDMA INTR_STALL bit 28 unnamed
- RAMHT empty-slot rule

**Covered by another document**

- GH100+ channel/runlist/invalidate programming through GSP-RM (GspRm.md section 10.6)

### Nvidia/ShaderIsa

**No public source**

- Hopper/Blackwell instructions NAK does not emit (TMA, tensor memory, cluster operations)
- Hopper (SM 9.0) fixed latencies: no published measurement; NAK's conservative rules unverified

**Needs a hardware test**

- Volta measured latencies (Jia et al.) before use
- Blackwell HMMA/IMMA padding for WAR/WAW and on SM 10.x
- SM 10.x BRA offset split (only SM 12.x is NVK-conformant)
- Reuse-flag behaviour across a register write
- Sense of the Maxwell+ yield bit (NAK vs Jia/maxas)
- Kepler 0x20|n stall byte: n vs n+1 cycles (envytools vs NAK)
- Kepler 0x00 byte: 16 vs 32 cycles
- Pascal FSET/ISETP latency to a GPR: 12 (Jia) vs 6 (NAK/codegen)
- Report-mask field positions on discrete Kepler and Maxwell boards

**Not needed by a driver**

- Kepler scheduling byte 0x80 meaning (NAK never emits it; a driver works without it)
- Why NVIDIA's compiler and NAK add a stall-2 NOP after long-execution instructions (a driver just follows the rule)
- Hardware effect of SPH tessellation-level IMAP bits 164-169 / OMAP bits 404-409 (a driver leaves them 0)
- Individual meaning of INVOCATION_INFO (S2R 0x1d) bytes 0 and 2 (only their product is needed)
- Exact purpose of SPH bit 25 (ISBE space sharing); leaving it clear is always correct
- Linux's Volta write TPC+0x610 = 1 (no source names the register; a driver copies the write)
- Layout and addressing of the negative ('high') local-memory area (a driver writes 0)

### Nvidia/Tegra

**Not attempted**

- Step-by-step zero-FB GSP boot of the Tegra264 GPU (GspRm.md covers only the discrete boot; OpenRM kernel_gsp_gb10b.c not traced)

**No public source**

- GM20B/GP10B/GV11B fuse-overrides numeric ids (gm20b/gp10b/gv11b-fuse.h not in any tree read, web search found nothing)
- GA10B FECS/GPCCS/ACR firmware encryption format and public images
- Which SoC carries PCI device 0x3400
- DCE firmware's internal handling of RPCs and the registers it programs
- Which boot stage loads the DCE firmware on a production boot
- v04_02 display register detail (published dev_disp.h has only the NV_PDISP range)
- Tegra264 display 'vdisp' resource and IRQ

**Needs a hardware test**

- Who resets the GV11B/GA10B GPU (nvgpu never calls its reset callbacks; assumed BPMP power domain)
- Tegra264 GPU is GB10B (deduced from clock tables/callbacks; read PMC_BOOT_0 on a board)
- Hardware runs: GV11B/GA10B bring-up, GA10B subtree-to-SPI wiring, MRQ_STRAP static PG, DCE bootstrap and DCE_RM_INIT, NVKMS SOC-display mode set, Tegra264 HSP offsets

**Not needed by a driver**

- GA10B reg 2 page at 0x03B41000 on silicon (only used as fmodel sim interface)
- Causes of nvgpu errata flags (actions and errata.h labels recorded)
- DCE error code meanings

### Qualcomm/AdrenoA2xx

**No public source**

- A22x binning path: VSC format, VSC_PIPE fields, CP_SET_BIN_DATA/MASK/SELECT/DRAW_INDX_2_BIN payloads (drivers render A22x without binning)
- Type-3 header bit 0 predicate source; CP_SET_CONSTANT bit 31 form; CP_RUN_OPENCL/CP_EXEC_CL payload
- MSAA resolve and sample positions on A2xx (no driver exposes MSAA)

**Needs a hardware test**

- A20x model (A200/A203/A205) per Qualcomm SoC; read from RBBM_PERIPHID/PATCH_RELEASE at run time
- 0x2400-0x27ff second bank vs mirror; 0x0580-0x0587; loop-constant area 0x4928-0x493f
- Memexport stream constant Y/Z words, binning byte packing, R2.x preload (Mesa values documented and work)
- ALU bit 61 relative_addr and bit 7 meaning (Mesa vs Xenia)
- Vertex fetch bit 62 mini fetch and stride/offset units (Mesa bytes work vs Xenia dwords)
- Protected register boundary; BEH_TRAN_FLT vs 1; MH_ARBITER in-flight limit; MH state across soft reset and MPU address space; Xenos tiled address/mip tail; param-input sign bits; ZPD record; Xenos-derived ALU/CF semantics; SQ_PROGRAM_CNTL count encoding and SQ_*_CONST SIZE; 3-component vertex overread; LOD-0 switch; A225 SET_SHADER_BASES vs ME_INIT; A203/A205 on A200 path; LOAD_CONSTANT_CONTEXT shadowing on linux-firmware microcode; C0-C2 restore block; everything else (no QEMU model)

**Not needed by a driver**

- Field meanings of RBBM_CNTL, RBBM_DEBUG, MH_CLNT_INTF_CTRL_CONFIG1, SQ_FLOW_CONTROL, TP0_CHICKEN, UNKNOWN_2010, A220_RB_LRZ_VSC_CONTROL, RB_STENCILREFMASK 31:24, RB_SAMPLE_COUNT_CTL, PARAM_SHADE, DISPLAY_UPDATE source, PERIPHID other bits (no AMD yamato_registers.h found)

### Qualcomm/AdrenoA3xx

**Open**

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

**No public source**

- CP_DRAW_AUTO A4xx payload (32- or 64-bit count address)
- MSAA rendering and resolve on A4xx
- Tiled (TILE4_2/TILE4_3) surface layouts in system memory
- Border-colour entry bytes 8-15 and 24-31
- Integer varyings on A420.0

**Needs a hardware test**

- I/O coherency; SP/TP collapse order (KGSL vs mainline); ME_INIT protected-mode dword; interrupt bits 5-8 naming; CP_INTERRUPT IB1/IB2 bits
- OCMEM REGION_MODE_CTL bit position (4i vs i) and MPU granularity
- Power-on fixup necessity; microcode bootstrap and warm start; CP-driven page-table switching including MSM8994 SID routing
- Section 11 Mesa-only details (mirror clamp, LOD bias width, CONTROL3.STRIDE, query counters and NRT step, UNK0CONSTID, work-group id write, 32-unit CS load limit, guard band)
- Register-database guessed fields in AdrenoA4xx.Registers.md and the INT vertex-format conversion note in AdrenoA4xx.Formats.md

**Not needed by a driver**

- Batch-start values with no known meaning (RB_RENDER_CONTROL bit 3, VFD_CONTROL_0 0xa0000, HLSQ_CONTROL_4, SP_SP_CTRL, GRAS_CL_CLIP_CNTL bit 19, UNKNOWN_*)
- TPL1_TP_MODE_CONTROL / SP_MODE_CONTROL field meanings
- CP_MEM_TO_MEM, CP_SET_BIN, CP_SET_CONSTANT bit 31, CP_REG_TO_MEM beyond Mesa's forms
- What CP_RUN_OPENCL after CP_EXEC_CS does in Mesa's compute tool
- Meaning of each CP_INVALIDATE_STATE bit
- Which unmarked type-3 opcodes the A4xx microcode implements
- UBO state blocks 6 and 7 layout
- CP_HW_FAULT layout and which errors halt the CP
- UCHE trap-base comparison semantics
- CP_PROTECT_CTRL bits, CP_POWER_COLLAPSE_CNTL bit 22, ME_INIT context-shadow offsets
- VMIDMT (0x1000-0x1380) and XPU (0x2c00) register blocks
- Cause of the A420 ASTC sRGB failure and of the disabled ir3 conversion-folding pass

### Qualcomm/AdrenoA5xx

**Open**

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

**Not attempted**

- AdrenoA6xx.Tables.md 'Raw magic register values' sentence hand-edited; its generator is unavailable, so regenerating would revert it (maintenance note in section 19)

**No public source**

- A605, A608, A613: chip ids, firmware, zap, protect/HWCG/GBIF tables, CGC and hang-detect values (no Linux or KGSL catalog entry in any tree, no firmware)
- CP_ME_INIT bit 7 (plain register init list) payload; bit 8 covers the same function
- ACPI (Windows-on-Arm) _HID and resource layout for the GPU/GMU/SMMU

**Needs a hardware test**

- Every sequence unmeasured; A6xx preemption (KGSL vs Linux); CP_ME_INIT bit 4 on A6xx; tiling/UBWC swizzle; Gallium CCU overlap with CP_BLIT; soft reset after failed bus halt; KGSL-vs-Linux value differences (hang-detect, prim_fifo, ROQ, HWCG, protect, CGC); RESBASE read-back of dwords 7-8

**Not needed by a driver**

- Meaning of most magic-register bits, HWCG table values, PC_DBG_ECO_CNTL threshold field, A662 GBIF_CX_CONFIG [9:6], UCHE_GBIF_GX_CONFIG 0x010200f9, CP_CHICKEN_DBG bits other than 2 (drivers write fixed values)
- Register access direction (RO/RW) not recorded by any source
- SQE microcode internals beyond the image layout and processor model

### Qualcomm/AdrenoA7xx

**No public source**

- A32 (0x43050a00) and A753 (0x43051701): SoC, GMU chip ID, firmware, lists, BCMs, record size
- A725 = gen7_4_0 and A735 = gen7_11_0 chip-ID mapping (inferred); A725 SoC from product listings only
- Chips behind gen71300/gen71600 firmware
- Host-ring LPAC bring-up sequence

**Needs a hardware test**

- No sequence run on A7xx hardware; KGSL no-BV path for A710/A720; direct SW fuse write on fused-down A750; cold GMU boot after CX collapse; effect of KGSL-only init values; RPMH_POWER_STATE use in slumber

**Not needed by a driver**

- CP save-area layout after the 64-byte preemption record header
- Non-ALLOW encodings of GMU_AO_AHB_FENCE_CTRL and fencing of registers outside the documented set
- Complete list of pipe-banked registers
- Global/local timestamp semantics and on-chip memory size
- DDR bandwidth of each fixed A730 BCM level
- What the A750 AQE engines do
- What CP DMS is
- RBBM_STATUS individual bit meanings
- Exact hardware condition of SYNC_THREADS

### Qualcomm/AdrenoA8xx

**Not attempted**

- Generator scripts for the companion tables are not in the repository

**No public source**

- Main document pre-existing items: chicken-bit/ECO values, Mesa 'magic' registers, A850 GBIF_CX_CONFIG bit 5, Mesa-only chips (X2-45 firmware, lists and GMU ID unknown)

**Needs a hardware test**

- HWSCHED hardware tests: priority-0 HFI queue headers, the soft reset that cannot be reached on gen8 (images set PLATFORM_CAPS bit 6), ISSUE_RECURRING_CMD sent without its IB list, the one-byte gen80200 PLATFORM_CAPS payload (no dynamic-priority bit), the IB size unit (bytes) in ISSUE_CMD, and the doorbell bits for LPAC without preemption and for sync objects
- Main document pre-existing hardware tests (HALT_SQE_RANGE, LRZ slice stride, GBIF settings, x285 IFPC, A810/A845 record sizes, SLICEID/USESLICEID)

**Not needed by a driver**

- How the GMU firmware implements FAST_CONTEXT_DESTROY (its purpose and the host protocol are documented, so a driver needs nothing more)
- Whether the firmware identifies LPAC contexts by context-flag bit 29 or by the LPAC doorbell bit, and what it does with the other uAPI-only flag bits (a driver sends both, as KGSL does)

**Covered by another document**

- AdrenoGmu.Hfi.md section 4 (queue priorities 10/10/40) and section 9.5 (IB size in dwords) disagree with KGSL's gen8 HWSCHED code. That sibling was not edited (outside scope); Hwsched.md sections 3.1 and 7.1 state the differences

### Qualcomm/AdrenoGmu

**Needs a hardware test**

- A850 family GBIF_CX_CONFIG bit 5 (0x20023020 in the list vs 0x20023000 that Linux finally writes); KGSL has no A850 entry
- CM3_FAULT at GMU2HOST bit 15 (KGSL) vs bit 23 (Linux); workaround documented: unmask both
- AHB_FENCE_STATUS bit 0 / bit 1 meaning inferred from how KGSL uses them
- A6xx AHB_FENCE_RANGE_0 0x80a008a0 (KGSL) vs 0x802800a0 (Linux)
- A8xx keepalive at 0x1f7e4 and fence poll in the GPU IRQ handler (KGSL does both, Linux neither)
- GMU AO CGC_MODE_CNTL: A8xx Linux 0 vs KGSL per-chip value; A750 Linux 0x20202 vs KGSL 0x20222 plus WFI_CONFIG
- HFI queue table size 168 (Linux) vs 210 (KGSL)
- A612 RGMU: KGSL firmware boot path vs Linux wrapper path
- TCM-retention warm boot on A7xx/A8xx (Linux uses it, KGSL never does)
- Effect of the KGSL thermal and BCL tables on A830/A840
- Whether the KGSL forced-off fallback after bus-halt or CX-busy timeouts leaves the GPU resumable

**Not needed by a driver**

- Which GPU client each SCID field of SYSTEM_CACHE_CNTL_1 / GBIF_SCACHE_CNTL1 (and the A8xx CNTL0 21:16, 27:22) selects; drivers write the same SCID to all
- CP_SQE_UCODE_DBG sections 1, 2, 3 and 6 contents (debug dump only)
- QRisc jumpd second source operand (disassembly of AQE support code only)
- PDC/RSCC sequencer microcode word format and hidden-TCS data 0x80000021/0x80000000 (copied as fixed values)
- Meaning of non-zero HFI INIT seg_id and CORE_FW_START handle (both drivers send 0)
- Data words of CLOCKS_ON, BUS_ON, RAIL_ON, HWCG, THROTTLE, NAP, DIDT, CB, DBQ, TDCVS, DCE (no driver sends these features)

**Covered by another document**

- Speed-bin to OPP tables (verified present in AdrenoA6xx.md section 1, AdrenoA7xx.md section 18, AdrenoA8xx.md 'Speed bins')

### Qualcomm/AdrenoCommandStream

**No public source**

- Payloads of CP_SET_STATE, CP_SKIP_IB_MODE, CP_GLOBAL/LOCAL_TIMESTAMP, CP_MEMORY_MAP_UPDATE, CP_RECORD_PFP_TIMESTAMP, full CP_PREEMPT_TOKEN, CP_BARRIER value meaning, CP_SCOPE_CNTL scopes other than 0
- CP_ME_INIT mask bit 7 (register init list without spinlock) dwords
- Two extra 64-bit addresses of A7xx absolute-mask CP_SET_BIN_DATA5
- CP_SET_MODE effect on draw-state groups (database note only)
- Host-driven LPAC ring initialisation (vendor driver leaves LPAC to the GMU scheduler)
- Layout of the AQE scratch buffer handed to the GMU

**Needs a hardware test**

- TLB invalidation by CP_SMMU_TABLE_UPDATE (documented by a KGSL comment)
- A3xx/A4xx ME halted after reset without an explicit HALT write
- Type 0/3 headers on A5xx and later (and 4/7 on older CPs)
- Packet crossing the end of an IB
- CP_RB_RPTR_WR with RPTR_WR_EN (R600 sequence)
- Type-7 header bit 14
- CP_EVENT_WRITE bit 30 on A2xx-A4xx
- Old-format protect base read as a byte address (bits 19:0) rather than the database's register offset (bits 16:0)
- A3xx/A4xx CP_ME_INIT field alignment inferred from the A2xx field order
- Nothing in the document has been tested on hardware

**Not needed by a driver**

- Old-format CP_PROTECT_CTRL value 7 bit meanings (a driver writes 7)
- CP_RB_CNTL.POLL_EN (bit 20): named only, every driver leaves it 0
- Type-1 header field positions and length (KGSL-3.4, Mesa's disabled decoder and Xenia disagree; no driver emits it)
- Low bits of A2xx dword 0x200001f2, which bit of operation-mode value 2 does what, per-bit split of A5xx workaround values
- Visibility-stream binary format and CP handling of a stream that overflowed in the same batch
- SMMU FSYNR1 bits above 7:0 and UCHE_CLIENT_PF bits 3:0 values other than 1
- AQE internal protocol beyond the operation numbers forwarded by CP_SEND_ME_TO_AQE
- CP_SET_UNK_BIN_DATA layout (drivers use CP_SET_BIN_DATA5_OFFSET)
- Exact comparison done by CP_TEST_TWO_MEMS

### Qualcomm/Ir3ShaderIsa

**No public source**

- A3xx compute system-value register fields (HLSQ_CL_CONTROL_0_REG etc.)

**Needs a hardware test**

- Instruction-cache size on A6xx gen3+, A7xx and A8xx (KGSL dumps suggest A8xx is larger)
- Minimum SP_xS_BASE alignment (32 vs 128 bytes)
- Padding after end on A6xx+
- Bindless descriptor-set alignment below 64 bytes
- Ordering of SP_UPDATE_CNTL and HLSQ_SHARED_CONSTS for A6xx shared constants
- Where compute THREADSIZE comes from on chips without double wave size
- (sat)/DM on a float-to-float cov
- Texture prefetch on A825/830/831
- A3xx/A4xx reg_size_vec4, A4xx wave size, empirical A3xx-A5xx fibers_per_sp
- Nothing in the document has been checked on real hardware

**Not needed by a driver**

- Operation of never-emitted opcodes: flow_rev, bkt, brax, cmpv result, setrm, madsh.u16, sel.s*/sel.f* condition, conv, convm, rgetinfo, mova.r R0/R1
- Opcodes without isaspec encodings: stks, stkr, xset, xclr, dbg, resfmt, pipr, pipc, emit2, endls
- Hardware effect of (ul), (last), cat5 bit 17, other geometry vertex-flag bits, and what lock/unlock lock
- Integer immediate on a float cat2 operation
- Whether brac bypasses the branch stack
- Root causes of the QCTDD quirks and of the samgq split
- Meaning of regids 0xe0-0xf3 (r56-r60)
- A3xx (nopN) encoding (use (rptN)nop as the vendor binaries do)

**Covered by another document**

- A8xx register-level changes beyond the generated stage-register table (covered in AdrenoA8xx.md and AdrenoA8xx.StateRegisters.md)

### Qualcomm/DisplayMdpDpu

**No public source**

- QSEED3/3LITE coefficient LUT contents and detail-enhancer values (closed user-space colour library)
- HDCP 2.2 protocol (TrustZone application only)
- WB DITHER_BITDEPTH, MATRIX_ROW, downscaler, N16_INIT_PHASE and WB CSC field layouts
- DP serdes/TX/swing/AUX values for qcom,hawi-qmp-usb3-dp-phy

**Needs a hardware test**

- General: no sequence in the document has been run on hardware
- PCC negative coefficient encoding (two's complement S2.15 presumed)
- QSEED2 non-zero pixel extension correctness
- Linear surface address/pitch alignment
- DSI 7nm C-PHY path
- DSI v4 clk_post/clk_pre minimum rounding (Linux up vs downstream truncate)
- HDMI DDC SCL rate and REFTIMER 27 vs 19 on 19.2 MHz SoCs
- HDMI 8960 PLL power-down bits written by Linux
- DSI 10nm rescode offsets and LDO level per board
- DP LTTPR transparent vs non-transparent mode choice
- DP MST and DSC over DP (downstream only)
- HDCP 1.x (Linux only)

**Not needed by a driver**

- CREQ LUT entry indexing and per-level meaning

### Arm/MaliUtgard

**No public source**

- Mali-200 programming below the job level (L2/MMU presence, unit offsets, other PLBU commands, unit of the common-block size field)
- Mali-470 GP product ID
- Mali-450 DMA unit at 0x12000 programming
- PLBU/VS UNKNOWN1/UNKNOWN2, VS CONTINUE, primitive mode 0xF meaning
- GP source codes 8-11, store source 5, accumulator op 3, unknown_1 other values
- PP registers $6-$11, register precision, unknown instruction fields, multiplier opcode 4, framebuffer-read details, normalise source
- RSW uniform count code meaning, word 2 bits 27:24, word 14 bits 11:0/16, word 13 bits 6/10-11/13, word 12 bits 3:0
- WB Target AA Format codes, big-endian/dirty-bit flag positions, layout 1, global-test registers
- PP WATCHDOG_TIMEOUT offset/reset value and GP HANG source
- Write-bound register layout and counter limit-enable bit position
- PP heat-map record format
- L2 slave-port to GPU-unit mapping for counters
- Subpixel specifier field encoding (0x77 = 1/16 pixel known)

**Needs a hardware test**

- fp16 tile-buffer clear colour encoding
- B5G5R5A1 tile-buffer layout
- Reason Mesa widens the viewport for wide lines
- Broadcast-region read combining
- ZAP_ONE_LINE operand (PDE index vs page address)
- PAGE_FAULT_DONE replay vs drop
- RSW word 13 bits 8/9 early-Z test vs update
- RSW word 3 bit 0 depth-test vs depth-write
- Origin Y meaning (Mesa vs limadriver)
- PLBU store-state 0xA00001xx and 0xD0000000 flush commands
- PLBU semaphore operand encoding
- PRIMITIVE_SETUP bits 11:8 (block scale vs index size)
- WB downsampling factor codes

**Not needed by a driver**

- DLBU working-page contents and START_TILE_POS group split/order
- Polygon-list format written by the PLBU and PP list command names
- Reset values of registers outside PP frame/WB units

### Arm/MaliMidgard

**No public source**

- Descriptions of errata known only by number (11051, 11054, T76X_1909, T76X_3086, T76X_3700, T76X_3793, T76X_3960, T76X_3966, T76X_3979, TMIX_7891, T720_1386)

**Needs a hardware test**

- Power-up order the GPU itself requires (panfrost domain-before-supply vs Rockchip kbase supply-before-domain)
- Hardware confirmation: GPU_ID values vs Errata table, THREAD_FEATURES layout, L2/TILER_FEATURES fields, TEXTURE_FEATURES/JSn_FEATURES bits, JOB_IRQ_JS_STATE, tiler-only XAFFINITY affinity 0, interrupt-wiring check, both AS_MEMATTR values, TIMESTAMP gating, v4 counter dump order and enable granularity, second core group and per-core coherent groups, kbase errata workarounds, 16 MiB exec alignment and >16 MiB shader buffers, sub-64-byte strides

**Not needed by a driver**

- Byte/16-bit register access and HI-before-LO order for 64-bit pairs
- AS_PRESENT and MMU_FEATURES values per product (no Midgard entry in Bifrost/Valhall kbase software models)
- 1 GiB level-1 block entries in Mali LPAE
- AS_MEMATTR byte meanings beyond 0x48/0x4D/0x4F/0x88/0x8D; AS_TRANSCFG decode on Midgard
- JS_CONFIG thread-priority field width and values other than 8
- FAULTSTATUS source ids other than 0x03
- GPU_STATUS bits other than 2/7, PWR_OVERRIDE0, SHADER_CONFIG bit 4, JM_CONFIG bits 0/1 effect, ALLOW_SNOOP_DISPARITY effect, JOB_IRQ_THROTTLE reset value
- TEXTURE_FEATURES_3 on Midgard
- Secondary counter-set names; counter block header words 0, 1, 3
- Tiled-linear block format, geometry/fused job types, cache-flush job behaviour
- Pixel format word bit 21
- Bytes written by a zero write-value job; Polygon List Size body vs header+body
- Exact flat-tiling sizes and bin limit, polygon-list/tiler-heap internal format, the 0xA0000000 word
- Tiler weights effect and tiler-context bit 16
- AFBC render-target chunk size unit (value 9); v5 legacy blend shader word purpose
- Destination alpha on RTs without alpha; why single-sampled occlusion counts are x4
- Why executable buffers must not start or end at a 4 GiB boundary

### Arm/MaliBifrost

**No public source**

- Meaning of most kbase errata (10682, 11054, TMIX_7891/7940/8042/8133/8138/8206/8343/8456, TSIX_1116/1792, TNOX_1194, TTRX_3464, TITANHW_2710, GPU2022PRO_148, KRAKEHW_2321, GPU2017_1336)
- Counter sets 1 and 2 contents and SHADER_CONFIG ALT_COUNTERS

**Needs a hardware test**

- Nothing in the document has been checked on real hardware
- JOB_INT_JS_STATE split, JOB_INT_THROTTLE, JS_XAFFINITY, flush ends lock, L2_MMU_CONFIG encodings, IDVS group size, sparse AFBC slot placement, STACK_PWRON writability, protected mode sequence, SoC-to-GPU table
- JM_CONFIG FORCE_COHERENCY_FEATURES value on G71 (Linux 0xC, kbase 0x4) and field width
- G31/G52 disagreement between Linux and kbase on TLS_HASHING, 3-bit L2_MMU_CONFIG and TGOX_R1_1234
- v6 linear row-stride alignment for formats with mixed whole-byte channel widths (safe choice: align to pixel size)
- Contents of an absent core's counter block for a sparse core mask

**Not needed by a driver**

- PWR_OVERRIDE0/1 field meanings (only the Amlogic value is ever written)
- AFBC_FEATURES bit meanings (drivers only test for zero)
- AS_TRANSCFG INA_BITS/OUTA_BITS widths (Linux 55-VA and kbase 0 both work)
- JS_CONFIG THREAD_PRI width (only 8 is written)
- TLS hashing scheme (only the enable bit is needed)
- Tiler Context State words, Tiler Weights, polygon-list initialisation (Mesa leaves them zero)
- Per-chip AS_PRESENT and JS_FEATURES values (read from registers)
- EVENT_IRQ, per-slot EVENT registers, GPU_USER_IN/OUT, REVIDR, stage-2 MMU block, binding 'event' interrupt
- Reset value of COHERENCY_ENABLE (driver always writes it)
- Reason executable memory must keep off 4 GiB boundaries (the rule itself is known)
- Fault source-id core-id to unit mapping for Bifrost (fault reports only)

### Arm/MaliValhallJm

**No public source**

- Contents of the TTRX_3485 blob valhall-1691526.wa (needed only for G77 r0p0/r0p1, G57 r0p0, G78 r0p0, G68 r1p0)
- G78AE partition-manager message protocol (Arm's arbiter module is not public)

**Needs a hardware test**

- THREAD_FEATURES layout on v9 silicon (kbase JM layout vs Mesa's CSF-style reading)
- Tiler hierarchy-mask level sizes (Mesa's reading only)
- Hardware test list in section 19: GPU_ID values, L2/TILER_FEATURES widths, GPU_STATUS bits 0/1/4, L2_MMU_CONFIG fields, implicit unlock after FLUSH_PT, INA/OUTA widths, protected-mode entry and exit, TTRX_3485, HW_ISSUE_9435, JS_XAFFINITY reset value

**Not needed by a driver**

- GPU_ID arch_rev nibble of G77/G78/G68/G78AE silicon (kbase and Linux match without it)
- PWR_OVERRIDE0/1 field layout (only a vendor value for Amlogic non-v9 parts is known)
- Effect of writing JS_XAFFINITY bits 0 and 16 (the reset value already enables the tiler; no driver writes the register)
- JM_CONFIG bits 2..8 meaning on v9 (throttle on Midgard, coherency override on tMIx, MANUAL_POWER_CONTROL in kbase); leave as read
- COHERENCY_ENABLE reset value (always written after reset)
- Performance-counter header entries 0, 1, 3
- Which caches FLUSH_INV_SHADER_OTHER leaves alone
- Indexed vertex job (type 10) layout on v9 (malloc vertex covers every draw)
- GPU_FAULT_STATUS bits 10..15 on JM parts
- Meaning of non-zero L2_MMU_CONFIG limit values on v9 (kbase only writes 0)

### Arm/MaliValhallCsf

**No public source**

- v15: register offsets inside the moved GPU_CONTROL block, doorbell/LATEST_FLUSH placement, and firmware container v1.0 (header word 0x08, IFACE flag bits 28/29, whether the large zero sections must be backed). The RFC does not cover them and no other public driver supports v15.
- GPU_FEATURES bits other than 2..5 on v10..v14
- WA_CFG0 workaround bit list (per-product quirks-ext values)
- G510/G620/G625 tile-buffer sizes and rates (user-space only)

**Needs a hardware test**

- Sequences and values documented but never run on hardware. These are PWR_IRQ bits 30/31 vs 6/7, the v10-v13 shader state after MCU halt, the L2 power-up wait, all-L2_PRESENT power-up, AS_FAULTEXTRA meaning, MMU_IRQ [31:16] meaning, the doorbell count rule, the kbase protected-mode and perf-counter protocols, the decoded firmware entry layouts, the kbase errata workarounds, and the v15 RFC layout.

**Not needed by a driver**

- PWR_OVERRIDE0/1 field layout. No driver writes them except one Amlogic Bifrost platform write.
- AS_TRANSCFG OUTA_BITS encoding. Every driver writes 0.
- DOORBELL_FEATURES field layout (0x0C0; DISCOVER 0x060 on v15). The doorbell count comes from the DT window.
- Heap context bytes 8..31 (firmware-private; driver only zeroes them)
- Type-5 firmware entry meaning (OPTIONAL; skipped)
- FLUSH_CACHE2 flush-reduction comparison (driver only passes latest_flush through)

### Arm/MaliShaderIsa

**No public source**

- Which v15 architecture minor (8 or 14) belongs to which G2 product, plus revisions and 64-bit GPU_ID values

**Needs a hardware test**

- Valhall/v15 instruction-fetch alignment beyond 8 bytes (16 for blend shaders); 128 is used
- v15 register, last-use and uniform source coding (only constants and specials are established)
- Which value lands in which of r0-r15 for the v15 preloads
- v15 warp size (Mesa uses 16)
- Cause of the Bifrost DISCARD.f32 encoding fault (the scheduling rule is documented)
- Bifrost constant pair with two pc_hi constants (M1=5)
- v6 first-clause slot 6/7 waits through a leading NOP clause
- Midgard 8-bit ALU swizzles and inline immediates in 8/64-bit modes
- Operation-by-operation semantics beyond sections 8.9 and 9.10; hardware validation of the companion encodings in this project

**Not needed by a driver**

- Midgard ALU control word bits 16, 18, 20, 22, 24 (write zero)
- Midgard tags 6/7, texture word bits 36:35 and 67:60, 13 unknown writeout bits
- Midgard extended branch inputs 1-3 (drivers use input 0 only)
- Midgard LD_SPECIAL selectors other than 1/16/96/97 and PACK/UNPACK_COLOUR format specifier
- Bifrost job_management message type for DOORBELL/EUREKA
- Bifrost M1=6, M2=1 vs 3, and the hardware arithmetic of lohi
- Bifrost pixel-index sample value 128 ('mega sample')
- Bifrost/Valhall preload bit 6 ('PC', r54)
- Purpose of Valhall small constant 21 (its value is known)

**Covered by another document**

- Utgard GP/PP instruction sets

### Arm/EthosU

**No public source**

- U55 custom DMA interface: what the engine receives when custom_dma_cs = 1, and how it signals completion. The confidential integration manual 101887 is the only source; a web search found nothing more. A driver needs it only when CONFIG.custom_dma = 1.
- U55 USER_DEFINED registers and commands: whether each entry is one word or two in 0xb80-0xbbf, and what consumes the values. Vela never emits them and a driver can leave them unused.

**Needs a hardware test**

- What a U55 does when a stream writes through a region mapped to port M1, which has no write channels.
- Whether an operation without a LUT really overwrites the LUT on U55-32/64. The TRM's t = 0 rule says it does and Vela assumes it.
- No U55 device tree, hardware or MMIO/IRQ/clock values. Nothing about the U55 has been run on a device.
- Other hardware-test items already listed in section 19 (U85 TILE3X1, U85 16-bit LUT arithmetic, the Linux QCONFIG/write-port/Q-channel/privilege/first-reset behaviours) and no-public-source items (U85 RESIZE arithmetic, indexed DMA limits). These were not part of this pass and are unchanged.

**Not needed by a driver**

- The scripts that generated the U55 tables (scratch parse.py and build_u55.py, plus u55_template.md) are not committed. A driver does not need them, but regenerating the tables does. Command row count (98) and register coverage (every NPU_REG_ define) were checked against ethosu_interface_u55.h and match.

### Broadcom/VideoCoreIV

**Open**

- Nothing has been checked on real hardware.
- Not defined by the sources: the fields of IDENT2, CTnCS (beyond bit positions), CTnLC/CTnPC, BXCF, the SRQ/SQ user-program registers, VPACNTL, DBGE, FDBG*, ERRSTAT; the VPMSZ and VPMBASE units; BFC/RFC write behaviour; INT_SPILLUSE.
- The tile-list encoding the binner writes (compressed primitive packets 48/49, block links) and the NV/VG shader records (65/66) are not described.
- Whether FLUSH_ALL raises INT_FLDONE, and whether a tile with no store hangs.
- The VPM setup bit decomposition, the load-immediate 2-bit lane mapping, the ms_flags layout, stencil write-mask bits above 15, the width of the FS-number-of-uniforms field, and whether the hardware uses bits 7:0 of the extended-stride word.
- General-purpose compute through user QPU programs.
- Clock rates (250/300 MHz) and DVFS are firmware policy; the meaning of the PM_GRAFX ENAB bit; whether stopping the inrush loop early is safe.
- S16F/RGBA64 filtering; TMU1 behaviour is assumed to match TMU0; behaviour of register reads while powered off.

### Broadcom/VideoCoreVIandVII

**Open**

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

**No public source**

- SMI as a parallel-LCD display output: only the SMI_CS PVMODE/PXLDAT bit names are known, no sequence (no Pi board uses it)

**Needs a hardware test**

- ID values: SCALER_DISPID on BCM2711, SCALER6_HVS_ID, VEC_REVID, RP1 VEC STATUS.VERSION
- TXP PILOT/VERSION on BCM2712 MOP/MOPLET
- VEC FREQ3_2/FREQ1_0 half-word order (follow the code)
- GEN4 gamma load during scan-out; GEN5 PWL write acceptance
- DSI0 STAT ULPS/STOP bit positions and DSI0 long-read data location
- HVS state across system suspend
- BCM2835 HDMI_HOTPLUG bit 0 as connection state
- D0 PI_CMP_CSC offset order (CFG=1)
- GEN6 P030 SAND x-offset rule (mainline 12 px/128 bit vs downstream 24 px/256 bit; downstream preferred)
- RP1 PLL power-off value (driver writes PWR=0; irrelevant if the PLL is left running)

**Not needed by a driver**

- GEN6 LBM/UBM/COBA/COB_SIZE register encoding and the true LBM unit (the constant 1024 works)
- Purpose of the GEN6 per-plane trailing END word (write it)
- Reason for the T-format vertical-flip Y-offset reflection (rule known)
- Whether the GEN6 HVS has its own EOF status register (acknowledging at disp_intr is enough)
- Field layouts of GEN6 HISTCTRL/HISTBIN*, DISP_UPM/LBM/COB_ISOx and BAD_* registers
- Purpose of brcm,bcm2712-pixelvalve2 (no node, no route)
- RP1 internals not used by drivers (DPI COLORM/SHUTDN/TE/FORCE_IMMED, MIPI CFG block, D-PHY codes 0x10-0x12, Synopsys field widths, PIO programs for experimental interlaced/CSYNC DPI)

### Vivante/GCSeries

**No public source**

- SUPER_TILED_NEW layout on CACHE128B256BPERLINE cores (needed only for CPU access and sharing)
- DRAW_INDIRECT/COMPUTE_INDIRECT parameter layout (only Mesa's API layout for draws; nothing for compute)
- DEC400 compressed format and DEC400 register block
- VG pipe states (paths, tessellation, paint, image); only the GC355 kernel side is documented
- Interface to the SoC trusted firmware on kernel-secure SoCs (the galcore TA register sequence is documented)

**Needs a hardware test**

- Sync-point restart address (Linux +2 versus galcore's uncalled helper)
- Synchronisation of GPU-written indirect draw parameters
- BLT_MIPMAP_CONFIG.UNK5 and GEN_MIPMAPS with base level > 0
- Minimum shader-code alignment (64 bytes as used by galcore and the Linux flop reset)
- Module clock gating re-enabled after PM sampling on GC7000 r6202
- Galcore versus Linux init and reset values (pulse eater, MC_BUS_CONFIG, AXI config, clock-gating disables, soft-reset hold time)
- ASTC0 sampler settings
- Super-tile texel formula (matches the etna_viv tiling diagram)
- Asynchronous BLT FE, multi-channel FE, WAIT_FENCE, fence-out states, CHIP_SELECT (galcore only)
- 2D engine sequences beyond a clear (stretch and filter blits, blending, rotation, YUV, multi-source)
- Nothing in the document has been run on hardware (QEMU has no Vivante model)

**Not needed by a driver**

- CALL/RETURN semantics on the 3D FE (no driver emits them; LINK suffices)
- SNAP_PAGES bit meanings (write 0x1F as galcore does)
- WAIT_FENCE modes other than 2; LINK PREFETCH bit 8 on USC-reset builds
- BLT copy into a TS-enabled destination (no driver does it; resolve or disable the TS first)
- Names of UNK fields and trace magic values (PA_VIEWPORT_UNK00A80, PE_LOGIC_OP 0xE4000, GL_FLUSH_CACHE bits 10/11/14, image-word field names, DEC400EX field names, zero writes to state 0 after DRAW_2D)
- Function of the CO and WD blocks
- GL_STALL_TOKEN FLIP0/FLIP1
- Meaning of PM_PULSE_EATER bits 16/17/19/20/22/23 (the values written are known)
- chipMinorFeatures7..11 not readable from hardware (they come from the vendor database only)

### Vivante/VipNpu

**No public source**

- NN v6 strides, pooling, compression, SRAM caching
- Unused descriptor features (brick mode, PReLU, max/avg pooling, partial_cache_data_unit, direct stream from SRAM, circular buffers, per-channel post-mul, border modes, other TP ALU features, tile lists)
- Scaling fields for 16-bit, FP16 and BF16 data; 4-bit types
- Bytes 128-191 of the 192-byte NN descriptor on NN_TENSOR_ADD_FIELD_MOVE_TO_EXT_CMD cores (C4, C15, C17-C21, including the A523)
- TP_BFLOAT16 LUT trailer and block swap for ReLU/abs
- NN/TP performance-counter registers
- ST VIP SoC and device-tree node

**Needs a hardware test**

- NN v8 header layout for 12-core chips (C16, C18, C20)
- Non-square TP transpose/reshuffle roles and Y-split offset
- v8 addition reshape for width 4/3
- v7 strided depthwise dimension 6/7
- Requantiser/TP rounding; rounding_mode values other than 1
- Needs-a-hardware-test list: FE during a job, VIP SRAM 0-0x7FF, GL_SRAM_REMAP_ADDRESS reset/window, soft reset vs MMUv2_CONTROL, FE restart END+8 vs +2, TP bit 0 with fewer cores, SMALL_BATCH, v8 no_flush, kernel cache end 0x880 vs 0xA00, v8 depthwise kernel_z_size, padding value, SH_EU on 0x7120, PM_MODULE_CONTROLS bit 22, C1 VIP SRAM size, overall hardware status

**Not needed by a driver**

- Unknown registers (PS_UNK10A4, PS_MULTI_CLUSTER_UNK10A8, GL_TP_CONFIG, GL_UNK03950 other bits, GL_NN_CONFIG bits 1:0/7/12, OCB remap, multi-cluster, 0x090 bit 6)
- Instruction-address low bits other than 0 and TP bit 0
- Partial kernel-cache pattern semantics
- NN v8 ZRL run-length table and length-8 symbol semantics; customer 0x99 coder
- TP fully-connected kernel header format
- TP output-loop nesting order
- System-sleep pairing

### Imagination/PowerVrRogue

**No public source**

- Volcanic per-job command payloads (geometry/fragment/compute/transfer/ray), built by the closed user-mode driver; the DDK defines only CMDTA3D_SHARED
- Mapping of DDK Volcanic BVNCs to C-/D-/E-Series product names (searched the DDK, Mesa, Linux DT bindings and the web)
- No public Volcanic firmware image, none built with SUPPORT_OPEN_SOURCE_DRIVER_FIRMWARE
- ERYX_TOP_INFRASTRUCTURE register definitions (no listed core uses them)
- Register window size mapped by real Volcanic SoCs (no public device tree)

**Needs a hardware test**

- META slave port on HSV1 MRUA cores: rgxstartstop.c path (MSLVCTRL1 0x30C0) versus rgxfwutils.c path (0x3080/0x3040/0x3000)
- Precedence of overlapping MMU page-size range registers
- Full RGXStart/RGXStop sequences per core family
- Watchdog/FAULT_FW EVENT_STATUS bit positions and FAULT_FW_STATUS decode
- RISC-V boot remap windows covering the firmware heap

**Not needed by a driver**

- Unused register-variant tokens (HM, VPU, GCC, ...) and the MHPW selector feature
- Testbench registers in rgxtbdefs_km.h

### Apple/Agx

**Not attempted**

- Generator scripts for Agx.Firmware.md live only in the session scratchpad (/tmp/claude-1000/s/381006603301/scratchpad/agxgen.py, agxlayout.py, agxhw.py, agxinit.py, agxregs.py), not in the repository; the value tables in sections 12-14 still use the driver's own short expressions (notation now explained in the header) rather than prose

**No public source**

- Firmware ABI versions other than 12.3/12.4/13.5, and G14X with other than 13.5
- G15 and later GPUs (M3 onward)
- Meaning of unknown user-space state bits (barrier bits, USC/Counts unknowns, ISP_BGOBJVALS bits 8-10, Index list Unk 1/2, layout 3, image modes 1/2, compression modes, PPP_CTRL bit 0, linear stride unit, point-sprite origin, occlusion accumulation, memory cache fields, opaque-black border, helper ops 4/5) and the (unverified) notes in Agx.Structures.md/Agx.Opcodes.md; Mesa's working values are recorded
- Indirect draw record layout read by the VDM
- Coefficient register contents and conservative-depth codes
- Instruction timings, eight-trap prefetch padding, encodings outside AGX2.xml

**Needs a hardware test**

- Firmware bring-up sequence, InitData values and per-version structure layouts (Agx.md 7.2, 8, Agx.Firmware.md), RTKit/doorbell messages
- UAT formats, handoff lock, cache-flush completion order (Asahi vs m1n1), range-TLBI chunking quirk
- Halt/resume and channel-error recovery
- Tiler-heap growth and GrowTVBAck tag on 13.3+ (0xe Asahi vs 0xd m1n1)
- Power-zone reader quirk and T602x CS/AFR leakage-coefficient crossing
- GPU coprocessor restart, suspend and resume (no implementation; experiment described)
- isp_merge_upper_x/y product vs division (all implementations divide)
- Control-stream call nesting depth
- Soft-fault read results with fault_control 0xb

**Not needed by a driver**

- GPU MMIO control-register offsets and the G14X register-number-to-offset mapping (firmware programs them; driver passes values/pairs)
- Meaning of firmware unk_* fields, unknown device-control/event/statistics tags, GpuContextData bytes, priority-record fields, Notifier state, fault_control bits, per-chip tables (values to write are known)
- Firmware/CDM meaning of cdm_ctrl_stream_end (kernel copies it through)
- I/O-report message types 8 and 0xC payloads (echo is sufficient)
- VDM Tessellate block (never emitted; Mesa emulates tessellation)
- Meaning of the sgx+0xd14000 write done by macOS and m1n1

### Virtual/VirtioGpu

**Needs a hardware test**

- QEMU error responses of section 6 never exercised against a running QEMU
- QEMU cursor behaviour: UPDATE_CURSOR/MOVE_CURSOR with resource 0, negative positions, non-64x64 resource
- UNREF of a resource on a scanout, and MAP_BLOB returning caching NONE with QEMU+virglrenderer
- virtio-vga BAR layout and the switch back to VGA mode on device reset
- Mesa vs virglrenderer video profile/chroma enumeration mismatch observed on a real host
- Native-context host checks and Venus ring checks (16 MiB limit, zero monitor period, ring-only commands inside a ring)
- Cross-domain, gfxstream (Vulkan/GLES/renderControl packets, checksum v1) and vtest against crosvm/gfxstream host/virgl_test_server

### VMware/Svga

**No public source**

- Screen target formats beyond P8, R5G6B5, X8R8G8B8, B8G8R8X8_UNORM
- Whether queued context-1 command buffers keep running after an error stops context 0

**Needs a hardware test**

- Command buffers above 512 KiB without CAP2_CB_MAX_SIZE_4MB on a VMware host
- Cache coherence rule on arm64 VMware hosts
- Device state retention across guest suspend to RAM
- Overlay first-flush and colour-key quirks on current hosts
- Host clearing FIFO BUSY when idle
- Actual host limits (MOB_MAX_SIZE, GBOBJECT_MEM_SIZE_KB, MAX_PRIMARY_MEM, GMR limits, devcaps) on Workstation/Fusion/ESXi

**Not needed by a driver**

- MSI-X vector per SVGA_IRQFLAG (a handler on every vector that reads the full status is correct either way)
- SVGA_REG_CMD_PREPEND_LOW/HIGH protocol
- SVGA_REG_BLANK_SCREEN_TARGETS (58) and DEVEL_CAP (60)
- SVGA_REG_FIFO_CAPS (68) value on a VMware SVGA3
- SVGA_REG_DIRTY_TRACKING (83) direction and effect
- SVGA_REG_FENCE_GOAL (84) comparison rule
- MOB fence with flags / SVGA_IRQFLAG_MOB_FENCE (no command id)
- CAP2_MOBFMT_16K_PT64 format value
- CAP2 CURSOR_MOB_ALPHA3D, FRAME_TYPE, COTABLE_COPY, TRACE_FULL_FB, LO_STAGING, VIDEO_BLT semantics
- Surface flag bits 41..43 positions
- Behaviour of LOGICOPS_*, SHADER_IFACE, WRITE/HINT_ZERO_SURFACE, ACTIVATE/DEACTIVATE_SURFACE, UPDATE_GB_SCREENTARGET_V2/_MOVE, SCREEN_DMA change map, REDEFINE_GB_MOB64 effect on bound objects
- SVGA_FIFO_RESERVED_UNKNOWN usage
- SVGA3D_MOBFMT_EMPTY / MOB_EMPTY_BASE and exact GB_MOB_FENCE behaviour

### Rockchip/RknnNpu

**Open**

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

**No public source**

- DBC response status codes other than 0
- Whether a fence also waits for another DBC's transfers
- Long-running command matching: whether the final response carries the original or the last PROGRESS_CHECK sequence number
- Message formats on the LOOPBACK, DIAG, QDSS, TELEMETRY and DEBUG channels, and the QRTR services on IPCR
- Semantics of the NNC commands the runtime does not use (VC reservation, device config, attestation, decryption, MQ/MQTH)
- AIC200 specifics beyond those covered (no firmware published); AIC080 is assumed to equal AIC100
- HMX instruction set

**Needs a hardware test**

- Partial execute of a no-data multi-request slice: no response and a WAIT timeout (derived from documented facts)
- Sahara transfer-mode mismatch behaviour
- Booting with only the published images (fw4, fw6 and fw8 are missing)
- Semaphore virtualisation through the GSM
- Fence flag values on the mainline uAPI
- SOC_HW_VERSION decode 0x60110200
- RDDM on AIC100
- Nothing in the document has been checked on hardware

**Not needed by a driver**

- BAR4 contents and purpose
- Activate options bit 16
- Linked-list DMA descriptor format (cmd bit 3 = 0)
- How the QSM enables force MSI
- Fence on a disabled semaphore command (avoided by using an enabled NOP)
- AIC100 values of MHIREGLEN, MHIVER and DEBUGOFF, the debug block, and the count of valid BHI_MSMHWID words
- Names of the hash-segment header words
- Absolute card physical memory map
- DCVS frequencies per activation state
