# AMD Navi 4x (GC 12.0.0 Navi 44, GC 12.0.1 Navi 48; RDNA 4): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/AMD/Navi4x` (manifest `Driver.unit`, name `AmdNavi4x`, namespace
`hardware::amd_navi4x`, built for every architecture) is written from [docs/Hardware/AMD/Navi4x.md](../../AMD/Navi4x.md) and its
companions. It needs the wave 1 units AmdgpuCore (discovery table, IP versions, firmware-name type), FirmwarePspSmu (common and
graphics v2 firmware headers), AtomBios (VBIOS fetch, image, interpreter, ASIC_Init) and VideoCodecs (VCN 5.0 / JPEG 5.0 sequences,
rings, interrupt routing; linked by an explicit source list, integration request R7). Navi3x (same wave) is used only through its document.

Pass 1 built the bottom of the stack: the generated register table (every register of the KernelRegisters companion plus the PCIE_LC
registers of 15.3) and the IMU register RAM table, identification, firmware names and feature gates, the firmware parsers, register
access by (block, segment, index) with the RSMU path beyond the window, the banked selections, RLC safe mode, SMUIO, and the register
sequences of the GFX bring-up (7.3, 7.6, 8.3, 8.4, 8.5), NBIF/HDP/PCIE (4, 6.5, 7.1, 7.2, 14.2 step 2, 15.3). Pass 2 added the debugger wave reads and the user-readable register list (6.4, 15.6), memory management (9.1-9.5: VRAM and
GART placement, the GART in the frame-buffer aperture, both hubs, the engine 17 flush, faults, per-process page tables) and the
interrupt handler (14.1-14.3 on top of `amd_core::AmdCoreIh`). Pass 3 added the device instance and its registration (checklist B1,
B2: BARs, discovery, identification, the 7.1 reset inputs; the unit now has a `register:` line), the doorbell aperture enable (C3),
the device-info facts for the user interface (H7, part), the clear-state buffer (F10) and the queue descriptors (G2). Pass 4 added the firmware placement of the two non-PSP load paths (F13 direct load of PFP, ME, MEC, MES and SDMA;
F14 the RLC backdoor autoload buffer) and the SDMA kernel rings (H1: 7.5 queue 0 on both engines, stop, idle, soft reset, the ring in
GART-mapped system memory, the ring, indirect-buffer and preemption sequences of 10.6/10.7). Pass 5 added the command-processor
queues (`AmdNavi4xCp`): the kernel queues without MES (F16: the KIQ on the MEC and graphics ring 0 through CP_RB0), the MES pipe
sequences and both MES pipes brought up as 7.4 orders them with and without the unified firmware (G1), MES submission and the KIQ
packets on top of amd_core's MES and KIQ (G3), and the PM4 kernel rings with their framing, fences, ring and indirect-buffer tests
(G4). Pass 6 added the queue and pipe recovery of 15.4 (`AmdNavi4xReset`, and the SDMA form in `AmdNavi4xSdma`): the five register
forms inside RLC safe mode, the MES RESET message for kernel rings, the descriptor restored from a saved copy with the ring cleared, the
ring mapped again and tested; and the compute-unit bitmap of DEV_INFO from the 7.6 topology (H7, part). A review pass added the SDMA 7.0 packet forms that amd_core's SDMA 6 writer cannot emit (10.6/13.3: the 8-dword copy with the compression dword, the fill with "compress", PTEPDE GEN, GCR) and `submit_words` to put them on a kernel ring. Pass 7 added the PSP load path (F1, `AmdNavi4xPsp`): the amd_fw device of the unit
(segments, SMN, HDP flush, GTT buffers at any power-of-two alignment through the GART), the GC 12 images in the firmware buffer with their
microcode IDs, the 14.0.5 TOC file, the file set of 8.1, and the whole FirmwarePspSmu v14 load (bootloader, ring, reservation queries,
LOAD_TOC, every LOAD_IP_FW, AUTOLOAD_RLC), suspend, resume and stop. Pass 8 (wave 2c) joined the pieces into the bring-up (F15, `AmdNavi4xEngines`): one call per load path (PSP,
RLC backdoor autoload, direct load) that brings up the common blocks, GART, IH, PSP, the graphics core (7.3 steps 1-11), MES, the kernel
graphics ring and up to four compute rings (mapped through MES and tested), both SDMA engines and clock gating, in the 7.2 order, with
its exact reverse and every failure undone; end-of-pipe interrupts complete the fences of the ring they name; 15.5 suspend and resume of
every block (H4b) with the GART table kept across the loss of video memory and the 7.1 S3 check. `start()` now runs it with the files
of the firmware source (contract 12: a missing file fails start() and names it) and, on x86-64, attaches an MSI to the IH; the video BIOS
and the reset (B4), display and video (H6) and the 3D interface (H7b) are still open. Implementation pass 2 of wave 2 added
LSDMA 7.0 (13.2: the PIO copy and fill cut into 26-bit pieces, memory power with the other 15.1 gating; `AmdNavi4xLsdma`) and the 15.8
memory error reporting (`AmdNavi4xRas`: the RAS decision, the UMC 8.14 counters through SMN with their init and query, the DF ECC
interrupt running the query, the ATHUB fatal-error event checked after every IH pass); SMN moved into `AmdNavi4xMmio` so that the PSP
device and the UMC share one lock on the index/data pair. Implementation pass 3 added the SMU (F2, `AmdNavi4xSmu`): FirmwarePspSmu's
swsmu start (7.3 steps 2-12) on MP1 14.0.2/14.0.3 with the 15.7 tables in video memory, the combined power-play table read and parsed
(`AmdNavi4xSmuTables.hpp`, generated from Navi4x.SmuInterface.md), the DPM tables of seven clocks, THM 14.0.2 thermal range, cached
metrics (the device's `temperature_millicelsius()`), the 15.10 suspend, resume, unload and the mode-1 reset message; it is step 5 of the
bring-up, and power management on the direct and backdoor paths now runs when the PSP already started the PMFW. Implementation pass 4
added the video BIOS and the mode-1 reset of 7.1 / 15.4 (B4, `AmdNavi4xVbios`, on the wave 1 AtomBios unit): the VBIOS is read before
every bring-up, and a card whose security OS is alive is reset through the SMU debug mailbox and posted by ASIC_Init before the bring-up.
Implementation pass 5 added the INFO answers of section 17 (H7b, `AmdNavi4xInfo`, the device's `amd_core::IAmdInfoDevice` from
`AmdNavi4xDevice::info()`): blocks and rings, every firmware version, memory with the kernel's pinned buffers, DEV_INFO with the counter
clock, DPM range and memory type of the video BIOS, the SENSOR readings of the 15.7 metrics table (`AmdNavi4xSmu::metric`,
`pstate_clocks`, offsets generated from Navi4x.SmuInterface.md), READ_MMR_REG, VBIOS, RAS, the 13.1 codec table and the VRAM-lost
counter; every start, stop, suspend, resume and query now takes one life-cycle lock. Implementation pass 6 added the 15.9 detection of an
SR-IOV virtual function (H5c, part): `RCC_IOV_FUNC_IDENTIFIER` read through `amd_core::detect_virtualization` into the device facts and
DEV_INFO's `sriov_vf` / `passthrough`; a VF is identified only (no VBIOS read, no 7.1 reset, no engines, no S3 check), since the VF
bring-up itself is still open. Wave 2 implementation pass 1 (of the review's defects) wired the video BIOS into the bring-up
(`read_vbios_board_facts`: the boot clocks of DPM-off clocks for the SMU, memory and SRAM ECC, the dynamic boot configuration and the
memory kind; memory ECC now decides the RAS coverage of UMC and DF), started the RAS TA after the PSP load (GECC policy, init flags,
UMC/DF features; `RAS_ENABLED_FEATURES` reports the TA's features), and added BACO runtime power management (15.4; FirmwarePspSmu
15.8/15.10: `AmdNavi4xDevice::runtime_suspend/runtime_resume`, BAMACO with MACO, ArmD3 with audio, the PMFW not loaded again on the way
out).
**Nothing has run on hardware or in QEMU** (QEMU has no Navi 4x model). The tests compare the code with a register model
written from the same document, so they show agreement with the document, not with silicon.

Wave 2 pass 2 added GDDR6 memory training (F17): CPU access to video memory through the aperture and MM_INDEX, the PSP runtime
database (which now also decides SCPM), the training area from the discovery reserved-memory table, and the long and short trainings
in step 1 of the PSP load with the driver's training cache.

Wave 2 pass 3 added per-process page tables in video memory written by SDMA (9.2, checklist D6: `AmdNavi4xVramAddressSpace` on
`AmdNavi4xSdmaTableWriter` and the new fenced submission `AmdNavi4xSdmaRing::submit_fenced`), with a CPU copy that repairs video memory
after a failed update or a loss of video memory.

Wave 2 pass 4 added the video engines (H6a, `AmdNavi4xVideo`): VCN 5.0.0 and JPEG 5.0.0 brought up after the graphics engines
(18 step 15) with the VideoCodecs unit's sequences, the VCN image given to the PSP (or copied into the VCPU buffer off the PSP path),
the SMU power messages, the unified and JPEG rings with their doorbells and S2A routing, ring and IB tests, the IH routing of clients
VCN/VCN1, stop, suspend and resume. To let the VideoCodecs rings (DMA memory below 4 GiB, programmed by bus address) reach their
memory, the memory plan now opens the system aperture of 9.3 step 2 as an identity window over MC [0, 4 GiB) and places the GART at
4 GiB when video memory starts at or above 4.5 GiB.

Wave 2 pass 5 turned on dynamic power gating (13.1): VCN starts with the DPG sequence on both chips and JPEG on Navi 48; with the
security OS running the DPG writes are recorded into SRAM images that the PSP replays (`AmdNavi4xPsp` now implements
`amd_video::AmdVideoPsp`: LOAD_IP_FW of VCN0_RAM, VCN1_RAM and JPEG_RAM), otherwise they go through the LMA window. It also added the
hang recovery of the video engines (VideoCodecs 15.5: `AmdNavi4xVideo::check_hangs`, `reset_vcn`, `reset_jpeg`).

Wave 2 pass 6 added the upper video interface (H6b, `AmdNavi4xVideoCodec`): the instance's `video_codec()`, VideoCodecs'
`AmdVideoCodecDevice` over the unified ring of the first running VCN instance, with 48 MiB (decode) and 32 MiB (encode) of CPU-visible
video memory handed out by the engines (`IAmdNavi4xVideoWork`: MC address vram_start + offset, BAR 0 physical address + offset, mapped
through `DriverServices::registers`). `AmdNavi4xVideo` tells it (`IAmdNavi4xVideoClient`) after every start, resume and recovered reset
of that instance, and before every stop, suspend (BACO included) and reset, so it ends every engine-backed session first; the session
objects it hands out live on and reopen on the CPU (or on the engine again after the next up), from the next keyframe. Only
`AmdNavi4xRegistration.cpp` names the factory, so only the tests that link it (AmdNavi4xDeviceTest, AmdNavi4xVideoCodecTest) link
the VideoCodecs device and the software codecs; the other test lines list the unit's sources explicitly instead of `@unit`.

A review pass after pass 6 programmed the 7.3 step 7 constants (F8: `GRBM_CNTL.READ_TIMEOUT`, `DB_RING_CONTROL.COUNTER_CONTROL`) and
recorded GFXOFF (15.2, H2c) as open. Still open from the document: H2c GFXOFF, H5c-2 the VF bring-up, H6b-2, H6c display, H7c
`graphics_device()`, and the section 17 user-space interface (buffer objects, command submission with the 10.2 job framing and the
cleaner shader, user queues), which none of the passes has started.

Wave 2d pass 1 started section 17 and finished H2c. GFXOFF (15.2) is on: `AmdNavi4xGfxOff` counts the holds on the graphics core,
the SMU sends AllowGfxOff (0x28) at the end of the bring-up and DisallowGfxOff (0x29) before every direct access (the TLB's direct
GFXHUB flush, READ_MMR_REG, the INFO register reads) and before stop and suspend; the RLC starts with the SMU handshake when GFXOFF
is used. Once the MES runs, TLB flushes go to it (6.7, 9.4: MISC write-then-wait on the KIQ pipe with unified MES; INV_TLBS by PASID
from unified MES 0x84), and the GART flushes after letting its table lock go. The kernel-to-user side has the GFX12 job frame of
10.2 (`AmdNavi4xJob`: COND_EXEC, pipeline sync, RUN_CLEANER_SHADER under isolation, the 9.4 ring flush with PFP_SYNC_ME and the PASID
lookup write, CONTEXT_CONTROL, ACQUIRE_MEM, FRAME_CONTROL with TMZ, the IBs, the user fence), the scheduler ring over each kernel
ring, the CS device (`AmdNavi4xCsDevice`, amd_core's `IAmdCsDevice`: VMIDs 1..7, one scheduler per graphics and compute ring, kept
across suspend) owned by the engines, and the user-queue descriptors of 10.3 with the 8.1 gates (`AmdNavi4xUserq`). What is still open
of section 17 is the per-process glue (render-node files, GEM / VA / user-queue platforms, the ioctl dispatch and the scheduler
thread): integration request R9.

Wave 2 implementation pass 2 wired the job time-outs (H4d): the CS schedulers now take `AmdNavi4xRingRecovery` as their time-out
handler, which resets the hung kernel ring at the queue level (MES RESET or the register form), then at the pipe level, and otherwise
kills the ring's schedulers and asks for the full reset, which `AmdNavi4xDevice::reset_gpu()` performs (mode 1, ASIC_Init, the bring-up
again). GPU_RESET_COUNTER moves with each recovered ring and each full reset. It also fixed the ring recovery itself: completing a
ring's fences after a queue reset now writes the fence memory too, since the jobs emitted again wait on it in their pipeline sync (the
CP would otherwise have waited forever for the job that died with the queue).

Wave 2 implementation pass 3 started H7c with its lowest layer (H7c-1): generate_registers.py now also writes the GFX12 graphics
registers, descriptor fields and enumerations (`AmdNavi4xGfxRegisters.hpp`), and `AmdNavi4xGdState` encodes the section 11 state from
them (preamble, geometry rings, targets, viewport, fixed-function state, descriptors, draw packets). The queue, the `IGraphicsDevice` and
the instance hook (H7c-2 to H7c-4) are still open. amd_core's PM4 writer refuses the GFX12 user-configuration registers above 0x31000,
so the register lists form their own packets (integration request R11).

Wave 2 implementation pass 4 added the queue the 3D device runs on (H7c-2, `AmdNavi4xGdRingQueue`): GART memory in 64 KiB aligned
runs inside the shader window of 11.2 (CPU-visible blocks from 4 MiB chunks or one DMA buffer each, GPU-only memory such as the 10.5
MiB geometry-ring buffer of four shader engines in 2 MiB DMA buffers mapped back to back), and one kernel IB per run on the graphics
ring in the 10.2 frame with a fenced wait (a time-out leaves the queue lost and keeps every block). The graphics ring is shared with
the CS scheduler: the CS ring now reads its pipeline-sync value and the context-switch decision inside the ring's lock
(`submit_fenced` reports the number of a fence published alone), and switches context after a kernel job
(`AmdNavi4xCpRing::note_kernel_job`). The `IGraphicsDevice` and the instance hook (H7c-3, H7c-4) are still open.

Wave 2 implementation pass 5 finished H7c. `AmdNavi4xGraphicsDevice` is the `graphics::IGraphicsDevice` for GFX12 (H7c-3): TGSI
shaders compiled by GcnIsa's `AmdIsaShaderBackend` for the GFX12 target (the unit now `needs:` GcnIsa), the NGG vertex stage and the
pixel stage encoded by `AmdNavi4xGdStages` (stage enables, subgroup sizing, the parameter exports and the pixel-input link by semantic,
the viewport floats in software floating point), pipelines kept as register lists, and every submit one IB on H7c-2's queue: the
preamble and geometry rings, per pass the targets and a clear drawn with the device's own two shaders, the draws with their
descriptor table and constants in a per-submit data block, and the end-of-pass flush. `AmdNavi4xDevice::graphics_device()` (H7c-4)
makes the device and its ring queue on the engines' graphics ring and GART when they come up and destroys both before they stop,
suspend or reset; AmdNavi4xDeviceTest clears a target through it on the CP model after start, after resume and after a full reset.
Still open: H7d-4 (the waits on R9 and R10), H6c display, H5c-2 the VF bring-up and H6b-2.

Pass 6 started the display (H6c, split into three parts) with H6c-1, the DCN 4.0.1 display engine on DisplayCore: the display VBIOS
adapter (`AmdNavi4xDisplayVbios`: the command tables, the 12.16 clocks, the board's links on PHYs A..D with their HPD pins) and the
engine (`AmdNavi4xDisplayEngine`: identity from the discovery DCE entry, the DMCUB on the PSP and backdoor paths, 7.2 steps 1 to 15,
the SMU 14 watermark table through the display mailbox, HPD pins with their debounce, the outbox interrupt and its notifications,
vblank, suspend/resume/reset). DisplayCore's own 7.2 sequence stops at step 5 on DCN 4.0.1 (no DIG back-end programming for that
version), so the engine composes the steps from DisplayCore's step functions and does steps 5 and 6 on the DCN 4.0.1 DIO registers
itself (integration request R12 moves them into DisplayCore). The unit now `needs:` DisplayCore; to keep every other test from
compiling DisplayCore's 54 sources, the test lines that used `@needs` name the sources of the four earlier needs instead (only
AmdNavi4xDeviceTest, which links `@unit`, keeps `@needs`). Still open: H6c-2 (the device wiring), H6c-3 (`display()`), H7d-4 (R9,
R10), H5c-2 and H6b-2.

