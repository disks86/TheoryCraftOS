# Intel Gen9 and Gen9.5 graphics (Skylake, Broxton/Apollo Lake, Kaby Lake, Gemini Lake, Coffee Lake, Comet Lake)

This document describes the render, media and compute half ("GT") of the ninth generation of Intel integrated graphics, well enough
to write a driver for it without the reference sources. The display half of these chips is described in
[DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md), the parts of memory management and command submission that all execlist
generations share in [MemoryAndSubmission.md](MemoryAndSubmission.md), the GuC and HuC microcontrollers in [GuCHuC.md](GuCHuC.md), and
the instruction set of the execution units in [ExecutionUnitIsa.md](ExecutionUnitIsa.md). This document covers what is specific to
Gen9 and repeats the shared material only as far as needed to make the sequences here complete.

Companion files (generated tables):

- [Gen9Skylake.Commands.md](Gen9Skylake.Commands.md): every command packet (228), bit by bit.
- [Gen9Skylake.Structures.md](Gen9Skylake.Structures.md): indirect state structures (46) and enumerations (12).
- [Gen9Skylake.Registers.md](Gen9Skylake.Registers.md): GT registers with fields.
- [Gen9Skylake.Formats.md](Gen9Skylake.Formats.md): surface formats with their Gen9 capabilities.

## 1. Scope and identification

All devices are PCI class 0x0300 (or 0x0380 when not the primary adapter), vendor 0x8086, at bus 0 device 2 function 0. The device ID
selects the platform and the GT size. "Gen9.5" (Kaby Lake, Coffee Lake, Whiskey Lake, Amber Lake, Comet Lake, Gemini Lake) is the same
GT architecture as Gen9 with small differences listed in section 16; a driver treats all of them as graphics version 9.

Two families exist and differ in many details throughout this document:

- **Big core** (Skylake, Kaby Lake, Coffee Lake, Whiskey Lake, Amber Lake, Comet Lake): has a last-level cache shared with the CPU
  ("LLC"), 7 threads per EU, up to 3 slices of 3 subslices of 8 EUs, a 24 MHz reference for the command streamer timestamp.
- **Low power, "Gen9 LP"** (Broxton, sold as Apollo Lake, and Gemini Lake): no LLC, 6 threads per EU, one slice of at most 3 subslices
  of 6 EUs, 19.2 MHz reference, pooled EUs, different power management register layout and firmware checks.

### 1.1 Device IDs

The table is generated from Mesa `include/pci_ids/iris_pci_ids.h`. The column "info" is the Mesa device description that the ID maps
to; its suffix gives the GT size used by sections 3 and 11.

| Device ID | Info | Platform | Marketing name |
|---|---|---|---|
| 0x1902 | skl_gt1 | SKL GT1 | Intel(R) HD Graphics 510 |
| 0x1906 | skl_gt1 | SKL GT1 | Intel(R) HD Graphics 510 |
| 0x190a | skl_gt1 | SKL GT1 | Intel(R) HD Graphics |
| 0x190b | skl_gt1 | SKL GT1 | Intel(R) HD Graphics 510 |
| 0x190e | skl_gt1 | SKL GT1 | Intel(R) HD Graphics |
| 0x1912 | skl_gt2 | SKL GT2 | Intel(R) HD Graphics 530 |
| 0x1913 | skl_gt2 | SKL GT2F | Intel(R) HD Graphics |
| 0x1915 | skl_gt2 | SKL GT2F | Intel(R) HD Graphics |
| 0x1916 | skl_gt2 | SKL GT2 | Intel(R) HD Graphics 520 |
| 0x1917 | skl_gt2 | SKL GT2F | Intel(R) HD Graphics |
| 0x191a | skl_gt2 | SKL GT2 | Intel(R) HD Graphics |
| 0x191b | skl_gt2 | SKL GT2 | Intel(R) HD Graphics 530 |
| 0x191d | skl_gt2 | SKL GT2 | Intel(R) HD Graphics P530 |
| 0x191e | skl_gt2 | SKL GT2 | Intel(R) HD Graphics 515 |
| 0x1921 | skl_gt2 | SKL GT2 | Intel(R) HD Graphics 520 |
| 0x1923 | skl_gt3 | SKL GT3 | Intel(R) HD Graphics 535 |
| 0x1926 | skl_gt3 | SKL GT3 | Intel(R) Iris(R) Graphics 540 |
| 0x1927 | skl_gt3 | SKL GT3 | Intel(R) Iris(R) Graphics 550 |
| 0x192a | skl_gt4 | SKL GT4 | Intel(R) HD Graphics |
| 0x192b | skl_gt3 | SKL GT3 | Intel(R) Iris(R) Graphics 555 |
| 0x192d | skl_gt3 | SKL GT3 | Intel(R) Iris(R) Graphics P555 |
| 0x1932 | skl_gt4 | SKL GT4 | Intel(R) Iris(R) Pro Graphics 580 |
| 0x193a | skl_gt4 | SKL GT4 | Intel(R) Iris(R) Pro Graphics P580 |
| 0x193b | skl_gt4 | SKL GT4 | Intel(R) Iris(R) Pro Graphics 580 |
| 0x193d | skl_gt4 | SKL GT4 | Intel(R) Iris(R) Pro Graphics P580 |
| 0x0a84 | bxt | BXT 3 | Intel(R) HD Graphics |
| 0x1a84 | bxt | BXT 3 | Intel(R) HD Graphics |
| 0x1a85 | bxt_2x6 | BXT 2 | Intel(R) HD Graphics |
| 0x5a84 | bxt | APL 3 | Intel(R) HD Graphics 505 |
| 0x5a85 | bxt_2x6 | APL 2 | Intel(R) HD Graphics 500 |
| 0x3184 | glk | GLK 3 | Intel(R) UHD Graphics 605 |
| 0x3185 | glk_2x6 | GLK 2 | Intel(R) UHD Graphics 600 |
| 0x5902 | kbl_gt1 | KBL GT1 | Intel(R) HD Graphics 610 |
| 0x5906 | kbl_gt1 | KBL GT1 | Intel(R) HD Graphics 610 |
| 0x590a | kbl_gt1 | KBL GT1 | Intel(R) HD Graphics |
| 0x5908 | kbl_gt1 | KBL GT1 | Intel(R) HD Graphics |
| 0x590b | kbl_gt1 | KBL GT1 | Intel(R) HD Graphics 610 |
| 0x590e | kbl_gt1 | KBL GT1 | Intel(R) HD Graphics |
| 0x5913 | kbl_gt1_5 | KBL GT1.5 | Intel(R) HD Graphics |
| 0x5915 | kbl_gt1_5 | KBL GT1.5 | Intel(R) HD Graphics |
| 0x5917 | kbl_gt2 | KBL GT2 | Intel(R) UHD Graphics 620 |
| 0x5912 | kbl_gt2 | KBL GT2 | Intel(R) HD Graphics 630 |
| 0x5916 | kbl_gt2 | KBL GT2 | Intel(R) HD Graphics 620 |
| 0x591a | kbl_gt2 | KBL GT2 | Intel(R) HD Graphics P630 |
| 0x591b | kbl_gt2 | KBL GT2 | Intel(R) HD Graphics 630 |
| 0x591d | kbl_gt2 | KBL GT2 | Intel(R) HD Graphics P630 |
| 0x591e | kbl_gt2 | KBL GT2 | Intel(R) HD Graphics 615 |
| 0x5921 | kbl_gt2 | KBL GT2F | Intel(R) HD Graphics 620 |
| 0x5923 | kbl_gt3 | KBL GT3 | Intel(R) HD Graphics 635 |
| 0x5926 | kbl_gt3 | KBL GT3 | Intel(R) Iris(R) Plus Graphics 640 (Kaby Lake GT3e) |
| 0x5927 | kbl_gt3 | KBL GT3 | Intel(R) Iris(R) Plus Graphics 650 (Kaby Lake GT3e) |
| 0x593b | kbl_gt4 | KBL GT4 | Intel(R) HD Graphics |
| 0x591c | kbl_gt2 | AML-KBL | Intel(R) UHD Graphics 615 |
| 0x87c0 | kbl_gt2 | AML-KBL | Intel(R) UHD Graphics 617 |
| 0x87ca | cfl_gt2 | AML-CFL | Intel(R) UHD Graphics |
| 0x3e90 | cfl_gt1 | CFL GT1 | Intel(R) UHD Graphics 610 |
| 0x3e93 | cfl_gt1 | CFL GT1 | Intel(R) UHD Graphics 610 |
| 0x3e99 | cfl_gt1 | CFL GT1 | Intel(R) UHD Graphics 610 |
| 0x3e9c | cfl_gt1 | CFL GT1 | Intel(R) UHD Graphics 610 |
| 0x3e91 | cfl_gt2 | CFL GT2 | Intel(R) UHD Graphics 630 |
| 0x3e92 | cfl_gt2 | CFL GT2 | Intel(R) UHD Graphics 630 |
| 0x3e96 | cfl_gt2 | CFL GT2 | Intel(R) UHD Graphics P630 |
| 0x3e98 | cfl_gt2 | CFL GT2 | Intel(R) UHD Graphics 630 |
| 0x3e9a | cfl_gt2 | CFL GT2 | Intel(R) UHD Graphics P630 |
| 0x3e9b | cfl_gt2 | CFL GT2 | Intel(R) UHD Graphics 630 |
| 0x3e94 | cfl_gt2 | CFL GT2 | Intel(R) UHD Graphics P630 |
| 0x3ea9 | cfl_gt2 | CFL GT2 | Intel(R) UHD Graphics 620 |
| 0x3ea5 | cfl_gt3 | CFL GT3 | Intel(R) Iris(R) Plus Graphics 655 |
| 0x3ea6 | cfl_gt3 | CFL GT3 | Intel(R) Iris(R) Plus Graphics 645 |
| 0x3ea7 | cfl_gt3 | CFL GT3 | Intel(R) HD Graphics |
| 0x3ea8 | cfl_gt3 | CFL GT3 | Intel(R) Iris(R) Plus Graphics 655 |
| 0x3ea1 | cfl_gt1 | WHL GT1 | Intel(R) UHD Graphics 610 |
| 0x3ea4 | cfl_gt1 | WHL GT1 | Intel(R) UHD Graphics |
| 0x3ea0 | cfl_gt2 | WHL GT2 | Intel(R) UHD Graphics 620 |
| 0x3ea3 | cfl_gt2 | WHL GT2 | Intel(R) UHD Graphics |
| 0x3ea2 | cfl_gt3 | WHL GT3 | Intel(R) UHD Graphics |
| 0x9b21 | cfl_gt1 | CML GT1 | Intel(R) UHD Graphics |
| 0x9ba0 | cfl_gt1 | CML GT1 | Intel(R) UHD Graphics |
| 0x9ba2 | cfl_gt1 | CML GT1 | Intel(R) UHD Graphics |
| 0x9ba4 | cfl_gt1 | CML GT1 | Intel(R) UHD Graphics |
| 0x9ba5 | cfl_gt1 | CML GT1 | Intel(R) UHD Graphics 610 |
| 0x9ba8 | cfl_gt1 | CML GT1 | Intel(R) UHD Graphics 610 |
| 0x9baa | cfl_gt1 | CML GT1 | Intel(R) UHD Graphics |
| 0x9bab | cfl_gt1 | CML GT1 | Intel(R) UHD Graphics |
| 0x9bac | cfl_gt1 | CML GT1 | Intel(R) UHD Graphics |
| 0x9b41 | cfl_gt2 | CML GT2 | Intel(R) UHD Graphics |
| 0x9bc0 | cfl_gt2 | CML GT2 | Intel(R) UHD Graphics |
| 0x9bc2 | cfl_gt2 | CML GT2 | Intel(R) UHD Graphics |
| 0x9bc4 | cfl_gt2 | CML GT2 | Intel(R) UHD Graphics |
| 0x9bc5 | cfl_gt2 | CML GT2 | Intel(R) UHD Graphics 630 |
| 0x9bc6 | cfl_gt2 | CML GT2 | Intel(R) UHD Graphics P630 |
| 0x9bc8 | cfl_gt2 | CML GT2 | Intel(R) UHD Graphics 630 |
| 0x9bca | cfl_gt2 | CML GT2 | Intel(R) UHD Graphics |
| 0x9bcb | cfl_gt2 | CML GT2 | Intel(R) UHD Graphics |
| 0x9bcc | cfl_gt2 | CML GT2 | Intel(R) UHD Graphics |
| 0x9be6 | cfl_gt2 | CML GT2 | Intel(R) UHD Graphics P630 |
| 0x9bf6 | cfl_gt2 | CML GT2 | Intel(R) UHD Graphics P630 |

Differences between the two reference trees (re-check when adding IDs; Linux `include/drm/intel/pciids.h`):

- Linux has no entries for 0x9BA0, 0x9BAB, 0x9BC0 and 0x9BCB; Mesa does.
- Linux classes 0x1913, 0x1915 and 0x1917 as Skylake GT1.5 and 0x192A as GT3; Mesa maps the first three to its GT2 description and
  0x192A to GT4. The actual slice, subslice and EU counts must in any case be read from the fuses (section 3.2), so the difference
  only matters for the static limits in section 11.
- Linux treats the Kaby Lake GT4 ID 0x593B with its GT3 description (two video decode engines).
- Whiskey Lake and the Coffee Lake based Amber Lake ID 0x87CA are handled as Coffee Lake; the Kaby Lake based Amber Lake IDs 0x591C and
  0x87C0 as Kaby Lake. Comet Lake has its own platform name but behaves as Coffee Lake everywhere in this document unless stated.

### 1.2 Revisions and steppings

The PCI revision ID selects the stepping. Several workarounds are conditional on it.

| Platform | Revision ID to stepping |
|---|---|
| Skylake | 0x6 = G0, 0x7 = H0, 0x9 = J0, 0xA = I1 |
| Kaby Lake | 0x1 = B0, 0x2 = C0, 0x3 = D0, 0x4 = F0, 0x5 = C0, 0x6 = D1, 0x7 = G0 |
| Broxton | 0xA = C0, 0xB = C0, 0xC = D0, 0xD = E0 |
| Gemini Lake | 0x3 = B0 |
| Coffee Lake, Comet Lake | no table; no stepping-dependent behaviour |

A revision that is not in the table is treated as the next higher listed one; a revision above the last entry counts as newer than
every listed stepping. Skylake revisions below 0x6 (steppings A to F) were pre-production and are treated as the first listed entry.
Source: Linux `drivers/gpu/drm/i915/intel_step.c`.

### 1.3 Feature summary

| Feature | Big core | Gen9 LP |
|---|---|---|
| Engines | RCS0, BCS0, VCS0, VECS0; GT3 and GT4 add VCS1 | RCS0, BCS0, VCS0, VECS0 |
| Submission | Execlists (logical ring contexts); GuC submission possible but not default | same |
| Address spaces | 48-bit per-process GTT (4-level), global GTT up to 4 GiB | same |
| Page sizes in PPGTT | 4 KiB and 64 KiB (the reference enables only these two on Gen9); 2 MiB entries exist in the format but are not used by the reference on Gen9 (unverified) | same |
| DMA address width | 39 bits | 39 bits |
| LLC shared with CPU | yes | no (CPU cache snooping available) |
| Coherent GGTT (CPU writes through the aperture) | yes | no: after aperture writes, a write barrier and a posting read of an MMIO register (section 9.1) |
| RC6 | yes | yes, depends on firmware setup (section 15) |
| Per-engine reset | yes | yes |
| GuC / HuC firmware | optional | optional |
| CS timestamp frequency | 12 MHz (24 MHz crystal divided by 2) | 19.2 MHz |
| Compressed textures | BC1-7, ETC1/2, EAC, ASTC LDR | same plus ASTC HDR |

## 2. Sources

Linux kernel 7.4-rc7 (commit 21eda3ea), i915 driver. Paths are relative to `drivers/gpu/drm/i915/` unless they start with
`include/`.

| File | Used for |
|---|---|
| `include/drm/intel/pciids.h`, `i915_pci.c`, `intel_device_info.c`, `intel_step.c` | IDs, feature flags, steppings |
| `gt/intel_engine_cs.c`, `gt/intel_engine_regs.h` | engine bases, context sizes, ring registers, stop sequence |
| `gt/intel_lrc.c`, `gt/intel_lrc_reg.h`, `gt/intel_lrc.h` | context image layout, indirect context workaround batch |
| `gt/intel_execlists_submission.c` | ELSP protocol, context status buffer, flush sequences |
| `gt/gen8_engine_cs.c` | flush and breadcrumb command sequences |
| `gt/intel_workarounds.c` | all GT, engine, context and whitelist workarounds |
| `gt/intel_gt_regs.h`, `i915_reg.h` | register offsets and bits |
| `gt/intel_gpu_commands.h` | MI and PIPE_CONTROL encodings |
| `intel_uncore.c` | forcewake domains, ranges, shadowed registers |
| `gt/intel_mocs.c` | MOCS tables |
| `gt/intel_rc6.c`, `gt/intel_rps.c`, `gt/intel_gt_clock_utils.c`, `intel_pcode.c` | RC6, frequency scaling, clocks, mailbox |
| `gt/intel_sseu.c` | slice/subslice/EU fuses and power gating |
| `gt/intel_reset.c` | reset sequences |
| `gt/intel_gt_irq.c`, `i915_irq.c` | interrupt tree |
| `gt/intel_ggtt.c`, `gt/gen8_ppgtt.c`, `gt/intel_gtt.c`, `gem/i915_gem_stolen.c` | GGTT, PPGTT, PAT, stolen memory |
| `gt/gen9_renderstate.c` (data only), `gt/intel_renderstate.c` | golden context batch |
| `gt/uc/intel_uc_fw.c`, `gt/uc/intel_guc_fw.c`, `gt/uc/intel_uc.c`, `gt/intel_wopcm.c` | firmware names, load preparation, WOPCM |
| `display/intel_dmc.c` | display firmware names (only the names) |
| `intel_clock_gating.c` | clock gating workarounds |
| `i915_cmd_parser.c` | blitter command validation |
| `include/uapi/drm/i915_drm.h` | user interface numbers |

Mesa, version 27.0.0-devel (commit 3a97c266).

