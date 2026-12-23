# NVIDIA memory and FIFO: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo` (manifest `Driver.unit`, name `NvMemFifo`, namespace
`hardware::nv_memfifo`) is a **library unit**: it has no `register` line and binds to no device. The memory and channel machinery is part
of every NVIDIA GPU, not a PCI function of its own; the wave 2 family units (NV30NV40, NV50Tesla, NVC0Fermi, NVE0Kepler, MaxwellPascal,
TuringAndLater, Tegra) and GspRm own BAR0 and use this unit's encoders, page-table formats and register sequences through an
`IRegisterSpace` over BAR0 and an `ITimeSource`. It is built into every kernel image (`arch: all`): discrete GPUs sit on PCIe on every
architecture, and the Tegra GPUs are AArch64. It is written from [docs/Hardware/Nvidia/MemoryAndFifo.md](../../Nvidia/MemoryAndFifo.md)
and its companions `MemoryAndFifo.Tables.md` and `MemoryAndFifo.HostClasses.md`. **It has never run on hardware.** Everything is checked
against register models and host tests written from the same document.

Implementation passes 1 to 6 and a review pass (7) are done. Pass 1: the generated tables, the chip description and the pushbuffer / GPFIFO /
host-method encoders and decoders. Pass 2: VRAM detection and the VRAM and tag allocators, every page-table format and the kind rules,
the pre-NV50 PRAMIN, GART and DMA objects, every NV50/GF100/display DMA object, the NV50 instance block and engine-context records,
RAMHT, the GF100+ instance-block PDB, every TLB invalidate path, the PRAMIN window and the BAR flushes. Pass 3: the flush page, MMU
set-up and VPR check (C), the BAR set-up register sequences (F3, F4), PFIFO init of every generation with PTOP and the GA100+ runlist
blocks (G), channels: RAMFC, runlists, the channel life cycle, USERD, engine contexts (H), and both rings with the progress value (I5,
I6). Pass 4: the address-space walker of every format with the NV50 BAR1/BAR2 spaces (E7, F3), the fences of every generation (I7), the
fault decoders (J1), the PFIFO interrupts of NV04 to TU10x (J2-J4), the fault buffers with replay and cancel (J5) and channel recovery
with the context-switch timeout paths (J6). Pass 5: the nouveau uAPI of section 17 (K1): ioctl codes and structures, GETPARAM,
CHANNEL_ALLOC, the VM_INIT client rule, GEM_NEW/GEM_INFO/GEM_CPU_PREP, GEM_PUSHBUF (checks, placement, relocations, the three submission
forms, suffixes), VM_BIND operations on the address-space walker, EXEC with its GPFIFO entries, syncs and SVM_BIND headers. Pass 6: K2, the
device models of section 18 item 14 (a GK104 PFIFO + PBDMA + MMU model and an NV25 DMA-pusher model, written from the document) and
NvMemFifoDeviceTest, which runs the unit's own init, channel, runlist, ring, fence, interrupt and recovery code against them. Pass 7 (review):
the GA100+ per-runlist interrupt handler `nvmf_ga100_runlist_intr` (J7), which was missing, and `[[nodiscard]]` on the remaining
result-returning ring and fence calls. Every item of the checklist is done or recorded as an open gap.

## Checklist

Derived from section 18 of the document and from every other section, in bring-up order. `[x]` = implemented and tested by a host test,
`[ ]` = not done yet, `[gap]` = cannot be done, with the cause under "Open gaps".

### A. Tables and identification (sections 1, 3.5, 4, 7.2, 16; companions)

- [x] A1 `generate_tables.py` writes `NvMemFifoKinds.hpp` (the four PTE kind tables, Tables section 1) and `NvMemFifoFaultNames.hpp`
      (every enumeration of Tables section 2: NV50 VM trap, GF100-TU102 MMU fault engines, reasons, clients, access, PBDMA bits, bind codes)
- [x] A2 the same script writes `NvMemFifoMmuVer3.hpp` (every GH100 `dev_mmu.h` definition, Tables section 3) and
      `NvMemFifoHostClasses.hpp` (every host method, GPFIFO entry and header field of the 16 channel classes, HostClasses companion)
- [x] A3 chip description from the chipset number (1.1, 1.2, 3.5): generation, channel model, channel class, channel count and usable
      channel ids (7.2, 16), MMU format and VA bits, instance block and RAMFC sizes, runlist entry size, PBDMA stride, USERMODE base and
      doorbell token form (5.11), integrated / Tegra / stolen-memory parts and their sysmem aperture encoding, GSP-RM ownership
- [x] A4 BAR layout of 4.1 (which PCI resource maps instance memory, the 64-bit index rule)

### B. VRAM (section 9.1, 9.2, 7.1 step 2; checklist 1)

- [x] B1 NV04/NV05 size and type from PFB_BOOT_0 (UMA and fixed sizes)
- [x] B2 NV10-NV4x size from 0x10020c, type per chip class (0x100200, 0x001218, 0x100474, 0x100914; C51 unknown), partitions
- [x] B3 NV1A/NV1F stolen size from the host bridge register value (the caller reads PCI config 0:0.1)
- [x] B4 NV50-GT21x size (40-bit), type 0x100714, partitions and ranks, rblock from 0x100204/0x100250, usable range
- [x] B5 MCP77/MCP79/MCP89 stolen base and size, reserved ranges, NISO poller programming (exact write order)
- [x] B6 GF100-GP100 per-FBP sizing (GF100, GF108-GK1xx, GM200, GP100 register sets), LTC counts, mixed-memory heaps (lower/upper)
- [x] B7 GP102-TU10x/GA100 size from 0x100ce0 (15/16 rule), GA102+ from 0x1183a4, RAM configuration strap 0x101000 [5:2]
- [x] B8 heap layout: VGA 256 KiB and VBIOS 1 MiB reservations; nothing above the reported size; all-ones (dead GPU) rejected
- [x] B9 VRAM allocator with the generation's rules (4 KiB units, page-size alignment, NV50 rblock separation by bank-swizzle class,
      the mixed heap refusing compression and scanout), on `RangeAllocator`
- [x] B10 compression tags (NV20-NV4x 0x100320, NV50 64 KiB per tag, GF100+ tag lines) allocator

### C. Flush page and MMU set-up (5.2, 6.2, 7.1 steps 3-4; checklist 2)

- [x] C1 system-memory flush page programming per generation (0x100c08, 0x100c10, GH100 0x100a34/38, GB100 HSHUB0 pairs, GB10B/GB202
      FBHUB0), with the page allocated below 2^40 and 256-byte aligned
- [x] C2 GF100+ big-page select (0x100c80), GM200+ debug buffers (0x100cc4/c8/cc), GP100+ remapper off (0x100c14 bit 18) and HSMMU copies
- [x] C3 VPR scrub-required check (0x100cd0 after writing 2 on GP102-GV100, 0x1fa80c on TU102+): report, the scrub itself is Falcon's

### D. Pre-NV50 instance memory, GART, DMA objects, RAMHT (7.2, 7.3, 9.3, 9.7, 9.8; checklist 3, 6)

- [x] D1 NV04-NV3x PRAMIN layout (VBIOS, RAMHT, RAMFC, RAMRO, objects) and NV40 reserved-area sizing from the vertex units
- [x] D2 NV04 PCI GART page-list DMA object (word 0 0x0002103d, limit, page entries), NV41 entry (address >> 7 | 1), NV44 packed
      four-page groups with the dummy page
