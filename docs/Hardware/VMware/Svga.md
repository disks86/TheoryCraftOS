# VMware SVGA II and SVGA3 virtual GPU

## 1. Scope and identification

This document covers the virtual display and 3D device that VMware hypervisors (Workstation, Fusion, ESXi) give a guest. It has
two PCI personalities that share one register set, one command language and one object model:

| Device | PCI vendor:device | Register access | Command transport | Architectures |
|---|---|---|---|---|
| SVGA II | 15AD:0405 | I/O ports (index/value pair) | FIFO in a memory BAR, or command buffers | x86 |
| SVGA3 | 15AD:0406 | MMIO, one 32-bit word per register | command buffers only (no FIFO) | x86 and arm64 |

Identification beyond the PCI ID:

- The device revision is negotiated through `SVGA_REG_ID` (index 0). The value is `0x900000 << 8 | version`
  (`SVGA_MAGIC` = 0x900000): `SVGA_ID_0` = 0x90000000, `SVGA_ID_1` = 0x90000001, `SVGA_ID_2` = 0x90000002,
  `SVGA_ID_3` = 0x90000003. A driver writes the highest ID it supports and reads the register back; the device answers with the
  ID it accepts. The Linux driver writes `SVGA_ID_3` on 15AD:0406 and `SVGA_ID_2` on 15AD:0405 and refuses any answer other than
  ID 2 or 3 (on 15AD:0406 only ID 3 is accepted). VMware `svga_reg.h` (2021) describes version 3 as the one with a "control bar"
  (the MMIO register BAR) instead of the FIFO. `svga_interface.txt` gives the general rule: start at the highest id the driver
  knows and step down until the value read back equals the one written; `SVGA_ID_0` has no FIFO at all, so the FIFO and framebuffer
  sizes are read only after negotiation.
- What the device can do is described by capability words, not by the ID: `SVGA_REG_CAPABILITIES` (index 17), `SVGA_REG_CAP2`
  (index 59, present when capability bit 31 `SVGA_CAP_CAP2_REGISTER` is set), the FIFO capability word (SVGA II), and the 3D
  device capabilities read one by one through `SVGA_REG_DEV_CAP` (index 52). See section 5 and
  [Svga.Registers.md](Svga.Registers.md).
- 3D generations: without `SVGA_CAP_GBOBJECTS` the 3D device is the "legacy" Direct3D 9-style device whose objects live in host
  memory. With `SVGA_CAP_GBOBJECTS` objects are guest-backed (MOBs, OTables). With `SVGA_CAP_DX` plus devcap
  `SVGA3D_DEVCAP_DXCONTEXT` (index 95) the device accepts DX10 (shader model 4.0) contexts; `SVGA_CAP2_DX2` plus devcap
  `SVGA3D_DEVCAP_SM41` (244) adds SM 4.1; `SVGA_CAP2_DX3` plus devcap `SVGA3D_DEVCAP_SM5` (258) adds SM 5.0; devcap
  `SVGA3D_DEVCAP_GL43` (261) marks the OpenGL 4.3 feature level (compute, UAVs, indirect draws) (`vmwgfx_drv.c`).
- The legacy 3D hardware version is a `major << 16 | minor` word (`SVGA3D_HWVERSION_WS8_B1` = 0x20001 is the lowest the Linux
  driver accepts; see section 11).

The device is a paravirtual interface: there is no silicon, no firmware, no clocks and no power management. The host renders the
commands with the host GPU through a host graphics API:

- VMware's own description (Dowty and Sugerman, "GPU Virtualization on VMware's Hosted I/O Architecture", section 4, in the SVGA
  developer kit `doc/gpu-wiov.pdf`): the guest's commands are executed asynchronously by a host thread (the "MKS", mouse-keyboard-
  screen) that owns all access to the host GPU through "HostOps" back ends: GDI and X11 for 2D, a VNC server, and 3D back ends for
  both Direct3D and OpenGL, Direct3D being preferred where available. The 2009 `svga_interface.txt` of the same kit says the 3D
  implementation is built on OpenGL. Neither source names Vulkan or Metal; later VMware hosts are not described by any source.
- VirtualBox's independent implementation of the same device (`DevVGA-SVGA3d-dx-dx11.cpp`, `DevVGA-SVGA3d-ogl.cpp`) renders the
  DX commands with Direct3D 11 and the legacy commands with OpenGL or Direct3D 9.
- The SVGA3D legacy command set is an adaptation of Direct3D 9: its render states and shader bytecode follow Direct3D's
  (paper section 4.3; `svga_interface.txt`).

Related documents: [../Virtual/VirtioGpu.md](../Virtual/VirtioGpu.md) describes the other paravirtual GPU the OS supports.

Companion files generated from the device headers:

| File | Content |
|---|---|
| [Svga.Registers.md](Svga.Registers.md) | Index registers, FIFO registers, every capability and flag bit, overlay registers, devcap indices, limits |
| [Svga.Commands.md](Svga.Commands.md) | Every 2D and 3D command id with its body layout, trailing data and the Linux user/kernel policy |
| [Svga.Structures.md](Svga.Structures.md) | Command buffer header, OTable and COTable entries, context backing formats, query results, cursor MOB, signatures |
| [Svga.Enums.md](Svga.Enums.md) | Every enumeration and `#define` constant of the 3D headers (render states, formats, blend modes, view types, ...) |
| [Svga.SurfaceFormats.md](Svga.SurfaceFormats.md) | Per surface format: block size, bytes per block, channel layout, capability index |
| [Svga.ShaderTokens.md](Svga.ShaderTokens.md) | SM 2/3 token stream and VGPU10 token stream encodings |
| [Svga.Uapi.md](Svga.Uapi.md) | The Linux vmwgfx ioctls and their argument layouts |

## 2. Sources

Mesa (commit 3a97c266, 27.0.0-devel), `src/gallium/drivers/svga/`:

- `include/svga_reg.h`: register indices, capability bits, FIFO registers, 2D commands, command buffer header, cursor MOB, screen
  objects, GMRs, overlay registers.
- `include/svga3d_reg.h`, `include/svga3d_cmd.h`: 3D command ids and bodies.
- `include/svga3d_types.h`: surface formats, surface flags, OTable/COTable/MOB formats, query types, render and texture states.
- `include/svga3d_dx.h`: DX context MOB format, COTable entries, view descriptors, shader signatures.
- `include/svga3d_devcaps.h`, `include/svga3d_limits.h`: capability indices, hardware versions, limits.
- `include/svga3d_surfacedefs.h`: the surface format description table (block size, bytes per block, channels).
- `include/svga3d_shaderdefs.h`, `include/VGPU10ShaderTokens.h`: shader token formats.
- `include/svga_escape.h`, `include/svga_overlay.h`: escapes and video overlay.
- `svga_cmd.c`, `svga_cmd_vgpu10.c`: how each command is encoded (variable payloads, relocation counts).
- `svga_shader.c`, `svga_tgsi.c`, `svga_tgsi_vgpu10.c`, `svga_dxbc_emit.c`: shader header tokens, signature blob layout, shader
  definition and binding.
- `svga_pipe_query.c`, `svga_screen.c`, `svga_format.c`, `svgadump/svga_dump.c`.
- `src/gallium/winsys/svga/drm/vmw_screen_ioctl.c`, `vmw_query.c`, `vmw_shader.c`: user-side use of the kernel interface.

Linux (commit 21eda3ea, 7.4-rc7):

- `drivers/gpu/drm/vmwgfx/vmwgfx_drv.c`, `vmwgfx_drv.h`, `vmwgfx_reg.h`: PCI resources, version negotiation, capability reading,
  bring-up and teardown order, register access helpers, object counts.
- `vmwgfx_cmd.c`: FIFO setup, reservation and commit, sync/ping, fences on the FIFO, 3D support test.
- `vmwgfx_cmdbuf.c`: command buffer submission, device-context commands, error recovery, preemption.
- `vmwgfx_irq.c`, `vmwgfx_fence.c`: interrupt handling, fence wrap rules, IRQ mask management.
- `vmwgfx_gmr.c`, `vmwgfx_gmrid_manager.c`, `vmwgfx_mob.c`: GMR2, MOB page tables, OTables.
- `vmwgfx_context.c`, `vmwgfx_cotable.c`, `vmwgfx_shader.c`, `vmwgfx_streamoutput.c`, `vmwgfx_so.c`, `vmwgfx_surface.c`,
  `vmw_surface_cache.h`: object lifetimes, backing sizes, surface layout rules.
- `vmwgfx_kms.c`, `vmwgfx_ldu.c`, `vmwgfx_scrn.c`, `vmwgfx_stdu.c`, `vmwgfx_cursor_plane.c`, `vmwgfx_overlay.c`: the three
  display back ends, cursor, video overlay.
- `vmwgfx_devcaps.c`, `vmwgfx_ioctl.c`, `vmwgfx_execbuf.c`, `vmwgfx_bo.c`: capability export, getparam, command validation table.
- `vmwgfx_msg.c`, `vmwgfx_msg_x86.h`, `vmwgfx_msg_arm64.h`, `arch/x86/include/asm/vmware.h`, `arch/x86/kernel/cpu/vmware.c`: the
  hypervisor backdoor and RPC channel.