| File | Used for |
|---|---|
| `include/pci_ids/iris_pci_ids.h` | device IDs and names |
| `src/intel/dev/intel_device_info.c` | per-GT limits (threads, URB, L3 banks) |
| `src/intel/genxml/gen90.xml` and the files it imports | every command, structure and register layout |
| `src/intel/common/intel_l3_config.c`, `intel_urb_config.c`, `intel_sample_positions.c` | L3 partitions, URB split, sample positions |
| `src/intel/isl/isl.c`, `isl_gfx8.c`, `isl_gfx9.c`, `isl_format.c`, `isl_format_layout.csv`, `isl_surface_state.c` | surface layout and formats |
| `src/gallium/drivers/iris/iris_state.c`, `iris_pipe_control.c`, `iris_draw.c`, `iris_resolve.c`, `iris_bufmgr.h` | state emission rules and workarounds |
| `src/intel/vulkan/genX_init_state.c`, `genX_cmd_buffer.c`, `genX_gfx_state.c`, `anv_image.c`, `anv_private.h` | the same from the Vulkan driver |

Where the two trees disagree, the difference is stated at the place it matters.

## 3. Hardware overview

### 3.1 Blocks

- **Command streamers (engines).** Each engine has a ring-register block at its own MMIO base and executes one logical context at a
  time. Render (RCS) owns the 3D pipeline, GPGPU and media pipelines; blitter (BCS) the 2D copy commands; video (VCS0, VCS1) the MFX,
  HCP, HuC and VDEnc fixed-function codec blocks; video enhancement (VECS) the VEBOX and scaler.
- **Slices, subslices and EUs.** The render engine's shaders run on execution units grouped in subslices (each with a sampler, a data
  port and a thread dispatcher) which are grouped in slices (each with its own L3 cache bank set and fixed-function back end).
- **L3 cache and URB.** A cache inside the GT that is partitioned by a register into the URB (vertex data between pipeline stages), a
  data-port area, read-only client area and optional shared local memory for compute.
- **GTT.** One global table (GGTT) used by the display, by context images, ring buffers and firmware; and per-process 4-level tables
  (PPGTT) for everything a batch references.
- **Power management.** Render and media power wells with forcewake requests, RC6 with a hardware state machine, frequency requests
  (RPS), and a mailbox to the CPU's power control unit ("pcode").
- **GuC, HuC, DMC.** Optional microcontroller for scheduling (not needed with execlists), HEVC/VP9 bitstream helper, and the display
  state-save microcode.

| Engine | MMIO base | Class | Reset domain bit in GDRST | Interrupt bank |
|---|---|---|---|---|
| RCS0 | 0x02000 | render | 1 | GT0 bits 15:0 |
| VCS0 | 0x12000 | video decode | 2 | GT1 bits 15:0 |
| VCS1 | 0x1C000 | video decode | 7 | GT1 bits 31:16 |
| VECS0 | 0x1A000 | video enhancement | 4 | GT3 bits 15:0 |
| BCS0 | 0x22000 | copy | 3 | GT0 bits 31:16 |

### 3.2 Discovering slices, subslices and EUs

Read once at start (no forcewake domain needed beyond GT):

1. `FUSE2` at 0x9120: bits 27:25 are a mask of enabled slices (bit 25 = slice 0). Bits 23:20 are a mask of **disabled** subslices,
   the same for every slice. Subslice positions 0 to 2 exist on LP parts (one slice only) and 0 to 3 on big core (up to three
   slices), so the enabled mask is `~disable & 0x7` or `~disable & 0xf`.
2. For each enabled slice s, `EU_DISABLE(s)` at 0x9134 + 4*s holds 8 disable bits per subslice: subslice n uses bits 8n+7:8n. The
   number of EUs in a subslice is 8 minus the population count of its byte.
3. Total EUs is the sum. EUs per subslice is the rounded-up average. A subslice with exactly 7 EUs is recorded per slice, because of
   the IZ hashing workaround in section 16.2.

Derived capabilities, which decide how `R_PWR_CLK_STATE` may be programmed (section 15.4):

| Capability | Condition |
|---|---|
| Slice power gating | big core and more than one slice |
| Subslice power gating | LP and more than one subslice |
| EU power gating | more than 2 EUs per subslice |
| Pooled EU | LP with exactly 3 enabled subslices |

Pooled EU: on an LP part with all three subslices present, part of the EUs form a pool that the hardware balances between
subslices. The minimum number of EUs in the pool is then 9 (the reference code also carries the values 3, for subslice 0 or 2 missing,
and 6, for subslice 1 missing, but with a subslice missing the pool is not enabled at all). When the pool is enabled, the golden
context and the indirect-context batch must program it (sections 7.4 and 10.4).

### 3.3 Static limits per GT size

From Mesa `src/intel/dev/intel_device_info.c`. "Threads" are maximum thread counts programmed into the stage state commands. URB
entry limits are in entries; "L3 banks" feeds the L3 size computation in section 11.1.

| GT | Slices x subslices x EUs | L3 banks | Max VS/HS/DS/GS threads | Max PS threads per PSD | Max CS threads | Notes |
|---|---|---|---|---|---|---|
| SKL/KBL/CFL GT1 | 1 x 2 x 6 | 2 | 336 | 64 | 56 (KBL: 42) | max VS URB entries 928; KBL and CFL GT1: max GS entries 256 |
| KBL GT1.5 | 1 x 3 x 6 | 4 | 336 | 64 | 42 | |
| GT2 | 1 x 3 x 8 | 4 | 336 | 64 | 56 | |
| GT3 | 2 x 3 x 8 | 8 | 336 | 64 | 56 | |
| GT4 | 3 x 3 x 8 | 12 | 336 | 64 | 56 | URB limited to 1008 KiB |
| BXT/GLK 3x6 | 1 x 3 x 6 | 2 | 112 | 64 | 36 | 6 threads per EU |
| BXT/GLK 2x6 | 1 x 2 x 6 | 1 (BXT), 2 (GLK) | 56 | 64 | 36 | 6 threads per EU |

URB entry limits:

| | Min VS | Min HS | Min DS | Min GS | Max VS | Max HS | Max DS | Max GS |
|---|---|---|---|---|---|---|---|---|
| Big core | 64 | 0 (1 when used) | 34 | 16 | 1856 (GT1: 928) | 672 | 1120 | 640 (KBL/CFL GT1: 256) |
| LP 3x6 | 34 | 1 | 34 | 2 | 704 | 256 | 416 | 256 |
| LP 2x6 | 34 | 1 | 34 | 2 | 352 | 128 | 208 | 128 |

The push-constant area of the URB is 32 KiB on every Gen9 part. Maximum compute threads per subslice is the CS value above; the value
programmed into `MEDIA_VFE_STATE` is that number times the number of enabled subslices, minus one.

## 4. Bus resources and bring-up prerequisites

| Resource | Content |
|---|---|
| BAR0 (64-bit, 16 MiB), "GTTMMADR" | Offsets 0x000000 to 0x7FFFFF: MMIO registers. Offsets 0x800000 to 0xFFFFFF: the global GTT, an array of 64-bit entries |
| BAR2 (64-bit, prefetchable), "GMADR" | Aperture: a CPU view of the first part of the GGTT address space (size from the BAR, typically 256 MiB) |
| BAR4 | Legacy I/O (VGA index/data access to MMIO); not needed |
| Expansion ROM / ACPI OpRegion | Video BIOS tables, see the display document |

PCI configuration space fields of device 0:2.0:

| Offset | Width | Field |
|---|---|---|
| 0x50 | 16 | Graphics control ("GMCH control"). Bits 7:6 = GGTT size code n: 0 means no GGTT, otherwise the table occupies (1 << n) MiB, that is 2, 4 or 8 MiB, giving 1 << (n + 17) entries of 4 KiB. Bits 15:8 = stolen memory size code |
| 0x5C | 32 | Base of stolen memory: bits 31:20 are the physical address of its first megabyte |

Stolen size code v (bits 15:8 of offset 0x50): v below 0xF0 means v * 32 MiB; v from 0xF0 up means (v - 0xF0) * 4 MiB + 4 MiB.

Stolen memory is main memory reserved by firmware that the CPU must not use for anything else. On Gen9 it holds the firmware
framebuffer, the RC6 context on LP parts, and may be used for framebuffer compression. The first 4 KiB must not be used. A driver
does not have to allocate from it at all; it must only leave the reserved portion (section 15.2) alone.

Bring-up order:

1. Enable memory decoding and bus mastering in the PCI command register. Set the DMA mask to 39 bits.
2. Map BAR0. Split it at 8 MiB into register space and GGTT entries. Map BAR2 write-combined if the aperture is used.
3. Clear any forcewake request left by firmware (section 6.1) and take the forcewake domains that the following steps need.
4. Read device ID, revision, fuses (section 3.2), the clock configuration (section 15.5).
5. Interrupts: one MSI vector. Legacy INTx works too. Mask everything before enabling (section 14).
6. Firmware: none is required for rendering with execlists. DMC is needed for the deepest display power states only. HuC (and with
   it GuC, which authenticates it) is needed only for some media encode modes.
7. Continue with section 7.

## 5. Register reference

All registers are 32-bit, little-endian, in the first 8 MiB of BAR0. The complete lists are in
[Gen9Skylake.Registers.md](Gen9Skylake.Registers.md). This section tables the registers a driver cannot do without and explains
the conventions.

**Masked registers.** Many GT registers ignore a write unless the upper half says which bits to change: bits 31:16 are a write mask
for bits 15:0. To set bit n write `(1 << (n + 16)) | (1 << n)`; to clear it write `1 << (n + 16)`. Reading returns the value in
bits 15:0 and zero in the mask half. In the tables "masked" in the access column marks them. A masked register can be updated without
reading it first, which is why they can be programmed from a batch with `MI_LOAD_REGISTER_IMM`.

### 5.1 Per-engine registers

Offsets are relative to the engine's MMIO base (section 3.1). Source: Linux `gt/intel_engine_regs.h`.

| Offset | Name | Access | Content |
|---|---|---|---|
| 0x028 | EXCC | masked | Execlist/context control chicken bits |
| 0x030 | RING_TAIL | RW | Bits 20:3: offset of the first free qword in the ring. Never written directly with execlists; lives in the context image |
| 0x034 | RING_HEAD | RW | Bits 20:2: offset of the next command; bits 31:21 wrap count |
| 0x038 | RING_START | RW | GGTT address of the ring buffer, page aligned |
| 0x03C | RING_CTL | RW | Bits 20:12: ring size in pages minus one (so the value is `size_in_bytes - 4096`); bit 11 waiting for event; bit 10 waiting on a semaphore; bit 0 ring valid |
| 0x050 | PSMI_CTL | masked | Bit 3 sleep indicator, bit 2 sleep-message disable (video engines) |
| 0x054 | PWRCTX_MAXCNT | RW | Bits 19:0: idle time before the engine may power down (RC6 "max idle") |
| 0x05C | ACTHD_UDW | RO | Upper 16 bits of the active head |
| 0x060 | DMA_FADD_UDW | RO | Upper bits of the fetch address |
| 0x064 | IPEIR | RO | Error identity |
| 0x068 | IPEHR | RO | Header of the command being executed (or that failed) |
| 0x06C | INSTDONE | RO | Unit-done bits of the command streamer (for hang diagnosis) |
| 0x070 | INSTPS | RO | Instruction parser state |
| 0x074 | ACTHD | RO | Address of the command being executed, in the batch or the ring |
| 0x078 | DMA_FADD | RO | Address being fetched |
| 0x080 | HWS_PGA | RW | GGTT address of the global hardware status page of this engine (page aligned) |
| 0x094 | NOPID | RO | Last MI_NOOP identification value; also used as the "empty" value of unused non-privileged slots |
| 0x098 | HWSTAM | RW | Mask of events written to the status page; write 0xFFFFFFFF |
| 0x09C | MI_MODE | masked | Bit 8 STOP_RING: stop parsing; bit 9 MODE_IDLE (read only): engine idle; bit 6 VS timer dispatch |
| 0x0A8 | IMR | RW | Interrupt mask of this engine toward the GT interrupt registers; a 1 masks. See section 14 |
| 0x0B0 | EIR | RW1C | Error identity; write ones to clear |
| 0x0B4 | EMR | RW | Error mask; a 1 masks the error |
| 0x0B8 | ESR | RO | Error status (unmasked) |
| 0x0C0 | INSTPM | masked | Instruction parser mode |
| 0x0C8 | R_PWR_CLK_STATE | RW | Render engine only. Slice/subslice/EU power state requested by the running context (section 15.4) |
| 0x0D0 | RESET_CTL | masked | Bit 0 request reset, bit 1 ready for reset (RO), bit 2 catastrophic error (write 1 to clear) |
| 0x110 | BBSTATE | RW | Batch state; bit 5: batch is in the PPGTT |
| 0x114, 0x11C | SBBADDR, SBBADDR_UDW | RO | Second-level batch address |
| 0x118 | SBBSTATE | RO | Second-level batch state |
| 0x140, 0x168 | BBADDR, BBADDR_UDW | RO | Address of the batch being executed; bit 0 valid |
| 0x158 | BB_OFFSET | RO | Offset in the batch |
| 0x1C0 | BB_PER_CTX_PTR | RW | Per-context workaround batch: GGTT address, bit 0 valid. Not used on Gen9 |
| 0x1C4 | INDIRECT_CTX | RW | Indirect context batch: GGTT address (bits 31:6) and size in 64-byte units (bits 5:0) |
| 0x1C8 | INDIRECT_CTX_OFFSET | RW | Bits 15:6: position in the context restore, in dwords, at which the indirect batch runs; 0x26 on Gen9 |
| 0x1D0 | ECOSKPD | masked | ECO bits |
| 0x230 | ELSP | WO | Execlist submit port (section 10.2) |
| 0x234, 0x238 | EXECLIST_STATUS lo, hi | RO | Low: status bits of the current execlist; high: context ID of the running context |
| 0x244 | CONTEXT_CONTROL | masked | Bit 0 restore inhibit, bit 1 resource streamer enable, bit 2 save inhibit, bit 3 inhibit synchronous context switch |
| 0x24C | SEMA_WAIT_POLL | RW | Poll interval of MI_SEMAPHORE_WAIT in microseconds |
| 0x270 + 8n, 0x274 + 8n | PDP n low, high (n = 0..3) | RW | Page directory pointers of the running context; PDP0 holds the PML4 address in 4-level mode |
| 0x29C | RING_MODE ("GFX_MODE") | masked | Bit 15 execlist enable, bit 13 explicit TLB invalidation, bit 12 surface fault enable, bit 11 replay mode, bit 9 PPGTT enable, bit 7 48-bit PPGTT |
| 0x358, 0x35C | TIMESTAMP, upper | RO | Free-running engine timestamp (36 bits), ticks at the CS timestamp frequency |
| 0x370 + 8n | CONTEXT_STATUS_BUF n (n = 0..5) | RO | Context status buffer entries; low dword status, high dword context ID |
| 0x3A0 | CONTEXT_STATUS_PTR | masked | Bits 2:0 write pointer (hardware), bits 10:8 read pointer (software); mask in bits 31:16 |
| 0x3A8 | CTX_TIMESTAMP | RW | Runtime of the current context, saved and restored with it |
| 0x400 to 0x41C | MI_PREDICATE_SRC0, SRC1, DATA, RESULT, RESULT_1, RESULT_2 | RW | Operands and result for MI_PREDICATE (render) |
| 0x4D0 + 4n | FORCE_TO_NONPRIV n (n = 0..11) | RW | Registers that unprivileged batches may write (section 16.4) |
| 0x600 + 8n | CS_GPR n (n = 0..15), 64-bit each | RW | General purpose registers for MI_MATH |

The global status page of an engine (the page named by HWS_PGA) is written by the hardware as follows, in dword indexes: 0x10 to
0x1B hold the six context status buffer entries (two dwords each, a copy of CONTEXT_STATUS_BUF), 0x1F the context status write
pointer. Dwords 0x30 upward are free for software (`MI_STORE_DWORD_INDEX`, `PIPE_CONTROL` with store-data-index). Reading the status
buffer from this page instead of the registers avoids taking forcewake in the interrupt handler.

### 5.2 Global GT registers a driver must touch

| Offset | Name | Use |
|---|---|---|
| 0x0D00 | RPM_CONFIG0 | Bit 3: crystal frequency, 0 = 19.2 MHz, 1 = 24 MHz (read only, informational) |
| 0x0D40, 0x0D48 | RC6_LOCATION, RC6_CTX_BASE | LP: where firmware put the RC6 context (section 15.2) |
| 0x0D84, 0x0D88, 0x130044 | FORCEWAKE_ACK render, media, GT | Forcewake acknowledge (section 6.1) |
| 0x0FDC | MCR_SELECTOR | Steering of per-slice/subslice registers (section 6.3) |
| 0x4090 | GAM_ECOCHK | Memory interface chicken bits (workarounds) |
| 0x4094 | RING_FAULT (one register for all engines) | Page fault report: bits 16:12 engine ID, bits 10:3 source unit, bits 2:1 fault type, bit 0 valid. Bit 11 (GGTT) is the pre-Gen8 meaning; on Gen9 the GGTT indication is FAULT_TLB_DATA1 bit 4 |
| 0x4B10, 0x4B14 | FAULT_TLB_DATA0, 1 | Faulting address: DATA0 holds address bits 43:12, DATA1 bits 3:0 hold address bits 47:44, DATA1 bit 4 is set for a GGTT address |
| 0x40E0, 0x40E4 | PRIVATE_PAT low, high | PPGTT page attribute table (section 9.3) |
| 0x7000, 0x7004, 0x7008 | CACHE_MODE_0, CACHE_MODE_1, GT_MODE | Masked render chicken registers, context saved |
| 0x7034 | L3CNTLREG | L3 partition (section 11.1), context saved |
| 0x9120, 0x9134 + 4s | FUSE2, EU_DISABLE | Topology (section 3.2) |
| 0x9400 to 0x9434 | UCGCTL1.., MISCCPCTL (0x9424), UCGCTL6 (0x9430) | Unit clock gating |
| 0x941C | GDRST | Reset request (section 15.6) |
| 0xA008 to 0xA0C8 | RPS and RC6 block | Section 15 |
| 0xA168 | PMINTRMSK | RPS interrupt mask toward the PM interrupt bank |
| 0xA188, 0xA270, 0xA278 | FORCEWAKE GT, media, render | Forcewake requests (section 6.1) |
| 0xA210 | PG_ENABLE | Render (bit 0) and media (bit 1) power gating enables |
| 0xA26C | CTC_MODE | Timestamp clock selection (section 15.5) |
| 0xB020 + 4i | LNCFCMOCS i (i = 0..31) | L3 control MOCS table |
| 0xC800, 0xC900, 0xCA00, 0xCB00, 0xCC00 (+ 4i) | MOCS table of RCS, VCS0, VCS1, VECS, BCS | Section 9.4 |
| 0x44200 | MASTER_IRQ | Interrupt master (section 14) |
| 0x44300 + 0x10n | GT ISR/IMR/IIR/IER n | GT interrupt banks |
| 0x101008 | GFX_FLSH_CNTL | Write 1 to flush GGTT updates into the TLBs (big core; section 9.1 for LP) |
| 0x138124, 0x138128, 0x13812C | PCODE mailbox, DATA0, DATA1 | Section 6.4 |
| 0x138108 | RC6 residency counter | Time spent in RC6; 1.28 microsecond units on big core, 833.33 ns units (count x 10000 / 12 ns) on LP |
| 0x145998 (big core), 0x138170 (LP) | RP_STATE_CAP | Frequency limits (section 15.3) |