- [x] D3 NV41 and NV44 GART init and flush register sequences (exact order, 2000 ms polls)
- [x] D4 NV04-NV4x DMA objects (class, target, access, adjust, limit, page frame, writable bit) and GART-copied objects
- [x] D5 NV50 and GF100 DMA objects (24 bytes: comp, kind, priv, class, target, access, limit/start split, word 4/5), nouveau defaults
- [x] D6 GF119 and GV100 display DMA objects (the published v03 target encoding: 3 coherent, 2 non-coherent)
- [x] D7 NV50 engine-context pointer record (envytools word 3 form) and its unbind zeroing
- [x] D8 RAMHT: hash, context words (NV04-NV3x, NV40, NV50-G9x), insert with linear probing within the search depth, lookup, remove,
      placeholder instance for software objects

### E. Page tables and TLB (9.4, 9.5, 9.6, 6.4; checklist 4)

- [x] E1 NV50 PDE and PTE encode/decode (page-size bits, target, table size, contiguous block, kind, compression, tag), stolen-memory
      aperture 3 with the base added, unused PDE value
- [x] E2 GF100 dual PDE and PTE (both apertures, volatile, sparse marker on GM200+, kind, COMPTAGLINE with the physical-address bit-16
      rule for GM20x 64 KiB pages), LPT "use small pages" marker 0x2, Tegra aperture encoding
- [x] E3 GP100 VER2 PDE, dual PDE, PTE (sparse, volatile, privileged, read-only, atomic disable, kind, VRAM COMPTAGLINE, peer), 2 MiB PTE in PD0
- [x] E4 GH100 VER3 PDE, dual PDE, PTE with PCF (every PCF value of the companion), sparse and "no valid 4 KiB page" markers, peer id
- [x] E5 kind validation (4.4 / 9.5.5): invalid kinds refused, compressed kinds fall back unless VRAM + compressible page size + tags
- [x] E6 level geometry per format (index bits, VA bits per level, entry sizes, table sizes and alignment, big-page variants)
- [x] E7 address spaces (own walker, `NvMemFifoAddressSpace`): map, unmap, sparse regions, page-size choice, LPT marker maintenance; PDE
      copies into every joined NV50 instance block
- [x] E8 GF100+ instance-block PDB word (target, VOL, big page bit 11, VER2 bit 10, replay bits), limit, subcontext PDBs (GV100: all 64,
      invalid ones 1/1), unbind
- [x] E9 TLB invalidate: NV50 per-engine (0x100c80), GF100-GV100 (space wait, PDB low/high, trigger, empty wait), TU102+ (0xb830a0/a4/b0),
      every field of the trigger, targeted invalidate registers; timeouts reported

### F. BARs and instance memory access (5.3, 6.1, 6.2, 7.5, 7.6, 9.6; checklist 5)

- [x] F1 PRAMIN window (NV50-AD10x 0x001700 with target, GH100 0x10fd40), save/restore
- [x] F2 BAR flushes: NV50 0x00330c, G84-AD10x 0x070000, GF100-GM10x double flush, GM107+ bind-status poll, GH100 token flush
- [x] F3 NV50 BARs: remap clear, DMA objects, 0x001704 twice, 0x00170c, 0x001708, disable (`nvmf_nv50_bar_setup`); the BAR1 and BAR2
      spaces, BAR2 at 4 GiB with all its tables up front (`nvmf_nv50_bar_spaces`)
- [x] F4 GF100+ BARs: instance blocks, bind (0x001704/0x001714, TU102+ 0xb80f40/48), NvBar2Halve, wait, unbind; GK20A/GM20B none

### G. PFIFO initialization (7.2-7.9, 5.10; checklist 7)

- [x] G1 NV04-NV3x PFIFO init (exact order), NV40 differences (per-chip RAMFC location)
- [x] G2 NV50/G84 PFIFO init (PMC reset toggle, channel table clear, empty runlist)
- [x] G3 GF100 PFIFO init (PBDMA count probe, engine-to-PBDMA selection, timeouts, PBDMA interrupt set-up, USERD BAR1 base)
- [x] G4 GK104-TU10x PFIFO init (PBDMA mask, GK208 TIMEOUT, TU102 0xb65000), PBDMA-to-runlist map
- [x] G5 PTOP decode GK104-TU10x and GA100+ (record chains, every word type and field, engine types)
- [x] G6 GA100+ per-runlist block init (empty runlist, preempt, doorbell enable, interrupt trees, PBDMA interrupts)

### H. Channels (10.2, 10.5-10.7, 7.10; checklist 8)

- [x] H1 RAMFC writers: NV04, NV10, NV17, NV40, NV50/G84, GF100, GK104-GP10x, GV100-TU10x, GA100+
- [x] H2 runlist entries for every generation (channel and TSG entries, timeslice encoding)
- [x] H3 runlist submit per generation (double-buffered, pending poll)
- [x] H4 channel bind/enable/disable/preempt/unbind per generation; GA100+ channel RAM commands and internal doorbell
- [x] H5 USERD layouts and clearing; NV04-NV4x/NV50 BAR0 USERD offsets
- [x] H6 engine context pointers (GF100+ table, GV100 CE method buffer, GR valid bit)

### I. Pushbuffers and rings (10.3, 10.4, 10.8-10.11; checklist 9, 10)

- [x] I1 pushbuffer encoder, every header form: NV04 increasing / non-increasing / JUMP / JUMP_LONG / CALL / RETURN / NOP; NV50 double
      header and SET_SUBDEVICE_MASK; GF100+ INC / NON_INC / ONE_INC / IMMD / END_PB_SEGMENT / old format / SET/STORE/USE subdevice mask
- [x] I2 pushbuffer decoder and validator (every header form; truncated data, reserved opcodes, method ranges) with truncation and
      bit-flip tests
- [x] I3 GPFIFO entry encode/decode for NV50 and GF100+ (control entries, SYNC, LEVEL, PRIV, FETCH), 40-bit and length limits
- [x] I4 host synchronization method sequences: SEMAPHOREA-D (WFI polarity), SEM_EXECUTE (Volta+), DMA-object semaphores, SET_REFERENCE,
      NON_STALL_INTERRUPT, MEM_OP (pre-Volta and Volta+), WFI, YIELD, CLEAR_FAULTED
- [x] I5 NV04-NV4x ring management (skip area, wrap, free space)
- [x] I6 GPFIFO ring management (free entries, kick, USERD readback, doorbell token), progress semaphore
- [x] I7 fences per generation (software method, SET_REFERENCE, semaphores, long release, cross-channel waits)

### J. Interrupts, faults, recovery (14; checklist 11, 12)

- [x] J1 fault decoders: NV50 VM trap words, GF100/GM107/GP100 fault-unit type, GV100+ fault-buffer entry, TU102 MMU fault status,
      info fault registers; names from the generated tables
- [x] J2 NV04-NV4x CACHE_ERROR, DMA_PUSHER, SEMAPHORE handlers and PFIFO pause/resume
- [x] J3 NV50 PFIFO interrupts and the VM trap read-out sequence
- [x] J4 GF100-GP10x PFIFO: MMU fault units, BAR fault re-binds, PBDMA errors (METHOD0 recovery value), SCHED, BIND, CHSW, ENGINE, RUNLIST
- [x] J5 GV100+ fault buffers (sizing, enable order, processing, overflow), GP100 single buffer, replay and cancel invalidates
- [x] J6 channel recovery (block, kill, PBDMA idle, engine reset, commit, unblock), CTXSW timeout paths (GF100-GP10x forced faults, TU102
      info records with the shifted LOAD id, GA100 block)
