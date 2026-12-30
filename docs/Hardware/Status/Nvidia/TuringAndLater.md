# NVIDIA Turing and later (TU10x to GB20x): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater` (manifest `Driver.unit`, name `NvTuring`, namespace
`hardware::nv_turing`, prefix `NvTuring`) is the family unit for the 24 chips of document section 1.1: TU102 to TU117, GA100, GA102 to
GA107, AD102 to AD107, GH100, GB100/GB102 and GB202 to GB207. It is written from
[docs/Hardware/Nvidia/TuringAndLater.md](../../Nvidia/TuringAndLater.md) and its companions (`.Commands.md`, `.Qmd.md`,
`.Descriptors.md`, `.Formats.md`, `.Mmu.md`, `.Registers.md`, `.HostRegisters.md`, `.VideoMethods.md`, `.VideoStructures.md`). It is
built for every architecture (`arch: all`: the chips are PCIe cards) and needs the wave 1 units MemoryAndFifo (memory, BARs, the MMU
formats, TLB invalidation, PFIFO, runlists, channels, fault buffers) and GspRm (booting and talking to GSP-RM). **It has never run on
hardware**, and there is no QEMU machine with an NVIDIA GPU: everything is checked against register models and against the formulas
of the document.

State after implementation pass 6: pass 6 added the driver instance and the registration (`NvTuringInstance`,
`NvTuringRegistration`: M1, M2), its PCI side (`NvTuringPci`: the BAR walk with sizes and the Resizable BAR entries, A11; the function
level reset with the GFW wait after it, K1; MSI) and the interrupt path with its fast routine, deferred work and polling fallback
(`NvTuringIrq`, J4). The instance identifies the chip, waits for its firmware boot, resets a GPU on which a previous driver left WPR2
set, reads VRAM size, display fuse and engines, arms the interrupt tree and offers the probe (`IGpuProbe`) upward; it does not boot
GSP-RM yet, so it offers no display, 3D device or video codec. Pass 5 added the bring-up building blocks (`NvTuringBringUp`: GFW and FSP boot waits, PMC enable
and engine reset, the engine list from the device information table, the PRAMIN window, VRAM size, VPR state and FB set-up, B1-B4 and
part of B5 and K1), the firmware file names and the GR list and NET_img.bin parsers with their loader (`NvTuringFirmware`, B9, B10),
and the vector and PMC interrupt trees with discovered vectors (`NvTuringInterrupt`, J1). Before that, passes 1 to 4 did: the generated method, kind, QMD, descriptor, format, register and video tables (A1-A6),
identification and the per-chip facts (A7-A10), the whole image layout and PTE kind section (D1-D10), the macro engine encoder, checker
and interpreter (G1-G3), texture headers and samplers (F5), compute dispatch (F6), draws with their index, vertex and render-target
state (F7), inline-to-memory and copy-engine launches (F8) and the barriers, reports, queries and fences (F9) are done and tested.
Wave 2 pass 1 added the non-GSP GR register bring-up of 7.3 (`NvTuringGr`: topology and floorsweeping, init_fs, ZCULL, the ZBC
tables, the FECS/GPCCS resets, golden preparation; B8 except the ACR boot of FECS/GPCCS and golden context generation), the memory
wiring on MemoryAndFifo (`NvTuringMemory`: MMU formats, mappings with kinds, compression, the GA102 PLC rule and Turing COMPTAGLINE,
TLB invalidation, BAR1/BAR2 binding with the BAR flush; B6, C1-C3, C5), the VPR scrubber run on NVDEC0 through the Falcon unit
(`NvTuringVpr`, B5 except WPR) and the fault buffer with the per-family engine ID tables and recovery choice (`NvTuringFault`, C4).
Wave 2 pass 2 added the GSP-RM path (`NvTuringGsp`, B7, and the GSP-RM half of K2) and wired it into the instance.
Wave 2 pass 3 added command submission without GSP-RM (`NvTuringChannel`: the FIFO set-up and runlists of TU10x/TU11x and GA10x,
doorbell tokens of every family, the subchannel rules, channel bring-up and teardown, GPFIFO submission with the GPPut ordering of 16,
the kernel's fence on a slot, and the recovery sequence of 10.9; E1-E4 and most of E5), not yet used by the instance.
Wave 2 pass 4 (the third implementation pass of wave 2) added the video builders (`NvTuringVideoDecode`: the common video methods of
13.2 for NVDEC, NVENC and NVJPG, and the NVDEC H.264 picture structure, reference entries, slice table, session buffer sizes, method
sequence and status read-back of 13.3 with the HEVC and VP9 buffer sizes; I2, I3), and made the video channel's SET_OBJECT carry
ENGINE SW as 13.2 states (it wrote engine 0 before).
Wave 2 pass 5 added the Ampere runlist interrupts (`NvTuringRunlistIrq`, J3) on `NvTuringIrq`, with a mailbox per runlist handed
to an `INvTuringRunlistEvents` receiver in the deferred work.
Wave 2 pass 6 added the channel table and recovery dispatch (`NvTuringRecovery`, the rest of E5 that belongs to the kernel): MMU
faults found by their instance block and runlist interrupts routed to `nv_turing_recover` for the whole TSG, with the owner told
which channels died and why (the hook its error notifier is written from) and which engines need initialising again.
Wave 2c pass 1 added the Turing FIFO interrupt (J2): the PMC stall tree walk in `NvTuringIrq`, `NvTuringFifoIrq` on PMC bit 8 with
MemoryAndFifo's PFIFO/PBDMA handler, CTXNOTVALID with the channel disabled and its TSG preempted before the clear (also on Ampere in
`NvTuringRunlistIrq`), and the FIFO receiver and interrupt-context channel lookup in `NvTuringRecovery`.
Wave 2c pass 2 wired the non-GSP path into the instance as checklist step 9: `NvTuringInstmem` (VRAM objects with system-memory
shadows written through PRAMIN, and the page-table memory of MemoryAndFifo's address spaces in VRAM) and `NvTuringHost` (the 7.2 order:
PMC, VRAM size and the VPR scrub, the FB set-up with the flush page and the MMU debug buffers, BAR2 then BAR1 bound to VRAM page
tables, the fault buffer reached through BAR2, PFIFO and the runlists in VRAM, the Turing FIFO or Ampere runlist interrupts, the
recovery table), kernel copy channels end to end (instance block, USERD and the copy engine's method buffer in VRAM, ring, push
buffer and fence in system memory, submission with the fence, faults routed to recovery or a BAR rebind), and the non-GSP suspend of
what the host holds (B5, M5; E and K2 progress). `tests/FakeNvTuringHost.hpp` is a GPU model with PRAMIN, a VER2 MMU walker, BAR2, the
runlist submits and a GPFIFO consumer that runs push buffers into a method log and executes semaphore releases.
Wave 2c pass 3 added kernel channels through GSP-RM (`NvTuringGspHost`, E6): the engines and runlists from RM's device information
table, the falcon context sizes and the method buffer size, VRAM from the usable FB regions through PRAMIN, the kernel address space as
host-owned VER2 tables in VRAM given to RM as an externally owned VA space (SET_PAGE_DIRECTORY), and copy and video (NVDEC, NVENC,
NVJPG) channels: instance block and USERD in VRAM, method buffer, ring, push buffer and fence in system memory, the channel object,
bind and schedule, the falcon context buffer promoted, the engine object, SET_OBJECT on subchannel 4 for video, submission with RM's
doorbell token and the kernel's fence, RC_TRIGGERED killing a channel; started by `NvTuringGsp` after the boot, taken down before
unload and suspend and built again after resume. `nv_turing_tlb_invalidate` and `NvTuringInstmem` now also serve the GSP path (the
host owns the tables there too); Hopper and Blackwell are refused (no host TLB invalidation form, Open gaps).
Wave 2c pass 4 added H.264 decoding on NVDEC0 through GSP-RM (I6): the engine interface and its GSP-RM channel
(`NvTuringVideoEngine`), the decode session (`NvTuringNvdecH264`) and the `IVideoCodecDevice` the instance now offers as
`video_codec()` (`NvTuringVideoCodec`), checked against an NVDEC model that decodes from the references the session names
(`tests/FakeNvTuringNvdec.hpp`, NvTuringNvdecTest).
Wave 2c pass 5 added NVENC and NVJPG (`NvTuringVideoEncode`, I4): the setup structures of the three NVENC codecs with the magic word
of the five firmware interface versions and the gpTimer timeout, the firmware's magic check, every buffer-address method of the
classes 0xc5b7, 0xc7b7, 0xc9b7, 0xc9d1 and 0xe7d0 resolved per class (the same buffer sits at different offsets in different
classes), SET_CONTROL_PARAMS, SET_PICTURE_INDEX, the multi-core methods, and the `nvenc_pic_stat_s`, `nvjpg_dec_status` and
`nvjpg_enc_status` read-back (NvTuringVideoEncodeTest); the encode sequence itself stays the document gap of 19. It also closed L1:
every quirk of 16 is mapped below to the code that applies it and the test that checks it, and a new NvTuringGspHostTest case
(`gsp_path_quirks`, TU104 r535, GA104 and AD104 r570) checks that on the GSP-RM path the host writes no register RM owns (no doorbell
enable, BAR bind, VPR, PFIFO or runlist register: only the PRAMIN window, its own TLB invalidations and the doorbell) and still rings
the doorbell only after GPPut is in USERD.
Wave 2c pass 6 added graphics through GSP-RM (E7) in `NvTuringGspHost`: `GpuMemory`, this unit's `INvGspGpuMemory` (zeroed VRAM
blocks at the page size, privileged mappings in the externally owned kernel space or in RM-shared VA spaces of host-owned tables whose
directory levels over RM's 512 MiB window at 4 GiB are reported for COPY_SERVER_RESERVED_PDES and never written into), the GR context
plan, GspRm's golden-context channel at every start, the TU10x 570.144 scrubber channel on a fixed channel ID with its GR fini at stop,
and graphics kernel channels (`create_channel(Graphics)`: the later-channel promote, the 3D and compute objects, SET_OBJECT on
subchannels 0 and 1 as the first submission), checked in NvTuringGspHostTest `graphics`, `graphics_failures` and `gpu_memory`.
Not done yet: the FECS/GPCCS ACR boot (B8, so no graphics channel and no golden context without GSP-RM), display (H2), channels surviving a non-GSP suspend (K2), and the upper interfaces beyond the probe and the video codec
(M3, M4). An independent review after pass 6 checked the document against the code (more than 60
register offsets, fields and constants of 1.1-1.3, 4.1-4.4, 5.1-5.6, 7.1, 11.1, 11.2, 11.9, 12, 13.1 and 14.1: no difference
found), re-ran the threaded tests under TSan, and fixed one defect: every start of the instance (each resume) allocated a new
message line, which the platform cannot take back, so suspend/resume cycles used up the interrupt vectors; the line of the first
start is now kept (`NvTuringIrq::start(..., kept)`, tested in NvTuringIrqTest `kept_line` and NvTuringInstanceTest).
A second independent review after wave 2 pass 6 checked 9.7 (fault buffer set-up, entry, recovery), 10.2-10.9, 14.1-14.3,
5.1 and the TU102, GA100 and GH100 fault identifier tables of the Registers companion entry by entry, and fixed one defect: the
TU102 table knew only BAR1_FN0-2 and BAR2_FN0, so a BAR1 or BAR2 fault of functions 3-63 (1-63 for BAR2) decoded as Unknown and
was sent to channel recovery instead of a BAR rebind; it now has the companion's 64 functions of each (NvTuringFaultTest).
A third independent review after wave 2c pass 6 checked 5.2-5.6, 7.1-7.3 (every address and value of the 7.3 table and init_fs),
10.2-10.10, 11.2, 11.10, 14.3 and 16 against the code (no register difference found) and fixed three defects: `nv_turing_gr_init`,
`nv_turing_gr_init_fs` and `nv_turing_gr_init_zcull` trusted the counts of a caller's `NvTuringGrTopology` (an SM count above the SM
list, an SM on a GPC or TPC that does not exist, more PPCs than the arrays read past them, and init_fs could stop half-way with steps
1 and 2 written); they now check the whole topology first and refuse it with nothing written (NvTuringGrTest). `NvTuringGspHost`
trusted RM's FB regions: a region whose page rounding wraps at the top of the address range, or that ends past RM's `fb_length`,
became a heap; such regions are now skipped (NvTuringGspHostTest `start_failures`). And 11.10's third SET_PRIV_REG register, the
conservative rasterisation control (0x418800, Hopper 0x420800, bits 24:23), had no builder: `nv_turing_set_conservative_raster_priv`
(NvTuring3dInitTest `conservative_raster`, every 3D class through the FECS model).

## Checklist

Derived from section 18 of the document and from every other section, in bring-up order. `[x]` = implemented and tested by a host
test, `[ ]` = not done yet, `[gap]` = cannot be done, with the cause under "Open gaps".

### A. Tables and identification (1, 3, 4.1, 5.6, 10.5, 11.1, 12, 13.1; companions; checklist 1, 2)

- [x] A1 `generate_tables.py` writes `NvTuringMethods.hpp` from `TuringAndLater.Commands.md`: host, 3D, compute, inline-to-memory,
      copy and NVDEC methods (24/350/44/71/50/167 methods), offsets, array strides, the per-class "defined in" masks, every field and
      enumeration (`mthd::<family>::k<Method>`, `mthd::<family>::<method>::k<Field>` and `::<field>::k<Value>`)
- [x] A2 `generate_tables.py` writes `NvTuringKinds.hpp` from `TuringAndLater.Mmu.md`: the TU102 (243) and GH100 (16) kind name lists
      and the sixteen kind constants (the generator checks that both lists agree on the first sixteen)
- [x] A3 `NvTuringQmd.hpp` generated from `TuringAndLater.Qmd.md`: QMDV02_02, V03_00 (64 words), V04_00, V05_00 (96 words), 546
      fields as `StructField {lo, bits, stride}` with every enumeration; the generator checks each layout's field count against the
      companion's "N fields", duplicate names, values that do not fit their field and fields past the end
- [x] A4 `NvTuringDescriptors.hpp` generated from `TuringAndLater.Descriptors.md`: the eleven texture header layouts (version 1 and 2,
      colour-key and structured-buffer ones included), TEXSAMP (eight word tables joined into one layout) and SPHV4 types 1 and 2 (32
      words), 783 fields; "N values, see ..." and "the same list as the layout without colour key" are resolved by the generator