The fault registers are read after an error interrupt or when a hang is detected. To clear, read 0x4094, write it back with bit 0
cleared (read-modify-write, so the other fields are not disturbed) and do a posting read of it.

## 6. Access patterns

### 6.1 Forcewake

Most of the GT is power gated when idle. Before touching a register in a gated range, software requests the corresponding well and
waits for the acknowledge. Gen9 has three domains:

| Domain | Request register | Acknowledge register |
|---|---|---|
| Render | 0xA278 | 0x0D84 |
| GT (called "blitter" in older text) | 0xA188 | 0x130044 |
| Media | 0xA270 | 0x0D88 |

The request registers are masked registers shared between several requesters; the kernel driver uses bit 0, and bit 15 as a fallback
requester. Other bits belong to firmware and other agents and must not be touched.

To wake a domain:

1. Wait until bit 0 of the acknowledge register is clear (a previous release has completed), up to 50 ms.
2. Write `0x00010001` to the request register.
3. Wait until bit 0 of the acknowledge register is set, up to 50 ms.
4. If step 1 or step 3 times out, use the fallback for that wait (clear or set) up to 10 times, pass number p starting at 1: wait for
   acknowledge bit 15 clear; write `0x80008000` to the request register; wait 10 * p microseconds; wait up to 50 ms for acknowledge bit
   15 set; check whether bit 0 has reached the wanted state; write `0x80000000` (release the fallback bit). Stop as soon as bit 0 is
   in the wanted state.

To release: write `0x00010000`. No wait is required, but the next wake must do step 1. Keep a reference count per domain and delay
the release by about a millisecond, so that bursts of register access do not toggle the well.

At driver start and after resume, clear stale requests by writing `0xFFFF0000` to each of the three request registers.

Which domain a register needs, by offset (inclusive ranges; "none" means always accessible):

| Range | Domain | Range | Domain |
|---|---|---|---|
| 0x0000 - 0x0AFF | GT | 0x9800 - 0xAFFF | GT |
| 0x0B00 - 0x1FFF | none | 0xB000 - 0xB47F | Render |
| 0x2000 - 0x26FF | Render | 0xB480 - 0xCFFF | GT |
| 0x2700 - 0x2FFF | GT | 0xD000 - 0xD7FF | Media |
| 0x3000 - 0x3FFF | Render | 0xD800 - 0xDFFF | GT |
| 0x4000 - 0x51FF | GT | 0xE000 - 0xE8FF | Render |
| 0x5200 - 0x7FFF | Render | 0xE900 - 0x11FFF | GT |
| 0x8000 - 0x812F | GT | 0x12000 - 0x13FFF | Media |
| 0x8130 - 0x813F | Media | 0x14000 - 0x19FFF | GT |
| 0x8140 - 0x815F | Render | 0x1A000 - 0x1E9FF | Media |
| 0x8160 - 0x82FF | GT | 0x1EA00 - 0x243FF | GT |
| 0x8300 - 0x84FF | Render | 0x24400 - 0x247FF | Render |
| 0x8500 - 0x87FF | GT | 0x24800 - 0x2FFFF | GT |
| 0x8800 - 0x89FF | Media | 0x30000 - 0x3FFFF | Media |
| 0x8A00 - 0x8BFF | GT | 0x40000 and above | none (display, PCU) |
| 0x8C00 - 0x8CFF | Render | | |
| 0x8D00 - 0x93FF | GT | | |
| 0x9400 - 0x97FF | Render and Media | | |

So RCS registers need Render, VCS0/VCS1/VECS registers need Media, BCS registers need GT.

Shadowed registers may be **written** without forcewake (the hardware latches the write and applies it on wake): the ring tail of
each engine (0x2030, 0x12030, 0x1A030, 0x22030; note that VCS1's 0x1C030 is not in the list) and 0xA008 to 0xA00C (the frequency
request). Reads of them still need the domain.

The forcewake request and acknowledge registers themselves, and everything from 0x40000 up, never need forcewake.
More background: [MemoryAndSubmission.md](MemoryAndSubmission.md) and its companion `MemoryAndSubmission.Forcewake.md`.

### 6.2 Read-modify-write and posting

Non-masked registers that carry workaround bits must be read, modified and written back under forcewake. After a write that must
take effect before a following delay or dependent write, read the register back ("posting read"). Workaround bits should be verified
by reading them back after programming and again after every reset; a bit that does not stick usually means the wrong forcewake
domain or a register that is context saved and was overwritten by a context restore.

### 6.3 Steered (replicated) registers

Registers in the slice and subslice logic exist once per slice or subslice. The reference treats these Gen8/Gen9 offset ranges as
steered: 0x5500 - 0x55FF, 0x7000 - 0x7FFF, 0x9400 - 0x97FF, 0xB000 - 0xB3FF and 0xE000 - 0xE7FF (this covers the sampler, row and
half-slice chicken registers, the L3 registers and INSTDONE of the sampler and row units). A write goes to all copies. A read
returns the copy selected by `MCR_SELECTOR` (0xFDC): bits 27:26 slice, bits 25:24 subslice. If the selected instance is powered
down or fused off the read returns zero. Therefore, once at start (it is part of the GT workaround list, section 16.1), program the
selector to the first enabled slice and its first enabled subslice, and leave it there; to read a particular instance (hang
diagnosis), change the selector under a lock, read, and restore it.

### 6.4 Pcode mailbox

Requests to the power control unit go through three registers: mailbox 0x138124 (bit 31 = busy/run, bits 7:0 = command, bits 15:8
= parameter 1 and bits 23:16 = parameter 2 where a command has them), DATA0 0x138128, DATA1 0x13812C.

1. If bit 31 of the mailbox is set, another request is in flight: fail or retry later.
2. Write DATA0 with the request data, DATA1 with 0 (or the second data word).
3. Write the mailbox with `0x80000000 | command`.
4. Poll until bit 31 clears. A read-type request is polled for up to 500 microseconds busy-waiting and then up to 20 ms sleeping;
   a write-type request for 250 microseconds and then a caller-chosen timeout (0 to 20 ms).
5. For a read, DATA0 (and DATA1) hold the reply. Bits 7:0 of the mailbox hold the status: 0 success, 1 illegal command, 2 timeout,
   3 illegal data, 0x10 value out of range for the frequency table command.

Commands used by the GT part on Gen9:

| Command | Direction | Meaning |
|---|---|---|
| 0x08 | write | Ring/IA frequency table entry (big core): DATA0 = ring frequency << 16, IA frequency << 8, GPU frequency (section 15.3) |
| 0x1A | read | Big core: bits 15:8 of the reply are the efficient ("RPe") frequency in 50 MHz units |

Display-related commands (CDCLK, DBuf, memory bandwidth) are in the display document.

### 6.5 Ordering rules

- Do not write engine registers of an engine whose power well is in RC6 without forcewake; the write is lost.
- Program workarounds and MOCS tables after every GT reset and resume, before submitting the first context.
- Context-saved registers (the masked render registers, L3CNTLREG, the whitelisted registers) are programmed from a batch, not by
  MMIO: MMIO writes change only the values of whatever context is currently loaded.
- GGTT entry writes are 64-bit. On big core, after a batch of entry writes, write 1 to GFX_FLSH_CNTL (0x101008); this also drains
  the write-combining buffer the entries were written through. On LP the entries are mapped uncached and the reference writes no
  flush after updating them. When GuC submission is used, additionally write 1 to GEN8_GTCR (0x4274) bit 0 to invalidate the GuC's TLB.
  On Broxton with VT-d active, the reference serialises GGTT updates (it stops all other CPUs while writing) and finishes with a
  posting read of 0x101008. See section 9.1.

## 7. Initialization

### 7.1 Cold start, in order

1. **Sanitize.** Clear forcewake requests (section 6.1). Take all three domains for the rest of this sequence.
2. **Reset the GT** if its state is unknown (section 15.6, full reset). The display is not affected by a GT reset on Gen9.
3. **Topology and clocks.** Read the fuses (section 3.2) and the timestamp clock (section 15.5).
4. **GGTT.** Size it from configuration word 0x50 (section 4). Decide which entries firmware still uses (the firmware framebuffer)
   and keep them; point all others at a scratch page. Reserve the top of the GGTT that the GuC cannot address if a GuC will be used
   (from 0xFEE00000 up, section 8). Invalidate as described in section 9.1 (write 0x101008 on big core).
5. **Private PAT** (section 9.3).
6. **Clock gating workarounds** (section 16.5).
7. **GT workarounds** (section 16.1), then per-engine workarounds and the whitelist (sections 16.3, 16.4).
8. **MOCS tables** for every engine and the L3 table (section 9.4).
9. **Per engine:** allocate a status page in the GGTT; then the start sequence of section 7.2.
10. **Golden context.** Build a context image for the render engine by running the golden batch once (section 7.4) and keep a copy
    of the resulting register and render state; every new context starts as a copy of it.
11. **Power management.** Enable RC6 (section 15.2) and RPS (section 15.3), program the ring frequency table on big core.
12. **Interrupts.** Unmask the engine interrupts wanted (section 14), enable the master.
13. Release forcewake.

### 7.2 Starting an engine in execlist mode

For each engine, with its forcewake domain held:

1. Write `0xFFFFFFFF` to HWSTAM (base + 0x98).
2. Write RING_MODE (base + 0x29C) = `0x80008000` (masked enable of the execlist bit). On Gen9 the other mode bits stay zero.
3. Write MI_MODE (base + 0x9C) = `0x01000000` (masked clear of STOP_RING).
4. Write HWS_PGA (base + 0x80) = GGTT address of the engine's status page; read it back.
5. Error reporting: write EMR = `0xFFFFFFFF`, EIR = `0xFFFFFFFF` (clear), check that ESR reads zero, then write EMR = `0xFFFFFFFE` so
   that only the instruction error (bit 0) is reported.
6. Reset the context status pointers: write CONTEXT_STATUS_PTR (base + 0x3A0) = `0xFFFF0000 | (5 << 8) | 5`, that is read and write
   pointer both at entry 5, so that the first event lands in entry 0. Set the software copy of the write pointer in the status page
   (dword 0x1F) to 5 as well.
7. Apply the engine's workaround list and whitelist (they are lost on engine reset).
8. The engine is now idle and accepts an ELSP write (section 10.2).

After an engine or GT reset repeat all of these steps; after a per-engine reset additionally fix up the context image of the guilty
context (section 15.6).

### 7.3 Context image

A logical ring context is a GGTT-mapped object: page 0 is the per-process status page, page 1 starts with the register state that
the hardware loads and saves, followed (render engine only) by the saved render state. Total size is 22 pages for the render engine
and 2 pages for the others (plus one guard page is advisable).

The register state page is a sequence of `MI_LOAD_REGISTER_IMM` commands, so each register occupies two dwords (offset, value).
Dword indexes into page 1 on Gen9 (offsets are relative to the engine base):

| Dword | Content |
|---|---|
| 0x00 | MI_NOOP |
| 0x01 | MI_LOAD_REGISTER_IMM, 14 registers, with the force-posted bit (bit 12) |
| 0x02 / 0x03 | CONTEXT_CONTROL (+0x244) / value |
| 0x04 / 0x05 | RING_HEAD (+0x34) |
| 0x06 / 0x07 | RING_TAIL (+0x30) |
| 0x08 / 0x09 | RING_START (+0x38) |
| 0x0A / 0x0B | RING_CTL (+0x3C) |
| 0x0C / 0x0D | BBADDR_UDW (+0x168) |
| 0x0E / 0x0F | BBADDR (+0x140) |
| 0x10 / 0x11 | BBSTATE (+0x110) |
| 0x12 / 0x13 | SBBADDR_UDW (+0x11C) |
| 0x14 / 0x15 | SBBADDR (+0x114) |
| 0x16 / 0x17 | SBBSTATE (+0x118) |
| 0x18 / 0x19 | BB_PER_CTX_PTR (+0x1C0) |
| 0x1A / 0x1B | INDIRECT_CTX (+0x1C4) |
| 0x1C / 0x1D | INDIRECT_CTX_OFFSET (+0x1C8) |
| 0x1E - 0x20 | MI_NOOP padding |
| 0x21 | MI_LOAD_REGISTER_IMM, 9 registers, force-posted |
| 0x22 / 0x23 | CTX_TIMESTAMP (+0x3A8) |
| 0x24 / 0x25 | PDP3 high (+0x28C) |
| 0x26 / 0x27 | PDP3 low (+0x288) |
| 0x28 / 0x29, 0x2A / 0x2B | PDP2 high (+0x284), low (+0x280) |
| 0x2C / 0x2D, 0x2E / 0x2F | PDP1 high (+0x27C), low (+0x278) |
| 0x30 / 0x31, 0x32 / 0x33 | PDP0 high (+0x274), low (+0x270) |
| 0x34 - 0x40 | padding |
| 0x41 | MI_LOAD_REGISTER_IMM, 1 register |
| 0x42 / 0x43 | Render engine: R_PWR_CLK_STATE (+0xC8). Other engines: register +0x200 |
| 0x44 - 0x50 | padding |
| 0x51 | MI_LOAD_REGISTER_IMM, 44 registers, force-posted |
| 0x52 / 0x53 | EXCC (+0x28) |
| 0x54 / 0x55 | MI_MODE (+0x9C) |
| 0x56 / 0x57 | INSTPM (+0xC0) |
| 0x58 - 0x63 | +0x178, +0x17C, TIMESTAMP (+0x358), +0x170, +0x150, +0x154 |
| 0x64 / 0x65 | BB_OFFSET (+0x158) |
| 0x66 / 0x67 | MI_PREDICATE_RESULT_1 (+0x41C) |
| 0x68 - 0xA7 | CS_GPR 0..15, low then high dword each (+0x600 ...) |
| 0xA8 / 0xA9 | IPEHR (+0x68) |
| 0xAA | MI_BATCH_BUFFER_END (only meaningful in a freshly built image) |

Initial values of a new context (everything else zero, or copied from the golden image):

| Slot | Value |
|---|---|
| CONTEXT_CONTROL | Masked: set bit 3 (inhibit synchronous context switch), clear bits 2 (save inhibit) and 1 (resource streamer). Bit 0 (restore inhibit) is set only for a context that has no valid saved state yet, so the first load does not restore garbage: `0x000F0008` normally, `0x000F0009` for the very first run without a golden image |
| RING_HEAD, RING_TAIL | 0 (or the current positions) |
| RING_START | GGTT address of the ring |
| RING_CTL | `(ring_size - 4096) | 1` |
| BBSTATE | 0 (bit 5 is set by the hardware while a PPGTT batch runs) |
| INDIRECT_CTX, INDIRECT_CTX_OFFSET | Render engine: section 10.4. Others: 0 |
| PDP0..3 | 4-level PPGTT: PDP0 = physical address of the PML4 page, others 0. 3-level (32-bit) PPGTT: the four page-directory addresses |
| R_PWR_CLK_STATE | Section 15.4 |
| MI_MODE | `0x01000000` (masked clear of STOP_RING), so a context saved while the ring was stopped restarts |
| CTX_TIMESTAMP | 0 |

The per-process status page (page 0) is addressed by `MI_STORE_DWORD_INDEX` and `PIPE_CONTROL` store-data-index from inside the
context; the kernel driver uses dword 0x34 (byte 0xD0) of it as scratch for workaround writes.
The full shared description is in [MemoryAndSubmission.md](MemoryAndSubmission.md) and `MemoryAndSubmission.ContextLayout.md`.

### 7.4 Golden render state

The hardware does not define the initial content of the 3D state. A context whose state was never programmed and that is restored
later can hang the render engine. Before a render context is used for the first time, a "null" batch that emits every piece of
non-pipelined 3D state once with harmless values must run in it (or the saved image of a context that ran it is copied). The batch
has 886 dwords of commands followed by indirect state; in order it contains:

1. `PIPE_CONTROL` flushing everything, `PIPELINE_SELECT` to 3D (`0x69040300`: mask bits 9:8 set, selection 0).
2. `3DSTATE_WM`, `3DSTATE_PS` (no kernel), `3DSTATE_SF`, `3DSTATE_SBE`, `3DSTATE_SBE_SWIZ`, `3DSTATE_VS`, `3DSTATE_HS`, `3DSTATE_GS`,
   `3DSTATE_STREAMOUT`, `3DSTATE_DS`, `3DSTATE_CLIP`, `3DSTATE_RASTER`, `3DSTATE_TE`, `3DSTATE_VF`, `3DSTATE_WM_HZ_OP`, all disabled.
3. `3DSTATE_URB_VS` with dword 1 = `0x08010040` (starting address 4, entry size field 1, 64 entries) and `3DSTATE_URB_HS/DS/GS`
   with dword 1 = `0x1E000000` (starting address 15, no entries).
4. `3DSTATE_BINDING_TABLE_POOL_ALLOC`, `3DSTATE_GATHER_POOL_ALLOC`, `3DSTATE_DX9_CONSTANT_BUFFER_POOL_ALLOC` (all disabled),
   `3DSTATE_PUSH_CONSTANT_ALLOC_VS/HS/DS/GS/PS` with size 0, `3DSTATE_CONSTANT_VS/HS/DS/GS/PS` with no buffers.
