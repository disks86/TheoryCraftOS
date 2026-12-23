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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6I915.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"

namespace hardware::intel_gen6 {

using intel_mem::I915EngineClass;
using intel_mem::MemStatus;

namespace {
constexpr uint32_t kFences = 16;   // 9.5
}  // namespace

MemStatus i915_facts(const Identity& identity, const I915Inputs& in, intel_mem::I915DeviceFacts* out) {
  if (in.fences_pinned > kFences || (in.engine_mask & ~uint8_t{(1u << kEngineCount) - 1u}) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (in.system_memory_free > in.system_memory_bytes) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::I915DeviceFacts f = intel_mem::make_i915_facts(identity.device(), identity.device_id);
  f.pci_device_id = identity.device_id;
  f.pci_revision = identity.revision;
  f.fence_count = kFences - in.fences_pinned;
  f.has_llc = true;
  f.has_overlay = false;            // the legacy overlay ends with gen 4
  f.has_gpu_reset = true;           // 15.5: full reset
  f.has_engine_reset = false;
  f.hangcheck = true;               // 15.6
  f.scheduler_caps = 0;             // ring buffers, software ordering: HAS_SEMAPHORES 0
  f.cmd_parser_version = 0;
  f.cs_timestamp_hz = static_cast<uint32_t>(kTimestampHz);
  f.oa_timestamp_hz = intel_mem::oa_timestamp_frequency(f.device, f.cs_timestamp_hz, 0);
  // The engines in bring-up order (render, video, blitter): one instance per class.
  const bool render = (in.engine_mask & (1u << static_cast<uint32_t>(Engine::Render))) != 0;
  const bool video = (in.engine_mask & (1u << static_cast<uint32_t>(Engine::Video))) != 0;
  const bool blitter = (in.engine_mask & (1u << static_cast<uint32_t>(Engine::Blitter))) != 0;
  if (render && !f.add_engine(I915EngineClass::Render, 0, in.default_context, 0)) [[unlikely]] return MemStatus::NoSpace;
  if (video && !f.add_engine(I915EngineClass::Video, 0, false, 0)) [[unlikely]] return MemStatus::NoSpace;
  if (blitter && !f.add_engine(I915EngineClass::Copy, 0, false, 0)) [[unlikely]] return MemStatus::NoSpace;
  if (in.system_memory_bytes != 0) {
    intel_mem::I915RegionFacts system;
    system.memory_class = 0;
    system.probed_size = in.system_memory_bytes;
    system.probed_cpu_visible_size = in.system_memory_bytes;
    system.unallocated_size = in.system_memory_free;
    system.unallocated_cpu_visible_size = in.system_memory_free;
    if (!f.add_region(system)) [[unlikely]] return MemStatus::NoSpace;
  }
  if (in.stolen_bytes != 0) {
    intel_mem::I915RegionFacts stolen;
    stolen.memory_class = 0;
    stolen.memory_instance = 1;
    stolen.probed_size = in.stolen_bytes;
    stolen.probed_cpu_visible_size = in.stolen_bytes;
    stolen.kernel_private = true;
    if (!f.add_region(stolen)) [[unlikely]] return MemStatus::NoSpace;
  }
  *out = f;
  return MemStatus::Ok;
}

int32_t i915_getparam_value(const intel_mem::I915DeviceFacts& facts, bool aliasing_ppgtt, const intel_mem::IntelMemCaller& caller, int32_t param,
                            int32_t* value) {
  if (param == static_cast<int32_t>(intel_mem::uapi_i915::kI915ParamHasAliasingPpgtt)) {
    *value = aliasing_ppgtt ? 1 : 0;
    return 0;
  }
  return intel_mem::i915_getparam_value(facts, caller, param, value);
}

}  // namespace hardware::intel_gen6
