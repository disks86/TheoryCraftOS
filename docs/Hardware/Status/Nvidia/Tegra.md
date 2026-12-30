# NVIDIA Tegra graphics (host1x, engines, display, integrated GPUs): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra` (manifest `Driver.unit`, name `NvTegra`, registered as `nv-tegra-host1x`, `nv-tegra-gpu` and `nv-tegra-display`,
namespace `hardware::nv_tegra`, built into the AArch64 kernel only: every Tegra SoC this unit covers is an Arm SoC and is described by a
devicetree) is written from [docs/Hardware/Nvidia/Tegra.md](../../Nvidia/Tegra.md) and its companions. **It has never run on hardware.**
It is in progress (wave 2, third series, implementation pass 6 of at most 6; the first and second series had 6 passes each): what exists today is the host1x core (identification, bring-up, syncpoints and
their interrupts, channels, push buffer, CDMA, both submit sequences, job tracking with timeout recovery, relocations and both software
firewalls, MLOCKs and hang dumps), the Tegra DRM user interface on top of it (GEM objects, the legacy and the new channel and syncpoint
ioctls, format modifiers), and the engines on host1x as its clients (gr2d, gr3d, VIC, NVDEC, NVJPG, NVENC, OFA and NVJPG1: power, the
Falcon image parser and boot, the Tegra264 VIC RISC-V start, the Tegra234 NVDEC boot ROM, stream IDs, gating), tested against register and
engine models written from the document, and (pass 4) the display controllers: the legacy DC of Tegra20-210 and the Tegra186/194
nvdisplay heads with their display hub (power, CRTC, windows, blending, cursor, interrupts, the RGB output), tested against a display
register model, and (pass 5) the HDMI block of Tegra20-124 with its audio, the MIPI pad calibration block and the DPAUX channel, and (pass 6) the DSI controllers of Tegra20-210 and the SOR arithmetic and tables, and (wave 2, pass 1) the SOR output of Tegra124-194 (HDMI with HDMI 2.0 SCDC and audio, DP and eDP with link training), and (wave 2c, pass 1) HDCP 1.x
on the HDMI block and the Tegra210 SOR (KFUSE keys, key load, DDC and AUX authentication, repeaters with the V' check) and LVDS through the
Tegra124/132 SOR, and (wave 2, pass 2) the platform display instance of D15: the host1x instance builds the heads, the hub, the DPAUX blocks,
the SORs and the HDMI block from their devicetree nodes and offers one display (`FramebufferGpu` with `IMonitorSource`) through
`IDriverInstance::display()`, with the EDID read over DPAUX (I2C over AUX) and the modes it lists. RGB, DSI, MIPI, LVDS and HDCP are not built
by it (open gaps below, with their causes). The second series' pass 2 added the IOMMU side (H23): the shared domain with its carveout and
the Tegra186+ per-process memory contexts, on an IOMMU service that is integration request R5. Wave 2 pass 4 added the platform side of the Tegra K1/X1/X2 integrated GPUs (`NvTegraGpu`,
`NvTegraGpuClock`): the 7.7 power sequence with the PMC clamp or the power domain, the PMC_BOOT_0 identification, the GK20A and GM20B GPCPLL
(coefficient search, sliding, direct programming, the GM20B noise-aware mode), the GP10B clock, the voltage model and the on-demand scaling
from the PMU idle counters (G1-G3). Wave 2 pass 5 added its mc, privring and ltc units (`NvTegraGpuUnits`, G5), and pass 6 its instance memory and MMU set-up (`NvTegraGpuMemory`, G4,
on the wave 1 MemoryAndFifo unit, which the manifest `needs`). Wave 2 (second series) pass 1 added the graphics engine (G6): the gr netlist
files (`NvTegraGrNetlist`), the GR arithmetic (`NvTegraGrMath`), GR init, the ZBC tables, the FECS/GPCCS start and the golden context
(`NvTegraGr`), and the GM20B/GP10B secure boot through the Falcon unit with the PMU's ACR protocol (`NvTegraAcrBoot`; the manifest now also
`needs` Falcon). The second series' pass 3 added the GPU device that combines these parts (G7, `NvTegraGpuDevice`, registered as
`nv-tegra-gpu` for `nvidia,gk20a`, `nvidia,gm20b` and `nvidia,gp10b`): the bring-up in the order of 7.7 step 6, the stall interrupt, the
scaling period, suspend and resume, and the shader compiler of each chip's generation (`NvIsaPreVoltaBackend` of the wave 1 ShaderIsa unit,
which the manifest now also `needs`) through `IDriverInstance::shader_backend()`. It offers no 3D device: `IGraphicsDevice.hpp` takes
`float` parameters, which the AArch64 kernel's `-mgeneral-regs-only` cannot compile (open gap and R17). The second series' pass 4 added the Tegra234/264
display through the DCE (D16, `nv-tegra-display` for `nvidia,tegra234-display` and `nvidia,tegra264-display`): the IVC queues
(`NvTegraIvc`), the DCE's HSP mailboxes, boot commands, admin channel and RM RPCs (`NvTegraDce`), and the display instance on top
(`NvTegraDceDisplay`: chip table, power, ICC bandwidth policy, DCE_RM_INIT, the build check, its own RM client, device and subdevice, the CPU's
nvdisplay interrupts, suspend and resume, resets, the refresh-limit request). It offers the DCE's RM to a layer above (`rm_alloc`,
`rm_control`, `rm_free`, events) and no frame buffer of its own (open gap). The second series' pass 5 added the first part of the engines' method sets
behind `IVideoCodecDevice` (E10a): NVDEC MPEG-1/2 decoding (`NvTegraNvdec`: the C5B0 methods, the NVDEC structures and error codes generated
from Tegra.VideoEngines.md, the program on host1x, a session's channel, syncpoint and buffers; `NvTegraVideo`: the decoder on the software
MPEG-2 parser's offload hook and the video codec device the host1x instance offers through `IDriverInstance::video_codec()`). The second series'
pass 6 added VIC composition (E10d, `NvTegraVic`: the VIC 3.0-5.x configuration structures and the CEB6 methods generated from
Tegra.VideoEngines.md, clears, copies, scaled blits, RGB conversion, flips and up to eight layers on every VIC version the document describes,
found with `nv_tegra_vic(instance)`). The third series' pass 1 added VP9 decoding on NVDEC (the VP9 part of E10c, `NvTegraVp9`,
`NvTegraVp9Probs`: the picture setup, the probability table and counter buffer with the host's own compressed-header reading and backward
adaptation, the tile, segmentation-map, motion-vector and filter buffers, on the software VP9 parser's offload hook), and the third series'
pass 2 VC-1 decoding on NVDEC (the VC-1 part of E10c, `NvTegraVc1`: `nvdec_vc1_pic_s` from the software VC-1 parser's sequence and picture
headers, the picture's units with the end-of-sequence code, the history and scratch buffers, skipped pictures, on its offload hook), and the
third series' pass 3 HEVC decoding on NVDEC (the HEVC part of E10c, `NvTegraHevc`: `nvdec_hevc_pic_s` from the software H.265 decoder's
parameter sets, first slice header and reference picture sets, a pool of 16 engine picture indices with grey stand-ins for references the
engine did not decode, the slice NAL units behind start codes, the scaling factors, the tile sizes, the filter buffer partitions and the
co-located motion regions, on the software decoder's `h265::IOffload`), and the third series' pass 4 JPEG decoding on NVJPG (E10f, `NvTegraJpeg`:
the unit's own JPEG marker parser, `nvjpg_drv_pic_param_s` with the per-component Huffman tables as MINCODE/VALPTR and symbols, the quantisers
and the block controls, three pitch-linear output planes, a Motion JPEG `IVideoDecoder` with the CPU decoder behind it, `NvTegraJpegDevice`
found with `nv_tegra_jpeg_device(instance)`; NVJPG encoding is a gap: the document has no encoder structure), and the third series' pass 5
H.264 encoding on NVENC (the H.264 part of E10e, `NvTegraNvenc`: the C5B7 methods, the 14 interface magic values and all 103 `nvenc_drv.h`
structures generated from Tegra.Nvenc.md and Tegra.VideoEngines.md, the unit's own SPS/PPS writer, `nvenc_h264_drv_pic_setup_s` with its
slice, motion-search and mode-decision controls, the interface revision found by probing, constant-QP IDR and P pictures with the CPU encoder
behind them, `NvTegraNvencDevice` found with `nv_tegra_nvenc_device(instance)` and reached through the NVDEC device's `create_encoder`), and the third series' pass 6 HEVC encoding on
NVENC (the HEVC part of E10e, `NvTegraNvencHevc`: `nvenc_h265_drv_pic_setup_s` with its slice, motion, mode-decision and quantiser controls,
the VPS/SPS/PPS through `H265PictureEncoder::write_parameter_sets`, IDR and P pictures with the CPU encoder `H265PictureEncoder` behind them,
on the same device, sessions and interface revision as H.264). AV1 (the rest of E10c, and AV1 encoding: gaps), the other codecs (E10b, VP8 and VP9 encoding on NVENC) and
the Tegra194/234/264 GPUs (G8) are not written yet (checklist below). The DRM device (`NvTegraDrmDevice`, found with `nv_tegra_drm_device(instance)`) is
not yet reachable from a process: wiring it to the render node is an integration request below.

## Checklist

Derived from section 18 of the document and from every other section, in bring-up order. `[x]` done and tested, `[ ]` remaining, `[gap]`
recorded under "Open gaps" with its cause.

### host1x (sections 1, 4.1, 5.1-5.3, 6.4, 7.1, 10, 14.1, 15.1, 16, 17)

- [x] H1 SoC table: compatible -> SoC, host1x revision HW01..HW10, channels, syncpoints, MLOCKs, bases, sync offset, DMA mask, the
      Tegra186 reset quirk, the HW01/02 vblank syncpoint reservation (4.1, 1.1).
- [x] H2 Register layout of every revision (5.1, 5.2) and the stream-ID override tables generated from Tegra.Tables.md (4.1).
- [x] H3 Power: "host1x" clock, "mc" and "host1x" resets (never asserted on Tegra186), runtime suspend and resume order with the 1-2 ms
      wait (7.1, 15.1); every failure undone in reverse order.
- [x] H4 HW08+ VM tables (stream ID 0xff, class ID 0xff, MMIO 0x1); HW06+ stream-ID override table when the hypervisor aperture exists (4.1, 7.1).
- [x] H5 HW01-05 sync init: IP_BUSY_TIMEOUT 0, CTXSW_TIMEOUT_CFG 0xff, USEC_CLK = ceil(rate / 1 MHz) (7.1, 16).
- [x] H6 HW08+ SYNCPT_INTR_DEST spreading over the syncpoint lines (7.1).
- [x] H7 Every threshold interrupt disabled and every status word cleared at init (7.1); `nvidia,channels` / `nvidia,syncpoints` ranges.
- [x] H8 Syncpoints: allocator (0 reserved; 26/27 on HW01/02 until the DCs are reset), read, CPU increment, max tracking, wrap-safe
      comparison, bases, save and restore with CH_APP unassignment and SYNCPT_PROT_EN (6.4, 7.1).
- [x] H9 Threshold interrupts: arm, the fast routine (disable, clear, hand off), the words each line serves, deferred service and
      re-arm, disable; polling when no line is attached (14.1).
- [x] H10 Command words: every opcode of 10.1, host class methods and fields of 5.3 for both revisions' field positions.
- [x] H11 Push buffer: 511 slots plus RESTART(0), pairs and wide pushes, end padding (0x50000000, 0xdead0000), free-space accounting (10.2).
- [x] H12 CDMA: start, flush, stop, freeze (CMDPROC_STOP, DMASTOP, teardown), resume at a GET offset (10.3).
- [x] H13 Submit sequence HW01-HW05: serialisation wait, base load, class, gathers, waits HW01 and HW02+ (10.4, 10.5).
- [x] H14 Submit sequence HW06+: pre-fences, MLOCK, stream-ID switch, condition-4 increments with their waits, wide gathers (10.6).
- [x] H15 Per-job channel set-up: SMMU_STREAMID, gather filter (CH_KERNEL_FILTER_GBUFFER or CHANNELCTRL), SYNCPT_CH_APP (7.1 step 8, 10.6).
- [x] H16 Job tracking by syncpoint end value, fences per channel, push-buffer slots released as jobs complete.
- [x] H17 Timeout recovery: late completion, freeze, HW08+ MLOCK release, legacy syncpoint recovery, CHANNEL_SUBMIT cancellation with
      RESTART_W (wide chips) or 0x1bad0000 slots, syncpoint lock, resume at the restart point (10.3). The late-completion branch (the job
      finishes between the last update and CMDPROC_STOP) is written but no test reaches it: the model cannot finish a job inside that window.
- [x] H18 Relocations (shift, sector-layout bit 39), gather size limits (16383 words per gather, overflow, at least one gather) (10.8).
- [x] H19 host1x firewall: opcode set, class check, address registers of gr2d, gr3d and host 0x2b, relocations at exactly that word with
      shift 0, in order (10.7, 11.1, 11.2).
- [x] H20 Tegra DRM firewall: SETPYLD and wide forms, IMM to address registers refused, address values inside the job's mappings (10.7).
- [x] H21 Registration (`nvidia,tegra{20,30,114,124,132,210,186,194,234,264}-host1x`), instance start/stop/suspend/resume, status text.
- [x] H22 Channel and syncpoint user interface: CHANNEL_OPEN/CLOSE/MAP/UNMAP/SUBMIT, SYNCPOINT_ALLOCATE/FREE/WAIT and the legacy ioctls
      with their exact structure layouts parsed from untrusted bytes (17.1, 17.2), engine versions per SoC (1.1).
- [x] H23 IOMMU domain shared by the clients; top 64 MiB carveout with an IOVA allocator; per-process memory contexts (context devices,
      stream IDs from `iommu-map`) on Tegra186+ (9.1). Wave 2 (second series) pass 2: `NvTegraIommu` on the IOMMU service of R5
      (`INvTegraIommu`/`INvTegraIommuDomain`, set with `set_nv_tegra_iommu`): IOVA ranges at the domain's page size (rounding, alignment, a
      refused map undone), the usable range (aperture cut to the host1x DMA mask), the shared domain with the top 64 MiB as carveout and counted
      attaches by `iommus` master, the `iommu-map` parser, the context-device pool (one context per process, shared by its files; a fresh domain
      per owner; EBUSY when every device is held by another process). Wired: GEM objects mapped into the shared domain for their lifetime;
      clients attached to it (engines by their `iommus`, the display head) see buffers there, others bus addresses; the engines' firmware and
      the output LUT in the carveout, the scanout buffer with the GEM objects; on Tegra186+ CHANNEL_OPEN of an engine that isolates (VIC with
      stream IDs and suitable firmware, 7.5) takes the process's context, CHANNEL_MAP maps into its domain with the flags' access, and the job's
      SETSTRMID carries its stream ID (10.6); mappings and contexts are held by jobs in flight. The host1x instance builds all of it from the
      bus (provider: host1x's `iommus`, else the first client's) and names it in its status (`, IOMMU with 3 memory contexts`). Test:
      NvTegraIommuTest (with `tests/FakeNvTegraSmmu.hpp`).
- [x] H24 MLOCK timeout programming on Tegra186 (channel INTRMASK 0x80, MLOCK_TIMEOUT 0x88) and the HW01-04 MLOCK/MLOCK_OWNER
      registers (5.2).
- [x] H25 FIFO peek debug registers (CFPEEK / CMDFIFO_PEEK) for hang dumps (5.2).

### Engines on host1x (sections 4.3, 7.4, 7.5, 8, 11, 13)

- [x] E1 gr2d client: clock, "mc" then "2d" reset, suspend asserting only "mc" (gr2d reset hang quirk), classes 0x51/0x52 (7.4, 16).
- [x] E2 gr3d client: clocks, resets ("mc2", "3d2" on Tegra30), power domains "3d0"/"3d1", suspend with the 10-20 us wait (7.4).
- [x] E3 Falcon image parser (bin header, OS header, VIC FCE words, RISC-V descriptor) with truncation and bit-flip tests (8.2).
- [x] E4 Falcon boot (scrub poll, DMA of data and code in 256-byte steps, IRQMSET/IRQDEST, ITFEN, BOOTVEC,
      STARTCPU, idle wait) and method calls (6.5, 8.3), in the unit (`NvTegraFalcon`): the Falcon unit's `NvFalcon` follows the discrete
      GPUs' sequence (HWCFG probe, an IDLE wait per chunk, ctxdma 0, 2 s timeouts), not 8.3.
- [x] E5 VIC: power sequence, TRANSCFG and THI stream IDs (Tegra186+), VIC_CG, FCE upload, context isolation rule (7.5, 13).
- [x] E6 NVDEC (Falcon) and NVJPG power and boot; NVDEC Tegra234 RISC-V boot-ROM path from the carveout descriptors (7.5, 8.4).
- [x] E7 Tegra264 VIC RISC-V direct start (8.4).
- [x] E8 Engine power and clock gating, activity monitor registers; NVDEC Tegra234 PG/CG list; OFA safety RAM init (5.8). The activity
      monitor WEIGHT is an open gap (below).
- [x] E9 NVENC, OFA and NVJPG1 Falcon boot as nv-oot does (13).
- [x] E10a NVDEC MPEG-1/2 decoding behind `IVideoCodecDevice` (Tegra.VideoEngines.md 2.1, 2.4, 3, 5): the method, structure and error tables
      generated by `generate_video_tables.py` (75 methods, 49 structures, 192 error codes), the three-word method program ending in EXECUTE
      with AWAKEN and an OP_DONE increment, `nvdec_mpeg2_pic_s` from the parsed sequence and picture, pitch-linear NV12 surfaces kept per
      reference slot, the slice buffer with its offsets and termination, `nvdec_status_s`, timeouts through the channel's recovery (the locked
      syncpoint is replaced), sessions (at most 8) that give their hardware back when the device is shut down under them. The decoder is the
      software `Mpeg2Decoder` with an `mpeg2::IOffload` (its parser and frame order; the pictures from NVDEC); a sequence the engine cannot take
      (4:2:2/4:4:4, above 4096x4096) is decoded on the CPU and counted. The host1x instance starts it for its first NVDEC engine and offers it
      through `video_codec()` and `nv_tegra_video_device(instance)`. Facts the document leaves open are gaps below ("NVDEC MPEG-2 details").
- [ ] E10b NVDEC H.264, VP8 and MPEG-4 (`nvdec_h264_pic_s` with the MB history and co-located buffers, `nvdec_vp8_pic_s`, `nvdec_mpeg4_pic_s`):
      the software H.264, VP8 and MPEG-4 decoders have no offload hook to hang them on (integration request R21); the picture structures
      are generated, the per-codec buffers and the glue are not written.
- [ ] E10c NVDEC HEVC, VP9, VC-1 and AV1.
  - [x] VP9 (Tegra.VideoEngines.md 2.4, the C5B0 VP9 methods, `nvdec_vp9_pic_s`, `nvdec_vp9EntropyProbs_t`, `nvdec_vp9EntropyCounts_t`):
        `NvTegraVp9Decoder` on the software `Vp9Decoder`'s `vp9::IOffload` (its superframes, frame headers, reference slots, show-existing
        frames and output order; the pictures from NVDEC). Per frame: the unit's own uncompressed-header parse for what `OffloadFrame` does
        not carry (the coded `frame_context_idx`, `reset_frame_context`, the loop filter delta updates), the frame contexts kept and reset as
        `setup_past_independence` does (key, error-resilient or reset 3: all four; reset 2: the coded one), the compressed header read on the
        host (transform mode, probability deltas, reference mode and compound references), the probability table written, the tile size table
        from the tile markers, `nvdec_vp9_pic_s` field by field (sizes and strides of the frame and its three references, the previous-frame
        flags, quantizers, lossless, segmentation, loop filter deltas, tiles, `Vp9FltAboveOffset`, the v1 bit depth), pitch-linear NV12
        surfaces kept per reference slot (missing references counted and replaced by the frame's own surface), the segmentation-map and
        motion-vector buffers in read/write pairs, the filter buffer, then the counts read back and the backward adaptation (coefficients;
        modes and motion vectors on inter frames) when neither error-resilient nor frame-parallel, and the context saved when refreshed.
        Profile 0 (8-bit 4:2:0) up to 4096x4096 goes to NVDEC; other profiles and larger frames are decoded on the CPU and counted. The video
        device offers VP9 (`info().decode_codecs`). The layouts and conventions the document leaves open are gaps ("NVDEC VP9 details").
  - [x] VC-1 (Tegra.VideoEngines.md 2.4, the C5B0 methods, `nvdec_vc1_pic_s`, the vc1_* enumerations): `NvTegraVc1Decoder` on the software
        `Vc1Decoder`'s `vc1::IOffload` (its sequence, entry point and picture headers, anchors, intensity compensation chain and output
        order; the pictures from NVDEC). Per picture: `nvdec_vc1_pic_s` field by field (the sequence and entry point flags, PTYPE with
        PTYPE_SKIPPED, PQINDEX/HALFQP/PQUANTIZER, the VOPDQUANT syntax with PQDIFF/ABSPQ and DQSBEDGE/DQDBEDGE told apart by the profile,
        MVMODE/MVMODE2 in `vc1_mvmode_e`, the forward reference's LUMSCALE/LUMSHIFT, the VLC table selectors, TTMBF/TTFRM as coded, BFRACTION,
        CONDOVER, POSTPROC, the sizes and pitches; every interlaced field 0), the units as they are in the stream (an Advanced profile frame given
        without its start code gets one) with one offset per unit and one for the end, the end-of-sequence code twice behind an Advanced
        profile picture (also in `eos`), the history and scratch buffers kept for the session, the surfaces as for MPEG-2 (an I or BI picture
        names its own throughout). A skipped picture is no job: the repeated anchor's surface is copied. Simple, Main and Advanced profile
        progressive streams up to 4096x4096 go to NVDEC (range mapping too: the CPU decoder maps the output from the engine's reconstruction);
        interlaced and range-reduced streams are decoded on the CPU and counted. The video device offers VC-1. The conventions the document
        leaves open are gaps ("NVDEC VC-1 details").
  - [x] HEVC (Tegra.VideoEngines.md 2.4, the C5B0 HEVC methods, `nvdec_hevc_pic_s` with `nvdec_hevc_main10_444_ext_s`, v1 and v3):
        `NvTegraHevcDecoder` on the software `H265Decoder`'s `h265::IOffload` (its parameter sets, slice headers, picture order counts,
        reference picture sets, decoded picture buffer, output order and decoded picture hash check; the pictures from NVDEC), one job per
        picture in frame kick mode. Per picture: `nvdec_hevc_pic_s` field by field (every SPS and PPS field of the structure, `pps_beta_offset`
        and `pps_tc_offset` as the offsets (div2 x 2), the tile counts, `num_ref_frames`, `longtermflag` (bit 15 - index), `RefDiffPicOrderCnts`
        by engine index (a difference beyond 16 bits refuses the picture), `initreflistidxl0/l1` as RefPicListTemp0/1 of H.265 8.3.4 repeated
        to 16 entries, `IDR_picture_flag`, `RAP_picture_flag`, `curr_pic_idx`, the DXVA fields (`log2_max_pic_order_cnt_lsb_minus4`,
        `num_short_term_ref_pic_sets`, `num_long_term_ref_pics_sps`, `long_term_ref_pics_present_flag`, `num_delta_pocs_of_rps_idx`,
        `num_bits_short_term_ref_pics_in_slice`), `framestride`, `colMvBuffersize`, the filter partitions `HevcSaoBufferOffset`,
        `HevcBsdCtrlOffset`, `HevcFltAboveOffset`, `HevcSaoAboveOffset`, `HevcSliceEdgeOffset`, `sw_start_code_e` 1, the range extension
        fields at their no-tool values); 16 engine picture indices (a reference keeps the index the engine decoded it into, the current
        picture takes a free one; a reference the engine did not decode gets its own index with a mid-grey surface and zero motion, counted;
        more than 15 references refuse the picture); the slice NAL units behind `00 00 01` with one offset per unit and one for the end; the
        scaling factors (SPS or PPS list) and the tile table; one co-located motion buffer of 16 regions (SET_COLOC_DATA_OFFSET); the filter
        buffer and HEVC_SET_SAO_BUFFER_OFFSET at its SAO partition; SET_PICTURE_LUMA/CHROMA_OFFSET0-15 by index (an index holding no
        picture names the current one). 8-bit 4:2:0 sequences without range extension tools, 48 to 4096 samples wide and up to 4096 high,
        go to NVDEC; Main 10, the range extension profiles and other sizes are decoded on the CPU and counted once per run of such pictures.
        The video device offers HEVC. Test: NvTegraHevcTest (24 stream runs on the engine, every decoded picture hash SEI matching; long-term
        references from `tests/data/NvTegra/hevc_longterm.h265`; no test stream has tiles, so the tile table is checked by unit tests and by
        the stand-in on untiled pictures only). The conventions the document leaves open are gaps ("NVDEC HEVC details").
  - [ ] AV1: `nvdec_av1_pic_s` and its film-grain and tile structures are in the document, but the C5B0 table gives no AV1 application id, no
        AV1 codec type and no AV1 buffer methods, so the engine cannot be told it is decoding AV1 from the document alone (gap "NVDEC AV1"); AV1
        stays with the software decoder.