5. `3DSTATE_VF_INSTANCING`, `3DSTATE_VF_SGVS`, `3DSTATE_VF_TOPOLOGY` (triangle list), `3DSTATE_SO_DECL_LIST` with empty declarations,
   four `3DSTATE_SO_BUFFER` (one per buffer index).
6. `STATE_BASE_ADDRESS` with every base 0 and modify-enable set, sizes one page, the general, surface, dynamic and instruction bases
   relocated to the batch itself; `STATE_SIP`.
7. `3DSTATE_DRAWING_RECTANGLE`, `3DSTATE_DEPTH_BUFFER` (null), `3DSTATE_CHROMA_KEY` for each of the table indexes 0 to 3,
   `3DSTATE_LINE_STIPPLE`, `3DSTATE_AA_LINE_PARAMETERS`, `3DSTATE_STENCIL_BUFFER`,
   `3DSTATE_HIER_DEPTH_BUFFER`, `3DSTATE_CLEAR_PARAMS`, `3DSTATE_MONOFILTER_SIZE`, `3DSTATE_MULTISAMPLE`,
   `3DSTATE_POLY_STIPPLE_OFFSET`, `3DSTATE_POLY_STIPPLE_PATTERN`, `3DSTATE_SAMPLER_PALETTE_LOAD0` and `LOAD1`, `3DSTATE_INDEX_BUFFER`.
8. `3DSTATE_VERTEX_BUFFERS` with all 33 buffer slots (each null, with the address-modify bit set), `3DSTATE_VERTEX_ELEMENTS` with 34
   elements, `3DSTATE_VF_COMPONENT_PACKING`, `3DSTATE_VF_STATISTICS`.
9. State pointers: `3DSTATE_CC_STATE_POINTERS`, `3DSTATE_BLEND_STATE_POINTERS`, `3DSTATE_PS_EXTRA`, `3DSTATE_PS_BLEND`, the five
   `3DSTATE_SAMPLER_STATE_POINTERS_xS`, `3DSTATE_SCISSOR_STATE_POINTERS`, `3DSTATE_VIEWPORT_STATE_POINTERS_CC` and `_SF_CLIP`, the
   five `3DSTATE_BINDING_TABLE_POINTERS_xS`, pointing at zeroed state after the commands (the CC viewport holds depth range 0..1).
10. One `3DPRIMITIVE` (triangle list, 1 vertex, 1 instance) so that the state is latched, then `MI_BATCH_BUFFER_END`.

When the pooled EU feature is present (section 3.2) the pool is configured by a second, small batch placed in the same buffer
after the first one's `MI_BATCH_BUFFER_END`. Pad to a 64-byte boundary with `MI_NOOP`, then write the 6-dword `MEDIA_POOL_STATE`
command and an `MI_BATCH_BUFFER_END`:

- `0x70050004` (command type 3, subtype 2, sub-opcode 5, length field 4);
- `0x80000000` (pool enable);
- `0x00777000` (the pool configuration);
- 0, 0, 0.

The reference always writes `0x00777000`, the value for the full 3x6 configuration. When a subslice is fused off, the hardware drops
to a smaller pool by itself. The reference's notes give these effective values: `0x00777000` (9+9 EUs) with subslice 0 off,
`0x00770000` (6+6) with subslice 1 off, and `0x00007000` (9+3) with subslice 2 off. The meaning of the individual fields is not given
(unverified). The second batch is started with its own `MI_BATCH_BUFFER_START` right after the first, and its length is rounded up
to 8 bytes.

The exact values are not important as long as every command above is present with legal content; a driver can equally build the
state with its normal state emission code. Source: Linux `gt/gen9_renderstate.c` (a table of dwords) and `gt/intel_renderstate.c`.

### 7.5 Suspend, resume, reset recovery

- **Suspend.** Wait for the engines to idle, disable RC6 and RPS interrupts, mask and synchronize the interrupt, release forcewake.
  Context images in memory stay valid.
- **Resume.** Everything from step 1 of section 7.1 except allocating and the golden batch; pinned context images are reused but the
  ring registers of each engine must be reprogrammed by loading a context (the kernel context first).
- **After a GT reset.** Reapply steps 5 to 9 and 11 to 12 of section 7.1. GGTT contents survive a GT reset; MOCS tables, PAT,
  workaround registers, engine mode registers and RC6/RPS programming do not.

## 8. Firmware

No firmware is needed for 3D, compute or basic video on Gen9 with execlist submission, which is the default configuration (the
reference kernel driver does not enable the GuC on any platform before Gen12 unless asked to).

| Blob | File (under `i915/`) | Purpose |
|---|---|---|
| GuC | `skl_guc_70.1.1.bin`, `bxt_guc_70.1.1.bin`, `kbl_guc_70.1.1.bin`, `glk_guc_70.1.1.bin`; Coffee Lake uses the `kbl` file; Comet Lake uses `cml_guc_70.1.1.bin` from revision 5 on and the `kbl` file below | Scheduling microcontroller; on Gen9 only needed to authenticate the HuC |
| HuC | `skl_huc_2.0.0.bin`, `bxt_huc_2.0.0.bin`, `kbl_huc_4.0.0.bin`, `glk_huc_4.0.0.bin`; Coffee Lake uses the `kbl` file; Comet Lake `cml_huc_4.0.0.bin` from revision 5 on, else `kbl` | HEVC/VP9 bitstream helper for the video engine |
| DMC | `skl_dmc_ver1_27.bin`, `bxt_dmc_ver1_07.bin`, `kbl_dmc_ver1_04.bin`, `glk_dmc_ver1_04.bin` (Coffee/Comet Lake use the `kbl` file) | Display state save/restore for DC5/DC6; see [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md). Maximum payload 0x3000 bytes (0x4000 on Gemini Lake) |

File format, the upload by DMA through the GGTT, RSA key registers, status polling and the host-to-GuC protocol are described in
[GuCHuC.md](GuCHuC.md). Gen9 specifics:

- The WOPCM (the write-once protected region the firmware runs from) is 1 MiB. The GuC region inside it must leave at least 16 KiB
  plus the HuC image size below its base; the GuC needs its own size plus 16 KiB reserved plus 8 KiB stack. On LP parts the top
  24 KiB of the WOPCM are reserved for the RC6 context. Gen9 additionally requires that the GuC region is larger than its base offset
  plus 16 KiB + 128 KiB by at least 4 bytes, and that the HuC image fits in the GuC region size minus 16 KiB.
- Before the upload: write the shim control register with the cache and clock-gating enables (including "disable SRAM init to
  zeroes" and "MIA caching", which only exist before Gen12.5); enable the doorbell in the PM configuration register (a different
  register on LP than on big core); set bit 4 of MISCCPCTL (0x9424, DOP clock gating for GuC clocks); write `0x1FF` to the
  GuC ARAT C6 disable register (about 5 microseconds, in 10 ns units, before the GT may enter RC6).
- The upload may fail spuriously on Gen9: try up to 3 times, resetting the GuC between attempts.

Gen9 register values for the steps above:

| Register | Offset | Value on Gen9 |
|---|---|---|
| GUC_SHIM_CONTROL | 0xC064 | `0x8607`: bit 0 disable SRAM init to zeroes, bit 1 read cache logic, bit 2 MIA caching, bit 9 read cache for SRAM data, bit 10 read cache for WOPCM data, bit 15 MIA clock gating |
| GT_PM_CONFIG | 0x13816C on big core, 0x138140 on LP | set bit 0 (doorbell enable) |
| MISCCPCTL | 0x9424 | set bit 4 |
| GUC_ARAT_C6DIS | 0xA178 | `0x1FF` |
| GUC_WOPCM_SIZE | 0xC050 | GuC region size (bits 31:12) with bit 0 (locked) set; write once and read back to verify |
| DMA_GUC_WOPCM_OFFSET | 0xC340 | GuC region base (bits 31:14) with bit 0 (valid) set, plus bit 1 when the GuC is to load the HuC; write once and read back to verify |

WOPCM partitioning as the reference computes it (sizes in bytes, WOPCM = 1 MiB, context reserve = 24 KiB on LP and 0 on big core):

1. If both registers are already locked (size bit 0 and offset bit 0 set, for example after a warm reboot), use the values they hold;
   they cannot be changed until the next cold reset.
2. Otherwise base = the HuC image size + 16 KiB, rounded up to a multiple of 16 KiB, and limited to (WOPCM - context reserve).
3. Size = WOPCM - context reserve - base, rounded down to a multiple of 4 KiB.
4. Check the layout (the constraints in the list above). A failed check means the GuC cannot be used with these firmware sizes.
5. A base or size of zero means partitioning failed.

The GuC cannot use GGTT addresses at or above `0xFEE00000` (GUC_GGTT_TOP). The reference also places nothing that the GuC
addresses below the GuC region size computed in step 3 (its GGTT pin bias).
- The GGTT ranges a GuC cannot use (below the WOPCM size and at the top of the 4 GiB space) are given in the shared document.

Register offsets for the GuC block are in [GuCHuC.md](GuCHuC.md) and are the same on Gen9.

## 9. Memory management

The shared mechanisms (object lifetime, eviction, relocation versus soft pinning, the aliasing of the 48-bit canonical address form)
are in [MemoryAndSubmission.md](MemoryAndSubmission.md). Gen9 uses the Gen8 page-table formats unchanged.

### 9.1 Global GTT

- One level: an array of 64-bit entries in the upper half of BAR0, entry n maps GGTT address n * 4096. The size comes from the
  configuration word at 0x50 (section 4): 8 MiB of entries map the maximum of 4 GiB.
- Entry format: bits 38:12 physical (or IOMMU) page address, bit 0 present. There are no cache-control bits in a Gen8+ GGTT entry;
  the display engine and the command streamers read through it with fixed attributes.
- The first part of the GGTT (the size of BAR2) is also visible to the CPU through the aperture.
- How the CPU writes entries differs between the two families:
  - Big core: the reference maps the entry array write-combined, writes the entries with 64-bit stores, and then writes 1
    (`GFX_FLSH_CNTL_EN`, bit 0) to `GFX_FLSH_CNTL` (0x101008). Being an uncached MMIO write, it also drains the write-combining
    buffer before the hardware invalidates its TLBs.
  - LP (Broxton, Gemini Lake): writes wider than 64 bits to the entry range are dropped, and a write-combining flush produces 64-byte
    bursts. So the reference maps the array uncached and writes each entry with a single 64-bit store. It writes no `GFX_FLSH_CNTL`
    after updating entries.
  - With GuC submission, the invalidation additionally writes 1 to `GEN8_GTCR` (0x4274) bit 0.
  - Broxton with VT-d active: the reference serialises entry updates against CPU access through the aperture by stopping all other
    CPUs while it writes. It ends each update with a posting read of 0x101008.
- CPU writes through the aperture are coherent on big core. On LP they are not. There, after writing through the aperture, the
  reference issues a write barrier and then a posting read of an MMIO register (the render ring tail, 0x2030). It does this before
  any following write to the device (such as a GGTT entry update) or a CPU read of the same memory.
- What must live in the GGTT: ring buffers, context images, engine status pages, the indirect-context batch page, scanout buffers,
  firmware images during upload, and anything addressed by commands with the "use global GTT" bit.

### 9.2 Per-process GTT

Four levels with 9 bits each, 4 KiB pages, 48-bit addresses: PML4 (bits 47:39), PDP (38:30), PD (29:21), PT (20:12). Each table is
one page of 512 64-bit entries. The context image holds the PML4 address in the PDP0 slot. A 32-bit address space with only the
three lower levels and four PDP registers exists as well (addressing mode 1 in the context descriptor) but nothing requires it; with
it, a change of a page-directory pointer must be pushed to a running context by an `MI_LOAD_REGISTER_IMM` of the eight PDP registers
at the start of the next request.

| Entry | Bits |
|---|---|
| All levels | bit 0 present, bit 1 writable, bits 38:12 address of the next level or of the page |
| PTE cache selection | bit 3 (PWT), bit 4 (PCD), bit 7 (PAT) form a 3-bit index into the private PAT: index = PAT * 4 + PCD * 2 + PWT |
| PD entry mapping 2 MiB | bit 7 set; address aligned to 2 MiB. The reference does not enable 2 MiB pages on Gen9 (its default page sizes there are 4 KiB and 64 KiB), so their use on Gen9 is (unverified) |
| PD entry with 64 KiB hint | bit 11 set on an entry that points to a page table: the hardware then reads only every 16th PTE of that table (indexes 0, 16, 32, ...), each mapping 64 KiB aligned to 64 KiB. The whole 2 MiB range of that table must then be mapped with 64 KiB pages; point the unused 15 of every 16 entries at the scratch page |

1 GiB pages at the PDP level exist in the format (bit 7) but are not used by the reference. Unused entries at every level point to a
scratch table or scratch page of the next level, never left non-present, so that a stray access by the hardware reads harmless data
instead of faulting. Read-only pages (bit 1 clear) are honoured by Gen9 for PPGTT mappings.

The reference never sets the "force PD restore" descriptor bit (section 10.1) on Gen9: with 4-level tables the hardware rereads
the tables through the PML4 pointer in the context image. Removing mappings that a running context may have cached requires a TLB
invalidation (the invalidating `PIPE_CONTROL` or `MI_FLUSH_DW` at the start of each request, section 10.5).

### 9.3 Private PAT

The PAT at 0x40E0 (low) and 0x40E4 (high) has eight one-byte entries: bits 1:0 cache type (0 uncached, 1 write-combining, 2
write-through, 3 write-back), bits 3:2 target (0 eLLC only/override, 1 LLC, 2 LLC and eLLC), bits 5:4 age for the LRU.

| Index | Byte | Meaning | Used by |
|---|---|---|---|
| 0 | 0x07 | WB, LLC | page directories and tables (their entries carry no cache bits) |
| 1 | 0x09 | WC, LLC+eLLC | unused |
| 2 | 0x03 | WB, eLLC override | "write-through/display" objects (PTE with PCD only) |
| 3 | 0x00 | uncached | uncached objects, scanout (PTE with PWT and PCD) |
| 4 | 0x0B | WB, LLC+eLLC, age 0 | default for all cached objects (PTE with PAT only) |
| 5, 6, 7 | 0x1B, 0x2B, 0x3B | WB, LLC+eLLC, age 1, 2, 3 | unused |

So on big core write `0x00030907` to 0x40E0 and `0x3B2B1B0B` to 0x40E4 at every start and after every reset.

LP parts (Broxton, Gemini Lake) have no LLC and use the Cherry View form of the table instead: only bit 6 (snoop CPU caches) has a
meaning, and the other bits are ignored. The reference sets the snoop bit in entries 0, 4, 5, 6 and 7 and leaves entries 1, 2 and 3
zero, so write `0x00000040` to 0x40E0 and `0x40404040` to 0x40E4. Entry 0 must snoop because accesses through the GGTT always use
entry 0, and the engine status pages depend on it. The hardware never snoops CPU accesses through the aperture, page-table walks
or some other special cycles, whatever the PAT says.

### 9.4 MOCS

Every buffer address in a command carries a 7-bit "memory object control state" field. Bit 0 is reserved (encryption on later
generations); bits 6:1 are an index into two tables with 64 entries each: a per-engine control table that selects the LLC/eLLC
behaviour, and a table for the L3 cache. The tables are plain registers that software must fill after every reset, for every engine:

- Control table: entry i at 0xC800 + 4i (RCS), 0xC900 + 4i (VCS0), 0xCA00 + 4i (VCS1), 0xCB00 + 4i (VECS), 0xCC00 + 4i (BCS).
- L3 table: 32 registers at 0xB020 + 4j, each holding two 16-bit entries: entry 2j in bits 15:0, entry 2j + 1 in bits 31:16.

Control entry fields: bits 1:0 cacheability (0 use the page-table setting, 1 uncached, 2 write-through, 3 write-back); bits 3:2
target cache (0 from page table, 1 LLC, 2 LLC and eLLC, 3 alternative); bits 5:4 LRU management (age; 3 = normal); bit 6 "age only
on miss"; bit 7 reduced-size cache; bits 10:8 skip caching control; bits 13:11 page faulting mode; bit 14 snoop control; bits 16:15
class of service; bits 18:17 self snoop. L3 entry fields: bit 0 ESC; bits 3:1 skip caching control; bits 5:4 cacheability (0 direct,
1 uncached, 3 write-back).

| Index | Meaning | Control value, big core | Control value, LP | L3 value |
|---|---|---|---|---|
| 0 | uncached | `0x00000009` (uncached, LLC+eLLC) | same | `0x0010` (uncached) |
| 1 | follow the page table | `0x00000030` (LRU 3) | same | `0x0030` (write-back) |
| 2 | cached | `0x0000003B` (WB, LLC+eLLC, LRU 3) | `0x00000039` (uncached in LLC terms, LRU 3; there is no LLC) | `0x0030` |
| 3 to 62 | undefined by the reference | copy of entry 1 | copy of entry 1 | copy of entry 1 |
| 63 | (big core) reserved for hardware use | `0x00000037` (WB, LLC only, LRU 3) | copy of entry 1 | `0x0010` (big core), `0x0030` (LP) |

User-mode drivers therefore put one of three values in MOCS fields: `0x00` (index 0) for uncached, `0x02` (index 1) for buffers
shared with the display or other processes ("external", attributes from the page table), `0x04` (index 2) for everything else.
A MOCS field of a surface state must not be left zero for normal textures and render targets, or every access bypasses the caches.

Both tables are global registers, not part of any context image: program every engine's control table and (once) the L3 table by
MMIO, under forcewake, at start and after every reset. The reference programs the L3 table together with the render engine.

### 9.5 Caching and coherency rules

- Big core: CPU and GPU share the LLC. Memory that the GPU wrote through a cached mapping needs no clflush before the CPU reads it.
  Scanout buffers must be uncached (PAT index 3 or 2) because the display engine does not snoop the LLC.
- LP: no LLC. Pages written by the CPU must be flushed from the CPU cache (clflush) before the GPU reads them, and CPU reads of GPU
  output must not rely on cached copies, unless the object is mapped write-combined. The "snoop" object mode (CPU cache snooped by
  the GPU) is available as an alternative for objects that are mostly CPU-accessed.
- A 64-byte granularity applies to the vertex-fetch cache: see section 11.6.

