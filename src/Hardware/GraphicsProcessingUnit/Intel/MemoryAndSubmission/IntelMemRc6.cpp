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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_clear(uint32_t bits) { return bits << 16; }
constexpr uint32_t kVlvCounterWindowHigh = 1u << 15;   // VLV_COUNTER_CONTROL: read the upper 32 bits of a 40-bit counter
constexpr uint32_t kVlvCounterEnables = (1u << 15) | (1u << 5) | (1u << 4) | (1u << 1) | (1u << 0);
constexpr uint64_t k40BitMask = (uint64_t{1} << 40) - 1;

bool is_vlv_chv(const IntelMemDevice& d) { return d.platform == Platform::Valleyview || d.platform == Platform::Cherryview; }

}  // namespace

IntelMemRc6::IntelMemRc6(IntelMemUncore& uncore, IntelMemPcode* pcode, const Rc6Config& config)
    : uncore_(uncore), pcode_(pcode), config_(config), column_(Rc6Column::None) {
  const IntelMemDevice& d = uncore.device();
  const uint32_t v = d.graphics_version;
  if (v < 600) column_ = Rc6Column::None;
  else if (d.platform == Platform::Valleyview) column_ = Rc6Column::Valleyview;
  else if (d.platform == Platform::Cherryview) column_ = Rc6Column::Cherryview;
  else if (v < 800) column_ = Rc6Column::SandyBridge;
  else if (v < 900) column_ = Rc6Column::Broadwell;
  else if (v < 1100) column_ = Rc6Column::Gen9;
  else if (config.guc_controls && v >= 1200) column_ = Rc6Column::Guc;
  else if (config.xe_flavour && v >= 1200) column_ = Rc6Column::XeOwn;
  else column_ = Rc6Column::Gen11;
}

uint32_t IntelMemRc6::power_context_bytes(const IntelMemDevice& device) {
  if (device.platform == Platform::Valleyview) return 24 * 1024;
  if (device.platform == Platform::Cherryview) return 32 * 1024;
  return 0;
}

