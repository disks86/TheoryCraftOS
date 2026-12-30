# AMD Evergreen, Northern Islands and Trinity: state of the driver unit

Unit folder `src/Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/`, manifest `Driver.unit`, unit name `AmdEvergreen`,
namespace `hardware::amd_evergreen`. It is written from [docs/Hardware/AMD/EvergreenNorthernIslands.md](../../AMD/EvergreenNorthernIslands.md)
and its seven companions, on top of the wave 1 unit RadeonKmsCore (`hardware::amd_radeon`: register access and its index/data pairs,
identification facts, the ring, VM, submission, UVD/VCE and ATOM layers). It compiles for x86_64, aarch64 and riscv64 (the architectures
of RadeonKmsCore, which it needs). **It has never run on hardware or under QEMU** (QEMU has no Radeon of these generations); everything is
checked against register models built from the document.

State after implementation pass 1 of 6: identification (the 172 device IDs, the per-device rules, the per-chip configuration),
generated register and table headers, golden registers, the indirect windows (including the SMC SRAM window), firmware names, sizes and
loading, the CP and RLC microcode loads, the RLC save/restore and clear-state buffers, the MC sequencer firmware, the SMC upload and
mailbox, `gpu_init` with its topology values (tile_config, backend map, active SIMDs), VRAM sizing, `mc_stop`/`mc_resume`,
`mc_program`, the GART of both paths, the CP start packets and `cp_resume`. Not yet: no `register:` line (no PCI device is bound until
the start-up sequence, interrupts and rings are complete: a `start()` that did part of the bring-up would be a stub), and everything
below marked open in the checklist.

State after implementation pass 2 of 6: the PM4 packet builders (CP_DMA, SET_APPEND_CNT, IB, fence, semaphore, VM flush), the GFX
rings' pointer access, scratch and fence sources, RadeonKmsCore's `IAmdRadeonCpPackets` for all five rings, the DMA engines (every
packet, resume/stop, IB padding, fence, VM flush, page-table update IBs), the ring and IB tests through RadeonKmsCore's scheduler
against command-processor and DMA models, and the interrupts (IH ring set-up, source enables and disable, display acknowledgement,
the 14.3 decode in a lock-free fast routine with the deferred-work split, VM fault decode and clear).

State after implementation pass 3 of 6: the VM-mode command checker (10.7, GFX and DMA), tiling and surface layout (9.5), hang
detection, soft reset, the PCI configuration reset and the reset policy (15.1-15.3, with the soft-reset read-backs of 6.2), PCIe gen 2
and ASPM (15.4, 15.5), the temperature read-out (15.6), the hot-plug pins (12.3), FMT dithering (12.2), and the line-buffer split with
the DMIF allocation (12.5, first part); the page flip of 12.2 with its read-back is RadeonKmsCore's scan-out, checked here on an
Evergreen chip.

State after implementation pass 4 of 6: the GART table in VRAM behind RadeonKmsCore's `AmdRadeonGart` and the VM page-table memory
(VRAM pool, VM updates on the DMA rings), the whole bring-up (7.1 one-time set-up and the 7.2 start-up in order, with every step undone
on failure), suspend and resume (15.8), the INFO values (17), the PCI function (BARs, command register, config reset, PCIe capability,
upstream link speed, expansion ROM) and the registration: the `register:` line is in `Driver.unit`, and a bound GPU is brought up
completely and offered as a probe (VRAM size, temperature). Display, rendering, video and power management are still open (checklist).

State after implementation pass 5 of 6: the display watermarks (12.5: the bandwidth, latency and priority computation in integer fixed
point for DCE4/4.1/5 and DCE6.1, the latency and priority registers, the whole bandwidth update), UVD (13.1: the firmware buffer in the
VRAM window, the cache windows and chip id through RadeonKmsCore's UVD block, the 2.2 and 3.1 packet forms on the UVD ring, the ring
and IB tests in the bring-up, suspend and resume; a UVD that cannot come up stays off and the GPU runs), the UPLL divider search and
sequence, the IGP UVD clocks through ATOM ComputeMemoryEnginePLL, and the Aruba VCE clock. VCE rings, the relocation checker,
rendering, audio, CRTCs and power management are still open.

State after implementation pass 6 of 6: HDMI and DisplayPort audio (12.6) for every chip: the DCE4 set register by register, Aruba through
RadeonKmsCore's DCE6 set, set up in the start-up and torn down at suspend; `AmdEvergreenAudioTest` checks the exact mode-set sequences
against values worked out from the document. Still open (not reached in the six passes, no other cause): the relocation-path checker
(F9), rendering and the shader backend (G1-G8), the CRTCs and encoders with `display()` (H5, L3), the VCE rings (I4) and power
management (K7-K12). For K7 the wave 1 unit AtomBios (`src/Hardware/GraphicsProcessingUnit/AMD/AtomBios/`, `hardware::amd_atom`,
arch all) has the PowerPlay parser (`AmdAtomPowerPlay`) and the power command tables; RadeonKmsCore has the profile tables
(`AmdRadeonPmProfile`) and the clock-change steps (`AmdRadeonPmChange`). The next pass should build K7 on those (a `needs:` line on
AtomBios), which would also remove the x86-64-only interpreter of R1.