- [x] E10d VIC composition (Tegra.VideoEngines.md 2.3, the CEB6 table, 4): `generate_vic_tables.py` writes `NvTegraVicTables.hpp` (48 CEB6
      methods with their fields, 17 enumerations, the 84 structures of VIC 3.0, 4.0, 4.1, 4.2 and 5.x); `NvTegraVic` picks the version by SoC
      (Tegra124/132 3.0, Tegra210 4.0, Tegra186 4.1, Tegra194/234 4.2, Tegra264 5.x), shapes images (stride rounded to 256 pixels, block-linear
      rows to 8 << h), checks a job (images against their memory, rectangles, layer count, formats), writes the configuration of each version
      (4.x OutputConfig/OutputSurfaceConfig and the slots' SlotConfig/SlotSurfaceConfig with the 8- or 10-bit alpha widths; 3.0's
      SurfaceList0, Blending0, FetchControl0, surface 0, identity colour conversion and opaque blending; 5.x OutConfig with 0.16 colours), and
      sends the 2.3 program (APPLICATION_ID, CONTROL_PARAMS, CONFIG_STRUCT, OUTPUT_SURFACE, the slots' surface methods at 0x400 or
      0x1200 + 0x60 s, EXECUTE with AWAKEN, OP_DONE; on 5.x SET_STATUS_OFFSET and vic_status_s read back) on a session of its own (the NVDEC
      session generalized: setup size and status method per engine). Single-plane formats (A8, L8, R8, the eight 32-bit RGB orders), pitch and
      block linear (16Bx2, h 0-5), opaque layers in slot order (1 on 3.0/4.0, 8 on 4.1/4.2, none on 5.x: Unsupported), clears, copies, scaled
      blits, RGB order conversion, both flips. The host1x instance starts it for its VIC engine (`nv_tegra_vic(instance)`, the status names
      the version). Colour matrices, alpha blending, YUV surfaces, de-interlacing and the filter structure are open gaps ("VIC composition").
