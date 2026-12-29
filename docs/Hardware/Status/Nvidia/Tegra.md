# NVIDIA Tegra graphics (host1x, engines, display, integrated GPUs): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra` (manifest `Driver.unit`, name `NvTegra`, registered as `nv-tegra-host1x`,
namespace `hardware::nv_tegra`, built into the AArch64 kernel only: every Tegra SoC this unit covers is an Arm SoC and is described by a
devicetree) is written from [docs/Hardware/Nvidia/Tegra.md](../../Nvidia/Tegra.md) and its companions. **It has never run on hardware.**
It is in progress (wave 2, implementation pass 6 of at most 6; the first run had 6 passes): what exists today is the host1x core (identification, bring-up, syncpoints and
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
by it (open gaps below, with their causes). Wave 2 pass 4 added the platform side of the Tegra K1/X1/X2 integrated GPUs (`NvTegraGpu`,
`NvTegraGpuClock`): the 7.7 power sequence with the PMC clamp or the power domain, the PMC_BOOT_0 identification, the GK20A and GM20B GPCPLL
(coefficient search, sliding, direct programming, the GM20B noise-aware mode), the GP10B clock, the voltage model and the on-demand scaling
from the PMU idle counters (G1-G3). Wave 2 pass 5 added its mc, privring and ltc units (`NvTegraGpuUnits`, G5), and pass 6 its instance memory and MMU set-up (`NvTegraGpuMemory`, G4,
on the wave 1 MemoryAndFifo unit, which the manifest `needs`). It is not registered as a driver yet: the GPU's units behind it (G6, G7) do not exist, and an instance
that only powers a GPU nothing can use would offer nothing. The engines' method sets behind `IVideoCodecDevice`, the Tegra234/264 display
(D16) and the integrated GPUs' remaining units (G6-G8) are not written yet (checklist below). The DRM device (`NvTegraDrmDevice`, found with `nv_tegra_drm_device(instance)`) is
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
- [ ] H23 IOMMU domain shared by the clients; top 64 MiB carveout with an IOVA allocator; per-process memory contexts (context devices,
      stream IDs from `iommu-map`) on Tegra186+ (9.1).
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
- [ ] E10 Video engine method sets and structures (Tegra.VideoEngines.md, Tegra.Nvenc.md) behind `IVideoCodecDevice` (decoders for
      what the method tables cover).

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
- [ ] D16 Tegra234/264 display through the DCE (Tegra.Display234.md section 12).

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
      `kGpuScalingIntervalMs`; the caller's timer is the integrated GPU instance of G7).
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
- [ ] G6 GR init: netlist files (GK20A) or ACR secure boot through the Falcon unit (GM20B, GP10B), PMU message protocol (8.5, 11.4).
- [ ] G7 Graphics device and shader backend on the shared Kepler/Maxwell/Pascal code (11.4).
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
| registration | `NvTegraRegistration.cpp` | NvTegraHost1xTest | complete for host1x |
| 5.1, 5.2 MLOCK, MLOCK_OWNER, MLOCK timeout, CF_SETUP/CBREAD/CBSTAT/CFPEEK, HW06 CMDP registers, hang dumps | `NvTegraHost1xRegisters.hpp`, `NvTegraChannel.hpp/.cpp` (dump, last_hang, MLOCK release on recovery), `NvTegraHost1x.hpp/.cpp` (CPU MLOCKs, MLOCK_TIMEOUT) | NvTegraDebugTest | complete against the host1x model |
| 17.4 format modifiers and tiling modes | `NvTegraModifiers.hpp/.cpp` | NvTegraDrmTest (every bit flip of every valid modifier) | complete |
| 17.1, 17.2 ioctl numbers, structure layouts, DRM core argument sizing | `NvTegraUapi.hpp/.cpp` | NvTegraDrmTest | complete |
| 9.1 GEM objects (no IOMMU) | `NvTegraGem.hpp/.cpp` | NvTegraDrmTest | complete for the no-IOMMU path |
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
| 7.7, 15.2-15.5 GPU power, identification, GPCPLL, NA DVFS, GP10B clock, voltage order, scaling | `NvTegraGpu.hpp/.cpp` | NvTegraGpuTest, NvTegraGpuThreadsTest | complete against the GPU model; not registered (G6, G7 missing) |
| 4.4, 7.7 step 4, 9.4 instance memory (contiguous or IOMMU pages, the IOMMU bit, CPU mappings recycled past 1 MiB, L2 and cache maintenance), page-table memory for MemoryAndFifo's address spaces, the instance block PDB, the fb MMU set-up with the flush page | `NvTegraGpuMemory.hpp/.cpp` (on `MemoryAndFifo/NvMemFifoAddressSpace`, `NvMemFifoFbSetup`, `NvMemFifoMmu`) | NvTegraGpuMemoryTest, NvTegraGpuMemoryThreadsTest | complete against the IOMMU, mapper and L2 models; the IOMMU and the mapper are integration requests (R5, R16); used by the GPU instance of G7 (not written) |
| the IOMMU domain, CPU mapper and L2 models | `tests/FakeNvTegraGpuMemory.hpp` | NvTegraGpuMemoryTest, NvTegraGpuMemoryThreadsTest | - |
| 7.8 mc, privring and ltc (with NVE0Kepler.md 5.7, 7.3, 7.4, 14.1, 14.2 and MaxwellPascal.md 5.1, 5.4, 5.6, 6, 7.1, 7.3, 7.5, 14.1) | `NvTegraGpuUnits.hpp/.cpp` | NvTegraGpuUnitsTest, NvTegraGpuUnitsThreadsTest | complete against the units model; used by the GPU instance of G7 (not written) |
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

## Open gaps

| Gap | Cause |
|---|---|
| Everything under "Checklist" that is not ticked (H23, E10, D16, G6, G7, G8) | not written yet: the passes ended (wave 2 pass 6 of 6) before them; wave 2 pass 1 wrote D13, wave 2c pass 1 D14, wave 2 pass 2 D15, wave 2 pass 4 G1-G3, wave 2 pass 5 G5, wave 2 pass 6 G4. H23 also needs R5. These are implementable parts of the document, not hardware gaps: the unit is incomplete until they exist |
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
| Memory without an IOMMU | H23 is not written: a GEM object is one block of device memory (below 4 GiB unless the host1x DMA mask is wider), and a channel mapping's IOVA is its bus address; CHANNEL_MAP refuses (ENOMEM) a buffer outside the DMA mask. |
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

| HDMI infoframe helper on AArch64 | `cmake/aarch64.cmake` (owned elsewhere) | `NvTegraInfoframe.cpp` calls `Hdmi::avi_infoframe` from `src/Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.cpp`, which is not in the AArch64 kernel's source list; without it the AArch64 image does not link once this unit is listed. The host tests list it in `Driver.unit`. (Vc4Display and QcomDisplay filed the same request.) |
| MIPI and DPAUX nodes | the platform display instance (D15, this unit) | `NvTegraMipi` and `NvTegraDpaux` exist but are built from the devicetree only with D15, which claims the `nvidia,tegra*-mipi` and `nvidia,tegra*-dpaux` nodes and hands the calibration block to DSI and the AUX channel to SOR. |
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
| GPU: scaling policy | 15.5 describes two policies; the unit runs the "devfreq" on-demand one (up 45 %, down differential 5 %), with the standard on-demand rule for the middle band (frequency x load / (up - differential / 2)). nouveau's PMU 70 % target policy is not written. Only the host's counters 0 and 4 are programmed: counters 1, 2, 3 and 6 feed PMU firmware that is not run (G6). The GPU's power-down does not assert the reset (7.7 lists only the clocks and the supply). |
| GPU memory: write-combined CPU mappings | 9.4 says nouveau maps instance objects write-combined. The kernel maps RAM 1:1 and cacheable and has no write-combined mapping, so `NvTegraGpuMemory` uses cacheable memory with explicit maintenance instead: every acquire drops the CPU's lines of the object, every release after a write cleans them (`dma_clean`, which ends with `dsb sy`, the write barrier). The GPU sees the same bytes; the cost is the cache maintenance. With R16 the mapper is asked for a write-combined mapping and the maintenance stays (it is harmless there). |
| GPU memory: scattered pages need R16 | With an IOMMU but no CPU mapper (R16 not applied), an object is one contiguous block whose pages are still mapped one by one into the IOMMU: the 1:1 kernel mapping is the only CPU view of memory, so scattered pages could not be seen as one object. The LRU of 9.4 then has nothing to recycle (every object is permanently visible). |
| GPU memory: GK20A flush page | 9.4 names the system-memory flush page only for GM20B and GP10B (the GM200 fb sequence); GK20A's `fb_init` writes only the 128 KiB big-page select (0x100c80 bit 0) and no flush page. Needs a hardware check. |
| GPU memory: big-page choice | GM20B: 9.4 allows 64 or 128 KiB; the unit selects big pages per instance (0x100c80 bits 12:11) and gives its address spaces 64 KiB, which MemoryAndFifo's PDB then marks (bit 11). GP10B uses the same per-instance setting with the GP100 layout's 64 KiB big pages. The "big pages off without an IOMMU when the CPU page is below 64 KiB" rule (Tegra.IntegratedGpus.md 8.1) is GV11B/GA10B's (G8). |
| GPU memory: table cleaning | `tables_written` (called once per MemoryAndFifo map/unmap) cleans every live page table, since the walker does not say which it wrote; correct but proportional to the tables in use. |
| GPU units: compression | No compression tag RAM is allocated on GK20A, GM20B or GP10B, so the tag base registers get 0 and compression stays off (kinds with compression must not be offered by G4/G7). The document and its family documents allocate the tag RAM in VRAM, which these GPUs do not have; nouveau allocates none without VRAM (`ltc/gf100.c`, consulted for this fact). nvgpu's GP10B sizing (MaxwellPascal.md 7.5) would need a system-memory backing store and the carveout of H23. |
| GPU units: ring start waited for | Tegra.md 7.8 acknowledges a restarted ring with "0x12004c \|= 2" straight after the restart's command 4. The unit waits (2 s) until bits 5:0 read 0 (no command pending, MaxwellPascal.md 5.4) after every start, in privring_init too, so the OR cannot form command 6 and ENUM_LTC is read after the enumeration. Needs a hardware test. |
| GPU units: GK20A/GM20B start-up waits | The 20 us after setting the PRIV_RING bit again and the read-backs of PMC_ENABLE are MaxwellPascal.md 6 and 7.3 step 2 (nvgpu); Tegra.md 7.8 gives only the first wait. GM20B's ring master SLCG write (0x1200a8 = 0, nvgpu only) is not done on GM20B, as nouveau does not. |
| GPU units: ring interrupt on GK20A/GM20B | The station error words are read and logged on every chip (MaxwellPascal.md 14.1); nouveau's gk20a handler reads none. Station errors are kept (the last 8, `privring_error`), not printed. |
| GPU units: GP10B ZBC stencil | 0x17e204 (with the index in 0x17e338) is given for GP102+ in MaxwellPascal.md 5.6; nouveau's GP10B LTC uses the same stencil write (`ltc/gp10b.c`, consulted), so the unit offers it on GP10B. |
| DPAUX interrupt routine | AUX_DONE is taken from the fast routine (registers and atomics only); without a line, the transfer polls DPAUX_INTR_AUX every 50 us. |

## Integration requests

### R1: Wire the Tegra DRM device into the Linux render node
- File: `src/Process/LinuxRenderNode.cpp` (owned elsewhere)
- Change: for a `tegra` DRM device (`nv_tegra_drm_device(instance)` of `NvTegraRegistration.hpp` on the host1x instance), create one
  `NvTegraDrmFile` per open; for each ioctl run `ioctl_plan`/`ioctl_prepare_argument`, call the file and copy `ioctl_result_bytes`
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
- Without it: GEM objects are contiguous device memory inside the host1x DMA mask and a channel mapping's IOVA is the bus address;
  CHANNEL_MAP refuses (ENOMEM) a buffer outside the mask; no per-process isolation.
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
- Why: the Falcon engines read their images (`nvidia/tegra210/vic04_ucode.bin`, ...) at the first CHANNEL_OPEN.
- Without it: each engine reports "no firmware ..." at CHANNEL_OPEN; the boot is tested with made-up images (NvTegraEngineTest).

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
- File: the Tegra fuse driver (not present); the GPU instance of G7 passes it as `NvTegraGpu::Config::fuses`
- Change: implement `INvTegraSocFuses` (`NvTegraGpu.hpp`): the GPU speedo value and speedo id of `tegra_sku_info`, and fuse words by offset
  (FUSE_RESERVED_CALIB0 at 0x204).
- Why: the GK20A and GM20B voltage tables are selected and evaluated with the speedo (15.4); the GM20B NA mode uses the fused calibration (15.3).
- Without it: `clocks_init` returns ENODEV on GK20A and GM20B; GM20B NA mode calibrates by measurement when the fuse cannot be read.

### R15: PMC power-partition clamps
- File: the Tegra PMC driver (not present); passed as `NvTegraGpu::Config::pmc`
- Change: implement `INvTegraPmc::remove_clamping(NvTegraPmcPartition::Gpu3d)` (POWERGATE_3D).
- Why: 7.7 step 2 without a power domain (Tegra124/132/210 devicetrees name none for the GPU).
- Without it: power-up of a GK20A or GM20B node fails with ENODEV ("no power domain and no PMC ..."); tested with a fake PMC.

### R16: Kernel mappings of scattered pages
- File: the kernel's virtual memory layer (`src/Memory/` or the allocator) and an adapter implementing `nv_tegra::INvTegraCpuMapper`
- Change: map a list of physical pages contiguously into kernel virtual address space, write-combined, and unmap them again.
- Why: G4 (9.4): with an IOMMU, instance memory is built from individual pages and the CPU sees an object through such a mapping, recycled
  least recently used past 1 MiB.
- Without it: with an IOMMU, objects are contiguous blocks whose pages are mapped one by one into the IOMMU (open gap "scattered pages need
  R16"); without an IOMMU nothing changes.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraSubmitTest
```

Tests: NvTegraGpuClockTest (the generated GPU tables, ids, dividers, the search against an exhaustive search, NA arithmetic, fuse bit flips,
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

Last result of the unit check (wave 2, review after pass 6, `--clean`): `compile aarch64: ok (35 sources, 0 warnings)`, 33 of 33 tests
passed under ASan and UBSan, among them NvTegraGpuClockTest, NvTegraGpuTest, NvTegraGpuThreadsTest, NvTegraGpuUnitsTest,
NvTegraGpuUnitsThreadsTest, NvTegraGpuMemoryTest and NvTegraGpuMemoryThreadsTest. Earlier result (wave 2, pass 2): NvTegraSyncpointTest,
NvTegraSubmitTest, NvTegraFirewallTest, NvTegraHost1xTest, NvTegraHost1xPumpTest, NvTegraDebugTest, NvTegraDrmTest, NvTegraFalconImageTest,
NvTegraEngineTest, NvTegraEngineRegistrationTest, NvTegraEngineThreadsTest, NvTegraDcTest, NvTegraDisplayHubTest, NvTegraDcThreadsTest,
NvTegraHdmiTest, NvTegraMipiTest, NvTegraDpauxTest, NvTegraDsiTest, NvTegraSorMathTest, NvTegraSorTest, NvTegraHdcpTest,
NvTegraHdcpThreadsTest, NvTegraEdidTest, NvTegraDisplayDeviceTest, NvTegraDisplayTest and NvTegraDisplayThreadsTest passed under ASan and
UBSan: `driver-unit-check: NvTegra passed`.