MemStatus IntelMemRc6::write(uint32_t offset, uint32_t value) {
  if (!uncore_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus IntelMemRc6::write_max_idle() {
  static constexpr EngineClass kClasses[] = {EngineClass::Render, EngineClass::Video, EngineClass::VideoEnhance, EngineClass::Copy,
                                             EngineClass::Compute};
  for (EngineClass c : kClasses) {
    const uint16_t present = config_.engines.of(c);
    for (uint32_t instance = 0; instance < 16; ++instance) {
      if (((present >> instance) & 1u) == 0) continue;
      uint32_t base = 0;
      if (!engine_base(uncore_.device(), c, instance, &base)) [[unlikely]] return MemStatus::BadArgument;
      const MemStatus s = write(base + reg::kRingMaxIdleEngine, 10);
      if (s != MemStatus::Ok) [[unlikely]] return s;
    }
  }
  return MemStatus::Ok;
}

uint32_t IntelMemRc6::pg_enable_value() const {
  const IntelMemDevice& d = uncore_.device();
  if (column_ == Rc6Column::Gen9) return kPgRender | kPgMedia;
  uint32_t value = kPgRender | kPgMedia;
  const uint16_t media = d.media_version ? d.media_version : d.graphics_version;
  // The media sampler: always in the i915 gen 11/12 column; in the xe form only for media versions 11.00 to 12.54.
  if (column_ == Rc6Column::Gen11 || (media >= 1100 && media <= 1254)) value |= kPgMediaSampler;
  if (d.platform != Platform::Dg1) {
    for (uint32_t n = 0; n < 8; ++n) {
      if ((config_.engines.video >> n) & 1u) value |= (1u << (3 + 2 * n)) | (1u << (4 + 2 * n));   // HCP and MFX of video engine n
    }
  }
  return value;
}

MemStatus IntelMemRc6::power_context() {
  uint32_t pcbr = 0;
  if (!uncore_.read32(kVlvPcbr, &pcbr)) [[unlikely]] return MemStatus::NoWake;
  if (pcbr == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if ((pcbr & 0xFFFFF000u) != 0) return MemStatus::Ok;   // the firmware placed it already
  const uint64_t address = config_.power_context;
  if (address == 0 || (address & 0xFFF) != 0 || address >= (uint64_t{1} << 32)) [[unlikely]] return MemStatus::BadArgument;
  return write(kVlvPcbr, static_cast<uint32_t>(address));
}

MemStatus IntelMemRc6::write_column() {
  struct Row {
    uint32_t offset;
    uint32_t value;
  };
  auto write_rows = [this](const Row* rows, uint32_t count) -> MemStatus {
    for (uint32_t i = 0; i < count; ++i) {
      const MemStatus s = write(rows[i].offset, rows[i].value);
      if (s != MemStatus::Ok) [[unlikely]] return s;
    }
    return MemStatus::Ok;
  };
  const IntelMemDevice& d = uncore_.device();
  MemStatus s = MemStatus::Ok;
  uint32_t control = 0;
  switch (column_) {
    case Rc6Column::SandyBridge: {
      const Row wake[] = {{kRc1WakeRateLimit, 1000u << 16}, {kRc6WakeRateLimit, (40u << 16) | 30}, {kRc6ppWakeRateLimit, 30},
                          {kEvaluationInterval, 125000}, {kIdleHysteresis, 25}};
      if ((s = write_rows(wake, 5)) != MemStatus::Ok) [[unlikely]] return s;
      if ((s = write_max_idle()) != MemStatus::Ok) [[unlikely]] return s;
      const Row thresholds[] = {{kRcSleep, 0}, {kRc1eThreshold, 1000}, {kRc6Threshold, 50000}, {kRc6pThreshold, 150000},
                                {kRc6ppThreshold, 64000}};
      if ((s = write_rows(thresholds, 5)) != MemStatus::Ok) [[unlikely]] return s;
      control = kHwControl | kEiMode | kRc6Enable | (d.platform == Platform::IvyBridge ? kRc6pEnable : 0u);
      break;
    }
    case Rc6Column::Broadwell: {
      const Row rows[] = {{kRc6WakeRateLimit, 40u << 16}, {kEvaluationInterval, 125000}, {kIdleHysteresis, 25}};
      if ((s = write_rows(rows, 3)) != MemStatus::Ok) [[unlikely]] return s;
      if ((s = write_max_idle()) != MemStatus::Ok) [[unlikely]] return s;
      const Row tail[] = {{kRcSleep, 0}, {kRc6Threshold, 625}};
      if ((s = write_rows(tail, 2)) != MemStatus::Ok) [[unlikely]] return s;
      control = kHwControl | kTimeoutMode | kRc6Enable;
      break;
    }
    case Rc6Column::Gen9: {
      const uint32_t wake = d.platform == Platform::Skylake ? (108u << 16) : (54u << 16);
      const Row rows[] = {{kRc6WakeRateLimit, wake}, {kEvaluationInterval, 125000}, {kIdleHysteresis, 25}};
      if ((s = write_rows(rows, 3)) != MemStatus::Ok) [[unlikely]] return s;
      if ((s = write_max_idle()) != MemStatus::Ok) [[unlikely]] return s;
      const Row tail[] = {{kRcSleep, 0}, {kRc6Threshold, 37500}, {kMediaPgHysteresis, 250}, {kRenderPgHysteresis, 250}};
      if ((s = write_rows(tail, 4)) != MemStatus::Ok) [[unlikely]] return s;
      control = kHwControl | kEiMode | kRc6Enable;
      break;
    }
    case Rc6Column::Gen11: {
      const Row rows[] = {{kRc6WakeRateLimit, (54u << 16) | 85}, {kRc6ppWakeRateLimit, 150}, {kEvaluationInterval, 125000},
                          {kIdleHysteresis, 25}};
      if ((s = write_rows(rows, 4)) != MemStatus::Ok) [[unlikely]] return s;
      if ((s = write_max_idle()) != MemStatus::Ok) [[unlikely]] return s;
      const Row tail[] = {{kRcSleep, 0}, {kRc6Threshold, 50000}, {kMediaPgHysteresis, 60}, {kRenderPgHysteresis, 60}};
      if ((s = write_rows(tail, 4)) != MemStatus::Ok) [[unlikely]] return s;
      control = kHwControl | kEiMode | kRc6Enable;
      break;
    }
    case Rc6Column::Valleyview:
    case Rc6Column::Cherryview: {
      const bool vlv = column_ == Rc6Column::Valleyview;
      const Row rows[] = {{kRc6WakeRateLimit, vlv ? 0x00280000u : (40u << 16)}, {kEvaluationInterval, 125000}, {kIdleHysteresis, 25}};
      if ((s = write_rows(rows, 3)) != MemStatus::Ok) [[unlikely]] return s;
      if ((s = write_max_idle()) != MemStatus::Ok) [[unlikely]] return s;
      if ((s = write(kRc6Threshold, vlv ? 0x557u : 0x186u)) != MemStatus::Ok) [[unlikely]] return s;
      if ((s = power_context()) != MemStatus::Ok) [[unlikely]] return s;
      if (vlv && (s = write(kVlvCounterControl, masked_set(kVlvCounterEnables))) != MemStatus::Ok) [[unlikely]] return s;
      control = vlv ? (kTimeoutMode | kVlvParallelReset) : kTimeoutMode;
      break;
    }
    case Rc6Column::Guc:
      return write(kRcControl, kRc6Enable);
    case Rc6Column::XeOwn: {
      const Row rows[] = {{kIdleHysteresis, 0x3b9aca}, {kRcControl, kHwControl | kTimeoutMode | kRc6Enable},
                          {kMediaPgHysteresis, 25}, {kRenderPgHysteresis, 25}, {kPgEnable, pg_enable_value()}};
      return write_rows(rows, 5);
    }
    case Rc6Column::None: return MemStatus::Unsupported;
  }
  if ((s = write(kRcControl, control)) != MemStatus::Ok) [[unlikely]] return s;
  if (column_ == Rc6Column::Gen9 || column_ == Rc6Column::Gen11) return write(kPgEnable, pg_enable_value());
  return MemStatus::Ok;
}

MemStatus IntelMemRc6::enable() {
  if (column_ == Rc6Column::None) [[unlikely]] return MemStatus::Unsupported;
  IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  uint32_t probe = 0;
  if (!uncore_.read32(kRcControl, &probe)) [[unlikely]] return MemStatus::NoWake;
  if (probe == kAllOnes) [[unlikely]] return MemStatus::Dead;
  MemStatus s = write(kRcControl, 0);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const IntelMemDevice& d = uncore_.device();
  if ((d.platform == Platform::Broxton || d.platform == Platform::Geminilake) && !broxton_setup_valid()) [[unlikely]] {
    return MemStatus::NotReady;
  }
  if (d.platform == Platform::SandyBridge) {
    bool raised = false;
    const PcodeStatus p = sandybridge_voltage(&raised);
    if (p != PcodeStatus::Ok) [[unlikely]] return p == PcodeStatus::Timeout || p == PcodeStatus::Busy ? MemStatus::Timeout : MemStatus::Invalid;
  }
  s = write_column();
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)uncore_.write32(kRcControl, 0);   // (leave RC6 off after a partial programming)
    return s;
  }
  return MemStatus::Ok;
}

MemStatus IntelMemRc6::disable() {
  if (column_ == Rc6Column::None) [[unlikely]] return MemStatus::Unsupported;
  IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus s = write(kRcControl, 0);
  if (s == MemStatus::Ok) s = write(kRcState, 0);
  if (s == MemStatus::Ok && uncore_.device().graphics_version >= 900) s = write(kPgEnable, 0);
  return s;
}

MemStatus IntelMemRc6::force(Rc6ForcedState state) {
  if (column_ == Rc6Column::None) [[unlikely]] return MemStatus::Unsupported;
  IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus s = write(kRcControl, kRc6Enable);
  if (s == MemStatus::Ok) s = write(kRcState, static_cast<uint32_t>(state) << 16);
  return s;
}

bool IntelMemRc6::broxton_setup_valid() {
  uint32_t location = 0, base = 0;
  if (!uncore_.read32(kRc6Location, &location) || !uncore_.read32(kRc6CtxBase, &base)) [[unlikely]] return false;
  if (location == kAllOnes || base == kAllOnes) [[unlikely]] return false;
  // The context must lie inside the reserved part of stolen memory (checked whatever bit 0 of RC6_LOCATION says: see the status file).
  const uint64_t address = base & 0xFFFFFFF0u;
  if (config_.reserved_size == 0 || address < config_.reserved_base || address - config_.reserved_base >= config_.reserved_size) [[unlikely]] {
    return false;
  }
  // The idle wait of the render, both video and the video enhance engines must be above 1.
  static constexpr uint32_t kBases[] = {0x2000, 0x12000, 0x1c000, 0x1a000};
  for (uint32_t engine : kBases) {
    uint32_t idle = 0;
    if (!uncore_.read32(engine + reg::kRingMaxIdleEngine, &idle)) [[unlikely]] return false;
    if ((idle & 0xFFFFFu) <= 1) [[unlikely]] return false;
  }
  static constexpr uint32_t kNonZero[] = {kPushbusControl, kPushbusEnable, kPushbusShift, kGfxPause, kMiscCtrl0};
  for (uint32_t offset : kNonZero) {
    uint32_t value = 0;
    if (!uncore_.read32(offset, &value)) [[unlikely]] return false;
    if (value == 0 || value == kAllOnes) [[unlikely]] return false;
  }
  return true;
}

PcodeStatus IntelMemRc6::sandybridge_voltage(bool* raised) {
  *raised = false;
  if (pcode_ == nullptr) [[unlikely]] return PcodeStatus::Unsupported;
  uint32_t vids = 0;
  PcodeStatus s = pcode_->read(IntelMemPcode::command(IntelMemPcode::kReadRc6Vids), &vids);
  if (s != PcodeStatus::Ok) [[unlikely]] return s;
  // Each byte is (millivolts - 245) / 5: RC6 in the low byte, then RC6p, RC6pp.
  const uint32_t rc6_mv = (vids & 0xFFu) * 5 + 245;
  if (rc6_mv >= kSnbMinRc6Millivolts) return PcodeStatus::Ok;
  const uint32_t raised_vids = (vids & ~0xFFu) | ((kSnbMinRc6Millivolts - 245) / 5);
  s = pcode_->write(IntelMemPcode::command(IntelMemPcode::kWriteRc6Vids), raised_vids);
  if (s != PcodeStatus::Ok) [[unlikely]] return s;
  *raised = true;
  return PcodeStatus::Ok;
}

// ---------------------------------------------------------------- residency

bool IntelMemRc6::vlv_window() const { return is_vlv_chv(uncore_.device()); }

bool IntelMemRc6::counter_exists(Rc6Counter counter) const {
  const IntelMemDevice& d = uncore_.device();
  if (d.graphics_version < 600) return false;
  const bool vlv = is_vlv_chv(d);
  switch (counter) {
    case Rc6Counter::Rc6: return !vlv;
    case Rc6Counter::Rc6p:
    case Rc6Counter::Rc6pp: return !vlv && d.graphics_version < 800;
    case Rc6Counter::MediaC6: return has_media_gt(d);
    case Rc6Counter::VlvRender:
    case Rc6Counter::VlvMedia:
    case Rc6Counter::VlvRenderC0:
    case Rc6Counter::VlvMediaC0: return vlv;
  }
  return false;
}

uint32_t IntelMemRc6::counter_offset(Rc6Counter counter) const {
  switch (counter) {
    case Rc6Counter::Rc6: return 0x138108;
    case Rc6Counter::Rc6p: return 0x13810c;
    case Rc6Counter::Rc6pp: return 0x138110;
    case Rc6Counter::MediaC6: return 0x138048;
    case Rc6Counter::VlvRender: return 0x138108;
    case Rc6Counter::VlvMedia: return 0x13810c;
    case Rc6Counter::VlvRenderC0: return 0x138118;
    case Rc6Counter::VlvMediaC0: return 0x13811c;
  }
  return 0;
}

uint64_t IntelMemRc6::counter_ns(Rc6Counter counter, uint64_t count) const {
  const IntelMemDevice& d = uncore_.device();
  if (counter >= Rc6Counter::VlvRender) {
    if (config_.cz_clock_khz == 0) return 0;
    const unsigned __int128 ns = static_cast<unsigned __int128>(count) * 1000000u / config_.cz_clock_khz;
    return ns > UINT64_MAX ? UINT64_MAX : static_cast<uint64_t>(ns);
  }
  if (d.platform == Platform::Broxton || d.platform == Platform::Geminilake) {
    return static_cast<uint64_t>(static_cast<unsigned __int128>(count) * 10000 / 12);   // 833.33 ns
  }
  return count * 1280;   // 1.28 us
}

MemStatus IntelMemRc6::read_counter(Rc6Counter counter, uint64_t* raw) {
  if (!counter_exists(counter)) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t offset = counter_offset(counter);
  const bool windowed = vlv_window() && (counter == Rc6Counter::VlvRender || counter == Rc6Counter::VlvMedia);
  if (!windowed) {
    uint32_t value = 0;
    if (!uncore_.read32(offset, &value)) [[unlikely]] return MemStatus::NoWake;
    if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
    *raw = value;
    return MemStatus::Ok;
  }
  // 40 bits through a 32-bit window: upper (bit 15 set), lower (clear), upper again; repeat at most twice while the upper part moves.
  uint32_t upper = 0, lower = 0, again = 0;
  if (!uncore_.write32(kVlvCounterControl, masked_set(kVlvCounterWindowHigh)) || !uncore_.read32(offset, &upper)) [[unlikely]] {
    return MemStatus::NoWake;
  }
  for (uint32_t attempt = 0; attempt < 3; ++attempt) {
    if (!uncore_.write32(kVlvCounterControl, masked_clear(kVlvCounterWindowHigh)) || !uncore_.read32(offset, &lower) ||
        !uncore_.write32(kVlvCounterControl, masked_set(kVlvCounterWindowHigh)) || !uncore_.read32(offset, &again)) [[unlikely]] {
      return MemStatus::NoWake;
    }
    if (again == upper) break;
    upper = again;
  }
  if (upper == kAllOnes && lower == kAllOnes) [[unlikely]] return MemStatus::Dead;
  *raw = (uint64_t{lower} | (uint64_t{upper} << 8)) & k40BitMask;
  return MemStatus::Ok;
}

MemStatus IntelMemRc6::residency_ns(Rc6Counter counter, uint64_t* ns) {
  if (counter >= Rc6Counter::VlvRender && config_.cz_clock_khz == 0 && counter_exists(counter)) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  uint64_t raw = 0;
  const MemStatus s = read_counter(counter, &raw);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const bool wide = vlv_window() && (counter == Rc6Counter::VlvRender || counter == Rc6Counter::VlvMedia);
  const uint64_t mask = wide ? k40BitMask : 0xFFFFFFFFu;
  Accumulator& a = acc_[static_cast<uint32_t>(counter)];
  if (!a.started) {
    a.started = true;
    a.last = raw;
  }
  a.ticks += (raw - a.last) & mask;   // (unsigned: a wrap since the last sample comes out right)
  a.last = raw;
  *ns = counter_ns(counter, a.ticks);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_mem