- [x] A5 `NvTuringFormats.hpp` generated from `TuringAndLater.Formats.md`: 228 formats with render-target and ZS-target values, version
      1 and 2 COMPONENTS, per-channel and version-2 data types, the swizzle resolved to X/Y/Z/W_SOURCE values, the capability bits and
      the minimum hardware, plus the TEXHEAD_V2_1DRT COMPONENTS for buffer formats (the `_SRGB` variant for sRGB formats). The kind of a
      ZS format is D9's `nv_turing_image_kind` by `NvTuringZsClass`: the Formats companion has no kind column
- [x] A6 `NvTuringRegisters.hpp` generated from `.Registers.md` / `.HostRegisters.md` (`reg::<section>::k<Register>` offsets,
      `RegArray` with strides and counts for indexed registers and its bounds-checked `at()`, `RegRange` for windows, every field and
      value, the in-memory layouts such as RAMIN and the fault-buffer entry) and `NvTuringVideo.hpp` from `.VideoMethods.md` /
      `.VideoStructures.md` (NVDEC, NVENC and NVJPG methods per class, their fields and status codes; every structure with its size,
      alignment, members and bitfields, the generator checking each size against the member types). Spot checks against the companions
      and cross-checks with MemoryAndFifo's PTOP and PRAMIN constants in NvTuringTablesTest
- [x] A7 chip table of 1.1 (`nv_turing_chips`, `nv_turing_find_chip`): name, family, SM version, graphics/display presence, non-GSP
      path, FSP boot, copy/NVDEC/NVENC masks of 1.3, the classes of 11.1/12/13.1, the architectural engine limits and RM object counts
      of 13.1, the 7.3 GPC/TPC/PPC maxima; cross-checked against MemoryAndFifo's channel classes and generations and GspRm's chip list
- [x] A8 identification of 1.2 (`nv_turing_identify`): BOOT_1 read first, BOOT_0 and BOOT_42 decode, dead device, pre-NV10,
      pre-Fermi, BOOT_0/BOOT_42 mismatch, foreign family, unknown chipset in range (Orin, 0x165)
- [x] A9 SM version rule and the occupancy table of 3 (`nv_turing_sm_version`, `nv_turing_occupancy`); class choice of 10.5
      (`nv_turing_pick_class`, highest per role, memory-to-memory 0x40 before 0x39); Turing PCI device ID blocks
- [x] A10 bus and platform facts (`nv_turing_platform`): DMA mask 47/52 bits (4.1), PCI config mirror, PRAMIN window register and base
      shift and target field (4.3), display fuse register (5.6, `nv_turing_display_fused_off`), VRAM-size source, FSP boot status
      register, PBDMA stride, ZBC index bits
- [x] A11 BAR mapping in the driver instance's probe: BAR0 16 MiB, BAR1 and BAR2/BAR3 sizes and resizable BAR (4.1) (pass 6:
      `NvTuringPci`; the Resizable BAR entries are read and checked, never changed: Open gaps)

### B. Bring-up (5.1, 5.6, 6, 7, 8; checklist 3, 4, 5)

- [x] B1 GFW boot wait (7.1: PGC6 AON_SECURE_SCRATCH_GROUP_05 progress, the 4 s budget) and FSP boot wait on Hopper/Blackwell
- [x] B2 PMC: enable/reset of engines (5.1), PMC_ENABLE on Turing vs the per-engine reset registers of 4.4
- [x] B3 device information table read through MemoryAndFifo's PTOP decoder (4.4) into the engine list of this unit
- [x] B4 PRAMIN window through MemoryAndFifo with this unit's platform facts (4.3)
- [x] B5 VRAM size and FB init (7.2) through MemoryAndFifo; VPR and WPR regions (8) through Falcon/GspRm
      (pass 5: VRAM size, FB set-up and the VPR check are done in `NvTuringBringUp`; wave 2 pass 1: the scrubber run on NVDEC0
      through Falcon's `nv_falcon_vpr_scrub` is done in `NvTuringVpr` (HS v1 on Turing, HS v2 on GA102+, NvTuringVprTest); wave 2c
      pass 2: run in the 7.2 order by `NvTuringHost` (the flush page, the two MMU debug buffers in VRAM, NvTuringHostTest
      `bring_up`). The WPR regions are made by the booter (B7, on the GSP path) and by ACR when it boots FECS/GPCCS (B8): no host
      step of their own)
- [x] B6 BAR1/BAR2 binding (9.6) through MemoryAndFifo (wave 2 pass 1: `nv_turing_bar_bind`/`unbind` in `NvTuringMemory`: the bind
      registers of TU102+, the bind wait, the BAR flush of quirk 16; NvTuringMemoryTest. Placing the BAR2 page tables in VRAM through
      PRAMIN is the caller's: the instance does it with B7/E1)
- [x] B7 GSP-RM path (7.4): build `NvGspDeviceConfig`, implement `INvGspDeviceEvents`, call boot / service_interrupt / drain /
      suspend / resume (GspRm request R3) (wave 2 pass 2: `NvTuringGsp`: GspRm's request R2 done here through the VideoBios unit (the
      VBIOS shadowed from the PRAMIN copy or the PROM window, the type 0xE0 images concatenated past the EFI image, the PC-AT length,
      BIT 'p' +0); GspSystemInfo from the BARs and the configuration space; the device booted, the GSP stall vector of RM's interrupt
      table registered with `NvTuringIrq` (fast routine `service_interrupt`, deferred `drain` on SWGEN0), events counted, unload,
      suspend and resume over `INvGspPreservedMemory`, a Failed device kept until a function level reset; wired into
      `NvTuringInstance` as step 8. NvTuringGspTest against GspRm's whole-GPU model on TU104, GA104 and GH100 with both versions,
      NvTuringInstanceTest `gsp_refused`. The channels registered in `channels()` and their `free_dead()` come with E6)
- [ ] B8 non-GSP GR bring-up of 7.3 (TU10x, TU11x, GA102-GA107): the register writes, floorsweeping (GPC/TPC/PPC masks), the
      unnamed registers listed in 19, and the ZBC tables (the LTC index and colour words of 5.6 and the GR colour, depth and stencil
      entries of 7.3; moved here from F1: they are GR and L2 register state, not channel state, and GSP-RM owns them on its path)
      (wave 2 pass 1: done in `NvTuringGr` and tested in NvTuringGrTest: topology and floorsweeping, tile map, init_fs, ZCULL, ZBC
      tables in LTC and GR for Turing and GA102, the full register sequence for Turing and GA102 in write order, idle wait, FECS/GPCCS
      context-switch resets, golden preparation and GR vectors. Remaining: booting FECS/GPCCS through ACR (Falcon unit) and
      generating the golden context through FECS methods)
- [x] B9 `sw_bundle_init`/`sw_method_init`/`sw_ctx`/`sw_nonctx` and NET_img.bin parsing (7.3, 8): bounds-checked parser with
      truncation and bit-flip tests
- [x] B10 firmware file names per chip and per path (8): GSP, booter, FWSEC (via VBIOS), GR (FECS/GPCCS) for the non-GSP path,
      NVDEC/SEC2 images (FWSEC is not a file: GspRm takes it from the VBIOS image, R2)

### C. Memory management (9.1-9.7; checklist 6, 7)

- [x] C1 page tables version 2/version 3 through MemoryAndFifo; per-chip VA bits and big page size (`nv_turing_mmu_format`,
      `nv_turing_space_init`)
- [x] C2 PTE kinds applied to mappings (`nv_turing_mapping_kind`, compression only with GSP-RM, 16) and the GA102 PLC page rule in
      the VRAM allocator (`nv_turing_page_kind`, `nv_turing_map`: runs split where the per-page kind changes)
- [x] C3 TLB invalidation (9.5) through MemoryAndFifo, with the per-chip register choice (`nv_turing_tlb_invalidate`: ack global for
      unmap and rights reduction; refused on GSP-only chips)
- [x] C4 fault buffers (9.7): VALID rule, the engine ID tables per family, the replayable/non-replayable split, recovery dispatch
      (`NvTuringFault`: TU102, GA100 and GH100 engine tables with NVIDIA's PERF/IFB values, buffer 0 set-up and drain through
      MemoryAndFifo, VALID cleared after each entry, the IFB clear read, BAR rebind or channel recovery chosen per fault;
      NvTuringFaultTest. The channel lookup by instance block belongs to E5)
- [x] C5 COMPTAGLINE (Turing) programming in mappings without GSP-RM (`nv_turing_map`: 1 + (address >> 16) per run on Turing, none
      from GA100 on; see integration request R3)

### D. Image layouts and kinds (9.4, 9.8; checklist 11, 14)

- [x] D1 GOB byte arrangements (Turing colour, Blackwell 8-bit and 16-bit) and the GOB type choice; FermiZS and BlackwellZ24 refused
- [x] D2 block-linear offset of a byte (block order x, y, z; GOB order inside a block) and the z-slice offset
- [x] D3 block size choice (steps 1-5: height and depth thresholds, 2D-slice view, clamp to the level, video, maximum block size)
- [x] D4 sparse block shapes (64 KiB, 2D and 3D, per element size)
- [x] D5 mip levels, layers and size: per-level clamped tiling, pitch, padded rows and depth, level offsets, layer stride, size and
      alignment, explicit pitch rule, mip tail of sparse images, tile mode word; overflow and bad-argument failures
- [x] D6 multisample grids (1, 2, 4, 8, 16) and sample positions (plain and Direct3D), 16-sample positions refused (19)
- [x] D7 linear images and linear pitch (128-byte alignment, explicit pitch multiple of 32)
- [x] D8 DRM format modifiers: encode/decode with every must-be-zero rule, the scanout lists (Turing-Ada desktop layout, Blackwell by
      pixel size, 3-byte Blackwell linear only) and the scanout check
- [x] D9 PTE kinds: NVK's kind per depth/stencil class, the uncompressed fallback table, compressible test, mapping rule,
      `_DISABLE_PLC`, Turing COMPTAGLINE formula, GA102 post-L2-compression exclusion rule
- [x] D10 CPU tile/untile between linear buffers and block-linear levels (bounds-checked, runs of 16 or 8 bytes)

### E. Command submission (6, 10; checklist 8, 9)

- [x] E1 channel bring-up and teardown without GSP-RM (10.8) through MemoryAndFifo: instance block, RAMFC, USERD, GPFIFO, runlist
      (wave 2 pass 3: `NvTuringFifo::init` runs MemoryAndFifo's GK104-TU10x FIFO init on Turing and every runlist block named by the
      device information table on GA10x, and keeps each runlist's engines, reset IDs, PBDMAs, channel count, channel RAM and vectors;
      `NvTuringRunlist` lays out TSGs with their channels into the idle half of a double buffer, reads it back through the BAR (10.6) and
      submits it; `NvTuringChannel::create`/`destroy` do 10.8 in order with every failure undone: USERD clear of 10.3, RAMFC with the
      caller's subdevice mask, the PDB with the unused subcontexts INVALID, bind, runlist, enable, doorbell; disable, TSG preempt,
      runlist, unbind. NvTuringChannelTest on TU104 and GA104 word by word against 10.2 and 10.6)
- [x] E2 doorbell enable and tokens (10.7, usermode class 0xc461/0xc561/0xc661/0xc761) (`nv_turing_doorbell_token` for every family,
      GB10x refused: 10.7 gives no form; the enables of 16 at 0xb65000 and runlist +0x300 through MemoryAndFifo's inits, checked in the
      test; the usermode class per chip is in A7)
- [x] E3 submission path: GPFIFO entry, GPPut, barrier, doorbell (6, 10.4); push-buffer encoder for 10.5 (increasing, non-increasing,
      immediate, one-increment headers, the subchannel rules) (the header encoder is MemoryAndFifo's push writer, used by every builder
      of F; this unit adds `nv_turing_subchannel_route` (host, front end, GRCOPY, engine, software subchannels 5-7) and
      `nv_turing_bind_subchannels` (10.8 step 6 as NVK does it); `NvTuringChannel::submit` with the GPPut / barrier / read-back / doorbell
      order of 16, a full ring waiting 2 s, `reclaim` from GPGet)
