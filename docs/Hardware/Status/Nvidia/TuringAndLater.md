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
Not done yet: the GSP-RM boot and the non-GSP GR bring-up (B5 scrubber and WPR, B6-B8), memory wiring (C), command submission (E),
display (H2), video (I2-I4, I6), the FIFO and runlist interrupts (J2, J3), suspend through GSP-RM (K2), the quirks (L1) and every
upper interface beyond the probe (M3-M5). An independent review after pass 6 checked the document against the code (more than 60
register offsets, fields and constants of 1.1-1.3, 4.1-4.4, 5.1-5.6, 7.1, 11.1, 11.2, 11.9, 12, 13.1 and 14.1: no difference
found), re-ran the threaded tests under TSan, and fixed one defect: every start of the instance (each resume) allocated a new
message line, which the platform cannot take back, so suspend/resume cycles used up the interrupt vectors; the line of the first
start is now kept (`NvTuringIrq::start(..., kept)`, tested in NvTuringIrqTest `kept_line` and NvTuringInstanceTest).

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
- [ ] B5 VRAM size and FB init (7.2) through MemoryAndFifo; VPR and WPR regions (8) through Falcon/GspRm
      (pass 5: VRAM size, FB set-up and the VPR check are done in `NvTuringBringUp`; the scrubber run through Falcon and the WPR
      regions remain)
- [ ] B6 BAR1/BAR2 binding (9.6) through MemoryAndFifo
- [ ] B7 GSP-RM path (7.4): build `NvGspDeviceConfig`, implement `INvGspDeviceEvents`, call boot / service_interrupt / drain /
      suspend / resume (GspRm request R3)
- [ ] B8 non-GSP GR bring-up of 7.3 (TU10x, TU11x, GA102-GA107): the register writes, floorsweeping (GPC/TPC/PPC masks), the
      unnamed registers listed in 19, and the ZBC tables (the LTC index and colour words of 5.6 and the GR colour, depth and stencil
      entries of 7.3; moved here from F1: they are GR and L2 register state, not channel state, and GSP-RM owns them on its path)
- [x] B9 `sw_bundle_init`/`sw_method_init`/`sw_ctx`/`sw_nonctx` and NET_img.bin parsing (7.3, 8): bounds-checked parser with
      truncation and bit-flip tests
- [x] B10 firmware file names per chip and per path (8): GSP, booter, FWSEC (via VBIOS), GR (FECS/GPCCS) for the non-GSP path,
      NVDEC/SEC2 images (FWSEC is not a file: GspRm takes it from the VBIOS image, R2)

### C. Memory management (9.1-9.7; checklist 6, 7)

- [ ] C1 page tables version 2/version 3 through MemoryAndFifo; per-chip VA bits and big page size
- [ ] C2 PTE kinds applied to mappings (`nv_turing_mapping_kind`, compression only with GSP-RM, 16) and the GA102 PLC page rule in
      the VRAM allocator
- [ ] C3 TLB invalidation (9.5) through MemoryAndFifo, with the per-chip register choice
- [ ] C4 fault buffers (9.7): VALID rule, the engine ID tables per family, the replayable/non-replayable split, recovery dispatch
- [ ] C5 COMPTAGLINE (Turing) programming in mappings without GSP-RM (or the refusal: compression is off without GSP-RM)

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

- [ ] E1 channel bring-up and teardown without GSP-RM (10.8) through MemoryAndFifo: instance block, RAMFC, USERD, GPFIFO, runlist
- [ ] E2 doorbell enable and tokens (10.7, usermode class 0xc461/0xc561/0xc661/0xc761)
- [ ] E3 submission path: GPFIFO entry, GPPut, barrier, doorbell (6, 10.4); push-buffer encoder for 10.5 (increasing, non-increasing,
      immediate, one-increment headers, the subchannel rules)
- [ ] E4 fences with host semaphores (10.10) and engine-side reports (10.11)
- [ ] E5 recovery (10.9): channel and TSG kick, engine reset, error notifier
- [ ] E6 channel allocation through GSP-RM (GspRm objects/FIFO): runlist and doorbell from the RM reply

### F. Push-buffer builders (11; Commands, Qmd, Descriptors, Formats companions; checklist 11)

- [x] F1 3D state initialisation (11.2 steps 1 to 12, `NvTuring3dInit.hpp`) for every 3D class from TURING_A to BLACKWELL_B as one
      all-or-nothing group: SET_OBJECT, the macro upload, the two SET_PRIV_REG bit clears at the Volta-to-Ada or Hopper addresses, the
      basic, raster, root-table, binding and shader state, the zcull channel state (SET_ZCULL, SET_ZCULL_BOUNDS, SET_ZCULL_STATS),
      constant buffer 0 (scratch, select, bind in every group, zero fill) and the pools; the class differences (no FIFO config on
      Blackwell, shader cache control from Ada, root table prefetch from Ampere B, texture header version from Hopper). The ZBC tables
      are GR register state and moved to B8; the compute class's pools are F6's `nv_turing_compute_init`