- `drivers/gpu/drm/vmwgfx/device_include/*.h`: the Linux copy of the device headers (compared with Mesa's; see section 16).
- `include/uapi/drm/vmwgfx_drm.h`: the kernel-to-user interface.

Other sources (cloned under `reference/`; they may disagree with mainline, and every fact taken from them is marked with its source
where it is used):

- **VMware 2021 device headers with comments** (VirtualBox tree, `github.com/mirror/vbox`, commit of 2024-09-17,
  `src/VBox/Devices/Graphics/vmsvga_include/`): `svga_reg.h` (copyright 1998-2021), `svga3d_cmd.h`, `svga3d_dx.h`,
  `svga3d_types.h`, `svga3d_devcaps.h`, `svga3d_limits.h`, `svga_overlay.h`. These are the same definitions as Mesa's and
  Linux's copies (which have the comments stripped) at an earlier revision: their CAP2 bits stop at 0x400 (`DX3`), registers stop
  at 83 (`DIRTY_TRACKING`; 70..74 are `RESERVED1..5` and there is no register 84), the IRQ flags stop at bit 4 (`IRQFLAG_MAX` =
  1 << 5), and there are no MOB-fence-with-flags or cursor ALPHA3D definitions. Cited as "VMware `svga_reg.h` (2021)".
- **VMware 2015 device headers with comments** (Mesa's older tree, `mesa-amber`, `src/gallium/drivers/svga/include/svga_reg.h`).
  Cited as "VMware `svga_reg.h` (2015)".
- **VMware SVGA developer kit** (`github.com/prepare/vmware-svga`, commit eea7ddc of 2012-08-24): `doc/svga_interface.txt` (Revision 3,
  2009-04-12), `doc/gpu-wiov.pdf` (the paper cited above), `lib/vmware/svga_reg.h`, `svga3d_reg.h`, `svga_overlay.h` (2009, with
  comments), and the reference driver `lib/refdriver/svga.c`, `svga3d.c` with its example programs. Cited as "SVGA SDK".
- **VirtualBox VMSVGA device** (same VirtualBox commit, `src/VBox/Devices/Graphics/DevVGA-SVGA.cpp`, `DevVGA-SVGA-cmd.cpp`,
  `DevVGA-SVGA3d*.cpp`): an independent implementation of the device by Oracle, not by VMware. Where it differs from the VMware
  headers it says what VirtualBox does, not what a VMware host does. Cited as "VirtualBox".
- **QEMU `vmware-svga`** (`gitlab.com/qemu-project/qemu`, commit 7126e448, `hw/display/vmware_vga.c`): the device QEMU's
  `-vga vmware` emulates (section 16).
- **open-vm-tools** (`github.com/vmware/open-vm-tools`, commit ec3aeb7, `open-vm-tools/lib/include/backdoor_def.h`, `lib/backdoor/`): the backdoor
  command numbers and the arm64 backdoor encoding.

## 3. Hardware overview

The guest sees these parts:

- **Register file**: up to 85 index registers (0..84), a 256-entry palette (index 1024..1791) and scratch registers after it. On
  SVGA II they sit behind an I/O index/value port pair; on SVGA3 they are an MMIO array.
- **VRAM**: a memory BAR the guest can read and write. Used as the legacy framebuffer, as screen-object backing store, and as
  "GMR framebuffer" memory. Its usable size is `SVGA_REG_VRAM_SIZE` (the BAR may be larger).
- **FIFO memory** (SVGA II only): a second memory BAR whose first words are FIFO registers and the rest a ring of commands the
  guest writes and the device consumes.
- **Command buffer engine** (`SVGA_CAP_COMMAND_BUFFERS`): the guest builds commands in its own memory, prefixes them with a 64-byte
  `SVGACBHeader`, and writes the header's physical address to `SVGA_REG_COMMAND_HIGH/LOW`. The device completes buffers in order
  per context and writes their status back into the header. Two submission contexts (0 and, with `SVGA_CAP_HP_CMD_QUEUE`, a
  high-priority context 1) plus a synchronous device context (0x3F).
- **Guest memory regions**: the device reads and writes guest RAM only through objects the guest registers:
  - GMRs (Guest Memory Regions, `SVGA_CAP_GMR` or `SVGA_CAP_GMR2`): numbered page lists used by legacy 2D/3D DMA.
  - MOBs (Memory OBjects, `SVGA_CAP_GBOBJECTS`): numbered page lists described by page tables of depth 0 to 2; every guest-backed
    object (surface, context, shader, screen target, cursor, query buffer, OTable, COTable) lives in a MOB.
- **Object tables (OTables)**: guest memory areas the device uses to hold its own per-object state for MOBs, surfaces, contexts,
  shaders, screen targets and DX contexts. The guest allocates them, the device owns their content.
- **3D engine**: contexts that consume Direct3D 9-style (legacy and guest-backed) or Direct3D 10/11-style (DX) commands; surfaces
  (textures, buffers, render targets) in formats listed in [Svga.SurfaceFormats.md](Svga.SurfaceFormats.md); shaders in two
  bytecode formats ([Svga.ShaderTokens.md](Svga.ShaderTokens.md)).
- **Display**: three generations of scan-out model:
  - Legacy framebuffer in VRAM (`SVGA_REG_WIDTH/HEIGHT/BITS_PER_PIXEL`) with optional multi-display topology registers.
  - Screen objects (`SVGA_CAP_SCREEN_OBJECT_2`): up to 8 screens placed in a global desktop, each backed by VRAM, updated with blits.
  - Screen targets (with guest-backed objects): each screen scans out a 3D surface.
- **Cursor**: a hardware cursor defined by a 2D command or by a MOB, positioned through registers or FIFO registers.
- **Video overlay** (SVGA II): up to 32 overlay streams configured through FIFO escape commands (YV12, YUY2, UYVY).
- **Interrupts**: one status word with flags for fence, FIFO progress, command-buffer completion and errors; on PCI as INTx, MSI
  or MSI-X (Linux requests 1 to 6 vectors and handles them all the same way).
- **Hypervisor backdoor**: not part of the PCI device, but the Linux driver uses the VMware backdoor (I/O port 0x5658,
  `vmcall`/`vmmcall`, or an arm64 trapping instruction) to log messages and query host settings (section 13).

## 4. Bus resources

### PCI BARs

| Device | BAR | Type | Use |
|---|---|---|---|
| SVGA II (0405) | BAR0 | I/O ports | Register index port (+0), value port (+1), BIOS port (+2), IRQ status port (+8) |
| SVGA II (0405) | BAR1 | Memory | VRAM |
| SVGA II (0405) | BAR2 | Memory | FIFO memory (registers then command ring) |
| SVGA3 (0406) | BAR0 | Memory | Register MMIO: register *n* at byte offset 4 *n* |
| SVGA3 (0406) | BAR2 | Memory | VRAM |

Notes (`vmwgfx_drv.c`):

- Enable bus mastering before use: the device reads command buffers, GMR/MOB pages and page tables from guest memory by DMA.
- The PCI size of the VRAM BAR is at least the real VRAM size; take the exact size from `SVGA_REG_VRAM_SIZE`.
- The FIFO size is `SVGA_REG_MEM_SIZE`. Linux maps the whole FIFO BAR cacheable (write-back), not uncached, and maps the SVGA3
  register BAR as ordinary uncached MMIO. The FIFO is ordinary memory that the host reads while the guest writes it: the SVGA SDK
  reference driver (`lib/refdriver/svga.c`) and `svga_interface.txt` access it with plain loads and stores and no cache
  maintenance, and the device reads guest RAM (command buffers, GMR and MOB pages) by "DMA" that is really a host memory access,
  so on x86 no cache flushes are needed. On arm64 no source states the coherence rule: Linux allocates command buffers with the
  DMA-coherent allocator there, which is correct whatever the rule is, and a driver should do the same (see "Needs a hardware
  test" in section 19).
- DMA addressing: Linux sets a 64-bit DMA mask, and 44 bits on 32-bit kernels or when its `restrict_dma_mask` module option is set.
  MOB page tables hold 64-bit page numbers (`PT64` formats) on 64-bit guests and 32-bit ones (`PT` formats) on 32-bit guests; GMR2
  remaps likewise use `PPN64` or `PPN32`. Linux computes page numbers as DMA address >> kernel page shift, which is 12 (4 KiB) on
  x86; what the device expects with larger guest pages is an open gap (section 19).

### Interrupts

- One PCI function interrupt. Linux allocates between 1 and `VMWGFX_MAX_NUM_IRQS` = 6 vectors (MSI-X, MSI or INTx) and installs the
  same handler, as a shared interrupt, on each. The device only raises interrupts when `SVGA_CAP_IRQMASK` is set and the flag is
  enabled in `SVGA_REG_IRQMASK`. Linux ties the vector count to the flag count: it asserts at build time that
  `SVGA_IRQFLAG_MAX` (1 << 6 in its header) equals 1 << `VMWGFX_MAX_NUM_IRQS`, which suggests one vector per flag bit, but it reads
  and acknowledges the full status word in every vector's handler, so the mapping does not matter to it. No VMware source
  describes which flag raises which MSI-X vector (open gap, section 19). The VMware 2021 header's `IRQFLAG_MAX` is 1 << 5 (five
  flags), Linux's 1 << 6 and Mesa's 1 << 7, so the flag count, and with it Linux's vector count, grew over time. VirtualBox's
  implementation raises every flag on its single interrupt line (INTx or one MSI vector). A driver that installs the same handler on
  every vector and reads the full status word, as Linux does, is correct whatever the mapping.
- The SVGA SDK reference driver (`svga.c`) uses the legacy interrupt line from PCI configuration space and, after enabling the
  device, checks the interrupt path once: mask = `ANY_FENCE`, clear the status, insert a fence, `SYNC` and poll `BUSY` until 0,
  mask = 0, then require that the `ANY_FENCE` bit was seen. Interrupts exist from Workstation 6.5 virtual hardware on
  (`svga_interface.txt`); older virtual machines have no interrupt and no `SVGA_CAP_IRQMASK`.

### Clocks, resets, regulators, power domains

None. The device has no reset register; returning it to VGA mode is done by writing `SVGA_REG_ENABLE` (section 15).

## 5. Register reference

The full table with all 85 index registers, the 24 FIFO registers and every bit value is in [Svga.Registers.md](Svga.Registers.md).
This section groups them by function and gives the fields that need more than one line.

### 5.1 Index registers by function

| Function | Registers (index) |
|---|---|
| Identification and capabilities | ID (0), CAPABILITIES (17), CAP2 (59), DEVEL_CAP (60), DEV_CAP (52), FIFO_CAPS (68, SVGA3) |
| Enable and FIFO control | ENABLE (1), CONFIG_DONE (20), SYNC (21), BUSY (22), MEM_START (18), MEM_SIZE (19), MEM_REGS (30), TRACES (45) |
| Legacy framebuffer | WIDTH (2), HEIGHT (3), MAX_WIDTH (4), MAX_HEIGHT (5), DEPTH (6), BITS_PER_PIXEL (7), PSEUDOCOLOR (8), RED/GREEN/BLUE_MASK (9..11), BYTES_PER_LINE (12), FB_START (13), FB_OFFSET (14), VRAM_SIZE (15), FB_SIZE (16), PITCHLOCK (32), HOST_BITS_PER_PIXEL (28) |
| Multi-display topology | NUM_DISPLAYS (31), NUM_GUEST_DISPLAYS (34), DISPLAY_ID (35), DISPLAY_IS_PRIMARY (36), DISPLAY_POSITION_X/Y (37, 38), DISPLAY_WIDTH/HEIGHT (39, 40) |
| Memory limits | GMR_ID (41), GMR_DESCRIPTOR (42), GMR_MAX_IDS (43), GMR_MAX_DESCRIPTOR_LENGTH (44), GMRS_MAX_PAGES (46), MEMORY_SIZE (47), MAX_PRIMARY_MEM (50), SUGGESTED_GBOBJECT_MEM_SIZE_KB (51), MOB_MAX_SIZE (57), GBOBJECT_MEM_SIZE_KB (76) |
| Command buffers | COMMAND_LOW (48), COMMAND_HIGH (49), CMD_PREPEND_LOW/HIGH (53, 54) |
| Screen targets | SCREENTARGET_MAX_WIDTH (55), SCREENTARGET_MAX_HEIGHT (56), BLANK_SCREEN_TARGETS (58) |
| Interrupts and fences | IRQMASK (33), IRQ_STATUS (82, SVGA3), FENCE (69, SVGA3), FENCE_GOAL (84) |
| Cursor | DEAD (24, formerly the cursor id), CURSOR_X/Y/ON (25..27), CURSOR_MOBID (65), CURSOR_MAX_BYTE_SIZE (66), CURSOR_MAX_DIMENSION (67), CURSOR4_ON/X/Y/SCREEN_ID/SUBMIT (70..74) |
| Driver identification | GUEST_ID (23), GUEST_DRIVER_ID (61), GUEST_DRIVER_VERSION1..3 (62..64) |
| Miscellaneous | SCRATCH_SIZE (29), SCREENDMA (75), REGS_START_HIGH32/LOW32 (77, 78), FB_START_HIGH32/LOW32 (79, 80), MSHINT (81), DIRTY_TRACKING (83) |

The palette: register `1024 + 3 i + c` holds colour component *c* (0 red, 1 green, 2 blue) of palette entry *i* (0..255),
8 bits in the low byte. The scratch area starts at 1024 + 768 = 1792 and has `SVGA_REG_SCRATCH_SIZE` registers.

### 5.2 Fields

`SVGA_REG_ENABLE` (1):

| Bit | Name | Meaning |
|---|---|---|
| 0 | ENABLE | 1: the SVGA device owns the display; 0: VGA compatibility mode |
| 1 | HIDE | 1: SVGA stays enabled (FIFO and 3D keep working) but the host shows the VGA/legacy console. Linux writes ENABLE\|HIDE (3) at load and whenever it stops using VRAM for scan-out, and ENABLE (1) when it starts using it |

`SVGA_REG_COMMAND_LOW` (48): bits 31..6 are bits 31..6 of the physical address of a 64-byte-aligned `SVGACBHeader`; bits 5..0 are
the submission context (`SVGA_CB_CONTEXT_0` = 0, `SVGA_CB_CONTEXT_1` = 1, `SVGA_CB_CONTEXT_DEVICE` = 0x3F). The write of this
register submits; `SVGA_REG_COMMAND_HIGH` (49) must hold address bits 63..32 before it.

`SVGA_REG_DEV_CAP` (52): write a capability index (0..`SVGA3D_DEVCAP_MAX`-1 = 0..261), then read the 32-bit value from the same
register. Linux reads this register only on devices with `SVGA_CAP_GBOBJECTS`; older 3D devices report their capabilities in the
FIFO instead (section 7.4). Index list in [Svga.Registers.md](Svga.Registers.md) section 6. Three entries are IEEE floats:
`MAX_POINT_SIZE` (17), `MAX_LINE_WIDTH` and `MAX_AA_LINE_WIDTH` (Mesa `svga_screen.c`).

`SVGA_REG_GUEST_DRIVER_ID` (61): `SVGA_REG_GUEST_DRIVER_ID_LINUX` = 2 (other values in Svga.Registers.md),
`SVGA_REG_GUEST_DRIVER_ID_SUBMIT` = 0xFFFFFFFF. Protocol (VMware `svga_reg.h` (2021)): write the driver id (UNKNOWN 0, WDDM 1,
LINUX 2), then `GUEST_DRIVER_VERSION1..3`, then `SUBMIT`. The versions should only ever increase between releases so the host can
compare ranges. The device is not meant to change behaviour because of the id; it exists so the host can work around bugs in
known driver versions. Available with `SVGA_CAP2_DX2`.

`SVGA_REG_FB_OFFSET` (14), read-only: the byte offset from the start of VRAM at which the device shows the legacy framebuffer.
`svga_interface.txt` (sections "Mode switching") says the device chooses it: read it, together with `BYTES_PER_LINE`, `DEPTH`,
`PSEUDOCOLOR` and the colour masks, after every mode set, because `FB_OFFSET` and `BYTES_PER_LINE` may change after a `WIDTH` or
`HEIGHT` write. The guest draws at VRAM + `FB_OFFSET`. QEMU and VirtualBox always return 0, and Linux, which never reads it,
draws at offset 0; a driver that honours the register works on all of them.

Guest memory region version 1, `SVGA_REG_GMR_ID` (41) and `SVGA_REG_GMR_DESCRIPTOR` (42), with `SVGA_CAP_GMR` (VMware
`svga_reg.h` (2021) and (2015); VirtualBox implements it the same way):

1. Write `GMR_ID` = the GMR id (below `SVGA_REG_GMR_MAX_IDS`). The write has no other effect.
2. Write `GMR_DESCRIPTOR` = the page number of the first descriptor page (write-only). The device reads the whole descriptor
   chain synchronously during this write, so the guest may free the descriptor pages as soon as the write returns.
3. A descriptor page is an array of `SVGAGuestMemDescriptor` {uint32 ppn; uint32 numPages}:
   - ppn != 0, numPages != 0: append pages ppn .. ppn + numPages - 1 to the GMR;
   - ppn != 0, numPages = 0: continue with the descriptor page whose page number is ppn (the device never runs from one descriptor
     page into the next by itself, so the last slot of a full page must be such a link);
   - ppn = 0, numPages = 0: end of the list.
4. The total number of descriptors read for one GMR may not exceed `SVGA_REG_GMR_MAX_DESCRIPTOR_LENGTH`. A single descriptor page
   describes at least 2 MiB of memory.
5. Writing `GMR_DESCRIPTOR` = 0 deletes the GMR. Deleting or redefining a GMR synchronously invalidates every guest pointer into it;
   the region is usable by any FIFO command as soon as the write returns.

Version-1 GMRs use 32-bit page numbers, so they reach only the first 16 TiB of guest memory, and the descriptor walk is
synchronous; `SVGA_CAP_GMR2` (9.2) replaced them with commands. Linux uses only GMR2.

`SVGA_REG_MSHINT` (81), with `SVGA_CAP2_MSHINT` (VMware `svga_reg.h` (2021)): a hint from the host about which multisample quality
it prefers. Values: `DISABLED` 0 (the guest may use only `SVGA3D_MS_QUALITY_FULL`), `FULL` 1, `RESOLVED` 2. The value may change
while the VM runs. A guest may ignore it and use either quality level.

`SVGA_REG_DIRTY_TRACKING` (83) (VMware `svga_reg.h` (2021); Mesa's CAP2 bit `DIRTY_TRACKING_REG` 0x80000): values `PER_IMAGE` 0,
`PER_SURFACE` 1. No source says more than the two names (open gap, section 19).

`SVGA_REG_SCREENDMA` (75), with `SVGA_CAP2_SCREENDMA_REG`: values `UNDEFINED` 0, `NOT_PRESENT` 1, `PRESENT` 2 (VMware
`svga_reg.h` (2021)). It reports whether the `SCREEN_DMA` and `GB_SCREEN_DMA` commands (11.2) are available. VirtualBox reads 0.

`SVGA_REG_GBOBJECT_MEM_SIZE_KB` (76), with `SVGA_CAP2_GB_MEMSIZE_2`: the most guest-backed object memory, in KiB, the device can
keep resident at a time. A driver should keep its working set below it for best performance; the value is in KiB because the byte
count may not fit 32 bits, so convert it in 64-bit arithmetic. Register 51 (`SUGGESTED_GBOBJECT_MEM_SIZE_KB`) is its older form
(VMware `svga_reg.h` (2021)). This is a performance limit, not a hard one (9.3).

`SVGA_REG_REGS_START_HIGH32/LOW32` (77, 78) and `SVGA_REG_FB_START_HIGH32/LOW32` (79, 80), read-only: the 64-bit physical addresses
of the SVGA3 register BAR and VRAM BAR (VMware `svga_reg.h` (2021)). A driver takes the addresses from PCI configuration space as
for any device; the registers only repeat them.

Cursor ON values (`SVGA_REG_CURSOR_ON`, `SVGA_REG_CURSOR4_ON`, `SVGA_FIFO_CURSOR_ON`): 0 hide, 1 show, 2 remove from the
framebuffer (for a guest that reads the framebuffer), 3 restore to the framebuffer.

### 5.3 Capability bits used by a driver

`SVGA_REG_CAPABILITIES`:

| Bit | Value | Name | What it enables |
|---|---|---|---|
| 1 | 0x2 | RECT_COPY | 2D `SVGA_CMD_RECT_COPY` |
| 5..7 | 0x20..0x80 | CURSOR, CURSOR_BYPASS, CURSOR_BYPASS_2 | legacy cursor commands and position registers |
| 8 | 0x100 | 8BIT_EMULATION | `SVGA_REG_BITS_PER_PIXEL` is writable |
| 9 | 0x200 | ALPHA_CURSOR | `SVGA_CMD_DEFINE_ALPHA_CURSOR` |
| 14 | 0x4000 | 3D | legacy 3D commands |
| 15 | 0x8000 | EXTENDED_FIFO | FIFO registers beyond the first 4 (`SVGA_REG_MEM_REGS` of them) |
| 16 | 0x10000 | MULTIMON | legacy multi-monitor (8 legacy display units in Linux) |
| 17 | 0x20000 | PITCHLOCK | `SVGA_REG_PITCHLOCK` |
| 18 | 0x40000 | IRQMASK | interrupts and `SVGA_REG_IRQMASK` |
| 19 | 0x80000 | DISPLAY_TOPOLOGY | the topology registers 34..40 |
| 20 | 0x100000 | GMR | version-1 GMRs |
| 21 | 0x200000 | TRACES | `SVGA_REG_TRACES` |
| 22 | 0x400000 | GMR2 | `SVGA_CMD_DEFINE_GMR2`/`REMAP_GMR2`, `GMRS_MAX_PAGES`, `MEMORY_SIZE` |
| 23 | 0x800000 | SCREEN_OBJECT_2 | screen objects with VRAM backing store |
| 24 | 0x1000000 | COMMAND_BUFFERS | command buffer submission |
| 25 | 0x2000000 | DEAD1 | - (old drivers misused it; never reused, VMware `svga_reg.h` (2021)) |
| 26 | 0x4000000 | CMD_BUFFERS_2 | the prepend submission registers `CMD_PREPEND_LOW/HIGH` (53, 54) and the header's `offset` field (10.3); Linux treats either bit 24 or 26 as "commands and fences available" |
| 27 | 0x8000000 | GBOBJECTS | MOBs, OTables, guest-backed surfaces, contexts, shaders, screen targets |
| 28 | 0x10000000 | DX | DX commands and command buffers in a MOB (`SVGA_CB_FLAG_MOB`); DX contexts need devcap DXCONTEXT as well |
| 29 | 0x20000000 | HP_CMD_QUEUE | command buffer context 1, the queue device commands 3..5, and `SCREEN_COPY` (1227) |
| 30 | 0x40000000 | NO_BB_RESTRICTION | screen targets need not fit the bounding box into `MAX_PRIMARY_MEM` |
| 31 | 0x80000000 | CAP2_REGISTER | `SVGA_REG_CAP2` exists |

Capability meanings for bits 26, 28 and 29 come from the comments of VMware `svga_reg.h` (2021). Bit 28 has a history: the VMware
2015 header (`mesa-amber`) names it `SVGA_CAP_CMD_BUFFERS_3`, "command buffers in a MOB", and has no `SVGA_CAP_DX`; the 2021 header
and both mainline copies name it `SVGA_CAP_DX` and describe it as "DX commands, and command buffers in a MOB". The meaning
"command buffers in a MOB" is common to both; mainline Linux follows the newer name and uses MOB command buffers only when bit 28
is set. `NO_BB_RESTRICTION`: the sum of all screens' memory at 32 bpp must still be below `MAX_PRIMARY_MEM`; only the bounding-box
limit is lifted, and every coordinate of the topology must still be below `SVGA_SCREEN_ROOT_LIMIT` (VMware `svga_reg.h` (2021)).

The capability words can also be read before the device is set up, through the VMware backdoor command 75
`BDOOR_CMD_GET_SVGA_CAPABILITIES` (open-vm-tools `backdoor_def.h`; VMware `svga_reg.h` (2021)), callable only from CPL 0. Put the
capability type in the high 16 bits of ECX (`DeviceCaps` 0, `FifoCaps` 1, `3dHWVersion` 2, `DeviceCaps2` 3, `DevelCaps` 4,
`DevelRenderer` 5). On success EBX holds the backdoor magic and EAX the value; when the type is not supported EBX is left as it was
and EAX is 0xFFFFFFFF, so preload EBX with a value other than the magic. Linux does not use it.

`SVGA_REG_CAP2`: GROW_OTABLE 0x1, INTRA_SURFACE_COPY 0x2, DX2 0x4, GB_MEMSIZE_2 0x8, SCREENDMA_REG 0x10, OTABLE_PTDEPTH_2 0x20,
NON_MS_TO_MS_STRETCHBLT 0x40, CURSOR_MOB 0x80, MSHINT 0x100, CB_MAX_SIZE_4MB 0x200, DX3 0x400, FRAME_TYPE 0x800, COTABLE_COPY
0x1000, TRACE_FULL_FB 0x2000, EXTRA_REGS 0x4000, LO_STAGING 0x8000, VIDEO_BLT 0x10000, and in Mesa's newer header only:
MOBFMT_16K_PT64 0x20000, MOB_FENCE_WITH_FLAGS 0x40000, DIRTY_TRACKING_REG 0x80000, CURSOR_MOB_ALPHA3D 0x100000. The bits a
driver acts on:

- DX2: SM 4.1 contexts, the driver identification registers, `DEFINE_GB_SURFACE_V3`.
- GB_MEMSIZE_2: read `SVGA_REG_GBOBJECT_MEM_SIZE_KB` instead of `SUGGESTED_GBOBJECT_MEM_SIZE_KB`.
- CURSOR_MOB: cursors are defined through `SVGA_REG_CURSOR_MOBID`.
- CB_MAX_SIZE_4MB: a command buffer may be 4 MiB; otherwise the limit is `SVGA_CB_MAX_SIZE_DEFAULT` = 512 KiB. VMware
  `svga_reg.h` (2021) states the rule for a device without the bit: buffers up to `SVGA_CB_MAX_SIZE` (512 KiB) are guaranteed,
  and a larger one may either be processed or completed with an error. VirtualBox (which does not offer the bit) rejects a buffer
  above 512 KiB with `CB_HEADER_ERROR` and raises `ERROR` | `COMMAND_BUFFER`. Linux sizes its user command buffers up to 4 MiB
  without checking the bit, which is safe only on hosts that set it; a driver should split at 512 KiB when the bit is clear.
- DX3: SM 5.0 contexts, `DEFINE_GB_SURFACE_V4`, multisample patterns, UAVs, compute; also `DX_DEFINE_DEPTHSTENCIL_VIEW_V2`,
  `DX_DEFINE_STREAMOUTPUT_WITH_MOB` and `DX_BIND_STREAMOUTPUT` when 3D is present, and the staging copies
  (`DX_PRED_STAGING_COPY`, `DX_STAGING_COPY`) when SM 4.1 is present too (VMware `svga_reg.h` (2021)).
- GROW_OTABLE: `GROW_OTABLE` and `DX_GROW_COTABLE` (9.4, 10.5). INTRA_SURFACE_COPY: `INTRA_SURFACE_COPY`. DX2 also allows
  `WHOLE_SURFACE_COPY`, `WRITE_ZERO_SURFACE` and `HINT_ZERO_SURFACE`. OTABLE_PTDEPTH_2: OTables may use two-level page tables.
  NON_MS_TO_MS_STRETCHBLT: `SURFACE_STRETCHBLT_NON_MS_TO_MS`. SCREENDMA_REG, MSHINT, CURSOR_MOB: the registers of the same names
  (VMware `svga_reg.h` (2021)).
- EXTRA_REGS: `SVGA_REG_CURSOR4_*`, and the fence-goal interrupt is `SVGA_IRQFLAG_REG_FENCE_GOAL` instead of
  `SVGA_IRQFLAG_FENCE_GOAL` (Linux picks the flag this way; the goal register is described in 10.4).
- CURSOR_MOB without a MOB-capable device: Linux uses cursor MOBs only when guest-backed objects are working.

FIFO capabilities (`SVGA_FIFO_CAPABILITIES`, SVGA II only): FENCE 0x1, ACCELFRONT 0x2, PITCHLOCK 0x4, VIDEO 0x8,
CURSOR_BYPASS_3 0x10, ESCAPE 0x20, RESERVE 0x40, SCREEN_OBJECT 0x80, GMR2 / 3D_HWVERSION_REVISED 0x100 (one bit, two names),
SCREEN_OBJECT_2 0x200, DEAD 0x400.

### 5.4 FIFO registers (SVGA II)

32-bit words at the start of FIFO memory, index *n* at byte 4 *n*: MIN (0), MAX (1), NEXT_CMD (2), STOP (3), CAPABILITIES (4),
FLAGS (5), FENCE (6), 3D_HWVERSION (7), PITCHLOCK (8), CURSOR_ON (9), CURSOR_X (10), CURSOR_Y (11), CURSOR_COUNT (12),
CURSOR_LAST_UPDATED (13), RESERVED (14), CURSOR_SCREEN_ID (15), DEAD (16), 3D_HWVERSION_REVISED (17), 3D_CAPS (32..287),
GUEST_3D_HWVERSION (288), FENCE_GOAL (289), BUSY (290). `SVGA_FIFO_EXTENDED_MANDATORY_REGS` = 288 (0x120): with
`SVGA_CAP_EXTENDED_FIFO` the device guarantees at least that many register words. Meanings are in
[Svga.Registers.md](Svga.Registers.md) section 2. Details from VMware `svga_reg.h` (2015, 2021) and the SVGA SDK:

- The FIFO registers were added in this order: the first four, then up to PITCHLOCK, then 3D_CAPS, the cursor registers and the
  reserved block. A register exists only if FIFO `MIN` > 4 * its index, but the registers between PITCHLOCK and 3D_CAPS cannot be
  detected from `MIN` alone; use the FIFO capability bits for them. At power-on the device places `SVGA_FIFO_NUM_REGS` in
  `SVGA_REG_MEM_REGS`. `MAX` - `MIN` must be at least 10 KiB.
- `FLAGS` (5): bit 0 `SVGA_FIFO_FLAG_ACCELFRONT` (the guest should use front-buffer-only commands such as `FRONT_ROP_FILL`), bit 31
  `RESERVED` for the host's internal use.
- `CURSOR_SCREEN_ID` (15): `SVGA_ID_INVALID` (the default) makes `CURSOR_X/Y` relative to the virtual root; otherwise they are a
  signed offset from that screen's origin. `CURSOR_COUNT` (12) is incremented whenever one of `CURSOR_ON/X/Y` changes (Linux
  increments it after writing them); `CURSOR_LAST_UPDATED` (13) is written by the host with the time it last updated the cursor
  (the unit is not given).
- `DEAD` (16): an arbitrary value the host writes; drivers must not interpret it. It does not report a failed FIFO.
- `3D_HWVERSION_REVISED` (17): replaces `3D_HWVERSION` on hosts that enforce 3D resource limits (FIFO capability 0x100).
- `GUEST_3D_HWVERSION` (288): the 3D protocol version the guest driver speaks. 3D version negotiation (SVGA SDK `svga3d.c`):
  1. Before `CONFIG_DONE`, a driver that supports 3D writes `SVGA3D_HWVERSION_CURRENT` here (only if `SVGA_CAP_EXTENDED_FIFO` and
     the register exists).
  2. When the FIFO is enabled, the host checks the guest version. If it can serve it, it writes its own version to
     `3D_HWVERSION` (or `3D_HWVERSION_REVISED`); otherwise it leaves 0, meaning 3D is disabled.
  3. The guest reads the host version after enabling the FIFO; 0 means no 3D. Linux skips step 1 and accepts any host version
     from `SVGA3D_HWVERSION_WS8_B1` on (7.3).
- `FENCE_GOAL` (289): the fence value for `SVGA_IRQFLAG_FENCE_GOAL` (10.4).
- `BUSY` (290): see 10.2.
- `SVGA_FIFO_RESERVED_UNKNOWN` = 0xFFFFFFFF: the header's "reservation sentinel" for FIFO `RESERVED` (14); by its name it marks a
  reservation of unknown size. Neither the headers nor any driver say when to write it, so a driver writes the exact byte count
  (10.2).

## 6. Access patterns

### 6.1 Register access

SVGA II: every register access is two port operations and must not be interleaved with another CPU's access. Take one lock
around the pair.

1. `out32(BAR0 + 0, index)`
2. `in32(BAR0 + 1)` or `out32(BAR0 + 1, value)`

SVGA3: a plain 32-bit MMIO load or store at `BAR0 + 4 * index`. No lock is needed for single registers, but sequences that select
then access (DEV_CAP, DISPLAY_ID then DISPLAY_*, CURSOR4_* then SUBMIT) still need mutual exclusion.

IRQ status: SVGA II reads and writes the 32-bit I/O port `BAR0 + 8`; SVGA3 uses register `SVGA_REG_IRQ_STATUS` (82).

Fence value: SVGA II reads FIFO register `SVGA_FIFO_FENCE` (6); SVGA3 reads `SVGA_REG_FENCE` (69).

### 6.2 FIFO memory access (SVGA II)

The FIFO registers are ordinary memory shared with the host. Order matters: put a full barrier between writing command bytes and
publishing `NEXT_CMD`, and between writing `MIN`/`MAX` and `CONFIG_DONE`. `SVGA_FIFO_BUSY` is updated with an atomic
compare-and-exchange (section 10.2).

### 6.3 Device capability reads

`SVGA_REG_DEV_CAP` is a select-then-read register: write the index, read the value, under one lock.

## 7. Initialization

The steps follow the order of the Linux driver (`vmwgfx_drv.c` `vmw_driver_load`, `vmw_request_device`; `vmwgfx_cmd.c`,
`vmwgfx_cmdbuf.c`, `vmwgfx_mob.c`). Steps 1 to 13 only read the device and build guest-side state; the device is switched on in
step 14.

### 7.1 Probe

1. Enable PCI memory/I/O decoding and bus mastering. Map the BARs of section 4 (SVGA II: I/O BAR0, VRAM BAR1, FIFO BAR2 mapped
   write-back; SVGA3: register BAR0 uncached, VRAM BAR2).
2. Write `SVGA_REG_ID` = `SVGA_ID_3` (SVGA3) or `SVGA_ID_2` (SVGA II); read `SVGA_REG_ID` back. Fail unless it is `SVGA_ID_2` or
   `SVGA_ID_3` (on SVGA3, unless it is `SVGA_ID_3`).
3. Read `SVGA_REG_CAPABILITIES`. If bit 31 is set, read `SVGA_REG_CAP2`, else treat CAP2 as 0.
4. Read `SVGA_REG_VRAM_SIZE`, `SVGA_REG_MEM_SIZE` (FIFO size; meaningful on SVGA II), `SVGA_REG_MAX_WIDTH` and
   `SVGA_REG_MAX_HEIGHT`. Initial mode: width = max(`SVGA_REG_WIDTH`, 1280), height = max(`SVGA_REG_HEIGHT`, 800); if either then
   exceeds the maximum, use 1280x800.
5. If `SVGA_CAP_GMR2`: read `SVGA_REG_GMR_MAX_IDS`, `SVGA_REG_GMRS_MAX_PAGES` and `SVGA_REG_MEMORY_SIZE`; the memory available for
   GMRs is `MEMORY_SIZE - VRAM_SIZE`. Without GMR2 Linux assumes 512 MiB.
6. If `SVGA_CAP_GBOBJECTS`:
   - memory for MOBs: `SVGA_REG_GBOBJECT_MEM_SIZE_KB` if `SVGA_CAP2_GB_MEMSIZE_2`, else `SVGA_REG_SUGGESTED_GBOBJECT_MEM_SIZE_KB`;
     in KiB, so the page budget is value * 1024 / page size;
   - `SVGA_REG_MAX_PRIMARY_MEM` (scan-out budget), `SVGA_REG_MOB_MAX_SIZE`, `SVGA_REG_SCREENTARGET_MAX_WIDTH/HEIGHT`;
   - devcaps `SVGA3D_DEVCAP_MAX_TEXTURE_WIDTH` (19) and `MAX_TEXTURE_HEIGHT` (20) through `SVGA_REG_DEV_CAP`.
   Without GBOBJECTS: `MAX_PRIMARY_MEM` = VRAM size, texture limit 8192x8192.
7. Set the DMA mask (section 4).
8. Pitchlock is mandatory for Linux: the device is refused unless `SVGA_CAP_DISPLAY_TOPOLOGY`, `SVGA_CAP_PITCHLOCK`, or
   (`SVGA_CAP_EXTENDED_FIFO` and `SVGA_FIFO_CAP_PITCHLOCK` in FIFO word 4) is present. Linux reads FIFO word 4 here, before the
   FIFO is configured in step 14, relying on the device to publish its FIFO capabilities before `CONFIG_DONE`. On SVGA3, which
   has no FIFO, the device must offer one of the two register capabilities.
9. If `SVGA_CAP_IRQMASK`: allocate 1 to 6 interrupt vectors, read the IRQ status and write the same value back (clears stale bits),
   then install the handler on every vector. `SVGA_REG_IRQMASK` stays 0; flags are enabled only as they are needed (section 14).
10. If `SVGA_CAP_GBOBJECTS`: read all devcaps (for *i* in 0..261 write `SVGA_REG_DEV_CAP` = *i* and read the value). Without it
    the 3D capabilities are in the FIFO (7.4).
11. Decide which guest memory objects are usable: GMRs if `SVGA_CAP_GMR` or `SVGA_CAP_GMR2`; MOBs if `SVGA_CAP_GBOBJECTS` (and
    DMA works).
12. Compute the shader model (only when MOBs are usable): SM 4.0 if `SVGA_CAP_DX` and devcap `DXCONTEXT` (95) != 0; SM 4.1 if also
    `SVGA_CAP2_DX2` and devcap `SM41` (244) != 0; SM 5.0 if also `SVGA_CAP2_DX3` and devcap `SM5` (258) != 0; GL 4.3 level if
    also devcap `GL43` (261) != 0.
13. Pick the display back end (section 12): screen targets if MOBs are usable, else screen objects if GMRs are usable and
    `SVGA_CAP_SCREEN_OBJECT_2` is set, else the legacy display unit.
14. Device enable:
    1. Save `SVGA_REG_ENABLE`, `SVGA_REG_CONFIG_DONE` and `SVGA_REG_TRACES` (restored at shutdown).
    2. Write `SVGA_REG_ENABLE` = 3 (ENABLE | HIDE).
    3. Write `SVGA_REG_TRACES` = 1 if the driver will have no command path at all and `SVGA_CAP_TRACES` is set, else 0. "No
       command path" means: SVGA II without FIFO memory and without `SVGA_CAP_COMMAND_BUFFERS`/`CMD_BUFFERS_2`; SVGA3 without
       (`COMMAND_BUFFERS` or `CMD_BUFFERS_2`) and `GBOBJECTS`.
    4. SVGA II FIFO set-up: `min` = 4 * `SVGA_REG_MEM_REGS` if `SVGA_CAP_EXTENDED_FIFO`, else 16; raise it to at least one page
       (4096). Write FIFO `MIN` = min, FIFO `MAX` = `SVGA_REG_MEM_SIZE`; write barrier; FIFO `NEXT_CMD` = min, `STOP` = min,
       `BUSY` = 0; full barrier; `SVGA_REG_CONFIG_DONE` = 1. Read FIFO `MAX`, `MIN` and `CAPABILITIES` back; fail if MIN >= MAX.
       On SVGA3 (no FIFO memory) this step is only `SVGA_REG_CONFIG_DONE` = 1. On SVGA II Linux always sets the FIFO up, even when
       it then submits everything through command buffers.
    5. Read the current fence (`SVGA_FIFO_FENCE` or `SVGA_REG_FENCE`) and start the software fence counter at that value.
15. Command buffers, if `SVGA_CAP_COMMAND_BUFFERS` (Linux does not use them with only `CMD_BUFFERS_2`):
    1. Use context 0, and context 1 as well if `SVGA_CAP_HP_CMD_QUEUE`.
    2. Enable `SVGA_IRQFLAG_ERROR` in `SVGA_REG_IRQMASK`.
    3. Send the device command `SVGA_DC_CMD_START_STOP_CONTEXT` {enable = 1, context = 0} on the device context (section 10.3),
       using a small buffer whose commands follow the header in the same allocation. This one command starts both context 0 and
       context 1; its `context` field must be 0 (VMware `svga_reg.h` (2021)), so context 1 needs no start of its own. If this
       fails, Linux runs without command buffers and without DX.
    Until step 17 only such small buffers (up to 960 bytes of commands) are used.
16. Guest-backed objects (if MOBs are usable): set up the OTables (section 9.4) with `SET_OTABLE_BASE64`.
17. Allocate the large command-buffer pool: Linux uses 256 pages (1 MiB) of DMA-coherent memory; if that fails and the device has
    `SVGA_CAP_DX` and MOBs, it uses a pinned MOB instead and sets `SVGA_CB_FLAG_MOB` in the headers. If neither works, Linux
    stops using command buffers altogether and falls back to the FIFO.
18. Allocate a one-page "dummy query" buffer holding an `SVGA3dQueryResult` {totalSize = 12, state = PENDING (0), result32 = 0xFF};
    it gives the device somewhere to write when a context with an outstanding query is destroyed (Linux emits a
    `WAIT_FOR_GB_QUERY`/`WAIT_FOR_QUERY` of type occlusion against it).
19. If `SVGA_CAP2_DX2`, identify the driver: `GUEST_DRIVER_ID` = 2 (Linux), `GUEST_DRIVER_VERSION1` = kernel version
    (major << 24 | minor << 16 | sublevel), `VERSION2` = driver version (2 << 24 | 21 << 16 | 0 for vmwgfx 2.21.0), `VERSION3` = 0,
    then `GUEST_DRIVER_ID` = 0xFFFFFFFF (submit).
20. Write `SVGA_REG_ENABLE` = 1 (drop HIDE). Linux does this at the end of load and again when a display unit starts scanning out
    of VRAM.

### 7.2 Shutdown

Linux unload order (`vmw_driver_unload`, `vmw_release_device_early/late`, `vmw_device_fini`, `vmw_irq_uninstall`):

1. Write `SVGA_REG_ENABLE` = ENABLE | HIDE (stop using VRAM for scan-out).
2. Release the large command-buffer pool, evict and destroy every MOB, and take down the OTables (section 9.4).
3. Stop fence processing. Wait until all command buffers have completed (Linux: up to 10 s), then stop the command buffer context
   (`START_STOP_CONTEXT` {enable = 0, context = 0}) and remove `SVGA_IRQFLAG_ERROR` from the mask.
4. Write `SVGA_REG_SYNC` = 1 and poll until `SVGA_REG_BUSY` reads 0 (Linux polls without a timeout).
5. Read the fence once more, then restore the saved `SVGA_REG_CONFIG_DONE`, `SVGA_REG_ENABLE` and `SVGA_REG_TRACES` (in that
   order). Writing `SVGA_REG_ENABLE` = 0 returns the display to VGA.
6. Write `SVGA_REG_IRQMASK` = 0, read the IRQ status and write it back, and free the vectors.

### 7.3 3D availability test

- Every 3D device needs `SVGA_CAP_3D`.
- Guest-backed device (`SVGA_CAP_GBOBJECTS`): 3D works if MOBs are usable and devcap `SVGA3D_DEVCAP_3D` (0) is non-zero.
- Legacy device: needs `SVGA_CAP_EXTENDED_FIFO`, FIFO `MIN` > 4 * `SVGA_FIFO_3D_HWVERSION` (the register must be inside the
  register area), and the hardware version at `SVGA_FIFO_3D_HWVERSION_REVISED` (if `SVGA_FIFO_CAP_3D_HWVERSION_REVISED`) or
  `SVGA_FIFO_3D_HWVERSION` to be non-zero and at least `SVGA3D_HWVERSION_WS8_B1` (0x20001).
- Linux never offers 3D on the legacy display unit.

### 7.4 3D capabilities of a FIFO-only device

Without `SVGA_CAP_GBOBJECTS`, the devcaps are not read through `SVGA_REG_DEV_CAP`; the device publishes them in FIFO words
`SVGA_FIFO_3D_CAPS` .. `SVGA_FIFO_3D_CAPS_LAST` (32..287, 256 words) as a chain of records (Mesa `vmw_screen_ioctl.c`):

1. A record starts with `SVGA3dFifoCapsRecordHeader` {uint32 length (in 32-bit words, header included); uint32 type}. The chain
   ends at a record whose `length` word is 0; the next record starts `length` words after the current one.
2. Records of type `SVGA3D_FIFO_CAPS_RECORD_DEVCAPS` (0x100) hold (length - 2) / 2 pairs {uint32 devcap index; uint32 value}.
3. Mesa takes the record with the highest type that is between 0 and `SVGA3D_DEVCAP_MAX`, and stores each pair's value at its
   index; indices it does not know are ignored. Devcaps not listed are absent (not zero).

## 8. Firmware

Not applicable: the device is implemented by the hypervisor and loads no firmware.

## 9. Memory management

### 9.1 Guest pointers into VRAM and GMRs

`SVGAGuestPtr` is 8 bytes {gmrId, offset}. `gmrId` = `SVGA_GMR_FRAMEBUFFER` (0xFFFFFFFE) means "VRAM", `offset` a byte offset
in VRAM; `SVGA_GMR_NULL` (0xFFFFFFFF) is no memory. Any other id selects a GMR and `offset` is a byte offset inside it.
`SVGAGuestImage` = {SVGAGuestPtr ptr; uint32 pitch}.

### 9.2 GMR2

GMR ids run from 0 to `SVGA_REG_GMR_MAX_IDS` - 1. The total number of pages in all GMRs may not exceed `SVGA_REG_GMRS_MAX_PAGES`.

Define and populate a GMR (`vmwgfx_gmr.c`):

1. `SVGA_CMD_DEFINE_GMR2` (41) {gmrId, numPages}: create the GMR with `numPages` page slots.
2. One or more `SVGA_CMD_REMAP_GMR2` (42) {gmrId, flags, offsetPages, numPages} followed by the page list:
   - `flags` = `SVGA_REMAP_GMR2_PPN64` (2): `numPages` 64-bit page numbers follow (4 KiB pages: physical address >> 12);
   - `SVGA_REMAP_GMR2_PPN32` (0): 32-bit page numbers;
   - `SVGA_REMAP_GMR2_VIA_GMR` (1): an `SVGAGuestPtr` follows, pointing at the page list inside another GMR;
   - `SVGA_REMAP_GMR2_SINGLE_PPN` (4): one page number follows and is used for all `numPages` slots.
   Linux sends at most (31 * 1024) / entry size page numbers per remap command so the command stays below 32 KiB.
3. Destroy with `SVGA_CMD_DEFINE_GMR2` {gmrId, numPages = 0}.

Version-1 GMRs (`SVGA_REG_GMR_ID` + `SVGA_REG_GMR_DESCRIPTOR`, `SVGA_CAP_GMR`) are defined by a synchronous register write with a
chain of descriptor pages; the procedure is in 5.2. Linux and Mesa use only GMR2; the SVGA SDK reference driver (`gmr.c`) and
VirtualBox implement version 1.

GMR2 details from VMware `svga_reg.h` (2021): a `REMAP_GMR2` with `VIA_GMR` reads its page list from another GMR, and that list
must not lie inside the region being remapped. `SINGLE_PPN` maps every slot of the range to the same page, which a driver can use to
point an unused range at a scratch page. A GMR defined with `DEFINE_GMR2` may be used by any later command in the same stream.

### 9.3 MOBs

A MOB is a byte range of guest memory, made of 4 KiB pages, named by a 32-bit id (Linux ids: below `VMWGFX_NUM_MOB` = 256 + 20000 +
32768 + 8 = 53032, the sum of its context, shader, surface and screen target counts). The pages are described by a page table:

| `ptDepth` value | Name | Meaning |
|---|---|---|
| 0 | `SVGA3D_MOBFMT_PT_0` | 32-bit PPNs: `base` is the only data page |
| 1 | `SVGA3D_MOBFMT_PT_1` | 32-bit PPNs: `base` is a page of 1024 data-page numbers |
| 2 | `SVGA3D_MOBFMT_PT_2` | 32-bit PPNs: `base` is a page of 1024 page-table page numbers |
| 3 | `SVGA3D_MOBFMT_RANGE` | `base` is the first page of a physically contiguous range |
| 4 | `SVGA3D_MOBFMT_PT64_0` | 64-bit PPNs: `base` is the only data page |
| 5 | `SVGA3D_MOBFMT_PT64_1` | 64-bit PPNs: `base` is a page of 512 data-page numbers |
| 6 | `SVGA3D_MOBFMT_PT64_2` | 64-bit PPNs: `base` is a page of 512 page-table page numbers |
| 7 | `SVGA3D_MOBFMT_EMPTY` | same value as `PREDX_MAX`; no source describes it and no driver sends it |
| 0xFFFFFFFF | `SVGA3D_MOBFMT_INVALID` | used to unbind OTables |

The value after `MAX` (`SVGA3D_MOBFMT_HB`, 8) is a format the device uses internally, never sent by a guest and not binary
compatible with the others (VMware `svga3d_types.h` (2021) comment). `SVGA3D_MOBFMT_EMPTY` (7) and the constant
`SVGA3D_MOB_EMPTY_BASE` = 1 next to it carry no comment in any header; by their names they describe a MOB without pages, but neither
Linux, Mesa nor VirtualBox (which rejects every format except `PT*` and `RANGE`) uses them, so a driver does not need them.
`SVGA3D_MOBFMT_RANGE`: `base` is the first page of `sizeInBytes` / 4096 physically contiguous pages, with no page table
(VirtualBox `DevVGA-SVGA3d.cpp` reads it that way; the VMware headers only name it). VirtualBox requires a `PT_0`/`PT64_0` MOB to be
exactly one page, caps a MOB at 128 MiB (its `MOB_MAX_SIZE`), and masks page numbers to 44 bits because it saw garbage in the upper
bits from some Linux guests; a VMware host's handling of those bits is not described.

Building the page table (`vmwgfx_mob.c`). Linux on 64-bit guests always uses the `PT64` formats below; 32-bit guests use the same
algorithm with `PT_0`/`PT_1`/`PT_2`, 4-byte entries and 1024 entries per page. `RANGE` and `EMPTY` are never used by Linux.

1. If the object is one page, use depth `PT64_0` and `base` = its PPN.
2. Otherwise, level 1: write the PPN of every data page, in order, as 8-byte little-endian entries into page-table pages (512 per
   page). If that produced one page, its PPN is `base`, depth `PT64_1`.
3. Otherwise build level 2 the same way over the level-1 pages; the single level-2 page is `base`, depth `PT64_2`. With 4 KiB pages
   a `PT64_2` MOB covers at most 512 * 512 pages = 1 GiB; deeper tables do not exist.
4. Page-table pages needed: start with `size` = pages * 4096; while `size` > 4096: `size` = ceil(`size` / 4096) * 8, add
   ceil(`size` / 4096) pages.

Commands:

- `SVGA_3D_CMD_DEFINE_GB_MOB64` (1135) {mobid, ptDepth, base (PPN of the root, 64-bit), sizeInBytes}. Linux sends this form on
  32-bit guests too, with a `PT_*` depth. `sizeInBytes` is the number of data pages * 4096. Before defining the MOB, Linux waits
  for the page-table pages to be written (it fences their buffer).
- `SVGA_3D_CMD_DESTROY_GB_MOB` (1094) {mobid}.
- `DEFINE_GB_MOB` (1093) {mobid, ptDepth, base (32-bit PPN), sizeInBytes}: the older form with a 32-bit root page number.
- `REDEFINE_GB_MOB64` (1136) {mobid, ptDepth, base (64-bit), sizeInBytes}: gives an existing MOB id a new page table and size
  (VMware `svga3d_cmd.h` (2021) calls it a redefinition of the OTable entry). The header does not say what happens to objects bound
  to the MOB, so a driver that needs a new mapping should unbind them first or use destroy and define. VirtualBox does not
  implement it.
- `UPDATE_GB_MOB_MAPPING` (1096) {mobid}: tells the device that the guest has changed the MOB's page tables, so it must re-read
  them (VMware `svga3d_cmd.h` (2021)). VirtualBox does not implement it. Linux never changes page tables of a live MOB and uses
  neither command.

The guest must not free or reuse a MOB's pages, or its page-table pages, until the destroy command has executed (wait for a fence
after it). One MOB is bounded by `SVGA_REG_MOB_MAX_SIZE`. The guest-backed memory size read in 7.1 step 6 is, per VMware
`svga_reg.h` (2021), the amount the device can keep resident at a time, and a driver should keep its working set below it for best
performance: a performance limit, not a hard one. Linux acts accordingly: when the budget is exceeded it doubles its own limit (up
to half of guest RAM) and goes on, logging a warning to the host. VirtualBox reports 1 GiB there.

### 9.4 Object tables

Each OTable is a MOB-like region set with `SVGA_3D_CMD_SET_OTABLE_BASE64` (1115) {type, baseAddress (root PPN), sizeInBytes,
validSizeInBytes, ptDepth}. Linux sizes them for its object counts:

| Type | Value | Entry (bytes) | Linux entries | Present |
|---|---|---|---|---|
| `SVGA_OTABLE_MOB` | 0 | 16 | 53032 | always |
| `SVGA_OTABLE_SURFACE` | 1 | 64 | 32768 | always |
| `SVGA_OTABLE_CONTEXT` | 2 | 8 | 256 | always |
| `SVGA_OTABLE_SHADER` | 3 | 16 | 20000 | always |
| `SVGA_OTABLE_SCREENTARGET` | 4 | 64 | 8 | always |
| `SVGA_OTABLE_DXCONTEXT` | 5 | 8 | 256 | only with SM 4.0 or later (7.1 step 12) |

Set-up sequence:

1. Round each table's size up to a page; place them back to back in one zeroed, pinned buffer.
2. For each table: if it fits in one page, depth `PT64_0` and `base` = that page's PPN; otherwise build a page table as in 9.3 and
   use the resulting `PT64_1` depth. A table that would need depth 2 is a fatal error in Linux, whose comment says the device does
   not support it. `SVGA_CAP2_OTABLE_PTDEPTH_2` allows two-level page tables in the OTable commands (VMware `svga_reg.h` (2021);
   VirtualBox offers the bit and accepts depth 2), so with that bit a driver may use `PT64_2` for a table larger than 512 pages.
   With Linux's sizes the largest table (MOB, 53032 * 16 bytes = 208 pages) needs one page-table page.
3. Send `SET_OTABLE_BASE64` {type, root PPN, size in bytes, validSizeInBytes = 0, depth}.

Take-down (before unload or hibernation), for each table: send `SET_OTABLE_BASE` (1091) {type, baseAddress = 0,
sizeInBytes = 0, validSizeInBytes = 0, ptDepth = `SVGA3D_MOBFMT_INVALID`}, then fence the table's buffer and free its page table
only after that fence. Linux never sends `READBACK_OTABLE` (1092); its command checker rejects it, and objects that must survive are
read back one by one (contexts, surfaces) before the tables are dropped. Entry layouts are in
[Svga.Structures.md](Svga.Structures.md) section 2; the guest never interprets them.

`GROW_OTABLE` (1236) {type, baseAddress, sizeInBytes, validSizeInBytes, ptDepth}, with `SVGA_CAP2_GROW_OTABLE`, moves a table to
a larger area without a readback (VMware `svga3d_cmd.h` (2021)):

1. Allocate the new, larger area and copy the old table's contents into its start; the rest must be entries the device treats as
   invalid (zeroed memory).
2. Send `GROW_OTABLE` with the new area and `validSizeInBytes` = the size of the old contents. The guest promises that the new
   area holds exactly the old contents followed by invalid entries; if it cannot promise that, it must use `SET_OTABLE_BASE64`
   instead.
3. Free the old area only after a fence that follows the command.

VirtualBox implements it by copying `validSizeInBytes` from the old table into the new one, and rejects the command unless
`sizeInBytes` >= `validSizeInBytes` and the old table is at least `validSizeInBytes` long. Linux does not use it.

### 9.5 Surface backing layout

A guest-backed surface's MOB holds its image data in a fixed serialized layout (`vmw_surface_cache.h`, Mesa `svga_surfacedefs.h`):

1. For each format, take the block size (bw x bh x bd pixels), `bytesPerBlock` and `pitchBytesPerBlock` from
   [Svga.SurfaceFormats.md](Svga.SurfaceFormats.md).
2. Mip level *m* of a W x H x D surface has size max(W >> m, 1) x max(H >> m, 1) x max(D >> m, 1).
3. In blocks: bw' = ceil(w / bw), bh' = ceil(h / bh), bd' = ceil(d / bd).
4. Row pitch = bw' * `pitchBytesPerBlock`; image (one mip) size = bh' * pitch * bd'. The two planar formats (`NV12` = 44 and
   `YV12` = 121, block descriptor with `SVGA3DBLOCKDESC_PLANAR_YUV`) use 2x2 blocks of 6 bytes (four luma bytes and two chroma
   bytes) with `pitchBytesPerBlock` = 2, the luma row: their image size is bw' * bh' * bd' * `bytesPerBlock` instead.
