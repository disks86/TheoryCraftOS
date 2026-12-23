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

// Render-engine state that every context and batch sets up (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11): PIPELINE_SELECT
// with its flushes and the Ivy Bridge / Bay Trail dummy primitive, STATE_BASE_ADDRESS with its end-of-pipe syncs and the pointer
// re-emission it causes, and the context start-up state (PIPELINE_SELECT, STATE_SIP, the L3 configuration, the Gen7.0 INSTPM constant
// addressing bit, the AA-line and stipple-offset defaults, the push-constant allocation, the optional drawing rectangle).
//
// IntelGen7StateEmitter keeps what it knows of one command stream (the selected pipeline, the PIPE_CONTROL count of the rule function)
// and the "must re-emit" flags the document's rules raise; the state encoders (G12) clear them as they re-emit. Every method writes
// all of its commands or none (NoSpace), and leaves the emitter unchanged when it fails.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7L3.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Urb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen7 {

enum class Pipeline : uint8_t { ThreeD = 0, Media = 1, Gpgpu = 2, Unknown = 3 };

// One base of STATE_BASE_ADDRESS: a 4 KiB aligned graphics address, its MOCS, and whether this command changes it.
struct StateBase {
  uint32_t address = 0;
  uint8_t mocs = 0;
  bool modify = false;
};
struct StateBound {
  uint32_t bound = 0;     // 4 KiB aligned
  bool modify = false;
};
struct BaseAddresses {
  StateBase general, surface, dynamic, indirect, instruction;
  StateBound general_bound, dynamic_bound, indirect_bound, instruction_bound;
  uint8_t stateless_mocs = 0;   // DW1 bits 7:4, for the stateless data-port accesses
};

// What must be emitted again after a state change (section 11).
namespace dirty {
inline constexpr uint32_t kBindingTables = 1u << 0;    // every 3DSTATE_BINDING_TABLE_POINTERS_xS (surface state base changed)
inline constexpr uint32_t kDynamicPointers = 1u << 1;  // sampler, viewport, blend and colour-calc pointers (dynamic base changed)
inline constexpr uint32_t kConstants = 1u << 2;        // every 3DSTATE_CONSTANT_xS (push-constant allocation changed)
}  // namespace dirty

struct StartupOptions {
  bool compute_only = false;        // PIPELINE_SELECT GPGPU and the L3 configuration only
  uint32_t l3_config = 0;           // index into l3_configs(variant)
  PushConstantAllocation push;      // 3D only
  bool drawing_rectangle = false;   // (0, 0)-(65535, 65535), origin 0 (what Vulkan-style drivers add)
};

// The most a start-up sequence takes.
inline constexpr uint32_t kStartupMaxDwords = 256;

class IntelGen7StateEmitter {
 public:
  IntelGen7StateEmitter(const Gen7Variant& variant, uint32_t tlb_scratch_ggtt, const ScratchTarget& scratch)
      : variant_(variant), pipe_control_(variant, tlb_scratch_ggtt), scratch_(scratch) {}

  // PIPELINE_SELECT with the flush and invalidate before it; on Ivy Bridge and Bay Trail selecting 3D is followed by a CS-stall
  // write-immediate PIPE_CONTROL and a 3DPRIMITIVE (point list, no vertices). Nothing is written when `pipeline` is already the known
  // selection. BadArgument for Pipeline::Unknown.
  [[nodiscard]] intel_mem::MemStatus pipeline_select(intel_mem::IntelMemCommandWriter& writer, Pipeline pipeline);

  // STATE_BASE_ADDRESS between its two end-of-pipe syncs; raises kBindingTables when the surface base is modified and
  // kDynamicPointers when the dynamic base is. BadArgument for a misaligned base or bound, or a MOCS that does not fit.
  [[nodiscard]] intel_mem::MemStatus state_base_address(intel_mem::IntelMemCommandWriter& writer, const BaseAddresses& bases);

  // The L3 programming sequence (IntelGen7L3) through this stream's PIPE_CONTROL count. BadArgument for an index out of the table.
  [[nodiscard]] intel_mem::MemStatus l3_config(intel_mem::IntelMemCommandWriter& writer, uint32_t index);

  // The push-constant allocation (IntelGen7Urb); raises kConstants.
  [[nodiscard]] intel_mem::MemStatus push_constants(intel_mem::IntelMemCommandWriter& writer, const PushConstantAllocation& allocation);

  // The start-up state of a new context (section 11, "Context start-up state"), in the document's order.
  [[nodiscard]] intel_mem::MemStatus context_startup(intel_mem::IntelMemCommandWriter& writer, const StartupOptions& options);

  // A new command stream: the selection is unknown again and the PIPE_CONTROL count restarts.
  void restart() {
    pipeline_ = Pipeline::Unknown;
    pipe_control_.restart();
  }

  Pipeline pipeline() const { return pipeline_; }
  uint32_t dirty() const { return dirty_; }
  void clean(uint32_t bits) { dirty_ &= ~bits; }
  IntelGen7PipeControl& pipe_control() { return pipe_control_; }
  const Gen7Variant& variant() const { return variant_; }

 private:
  [[nodiscard]] intel_mem::MemStatus select_into(intel_mem::IntelMemCommandWriter& w, IntelGen7PipeControl& counter, Pipeline pipeline) const;
  [[nodiscard]] intel_mem::MemStatus base_address_into(intel_mem::IntelMemCommandWriter& w, IntelGen7PipeControl& counter,
                                                       const BaseAddresses& bases) const;

  Gen7Variant variant_;
  IntelGen7PipeControl pipe_control_;
  ScratchTarget scratch_;
  Pipeline pipeline_ = Pipeline::Unknown;
  uint32_t dirty_ = 0;
};

}  // namespace hardware::intel_gen7
