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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPower.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGu.hpp"

namespace hardware::intel_xehpg {

using namespace power;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// One register access with its forcewake wells; NoWake when a well did not wake, Dead on an all-ones read.
XeHpgStatus gt_read(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint32_t* value) {
  if (!uncore.read32(offset, value)) [[unlikely]] return XeHpgStatus::NoWake;
  if (*value == kAllOnes) [[unlikely]] return XeHpgStatus::Dead;
  return XeHpgStatus::Ok;
}
XeHpgStatus gt_write(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint32_t value) {
  if (!uncore.write32(offset, value)) [[unlikely]] return XeHpgStatus::NoWake;
  return XeHpgStatus::Ok;
}

}  // namespace

// ---------------------------------------------------------------- 15.1 RC6

XeHpgStatus rc6_enable_host(intel_mem::IntelMemUncore& uncore) {
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (hold.status() != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(hold.status());
  uint32_t probe = 0;
  XeHpgStatus s = gt_read(uncore, kRcControl, &probe);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if ((s = gt_write(uncore, kRcIdleHysteresis, kRcIdleHysteresisValue)) != XeHpgStatus::Ok) [[unlikely]] return s;
  return gt_write(uncore, kRcControl, kRcHwEnable | kRcTimeoutMode | kRc6Enable);
}

XeHpgStatus rc6_disable_host(intel_mem::IntelMemUncore& uncore) {
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (hold.status() != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(hold.status());
  XeHpgStatus s = gt_write(uncore, kRcControl, 0);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  return gt_write(uncore, kRcState, 0);
}

XeHpgStatus rc6_hand_to_guc(IXeHpgGucPc& guc, bool firmware) {
  const uint32_t data[] = {firmware ? kGucRcFirmware : kGucRcHost};
  return guc.send_action(kActionSetupGucRc, ArrayView<const uint32_t>(data));
}

XeHpgStatus gt_c_state(const XeHpgIdentity& identity, intel_mem::IntelMemUncore& uncore, GtCState* state, uint32_t* raw) {
  *state = GtCState::Other;
  if (raw) *raw = 0;
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t value = 0;
  uint32_t field = 0;
  if (identity.mtl_class()) {
    const XeHpgStatus s = gt_read(uncore, kMirrorTargetWp1, &value);
    if (s != XeHpgStatus::Ok) [[unlikely]] return s;
    field = (value >> 9) & 0xFu;
  } else {
    const XeHpgStatus s = gt_read(uncore, kGtCoreStatus, &value);
    if (s != XeHpgStatus::Ok) [[unlikely]] return s;
    field = value & 0x7u;
  }
  if (raw) *raw = field;
  *state = field == 0 ? GtCState::C0 : field == 3 ? GtCState::C6 : GtCState::Other;
  return XeHpgStatus::Ok;
}

intel_mem::Rc6Counter residency_counter(GtKind gt) {
  return gt == GtKind::Media ? intel_mem::Rc6Counter::MediaC6 : intel_mem::Rc6Counter::Rc6;
}

// ---------------------------------------------------------------- 15.2 frequency

XeHpgStatus read_frequency_limits(const XeHpgIdentity& identity, intel_mem::IntelMemUncore& uncore, GtKind gt, FrequencyLimits* out) {
  *out = FrequencyLimits{};
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (gt == GtKind::Media && !facts(identity.family()).media_gt) [[unlikely]] return XeHpgStatus::Unsupported;
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (hold.status() != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(hold.status());
  FrequencyLimits f;
  if (identity.dg2_class()) {
    uint32_t cap = 0, info = 0;
    XeHpgStatus s = gt_read(uncore, kRpStateCap, &cap);
    if (s != XeHpgStatus::Ok) [[unlikely]] return s;
    if ((s = gt_read(uncore, kFreqInfoRec, &info)) != XeHpgStatus::Ok) [[unlikely]] return s;
    f.rp0_mhz = ratio_50_mhz(cap & 0xFFu);
    f.rp1_mhz = ratio_50_mhz((cap >> 8) & 0xFFu);
    f.rpn_mhz = ratio_50_mhz((cap >> 16) & 0xFFu);
    f.rpe_mhz = ratio_50_mhz((info >> 8) & 0xFFu);
    f.rpa_mhz = ratio_50_mhz((info >> 16) & 0xFFFFu);
  } else {
    const bool media = gt == GtKind::Media;
    uint32_t cap = 0, rpe = 0, rpa = 0;
    XeHpgStatus s = gt_read(uncore, media ? kMtlMediaStateCap : kMtlRpStateCap, &cap);
    if (s != XeHpgStatus::Ok) [[unlikely]] return s;
    if ((s = gt_read(uncore, media ? kMtlMediaRpe : kMtlGtRpe, &rpe)) != XeHpgStatus::Ok) [[unlikely]] return s;
    if ((s = gt_read(uncore, media ? kMtlMediaRpa : kMtlGtRpa, &rpa)) != XeHpgStatus::Ok) [[unlikely]] return s;
    f.rp0_mhz = ratio_third_mhz(cap & 0x1FFu);
    f.rpn_mhz = ratio_third_mhz((cap >> 16) & 0x1FFu);
    f.rpe_mhz = ratio_third_mhz(rpe & 0x1FFu);
    f.rpa_mhz = ratio_third_mhz(rpa & 0x1FFu);
  }
  if (f.rpn_mhz > f.rp0_mhz) [[unlikely]] return XeHpgStatus::Invalid;
  *out = f;
  return XeHpgStatus::Ok;
}

XeHpgStatus current_frequency_mhz(const XeHpgIdentity& identity, intel_mem::IntelMemUncore& uncore, uint32_t* mhz) {
  *mhz = 0;
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t value = 0;
  if (identity.mtl_class()) {
    const XeHpgStatus s = gt_read(uncore, kMirrorTargetWp1, &value);
    if (s != XeHpgStatus::Ok) [[unlikely]] return s;
    *mhz = ratio_third_mhz(value & 0x1FFu);
  } else {
    const XeHpgStatus s = gt_read(uncore, kGtPerfStatus, &value);
    if (s != XeHpgStatus::Ok) [[unlikely]] return s;
    *mhz = ratio_third_mhz((value >> 11) & 0x1FFu);
  }
  return XeHpgStatus::Ok;
}

// ---------------------------------------------------------------- SLPC

XeHpgSlpc::XeHpgSlpc(IXeHpgGucPc& guc, intel_mem::IntelMemUncore& uncore, ByteView shared, uint32_t shared_ggtt, const FrequencyLimits& limits)
    : guc_(guc), uncore_(uncore), shared_(shared), shared_ggtt_(shared_ggtt), limits_(limits) {}

uint32_t XeHpgSlpc::load32(uint32_t offset) const {
  // The GuC writes this buffer: drop the CPU's copy of the line first (a no-op on coherent mappings).
  const ConstByteView bytes = ConstByteView(shared_.data(), shared_.size()).subview(offset, 4);
  driver::dma_invalidate(bytes);
  return uint32_t{bytes[0]} | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2]} << 16) | (uint32_t{bytes[3]} << 24);
}

