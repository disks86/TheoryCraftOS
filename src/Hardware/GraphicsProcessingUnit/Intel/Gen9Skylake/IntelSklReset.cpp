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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklReset.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

intel_mem::ResetConfig reset_config(EngineMask engines) {
  intel_mem::ResetConfig config;
  config.engines = engine_set_of(engines);
  config.xe_flavour = false;   // i915's GDRST wait: 2 ms, twice (15.6 step 3)
  return config;
}

void clear_batch_slots(intel_mem::IntelMemLogicalContext& context) {
  static constexpr uint32_t kSlots[] = {reset::kBbState, reset::kSbbAddr, reset::kSbbState, reset::kSbbAddrUdw, reset::kBbAddr, reset::kBbAddrUdw};
  const ArrayView<uint32_t> state = context.register_state();
  for (uint32_t offset : kSlots) {
    const int32_t slot = intel_mem::context_value_slot(*context.table(), offset);
    if (slot < 0) continue;   // (a slot the engine's table does not have)
    uint32_t* value = state.try_at(static_cast<uint32_t>(slot));
    if (value) *value = 0;
  }
}

}  // namespace

IntelSklReset::IntelSklReset(intel_mem::IntelMemUncore& uncore, EngineMask engines)
    : uncore_(uncore), engines_(engines), core_(uncore, reset_config(engines)) {}

uint32_t IntelSklReset::domain_bit(Engine engine) const { return engine_info(engine).reset_bit; }

MemStatus IntelSklReset::stop(EngineMask engines) {
  for (uint32_t e = 0; e < kEngineCount; ++e) {
    const Engine engine = static_cast<Engine>(e);
    if ((engines & engine_bit(engine)) == 0) continue;
    const uint32_t mi_mode = engine_info(engine).base + kMiMode;
    if (!uncore_.write32(mi_mode, reset::kMiModeStop)) [[unlikely]] return MemStatus::NoWake;
    bool dead = false;
    auto idle = [&] {
      uint32_t mode = 0;
      if (!uncore_.read32(mi_mode, &mode)) return false;
      dead = mode == kAllOnes;
      return !dead && (mode & reset::kModeIdle) != 0;
    };
    // 1 ms busy, then up to the stop timeout; a streamer that never idles is what the reset stops.
    const bool stopped = driver::IRegisterSpace::poll(uncore_.time(), reset::kStopBusyUs, 1, idle) ||
                         (!dead && driver::IRegisterSpace::poll(uncore_.time(), reset::kStopTimeoutUs, reset::kStopPollUs, idle));
    if (dead) [[unlikely]] return MemStatus::Dead;
    if (stopped) report_.stopped |= engine_bit(engine);
    else report_.stop_timeouts |= engine_bit(engine);
  }
  return MemStatus::Ok;
}

MemStatus IntelSklReset::reset_engine(Engine engine) {
  report_ = IntelSklResetReport{};
  if ((engines_ & engine_bit(engine)) == 0) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus s = stop(engine_bit(engine));
  if (s != MemStatus::Ok) [[unlikely]] return s;
  s = core_.reset_engines(engine_set_of(engine_bit(engine)));
  report_.core = core_.report();
  return s;
}

MemStatus IntelSklReset::restart_engine(IntelSklEngine& engine) {
  if ((engines_ & engine_bit(engine.engine())) == 0) [[unlikely]] return MemStatus::BadArgument;
  return engine.start();
}

MemStatus IntelSklReset::reset_gt() {
  report_ = IntelSklResetReport{};
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus s = stop(engines_);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  s = core_.reset_full();
  report_.core = core_.report();
  return s;
}

MemStatus replay_context(intel_mem::IntelMemLogicalContext& context, uint32_t head) {
  if (context.table() == nullptr) [[unlikely]] return MemStatus::NotReady;
  clear_batch_slots(context);
  return context.reset_ring(head);   // (HEAD, TAIL, MI_MODE restart; the image is cleaned to memory and a restore forced)
}

MemStatus skip_guilty_context(intel_mem::IntelMemLogicalContext& context, const intel_mem::ContextSetup& setup, ArrayView<uint32_t> image,
                              ConstByteView golden, uint32_t head, ArrayView<uint32_t> scratch) {
  if (scratch.size() < reset::kStatusPageDwords || image.size() < reset::kStatusPageDwords) [[unlikely]] return MemStatus::BadArgument;
  if (head >= setup.ring_size || (head & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<uint32_t> page = image.first(reset::kStatusPageDwords);
  const ArrayView<uint32_t> saved = scratch.first(reset::kStatusPageDwords);
  if (!saved.copy_from(page)) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus s = context.create_from_golden(setup, image, golden);
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)page.copy_from(saved);   // (the image is left as it was where create_from_golden refused before writing)
    return s;
  }
  (void)page.copy_from(saved);
  driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(page)));   // (create_from_golden cleaned the zeros: the kept page goes to memory too)
  return replay_context(context, head);
}

}  // namespace hardware::intel_skl
