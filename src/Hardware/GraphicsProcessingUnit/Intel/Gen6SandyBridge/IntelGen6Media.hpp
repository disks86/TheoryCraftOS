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

// The media pipeline of the Sandy Bridge render engine (docs/Hardware/Intel/Gen6SandyBridge.Video.md section 4, main document 13.2):
//
//  - the state commands of 4.2: MEDIA_VFE_STATE (scratch, stack, threads, URB entries, CURBE allocation, the scoreboard and its eight
//    dependency deltas), MEDIA_CURBE_LOAD, MEDIA_INTERFACE_DESCRIPTOR_LOAD and the 32-byte INTERFACE_DESCRIPTOR_DATA;
//  - MEDIA_OBJECT with inline and indirect data and the scoreboard position, and MEDIA_STATE_FLUSH;
//  - `MediaPipeline`, the command sequence of 4.1 with its rules: a flush first, PIPELINE_SELECT media (left out when the context
//    already selected it), STATE_BASE_ADDRESS before any other state, at least one MEDIA_VFE_STATE and one interface descriptor load
//    before the first MEDIA_OBJECT, and after a MEDIA_OBJECT no state change until a flush (MI_FLUSH) or MEDIA_STATE_FLUSH; a
//    MEDIA_VFE_STATE change after MEDIA_STATE_FLUSH only when it changes the scoreboard fields alone.
//
// The kernels the descriptors point at come from the ExecutionUnitIsa unit (or pre-assembled binaries); this file only places them.
// Every emitter checks its arguments and the writer's room first: on failure nothing is written (NoSpace for a short writer,
// BadArgument for an argument against the document, NotReady for a command out of the 4.1 order).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Render.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_gen6 {

// ---------------------------------------------------------------- MEDIA_VFE_STATE (4.2)

inline constexpr uint32_t kMediaVfeDwords = 8;
inline constexpr uint32_t kMediaMaxStackSize = 11;            // 1 KiB to 2 MiB
inline constexpr uint32_t kMediaMaxScratchKib = 12;           // per thread, linear in 1 KiB steps on this generation
inline constexpr uint32_t kMediaMaxUrbEntries = 64;
inline constexpr uint32_t kMediaUrbRegisterBytes = 32;        // a 256-bit register
inline constexpr uint32_t kMediaUrbReservedRegisters = 32;    // the "+ 32" of the URB budget
inline constexpr uint32_t kMediaScoreboardDependencies = 8;

struct MediaScoreboard {
  bool enable = false;
  bool non_stalling = false;     // scoreboard type 1
  uint8_t mask = 0;              // one bit per dependency
  int8_t delta_x[kMediaScoreboardDependencies] = {};   // -8 to 7
  int8_t delta_y[kMediaScoreboardDependencies] = {};
  bool operator==(const MediaScoreboard& o) const;
};

struct MediaVfe {
  uint32_t scratch_base = 0;         // offset from the general state base, 1 KiB aligned (0 without scratch)
  uint32_t scratch_kib = 0;          // per-thread scratch space, 0 (none) or 1 to 12 KiB
  uint32_t stack_size = 0;           // field value 0 to 11
  uint32_t max_threads = 1;          // 1 to EUs * threads per EU
  uint32_t urb_entries = 0;          // 0 to 64
  uint32_t urb_entry_size = 0;       // 256-bit registers per entry
  uint32_t curbe_size = 0;           // CURBE allocation in 256-bit registers
  bool reset_gateway_timer = false;
  bool bypass_gateway = false;
  bool fast_preempt = false;
  MediaScoreboard scoreboard;

  // Whether `o` differs from this state in its scoreboard fields only (or not at all).
  bool same_except_scoreboard(const MediaVfe& o) const;
};

// Registers of the unified return buffer on this tier (32 KiB GT1: 1024, 64 KiB GT2: 2048).
constexpr uint32_t media_urb_registers(const TierLimits& limits) { return limits.urb_bytes / kMediaUrbRegisterBytes; }
// The rules of 4.2: alignment, ranges, the thread count against the tier, and the budget entry size * entries + CURBE + 32 within the
// URB (checked without overflow).
[[nodiscard]] bool media_vfe_valid(const TierLimits& limits, const MediaVfe& vfe);
[[nodiscard]] intel_mem::MemStatus emit_media_vfe_state(intel_mem::IntelMemCommandWriter& w, const TierLimits& limits, const MediaVfe& vfe);

