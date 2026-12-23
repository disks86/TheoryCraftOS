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

// The kernel ring and the WAIT/LINK protocol of GCSeries.md section 10, and the PPU flop reset of section 7.
//
// The FE runs forever in a 4 KiB ring: an idle loop WAIT + LINK back to the WAIT. Work is spliced in by writing a block after the last
// idle loop and then turning that loop's WAIT into a LINK to the block (address word first, a barrier, the header, a barrier): the FE
// spinning on the WAIT takes the jump on its next pass. Every block ends in a new idle loop, which becomes "the last WAIT".
//
//   setup()        offset 0: [PPU flop reset], WAIT, LINK. start() points the FE at it with PREFETCH = bytes written / 8.
//   submit()       [prologue: MMU flush, pipe switch, LINK to the buffer]; the buffer's last 8 bytes become LINK(return block); the
//                  return block flushes the pipe's caches, SEM + STALL, raises the job's event and ends in a new idle loop.
//   sync_point()   GL_EVENT, END, WAIT, LINK: the FE stops at the END and the event arrives; after the CPU work,
//                  restart_after_sync_point() starts it at FE_DMA_ADDRESS + 2 (Linux's value; section 19 lists the hardware test).
//   stop()         the last WAIT becomes a LINK to a final flush block ending in END (or END itself when no pipe was ever selected); then
//                  the core is waited idle for 100 ms.
//
// Options from galcore (section 10 and 16, off by default): the 64K_L2_CACHE idle loop (WAIT, GL_FLUSH_CACHE SHADER_L2, LINK), five dummy
// state writes after each pixel-engine event ("extra event states"), events raised from the BLT engine, SNAP_PAGES after the pipe flush.
//
// Memory: the ring's CPU view and its GPU address are given by the owner (a block of the command area). Every block is written back with
// dma_clean before the FE can reach it. Not synchronized: the owner (the core) serializes all calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIdentify.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::viv_gc {

// GL_PIPE_SELECT values, and "nothing selected yet" (after every reset). Vg is the exec state of a GC355 VG core's jobs (ETNA_PIPE_VG, section
// 13): they run on FE20, never on this ring, which refuses them.
enum class Pipe : uint8_t { ThreeD = 0, TwoD = 1, Vg = 2, None = 0xFF };

inline constexpr uint32_t kEventCount = 30;   // event ids 0..29 (bits 30 and 31 of the interrupt word are the MMU and AXI errors)

// The PPU flop reset of GC8000 r6205 (section 7): an input image, an output image and a 16-word shader in memory the GPU reads, and the
// OpenCL-style stream that runs it, emitted at the head of the ring before the first WAIT.
class VivGcFlopReset {
 public:
  static constexpr uint32_t kImageBytes = 64 * 6;       // 64 x 6 bytes, stride 64
  static constexpr uint32_t kInputOffset = 0;
  static constexpr uint32_t kOutputOffset = 384;
  static constexpr uint32_t kShaderOffset = 768;
  static constexpr uint32_t kShaderWords = 16;
  static constexpr uint32_t kBytes = kShaderOffset + kShaderWords * 4;   // 832: the buffers need one command-area granule
  static constexpr uint32_t kImageFormat = 0x444051F0;
  static constexpr uint32_t kKickerValue = 0xBADABEEB;

  // Fills the buffers in `memory` (at least kBytes, 64-byte aligned), which the GPU reaches at `gpu_address`, and writes them back.
  [[nodiscard]] bool prepare(ByteView memory, uint32_t gpu_address);
  bool prepared() const { return prepared_; }
  uint32_t gpu_address() const { return gpu_address_; }
  // The stream of section 7 steps 1-7.
  void emit(VivGcCommandWriter& writer) const;

 private:
  uint32_t gpu_address_ = 0;
  bool prepared_ = false;
};