- [x] J7 GA100+ per-runlist interrupt (5.9 INTR_0, 7.9 step 4): CTXSW timeout records read and acknowledged, TSG / runlist preempt
      complete, BAD_TSG with its +0x174 code and names, the PBDMA bits of both trees handled as 14.4 with the GA100+ fatal mask
      0xc6afe000, bits that are not understood acknowledged and disabled on the tree, INTR_RETRIGGER(tree)

### K. Upper side (17; checklist 13, 14)

- [x] K1 uAPI structures and validation: ioctl numbers and request codes, every structure with its size and offsets, GETPARAM (every
      parameter), CHANNEL_ALLOC (Kepler engine selector, reply, NV04 software object), VM_INIT client state, GEM_NEW (domains, tile_flags
      per generation, kind validation and fallback, page-size choice), GEM_INFO, GEM_CPU_PREP, GEM_PUSHBUF (limits, checks, placement with
      presumed update, LOW/HIGH/OR relocations, GPFIFO / CALL / JUMP submission with the return-JUMP patch, suffixes), VM_BIND (header,
      syncs, MAP/UNMAP/sparse on `NvMemFifoAddressSpace` with cut and replace, references, page-size rule), EXEC (error order, GPFIFO
      entries, Volta extended base), SVM_BIND headers, GET_ZCULL_INFO layout
- [x] K2 device models written from the document: `tests/FakeNvMemFifoGk104.hpp` (GK104 PFIFO, PBDMA, MMU with TLB, BAR1, runlists,
      channel RAM, PTOP, fault units) and `tests/FakeNvMemFifoNv17.hpp` (NV25 DMA pusher with RAMFC switch, DMA object fetch, JUMP,
      JUMP_LONG, CALL/RETURN, DMA_PUSHER errors), each with its "Assumptions of this model" block; NvMemFifoDeviceTest: NOP pushbuffers,
      a semaphore release, fence round trips within and across channels, a software method, a faulting access reported with the right
      instance and address and then recovered by `nvmf_recover_runlist`, a fatal PBDMA error recovered the same way, runlist add/remove
      under load, the TLB invalidate, a wrap of the GPFIFO ring and of the NV04 DMA ring, lagging fetchers, a dead GPU

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Companion tables (kinds, fault names, VER3, host classes) | `generate_tables.py`, `NvMemFifoKinds.hpp`, `NvMemFifoFaultNames.hpp`, `NvMemFifoMmuVer3.hpp`, `NvMemFifoHostClasses.hpp`, `NvMemFifoBits.hpp` | NvMemFifoTablesTest | complete |
| 1, 3.5, 4.1, 5.11, 7.2, 16 identification | `NvMemFifoChip.*` | NvMemFifoChipTest | complete |
| 10.3, 10.4, 10.8 pushbuffer, GPFIFO entries, host methods | `NvMemFifoPush.*` | NvMemFifoPushTest | complete (encoders, decoder, validator) |
| 9.1, 9.2 VRAM detection, heaps, VRAM and tag allocators | `NvMemFifoVram.*` | NvMemFifoVramTest | complete (B1-B10) |
| 7.2, 7.3, 9.3 PRAMIN layout and GARTs, 9.7 DMA objects, 9.4 NV50 instance block and engine records | `NvMemFifoObjects.*` | NvMemFifoObjectsTest | complete (D1-D7) |
| 9.8 RAMHT | `NvMemFifoRamht.*` | NvMemFifoObjectsTest (RAMHT part) | complete (D8) |
| 9.5 page-table formats, kinds, comptaglines, level geometry | `NvMemFifoPageFormat.*` | NvMemFifoPageFormatTest | complete (E1-E6) |
| 9.4-9.6, 7.5 address spaces (walker), NV50 BAR spaces | `NvMemFifoAddressSpace.*` | NvMemFifoAddressSpaceTest | complete (E7, F3) |
| 6.1, 6.2, 6.4, 9.4 instance PDB, TLB invalidate, PRAMIN window, BAR flushes | `NvMemFifoMmu.*` | NvMemFifoMmuTest | complete (E8, E9, F1, F2) |
| 5.2, 6.2, 7.1 steps 3-4 flush page, MMU set-up, VPR | `NvMemFifoFbSetup.*` | NvMemFifoFbSetupTest | complete (C1-C3) |
| 7.5, 7.6, 9.6 BAR set-up | `NvMemFifoBar.*` | NvMemFifoFbSetupTest (BAR part) | complete (F3 registers, F4) |
| 5.10 PTOP | `NvMemFifoTopology.*` | NvMemFifoTopologyTest | complete (G5) |
| 7.2-7.9 PFIFO init, GA100+ runlist blocks | `NvMemFifoFifoInit.*` | NvMemFifoFifoTest | complete (G1-G4, G6) |
| 10.6, 7.10 runlist entries and submit | `NvMemFifoRunlist.*` | NvMemFifoFifoTest (runlist part) | complete (H2, H3) |
| 10.2, 10.5, 10.7 RAMFC, channel life cycle, USERD, engine contexts | `NvMemFifoChannel.*` | NvMemFifoChannelTest | complete (H1, H4-H6) |
| 6.5, 10.9-10.11 rings, TOP_LEVEL_GET, progress value | `NvMemFifoRing.*` | NvMemFifoRingTest | complete (I5, I6) |
| 10.8, 10.9 fences | `NvMemFifoFence.*` | NvMemFifoFenceTest | complete (I7) |
| 14.3-14.5 fault decoding, info faults, NV50 VM trap read-out | `NvMemFifoFault.*` | NvMemFifoFaultTest | complete (J1) |
| 14.1-14.4 PFIFO interrupts NV04 to TU10x, pause/resume, NV40 context switch; 5.9 GA100+ runlist-block interrupt | `NvMemFifoInterrupt.*` | NvMemFifoInterruptTest | complete (J2-J4, J7) |
| 14.5 fault buffers (GV100, TU102, GP100), vectors, replay and cancel | `NvMemFifoFaultBuffer.*` | NvMemFifoFaultBufferTest | complete (J5) |
| 14.6 recovery: engine status, block/preempt/PBDMA idle/fault clear, the sequence, CTXSW timeouts | `NvMemFifoRecovery.*` | NvMemFifoRecoveryTest | complete (J6) |
| 17.1-17.5 uAPI: ioctls, structures, GETPARAM, CHANNEL_ALLOC, client, GEM_NEW/INFO/CPU_PREP, syncs, VM_BIND header, EXEC, SVM, ZCULL | `NvMemFifoUapi.*` | NvMemFifoUapiTest | complete (K1); SVM migration is a gap |
| 17.3 GEM_PUSHBUF | `NvMemFifoUapiPushbuf.*` | NvMemFifoUapiPushbufTest | complete (K1) |
| 17.4 VM_BIND operations | `NvMemFifoUapiVm.*` | NvMemFifoUapiVmTest | complete (K1) |
| 18 item 14, device models of PFIFO + MMU (GK104) and the DMA pusher (NV25) | `tests/FakeNvMemFifoGk104.hpp`, `tests/FakeNvMemFifoNv17.hpp` | NvMemFifoDeviceTest | complete (K2) |