- [x] F2 SET_PRIV_REG through FECS (11.10, `NvTuringMacros.hpp`): the macro and `nv_turing_set_priv_reg`, run against a FECS model
      that answers and one that never does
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
- [ ] I2 video channel and common methods (13.2): SET_OBJECT on subchannel 4, semaphores, completion
- [ ] I3 NVDEC H.264 decode sequence and buffer-size formulas (13.3)
- [ ] I4 NVENC and NVJPG structures (13.4); the driver sequence is a document gap (19)
- [gap] I5 OFA methods and structures (13.5): not published (19)
- [ ] I6 the `IVideoCodecDevice` upper interface for NVDEC

### J. Interrupts (14; checklist 10)

- [x] J1 vector tree (14.1: virtual function region, leaf and top registers) and the PMC tree on Turing without GSP-RM
- [ ] J2 FIFO and PBDMA interrupts (14.2) through MemoryAndFifo, CTXNOTVALID handling (MemoryAndFifo has the handler,
      `nvmf_gf100_pfifo_intr` with `INvMemFifoPfifoEvents`; what is missing here is the wiring: the PMC FIFO bit 0x100 on Turing
      without GSP-RM, which the instance does not service yet since it arms only the vector tree, and the events' receiver, which
      needs the channels and recovery of E1/E5)
