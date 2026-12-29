/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Host tests only: a model of a VMware SVGA device (docs/Hardware/VMware/Svga.md) as the unit reaches it: the register window (the SVGA II I/O BAR with
// index, value and IRQ status ports, or the SVGA3 MMIO BAR with register n at 4 n), and the SVGA II FIFO memory, whose commands it executes.
//
// Assumptions of this model (what it does where the document is silent or the real device is not observable):
//   - SVGA_REG_ID: a write of an id the device supports (up to `max_id`) is taken; any other write leaves the previous id (Svga.md 7.1 step 2 says the
//     driver reads back what was accepted, not what an unaccepted write does).
//   - A `dead` device answers every read with all-ones and ignores writes (a device that fell off the bus).
//   - The FIFO is processed when SVGA_REG_SYNC is written and when SVGA_REG_BUSY is read (the SDK says reading BUSY lets the host process commands),
//     at most `consume_limit` bytes per occasion (0: no limit) and only on one occasion in `process_one_in`; `stalled` stops processing entirely
//     (a locked-up device). process() always runs (it is the test's own hand on the device).
//   - The device consumes only whole commands: a command whose bytes are not all published (NEXT_CMD) waits, and so does everything while
//     SVGA_FIFO_RESERVED is non-zero. It never reads a byte the guest has not published.
//   - Commands executed: UPDATE (logged), FENCE (SVGA_FIFO_FENCE = id; SVGA_IRQFLAG_ANY_FENCE raised if unmasked), ESCAPE (logged), 3D headers
//     (logged by id). Any other 2D id puts the model in `command_error` and stops processing.
//   - At the end of every processing occasion that ran, the device goes back to sleep: FIFO BUSY (the doorbell word) is cleared, so the next ping
//     writes SVGA_REG_SYNC. SVGA_REG_BUSY reads 1 for `busy_reads` more reads, then 0 (1 while `stalled` with commands in the ring).
//   - Interrupts: a status bit is set only for a flag enabled in SVGA_REG_IRQMASK (the device "raises interrupts only for enabled flags", Svga.md 4).
//     When a bit becomes pending, `interrupt_line` is called after the register or FIFO access that caused it has returned, with the model's lock
//     released (`drop_interrupts`: the line is never pulled, a lost interrupt). FENCE_GOAL is raised when an executed fence equals FIFO FENCE_GOAL
//     (equality, Svga.md 10.4); `goal_only_without_any_fence` copies VirtualBox (no FENCE_GOAL while ANY_FENCE is enabled). On SVGA3,
//     REG_FENCE_GOAL is raised when a fence equals register 84 (the document's assumption by analogy; Svga.md 19).
//   - Command buffers (Svga.md 10.3): a COMMAND_LOW write submits the header at COMMAND_HIGH:LOW & ~0x3F. Guest memory is read and written through host
//     pointers (the addresses come from tests/DmaArena.hpp, whose device memory is 1:1); with `arena` set, every access must lie in a live device
//     allocation. Header checks (VMware svga_reg.h (2021) and VirtualBox): unknown flags, SVGA_CB_FLAG_MOB (unless `cb_mob_supported`), a non-zero
//     offset without CMD_BUFFERS_2, a dxContext without the DX flag, non-zero mustBeZero, or a length above 512 KiB (4 MiB with CB_MAX_SIZE_4MB) give
//     CB_HEADER_ERROR with ERROR | COMMAND_BUFFER; context 1 without HP_CMD_QUEUE and `submission_error_next` give SUBMISSION_ERROR; a context holding
//     32 buffers (or `queue_full_next`) gives QUEUE_FULL; all of these synchronously. Accepted buffers run in order during the submitting write when
//     their context is runnable and `cb_hold` is off, else at run_command_buffers(). A buffer runs whole (no buffer is ever half-way when the guest
//     looks), except with `stop_after_bytes`: the command starting at or after that offset is not run, the buffer completes PARTIAL_COMPLETE with
//     errorOffset there, and its queue stops (an ASYNC_STOP_QUEUE that arrived mid-buffer).
//     Commands run: FENCE, NOP, UPDATE, ESCAPE, DEFINE_GMR2, REMAP_GMR2 and any 3D header are executed (logged); NOP_ERROR and any other 2D id fail
//     with COMMAND_ERROR at their offset, ERROR | COMMAND_BUFFER, and the context stops. COMPLETED raises COMMAND_BUFFER unless SVGA_CB_FLAG_NO_IRQ.
//     The device context (0x3F) runs NOP, START_STOP_CONTEXT (context must be 0; starts or stops both), PREEMPT (context 0: every queued buffer comes
//     back PREEMPTED, those with id 0 kept when ignoreIDZero), and with HP_CMD_QUEUE START_QUEUE, ASYNC_STOP_QUEUE and EMPTY_CONTEXT_QUEUE (only while
//     the queue is stopped; the discarded buffers keep status NONE). Context 0 runs only while queues 0 and 1 are enabled, context 1 while queue 1 is.
//     Contexts start stopped (the driver must send START_STOP_CONTEXT). `refuse_device_context`: every device-context buffer fails.
//   - Guest memory objects (Svga.md 5.2, 9.2-9.4), whichever path the command came by: DEFINE_GMR2 (id below GMR_MAX_IDS, all regions together at most
//     GMRS_MAX_PAGES; numPages 0 destroys a defined region), REMAP_GMR2 (PPN32, PPN64, SINGLE_PPN; VIA_GMR is not modelled and is an error; slots in
//     range; every page a live device allocation), version-1 GMRs through GMR_ID / GMR_DESCRIPTOR (the chain walked during the write, every slot read
//     counted against GMR_MAX_DESCRIPTOR_LENGTH, a link in any slot followed), DEFINE_GB_MOB64 (the MOB table set, id below its entries, not defined
//     yet, size a non-zero multiple of 4 KiB and at most MOB_MAX_SIZE; the page table walked by the model's own reading of 9.3, PT_0/PT64_0 exactly one
//     page as VirtualBox requires), DESTROY_GB_MOB (defined; the page table and pages walked again, so memory the driver freed before the destroy ran is
//     caught by the arena), SET_OTABLE_BASE64 / SET_OTABLE_BASE (INVALID takes a table down; the MOB table may not go while MOBs are defined),
//     GROW_OTABLE (with CAP2_GROW_OTABLE; the new area must start with the old table's valid bytes). A violation is appended to `object_errors`; the
//     command still completes (the tests assert the list is empty or holds the expected entry).
//   - Surfaces (Svga.md 11.1). Guest-backed: DEFINE_GB_SURFACE V1-V4 (the surface table set, id below its entries, not yet defined), BIND_GB_SURFACE (a
//     defined MOB, or INVALID to unbind), UPDATE_GB_SURFACE / _IMAGE copy the whole backing MOB into the model's host copy, READBACK_GB_SURFACE /
//     _IMAGE / _IMAGE_PARTIAL copy the host copy back into the MOB (the image commands copy the whole backing: a superset of what they name), and
//     INVALIDATE_GB_SURFACE fills the host copy with 0xDD; all need a bound backing. DESTROY_GB_MOB of a MOB a surface is still bound to is an error.
//     Host-backed: SURFACE_DEFINE(_V2) (faces 1..5 zero unless CUBEMAP, which needs six equal counts; one SVGA3dSize per mip), SURFACE_DMA between the
//     host images and a GMR for formats of one-pixel blocks (rows of the box at srcy * pitch + srcx * bytes per pixel in the guest image, pitch 0 the
//     box row; depth 1 only; every byte inside the GMR and below maximumOffset; DMA flag bits other than 0 and 1 are an error), SURFACE_DESTROY.
//   - Display (Svga.md 12). VRAM is host memory of `vram_bytes`. Legacy: BITS_PER_PIXEL accepts only 8 or HOST_BITS_PER_PIXEL and only with
//     SVGA_CAP_8BIT_EMULATION; BYTES_PER_LINE reads SVGA_REG_PITCHLOCK, else FIFO PITCHLOCK (with the FIFO capability), else WIDTH * bpp / 8; DEPTH,
//     FB_OFFSET, the colour masks and NUM_DISPLAYS read what the config says. DISPLAY_ID selects the unit the DISPLAY_* writes go to (`topology`).
//     Writing WIDTH, HEIGHT or BITS_PER_PIXEL while a screen object exists is recorded as an error (the header forbids mixing the two). Screen objects:
//     DEFINE_SCREEN (structSize 44, id below 8, HAS_ROOT set, IS_PRIMARY only on 0; unless DEACTIVATE a backing store in VRAM, page-aligned, pitch at
//     least width * 4, not overlapping another screen's), DESTROY_SCREEN, DEFINE_GMRFB (the four formats; VRAM or a GMR; a GMRFB in VRAM that overlaps a
//     backing store is an error), BLIT_GMRFB_TO_SCREEN / BLIT_SCREEN_TO_GMRFB at 32 bpp (the rectangle inside the screen and the GMRFB; pixels copied
//     into or out of the screen's image). Screen targets: DEFINE_GB_SCREENTARGET (the screen-target OTable set, id below 8, not defined, within
//     SCREENTARGET_MAX, PRIMARY only on 0, dpi 0), BIND (INVALID, or a defined surface with SCREENTARGET at least the target's size and bound to a MOB),
//     UPDATE (the rectangle inside; copies the surface's host image, 4 bytes a pixel, into the target's image), DESTROY; destroying a surface a target
//     is bound to is an error. Cursor: DEFINE_ALPHA_CURSOR (id 0) and DEFINE_CURSOR (id 0, mask depths 1 or the current bpp) are parsed into
//     `cursor`; SVGA_REG_CURSOR_MOBID reads SVGAGBCursorHeader and the pixels out of the MOB; CURSOR4_SUBMIT = 1 latches the four CURSOR4 registers.
//   - On CONFIG_DONE = 1 the device checks MIN and MAX (4 KiB aligned not required; MIN < MAX, MAX <= memory) and publishes CAPABILITIES, FLAGS and the
//     3D hardware versions; `corrupt_readback` makes MIN read back as MAX (a broken device). The capability word is also published before CONFIG_DONE.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <array>
#include <deque>
#include <map>
#include <string>
#include <functional>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFifoMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"

namespace vmwsvgatest {

namespace reg = hardware::vmw_svga::reg;
namespace cmd = hardware::vmw_svga::cmd;
namespace def = hardware::vmw_svga::def;
using hardware::vmw_svga::Personality;

struct DeviceConfig {
  Personality personality = Personality::Svga2;
  uint32_t max_id = reg::kId2;
  uint32_t capabilities = reg::kCapExtendedFifo | reg::kCapIrqmask | reg::kCapGmr2 | reg::kCapGmr | reg::kCapScreenObject2 | reg::kCapTraces |
                          reg::kCapPitchlock | reg::kCap3d;
  uint32_t capabilities2 = 0;
  uint32_t vram_bytes = 16u << 20;
  uint32_t fifo_bytes = 256u * 1024;     // SVGA_REG_MEM_SIZE
  uint32_t fifo_memory_bytes = 256u * 1024;   // the BAR (at least fifo_bytes in a sane device)
  uint32_t mem_regs = 291;
  uint32_t fifo_capabilities = reg::kFifoCapFence | reg::kFifoCapReserve | reg::kFifoCapCursorBypass3 | reg::kFifoCapPitchlock;
  uint32_t hardware_version = reg::kHwversionWs8B1;
  uint32_t max_width = 8192, max_height = 8192;
  uint32_t width = 1024, height = 768;
  uint32_t memory_size = 512u << 20;     // SVGA_REG_MEMORY_SIZE
  uint32_t gmr_max_ids = 64, gmr_max_pages = 65536, gmr_descriptor_length = 4096;
  uint32_t gb_memory_kib = 1u << 20;
  uint32_t max_primary = 64u << 20, mob_max = 256u << 20;
  uint32_t st_max_width = 8192, st_max_height = 8192;
  uint32_t num_displays = 1;
  uint32_t fb_offset = 0;
  uint32_t depth = 24, host_bpp = 32;
  uint32_t red_mask = 0xFF0000, green_mask = 0xFF00, blue_mask = 0xFF;
  uint32_t cursor_max_dimension = 256, cursor_max_bytes = 0;
  std::vector<uint32_t> devcaps;         // SVGA_REG_DEV_CAP answers by index (missing indices read 0)
};

class FakeVmwSvgaDevice final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeVmwSvgaDevice(const DeviceConfig& config) : config_(config), fifo_(config.fifo_memory_bytes / 4, 0), fifo_port_(*this) {
    regs_.assign(reg::kRegTop + 16, 0);
    regs_[reg::kRegId] = reg::kId0;
    regs_[reg::kRegCapabilities] = config.capabilities;
    regs_[reg::kRegCap2] = config.capabilities2;
    regs_[reg::kRegVramSize] = config.vram_bytes;
    regs_[reg::kRegMemSize] = config.fifo_bytes;
    regs_[reg::kRegMemRegs] = config.mem_regs;
    regs_[reg::kRegMaxWidth] = config.max_width;
    regs_[reg::kRegMaxHeight] = config.max_height;
    regs_[reg::kRegWidth] = config.width;
    regs_[reg::kRegHeight] = config.height;
    regs_[reg::kRegMemorySize] = config.memory_size;
    regs_[reg::kRegGmrMaxIds] = config.gmr_max_ids;
    regs_[reg::kRegGmrsMaxPages] = config.gmr_max_pages;
    regs_[reg::kRegGmrMaxDescriptorLength] = config.gmr_descriptor_length;
    regs_[reg::kRegGbobjectMemSizeKb] = config.gb_memory_kib;
    regs_[reg::kRegSuggestedGbobjectMemSizeKb] = config.gb_memory_kib / 2;
    regs_[reg::kRegMaxPrimaryMem] = config.max_primary;
    regs_[reg::kRegMobMaxSize] = config.mob_max;
    regs_[reg::kRegScreentargetMaxWidth] = config.st_max_width;
    regs_[reg::kRegScreentargetMaxHeight] = config.st_max_height;
    regs_[reg::kRegEnable] = 0;
    regs_[reg::kRegNumDisplays] = config.num_displays;
    regs_[reg::kRegFbOffset] = config.fb_offset;
    regs_[reg::kRegDepth] = config.depth;
    regs_[reg::kRegBitsPerPixel] = config.host_bpp;
    regs_[reg::kRegHostBitsPerPixel] = config.host_bpp;
    regs_[reg::kRegRedMask] = config.red_mask;
    regs_[reg::kRegGreenMask] = config.green_mask;
    regs_[reg::kRegBlueMask] = config.blue_mask;
    regs_[reg::kRegCursorMaxDimension] = config.cursor_max_dimension;
    regs_[reg::kRegCursorMaxByteSize] = config.cursor_max_bytes;
    vram.assign(config.vram_bytes, 0);
    if (fifo_.size() > reg::kFifoCapabilities) fifo_[reg::kFifoCapabilities] = config.fifo_capabilities;
  }

  // ---- knobs ----
  bool dead = false;
  bool stalled = false;
  bool corrupt_readback = false;
  uint32_t consume_limit = 0;
  uint32_t process_one_in = 1;    // a slow device: only one processing occasion in this many does anything
  uint32_t busy_reads = 0;        // SVGA_REG_BUSY reads 1 this many more times
  uint32_t fence_register = 0;    // SVGA3 SVGA_REG_FENCE
  bool drop_interrupts = false;
  bool goal_only_without_any_fence = false;
  std::function<void()> interrupt_line;   // the device pulls its line (the test raises the FakeInterruptLines line here)

  // ---- what happened ----
  struct Executed {
    uint32_t id;
    std::vector<uint32_t> words;   // the whole command
    int source = -1;               // -1 the FIFO, else the command-buffer context
  };
  std::vector<Executed> executed;
  std::vector<uint32_t> sync_writes;           // SVGA_REG_SYNC values
  std::vector<std::pair<uint32_t, uint32_t>> register_writes;   // (index, value) in order
  uint32_t config_done_writes = 0;
  uint32_t partial_waits = 0;                  // processing found a command not yet fully published
  bool command_error = false;
  uint32_t barriers = 0;
  uint32_t cas_calls = 0;
  uint32_t pending_irq = 0;
  uint32_t irq_status_reads = 0;

  // ---- guest memory objects (record) ----
  struct Mob {
    uint32_t format = 0;
    uint64_t base = 0;
    uint32_t size = 0;
    std::vector<uint64_t> pages;
  };
  struct OTableState {
    bool set = false;
    uint32_t format = 0;
    uint64_t base = 0;
    uint32_t size = 0;
    std::vector<uint64_t> pages;
  };
  std::map<uint32_t, std::vector<uint64_t>> gmrs;   // GMR2 and version-1 regions: the page of every slot (0 unmapped)
  std::map<uint32_t, Mob> mobs;
  OTableState otables[8];
  struct GbSurface {
    uint32_t command = 0;   // the define variant's id
    uint64_t flags = 0;
    uint32_t format = 0, mips = 0, array = 0, samples = 0, pattern = 0, quality = 0, stride = 0;
    uint32_t width = 0, height = 0, depth = 0;
    uint32_t mob = 0xFFFFFFFFu;
    std::vector<uint8_t> host;
  };
  struct HostSurface {
    uint32_t format = 0, flags = 0, faces = 0, mips = 0, command = 0;
    std::vector<std::vector<uint32_t>> sizes;        // per face * mips + mip: {w, h, d}
    std::map<uint32_t, std::vector<uint8_t>> images; // face * 64 + mip
  };
  std::map<uint32_t, GbSurface> gb_surfaces;
  // ---- 3D objects (record) ----
  struct Cotable {
    uint32_t mob = 0xFFFFFFFFu;
    uint32_t valid = 0;              // validSizeInBytes of the last SET / GROW
    std::map<uint32_t, uint32_t> entries;   // the ids defined in it -> their marker
  };
  struct Context3d {
    uint32_t mob = 0xFFFFFFFFu;
    uint32_t binds = 0, readbacks = 0;
    bool last_valid_contents = false;
    Cotable cotables[12];
    std::map<uint32_t, uint32_t> active_queries;   // pre-DX: type -> 1
    std::map<uint32_t, std::vector<uint32_t>> constants;   // (type << 16 | ctype << 12 | reg) -> four words
    std::map<uint32_t, uint32_t> selected;          // shader type -> shid
    // Pre-DX render state (11.2).
    std::map<uint32_t, uint32_t> render_states;     // SVGA3dRenderStateName -> value
    std::map<uint64_t, uint32_t> texture_states;    // stage << 32 | name -> value
    std::map<uint32_t, std::vector<uint32_t>> render_targets;   // SVGA3D_RT_* -> {sid, face, mip}
    std::vector<uint32_t> viewport, scissor, zrange;
    struct Draw {
      std::vector<std::vector<uint32_t>> decls, ranges;
      std::map<uint32_t, uint32_t> states;
      std::map<uint64_t, uint32_t> textures;
      std::map<uint32_t, uint32_t> selected;
      std::map<uint32_t, std::vector<uint32_t>> constants;
      std::map<uint32_t, std::vector<uint32_t>> targets;
    };
    std::vector<Draw> draws;
    std::vector<std::vector<uint32_t>> clears;      // {flags, color, depth, stencil, rects...}
    // DX state (11.3), by command id: the bodies in order.
    std::vector<std::pair<uint32_t, std::vector<uint32_t>>> dx_state;
  };
  std::map<uint32_t, Context3d> legacy_contexts, gb_contexts, dx_contexts;
  struct Shader3d {
    uint32_t type = 0, size = 0, mob = 0xFFFFFFFFu, offset = 0, cid = 0;
    std::vector<uint32_t> tokens;   // host-backed: the bytecode; GB / DX: read from the MOB at bind
  };
  struct Present {
    uint32_t sid = 0;
    std::vector<uint32_t> rects;
    std::vector<uint32_t> pixels;   // the first rectangle's pixels, as the surface held them
  };
  std::vector<Present> presents;   // PRESENT
  // A 32-bit pixel of level 0 of a surface as the device holds it (0xDEADBEEF: none).
  uint32_t pixel_at(uint32_t sid, uint32_t x, uint32_t y) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return surface_pixel(sid, x, y);
  }
  std::map<uint32_t, Shader3d> gb_shaders;                       // shid
  std::map<uint64_t, Shader3d> host_shaders;                     // cid << 32 | type << 16 | shid
  std::map<uint64_t, Shader3d> dx_shaders;                       // cid << 32 | shid
  struct DxQuery {
    uint32_t type = 0, flags = 0, mob = 0xFFFFFFFFu, offset = 0;
    bool active = false, ended = false;
  };
  std::map<uint64_t, DxQuery> dx_queries;                        // cid << 32 | qid
  uint32_t query_samples = 1234;   // the result every query reports (its first word; 64-bit fields get it in the low half)
  bool query_fail = false;         // results are written with state FAILED
  uint32_t dx_context_ = 0xFFFFFFFFu;   // the DX context of the command buffer being run (SVGA_CB_FLAG_DX_CONTEXT), else INVALID
  // ---- display (record) ----
  std::vector<uint8_t> vram;
  struct Topology {
    uint32_t primary = 0, x = 0, y = 0, width = 0, height = 0;
  };
  std::map<uint32_t, Topology> topology;
  struct Screen {
    uint32_t flags = 0, width = 0, height = 0, backing_offset = 0, pitch = 0;
    int32_t x = 0, y = 0;
    std::vector<uint32_t> image;   // the base layer, width * height
  };
  std::map<uint32_t, Screen> screens;
  struct Gmrfb {
    bool defined = false;
    uint32_t gmr = 0, offset = 0, pitch = 0, bpp = 0, depth = 0;
  } gmrfb;
  struct Target {
    uint32_t width = 0, height = 0, flags = 0, sid = 0xFFFFFFFFu;
    int32_t x = 0, y = 0;
    std::vector<uint32_t> image;
    uint32_t updates = 0;
  };
  std::map<uint32_t, Target> targets;
  uint32_t blits = 0;
  struct Cursor {
    uint32_t kind = 0;   // 0 none, 1 alpha command, 2 mask command, 3 cursor MOB
    uint32_t hot_x = 0, hot_y = 0, width = 0, height = 0, and_depth = 0, xor_depth = 0;
    std::vector<uint32_t> pixels;
    std::vector<uint8_t> and_mask, xor_mask;
    uint32_t defines = 0;
  } cursor;
  struct Cursor4 {
    uint32_t x = 0, y = 0, screen = 0, on = 0, submits = 0;
  } cursor4;
  std::map<uint32_t, HostSurface> host_surfaces;
  std::vector<std::string> object_errors;
  uint32_t gmr_descriptor_slots = 0;                 // slots read by the last GMR_DESCRIPTOR write
  uint32_t gmr_pages_total() const {
    uint32_t n = 0;
    for (const auto& g : gmrs) n += static_cast<uint32_t>(g.second.size());
    return n;
  }

  // ---- command buffers: knobs and record ----
  const drivertest::DmaArena* arena = nullptr;
  bool cb_hold = false;
  bool cb_mob_supported = false;
  bool refuse_device_context = false;
  uint32_t submission_error_next = 0;
  uint32_t queue_full_next = 0;
  uint32_t header_error_next = 0;
  uint32_t stop_after_bytes = 0;
  struct Submission {
    uint64_t header;
    uint32_t context;
    uint32_t status;   // what the device wrote synchronously (NONE when queued)
    uint32_t length = 0;   // the header's length at submission
    uint64_t commands = 0; // the header's ptr at submission
  };
  std::vector<Submission> submissions;
  std::vector<std::vector<uint32_t>> device_commands;   // every device-context command run, its words
  bool context_running(uint32_t c) const { return c < 2 && cb_running_[c]; }
  bool queue_enabled(uint32_t c) const { return c < 2 && queue_enabled_[c]; }
  size_t queued(uint32_t c) const { return c < 2 ? cb_queue_[c].size() : 0; }
  // Runs what is queued and runnable (cb_hold is ignored for this call).
  void run_command_buffers() {
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      run_queues_locked(true);
    }
    pull_line();
  }

  // (Under the model's lock: a test thread may read while the driver writes from another.)
  uint32_t reg_value(uint32_t index) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return index < regs_.size() ? regs_[index] : 0;
  }
  uint32_t fifo_word(uint32_t index) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return index < fifo_.size() ? fifo_[index] : 0;
  }
  void set_fifo_word(uint32_t index, uint32_t value) { fifo_.at(index) = value; }
  uint32_t& reg_ref(uint32_t index) { return regs_.at(index); }

  // ---- IRegisterSpace ----
  uint64_t length() const override { return config_.personality == Personality::Svga2 ? 16 : uint64_t{reg::kRegTop + 16} * 4; }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    uint64_t value;
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      value = read_locked(offset, bytes);
    }
    pull_line();
    return value;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      write_locked(offset, bytes, value);
    }
    pull_line();
  }
  uint64_t read_locked(uint64_t offset, uint8_t bytes) {
    check_access(offset, bytes);
    if (dead) return bytes == 8 ? ~uint64_t{0} : (uint64_t{1} << (bytes * 8)) - 1;
    if (config_.personality == Personality::Svga2) {
      if (offset == hardware::vmw_svga::kIndexPort) return index_;
      if (offset == hardware::vmw_svga::kValuePort) return read_register(index_);
      if (offset == hardware::vmw_svga::kIrqStatusPort) return read_irq();
      return 0xFFFFFFFFu;
    }
    const uint32_t index = static_cast<uint32_t>(offset / 4);
    if (index == reg::kRegIrqStatus) return read_irq();
    return read_register(index);
  }
  void write_locked(uint64_t offset, uint8_t bytes, uint64_t value) {
    check_access(offset, bytes);
    if (dead) return;
    const uint32_t v = static_cast<uint32_t>(value);
    if (config_.personality == Personality::Svga2) {
      if (offset == hardware::vmw_svga::kIndexPort) index_ = v;
      else if (offset == hardware::vmw_svga::kValuePort) write_register(index_, v);
      else if (offset == hardware::vmw_svga::kIrqStatusPort) pending_irq &= ~v;
      return;
    }
    const uint32_t index = static_cast<uint32_t>(offset / 4);
    if (index == reg::kRegIrqStatus) pending_irq &= ~v;
    else write_register(index, v);
  }

  // ---- the FIFO memory (BAR2) ----
  hardware::vmw_svga::IVmwSvgaFifoMemory& fifo() { return fifo_port_; }
  uint32_t length_fifo() const { return static_cast<uint32_t>(fifo_.size() * 4); }
  // The FIFO memory itself, for a test that maps the BAR as plain memory (the registration path: the driver reaches it with atomics, as on the
  // machine, and the model reads it when it processes). The words stay where they are for the model's lifetime.
  uint32_t* fifo_words() { return fifo_.data(); }

  // Runs the device's FIFO processing once (as a SYNC write does).
  void process() {
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      const uint32_t one_in = process_one_in;
      process_one_in = 1;
      run_fifo();
      process_one_in = one_in;
    }
    pull_line();
  }
  // Sets status bits as the device would (only those enabled in the mask) and pulls the line.
  void raise_irq(uint32_t flags) {
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      raise_locked(flags);
    }
    pull_line();
  }
  bool ring_empty() const { return fifo_[reg::kFifoNextCmd] == fifo_[reg::kFifoStop]; }

 private:
  static void fail(const char* what) {
    fprintf(stderr, "FakeVmwSvgaDevice: %s\n", what);
    abort();
  }
  void check_access(uint64_t offset, uint8_t bytes) const {
    if (bytes != 4) fail("register access that is not 32 bits");
    if (config_.personality == Personality::Svga3 && (offset & 3) != 0) fail("unaligned SVGA3 register access");
    if (offset + bytes > length()) fail("register access outside the BAR");
  }
  uint64_t word_index(uint32_t offset) const {
    if ((offset & 3) != 0) fail("unaligned FIFO access");
    if (offset / 4 >= fifo_.size()) fail("FIFO access outside the BAR");
    return offset / 4;
  }
  void raise_locked(uint32_t flags) {
    const uint32_t fresh = flags & regs_[reg::kRegIrqmask] & ~pending_irq;
    pending_irq |= flags & regs_[reg::kRegIrqmask];
    if (fresh != 0) line_due_ = true;
  }
  void pull_line() {
    std::function<void()> line;
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      if (!line_due_) return;
      line_due_ = false;
      if (drop_interrupts || !interrupt_line) return;
      line = interrupt_line;
    }
    line();
  }
  void fence_passed_locked(uint32_t value) {
    const uint32_t mask = regs_[reg::kRegIrqmask];
    uint32_t flags = reg::kIrqflagAnyFence;
    if (config_.personality == Personality::Svga2) {
      fifo_[reg::kFifoFence] = value;
      if (fifo_.size() > reg::kFifoFenceGoal && value == fifo_[reg::kFifoFenceGoal] &&
          !(goal_only_without_any_fence && (mask & reg::kIrqflagAnyFence) != 0))
        flags |= reg::kIrqflagFenceGoal;
    } else {
      fence_register = value;
      if (value == regs_[reg::kRegFenceGoal]) flags |= reg::kIrqflagRegFenceGoal;
    }
    raise_locked(flags);
  }
  uint32_t read_irq() {
    ++irq_status_reads;
    return pending_irq;
  }

  uint32_t read_register(uint32_t index) {
    if (index >= regs_.size()) return 0;
    switch (index) {
      case reg::kRegDevCap: return dev_cap_select_ < config_.devcaps.size() ? config_.devcaps[dev_cap_select_] : 0;
      case reg::kRegBusy:
        run_fifo();
        if (busy_reads > 0) {
          --busy_reads;
          return 1;
        }
        return stalled && !ring_empty() ? 1 : 0;
      case reg::kRegFence: return fence_register;
      case reg::kRegIrqmask: return regs_[index];
      case reg::kRegBytesPerLine: {
        if (regs_[reg::kRegPitchlock] != 0) return regs_[reg::kRegPitchlock];
        if ((config_.fifo_capabilities & reg::kFifoCapPitchlock) && fifo_ok_ && fifo_[reg::kFifoMin] > reg::kFifoPitchlock * 4 &&
            fifo_[reg::kFifoPitchlock] != 0)
          return fifo_[reg::kFifoPitchlock];
        return regs_[reg::kRegWidth] * (regs_[reg::kRegBitsPerPixel] / 8);
      }
      default: return regs_[index];
    }
  }

  void write_register(uint32_t index, uint32_t value) {
    register_writes.emplace_back(index, value);
    if (index >= regs_.size()) return;
    switch (index) {
      case reg::kRegId:
        if (value >= reg::kId0 && value <= config_.max_id && !(config_.personality == Personality::Svga3 && value != reg::kId3)) regs_[index] = value;
        return;
      case reg::kRegDevCap: dev_cap_select_ = value; return;
      case reg::kRegSync:
        sync_writes.push_back(value);
        run_fifo();
        return;
      case reg::kRegCommandLow:
        regs_[index] = value;
        submit_locked((uint64_t{regs_[reg::kRegCommandHigh]} << 32) | (value & ~uint32_t{0x3F}), value & 0x3F);
        return;
      case reg::kRegGmrDescriptor:
        regs_[index] = value;
        gmr1_descriptor_locked(regs_[reg::kRegGmrId], value);
        return;
      case reg::kRegConfigDone:
        ++config_done_writes;
        regs_[index] = value;
        if (value == 1 && config_.personality == Personality::Svga2) configure_fifo();
        return;
      case reg::kRegWidth: case reg::kRegHeight:
        if (screens.size() > 0) object_error("legacy mode register written while screen objects exist");
        regs_[index] = value;
        return;
      case reg::kRegBitsPerPixel:
        if (screens.size() > 0) object_error("legacy mode register written while screen objects exist");
        if ((regs_[reg::kRegCapabilities] & reg::kCap8bitEmulation) == 0) { object_error("BITS_PER_PIXEL written without 8BIT_EMULATION"); return; }
        if (value != 8 && value != config_.host_bpp) { object_error("BITS_PER_PIXEL neither 8 nor HOST_BITS_PER_PIXEL"); return; }
        regs_[index] = value;
        return;
      case reg::kRegDisplayIsPrimary: topology[regs_[reg::kRegDisplayId]].primary = value; regs_[index] = value; return;
      case reg::kRegDisplayPositionX: topology[regs_[reg::kRegDisplayId]].x = value; regs_[index] = value; return;
      case reg::kRegDisplayPositionY: topology[regs_[reg::kRegDisplayId]].y = value; regs_[index] = value; return;
      case reg::kRegDisplayWidth: topology[regs_[reg::kRegDisplayId]].width = value; regs_[index] = value; return;
      case reg::kRegDisplayHeight: topology[regs_[reg::kRegDisplayId]].height = value; regs_[index] = value; return;
      case reg::kRegCursor4Submit:
        if (value == 1) {
          cursor4.x = regs_[reg::kRegCursor4X];
          cursor4.y = regs_[reg::kRegCursor4Y];
          cursor4.screen = regs_[reg::kRegCursor4ScreenId];
          cursor4.on = regs_[reg::kRegCursor4On];
          ++cursor4.submits;
        }
        return;
      case reg::kRegCursorMobid: regs_[index] = value; cursor_mob_locked(value); return;
      case reg::kRegCapabilities: case reg::kRegCap2: case reg::kRegVramSize: case reg::kRegMemSize: case reg::kRegBusy:
      case reg::kRegDepth: case reg::kRegFbOffset: case reg::kRegBytesPerLine: case reg::kRegNumDisplays: case reg::kRegHostBitsPerPixel:
      case reg::kRegRedMask: case reg::kRegGreenMask: case reg::kRegBlueMask: case reg::kRegCursorMaxDimension: case reg::kRegCursorMaxByteSize:
        return;   // read-only
      default: regs_[index] = value; return;
    }
  }

  // ---- guest memory (public: tests read headers and memory the model wrote) ----
 public:
  void check_memory(uint64_t address, uint64_t bytes) const {
    if (arena && !arena->device_range_ok(address, bytes)) fail("device access to guest memory that is not a live device allocation");
  }
  uint32_t mem32(uint64_t address) const {
    check_memory(address, 4);
    // An aligned word is read whole, as a device's DMA read is: the driver stores header words with atomics while the model runs.
    if ((address & 3) == 0) return __atomic_load_n(reinterpret_cast<const uint32_t*>(address), __ATOMIC_ACQUIRE);
    uint32_t v;
    memcpy(&v, reinterpret_cast<const void*>(address), 4);
    return v;
  }
  uint64_t mem64(uint64_t address) const { return uint64_t{mem32(address)} | uint64_t{mem32(address + 4)} << 32; }
  void store32(uint64_t address, uint32_t v) const {
    check_memory(address, 4);
    if ((address & 3) == 0) {   // (whole, as the device's DMA write of a status word: the driver polls it from another thread)
      __atomic_store_n(reinterpret_cast<uint32_t*>(address), v, __ATOMIC_RELEASE);
      return;
    }
    memcpy(reinterpret_cast<void*>(address), &v, 4);
  }

 private:

  // ---- command buffers ----
  using H = hardware::vmw_svga::layout::SVGACBHeader;
  uint32_t max_cb_bytes() const { return (regs_[reg::kRegCap2] & reg::kCap2CbMaxSize4mb) != 0 ? reg::kCbMaxSize4mb : 512u * 1024; }
  bool runnable(uint32_t c) const {
    if (!cb_running_[c]) return false;
    return c == 1 ? queue_enabled_[1] : (queue_enabled_[0] && queue_enabled_[1]);
  }
  void finish_locked(uint64_t header, uint32_t status, uint32_t error_offset, uint32_t flags) {
    store32(header + H::errorOffset, error_offset);
    store32(header + H::status, status);
    uint32_t irq = 0;
    if (status == def::kCbStatusCompleted || status == def::kCbStatusPartialComplete) irq = (flags & def::kCbFlagNoIrq) ? 0 : reg::kIrqflagCommandBuffer;
    if (status == def::kCbStatusCommandError || status == def::kCbStatusCbHeaderError) irq = reg::kIrqflagError | reg::kIrqflagCommandBuffer;
    if (irq) raise_locked(irq);
  }
  void submit_locked(uint64_t header, uint32_t context) {
    if ((header & 0x3F) != 0) fail("command buffer header not 64-byte aligned");
    check_memory(header, H::kBytes);
    const uint32_t caps = regs_[reg::kRegCapabilities];
    auto record = [&](uint32_t status) { submissions.push_back({header, context, status, mem32(header + H::length), mem64(header + H::ptr)}); };
    auto answer = [&](uint32_t status) {
      store32(header + H::status, status);
      record(status);
    };
    if (context == def::kCbContextDevice) {
      run_device_context_locked(header);
      record(mem32(header + H::status));
      return;
    }
    if (context > 1 || (context == 1 && (caps & reg::kCapHpCmdQueue) == 0) || submission_error_next > 0) {
      if (submission_error_next > 0) --submission_error_next;
      answer(def::kCbStatusSubmissionError);
      return;
    }
    const uint32_t flags = mem32(header + H::flags), length = mem32(header + H::length), offset = mem32(header + H::offset);
    const uint32_t dx = mem32(header + H::dxContext);
    bool zero = true;
    for (uint32_t i = 0; i < 24; i += 4) zero &= mem32(header + H::mustBeZero + i) == 0;
    const bool bad = (flags & ~(def::kCbFlagNoIrq | def::kCbFlagDxContext | def::kCbFlagMob)) != 0 || ((flags & def::kCbFlagMob) && !cb_mob_supported) ||
                     (offset != 0 && (caps & reg::kCapCmdBuffers2) == 0) || (dx != 0 && (flags & def::kCbFlagDxContext) == 0) || !zero ||
                     length > max_cb_bytes() || offset > length || header_error_next > 0;
    if (bad) {
      if (header_error_next > 0) --header_error_next;
      record(def::kCbStatusCbHeaderError);
      finish_locked(header, def::kCbStatusCbHeaderError, 0, flags);
      return;
    }
    if (cb_queue_[context].size() >= 32 || queue_full_next > 0) {
      if (queue_full_next > 0) --queue_full_next;
      answer(def::kCbStatusQueueFull);
      return;
    }
    cb_queue_[context].push_back(header);
    record(def::kCbStatusNone);
    run_queues_locked(false);
  }
  void run_queues_locked(bool forced) {
    if (cb_hold && !forced) return;
    for (bool progress = true; progress;) {
      progress = false;
      for (uint32_t c : {1u, 0u}) {
        while (runnable(c) && !cb_queue_[c].empty()) {
          const uint64_t header = cb_queue_[c].front();
          cb_queue_[c].pop_front();
          execute_buffer_locked(header, c);
          progress = true;
        }
      }
    }
  }
  // The size of the command whose words are word(0), word(1), ... (bytes left: `left`), 0 if the model does not run it.
  template <class Word>
  static uint32_t model_command_bytes(Word word, uint32_t left) {
    if (left < 4) return 0;
    const uint32_t id = word(0);
    if (id >= cmd::k3dFirst) return left >= 8 ? 8 + word(1) : 0;
    switch (id) {
      case cmd::kUpdate: return 20;
      case cmd::kFence: return 8;
      case cmd::kNop: return 4;
      case cmd::kDefineGmr2: return 12;
      case cmd::kRemapGmr2: {
        if (left < 20) return 0;
        const uint32_t flags = word(2), pages = word(4);
        if (flags & 1u) return 20 + 8;                    // VIA_GMR: an SVGAGuestPtr
        const uint32_t entry = (flags & 2u) ? 8 : 4;
        const uint32_t count = (flags & 4u) ? 1 : pages;  // SINGLE_PPN
        return 20 + count * entry;
      }
      case cmd::kEscape: return left >= 12 ? 12 + word(2) : 0;
      default: return display_command_bytes(word, left);
    }
  }
  // The display commands of Svga.md 12 (the model's own reading of their layouts): 0 if `left` bytes do not yet show the size or the id is not one.
  template <class Word>
  static uint32_t display_command_bytes(Word word, uint32_t left) {
    switch (word(0)) {
      case cmd::kDefineScreen: return 4 + 44;
      case cmd::kDestroyScreen: return 8;
      case cmd::kDefineGmrfb: return 4 + 16;
      case cmd::kBlitGmrfbToScreen: case cmd::kBlitScreenToGmrfb: return 4 + 28;
      case cmd::kDefineAlphaCursor:
        if (left < 24) return 0;
        return static_cast<uint32_t>(24 + uint64_t{word(4)} * word(5) * 4);
      case cmd::kDefineCursor: {
        if (left < 32) return 0;
        const uint64_t w = word(4), h = word(5), a = word(6), x = word(7);
        return static_cast<uint32_t>(32 + h * ((w * a + 31) / 32) * 4 + h * ((w * x + 31) / 32) * 4);
      }
      default: return 0;
    }
  }
  void execute_buffer_locked(uint64_t header, uint32_t context) {
    const uint32_t flags = mem32(header + H::flags), length = mem32(header + H::length);
    const uint64_t base = mem64(header + H::ptr);
    // SVGA_CB_FLAG_MOB: ptr is {mobid, mobOffset} and the commands lie in that MOB's pages.
    const bool in_mob = (flags & def::kCbFlagMob) != 0;
    std::vector<uint64_t> pages;
    const uint32_t mob_offset = static_cast<uint32_t>(base >> 32);
    if (in_mob) {
      auto it = mobs.find(static_cast<uint32_t>(base));
      if (it == mobs.end() || uint64_t{mob_offset} + length > it->second.size) {
        object_error("command buffer in a MOB that is not defined or too small");
        finish_locked(header, def::kCbStatusCbHeaderError, 0, flags);
        return;
      }
      pages = it->second.pages;
    }
    auto address = [&](uint64_t offset) -> uint64_t {
      if (!in_mob) return base + offset;
      const uint64_t m = mob_offset + offset;
      return (pages[m / 4096] << 12) + m % 4096;
    };
    uint32_t at = mem32(header + H::offset);
    if (!in_mob && length > 0) check_memory(base, length);
    dx_context_ = (flags & def::kCbFlagDxContext) != 0 ? mem32(header + H::dxContext) : 0xFFFFFFFFu;
    struct Reset {
      uint32_t& v;
      ~Reset() { v = 0xFFFFFFFFu; }
    } reset_dx{dx_context_};
    while (at < length) {
      if (stop_after_bytes != 0 && at >= stop_after_bytes) {
        stop_after_bytes = 0;
        queue_enabled_[context] = false;
        finish_locked(header, def::kCbStatusPartialComplete, at, flags);
        return;
      }
      const uint32_t start = at;
      auto word = [&](uint32_t i) { return mem32(address(uint64_t{start} + 4 * uint64_t{i})); };
      const uint32_t bytes = model_command_bytes(word, length - at);
      const uint32_t id = word(0);
      if (bytes == 0 || bytes > length - at || id == cmd::kNopError) {
        cb_running_[context] = false;   // the context stops on an error
        finish_locked(header, def::kCbStatusCommandError, at, flags);
        return;
      }
      Executed e;
      e.id = id;
      e.source = static_cast<int>(context);
      for (uint32_t i = 0; i < bytes; i += 4) e.words.push_back(word(i / 4));
      if (id == cmd::kFence) fence_passed_locked(e.words[1]);
      apply_object_locked(e.words);
      executed.push_back(std::move(e));
      at += bytes;
    }
    finish_locked(header, def::kCbStatusCompleted, 0, flags);
  }
  void run_device_context_locked(uint64_t header) {
    const uint32_t length = mem32(header + H::length);
    const uint64_t base = mem64(header + H::ptr);
    const bool hp = (regs_[reg::kRegCapabilities] & reg::kCapHpCmdQueue) != 0;
    uint32_t at = 0;
    auto error = [&] { store32(header + H::errorOffset, at), store32(header + H::status, def::kCbStatusCommandError); };
    if (refuse_device_context) return error();
    while (at < length) {
      const uint32_t id = mem32(base + at);
      const uint32_t words = id == def::kDcCmdNop ? 1 : (id <= def::kDcCmdPreempt ? 3 : (id < def::kDcCmdMax ? 2 : 0));
      if (words == 0 || at + words * 4 > length || (id >= def::kDcCmdStartQueue && !hp)) return error();
      std::vector<uint32_t> w;
      for (uint32_t i = 0; i < words; ++i) w.push_back(mem32(base + at + 4 * i));
      device_commands.push_back(w);
      switch (id) {
        case def::kDcCmdStartStopContext:
          if (w[2] != 0) return error();
          cb_running_[0] = cb_running_[1] = w[1] != 0;
          break;
        case def::kDcCmdPreempt: {
          if (w[1] != 0) return error();
          std::deque<uint64_t> kept;
          for (uint64_t queued : cb_queue_[0]) {
            if (w[2] != 0 && mem64(queued + H::id) == 0) {
              kept.push_back(queued);
              continue;
            }
            store32(queued + H::status, def::kCbStatusPreempted);
          }
          cb_queue_[0] = kept;
          break;
        }
        case def::kDcCmdStartQueue:
          if (w[1] > 1) return error();
          queue_enabled_[w[1]] = true;
          break;
        case def::kDcCmdAsyncStopQueue:
          if (w[1] > 1) return error();
          queue_enabled_[w[1]] = false;
          break;
        case def::kDcCmdEmptyContextQueue:
          if (w[1] > 1 || queue_enabled_[w[1]]) return error();
          cb_queue_[w[1]].clear();
          break;
        default: break;
      }
      at += words * 4;
    }
    store32(header + H::errorOffset, 0);
    store32(header + H::status, def::kCbStatusCompleted);
    run_queues_locked(false);
  }

  // ---- guest memory objects ----
  void object_error(const std::string& what) { object_errors.push_back(what); }
  bool page_live(uint64_t ppn) const { return !arena || (ppn < (uint64_t{1} << 40) && arena->device_range_ok(ppn << 12, 4096)); }
  // The data pages of a page table (the model's reading of 9.3), or false.
  bool walk_table(uint32_t format, uint64_t base, uint64_t pages, std::vector<uint64_t>& out, std::string& why) const {
    out.clear();
    if (pages == 0) return why = "no pages", false;
    if (format == def::kMobfmtRange) {
      for (uint64_t i = 0; i < pages; ++i) out.push_back(base + i);
      return true;
    }
    const bool wide = format >= def::kMobfmtPt640 && format <= def::kMobfmtPt642;
    if (!wide && format > def::kMobfmtPt2) return why = "bad page-table format", false;
    const uint32_t depth = wide ? format - def::kMobfmtPt640 : format;
    const uint64_t per = wide ? 512 : 1024;
    auto entry = [&](uint64_t page, uint64_t i) -> uint64_t {
      const uint64_t at = (page << 12) + i * (wide ? 8 : 4);
      return wide ? mem64(at) : mem32(at);
    };
    if (depth == 0) {
      if (pages != 1) return why = "depth 0 with more than one page", false;
      out.push_back(base);
      return true;
    }
    if (depth == 1) {
      if (pages > per) return why = "depth 1 too small", false;
      for (uint64_t i = 0; i < pages; ++i) out.push_back(entry(base, i));
      return true;
    }
    const uint64_t level1 = (pages + per - 1) / per;
    if (level1 > per) return why = "depth 2 too small", false;
    for (uint64_t t = 0; t < level1; ++t) {
      const uint64_t table = entry(base, t);
      for (uint64_t i = 0; i < per && t * per + i < pages; ++i) out.push_back(entry(table, i));
    }
    return true;
  }
  bool pages_live(const std::vector<uint64_t>& pages, const char* what) {
    for (uint64_t ppn : pages)
      if (!page_live(ppn)) {
        object_error(std::string(what) + ": page not live device memory");
        return false;
      }
    return true;
  }
  void gmr1_descriptor_locked(uint32_t id, uint32_t ppn) {
    if (id >= config_.gmr_max_ids) return object_error("GMR_DESCRIPTOR: id above GMR_MAX_IDS");
    if (ppn == 0) {
      if (gmrs.erase(id) == 0) object_error("GMR_DESCRIPTOR 0: region not defined");
      return;
    }
    std::vector<uint64_t> pages;
    uint64_t page = ppn;
    uint32_t slots = 0;
    for (uint32_t slot = 0;; ++slot) {
      if (slot == 512) return object_error("GMR descriptor page without link or end");
      if (++slots > config_.gmr_descriptor_length) return object_error("GMR descriptor chain above GMR_MAX_DESCRIPTOR_LENGTH");
      const uint64_t at = (page << 12) + slot * 8;
      const uint32_t p = mem32(at), n = mem32(at + 4);
      if (p == 0 && n == 0) break;
      if (n == 0) {
        page = p;
        slot = ~0u;   // (the loop's increment makes it 0)
        continue;
      }
      for (uint32_t i = 0; i < n; ++i) pages.push_back(uint64_t{p} + i);
    }
    gmr_descriptor_slots = slots;
    if (!pages_live(pages, "GMR version 1")) return;
    gmrs[id] = pages;
  }
  uint64_t mob_address(const Mob& m, uint64_t offset) const { return (m.pages[offset / 4096] << 12) + offset % 4096; }
  uint8_t mem8(uint64_t address) const {
    check_memory(address, 1);
    uint8_t v;
    memcpy(&v, reinterpret_cast<const void*>(address), 1);
    return v;
  }
  void store8(uint64_t address, uint8_t v) const {
    check_memory(address, 1);
    memcpy(reinterpret_cast<void*>(address), &v, 1);
  }
  void apply_surface_locked(uint32_t id, const std::vector<uint32_t>& w) {
    auto arg = [&](size_t i) -> uint32_t { return i < w.size() ? w[i] : 0; };
    const size_t b = 2;
    auto bound = [&](uint32_t sid, const char* what) -> GbSurface* {
      auto it = gb_surfaces.find(sid);
      if (it == gb_surfaces.end()) return object_error(std::string(what) + ": surface not defined"), nullptr;
      if (it->second.mob == 0xFFFFFFFFu || !mobs.count(it->second.mob)) return object_error(std::string(what) + ": no backing bound"), nullptr;
      return &it->second;
    };
    switch (id) {
      case cmd::k3dDefineGbSurface:
      case cmd::k3dDefineGbSurfaceV2:
      case cmd::k3dDefineGbSurfaceV3:
      case cmd::k3dDefineGbSurfaceV4: {
        GbSurface g;
        g.command = id;
        const uint32_t sid = arg(b);
        if (id == cmd::k3dDefineGbSurface || id == cmd::k3dDefineGbSurfaceV2) {
          g.flags = arg(b + 1);
          g.format = arg(b + 2), g.mips = arg(b + 3), g.samples = arg(b + 4);
          g.width = arg(b + 6), g.height = arg(b + 7), g.depth = arg(b + 8);
          if (id == cmd::k3dDefineGbSurfaceV2) g.array = arg(b + 9);
        } else {
          g.flags = uint64_t{arg(b + 1)} | uint64_t{arg(b + 2)} << 32;
          g.format = arg(b + 3), g.mips = arg(b + 4), g.samples = arg(b + 5), g.pattern = arg(b + 6), g.quality = arg(b + 7);
          g.width = arg(b + 9), g.height = arg(b + 10), g.depth = arg(b + 11), g.array = arg(b + 12);
          if (id == cmd::k3dDefineGbSurfaceV4) g.stride = arg(b + 13);
        }
        if (!otables[def::kOtableSurface].set) return object_error("DEFINE_GB_SURFACE before the surface table");
        if (sid >= otables[def::kOtableSurface].size / 64) return object_error("DEFINE_GB_SURFACE: id beyond the surface table");
        if (gb_surfaces.count(sid)) return object_error("DEFINE_GB_SURFACE: id already defined");
        if (g.mips == 0 || g.width == 0 || g.height == 0 || g.depth == 0) return object_error("DEFINE_GB_SURFACE: empty");
        gb_surfaces[sid] = g;
        return;
      }
      case cmd::k3dBindGbSurface: {
        auto it = gb_surfaces.find(arg(b));
        if (it == gb_surfaces.end()) return object_error("BIND_GB_SURFACE: surface not defined");
        const uint32_t mob = arg(b + 1);
        if (mob != 0xFFFFFFFFu && !mobs.count(mob)) return object_error("BIND_GB_SURFACE: MOB not defined");
        it->second.mob = mob;
        if (mob != 0xFFFFFFFFu && it->second.host.size() != mobs[mob].size) it->second.host.assign(mobs[mob].size, 0);
        return;
      }
      case cmd::k3dUpdateGbSurface:
      case cmd::k3dUpdateGbImage: {
        GbSurface* g = bound(arg(b), "UPDATE_GB");
        if (!g) return;
        if (id == cmd::k3dUpdateGbImage && (arg(b + 2) >= g->mips)) return object_error("UPDATE_GB_IMAGE: mip out of range");
        const Mob& m = mobs[g->mob];
        for (uint64_t i = 0; i < m.size; ++i) g->host[i] = mem8(mob_address(m, i));
        return;
      }
      case cmd::k3dReadbackGbSurface:
      case cmd::k3dReadbackGbImage:
      case cmd::k3dReadbackGbImagePartial: {
        GbSurface* g = bound(arg(b), "READBACK_GB");
        if (!g) return;
        if (id != cmd::k3dReadbackGbSurface && arg(b + 2) >= g->mips) return object_error("READBACK_GB_IMAGE: mip out of range");
        const Mob& m = mobs[g->mob];
        for (uint64_t i = 0; i < m.size; ++i) store8(mob_address(m, i), g->host[i]);
        return;
      }
      case cmd::k3dInvalidateGbSurface: {
        GbSurface* g = bound(arg(b), "INVALIDATE_GB_SURFACE");
        if (g) std::fill(g->host.begin(), g->host.end(), 0xDD);
        return;
      }
      case cmd::k3dDestroyGbSurface:
        for (const auto& t : targets)
          if (t.second.sid == arg(b)) object_error("DESTROY_GB_SURFACE: a screen target is bound to it");
        if (gb_surfaces.erase(arg(b)) == 0) object_error("DESTROY_GB_SURFACE: not defined");
        return;
      case cmd::k3dSurfaceDefine:
      case cmd::k3dSurfaceDefineV2: {
        HostSurface h;
        h.command = id;
        const uint32_t sid = arg(b);
        h.flags = arg(b + 1), h.format = arg(b + 2);
        const bool cube = (h.flags & def::kSurfaceCubemap) != 0;
        uint32_t total = 0;
        for (uint32_t f = 0; f < 6; ++f) {
          const uint32_t mips = arg(b + 3 + f);
          if (cube ? mips != arg(b + 3) : (f > 0 && mips != 0)) return object_error("SURFACE_DEFINE: face mip counts");
          total += mips;
        }
        h.faces = cube ? 6 : 1;
        h.mips = arg(b + 3);
        const size_t sizes = b + (id == cmd::k3dSurfaceDefineV2 ? 11 : 9);
        if (h.mips == 0 || w.size() != sizes + 3 * size_t{total}) return object_error("SURFACE_DEFINE: size list");
        for (uint32_t i = 0; i < total; ++i) h.sizes.push_back({arg(sizes + 3 * i), arg(sizes + 3 * i + 1), arg(sizes + 3 * i + 2)});
        host_surfaces[sid] = h;   // (an existing id is replaced, 11.1)
        return;
      }
      case cmd::k3dSurfaceDma: {
        const uint32_t gmr = arg(b), offset = arg(b + 1), pitch = arg(b + 2), sid = arg(b + 3), face = arg(b + 4), mip = arg(b + 5), transfer = arg(b + 6);
        if (w.size() < b + 7 + 3) return object_error("SURFACE_DMA: short");
        const size_t boxes = (w.size() - (b + 7) - 3) / 9;
        const uint32_t suffix = arg(w.size() - 3), maximum = arg(w.size() - 2), flags = arg(w.size() - 1);
        if (suffix != 12 || (w.size() - (b + 7) - 3) % 9 != 0) return object_error("SURFACE_DMA: suffix");
        if ((flags & ~3u) != 0) return object_error("SURFACE_DMA: flag bits");
        auto it = host_surfaces.find(sid);
        if (it == host_surfaces.end() || face >= it->second.faces || mip >= it->second.mips) return object_error("SURFACE_DMA: image");
        auto g = gmrs.find(gmr);
        if (g == gmrs.end()) return object_error("SURFACE_DMA: GMR not defined");
        if (it->second.format >= def::kFormatCount) return object_error("SURFACE_DMA: format");
        const auto& block = def::kFormats[it->second.format];
        if (block.block_width != 1 || block.block_height != 1 || block.block_depth != 1) return object_error("SURFACE_DMA: block format not modelled");
        const uint32_t bpp = block.bytes_per_block;
        const std::vector<uint32_t>& size = it->second.sizes[face * it->second.mips + mip];
        std::vector<uint8_t>& image = it->second.images[face * 64 + mip];
        image.resize(uint64_t{size[0]} * size[1] * bpp);
        for (size_t k = 0; k < boxes; ++k) {
          const size_t o = b + 7 + 9 * k;
          const uint32_t x = arg(o), y = arg(o + 1), bw = arg(o + 3), bh = arg(o + 4), bd = arg(o + 5), sx = arg(o + 6), sy = arg(o + 7);
          if (bd != 1) return object_error("SURFACE_DMA: depth not modelled");
          if (uint64_t{x} + bw > size[0] || uint64_t{y} + bh > size[1]) return object_error("SURFACE_DMA: box outside the image");
          const uint64_t row_pitch = pitch != 0 ? pitch : uint64_t{bw} * bpp;
          for (uint32_t row = 0; row < bh; ++row) {
            const uint64_t guest = offset + (uint64_t{sy} + row) * row_pitch + uint64_t{sx} * bpp;
            const uint64_t bytes = uint64_t{bw} * bpp;
            if (maximum != 0xFFFFFFFFu && guest + bytes > maximum) return object_error("SURFACE_DMA: beyond maximumOffset");
            if (guest + bytes > g->second.size() * 4096) return object_error("SURFACE_DMA: beyond the GMR");
            const uint64_t host = ((uint64_t{y} + row) * size[0] + x) * bpp;
            for (uint64_t i = 0; i < bytes; ++i) {
              const uint64_t at = guest + i;
              const uint64_t address = (g->second[at / 4096] << 12) + at % 4096;
              if (transfer == def::kWriteHostVram) image[host + i] = mem8(address);
              else if (transfer == def::kReadHostVram) store8(address, image[host + i]);
              else return object_error("SURFACE_DMA: transfer");
            }
          }
        }
        return;
      }
      case cmd::k3dSurfaceDestroy:
        if (host_surfaces.erase(arg(b)) == 0) object_error("SURFACE_DESTROY: not defined");
        return;
      default: return;
    }
  }

  // ---- display ----
  // Guest memory of a GMRFB or backing at {gmr, offset}: the host address of `bytes` there, or 0 when it is not inside the region.
  uint8_t* guest_bytes(uint32_t gmr, uint64_t offset, uint64_t bytes) {
    if (gmr == reg::kGmrFramebuffer) return offset + bytes <= vram.size() ? vram.data() + offset : nullptr;
    auto it = gmrs.find(gmr);
    if (it == gmrs.end() || bytes == 0 || (offset % 4096) + bytes > 4096) return nullptr;   // callers ask for at most one pixel
    if (offset / 4096 >= it->second.size() || it->second[offset / 4096] == 0) return nullptr;
    const uint64_t address = (it->second[offset / 4096] << 12) + offset % 4096;
    check_memory(address, bytes);
    return reinterpret_cast<uint8_t*>(address);
  }
  bool backing_overlaps(uint32_t except, uint64_t offset, uint64_t bytes) const {
    for (const auto& sc : screens) {
      if (sc.first == except || (sc.second.flags & reg::kScreenDeactivate)) continue;
      const uint64_t o = sc.second.backing_offset, n = uint64_t{sc.second.pitch} * sc.second.height;
      if (offset < o + n && o < offset + bytes) return true;
    }
    return false;
  }
  bool apply_display_locked(const std::vector<uint32_t>& w) {
    auto arg = [&](size_t i) -> uint32_t { return i < w.size() ? w[i] : 0; };
    auto sarg = [&](size_t i) -> int32_t { return static_cast<int32_t>(arg(i)); };
    switch (w[0]) {
      case cmd::kDefineScreen: {
        const uint32_t size = arg(1), id = arg(2), flags = arg(3), width = arg(4), height = arg(5);
        const uint32_t gmr = arg(8), offset = arg(9), pitch = arg(10);
        if (size != 44) return object_error("DEFINE_SCREEN: structSize not 44"), true;
        if (id >= 8) return object_error("DEFINE_SCREEN: id above 7"), true;
        if ((flags & reg::kScreenHasRoot) == 0) return object_error("DEFINE_SCREEN: HAS_ROOT not set"), true;
        if ((flags & reg::kScreenIsPrimary) && id != 0) return object_error("DEFINE_SCREEN: IS_PRIMARY on a screen other than 0"), true;
        if (width == 0 || height == 0) return object_error("DEFINE_SCREEN: empty"), true;
        if ((flags & reg::kScreenDeactivate) == 0) {
          if (gmr != reg::kGmrFramebuffer) return object_error("DEFINE_SCREEN: backing store not in VRAM"), true;
          if (offset % 4096 != 0) return object_error("DEFINE_SCREEN: backing store not page-aligned"), true;
          if (pitch < width * 4) return object_error("DEFINE_SCREEN: pitch below width * 4"), true;
          if (uint64_t{offset} + uint64_t{pitch} * height > vram.size()) return object_error("DEFINE_SCREEN: backing store outside VRAM"), true;
          if (backing_overlaps(id, offset, uint64_t{pitch} * height)) return object_error("DEFINE_SCREEN: backing stores overlap"), true;
        }
        Screen& sc = screens[id];
        std::vector<uint32_t> old = sc.image;
        const uint32_t ow = sc.width, oh = sc.height;
        sc.flags = flags;
        sc.width = width;
        sc.height = height;
        sc.x = sarg(6);
        sc.y = sarg(7);
        sc.backing_offset = offset;
        sc.pitch = pitch;
        sc.image.assign(uint64_t{width} * height, 0);
        for (uint32_t y = 0; y < std::min(oh, height); ++y)   // the contents survive a resize
          for (uint32_t x = 0; x < std::min(ow, width); ++x) sc.image[uint64_t{y} * width + x] = old[uint64_t{y} * ow + x];
        return true;
      }
      case cmd::kDestroyScreen:
        if (screens.erase(arg(1)) == 0) object_error("DESTROY_SCREEN: not defined");
        return true;
      case cmd::kDefineGmrfb: {
        const uint32_t bpp = arg(4) & 0xFF, depth = (arg(4) >> 8) & 0xFF;
        const bool known = (bpp == 32 && depth == 24) || (bpp == 24 && depth == 24) || (bpp == 16 && (depth == 16 || depth == 15));
        if (!known || (arg(4) >> 16) != 0) return object_error("DEFINE_GMRFB: unknown format"), true;
        gmrfb.defined = true;
        gmrfb.gmr = arg(1);
        gmrfb.offset = arg(2);
        gmrfb.pitch = arg(3);
        gmrfb.bpp = bpp;
        gmrfb.depth = depth;
        return true;
      }
      case cmd::kBlitGmrfbToScreen: case cmd::kBlitScreenToGmrfb: {
        const bool to_screen = w[0] == cmd::kBlitGmrfbToScreen;
        const int32_t gx = sarg(1), gy = sarg(2), l = sarg(3), t = sarg(4), r = sarg(5), b = sarg(6);
        const uint32_t id = arg(7);
        if (!gmrfb.defined) return object_error("blit before DEFINE_GMRFB"), true;
        if (gmrfb.bpp != 32) return object_error("blit: only 32 bpp GMRFBs are modelled"), true;
        auto it = screens.find(id);
        if (it == screens.end()) return object_error("blit: screen not defined"), true;
        Screen& sc = it->second;
        if (sc.flags & reg::kScreenDeactivate) return object_error("blit: screen deactivated"), true;
        if (l < 0 || t < 0 || l >= r || t >= b || uint32_t(r) > sc.width || uint32_t(b) > sc.height) return object_error("blit: rectangle outside the screen"), true;
        if (gx < 0 || gy < 0) return object_error("blit: negative GMRFB origin"), true;
        if (uint64_t(uint32_t(gx) + uint32_t(r - l)) * 4 > gmrfb.pitch) return object_error("blit: rectangle wider than the GMRFB pitch"), true;
        for (int32_t y = t; y < b; ++y) {
          for (int32_t x = l; x < r; ++x) {
            const uint64_t at = gmrfb.offset + uint64_t(uint32_t(gy + (y - t))) * gmrfb.pitch + uint64_t(uint32_t(gx + (x - l))) * 4;
            uint8_t* p = guest_bytes(gmrfb.gmr, at, 4);
            if (p == nullptr) return object_error("blit: GMRFB pixel outside its memory"), true;
            if (gmrfb.gmr == reg::kGmrFramebuffer && backing_overlaps(0xFFFFFFFFu, at, 4)) return object_error("blit: GMRFB inside a backing store"), true;
            uint32_t& pixel = sc.image[uint64_t(uint32_t(y)) * sc.width + uint32_t(x)];
            if (to_screen) memcpy(&pixel, p, 4);
            else memcpy(p, &pixel, 4);
          }
        }
        if (to_screen) ++blits;
        return true;
      }
      case cmd::kDefineAlphaCursor: {
        if (arg(1) != 0) return object_error("DEFINE_ALPHA_CURSOR: id not 0"), true;
        cursor = Cursor{1, arg(2), arg(3), arg(4), arg(5), 0, 0, {}, {}, {}, cursor.defines + 1};
        cursor.pixels.assign(w.begin() + 6, w.end());
        if (cursor.pixels.size() != uint64_t{cursor.width} * cursor.height) object_error("DEFINE_ALPHA_CURSOR: pixel count");
        return true;
      }
      case cmd::kDefineCursor: {
        if (arg(1) != 0) return object_error("DEFINE_CURSOR: id not 0"), true;
        const uint32_t bpp = regs_[reg::kRegBitsPerPixel];
        const uint32_t a = arg(6), x = arg(7);
        if ((a != 1 && a != bpp) || (x != 1 && x != bpp)) return object_error("DEFINE_CURSOR: mask depth neither 1 nor BITS_PER_PIXEL"), true;
        cursor = Cursor{2, arg(2), arg(3), arg(4), arg(5), a, x, {}, {}, {}, cursor.defines + 1};
        const uint64_t and_bytes = uint64_t{cursor.height} * ((uint64_t{cursor.width} * a + 31) / 32) * 4;
        std::vector<uint8_t> bytes((w.size() - 8) * 4);
        memcpy(bytes.data(), w.data() + 8, bytes.size());
        cursor.and_mask.assign(bytes.begin(), bytes.begin() + static_cast<long>(and_bytes));
        cursor.xor_mask.assign(bytes.begin() + static_cast<long>(and_bytes), bytes.end());
        return true;
      }
      default: return false;
    }
  }
  uint32_t mob_word(const Mob& m, uint64_t offset) const {
    if (offset + 4 > m.size || offset / 4096 >= m.pages.size()) return 0;
    return mem32((m.pages[offset / 4096] << 12) + offset % 4096);
  }
  void cursor_mob_locked(uint32_t id) {
    if ((regs_[reg::kRegCap2] & reg::kCap2CursorMob) == 0) return object_error("CURSOR_MOBID without CAP2_CURSOR_MOB");
    auto it = mobs.find(id);
    if (it == mobs.end()) return object_error("CURSOR_MOBID: MOB not defined");
    const Mob& m = it->second;
    const uint32_t type = mob_word(m, 0), width = mob_word(m, 12), height = mob_word(m, 16), bytes = mob_word(m, 28);
    if (type != def::kAlphaCursor) return object_error("cursor MOB: type not ALPHA_CURSOR");
    if (width == 0 || height == 0 || width > config_.cursor_max_dimension || height > config_.cursor_max_dimension)
      return object_error("cursor MOB: size above CURSOR_MAX_DIMENSION");
    if (bytes != width * height * 4 || 32 + uint64_t{bytes} > m.size) return object_error("cursor MOB: sizeInBytes wrong or beyond the MOB");
    cursor = Cursor{3, mob_word(m, 4), mob_word(m, 8), width, height, 0, 0, {}, {}, {}, cursor.defines + 1};
    for (uint64_t i = 0; i < uint64_t{width} * height; ++i) cursor.pixels.push_back(mob_word(m, 32 + 4 * i));
  }
  bool apply_target_locked(uint32_t id, const std::vector<uint32_t>& w) {
    auto arg = [&](size_t i) -> uint32_t { return i < w.size() ? w[i] : 0; };
    const size_t b = 2;
    switch (id) {
      case cmd::k3dDefineGbScreentarget: {
        const uint32_t stid = arg(b), width = arg(b + 1), height = arg(b + 2), flags = arg(b + 5);
        if (!otables[def::kOtableScreentarget].set) return object_error("DEFINE_GB_SCREENTARGET before its OTable"), true;
        if (stid >= 8 || targets.count(stid)) return object_error("DEFINE_GB_SCREENTARGET: id above 7 or defined"), true;
        if (width == 0 || height == 0 || width > config_.st_max_width || height > config_.st_max_height)
          return object_error("DEFINE_GB_SCREENTARGET: size"), true;
        if ((flags & ~def::kStflagPrimary) != 0 || ((flags & def::kStflagPrimary) != 0) != (stid == 0))
          return object_error("DEFINE_GB_SCREENTARGET: flags"), true;
        if (arg(b + 6) != 0) return object_error("DEFINE_GB_SCREENTARGET: dpi not 0"), true;
        Target& t = targets[stid];
        t.width = width;
        t.height = height;
        t.x = static_cast<int32_t>(arg(b + 3));
        t.y = static_cast<int32_t>(arg(b + 4));
        t.flags = flags;
        t.image.assign(uint64_t{width} * height, 0);
        return true;
      }
      case cmd::k3dBindGbScreentarget: {
        auto it = targets.find(arg(b));
        if (it == targets.end()) return object_error("BIND_GB_SCREENTARGET: not defined"), true;
        const uint32_t sid = arg(b + 1);
        if (sid != def::kInvalidId) {
          auto s = gb_surfaces.find(sid);
          if (s == gb_surfaces.end()) return object_error("BIND_GB_SCREENTARGET: surface not defined"), true;
          if ((s->second.flags & def::kSurfaceScreentarget) == 0) return object_error("BIND_GB_SCREENTARGET: surface without SCREENTARGET"), true;
          if (s->second.width < it->second.width || s->second.height < it->second.height) return object_error("BIND_GB_SCREENTARGET: surface too small"), true;
          if (arg(b + 2) != 0 || arg(b + 3) != 0) return object_error("BIND_GB_SCREENTARGET: face or mip not 0"), true;
        } else {
          std::fill(it->second.image.begin(), it->second.image.end(), 0);   // blanked
        }
        it->second.sid = sid;
        return true;
      }
      case cmd::k3dUpdateGbScreentarget: {
        auto it = targets.find(arg(b));
        if (it == targets.end()) return object_error("UPDATE_GB_SCREENTARGET: not defined"), true;
        Target& t = it->second;
        const uint32_t x = arg(b + 1), y = arg(b + 2), rw = arg(b + 3), rh = arg(b + 4);
        if (rw == 0 || rh == 0 || uint64_t{x} + rw > t.width || uint64_t{y} + rh > t.height) return object_error("UPDATE_GB_SCREENTARGET: rectangle"), true;
        if (t.sid == def::kInvalidId) return true;   // a blank target shows nothing
        auto s = gb_surfaces.find(t.sid);
        if (s == gb_surfaces.end()) return object_error("UPDATE_GB_SCREENTARGET: bound surface gone"), true;
        const GbSurface& surface = s->second;
        for (uint32_t row = y; row < y + rh; ++row)
          for (uint32_t col = x; col < x + rw; ++col) {
            const uint64_t at = (uint64_t{row} * surface.width + col) * 4;
            if (at + 4 > surface.host.size()) return object_error("UPDATE_GB_SCREENTARGET: surface image short"), true;
            memcpy(&t.image[uint64_t{row} * t.width + col], surface.host.data() + at, 4);
          }
        ++t.updates;
        return true;
      }
      case cmd::k3dDestroyGbScreentarget:
        if (targets.erase(arg(b)) == 0) object_error("DESTROY_GB_SCREENTARGET: not defined");
        return true;
      default: return false;
    }
  }
  // ---- 3D (contexts, COTables, shaders, queries) ----
  static constexpr uint32_t kCotableEntry[12] = {32, 32, 32, 1024, 128, 16, 32, 64, 2048, 16, 32, 64};
  static uint32_t cotable_marker(uint32_t type, uint32_t id) { return 0xC0000000u | type << 16 | id; }
  void mob_store(const Mob& m, uint64_t offset, uint32_t v) const { store32(mob_address(m, offset), v); }
  Context3d* dx_current(const char* what) {
    if (dx_context_ == 0xFFFFFFFFu) return object_error(std::string(what) + ": not in a DX context command buffer"), nullptr;
    auto it = dx_contexts.find(dx_context_);
    if (it == dx_contexts.end()) return object_error(std::string(what) + ": DX context not defined"), nullptr;
    if (it->second.mob == 0xFFFFFFFFu) return object_error(std::string(what) + ": DX context not bound"), nullptr;
    return &it->second;
  }
  // A define of entry `id` in COTable `type` of `c`: the table bound and large enough.
  bool cotable_define(Context3d& c, uint32_t type, uint32_t id, const char* what) {
    Cotable& t = c.cotables[type];
    if (t.mob == 0xFFFFFFFFu || !mobs.count(t.mob)) return object_error(std::string(what) + ": COTable not bound"), false;
    if (uint64_t{id + 1} * kCotableEntry[type] > mobs[t.mob].size) return object_error(std::string(what) + ": id beyond the COTable"), false;
    if (t.entries.count(id)) return object_error(std::string(what) + ": id already defined"), false;
    t.entries[id] = cotable_marker(type, id);
    return true;
  }
  // The device's result of a query into MOB `mob` at `offset`: pre-DX {12, state, samples}; DX {state, result}.
  void write_query_result(uint32_t mob, uint32_t offset, bool dx, uint32_t type, bool final_) {
    auto it = mobs.find(mob);
    if (it == mobs.end()) return object_error("query result: MOB not defined");
    const uint32_t bytes = dx ? 4 + (type < 16 ? std::array<uint32_t, 16>{4, 8, 12, 88, 4, 16, 4, 8, 16, 16, 16, 16, 4, 4, 4, 4}[type] : 0) : 12;
    if (uint64_t{offset} + bytes > it->second.size) return object_error("query result beyond its MOB");
    const uint32_t state = !final_ ? def::kQuerystatePending : (query_fail ? def::kQuerystateFailed : def::kQuerystateSucceeded);
    if (!dx) {
      mob_store(it->second, offset, 12);
      mob_store(it->second, offset + 4, state);
      mob_store(it->second, offset + 8, final_ ? query_samples : 0);
      return;
    }
    mob_store(it->second, offset, state);
    for (uint32_t i = 4; i < bytes; i += 4) mob_store(it->second, offset + i, !final_ ? 0 : (i == 4 ? query_samples : (i % 8 == 4 ? i : 0)));
  }
  bool check_sm23_in_mob(const Mob& m, uint32_t offset, uint32_t size, uint32_t type, std::vector<uint32_t>& out) {
    if (size < 8 || size % 4 != 0 || uint64_t{offset} + size > m.size) return object_error("BIND_GB_SHADER: code outside its MOB"), false;
    out.clear();
    for (uint32_t i = 0; i < size; i += 4) out.push_back(mob_word(m, offset + i));
    if ((out[0] >> 16) != (type == def::kShadertypeVs ? 0xFFFEu : 0xFFFFu)) return object_error("BIND_GB_SHADER: version token of another type"), false;
    if (out.back() != 0x0000FFFFu) return object_error("BIND_GB_SHADER: no END token"), false;
    return true;
  }
  // ---- pre-DX rendering (11.2): the image a render command reads or writes ----
  struct SurfaceImage {
    uint8_t* bytes = nullptr;
    uint32_t width = 0, height = 0, bpp = 0, format = 0;
  };
  // Level 0 of face 0 of a surface (GB: its device copy, which starts with that level; host: its image), or none.
  SurfaceImage surface_image(uint32_t sid) {
    SurfaceImage out;
    auto g = gb_surfaces.find(sid);
    if (g != gb_surfaces.end()) {
      if (g->second.format >= def::kFormatCount || g->second.host.empty()) return out;
      out.bpp = def::kFormats[g->second.format].bytes_per_block;
      out.width = g->second.width, out.height = g->second.height, out.format = g->second.format;
      if (uint64_t{out.width} * out.height * out.bpp > g->second.host.size()) return SurfaceImage{};
      out.bytes = g->second.host.data();
      return out;
    }
    auto h = host_surfaces.find(sid);
    if (h == host_surfaces.end() || h->second.format >= def::kFormatCount || h->second.sizes.empty()) return out;
    out.bpp = def::kFormats[h->second.format].bytes_per_block;
    out.width = h->second.sizes[0][0], out.height = h->second.sizes[0][1], out.format = h->second.format;
    std::vector<uint8_t>& image = h->second.images[0];
    image.resize(uint64_t{out.width} * out.height * out.bpp);
    out.bytes = image.data();
    return out;
  }
  bool surface_exists(uint32_t sid) const { return gb_surfaces.count(sid) != 0 || host_surfaces.count(sid) != 0; }
  // Reads a 32-bit pixel of level 0 (tests).
  uint32_t surface_pixel(uint32_t sid, uint32_t x, uint32_t y) {
    const SurfaceImage s = surface_image(sid);
    if (s.bytes == nullptr || s.bpp != 4 || x >= s.width || y >= s.height) return 0xDEADBEEFu;
    uint32_t v;
    memcpy(&v, s.bytes + (uint64_t{y} * s.width + x) * 4, 4);
    return v;
  }
  Context3d* render_context(uint32_t cid, const char* what) {
    if (legacy_contexts.count(cid)) return &legacy_contexts[cid];
    if (gb_contexts.count(cid)) {
      Context3d& c = gb_contexts[cid];
      if (c.mob == 0xFFFFFFFFu) return object_error(std::string(what) + ": guest-backed context not bound"), nullptr;
      return &c;
    }
    return object_error(std::string(what) + ": context not defined"), nullptr;
  }
  bool apply_render_locked(uint32_t id, const std::vector<uint32_t>& w) {
    auto arg = [&](size_t i) -> uint32_t { return i < w.size() ? w[i] : 0; };
    const size_t b = 2;
    const uint32_t kInvalid = 0xFFFFFFFFu;
    const size_t body = w.size() - b;
    switch (id) {
      case cmd::k3dSetrenderstate: {
        Context3d* c = render_context(arg(b), "SETRENDERSTATE");
        if (c == nullptr) return true;
        if (body < 3 || (body - 1) % 2 != 0) return object_error("SETRENDERSTATE: size"), true;
        for (size_t i = b + 1; i + 1 < w.size(); i += 2) {
          if (w[i] < def::kRsMin || w[i] >= def::kRsMax) return object_error("SETRENDERSTATE: unknown state"), true;
          c->render_states[w[i]] = w[i + 1];
        }
        return true;
      }
      case cmd::k3dSettexturestate: {
        Context3d* c = render_context(arg(b), "SETTEXTURESTATE");
        if (c == nullptr) return true;
        if (body < 4 || (body - 1) % 3 != 0) return object_error("SETTEXTURESTATE: size"), true;
        for (size_t i = b + 1; i + 2 < w.size(); i += 3) {
          if (w[i + 1] < def::kTsMin || w[i + 1] >= def::kTsMax) return object_error("SETTEXTURESTATE: unknown state"), true;
          if (w[i + 1] == def::kTsBindTexture && w[i + 2] != kInvalid && !surface_exists(w[i + 2])) return object_error("SETTEXTURESTATE: no such surface"), true;
          c->texture_states[uint64_t{w[i]} << 32 | w[i + 1]] = w[i + 2];
        }
        return true;
      }
      case cmd::k3dSetrendertarget: {
        Context3d* c = render_context(arg(b), "SETRENDERTARGET");
        if (c == nullptr) return true;
        if (body != 5 || arg(b + 1) >= def::kRtMax) return object_error("SETRENDERTARGET: body"), true;
        if (arg(b + 2) != kInvalid && !surface_exists(arg(b + 2))) return object_error("SETRENDERTARGET: no such surface"), true;
        c->render_targets[arg(b + 1)] = {arg(b + 2), arg(b + 3), arg(b + 4)};
        return true;
      }
      case cmd::k3dSetviewport:
      case cmd::k3dSetscissorrect:
      case cmd::k3dSetzrange: {
        Context3d* c = render_context(arg(b), "SET viewport/scissor/zrange");
        if (c == nullptr) return true;
        const size_t want = id == cmd::k3dSetzrange ? 3 : 5;
        if (body != want) return object_error("SET viewport/scissor/zrange: body"), true;
        std::vector<uint32_t> v(w.begin() + b + 1, w.end());
        (id == cmd::k3dSetviewport ? c->viewport : id == cmd::k3dSetscissorrect ? c->scissor : c->zrange) = v;
        return true;
      }
      case cmd::k3dClear: {
        Context3d* c = render_context(arg(b), "CLEAR");
        if (c == nullptr) return true;
        const uint32_t flags = arg(b + 1), color = arg(b + 2);
        if (body < 5 || (body - 5) % 4 != 0 || body == 5) return object_error("CLEAR: no rectangles"), true;
        if (flags == 0 || (flags & ~7u) != 0) return object_error("CLEAR: flags"), true;
        auto target = [&](uint32_t type) -> uint32_t {
          auto it = c->render_targets.find(type);
          return it == c->render_targets.end() ? kInvalid : it->second[0];
        };
        std::vector<uint32_t> colour_targets;
        for (uint32_t n = 0; n < def::kMaxRtColor; ++n) {
          const uint32_t sid = target(def::kRtColor0 + n);
          if (sid != kInvalid) colour_targets.push_back(sid);
        }
        if ((flags & def::kClearColor) && colour_targets.empty()) return object_error("CLEAR: colour without a colour target"), true;
        if ((flags & def::kClearDepth) && target(def::kRtDepth) == kInvalid) return object_error("CLEAR: depth without a depth target"), true;
        if ((flags & def::kClearStencil) && target(def::kRtStencil) == kInvalid) return object_error("CLEAR: stencil without a stencil target"), true;
        c->clears.emplace_back(w.begin() + b + 1, w.end());
        if (flags & def::kClearColor) {
          for (uint32_t sid : colour_targets) {   // (the protocol clears every bound colour target)
            const SurfaceImage s = surface_image(sid);
            if (s.bytes == nullptr || s.bpp != 4) return object_error("CLEAR: colour target not a 32-bit image"), true;
            for (size_t r = b + 5; r + 3 < w.size(); r += 4) {
              const uint32_t x = w[r], y = w[r + 1], rw = w[r + 2], rh = w[r + 3];
              if (uint64_t{x} + rw > s.width || uint64_t{y} + rh > s.height) return object_error("CLEAR: rectangle outside the target"), true;
              for (uint32_t j = 0; j < rh; ++j)
                for (uint32_t i = 0; i < rw; ++i) memcpy(s.bytes + ((uint64_t{y} + j) * s.width + x + i) * 4, &color, 4);
            }
          }
        }
        return true;
      }
      case cmd::k3dDrawPrimitives: {
        Context3d* c = render_context(arg(b), "DRAW_PRIMITIVES");
        if (c == nullptr) return true;
        const uint32_t decls = arg(b + 1), ranges = arg(b + 2);
        if (decls == 0 || decls > reg::kMaxVertexArrays || ranges == 0 || ranges > reg::kMaxDrawPrimitiveRanges) return object_error("DRAW_PRIMITIVES: counts"), true;
        const size_t need = 3 + 9 * size_t{decls} + 7 * size_t{ranges};
        if (body != need && body != need + decls) return object_error("DRAW_PRIMITIVES: size"), true;
        if (c->render_targets.empty()) return object_error("DRAW_PRIMITIVES: no render target"), true;
        Context3d::Draw d;
        for (uint32_t k = 0; k < decls; ++k) {
          std::vector<uint32_t> decl(w.begin() + b + 3 + 9 * k, w.begin() + b + 12 + 9 * k);
          if (decl[0] >= def::kDecltypeMax || decl[2] >= def::kDeclusageMax) return object_error("DRAW_PRIMITIVES: declaration identity"), true;
          if (!surface_exists(decl[4])) return object_error("DRAW_PRIMITIVES: vertex array surface"), true;
          d.decls.push_back(decl);
        }
        for (uint32_t k = 0; k < ranges; ++k) {
          const size_t o = b + 3 + 9 * size_t{decls} + 7 * k;
          std::vector<uint32_t> range(w.begin() + o, w.begin() + o + 7);
          if (range[0] == 0 || range[0] > def::kPrimitivePredxMax || range[1] == 0) return object_error("DRAW_PRIMITIVES: range type or count"), true;
          if (range[2] != kInvalid) {
            if (!surface_exists(range[2])) return object_error("DRAW_PRIMITIVES: index surface"), true;
            if ((range[5] != 2 && range[5] != 4) || range[4] != range[5]) return object_error("DRAW_PRIMITIVES: index width and stride"), true;
          }
          d.ranges.push_back(range);
        }
        if (!c->selected.count(def::kShadertypeVs) || !c->selected.count(def::kShadertypePs)) return object_error("DRAW_PRIMITIVES: no shaders selected"), true;
        d.states = c->render_states;
        d.textures = c->texture_states;
        d.selected = c->selected;
        d.constants = c->constants;
        d.targets = c->render_targets;
        c->draws.push_back(std::move(d));
        return true;
      }
      case cmd::k3dPresent: {
        const uint32_t sid = arg(b);
        if (!surface_exists(sid)) return object_error("PRESENT: no such surface"), true;
        if (body < 7 || (body - 1) % 6 != 0) return object_error("PRESENT: rectangles"), true;
        Present p;
        p.sid = sid;
        p.rects.assign(w.begin() + b + 1, w.end());
        const SurfaceImage s = surface_image(sid);
        const uint32_t x = p.rects[0], y = p.rects[1], rw = p.rects[2], rh = p.rects[3], sx = p.rects[4], sy = p.rects[5];
        if (s.bytes == nullptr || s.bpp != 4 || uint64_t{sx} + rw > s.width || uint64_t{sy} + rh > s.height) return object_error("PRESENT: source outside"), true;
        (void)x, (void)y;
        for (uint32_t j = 0; j < rh; ++j)
          for (uint32_t i = 0; i < rw; ++i) {
            uint32_t v;
            memcpy(&v, s.bytes + ((uint64_t{sy} + j) * s.width + sx + i) * 4, 4);
            p.pixels.push_back(v);
          }
        presents.push_back(std::move(p));
        return true;
      }
      case cmd::k3dBlitSurfaceToScreen: {
        // {srcImage {sid, face, mip}, srcRect, destScreenId, destRect} + clips: the source's pixels to the screen's image.
        const uint32_t sid = arg(b), mip = arg(b + 2), screen = arg(b + 7);
        const int32_t sl = int32_t(arg(b + 3)), st = int32_t(arg(b + 4)), sr = int32_t(arg(b + 5)), sb = int32_t(arg(b + 6));
        const int32_t dl = int32_t(arg(b + 8)), dt = int32_t(arg(b + 9)), dr = int32_t(arg(b + 10)), db = int32_t(arg(b + 11));
        if (mip != 0) return object_error("BLIT_SURFACE_TO_SCREEN: source not mip 0"), true;
        auto it = screens.find(screen);
        if (it == screens.end()) return object_error("BLIT_SURFACE_TO_SCREEN: screen not defined"), true;
        const SurfaceImage s = surface_image(sid);
        if (s.bytes == nullptr || s.bpp != 4) return object_error("BLIT_SURFACE_TO_SCREEN: no 32-bit surface"), true;
        if (sl < 0 || st < 0 || sr > int32_t(s.width) || sb > int32_t(s.height) || sr - sl != dr - dl || sb - st != db - dt)
          return object_error("BLIT_SURFACE_TO_SCREEN: rectangles"), true;
        Screen& scr = it->second;
        if (dl < 0 || dt < 0 || dr > int32_t(scr.width) || db > int32_t(scr.height)) return object_error("BLIT_SURFACE_TO_SCREEN: outside the screen"), true;
        scr.image.resize(uint64_t{scr.width} * scr.height);
        for (int32_t j = 0; j < sb - st; ++j)
          for (int32_t i = 0; i < sr - sl; ++i) {
            uint32_t v;
            memcpy(&v, s.bytes + ((uint64_t(st + j)) * s.width + uint64_t(sl + i)) * 4, 4);
            scr.image[uint64_t(dt + j) * scr.width + uint64_t(dl + i)] = v & 0x00FFFFFFu;
          }
        ++blits;
        return true;
      }
      default: return false;
    }
  }
  // DX state (11.3): in the command buffer of a bound DX context. Defines take a COTable entry (bound, large enough, free); destroys free it; every
  // id a SET names must be defined (or INVALID) in its table, every sid a defined surface; the bodies are recorded in the context's dx_state.
  bool apply_dx_state_locked(uint32_t id, const std::vector<uint32_t>& w) {
    struct Kind {
      uint32_t define, destroy, cotable;
      uint32_t body_bytes;   // the define's fixed body
      const char* name;
    };
    static const Kind kKinds[8] = {
        {cmd::k3dDxDefineRendertargetView, cmd::k3dDxDestroyRendertargetView, def::kCotableRtview, 28, "RENDERTARGET_VIEW"},
        {cmd::k3dDxDefineDepthstencilView, cmd::k3dDxDestroyDepthstencilView, def::kCotableDsview, 32, "DEPTHSTENCIL_VIEW"},
        {cmd::k3dDxDefineShaderresourceView, cmd::k3dDxDestroyShaderresourceView, def::kCotableSrview, 32, "SHADERRESOURCE_VIEW"},
        {cmd::k3dDxDefineElementlayout, cmd::k3dDxDestroyElementlayout, def::kCotableElementlayout, 4, "ELEMENTLAYOUT"},
        {cmd::k3dDxDefineBlendState, cmd::k3dDxDestroyBlendState, def::kCotableBlendstate, 104, "BLEND_STATE"},
        {cmd::k3dDxDefineDepthstencilState, cmd::k3dDxDestroyDepthstencilState, def::kCotableDepthstencil, 20, "DEPTHSTENCIL_STATE"},
        {cmd::k3dDxDefineRasterizerState, cmd::k3dDxDestroyRasterizerState, def::kCotableRasterizerstate, 32, "RASTERIZER_STATE"},
        {cmd::k3dDxDefineSamplerState, cmd::k3dDxDestroySamplerState, def::kCotableSampler, 44, "SAMPLER_STATE"}};
    auto arg = [&](size_t i) -> uint32_t { return i < w.size() ? w[i] : 0; };
    const size_t b = 2;
    const uint32_t kInvalid = 0xFFFFFFFFu;
    const uint32_t bytes = w.size() >= 2 ? w[1] : 0;
    auto record = [&](Context3d& c) { c.dx_state.emplace_back(id, std::vector<uint32_t>(w.begin() + 2, w.end())); };
    auto defined_in = [&](Context3d& c, uint32_t cotable, uint32_t object) {
      return object == kInvalid || c.cotables[cotable].entries.count(object) != 0;
    };
    for (const Kind& k : kKinds) {
      if (id == k.define) {
        const std::string what = std::string("DX_DEFINE_") + k.name;
        Context3d* c = dx_current(what.c_str());
        if (c == nullptr) return true;
        if (bytes < k.body_bytes || (id == cmd::k3dDxDefineElementlayout && (bytes - 4) % 24 != 0) ||
            (id != cmd::k3dDxDefineElementlayout && bytes != k.body_bytes))
          return object_error(what + ": body size"), true;
        if (k.cotable <= def::kCotableSrview && !surface_exists(arg(b + 1))) return object_error(what + ": no such surface"), true;
        if (!cotable_define(*c, k.cotable, arg(b), what.c_str())) return true;
        record(*c);
        return true;
      }
      if (id == k.destroy) {
        const std::string what = std::string("DX_DESTROY_") + k.name;
        Context3d* c = dx_current(what.c_str());
        if (c == nullptr) return true;
        if (!c->cotables[k.cotable].entries.erase(arg(b))) return object_error(what + ": not defined"), true;
        record(*c);
        return true;
      }
    }
    auto ids_defined = [&](Context3d& c, uint32_t cotable, size_t from, const char* what) {
      for (size_t i = from; i < w.size(); ++i)
        if (!defined_in(c, cotable, w[i])) return object_error(std::string(what) + ": an id is not defined"), false;
      return true;
    };
    switch (id) {
      case cmd::k3dDxSetRendertargets: {
        Context3d* c = dx_current("DX_SET_RENDERTARGETS");
        if (c == nullptr) return true;
        if (w.size() - 3 > 8) return object_error("DX_SET_RENDERTARGETS: more than 8 views"), true;
        if (!defined_in(*c, def::kCotableDsview, arg(b)) || !ids_defined(*c, def::kCotableRtview, b + 1, "DX_SET_RENDERTARGETS")) return true;
        record(*c);
        return true;
      }
      case cmd::k3dDxSetShaderResources:
      case cmd::k3dDxSetSamplers: {
        const bool srv = id == cmd::k3dDxSetShaderResources;
        const char* what = srv ? "DX_SET_SHADER_RESOURCES" : "DX_SET_SAMPLERS";
        Context3d* c = dx_current(what);
        if (c == nullptr) return true;
        const uint32_t start = arg(b), type = arg(b + 1), count = uint32_t(w.size() - 4);
        if (type < def::kShadertypeVs || type > def::kShadertypeCs || uint64_t{start} + count > (srv ? 128u : 16u))
          return object_error(std::string(what) + ": type or slots"), true;
        if (!ids_defined(*c, srv ? def::kCotableSrview : def::kCotableSampler, b + 2, what)) return true;
        record(*c);
        return true;
      }
      case cmd::k3dDxSetInputLayout:
      case cmd::k3dDxSetRasterizerState:
      case cmd::k3dDxSetBlendState:
      case cmd::k3dDxSetDepthstencilState: {
        const uint32_t table = id == cmd::k3dDxSetInputLayout       ? def::kCotableElementlayout
                               : id == cmd::k3dDxSetRasterizerState ? def::kCotableRasterizerstate
                               : id == cmd::k3dDxSetBlendState      ? def::kCotableBlendstate
                                                                    : def::kCotableDepthstencil;
        const uint32_t want = id == cmd::k3dDxSetBlendState ? 24 : id == cmd::k3dDxSetDepthstencilState ? 8 : 4;
        Context3d* c = dx_current("DX_SET_* state");
        if (c == nullptr) return true;
        if (bytes != want) return object_error("DX_SET_* state: body size"), true;
        if (!defined_in(*c, table, arg(b))) return object_error("DX_SET_* state: id not defined"), true;
        record(*c);
        return true;
      }
      case cmd::k3dDxSetVertexBuffers: {
        Context3d* c = dx_current("DX_SET_VERTEX_BUFFERS");
        if (c == nullptr) return true;
        if ((bytes - 4) % 12 != 0 || arg(b) + (bytes - 4) / 12 > def::kDxMaxVertexbuffers) return object_error("DX_SET_VERTEX_BUFFERS: slots"), true;
        for (size_t i = b + 1; i + 2 < w.size(); i += 3)
          if (w[i] != kInvalid && !surface_exists(w[i])) return object_error("DX_SET_VERTEX_BUFFERS: no such surface"), true;
        record(*c);
        return true;
      }
      case cmd::k3dDxSetIndexBuffer:
      case cmd::k3dDxSetSingleConstantBuffer: {
        const bool index = id == cmd::k3dDxSetIndexBuffer;
        const char* what = index ? "DX_SET_INDEX_BUFFER" : "DX_SET_SINGLE_CONSTANT_BUFFER";
        Context3d* c = dx_current(what);
        if (c == nullptr) return true;
        const uint32_t sid = index ? arg(b) : arg(b + 2);
        if (bytes != (index ? 12u : 20u)) return object_error(std::string(what) + ": body size"), true;
        if (sid != kInvalid && !surface_exists(sid)) return object_error(std::string(what) + ": no such surface"), true;
        if (!index && (arg(b) >= def::kDxMaxConstbuffers || arg(b + 1) < def::kShadertypeVs || arg(b + 1) > def::kShadertypeCs ||
                       arg(b + 4) > def::kDxMaxConstbufBindingSize))
          return object_error("DX_SET_SINGLE_CONSTANT_BUFFER: slot, type or size"), true;
        if (!index && sid != kInvalid) c->constants[arg(b + 1) << 16 | arg(b)] = {sid, arg(b + 3), arg(b + 4)};
        record(*c);
        return true;
      }
      case cmd::k3dDxSetTopology:
      case cmd::k3dDxSetViewports:
      case cmd::k3dDxSetScissorrects: {
        Context3d* c = dx_current("DX_SET_TOPOLOGY / VIEWPORTS / SCISSORRECTS");
        if (c == nullptr) return true;
        if (id == cmd::k3dDxSetViewports && ((bytes - 4) % 24 != 0 || (bytes - 4) / 24 > 16)) return object_error("DX_SET_VIEWPORTS: count"), true;
        if (id == cmd::k3dDxSetScissorrects && ((bytes - 4) % 16 != 0 || (bytes - 4) / 16 > 16)) return object_error("DX_SET_SCISSORRECTS: count"), true;
        if (id == cmd::k3dDxSetTopology && (arg(b) == 0 || arg(b) >= def::kPrimitiveMax)) return object_error("DX_SET_TOPOLOGY: value"), true;
        record(*c);
        return true;
      }
      case cmd::k3dDxDraw: case cmd::k3dDxDrawIndexed: case cmd::k3dDxDrawInstanced: case cmd::k3dDxDrawIndexedInstanced:
      case cmd::k3dDxDrawAuto: {
        Context3d* c = dx_current("DX_DRAW*");
        if (c == nullptr) return true;
        const uint32_t want = id == cmd::k3dDxDraw ? 8 : id == cmd::k3dDxDrawIndexed ? 12 : id == cmd::k3dDxDrawInstanced ? 16
                              : id == cmd::k3dDxDrawIndexedInstanced ? 20 : 4;
        if (bytes != want) return object_error("DX_DRAW*: body size"), true;
        record(*c);
        return true;
      }
      case cmd::k3dDxClearRendertargetView:
      case cmd::k3dDxClearDepthstencilView: {
        const bool rt = id == cmd::k3dDxClearRendertargetView;
        Context3d* c = dx_current("DX_CLEAR_*_VIEW");
        if (c == nullptr) return true;
        const uint32_t view = rt ? arg(b) : arg(b + 1);
        if (bytes != (rt ? 20u : 12u)) return object_error("DX_CLEAR_*_VIEW: body size"), true;
        if (!c->cotables[rt ? def::kCotableRtview : def::kCotableDsview].entries.count(view)) return object_error("DX_CLEAR_*_VIEW: view not defined"), true;
        record(*c);
        return true;
      }
      default: return false;
    }
  }
  bool apply_3d_locked(uint32_t id, const std::vector<uint32_t>& w) {
    auto arg = [&](size_t i) -> uint32_t { return i < w.size() ? w[i] : 0; };
    const size_t b = 2;
    const uint32_t kInvalid = 0xFFFFFFFFu;
    auto define_context = [&](std::map<uint32_t, Context3d>& table, uint32_t otable, uint32_t entry, const char* what) {
      const uint32_t cid = arg(b);
      if (otable != ~0u) {
        if (!otables[otable].set) return object_error(std::string(what) + " before its OTable");
        if (cid >= otables[otable].size / entry) return object_error(std::string(what) + ": id beyond the OTable");
      } else if (cid >= 256) {
        return object_error(std::string(what) + ": id at or above SVGA3D_HB_MAX_CONTEXT_IDS");
      }
      if (table.count(cid) && otable != ~0u) return object_error(std::string(what) + ": id already defined");
      for (auto* other : {&legacy_contexts, &gb_contexts, &dx_contexts})
        if (other != &table && other->count(cid)) return object_error(std::string(what) + ": id in use by a context of another kind");
      table[cid] = Context3d{};   // (legacy: an existing id is replaced, 11.2)
    };
    auto bind_context = [&](std::map<uint32_t, Context3d>& table, uint32_t bytes, uint32_t magic, const char* what) {
      auto it = table.find(arg(b));
      if (it == table.end()) return object_error(std::string(what) + ": context not defined");
      const uint32_t mob = arg(b + 1), valid = arg(b + 2);
      Context3d& c = it->second;
      if (mob == kInvalid) {
        if (&table == &dx_contexts)
          for (const Cotable& t : c.cotables)
            if (t.mob != kInvalid) object_error("DX_BIND_CONTEXT INVALID: a COTable is still bound");
        c.mob = kInvalid;
        return;
      }
      auto m = mobs.find(mob);
      if (m == mobs.end() || m->second.size < bytes) return object_error(std::string(what) + ": backing MOB missing or too small");
      if (valid > 1) return object_error(std::string(what) + ": validContents not 0 or 1");
      if (valid == 1 && (mob_word(m->second, 0) != magic || mob_word(m->second, 4) != arg(b)))
        object_error(std::string(what) + ": validContents 1 but the MOB does not hold read-back state");
      c.mob = mob;
      c.last_valid_contents = valid == 1;
      ++c.binds;
    };
    auto readback_context = [&](std::map<uint32_t, Context3d>& table, uint32_t magic, const char* what) {
      auto it = table.find(arg(b));
      if (it == table.end() || it->second.mob == kInvalid || !mobs.count(it->second.mob)) return object_error(std::string(what) + ": not bound");
      ++it->second.readbacks;
      const Mob& m = mobs[it->second.mob];
      mob_store(m, 0, magic);
      mob_store(m, 4, arg(b));
      mob_store(m, 8, it->second.readbacks);
    };
    auto destroy_context = [&](std::map<uint32_t, Context3d>& table, const char* what) {
      auto it = table.find(arg(b));
      if (it == table.end()) return object_error(std::string(what) + ": not defined");
      if (it->second.mob != kInvalid) object_error(std::string(what) + ": still bound");
      table.erase(it);
    };
    switch (id) {
      case cmd::k3dContextDefine: define_context(legacy_contexts, ~0u, 0, "CONTEXT_DEFINE"); return true;
      case cmd::k3dContextDestroy:
        if (legacy_contexts.erase(arg(b)) == 0) object_error("CONTEXT_DESTROY: not defined");
        return true;
      case cmd::k3dDefineGbContext: define_context(gb_contexts, def::kOtableContext, 8, "DEFINE_GB_CONTEXT"); return true;
      case cmd::k3dBindGbContext: bind_context(gb_contexts, 16384, 0xC7C7C7C7u, "BIND_GB_CONTEXT"); return true;
      case cmd::k3dReadbackGbContext: readback_context(gb_contexts, 0xC7C7C7C7u, "READBACK_GB_CONTEXT"); return true;
      case cmd::k3dDestroyGbContext: destroy_context(gb_contexts, "DESTROY_GB_CONTEXT"); return true;
      case cmd::k3dDxDefineContext: define_context(dx_contexts, def::kOtableDxcontext, 8, "DX_DEFINE_CONTEXT"); return true;
      case cmd::k3dDxBindContext: bind_context(dx_contexts, 8192, 0xD7D7D7D7u, "DX_BIND_CONTEXT"); return true;
      case cmd::k3dDxReadbackContext: readback_context(dx_contexts, 0xD7D7D7D7u, "DX_READBACK_CONTEXT"); return true;
      case cmd::k3dDxDestroyContext: destroy_context(dx_contexts, "DX_DESTROY_CONTEXT"); return true;
      case cmd::k3dDxSetCotable:
      case cmd::k3dDxGrowCotable: {
        const char* what = id == cmd::k3dDxSetCotable ? "DX_SET_COTABLE" : "DX_GROW_COTABLE";
        auto it = dx_contexts.find(arg(b));
        if (it == dx_contexts.end()) return object_error(std::string(what) + ": context not defined"), true;
        if (it->second.mob == kInvalid) return object_error(std::string(what) + ": context not bound"), true;
        const uint32_t mob = arg(b + 1), type = arg(b + 2), valid = arg(b + 3);
        if (type >= 12) return object_error(std::string(what) + ": bad type"), true;
        Cotable& t = it->second.cotables[type];
        if (id == cmd::k3dDxGrowCotable) {
          if ((regs_[reg::kRegCap2] & reg::kCap2GrowOtable) == 0) return object_error("DX_GROW_COTABLE without the capability"), true;
          if (t.mob == kInvalid || !mobs.count(t.mob)) return object_error("DX_GROW_COTABLE: the old table is not bound or its MOB is gone"), true;
        }
        if (mob == kInvalid) {
          if (valid != 0) object_error(std::string(what) + ": unbind with a valid size");
          t.mob = kInvalid;
          t.valid = 0;
          return true;
        }
        auto m = mobs.find(mob);
        if (m == mobs.end()) return object_error(std::string(what) + ": MOB not defined"), true;
        if (valid > m->second.size) return object_error(std::string(what) + ": valid size above the MOB"), true;
        // The new MOB must hold the entries the device has, followed by invalid (zero) entries.
        for (const auto& e : t.entries) {
          const uint64_t at = uint64_t{e.first} * kCotableEntry[type];
          if (at < valid && mob_word(m->second, at) != e.second) object_error(std::string(what) + ": an entry is not in the new MOB");
          if (at >= valid && id == cmd::k3dDxGrowCotable) object_error("DX_GROW_COTABLE: a defined entry lies beyond the valid size");
        }
        for (uint64_t at = valid; at < m->second.size; at += 4)
          if (mob_word(m->second, at) != 0) {
            object_error(std::string(what) + ": bytes after the valid size are not zero");
            break;
          }
        if (valid == 0 && id == cmd::k3dDxSetCotable) t.entries.clear();   // (an empty table: the device forgets what it had)
        t.mob = mob;
        t.valid = valid;
        return true;
      }
      case cmd::k3dDxReadbackCotable: {
        auto it = dx_contexts.find(arg(b));
        const uint32_t type = arg(b + 1);
        if (it == dx_contexts.end() || type >= 12) return object_error("DX_READBACK_COTABLE: bad context or type"), true;
        Cotable& t = it->second.cotables[type];
        if (t.mob == kInvalid || !mobs.count(t.mob)) return object_error("DX_READBACK_COTABLE: not bound"), true;
        const Mob& m = mobs[t.mob];
        for (uint64_t at = 0; at < m.size; at += 4) mob_store(m, at, 0);
        for (const auto& e : t.entries) mob_store(m, uint64_t{e.first} * kCotableEntry[type], e.second);
        return true;
      }
      // ---- pre-DX shaders ----
      case cmd::k3dShaderDefine: {
        const uint32_t cid = arg(b), shid = arg(b + 1), type = arg(b + 2);
        if (!legacy_contexts.count(cid)) return object_error("SHADER_DEFINE: context not defined"), true;
        if (type != def::kShadertypeVs && type != def::kShadertypePs) return object_error("SHADER_DEFINE: type"), true;
        Shader3d sh;
        sh.type = type, sh.cid = cid;
        sh.tokens.assign(w.begin() + b + 3, w.end());
        if (sh.tokens.size() < 2 || sh.tokens.back() != 0x0000FFFFu) return object_error("SHADER_DEFINE: no END token"), true;
        host_shaders[uint64_t{cid} << 32 | uint64_t{type} << 16 | shid] = sh;
        return true;
      }
      case cmd::k3dShaderDestroy:
        if (host_shaders.erase(uint64_t{arg(b)} << 32 | uint64_t{arg(b + 2)} << 16 | arg(b + 1)) == 0) object_error("SHADER_DESTROY: not defined");
        return true;
      case cmd::k3dDefineGbShader: {
        const uint32_t shid = arg(b), type = arg(b + 1), size = arg(b + 2);
        if (!otables[def::kOtableShader].set || shid >= otables[def::kOtableShader].size / 16) return object_error("DEFINE_GB_SHADER: id"), true;
        if (gb_shaders.count(shid)) return object_error("DEFINE_GB_SHADER: id already defined"), true;
        if (type != def::kShadertypeVs && type != def::kShadertypePs) return object_error("DEFINE_GB_SHADER: type"), true;
        Shader3d sh;
        sh.type = type, sh.size = size;
        gb_shaders[shid] = sh;
        return true;
      }
      case cmd::k3dBindGbShader: {
        auto it = gb_shaders.find(arg(b));
        if (it == gb_shaders.end()) return object_error("BIND_GB_SHADER: not defined"), true;
        const uint32_t mob = arg(b + 1), offset = arg(b + 2);
        if (mob == kInvalid) {
          it->second.mob = kInvalid;
          return true;
        }
        auto m = mobs.find(mob);
        if (m == mobs.end()) return object_error("BIND_GB_SHADER: MOB not defined"), true;
        if (!check_sm23_in_mob(m->second, offset, it->second.size, it->second.type, it->second.tokens)) return true;
        it->second.mob = mob, it->second.offset = offset;
        return true;
      }
      case cmd::k3dDestroyGbShader: {
        auto it = gb_shaders.find(arg(b));
        if (it == gb_shaders.end()) return object_error("DESTROY_GB_SHADER: not defined"), true;
        if (it->second.mob != kInvalid) object_error("DESTROY_GB_SHADER: still bound");
        gb_shaders.erase(it);
        return true;
      }
      case cmd::k3dSetShader: {
        const uint32_t cid = arg(b), type = arg(b + 1), shid = arg(b + 2);
        Context3d* c = legacy_contexts.count(cid) ? &legacy_contexts[cid] : (gb_contexts.count(cid) ? &gb_contexts[cid] : nullptr);
        if (c == nullptr) return object_error("SET_SHADER: context not defined"), true;
        if (shid != kInvalid) {
          const bool legacy = legacy_contexts.count(cid) != 0;
          const bool found = legacy ? host_shaders.count(uint64_t{cid} << 32 | uint64_t{type} << 16 | shid) != 0
                                    : (gb_shaders.count(shid) != 0 && gb_shaders[shid].type == type && gb_shaders[shid].mob != kInvalid);
          if (!found) return object_error("SET_SHADER: no such shader of the type"), true;
        }
        c->selected[type] = shid;
        return true;
      }
      case cmd::k3dSetShaderConst:
      case cmd::k3dSetGbShaderconstsInline: {
        const bool gb = id == cmd::k3dSetGbShaderconstsInline;
        const uint32_t cid = arg(b), reg0 = arg(b + 1), type = arg(b + 2), ctype = arg(b + 3);
        auto& table = gb ? gb_contexts : legacy_contexts;
        if (!table.count(cid)) return object_error("SET_SHADER_CONST: context not defined"), true;
        const size_t values = w.size() - (b + 4);
        if (values == 0 || values % 4 != 0 || ctype > 2) return object_error("SET_SHADER_CONST: values"), true;
        for (size_t r = 0; r < values / 4; ++r)
          table[cid].constants[type << 16 | ctype << 12 | (reg0 + static_cast<uint32_t>(r))] =
              std::vector<uint32_t>(w.begin() + b + 4 + 4 * r, w.begin() + b + 8 + 4 * r);
        return true;
      }
      // ---- pre-DX queries ----
      case cmd::k3dBeginGbQuery:
      case cmd::k3dBeginQuery: {
        auto& table = id == cmd::k3dBeginGbQuery ? gb_contexts : legacy_contexts;
        auto it = table.find(arg(b));
        if (it == table.end()) return object_error("BEGIN_QUERY: context not defined"), true;
        if (id == cmd::k3dBeginGbQuery && it->second.mob == kInvalid) return object_error("BEGIN_GB_QUERY: context not bound"), true;
        if (arg(b + 1) != def::kQuerytypeOcclusion) return object_error("BEGIN_QUERY: type"), true;
        if (it->second.active_queries.count(arg(b + 1))) object_error("BEGIN_QUERY: already active");
        it->second.active_queries[arg(b + 1)] = 1;
        return true;
      }
      case cmd::k3dEndGbQuery:
      case cmd::k3dEndQuery:
      case cmd::k3dWaitForGbQuery:
      case cmd::k3dWaitForQuery: {
        const bool gb = id == cmd::k3dEndGbQuery || id == cmd::k3dWaitForGbQuery;
        const bool wait = id == cmd::k3dWaitForGbQuery || id == cmd::k3dWaitForQuery;
        auto& table = gb ? gb_contexts : legacy_contexts;
        auto it = table.find(arg(b));
        // (A wait needs only the result's place: the dummy query of 10.5 step 4 waits under whatever context id it is given.)
        if (!wait && it == table.end()) return object_error("END_QUERY: context not defined"), true;
        if (!wait) {
          if (!it->second.active_queries.count(arg(b + 1))) return object_error("END_QUERY: not active"), true;
          it->second.active_queries.erase(arg(b + 1));
        }
        if (gb) {
          write_query_result(arg(b + 2), arg(b + 3), false, 0, wait);
        } else {
          uint8_t* at = nullptr;
          if (arg(b + 2) == reg::kGmrFramebuffer) at = uint64_t{arg(b + 3)} + 12 <= vram.size() ? vram.data() + arg(b + 3) : nullptr;
          else at = guest_bytes(arg(b + 2), arg(b + 3), 12);
          if (at == nullptr) return object_error("END_QUERY: result outside guest memory"), true;
          const uint32_t r[3] = {12, wait ? (query_fail ? def::kQuerystateFailed : def::kQuerystateSucceeded) : def::kQuerystatePending,
                                 wait ? query_samples : 0};
          memcpy(at, r, 12);
        }
        return true;
      }
      // ---- DX shaders ----
      case cmd::k3dDxDefineShader: {
        Context3d* c = dx_current("DX_DEFINE_SHADER");
        if (c == nullptr) return true;
        const uint32_t shid = arg(b), type = arg(b + 1), size = arg(b + 2);
        if (type < def::kShadertypeVs || type > def::kShadertypeCs) return object_error("DX_DEFINE_SHADER: type"), true;
        if (!cotable_define(*c, def::kCotableDxshader, shid, "DX_DEFINE_SHADER")) return true;
        Shader3d sh;
        sh.type = type, sh.size = size, sh.cid = dx_context_;
        dx_shaders[uint64_t{dx_context_} << 32 | shid] = sh;
        return true;
      }
      case cmd::k3dDxBindShader: {
        const uint32_t cid = arg(b), shid = arg(b + 1), mob = arg(b + 2), offset = arg(b + 3);
        auto it = dx_shaders.find(uint64_t{cid} << 32 | shid);
        if (it == dx_shaders.end()) return object_error("DX_BIND_SHADER: not defined"), true;
        if (mob == kInvalid) {
          it->second.mob = kInvalid;
          return true;
        }
        auto m = mobs.find(mob);
        const uint32_t size = it->second.size;
        if (m == mobs.end() || uint64_t{offset} + size > m->second.size || size < 8 + 16) return object_error("DX_BIND_SHADER: code outside its MOB"), true;
        const uint32_t program = mob_word(m->second, offset), words = mob_word(m->second, offset + 4);
        static constexpr uint32_t kType[6] = {2, 1, 3, 4, 5, 6};
        if ((program >> 16) > 5 || kType[program >> 16] != it->second.type) return object_error("DX_BIND_SHADER: program type"), true;
        const uint64_t sig = offset + uint64_t{words} * 4;
        if (sig + 16 > uint64_t{offset} + size || mob_word(m->second, sig) != def::kSvgadxSignatureHeaderVersion0)
          return object_error("DX_BIND_SHADER: no signature after the code"), true;
        const uint64_t entries = uint64_t{mob_word(m->second, sig + 4)} + mob_word(m->second, sig + 8) + mob_word(m->second, sig + 12);
        if (uint64_t{words} * 4 + 16 + 20 * entries != size) return object_error("DX_BIND_SHADER: sizeInBytes is not code + signature"), true;
        it->second.tokens.clear();
        for (uint32_t i = 0; i < words; ++i) it->second.tokens.push_back(mob_word(m->second, offset + 4ull * i));
        it->second.mob = mob, it->second.offset = offset;
        return true;
      }
      case cmd::k3dDxSetShader: {
        Context3d* c = dx_current("DX_SET_SHADER");
        if (c == nullptr) return true;
        const uint32_t shid = arg(b), type = arg(b + 1);
        if (shid != kInvalid) {
          auto it = dx_shaders.find(uint64_t{dx_context_} << 32 | shid);
          if (it == dx_shaders.end() || it->second.type != type || it->second.mob == kInvalid)
            return object_error("DX_SET_SHADER: no bound shader of the type"), true;
        }
        c->selected[type] = shid;
        return true;
      }
      case cmd::k3dDxDestroyShader: {
        Context3d* c = dx_current("DX_DESTROY_SHADER");
        if (c == nullptr) return true;
        auto it = dx_shaders.find(uint64_t{dx_context_} << 32 | arg(b));
        if (it == dx_shaders.end()) return object_error("DX_DESTROY_SHADER: not defined"), true;
        if (it->second.mob != kInvalid) object_error("DX_DESTROY_SHADER: still bound");
        dx_shaders.erase(it);
        c->cotables[def::kCotableDxshader].entries.erase(arg(b));
        return true;
      }
      // ---- DX queries ----
      case cmd::k3dDxDefineQuery: {
        Context3d* c = dx_current("DX_DEFINE_QUERY");
        if (c == nullptr) return true;
        if (arg(b + 1) >= 16 || (arg(b + 2) & ~1u) != 0) return object_error("DX_DEFINE_QUERY: type or flags"), true;
        if (!cotable_define(*c, def::kCotableDxquery, arg(b), "DX_DEFINE_QUERY")) return true;
        DxQuery q;
        q.type = arg(b + 1), q.flags = arg(b + 2);
        dx_queries[uint64_t{dx_context_} << 32 | arg(b)] = q;
        return true;
      }
      case cmd::k3dDxBindQuery:
      case cmd::k3dDxSetQueryOffset:
      case cmd::k3dDxBeginQuery:
      case cmd::k3dDxEndQuery:
      case cmd::k3dDxReadbackQuery:
      case cmd::k3dDxDestroyQuery: {
        Context3d* c = dx_current("DX query command");
        if (c == nullptr) return true;
        auto it = dx_queries.find(uint64_t{dx_context_} << 32 | arg(b));
        if (it == dx_queries.end()) return object_error("DX query command: query not defined"), true;
        DxQuery& q = it->second;
        switch (id) {
          case cmd::k3dDxBindQuery:
            if (arg(b + 1) != kInvalid && !mobs.count(arg(b + 1))) return object_error("DX_BIND_QUERY: MOB not defined"), true;
            q.mob = arg(b + 1);
            return true;
          case cmd::k3dDxSetQueryOffset: q.offset = arg(b + 1); return true;
          case cmd::k3dDxBeginQuery:
            if (q.type == def::kQuerytypeTimestamp) object_error("DX_BEGIN_QUERY of a timestamp");
            if (q.active) object_error("DX_BEGIN_QUERY: already active");
            q.active = true, q.ended = false;
            if (q.mob != kInvalid) write_query_result(q.mob, q.offset, true, q.type, false);
            return true;
          case cmd::k3dDxEndQuery:
            if (!q.active && q.type != def::kQuerytypeTimestamp) object_error("DX_END_QUERY: not active");
            q.active = false, q.ended = true;
            return true;
          case cmd::k3dDxReadbackQuery:
            if (q.mob == kInvalid) return object_error("DX_READBACK_QUERY: no MOB"), true;
            write_query_result(q.mob, q.offset, true, q.type, q.ended);
            return true;
          default:
            dx_queries.erase(it);
            c->cotables[def::kCotableDxquery].entries.erase(arg(b));
            return true;
        }
      }
      default: return false;
    }
  }
  void apply_object_locked(const std::vector<uint32_t>& w) {
    const uint32_t id = w[0];
    auto arg = [&](size_t i) -> uint32_t { return i < w.size() ? w[i] : 0; };
    if (id < cmd::k3dFirst && apply_display_locked(w)) return;
    if (id == cmd::kDefineGmr2) {
      const uint32_t gmr = arg(1), pages = arg(2);
      if (gmr >= config_.gmr_max_ids) return object_error("DEFINE_GMR2: id above GMR_MAX_IDS");
      if (pages == 0) {
        if (gmrs.erase(gmr) == 0) object_error("DEFINE_GMR2 0: region not defined");
        return;
      }
      const uint32_t others = gmr_pages_total() - (gmrs.count(gmr) ? static_cast<uint32_t>(gmrs[gmr].size()) : 0);
      if (uint64_t{others} + pages > config_.gmr_max_pages) return object_error("DEFINE_GMR2: above GMRS_MAX_PAGES");
      gmrs[gmr] = std::vector<uint64_t>(pages, 0);
      return;
    }
    if (id == cmd::kRemapGmr2) {
      const uint32_t gmr = arg(1), flags = arg(2), offset = arg(3), count = arg(4);
      auto it = gmrs.find(gmr);
      if (it == gmrs.end()) return object_error("REMAP_GMR2: region not defined");
      if (flags & 1u) return object_error("REMAP_GMR2: VIA_GMR not modelled");
      if (uint64_t{offset} + count > it->second.size()) return object_error("REMAP_GMR2: slots out of range");
      const bool wide = (flags & 2u) != 0;
      std::vector<uint64_t> pages;
      for (uint32_t i = 0; i < count; ++i) {
        const size_t k = (flags & 4u) ? 0 : i;
        pages.push_back(wide ? (uint64_t{arg(5 + 2 * k)} | uint64_t{arg(6 + 2 * k)} << 32) : arg(5 + k));
      }
      if (!pages_live(pages, "REMAP_GMR2")) return;
      for (uint32_t i = 0; i < count; ++i) it->second[offset + i] = pages[i];
      return;
    }
    if (id < cmd::k3dFirst) return;
    const size_t b = 2;   // the body starts after the 3D header
    std::string why;
    switch (id) {
      case cmd::k3dDefineGbMob64: {
        const uint32_t mob = arg(b), format = arg(b + 1), size = arg(b + 4);
        const uint64_t base = uint64_t{arg(b + 2)} | uint64_t{arg(b + 3)} << 32;
        if (!otables[def::kOtableMob].set) return object_error("DEFINE_GB_MOB64 before the MOB table");
        if (mob >= otables[def::kOtableMob].size / 16) return object_error("DEFINE_GB_MOB64: id beyond the MOB table");
        if (mobs.count(mob)) return object_error("DEFINE_GB_MOB64: id already defined");
        if (size == 0 || size % 4096 != 0) return object_error("DEFINE_GB_MOB64: bad size");
        if (config_.mob_max != 0 && size > config_.mob_max) return object_error("DEFINE_GB_MOB64: above MOB_MAX_SIZE");
        Mob m{format, base, size, {}};
        if (!walk_table(format, base, size / 4096, m.pages, why)) return object_error("DEFINE_GB_MOB64: " + why);
        if (!pages_live(m.pages, "DEFINE_GB_MOB64")) return;
        mobs[mob] = m;
        return;
      }
      case cmd::k3dDestroyGbMob: {
        auto it = mobs.find(arg(b));
        if (it == mobs.end()) return object_error("DESTROY_GB_MOB: not defined");
        for (const auto& g : gb_surfaces)
          if (g.second.mob == it->first) object_error("DESTROY_GB_MOB: a surface is still bound to it");
        for (auto* table : {&gb_contexts, &dx_contexts})
          for (const auto& c : *table) {
            if (c.second.mob == it->first) object_error("DESTROY_GB_MOB: a context is still bound to it");
            for (const Cotable& t : c.second.cotables)
              if (t.mob == it->first) object_error("DESTROY_GB_MOB: a COTable is still bound to it");
          }
        for (const auto& sh : gb_shaders)
          if (sh.second.mob == it->first) object_error("DESTROY_GB_MOB: a shader is still bound to it");
        for (const auto& sh : dx_shaders)
          if (sh.second.mob == it->first) object_error("DESTROY_GB_MOB: a DX shader is still bound to it");
        for (const auto& q : dx_queries)
          if (q.second.mob == it->first) object_error("DESTROY_GB_MOB: a DX query is still bound to it");
        std::vector<uint64_t> pages;
        if (!walk_table(it->second.format, it->second.base, it->second.size / 4096, pages, why) || pages != it->second.pages)
          object_error("DESTROY_GB_MOB: page table changed");
        (void)pages_live(pages, "DESTROY_GB_MOB");
        mobs.erase(it);
        return;
      }
      case cmd::k3dSetOtableBase64:
      case cmd::k3dSetOtableBase:
      case cmd::k3dGrowOtable: {
        const bool narrow = id == cmd::k3dSetOtableBase;
        const uint32_t type = arg(b);
        const uint64_t base = narrow ? arg(b + 1) : (uint64_t{arg(b + 1)} | uint64_t{arg(b + 2)} << 32);
        const size_t r = narrow ? b + 2 : b + 3;
        const uint32_t size = arg(r), valid = arg(r + 1), format = arg(r + 2);
        if (type >= def::kOtableMax) return object_error("OTable: bad type");
        OTableState& t = otables[type];
        if (format == def::kMobfmtInvalid) {
          if (type == def::kOtableMob && !mobs.empty()) object_error("MOB table taken down with MOBs defined");
          t = OTableState{};
          return;
        }
        if (size == 0 || size % 4096 != 0) return object_error("OTable: bad size");
        OTableState n{true, format, base, size, {}};
        if (!walk_table(format, base, size / 4096, n.pages, why)) return object_error("OTable: " + why);
        if (!pages_live(n.pages, "OTable")) return;
        if (id == cmd::k3dGrowOtable) {
          if ((regs_[reg::kRegCap2] & reg::kCap2GrowOtable) == 0) return object_error("GROW_OTABLE without the capability");
          if (!t.set || valid > size || valid > t.size) return object_error("GROW_OTABLE: bad sizes");
          for (uint32_t i = 0; i < valid; i += 4) {
            const uint64_t o = t.pages[i / 4096] << 12 | (i % 4096), q = n.pages[i / 4096] << 12 | (i % 4096);
            if (mem32(o) != mem32(q)) return object_error("GROW_OTABLE: the new area does not start with the old contents");
          }
        } else if (valid != 0) {
          object_error("SET_OTABLE_BASE: validSizeInBytes not 0");
        }
        t = n;
        return;
      }
      default:
        if (apply_target_locked(id, w)) return;
        if (apply_render_locked(id, w)) return;
        if (apply_dx_state_locked(id, w)) return;
        if (apply_3d_locked(id, w)) return;
        apply_surface_locked(id, w);
        return;
    }
  }

  void configure_fifo() {
    const uint32_t min = fifo_[reg::kFifoMin], max = fifo_[reg::kFifoMax];
    fifo_ok_ = min < max && max <= length_fifo() && (min & 3) == 0 && (max & 3) == 0 && min >= 16;
    if ((regs_[reg::kRegCapabilities] & reg::kCapExtendedFifo) != 0) {
      if (min > reg::kFifoCapabilities * 4) fifo_[reg::kFifoCapabilities] = config_.fifo_capabilities;
      if (min > reg::kFifoFlags * 4) fifo_[reg::kFifoFlags] = 0;
      if (min > reg::kFifo3dHwversion * 4) fifo_[reg::kFifo3dHwversion] = config_.hardware_version;
      if (min > reg::kFifo3dHwversionRevised * 4) fifo_[reg::kFifo3dHwversionRevised] = config_.hardware_version;
    }
    if (corrupt_readback) fifo_[reg::kFifoMin] = max;
  }

  uint32_t ring_word(uint32_t offset) const { return fifo_.at(offset / 4); }
  uint32_t ring_advance(uint32_t offset, uint32_t bytes, uint32_t min, uint32_t max) const {
    uint64_t n = uint64_t{offset} + bytes;
    while (n >= max) n -= max - min;
    return static_cast<uint32_t>(n);
  }
  // Bytes published and not yet consumed.
  uint32_t available(uint32_t stop, uint32_t next, uint32_t min, uint32_t max) const {
    return next >= stop ? next - stop : (max - stop) + (next - min);
  }

  // The size in bytes of the command at `stop`, or 0 when its size words are not published yet; false on a command the model does not know.
  bool command_bytes(uint32_t stop, uint32_t avail, uint32_t min, uint32_t max, uint32_t* bytes) {
    const uint32_t id = ring_word(stop);
    auto word = [&](uint32_t n) { return ring_word(ring_advance(stop, n * 4, min, max)); };
    if (id >= cmd::k3dFirst) {
      if (avail < 8) { *bytes = 0; return true; }
      *bytes = 8 + word(1);
      return true;
    }
    switch (id) {
      case cmd::kUpdate: *bytes = 20; return true;
      case cmd::kFence: *bytes = 8; return true;
      case cmd::kEscape:
        if (avail < 12) { *bytes = 0; return true; }
        *bytes = 12 + word(2);
        return true;
      case cmd::kNop: *bytes = 4; return true;
      case cmd::kDefineGmr2: *bytes = 12; return true;
      case cmd::kRemapGmr2: {
        if (avail < 20) { *bytes = 0; return true; }
        const uint32_t flags = word(2), pages = word(4);
        *bytes = (flags & 1u) ? 28 : 20 + ((flags & 4u) ? 1 : pages) * ((flags & 2u) ? 8 : 4);
        return true;
      }
      case cmd::kDefineScreen: case cmd::kDestroyScreen: case cmd::kDefineGmrfb: case cmd::kBlitGmrfbToScreen: case cmd::kBlitScreenToGmrfb:
      case cmd::kDefineAlphaCursor: case cmd::kDefineCursor:
        *bytes = display_command_bytes(word, avail);
        return true;
      default: return false;
    }
  }

  void run_fifo() {
    if (config_.personality != Personality::Svga2 || regs_[reg::kRegConfigDone] != 1 || !fifo_ok_ || stalled) return;
    if (fifo_[reg::kFifoReserved] != 0) return;   // the guest is writing a reserved command
    if (process_one_in > 1 && (++occasions_ % process_one_in) != 0) {
      if (fifo_.size() > reg::kFifoBusy) fifo_[reg::kFifoBusy] = 0;   // woke, did nothing, back to sleep
      return;
    }
    const uint32_t min = fifo_[reg::kFifoMin], max = fifo_[reg::kFifoMax];
    uint32_t consumed = 0;
    for (;;) {
      const uint32_t stop = fifo_[reg::kFifoStop], next = fifo_[reg::kFifoNextCmd];
      if (next < min || next >= max || stop < min || stop >= max) fail("FIFO pointers outside the ring");
      if (stop == next) break;
      const uint32_t avail = available(stop, next, min, max);
      uint32_t bytes = 0;
      if (!command_bytes(stop, avail, min, max, &bytes)) {
        command_error = true;
        return;
      }
      if (bytes == 0 || bytes > avail) {
        ++partial_waits;
        break;
      }
      if (consume_limit != 0 && consumed + bytes > consume_limit) break;
      Executed e;
      e.id = ring_word(stop);
      for (uint32_t i = 0; i < bytes / 4; ++i) e.words.push_back(ring_word(ring_advance(stop, i * 4, min, max)));
      if (e.id == cmd::kFence) fence_passed_locked(e.words[1]);
      apply_object_locked(e.words);
      executed.push_back(std::move(e));
      fifo_[reg::kFifoStop] = ring_advance(stop, bytes, min, max);
      consumed += bytes;
      raise_locked(reg::kIrqflagFifoProgress);
    }
    if (fifo_.size() > reg::kFifoBusy) fifo_[reg::kFifoBusy] = 0;   // back to sleep: the next ping writes SYNC
  }

  class FifoPort final : public hardware::vmw_svga::IVmwSvgaFifoMemory {
   public:
    explicit FifoPort(FakeVmwSvgaDevice& device) : device_(device) {}
    uint32_t load(uint32_t offset) override {
      std::lock_guard<std::recursive_mutex> guard(device_.mutex_);
      return device_.fifo_.at(device_.word_index(offset));
    }
    void store(uint32_t offset, uint32_t value) override {
      std::lock_guard<std::recursive_mutex> guard(device_.mutex_);
      device_.fifo_.at(device_.word_index(offset)) = value;
    }
    uint32_t compare_exchange(uint32_t offset, uint32_t expected, uint32_t desired) override {
      std::lock_guard<std::recursive_mutex> guard(device_.mutex_);
      ++device_.cas_calls;
      uint32_t& word = device_.fifo_.at(device_.word_index(offset));
      const uint32_t old = word;
      if (old == expected) word = desired;
      return old;
    }
    void barrier() override { ++device_.barriers; }
    uint32_t length() const override { return device_.length_fifo(); }

   private:
    FakeVmwSvgaDevice& device_;
  };

  DeviceConfig config_;
  std::vector<uint32_t> regs_;
  std::vector<uint32_t> fifo_;
  uint32_t index_ = 0;
  uint32_t dev_cap_select_ = 0;
  uint32_t occasions_ = 0;
  bool fifo_ok_ = false;
  bool line_due_ = false;
  bool cb_running_[2] = {false, false};
  bool queue_enabled_[2] = {true, true};
  std::deque<uint64_t> cb_queue_[2];
  FifoPort fifo_port_;
  mutable std::recursive_mutex mutex_;
};

}  // namespace vmwsvgatest