5. A mip chain is the sum of the mip images for levels 0..numMipLevels-1.
6. Layers = `arraySize` if it is non-zero, else 6 if `SVGA3D_SURFACE_CUBEMAP` is set, else 1. For a cube-map array the guest
   already passes `arraySize` = 6 * number of cubes (Mesa and Linux both do), so no extra factor of 6 is applied.
7. Total = mip-chain size * layers, multiplied by `multisampleCount` only when `SVGA3D_SURFACE_MULTISAMPLE` is set and the count
   is above 1.
8. Offset of (layer *l*, mip *m*) = mip-chain size * *l* + sum of mip images 0..*m*-1.
9. Surfaces with `SVGA3D_SURFACE_BIND_STREAM_OUTPUT` reserve an extra `SVGA3dDXSOState` (16 bytes) at the end of the backing.

Cube faces are in the order +X, -X, +Y, -Y, +Z, -Z (`SVGA3D_CUBEFACE_POSX` = 0 .. `NEGZ` = 5).

## 10. Command submission

### 10.1 Command encoding

A command stream is a sequence of 32-bit little-endian words, no padding between commands:

- **2D commands** (ids below `SVGA_CMD_MAX` = 47): the id word, then a fixed body (no length), then any variable data defined by
  the command. Full list in [Svga.Commands.md](Svga.Commands.md) section 1.
