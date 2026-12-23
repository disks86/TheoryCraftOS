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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Rc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_gen8 {

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;

static_assert(hw::kRc6CtxInfo == reg::kGen8Rc6CtxInfo && hw::kVlvCounterControl == reg::kVlvCounterControl, "5.6");
static_assert(hw::kGtGfxRc6 == reg::kGen6GtGfxRc6 && hw::kChvMediaRc6 == reg::kVlvGtMediaRc6, "5.6");
static_assert(hw::kRc6WakeRateLimit == reg::kGen6Rc6WakeRateLimit && hw::kRc6Threshold == reg::kGen6Rc6Threshold, "5.6");
static_assert(hw::kChvCounterControlEnable ==
                  ((reg::kVlvCounterControl_VlvCountRangeHigh | reg::kVlvCounterControl_VlvMediaRc6CountEn |
                    reg::kVlvCounterControl_VlvRenderRc6CountEn) * 0x10001u),
              "15.1 step 7: masked set of bits 15, 1 and 0");

intel_mem::Rc6Config counter_config(const Gen8DeviceInfo& device, const Gen8Rc6Config& config) {
  const Gen8EngineClasses classes = gen8_engine_classes(gen8_engines(device));
  intel_mem::Rc6Config c;
  c.engines.render = classes.render;
  c.engines.video = classes.video;
  c.engines.video_enhance = classes.video_enhance;
  c.engines.copy = classes.copy;
  c.cz_clock_khz = config.cz_clock_khz;
  uint64_t address = 0;
  if (IntelGen8Rc6::chv_power_context(config.stolen_base, config.stolen_bytes, &address)) c.power_context = address;
  return c;
}

}  // namespace

IntelGen8Rc6::IntelGen8Rc6(intel_mem::IntelMemUncore& uncore, const Gen8DeviceInfo& device, const Gen8Rc6Config& config)
    : uncore_(uncore),
      device_(device),
      config_(config),
      cherryview_(device.platform == Gen8Platform::Cherryview),
      counters_(uncore, nullptr, counter_config(device, config)) {}

bool IntelGen8Rc6::chv_power_context(uint64_t stolen_base, uint64_t stolen_bytes, uint64_t* address) {
  if (stolen_bytes < hw::kChvPowerContextBytes || stolen_base > UINT64_MAX - stolen_bytes) [[unlikely]] return false;
  const uint64_t at = (stolen_base + stolen_bytes - hw::kChvPowerContextBytes) & ~uint64_t{0xfff};
  if (at == 0 || at > hw::kPcbrAddressMask) [[unlikely]] return false;
  *address = at;
  return true;
}

Gen8Rc6State IntelGen8Rc6::state() const {
  kernel::ScopedMutex lock(mutex_);
  return state_;
}

