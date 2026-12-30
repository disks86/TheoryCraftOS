# NVIDIA NV50 family (Tesla): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla` (manifest `Driver.unit`, name `Nv50`, namespace `hardware::nv_nv50`,
prefix `Nv50`) drives the fourteen chips of the NV50 family: G80, G84, G86, G92, G94, G96, G98, GT200, GT215, GT216, GT218, MCP77/78,
MCP79/7A and MCP89. It is written from [docs/Hardware/Nvidia/NV50Tesla.md](../../Nvidia/NV50Tesla.md) and its companions
(`NV50Tesla.Methods.md`, `.Formats.md`, `.Context.md`, `.PciIds.md`, `.Video.md`, `.Pcounter.md`). It is built for every architecture
(`arch: all`: the discrete chips are PCIe cards) and needs the MemoryAndFifo unit, which supplies VRAM detection, instance memory, the
BARs, the NV50 MMU and TLB flush, PFIFO, RAMHT, channels, fault decoding and the PFIFO interrupt. **It has never run on hardware**, and
there is no QEMU machine with an NV50-family GPU: everything is checked against register models written from the document.

State after implementation pass 4: the generated tables, the chip description and identification (A), PMC, PBUS, GPIO, PTIMER and the
top-level interrupt decode (B), the host side of PGRAPH (init with the context-program upload, the TLB flush with the idle wait, the
full PGRAPH interrupt handler) (F4, F5), the context program and context image generated from the Context companion (F1-F3), the
surface layout and VRAM row-block arithmetic (D5), PFB start-up (D1), instance memory with PRAMIN, BAR3 and BAR1 (D2), the channel VM
(D3), PFIFO, channels, engine contexts, the PFIFO pause, objects in RAMHT and the software class with its vblank release (E1-E5, G1)
are done and tested. Pass 4 added the PCI side of section 4 (BAR walk and sizing, command bits, MSI), the device (`Nv50Device`: the
bring-up of 7.1, stop and undo, the interrupt service of 14 with channel fault recovery, storm handling and PGRAPH reset), and the
driver instance with its registration (`register_nv50`, `register:` line in `Driver.unit`), all tested end to end against a board model
(`tests/FakeNv50Board.hpp`). Pass 5 added the VBIOS read and devinit through the VideoBios unit (C1, C2: a board that is not posted, and
every resume from suspend, runs the boot scripts, the private script, the IED output scripts and the GPIO reset), the clock read of every
clock tree (I1, with the GT215/MCP89 source-control read that I3 builds on), the 15.1 PLL search and the HWSQ byte code with the engine
reclock script (I2), and PTHERM with the fan (I5), wired into the device and the probe. Pass 6 (the last) added PMPEG and PCRYPT
(H1, H2), the falcon engines MSVLD, MSPDEC, MSPPP, SEC and CE0 through the Falcon unit (H4), the generated method and format tables
with their lookup (G2), and the pushbuffer writer with the copy engine's method stream (H5), all wired into the device's start, stop,
interrupt service, storm handling and object creation. The first pass after the review added the compression tag pool (D3b), the VP2
xtensa engines PVP and PBSP (H3), suspend and resume that keep the channels (I6: the instance heap saved and written back, the channels
stopped, kicked and started again, the PCI header saved with D3hot through the PM capability), the fall-back to polling when the
interrupt thread cannot be started, and the full-register temperature read of 15.4. The second pass after the review added the
rendering and compute method streams of 7.5 and 11 (G3a, `Nv50Graphics.hpp/.cpp`), checked by a PGRAPH model that runs them. The third pass after the review added the IB entry, the IB ring with its writer and the
indexed draw that reads the index buffer through its own IB entry (G3b1). The fourth pass after the review added the program state and the output linking from the ShaderIsa backend's metadata (G3b2). Wave 2 pass 4 added the upper interface (G4:
`Nv50GraphicsDevice`, a graphics::IGraphicsDevice on its own channel, offered by the driver instance as `graphics_device()` on x86-64,
RISC-V and LoongArch). Wave 2 pass 5 added PCOUNTER (K1: `Nv50Pcounter`, the signal tables generated from the Pcounter companion,
single, quad and record modes, wired into the device with the record target released before its channel is closed or faulted),
checked against a PCOUNTER model written from the companion. Wave 2 pass 6 added the GT215-family and MCP89 engine reclocking of 15.3
steps 1-7 (I3a: `Nv50ClockGt215`, tested by a register model and read back through the 15.3 clock read). Wave 2 run 3 added the
display (J1: `Nv50DisplayBios`, `Nv50Display` on the DisplayEvo unit, wired into the device's start, stop, interrupt service, GPIO
hot-plug, suspend and resume and offered by the driver instance as `display()`), the G80-GT200 memory reclock of 15.6 (I4a: `Nv50Ram`,
the HWSQ script run by the sequencer model) and the performance-level API that calls the engine and memory reclocks with the VBIOS
limits (I7: `Nv50Device::set_performance_level`). The review after run 3 added the PMU (I3b: `Nv50Pmu` on the Falcon unit's
`NvFalconLegacyPmu`, booted with the owner's microcode, PMC bit 18 in the service, I2C_ and MEMX INFO, stopped on a storm, held in reset
over suspend and stop). Still open as a gap: the GT215-family MEMX memory reclock script (I4b), whose step 10 the document does not give.

## Checklist

Derived from section 18 of the document and from every other section, in bring-up order. `[x]` = implemented and tested by a host
test, `[ ]` = not done yet, `[gap]` = cannot be done, with the cause under "Open gaps".

### A. Tables and identification (1.1, 1.2, 4, 5.1, 7.1, 16; PciIds companion; checklist 1)

- [x] A1 `generate_tables.py` writes `Nv50Tables.hpp`: the 14 chips of 1.1 (code name, marketing names, 3D class, GR/FIFO/FB variant),
      the 42 DATA_ERROR codes of 14.3, the 248 PCI device rows and the 16 envytools id ranges of `NV50Tesla.PciIds.md`
- [x] A2 per-chip description `nv50_describe_chip`: classes of every engine (1.1, 13.1), engine set, engines disabled by default (G92
      BSP, MCP89 CE0), PMC ENABLE bits per engine (5.1), TP stride/shift/slots, trap and MP block bases (5.4, 14.3), PGRAPH TLB idle
      wait (9.3, 16), zcull variant (7.4), PFB trap enable (7.2), FB fault mask (5.1), MSI support and re-arm method (4), HWSQ layout
      (15.2), GPIO line count, clock family, reclock default, clock divider register, thermal generation, fan tachometer, falcon caps,
      PCIe control and version-2 possibility (4), G80 PMPEG context-switch acknowledge
- [x] A3 identification sequence of 1.2 (`nv50_identify`): BOOT_1 endian switch for little- and big-endian CPUs with the read-back
      test, BOOT_0 chipset/revision, foreign (NotNv50) and unknown chipsets, dead device, crystal from the strap (7.7), `0x1540` TP/ROP/
      MP masks, `0x154c` fuses
- [x] A4 engines present after the unit fuses (7.1 step 4, `nv50_present_engines`)
- [x] A5 PCI id lookup (`nv50_pci_device`, binary search) and range lookup (`nv50_pci_range`); MSI rules (`nv50_msi_allowed`: MCP77/78,
      BR02 bridges, big-endian hosts) and the BAR0 mirror re-arm (`nv50_msi_rearm_through_mirror`)
- [x] A6 PCIe link (section 4): read speed and version, init (extended tags, `0x154c` bit 7), set speed with retrain, set version
- [x] A7 BAR mapping and the driver instance's probe (4, `Nv50Pci`): the BAR walk (BAR1 = first memory BAR after BAR0, BAR3 = first
      after BAR1, upper halves of 64-bit BARs skipped), sizing with decoding off (all-ones, read, value and command back), BAR0 of at
      least 16 MiB, unassigned or I/O BARs refused; BAR0 through `driver_register_space`, the PRAMIN window (BAR0 + 0x700000, 1 MiB)
      and BAR3 mapped through `IRegisterMapper`; memory decoding and bus mastering on, put back on stop; `IGpuProbe` (VRAM size)

### B. PMC, PBUS, PTIMER, interrupts (5.1, 5.2, 7.3, 7.7, 14.1, 14.5; checklist 3, 9)

- [x] B1 PMC init (`nv50_pmc_init`: ENABLE all, INTR_EN off, PBUS INTR clear and INTR_EN 0x00010008) and engine enable/reset through
      ENABLE with the read-back (`nv50_engine_enable`, `nv50_engine_reset`)
- [x] B2 PTIMER (7.7): ratio from the crystal by the documented reduction, init writes, high-low-high time read with an all-ones and a
      never-settles case, time load, alarm and its interrupt
- [x] B3 INTR_0 decode per generation (`nv50_intr_decode`: shared bits of G84/VP3/GT215, absent and fused-off engines unclaimed, FB
      fault mask), disarm (`0x140 = 0`, read back, read `0x100`) and re-arm with the MSI mirror
- [x] B4 PBUS interrupt (14.5): MMIO fault address/direction/data, the thermal alarm through `INv50ThermalAlarm` before the acknowledge,
      unknown enabled bits masked off in `0x1140`