Review after pass 6: the unit check passes clean; 60+ register offsets, fields and sequence steps were checked against the document
(GART values of 9.3/15.8, 10.3/10.4, 9.1/9.2, 12.6, 13.1, 14.1-14.3, 15.6, the SMC window). Fixed in the review: the IH fast routine
could decode records twice when two cores raced for the ring (it walked from a read pointer loaded before it owned the ring; found by
`AmdEvergreenIrqTest`'s two-core case under TSan); the engine models' memory (`tests/FakeAmdEvergreenEngines.hpp`) now stores aligned
dwords atomically as device writes are seen, so `AmdEvergreenDeviceTest` is TSan clean; the instance now takes the interrupt as an
MSI on x86-64 (`allocate_message_line()`, `PciMsi`, IH `RPTR_REARM`), which the earlier passes had listed as an integration request
although the shared layer has it; and it claims and releases the function's DMA (`claim_device_dma`, contract 3.10). Every threaded
test passes under TSan.

Second round, pass 1: the relocation-path command checker (F9, the CommandChecker companion) is done: the safe-register lists of
section 6 are generated from the companion (`AmdEvergreenSafeRegisters.hpp`, both register sets), the surface model of section 2
(`AmdEvergreenCsSurface`), and the GFX and DMA checkers (`AmdEvergreenCsCheck`): every per-register rule of section 3, every packet rule
of section 4 with the relocation patching, the draw-time checks of colour, depth, stencil, HTILE, stream-out and textures, the
vertical-line wait rewritten for its CRTC, and the DMA rules of section 5. It is a library like the VM checker: the unit has no CS
ioctl to call it from (the submission layer of RadeonKmsCore owns the CS parsing). VCE on Aruba (I4) is done as well:
`AmdEvergreenVce` owns RadeonKmsCore's `AmdRadeonVce`, the two 4 KiB rings (GTT, after the UVD ring) with fences in their write-back
slots and RadeonKmsCore's VCE packets on the scheduler; the device loads the firmware file, places the buffer in its VRAM window, raises
ECCLK, brings VCE up (resume with the signature check, start, ring tests), turns on VCE MGCG and runs the IB test on both rings; a VCE
that cannot come up stays off (tested for every failure with the model `tests/FakeAmdEvergreenVce.hpp`). Still open: G1-G8, H5/L3,
K7-K12.

Second round, pass 2 (wave 2c, pass 1): the previous pass had been cut off while joining the power management to the device, so the
unit did not compile; repaired (the platform's `bios_image()`/`atom_runner()` on the real platform and the fake, the table read into the
heap before `AmdEvergreenPm::init`). K7 is done: the profile method is 7.1 step 8 of the bring-up, applied once the rings run and again
at resume, deferred while a CRTC scans out that this driver does not drive yet, and the INFO clocks are the controller's.
`AmdEvergreenDeviceTest` covers it on five chips (power states from a made-up PowerPlay table, the profile applied, a lit CRTC
deferring the change, mc_stop's EFI workaround clearing it at resume, no change while suspended), every way it stays off (no runner,
no image, a broken image, truncation and bit flips of a good image, no PowerPlay table) and every allocation failure. The PPLib table
builder is shared by both tests (`tests/FakeAmdEvergreenPowerPlay.hpp`). Still open: G1-G8, H5/L3, K8-K12.

Second round, pass 3 (wave 2c, pass 2): the unit check passed at the start. G1 is done: the StateRegisters companion is now generated
too (`AmdEvergreenStateRegisters.hpp`, namespace `reg::st`, 753 constants; the field parser of `generate_registers.py` is shared by both
register headers, whose output is unchanged), and `AmdEvergreenStartState` builds the start-of-stream state of 11.1 (Cayman, Aruba) and
11.1a (every Evergreen, BTC and Fusion family, with the thread and stack table, VC_ENABLE, the LDS split and the Caicos form of the
tessellation run) as an ordered register list packed into SET_CONFIG_REG / SET_CONTEXT_REG / SET_LOOP_CONST / SET_CTL_CONST runs,
behind the CONTEXT_CONTROL and the two EVENT_WRITE packets; and the GPR allocation modes (dynamic with the 0x1E limits, the static
split for a hull shader: unchanged while every stage fits, the default split, the exact split with PS taking the remainder, refusal
above 247, back to dynamic without tessellation, each switch behind a 3D idle wait; Cayman always dynamic). `AmdEvergreenStartStateTest`
decodes the IB with an independent PM4 parser and checks every register of both tables on all 13 families, that nothing is written twice,
the packing rules, refusals of a buffer one word short, of a register in no space and of a misaligned one, and every allocator transition.
Nothing submits the state yet: that is G8's `IGraphicsDevice`. Still open: G2-G8, H5/L3, K8-K12.

Second round, pass 4 (wave 2c, pass 3): the unit check passed at the start. G2 and G3 are done in `AmdEvergreenFramebuffer`
(namespace `framebuffer`): colour targets 0-11 (the 15-register and 7-register forms, BASE..CLEAR_WORD3, CB_COLORn_INFO with
BLEND_CLAMP/BLEND_BYPASS/SIMPLE_FLOAT/SOURCE_FORMAT/COMPRESSION, ATTRIB with the tiling codes, NON_DISP_TILING_ORDER, FMASK bank
height and Cayman's FORCE_DST_ALPHA_1/NUM_SAMPLES/NUM_FRAGMENTS), unused targets, RAT/UAV buffers with CB_IMMEDn_BASE,
CB_TARGET_MASK/CB_SHADER_MASK, the depth/stencil target (DB_Z_INFO .. DB_DEPTH_SLICE, the view, HTILE, preload and clear), the null
depth target, DB_RENDER_CONTROL/COUNT_CONTROL/RENDER_OVERRIDE, the polygon-offset format and unit scale (11.2, 11.3); the sample
patterns of both paths, PA_SC_LINE_CNTL/AA_CONFIG/MODE_CNTL_1 and the Cayman per-pixel locations and DB_EQAA (11.4); CB_COLOR_CONTROL,
the eight blend words, alpha-to-mask, point and line size, point sprites, PA_SU_VTX_CNTL on both paths, the zero-edge and Cayman 1x1
scissor rules, the window scissor and the Cayman cliprect workaround with its change tracking (11.5). The generator now also reads
setter macros (`NAME(x) = (((unsigned)(x) & MASK) << SHIFT)`), which adds the three PA_SC_MODE_CNTL_1 fields; the other generated
headers are unchanged. `AmdEvergreenFramebufferTest` checks every register against values worked out by hand, layouts from
`layout_surface`, a PM4 round trip through `emit_state_writes`, and every refusal (index, layer, level, alignment, the MC address
limit of each path, field overflow, metadata on targets 8-11, linear depth, sample counts, unknown codes, a full list) writing nothing.
Nothing submits this state yet (G8). Still open: G4-G8, H5/L3, K8-K12.

Second round, pass 4 (wave 2c, pass 4): the unit check passed at the start. G4 is done in `AmdEvergreenShaderState` (namespace
`shader_state`): the program registers of PS, VS, GS, ES, HS and LS (START >> 8, RESOURCES with NUM_GPRS/STACK_SIZE/DX10_CLAMP/
UNCACHED_FIRST_INST and PRIME_CACHE_ON_DRAW/CLAMP_CONSTS only on the stages that have them, RESOURCES_2 rounding and denorm modes on PS
and VS), SQ_PGM_START_FS, VGT_SHADER_STAGES_EN for the plain, tessellation, geometry, tessellation+geometry and compute shapes (11.6);
the 16 constant buffers of each stage (compute on LS's registers); the 1024-slot resource split and the 18-per-stage sampler split
with the TD border blocks; texture resources (every dimension, cube and array depth, mip chain at level 1, MSAA colour with the FMASK
and MSAA depth, the Evergreen and Cayman NON_DISP_TILING_ORDER forms, LOG2_NUM_FRAGMENTS on Cayman, the tile codes, anisotropy 4 when
mipmapped), buffer resources, SET_RESOURCE with the compute bit, samplers in 4.8 fixed point with the LOD and bias clamps and the
register border colour (11.7); and the cache-flush sequence (partial flushes, WAIT_UNTIL, DB meta, CACHE_FLUSH_AND_INV_EVENT,
SURFACE_SYNC with the action and destination bits of every kind of flush, the texture cache in place of the vertex cache on Cedar,
Palm, Sumo, Sumo2 and Caicos, and Cayman's CS_PARTIAL_FLUSH + DEALLOC_STATE before the first SURFACE_SYNC after a dispatch) (11.8).
`AmdEvergreenShaderStateTest` checks every word against values worked out by hand and every refusal writing nothing. Nothing submits
this state yet (G8). G5 is done in `AmdEvergreenCompute` (namespace `compute`): the compute start state (CLEAR_STATE with VM,
CS_PARTIAL_FLUSH, POINTLIST, the Evergreen thread/stack management with 128 LS threads and the 512/256 LS stack entries, the LDS
split of each path, the dynamic GPR limits, VGT_GS_MODE compute mode, VGT_SHADER_STAGES_EN = CS_ON, SPI_COMPUTE_INPUT_CNTL, loop
constant 160); `emit_dispatch_begin` (Evergreen clause-temporary GPR configuration, wait-for-idle and cache flush with the RAT targets,
CB_TARGET_MASK); `emit_dispatch` (the LS program, VGT_NUM_INDICES, the compute start and group-size registers, SPI thread counts,
SQ_LDS_ALLOC with ceil(threads / (16 x pipes)) wavefronts, DISPATCH_DIRECT and the invalidation, which on Cayman goes after
CS_PARTIAL_FLUSH + DEALLOC_STATE). Every packet has the compute bit (`emit_compute_writes`). `AmdEvergreenComputeTest` compares whole
IBs with hand-worked words on Cypress, Cedar and Cayman. Still open: G6-G8, H5/L3, K8-K12.

Second round, pass 7 (wave 2c review, pass 1): G6. `generate_registers.py` now also reads the Opcodes companion and writes
`AmdEvergreenOpcodes.hpp` (the 27 instruction words' fields, the source-select and other constants, 248 ALU, 92 fetch and 79
control-flow opcodes with their operand counts, Evergreen and Cayman slot classes and flags). `AmdEvergreenIsa` (namespace `isa`)
assembles the R700 clause model: ALU groups placed in the x/y/z/w slots by channel and the trans slot (Evergreen) or as Cayman's
replicated x/y/z(/w) copies with identical sources, four-slot instructions (DOT4, CUBE, INTERP_*), MULLO/MULHI on Cayman's four
slots, up to four literals per group padded to an even count, kcache locking of up to two sets of one or two lines per clause, at
most two (constant, channel-pair) reads per group, a bank swizzle chosen by search so that no cycle reads two GPRs on one channel
(and the trans rules for constants), 128-slot ALU clauses, TEX and VTX clauses of up to 16 instructions, split where an instruction
reads what its clause writes, on 4-word boundaries, VFETCH in TEX clauses on chips without a vertex cache and without mega-fetch on
Cayman, IF/ELSE/ENDIF (ALU_PUSH_BEFORE with the predicate, JUMP, ELSE, POP with their targets and pop counts) with the stack size,
exports with EXPORT_DONE on the last of each type, END_OF_PROGRAM on Evergreen and CF_END on Cayman, and the GPR count. Every refusal
of a group leaves the program as it was, so the compiler can retry another way. `AmdEvergreenShaderBackend` is the
`gpu::IShaderBackend` of both paths: the vertex and fragment stages of the parsed TGSI form compiled whole (vertex fetches from
resources 144+, VERTEXID and INSTANCEID from GPR 0, perspective interpolation with INTERP_ZW / INTERP_XY, flat inputs with
INTERP_LOAD_P0, the fragment position with 1/w; every float, integer and conversion instruction, the transcendental ones on the
trans unit or Cayman's copies, SIN/COS with the range reduction to turns, LRP/SSG/XPD/DIV/POW lowered, operands moved into
registers when a group cannot take them; TEX/TXB/TXL on 1D, 2D, 3D, arrays (layer rounded, unnormalised) and cubes (CUBE, 1/|ma|,
+1.5, the face in z); KILL, KILL_IF; IF/UIF/ELSE/ENDIF; position, point-size and parameter exports with the SPI_VS_OUT_ID words;
colour exports with FS_COLOR0_WRITES_ALL_CBUFS, depth, the dummy export), with metadata words for SQ_PGM_RESOURCES, the SPI input
and output control, DB_SHADER_CONTROL and CB_SHADER_MASK (`shader_target`). `AmdEvergreenIsaTest` compares whole programs with words
worked out by hand and checks every refusal; `AmdEvergreenShaderBackendTest` runs every instruction on Cypress, Cedar and Cayman on
an independent model of the shader core (`tests/FakeAmdEvergreenShaderCore.hpp`, which decodes the words from the companion's field
tables and checks the slot, port, constant, clause and alignment rules itself) against the TGSI meaning computed on the host. Still
open: G8, H5/L3, K8-K12.

Second round, pass 8 (wave 2c review, pass 2): G8. `AmdEvergreenGraphicsDevice` is the `graphics::IGraphicsDevice` of the unit over
the state builders and the shader compiler: GTT buffers and images (B8G8R8A8Unorm and R8G8B8A8Unorm colour images linear aligned,
so `read_pixels`/`write_pixels` and `present` work on the CPU view; D32Float depth 1D-tiled with an optional STENCIL_8 plane), TGSI
shader modules compiled at creation and again per pipeline with its target count, the two programs in one GTT block, and command
buffers recorded by `graphics::CommandRecorder` and translated at `submit()` into one IB: the start-of-stream state (11.1/11.1a), an
invalidation of the constant, vertex and texture caches, per pass the CP_DMA clears (the packed colour, the depth bits, the stencil
byte, after a CB/DB flush), the colour targets with the unused ones, the depth target or the null one, the window scissor, MSAA 1x,
DB control and the rasterizer, and per draw the programs and stage enables, the SPI linkage from the compiler's metadata, the pushed
constants copied into an upload area and bound as constant buffer 0 of VS and PS, blend (per target with independent blend, the
constant colour), depth and stencil, culling and winding, Vulkan's clip space and viewport transform (computed with
`emulation::softfloat`: no floating point in the kernel), the scissor clipped to the target, PS textures and samplers 0..15, the
vertex attributes as VS buffer resources 144+, the GPR split, and VGT_PRIMITIVE_TYPE / NUM_INSTANCES / INDEX_TYPE / DRAW_INDEX or
DRAW_INDEX_AUTO; a full IB or upload area is sent and waited for in the middle of a command buffer, and the next IB starts with the
start state and the pass's state again. `AmdEvergreenGraphicsBackend` puts it on a running `AmdEvergreenDevice`: system-memory
buffers bound into the client part of the GTT (`bind_client_gtt`/`unbind_client_gtt`, new on the device), IBs on the GFX ring
through the scheduler with their fence (`run_gfx_ib`). The instance offers `shader_backend()` and `graphics_device()` (made at the
first call, kept across suspend, destroyed before the device stops). `AmdEvergreenGraphicsDeviceTest` parses every IB independently
into the register state of each draw and checks it against the document on Cypress, Cedar, Barts, Cayman and Aruba, runs the uploaded
programs on the shader-core model with the vertices read through the resource words and the constants through ALU_CONST_CACHE, reads
the clears back (the fake carries out CP_DMA fills), and covers every refusal and failure (passes, draws, textures, unsupported
commands, the GPU stopped or failing, allocation failures, the mid-submit flush); `AmdEvergreenDeviceTest` runs the device's IBs on
the CP model through the real GART, across a suspend and resume. Still open: H5/L3, K8-K12.

Third round, pass 3: the unit check passed at the start. H5 and L3 are done: the display. `AmdEvergreenModes` decodes the EDID
(the detailed timing descriptors of the base block and of every CTA extension, the established DMT modes, the sink facts: input depth,
HDMI vendor block, DC_30bit, maximum TMDS clock, audio) with every block length- and checksum-checked, and gives the DMT fallback and
the BIOS panel mode. `AmdEvergreenOutputs` reads the BIOS object table into one output per connector (the DVI-I's DAC and UNIPHY
paths merged, link B, the HBR2 capability record, the DDC line with the DCE4 fix-up, the hot-plug pin against DC_GPIO_HPD_A, the
shared DDC line, names; routers and external encoders kept but marked). `AmdEvergreenKms` drives the CRTCs, PLLs and DIG/DAC
encoders through RadeonKmsCore's ATOM layer in the order of RadeonKmsCore 12.6/12.10: encoder prepare (DIG pick, output lock, eDP
power, source select, this unit's FMT), CRTC prepare, PLL choice and programming with the spread-spectrum entry of 12.8, the DTD
timing, the scan-out surface, overscan and scaler, the encoder mode set with HDMI/DP audio through `AmdEvergreenAudio`, the CRTC
commit, the bandwidth update of 12.5 over every CRTC, the encoder commit with DisplayPort link training (RadeonKmsCore's
`dp_train_link` over the sink's DPCD), the identity LUT; disable with the PLL-off rule; flip; suspend and resume (the sinks probed
again, a mode set again only where the monitor is still there); detection by RadeonKmsCore.Platform.md 5 (pin, EDID, cached answer of
an unforced probe, DAC load detection, the DPCD, a passive DP adapter over DDC, the shared-DDC rule, the bits-per-colour rule).
`AmdEvergreenScreen` is the `FramebufferGpu` + `IMonitorSource` over it (the surface at the start of VRAM, the primary output,
one mode per size), `AmdEvergreenDisplayStack` builds it all on a running device (DDC by GPIO bit-bang, AUX by the DCE5 native engine
or the DCE4 ATOM table), the device takes the display's CRTCs for its watermarks and power management (only undriven firmware CRTCs
hold a clock change back now), and the instance offers `display()` (x86-64: R1) and gives the 3D device's `present()` the screen.
Tests: `AmdEvergreenModesTest` (decode, lists, facts, every truncation and bit flip of a two-block EDID), `AmdEvergreenOutputsTest`
(the made-up board of `tests/FakeAmdEvergreenBios.hpp`, every truncation and bit flip of the object table), `AmdEvergreenKmsTest`
(start-up, detection, mode checks, the table order, refusals and failures, DP training locked and not, suspend/resume, the screen,
threads).

Pass 4 (third round): the Cypress DPM engine of K8 (see K8; the device does not drive it yet). `generate_registers.py` now also
writes `AmdEvergreenSmcLayout.hpp` (the structures, constants and PPSMC messages of the Dpm companion sections 1-4) and
`AmdEvergreenRv7xxRegisters.hpp` (R600R700.Registers.md sections 2, 5 and 6: rv770d.h, rv730d.h, rv740d.h). Still open: K8 wiring, K9-K10 (BTC, Cayman DPM), K11 (Sumo register-level DPM and wiring), K12 (Trinity late enable, UVD
DPM, wiring), K13 (the DPM steps of suspend/resume).

Pass 5 (third round): the unit check passed at the start. K8 is done: `AmdEvergreenCypressPm` runs the Cypress DPM for the device. It
gathers what the engine needs (FirmwareInfo 2.x engine and memory PLL references, firmware capability and boot VDDC/VDDCI; GDDR5 from
MC_SEQ_MISC0; the memory module from BIOS_SCRATCH_4; the board's maximum VDDC from SetVoltage crev 2 GET_MAX_VOLTAGE or crev 3
GET_VOLTAGE_LEVEL of 0xFF01; the board facts of `cy_board_from_bios`; the boot state at the FirmwareInfo clocks and boot voltages),
sets the engine up with its own UPLL for the UVD clocks and enables it, late-enables it after the ring tests, picks the state to run
(`cy_pick_state`, see the open gaps) and changes it in the order rings idle, the new state's watermarks (high and low level), the display
change (HasDisplay/NoDisplay with the CRTC mask), the engine's state change; INFO's clocks are the level CURRENT_PROFILE_INDEX names.
`AmdEvergreenDevice` selects it at 7.1 step 8 when `select_pm_method` chooses DPM on Cedar .. Hemlock, falls back to the profile method
when any part of it fails (`cypress_pm_status()` says why), disables it at 15.8 step 1 (suspend, stop, a failed start), enables it again
at resume after ASIC_Init and the golden registers and before the start-up (the profile method takes over when that fails), holds the
state choice back while a firmware CRTC this driver does not drive scans out, and gives the display layer the state's high and low
clocks. The PowerPlay states now carry their UVD clocks (`PowerState::vclk/dclk` from ulVCLK/ulDCLK of the non-clock info), so
`CyState::vclk/dclk` are set. Tests: `AmdEvergreenCypressPmTest` (the state choice against every rule, the SetVoltage query, init on a
made-up Cypress and Cedar BIOS and board (`tests/FakeAmdEvergreenCypressBoard.hpp`), the state change order and its SMC messages, the
clocks, disable and resume, every init failure and every allocation failure, a refused Halt and HasDisplay, truncation and bit flips of
the BIOS, threads), `AmdEvergreenDeviceTest` (DPM through the real bring-up on Cypress and Cedar, suspend/resume, a failed resume
falling back, start/stop, the option off, no SMC firmware, a refused enable, no FirmwareInfo, BTC not taking it, every allocation
failure), `AmdEvergreenPmTest` (the UVD clocks of a state). Still open: K9-K12.

Pass 6 (third round): the unit check passed at the start. K11 is done: `AmdEvergreenSumoDpm` is the register-level Sumo DPM of 15.7.3
(Palm, Sumo, Sumo2): the five levels in CG_SCLK_DPM_CTRL/_2 (7-bit post divider through ATOM, valid bit), the deep-sleep and
sleep dividers of CTRL_6/_11, the 2-bit VID of CG_DPM_VOLTAGE_CNTL, GNB slow and forced NB P-state 1 of CTRL_3, the watermark level,
BSP, AT and TP per level, GIT, GRSD in CG_GCOOR, TTP, TTT, the DC HTO, SSP, FTV and the CNB override, deep sleep, the boost level 7
with its timer and TDP limits, the RCU power-gating values with the PG-init service requests (Sumo, Sumo2; none on Palm), the enable
order with the forced-mode and level-0 waits, the late enable and thermal range, the state change (level 0 forced, levels programmed,
UVD clocks between the power-gating toggles), the adjust rules (minimum sclk, valid sclks, thermal and UVD states, ss/ds dividers) and
disable. `AmdEvergreenSumoPm` gathers what it needs (IntegratedSystemInfo crev 6 through AtomBios's legacy reader: boot sclk and NB
voltage, minimum sclk, HTC and hysteresis, sAvail_SCLK, the boost and TDP values; HW_REV; the SPLL reference), picks the state
(`sumo_pick_state`), and runs the watermarks, rings idle and state change as the Cypress controller does. `AmdEvergreenDevice` selects
it at 7.1 step 8 when `select_pm_method` chooses DPM on Palm, Sumo and Sumo2 and an engine PLL exists, falls back to the profile
method otherwise (`sumo_pm_status()` says why), late-enables it and picks the first state after the ring tests, disables it at 15.8
step 1 (suspend, stop) and enables it again at resume before the start-up. `PowerClockMode` now carries the Sumo clock info's
`vddc_index` and `tdp_limit`, `PowerState` the `classification2`. Tests: `AmdEvergreenSumoDpmTest` (the rules, the adjust rules, set-up,
enable and its failures, the late enable on Sumo, Palm and Sumo2 with the PG values, the state change with and without boost, UVD power
gating, disable, the thermal range, threads), `AmdEvergreenSumoPmTest` (IntegratedSystemInfo into the configuration with every refusal,
the requests and the state choice, the life cycle on a made-up Sumo BIOS (`tests/FakeAmdEvergreenSumoBios.hpp`), every init failure
and every allocation failure, truncation and bit flips of the BIOS, threads), `AmdEvergreenDeviceTest` (Sumo DPM through the real
bring-up on Sumo and Palm, suspend/resume, a failed resume falling back, no engine PLL, the option off, no IntegratedSystemInfo).
Still open: K9, K10, K12.

Review after third-round pass 6: the unit check passed clean at the start. The Sumo DPM was compared with 15.7.3 and 15.7.5 (the AT
ratios, TP 0x48/0x44, GIT 19, GRSD PHC 64 with prescale 14, the PG values of Palm and Sumo, CG_SCRATCH2, the RCU sequences, Palm's
CNTL_5, the MGCG masks and disable values, TTP, TTT, DC HTO, SSTP, VC 0x30033, the +49 thermal scale, the sleep-divider minimum and
the defaults) and the Sumo, Trinity and SMU register offsets and fields with the Registers companion sections 5-7; the generated
headers were regenerated and are unchanged. Fixed: an IntegratedSystemInfo HTC limit above 206 C wrapped GNB_TT's 8 bits (HTC + 49),
which would have set the throttle temperature near 0 C; `sumo_config_from_info` now refuses it (tested). `[[nodiscard]]` was added to
the functions that report a failure through their result and lacked it (`mc_program`, `wait_for_frame`, `clock_bypass`,
`program_aspm`, `enable_pcie_gen2`, `cs_fits`, the device's `dpm_apply`/`sumo_apply`/`temperature`, the PCI function's
`config_reset`/`max_read_request`/`set_max_read_request`/`find_upstream_bridge`, `setup_message_interrupt`, the KMS `read_edid` and
`spread_for`, the Cypress ATOM spread queries). Still open: K9, K10, K12 (and their K13 steps).

Wave 2d pass 1 (K9): the BTC DPM of 15.7.1 on the Cypress engine. `generate_registers.py` now also writes `AmdEvergreenPowerTables.hpp`
from the PowerTables companion (the 36 BTC/Cayman clock-gating sequences and the four Trinity ones, the Cayman CAC weights, the BTC
engine-clock grid and blacklist). `AmdEvergreenBtcDpm.{hpp,cpp}` holds the rules: the eight adjust rules, the activity values of a UVD
state, the Lombok stutter rules and MC_PMG_AUTO_CFG, the MC register table from the VRAM_Info 2.1 table (the _LP shadows, the derived
EMRS/MRS/MRS1 entries, the valid mask; at most 16 changing registers, 20 ranges: `cy_dpm::kMaxMcEntries`), the ULV values and the
clock-gating sequences as read-modify-write. `AmdEvergreenCypressDpm` runs Barts, Turks and Caicos (`setup_btc`): the default CG
sequences before the DPM check, the VBIOS MC table instead of the S0/S1 reads, MC_PMG_AUTO_CFG, the stutter flag of a level, the ULV
state (F0, MC set 1, DC flag) with CG_ULV_CONTROL/PARAMETER, ACPI on MC set 0, the enable and disable sequences, and the BTC switch
(DisableULV and the boot state's arbiter set 0 first, the UVD soft register and the UVD activity values, EnableULV with the ULV
timings in set 0 after the switch when the new low level is the ULV level). `AmdEvergreenCypressPm` gathers the ULV state, the VBIOS
table, the three dependency tables, the DC limits, the AC maxima and the display clock, and applies the adjust rules to every state
choice with the CRTC count and the shortest vertical blank (`IAmdEvergreenCypressPmEnvironment::vblank_time_us`, from the new
`AmdEvergreenKms::min_vblank_us`); a state that is not DC-compatible is not run on battery. `AmdEvergreenDevice` creates the
controller for `DpmImplementation::Btc`, so BTC has the K13 DPM steps of the Cypress DPM. Tested in the new `AmdEvergreenBtcDpmTest`
(each rule, the grid with its 11500 entry, the dependency tables, the MC table with every refusal and bit flips, the sequences against a
register model, threads) and in `AmdEvergreenCypressDpmTest` (the BTC engine on a Lombok board: enable, SRAM, ULV, stutter, switch order
as a message log, UVD state, disable, no VBIOS table, too many registers, no ULV), `AmdEvergreenCypressPmTest` (the BTC BIOS with a
version 4 PowerPlay table and VRAM_Info 2.1 built by `tests/FakeAmdEvergreenCypressBoard.hpp`: what init gathers, switching off with a
short vertical blank and two CRTCs, the DC clamp, a 33-entry table refused, no VRAM_Info 2.1, bit flips and truncation) and
`AmdEvergreenDeviceTest` (Barts through start, suspend, resume and stop). Still open: K10, K12, the display gaps.

Wave 2 pass 2 (K10 engine): `AmdEvergreenCaymanDpm.{hpp,cpp}` is the Cayman SMC DPM of 15.7.2 with the NI structures of the Dpm
companion (section 3) and the CAC weights and clock-gating sequences of the PowerTables companion (section 2). The rules are free
functions: the CAC weight set of each device ID (XT, PRO, LE), the EDC/strobe/RTT threshold (55000 on 0x6707, else 40000), the strobe
byte, the SPLL feedback divider with 16834, the 256-entry SPLL table entry with each field checked against its mask, the R600 activity
helper and the aT words of up to eight levels (UVD targets with the 2 or 8 spacing, the fall-back pair), the TDP adjustment against the
overdrive limit, the power boost limit (near TDP x V_med^2 x 90 / (V_high^2 x 100), 0 past 32 bits, without a 128-bit division), the
scaling factor (TID_CNT x (10^9 / xclk / 10000)), the DPM2 values of each level (MaxPS, NearTDPDec 10, AboveSafeInc 5, BelowSafeInc 20,
the power-boost flag), SQ power ramping, the standardized VDDC from the CAC leakage table, a 32.32 fixed-point exp and the leakage
formula, the leakage look-up table (simplified from the PowerPlay table, or driver-calculated), and the MC register table (thirteen _LP
shadows including PMG_TIMING and MRS2, the derived EMRS/MRS/MRS1 entries, at most 32 registers, the valid mask, the packed sets). Byte
images: the 148-byte level, the 2372-byte driver state, the 3028-byte state table, the DPM2 parameters, the 1152-byte CAC table, the
2692-byte MC table and its sets. The engine runs the enable order (CG defaults, the voltage tables, the LP shadows and the VBIOS table,
spread spectrum, thermal protection, BSP/GIT/TP/TPP/SSTP, display gaps, VC, dynamic PCIe gen 2, the firmware, the six header tables,
arbiter F0 -> F1, the state table with initial/ACPI/ULV/driver states and the boot timings in arbiter set 0, the SPLL table, the arbiter
index byte, the MC table with seq_index, the CAC table, the hardware CAC manager (the CG_CAC_REGION weights, SQ_CAC_THRESHOLD,
MC_CG_CONFIG/DATAPORT to MC_ARB_CAC_CNTL), the TDP limits, the response times, the SMC start, NoDisplay, SCLK/MCLK control,
GLOBAL_PWRMGT_EN, clock gating, the thermal source), late enable, the switch order (restrict, UVD clocks first when lowering, power
containment and CAC off, Halt, uvd_enabled, the watermark threshold, the boost limit, the driver state, the MC sets, the arbiter sets
3.., Resume, SwitchToSwState, UVD clocks after when raising, CAC (CollectCAC, the long-term average, EnableCac) and TDP clamping on for
a non-UVD state, the TDP limits again under a second Halt), forcing (SetEnabledLevels / SetForcedLevels), the display change and the
disable (ResetToDefaults, the line-buffer wait, the SMC stopped, the arbiter set the table names copied back to F0). Tested in the new
`AmdEvergreenCaymanDpmTest` (each rule written again from the document, the exp and the formula against the C library, every image at
its offsets with a wrong size refused, the MC table with each limit, the enable against a Cayman XT register model with the SRAM checked
table by table, the switch as a message log with the parameters, a UVD state, forcing, the display change, late enable, disable and
enable again, the failure paths: not set up, a Cypress, no VDDC control, a bad VDDCI table, an empty or unrepresentable boot state, no
SPLL table in the header, no divider, NoDisplay refused, the TDP adjustment above the limit, no leakage table (CAC and power containment
off), no VBIOS MC table, power containment off by the board, LongTermAvg / EnableCac / TDPClampingActive / Halt refused, an SMC that
does not stop, states the table cannot hold leaving the old state running; and four threads on one engine). Still open for K10: the
controller and device wiring (the Cayman state choice and adjust rules, the PowerPlay header 5 facts and the CAC leakage table into
`NiBoard`, `DpmImplementation` for Cayman in `AmdEvergreenDevice`) and with it its K13 steps; K12's remainder; the display gaps.

Wave 2 pass 3 (K10 done): the BTC adjust rules now run on any number of levels (`btc_adjust_levels`, with the ratio limit an input:
`btc_ratio_limit` 3 on Cayman, `btc_delta_limit` 12500, `ni_dispclk_dependency` {0/0, 36000/720, 54000/810, 72000/900}); the BIOS
reading of the BTC controller is shared (`btc_read_pm_tables`, `btc_adjust_input`, `cy_pick_state` with a conversion check).
`AmdEvergreenCaymanPm.{hpp,cpp}` is the NI controller: the Cypress board facts, PowerPlay header 5 (TDP, near TDP, SQ ramping threshold,
leakage current, overdrive limit) and the CAC leakage table into `NiBoard` (`ni_board_from_powerplay`), the VBIOS MC table, the
dependency and limit tables, the boot state (one level per mode, FirmwareInfo's boot VDDC), the engine enabled, the late enable, the
state choice with `ni_state_from_power_state` and `ni_adjust_state` (the N-level rules with the 450 us / 100 us vertical blank, ratio
3, delta 12500, the 200 mV delta, the 900 mV PCIe gen 2 rule), the change in its order (rings idle, watermarks, display, switch), INFO's
clocks from `CURRENT_STATE_INDEX`, the TDP percentage, disable and resume. `AmdEvergreenDevice` runs it for `DpmImplementation::Ni`
(`cayman_pm()`, `cayman_apply()`) at 7.1 step 8, after the ring tests, in `pm_apply`, for INFO and the watermark clocks, and in the K13
steps (disabled at suspend step 1 and stop, enabled again at resume before the start-up, the profile method when it fails).
`AmdEvergreenCypressAtom` now passes a clock of 0 to ComputeMemoryEnginePLL (the SPLL table starts at sclk 0). Tests:
`AmdEvergreenCaymanPmTest` (new: the rules written again from the document on up to five levels, the conversion, init's facts on a
Cayman BIOS with a version 5 PowerPlay table, the enable with the six firmware tables, the state choice and the message order, the
clocks, disable and resume, every init failure and allocation failure, a refused switch and display message, BIOS truncation and bit
flips, four threads) and `AmdEvergreenDeviceTest` (`cayman_dpm_bring_up`: start, state choice, INFO, deferral under a firmware CRTC,
suspend, resume, the profile fall-back at resume and at start, the option off). Still open: K12's remainder, the display gaps.

Wave 2 pass 4 (K12 done): the unit check passed at the start. `AmdEvergreenIrq` now masks the Aruba thermal interrupt in
`CG_THERMAL_INT_CTRL` (0x738) over MMIO, not through the SMC window (the open gap row is updated). `AmdEvergreenTrinityDpm` was
restructured like the Sumo engine: the adjust rules (`tn_adjust_state`: the minimum and valid engine clocks, the VID mapping from
IntegratedSystemInfo's sAvail_SCLK, the thermal state, the UVD dividers, the NB P-state policy by class and channel count, deep sleep,
the watermarks) produce whole levels, and the engine only computes the dividers and writes them. New in the engine: `setup()` (SSTP in
CG_SSP and the minimum sclk DID from the fuses), the late enable (graphics clock gating with GIT and GRSD, the MGCG defaults, system
light sleep and the MGCG masks with CGTS, graphics power gating with the 25000 divider and the CG_PG_CTRL/CG_GIPOT timings, the
revision-0 override list, dynamic MGPG with PG_SIMD_Config, the fused-off render backend into SMU_SCRATCH_A, the 90 .. 120 degree
thermal range), the UVD DPM states (the states register from the DENTIST divider ids, the UVD interval, CG_MISC_REG, UVD_DPM_Config,
power gating off around the change, before or after the levels by the direction of the change), forcing (N_LevelsDisabled), the DC CAC
window, the disable order with the gating undone in reverse. `AmdEvergreenTrinityPm.{hpp,cpp}` is the controller: IntegratedSystemInfo
crev 7 into `TnBoardFacts` (`tn_board_from_info`), FirmwareInfo's display clock for DC CAC, HW_REV, the state choice with
`cy_pick_state`, the change in its order (rings idle, watermarks, set_state), the display count, the power source with BAPM, disable and
resume. `AmdEvergreenDevice` runs it for `DpmImplementation::Trinity` (`trinity_pm()`, `trinity_apply()`) at 7.1 step 8, after the ring
tests (late enable and state choice), in `pm_apply`, for INFO and the watermark clocks, and in the K13 steps, with the profile method
when it fails. Tests: `AmdEvergreenTrinityDpmTest` (rewritten for the new engine: the rules and tables written again from the
document, the adjust rules, set-up, the enable order, late enable with the default and the full option set, disable, the state change
with NB P-states, BAPM and UVD transitions, forcing, the thermal range, every failure, four threads), `AmdEvergreenTrinityPmTest` (new:
the board facts and refusals, the conversion, the life cycle on a made-up Trinity BIOS with `tests/FakeAmdEvergreenTrinityBios.hpp`,
every init and allocation failure, BIOS truncation and bit flips, three threads), `AmdEvergreenDeviceTest` (`trinity_dpm_bring_up`:
start, state choice, INFO, suspend, resume, the profile fall-back at resume and at start, the option off, no engine PLL, no
IntegratedSystemInfo). Still open: the Trinity VCE states (open gap), the display gaps.

Wave 2 pass 5 (the unit check passed at the start). EDID standard timings and CVT 3-byte codes become modes:
`AmdEvergreenTimingFormula.{hpp,cpp}` is VESA CVT 1.2 (standard and reduced blanking) and GTF 1.1 (default and secondary curve) in exact
integer arithmetic (no floating point in kernel code), and `AmdEvergreenModes` now reads the standard timings of bytes 38-53 and of the
0xFA descriptors (DMT 1.0 rev 13 first, with the explicit DMT timings and the DMT modes DMT defines by CVT; else CVT on EDID 1.4; else
GTF on an earlier EDID that sets "default GTF", on the range-limits descriptor's secondary curve from its start frequency) and the CVT
3-byte codes of the 0xF8 descriptor (one mode per supported rate). Tests: `AmdEvergreenTimingFormulaTest` (new: the published CVT, CVT-RB
and GTF modes of the common sizes, the duty-cycle floor, the refused inputs, the DMT table at its nominal rates, a sweep of sizes and
rates) and `AmdEvergreenModesTest` (the standard-timing rules per EDID revision, the aspect codes, unused codes, the range-limits
descriptor, the CVT codes with reserved bits, the whole list's order and duplicates, and every truncation and bit flip of an EDID with
all of them). Aruba DisplayPort audio gets its DP VCO frequency (`dp_vco_of`: FirmwareInfo's raw default display clock, 600 MHz below
539 MHz; `AmdEvergreenKmsTest`). The Trinity VCE states are used: `AmdEvergreenTrinityPm::set_vce_active` applies the PowerPlay VCE
state 0 (its engine clock and the VCE clock/voltage limit's voltage index as floors of every level, `tn_adjust_state`), and after the
engine change sets the VCE clocks with medium-grain gating off (gating on and the clocks to 0 when VCE goes idle) through
`IAmdEvergreenVceClockControl`, which `AmdEvergreenDevice` attaches while its VCE rings run (`trinity_set_vce_active`). Tests:
`AmdEvergreenTrinityDpmTest` (the floors, the thermal state, an unmappable floor), `AmdEvergreenTrinityPmTest` (the limit lookup, the
level from a BIOS with an extended-header VCE table, the life cycle with the clock control, a clock failure retried, a refused change,
detaching, resume, no table, a bad state, every bit flip of the BIOS), `AmdEvergreenDeviceTest` (Aruba with VCE firmware and the VCE
BIOS: ECCLK follows the state; no rings: NoVce). Outputs behind a DDC/data router are driven (RadeonKmsCore 12.11): `AmdEvergreenOutputs`
keeps the router of the connector's position (`ddc_router_of`: its I2C address, the DDC and clock/data mux pins and states) with its
I2C line from GPIO_I2C_Info, `AmdEvergreenDisplayLinks::router` gives that line, `AmdEvergreenKms` switches the router's DDC path
before every DDC read of a probe (a switch that fails skips the read and counts in `router_errors`, so another connector's monitor is
never read) and the clock/data path in the prepare hook `select_router_port`; a router without an I2C record or with an unknown line
stays refused. Tests: `AmdEvergreenOutputsTest` (a board with a router object table: the HDMI connector's position, no I2C record, an
unknown line, the conversion, every bit flip of the router table) and `AmdEvergreenKmsTest` (the expander's direction and output
registers after the probe and the mode set, no clock/data record, a router that does not answer, no router line). Still open: outputs
behind a Nutmeg or Travis bridge.

Wave 2 pass 6 (the unit check passed at the start). Outputs behind an external encoder are driven. `AmdEvergreenOutputs` keeps the
external encoder's instance (`bridge_enum`, the object id's enum: ENCODER1-3 of ExternalEncoderControl 2.3); `dp_bridge()` marks a Nutmeg
or Travis, `bridge_usable()` an instance of 1 to 3 behind an encoder on the chip, and only an external encoder that is not usable is
refused now. `AmdEvergreenKms`: the start-up runs RadeonKmsCore's encoder INIT with the external encoder (ENCODER_INIT with the connector
id on DCE4.1/DCE6.1); detection through a DP bridge (RadeonKmsCore.Platform 5) reads the bridge's DPCD over its AUX (the link, DPCD 0x00D
for the panel mode), runs the bridge's DDC_SETUP (only with ExternalEncoderControl 2.3, the first revision with the action; a failure
skips the read and counts in `bridge_errors`), reads the monitor's EDID over the bridge's AUX, and on a VGA connector with no EDID runs
the bridge's DACLOAD_DETECTION on a forced probe (BIOS_0's bits of the connector's CRT device); a panel behind a Travis is connected by the
BIOS panel or its EDID. The mode checks take the bridge's link (a Nutmeg fixed at 2.7 Gbit/s, lanes searched; an LVDS panel mode must
also fit the link). The mode set drives the digital encoder in DP mode (`dp_bridge` of the encoder mode), with the external encoder's
instance and the bridge's object id in the encoder state (ENCODER_SETUP on DCE4.1/DCE6.1, ENABLE last at DPMS on, DISABLE first at DPMS
off, the Travis panel's sink D3 after the transmitter is off before DCE5: RadeonKmsCore's sequences), SelectCRTC_Source CRT or LVDS for
the bridge, the bridge's id to AdjustDisplayPll 1.3, the link from `dp_link_config` with the Nutmeg rule and the panel mode internal DP1
(internal DP2 with DPCD 0x00D bit 0, which also writes 0x10A in training). Another external encoder (not a DP bridge) gets its
instance in the encoder state, so its ENABLE/DISABLE run in the DPMS order with the connector's own encoder mode and lanes, and is
detected by its connector's rules. `AmdEvergreenDisplayStack` builds an AUX engine for a connector behind a DP bridge (its I2C record is
the bridge's AUX channel). Tests: `AmdEvergreenOutputsTest` (the bridges board of `tests/FakeAmdEvergreenBios.hpp`: a Nutmeg VGA on
UNIPHY2 link A, a Travis LVDS on UNIPHY2 link B with a fourth DDC line; instances 2, 0 and 4, another external encoder, a bridge
alone; every truncation and bit flip of that object table) and `AmdEvergreenKmsTest` (`test_bridges` on a Sumo: ENCODER_INIT of both
bridges, DDC_SETUP before the EDID read with its link bits, the analog sink, the Nutmeg's 2.7 Gbit/s whatever its DPCD says and a mode
one lane cannot carry, the mode-set order DIG SETUP, SETUP_PANEL_MODE (DP1, then DP2 with 0x10A), ENCODER_SETUP, transmitter enable,
the bridge's ENABLE last with its clock, lanes and depth, SelectCRTC_Source CRT and LVDS, AdjustDisplayPll's bridge id, the DISABLE
before the transmitter's, D3 before the transmitter for the VGA and after it for the Travis panel, load detection forced and not, the
wrong device's load bits, a failing DDC_SETUP, a bridge without AUX, ExternalEncoderControl 2.1 without DDC_SETUP, a Cypress without
ENCODER_INIT/ENCODER_SETUP, an unaddressable instance refused; `test_other_external_encoder`: ENABLE/DISABLE with ENCODER2, the DVI
mode and four TMDS lanes on the HDMI path). Checked by mutation: with the Nutmeg rule removed ten checks fail.