- [ ] J3 Ampere runlist interrupts (14.3) (MemoryAndFifo has `nvmf_ga100_runlist_intr`; the wiring needs the runlist blocks of
      E1 and each runlist's vector, `+0x160`, registered with `NvTuringIrq`)
- [x] J4 fast routine, deferred work and polling fallback in the driver instance (pass 6: `NvTuringIrq`, wired in `NvTuringInstance`)

### K. Power, clocks, reset (15)

- [x] K1 engine reset and FLR with the GFW wait after it (engine reset of 5.1 in `NvTuringBringUp`, pass 5; the PCI Express function
      level reset in `NvTuringPci` and its use with the second GFW wait in `NvTuringInstance` when WPR2 is left set, pass 6)
- [ ] K2 suspend/resume through GspRm; non-GSP suspend (no reclocking: 19) (pass 6: the instance's suspend/resume of what it holds,
      with the chip checked again on resume; the GspRm suspend of 15 needs B7)

### L. Quirks (16)

- [ ] L1 the quirks of 16 applied where their parts live (compression without GSP-RM, PLC, Turing GSP falcon, GA100 no display, ...)

### M. Upper interface and registration (17; checklist 14)

- [x] M1 driver instance (`IDriverInstance`) with probe: identification, platform facts, GSP-RM or non-GSP path (pass 6:
      `NvTuringInstance`; which path runs after the probe is the start of B7 and B8)
- [x] M2 registration: PCI vendor 0x10de, class 0x03 (display), Turing to Blackwell chipsets by BOOT_42 (pass 6: `NvTuringRegistration`)
- [ ] M3 display, graphics device, shader backend (ShaderIsa) and video codec interfaces (pass 6: the probe, `IGpuProbe`, is offered;
      the rest needs B7, E, H2 and I)
- [ ] M4 the user API of 17 through MemoryAndFifo's uAPI
- [ ] M5 device model of the Turing host side (BAR0 registers of 5, a GPFIFO consumer that executes push buffers into a method log)
      for whole-driver tests, with a multi-threaded test (pass 6: `tests/FakeNvTuringBoard.hpp` and `tests/FakeNvTuringPci.hpp` model
      the PCI function and the BAR0 registers the probe uses, with a multi-threaded interrupt test; the GPFIFO consumer comes with E)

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
| Checklist 1-3, 5; 1.2, 7.1, 15 | `NvTuringInstance.hpp/.cpp` (driver instance, probe) | NvTuringInstanceTest (threads, through the registry) | complete as a probe against `tests/FakeNvTuringBoard.hpp`; GSP-RM boot and everything after it not started |
| Registration | `NvTuringRegistration.hpp/.cpp` | NvTuringInstanceTest | complete |
| 6, 7.3 register writes, 7.4, 9.6 | MemoryAndFifo, GspRm; wiring not started | | B6-B8 |
| 9.1-9.7 | MemoryAndFifo; wiring not started | | C1-C5 |
| 10 | MemoryAndFifo, GspRm; wiring not started | | E1-E6 |
| 12 | DisplayEvo and GspRm; wiring not started | | H2 |
| 13 | not started (classes done) | | I2-I6 |
| 14.2, 14.3, 15 (suspend), 16 | not started | | J2, J3, K2, L |
| 17, upper interfaces beyond the probe | not started | | M3-M5 |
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
| Checklist items marked `[ ]` | Not done in passes 1 to 6 (the last pass of this effort): B5 (scrubber, WPR), B6-B8, C1-C5, E1-E6, H2, I2-I4, I6, J2, J3, K2, L1, M3-M5. |
| Instance decisions (pass 6) | The unit matches every NVIDIA function of class 0x03 at priority 0 and identifies by BOOT_42 (1.2); an older chip is refused with decoding put back, so a unit of an older family (matching its own ID ranges at a higher priority, as NV50Tesla does) or the next candidate gets it. BAR2 is required (4.1 names it on every chip). Engines: on MemoryAndFifo's `gsp_only` chips (Hopper, Blackwell) the device information table is not read (MemoryAndFifo leaves it to GSP-RM, checklist step 5), so the list is empty until B7. The temperature is reported unknown (-1): 15 gives thermal control to GSP-RM and names no host-readable sensor. The status text of a started instance is "identified". |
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
| 3D init decisions | The MME shadow scratch slots of 11.2 steps 4 and 11 are NVK's own choice; this driver uses 3 (conservative raster shadow, ~0), 4 (tessellation shadow, 0) and 5/6 (constant buffer 0 address), with 0 to 2 owned by the SET_PRIV_REG macro. SET_VERTEX_STREAM_A_FORMAT(b) is written as 0 (disabled, stride 0). Constant buffer 0 is zero filled in 1 KiB loads. |
| loongarch64 compiler notes | The cross toolchain prints "triple-implied ABI conflicts with provided target-abi 'lp64s'" twice per source; this is the toolchain's note, not from this unit's code. |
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

Nothing outside the unit folder, its tests and this file was changed. Since pass 6 the manifest has a `register` line
(`hardware::nv_turing::register_nv_turing`); listing the unit in `Units.list` (after MemoryAndFifo and GspRm, which it needs) is the
integrator's usual step. GspRm's request R3 (this unit builds
`NvGspDeviceConfig` and implements `INvGspDeviceEvents`) is accepted and is checklist item B7; it needs nothing outside this unit.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater --test NvTuringImageTest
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
reset's write order, timing and every failure, MSI).

Threaded tests (`tests/HostThreads.cpp`, `-pthread`): NvTuringIrqTest (message delivery and each fallback to polling, the message line kept across starts, the 14.1 write
order of a walk, the deferred work, unknown vectors disabled, add/remove rules, a dead GPU, and two threads raising the line while one
polls and the main thread registers and removes a vector) and NvTuringInstanceTest (through `register_nv_turing` and `DriverHost`: one
chip of every family with its name, probe, VRAM, DMA bits, BARs, engines and boot register; chips that are not this unit's left as they
were; every refusal of `start()` with decoding put back; WPR2 with the FLR and the second GFW wait, and each way that fails; suspend,
resume (five cycles on one message line) and a resume that finds another chip; the interrupt path of a started instance; memory running out in the factory).
NvTuringIrqPumpTest is NvTuringIrqTest built with `tests/KernelStubs.cpp` (no thread: the work runs from `poll()`). Both threaded
tests were also built with `-fsanitize=thread` instead of `address,undefined` (pass 6 and again in the review after it, by hand
into `build/hosttmp/NvTuring/tsan/`): no reports.

Last run (pass 6, `--clean`; the 32 loongarch64 warnings are the cross toolchain's ABI notes, two per source: Open gaps):

```
compile x86_64: ok (16 sources, 0 warnings)
compile aarch64: ok (16 sources, 0 warnings)
compile riscv64: ok (16 sources, 0 warnings)
compile loongarch64: ok (16 sources, 32 warnings)
test NvTuringChipTest: passed
test NvTuringImageTest: passed
test NvTuringMmeTest: passed
test NvTuringTablesTest: passed
test NvTuringComputeTest: passed
test NvTuringTextureTest: passed
test NvTuringCommandsTest: passed
test NvTuringMacrosTest: passed
test NvTuringShaderTest: passed
test NvTuring3dInitTest: passed
test NvTuringBringUpTest: passed
test NvTuringFirmwareTest: passed
test NvTuringInterruptTest: passed
test NvTuringPciTest: passed
test NvTuringIrqTest: passed
test NvTuringIrqPumpTest: passed
test NvTuringInstanceTest: passed
driver-unit-check: NvTuring passed
```

On real hardware, look first at the instance's boot-log line (x86-64: `Driver units: ...` and the GPU node's probe): its name
("NVIDIA GA102 (GA10x)") and status ("identified", or the step that refused: the GFW boot timeout, WPR2 still set after the reset, a
BAR the walk did not find), then the identification (chipset, revision, BOOT_42 architecture and implementation, the display fuse), the
VRAM size against the board's, and whether a function level reset ran (`function_resets()`).
