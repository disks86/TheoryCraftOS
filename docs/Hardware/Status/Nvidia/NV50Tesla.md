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
interrupt thread cannot be started, and the full-register temperature read of 15.4. Still open: the 3D/2D/M2MF state and the upper
interface (G3, G4), the GT215 PMU and memory reclocking (I3, I4), the display (J1) and PCOUNTER (K1).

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
- [ ] G3 initial 3D state (7.5), render targets, shaders through ShaderIsa, TIC/TSC, vertex input, 2D and M2MF copies, queries and
      fences, compute launches (11)
- [ ] G4 the upper interface (IGraphicsDevice or the nouveau uAPI of section 17 through MemoryAndFifo's uAPI)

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
- [ ] I3 GT215 family and MCP89 clocks and the PMU (15.3) through the Falcon unit
- [ ] I4 memory reclocking (15.6): HWSQ on G80-GT200, PMU MEMX on GT215/6/8, vblank wait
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

- [ ] J1 display through the DisplayEvo unit (12)
- [ ] K1 PCOUNTER single, quad and record modes (`NV50Tesla.Pcounter.md`; optional)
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
      the start); without a scheduler (early boot, host tests) the owner runs `poll()`. The display (J1) is not in the start.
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
| 7.1, 14, 15.5 recovery, suspend and resume | `Nv50Device.hpp/.cpp`, `Nv50Instmem` (heap save), `Nv50Fifo` (channel suspend), `Nv50Pci` (header, D3hot) | Nv50DeviceTest (with `tests/FakeNv50Board.hpp`), Nv50PciTest, Nv50RegistrationTest | complete against the board model; C1, C2, I5, H1-H4 in the start; I3, I4, J not yet |
| Methods, Formats | `generate_methods.py`, `Nv50Methods.hpp` (generated), `Nv50MethodTable.hpp/.cpp` | Nv50MethodTableTest | G2 complete |
| 7.5, 11 | not started | | G3, G4 |
| 13.2, 13.4 | `Nv50Media.hpp/.cpp` | Nv50MediaTest, Nv50DeviceTest | complete against the register model |
| 8.2, 13.5 | `Nv50Falcon.hpp/.cpp` (on the Falcon unit) | Nv50DeviceTest | complete against the register model; microcode not available |
| 10.4 headers, 13.6 | `Nv50CopyEngine.hpp/.cpp` | Nv50CopyEngineTest | complete against a class model written from 13.6 |
| 8.3, 13.3 | `Nv50Xtensa.hpp/.cpp` | Nv50DeviceTest | H3 complete against the register model; microcode not available (H6) |
| 15.1, 15.3 clock read | `Nv50Clock.hpp/.cpp` | Nv50ClockTest | I1 and I2 complete against the register model; I3 has the read only |
| 15.2 | `Nv50Hwsq.hpp/.cpp` | Nv50ClockTest (with `tests/FakeNv50Hwsq.hpp`) | complete against a sequencer model written from 15.2 |
| 15.4 | `Nv50Therm.hpp/.cpp` | Nv50ThermTest, Nv50DeviceTest | complete against the register model |
| 15.3 PMU, 15.6 | not started | | I3, I4 |
| 12 | DisplayEvo unit | | J1 |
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
| Checklist items marked `[ ]` | Not done yet (remaining work, not gaps): G3 and G4 (the 3D/2D/M2MF state and the upper interface: the largest part left), I3 (GT215/MCP89 clocks through the PMU: needs PMU microcode that does not exist here, see H6), I4 (memory reclocking: the GT215 PMU MEMX path needs that microcode; the G80-GT200 HWSQ path needs the VBIOS performance / memory-map / timing entries from the VideoBios unit, and step 9's rebuild of `0x100710`-`0x10071c` from ramcfg bits is not given bit by bit in the document), J1 (the display through the DisplayEvo unit), K1 (optional). |
| Devinit only as good as the VideoBios unit | The boot scripts, the IED output scripts and the GPIO reset run through the VideoBios interpreter; they were checked against images built from the VideoBios formats (`tests/FakeNv50VbiosImage.hpp`), never a real NV50 VBIOS. A board that is not posted and has no readable image fails at step "post" with "devinit: board not posted and no VBIOS image". |
| PCI expansion ROM | The registration does not map the PCI ROM BAR; the PCI ROM and platform sources are offered only when the owner passes them in `Nv50DeviceConfig::vbios`. PRAMIN and PROM, read through BAR0, are always tried. |
| Suspend and resume | 15.5 steps 1-2 are the owner's: the display (J1, not driven by this unit) and the owner's own VRAM buffers (only the instance heap is this unit's) must be saved before `suspend()`. The heap copy is the whole heap (16-32 MiB of system memory while asleep), since the heap allocator does not list its allocations. The D3hot to D0 wait is the PCI power-management 10 ms (the document gives only the 200 us after entering D3hot). The MSI is programmed again on resume. A failed copy stops the device and a failed resume starts it from scratch: the channels are then lost (the owner sees `failed_step()`). Never tried on hardware. |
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
| GT215 PMPEG and `0x1540` bit 30 | The document lists bit 30 as "video engines present" without naming PMPEG on GT215 explicitly; the unit drops PMPEG with the other video engines when the bit is clear. Decided from the document's wording; needs a hardware check on a GT215 with fused video. |
| GT215 INTR_0 bit 0 | Bit 0 is shared by PMPEG and MSPPP on GT215; the decode reports both units and each handler checks its own status. |
| PGRAPH TLB idle timeout | The document does not say what to do when PGRAPH never idles; the unit restores method intake, skips the flush (a flush of a busy PGRAPH can hang the chip, 9.3) and returns `Timeout`. |
| MP execution errors | The unit visits every enabled MP of a TP whose MP trap status has bit 16, 17 or 26 set, and keeps at most 64 error records per interrupt (16 TPs x 4 MPs); every MP is still cleared. |
| Texture and PROP detail words | Logged into the report, not decoded beyond the PROP fault address and CUDA access word: no source decodes them (document 19). |
| loongarch64 compiler notes | The cross toolchain prints "triple-implied ABI conflicts with provided target-abi 'lp64s'" twice per source (42 for the 21 sources); this is the toolchain's note, not from this unit's code. |
| Not measured | No performance measurement: nothing runs on hardware. |
| Storm with no poll thread | When a storm switches the device to polling and no poll thread can be started (with a scheduler), the device stays unarmed and its status says "interrupt service stopped"; the owner has to call `poll()` or restart it. |

## Integration requests

Nothing outside the unit folder, its tests (`tests/Nv50*`, `tests/FakeNv50*`) and this file was changed. The unit builds and passes
without any of these: R1-R5 are worked around inside the unit (each named under Open gaps), R6 is the wiring into the kernel.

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

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla --test Nv50GrTest
python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/generate_tables.py   # regenerates Nv50Tables.hpp
python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/generate_ctxprog.py  # regenerates Nv50CtxprogBlocks.hpp
python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/generate_methods.py  # regenerates Nv50Methods.hpp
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
Nv50ThreadTest is the one test with threads (`tests/HostThreads.cpp`): on G84 and GT215 four workers open channels, create objects
(and the same handle again), map, start, kick, unmap and close while the device's own poll thread runs the deferred pass and a reader
takes the statistics and per-channel state and calls the fast routine (not armed: false, nothing written); afterwards every channel is
gone, the poll thread is joined by `stop()` and every allocation is back. It was also built and run once with `-fsanitize=thread`
(by hand, `build/hosttmp/Nv50/tsan/`): no report from the unit (the only compiler notes are MemoryAndFifo's `-Wmaybe-uninitialized`
under TSan's optimisation). Nv50PciTest (BAR walk with 32- and 64-bit
BAR1, the sizing sequence and its restore, every refusal, configuration space over dwords, command bits, the re-arm byte, the MSI
address), Nv50DeviceTest (bring-up order for all fourteen chips, the undriven engines in reset, not-posted and foreign boards, a
failure at each step with everything undone, allocation failure at every index, MSI service with both re-arm methods, PTIMER, PBUS,
GPIO, a DMA_PUSHER and an MMU fault each stopping their channel, PGRAPH DATA_ERROR and trap counted per channel, the three storm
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

Pass 6 tests: Nv50MediaTest (PMPEG init word by word, the busy timeout, a dead device, the context words, bind and error interrupts,
PCRYPT init, interrupt, query, dead device), Nv50MethodTableTest (every generated row and field, lookups per class and chip, the common
fallback, refusals), Nv50CopyEngineTest (every header form and refusal, overflow kept all-or-nothing, the tile shifts, linear, remapped
and tiled copies with both queries run through the class model, each field one bit too wide), and in Nv50DeviceTest the media engines
(contexts, interrupts per channel, G80, a stuck PMPEG, fused-off engines, instmem exhaustion) and the falcons (loads byte by byte on G98,
the SEC dispatch error and QUERY, an MSVLD halt, bits routed to the microcode, the stop, GT215 CE0, an image too large, a boot ROM that
never halts).

Last run (review pass 1): compile x86_64, aarch64, riscv64: ok (21 sources), 0 warnings; loongarch64: ok, 42 toolchain notes (two per
source, see Open gaps); the nineteen tests passed. Earlier (after pass 6, `--clean`): Nv50ThreadTest also passed under `-fsanitize=thread` with no report. Since the
unit needs the Falcon unit, whose objects take a `kernel::Mutex`, every test that links `@needs` also links `src/Kernel/Sync.cpp` (or, for
Nv50ThreadTest, `tests/HostThreads.cpp`).

On real hardware, look first at the identification (chipset, revision, crystal, TP/MP masks, engines after fuses) and at the PGRAPH init
status once the driver instance logs them.