- **3D commands** (ids 1040..1291; the last defined id is `SVGA_3D_CMD_DX_STAGING_BUFFER_COPY` = 1291 in both header sets, while
  `SVGA_3D_CMD_MAX` is 1304 in Mesa and 1303 in Linux): `SVGA3dCmdHeader` {id, size}, then `size` bytes (body plus trailing
  arrays). Size is a multiple of 4. Full list with body layouts in [Svga.Commands.md](Svga.Commands.md) section 2.
- How to tell them apart: a first word below `SVGA_CMD_MAX` (47) is a 2D command, anything else is the id of a 3D header.
- Limits: a 3D body may not exceed `SVGA_CMD_MAX_DATASIZE` = 256 KiB (Linux rejects larger ones), and a single command in a
  command buffer may not exceed `SVGA_CB_MAX_COMMAND_SIZE` = 32 KiB.

The kernel needs the size of each command to walk a stream: 3D = 8 + header.size; 2D = 4 + fixed body + variable part (the
variable part of `DEFINE_ALPHA_CURSOR` is width * height * 4, of `REMAP_GMR2` the page list, of `ESCAPE` `size` bytes, of
`DEFINE_CURSOR` the two masks).

### 10.2 The FIFO (SVGA II)

The ring is FIFO memory bytes [MIN, MAX). The guest owns `NEXT_CMD`; the device owns `STOP`. Empty when `NEXT_CMD` == `STOP`. The
guest may write the bytes from `NEXT_CMD` up to, but not including, `STOP` (wrapping at MAX to MIN), and must always leave at least
one free dword so that full and empty differ.

All offsets below are byte offsets into FIFO memory; `max`, `min`, `next` (= `NEXT_CMD`) and `stop` (= `STOP`) are read from the
FIFO registers. Space check (`vmwgfx_cmd.c`), meaningful when next >= stop: the ring is too full for `bytes` when
(max - next) + (stop - min) <= bytes.

Reserving a command of `bytes` bytes (Linux `vmw_local_fifo_reserve`, one writer at a time):

1. Refuse it if bytes >= max - min (it can never fit).
2. Loop, re-reading `stop` each time:
   - next >= stop: if next + bytes < max, or next + bytes == max and stop > min, it fits in place; else if the space check says full,
     wait (below) and retry; else it fits only in two pieces, so use a bounce buffer.
   - next < stop: if next + bytes < stop it fits in place, else wait and retry.
3. "Fits in place" may be used directly only with `SVGA_FIFO_CAP_RESERVE` (then write FIFO `RESERVED` = bytes and let the caller
   write at `next`) or for a single dword; otherwise the command is built in a bounce buffer anyway.
4. Waiting: ping the device with reason `SVGA_SYNC_FIFOFULL` (2) (ping below); with `SVGA_CAP_IRQMASK`, enable
   `SVGA_IRQFLAG_FIFO_PROGRESS` and sleep until the space check passes; without it, re-check once per scheduler tick. Linux gives
   up after 3 seconds and reports a device lock-up.

Committing (Linux `vmw_local_fifo_commit`; `bytes` must be a multiple of 4 and not more than reserved):

1. If a bounce buffer was used:
   - with `SVGA_FIFO_CAP_RESERVE`: write `RESERVED` = bytes, full barrier, copy the bytes to `next`, splitting at `max` and
     continuing at `min`;
   - without it: copy one dword at a time; after each dword advance a running offset by 4 (from `max` back to `min`), full
     barrier, write `NEXT_CMD` = offset, full barrier. The device never sees a partly written command.
2. If a bounce buffer was used or `SVGA_FIFO_CAP_RESERVE` is set: new = next + bytes; if new >= max, new -= max - min; full
   barrier; write `NEXT_CMD` = new. (A device without RESERVE gets each dword published as it is written, and the final store
   writes the same value again.)
3. With `SVGA_FIFO_CAP_RESERVE`, write `RESERVED` = 0. Full barrier.
4. Ping with reason `SVGA_SYNC_GENERIC` (1).

Ping: atomically compare-and-exchange FIFO `BUSY` from 0 to 1; only if it was 0, write `SVGA_REG_SYNC` = reason. If `BUSY` was
already 1 the device is awake and will see the new commands.

Why the single-dword case is safe without RESERVE (`svga_interface.txt`, "FIFO"; SVGA SDK `svga.c` `SVGA_FIFOReserve`): the
device may discard, at any time (for example when it checkpoints the VM), FIFO memory outside the region from `STOP` to
`NEXT_CMD` plus the reserved region. Without `SVGA_FIFO_CAP_RESERVE` the reserved region is one dword, so exactly one dword at
`NEXT_CMD` may be written in place before it is published; anything longer must be published dword by dword or built elsewhere. In
both Linux and the SDK driver the commit step then advances `NEXT_CMD` past that dword as for any other command (step 2 applies
whenever a bounce buffer or RESERVE was used; the SDK applies it in this case too). A driver therefore writes the dword at `next`,
then publishes `NEXT_CMD` = next + 4 (wrapping).

`SYNC` and `BUSY` (VMware `svga_reg.h` (2015), (2021); SVGA SDK `svga.c`):

- Writing `SVGA_REG_SYNC` (any non-zero value; it is a debugging "reason" that release hosts ignore) sets `BUSY` and makes the device
  process the FIFO. `SVGA_REG_BUSY` reads non-zero until everything submitted before the `SYNC` is done and the device is idle.
- Each read of `SVGA_REG_BUSY` may block the virtual CPU for an undefined time while the host processes commands; the 2015 header
  describes it as processing FIFO commands synchronously.
- FIFO `BUSY` (290) is the cheap form: the driver sets it to 1 when it writes `SYNC`, and the host clears it when it goes idle, so
  the guest wakes the host only when `BUSY` is 0 ("ringing the doorbell"). Check that the register exists (`MIN` > 4 * 290) first.
  Command-buffer submission wakes the device by itself.
- The SDK recommends waking the host only after a significant amount of work (at least one 3D draw), after a complete frame, or
  just before the guest sleeps, not after every command.

Waiting for idle without fences: write `SVGA_REG_SYNC` = 1, then poll `SVGA_REG_BUSY` until it reads 0.

FIFO full without interrupts (SDK): write `SYNC` and read `BUSY` once; that read processes commands for some time and returns, then
re-check the free space. With `SVGA_CAP_IRQMASK` and the fence-goal FIFO register present, wait for `SVGA_IRQFLAG_FIFO_PROGRESS`
instead.

Further FIFO rules from `svga_interface.txt`: the minimum FIFO is `MIN` = 16 and `MAX` = 16 + 10 KiB; writing `CONFIG_DONE` = 0
stops the device reading the FIFO; the device may read the legacy framebuffer at any time, so the visible framebuffer must not be
used as a back buffer; there is no vertical sync, so updates may tear.

### 10.3 Command buffers

Buffer layout: an `SVGACBHeader` (64 bytes, 64-byte aligned, physically contiguous) and a command area.

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 4 | status | written by the device: `SVGA_CB_STATUS_*` |
| 4 | 4 | errorOffset | written by the device: byte offset of the failing command |
| 8 | 8 | id | guest cookie, opaque to the device (Linux writes a running counter on each submission) |
| 16 | 4 | flags | `SVGA_CB_FLAG_NO_IRQ` 1, `SVGA_CB_FLAG_DX_CONTEXT` 2, `SVGA_CB_FLAG_MOB` 4 |
| 20 | 4 | length | bytes of commands |
| 24 | 8 | ptr.pa | physical address of the commands, or with `FLAG_MOB`: ptr.mob.mobid (24) and ptr.mob.mobOffset (28) |
| 32 | 4 | offset | with `SVGA_CAP_CMD_BUFFERS_2`: byte offset in the command area where processing starts (the device updates it as it runs); must be 0 without that cap |
| 36 | 4 | dxContext | DX context id the commands run in, valid with `SVGA_CB_FLAG_DX_CONTEXT`; must be 0 otherwise |
| 40 | 24 | mustBeZero[6] | 0 |

`offset` and `errorOffset` (VMware `svga_reg.h` (2021)): `errorOffset` is counted from `ptr.pa` (the start of the command area),
not from `offset`. The device modifies `offset` while it processes the buffer, so the guest must not rely on its value after
completion.

Status values (VMware `svga_reg.h` (2021)):

| Value | Name | Meaning | Interrupt |
|---|---|---|---|
| 0 | NONE | not yet processed | - |
| 1 | COMPLETED | all commands ran | `COMMAND_BUFFER` unless `NO_IRQ` |
| 2 | QUEUE_FULL | not queued: the context already holds the maximum; written synchronously during the `COMMAND_LOW` write | none |
| 3 | COMMAND_ERROR | a command failed at `errorOffset`; earlier commands may have run; the context stops (Linux's recovery below relies on that) | `ERROR` and `COMMAND_BUFFER` |
| 4 | CB_HEADER_ERROR | the header was invalid; no command ran | `ERROR` and `COMMAND_BUFFER` |
| 5 | PREEMPTED | taken off the queue by `PREEMPT`; none of it was processed | none |
| 6 | SUBMISSION_ERROR | not queued because of an error in the submission (the header does not list the causes); written synchronously | none |
| 7 | PARTIAL_COMPLETE | stopped by `ASYNC_STOP_QUEUE`: commands before `errorOffset` have run with all their side effects, the rest have not | `COMMAND_BUFFER` unless `NO_IRQ` |

Further rules from the same header: the FIFO must be enabled (`CONFIG_DONE` = 1) before command buffers are submitted; a header at a
physical address that is not guest memory gives undefined results; commands in a buffer submitted to the device context must not
cross a physical page boundary; a single command is guaranteed to be accepted up to `SVGA_CB_MAX_COMMAND_SIZE` (32 KiB, enough for
a 64x64 colour cursor), and a larger one may be processed or rejected.

Submission (`vmwgfx_cmdbuf.c`):

1. Fill the header: status = NONE, length, ptr, offset = 0, flags (`DX_CONTEXT` + dxContext when the stream is DX-context-relative;
   Linux keeps `NO_IRQ` clear so completion interrupts arrive).
2. Write `SVGA_REG_COMMAND_HIGH` = upper 32 bits of the header's physical address.
3. Write `SVGA_REG_COMMAND_LOW` = lower 32 bits | context number.
4. Read `status`. If it is `QUEUE_FULL`, the buffer was not accepted: set it back to NONE, keep it and resubmit after a completion.
   The device accepts at most `SVGA_CB_MAX_QUEUED_PER_CONTEXT` = 32 buffers per context; Linux keeps at most 31 in flight per
   context and so never expects `QUEUE_FULL`.
5. Completion: when a buffer finishes, the device writes `status` and raises `SVGA_IRQFLAG_COMMAND_BUFFER` (unless `NO_IRQ`).
   Buffers of one context complete in submission order, so the guest scans its in-flight list from the oldest and stops at the
   first with status NONE. Per status: `COMPLETED` frees the buffer; `COMMAND_ERROR` starts the recovery below; `PREEMPTED` moves
   it to a preempted list (status reset to NONE) for resubmission; `CB_HEADER_ERROR` and unknown values free it (its commands are
   lost).

Small buffers: Linux carries up to 960 bytes of commands directly after the header (1024 - 64), in the same allocation; larger ones
point to a separate pool area. The 2D and 3D command sets may be mixed in one buffer.

Device context (context 0x3F): commands in a buffer submitted to context 0x3F are device-control commands, executed synchronously
during the `COMMAND_LOW` write; the status is valid as soon as the write returns. Each is a 32-bit id followed by its body:

| Id | Name | Body |
|---|---|---|
| 0 | `SVGA_DC_CMD_NOP` | none |
| 1 | `SVGA_DC_CMD_START_STOP_CONTEXT` | {uint32 enable; SVGACBContext context} |
| 2 | `SVGA_DC_CMD_PREEMPT` | {SVGACBContext context; uint32 ignoreIDZero} |
| 3 | `SVGA_DC_CMD_START_QUEUE` | {SVGACBContext context} (needs `SVGA_CAP_HP_CMD_QUEUE`) |
| 4 | `SVGA_DC_CMD_ASYNC_STOP_QUEUE` | {SVGACBContext context} (needs `SVGA_CAP_HP_CMD_QUEUE`) |
| 5 | `SVGA_DC_CMD_EMPTY_CONTEXT_QUEUE` | {SVGACBContext context} (needs `SVGA_CAP_HP_CMD_QUEUE`) |

Semantics (VMware `svga_reg.h` (2021); the 2015 header has only commands 0..2):

- `START_STOP_CONTEXT` starts (enable = 1) or stops (enable = 0) context 0 and context 1 together; `context` must be 0. Buffers
  submitted to a stopped context are not run.
- `PREEMPT` acts on context 0 (`context` must be 0): every queued buffer that has not started comes back with status `PREEMPTED`;
  the buffer that is executing may run to completion. With `ignoreIDZero` = 1, buffers whose `id` is 0 are left queued.
- `START_QUEUE` enables one queue. A queue runs only when it and every queue of higher priority are enabled: context 1 (high
  priority) needs only itself, context 0 needs both 0 and 1.
- `ASYNC_STOP_QUEUE` asks a queue to stop without waiting. The request completes when the running buffer returns
  `PARTIAL_COMPLETE`, when an error stops the queue, or when all submitted buffers have completed; if no buffer is active it
  completes at once. It is not guaranteed to complete while the queue is not runnable.
- `EMPTY_CONTEXT_QUEUE` discards the queued buffers of a context that have not started; send it only while that queue is stopped.
- Together, `ASYNC_STOP_QUEUE` then `EMPTY_CONTEXT_QUEUE` preempt a context in the middle of a buffer: the partly run buffer can be
  resubmitted with its `offset`, the discarded ones as they were.

High-priority queue (`SVGA_CAP_HP_CMD_QUEUE`, same header): buffers on context 1 run as soon as possible, possibly before buffers
already queued on context 0; a buffer submitted to context 0 runs after all context-1 buffers submitted before it.

VirtualBox implements only `NOP`, `START_STOP_CONTEXT` and `PREEMPT` and offers neither `HP_CMD_QUEUE` nor `CMD_BUFFERS_2`; it
completes other device commands with `COMMAND_ERROR`. Its `START_STOP_CONTEXT` departs from the VMware header: it uses the
`context` field to pick the one context it starts or stops (so `context` = 0 works on both), and returns `QUEUE_FULL` when it cannot
allocate the context. Its header check accepts only the flags `NO_IRQ` and `DX_CONTEXT`, so it completes a buffer with
`SVGA_CB_FLAG_MOB` as `CB_HEADER_ERROR` although it offers `SVGA_CAP_DX`; Linux uses MOB command buffers only when its DMA pool
allocation fails (7.1 step 17), so it is not affected in practice.

Error recovery (status `COMMAND_ERROR`; the device stops the context):

1. Set the buffer's status back to NONE. Read `errorOffset`; the failing command starts there. Compute its size (10.1; Linux
   knows only the 3D header and the four 2D commands `UPDATE`, `DEFINE_GMRFB`, `BLIT_GMRFB_TO_SCREEN` and
   `BLIT_SCREEN_TO_GMRFB`).
2. Make the buffer resume after it: with *n* = errorOffset + command size, add *n* to `ptr.pa` (or to `ptr.mob.mobOffset` for MOB
   buffers), subtract *n* from `length`, set errorOffset = 0 and offset = 0. If *n* >= length, or the size is unknown, drop the
   buffer instead and remember that a fence may have been lost.
3. Block new submissions on all contexts and send `PREEMPT` {context = 0, ignoreIDZero = 0} on the device context, so the buffers
   queued behind the failed one come back as `PREEMPTED`.
4. Per context, put the trimmed buffer first, then the preempted ones in their original order, ahead of anything not yet sent, and
   submit again.
5. Send `START_STOP_CONTEXT` {enable = 1, context = 0} to restart; this restarts both contexts (see above), so the same step serves
   when the failed buffer was on context 1. `PREEMPT` returns only context-0 buffers: whether queued context-1 buffers keep running
   after an error on context 0, or stop with it, is not stated by any source (section 19).
6. If a buffer was dropped, emit a new fence, since a fence in the dropped commands may have been lost.

Interrupt use: Linux enables `SVGA_IRQFLAG_COMMAND_BUFFER` only while buffers are outstanding, and after enabling it scans the
status words again to close the race with a completion that happened before the mask write.

### 10.4 Fences

- Emit `SVGA_CMD_FENCE` (30) {fence} with a non-zero 32-bit sequence number. When the device has executed everything before it, it
  stores `fence` in `SVGA_FIFO_FENCE` (SVGA II) or `SVGA_REG_FENCE` (SVGA3) and raises `SVGA_IRQFLAG_ANY_FENCE`.
- Fences are available when the device has command buffers, `CMD_BUFFERS_2`, or `SVGA_FIFO_CAP_FENCE`. Without them, emit nothing and
  use "FIFO idle" (`SVGA_FIFO_BUSY` == 0 after a sync) as the only completion point.
