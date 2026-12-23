# AMD video engines (UVD, VCE, VCN, JPEG, VPE): state of the driver unit

Unit folder `src/Hardware/VideoCodec/AMD/VideoCodecs/`, manifest `Driver.unit` (name `AmdVideo`, namespace `hardware::amd_video`),
written from [docs/Hardware/AMD/VideoCodecs.md](../../AMD/VideoCodecs.md) and its companions. It is a **library unit** (wave 1): the
video engines have no PCI function of their own and sit in the GPU's register BAR, so the unit has no `register` line; the AMD
family units of wave 2 (R600R700, EvergreenNorthernIslands, SouthernSeaIslands, VolcanicIslandsPolaris, Vega, Navi1x to Navi4x) build
its engines over their own register space, memory and SMU. `arch: all` (AMD GPUs sit on PCIe on every architecture; the unit uses no
floating point). Implementation passes 1 to 11 are done (pass 1: register header, identification, firmware, VCPU memory windows, ring packets; pass 2: decode and encode surface sizes, fw_shared and the firmware log, VM flushes, every command-stream checker and instance steering; pass 3: register access and waits over the shared layer, UVD 3.1/4.2/5.0/6.x and VCE 1.0/2.0/3.x bring-up and stop; pass 4: VCN static power gating (PGFSM and IPX DLDO), the generic SOC15 poll, VCN 1.0/2.0 clock gating, start without DPG and stop, JPEG 2.0/2.5/3.0/4.0 static start and stop, the JPEG ONO1 island; pass 5: DPG internal offsets, the LMA window and the SRAM recorder, the VCN 2.0 DPG start through either, DPG pause/unpause and the DPG stop, interrupt routing and the VCE 3 trap acknowledgement; pass 6: the JPEG blocks of every other version: 4.0.5/5.0.0/5.3 static and DPG, the 4.0.3/5.0.x multi-ring blocks with their core reset, and the JPEG 1.0 ring with its patch area; pass 7: the kernel IB tests of every engine, the unified-queue decode package, and the VCN 4.0 / 4.0.5 / 5.0 / 5.3 start, DPG start, DPG pause and stop with the unified ring; pass 8: the UVD 7 start and stop of each instance, the MMSCH init tables of every header version with their hand-off, and the VCE 4 windows; pass 9: the VCN 4.0.3 / 5.0.1 / 5.0.2 start, DPG start with the AID marker and offset normalisation, pause and stop, and the VCN 2.5 / 2.6 / 3.0 / 3.1 start, DPG start, both pause forms and the stops; pass 10: the ring objects with fences on `FenceTimeline`, the idle power-down with the DPG pause around encode work, suspend and resume with the VCPU buffer rules, and the ring resets of every engine; pass 11: the VCE and UVD-ENC encode packets generated from the companion, their tasks and feedback readers; review pass 12: both generators re-run and reproduce their headers byte for byte, about 70 register offsets, fields and constants of 7.2, 7.3, 7.5, 8.2, 8.3, 9.2, 10.1 to 10.8, 4.2, 4.3 and Legacy 1.4 checked against the code, UVD-ENC support now follows 8.3 exactly (firmware 1.130.16 or newer; a version word of 0 no longer counts as new), `write_vce1_buffer` clears the whole VCPU buffer itself (8.2 step 2), the session-table and `DwordWriter::patch` results are `[[nodiscard]]`, `AmdVideoPowerTest` re-run under TSan); see the checklist for what remains. **Nothing in this unit has run on hardware**:
everything is checked against register models and the hardware document.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 5, Registers companion: every register of every header, driver-local constants | `generate_registers.py`, `AmdVideoRegisters.hpp` (generated) | `AmdVideoRegistersTest` | complete (generated from the companion) |
| 1 Identification (engine lineup per chip and IP version, instances, harvest, codec disable, queue disable, codec capability tables), 4.2 doorbells, 4.3 interrupt sources, 8.1 firmware names | `AmdVideoCatalog.hpp/.cpp` | `AmdVideoCatalogTest` | complete |
| 8.2, 8.3 Firmware container, version words, feature flags, UVD 3.1 key select, VCE 1.0 signature table and buffer layout | `AmdVideoFirmware.hpp/.cpp` | `AmdVideoFirmwareTest` | complete |
| 9.1, 9.2 VCPU windows and address rules, the VCE 4 windows of Sequences 2.2 | `AmdVideoMemory.hpp/.cpp` | `AmdVideoMemoryTest` | complete |
| 9.3 Decode context sizes (AVC, HEVC 8/10, VP9, AV1 context versions 0-2), DPB alignment, encoder session/reconstructed-picture/search-map/pre-encode/VCN 5 metadata layouts | `AmdVideoSurfaces.hpp/.cpp` | `AmdVideoSurfacesTest` | complete |
| SharedMemory fw_shared of every VCN generation (present flags, multi_queue, the VCN 3.0 `rb` pointers, sq, rb_setup and decouple rings, DRM key workaround, SMU info), 8.4 firmware log header and reader | `AmdVideoShared.hpp/.cpp` | `AmdVideoSharedTest` | complete |
| 10.4 UVD, 10.5 VCE, 10.8.3/10.8.4 JPEG command-stream checkers, 10.9 instance steering, Legacy 1.9/2.2 `radeon` UVD and VCE checkers | `AmdVideoChecker.hpp/.cpp` | `AmdVideoCheckerTest` (8 threads on each session table; also run once under TSan) | complete |
| 10.1, 10.2, 10.5, 10.7, 10.8.1, 10.8.2 Ring packet encoders (PACKET0, VCE command words, PACKETJ, unified IB header and signature) | `AmdVideoPackets.hpp/.cpp` | `AmdVideoPacketsTest` | complete (UVD 3.1/4.2 decode ring through `UVD_RBC_IB_BASE`/`SIZE` included); VM flushes (10.3) in decode, encode, JPEG and UPDATE_PTB/FLUSH_TLB form |
| Register access through `IRegisterSpace` (segment bases, bounds, fault latch), bounded waits on `ITimeSource`, ring order, the GPU family's side (`AmdVideoPlatform`: UVD context space, SRBM UVD reset, SMC PG status, SRBM_STATUS2.VCE_BUSY, GRBM_GFX_INDEX) | `AmdVideoEngine.hpp/.cpp` | `AmdVideoUvdTest`, `AmdVideoVceTest` | complete |
| 7.2, 7.3, 8.2 UVD 3.1/4.2 start (key validation, software DCM), stop, set_dcm, UVD 4.2 PGFSM gating and soft reset; UVD 5.0/6.x start with UVD-ENC rings, stop; semaphore ring set-up | `AmdVideoUvd.hpp/.cpp` | `AmdVideoUvdTest` (fake platform `tests/FakeAmdVideoPlatform.hpp`) | complete for UVD 3.1 to 6.x; UVD 7 is S4 |
| 7.5, Legacy 1.5/1.6 VCE 1.0 (signature validation), 2.0, 3.x per pipe through GRBM_GFX_INDEX, start and stop | `AmdVideoVce.hpp/.cpp` | `AmdVideoVceTest` | complete except VCE 3 on Stoney/Polaris/VegaM and VCE 4.0 (open gaps) |
| 15.2, Sequences 4.1 VCN static power gating (PGFSM of VCN 1.0/2.0/3.0/4.0, IPX DLDO of 4.0.5/5.0.0/5.3, JPEG ONO1), the SOC15 register poll; 7.6, 9.2, 15.1, 15.4 VCN 1.0/2.0 clock gating, mc_resume, start without DPG (fw_shared ring-reset handshakes), stop | `AmdVideoVcn.hpp/.cpp` | `AmdVideoVcnTest` | complete for S1 and S6; DPG and VCN 2.5+ starts are S7 to S10 |
| 7.9, Sequences 4.1, 6.1 to 6.6 JPEG 2.0, 2.5/2.6, 3.0, 4.0 static start and stop; JPEG 4.0.5, 5.0.0, 5.3 static and DPG start and stop (ONO1 island, records through the LMA window or the PSP-loaded SRAM image, doorbell, 5.3 MMHUB security level); JPEG 1.0 ring registers | `AmdVideoJpeg.hpp/.cpp` | `AmdVideoJpegTest` (fake PSP `tests/FakeAmdVideoPsp.hpp`) | complete |
| 7.9, 15.5, Sequences 5.3, 6.7, 6.8 JPEG 4.0.3 and 5.0.1/5.0.2 multi-ring blocks: instance start and stop, per-ring registers at delta(k), ring interrupts, doorbells, single-core reset | `AmdVideoJpegCores.hpp/.cpp` | `AmdVideoJpegCoresTest` | complete |
| 10.8.4, Sequences 7 JPEG 1.0 ring: absolute register numbers, the 64-dword patch area, fence, IB, register write/wait, submission markers, ring test | `AmdVideoJpeg10Ring.hpp/.cpp` | `AmdVideoJpeg10RingTest` | complete |
| 6, 7.7 DPG register access: internal offsets per generation (SOC windows of the register companion), the LMA window (VCN 2.0+ and the VCN 1.0 form with UVD_DPG_LMA_MASK), the indirect SRAM recorder, the PSP load hook (`AmdVideoPsp`) | `AmdVideoDpg.hpp/.cpp` | `AmdVideoDpgTest` | complete, the 4.0.3/5.0.1/5.0.2 maps and the AID normalisation (offset & 0x1FFFF unless `VCN_RRMT_CNTL` bit 8) included |
| 7.7, 15.3, 15.4 VCN 2.0 DPG start (LMA or SRAM image + PSP load), pause/unpause with the ring-reset handshakes, the DPG decode write pointer (`UVD_SCRATCH2`), the DPG stop | `AmdVideoVcn.hpp/.cpp` | `AmdVideoDpgTest` | complete for VCN 2.0 |
| 4.3, 14 Interrupt routing (client, source, ring data, node instance) to a ring's fences, poison (RAS) and the ignored UVD trap, the inverse of `ring_interrupt`; VCE 3 trap acknowledgement | `AmdVideoInterrupt.hpp/.cpp` | `AmdVideoInterruptTest` | complete |
| 10.7, Mesa decode structures: the unified-queue decode package (`rvcn_decode_buffer_t`, 132 bytes, valid-buffer flags in structure order, 48-bit canonical addresses) inside the engine-info/signature IB | `AmdVideoDecodePackage.hpp/.cpp` | `AmdVideoTestIbsTest` | complete (U3) |
| 18.8 Kernel IB tests: UVD and VCN create/destroy decode messages and their message IBs (PACKET0 form and unified form), VCN/UVD-ENC encode initialize/close IBs, VCE session/create/feedback/destroy IBs, the JPEG pitch IB | `AmdVideoTestIbs.hpp/.cpp` | `AmdVideoTestIbsTest` | complete (P6) |
| 7.6 to 7.8, 9.2, 15.1 to 15.4, Sequences 4 VCN 4.0, 4.0.5/4.0.6, 5.0.0 and 5.3 start without DPG (BLK_RST boot with retries), DPG start through the LMA window or the SRAM image (RAS on 4.0), the unified ring with doorbell and fw_shared `sq` handshake, the VCN 4+ DPG pause, the stop and the three DPG stops, 5.3 MMHUB security level | `AmdVideoVcn4.hpp/.cpp` | `AmdVideoVcn4Test` (fake PSP) | complete (S9) |
| 7.4, 9.2, Sequences 3 UVD 7 per instance: DPG off, the windows through their own 64-bit BARs (firmware at the PSP TMR or the buffer), the start with every delay and the ten boot attempts, the decode ring and both encode rings, the stop | `AmdVideoUvd7.hpp/.cpp` | `AmdVideoUvd7Test` | complete (S4) |
| 4.1, 4.2, 7.7, 7.8, 15.3, 15.4, Sequences 5.1, 5.2 VCN 4.0.3 / 5.0.1 / 5.0.2 per instance: DPG start with the AID marker record (SRAM image loaded as VCN0_RAM, or the LMA window), the pause, the unified ring and doorbell per version, the start without DPG with the per-version boot poll delay, both stops, RRMT detection | `AmdVideoVcn403.hpp/.cpp` | `AmdVideoVcn403Test` (fake PSP) | complete (S10) |
| 7.6 to 7.8, 9.2, 15.1 to 15.4 VCN 2.5 / 2.6 / 3.0 / 3.1 per instance: the start without DPG (anti-hang on 2.5, PGFSM on 3.0, VCPU released through VCPU_DIS and BLK_RST), the DPG start (2.6 RAS), the decode ring and both encode rings (none on 3.0.33) in their handshakes, fw_shared `rb` on 3.0, both pause forms, both stops | `AmdVideoVcn25.hpp/.cpp` | `AmdVideoVcn25Test` (fake PSP) | complete (S8) |
| 7.10, Sequences 1 and 2 MMSCH: command encoding, the seven header layouts, the init tables of UVD 7, VCE 4, VCN 2.0, 2.5/2.6, 3.0, 4.0 (+ JPEG 4.0 appended), 4.0.3, 5.0.1/5.0.2 and the JPEG 4.0.3 / 5.0.x ring tables, the hand-off of every version (mailbox value, success test, poll budget, v4 init_status rule, the v1.0 doorbell and write-pointer shadow) | `AmdVideoMmsch.hpp/.cpp` | `AmdVideoMmschTest` | complete (S13) |
| 10.1, 10.2, 10.5, 10.8, 10.10, 18.6 to 18.8, AmdgpuCore 10.6 / 10.10 Ring objects of every flavor (UVD / VCN decode, VCE physical and VM, UVD-ENC, VCN encode and unified, JPEG 2.0+, JPEG 1.0 with its patch area): ring and fence memory, the submission framing with VM flush, padding, write pointers by register, doorbell or the VCN 1.0-3.0 DPG decode path, fences on `FenceTimeline`, the in-flight jobs, ring tests and IB tests, the 2 s job timeout, recovery with resubmission | `AmdVideoRing.hpp/.cpp` | `AmdVideoRingTest` (engine model `tests/FakeAmdVideoRingDevice.hpp`; 4 submitting threads and a completion thread; also run under TSan) | complete (R1) |
| 7.1, 10.10, 15.3, 15.5 Idle power-down after 1 s across every ring of the instance (JPEG included), power-up on submit, the VCN 1-3 DPG pause around encode work; suspend (drain, stop, save) and resume (restore or reload, UVD's fences failed, start) | `AmdVideoPower.hpp/.cpp` | `AmdVideoPowerTest` (submitting threads against the idle work; also run under TSan) | complete (R3, R4) |
| 15.5 VCPU buffer save rules (UVD before and after Polaris, VCN, RAS fatal, DPC) and resume by restore or reload | `AmdVideoSuspend.hpp/.cpp` | `AmdVideoPowerTest` | complete (R4) |
| 15.5, Sequences 5.3 Ring reset method per engine version, the instance restart of VCN 2.0-5.3, the SMU reset of 4.0.3 / 5.0.1 with its capability thresholds and the JPEG drain, the JPEG block restart and core reset, under the per-instance reset lock | `AmdVideoReset.hpp/.cpp` | `AmdVideoResetTest` (two resetting threads; also run under TSan) | complete (R5) |
| EncodeCommands parts 1 and 3: every VCE (`radeon_vce.c`) and UVD-ENC (`radeon_uvd_enc.c`) packet with its constants: one parameter structure and one emitter per packet, the firmware 50/52 items, the dual-pipe auxiliary buffer | `generate_encode_packets.py`, `AmdVideoEncodePackets.hpp/.cpp` (generated) | `AmdVideoEncodeTasksTest` | complete (U2; generated from the companion's tables) |
| 10.5, 10.6, EncodeCommands part 2 and the packet orders: the VCE create / config / encode / destroy tasks, the UVD-ENC begin / encode / destroy tasks with the patched task size, the dual-pipe parts, the VCE and UVD-ENC feedback readers | `AmdVideoEncodeTasks.hpp/.cpp` | `AmdVideoEncodeTasksTest` (the VCE tasks also run through the unit's own 10.5 checker in VM and physical mode; the UVD-ENC destroy task equals the kernel IB test's) | complete (U2) |
| everything else | - | - | see the checklist |

Structural decisions:

- Registers are addressed in bytes through `driver::IRegisterSpace` (byte = dword x 4). On SOC15 and later the caller hands the unit
  one `IRegisterSpace` per engine instance and the per-segment dword bases from IP discovery; the unit never guesses bases.
- The existing `VideoCodec/AMD/*` code (UVD 6, VCE 3, VCN 1 start/stop and rings, the VCN decode messages and decoders) is kept as
  it is. It reads firmware straight from the file system and drives registers through `IVcnRegisters` with `hardware::delay`, which a
  unit must not do (contract 3.1, 3.5), so the unit's bring-up code is written against the shared layer; the existing decoders and
  message builders are reused by including them where the upper interface needs them (later passes).

## Gap list against the existing code (VideoCodec/AMD)

| Document part | Existing | Gap the unit fills |
|---|---|---|
| 1 identification | `AmdVcnGenerations` (VCN only, first instance's codec table), `AmdIpDiscovery` (parser) | UVD/VCE chips, instance 1 tables, harvest, codec-disable mask, queue-disable bits, JPEG versions, doorbells, IH ids |
| 8 firmware | `AmdVcnFirmware` (header, VCN version word, file-system load) | `IFirmwareSource` load, UVD and VCE version words and feature flags, per-instance and 5.3 variant names, UVD 3.1 key, VCE 1.0 signature |
| 7 initialization | `AmdUvd6` (UVD 6 start/stop), `AmdVce3` (VCE 3 start/stop), `AmdVcn1` (VCN 1 SPG start/stop) | UVD 3.1/4.2/5.0/7, VCE 1/2/4, VCN 1 DPG, VCN 2/2.5/3/4/4.0.3/4.0.5/5, JPEG 1-5.3, MMSCH, all through `ITimeSource` |
| 10 submission | `AmdUvd6Ring`, `AmdVce3Ring`, `AmdVcn1Ring` (single rings, busy-wait) | encode rings, unified queue, JPEG rings, doorbells, fences through `FenceTimeline` |
| 10.4, 10.5, 10.8 checkers | none | UVD, VCE and JPEG command-stream checkers, instance steering |
| 11 messages | `AmdVcnDecodeMessages`, `AmdUvd6Messages`, `AmdVce3Messages`, decoders | VCN encode packets, UVD-ENC, unified-queue decode package |
| 14, 15 interrupts, power | none beyond VCN 1 gating | PGFSM tables, DPG, IPX DLDO, idle power-down, suspend/resume, ring reset |
| VPE | none | all of VideoCodecs.Vpe.md |

## Checklist (bring-up order)

Identification and registers

- [x] C1 Generated register header from VideoCodecs.Registers.md (all headers, fields, driver-local constants)
- [x] C2 Engine lineup per IP version and per SI/CIK/VI chip: UVD/VCE/VCN/JPEG versions, family, instances, encode rings, JPEG rings, unified queue, MMSCH version (1.1)
- [x] C3 Harvest: `CC_UVD_HARVESTING`, VCE 3 fuse rules (Fiji/Stoney/Polaris), discovery revision queue-disable bits, codec-disable mask (1.2)
- [x] C4 Codec capability tables per chip and instance, `AMDGPU_INFO_VIDEO_CAPS` indices (1.3, 17)
- [x] C5 Doorbell indices per version, bare metal and SR-IOV (4.2)
- [x] C6 Interrupt client/source ids per version and JPEG ring sources (4.3)

Firmware

- [x] F1 Firmware file names per chip and IP version, per-instance names, VCN 5.3 signing variants (8.1)
- [x] F2 Common header parse with ByteReader, image slice (UVD/VCN exact, VCE to end of file) (8.2)
- [x] F3 Version words: UVD (old and Vega 20 split), VCE, VCN (new and old format); session count, too-old Polaris, context buffer, UVD-ENC, VCE create length, VCE third ring, VCE 40-bit VM cap, encoder interface version (8.3)
- [x] F4 UVD 3.1 key-select extraction from the copied image (8.2)
- [x] F5 VCE 1.0 signature table parse, chip id lookup, VCPU buffer layout (nonce, length, sigval, firmware at 256) (8.2)
- [x] F6 Firmware log header reader (8.4, SharedMemory `amdgpu_vcn_fwlog`)

Memory

- [x] M1 UVD 3.1/4.2 absolute windows, UVD 5-7 relative windows, session sizes (9.2)
- [x] M2 VCE 1.0/2.0/3.x windows (pipe 1 placement, masks) (7.5)
- [x] M2b VCE 4.0 windows: firmware 384 KiB at 256, stack, data, window numbers in OFFSETn bits 27:24, 48-bit BAR (Sequences 2.2)
- [x] M3 VCN windows (PSP and driver load, +4/+8 rounding, NC0 fw_shared size per generation) (9.2)
- [x] M4 Address rules: UVD 256 MB segments and message/feedback segment, VCE 4 GiB rule, 40-bit fence (9.1)
- [x] M5 Decode context sizes per codec (AVC, HEVC 8/10, VP9, AV1 versions 0-2) and DPB alignment (9.3)
- [x] M6 Encoder reconstructed-picture and search-map sizes (9.3)
- [x] M7 fw_shared structures of every VCN generation (SharedMemory: multi_queue, sq, rb_setup, drm_key_wa, decouple, smu info, log)

Packets

- [x] P1 PACKET0 / type-2, decode ring begin/IB/fence/trap/end/register write/wait for UVD 5.0/6.x/7.x and VCN 1.0-3.x, NOP padding to 16 (10.1, 10.2)
- [x] P1b UVD 3.1/4.2 decode ring register set (IB through `UVD_RBC_IB_BASE`/`SIZE`, no 64-bit BAR or IB VMID; IB 64-byte aligned below 4 GiB)
- [x] P2 VCE-style command words: IB, IB_VM, VCN IB, fence + trap (+ END on VCE), REG_WRITE/REG_WAIT (VCE 4 and VCN codes), UPDATE_PTB, FLUSH_TLB, padding 16/32/64 (10.5)
- [x] P3 PACKETJ encoding, JPEG fence (2.0 form with 0x3fbc and 4.0.3 form with NOPs), IB, register write/wait (direct and EXTERNAL_REG), start/end (10.8.1, 10.8.2)
- [x] P4 Unified-queue IB: engine-info packet, signature packet and checksum (10.7)
- [x] P5 Ring tests: decode SCRATCH9 packet, encode END, JPEG pitch (18.6)
- [x] P6 IB tests: UVD/VCN create+destroy message IBs, unified decode package, encode init/close IB, VCE session/create/destroy, JPEG pitch IB (18.8)
- [x] P7 VM flush emitted in each ring's own format (10.3)

Command-stream checkers

- [x] K1 UVD physical-mode IB checker with relocation, buffer minimums per codec, session handles (10.4)
- [x] K2 VCE IB checker with sessions and relocations (10.5)
- [x] K3 JPEG 2.0+ IB checker and JPEG 1.0 checker (10.8.3, 10.8.4)
- [x] K4 Instance steering for VCN 3.0 decode and VCN 4.0 unified IBs (10.9)
- [x] K5 `radeon` UVD and VCE checkers (Legacy 1.9, 2.2)

Power and bring-up sequences (each over IRegisterSpace and ITimeSource, exact write order tested)

- [x] S1 VCN static power gating ungate/gate per version (PGFSM tables 15.2) and IPX DLDO (Sequences 4.1); JPEG ONO1 island
- [x] S2 UVD 3.1 / 4.2 start, stop, key validation, UVD 4.2 PG (7.2, 8.2)
- [x] S3 UVD 5.0 / 6.x start, stop, encode rings (7.3)
- [x] S4 UVD 7.x start and stop with delays, two instances (7.4, Sequences 3)
- [x] S5a VCE 1.0 (signature validation), 2.0, 3.x on Tonga/Fiji/Carrizo (pipes through GRBM_GFX_INDEX) start/stop (7.5)
- [ ] S5b VCE 3.x on Stoney/Polaris/VegaM (three BARs) and the bare-metal VCE 4.0 start/stop: open gaps (the document lacks the VCE 3.0 40-bit BAR offsets and the bare-metal VCE 4 step list; the VCE 4 windows (M2b) and its SR-IOV start through the MMSCH (S13) are done)
- [x] S6 VCN 1.0 / 2.0 start without DPG, stop, software clock gating (7.6, 15.1, 15.4)
- [x] S7 DPG: indirect SRAM recorder, LMA writes, VCN 2.0 DPG start (7.7, 6). VCN 1.0 has no DPG start in the document (open gap)
- [x] S8 VCN 2.5/2.6/3.0 start and stop per instance (7.8), with their DPG starts and DPG pause (`AmdVideoVcn25`; the facts the document
  leaves open are recorded under "VCN 2.5 / 3.0" in the open gaps)
- [x] S9 VCN 4.0 / 4.0.5 / 5.0 / 5.3 start and stop, unified ring (7.8, Sequences 4), with the VCN 4+ DPG pause (S12)
- [x] S10 VCN 4.0.3 / 5.0.1 / 5.0.2 DPG start, RRMT normalisation (Sequences 5) (`AmdVideoVcn403`)
- [x] S11a JPEG 2.0, 2.5/2.6, 3.0, 4.0 static start/stop/power and clock gating (7.9, Sequences 6.1 to 6.4)
- [x] S11b JPEG 1.0 (patch ring, Sequences 7), JPEG 4.0.3 / 5.0.1 / 5.0.2 multi-ring start and core reset, JPEG 4.0.5 / 5.0.0 / 5.3 start and DPG (Sequences 6.5 to 6.8)
- [x] S12 DPG pause/unpause (15.3) for VCN 2.0, 2.5/2.6 and 3.0/3.1 (S8) and the VCN 4+ request/acknowledge (S9, S10)
- [x] S13 MMSCH table builder for every header version and the hand-off (7.10, Sequences 1, 2)

Submission, interrupts, recovery

- [x] R1 Ring objects: decode, encode, unified, JPEG; write pointers by register or doorbell; fences on `FenceTimeline` (`AmdVideoRing`)
- [x] R2 Interrupt mapping (client, source, ring id) to rings; VCE 3 trap acknowledge; poison routed to a RAS report (the engine reset it asks for is R5) (14)
- [x] R3 Idle power-down after 1 s and power-up on submit; DPG pause around encode work (15.5, 18.9) (`AmdVideoPowerManager`)
- [x] R4 Suspend/resume with VCPU buffer save/restore rules (15.5) (`AmdVideoVcpuSave`, `AmdVideoPowerManager::suspend/resume`)
- [x] R5 Hang recovery: VCN 2.0+ ring reset, JPEG core reset, 4.0.3/5.0.1 SMU reset (15.5, Sequences 5.3) (`AmdVideoRingReset`; UVD, VCE, VCN 1.0,
  5.0.2 and JPEG 1.0 answer FullGpuReset as the document says)

Upper interface and messages

- [ ] U1 VCN encode IB builder (session info, task info, operations, parameter packets) per generation (10.6, EncodeCommands)
- [x] U2 UVD-ENC and VCE encode packets (EncodeCommands parts 3), with the task orders and the feedback readers (`AmdVideoEncodePackets`,
  generated by `generate_encode_packets.py`; `AmdVideoEncodeTasks`)
- [x] U3 Unified-queue decode package around the existing VCN decode messages (10.7)
- [ ] U4 `IVideoCodecDevice` over the engines, reusing the existing decoders
- [ ] U5 Legacy `radeon` UVD 1.0/2.2 bring-up, UPLL and VCE clocks (Sequences 8, Legacy 2.4, 1.10)
- [ ] U6 VPE (VideoCodecs.Vpe.md checklist)

## Never run on hardware

Every part is validated against register models written from the document and against hand-worked values in the tests. No board
with these engines is attached to this workflow, and QEMU emulates no AMD GPU. The kernels reach the unit only through the wave 2
family units once they are integrated.

## Open gaps

| Gap | Cause |
|---|---|
| Register 0x3D49 (bit 2 cleared by the UVD 3.1/4.2 stop) has no name | No public source (document 19); the unit repeats the write |
| PACKETJ types 2, 4, 7 semantics | No public source; only the documented uses are emitted |
| Write of 1 to dword 0x3fbc in the JPEG 2.0-4.0.5 fence | Needs a hardware test; emitted on the versions whose driver emits it |
| Unified-queue signature packet: whether the firmware checks it | Needs a hardware test; the unit can emit it (off by default, as Mesa) |
| Encoder `interface_version` newer than the firmware's | Needs a hardware test; the unit never sends a newer minor than the firmware reports |
| Products for VCN 5.0.2 and 5.3.0 | Not named by any source; the unit works from the IP version |
| Codec capabilities of VCN 4.0.5 / 4.0.6 and 5.0.2 | The document lists tables for 4.0 and 5.0.1 only; 4.0.5/4.0.6 use the VCN 4.0 tables and 5.0.2 the 5.0.1 tables |
| Oland and Hainan capability tables | The document's per-family table covers SI as a whole; the unit reports UVD codecs only where the chip has a UVD (Oland), nothing on Hainan |
| Firmware name of instance 0 with per-instance firmware | The document gives `_<inst>` names; the unit keeps the plain name for instance 0 (as the 4.0.6 files are shipped) |
| VCE 1.0 firmware copy length | The document gives both the table length and `ucode_size`; the unit copies exactly the bytes after the table (at most 256 KiB - 256) |
| VCN 1.0 non-cache window | Resolved with S6: the VCN 1.0 header has no `UVD_LMI_VCPU_NC0_*`/`UVD_VCPU_NONCACHE_*` registers and VCN 1.0 has no fw_shared, so its mc_resume programs no NC0 window; `vcn_layout` still reserves the 92-byte area after the context on 1.0 (unused, harmless) |
| VCN 1.0 address configuration | The document names `UVD_GFX8_ADDR_CONFIG` for VCN 1.0, which its register companion does not list; the unit writes `GB_ADDR_CONFIG` to the twelve UDEC, MIF and JPEG address registers the VCN 1.0 header does list (UDEC, UDEC_DB, UDEC_DBW, UDEC_DBW_UV, MIF_CURR(_UV), MIF_RECON1(_UV), MIF_REF(_UV), JPEG(_UV)), in the order resolved from the reference driver |
| VCN 1.0 start differences | VCN 1.0 has no `UVD_LMI_RBC_RB_VMID` in its header, so step 17 is skipped there. The unit follows the document's VCN 2.0 step order on 1.0 too; the reference driver writes `UVD_LMI_SWAP_CNTL` before the MPC set-up and `UVD_VCPU_CNTL` = CLK_EN after mc_resume on 1.0 (same final values; hardware test pending) |
| VCN software clock gating values | The document says only "software clock gating off" (7.6 step 3) and "clock gating on" (15.4 step 7). Resolved from the reference driver as facts: off = `UVD_CGC_CTRL` DYN_CLOCK_MODE set with MGCG (left as it is without), CLK_GATE_DLY_TIMER 1, CLK_OFF_DELAY 4; clear `UVD_CGC_GATE` SYS..SCPU (bits 19:0); clear every `UVD_CGC_CTRL` *_MODE bit SYS..SCPU; set `UVD_SUVD_CGC_GATE` bits 24:0 except IME; clear `UVD_SUVD_CGC_CTRL` bits 9:0. On = the same timing, then set those mode bits of both CTRL registers. VCN 1.0 also gates JPEG (`JPEG_CGC_CTRL` timing, `JPEG_CGC_GATE` JPEG and JPEG2). The unit sets the timing fields to their values where the driver ORs them in (equal from reset; hardware test pending) |
| PGFSM write form | The PGFSM tables of 15.2 are written as one register value with every unlisted field 0 (J included), as the reference driver does; the JPEG start writes UVDJ alone the same way (VCN fields 0). Whether a 0 field leaves a tile unchanged is not documented (hardware test pending) |
| UVD_POWER_STATUS after a PGFSM ungate | 15.2 states "\|= 2 \| UVD_PG_EN" without a condition for the PGFSM versions and with "power gating supported" for the DLDO versions; the unit applies the condition to both (as the reference driver does) |
| VCN stop clean bits | 15.4 step 2 lists UMC_READ_CLEAN_RAW and UMC_WRITE_CLEAN_RAW among the memory-interface clean bits; the reference driver waits for VCPU_LMI_WRITE_CLEAN, READ_CLEAN, WRITE_CLEAN and WRITE_CLEAN_RAW there and for the UMC bits only after the stall (step 3); the unit follows the driver. VCN 2.0 refuses the stop with `Busy` when a wait runs out (nothing more written); VCN 1.0 goes on, as its driver does |
| SOC15 poll bound | The driver's poll restarts its 100 000-read budget whenever the value changes, without an upper bound; the unit stops after 1 000 000 reads in all so that a register that never settles cannot hold the caller |
| VCN 5.3 power registers | VCN 5.0.0 and 5.3 share `VcnModel::Vcn50`; the document's DLDO table gives both the same offsets; `UVD_POWER_STATUS` of 5.3 is not in its register companion and is taken from VCN 5.0.0 (0x0002, segment 1) |
| JPEG clock gating per version | 7.9 gives the JPEG 2.0 gating only as "dynamic mode per flags, gate delay, off delay, every gate 0" and 6.4 says only "clock gating off/on" for 2.5. Resolved from the reference driver: 2.0 clears no mode bits and programs the timing again when gating; 2.5/2.6 leave JPEG_ENC out of the gates it clears and clear the DEC, DEC2, JMCIF and JRBBM modes; 2.5/2.6 and 3.0 gate by setting every gate bit only; 4.0 with MGCG clears/sets JPEG_DEC_MODE with the timing write. JPEG 2.5 writes GFX8 before GFX10 (the document's order) |
| Encoder interface version with old-format VCN firmware | Old-format words carry no encoder version, so the unit reports none and the encoder must not be offered (needs a hardware test with such firmware) |
| `UVD_LMI_ADDR_EXT` nibble placement | The document names the nibble (address bits 31:28) but not the field; the UVD 3.1/4.2 start writes it to both `VCPU_ADDR_EXT` (bits 3:0) and `VCPU_VM_ADDR_EXT` (bits 15:12) of the register header (hardware test pending) |
| UVD 3.1/4.2 `UVD_LMI_CTRL` value | The document gives the literal 0x203108 for step 8 while its field list (as used on VI, 0x302340) composes differently; the unit writes the literal on 3.1/4.2 and 0x302340 on 5.0/6.x (hardware test pending) |
| UVD 3.1/4.2 `mc_resume` write order | The document lists the window, `LMI_ADDR_EXT`, `LMI_EXT40_ADDR` (index 9) and `UDEC_ADDR_CONFIG` writes without an order between them; the unit writes them in that order |
| UVD clock gating at start | The unit always starts in software DCM (`CGC_CTRL2` in the context space, `CGC_CTRL` 0x105); hardware gating is left to `set_dcm` after start, as the document's step 2 allows |
| UVD 4.2 power gating state | Gate/ungate (0x5FF/0x6FF, 20/30 ms) is skipped when the SMC's `UVD_PG_STATUS` (through the platform) already reports the wanted state; the PGFSM has no readable status in the document |
| Cleanup after a VCPU or ECPU that does not boot | Not in the document: the unit holds the VCPU in soft reset with its clock off (UVD 3.1/4.2 `SOFT_RESET` = 0x200C, UVD 5/6 = VCPU reset, VCE ECPU (and FME on VCE 1.0) reset), clears `UVD_STATUS`/`VCE_STATUS`, and leaves every ring disabled; a VCE 3 pipe that fails stops the pipes started before it |
| All-ones register reads | The bounded waits never take 0xFFFFFFFF as an answer (a powered-off or removed device), so a dead engine reports a timeout instead of a running firmware |
| VCE 1.0 `mc_resume` | Follows the Legacy 1.5 register list (absolute windows from the VCE 1.0 buffer layout); the 0x7FFFFFFF offset mask of later versions is not applied there |
| VCE stop idle test | "Engine idle" is taken as `SRBM_STATUS2.VCE_BUSY` clear, read by the GPU family through `AmdVideoPlatform::vce_busy`; the memory-interface wait (mask 0x337F, 1000 x 10 ms) refuses the stop with `Busy` when it never clears, leaving the engine running |
| VCE 3.x on Stoney, Polaris 10/11/12 and VegaM | These parts program `VCE_LMI_VCPU_CACHE_40BIT_BAR0/1/2` with per-window addresses whose register offsets for VCE 3.0 are not in the document or its register companion; `AmdVideoVce::check` returns `Unsupported` for them (stop works, it needs no BAR) |
| VCE 4.0 bare-metal start/stop (S5b) | The document gives the VCE 4 windows and the SR-IOV start only through the MMSCH table (Sequences 2.2), not the register sequence a bare-metal start writes; `AmdVideoVce` returns `Unsupported` for VCE 4. `vce_layout` lays out the windows of 2.2 and `mmsch_add_vce4` starts a VF |
| JPEG `IH_CTRL.IH_VMID` field position | Not in the document; `jpeg_ib` accepts only VMID 0 (every JPEG ring has a CS checker, so IBs run in VMID 0), where the value is 0 wherever the field lies |
| DPG internal offsets | 6 and 7.7 say "internal offset" and the register companion gives the SOC address constants per generation, but not the fold: the unit masks the register's byte address to 20 bits and moves it from the first of the video (0x2600 bytes), always-on (0x600 bytes), second-instance video and second-instance always-on windows that holds it to IP address 0 / 0x30000, then divides by 4 (window sizes and order resolved from the reference driver). On VCN 4.0.3/5.0.1/5.0.2 the register's dword is first normalised to its AID (& 0x1FFFF, segment base included) unless RRMT is on; the video window starts at 0x1FB00 (4.0.3) or 0x1FC00 (5.0.x), the always-on window at 0x1F800 |
| VCN 2.0 DPG `mc_resume` with an SRAM image | 7.7 says only "mc_resume through DPG writes". With the image the unit records the firmware window's size as 0, the stack window's address as 0, and with PSP load also the firmware window's address as 0 (the PSP fills them), as resolved from the reference driver; through the LMA window it writes the values of 9.2 |
| DPG start "static power gating on" | 7.7 step 1 is taken as the gate sequence of 15.2 (UVD_POWER_STATUS state 1, every tile off), then `UVD_POWER_STATUS` \|= PG_MODE \| PG_EN (matches the reference driver) |
| Duplicate SRAM records | 7.7 says the driver never records a register twice, yet its own step list writes `UVD_MASTINT_EN` at steps 5 and 12; the unit records both, in order (33 records). Whether the PSP keeps the last value needs a hardware test (document 19) |
| VCN 1.0 DPG start | The document describes only VCN 1.0's LMA helper, not a DPG start; `check_dpg` returns `Unsupported` for VCN 1.0, which starts without DPG (7.6). The LMA helper itself is implemented and tested |
| DPG pause and stop failures | The reference driver ignores every timeout of the pause and of the DPG stop. The unit reports them: a pause whose first wait runs out writes nothing (PowerTimeout); one whose acknowledgement never comes withdraws the request; one whose final power-up never comes stays paused (unpause undoes it). The DPG stop refuses with `Busy` and leaves DPG on when the engine is never gated or a ring never drains (the caller resets the GPU) |
| DPG start failure | Not in the document: when the PSP refuses the SRAM image (`LoadFailed`) or a DPG write cannot be addressed, the unit clears `UVD_POWER_STATUS.UVD_PG_MODE` again and leaves the tiles gated, so nothing runs |
| VCE 3 trap acknowledgement form | 14 says "write 1 to VCE_SYS_INT_STATUS.VCE_SYS_INT_TRAP_INTERRUPT_INT (write 1 to clear)"; the unit writes that bit alone (a read-modify-write would also clear any other pending status bit), with no pipe selection (the handler runs without the GRBM lock) |
| JPEG 4.0.3 to 5.3 `IH_CTRL` offset | Not in the document's 4.0.3 offset list; `jpeg_ib` writes no IH_CTRL there |
| fw_shared present flags of VCN 2.x, 4.x and 5.x | The document gives the flag set for VCN 3.0 only; the sets for the other generations (2.x: multi-queue; 4.0/4.0.5: unified queue + SMU DPM interface + sq; 4.0.3/5.0.1/5.0.2: unified queue only; 5.0.0/5.3: unified queue + SMU DPM) were resolved from the reference driver sources as facts (no code taken) and need a hardware test |
| DRM key workaround on VCN 4.0.5/4.0.6 | The document names VCN 4.0.2 only; the reference driver also sets it on 4.0.5 and 4.0.6, which the unit follows (hardware test pending) |
| Firmware log placement and pointer semantics | The document gives the header fields only; the unit places the log at fw_shared + page-aligned structure size (so `vcn_layout` now reports `log_offset`), and treats read/write positions as byte offsets from the log start with the text ring in [header size, buffer size) and both pointers at the header size initially, as resolved from the reference driver; a read pointer equal to the end wraps to the header |
| AV1 encode height rule | The document's wording ("aligned to 16 after adding 2") is ambiguous; the unit uses align(height + 2, 16) as resolved from the reference driver |
| Encoder search map and pre-encode layout | Search unit = the reconstruction alignment block, the pre-encode copy is (aligned width / 4, aligned height / 4) blocks with its height aligned to 256, H.264 with B frames and VCN 5.0.0 have no search map, buffers aligned to 256, VCN 5 per-picture metadata order (1024 bytes of metadata, colocated, AV1 CDF, CDEF): resolved from the reference user-mode driver, hardware test pending |
| VCN DPB alignment | 64 on VCN 2.0 and later for widths above 32 with HEVC 10-bit, VP9 and AV1, and always 64 on VCN 5 (document); the width condition was resolved from the reference user-mode driver |
| UVD checker details beyond the document | The message minimum table (3556 / - / - / 2048 / context / 992 for IT scaling), the command = value >> 1 rule, 64-byte message alignment, the create/decode/destroy handle semantics, the decode size formulas per codec and the command order were cross-checked against the reference driver; the unit is stricter in two places: DATA0 and DATA1 must both have been written before a CMD, and handle 0 is refused |
| VCE checker details beyond the document | Session allocation (allocated/created/destroyed masks), relocation by size x ring index, encode luma x height / chroma x height / 2, context = image x 2, MV image and image / 12, session image size luma x height_qw x 8 + chroma x height_qw x 4 from create dwords 8-10: cross-checked against the reference driver; handle 0 is refused and every dword a packet is read at must lie inside the packet |
| JPEG 1.0 packet types | The unit accepts registers 0x8000-0x803f with any type, as the reference driver does; the document lists only the types Mesa emits |
| `radeon` checker bounds | `radeon` itself bounds neither the decode message's width and height nor the VCE create dwords; the unit refuses sides above 16384 and VCE image sizes whose product wraps 64 bits, and refuses a relocation index x 4 that is not a multiple of 4 (radeon divides it) |
| Instance steering address mask | Message addresses are masked to 48 bits (the GMC hole sign extension) before lookup, as resolved from the reference driver |
| JPEG 4.0.5 / 5.x DPG record values | 6.5 names the records but not every value: `JPEG_CGC_CTRL` = DYN_CLOCK_MODE (with MGCG) \| CLK_GATE_DLY_TIMER 1 \| CLK_OFF_DELAY 4, `JPEG_SYS_INT_EN` = the version's decode-ring bit (DJRBC, bit 1, on 4.0.5; DJRBC0, bit 8, on 5.0.0/5.3), resolved from the reference driver; 5.0.0 and 5.3 take the same records as 4.0.5 with their own GFX10 offset (0x404A) |
| JPEG DPG through the LMA window | Not in the document beyond "the LMA window". Resolved from the reference driver: 4.0.5 writes `UVD_DPG_LMA_DATA` then `UVD_DPG_LMA_CTL` (READ_WRITE \| offset, SRAM_SEL 0), the no-op record included; 5.0.0 and 5.3 write DATA, `UVD_DPG_LMA_MASK` = ~0, CTL, with SRAM_SEL set on the GFX10 and interrupt records only (what that bit selects on an LMA write is not documented) and no no-op record. The VCN 5.0.0 header of the register companion has no `UVD_DPG_LMA_*`; the unit uses 0x0011/0x0012/0x0013 (segment 1) as on VCN 4.0.5 and 5.3 (hardware test pending) |
| JPEG 5.0.0 / 5.3 power and clock gating | 6.6 gives only "clock gating off" and the island. Resolved from the reference driver: the static start powers ONO1 on whatever the power-gating flag (the stop gates it only with the flag); clock gating on = `JPEG_CGC_CTRL` \|= JPEG0_DEC_MODE, then `JPEG_CGC_GATE` \|= JPEG0_DEC \| JPEG_ENC \| JMCIF \| JRBBM; no timing writes; no JPEG_PG_MODE write in the static start. 5.3 asks the PSP for the MMHUB security level after the anti-hang write, before clock gating |
| JPEG 4.0.5 doorbell order | 6.5 places the doorbell in hardware init; the unit writes `VCN_JPEG_DB_CTRL` first in every start (static and DPG), as the reference driver does; 5.0.0/5.3 write it just before the ring (7.9) |
| JPEG 4.0.3 / 5.0.x per-ring doorbell control | Sequences 5.3 gives ring k's `VCN_JPEG_DB_CTRL` at (k ? k - 0x15 : 0) dwords from ring 0's; the unit uses that on 4.0.3. The reference driver's 5.0.1 hardware init writes ring k's at k dwords from ring 0's (its VCN reset path uses k - 0x15); the unit uses the hardware-init form (k) on 5.0.x for both; which form the hardware expects needs a hardware test |
| JPEG per-ring register copies | delta(k) of 7.9 applies to the JRBC0 and JMI0 registers (ring and client registers). The unit reaches them through `AmdVideoRegisters::displaced` from the instance's segment bases; the test checks that with VCN bases 0x600 dwords apart (as IP discovery reports them) the results are the JRBC1-9 registers the headers name |
| JPEG core reset drain timeout | The reference driver ignores the `UVD_JMI_CLIENT_CLEAN_STATUS` poll. The unit stops: it releases the stall again, resets nothing and returns `Busy`, so the caller can escalate to the SMU reset of the VCN instance |
| JPEG 1.0 fence, IB, markers and register wait | 10.8.4 lists only the differences from JPEG 2.0. Resolved from the reference driver: every register is named by its absolute dword offset; the fence waits for its own memory write (REF_DATA = sequence, MEM_RD = fence address, TYPE2 cond 3 with 0xFFFFFFFF) before the dword-0x3fbc write; the IB writes IB_VMID 0 (CS checker) and JPEG_VMID = vmid \| vmid << 4 with no IH_CTRL; the submission markers write EXTERNAL_REG_BASE = 0x68e04 and then the value through PACKETJ(0); the ring test writes UVD_JPEG_PITCH by its absolute offset |
| JPEG 1.0 start and stop | The document starts JPEG 1.0 from the VCN 1.0 start without listing a sequence; the unit writes the ring registers of 7.9 step 6 (VCN 1.0 has no `UVD_JRBC_RB_SIZE`), the caller places the patch area at `jpeg10_patch_position`. Its stop writes nothing (the VCN 1.0 stop and clock gating cover the block) |
| VCN kernel decode test messages | 18.8 names create and destroy messages without their layout. Resolved from the reference driver as facts: VCN uses the `rvcn_dec_message_header_t` form (create: total 0x38, one index entry at 0x28 size 0x10, stream type 7 = H264_PERF, 1920 x 1088; destroy: total 0x18, no index), UVD the `ruvd_msg` form (0xDE4 bytes, create dword 7/8 = 1920/1088, dword 10 = 0x01B37000 DPB size) |
| Encode test IB form | The kernel's own encode IB test (handle, 0x08000001 on UVD-ENC) differs from the Mesa form the document describes; the unit follows the document. The task-info size counts the task info and the operation (0x1C), not the session info (as the reference user-mode driver resets it); session info dword 5 is RENCODE_ENGINE_TYPE_ENCODE (1) on VCN 1.x/2.x and 0 on VCN 3.0 and later (EncodeCommands) |
| VCE kernel test IB | Create is 0x40 bytes with four zero pre-encode dwords when the firmware major is 52 or newer (0x30 otherwise); the feedback dummy address is the IB address + 1024 (Legacy 1.7), resolved from the reference driver |
| VCN 4.0 / 4.0.5 software clock gating | 15.1 does not list the bits per generation. Resolved from the reference driver: off clears DYN_CLOCK_MODE, ORs in gate delay 1 and off delay 4, clears `UVD_CGC_GATE` bits 18:0 and MMSCH (bit 20) and waits for the register to read 0, clears the CTRL modes 29:11 and MMSCH_MODE (bit 31), sets `UVD_SUVD_CGC_GATE` 24:0 except IME, clears SUVD modes 9:0; on ORs the timing and those mode bits back in. VCN 5.0.0/5.3 have no clock-gating registers in these sequences. The DPG start records CGC_CTRL = timing, CGC_GATE = 0, SUVD_CGC_GATE = 1, SUVD_CGC_CTRL = 0 (hardware test pending) |
| VCN 4.0 DPG `UVD_LMI_CTRL` | Section 7.7 says VCN 4.0 has no write-clean timer term in the DPG `UVD_LMI_CTRL` value; the reference driver writes WRITE_CLEAN_TIMER = 8 on 4.0, 4.0.5 and 5.0. The unit follows the driver (0x00307308) and needs a hardware test |
| VCN 4+ boot and stop | Not spelled out per generation in 7.8/15.4. Resolved from the reference driver: the VCPU is released by clearing `UVD_RB_ARB_CTRL.VCPU_DIS` and `UVD_VCPU_CNTL.BLK_RST` (no VCPU soft reset), boot retries pulse BLK_RST 10 ms on and 10 ms off; the stop blocks the VCPU with VCPU_DIS and BLK_RST, turns the clock off and soft-resets LMI_UMC then LMI only. A VCPU that never boots is left blocked with its clock off, UVD_STATUS 0 and tiles gated (`BootTimeout`); stop waits that run out refuse with `Busy` (the reference driver ignores them) |
| VCN 4+ ring and doorbell order | Without DPG the doorbell (`VCN_RB1_DB_CTRL` = index << 2 \| EN) is written before the ring, with DPG after it; the ring is disabled (`VCN_RB_ENABLE.RB1_EN`) while both pointers are reset inside the fw_shared `sq` RING_RESET handshake, and the handshake and DPG_HOLD_OFF are cleared after it is enabled; the stop sets DPG_HOLD_OFF first (resolved from the reference driver) |
| VCN 4+ DPG pause and stop per generation | Resolved from the reference driver: 4.0 and 4.0.5 wait for the power-up (state 2) after the acknowledgement, 5.0 does not (its power state field is one bit); the DPG stop unpauses first on 4.0 and 5.0 but not on 4.0.5, and 4.0/4.0.5 wait for state 1 a second time after the ring drained |
| VCN 4.0 RAS in the DPG start | The DPG start of 4.0 with RAS poison support records `VCN_RAS_CNTL` = IH_EN \| PMI_EN \| REARM \| STALL_EN and `UVD_SYS_INT_EN` = RASCNTL_VCPU_VCODEC_EN before VCPU_EN (resolved from the reference driver); 4.0.5 has neither register in its header and 5.0 none in these sequences |
| VCN 4+ MPC MUXA0/MUXB0 | The register companion's VARA/VARB fields are 6 bits wide at 6-bit steps while the value the document and the driver write (0x04030201) places them in 8-bit steps; the unit writes the literal, as on VCN 1.0/2.0 |
| Fences of a resume that lost UVD's sessions, of a drain that timed out, and of a JPEG ring the SMU reset completed | 15.5 and Sequences 5.3 say "force-complete"; the shared layer's contract (3.12) requires an abandoned job to be signalled failed, so the unit signals them `Failed`: the jobs' results are not valid |
| 4.0.3 PSP SOS condition when the SOS program byte is not 1 | Sequences 5.3 gives the 0x0036015F minimum "when its program byte is 1"; the unit puts no SOS condition on the other program bytes |
| VCN 5.3 ring reset | 15.5 lists 4.0, 4.0.5 and 5.0.0; VCN 5.3 shares the 5.0.0 VCN (the catalog's `Vcn50`, it differs only in its JPEG), so the unit restarts its instance the same way. Needs a hardware test |
| Ring and fence memory placement, in-flight limit | The document places no rule on the ring beyond 9.1; the unit allocates rings and fence slots below 4 GiB (every engine's address rule holds there), keeps one fence slot per ring (the last sequence, as the reference driver's fence memory) and at most 64 jobs in flight per ring (`kMaxInFlight`, a driver choice in place of the scheduler's hw_submission count) |
| Ring test after a ring reset | 15.5 says "restart every ring"; the unit runs each ring's 18.6 test before it emits the jobs again (AmdgpuCore 10.10: the tests run after every reset) and leaves a ring whose test fails detached with its jobs failed |

| VCN 4.0.3 / 5.0.x DPG records | Sequences 5.1 lists the records without saying whether 5.0.x take UVD_GFX10_ADDR_CONFIG; the unit records it on 5.0.x (and GFX8 plus GFX10 on 4.0.3), as resolved from the reference driver. The 4.0.3 DPG clock gating follows 7.7 step 3 literally (CGC_CTRL = timing with DYN per MGCG, gates 0, SUVD gate 1, SUVD ctrl 0) (hardware test pending) |
| VCN 4.0.3 / 5.0.x start without DPG | Sequences 5.1 gives only the per-version boot poll delay (10 ms / 100 ms / 1000 ms); the unit follows the VCN 4 form of 7.8 with the 5.1 differences, 100 polls per attempt, ten attempts with 10 ms BLK_RST pulses; 4.0.3's software clock gating uses the VCN 4.0 values (fields at the same places, checked at compile time). The ring is programmed in the order of the DPG start, without the pause |
| VCN 4.0.3 / 5.0.x SRAM image and PSP | An indirect start requires PSP-loaded firmware (the image leaves the firmware window to the PSP) and is loaded as ucode VCN0_RAM for every instance: the AID marker (0xDEADBEEF, value AID on 4.0.3/5.0.1, physical instance on 5.0.2) tells the PSP which AID the records are for (resolved from the reference driver) |
| VCN 4.0.3 / 5.0.x pause failure in the DPG start | Not in the document: when the pause of Sequences 5.1 step 15 is never acknowledged the unit returns PowerTimeout with the firmware running and the ring not started; stop() takes the DPG path |
| RRMT | `vcn_rrmt_enabled` reads `VCN_RRMT_CNTL` bit 8 of instance 0 and refuses an all-ones read. With RRMT on, a register of an instance on AID 1 or later has an absolute byte address outside every DPG window, so its LMA write is refused (RegisterFault) instead of being sent to the wrong offset; whether the hardware expects absolute offsets there needs a hardware test on MI300 |
| VCN 2.5 / 3.0 start without DPG | 7.8 says "the same sequence" as 7.6 for 2.5 and 3.0. Resolved from the reference driver as facts: the VCPU is released by clearing `UVD_RB_ARB_CTRL.VCPU_DIS` and `UVD_VCPU_CNTL.BLK_RST` (no VCPU soft reset), ten attempts of 100 polls 10 ms apart with 10 ms BLK_RST pulses. 2.5: `UVD_POWER_STATUS` state 0 first (anti-hang off, tiles are the SMU's), `UVD_LMI_CTRL` low byte replaced by 8, `UVD_GFX8_ADDR_CONFIG` written twice after the windows, `UVD_LMI_CTRL2` STALL_ARB_UMC cleared after them, no soft-reset register. 3.0: the PGFSM ungate first, `LMI_CTRL2` and the LMI/LMI_UMC soft resets cleared before `UVD_LMI_CTRL` \|= enables, `UVD_GFX10_ADDR_CONFIG` once, `UVD_SCRATCH2` = 0 and fw_shared `rb.wptr` with the decode ring, no encode ring on 3.0.33. Both: the decode ring under the decode ring-reset handshake (BAR, RPTR 0, WPTR = RPTR), each encode ring RPTR = WPTR = its pointer, then base and size, in its own handshake |
| VCN 2.5 / 3.0 clock gating | Resolved from the reference driver: off sets or clears DYN_CLOCK_MODE per MGCG with gate delay 1 and off delay 4, clears `UVD_CGC_GATE` bits 18:0 and MMSCH and waits for 0, clears CTRL modes 29:11 and MMSCH_MODE; sets `UVD_SUVD_CGC_GATE` bits 24:0 except IME on 2.5, every bit except UVD_SC on 3.0 (with `UVD_SUVD_CGC_GATE2` bits 4:0), clears the SUVD modes 9:0 on 2.5, 17:0 except UVD_SC_MODE plus FBC_PCLK/FBC_CCLK on 3.0. On ORs the timing (DYN with MGCG) and the CTRL modes back in (2.5 without MMSCH_MODE) and the same SUVD modes. A gate that never releases refuses the start with PowerTimeout (the driver ignores the wait) |
| VCN 2.5 / 3.0 DPG start | Resolved from the reference driver: no tile gating, `UVD_POWER_STATUS` state 1 then PG_MODE \| PG_EN (2.5 after the start's anti-hang write and busy mark); records CGC (4), VCPU_CNTL with BLK_RST, MASTINT 0, LMI_CTRL 0x00307308, MPC (4), the windows as on VCN 2.0 ending with GFX8 (2.5) or GFX10 (3.0), REG_XX_MASK 0x10, IB_REG_CHECK 0x3, LMI_CTRL2 0, on 2.6 `VCN_RAS_CNTL` 0x1111, `UVD_VCPU_INT_EN` and `UVD_SYS_INT_EN` RASCNTL (always on 2.6, as the driver does), RB_ARB_CTRL 0, VCPU_CNTL without BLK_RST, MASTINT VCPU_EN, and on 3.0 VCPU_CNTL once more (34 / 37 / 35 records); the PSP loads the image for the instance itself; the decode ring as on VCN 2.0 with 3.0 also writing fw_shared `rb` = (0, wptr) |
| VCN 2.5 / 3.0 pause and DPG stop | Resolved from the reference driver: the pause re-programs both encode rings at 0 (base, size, RPTR, WPTR) under the stall, 3.0 (not 3.0.33) then restores `UVD_RBC_RB_RPTR`/`WPTR` from fw_shared `rb`; 2.5's unpause waits for state 1, 3.0's does not; 3.0's DPG stop unpauses first, 2.5's does not. Failures are reported as for VCN 2.0 (the driver ignores them). The decode write pointer in DPG goes to fw_shared `rb.wptr` and `UVD_SCRATCH2` (no valid bit) first on 3.0; 2.5 writes `UVD_RBC_RB_WPTR` only |
| VCN 2.5 / 3.0 stop without DPG | Resolved from the reference driver: as VCN 2.0's (idle, LMI clean, UMC stall and clean, each wait refusing with Busy) then VCPU_DIS, BLK_RST, clock off, on 3.0 LMI_UMC then LMI soft reset, `UVD_STATUS` 0, clock gating on, then 2.5 the anti-hang state (all ones) and 3.0 the PGFSM gate |
| UVD 7 windows | 9.2 describes UVD 5-7 windows as offsets from one BAR; 7.4 puts the firmware window at the PSP TMR, which one BAR cannot reach. Resolved with Sequences 2.1 (and the reference driver's bare-metal `mc_resume`, the same form): each window has its own 64-bit BAR (`CACHE`, `CACHE1`, `CACHE2`), OFFSET0 = 256 >> 3 (driver load) or 0 (PSP), OFFSET1 = 1 << 21, OFFSET2 = 2 << 21, SIZE0 = page_align(ucode + 8) - 256 (9.2). The driver places the heap BAR at buffer + SIZE0, 256 bytes before the page-aligned end of the firmware part; the unit places it at that end (`uvd_layout`'s window 1 offset), so no window overlaps (hardware test pending) |
| UVD 7 address configuration | 7.4 names `UVD_GFX9_ADDR_CONFIG`, which the UVD 7 register header of the companion does not list; the unit writes `GB_ADDR_CONFIG` to the three UDEC address registers the header does list, as the reference driver does |
| UVD 7 start order across instances | Sequences 3 clears PG_MODE and runs `mc_resume` on every instance before the first boots; `AmdVideoUvd7::prepare` / `boot` let the family unit keep that order, `start` does both for one instance |
| UVD 7 boot failure | Not in the document: the VCPU is left in soft reset with its clock off, the UMC unstalled and `UVD_STATUS` 0, no ring enabled (`BootTimeout`) |
| MMSCH UVD 7 `UVD_VCPU_CACHE_OFFSET0` | Sequences 2.1 says the driver addresses it through instance 0's base for every instance, so instance 1's own register is never written; the unit writes each instance's own register (the value the step names), which leaves instance 0's written once (hardware test pending on Vega 20) |
| MMSCH read-modify-write direction | Sequences 1.1 (no source defines it); the unit stores header, data, mask and writes the two VCE 4 entries in the driver's argument order (`VCE_SYS_INT_EN` mask = data = TRAP_EN, `VCE_STATUS` mask JOB_BUSY data ~JOB_BUSY), as the document records them |
| MMSCH firmware window size | The tables size window 0 as page_align(image size + 4) from the firmware header (document); the reference driver passes the firmware file's size there. The caller passes the header's image size |
| MMSCH VF_CTX_VMID width | 7.10 says bits 3:0; the VCN register companion gives the field as bits 4:0 (VCE: 3:0). The hand-off clears the field the version's header defines |
| MMSCH init_status read-back | The reference driver reads the JPEG 4.0 / 4.0.3 / 5.0.x init_status before it waits for the answer; the unit reads it (an acquire load) after the answer, when the MMSCH has written it. A v4+ answer that is neither OK nor INCOMPLETE with no PASS is returned as `Ok` with `accepted` false (the document: logged, the start goes on; the driver's JPEG paths fail it instead), so the family unit decides |
| MMSCH poll budgets | v3 and v4+ "1000 us in 10 us steps" is 100 reads 10 us apart; v1.0 / v2 1000 reads 10 us apart, v1.1 10 reads 100 us apart. All-ones is never taken as an answer. The table stores are ordered before the mailbox write with a full fence; a table in VRAM reached through the BAR also needs the HDP flush, which is the family unit's (NBIO) before it calls the hand-off |
| VCE / UVD-ENC packet facts the companion leaves open | Resolved once from the reference driver and kept in `generate_encode_packets.py` (LOOP_BREAKS, ITEM_OVERRIDES) and `AmdVideoEncodeTasks`: (1) consecutive table items under the same `for` text are not always one loop body: the VCE encode packet has three loops (reference-list modification op/num; marking op/num/idx; base marking op/num) and the auxiliary buffer two (eight offsets, then eight sizes, as part 1 says), while the UVD-ENC context, the slice-header instructions and the VCE encode lists are interleaved per entry; (2) the VCE encode items 47 to 52 are the second L0 reference slot, written with structure/type/frame/POC 0 and offsets 0xffffffff (fields `l0_1_*` with those defaults), not the L0 fields again; (3) the VCE task operations (create 0, destroy 1, config 2 with feedback index 0xffffffff, encode 3) and that `task_info` opens the create, config, encode and destroy tasks, with the configuration packets inside the create task; (4) the create address-mode word 0x01000201 from firmware 52; (5) dual pipe also on the VCE 4 Vegas (radeonsi's rule is "family >= Tonga" minus Stoney, Polaris 11/12, VegaM; part 1 says "VCE 3.x"); (6) the UVD-ENC begin task's per-layer block is {select, RC layer init, select, RC per picture} per layer. None of these could be checked on hardware |
| VCE / UVD-ENC packet values the kernel cannot judge | The builders check what the packets themselves need (non-zero handle and buffers, firmware 40+, alignable sizes, reconstructed and reference indices, preset operation, layer counts, equal bitstream sizes); codec choices (profile, level, rate-control values, slice header template bits) are the caller's, as in the reference driver |
| MMSCH 2.5 harvesting | Sequences 2.4: the 2.5 tables do not check harvesting; `mmsch_build_vcn` builds every instance up to `instances` for 2.5 and skips harvested instances on 3.0 and 4.0, as documented |

## Integration requests

- **LoongArch64 compile flags (cmake / `build-loongarch64`)**: every source compiled with the loongarch64 flags of `build-loongarch64`
  prints `warning: triple-implied ABI conflicts with provided target-abi 'lp64s', using target-abi` (two per source: 58 lines for this unit's 29
  sources). It comes from the toolchain flags (target triple versus `-mabi=lp64s`), not from the unit's code; x86_64,
  aarch64 and riscv64 compile with 0 warnings. The unit does not edit cmake/ or scripts/, so the fix (a triple that implies lp64s, such
  as `loongarch64-unknown-none-softfloat`, or dropping the redundant ABI flag) belongs to the build owner.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/VideoCodec/AMD/VideoCodecs --clean
scripts/driver-unit-check.sh src/Hardware/VideoCodec/AMD/VideoCodecs --test AmdVideoPacketsTest
scripts/driver-unit-check.sh src/Hardware/VideoCodec/AMD/VideoCodecs --test AmdVideoVcn25Test --test AmdVideoVcn403Test
```

Tests: `AmdVideoRegistersTest`, `AmdVideoCatalogTest`, `AmdVideoFirmwareTest`, `AmdVideoMemoryTest`, `AmdVideoPacketsTest`,
`AmdVideoSurfacesTest`, `AmdVideoSharedTest`, `AmdVideoCheckerTest`, `AmdVideoUvdTest`, `AmdVideoVceTest`, `AmdVideoVcnTest`,
`AmdVideoJpegTest`, `AmdVideoDpgTest`, `AmdVideoInterruptTest`, `AmdVideoJpegCoresTest`, `AmdVideoJpeg10RingTest`,
`AmdVideoTestIbsTest`, `AmdVideoVcn4Test`, `AmdVideoUvd7Test`, `AmdVideoMmschTest`, `AmdVideoVcn403Test`, `AmdVideoVcn25Test`,
`AmdVideoRingTest`, `AmdVideoPowerTest`, `AmdVideoResetTest`, `AmdVideoEncodeTasksTest`. The bring-up tests
compare every register write in order with sequences worked out by hand from the document's step lists, and cover firmware and boot
timeouts (with their exact delays), rejected keys and signatures, harvested and failing VCE pipes, refused configurations, a dead
device and a register space too short for the block. The UVD and VCE session tables are the unit's only state shared
between threads (one per engine, taken by every submitting process); each guards its slots with a `kernel::Mutex` held for the whole
check of one IB, and `AmdVideoCheckerTest` drives each from 8 threads (create, decode/encode, destroy, 200 rounds each). fw_shared is
shared with the firmware, not between threads: every field access is a relaxed atomic load or store.

Concurrency check beyond the unit check (TSan), run from the repository root:

```
U=src/Hardware/VideoCodec/AMD/VideoCodecs
g++ -std=c++20 -fsanitize=thread -g -I src tests/AmdVideoCheckerTest.cpp tests/HostThreads.cpp $U/AmdVideoCatalog.cpp \
    $U/AmdVideoMemory.cpp $U/AmdVideoChecker.cpp -pthread -o build/hosttmp/AmdVideoCheckerTsan && build/hosttmp/AmdVideoCheckerTsan
```

The rings, the power manager and the ring reset are shared between submitting threads, the interrupt's thread half and the idle work;
`AmdVideoRingTest`, `AmdVideoPowerTest` and `AmdVideoResetTest` drive them from several threads, and were also run under TSan (no report):

```
U=src/Hardware/VideoCodec/AMD/VideoCodecs
B="$U/AmdVideoCatalog.cpp $U/AmdVideoMemory.cpp $U/AmdVideoShared.cpp $U/AmdVideoEngine.cpp $U/AmdVideoDpg.cpp $U/AmdVideoPackets.cpp \
   $U/AmdVideoJpeg10Ring.cpp $U/AmdVideoVcn.cpp $U/AmdVideoVcn25.cpp $U/AmdVideoRing.cpp"
g++ -std=c++20 -fsanitize=thread -g -I src tests/AmdVideoRingTest.cpp tests/HostThreads.cpp $B -pthread -o build/hosttmp/AmdVideoRingTsan
g++ -std=c++20 -fsanitize=thread -g -I src tests/AmdVideoPowerTest.cpp tests/HostThreads.cpp $B $U/AmdVideoSuspend.cpp $U/AmdVideoPower.cpp \
    -pthread -o build/hosttmp/AmdVideoPowerTsan
g++ -std=c++20 -fsanitize=thread -g -I src tests/AmdVideoResetTest.cpp tests/HostThreads.cpp $B $U/AmdVideoReset.cpp -pthread \
    -o build/hosttmp/AmdVideoResetTsan
```