// ---------------------------------------------------------------- CURBE and interface descriptors (4.2)

inline constexpr uint32_t kMediaCurbeLoadDwords = 4;
inline constexpr uint32_t kMediaDescriptorLoadDwords = 4;
inline constexpr uint32_t kMediaDescriptorBytes = 32;
inline constexpr uint32_t kMediaMaxDescriptors = 31;          // 32 to 992 bytes
inline constexpr uint32_t kMediaMaxSamplers = 16;
inline constexpr uint32_t kMediaMaxBindingEntries = 31;       // the 5-bit prefetch count
inline constexpr uint32_t kMediaMaxBarriers = 16;

// MEDIA_CURBE_LOAD: `bytes` of constants (a multiple of 32, 1 to `curbe_registers` * 32) at `offset` from the dynamic state base
// (32-byte aligned).
[[nodiscard]] intel_mem::MemStatus emit_media_curbe_load(intel_mem::IntelMemCommandWriter& w, uint32_t bytes, uint32_t offset,
                                                         uint32_t curbe_registers);
// MEDIA_INTERFACE_DESCRIPTOR_LOAD: `count` descriptors (1 to 31) at `offset` from the dynamic state base (32-byte aligned).
[[nodiscard]] intel_mem::MemStatus emit_media_descriptor_load(intel_mem::IntelMemCommandWriter& w, uint32_t count, uint32_t offset);

struct MediaInterfaceDescriptor {
  uint32_t kernel_offset = 0;          // from the instruction base, 64-byte aligned
  bool software_exception = false;
  bool mask_stack_exception = false;
  bool illegal_opcode_exception = false;
  bool alternate_float = false;        // floating-point mode 1
  bool high_priority = false;
  bool single_program_flow = false;
  uint32_t sampler_offset = 0;         // from the dynamic state base, 32-byte aligned
  uint32_t sampler_count = 0;          // 0 to 16 (written in groups of four, for the prefetch)
  uint32_t binding_table_offset = 0;   // from the surface state base, 32-byte aligned
  uint32_t binding_table_entries = 0;  // 0 to 31 (prefetch)
  uint32_t curbe_read_length = 0;      // registers
  uint32_t curbe_read_offset = 0;
  uint32_t barrier_id = 0;             // 0 to 15
};
// The 8 dwords of INTERFACE_DESCRIPTOR_DATA (dwords 6 and 7 zero). A refused field spoils the packet.
Packet media_interface_descriptor(const MediaInterfaceDescriptor& d);
// The descriptors one after another in `state` (32-byte aligned), all or nothing. The offset of the first; empty when the list is
// empty or longer than 31, a descriptor is refused, or the buffer is full (the buffer is then as before).
[[nodiscard]] Optional<uint32_t> write_media_descriptors(StateBuffer& state, ArrayView<const MediaInterfaceDescriptor> descriptors);

// ---------------------------------------------------------------- MEDIA_OBJECT and MEDIA_STATE_FLUSH (4.1, 4.2)

inline constexpr uint32_t kMediaObjectFixedDwords = 6;
inline constexpr uint32_t kMediaObjectMaxInline = Packet::kMaxDwords - kMediaObjectFixedDwords;
inline constexpr uint32_t kMediaStateFlushDwords = 2;

struct MediaObject {
  uint32_t descriptor = 0;             // interface descriptor index
  uint32_t indirect_length = 0;        // bytes of indirect data (0: all data inline)
  uint32_t indirect_offset = 0;        // from the indirect object base
  bool use_scoreboard = false;
  uint32_t scoreboard_x = 0, scoreboard_y = 0;   // 9 bits each
  uint8_t scoreboard_mask = 0;
  ArrayView<const uint32_t> inline_data;
};
// One MEDIA_OBJECT (one root thread). The descriptor index is checked against the 5-bit field only; MediaPipeline checks it against
// the descriptors loaded.
[[nodiscard]] intel_mem::MemStatus emit_media_object(intel_mem::IntelMemCommandWriter& w, const MediaObject& object);
// MEDIA_STATE_FLUSH: fences state changes without waiting for running threads. `barrier_mask`: the gateway barriers to wait for.
[[nodiscard]] intel_mem::MemStatus emit_media_state_flush(intel_mem::IntelMemCommandWriter& w, uint16_t barrier_mask = 0,
                                                          uint8_t thread_count_watermark = 0);