- Sequence numbers wrap; skip 0. Linux's interrupt path treats fence *s* as passed when (last_read - *s*) < 2^24 in unsigned
  32-bit arithmetic, and its fence manager uses 2^31 for the same test; keeping fewer than 2^24 fences outstanding satisfies both.
- Without fence support Linux emits no `SVGA_CMD_FENCE`; it keeps its own counter, waits with `SYNC`/`BUSY`, and writes the counter
  into FIFO `SVGA_FIFO_FENCE` itself once the FIFO is idle.
- Fence goal on SVGA II (VMware `svga_reg.h` (2015), (2021); SVGA SDK `svga.c`): when the device executes an `SVGA_CMD_FENCE` it
  copies the value into `SVGA_FIFO_FENCE`, then compares it with FIFO `SVGA_FIFO_FENCE_GOAL` and raises `SVGA_IRQFLAG_FENCE_GOAL`
  if they are equal and the flag is enabled. The comparison is equality, so a goal that is skipped (never emitted) never fires.
  Waiting for fence *f* with it (SDK `SVGA_SyncToFence`):
  1. If *f* has passed (`(int32)(FIFO_FENCE - f) >= 0`), stop.
  2. Write FIFO `FENCE_GOAL` = *f*, set `SVGA_REG_IRQMASK` = `FENCE_GOAL`, clear any pending flag.
  3. Check again whether *f* has passed (it may have passed between steps 1 and 2); if not, ring the doorbell (10.2), check once
     more, then sleep until the interrupt.
  4. Clear the mask.
  The SDK uses this only when the FIFO has the `FENCE_GOAL` register and the device has `SVGA_CAP_IRQMASK`; otherwise it writes
  `SYNC` and polls `BUSY` until the fence has passed. VirtualBox implements equality too, and raises `FENCE_GOAL` only when
  `ANY_FENCE` is not enabled at the same time.
- Fence goal on SVGA3: Linux uses `SVGA_IRQFLAG_REG_FENCE_GOAL` with register `SVGA_REG_FENCE_GOAL` (84) when
  `SVGA_CAP2_EXTRA_REGS` is set, but never writes the register, so in practice it gets an interrupt whenever the device raises the
  flag. Neither the VMware 2021 header (which has no register 84) nor any other source describes the register's comparison; by
  analogy with the FIFO register it is the target value (open gap, section 19). VirtualBox has no register 84 and raises the FIFO
  `FENCE_GOAL` flag on every fence on SVGA3.
- `SVGA_3D_CMD_GB_MOB_FENCE` (1133) {uint32 value; mobid; mobOffset} and `SVGA_3D_CMD_DX_MOB_FENCE_64` (1216) {uint64 value; mobId;
  mobOffset}. The VMware headers give only the layouts. VirtualBox implements `DX_MOB_FENCE_64` by writing the 8-byte `value` at
  `mobOffset` in the MOB when it reaches the command, with no interrupt, so a guest can poll memory instead of the fence register; it
  does not implement `GB_MOB_FENCE` at all. That `GB_MOB_FENCE` does the same with a 4-byte value is an inference from the names and
  layouts only. Linux and Mesa use neither; a driver does not need them.
- Mesa's headers alone also define `SVGA3dCmdDXMobFenceWithFlags` (20 bytes: uint64 value at 0, mobId at 8, mobOffset at 12,
  flags at 16), `SVGA_MOB_FENCE_FLAG_IRQ` (1 << 0) and `SVGA_IRQFLAG_MOB_FENCE` (1 << 6), but no command id for it, so it cannot be
  sent (open gap, section 19).

### 10.5 Contexts

Legacy (host-backed) contexts: `SVGA_3D_CMD_CONTEXT_DEFINE` (1045) {cid}, `CONTEXT_DESTROY` (1046). Ids are chosen by the guest
(below `SVGA3D_HB_MAX_CONTEXT_IDS` = 256 for host-backed).

Guest-backed contexts (`vmwgfx_context.c`):

1. `SVGA_3D_CMD_DEFINE_GB_CONTEXT` (1107) {cid}.
2. Allocate a backing MOB of `sizeof(SVGAGBContextData)` = 16384 bytes.
3. `BIND_GB_CONTEXT` (1109) {cid, mobid, validContents = 0 the first time, 1 when the MOB holds previously read-back state}.
4. Before evicting the backing: `READBACK_GB_CONTEXT` (1110) {cid}, then `BIND_GB_CONTEXT` {cid, `SVGA3D_INVALID_ID`, 0}.
5. `DESTROY_GB_CONTEXT` (1108) {cid}.

DX contexts: the same with `DX_DEFINE_CONTEXT` (1143), `DX_BIND_CONTEXT` (1145), `DX_READBACK_CONTEXT` (1146), `DX_DESTROY_CONTEXT`
(1144); backing `sizeof(SVGADXContextMobFormat)` = 8192 bytes. Commands for a DX context are sent in command buffers with
`SVGA_CB_FLAG_DX_CONTEXT` and `dxContext` = cid in the header: DX command bodies do not name the context (the pre-DX command
bodies carry `cid` themselves).

Each DX context owns 12 context object tables (COTables): RTVIEW 0, DSVIEW 1, SRVIEW 2, ELEMENTLAYOUT 3, BLENDSTATE 4,
DEPTHSTENCIL 5, RASTERIZERSTATE 6, SAMPLER 7, STREAMOUTPUT 8, DXQUERY 9, DXSHADER 10, UAVIEW 11 (UAVIEW requires SM 5). Entry sizes
are in [Svga.Structures.md](Svga.Structures.md) section 3 (32 bytes for views, 1024 for element layouts, 2048 for stream output).
Ids in one COTable are below `SVGA_COTABLE_MAX_IDS` = 65533.

COTable management (`vmwgfx_cotable.c`):

1. Initial size: one page, but at least enough for the first few entries (Linux: element layouts and blend states start with
   PAGE_SIZE / entry size + 1 entries, so two pages for the 1024-byte layouts).
2. Bind: `DX_SET_COTABLE` (1207) {cid, type, mobid, validSizeInBytes}.
3. When a define command uses an id beyond the current size, grow: `DX_READBACK_COTABLE` (1208) {cid, type}, fence, copy the old
   contents into a larger MOB (Linux doubles), then `DX_SET_COTABLE` with the new MOB and the old valid size.
4. When the context is unbound, read back and unbind (`DX_SET_COTABLE` with mobid `SVGA3D_INVALID_ID`) in this order: RTVIEW,
   DSVIEW, SRVIEW, DXSHADER, ELEMENTLAYOUT, BLENDSTATE, DEPTHSTENCIL, RASTERIZERSTATE, SAMPLER, STREAMOUTPUT, DXQUERY, UAVIEW.
   Linux gives no reason for this order and no source requires it; the device reads a COTable back as a whole, independently of
   the others, so any order is valid as long as every table is read back before it is unbound.

`DX_GROW_COTABLE` (1237) {cid, mobid, type, validSizeInBytes}, with `SVGA_CAP2_GROW_OTABLE`, replaces steps 3's readback and copy
(VMware `svga3d_dx.h` (2021)):

1. Allocate the larger MOB and copy the current table contents into its start; the rest must be invalid (zeroed) entries.
2. Send `DX_GROW_COTABLE` with the new MOB and `validSizeInBytes` = the old valid size. The old COTable MOB must still be valid
   (bound and not destroyed) when the command runs. If the guest cannot promise that the new MOB holds the old contents followed by
   invalid entries, it must use `DX_SET_COTABLE` instead.

`DX_COPY_COTABLE_INTO_MOB` (1265) {cid, type, mobid}, with `SVGA_CAP2_COTABLE_COPY`, is defined only in the mainline headers (Mesa,
Linux): in the VMware 2021 header id 1265 is `SVGA_3D_CMD_RESERVED2_1` and the cap bit is absent. By its name and body it copies a
context's current COTable into a MOB without unbinding it; no source describes it further (open gap, section 19). Linux uses neither
command.

## 11. Rendering and compute state

### 11.1 Surfaces

Host-backed (legacy): `SURFACE_DEFINE` (1040) or `SURFACE_DEFINE_V2` (1070) {sid, surfaceFlags, format, face[6].numMipLevels,
[multisampleCount, autogenFilter]}, followed by one `SVGA3dSize` per mip level of each face; data moves with `SURFACE_DMA` (1044)
{guest image (GMR pointer + pitch), host image (sid, face, mipmap), transfer (1 write host VRAM, 2 read host VRAM)} + copy boxes +
`SVGA3dCmdSurfaceDMASuffix` {suffixSize = 12, maximumOffset (bytes the guest buffer may be read/written), flags (discard,
unsynchronized)}.

Host-backed surface rules (VMware `svga3d_cmd.h` (2021); SVGA SDK `svga3d.c`):

- A surface is a hierarchy: faces (6 for a cube map, else 1), each with a mip chain, each mip a stack of depth slices of 2D arrays of
  blocks (a block is one pixel except for compressed and YUV formats). Sizes in `SURFACE_DEFINE` are in pixels, also for block
  formats. With `SVGA3D_SURFACE_CUBEMAP` all six faces have the same `numMipLevels`; otherwise faces 1..5 have 0.
- The format is an optimisation hint, not a restriction: any surface may be used in any way (a depth surface as a texture, a float
  image as a vertex buffer), possibly through slower emulation.
- Defining an id that already exists replaces the old surface. Surface ids are small non-negative integers global to the device;
  contexts share surfaces, and surface commands need no context.
- `SURFACE_DMA` runs asynchronously: the guest buffer must stay valid until a later fence has passed. The guest image may have any
  size and shape; `pitch` = 0 means tightly packed, otherwise it is the byte distance between vertically adjacent block rows. In
  each copy box, the "source" coordinates are always on the guest image and the destination ones on the host surface, whatever the
  transfer direction. The device may copy more than asked (it may round boxes out to an alignment). Suffix flag `DISCARD` lets the
  host drop the old contents of the whole mip/face before the upload; `UNSYNCHRONIZED` lets it skip waiting for pending reads of the
  surface; other flag bits must be 0. Without a suffix `maximumOffset` is unlimited (0xFFFFFFFF).
- `INTRA_SURFACE_COPY` (1238, `SVGA_CAP2_INTRA_SURFACE_COPY`) copies within one surface image; source and destination boxes may
  overlap.

Guest-backed: the define command picks the newest variant the features require (`vmwgfx_surface.c`):

| Command | Id | Adds | Used when |
|---|---|---|---|
| `DEFINE_GB_SURFACE` | 1097 | sid, 32-bit flags, format, numMipLevels, multisampleCount, autogenFilter, size | arraySize = 0 |
| `DEFINE_GB_SURFACE_V2` | 1134 | arraySize | arraySize > 0, SM 4.0 |
| `DEFINE_GB_SURFACE_V3` | 1239 | 64-bit flags, multisamplePattern, qualityLevel | arraySize > 0, SM 4.1 |
| `DEFINE_GB_SURFACE_V4` | 1267 | bufferByteStride | arraySize > 0, SM 5 |

Linux sends V1 whenever arraySize is 0, whatever the shader model, so a plain 2D surface never carries 64-bit flags, a sample
pattern or a buffer stride. It refuses arraySize > 0 without SM 4 and arrays above `SVGA3D_SM4_MAX_SURFACE_ARRAYSIZE` (512) or, with
SM 5, `SVGA3D_SM5_MAX_SURFACE_ARRAYSIZE` (2048); it refuses upper flag bits, multisampling, a sample pattern or a quality level
without SM 4.1, and a buffer stride without SM 5.

Then:

1. Allocate a MOB of the backing size (9.5) and `BIND_GB_SURFACE` (1099) {sid, mobid}.
2. If the guest wrote data into the MOB, `UPDATE_GB_SURFACE` (1102) {sid} (whole surface) or `UPDATE_GB_IMAGE` (1101) {image, box}
   tells the device to load it. Linux does this when its dirty tracking says the backing changed.
3. Before the guest reads the MOB, `READBACK_GB_SURFACE` (1104) or `READBACK_GB_IMAGE` (1103)/`_PARTIAL`, then wait for a fence.
4. To evict the backing: `READBACK_GB_SURFACE` (if the content matters) or `INVALIDATE_GB_SURFACE` (1106), then `BIND_GB_SURFACE`
   {sid, `SVGA3D_INVALID_ID`}.
5. `DESTROY_GB_SURFACE` (1098) {sid}.

Surface flags (64-bit, [Svga.Enums.md](Svga.Enums.md)) include `CUBEMAP` 0x1, `HINT_*` usage hints, `SCREENTARGET` 0x10000 (the
surface may be bound to a screen target; Linux sets it only on scan-out surfaces when the screen-target back end is active and the
size is within `SCREENTARGET_MAX_WIDTH/HEIGHT`), and DX bind flags
`BIND_VERTEX_BUFFER` 0x100000 .. `BIND_UAVIEW` 0x200000000. Rules for individual bits are in [Svga.Enums.md](Svga.Enums.md)
section "Surface flags".

`WRITE_ZERO_SURFACE` (1255) {sid} and `HINT_ZERO_SURFACE` (1256) {sid} are allowed with `SVGA_CAP2_DX2` (VMware `svga_reg.h`
(2021)). No source describes them beyond their names (the first by its name zeroes the surface, the second by its name is a hint
about zero contents); VirtualBox does not implement them, and no driver uses them (open gap, section 19).

Buffers are surfaces of format `SVGA3D_BUFFER` (height 1, depth 1, width in bytes).

### 11.2 Legacy and guest-backed (pre-DX) 3D state

Direct3D 9 style, all commands carrying the context id:

- Render state: `SETRENDERSTATE` (1049) {cid} + `SVGA3dRenderState` {stateName, uint32 or float value}[].
- Texture stage state: `SETTEXTURESTATE` (1051) {cid} + `SVGA3dTextureState` {stage, name, value}[]; `SVGA3D_TS_BIND_TEXTURE` binds
  a surface id.
- Render targets: `SETRENDERTARGET` (1050) {cid, type (color0..7, depth, stencil), target (sid, face, mipmap)}.
- Transform (1047), Z range (1048), material (1052), light data and enable (1053, 1054), viewport (1055), clip plane (1056),
  scissor (1064): fixed-function state of the D3D9 model.
- Shaders: SM 2.0/3.0 token streams starting with a version token `0xFFFE0300` (VS 3.0) or `0xFFFF0300` (PS 3.0) and ending with the
  END token `0x0000FFFF` ([Svga.ShaderTokens.md](Svga.ShaderTokens.md) section 1).
  - Host-backed: `SHADER_DEFINE` (1059) {cid, shid, type, bytecode...}, `SET_SHADER` (1061) {cid, type, shid}.
  - Guest-backed: `DEFINE_GB_SHADER` (1112) {shid, type (1 VS, 2 PS), sizeInBytes}, then put the bytecode in a MOB and
    `BIND_GB_SHADER` (1114) {shid, mobid, offsetInBytes}; `SET_SHADER` selects it per context.
  - Constants: `SET_SHADER_CONST` (1062) {cid, reg, type, values[4]} (more registers may follow, 16 bytes each), or for guest-backed
    contexts `SET_GB_SHADERCONSTS_INLINE` (1130) {cid, regStart, shaderType, constType} + 16 bytes per register.
- Vertex input: `DRAW_PRIMITIVES` (1063) {cid, numVertexDecls, numRanges} + `SVGA3dVertexDecl`[numVertexDecls] +
  `SVGA3dPrimitiveRange`[numRanges] + optional `SVGA3dVertexDivisor`[numVertexDecls] for instancing. Rules (VMware `svga3d_cmd.h`
  (2021); SVGA SDK `svga3d.c`):
  - Each vertex declaration has an identity {type, method, usage, usageIndex} and an array `SVGA3dArray` {surfaceId, offset,
    stride}. Vertex and index data always come from surfaces, also on the legacy host-backed device: the surface is read as raw
    bytes (format `SVGA3D_BUFFER` is the intended one), starting `offset` bytes in, one element every `stride` bytes. Mesa's vgpu9
    path patches the surface id into `surfaceId` by relocation. Two declarations with the same identity in one draw are useless.
  - The declaration's range hint {first, last} gives the vertex index range used; `last` = 0 means the whole array.
  - Each primitive range has {primType, primitiveCount, indexArray (`SVGA3dArray`), indexWidth, indexBias}. `indexArray.surfaceId`
    = `SVGA3D_INVALID_ID` means non-indexed drawing. Index data must be tightly packed: `indexWidth` (2 or 4) must equal
    `indexArray.stride`. `indexBias` is added to each index and may be negative, at some cost in speed.
  - At most `SVGA3D_MAX_VERTEX_ARRAYS` declarations and `SVGA3D_MAX_DRAW_PRIMITIVE_RANGES` ranges per command.
  - A declaration with usage `POSITIONT` (pre-transformed positions) bypasses the vertex shader and the fixed-function transform.
- Newer pre-DX vertex path (guest-backed devices; not emitted by Mesa or Linux, not implemented by VirtualBox):
  `SET_VERTEX_STREAMS` (1138) {cid, numStreams} + `SVGA3dVertexStream` {sid, stride, offset}[]; `SET_VERTEX_DECLS` (1139)
  {cid, numElements} + `SVGA3dVertexElement` {streamOffset (16 bit), stream, type, method, usage, usageIndex, padding} (8 bytes
  each)[]; `SET_VERTEX_DIVISORS` (1140) {cid, numDivisors} + divisors; `DRAW` (1141) {cid, primitiveCount, startVertexLocation,
  primitiveType (8 bit), 3 padding bytes}; `DRAW_INDEXED` (1142) {cid, primitiveType (8 bit), indexBufferSid, indexBufferOffset,
  indexBufferStride (8 bit: 1, 2 or 4), baseVertexLocation (signed), primitiveCount, padding} (packed). Streams or elements
  beyond those listed in a `SET_VERTEX_STREAMS`/`SET_VERTEX_DECLS` are cleared and unused by later draws. Bit 7 of an element's
  `stream` (`SVGA3D_VERTEX_ELEMENT_RESPECT_STREAM`) makes the device use the stream number given; without it the element's position
  in the list is used as the stream. Every guest should set it (VMware `svga3d_cmd.h` (2021)).
- Clears: `CLEAR` (1057) {cid, flags (color 1, depth 2, stencil 4), color, depth, stencil} + rectangles. A clear ignores clipping,
  the depth test and the other fragment-pipeline state (SVGA SDK `svga3d.c`).
- Fixed-function and render state semantics follow Direct3D 9: transform matrices use Direct3D conventions; render states
  (`SETRENDERSTATE`) and texture stage states (`SETTEXTURESTATE`) are close to the Direct3D 9 states of the same names, and the SDK
  points to the Direct3D documentation for them (SVGA SDK `svga3d.c`). Context ids are small non-negative integers global to the
  device; redefining an existing id replaces it. Shader ids are per context and per shader type. Destroying the bound shader leaves
  rendering undefined until another is bound. `SET_SHADER` with `SVGA3D_INVALID_ID` returns to the fixed-function pipeline.
  Shader constants belong to the context, not to the shader; each is a 4-vector of floats, a 4-vector of integers, or one boolean.
  Shader bytecode lengths must be multiples of 4 bytes; the 2009 SDK device supports shader models 1.1 to 2.0, later hosts 3.0.
- Render targets (SVGA SDK `svga3d.c`): colour targets must all be the same size; depth and stencil may differ; every attachment is
  optional. `SET_VIEWPORT` is clipped to the render target, and all rendering to the viewport. `SET_ZRANGE` takes min and max in
  0.0..1.0.
- Copies: `SURFACE_COPY` (1042) and `SURFACE_STRETCHBLT` (1043, with scaling) run asynchronously between surfaces.
- Presenting a legacy 3D frame: `PRESENT` (1058) {sid} + `SVGA3dCopyRect`[] copies the rectangles of a surface to the legacy
  framebuffer screen. It may or may not update guest-visible VRAM: to read the result back use `SURFACE_DMA`, or
  `PRESENT_READBACK` (1068) + `SVGA3dRect`[] to update VRAM with the most recently presented data. Because the device is
  asynchronous, the guest should use fences to keep at most two presents in flight (SVGA SDK `svga3d.c`). With screen
  objects, `BLIT_SURFACE_TO_SCREEN` (12.3) replaces it. Linux's kernel uses `PRESENT` only for its legacy present ioctl.
- `ACTIVATE_SURFACE` (1080) and `DEACTIVATE_SURFACE` (1081) {sid}: no source describes them; no driver sends them.
- `SCREEN_DMA` (1082) {screenId, refBuffer, destBuffer, changeMap} with FIFO capability `SCREEN_OBJECT_2` (not `SVGA_CAP_3D`):
  copies a screen's contents into the guest image `destBuffer`. `refBuffer` and `destBuffer` are 32-bit BGRX images and may differ;
  `refBuffer` must hold exactly what the previous screen DMA delivered, and `changeMap` receives a map of what changed since then
  (or more), produced by VMware's host blit library (VMware `svga3d_cmd.h` (2021); the change-map format is not given). `GB_SCREEN_DMA` {screenId, dead, destMobID, destPitch, changeMapMobID} is the MOB form.
  `SVGA_REG_SCREENDMA` (5.2) reports availability. VirtualBox does not implement them.