- [x] E10f NVJPG decode (Tegra.VideoEngines.md 2.5, the E7D0 table and section 6): `generate_jpeg_tables.py` writes `NvTegraJpegTables.hpp`
      (18 E7D0 methods with their fields, 22 error codes, the 12 structures of section 6). `nvjpg_parse` follows the markers of one file (DQT
      8- and 16-bit, DHT with the code space checked, DRI, SOF, SOS, fill bytes, a missing EOI) and gives the engine sequential Huffman 8-bit
      pictures of one component, or three in one interleaved scan sampled 4:2:0, 4:2:2, 4:2:2 vertical or 4:4:4, up to 16384x16384, with
      8-bit quantisers and tables of at most 12 DC and 162 AC symbols; a file without DHT takes the T.81 K.3 tables; progressive, arithmetic,
      12-bit, multi-scan, DNL, other samplings and 16-bit quantisers go to the CPU; broken headers are Invalid. `nvjpg_picture_setup` fills
      `nvjpg_drv_pic_param_s` (PDMA picture and packet info, strides, the entropy-coded data's offset and size, the frame size and parameters,
      a block control per component, MINCODE/VALPTR per code length and the symbols per component slot, the output info, the quantisers of the
      four slots); the job is SET_APPLICATION_ID 1, SET_CONTROL_PARAMS GPTIMER_ON, SET_IN_DRV_PIC_SETUP, SET_BITSTREAM (the whole file),
      SET_CUR_PIC and the two chroma planes (colour only), SET_PICTURE_INDEX, SET_OUT_STATUS, EXECUTE with AWAKEN, on the NVDEC session layer
      (setup 2880 bytes, status `nvjpg_dec_status`). `NvTegraJpegDecoder` reads the planes back and averages the chroma to 4:2:0; a file the
      engine is not given, a failed job (memory, timeout) or an error status goes to the CPU `JpegDecoder` (a damaged picture the CPU cannot
      decode either keeps the engine's concealed one). `NvTegraJpegDevice` (Motion JPEG decode) is started for the instance's NVJPG engine.
      Test: NvTegraJpegTest (8 files from `make_jpeg_test_data.py`, every truncation and header bit flip, every refusal, the setup at literal
      offsets, decoding on Tegra210 and Tegra234 through the stand-in compared with the CPU decoder, every failure path) and
      NvTegraEngineRegistrationTest. The conventions the document leaves open are gaps ("NVJPG decode details").
  - [gap] NVJPG encode: the document's `nvjpg_drv_pic_param_s` has no encoder part (gap "NVJPG encode"); `create_encoder` refuses.
- [ ] E10e NVENC encoding (Tegra.Nvenc.md) behind `IVideoCodecDevice::create_encoder`: H.264 and HEVC done; VP8 and VP9 not written
      (see the VP8/VP9 item below); AV1 a gap.
  - [x] H.264 (third series, pass 5): `generate_nvenc_tables.py` writes `NvTegraNvencTables.hpp` (the 84 C5B7 methods and 22 class codes of
        Tegra.VideoEngines.md, the 30 driver error codes, the 14 magic values and the 103 structures of Tegra.Nvenc.md with every bit field,
        array stride and nested structure). `NvTegraNvenc`: the SPS (High, level from Table A-1 by frame size, rate and macroblock rate, frame
        cropping, VUI with the signal range, timing and bitstream restriction) and PPS (CABAC, 8x8 transform) written by the unit itself with
        emulation prevention; `nvenc_h264_drv_pic_setup_s` (magic, the three surface configurations, SPS/PPS data, constant-QP rate control,
        the picture control with its reference list, the slice, ME, MD and quant controls behind it in the setup buffer); the program
        (SET_APPLICATION_ID H264, SET_CONTROL_PARAMS, the current picture, the reference and reconstruction surfaces, the bitstream, history and
        persistent rate-control buffers, the status) on the NVDEC session layer; the status (`nvenc_h264_stats_s`) checked for error codes, a
        magic mismatch and an output that is not inside the buffer. `NvTegraNvencRevision` finds which of the 14 interface revisions the
        firmware takes by encoding one grey IDR picture with each magic, once per device and safe from several threads at once.
        `NvTegraNvencH264Encoder` (`IVideoEncoder`): BGRA, I420 and NV12 input of even size up to 4096x4096, IDR every key-frame interval
        (or on request), P pictures with one reference, the quality setting mapped to a QP, headers in front of every IDR picture; a picture
        the engine fails or refuses is coded by `H264PictureEncoder` with the same parameters into the same reference, so the stream stays
        whole. `NvTegraNvencDevice` is started by the host1x instance on its NVENC (or NVENC1) engine, named in the status, found with
        `nv_tegra_nvenc_device(instance)`, and set as the NVDEC device's encoder, so `video_codec()->create_encoder()` reaches it.
        Test: NvTegraNvencTest against `tests/FakeNvTegraNvenc.hpp` (tables at literal offsets; levels; the headers parsed bit by bit, emulation
        prevention, every too-small buffer; the setup at literal offsets for IDR and P; streams of Tegra210 and Tegra234 decoded by the
        software H.264 decoder and matched with the engine's reconstruction; the revision probe for every outcome, a hung probe and six
        threads; refusals, power, channels and the session limit, every allocation failing, engine hangs and every error status falling back
        to the CPU) and NvTegraEngineRegistrationTest. The conventions the document leaves open are gaps ("NVENC H.264 details").
  - [x] HEVC (third series, pass 6): `NvTegraNvencHevc`. The sequence (`nvenc_h265_sequence`): even visible sizes up to 4096x4096, the coded
        size rounded to 8 and at least 16x16, 32x32 coding tree blocks, the Main-tier level of H.265 Table A.8 from MaxLumaPs, the side limit
        sqrt(8 x MaxLumaPs) and MaxLumaSr; the VPS/SPS/PPS from `H265PictureEncoder::write_parameter_sets` (Main, 8-bit 4:2:0, CU 8-32, TU 4-32
        with one level of hierarchy, no AMP/SAO/PCM/temporal MVP, POC LSB 8 bits, conformance window to the visible size).
        `nvenc_h265_picture_setup` fills `nvenc_h265_drv_pic_setup_s` field by field (magic, the three surface configurations, `sps_data` and
        `pps_data` saying what those parameter sets say, CONSTQP rate control, the picture control: l0 / `temp_dist_l0` / `poc_entry_l0`,
        `pic_output_flag`, `pic_order_cnt_lsb`, the control offsets, the buffer sizes and `bitstream_start_pos`, `pic_type`, `ref_pic_flag`,
        `ceil_log2_pic_size_in_ctbs`, the explicit short-term set of the slice header (`nvenc_h265_strps_s`: one negative picture at delta 1,
        used), `NumPocTotalCurr`, four-byte start codes, `nal_unit_type` IDR_W_RADL or TRAIL_R, `nuh_temporal_id_plus1` 1), then the slice
        control (all CTBs, the QP, `slice_type` in H.265 order, intra forced on IDR, the reference count override on P), a zero motion control,
        the mode-decision control (every intra mode and TU size, symmetric partitions only, P skip on P pictures) and a zero quantiser control
        in one 1424-byte setup buffer (the device's link now allocates that). The program: SET_APPLICATION_ID NVENC_H265, SET_CONTROL_PARAMS
        CODEC_TYPE 7 with CONSTQP, the surfaces and buffers as for H.264; `nvenc_h265_read_status` reads `nvenc_h265_pic_stat_s` (the coding
        unit counts of every size summed). `NvTegraNvencHevcEncoder` (`IVideoEncoder`): BGRA, I420 and NV12 input, the surface padded to whole
        CTBs, IDR every key-frame interval, P pictures referring to the picture before, the quality's QP (P two above I), parameter sets in front
        of every IDR picture; a picture the engine fails, refuses or describes wrongly is coded by `H265PictureEncoder` from the same surfaces
        (16-bit planes) with the same POC, reference and QP into the same reconstruction surface. It probes the interface revision with HEVC
        pictures when it is the device's first encoder and shares the result with the H.264 encoders. The device offers H.264 and HEVC
        (`info().encode_codecs`, the status names "H.264 and HEVC encode"). Test: NvTegraNvencHevcTest against the HEVC part of
        `tests/FakeNvTegraNvenc.hpp` (the structures at offsets typed from the document; the levels; the sequence and its parameter sets; the
        setup of IDR and P pictures at literal offsets and every refusal; the status; streams of five sizes and three input formats on Tegra210
        and Tegra234 decoded by the CPU H.265 decoder, every picture equal to the engine's reconstruction; the probe and its sharing with H.264;
        hung jobs, engine errors, a status describing too much and a full buffer, each coded by the CPU with the next engine picture still
        matching; every allocation failing; the device shut down under an encoder; power and the session limit across both codecs), and
        NvTegraNvencTest and NvTegraEngineRegistrationTest. The conventions the document leaves open are gaps ("NVENC HEVC details").
  - [ ] VP8 and VP9 (independent review after the third series' pass 6): not written. C5B7's SET_APPLICATION_ID has NVENC_VP8 (2) and
        NVENC_VP9 (4), and Tegra.Nvenc.md gives `nvenc_vp8_drv_pic_setup_s` (512 bytes) with its surface, sequence, picture, mode-decision,
        motion, quant, picture-control and rate-control structures, `nvenc_vp8_stat_data_s`, `nvenc_vp8_token_data_s` and
        `nvenc_vp8_prob_state_s`, and for VP9 `nvenc_vp9_pic_control_s`, `nvenc_vp9_tile_control_s`, `nvenc_vp9_rc_s`, the filter/quant/mode
        DMA configurations and `nvenc_vp9_pic_stat_s` (no VP9 `drv_pic_setup` wrapper: how the VP9 pieces are laid out in the setup buffer is a
        convention to choose and record, as for HEVC). These are implementable to the same level as H.264 and HEVC (structures generated already,
        a CPU fallback encoder needed for engine failures) and the unit is incomplete until they exist or are recorded with a real cause.
  - [gap] AV1: C5B7's SET_APPLICATION_ID names H264 (1), VP8 (2), H265 (3), VP9 (4), RC (5) and OFS (6) and SET_CONTROL_PARAMS' CODEC_TYPE
        only H264, so the class gives no way to select AV1, although Tegra.Nvenc.md does give the AV1 structures (`nvenc_av1_drv_pic_setup_s`,
        768 bytes, and its parts). Without an application id there is nothing to start an AV1 job with (gap "NVENC AV1").

### Display (sections 4.2, 5.4-5.7, 6.1-6.3, 6.6, 7.2, 7.3, 7.6, 9.2, 9.3, 12, 14.2, 15.6)

- [x] D1 Display register constants generated from Tegra.DisplayRegisters.md; per-chip feature and format tables from Tegra.Tables.md.
- [x] D2 DC power: power partition sequence (Tegra114-210), coupled DCs on Tegra20, clock and reset (7.2).
- [x] D3 CRTC enable/disable: vsync syncpoint, interrupt set-up values, memory priority, background, clock divider, timings, interlace,
      display command, pin power, commit (6.1, 7.2).
- [x] D4 Legacy windows: formats, byte swap, DDA scaling and filters (filter quirks), tiling and block linear, addresses (12.1, 12.2, 9.2, 9.3).
- [x] D5 Blending, legacy and new (12.3); cursor (12.5).
- [x] D6 Display hub (Tegra186/194): clocks and resets, window group use counts, ownership, window set-up, scaler coefficients,
      hub commit, nvdisplay window programming (CROPPED_POINT and scaler-tap quirks), output LUT (6.2, 7.3, 12.4).
- [x] D7 DC interrupts: status, vblank on/off through INT_MASK, underflow counting (14.2).
- [x] D8 Output selection and clocks (12.6); RGB pin tables (12.7). The outputs' enable bits (DISP_WIN_OPTIONS, SOR_CONTROL) are
      the head's `set_output_bits`/`set_sor_protocol`, for the output units D9-D13; clock reparenting is an open gap (below).
- [x] D9 HDMI block (Tegra20-124): TMDS tables, N/CTS, infoframes, audio through the HDA scratch with the corrected rate decode (12.8, 12.10, 14.2).
- [x] D10 MIPI pad calibration (5.7, 7.6).
- [x] D11 DSI: D-PHY timing, packet sequences, video and command mode, host transfers with generic read responses, RGB666 table, ganged
      mode, bootloader-enabled quirk, clock (12.9, 16).
- [x] D12 DPAUX: transfers and pad mux (12.12).
- [x] D13 SOR: state updates, power-up/-down (with the power-down tail), HDMI 2.0 with SCDC, DP/eDP link configure, lane sequencer with
      timeouts, precharge, termination calibration, training with rate fallback and the AUX read interval, TU and watermark (downstream
      formula), PWM, audio (6.3, 12.11, 16). The arithmetic and tables in pass 6 (`NvTegraSorMath`, NvTegraSorMathTest); the output
      object `NvTegraSor` in wave 2 pass 1 (NvTegraSorTest against `tests/FakeNvTegraSor.hpp`): per-SoC constants and moved registers,
      init order, HDMI enable steps 2-35 with the production row, crossbar, reference clock, head state and the head's SOR bits, HDMI 2.0
      SCDC with the 5 s recheck, HDA audio through the codec scratch interrupt, the DP/eDP enable steps 1-20 (probe, eDP revision and rate
      table, link choice, termination calibration, lane sequencer, precharge, training with the sink's adjust requests, post cursor,
      rate fallback, TU), CSTM, PWM, CRC, the pad clock mux, both disables with the power-down tail, suspend and resume. The SOR is not
      yet built from the devicetree (D15).
- [x] D14 HDCP 1.x on the HDMI block and the Tegra124/210 SOR (12.13); LVDS through the Tegra124 SOR (12.14). Wave 2c pass 1: register
      columns and SOR_LVDS fields generated from 12.13/12.14 (`generate_hdcp_registers.py` -> `NvTegraHdcpRegisters.hpp`); `NvTegraKfuse`
      (power, AUTOINC, 50 polls of DONE, CRCPASS, 144 words, keys wiped on failure); `NvTegraHdcp`: key load (LOCAL_KEYS, reload trigger,
      PKEY_LOADED, SKEY_INDEX, KEY_DEBUG0, 36 WRITE16 groups with AUTOINC), RUN/AN_VALID/SROM_ERR, Aksv/Bksv validity (20 bits), An/Aksv/Ainfo
      over DDC, BKSV with REPEATER, R0_VALID, three R0 tries, CRYPT_ENABLED (+ONEONE for 1.1), repeaters (READY within 5 s, BSTATUS topology
      limits, KSV FIFO, V' through SHA-1 with M0 from READ_M), the revocation list, the S' read, the DP sequence over AUX (Bcaps, R0', Bstatus),
      the Ri / Bstatus re-check every 1.5 s and the retry 1 s after a failure; links for `NvTegraHdmi` and `NvTegraSor` (NvTegraHdcpTest,
      NvTegraHdcpThreadsTest). `NvTegraSor::enable_lvds` (steps 1-14, 18/24-bit, the disable, suspend and resume; NvTegraSorTest). Per 5.5 only
      Tegra210 "sor1" among the SORs does HDCP (the Tegra124 and Tegra210 "sor" rows say no); DP repeaters are an open gap below.
- [x] D15 The display offered upward (`FramebufferGpu`/`IMonitorSource`) through a platform display instance. Wave 2 pass 2:
      `NvTegraDisplay` (built by the host1x instance in `start()`, after the engines; its failure is not fatal) takes the `-dc` nodes as heads
      (the pipe from `nvidia,head`, else the node's place among the DC nodes; Tegra20 DC1 coupled to DC0), the `-display` node as the
      Tegra186/194 hub (every head added to it), the `-dpaux` nodes (started on demand through the SOR's `nvidia,dpaux` phandle), the `-sor`
      and `-sor1` nodes (`nvidia,interface`, `nvidia,xbar-cfg`, the `nvidia,panel` supply) and the `-hdmi` node. Each head gets a vsync syncpoint
      of its own (CONT_SYNCPT_VSYNC / the nvdisplay word, 7.2 step 3); after a power-get/put cycle of every head (the DC reset) the HW01/02
      vblank syncpoints 26 and 27 are given back to the allocator (6.4, H8). `NvTegraEdid` decodes the EDID (DTDs, CTA HDMI VSDB and HF-VSDB
      with SCDC and the TMDS limit, colour depth, the ELD of HDA 7.3.3.34.1 through `EdidAudio`), with the 640x480 fail-safe mode for external
      connectors; `NvTegraAuxBridge` reads it as I2C over AUX through `NvTegraDpaux` (MOT, 16-byte pieces, DEFER retries, the address-only stop)
      and is the SOR's `INvTegraSorAux` (pad mode AUX, power down). `NvTegraDisplayOutput` puts the SOR (DP, eDP, HDMI) and the HDMI block behind
      one output interface (detect, EDID, mode limits: DP link capacity, the sink's TMDS limit, SCDC above 340 MHz). `NvTegraDisplayDevice` is the
      `FramebufferGpu`/`IMonitorSource` on the first head: connectors eDP first, then DP, then HDMI; the preferred mode shown at start; every mode
      change allocates the new framebuffer first, takes the window, output and head down, brings them up in the new mode and on failure shows the
      previous one again; the nvdisplay output LUT (1025 entries from `kDefaultOutputLut`); present() cleans the dirty rows and runs the connector
      service (poll, hot plug) every 100 ms; suspend, resume, shutdown. The instance's status ends in `; display: 2 heads, connectors: DP-1
      HDMI-1, showing DP-1` (`nv_tegra_display(instance)` for the object). Tests: NvTegraEdidTest, NvTegraDisplayDeviceTest,
      NvTegraDisplayThreadsTest, NvTegraDisplayTest. Not built by it, each an open gap below with its cause: RGB panels, DSI and the MIPI
      calibration (panel timings), LVDS (panel timings), HDCP (no upper interface asks for it), HDMI hot plug and DDC (no I2C or GPIO service).
- [x] D16 Tegra234/264 display through the DCE (Tegra.Display234.md section 12). Second series, pass 4. `NvTegraIvc` (5.8): queue
      shapes, the three-way handshake (SYNC/ACK/EST), counters and positions, frames with a 4-byte length, cache maintenance per line,
      every corrupt counter, length and state refused. `NvTegraDce` (5.1-5.8, 6.1-6.3): the Tegra234 and Tegra264 HSP layouts (generated
      offsets checked against the document's rows), receive interrupts on mailboxes 0, 2, 4, 7 through IE(1) (the routine only disarms
      and signals; everything else runs in thread context), the SS0 boot wait with the READY interrupt, one 64 KiB queue region (admin
      4 x 2048, RM 1 x 4096, notify 4 x 4096), the boot commands VERSION, SET_SID, AST_LENGTH, AST_IOVA, SET_ADDR read and write,
      GET_FSIZE, SET_NFRAMES, SET_FSIZE, CHANNEL_INIT, LOCK (values over 20 bits high part first), the admin channel handshake, admin
      VERSION, IPC_CREATE and handshake of the RM and notify channels, the 512 KiB log buffer with SET_LOGGING, RM_BOOTSTRAP; the 10 s
      limit on every wait; each buffer mapped 1:1 in the DCE's IOMMU domain when there is one. RM RPCs with the v03_00 header (sequence
      numbers, stray replies skipped and counted, rpc_result, a channel reset by the firmware answered and the next call working):
      DCE_RM_INIT, GSP_RM_ALLOC, GSP_RM_CONTROL, FREE; the events POST_EVENT, RG_LINE_INTR and DISPLAY_MODESET (every truncation counted,
      never delivered short); interrupt words (log overflow, SC7, crash and abort). `NvTegraDceDisplay` (3, 6.2, 7, 8.4, 8.5, 9, 12):
      the chip table from `nvidia,disp-sw-soc-chip-id` (T234D v04_02, T238D v04_03, T264D v05_01 with their class numbers), the power
      domain, the boot bandwidth on "read-1", the DCE, DCE_RM_INIT with the clock limits, GET_BUILD_VERSION_V2 compared with 620.85.02
      (a warning only), the instance's own client/device/subdevice; stop frees them, sends DCE_RM_INIT(shutdown), drops the bandwidth
      and powers off; suspend sends LOW_POWER_MODE_ENTER (level 3, 7 for hibernation) and powers off; resume powers on and sends
      DCE_RM_INIT(fromResume), or bootstraps the DCE again when it lost its state; the bandwidth policy of 8.4 (raise at once, lower
      30 s after the last flip, the RM's own DISPLAY_MODESET request as a floor, Unsupported turning control off); the CPU's nvdisplay
      interrupts (RG_LINE_A/B, RG semaphores, window semaphores) acknowledged W1C for the CPU's bits only, with or without the line;
      `device_reset` (nvdisplay, dpaux0, dsi_core resets pulsed if present) and `mipi_calibration_reset`, skipped with
      `nvidia,skip-clk-rsts`; the refresh-limit mode through `INvTegraBpmp` (R18). Registration reads the node's properties, finds the
      DCE node, its mailbox line and stream id. Tests: NvTegraIvcTest, NvTegraDceTest, NvTegraDceThreadsTest, NvTegraDceDisplayTest.
      Gaps (firmware load, SC7 of the DCE itself, no frame buffer, facts taken from reference trees) under "Open gaps".

### Integrated GPUs (sections 3.5, 4.4, 5.9, 7.7, 7.8, 8.5, 9.4, 11.4, 14.3, 15.2-15.5, Tegra.IntegratedGpus.md)

- [x] G1 Identification (BOOT_0 chipset 0xea, 0x12b, 0x13b, 0x15b, 0x17b, 0x1ab), resources and power sequence with the PMC clamp (7.7).
      Wave 2 pass 4: `NvTegraGpu::power_up/power_down` for GK20A, GM20B and GP10B (supply, clocks, "pwr" at 204 MHz, reset and the
      POWERGATE_3D clamp through `INvTegraPmc`, or the node's power domain; a 0 Hz "gpu" clock set to its maximum; speedo from
      `INvTegraSocFuses`; PMC_BOOT_0 must name the compatible's chip), every failure undone. GV11B/GA10B power is G8. Not registered (see above).
- [x] G2 GPCPLL GK20A (coefficient search, slide), GM20B NA/DVFS mode, GP10B through the clock framework (15.2, 15.3). Wave 2 pass 4:
      generated tables (`generate_gpu_tables.py` from 5.9 and 15.2-15.5), search checked against an exhaustive search for every state, init,
      lock, slide with fallback, direct programming with VCODIV, N_lo sequence, GM20B enable/disable, glitchless PL, NA DVFS init (measured
      and fused calibration), detection words, safe slide, fini.
- [x] G3 Voltage model and frequency scaling with the PMU idle counters (15.4, 15.5). Wave 2 pass 4: voltage tables by chip and speedo id
      (states above 1.2 V dropped), raise-before/lower-after, counters 0 and 4, load in 1/1000, the on-demand rule (`scaling_step`, every
      `kGpuScalingIntervalMs`; the caller's timer is the GPU device of G7, `NvTegraGpuDevice`).
- [x] G4 Instance memory in system memory with the IOMMU address bit; MMU layouts by chip through MemoryAndFifo (9.4). Wave 2 pass 6:
      `NvTegraGpuMemory`: without an IOMMU domain contiguous device memory below the DMA mask (GPU address = bus address); with one
      (`INvTegraGpuIommu`, R5) the pages mapped one by one at an IOVA from [0, 1 << iommu_bit) and the GPU address with bit 34 (GK20A, GM20B)
      or 36 (GP10B) set, every failure undoing its maps; scattered pages behind a CPU mapping (`INvTegraCpuMapper`, R16) recycled least recently
      used past 1 MiB (held objects and page tables never), with one retry after giving back every unused mapping; L2 flush and CPU cache drop
      on acquire, clean (the write barrier) and L2 invalidate after a write; the page-table memory of `NvMemFifoAddressSpace` (non-coherent
      system memory, pinned, cleaned on `tables_written`): GK104 two-level with 128 KiB big pages (GK20A), GM200 with 64 KiB per-instance big
      pages (GM20B), GP100 five levels (GP10B); the instance block PDB; `fb_init`: GK20A 128 KiB big-page select, GM20B/GP10B the GM200
      sequence with the flush page and both MMU debug buffers in system memory.
- [x] G5 privring init and interrupt, mc and ltc init (stream ID) (7.8). Wave 2 pass 5: `NvTegraGpuUnits`: mc init and both interrupt schemes
      (GK20A/GM20B per-source masks and arming, GP10B EN_SET/EN_CLEAR), the GK20A/GM20B ring start-up (bypass divider, PRIV_RING pulse with read
      back, enumerate, the three clock timeouts) and GP10B's (SLCG, enumerate, PRI timeout), each waited for; the ring interrupt (station error
      words of the enumerated stations, restart when the ring is down on GK20A/GM20B, acknowledge with its 2 s timeout); LTC and slice counts by
      chip with bad values refused, the init writes of gk104/gm200/gp10b (GP10B's 8-bit stream ID at 0x160000), slice interrupts (spurious LTC bits
      counted), L2 flush and invalidate, ZBC colour/depth (and GP10B stencil). Compression stays off (no tag RAM, open gap).
- [x] G6 GR init: netlist files (GK20A) or ACR secure boot through the Falcon unit (GM20B, GP10B), PMU message protocol (8.5, 11.4). Wave 2
      (second series) pass 1: `NvTegraGrNetlist` reads the four lists and the falcon images a boot mode needs from nvidia/gk20a/ or
      nvidia/<chip>/gr/, parsed in place with every entry checked (register lists BAR0-aligned, at most 16 method classes, method index below
      0x1000); `NvTegraGrMath` the counts and their limits, the tile map (GM200 fixed tables or the error-term algorithm) and row offset, TPC-major
      SM numbering, zcull map and ratio, ROP mapping, alpha/beta, skip table, TPC mask, SM ID words and the global buffer sizes per chip;
      `NvTegraGr` the unit discovery, GR init (the "gk20a scheme" of 11.4 for GK20A and GM20B, with GM20B's GPC MMU and its WPR opening without
      the ACR; the GP100-style init for GP10B), the default ZBC tables of both schemes on the GR and the L2 side, the FECS/GPCCS start per boot
      mode (GK20A all four images by PIO, GM20B GPCCS only, GP10B none) with the size checks, the golden context on a temporary channel (front-end
      power, falcon reset, the instance block's context pointer set and cleared on every path, the header words, the buffers, attribute set-up,
      floorsweeping, bundles and methods in each chip's order, the FECS save, the image copied out), the channel patch list and context header;
      `NvTegraAcrBoot` the firmware files of 8.5 (acr bl/ucode_load, pmu desc/image/sig, fecs and on GP10B gpccs bl/inst/data/sig) parsed, the
      WPR blob (PMU LS image, FECS and GPCCS split images) checked against the carve-out and written for its start, the HS ACR on the PMU through
      the ACR instance block, the carve-out bounds compared afterwards, the PMU RTOS (secure-mode args, INIT, INIT_WPR_REGION, BOOTSTRAP_FALCON
      for FECS on GM20B, BOOTSTRAP_MULTIPLE_FALCONS FECS|GPCCS on GP10B, each reply waited for), a failure leaving the PMU disabled.
- [x] G7 Graphics device and shader backend on the shared Kepler/Maxwell/Pascal code (11.4). Second series pass 3: `NvTegraGpuDevice`
      brings a GK20A, GM20B or GP10B up in the order of 7.7 step 6 (firmware read once: the gr netlist files of the boot mode and, with secure
      boot, the ACR files; power, clocks, scaling, the mc/privring/ltc units, instance memory with an identity kernel address space over
      [0, 2 << iommu_bit) and a TLB invalidate after every map, the ACR's blob, HS copy and instance block lent through `INvTegraAcrMemory`,
      the HS ACR and the PMU RTOS, GR discovery, init and the FECS/GPCCS start, the golden context in temporary mapped buffers), each step's
      failure undoing every earlier one and named in the status. GK20A always loads its falcons by PIO; GM20B boots secure or not
      (`secure_boot`); GP10B refuses a non-secure boot (EINVAL). The stall line ("stall", else the first) gets a fast routine that reads
      PMC_INTR_0, disarms the MC (GK20A/GM20B 0x140 = 0, GP10B 0x180 = ~0) and signals deferred work, which services PRIVRING and LTC through
      the units, the PMU's bit through the ACR's RTOS, masks every other source (counted) and re-arms; with no line, `poll()` services it. The
      15.5 scaling runs every 50 ms on a thread of its own or from `poll()`. Suspend powers everything down and frees all GPU memory (the
      firmware and the shader compiler stay); resume repeats the bring-up with a new golden context, and a failed resume leaves it suspended.
      `shader_backend()` returns `NvIsaPreVoltaBackend` for SM 3.2 (GK20A), 5.3 (GM20B) or 6.2 (GP10B). The driver instance (`nv-tegra-gpu`)
      maps BAR0 (the first `reg` range) through `register_spaces`, takes the SMMU domain of R5 for the node's `iommus` provider (stream ID from
      its first cell), and the fuses, PMC and CPU mapper of R14/R15/R16 from `set_nv_tegra_gpu_platform`. No 3D device and no channels: open
      gaps "GPU: no 3D device on AArch64" and "GPU: no channels".
- [ ] G8 Tegra194/234 integrated GPU checklist (Tegra.IntegratedGpus.md section 15); Tegra264 GPU through the GSP.

### User interface (section 17)

- [x] U1 Modifiers: encode and decode of TEGRA_TILED, 16BX2_BLOCK, BLOCK_LINEAR_2D, sector layout bit (17.4).
- [x] U2 GEM objects and the legacy and new ioctls (shares H22).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1.1, 1.2, 4.1 SoC and revision parameters | `NvTegraSoc.hpp/.cpp` | NvTegraSyncpointTest | complete |
| 5.1, 5.2 register layouts of every revision | `NvTegraHost1xRegisters.hpp` (header only) | NvTegraSyncpointTest (literal offsets) | complete |
| 4.1 stream-ID override tables (Tegra.Tables.md) | `generate_tables.py` -> `NvTegraTables.hpp` (generated, not edited; `python3 -I generate_tables.py` rewrites it) | NvTegraSyncpointTest, NvTegraHost1xTest | complete |
| 5.3, 10.1 command words | `NvTegraOpcodes.hpp` | NvTegraSyncpointTest, NvTegraSubmitTest | complete |
| 10.2 push buffer | `NvTegraPushBuffer.hpp/.cpp` | NvTegraSyncpointTest, NvTegraSubmitTest (700 jobs, wrap and padding) | complete |
| 6.4, 7.1 steps 4-7, 14.1 syncpoints and their interrupts | `NvTegraSyncpoints.hpp/.cpp` | NvTegraSyncpointTest | complete against the register model |
| 10.3-10.6 CDMA, submit sequences, job tracking, timeout recovery | `NvTegraChannel.hpp/.cpp` | NvTegraSubmitTest, NvTegraHost1xTest | complete against the host1x model |
| 10.7, 10.8 relocations, limits, both firewalls | `NvTegraFirewall.hpp/.cpp` | NvTegraFirewallTest (every truncated prefix and every bit flip) | complete |
| 7.1, 15.1 bring-up, suspend, resume | `NvTegraHost1x.hpp/.cpp` | NvTegraHost1xTest, NvTegraHost1xPumpTest | complete against the host1x model |
| registration | `NvTegraRegistration.cpp` | NvTegraHost1xTest, NvTegraGpuDeviceTest, NvTegraDceDisplayTest | complete for host1x, the GPU and the DCE display |
| 5.8 IVC queues | `NvTegraIvc.hpp/.cpp` | NvTegraIvcTest (every bit flip of the header words and the length) | complete |
| 5.1-5.7, 6.1, 6.3 the DCE: HSP mailboxes, boot, admin channel, RM RPCs, events | `NvTegraDce.hpp/.cpp` | NvTegraDceTest, NvTegraDceThreadsTest | complete against the DCE firmware model; firmware load and DCE SC7 are open gaps |
| 3, 6.2, 7, 8.4, 8.5, 9, 12 the Tegra234/264 display instance | `NvTegraDceDisplay.hpp/.cpp` | NvTegraDceDisplayTest | complete against the DCE and nvdisplay models; no frame buffer (open gap) |
| Tegra.VideoEngines.md 3, 5 NVDEC methods, structures, error codes | `generate_video_tables.py` -> `NvTegraVideoTables.hpp` (generated, not edited; `python3 -I generate_video_tables.py` rewrites it) | NvTegraVideoTest (literal offsets, bit fields) | complete |
| Tegra.VideoEngines.md 2.1, 2.4 NVDEC program, MPEG-2 picture setup, sessions (the session is also VIC's: setup size and status method per engine; buffers a decoder keeps in the session so a shutdown frees them) | `NvTegraNvdec.hpp/.cpp` | NvTegraVideoTest, NvTegraVideoThreadsTest, NvTegraVicTest, NvTegraVp9Test | MPEG-1/2 complete against the NVDEC model; other codecs E10b/E10c |
| Tegra.VideoEngines.md 2.4, 5 VP9 on NVDEC: uncompressed-header fields, frame contexts, compressed header, adaptation, probability and counter layouts, tiles (`NvTegraVp9Probs`); picture setup, buffer sizes, the decoder on `vp9::IOffload` (`NvTegraVp9`) | `NvTegraVp9Probs.hpp/.cpp`, `NvTegraVp9.hpp/.cpp` | NvTegraVp9Test | complete against the NVDEC VP9 model; layouts are gaps ("NVDEC VP9 details") |
| Tegra.VideoEngines.md 2.4 HEVC on NVDEC: the scaling list and tile tables, buffer sizes and partitions, `nvdec_hevc_pic_s`, picture indices and stand-ins, the decoder on `h265::IOffload` | `NvTegraHevc.hpp/.cpp` | NvTegraHevcTest (24 stream runs, long-term references, sixteen references, scaling lists, slices, WPP; every failure path) | complete against the NVDEC HEVC model for 8-bit 4:2:0; conventions are gaps ("NVDEC HEVC details"), Main 10 and range extensions on the CPU (same gap) |
| Tegra.VideoEngines.md 2.4, 5 VC-1 on NVDEC: the value mappings, buffer sizes, `nvdec_vc1_pic_s`, the decoder on `vc1::IOffload` | `NvTegraVc1.hpp/.cpp` | NvTegraVc1Test (32 stream runs, Simple/Main/Advanced, skipped, B/BI, intensity compensation; every failure path) | complete against the NVDEC VC-1 model for progressive streams; conventions are gaps ("NVDEC VC-1 details"), interlaced pictures a gap ("NVDEC VC-1 interlaced") |
| NVDEC MPEG-1/2 decoder and the video codec device | `NvTegraVideo.hpp/.cpp` | NvTegraVideoTest, NvTegraVideoThreadsTest, NvTegraEngineRegistrationTest | complete against the NVDEC model |
| Tegra.VideoEngines.md 3, 4 VIC CEB6 methods, enumerations, VIC 3.0-5.x structures | `generate_vic_tables.py` -> `NvTegraVicTables.hpp` (generated, not edited) | NvTegraVicTest (literal offsets, bit fields across words) | complete |
| Tegra.VideoEngines.md 2.5, C5B7; Tegra.Nvenc.md: NVENC H.264 encoding (E10e) | `generate_nvenc_tables.py` -> `NvTegraNvencTables.hpp` (generated), `NvTegraNvenc.hpp/.cpp`, `tests/FakeNvTegraNvenc.hpp` | NvTegraNvencTest, NvTegraEngineRegistrationTest | H.264 complete against the NVENC model; gaps "NVENC H.264 details", "NVENC AV1" |
| Tegra.Nvenc.md nvenc_h265_*: NVENC HEVC encoding (E10e) | `NvTegraNvencHevc.hpp/.cpp`, `NvTegraNvencFields.hpp` (the field writer and input surface shared with H.264), `tests/FakeNvTegraNvenc.hpp` (its HEVC part) | NvTegraNvencHevcTest, NvTegraNvencTest, NvTegraEngineRegistrationTest | complete against the NVENC model; gap "NVENC HEVC details" |
| Tegra.VideoEngines.md 2.5, E7D0, 6 NVJPG decoding (E10f) | `generate_jpeg_tables.py` -> `NvTegraJpegTables.hpp` (generated), `NvTegraJpeg.hpp/.cpp`, `make_jpeg_test_data.py` -> `tests/data/NvTegra/jpeg_*.jpg` | NvTegraJpegTest, NvTegraEngineRegistrationTest | complete against the NVJPG model for decoding; gaps "NVJPG decode details", "NVJPG encode" |
| Tegra.VideoEngines.md 2.3 VIC composition | `NvTegraVic.hpp/.cpp` | NvTegraVicTest, NvTegraVicThreadsTest, NvTegraEngineRegistrationTest | complete against the VIC model for what the document describes; gaps "VIC composition" |
| the DCE firmware model | `tests/FakeNvTegraDce.hpp` | NvTegraDceTest, NvTegraDceThreadsTest, NvTegraDceDisplayTest | - |
| 5.1, 5.2 MLOCK, MLOCK_OWNER, MLOCK timeout, CF_SETUP/CBREAD/CBSTAT/CFPEEK, HW06 CMDP registers, hang dumps | `NvTegraHost1xRegisters.hpp`, `NvTegraChannel.hpp/.cpp` (dump, last_hang, MLOCK release on recovery), `NvTegraHost1x.hpp/.cpp` (CPU MLOCKs, MLOCK_TIMEOUT) | NvTegraDebugTest | complete against the host1x model |
| 17.4 format modifiers and tiling modes | `NvTegraModifiers.hpp/.cpp` | NvTegraDrmTest (every bit flip of every valid modifier) | complete |
| 17.1, 17.2 ioctl numbers, structure layouts, DRM core argument sizing | `NvTegraUapi.hpp/.cpp` | NvTegraDrmTest | complete |
| 9.1 GEM objects (contiguous; mapped into the shared domain when there is one) | `NvTegraGem.hpp/.cpp` | NvTegraDrmTest, NvTegraIommuTest | complete |
| 9.1 IOVA ranges, the shared domain and carveout, `iommu-map`, memory contexts | `NvTegraIommu.hpp/.cpp` (on R5's `INvTegraIommu`) | NvTegraIommuTest (truncation and bit flips of `iommu-map`) | complete against the SMMU model; the IOMMU service is R5 |
| the SMMU model (domains, mappings, masters, translation) | `tests/FakeNvTegraSmmu.hpp` | NvTegraIommuTest | - |
| 10.7, 10.8, 17.1, 17.2 the DRM device and files: GEM, legacy channels and SUBMIT, syncpoint ioctls, CHANNEL_*, SYNCPOINT_*, in/out fences, engine power | `NvTegraDrm.hpp/.cpp` | NvTegraDrmTest | complete against the host1x model; not reachable from a process yet (integration request) |
| 8.2 Falcon images, VIC FCE words, RISC-V descriptor | `NvTegraFalconImage.hpp/.cpp` | NvTegraFalconImageTest (every truncated prefix and every bit flip) | complete |
| 5.8, 6.5, 8.3, 8.4 Falcon boot, methods, idle wait, RISC-V direct start, boot ROM | `NvTegraEngineRegisters.hpp` (header only, from 5.8), `NvTegraFalcon.hpp/.cpp` | NvTegraEngineTest | complete against the engine model |
| 4.3, 7.4, 7.5, 8.1, 13, 15.1, 16 the engines: gr2d, gr3d, VIC, NVDEC, NVJPG, NVENC, OFA, NVJPG1 (power, firmware, stream IDs, VIC_CG, FCE, context isolation rule, OFA safety RAM, NVDEC Tegra234 PG/CG, activity monitor) | `NvTegraEngine.hpp/.cpp` | NvTegraEngineTest, NvTegraEngineThreadsTest | complete against the engine model; WEIGHT and the video method sets (E10) not written |
| 1.2, 13 engine nodes claimed by the host1x instance and offered to its DRM device | `NvTegraRegistration.cpp` (`nv_tegra_drm_device`, `nv_tegra_engine`) | NvTegraEngineRegistrationTest | complete |
| the host1x model and board | `tests/FakeNvTegraHost1x.hpp` | every test but NvTegraFirewallTest and NvTegraFalconImageTest | - |
| 12.1, 18 display register constants (Tegra.DisplayRegisters.md: dc, sor, hdmi, dsi, dpaux) | `generate_display_registers.py` -> `NvTegraDisplayRegisters.hpp` (generated, not edited; `python3 -I generate_display_registers.py` rewrites it) | NvTegraDcTest (literal offsets and fields) | complete |
| 12.1, 12.3, 12.4 display tables (Tegra.Tables.md: fourcc codes, per-chip format and modifier lists, DC feature table, window groups, 192 scaler coefficients, the 1025-entry output LUT) | `generate_tables.py` -> `NvTegraTables.hpp` | NvTegraDcTest (literal entries) | complete |
| 12.1-12.5, 12.6 clocks, 14.2 HDA format: formats, timings, DDA, legacy and new blending, scaler taps and phases, cursor, shift divider, HDA format decode | `NvTegraDcMath.hpp/.cpp` | NvTegraDcTest | complete |
| 6.1, 7.2, 9.2, 9.3, 12.1-12.5, 14.2 the head: power (partition, coupled Tegra20), CRTC enable/disable, legacy and nvdisplay windows, blending, cursor, output bits, SOR protocol, output LUT, interrupts and vblank, suspend and resume | `NvTegraDc.hpp/.cpp` | NvTegraDcTest, NvTegraDisplayHubTest, NvTegraDcThreadsTest | complete against the display model; not built from the devicetree yet (D15) |
| 6.2, 7.3, 12.4 the display hub: power, window group resets and parent-head power, ownership, window set-up, coefficients, hub commit | `NvTegraDisplayHub.hpp/.cpp` | NvTegraDisplayHubTest, NvTegraDcThreadsTest | complete against the display model |
| 12.6, 12.7 RGB output: clock, pin tables, enable and disable | `NvTegraRgb.hpp/.cpp` | NvTegraDcTest | complete against the display model |
| 12.8, 12.10, 14.2 HDMI block TMDS tables (Tegra.Tables.md) | `generate_tables.py` -> `NvTegraTables.hpp` (`kTegra20HdmiTmds` ... `kTegra124HdmiTmds`) | NvTegraHdmiTest (rows against literal values) | complete |
| 12.8, 12.10 infoframes: AVI (through the shared `AMD/HdmiInfoframe`), audio, the stereo vendor frame, header words and subpacks | `NvTegraInfoframe.hpp/.cpp` | NvTegraHdmiTest (checksums, bit flips) | complete |
| 12.8, 12.10, 14.2 HDMI block: power, TMDS, N/CTS, ACR, audio FS tables, S/PDIF and HDA sources, the HDA scratch interrupt, ELD, DVI fallback, suspend and resume | `NvTegraHdmi.hpp/.cpp` | NvTegraHdmiTest | complete against the HDMI model |
| 5.7, 6.6, 7.6 MIPI pad calibration: per-SoC table, bias pad power by client count, calibration and its 250 ms timeout | `NvTegraMipi.hpp/.cpp` | NvTegraMipiTest | complete against the MIPI model |
| 12.6, 12.9, 15.1, 16 DSI: corrected format table, PLL_D and shift divider, D-PHY timing and its encoding, the three packet sequences, packet lengths, SOL delay, timeouts, pads and their MIPI calibration, enable/disable with the boot-loader quirk, ganged mode, host transfers (DCS and generic, every read response type, acknowledgements and error reports), panel hooks, suspend and resume | `NvTegraDsi.hpp/.cpp` | NvTegraDsiTest | complete against the DSI model |
| 12.12, 15.1 DPAUX: power, pad modes, native and I2C-over-AUX transfers, reply decoding, `IDpcdAux` with retries, hot-plug events, suspend and resume | `NvTegraDpaux.hpp/.cpp` | NvTegraDpauxTest | complete against the DPAUX model |
| 12.11, 16 SOR arithmetic: HDMI production rows and DP drive tables by chip (generated by `generate_tables.py`), head timing, pixel depth, HDMI 2.0 link speed and scrambling threshold, MAX_AC_PACKET, audio pairs, DP link choice, rates, AUX read interval (corrected), TU and downstream watermark with its caps | `NvTegraSorMath.hpp/.cpp` | NvTegraSorMathTest | complete |
| 5.5, 6.3, 12.11, 15.1, 15.6, 16 SOR output (Tegra124-194): per-SoC chip table and moved registers, init, state update, attach/detach/wake-up, power up and down with the corrected tail, lane sequencer, HDMI (production settings, crossbar, REFCLK, infoframes, head state), HDMI 2.0 SCDC and its recheck, HDA audio, DP/eDP probe, link choice, termination calibration, precharge, training with rate fallback and post cursor, TU, CSTM, PWM, CRC, pad clock mux, suspend and resume | `NvTegraSor.hpp/.cpp` | NvTegraSorTest | complete against the SOR model; not built from the devicetree (D15) |
| 12.13 HDCP register columns and 12.14 SOR_LVDS fields | `generate_hdcp_registers.py` -> `NvTegraHdcpRegisters.hpp` (generated, not edited; `python3 -I generate_hdcp_registers.py` rewrites it) | NvTegraHdcpTest (literal offsets and bits) | complete |
| 12.13 HDCP 1.x: KFUSE, key load, HDMI-block and SOR (TMDS and DP) authentication, repeaters and V', revocation, S', the 1.5 s re-check and 1 s retry, the output links | `NvTegraHdcp.hpp/.cpp` | NvTegraHdcpTest, NvTegraHdcpThreadsTest | complete against the HDCP models; DP repeaters refused (open gap); not built from the devicetree (D15) |
| 12.14 LVDS through the Tegra124/132 SOR | `NvTegraSor.hpp/.cpp` (`enable_lvds`, `sor_lvds_value`) | NvTegraSorTest | complete against the SOR model; not built from the devicetree (no panel timings, open gap) |
| EDID decoding: DTDs, CTA HDMI VSDB and HF-VSDB, colour depth, the ELD, the fail-safe mode | `NvTegraEdid.hpp/.cpp` | NvTegraEdidTest (every truncation and bit flip) | complete |
| I2C over AUX on DPAUX, the SOR's AUX channel | `NvTegraAuxBridge.hpp/.cpp` | NvTegraEdidTest (exact transaction sequence), NvTegraDisplayTest | complete against the DPAUX model |
| One output interface over the SOR (DP, eDP, HDMI) and the HDMI block | `NvTegraDisplayOutput.hpp/.cpp` | NvTegraDisplayTest | complete for DP and eDP; HDMI without a DDC bus never connects (open gap) |
| `FramebufferGpu`/`IMonitorSource` on a head: connectors, modes, mode changes undone on failure, LUT, service, suspend | `NvTegraDisplayDevice.hpp/.cpp` | NvTegraDisplayDeviceTest, NvTegraDisplayThreadsTest | complete against the display model and scripted outputs |
| D15 the platform display: heads, hub, DPAUX, SOR and HDMI from the devicetree, vsync syncpoints, 26/27 released, the instance's display() | `NvTegraDisplay.hpp/.cpp`, `NvTegraRegistration.cpp` | NvTegraDisplayTest | complete for DC, hub, DPAUX, SOR (DP/eDP/HDMI) and the HDMI block; RGB, DSI, MIPI, LVDS and HDCP not built (open gaps) |
| the KFUSE, HDCP transmitter and HDCP receiver models | `tests/FakeNvTegraHdcp.hpp` | NvTegraHdcpTest, NvTegraHdcpThreadsTest | - |
| 5.9, 15.2-15.5 GPCPLL registers, PMU idle counters, PL dividers, limits, step constants, performance states, voltage coefficients | `generate_gpu_tables.py` -> `NvTegraGpuTables.hpp` (generated, not edited; `python3 -I generate_gpu_tables.py` rewrites it) | NvTegraGpuClockTest (literal offsets and values) | complete |
| 1.2, 3.5, 4.4, 15.2-15.5 GPU ids, coefficient search, N_lo, ramp steps, NA arithmetic and fuse decode, voltage model, performance states, load and on-demand rule | `NvTegraGpuClock.hpp/.cpp` | NvTegraGpuClockTest (search against an exhaustive search; every bit flip of the fuse word) | complete |
| 7.7, 15.2-15.5 GPU power, identification, GPCPLL, NA DVFS, GP10B clock, voltage order, scaling | `NvTegraGpu.hpp/.cpp` | NvTegraGpuTest, NvTegraGpuThreadsTest | complete against the GPU model; used by the GPU device of G7 (`NvTegraGpuDevice`) |
| 4.4, 7.7 step 4, 9.4 instance memory (contiguous or IOMMU pages, the IOMMU bit, CPU mappings recycled past 1 MiB, L2 and cache maintenance), page-table memory for MemoryAndFifo's address spaces, the instance block PDB, the fb MMU set-up with the flush page | `NvTegraGpuMemory.hpp/.cpp` (on `MemoryAndFifo/NvMemFifoAddressSpace`, `NvMemFifoFbSetup`, `NvMemFifoMmu`) | NvTegraGpuMemoryTest, NvTegraGpuMemoryThreadsTest | complete against the IOMMU, mapper and L2 models; the IOMMU and the mapper are integration requests (R5, R16); used by the GPU device of G7 (`NvTegraGpuDevice`) |
| 8.1, 8.5 gr netlist files: av/aiv/method lists, file names per chip, falcon images per boot mode | `NvTegraGrNetlist.hpp/.cpp` | NvTegraGrNetlistTest (every truncation and every bit flip of each list kind) | complete |
| 11.4 with MaxwellPascal.md 7.8, 7.9, 11.2 and NVE0Kepler.md 11.2, 11.6: counts, tiles, row offset, SM order, zcull, ROP mapping, alpha/beta, skip table, TPC mask, SM ID words, buffer sizes | `NvTegraGrMath.hpp/.cpp` | NvTegraGrMathTest (values worked out by hand) | complete |
| 11.4, 8.5 GR init, ZBC, FECS/GPCCS start, golden context, patch list, channel context header (MaxwellPascal.md 7.3, 7.9, 7.10, 11.1-11.5; NVE0Kepler.md 11.3, 11.5, 11.6, 11.8) | `NvTegraGr.hpp/.cpp` (on `Falcon/NvFalconGr`) | NvTegraGrTest (with a threaded case) | complete against the GR model; used by the GPU device of G7 (`NvTegraGpuDevice`) |
| 8.5 GM20B/GP10B secure boot: firmware, WPR blob, carve-out, HS ACR, PMU RTOS and its ACR commands | `NvTegraAcr.hpp/.cpp` (on `Falcon/NvFalconAcr`, `NvFalconRtos`, `NvFalconFirmware`) | NvTegraAcrTest (every truncation and every bit flip of the first 256 bytes of each parsed file, a threaded case) | complete against the PMU, RTOS and carve-out models; its memory lender (`INvTegraAcrMemory`) is the GPU device of G7 |
| 7.7 step 6, 7.8, 8.5, 9.4, 11.4, 14.3, 15.5 the GPU device (G7): bring-up, ACR memory, golden context, stall interrupt, scaling, suspend and resume, shader backend; the `nv-tegra-gpu` instance and its SMMU domain adapter | `NvTegraGpuDevice.hpp/.cpp`, `NvTegraRegistration.cpp` (on ShaderIsa's `NvIsaPreVoltaBackend`) | NvTegraGpuDeviceTest, NvTegraGpuDevicePumpTest | complete against the board model; no 3D device (R17) and no channels |
| the whole-GPU board: BAR0 routed over the clock and the GR/PMU models, the ACR files | `tests/FakeNvTegraGpuDevice.hpp` | NvTegraGpuDeviceTest, NvTegraGpuDevicePumpTest | - |
| the GR register model over the FECS/GPCCS firmware model | `tests/FakeNvTegraGr.hpp` | NvTegraGrTest | - |
| the IOMMU domain, CPU mapper and L2 models | `tests/FakeNvTegraGpuMemory.hpp` | NvTegraGpuMemoryTest, NvTegraGpuMemoryThreadsTest | - |
| 7.8 mc, privring and ltc (with NVE0Kepler.md 5.7, 7.3, 7.4, 14.1, 14.2 and MaxwellPascal.md 5.1, 5.4, 5.6, 6, 7.1, 7.3, 7.5, 14.1) | `NvTegraGpuUnits.hpp/.cpp` | NvTegraGpuUnitsTest, NvTegraGpuUnitsThreadsTest | complete against the units model; used by the GPU device of G7 (`NvTegraGpuDevice`) |
| the mc, privring and ltc register model | `tests/FakeNvTegraGpuUnits.hpp` | NvTegraGpuUnitsTest, NvTegraGpuUnitsThreadsTest | - |
| the integrated GPU's BAR0 model and board (PMC, fuses) | `tests/FakeNvTegraGpu.hpp`, `tests/FakeNvTegraGpuBoard.hpp` | NvTegraGpuTest, NvTegraGpuThreadsTest | - |
| the SOR model, a training DP sink, an SCDC sink, the clock-parent switch, an eDP panel | `tests/FakeNvTegraSor.hpp` | NvTegraSorTest | - |
| the HDMI, MIPI, DPAUX and DSI models | `tests/FakeNvTegraHdmi.hpp`, `tests/FakeNvTegraMipi.hpp`, `tests/FakeNvTegraDpaux.hpp`, `tests/FakeNvTegraDsi.hpp` | NvTegraHdmiTest, NvTegraMipiTest, NvTegraDpauxTest, NvTegraDsiTest | - |
| the display model and board | `tests/FakeNvTegraDisplay.hpp`, `tests/FakeNvTegraDisplayBoard.hpp` | NvTegraDcTest, NvTegraDisplayHubTest, NvTegraDcThreadsTest, NvTegraDisplayDeviceTest, NvTegraDisplayThreadsTest, NvTegraDisplayTest | - |
| a scripted display output and made-up EDIDs (DTDs, CTA block with audio, HDMI VSDB, HF-VSDB) | `tests/FakeNvTegraDisplayOutput.hpp` | NvTegraEdidTest, NvTegraDisplayDeviceTest, NvTegraDisplayThreadsTest, NvTegraDisplayTest | - |
| the engine model, made-up firmware images | `tests/FakeNvTegraEngine.hpp`, `tests/FakeNvTegraFirmware.hpp` | NvTegraEngineTest, NvTegraEngineThreadsTest, NvTegraEngineRegistrationTest | - |

The engines are devicetree nodes of their own, but every engine is a client of the SoC's one host1x: the host1x instance claims every
enabled engine node of the bus when it starts (as the RKNN unit's first core claims the others), builds one `NvTegraEngine` per node and
offers it to its `NvTegraDrmDevice` (`add_client`). The host offers the engine nodes to no unit of their own. An engine is powered and booted
by the first CHANNEL_OPEN (or legacy OPEN_CHANNEL) of its class and powered down when its last context closes and its last job is done.

## Never run on hardware

Nothing here has been tried on a Tegra board, and no QEMU machine of this host models host1x. The AArch64 kernel reaches the unit through
`arch::driver_units_bringup` and the devicetree (`nvidia,tegra*-host1x`); the boot log prints one line with the instance's `status()`.
The model `tests/FakeNvTegraHost1x.hpp` executes the push buffer the driver writes (opcodes, host-class methods, gathers, waits,
increments, MLOCKs, stream IDs, the gather filter, CH_APP protection) from the document's description only, and was written by the same
agent as the driver: what the tests prove is that the driver agrees with the document as that agent read it. Its assumptions are listed
at the top of the file. The model decodes register offsets through the unit's `host1x_layout()`; NvTegraSyncpointTest checks that
function against literal offsets of 5.1/5.2 so the two cannot drift together unnoticed. The engines were run only against `tests/FakeNvTegraEngine.hpp` (an
engine aperture that moves the DMA chunks out of the test's device memory into its IMEM and DMEM, starts on STARTCPU and answers the RISC-V
and boot-ROM handshakes) with made-up images in the layout of 8.2 (`tests/FakeNvTegraFirmware.hpp`); no real NVIDIA firmware file was
parsed or booted. The display heads and the hub were run only against `tests/FakeNvTegraDisplay.hpp`; no mode was ever shown on a panel. The DSI controllers were run only
against `tests/FakeNvTegraDsi.hpp` (a register file whose host trigger clears after a few reads and hands back queued read responses); no DSI panel
was ever driven, and the expected register values in NvTegraDsiTest were worked out by hand from 12.9. The SOR was run only against `tests/FakeNvTegraSor.hpp` (sequencers that finish after a few reads, a comparator that flips at a fixed
TERMADJ, a DP sink whose lane status follows the drive levels, an SCDC sink); no HDMI or DP sink was ever driven, and the expected values in
NvTegraSorTest were worked out by hand from 12.11. HDCP was run only against `tests/FakeNvTegraHdcp.hpp`, where both sides replace the HDCP cipher
with one made-up function: the tests prove the transmitter software's sequence, not that the hardware's Ri and M0 come out as assumed; no HDCP
receiver and no KFUSE was ever read. The V' check is proven against a SHA-1 known answer computed with Python's hashlib. LVDS was run only
against the SOR model; no LVDS panel was ever lit. The integrated GPU's power, PLL and scaling were run only against `tests/FakeNvTegraGpu.hpp`
(a PLL that locks after a few reads and flags M/PL changes on a running PLL, N changes outside a slowdown, glitchy PL steps and a VCO out of
range); no GK20A, GM20B or GP10B was ever powered, and the expected coefficients and voltages were worked out from 15.2-15.4 with a separate
Python reading of the formulas. The mc, privring and ltc units were run only against `tests/FakeNvTegraGpuUnits.hpp` (a ring command that
completes after a few reads, L2 operations that finish after a few reads, write-back-to-clear slice status); no ring was ever started on a GPU.
GR init and the golden context were run only against `tests/FakeNvTegraGr.hpp` (bundles that are busy for one read, a front end that powers at
once, a "saved" context image that is a pattern written by the model) with NVIDIA's FECS/GPCCS firmware played by the Falcon unit's
`tests/FakeNvFalconGr.hpp`, and made-up netlist lists; no real sw_*.bin file was parsed and no GR engine was initialised. Secure boot was run
only against the Falcon unit's PMU and RTOS models with the HS ACR played by NvTegraAcrTest (it checks the descriptor and the blob's WPR
headers, then halts); no NVIDIA ACR, PMU or GR firmware was ever loaded. The IOMMU side (H23) was run only against `tests/FakeNvTegraSmmu.hpp` (domains with a
mapping table and attached masters, written from 9.1 by the same agent); no SMMU was ever programmed through it, and no context device of a real
`iommu-map` was ever attached. The DCE (D16) was run only against `tests/FakeNvTegraDce.hpp`, a model of the DCE firmware written from
Tegra.Display234.md by the same agent as the driver (its assumptions are listed at the top of the file): no DCE was ever booted, no real
RM answered a DCE_RM_INIT, and the RM objects, the build string and the LOW_POWER call were never tried against NVIDIA's firmware.
NVDEC decoding (E10a) was run only against `tests/FakeNvTegraNvdec.hpp`, a firmware stand-in on the host1x model that checks each picture
setup, slice buffer and reference surface against the software decoder's view of the same stream and then writes that decoder's picture
(NV12) into the output surface: it proves the methods, the structure and the buffers the driver hands NVDEC, not NVDEC's own decoding, and
the facts of "NVDEC MPEG-2 details" below were never checked against NVIDIA's firmware. VP9 (E10c) was run only against
`tests/FakeNvTegraVp9.hpp`, which checks each frame's picture setup, probability table (byte for byte), tile data and tile table, buffer
pairs and reference surfaces against the software VP9 decoder driven step by step, and writes that decoder's picture and symbol counts: it
proves that the unit's own compressed-header reading, context handling and adaptation agree with the software decoder frame after frame,
and the layouts of "NVDEC VP9 details" below as this unit chose them, not as NVIDIA's firmware reads them. HEVC (E10c) was run only
against `tests/FakeNvTegraHevc.hpp`, which checks each picture setup field by field, the slice data and offsets, the scaling list and tile
tables, the buffer partitions and the content of every reference's surface against the software H.265 decoder's view of the same picture
(recorded through its offload hook), and writes that decoder's output picture: it proves the setup as "NVDEC HEVC details" below chooses it,
not NVIDIA's firmware; the decoded picture hashes it matched were computed over pictures the stand-in copied. VC-1 (E10c) was run only
against `tests/FakeNvTegraVc1.hpp`, which checks each picture setup field by field, the units, offsets and termination, the history and
scratch buffers and the content of the reference surfaces against the software VC-1 decoder's view of the same picture, and writes that
decoder's picture: it proves the setup as "NVDEC VC-1 details" below chooses it, not NVIDIA's firmware. No NVDEC ever decoded a picture
for this unit.
VIC composition (E10d) was run only against `tests/FakeNvTegraVic.hpp`, a compositor stand-in on the host1x model written from
Tegra.VideoEngines.md by the same agent as the driver: it reads the configuration through the same generated tables (whose offsets the test
checks against literal values of the document), draws with nearest-neighbour sampling and converts the RGB orders by the convention named in
"VIC composition" below. It proves the configuration, the methods and the buffers, not VIC's own output. No VIC ever ran a job for this unit.
NVENC H.264 encoding (E10e) was run only against `tests/FakeNvTegraNvenc.hpp`, an encoder stand-in on the host1x model written from
Tegra.Nvenc.md and Tegra.VideoEngines.md by the same agent as the driver: it checks the methods, the magic, each setup field the driver sets
and the buffers, then codes the picture with the software H.264 encoder at the setup's QP. The streams it writes were decoded by the software
H.264 decoder; they prove the setup as "NVENC H.264 details" chooses it, not NVIDIA's firmware or its rate control. No NVENC ever encoded a
picture for this unit. NVENC HEVC encoding was likewise run only against the HEVC part of that stand-in (it codes the
pictures with the CPU `H265PictureEncoder` from the set-up as "NVENC HEVC details" reads it, and the CPU H.265 decoder checks the stream).

## Open gaps

| Gap | Cause |
|---|---|
| NVDEC MPEG-2 details | Tegra.VideoEngines.md names the methods and the structure fields, not how MPEG-2 fills them. Taken from the read-only reference trees (cyndis vaapi-tegra-driver and uapi-test) and never tried on hardware: the slice buffer ends with `00 00 01 B7 00 00 00 00` twice and `stream_len` includes it; SET_SLICE_OFFSETS_BUF holds `slice_count + 1` 32-bit offsets, the last one that of the termination, and `slice_count` is the real number of slices (uapi-test wrote 2 for one slice); surfaces are pitch-linear NV12 with the pitch aligned to 256 and the height to 16 MBs' lines, chroma at pitch times the padded height, `output_memory_layout` 0 and the plane offsets 0; surface 0 is the output, 1 the forward reference (else the backward, else the output itself), 2 the backward reference (else the output); CONTROL_PARAMS is the codec with GPTIMER_ON and ERR_CONCEAL_ON (0x51 for MPEG-2); the quantiser matrices are given in raster order (vaapi passes VA's zigzag order for loaded matrices, a conflict). The engine's MPEG-2 size limit is not documented: 4096x4096 is offered and larger sequences go to the CPU. A wrong guess shows as `damaged` pictures (the status word) or wrong pictures; `NvTegraMpeg2Decoder::last_status()` keeps the last status. |
| NVDEC VP9 details | Tegra.VideoEngines.md gives the VP9 methods and the field names of `nvdec_vp9_pic_s` and the entropy structures, not their conventions. Chosen by this unit, checked by the stand-in of `tests/FakeNvTegraVp9.hpp` only, never tried on hardware: the host reads the compressed header and gives the engine the frame's probabilities in `nvdec_vp9EntropyProbs_t` (the engine does not read the compressed header; `transform_mode`, `comp_pred_mode` and the compound references are in the picture setup for that reason), the engine writes the frame's symbol counts in `nvdec_vp9EntropyCounts_t` to CTX_COUNTER and the host adapts; the nine-probability lists are split as `[N][8]` plus the `...B` array holding the ninth; three-probability rows are padded to four bytes (`partition_prob[2][16][4]`, the coefficient rows); `partition_prob[0]` holds the key-frame partition probabilities and `[1]` the frame's; `inter_mode_counts[7][3][2]` holds the branch counts of the inter-mode tree (ZERO against the rest, NEAREST against NEAR and NEW, NEAR against NEW); `countEobs` holds the `eob_branch` counts per band and context; the tile size buffer holds an `{offset, size}` pair of 32-bit words per tile in raster order, offsets into the tile data given to the engine, which is the frame behind both headers (`sw_hdr_skip_length` 0); the segmentation map is one byte per 8x8 block of the frame rounded to 64x64 and the co-located motion vectors 16 bytes per 8x8 block; the filter buffer is 32 KiB per 64-pixel column with `Vp9FltAboveOffset` its second half; `mcomp_filter_type` uses the bitstream's numbering after the literal-to-type map (EIGHTTAP 0, SMOOTH 1, SHARP 2, BILINEAR 3, SWITCHABLE 4); the surfaces are LAST, GOLDEN, ALTREF on SET_PICTURE_LUMA/CHROMA_OFFSET0-2 and the frame on 3, and an intra frame names its own surface for all three; `refFrameSignBias[0]` (intra) is 0. The engine's VP9 size limit and which SoCs decode VP9 (Tegra210 and later are given it) are not documented: 4096x4096 profile 0 is offered on every SoC with NVDEC. A wrong guess shows as `damaged` pictures (the status word) or wrong pictures; `NvTegraVp9Decoder::last_status()` keeps the last status. |
| NVDEC VC-1 details | Tegra.VideoEngines.md gives the VC-1 methods, the field names of `nvdec_vc1_pic_s` and its enumerations, and no Tegra or open program has driven VC-1 on NVDEC. Chosen by this unit, checked by the stand-in of `tests/FakeNvTegraVc1.hpp` only, never tried on hardware: the engine is given the picture's units as they are in the stream (picture header, bit planes and macroblocks: no method takes bit planes, so the engine reads them) with `bitstream_offset` 0 and `prefixStartCode` 0; SET_SLICE_OFFSETS_BUF holds one 32-bit offset per unit (the frame unit, then each slice unit) and one for the end, `slice_count` the number of units; an Advanced profile picture ends with `00 00 01 0A 00 00 00 00` twice, copied into `eos`, with `explicitEOSPresentFlag` 1 and `stream_len` including it; a Simple/Main frame has no termination and `eos` 0; `profile` is the bitstream's PROFILE (Simple 0, Main 1, Advanced 3); `pulldown` is the sequence's PULLDOWN; FrameWidth/Height the display size and CodedWidth/Height the macroblock size; `bfraction` is the BFRACTION code index (0-22), `ttfrm` the 2-bit TTFRM code, `transacfrm`/`transacfrm2`/`transdctab` the coded table selectors, `pqdiff`/`abspq` the VOPDQUANT values (re-derived from the alternative quantizer), `dqsbedge`/`dqdbedge` each set only under its profile, `mvmode2` the mode in force when MVMODE is not intensity compensation; `intcomp`/`lumscale`/`lumshift` are the forward reference's compensation as the software decoder chains it (a P picture's own, and the anchor's for the B pictures before it; 0 when none); `tfcntr` is 0 (the software decoder skips TFCNTR; it is a display counter); the history buffer is 256 bytes and the scratch buffer (`scratch_pic_buffer_size`, SET_PIC_SCRATCH_BUF_OFFSET, assumed to keep the anchor's vectors for direct mode) 64 bytes per macroblock, both kept for the session; SET_COLOC_DATA_OFFSET is not sent; the surfaces are pitch-linear NV12 as for MPEG-2 (0 the picture, 1 forward, 2 backward), the six field/frame offsets 0, `output_memory_layout` and `ref_memory_layout` 0, no display output (`displayPara` 0). A wrong guess shows as `damaged` pictures or wrong pictures; `NvTegraVc1Decoder::last_status()` keeps the last status. |
| NVDEC VC-1 interlaced | Interlaced sequences (field and frame pictures) are decoded on the CPU. The software decoder's offload hook reads an offloaded interlaced picture's header only as far as UVSAMP (the rest is the engine's), so the picture-layer fields `nvdec_vc1_pic_s` takes (PQINDEX, MVMODE, the field tables, REFDIST, the field intensity compensation) are not known to the host; and the document does not say how a field pair is given to the engine (one job per field or per frame, which of `ptype`/`fptype`, how `luma_top_offset`/`luma_bot_offset` relate to `FrameStride`). Offloading them needs the software decoder to read the whole interlaced header for an offload (a change to `src/Hardware/VideoCodec/Software/Vc1Syntax.cpp`, outside this unit) and the field convention from NVIDIA's firmware. Range-reduced streams (RANGERED) the software decoder never offloads. |
| NVDEC HEVC details | Tegra.VideoEngines.md gives the HEVC methods and the field names of `nvdec_hevc_pic_s`, not their conventions, and no Tegra or open program has driven HEVC on NVDEC. Facts taken from the comments of the read-only `nvidia-open-gpu-doc` `nvdec_drv.h` (consulted, not copied): `colMvBuffersize` and the filter-buffer offsets (`HevcSaoBufferOffset`, `HevcBsdCtrlOffset`, `HevcFltAboveOffset`, `HevcSaoAboveOffset`, `HevcSliceEdgeOffset`) are in 256-byte units, the last four relative to the filter buffer; `sw_start_code_e` 1 says the data holds start codes; `longtermflag` bit 15 is picture index 0; `initreflistidx` entries and `curr_pic_idx` are picture indices 0-15; the smallest width is 48; `tileformat` 0 is what the cyndis vaapi-tegra-driver leaves with its pitch-linear surfaces (the header calls 0 "TBL"); `slice_decoding_enable` 0 is frame kick mode. Chosen by this unit, checked by the stand-in of `tests/FakeNvTegraHevc.hpp` only, never tried on hardware: the engine reads the slice segment headers itself (`bBitParsingDisable` 0) and skips the slice's own short-term reference picture set by `num_bits_short_term_ref_pics_in_slice` (the DXVA convention; `sw_hdr_skip_length` 0); `initreflistidxl0/l1` are RefPicListTemp0/1 (the engine applies `ref_pic_lists_modification`); `RefDiffPicOrderCnts` is current minus reference by index (the header's comment says -128..127; larger 16-bit differences are written, wider ones refuse the picture); `num_tile_columns`/`num_tile_rows` are the counts (1 without tiles); the co-located motion buffer holds one region per index (16 bytes per 16x16 block of the picture rounded to 64x64) behind SET_COLOC_DATA_OFFSET; the filter buffer has six partitions of 16 KiB per 64-sample column (deblocking, SAO, BSD control, filter above, SAO above, slice edge) and HEVC_SET_SAO_BUFFER_OFFSET names its SAO partition; the scaling list buffer holds the base matrices in raster order (4x4 x6, 8x8 x6, 16x16 x6, 32x32 luma intra and inter, then the six 16x16 and two 32x32 DC values: 1000 bytes); the tile buffer holds a `{width, height}` pair of 16-bit CTB counts per tile in raster order; SET_SLICE_OFFSETS_BUF holds one 32-bit offset per NAL unit and one for the end; no slice info buffer (HEVC_SET_SLICE_INFO_BUFFER_OFFSET and SLICE_GROUP_INDEX are for slice-level decoding, not used); surfaces are pitch-linear NV12 with rows rounded to 64. Not offered: Main 10 (the document gives no 10-bit surface layout or `disp_output_mode` use for a 16-bit output) and the range extension profiles (`nvdec_hevc_main10_444_ext_s` names the tools but no 4:2:2/4:4:4 surface layout): those streams are decoded on the CPU. A wrong guess shows as `damaged` pictures (the status word) or wrong pictures (the decoded picture hash check counts them: `NvTegraHevcDecoder::hash_statistics()`); `NvTegraHevcDecoder::last_status()` keeps the last status. |
| NVDEC AV1 | The document's C5B0 table (from `clc5b0.h`) lists the application ids MPEG-1/2, VC-1, H.264, MPEG-4, VP8, HEVC, VP9 and the HEVC parser, and the codec types to VP9; it has no AV1 value and none of the AV1 buffer methods (film grain, CDEF, loop restoration, tile info) that `nvdec_av1_pic_s`'s offsets point into. Guessing them would program the engine with values the document does not support, so AV1 is not offered; Tegra234 NVDEC decodes AV1 on hardware, so this needs a newer class header in the document. |
| NVDEC firmware load path | The video device opens sessions through `INvTegraEngine::get()`, which boots NVDEC's Falcon firmware (`nvidia/<soc>/nvdec.bin`); on AArch64 that needs R9. The Tegra234 boot-ROM path needs the carveout of R6. |
| NVJPG decode details | Tegra.VideoEngines.md gives the E7D0 methods and the field names and positions of `nvjpg_drv_pic_param_s`, and says no open program drives NVJPG; it gives no field values. Taken from the comments of the read-only open-gpu-doc `nvjpg_drv.h` (consulted for this, not in the document): DEC_FRAME_PARAM `component` and `stream_chroma_mode` 0 grey, 1 4:2:0, 2 4:2:2 (2x1), 3 4:2:2 vertical (1x2), 4 4:4:4; `motion_jpeg_type` 0 type A; `output_type` 0 YUV; `power2_downscale` 0 none; `chroma_subsample` 0 off. Chosen by this unit, checked by the stand-in of `tests/FakeNvTegraJpeg.hpp` only, never tried on hardware: PDMA `input_type` 0 and `chroma_mode` the same code as `component`; PDMA_PIC_INFO1 all 0 (pitch linear, no padding); `width_in_8x8`/`height_in_8x8` the luma plane in blocks padded to whole MCUs; `luma_8x1_height` the MCU's luma rows minus 1 (16 rows do not fit 4 bits), `chroma_8x1_height` 7, `luma_block_num` the luma blocks per MCU, `chroma_block_num` 2 (0 for grey); SET_BITSTREAM names the buffer holding the whole file and `bitstream_offset`/`bitstream_size` the entropy-coded data in it (from behind the SOS header to the EOI marker, restart markers included); component c's DC and AC tables are in table slot c (`dc_idx` = `ac_idx` = c), `dec_huff_mincode[2c + ac][L - 1]` holds the T.81 MINCODE of length L (also for lengths without codes: the value the first code would take, so the engine can bound each length by the next) in `val` and VALPTR in `idx`, and each entry names its own position in `ac`, `comp` and `off`; `dec_huff_symbol[c]` holds the DC symbols at 0-11 and the AC symbols at 12-173 (`off` the index inside its part); the 17-bit width of `val` is not explained by this reading (no MINCODE exceeds 16 bits); `dec_quant[i][t]` is quantiser i of slot t in zig-zag order as DQT codes it; `hblock`/`vblock` the component's blocks per MCU (1x1 for a grey picture); DEC_OUTPUT_INFO blocks 8x8, the luma blocks per MCU minus 1, alpha 0xff; `dec_yuv2rgb_param` 0; the output is three pitch-linear planes at the coded sampling with pitches and starts multiples of 256 bytes, the chroma methods not sent for grey; SET_CONTROL_PARAMS GPTIMER_ON; the status is clean when `error_status` is 0. The engine's size limit is not documented: 16384x16384 is offered. The Tegra NVJPG firmware's class revision is not stated anywhere (Tegra.md section 19). A wrong guess shows as `damaged` pictures (then decoded on the CPU) or wrong pictures; `NvTegraJpegDecoder::last_status()` keeps the last status. Settle with the hardware test Tegra.md section 19 proposes (one baseline JPEG through E7D0 on Tegra210 and Tegra234). |
| NVENC H.264 details | Tegra.Nvenc.md gives the structures' fields and positions and Tegra.VideoEngines.md the C5B7 methods; neither gives the values or how the engine reads them. Chosen by this unit, checked by the stand-in of `tests/FakeNvTegraNvenc.hpp` only (written by the same agent), never tried on hardware: `pic_type` P 0, B 1, I 2, IDR 3; the rate-control `QP[3]` in P, B, I order (as `rhopbi` names them); the slice, ME, MD and quant control offsets count from the start of the setup buffer (512, 640, 832, 960; the setup is 1152 bytes); surface `memory_mode` 0 pitch linear, pitches and plane starts multiples of 256 bytes, chroma interleaved (NV12) at `chroma_top_frm_offset`; `codec` in the surface configuration 0; GPTIMER not sent and `gpTimer_timeout_val` 0; SET_IN_RCDATA not sent, SET_IO_RC_PROCESS a 256-byte `nvenc_persistent_state_s` kept per session; history 256 bytes a macroblock, bitstream 512 bytes a macroblock plus 4096; the output is `[bitstream_start_pos, + total_bit_count / 8)` and must end at `last_valid_byte_offset`; a magic mismatch is reported in `ucode_error_status` (E_MAGIC_NUMBER_MISMATCH or ENC_ERROR_H264_BAD_MAGIC); the ME shapes and search limits other than the vector range, and the quant control, left zero; `l0` entries index SET_IN_REF_PICn, 0xFF unused; slices are written with four-byte start codes. Which of the 14 magic values a Tegra NVENC firmware takes is not stated (Tegra.md section 19): the driver probes them newest first, so a firmware that does not check the magic takes the first (NVENC 8.2). The engine's size limit is not documented: 4096x4096 is offered (odd sizes are refused: 4:2:0 cropping is in units of 2). A wrong guess shows as `refused` pictures (then coded on the CPU, `statistics().cpu_pictures`) or as a stream that does not decode; `last_status()` keeps the last status. Settle with one IDR and one P picture through C5B7 on Tegra210 and Tegra234. |
| NVENC HEVC details | Tegra.Nvenc.md gives the H.265 structures' fields and positions, without the comments of the header, and Tegra.VideoEngines.md's C5B7 table gives CODEC_TYPE H264 = 3 only. Chosen by this unit, checked only by the stand-in of `tests/FakeNvTegraNvenc.hpp` (same agent), never tried on hardware: SET_CONTROL_PARAMS CODEC_TYPE 7 for HEVC (the value C5B0, the NVDEC class, gives HEVC, whose H264 = 3 agrees with C5B7's); `pic_type` P 0, B 1, I 2, IDR 3 as for H.264, while the slice control's `slice_type` follows H.265 (B 0, P 1, I 2); `sps_data` size codes `min_cu_size`/`max_cu_size` = log2 - 3 and `min_tu_size`/`max_tu_size` = log2 - 2; the motion control is an `nvenc_h264_me_control_s` (192 bytes) — the header's comment on the H.265 picture control's `me_control_offset` says so (read in the read-only `nvenc_drv.h` of nvidia-open-gpu-doc, not in the document's tables) — left zero (no vector limit); the controls follow the 1024-byte setup at 1024, 1088, 1280 and 1408 (1424 bytes in all); `temp_dist_l0[0]` 1 and `poc_entry_l0[0]` the reference's POC low byte; the 35-mode intra masks all ones (32 bits per size plus `h265_intra_luma_mode_enable_leftbits`, whose split per size is not stated); `codec` 0; history 1024 and bitstream 2048 bytes a CTB plus 4096; the status's `intra_*`/`inter_*` CU counts summed; 32x32 CTBs and 4096x4096 as the limit (the Tegra NVENC's HEVC limits are not documented). Range: the parameter sets carry no VUI, so the colour range is not signalled. Settle with one IDR and one P picture through C5B7 on Tegra210 and Tegra234. |
| NVENC AV1 | C5B7 (Tegra.VideoEngines.md) has no AV1 application id or codec type (Tegra.Nvenc.md does give the AV1 structures, but no job can select them); `create_encoder` refuses AV1 ("codec not offered") and `info().encode_codecs` names H.264 and HEVC only. Needs the AV1 interface of a later NVENC class, which the documents do not describe. |
| NVJPG encode | The document's `nvjpg_drv_pic_param_s` (2880 bytes) is the decoder's: the class allows NVJPG_ENCODER (2) and gives `nvjpg_enc_status`, but no encoder configuration (quantiser factors, Huffman code tables, rate control) is in Tegra.VideoEngines.md, and nothing says whether the Tegra firmware's structure has one in front of the decoder part. Encoding needs that layout from a source that states it, then a hardware test; `NvTegraJpegDevice::create_encoder` refuses ("encoding not offered") and `info().encode_codecs` is 0. |
| VIC composition | What Tegra.VideoEngines.md gives is the structures and the clear, blit and flip programs of 2.3; these facts were taken where it is silent and never tried on hardware: image strides are in pixels (`LumaWidth = stride - 1`, libdrm's VIC images: stride = width rounded to 256 pixels); the 32-bit RGB format names list the components from bit 31 down of a little-endian word (A8R8G8B8 is B, G, R, A in memory) and X is written as 0xff by the model only (the engine's value is not documented); on VIC 3.0 the flips are in Blending0Struct (SurfaceList0Struct and FetchControl0Struct have flip bits too) and a layer needs the identity matrix (c00 = c11 = c22 = 1023), the clamp 0-1023 and opaque blending (AlphaK1 1023, source factors K1, destination factors NEG_K1_TIMES_SRC) — from the read-only libdrm `vic30.c`, not the document; layers are drawn in slot order with the later slot on top (the document says only that VIC "blends them"); the 5.x clear takes no input slots and the document gives no 5.x input-surface methods, so layers on 5.x are refused (Unsupported); the background of an 8-bit output is its R component. Not offered because the document gives the fields but not their meaning: the colour matrices (YUV to RGB and the gamut matrices: coefficient format and r_shift), alpha blending other than opaque (the factor semantics), YUV and semi-planar surfaces (the chroma plane sizes and methods), de-interlacing, the filter structure (FilterStruct coefficients) and the histogram; the sampling filter the engine uses when scaling is not modelled (the model's nearest-neighbour output is what the tests compare); the inner layout of a block-linear GOB is not in the document, so block-linear images are described and sized (rows to 8 << h) but their pixels are not compared. |
| NVDEC: the video device and the system's codec list | The instance offers its `NvTegraVideoDevice` through `IDriverInstance::video_codec()`; whether the integrator adds it to the system's codec list (`SystemVideoCodecs`) is R19. |
| Everything under "Checklist" that is not ticked (E10b, the VP8 and VP9 parts of E10e, G8) | not written yet: wave 2 pass 1 wrote D13, wave 2c pass 1 D14, wave 2 pass 2 D15, wave 2 pass 4 G1-G3, wave 2 pass 5 G5, wave 2 pass 6 G4, the second series' pass 1 G6, its pass 2 H23, its pass 3 G7, its pass 4 D16, its pass 5 E10a, its pass 6 E10d, the third series' pass 1 the VP9 part of E10c, its pass 2 the VC-1 part, its pass 3 the HEVC part, its pass 4 E10f, its pass 5 the H.264 part of E10e, its pass 6 the HEVC part of E10e. These are implementable parts of the document, not hardware gaps: the unit is incomplete until they exist |
| SOR clock parents | `IResourceControl` has no parent selection (R7). The SOR takes an `INvTegraClockParents` (sor <- safe/pad, out <- parent); without one the parent switches are skipped and the clocks stay as the firmware left them. NvTegraSorTest checks every switch through a fake. |
| SOR I/O pad names | The PMC pad is powered through `power_on`/`power_off` of the SOR's device with the domain name `hdmi-dp<index>` (Tegra186/194), `hdmi` (Tegra210 SOR1) or `lvds` (Tegra124/132, Tegra210 SOR); the document names the pads, not how the platform exposes them. |
| SCDC offsets | TMDS_CONFIG 0x20 (bit 1 clock ratio 1/40, bit 0 scrambling enable), SCRAMBLER_STATUS 0x21 bit 0, DDC address 0x54: from the HDMI 2.0 specification (12.11 names the steps, not the offsets). A mode from 340 MHz on a sink without SCDC, or with no DDC bus, is refused (EINVAL). |
| SOR DP training details | Swing/pre-emphasis "max reached" flags are set at level 3; post cursor is taken from ADJUST_REQUEST_POST_CURSOR2 (0x20C) and written to TRAINING_LANE0_1_SET2 (0x10F) only at 5.4 Gbps on DPCD 1.2+ sinks, and LANE_POSTCURSOR0 only with TPS3. A training that fails at every rate leaves the link configured at the chosen rate and the output running, with status `running (DP, link training failed)` (12.11 step 15). A downgraded rate that no longer carries the mode fails the enable with ERANGE and is undone. Needs a hardware test. |
| SOR eDP panel order | The panel is prepared before the AUX probe (an eDP sink answers AUX only when powered) and enabled last; the document gives the panel hooks without their place among the steps. |
| HDCP: DisplayPort repeaters | Refused with EOPNOTSUPP before the keys are loaded. Their V' check needs M0, and the DP column of 12.13 has no CMODE or MPRIME register; the downstream driver (`dphdcp.c`, consulted for this fact) hands that check to the TSEC firmware, which the host cannot drive (section 1.3). A DP sink that is not a repeater is authenticated. |
| HDCP: M0 for HDMI repeaters | M0 is read as 12.13 step 9 says (CMODE = TMDS0_LINK0 \| READ_M, MPRIME_VALID, MPRIME). The document does not say what starts the computation; the downstream driver (consulted) writes Cn and then Cksv and waits 50 ms after MPRIME_VALID, so the driver writes Cn = 0 and Cksv = 0 (LSB then MSB) and waits 50 ms. Whether MPRIME with Cksv 0 is the plain M0 the V' check needs is a hardware question: a repeater whose V' never matches would show it. |
| HDCP: register halves and timeouts | MSB = bits 63:32 and LSB = bits 31:0 of AN, AKSV, BKSV (REPEATER at MSB bit 31), MPRIME, CN, CKSV, CS; the LSB is written before the MSB; R0_VALID, MPRIME_VALID and SPRIME_VALID are polled like AN_VALID (13 polls 10 us apart). The document gives the halves' names and only the AN_VALID poll; these were taken from the downstream driver (consulted). |
| HDCP: receiver register bits | BCAPS READY (bit 5) and 1.1_FEATURES (bit 1), Ainfo ENABLE_1.1_FEATURES (bit 1), BSTATUS DEVICE_COUNT 6:0, MAX_DEVS_EXCEEDED 7, DEPTH 10:8, MAX_CASCADE_EXCEEDED 11, and the 5 s limit for the KSV list are from the HDCP 1.4 specification (12.13 names the registers and the REPEATER bit only). |
| HDCP: SRM | The caller hands `set_revocation_list` the revoked KSVs of an SRM it has checked. Parsing an SRM and checking its DSA signature need the DCP LLC public key, which the document does not give; there is no SRM source in this system to take it from. |
| HDCP: key material | The KFUSE words exist only on the stack of the key load and are wiped after it (and after a failed KFUSE read). The KFUSE clock is named `kfuse` and its registers are taken as byte offsets (12.13 gives the values without saying); CG1 (sensing enable "on some SoCs") is not written, since the document names neither the SoCs nor the value. |
| HDCP and the output | The HDCP object touches only HDCP words and checks the output's `enabled()` before every call; the output must not be disabled while an HDCP call runs (the platform instance of D15 orders them: HDCP disabled first). |
| LVDS steps | "Select the SOR clock (1)" of step 14 is the SOR clock on its pad parent (`sor <- pad`), as in the DP enable; the disable also detaches the SOR and clears the head's SOR_ENABLE (the document lists only the clock, power, clock-off and reset steps). Link B (dual-link panels) is not described and is not driven. |
| SOR audio off and DVI | Audio is stopped by its infoframe only (the document gives no other audio-off step); DP audio is not described and is not written. A DVI sink on the SOR still gets HDMI framing (12.11 sets HDMI_CTRL ENABLE unconditionally). |
| `NvTegraDpaux` as the SOR's AUX | The SOR takes an `INvTegraSorAux` (`IDpcdAux` plus `aux_enable`/`aux_disable`); the adapter from `NvTegraDpaux` (pad mode AUX, power down) is `NvTegraSorAuxChannel` (`NvTegraAuxBridge`), built by D15. |
| DSI peripheral timeout (DSI_TIMEOUT_1 PR) | 12.9 quotes the reference's "2 ms peripheral timeout" as PR(2 x bclk / 512 x 1000); evaluated left to right with bclk in Hz (as the reference does) the value is about 2 s and overflows the 16-bit field. The unit writes the 2 ms the comment means, 2 x bclk / 512 / 1000 (435 at 1080p60 RGB888 on four lanes), capped at 0xffff. Needs a hardware test. |
| DSI transfer while the video runs | 12.9 host-transfer step 5 writes DSI_CONTROL = LANES(0) \| HOST_ENABLE, which clears VIDEO_ENABLE; the panel's enable hook sends its display-on command after the video starts. The unit puts DSI_CONTROL and DSI_HOST_CONTROL back after such a transfer. Whether the controller interleaves host packets with a running video stream is not documented; needs a hardware test. |
| DSI ganged mode | Each controller takes the panel's lane count, so the clock formulas, the SOL delay and the timeouts count both controllers' lanes (as the reference's lane sum does). The video lengths are the halved byte counts (12.9 step 4: "halved when ganged"), halved after the mul/div ratio and before the sync width is added to the back porch without sync pulses; the document does not fix that order (it changes a result by at most one byte). Both halves are hdisplay / 2 wide; an odd width is refused. Never run on two controllers. |
| DSI command mode frames | 12.9 describes the controller side only (DCS_ENABLE, DCS_CMDS, the packet lengths); the DC stays in continuous display mode, as in the reference. No tearing-effect or per-frame trigger is described, so none is used. |
| DSI response trigger words | A first RD_DATA word other than 0x84 (acknowledge) or 0x87 (escape mode entry) is counted (`unknown_triggers()`) and the response is still decoded, as the reference only logs it. |
| DSI devicetree | The DSI controllers are not yet built from their nodes (`nvidia,ganged-mode`, `nvidia,mipi-calibrate`, the panel): the platform display instance (D15) does not build them: see "Display: DSI, RGB, LVDS and MIPI not built". The panel side is the `INvTegraDsiPanel` interface; no panel driver exists in this unit. |
| Display: DSI, RGB, LVDS and MIPI not built | A DSI, RGB or LVDS panel's timings, lanes and power sequence are in a panel child node or come from a panel driver; `IPlatformBus` gives a node's properties and phandles but not its child nodes, and there is no panel driver (R12). Without timings no mode can be shown, so these outputs are not built; the MIPI calibration block is needed only by DSI and is not claimed either. A SOR whose `nvidia,interface`/pad is LVDS is noted in the status ("LVDS not driven"). |
| Display: HDMI hot plug and DDC | The HDMI connector's DDC is an I2C controller (`nvidia,ddc-i2c-bus`) and its hot plug a GPIO (`nvidia,hpd-gpio`); no I2C bus or GPIO service exists for the platform bus (R11). The SOR HDMI and HDMI block connectors are listed (`HDMI-1`), detect nothing and say "no DDC bus" in their status. Their enable path (EDID, SCDC, ELD, infoframes) is tested with a scripted DDC bus. |
| Display: HDCP | No upper interface (`FramebufferGpu`, `IMonitorSource`, the DRM device) asks for content protection, so the platform display does not build `NvTegraHdcp` for its outputs. The HDCP objects and their links exist (D14). |
| Display: the eDP panel | `NvTegraPanel` turns the panel node's `power` supply on and off; its enable GPIO and backlight PWM are left as the boot loader set them (no GPIO service, R11). A missing or unsupported supply counts as on. |
| Display: devicetree property names | `nvidia,head`, `nvidia,dpaux`, `nvidia,panel`, `nvidia,interface` and `nvidia,xbar-cfg` are the upstream binding's names; the document does not name the properties. A SOR whose `nvidia,dpaux` phandle names no node, or whose DPAUX block does not start, is left out and named in the status. |
| Display: one head, one connector | The display is offered on the first head, with one connector shown at a time (`IMonitorSource::set_display_mode` chooses it); the other heads are powered once at start (the DC reset that frees 26/27) and stay off. A second display needs a multi-display upper interface (`supports_multiple_displays()` is false). |
| Display: the DC reset at start | 6.4 frees syncpoints 26/27 "after the DC reset"; the platform display runs one power-get/put cycle of every head at start for that reset, also when the boot loader left a head on (its picture goes dark until the mode is set). |
| Display: DVI sinks on the SOR | `NvTegraSorHdmiSink` has no DVI flag, so a DVI monitor on the SOR also gets HDMI infoframes (as recorded under "SOR audio off and DVI"); the HDMI block has one and gets `dvi = !sink.hdmi`. |
| Display: the platform display on the desktop | The instance's `display()` is the display; whether the AArch64 image's desktop takes it as its screen is up to `src/Hardware/Driver` (R13). |
| MLOCKs on HW05 | Section 5.2 gives MLOCK and MLOCK_OWNER for HW01-04; HW05 uses the same offsets on the strength of "the other registers keep the HW01 offsets". |
| CF_SETUP limit, CFPEEK_PTRS | The CF_SETUP limit is taken as inclusive. The CFPEEK_PTRS fields are not documented: the dump keeps the raw value and reads the slice from its base. |
| HW06+ FIFO peek | The CMDFIFO_PEEK field layout is not documented, so it is not used; CMDFIFO_RDATA is not read because a read may pop the FIFO. The HW06+ dump has the DMA registers, CMDP_OFFSET/CLASS and CHANNELSTAT. |
| MLOCK timeout factor | The per-engine factor is unknown; MLOCK_TIMEOUT = host1x kHz x 16 ms (factor 1), written only when the instance has the hypervisor aperture ("owns the engines"). |
| MLOCKs held by a hung channel | On HW01-05 the timeout recovery (and stop with jobs queued) writes 0 to every MLOCK whose MLOCK_OWNER says the channel holds it. The document does not describe this; it is the unit's decision, so a hung gather cannot keep an engine locked. |
| Modifiers decoded | LINEAR, TEGRA_TILED and 16BX2_BLOCK(0..5) (BLOCK_LINEAR_2D with kind 0, generation 0, no compression); the sector-layout bit only on Tegra194 and only with block-linear. Other BLOCK_LINEAR_2D values are refused, as the display can scan out no other. |
| DP TU approximation with polarity 1 | 12.11 step 3 writes the polarity-1 approximation as "active_count + (active_frac x (f - 1)) x f / (active_frac x f)", which can be read with the division applying to the sum or to the second term only. The unit divides the whole sum, as the reference driver does (resolved against it). Read that way the approximation is far below active_sym, the error is positive and a polarity-1 candidate is never accepted, so only polarity-0 TU sizes are chosen. Whether that is what the hardware expects needs a DP link test on hardware. |
| Memory without an IOMMU | Until R5 gives the unit an IOMMU service (`set_nv_tegra_iommu`), a GEM object is one block of device memory (below 4 GiB unless the host1x DMA mask is wider), and a channel mapping's IOVA is its bus address; CHANNEL_MAP refuses (ENOMEM) a buffer outside the DMA mask. The IOMMU path is tested against `tests/FakeNvTegraSmmu.hpp` only. |
| IOMMU: contiguous buffers | GEM objects, firmware images and the framebuffer stay physically contiguous even with an IOMMU (DmaBuffer has no scattered allocation; R16 would be needed for a CPU view of scattered pages): the IOMMU then adds isolation and a common address space, not relief from fragmentation. A buffer is aligned to the shared domain's page; a context domain whose page is larger than the shared one's refuses (ENOMEM) the map of a buffer not aligned to it. |
| IOMMU: host1x's own fetches | The push buffers and the copied gathers are fetched by host1x with its own stream ID; the unit gives them bus addresses and does not attach host1x to the shared domain (its `iommus` only names the IOMMU the shared domain is built on). The IOMMU layer must therefore leave host1x's stream ID in bypass (or identity-mapped), as it is without R5. |
| IOMMU: context-device policy | 9.1 says each context device has its own stream ID from `iommu-map` and that a process's buffers are mapped in a separate context; it does not say how many ids an entry covers or what happens when every device is taken. The unit makes one context device per id of every entry (one per entry for the usual length 1), keys contexts by process only (all its channels share one, whichever engine), and refuses CHANNEL_OPEN with EBUSY when every device is held by another process (no silent fallback to the shared stream ID). `#iommu-cells` is taken as 1 (the Tegra186+ ARM SMMU's). Context devices behind a different IOMMU from the engine are not refused by the unit; the IOMMU layer's attach decides. |
| IOMMU: shared domain on one IOMMU | The shared domain is built on host1x's `iommus` provider, else the first engine's or head's; a client behind another IOMMU (or with no `iommus`, or whose attach is refused) stays outside and sees bus addresses, which keeps it working but not translated. Only the head the display shows on is attached; the other heads fetch nothing. Tegra20's GART is never used (9.1). |
| CHANNEL_SUBMIT target offsets | The reference leaves it as a TODO; the unit refuses (EINVAL) a buffer relocation whose target offset lies outside the mapping. |
| SYNCPT_INCR scope | The reference increments any syncpoint; the unit allows only the syncpoints of the file's legacy contexts and its SYNCPOINT_ALLOCATE ones (EINVAL otherwise), so one process cannot complete another's work. SYNCPT_READ and SYNCPT_WAIT accept any syncpoint of this OS's range. |
| Legacy SUBMIT syncpoint | A syncpoint that is not allocated is ENOENT; an allocated one that is not the context's own is EINVAL. A cmdbuf of 0 words is refused (EINVAL). Relocations patch the firewall's copy of the gathers, never the user's buffer. |
| GEM_CREATE size 0 | Refused with EINVAL (the reference's shmem path refuses it further down). |
| Engine versions | 1.1 and 13: NVENC 0x21/0x18/0x19/0x23, OFA 0x23, NVJPG and NVJPG1 on Tegra234 0x23. Which engines exist is up to the engine units (`add_client`). |
| Busy channel | A submit that finds the push buffer or the job queue full waits (polling where no thread pumps) up to 10 s for room, then returns EBUSY. A locked syncpoint (an earlier job on it was cancelled) is EPERM, as host1x_cdma_begin returns. |
| DRM syncobjs | CHANNEL_SUBMIT's syncobj_in/out go through `INvTegraSyncobjs`; without it any non-zero handle is ENOENT. A host1x in-fence that is not yet signalled becomes a leading wait in the job; other fences are waited for by the syncobj service (10 s, ETIMEDOUT). |
| INCR_SYNCPT condition 4 | The document marks it "needs a hardware test" (section 19): used exactly as the reference uses it (twice per HW06+ job, each followed by a host wait). The model treats it as "the engine is idle", which it always is at that point. |
| Gather filter opcode set | No public source (section 19). The filter is enabled as documented, and the unit keeps its own software firewall in front of it. The model refuses RESTART, GATHER, SETSTRMID, SETAPPID, GATHER_W, RESTART_W and EXTEND inside a filtered gather (a guess at the set). |
| Gather filter register on HW05 | Section 10.7 places the HW05 bitmap at 0x2020, section 7.1 step 8 uses CHANNELCTRL bit 2 on HW04/05. The unit follows 7.1 (CHANNELCTRL on HW04 and HW05); the hardware test would settle which Tegra210 honours. |
| HW07 hypervisor offsets | Section 5.2 lists SYNCPT_PROT_EN and CH_KERNEL_FILTER_GBUFFER for HW06, HW08 and HW10 only. The unit uses the HW06 offsets on HW07 (the Tegra194 stream-ID table shares Tegra186's register range); unverified. |
| HW10 VM-region sync offsets | Section 5.2 groups HW08 and HW10 in one column; HW10 uses those. |
| 64-bit status reads | Section 14.1 says a line reads two status words with one 64-bit access; section 5 says every host1x register is accessed with 32-bit loads. The unit keeps the per-line word assignment of 14.1 but reads each word with a 32-bit access, which also avoids the Tegra186/194 alignment quirk (16). |
| Relative waits on HW06+ | A WAIT_SYNCPT_RELATIVE value counts the job's own increments; on HW06+ the leading condition-4 increment comes first, so the absolute threshold is start + 1 + value there (start + value on HW01-05). The document does not spell out the HW06+ case. |
| host1x firewall details the document leaves open | IMM to an address register is refused (its data sits in the opcode word, so no relocation can patch it); every relocation must be consumed (one that points at a word that is not an address-register write is refused). |
| DRM firewall address check | A value written to an address register is compared as written (after relocation, before any shift is undone) with the job's mappings, as section 10.7 states it. |
| No address registers for the Falcon classes | Section 11.3 says buffer addresses go through UCLASS_METHOD_DATA as IOVA >> 8, but gives no rule for which method data is an address; the firewalls check only opcodes and classes for VIC, NVDEC and NVJPG. |
| host1x clock rate unknown | HW01-05 need the clock rate for USEC_CLK; when the resource control reports 0, start fails ("host1x clock rate unknown") instead of guessing. |
| A freed syncpoint's max | The document does not say what happens to the max of a locked syncpoint whose cancelled jobs never increment it. `free()` sets the max back to the hardware value, so the next owner's first job does not wait for increments that will never come. |
| Clocks and resets the platform cannot switch | A clock or reset call that answers Unsupported (firmware-owned, BPMP) is taken as already in the wanted state; the status text then ends in ", power left to the firmware". Any other failure stops start() and undoes what was done. |
| poll() during power changes | `NvTegraHost1x::poll()` does nothing while start, stop, suspend or resume holds the device, so no register is read while the clock may be off; the waits and the housekeeping thread poll again. |
| HDMI infoframe helper on AArch64 | `NvTegraInfoframe.cpp` calls `Hdmi::avi_infoframe` from `src/Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.cpp`, which is not in the AArch64 kernel's source list (`cmake/aarch64.cmake`, owned elsewhere): without it the AArch64 image does not link once this unit is listed. Integration request R10. The host tests list it in `Driver.unit`. (Vc4Display and QcomDisplay filed the same request.) |
| MIPI and DPAUX nodes | The platform display instance (D15) builds the `nvidia,tegra*-dpaux` nodes (started on demand through a SOR's `nvidia,dpaux` phandle). The `nvidia,tegra*-mipi` calibration block is needed only by DSI, which is not built (see "Display: DSI, RGB, LVDS and MIPI not built"), so `NvTegraMipi` is not built from the devicetree. |
| Firmware on AArch64 | `services.firmware` is null on the AArch64 image (contract section 12): VIC, NVDEC (Tegra210-194), NVJPG, NVENC and OFA cannot boot there, and CHANNEL_OPEN of their class returns ENOENT with the image's name in the engine's status. gr2d, gr3d and the Tegra234 NVDEC need no file. |
| Tegra264 VIC image load | 8.4 gives only the RISC-V start. The unit runs 8.3 steps 1 to 7 with the code and data of the `.desc` file and DMATRFBASE = the image's address (offset 0), writes DEBUGINFO = 0xabcd1234 before the load, and waits for RISCV_CPUCTL.ACTIVE_STAT before polling DEBUGINFO (taken from mainline's falcon_boot to settle what the document leaves open); needs a hardware test. |
| Unaligned image addresses | DMATRFBASE, VIC_SET_FCE_UCODE_OFFSET and the boot-ROM address pairs take an address >> 8. An image whose OS data offset or FCE data offset is not 256-byte aligned, or a carveout address that is not, is refused (EINVAL) instead of being cut off; the reference shifts without a check. |
| Engine clocks by name | gr2d, gr3d, VIC, NVJPG, NVENC and OFA enable every clock their node lists, in order (an unnamed clock only as the first: IResourceControl names a clock by its binding name); NVDEC enables "nvdec" (Tegra234 also "fuse" and "tsec_pka") as 7.5 names them. gr3d powers every power domain its node lists; a node without domains leaves the partition to the platform. |
| NVENC, OFA, NVJPG1 power and stream IDs | Section 13 says only "as VIC/NVDEC on Falcon". The unit follows nv-oot (consulted for this): the clock, 10 us (NVJPG and NVJPG1: 20 us, as NVJPG), the boot; off: the clock. No reset. TRANSCFG and THI_STREAMID0 only (5.8); VIC and NVDEC also set THI_STREAMID1 (7.5). Their compatibles (`nvidia,tegra{210,186,194,234}-nvenc`, `nvidia,tegra234-ofa`) are not listed in 1.2. NVJPG1 is the `nvidia,tegra234-nvjpg` node whose `nvidia,host1x-class` is 0x07; a class property that does not belong to the engine leaves the node alone. |
| Activity monitor | 5.8 gives ACTIVE_MASK and ACTIVE_BORPS values, written after the boot on Tegra234 (nv-oot's chip; as methods 0xCA/0xCB on the RISC-V NVDEC). The WEIGHT comes from host1x's actmon, which the document does not describe, so it is not written and no engine frequency scaling exists. |
| OFA safety RAM poll | The document gives no timeout: the unit polls every 10 us for 100 ms (status "ofa: safety RAM did not become idle"). |
| NVDEC Tegra234 order and stream ID | The unit writes PG1, PG, the CG list, SLCG_CTRL and RISCV_CG after the OS stage, then the activity monitor methods, as nv-oot does. The boot-ROM path programs no TRANSCFG or THI stream ID (neither driver does). The reset pulse has no wait between assert and release (none documented). |
| VIC context isolation | `NvTegraEngine::context_isolation()` implements the rule of 7.5 (stream IDs and RISC-V or new Falcon firmware); nothing uses it until the per-process memory contexts of H23 exist. |
| Engines and system sleep | A DRM call that needs an engine's power between suspend() and resume() is refused with EBUSY. A used engine whose boot fails on resume stays off (the instance's status says "an engine did not boot"); its next CHANNEL_OPEN tries again. |
| The engine model | `tests/FakeNvTegraEngine.hpp` was written by the same agent as the driver, from the same sections; its assumptions are listed at the top of the file. It checks the DMA source against the arena, the core memory contents, the start conditions and the boot-ROM register state. |
| The display model | `tests/FakeNvTegraDisplay.hpp` was written by the same agent as the display code, from the same sections: what the tests prove is that the driver agrees with the document as that agent read it. It keeps assembly and active copies, latches only the groups that got UPDATE then ACT_REQ, serves READ_MUX reads from the active copy, decodes window apertures (0x200/0x300 per window), refuses logical window offsets on the head aperture, a write by a head that does not own an nvdisplay window or to a group in reset, and any access to a head without clock or out of reset. NvTegraDcTest checks the generated offsets against literal values so the two cannot drift together. |
| DC power partition | 7.2 describes the DIS/DISB partition sequence of Tegra114-210 in terms of the PMC. The unit expresses it through IResourceControl: clock "dc", reset "dc" asserted, `power_on` of the node's power domain, reset "dc" released (off: reset, `power_off`, clock). A node that names no power domain (the Tegra114-210 devicetrees) powers the device's only domain; NotFound there is taken as "left to the platform". |
| Clock parents | 12.6 chooses the DC clock's parent (PLL_D/PLL_D2 for HDMI and DSI, PLL_P for RGB panels). IResourceControl has no set_parent and cannot say which parent a clock has: the head sets the "parent" clock's rate and then the "dc" rate; `rgb_clock()` takes whether the parent is PLL_D from the caller. Integration request below. |
| Interlaced modes | The interlace registers are written to 0 (progressive); an interlaced mode is refused with EINVAL. 7.2 gives the interlace register words but not the field timing values. |
| Formats | RGBX8888 and BGRX8888 are programmed as X8B8G8R8 (0x41) and X8R8G8B8 (0x42), the values 12.1's table lists for the equivalent DRM codes. An opaque format without an alpha twin on a legacy-blending chip (XBGR1555 on Tegra114) keeps its depth and is opaque. Legacy window A takes only the primary format list; windows B and C the overlay list. |
| Addresses on Tegra124-210 | The legacy controller has HI address words on block-linear chips (34-bit addresses); the unit writes them on Tegra124+ and checks every address against 32 (Tegra20-114), 34 (Tegra124-210) or 39 bits (nvdisplay; 40 with the Tegra194 sector bit). The document does not say whether Tegra124's HI words exist on every window; needs a hardware test. |
| Memory bandwidth | The feature table's `has_win_b_vfilter_mem_client` and `plane_tiled_memory_bandwidth_x2` are kept but not used: the document gives no bandwidth formula and no memory-controller interface exists, so no memory-client bandwidth is requested. |
| nvdisplay scaler | Taps (5 or 2 from CAPC/CAPE, refused above both) are written and checked only when the window scales; an unscaled window gets no taps. A downscale of 256:1 or more is refused (the 8.24 phase increment does not fit). COEFF_DATA takes the low 10 bits of each 32-bit coefficient word of Tegra.Tables.md, as 7.3 writes it. |
| New blending of opaque formats | 12.3 gives one MATCH/NOMATCH value (0x265) for every window; the unit uses it for opaque formats too. |
| Window ownership | A window owned by another head is EBUSY. Assigning a window powers the head of its group (kWindowGroupHead) and releases the group's reset on its first user; releasing reverses both. Lock order: a head's lock, then any head's power lock, then the hub's lock; nothing that holds the hub's lock takes a head's lock (NvTegraDcThreadsTest). |
| Commit timeouts | nvdisplay window and hub updates poll every 200 us for 1 s, legacy stops poll the active DISP_CTRL_MODE every 1.5 ms for 100 ms (7.2, 6.2); a timeout returns ETIMEDOUT, the window assignment is given back, and disable() powers the head down all the same. |
| Output LUT | `set_output_lut` takes the bus address of a LUT the caller filled (kDefaultOutputLut is the default); the address is only range-checked (40 bits) because the unit allocates no display memory itself yet. |
| Vblank syncpoint on HW01/02 | `NvTegraSyncpoints` keeps syncpoints 26/27 reserved until the DCs are reset (H8); the platform display gives them back after every head's reset (`release_vblank_reservation`, NvTegraDisplayTest on Tegra20). |
| HDMI audio rates | N/CTS (12.8) is computed for the seven rates of the FS table (32, 44.1, 48, 88.2, 96, 176.4, 192 kHz); another rate (from the HDA scratch or `set_audio_params`) makes the audio set-up fail and the sink stays without audio. The FS tables are written during the audio set-up, after HBR. |
| HDMI audio enable | Audio is enabled only after a set-up succeeded. A sink brought up as DVI because the audio set-up failed is switched to HDMI (HDMI_CTRL ENABLE, AVI and stereo frames) when a later HDA scratch event sets audio up; a channel-count change rewrites the audio infoframe. The audio infoframe uses subpack 0 only (its 10 bytes fit), and its CA byte is 0 for more than two channels (no speaker allocation from the ELD). |
| HDMI MAX_AC_PACKET and pulse 2 | MAX_AC_PACKET is clamped to 0..31; a mode whose pulse-2 start would be below 0 is refused (EINVAL). |
| HDMI clocks | The "hdmi" module clock is set to the pixel clock; REFCLK uses its rate as read back, or the pixel clock when the rate is unknown. On Tegra20/30 the DC's operating point follows the pixel clock (`set_operating_point(dc, pixel, 0)`, the voltage left to the platform). The supplies "hdmi", "pll" and "vdd" are enabled at power-up when they are listed (NotFound is tolerated). |
| HDMI ACR and ELD | ACR_0441_SUBPACK_LOW takes CTS in its CTS field (bits 31:8); the ELD written to the HDA is truncated to 96 bytes (12.10). |
| DISP_WIN_OPTIONS latch | The display model latches DISP_WIN_OPTIONS (0x402) with the general ACT_REQ as well as with the cursor group; the document names it among the cursor-group registers only. |
| MIPI clock-lane words | The document lists DSIA_CLK, DSIB_CLK, CSIAB_CLK, CSICD_CLK, CSIE_CLK for words 0x19-0x1d without pairing them on Tegra210; the unit takes 0x19 DSIA, 0x1a DSIB, 0x1b CSIAB, 0x1c CSICD/DSIC, 0x1d CSIE/DSID (resolved against the reference driver's register names). A clock-lane word shared by two pads (CSIA/CSIB, CSIC/CSID) is selected when either pad is requested; the reference zeroes it when the pad listed first is not requested. |
| MIPI clock | The block's clock is enabled around each register sequence (power-up, power-down, calibration) and is not named (the binding has one clock). A client must hold a reference (`get`) to calibrate (EPERM otherwise). |
| DPAUX pad values | DRVI 0x18 (Tegra124/132), 0x30 (Tegra210/186), 0x2c (Tegra194); CMH 2, DRVZ 4 on every SoC (12.12). Tegra234/264 DPAUX goes through the DCE (D16). |
| DPAUX replies | A reply type other than ACK, NACK, DEFER, I2C NACK, I2C DEFER is EIO; an acknowledged read that returned another number of bytes than asked is EBUSY (retried by `dpcd_read`). The sink IRQ event is counted, not acted on (no MST or sink-IRQ handling: the document describes neither). `dpcd_read`/`dpcd_write` retry 32 times with 500 us between tries. |
| GPU: PMC clamp and SoC fuses | The POWERGATE_3D clamp is removed through `INvTegraPmc` (R15) and the speedo value, speedo id and FUSE_RESERVED_CALIB0 come from `INvTegraSocFuses` (R14); neither exists on the platform yet. Without a PMC a node with no power domain fails power-up with ENODEV; without fuses the GPU powers up but `clocks_init` returns ENODEV on GK20A and GM20B (no voltage table). |
| GPU: IOMMU | 7.7 step 4 attaches an IOMMU paging domain when there is one: there is no SMMU domain service (R5), so the GPU sees bus addresses below its DMA mask (`dma_bits()`). `NvTegraGpuMemory` implements both cases (G4); the IOMMU path is tested against `FakeNvTegraIommu` only. |
| GPU: "gpu" clock maximum | Step 3 asks `clock_set_rate(gpu, UINT64_MAX)` and relies on the platform rounding down to the clock's maximum: `IResourceControl` has no "maximum rate" query. |
| GPU: GPCPLL details the document leaves open | VCODIV "= 1" after programming is taken as the /1 encoding (field value 0, 5.9 gives 0 = /1, 2 = /2). The GM20B M and N ranges are those of GK20A (15.2 gives GM20B only VCO, U and PL). SDM_DIN_NEW receives the 8-bit sdm_din in its low bits (bits 15:8). In the safe slide, "the minimum N" is the larger of the N limit and N_lo (the lowest N inside the VCO range): with the plain N limit a 691.2 MHz state slid to N 32, below the VCO minimum (found by NvTegraGpuThreadsTest). The NA fixed M uses the document's formula ceil(max U / parent); when no candidate exists at that M the plain search is used. The glitchless PL change writes the intermediate PL with no wait. GPCPLL_CFG read-modify-writes never write back the read-only LOCK bit. |
| GPU: NA current voltage | The regulator's present voltage cannot be read (`IResourceControl` has no getter): the NA init sets the first state's voltage and calibrates at it. |
| GPU: scaling policy | 15.5 describes two policies; the unit runs the "devfreq" on-demand one (up 45 %, down differential 5 %), with the standard on-demand rule for the middle band (frequency x load / (up - differential / 2)). nouveau's PMU 70 % target policy is not written. Only the host's counters 0 and 4 are programmed: counters 1, 2, 3 and 6 feed the PMU firmware's own load tasks, which the unit does not use (G6 runs the PMU RTOS only for the ACR). The GPU's power-down does not assert the reset (7.7 lists only the clocks and the supply). |
| GPU memory: write-combined CPU mappings | 9.4 says nouveau maps instance objects write-combined. The kernel maps RAM 1:1 and cacheable and has no write-combined mapping, so `NvTegraGpuMemory` uses cacheable memory with explicit maintenance instead: every acquire drops the CPU's lines of the object, every release after a write cleans them (`dma_clean`, which ends with `dsb sy`, the write barrier). The GPU sees the same bytes; the cost is the cache maintenance. With R16 the mapper is asked for a write-combined mapping and the maintenance stays (it is harmless there). |
| GPU memory: scattered pages need R16 | With an IOMMU but no CPU mapper (R16 not applied), an object is one contiguous block whose pages are still mapped one by one into the IOMMU: the 1:1 kernel mapping is the only CPU view of memory, so scattered pages could not be seen as one object. The LRU of 9.4 then has nothing to recycle (every object is permanently visible). |
| GPU memory: GK20A flush page | 9.4 names the system-memory flush page only for GM20B and GP10B (the GM200 fb sequence); GK20A's `fb_init` writes only the 128 KiB big-page select (0x100c80 bit 0) and no flush page. Needs a hardware check. |
| GPU memory: big-page choice | GM20B: 9.4 allows 64 or 128 KiB; the unit selects big pages per instance (0x100c80 bits 12:11) and gives its address spaces 64 KiB, which MemoryAndFifo's PDB then marks (bit 11). GP10B uses the same per-instance setting with the GP100 layout's 64 KiB big pages. The "big pages off without an IOMMU when the CPU page is below 64 KiB" rule (Tegra.IntegratedGpus.md 8.1) is GV11B/GA10B's (G8). |
| GPU memory: table cleaning | `tables_written` (called once per MemoryAndFifo map/unmap) cleans every live page table, since the walker does not say which it wrote; correct but proportional to the tables in use. |
| GPU units: compression | No compression tag RAM is allocated on GK20A, GM20B or GP10B, so the tag base registers get 0 and compression stays off (kinds with compression must not be offered by G4/G7). The document and its family documents allocate the tag RAM in VRAM, which these GPUs do not have; nouveau allocates none without VRAM (`ltc/gf100.c`, consulted for this fact). nvgpu's GP10B sizing (MaxwellPascal.md 7.5) would need a system-memory backing store and the carveout of H23. |
| GR: GK20A rules | 11.4 says GK20A follows GK104; the unit takes from NVE0Kepler.md the GK104 floorsweeping (0x419f78 bits 0 and 3 cleared, one PPC per GPC, alpha/beta tables, a zero skip table) and adds GK20A's 0x5044b0 bit 27. The zcull map covers the TPC total rounded up to 32 tiles (GP10B: gpc_max x tpc_max rounded to 8); tiles past the TPC total contribute 0. Needs a hardware test. |
| GR: GP10B 0x419a3c | MaxwellPascal.md lists a 0x419a3c fix-up for "GM200..GP108" in one place and not in GP10B's own step list; the unit does not write it on GP10B (the document is ambiguous; needs a hardware test). |
| GR: ENGINE_STATUS index | Idle waits read the FIFO engine status of engine 0 (0x002640) as GR's, which is the device-info order of every Kepler/Maxwell/Pascal Tegra; the unit does not read the device-info table (that is MemoryAndFifo's and the GPU instance's, G7). |
| GR: GM20B GPCCS | 8.5 lists GPCCS among the ACR-managed falcons; MaxwellPascal.md 7.10 step 1 and the Falcon unit's firmware table say GM20B's ACR manages only FECS and the host loads GPCCS by PIO. The unit follows the latter (the one NVIDIA's GM20B firmware files support: there is no gm20b/gr/gpccs_bl.bin or gpccs_sig.bin). |
| GR: ZBC defaults | Colour 1..4 (zero, unorm one, float 0, float 1) and depth 1..2 (0.0, 1.0); the other entries are written with the invalid format and zero data. GP10B's GR-side stencil table is not written (the stencil ZBC is listed for GP102+; the L2 side of G5 has it). |
| GR: context buffer reserve | The golden image starts 0x80000 into the context buffer on all three chips (NVE0Kepler.md 11.5; MaxwellPascal.md gives no other value). |
| ACR: PMU descriptor version | pmu/desc.bin is parsed as descriptor version 0 (the GM20B/GP10B files carry no version field; 8.5 names the v0 layout). |
| ACR: bounds after the HS run | The carve-out bounds are read before the blob is written (the blob's descriptors are for its start) and compared again after the HS ACR: other bounds fail the boot (EIO), stricter than the Falcon unit's Tegra path, which only reports them. |
| GR and ACR memory | The golden context's instance block and buffers and the ACR's blob, HS copy and instance block are lent by `NvTegraGpuDevice` (G7) from `NvTegraGpuMemory`, mapped 1:1 (GPU VA = GPU address) in one kernel address space over [0, 2 << iommu_bit) (the IOMMU bit doubles the space so both the bus and the IOMMU aperture fit). The document gives no kernel VA layout for these GPUs; an identity layout keeps the ACR's physical descriptors and the GPU VAs equal. |
| GPU: no 3D device on AArch64 | `hardware::gpu::IGraphicsDevice` (`src/Hardware/GraphicsProcessingUnit/IGraphicsDevice.hpp`) takes `float` parameters (sampler LOD, depth range, clear values); the AArch64 kernel is built with `-mgeneral-regs-only`, under which a declaration with a `float` parameter does not compile ("'min_lod' requires 'float' type support, but ABI 'aapcs' does not support it"). This unit is built for AArch64 only, so `NvTegraGpuDevice` offers the shader compiler (`shader_backend()`) and no `graphics_device()` (it returns nullptr). Integration request R17. |
| GPU: no channels | No FIFO channel, runlist or GPFIFO is set up (that belongs to the 3D device, which cannot exist yet), so GR and FIFO interrupts stay masked in the MC and any other pending source is masked when it is first seen (`interrupts_unhandled`). The golden context is generated on the temporary channel of G6 without the FIFO. |
| GPU: shader compiler cost in the host tests | Every `@unit` test links the ShaderIsa unit's sources (`needs`), about a minute more per test build. |
| GPU: firmware reads that cannot allocate | `IFirmwareSource::read` returns only a `bool`, so a read that fails for lack of memory is reported as a missing file (ENOENT, "no firmware: <name>"); NvTegraGpuDeviceTest's allocation walk accepts that. |
| GPU units: ring start waited for | Tegra.md 7.8 acknowledges a restarted ring with "0x12004c \|= 2" straight after the restart's command 4. The unit waits (2 s) until bits 5:0 read 0 (no command pending, MaxwellPascal.md 5.4) after every start, in privring_init too, so the OR cannot form command 6 and ENUM_LTC is read after the enumeration. Needs a hardware test. |
| GPU units: GK20A/GM20B start-up waits | The 20 us after setting the PRIV_RING bit again and the read-backs of PMC_ENABLE are MaxwellPascal.md 6 and 7.3 step 2 (nvgpu); Tegra.md 7.8 gives only the first wait. GM20B's ring master SLCG write (0x1200a8 = 0, nvgpu only) is not done on GM20B, as nouveau does not. |
| GPU units: ring interrupt on GK20A/GM20B | The station error words are read and logged on every chip (MaxwellPascal.md 14.1); nouveau's gk20a handler reads none. Station errors are kept (the last 8, `privring_error`), not printed. |
| GPU units: GP10B ZBC stencil | 0x17e204 (with the index in 0x17e338) is given for GP102+ in MaxwellPascal.md 5.6; nouveau's GP10B LTC uses the same stencil write (`ltc/gp10b.c`, consulted), so the unit offers it on GP10B. |
| DCE: firmware load | 5.6: the DCE firmware is loaded and started by the boot loader (MB1/MB2) on production boards; the unit only waits for SS0 boot complete or READY. Loading it from the CPU (Tegra234 platform data, EVP reset vector) needs the firmware file and an untrusted boot, neither of which exists here; Tegra264 cannot be loaded from the CPU at all. A DCE that never boots fails with `DCE: DCE boot: boot timed out`. |
| DCE: its own SC7 | The admin commands PREPARE_SC7/ENTER_SC7 are named in 5.7, but the document gives no sequence or argument layout, so the unit keeps the DCE running across a system suspend (LOW_POWER_MODE_ENTER only) and, if it finds the DCE's channels gone on resume, bootstraps it again and initialises a fresh RM (DCE_RM_INIT with bInit, the build check and its objects). Needs a hardware test. |
| DCE display: no frame buffer | Mode setting, windows and flips on this display are RM objects (classes 0xC670-0xC67E / 0xC970-0xC97E) driven by an NVKMS-like layer over `rm_alloc`/`rm_control`; DisplayEvo's channel methods are not part of Tegra.Display234.md, so the instance offers no `display()` and no `FramebufferGpu`. The layer above uses `nv_tegra_dce_display(instance)`. |
| DCE: facts taken from reference trees | Consulted, not copied, to settle what the document leaves open: boot commands are sent on mailbox 6 and their replies (type 1) arrive on 7, and a high part is the value >> 20 (nv-oot dce-bootstrap.c, dce-mailbox.c); the admin message is {u32 cmd; pad; args at 8} and the reply {u32 error; pad; results at 8}, IPC_CREATE's argument offsets, SET_LOGGING's (flags 2\|4, 512 KiB, level 0xFFFFFFFF, the stream id) and the 10-50 us after an admin reset (nv-oot dce-admin.c, dce-logging.c, interface headers); the IVC header (tx.count at 0, tx.state at 4, rx.count at 64) and handshake table (Linux drivers/firmware/tegra/ivc.c); DCE_RM_INIT sending the clock limits only on init, GET_BUILD_VERSION_V2 (0x13E, 1032 bytes) compared with NV_VERSION_STRING 620.85.02 with only a warning, LOW_POWER_MODE_ENTER {bInPMTransition, newPMLevel 3 or 7}, the resets pulsed by nv_soc_device_reset (OpenRM dce_client.c, dce_client_rpc.c, nv-platform.c, ctrl0000system.h, ctrl2080internal.h). Each needs a hardware test. |
| DCE: the instance's own RM objects | OpenRM sends LOW_POWER_MODE_ENTER on its internal client/subdevice handles, which the DCE's RM does not report to the CPU. The unit allocates its own client 0xC1D00000 (NV01_ROOT, NV0000_ALLOC_PARAMETERS in the 570 layout, 120 bytes), device 0xDE1D0000 (NV01_DEVICE_0, 56 bytes) and subdevice 0x5D1D0000 (NV20_SUBDEVICE_0) per GspRm.md 17.2 and sends it there. An assumption that needs a hardware test. |
| DCE: DUP_OBJECT | RPC 21 is listed in 6.1, but neither Tegra.Display234.md nor the GspRm documents give its parameters; the unit does not send it. |
| DCE: the mailbox-full IE bits | The document gives the per-mailbox full-interrupt enable (+4) and IE(1) bits 8+i; the unit sets both. Whether a board's HSP needs only one of them is not known. |
| DPAUX interrupt routine | AUX_DONE is taken from the fast routine (registers and atomics only); without a line, the transfer polls DPAUX_INTR_AUX every 50 us. |

## Integration requests

### R1: Wire the Tegra DRM device into the Linux render node
- File: `src/Process/LinuxRenderNode.cpp` (owned elsewhere)
- Change: for a `tegra` DRM device (`nv_tegra_drm_device(instance)` of `NvTegraRegistration.hpp` on the host1x instance), create one
  `NvTegraDrmFile` per open, passing the opening process's thread-group ID as `owner` (its memory context, H23); for each ioctl run `ioctl_plan`/`ioctl_prepare_argument`, call the file and copy `ioctl_result_bytes`
  back; send DRM_IOCTL_GEM_CLOSE to `gem_close`; map `mmap_buffer()` objects on mmap.
- Why: no process can reach the Tegra DRM ioctls without it.
- Without it: every ioctl works and is tested through `NvTegraDrmFile` (NvTegraDrmTest); no process can open the device.

### R2: A user-memory reader for the Tegra DRM file
- File: the process layer that builds the `NvTegraDrmFile` (with R1)
- Change: implement `INvTegraUserMemory::read(uint64_t address, ByteView out)` as copy_from_user, returning false on an unmapped page
  (the file then answers EFAULT).
- Why: SUBMIT and CHANNEL_SUBMIT read their arrays (gathers, relocations, waits, buffers) and the gather data from user pointers.
- Without it: the submit paths run against a test double (NvTegraDrmTest); a real process cannot submit.

### R3: DRM syncobjs
- File: the DRM core (not present), handed to `NvTegraDrmFile` as `INvTegraSyncobjs*`
- Change: implement `INvTegraSyncobjs` (`in_fences`, `exists`, `set_fence`) on the DRM core's syncobj table.
- Why: CHANNEL_SUBMIT's syncobj_in/syncobj_out name DRM syncobjs.
- Without it: a CHANNEL_SUBMIT naming a syncobj returns ENOENT; one without syncobjs works (NvTegraDrmTest).

### R4: CLOCK_MONOTONIC as the Tegra DRM time source
- File: the caller that fills `NvTegraDrmDevice::Config` (`NvTegraRegistration.cpp` takes it from the host services)
- Change: pass the time source processes read as CLOCK_MONOTONIC.
- Why: SYNCPOINT_WAIT's timeout is an absolute CLOCK_MONOTONIC time in ns.
- Without it: SYNCPOINT_WAIT is measured against the kernel time source it is given; tested with the test clock (NvTegraDrmTest).

### R5: SMMU domain service
- File: `src/Hardware/Driver/` or the IOMMU layer
- Change: an interface to create an IOMMU domain shared by several platform devices (attach by stream ID from `iommus`/`iommu-map`),
  map and unmap ranges in it, and create per-process context domains on Tegra186+.
- Why: H23 (section 9.1): the host1x clients share one domain with a 64 MiB carveout, and Tegra186+ isolates processes by context device.
- Interface (in the unit, `NvTegraIommu.hpp`): implement `nv_tegra::INvTegraIommu` (`create_domain(provider phandle)`, `destroy_domain`)
  and `INvTegraIommuDomain` (`page_bytes`, `aperture_start`/`aperture_last`, `map(iova, physical, bytes, access)`, `unmap` with its TLB flush,
  `attach`/`detach` of a master named by an `iommus`-style `PlatformReference`: stream ID on Tegra186+, swgroup on Tegra30-210) over the SMMU
  driver, and call `nv_tegra::set_nv_tegra_iommu(&service)` at boot before the driver host starts platform devices. Leave host1x's own stream
  ID in bypass (its push buffers and gathers use bus addresses).
- Without it: GEM objects are contiguous device memory inside the host1x DMA mask and a channel mapping's IOVA is the bus address;
  CHANNEL_MAP refuses (ENOMEM) a buffer outside the mask; no per-process isolation. Everything on the unit's side is written and tested
  (NvTegraIommuTest).
- Also for G4: the integrated GPU's paging domain (7.7 step 4) behind `nv_tegra::INvTegraGpuIommu` (page size, map, unmap). Without it the
  GPU runs with no IOMMU domain: instance memory is contiguous below the `iommu_bit` DMA mask and GPU addresses are physical.

### R6: Memory-controller carveouts
- File: the Tegra memory-controller driver (not present); `NvTegraRegistration.cpp` passes it as `NvTegraEngine::Config::carveouts`
  once it exists
- Change: implement `INvTegraCarveouts::carveout_base(1, &base)` (the MC register holding it is not in the document).
- Why: the Tegra234 NVDEC firmware lives in MC carveout 1 (8.4).
- Without it: CHANNEL_OPEN of NVDEC on Tegra234 returns ENODEV ("nvdec: carveout 1 unknown (memory controller)"); the boot-ROM path
  is tested with a fake (NvTegraEngineTest).

### R7: Clock parent selection
- File: `src/Hardware/Driver/ResourceControl.hpp` (`IResourceControl`)
- Change: add `[[nodiscard]] virtual ResourceStatus clock_set_parent(const PlatformDevice&, StringView clock, StringView parent) = 0;`
  and `virtual bool clock_parent_is(const PlatformDevice&, StringView clock, StringView parent) = 0;`.
- Why: 12.6 switches the DC clock between PLL_D, PLL_D2 and PLL_P; `rgb_clock()` needs to know whether the parent is PLL_D.
- Without it: the head sets the "parent" clock's rate and then the "dc" rate; the parent stays as the firmware left it, and
  `rgb_clock()` is told the parent by its caller (NvTegraDcTest).

### R8: Display memory-client bandwidth
- File: the Tegra memory-controller driver (not present)
- Change: an interface to set a memory client's latency allowance and bandwidth.
- Why: the DC windows' latency allowance (12.2: the window B vfilter client, the tiled x2 factor) is programmed in the MC.
- Without it: windows scan out with the MC defaults; underflows are counted (NvTegraDcTest).

### R9: Firmware on AArch64
- File: the AArch64 image (`arch::driver_units_bringup`)
- Change: a firmware source (`services.firmware`) once that image has a file system.
- Why: the Falcon engines read their images (`nvidia/tegra210/vic04_ucode.bin`, ...) at the first CHANNEL_OPEN, and the GPU (`nv-tegra-gpu`)
  reads its gr netlist and ACR files (`nvidia/gk20a/*.bin`, `nvidia/gm20b/{acr,pmu,gr}/*.bin`, `nvidia/gp10b/...`) when it starts.
- Without it: each engine reports "no firmware ..." at CHANNEL_OPEN, and the GPU instance does not start ("no firmware source (R9)"); both are
  tested with made-up images (NvTegraEngineTest, NvTegraGpuDeviceTest).

### R10: EDID, ELD and DPCD helpers on AArch64
- File: `cmake/aarch64.cmake` (owned elsewhere)
- Change: add `src/Hardware/GraphicsProcessingUnit/AMD/I2cEdid.cpp`, `EdidAudio.cpp`, `HdmiInfoframe.cpp` and `Dpcd.cpp`, and `src/Hardware/GraphicsProcessingUnit/FramebufferGpu.cpp` with `Font8x16.cpp`, to the AArch64 image (or move them to a shared display library).
- Why: `NvTegraEdid` (EDID and ELD), `NvTegraAuxBridge` (`i2c_edid`), the SOR's DP training (`Dpcd`) and `NvTegraDisplayDevice` (`FramebufferGpu`) call them.
- Without it: the AArch64 link of the unit fails on these symbols; the host tests link them.

### R11: I2C buses and GPIOs for platform devices
- File: `src/Hardware/Driver/` (the platform bus services, owned elsewhere)
- Change: an `II2cBus` for a devicetree I2C controller named by phandle (`nvidia,ddc-i2c-bus`), and a GPIO service (read, set, edge events) for `*-gpios` properties.
- Why: HDMI DDC (EDID, SCDC, HDCP) and hot plug (`nvidia,hpd-gpio`), and the eDP panel's enable GPIO.
- Without it: HDMI connectors never connect; the eDP panel's enable line stays as firmware left it.

### R12: Devicetree child nodes and panel timings
- File: `src/Hardware/Driver/PlatformDevice.hpp` (`IPlatformBus`, owned elsewhere)
- Change: iterate a node's child nodes and their properties (the `display-timings` / `panel-timing` nodes), or a panel service that answers a panel node's mode and power sequence.
- Why: RGB, DSI and LVDS panels give their timings there; DSI also needs its lane and format properties.
- Without it: RGB, DSI (and MIPI calibration) and LVDS are not built by the platform display.

### R13: The platform display as the AArch64 screen
- File: `src/Hardware/Driver/` and the desktop's display selection (owned elsewhere)
- Change: take `IDriverInstance::display()` of a platform instance as a screen, as the PCI display units' are.
- Why: the Tegra display is offered by the host1x platform instance (`nv-tegra-host1x`).
- Without it: the display runs (the status names the shown connector) but nothing draws on it.

### R14: SoC fuses for the GPU
- File: the Tegra fuse driver (not present); the AArch64 platform set-up hands it to `nv_tegra::set_nv_tegra_gpu_platform(fuses, pmc, cpu)`
  (`NvTegraRegistration.hpp`) before the driver host starts, and `nv-tegra-gpu` passes it as `NvTegraGpu::Config::fuses`
- Change: implement `INvTegraSocFuses` (`NvTegraGpu.hpp`): the GPU speedo value and speedo id of `tegra_sku_info`, and fuse words by offset
  (FUSE_RESERVED_CALIB0 at 0x204).
- Why: the GK20A and GM20B voltage tables are selected and evaluated with the speedo (15.4); the GM20B NA mode uses the fused calibration (15.3).
- Without it: `clocks_init` returns ENODEV on GK20A and GM20B; GM20B NA mode calibrates by measurement when the fuse cannot be read.

### R15: PMC power-partition clamps
- File: the Tegra PMC driver (not present); handed to `set_nv_tegra_gpu_platform` (the `pmc` argument), passed as `NvTegraGpu::Config::pmc`
- Change: implement `INvTegraPmc::remove_clamping(NvTegraPmcPartition::Gpu3d)` (POWERGATE_3D).
- Why: 7.7 step 2 without a power domain (Tegra124/132/210 devicetrees name none for the GPU).
- Without it: power-up of a GK20A or GM20B node fails with ENODEV ("no power domain and no PMC ..."); tested with a fake PMC.

### R16: Kernel mappings of scattered pages
- File: the kernel's virtual memory layer (`src/Memory/` or the allocator) and an adapter implementing `nv_tegra::INvTegraCpuMapper`
- Change: map a list of physical pages contiguously into kernel virtual address space, write-combined, and unmap them again; hand the
  adapter to `set_nv_tegra_gpu_platform` (the `cpu` argument).
- Why: G4 (9.4): with an IOMMU, instance memory is built from individual pages and the CPU sees an object through such a mapping, recycled
  least recently used past 1 MiB.
- Without it: with an IOMMU, objects are contiguous blocks whose pages are mapped one by one into the IOMMU (open gap "scattered pages need
  R16"); without an IOMMU nothing changes.

### R17: A graphics device interface the AArch64 kernel can compile
- File: `src/Hardware/GraphicsProcessingUnit/IGraphicsDevice.hpp` (owned elsewhere) or the AArch64 build flags (`cmake/aarch64.cmake`)
- Change: either pass the `float` values of `IGraphicsDevice` as their bit patterns (`uint32_t`) or in a struct the AArch64 build can
  declare, or build the graphics units for AArch64 with the FP/SIMD registers enabled and saved on kernel entry.
- Why: `NvTegraGpuDevice` (G7) cannot implement `IGraphicsDevice` while the header does not compile under `-mgeneral-regs-only`.
- Without it: the Tegra GPU offers only its shader compiler (`shader_backend()`); `graphics_device()` returns nullptr.

### R18: BPMP message requests
- File: a BPMP (Tegra186+ boot and power management processor) IPC service (owned elsewhere; none exists in the tree)
- Change: an object implementing `hardware::nv_tegra::INvTegraBpmp` (`transfer(mrq, request, response)`, the BPMP's return code), handed to
  the unit with `set_nv_tegra_bpmp()` before the display instance starts.
- Why: the refresh-limit mode of 8.5 is MRQ_EMC_DISP_RFL (79) to the BPMP.
- Without it: `NvTegraDceDisplay::set_refresh_limit()` returns NoBpmp; everything else works.

### R19: The Tegra video codec device in the system's codec list
- File: the AArch64 driver bring-up (`arch::driver_units_bringup`) or whatever collects the video codec devices of driver instances there
  (the x86 build does this for PCI devices in `SystemVideoCodecs`), and `cmake/aarch64.cmake` (owned elsewhere)
- Change: register `IDriverInstance::video_codec()` of a running `nv-tegra-host1x` instance (null when the board has no NVDEC node or its
  memory ran out) with the system's codec list, so that the media layer picks it for MPEG-2 before the software decoder; and add the software
  MPEG-2, VP9, VC-1 and H.265 sources (`src/Hardware/VideoCodec/Software/Mpeg2Syntax.cpp`, `Mpeg2Slice.cpp`, `Mpeg2Recon.cpp`, `Vp9.cpp`, `Vp9Syntax.cpp`,
  `Vp9Recon.cpp`, `Vp9LoopFilter.cpp`, `Vc1Syntax.cpp`, `Vc1Recon.cpp`, `Vc1Block.cpp`, `H264Syntax.cpp`, `H264Parser.cpp`, `H264Dpb.cpp`, `H264Macroblock.cpp`,
  `H264Cabac.cpp`, `H264Predict.cpp`, `H264Deblock.cpp` (the H.265 decoder uses their bit reader and helpers), `H265.cpp`, `H265Syntax.cpp`, `H265Picture.cpp`,
  `H265Slice.cpp`, `H265Predict.cpp`, `H265Filter.cpp`, `src/Hardware/VideoCodec/VideoTypes.cpp`, `VideoFrameBuffer.cpp`, `ColorConvert.cpp`) to the AArch64
  kernel's source list next to this unit's.
- Why: NVDEC MPEG-1/2 (E10a), VP9, VC-1 and HEVC (E10c) decoding are offered only through the instance; the decoders run on the software MPEG-2,
  VP9, VC-1 and H.265 parsers' offload hooks.
- Without it: no program on Tegra decodes on NVDEC, and the AArch64 link of `NvTegraVideo.cpp` fails on the MPEG-2, VP9, VC-1 and H.265 symbols once
  the unit is listed; the unit's tests build those sources with every test line of `Driver.unit` (NvTegraVideoTest, NvTegraVideoThreadsTest,
  NvTegraEngineRegistrationTest, NvTegraVp9Test, NvTegraVc1Test, NvTegraHevcTest).

### R20: A consumer of the Tegra VIC compositor
- File: the media layer or the desktop compositor (owned elsewhere), e.g. `src/Hardware/VideoCodec/VideoProcess.cpp`'s caller on AArch64
- Change: take `nv_tegra_vic(instance)` of a running host1x instance and run scaling, format conversion and fills of RGB images through
  `NvTegraVicSession::compose` before falling back to the CPU's `VideoProcess`.
- Why: VIC composition (E10d) is written and tested but nothing outside the unit calls it.
- Without it: every composition on Tegra stays on the CPU; the unit works as before.

### R21: Offload hooks in the software H.264, VP8 and MPEG-4 decoders
- File: `src/Hardware/VideoCodec/Software/H264*.hpp/.cpp`, `Vp8*`, `Mpeg4*` (owned elsewhere)
- Change: an `IOffload` interface per decoder, as `mpeg2::IOffload` (`Mpeg2Core.hpp`) and `h265::IOffload` (`H265Core.hpp`) are: the parser calls
  it per picture with the parsed sequence, picture and slice headers, the slice data, the reference list with each reference's frame buffer
  and the output frame buffer, and takes the picture from it instead of reconstructing it on the CPU (falling back to the CPU when it says no).
- Why: E10b: NVDEC is given the parsed headers (`nvdec_h264_pic_s`, `nvdec_vp8_pic_s`, `nvdec_mpeg4_pic_s`) and the slice data and decodes the
  slices; the unit has no parser of its own for these codecs and must not copy one.
- Without it: NVDEC offers MPEG-1/2 only (`info().decode_codecs`); H.264, VP8 and MPEG-4 stay with the software decoders.

### R22: The whole header of an offloaded interlaced VC-1 picture
- File: `src/Hardware/VideoCodec/Software/Vc1Syntax.cpp` and `Vc1Core.hpp` (owned elsewhere)
- Change: when the pixel work is offloaded, still read an interlaced picture's header after UVSAMP (field picture: REFDIST, both fields'
  PQINDEX, MVMODE, NUMREF/REFFIELD, the table selectors, INTCOMPFIELD and both LUMSCALE/LUMSHIFT pairs; frame picture: 4MVSWITCH, INTCOMP,
  MBMODETAB, IMVTAB, ICBPTAB, 2MVBPTAB, 4MVBPTAB) and give it in `OffloadPicture` (with the second field's header, as the CPU path does), with
  the byte position where each field's data starts.
- Why: "NVDEC VC-1 interlaced": `nvdec_vc1_pic_s` takes those values from the host; today an offloaded interlaced picture carries only the frame
  part of its header.
- Without it: interlaced VC-1 stays on the CPU (`accepts()` refuses interlaced sequences); progressive VC-1 is not affected.

### R23: The Tegra JPEG device in the system's codec list
- File: the AArch64 driver bring-up (`arch::driver_units_bringup`) or whatever collects video codec devices there, `src/Hardware/Driver/` if
  `IDriverInstance` is to offer more than one codec device, and `cmake/aarch64.cmake` (owned elsewhere)
- Change: register `nv_tegra_jpeg_device(instance)` of a running `nv-tegra-host1x` instance (null when the board has no NVJPG node) with the
  system's codec list for Motion JPEG next to the NVDEC device of R19 (or let `IDriverInstance` name a second codec device), and add
  `src/Hardware/VideoCodec/Software/JpegDecoder.cpp` to the AArch64 kernel's source list next to this unit's.
- Why: E10f: NVJPG decoding is offered only through `nv_tegra_jpeg_device()`, since `video_codec()` names one device (the NVDEC one).
- Without it: no program on Tegra decodes JPEG on NVJPG; the AArch64 link of `NvTegraJpeg.cpp` fails on the `JpegDecoder` symbols once the
  unit is listed (the unit's tests build that source with every test line of `Driver.unit`).

### R24: The H.264 and H.265 encoder sources in the AArch64 kernel
- File: `cmake/aarch64.cmake` (owned elsewhere), or whichever list the AArch64 kernel's video sources come from
- Change: build `src/Hardware/VideoCodec/Software/H264PictureEncoder.cpp`, `H264PictureEncoderSyntax.cpp`, `H265PictureEncoder.cpp` and `MotionEstimator.cpp` into
  the AArch64 kernel next to this unit's sources (they are in the x86 kernel's list already).
- Why: E10e: `NvTegraNvenc.cpp` and `NvTegraNvencHevc.cpp` code the pictures the engine fails on the CPU with `H264PictureEncoder` and
  `H265PictureEncoder`, so the stream stays whole.
- Without it: the AArch64 link of `NvTegraNvenc.cpp` fails on the `H264PictureEncoder` and `H265PictureEncoder` symbols once the unit is listed (the unit's tests
  build those sources with every test line of `Driver.unit`).

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraSubmitTest
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraGpuDeviceTest
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraDceTest --test NvTegraDceDisplayTest
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraVideoTest --test NvTegraVideoThreadsTest
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraVicTest --test NvTegraVicThreadsTest
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraVp9Test
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraVc1Test
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraHevcTest
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraJpegTest
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraNvencTest
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraNvencHevcTest
```

Tests of the HEVC part of E10c: NvTegraHevcTest (the generated HEVC methods and `nvdec_hevc_pic_s` against literal offsets of
Tegra.VideoEngines.md; the scaling list and tile table layouts, the buffer sizes and partitions, the surface layout and the support rule at its
limits; the setup writer read back at literal bit positions, and its refusals (short buffer, a reference index out of range, a POC difference
beyond 16 bits); the 8-bit H.265 streams of `tests/data` (intra, deblocking and SAO, P and B pictures, CRA, sixteen references, weighted
prediction, scaling lists, slices, WPP, CTB 64, QCIF, odd sizes, the coding tools, constrained intra, a still picture, low rate, cutree off)
on Tegra210 and three on Tegra186/194/234, and `tests/data/NvTegra/hevc_longterm.h265` (long-term references, list modifications, a wrapping
4-bit POC LSB, temporal layers, three slices; made by `make_hevc_longterm.sh` from the software encoder test) on Tegra210 and Tegra186: every
frame equal to the software decoder's, every decoded picture hash the streams of `tests/data` carry matching (the long-term stream has none), and every engine input, including the content of each reference
surface by its POC difference, equal to that decoder's own view; Main 10 and range extension streams decoded on the CPU; BGRA output; a refused
hvcC, engine power, no channel; memory running out at every allocation of opening and of the first pictures with nothing leaked and the stream
decoding again after a reset; a hung engine and the decoder going on; an error status; references lost to failed jobs, replaced by grey
stand-ins and counted; a switch to a sequence the engine does not take and back; bit-flipped and truncated streams staying inside their
buffers; the device shut down under a live decoder). No test stream has tiles: the tile table is checked only by the unit tests of its builder
and on untiled pictures. A check that the test can fail: building RefPicListTemp1 in the order of RefPicListTemp0 (before, after) makes it
fail in the writer test and at the first B picture of every stream with B pictures.

Tests of the VC-1 part of E10c: NvTegraVc1Test (the generated VC-1 methods and `nvdec_vc1_pic_s` against literal offsets of
Tegra.VideoEngines.md; the MVMODE, TTFRM, PTYPE and PQDIFF/ABSPQ mappings with out-of-range input; the buffer sizes and their limits; the setup
writer read back at the document's offsets and its refusals (short buffer, interlaced and skipped pictures, no headers, a value too wide for its
field); the VC-1 streams of `tests/data`: two Simple and nine Simple/Main profile streams (intra, loop filter, non-uniform and varying
quantizers, P and B pictures, intensity compensation) and ten Advanced profile streams (intra, loop filter, odd sizes, P, B and BI pictures,
skipped pictures, intensity compensation, range mapping switched on by the entry point) on Tegra210, and one each on Tegra186/194/234, every
frame equal to the software decoder's and every engine input, including the content of each reference surface, equal to that decoder's own view
of the picture; interlaced (field, frame, mixed) and range-reduced streams decoded on the CPU; BGRA output; a refused STRUCT_C and a missing size,
engine power, no channel, memory running out at every allocation of opening and of the first pictures with nothing leaked and the stream
decoding again after a reset; a hung engine and the decoder going on; an error status; a reference lost to a failed job, counted; bit-flipped
and truncated streams staying inside their buffers; the device shut down under a live decoder; no threads). A check that the test can fail:
swapping the TTFRM codes of 8x4 and 4x8 makes it fail in the mapping test, the writer test and at the first P picture of `sm_ipp_q`.

Tests of the VP9 part of E10c: NvTegraVp9Test (the generated VP9 methods and structures against literal offsets of Tegra.VideoEngines.md;
the header parser on every frame of a stream, truncated and bit-flipped; the loop filter deltas; the compressed-header reader on empty,
marker-set, truncated and lossless input; the tile parser on one and two columns, truncated, oversized and empty tiles and the limits; the
probability writer against a layout typed in the test, the counts reader round trip, the picture setup and its refusals, buffer sizes;
seven VP9 streams of `tests/data` (intra, inter, alt-ref, segmentation with error resilience, tiles, lossless, resizing) and two of
`tests/data/NvTegra` made by `make_vp9_adaptive.py` with libvpx (backward adaptation on every frame: hidden alt-ref frames, compound
prediction, a key frame in the middle; two tile columns with segmentation) on Tegra210 and one each on Tegra186/194/234, every frame equal to
the software decoder's and every engine input equal to that decoder's own view of the frame; 10-bit and 4:4:4 streams decoded on the CPU;
BGRA output; engine power, no channel, memory running out at every allocation of opening and of the first frame with nothing leaked and the
stream decoding again after a reset; a hung engine and the decoder going on; an error status; bit-flipped and truncated streams staying inside
their buffers; the device shut down under a live decoder; no threads). A check that the test can fail: making the coefficient update factor
112 after key frames makes it fail at the second frame of the adaptive stream.

Tests of E10f: NvTegraJpegTest (the generated NVJPG tables against literal offsets of Tegra.VideoEngines.md; the parser on the eight files
of `tests/data/NvTegra/jpeg_*.jpg` (4:2:0, 4:2:2, 4:4:4, grey, restart markers, optimised tables, Motion JPEG without DHT, progressive) and
on headers changed to each refusal and each case left to the CPU; every truncation of four files and every bit of their headers flipped,
under ASan/UBSan; the canonical codes of the K.3 DC table and their refusals; the surface; the setup structure read back at the document's
offsets; whole pictures on Tegra210 and Tegra234 through the NVJPG stand-in, which decodes from nothing but the setup structure, compared
with the CPU decoder (luma above 34 dB; subsampled chroma after the CPU decoder's [1 6 1] / 8 filter); BGRA output; engine power, no channel,
too many sessions, memory running out at every allocation (the CPU decodes the picture), a hung engine, an engine error status, a scan cut
short, the device shut down under a decoder and started again; no threads: the session layer's threads are NvTegraVideoThreadsTest's), and
NvTegraEngineRegistrationTest (the Tegra234 instance's NVJPG device, its status line and its session powering the engine). A check that the test can fail: writing a component's vertical block count into `hblock` makes 23 checks fail.

Tests of E10d: NvTegraVicTest (the generated VIC tables against literal offsets of Tegra.VideoEngines.md; versions by SoC, image shapes and
their refusals; every outcome of the job check; configuration words read back at the document's offsets on 3.0, 4.0, 4.1, 4.2 and 5.x; the
method lists and their refusals; clears, scaled and flipped blits, RGB conversion, eight layers, 8-bit layers and block-linear descriptions on
Tegra124, Tegra210, Tegra186, Tegra194, Tegra234 and Tegra264, each output equal to a CPU composition of the job; engine power, no channel, no
syncpoint, too many sessions, memory running out at every allocation, a hung engine and the session going on, a 5.x error status, the engine
shut down under a session and started again; no threads), NvTegraVicThreadsTest (threads: four sessions composing at once, each output its own;
the engine shut down while three threads compose, three rounds).

Tests of E10a: NvTegraVideoTest (the generated tables against literal offsets of Tegra.VideoEngines.md, error names; the field writer with
bit fields across bytes and every refusal; the status with truncation; the program words on HW05 and HW06; surface layout and addresses;
the MPEG-2 picture setup field by field; fifteen MPEG-1/2 streams of `tests/data` (I/P/B, intra, matrices, interlaced frames, field pictures
top and bottom first, odd sizes, alternate scan, DC precision 10, MPEG-1) on Tegra210 and one each on Tegra186/194/234, every frame equal to
the software decoder's; BGRA output; the device's codecs and refusals, engine power, no channel, too many sessions; memory running out at
every allocation of opening and while decoding with nothing leaked; a hung engine through the channel's timeout recovery and the session
going on; error statuses; bit-flipped and truncated streams; the device shut down under a live decoder and started again; no threads),
NvTegraVideoThreadsTest (threads: four decoders sharing NVDEC, each giving the software decoder's frames; the device shut down while three
threads decode, three rounds). NvTegraEngineRegistrationTest also opens a session through the instance's `video_codec()`.

Tests of D16: NvTegraIvcTest (queue shapes, the handshake, traffic across the wrap, a full ring, sizes, corrupt counters, lengths and states,
every bit flip of the header words and the length; no threads), NvTegraDceTest (the exact bootstrap on both register layouts, polled and
with the line; the boot wait and its 10 s limit; an abort; each boot command refused; the boot mailbox never taken; each admin command
refused or unanswered; each allocation and each mapping failing; every failure leaving nothing; the firmware's lock; the RPC layouts,
results, stray replies, sizes, the 10 s limit and a channel reset; the events with every truncation, a full notify ring and a corrupt
queue; interrupt words), NvTegraDceThreadsTest (threads: four callers of RPCs, a firmware sending events and interrupt words, the event
work on its own thread), NvTegraDceDisplayTest (the chip table and aperture translation; start and stop on Tegra234 and Tegra264 with
their exact RPCs and order; refusals; a failure at every start step undone; another RM build; the bandwidth policy; DCE events; the CPU's
display interrupts with and without the line; suspend, hibernation, resume, a DCE that lost its state, failed suspend and resume; resets;
the refresh limit; registration through the driver host).

On hardware the display instance's line is `T234D display v04_02 through the DCE, RM build 620.85.02` (with `, no bandwidth control` or
`(not the build this driver follows)` where that applies), or the failing step: `DCE: DCE boot: boot timed out`, `DCE: DCE boot commands:
boot command refused`, `DCE_RM_INIT: timed out`, `the RM client could not be created`, `no nvidia,disp-sw-soc-chip-id`, `no DCE node`.

Tests: NvTegraGpuDeviceTest and NvTegraGpuDevicePumpTest (the GPU device of G7 on the board of `tests/FakeNvTegraGpuDevice.hpp`: the bring-up of GK20A, GM20B with and without secure boot and GP10B with the status, the golden context and a shader compiled by the backend of each generation; a failure at every step (missing and bad files, no speedo, PLL lock, PMC, ring, HS ACR, WPR size, front end) and memory running out at every allocation, each leaving nothing powered, attached or allocated; the stall interrupt with re-arm and masking; polling; the scaling period and thread; suspend, resume and a failed resume; the instance through the registry and the driver host; threaded and pumped), NvTegraIommuTest (IOVA ranges, the shared domain and carveout, `iommu-map` truncation and bit flips, memory contexts, Tegra DRM and an engine through the SMMU model, the instance building it; no threads), NvTegraGpuClockTest (the generated GPU tables, ids, dividers, the search against an exhaustive search, NA arithmetic, fuse bit flips,
voltages, the on-demand rule), NvTegraGpuTest (power, identification, PLL, NA, GP10B, scaling, every failure; no threads),
NvTegraGpuThreadsTest (threads: two state changers and the scaling on GK20A and GM20B NA), NvTegraGpuUnitsTest (mc, privring, ltc of
the three chips, every failure; no threads), NvTegraGpuUnitsThreadsTest (threads: ZBC writers, L2 operations, interrupts, source changes), NvTegraSyncpointTest, NvTegraSubmitTest, NvTegraFirewallTest (single-threaded, `tests/KernelStubs.cpp`), NvTegraHost1xTest
(threads, `tests/HostThreads.cpp`), NvTegraHost1xPumpTest (no threads: `tests/KernelStubs.cpp` with `src/Kernel/Sync.cpp`, completions
through `poll()`), NvTegraDebugTest (MLOCKs, MLOCK timeout, FIFO peek and hang dumps), NvTegraDrmTest (ioctl numbers and sizing,
modifiers, GEM, legacy and new channel ioctls, syncpoint ioctls, firewalls through the ioctls, fences, close; pumped, no threads),
NvTegraFalconImageTest (the image parser: every rule, truncation, bit flips), NvTegraEngineTest (every engine's power sequence, the Falcon
boot, FCE, stream IDs, RISC-V, boot ROM, gating, every timeout and failure, memory running out, suspend and resume; no threads),
NvTegraEngineThreadsTest (threads: get/put from four threads against suspend/resume), NvTegraEngineRegistrationTest (engine nodes through
the registry, CHANNEL_OPEN booting an engine, suspend and resume of the instance). NvTegraHost1xTest and NvTegraEngineThreadsTest were also
built with `-fsanitize=thread` (pass 3): no reports. NvTegraDcTest (generated display headers against literal values, the display
arithmetic, DC power with every failure undone, CRTC values, stop timeout, window programming and every refusal, legacy blending, cursor,
interrupts and vblank, suspend and resume, RGB pins; no threads), NvTegraDisplayHubTest (the hub's power order and failures, nvdisplay CRTC
values, window ownership and set-up, scaler taps and phases, sector layout, planar YUV, update timeout, cursor, LUT, suspend and resume; no
threads), NvTegraDcThreadsTest (threads: three Tegra186 heads powering each other's window groups while contending for a window and taking
interrupts; the coupled Tegra20 DCs from two threads). NvTegraDcThreadsTest was built with `-fsanitize=thread` in pass 6 (the test line of `Driver.unit` with `-fsanitize=thread` in place of ASan/UBSan, output in `build/hosttmp/nvtegra-tsan/`): it found two heads writing one head's status string at once (a head's power-down runs from another head's thread through the hub, under the power lock only); the status is now written under a lock of its own (`NvTegraDc::set_status`, `status_text()`), and five runs since have no reports. NvTegraHdmiTest
(TMDS tables, N/CTS, infoframes with bit flips, Tegra124 and Tegra114 register sequences, the HDA scratch interrupt, Tegra20 S/PDIF, DVI,
every failure undone, suspend and resume; no threads), NvTegraMipiTest (the 7.6 table, bias pad power by client count, calibration words on
Tegra114/124/132/210, the timeout, clock failures), NvTegraDpauxTest (probe order, pad values, native and I2C transfers with exact AUXCTL
words, every AUXSTAT error and reply, the timeout, `IDpcdAux` retries, hot plug with and without the line, resource failures, suspend and
resume), NvTegraDsiTest (the format table, clocks, D-PHY timing and its words, packet sequences, lengths, SOL delay and timeouts as hand-worked
literals; the Tegra124 enable and disable order, command mode, sync-event RGB565, the boot-loader quirk, Tegra20 pads, ganged mode on two
controllers, every host-transfer path and read response, every power, calibration and panel failure undone, the idle timeout, suspend and
resume; no threads), NvTegraSorTest (the per-SoC SOR table and moved words; init order and its failures; the Tegra210 SOR1 HDMI enable as
literal register values worked out by hand from 12.11 and its order (PD_TXD before the lane sequencer, PAD_CAL_PD around the production
settings, power up before attach); HDA audio through the scratch interrupt, with and without the line; HDMI 2.0 on Tegra186 with SCDC and
the 5 s recheck; every HDMI refusal and timeout undone; the Tegra124 eDP enable (two HBR lanes for 1080p, termination calibration, training
with adjust requests, drive words through the lane map, TU, CSTM, PWM, panel) and its disable with the power-down tail; the AUX read
interval; rate fallback with post cursor to ERANGE; training that fails everywhere; DPCD, AUX, panel, PWM and lane failures; Tegra194 eDP 1.4
rate table; CRC, the pad clock mux, suspend and resume; LVDS on Tegra124 as literal values from 12.14 (SOR_LVDS for 18- and 24-bit panels,
CSTM, PWM, head state, the pad power-up order, sequencer, CLK_CNTRL), its disable, suspend and resume, refusals and every failure undone; no
threads), NvTegraHdcpTest (the generated HDCP columns and SOR_LVDS fields against literal values; KSV validity; V' against a hashlib known
answer with every bit flip and truncation; the KFUSE read and its failures; the key load and its timeouts; HDMI-block, SOR TMDS and SOR DP
authentication, repeaters and their topology, revocation and V' failures, every step's failure with the cipher stopped, the 1.5 s re-check,
the 1 s retry, an output that goes away, S', the links on real HDMI and SOR objects; no threads), NvTegraHdcpThreadsTest (threads: two
transmitters sharing a KFUSE authenticate 40 times each while a third thread polls and a fourth replaces revocation lists), NvTegraSorMathTest (literal rows of the generated tables, the row choice per chip, head timing words, the HDMI 2.0
threshold, MAX_AC_PACKET, audio pairs at 48 kHz, 44.1 kHz and 0, link choice and rates, AUX intervals, and the transfer unit worked out by
hand for 1080p60 on four HBR lanes (exact fit at TU 56, watermark 18, CONFIG0 0x840A1712) and 1280x1024 on four RBR lanes (the zero-fraction
case), the watermark caps, impossible and malformed modes, and a clock sweep that keeps every field in range). NvTegraEdidTest (DTD decoding, HDMI and DVI sinks, the ELD
byte for byte, colour depth, refused EDIDs, every truncation and every bit flip; I2C over AUX as the exact AUXCTL transaction sequence with
MOT and the address-only stop, defers, NACKs; the SOR AUX channel), NvTegraDisplayDeviceTest (modes from the EDID and the fail-safe mode, the
preferred mode shown with the window's start address and stride in the model, mode changes, a failing mode undone, no memory, every mode
failing, a head that cannot be enabled, IMonitorSource, unplug and replug through the 100 ms service, two connectors, no EDID, the nvdisplay
LUT, suspend, resume, shutdown; no threads), NvTegraDisplayThreadsTest (threads: drawing, present and mode changes against two threads asking
IMonitorSource and a moving clock; also built with `-fsanitize=thread` in wave 2 pass 2, output in `build/hosttmp/nvtegra-tsan/`, three runs,
no reports), NvTegraDisplayTest (through the registry: Tegra210 heads, DPAUX and two SORs with a DP monitor shown, CONT_SYNCPT_VSYNC, the
EDID over AUX, mode change, suspend and resume of the instance, stop freeing the syncpoints; Tegra20 with 26/27 released and the HDMI block;
the Tegra186 hub with three heads and the LUT; Tegra234 through the DCE; a DPAUX block that does not start, a dangling phandle, no
connector).

On hardware look first at the boot-log line of the host1x instance: `running: tegra210 host1x HW05, 14 channels, 192 syncpoints,
interrupts` (or `polled`), or the step that failed (`clock host1x: timed out`, `reset mc: failed`, `reset host1x: ...`,
`host1x clock rate unknown`, `no register window`, `bad nvidia,channels`). The line ends in `, engines: vic nvdec ...` for the engine nodes
it claimed; an engine's own state (`running`, `off`, or `vic: no firmware nvidia/tegra210/vic04_ucode.bin`, `vic: boot did not become
idle`, `nvdec: carveout 1 unknown (memory controller)`) is `NvTegraEngine::status()`.

Thread sanitizer (second series, review after pass 6): all 15 threaded tests of `Driver.unit` (NvTegraHost1xTest, NvTegraEngineThreadsTest,
NvTegraDcThreadsTest, NvTegraHdcpThreadsTest, NvTegraDisplayThreadsTest, NvTegraGpuThreadsTest, NvTegraGpuUnitsThreadsTest,
NvTegraGpuMemoryThreadsTest, NvTegraGrTest, NvTegraAcrTest, NvTegraIommuThreadsTest, NvTegraGpuDeviceTest, NvTegraDceThreadsTest,
NvTegraVideoThreadsTest, NvTegraVicThreadsTest) were built from their test lines with `-fsanitize=thread` in place of ASan/UBSan (output in
`build/hosttmp/NvTegra/tsan/`). It found three races, now fixed: `NvTegraDce::running_` was a plain flag written by start()/release() and
read by the deferred event work (now acquire/release, `running()`/`set_running()`); the statistics accessors of `NvTegraGpuUnits`
(`mc_allowed`, `privring_interrupts`, `ltc_*`, `privring_error*`) read fields the service thread writes (they now take the units' lock, and
`privring_error` returns a copy); and `tests/FakeNvTegraDce.hpp` touched the IVC header words with plain accesses (now acquire/release, as the
driver's `NvTegraIvc`). After the fixes every one of the 15 runs reports no race.

Last result of the unit check (second series, review after pass 6, `--clean`, `build/hosttmp/nvtegra-review7b.log`): `compile aarch64: ok
(47 sources, 0 warnings)`, 49 of 49 tests passed in one run under ASan and UBSan: `driver-unit-check: NvTegra passed`.

Earlier result of the unit check (second series, pass 4, `--clean`): `compile aarch64: ok (44 sources, 0 warnings)`, 45 of 45 tests passed
under ASan and UBSan, NvTegraIvcTest, NvTegraDceTest, NvTegraDceThreadsTest and NvTegraDceDisplayTest among them: `driver-unit-check: NvTegra
passed`. Earlier result (wave 2, review after pass 6, `--clean`): `compile aarch64: ok (35 sources, 0 warnings)`, 33 of 33 tests
passed under ASan and UBSan, among them NvTegraGpuClockTest, NvTegraGpuTest, NvTegraGpuThreadsTest, NvTegraGpuUnitsTest,
NvTegraGpuUnitsThreadsTest, NvTegraGpuMemoryTest and NvTegraGpuMemoryThreadsTest. Earlier result (wave 2, pass 2): NvTegraSyncpointTest,
NvTegraSubmitTest, NvTegraFirewallTest, NvTegraHost1xTest, NvTegraHost1xPumpTest, NvTegraDebugTest, NvTegraDrmTest, NvTegraFalconImageTest,
NvTegraEngineTest, NvTegraEngineRegistrationTest, NvTegraEngineThreadsTest, NvTegraDcTest, NvTegraDisplayHubTest, NvTegraDcThreadsTest,
NvTegraHdmiTest, NvTegraMipiTest, NvTegraDpauxTest, NvTegraDsiTest, NvTegraSorMathTest, NvTegraSorTest, NvTegraHdcpTest,
NvTegraHdcpThreadsTest, NvTegraEdidTest, NvTegraDisplayDeviceTest, NvTegraDisplayTest and NvTegraDisplayThreadsTest passed under ASan and
UBSan: `driver-unit-check: NvTegra passed`.