The uAPI part is the rule book of nouveau's ioctls, not a DRM device: the Linux render node (integration request R2) copies each structure
in and out with `nvmf_uapi_load`/`nvmf_uapi_store`, keeps one `NvMemFifoUapiClient` (and on VM_BIND one `NvMemFifoUapiVm`) per DRM file,
and hands GEM objects, placement and the rings to the family unit through the interfaces `INvMemFifoUapiDevice`,
`INvMemFifoUapiPushbufBuffers` and `INvMemFifoUapiVmBuffers`.

The unit does not replace the existing `NVIDIA/Nvkm` code (gap list below): that code drives Kepler to Turing for the native display
path today, and stays as it is. This unit covers every generation from the document and is what the wave 2 family units build on.

### Gap list against the existing code (`NVIDIA/Nvkm`)

| Existing file | What it has | What the document has beyond it (done in this unit) |
|---|---|---|
| `NvFb` | Tesla-and-later VRAM sizing, GF100+ MMU set-up | NV04-NV4x and IGP sizing, MCP7x stolen memory and NISO pollers, rblock, per-FBP mixed-memory heaps, VRAM and tag allocators (B1-B10, done); every flush-page register, GM200+ debug buffers, HSMMU copies, VPR check (C1-C3, done) |
| `NvMmu` | NV50, GF100 and GP100 PTE/PDE encoders, one TLB path | full field set (sparse, peer, comptag, LPT marker, PCF), VER3 (E1-E4), kind validation (E5), level geometry (E6), every TLB invalidate path and trigger field (E9), the address-space walker of every format (E7), done |
| `NvFifo` | Kepler-Turing channels, PTOP (GK104 form), one push builder (INC only) | every header form and its decoder, GPFIFO entries, host methods (I1-I4, done); PTOP GA100 form (G5), PFIFO init of every generation (G1-G6), every runlist form and submit (H2, H3), every RAMFC (H1), channel life cycle and GA100 channel RAM (H4), both rings (I5, I6), done |
| `NvBar`, `NvInstmem` | GF100+ BAR binding, PRAMIN window (G84+) | NV04-NV4x direct PRAMIN, GH100 window, every BAR flush and the GH100 token flush (F1, F2, done); GF100+ BAR binding with NvBar2Halve and the TU102 registers (F4) and the NV50 BAR register sequence with the BAR1/BAR2 spaces (F3), done |
| `NvCe` | copy engine class choice | not part of this document |

The existing files are written against `nv::INvRegisters` and use `kernel::RawSpinLock` (`RawNvLock`), which cannot run in host tests;
this unit is written against `driver::IRegisterSpace` and uses neither.

## Never run on hardware

Nothing in this unit has run on an NVIDIA GPU. The register sequences are checked against `tests/RegisterModel.hpp` models set up as the
document describes the registers; the encoders against values worked out by hand from the document's field tables. The two device models
(`tests/FakeNvMemFifoGk104.hpp`, `tests/FakeNvMemFifoNv17.hpp`) execute what the unit produces (RAMFC, runlists, page tables, GPFIFO
entries, pushbuffers) as the document describes the hardware; they validate the unit against a second reading of the document, not against
hardware, and each lists the points the document leaves open as assumptions (when the PBDMA polls USERD, when the TOP_LEVEL_GET is written,
how an LPT entry without the marker is treated, when a PBDMA lets go of a dead channel, that a channel switch turns the DMA pusher on, ...). No QEMU machine
emulates an NVIDIA GPU. The kernel reaches the unit only through the wave 2 family units, which are not written yet.

## Open gaps