Review after wave 2 pass 6: the unit check passed clean at the start (48 tests, 0 warnings on all three architectures) and the
generated headers were regenerated with no difference. Spot-checked against the document: the 14.3 source ids, the 8.1 file names,
image sizes and SMC byte counts, the 15.7.5 Sumo service-request and Trinity mailbox and mutex sequences and registers, the 15.6
temperature read-outs, the 12.3 HPD registers and init values, the 12.4 `mc_stop` registers and DIG offsets, and the RadeonKmsCore
bridge rules (Nutmeg rate, panel mode DP1/DP2, Travis D3 order). `AmdEvergreenKmsTest` and `AmdEvergreenIrqTest` run clean under
TSan. Fixed: `AmdEvergreenTrinityDpm::enable` checked the sclk DPM interval only after writing level 0, VC, the activity-monitor
start and the thermal throttle (TTT, TT_EN), so a missing `PM_TP` left the throttle on without DPM (the following `disable()` saw DPM
off and undid nothing); it now refuses before any write, `AmdEvergreenTrinityPm` treats it as a refusal, and
`AmdEvergreenTrinityDpmTest` checks that nothing was written.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Registers companion (all eight sections), GoldenRegisters companion (all five sections), Dpm section 5, main 1.2 | `generate_registers.py` → `AmdEvergreenRegisters.hpp`, `AmdEvergreenTables.hpp` | compiled by every source and test; `AmdEvergreenChipTest` checks the device table against RadeonKmsCore's | complete |
| Constants of the main document that no companion row carries (rv770d.h / r600d.h registers: SMC window, VGA control) | `AmdEvergreenDefs.hpp` | used by the tests below | complete |
| 1.1-1.3, 3.4, 8.1 (names and sizes), 13.1 (UVD chip ids), 7.3 (table choice) | `AmdEvergreenChip.{hpp,cpp}` | `AmdEvergreenChipTest` | complete |
| 6.1 indirect windows, 6.4 READ_REG whitelist | `AmdEvergreenWindows.{hpp,cpp}` | `AmdEvergreenWindowsTest` (threads) | complete |
| 7.3 golden registers, 7.4 HDP surfaces | `AmdEvergreenInit.{hpp,cpp}` | `AmdEvergreenInitTest` | complete |
| 7.2 (max read request), 7.5, 5.3, 9.5 (tile_config) | `AmdEvergreenGpuInit.{hpp,cpp}` | `AmdEvergreenGpuInitTest` | complete |
| 8.1-8.5 firmware loading and the four loaders | `AmdEvergreenFirmware.{hpp,cpp}`, `AmdEvergreenMicrocode.{hpp,cpp}` | `AmdEvergreenFirmwareTest` (truncation and bit flips), `AmdEvergreenMicrocodeTest` | complete |
| 8.3 RLC buffers | `AmdEvergreenRlc.{hpp,cpp}` | `AmdEvergreenRlcTest` (allocation failure at every index) | complete |
| 9.1, 9.2, 12.4 | `AmdEvergreenMc.{hpp,cpp}` | `AmdEvergreenMcTest` | complete |
| 9.3 GART | `AmdEvergreenGart.{hpp,cpp}` | `AmdEvergreenGartTest` | complete |
| 10.3, 10.4 | `AmdEvergreenCp.{hpp,cpp}` | `AmdEvergreenCpTest` | complete |
| 10.2, 10.5, 10.6 (PM4 builders, IB, fence, semaphore, GFX VM flush) | `AmdEvergreenPm4.hpp` | `AmdEvergreenSubmitTest` (exact words) | complete |
| 10.8 DMA engines | `AmdEvergreenDma.{hpp,cpp}` | `AmdEvergreenDmaTest` (exact writes and words; ring and IB tests on the DMA model, `tests/FakeAmdEvergreenEngines.hpp`) | complete |
| 10.1, 10.5, 10.6 ring pointers, scratch and fence sources, `IAmdRadeonCpPackets` | `AmdEvergreenSubmit.{hpp,cpp}` | `AmdEvergreenSubmitTest` (ring and IB tests through RadeonKmsCore's scheduler on the CP model, `tests/FakeAmdEvergreenSubmitBoard.hpp`; lockup) | complete |
| 14, 14.1-14.3, 9.4 (fault decode) | `AmdEvergreenIrq.{hpp,cpp}` | `AmdEvergreenIrqTest` (every source id, overflow, wrap, two cores draining while a producer fills) | complete |
| 10.7 VM-mode checker (GFX opcodes and register whitelist, DMA packet table) | `AmdEvergreenVmCheck.{hpp,cpp}` | `AmdEvergreenVmCheckTest` (every opcode, the 107 registers, truncation at every length, random bit flips) | complete |
| CommandChecker companion: safe lists (6), surface model (1, 2), per-register rules (3), packet rules (4), DMA rules (5), vertical-line wait | `generate_registers.py` → `AmdEvergreenSafeRegisters.hpp`, `AmdEvergreenCsSurface.{hpp,cpp}`, `AmdEvergreenCsCheck.{hpp,cpp}` | `AmdEvergreenCsCheckTest` (surface table with hand-worked alignments and sizes in every mode, the safe bitmap against both generated lists for every dword register, every handler and packet with the exact patched words, colour/depth/stencil/HTILE/stream-out/texture size checks with one byte too few, the linear slice rewrite, the vertical-line wait for an enabled, a disabled and an unknown CRTC, every DMA form with relocation order, truncation at every length and random bit flips on both chip generations) | complete |
| 9.5 tiling and surface layout | `AmdEvergreenSurface.{hpp,cpp}` | `AmdEvergreenSurfaceTest` (hand-worked layouts in every mode, MSAA, stencil plane, codes, constraints, a random sweep) | complete |
| 15.1-15.3, 6.2 (soft-reset read-backs) | `AmdEvergreenReset.{hpp,cpp}` | `AmdEvergreenResetTest` (every status bit on both paths, display hang test, register sequences, PCI reset failures, the policy) | complete |
| 15.4, 15.5, 15.6 | `AmdEvergreenPcie.{hpp,cpp}` | `AmdEvergreenPcieTest` | complete |
| 12 (EDID timings and sink facts for the mode list) | `AmdEvergreenModes.{hpp,cpp}`, `AmdEvergreenTimingFormula.{hpp,cpp}` | `AmdEvergreenModesTest` (DTD decode and the refused kinds, the timing list with CTA DTDs, established modes, standard timings, the 0xFA and 0xF8 descriptors and duplicates, the sink facts, every truncation and bit flip); `AmdEvergreenTimingFormulaTest` (CVT, CVT-RB, GTF, the DMT table) | complete |
| 18 step 15, AtomBios.md 12.2-12.4, 12.15 (outputs) | `AmdEvergreenOutputs.{hpp,cpp}` | `AmdEvergreenOutputsTest` (merged DVI-I, link B, HBR2 record, DDC lines, pins, shared DDC, names, no table, every truncation and bit flip) | complete |
| 12 through RadeonKmsCore 12.6-12.12 (mode setting, detection), DriverArchitecture 3.14 (the screen) | `AmdEvergreenKms.{hpp,cpp}`, `AmdEvergreenScreen.{hpp,cpp}`, `AmdEvergreenDisplayStack.{hpp,cpp}` | `AmdEvergreenKmsTest` (start-up, detection, checks, the table order, refusals, DP training, suspend/resume, the screen, threads, routers, the Nutmeg and Travis bridges, another external encoder); `AmdEvergreenOutputsTest`; `AmdEvergreenRegistrationTest`, `AmdEvergreenDeviceTest` (built with the display) | complete (a router without its I2C record, an external encoder without an addressable instance: open gaps) |
| 12.2 (FMT; flip through RadeonKmsCore's scan-out), 12.3, 12.5 (line buffer and DMIF) | `AmdEvergreenDisplay.{hpp,cpp}` | `AmdEvergreenDisplayTest` | complete |
| 12.6 HDMI/DP audio, ACR, AVI, ELD, audio pin | `AmdEvergreenAudio.{hpp,cpp}` | `AmdEvergreenAudioTest` (the exact HDMI-with-audio and DP sequences on Cypress and Barts, every DTO step, deep colour, calculated N/CTS against an independent reduction with the out-of-range count, HDMI without audio, the DCE4.1 DENTIST divider codes, HDMI/DP enables and mute, the shared pin from six threads, refusals: bad encoder, CRTC, an infoframe truncated at every length and with bit flips; Aruba through the DCE6 set's endpoint pair); `AmdEvergreenDeviceTest` (pin off after start and suspend) | complete (called from `AmdEvergreenKms`'s mode sets) |
| 12.5 bandwidth, latency, watermarks, priority marks | `AmdEvergreenWatermark.{hpp,cpp}` | `AmdEvergreenWatermarkTest` (a hand-worked 1080p case, a sweep against a double-precision reference, caps and refusals, the register sequences on Barts, Aruba and Sumo, the whole update) | complete (called after every mode set and clock change) |
| 13.1 UPLL, IGP UVD clocks, ATOM engine PLL; 13.2 VCE clock; 13.1 UVD ring packets | `AmdEvergreenUvdClocks.{hpp,cpp}`, `AmdEvergreenSubmit.{hpp,cpp}` | `AmdEvergreenUvdClocksTest` (the exact CG_UPLL_FUNC_CNTL sequence, dividers against a search, every failure; ATOM revisions; Palm, Sumo, Aruba clocks; VCE; the packet forms on five chips) | complete |
| 13.2 VCE (Aruba): buffer, two rings, bring-up, MGCG, IB tests; VCE ring packets | `AmdEvergreenVce.{hpp,cpp}`, `AmdEvergreenSubmit.{hpp,cpp}`, `AmdEvergreenDevice.{hpp,cpp}` | `AmdEvergreenDeviceTest` (Aruba with `tests/FakeAmdEvergreenVce.hpp`: buffer, ring registers, key selector, ECCLK, ring and IB tests on both rings with fences in the write-back slots, suspend/resume; no signature entry, rejected signature, VCPU not loading, rings not running, fences lost, no engine PLL, no room; every allocation failure) | complete (no submission path but the IB test: open gap) |
| 9.3 GART table in VRAM, 9.4 VM page-table memory and updates | `AmdEvergreenGartTable.{hpp,cpp}` | `AmdEvergreenGartTableTest` (entry encoding, RadeonKmsCore's GART on three chips, flush failure, the VRAM pool with four threads, a VM update executed by the DMA model) | complete |
| 7.1, 7.2, 15.8, 15.6, 17 (INFO facts and state) | `AmdEvergreenDevice.{hpp,cpp}` | `AmdEvergreenDeviceTest` (five chips on `tests/FakeAmdEvergreenBoard.hpp`, where the engines reach memory only through the GART; step order; failure at every step and every allocation; suspend/resume; INFO queries; polling; threads; UVD up on five chips with the UVD model `tests/FakeAmdEvergreenUvd.hpp`, and off for each failure) | complete |
| 4 (BARs), 15.3 config reset, 15.4 link facts, 15.5 capability, 18 steps 1-2 | `AmdEvergreenPci.{hpp,cpp}`, `AmdEvergreenRegistration.{hpp,cpp}` | `AmdEvergreenRegistrationTest` (patterns, BAR sizing, the ROM and a made-up ATOM image whose ASIC_Init posts the card, full start on three chips, failures before the device; the MSI: capability address and data, the line attached and detached, RPTR_REARM, polling without a capability, a message line or an APIC id, a failed start leaving MSI off; DMA ownership claimed and released) | complete (display() on x86-64 only: R1) |
| 15.7 Cypress DPM (R600R700.Dpm.md 7, Dpm companion 1-4); VRAM_Info 1.4, GPIO voltage objects | `generate_registers.py` → `AmdEvergreenSmcLayout.hpp`, `AmdEvergreenRv7xxRegisters.hpp`; `AmdEvergreenCypressDpm.{hpp,cpp}`, `AmdEvergreenCypressAtom.{hpp,cpp}` | `AmdEvergreenCypressDpmTest` (the level rules against the documents, the byte images at the companion offsets, the enable order as a write log, SRAM contents, the state change, forcing, display change, late enable, disable; Juniper and Cedar; every failure path; VRAM_Info truncation at every length and bit flips; the board from a made-up BIOS; threads) | complete |
| 15.7 Cypress DPM in the device: the BIOS and chip facts, the state choice, the change order, the display change, 15.8 DPM steps | `AmdEvergreenCypressPm.{hpp,cpp}`, `AmdEvergreenDevice.cpp` | `AmdEvergreenCypressPmTest`, `AmdEvergreenDeviceTest` (DPM cases, `tests/FakeAmdEvergreenCypressBoard.hpp`) | complete |
| 15.7.1 BTC DPM (PowerTables 1 and 3): adjust rules, ULV, MC register table, stutter, switch order, clock gating; in the device | `generate_registers.py` → `AmdEvergreenPowerTables.hpp`; `AmdEvergreenBtcDpm.{hpp,cpp}`, `AmdEvergreenCypressDpm.{hpp,cpp}`, `AmdEvergreenCypressPm.{hpp,cpp}`, `AmdEvergreenKms.cpp` (`min_vblank_us`), `AmdEvergreenDevice.cpp` | `AmdEvergreenBtcDpmTest` (threads), `AmdEvergreenCypressDpmTest`, `AmdEvergreenCypressPmTest`, `AmdEvergreenDeviceTest` | complete (reference-resolved facts: open gaps) |
| 15.7.2 Cayman DPM (Dpm companion 3, PowerTables 2): SMC tables, arbiter sets, SPLL table, power containment, SQ ramping, CAC, MC register table | `AmdEvergreenCaymanDpm.{hpp,cpp}` (on `AmdEvergreenSmcLayout.hpp`, `AmdEvergreenPowerTables.hpp`) | `AmdEvergreenCaymanDpmTest` (rules, images, MC table limits, enable/switch/UVD/force/display/disable on a Cayman XT register model, failure paths, threads) | complete (K10) |
| 15.7.2 Cayman DPM in the device: NiBoard from PowerPlay header 5 and the CAC leakage table, the N-level adjust rules, the state choice and change, 15.8 DPM steps | `AmdEvergreenCaymanPm.{hpp,cpp}`, `AmdEvergreenBtcDpm.cpp` (`btc_adjust_levels`), `AmdEvergreenCypressPm.cpp` (shared BIOS reading), `AmdEvergreenDevice.cpp` | `AmdEvergreenCaymanPmTest`, `AmdEvergreenDeviceTest` | complete (K10); never run on hardware |
| 15.7 profile method, method selection, power states | `AmdEvergreenPowerStates.{hpp,cpp}`, `AmdEvergreenPm.{hpp,cpp}`, `AmdEvergreenDevice.{hpp,cpp}` | `AmdEvergreenPmTest` (selection rules and quirk boards, PPLib states on discrete and Sumo layouts, legacy/malformed/truncated tables, the exact ATOM call and CRTC sequences of each profile change); `AmdEvergreenDeviceTest` (the bring-up step, deferral, resume, stays-off cases, allocation failures) | complete |
| 15.7.3 Sumo DPM (Palm, Sumo, Sumo2) | `AmdEvergreenSumoDpm.{hpp,cpp}`, `AmdEvergreenSumoPm.{hpp,cpp}`, `AmdEvergreenDevice.{hpp,cpp}` | `AmdEvergreenSumoDpmTest` (the register-level engine), `AmdEvergreenSumoPmTest` (IntegratedSystemInfo, the state choice, the life cycle, failures, truncation, bit flips, threads), `AmdEvergreenDeviceTest` (the bring-up, suspend/resume, fall-backs) | complete (reference-resolved facts: open gaps) |
| 15.7.4, 15.7.5 Trinity DPM (Aruba) | `AmdEvergreenSmu.{hpp,cpp}`, `AmdEvergreenTrinityDpm.{hpp,cpp}`, `AmdEvergreenTrinityPm.{hpp,cpp}`, `AmdEvergreenDevice.{hpp,cpp}` | `AmdEvergreenTrinityDpmTest` (the mailbox, the mutex, the rules, the adjust rules, the engine sequences), `AmdEvergreenTrinityPmTest` (IntegratedSystemInfo crev 7, the state choice, the life cycle, failures, truncation, bit flips, threads), `AmdEvergreenDeviceTest` (the bring-up, suspend/resume, fall-backs) | complete (reference-resolved facts: open gaps) |
| StateRegisters companion; 11.1, 11.1a (start-of-stream state), GPR allocation modes | `generate_registers.py` → `AmdEvergreenStateRegisters.hpp`, `AmdEvergreenStartState.{hpp,cpp}` | `AmdEvergreenStartStateTest` (the IB decoded into a register model for all 13 families against literal values of both tables; runs of 13, 5 and 7 registers; Caicos; stream-out; packing and refusals; every GPR transition and the config words) | complete (not submitted before G8) |
| 11.2-11.5 (colour, RAT and depth targets, DB control, MSAA, blend, rasterizer, scissor and cliprect workarounds) | `AmdEvergreenFramebuffer.{hpp,cpp}` | `AmdEvergreenFramebufferTest` (hand-computed register values on Cypress, Barts and Cayman; surface layouts from `layout_surface`; PM4 round trip; every refusal writes nothing) | complete (not submitted before G8) |
| 11.6-11.8 (program registers, stage enables, constant buffers, resource and sampler partitions, texture/buffer resources, samplers, cache flushes) | `AmdEvergreenShaderState.{hpp,cpp}` | `AmdEvergreenShaderStateTest` (hand-computed words on Cypress, Cedar and Cayman; every refusal writes nothing) | complete (not submitted before G8) |
| 11.9 compute start state and dispatch | `AmdEvergreenCompute.{hpp,cpp}` | `AmdEvergreenComputeTest` (whole IBs on Cypress, Cedar and Cayman; LDS limits; refusals write nothing and leave the flusher unchanged) | complete (not submitted before G8) |
| 11.11 queries, predication, stream-out; 11.13 GDS append counters | `AmdEvergreenQueries.{hpp,cpp}` | `AmdEvergreenQueriesTest` (exact words of every packet on Cypress and Cayman; occlusion blocks with a disabled and an unlanded backend, spans adding up; timer ticks and nanoseconds; stream-out statistics and overflow on any stream; pipeline counters; truncated blocks, missing fences, counters going backwards; every refusal writes nothing) | complete (not submitted before G8) |
| 11.10 and the Opcodes companion: the instruction words, the assembler, the TGSI compiler | `generate_registers.py` → `AmdEvergreenOpcodes.hpp`, `AmdEvergreenIsa.{hpp,cpp}`, `AmdEvergreenShaderBackend.{hpp,cpp}` | `AmdEvergreenIsaTest` (hand-worked words of whole programs on both paths, slots, literals, kcache, swizzles, fetch clauses, flow, every refusal), `AmdEvergreenShaderBackendTest` (every TGSI instruction run on the shader-core model on Cypress, Cedar and Cayman against the host; inputs, textures, kill, flow, exports, metadata, refusals) | complete (not submitted before G8) |
| 11.12 tessellation | `AmdEvergreenTessellation.{hpp,cpp}` | `AmdEvergreenTessellationTest` (hand-worked layouts with and without a hull shader and with two patches, register values, wavefronts, the constant buffer, refusals leaving outputs untouched) | complete (not submitted before G8) |
| 4.3 of the driver architecture, 11 (the 3D device: resources, recording, translation, submission) | `AmdEvergreenGraphicsDevice.{hpp,cpp}`, `AmdEvergreenGraphicsBackend.{hpp,cpp}` | `AmdEvergreenGraphicsDeviceTest` (every IB parsed into per-draw register state on five families; targets, clears, programs, constants, vertex and texture resources, samplers, blend, depth/stencil, raster, viewport and scissor, draw packets; the programs run on the shader-core model; present; refusals and failures; the mid-submit flush), `AmdEvergreenDeviceTest` (GTT binding through the GART, the IBs on the CP model, suspend/resume), `AmdEvergreenRegistrationTest` (`graphics_device()`, `shader_backend()`) | complete for what `info()` offers (no device on AArch64; present needs H5's display) |
| Everything else | - | - | open (checklist) |

## Checklist

Derived from section 18 and from every other section, in bring-up order. `[x]` done and tested; `[ ]` open.

### A. Identification and generated constants
- [x] A1 Family from the PCI device ID (1.2), generated from the document; mobility and IGP flags; cross-check with RadeonKmsCore's table.
- [x] A2 Per-device rules (1.3): Sumo SIMD count, the four Aruba configurations, Devastator/Scrapper golden choice.
- [x] A3 Per-chip configuration (3.4): engines, pipes, SIMDs, backends, GPRs, threads, stack, SX sets, export sizes, contexts, CF
  instructions, FIFO sizes, golden `GB_ADDR_CONFIG`, TCC count; the predicates of 1.1 (DCE4/4.1/5/6.1, Cayman path, UVD, VCE,
  40-bit MC, write-back always on); CRTC count.
- [x] A4 Register constants generated from the Registers companion (sections 1-8).
- [x] A5 Tables generated from the GoldenRegisters companion and Dpm section 5.
- [x] A6 Firmware file names and sizes (8.1); UVD chip ids (13.1).

### B. Register access
- [x] B1 Indirect windows (6.1): CG, PIF PHY0/1, RCU and TN SMC through RadeonKmsCore's pairs; the dGPU SMC SRAM window (byte address,
  `AUTO_INC_DIS`, one lock) with SRAM-limit refusal.
- [x] B2 READ_REG whitelist (6.4), with the DMA1 copy on the Cayman path.
- [x] B3 Posting read-backs (6.2) in every sequence that needs one: interrupt enable (SRBM_STATUS read, J2), the ring WPTR read-back
  (F5), the soft-reset register read-backs (K2, `AmdEvergreenResetTest`) and the flip's low-address read-back (RadeonKmsCore's
  `AmdRadeonScanout::flip`, checked on an Evergreen chip in `AmdEvergreenDisplayTest`).

### C. Initialization
- [x] C1 Golden registers per chip and order (7.3), with the document's apply rule.
- [x] C2 HDP surface registers zeroed (7.4).
- [x] C3 `gpu_init` Evergreen path (7.5 steps 1-24).
- [x] C4 `gpu_init` Cayman-path differences (7.5).
- [x] C5 `tile_config`, render-backend fuse straps (5.3) and `CC_RB_BACKEND_DISABLE` walk, all-disabled rule, backend remap, SIMD
  count, IGP backend-map rule (both senses).
- [x] C6 PCIe maximum read request fix (7.2), through an interface onto the PCI capability.
- [x] C7 Start-up sequence (7.2) and one-time set-up (7.1) as one ordered bring-up with rollback (`AmdEvergreenDevice`). Steps that
  belong to open items are left out and named in the code: DPM init (7.1 step 8: the Cypress, BTC, NI, Sumo and Trinity DPMs of K8-K12, the profile method where none is selected or it fails, K7). UVD (7.2 step 9) joined in pass 5 (I1).

### D. Firmware
- [x] D1 Load PFP/ME/RLC/MC/SMC files through `IFirmwareSource`, size checks, big-endian words (8.1).
- [x] D2 CP microcode load (8.2) for both paths.
- [x] D3 RLC load (8.3): discrete and IGP, Aruba load balancing only with every SIMD active.
- [x] D4 RLC save/restore buffer (8.3).
- [x] D5 RLC clear-state buffer (8.3).
- [x] D6 MC sequencer firmware (8.4): GDDR5 and not-running test, I/O debug table, training wait.
- [x] D7 SMC upload (8.5): reset and clock stop, SRAM clear, big-endian copy with partial dword merge, vectors, start, running test,
  messages, wait for inactive, firmware-header table locations.

### E. Memory
- [x] E1 VRAM sizing (9.1): channel width, channel count, bus width, `CONFIG_MEMSIZE` units, Aruba carve-out offset.
- [x] E2 `mc_stop` / `mc_resume` (12.4), with the DCE5 DP SST stream stop and the EFI CRTC workaround.
- [x] E3 `mc_program` (9.2), with and without AGP; Fusion `MC_FUS_VM_FB_OFFSET`.
- [x] E4 Evergreen GART enable, TLB flush with the failure response, disable (9.3).
- [x] E5 Cayman GART enable (context 0 and contexts 1-7 with the saved bases), flush, disable with the base save (9.3, 15.8).
- [x] E6 VM (9.4): page-directory flush packets of the GFX and DMA rings, the fault interrupt decode (client ids) and clear.
- [x] E7 Tiling and surface layout (9.5): every array mode, 2D parameter choice, stencil plane, constraints.
- [x] E8 GART entry writing through RadeonKmsCore's `IAmdRadeonGartHardware` and the VM page-table memory (`AmdEvergreenGartTable`,
  `AmdEvergreenVramPool`, `submit_vm_update`).

### F. Submission
- [x] F1 Write-back page layout and ring sizes (10.1).
- [x] F2 PM4 packet builders (10.2): headers, CP_DMA copy/clear/GDS load (chunked), SET_APPEND_CNT, PFP_SYNC_ME.
- [x] F3 CP start (10.3): ME_INITIALIZE, release halts, clear state with the default stream, EG extra constants.
- [x] F4 `cp_resume` (10.4) for both paths.
- [x] F5 Indirect buffers (10.5) for both paths.
- [x] F6 Fences, semaphores and the GFX-ring VM flush (10.6).
- [x] F7 VM-mode command checker (10.7): GFX and DMA IBs, the 107-register whitelist.
- [x] F8 DMA engines (10.8): resume, stop, every packet, fence, IB padding, VM flush, page-table updates, ring test.
- [x] F9 Relocation-path command checker (CommandChecker companion): surfaces, per-register and per-packet rules, DMA rules, safe lists
  (`cs_check_gfx_ib`, `cs_check_dma_ib`, `cs_register_safe`; the lists generated from section 6).
- [x] F10 Ring and IB tests through RadeonKmsCore's submission layer.

### G. Rendering and compute (section 11; a 3D device over the CP)
- [x] G1 Start-of-stream state (11.1, 11.1a) and the GPR allocation modes: `build_start_state`/`emit_start_state` and
  `AmdEvergreenGprAllocator` in `AmdEvergreenStartState`.
- [x] G2 Colour buffers, depth/stencil, HTILE (11.2, 11.3): `AmdEvergreenFramebuffer` (colour, RAT, depth and null-depth targets,
  target/shader masks, DB control words, polygon offset).
- [x] G3 Multisampling (11.4), blend/rasterizer/viewport and scissor workarounds (11.5): `AmdEvergreenFramebuffer`.
- [x] G4 Shader stages and the fetch-resource partition (11.6), resources and samplers (11.7), cache flushes (11.8):
  `AmdEvergreenShaderState` (program registers, VGT_SHADER_STAGES_EN, constant buffers, resource and sampler blocks, texture and
  buffer resources, samplers with register border colours, `AmdEvergreenCacheFlusher` with the Cayman DEALLOC_STATE rule).
- [x] G5 Compute dispatch (11.9): `AmdEvergreenCompute` (the start state of both paths with CLEAR_STATE under VM, the dispatch in two
  halves around the caller's CS bindings, the compute bit on every packet, wavefronts, LDS limits, Cayman's DEALLOC_STATE).
- [x] G6 Shader bytecode (11.10, Opcodes companion): a shader backend for VLIW5 and VLIW4: `AmdEvergreenOpcodes.hpp` (generated),
  `AmdEvergreenIsa` (the assembler) and `AmdEvergreenShaderBackend` (the TGSI compiler, `gpu::IShaderBackend`, vertex and fragment).
- [x] G7 Queries, conditional rendering, stream-out (11.11); tessellation (11.12); GDS counters (11.13): `AmdEvergreenQueries`
  (occlusion blocks with disabled backends, timers, stream-out statistics per stream and over all streams, pipeline statistics, the
  fences and the CPU result side; SET_PREDICATION per result block with CONTINUE and the inverted overflow sense; stream-out buffers,
  enables, start/append/stop packets, the flush and draw-auto; append counters loaded, stored and waited for on both paths) and
  `AmdEvergreenTessellation` (VGT_TF_PARAM, the LDS layout with and without a hull shader, VGT_LS_HS_CONFIG, SQ_LDS_ALLOC, the
  LDS-info constant buffer, the per-draw writes). Not submitted before G8.
- [x] G8 `graphics::IGraphicsDevice` over the above: `AmdEvergreenGraphicsDevice` (GTT buffers, linear colour and 1D-tiled depth/stencil
  images, TGSI pipelines, recorded command buffers translated into GFX IBs, CP_DMA clears, the mid-submit flush, present to the
  display set on the backend) on `AmdEvergreenGraphicsBackend` (client GTT through the GART, the GFX ring's scheduler), offered by
  the instance's `graphics_device()` with `shader_backend()`. The gaps are listed below (AArch64, present before H5, the features
  `info()` leaves out).

### H. Display
- [x] H1 Primary surface, page flip, FMT dithering (12.2): the surface words and the flip are RadeonKmsCore's `AmdRadeonScanout` (DCE4
  path; the flip sequence is checked here on Cypress), FMT is `program_fmt`.
