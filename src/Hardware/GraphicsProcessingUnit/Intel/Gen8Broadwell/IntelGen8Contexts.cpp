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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Contexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_gen8 {

using namespace intel_mem;

Optional<uint32_t> IntelGen8ContextIdPool::acquire() {
  uint64_t seen = __atomic_load_n(&free_, __ATOMIC_RELAXED);
  for (;;) {
    if (seen == 0) return {};
    const uint32_t tag = static_cast<uint32_t>(__builtin_ctzll(seen));   // seen != 0
    const uint64_t next = seen & (seen - 1);                             // clears the lowest set bit
    if (__atomic_compare_exchange_n(&free_, &seen, next, true, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return tag;
  }
}

bool IntelGen8ContextIdPool::release(uint32_t tag) {
  if (tag >= kTags) [[unlikely]] return false;
  const uint64_t bit = 1ull << tag;
  const uint64_t before = __atomic_fetch_or(&free_, bit, __ATOMIC_ACQ_REL);
  return (before & bit) == 0;   // it was taken; a double release changes nothing (the bit was already set)
}

uint32_t IntelGen8ContextIdPool::in_use() const {
  return kTags - static_cast<uint32_t>(__builtin_popcountll(__atomic_load_n(&free_, __ATOMIC_RELAXED)));
}

bool IntelGen8ContextIdPool::taken(uint32_t tag) const {
  return tag < kTags && (__atomic_load_n(&free_, __ATOMIC_RELAXED) & (1ull << tag)) == 0;
}

MemStatus gen8_context_descriptor(const IntelMemDevice& device, const Gen8DescriptorRequest& request, uint64_t* descriptor) {
  if (device.graphics_version != 800) [[unlikely]] return MemStatus::BadArgument;
  if (request.context_id == 0 || request.context_id >= (1u << 21)) [[unlikely]] return MemStatus::BadArgument;
  DescriptorFields fields;
  fields.context = request.lrca;
  fields.software_id = request.context_id;
  fields.legacy_32bit = request.legacy_32bit;
  fields.privileged = true;
  fields.l3_llc_coherent = true;
  fields.force_restore = request.force_restore;
  fields.force_pd_restore = request.force_pd_restore;
  return encode_descriptor(device, fields, descriptor);
}

bool gen8_force_restore(Gen8ContextSubmitState& state, uint32_t tail, bool on_hardware) {
  const bool same_tail = state.tail_known && state.last_tail == tail;
  const bool force = state.image_dirty || (on_hardware && same_tail);
  state.image_dirty = false;
  state.tail_known = true;
  state.last_tail = tail;
  return force;
}

ExeclistConfig gen8_execlist_config(Gen8Engine engine, ArrayView<uint32_t> status_page, uint64_t status_page_ggtt) {
  const Gen8EngineInfo& info = gen8_engine_info(engine);
  ExeclistConfig config;
  config.engine_class = info.engine_class;
  config.instance = info.instance;
  config.flavour = DriverFlavour::I915;
  config.status_page = status_page;
  config.status_page_ggtt = status_page_ggtt;
  config.clean_status_page = true;   // Cherryview does not snoop the CPU's caches for the status page writes the CPU makes
  return config;
}

MemStatus gen8_enable_execlists(IntelMemExeclistEngine& execlists, IntelMemUncore& uncore, Gen8Engine engine, Gen8EngineEnable* out) {
  *out = Gen8EngineEnable{};
  uint32_t esr = 0;
  const MemStatus status = execlists.start(&esr);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  out->esr = esr;
  out->needs_reset = esr != 0;
  const Gen8EngineInfo& info = gen8_engine_info(engine);
  const uint32_t imr = info.base + kGen8RingImr;
  if (!uncore.write32(imr, gen8_engine_imr(info, false))) [[unlikely]] return MemStatus::NoWake;
  uint32_t posting = 0;
  if (!uncore.read32(imr, &posting)) [[unlikely]] return MemStatus::NoWake;
  if (posting == 0xFFFFFFFFu && gen8_engine_imr(info, false) != 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen8
