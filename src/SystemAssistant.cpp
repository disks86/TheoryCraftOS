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

#include "SystemAssistant.hpp"
#include "FileSystem/FileSystemTypes.hpp"
#include "Kernel/Thread.hpp"

namespace {

constexpr uint64_t kGiB = uint64_t{1} << 30;

// Turns the wide (AVX) registers on for kernel threads made from now on, which keeps them across switches (see kernel::enable_extended_state()). It has to
// be done on each core by itself, and a thread may run on any: false if one of them could not.
bool enable_wide_registers() {
#if defined(__x86_64__)
  const uint32_t cores = kernel::core_count();
  uint32_t done = 0;
  for (uint32_t core = 0; core < cores; ++core) {
    kernel::Thread* thread = kernel::spawn(
        [](void* counter) {
          if (kernel::enable_extended_state()) __atomic_fetch_add(static_cast<uint32_t*>(counter), 1u, __ATOMIC_RELAXED);
        },
        &done, "ai-registers", static_cast<int32_t>(core));
    if (!thread) [[unlikely]] return false;
    kernel::join(thread);
  }
  return done == cores;
#else
  return false;
#endif
}

}  // namespace

ai::AssistantHost SystemAssistant::host() {
  ai::AssistantHost h;
  h.network = &downloads_;
  h.tools.network = &pages_;
  h.tools.context = h.context = this;
  h.tools.now = &SystemAssistant::now;
  h.tools.describe_system = &SystemAssistant::describe;
  h.hardware = &SystemAssistant::hardware;
  h.release_hardware = &SystemAssistant::release_hardware;
  h.seconds = &SystemAssistant::seconds;
  return h;
}

bool SystemAssistant::hardware(void* self, ai::ComputeHardware* out) {
  SystemAssistant& a = *static_cast<SystemAssistant*>(self);
  out->processors = kernel::core_count();
  out->enable_wide = &enable_wide_registers;
  out->free_memory = a.allocator_.free_bytes();
  if (a.parts_.npu) {
    out->neural_unit = a.parts_.npu;
    out->neural_unit_name = a.parts_.npu->name();
  }
  if (!a.gpu_ && a.parts_.graphics) {
    hardware::GpuSelectionInput wanted;
    wanted.workload = hardware::GpuWorkload::Compute;
    a.gpu_ = a.parts_.graphics->acquire(wanted);      // (kept awake until release_hardware())
  }
  if (a.gpu_ && a.gpu_.accelerated()) {
    out->graphics = &a.gpu_.device();
    // What the GPU says it has, less what is used and a tenth. One that does not say (a virtual GPU, whose memory is the host's, or one that shares the RAM)
    // is given half as much as there is RAM: if it has less, the engine finds out when it asks for it and goes on with what it got.
    uint64_t total = 0, used = 0;
    hardware::IGraphicsProcessingUnit* gpu = a.gpu_.render_node().gpu();
    const bool known = gpu && gpu->video_memory(&total, &used) && total >= kGiB / 4 && used < total;
    out->graphics_memory = known ? (total - used) / 10 * 9 : a.parts_.memory / 2;
  }
  return true;
}

void SystemAssistant::release_hardware(void* self) { static_cast<SystemAssistant*>(self)->gpu_.release(); }

uint64_t SystemAssistant::seconds(void* self) {
  const Parts& p = static_cast<SystemAssistant*>(self)->parts_;
  return p.unix_seconds ? p.unix_seconds(nullptr) : 0;
}

bool SystemAssistant::now(void* self, ai::TemplateClock* out) {
  const uint64_t utc = seconds(self);
  if (!utc) return false;
  const int64_t local = static_cast<int64_t>(utc) + filesystem::local_offset_seconds(), days = local / 86400, rest = local % 86400;
  // The year (365.2425 days; one too few or too many is put right), then the month.
  int64_t year = 1970 + days * 400 / 146097;
  while (filesystem::days_from_civil(year + 1, 1, 1) <= days) ++year;
  while (filesystem::days_from_civil(year, 1, 1) > days) --year;
  int64_t month = 12;
  while (month > 1 && filesystem::days_from_civil(year, month, 1) > days) --month;
  *out = ai::TemplateClock{static_cast<int32_t>(year), static_cast<int32_t>(month), static_cast<int32_t>(days - filesystem::days_from_civil(year, month, 1) + 1), static_cast<int32_t>((days + 4) % 7), static_cast<int32_t>(rest / 3600),
                           static_cast<int32_t>(rest / 60 % 60), static_cast<int32_t>(rest % 60)};      // (1970-01-01 was a Thursday)
  return true;
}

bool SystemAssistant::describe(void* self, String* out) {
  SystemAssistant& a = *static_cast<SystemAssistant*>(self);
  const Parts& p = a.parts_;
  const auto megabytes = [&](uint64_t bytes) { return out->append_uint(bytes >> 20) && out->append(" MB"); };
  bool ok = out->append("Operating system: TheoryCraftOS\n");
  if (p.cpu) ok = ok && out->append("Processor: ") && out->append(p.cpu->model()) && out->append(", ") && out->append_uint(kernel::core_count()) && out->append(" cores\n");
  ok = ok && out->append("Memory: ") && megabytes(p.memory) && out->append(", ") && megabytes(a.allocator_.free_bytes()) && out->append(" free\n");
  for (uint32_t i = 0; p.graphics && i < p.graphics->count(); ++i) {
    graphics::RenderNode* node = p.graphics->render_node(i);
    if (node) ok = ok && out->append("Graphics: ") && out->append(node->device().info().name) && out->append(node->accelerated() ? "\n" : " (drawing is done by the CPU)\n");
  }
  if (p.npu) ok = ok && out->append("Neural processor: ") && out->append(p.npu->name()) && out->append(p.npu->computes_in_hardware() ? "\n" : " (its work is done by the CPU)\n");
  return ok;
}