### 9.6 Address space layout used by the reference user-mode driver

Not a hardware requirement, but the hardware constraints behind it are: surface state and binding tables must lie within 4 GiB of
Surface State Base Address, dynamic and instruction state within 4 GiB of their bases, and with the "constant buffer address offset
disable" bit clear, push constant buffer 0 is relative to Dynamic State Base Address.

| Zone | Start | Size | Content |
|---|---|---|---|
| Shader | 0 | 4 GiB (first page unused) | shader kernels; Instruction Base Address = 0 |
| Binder and scratch | 4 GiB | 1 GiB (8 MiB of it scratch surfaces) | binding tables |
| Surface | 4 GiB + 1 GiB | rest of the 4 GiB window | surface states; Surface State Base Address = 4 GiB |
| Dynamic | 8 GiB | 4 GiB | sampler, blend, viewport state, border colours (a 1 MiB pool at the zone start); Dynamic State Base Address = 8 GiB |
| Other | 12 GiB | up to the 48-bit limit less one page | everything else, addressed absolutely |

## 10. Command submission

Shared material (ring buffer management, request lifetime, scheduling policy, the uAPI) is in
[MemoryAndSubmission.md](MemoryAndSubmission.md). This section gives the Gen9 register-level protocol in full.

### 10.1 Context descriptor

A context is submitted as a 64-bit descriptor:

| Bits | Field |
|---|---|
| 0 | valid |
| 1 | force page-directory restore |
| 2 | force restore |
| 4:3 | addressing mode: 1 = 32-bit legacy PPGTT, 3 = 48-bit legacy PPGTT (0 and 2 are the "advanced" modes, unused) |
| 5 | (Gen8 only: L3/LLC coherency; leave 0 on Gen9) |
| 8 | privileged access (must be set, it allows the context to use GGTT addresses in privileged commands) |
| 31:12 | GGTT address of the context image (page 0, the per-process status page) |
| 52:32 | software context ID, 21 bits, reported back in the status buffer; must be unique among the two submitted contexts |
| 54:53 | must be zero |
| 63:55 | group ID, 9 bits, unused (0) |

A normal 48-bit context therefore has low dword `(image_ggtt_address) | 0x119`.

### 10.2 Submitting

The execlist submit port takes two contexts ("elements"); the hardware runs element 0, then element 1, then becomes idle. Software
must not write the port again until the hardware has reported that it switched away from or completed the previous list, except to
preempt (below).

1. Make sure both context images are pinned in the GGTT and their RING_TAIL slots (register-state dword 0x07) hold the new tails,
   RING_HEAD (dword 0x05) the position to resume from, RING_START and RING_CTL the ring. Tails must be qword aligned.
2. With the engine's forcewake held (or relying on the shadowed write, which ELSP is not: hold forcewake), write four dwords to
   ELSP (base + 0x230) in this order: element 1 high, element 1 low, element 0 high, element 0 low. An empty element 1 is written
   as two zero dwords. The write of the last dword triggers the load.
3. The hardware loads element 0 (restoring its state unless restore inhibit is set), and executes from RING_HEAD to RING_TAIL.

Rules:

- The same context must not be in both elements. Submitting the context that is currently running again with a larger tail is a
  "lite restore": the hardware only samples the new tail and continues, without a save and restore.
- Two different contexts with the same context ID in one submission confuse the status reporting; IDs are assigned by software.
- Gen9 has no separate submit-queue/control register pair (that arrives with Gen11): the four ELSP writes are the only protocol.

### 10.3 Status events