| Gap | Cause |
|---|---|
| Every value in the document | Nothing was run on hardware (document section 19, "Needs a hardware test" 8). |
| NV50 engine-context word 3 | `nvmf_nv50_engine_bind` writes the envytools form `(limit >> 32) << 24 \| (start >> 32)`, as the document recommends; nouveau's form differs in undefined bits (section 19 test 1). |
| GM20x 64 KiB compression, PTE bit 60 | `nvmf_comptagline` uses the physical-address bit-16 rule (nvgpu, GM107 hwref) as the document recommends; nouveau numbers by position (section 19 test 2). |
| GV100+ display DMA-object target | `nvmf_display_dma_object` uses the published v03 encoding (3 coherent, 2 non-coherent), not nouveau's (section 19 test 6). |
| GF119-GP10x display DMA object for system memory | No public source gives the target bits; `nvmf_display_dma_object` refuses non-VRAM, non-VM targets for these objects (section 19, "No public source"). |
| Which Fermi/Maxwell chips use which per-FBP sizing register set | The document names the GF100, GF108 and GM200 register sets but not the full chip assignment; resolved from nouveau's chip table (only GF108 = 0xc1 uses the GF108 set among Fermi, GK1xx and GM107 use it with the disabled-FBP mask at 0x021c14 from 0x117). Recorded here, not transcribed; needs a hardware check per chip. |
| NV50 compression tag per page | The document gives "first tag + (offset >> 16) x tags per 64 KiB"; nouveau advances the tag per page from the first one. `nvmf_comptagline` follows the document; the two agree for contiguous mappings starting at offset 0. |
| NV50 rblock ownership | `RangeAllocator::reserve` cannot be undone, so an rblock claimed by one bank-swizzle class stays with it until every allocation of heap 0 is released (both class pools are then reset). Correct (no class ever shares an rblock) but wasteful under fragmentation; integration request R1. |
| Pre-NV50 heaps | The VRAM allocator reserves no PRAMIN on NV04-NV4x: the caller reserves the instance-memory area of `nvmf_pramin_layout` itself (its size depends on the vertex-unit count read from PBUS). |
| NV48 RAM type | The document lists the NV40-class type register for "NV40-NV4x" without naming 0x48 separately; it is treated as NV40 class. |
| NV44 GART flush "limit" | 9.3 writes "limit - 4 KiB" to 0x100814 without defining limit; the unit reads it as the GART aperture size in bytes (so the value is the last page's offset), which matches the other NV44 GART fields. |
| RAMHT on G84-family chips | The document gives the NV50 context word for "NV50-G9x"; the unit applies it to every chip of the G84 generation (G84-GT21x, MCP7x/MCP89), which share the channel structure. |
| RAMHT hash for channels 16-31 | The hash XORs `channel << (bits - 4)`; with 9-bit NV40 tables that shifts channel bits past the table. The unit masks the hash to the table size (the bits above are dropped); the document is silent. |
| GV100-AD10x targeted TLB invalidate | The VA registers 0x100cb4/0x100ce8 are documented for the GF100-GV100 trigger only; the TU102+ path (0xb830xx) has no documented VA, PASID or size registers, so a targeted invalidate, USE_PASID and USE_SIZE are refused there. nouveau never issues a targeted invalidate. |
| NV50-AD10x PRAMIN window alignment | The hardware accepts any 64 KiB aligned base; `NvMemFifoPramin` keeps nouveau's 1 MiB alignment. |
| GV11B and other Tegra parts not in table 1.1 | Not described by the document: the chip table answers "unknown" for them. |
| NV1A/NV1F stolen memory | The size comes from the host bridge's PCI configuration, which the caller reads (the unit has no PCI access of its own) and passes in; `nvmf_host_bridge_stolen_bytes` decodes it (detection answers NeedHostBridge without it). |
| GA102+ physical layout above the size | The document says the layout comes from the VBIOS and GSP-RM; the VRAM part reports the size from 0x1183a4 and reserves the head and the 1 MiB VBIOS tail only. |
| GV100 doorbell token | Section 5.11 gives the token form for TU102 (channel [11:0], runlist [22:16]), GA100+ and GB100+ only; `nvmf_doorbell_token` answers "none" for GV100, whose USERMODE block it still reports at 0x810000. |
| NV50 double header direction | Section 10.3 calls tertiary opcode 3 a "double header" without saying whether the method advances; the unit treats it as non-increasing (envytools dma-pusher.rst: "long non-increasing methods"), which is also the only reading that fits counts above 2047 into the 0x0000-0x1ffc method space. Increasing runs above 2047 are split into ordinary headers. |
| GF100 kind fallback summaries | The summary lists in Tables section 1 omit the kinds whose fallback is 0xfe; `generate_tables.py` checks the summaries against the table with those pairs excluded. |
| vm_engine 0x08 | Tables section 2 lists 0x08 twice (PMSPPP and PMPEG, the same engine slot on different chips); the name lookup reports the first, PMSPPP. |
| NV40 RAMFC location for 0x44 | 7.3 lists "0x40-0x45 and 0x48" for the 0x2220-only form and "all others (NV44 class)" for the VRAM-end form; 0x44 is in both lists. The unit treats NV44-class chips (0x44, 0x46, 0x4a, 0x4c, 0x4e, 0x63, 0x67, 0x68) as the second form, so the middle form is 0x40-0x43, 0x45, 0x48 (0x47, 0x49 and 0x4b keep the 0x002230 form). |
| GB10x / GB20x flush page | 5.2 names GB100 (HSHUB0 pairs) and GB10B/GB202 (FBHUB0). The unit uses the HSHUB0 pairs for chipsets below 0x1b0 (GB10x) and FBHUB0 from 0x1b0 (GB20x); GB10B is not in table 1.1, so the chip table cannot name it. |
| GP10B and Tegra VPR | The VPR check reports "not present" for Tegra parts (the document describes the discrete registers only). AD10x is assumed to use the TU102+ register 0x1fa80c. |
| GV100+ runlist entry targets | 10.6 gives the 16-byte entry without target fields for USERD and the instance block, so they are assumed to be in VRAM; GV100+ runlists are built of TSGs only (a bare channel is refused, as the BAD_TSG code 5 implies), and the runqueue selector is limited to 0-1. |
| NV10/NV17 RAMFC PUT/GET | 10.5 says PUT and GET start at the pushbuffer start offset for NV04 and NV40; the unit does the same for NV10 and NV17. |
| NV04-NV4x channel stop | The context save clears only the saved bits of the PFIFO-wide registers 0x002044 (DMA_TIMESLICE [16:0]) and 0x002058 ([29:28]); every other saved register is channel state and is zeroed whole. |
| GA100+ preempt bits | The runlist preempt polls bit 21 and the TSG preempt bit 20 of the runlist block's +0x098; the PBDMA id is taken from +0x040 [7:0]; the non-stall vector of 7.9 step 6 is documented for CE only. |
| GA100+ engine-context slots | The RAMFC/instance-block offsets of the engine contexts are documented for GK104-TU10x; the unit uses the same table on GA100+. |
| GF100 privileged channels | GF100 has no HCE_PRIV_MODE field in RAMFC; a privileged channel is refused there. |
| GK104 PFIFO enable | 7.8 lists no 0x002200 write for GK104-TU10x; none is written. |
| NV04 ring wrap | 10.10 says to wait for GET to leave the skip area before PUT = 32 words; the unit waits only while GET reads exactly 32 words (the one position where PUT = GET would read as idle), pushing out pending words first, since values inside the skip area are ignored. |
| GPFIFO kick on GV100 | No doorbell token form is documented for GV100 (see above), so a GV100 kick is refused rather than leaving the PBDMA unnotified. |
| Blackwell cross-channel fence wait | 10.8 says the Blackwell classes (0xc96f/0xca6f) keep only ACQUIRE and RELEASE in SEM_EXECUTE. An equality acquire would hang once the slot moved past the value, so `nvmf_fence_sync` answers Unsupported there and the caller waits on the CPU. |
| Fence presence check | A fence read of all-ones is ambiguous (a real sequence or a device that fell off the bus); `NvMemFifoFenceReader` resolves it only when given BAR0 (`set_presence_check`, PMC_BOOT_0 all-ones). |
| GV100+ fence membar | 10.9 says "SYS_MEMBAR / MEMBAR" without saying when each; the channel chooses (`system_membar`, default SYS_MEMBAR, which orders the slot write for a CPU reading through a BAR or system memory). |
| NV50 VM trap sub-tables | The Tables companion gives sub-tables to two engines (PFIFO, BAR) and three clients (DISPATCH, CCACHE, PROP) without saying which field they name. `nvmf_nv50_decode_trap` reads an engine's sub-table as naming the client field and a client's as naming the subclient field (the value ranges fit only that way). |
| GP100 fault-unit access names | 14.4 gives GP100's 3-bit access field [18:16] but no names; the GV100 access list (Tables, gv100_fifo_mmu_fault_access) is used for it. |
| NV50-family CACHE_ERROR | 14.2 gives CACHE1 at 0x003800 (NV04-NV3x) and 0x090000 (NV4x) only, and the channel field of CACHE1_PUSH1 for NV04-NV4x; the NV50 family uses the NV4x location and the channel mask channels - 1 ([6:0]). |
| NV04-NV4x DMA_PUSHER resume | 14.2 writes "0x003228 = 0, 0x003220 = 1, acknowledge" after the NV50 recovery; the unit does the same after the NV04-NV4x skip (the pusher is otherwise left stopped). |
| NV50-family SEMAPHORE interrupt | Handled as on NV17-NV4x (0x00326c bit 0, CACHE1_GET + 4, PULL0); the document lists the bit for NV50 without its own recovery. NV04/NV10 have no semaphore state, so the bit is masked there as not understood. |
| CACHE1_GET + 4 | Written as the document says, without masking to the CACHE1 size; the hardware field wraps. |
| PBDMA METHOD0 recovery value | 14.4 quotes nouveau's 0x80600008; 5.8 shows that bit 21 is not a named field and that 0x80400008 (VALID \| FIRST \| NOP, nvgpu's value) is the documented form. The unit writes 0x80400008. |
| GF100-TU10x interrupt bits without a handler in 14.4 | FB_FLUSH (GF100 bit 24), PIO_ERROR, FB_FLUSH_TIMEOUT, LB_ERROR, the TU102 RUNLIST_IDLE/ACQUIRE family, MEMOP_TIMEOUT and TSG_PREEMPT_COMPLETE are acknowledged, reported by name and disabled in INTR_EN, as 14.1 says for bits that are not understood. GV100's bit 28 (no fault units) is treated the same. |
| Fault buffer: overflow and GETPTR_CORRUPTED clear | 14.5 says the overflow status is cleared by software "after consuming entries" and the hwref marks both bits write-1-to-clear in GET; the unit writes GET with those bits after the loop. With GETPTR_CORRUPTED (or a GET beyond the buffer) the entries between GET and PUT cannot be trusted, so GET restarts at PUT and nothing is handed over. |
| Fault buffer: SET_DEFAULT with ENABLE | The enable sequence ends with "set SIZE bit 31"; the unit clears bit 30 in that write so SET_DEFAULT (a trigger) is not issued a second time. |
| GP100 fault buffer | 14.5 gives the GP100 registers (0x002a70-0x002a80) but no GET/PUT status bits and no entry layout of its own; the unit reads GET/PUT as bare indices and the entries with the GV100 32-byte layout. No GP100 interrupt bit for the buffer is documented, so the caller polls it. |
| GV100-TU10x runlist preempt | 14.6 names 0x002638 (bit per runlist) without a completion rule; the unit polls the bit until it clears (2000 ms, as for 0x002634). A timeout is reported and recovery goes on to the engine reset. |
| GF100 recovery | GF100 has no documented PBDMA status or runlist fault-clear register, so steps 3 and 5's clear are skipped there; the engine status gives only busy, saving and the channel (bits 14 and 12 are unnamed, section 19), so a GF100 engine is reset when its loaded channel is a killed one. |
| GA100 recovery | The GA100 engine status names TSGs only, so killed channels without their TSG id select no engine there; the caller passes the TSG ids. No GA100 fault-clear register is in the document (5.9). |
| Forced-fault trigger clear | 14.6 says how to set 0x002a30 + 4e and how to recognise a forced fault, not how to clear it; the unit writes 0 after the engines were reset, then unmasks SCHED_ERROR. |
| NVIF ioctl (0x07) | 17.1 calls it nouveau's internal object interface and describes nothing of it. `nvmf_ioctl_decode` answers EINVAL. Mesa's gallium nouveau driver reaches the kernel through libdrm's NVIF calls and cannot run without it; NVK uses only GETPARAM, CHANNEL_ALLOC/FREE, GEM_*, VM_INIT, VM_BIND and EXEC, which are complete. |
| Deprecated ioctls | SETPARAM, GROBJ_ALLOC, NOTIFIEROBJ_ALLOC and GPUOBJ_FREE are "deprecated" in 17.1 with no behaviour given: answered EINVAL (NOTIFIEROBJ_ALLOC's 16-byte structure is kept in the table). |
| Ioctl structure sizes | `nvmf_ioctl_decode` accepts only the exact size of table 17.1. Linux's DRM core also accepts shorter and longer structures (zero-filled, truncated); that rule belongs to the DRM layer (R2), not to this document. |
| EXEC_PUSH_MAX before NV50 | ib_max / 2 - 1 with ib_max = 0 is negative; the unit answers 0. |
| GRAPH_UNITS | The format comes from the chip documents; the family unit supplies it through `INvMemFifoUapiDevice::graph_units`, and EINVAL is answered when it cannot. |
| VM_INIT | Refused with ENOSYS a second time and before NV50 (the document names ENOSYS only for "after a buffer or channel"). The VA space ends at 2^47 or at the chip's VA bits when fewer (NV50/GF100: 2^40). The kernel range's alignment and a zero size are not checked: the document gives only the overflow and end rules. |
| GEM_NEW rules not in 17.3 | Unknown domain bits, a domain with no placement bit (CPU, VRAM, GART), an alignment that is not 0 or a power of two, and tile_flags bits outside the generation's fields are refused with EINVAL. CPU-domain buffers count as system memory (4 KiB, host-capable pages). The alignment is at least the page size. |
| GEM_NEW on NV50 | A compression request that cannot be honoured (no tags, GART, buffer under 64 KiB, MCP7x) is refused, as 9.5.1 says for mappings; 17.3 states the fallback only for GF100+. NV50 16 KiB pages (GT215+) have no row in the page-size table of 9.5.1 and are never chosen. |
| Tegra compression | GK20A/GM20B big pages are "xxHC" (compressible system memory), but `nvmf_choose_kind` compresses VRAM mappings only, so compressed kinds fall back there. |
| GEM_INFO | `domain` is the buffer's current placement (the caller passes it); tile_flags carry NONCONTIG as well as the kind (and NV50 compression). |
| GEM_CPU_PREP flags | Bits other than NOWAIT and WRITE are ignored (old uAPI headers define a NOBLOCK bit 2 that the document does not mention). |
| Sync flags | Bits outside the type field [3:0] are refused; the syncobj handle is the DRM layer's to look up. |
| GEM_PUSHBUF and VM_BIND | A client that chose VM_BIND gets ENOSYS from GEM_PUSHBUF: the kernel cannot place buffers in a VA space userspace manages. |
| GEM_PUSHBUF checks not in 17.3 | A buffer listed twice, LOW and HIGH together, unknown relocation flags, a relocation word not inside its buffer, an empty, misaligned or out-of-buffer push, GPFIFO length bits above 23, and (JUMP form) a push shorter than 8 bytes are refused with EINVAL; placement into a domain the request did not allow is refused too. Errors before placement change nothing. |
| GEM_PUSHBUF relocations | HIGH takes the high word of address + data (the document's LOW wording applied to both). "Relocations into buffers whose presumed.valid is set are skipped" is read as the buffer whose address is used (bo_index). A relocation into a buffer the CPU cannot map answers ENOMEM. |
| GEM_PUSHBUF submission | CALL form: one CALL word per push; the user buffer's closing RETURN is the user's contract and not checked. JUMP form: JUMP + NOP per push, and the patch is decided by the word in the buffer (not the suffix0 field). Chipsets 0x25 up to the NV4x IGPs (0x63-0x68) use the CALL form. All words of one submission are reserved at once, so a full ring (EBUSY after 2000 ms) leaves the ring untouched. NV50/G84 GPFIFO entries have no NO_PREFETCH bit: the hint is dropped there. |
| EXEC | A zero-length push (which would be a GPFIFO control entry), a length or address that is not a multiple of 4, and a push crossing a 2^40 boundary are refused. On Volta and later pushes above 2^40 get SET_PB_SEGMENT_EXTENDED_BASE entries and the base is set back to 0 after the last push; before Volta such pushes are refused. |
| VM_BIND overlap | The document does not say what MAP over existing mappings does. `NvMemFifoUapiVm` replaces the covered part (as Linux's GPU VA manager does), re-mapping the parts that stay with the page size their alignment allows. A MAP with SPARSE that names a buffer is refused; UNMAP with SPARSE needs the exact region and takes the mappings inside out with it. |
| VM_BIND sparse granularity | Sparse regions are big-page aligned and at most 64 per space (`NvMemFifoAddressSpace` writes the sparse markers in big-page and directory entries); a 4 KiB-granular sparse op is refused with EINVAL, as is any sparse op on chips without sparse entries (before GM200). |
| VM_BIND failure | Every operation of a call is checked first; an operation failing at run time (ENOMEM) ends the call with the earlier ones done. Tables are allocated before anything is taken out, except for 2 MiB pages (no table below PD0) and on NV50, where a page size is chosen per PDE and the old pages must go first. |
| VM_BIND compression | A mapping of a compressed buffer keeps its tags when it starts on a tag-line boundary of the buffer (NV50 and VER2 64 KiB, GF100 the big page, GM20x 128 KiB); otherwise, and with pages below 64 KiB, the kind falls back to its uncompressed kind. |
| SVM_INIT / SVM_BIND | Headers and ranges are checked (`nvmf_uapi_check_svm_bind`); the migration itself needs the CPU page tables mirrored into the GPU's (replayable faults plus a memory-manager hook) that this kernel's memory manager does not have. The DRM layer answers ENOSYS, as nouveau does where SVM is not available. |
| GET_ZCULL_INFO | The structure only: the twelve values come from GSP-RM or the GR firmware (TuringAndLater unit). The field names follow the groups 17.5 lists. |
| The uAPI checked against the model only | The structures and codes are checked against the document's sizes and the Linux _IOC layout; no Mesa binary has issued these ioctls to the unit (no DRM device for NVIDIA exists yet, R2). |
| GA100+ PBDMA interrupt enable | GA100+ PBDMAs have enable set/clear registers (+0x170/+0x190) whose read value 5.8 does not give; 7.9 step 5 enables every bit on tree 0, so `nvmf_ga100_runlist_intr` reads INTR_0 / INTR_1 unmasked. The CHANNEL (+0x120), METHOD0/DATA0 (+0xc0/+0xc4) and context-valid (+0xac) offsets are assumed to be the GF100-TU10x ones at the GA100 PBDMA base. |
| GA100+ software methods | Bit 23 (DEVICE, the software method) is inside the GA100+ fatal mask 0xc6afe000. The handler still offers it to `software_method` first (as 14.4 does); only when nobody takes it is the PBDMA reported fatal. |
| GA100+ PBDMA bits for an absent PBDMA | A runlist INTR_0 PBDMA bit for a PBDMA_CONFIG slot that is not valid is acknowledged and reported in `status` only. |
| Concurrency model | The unit is a library: its stateful classes (address spaces, VRAM and tag allocators, RAMHT, rings, uAPI clients) belong to one family-unit device and are called under that unit's device lock; they hold no lock of their own. The one object shared with interrupt context, `NvMemFifoSoftwareFence`, is a single atomic word, exercised from two threads in NvMemFifoFenceTest (also run under TSan). The family units (wave 2) must serialize the rest. |
| SEMAPHORED on 0x826f | The G84 class has only OPERATION [2:0] (acquire, release, acquire >=); requests for acquire-switch, release WFI, 4-byte release or ACQUIRE_AND are refused rather than silently dropped. |

## Integration requests

### R2: a nouveau render node over the unit's uAPI rules
- File: `src/Process/LinuxRenderNode.hpp` and `src/Process/LinuxFiles.cpp` (the Linux render nodes)
- Change: a nouveau render node per NVIDIA GPU a wave 2 family unit drives (driver name "nouveau" for DRM_IOCTL_VERSION): decode each
  driver ioctl with `nvmf_ioctl_decode`, copy the structure in with `nvmf_uapi_load`, keep one `NvMemFifoUapiClient` (and after VM_INIT
  one `NvMemFifoUapiVm`) per open file, call the GETPARAM / CHANNEL_ALLOC / GEM / GEM_PUSHBUF / VM_BIND / EXEC functions of
  `NvMemFifoUapi*.hpp` with the family unit's `INvMemFifoUapiDevice`, `INvMemFifoUapiPushbufBuffers` and `INvMemFifoUapiVmBuffers`, copy
  the reply out with `nvmf_uapi_store`, and return the negated `NvMemFifoErrno`.
- Why: the unit has the rule book of nouveau's ioctls but no DRM device; Linux programs (NVK) reach the GPU only through a render node.
- Without it: the uAPI rules are complete and host-tested (NvMemFifoUapiTest, NvMemFifoUapiPushbufTest, NvMemFifoUapiVmTest) but no Linux
  program reaches them.

### R1: `RangeAllocator::unreserve`
- File: `src/Utility/RangeAllocator.hpp` (`RangeAllocator`)
- Change: add `[[nodiscard]] bool unreserve(uint64_t offset, uint64_t bytes)` (the inverse of `reserve`, returning the range to the free
  pool), or `allocate_at(offset, bytes)`.
- Why: the NV50 VRAM allocator could then hand an rblock back to the shared pool when its last allocation of one bank-swizzle class is
  released, instead of only when heap 0 is empty.
- Without it: correct (no rblock ever holds two classes, NvMemFifoVramTest's 3000-step run checks it) but wasteful under fragmentation.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo --test NvMemFifoPushTest
```

Tests (single-threaded except the software-fence part of NvMemFifoFenceTest, which uses two threads and was also built and run with
`-fsanitize=thread` in pass 7: passed, no reports; linked with `tests/KernelStubs.cpp`; shared helpers in `tests/FakeNvMemFifoCheck.hpp`).
On real hardware look first at the family unit's PFIFO init result (`NvMemFifoWait`), the PBDMA count and PTOP engines it reports, and
the fault names (`nvmf_*_name`) of the first MMU fault or PBDMA error:

- NvMemFifoTablesTest, NvMemFifoChipTest.
- NvMemFifoPushTest, with every truncated prefix and every single-bit flip of valid streams.
- NvMemFifoVramTest: every sizing rule on register models, the MCP77 poller write order, dead and unknown GPUs, the allocators with a
  3000-step random run checking that no rblock holds two bank-swizzle classes, allocation failure, tags.
- NvMemFifoPageFormatTest: hand-computed entries for every format, all 32 VER3 PCF values, random encode/decode round trips, refusals.
- NvMemFifoObjectsTest: PRAMIN layouts, the three GARTs and their register sequences with 2000 ms timeouts, every DMA-object form, the
  NV50 instance block, engine-context bind and unbind (with timeout), RAMHT hashing, probing, the search depth, remove and lookup.
- NvMemFifoMmuTest: the instance-block PDB with 64 subcontexts, every invalidate path with exact writes and timeouts, the trigger
  fields per generation, the PRAMIN window save and restore, BAR flushes including the GH100 token wrap, bind waits.

- NvMemFifoFbSetupTest: every flush-page form with exact writes and range refusals, the MMU set-up per generation (GF100, GM107,
  GM200, GP100 HSMMU copies), the debug-buffer words, the VPR states, the NV50 BAR sequence and DMA objects, GF100/TU102 BAR binds,
  halving, unbind, timeouts and refusals.
- NvMemFifoTopologyTest: GK104 and GA100 PTOP tables decoded field by field, every truncated prefix and every single-bit flip.
- NvMemFifoFifoTest: PFIFO init of NV04, NV17, the three NV40 RAMFC forms, NV50, GF100 (three and two PBDMAs), GK104, GM200, GV100,
  TU102 and the GA100 runlist block as exact write sequences, dead GPUs, the non-stall enable, every runlist entry form, TSG grouping,
  submits with pending polls and timeouts, the double buffer.
- NvMemFifoChannelTest: every RAMFC form (NV04 to GA100), bind/enable/disable/preempt/unbind of every generation with timeouts, the
  GA100 channel RAM commands, the NV04-NV4x context save, USERD locations and clearing, engine-context bind and unbind.
- NvMemFifoRingTest: the NV04 ring (skip area, free space with GET behind and ahead, wrap, waits that follow GET and time out, ignored
  GET values, a dead GPU), the GPFIFO ring (free entries, full ring, kicks with and without the TU102 doorbell, GV100 refusal, GP_GET
  garbage), TOP_LEVEL_GET and the progress value.
- NvMemFifoAddressSpaceTest: every format's tables walked from the root in GPU memory by an independent walker written from the
  document; hand-computed entries, page-size choice and aperture rules, overlaps and cut pages refused, LPT markers, sparse regions at
  every level, 2 MiB pages, NV50 contiguous blocks, PDE copies, per-PDE page sizes and shrunken tables, the NV50 BAR spaces, MCP7x
  stolen memory, out of table and host memory at every step, and 1500-step random map/unmap runs against a model on four chips.
- NvMemFifoFenceTest: every generation's fence and wait decoded back and compared with hand-computed words, the NV17-NV50 semaphore
  protocol, all-or-nothing appends, slot offsets, the readers on register models (wrap-around, timeouts, timestamp carries, a device
  gone), and the software fence written and read from two threads.

- NvMemFifoFaultTest: the NV50 trap in both field widths with sub-tables and the read-out sequence, GF100/GK104/GM107/GP100 fault-unit
  words, the GV100+ fault-buffer entry with every truncation and every single-bit flip, the GV100 and TU102 info faults, the TU102
  status word, all hand-computed.
- NvMemFifoInterruptTest: CACHE_ERROR (fence method, SET_OBJECT on a software object, unhandled), DMA_PUSHER on NV17 and the three NV50
  recoveries, SEMAPHORE, the G84 non-stall bit and GT215 NRHOST, the NV50 BAR fault with the VM trap, masked bits, a dead GPU, the
  pause with HASH_BUSY/HASH_FAILED and its timeout, resume, the NV40 engine-context switch; GF100-TU10x: fault units with BAR
  re-binds and the IFB touch, PBDMA software methods, fatal and non-fatal errors with the METHOD0 NOP, CTXNOTVALID, SCHED, BIND,
  CHSW, RUNLIST, ENGINE nibbles, the GK104 non-stall bit, TU102 CTXSW_TIMEOUT; the GA100 runlist-block interrupt (CTXSW record,
  preempt complete, BAD_TSG code, both PBDMAs with the GA100 fatal mask and CTXNOTVALID, tree 1, an absent PBDMA, an unknown bit masked
  on the tree, the retrigger, a dead GPU, refusals); all as exact write sequences.
- NvMemFifoFaultBufferTest: GV100/TU102 register placement, SET_DEFAULT sizing, the enable order (virtual and physical with aperture
  and VOL), disable, the TU102 vectors, processing with wrap, invalid entries, VALID cleared, OVERFLOW and GETPTR_CORRUPTED clears,
  GET or PUT outside the buffer and a sweep of every GET/PUT pair, a dead GPU; the GP100 buffer; replay and cancel invalidate words.
- NvMemFifoRecoveryTest: engine status words of GF100, GK104 and GA100 with the holds rule, runlist block/unblock/preempt/fault clear
  on four generations, PBDMA idle waits with the shared 2000 ms budget, the recovery sequence as exact write orders on GF100, GK104,
  GV100 and GA100 (engine resets chosen by status, a hung PBDMA, a failed reset, a failed commit, a bad channel, a bad engine), the
  forced faults, and the TU102 and GA100 timeout records (LOAD id shifted, partial acknowledgement).

- NvMemFifoUapiTest: every offered ioctl's request code hand-computed and every single-bit flip of it, structure copies with every
  truncated size, every GETPARAM parameter on a fake device, the CHANNEL_ALLOC engine selector and reply on NV04, NV10, NV40, NV50,
  GF100, GK104, the client rules, GEM_NEW on GF100, GP100, TU102, G84, MCP79, GK20A and NV40 (page sizes, kinds and fallbacks, every
  refusal), GEM_INFO, CPU_PREP, syncs, the VM_BIND header, EXEC on GP100, GV100 (extended base) and G84, SVM_BIND with every single-bit
  flip of its header and range.
- NvMemFifoUapiPushbufTest: the limits at and past their edge, every refusal before placement, presumed updates and relocation words,
  failing placement and unmappable buffers, GPFIFO entries into the GPFIFO ring (full ring, stuck GP_GET), the CALL form on NV40, the JUMP
  form on NV17 with the patched and the already-present return JUMP, the JUMP reach, a full DMA ring with nothing written, the suffixes.
- NvMemFifoUapiVmTest: every operation rule, the page-size choice, cuts and replacement with physical addresses kept, sparse regions,
  references (also after the handle is closed), table memory failing at every allocation of a cut and of a fresh map with nothing
  changed, and 600-step random MAP/UNMAP runs against a page-by-page model on GP100 (two seeds), GM200 and GF100.
- NvMemFifoDeviceTest (the device models): on the GK104 model PFIFO init with PTOP and the PBDMA probe, the BAR1 binding and the USERD
  array through BAR1 page tables the unit built, channels with RAMFC and USERD in VRAM (the model checks that RAMFC's USERD is the BAR1
  slot of 0x002254), NOP segments with GP_GET and TOP_LEVEL_GET, END_PB_SEGMENT, a NOP control entry, a 4-byte semaphore release, the
  long-release fence with its PTIMER time and the non-stall interrupt through `nvmf_gf100_pfifo_intr`, a cross-channel wait that only
  completes because the unit sets ACQUIRE_SWITCH (and the model's blocking acquire without it), a software method whose NOP replacement in
  METHOD0 lets the PBDMA go on, a stale TLB entry that translates until `nvmf_tlb_invalidate`, then the faulting release reported by
  fault unit HOST0 with the channel's instance and the address and recovered by `nvmf_recover_runlist` (GR reset because it held the
  channel, the other channel's queued work resumes), recovery with a PBDMA that never idles (2000 ms, reported), stuck runlist updates and
  preempts, a fatal PBDMA error (reserved SEC_OP) recovered without an engine reset, runlist add/remove with preempt and disable while work
  is queued and 200 random membership steps, an 8-entry GPFIFO ring wrapped 50 times and a stopped fetcher, a dead GPU; on the NV25 model
  PFIFO init, the DMA object and RAMFC, 1500 submissions wrapping the 4 KiB ring through its JUMP and skip area, CALL/RETURN, INVALID_CMD
  and RET_SUBR_INACTIVE recovered by `nvmf_nv04_pfifo_intr`, and a pusher that catches up only during the ring's wait. A mutation run
  (a RAMFC USERD one slot off) fails 437 checks, with the model naming the cause.

Pass 6 also fixed a duplicate definition: `kNvmfUserdReference` was defined in both `NvMemFifoChannel.hpp` and `NvMemFifoFence.hpp`, so
no file could include both; `NvMemFifoFence.hpp` now includes `NvMemFifoChannel.hpp` for it.

Last check output (pass 7):

```
compile x86_64: ok (23 sources, 0 warnings)
compile aarch64: ok (23 sources, 0 warnings)
compile riscv64: ok (23 sources, 0 warnings)
compile loongarch64: ok (23 sources, 46 warnings)
test NvMemFifoChipTest: passed
test NvMemFifoPushTest: passed
test NvMemFifoTablesTest: passed
test NvMemFifoVramTest: passed
test NvMemFifoPageFormatTest: passed
test NvMemFifoObjectsTest: passed
test NvMemFifoMmuTest: passed
test NvMemFifoFbSetupTest: passed
test NvMemFifoTopologyTest: passed
test NvMemFifoFifoTest: passed
test NvMemFifoChannelTest: passed
test NvMemFifoRingTest: passed
test NvMemFifoAddressSpaceTest: passed
test NvMemFifoFenceTest: passed
test NvMemFifoFaultTest: passed
test NvMemFifoInterruptTest: passed
test NvMemFifoFaultBufferTest: passed
test NvMemFifoRecoveryTest: passed
test NvMemFifoUapiTest: passed
test NvMemFifoUapiPushbufTest: passed
test NvMemFifoUapiVmTest: passed
test NvMemFifoDeviceTest: passed
driver-unit-check: NvMemFifo passed
```

The 46 loongarch64 warnings are the toolchain's "triple-implied ABI conflicts with provided target-abi 'lp64s'" note, printed
twice per source for every unit built for that architecture; the unit's own code has no warnings.