- [x] H2 Hot-plug detect (12.3).
- [x] H3 Line buffer split, DMIF, watermarks for DCE4/4.1/5 and DCE6.1 (12.5): `line_buffer_adjust`, and `compute_crtc_watermarks`,
  `program_crtc_watermarks`, `bandwidth_update` in `AmdEvergreenWatermark` (integer fixed point; no floating point in kernel code).
- [x] H4 HDMI and DP audio, ACR, AVI, ELD (12.6): `AmdEvergreenAudio` (the DCE4 set on Evergreen, DCE4.1 and DCE5; Aruba handed to
  RadeonKmsCore's DCE6 `AmdRadeonAudio`): both audio DTOs (DCE4.1 DENTIST scaling), ACR (table and calculated N/CTS, out-of-range count,
  deep colour), the AVI infoframe with its quantization range, the audio and VBI packets, deep colour, mute, the HDMI and DP enables
  (DP_SEC_AUD_N base multiple), the ELD on the Azalia pin (speakers, lip sync, descriptors) and the pin's hot-plug enable shared by the
  encoders. Set up at start-up step 13 and torn down at suspend step 1; the mode-set calls wait for H5.
- [x] H5 CRTCs and encoders through ATOM (RadeonKmsCore's ATOM layer), the display upper interface: `AmdEvergreenKms`,
  `AmdEvergreenOutputs`, `AmdEvergreenModes`, `AmdEvergreenScreen`, `AmdEvergreenDisplayStack` (see the third-round pass 3 note).
  Outputs behind a DDC/data router are driven (wave 2 pass 5); outputs behind an external encoder (the Nutmeg and Travis DP bridges,
  other external encoders) are driven (wave 2 pass 6). Only a router without its I2C record and an external encoder whose instance
  ExternalEncoderControl cannot address are listed but refused (open gaps).

### I. Video
- [x] I1 UVD memory windows, chip id, fence and semaphore forms (13.1) through RadeonKmsCore's UVD block: firmware, buffer, ring in
  the GTT, bring-up with the IB test in the start-up, suspend and resume, every failure leaving UVD off.
- [x] I2 UPLL divider search and sequence (13.1).
- [x] I3 IGP UVD clocks (13.1), through ATOM ComputeMemoryEnginePLL (`AmdEvergreenAtomEnginePll`, crev 2-5).
- [x] I4 VCE on Aruba: clocks and rings (13.2): ECCLK (`set_vce_clocks`), the firmware buffer, both rings, the bring-up through
  RadeonKmsCore's `AmdRadeonVce`, VCE MGCG, the IB test on each ring (`AmdEvergreenVce`, `AmdEvergreenDeviceTest`).

### J. Interrupts
- [x] J1 IH ring: write pointer, overflow, read pointer (14).
- [x] J2 Source enables and disable (14.1).
- [x] J3 Display acknowledgement (14.2).
- [x] J4 Source-id decode (14.3) and the fast routine / deferred work split.

### K. Power, clocks, thermal, reset
- [x] K1 Hang detection (15.1), with the display hang test.
- [x] K2 Soft reset (15.2).
- [x] K3 PCI configuration reset and the reset policy (15.3).
- [x] K4 PCIe gen 2 (15.4).
- [x] K5 ASPM (15.5).
- [x] K6 Temperature read-out (15.6).
- [x] K7 Profile method and method selection (15.7): `select_pm_method` (RLC/SMC firmware, the quirk boards, the option),
  `read_power_states` (`AmdEvergreenPowerStates`, PPLib frev 4-6 through AtomBios's parser, Evergreen and Sumo clock infos, the
  default-state fallback), `AmdEvergreenPm` (leakage translation, RadeonKmsCore's profile tables and clock-change steps, the
  Barts .. Cayman defaults with MC firmware, resume). The device runs it as 7.1 step 8 and after start and resume; the Cypress
  DPM (K8) runs instead on Cedar .. Hemlock and, with the BTC additions (K9), on Barts, Turks and Caicos, and the Sumo DPM (K11) on Palm,
  Sumo and Sumo2 when selected and it starts, the NI DPM (K10) on Cayman and the Trinity DPM (K12) on Aruba; where a DPM fails the profile method runs, as the reference driver
  does.
- [x] K8 Cypress DPM enable order and state change over the SMC (15.7). The engine (`AmdEvergreenCypressDpm`, `AmdEvergreenCypressAtom`,
  `AmdEvergreenCypressDpmTest`, pass 4): the RV740 engine-clock and Cypress memory-clock forms (dividers through ComputeMemoryEnginePLL
  V3/V5, IBIAS, DLL speed and state, strobe mode and frequency ratio, EDC flags, engine and memory spread spectrum), the thresholds,
  BSP/GIT/TP/TPP/SST/VC, the voltage tables and SMIO masks, MVDD, the initial, ACPI and driver states and the table header serialised
  big-endian at the offsets of the generated `AmdEvergreenSmcLayout.hpp`, dynamic AC timing, the memory timing parameters, the response
  times, dynamic PCIe gen 2, MG and GFX clock gating with light sleep, the enable order, late enable, the state change, forcing, the
  display change, disable with the SMIO reset; the board from VRAM_Info 1.4, the GPIO voltage objects, the internal SS table and the
  PowerPlay states (now with each state's UVD clocks). The wiring (`AmdEvergreenCypressPm`, `AmdEvergreenDevice`, pass 5 of the third
  round): the selection through `select_pm_method`, `CyBiosInputs` from FirmwareInfo 2.x, MC_SEQ_MISC0, BIOS_SCRATCH_4 and SetVoltage's
  maximum VDDC, the profile method when the set-up or the enable fails, the state choice and change, INFO's clocks, the watermark
  clocks, and the DPM steps of suspend, resume and stop.
- [x] K9 BTC state construction, ULV, MC register table, stutter, clock-gating sequences (15.7.1, PowerTables 1, 3). Wave 2d pass 1:
  `AmdEvergreenBtcDpm` (the adjust rules 1-8 with the grid, blacklist, ratio 4, delta 15000 Turks / 10000 Barts and Caicos, the
  dependency tables with the display-clock table, the 200 mV VDDC-VDDCI delta, DC compatibility and the 900 mV PCIe gen 2 rule; the
  UVD activity values 20/50/50/20 and 10/100/100/10; the Lombok IDs and threshold 30000 with MC_PMG_AUTO_CFG; the VRAM_Info 2.1 MC
  table with _LP shadows, derived MC_SEQ_MISC1 / MC_SEQ_RESERVE_M entries and the valid mask; ULV values; the generated clock-gating
  sequences), the BTC paths of `AmdEvergreenCypressDpm` (enable, ULV state, stutter, CG sequences, switch order, disable), the
  controller's BTC facts and adjust rules in `AmdEvergreenCypressPm`, and the device and K13 wiring. The reference-resolved facts are
  in the open gaps.
- [x] K10 Cayman: firmware header, arbiter sets, SPLL table, power containment, SQ ramping, CAC (15.7.2, PowerTables 2). Done and
  tested (`AmdEvergreenCaymanDpm`, `AmdEvergreenCaymanDpmTest`, wave 2 pass 2): the firmware header's six tables and the NI soft
  registers, the F0 -> F1 arbiter copy and switch with the index byte and the switch back to F0 at the disable, the 256-entry SPLL
  table, the per-level values (strobe/EDC/RTT, DLL from MISC5/MISC6, stutter, watermark with the threshold / 512 soft register, AC and
  arbiter indices, standardized VDDC), power containment (TDP / near TDP / safe / boost, MaxPS), SQ power ramping, the CAC weights and
  the CAC table with the leakage table, the CAC and TDP-clamping messages, the CG sequences, the enable, switch, force, display, late
  enable and disable orders. The controller and device wiring (wave 2 pass 3): `AmdEvergreenCaymanPm` (`AmdEvergreenCaymanPmTest`) with the
  Cayman adjust rules on N levels, `NiBoard` from PowerPlay header 5 and the CAC leakage table, `DpmImplementation::Ni` in
  `AmdEvergreenDevice` with its K13 steps (`AmdEvergreenDeviceTest`).
- [x] K11 Sumo/Palm hardware DPM and SMU service requests (15.7.3, 15.7.5). The service-request handshake with each of its four waits
  reported, and the alternative VDDNB notification (service 27, Sumo/Sumo2 with firmware >= 0x00010C00) (`AmdEvergreenSmu`); the
  register-level DPM (`AmdEvergreenSumoDpm`, `AmdEvergreenSumoDpmTest`: levels, dividers, VID, BSP/AT/TP/GIT/GRSD/TTP/TTT, DC HTO,
  SSP, FTV, CNB, deep sleep, boost, TDP limits, RCU power gating, enable, late enable, state change, disable); the wiring
  (`AmdEvergreenSumoPm`, `AmdEvergreenDevice`, `AmdEvergreenSumoPmTest`, `AmdEvergreenDeviceTest`: IntegratedSystemInfo crev 6, the
  state choice and change, INFO's clocks, the watermark clocks, the profile method when it fails, the DPM steps of suspend, resume and
  stop). The reference-resolved facts are in the open gaps.
- [x] K12 Trinity DPM and SMU messages (15.7.4, 15.7.5). The SMU (`AmdEvergreenSmu`): the mailbox (results 1/0xFF/0xFE/no answer),
  the SCRATCH0 argument, the SMU mutex. The engine (`AmdEvergreenTrinityDpm`, `AmdEvergreenTrinityDpmTest`): the level rules (dividers
  through ATOM for sclk and sclk/2, VID, DISPLAY_WM, VCE_WM, deep-sleep and sleep dividers, GNB slow, forced NB P-state 1, AT 30), the
  adjust rules on up to five levels with the VID mapping from sAvail_SCLK, NB_PSTATE_CONFIG, DC_CAC_VALUE, TTT and ATT, the sclk DPM
  interval, set-up (SSTP, the minimum sclk DID), the enable order under the SMU mutex, the late enable (graphics CG, MGCG and light
  sleep, graphics PG, the override list, dynamic MGPG, the thermal range), the state change (level 0 forced, levels programmed and
  validated, NoForcedLevel) with the UVD DPM states, forcing, disable, BAPM by board and power source, with a multi-thread test. The
  controller and wiring (wave 2 pass 4): `AmdEvergreenTrinityPm` (`AmdEvergreenTrinityPmTest`) and `DpmImplementation::Trinity` in
  `AmdEvergreenDevice` with its K13 steps (`AmdEvergreenDeviceTest`). The VCE states (wave 2 pass 5): `set_vce_active` with the VCE
  state's floors and the VCE clocks through the device's VCE block (`AmdEvergreenTrinityPmTest`, `AmdEvergreenTrinityDpmTest`,
  `AmdEvergreenDeviceTest`). The reference-resolved facts are in the open gaps.
- [x] K13 Suspend and resume (15.8): idle wait, CP halt with the scratch mask, DMA stop, IH off with the 1 ms wait, display
  acknowledgement, sources off, RLC stop, GART off (Cayman bases saved and restored); resume with the EG-path reset, ASIC_Init, golden
  registers and the start-up, UVD stopped and restarted (I1), the audio pin turned off (H4). The profile method keeps no chip state to save; its resume runs after the ring tests (K7). The Cypress DPM (K8, and BTC through it since K9: DisableULV at the disable, ULV again with the first state choice) and the Sumo DPM (K11) are disabled at step 1 and enabled again after the golden registers, before the start-up, with their late enable and state choice after the ring tests; the NI DPM (K10) and the Trinity DPM (K12) take the same steps (disabled at step 1, enabled again before the start-up, late enable and state choice after the ring tests).

### L. Upper interfaces and registration
- [x] L1 `AmdEvergreenRegistration.cpp`: the PCI match table, the instance, `start()`/`stop()` with rollback.
- [x] L2 `probe()`: VRAM size and temperature.
- [x] L3 `display()`: the instance's `AmdEvergreenDisplayStack` (x86-64, where the ATOM interpreter is: R1), kept across suspend
  and resume, stopped before the device; the 3D device's `present()` copies to it.
- [x] L4 INFO values of section 17 (tiling config, backend map, active CU count, pipes, SE count, VA start refusal before Cayman).

## Never run on hardware

Everything. No Evergreen, Northern Islands or Trinity GPU is in the test machines and QEMU emulates none of them. Every register sequence
is checked against `tests/RegisterModel.hpp` models set up from the document; firmware images in the tests are made up.

## Open gaps

| Gap | Cause |
|---|---|
| The DPM state to run is chosen by this unit's rule (`cy_pick_state`: the UVD classes while UVD is active; else the user's UI class, then the other two, skipping single-display-only states with two or more CRTCs, DISALLOW_ON_DC states on battery, special-purpose classes and states whose levels do not convert; the boot state last) | The document says only that DPM switches between the PowerPlay states; the PowerPlay classification constants are the facts it gives. The rule was not compared with the reference driver's choice. |
| BTC AC maxima: the PowerPlay extended header's maximum engine and memory clocks, else the highest clocks of the states; VDDC's maximum is the board's (SetVoltage), VDDCI's the highest of the states | 15.7.1 names "the AC maximum" without saying where it comes from; the extended header is the PowerPlay field for it (AtomBios.PowerPlay), the fall-back is the unit's own. |
| BTC UVD high-speed (`CyBtcBoard::uvd_high_speed`, smu_uvd_hs) is on, so a UVD state gets 20/50/50/20 | 15.7.1 gives both sets but not what selects them; the reference driver sets it on for BTC (reference fact). |
| BTC: a UVD state is one classed UVD, HD, HD2 or SD, or with the class 2 MVC bit | The document names "a UVD state"; the class bits are the PowerPlay constants, their set is the unit's reading. |
| BTC derived MRS1 entry: (MC_PMG_CMD_MRS1 & 0xFFFF0000) \| (RESERVE_M & 0xFFFF), placed after MC_SEQ_RESERVE_M; the derived MRS carries 0x100 on memory that is not GDDR5 | 15.7.1 lists the EMRS/MRS pair after MC_SEQ_MISC1 and the MRS1 entry after MC_SEQ_RESERVE_M; the MRS1 low-half rule is by analogy with MRS (reference fact). |
| BTC MC register set 1 (the ULV state's ACIndex 1) holds the entry of the ULV memory clock; the ACPI state uses set 0 | 15.7.1 gives ACIndex 1 to the ULV state and 0 to ACPI on BTC but not the content of set 1; the unit fills it from the ULV clock as the other sets are filled from their levels. |
| Cayman SPLL feedback divider uses 16834 (sclk x refdiv x postdiv x 16834 / reference), not 16384 | 15.7.2 gives the form; the constant is the one the reference driver programs (reference fact), kept so the SMC sees the same dividers. |
| Cayman watermark_threshold soft register is written as the top engine clock / 512 in the SRAM's own byte order | 15.7.2 gives the value; the reference writes it byte-swapped (cpu_to_be32 through a dword write), which the SMC would read as another number. The document's value is used; no hardware to tell which the firmware expects. |
| Cayman uvd_enabled soft register at NI offset 0x98 | The Dpm companion gives 0x98 for NI; the reference writes the RV770 offset (0x9C) here (reference fact). The document's offset is used. |
| Cayman leakage: the simplified table (PowerPlay CAC leakage per VDDC index, the same in every temperature column, the largest past the table) is the default; the driver-calculated formula is implemented but off | 15.7.2 gives both; the reference turns the formula off (driver_calculate_cac_leakage false, reference fact). With no PowerPlay leakage table CAC and power containment stay off, as in the reference. |
| Cayman leakage formula in 32.32 fixed point (exp by Taylor series and powers of e) | The reference uses its own fixed-point library; values agree with the C library to 1e-6 relative in the host test, not bit for bit with the reference. |
| Cayman activity thresholds: the R600 helper (t, h = 500, the clocks of a level pair) with targets 1000 x (i + 1), UVD 1000 x (i x 2 or 8 + 2), the fall-back pair (i + 1) x 1000 -/+ 250, nine or more levels refused | 15.7.2 names the aT words; the helper, the targets and the eight-level limit are reference facts. The helper is computed in 64 bits (the reference's 32-bit form wraps for clock ratios above about 15). |
| Cayman MaxPS: 0 % for all levels but the top (90 %), the minimum engine clock as in the reference (previous clock, or previous x 90 / 100 from level 2, not below level 0); NearTDPDec 10, AboveSafeInc 5, BelowSafeInc 20 | 15.7.2 lists the DPM2 fields; the percentages and steps are reference facts. |
| Cayman power boost limit only with three or more levels; safe power limit 80 % of near TDP | Reference facts the document leaves open. |
| Cayman SQ ramping values (MAX_POWER 0x3FFF, MIN_POWER 0x12, MAX_POWER_DELTA 0x15, STI_SIZE 0x1E, LTI_RATIO 0xF) at or above the PowerPlay threshold, the masks elsewhere | Reference facts; the document names SQ power ramping only. |
| Cayman has no MVDD split: every level carries MVDD index 0 and the high value (the ACPI state the low value with MVDD under GPIO) | The reference has no MVDD configuration step for Cayman (reference fact). |
| Cayman CAC: the CAC table's dc_cacValue is the weight set's dc_cac[0], bif_cacValue 0, pwr_const 0, numWin_TDP 0; MC_CG_CONFIG INDEX 0x9D4 with the four channel write enables and MC_CG_DATAPORT carrying the MC_ARB_CAC_CNTL weights with ALLOW_OVERFLOW | The register names are in the Registers companion; the values and the data-port target are reference facts. |
| Cayman SPLL table entries can never fail their mask checks with these register fields (7-bit PDIV, 26-bit FB_DIV halved, 12-bit CLK_S, 26-bit CLK_V / 64); the check stays as the document asks | The test covers the largest field values instead of a refusal. |
| BTC stutter: MC_PMG_AUTO_CFG is set once at enable after the MC table (GDDR5, Lombok, bit 9 clear) and a level gets the stutter flag when its memory clock is at or below 300 MHz; the initial state keeps only the EDC flags | 15.7.1 gives the IDs, the threshold and the register rule; the ordering and the initial state are the unit's reading. Never seen on hardware. |
| BTC dependency tables longer than 32 entries make the controller refuse the board (BadBoard: the profile method runs) | The PowerPlay format allows 255; no BIOS with more than 32 was available. A DC table missing means every state is DC-compatible. |
| BTC: the S0/S1 MC sequencer reads of the Cypress path are not done (the MC table is the VBIOS's); without VRAM_Info 2.1 or with more than 16 changing registers dynamic AC timing is off (`btc_mc_status`) | 15.7.1 describes the table built from VRAM_Info; the Cypress reads are Cypress-only in 15.7. |
| The Cypress DPM is used only with a FirmwareInfo 2.x table; a 1.x table leaves the profile method running | The memory PLL reference (usMemoryReferenceClock) exists only in 2.x; every Evergreen BIOS in the document's scope is 2.x, but none was available to check. |
| UVD power states are only chosen when `AmdEvergreenCypressPm::set_uvd_active(true)` is called; nothing in the kernel calls it | The kernel holds no UVD decode sessions (13.1); the UVD ring and IB tests set their clocks directly through the UPLL as in the radeon driver. |
| An output behind a router without an I2C record or whose line GPIO_I2C_Info lacks, and an external encoder whose instance is not 1 to 3 or that has no encoder on the chip in front of it, are listed but `set_mode` refuses them (Unsupported) | A router without its I2C record cannot be switched; ExternalEncoderControl 2.3 selects only ENCODER1 to ENCODER3 (AtomBios.md 12.10), and an external encoder needs an encoder on the chip to feed it. No real BIOS with either was seen. |
| External encoders: ENCODER_INIT and ENCODER_SETUP run only on DCE4.1 and DCE6.1 (RadeonKmsCore's `init` and DPMS order); DDC_SETUP runs on every chip but only with ExternalEncoderControl 2.3; DDC_SETUP and DACLOAD_DETECTION are given the bridge's widest link (its DPCD's lanes at its highest rate, 2.7 Gbit/s on a Nutmeg, one lane at 1.62 Gbit/s without a DPCD) | RadeonKmsCore.md 12.10 and AtomBios.md 12.10 say "every external encoder" gets its INIT; RadeonKmsCore restricts INIT and SETUP to DCE4.1/DCE6.1 as the reference driver does (reference fact; the bridges sit on those IGPs). AtomBios.md 12.10 gives DDC_SETUP only to 2.3, where the reference sends it whatever the revision. The tables check a DP link for every action but INIT, which the document does not fill for DDC_SETUP and load detection; the reference sends the connector's last link. |
| A monitor behind a DP bridge is detected by its EDID over the bridge's AUX or (VGA, forced probe) the bridge's load detection; a Travis panel by the BIOS panel or its EDID; the bridge's hot-plug pin is not used to skip the AUX traffic; another external encoder by its connector's rules (DDC line, no DDC_SETUP) | Platform 5 says "DDC over AUX, or load detection" for the bridges and nothing about other external encoders or a bridge's pin. No board with a bridge was available: the whole path is checked against the register and table models only. |
| Cayman state choice and adjust rules: the BTC rules of 15.7.1 on every level of the state (level 0 the low, the last the high level), with the Cayman constants of its "Driver constants" paragraph; with memory-clock switching off every level takes the top level's memory clock and VDDCI | 15.7.1 states the rules for three levels and the Cayman constants; the N-level reading is the unit's. Never seen on hardware. |
| Cayman: a CAC leakage table in the three-voltage format (platform cap NEW_CAC_VOLTAGE) is left out (CAC and power containment off); only its first 32 entries are kept | The format has no leakage values; the SMC table is indexed by VDDC step, of which there are at most 32. |
| Cayman: the TDP percentage (`set_tdp_adjustment`) is applied with polarity "down" and only from the next enable | 15.7.2 says the adjustment can go either way; the reference always passes "down" (reference fact). Nothing in the kernel sets a percentage yet. |
| Cayman boot state: the PowerPlay boot state's own clocks (a Cayman posts without MC firmware, 15.7 profile rules) with FirmwareInfo's boot VDDC and VDDCI in every level | The same rule as the Cypress controller; FirmwareInfo has no per-level values. |
| ComputeMemoryEnginePLL is run for a clock of 0 (the first Cayman SPLL entry) | 15.7.2 builds the SPLL table from sclk 0; what the VBIOS table answers for 0 is not documented. |
| EDID standard timings on EDID 1.4 that are not DMT modes use CVT standard blanking whatever byte 24 bit 0 (continuous frequency) says; on EDID 1.3 and earlier without "default GTF" only DMT modes are made; no HDTV quirks (a 16:9 1360-wide code is 1360x765, not 1366x768) | E-EDID 1.4 section 3.9 names CVT for 1.4 and GTF before; the bit's role and the quirks are reference choices left out. The DMT table holds the progressive DMT 1.0 rev 13 modes a standard timing can name (typed from the VESA standard, checked by their nominal rates in the host test; the document does not cover DMT). |
| CVT and GTF are computed exactly (rational integers); tools that use floating point differ where a quotient falls on an integer (640x480 at 60 Hz CVT: a 64-pixel sync, where `cvt` prints 56) | Kernel code has no floating point; the exact value is the formula's. |
| Deep colour is off (8 bits per colour on HDMI), as the reference driver's default | `AmdEvergreenKmsConfig::deep_colour` turns the Platform 5 rule on; no option reaches the unit yet. |
| Aruba DisplayPort audio's DP VCO is FirmwareInfo's raw default display clock, 600 MHz below 539 MHz (none given included), not the AtomBios 12.11 adjusted clock | The DCE6 set takes "the DP VCO frequency" (RadeonKmsCore.Platform 3.4); which clock that is, is a reference fact (radeon_atombios.c: DCE5 and later use the current display clock with the DCE6 DP default). |
| The DCE4 and DCE4.1 DisplayPort AUX channel is the ATOM table (hardware::AmdAux), so on AArch64 and RISC-V a DCE4 DP sink is not found | R1: the interpreter (and the whole mode set) is x86-64 only. A passive DP-to-DVI/HDMI adapter still works through DDC. |
| The scan-out area is the start of VRAM up to the driver's window, at most 64 MiB, mapped through `map_registers` | 18 step 15 leaves the placement to the driver; the firmware frame buffer was there, so the area is known to be free. |
| Golden entries are applied as (old & ~mask) \| value, not RadeonKmsCore's `program_golden` ((old & ~mask) \| (value & mask)) | The GoldenRegisters companion states the rule "clear the mask bits, OR in the value"; the unit follows its document and applies the tables itself. |
| `MC_SEQ_MISC0`, `MC_IO_PAD_CNTL_D0`, `MC_SEQ_SUP_CNTL` and `MC_SEQ_SUP_PGM` are taken from the Cayman section (3) of the Registers companion for BTC too | Section 1 does not list them; 8.4 gives the same offsets for all four chips. |
| SMC window, SMC message and VGA control register offsets are typed by hand in `AmdEvergreenDefs.hpp` | They come from `rv770d.h` / `r600d.h`, which the companions do not cover; the main document gives each offset in the prose (8.5, 12.4). |
| The MC training wait (8.4) ends silently on time-out | As the document says the driver does; what the MC does then is on the document's hardware-test list (19). |
| The Cayman path of `gpu_init` writes no thread or stack resource-management registers | 7.5 lists them only for the Evergreen path; the Cayman-path differences give none, so the unit writes none (an interpretation, to check on hardware). |
| `cp_resume` on the Cayman path checks the CP1/CP2 sizes and writes their registers although no buffer backs them | 10.1/10.4: the radeon driver writes the control, base and pointer registers of all three rings and marks only ring 0 ready; the caller passes the sizes the rings would have. |
| The three registers at 0x15D4, 0x15D8 and 0x15DC written 0 in the Cayman GART enable have no names | 9.3 gives only their offsets. |
| `cp_start` may fail after its first submission | With a ring too small for the 10.3 state stream; the 1 MiB GFX ring of 10.1 always fits it. |
| `CACHE_FLUSH_AND_INV_TS` (0x14) and `CACHE_FLUSH_AND_INV` (0x16) event types are taken from the R600R700 StateRegisters companion | The Evergreen companion writes them as bit ranges ([4:2], [4:1]), which do not give a value. |
| The memory form of the Cayman next-rptr bookkeeping adds 5 + 4 + 8 words | 10.5 gives the scratch form (+3+4) and "+8 on Cayman"; the memory-form sum is derived. Next-rptr values are masked to the ring. |
| DMA PTE_PDE count is 2 dwords per entry, at most 0x7FFFF entries a packet; the flags go into the mask dword | 10.8 gives the packet layout; the count unit is inferred from the 64-bit entries. |
| The DMA VM flush ends with an SRBM_READ of 0x1478 (the poll form) | 10.8 shows both forms; the unit uses the one the document gives for the Cayman path. |
| `DMA_MODE = 1` is written on the whole Evergreen path, Fusion included | 10.8 says "Evergreen/BTC only"; Fusion is read as part of the Evergreen path. |
| The GFX WPTR is read back after the write on the Evergreen path too | From the R600 rule (R600R700.md); 6.2 names it only for Cayman. |
| A refused `IAmdRadeonCpPackets` call (bad argument, constant IB, a VM flush before Cayman, a ring that does not exist) writes nothing and counts in `refused()` | The RadeonKmsCore interface returns `void`; the submission layer sees the missing words through the ring test. |
| The Evergreen semaphore wait uses WAIT_ON_SIGNAL | As on R700 (R600R700.md 10.6); 10.6 does not restate it. |
| `TN_CG_THERMAL_INT_CTRL` (0x738) is accessed over MMIO (the interrupt mask in `AmdEvergreenIrq` and the thermal range of the Trinity late enable) | 14.1 says "SMC space"; the Registers companion lists it among MMIO rows, and the reference driver reads and writes it directly (reference fact; until pass 4 the unit used the SMC window). To check on hardware. |
| Trinity VID mapping: each sAvail_SCLK entry with a non-zero clock and a voltage index below 4 puts its usVoltageID at that index; the table is the entries filled before the first empty one; an index not in it takes the last entry | 15.7.4 says a 2-bit index becomes a 7-bit VID but not how the mapping is built (reference fact). |
| Trinity late enable order: graphics CG (GIT, GRSD), the MGCG default sequence, the PG set-up (PDS_DIV the post divider of 25000, SSSD 1, CG_PG_CTRL SP/SU and CG_GIPOT from u/p(500, xclk, 16), the override list on revision 0 when the option is set), light sleep with the MGCG masks and CGTS_SM_CTRL, DYN_GFX_CLK_OFF_EN, dynamic MGPG (DS_PG_CNTL, DS_PG_EN, PG_SIMD_Config), PG enable (a fused-off render backend sets SMU_SCRATCH_A bit 0, DYN_PWR_DOWN_EN); the thermal range 90 .. 120 degrees written as + 49 into INTH/INTL | The document lists the sequences and fields but not their order or the timing inputs (reference fact). |
| Trinity defaults: graphics CG on, MGCG off, graphics PG on, dynamic MGPG off, the override list off, UVD DPM on, the NB P-state policy from ucNBDPMEnable, deep sleep on; HTC 203 and hysteresis 5 when IntegratedSystemInfo gives 0; DC CAC with a display clock of 60000 when FirmwareInfo gives 0; BAPM only on subsystem vendor 0x1462 | Board options the document does not fix (reference facts). |
| Trinity disable order: BAPM off, power gating, light sleep and clock gating off in reverse, CG_FTV 0, level 0 waited for, DPM stopped, DPM_Config 0, the AM reset | 15.7.4 gives the enable order only (reference fact). |
| Trinity UVD DPM: the states register is VCLK low, VCLK high, DCLK low, DCLK high (bytes 0 .. 3); the low ids from the table entry matching both clocks (entry 3 when none does), the high ids from entry 1 for entries 2 and 3, else entry 0; the interval 3000 (0 when UVD stops) into SMU_UVD_DPM_CNTL as ceil(p / PM_TP); CG_MISC_REG bit 1 cleared; the UVD step runs before the levels when the top engine clock falls and after them otherwise, with power gating off around it | 15.7.4 names the UVD DPM states without the layout or order (reference facts). The reference compares the new state with itself for the before/after choice; the unit implements the evident intent (old against new top clock). Without UVD DPM the reference leaves power gating off on one early return; the unit turns it on again. |
| Trinity: `Auto` sends N_LevelsDisabled(0) once; `High` is refused (`NotSupported`); VCE_WM of every level comes from level 0's clock; at most five levels a state of the eight hardware blocks | The reference sends the message once per level and has no forced-high path (reference facts); the unit does not fake a forced high level. |
| Trinity VCE states: the radeon driver's VCE level is always 0 ("AC, all"), the state's engine clock is the clock info ucClockInfoIndex bits 5:0 name, the voltage floor is the first VCE clock/voltage limit at or above both VCE clocks (else the last), and gating goes off before the clocks are set, after the engine change | 15.7.4 does not describe the VCE states; these are reference facts (trinity_dpm.c, radeon_pm.c). Nothing in the kernel encodes with VCE yet (13.2: no submission path but the IB test), so nothing calls `trinity_set_vce_active` outside the tests, as with `set_uvd_active`. |
| Trinity: a thermal state carries the VCE clocks of the moment but not the VCE floors | The reference returns from its adjust rules before the VCE step for a thermal state; what its VCE clocks then are is incidental there. The unit's reading: a thermal state limits the engine, VCE keeps running. |
| An IH overflow re-seen at the same write pointer is not handled twice | R600R700.md 14.1 says to set OVERFLOW_CLEAR; the flag may still read as set on the next read of the same pointer. |
| The 107-register VM whitelist is typed in `AmdEvergreenVmCheck.cpp` (92 config offsets; the 15 item-size registers pass as context registers) | 10.7 gives it as prose, not as a companion table the generator reads; `AmdEvergreenVmCheckTest` lists it again from the document and checks that nothing else below 0x28000 passes. |
| A VM-mode packet too short for the dwords its rule reads (COND_WRITE, COPY_DW, CP_DMA, SET_BASE) is refused as truncated | The document says which dwords are checked, not what happens when the packet lacks them; refusing is the safe reading. |
| CP_DMA register checks apply only with source select 0 (SAS) and destination select 0 (DAS) | 10.7 names the register as "SAS, source select 0"; the GDS-load form of 11.13 (DAS with DST_SEL GDS) is therefore not a register write. A register range that wraps past 2^32 is refused (it reaches register 0). |
| Surface layout: non-2D and depth/stencil sanity parameters raise the bank height (then the width) from the stencil tile bytes | 9.5 says the values exist "only so that the sanity check passes"; for a 1D depth/stencil surface the stencil plane needs the raise as well. |
| Surface layout: the levels of a 2D depth/stencil surface that fall back to 1D keep the 2D surface's pitch multiplier | 9.5 gives the multiplier rule per mode of the surface, not per level. |
| Surface layout: 16 samples are accepted only on the Cayman path (colour and depth) | 9.5 gives 16x only for Cayman depth; Evergreen-path chips have 8x at most. |
| The 15.3 clock bypass is SCLK_MUX_SEL = 1 with SCLK_MUX_UPDATE, a 100 ms wait for SPLL_CHG_STATUS, the update bit cleared, and MPLL_MCLK_SEL cleared (skipped on IGPs) | 15.3 names only "the RV770 clock-bypass helper"; the registers and the wait bound are in the Registers companion and RadeonKmsCore.md 7.2, the mux value 1 (bypass) was taken from the reference to resolve the gap. To check on hardware. |
| The PCI configuration reset is the 0x39d5e86b write to offset 0x7c (RadeonKmsCore `power_cycle` constants) through `IAmdEvergreenPciFunction` | 15.3 says "PCI config reset of the function"; RadeonKmsCore's own `pci_config_reset` is limited to SI/CIK, so the unit has its own interface. `AmdEvergreenPciFunction` implements it over `IPciBus`. |
| The BIOS "engine hung" flag is BIOS_SCRATCH_3 (0x1730) bit 29 | AtomBios.md 2 and RadeonKmsCore.md 5.1; typed in `AmdEvergreenDefs.hpp`. |
| `asic_reset` reports failure when the Evergreen path stays hung and the hard-reset option is off | The driver returns success there; the unit says what happened (the BIOS flag stays set, as in the driver). |
| Aruba temperature: value / 8 is an integer division (whole degrees) | 15.6 writes "value / 8 - 49"; the reference truncates. |
| FMT: depths other than 6 and 8 bpc write 0; an unknown depth (0) writes nothing | 12.2 gives 6, 8 and 10 bpc. |
| The PCIe maximum read request is reached through `IAmdEvergreenPcieCapability` | The shared layer has no PCI-capability service in `DriverServices`; `AmdEvergreenPciFunction` implements it over `IPciBus` configuration access. |
| The driver's own buffers (write-back, IH ring, rings, IB pool, RLC buffers) are system memory bound in the GTT at fixed offsets with valid, readable, writable and snooped entries; their bus addresses must be below 2^40 | 9.3 entries hold bits 39:12; the document does not say where these buffers live; system memory through the GART keeps them off the CPU-visible VRAM. A buffer above 2^40 fails the start (out of memory). |
| The GART table, the VRAM scratch page and the VM tables live in a 16 MiB window at the end of the CPU-visible VRAM | Leaves the firmware framebuffer at the start of VRAM alone; the document gives no place. A card that is not posted at bind time has no VRAM size yet, so the window is placed by the BAR0 length then. |
| An IGP keeps VRAM at the base its firmware wrote in MC_VM_FB_LOCATION | R600R700.md 9.1 step 5. |
| The GTT alignment of the driver's buffers is 4 KiB | The GPU page; the document gives none. |
| A TLB flush that fails while the GART is enabled fails the start; failed flushes during later binds are counted (`flush_failures`) | RadeonKmsCore's `IAmdRadeonGartHardware::flush_tlb` returns nothing. |
| The GPU clock counter is RLC_CAPTURE_GPU_CLOCK_COUNT (0x3F40) then LSB 0x3F38 / MSB 0x3F3C | Taken from R600R700.md 8.3; this document does not restate it. |
| Cypress DPM: facts the documents leave open, taken from the reference (`cypress_dpm.c`, `rv740_dpm.c`, `rv770_dpm.c`, `radeon_atombios.c`) to resolve them | The strobe and EDC thresholds (40000, 10 kHz); the high-level sample interval 400000 us (the Dpm document gives 200000 for RV770); CG_FTV 0x00C00033; the MG clock-gating values (CGTT_LOCAL 0, CGTS_SM_CTRL 0x46944040 Cedar / 0x6E944040 Redwood / 0x81944BC0 others, 0x81F44BC0 off) and MEM_LS_ENABLE bit 19 of the eight MC light-sleep registers; the light-sleep CGLS tiles 0-11; GFX clock gating off on Cypress and Hemlock; the IBIAS tables by VCO for 100 and 27 MHz references (the Dpm document's table is RV770's, by CLKF); the non-strobe post divider of 1 when MC_SEQ_MISC7 bit 27 is set; the DLL state from MC_SEQ_MISC5/6 bit 1 against MISC7 bits 19:16, and the DLL default of Cypress, Hemlock and Juniper; the memory SS formula (CLKV = pct x (0x4000 x whole + 0x800 x frac) / (CLKS x 625)); the ACIndex values (2-4 for the levels, 1 ACPI, 0 initial); the MC register address list and data[0..4] assignment; the S0/S1 force sequences (MC_CONFIG(_MCD) and MC_CG_CONFIG(_MCD) = 0xF, YCLK suspend/resume, the strobe settings in SEQ_CG_RESP, the per-channel sequencer wait: 4 channels Cypress/Hemlock, 1 Cedar, 2 others); the mclk_switch_lim 460 x xclk / 100, mvdd_chg_time 1, mc_block_delay 0xAA, is_asic_lombok; the dynamic PCIe gen 2 sequence (CG_CLIENT_REQ 0xD, the 10 us counter-clear pulse); DCCG_DISP1_SLOW_SELECT moved to the first active CRTC; the ACPI state's register bits (AD/DQ PDNB, BIAS_GEN_PDNB, RESET_EN, BYPASS, MRDCK resets and bypass, SPLL reset/sleep/bypass on Evergreen, SCLK_MUX_SEL 4); the late-enable range 90-120 C; the ComputeMemoryEnginePLL V3/V5 and DynamicMemorySettings argument layouts; the VRAM_Info 1.4 walk (module index from BIOS_SCRATCH_4 bits 23:16, entries of 24 or 36 bytes, count from usModuleSize). All are on the hardware-test list. |
| Cypress DPM: a boot or ACPI voltage that no table entry holds fails the enable (BadState) | The reference ignores the miss and leaves index and value 0, which would let the SMC program the first entry; refusing is the safe reading. |
| Cypress DPM: the memory-clock ranges stop at the first ulClkRange of 0, and more than 16 entries are malformed | The reference reads (usModuleSize - 0x20) / entry size entries without either check (its array has 16 slots); a zero range would make every later clock select it. |
| Cypress DPM: a PowerPlay state with fewer than three clock modes repeats its last mode in the higher levels; voltage 0xFF01 is the board's maximum VDDC (passed by the caller), any other flag value is refused | The documents give three levels per state but do not say how a shorter state fills them. |
| Cypress DPM: the PCIe performance request through ACPI (ATCS) is not made | The bind context has no ACPI method access (as R3); the link speed change is left to the SMC's dynamic gen 2. |
| Cypress DPM: the thermal interrupt is enabled in the SMC (EnableThermalInterrupt) but the IH thermal sources are not acted on | The interrupt handler has no thermal response to run (15.6 gives only the read-out); the SMC still throttles by DPM_EVENT_SRC. |
| Default clocks and the reference clock come from ATOM FirmwareInfo (data table 4: sclk +0x08, mclk +0x0C, reference +0x52) | The INFO clock values need them; a shorter table reports the reference clock as 0 (unknown). |
| The interrupt is an MSI on x86-64 only; AArch64 and RISC-V run by polling (fence waits process the rings) | AArch64 has no message lines (no ITS driver) and RISC-V no external interrupt controller (contract 3.11); a PCI function's legacy INTx line is not in `DriverBindContext` (integration request R2). On x86-64 a function without an MSI capability, or a platform without message lines, polls too. |
| The MSI goes to the boot core (`core_hardware_id(0)`, xAPIC 8-bit destination) and is assumed to survive the 15.3 reset (the 0x7C write) | The document's reset is an ASIC reset that keeps the BARs (CONFIG_MEMSIZE is polled through BAR2 right after it), so the configuration space, the MSI capability included, is taken to stay; to check on hardware. |
| The ATOM interpreter is used on x86-64 only; elsewhere no BIOS is reported and the start stops at its first step | `AtomBios.cpp` is linked into the x86-64 image only; integration request R1. |
| The BIOS comes from the expansion ROM (or, on IGPs, the aperture); ATRM and VFCT are not tried | Both are ACPI objects the bind context does not reach; integration request R3. |
| `virtual_machine` (7.3 posted exception) is always false from the registration | The bind context does not say whether the OS runs under a hypervisor. |
| Pending fences are completed as failed when the engines are halted (stop, suspend, a failed start) | So that no waiter sleeps on a ring that is gone; 15.8 says only that the rings stop. |
| Watermark units: the display clock of the 12.5 formulas is the mode's pixel clock in kHz, yclk and sclk in kHz | 12.5 does not give the units; taken from the reference to resolve the gap. |
| The DCE6 latency adds the driver's DMIF fill term (12288 bytes at the display clock, over 2512) | The document gives the term without its units; the unit uses those of the driver. |
| The DCE6.1 latency/priority pair (`DPG_PIPE_ARBITRATION_CONTROL3`, `DPG_PIPE_LATENCY_CONTROL`) is reached at the CRTC offset; the DCE4/5 `PIPEn_ARBITRATION_CONTROL3`/`PIPEn_LATENCY_CONTROL` pairs at 0x20 per pipe | As 12.5 gives the stride; the reference uses 16 per pipe for the DCE4/5 pair. To check on hardware. |
| The line-buffer vblank lead lines are computed on every DCE generation | 12.5 gives the value without limiting it to one; nothing writes it until the CRTC code (H5). |
| The watermark latency and line time are capped at 65535 ns (the 16-bit fields) | The fields are 16 bits; the document does not say what to do with a larger value. |
| UVD packets: Cypress, Palm, Sumo and BTC use the 2.2 fence and semaphore forms, Cayman and Aruba the 3.1 semaphore | 13.1. RadeonKmsCore's `uvd_version` reports 3.1 for Palm, Sumo and BTC (the windows and chip id are the same in both), so the unit passes the packet form itself (`uvd_packet_form`). |
| Aruba's UVD clocks use the IGP path (CG_DCLK/VCLK_CNTL with ATOM dividers) | 13.1 names Palm, Sumo and Sumo2; Aruba has the same registers and is an IGP. |
| An IGP clock of 0 is passed to ComputeMemoryEnginePLL as 0 (the table's answer is written) | 13.1 does not say how "off" is set on the IGP path. |
| The UVD ring is aligned to 2 words (one register-write pair) | The document gives none; the reference uses none. |
| The 7.2 step 9 UVD resume is part of the step 12 bring-up (RadeonKmsCore's `bring_up` resumes, then starts) | The same writes in the same order relative to the ring start. |
| UVD suspend saves no session state | No sessions are opened by this unit (no video decode interface yet), so the buffer is reloaded from the firmware on resume. |
| A UVD failure (no firmware, buffer, clocks, VCPU, IB test) only disables UVD | As the radeon driver: decode is optional and the rest of the GPU is brought up. A UVD that failed once is not retried on resume. |
| UVD's firmware buffer and the UVD ring must share bits 39:32 with the IB pool | The VCPU takes 32-bit ring and IB addresses with one high byte (UVD_LMI_EXT40_ADDR); a buffer outside that 4 GiB segment leaves UVD off. |
| Audio descriptors: of the sink's descriptors of a type, the one with the most channels is written (the first of equals); every one of the 12 registers is written, 0 for a type the sink lacks, also when it has no descriptor at all | 12.6. RadeonKmsCore's `audio_descriptor_word` stops at the first descriptor of a non-PCM type and its DCE3.2/DCE6 code leaves the registers alone without descriptors; the unit follows its document and has its own word (`dce4_audio_descriptor_word`). |
| Lip sync: 255/255 when the EDID has no latency of the mode's scan (progressive or interlaced) | 12.6. RadeonKmsCore's `audio_lipsync_word` gives 0 there (the DCE6 rule); Aruba keeps that through the DCE6 set. |
| The AVI infoframe is checked (17 bytes, type 0x82, length 13, checksum) and refused otherwise; the quantization range is written into PB3 bits 3:2 (CEA-861 Q1:Q0: 1 limited, 2 full) with a new checksum | 12.6 says the range is set from the colour conversion; the bit position is CEA-861's (the Registers companion's `AFMT_AVI_INFO_Q` [27:26] of INFO0, PB3's bits 3:2). The frame itself is packed by the caller (the shared `Hdmi::avi_infoframe` is linked into BOOTX64 only, like AtomBios.cpp: the H5 code must take it into account, see R1). |
| The DCE4 audio pin is shared: enabled (AUDIO_ENABLED and PIN0..3_AUDIO_ENABLED) while any encoder has a sink with audio, disabled when the last one loses it; a mode set does not need a detect first | 12.6 says only "hot-plug of the audio pin through AZ_HOT_PLUG_CONTROL"; the bits are those R600R700.md 12.3 enables for the codec. |
| The DP DTO source is written as DCCG_AUDIO_DTO_SEL alone (no CRTC select), DTO1_CNTL only gains USE_512FBR_DTO (its other bits are kept) | 12.6 as written. |
| A DP mode set needs the link clock in kHz (`dp_clock_khz`): the DTO module, and the 1.62 Gbit/s test (162000) of the base multiple | 12.6 "module = DP clock", "for a 1.62 Gbit/s link". |
| HDMI mode-set order: mute, ELD (speakers, lip sync, descriptors), DTO, VBI, deep colour, ACR, audio packets, AVI, unmute; DP: ELD, DTO, audio packets, AVI | 12.6 lists the writes without an order; this is RadeonKmsCore's mode-set order (Platform 3.4) applied to the DCE4 registers. |
| The audio format change interrupt (source 44) is not acted on | 12.6 gives no response to it; the event reaches `audio_format`, which ignores it, as before. |
| Checker format table: bytes per block of the 24- and 48-bit formats (8_8_8 as 4, 16_16_16 as 8), the 1-bit format as 1 byte per pixel, GB_GR/BG_RG as 2x1 blocks of 4 bytes, 32_AS_8/32_AS_8_8/5_9_9_9 as 4, and which formats are colour formats | The companion names the formats but gives no sizes for these; taken from the reference to resolve the gap (`r600_cs.c`). |
| Checker: tiling flags become codes as bank width/height/aspect 1, 2, 4, 8 -> 0..3 (anything else 0), the tile split as written; MACRO -> 2D, MICRO -> 1D, otherwise linear general | Section 3 says "from the buffer's tiling flags" without the conversion; taken from the reference. |
| Checker: CB_COLORn_ATTRIB always takes a relocation, CB_COLORn_INFO and DB_Z_INFO only when the tiling flags are not kept | Section 3 does not say which of the registers names the buffer; taken from the reference. The patched fields are cleared and then set (the document says "replaces"; the reference ORs them in). |
| Checker: a texture always takes the mip-map relocation except an MSAA texture whose mip address is 0 with no NOP following | Section 4 says "when LAST_LEVEL > 0 or for MSAA"; the reference takes it always, which every user-space driver emits. Stricter than the document: the address field is never left unrelocated. |
| Checker: COND_WRITE's write address is in body dwords 6/7 (the document says 5/6) and memory sides must have 8 bytes; COPY_DW memory sides 4 bytes | Section 4's 5/6 would be the reference value and mask; the packet layout (count 7) puts the address at 6/7. The sizes are from the reference. |
| Checker: depth and stencil use `nby = (HEIGHT_TILE_MAX + 1) x 8` and one sample; the depth base alignment is the surface's base alignment | As section 2 says; the reference derives the height from DB_DEPTH_SLICE. The "tile split" part of the depth base rule is not given precisely enough to implement beyond the macro-tile alignment. |
| Checker: HTILE "linear" is DB_HTILE_SURFACE.LINEAR (bit 2) | Section 2 says "a linear depth buffer"; the StateRegisters companion has the bit, and the reference uses it. |
| Checker: the linear-target tolerance tries heights from nby - 1 down to nby - 7 and rewrites `CB_COLORn_SLICE` (whole dword) with the first that fits; a target whose slice register was not written in this IB is refused | Section 2: "reduced by up to 8 rows"; the bound and the rewrite form are the reference's. |
| Checker: the colour check uses the tracker's sample count (PA_SC_AA_CONFIG) | As section 2 says; the reference uses one sample there. |
| Checker: a buffer resource whose offset is at or past the buffer end is refused; otherwise `size - 1` is clamped to `buffer - offset - 1` | Section 4 says only "clamped"; the reference writes `buffer - offset` into the size-minus-one field (one byte more) and wraps for an offset past the end. |
| Checker: addresses are relocated as full 40-bit sums (carry into bits 39:32); fields without a stated alignment are not masked; the partial DMA copies (0x41, 0x49, 0x4D) check only that each start lies in its buffer; every DMA size check is count x 4 bytes | Section 5 gives sizes for the linear and broadcast forms only; the partial forms carry rectangles the document does not describe (R600R700.md 10.8). |
| Checker: the vertical-line wait must be type-0 `VLINE_START_END` with one value, a WAIT_REG_MEM of count 5 (register space, ME, function "equal", register `VLINE_STATUS` of CRTC 0, mask `VLINE_STAT`), then a NOP whose first word is the CRTC's object id; an unknown CRTC is NotFound, a disabled one turns the 7 wait dwords into type-2 packets, an enabled one gets its CRTC's two registers | Section 1 says only "rewritten for the CRTC that the following relocation names"; the form is taken from the reference. The CRTC lookup is `IAmdEvergreenCsCrtcs` (no DRM object ids exist before H5). |
| The relocation checker is not called by any CS path | The unit has no CS ioctl; RadeonKmsCore's submission layer would call `cs_check_gfx_ib`/`cs_check_dma_ib` for submissions without a VM. |
| VCE's encode clock stays at 40000 (10 kHz) from the start-up to the stop | RadeonKmsCore's idle rule (`AmdRadeonVideoIdle`: clocks off a second after the last submission) needs a submission hook; the unit has no CS path that submits VCE work (the kernel's own IB test is the only user), so ECCLK is not lowered when idle. |
| VCE user submissions (`vce_cs_check`, sessions per client) are not reachable | As the relocation checker: the unit has no CS ioctl. The rings, packets and scheduler attachment a submission would use are up and tested by the IB test. |
| Sumo DPM: the order of the enable steps (clock-gating defaults, GIT, GCOOR, TTP, TTT, DC HTO, SSP, FTV, CNB, boot level, forced mode, level-0 wait, start) and of the state change (power gating off, UVD clocks, level 0 forced, levels, power gating on) | 15.7.3 lists the pieces but not their order; taken from the reference to resolve the gap. |
| Sumo DPM input values: TP 0x48 (up) / 0x44 (down), GIT 19, SST 8, the voltage-drop time 1, GFX PG delay 100; the Palm PG values (MPPU 113, DPPU 16 or 22, PCV 4 against 11 on Sumo) | 15.7.3 names the registers without these values; taken from the reference to resolve the gap. |
| Sumo DPM: the watermark level bits of CG_SCLK_DPM_CTRL_4, the TDP-limit halves (PG in the low, boost in the high half), the boost timer formula, the ss/ds combination rule, the thermal state patch (level 0 at the boot clock), a level below the minimum raised to the lowest valid sclk | Not in 15.7.3; taken from the reference to resolve the gap. |
| Sumo DPM: DEEP_SLEEP_CNTL2 ends with LB_UFP_EN cleared; PCP 0x77 is written past its 4-bit field; GCOOR's PHC 64 is written unmasked over its 5-bit field | These follow what the reference writes (the hardware value is what it has always received); to check on hardware. |
| Sumo DPM: the boot BSP is computed from the boot clock | The reference writes an uninitialised value there; the unit computes it as for every other level. |
| Sumo DPM: IntegratedSystemInfo must be crev 6; HTC 0 means 203, hysteresis 0 means 5, and HTC must be above the hysteresis; xclk is the SPLL reference | 15.7.3 does not name the table revision or the defaults; taken from the reference to resolve the gap. |
| Sumo DPM: the dynamic M3 arbiter is not enabled (M3ARB is not written) | The reference leaves it off; 15.7.3 does not say when to turn it on. |
| Sumo DPM: a state without UVD clocks (0/0) leaves the UVD dividers alone (the power-gating toggle still runs) | ComputeMemoryEnginePLL has no divider for a clock of 0; the stopped UVD block does not use them. |
| The SMU waits of 15.7.5 report their time-outs (`SumoServiceResult`, `TnSmuResult::TimedOut`, a mutex that was not granted) and the Trinity DPM treats each as a failure | The document says the driver does not report them and takes an unanswered Trinity message as done; the unit says what happened. The handshake itself still runs to the end, and the mutex is released either way. |
| The u/p helper is `calculate_u_and_p` of SouthernSeaIslands.Dpm.md 1.2, computed in 64 bits | 15.7.4 names "the common RV6xx u/p helper" without defining it; the product i x r wraps 32 bits in the reference for large inputs. |
| Trinity: the VC value 0x00C00033 goes to CG_FTV (0x690, MMIO); start AM clears RESET_SCLK_CNT and RESET_BUSY_CNT of SCLK_PWRMGT_CNTL; the start writes SCLK_DPM_EN 1, boot state 0, VOLTAGE_CHG_EN 1; the wait is DYNAMIC_PM_EN, then target and current level 0; ATT is SMU_SCLK_DPM_TT_CNTL.SCLK_TT_EN; levels are invalidated through STATE_VALID; a state change forces level 0 first | 15.7.4 names the steps without the registers; taken from the reference to resolve the gap. |
| Trinity deep-sleep divider: the largest id <= 5 with sclk >> id >= max(800, the minimum self-refresh clock), 0 below that minimum or with deep sleep off | 15.7.4 says only that both dividers are equal; the rule is the reference's (the Sumo text of 15.7.3 gives the same minimum and highest id). |
| An sclk DPM interval above 255 is refused (`NoInterval`), as is PM_TP 0 | The field is 8 bits; the reference ORs a larger value into the bits above. |
| DC CAC: a window size above 32 is taken as 32, a product past 64 bits saturates | 15.7.4 gives the formula only. |
| VCE MGCG is left on at suspend and VCE is not stopped | 13.2 / 15.8: "VCE (Aruba) is not stopped explicitly"; the next start-up's resume reprograms the block. |
| A colour target without CMASK points CMASK at the colour base with slice 0; without FMASK the FMASK base is the colour base and FMASK_SLICE the colour SLICE_TILE_MAX; CMASK/FMASK slice values come from the caller (the CMASK/FMASK surfaces) | 11.2 names the registers but gives no values for a target without them, nor the CMASK slice computation; the values follow the RAT rule of 11.2 (FMASK base = colour base). |
| Without a stencil plane the stencil read/write bases are the depth bases and STENCIL_INFO is 0 (INVALID, tile split 0) | 11.3 gives STENCIL_8 or INVALID only; the bases are then unused by the hardware. |
| A RAT is limited to 16384 elements (PITCH_TILE_MAX = pitch / 8 - 1 in 11 bits); a larger buffer is refused | 11.2 gives the pitch rule without saying what happens past the field; refused rather than truncated. |
| Cayman PA_SC_LINE_CNTL keeps LAST_PIXEL (as Evergreen's) besides DX10_DIAMOND_TEST_ENA; Cayman also writes PA_SC_MODE_CNTL_1 (FORCE_EOV_*, PS_ITER_SAMPLE) as Evergreen does, besides DB_EQAA PS_ITER_SAMPLES | 11.4 lists only what changes on Cayman; the rest is taken as unchanged. |
| Cayman sample locations: all 16 registers are written, zero beyond the pattern's dwords (also for 1x, 2x and 4x); Evergreen writes no locations for 1x | 11.4 describes Mesa's 14-dword sequence for 8x; writing the remaining two zeros changes nothing programmed for 8 samples. |
| PA_SC_CLIPRECT_0_TL/BR use the R600 field layout (X 13:0, Y 29:16) | The Evergreen StateRegisters companion lists no fields for them; section 11 says the model is R600/R700's. |
| Viewport and window scissors are written without WINDOW_OFFSET_DISABLE | 11.5 does not mention it; the start state sets PA_SC_WINDOW_OFFSET to 0, so the offset is zero either way. |
| `EVENT_TYPE_PIPELINESTAT_START` (0x19) of the 11.1 preamble is taken from R600R700.StateRegisters.md | The Evergreen StateRegisters companion does not list the event; section 11 says the model is R600/R700's. |
| Start state: "ring item sizes" are taken as all ten `SQ_*_RING_ITEMSIZE` registers of the companion (ESGS..PSTMP, LSTMP, HSTMP) plus the four `SQ_GS_VERT_ITEMSIZE*`, all 0; the order of writes within the state follows the table, and registers are grouped into a packet only where they are consecutive | 11.1 names the group without listing it; the values are 0 either way, and the packing does not change what the CP programs. |
| `AmdEvergreenVce.hpp` names no RadeonKmsCore VCE type | RadeonKmsCore's `AmdRadeonVce.hpp` (`enum class VceVersion`) and `AmdRadeonFirmware.hpp` (`struct VceVersion`) declare the same name; a file that includes both does not compile. Integration request R4. |
| `SQ_ALU_CONST_BUFFER_SIZE` is written in 256-byte units (16 constants of 16 bytes) | 11.6 says "in units of 16 bytes"; Mesa's evergreen_state.c writes DIV_ROUND_UP(size, 256), which is what the hardware it runs on reads. The document's wording should be corrected ("in units of 16 constants"). |
| The sampler split (18 per stage: PS 0, VS 18, GS 36, HS 54, LS 72, CS 90) and the border index being the stage-relative index | 11.7 gives only the 128-slot space and the border blocks; both facts are from Mesa's evergreen_emit_*_sampler_states. To be added to the document. |
| A shader on the ES hardware stage binds through the VS constant, resource and sampler blocks | The companion lists no ES blocks; Mesa binds a VS running as ES through the VS blocks. |
| Cayman NON_DISP_TILING_ORDER is written as 1 in the 2-bit field at 5:4 (bit 4) | 11.7 and the companion's CM_S_030000 macro give the field, not the value; 1 is the boolean Mesa passes. |
| Textures with 16 samples are refused | LOG2_NUM_FRAGMENTS is 2 bits wide; 16x exists only for Cayman depth (11.4), whose texture form the document does not give. |
| FULL_CACHE_ENA (bit 20) with a DB meta flush, and the colour/stream-out/depth action bits, follow R600R700.md 11.9 | 11.8 says "same mechanism as R700"; the Evergreen companion does not list bit 20 in CP_COHER_CNTL (the fences use it already). There is no FLUSH_AND_INV_CB_META event in the Evergreen list, so none is emitted. |
| The Cayman dispatch rule is applied before any SURFACE_SYNC after a dispatch, not only one with CB/DB destination bits | Safe superset of 11.8's rule (an extra CS_PARTIAL_FLUSH and DEALLOC_STATE costs a few cycles; a missing one hangs the GPU). |
| SQ_PGM_RESOURCES_2 of GS, ES, HS and LS must stay 0; SQ_PGM_RESOURCES_FS is left at the start state's 0 | The companion gives no fields for them. |
| The wavefront divisor uses the per-chip `max_pipes` of 3.4 (16 x pipes) | 11.9 says "pipes"; 11.12 names the same quantity r600_max_quad_pipes, which is that column. |
| The flush before a dispatch flushes the colour cache only for the targets bound as RATs, and always invalidates the constant, vertex and texture caches | 11.9 step 2 says "flush and invalidate caches"; earlier rendering that a kernel reads is flushed when it is bound as a texture. |
| SPI_COMPUTE_NUM_THREAD_X/Y/Z hold the block size itself, not size - 1 | As 11.9 step 5 states. |
| `COPY_DW` control bit 1 set means the destination is memory (bit 0: the source is memory), so draw-auto writes 1 (memory to register) | R600R700.md 10.2 and R600R700.StateRegisters.md (`COPY_DW_DST_IS_MEM [1]`) say so, and `AmdEvergreenCsCheck` follows it; the CommandChecker sentence in main section 10.7 ("bit 1 set (destination is a register)") contradicts both and should be corrected. |
| Draw-auto's initiator SOURCE_SELECT is DI_SRC_SEL_AUTO_INDEX = 2 | 11.11 says "auto index" without the value; the value is from the VolcanicIslandsPolaris and Navi register companions (`VGT_DI_SOURCE_SELECT`), whose field is the same 2 bits at 1:0. To be added to the document. |
| The query EOP packets use event index 5 for BOTTOM_OF_PIPE_TS and no interrupt; stream-out statistics blocks get no fence (they are read after the submission's fence) | 11.11 gives the event and data select but not the index (the fences of 10.6 use 5 for the TS events); it gives a fence only for occlusion, timer and pipeline-statistics blocks. |
| The LDS sizes of 11.12 step 4 are bytes and SQ_LDS_ALLOC's size field is taken as 14 bits (the wavefronts start at bit 14); a layout of 16 KiB or more is refused | The document states bytes and the shift; the compute path writes dwords into the same field (11.9), so the unit is open on hardware. |
| The modulo reciprocal of 11.12 step 6 is truncated to 32 bits (a modulo of 1 gives 1) and is 0 for a modulo of 0 | The document gives (2^32 / modulo) + 1 without saying how it is stored. |
| No width is checked for VGT_STRMOUT_VTX_STRIDE_n beyond non-zero | The StateRegisters companion lists no fields for it. |
| Shader programs end with CF_END (CF_INST 0x20) on Cayman and with END_OF_PROGRAM on the last CF instruction on Evergreen (a NOP is added after a final ALU clause, whose word has no such bit) | The Opcodes companion lists CF_END for Cayman only and END_OF_PROGRAM in the CF words; that Cayman ignores END_OF_PROGRAM and needs CF_END is a reference fact (Mesa r600 `cf_end`). |
| Exports are written with ELEM_SIZE 3 and BARRIER on every CF instruction | The field is in the companion but its value for exports is not; 3 is the value Mesa's r600 assembler writes (reference fact). |
| SIN and COS take their argument in turns: the compiler reduces x to fract(x / 2pi + 0.5) - 0.5 first | The companion gives the opcodes only; the input range of R700 and later is a reference fact (Mesa `tgsi_trig`). The shader-core model follows the same convention, so the test cannot tell it from radians: to check on hardware. |
| Perspective interpolation: GPR 0 holds i in x and j in y; INTERP_ZW then INTERP_XY, each in the four vector slots with j in the even and i in the odd slots, bank swizzle VEC_210 forced; flat inputs with INTERP_LOAD_P0 per channel | 11.10 names the instructions and the parameter selects (0x1C0+) but not their operands or the register of the barycentrics; the sequence is Mesa's (evergreen `tgsi_interp_egcm`), a reference fact. |
| The fragment position comes through SPI_PS_IN_CONTROL_0.POSITION_ADDR with w = 1 / w computed by RECIP_IEEE | The register fields are in the StateRegisters companion; that the SPI writes w (not 1/w) is a reference fact (Mesa). |
| Vertex shaders get the vertex index in GPR 0.x and the instance in GPR 0.w; vertex buffer i is fetch resource 144 + i with USE_CONST_FIELDS and MEGA_FETCH 16 bytes (Evergreen) | The resource partition (144-159 for the VS fetch buffers) is in 11.6/11.7; the GPR 0 convention and the mega-fetch values are Mesa's (reference fact). |
| The cube-map lowering: CUBE with sources (z,y), (z,x), (x,z), (y,z), RECIP_IEEE of |ma|, MULADD s,t by it plus 1.5, then the sample with sources (y, x, w, z) and the bias or LOD moved into the face's partner channel | The companion lists CUBE as a four-slot opcode; its operand order and the +1.5 offset are Mesa's (reference fact). The model implements CUBE with the same convention, so it is open on hardware. |
| Fetch clauses start on a 4-word boundary on both paths | 11.10 states it for R700; the unit applies it to Evergreen and Cayman too (as Mesa does). |
| Semantic ids: COLOR n is 1 + n, FOG 3, GENERIC n 4 + n (SPI_VS_OUT_ID / SPI_PS_INPUT_CNTL) | The registers are in the companion; the numbering is the unit's own choice (the two sides only have to agree). |
| LDS_IDX_OP instructions are not assembled; ALU instructions with the LDS flag are refused | No TGSI program of the parsed form reaches the LDS; the fields and the 28 LDS opcodes are generated. |
| Only the vertex and fragment stages compile; geometry, hull, domain and compute programs are refused (BadArgument) and `standalone = false` is refused (Unsupported) | The parsed TGSI form has no other stage; a program on these chips is always complete (its own CF list ends it). |
| DDX/DDY, loops and indirect addressing do not reach the backend | TgsiParse does not produce them. |
| No `graphics_device()` on AArch64 | `Graphics/Graphics3D/IGraphicsDevice.hpp` has float members, which the AArch64 kernel (`-mgeneral-regs-only`) cannot compile; the device files are empty there (as R300's). The shader backend is offered on every architecture. |
| `present()` copies the image's rows to the screen by the CPU, and refuses (Unsupported) where there is no display | The instance gives the backend `display()` (x86-64, with a monitor's mode set); elsewhere no display exists (R1). |
| `info()` leaves out: instancing with per-instance attributes, compute, multisampling, float/sRGB/integer/compressed formats, mipmapped and array textures, sampled depth, queries, stream-out, copies and resolves, the kFeature2/3 rasterizer and sampler state (anisotropy, custom border colours, depth bias, fill modes, logic ops) | The builders for several of these exist (queries, compute, stream-out, tessellation) but the device does not drive them yet; each is refused (Unsupported, or a null resource) rather than faked, and the fields the interface gates behind an unadvertised feature keep their defaults as it says. |
| Only Float1-Float4 vertex formats; a missing component reads 0 (w: 1) through the resource's DST_SEL | 11.7 gives the buffer resource's DST_SEL fields; the other formats need kFeatureVertexFormats, which is not offered. |
| The anisotropic XY filter codes (2, 3) are not used | The StateRegisters companion names only SQ_TEX_XY_FILTER_POINT and BILINEAR; anisotropy is a kFeature2SamplerState field, not offered. |
| The 3D device's own IBs are not put through the 10.7 check | They write the config registers of the start state and the GPR split, which 10.7 refuses in a client's IB; the IB is the kernel's own. The tests parse every IB independently instead. |
| Front faces: PA_SU_SC_MODE_CNTL FACE = (front_face == Clockwise), judged on screen with window y down | 11.5 names the FACE bit; which winding it means after Vulkan's viewport (y down) is taken from the R300 and Polaris siblings, not from the document. Never seen on hardware. |
| Vertex fetch of a non-indexed draw starts at SQ_VTX_BASE_VTX_LOC = first_vertex (indexed: vertex_offset), VGT_INDX_OFFSET 0 | The CTL constant is in the companion; that the fetch adds it to the auto-generated index is assumed from the reference, not stated in the document. |

## Integration requests

### R1: link the ATOM interpreter into the aarch64 and riscv64 images
- File: CMakeLists.txt (the aarch64 and riscv64 kernel image source lists)
- Change: add `src/Hardware/GraphicsProcessingUnit/AMD/AtomBios.cpp` (today in the BOOTX64 list only), then drop the
  `#if defined(__x86_64__)` guards in `AmdEvergreenRegistration.cpp` (`has_atom_bios`, `asic_init`, `clock_info`).
- Why: without the interpreter a card on those machines cannot be posted (ASIC_Init) or its clocks read (FirmwareInfo, engine PLL).
- Without it: on aarch64 and riscv64 no BIOS is reported and the start stops at its first step (`StartStep::Bios`); on x86-64 all
  works. `AmdEvergreenRegistrationTest` (host, which has the interpreter) covers the path the guards enable.

### R2: a PCI function's legacy interrupt line in the bind context
- File: src/Hardware/Driver/DriverRegistry.hpp (`DriverBindContext` or `PciDeviceInfo`)
- Change: add the function's routed INTx line, e.g. `uint32_t intx_line = 0; bool intx_valid = false; bool intx_level = true;
  bool intx_active_high = false;` filled by the PCI bus scan from the platform's routing (ACPI _PRT / the device tree
  interrupt-map).
- Why: AArch64 images have no message lines (no ITS driver), so an Evergreen card there can only interrupt through INTx.
- Without it: on AArch64 the device polls; on x86-64 it uses MSI (done). The device's line path (`AmdEvergreenDeviceSetup::interrupts`,
  `interrupt_line`, `msi = false` for a level line) is tested with `FakeInterruptLines` in `AmdEvergreenDeviceTest`.

### R3: ATRM and VFCT as BIOS sources
- File: src/Hardware/Driver/DriverRegistry.hpp (`DriverServices`) and the kernel's PCI binding code
- Change: an `amd_radeon::IAmdRadeonBiosSources*` (or a narrower `atrm`/`vfct` provider) in the services, backed by the kernel's
  `AmdVbios` (it has both, x86-64 only); `AmdEvergreenPlatform::atrm`/`vfct` forward to it.
- Why: RadeonKmsCore's BIOS order tries ATRM and VFCT before the expansion ROM; laptops (mobility parts, hybrid graphics) often have
  no readable expansion ROM.
- Without it: the BIOS comes from the expansion ROM (and the aperture on IGPs); a board without a ROM fails the start at
  `StartStep::Bios`.

### R4: one `VceVersion` in RadeonKmsCore
- File: src/Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFirmware.hpp (or AmdRadeonVce.hpp)
- Change: rename one of the two `hardware::amd_radeon::VceVersion` declarations (the firmware file's version struct, say
  `VceFileVersion`) and its users.
- Why: a translation unit cannot include both headers; this unit's device includes `AmdRadeonFirmware.hpp` through the UVD code, so
  its VCE code sits behind `AmdEvergreenVce.hpp`, whose .cpp alone includes `AmdRadeonVce.hpp`.
- Without it: nothing is missing (the split works); the header only forward-declares the RadeonKmsCore types.

### R5: the TGSI parser in the RISC-V kernel
- File: cmake/riscv64.cmake (the kernel source list)
- Change: add `src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp` and `src/Emulation/SoftFloat.cpp` (if not already listed),
  as `cmake/aarch64.cmake` does (the same request as PowerVrRogue's R3).
- Why: `AmdEvergreenShaderBackend::compile` parses TGSI text through `gpu::shader_parsed_source`; the unit is built for RISC-V and the
  RISC-V kernel does not compile the parser, so the link would miss `gcn::parse_tgsi`. `AmdEvergreenGraphicsDevice` (built on
  RISC-V) computes the viewport, the clear colours and the sampler LODs with `emulation::softfloat`, so it needs `SoftFloat.cpp` too.
- Without it: the unit's sources compile for RISC-V (the check compiles objects only); a RISC-V kernel that links the unit needs it.

### R6: `IAmdRadeonConnectorProbe` without a public virtual destructor
- File: src/Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonConnector.hpp
- Change: make the interface's destructor `protected` and non-virtual (`~IAmdRadeonConnectorProbe() = default;`), as every other
  interface of the unit.
- Why: a class implementing it gets a deleting destructor that calls `operator delete`, which the kernel does not have: the image would
  not link. This unit therefore does its own detection (RadeonKmsCore.Platform.md 5) instead of using `AmdRadeonConnectors`.
- Without it: nothing is missing; `AmdEvergreenKms` carries the detection rules itself.

### R7: one `DpBridge` in RadeonKmsCore
- File: src/Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonConnector.hpp and AmdRadeonDp.hpp
- Change: keep one `enum class DpBridge` (AmdRadeonDp.hpp's `{None, Nutmeg, Travis, Other}`) and have AmdRadeonConnector.hpp include it.
- Why: both headers define `hardware::amd_radeon::DpBridge` with different enumerators, so no file can include both (this unit needs
  AmdRadeonDp.hpp; it parses the EDID sink facts itself instead of with `parse_connector_edid`).
- Without it: nothing is missing; `edid_sink_facts` in `AmdEvergreenModes` reads the same facts.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands --test AmdEvergreenChipTest
```

Tests (48): `AmdEvergreenBtcDpmTest` (threads), `AmdEvergreenCaymanDpmTest` (threads), `AmdEvergreenCaymanPmTest` (threads), `AmdEvergreenChipTest`, `AmdEvergreenWindowsTest` (threads), `AmdEvergreenInitTest`, `AmdEvergreenGpuInitTest`,
`AmdEvergreenFirmwareTest`, `AmdEvergreenMicrocodeTest`, `AmdEvergreenRlcTest`, `AmdEvergreenMcTest`, `AmdEvergreenGartTest`,
`AmdEvergreenCpTest`, `AmdEvergreenSubmitTest`, `AmdEvergreenDmaTest`, `AmdEvergreenIrqTest` (threads), `AmdEvergreenVmCheckTest`,
`AmdEvergreenCsCheckTest`, `AmdEvergreenSurfaceTest`, `AmdEvergreenStartStateTest`, `AmdEvergreenFramebufferTest`,
`AmdEvergreenShaderStateTest`, `AmdEvergreenComputeTest`, `AmdEvergreenQueriesTest`, `AmdEvergreenTessellationTest`,
`AmdEvergreenResetTest`, `AmdEvergreenPcieTest`, `AmdEvergreenDisplayTest`, `AmdEvergreenWatermarkTest`, `AmdEvergreenAudioTest`
(threads), `AmdEvergreenUvdClocksTest`, `AmdEvergreenPmTest`, `AmdEvergreenGartTableTest` (threads), `AmdEvergreenDeviceTest` (threads;
VCE on Aruba with `tests/FakeAmdEvergreenVce.hpp`), `AmdEvergreenRegistrationTest`, `AmdEvergreenTrinityDpmTest` (threads),
`AmdEvergreenCypressDpmTest` (threads), `AmdEvergreenCypressPmTest` (threads), `AmdEvergreenSumoDpmTest` (threads),
`AmdEvergreenSumoPmTest` (threads), `AmdEvergreenIsaTest`, `AmdEvergreenShaderBackendTest`, `AmdEvergreenGraphicsDeviceTest`,
`AmdEvergreenTimingFormulaTest`, `AmdEvergreenModesTest`, `AmdEvergreenOutputsTest`, `AmdEvergreenKmsTest` (threads),
`AmdEvergreenTrinityPmTest` (threads). Regenerate the headers with
`python3 -I src/Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/generate_registers.py` (the output is reproducible: the
review after third-round pass 6 regenerated every header and found no difference).

Last check (review after wave 2 pass 6): `compile x86_64: ok (57 sources, 0 warnings)`, `compile aarch64: ok (57 sources, 0 warnings)`,
`compile riscv64: ok (57 sources, 0 warnings)`, all 48 tests passed, `driver-unit-check: AmdEvergreen passed`.