- [x] B5 GPIO interrupt (14.5): both edges per line, the second register pair on G94+, per-line enable
- [x] B6 the interrupt service (`Nv50Device::interrupt` and the deferred pass, 14.1): the fast routine disarms (`0x140 = 0`, read
      back), reads `0x100`, returns false when not armed or nothing is pending on a shared line, and signals the deferred work; the pass
      runs PFB (D6), PFIFO through `nvmf_nv04_pfifo_intr` with `0x2500` saved, set to 0 and restored (14.2) and the GT215 non-stall
      bits, PGRAPH (F5, counted against the channel), PBUS, PTIMER and GPIO, counts unclaimed and stray bits, and re-arms (`0x140 = 1`,
      then the MSI re-arm through the BAR0 mirror `0x088068` or configuration byte `0x68`). Storm policy: a bit still pending after 16
      consecutive passes is handled by the unit that owns it: PGRAPH is reset (F6); an engine with PMC.ENABLE bits is held in reset and
      its bit masked; anything else (display, PMU, ...) makes the device stop arming and poll. All-ones INTR_0 = device lost, never
      re-armed. Without an MSI line the device polls (a 1 ms thread in the kernel, `poll()` on the host). The video engines' handlers
      are those of H1-H5 (and H3's xtensa engines); an engine that does not start keeps its bits unclaimed and is held in reset.

### C. VBIOS and devinit (2, 15.5, 16; checklist 2)

- [x] C1 read the VBIOS through the VideoBios unit (`Nv50Vbios`): PRAMIN, PROM, ACPI _ROM, PCI ROM and platform sources scored by
  `choose_shadow` (1 MiB scan), the chosen chain kept, BIT/BMP, version, init table, tokens, memory token, perf pointers, DCB with CCB,
  GPIO and connector tables, the PLL limits (VBIOS table or the VideoBios fall-back) and the thermal/fan configuration; refusals for no
  image, no directory, a dead device, allocation failure at every index, truncated and bit-flipped images
- [x] C2 run devinit scripts when the card is not posted (VideoBios interpreter), with the GT215/GT216/GT218 absent-partition write
      filter of section 16 (popcount of `0x1540` bits 23:16, eight ranges)
      (note for the next pass: the VideoBios unit's `NvVbiosScriptInterpreter` already applies this filter itself, see
      `NvVbiosScript.hpp` `partition_absent`; the work left is the wiring: shadow, BIT/init tables, `posted_state`,
      `run_boot_scripts`, `run_ied_post_scripts`, and a test with a built VBIOS image)

### D. PFB, memory and VM (7.2, 7.6, 9; checklist 4-7)

- [x] D1 PFB init (`nv50_fb_init`, 7.2): trap enable per chip (A2 value) first, the flush page (256-byte aligned, below 2^40, checked
      before any write), VRAM detection through `nvmf_detect_vram` (size, type, partitions, ranks, row block, the predicted size with
      nvkm's warn-only mismatch), IGP stolen range and the three NISO pollers; dead device, no memory, stolen range too small
- [x] D2 instance memory (`Nv50Instmem`, 6, 7.1 steps 9-10, 9.4): PRAMIN onto the heap (`0x1700`), a 1 MiB bootstrap area reached
      through PRAMIN, the BAR block with its page directory, BAR3 at VM 0x0100000000 with every table allocated up front and the heap
      mapped linearly (VRAM or the stolen aperture on IGPs), BAR1 at 0, the two DMA objects, the BAR registers, the write-path flush and
      the BAR TLB flush (client 6); after that every object comes from the rest of the heap through BAR3. BAR1 mappings with kinds and
      4 KiB / 64 KiB pages; the `INvMemFifoTableMemory` that the address spaces draw their tables from; undo of every step on failure
- [x] D3 channel VM (9.2, 9.3): a 40-bit `NvMemFifoAddressSpace` per channel joined to the channel's instance block (the page directory
      copy at 0x1400 / 0x200), `vm_map`/`vm_unmap` with kinds through MemoryAndFifo, then a TLB flush for every engine bound to the
      channel (PGRAPH with the idle wait of D4, the others by client id)
- [x] D3b the compression tag pool of 9.2 (`0x100320` = count - 1, MemoryAndFifo's `NvMemFifoTagAllocator`, none on the IGPs):
      `Nv50Device::allocate_comptags(bytes, mode)` (one cell per 64 KiB in SINGLE mode, two in DOUBLE), `release_comptags`; `map()` refuses
      a tagged request that is not VRAM, has no valid mode, or whose cells do not lie in one allocation of the pool; the PTE carries the
      tag and the mode (checked through the channel VM's translation for both modes)
- [x] D4 PGRAPH TLB flush with the idle wait (9.3): `0x400500` bit 0 off, wait for no busy 3-bit unit in `0x400380/4/8`, flush client 0
      through `nvmf_nv50_tlb_flush`, intake back on; MCP79/7A and G80 flush without the wait; timeout paths
- [x] D5 tiling math of 9.6 (`Nv50Tiling`): tile-mode fields and validity, Mesa's tile-mode choice (2D and 3D with the 0x20 cap and
      the depth-5 rule), tile, level and layer sizes, the block-linear byte offset (checked against the document's second z formula and
      for uniqueness over a whole level), linear allocations (next power of two of max(rows, 8)), video surfaces, MSAA factors; and the
      VRAM geometry of 7.2 step 5 (column/row/bank bits, row size, expected size with two ranks, row block x3) for D1
- [x] D6 PFB fault wiring (14.4): when the decode reports the FB fault, `nvmf_nv50_vm_trap` reads the trap through the
      `0x100c90`/`0x100c94` index pair and acknowledges it; the channel whose instance block matches is stopped (15.5 recovery: bit 31
      cleared, off the runlist, contexts kicked and freed, table entry 0) and refuses to start again until it is closed

### E. PFIFO and channels (10; checklist 8, 9)

- [x] E1 PFIFO init (`Nv50Fifo::start`, 10.2): two 4 KiB runlist buffers in instance memory, `nvmf_nv50_fifo_init` with the empty
      runlist from the second so the first commit writes the other (10.5 step 1); channel ids from MemoryAndFifo's range (1-126); the
      runlist of every started channel resubmitted on each start and close; runlist timeouts
- [x] E2 channel creation and destruction (`open_channel`, `start_channel`, `close_channel`, `kick`; 10.3, 10.4, 10.6): the 64 KiB
      instance block with the layout of the chip, the channel VM, RAMHT, the pushbuffer DMA object (VM target over 2^40), RAMFC for
      the IB ring, USERD cleared, the channel table entry bound and then started in two writes, the runlist; destruction off the runlist,
      contexts kicked, stopped then unbound, everything freed; IB_PUT kick
- [x] E3 engine context pointers (`attach_context`/`detach_context`, 10.8): zeroed 4 KiB-aligned image, six words at the engine's slot;
      detach through `nvmf_nv50_engine_unbind` (`0xb860` bit 0 on G80, `0x2520` bits 5:0 on G84+, `0x32fc` poll, restore, zero words),
      a timed-out kick reported but the context still freed
- [x] E4 PFIFO pause and resume (`pause`/`resume`, 10.10) in the unit (MemoryAndFifo's pause refuses NV50, see the gap list); every
      RAMHT change is made paused and followed by the BAR flush
- [x] E5 the software class (NVSW, 10.7) behind `INvMemFifoSoftwareObjects`: SET_OBJECT of a software handle, methods 0x018c (DMA
      object looked up in RAMHT), 0x0400, 0x0404, 0x0408 (head 0 or 1), `vblank_release(head)` with 0x1704, 0x1710, the BAR flush and
      the offset/value registers of G80 or G84+. Page flipping is the display's (J1).

### F. PGRAPH (5.4, 7.4, 8.1, 14.3; Context companion; checklist 10)

- [x] F1 ctxprog encoder (8.1, `Nv50CtxBuilder`): CTX with the LOAD_SR form above 15 registers, LOAD_SR, BRA (jump, branch on clear),
      WAIT, SET, the 0x006000nn control words, SET_CONTEXT_POINTER moves, forward-branch placeholders (bits 31:24 = 0xff) patched at
      their label, 512-word limit, operand range checks (20-bit LOAD_SR, 9-bit branch target, PGRAPH register range)
- [x] F2 generator from `NV50Tesla.Context.md`: `generate_ctxprog.py` translates every block of the listing into
      `Nv50CtxprogBlocks.hpp` (control words and flag numbers parsed from the 8.1 tables; flag states from the 8.1 flag meanings) and
      refuses any statement it does not know; `nv50_ctxprog_generate` per chip, unit mask (`0x1540`) and memory type (GDDR5 for
      `0x407d08`); transfer areas with the interleaved strands, area size = longest strand, 64-word alignment, image size with the
      0x400-word pad (16)
- [x] F3 initial context values (`nv50_ctxvals_fill`): DEF/D/X words into a zeroed image, bounds-checked, DEF checked against the run
      declared last
- [x] F4 PGRAPH init (7.4): DEBUG_3, the six unit trap resets, per-TP texture/PROP/MP trap resets for enabled TPs only, the four
      0xffffffff writes, `0x400500`, ctxprog upload with the 512-word and placeholder checks, context flag and pointer clears, the three
      zcull variants, the eight zcull regions
- [x] F5 PGRAPH interrupt (14.3): status, channel, subchannel, method, data, class; DATA_ERROR with names; every TRAP unit with its exact
      clearing writes (DISPATCH method and query faults, M2MF and STRMOUT unit resets, VFETCH, CCACHE, CLIPID, per-TP TEXTURE, MP with the
      per-MP execution errors, PROP with the fault address and CUDA access word); unknown TRAP bits acknowledged; the final acknowledge
      with the `0x400824` bit 31 clear
- [x] F6 PGRAPH reset and re-init (`Nv50Device::recover_graph`, 5.1, 7.4, 15.5): PMC.ENABLE pulse of PGRAPH's bits, F4 again with the
      context program, every open channel's PGRAPH context image rewritten with the initial values and flagged lost
      (`graph_context_lost`), write-path flush; run on a PGRAPH storm and when the TLB flush finds PGRAPH never idle (D4 timeout)

### G. Objects and the user-mode stack (7.5, 11; Methods and Formats companions; checklist 11, 12)

- [x] G1 object creation (`create_object`, `create_dma_object`, `destroy_object`, `lookup`; `nv50_class_info`): 0030, 502d, 5039,
      50c0/85c0 and the chip's 3D class with the 16-byte instance on engine 1; PMPEG and PCRYPT classes with an instance, the falcon and
      xtensa classes with the placeholder, each only when its engine is present; the software class 0x506e on engine 0; DMA objects in
      the object area after RAMHT; RAMHT collisions probe on (checked with the 10.7 hash)
- [x] G2 generated method and format tables from `NV50Tesla.Methods.md` and `NV50Tesla.Formats.md` (`generate_methods.py` writes
      `Nv50Methods.hpp`: common 18, 3D 1738, 2D 363, M2MF 27, compute 292 methods with every field and value, 197 format rows; the
      lookup `nv50_method_lookup` by class and chip with the common-method fallback, `Nv50MethodTable.hpp/.cpp`)
- [x] G3a the method streams of 7.5 and 11 (`Nv50Graphics.hpp/.cpp`, every method from the generated table, every value checked
      against its field, all or nothing on a full pushbuffer): the classes per chip (85c0 only on GT215/216/218); the scratch sizes of
      11.6; the initial state of 7.5 steps 1-14 on M2MF, 2D and 3D (TEX_MISC only on 8397+, VERTEX_ID_BASE only on 8297+, compression
      enables from the tag pool, slots 123-127, slot 127 as c[15], the runout zero vector written by the stream) and 11.9 steps 1-7 on
      compute; render targets and depth of 11.1 with the four DATA_ERROR rules (RT_TYPES_MISMATCH, RT_PITCH_WITH_ZETA,
      RT_PITCH_WITH_MSAA, RT_BPP128_WITH_MS8) and Mesa's ZETA_ARRAY_MODE bit-16 rule; viewports, scissors, clears, blending and depth
      (11.5); VP/GP/FP program state, the SIFC upload in 0x8000-byte chunks through the R8 destination (address rounded to 256 bytes,
      the rest as DST_X), program upload with CODE_CB_FLUSH, CB_DEF / CB_ADDR / CB_DATA and SET_PROGRAM_CB (11.2, 7.5 step 8); TIC entries
      for tiled (G80 and G84+ level rules, the filter-resolve view), pitch and buffer views, TSC entries, BIND_TIC / BIND_TSC, TIC/TSC
      flush with SERIALIZE and TEX_CACHE_CTL (11.3); vertex buffers, attributes, VERTEX_ARRAY_FLUSH, instanced draws, inline indexed draws
      in U8/U16/U32 with tails through U32 and primitive restart (11.4); 2D surfaces, scaled blits in 32.32, solid fills, M2MF rectangle
      copies in passes of 2047 lines (linear and tiled sides, the LINE_LENGTH_EXCEEDS_PITCH errors, tiled rows over 65536 bytes refused as
      the 2D engine's) and linear copies in 128 KiB passes (11.7); QUERY_GET words from their fields (every value of the 11.8 table
      reproduced), fences, long reports, stream-out offsets (GT200+), counters, conditional rendering; compute launches with the
      parameters, block, grid and one LAUNCH per z slice (11.9). Tested by `tests/Nv50GraphicsTest.cpp` against a PGRAPH model
- [x] G3b1 the IB side of submission (10.4) and indexed draws from the index buffer (11.4, second form) (`Nv50IbRing.hpp/.cpp`,
      `nv50_emit_draw_index_buffer`): the 8-byte IB entry (address bits 31:2 and 39:32, NOT_MAIN, the 21-bit length, no prefetch, bit 8
      written 0; misaligned, empty (IB_EMPTY), too long or 2^40-crossing entries refused) and its decode; the ring (nouveau's 1024
      entries, one kept empty so PUT never catches GET, GET only forward up to the published PUT, rewind of unpublished entries,
      publish with a full barrier and a read back of the last entry for write-combined BAR1); the writer that turns the pushbuffer
      words since the last flush into main-ring entries (cut at the length limit) and puts NOT_MAIN entries between them; the draw
      (U8_SETUP = (start & 3) << 30 | count, U16_SETUP = odd start << 31 | count, none for U32, a long non-increasing header to the
      element method, the IB entry at the word holding the first element, the setup back to 0; runs of at most 2^21 - 1 words, later
      runs word-aligned; the restart state and the bases as in the inline form; no-prefetch for GPU-written indices; all or nothing on
      the pushbuffer and the ring). Tested by `tests/Nv50IbRingTest.cpp` against a DMA-pusher model written from 10.4 (IB walk, MGET,
      IB_EMPTY, headers across segments) and a model of the element methods with SETUP, compared index for index with the inline form
- [x] G3b2 the VP/FP program state from the ShaderIsa NV50 backend's metadata and the output linking (`Nv50ShaderLink.hpp/.cpp`,
      `nv50_link_programs`, `nv50_emit_linked_programs`): VP_ATTR_EN from target words 26/27 (attribute 0 enabled when nothing is read),
      VP_GP_BUILTIN_ATTR_EN from word 28 (VERTEX_ID with DRAW_ARRAYS_ADD_START, INSTANCE_ID), VP_REG_ALLOC_RESULT from word 29 (at least
      1) apart from VP_RESULT_MAP_SIZE (the two were one field before), the temporaries from the register count, FP_RESULT_COUNT and
      FP_CONTROL from words 29/30, FP_INTERPOLANT_CTRL from words 26/27 with OFFSET 4; VP_RESULT_MAP with the four position slots, every
      FP input in v[] order fed by the VP output of its semantic or by (0, 0, 0, 1), and the point size after them with SEMANTIC_PTSZ;
      SEMANTIC_COLOR / CLIP / LAYER / PRIM_ID / VIEWPORT, GP off; the relocation flags from word 31. Refused: stages, fields, places
      outside the interface, overlaps, a flat input among the interpolated ones, o[] words above 0x3f, more than 68 slots, nesting deeper
      than the 64 stack entries, the front-face input, a missing PSIZE. Tested by `tests/Nv50ShaderLinkTest.cpp` slot by slot on hand-made
      metadata, on pairs compiled by the NV50 backend for G80, G84, GT200 and GT215, through the decoded method stream, and with a full
      pushbuffer at every size. The code upload with `nv50_relocate` belongs to G4's pipeline creation (it is the first call into
      ShaderIsa code and adds ShaderIsa to `needs`)
- [x] G4 the upper interface: `Nv50GraphicsDevice.hpp/.cpp`, a graphics::IGraphicsDevice (contract 4.3). It opens its own channel
      (10.3) with a ctxdma over the whole channel VM and the M2MF, 2D and 3D objects of the chip, maps the IB ring, the pushbuffer, the
      code buffer, the constant buffers, the TIC/TSC tables, the fence report, TLS and stack (sized by `nv50_scratch_sizes`) as snooped
      system pages, sends the initial state of 7.5 with c[1] of VP and FP bound to constant slot 123, and waits for its fence. 4 KiB
      mappings take the lower half of its VA range and 64 KiB ones the upper half, so a page directory entry (512 MiB, one page size,
      9.2) never mixes them. Buffers (vertex, index) are system memory written in place; images (B8G8R8A8 / R8G8B8A8 colour, D32Float
      depth; one level, layer and sample) are block-linear VRAM surfaces of kind 0x70 / 0x40 whose pixels go through a staging buffer and
      M2MF. Modules are TGSI compiled by `NvIsaNv50Backend`; a pipeline links the pair, places each program 0x40-aligned in its segment,
      relocates it with `nv_isa::nv50_relocate`, writes it into the code buffer and makes the next submit send CODE_CB_FLUSH. A submit
      replays the CommandRecorder list into Nv50Graphics streams: framebuffer, viewport (scale and translate computed with softfloat; no
      FP registers), scissor, clear, blend, depth, cull, colour mask, vertex attributes and buffers (Float1-4, per-instance divisors),
      push constants through CB_DATA, textures with fresh TIC/TSC entries and the flushes, draws, and indexed draws through
      `nv50_emit_draw_index_buffer`'s own IB entry. A full pushbuffer or IB ring is run to a fence and the command sent again. Every
      submit ends with a short QUERY fence in its own IB entry; a fence that does not come within `wait_us` or a faulted channel loses the
      device (every later call is refused). Present is a 2D blit into a linear BGRA surface the owner names (`set_present_surface`);
      suspend and resume copy each image to system memory and back. What the device does not offer (DeviceInfo: blend state,
      instancing, lines, address modes; one colour target, sixteen textures, fifteen varyings, eight vertex buffers) is refused, never
      ignored. Added to `Nv50Device`: `create_dma_object` and `ib_get` (USERD 0x88). Tested by `tests/Nv50GraphicsDeviceTest.cpp` on
      `tests/FakeNv50Gpu.hpp`, a PFIFO and PGRAPH model written from the document (IB entries fetched through the channel's page tables,
      the 10.4 decoder across entries, every method looked up in the generated table, query reports, CLEAR_BUFFERS into the block-linear
      target, M2MF tiled copies, 2D blits) on G80, G84, GT200 and GT215, see Tests

### H. Video and copy engines (8.2, 8.3, 13; Video companion; checklist 13)

- [x] H1 PMPEG (13.2): init with the busy wait, the 512-byte context with its two words, the interrupt with the bind acknowledge
      (`0xb308 = 0x100`) and the error count per channel; started and stopped by the device (`Nv50Media.hpp/.cpp`)
- [x] H2 PCRYPT (13.4): init, fini, the interrupt with the channel from 0x102188, QUERY as an event and every other bit as an error
- [x] H3 xtensa loading for VP2 PVP and PBSP (8.3, 13.3; `Nv50Xtensa.hpp/.cpp`): `nouveau/nv84_xuc00f` / `nv84_xuc103` from the owner's
      firmware source (at most 0x40000 bytes) into a 0x1000-aligned 0x40000-byte instance-memory buffer (rest zero, write path flushed),
      steps 2-7 word by word (0xd10/0xd08, CG 0x9c544/0x90044, INTR/INTR_EN 0x3f, region 12 = buffer physical VRAM, SCRATCH_H2X = BOOT_0,
      region 15 through DMA slot 15, INTR/INTR_EN again); the interrupt (CHANNEL_CUR, 0xd04/0xd0c, INTR acknowledged and read again,
      FIFO_CTRL ORed with 0x111 / 0x1111 once the microcode reports itself booted, also on a pass with INTR already clear), watchdog
      (engine hung), VM and limit faults counted against the channel; the 0x10000-byte zeroed context (10.8); stop (INTR_EN = 0,
      FIFO_CTRL = 0, buffer freed); an engine without its image, with one too large or without room is held in reset; storms drop it
- [x] H4 falcon loading for VP3/VP4, SEC and CE through the Falcon unit (8.2), their interrupts and contexts (`Nv50Falcon.hpp/.cpp`:
      the secret SEC boot-ROM wait, PIO uploads below version 3, the self-bootstrap DMA from a 256-aligned VRAM buffer, the start and
      the video interrupt routing; 13.5 interrupts with the SEC/CE dispatch error, QUERY, halt; 256-byte contexts; a missing image
      leaves the engine in reset; tested on G98 and GT215; the microcode itself is H6 and the SEC/CE gap below)
- [x] H5 copy engine methods (13.6): `Nv50PushBuffer` (the increasing, non-increasing and long non-increasing headers of 10.4,
      bounds-checked, all or nothing) and `nv50_ce_copy` (linear and tiled sides, remap with FORMAT and the constants, short and long
      queries, every field checked so the microcode never answers INVALID_BITFIELD), checked by running the stream through a model of
      class 85b5 written from 13.6 (`Nv50CopyEngine.hpp/.cpp`). In practice CE0 only runs with the owner's microcode (gap below)
- [gap] H6 the video microcode: NVIDIA's, not in linux-firmware (19)

### I. Power, clocks, thermal (15; checklist 15)

- [x] I1 clock read on G80-GT200 and MCP77/79 (15.1) (`nv50_clock_read`: the three reference-PLL variants, one- and two-stage PLLs,
  the 0xc040 rules, MCP77's post-dividers, cclk and vdec; also the GT215/MCP89 source controls of 15.3 for I3), `Nv50Device::clocks`
- [x] I2 PLL search and HWSQ scripts (15.2) for engine reclocking (`nv50_pll_search`, `Nv50HwsqScript` with every opcode form,
  `nv50_hwsq_run` per G80-G92 and G94+ layout with the 2 s timeout, `nv50_clock_plan`/`nv50_clock_script`/`nv50_clock_set` for core,
  shader, vdec and dom6 by steps 1-6 of 15.1; tested by a sequencer model written from 15.2)
- [x] I3a GT215 family and MCP89 engine reclocking (15.3 steps 1-7; `Nv50ClockGt215`): `nv50_gt215_divider` (the 27/100/108 MHz
      words, sdiv from the source's VCO with the "prefer slower" step, sdiv > 4 and the 6-bit field), `nv50_gt215_pll_search` (P from the
      VCO maximum, the M range from the input limits, nearest N, smallest error), `nv50_gt215_clock_plan` (core and shader by divider
      within -2 .. +3 MHz or by PLL with its input source set to the table reference by an exact divider, core_intm required and a
      divider when the core takes a PLL, display, vdec, host fixed 277 MHz or divider, fb_delay), `nv50_gt215_clock_program` (the halt
      and PFIFO pause of step 2 with each 2 s wait undone on timeout, fb_delay before a faster / after a slower core, core_intm first,
      the step 4 PLL and divider sequences with the lock-timeout recovery, display/vdec/host, the release of step 7). Tested
      (`Nv50ClockGt215Test`) by a register model and read back through I1's 15.3 read, on GT215 and MCP89. The PLL table entries
      (reference, limits) and core_intm come from the caller (the VideoBios unit's PLL and performance tables); nothing in the
      device calls it yet, as with I2 (nvkm reclocks only on request).
- [x] I3b the PMU (15.3 PMU steps 1-7, the message queues, the process table; `Nv50Pmu.hpp/.cpp` on the Falcon unit's
      `NvFalconLegacyPmu`): presence on GT215/GT216/GT218/MCP89 after the fuses, the boot with the owner's code and data images
      (`Nv50FalconFirmware::pmu_code`/`pmu_data`: nvkm's built-in microcode is neither in the document nor in linux-firmware, so the
      registration passes none and the PMU is then not touched), a failed boot masked and held in reset (0x022210 bit 0), the interrupt
      (PMC bit 18: messages drained and counted, the access fault, the MMIO trap), a storm stopping it, 15.3 "Stop" (0x10a014 = 0x60) plus
      the reset on stop and suspend, the boot again on resume; `Nv50Device::pmu_state`, `pmu_status`, `pmu_events`, `pmu_i2c_read8`,
      `pmu_i2c_write8`; MEMX INFO and the PMU handed to an `NvFalconMemx` script builder. Tested by Nv50PmuTest (the Falcon unit's falcon
      and PMU-firmware models, used read-only) and Nv50DeviceTest (GT216, MCP89, GT218 failure)
- [x] I4a memory reclocking on G80-GT200 (15.6 "G80 to GT200", `Nv50Ram.hpp/.cpp`): step 1 (`nv50_ram_plan`: the first perf entry
      with a memory clock at least the target, its RAM configuration for the board's ramcfg and the timing entry it names; T0-T8 by
      the 15.6 table for DDR2 and GDDR3 with the GT200 `u` and T6 forms and the "no CWL" rule, or the present words with CL, CWL and
      WR derived when there is no timing entry (`nv50_ram_timings`); the GDDR3 MR0 / MR1 codes with the low and high CL tables, ODT,
      RON, WR and DLL off (`nv50_gddr3_mode_registers`); the single-stage MPLL from the VBIOS limits of `0x4008` with the P bias; the
      vblank head of section 12, `nv50_ram_vblank_event`); steps 2-12 as one HWSQ script built from the registers' present values
      (`nv50_ram_script`: the vblank wait, display fetch and PFIFO freeze, FB pause, the ODT and FBVDDQ GPIO drives through the
      sequencer, precharge / refresh / self-refresh, the MPLL, MR1 then MR0 forced, the timings in the order T3, T1, T6, T7, T8, T0, T2,
      T4, T5, the step 9 rebuild of `0x100710`-`0x10071c`, `0x1005a0`/`0x1005a4`, the DLL reset, the resume and step 12); `nv50_ram_set`
      runs it with `nv50_hwsq_run`. Only GDDR3 (other types, the GT215 family and MCP7x/MCP89 are Unsupported). On G80-G92 the script
      (80 words) does not fit the 64-word sequencer and is refused before anything is written (Open gaps). Tested (`Nv50RamTest`) by the
      sequencer model on G94, G96 and GT200 with the registers read back, the length on all eight chips, and truncated and bit-flipped
      tables
- [gap] I4b memory reclocking on GT215, GT216, GT218 (15.6 MEMX): the script transport is there (I3b, `NvFalconMemx`), but step 10's
      rebuild of `0x100714`/`0x100718`/`0x10071c`/`0x111100` is given only as "per-bit rules in `ramgt215.c`; GT218 differs", and the
      version 0x10 memory-map and ramcfg byte layouts of steps 1, 3, 7, 10 and 12 are not spelled out (Open gaps)
- [x] I7 performance levels (`Nv50Device::performance_level_count`, `performance_level`, `set_performance_level`): the VBIOS perf
      entries (versions 0x20-0x3f fields, version 0x40 sub-entries with the GT215 domain indexes), the boot clocks read at the first
      start as the ceiling (no voltage control: a level above them is refused), the engine clocks through I2 (`nv50_clock_set` with the
      VBIOS limits of NVPLL `0x4028` and SPLL `0x4020`) on G80-GT200 or I3a (`nv50_gt215_clock_set` with the PLL table entries of
      `0x4200`/`0x4220` through `Nv50Vbios::gt215_pll_limits` and the core-intermediate domain) on the GT215 family and MCP89, then the
      memory clock through I4a (the ramcfg index from the strap and the BIT 'M' token, the timing table of BIT 'P', the GPIO table).
      Tested in Nv50DeviceTest on G94 (engine and memory, read back) and G84 (engine; memory refused for its 64 words), a stopped device
      and a VBIOS without levels
- [x] I5 thermal sensor (G80 with the VBIOS calibration, G84+ with the fuse `0x1a8` check, GT215) and alarms (`Nv50Therm`: thresholds
  and the hysteresis emulation through PBUS bit 16 on G84-GT200/MCP7x, software comparison on the GT215 family); fan PWM on lines
  4/9/16 with each PWM clock rule and the inversion, the tachometer; `Nv50Device::temperature` and the probe's
  `temperature_millicelsius`
- [x] I6 suspend and resume (15.5): `Nv50Device::suspend` (disarm, the interrupt thread ended, every running channel stopped and taken
  off the runlist, every engine context kicked so the engines save it, the six context words kept, the table entries unbound; the media
  engines stopped and held in reset, PTHERM off; the whole instance heap copied to system memory through BAR3, the BARs disabled; every
  channel call NotReady meanwhile) and `Nv50Device::resume` (the same chip identified, devinit with `force_post` from the VideoBios
  resume rule, PMC, PTIMER, PTHERM, PFB with the VRAM size checked, the bootstrap area back through PRAMIN, the BAR registers and the BAR
  TLB flush, the rest back through BAR3, PFIFO init and every channel that ran bound in two steps and on the runlist, PGRAPH with the
  context program, the media engines loaded again); the instance's PCI side (`nv50_pci_suspend`/`nv50_pci_resume`: the header saved,
  decoding and bus mastering off, D3hot through the PM capability, 200 us; D0 with the 10 ms recovery, the header written back from the
  top down, the command register last; the MSI programmed again and the device armed again). A suspend that cannot copy the heap stops
  the device; a resume that fails at any step (PCI or device) starts it from scratch. Tested on G80, G84, G94, GT215 and MCP79 with the
  heap overwritten during the sleep

### J-L. Display, performance counters, tests (12, 16, 18; checklist 14, 16, 17)

- [x] J1 display through the DisplayEvo unit (12): `Nv50DisplayBios` (the DisplayEvo BIOS interface from the VideoBios unit: DCB
      outputs with type 0xf skipped, CCB, GPIO, connector table with eDP and the hot-plug lines, IED 2.x scripts with the head and OR
      modifiers run by the VideoBios interpreter, VPLL limits of `0x614100`/`0x614900` with the fall-back, the LVDS strap from `0x101000`
      bits 27:24, the DP table, the DAC load), `Nv50Display` (EVO1 on NV50: the 64 KiB display instance block with its RAMHT and the
      SYNCBUF, VRAM, pitch and tiled framebuffer ctxdmas of the NV50 layout, the engine and core channel through DisplayEvo, the caps
      read, the boot state of the armed SORs and heads taken over, the scanout in VRAM mapped through BAR1 with a power-of-two fall-back
      down to 8 MiB, the output engine and display device, hot-plug from the GPIO edges); in `Nv50Device` the start after the media
      engines (only with 0x154c bit 2 and a VBIOS with outputs), PMC bit 26 in the decode and dispatch, the GPIO hot-plug edges handed
      over, the storm policy (bit 26 masked and the display stopped), stop, suspend (the display stopped, the device kept) and resume
      (started again behind the same `display_device()` pointer). The driver instance offers it as `display()`. Tested by
      Nv50DisplayBiosTest, Nv50DisplayTest (an EVO1 model, `tests/FakeNv50DisplayEngine.hpp`) and Nv50DeviceTest on G84 and GT215
- [x] K1 PCOUNTER (`NV50Tesla.Pcounter.md`): `generate_pcounter.py` writes `Nv50PcounterSignals.hpp` from the nine signal tables of
      section 7 (213 rows, 14 chip columns, `--` absent and `??` unknown kept apart); the domains and clocks of every chip (1: 5 on G80,
      7 on MCP77/79, 8 elsewhere), the signal lookup by name and occurrence, the trailer and its signals (3); the `_OP` words with the
      previous-cycle and G92 selections checked per input and chip, CTRL (4); `Nv50Pcounter`: init (every domain single and stopped,
      RECORD_CHAN and GCTRL cleared, stuck domains found from RECORD_STATUS), single mode (CTRL, sources, operations, SPEC_SRC tied to
      the always-0 signal, THRESHOLD, the initial CTR_PRE and CTR_STOP, PRE_OP last), quad mode (the start swap acknowledged to EMPTY,
      swap, collect with the OVERFLOW case), record mode (the shared channel and DMA target, the order of 5.3, the 4 GiB, 2^40 / 2^32
      and packet-size rules, progress, full, restart, a faulted domain stuck), GCTRL, USER_TRIGGER, SIG_STATUS, SRC_STATUS, the packet
      decoder; the device's `pcounter_*` calls under its lock, init at start and resume, shutdown at stop and suspend, and the record
      target released before its channel is closed or faulted (DMA PUSHER or MMU fault)
- [gap] L1 tests against Mesa's NV50 driver and nouveau on real hardware (18 item 17): no hardware

### M. Driver instance and registration

- [x] M1 `Nv50Registration.cpp`: `register_nv50` ("nv50-tesla", kind Gpu, priority 1) with sixteen PCI matches (vendor 0x10de,
      class 0x03, one masked pattern per id range of A1, a `static_assert` that each range is an aligned power-of-two block, checked
      for all 248 ids), the factory (refuses without allocator, time, PCI or a way to reach BAR0), `register:` line
- [x] M2 the driver instance (`Nv50Instance`) and the device (`Nv50Device`): start in the order of 7.1 (identify, posted test, PMC
      with the undriven engines held in reset, PTIMER, PFB, instance memory, PFIFO, PGRAPH), every step undone on failure (INTR_EN
      only written if the device was touched), stop, suspend and resume (I6), the ISR (B6), the channel API under the device lock.
      `enable_interrupts` reports failure: with a scheduler, a deferred-work thread that cannot be started falls back to the poll thread,
      and a poll thread that cannot be started either leaves the device unarmed with a status saying so (the registration then refuses
      the start); without a scheduler (early boot, host tests) the owner runs `poll()`. The display (J1) starts last, when enabled.
- [x] M3 the board model `tests/FakeNv50Board.hpp` (BAR0 with INTR_0 computed from the units, the PFB trap index pair, the VGA CRTC
      for the posted test, the PGRAPH reset through PMC.ENABLE, the VRAM windows, a PCI function with sizable BARs) and the end-to-end
      tests Nv50DeviceTest (every chip) and Nv50RegistrationTest (through `DriverHost::bind_pci`)

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1.1, 14.3 table, PciIds | `generate_tables.py`, `Nv50Tables.hpp` (generated) | Nv50ChipTest | complete |
| 1.1, 1.2, 4, 5.1, 7.1 step 4, 7.7 crystal | `Nv50Chip.hpp/.cpp` | Nv50ChipTest | complete against the register model |
| 5.1, 5.2, 7.3, 14.1, 14.5 | `Nv50Pmc.hpp/.cpp` | Nv50PmcTest | complete against the register model (the ISR that calls it is M2/B6) |
| 7.7 | `Nv50Timer.hpp/.cpp` | Nv50TimerTest | complete against the register model |
| 7.4, 9.3, 14.3 | `Nv50Gr.hpp/.cpp` | Nv50GrTest | complete against the register model |
| 8.1, Context companion | `generate_ctxprog.py`, `Nv50CtxprogBlocks.hpp` (generated), `Nv50Ctxprog.hpp/.cpp` | Nv50CtxprogTest | complete against the document (no reference program to compare with: see Open gaps) |
| 9.6, 7.2 step 5 (row block) | `Nv50Tiling.hpp/.cpp` | Nv50TilingTest | complete |
| 2, 15.5, 16 (devinit) | `Nv50Vbios.hpp/.cpp` (on the VideoBios unit) | Nv50VbiosTest (with `tests/FakeNv50VbiosImage.hpp`) | complete against an image built from the VideoBios formats |
| 7.2 | `Nv50Fb.hpp/.cpp` | Nv50FbTest | complete against the register model |
| 6, 7.1 steps 9-10, 9.4 | `Nv50Instmem.hpp/.cpp` | Nv50InstmemTest (with `tests/FakeNv50Vram.hpp`) | complete against the VRAM model |
| 9.2, 9.3, 10, 7.5 objects | `Nv50Fifo.hpp/.cpp` | Nv50FifoTest | complete against the register and VRAM models |
| 9.2 tags | `Nv50Device.hpp/.cpp` (on MemoryAndFifo's tag allocator) | Nv50DeviceTest | D3b complete |
| 4 (PCI) | `Nv50Pci.hpp/.cpp` | Nv50PciTest | complete against a configuration-space model |
| 7.1, 14, 15.5 recovery, suspend and resume | `Nv50Device.hpp/.cpp`, `Nv50Instmem` (heap save), `Nv50Fifo` (channel suspend), `Nv50Pci` (header, D3hot) | Nv50DeviceTest (with `tests/FakeNv50Board.hpp`), Nv50PciTest, Nv50RegistrationTest | complete against the board model; C1, C2, I5, H1-H4 and J1 in the start; I2, I3a and I4a behind `set_performance_level` (I7) |
| Methods, Formats | `generate_methods.py`, `Nv50Methods.hpp` (generated), `Nv50MethodTable.hpp/.cpp` | Nv50MethodTableTest | G2 complete |
| 7.5, 11 (method streams) | `Nv50Graphics.hpp/.cpp` | Nv50GraphicsTest | G3a complete against a PGRAPH model written from the document |
| 10.4 IB entries and ring, 11.4 indices from the index buffer | `Nv50IbRing.hpp/.cpp`, `Nv50Graphics.hpp/.cpp` (`nv50_emit_draw_index_buffer`) | Nv50IbRingTest | G3b1 complete against a DMA-pusher and element model written from the document |
| 11.2 program state and linkage | `Nv50ShaderLink.hpp/.cpp` (on the ShaderIsa NV50 backend's metadata words) | Nv50ShaderLinkTest | G3b2 complete against the backend's real output and the decoded stream |
| 4.3 device | `Nv50GraphicsDevice.hpp/.cpp` (empty on AArch64, R8), `Nv50Registration.cpp` (`graphics_device()`) | Nv50GraphicsDeviceTest (with `tests/FakeNv50Gpu.hpp`) | G4 complete against the PFIFO / PGRAPH model; never run on hardware |
| 13.2, 13.4 | `Nv50Media.hpp/.cpp` | Nv50MediaTest, Nv50DeviceTest | complete against the register model |
| 8.2, 13.5 | `Nv50Falcon.hpp/.cpp` (on the Falcon unit) | Nv50DeviceTest | complete against the register model; microcode not available |
| 10.4 headers, 13.6 | `Nv50CopyEngine.hpp/.cpp` | Nv50CopyEngineTest | complete against a class model written from 13.6 |
| 8.3, 13.3 | `Nv50Xtensa.hpp/.cpp` | Nv50DeviceTest | H3 complete against the register model; microcode not available (H6) |
| 15.1, 15.3 clock read | `Nv50Clock.hpp/.cpp` | Nv50ClockTest | I1 and I2 complete against the register model |
| 15.2 | `Nv50Hwsq.hpp/.cpp` | Nv50ClockTest (with `tests/FakeNv50Hwsq.hpp`) | complete against a sequencer model written from 15.2 |
| 15.4 | `Nv50Therm.hpp/.cpp` | Nv50ThermTest, Nv50DeviceTest | complete against the register model |
| 15.3 engine reclock | `Nv50ClockGt215.hpp/.cpp` | Nv50ClockGt215Test | I3a complete against a clock-tree register model, read back through I1 |
| 15.6 G80-GT200 | `Nv50Ram.hpp/.cpp` (on the VideoBios perf, ramcfg, timing and GPIO tables) | Nv50RamTest (with `tests/FakeNv50Hwsq.hpp`), Nv50DeviceTest | I4a complete against the sequencer model |
| 15.3 PMU | `Nv50Pmu.hpp/.cpp` (on the Falcon unit's `NvFalconLegacyPmu`), `Nv50Device` | Nv50PmuTest (with the Falcon unit's `tests/FakeNvFalcon.hpp` and `tests/FakeNvFalconPmu.hpp`, read-only), Nv50DeviceTest | I3b complete against the falcon and PMU-firmware models; the microcode is the owner's |
| 15.6 MEMX (GT215 family) | not started | | I4b gap (step 10 and the version 0x10 table layouts are not in the document) |
| Pcounter companion | `generate_pcounter.py`, `Nv50PcounterSignals.hpp` (generated), `Nv50Pcounter.hpp/.cpp`, `Nv50Device` (`pcounter_*`) | Nv50PcounterTest (with `tests/FakeNv50Pcounter.hpp`), Nv50DeviceTest | K1 complete against a PCOUNTER model written from the companion |
| 12 | `Nv50DisplayBios.hpp/.cpp`, `Nv50Display.hpp/.cpp` (on the DisplayEvo and VideoBios units), `Nv50Device`, `Nv50Registration.cpp` (`display()`, BAR1) | Nv50DisplayBiosTest (with `tests/FakeNv50DisplayVbios.hpp`), Nv50DisplayTest (with `tests/FakeNv50DisplayEngine.hpp`), Nv50DeviceTest | J1 complete against an EVO1 model written from section 12 |
| Registration, driver instance | `Nv50Registration.cpp` | Nv50RegistrationTest | complete against the board model |
| Concurrency (the device mutex, the poll thread, the fast routine) | `Nv50Device.hpp/.cpp` | Nv50ThreadTest (real threads, also run under TSan) | complete against the board model |
| Test helpers | `tests/FakeNv50Check.hpp` (CHECK, report, chip by number), `tests/FakeNv50Vram.hpp` (VRAM, PRAMIN and BAR3 windows, an MMU walk written from 9.2), `tests/RegisterModel.hpp`, `tests/FakeDriverTime.hpp`, `tests/DmaArena.hpp` | all | complete |

Structural decisions:

- MemoryAndFifo owns everything that is the same across NVIDIA generations (memory, BARs, MMU, PFIFO, channels, fault names); this unit
  only adds what is NV50-specific and calls it. PGRAPH's TLB flush, for example, is the idle wait here around `nvmf_nv50_tlb_flush`.
- `Nv50Instmem`, `Nv50Fifo` are not synchronized: the device that owns them calls them under its device lock, the PFIFO handler included
  (it runs in deferred work, never in the fast routine). `vblank_release` polls the BAR flush and therefore runs in a thread.
- Interrupt handling is split into one function per unit that reads, decodes into a report structure and acknowledges; the device's
  deferred pass (B6) only dispatches and applies the recovery and storm policy. The fast routine touches only `0x140`/`0x100` and
  atomics; everything else runs under the device mutex in deferred work (or a polling thread), never in the interrupt.
- Media engines without microcode (falcons and xtensa engines whose images the owner lacks) are held in reset by PMC.ENABLE so that they
  cannot raise interrupts nobody handles. PMPEG, PCRYPT and every falcon or xtensa engine that starts are taken out of reset in the
  start, after PGRAPH; an engine
  that fails its init goes back into reset unless an active engine shares its bits (GT215 PMPEG and MSPPP). A storm on a shared bit
  drops every engine behind it. Every handler returns false when its unit had nothing pending and then writes nothing.

## Never run on hardware

No NV50-family card is available, and QEMU has no NVIDIA device model, so everything above is checked only against register models
built from the same document. The registration (M1) exists; the kernel reaches the unit through PCI enumeration once the integrator
adds `register_nv50` to the generated unit list (integration request R6).

## Open gaps

| Gap | Cause |
|---|---|
| 3D device (G4) | The model executes the streams' state, clears, copies, blits and fences but not the shader programs or the rasterizer: a draw is checked by its methods, not by its pixels. Not documented, taken from Mesa's conventions and recorded here: COLOR_MASK has one 4-bit field per channel with value 1 for "written"; with SCREEN_Y_CONTROL 0 the interface's counter-clockwise front face is sent as FRONT_FACE_CW; a viewport's z maps clip-space 0..1 (scale max - min, translate min). Refused rather than guessed: per-instance step rate 0 (whether a divisor of 0 means "every instance reads the first element" is not in the document), the GL translator's TGSI conventions (`tgsi_gl`), sampler comparison constants, anisotropy, unnormalized coordinates and custom border colours, depth read-back, stencil, multisampling, more than one colour target, layered and mipmapped targets, queries, compute and stream output. The images' VRAM in the driver instance starts above the first 64 MiB (a quarter of a smaller board), left to the firmware's scanout framebuffer whose real extent is not known to the unit (R9). |
| I4a facts taken from nvkm | 15.6 does not give these bit by bit; they were taken from nvkm `ramnv50.c`, `rammap.c` and `gddr3.c` (reference checked for these facts only): (1) the step 9 rebuild of `0x100710`-`0x10071c`: start from the present values with `0x100710` bit 8, `0x100714` bits 31:28 and 5, `0x100718` bit 8 and `0x10071c` bit 8 cleared; up to G96 clear `0x100710` bits 6:5, 3:1 and `0x100714` bit 8, then set `0x100710` 0x60 unless ramcfg 3/0x08, `0x100714` bit 8 unless FBVDDQ, `0x100710` 0x0e with ramcfg 4/0x04; after G96 clear `0x100710` bit 0 and set it unless 3/0x08; on all chips `0x10071c` bit 8 = 3/0x01, `0x100710` bit 8 = 3/0x02, `0x100714` bit 5 = not 3/0x08, `0x100714` bits 30:28 = 4/0x04, `0x100718` bit 8 = 4/0x20; written as masked writes in the order 714, 71c, 718, 710; (2) the perf 0x3x ramcfg byte meanings the VideoBios unit decodes (timing index at byte 1 with 0xff = none, byte 3 bit 2 DLL off, bit 4 RON (as value 2), bit 7 FBVDDQ); (3) the GPIO drive inside the script: the line's nibble in `0xe104`/`0xe108`/`0xe280`/`0xe284`, its bit 3 inverting the sense, log[1] bit 0 the polarity, (state \| 2) into bits 1:0, then 20 us, nothing written when the line already has that drive; FBVDDQ is driven to the inverse of the ramcfg bit; (4) without a timing entry, ODT is MR1's present field and WR = (T1 bits 31:24) - 1 - CWL. "Write MR1 again" in step 9 is a masked write, which emits nothing after step 8's forced write. |
| I4a on G80-G92 | The 15.6 script is 80 words with the GPIO drives (83 with G92's `0x100da0`), and 15.2 gives the G80-G92 sequencer 64 words, so the memory reclock is refused there (`ScriptTooLong`) before anything is written; G94-GT200 hold it in their 128 words. Whether nvkm splits the script or the G80-G92 buffer is larger than 15.2 says needs a hardware check. |
| I4a VBIOS forms | Only perf tables 0x30-0x3f carry the RAM configuration sub-entries the VideoBios unit reads (`read_perf_ramcfg`); boards with a 0x25-0x2f perf table (step 1 of 15.6 allows them) are refused with Unsupported until the VideoBios unit reads their form (integration request R10). The ramcfg index is the VideoBios unit's rule (BIT 'M' strap translation or the strap bits). |
| I7 voltage | The document describes no core-voltage control for the family, so `set_performance_level` refuses a level with any clock above the boot clocks (the boot voltage carries them); the perf entry's voltage id is reported, not applied. MCP77/79 have a clock read but no reclock sequence in 15.1 (engine result Unsupported); the memory of the IGPs is system memory. Levels are not reapplied after resume (the boot clocks come back with devinit). |
| J1 display | Checked against an EVO1 model written from section 12 (core channel, caps, UPDATE, the armed state), not a card. The registration's board model maps no BAR1, so under Nv50RegistrationTest the display stops at the scanout step and the GPU runs without it (`display_status()` says why). The scanout takes the first 1 MiB-aligned block at the start of the first VRAM heap, at most a quarter of VRAM and 64 MiB, below the instance heap, where the firmware framebuffer already is (R9). Only the core channel: no overlay or cursor channels, no page flipping. Hot-plug comes from the GPIO edges of the hot-plug lines; AUX/DP training needs a link provider from the owner (`display_links`), and none is given by the registration. |
| Devinit only as good as the VideoBios unit | The boot scripts, the IED output scripts and the GPIO reset run through the VideoBios interpreter; they were checked against images built from the VideoBios formats (`tests/FakeNv50VbiosImage.hpp`), never a real NV50 VBIOS. A board that is not posted and has no readable image fails at step "post" with "devinit: board not posted and no VBIOS image". |
| PCI expansion ROM | The registration does not map the PCI ROM BAR; the PCI ROM and platform sources are offered only when the owner passes them in `Nv50DeviceConfig::vbios`. PRAMIN and PROM, read through BAR0, are always tried. |
| Suspend and resume | 15.5 step 1: the display is stopped before the heap copy and started again on resume (its scanout contents are not saved: the display device redraws). Step 2 is the owner's: the owner's own VRAM buffers (only the instance heap is this unit's) must be saved before `suspend()`. The heap copy is the whole heap (16-32 MiB of system memory while asleep), since the heap allocator does not list its allocations. The D3hot to D0 wait is the PCI power-management 10 ms (the document gives only the 200 us after entering D3hot). The MSI is programmed again on resume. A failed copy stops the device and a failed resume starts it from scratch: the channels are then lost (the owner sees `failed_step()`). Never tried on hardware. |
| Xtensa engines | 8.3 step 2's `0xd10`/`0xd08` words and the step-8 status words `0xd04`/`0xd0c` are undocumented and written / compared as the document gives them. Region 12's LIMIT is the buffer size (0x40000 >> 8), the "size" of step 5. CHANNEL_CUR is taken as an instance address >> 12 (bits 29:0), the form of the other engines' channel registers (10.8); the document does not give its format, so a fault is only counted against a channel when that reading matches an instance block. An image that cannot be read for lack of memory is reported as NoFirmware (the firmware source does not tell the two apart). No microcode (H6): the boot path was checked only against the register model. |
| Compression tag count | 0x100320 reads count - 1 with 0 meaning no tags (5.5 table, MemoryAndFifo); 9.2's "0x100320 + 1 cells" is read with that exception. Tags are neither cleared on allocation nor saved over a suspend (the document describes no tag clear on NV50); compressed contents across a sleep are the owner's to re-create. |
| Reference PLL at 0xe810 | The G80 dom6 reference PLL (`0xe810/0xe814`) is taken to run from the crystal; the document does not name its input. |
| Shader at least twice the core | `nv50_clock_plan` refuses a shader clock below twice the core clock on every chip (15.1 states the rule without a chip list). |
| MCP77 post-divider 0 | A post-divider field of 0 reads as a stopped PLL (0 kHz), since 15.1 step 6 turns a PLL off that way. |
| GT215 host clock | 0xc040 host selections 2 and 3 on the GT215 family read as the fixed 277 MHz output; a bypassed e8xx PLL reads as its reference. |
| GT215 thermal alarms | The unit polls the GT215 family as mainline does (15.4); the PMC bit 19 interrupt route is not used (it needs a hardware test). The fifth threshold `0x20418` is never programmed. |
| Fan duty policy | The unit sets and reads the PWM duty and counts the tachometer; choosing a duty from the temperature (the VideoBios trip-point and linear helpers) is left to the owner, which calls `set_fan_percent`. |
| MSI on host tests and non-x86 | The MSI address is built for x86 only (`0xfee00000 \| APIC id << 12`); on the other architectures, under KernelStubs (core id ~0) and on MCP77/78, BR02 bridges and big-endian hosts (A5), the device polls every 1 ms instead. INTx is not used: no host numbers it (DriverArchitecture). |
| MSI re-arm byte | Configuration byte `0x68` is written as a dword read-modify-write (the bus has 32-bit accesses only); the other three bytes are written back unchanged. |
| Channel fault recovery | 15.5 names stop, runlist removal and context kick; the unit also detaches and frees the channel's engine contexts and leaves the channel faulted (start and attach refused) until the owner closes it. A PGRAPH trap or DATA_ERROR only counts against the channel (`graph_errors`), since PGRAPH recovers by its own acknowledge; only a storm resets PGRAPH. |
| Storm threshold | 16 consecutive passes with a bit still pending is the unit's choice (the document gives no number). |
| Temperature | `IGpuProbe::temperature_millicelsius` returns -1 on a board without a usable sensor (G80 without calibration, G84+ without fuse 0x1a8 = 1). On G84+ the whole of `0x20400` is the temperature (15.4); a value above INT32_MAX is reported as no sensor. |
| PTE runs (9.2) | The document says every PTE of a contiguous run is identical (the first page's address); MemoryAndFifo writes each page's own address into the later PTEs of a run. Both resolve the same way if the MMU reads only the run's first PTE, which is what the VRAM model does; if the MMU reads the PTE it lands on and adds the position, MemoryAndFifo's form would double the offset. Needs a hardware check or a MemoryAndFifo change (integration request R2). |
| Channel bind and unbind | 10.3 binds with RAMFC >> 12 / >> 8 and then sets bit 31, and stops by clearing bit 31 before writing 0. MemoryAndFifo's `nvmf_channel_bind` writes both in one write and `nvmf_channel_unbind` writes only 0, so the unit writes the document's two-step sequences itself. |
| PFIFO pause on NV50 | `nvmf_nv04_fifo_pause`/`_resume` refuse NV50 (pre-GPFIFO only); the unit implements 10.10 itself (integration request R1). |
| PFIFO interrupt (14.2) on NV50 | `nvmf_nv04_pfifo_intr` does not save and restore `0x2500` on NV50, does not check `0x3250` bit 8 before calling the software objects, and passes the raw data of methods 0x180-0x1fc; the unit's `method()` looks the handle up in RAMHT itself, so the wiring (B6) needs only the save/restore around the call. |
| BAR set-up order | `nvmf_nv50_bar_setup` writes the remap words first and then the BAR registers, and flushes the write path but not the BAR TLB; the unit adds the client-6 TLB flush after it (9.4 step 8). `nvmf_nv50_bar_spaces` does not pass the stolen base, so the unit builds the BAR spaces itself. |
| PRAMIN and BAR3 stores | Objects are written byte by byte (MemoryAndFifo's `nvmf_store32`) through the PRAMIN and BAR3 views; whether the windows need 32-bit accesses, and the big-endian byte swap of the BAR3 aperture, were never tried on hardware. |
| IGP page tables | On MCP7x the page tables and the PDEs say "VRAM" (they live in the stolen range the GPU sees as VRAM), while the PTEs that map the heap use aperture 3 plus the stolen base (9.1, 9.2). Decided from 9.1's "everything else treats it as VRAM"; needs an IGP check. |
| Pushbuffer DMA class | 10.3 step 2 does not name the class of the pushbuffer DMA object; the unit uses DMA_FROM_MEMORY (0x0002), the pushbuffer being read only, as nouveau does (reference checked for this fact only). |
| USERD before the channel table | 10.3 lists USERD initialisation (step 5) after the bind and start (step 4); the unit clears USERD first, so PFIFO never sees a stale PUT once the channel can be scheduled. |
| NVSW class number and 0x1704 | The document names the software class only as nvkm's "NVSW"; the unit registers 0x506e, the number nouveau's ABI 16 accepts (reference checked for this fact only). The vblank release leaves 0x1704 pointing at the channel, as nvkm does; anything else that uses 0x1704/0x1710 must set them itself. |
| BAR1 page sizes | A PDE has one page size (9.2) and BAR1 (up to 4 GiB) spans few PDEs, so a BAR1 mapping with 4 KiB pages is refused while 64 KiB pages are mapped in the same 512 MiB slot (and the other way round). |
| PMPEG context words | 10.8 says "word 0x70 = 0x00801ec1, word 0x7c = 0x0000037c" of a 512-byte image without saying whether 0x70 and 0x7c are byte offsets or word indices; the unit writes them at byte offsets 0x70 and 0x7c, as nvkm's `mpeg/nv50.c` does (reference checked for this fact only). |
| PMPEG interrupts carry no channel | 13.2 gives PMPEG's status, type, method and data but no channel register; the unit counts PMPEG errors in the device statistics (`mpeg_errors`, with the last report in `last_mpeg_interrupt`) and not against a channel. |
| GT215 MSPPP and PMPEG reset bits | MSPPP shares PMC.ENABLE `0x00400002` with PMPEG on GT215: an MSPPP without microcode stays out of reset (stopped, interrupts masked) while PMPEG runs, and a storm on bit 0 drops both. |
| SEC and CE microcode | SEC (G98, MCP77/79) and CE0 (GT215 family) run nvkm's built-in microcode, which is neither in linux-firmware nor in the document, and there is no falcon assembler in the tree. The owner passes the images in `Nv50DeviceConfig::falcons` (`sec_code`/`sec_data`, `ce_code`/`ce_data`); the registration passes none, so on a real system SEC and CE0 stay in reset (state `NoFirmware`) and the H5 copy stream has no engine to run on. |
| Falcon video images | MSVLD, MSPDEC and MSPPP take `nouveau/nvXX_fucYYY` (self-bootstrap) or the `d`/`c` pair through the firmware service; none is in linux-firmware (H6), so they stay in reset too unless the user supplies them. |
| GP_RESULT_MAP overlap | The Methods companion gives `GP_RESULT_MAP` 33 elements from 0x1800, whose last lands on `POLYGON_OFFSET_CLAMP` (0x187c); the generator keeps 32 elements (envytools' rnndb has the same overlap, reference checked for this fact only). Which of the two the hardware decodes at 0x187c needs a hardware check. |
| Copy engine model | The copy stream was checked by a class model written from 13.6 (fields, INVALID_BITFIELD, the linear copy, remap and queries); the tiled address arithmetic in the model is not run (9.6 is checked by Nv50TilingTest). No real CE microcode ran the stream. |
| Ctxprog compared with nothing but the document | The program and image are checked word by word against hand encodings of the 8.1 table, with a reader of the program written from 8.1 alone (where each saved register lands), and for every chip with six unit masks; no captured program of a real driver or card was available to compare against. |
| Ctxprog flag states | The listing names states (BUSY, PENDING, SET, ...); their bit values come from the meanings of the 8.1 flag table (STATUS 1 = idle, NEWCTX 1 = done, XFER 1 = busy, SWAP_DIRECTION 1 = save, STATE 1 = running). The resulting `wait NEWCTX, BUSY` = `0x0050004a` and `bra STATUS, BUSY` = branch on clear agree with the two encodings 8.1 spells out. |
| Transfer-area size | The listing never updates `size` explicitly; the unit takes the companion's rule "8 x max_strand_length" literally and keeps the longest strand of the area on every X line. |
| H6 video microcode | NVIDIA's microcode is not in linux-firmware and no source lists the per-chip files (document section 19). The unit will return the engine as absent with the missing image's name. |
| L1 hardware tests | No hardware with an NV50-family GPU; no QEMU model. |
| I3b PMU microcode | 15.3 boots the PMU with nvkm's built-in microcode (`pmu/fuc/*.fuc`), which the document does not contain and linux-firmware does not ship; the tree has no falcon assembler to build it. The unit boots whatever images the owner passes in `Nv50FalconFirmware::pmu_code`/`pmu_data`; the registration passes none, so on a real system the PMU is left as the firmware left it (not touched) and `pmu_state()` is NoFirmware. Checked only against the Falcon unit's models of the falcon and of that firmware's protocol. |
| I4b MEMX script | 15.6 gives steps 1-12 of the GT215 reclock but step 10 only as "per-bit rules in `ramgt215.c`; GT218 differs", and the bytes of the version 0x10 memory-map / ramcfg entries that steps 1, 3, 7, 10 and 12 test are named by flag but not by layout. Building the script from guessed bits could leave the memory controller misprogrammed, so the GT215 family's memory result stays Unsupported. Needs the document extended (and the VideoBios unit to read the version 0x10 tables). |
| PCOUNTER only checked against its own model | The model (`tests/FakeNv50Pcounter.hpp`) is written from the same companion as the unit; no card, capture or reference driver programs PCOUNTER on this family (the companion says neither nvkm nor Mesa does). Cross-domain EVENT and FLAG are modelled as the previous cycle's value (CONTINUOUS import); the PULSE import, the unknown CTRL bits 16 and 30 and SPEC_SRC's second input (bits 15:8, written 0) are not modelled. |
| PCOUNTER decisions | The companion leaves these open; the unit decided: (1) a PRE_OP write swaps in quad mode on G80 as well (5.2 says so without a chip list; the register table says "G84+", but G80 has no other way to swap, having no SWAP input); (2) RECORD_DMA takes the DMA object's offset in the instance block >> 4 (16 bits wide, the form of every other engine's DMA object reference), and RECORD_CHAN bits 29:0 the instance address >> 12 (as the other channel registers, 10.8); (3) a recording domain stops by CTRL back to SINGLE, and the target is unbound by RECORD_CHAN = 0 (VALID clear) once no domain records (the companion gives no stop sequence); (4) MCP89 has eight domains with the memory clock at 4 (it has the memory-clock column; section 1 lists only G84-GT218 and MCP7x); (5) the G96 entry `r28` of PVP2.CG_IFACE_DISABLE is reported as unknown rather than 0x28; the memory-clock row `PCOUNTER,USER` is read as PCOUNTER.USER; (6) QUAD_STATE 2 (undefined) is reported as no response; after an OVERFLOW both sets are acknowledged, since only the later is readable; (7) a stuck domain (RECORD_STATUS bit 0) is never sent FAULT_CLEAR, so a new driver instance still sees it stuck: the companion says only a GPU reset recovers it, and this unit has no GPU reset that reaches PCOUNTER (it has no PMC.ENABLE bit). The counters do not survive suspend (they are stopped and every domain is single mode after resume). |
| GT215 PMPEG and `0x1540` bit 30 | The document lists bit 30 as "video engines present" without naming PMPEG on GT215 explicitly; the unit drops PMPEG with the other video engines when the bit is clear. Decided from the document's wording; needs a hardware check on a GT215 with fused video. |
| GT215 INTR_0 bit 0 | Bit 0 is shared by PMPEG and MSPPP on GT215; the decode reports both units and each handler checks its own status. |
| PGRAPH TLB idle timeout | The document does not say what to do when PGRAPH never idles; the unit restores method intake, skips the flush (a flush of a busy PGRAPH can hang the chip, 9.3) and returns `Timeout`. |
| MP execution errors | The unit visits every enabled MP of a TP whose MP trap status has bit 16, 17 or 26 set, and keeps at most 64 error records per interrupt (16 TPs x 4 MPs); every MP is still cleared. |
| Texture and PROP detail words | Logged into the report, not decoded beyond the PROP fault address and CUDA access word: no source decodes them (document 19). |
| loongarch64 compiler notes | The cross toolchain prints "triple-implied ABI conflicts with provided target-abi 'lp64s'" twice per source (62 for the 31 sources); this is the toolchain's note, not from this unit's code, and it cannot be changed inside the unit (the flags come from the build's `build-loongarch64` configuration). |
| IB no-prefetch bit on NV50 | 10.4 records that envytools' two sources disagree on whether bit 31 of IB word 1 is NO_PREFETCH or the top of SIZE before GF100. The unit keeps lengths below 2^21 words, so bit 31 is only ever the flag, and sets it only for indices the GPU wrote (`gpu_written`), as nvkm does for no-prefetch submissions. Which reading the hardware uses needs a hardware check. |
| SETUP OFFSET unit | 11.4 gives U8_SETUP's offset as `start & 3` and U16_SETUP's as `odd start << 31` in the 2-bit OFFSET field (Methods companion), which the unit and its element model read as bytes skipped in the first word. Never run on hardware. |
| IB ring ownership | The ring and the writer have no lock: one submitter (the channel's owner) uses them; the device publishes IB_PUT through `Nv50Device::kick`. The IB_GET to pass to `update_get` is read from USERD 0x88 by the owner. |
| Not measured | No performance measurement: nothing runs on hardware. |
| G3a choices the document leaves open | RT_TYPES_MISMATCH is taken as linear and tiled colour targets mixed (11.1 says only "the same type"). The runout zero vector sits in the last 16 bytes of slot 127 (7.5 step 8 says "near the end"). Unused render-target slots are not written (RT_CONTROL's count limits them). The query buffer is taken 16-byte aligned for long reports and 4-byte for short ones; constant buffers and the code buffer 256-byte aligned, TIC/TSC tables 32-byte aligned, pitch textures' pitch 32-byte aligned (none stated). BIND_TSC's TSC field is 9 bits, so only the first 512 of the 2048 TSC entries can be bound (Methods companion). PGRAPH's own compute limits behind DATA_ERROR 0x27-0x2e (shared memory, registers, warps) and the 2D format compatibility behind ENG2D_FORMAT_MISMATCH are not given by the document and are not checked; only the method fields are. The 2D engine's DST_ADDRESS alignment follows Mesa's 256-byte rule (11.7). Pitch and buffer TIC entries carry BORDER_SOURCE = COLOR like tiled ones. Floating-point state is passed as IEEE bit patterns (no float arithmetic in the unit). |
| Linkage layout | The document gives the fields of VP_RESULT_MAP, FP_INTERPOLANT_CTRL and the SEMANTIC_* methods but not how they fit together. The unit reads them as Mesa's NV50 driver does (reference checked for these facts only): map byte j feeds interpolant slot j; slots 0-3 are always the four position components, of which UMASK picks the v[] words; OFFSET is the slot of the first other input (4: no clip distances, no back colours); COUNT is the other inputs' words without the position (the backend's word 27); map bytes 0x40 and 0x41 read 0.0 and 1.0 (w of an input no output feeds); SEMANTIC_PTSZ names the point-size slot; with no vertex input the hardware draws nothing, so attribute 0 is enabled. Never run on hardware. |
| Linkage limits of the parsed TGSI | The parsed form has no clip distances, back-face colours, layer, viewport or primitive id, so SEMANTIC_CLIP has CLIP_NUM 0, SEMANTIC_COLOR has FFC0_ID = BFC0_ID (no two-sided lighting) and COLR_NR 0 (no vertex colour clamp), and the others are 0. The NV50 backend refuses a fragment program that reads FACE (and the linker refuses such metadata), so gl_FrontFacing has no path yet: an integration request for ShaderIsa (R7). VERTEXID is set with DRAW_ARRAYS_ADD_START, gallium's definition (it counts from the draw's first vertex). |
| Storm with no poll thread | When a storm switches the device to polling and no poll thread can be started (with a scheduler), the device stays unarmed and its status says "interrupt service stopped"; the owner has to call `poll()` or restart it. |

## Integration requests

Nothing outside the unit folder, its tests (`tests/Nv50*`, `tests/FakeNv50*`) and this file was changed. The unit builds and passes
without any of these: R1-R5 are worked around inside the unit (each named under Open gaps), R6 is the wiring into the kernel, R7 a ShaderIsa extension, R8 and R9 shared-layer changes the 3D device works around (AArch64, the boot scanout range), R10 a VideoBios extension the memory reclock refuses without.

### R1: MemoryAndFifo pause and resume for the NV50 generations
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.hpp/.cpp (`nvmf_nv04_fifo_pause`, `nvmf_nv04_fifo_resume`)
- Change: accept `NvMemFifoGeneration::Nv50` and `::G84` and run the 10.10 sequence of NV50Tesla.md: `0x2500 = 0`; clear `0x3250` bit 0;
  poll `0x3250` bit 12 clear (2 s); if bit 4 is set write `0x2100 = 1`; `0x3258 = 0`. Resume: set `0x3250` bit 0, `0x2500 = 1`.
- Why: both functions refuse NV50 today (pre-GPFIFO only), so the unit carries its own copy of the sequence (`Nv50Fifo::pause`/`resume`).
- Without it: everything works through the unit's copy; Nv50FifoTest checks it write by write, with its timeout and the hash-failed acknowledge.

### R2: MemoryAndFifo NV50 PTE runs
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.cpp (the NV50 PTE writer)
- Change: in a contiguous run (9.2 of NV50Tesla.md, "every PTE of a run is identical"), write the first page's address into every PTE
  of the run instead of each page's own address; or record in MemoryAndFifo's status why the per-page form is equivalent.
- Why: if the MMU reads the PTE it lands on and adds the position inside the run, the per-page form doubles the offset.
- Without it: the VRAM model reads only the first PTE of a run, so Nv50InstmemTest and Nv50FifoTest pass either way; hardware unverified.

### R3: MemoryAndFifo BAR spaces with the stolen base, and the BAR TLB flush
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp/.cpp (`nvmf_nv50_bar_spaces`),
  NvMemFifoBar.cpp (`nvmf_nv50_bar_setup`)
- Change: give `nvmf_nv50_bar_spaces` a `uint64_t stolen_base` parameter used for the heap PTEs on MCP7x (aperture 3 plus the stolen
  base, 9.1/9.2); end `nvmf_nv50_bar_setup` with the client-6 TLB flush (`0x100c80 = (6 << 16) | 1`, poll bit 0, 9.4 step 8).
- Why: the unit builds the BAR spaces itself and adds the flush after the call.
- Without it: works through the unit's own code; Nv50InstmemTest covers the MCP77 stolen aperture and the flush.

### R4: MemoryAndFifo two-step channel bind and unbind on NV50
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp/.cpp (`nvmf_channel_bind`, `nvmf_channel_unbind`)
- Change: on NV50/G84 write `0x2600 + id*4` = RAMFC >> 12 (G80) or >> 8 (G84+) first and then set bit 31 in a second write; unbind by
  clearing bit 31 first and then writing 0 (10.3).
- Why: today both happen in one write and unbind writes only 0.
- Without it: the unit writes the two-step sequences itself; Nv50FifoTest checks the order.

### R5: MemoryAndFifo PFIFO interrupt on NV50
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.cpp (`nvmf_nv04_pfifo_intr`)
- Change: on NV50/G84 save `0x2500`, write 0, and restore it after the CACHE_ERROR handling (14.2); check `0x3250` bit 8 before handing a
  method to `INvMemFifoSoftwareObjects`.
- Why: the device does the save and restore around the call itself; the bit-8 check is missing.
- Without it: the save/restore works through the device (Nv50DeviceTest checks it); a CACHE_ERROR without bit 8 still reaches the software
  object, which refuses methods of subchannels it does not own.

### R6: Register the unit
- File: src/Hardware/Driver/Units.list (through `scripts/driver-unit-integrate.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla --apply`)
- Change: add the unit, so that `hardware::nv_nv50::register_nv50` (the `register:` line of `Driver.unit`) is called at boot and its sources
  and tests are built.
- Why: PCI enumeration offers NV50-family functions to the unit only once it is registered.
- Without it: nothing in the kernel reaches the unit; Nv50RegistrationTest binds it through `DriverHost::bind_pci` on the host.

### R7: ShaderIsa NV50 front-face input
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Backend.cpp (the fragment interface and the FACE input)
- Change: read TGSI FACE in NV50 fragment programs from the hardware's front-face source instead of refusing it ("a pixel input system
  value"), and report it in ShaderMetadata as a system value with no v[] place (location kNoLocation), so the linker need not feed it.
- Why: gl_FrontFacing / two-sided programs have no path on NV50; the document (NV50Tesla.md 11.2) gives no front-face mechanism, so the
  ShaderIsa document has to supply it.
- Without it: such programs are refused with ShaderError::Unsupported (the device leaves them to the CPU renderer); `nv50_link_programs`
  also refuses FACE metadata with Unsupported.

### R8: IGraphicsDevice on the AArch64 kernel
- File: src/Graphics/Graphics3D/IGraphicsDevice.hpp and CommandRecorder.hpp (the float members and parameters)
- Change: make the interface compile under `-mgeneral-regs-only` (float members carried as bit patterns, or the AArch64 kernel built with
  FP registers saved for kernel threads).
- Why: the AArch64 kernel cannot compile a function that takes or returns a float; the interface has many.
- Without it: `Nv50GraphicsDevice.hpp/.cpp` are empty on AArch64 and the instance offers no `graphics_device()` there (as MaliUtgard).

### R9: The scanout range of the boot framebuffer
- File: src/Hardware/Driver/DriverRegistry.hpp (DriverServices) or the display unit
- Change: give a GPU unit the VRAM range the firmware's framebuffer scans out (from the GOP base address minus BAR1, and its size).
- Why: the 3D device must not place images where the boot display still reads.
- Without it: `Nv50Registration.cpp` leaves the first 64 MiB of VRAM (a quarter on smaller boards) untouched, which covers a 4K display
  at 32 bpp, and takes the images' VRAM from above it.

### R10: VideoBios RAM configuration of perf tables 0x25-0x2f
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.cpp (`read_perf_ramcfg`)
- Change: read the RAM configuration (timing index and flags) of perf entries of versions 0x25-0x2f, which 15.6 step 1 accepts.
- Why: the G80-GT200 memory reclock (I4a) needs the ramcfg of every board whose perf table it may meet.
- Without it: `nv50_ram_plan` refuses those boards with Unsupported; the engine reclock still works on them.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla --test Nv50GrTest
python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/generate_tables.py   # regenerates Nv50Tables.hpp
python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/generate_ctxprog.py  # regenerates Nv50CtxprogBlocks.hpp
python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/generate_methods.py  # regenerates Nv50Methods.hpp
python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/generate_pcounter.py # regenerates Nv50PcounterSignals.hpp
```

Tests (ASan and UBSan through the check script; all single-threaded except Nv50ThreadTest): Nv50ChipTest (tables, per-chip values, identification, fuses, MSI,
PCIe), Nv50TimerTest (ratios, init, time read, alarm), Nv50PmcTest (PMC init, engine reset, INTR_0 decode, arming, PBUS, GPIO),
Nv50GrTest (PGRAPH init, TLB flush, interrupt with every trap unit), Nv50CtxprogTest (the generate skeleton word by word, saved
registers and their initial values through a program reader, transfer areas and image size, unit-mask and chip differences, every chip
with six masks, builder failure paths), Nv50TilingTest (tile modes, level and layer sizes, offsets, linear and video surfaces, MSAA,
VRAM geometry), Nv50FbTest (trap enable per chip, flush page, VRAM decode, stolen range and pollers, refusals), Nv50InstmemTest (the
BAR sequence on G80 and G84 layouts, the BAR block read back from VRAM, BAR3 resolved by an MMU walk written from 9.2, objects landing in
VRAM through PRAMIN and BAR3, BAR1 with kinds and 64 KiB pages, MCP77 stolen aperture, configuration rules, missing windows, flush and
TLB timeouts, a dead device, heap exhaustion, allocation failure at every index), Nv50FifoTest (PFIFO init and runlists, RAMFC word by
word, the pushbuffer DMA object, the two-step bind, USERD, the channel VM, TLB flush per engine, context pointers and kicks for every
engine slot, objects with the 10.7 hash and collisions, DMA objects, the software class and the vblank release, pause and its timeout and
hash-failed acknowledge, a dead device, all channel ids in use, the object area running out, allocation failure at every index).
Nv50PcounterTest (the domains and tables of every chip, the trailer of every domain, the lookup with occurrences and the unknown and
absent entries, the `_OP` selections per input and revision, CTRL, single mode through PRE wait, two periods, threshold, summed periods,
EXTRA_B4 and the flag, quad mode with the start acknowledge, swaps, OVERFLOW, the SWAP signal and the PERIODIC generator, record mode with
packets decoded from the VM buffer, the limit, restart, a second domain sharing the target, a foreign target refused, the channel
released, every buffer refusal, G80 and G84 limits, a faulting buffer leaving the domain stuck for a new instance too, the decoder with
every truncation and every bit flip, a dead device, every chip's domains without a write to a register the chip lacks).
Nv50ThreadTest is the one test with threads (`tests/HostThreads.cpp`): on G84 and GT215 four workers open channels, create objects
(and the same handle again), map, start, kick, unmap and close while the device's own poll thread runs the deferred pass and a reader
takes the statistics and per-channel state and calls the fast routine (not armed: false, nothing written); afterwards every channel is
gone, the poll thread is joined by `stop()` and every allocation is back. It was also built and run once with `-fsanitize=thread`
(by hand, `build/hosttmp/Nv50/tsan/`): no report from the unit (the only compiler notes are MemoryAndFifo's `-Wmaybe-uninitialized`
under TSan's optimisation). Nv50PciTest (BAR walk with 32- and 64-bit
BAR1, the sizing sequence and its restore, every refusal, configuration space over dwords, command bits, the re-arm byte, the MSI
address), Nv50DeviceTest (bring-up order for all fourteen chips, the undriven engines in reset, not-posted and foreign boards, a
failure at each step with everything undone, allocation failure at every index, MSI service with both re-arm methods, PTIMER, PBUS,
GPIO, a DMA_PUSHER and an MMU fault each stopping their channel, PCOUNTER initialised at start, record mode into a channel's DMA object
and the target released before the channel is closed or faulted, PGRAPH DATA_ERROR and trap counted per channel, the three storm
policies, PGRAPH recovery restoring the context images, a hung PGRAPH found by the TLB flush, device lost, polling),
Nv50RegistrationTest (PCI patterns for all 248 ids and refusals, `DriverHost::bind_pci` end to end on G84, G94, MCP77 and GT215, the
probe, suspend and resume, stop restoring the command register, refusals at each PCI step, allocation failure at every index). The
host tests run single-threaded under KernelStubs (no deferred-work thread), so the deferred pass runs from `poll()`. Nv50VbiosTest
(every source and the choice between them, refusals, devinit posted/not posted/forced, the GT215 partition filter, script and output
failures, allocation failures, truncation and bit flips), Nv50ClockTest (every clock tree and reference variant read back from hand
computations, the PLL search, every HWSQ opcode byte by byte and its refusals, the upload and run on G84 and G94 with the timeout, the
engine reclock script executed by `tests/FakeNv50Hwsq.hpp` with the clocks read back), Nv50ThermTest (G80 and G84 sensors, the alarm
programming, the hysteresis walked up and down, shutdown, GT215 polling and fini, the fan PWM on each line and clock rule, inversion,
tachometer, refusals).

Review pass 1 tests: in Nv50DeviceTest the xtensa engines (the load word by word with the image and the zero tail in VRAM, the boot
interrupt before and after the status words, VM and limit faults per channel, the watchdog, the 0x10000-byte context, the stop, an image
one byte too large, one of exactly 0x40000 bytes with the BSP values, the FIFO opened on a pass with INTR clear, allocation failure at
every index), the compression tags (pool size, SINGLE and DOUBLE through the PTE, every refusal, release, IGP and no-tag boards),
suspend and resume on five chips (the heap overwritten during the sleep and found intact, the channel stopped / kicked / rebound, BARs,
PFIFO, ctxprog and PVP again, calls refused while suspended) and their failures (no memory for the copy, another chip, a dead device, a
POST without a VBIOS, stop while suspended); Nv50PciTest the PCI suspend and resume (D3hot, header order, refusals); Nv50RegistrationTest
the instance's suspend with D3hot and a lost BAR, and the fall-back when the function stays in D3hot; Nv50ThreadTest the MSI path with a
real deferred-work thread and `enable_interrupts` failing when no thread can be started (RLIMIT_NPROC 0); Nv50ThermTest the unmasked
temperature register.

Review pass 2 tests: Nv50GraphicsTest runs every stream of G3a through a PGRAPH model (`tests/Nv50GraphicsTest.cpp`): the 10.4 headers
decoded as PFIFO would, classes bound through method 0, every method looked up in the generated table for the class and chip (an
unknown one counts as ILLEGAL_MTHD), the last value of each method kept, and CB_DATA, SIFC data, M2MF copies (tiled sides through 9.6's
block-linear offset), query reports, inline indices and launches executed on a flat memory above 4 GiB. It checks the initial state on
all fourteen chips with and without compression tags, then each emitter's values, its refusals and DATA_ERROR codes, and the
all-or-nothing rule at every pushbuffer size (also with words already in the buffer).

Pass 6 tests: Nv50MediaTest (PMPEG init word by word, the busy timeout, a dead device, the context words, bind and error interrupts,
PCRYPT init, interrupt, query, dead device), Nv50MethodTableTest (every generated row and field, lookups per class and chip, the common
fallback, refusals), Nv50CopyEngineTest (every header form and refusal, overflow kept all-or-nothing, the tile shifts, linear, remapped
and tiled copies with both queries run through the class model, each field one bit too wide), and in Nv50DeviceTest the media engines
(contexts, interrupts per channel, G80, a stuck PMPEG, fused-off engines, instmem exhaustion) and the falcons (loads byte by byte on G98,
the SEC dispatch error and QUERY, an MSVLD halt, bits routed to the microcode, the stop, GT215 CE0, an image too large, a boot ROM that
never halts).

Wave 2 pass 4 tests: Nv50GraphicsDeviceTest on G80, G84, GT200 and GT215 (bring-up to the first fence with the objects bound and no
illegal method, DeviceInfo, shutdown; images of both colour formats written and read back through M2MF with the tiled bytes checked
in VRAM, refusals of formats, mips, samples, sizes, stencil and depth read-back; a pass with clear, push constants, viewport, scissor,
cull, depth, an instanced draw and an indexed draw, checked through the method values, the cleared colour and depth, and the constants in
slot 123; a textured pass with the TIC/TSC entries in the table and the binds, the pass's target as a texture and an anisotropic sampler
refused), and on single chips the pushbuffer spill (1024 words, 16 IB entries, 400 draws over several fences), present by 2D blit
into a linear VRAM surface, suspend / resume across a VRAM wipe, and the failures (a stalled GPU and a missing fence losing the device,
a device that never started, bad TGSI, a geometry stage, GL conventions, stencil, a missing attribute, a normalized byte format,
storage buffers, a draw outside a pass, the patch topology, a foreign command buffer).

Review after run 3: Nv50PmuTest (presence on all fourteen chips and with the PMU fused off; the boot on GT215, GT216, GT218 and MCP89 with
the 0x022210 reset pulse, data and code in DMEM/IMEM, boot vector 0, IRQMASK 0xe0, a second boot over a running PMU, the stop with
0x10a014 = 0x60 with and without the reset; no code image and chips without a PMU writing nothing; the queues never published (2 s,
Failed, in reset), queues outside DMEM (Protocol), a dead device; I2C_ RD08 and WR08 with and without sync, the 10-bit address, a failed
transfer, a firmware that does not answer; MEMX INFO for both areas and a script run through `NvFalconMemx`; unsolicited messages,
access faults and MMIO traps with their acknowledgements, a disabled bit, all-ones, nothing after stop) and in Nv50DeviceTest the PMU in
the device (no microcode: 0x022210 never written; a boot that times out held in reset; GT216 and MCP89 booted, PMC bit 18 serviced with
nothing unclaimed, suspend holding it in reset and resume booting it again, a storm stopping it while the device stays armed, stop).

Wave 2 run 3 tests: Nv50DisplayBiosTest (the DCB outputs with the unused entry skipped, the IED scripts with the head and OR
modifiers, the VPLL limits on G84 and GT215, no DP table, an image without tables, bit flips), Nv50DisplayTest (bring-up and takeover of
the armed head on G84 and GT215 against the EVO1 model, the instance block, RAMHT and ctxdmas read back from VRAM, nothing lit, the
scanout fall-back, a failure at each step with everything undone and the BAR1 mapping released, the status mapping), Nv50RamTest (T0-T8
and the mode registers worked out by hand for G84, GT200 and DDR2, the derived words without a timing entry, every CL / WR / CWL
refusal, the vblank head, the plan, the refusals by memory type, chip family, perf version, ramcfg and timing, the script length on all
eight G80-GT200 chips, the whole script run by the sequencer model on G94, G96 and GT200 with its order, the paused writes, the GPIO
drives (already driven, inverted) and the registers afterwards, a hung sequencer, no head, no GPIO table, a dead device, truncated
images and four bit flips of every table byte), and in Nv50DeviceTest the display on G84 and GT215 (start, takeover, vblank interrupts
through PMC bit 26 without polling, hot-plug edges, suspend and resume on the same pointer, stop with nothing left; no display engine, no
VBIOS, display off, a core channel that never answers) and the performance levels on G94 and G84 (levels, boot ceiling, engine and
memory reclock read back, engine only, a stopped device, no perf table).

Last run (review after run 3, after I3b, `--clean`): compile x86_64, aarch64, riscv64: ok (31 sources), 0 warnings; loongarch64: ok, 62 toolchain notes (two per source); the twenty-nine tests passed, Nv50PmuTest among them (the compile stage and Nv50PmuTest run again after the last edit, which removed an unused field clang warned about).
Earlier (wave 2 run 3, after J1, I4a and I7): compile x86_64, aarch64, riscv64: ok (30 sources), 0 warnings; loongarch64: ok, 60 toolchain notes (two per source, see Open gaps); the twenty-eight tests passed, Nv50DisplayBiosTest, Nv50DisplayTest and Nv50RamTest among them.
Earlier (wave 2 pass 4, after G4): compile x86_64, aarch64, riscv64: ok (25 sources), 0 warnings; loongarch64: ok, 50 toolchain notes; the twenty-three tests passed, Nv50GraphicsDeviceTest among them. Earlier (review pass 4, after G3b2): compile x86_64, aarch64, riscv64: ok (24 sources), 0 warnings; loongarch64: ok, 48 toolchain notes
(two per source, see Open gaps); the twenty-two tests passed, Nv50ShaderLinkTest among them. Review pass 2: 22 sources, twenty tests. Earlier (review pass 1): 21 sources, nineteen tests. Earlier (after pass 6, `--clean`): Nv50ThreadTest also passed under `-fsanitize=thread` with no report. Since the
unit needs the Falcon unit, whose objects take a `kernel::Mutex`, every test that links `@needs` also links `src/Kernel/Sync.cpp` (or, for
Nv50ThreadTest, `tests/HostThreads.cpp`).

On real hardware, look first at the identification (chipset, revision, crystal, TP/MP masks, engines after fuses) and at the PGRAPH init
status once the driver instance logs them.