Every context switch event appends an entry to the six-entry circular context status buffer and raises the context-switch interrupt
(bit 8 of the engine's interrupt group). The hardware advances its write pointer; software keeps a read pointer.

1. Read the write pointer: from the status page dword 0x1F (bits 2:0), or from CONTEXT_STATUS_PTR bits 2:0.
2. For each entry after the read pointer up to and including the write pointer (modulo 6): read the two dwords of the entry from
   the status page (dwords 0x10 + 2n and 0x11 + 2n) or from CONTEXT_STATUS_BUF n. The low dword has the event bits, the high dword
   the context ID the event refers to.
3. Write the new read pointer back: CONTEXT_STATUS_PTR = `0x07000000 | (read << 8)` (mask for bits 10:8 only), or the full-mask
   form of section 7.2. The reference only does this lazily when resetting.

Event bits in the low dword:

| Bit | Event |
|---|---|
| 0 | idle to active: the engine was idle and has started element 0 |
| 1 | preempted: the running list was replaced by a new ELSP write |
| 2 | element switch: element 0 finished, element 1 started |
| 3 | active to idle: the list is finished, the engine is idle |
| 4 | context complete: the context reached its tail and was saved |
| 15 | lite restore: together with bit 1, the new list continued the same context |

Interpretation on Gen9: an entry with bit 0 or bit 1 set means "the pending submission is now the active one" (promotion). Any other
entry means the context at the head of the active list has finished; advance the active list by one. When the active list becomes
empty and nothing is pending the engine is idle. After a promotion, verify that the running context's RING_TAIL has been reached
before treating a later completion as covering requests that were added by lite restore.

Because the status page copy is written before the interrupt is raised, read the write pointer after acknowledging the interrupt and
loop until no new entries are found.

### 10.4 Indirect context batch (render engine)

Gen9 requires a small batch that the hardware executes in the middle of every render context restore. It lives in one GGTT page
shared by all contexts. Each render context points at it:

- INDIRECT_CTX slot (register-state dword 0x1B) = `ggtt_address | size_in_cachelines` (size in units of 64 bytes, in bits 5:0).
- INDIRECT_CTX_OFFSET slot (dword 0x1D) = `0x26 << 6`.
- BB_PER_CTX_PTR slot (dword 0x19) = 0 (no per-context batch on Gen9).

Content, in order (no `MI_BATCH_BUFFER_END`; pad with `MI_NOOP` to a multiple of 16 dwords):

1. `MI_ARB_ON_OFF` with arbitration disabled (`0x04000000`).
2. Flush the coherent L3 lines: `MI_STORE_REGISTER_MEM` (GGTT) of L3SQCREG4 (0xB118) to a scratch dword; `MI_LOAD_REGISTER_IMM`
   L3SQCREG4 = `0x40400000 | (1 << 21)`; a `PIPE_CONTROL` with CS stall and DC flush; `MI_LOAD_REGISTER_MEM` (GGTT) to restore
   L3SQCREG4 from the scratch dword.
3. Clear the L3 "invalid on flush" state: `PIPE_CONTROL` with flush L3 (bit 27), store data index (bit 21), CS stall (bit 20) and
   qword write (bit 14), addressed to the scratch offset in the per-process status page (byte 0xD0), with the address marked as a
   global GTT/index address.
4. `MI_LOAD_REGISTER_IMM` for 3 registers: COMMON_SLICE_CHICKEN2 (0x7014) = `0x10000000` (masked clear of bit 12, "disable gather
   at set shader"); FF_SLICE_CHICKEN (0x2088) = `0x00020002` (masked set of bit 1, clipper provoking-vertex fix); _3D_CHICKEN3
   (0x2090) = `0x10001000` (masked set of bit 12, setup provoking-vertex fix). Then one `MI_NOOP`.
5. If the device has pooled EUs: the 6-dword `MEDIA_POOL_STATE` sequence of section 7.4.
6. `MI_ARB_ON_OFF` with arbitration enabled (`0x04000001`).
7. `MI_NOOP` up to the next 64-byte boundary.

### 10.5 What surrounds a user batch in the ring

For each request the kernel driver writes into the context's ring:

1. Optional initial marker (6 dwords): a 4-dword `MI_STORE_DWORD_IMM` with the GGTT bit storing (sequence number - 1) to the
   timeline's status slot, then `MI_NOOP`, then `MI_ARB_CHECK` (a preemption point before the payload starts).
2. On the first request of a new render context only: the context workaround list as one `MI_LOAD_REGISTER_IMM` (section 16.2)
   bracketed by flushes, and the golden state if the image was not copied.
3. A cache invalidation. Render engine: on Gen9 first a `PIPE_CONTROL` with no flags (required before one that invalidates the VF
   cache), then a 6-dword `PIPE_CONTROL` with CS stall, TLB invalidate, instruction, texture, VF, constant and state cache
   invalidate, qword write, store data index, writing to the scratch slot of the per-process status page. On Kaby Lake before
   stepping C0 additionally a `PIPE_CONTROL` with only DC flush before it and one with only CS stall after it. Other engines:
   `MI_FLUSH_DW` with store-index and store-dword post-sync, TLB invalidate (bit 18), plus bit 7 on the video decode engines.
4. `MI_ARB_ON_OFF` enable, `MI_BATCH_BUFFER_START` (3 dwords: `0x18800101`, that is opcode 0x31, length field 1 and bit 8 set to
   run the batch from the PPGTT without privilege; then the 48-bit address, low dword first), `MI_ARB_ON_OFF` disable, `MI_NOOP`.
   Arbitration (preemption
   and the wait for display events) is thus only allowed inside the user batch.
5. After the batch. Render engine: `PIPE_CONTROL` with CS stall, TLB invalidate, render target flush, depth cache flush and DC
   flush; then a `PIPE_CONTROL` with flush enable, CS stall and qword write to the GGTT address of the sequence-number slot, with the
   sequence number as data. Other engines: a 4-dword `MI_STORE_DWORD_IMM` with the GGTT bit (bit 22): header, address low,
   address high, sequence number.
6. `MI_USER_INTERRUPT`, `MI_ARB_ON_OFF` enable, and optionally (execlists with semaphores) a busy-wait: `MI_ARB_CHECK`, then a
   5-dword `MI_SEMAPHORE_WAIT` in polling mode with the GGTT bit and the "equal to data" comparison (data 0) on the engine's preempt
   dword in its status page, then `MI_NOOP`. Software uses it to hold the engine at a known point while it prepares a preemption.
   The request's tail (the value written as RING_TAIL) points here.
7. A workaround tail after the request's tail: `MI_ARB_CHECK`, `MI_NOOP`. It guarantees at least one arbitration point per request
   and lets software resubmit the same context with a tail two dwords further on: the same RING_TAIL must never be submitted twice for a
   context (an empty ring confuses the hardware on lite restore), so a resubmission always advances the tail; if that is impossible,
   the reference forces a full context restore instead (WaIdleLiteRestore).

A minimal driver needs only steps 3 to 7 without the semaphore.

### 10.6 Preemption and time slicing

Gen9 can preempt: writing ELSP while a list is active makes the hardware stop the running context at the next arbitration point
(any command boundary inside a batch where arbitration is enabled, an explicit `MI_ARB_CHECK`, or a polling semaphore wait), save
it, and start the new list; the status buffer gets a "preempted" entry. Inside a batch, the render engine can additionally be
preempted in the middle of a 3D primitive or media/GPGPU thread group depending on the preemption granularity registers (section
16.2 and 11.5). Software that does not want preemption simply never writes ELSP before the active list has completed.

The reference uses a 1 ms time slice between equal priorities, expects a preempted context to yield within 640 ms (7.5 s for
compute-capable engines on later generations) and otherwise resets the engine, and declares a context hung if a heartbeat request
(submitted every 2.5 s at rising priority) does not complete.

### 10.7 Command privileges and the blitter command parser

A batch started without the secure bit may execute `MI_LOAD_REGISTER_IMM`, `MI_LOAD_REGISTER_MEM`, `MI_LOAD_REGISTER_REG` and
`MI_STORE_REGISTER_MEM` only on registers the hardware considers unprivileged for that engine plus those in the engine's
FORCE_TO_NONPRIV slots (section 16.4); other writes are silently dropped. `MI_BATCH_BUFFER_START` to GGTT addresses, `MI_UPDATE_GTT`
and GGTT-targeted store commands are privileged.

On Gen9 the blitter engine has a hardware weakness in this checking, so the reference kernel driver scans every blitter batch in
software, copies it to a shadow buffer and rejects anything outside this list: `MI_NOOP`, `MI_USER_INTERRUPT`,
`MI_WAIT_FOR_EVENT`, `MI_FLUSH`, `MI_ARB_CHECK`, `MI_REPORT_HEAD`, `MI_ARB_ON_OFF`, `MI_SUSPEND_FLUSH`, `MI_LOAD_SCAN_LINES_INCL`
and `_EXCL`, `MI_STORE_DWORD_IMM`, `MI_LOAD_REGISTER_IMM`, `MI_UPDATE_GTT` (rejected), `MI_STORE_REGISTER_MEM`, `MI_FLUSH_DW`,
`MI_LOAD_REGISTER_MEM`, `MI_LOAD_REGISTER_REG`, `MI_BATCH_BUFFER_START` (only to a target inside the same batch), and the 2D blit
commands. Register commands on the blitter may only touch: the 64-bit TIMESTAMP of RCS, VCS0 and BCS, BCS_SWCTRL (0x22200), the
blitter CTX_TIMESTAMP, and the blitter's sixteen CS_GPR registers. A driver that does not expose the blitter engine to unprivileged
code does not need the parser.

## 11. Rendering and compute state

The command and structure layouts are in the companions. The Gen9 3D pipeline is the Gen8 pipeline with these additions: 16x
multisampling, conservative rasterisation, `3DSTATE_WM_DEPTH_STENCIL` carrying the stencil reference values, the clear colour in the
surface state, lossless colour compression (CCS_E), Yf/Ys tiling ("tiled resources"), ASTC, per-context preemption control and
`3DSTATE_VF_COMPONENT_PACKING`. The EU instruction encoding is in [ExecutionUnitIsa.md](ExecutionUnitIsa.md); the pipeline stages,
URB entry formats and thread payloads common to Gen8 and later are in [Gen8Broadwell.md](Gen8Broadwell.md).

### 11.1 L3 configuration and URB size

`L3CNTLREG` (0x7034, context saved, not masked, written with `MI_LOAD_REGISTER_IMM`): bit 0 SLM enable, bits 7:1 URB allocation,
bits 17:11 read-only client allocation, bits 24:18 data-port allocation, bits 31:25 "all clients" allocation. Allocations are in
"ways"; the size of a way in KiB is `2 * l3_banks`, except `4 * l3_banks` on the single-bank part (Broxton 2x6); `l3_banks` from
section 3.3. Only validated combinations may be programmed:

| # | SLM | URB | All | DC | RO | Parts |
|---|---|---|---|---|---|---|
| 0 | 0 | 48 | 48 | 0 | 0 | all except single bank (default) |
| 1 | 0 | 48 | 0 | 16 | 32 | all except single bank |
| 2 | 0 | 32 | 0 | 16 | 48 | all except single bank |
| 3 | 0 | 32 | 0 | 0 | 64 | all except single bank |
| 4 | 0 | 32 | 64 | 0 | 0 | all except single bank |
| 5 | 32 | 16 | 48 | 0 | 0 | all except single bank (compute with shared local memory) |
| 6 | 32 | 16 | 0 | 16 | 32 | all except single bank |
| 7 | 32 | 16 | 0 | 32 | 16 | all except single bank |
| 0 | 0 | 32 | 48 | 0 | 0 | single bank (default) |
| 1 | 0 | 32 | 0 | 8 | 40 | single bank |
| 2 | 0 | 32 | 0 | 32 | 16 | single bank |
| 3 | 16 | 16 | 48 | 0 | 0 | single bank |
| 4 | 16 | 16 | 0 | 40 | 8 | single bank |
| 5 | 16 | 16 | 0 | 16 | 32 | single bank |

The register is written with the SLM flag and the URB, RO, DC and All way counts in their fields. The reference picks configuration
0 for 3D and a configuration with SLM for compute contexts that need shared local memory, choosing the row whose normalised weights
are closest to the wanted ones, and programs it once when the context is created, before any other state. To change it later the
pipeline must be idle (a `PIPE_CONTROL` with CS stall and the cache flushes first).

URB size in KiB = min(URB ways * way size, 1008) divided by the number of slices. Example GT2: 48 * 8 = 384 KiB. The URB is
addressed in 8 KiB chunks. The first chunks hold push constants: 32 KiB = 4 chunks, split among the stages with
`3DSTATE_PUSH_CONSTANT_ALLOC_xS`. Allocation algorithm for the four vertex stages (VS, HS, DS, GS), entry size in 64-byte rows:

1. Granularity of the entry count is 8 for entry sizes below 9 rows, else 1. Minimum entries per active stage from section 3.3,
   rounded up to the granularity (an active stage with minimum 0 gets one granule).
2. Needed chunks per stage = ceil(min entries * entry bytes / 8192). Wanted = ceil(max entries * entry bytes / 8192) - needed.
3. Distribute the chunks that remain after push constants and the needs proportionally to the wants, in stage order; any remainder
   goes to the GS.
4. Entries = chunks * 8192 / entry bytes, clamped to the stage maximum and rounded down to the granularity.
5. Starting chunk of each stage follows the previous one; the first starts right after the push-constant chunks; a stage with no
   entries is given the start of the first.

Program with `3DSTATE_URB_VS/HS/DS/GS` (starting address in chunks, entry size minus one, entry count). All four must be emitted
together. The push-constant allocation only takes effect at the next `3DSTATE_CONSTANT_xS` and, on Gen9, the next
`3DSTATE_BINDING_TABLE_POINTERS_xS` of each stage (section 11.6).

### 11.2 Surface layout

Formats: [Gen9Skylake.Formats.md](Gen9Skylake.Formats.md). Tiling formats: linear; X (512-byte by 8-row tiles); Y (128-byte by
32-row tiles, column-major in 16-byte spans); W (stencil, 64x64 pixel tiles); and new in Gen9, Yf (4 KiB tiles) and Ys (64 KiB
tiles) whose shape depends on the bits per pixel and sample count ("tiled resource mode" field of the surface state: 1 = Yf, 2 = Ys,
with the tile mode field set to Y). The reference user-mode drivers do not use Yf/Ys for anything on Gen9; the display engine can
scan out Yf.

Alignment of each mip level inside a surface, in elements (pixels, or compression blocks for compressed formats), which is also
what goes into the horizontal and vertical alignment fields of `RENDER_SURFACE_STATE` (encodings 1 = 4, 2 = 8, 3 = 16):

| Surface | Horizontal | Vertical |
|---|---|---|
| Colour, uncompressed, may have an auxiliary surface | 16 | 4 |
| Colour, uncompressed, auxiliary disabled | 4 | 4 |
| Compressed formats (alignment in blocks; Gen9 change) | 4 | 4 |
| Depth, 16-bit | 8 | 4 |
| Depth, other formats | 4 | 4 |
| Stencil (W tiled) | 8 | 8 |
| HiZ (in HiZ elements of 8x4 pixels) | 2 (16 pixels) | 2 (8 pixels) |
| MCS | 16 | 4 |
| CCS (in CCS elements, each covering a block of the main surface) | 128 main-surface pixels | 64 main-surface pixels |
| 1D, linear (Gen9 1D layout) | 64 | 1 |
| Yf / Ys | tile width | tile height |

Layout of mip levels:

- 2D, cube and, new on Gen9, 3D surfaces use the "2D" arrangement: level 0 at the top left, level 1 below it, levels 2 and up
  stacked to the right of level 1. Slice width = max(w0, w1 + w2), slice height = max(h0 + h1, h0 + sum of h2..hn), each term aligned
  as above. Array layers (cube faces, and on Gen9 the depth slices of a 3D texture at level 0; deeper levels have fewer slices but
  use the same pitch) are stacked vertically with a constant row pitch between them, QPitch, which is written to the surface state.
  QPitch = slice height aligned to the vertical alignment; for non-linear 3D surfaces it is further aligned to the tile height.
- 1D surfaces that are linear use the Gen9 1D layout: all levels in one row, each aligned to 64 elements; array layers are rows.
  Tiled 1D surfaces use the 2D arrangement.
- Row pitch: for tiled surfaces a multiple of the tile width in bytes; for linear surfaces a multiple of the element size (twice
  that for YUV render targets), 64 bytes when it is scanned out; maximum pitch field 18 bits (pitch minus one).
- Multisampled colour surfaces are stored as arrays (sample s of layer l at array index l * samples + s, "MSFMT_MSS"); depth,
  stencil and HiZ are stored interleaved (width and height scaled up by the sample grid, "MSFMT_DEPTH_STENCIL").
- Maximum dimensions: 16384 x 16384, 2048 layers or depth slices, 15 mip levels (field widths in `RENDER_SURFACE_STATE`).
- Allocate 1 extra page or pad the buffer end so that the sampler's overfetch of up to one cache line past the last texel cannot
  fault; the reference pads linear textures instead of each buffer.

### 11.3 Auxiliary surfaces, fast clear, resolves

| Aux | For | Element | Notes |
|---|---|---|---|
| HiZ | depth buffers | 16 bytes per block of 8x4 pixels | Created with a sample count of 1 even for multisampled depth on Gen9. Own tiling format (programmed as Y tiled in `3DSTATE_HIER_DEPTH_BUFFER`). Levels aligned to 16x8 pixels |
| MCS | multisampled colour | per pixel: 8 bits (2x, 4x), 32 bits (8x), 64 bits (16x) | Levels aligned to 16x4. Y tiled. Auxiliary surface mode 1 in the surface state |
| CCS_D | single-sampled colour, fast clear only | 2 bits per block; the block is 8x4 pixels for 32 bpp formats, 4x4 for 64 bpp, 2x4 for 128 bpp | Auxiliary mode 1. Y tiled. Each level aligned to 128x64 main-surface pixels; QPitch aligned to 256 pixel rows |
| CCS_E | single-sampled colour, lossless compression | the same CCS surface | Auxiliary mode 5. Only for formats marked CCS_E in the format table. The main surface must be Y tiled |

Rules specific to Gen9:

- **Clear colour location.** The clear colour is read by the sampler and the render target writer from dwords 12 to 15 of the
  `RENDER_SURFACE_STATE` that references the surface (red, green, blue, alpha in the format's native representation: IEEE float
  for float and normalised formats, integers for integer formats). There is no indirect clear-colour address on Gen9. For HiZ,
  dword 12 holds the depth clear value as a float. Every surface state that refers to a fast-cleared surface must carry the same
  value; when the value changes after states were built, patch those dwords, either from the CPU or with a `PIPE_CONTROL`
  write-immediate (qword writes of dwords 12-13 and 14-15, or one dword for depth) followed by a `PIPE_CONTROL` with flush enable and
  state cache invalidate so that the cached copy is dropped.
- **sRGB views.** When a surface is sampled through an sRGB view the sampler does not linearise the clear colour; the reference
  keeps a second copy of the colour, already converted, 16 bytes after the first, and uses it for sRGB sampler views.
- **Fast clear with a non-zero colour** of a surface that will be sampled through a view of another format is not possible; the
  reference then either resolves first or restricts fast clears to zero.
- **Operations** are done with a rectangle draw with special bits in `3DSTATE_PS`: "render target fast clear enable" for the
  clear, "render target resolve type" = full (2) or partial (1) for resolves; the pixel shader output is ignored for a clear (the
  colour comes from the surface state) and for a resolve. The rectangle is given in scaled-down coordinates. For a single-sampled
  fast clear on Gen9: align the rectangle outward to (16 * block width) by (16 * block height) pixels and divide by half of that;
  for a 32 bpp format that is alignment 128x64 and division by 64x32, for 64 bpp 64x64 and 32x32, for 128 bpp 32x64 and 16x32.
  For a resolve on Gen9: round the far corner up to and divide by (8 * block width) by (16 * block height), that is 64x64 for
  32 bpp. For a multisampled (MCS) fast clear: divide x by 8 for 2x and 4x, by 2 for 8x, by 1 for 16x, and y by 2, after aligning to
  twice those factors (checked against Mesa `src/intel/blorp/blorp_clear.c`).
- **Before a fast clear or resolve**: `PIPE_CONTROL` with render target flush and CS stall; after it another one (Gen9 also wants
  the texture cache invalidated before sampling from the surface). A partial resolve is required when a CCS_E or MCS surface is to
  be read by something that does not understand the clear state; a full resolve when the reader does not understand compression at
  all (the CPU, a view with an incompatible format, the display outside the cases of section 12).
- **Depth.** HiZ operations use `3DSTATE_WM_HZ_OP` (depth clear, depth resolve, HiZ resolve) followed by a `PIPE_CONTROL` with a
  post-sync write and then `3DSTATE_WM_HZ_OP` with all operation bits zero. On Gen9 the sampler can read HiZ-compressed depth
  ("sample with HiZ") only for single-sampled surfaces whose HiZ covers them fully; the reference Vulkan driver disables HiZ for
  depth images with more than one mip level on Gen9.
- **Redescribed surfaces.** When a surface was just rendered as one format and is next sampled as another (copies), the sampler
  may return stale cached data: flush the render target cache and invalidate the texture cache with a CS stall in between.
- **ASTC.** On big-core Gen9 the sampler mishandles LDR "void extent" blocks whose colour is a denormal; software must rewrite such
  blocks when uploading ASTC LDR data (flush to zero). ASTC 5x5 sRGB/LDR has rendering errors on Gen9 and the reference GL driver
  does not expose it.

### 11.4 Render context setup by the user-mode driver

At the start of each new render context (or each batch, for state that is not saved):

1. `PIPELINE_SELECT` to 3D (section 11.5 gives the required flushes).
2. `MI_LOAD_REGISTER_IMM` L3CNTLREG (section 11.1).
3. `STATE_BASE_ADDRESS` with all modify bits set: general state base 0, surface state base, dynamic state base, indirect object
   base 0, instruction base; buffer sizes at their maximum (0xFFFFF pages); the bindless surface state base and size if used; MOCS
   of every base set to the "cached" index. Before it: one `PIPE_CONTROL` with render target flush, depth cache flush, DC flush, CS stall
   and a
   post-sync write-immediate to a scratch address. After it: `PIPE_CONTROL` with texture cache invalidate, constant cache invalidate
   and state cache invalidate. After any change of Surface State Base Address, the binding table pointers
   of all stages must be re-emitted before the next draw.
4. `MI_LOAD_REGISTER_IMM` CS_DEBUG_MODE2 (0x20D8) = `0x00100010` (masked set of bit 4, "CONSTANT_BUFFER address offset disable"), so
   that the buffer 0 address in `3DSTATE_CONSTANT_xS` is absolute. The Vulkan driver also sets bit 7 ("disable gather at set
   shader"): `0x00900090`, and COMMON_SLICE_CHICKEN2 (0x7014) bit 12 likewise (masked set, `0x10001000`).
5. `MI_LOAD_REGISTER_IMM` CACHE_MODE_1 (0x7004) = masked set of bit 4 (float blend optimisation enable), bit 9 (MSC RAW hazard
   avoidance) and bit 1 (partial resolve disable in VC): `0x02120212`.
6. Gemini Lake only: SLICE_COMMON_ECO_CHICKEN1 (0x731C) bit 7 "barrier mode" = 1 (3D hull) for render, 0 (GPGPU) for a compute
   context: masked write `0x00800080` or `0x00800000`. It must be rewritten after every `PIPELINE_SELECT`.
7. `3DSTATE_DRAWING_RECTANGLE` (0,0 to 65535,65535 or the framebuffer size), `3DSTATE_SAMPLE_PATTERN` (positions below),
   `3DSTATE_AA_LINE_PARAMETERS`, `3DSTATE_WM_CHROMAKEY` (disabled), `3DSTATE_WM_HZ_OP` (zero), `3DSTATE_POLY_STIPPLE_OFFSET` (0,0),
   and the five `3DSTATE_PUSH_CONSTANT_ALLOC_xS`.

Registers 4 to 6 work from an unprivileged batch because they are either unprivileged on Gen9 or whitelisted (section 16.4); they
are saved in the context image.

Standard sample positions (x, y in pixel fractions; `3DSTATE_SAMPLE_PATTERN` takes them as unsigned 0.4 fixed point):

| Samples | Positions, sample 0 first |
|---|---|
| 1 | (0.5, 0.5) |
| 2 | (0.75, 0.75) (0.25, 0.25) |
| 4 | (0.375, 0.125) (0.875, 0.375) (0.125, 0.625) (0.625, 0.875) |
| 8 | (0.5625, 0.3125) (0.4375, 0.6875) (0.8125, 0.5625) (0.3125, 0.1875) (0.1875, 0.8125) (0.0625, 0.4375) (0.6875, 0.9375) (0.9375, 0.0625) |
| 16 | (0.5625, 0.5625) (0.4375, 0.3125) (0.3125, 0.625) (0.75, 0.4375) (0.1875, 0.375) (0.625, 0.8125) (0.8125, 0.6875) (0.6875, 0.1875) (0.375, 0.875) (0.5, 0.0625) (0.25, 0.125) (0.125, 0.75) (0.0, 0.5) (0.9375, 0.25) (0.875, 0.9375) (0.0625, 0.0) |

### 11.5 Pipeline selection, preemption granularity, pixel hashing

**PIPELINE_SELECT.** Dword 0 = `0x69040000 | mask << 8 | bits`: bits 1:0 select 3D (0), media (1) or GPGPU (2); bits 15:8 are
write-enable mask bits for bits 7:0, so the mask must be 3 to change the selection (Gen9 added the mask, and bits 4 and 5, "media
sampler DOP clock gate enable" and "force media awake", with mask bits 12 and 13). Required sequence on Gen9:

1. Switching to GPGPU: first emit `3DSTATE_CC_STATE_POINTERS` with the pointer-valid bit clear (the colour calc state pointer must be
   invalid before GPGPU work).
2. `PIPE_CONTROL` with render target flush, depth cache flush, DC flush and CS stall (in GPGPU mode without the render target and
   depth flushes).
3. `PIPE_CONTROL` with texture, constant, state and instruction cache invalidate.
4. `PIPELINE_SELECT`.
5. Switching to 3D: emit a `MEDIA_VFE_STATE` (maximum threads = CS threads * subslices - 1, 2 URB entries of size 2) right before
   the select; without it geometry flickers after back-to-back GPGPU and 3D work. Switching to GPGPU: re-emit `MEDIA_CURBE_LOAD`
   afterwards even if the constants are unchanged, or the compute shader may read corrupted push constants.
6. Gemini Lake: the barrier mode register of 11.4 step 6.

**Preemption granularity.** `CS_CHICKEN1` (0x2580, masked, context saved, whitelisted): bit 0 "replay mode" = 1 allows preemption
between 3D objects (primitives), 0 only between command buffers ("mid-cmdbuffer"); bits 2:1 media/GPGPU granularity: 0 mid-thread,
1 thread group, 2 command level. The kernel's context workaround sets command level for GPGPU and clears object level for 3D on
Skylake-class parts; user mode turns object-level preemption on for normal draws. It must be turned **off** (the register write preceded by
a `PIPE_CONTROL` with render target flush, CS stall and a post-sync
write-immediate) around draws that Gen9 cannot replay correctly:

- line-strip-with-adjacency topology when a geometry shader is used,
- triangle fans and line loops,
- any draw with instance count greater than 1,

For per-context preemption control to work at all, the kernel must set bit 14 of FF_SLICE_CS_CHICKEN1 (section 16.3) and
bit 2 of HALF_SLICE_CHICKEN7 (GPGPU preemption enable, section 16.2).

**Pixel hashing.** `GT_MODE` (0x7008, masked): bits 9:8 subslice hashing (0 = 8x8, 1 = 16x4, 2 = 8x4, 3 = 16x16), bits 12:11 slice
hashing (0 normal, 1 disabled, 2 = 32x16, 3 = 32x32). The reference uses subslice hashing 16x4 normally and 8x4 while drawing downscaled
passes, and on multi-slice parts slice hashing
32x32 normally and "normal" for downscaled passes; it only changes the mode when the render area is larger than the block (16x4 or
8x4 pixels). The `MI_LOAD_REGISTER_IMM` is preceded by a `PIPE_CONTROL` with stall at scoreboard and CS stall. The same register's bits 5:0
hold the per-slice IZ hashing fix-up of section 16.2 and must be preserved
(they have their own mask bits).

### 11.6 Draw-time rules and workarounds

- **Push constants commit.** New `3DSTATE_CONSTANT_xS` data for a stage is only latched on Gen9 when a
  `3DSTATE_BINDING_TABLE_POINTERS_xS` for that stage follows it. Re-emit the binding table pointer command (same value is fine)
  after every constant change.
- **VF cache.** The vertex fetch cache is indexed by vertex buffer index, vertex index and the low 32 bits of the buffer address.
  Before binding a vertex or index buffer whose address range, together with ranges used at that slot since the last invalidation,
  spans more than 4 GiB, emit a `PIPE_CONTROL` with VF cache invalidate and CS stall. Track, per slot, the 64-byte-aligned range
  bound and the union of ranges drawn with ("dirty"); reset on every VF cache invalidation.
- **PIPE_CONTROL with VF cache invalidate** must be preceded by a `PIPE_CONTROL` with no bits set, and must itself have a
  post-sync operation (write immediate to a scratch address).
- **PIPE_CONTROL in GPGPU mode**: any `PIPE_CONTROL` with a post-sync operation must be preceded by one with only CS stall.
  Texture cache invalidation in GPGPU mode must have CS stall.
- **PIPE_CONTROL with TLB invalidate** must have CS stall. With "media state clear" or "indirect state pointers disable": CS stall.
- **LRI flush / flush-LLC**: must be combined with a post-sync write-immediate.
- **Depth stall** may not be combined with stall-at-scoreboard or render target flush semantics as a fence; depth cache flush and
  depth stall are normally emitted together.
- **Query writes on GT4** (`PIPE_CONTROL` write depth count or timestamp, and `MI_STORE_REGISTER_MEM` of statistics): add CS stall;
  without it the values are occasionally wrong.
- **Stencil PMA fix.** `CACHE_MODE_0` (0x7000, masked) bit 5 "STC PMA optimization enable" should be set while all of the following
  hold and cleared otherwise: HiZ is enabled for the bound depth buffer; a pixel shader is bound and does not force early tests;
  stencil writes are effectively enabled, or the stencil test is on and the shader computes stencil; and the shader may kill pixels
  (discard, alpha test, alpha to coverage, sample mask output) or computes depth. Change the bit with: `PIPE_CONTROL` (depth cache
  flush, render target flush, CS stall); `MI_LOAD_REGISTER_IMM` CACHE_MODE_0 = `0x00200020` or `0x00200000`; `PIPE_CONTROL` (depth
  stall, depth cache flush). It must be off for HiZ/depth resolve and clear operations.
- **Conservative rasterisation, 16x MSAA, `3DSTATE_RASTER` API mode** follow the command descriptions; no extra sequences.
- **Indirect draws generated on the GPU** (a compute or fragment pass writing draw commands) need a binding table entry on Gen9 and
  a VF cache invalidate before the generated draws.
- **Integer multiplies** of two 32-bit values are not available as a single instruction on LP parts, and 64-bit float/integer
  operations are missing there; shader compilers must lower them (details in [ExecutionUnitIsa.md](ExecutionUnitIsa.md)).

### 11.7 Compute

Compute shaders run through the media pipeline: `PIPELINE_SELECT` GPGPU, `MEDIA_VFE_STATE`, `MEDIA_CURBE_LOAD`,
`MEDIA_INTERFACE_DESCRIPTOR_LOAD` (pointing at an `INTERFACE_DESCRIPTOR_DATA`), `GPGPU_WALKER`, `MEDIA_STATE_FLUSH`. Gen9 rules:

- A stalling `PIPE_CONTROL` is required before `MEDIA_VFE_STATE` unless only scoreboard fields change.
- Maximum threads in `MEDIA_VFE_STATE` = CS threads per subslice * enabled subslices - 1 (section 3.3).
- The cross-thread constant data and per-thread data are in the CURBE; the interface descriptor gives the kernel start pointer
  (relative to Instruction Base Address), the binding table and sampler pointers, the constant buffer read length, the number of
  threads in a thread group and the shared local memory size and barrier enable.
- Shared local memory needs an L3 configuration with an SLM partition (section 11.1) and, on Gemini Lake, the GPGPU barrier mode.
- `GPGPU_WALKER` takes the thread group counts, the right-execution mask for the last partial SIMD group and the SIMD size
  (8, 16 or 32). Indirect dispatch loads the counts into the GPGPU dispatch dimension registers (0x2500, 0x2504, 0x2508) with
  `MI_LOAD_REGISTER_MEM` and sets the indirect bit in the walker.

## 12. Display

The display engine of every chip in this document (planes with scalers, pipes, DDI ports, the shared DPLLs of Skylake-class parts
and the port PLLs and PHYs of Broxton/Gemini Lake, power wells, DMC, watermarks and DBuf) is described in
[DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md). Points where the GT driver and the display meet:

- Scanout buffers are GGTT mapped, must be uncached from the GPU's point of view (section 9.3) and X, Y or Yf tiled or linear. The
  planes can decompress a CCS_E surface themselves only in the restricted cases the display document lists (Y tiled, 32-bit RGB,
  CCS given through the plane's auxiliary surface registers); in every other case do a full resolve before flipping.
- A GT reset does not disturb the display on Gen9.
- The master interrupt register is shared (section 14).
- `FBC_LLC_READ_CTRL` and the display-side clock gating workarounds are listed in section 16.5 because they are applied by the same
  initialisation step.

## 13. Video and other engines

The fixed-function media blocks are driven entirely by commands on the video and video-enhancement engines; there are no extra MMIO
registers a kernel driver must program beyond the engine bring-up of section 7.2, the MOCS tables, and (for some encode paths) HuC.
The command layouts are in [Gen9Skylake.Commands.md](Gen9Skylake.Commands.md): 27 `MFX_*`, 11 `MFD_*` and 5 `MFC_*` commands (AVC,
MPEG-2, VC-1, JPEG, VP8 decode and AVC/MPEG-2/JPEG encode through the multi-format codec), 17 `HCP_*` (HEVC and VP9
pipeline), 9 `VDENC_*` (low-power fixed-function encode), 8 `HUC_*` (firmware-assisted bitstream processing), 7 `SFC_*`
(scaler and format converter coupled to the decoder).

| Capability | Skylake | Broxton | Kaby/Coffee/Comet Lake | Gemini Lake |
|---|---|---|---|---|
| AVC, MPEG-2, VC-1, JPEG, VP8 decode | yes | yes | yes | yes |
| HEVC 8-bit decode | yes | yes | yes | yes |
| HEVC 10-bit decode, VP9 8-bit decode | no | yes | yes | yes |
| VP9 10-bit decode | no | no | yes | yes |
| AVC encode (VDEnc low power) | yes | yes | yes | yes |
| HEVC 8-bit encode (PAK with EU-based ENC) | yes | yes | yes | yes |
| HEVC 10-bit encode, VP9 encode | no | no | yes (VP9 8-bit) | yes |

The capability table is from general knowledge of these platforms and is not derivable from the two reference trees (unverified);
the media user-mode driver is outside them. What the trees do establish:

- Two video decode engines exist only on GT3/GT4 big-core parts. On Gen9 only instance 0 (VCS0) has the HEVC/VP9 pipeline and the
  scaler/format converter (SFC); work that needs `HCP_*` or `SFC_*` commands must go to VCS0 (Linux `gt/intel_engine_cs.c`).
- Each video engine context is 2 pages; it has no render state and needs no golden state.
- Flushing on these engines uses `MI_FLUSH_DW`; the video engines additionally take bit 7 to invalidate the decoder's caches.
- `MFX_WAIT` (`0x68000000`, with bit 8 to wait for the MFX pipeline) is the synchronisation command between codec commands.
- The Vulkan video implementation in the reference supports H.264 and H.265 decode on Gen9 with a single video queue, and its
  encode path has Gen9-specific command variants (`src/intel/vulkan/genX_cmd_video.c`, `genX_cmd_video_enc.c`); those files are the
  place to check the exact command order of a decode or encode frame.

The blitter engine executes the classic 2D commands (`XY_SRC_COPY_BLT`, `XY_COLOR_BLT`, and friends; client 2) which are unchanged
since Gen6 apart from 48-bit addresses; see [Gen8Broadwell.md](Gen8Broadwell.md). `BCS_SWCTRL` (0x22200, masked): bit 0 marks the
source and bit 1 the destination of following blits as Y tiled.

## 14. Interrupts

Gen9 uses the Gen8 interrupt tree. One master register gates groups, each group has the usual four registers: ISR (live status),
IMR (1 = masked), IIR (sticky, write 1 to clear; two events deep, so clear it twice or read back when resetting), IER (1 = forwarded
to the master).

**Master**, 0x44200: bit 31 master enable; pending-group bits (read only):

| Bit | Group | Bit | Group |
|---|---|---|---|
| 0 | render engine | 16, 17, 18 | display pipe A, B, C |
| 1 | blitter engine | 20 | display port |
| 2 | VCS0 | 22 | display misc |
| 3 | VCS1 | 23 | PCH |
| 4 | PM (RPS) | 30 | PCU |
| 5 | GuC | | |
| 6 | VECS | | |

**GT banks**, n = 0..3: ISR at 0x44300 + 0x10n, IMR +4, IIR +8, IER +0xC.

| Bank | Bits 15:0 | Bits 31:16 |
|---|---|---|
| 0 | render engine | blitter engine |
| 1 | VCS0 | VCS1 |
| 2 | PM / RPS events | GuC events |
| 3 | VECS | - |

Per-engine event bits inside its 16-bit field:

| Bit | Event |
|---|---|
| 0 | `MI_USER_INTERRUPT` executed |
| 3 | command streamer error (the engine's EIR and unmasked EMR decide what raises it) |
| 8 | context switch (a context status buffer entry was written) |
| 11 | waiting on a semaphore |

PM bank (bank 2, low half) bits: 1 down evaluation interval expired, 2 up evaluation interval expired, 4 down threshold, 5 up
threshold, 6 down timeout. `PMINTRMSK` (0xA168) is a second mask in front of this bank: a 1 masks the event at its source. Bit 31
is named "disable redirect to GuC" in the reference headers; the reference treats it as a must-be-zero bit on Gen8 to Gen10 and
always writes it as 0, whether or not a GuC is loaded. With GuC submission the reference also keeps the ARAT-expired event unmasked.

Each engine also has its own IMR at base + 0xA8 with the same bit layout; an event must be unmasked there to reach the bank.

Setup:

1. Master = 0. For every bank: IMR = `0xFFFFFFFF`, IER = 0, IIR = `0xFFFFFFFF` twice.
2. Bank 0 IMR = `~(0x0909 | (0x0909 << 16))` and IER = the inverse, to enable user interrupt, error, context switch and semaphore
   wait for the render and blitter engines; same for bank 1 (both video engines) and bank 3 (low half only). Bank 2: IMR all ones, IER 0
   until
   RPS is enabled; then unmask the wanted RPS bits in both the bank IMR/IER and PMINTRMSK.
3. Each engine's IMR (base + 0xA8) = `~0x0108` to always deliver context switch and error; clear bit 0 as well while someone waits
   for a user interrupt (or leave it enabled permanently).
4. Display and PCH groups: see the display document.
5. Master = `0x80000000`.

Handler:

1. Read the master. If no group bit is set, the interrupt is not ours.
2. Write master = 0 (disable) to avoid losing an edge while groups are processed.
3. For each GT bank whose master bit is set: read IIR; if non-zero write the value back to IIR; remember it.
4. Handle the display groups the same way.
5. Write master = `0x80000000`.
6. Process the remembered bits: context switch -> run the status event processing of section 10.3; user interrupt -> wake request
   waiters after comparing the sequence number in the status page; error -> read the engine's EIR, treat bit 0 (instruction error)
   as a hang of the running context and reset the engine; RPS events -> section 15.3.

MSI is recommended. The engines keep working with the master disabled; nothing is lost because IIR is sticky.

## 15. Power, clocks, thermal, reset

### 15.1 Overview

| Mechanism | What it gates | Controlled by |
|---|---|---|
| Forcewake | render, media, GT wells, on demand for register access | section 6.1 |
| RC6 | the same wells when the engines are idle, by a hardware timer | section 15.2 |
| Render / media power gating | finer gating inside RC6-capable wells | `PG_ENABLE` |
| Slice, subslice, EU gating | parts of the render engine per context | `R_PWR_CLK_STATE`, section 15.4 |
| RPS | GT frequency and voltage | section 15.3 |
| Unit clock gating | automatic; some units must be forced on | section 16.5 |
| Display power wells, DC states | display | display document |

There is no GT-side thermal sensor interface; throttling is done by the PCU, which lowers the effective frequency regardless of the
request. The granted frequency can be read from `RPSTAT1` (0xA01C) bits 31:23, in the units of section 15.3.

### 15.2 RC6

Enable, with all forcewake domains held and after engines are initialised:

1. LP parts only: check that firmware prepared RC6 (below); if not, leave RC6 disabled.
2. `RC6_WAKE_RATE_LIMIT` (0xA09C) = 54 << 16; on Skylake 108 << 16.
3. `RC_EVALUATION_INTERVAL` (0xA0A8) = 125000 (units of 1.28 microseconds).
4. `RC_IDLE_HYSTERSIS` (0xA0AC) = 25.
5. For each engine: PWRCTX_MAXCNT (base + 0x54) = 10.
6. GuC max idle count register (0xC3E4) = 0xA.
7. `RC_SLEEP` (0xA0B0) = 0.
8. `MEDIA_PG_IDLE_HYSTERESIS` (0xA0C4) = 250 and `RENDER_PG_IDLE_HYSTERESIS` (0xA0C8) = 250 (25 microseconds were recommended; the
   reference uses a value ten times larger to avoid rapid toggling).
9. `RC6_THRESHOLD` (0xA0B8) = 37500 (in 1.28 microsecond units, 48 ms).
10. `RC_CONTROL` (0xA090) = bit 31 (hardware control) | bit 18 (RC6 enable) | 1 << 27 (evaluation-interval mode).
11. `PG_ENABLE` (0xA210) = bit 0 (render) | bit 1 (media). On Skylake GT3 and GT4 leave it 0: render and media power gating hang
    those parts.

Parking (all engines idle, about to drop forcewake for a long time): `RC_CONTROL` = bit 18 only (software forces RC6), then
`RC_STATE` (0xA094) = 4 << 16 (request RC6). Unparking: restore step 10's value.
Disabling: `PG_ENABLE` = 0, `RC_CONTROL` = 0, `RC_STATE` = 0.

Firmware checks on Broxton and Gemini Lake. RC6 is only safe if all of these hold:

- `RC6_LOCATION` (0xD40) bit 0 is set (context stored in DRAM) and base = `RC6_CTX_BASE` (0xD48) & 0xFFFFFFF0 lies inside the
  reserved part of stolen memory: base at or above its start and base + 4096 below its end.
- PWRCTX_MAXCNT of the render, VCS0, blitter and VECS engines each read greater than 1.
- `PUSHBUS_CONTROL` (0xA248), `PUSHBUS_ENABLE` (0xA250) and `PUSHBUS_SHIFT` (0xA25C) are non-zero.
- `GFXPAUSE` (0xA000) is non-zero.
- `MISC_CTRL0` (0xA180, the GPM control register) is non-zero.

RC6 residency: counter at 0x138108, see section 5.2. A driver that holds forcewake permanently never enters RC6.

### 15.3 RPS (frequency scaling)

Frequencies are expressed in units of 16.667 MHz on every Gen9 part (MHz = value * 50 / 3). Reading the limits:

| | Register | RP0 (highest) | RP1 (nominal) | RPn (minimum) |
|---|---|---|---|---|
| Big core | 0x145998 | bits 7:0 | bits 15:8 | bits 23:16 |
| LP | 0x138170 | bits 23:16 | bits 15:8 | bits 7:0 |

On big core the three fields are in 50 MHz units and must be multiplied by 3 to get 16.667 MHz units; on LP they are used as read.
On big core the efficient frequency is additionally read from pcode command 0x1A (section 6.4): bits 15:8 of the reply times 3,
clamped to the min..max range.

Enabling:

1. `RC_VIDEO_FREQ` (0xA00C) = RP1 << 23.
2. `RP_IDLE_HYSTERSIS` (0xA070) = 0xA.
3. Choose the events: up threshold (bit 5) and down threshold (bit 4).
4. Program a power mode (below) and request an initial frequency.
5. Unmask the events: PMINTRMSK (0xA168) = ~events with bit 31 clear; bank 2 IMR/IER as in section 14.

Requesting frequency f: `RPNSWREQ` (0xA008) = f << 23 (the register is shadowed, no forcewake needed). Then
`RP_INTERRUPT_LIMITS` (0xA014) = max << 23, plus min << 14 when f is at or below the minimum (so the hardware stops reporting down
events at the floor).

Power modes. The evaluation intervals and thresholds are in units of 16 command-streamer clock periods (so interval register value
= microseconds * clock_Hz / 16000000; with a 12 MHz clock, 0.75 per microsecond):

| Mode | Up interval | Up threshold | Down interval | Down threshold |
|---|---|---|---|---|
| Low power | 16000 us | 95 % of the up interval | 32000 us | 85 % of the down interval |
| Between | 13000 us | 95 % | 32000 us | 85 % |
| High power | 10000 us | 95 % | 32000 us | 85 % |

Write `RP_UP_EI` (0xA068), `RP_UP_THRESHOLD` (0xA02C), `RP_DOWN_EI` (0xA06C), `RP_DOWN_THRESHOLD` (0xA030) with the converted
values, then `RP_CONTROL` (0xA024) = `0x00000D92`: media turbo (bit 11), hardware normal mode (2 << 9), "is graphics" (bit 8), enable
(bit 7), up-busy-average (2 << 3), down-idle-average (2).

Governor on each event: on an up-threshold event step the frequency up, on a down-threshold event step down; the step starts at 1
(or -1) and doubles while events keep coming in the same direction, resets when the direction changes; clamp to the soft limits; on
a down-timeout event (if enabled) drop to the efficient frequency or the minimum. Choose the power mode from where the new
frequency lies (low near the floor, high near the ceiling). Raise to at least the efficient frequency when work is submitted after
idle ("waitboost" to maximum when someone waits synchronously), and when the GT parks drop to the idle (minimum) frequency.

Ring frequency table (big core only, because the ring/LLC is shared with the CPU): for each GPU frequency from maximum down to
minimum, send pcode command 0x08 with DATA0 = (ring << 16) | (ia << 8) | gpu, where on Gen9 `gpu` is the frequency in 50 MHz units
(the 16.667 MHz value divided by 3), `ring` = the same number as `gpu` and `ia` = 0 (a CPU reference frequency and a memory-speed floor are
only used on older
generations).

### 15.4 Slice, subslice and EU power gating per context

`R_PWR_CLK_STATE` (render engine base + 0xC8 = 0x20C8), stored in the context image at register-state dword 0x43, so every render
context carries its own value and the hardware applies it at context restore:

| Bits | Field |
|---|---|
| 31 | enable: the fields below are valid |
| 18 | slice count request enable |
| 17:15 | slice count |
| 11 | subslice count request enable |
| 10:8 | subslice count |
| 7:4 | maximum EUs per subslice |
| 3:0 | minimum EUs per subslice |

Build the value from the capabilities of section 3.2: if slice power gating is available set bit 31, bit 18 and the number of
enabled slices; if subslice power gating is available set bit 31, bit 11 and the number of subslices per slice; if EU power gating is
available set bit 31 and both EU fields to the same count (the reference uses the full EUs-per-subslice count). A value of 0 lets the
hardware keep everything powered.

The live state can be read from `SLICE_PGCTL_ACK(s)` (0x804C + 4s: bit 0 slice powered, bit 2 + 2n subslice n powered) and the EU
acknowledge registers at 0x805C + 8s and 0x8060 + 8s.

### 15.5 Timestamp clock

The command streamer timestamp, the context timestamp and the RPS interval counters run from one clock:

1. Read `CTC_MODE` (0xA26C). Bit 0 = 0: the source is the crystal; bit 0 = 1: the source is the display reference ("divide logic").
2. Crystal source: base frequency is 24 MHz on big core and 19.2 MHz on LP. The timestamp increments every 2^(3 - shift) crystal
   periods where shift = bits 2:1 of CTC_MODE, so frequency = base >> (3 - shift). The user-mode tables expect 12 MHz on big core
   and 19.2 MHz on LP.
3. Divide-logic source: read `TIMESTAMP_OVERRIDE` (0x44074): frequency in Hz = (bits 9:0 + 1) * 1000000 + 1000000 / (bits 15:12 +
   1).

User mode needs this frequency to convert GPU timestamps to nanoseconds.

### 15.6 Reset

**Engine reset** (preferred; other engines and the display keep running):

1. Stop the engine: write MI_MODE (base + 0x9C) = `0x01000100` (masked set of STOP_RING); wait up to 1 ms busy and then up to the
   stop timeout (100 ms) for bit 9 (MODE_IDLE). If it times out and HEAD differs from TAIL, continue anyway; the reset will clear it.
2. Read RESET_CTL (base + 0xD0) first:
   - If bit 2 (catastrophic error) is set, write `0x00040004` to clear it and wait up to 700 microseconds for it to read 0. Then go
     on without the ready handshake.
   - If bit 1 (ready to reset) is already set, skip the request.
   - Otherwise write `0x00010001` (request) and wait up to 700 microseconds for bit 1.

   If this preparation times out on the first attempt of a reset, the reference skips the GDRST write and goes straight to step 4.
   It then tries again. On later attempts it resets the engine anyway.
3. Write `GDRST` (0x941C) = the engine's domain bit (section 3.1), then wait up to 2 ms for the bit to read back 0. On Gen9 the
   reference does this write and wait twice in a row, the second time only if the first completed (it is not a retry after a
   timeout). After the last wait, delay 50 microseconds, because the engine state is still settling after the acknowledge.
4. Write RESET_CTL = `0x00010000` (masked clear of the request bit). This is done whether or not step 3 ran.
5. Reprogram the engine (section 7.2).
6. Fix the context that was running: if it is to be replayed, set its RING_HEAD slot to the start of the first incomplete request;
   if its request is guilty, skip it by moving RING_HEAD to that request's end (or to the breadcrumb) and re-initialise the register
   state of the image from the defaults (keeping the ring pointers and PDPs). Clear BBSTATE and the batch address slots. Then
   resubmit.

**Full GT reset** (when an engine reset fails or the hang is not attributable): do step 1 and 2 for every engine, write
`GDRST` = 1 (bit 0, full), wait for bit 0 to clear (same timeouts), clear the reset requests, then redo sections 7.1 steps 5 to 12
for everything. The GGTT, stolen memory and the display survive. On Gen9 the GuC is reset separately by bit 5 of `GDRST`.

Hang detection in the reference: a low-priority "heartbeat" request per engine every 2.5 s whose priority is raised on each missed
beat; when the highest-priority beat does not complete, the engine is reset. Forced preemption that is not honoured within 640 ms
also triggers an engine reset.

## 16. Quirks and workarounds

Names in parentheses are the identifiers used in the reference sources so that entries can be re-checked in Linux
`gt/intel_workarounds.c`. Bit positions are from `gt/intel_gt_regs.h`. "Masked" means the register is a masked register and the
value is written with its mask bits; all others are read-modify-write.

### 16.1 Global GT workarounds

Applied by MMIO under forcewake at start, after every GT reset and on resume.

| Register | Change | Platforms and condition |
|---|---|---|
| MCR_SELECTOR 0xFDC | slice field (27:26) = first enabled slice, subslice field (25:24) = first enabled subslice of that slice | all Gen9 |
| GAM_ECOCHK 0x4090 | set bit 8 (`ECOCHK_DIS_TLB`) | Skylake, Broxton, Kaby Lake, Gemini Lake (not Coffee/Comet Lake) |
| MMCD_MISC_CTRL 0x4DDC | set bit 31 and bit 27 | all with LLC (big core) |
| GAM_ECOCHK 0x4090 | set bit 25 (disable HDC invalidation) | all Gen9 |
| UCGCTL4 0x940C | set bit 14 (EU GA unit clock gate disable) | Skylake, Kaby Lake, Coffee Lake, Comet Lake |
| GAMT_ECO_REG_RW_IA 0x4AB0 | set bit 18 (in-place decompression) | Skylake steppings before H0; Kaby Lake; Coffee Lake; Comet Lake |
| GAMT_CHKN_BIT_REG 0x4AB8 | set bit 28 (disable dynamic credit sharing) | Kaby Lake steppings before C0 |

### 16.2 Context workarounds (render engine)

These registers are saved in the context image. They are programmed once into the golden context by a batch: a flush, one
`MI_LOAD_REGISTER_IMM` listing all of them, an `MI_NOOP`, a flush. All of them are masked registers, so the value written is
`(bits << 16) | bits` to set and `bits << 16` to clear; several entries for one register are combined into one write.

| Register | Change | Platforms and condition |
|---|---|---|
| COMMON_SLICE_CHICKEN2 0x7014 | set bit 13 (PBE compressed hash selection) | big core |
| HALF_SLICE_CHICKEN7 0xE194 | set bit 8 (sampler hash for compressed read address) | big core |
| ROW_CHICKEN 0xE4F0 | set bit 15 (flow control enable) and bit 8 (partial instruction shootdown disable) | all Gen9 |
| HALF_SLICE_CHICKEN7 0xE194 | set bit 4 (YV12 bug fix) and bit 2 (GPGPU preemption enable) | all Gen9 |
| CACHE_MODE_1 0x7004 | set bit 6 (4x4 STC optimisation disable) and bit 1 (partial resolve in VC disable) | all Gen9 |
| HALF_SLICE_CHICKEN5 0xE188 | clear bit 3 (CCS TLB prefetch enable) | all Gen9 |
| HDC_CHICKEN0 0x7300 | set bit 5 (force context save/restore non-coherent) and bit 15 (force CSR non-coherent override disable) | all Gen9 |
| HDC_CHICKEN0 0x7300 | set bit 4 (force non-coherent) | all Gen9 |
| HALF_SLICE_CHICKEN3 0xE184 | set bit 1 (sampler power bypass disable) | Skylake, Kaby Lake, Coffee Lake, Comet Lake |
| HALF_SLICE_CHICKEN2 0xE180 | set bit 13 (disable ST PO) | all Gen9 |
| CS_CHICKEN1 0x2580 | clear bit 0 (3D object-level preemption); bits 2:1 = 2 (GPGPU command-level preemption) | Skylake, Kaby Lake, Coffee Lake, Comet Lake |
| WM_CHICKEN3 0x5588 | set bit 9 (factor in clear value for HiZ) | Broxton, Gemini Lake |
| GT_MODE 0x7008 | IZ hashing: for each slice s that has exactly one subslice with 7 EUs, field bits 2s+1:2s = 3 - index of that subslice (mask bits likewise) | Skylake |
| ROW_CHICKEN 0xE4F0 | set bit 5 (stall DOP gating disable) | Broxton |
| COMMON_SLICE_CHICKEN2 0x7014 | set bit 8 (SBE replay buffer optimisation disable) | Broxton; Kaby Lake from stepping C0; Gemini Lake; Coffee Lake; Comet Lake |
| HALF_SLICE_CHICKEN1 0xE100 | set bit 4 (SBE SS cache dispatch port sharing disable) | Kaby Lake, Coffee Lake, Comet Lake |

The indirect-context batch (section 10.4) is the other half of the per-context workarounds: it re-applies three bits that the
context restore itself clobbers and performs the L3 flushes.

### 16.3 Engine workarounds

Not context saved; applied by MMIO whenever the engine is (re)started.

| Engine | Register | Change | Platforms |
|---|---|---|---|
| RCS | FF_SLICE_CS_CHICKEN1 0x20E0 (masked) | set bit 14 (per-context preemption control) | all Gen9 |
| RCS | GARBCNTL 0xB004 | set bit 7 (GAPS TSV credit disable) | Skylake, Kaby Lake, Coffee Lake, Comet Lake |
| RCS | FF_SLICE_CS_CHICKEN2 0x20E4 (masked) | set bit 10 (pooled EU load balancing fix disable) | Broxton |
| RCS | CSFE_CHICKEN1 0x20D4 (masked) | set bit 2 (GPGPU sync switch preemption disable) | all Gen9 |
| RCS | SCRATCH1 0xB11C | set bit 2 (LBS SLA retry timer decrement enable) | all Gen9 |
| RCS | L3SQCREG1 0xB100 | credit fields (bits 23:19 general, 18:14 high priority) = general 62, high 2: clear `0x00FFC000`, set `(62 >> 1) << 19 | (2 >> 1) << 14` | Broxton, Gemini Lake |
| RCS | L3SQCREG4 0xB118 | set bit 21 (flush coherent lines) | all Gen9 |
| RCS | SCRATCH_LNCF1 0xB008 | clear bit 0; L3SQCREG4 0xB118 clear bit 22; SCRATCH1 0xB11C clear bit 8 (together: disable L3 coherent atomics and the eviction performance fix) | all Gen9 |
| VCS, VECS, BCS | SEMA_WAIT_POLL base + 0x24C | = 1 (poll every microsecond) | Kaby Lake steppings before F0 |

### 16.4 Whitelist (registers writable from unprivileged batches)

Each render-engine FORCE_TO_NONPRIV slot (0x24D0 + 4n, n = 0..11) holds a register offset in bits 25:2. On Coffee Lake and later
Gen9.5 parts the slot also takes flags: bits 29:28 access (0 read-write, 1 read only, 2 write only), bits 1:0 range (0 = 1 register,
1 = 4, 2 = 16, 3 = 64 consecutive registers), bit 30 deny. On Skylake, Broxton and Kaby Lake only plain read-write single-register
entries exist. Unused slots must be written with the offset of the engine's NOPID register (base + 0x94). Program after every
engine start.

| Register | Why user mode needs it | Platforms |
|---|---|---|
| CTX_PREEMPT 0x2248 | preemption control | all Gen9 |
| CS_CHICKEN1 0x2580 | preemption granularity (section 11.5) | all Gen9 |
| HDC_CHICKEN1 0x7304 | data-port chicken bits | all Gen9 |
| COMMON_SLICE_CHICKEN2 0x7014 | gather-at-set-shader control | all Gen9 |
| L3SQCREG4 0xB118 | L3 coherent line flush control | Skylake, Kaby Lake |
| SLICE_COMMON_ECO_CHICKEN1 0x731C | barrier mode | Gemini Lake |
| PS_INVOCATION_COUNT 0x2348, read only, range 4 | reading pipeline statistics (covers 0x2348 to 0x2357, including PS_DEPTH_COUNT at 0x2350) | Coffee Lake, Comet Lake |
| CTX_TIMESTAMP base + 0x3A8, read only, on the non-render engines | context run time | Comet Lake |

### 16.5 Clock gating and miscellaneous initialisation writes

| Register | Change | Platforms and condition |
|---|---|---|
| MISCCPCTL 0x9424 | clear bit 0 (DOP clock gate enable) | Skylake |
| FBC_LLC_READ_CTRL 0x9044 | set bit 30 (fully open) | Skylake, Kaby Lake, Coffee Lake, Comet Lake (Comet Lake runs the Coffee Lake clock-gating routine) |
| UCGCTL6 0x9430 | set bit 14 (SDE unit clock gate disable) | Kaby Lake before stepping C0; Broxton |
| UCGCTL1 0x9400 | set bit 22 (GAM unit clock gate disable) | Kaby Lake before stepping C0 |
| UCGCTL6 0x9430 | set bit 28 (HDC unit clock gate disable for HDC requests) | Broxton |

Display-side entries of the same initialisation step (PCH, DBuf, FBC and PSR chicken bits) are in the display document.

### 16.6 Behavioural quirks

- **Skylake GT3/GT4:** render and media power gating must stay disabled (section 15.2).
- **Kaby Lake before C0:** extra DC-flush and CS-stall `PIPE_CONTROL`s around the invalidating flush (section 10.5).
- **Gen9 flush:** a null `PIPE_CONTROL` before one with VF cache invalidate (sections 10.5, 11.6).
- **GuC upload:** up to three attempts (section 8).
- **Broxton with VT-d:** serialise GGTT updates (section 9.1).
- **LP parts:** RC6 depends on firmware (section 15.2); no LLC (section 9.5); pooled EU configuration (sections 7.4, 10.4).
- **Blitter:** software command validation for unprivileged batches (section 10.7).
- **Gemini Lake:** barrier mode after every pipeline select (section 11.4).
- **Fast clear colour** lives in the surface state; sRGB views need a converted copy (section 11.3).
- **Push constants** latch only with a following binding-table-pointers command (section 11.6).
- **GT4 query snapshots** need CS stall (section 11.6).
- **ASTC void-extent denormals** on big core (section 11.3).
- **Depth with multiple mip levels:** the reference Vulkan driver does not use HiZ (section 11.3).

## 17. Kernel-to-user interface

The i915 uAPI is described once, for all generations, in [MemoryAndSubmission.md](MemoryAndSubmission.md) (object creation, mmap
variants, EXECBUFFER2, contexts and VMs, sync objects, queries). What a Gen9 user-mode driver expects from the kernel side, and
the values it gets:

| Query (GETPARAM number) | Gen9 answer |
|---|---|
| CHIPSET_ID (4), REVISION (32) | PCI device and revision IDs |
| HAS_LLC (17) | 1 on big core, 0 on LP |
| HAS_ALIASING_PPGTT (18) | 2 (full PPGTT: a separate 48-bit address space per context) |
| HAS_EXEC_SOFTPIN (37), HAS_EXEC_NO_RELOC (25), HAS_EXEC_HANDLE_LUT (26), HAS_EXEC_BATCH_FIRST (48) | 1; the reference user-mode drivers assign all addresses themselves and never use relocations |
| HAS_EXEC_ASYNC (43), HAS_EXEC_FENCE (44), HAS_EXEC_FENCE_ARRAY (49), HAS_EXEC_CAPTURE (45) | 1 |
| HAS_CONTEXT_ISOLATION (50) | bit mask of engines whose state is fully saved per context; needed before user mode may write the registers of section 11.4 |
| HAS_SCHEDULER (41) | priorities and preemption are supported with execlists |
| HAS_BSD2 (31) | 1 on GT3/GT4 |
| SUBSLICE_TOTAL (33), EU_TOTAL (34), SLICE_MASK (46), SUBSLICE_MASK (47) | from the fuses (section 3.2); the topology query gives the per-subslice EU masks |
| HAS_POOLED_EU (38), MIN_EU_IN_POOL (39) | LP parts (section 3.2) |
| CS_TIMESTAMP_FREQUENCY (51) | section 15.5, in Hz |
| HUC_STATUS (42) | non-zero when the HuC is loaded and authenticated |
| MMAP_GTT_VERSION (40), MMAP_GTT_COHERENT (52) | aperture mmap; coherent only on big core |
| CMD_PARSER_VERSION (28) | version of the blitter command parser (section 10.7) |

Engine selection in EXECBUFFER2 flags (bits 5:0): 1 render, 2 video (with bits 14:13 selecting 1 = VCS0, 2 = VCS1, 0 = any),
3 blitter, 4 video enhancement; or an engine map set on the context. Flags used by the reference drivers: NO_RELOC (bit 11),
HANDLE_LUT (bit 12), FENCE_IN (bit 16), FENCE_OUT (bit 17), BATCH_FIRST (bit 18), FENCE_ARRAY (bit 19), USE_EXTENSIONS (bit 21).
Object flags: WRITE (bit 2), SUPPORTS_48B_ADDRESS (bit 3), PINNED (bit 4), ASYNC (bit 6), CAPTURE (bit 7). Addresses passed with
PINNED must be in canonical form (bit 47 sign-extended).

Per-context parameters relevant to Gen9: priority; the address space (VM) to use; the engine map; the slice/subslice/EU
configuration for the render engine (the "SSEU" parameter, which becomes `R_PWR_CLK_STATE`, section 15.4); recoverable and bannable
flags; persistence.

What a new kernel must provide for the reference user-mode drivers to work unmodified on Gen9: all of the above answers, context
isolation, the whitelist of section 16.4 (the drivers write CS_CHICKEN1, COMMON_SLICE_CHICKEN2, CACHE_MODE_0/1, CS_DEBUG_MODE2,
L3CNTLREG and, on Gemini Lake, SLICE_COMMON_ECO_CHICKEN1 from batches), the kernel context workarounds of section 16.2 present in
every new context, and timestamps readable with `MI_STORE_REGISTER_MEM` from 0x2358.

## 18. Implementation checklist

1. PCI probe: match the IDs of section 1.1; classify big core or LP, GT size, stepping from the revision.
2. Map BAR0; split registers and GGTT; read GGTT and stolen sizes from configuration space.
3. Forcewake: implement the three domains with reference counting, the range table and the fallback acknowledge.
4. Read fuses (slices, subslices, EUs), compute power-gating capabilities, read the timestamp frequency.
5. GGTT: scratch page, entry writes with flush, allocator; keep firmware's framebuffer mapping until the display takes over.
6. Full GT reset; private PAT; clock-gating writes; GT workarounds with read-back verification.
7. MOCS control tables for all engines and the L3 table.
8. Per engine: status page, execlist enable, error masks, status pointer reset, engine workarounds, whitelist.
9. PPGTT: 4-level tables with scratch at every level; 4 KiB mappings first, 64 KiB later (2 MiB pages are (unverified) on Gen9).
10. Context images: allocate (22 or 2 pages), fill the register state (section 7.3), build the indirect-context batch page.
11. Submission: ELSP writes, status buffer processing, request breadcrumbs through the status page, user interrupt.
12. Interrupts: master, GT banks, per-engine IMR; handler order of section 14.
13. Golden render context: run the null state batch and the context workaround list once; copy the image into new contexts.
14. Render engine smoke test: a batch that writes a dword with `MI_STORE_DWORD_IMM`; then a `PIPE_CONTROL` post-sync write; then a
    triangle to an off-screen render target read back through the CPU.
15. Engine reset and full reset paths, hang detection, context fix-up after reset.
16. RC6 (with the LP firmware checks), then RPS with the governor; verify with the residency counter and `RPSTAT1`.
17. `R_PWR_CLK_STATE` per context where power gating is available.
18. User-mode state: surface layout (section 11.2), state base addresses, L3 and URB configuration, the draw-time rules of 11.6.
19. Auxiliary surfaces: HiZ, then MCS, then CCS_D fast clears, then CCS_E, each with its resolves.
20. Compute path: pipeline select rules, VFE/CURBE/IDD, walker; SLM configurations.
21. Blitter and video engines: bring-up, flushes, command validation for the blitter if exposed.
22. Optional: GuC and HuC load for media, pooled EU on Broxton, preemption and time slicing.

## 19. Open gaps

- **Device ID discrepancies** between the two reference trees (GT classification of 0x1913, 0x1915, 0x1917, 0x192A; four Comet Lake
  IDs known only to Mesa; Kaby Lake GT4 engine count) are unresolved; fuses decide at run time.
- **Pooled EU configuration word** `0x00777000` of `MEDIA_POOL_STATE`: the meaning of its fields is unknown. Only the effective
  values for the four fusing cases are known (section 7.4).
- **2 MiB PPGTT pages on Gen9:** the entry format has them, but the reference enables only 4 KiB and 64 KiB pages on Gen9, so
  whether 2 MiB mappings work on these parts is (unverified).
- **GuC registers:** only the Gen9 preparation and WOPCM registers are given here (section 8); the rest of the GuC block is in
  [GuCHuC.md](GuCHuC.md).
- **Skylake GT4 post-sync workaround:** the reference GL driver marks a Skylake GT4-specific `PIPE_CONTROL` post-sync workaround as
  not implemented. Both reference user-mode drivers only add a CS stall to the query snapshot writes
  on GT4 (section 11.6). The
  full workaround is (unverified).
- **Media capability table** (section 13) is not derived from the reference trees. The per-frame command sequences of the codecs,
  VEBOX/SFC state, the HuC workloads, and the media kernels are not described; only the packet layouts are in the companion.
- **Performance counters (OA unit, `MI_REPORT_PERF_COUNT`, OA register configurations for Skylake, Broxton, Kaby Lake, Gemini Lake,
  Coffee Lake)** are not covered.
- **GuC submission mode on Gen9** is not covered (execlists is the described and default path).
- **GVT-g virtualisation registers** (the PVINFO page at 0x78000) are not covered.
- **Yf/Ys tile internal layouts** (the address swizzle tables per bits-per-pixel and sample count) are not reproduced; they are in
  Mesa `src/intel/isl/isl.c` (tile info tables) and are unused by the reference drivers on Gen9.
- **HiZ and CCS/MCS bit-level encodings** are opaque hardware formats and are not documented by the sources.
- **Blitter 2D command packets** are not in the Gen9 genxml and therefore not in the Commands companion; see the older generation
  documents.
- **Part A of the Registers companion** is filtered by name prefix only; it still contains some registers that are inert on Gen9.
- **Real hardware:** nothing in this document was tested on a machine; it is derived from the two source trees only.