struct VivGcRingOptions {
  bool idle_l2_flush = false;        // 64K_L2_CACHE: GL_FLUSH_CACHE SHADER_L2 between the idle WAIT and LINK
  bool extra_event_states = false;   // five dummy writes to state 0x0400 after each pixel-engine event
  bool blt_events = false;           // BLT cores: events raised from the BLT engine (BLT_ENABLE bracket, FROM_BLT)
  uint32_t blt_cluster_mask = 0;     // MULTI_CLUSTER cores with blt_events: state 0x14338 = live clusters (bits 7:0); 0 = not written
  bool snap_pages = false;           // SNAPPAGE_CMD and SH_SNAP2PAGE_FIX: SNAP_PAGES 0x1F after the pipe flush
  // FENCE_64BIT cores (section 10 "Fence out"): galcore's commit stamp. Every return block writes the submission's 64-bit stamp (1, 2, ...)
  // to the 8-byte fence at this GPU address once the pipe finished (after SEM + STALL FE->PE, before the event), with the GL fence-out
  // states, or with the BLT fence-out states when events come from the BLT engine. 0 = off. setup() refuses it without FENCE_64BIT.
  uint32_t commit_stamp_address = 0;
};

// Section 10 WAIT_FENCE: before the buffer runs, the FE waits until the 64-bit fence at `address` holds a value >= `value` (written by
// another front end's fence out, galcore's async BLT FE). address 0 = no wait.
struct VivGcFenceWait {
  uint32_t address = 0;
  uint64_t value = 0;
};

// What a submission must do to the MMU before the buffer runs (section 9 "TLB flush and context switch").
struct VivGcMmuFlush {
  enum class Kind : uint8_t { None, V1, V2 };
  Kind kind = Kind::None;
  bool switch_context = false;   // MMUv2 kernel-secure: also load MMUv2_PTA_CONFIG
  uint32_t pta_index = 0;
  uint64_t mtlb = 0;             // MMUv2 non-secure: the MTLB to load
};

struct VivGcSubmission {
  // The copied user stream B: ALIGN(stream, 8) + 8 bytes; its last two words are overwritten with the LINK back to the ring.
  ArrayView<uint32_t> buffer;
  uint32_t buffer_gpu = 0;     // 8-byte aligned
  Pipe pipe = Pipe::ThreeD;
  uint32_t event = 0;          // 0..29
  VivGcMmuFlush flush;
  VivGcFenceWait fence_wait;   // FENCE_64BIT cores only; puts the wait into the prologue
};

class VivGcRing {
 public:
  static constexpr uint32_t kBytes = 4096;
  static constexpr uint32_t kWords = kBytes / 4;
  static constexpr uint64_t kStopTimeoutUs = 100'000;   // the idle wait after stopping
  static constexpr uint64_t kStopPollUs = 5;
  // Block sizes in 64-bit units as section 10 gives them (reserved before writing; the extras of the galcore options come on top).
  static constexpr uint32_t kReturnUnits = 7, kReturnUnitsBlt = 14, kStopUnits = 7, kStopUnitsBlt = 18, kSyncPointUnits = 4;
  static constexpr uint32_t kPipeSwitchUnits = 4;

  // `memory` is the CPU view of the 4 KiB ring (kWords words), `gpu_address` where the FE fetches it.
  VivGcRing(ArrayView<uint32_t> memory, uint32_t gpu_address, const VivGcIdentity& identity, VivGcRingOptions options = {})
      : memory_(memory), gpu_address_(gpu_address), identity_(identity), options_(options) {}

  // F1: writes the ring from offset 0 and forgets the pipe (a reset lost it). False: the view is not 4 KiB, the address is misaligned,
  // the flop reset does not fit, or the commit stamp is asked for on a core without FENCE_64BIT (or at a misaligned address). The commit
  // stamp keeps counting across setups: a stamp is never reused.
  [[nodiscard]] bool setup(uint32_t wait_cycles, const VivGcFlopReset* flop_reset = nullptr);
  // The PREFETCH to start the FE with: bytes written by setup() / 8.
  uint32_t start_prefetch() const { return setup_bytes_ / 8; }
  // Starts the FE at the ring (FE_COMMAND_ADDRESS, FE_COMMAND_CONTROL, and the secure command control in kernel-secure mode).
  [[nodiscard]] bool start(VivGcHardware& hardware);