void XeHpgSlpc::store32(uint32_t offset, uint32_t value) {
  ByteView bytes = shared_.subview(offset, 4);
  for (uint32_t i = 0; i < 4; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
}

uint32_t XeHpgSlpc::state() const {
  if (shared_.size() < kSlpcSharedBytes) [[unlikely]] return 0;
  kernel::ScopedMutex lock(mutex_);
  return load32(kSlpcStateOffset);
}

bool XeHpgSlpc::bounds_ok(uint32_t min_mhz, uint32_t max_mhz) const {
  return min_mhz >= limits_.rpn_mhz && max_mhz <= limits_.rp0_mhz && min_mhz <= max_mhz;
}

XeHpgStatus XeHpgSlpc::request(uint32_t event, ArrayView<const uint32_t> args) {
  uint32_t data[4] = {};
  if (args.size() > 3) [[unlikely]] return XeHpgStatus::BadArgument;
  data[0] = (event << 8) | static_cast<uint32_t>(args.size());
  for (uint32_t i = 0; i < args.size(); ++i) data[1 + i] = args[i];
  return guc_.send_action(kActionSlpcRequest, ArrayView<const uint32_t>(data, 1 + args.size()));
}

XeHpgStatus XeHpgSlpc::set_parameter(uint32_t id, uint32_t value) {
  const uint32_t args[] = {id, value};
  return request(kSlpcEventParameterSet, ArrayView<const uint32_t>(args));
}

bool XeHpgSlpc::wait_running(uint64_t timeout_us) {
  return driver::IRegisterSpace::poll(uncore_.time(), timeout_us, kSlpcPollUs, [&] { return load32(kSlpcStateOffset) == kSlpcRunning; });
}

XeHpgStatus XeHpgSlpc::limits_locked(uint32_t min_mhz, uint32_t max_mhz) {
  // The efficient-frequency rule comes first, or SLPC raises a minimum below RPe back to RPe.
  XeHpgStatus s = set_parameter(kSlpcParamIgnoreEfficient, min_mhz < limits_.rpe_mhz ? 1u : 0u);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if ((s = set_parameter(kSlpcParamMinFreq, min_mhz)) != XeHpgStatus::Ok) [[unlikely]] return s;
  return set_parameter(kSlpcParamMaxFreq, max_mhz);
}

XeHpgStatus XeHpgSlpc::start(uint32_t min_mhz, uint32_t max_mhz, PowerProfile profile) {
  if (shared_.size() < kSlpcSharedBytes || shared_ggtt_ == 0 || (shared_ggtt_ & 0xFFFu) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (min_mhz == 0) min_mhz = limits_.rpn_mhz;
  if (max_mhz == 0) max_mhz = limits_.rp0_mhz;
  if (!bounds_ok(min_mhz, max_mhz)) [[unlikely]] return XeHpgStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  // Step 1.
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(hold.status());
  ByteView page = shared_.first(kSlpcSharedBytes);
  page.fill(0);
  store32(0, kSlpcSharedBytes);
  driver::dma_clean(page);
  // Step 2.
  const uint32_t reset_args[] = {shared_ggtt_, 0};
  XeHpgStatus s = request(kSlpcEventReset, ArrayView<const uint32_t>(reset_args));
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  // Step 3: 5 ms, then up to 1 s more.
  if (!wait_running(kSlpcFirstWaitUs) && !wait_running(kSlpcSecondWaitUs)) [[unlikely]] {
    return load32(kSlpcStateOffset) == 5 ? XeHpgStatus::Invalid : XeHpgStatus::Timeout;
  }
  // Steps 4 and 5.
  if ((s = limits_locked(min_mhz, max_mhz)) != XeHpgStatus::Ok) [[unlikely]] return s;
  if ((s = set_parameter(kSlpcParamStrategies, kSlpcStrategyCompute)) != XeHpgStatus::Ok) [[unlikely]] return s;
  if ((s = set_parameter(kSlpcParamPowerProfile, static_cast<uint32_t>(profile))) != XeHpgStatus::Ok) [[unlikely]] return s;
  // Step 6.
  return rc6_hand_to_guc(guc_, true);
}

XeHpgStatus XeHpgSlpc::set_limits(uint32_t min_mhz, uint32_t max_mhz) {
  if (!bounds_ok(min_mhz, max_mhz)) [[unlikely]] return XeHpgStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  if (shared_.size() < kSlpcSharedBytes || load32(kSlpcStateOffset) != kSlpcRunning) [[unlikely]] return XeHpgStatus::NotReady;
  return limits_locked(min_mhz, max_mhz);
}

XeHpgStatus XeHpgSlpc::set_power_profile(PowerProfile profile) {
  kernel::ScopedMutex lock(mutex_);
  if (shared_.size() < kSlpcSharedBytes || load32(kSlpcStateOffset) != kSlpcRunning) [[unlikely]] return XeHpgStatus::NotReady;
  return set_parameter(kSlpcParamPowerProfile, static_cast<uint32_t>(profile));
}

XeHpgStatus XeHpgSlpc::soft_limits(uint32_t* min_mhz, uint32_t* max_mhz) {
  *min_mhz = *max_mhz = 0;
  kernel::ScopedMutex lock(mutex_);
  if (shared_.size() < kSlpcSharedBytes || load32(kSlpcStateOffset) != kSlpcRunning) [[unlikely]] return XeHpgStatus::NotReady;
  const uint32_t args[] = {shared_ggtt_, 0};
  const XeHpgStatus s = request(kSlpcEventQueryTaskState, ArrayView<const uint32_t>(args));
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  const uint32_t freq = load32(kSlpcTaskFreqOffset);
  *max_mhz = ratio_third_mhz(freq & 0xFFu);
  *min_mhz = ratio_third_mhz((freq >> 8) & 0xFFu);
  return XeHpgStatus::Ok;
}

// ---------------------------------------------------------------- 15.3 power gating

uint32_t powergate_value(const XeHpgEngineList& engines) {
  uint32_t value = 0;
  for (const XeHpgEngine& e : engines.view()) {
    switch (e.engine_class) {
      case intel_mem::EngineClass::Render:
      case intel_mem::EngineClass::Compute: value |= kPgRender; break;
      case intel_mem::EngineClass::Video:
        value |= kPgMedia | (1u << (3 + 2 * e.instance)) | (1u << (4 + 2 * e.instance));
        break;
      case intel_mem::EngineClass::VideoEnhance: value |= kPgMedia; break;
      default: break;
    }
  }
  return value;
}

XeHpgStatus enable_power_gating(intel_mem::IntelMemUncore& uncore, const XeHpgEngineList& engines, bool guc_manages) {
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (hold.status() != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(hold.status());
  uint32_t probe = 0;
  XeHpgStatus s = gt_read(uncore, kPowergateEnable, &probe);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if (!guc_manages) {
    if ((s = gt_write(uncore, kMediaPgHysteresis, kPgHysteresisValue)) != XeHpgStatus::Ok) [[unlikely]] return s;
    if ((s = gt_write(uncore, kRenderPgHysteresis, kPgHysteresisValue)) != XeHpgStatus::Ok) [[unlikely]] return s;
  }
  return gt_write(uncore, kPowergateEnable, powergate_value(engines));
}

XeHpgStatus disable_power_gating(intel_mem::IntelMemUncore& uncore) {
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (hold.status() != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(hold.status());
  return gt_write(uncore, kPowergateEnable, 0);
}

XeHpgStatus read_powergate_status(intel_mem::IntelMemUncore& uncore, PowergateStatus* out) {
  *out = PowergateStatus{};
  uint32_t value = 0;
  const XeHpgStatus s = gt_read(uncore, kPowergateStatus, &value);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  out->render_awake = (value & (1u << 1)) != 0;
  out->media_slices_awake = static_cast<uint8_t>((value & 1u) | (((value >> 2) & 0x7u) << 1));
  out->gsc_awake = (value & (1u << 8)) != 0;
  return XeHpgStatus::Ok;
}

bool media_slice_of(intel_mem::EngineClass engine_class, uint32_t instance, uint32_t* slice) {
  if (engine_class == intel_mem::EngineClass::Video && instance < 8) {
    *slice = instance / 2;
    return true;
  }
  if (engine_class == intel_mem::EngineClass::VideoEnhance && instance < 4) {
    *slice = instance;
    return true;
  }
  return false;
}

// ---------------------------------------------------------------- 15.6 hardware monitoring

XeHpgHwmon::XeHpgHwmon(const XeHpgIdentity& identity, driver::IRegisterSpace& bar0, intel_mem::IntelMemPcode* pcode)
    : identity_(identity), bar0_(bar0), pcode_(pcode) {}

XeHpgStatus XeHpgHwmon::supported() const {
  if (!identity_.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!facts(identity_.family()).hwmon) [[unlikely]] return XeHpgStatus::Unsupported;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgHwmon::read(uint32_t offset, uint32_t* value) {
  const XeHpgStatus s = supported();
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  *value = bar0_.read32(offset);
  if (*value == kAllOnes) [[unlikely]] return XeHpgStatus::Dead;
  return XeHpgStatus::Ok;
}

uint64_t XeHpgHwmon::window_ms(uint32_t rapl, uint8_t time_shift) {
  const uint64_t x = (rapl >> 22) & 0x3u, y = (rapl >> 17) & 0x1Fu;
  return (((4u | x) << y) * 1000) >> (time_shift + 2);
}

XeHpgStatus XeHpgHwmon::read_units(HwmonUnits* out) {
  *out = HwmonUnits{};
  uint32_t value = 0;
  const XeHpgStatus s = read(kPackagePowerSkuUnit, &value);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  out->power_shift = static_cast<uint8_t>(value & 0xFu);
  out->energy_shift = static_cast<uint8_t>((value >> 8) & 0x1Fu);
  out->time_shift = static_cast<uint8_t>((value >> 16) & 0xFu);
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgHwmon::read_power_sku(PowerSku* out) {
  *out = PowerSku{};
  HwmonUnits units;
  XeHpgStatus s = read_units(&units);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  uint32_t low = 0, high = 0;
  if ((s = read(kPackagePowerSku, &low)) != XeHpgStatus::Ok) [[unlikely]] return s;
  if ((s = read(kPackagePowerSku + 4, &high)) != XeHpgStatus::Ok) [[unlikely]] return s;
  const uint64_t sku = (uint64_t{high} << 32) | low;
  out->tdp_uw = power_uw(sku & 0x7FFFu, units.power_shift);
  out->min_uw = power_uw((sku >> 16) & 0x7FFFu, units.power_shift);
  out->max_uw = power_uw((sku >> 32) & 0x7FFFu, units.power_shift);
  out->max_window_raw = static_cast<uint32_t>((sku >> 48) & 0x7Fu);
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgHwmon::energy_uj(uint64_t* out) {
  *out = 0;
  HwmonUnits units;
  XeHpgStatus s = read_units(&units);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  kernel::ScopedMutex lock(mutex_);
  const uint32_t raw = bar0_.read32(kPackageEnergyStatus);
  // All-ones is a valid counter value once in 2^32 ticks; a dead device also fails the unit read above, which is what is checked.
  if (!energy_started_) {
    energy_started_ = true;
    energy_last_ = raw;
  }
  energy_ticks_ += static_cast<uint32_t>(raw - energy_last_);   // the 32-bit difference survives one wrap
  energy_last_ = raw;
  const unsigned __int128 uj = (static_cast<unsigned __int128>(energy_ticks_) * 1'000'000) >> units.energy_shift;
  *out = uj > UINT64_MAX ? UINT64_MAX : static_cast<uint64_t>(uj);
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgHwmon::package_temperature_mc(int32_t* out) {
  *out = 0;
  uint32_t value = 0;
  const XeHpgStatus s = read(kPackageTemperature, &value);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  *out = static_cast<int32_t>(value & 0xFFu) * 1000;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgHwmon::vram_temperature_mc(int32_t* out) {
  *out = 0;
  uint32_t value = 0;
  const XeHpgStatus s = read(kVramTemperature, &value);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  *out = static_cast<int32_t>(value & 0xFFu) * 1000;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgHwmon::gt_voltage_uv(uint32_t* out) {
  *out = 0;
  uint32_t value = 0;
  const XeHpgStatus s = read(kGtPerfStatus, &value);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  *out = (value & 0x7FFu) * 2500;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgHwmon::read_power_limit(PowerLimit* out) {
  *out = PowerLimit{};
  HwmonUnits units;
  XeHpgStatus s = read_units(&units);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  uint32_t value = 0;
  if ((s = read(kPackageRaplLimit, &value)) != XeHpgStatus::Ok) [[unlikely]] return s;
  out->raw = value;
  out->limit_uw = power_uw(value & kRaplLimitMask, units.power_shift);
  out->enabled = (value & kRaplEnable) != 0;
  out->window_ms = window_ms(value, units.time_shift);
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgHwmon::write_power_limit(uint64_t limit_uw, bool enable) {
  HwmonUnits units;
  XeHpgStatus s = read_units(&units);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if (limit_uw > (UINT64_MAX >> 16)) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t value = (limit_uw << units.power_shift) / 1'000'000;
  if (value > kRaplLimitMask) [[unlikely]] return XeHpgStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  uint32_t old = 0;
  if ((s = read(kPackageRaplLimit, &old)) != XeHpgStatus::Ok) [[unlikely]] return s;
  const uint32_t next = (old & ~(kRaplLimitMask | kRaplEnable)) | static_cast<uint32_t>(value) | (enable ? kRaplEnable : 0u);
  bar0_.write32(kPackageRaplLimit, next);
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgHwmon::read_i1(I1Limit* out) {
  *out = I1Limit{};
  XeHpgStatus s = supported();
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if (!pcode_) [[unlikely]] return XeHpgStatus::Unsupported;
  uint32_t data = 0;
  if ((s = IntelXeHpgGu::read_i1_limit(*pcode_, &data)) != XeHpgStatus::Ok) [[unlikely]] return s;
  out->watts = (data & (1u << 31)) != 0;
  out->milli = ((data & 0xFFFFu) * 1000) >> 6;   // 10.6 fixed point
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgHwmon::write_i1(const I1Limit& limit) {
  XeHpgStatus s = supported();
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if (!pcode_) [[unlikely]] return XeHpgStatus::Unsupported;
  const uint64_t fixed = (uint64_t{limit.milli} << 6) / 1000;
  if (fixed > 0xFFFFu) [[unlikely]] return XeHpgStatus::BadArgument;
  return IntelXeHpgGu::write_i1_limit(*pcode_, static_cast<uint32_t>(fixed) | (limit.watts ? (1u << 31) : 0u));
}

}  // namespace hardware::intel_xehpg
