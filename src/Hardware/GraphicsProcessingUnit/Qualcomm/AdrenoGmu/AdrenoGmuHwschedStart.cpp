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
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwschedStart.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuThermal.hpp"

namespace hardware::adreno_gmu {

// The state transitions start_hwsched() and boot_gpu_hwsched() make (kept out of the public interface).
struct WarmbootAccess {
  static void set_queried(AdrenoGmuWarmboot& w, bool enabled) {
    w.queried_ = true;
    w.enabled_ = enabled;
  }
  static void set_gmu_init_done(AdrenoGmuWarmboot& w) { w.gmu_init_done_ = true; }
  static void set_gpu_boot_done(AdrenoGmuWarmboot& w) { w.gpu_boot_done_ = true; }
};

namespace {

constexpr uint32_t kWarmbootSupported = 1;   // GET_VALUE(GMU_WARMBOOT) reply value
constexpr uint32_t kLogEventAcdSubtype = 44;  // SET_VALUE(LOG_EVENT_ON, 44, 0) after the ACD table (Hfi.md 6)

class Sequence {
 public:
  Sequence(AdrenoGmuHfiChannel& channel, HwschedStartReport& report) : channel_(channel), report_(report) {}

  // Sends a built message and waits; records the failing id.
  [[nodiscard]] bool send(uint32_t id, bool built, const HfiPayload& payload, HfiReply* reply = nullptr) {
    if (!built) [[unlikely]] return fail(id, HfiResult::BadMessage);
    const HfiResult result = channel_.send(id, payload, reply);
    if (result != HfiResult::Ok) [[unlikely]] return fail(id, result);
    return true;
  }
  [[nodiscard]] bool feature(uint32_t feature, uint32_t enable, uint32_t data) {
    return send(kHfiFeatureCtrl, build_feature_ctrl(feature, enable, data, &payload_), payload_);
  }
  [[nodiscard]] bool fail(uint32_t id, HfiResult result) {
    report_.result = result;
    report_.failed_message = id;
    return false;
  }
  HfiPayload& payload() { return payload_; }