- The `DEAD*` command ids (1072..1079, 1083..1090, 1095) are retired ids with no body; a driver must not send them. VirtualBox
  does not implement them. The 2D ids `SVGA_CMD_DEAD` (43) and `DEAD_2` (44) and capability `DEAD1` are retired the same way.
- Queries: guest-backed `BEGIN_GB_QUERY` (1116) {cid, type}, `END_GB_QUERY` (1117) {cid, type, mobid, offset},
  `WAIT_FOR_GB_QUERY` (1118) {cid, type, mobid, offset}: the device writes an `SVGA3dQueryResult` {totalSize, state, result32} at
  `offset` in the MOB; `state` goes from PENDING (0) to SUCCEEDED (1) or FAILED (2). Host-backed versions use a guest pointer.

### 11.3 DX (VGPU10) state

DX state follows the Direct3D 10/11 object model; objects are COTable entries identified by small integers chosen by the guest.
Commands are listed with their bodies in [Svga.Commands.md](Svga.Commands.md) (ids from 1143 up; the DX block 1143..1227 is
followed by later additions interleaved with non-DX commands). The main groups:

- **Views**: `DX_DEFINE_SHADERRESOURCE_VIEW`, `DX_DEFINE_RENDERTARGET_VIEW`, `DX_DEFINE_DEPTHSTENCIL_VIEW(_V2)`,
  `DX_DEFINE_UA_VIEW` each {view id, sid, format, resource dimension, description union}; matching destroy commands.
- **State objects**: element layout (`SVGA3dInputElementDesc`[]), blend (`SVGA3dDXBlendStatePerRT`[8] + alpha-to-coverage,
  independent blend, logic op), depth-stencil, rasterizer (`_V2` adds forced sample count), sampler, stream output
  (`DX_DEFINE_STREAMOUTPUT` with inline declarations, or `_WITH_MOB` + `DX_BIND_STREAMOUTPUT` {soid, mobid, offset, size} when the
  declarations live in a MOB).
- **Binding**: `DX_SET_SHADER_RESOURCES` {startView, type} + ids, `DX_SET_SAMPLERS`, `DX_SET_RENDERTARGETS` {depthStencilViewId} +
  colour view ids, `DX_SET_VERTEX_BUFFERS` {startBuffer} + {sid, stride, offset}[], `DX_SET_INDEX_BUFFER` {sid, format, offset},
  `DX_SET_SINGLE_CONSTANT_BUFFER` {slot, type, sid, offsetInBytes, sizeInBytes}, `DX_SET_VIEWPORTS`, `DX_SET_SCISSORRECTS`,
  `DX_SET_BLEND_STATE`, `DX_SET_DEPTHSTENCIL_STATE`, `DX_SET_RASTERIZER_STATE`, `DX_SET_TOPOLOGY`, `DX_SET_INPUT_LAYOUT`,
  `DX_SET_SOTARGETS`, `DX_SET_UA_VIEWS`, `DX_SET_CS_UA_VIEWS`, `DX_SET_PREDICATION`.
  Variants `..._OFFSET_AND_SIZE`, `..._V2` and `DX_SET_*_CONSTANT_BUFFER_OFFSET` change only the offsets of already bound buffers.
- **Draws and dispatch**: `DX_DRAW`, `DX_DRAW_INDEXED`, `DX_DRAW_INSTANCED`, `DX_DRAW_INDEXED_INSTANCED`, `DX_DRAW_AUTO`,
  `DX_DRAW_INSTANCED_INDIRECT`, `DX_DRAW_INDEXED_INSTANCED_INDIRECT` {argsBufferSid, byteOffsetForArgs}, `DX_DISPATCH`
  {threadGroupCountX/Y/Z}, `DX_DISPATCH_INDIRECT`.
- **Clears and copies**: `DX_CLEAR_RENDERTARGET_VIEW`, `DX_CLEAR_DEPTHSTENCIL_VIEW`, `DX_CLEAR_UA_VIEW_UINT/FLOAT`,
  `DX_PRED_COPY_REGION`, `DX_PRED_COPY`, `DX_BUFFER_COPY`, `DX_RESOLVE_COPY`, `DX_GENMIPS`, `INTRA_SURFACE_COPY` (1238, with
  `SVGA_CAP2_INTRA_SURFACE_COPY`), `SURFACE_COPY`, `SURFACE_STRETCHBLT_NON_MS_TO_MS`.
- **Data transfer**: `DX_UPDATE_SUBRESOURCE`, `DX_READBACK_SUBRESOURCE`, `DX_INVALIDATE_SUBRESOURCE` {sid, subResource} work on the
  bound backing MOB; subresource = mip + array slice * numMipLevels.
- **Queries**: `DX_DEFINE_QUERY` {queryId, type, flags}, `DX_BIND_QUERY` {queryId, mobid}, `DX_SET_QUERY_OFFSET` {queryId,
  mobOffset}, `DX_BEGIN_QUERY`, `DX_END_QUERY`, `DX_READBACK_QUERY`, `DX_DESTROY_QUERY`. The result goes to the MOB at the offset:
  a 4-byte `SVGA3dQueryState` followed by the type's result structure ([Svga.Structures.md](Svga.Structures.md) section 5). Mesa
  packs all queries of a context into one 4 KiB-aligned MOB, each slot `align(resultLen + 4, 8)` bytes, and initialises each
  state word to NEW (3) before use.
- **Hints**: `DX_HINT` (1218) {hintId} + payload, with `hintId` (VMware `svga3d_dx.h` (2021)): `NONE` 0 (no payload, does
  nothing); `PREFETCH_OBJECT` 1 and `PREEVICT_OBJECT` 2, payload `SVGAObjectRef` {OTable type, id}: the guest is about to use, or
  to page out, that object; `PREFETCH_COBJECT` 3 and `PREEVICT_COBJECT` 4, payload `SVGACObjectRef` {COTable type, cid, id}, the
  same for a context object. An id of `SVGA3D_INVALID_ID` is allowed when the guest does not know the exact object (the host can
  still narrow its search or count page-outs). Hints never change results; a device may ignore them (VirtualBox does not implement
  the command).
- **Buffer transfers** (VMware `svga3d_dx.h` (2021)): `DX_TRANSFER_FROM_BUFFER` (1210) {srcSid, srcOffset, srcPitch,
  srcSlicePitch, destSid, destSubResource, destBox} copies raw bytes from a buffer surface into a box of another surface; it needs
  3D and `SVGA_CAP_DX` and takes no context. `DX_PRED_TRANSFER_FROM_BUFFER` has the same body, needs devcap `DXCONTEXT` and runs in
  the DX context named by the command-buffer header (by its name, subject to that context's predication). `DX_TRANSFER_TO_BUFFER` (1257) {srcSid,
  srcSubResource, srcBox, destSid, destOffset, destPitch, destSlicePitch, flags} copies the other way, needs `SVGA_CAP2_DX2` and
  takes no context; flag bit 0 `SVGA3D_TRANSFER_TO_BUFFER_READBACK`, other bits must be 0.
- **Context binding**: `DX_BIND_CONTEXT` {cid, mobid, validContents}: `validContents` = 0 for a new context, 1 when paging an
  evicted context back in from its read-back backing; for a new context the header recommends that the guest set all state it
  relies on before rendering (VMware `svga3d_dx.h` (2021)), and it names no defaults.
- **LogicOps** (1259..1264, devcap `SVGA3D_DEVCAP_LOGICOPS` 248): `LOGICOPS_BITBLT`, `TRANSBLT`, `STRETCHBLT`, `COLORFILL`,
  `ALPHABLEND`, `CLEARTYPEBLEND` are 2D raster operations between surfaces. Each names its surfaces as
  `SVGA3dSurfaceImageId`, all single-level, so face and mip are 0; BITBLT and COLORFILL carry a logic op (`SVGA3dLogicOp`) and a
  ROP3 code. A separate devcap (`SVGA3D_DEVCAP_LOGIC_BLENDOPS`, 249) reports logic ops in DX blend states (VMware
  `svga3d_cmd.h`, `svga3d_devcaps.h` (2021)). The pixel semantics of each command are not described by any source; VirtualBox
  declares them but does not implement them, and no driver uses them (open gap, section 19).
- **Shader interfaces** (SM 5 class linkage): `DX_SET_SHADER_IFACE` (1274) {type, numClassInstances, index, iface,
  `SVGA3dIfaceData`} and `DX_BIND_SHADER_IFACE` (1277) {cid, mobid, offsetInBytes}. `SVGA3dIfaceData` packs cbOffset (bits 11..0),
  cbId (15..12), baseSamp (19..16), baseTex (26..20), reserved (31..27). Only the layouts are given (VMware `svga3d_dx.h`
  (2021)); VirtualBox does not implement them and no driver emits them (open gap, section 19).

Device limits and capability rules from the VMware 2021 headers (`svga3d_devcaps.h`, `svga3d_limits.h`):

- `DX_MAX_VERTEXBUFFERS` and `DX_MAX_CONSTBUFFERS` are the slot counts that are guaranteed to work; clamp to them.
- Without the provoking-vertex devcap, a rasterizer state's `provokingVertexLast` must be FALSE.
- The SM 4.1 devcap also implies independent blending, cube-map arrays and the larger vertex input register count.
- The `BUFFER_FORMAT` devcaps (12..14) are deprecated and always TRUE (SVGA SDK `svga3d_reg.h` (2009); the 2021 header does not
  repeat it).
- Render target views and UAVs share 8 output slots, split by `uavSpliceIndex` in `DX_SET_UA_VIEWS`.
- The device accepts shader text up to `SVGA3D_MAX_SHADER_MEMORY_BYTES` = 8 MiB (the header does not say whether per shader or in
  total).
- At most `SVGA3D_DX_MAX_CLASS_INSTANCES` = 253 class instances per shader; the context backing reserves a padded array of 256
  (`SVGA3D_DX_MAX_CLASS_INSTANCES_PADDED`).

### 11.4 DX shaders

1. Compile to the VGPU10 token stream: the DXBC instruction stream without the DXBC container. Word 0 is the program token
   (minor version bits 3..0, major 7..4, program type 31..16: 0 PS, 1 VS, 2 GS, 3 HS, 4 DS, 5 CS); word 1 is the total length in
   words; then declarations and instructions ([Svga.ShaderTokens.md](Svga.ShaderTokens.md) section 2). VMware adds its own
   opcodes (`VGPU10_OPCODE_VMWARE`) on top of the D3D opcode numbers.
2. Build the signature blob that follows the code in the same MOB: `SVGA3dDXShaderSignatureHeader` {headerVersion = 0x08A92D12,
   numInputSignatures, numOutputSignatures, numPatchConstantSignatures} (16 bytes), then the input, output and patch-constant
   entries, each `SVGA3dDXShaderSignatureEntry` {registerIndex, semanticName (`SVGADX_SIGNATURE_SEMANTIC_NAME_*`, 0..22),
   mask, componentType (0 unknown, 1 uint32, 2 int32, 3 float), minPrecision (0)} (20 bytes) (Mesa `svga_tgsi_vgpu10.c`).
3. `DX_DEFINE_SHADER` (1201) {shaderId, type (`SVGA3D_SHADERTYPE_VS` 1, PS 2, GS 3, HS 4, DS 5, CS 6), sizeInBytes = code bytes +
   signature bytes}.
4. Write code, then the signature, into a MOB; `DX_BIND_SHADER` (1203) {cid, shid, mobid, offsetInBytes}. Mesa emits steps 3 and
   4 back to back in one command reservation.
5. `DX_SET_SHADER` (1150) {shaderId, type} selects it for the context; `DX_DESTROY_SHADER` (1202) frees it.

### 11.5 Formats and capabilities

[Svga.SurfaceFormats.md](Svga.SurfaceFormats.md) lists all 154 formats. Which formats a device supports, and for what, is
reported by devcaps: `SVGA3D_DEVCAP_SURFACEFMT_*` (pre-DX, `SVGA3DFORMAT_OP_*` bits) and `SVGA3D_DEVCAP_DXFMT_*` (DX,
`SVGA3D_DXFMT_*` bits: SUPPORTED 0x1, SHADER_SAMPLE 0x2, COLOR_RENDERTARGET 0x4, DEPTH_RENDERTARGET 0x8, BLENDABLE 0x10, MIPS 0x20,
ARRAY 0x40, VOLUME 0x80, DX_VERTEX_BUFFER 0x100, MULTISAMPLE 0x200).

## 12. Display

### 12.1 Choosing a display model

| Model | Requires | Units | Scan-out memory |
|---|---|---|---|
| Legacy display unit (LDU) | nothing | 8 with `SVGA_CAP_MULTIMON`, else 1 | VRAM framebuffer, one bounding box |
| Screen objects (SOU) | `SVGA_CAP_SCREEN_OBJECT_2` and GMRs (`SVGA_CAP_GMR` or `GMR2`) | 8 | VRAM backing store per screen |
| Screen targets (STDU) | guest-backed objects working (MOBs + OTables) | 8 | a 3D surface per screen |

A connector is reported connected when its index is below `SVGA_REG_NUM_DISPLAYS`. The modes are virtual: Linux makes up timings
with hsync start = hdisplay + 50, hsync end = + 50, htotal = + 50 (same for vertical), and pixel clock = htotal * vtotal / 100 * 6
(kHz), giving roughly 60 Hz. Limits: total pixels of all screens * 4 bytes must fit `SVGA_REG_MAX_PRIMARY_MEM`; the bounding box
of all screens * 4 must fit too, except for screen targets when `SVGA_CAP_NO_BB_RESTRICTION` is set. Screen targets are limited to
`SVGA_REG_SCREENTARGET_MAX_WIDTH/HEIGHT`.

### 12.2 Legacy display unit

Mode set (`vmwgfx_ldu.c`, `vmwgfx_kms.c`):

The framebuffer is a buffer pinned at offset 0 of VRAM (Linux places it there); its size must satisfy pitch * height < VRAM size,
which Linux checks when it validates a mode.

1. Take the pitch from the framebuffer (bytes per line of the guest's image, not necessarily width * 4).
2. Write the framebuffer:
   1. pitch to `SVGA_REG_PITCHLOCK` if `SVGA_CAP_PITCHLOCK`, else to FIFO `SVGA_FIFO_PITCHLOCK` if `SVGA_FIFO_CAP_PITCHLOCK`;
   2. `SVGA_REG_WIDTH`, `SVGA_REG_HEIGHT`;
   3. `SVGA_REG_BITS_PER_PIXEL` (only with `SVGA_CAP_8BIT_EMULATION`);
   4. check that `SVGA_REG_DEPTH` matches the requested depth (24 for 32 bpp); refuse otherwise.
3. Without `SVGA_CAP_DISPLAY_TOPOLOGY` the host assumes the guest uses its own layout: step 2 uses width and height of the bounding
   box of all active displays (max of x + width, max of y + height) with the framebuffer's pitch, and nothing more is written (if no
   display is active, nothing is written at all). With it, step 2 uses the size and pitch of the first active display's
   framebuffer, then: write `SVGA_REG_NUM_GUEST_DISPLAYS` = number of active displays (1 if there are none, so something is shown);
   for each active display *i*: `DISPLAY_ID` = *i*, `DISPLAY_IS_PRIMARY` = (*i* == 0), `DISPLAY_POSITION_X/Y` = its position,
   `DISPLAY_WIDTH/HEIGHT` = its mode size.
4. Read `SVGA_REG_FB_OFFSET` and `SVGA_REG_BYTES_PER_LINE` (and, without PITCHLOCK, take the pitch from the latter): the device
   shows VRAM from `FB_OFFSET` with that pitch (5.2; `svga_interface.txt`). The guest cannot choose the offset; it must draw where
   the device says. Linux assumes 0, which is what QEMU and VirtualBox report. Unless `SVGA_REG_TRACES` = 1, the guest reports
   changes with `SVGA_CMD_UPDATE` (1) {x, y, width, height}.

Other legacy rules (`svga_interface.txt`): writing `ENABLE` = 0 before and 1 after the mode registers avoids showing intermediate
states; after `ENABLE` = 0 the VGA registers must be reprogrammed to get a VGA mode back. With `SVGA_CAP_8BIT_EMULATION`,
`BITS_PER_PIXEL` accepts only 8 or `HOST_BITS_PER_PIXEL`. In a pseudocolor (8-bit) mode, palette entries 0 .. 2^`DEPTH` - 1 are
used, and the device redraws from the palette only on `UPDATE` (or with traces). Mixing the legacy multi-monitor registers with
screen objects is not allowed (VMware `svga_reg.h` (2021)).

Legacy 2D commands (VMware `svga_reg.h` (2021); `svga_interface.txt`):

- `UPDATE` (1) {x, y, width, height}: the device copies that rectangle from VRAM + `FB_OFFSET` to the host screen. No negative
  coordinates. Not needed when `TRACES` = 1. `UPDATE_VERBOSE` (25) adds a reason cookie and is for VMware's own drivers.
- `RECT_COPY` (3) {srcX, srcY, destX, destY, width, height}, with `SVGA_CAP_RECT_COPY`: copies a rectangle inside the framebuffer
  and to every screen that shows it. `RECT_ROP_COPY` (14) has the same body plus `rop`, which must be `SVGA_ROP_COPY` (3); it exists
  only for compatibility.
- `RECT_FILL` (2) and capability bit 0 (`SVGA_CAP_RECT_FILL`): `svga_interface.txt` (2009, "Capabilities") still lists
  `RECT_FILL`, the `RECT_ROP_*` and bitmap/pixmap/glyph commands with their capability bits, but notes that many are deprecated and
  that the glyph, bitmap and pixmap ones are no longer implemented by VMware products, and none of the VMware headers (2009 SDK, 2015, 2021) defines their ids or bits any
  more; the values 2 and bit 0 come from QEMU's own definitions (`vmware_vga.c`), which still executes `RECT_FILL`. A driver for a
  VMware host does not send them.
- `FRONT_ROP_FILL` (29) {color (framebuffer format), x, y, width, height, rop = `SVGA_ROP_COPY`}, with FIFO flag `ACCELFRONT`: a hint
  that the guest has just filled the rectangle with one colour, so the host may skip reading those pixels (useful for remote
  displays). The guest must still write the pixels itself.
- `ESCAPE` (33) {nsid, size} + `size` bytes: a namespaced extension (13.1).
- `NOP` (45) does nothing. `NOP_ERROR` (46) has no body; the header gives no description, and by its name it is a no-operation that
  completes with an error, which makes it a convenient way to test command-buffer error recovery (Linux and Mesa do not send it).

### 12.3 Screen objects

`SVGA_CMD_DEFINE_SCREEN` (34) carries an `SVGAScreenObject` (44 bytes):

| Offset | Field | Value |
|---|---|---|
| 0 | structSize | 44 |
| 4 | id | 0..7 |
| 8 | flags | `SVGA_SCREEN_HAS_ROOT` 0x1 (always), `IS_PRIMARY` 0x2 (unit 0), `FULLSCREEN_HINT` 0x4, `DEACTIVATE` 0x8, `BLANKING` 0x10 |
| 12 | size.width, size.height | screen size |
| 20 | root.x, root.y | position in the virtual desktop (signed) |
| 28 | backingStore.ptr | `SVGAGuestPtr` {`SVGA_GMR_FRAMEBUFFER`, VRAM offset} |
| 36 | backingStore.pitch | width * 4 |
| 40 | cloneCount | 0 |

Presenting:

- From a guest buffer: `SVGA_CMD_DEFINE_GMRFB` (36) {ptr (`SVGAGuestPtr` to the image, VRAM or GMR), bytesPerLine, format
  {bitsPerPixel 32, colorDepth 24}}, then `SVGA_CMD_BLIT_GMRFB_TO_SCREEN` (37) {srcOrigin (in the GMRFB), destRect (screen
  coordinates), destScreenId} for each damaged rectangle.
- Readback: `SVGA_CMD_BLIT_SCREEN_TO_GMRFB` (38).
- From a 3D surface: `SVGA_3D_CMD_BLIT_SURFACE_TO_SCREEN` (1069) {srcImage, srcRect, destScreenId, destRect} + clip rectangles
  (`SVGASignedRect`, relative to destRect).
- Remove: `SVGA_CMD_DESTROY_SCREEN` (35) {screenId}, then sync.

Screen object rules (VMware `svga_reg.h` (2021), whose `SVGA_SCREEN_MUST_BE_SET` is the newer name of bit 0 `HAS_ROOT`):

- Screen ids are small integers from 0. Defining an existing id redefines it; the contents survive a resize.
- `DEACTIVATE`: the screen exists but its base layer loses its contents and shows black; its backing store is optional and
  ignored. `BLANKING`: shown black while the
  contents are kept; it takes effect only on a screen that is not deactivated. `FULLSCREEN_HINT` is a hint flag with no further
  description (it replaces the deprecated overlay escape hint of the same name). `cloneCount` is a hint that the user wants the
  display cloned that many times; 0 means no cloning.
- The backing store (with `SVGA_CAP_SCREEN_OBJECT_2`) must be in VRAM (`SVGA_GMR_FRAMEBUFFER`), page-aligned, with a pitch of at
  least width * 4 (padding is allowed and recommended for alignment); the guest must not touch it while the screen exists, since it
  belongs to the device.