  // F3: splices the buffer in. False (nothing patched, the FE keeps idling) for a bad buffer, event or pipe, a block that cannot fit, or a
  // fence wait on a core without FENCE_64BIT or at a misaligned address.
  [[nodiscard]] bool submit(const VivGcSubmission& submission);
  // F4: a sync point raising `event`. False for a bad event.
  [[nodiscard]] bool sync_point(uint32_t event);
  // The address restart_after_sync_point() starts the FE at for a given FE_DMA_ADDRESS: Linux's FE_DMA_ADDRESS + 2.
  static uint32_t sync_point_restart_address(uint32_t fe_dma_address) { return fe_dma_address + 2; }
  // After the CPU work of a sync point: reads FE_DMA_ADDRESS (twice, section 6) and restarts the FE there + 2 with the idle loop's prefetch.
  [[nodiscard]] bool restart_after_sync_point(VivGcHardware& hardware);
  // F5: the final block (or END), then the idle wait (100 ms, polling every 5 us). False: the core did not go idle.
  [[nodiscard]] bool stop(VivGcHardware& hardware);

  // H2: the WAIT length of every idle loop written from now on (section 15: scaled with the clock). The loop the FE spins on now keeps its
  // length until the next block replaces it.
  void set_wait_cycles(uint32_t wait_cycles) { wait_cycles_ = wait_cycles; }
  uint32_t wait_cycles() const { return wait_cycles_; }
  bool ready() const { return ready_; }
  Pipe pipe() const { return pipe_; }
  void forget_pipe() { pipe_ = Pipe::None; }
  uint32_t used() const { return used_; }
  uint32_t gpu_address() const { return gpu_address_; }
  // The ring offset and GPU address of the WAIT the FE idles on now.
  uint32_t last_wait_offset() const { return last_wait_; }
  uint32_t last_wait_address() const { return gpu_address_ + last_wait_; }
  // Units of the idle loop (2, or 3 with the L2 flush): the prefetch of a LINK to it.
  uint32_t idle_loop_units() const { return options_.idle_l2_flush ? 3u : 2u; }
  const VivGcRingOptions& options() const { return options_; }
  // The commit stamp the last submission's return block writes (0: none yet, or the option is off).
  uint64_t last_commit_stamp() const { return commit_stamp_; }

 private:
  // A writer at a place in the ring for a block of at most `units` (wrapping to offset 0 when it does not fit before the end).
  VivGcCommandWriter reserve(uint32_t units, uint32_t* offset);
  // Finishes a block written at `offset`: written back, the ring's use moved to its end.
  void commit(const VivGcCommandWriter& writer, uint32_t offset);
  // WAIT(wait_cycles) [GL_FLUSH_CACHE SHADER_L2] LINK(back to the WAIT); remembers the WAIT as the next one to patch.
  void emit_idle_loop(VivGcCommandWriter& writer, uint32_t block_offset);
  void emit_event(VivGcCommandWriter& writer, uint32_t event) const;
  void emit_blt_bracket(VivGcCommandWriter& writer) const;
  void emit_blt_resolve(VivGcCommandWriter& writer) const;   // BLT_ENABLE = 1, BLT_SET_COMMAND = 1, BLT_ENABLE = 0
  // Turns the last WAIT into LINK(prefetch, target) with the documented order of writes and barriers.
  void patch_wait_to_link(uint32_t prefetch_units, uint32_t target);
  void patch_wait_to_end();

  ArrayView<uint32_t> memory_;
  uint32_t gpu_address_;
  const VivGcIdentity& identity_;
  VivGcRingOptions options_;
  uint32_t wait_cycles_ = 200;
  uint32_t used_ = 0;          // bytes
  uint32_t setup_bytes_ = 0;
  uint32_t last_wait_ = 0;     // byte offset of the WAIT the FE spins on
  uint32_t pending_wait_ = 0;  // the idle loop of the block being written
  uint64_t commit_stamp_ = 0;
  Pipe pipe_ = Pipe::None;
  bool ready_ = false;
};

}  // namespace hardware::viv_gc
