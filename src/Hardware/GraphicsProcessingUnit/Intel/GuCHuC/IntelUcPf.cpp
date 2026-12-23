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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPf.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"

namespace hardware::intel_uc {

namespace {

// errno numbers used as relay error codes (4.2) that the document's list does not name.
constexpr uint16_t kRelayErrnoRange = 34;            // ERANGE: a start index past the end
constexpr uint16_t kRelayErrnoConnRefused = 111;     // ECONNREFUSED: the debug test loop in a production build
constexpr uint16_t kRelayErrnoHwPoison = 133;        // EHWPOISON: the test loop's FAIL opcode
constexpr uint16_t kRelayErrnoNotSupported = 95;     // EOPNOTSUPP: a fast request or event the PF does not serve

constexpr uint32_t kTestloopBusyWindowUs = 2 * kRelayTimeoutUs;

// A KLV writer over `out` that remembers whether everything fit.
struct KlvWriter {
  ArrayView<uint32_t> out;
  uint32_t n = 0, klvs = 0;
  bool overflow = false;
  void put(uint16_t key, ArrayView<const uint32_t> value) {
    if (value.size() + 1 > out.size() - n) [[unlikely]] {
      overflow = true;
      return;
    }
    out[n++] = klv_header(key, static_cast<uint16_t>(value.size()));
    for (uint32_t word : value) out[n++] = word;
    ++klvs;
  }
  void put32(uint16_t key, uint32_t value) {
    const uint32_t v[1] = {value};
    put(key, ArrayView<const uint32_t>(v, 1));
  }
  void put64(uint16_t key, uint64_t value) {
    const uint32_t v[2] = {static_cast<uint32_t>(value), static_cast<uint32_t>(value >> 32)};
    put(key, ArrayView<const uint32_t>(v, 2));
  }
};

}  // namespace

const char* uc_pf_status_name(UcPfStatus status) {
  switch (status) {
    case UcPfStatus::Ok: return "ok";
    case UcPfStatus::BadVf: return "bad VF";
    case UcPfStatus::BadConfig: return "bad configuration";
    case UcPfStatus::NotSupported: return "not supported";
    case UcPfStatus::OutOfMemory: return "out of memory";
    case UcPfStatus::Transport: return "transport";
    case UcPfStatus::Rejected: return "rejected";
    case UcPfStatus::WrongPhase: return "wrong phase";
  }
  return "?";
}

uint16_t uc_vf_threshold_key(UcVfThreshold threshold) {
  constexpr uint16_t keys[kUcVfThresholds] = {abi::kKlvVfCfgThresholdCatErr,     abi::kKlvVfCfgThresholdEngineReset,
                                              abi::kKlvVfCfgThresholdPageFault,  abi::kKlvVfCfgThresholdH2gStorm,
                                              abi::kKlvVfCfgThresholdIrqStorm,   abi::kKlvVfCfgThresholdDoorbellStorm,
                                              abi::kKlvVfCfgThresholdMultiLrcCount};
  const uint32_t index = static_cast<uint32_t>(threshold);
  return index < kUcVfThresholds ? keys[index] : 0;
}

UcPfStatus uc_pf_build_vf_config(const UcVfProvisioning& vf, const UcPfBuildContext& context, ArrayView<uint32_t> out, uint32_t* dwords,
                                 uint32_t* klvs, uint16_t* bad_key) {
  *dwords = 0;
  *klvs = 0;
  *bad_key = 0;
  auto bad = [&](uint16_t key) {
    *bad_key = key;
    return UcPfStatus::BadConfig;
  };
  // --- Ranges (3.2)
  const uint64_t ggtt_align = context.ggtt_64k ? kUcGgtt64kAlignment : kUcGgttAlignment;
  if (vf.ggtt_size != 0) {
    if (vf.ggtt_start & (ggtt_align - 1)) [[unlikely]] return bad(abi::kKlvVfCfgGgttStart);
    if ((vf.ggtt_size & (ggtt_align - 1)) || vf.ggtt_size > UINT64_MAX - vf.ggtt_start) [[unlikely]] return bad(abi::kKlvVfCfgGgttSize);
  }
  if (vf.lmem_size != 0 && (!context.discrete || context.media_gt || (vf.lmem_size & (kUcLmttPageBytes - 1)))) [[unlikely]]
    return bad(abi::kKlvVfCfgLmemSize);
  if (vf.contexts > kUcVfMaxContexts || vf.first_context >= kUcGucIdSpace || vf.contexts > kUcGucIdSpace - vf.first_context) [[unlikely]]
    return bad(abi::kKlvVfCfgNumContexts);
  if (vf.doorbells > kUcVfMaxDoorbells || vf.first_doorbell >= kUcDoorbellSpace || vf.doorbells > kUcDoorbellSpace - vf.first_doorbell)
      [[unlikely]]
    return bad(abi::kKlvVfCfgNumDoorbells);
  if (vf.group_count > kUcMaxEngineGroups) [[unlikely]] return bad(abi::kKlvVfCfgEngineGroupExecQuantum);
  const uint32_t quanta = vf.group_count ? vf.group_count : 1;
  for (uint32_t i = 0; i < quanta; ++i) {
    const uint32_t q = vf.group_count ? vf.group_exec_quantum_ms[i] : vf.exec_quantum_ms;
    const uint32_t t = vf.group_count ? vf.group_preempt_timeout_us[i] : vf.preempt_timeout_us;
    if (q > kUcVfMaxExecQuantumMs) [[unlikely]]
      return bad(vf.group_count ? abi::kKlvVfCfgEngineGroupExecQuantum : abi::kKlvVfCfgExecQuantum);
    if (t > kUcVfMaxPreemptTimeoutUs) [[unlikely]]
      return bad(vf.group_count ? abi::kKlvVfCfgEngineGroupPreemptTimeout : abi::kKlvVfCfgPreemptTimeout);
  }
  if (static_cast<uint8_t>(vf.priority) > static_cast<uint8_t>(UcVfPriority::High)) [[unlikely]] return bad(abi::kKlvVfCfgSchedPriority);

  // --- The push (3.3 step 2)
  KlvWriter w{out};
  if (vf.ggtt_size != 0) {
    w.put64(abi::kKlvVfCfgGgttStart, vf.ggtt_start);
    w.put64(abi::kKlvVfCfgGgttSize, vf.ggtt_size);
  }
  if (vf.contexts != 0) w.put32(abi::kKlvVfCfgBeginContextId, vf.first_context);
  w.put32(abi::kKlvVfCfgNumContexts, vf.contexts);
  if (vf.doorbells != 0) w.put32(abi::kKlvVfCfgBeginDoorbellId, vf.first_doorbell);
  w.put32(abi::kKlvVfCfgNumDoorbells, vf.doorbells);
  if (vf.lmem_size != 0) w.put64(abi::kKlvVfCfgLmemSize, vf.lmem_size);
  if (vf.tile_mask != 0) w.put32(abi::kKlvVfCfgTileMask, vf.tile_mask);
  if (vf.group_count) {
    w.put(abi::kKlvVfCfgEngineGroupExecQuantum, ArrayView<const uint32_t>(vf.group_exec_quantum_ms, vf.group_count));
    w.put(abi::kKlvVfCfgEngineGroupPreemptTimeout, ArrayView<const uint32_t>(vf.group_preempt_timeout_us, vf.group_count));
  } else {
    w.put32(abi::kKlvVfCfgExecQuantum, vf.exec_quantum_ms);
    w.put32(abi::kKlvVfCfgPreemptTimeout, vf.preempt_timeout_us);
  }
  // The priority only when it is not what the GuC assumes: Normal under "schedule if idle", Low otherwise.
  const UcVfPriority default_priority = context.sched_if_idle ? UcVfPriority::Normal : UcVfPriority::Low;
  if (vf.priority != default_priority) w.put32(abi::kKlvVfCfgSchedPriority, static_cast<uint32_t>(vf.priority));
  for (uint32_t i = 0; i < kUcVfThresholds; ++i) {
    const UcVfThreshold threshold = static_cast<UcVfThreshold>(i);
    if (threshold == UcVfThreshold::MultiLrc && !uc_version_at_least(context.guc, 70, 53)) continue;
    w.put32(uc_vf_threshold_key(threshold), vf.thresholds[i]);
  }
  if (w.overflow) [[unlikely]] return bad(0);
  *dwords = w.n;
  *klvs = w.klvs;
  return UcPfStatus::Ok;
}

UcPfStatus uc_pf_build_vgt_policies(const UcVgtPolicies& policies, ArrayView<uint32_t> out, uint32_t* dwords, uint32_t* klvs) {
  *dwords = 0;
  *klvs = 0;
  if (policies.send_engine_groups) {
    if (policies.group_count > kUcMaxEngineGroups) [[unlikely]] return UcPfStatus::BadConfig;
    if (policies.group_count != 0 && (policies.classes == 0 || policies.classes > kUcMaxGucEngineClasses)) [[unlikely]]
      return UcPfStatus::BadConfig;
  }
  KlvWriter w{out};
  w.put32(abi::kKlvVgtPolicySchedIfIdle, policies.sched_if_idle ? 1 : 0);
  w.put32(abi::kKlvVgtPolicyAdverseSamplePeriod, policies.adverse_sample_period_ms);
  if (policies.send_engine_groups) {
    uint32_t masks[kUcMaxEngineGroups * kUcMaxGucEngineClasses] = {};
    uint32_t n = 0;
    for (uint32_t g = 0; g < policies.group_count; ++g) {
      for (uint32_t c = 0; c < policies.classes; ++c) masks[n++] = policies.group_masks[g][c];
    }
    w.put(abi::kKlvVgtPolicyEngineGroupConfig, ArrayView<const uint32_t>(masks, n));
  }
  w.put32(abi::kKlvVgtPolicyResetAfterVfSwitch, policies.reset_after_vf_switch ? 1 : 0);
  if (w.overflow) [[unlikely]] return UcPfStatus::BadConfig;
  *dwords = w.n;
  *klvs = w.klvs;
  return UcPfStatus::Ok;
}

bool uc_pf_fair_share(const UcPfResources& r, uint32_t vfs, uint32_t vf, UcVfProvisioning* out) {
  *out = UcVfProvisioning();
  if (vfs == 0 || vfs > kUcMaxVfs || vf == 0 || vf > vfs || r.ggtt_end <= r.ggtt_start || r.contexts > kUcGucIdSpace) [[unlikely]] return false;
  const uint64_t align = r.ggtt_64k ? kUcGgtt64kAlignment : kUcGgttAlignment;
  // Contexts.
  if (r.contexts <= kUcPfSpareContexts) [[unlikely]] return false;
  const uint32_t ctx_share = (r.contexts - kUcPfSpareContexts) / vfs;
  if (ctx_share == 0) [[unlikely]] return false;
  out->contexts = ctx_share < kUcVfMaxContexts ? ctx_share : kUcVfMaxContexts;
  out->first_context = kUcPfSpareContexts + (vf - 1) * ctx_share;
  // GGTT: from an aligned start, after the PF's spare.
  const uint64_t first = (r.ggtt_start + align - 1) & ~(align - 1);
  if (first >= r.ggtt_end || r.ggtt_end - first <= kUcPfSpareGgtt) [[unlikely]] return false;
  const uint64_t ggtt_share = ((r.ggtt_end - first - kUcPfSpareGgtt) / vfs) & ~(align - 1);
  if (ggtt_share == 0) [[unlikely]] return false;
  out->ggtt_start = first + kUcPfSpareGgtt + (vf - 1) * ggtt_share;
  out->ggtt_size = ggtt_share;
  // LMEM (discrete, primary GT): 2 MiB units.
  if (r.lmem != 0) {
    if (r.lmem <= kUcPfSpareLmem) [[unlikely]] return false;
    out->lmem_size = ((r.lmem - kUcPfSpareLmem) / vfs) & ~(kUcLmttPageBytes - 1);
    if (out->lmem_size == 0) [[unlikely]] return false;
  }
  out->doorbells = kUcPfSpareDoorbells;   // the automatic doorbell share is zero (doorbells only on request)
  return true;
}

// --- UcPfSriov

UcPfSriov::UcPfSriov(driver::IRegisterSpace& gt, driver::ITimeSource& time, UcCtChannel& ct, IUcGgtt& ggtt, IUcPfOwner& owner,
                     const UcPlatform& platform, const UcVersion& guc, uint64_t ggtt_floor, uint64_t ggtt_top, const UcPfOptions& options)
    : gt_(gt), time_(time), ct_(ct), ggtt_(ggtt), owner_(owner), platform_(platform), guc_(guc), floor_(ggtt_floor), top_(ggtt_top),
      options_(options), relay_(ct, time, UcRelay::Side::Pf) {
  relay_.set_service(this);
  relay_.set_disclose_errors(options.disclose_relay_errors);
}

UcPfStatus UcPfSriov::enable() {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  if (!uc_has_sriov(platform_) || options_.vfs == 0 || options_.vfs > kUcMaxVfs) [[unlikely]] return UcPfStatus::NotSupported;
  const sriov::UcRuntimeList* list = uc_runtime_list(platform_);
  if (!list) [[unlikely]] return UcPfStatus::NotSupported;
  // 4.4: read once, served as they are now.
  uint32_t count = 0;
  for (uint32_t i = 0; i < list->count; ++i) {
    runtime_offsets_[count] = uc_adjusted_offset(platform_, list->offsets[i]);
    runtime_values_[count] = gt_.read32(list->offsets[i]);
    ++count;
  }
  {
    kernel::ScopedMutex vf(vf_mutex_);
    runtime_count_ = count;
    runtime_ready_ = true;
  }
  // 3.4: on graphics IP 12.00 VFs may update their own GGTT entries only with GUEST_GTT_UPDATE_EN.
  if (platform_.graphics_ip == 1200 && !platform_.media_gt) {
    const uint32_t value = gt_.read32(kVirtualCtrlReg);
    if (!(value & kGuestGttUpdateEn)) gt_.write32(kVirtualCtrlReg, value | kGuestGttUpdateEn);
  }
  return UcPfStatus::Ok;
}

UcPfStatus UcPfSriov::send_klvs(uint16_t action, bool with_vfid, uint32_t vfid, ArrayView<const uint32_t> klvs, uint32_t count) {
  UcGgttAllocation memory;
  uint32_t message[5] = {};
  uint32_t n = 0;
  message[n++] = hxg_request(HxgType::Request, action);
  if (with_vfid) message[n++] = vfid;
  if (!klvs.empty()) {
    if (!memory.allocate(ggtt_, klvs.size() * 4, UcMemoryPlace::System, floor_, top_)) [[unlikely]] return UcPfStatus::OutOfMemory;
    const UcSharedDwords words(memory.cpu());
    for (uint32_t i = 0; i < klvs.size(); ++i) words.store(i, klvs[i]);
    UcSharedDwords::publish_fence();
    memory.cpu_wrote(words.subview(0, klvs.size()).bytes());
    message[n++] = static_cast<uint32_t>(memory.ggtt());
    message[n++] = static_cast<uint32_t>(memory.ggtt() >> 32);
  } else {
    message[n++] = 0;
    message[n++] = 0;
  }
  message[n++] = static_cast<uint32_t>(klvs.size());
  UcCtReply reply;
  const UcCtStatus status = ct_.send_blocking(ArrayView<const uint32_t>(message, n), ArrayView<uint32_t>(), &reply);
  ct_status_ = status;
  if (status != UcCtStatus::Ok) [[unlikely]] return UcPfStatus::Transport;
  applied_ = reply.data0;
  if (reply.data0 < count) [[unlikely]] return UcPfStatus::Rejected;
  return UcPfStatus::Ok;
}

UcPfStatus UcPfSriov::clear(uint32_t vfid) {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  if (vfid > options_.vfs) [[unlikely]] return UcPfStatus::BadVf;
  return send_klvs(abi::kActionPf2gucUpdateVfCfg, true, vfid, ArrayView<const uint32_t>(), 0);
}

UcPfStatus UcPfSriov::provision(uint32_t vfid, const UcVfProvisioning& vf) {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  if (vfid == 0 || vfid > options_.vfs) [[unlikely]] return UcPfStatus::BadVf;
  UcPfBuildContext context;
  context.discrete = platform_.discrete;
  context.media_gt = platform_.media_gt;
  context.ggtt_64k = uc_needs_64k_ggtt(platform_);
  context.sched_if_idle = sched_if_idle_;
  context.guc = guc_;
  uint32_t klvs[kUcVfConfigMaxDwords] = {};
  uint32_t dwords = 0, count = 0;
  const UcPfStatus built = uc_pf_build_vf_config(vf, context, ArrayView<uint32_t>(klvs, kUcVfConfigMaxDwords), &dwords, &count, &bad_key_);
  if (built != UcPfStatus::Ok) [[unlikely]] return built;
  const UcPfStatus cleared = send_klvs(abi::kActionPf2gucUpdateVfCfg, true, vfid, ArrayView<const uint32_t>(), 0);
  if (cleared != UcPfStatus::Ok) [[unlikely]] return cleared;
  return send_klvs(abi::kActionPf2gucUpdateVfCfg, true, vfid, ArrayView<const uint32_t>(klvs, dwords), count);
}

UcPfStatus UcPfSriov::provision_pf(uint64_t ggtt_start, uint64_t ggtt_size) {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  if ((ggtt_start | ggtt_size) & (kUcGgttAlignment - 1) || ggtt_size == 0 || ggtt_size > UINT64_MAX - ggtt_start) [[unlikely]] {
    bad_key_ = abi::kKlvVfCfgGgttSize;
    return UcPfStatus::BadConfig;
  }
  const uint32_t klvs[] = {klv_header(abi::kKlvVfCfgGgttStart, 2), static_cast<uint32_t>(ggtt_start), static_cast<uint32_t>(ggtt_start >> 32),
                           klv_header(abi::kKlvVfCfgGgttSize, 2),  static_cast<uint32_t>(ggtt_size),  static_cast<uint32_t>(ggtt_size >> 32)};
  return send_klvs(abi::kActionPf2gucUpdateVfCfg, true, 0, ArrayView<const uint32_t>(klvs, 6), 2);
}

UcPfStatus UcPfSriov::set_policies(const UcVgtPolicies& policies) {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  uint32_t klvs[kUcVgtPolicyMaxDwords] = {};
  uint32_t dwords = 0, count = 0;
  const UcPfStatus built = uc_pf_build_vgt_policies(policies, ArrayView<uint32_t>(klvs, kUcVgtPolicyMaxDwords), &dwords, &count);
  if (built != UcPfStatus::Ok) [[unlikely]] return built;
  const UcPfStatus sent = send_klvs(abi::kActionPf2gucUpdateVgtPolicy, false, 0, ArrayView<const uint32_t>(klvs, dwords), count);
  if (sent == UcPfStatus::Ok) sched_if_idle_ = policies.sched_if_idle;
  return sent;
}

bool UcPfSriov::on_event(uint16_t action, uint32_t, ArrayView<const uint32_t> payload) {
  if (relay_.on_event(action, payload)) return true;
  if (action == abi::kActionGuc2pfAdverseEvent) {
    // VFID, threshold key. Only counted (xe logs it).
    if (payload.size() < 2) [[unlikely]] return true;
    const uint32_t vfid = payload[0];
    const uint16_t key = static_cast<uint16_t>(payload[1]);
    if (vfid == 0 || vfid > kUcMaxVfs) [[unlikely]] return true;
    kernel::ScopedMutex hold(vf_mutex_);
    for (uint32_t i = 0; i < kUcVfThresholds; ++i) {
      if (uc_vf_threshold_key(static_cast<UcVfThreshold>(i)) == key) ++vf_[vfid].adverse[i];
    }
    return true;
  }
  return false;
}

uint32_t UcPfSriov::adverse_events(uint32_t vfid, UcVfThreshold threshold) const {
  const uint32_t index = static_cast<uint32_t>(threshold);
  if (vfid == 0 || vfid > kUcMaxVfs || index >= kUcVfThresholds) [[unlikely]] return 0;
  kernel::ScopedMutex hold(vf_mutex_);
  return vf_[vfid].adverse[index];
}

bool UcPfSriov::negotiated(uint32_t vfid, uint16_t* major, uint16_t* minor) const {
  if (vfid == 0 || vfid > kUcMaxVfs) [[unlikely]] return false;
  kernel::ScopedMutex hold(vf_mutex_);
  *major = vf_[vfid].relay_major;
  *minor = vf_[vfid].relay_minor;
  return (*major | *minor) != 0;
}

void UcPfSriov::forget(uint32_t vfid) {
  if (vfid == 0 || vfid > kUcMaxVfs) [[unlikely]] return;
  relay_.forget(vfid);
  kernel::ScopedMutex hold(vf_mutex_);
  vf_[vfid] = VfState();
}

// --- 4.3 Relay service
UcRelayAnswer UcPfSriov::serve(uint32_t origin, ArrayView<const uint32_t> message, ArrayView<uint32_t> response) {
  if (origin == 0 || origin > options_.vfs) [[unlikely]] return UcRelayAnswer::failure(abi::kSriovGucRelayErrorPermissionDenied);
  if (hxg_type(message[0]) != HxgType::Request) [[unlikely]] return UcRelayAnswer::failure(kRelayErrnoNotSupported);
  const uint16_t action = hxg_action(message[0]);
  if (action == abi::kSriovGucRelayActionVf2pfHandshake) return serve_handshake(origin, message, response);
  if (action == abi::kSriovGucRelayActionVf2pfQueryRuntime) return serve_runtime(origin, message, response);
  if (action >= abi::kSriovGucRelayActionDebugOnlyStart && action <= abi::kSriovGucRelayActionDebugOnlyEnd) {
    if (!options_.debug_relay) [[unlikely]] return UcRelayAnswer::failure(kRelayErrnoConnRefused);
    return serve_testloop(origin, message, response);
  }
  return UcRelayAnswer::failure(abi::kSriovGucRelayErrorInvalidRequestCode);
}

UcRelayAnswer UcPfSriov::serve_handshake(uint32_t vfid, ArrayView<const uint32_t> message, ArrayView<uint32_t> response) {
  if (message.size() != abi::kSriovVf2pfHandshakeRequestMsgLen) [[unlikely]] return UcRelayAnswer::failure(abi::kSriovGucRelayErrorMessageSize);
  if (hxg_request_data0(message[0]) != 0) [[unlikely]] return UcRelayAnswer::failure(abi::kSriovGucRelayErrorProtocolError);   // MBZ
  const uint32_t wanted_major = message[1] >> 16, wanted_minor = message[1] & 0xFFFF;
  uint16_t major = kRelayVersionMajor, minor = kRelayVersionMinor;   // base = latest = 1.0
  const bool any = wanted_major == 0 && wanted_minor == 0;
  if (!any && wanted_major <= kRelayVersionMajor) {
    if (wanted_major < kRelayVersionMajor || wanted_minor < kRelayVersionMinor) [[unlikely]]   // older than the base: refused
      return UcRelayAnswer::failure(abi::kSriovGucRelayErrorOperationNotPermitted);
    minor = static_cast<uint16_t>(wanted_minor < kRelayVersionMinor ? wanted_minor : kRelayVersionMinor);   // same major: common minor
  }
  // (A newer major than this PF's, or "any": this PF's latest.)
  {
    kernel::ScopedMutex hold(vf_mutex_);
    vf_[vfid].relay_major = major;
    vf_[vfid].relay_minor = minor;
  }
  response[0] = hxg_header(HxgOrigin::Host, HxgType::ResponseSuccess, 0);
  response[1] = uint32_t{major} << 16 | minor;
  return UcRelayAnswer::response(2);
}

UcRelayAnswer UcPfSriov::serve_runtime(uint32_t vfid, ArrayView<const uint32_t> message, ArrayView<uint32_t> response) {
  {
    kernel::ScopedMutex hold(vf_mutex_);
    if ((vf_[vfid].relay_major | vf_[vfid].relay_minor) == 0) [[unlikely]]   // available from relay ABI 1.0, after the handshake
      return UcRelayAnswer::failure(abi::kSriovGucRelayErrorPermissionDenied);
    if (!runtime_ready_) [[unlikely]] return UcRelayAnswer::failure(abi::kSriovGucRelayErrorNoDataAvailable);
  }
  if (message.size() > abi::kSriovVf2pfQueryRuntimeRequestMsgLen) [[unlikely]] return UcRelayAnswer::failure(abi::kSriovGucRelayErrorMessageSize);
  if (message.size() < abi::kSriovVf2pfQueryRuntimeRequestMsgLen) [[unlikely]] return UcRelayAnswer::failure(abi::kSriovGucRelayErrorProtocolError);
  const uint32_t max_pairs = static_cast<uint32_t>((response.size() < kRelayMaxDwords ? response.size() : kRelayMaxDwords) - 2) / 2;
  const uint32_t asked = hxg_request_data0(message[0]);
  const uint32_t limit = asked == abi::kSriovVf2pfQueryRuntimeNoLimit ? max_pairs : (asked < max_pairs ? asked : max_pairs);
  const uint32_t start = message[1];
  uint32_t total = 0;
  {
    kernel::ScopedMutex hold(vf_mutex_);
    total = runtime_count_;
  }
  if (start > total) [[unlikely]] return UcRelayAnswer::failure(kRelayErrnoRange);
  const uint32_t available = total - start;
  const uint32_t count = available < limit ? available : limit;
  response[0] = hxg_header(HxgOrigin::Host, HxgType::ResponseSuccess, count);
  response[1] = available - count;   // remaining
  for (uint32_t i = 0; i < count; ++i) {
    response[2 + 2 * i] = runtime_offsets_[start + i];
    response[3 + 2 * i] = runtime_values_[start + i];
  }
  return UcRelayAnswer::response(2 + 2 * count);
}

UcRelayAnswer UcPfSriov::serve_testloop(uint32_t vfid, ArrayView<const uint32_t> message, ArrayView<uint32_t> response) {
  constexpr uint16_t kTestloopAction = 0xDEB1;
  if (hxg_action(message[0]) != kTestloopAction) [[unlikely]] return UcRelayAnswer::failure(abi::kSriovGucRelayErrorInvalidRequestCode);
  const uint32_t opcode = hxg_request_data0(message[0]);
  // BUSY and RETRY are answered as such while the last reply is less than 2 x 2.5 s old (the first request starts that window).
  const uint64_t now = time_.now_us();
  bool busy = false;
  {
    kernel::ScopedMutex hold(vf_mutex_);
    VfState& vf = vf_[vfid];
    if (!vf.testloop_seen) {
      vf.testloop_seen = true;
      vf.testloop_last_us = now;
    }
    busy = now < vf.testloop_last_us + kTestloopBusyWindowUs;
    if (!busy) vf.testloop_last_us = now;
  }
  switch (opcode) {
    case abi::kSriovVfxpfTestloopOpcodeNop:
      response[0] = hxg_header(HxgOrigin::Host, HxgType::ResponseSuccess, 0);
      return UcRelayAnswer::response(1);
    case abi::kSriovVfxpfTestloopOpcodeBusy:
      if (busy) return UcRelayAnswer::busy();
      response[0] = hxg_header(HxgOrigin::Host, HxgType::ResponseSuccess, 0);
      return UcRelayAnswer::response(1);
    case abi::kSriovVfxpfTestloopOpcodeRetry:
      if (busy) return UcRelayAnswer::retry();
      response[0] = hxg_header(HxgOrigin::Host, HxgType::ResponseSuccess, 0);
      return UcRelayAnswer::response(1);
    case abi::kSriovVfxpfTestloopOpcodeEcho:
      if (message.size() > response.size()) [[unlikely]] return UcRelayAnswer::failure(abi::kSriovGucRelayErrorMessageSize);
      response[0] = hxg_header(HxgOrigin::Host, HxgType::ResponseSuccess, static_cast<uint32_t>(message.size()));
      for (uint32_t i = 1; i < message.size(); ++i) response[i] = message[i];
      return UcRelayAnswer::response(static_cast<uint32_t>(message.size()));
    case abi::kSriovVfxpfTestloopOpcodeFail:
      return UcRelayAnswer::failure(kRelayErrnoHwPoison);
    default:
      return UcRelayAnswer::failure(abi::kSriovGucRelayErrorInvalidRequestCode);
  }
}

}  // namespace hardware::intel_uc
