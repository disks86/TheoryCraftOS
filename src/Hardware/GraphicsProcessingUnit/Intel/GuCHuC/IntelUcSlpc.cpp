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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSlpc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWorkarounds.hpp"

namespace hardware::intel_uc {

namespace {
constexpr uint32_t slpc_arg0(uint8_t event, uint32_t argc) { return (uint32_t{event} << 8) | argc; }
constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
}  // namespace

const char* uc_slpc_status_name(UcSlpcStatus status) {
  switch (status) {
    case UcSlpcStatus::Ok: return "ok";
    case UcSlpcStatus::OutOfMemory: return "out of memory";
    case UcSlpcStatus::Transport: return "CT request failed";
    case UcSlpcStatus::NotRunning: return "SLPC not running";
    case UcSlpcStatus::StartTimeout: return "SLPC did not start";
    case UcSlpcStatus::OutOfRange: return "frequency outside RPn..RP0";
    case UcSlpcStatus::ShutdownTimeout: return "SLPC did not stop";
    case UcSlpcStatus::FrequencyTimeout: return "the frequency did not drop";
    case UcSlpcStatus::NotSupported: return "not supported";
  }
  return "?";
}

UcSlpcLimits uc_slpc_decode_freq(uint32_t word) {
  UcSlpcLimits l;
  l.max_unslice_mhz = uc_ratio_to_mhz(word & 0xFF);
  l.min_unslice_mhz = uc_ratio_to_mhz((word >> 8) & 0xFF);
  l.max_slice_mhz = uc_ratio_to_mhz((word >> 16) & 0xFF);
  l.min_slice_mhz = uc_ratio_to_mhz((word >> 24) & 0xFF);
  return l;
}

UcSlpc::UcSlpc(UcCtChannel& ct, IUcGgtt& ggtt, driver::ITimeSource& time, const UcPlatform& platform, const UcVersion& guc_release, uint64_t ggtt_floor,
               uint64_t ggtt_top)
    : ct_(ct), ggtt_(ggtt), time_(time), platform_(platform), release_(guc_release), floor_(ggtt_floor), top_(ggtt_top) {}

void UcSlpc::release() {
  shared_.release();
  words_ = UcSharedDwords();
}

uint32_t UcSlpc::global_state() const {
  if (!words_.valid()) return abi::kSlpcStateNotRunning;
  shared_.device_wrote(words_.subview(0, 4).bytes());
  UcSharedDwords::consume_fence();
  return words_.load(kSlpcHeaderGlobalState / 4);
}

bool UcSlpc::running() const { return global_state() == abi::kSlpcStateRunning; }

bool UcSlpc::wait_state(uint32_t state, uint64_t timeout_us, uint64_t first_poll_us, bool doubling) {
  const uint64_t start = time_.now_us();
  uint64_t step = first_poll_us;
  for (;;) {
    if (global_state() == state) return true;
    if (time_.now_us() - start >= timeout_us) return false;
    time_.delay_us(step);
    if (doubling) step *= 2;
  }
}

UcSlpcStatus UcSlpc::event_fast(uint8_t event, ArrayView<const uint32_t> args) {
  uint32_t message[2 + 2] = {hxg_request(HxgType::FastRequest, abi::kActionHost2gucPcSlpcRequest), slpc_arg0(event, static_cast<uint32_t>(args.size()))};
  uint32_t n = 2;
  for (const uint32_t arg : args) message[n++] = arg;
  return ct_.send_fast(ArrayView<const uint32_t>(message, n), 0) == UcCtStatus::Ok ? UcSlpcStatus::Ok : UcSlpcStatus::Transport;
}

UcSlpcStatus UcSlpc::set_parameter(uint8_t id, uint32_t value) {
  if (!running()) [[unlikely]] return UcSlpcStatus::NotRunning;
  const uint32_t args[2] = {id, value};
  return event_fast(abi::kSlpcEventParameterSet, ArrayView<const uint32_t>(args, 2));
}

UcSlpcStatus UcSlpc::unset_parameter(uint8_t id) {
  if (!running()) [[unlikely]] return UcSlpcStatus::NotRunning;
  const uint32_t args[1] = {id};
  return event_fast(abi::kSlpcEventParameterUnset, ArrayView<const uint32_t>(args, 1));
}

UcSlpcStatus UcSlpc::query(UcSlpcLimits* limits, uint32_t* task_status) {
  if (!running()) [[unlikely]] return UcSlpcStatus::NotRunning;
  const uint32_t message[4] = {hxg_request(HxgType::Request, abi::kActionHost2gucPcSlpcRequest), slpc_arg0(abi::kSlpcEventQueryTaskState, 2),
                               static_cast<uint32_t>(shared_.ggtt()), 0};
  UcCtReply reply;
  if (ct_.send_blocking(ArrayView<const uint32_t>(message, 4), ArrayView<uint32_t>(), &reply) != UcCtStatus::Ok) [[unlikely]]
    return UcSlpcStatus::Transport;
  shared_.device_wrote(words_.subview(kSlpcTaskStatus / 4, 2).bytes());
  UcSharedDwords::consume_fence();
  if (task_status) *task_status = words_.load(kSlpcTaskStatus / 4);
  *limits = uc_slpc_decode_freq(words_.load(kSlpcTaskFreq / 4));
  return UcSlpcStatus::Ok;
}

UcSlpcStatus UcSlpc::apply_min(uint32_t mhz) {
  // IGNORE_EFFICIENT_FREQUENCY first: 1 when the new minimum is below RPe.
  UcSlpcStatus status = set_parameter(abi::kSlpcParamIgnoreEfficientFrequency, mhz < fused_.rpe_mhz ? 1u : 0u);
  if (status == UcSlpcStatus::Ok) status = set_parameter(abi::kSlpcParamGlobalMinGtUnsliceFreqMhz, mhz);
  if (status == UcSlpcStatus::Ok) min_mhz_ = mhz;
  return status;
}

UcSlpcStatus UcSlpc::apply_max(uint32_t mhz) {
  const UcSlpcStatus status = set_parameter(abi::kSlpcParamGlobalMaxGtUnsliceFreqMhz, mhz);
  if (status == UcSlpcStatus::Ok) max_mhz_ = mhz;
  return status;
}

UcSlpcStatus UcSlpc::set_min(uint32_t mhz) {
  if (mhz < fused_.rpn_mhz || mhz > fused_.rp0_mhz) [[unlikely]] return UcSlpcStatus::OutOfRange;
  const UcSlpcStatus status = apply_min(mhz);
  if (status == UcSlpcStatus::Ok && wa_capped_) saved_min_ = mhz;   // what finish_load() puts back
  return status;
}

UcSlpcStatus UcSlpc::set_max(uint32_t mhz) {
  if (mhz < fused_.rpn_mhz || mhz > fused_.rp0_mhz) [[unlikely]] return UcSlpcStatus::OutOfRange;
  const UcSlpcStatus status = apply_max(mhz);
  if (status == UcSlpcStatus::Ok && wa_capped_) saved_max_ = mhz;
  return status;
}

UcSlpcStatus UcSlpc::start(const UcFusedFrequencies& fused, const UcSlpcOptions& options) {
  fused_ = fused;
  wa_capped_ = l2_capped_ = slow_start_ = false;
  auto in_range = [&](uint32_t mhz) { return mhz == 0 || (mhz >= fused.rpn_mhz && mhz <= fused.rp0_mhz); };
  if (fused.rp0_mhz == 0 || fused.rpn_mhz > fused.rp0_mhz || !in_range(options.user_min_mhz) || !in_range(options.user_max_mhz)) [[unlikely]]
    return UcSlpcStatus::OutOfRange;
  if (!shared_.valid()) {
    if (!shared_.allocate(ggtt_, kSlpcSharedBytes, UcMemoryPlace::System, floor_, top_)) [[unlikely]] return UcSlpcStatus::OutOfMemory;
    words_ = UcSharedDwords(shared_.cpu().first(kSlpcSharedBytes));
  }
  // 1. Zero, size.
  words_.fill(0, kSlpcSharedBytes / 4, 0);
  words_.store(kSlpcHeaderSize / 4, kSlpcSharedBytes);
  UcSharedDwords::publish_fence();
  shared_.cpu_wrote(shared_.cpu().first(kSlpcSharedBytes));
  // 2. Reset event; "running" within 5 ms, or within 1 s more.
  const uint32_t args[2] = {static_cast<uint32_t>(shared_.ggtt()), 0};
  if (event_fast(abi::kSlpcEventReset, ArrayView<const uint32_t>(args, 2)) != UcSlpcStatus::Ok) [[unlikely]] return UcSlpcStatus::Transport;
  if (!wait_state(abi::kSlpcStateRunning, kSlpcStartFirstWaitUs, kSlpcStatePollUs, false)) {
    slow_start_ = true;
    if (!wait_state(abi::kSlpcStateRunning, kSlpcStartMoreWaitUs, kSlpcStatePollUs, false)) [[unlikely]] return UcSlpcStatus::StartTimeout;
  }
  UcSlpcStatus status = UcSlpcStatus::Ok;
  auto step = [&](UcSlpcStatus s) {
    if (status == UcSlpcStatus::Ok) status = s;
  };
  // 3. Panther Lake: no duty-cycle control; IBC version 3 on the primary GT with GuC 70.48+.
  if (platform_.platform == UcPlatformId::PantherLake) {
    step(set_parameter(abi::kSlpcParamTaskEnableDcc, 0));
    step(set_parameter(abi::kSlpcParamTaskDisableDcc, 1));
    if (!platform_.media_gt && uc_version_at_least(release_, 70, 48)) step(set_parameter(abi::kSlpcParamSetIbcVersion, 3));
  }
  // 4. The GuC's soft limits, clamped to RP0.
  UcSlpcLimits limits;
  step(query(&limits));
  if (status != UcSlpcStatus::Ok) [[unlikely]] return status;
  min_mhz_ = limits.min_unslice_mhz;
  max_mhz_ = limits.max_unslice_mhz;
  if (max_mhz_ > fused.rp0_mhz) step(apply_max(fused.rp0_mhz));
  if (min_mhz_ > fused.rp0_mhz) step(apply_min(fused.rp0_mhz));
  // 5. Battlemage and Crescent Island primary GT, Battlemage G21 both GTs: at least 1200 MHz.
  const bool bmg_min = (!platform_.media_gt && (platform_.platform == UcPlatformId::Battlemage || platform_.platform == UcPlatformId::CrescentIsland)) ||
                       uc_wa_14022085890(platform_);
  if (bmg_min && min_mhz_ < kSlpcBmgMinMhz) step(apply_min(min_u32(kSlpcBmgMinMhz, fused.rp0_mhz)));
  // 6. The user's limits.
  if (options.user_max_mhz) step(apply_max(options.user_max_mhz));
  if (options.user_min_mhz) step(apply_min(options.user_min_mhz));
  // 7. Wa_22019338487: caps until the driver has loaded.
  if (uc_wa_22019338487(platform_)) {
    saved_min_ = min_mhz_;
    saved_max_ = max_mhz_;
    const uint32_t cap = uc_frequency_cap_mhz(platform_, fused);
    step(apply_max(min_u32(fused.rp0_mhz, cap)));
    step(apply_min(min_u32(fused.rpe_mhz, cap)));
    wa_capped_ = status == UcSlpcStatus::Ok;
  }
  // 8. Compute-optimised strategy, power profile.
  step(set_parameter(abi::kSlpcParamStrategies, 1));
  step(set_parameter(abi::kSlpcParamPowerProfile, options.power_profile));
  return status;
}

UcSlpcStatus UcSlpc::finish_load() {
  if (!wa_capped_) return UcSlpcStatus::Ok;
  // Maximum first, so that the minimum never passes it on the way.
  UcSlpcStatus status = apply_max(saved_max_);
  if (status == UcSlpcStatus::Ok) status = apply_min(saved_min_);
  if (status == UcSlpcStatus::Ok) wa_capped_ = false;
  return status;
}

UcSlpcStatus UcSlpc::shutdown() {
  if (!shared_.valid()) [[unlikely]] return UcSlpcStatus::NotRunning;
  const uint32_t args[2] = {static_cast<uint32_t>(shared_.ggtt()), 0};
  if (event_fast(abi::kSlpcEventShutdown, ArrayView<const uint32_t>(args, 2)) != UcSlpcStatus::Ok) [[unlikely]] return UcSlpcStatus::Transport;
  if (!wait_state(abi::kSlpcStateNotRunning, kSlpcShutdownWaitUs, kSlpcShutdownFirstPollUs, true)) [[unlikely]] return UcSlpcStatus::ShutdownTimeout;
  return UcSlpcStatus::Ok;
}

UcSlpcStatus UcSlpc::l2_flush_begin(driver::IRegisterSpace& gt) {
  if (!uc_wa_22019338487(platform_) || fused_.rp0_mhz <= kSlpcL2FlushCapMhz || l2_capped_) return UcSlpcStatus::Ok;
  l2_saved_max_ = max_mhz_;
  if (max_mhz_ > kSlpcL2FlushCapMhz) {
    const UcSlpcStatus status = apply_max(kSlpcL2FlushCapMhz);
    if (status != UcSlpcStatus::Ok) [[unlikely]] return status;
  }
  l2_capped_ = true;
  const uint64_t start = time_.now_us();
  while (uc_actual_frequency_mhz(gt, platform_) > kSlpcL2FlushCapMhz) {
    if (time_.now_us() - start >= kSlpcL2FlushWaitUs) [[unlikely]] return UcSlpcStatus::FrequencyTimeout;
    time_.delay_us(kSlpcStatePollUs);
  }
  return UcSlpcStatus::Ok;
}

UcSlpcStatus UcSlpc::l2_flush_end() {
  if (!l2_capped_) return UcSlpcStatus::Ok;
  const UcSlpcStatus status = l2_saved_max_ != max_mhz_ ? apply_max(l2_saved_max_) : UcSlpcStatus::Ok;
  if (status == UcSlpcStatus::Ok) l2_capped_ = false;
  return status;
}

UcSlpcStatus UcSlpc::setup_gucrc(bool firmware) {
  if (platform_.platform == UcPlatformId::Pvc) return UcSlpcStatus::NotSupported;
  if (firmware && !running()) [[unlikely]] return UcSlpcStatus::NotRunning;
  const uint32_t message[2] = {hxg_request(HxgType::FastRequest, abi::kActionHost2gucSetupPcGucrc), firmware ? 1u : 0u};
  return ct_.send_fast(ArrayView<const uint32_t>(message, 2), 0) == UcCtStatus::Ok ? UcSlpcStatus::Ok : UcSlpcStatus::Transport;
}

}  // namespace hardware::intel_uc