MemStatus IntelGen8Rc6::write(uint32_t offset, uint32_t value) {
  if (!uncore_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

void IntelGen8Rc6::off() {
  (void)uncore_.write32(hw::kRcControl, 0);
  (void)uncore_.write32(hw::kRcState, 0);
}

MemStatus IntelGen8Rc6::power_context() {
  uint32_t pcbr = 0;
  if (!uncore_.read32(hw::kPcbr, &pcbr)) [[unlikely]] return MemStatus::NoWake;
  if (pcbr == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if ((pcbr & hw::kPcbrAddressMask) != 0) return MemStatus::Ok;   // the firmware set it up
  uint64_t address = 0;
  if (!chv_power_context(config_.stolen_base, config_.stolen_bytes, &address)) [[unlikely]] return MemStatus::BadArgument;
  return write(hw::kPcbr, static_cast<uint32_t>(address));
}

MemStatus IntelGen8Rc6::check_context() {
  uint32_t info = 0;
  if (!uncore_.read32(hw::kRc6CtxInfo, &info)) [[unlikely]] return MemStatus::NoWake;
  if (info == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (info == 0) [[unlikely]] {
    // Step 9: the power context was lost or corrupted.
    off();
    state_ = Gen8Rc6State::ContextLost;
    return MemStatus::NotReady;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8Rc6::program() {
  struct Row {
    uint32_t offset, value;
  };
  // Steps 1 to 3.
  const Row head[] = {{hw::kRcControl, 0},
                      {hw::kRc6WakeRateLimit, hw::kRc6WakeRateLimitValue},
                      {hw::kRcEvaluationInterval, hw::kRcEvaluationIntervalValue},
                      {hw::kRcIdleHysteresis, hw::kRcIdleHysteresisValue}};
  for (const Row& r : head) {
    const MemStatus s = write(r.offset, r.value);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  // Step 4.
  const Gen8EngineMask engines = gen8_engines(device_);
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    const Gen8Engine engine = static_cast<Gen8Engine>(i);
    if ((engines & engine_bit(engine)) == 0) continue;
    const MemStatus s = write(gen8_engine_info(engine).base + reg::kRingMaxIdle, hw::kMaxIdleValue);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  // Steps 5 and 6.
  MemStatus s = write(hw::kRcSleep, 0);
  if (s == MemStatus::Ok) s = write(hw::kRc6Threshold, cherryview_ ? hw::kRc6ThresholdCherryview : hw::kRc6ThresholdBroadwell);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (cherryview_) {
    // Step 7, then step 8's value, which stays in place.
    if ((s = write(hw::kVlvCounterControl, hw::kChvCounterControlEnable)) != MemStatus::Ok) [[unlikely]] return s;
    if ((s = power_context()) != MemStatus::Ok) [[unlikely]] return s;
    return write(hw::kRcControl, hw::kRcControlCherryview);
  }
  // Broadwell step 8: the busy value is 0 under the context-corruption workaround (RC_CONTROL already is); step 9.
  return check_context();
}

MemStatus IntelGen8Rc6::enable() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ == Gen8Rc6State::ContextLost) [[unlikely]] return MemStatus::NotReady;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  uint32_t probe = 0;
  if (!uncore_.read32(hw::kRcControl, &probe)) [[unlikely]] return MemStatus::NoWake;
  if (probe == kAllOnes) [[unlikely]] return MemStatus::Dead;
  const MemStatus s = program();
  if (s != MemStatus::Ok) [[unlikely]] {
    if (s != MemStatus::NotReady) off();   // (a partial programming leaves RC6 off; NotReady did that already)
    if (state_ != Gen8Rc6State::ContextLost) state_ = Gen8Rc6State::Off;
    return s;
  }
  state_ = Gen8Rc6State::Busy;
  return MemStatus::Ok;
}

MemStatus IntelGen8Rc6::disable() {
  kernel::ScopedMutex lock(mutex_);
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus s = write(hw::kRcControl, 0);
  if (s == MemStatus::Ok) s = write(hw::kRcState, 0);
  if (state_ != Gen8Rc6State::ContextLost) state_ = Gen8Rc6State::Off;
  return s;
}

MemStatus IntelGen8Rc6::gt_busy() {
  kernel::ScopedMutex lock(mutex_);
  if (cherryview_ || state_ == Gen8Rc6State::Off || state_ == Gen8Rc6State::ContextLost) return MemStatus::Ok;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  const MemStatus s = write(hw::kRcControl, 0);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  state_ = Gen8Rc6State::Busy;
  return MemStatus::Ok;
}

MemStatus IntelGen8Rc6::gt_idle() {
  kernel::ScopedMutex lock(mutex_);
  if (cherryview_ || state_ == Gen8Rc6State::Off || state_ == Gen8Rc6State::ContextLost) return MemStatus::Ok;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus s = check_context();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  s = write(hw::kRcControl, hw::kRcControlRc6Enable);
  if (s == MemStatus::Ok) s = write(hw::kRcState, hw::kRcStateRc6);
  if (s != MemStatus::Ok) [[unlikely]] {
    off();
    return s;
  }
  state_ = Gen8Rc6State::Resident;
  return MemStatus::Ok;
}

MemStatus IntelGen8Rc6::residency_ns(bool media, uint64_t* ns) {
  using intel_mem::Rc6Counter;
  if (!cherryview_) {
    if (media) [[unlikely]] return MemStatus::Unsupported;
    return counters_.residency_ns(Rc6Counter::Rc6, ns);
  }
  return counters_.residency_ns(media ? Rc6Counter::VlvMedia : Rc6Counter::VlvRender, ns);
}

}  // namespace hardware::intel_gen8