- Writing the legacy mode registers (`WIDTH`, `HEIGHT`, `BITS_PER_PIXEL`) destroys every screen except 0 and redefines screen 0 to
  the new mode.
- Guarantees: the host touches guest memory only through the DMA commands (blits, GMRFB); every DMA has finished reading before any
  later fence passes; blits take effect in FIFO order.

GMRFB and blits (same header):

- `DEFINE_GMRFB` formats: {bitsPerPixel, colorDepth} = {32, 24} BGRX, {24, 24} packed BGR, {16, 16} RGB 565, {16, 15} RGB 555. The
  GMRFB is undefined at reset; define it before the first blit.
- `BLIT_GMRFB_TO_SCREEN`: `destRect` is relative to the origin of screen `destScreenId`, and the 2021 header requires a valid
  screen id. The 2009 SDK header also allowed `destScreenId` = `SVGA_ID_INVALID` (virtual desktop coordinates, possibly spanning
  several screens); mainline Linux always names a screen, so a driver should too. The blit writes the screen's base layer (below
  cursor and overlays) and consumes any pending annotation.
- `BLIT_SCREEN_TO_GMRFB` {destOrigin, srcRect, srcScreenId}: reads one screen's base layer. The 2009 SDK header says it does not
  clip and fails unless the source rectangle lies entirely within one screen; the 2021 header says only that the screen id must be
  valid and that invalid parameters give undefined pixel values. Keep the rectangle inside the screen.
- `ANNOTATION_FILL` (39) {color (BGRX)} and `ANNOTATION_COPY` (40) {srcOrigin, srcScreenId}: device state consumed by the next
  blit to a screen. A fill annotation promises that every pixel of that blit has the given colour; a copy annotation promises that
  the blit equals a copy from another screen area. The device may ignore them and must still draw the blit correctly; they help
  when the display is sent over a network (SVGA SDK `svga_reg.h` (2009)). The 2021 header marks both as deprecated: new drivers
  should not send them and newer devices ignore them.
- `SVGASignedRect` is half-open: {left, top, right, bottom} covers left <= x < right.
- `BLIT_SURFACE_TO_SCREEN` (1069): the 2021 header requires the destination to lie within one screen and the source to be mip 0,
  face 0, and allows scaling (source and destination sizes may differ; the filter is not specified). The 2009 SDK header also allowed
  `destScreenId` = `SVGA_ID_INVALID` (virtual coordinates); mainline Linux always names a screen. An empty clip list means no
  clipping.

### 12.4 Screen targets

1. Create a surface with the `SVGA3D_SURFACE_SCREENTARGET` flag; the flag is required for binding (VMware `svga3d_types.h`
   (2021)). Linux uses P8 (8 bpp), R5G6B5 (16 bpp), and B8G8R8X8_UNORM (32 bpp, SM 4 devices) or X8R8G8B8 (32 bpp otherwise). No
   source lists which other formats a screen target accepts (open gap, section 19), so a driver stays with these. VirtualBox requires
   a 2D texture with the flag, face 0 and mip 0.
2. `SVGA_3D_CMD_DEFINE_GB_SCREENTARGET` (1124) {stid, width, height, xRoot, yRoot, flags (`SVGA_STFLAG_PRIMARY` 0x1 for stid 0),
   dpi 0}.
3. `BIND_GB_SCREENTARGET` (1126) {stid, image {sid, face 0, mipmap 0}}. Binding `SVGA3D_INVALID_ID` blanks it.
4. For each damaged area: `UPDATE_GB_SCREENTARGET` (1127) {stid, rect {x, y, w, h}}.
5. `DESTROY_GB_SCREENTARGET` (1125) {stid}, then sync.

When the guest renders into a plain buffer object instead of a surface, Linux copies the pixels into the screen target surface's
backing MOB on the CPU, sends `UPDATE_GB_IMAGE` for the damaged box, then `UPDATE_GB_SCREENTARGET`. When the framebuffer is a
different surface, it sends `SURFACE_COPY` (1042) {src image, dst image} + copy boxes into the screen target surface first.

### 12.5 Cursor

Image:

- Cursor MOB (MOBs usable and `SVGA_CAP2_CURSOR_MOB`): a MOB holding `SVGAGBCursorHeader` {type, header {hotspotX, hotspotY,
  width, height}, sizeInBytes} followed by width * height 32-bit ARGB pixels. Linux zeroes the header, sets type =
  `SVGA_ALPHA_CURSOR` (1) and sizeInBytes = width * height * 4, writes the pixels, then writes `SVGA_REG_CURSOR_MOBID` = mobid. The
  MOB is created and its definition fenced before first use. Linux checks the MOB size against `SVGA_REG_MOB_MAX_SIZE` and width
  and height against `SVGA_REG_CURSOR_MAX_DIMENSION`; `SVGA_REG_CURSOR_MAX_BYTE_SIZE` also exists but Linux does not read it. Linux
  keeps up to 3 cursor MOBs per plane for re-use rather than allocating one per image. The header also defines type
  `SVGA_COLOR_CURSOR` (0) with an `SVGAGBColorCursorHeader` {hotspotX, hotspotY, width, height, andMaskDepth, xorMaskDepth}
  followed by AND and XOR masks laid out as for `DEFINE_CURSOR` below ([Svga.Structures.md](Svga.Structures.md); VMware
  `svga_reg.h` (2021) says both header forms are for cursor MOBs only); Linux uses only the alpha type.
- MOBs usable but no `CURSOR_MOB`: `SVGA_CMD_DEFINE_ALPHA_CURSOR` (22) {id = 0, hotspotX, hotspotY, width, height} + width * height
  ARGB pixels. Linux limits it to `SVGA_MAX_CURSOR_CMD_DIMENSION` (1024) per side and `SVGA_MAX_CURSOR_CMD_BYTES` (40 KiB) of
  pixels, and, when submitting through command buffers, to `SVGA_CB_MAX_COMMAND_SIZE` minus the 24-byte command (id + body).
- Without MOBs, Linux shows a cursor only through surface snooping (below). The device itself does not tie
  `DEFINE_ALPHA_CURSOR` to MOBs: the VMware headers make it available whenever `SVGA_CAP_ALPHA_CURSOR` is set (VMware `svga_reg.h`
  (2021)), the SVGA SDK reference driver uses it on FIFO-only devices, and VirtualBox offers the cap with or without 3D. Its
  pixels are 32-bit BGRA, the top 8 bits being alpha, with premultiplied alpha (`svga_interface.txt`, "Cursor"), and `id` must be
  0. `svga_interface.txt` calls cursor bypass 3 (image by command, position in FIFO registers) the only mechanism a new driver
  needs. QEMU accepts the command but
  ignores it.
- Oldest form, `SVGA_CMD_DEFINE_CURSOR` (19), with `SVGA_CAP_CURSOR`: {id = 0, hotspotX, hotspotY, width, height, andMaskDepth,
  xorMaskDepth} followed by the AND mask and then the XOR mask. Each mask depth is 1 or the current `BITS_PER_PIXEL`; each scanline
  of each mask is padded to a multiple of 32 bits, so a mask occupies height * ceil(width * depth / 32) * 4 bytes. The pixel shown
  follows the usual AND/XOR rule (screen AND andMask XOR xorMask) (VMware `svga_reg.h` (2021) for the layout; the combining rule is
  the conventional one the mask names imply, not stated there).

Position, in order of preference:

1. `SVGA_CAP2_EXTRA_REGS`: write `CURSOR4_X`, `CURSOR4_Y`, `CURSOR4_SCREEN_ID` = `SVGA3D_INVALID_ID` (global coordinates),
   `CURSOR4_ON`, then `CURSOR4_SUBMIT` = 1.
2. `SVGA_FIFO_CAP_CURSOR_BYPASS_3`: FIFO `CURSOR_ON`, `CURSOR_X`, `CURSOR_Y`, then increment FIFO `CURSOR_COUNT`.
3. Otherwise `SVGA_REG_CURSOR_X`, `SVGA_REG_CURSOR_Y`, `SVGA_REG_CURSOR_ON`.

Position = CRTC position + screen root + hotspot (the registers take the hotspot location, not the image corner). Linux makes each
of these register sequences under one lock, since the device reads them as a group.

Linux also intercepts legacy `SURFACE_DMA` uploads to a 64x64 `A8R8G8B8` cursor surface ("snooping") to rebuild the image for
user space that defines cursors as 3D surfaces; this is a driver technique, not a device feature.

## 13. Video and other engines

### 13.1 Video overlay

Linux offers the overlay only when the FIFO capabilities have both `SVGA_FIFO_CAP_VIDEO` and `SVGA_FIFO_CAP_ESCAPE` (so never on
SVGA3, which has no FIFO). The header allows up to `SVGA_NUM_OVERLAY_UNITS` = 32 streams; Linux uses only stream 0. Streams are
programmed with `SVGA_CMD_ESCAPE` (33) {nsid = `SVGA_ESCAPE_NSID_VMWARE` (0), size} followed by `size` bytes:

1. Set registers: `SVGA_ESCAPE_VMWARE_VIDEO_SET_REGS` (0x00020001) payload = {cmdType, streamId} + {registerId, value}[n];
   `size` = 8 * (n + 1).
2. Flush (apply): `SVGA_ESCAPE_VMWARE_VIDEO_FLUSH` (0x00020002) {cmdType, streamId}; `size` = 8.

Linux sends both escapes in one reservation (SET_REGS, then FLUSH).

Registers (ids 0..20): ENABLED, FLAGS (`SVGA_VIDEO_FLAG_COLORKEY` 0x1), DATA_OFFSET, FORMAT (FourCC: YV12 0x32315659, YUY2
0x32595559, UYVY 0x59565955), COLORKEY (low 24 bits), SIZE, WIDTH, HEIGHT, SRC_X, SRC_Y, SRC_WIDTH, SRC_HEIGHT, DST_X, DST_Y,
DST_WIDTH, DST_HEIGHT, PITCH_1, PITCH_2, PITCH_3, DATA_GMRID, DST_SCREEN_ID. The source buffer is at DATA_GMRID + DATA_OFFSET
(Linux: the buffer is pinned in VRAM on the legacy unit, and in VRAM or a GMR otherwise; DATA_GMRID is `SVGA_GMR_FRAMEBUFFER` or
the GMR id). With screen objects all 21 registers are sent, DST_SCREEN_ID = `SVGA_ID_INVALID` (0xFFFFFFFF, meaning the destination
is in global coordinates); on the legacy unit only up to PITCH_3. To stop a stream send a SET_REGS escape with the one item
ENABLED = 0, then FLUSH. Linux takes SIZE, the pitches and the plane offsets from user space as they are.

Plane layout the host expects (VMware `svga_overlay.h`, function `VMwareVideoGetAttributes`, same in the 2009 SVGA SDK copy and the
2021 VirtualBox copy); w and h are the stream's WIDTH and HEIGHT:

1. Round w up to even. For YV12 also round h up to even.
2. YV12 (three planes): PITCH_1 = w, PITCH_2 = PITCH_3 = w / 2. Plane offsets from DATA_OFFSET: 0, w * h, and w * h + (w / 2) *
   (h / 2). SIZE = w * h + 2 * (w / 2) * (h / 2).
3. YUY2 and UYVY (one plane): PITCH_1 = 2 * w; SIZE = 2 * w * h.

The overlay register list in VMware `svga_reg.h` (2009 SDK and 2021) marks the SIZE register deprecated, makes DATA_GMRID default to `SVGA_GMR_FRAMEBUFFER` and DST_SCREEN_ID default to
virtual coordinates when they are not written, and takes DST_X/DST_Y as signed. Colour key: with `SVGA_VIDEO_FLAG_COLORKEY` the
video shows only where the destination pixels equal COLORKEY (the behaviour the SVGA SDK examples `video-formats` and
`screen-render-test` rely on; no header states it). Those examples note host quirks of that era: the first flush of a stream may
not appear (`screen-render-test` flushes twice to work around legacy back ends), and when the host uses a
hardware overlay rather than its software path it applies the colour key even without the flag. Escape major numbers in the VMware
namespace: 1 log, 2 video, 3 hint; the hint escape `HINT_FULLSCREEN` is deprecated in favour of the screen object flag.

### 13.2 Hypervisor backdoor and RPC

Not a PCI resource, but every VMware guest driver uses it (`vmwgfx_msg.c`, `vmwgfx_msg_arm64.h`, `arch/x86/include/asm/vmware.h`).

Low-bandwidth (LB) call on x86:

| Register | In | Out |
|---|---|---|
| EAX | magic 0x564D5868 | result 0 |
| EBX | argument 1 | result 1 |
| ECX | command (low 16 bits) \| sub-command << 16 | result 2 (status in the high 16 bits for the message channel) |
| EDX | argument 3 \| port 0x5658 in the low 16 bits | result 3 |
| ESI, EDI | arguments 4 and 5 | results 4 and 5 |

- Trigger: `in eax, dx` with DX = 0x5658. When CPUID leaf 0x40000010 ECX bit 1 (VMCALL) or bit 0 (VMMCALL) is set, `vmcall` or
  `vmmcall` may be used instead; then the low 16 bits of EDX carry flags instead of the port: bit 0 high-bandwidth, bit 1 output
  direction (both 0 for an LB call). Linux picks the method once at boot.