The review after pass 6 found the configuration-space steps 5 and 9 of 15.3 (LTR) never done (the engines passed "no LTR" and nothing
wrote Device Control 2 or the LTR capability) and added them (`AmdNavi4xPcieConfig`, checklist C5).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| KernelRegisters companion (584 rows, 9 blocks) + 15.3 PCIE_LC (6) | `AmdNavi4xRegisters.hpp` (generated by `generate_registers.py`) | all | complete |
| 8.5 IMU register RAM (77 entries) | `AmdNavi4xTables.hpp` (generated by `generate_registers.py` from the 8.5 table) | AmdNavi4xImuTest | complete |
| 1 identification, 3 limits, 8.1 names, kicker rule, feature gates | `AmdNavi4xIdentify.hpp/.cpp` | AmdNavi4xIdentifyTest | complete |
| 8.1 headers: RS64 (gfx v2.0), MES v1.0, IMU v1.0, SDMA v3.0, RLC v2.0-2.2 | `AmdNavi4xFirmware.hpp/.cpp` | AmdNavi4xFirmwareTest (truncation, bit flips) | complete |
| 4 register addressing, RSMU; 6.1 GRBM_GFX_CNTL; 6.2 GRBM_GFX_INDEX; 6.3 safe mode; 6.6 SMUIO; 6.8 time-outs | `AmdNavi4xMmio.hpp/.cpp` | AmdNavi4xMmioTest (threads) | complete |
| 4 doorbell layout | `AmdNavi4xDoorbell.hpp` | AmdNavi4xNbifTest, AmdNavi4xGfxTest | complete |
| 7.3 steps 2-5, 7, 11; 7.3.1; 7.3.2 steps 1, 3-5; 7.6; 8.3 start addresses; 15.1 graphics clock gating | `AmdNavi4xGfx.hpp/.cpp` | AmdNavi4xGfxTest | register sequences complete (callers in checklist F) |
| 4 S2A doorbell routing, HDP remap/flush, self-ring; 6.5 HDP power; 7.1 SOS check; 7.2 strap; 14.2 step 2; 15.3 ASPM with the configuration-space steps 5 and 9 (`AmdNavi4xPcieConfig`) | `AmdNavi4xNbif.hpp/.cpp` | AmdNavi4xNbifTest | complete against the model |
| 8.3 IMU and RLC direct load, 8.4 steps 4-5, 8.5 | `AmdNavi4xImu.hpp/.cpp` | AmdNavi4xImuTest | complete against the model |
| 6.4 SQ_IND_INDEX/DATA wave reads; 15.6 user-readable registers (READ_MMR_REG source) | `AmdNavi4xDebug.hpp/.cpp` | AmdNavi4xDebugTest (threads) | complete against the model |
| 9.3 hub enable/disable (GFXHUB 12.0, MMHUB 4.1.0), 9.4 engine 17 flush, 9.5 fault status and client names, 15.1 MMHUB/ATHUB gating, IH VMID-PASID table | `AmdNavi4xVmHub.hpp/.cpp` | AmdNavi4xMemoryTest (threads) | complete against the model |
| 9.1 VRAM location and plan, 9.2 GART and page-table format, VRAM allocator, per-process address spaces | `AmdNavi4xMemory.hpp/.cpp` | AmdNavi4xMemoryTest (allocation failure at every index) | complete against the model |
| 9.2 page tables in video memory written by SDMA (CONSTANT_FILL, WRITE, PTEPDE GEN), 9.4 binding and flushes, 10.6 WRITE packet, fenced SDMA submission | `AmdNavi4xVramTables.hpp/.cpp`, `AmdNavi4xSdmaPackets` (`encode_write`), `AmdNavi4xSdmaRing::submit_fenced` | AmdNavi4xVramTablesTest (threads) | complete against the SDMA and video-memory model |
| 14.1-14.3 IH rings 0 and 1, NBIF steps, dispatch to an `IAmdNavi4xIrqSink`, interrupt line or polling, suspend/resume; 15.1 IH clock gating | `AmdNavi4xInterrupts.hpp/.cpp` | AmdNavi4xInterruptsTest | complete against the model |
| 2, 7.1 inputs, 17 device facts: BAR sizing and mapping, discovery, identification, S3 resume check; the bring-up from `start()`, MSI on x86-64, suspend/resume of the engines; the video BIOS board facts into the bring-up (BIOS scratch base, boot clocks, ECC into the RAS coverage, RAS TA inputs); BACO runtime suspend/resume | `AmdNavi4xDevice.hpp/.cpp` | AmdNavi4xDeviceTest (every start error, allocation failure at every index, the whole bring-up against the card model, a missing file named, suspend/resume, a security OS alive across the sleep, a board with ECC memory and smu_info, runtime suspend/resume with and without audio, a system sleep while in BACO) | complete against the model |
| 13.1, 18 step 15, 9.3 step 2: VCN 5.0.0 / JPEG 5.0.0 bring-up on the VideoCodecs sequences (firmware to the PSP or the VCPU buffer, SMU power messages, rings with doorbells and S2A, ring and IB tests, IH routing, stop/suspend/resume); the identity system aperture; dynamic power gating of VCN and (Navi 48) JPEG with the PSP's SRAM-image loads or the LMA window; hang recovery (VideoCodecs 15.5) | `AmdNavi4xVideo.hpp/.cpp`, `AmdNavi4xPsp` (`AmdVideoPsp`), `AmdNavi4xEngines` (`video_up`, `video_report`, `video_psp`), `AmdNavi4xMemory` (`MemoryPlan::agp_identity`), `AmdNavi4xInterrupts` (VCN handlers) | AmdNavi4xVideoTest, AmdNavi4xPspTest, AmdNavi4xMemoryTest | complete against the model |
| H6b, contract 4.5: the upper video interface: `AmdVideoCodecDevice` on the unified ring of the first running instance (signature, the instance's codec-disable fuses, the firmware's encoder interface version), decode and encode work memory in CPU-visible VRAM, sessions ended before every stop / suspend / reset and reopened after, engine-backed pictures and packets copied into the session object, the interface outliving the instance safely; `video_codec()` of the registered instance | `AmdNavi4xVideoCodec.hpp/.cpp`, `AmdNavi4xVideo` (`IAmdNavi4xVideoClient`, `IAmdNavi4xVideoWork`, `codec_instance`), `AmdNavi4xEngines` (`set_video_client`, `allocate_video_work`), `AmdNavi4xDevice` (`VideoClientFactory`, `video_codec()`), `AmdNavi4xRegistration` | AmdNavi4xVideoCodecTest (H.264 on the engine equal to the CPU's pictures, the fused-off codec and encoding on the CPU, suspend/resume, stop, a VCN reset, no memory, no encode memory, no mapper, a hung self-test, no instance, a failed bring-up, a session outliving the interface, two decoding threads across three suspend/resume cycles), AmdNavi4xVideoTest (`test_engines_client`: the hooks and the work memory through the engines on the whole-card rig), AmdNavi4xDeviceTest (`test_video_codec`, the probe-only instance) | complete against the model |
| 12 / H6c-1: the DCN 4.0.1 display engine (DisplayCore.md 7.2, 8.1, 12.8, 12.9.2, 12.15, 14, 15.1, 15.6): display VBIOS tables, clocks and links; identity, IH sources, DMCUB start on both load paths, 7.2 composed from DisplayCore's steps with steps 5 and 6 on the DIO registers, the SMU 14 watermark table, HPD, outbox, vblank, suspend/resume | `AmdNavi4xDisplayVbios.hpp/.cpp`, `AmdNavi4xDisplayEngine.hpp/.cpp` | AmdNavi4xDisplayEngineTest (`FakeAmdNavi4xDisplay.hpp` on DisplayCore's DMCUB, mailbox and VBIOS fakes; threads) | complete against the model; not yet started by the device (H6c-2) |
| 7.2 order, 7.3 steps 1-11 per load path, 7.4 in place, 7.5, 15.1 gating, 15.5 suspend/resume, 14.3 end-of-pipe routing to the rings' fences; 15.4 BACO runtime PM (`runtime_suspend`/`runtime_resume`: the S3 order then EnterBaco / ArmD3, ExitBaco and the BIOS scratch registers, resume without the S3 check and without loading the PMFW again) | `AmdNavi4xEngines.hpp/.cpp` | AmdNavi4xEnginesTest (the three load paths, unified and separate MES, every missing file named, a bad file, refused configurations, a failure in every block undone, allocation failure at every point, suspend/resume with the GART table lost, reset needed on resume, interrupts serviced while two threads submit, runtime PM unavailable without the scratch base, BAMACO in and out, audio, BACO refused on the way in and out, stop while in BACO) | complete against the model |
| 18.1 registration: three device ids, the AMD display class with a discovery check | `AmdNavi4xRegistration.cpp` | AmdNavi4xDeviceTest (through `DriverHost`) | complete |
| H7c-2, 9.2, 10.2, 11.2: the 3D device's queue (GART memory in the shader window: chunked, dedicated and GPU-only blocks in DMA pieces back to back; one kernel IB per run in the 10.2 frame with a fenced wait; lost on a time-out); the graphics ring shared with the CS scheduler (pipeline sync and context switch decided under the ring's lock) | `AmdNavi4xGdQueue.hpp/.cpp`, `AmdNavi4xJob.cpp`, `AmdNavi4xCp.hpp` (`note_kernel_job`, `submit_fenced`) | AmdNavi4xGdQueueTest (threads), AmdNavi4xJobTest, AmdNavi4xCpTest | complete against the model |
| H7c-3, 11 (Navi1x.md 11.1-11.5 as Navi3x.md / Navi4x.md 11.1 change them): the GFX12 `IGraphicsDevice` (buffers, linear colour images B8G8R8A8 / R8G8B8A8, D32 depth in 64KB_2D, TGSI shader modules through GcnIsa, pipelines as register lists, command buffers turned into one IB per submit: preamble, rings, targets, the clear drawn with the device's shaders, draws and indexed draws, textures with nearest/bilinear and repeat/clamp, push constants, viewport and scissor, the end-of-pass flush; every refusal of the interface's rules) and the NGG and pixel stage encoders | `AmdNavi4xGraphicsDevice.hpp/.cpp`, `AmdNavi4xGdStages.hpp/.cpp` | AmdNavi4xGraphicsDeviceTest (the IB decoded back: registers at each draw, the descriptor table, constants and vertices in the data block, the barrier; the stage encoders against hand-made metadata; allocation failure at every point of initialisation, object creation and submit; a failed run; nothing leaked) | complete against the model |
| H7c-4: `graphics_device()` on the running engines (made at start, resume, runtime resume and after a full reset; destroyed before stop, suspend, runtime suspend and reset) | `AmdNavi4xDevice.hpp/.cpp` (`open_graphics`, `close_graphics`) | AmdNavi4xDeviceTest (a clear pass through the graphics ring of the CP model after start, after resume and after reset_gpu; null while suspended) | complete against the model |
| 7.3.3 clear-state buffer (6 extents, 62 registers) | `AmdNavi4xClearStateTables.hpp` (generated from Structures.md section 5), `AmdNavi4xClearState.hpp/.cpp` | AmdNavi4xClearStateTest | complete against the model |
| 10.3 queue descriptors (v12 gfx, compute, SDMA) | `AmdNavi4xMqdTables.hpp` (generated from Structures.md section 1), `AmdNavi4xMqd.hpp/.cpp` | AmdNavi4xMqdTest (every refusal) | complete |
| 8.3 direct load (PFP, ME, MEC, MES, SDMA: VRAM placement and register sequences), 8.4 backdoor autoload (TOC, buffer size, copies, TOC dword, boot loader, start with and without DPM) | `AmdNavi4xUcode.hpp/.cpp` | AmdNavi4xUcodeTest (every cache poll timing out, buffers given back on every failure, TOC truncation and bit flips) | complete against the model (callers in F15) |
| 7.5 SDMA queue 0, stop, idle, soft reset, trap; 10.1 SDMA ring advance; 10.6 preemption; 10.7 SDMA ring and IB tests | `AmdNavi4xSdma.hpp/.cpp` | AmdNavi4xSdmaTest (a fake engine executing NOP/WRITE/INDIRECT/FENCE, wrap-around, full ring, threads) | complete against the model (called from the bring-up in F15) |
| 7.3.4 KIQ on the MEC and graphics ring 0 without a queue manager; 7.4 MES pipes (disable, start addresses, enable, KIQ pipe HQD, version, unmapped and aggregated doorbells, scheduler stop, the whole bring-up with SET_HW_RSRC(_1), the scheduler queue mapping and the status query); 10.1/10.2 PM4 kernel rings (256-dword padding, shadow and 64-bit doorbell, RELEASE_MEM and KIQ fences); 10.3 ring descriptors; 10.4 MES commands; 10.5 MAP/UNMAP_QUEUES; 10.7 ring and IB tests | `AmdNavi4xCp.hpp/.cpp` | AmdNavi4xCpTest (fake CP and MES engines reading the rings through the unit's GART, every refused configuration, allocation failure at every point, a failed and a silent MES, threads) | complete against the model (called from the bring-up in F15) |
| 15.4 queue and pipe resets (compute, graphics, SDMA queue; graphics and compute pipe), recovery of kernel rings (register form or MES RESET, restore from the saved descriptor, remap, ring test) | `AmdNavi4xReset.hpp/.cpp`, `AmdNavi4xResetStatus.hpp`, SDMA in `AmdNavi4xSdma.hpp/.cpp`, `AmdNavi4xCpRing::restore_after_reset`, `AmdNavi4xMes::reset_kernel_ring` | AmdNavi4xResetTest (every poll timing out, the mutex busy and stuck, every refusal, safe mode refused, MES too old and failing), AmdNavi4xSdmaTest | complete against the model |
| 10.6 / 13.3 SDMA 7.0 packet forms: 8-dword linear copy with CPV and the compression-control dword (DCC moves), constant fill with "compress", PTEPDE GEN, GCR request (the full flush), runs cut at 2^30 bytes; `AmdNavi4xSdmaRing::submit_words` puts them on a ring | `AmdNavi4xSdmaPackets.hpp/.cpp`, `AmdNavi4xSdma.cpp` | AmdNavi4xSdmaTest (every field, every refusal, a fake engine executing them, padding, wrap-around, full ring) | complete against the model |
| 7.2 step 4, 8.1, 8.2: PSP load on MP0 14.0.2/3/5 through FirmwarePspSmu's v14 `AmdFwPsp` / `AmdFwPspLoader`; amd_fw device of the unit; GC 12 microcode IDs in the firmware buffer (8.6.1); 14.0.5 TOC file; the PSP file set (kicker, unified MES, optional TA); the RAS TA (15.8, FirmwarePspSmu 8.9) through `amd_fw::AmdFwRasTa` after the load: GECC policy, init flags, UMC/DF uncorrectable features, unloaded on suspend and stop | `AmdNavi4xPsp.hpp/.cpp` | AmdNavi4xPspTest (a PSP model reading the unit's GART: stages, ring, commands and the image bytes each LOAD_IP_FW points at; every missing image; refused ring; silent bootloader; command warnings; allocation failure at every point; 14.0.5 TOC truncation and bit flips; the RAS TA played by the model: init flags, GECC Get/Set, features, a refused init, a refused DF feature, no RAS image, resume) | complete against the model (called from the bring-up in F15) |
| 13.2 LSDMA 7.0 PIO copy and constant fill (pieces of at most 0x3FFFFFC bytes, PIO_CONTROL 0, idle and FIFO-empty polls, every error bit), 15.1 LSDMA memory power | `AmdNavi4xLsdma.hpp/.cpp` (memory power called by `AmdNavi4xEngines` with the other gating) | AmdNavi4xRasTest (the register sequence, piece splitting, every refusal with nothing written, busy, a piece timing out, each error bit, four threads sharing the engine), AmdNavi4xEnginesTest | complete against the model |
| 15.8 RAS on MP0 14.0.3 bare metal, UMC 8.14 counter init and query through SMN (2 channels per instance, the discovery table's instance count, the strides of 15.8), DF ECC interrupt, ATHUB fatal-error event (enable, check after every IH pass, clear, one reset request) | `AmdNavi4xRas.hpp/.cpp`, `AmdNavi4xEngines` (`ras_up`, `ring_pass_done`), `AmdNavi4xMmio::smn_read32/smn_write32` | AmdNavi4xRasTest (layout refusals, read-then-write-back order, totals, UMC queries and other SMN users on four threads), AmdNavi4xEnginesTest (counters set up in the bring-up, the ECC interrupt queries, the fatal event requests the reset, RAS off by configuration) | complete against the model (the mode-1 reset it requests is B4) |
| 15.7, 15.10, FirmwarePspSmu 7.3, 15.3, 15.8 on MP1 14.0.2/14.0.3: BACO (usable from the BACO cap and FEATURE_BACO, BAMACO with MACO, EnterBaco + 10 ms or ArmD3, ExitBaco + BIOS_SCRATCH_6/7 cleared or 10 ms + ArmD3 ULPS), the VBIOS boot clock as the one level of a DPM-off clock; PMFW check (MP1 FIRMWARE_FLAGS through SMN), driver/tool/metrics tables in video memory (CPU copies synced at the HDP flush and invalidate), the combined power-play table (TABLE_COMBO_PPTABLE) read and checked (size, structure size, caps, shutdown temperature, overdrive and fan-control masks), PPTable_t sent back, swsmu start with the SCPM and display choices, DPM tables of GFX/SOC/U/F/V/D/DCEF clocks (1-16 levels, fine-grained flag), THM 14.0.2 range (0 to the table's software shutdown), metrics through `AmdFwMetricsReader` cached 1 ms, PrepareMp1ForUnload at stop, no message at suspend (15.10), start again at resume, mode-1 reset through the debug mailbox (1 s wait); 7.2 step 5 in the bring-up | `AmdNavi4xSmu.hpp/.cpp` (`AmdNavi4xSmuDevice`, `parse_powerplay`, `AmdNavi4xSmu`), `AmdNavi4xSmuTables.hpp` (generated), `AmdNavi4xEngines` (`smu_up`, `smu()`), `AmdNavi4xDevice::temperature_millicelsius` | AmdNavi4xSmuTest (message order, tables, upload, DPM tables, thermal registers, metrics cache, every failing message, unsupported MP1, no PMFW, truncated and bit-flipped power-play tables, allocation failures, suspend/resume/mode-1, BACO/BAMACO/ArmD3 with every refusal and the platform cap or feature missing, boot clocks of DPM-off clocks, four threads reading sensors), AmdNavi4xEnginesTest (PSP path, backdoor with DPM, no PMFW, refused features, suspend/resume), AmdNavi4xDeviceTest (temperature) | complete against the model (see open gaps) |
| 17 INFO answers: HW_IP_INFO/COUNT blocks and rings, FW_VERSION of every image (8.1 headers, MES version words, PMFW, PSP sOS/TOC/TA), counters and VRAM_LOST, VRAM_GTT/MEMORY with pinned kernel buffers, GDS zeros, READ_MMR_REG, DEV_INFO (topology, counter clock, DPM range or boot clocks, umc_info memory type and width, TRUNCATE_COORD_MODE), UQ_FW_AREAS, VBIOS, SENSOR (15.7 metrics: clocks with the deep-sleep rule, edge temperature, load, socket power, VDDGFX, stable/peak clocks), RAS_ENABLED_FEATURES, VIDEO_CAPS (13.1) | `AmdNavi4xInfo.hpp/.cpp`, `AmdNavi4xSmu::metric/pstate_clocks`, `AmdNavi4xSmuTables.hpp` (metrics and DriverReportedClocks offsets, generated), `AmdNavi4xVram::usage`, `AmdNavi4xGart::pages_in_use`, `PspVersions` | AmdNavi4xInfoTest (tables, the VBIOS facts with gfx_info and umc_info, an identification-only device, the whole bring-up through `amd_info_ioctl`: FW_VERSION, every sensor and the deep-sleep switch, DEV_INFO bytes, the MMR list, suspend refusing hardware queries, the VRAM-lost counter, four threads querying across suspend/resume, answers after stop) | complete against the model (see open gaps) |
| 17 compute-unit bitmap, active count and backend mask from the 7.6 topology | `fill_cu_info`, `AmdNavi4xDevice::device_state(out, topology)` | AmdNavi4xDeviceTest | complete |
| AtomBios 9.2, 9.3, 15.1 board facts for the bring-up: boot clocks (firmware_info, smu_info 4.0), memory ECC (umc_info), SRAM ECC and dynamic boot configuration (firmware capability), GDDR6 | `read_vbios_board_facts` in `AmdNavi4xVbios.hpp/.cpp` | AmdNavi4xVbiosTest (every field, tables absent, every truncation, every single-bit flip) | complete |
| FirmwarePspSmu 8.11, 8.12, AmdgpuCore 6.4: VRAM access by offset (aperture, MM_INDEX), the runtime database (SCPM, boot configuration), the training area (discovery reserved region 8), the training plan, the long / short training in step 1 of the PSP load with the 0x1000-byte cache | `AmdNavi4xTraining.hpp/.cpp`, `AmdNavi4xPsp::train_memory`, `AmdNavi4xEngines` (area reserved), `AmdNavi4xDevice::bring_up` | AmdNavi4xTrainingTest (every access split and refusal, databases missing / bad / truncated and every header bit flip, every area placement, allocation failure), AmdNavi4xPspTest, AmdNavi4xEnginesTest and AmdNavi4xDeviceTest (BIST range written back, cache saved and restored through MM_DATA, failures at every step) | complete against the model |
| 15.2 GFXOFF: holds, the bring-up hold, AllowGfxOff / DisallowGfxOff through the SMU mailbox (FEATURE_GFXOFF), refused messages (a refused Disallow refuses the access, a refused Allow leaves the core on), detach before stop / suspend; the RLC SMU handshake when used | `AmdNavi4xGfxOff.hpp/.cpp`, `AmdNavi4xSmu::set_gfxoff`, `AmdNavi4xEngines` (`gfxoff_up`), `AmdNavi4xTlb`, `AmdNavi4xInfo` | AmdNavi4xJobTest (threads), AmdNavi4xEnginesTest | complete |
| 6.7 / 9.4 TLB flushes through the MES (MISC write-then-wait on the pipe 9.4 names, INV_TLBS by PASID on both hubs from unified MES 0x84, else per VMID holding the PASID), the PASID lookup table | `AmdNavi4xVmHub.hpp/.cpp` (`set_firmware`, `map_pasid`, `flush_pasid`) | AmdNavi4xEnginesTest | complete |
| 10.2 job frame on graphics and compute rings, 10.8 IB alignment, 9.4 ring flush registers; the scheduler ring (VMID grab and flush, VM fences, cleaner shader for a new process, refused jobs retired with EINVAL) | `AmdNavi4xJob.hpp/.cpp` | AmdNavi4xJobTest (every packet word, refusals, the fake command processor) | complete |
| 17 command submission device: amd_core `IAmdCsDevice`, graphics VMIDs 1..7, one scheduler per kernel graphics / compute ring, ring lists per HW IP, suspend drain and resume, stop with ENODEV | `AmdNavi4xSubmit.hpp/.cpp`, `AmdNavi4xEngines::cs_device()` | AmdNavi4xJobTest, AmdNavi4xEnginesTest | complete (the per-process glue: R9) |
| 15.4 job time-outs: the CS schedulers' recovery (queue, then pipe, then the full reset requested), the full reset through the device | `AmdNavi4xRecovery.hpp/.cpp`, `AmdNavi4xEngines` (IAmdNavi4xRingRecoveryHost), `AmdNavi4xCpRing::force_completion`, `AmdNavi4xDevice::reset_gpu` | AmdNavi4xJobTest (threads), AmdNavi4xEnginesTest, AmdNavi4xDeviceTest | complete against the model (the scheduler thread that calls it: R9) |
| 10.3 / 8.1 user-queue descriptors from amd_core's `UserqMqdProperties` (graphics, compute, SDMA), the shadow info (73728 / 484), the firmware gates | `AmdNavi4xUserq.hpp/.cpp` | AmdNavi4xJobTest | complete (the IUserqPlatform glue: R9) |
| test model | `tests/FakeAmdNavi4xGdQueue.hpp`: an `IAmdNavi4xGdQueue` of host memory (blocks filled with a pattern, GPU-only blocks without a CPU view, the IB copied out on run, failing allocations and runs on request) | AmdNavi4xGraphicsDeviceTest | test only |
| test model | `tests/FakeAmdNavi4xCp.hpp`: the GART read through the unit's own table; a command processor executing NOP, SET_UCONFIG_REG, WRITE_DATA, RELEASE_MEM, INDIRECT_BUFFER, MAP/UNMAP_QUEUES, the 10.2 job packets (COND_EXEC on its slot, WAIT_REG_MEM decided in order with the masked reference, PFP_SYNC_ME, CONTEXT_CONTROL, ACQUIRE_MEM, FRAME_CONTROL, RUN_CLEANER_SHADER) and checking the 256-dword granule; the 3D device's packets inside an IB (SET_SH_REG, SET_CONTEXT_REG, SET_UCONFIG_REG_INDEX, NUM_INSTANCES, INDEX_BASE, INDEX_BUFFER_SIZE, EVENT_WRITE counted as state, DRAW_INDEX_AUTO and DRAW_INDEX_2 counted as draws, refused on the ring itself); a MES pipe answering 64-dword frames, RESET, MISC and INV_TLBS included (or failing a chosen opcode with the 10.4 error word) | - | - |
| test model | `tests/FakeAmdNavi4xPsp.hpp`: the MP0 14 PSP on the register model: bootloader (C2PMSG_35/36, sOS sign of life in 81 and 58), KM ring create/destroy (64, 69-71), command frames run on the C2PMSG_67 write (command buffer and fence through the unit's GART, LOAD_TOC sizes the TMR); `tests/FakeAmdNavi4xFirmware.hpp`: made-up RS64, MES, IMU, SDMA, RLC v2.x, SMC, `_sos` v2.0 and 14.0.5 TOC files and a firmware source by name | - | - |
| test model | `tests/FakeAmdNavi4xEngines.hpp`: the whole card for the bring-up (the register answers of every poll, the PSP model, both MES pipes or the KIQ as a PM4 ring, a command processor behind every kernel ring doorbell, an SDMA engine executing NOP/WRITE/INDIRECT/FENCE/TRAP, all through the unit's GART found lazily) and the 8.1 files of a Navi 48 | - | - |
| test model | `tests/FakeAmdNavi4xSmu.hpp`: the MP1 14.0.2 PMFW on the register model: the 14.0.2 message numbers on the resolved mailbox and debug mailbox, FIRMWARE_FLAGS through the SMN pair, table addresses, Smu2Dram of the combined table and metrics into video memory, Dram2Smu of PPTable_t, feature masks, DPM levels, failing and silent messages; a power-play image builder; `FakeNavi4xMachine::attach_smu` | - | model |
| test model | `tests/FakeAmdNavi4xBoard.hpp`: a PCI function (BAR sizing semantics, command register, Resizable BAR capability) with the three BAR windows and a discovery table in VRAM, for the device tests | - | - |
| test model | `tests/FakeAmdNavi4xMmVram.hpp`: all of video memory as the CPU reaches it, the aperture part aliased through MM_INDEX / MM_INDEX_HI / MM_DATA and a sparse store beyond it; the PSP model answers the DRAM long / short train bootloader commands (`on_training` plays the BIST); the board model takes MM_DATA writes | AmdNavi4xTrainingTest, AmdNavi4xEnginesTest | test only |
| test model | `tests/FakeAmdNavi4xGpu.hpp`: the 512 KiB register BAR (a `RegisterModel`) with made-up segment bases, three blocks beyond the window, and the RSMU index/data pair modelled with a logged far store; `tests/FakeAmdNavi4xVram.hpp`: the CPU-visible frame-buffer BAR as bounds-checked memory | - | - |

## Checklist

Bring-up order of section 18, with every other section placed where the bring-up needs it. `[x]` done and tested on the host, `[ ]`
open, `[gap]` recorded below as an open gap.

### A. Tables, identification, register access (1, 3, 4, 5, 6, 18.1)

- [x] A1 Generator `generate_registers.py`: every row of Navi4x.KernelRegisters.md (584, count asserted) with fields, the six PCIE_LC
      registers of 15.3, and the 77-entry IMU register RAM list parsed from the 8.5 table (count, names and patches asserted).
- [x] A2 Chip from the GC version (12.0.0 Navi 44, 12.0.1 Navi 48, nothing else), external revision (+0x40 / +0x50) and the user-space
      ranges, silicon revision from `RCC_STRAP0_RCC_DEV0_EPF0_STRAP0`, product names of section 1 ("AMD Unknown" otherwise).
- [x] A3 Section 3 limits (rings, contexts, VMIDs, EOP size, VA and DMA bits, SC FIFO sizes, compute ring count rule).
- [x] A4 Register addressing 4 x (base + index) from the discovery table (`bases_from_discovery`: required blocks named on failure),
      absent blocks read all ones and drop writes, RSMU index/data beyond the window under one lock.
- [x] A5 6.1 GRBM_GFX_CNTL selection (lock held for the whole selection, restored to 0), 6.2 GRBM_GFX_INDEX (restored to
      0xE0000000), both tested with several threads; `IGrbmSelect` adapter for the AmdgpuCore helpers.
- [x] A6 6.3 RLC safe mode (counted, 1 us polls, 100 ms time-out, leave without wait), 6.6 GPU clock counter and ROM reads, 6.8 poll
      helper timed by the `ITimeSource`.
- [x] A7 6.4 SQ_IND_INDEX / SQ_IND_DATA wave register reads (auto-increment, under a GRBM_GFX_INDEX selection).
- [x] A8 15.6 the user-readable register list (for the register-read query of 17): `AmdNavi4xUserRegisters` implements
      `amd_core::IReadMmrSource` (per-engine / per-array selection, refusals touch nothing).

### B. Device, discovery, reset decision (1, 2, 7.1, 18.1-18.2)

- [x] B1 Instance: map BAR 5, BAR 2, BAR 0 through `IPciBus`; locate and read the discovery binary (`amd_core::locate_discovery`,
      `parse_discovery`); confirm GC 12.0.x; build the segment bases; refuse a function that reads all ones; `start()` failure undoes
      everything and names the cause in `status()`.
- [x] B2 Registration (`register_amd_navi4x`, PCI matches for the three device ids of section 1 plus the AMD display class with a
      discovery check, priority over the generic probe). Named ids at priority 1; the class pattern at priority -1 and refused unless
      AmdgpuCore does not know the id and the discovery table says GC 12.0.x.
- [x] B3 7.1 decision inputs: `MPASP_SMN_C2PMSG_81` alive check and the S3 double read 100 ms apart.
- [x] B4 Video BIOS read (AtomBios) and the MODE1 reset through the SMU when B3 says so (FirmwarePspSmu). `AmdNavi4xVbios` (wave 1
      AtomBios unit, now a `needs:`): the amdgpu discrete source order of AtomBios.md 7.1.1 over the VRAM copy (first 256 KiB of BAR 0
      when RCC_CONFIG_MEMSIZE is valid), the PCI expansion ROM (probe, decoder on while read, register restored) and the SMUIO 14.0.2 ROM
      port of 7.1.2 (NBIO segment 5 `REGS_ROM_OFFSET_CTRL` through the RSMU pair: `AmdNavi4xWordSpace`); every candidate through 7.2 and
      the image parser; atomfirmware required; BIOS_SCRATCH base from firmware_info (7.5). `AmdNavi4xMode1` is amd_core::mode1_reset's
      platform: BIOS_SCRATCH_3 engine-hung flag, PCI configuration saved and restored (`AmdCorePciFunction`), bus mastering off, SMU
      debug message 2 and 1000 ms (FirmwarePspSmu 15.9), PSP bootloader wait (6.2 step 3), memory size polled. Then ASIC_Init v2.1
      (memflag 0). `AmdNavi4xDevice::start()` reads the VBIOS whenever a firmware source exists (no image: `kNoVbios`), resets when 7.1
      says so (`kReset` naming the step; a security OS still alive after the reset is refused), and `resume()` does the reset and a fresh
      bring-up when the engines' S3 check returns `kResetNeeded`. Tests: AmdNavi4xVbiosTest (sources, truncation and bit flips, post,
      every mode-1 failure), AmdNavi4xDeviceTest (reset at start and its failures, reset failure on resume).

### C. Common setup (4, 7.2 step 1, 15.3, 18.3)

- [x] C1 `RCC_DEV0_EPF2_STRAP2.STRAP_NO_SOFT_RESET_DEV0_F2` cleared (beyond the window in the model: RSMU path tested).
- [x] C2 HDP remap hole (0x80000 - 0x1000 with 4 KiB pages on a PF, none otherwise), remap registers, CPU-side HDP flush.
- [x] C3 Doorbell aperture enable (`set_doorbell_aperture`): the AmdgpuCore NBIF 6.3.1 layout has no such register, so the unit uses
      `RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN` 2:0x00C0 bit 0 from the NBIO 6.3.2 table of Navi4x.Gc121Registers.md (see open gaps). Called
      from the bring-up (F15).
- [x] C4 Self-ring aperture (base low/high, EN 1, MODE 1, SIZE 0; disable writes 0).
- [x] C5 15.3 PCIe ASPM, all 12 steps with skip-if-unchanged. The configuration-space steps go through `IAmdNavi4xPcieConfig`
      (`AmdNavi4xPcieConfig` on the device's PCI function, `EngineInputs::pcie`): step 5 clears DEVCTL2 "LTR mechanism enable" and
      writes 0x10011001 into the LTR extended capability's latency dword; step 9 runs only when the device and every bridge up to the
      root port report DEVCAP2 "LTR mechanism supported", and ends by setting the LTR enable again. Test: AmdNavi4xNbifTest
      (`test_aspm` order of steps 4, 5, 6, 9; `test_pcie_config` on a PCI tree with a switch: a switch without LTR, no root port, a
      version 1 capability, an extended list that loops, every bit flipped in its first header, a function that is gone).
- [x] C6 Section 4 S2A doorbell routing: entries 0 and 3 whole-register, 1, 2, 4, 5 read-modify-written with range checks, disable.
- [x] C7 Video memory size from `RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE`.

### D. Memory (9, 18.4)

- [x] D1 9.1 address spaces (VRAM location from `MMMC_VM_FB_LOCATION_BASE` / `_OFFSET` and `RCC_CONFIG_MEMSIZE`, GART 512 MiB placed
      low, AGP closed through `amd_core::place_mc_windows`), GART table at the top of CPU-visible VRAM, VRAM range allocator (the
      reservation and the table kept out), scratch and dummy pages.
- [x] D2 9.2 PTE format for GC 12 (`amd_core` `kernel_pte_flags` / `user_pte_flags` / `va_fold` / `reserved_va`), `AmdNavi4xPageFormat`
      for `driver::PageTableBuilder` (4 levels of 9 bits, IS_PTE on leaves), GART map (whole list validated before anything is written)
      and unmap with the VMID 0 flush once live, per-process address spaces bound to a VMID, DCC alignment rule.
- [x] D3 9.3 hub enable steps 1-9 and disable for GFXHUB 12.0 and MMHUB 4.1.0, ATHUB and MMHUB clock gating (written locally: see
      gaps), CP_DEBUG.CPG_UTCL1_ERROR_HALT_DISABLE.
- [x] D4 9.4 TLB flush on engine 17: HDP flush first, GFXHUB skipped while the graphics core is off, MMHUB semaphore (not on a VF),
      MMHUB always legacy, acknowledge poll, release, CID2 bit 25 with read-back; time-outs, all-ones device and bad VMIDs reported.
- [x] D6 9.2 page tables in video memory written by SDMA (`AmdNavi4xVramAddressSpace`, `AmdNavi4xSdmaTableWriter`): 4 KiB tables from
      the VRAM allocator, cleared by CONSTANT_FILL before anything points at them, directory entries = physical address | VALID (no SYSTEM)
      by WRITE, leaf runs by PTEPDE GEN, unmaps by CONSTANT_FILL of the mapped runs; batches cut to what the ring takes and sent with
      `AmdNavi4xSdmaRing::submit_fenced` (a fence in its own write-back slot, waits for room and for the fence); 9.4 bind (physical | 1)
      and the VMID flush after each change; an update the engine did not complete returns `kEngine`, drops that call's entries from the
      CPU copy and marks the space stale, so the next change rewrites every table first; `rewrite()` after video memory is lost; running out
      of video or system memory leaves nothing of the map behind. Test: AmdNavi4xVramTablesTest (hub-style walk through video memory,
      boundaries, upper half, refusals, flushes, a stopping engine, lost memory, small rings, out of memory, two threads on one ring).
- [x] D5 9.5 fault status decode (double read on GFXHUB, clear bit), client names of the three tables, the fault interrupts (E3).

### E. Interrupts (14, 18.5)

- [x] E1 14.2 step 2: `BIF_BX0_INTERRUPT_CNTL2` dummy page, `INTERRUPT_CNTL` bits cleared (alignment and width checked).
- [x] E2 14.2 steps 1, 3-12: IH ring 0 and ring 1 programming on OSSSYS 7.0 (through `amd_core` IH with the OSSSYS 7 layout), retry
      CAM, storm control, ring-1 filter, self-interrupt threshold; IH clock gating. Rings in system memory with bus addresses (256 KiB
      each, pointer copies after the ring), S2A entry 1 through `s2a_program_ih`, bus mastering through `IIhBusMaster`; failure at
      any step frees the rings.
- [x] E3 14.3 dispatch by client and source id (CP end of pipe ring-id decode, SDMA trap, faults, ring 1), polling without an IRQ.

### F. PSP, SMU, GFX bring-up (7.3, 8, 18.6, 18.8)

- [x] F1 8.2 PSP boot on MP0 14.0.x and the firmware loads (`AmdNavi4xPsp` on FirmwarePspSmu's v14 `AmdFwPsp` / `AmdFwPspLoader`):
      `AmdNavi4xFwDevice` (amd_fw::IAmdFwDevice: register BAR, MP0/MP1/SMUIO/GC/NBIO bases and THM/PWR from discovery, SMN through
      BIF_BX0_PCIE_INDEX/DATA under a lock, CPU cache clean + the 6.5 HDP flush, GTT buffers zeroed and mapped at the asked alignment, 32
      slots, everything given back); the plan of the firmware buffer (SDMA_RS64, RS64 PFP/ME/MEC with P0/P1 and MEC P0..P3 stacks, CP_MES(1)
      and data, IMU_I/D, RLC_G and the v2.1 restore lists / v2.2 IRAM/DRAM present, SMC, extra images of other blocks); the 14.0.5 TOC
      file instead of `_sos`; `PspFileSet` (8.1 names, kicker, unified MES, optional TA); start (parse, plan, fill, flush, init, load),
      suspend, resume (TMR kept), stop. Wired into `start()` by F15. The RAS TA (MP0 14.0.3 with RAS active): GECC boot configuration
      by `amd_fw::gecc_action` when the VBIOS has dynamic boot configuration, init flags of a discrete GPU (active UMC mask from the
      discovery table, the memory type), the UMC and (DF covered) DF MULTI_UNCORRECTABLE features; unloaded before suspend and stop; a
      failure leaves RAS without the TA (`PspBootReport::ras`).
- [x] F2 SMU start (FirmwarePspSmu), 15.7 table set-up: `AmdNavi4xSmu` (see the parts table), 7.2 step 5 of every load path that wants
      power management, `temperature_millicelsius()` from the metrics table; a DPM-off clock gets its VBIOS boot value as one level
      (FirmwarePspSmu 15.3, `SmuConfig::boot_mhz` from the board facts).
- [x] F3 7.3 step 2 autoload wait (CP_STAT 0, BOOTLOAD_COMPLETE 1, both polls time out).
- [x] F4 7.3 step 3 golden registers (revision 0 rules, skipped under emulation and on a VF).
- [x] F5 7.6 GB_ADDR_CONFIG decode, shader-array, render-backend and WGP harvesting into the CU bitmap.
- [x] F6 8.3 RS64 start addresses for PFP, ME (2 pipes) and MEC (2 or 4 pipes) with the reset pulse.
- [x] F7 7.3 step 7 SH_MEM_CONFIG / SH_MEM_BASES for every VMID, compute VMIDs with the trap enable.
- [x] F8 7.3 step 7 `GRBM_CNTL.READ_TIMEOUT` = 0xFF (not on a VF) and `DB_RING_CONTROL.COUNTER_CONTROL` = 1 with one graphics pipe
      (`program_gfx_constants`, called before SH_MEM in the bring-up; the kernel uses one graphics pipe, `kGcLimits.gfx_pipes_used`).
      Offsets from the reference header (see open gaps). Test: AmdNavi4xGfxTest `test_gfx_constants`.
- [x] F9 7.3.1 RLC: stop/prepare, clear-state buffer address and size, SRM enable, start (SMU handshake), soft reset.
- [x] F10 7.3.3 clear-state buffer contents from Navi4x.Structures.md section 5 (generator), allocated in VRAM, flushed through HDP,
      programmed into RLC_CSIB.
- [x] F11 7.3.2 GUI idle interrupts, CP doorbell ranges (0x458/0x7F8/0x0/0x450), PFP/ME un-halt with the CP_STAT poll, MEC
      halt/un-halt, CP_MAX_CONTEXT / CP_DEVICE_ID; 7.3 step 11 fault and end-of-pipe interrupts; GPA override.
- [x] F12 8.5 IMU register RAM with the video memory patches, terminator and RAM_VALID; 8.3 IMU load, set-up, start; RLC direct load
      (GPM, LX6 IRAM/DRAM for v2.2); 8.4 step 4 boot-loader location; 8.4 step 5 start without DPM.
- [x] F13 8.3 direct load of PFP, ME, MEC, MES, SDMA (`AmdNavi4xDirectLoad`: code and per-pipe data in 64 KiB aligned CPU-visible VRAM,
      HDP flush, instruction/data cache bases, invalidate and prime polls of 50 ms, start addresses; MES halted first, bounds, one icache
      prime after the last pipe; SDMA GPA off, prime, ICACHE_PRIMED and UCODE_INIT_DONE). Each step gives its buffers back on failure.
- [x] F14 8.4 backdoor autoload (`AmdNavi4xAutoload`): TOC file (header v1.x, `amd_fw::parse_autoload_toc` for GC 12, RLC_G_UCODE and
      RLC_TOC required), the buffer size rule, every piece in the 8.4 copy order truncated or zero-padded to its entry (the `amd_fw`
      copy refuses longer images, so the unit writes the entries itself), the TOC format dword (165 << 24 | 1), step 4 boot-loader
      location, step 5 with DPM (IMU load, set-up, start, GPA off) and without (GPM threads, RLC_ENABLE_F32).
- [x] F15 The bring-up as one call per load path (`AmdNavi4xEngines::start`) and its reverse (`stop`), with every failure undone (the
      step and the image or ring named in an `EngineReport`), wired into `AmdNavi4xDevice::start()`: 7.2 step 1 (ASPM, the strap, the
      HDP remap, the doorbell aperture), GART and both hubs, the IH with bus mastering, the PSP load (PSP path), 7.3 step 1 (backdoor:
      IMU register RAM, autoload buffer, boot loader, RLC start without DPM; direct: IMU load/set-up/start, GPA off), step 2 autoload wait
      (not on the direct path), golden registers, topology, RS64 start addresses (not direct), GFXHUB powered and flushed, SH_MEM for
      VMIDs 8-15, S2A routing, the RLC (direct: stop, prepare, GPM load, clear state, start; otherwise clear state and SRM), the CP (GUI
      idle off, the direct loads, doorbell ranges, PFP/ME and MEC un-halt, constants), MES (direct load, the unified image when present,
      else MES and MES1), the kernel graphics ring and up to four compute rings (ring i on MEC pipe i % 2, queue i / 2) built, mapped
      through MES and given their ring and IB tests, the fault and end-of-pipe interrupts, both SDMA engines (direct load, un-halt, ring
      and IB tests), 15.1 clock gating (graphics in safe mode, MMHUB, ATHUB, IH, HDP memory power), the self-ring aperture last. The IH
      dispatch completes the fences of the ring an end-of-pipe interrupt names. Direct and backdoor loads with DPM start the SMU when
      the PSP already started the PMFW (`kSmu` / `SmuStep::kNotRunning` otherwise: only the PSP loads the SMU firmware on MP1 14).
- [x] F16 7.3.4 kernel queues without MES: `kiq_program_hqd` (step 1 RLC_CP_SCHEDULERS, steps 2.1-2.8 under the queue's selection with
      the dequeue poll of an active queue, the MEC doorbell range and CP_PQ_STATUS.DOORBELL_ENABLE; see open gaps), `gfx_ring0_program`
      (steps 1-9: CP_RB0_CNTL twice 1 ms apart, pointers, base, active, doorbell control and range, constants, PFP/ME un-halt). Step 3
      (keep a copy, restore after a reset) and step 4 (MAP_QUEUES on this KIQ) are the KIQ ring's descriptor and `AmdCoreKiq` on it.
- [x] F17 FirmwarePspSmu 8.11 / 8.12 GDDR6 memory training (`AmdNavi4xTraining`, `AmdNavi4xPsp::train_memory`): CPU access to video
      memory (`AmdNavi4xVramAccess`: the mapped frame-buffer aperture, else MM_INDEX / MM_INDEX_HI / MM_DATA through
      `amd_core::AmdCoreMmio`; 4-byte offsets and sizes inside video memory, nothing written on a refusal); the 64 KiB runtime database
      read at video memory size - 1 MiB and decided by `amd_fw::runtime_db_decide` (SCPM to `EngineConfig::scpm`, the boot
      configuration); the training data area as discovery reserved region 8 (1 MiB aligned, holds the data at 0x8000..0x9000, inside
      video memory), reserved in the VRAM allocator while the engines run; the plan (GDDR6 and the database's decision, with an area)
      in `AmdNavi4xDevice::memory_training()`; step 1 of the PSP load runs `amd_fw::AmdFwMemoryTraining` with the 8.11 rules: LONG at a
      cold start (the lowest 32 MiB saved into GTT and written back, also on failure; the 0x1000 bytes of training data saved into the
      driver's cache), SHORT at resume (the cache written to the area first); a failed training distrusts the cache. PSP path only.

### G. MES and queues (7.4, 10, 18.9-18.10, 18.13)

- [x] G1 7.4 MES pipes (`AmdNavi4xMes::start`): RLC_CP_SCHEDULERS 0xE8, start addresses >> 2 with MES disabled, enable with the
      per-pipe reset bits (50 / 500 us), the optional event-log scratch, the KIQ pipe's queue registers, `CP_MES_GP3_LO` of both pipes,
      SET_HW_RSRC and SET_HW_RSRC_1 on the KIQ pipe (unified), CP_UNMAPPED_DOORBELL, the scheduler queue mapped by ADD_QUEUE on the KIQ
      pipe (unified) or MAP_QUEUES on the KIQ ring (not unified), SET_HW_RSRC with the VMID, HQD and doorbell masks and SET_HW_RSRC_1 from
      version 0x4B, the aggregated doorbells and CP_HQD_GFX_CONTROL, QUERY_SCHEDULER_STATUS; any failure stops MES and gives everything
      back with the step named. Rings of 8192 dwords (1024 through the generic size rule with 8 submissions), 2048-byte EOP buffers and
      descriptors in the page after each ring, three 4 KiB pages per pipe. Stop: the scheduler queue by registers (not unified), then
      MES disabled.
- [x] G2 10.3 queue descriptors (v12 gfx, compute, SDMA MQD) with the initial values; layouts generated from Structures.md section 1.
- [x] G3 10.4 MES submission through `amd_core::AmdCoreMes` on the unit's rings (completion slot, the trailing QUERY fence, the error
      word, the 2.1 s time-out, all tested against the fake MES); which pipe gets what (10.4); kernel rings mapped and unmapped
      (`map_kernel_ring` / `unmap_kernel_ring`: ADD_QUEUE / REMOVE_QUEUE with map_legacy_kq / unmap_legacy_queue on the scheduler pipe,
      or MAP_QUEUES / UNMAP_QUEUES on the KIQ pipe without unified firmware); 10.5 KIQ packets through `amd_core::AmdCoreKiq`
      (`kiq_packets()`: SET_RESOURCES, MAP/UNMAP_QUEUES, QUERY_STATUS, INVALIDATE_TLBS).
- [x] G4 10.2 PM4 framing on `AmdNavi4xCpRing` (amd_core's GFX12 writer, NOP padding to 256 dwords written before the memory is cleaned,
      the shadow then the 64-bit doorbell in dwords, rings of 512 to 2^20 dwords), fences (RELEASE_MEM with or without the end-of-pipe
      interrupt; the KIQ's WRITE_DATA fence with 0x20000000 to CPC_INT_STATUS; a refused packet still publishes its fence so no wait
      stalls), waits on amd_core's fence sequence, 10.7 ring test (SET_UCONFIG_REG, the KIQ's WRITE_DATA) and IB test (256-dword IB,
      WRITE_DATA to memory, fence). Routing the end-of-pipe interrupt (E3's ring-id decode) to a ring's `fences()->process()` is part of
      the bring-up wiring (F15, done).

### H. SDMA, power, recovery, suspend (7.5, 13, 15, 18.11-18.16)

- [x] H1 7.5 SDMA queue 0 on both engines (engine 1 at +0x600, the hypervisor range at +0x20; steps 3.1-3.10, the NBIF SDMA range
      from engine 0), UTCL1 policy, watchdog, trap enable, stop, idle test, soft reset; `AmdNavi4xSdmaRing`: the kernel ring and a
      write-back page in one DMA buffer mapped through the GART, packets through `amd_core::AmdCoreSdmaWriter` (SDMA 6 layout, which
      SDMA 7.0 uses), 16-dword padding, the shadow then the 64-bit doorbell with the pointer in bytes, ring and IB tests (10.7),
      preemption (10.6). Started by the bring-up in F15.
- [x] H1b 10.6/13.3 SDMA 7.0 packet forms (`AmdNavi4xSdmaPackets`): linear copy (8 dwords, CPV, compression control, DCC move value),
      constant fill (compress, dword size), PTEPDE GEN, GCR request with the kernel's full flush, runs cut at 2^30 bytes;
      `AmdNavi4xSdmaRing::submit_words`. amd_core's `copy`/`fill` (SDMA 6 form) must not be used on this ring.
- [x] H2 15.1 graphics clock gating enable and disable inside RLC safe mode (overrides, CGCG/CGLS and 3D controls, WPTR poll, idle
      interrupts, SDMA CGCG interrupts); nothing written when safe mode is refused.
- [x] H2b 15.1 the other blocks: ATHUB and MMHUB MGCG/LS (`set_athub_clock_gating` / `set_mmhub_clock_gating`), IH clock gating
      (`set_ih_clock_gating`), LSDMA memory power (`AmdNavi4xLsdma::set_memory_power`, LSDMA 7.0 only, skipped when unchanged), all
      switched with the graphics gating in the bring-up and off again on stop/suspend. The NBIF hooks do nothing on NBIF 6.3.1 (15.1).
- [x] H2c 15.2 GFXOFF (18 step 12): AllowGfxOff through the SMU once everything works (`AmdNavi4xGfxOff::release_bring_up`),
      DisallowGfxOff around every direct graphics register access after the bring-up (`GfxOffHold`: the direct GFXHUB flush, the
      INFO register reads) and before stop / suspend; the RLC starts with the SMU handshake when GFXOFF is used (PMFW feature on).
- [x] H3 6.5 HDP memory power sequence (override, clear, shut-down mode, control enables).
- [x] H4a 15.4 queue and pipe resets: `reset_compute_queue` (DEQUEUE_REQUEST 2, SPI_COMPUTE_QUEUE_RESET, CP_HQD_ACTIVE poll under the
      selection), `reset_gfx_queue` (CP_GFX_INDEX_MUTEX REQUEST 1 / CLIENTID 4 until it reads back, VMID from CP_GFX_HQD_VMID for a user
      queue, GRBM_GFX_INDEX SE broadcast only, CP_VMID_RESET, mutex released until the read-back differs, CP_GFX_HQD_ACTIVE poll),
      `reset_sdma_queue` (QUEUE_RESET_REQ bit polled), `reset_gfx_pipe` (PFP/ME pipe resets set then cleared, the CP_VMID_RESET pending
      bit and CP_GFX_HQD_ACTIVE polled), `reset_compute_pipe` (MEC pipe reset, every queue's HQD_ACTIVE and DEQUEUE_REQUEST cleared, the
      instruction pointer checked against the start); all inside RLC safe mode with 1 us polls to the time-out. Recovery of kernel rings:
      MES RESET (reset_queue_only / reset_legacy_gfx) when the firmware passes the 0x8D gate, else the register form; then the fences
      forced complete, the ring cleared, the descriptor restored from its saved copy, the ring mapped again and its ring test; pipes unmap
      the other rings of the pipe first and restore and map all of them; an SDMA ring is reprogrammed from its saved pointers.
- [x] H4b 15.5 suspend (`AmdNavi4xEngines::suspend`: SDMA, kernel rings removed from MES, MES, CP and RLC as on stop, PSP suspend, IH
      off, the GART table copied to system memory, hubs off, the common blocks down) and resume (the 7.1 S3 check first: a security OS
      that kept running ends in `kResetNeeded` and everything is given back; memory size checked, common blocks, the GART table written
      back, hubs, IH, PSP resume, the graphics core again with the clear-state and loader buffers placed anew, the kernel rings restored
      from their saved descriptors, mapped again and tested, SDMA, gating, self-ring). `AmdNavi4xDevice::suspend/resume` call it.
- [x] H5a 13.2 LSDMA copy and fill (`AmdNavi4xLsdma`, reachable as `AmdNavi4xEngines::lsdma()`).
- [x] H5b 15.8 UMC 8.14 error reporting and the ATHUB fatal-error event (`AmdNavi4xRas`): set up by the bring-up when MP0 is 14.0.3
      (`EngineConfig::ras`), the ATHUB event only with `EngineConfig::ras_df`; counts in `EngineEvents`. The device turns both on only
      when umc_info says the memory is ECC capable (15.8: coverage from the video BIOS flags; see open gaps for the block mapping).
- [x] H4c 15.4 runtime power management with BACO (`AmdNavi4xDevice::runtime_suspend(audio)` / `runtime_resume()`,
      `AmdNavi4xEngines::runtime_suspend/runtime_resume`, `AmdNavi4xSmu::enter_baco/exit_baco`): usable when the power-play table has the
      BACO cap and FEATURE_BACO is enabled and the VBIOS gave the BIOS scratch base; the S3 order, then EnterBaco with BAMACO (2) when the
      table has MACO or BACO (0), 10 ms; with audio ArmD3 with the sequence instead; out: ExitBaco, BIOS_SCRATCH_6 and _7 cleared (or
      10 ms and ArmD3 ULPS), then the resume bring-up without the S3 check and with `PspLoadOptions::runtime_pm_baco` (the PMFW is not
      loaded again); a system resume while in BACO goes the same way; stop() leaves BACO first. The caller is integration request R6.
- [x] H5c-1 15.9 detection: `virtualization_caps` (`RCC_IOV_FUNC_IDENTIFIER`, NBIO 2:0xC5) into `DeviceFacts::virtualization`; a VF is
      identified only (status `identified (SR-IOV virtual function: engines not started)`), never reset at start (the host owns the PSP
      and SMU), skips the S3 check on resume; DEV_INFO `sriov_vf` / `passthrough` from the word. Test: AmdNavi4xDeviceTest
      (`test_virtual_function`: VF with firmware and a live security OS, IOV-enabled PF, all-ones register).
- [ ] H5c-2 15.9 VF bring-up: mailbox exclusive access and init data (amd_core `AmdCoreVfMailbox`), the RLCG register path for the
      host's feature word, the VF PSP ring (C2PMSG_101..103), and the per-block differences of SoC, memory, IH, SDMA, MES, GFX, SMU. Many
      blocks already take a `virtual_function` input (golden registers, HDP remap, MMHUB semaphore, RAS, KIQ HQD step 2.1, firmware set,
      queue-reset gate); nothing drives them with true yet.
- [x] H6a VCN 5.0.0 / JPEG 5.0.0 bring-up (13.1, 18 step 15; VideoCodecs.md 4.2, 4.3, 7.8, 7.9, 9.2, 18 items 2-8): `AmdNavi4xVideo`
      on `amd_video::AmdVideoVcn4` (start without DPG), `AmdVideoJpeg` (static start) and `AmdVideoRing` (unified VCN 4+ ring, JPEG
      ring) with doorbells D + 2 + 8i and D + 1 (D = 0x188 << 1) through `AmdVideoDoorbellPort`, S2A entries 4 and 5, SMU
      PowerUpVcn/PowerUpJpeg before and PowerDown after, the VCPU buffer (vcn_layout Vcn50, fw_shared VCN 5) in GTT, firmware
      `amdgpu/vcn_5_0_0.bin` (optional) as the PSP's VCN image (window 0 at the address the PSP answered) or copied into the buffer,
      ring tests and IB tests (H.264 create/destroy messages in the unified IB with its signature; JPEG_PITCH 0xDEADBEEF), the IH
      handlers of clients VCN/VCN1 (sources 114, 119, 153, 160-162) through `amd_video::route_interrupt`, harvesting from the discovery
      harvest table and VCN_INFO codec fuses, stop/suspend/resume in the engines' order. A video failure leaves video off
      (`AmdNavi4xEngines::video_report()`) and does not fail the GPU. The identity AGP window of 9.3 step 2 (`MemoryPlan::agp_identity`).
      Tests: AmdNavi4xVideoTest (the block on its register model, PSP and direct paths, every failure step with everything given back,
      two instances, harvesting, suspend/resume, interrupts on four threads while jobs run, and through `AmdNavi4xEngines` on the
      whole-card rig), AmdNavi4xMemoryTest (the window and the GART above it).
- [x] H6a-2 13.1 dynamic power gating (VideoCodecs.md 7.7, Sequences 4.2 and 6.5): `AmdVideoVcn4::start_dpg` for every VCN instance
      (`VideoInputs::vcn_dpg`, on by default; false keeps the 7.8 start), JPEG's DPG start on Navi 48 (GC 12.0.1, `VideoInputs::jpeg_dpg`)
      and its static start on Navi 44. With the PSP running (`IAmdNavi4xVideoHost::video_psp`, the PSP load path) each DPG start records
      its writes into a 4 KiB GTT SRAM image and the PSP replays it (`AmdNavi4xPsp::load_dpg_sram` / `load_jpeg_dpg_sram`: LOAD_IP_FW with
      GFX_FW_TYPE VCN0_RAM 0x31, VCN1_RAM 0x32, JPEG_RAM 0x80; refused while the PSP is down or for an instance without a type); without a
      PSP (direct and backdoor paths) through the LMA window. The stop runs the DPG stop (unpause, gated, the ring drained, PG mode off);
      a refused image gives `kVcnStart` / `kJpegStart` with `LoadFailed` and everything given back. Accessors `vcn_dpg`,
      `vcn_dpg_sram_bytes`, `jpeg_dpg`, `jpeg_dpg_sram_bytes`. Tests: AmdNavi4xVideoTest (LMA and PSP paths with the images replayed into
      the register model, Navi 44 / 48 JPEG, two instances, refusals, out of memory at each buffer, suspend/resume loading the images
      again, the whole card through `AmdNavi4xEngines` on the PSP and direct paths), AmdNavi4xPspTest (`test_video_loads`).
- [x] H6a-3 VideoCodecs 15.5 hang recovery: `AmdNavi4xVideo::check_hangs(now)` finds a unified or JPEG ring whose oldest job passed
      `AmdVideoRing::kJobTimeoutUs`; `reset_vcn(i)` stops the instance, powers its tile down and up through the SMU, initialises
      fw_shared again, runs the same start (DPG with the image loaded again), the ring test, then fails the hung job and emits the later
      ones again (`AmdVideoRing::recover`); `reset_jpeg` does the same with the JPEG block. A restart that fails stops video and names the
      step. Tests: AmdNavi4xVideoTest `test_recovery` (stalled unified and JPEG rings, the PSP path, a refused image and a refused power-up).
- [x] H6b `video_codec()` (contract 4.5, `AmdNavi4xVideoCodec`): `amd_video::AmdVideoCodecDevice` on the unified ring of
      `AmdNavi4xVideo::codec_instance()` (VCN 5.0.0, signature, `codec_disable` of the instance, the encoder interface version of the
      firmware's version word), decode and encode work memory from `AmdNavi4xEngines::allocate_video_work` (CPU-visible VRAM above the
      pre-OS reservation and below the GART table, 64 KiB aligned; refused without a mapper or room). `AmdNavi4xVideo` calls the client
      after start/resume/a recovered `reset_vcn` of that instance and before stop/suspend/that reset (suspend covers BACO). Sessions are
      session objects in a `Hive` behind a shared core: video_down() first sends new real sessions to the CPU, then ends every
      engine-backed one under its own lock (the counters kept), then `shutdown()` and the memory back; the session object reopens at its
      next submit (CPU while down, the engine after the next up). Engine-backed pictures and packets are copied into the session object,
      so a down between receive() and the caller's read never leaves them dangling. `AmdNavi4xDevice` makes it through a
      `VideoClientFactory` given by the registration (only `AmdNavi4xRegistration.cpp` links the codecs). Tests: AmdNavi4xVideoCodecTest,
      AmdNavi4xVideoTest `test_engines_client`, AmdNavi4xDeviceTest `test_video_codec`.
- [ ] H6b-2 INFO answers for the VCN/JPEG rings (`valid`, ring counts in HW_IP_INFO): only once user space can submit to them (the
      command-submission and user-queue ioctls of section 17, part of the user-queue work).
- [ ] H6c Display (DisplayCore, DCN 4.0.1) and the DMCUB image (PSP extra image, `display()`), in parts:
  - [x] H6c-1 the display engine (Navi4x.md 12, 18 step 7; DisplayCore.md 7.2, 8.1, 12.8, 12.9.2, 12.15, 14, 15.1, 15.6):
        `AmdNavi4xDisplayVbios` (enabledisppowergating for the four pipes, dig1transmittercontrol on PHYs A..D with DIG n = PHY n,
        setpixelclock, setdceclock DISPCLK from GCK_DFS, ATOM_S6_ACC_MODE; the crystal and the DENTIST VCO of 12.16 with the 27 MHz /
        3.6 GHz defaults; the links of displayobjectinfo: UNIPHY / UNIPHY1 objects only, one path per PHY, the HPD pin through
        gpio_pin_lut on DC_GPIO_HPD_A, segment 2 + 0x28F5, pins 1..4) and `AmdNavi4xDisplayEngine`: `display_identity` from the
        discovery DCE entry (IP 4.1.0 = DCN 4.0.1, the table's bases in place of DisplayCore's defaults, resources 4 OTGs / 4 HPDs / 4
        DIGs), `display_irq_sources` (VUPDATE_NO_LOCK 0x57 + n, HPD / HPD RX 0x09, DMCUB outbox 0x68), the DMCUB file parsed and laid
        out, the VBIOS in window 3, DisplayCore's reset, the backdoor load of inst_const when the PSP did not load it (refused unless the
        buffer is in video memory: CW0 / CW1 are frame-buffer offsets), windows, mailboxes, release with SCRATCH15 = PSP version &
        0x001100FF and the boot-status wait; then 7.2 in order: DENTIST DISPCLK / DPPCLK, the DCCG init, the VGA release unless
        accelerated, the golden init unless the DMCUB did its optimised init, the DCHUB reference, step 5 on the DCN 4.0.1 DIO registers
        (DIG_BE_EN_CNTL.DIG_BE_ENABLE, DIG_BE_CLK_CNTL.DIG_BE_MODE, DP_DPHY_CNTL.DPHY_FEC_ACTIVE_STATUS noted per DIG, then the VBIOS
        INIT of each link), step 6 (each front end of DIG_BE_CNTL.DIG_FE_SOURCE_SELECT feeding a DIG left on in DP mode blanked:
        DIS_DEFER 2, ENABLE 0, DP_VID_STREAM_STATUS polled 10 us x 10020, only then DP_STEER_FIFO_RESET), power gating, the pipe reset
        unless seamless, the DIO memories, clock gating and the arbiter, step 14 (WatermarksExternal_t of SMU 14: row 0 WmSetting 0
        CLOCK_RANGE, row 2 WmSetting 2 DUMMY_PSTATE; SetDalDramAddrHigh / Low and TransferTableDram2Smu(TABLE_WATERMARKS = 2) on the
        display mailbox, an optional HDP flush before), step 15 (the outbox 1 interrupt); the HPD pins enabled with their connector's
        debounce and armed (HPD RX on DP links only). Interrupts under one mutex with set_vblank() and the quiescing: HPD acknowledged
        with the sense, HPD RX and VUPDATE acknowledged, the outbox acknowledged and its notifications drained in batches of 8 (DP HPD
        notifications counted apart). stop / suspend turn off every interrupt the engine enabled, disable the pins, STOP_FW and hold the
        DMCUB in reset; resume repeats section 7 (also after a GPU reset left SCRATCH0 at 0). Test: AmdNavi4xDisplayEngineTest (identity
        and refusals, IH sources, the watermark bytes, link helpers, a whole start with every SMU message and register checked, the
        backdoor path with CW0 at the frame-buffer offset, a display the firmware lit (FEC noted, the DP stream blanked before the
        FIFO reset, HDMI left), a stream that never stops, every failure step quiet afterwards, interrupts and the outbox across the
        ring's end, suspend / resume / reset, three threads across 40 suspend / resume cycles).
  - [ ] H6c-2 the device wiring: the DMCUB file as the PSP's extra image (ucode ID DMCUB, `PspPlan::extra`), the DMCUB and watermark
        buffers in GTT, the display VBIOS adapter on the device's interpreter, the links from the VBIOS, IH client 0x04 routed to
        `handle_interrupt`, the engine started after the graphics engines (18 step 7) and suspended / resumed / reset with them, a
        failure leaving the display off (as video), `DeviceFacts::display`, the DMCUB version in INFO.
  - [ ] H6c-3 `display()` (contract 4.x `IGraphicsProcessingUnit`): modes from EDID over AUX / DDC, the 7.3 lighting of one stream
        (OTG, OPP, MPC, HUBP with a linear or 64KB_2D scanout buffer, the stream encoder and link training), flips and cursor, the
        8.1 bounding-box copy for the bandwidth model, FAMS2 per mode set.
- [x] H7a 17 device info: `device_state()` fills `amd_core::AmdInfoDeviceState` from identification (family 0x98, revisions, topology,
      VA bits); `fill_cu_info` / `device_state(out, topology)` add the compute-unit bitmap ([4][4], SE i and array j at
      [i % 4][j + (i / 4) * 2], two bits per WGP), the active count and the enabled render-backend mask from the 7.6 harvesting (F5).
- [x] H7b The `amd_core::IAmdInfoDevice` adapter (`AmdNavi4xInfo`, `AmdNavi4xDevice::info()`): every IAmdInfoDevice method answered
      from the running device under the device's life-cycle lock (see the parts table); tested through `amd_core::amd_info_ioctl`.
- [x] H7d-1 17 / 10.2 command submission: the GFX12 job frame (COND_EXEC, pipeline sync, RUN_CLEANER_SHADER with the 8.1 gates under
      isolation, the 9.4 ring TLB flush with PFP_SYNC_ME and the PASID lookup write, CONTEXT_CONTROL, ACQUIRE_MEM, FRAME_CONTROL/TMZ,
      IBs, user fence, ring fence, 256-dword padding), the scheduler ring and the `IAmdCsDevice` owned by the engines.
- [x] H7d-2 17 / 10.3 user queues: descriptor sizes behind the 8.1 gates, the shadow info, the descriptors of each type.
- [x] H7d-3 6.7 / 9.4 firmware-routed TLB flushes once the MES runs, INV_TLBS by PASID.
- [x] H4d 15.4 job time-outs (`AmdNavi4xRingRecovery`, the CS schedulers' `ISchedulerTimeout`, owned by the engines): the hung ring's
      scheduler stops and its timed-out job gets ETIME; queue level through `recover_kernel_ring` (MES RESET with the 0x8D gate, else the
      register form), pipe level when that fails (the other rings of the pipe stopped first, `recover_gfx_pipe` / `recover_compute_pipe`
      with the MEC start address, register-reset gate), GFXOFF held around both; on success the ring fences and the fence memory are
      completed (`AmdNavi4xCpRing::force_completion`: the re-emitted jobs' pipeline sync waits on that memory), the jobs behind the hung
      one emitted again, every stopped scheduler resumed, GPU_RESET_COUNTER moved; on failure the context is blamed, the schedulers of the
      ring and the pipe killed (ENODEV) and `EngineEvents::reset_requested` / `ring_reset_failed` set. One recovery at a time.
      `AmdNavi4xDevice::reset_gpu()` performs the full reset (engines torn down, mode 1 with ASIC_Init, bring-up from 7.2; VRAM_LOST and
      GPU_RESET counters kept across new engines through `EngineInputs::gpu_resets` and `DeviceFacts::gpu_resets`), `reset_requested()`
      says when it is due. Tests: AmdNavi4xJobTest (queue and pipe levels, every failure, two threads), AmdNavi4xEnginesTest
      `test_ring_recovery` (register queue form, pipe form after a refused mutex, a pipe that stays busy, the MES RESET form),
      AmdNavi4xDeviceTest `test_reset_gpu`.
- [ ] H7d-4 17 per-process glue: GEM (`AmdCoreGemDevice` with the GFX12 DCC alignment of 9.2: computed by `gfx12_dcc_alignment`,
      amd_core cannot take it yet, R10), VA (`AmdNavi4xVramAddressSpace`
      per process), the user-queue platform (`IUserqPlatform`, `AmdCoreMesUserq`) and the ioctl dispatch. Waits on R9.
- [ ] H7c The upper 3D/compute interface (`graphics_device()`, contract section 4.3, an `IGraphicsDevice` backend for GFX12), in parts:
  - [x] H7c-1 the GFX12 3D state encoders (`AmdNavi4xGdState`, registers from `AmdNavi4xGfxRegisters.hpp`, which
        generate_registers.py now also writes from Navi4x.Registers.md: 194 graphics registers, the descriptor words and 19 enumerations):
        register lists emitted as SET_SH/CONTEXT/UCONFIG_REG runs; the 11.2 preamble table and the PIXEL_PIPE_STAT_CONTROL event; the
        11.2 geometry rings (layout of the attribute, position and primitive rings in one 64 KiB aligned buffer per SE count, the two
        uconfig sequences, the 4 GiB window check); a linear B8G8R8A8/R8G8B8A8 colour target (11.5) and a D32Float 64KB_2D depth target
        without stencil or HiZ (11.6); viewport, scissors and guard band with exact single-precision halves (no float arithmetic in the
        kernel); cull, face, depth test/write/function, alpha blend, colour write; buffer, attribute-ring, image and sampler
        descriptors (11.4); VGT_PRIMITIVE_TYPE / VGT_INDEX_TYPE through SET_UCONFIG_REG_INDEX, INDEX_BASE, INDEX_BUFFER_SIZE,
        NUM_INSTANCES, DRAW_INDEX_AUTO, DRAW_INDEX_2, EVENT_WRITE. Test: AmdNavi4xGdStateTest (every encoder decoded back through a PM4
        reader against values worked out by hand from the tables; bad addresses, pitches, sizes, ranges, a failing allocator, a writer
        without room).
  - [x] H7c-2 the queue the device submits through (`AmdNavi4xGdQueue.hpp/.cpp`, `IAmdNavi4xGdQueue` / `AmdNavi4xGdRingQueue`):
        GART memory in runs that start on 64 KiB (the alignment of 64KB_2D depth and the rings) and lie inside the 4 GiB window of the
        GART's first page (`shader_window()`, 11.2 `va32_hi`; a run that leaves it is refused, `gd_in_window`); CPU-visible blocks up to
        1 MiB from 4 MiB chunks (first fit, zeroed on reuse), larger ones in one DMA buffer of their own (a contiguous CPU view),
        GPU-only memory (`allocate_device`: the 10.5 MiB geometry-ring buffer of four SEs) in 2 MiB DMA buffers mapped back to back in
        one GART run; one kernel IB per `run()` on the graphics ring in the 10.2 frame (CONTEXT_CONTROL with the context switch when
        another job ran since the queue's last one, ACQUIRE_MEM with the kernel's GCR word, FRAME_CONTROL around the INDIRECT_BUFFER at
        VMID 0, RELEASE_MEM with the interrupt) and a fenced wait (2 s, 10.6); the IB must be 32-byte aligned, a multiple of 256 dwords
        and inside a CPU-visible block; a full ring is retried until the time-out; a fence that does not arrive leaves the queue lost
        (nothing handed out or freed again, everything back in the destructor), one completed as failed by a ring reset fails that run
        only. The graphics ring is shared with the CS scheduler ring: `AmdNavi4xJobRing::emit` now reads the previous fence for its
        pipeline sync and the kernel-job count inside `submit_fenced`'s fill, under the ring's lock (read outside it, a kernel job in
        between would have left an "equal" wait on an overtaken fence that never ends), switches context after a kernel job, and
        `submit_fenced` reports the number of a fence published alone in place of refused packets. Test: AmdNavi4xGdQueueTest (every
        form of memory with its GART mapping, refusals, allocation failure at every point, a full GART, the block records exhausted; the
        frame word by word, the IB executed by the CP fake, refused IBs, a fence failed by a ring reset, a ring that fills and drains, a
        ring that stays full, a lost queue; the CS ring's context switch after a kernel job, and two threads running kernel IBs and
        pipeline-synced CS jobs with every wait satisfied), AmdNavi4xCpTest (the reported number), AmdNavi4xJobTest.
  - [x] H7c-3 the `IGraphicsDevice` itself: TGSI shaders through GcnIsa's `AmdIsaShaderBackend` for GFX12 (the NGG vertex stage and
        the pixel stage, `build_program_registers`), pipelines as register lists, command buffers recorded with
        `graphics::CommandRecorder` and turned into one IB (preamble and rings, per pass the targets and a clear drawn with the device's
        own shaders, the draws, the end-of-pass flush), `present()` false without a display (H6c). Linking GcnIsa adds
        `needs: src/Hardware/GraphicsProcessingUnit/AMD/GcnIsa` and seven sources to every test line that links the unit. The
        stage registers come from the GFX10 model (Navi1x.md 11.1 stage enables, 11.2 program registers, 11.3 NGG registers, 11.4
        subgroup sizing, 11.5 shader interface) as Navi3x.md 11.1 and Navi4x.md 11.1 change it (NGG only, the attribute ring, the
        GFX12 `GE_CNTL` fields `PRIMS_PER_SUBGRP` / `VERTS_PER_SUBGRP`, the ES VGPRs from v3 of GcnIsa's NGG ABI); the queue it runs
        on is H7c-2's `IAmdNavi4xGdQueue`. Done in pass 5: `AmdNavi4xGraphicsDevice.hpp/.cpp` and `AmdNavi4xGdStages.hpp/.cpp`.
        What it offers: buffers (vertex and index usage, up to 256 MiB), linear 2D colour images in B8G8R8A8 / R8G8B8A8 (colour
        attachment, sampled, present usage; CPU read and write with the format's byte order), D32_FLOAT depth attachments (GPU-only,
        64KB_2D), one colour and one depth target per pass, up to 16 attributes of Float1..Float4 from 8 vertex buffers, 16 texture
        units (nearest or bilinear, repeat or clamp to edge per axis), 4096 bytes of push constants, points, lines and triangles,
        draws and 16/32-bit indexed draws with a vertex offset, viewport (floats checked and converted in software floating point)
        and scissor, source-over alpha blending, depth test with LessEqual and depth writes, the clear of colour and depth drawn with the device's own shaders.
        Everything else is refused when the object is made or the command recorded (the interface's rules: a draw outside a pass, a
        nested or unfinished pass, a missing pipeline, vertex buffer, index buffer or texture, an index range past the buffer, a
        vertex offset before it, patch and adjacency topologies, a NaN or out-of-range viewport, an object of another device).
        `present()` is false (no display, H6c). Test: AmdNavi4xGraphicsDeviceTest.
  - [x] H7c-4 `AmdNavi4xDevice::graphics_device()` over the engines' graphics ring and memory, with a test on the CP fake: the device
        and its `AmdNavi4xGdRingQueue` (on `engines()->gfx_ring()` and the GART) are made when the engines come up (start, resume,
        runtime resume, the bring-up after a reset) with the GC version, the discovery SE count and the 7.6 render-backend mask, and
        destroyed (every object made on them with them) before stop, suspend, runtime suspend and `reset_gpu()`. A device that cannot
        be made leaves the GPU running without one (`graphics_status()`). The CP model now accepts the 3D packets inside an IB.
        Test: AmdNavi4xDeviceTest (a clear pass through graphics ring 0 after start, after resume and after a full reset; null while
        suspended; the model reports no error).
- [gap] H8 Section 11 (user-space 3D state) and 16 workarounds are the user-space driver's, not this kernel unit's.

## Never run on hardware

Everything. No Navi 4x board is attached to this machine and QEMU has no Navi 4x model, so only the register, GART, CP, MES, SDMA
and SMU models of the host tests have seen the code; the PMFW's answers (DPM levels, the power-play bytes) are invented. The real segment bases, the MP0/MP1 version of Navi 44 and the DF version are taken from the
discovery table at run time and were never seen (section 19); the model's bases are invented. The unit is built for every architecture
(`arch: all`); a kernel reaches it through the PCI match of `register_amd_navi4x` once integration request R1 lists the unit.

## Open gaps

| Gap | Cause |
|---|---|
| B4 VBIOS sources: ATRM, VFCT and the platform ROM are not tried (the read returns nothing for them), so a board whose only copy is in ACPI (laptops) has no VBIOS and fails `kNoVbios` | DriverServices gives a driver unit no ACPI namespace or tables (integration request R5) |
| 15.3 step 9: the path check takes DEVCAP2 "LTR mechanism supported" of the device and of every bridge found by its secondary bus up to the first root port; a GPU without a root port above it on the bus (none found) is taken as not supporting LTR. The LTR enable is set on the GPU only (the document names no upstream writes); the bridges' own LTR enables are left as the firmware set them | the document says "the root complex and every switch above" without naming the register; never seen on silicon |
| B4 reset method: only mode 1 is done (the 15.4 default for MP1 14.0.2 / 14.0.3); BACO and mode 2 are not used at init | 15.4 names mode 1 as the default for both MP1 versions; BACO is a runtime-PM method |
| B4 VRAM-copy source: taken as "posted" whenever RCC_CONFIG_MEMSIZE is valid (AtomBios.md 7.4 rule 7), before the image (and its BIOS_SCRATCH_7) is known | the scratch test needs the image's scratch base; every candidate is still checked by 7.2 and the parser |
| PSP buffers (F1): every PSP buffer (private, ring, fence, command, firmware buffer, TA shared buffers, a TMR if LOAD_TOC on a part without a boot-time TMR asked for one) is in GTT; a request for VRAM only is refused | the unit has no CPU view of video memory (the frame-buffer BAR is a register space); MP0 14 has a boot-time TMR, so SETUP_TMR is skipped and the driver allocates no TMR. Needs a hardware check |
| Memory training (F17): the layout of the PSP-to-host header in the training area (where the 0x54534942 signature sits) is not documented, so it is never taken as valid; the driver's cache counts as valid after a save that succeeded (its own knowledge in place of the signature). With the rules of 8.11 a SAVE then always comes with a LONG training. A resume asks for SHORT and a cold start for LONG (8.12 names only the cold-boot long training; the resume request is this unit's reading of the SHORT and RESTORE rules). The area is discovery reserved region 8: FirmwarePspSmu.md says only "near the top of VRAM"; without that region the training is not run and `memory_training().status` says `kNoArea` (the video BIOS trained the memory when it posted the card). Only MP0 14.0.2 / 14.0.3 boards with GDDR6 train; never tried on a real board | document gaps; hardware |
| PSP TAs (F1): HDCP and DTM (with a display) through the loader and RAS by the unit; RAP and secure display are not started | RAP and secure display have no user in the system |
| RAS TA (F1): the init flags carry no poison mode, NPS mode 0 (unknown), XCC mask 0 and no disabled channels; the GECC policy never forces RAS on (no user setting); the features enabled are the UMC and DF MULTI_UNCORRECTABLE ones only (no SDMA, GFX, MMHUB, HDP features: the unit has no RAS code for those blocks); the shared-buffer layout is FirmwarePspSmu's | the system has no RAS core or user setting; the document names the TA flow, not which features a dGPU enables |
| PSP image IDs (F1): Navi4x.md does not list the microcode IDs of a PSP load; SDMA v3.0 is SDMA_RS64 (FirmwarePspSmu.Enums.md section 29 maps it to SDMA_UCODE_TH0), MEC stacks P0..P3 (8.3), RLC sub-images from the v2.1/v2.2 fields; with unified MES the `_uni_mes` image is given as both CP_MES and CP_MES1 (both pipes request the unified file in the reference `amdgpu_mes.c`: a fact, not code) | document gap |
| 14.0.5 TOC file (F1): taken as a PSP firmware header v1.0 (common header, major 1) whose payload is the TOC | Navi4x.md 8.2 names the file, not its layout |
| SMU (F2): the combined power-play table is read before swsmu start's version messages (it is needed for its PPTable_t); `check_driver_if_version` answers unknown for the 15.7 version 0x2E and is only logged; one driver table buffer for every table (15.7 asks for separate buffers per table, all share one address message); video-memory buffers are reached through CPU copies synced at the HDP flush and invalidate (the unit has no CPU pointer into BAR 0); the thermal range minimum is 0 (no minimum in the table); a clock with its DPM feature off has a one-level table at the VBIOS boot value (GFXCLK and UCLK only from firmware_info revisions that carry boot values, 3.5 does not; the others from smu_info 4.0; none without a value); the DPM clock-to-feature map (V/D clock to MM_DPM) is the reference's; OverridePcieParameters is not sent (the slot's link caps are not passed to the unit); SCPM is a configuration choice (`EngineConfig::scpm`, default off: the unit cannot tell whether the PSP delivered the table); `table_revision` is read, not checked; BACO messages are sent by the unit itself (amd_fw's `AmdFwSmuPower` cannot be included beside AmdFwPsp.hpp, R4), and the 14.0.2 BACO interrupt context (IH_INTERRUPT_CONTEXT_ID_BACO) is not handled | document gaps and missing inputs |
| SMU on the direct and backdoor paths: the unit cannot load the SMU firmware itself (MP1 14 has no driver load), so DPM there needs a PMFW the PSP started earlier; the IMU now runs in the debug mode of discrete cards (16.3) on those paths | FirmwarePspSmu 7.3 step 1 |
| MES aggregated doorbells (F15): placed at doorbell dwords 0x400 + 2 x level, the page after the kernel's doorbell page; the doorbell BAR must be at least 8 KiB | Navi4x.md 7.4 names the registers, not where the doorbells go |
| Backdoor autoload path (F15): after the autoload, only 7.3.1 steps 4 and 5 (clear state, SRM) are done, as on the PSP path; the RLC is not stopped and loaded again | the document gives the full 7.3.1 sequence for the direct path only |
| Interrupts (F15): an MSI is attached only on x86-64 (`PciMsi`, aimed at the boot core); elsewhere the IH is polled (`service_interrupts`), and so is it on the host | the shared layer does not describe the interrupt controller's message address on the other architectures (integration request R3) |
| Suspend (H4b): video memory is taken as lost; the GART table is kept in system memory and written back, the clear-state and loader buffers are placed again, the kernel rings resume at the driver's position (amd_core's ring cannot rewind) | 15.5 does not say which VRAM contents survive |
| Kernel reservation (F15): 32 MiB of CPU-visible video memory for the GART table, clear state and loader buffers (`EngineConfig::reserved_vram`) | choice where the document is silent |
| H5c-2: the 15.9 VF bring-up is not implemented; a detected VF is identified only and its engines are left to the host | remaining work (checklist H5c-2), not a hardware limit |
| H5c-1: `RCC_IOV_FUNC_IDENTIFIER` at NBIO 2:0xC5 is taken from the reference `nbif_6_3_1_offset.h` (`regRCC_DEV0_EPF0_RCC_IOV_FUNC_IDENTIFIER`, BASE_IDX 2); a passed-through function reads as bare metal because the shared layer does not say whether a hypervisor is present | document gap (AmdgpuCore.md 7.1 step 2 says the offset is per NBIO version), resolved from the reference header (a fact, not code); hypervisor presence is not a DriverServices input |
| LSDMA (13.2): PIO_CONTROL 0 is taken to mean VMID 0 GPU addresses (neither GPA nor system); overlapping copies, fills of a length or address not a multiple of 4, and ranges past 2^48 are refused; a request is cut into pieces of 0x3FFFFFC bytes, each polled before the next; the engine must read idle and FIFO-empty before a request (else `kBusy`); a part reporting LSDMA 7.1 is treated as absent | 13.2 gives the register sequence only; the rest is choice |
| RAS coverage (15.8): the device takes the coverage from the video BIOS: memory ECC capable (umc_info) covers UMC and DF (the mapping of mem-ECC to UMC|DF and SRAM-ECC to the other blocks is the reference driver's, a fact, not code); SRAM ECC is read but the unit has no RAS code for the blocks it covers; the PSP's own coverage report is not asked for. The event's mode-1 reset request is recorded (`EngineEvents::reset_requested`); the reset itself is B4. The UMC counts are kept as totals; there is no RAS core to pass them to, no error-address decoding, no bad-page retirement (UMC 8.14 has none either) | the coverage flags wait for B4; the system has no RAS core |
| UMC base (15.8): channel 0 of instance 0 is the first segment base of the discovery table's UMC instance 0 entry; the other instances are reached by the 0x40000 stride, not by their own entries' bases | 15.8 gives the strides from the channel-0 address |
| H6c: no `display()` (DCN 4.0.1); the display engine exists (H6c-1) but the device does not start it yet | remaining work (checklist H6c-2, H6c-3), not a hardware limit |
| H6c-1 DCN 4.0.1 DIO: DIG_BE_CLK_CNTL.DIG_BE_MODE (DisplayCore.RegistersDcn4x.md names the field without values) is read with the 12.8 DIG_MODE codes (0 DP SST, 5 DP MST); the DP stream encoder of a front end is DP{n} with n the front end's bit in DIG_FE_SOURCE_SELECT, and the FEC status is read from DP{dig}_DP_DPHY_CNTL | document gap; never seen on silicon |
| H6c-1 step 14: the SMU 14 watermark table carries WmSetting and Flags only; the rows filled (set A row 0 CLOCK_RANGE, set 1A row 2 DUMMY_PSTATE; B and 1B unused on DCN 4) are the reference driver's (`dcn401_clk_mgr.c`, a fact, not code) | Navi4x.SmuInterface.md gives the layout, not the contents |
| H6c-1 boot options: DMCUB_SCRATCH14 is written 0 (no Z-state, DPIA, PHY mux or HBR3 options: DCN 4.0.1 is a dGPU without USB4 tunnels); `power_optimization` is left off | DisplayCore.md 8.1 step 6 lists the options without saying which a DCN 4.0.1 board sets |
| H6c-1 step 9 to 11 and the DCN 3.2+ slot: no audio endpoint, panel or ABM work at start-up and no MALL / SubVP / FAMS2 command (no stream is lit; the mode set of H6c-3 sends them); the outbox notifications are counted, not consumed (no DPIA, no AUX over DMUB on this dGPU) | the document puts that work at mode set |
| H6b video interface: one VCN instance serves `video_codec()` (the first running; a second instance is brought up and recovered but carries no sessions, as AmdVideoCodecDevice drives one instance); one engine session at a time per direction (AmdVcnWorkMemory's lease, 48 MiB decode / 32 MiB encode: a choice, sized for one 4K session); AV1 encoding stays on the CPU (no document gives the firmware's default CDF table); a session ended by video_down() loses the pictures in flight and continues from the next keyframe, and once reopened on the CPU it stays there; engine-backed pictures are copied once more (into the session object) to stay valid across a down; the self-tests run inside the bring-up (start, resume, a reset) under the engines' life-cycle lock | AmdVideoCodecDevice's own limits and contract; the hardware document is silent on sizes; never run on silicon |
| H6b test model: the unified ring's front end is FakeAmdVideoRingDevice with a reading of the decode package of VideoCodecs.md 10.7 and a stand-in firmware that writes the CPU decoder's pictures; the encode self-test therefore fails and encoding is only tested on the CPU | no encoder model; the firmware's real output never seen |
| H6a DPG pause (15.3) is never requested: from VCN 4 the firmware pauses itself for its own work, and the driver's request belongs to encode work on separate encode rings, which the unified ring of VCN 5.0 does not have. The DPG SRAM image is in GTT (the PSP reads it by its GART address), not in video memory | VideoCodecs.md 15.3 names the driver's pause only for VCN 1-3 encode rings; the unit has no CPU view of video memory |
| H6a JPEG DPG on Navi 48 only, decided by the GC version (12.0.1) the engines were given; Navi 44 starts JPEG statically | Navi4x.md 13.1 ("on Navi 48 JPEG does too"); never seen on silicon |
| H6a `AmdNavi4xPsp::set_mmhub_eco_security_level` always refuses (NotSupported) without sending anything | GFX_CMD_ID_SET_MMHUB_ECO_SEC_LEVEL (0x5D) is for VCN / JPEG 5.3 only, never asked for on VCN 5.0.0, and no document gives its command body |
| H6a hang recovery: nothing calls `check_hangs` yet (the owner's recovery work, as for the graphics rings of H4a); the hung job fails and the later ones run again (`AmdVideoRing::recover`); a stop the hung engine refuses (Busy) is followed by the SMU power-down and power-up of the tile, which is taken to reset it | VideoCodecs 15.5 gives "stop and start that instance"; the reset effect of the power cycle needs a hardware check |
| H6a test model: the unified ring's UVD_RB_WPTR takes the doorbell value (the DPG stop waits for RB_RPTR to reach it), the DPG records act on the registers through the inverted VCN 5.0 window fold, and the PG_MODE clear of the DPG stop halts the VCPU | the model's reading of the hardware; never seen on silicon |
| H6a SMU argument of PowerUpVcn/PowerDownVcn/PowerUpJpeg/PowerDownJpeg: instance << 16 | not in the document (FirmwarePspSmu.SwsmuMaps.md gives the numbers only); 0 for instance 0, the only instance a Navi 4x discovery table is expected to list. Needs a hardware check for a second instance |
| H6a system aperture: the identity window [0, 4 GiB) is opened only when video memory starts at or above 4.5 GiB (else video stays off with `kAperture`); with it the GART sits at [4 GiB, 4.5 GiB). That the MC gives the GART and VRAM ranges priority over the AGP range where they overlap the system aperture (low = min(VRAM, AGP), high = max) follows 9.3 step 2 but was never seen on silicon | needs a hardware check |
| H6a poison interrupts (160-162) are counted (`poison_interrupts()`), not reported to RAS or followed by an engine reset | no RAS consumer for video blocks in the unit yet |
| H6a sessions across suspend: every job in flight fails at suspend and the firmware forgets its sessions; resume starts the engines from scratch | VideoCodecs 15.5 (as amdgpu) |
| H7c: `graphics_device()` (section 4.3) is consumed by nothing yet: `RenderNode` takes no unit device (contract 4.3, "not wired") | integration, not this unit |
| H7c-4: the device is destroyed before suspend and made again after resume, so `graphics_device()` returns another object after a sleep and every object made on the old one is gone (its memory with it). An upper layer that keeps the pointer across a suspend must fetch it again; the device itself cannot keep its objects, since the engines and the GART table are rebuilt (15.5) | contract 4.3 says only "valid from start() until stop()"; nothing consumes the pointer yet |
| H7c-3 limits of the device: no stencil, one colour target, no instancing (a draw is made once, as the interface says for a device without kFeatureInstancing; `instance_count` 0 draws nothing), blending only as the base `alpha_blend` (source over), the depth test only as LessEqual, no mip levels, no multisampling, no texture kinds other than 2D, no storage buffers or images, no stream output, no geometry or tessellation shaders, no queries (ignored as the interface says for a device without the feature bit); a pixel shader exports MRT0 only, and in a pass without a colour target the export format is set to none. GTT memory only (H7c-2) | the feature bits are left clear (DeviceInfo); what the base interface has is refused at creation |
| H7c-3: on AArch64 the device is not built (the kernel there has no floating-point registers, `-mgeneral-regs-only`, and the interface passes floats): `AMD_NAVI4X_GRAPHICS_DEVICE` is not defined and `graphics_device()` stays the base's nullptr. RISC-V and LoongArch use the same software floating point as x86-64, so their kernels never touch an FPU register in this code | architecture |
| H7c-3 facts the documents leave open, taken from the reference (Mesa radv's GFX12 shader-config emission; facts, not code): `VGT_SHADER_STAGES_EN` is `GS_W32_EN` alone for a GFX12 passthrough NGG vertex shader (the primitive shader sends GS_ALLOC_REQ itself, so `PRIMGEN_PASSTHRU_NO_MSG` stays clear); `SPI_SHADER_GS_OUT_CONFIG_PS` holds `VS_EXPORT_COUNT` = parameters - 1 (`NO_PC_EXPORT` with none) and `NUM_INTERP`; `GE_CNTL` 256 primitives / 256 vertices per subgroup, `PRIM_GRP_SIZE` 256 and `DIS_PG_SIZE_ADJUST`; `PA_CL_NGG_CNTL.VERTEX_REUSE_DEPTH` 30; no late allocation; `POS_FLOAT_LOCATION` 0; the RSRC3 wave limit all ones | document gaps |
| H7c-2: the queue's memory is system memory in the GART (snooped), never video memory. The kernel's 3D device has the CPU write every vertex, constant, descriptor, IB and texture and read images back, which the frame-buffer BAR (mapped as a register space, as the video work memory is) would make uncached and slow; the GPU's colour and depth traffic then goes over PCIe. Render targets in video memory are a performance step left open, not a correctness gap | design choice; no measurement possible without a board |
| H7c-1 facts the document leaves open, taken from the reference (facts, not code) or from the older AMD documents: `RESOURCE_TYPE` 2D = 1 in CB_COLOR0_ATTRIB3; `MIP0_DEPTH` written as layers - 1 (0 for one layer; the document says "number of layers", the reference writes the last layer); the image `TYPE` 2D = 9, the `SQ_SEL` values (0, 1, X..W = 4..7), the sampler clamp (WRAP 0, CLAMP_LAST_TEXEL 2) and filter (POINT 0, BILINEAR 1) encodings from Vega.md / SouthernSeaIslands.md; CB_RMI_GL2_CACHE_CONTROL policies LRU 0 / STREAM 1 / NOALLOC 2; the attribute-ring descriptor (stride 16 x parameters, INDEX_STRIDE 2, SWIZZLE_ENABLE 3, NUM_RECORDS all ones, 32_32_32_32_FLOAT); PA_SU_VTX_CNTL (pixel centre 0.5, round to even, 1/256 subpixel quantisation); the guard band left at 1.0 (clip at the viewport); SX_BLEND_OPT_CONTROL with every optimisation off; the stencil plane of a depth target without stencil pointed at the depth plane with format invalid; `SPI_SHADER_PGM_RSRC3_GS` / `_HS` (no named fields in the companion) masked by the enabled compute units in their low 16 bits, as `CU_EN` of RSRC3_PS | document gaps |
| H7c-1: a linear colour target can only use the pitch the hardware derives from `MIP0_WIDTH` (width rounded up to 32 texels, 128 bytes); other pitches are refused | 11.5 lists no pitch register for colour targets |
| H7b INFO: user-queue slots are 0 and HW_IP_INFO reports no user queues | the descriptors exist (`AmdNavi4xUserq`), but no render-node file can create a queue until R9 |
| 17 CS: a secure (TMZ) IB on a compute ring is refused with EINVAL; graphics rings put FRAME_CONTROL with TMZ around secure IBs (start before the IBs, end after, an end and a start where SECURE changes) | 10.2 lists no TMZ form; the FRAME_CONTROL placement is amd_core's 10.4 frame and the reference's (a fact, not code); MEC has no frame control |
| 17 CS: higher hardware priorities use the one kernel graphics / compute ring list (no high-priority kernel rings) | the unit brings up one graphics ring and normal-priority compute rings |
| 17 CS: the schedulers are run by `AmdNavi4xCsDevice::run()`; nothing in the system calls it yet (no scheduler thread or end-of-pipe wake-up), and nothing calls `AmdNavi4xDevice::reset_gpu()` when `reset_requested()` turns true (the full reset cannot run inside the scheduler's own time-out call, which it would destroy) | R9 (the scheduler thread that owns both calls) |
| 15.4 recovery (H4d): the unit's own ladder (queue, pipe, full reset) is used rather than amd_core's `AmdCoreRecovery` / `AmdCoreJobTimeout`: soft recovery (the SQ_CMD kill of GC 9) and the GRBM soft reset are not tried (Navi4x.md 15.4 names neither for GC 12); after the full reset the new engines have new schedulers, so jobs held by the old ones end with ENODEV instead of being resubmitted, and contexts made on the old device must be made again; GPU_RESET_COUNTER counts recovered rings and full resets, VRAM_LOST counts resumes and full resets (15.5 and mode 1 lose video memory). A hung SDMA ring is not recovered through this path (the CS device has no SDMA rings on GC 12: SDMA submissions are user queues) | the document's 15.4 list; amd_core's scheduler pointers live in the CS ring list of the engines, which a full reset rebuilds |
| H7b INFO: VCN/JPEG present but not valid (no user submission: H6b-2), DMCUB firmware version 0, no CRTC index; the VCN firmware version is answered while video runs | H6b-2 (the user-queue work), H6c |
| H7b INFO: DEV_INFO cache geometry (TCP, SQC, GL1C sizes), MALL size, PCIe generation/width masks stay 0 | Navi4x.md gives neither the gc_info cache fields nor the MALL rule, AmdgpuCore's parser keeps neither, and the unit is not given the slot's link capabilities |
| H7b INFO facts from the reference, not the document: the deep-sleep threshold 5 % and the pre/post clock choice, GFX_MCLK = CurrClock[UCLK], GPU_TEMP = edge, AVG_POWER = AverageSocketPower, VDDGFX = AvgVoltage[VDD_GFX], no INPUT_POWER/VDDNB (EOPNOTSUPP, EINVAL through the ioctl), stable/peak from DriverReportedClocks Base/GameClockAc and the DPM tops; DEV_INFO counter clock = gfx_info golden TSC reference; memory from umc_info 4.0; GDS zero and no CP graphics shadowing on GC 12; TA versions give both words the descriptor version; the 14.0.5 TOC's feature word is the dword after the common header | document gaps, resolved from the reference (facts, not code) |
| H7b INFO RAS_ENABLED_FEATURES: UMC (and DF when the ATHUB event is on) as the enabled blocks; the running features are the RAS TA's (UMC, DF as the TA accepted them), or the same blocks when no RAS TA runs | the TA may be absent from the firmware |
| H7b INFO while runtime suspended (BACO): hardware queries return EBUSY as while suspended | the engines are down in BACO |
| BACO runtime PM (H4c): nothing in the system calls `runtime_suspend`/`runtime_resume` (no idle tracking, no PCI D3 transition); BACO is always taken as losing video memory (VRAM_LOST counts it even with BAMACO); the audio function's state is the caller's input | the shared driver layer has no runtime-PM hook (integration request R6) |
| H8: section 11 (user-space 3D state), 16.1/16.2 workarounds | the user-space driver's, not a kernel unit's; no `IGraphicsDevice` backend yet (see H7b) |
| Page tables (9.2): two forms exist. `AmdNavi4xVramAddressSpace` keeps the tables in video memory and writes them with SDMA (CONSTANT_FILL to clear a table or an unmapped run, WRITE for directory entries and scattered leaves, PTEPDE GEN for a run of leaves), as 9.2 says; `AmdNavi4xAddressSpace` (driver::PageTableBuilder in DMA memory, CPU writes) remains for use before SDMA runs. The VRAM form keeps a CPU copy of every table (translate, the decision of what to write, and `rewrite()` after video memory was lost: the owner calls it after `resume`/`runtime_resume`, since the unit's suspend takes video memory as lost); 4 KiB leaves only (no PDE-as-PTE huge pages), FRAG left 0 (9.3 step 4 turns L2 fragment processing off); no COPY-from-GART updates (every system page is given by bus address). Nothing in the system creates per-process address spaces yet (no user-queue or VM ioctls, see H7b) | choice where the document is silent; the caller is the user-queue / VM work |
| F8: `GRBM_CNTL` (GC 0:0x0DA0, READ_TIMEOUT [11:0]) and `DB_RING_CONTROL` (GC 0:0x13BB, COUNTER_CONTROL [1:0]) are defined locally in `AmdNavi4xGfx.hpp` | not in the KernelRegisters companion; taken from the reference `gc_12_0_0_offset.h` / `_sh_mask.h` (a fact, not code); the indices agree with Navi2x.KernelRegisters.md |
| 15.2 GFXOFF: the kernel rings' own register writes (CP packets) need no hold; GFXOFF is only allowed after the bring-up and taken back before teardown, so the bring-up and stop paths take no holds; amd_fw's `set_gfxoff` refuses MP1 14, so the unit sends the two messages through its own mailbox | 15.2 says the PMFW powers the core back up for doorbells and CP work; amd_fw keeps GFXOFF to the older SMUs |
| Engine 17 and IH_VMID LUT offsets: the companion lists invalidation engines 0 and 1 only; engine 17 is derived (stride 1 for SEM/REQ/ACK, 2 for the range pair) and was checked against the reference register headers (GCVM 0x1646/0x1658/0x166A, MMVM 0x0586/0x0598/0x05AA). `IH_VMID_0_LUT` (OSSSYS 0x0000) and `_MM` (0x0010) come from Navi4x.Gc121Registers.md and agree with the reference headers | document gap, resolved from the reference headers (facts, not code) |
| `RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN` assumed at NBIO 2:0x00C0 bit 0 (from the NBIO 6.3.2 table of Navi4x.Gc121Registers.md; Navi 4x has NBIF 6.3.1 whose neighbouring registers match) | not in the companion nor in the AmdgpuCore NBIF 6.3.1 layout; never checked on silicon |
| `CP_PQ_STATUS` (7.3.4 step 2.8) at GC segment 0 index 0x1E58, DOORBELL_ENABLE bit 1, defined locally in `AmdNavi4xCp.hpp` | named by the document but in no companion; offset from `gc_12_0_0_offset.h` / `_sh_mask.h` |
| Hubs programmed by this unit, not `amd_core::AmdCoreVmHub`: 9.3/9.4 differ from AmdgpuCore (ENABLE_RETRY_FAULT_INTERRUPT only on GFXHUB, disable also clears ENABLE_ADVANCED_DRIVER_MODEL, CNTL3/4/5 from defaults, MMHUB CID2 with read-back). A test checks the layouts equal AmdgpuCore's GFXHUB 12.0 / MMHUB 4.1 | the document's sequence differs from the shared one |
| HDP flush value: Navi4x.md 6.5 says write 1 to the remapped memory flush register; AmdgpuCore.md 6.9 says write 0 and read `RCC_CONFIG_MEMSIZE` back. The code follows AmdgpuCore.md; without a hole only the memory flush offset is known (register flush offset left 0) | the two documents disagree |
| GB_ADDR_CONFIG shader engines: 7.6 read literally gives 16 for the captured Navi 48 value 0x08200545 (section 1 says 4); topology uses the discovery GC table's counts | the document is inconsistent |
| `CC_RB_BACKEND_DISABLE.BACKEND_DISABLE` is 4 bits [7:4] in the companion while Navi 48 has 16 backends; read once, bits above the field count as enabled | per-SE reading not stated |
| SH_MEM encodings: ADDRESS_MODE 0 ("64-bit") and ALIGNMENT_MODE 3 ("unaligned") taken from GcnShaderIsa.md and Vega.md | Navi4x.md names them without values |
| RLC v2.0 header fields: the 18 fields of VolcanicIslandsPolaris.md section 8 | Navi4x.md 8.1 gives only the v2.1/v2.2 extensions |
| `PERFMON_CLOCK_STATE` left as it is by `set_gfx_clock_gating` | 15.1 does not say which value enables gating |
| Direct load (F13): ME's data cache base is `CP_GFX_RS64_DC_BASE1_LO/HI`; the data-cache base control and invalidate written once after the per-pipe loop; MEC icache base under every pipe's selection with that pipe's `CP_MEC_MDBASE`; every cache poll 50 ms; one data copy per pipe for PFP and ME; MES icache not polled (no invalidate-complete bit in the companion); both SDMA engines fetch one code buffer | document leaves these open; resolved from the reference register usage, not code |
| Autoload (F14): RLCG_SCRATCH from the RLC v2.1 GPM list and RLC_SRM_ARAM from the SRM list; buffer grown to the furthest TOC entry; space between entries not cleared; unified MES passed as pipe 0 (and pipe 1 when its TOC entry exists) | the document says only "from the v2.1 lists" |
| SDMA ring placement (H1): kernel rings and write-back pages in system memory through the GART (VMID 0); ring size the caller's (256-65536 dwords) | choice where the document is silent |
| SDMA 7.0 packet forms (10.6, 13.3): fill size code 2 (32-bit value) is taken from Navi2x.md (Navi4x.md names the field without values); the fill's CPV bit is left 0 (the document says only that copies always set it); PTEPDE GEN runs are cut at 2^19 entries (the count field width is not given; 19 bits is the PTEPDE COPY count width); GCR base and limit must be 128-byte aligned (bits 6:0 are not encoded); a WRITE packet carries at most 1024 dwords (the count field width is not given) | document gaps |
| Command processor (F16, G1): the legacy graphics ring's doorbell index is the dword index; its range registers written with and without a doorbell; MES enable rewrites the start registers only after direct/backdoor load; one 50/500 us wait after both pipes; CP_HQD_GFX_CONTROL under the scheduler pipe's selection; the aggregated doorbells are an input (`MesStartConfig`); MAP_QUEUES of the scheduler queue uses queue type 0; the KIQ pipe's queue is built as a MES queue (dword 184 bit 15) | document leaves these open |
| HQD masks (G1): `amd_core::mes_hqd_mask` with the section 3 sizes (compute 0xC on pipes 0-1, graphics 0xFE, SDMA 0xFC); VMID masks 0xFF00 | taken from AmdgpuCore's rule (Navi3x.md 10.2) |
| Queue reset (H4a): the compute pipe reset clears the HQD registers of the kernel's 4 queues per pipe (hardware has 8) unless asked for more; a failed MES RESET is `kTimeout` and leaves the ring; after a reset the ring resumes at the driver's position, not 0 (amd_core's ring cannot rewind); the recovered ring's jobs are failed through `AmdCoreFences::force_completion`; DEV_INFO's always-on CU masks stay 0 | amd_core ring limitation; the document names no always-on units |
| Ring sizes: one empty dword separates full from empty, so a PM4 ring needs 512 dwords for one 256-dword submission and a MES ring 256; smaller rings are refused | ring convention |
| BAR handling: without a Resizable BAR capability BAR 0 is sized by the all-ones probe (decoding off around it); CPU mappings capped at 256 MiB (BAR 0), 2 MiB (BAR 5), 4 KiB of BAR 2 (the kernel doorbell page) | user doorbell pages wait for the user-queue work |
| Class-wide match: an AMD display-class function with an unknown id is taken at priority -1 when AmdgpuCore does not know the id and the discovery table reports GC 12.0.x ("AMD Unknown") | choice |
| Fault mode: retry faults off; with `stop_on_faults` contexts 1-15 return the default page and raise the interrupt | AmdgpuCore's rule for GC 12.0 |
| IH init: `amd_core::AmdCoreIh` pulses the overflow-clear bits in step 10 and names only the ring 0 doorbell for the NBIF range; the unit always programs S2A entry 1 with size 8 | shared IH differs slightly from 14.2 |
| loongarch64: 2 toolchain notices per source ("triple-implied ABI conflicts with provided target-abi 'lp64s'"), 78 for 39 sources; the other three architectures compile with 0 warnings | the kernel flags of `build-loongarch64` (integration request R2) |
| MP0/MP1 of Navi 44, segment bases, DF version | hardware checks of section 19 |

## Integration requests

### R1: list the unit in the driver unit list
- File: src/Hardware/Driver/Units.list
- Change: add the line `GraphicsProcessingUnit/AMD/Navi4x` after the AmdgpuCore and FirmwarePspSmu lines.
- Why: the unit has a `register:` line (`hardware::amd_navi4x::register_amd_navi4x`); the kernel binds it only when listed.
- Without it: the kernel does not bind Navi 4x; the host tests bind it through `DriverHost` (AmdNavi4xDeviceTest).

### R2: align the loongarch64 ABI flags
- File: the `build-loongarch64` toolchain/kernel flags (cmake/)
- Change: make the target triple and `-mabi` agree (both lp64s, or both lp64d) so clang stops printing "triple-implied ABI conflicts
  with provided target-abi 'lp64s'" for every source.
- Why: `scripts/driver-unit-check.sh` reports these notices as warnings for every unit on loongarch64.
- Without it: the unit compiles on loongarch64 with 70 toolchain notices and no warning from its own code; the other architectures
  report 0.

### R3: the MSI message address on AArch64, RISC-V and LoongArch
- File: src/Hardware/Bus/Pci/PciMsi.cpp (or a shared interrupt-controller service in src/Hardware/Driver/)
- Change: a way for a driver to obtain an MSI address and data for its device on the non-x86 interrupt controllers (GICv3 ITS, IMSIC,
  the LoongArch PCH-MSI), and the `PciMsi` source linked into those kernel images.
- Why: the unit attaches its IH interrupt only on x86-64 today (`PciMsi`, the 0xFEE00000 | id << 12 form).
- Without it: on the other architectures the IH is polled (`AmdNavi4xEngines::service_interrupts`) and fences complete only when it is
  polled.

### R5: ACPI for the VBIOS sources
- File: src/Hardware/Driver/DriverRegistry.hpp (`DriverServices`)
- Change: give drivers the ACPI VFCT table bytes and a way to call the ATRM method of the device's ACPI node.
- Why: AtomBios.md 7.1.1 tries ATRM and VFCT before the VRAM copy and the ROM; laptops often carry the discrete GPU's VBIOS only there.
- Without it: the unit reads the VRAM copy, the expansion ROM and the SMUIO ROM port only.

### R6: a runtime power-management hook for driver instances
- File: src/Hardware/Driver/DriverRegistry.hpp (`IDriverInstance`) and its callers
- Change: a `runtime_suspend()` / `runtime_resume()` pair (or one `set_runtime_power(bool)`), called by the device manager when the
  device has been idle for a while and before its next use, with the audio function's state for GPUs.
- Why: the unit implements BACO runtime PM (`AmdNavi4xDevice::runtime_suspend(audio)` / `runtime_resume()`), but nothing can call it.
  The unit builds and passes its checks without it.

### R7: link list of the VideoCodecs unit
- File: src/Hardware/GraphicsProcessingUnit/AMD/Navi4x/Driver.unit (a `needs:` line) once VideoCodecs links on its own
- Change: add `needs: src/Hardware/VideoCodec/AMD/VideoCodecs` and drop the explicit VideoCodecs sources from the test lines.
- Why: with the `needs:` line, `@needs` puts all 46 VideoCodecs sources into every host test, and `AmdVideoCodecDevice.cpp` then needs
  the decoders and software codecs outside that unit (VideoCodecs' own integration request "wiring the device"), so no test links. The
  unit therefore lists the 16 VideoCodecs sources `AmdNavi4xVideo` uses on each test line and has no `needs:` line for VideoCodecs.
- Without it: the kernel image must list VideoCodecs before this unit (it does already for R600R700); the manifest check does not
  enforce the order for this unit. Since H6b the unit's `AmdNavi4xVideoCodec.cpp` and `AmdNavi4xRegistration.cpp` use
  `AmdVideoCodecDevice` (and through it the VCN sessions of `src/Hardware/VideoCodec/AMD` and the software codecs), which the kernel
  image links already for `SystemVideoCodecs`; the host test lines name those sources explicitly (DeviceTest, VideoCodecTest). The
  aarch64, riscv64 and loongarch64 images do not build those sessions yet: this is the VideoCodecs unit's own request ("VCN decode
  sessions on the non-x86 images", docs/Hardware/Status/AMD/VideoCodecs.md); until it is done those images fail to link this unit
  as they fail to link VideoCodecs.

### R8: a VCN session refused the work-memory lease must not reset the work memory
- File: src/Hardware/VideoCodec/AMD/AmdVcnAvcDecoder.cpp (`close_session`), and the same line in AmdVcnVp9Decoder, AmdVcnVc1Decoder,
  AmdUvd6*Decoder, AmdVce3Encoder and the other sessions over `AmdVcnWorkMemory`
- Change: call `engine_.memory->reset()` in `close_session()` only when the session holds the lease (`leased_`).
- Why: `AmdVideoCodecDevice::create_decoder` makes an engine session, whose `prepare()` fails `try_lease()` while another session holds
  the engine; destroying it runs `close_session()`, which resets the shared work memory under the holder (its next allocations then
  overlap its live buffers). ThreadSanitizer found it in AmdNavi4xVideoCodecTest (two decoding threads).
- Without it: `AmdNavi4xVideoCodec` never asks the device for a second engine session while one of its sessions holds the engine
  (`Core::engine_decoders` / `engine_encoders`), so it does not happen through this unit; a direct user of `AmdVideoCodecDevice` can
  still hit it.

### R9: render-node files for amdgpu units
- File: the DRM render-node layer (where `/dev/dri/renderD*` files are created and their ioctls dispatched) and src/Hardware/Driver/
- Change: a per-open-file object that builds amd_core's `AmdCoreGemFile`, `AmdCoreCsFile`, `AmdCoreUserqManager` over a unit's
  devices (here `AmdNavi4xEngines::cs_device()`, the user-queue descriptors of `AmdNavi4xUserq`, a per-process
  `AmdNavi4xVramAddressSpace`), routes DRM_AMDGPU_* ioctls to them, and a scheduler thread per device that calls
  `AmdNavi4xCsDevice::run()` after a push, on the end-of-pipe interrupt and every 500 ms.
- Why: the processes, files and ioctl dispatch are outside the unit; amd_core gives the file objects but nothing creates them.
- Without it: command submission and user queues are complete inside the unit but cannot be reached from user space (H7d-4).

### R10: the GFX12 DCC placement alignment in amd_core's GEM
- File: src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreGem.hpp / AmdCoreGemFile.cpp
- Change: an `AmdGemDeviceConfig` field for the alignment of buffers created with `AMDGPU_GEM_CREATE_GFX12_DCC`, applied to their
  video-memory placement (the larger of it and the requested alignment).
- Why: amd_core sets the DCC page-table bit for such buffers but has no way to be told the 9.2 alignment; the unit computes it
  (`gfx12_dcc_alignment`, from gc_num_tccs).
- Without it: DCC buffers are placed with the requested alignment only, which 9.2 says is not enough.

### R11: the user-configuration register range of amd_core's PM4 writer
- File: src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePacketTables.hpp (`set_uconfig_reg::kEnd`) / AmdCorePm4.cpp
- Change: let `AmdCorePm4Writer::set_registers` take user-configuration registers up to the end of the space (dword 0x10000, byte
  0x3FFFF) for GFX11 and GFX12, instead of the kernel's 0xC400 limit.
- Why: the GFX12 geometry-ring and launch-guarantee registers of Navi4x.md 11.2 (`SPI_GS_THROTTLE_CNTL1` 0x31110 and up,
  `SPI_GRP_LAUNCH_GUARANTEE_*` 0x31128) are beyond it, so the writer refuses them.
- Without it: `gd::RegList::emit` forms the SET_*_REG packets itself (the spaces' ranges from Navi4x.Registers.md) and uses only the
  writer's raw `word()`.

### R12: DCN 4.0.1 in DisplayCore's 7.2 sequence
- File: src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayLinkEncoder.cpp (`read_back`, `fec_active`),
  AmdDisplayStreamEncoder.cpp (`dp_blank`), AmdDisplayBringUp.cpp (`init_link_encoders`, `blank_dp_streams`) and the register selection
  of its `generate_registers.py`
- Change: give DCN 4.0.1 (and the other versions with the DIG_BE_CLK_CNTL layout) the read-back of DIG_BE_EN_CNTL.DIG_BE_ENABLE and
  DIG_BE_CLK_CNTL.DIG_BE_MODE, DIG_BE_CNTL.DIG_FE_SOURCE_SELECT, the FEC status and the 12.9.2 DP blank, so that
  `AmdDisplayBringUp::bring_up` runs on DCN 4.0.1.
- Why: `AmdDisplayLinkEncoder::supported()` is false from DCN 3.5 on, so `bring_up` returns NotSupported at step 5 on Navi 4x.
- Without it: `AmdNavi4xDisplayEngine` composes 7.2 from DisplayCore's step functions and does steps 5 and 6 on the DCN 4.0.1 DIO
  registers itself (raw offsets from DisplayCore.RegistersDcn4x.md); once DisplayCore has them, the engine can call `bring_up` with
  its hooks and drop its own copy.

### R4: one definition of `amd_fw::kMode1WaitUs`
- File: src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp and AmdFwSmuPower.hpp
- Change: define `kMode1WaitUs` once (a shared header, or distinct names per header).
- Why: both headers define it in `hardware::amd_fw`, so a source cannot include both; the unit includes AmdFwPsp.hpp and therefore
  sends PrepareMp1ForUnload and the mode-1 debug message itself instead of using `AmdFwSmuPower`.
- Without it: the unit keeps its own copy of those two steps (`AmdNavi4xSmu::stop`, `mode1_reset`).

## How to check

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Navi4x --clean
python3 src/Hardware/GraphicsProcessingUnit/AMD/Navi4x/generate_registers.py   # regenerates the five tables from the documents
```

One test by name: `TMPDIR=$PWD/build/hosttmp/navi4x tests/run_host_tests.sh AmdNavi4xCpTest`.

Tests: AmdNavi4xDisplayEngineTest (the DCN 4.0.1 display engine on DisplayCore; threads), AmdNavi4xRasTest (LSDMA, UMC, ATHUB event; threads), AmdNavi4xGdQueueTest (the 3D device's GART memory and kernel IBs; threads), AmdNavi4xGraphicsDeviceTest (the GFX12 3D device: IBs decoded back, the stage encoders, every refusal and allocation failure), AmdNavi4xIdentifyTest, AmdNavi4xFirmwareTest (truncation and bit flips), AmdNavi4xMmioTest, AmdNavi4xGfxTest,
AmdNavi4xNbifTest, AmdNavi4xImuTest, AmdNavi4xMemoryTest, AmdNavi4xDebugTest, AmdNavi4xInterruptsTest, AmdNavi4xDeviceTest,
AmdNavi4xClearStateTest, AmdNavi4xMqdTest, AmdNavi4xUcodeTest (TOC truncation and bit flips), AmdNavi4xSdmaTest, AmdNavi4xCpTest, AmdNavi4xVideoCodecTest (the upper video interface: H.264 on the engine model, suspend/resume, reset, refusals, threads),
AmdNavi4xEnginesTest (the whole bring-up, suspend/resume, BACO runtime PM, threads),
AmdNavi4xResetTest, AmdNavi4xPspTest (TOC truncation and bit flips), AmdNavi4xSmuTest (power-play truncation and bit flips, threads),
AmdNavi4xTrainingTest (video memory access, runtime database with every header bit flip, training area, plan),
AmdNavi4xVramTablesTest (9.2 tables in video memory through SDMA; threads), AmdNavi4xVideoTest (VCN 5.0 / JPEG 5.0 bring-up, dynamic power gating
through the LMA window and the PSP's SRAM images, hang recovery; bit flips of the firmware header; threads), AmdNavi4xVbiosTest (VBIOS sources, truncation and bit flips, ASIC_Init, the mode-1 sequence and its failures, the board facts with every truncation and bit flip), AmdNavi4xInfoTest (the
section 17 answers through amd_info_ioctl, threads). With several threads: Mmio, Memory, Debug, Interrupts, Sdma, Cp, Reset; these seven were also built with
`-fsanitize=thread` (instead of address,undefined) on 2026-12-23 and ran with no ThreadSanitizer report; the threaded Engines, Ras, Smu
and Info tests were built and run the same way on 2026-12-29, also with no report, and so was AmdNavi4xVramTablesTest (pass 3 of wave 2, 2026-12-29), and AmdNavi4xVideoCodecTest (pass 6 of wave 2, five runs, no report
after the R8 work-around), and AmdNavi4xDisplayEngineTest (pass 6 of wave 2, 2026-12-30, no report).

On hardware, look first at the probe's status text: `identified`, or `identified (security OS alive: reset needed before bring-up)`
(no firmware source), `no video BIOS: ...`, `reset failed: <step>`, or the step that failed (`start()` names it); then the MP0/MP1 and segment-base checks of section 19.