- [x] E4 fences with host semaphores (10.10) and engine-side reports (10.11) (the builders are F9's; `NvTuringChannel::emit_fence`,
      `fence_value` and `wait_fence` keep the sequence, read the slot back with MemoryAndFifo's reader and its BOOT_0 presence check)
- [x] E5 recovery (10.9): channel and TSG kick, engine reset, error notifier (wave 2 pass 3: `nv_turing_recover` runs MemoryAndFifo's
      sequence for the channels of one runlist: block, preempt, disable, PBDMA wait, the reset through PMC of every engine of the
      runlist holding one of their TSGs, the runlist without them, fault clear, unblock; the channels answer Killed (nouveau's ENODEV)
      from then on. Wave 2 pass 6: `NvTuringRecovery` keeps the table of live channels (caller's slots, the channel lock), finds the
      channel of a fault-buffer entry by instance block and aperture (9.7) in the MMU interrupt without a lock and marks it pending
      (tagged slots with a generation, so a fault that raced with the channel's removal is dropped as stale), and in the deferred work
      recovers every live channel of the faulting TSG (10.9 step 2), one `nv_turing_recover` per runlist; as the 14.3 receiver
      (`INvTuringRunlistEvents`) a CTXSW timeout recovers its TSG, a fatal PBDMA error its channel's TSG, BAD_TSG or a reason without
      its record the whole runlist. The owner gets `channel_killed` with the causes (MMU fault, CTXSW timeout, fatal PBDMA, runlist,
      TSG sibling) and `runlist_recovered` with the engines reset. The error notifier itself is the user buffer of 17's
      CHANNEL_ALLOC, whose layout the document does not give: it is written by the uAPI (M4) from `channel_killed`. NvTuringRecoveryTest,
      also under TSan. Using it in the instance comes with the non-GSP wiring)
- [x] E6 channel allocation through GSP-RM (GspRm objects/FIFO): runlist and doorbell from the RM reply (wave 2c pass 3:
      `NvTuringGspHost`. Start-up: NV2080_CTRL_CMD_FIFO_GET_DEVICE_INFO_TABLE (with NV_CE_GRCE_MASK on GB20x), the constructed-falcon
      context sizes, CE_GET_FAULT_METHOD_BUFFER_SIZE, `NvTuringInstmem` over the two largest usable FB regions of the static information
      (GspRm.md 9.4; PRAMIN for the CPU's writes), the kernel space as VER2 tables in VRAM, FERMI_VASPACE_A IS_EXTERNALLY_OWNED and
      NV0080 SET_PAGE_DIRECTORY with the root (4 entries, VIDMEM) (GspRm.md 9.1, as nouveau gives its VMs to RM), every step undone on
      a refusal. Channels on copy engines with their own runlist and on NVDEC/NVENC/NVJPG (GspRm.md 10.6 steps 1-6, 10.7): a 4 KiB
      instance block (RAMFC its first 0x200 bytes) and USERD zeroed in VRAM, the method buffer in system memory, ring, push buffer and
      fence slot in system memory mapped into the kernel space (TLB invalidated, 9.5), `nv_gsp_alloc_channel` (chid above RM's
      reserved ones, privileged), the token of RM's reply, the channel in the device's RC table, the falcon context buffer zeroed in
      VRAM, mapped with 4 KiB pages and promoted, the engine object (0xe0000000 | chid), on a video engine SET_OBJECT {class, ENGINE
      SW} on subchannel 4 (13.2) as the first submission. Submission of 6/10.4/16 through MemoryAndFifo's ring with USERD reached
      through PRAMIN (`NvTuringPraminSpace`), the kernel's fence (10.10); RC_TRIGGERED (`NvTuringGsp::on_channel_error`) kills the
      channel (submit and wait answer Killed); destroy frees the engine object, then the channel, then the memory, and keeps the memory
      when RM refuses the free. `NvTuringGsp` starts it after the boot and the vector, stops it before unload and suspend, starts it
      again after resume, and gives its memory back without RPCs when the device is discarded. NvTuringGspHostTest against GspRm's RPC
      rig with an RM model that programs RAMFC and the PDB as RM does and the GPU model of `tests/FakeNvTuringHost.hpp` running the
      channels: TU104 r535, GA104 and AD104 r570, every start and channel refusal, ring and push-buffer wrap, a stuck engine, RC from
      another thread; NvTuringGspTest checks the start on the running device. Hopper and Blackwell refused: Open gaps)
- [x] E7 graphics channels through GSP-RM: the GR context buffers and the golden-context channel of GspRm.md 11.1, then graphics
      channels with SET_OBJECT 3D/compute (10.8 step 6) on the GSP path (wave 2c pass 6: `NvTuringGspHost::GpuMemory` implements
      GspRm's `INvGspGpuMemory`: VRAM blocks of `NvTuringInstmem` aligned and rounded to the page size asked for (4 KiB, 64 KiB, 2 MiB)
      and zeroed through PRAMIN; privileged pitch mappings at that page size, VA aligned to max(alignment, page), read-only where asked,
      TLB invalidated (9.5), in the kernel space (handle 0x90f10001) or in an RM-shared space; `reserve_rm_window` makes an RM-shared
      space (VER2 tables in VRAM over [1 MiB, 2^40), the window [4 GiB, 4.5 GiB) taken out of its VA allocator), makes the directories
      over the window and reports PD3, PD2 and PD1 (page shifts 47, 38, 29; 32, 4096 and 4096 bytes) from the root down; at most two
      such spaces at a time. `start` then (step 4) reads the GR plan on RM's internal client, runs `nv_gsp_golden_context` (an
      RM-shared space, the privileged GR channel 0xf1f00000 on the first usable chid, every buffer promoted, the 3D object, all freed
      but the globals) and on TU10x with 570.144 `NvGspScrubberChannel::init` on chid first + 16 (the same at every start: kept across
      suspend); a refusal leaves copy and video running and `graphics_status()` names the step (NoGr, Plan, Golden, Scrubber).
      `create_channel(Graphics, 0)`: the channel on GR0's runlist in the kernel space, `NvGspGrContext::promote` (MAIN and PATCH of
      its own, the globals shared, no UNRESTRICTED map), the 3D object (0xe0000000 | chid, where the chip has graphics) and the compute
      object (0xe0100000 | chid), then `nv_turing_bind_subchannels` (3D on 0, compute on 1) as the first submission; destroy frees the
      objects and the channel (newest first), then unmaps and frees MAIN and PATCH. `stop` takes the scrubber channel down after the
      channels (bTeardown 1, its object, channel, VA space), and the globals go with the host's memory; `abandon` gives everything
      back without RPCs. NvTuringGspHostTest `graphics` on TU104 r535 and r570 (scrubber), GA104 (a 2 MiB-page buffer) and AD104: the
      RPC order, the reserved-PDE parameters, every promoted VA walked by the GPU model through the channel's root to its VRAM, RM's
      window entry (a marker the RM model writes) intact when RM makes each 3D object, the graphics channel's methods run, destroy,
      stop and a second start; `graphics_failures`: each refusal (no GR0, plan, reserved PDEs, promote, 3D object, VRAM running out,
      scrubber) and each graphics-channel refusal with nothing left; `gpu_memory`: the adapter's refusals, zeroing, alignment,
      the window never handed out and a space released with mappings)

### F. Push-buffer builders (11; Commands, Qmd, Descriptors, Formats companions; checklist 11)

- [x] F1 3D state initialisation (11.2 steps 1 to 12, `NvTuring3dInit.hpp`) for every 3D class from TURING_A to BLACKWELL_B as one
      all-or-nothing group: SET_OBJECT, the macro upload, the two SET_PRIV_REG bit clears at the Volta-to-Ada or Hopper addresses, the
      basic, raster, root-table, binding and shader state, the zcull channel state (SET_ZCULL, SET_ZCULL_BOUNDS, SET_ZCULL_STATS),
      constant buffer 0 (scratch, select, bind in every group, zero fill) and the pools; the class differences (no FIFO config on
      Blackwell, shader cache control from Ada, root table prefetch from Ampere B, texture header version from Hopper). The ZBC tables
      are GR register state and moved to B8; the compute class's pools are F6's `nv_turing_compute_init`
- [x] F2 SET_PRIV_REG through FECS (11.10, `NvTuringMacros.hpp`): the macro and `nv_turing_set_priv_reg`, run against a FECS model
      that answers and one that never does; the three registers 11.10 names: the two of 11.2 step 3 and the conservative
      rasterisation control (bits 24:23 of 0x418800, Hopper 0x420800) through `nv_turing_set_conservative_raster_priv`, whose field
      values 11.10 does not explain (the caller's, Open gaps "3D init decisions")
- [x] F3 shader programs (11.3, `NvTuringShader.hpp`): the type 1 (VTG) and type 2 (PS) program headers of SPH version 4 from a
      description (every system value, generic and texture map, interpolation modes, outputs, the extension fields), the pipeline stage
      binding (SET_PIPELINE_SHADER, REGISTER_COUNT, BINDING, PROGRAM_ADDRESS_A/B, PROGRAM_PREFETCH from Ampere B on) and the
      instruction cache invalidation on the 3D and compute classes; every refusal zeroes the header
- [x] F4 constant buffers and bindless binding (11.4): select, load (offset and data), bind and unbind per group and slot, and the
      bindless constant buffer handle in the Turing-to-Ada and Hopper-and-later layouts
- [x] F5 texture headers and samplers (11.5, Descriptors): TEXHEAD_BL/PITCH/1D (Turing to Ada) and TEXHEAD_V2_BL/V2_PITCH/V2_1DRT
      (Hopper and later) from an image or buffer view and the format table (components, types, swizzle composition, sRGB, every
      texture type including cubes and cube arrays, mip view range, multisample modes), TEXSAMP from a sampler description, the
      texture handle (19:0 header, 31:20 sampler) and the 32-zero-byte null descriptor; every refusal zeroes the output. The colour-key
      and structured-buffer headers are a gap (Open gaps)
- [x] F6 compute dispatch (11.6): class to QMD version, QMDs of versions 2.2, 3.0, 4.0 and 5.0 (program, registers, barriers, block and
      grid, shared memory rounded and the MIN/TARGET/MAX SM configuration from A9, local memory and the 2.2 CRS size, eight constant
      buffers, two releases with membar and 64-bit payloads, the dependent QMD and dependence counter), refusals per field and per
      version, the scratch buffer sizing, the compute set-up methods (SET_OBJECT, shared and local windows, local memory, header and
      sampler pools with their cache invalidations) and the launch (SEND_PCAS_A, then PCAS_B on Turing or PCAS2_B from Ampere on), as
      all-or-nothing groups on MemoryAndFifo's push writer. Indirect dispatch (step 6) needs a macro and is part of G4
- [x] F7 draws (11.7, `NvTuringCommands.hpp`): SET_DRAW_CONTROL_A/B with DRAW_INDEX_BUFFER_BEGIN_END_A/B as NVK's run of four, or
      with DRAW_VERTEX_ARRAY_BEGIN_END_A/B, the global base vertex and instance, the index buffer (address, size, index size), vertex
      streams (format, location, frequency, size, instancing), colour targets (block linear and pitch, NVK's null target), SET_CT_SELECT
      and the depth target with SET_ZT_SELECT. Indirect and multi-draws are macros (11.7) and are part of G4
- [x] F8 inline-to-memory on KEPLER_INLINE_TO_MEMORY_B (LINE_LENGTH_IN to PITCH_OUT, LAUNCH_DMA, LOAD_INLINE_DATA) and copy-engine
      launches (pitch and block linear sources and destinations, KIND_BPP only on BLACKWELL_DMA_COPY_B, remap words, NVK's
      depth/stencil aspect remaps of 11.8 step 3, the semaphore release, linear copies split into 128 KiB lines). The I2M methods
      of the 3D and compute classes and of BLACKWELL_INLINE_TO_MEMORY_A are refused (Open gaps)
- [x] F9 barriers of the 11.11 table for the 3D and compute classes, the copy-engine wait, the host CPU-write barrier (before Hopper
      and from Hopper; refused on Blackwell, Open gaps), reports and queries of 11.12 (availability, timestamps by pipeline location,
      REPORT_ONLY counters, compute's WAIT_FOR_IDLE form), the copy-engine release and the kernel's fence release and acquire of
      10.10 on MemoryAndFifo's SEM_EXECUTE writer; every builder appends its whole group or nothing

### G. Macro engine (11.9)

- [x] G1 96-bit encoding (field positions, word order) and decoding
- [x] G2 checker for the encoding rules (operand codes, two STATE, LOAD1 without LOAD0, ADDC/SUBB pairing, MULH/LOOP/JAL/branch
      operands, JAL bit 15, one control flow per instruction, jump and loop targets, reserved output sources)
- [x] G3 interpreter (`NvTuringMmeMachine`): every ALU operation, carry/borrow, MUL/MULH, predicates, output slots with method
      increments, LOOP, branches with the end offset, JAL, END_NEXT, STATE, DREAD/DWRITE with the Blackwell immediate, the DMA FIFO
      barrier, the parameter FIFO; run-time failures (parameters, STATE refusal, data RAM bounds, FIFO not ready, refused method,
      step limit)
- [x] G4 the driver's macro library (`NvTuringMacros.hpp`): SET_PRIV_REG, indirect and multi-draws with and without a draw count in
      memory (vertex and indexed, any record stride, split into calls that fit the DMA FIFO) and the indirect dispatch copy of 11.6
      step 6, assembled at run time, passing the checker and run on the interpreter through an engine model
      (`tests/FakeNvTuringEngine.hpp`); the upload (start address RAM, LOAD_MME_INSTRUCTION_RAM, SET_MME_DATA_FIFO_CONFIG where the
      class has it). The shadow RAM control is not used by the library (no macro relies on shadowed method values). Indirect draws and
      dispatch refuse the Blackwell 3D classes (Open gaps)

### H. Display (12; checklist 12)

- [x] H1 display class sets per family (12) and the Blackwell scanout modifier rule (D8)
- [ ] H2 wire DisplayEvo (EVO/NVDisplay core, windows, cursor) without GSP-RM, and GspRm's display control with it; display fuse (A10)

### I. Video and other engines (13; VideoMethods, VideoStructures; checklist 13)

- [x] I1 video classes and limits per chip (13.1, in A7)
- [x] I2 video channel and common methods (13.2): SET_OBJECT on subchannel 4, semaphores, completion (wave 2 pass 4:
      `nv_turing_bind_subchannels` binds the chip's NVDEC class on subchannel 4 with ENGINE SW (0x1f, the Commands companion's host
      SET_OBJECT value); `NvTuringVideoDecode` maps each class to its engine and the companion's class mask (NVDEC classes outside the
      companion use the 0xc5b0 set, as NVK does), and builds SET_APPLICATION_ID with the engine's application values,
      SET_WATCHDOG_TIMER, SEMAPHORE_A-D release or unconditional trap with one or four words, awaken and flush disable, and EXECUTE with
      notify, awaken and predication (SET_PREDICATION_OFFSET_UPPER/LOWER on the classes that have them); NvTuringVideoDecodeTest)
- [x] I3 NVDEC H.264 decode sequence and buffer-size formulas (13.3) (wave 2 pass 4: `nv_turing_h264_picture` fills
      `nvdec_h264_pic_s` with every field of step 1 (the EOS marker, stream length, timeout, SPS/PPS/slice fields with their H.264
      ranges and the signed bit fields, FrameHeightInMbs doubling, tile format and GOB height, plane offsets, history sizes, field
      order counts, flat or given weight scales) and the DPB of step 2 (`nv_turing_h264_dpb_entry`); the slice offset table of step 3;
      the session sizes of step 4; the step 5 sequence as one group with the completion release (`nv_turing_nvdec_h264_decode`);
      `nvdec_status_s` read-back with truncation and bit-flip cases; the HEVC and VP9 buffer sizes of `nvdec_drv.h`. Built and checked
      word by word against the companions; never run on an engine: video channels need GSP-RM, I6 and M3)
- [x] I4 NVENC and NVJPG structures (13.4); the driver sequence is a document gap (19) (wave 2c pass 5: `NvTuringVideoEncode`:
      the magic words of NVENC 7.0, 7.2, 7.3, 8.0 and 8.2 and the firmware's upper-24-bit check, `nvenc_h264/h265/av1_drv_pic_setup_s`
      started (512, 1024, 768 bytes; zeroed, magic, gpTimer_timeout_val, a zero timeout refused) and checked, the NVENC applications
      (H264 1, H265 3, AV1 7) and the NVJPG ones (decoder 1, encoder 2); every buffer-address method of the companion as a buffer enum
      resolved per class from the generated table (references 0-15, the 0xc9b7 per-core buffers 0-3, the VP9 block at 0x04a8 on
      0xc9b7 and 0x0528 before it, SET_UCODE_STATE 0x0000 or 0x050c, the C5B7 task statuses against the later ones, NVJPG single on
      0xe7d0 and per core 0-4 on 0xc9d1), written as one all-or-nothing group with 256-byte aligned addresses below 2^40;
      SET_CONTROL_PARAMS with every field, SET_PICTURE_INDEX, SET_TOTAL_CORE_NUM with the core indices; `nvjpg_drv_pic_param_s` started;
      `nvenc_pic_stat_s`, `nvjpg_dec_status` and `nvjpg_enc_status` read back with truncation and every single-bit flip. NvTuringVideoEncodeTest
      against literal offsets of the companions, every method of every class counted and checked unique. Not offered: an encode or a
      JPEG job as a sequence (19), the CODEC_TYPE of H.265 and AV1, and the contents of the setup structures beyond magic and timeout
      (the fields are tabulated, their use by a driver is not described): Open gaps. `IVideoCodecDevice` encoding stays refused)
- [gap] I5 OFA methods and structures (13.5): not published (19)
- [x] I6 the `IVideoCodecDevice` upper interface for NVDEC (wave 2c pass 4: `NvTuringVideoCodec` offers H.264 decoding (13.3; the
      only codec whose decode sequence the document gives) through `NvTuringNvdecH264Decoder`, an `IVideoDecoder` on the CPU decoder's
      H.264 parser and DPB: Annex B or avcC input, the picture structure and DPB entries filled from the parsed SPS/PPS/slice (effective
      scaling lists, field pictures with the first field as a reference of the second, MBAFF, PAFF, long-term references, MMCO, POC
      types 0-2, frame_num gaps with non-existing frames copied from the previous reference, monochrome), 17 picture slots with NV12
      block-linear surfaces (TuringColor2D GOBs, the GOB height of `nv_turing_image_layout`), the session buffers of step 4, the step 5
      group run on the engine and its completion release checked, `nvdec_status_s` read back (errors counted), the picture untiled,
      cropped and converted to the asked output format; an engine failure (timeout, RC, no release) outputs a grey picture and breaks
      the session, a restart of the engine under a session is detected before any address of the old start is used. The engine is
      `NvTuringGspVideoEngine`, the NVDEC0 kernel channel of `NvTuringGspHost` (system memory mapped into the kernel space with a
      start generation), started by `NvTuringGsp` after every host start and stopped before every host stop; the instance offers
      `video_codec()` while it runs. NvTuringNvdecTest: 22 streams of tests/data equal, picture for picture and in output order, to the
      CPU decoder through the engine model `tests/FakeNvTuringNvdec.hpp`, which checks every method and structure field against the
      document and its own parse and decodes each picture from the references the session names; output formats, avcC, error status,
      every engine failure, allocation failure at every allocation, refusals, reset, the device. Encoding is refused (13.4 gives no
      sequence; I4))

### J. Interrupts (14; checklist 10)

- [x] J1 vector tree (14.1: virtual function region, leaf and top registers) and the PMC tree on Turing without GSP-RM
- [x] J2 FIFO and PBDMA interrupts (14.2) through MemoryAndFifo, CTXNOTVALID handling (wave 2c pass 1: `NvTuringIrq` walks the PMC
      stall tree of Turing without GSP-RM after the vector tree (`use_pmc`, `add_pmc`/`remove_pmc`: a routine per PMC bit, unknown
      bits disabled through 0x000180); `NvTuringFifoIrq` registers PMC bit 8 and runs MemoryAndFifo's `nvmf_gf100_pfifo_intr` in the
      fast routine (BIND/SCHED/CHSW errors with their codes, every PBDMA with the METHOD0 NOP and acknowledgement, RUNLIST, NON_STALL,
      unknown bits masked in 0x002140), writes INTR_PBDMA_ID back (5.3), reads and acknowledges the CTXSW timeout records
      (0x002a30, 0x003200 + 4e; records with bits 31:30 set skipped); a kill-mask error or CTXNOTVALID kills the channel, and for
      CTXNOTVALID the channel is disabled (PCCSR ENABLE_CLR) and its TSG's preempt started (0x002634) before INTR_1 is cleared (14.2
      step 2), the TSG coming from `NvTuringRecovery`'s lock-free lookup. The mailbox hands each batch to `INvTuringFifoEvents`;
      `NvTuringRecovery::fifo_fault` recovers the TSG named by each record on the runlist of its engine or of its channel, and every
      runlist of the engine or PBDMA whose record was lost; NON_STALL wakes `INvTuringNonStall`. On Ampere `NvTuringRunlistIrq` now
      treats CTXNOTVALID as a kill too and starts the TSG preempt at runlist +0x098 before the clear. Tested in NvTuringFifoIrqTest
      (TU104 PFIFO/PBDMA/PMC model `tests/FakeNvTuringPfifo.hpp`), NvTuringIrqTest `pmc_tree`, NvTuringRunlistIrqTest `ctxnotvalid` and
      NvTuringRecoveryTest `channel_lookup`, `fifo_events` and `fifo_interrupt_end_to_end` (the whole path with the deferred thread).
      Attaching it in the driver instance comes with the non-GSP instance wiring)
- [x] J3 Ampere runlist interrupts (14.3) (wave 2 pass 5: `NvTuringRunlistIrq` registers each runlist block's tree-0 vector, `+0x160`,
      with `NvTuringIrq` (runlists sharing a vector share one registration; all or nothing); the fast routine runs MemoryAndFifo's
      `nvmf_ga100_runlist_intr` (CTXSW timeout records, preempt complete, BAD_TSG with its code, both PBDMAs with the GA100+ fatal mask,
      unknown bits disabled through +0x140, INTR_RETRIGGER) and leaves what it found in a per-runlist atomic mailbox; the deferred work
      hands each batch to `INvTuringRunlistEvents` (TSGs to recover per engine, fatal channels per PBDMA, the BAD_TSG code, masked bits,
      device gone); `doorbells_off()` is the +0x300 bit 31 teardown. `NvTuringRunlistInfo` now keeps the block's PBDMA_CONFIG. Tested in
      NvTuringRunlistIrqTest on a GA104 board model: every row of the 14.3 table, a batch of two interrupts, a shared vector, all-ones
      INTR_0, detach and re-attach, the doorbell teardown, every refusal with its undo. The receiver that calls
      `nv_turing_recover` is `NvTuringRecovery` (E5, wave 2 pass 6); attaching both in the driver instance comes with the non-GSP
      instance wiring)
- [x] J4 fast routine, deferred work and polling fallback in the driver instance (pass 6: `NvTuringIrq`, wired in `NvTuringInstance`)

### K. Power, clocks, reset (15)

- [x] K1 engine reset and FLR with the GFW wait after it (engine reset of 5.1 in `NvTuringBringUp`, pass 5; the PCI Express function
      level reset in `NvTuringPci` and its use with the second GFW wait in `NvTuringInstance` when WPR2 is left set, pass 6)
- [ ] K2 suspend/resume through GspRm; non-GSP suspend (no reclocking: 19) (pass 6: the instance's suspend/resume of what it holds,
      with the chip checked again on resume; wave 2 pass 2: GSP-RM's 15.2/15.3 through `NvTuringGsp::suspend`/`resume`, called by the
      instance, with a cold boot when the resume fails; tested in NvTuringGspTest on GA104 r570, TU104 r535, GH100; wave 2c pass 2:
      the non-GSP suspend: `NvTuringHost::suspend` waits up to 2 s for each kernel channel's last fence, then takes everything down
      (BARs unbound, fault buffer off, VRAM objects given back), and resume brings the host up again from PMC (NvTuringHostTest
      `suspend`, `instance`). Remaining: channels that survive the suspend (their instance blocks, USERD and runlists saved and put
      back, `NvTuringInstmem::save`/`restore` exist and are tested), which needs the persistent channel owners of M4. On the GSP path
      (wave 2c pass 3) the kernel channels and the host's VRAM objects are taken down before the suspend and built again after the
      resume, so the preserved-object list stays empty by design until channels must survive (the same M4 dependency))

### L. Quirks (16)

- [x] L1 the quirks of 16 applied where their parts live (compression without GSP-RM, PLC, Turing GSP falcon, GA100 no display, ...)
      (wave 2 pass 1: compression without GSP-RM, the GA102 PLC rule, Turing COMPTAGLINE, the BAR flush type 0x7, PERF/IFB engine
      IDs are applied in `NvTuringMemory` and `NvTuringFault`; wave 2 pass 3: the doorbell enable, the GPPut write ordering and the
      unused subcontext slots in `NvTuringChannel`, tested. Wave 2c pass 5: the audit below of every row of 16, and the GSP-RM path
      checked by NvTuringGspHostTest `gsp_path_quirks`. The Turing GSP falcon and GA100's missing display are not rows of 16: they are
      the chip facts of A7/A10 (the TU11x family split GspRm uses for its GSP falcon set-up, `display` and
      `nv_turing_display_fused_off`), used by B7 and the instance)

      | Quirk of 16 | Applied in | Checked by |
      |---|---|---|
      | Doorbell enable | MemoryAndFifo's FIFO inits through `NvTuringFifo::init` (0xb65000 on Turing, runlist +0x300 on Ampere and later); on the GSP-RM path RM owns PFIFO and nouveau's GSP path writes neither (Open gaps) | NvTuringChannelTest; NvTuringGspHostTest `gsp_path_quirks` (the host writes neither) |
      | GPPut write ordering | `NvTuringChannel::submit`, `NvTuringGspHost::submit` (GPPut, barrier, USERD read-back, doorbell) | NvTuringChannelTest (event order); NvTuringGspHostTest (every submission runs) |
      | VPR scrub | `NvTuringVpr` in the 7.2 order of `NvTuringHost` (non-GSP only; the booter on the GSP path) | NvTuringVprTest, NvTuringHostTest `bring_up`; `gsp_path_quirks` (0x1fa80c untouched) |
      | Compression without GSP | `nv_turing_mapping_kind` / `nv_turing_map` (the uncompressed kind) | NvTuringMemoryTest |
      | Turing PTE comptagline | `nv_turing_map` (1 + (address >> 16) per run on Turing, none from GA100) | NvTuringMemoryTest |
      | Helper invocation loads | `nv_turing_3d_init`: SET_PRIV_REG of SM dispatch control bit 3 (0x419ba4, Hopper 0x4243a4) | NvTuring3dInitTest (through the FECS model) |
      | Out-of-range output writes | `nv_turing_3d_init`: SET_PRIV_REG of the warp error report mask bit 14 (0x419ea8, Hopper 0x4246a8) | NvTuring3dInitTest |
      | Unused subcontext slots | `NvTuringChannel` instance block (0x2a0/0x2a4 + 0x10 i = 1); RM writes them on its path | NvTuringChannelTest |
      | Two STATE ops in one MME instruction | `nv_turing_mme_check` (TwoStates) | NvTuringMmeTest |
      | MME JAL bit 15 | the macro encoder sets it, `nv_turing_mme_check` refuses it clear (JalBit15) | NvTuringMmeTest |
      | Shared memory window (Hopper and later) | the compute set-up: 0x100000000 from Hopper, 0xfe000000 before | NvTuringComputeTest |
      | Shader local memory sizes | `nv_turing_local_memory` (0x200 per warp, 0x8000 per TPC, 0x20000 total) | NvTuringComputeTest |
      | Code alignment and prefetch cap | `nv_turing_bind_pipeline_stage` (128-byte header address), `nv_turing_program_prefetch` (127) | NvTuringShaderTest |
      | BAR1/BAR2 TLB flush | `nv_turing_bar_tlb_flush` (ALL_PDB with HUB_ONLY, 0x7); RM binds the BARs on its path | NvTuringMemoryTest; `gsp_path_quirks` |
      | Blackwell MME DREAD/DWRITE | the MME interpreter adds the immediate on Blackwell | NvTuringMmeTest |

### M. Upper interface and registration (17; checklist 14)

- [x] M1 driver instance (`IDriverInstance`) with probe: identification, platform facts, GSP-RM or non-GSP path (pass 6:
      `NvTuringInstance`; wave 2 pass 2: the GSP-RM path as step 8; wave 2c pass 2: the non-GSP host as step 9, with its status
      ("identified; host: running", or the step and reason it stopped at), `host()`, suspend and resume; NvTuringHostTest `instance`)
- [x] M2 registration: PCI vendor 0x10de, class 0x03 (display), Turing to Blackwell chipsets by BOOT_42 (pass 6: `NvTuringRegistration`)
- [ ] M3 display, graphics device, shader backend (ShaderIsa) and video codec interfaces (pass 6: the probe, `IGpuProbe`, is offered;
      wave 2c pass 4: the video codec, `video_codec()`, while GSP-RM and NVDEC0 run (I6); wave 2c pass 6: graphics kernel channels
      exist on the GSP path (E7). Remaining: display (H2) and the graphics device and shader backend over those channels)
- [ ] M4 the user API of 17 through MemoryAndFifo's uAPI
- [x] M5 device model of the Turing host side (BAR0 registers of 5, a GPFIFO consumer that executes push buffers into a method log)
      for whole-driver tests, with a multi-threaded test (pass 6: `tests/FakeNvTuringBoard.hpp` and `tests/FakeNvTuringPci.hpp` model
      the PCI function and the BAR0 registers the probe uses, with a multi-threaded interrupt test; wave 2c pass 2:
      `tests/FakeNvTuringHost.hpp`: VRAM behind PRAMIN, the VER2 walker over VRAM and system memory, BAR2 through the bound block, the
      TU104/GA104 FIFO of FakeNvTuringFifo.hpp, runlist submits, the fault buffer and vector tree, and a GPFIFO consumer on the
      doorbell that finds the channel in the submitted runlist, reads RAMFC and USERD, fetches the ring and push buffers through the
      channel's page tables, decodes the 10.5 headers into a method log, executes SEM_EXECUTE RELEASE and writes GPGet back;
      NvTuringHostTest `threads`: four threads creating, using and destroying channels while a fifth raises BAR2 faults and polls)

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Qmd, Descriptors, Formats companions | `generate_tables.py`, `NvTuringQmd.hpp`, `NvTuringDescriptors.hpp`, `NvTuringFormats.hpp` (generated), `NvTuringStruct.hpp` (field writer and reader) | NvTuringTablesTest | complete |
| 11.5, Descriptors | `NvTuringTexture.hpp/.cpp` | NvTuringTextureTest | complete except the colour-key and structured-buffer headers (gap) |
| 11.6, Qmd | `NvTuringCompute.hpp/.cpp` | NvTuringComputeTest | complete (indirect dispatch: `NvTuringMacros`) |
| Commands companion, Mmu companion (kinds) | `generate_tables.py`, `NvTuringMethods.hpp`, `NvTuringKinds.hpp` (generated) | NvTuringTablesTest | complete |
| Registers, HostRegisters, VideoMethods, VideoStructures companions | `generate_tables.py`, `NvTuringRegisters.hpp`, `NvTuringVideo.hpp` (generated) | NvTuringTablesTest | complete |
| 10.10, 10.11, 11.7, 11.8, 11.11, 11.12 | `NvTuringCommands.hpp/.cpp`, `NvTuringPushGroup.hpp` (all-or-nothing groups, also used by the compute builders) | NvTuringCommandsTest | complete except the refused class combinations (Open gaps); indirect draws: `NvTuringMacros` |
| 1.1-1.3, 3, 4.1, 4.3, 5.6, 10.5, 11.1, 12, 13.1 | `NvTuringChip.hpp/.cpp` | NvTuringChipTest | complete against the register model and the wave 1 chip tables |
| 9.4, 9.8 | `NvTuringImage.hpp/.cpp` | NvTuringImageTest | complete, except the FermiZS/BlackwellZ24 byte arrangement and 16-sample positions (document gaps) |
| 11.9 | `NvTuringMme.hpp/.cpp` | NvTuringMmeTest | encoder, checker and interpreter complete |
| 11.6 step 6, 11.7 indirect, 11.9, 11.10 | `NvTuringMacros.hpp/.cpp` (library and builders), `tests/FakeNvTuringEngine.hpp` (method front end with the interpreter, FECS and memory) | NvTuringMacrosTest | complete except indirect draws and dispatch on Blackwell (Open gaps) |
| 11.3, 11.4, Descriptors (SPH) | `NvTuringShader.hpp/.cpp` | NvTuringShaderTest | complete |
| 11.2 | `NvTuring3dInit.hpp/.cpp` | NvTuring3dInitTest | complete (ZBC tables: B8) |
| 4.3, 4.4, 5.1, 5.5, 7.1, 7.2 | `NvTuringBringUp.hpp/.cpp` (on MemoryAndFifo and GspRm) | NvTuringBringUpTest | B1-B4 complete; B5 without the scrubber and WPR; engine reset of K1 |
| 7.3, 8 | `NvTuringFirmware.hpp/.cpp` | NvTuringFirmwareTest | B9, B10 complete |
| 5.2, 14.1 | `NvTuringInterrupt.hpp/.cpp` | NvTuringInterruptTest | J1 complete |
| 14.1 delivery (J4) | `NvTuringIrq.hpp/.cpp` (vector slots, fast routine, deferred work, polling) | NvTuringIrqTest (threads), NvTuringIrqPumpTest (no thread) | complete against the board's vector tree model |
| 4.1, 15 (FLR), MSI | `NvTuringPci.hpp/.cpp` | NvTuringPciTest | complete against `tests/FakeNvTuringPci.hpp` |
| 4.3, 9.6 (instance memory) | `NvTuringInstmem.hpp/.cpp` (VRAM allocator, shadows through PRAMIN, page-table memory, save/restore; `NvTuringSysmemSpace`) | NvTuringHostTest `instmem`, `sysmem_space` | complete |
| 7.2 (non-GSP host), 9.6, 9.7, 10, 14.2, 14.3, 15 (non-GSP suspend) | `NvTuringHost.hpp/.cpp` (bring-up order, BAR2/BAR1, fault buffer, FIFO, runlists, interrupts, recovery, kernel copy channels), `tests/FakeNvTuringHost.hpp` (GPU model with PRAMIN, VER2 MMU, BAR2, GPFIFO consumer) | NvTuringHostTest (TU104 and GA104; threads) | complete for copy channels; graphics needs B8 |
| Checklist 1-3, 5; 1.2, 7.1, 7.4, 15 | `NvTuringInstance.hpp/.cpp` (driver instance, probe, step 8 GSP-RM, step 9 non-GSP host) | NvTuringInstanceTest (threads, through the registry) | complete as a probe against `tests/FakeNvTuringBoard.hpp`; the GSP-RM boot runs when the services carry a firmware source (the board model has no GSP side: its refusals are tested there, the boot itself in NvTuringGspTest) |
| Registration | `NvTuringRegistration.hpp/.cpp` | NvTuringInstanceTest | complete |
| 7.3 GR register bring-up, ZBC | `NvTuringGr.hpp/.cpp` | NvTuringGrTest | B8 without the FECS/GPCCS ACR boot and golden context generation |
| 9.1-9.6, 16 (compression, PLC, BAR flush) | `NvTuringMemory.hpp/.cpp` (on MemoryAndFifo) | NvTuringMemoryTest | B6, C1-C3, C5 complete |
| 9.7 | `NvTuringFault.hpp/.cpp` (on MemoryAndFifo's fault buffer) | NvTuringFaultTest | C4 complete; Blackwell IDs unknown (gap) |
| 7.2 step 2, 16 (VPR) | `NvTuringVpr.hpp/.cpp` (on Falcon's VPR scrub) | NvTuringVprTest (with `tests/FakeNvFalcon.hpp`) | scrubber complete; WPR with B7 |
| 6, 7.4, GspRm R2/R3 | `NvTuringGsp.hpp/.cpp` (on GspRm's NvGspDevice and VideoBios' shadow, ROM and BIT parsers) | NvTuringGspTest (with GspRm's `tests/FakeNvGspFirmware.hpp` and VideoBios' `tests/FakeNvVbiosImage.hpp`) | B7 complete; channels in `channels()` with E6 |
| 9.7 (fault to channel), 10.9, 14.2 and 14.3 (receivers) | `NvTuringRecovery.hpp/.cpp` (channel table, fault sink, runlist and FIFO receivers, the interrupt-context channel lookup, recovery dispatch) | NvTuringRecoveryTest (threads; also built with TSan) | E5 complete; used by `NvTuringHost` |
| 13.2, 13.3, VideoMethods, VideoStructures | `NvTuringVideoDecode.hpp/.cpp` | NvTuringVideoDecodeTest | I2, I3 complete; used by the H.264 session (I6) |
| 10.1-10.10, 16 (doorbell enable, GPPut order, subcontexts) | `NvTuringChannel.hpp/.cpp` (on MemoryAndFifo), `tests/FakeNvTuringFifo.hpp` (TU104 and GA104 FIFO registers and channel memory) | NvTuringChannelTest | E1-E4 complete, E5 with `NvTuringRecovery`; used by `NvTuringHost` |
| 7.4 step 3, 10 under GSP-RM; GspRm.md 9.1, 9.4, 10.6, 10.7 | `NvTuringGspHost.hpp/.cpp` (on GspRm's FIFO and VM calls, MemoryAndFifo's ring and tables, `NvTuringInstmem`), `tests/FakeNvTuringHost.hpp` (`rm_channel`: channels RM scheduled) | NvTuringGspHostTest (threads), NvTuringGspTest | E6 and E7 complete (copy, video and graphics kernel channels; `GpuMemory` for GspRm's GR context) |
| 12 | DisplayEvo and GspRm; wiring not started | | H2 |
| 13.3 decode on the engine, video upper interface | `NvTuringVideoEngine.hpp/.cpp` (engine interface, NVDEC0 through `NvTuringGspHost`), `NvTuringNvdecH264.hpp/.cpp` (the H.264 session), `NvTuringVideoCodec.hpp/.cpp` (`IVideoCodecDevice`), `tests/FakeNvTuringNvdec.hpp` (NVDEC model on the CPU decoder's `decode_external`) | NvTuringNvdecTest | I6 complete; never run on an engine |
| 13.4, 13.5, VideoMethods, VideoStructures (NVENC, NVJPG) | `NvTuringVideoEncode.hpp/.cpp` | NvTuringVideoEncodeTest | I4 complete for what 13.4 publishes; the sequence is the gap of 19; I5 (gap) |
| 14.1 PMC tree, 14.2 | `NvTuringIrq` (PMC slots), `NvTuringFifoIrq.hpp/.cpp` (on MemoryAndFifo's GF100-TU10x handler), `tests/FakeNvTuringPfifo.hpp` (TU104 PMC, PFIFO and PBDMA interrupt registers; assumptions at its top) | NvTuringFifoIrqTest (no thread), NvTuringIrqTest, NvTuringRecoveryTest (end to end, threads) | J2 complete against the PFIFO model; attached by `NvTuringHost` |
| 16 | applied where their parts live (L1 table) | see the L1 table; NvTuringGspHostTest `gsp_path_quirks` | complete |
| channels across a non-GSP suspend | not started | | K2 |
| 17, upper interfaces beyond the probe | not started | | M3, M4 |
| Test helpers | `tests/FakeNvTuringCheck.hpp` (CHECK, report), `tests/RegisterModel.hpp` | all | complete |
| Device models (pass 6) | `tests/FakeNvTuringPci.hpp` (the PCI function: BAR sizing, capabilities, MSI, FLR, Resizable BAR; assumptions at its top), `tests/FakeNvTuringBoard.hpp` (BAR0 boot, VRAM, fuse, device information and vector tree registers, the services a `DriverHost` lends) | NvTuringPciTest, NvTuringIrqTest, NvTuringInstanceTest | complete for the probe; written from the document and the PCI specifications by the same agent as the driver (not independently) |

Structural decisions:

- MemoryAndFifo and GspRm own everything shared across NVIDIA generations or with the RM protocol; this unit adds the Turing-and-later
  facts and calls them. The chip test checks that the three tables agree on each chip (channel class, generation, display presence,
  boot path), so a later edit of one table cannot silently diverge.
- The layout, kind and macro code are pure functions of their arguments (no hardware access) so that both the kernel driver and the
  user-mode Vulkan/OpenGL stack can use them.

## Never run on hardware

No Turing-or-later NVIDIA card is available to this unit's checks, and QEMU has no NVIDIA device model, so everything above is checked
only against register models and formulas built from the same document. The kernel of each architecture will reach the unit through
PCI enumeration through the registration (M2) once the integrator lists the unit in `Units.list`: on x86-64 `GpuPool` offers every
NVIDIA display-class function its own table leaves without a driver to `DriverHost::bind_pci`, and the instance's probe becomes the
node's probe. The AArch64 and RISC-V kernels have no PCI host hook for units (DriverArchitecture.md 3.14), so there the sources are
compiled but not reached.

## Open gaps

| Gap | Cause |
|---|---|
| Recovery decisions (wave 2 pass 6) | Not in 9.7/10.9: a fault matches a channel only when both the instance block address and its aperture agree (this unit's channels have VRAM instance blocks); the low 12 bits of the entry's address word are ignored. A fault of a channel that is killed already, or of an instance block no channel of the table has, recovers nothing (counted as unmatched). More than 64 channels of one runlist to recover are handed to `nv_turing_recover` in batches of 64 (its limit). A recovery that fails (a runlist update that never finishes, an engine without a reset) still kills its channels, as `nv_turing_recover` does, and the first failure is returned. The slot generation is 7 bits: a fault that waits for the work across 128 reuses of the same slot by channels at the same address could recover the wrong channel (not reachable while the work runs at least once per 128 channel creations). |
| FIFO interrupt decisions (wave 2c pass 1) | 5.4 says to write 0x80600008 to METHOD0; MemoryAndFifo writes 0x80400008 (VALID, FIRST and the NOP method without the unnamed bit 21, its document 5.8 and open gap 5), and this unit keeps MemoryAndFifo's value. MemoryAndFifo does not write INTR_PBDMA_ID (0x0025a0) back; this unit writes the bits it read back after the pass (5.3), which is harmless if the register only reflects the PBDMAs. A reason that arrives without its record recovers nothing on Turing: the record is always written before its reason, so its record was handled by an earlier batch (the Ampere receiver still recovers the whole runlist there). An unhandled software method (PBDMA DEVICE, bit 23) is reported as a PBDMA error and NOPed: no class this unit binds has software methods. CTXNOTVALID on Turing: MemoryAndFifo also sets TARGET's context valid bits (it does so from Volta on), and the channel is killed as nouveau does; NVIDIA's "lazy" context creation (14.2 step 5) is not done. The TSG preempt is started only when the channel is in the recovery table (the lookup); otherwise the recovery's runlist preempt follows in the work. The model's latching of INTR_PBDMA_ID and INTR_0 bit 29 is an assumption (FakeNvTuringPfifo.hpp). Never run on hardware. |
| Checklist items marked `[ ]` | Not done yet (after wave 2c pass 6): B8 (FECS/GPCCS ACR boot, golden context without GSP-RM), H2, K2 (channels surviving a suspend), M3 (display, graphics device, shader backend; the video codec is offered), M4. |
| Graphics through GSP-RM (wave 2c pass 6, E7) | Not in the documents, decided here: the golden-context channel runs at every start of the host, also after a GSP-RM resume, because the host gives its VRAM back at every stop (K2's design; GspRm.md 11.1 says the "initialise" buffers keep their contents across suspend, and RM's golden image may refer to the global buffers of the first start): whether RM takes a second golden run after a resume, or needs the first start's global buffers kept at their addresses, is not stated. Keeping them needs the preserved-object list of 15.2 with fixed VRAM addresses (with K2/M4); settle on hardware. GspRm's VRAM is zeroed through PRAMIN word by word (its interface asks for zeroed blocks; nouveau zeroes only the "initialise" buffers), which costs about one 32-bit BAR0 write per 4 bytes at start (a few MiB). A 2 MiB-page GR buffer takes its size rounded up to 2 MiB of VRAM and VA. The directories over RM's window are made by a 4 KiB table walk of the page just below it (one PD0 and one page table RM never sees), since MemoryAndFifo cannot make directories without a leaf (R7). The scrubber channel's chid is the first one above the 16 kernel channels. The compute object handle range 0xe0100000 is this unit's choice. A golden context RM refuses leaves the host running without graphics (`graphics_status()`), not failed. Hopper and Blackwell: refused with the whole GSP host (see below). Never run on hardware: checked against GspRm's RPC rig with this unit's RM model and GPU model. |
| NVENC and NVJPG (wave 2c pass 5, I4) | 19: no open driver drives either engine, so the order of methods of an encode or a JPEG job and the sizes of their buffers are not published; `NvTuringVideoEncode` offers the methods and structures, not a sequence, and `IVideoCodecDevice` encoding stays refused. The class headers name only CODEC_TYPE H264 = 3 for SET_CONTROL_PARAMS, so H.265 and AV1 control words are refused. The unit of the buffer-address methods is not stated for NVENC and NVJPG (13.2 states it for NVDEC only); they are written as NVDEC's (address >> 8, 256-byte aligned), the convention of the structures' own surface offsets ("in units of 256", `nvenc_*_surface_cfg_s`) and the starting point 19 names; to be confirmed on hardware. The per-core arrays have no element count in the headers: 0xc9b7 takes cores 0-3 (the NVENC instance limit of 13.1), 0xc9d1 cores 0-4 (a sixth would overlap SET_GP_TIMER at 0x07b0). Which structure SET_OUT_ENC_STATUS receives is not stated; `nvenc_pic_stat_s` is the first member of `nvenc_stat_data_s` and is what the reader decodes. The setup structures' other members are tabulated (generated in `NvTuringVideo.hpp`) but how a driver fills them is not described, so no field writer beyond magic and timeout is offered. |
| Doorbell enable on the GSP-RM path (wave 2c pass 5, L1) | 16 gives the quirk without saying who sets it under GSP-RM. GspRm.md 1 gives PFIFO to RM, and nouveau's GSP-RM path (resolved from the reference tree: its r535 FIFO functions replace the TU102/GA100 init that writes 0xb65000 and runlist +0x300) never writes it, so the host does not either; NvTuringGspHostTest checks that it does not. Never run on hardware. |
| NVDEC H.264 decisions (wave 2c pass 4) | Not in 13.3, settled from the H.264 specification and checked only against the engine model: the scaling lists are written in raster order (the effective lists of 7.4.2.1.1/7.4.2.2 after the zig-zag), flat 16 when neither SPS nor PPS has a matrix; CurrFieldOrderCnt of a field picture holds the field's own POC in its slot and the other slot 0 for the first field, the first field's POC for the second; the second field names its own frame (the first field, by its marking) in the DPB; a non-existing frame of a frame_num gap gets a slot whose surfaces hold a copy of the previous reference's samples (mid-grey without one) and is marked not_existing; the bitstream buffer holds each slice NAL behind a 3-byte start code, the slice table the start offsets plus the end; the NV12 surfaces use luma 1 byte and chroma 2 bytes per element with one GOB height for both. The NVK tree was consulted for the order of the weight scales only, not copied. |
| NVDEC limits (wave 2c pass 4) | 13.1 gives no maximum picture size for H.264 on NVDEC: the session refuses more than 4096 x 4096 (H.264 level 5.2's frame size) and chroma formats other than 4:2:0 and monochrome, 4:4:4 and 10-bit H.264 (high 10 / high 4:4:4 profiles) are refused because 13.3 gives no fields for them. The GOB arrangement of the video surfaces on Blackwell (TuringColor2D vs. the Blackwell GOB of 9.8) is not stated for NVDEC; the session uses `nv_turing_image_layout`'s choice for the chip. HEVC, VP9, AV1, MPEG-2, VC-1 and VP8 decoding have buffer sizes (I3) but no decode sequence in 13.3, so `info()` offers H.264 only; encoding (NVENC) has no sequence (13.4, 19) and `create_encoder` returns null. Never run on an engine: no GPU with GSP-RM firmware was available. |
| GSP-RM channels on Hopper and Blackwell (wave 2c pass 3) | 9.5 gives the host TLB invalidation registers for Turing to Ada only and MemoryAndFifo refuses VER3 chips, so a host-owned kernel space could not be made visible after a change: `NvTuringGspHost::start` refuses GH100, GB10x and GB20x before any RM call. Settle with the document (the Hopper/Blackwell invalidate interface, or an RM control that invalidates for an externally owned VA space) and a MemoryAndFifo change. |
| GSP-RM channel decisions (wave 2c pass 3) | Not in the documents: the kernel VA-space object uses handle 0x90f10001 (17.2's 0x90f10000 + 1, so the golden channel's own VA space never meets it) and engine objects 0xe0000000 | chid; the instance block given to RM is 4 KiB (the golden channel of GspRm.md 11.1 also gives 0x1000); USERD stays in VRAM as GspRm.md 10.6's table says and the CPU reaches it through PRAMIN (no BAR2 on this path yet), which costs a window move per GPPut; only the two largest usable FB regions become heaps (NvTuringInstmem takes two); the VRAM given to RM for RAMFC is zeroed by the host (RM fills it). |
| Host decisions (wave 2c pass 2) | The CPU has no direct view of VRAM (BAR1 is not mapped by the CPU side here, BAR2 only as a register window), so every VRAM object the CPU fills (instance blocks, BAR and channel page tables, runlists) has a system-memory shadow that is written to VRAM through PRAMIN word by word (32-bit accesses, the window moved per MiB and put back to 0), each batch ending with a read-back of its last word (all-ones with BOOT_0 all-ones is a dead GPU); page tables also keep a mirror, so only changed words are written. Objects the GPU writes or the CPU reads (GPFIFO ring, push buffer, fence slot, fault buffer) are in system memory, mapped SystemCoherent (fault buffer through BAR2, the others in the kernel's channel address space of 2^40 bytes). USERD and the copy engine's method buffer are VRAM blocks mapped through BAR2; the CPU reaches USERD through the BAR2 window. The copy engine's method buffer size is not in the document: 64 KiB, inferred from GspRm.md's golden channel layout (method buffer at +0x2000 of 0x12000). Kernel channel IDs and TSG IDs are the host's slot numbers (16 slots); the push buffer (64 KiB per channel) is reused from the start once the last fence has been seen. The flush page (0x100c10) stays allocated for the life of the host object and the instance frees it only after bus mastering is put back off. The host is not started on the boot display (class 0x0300 with I/O decoding left on, the bIsPrimary test of the GSP path) nor when WPR2 is set, and without a mapped BAR2 the instance stays a probe. Without B8 (FECS/GPCCS through ACR) only copy runlists are offered: `create_copy_channel` refuses the copy engines on the graphics runlist (GRCOPY) and graphics channels are not created. VPR locked without a scrubber image (no image is loaded by the instance) is reported in the status and left locked. A fault on BAR1 or BAR2 binds the BAR again from its unchanged instance block in the deferred work; IFB faults are counted. Never run on hardware: the BAR2 walk, PRAMIN and the GPFIFO consumer are this agent's model of the document (tests/FakeNvTuringHost.hpp, assumptions at its top). |
| GSP-RM decisions (wave 2 pass 2) | GspSystemInfo: the PCI domain is 0, because the bus interface's `PciAddress` carries no segment (every function it reaches is on segment 0); maxUserVa is 2^47, the kernel's lower-half user top; bIsPrimary is set for a VGA-compatible controller (class 0x0300) the firmware left decoding I/O space, which is where the legacy VGA ranges go (7.6 names "the boot VGA device" without a test). The ACPI results (`_DOD`, JT and NVOP `_DSM`, MXDM/MXDS) are left at NV_ERR_NOT_SUPPORTED: the driver services have no ACPI method interface, so RM is told the methods are absent rather than given invented answers. The VBIOS for FWSEC is taken from the PRAMIN copy or the PROM window of BAR0 (the PCI ROM BAR and ACPI `_ROM` sources need platform interfaces the services do not offer). The instance boots GSP-RM only when the services carry a firmware source; a failed boot leaves the probe running with the reason in its status, and a Failed device is reset (FLR) before its memory is given back. On the GSP path the unit has no VRAM objects of its own yet, so its preserved list for 15.2 is empty. |
| GR decisions (wave 2 pass 1) | The SM list is TPC-major, as 7.3 writes it (nouveau's gv100 code orders SMs differently; settle on hardware). The ZCULL tile count is the chip's fixed maxima (max GPCs x max TPCs per GPC, 7.3) with the 4-bit bank numbers masked so they wrap (nouveau's tu102 uses the present GPC x TPC counts; consulted read-only). The per-TPC 0x644/0x64c values of Pascal are kept on Turing (7.3 names no change). The second Turing FECS reset write of 0x409614 sets bits 10:8 by read-modify-write. The GA102 rule for PLC is applied to GA10x and AD10x. DEBUG_CYA bit 30 is written 0 (nouveau's default, 9.6). The golden context itself (FECS method 0x9 and the context save) needs FECS running, which needs the ACR boot. |
| Memory decisions (wave 2 pass 1) | BAR binding is allowed on booter chips (Turing to Ada) and refused on GSP-only chips (RM binds the BARs there). On GA100 and later a compressed mapping is made one page per MemoryAndFifo request so that its encoder writes COMPTAGLINE 0 (R3). Fault IDs between GRAPHICS and BAR1 (per-subcontext graphics IDs) are not in the companion and decode as Unknown, recovering the channel by instance block like every other fault. Blackwell has no published engine ID table: every ID is Unknown there (GSP-RM owns faults on those chips anyway). |
| VPR decisions (wave 2 pass 1) | A locked VPR without a scrubber image (TU117) is reported (`image_missing`) and left locked, as nouveau does; the falcon is set up from NVDEC0's device information entry (PTOP base and reset bit on Turing; the fixed GA102 base after). The scrubber loads from a copy of the image (256-byte rounded, below 4 GiB for the GA102 DMA load) freed after the run. |
| Instance decisions (pass 6) | The unit matches every NVIDIA function of class 0x03 at priority 0 and identifies by BOOT_42 (1.2); an older chip is refused with decoding put back, so a unit of an older family (matching its own ID ranges at a higher priority, as NV50Tesla does) or the next candidate gets it. BAR2 is required (4.1 names it on every chip). Engines: on MemoryAndFifo's `gsp_only` chips (Hopper, Blackwell) the device information table is not read (MemoryAndFifo leaves it to GSP-RM, checklist step 5), so the list is empty (GSP-RM's own engine list is read with the channels, E6). The temperature is reported unknown (-1): 15 gives thermal control to GSP-RM and names no host-readable sensor. The status text of a started instance is "identified". |
| PCI facts from the bus specifications | Not in the document, from the PCI and PCI Express specifications: the BAR sizing rule (decoding off while all-ones is written), the capability IDs (MSI 0x05, PCI Express 0x10, Resizable BAR 0x0015), Device Capabilities bit 28 and Device Control bit 15 for the FLR, Device Status bit 5, the 100 ms after an FLR. Decisions: outstanding transactions get 100 ms, then the reset runs anyway; the function must read the NVIDIA vendor ID again within 1 s (every 10 ms), else ResetTimeout; the type 0 header is saved before and written back after (BARs first, the command register last). The FLR runs only when WPR2 is left set on a booter chip (Turing to Ada, GspRm.md 7.2 step 1): never on a GPU the firmware is showing a screen on otherwise. |
| Resizable BAR not changed | 4.1: "nothing in the drivers fixes" the sizes. The unit reads both entries, checks them against the BAR sizes (a disagreement refuses the device as BadResizableBar) and reports the sizes offered; resizing would need the bridge windows reassigned, which the PCI layer of this OS does not do. Sizes above 128 TiB (the PCIe 6 extension bits) are not read. |
| DMA mask | 4.1 gives 47 bits (Turing to Ada) and 52 bits (Hopper and later); the instance reports it (`dma_bits()`), but `DriverServices` has no way to ask for a DMA limit: `allocate_device` gives memory anywhere a device may reach. No machine this OS runs on has RAM above 2^47, so nothing is lost today. |
| Message line kept across starts | `IInterruptLines` has no call that gives a message line back. The instance allocates one line at its first start and reuses it on every later start (resume, start after stop), so the vectors are not used up; the line stays allocated after `stop()` until the instance is destroyed, and then it is lost to the platform (a shared-layer limit, contract 12). |
| MSI on non-x86 and in host tests | The message address is the x86 one (0xfee00000 | APIC ID << 12); elsewhere, and in host tests (where `core_hardware_id()` has no ID), MSI is not programmed and the tree is polled: `NvTuringIrqTest` covers the message path with a test message target. |
| Bring-up decisions (pass 5) | 5.1's reset sequence (clear, read twice, set, read twice) is applied to the Turing PMC_ENABLE register (0x200) as to 0x600 on GA100+. A dead GPU is detected by BOOT_0 reading all-ones after the writes. The engine list reports `Mismatch` when an instance number is at or above the engine limits of 13.1 (the per-chip population masks of other drivers are not the document's). |
| MemoryAndFifo PRAMIN and MMU_CTRL | Observed, not changed (another unit): MemoryAndFifo's PRAMIN aligns the window to 1 MiB and caps BASE at 22 bits on Hopper and Blackwell, where 4.3 gives Blackwell 23 bits; `nv_turing_pramin_window` follows 4.3 and the test cross-checks only what both agree on. `nvmf_mmu_setup` writes the big-page bits of MMU_CTRL, which 9.6 says nouveau no longer writes on Volta and later. Integration request below if either is wrong on hardware. |
| Firmware decisions (pass 5) | GA10x without GSP-RM requires NET_img.bin regions 0 to 5, 7, 28, 34 and 48 to 51 (all of 7.3); a missing one refuses the image. Register lists must name 4-byte aligned registers inside BAR0's 16 MiB; method lists need a class (bits 15:0 non-zero) and a method index below 0x1000 (the 12-bit field of the method port); bundle addresses are not checked (not BAR0 offsets). Hopper and Blackwell refuse R535 (section 8 names 570.144 only). The scrubber is optional and absent on TU117. |
| Interrupt decisions (pass 5) | A vector that no handler knows is disabled in its leaf and then cleared, so it cannot keep the line asserted; a PMC bit nobody knows is disabled the same way (PMC bits are not write-to-clear). A dead GPU (top register all-ones) leaves the tree disarmed. Discovered vectors above 255 or read as all-ones are invalid. On GSP-RM chips the discovered-vector registers are not read: they belong to the firmware. |
| Inline to memory on the 3D, compute and Blackwell I2M classes | 11.8 says the I2M methods are part of the 3D and compute classes, but the Commands companion lists no I2M method for the 3D classes, no LOAD_INLINE_DATA for the compute classes and no method at all for BLACKWELL_INLINE_TO_MEMORY_A (0xcd40). The unit only writes what the companion defines, so I2M runs on 0xa140 (which every chip of 11.1 up to Hopper has); on Blackwell it is refused until the methods are published (document 19). |
| CPU-write barrier and fence acquire on Blackwell | The Blackwell host classes (0xc96f, 0xca6f) list neither SET_REFERENCE nor WFI, and 0xca6f no MEM_OP; MemoryAndFifo keeps only ACQUIRE and RELEASE in their SEM_EXECUTE. `nv_turing_cpu_writes_barrier` and `nv_turing_fence_acquire` (ACQUIRE_SWITCH_TSG) refuse those classes; the macro-memory barrier refuses a host class without SET_REFERENCE. |
| Render-target and copy decisions | Not in 11.7/11.8, taken from NVK (`nvk_cmd_draw.c`, consulted read-only): SET_COLOR_TARGET_ARRAY_PITCH and SET_ZT_ARRAY_PITCH are the array stride in bytes divided by 4; a pitch colour target's WIDTH is the row pitch in bytes, 128-byte aligned with the address, 2D and single-layer; a depth target's width is the row pitch divided by the element size; SET_ZT_SIZE_C THIRD_DIMENSION is the first layer plus the layer count; the null colour target is width 64, height 0, FORMAT DISABLED. Vertex stream instancing uses SET_VERTEX_STREAM_INSTANCE_A(i) for every stream (B at 0x18c0 overlaps A from stream 16), as NVK does. Copy surfaces' block-linear width must be one GOB and the copy engine takes no FermiZS GOBs (11.8 names none). The aspect remaps give the component size and selections of 11.8; the component counts are the caller's. |
| Report and fence decisions | Report addresses: 4-byte aligned for one word, 16-byte for four (the record size of 11.12). Draws with no vertices or instances append nothing. Copy-engine semaphores are 16-byte aligned four-word releases. The fence release adds a system membar and a non-stall interrupt only where the host class has the methods. |
| Colour-key and structured-buffer texture headers | The layouts are generated (A4), but no source describes what COMPARE/COLOR_KEY_OP and COLOR_KEY_VALUE do (document 19) and no driver writes TEXHEAD_V2_1DSB; the unit offers no builder for them rather than one whose effect is unknown. |
| QMD decisions | 11.6 and the Qmd companion are silent on: the program address alignment (16 bytes here, the unit of 5.0's `_SHIFTED4`, applied to every version); the constant buffer size (a multiple of 16 bytes, the unit of `SIZE_SHIFTED4`) and address (64 bytes, the unit of 4.0's `_SHIFTED6`, applied to every version); release alignment (4 bytes for one-word, 16 for four-word releases); 2.2 has one RELEASE_MEMBAR_TYPE, so a system membar on either release sets it; local memory per thread is rounded to 16 bytes (5.0's `_SHIFTED4`); the 2.2 dependent QMD only launches (no decrement action, no dependence counter); QMD_GROUP_ID 0x1f only on 5.0 as 11.6 says. |
| Texture header decisions | No companion gives the fixed-point format of MIN_LOD_CLAMP, MIP_LOD_BIAS and the sampler LOD clamps, so the builders take field values; a cube array stores the number of cubes in DEPTH_MINUS_ONE; 2 and 8 samples choose MODE_2X1/4X2 or their `_D3D` variants by the sample layout of D6; anisotropy is rounded down to the field's steps and selects MIN_ANISO above 1; the version-1 pitch layout uses PITCH_BIT21, so pitches up to 4 MiB are accepted although the companion's prose says 2 MiB; LOD quality is always HIGH; BORDER_SIZE is BORDER_SAMPLER_COLOR (version 1) and BORDER_SOURCE BORDER_COLOR (version 2). |
| Format table one-constant | The Formats legend gives `1` as IN_ONE_FLOAT for SNORM, UNORM and FLOAT first types and IN_ONE_INT otherwise; the generator applies it per row from the first type letter. |
| I5 OFA | NVIDIA publishes only the class numbers (document 19). The unit will report the engine as present but offer no interface for it. |
| BOOT_1 endian value | 1.2 says to read BOOT_1 first but does not give the value that means "big-endian access" on these chips; the unit reads it (dead-device check only) and does not switch byte order. Settle on a big-endian host. |
| GA100 OFA class 0xc6fa | Not stated in 13.1; taken from the class-number pattern of the other families (0xc7fa GA10x, 0xc9fa AD10x). |
| GA10x engine limits | 13.1 gives one header row for "GA100/GA10x"; the unit uses that row for both. |
| Tiling choice step 1 for 3D height | NVK's thresholds are applied to height for every dimension; step 5 "taller than deep" is compared in GOB units (`y_log2 > z_log2`), depth shrinking on a tie. Decided from 9.8's wording. |
| Blackwell GOB type for Z16, Z32F, ZF32X24S8, S8 | 9.8 names Blackwell GOB types only for colour (by element size) and 24-bit depth; the other depth/stencil formats take the colour rule by element size. |
| FermiZS and BlackwellZ24 byte arrangement, 16-sample positions | No public source (document 19). `nv_turing_gob_offset`, tile/untile and `nv_turing_sample_position(16, ...)` refuse them; the GPU's own copy engine must be used for those images. |
| Linear image alignment | 9.8 gives no alignment for linear images; the unit uses 4 KiB (the small page). |
| Sparse mip tail | The first level whose clamped tiling differs from the sparse block is reported as the start of the mip tail (9.8 step 1). |
| Modifier block height | The decoder accepts any 4-bit `y_log2`; the scanout check accepts 0 to 5 only (GOB heights 1 to 32). |
| MME decisions | 11.9 is silent on: what an ALU whose predicate letter is false produces for an output slot that names it (0 here); whether LOOP bodies nest (up to 4 here, deeper is `LoopTooDeep`); branch delay slots (none here); output immediates (zero-extended 16 bits). ALU1 sees ALU0's result ("in that order"). The set operations produce all ones for true, as 11.9 says for SLT. |
| MME parameter FIFO depth | Not stated; the interpreter holds 1024 words (enough for any CALL_MME_DATA run the driver issues) and refuses more. |
| Offsets taken from the class header | Three methods the document names have no offset of their own in the Commands companion, so the offset was taken from NVIDIA's clc597.h (read-only): MME_DMA_READ_FIFOED 0x0560 (the companion folds it into the MME_DMA_READ row), SET_ZCULL_BOUNDS 0x196c (folded into the SET_ZCULL row, whose generated field list therefore carries both methods' fields). LOAD_MME_INSTRUCTION_RAM 0x0118 and CALL_MME_DATA(j) 0x3804 + 8j come from 11.9's text. The companion should list them (document fix). |
| Macro library decisions | 11.9 is silent on: the order in which FIFOed memory data reaches a macro (after the call's inline parameters, requests in issue order); the instruction RAM size (the library is 3-word instructions within 768 words); the FIFO size after SET_MME_DATA_FIFO_CONFIG SIZE_4KB (1024 words; a call asks for at most 1016). Indirect records with a zero vertex or instance count are skipped (no begin/end pair). The draw macros do not provide the draw index (gl_DrawID): that needs a convention with the shader backend (ShaderIsa, M3). Indirect dispatch writes the three QMD grid words through one-word semaphore releases after a 3D WAIT_FOR_IDLE and before INVALIDATE_SKED_CACHES on the compute subchannel; the grid height and depth are masked to the QMD's 16-bit fields. |
| Indirect draws and dispatch on Blackwell | BLACKWELL_A/B have no SET_MME_DATA_FIFO_CONFIG and their DMA FIFO size is not published, so the builders that read memory through the FIFO refuse cd97 and ce97 (the SET_PRIV_REG macro and the upload work on them). Settle when the size is published or measured on hardware. |
| Shader and constant buffer decisions | 11.3/11.4 are silent on: a constant buffer's size (a multiple of 16 bytes, at most 64 KiB) and alignment (64 bytes, the unit of the Hopper bindless handle and the QMD's `_SHIFTED6`); binding slots 0 to 15 (the slots 11.2 step 9 unbinds); constant data is sent as LOAD_CONSTANT_BUFFER_OFFSET followed by non-incrementing LOAD_CONSTANT_BUFFER(0) words, the offset advancing 4 bytes per word; the pixel header accepts as one-bit system inputs only those without an interpolation mode field. SPH fields whose meaning no source gives (SASS_VERSION, the _EXT input maps, the VMAP) are passed through as the shader compiler sets them. |
| 3D init decisions | The MME shadow scratch slots of 11.2 steps 4 and 11 are NVK's own choice; this driver uses 3 (conservative raster shadow, ~0), 4 (tessellation shadow, 0) and 5/6 (constant buffer 0 address), with 0 to 2 owned by the SET_PRIV_REG macro. SET_VERTEX_STREAM_A_FORMAT(b) is written as 0 (disabled, stride 0). Constant buffer 0 is zero filled in 1 KiB loads. 11.10 gives the conservative rasterisation control's address and mask (bits 24:23) but not what the field's values select, so `nv_turing_set_conservative_raster_priv` takes the 2-bit field from its caller (the 3D device of M3) and the shadow in scratch slot 3 is the caller's to keep. |
| loongarch64 compiler notes | The cross toolchain prints "triple-implied ABI conflicts with provided target-abi 'lp64s'" twice per source; this is the toolchain's note, not from this unit's code. |
| Video decisions (wave 2 pass 4) | Not in 13.2/13.3: which subset of the NVDEC, NVENC and NVJPG application IDs an earlier class's firmware accepts (the companion lists the newest header's values; the builder accepts those and the firmware reports one it does not run); the alignment of a four-word video semaphore (16 bytes here, as the 11.12 report records; one word: 4 bytes); the predicate's alignment (4 bytes, a 32-bit value). The 64-bit payload form (PAYLOAD_SIZE with SET_SEMAPHORE_PAYLOAD_LOWER/UPPER), the conditional traps and the monitored fences are named by the headers but not described, so they are refused rather than guessed. NVENC classes 0xc4b7 and 0xcfb7 and NVJPG classes 0xb8d1, 0xcdd1, 0xcfd1 are not in the companion and are refused by the video builders (no source places their methods). In `nvdec_h264_pic_s`, luma/chroma top and frame offsets, `frame_surfaces` and `output_memory_layout` are not set by 13.3 (zero, or the caller's value for the last two); MVC fields (`num_inter_view_refs_lX`, `inter_view_refidx_lX`), the encryption and display parameters stay zero. Picture sizes are bounded by H.264 level 6.2 (1055 macroblocks a side), the other codecs' sizes by 65536 pixels. |
| Channel decisions (wave 2 pass 3) | Not in 10: each channel's runlist entries are laid out TSG by TSG in the order their first channel was added; the fence's host methods go on subchannel 0; the fence slot is written 0 when the channel is created; a teardown runs every step even when one timed out and reports the first failure; a channel killed by recovery is only unbound by its teardown. The engines of a runlist are kept up to `kNvTuringMaxRunlistEngines` (8); a device information table with more refuses the FIFO set-up. The GR and CE non-stall vectors for GA10x's INTR_NOTIFY are the caller's (`NvTuringInterrupt` reads GR's at 0x400160, MemoryAndFifo CE's at 0x104424). Engine re-initialisation after a recovery reset (GR's 7.3) is the caller's. |
| Not measured | No performance measurement: nothing runs on hardware. |

## Integration requests

### R1: a way to give a message line back
- File: src/Hardware/Driver/InterruptLines.hpp (IInterruptLines), src/Hardware/Driver/KernelInterruptLines.hpp/.cpp, tests/FakeInterruptLines.hpp
- Change: add `virtual void release_message_line(uint32_t number) = 0;` to `IInterruptLines` (the line must be detached; the vector
  goes back to the pool that `allocate_message_line()` hands out), implemented in `KernelInterruptLines` and in `FakeInterruptLines`
  (`++message_lines_left`).
- Why: an instance that is destroyed (the device unbound, a refused resume dropped by the host) cannot return its line, so the vector
  is lost to the platform.
- Without it: the unit keeps the line of its first start for every later start (`NvTuringIrq::start(..., kept)`; NvTuringIrqTest
  `kept_line` and NvTuringInstanceTest check that suspend/resume cycles use one line), so only the destruction of an instance loses a
  vector.

### R2: MemoryAndFifo reads uninitialised page-table entries (MemoryAndFifo)
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo (NvMemFifoAddressSpace, the dual PD0 write)
- Change: when a new page table is allocated, clear it (or do not test bit 0 of an entry that was never written) before
  `write_dual` reads the existing PD0 entry to decide whether it is a 2 MiB leaf.
- Why: the `INvMemFifoTableMemory` contract says new table memory may hold anything; with bit 0 set in that garbage, the new 4 KiB
  table is not linked and the mapping translates wrongly.
- Without it: NvTuringMemoryTest fills new tables with 0x5a (bit 0 clear); the kernel's table memory is zeroed by its allocator, so
  the defect is latent.

### R3: no COMPTAGLINE in VER2 PTEs from GA100 on (MemoryAndFifo)
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo (VER2 PTE encoder)
- Change: write the COMPTAGLINE field only on Turing; from GA100 on the PTE has no tag line (TuringAndLater.md 9.4).
- Why: the encoder writes `comptag_first + (offset >> 16)` into every compressed PTE.
- Without it: `nv_turing_map` maps each compressed page with its own request at offset 0 on GA100 and later (one call per 64 KiB).

### R4: the runlist read-back of 10.6 in NvMemFifoRunlist::commit (MemoryAndFifo)
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRunlist.cpp
- Change: between `nvmf_runlist_write` and `nvmf_runlist_submit`, issue the write barrier and read the last written entry back through
  the buffer's view (TuringAndLater.md 10.6: "a runlist in VRAM must be flushed to memory (write then read back through the BAR)").
- Why: without it the scheduler may fetch entries still in the CPU's write-combining buffers.
- Without it: `NvTuringRunlist` keeps its own double buffer and does the write, the read-back and the submit itself.

### R5: the subdevice mask of RAMFC 0x094 (MemoryAndFifo)
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp/.cpp (`NvMemFifoRamfc`, `nvmf_ramfc`)
- Change: a `subdevice_mask` field (default 0xfff) written as `0x30000000 | mask` (TuringAndLater.md 10.2: the kernel's channels 0xfff,
  user channels bit 0).
- Why: `nvmf_ramfc` always writes 0x30000fff.
- Without it: `NvTuringChannel::create` writes the word again after `nvmf_ramfc`, before the channel is bound.

### R6: the H.264 decoder sources in every architecture's kernel image (CMakeLists.txt)

- Change: build `src/Hardware/VideoCodec/Software/H264Syntax.cpp`, `H264Parser.cpp`, `H264Dpb.cpp`, `H264Cabac.cpp`,
  `H264Deblock.cpp`, `H264Macroblock.cpp` and `H264Predict.cpp` (the parser's file holds the CPU decoder's core too) (and the `ColorConvert.cpp`,
  `VideoFrameBuffer.cpp` and `VideoTypes.cpp` of `src/Hardware/VideoCodec`, if they are not there yet) into the aarch64, riscv64 and
  loongarch64 kernel images, as they are in the x86-64 image.
- Why: the NVDEC H.264 session (`NvTuringNvdecH264.cpp`, I6) parses the stream with the CPU decoder's parser and keeps its DPB; the
  unit is `arch: all` and the cards are PCIe devices on every architecture.
- Without it: the unit's sources compile for every architecture (the check passes), but a non-x86 kernel image that lists the unit
  would not link until these sources are in it.

### R7: directories without a leaf in NvMemFifoAddressSpace (MemoryAndFifo)
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp/.cpp
- Change: a call that makes the directory tables over `[va, va + bytes)` down to a given level (here the level of 512 MiB entries,
  VER2 PD1) without writing an entry of that level, and returns each level's table address (`reserve_directories(va, bytes, level,
  ArrayView<uint64_t> tables)`), as GspRm.md 9.1 needs for RM's window ("the host reserves that range in its own tables at the 512 MiB
  page size").
- Why: `preallocate` always goes down to a leaf, and `directory_entry` gives the tables only through a walk that exists.
- Without it: `NvTuringGspHost::GpuMemory::reserve_rm_window` preallocates the 4 KiB page just below the window and reads the tables
  back through `directory_entry` (one PD0 and one page table per RM-shared space that nothing uses).

Nothing outside the unit folder, its tests and this file was changed. Since pass 6 the manifest has a `register` line
(`hardware::nv_turing::register_nv_turing`); listing the unit in `Units.list` (after MemoryAndFifo and GspRm, which it needs) is the
integrator's usual step. GspRm's request R3 (this unit builds
`NvGspDeviceConfig` and implements `INvGspDeviceEvents`) is done as checklist item B7, and GspRm's request R2 (the FWSEC section, the
PC-AT length and BIT 'p') is met inside this unit through the VideoBios unit's existing ROM, BIT and shadow code (manifest `needs:`
VideoBios), so neither needs a change elsewhere.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater --test NvTuringImageTest
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater --no-compile --test NvTuringNvdecTest
python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/generate_tables.py   # regenerates the seven generated headers
```

Tests (single-threaded, ASan and UBSan through the check script): NvTuringChipTest (chip table, BOOT decode, identification statuses
against a register model, SM and occupancy, class choice, platform facts, display fuse, agreement with MemoryAndFifo and GspRm),
NvTuringImageTest (GOB bijections and formulas, block-linear addressing, tiling choice, sparse shapes, layouts and their failures,
samples, linear pitch, modifiers with every single-bit flip, scanout lists, kinds, COMPTAGLINE, PLC rule, tile/untile and its bounds),
NvTuringMmeTest (field positions, random-word round trip, every checker rule, the interpreter's operations and failures),
NvTuringTablesTest (generated methods, fields, enumerations, kind lists, QMD, descriptor and format tables against the companions; the
structure field writer across words, 64-bit and indexed fields, and every refusal), NvTuringComputeTest (class to version, shared
configuration and scratch formulas worked by hand, the QMD of each version checked bit range by bit range with the companion's numbers
as literals, every refusal with the output zeroed, the set-up and launch methods decoded with MemoryAndFifo's push reader, refusals and
a buffer that runs out leaving the stream unchanged), NvTuringTextureTest (every header layout and the sampler against the companion's
bit numbers, swizzle composition, sRGB, cube arrays, sample modes, buffers in both versions, every refusal, every format of the table
in both versions, format index bit flips), NvTuringCommandsTest (every draw, binding, copy, barrier, report and fence builder decoded
with MemoryAndFifo's push reader against method offsets and field bits written as literals from the Commands companion, on Turing and
Hopper host classes, every refusal leaving the stream empty, and buffers too short for a group leaving nothing behind),
NvTuringMacrosTest (the library on every 3D class, the upload at literal offsets, SET_PRIV_REG against a FECS model that answers and
one that never does, indirect draws of many strides and counts compared with the direct draws they stand for, the FIFO split, indirect
dispatch writing the QMD grid words, refusals and a FIFO that is not ready), NvTuringShaderTest (both SPH types at the companion's bit
numbers, every map bit on its own header bit, refusals zeroing the header, the stage, invalidation and constant buffer methods decoded
against literal offsets, the prefetch and bindless formulas worked by hand), NvTuring3dInitTest (the whole of 11.2 run through the
engine model for all seven 3D classes, every method's final value and count against literals, the class differences, the zero fill,
refusals, and every short buffer leaving nothing behind), NvTuringBringUpTest (GFW and FSP boot waits with their timing, timeouts and
a dead GPU, PMC writes and the reset order, engine lists from PTOP words built from the document's bits for Turing and Ampere, the PRAMIN
window, the VRAM formulas, VPR and FB set-up with their refusals), NvTuringFirmwareTest (every file name of section 8 as a literal, the
list rules, NET_img.bin with every region, every truncated prefix and every single-bit flip, duplicate and wrapping regions, loading
through a firmware source with each file missing and malformed, memory running out at every allocation), NvTuringInterruptTest (the
vector tree against a model of leaves, enables and top register with the exact write order of 14.1, unknown vectors, a dead GPU; the PMC
tree; the discovered vectors' register fields), NvTuringPciTest (the BAR walk in four layouts with the sizing rule checked against
the model, every refusal, the Resizable BAR entries and each way they can disagree, decoding and bus mastering, the function level
reset's write order, timing and every failure, MSI), NvTuringGrTest (tile map, topology and its refusals, init_fs, ZCULL and ZBC words
worked by hand, the Turing and GA102 register sequences in write order, idle wait and timeout, context-switch resets, golden preparation),
NvTuringMemoryTest (MMU formats, page kinds and the PLC rule, mappings translated back through MemoryAndFifo, COMPTAGLINE, TLB
invalidation, BAR binding and its refusals) and NvTuringFaultTest (the three engine ID tables, recovery choice, buffer set-up order,
the drain with VALID clearing, wrap-around, overflow, a dead GPU and every refusal) and NvTuringChannelTest (doorbell tokens of every
family cross-checked with MemoryAndFifo, the subchannel routes, the SET_OBJECTs decoded, the TU104 and GA104 FIFO set-up with the
doorbell enables, RAMFC and USERD of a new channel word by word, runlist entries and their submit, the bring-up and submission order
across BAR0 and USERD through one event log, a full ring, reclaim and wrap, the fence words and its reads, teardown, TSGs of several
channels, every configuration refusal leaving BAR0 untouched, a runlist update and a preempt that never finish, GA104's channel RAM and
runlist block, recovery with the engine reset, a killed channel, and recovery with a stuck preempt and an engine without a reset ID).

Threaded tests (`tests/HostThreads.cpp`, `-pthread`): NvTuringHostTest (instance memory through PRAMIN with its table diffs, save, restore and refusals; the 7.2 bring-up on TU104 and GA104 register by register with the BAR2 tables walked by the model; copy channels end to end through the GPFIFO consumer, push-buffer wrap, a stuck engine; BAR and channel faults; suspend; system memory running out at every allocation of a start and of a channel create with everything undone; four threads of channels with a fifth raising faults; the instance's step 9 with suspend, resume, the boot display, no BAR2 and WPR2), NvTuringIrqTest (message delivery and each fallback to polling, the message line kept across starts, the 14.1 write
order of a walk, the deferred work, unknown vectors disabled, add/remove rules, a dead GPU, and two threads raising the line while one
polls and the main thread registers and removes a vector) and NvTuringInstanceTest (through `register_nv_turing` and `DriverHost`: one
chip of every family with its name, probe, VRAM, DMA bits, BARs, engines and boot register; chips that are not this unit's left as they
were; every refusal of `start()` with decoding put back; WPR2 with the FLR and the second GFW wait, and each way that fails; suspend,
resume (five cycles on one message line) and a resume that finds another chip; the interrupt path of a started instance; memory running out in the factory).
NvTuringRecoveryTest (threaded): the channel table and its refusals, an MMU fault recovering the whole TSG of its channel with the
causes and the engine reset reported, faults that are not channel faults, of an unknown context or of the wrong aperture, faults that
raced with the removal of their channel (another address, and the same address reused), every runlist batch (CTXSW timeout, fatal
PBDMA, BAD_TSG, a reason without its record, reasons needing no recovery, another runlist), a recovery whose runlist update never
finishes, and three threads raising faults while the main thread changes the table; also built with `-fsanitize=thread` by hand into
`build/hosttmp/NvTuring/tsan/` (wave 2 pass 6): no reports.
NvTuringFifoIrqTest (KernelStubs: the work runs from `poll()`): the attach rules (not ready, twice, a stopped path, GA104 refused),
a kill-mask PBDMA error with the METHOD0 NOP and every write-back in order, CTXNOTVALID with the channel disabled and its TSG
preempted before INTR_1 is cleared (with a known, an unknown and no lookup), a PBDMA error outside the kill mask, CTXSW timeouts with
a record that is no real timeout, BIND/SCHED/CHSW errors with their codes, runlist events, NON_STALL waking the fence sink, an unknown
bit masked off, records lost to overwriting before the work ran, a GPU that reads all-ones, detach and attach again.
NvTuringRecoveryTest also runs the Turing FIFO path end to end (PMC walk, NvTuringFifoIrq, lookup and recovery on the deferred thread).
NvTuringRecoveryTest and NvTuringIrqTest were built again with `-fsanitize=thread` after wave 2c pass 1 (into
`build/hosttmp/NvTuring/tsan/`): no reports (the compiler's TSan notes about fences are in GspRm's sources).
NvTuringVprTest (threaded helpers for the Falcon model) runs the scrubber on Turing and GA102 against `tests/FakeNvFalcon.hpp`: what was
loaded, the MAILBOX0 and lock checks, a missing image, every truncated image, memory running out, a dead GPU and a blocked register.
NvTuringIrqPumpTest is NvTuringIrqTest built with `tests/KernelStubs.cpp` (no thread: the work runs from `poll()`). Both threaded
tests were also built with `-fsanitize=thread` instead of `address,undefined` (pass 6 and again in the review after it, by hand
into `build/hosttmp/NvTuring/tsan/`): no reports. NvTuringGspHostTest (with its `threads` case and the graphics cases of E7) was
built with `-fsanitize=thread` by hand into the same folder in the third review after wave 2c pass 6: no reports.

NvTuringGspTest (KernelStubs: the deferred work runs from `poll()`): the FWSEC inputs from VBIOS images built with VideoBios'
`VbiosBuilder` (two FWSEC images past an EFI image, every refusal, every 0x80-byte truncation, bit flips over the headers, BIT and
token, memory running out), the shadow from the PROM window, GspSystemInfo, and NvTuringGsp against GspRm's whole-GPU model: cold boot
and unload on TU104 (VBIOS in BAR0 and given), GA104 and GH100 with both versions, the vector enabled in its leaf, SWGEN0 through the
vector tree drained by the work with the RC, MMU-fault and Xid events counted, a missing file, no VBIOS and no FWSEC, a Failed device
kept until discarded, a refused vector (GSP-RM unloaded again), wrong-state calls, memory running out at each of this unit's
allocations, and suspend/resume on GA104 r570, TU104 r535 and GH100.

NvTuringGspHostTest (threads): `NvTuringGspHost` against GspRm's RPC rig (`tests/FakeNvGspRmRig.hpp`: a real NvGspRpc and queue,
every ALLOC, CONTROL and FREE logged) with an RM model in the test (the device information table, falcon sizes, method buffer size; it
keeps SET_PAGE_DIRECTORY's root and on a channel allocation writes RAMFC's signature, GP_BASE/LIMIT2 and the VER2 PDB into the host's
instance block in VRAM and schedules the channel in the GPU model) and `tests/FakeNvTuringHost.hpp` running the channels: start-up order
and parameters on TU104 r535 and AD104 r570, a refusal at each start step with nothing left, copy channels on TU104, GA104 and AD104
(the NV_CHANNEL_ALLOC_PARAMS fields, the token, methods executed with the fence, 80 submissions wrapping ring and push buffer, a stuck
engine), an NVDEC channel (PROMOTE_CTX fields, the mapped context buffer, SET_OBJECT on subchannel 4), every channel refusal with its
memory back, all slots taken, RC_TRIGGERED killing a channel (also from another thread during submissions), a refused free, stop, and
`NvTuringPraminSpace`'s refusals; graphics (E7): the golden context and the scrubber channel at start with RM's reserved-PDE levels and
window entry checked, every promoted buffer walked through its channel's root, graphics kernel channels end to end, a refusal at every
graphics step, and the `INvGspGpuMemory` adapter's rules.

Last run (third review after wave 2c pass 6; the 66 loongarch64 warnings are the cross toolchain's ABI notes, two per source: Open gaps):

```
compile x86_64: ok (33 sources, 0 warnings)
compile aarch64: ok (33 sources, 0 warnings)
compile riscv64: ok (33 sources, 0 warnings)
compile loongarch64: ok (33 sources, 66 warnings)
test NvTuringChipTest ... NvTuringVideoEncodeTest: passed (31 tests)
driver-unit-check: NvTuring passed
```

NvTuringNvdecTest: the NVDEC H.264 session and `NvTuringVideoCodec` against `tests/FakeNvTuringNvdec.hpp`, an NVDEC model that
decodes the 10.5 headers, keeps the subchannel 4 methods and on EXECUTE checks SET_APPLICATION_ID, SET_CONTROL_PARAMS, every address
against its mapped blocks, the EOS marker, timeout, tile format, history sizes, the slice table and start codes, and each SPS/PPS/slice
field and both weight-scale tables against its own parse of the stream, then decodes the picture with the CPU decoder's
`decode_external` from the DPB entries the session wrote (slot, markings, long-term, order counts, FrameIdx; a non-existing entry
reads the picture its surface holds) into the CurrPicIdx slot's luma and chroma surfaces in block-linear layout, writes
`nvdec_status_s` and performs the SEMAPHORE_D release. 22 streams of tests/data (progressive CABAC and CAVLC, B pyramids, scaling
matrices, long-term references, frame_num gaps, POC types 1 and 2, field pictures with MMCO, MBAFF, PAFF, picture-adaptive frame/field,
monochrome, PCM) come out equal to the CPU decoder picture for picture and in the same order; then I420 and BGRA output, an avcC
stream, an error status counted, a timeout, RC, a missing release, a restart and a stop of the engine under a session (grey picture or
nothing, broken session, every block back), allocation failure at every allocation, refused configurations, reset, and the device's
info, decoder and encoder. NvTuringGspHostTest `video_engine` runs `NvTuringGspVideoEngine` on the host (class, mappings with their
translation, a run on subchannel 4, release, the generation across a host restart); NvTuringGspTest checks that the engine is not
started on a GSP-RM whose host did not start, NvTuringInstanceTest and NvTuringHostTest that no video codec is offered without GSP-RM.

On real hardware, look first at the instance's boot-log line (x86-64: `Driver units: ...` and the GPU node's probe): its name
("NVIDIA GA102 (GA10x)") and status ("identified", or the step that refused: the GFW boot timeout, WPR2 still set after the reset, a
BAR the walk did not find), then the identification (chipset, revision, BOOT_42 architecture and implementation, the display fuse), the
VRAM size against the board's, and whether a function level reset ran (`function_resets()`). With GSP-RM running, the GPU node
should offer a video codec: decode a short H.264 file with the video player and compare it with the CPU decoder's output (a
difference in one picture points at a structure field or a reference of that picture; a timeout at the first picture at the method
sequence or the channel; the session's `last_status()` holds the engine's error status).