- Intel TDX guests (x86-64 only; `arch/x86/include/asm/vmware.h`, `arch/x86/kernel/cpu/vmware.c`) cannot use I/O ports or
  `vmcall` directly and issue a `TDG.VP.VMCALL` instead, with R10 = 0x1AF7E4909 (VMware vendor leaf), R11 = 1 (hypercall
  function), R12 = magic (argument 0), RBX = argument 1, R13 = command (argument 2, which must fit the mask 0xF007F), RDX, RSI, RDI
  = arguments 3 to 5, and R15 = 0 (the caller's CPL). Results come back in R12 (result 0), RBX, R13, RDX, RSI and RDI. Only LB calls
  exist on this path; HB transfers are never used with TDX.
- High-bandwidth (HB) transfer, I/O port only (Linux never uses HB with memory encryption, since the host cannot read encrypted
  memory): DX = 0x5659 (port | HB bit), EBX = (`SUCCESS` << 16) | 0, ECX = byte count, high 16 bits of EDX = channel id.
  - Output: `rep outsb` with ESI = message address, EDI = cookie low, EBP = cookie high.
  - Input: `rep insb` with ESI = cookie high, EDI = buffer address, EBP = cookie low.
  - The status comes back in EBX (high 16 bits).
- arm64 ("VMware x86 I/O space virtualization on arm", open-vm-tools `backdoor_def.h`): the guest emulates the x86 I/O
  instruction it would have executed. X0..X6 carry RAX, RBX, RCX, RDX, RSI, RDI, RBP. W7 encodes the instruction:

  | Bits | Field | Values |
  |---|---|---|
  | 1:0 | access size | 00 1 byte, 01 2 bytes, 10 4 bytes, 11 invalid |
  | 2 | direction | 1 = read (IN, INS), 0 = write (OUT, OUTS) |
  | 4:3 | instruction | 00 IN/OUT with an immediate port in W7 bits 12:5; 01 IN/OUT with the port in DX (W3 bits 15:0); 10 INS/OUTS without REP; 11 REP INS/OUTS |
  | 5 | direction flag | for the two string forms: the x86 DF bit |
  | other | reserved | 0 |

  X7 bits 63:32 hold 0x86. Linux's names map onto this: its "WITH" bit is bit 3 and its "STR" bit is bit 4, so an LB call
  (X7 = 0x86_0000_000E) is a 4-byte IN with the port in DX, and HB output (0x18) and input (0x1C) are byte-sized REP OUTS and REP INS.
  Trigger instructions, in order of preference: `HVC #0x86` from EL1; `MRS XZR, MDCCSR_EL0` from EL0 or EL1 (the preferred form at
  EL0, and the one Linux uses); `BRK #0x86` only when the VM sets `monitor_control.hv_hypercall`. The design goal is to behave like
  the x86 I/O instructions, including unaligned buffers and use from EL0.

Message channel (RPC), command 30 with the sub-command in the high 16 bits of ECX. Every call after OPEN passes EDX = channel id
<< 16 (| port), ESI = cookie high and EDI = cookie low; success means bit `SUCCESS` in the high 16 bits of the status register
(ECX unless stated):

1. OPEN (0): EBX = 0x49435052 ("RPCI") | 0x80000000 (cookie flag). Returns the channel id in the high 16 bits of EDX and the
   cookies in ESI (high) and EDI (low).
2. SENDSIZE (1): EBX = message length. The status may include `HB` (0x80): the payload may then go in one HB transfer.
3. Payload: one HB output transfer, or SENDPAYLOAD (2) repeated with EBX = the next 4 bytes (little-endian, zero-padded at the
   end); stop when the status loses `SUCCESS`. An HB transfer returns its status in EBX.
4. Reply: RECVSIZE (3) with EBX = 0. If the status lacks `DORECV` (0x2) there is no reply; otherwise EBX = reply length.
5. Reply payload: one HB input transfer, or RECVPAYLOAD (4) repeated with EBX = `SUCCESS`, each returning 4 bytes in EBX.
6. RECVSTATUS (5) with EBX = `SUCCESS` acknowledges the reply.
7. CLOSE (6).

Status bits: `SUCCESS` 0x1, `DORECV` 0x2, `CPT` 0x10 (a checkpoint interrupted the transfer: restart from SENDSIZE or RECVSIZE),
`HB` 0x80. Linux retries up to 3 times on `CPT`.

Linux uses the channel for "log ..." messages and "info-get ..." guest-info queries, and command 85 (LB, EBX = argument) for
mksGuestStats performance counters (sub-commands RESET 0, ADD_PPN 1, REMOVE_PPN 2, argument = page frame number).

No video decode, copy or compute engine exists apart from the 3D device's own commands (`DX_DISPATCH` for compute). No VMware
header in any of the sources defines a video decode or video processor command: the mainline headers have only the CAP2 bit
`VIDEO_BLT` (0x10000) and the limit `SVGA3D_MAX_VIDEOPROCESSOR_SAMPLERS`, and the 2021 header lacks the bit. VirtualBox defines its
own video commands from id 1000000 up (`VBSVGA_3D_CMD_DX_VIDEO_*`, a private extension behind its `VBSVGA3D_CAP_VIDEO` capability),
which a VMware host does not understand. What `VIDEO_BLT` enables on a VMware host is an open gap (section 19).

## 14. Interrupts

Status and mask share the `SVGA_IRQFLAG_*` bits:

| Bit | Value | Flag | Raised when |
|---|---|---|---|
| 0 | 0x1 | ANY_FENCE | any `SVGA_CMD_FENCE` passed |
| 1 | 0x2 | FIFO_PROGRESS | the device consumed FIFO commands (space freed) |
| 2 | 0x4 | FENCE_GOAL | a fence equal to FIFO `SVGA_FIFO_FENCE_GOAL` was passed (10.4) |
| 3 | 0x8 | COMMAND_BUFFER | a command buffer completed (without `NO_IRQ`) |
| 4 | 0x10 | ERROR | a command buffer completed with an error |
| 5 | 0x20 | REG_FENCE_GOAL | the fence reached `SVGA_REG_FENCE_GOAL` (with `SVGA_CAP2_EXTRA_REGS`) |
| 6 | 0x40 | MOB_FENCE | defined only in Mesa's header, beside `SVGA_MOB_FENCE_FLAG_IRQ`; by its name raised by a MOB fence carrying that flag, but no command id exists to send one (10.4, section 19) |

Handler order (`vmwgfx_irq.c`):

1. Read the status (SVGA II: 32-bit port `BAR0 + 8`; SVGA3: `SVGA_REG_IRQ_STATUS`). If it is 0 the interrupt was not ours.
2. Write the same value back to acknowledge.
3. Mask with the flags currently enabled in software.
4. FIFO_PROGRESS: wake writers waiting for FIFO space.
5. ANY_FENCE, or the fence-goal flag in use: read the fence value and signal completed fences.
6. COMMAND_BUFFER or ERROR: process command buffer completions and errors (10.3).

Enabling a flag: acknowledge that flag in the status register first (write it), then set it in `SVGA_REG_IRQMASK`. Disabling: clear
it in `SVGA_REG_IRQMASK`. Linux keeps per-flag reference counts and only enables FIFO_PROGRESS, ANY_FENCE/FENCE_GOAL and
COMMAND_BUFFER while someone waits; ERROR stays enabled while command buffers are in use.

## 15. Power, clocks, thermal, reset

There are no clocks, thermal sensors or power states. Suspend and resume (`vmwgfx_drv.c`):

1. Suspend to disk (Linux `vmw_pm_freeze`): turn the display units off, evict every device object to guest memory (read back
   contexts, COTables and surfaces, unbind and destroy their device ids), release the pool and take down the OTables (7.2 step 2),
   stop fence processing, write `SVGA_REG_ENABLE` = ENABLE | HIDE, then do 7.2 steps 3 to 5. Linux refuses to hibernate while 3D
   objects it cannot evict are still alive. Suspend to RAM (`vmw_pm_suspend`) only saves PCI state and enters D3hot, leaving the device
   state alone, so Linux relies on the host keeping the device's state (registers, OTables, MOBs, contexts) across the guest's S3.
   No source states that the host does so; it is listed under "Needs a hardware test" in section 19, and a driver that wants to be
   safe treats suspend to RAM like suspend to disk.
2. Resume (`vmw_pm_restore`): negotiate `SVGA_REG_ID` again (7.1 step 2), repeat 7.1 steps 14 to 18 (device enable, command
   buffers, OTables, pool, dummy query buffer; Linux does not rewrite the driver id), write `SVGA_REG_ENABLE` = ENABLE, restart
   fence processing, and restore the display configuration.
   Objects are re-defined and re-bound from their guest copies when next used.

Hang detection: the device does not hang in the hardware sense, but a guest waits with a timeout (Linux: 3 s for FIFO space and
for display synchronisation, 5 s as the default fence wait, 10 s for command buffers to drain) and logs the failure. A command error is
reported per buffer (10.3). `SVGA_FIFO_DEAD` (with `SVGA_FIFO_CAP_DEAD`) is not a hang indicator: the host writes an arbitrary
value there and drivers must not use it (VMware `svga_reg.h` (2021)).

## 16. Quirks and workarounds

- **Two header versions**: Linux's `device_include` copy is older than Mesa's: Mesa adds `SVGA_IRQFLAG_MOB_FENCE` (and moves
  `SVGA_IRQFLAG_MAX` from 1 << 6 to 1 << 7), CAP2 bits 0x20000..0x100000, the ALPHA3D cursor structures,
  `SVGA3dCmdDXMobFenceWithFlags`, `SVGA_MOB_FENCE_FLAG_IRQ`, signature component types and `SVGA3D_RESERVED_ID`, and its
  `SVGA_3D_CMD_MAX` is 1304 against Linux's 1303, although the last defined command (1291) is the same in both. Linux alone has
  the `SVGA3D_MIN/MAX_SBX_DATA_SIZE` limits. Both copies have their comments stripped. Values that exist in both agree.
- **FIFO_CAP bit 8** has two names, `SVGA_FIFO_CAP_GMR2` and `SVGA_FIFO_CAP_3D_HWVERSION_REVISED`; test it for both meanings.
- **SVGA_FIFO_CAP_RESERVE missing**: the guest must publish commands one dword at a time (10.2).
- **FIFO registers beyond MIN**: a FIFO register at index *i* only exists when FIFO `MIN` > 4 *i*. Check before using
  3D_HWVERSION, fences or cursor bypass 3.
- **Pitchlock required**: Linux refuses devices with neither `SVGA_CAP_PITCHLOCK`, `SVGA_CAP_DISPLAY_TOPOLOGY` nor
  `SVGA_FIFO_CAP_PITCHLOCK`, because the pitch cannot be fixed otherwise.
- **SVGA3 has no FIFO**: 2D commands, fences and everything else go through command buffers; `SVGA_REG_FENCE` and
  `SVGA_REG_IRQ_STATUS` replace the FIFO fence and the I/O status port. On arm64 only SVGA3 exists.
- **Command error handling** must skip exactly one command; a wrong size for a 2D command desynchronises the stream. Linux knows
  the sizes of only four 2D commands (UPDATE, DEFINE_GMRFB, BLIT_GMRFB_TO_SCREEN, BLIT_SCREEN_TO_GMRFB) and of every 3D command;
  when any other command fails it drops the rest of that buffer, restarts the context and sends a fence
  (`vmwgfx_execbuf.c`, `vmwgfx_cmdbuf.c`). A new driver should keep a size rule for every 2D command it emits.
- **OTable page-table depth**: Linux builds OTables with depth at most 1. A device accepts depth 2 in the OTable commands only with
  `SVGA_CAP2_OTABLE_PTDEPTH_2` (VMware `svga_reg.h` (2021)); MOBs themselves accept depth 2 always.
- **Legacy display unit has no 3D**: Linux disables 3D when it falls back to the legacy display unit.
- **Dumb buffers on SM 4 devices** use `B8G8R8X8_UNORM` instead of `X8R8G8B8` for 32 bpp scan-out.
- **Cursor hotspot**: registers take the hotspot location; screen objects add the screen root.
- **QEMU** (`hw/display/vmware_vga.c`, commit 7126e448): `-vga vmware` emulates a small SVGA II subset.
  - PCI 15AD:0405; BAR0 16 I/O ports, BAR1 VRAM and BAR2 a 64 KiB FIFO, both prefetchable memory. It accepts `SVGA_ID_0..2`.
  - Capabilities: `RECT_COPY`, `CURSOR`, `CURSOR_BYPASS`, `CURSOR_BYPASS_2`, and QEMU's own bit 0 `RECT_FILL`. No `PITCHLOCK`,
    `EXTENDED_FIFO`, `IRQMASK`, `DISPLAY_TOPOLOGY`, `GMR`/`GMR2`, `3D`, command buffers or FIFO capabilities, and no interrupt.
  - Registers: `FB_OFFSET` 0, `BYTES_PER_LINE` the surface stride, `MAX_WIDTH` 2368 and `MAX_HEIGHT` 1770; `MEM_REGS`,
    `NUM_DISPLAYS`, `PITCHLOCK` and the palette read 0.
  - FIFO commands: `UPDATE`, `UPDATE_VERBOSE`, `RECT_FILL`, `RECT_COPY` and `DEFINE_CURSOR` are executed; `DEFINE_ALPHA_CURSOR` is
    parsed and ignored. `FENCE` and `FRONT_ROP_FILL` are consumed as a single word without their bodies, so their arguments would
    be read as the next command ids: never send them to this device (it has no `FIFO_CAP_FENCE` or `ACCELFRONT` anyway). QEMU
    checks that `MIN` >= 16,
    `MAX` - `MIN` >= 10 KiB and that both are 4-byte aligned before it reads the FIFO.
  - Consequence: Linux's vmwgfx refuses this device (no pitch lock). A driver that should also run on QEMU needs a path with only
    the FIFO, the legacy registers, `UPDATE` and a pitch taken from `BYTES_PER_LINE`, and must not wait for fences or interrupts.

## 17. Kernel-to-user interface

The full ioctl and structure list is generated in [Svga.Uapi.md](Svga.Uapi.md). Summary of the design:

- `GET_PARAM` exposes the device: `HW_CAPS`, `HW_CAPS2`, `FIFO_CAPS`, `3D`, `MAX_FB_SIZE` (= `MAX_PRIMARY_MEM`),
  `FIFO_HW_VERSION` (`SVGA3D_HWVERSION_WS8_B1` on guest-backed devices), `MAX_SURF_MEMORY`, `MAX_MOB_MEMORY`, `MAX_MOB_SIZE`,
  `SCREEN_TARGET`, `DX`, `SM4_1`, `SM5`, `GL43`, `DEVICE_ID`, `NUM_STREAMS`, `NUM_FREE_STREAMS`, `3D_CAPS_SIZE`.
- `GET_3D_CAP` copies the devcaps out. For a "gb aware" client (one that asked for `MAX_MOB_MEMORY`) on a guest-backed device it
  is a plain array of `SVGA3D_DEVCAP_MAX` 32-bit values indexed by devcap number; otherwise it is the legacy FIFO caps record
  format: a header {length in dwords, type `SVGA3D_FIFO_CAPS_RECORD_DEVCAPS` = 0x100} followed by {index, value} pairs (on a FIFO
  device: a copy of FIFO words 32..287, where the record with the highest type wins).
- Objects (contexts, surfaces, GB surfaces, shaders, stream outputs, buffers) are created by ioctls that return handles; the kernel
  chooses device ids. User command streams (`EXECBUF`) refer to handles, and the kernel rewrites them into device ids, validates
  every 3D command against a table (user-allowed, legacy-only, guest-backed-only; see the Kernel column of
  [Svga.Commands.md](Svga.Commands.md)), and rejects all 2D commands from user space.
- Fences: `EXECBUF` returns a fence handle; `FENCE_WAIT`, `FENCE_SIGNALED`, `FENCE_UNREF`, `FENCE_EVENT`.
- Display helpers: `UPDATE_LAYOUT`, `PRESENT`, `PRESENT_READBACK`, overlay `CONTROL_STREAM`, `CLAIM_STREAM`, `UNREF_STREAM`,
  `CURSOR_BYPASS`.
- `MSG` passes "log"/"info" strings to the backdoor; `MKSSTAT_*` manage mksGuestStats pages.

Mesa's user-side protocol: the vgpu9 driver creates shaders with the kernel `CREATE_SHADER` ioctl (the kernel sends
`DEFINE_GB_SHADER` and `BIND_GB_SHADER`); the vgpu10 driver puts code and signature into a buffer and emits `DX_DEFINE_SHADER` and
`DX_BIND_SHADER` itself in the command stream.

## 18. Implementation checklist

1. **PCI and registers**: map BARs for both IDs, implement the two register access paths, negotiate the ID, print CAPABILITIES,
   CAP2, VRAM_SIZE, MEM_SIZE. Test in a VMware guest (both a Workstation VM with SVGA II on x86 and, if available, an SVGA3 VM;
   QEMU covers SVGA II 2D only).
2. **Legacy framebuffer**: ENABLE, WIDTH/HEIGHT/BITS_PER_PIXEL, PITCHLOCK, DEPTH check; draw into VRAM; with TRACES = 1 the image
   must appear without update commands.
3. **FIFO**: set-up sequence, reservation with and without `FIFO_CAP_RESERVE`, wrap-around, ping/SYNC. Test with a stream of
   `SVGA_CMD_UPDATE` commands larger than the FIFO and with TRACES = 0.
4. **Interrupts and fences**: IRQMASK, status ack, `SVGA_CMD_FENCE`, fence wrap at 2^24. Test that FIFO_PROGRESS wakes a full-FIFO
   writer and ANY_FENCE completes a waiter.
5. **Display topology and screen objects**: multi-monitor via topology registers, then `DEFINE_SCREEN`, `DEFINE_GMRFB`,
   `BLIT_GMRFB_TO_SCREEN`, `DESTROY_SCREEN`. Test hot-plugging monitors in the host UI (NUM_DISPLAYS changes).
6. **Cursor**: alpha cursor command, CURSOR4 registers or bypass 3, cursor MOB later.
7. **Command buffers**: header pool, START_STOP_CONTEXT on the device context, submission, completion scanning, QUEUE_FULL retry,
   error recovery (deliberately submit an invalid 3D command and check the following commands still run).
8. **GMR2** (legacy 3D and screen-object blits from guest memory).
9. **MOBs and OTables**: page-table builder for depths 0..2, OTable set-up and take-down. Test with a MOB > 2 MiB (depth 2).
10. **Screen targets**: GB surface with SCREENTARGET flag, define/bind/update, CPU upload with `UPDATE_GB_IMAGE`.
11. **Guest-backed 3D**: contexts, surfaces, shaders (SM 3 tokens), a clear and a triangle; queries.
12. **DX**: DX contexts, COTables with growth, views, state objects, VGPU10 shaders with signatures, draws; then SM 4.1/5 features
    (UAVs, compute, indirect draws) when DX2/DX3 are present.
13. **Overlay** (optional) and **backdoor messages** (optional, for host-side logging).
14. **Suspend/resume**: read back everything, take down OTables, restore registers; resume and redraw.

## 19. Open gaps

No statement in this document was checked on a VMware host. The facts come from the Linux and Mesa sources, the commented VMware
headers (2009 SDK, 2015, 2021), the VMware SVGA developer kit, VirtualBox's and QEMU's implementations, and open-vm-tools (section
2). Searched for every item below: all of those trees, the further header copies in igt-gpu-tools (`lib/svga/`, the same stripped
mainline headers), and web searches by register, capability and command name. The items that remain are
those none of these sources answers.

### No public source

Nothing public answers these, and a driver that uses the feature would need the answer. A driver that keeps to what the document
describes (the four screen-target formats; context 0 only, or context 1 without relying on its behaviour after a context-0 error)
works without it.

- **Screen target formats** (12.4): no source lists which formats besides P8, R5G6B5, X8R8G8B8 and B8G8R8X8_UNORM a screen target
  accepts. To settle: define a screen target surface in each candidate format on a VMware host and check the bind for
  `COMMAND_ERROR`.
- **Command buffer context 1 on an error in context 0** (10.3). `PREEMPT` returns only context-0 buffers and `START_STOP_CONTEXT`
  restarts both; whether queued context-1 buffers keep running while context 0 is stopped by an error is not stated. To settle: on
  a host with `HP_CMD_QUEUE`, queue a long context-0 buffer with a bad command and a context-1 buffer behind it, and see whether
  the context-1 buffer completes before the restart.

### Not needed by a driver

No public source describes these either, but a complete driver works without them: they are optional features that Linux and Mesa
do not use, host-side values a driver must not depend on, or cases where the document gives a rule that is correct whatever the
answer (noted in each item).

- **MSI-X vector per interrupt flag** (4, Interrupts). Unknown: whether a VMware host with several MSI-X vectors raises each
  `SVGA_IRQFLAG_*` on its own vector (Linux's build-time check of `IRQFLAG_MAX` against its vector count hints at that) or every flag
  on vector 0. VirtualBox has one vector. To settle: on a VMware VM with MSI-X, enable one flag at a time in `SVGA_REG_IRQMASK`,
  trigger it (a fence for `ANY_FENCE`, a command buffer for `COMMAND_BUFFER`, an invalid command for `ERROR`) and record which
  vector fires. If always vector 0, one handler suffices; if one per bit, a driver can skip reading the status for single-flag
  vectors. A handler that reads the full status on every vector is correct either way.
- **`SVGA_REG_CMD_PREPEND_LOW/HIGH` (53, 54)**. Only the name and the capability (`CMD_BUFFERS_2`, "prepend command buffer
  submission registers") are known. Unknown: what is prepended (a header address whose commands run before the next submitted
  buffer, by the name) and when it is consumed. To settle: on a host with `CMD_BUFFERS_2`, write the address of a buffer containing
  one `SVGA_CMD_FENCE` to the prepend registers, submit a normal buffer, and see whether the fence value appears before that
  buffer's own fence. VirtualBox reads 0.
- **`SVGA_REG_BLANK_SCREEN_TARGETS` (58) and `SVGA_REG_DEVEL_CAP` (60)**. Names only, no comment in any header; VirtualBox reads 0.
  `DEVEL_CAP` is by its name a development capability word (the backdoor capability query has a matching `DevelCaps` type);
  a driver must not depend on it. To settle `BLANK_SCREEN_TARGETS`: read it on a host with screen targets, write 1 with a bound
  screen target and see whether the screen goes black.
- **`SVGA_REG_FIFO_CAPS` (68) on a VMware SVGA3**. VirtualBox returns the FIFO capability bits it would put in FIFO word 4
  (`FENCE`, `PITCHLOCK`, `CURSOR_BYPASS_3`, `RESERVE`, `GMR2`/`3D_HWVERSION_REVISED`, `SCREEN_OBJECT_2`) on SVGA3 and 0 on SVGA II;
  no VMware source says what a VMware host returns. To settle: read it on a VMware SVGA3 VM.
- **`SVGA_REG_DIRTY_TRACKING` (83) and `SVGA_CAP2_DIRTY_TRACKING_REG`**. Only the values `PER_IMAGE` 0 and `PER_SURFACE` 1 are known.
  Unknown: whether the guest writes the granularity it tracks dirty data at, or the host reports the one it wants. To settle: read
  the register after reset, write 1, read back, and compare upload behaviour of `UPDATE_GB_IMAGE` versus `UPDATE_GB_SURFACE`.
- **`SVGA_REG_FENCE_GOAL` (84) on SVGA3**. Defined only in the mainline headers; the VMware 2021 header and VirtualBox have no
  register 84. Expected, by analogy with FIFO `FENCE_GOAL`: `SVGA_IRQFLAG_REG_FENCE_GOAL` fires when a fence equal to the register
  passes. Unknown whether the comparison is equality or "reached or passed". To settle: write a goal, emit fences goal-1, goal+1
  (skipping goal) and see whether the interrupt fires.
- **MOB fences with flags** (10.4): `SVGA3dCmdDXMobFenceWithFlags`, `SVGA_MOB_FENCE_FLAG_IRQ`, `SVGA_IRQFLAG_MOB_FENCE` and
  `SVGA_CAP2_MOB_FENCE_WITH_FLAGS` exist only in Mesa's header, with no command id. Nothing can be sent until a header with the id
  is published.
- **`SVGA_CAP2_MOBFMT_16K_PT64` and guest page size** (4, 9.3). The MOB formats are defined for 4 KiB pages; the bit's name
  suggests a page-table format for 16 KiB pages, but there is no `SVGA3D_MOBFMT_*` value for it in any header. Linux computes page
  numbers with the kernel page shift, which is 12 on every configuration it supports here. A driver uses 4 KiB page numbers (split
  larger pages into 4 KiB entries). To settle: an arm64 VMware host that sets the bit, and a header that defines the format.
- **`SVGA_CAP2_CURSOR_MOB_ALPHA3D`** and Mesa's ALPHA3D cursor structures: no description and no user. By the name, a cursor MOB
  whose image is a 3D surface; to settle, a newer commented header.
- **CAP2 bits `FRAME_TYPE` 0x800, `COTABLE_COPY` 0x1000, `TRACE_FULL_FB` 0x2000, `LO_STAGING` 0x8000, `VIDEO_BLT` 0x10000** (and the
  Mesa-only 0x20000..0x100000): names only. `COTABLE_COPY` goes with `DX_COPY_COTABLE_INTO_MOB` (10.5), whose behaviour is also
  undescribed (id 1265 is reserved in the 2021 header); `FRAME_TYPE` by its name with `SVGA3dFrameUpdateType` and
  `UPDATE_GB_SCREENTARGET_V2`; `VIDEO_BLT` with no command at all (13.2). Drivers must not rely on any of them.
- **Surface flag bits 41..43** ([Svga.Enums.md](Svga.Enums.md)): Mesa's masks name `RESTRICT_UPDATE`, `BIND_TENSOR` and
  `LO_STAGING`, which no header defines, so their positions are unknown. Leave bits 41 and up clear.
- **Commands with a layout but no described behaviour**: `LOGICOPS_*` (1259..1264, pixel semantics of each operation),
  `DX_SET_SHADER_IFACE`/`DX_BIND_SHADER_IFACE` (class linkage), `WRITE_ZERO_SURFACE`/`HINT_ZERO_SURFACE`,
  `ACTIVATE_SURFACE`/`DEACTIVATE_SURFACE`, `UPDATE_GB_SCREENTARGET_V2`/`_MOVE`, the `SCREEN_DMA` change-map format, and the
  effect of `REDEFINE_GB_MOB64` on objects bound to the MOB. The headers give layouts and names only; VirtualBox implements none of
  them; no driver sends them. A driver should not use them.
- **`SVGA_FIFO_RESERVED_UNKNOWN`** (5.4): a reservation sentinel whose use is not described.
- **`SVGA3D_MOBFMT_EMPTY` / `SVGA3D_MOB_EMPTY_BASE`** (9.3) and the exact behaviour of **`GB_MOB_FENCE`** (10.4): names and layouts
  only (VirtualBox implements only the 64-bit DX MOB fence). No driver uses them; fences through `SVGA_CMD_FENCE` suffice.


### Needs a hardware test

A source documents the expected behaviour (recorded in the section named), but only a run on a VMware host can confirm that
current hosts behave so.

- **Command buffers above 512 KiB without `SVGA_CAP2_CB_MAX_SIZE_4MB`** (5.3): VMware `svga_reg.h` (2021) says the device may
  process such a buffer or complete it with an error; VirtualBox returns `CB_HEADER_ERROR`. Test: submit a 1 MiB buffer of `NOP`s
  on a host without the bit and record the status.
- **Cache coherence on arm64** (4, PCI BARs): x86 needs no cache maintenance (FIFO and DMA are plain host memory accesses, SDK);
  no source states the arm64 rule. Test: on an arm64 VMware VM, submit command buffers from normal cacheable memory without cache
  maintenance and check for stale or corrupt commands; until then allocate them DMA-coherent as Linux does.
- **Device state across guest suspend to RAM** (15): Linux relies on the host keeping all device state while the guest is in S3.
  Test: suspend and resume a VMware VM with live 3D objects and check that the objects still render without re-creation.
- **Overlay quirks** (13.1): the 2009 SDK examples record that the first flush may not show and that a host using a hardware
  overlay applies the colour key unconditionally. Test on a current host with the SDK's `video-formats` sequence.
- **FIFO `BUSY` clearing** (10.2): the SDK and both headers describe the host clearing FIFO `BUSY` when it goes idle; Linux's
  doorbell relies on it. Test: write `SYNC`, wait for the queue to drain, and check that FIFO `BUSY` returns to 0.
- **Host limits**: object counts and memory sizes (`MOB_MAX_SIZE`, `GBOBJECT_MEM_SIZE_KB`, `MAX_PRIMARY_MEM`, `GMR_MAX_IDS`,
  `GMRS_MAX_PAGES`, `SCREENTARGET_MAX_*`, the devcaps) depend on the host version and the VM's configuration. VirtualBox reports
  `MOB_MAX_SIZE` = 128 MiB and `GBOBJECT_MEM_SIZE_KB` = 1 GiB; QEMU's maximum mode is 2368 x 1770. A driver must read the registers
  rather than assume values; recording them on Workstation, Fusion and ESXi VMs would give realistic test inputs.