// ---------------------------------------------------------------- the 4.1 sequence

// One context's media pipeline on the render ring, built by one thread (no sharing). `begin()` starts a group of state; the state
// loads follow; then MEDIA_OBJECTs. After the first object, `flush()` (MI_FLUSH) or `state_flush()` (MEDIA_STATE_FLUSH) must come
// before any state is changed again.
class MediaPipeline {
 public:
  static constexpr uint32_t kFlushDwords = 1;                  // MI_FLUSH
  static constexpr uint32_t kSelectDwords = 1;                 // PIPELINE_SELECT
  static constexpr uint32_t kSipDwords = 2;

  explicit MediaPipeline(const TierLimits& limits) : limits_(limits) {}

  // Steps 1 to 3: MI_FLUSH, PIPELINE_SELECT media (unless this context already selected it), STATE_BASE_ADDRESS.
  uint32_t begin_dwords() const { return kFlushDwords + (selected_ ? 0u : kSelectDwords) + kStateBaseAddressDwords; }
  [[nodiscard]] intel_mem::MemStatus begin(intel_mem::IntelMemCommandWriter& w, const BaseAddresses& bases);
  // Step 4: STATE_SIP with the system routine's offset from the instruction base (16-byte aligned).
  [[nodiscard]] intel_mem::MemStatus set_sip(intel_mem::IntelMemCommandWriter& w, uint32_t sip_offset);
  // Step 5. Loading it discards the URB handles, so the CURBE must be loaded again afterwards.
  [[nodiscard]] intel_mem::MemStatus load_vfe(intel_mem::IntelMemCommandWriter& w, const MediaVfe& vfe);
  // Step 6 (after step 5: the size is checked against the VFE's CURBE allocation).
  [[nodiscard]] intel_mem::MemStatus load_curbe(intel_mem::IntelMemCommandWriter& w, uint32_t bytes, uint32_t offset);
  // Step 7.
  [[nodiscard]] intel_mem::MemStatus load_descriptors(intel_mem::IntelMemCommandWriter& w, uint32_t count, uint32_t offset);
  // Step 8: needs steps 3, 5 and 7 and a descriptor index below the count loaded.
  [[nodiscard]] intel_mem::MemStatus object(intel_mem::IntelMemCommandWriter& w, const MediaObject& object);
  // The two fences after objects: MI_FLUSH allows every state change; MEDIA_STATE_FLUSH every change except a MEDIA_VFE_STATE that
  // changes more than the scoreboard.
  [[nodiscard]] intel_mem::MemStatus flush(intel_mem::IntelMemCommandWriter& w);
  [[nodiscard]] intel_mem::MemStatus state_flush(intel_mem::IntelMemCommandWriter& w, uint16_t barrier_mask = 0);

  // The context's pipeline selection is unknown (a new context, a reset, or a 3D batch selected 3D in it): begin() selects again.
  void context_changed();
  // A new batch in the same context: base addresses and loads must be programmed again (the pipeline selection stays).
  void new_batch();

  bool selected() const { return selected_; }
  bool objects_pending() const { return objects_since_fence_; }
  uint32_t descriptors() const { return descriptors_; }
  bool curbe_loaded() const { return curbe_loaded_; }

 private:
  enum class Fence : uint8_t { Full, State };   // what fenced the last objects
  bool state_allowed() const { return based_ && !objects_since_fence_; }

  const TierLimits& limits_;
  MediaVfe vfe_;
  uint32_t descriptors_ = 0;
  Fence fence_ = Fence::Full;
  bool selected_ = false;
  bool based_ = false;
  bool vfe_loaded_ = false;
  bool curbe_loaded_ = false;
  bool objects_since_fence_ = false;
};

}  // namespace hardware::intel_gen6