 private:
  AdrenoGmuHfiChannel& channel_;
  HwschedStartReport& report_;
  HfiPayload payload_;
};

[[nodiscard]] bool send_warmboot(Sequence& sequence, WarmbootOp op, const AdrenoGmuWarmboot::Scratch& scratch) {
  HfiPayload& p = sequence.payload();
  return sequence.send(kHfiWarmbootCmd, build_warmboot_cmd(kWarmbootVersion, op, scratch.gmu_address, scratch.bytes, &p), p);
}

[[nodiscard]] bool default_votes(Sequence& sequence, const HwschedStartInput& input) {
  if (!input.default_votes) return true;
  HfiPayload& p = sequence.payload();
  return sequence.send(kHfiGxBwPerfVote, build_gx_bw_perf_vote(input.default_perf_index, input.default_bandwidth_word, &p), p);
}

// Steps 5 and 6 (tables and feature controls).
[[nodiscard]] bool tables_and_features(AdrenoGmuHfiChannel& channel, Sequence& sequence, const ChipInfo& chip, const HwschedStartInput& input,
                                       HwschedStartReport& report) {
  HfiPayload& p = sequence.payload();
  const PerfTableForm form = perf_table_form(chip);
  if (!sequence.send(perf_table_message(form), build_perf_table(form, input.perf, &p), p)) [[unlikely]] return false;
  if (!sequence.send(kHfiBwTable, build_bw_table(*input.bandwidth, &p), p)) [[unlikely]] return false;
  if (input.gmu_dcvs) {
    if (!sequence.feature(kFeatureDcvs, 1, kDcvsAlgorithmHostParity)) [[unlikely]] return false;
    if (!sequence.send(kHfiTable, build_dcvs_data_table(*input.gmu_dcvs, &p), p)) [[unlikely]] return false;
    report.sent_gmu_dcvs = true;
    if (!input.gmu_dcvs->gmu_thresholds.empty()) {
      if (!sequence.send(kHfiTable, build_gmu_scaling_table(*input.gmu_dcvs, &p), p)) [[unlikely]] return false;
      report.sent_gmu_scaling = true;
    }
  }
  // Step 6.
  if (has_acd(*input.perf.gpu)) {
    if (!sequence.feature(kFeatureAcd, 1, 0)) [[unlikely]] return false;
    if (!sequence.send(kHfiAcd, build_acd_table(*input.perf.gpu, &p), p)) [[unlikely]] return false;
    if (!sequence.send(kHfiSetValue, build_set_value(kValueLogEventOn, kLogEventAcdSubtype, 0, &p), p)) [[unlikely]] return false;
    report.sent_acd = true;
  }
  if (input.bcl && !sequence.feature(kFeatureBcl, 1, input.bcl_data)) [[unlikely]] return false;
  if (chip.clx) {
    if (!sequence.feature(kFeatureClx, 1, 0)) [[unlikely]] return false;
    if (!sequence.send(kHfiClxTable, build_clx_table(*chip.clx, &p), p)) [[unlikely]] return false;
    report.sent_clx = true;
    if (chip.clx->limit_count != 0) {
      if (!sequence.feature(kFeatureIffPclx, 1, 0)) [[unlikely]] return false;
      if (!sequence.send(kHfiTable, build_limits_table(*chip.clx, &p), p)) [[unlikely]] return false;
      report.sent_limits = true;
    }
  }
  if (input.ifpc && !sequence.feature(kFeatureIfpc, 1, input.ifpc_hysteresis)) [[unlikely]] return false;
  if (input.minbw && !sequence.feature(kFeatureMinBw, 1, input.minbw_data)) [[unlikely]] return false;
  if (input.thermal) {
    const ThermalReport thermal = send_thermal_mitigation(channel, chip, input.slice_mask);
    if (thermal.result != HfiResult::Ok) [[unlikely]] return sequence.fail(thermal.failed_message, thermal.result);
    report.sent_thermal = thermal.sent;
  }
  if (!sequence.feature(kFeatureHwsched, 1, 0)) [[unlikely]] return false;
  if (input.kprof && !sequence.feature(kFeatureKprof, 1, 0)) [[unlikely]] return false;
  if (input.lsr && !sequence.feature(kFeatureLsr, 1, 0)) [[unlikely]] return false;
  if (input.perf_counters_in_use && !sequence.feature(kFeaturePerfNoRetain, 0, 0)) [[unlikely]] return false;
  if (input.dms) {
    HfiPayload dms;
    if (!build_feature_ctrl(kFeatureDms, 1, 0, &dms)) [[unlikely]] return sequence.fail(kHfiFeatureCtrl, HfiResult::BadMessage);
    const HfiResult result = channel.send(kHfiFeatureCtrl, dms);
    // "Not found" (HFI 2.5 status 8): the firmware has no DMS, which is not an error (Hfi.md 6).
    if (result == HfiResult::NotSupported) report.dms_missing = true;
    else if (result != HfiResult::Ok) [[unlikely]] return sequence.fail(kHfiFeatureCtrl, result);
  }
  if (input.bail_out_timer && !sequence.feature(kFeatureBailOutTimer, 1, 0)) [[unlikely]] return false;
  if (input.gmu_stats && !sequence.feature(kFeatureGmuStats, 1, input.gmu_stats_interval)) [[unlikely]] return false;
  for (const HfiValue& value : input.log_values)
    if (!sequence.send(kHfiSetValue, build_set_value(value.type, value.subtype, value.data, &p), p)) [[unlikely]] return false;
  if (!sequence.send(kHfiCoreFwStart, build_core_fw_start(&p), p)) [[unlikely]] return false;
  const struct {
    bool on;
    uint32_t feature;
  } kTail[] = {{input.hw_fence, kFeatureHwFence},       {input.preemption, kFeaturePreemption},
               {input.lpac, kFeatureLpac},              {input.aqe, kFeatureAqe},
               {input.soft_reset, kFeatureSoftReset},   {input.fast_context_destroy, kFeatureFastCtxDestroy},
               {input.dcvs_profile, kFeatureDcvsProfile}};
  for (const auto& tail : kTail)
    if (tail.on && !sequence.feature(tail.feature, 1, 0)) [[unlikely]] return false;
  return true;
}

// The input checks made before anything is sent.
[[nodiscard]] bool input_valid(const HwschedStartInput& input) {
  if (!input.bandwidth || !input.perf.gpu || !input.perf.gmu) [[unlikely]] return false;
  if (input.minbw && !input.ifpc) [[unlikely]] return false;   // MINBW only with IFPC (Hfi.md 6)
  if (input.ifpc && ((input.ifpc_hysteresis & 0xffff) < kIfpcMinimumHysteresis || input.ifpc_hysteresis > 0xffff)) [[unlikely]] return false;
  return true;
}

}  // namespace

uint32_t kgsl_bcl_data(const ChipInfo& chip) { return chip.chip == Chip::A840 ? kBclDataA840 : kBclDataDefault; }

HwschedStartReport start_hwsched(AdrenoGmuHfiChannel& channel, AdrenoGmuHwschedServer& server, AdrenoGmuWarmboot& warmboot,
                                 const ChipInfo& chip, const HwschedStartInput& input) {
  HwschedStartReport report;
  Sequence sequence(channel, report);
  const auto failed = [&]() -> HwschedStartReport& {
    channel.set_recording(false);
    warmboot.invalidate();
    server.stop();
    report.warmboot_enabled = warmboot.enabled();
    return report;
  };
  if (!input_valid(input)) [[unlikely]] {
    (void)sequence.fail(input.bandwidth ? kHfiPerfTable : kHfiBwTable, HfiResult::BadMessage);
    return failed();
  }
  // Serve the GMU's requests during every wait from here on (step 7 names START; the firmware may ask earlier).
  server.set_phase(AdrenoGmuHwschedServer::Phase::Starting);
  channel.set_recording(false);

  // Step 2: the warm-boot path (9.8): the firmware replays the recording.
  if (warmboot.possible()) {
    report.warm = true;
    if (!send_warmboot(sequence, WarmbootOp::ExecuteScratch, warmboot.gmu_init_scratch())) [[unlikely]] return failed();
    server.set_phase(AdrenoGmuHwschedServer::Phase::Running);
    if (!default_votes(sequence, input)) [[unlikely]] return failed();
    report.warmboot_enabled = true;
    return report;
  }

  // Step 3: on the first boot, ask whether the firmware can warm boot.
  if (input.warmboot_allowed && !warmboot.queried()) {
    HfiReply reply;
    HfiPayload& p = sequence.payload();
    if (!build_get_value(kValueGmuWarmboot, 0, &p)) [[unlikely]] return failed();
    const HfiResult result = channel.send(kHfiGetValue, p, &reply);
    if (result == HfiResult::NotSupported) WarmbootAccess::set_queried(warmboot, false);   // the firmware does not know the value
    else if (result != HfiResult::Ok) [[unlikely]] return (void)sequence.fail(kHfiGetValue, result), failed();
    else WarmbootAccess::set_queried(warmboot, reply.value == kWarmbootSupported);
  }
  const bool warm_enabled = input.warmboot_allowed && warmboot.enabled();
  warmboot.invalidate();   // set again once this boot's recordings are complete

  // Step 4: the scratch, then record everything until the GPU boot ends.
  if (warm_enabled) {
    if (!warmboot.gmu_init_scratch().valid() || !warmboot.gpu_boot_scratch().valid()) [[unlikely]] {
      return (void)sequence.fail(kHfiWarmbootCmd, HfiResult::BadMessage), failed();
    }
    channel.set_recording(true);
    if (!send_warmboot(sequence, WarmbootOp::SetScratch, warmboot.gmu_init_scratch())) [[unlikely]] return failed();
  }
  // Steps 5 and 6.
  if (!tables_and_features(channel, sequence, chip, input, report)) [[unlikely]] return failed();
  // Step 7: START, serving the GMU's requests until it is acknowledged.
  HfiPayload& p = sequence.payload();
  build_empty(&p);
  if (!sequence.send(kHfiStart, true, p)) [[unlikely]] return failed();
  // Step 8: the recorded second START, which the firmware does not execute now; a warm boot replays it.
  if (warm_enabled) {
    const HfiResult result = channel.send_flagged(kHfiStart, kHfiHeaderRecord | kHfiHeaderNop, ArrayView<const uint32_t>());
    if (result != HfiResult::Ok) [[unlikely]] return (void)sequence.fail(kHfiStart, result), failed();
  }
  // Step 9: interrupt-driven processing from now on, and the check that the recording took.
  server.set_phase(AdrenoGmuHwschedServer::Phase::Running);
  if (warm_enabled) {
    if (!send_warmboot(sequence, WarmbootOp::QueryScratch, warmboot.gmu_init_scratch())) [[unlikely]] return failed();
    WarmbootAccess::set_gmu_init_done(warmboot);
  }
  // Step 10.
  if (!default_votes(sequence, input)) [[unlikely]] return failed();
  report.warmboot_enabled = warm_enabled;
  return report;
}

HwschedGpuBootReport boot_gpu_hwsched(AdrenoGmuHfiChannel& channel, AdrenoGmuWarmboot& warmboot, IAdrenoGmuGpuBoot& gpu) {
  HwschedGpuBootReport report;
  HwschedStartReport scratch_report;
  Sequence sequence(channel, scratch_report);
  const auto finish = [&](bool ok) -> HwschedGpuBootReport& {
    channel.set_recording(false);
    if (!ok) [[unlikely]] {
      warmboot.invalidate();
      if (report.result == HfiResult::Ok) {
        report.result = scratch_report.result;
        report.failed_message = scratch_report.failed_message;
      }
    }
    return report;
  };
  if (warmboot.possible()) {
    report.warm = true;
    return finish(send_warmboot(sequence, WarmbootOp::ExecuteScratch, warmboot.gpu_boot_scratch()));
  }
  // Record the GPU boot only when the GMU half was recorded in this boot.
  const bool record = warmboot.enabled() && warmboot.gmu_init_recorded();
  if (record && !send_warmboot(sequence, WarmbootOp::SetScratch, warmboot.gpu_boot_scratch())) [[unlikely]] return finish(false);
  const HfiResult cp = gpu.initialize_cp(channel);
  if (cp != HfiResult::Ok) [[unlikely]] {
    report.result = cp;
    report.failed_message = kFailedCpInit;
    return finish(false);
  }
  if (record) {
    if (!send_warmboot(sequence, WarmbootOp::QueryScratch, warmboot.gpu_boot_scratch())) [[unlikely]] return finish(false);
    WarmbootAccess::set_gpu_boot_done(warmboot);
  }
  return finish(true);
}

}  // namespace hardware::adreno_gmu
