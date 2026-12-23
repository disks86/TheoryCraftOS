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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcVf.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWopcm.hpp"

namespace hardware::intel_uc {

const char* uc_vf_status_name(UcVfStatus status) {
  switch (status) {
    case UcVfStatus::Ok: return "ok";
    case UcVfStatus::NotVf: return "not a VF";
    case UcVfStatus::Transport: return "transport";
    case UcVfStatus::ResetTimeout: return "reset timeout";
    case UcVfStatus::ProtocolError: return "protocol error";
    case UcVfStatus::NoPackage: return "no package";
    case UcVfStatus::TooOld: return "too old";
    case UcVfStatus::RemoteChanged: return "remote changed";
    case UcVfStatus::NotProvisioned: return "not provisioned";
    case UcVfStatus::Overflow: return "overflow";
    case UcVfStatus::NoData: return "no data";
    case UcVfStatus::BadValue: return "bad value";
    case UcVfStatus::OutOfMemory: return "out of memory";
    case UcVfStatus::Ct: return "ct";
    case UcVfStatus::Relay: return "relay";
    case UcVfStatus::WrongPhase: return "wrong phase";
    case UcVfStatus::NoMemirq: return "no memirq";
    case UcVfStatus::Memirq: return "memirq";
    case UcVfStatus::NotSupported: return "not supported";
    case UcVfStatus::Owner: return "owner";
    case UcVfStatus::MigrationLoop: return "migration loop";
  }
  return "?";
}

UcVfGuc::UcVfGuc(const UcVfResources& resources, IUcVfOwner& owner, const UcPlatform& platform)
    : gt_(*resources.gt), time_(*resources.time), ggtt_(*resources.ggtt), memirq_(resources.memirq), owner_(owner), platform_(platform),
      mmio_(*resources.gt, *resources.time, platform) {}

UcVfStatus UcVfGuc::fail(UcVfStep step, UcVfStatus status) {
  failure_.step = step;
  return status;
}

UcVfStatus UcVfGuc::mmio_failed(UcVfStep step, UcMmioStatus status, const UcMmioReply& reply) {
  failure_.mmio = status;
  failure_.error = reply.error;
  failure_.hint = reply.hint;
  return fail(step, UcVfStatus::Transport);
}

UcVfStatus UcVfGuc::init() {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  if (running()) [[unlikely]] return UcVfStatus::WrongPhase;
  failure_ = UcVfFailure();
  if (!uc_has_sriov(platform_) || !uc_detect_vf(gt_)) [[unlikely]] return fail(UcVfStep::Detect, UcVfStatus::NotVf);
  // From graphics IP 12.50 the VF has no interrupt registers: memirq is its only interrupt source (7).
  if (uc_guc_uses_memirq(platform_) && (memirq_ == nullptr || !memirq_->valid())) [[unlikely]] return fail(UcVfStep::Detect, UcVfStatus::NoMemirq);
  UcVfStatus status = reset_guc_state();
  if (status == UcVfStatus::Ok) status = match_version();
  if (status == UcVfStatus::Ok) status = query_config();
  if (status == UcVfStatus::Ok) status = start_ct();
  if (status == UcVfStatus::Ok) status = relay_handshake();
  if (status == UcVfStatus::Ok) status = query_runtime();
  if (status != UcVfStatus::Ok) [[unlikely]] {
    if (ct_.has_value() && ct_->enabled()) (void)ct_->disable(true);
    if (relay_.has_value()) relay_->reset();
    return status;
  }
  __atomic_store_n(&running_, 1, __ATOMIC_RELEASE);
  return UcVfStatus::Ok;
}

void UcVfGuc::shutdown(bool tell_guc) {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  __atomic_store_n(&running_, 0, __ATOMIC_RELEASE);
  if (relay_.has_value()) relay_->reset();
  if (ct_.has_value() && ct_->enabled()) (void)ct_->disable(tell_guc);
}

// --- 2.1 Reset
UcVfStatus UcVfGuc::reset_guc_state() {
  const uint32_t request[] = {hxg_request(HxgType::Request, abi::kActionVf2gucVfReset)};
  UcMmioReply reply;
  for (uint32_t attempt = 0; attempt < kVfResetAttempts; ++attempt) {
    const UcMmioStatus status = mmio_.send(ArrayView<const uint32_t>(request, 1), &reply);
    if (status == UcMmioStatus::Ok) return UcVfStatus::Ok;
    if (status != UcMmioStatus::Lost && status != UcMmioStatus::BusyTimeout) [[unlikely]] return mmio_failed(UcVfStep::Reset, status, reply);
  }
  failure_.mmio = UcMmioStatus::Lost;
  return fail(UcVfStep::Reset, UcVfStatus::ResetTimeout);
}

// --- 2.2 Interface version
UcMmioStatus UcVfGuc::version_query(const UcVfAbiVersion& wanted, UcVfAbiVersion* found, UcMmioReply* reply) {
  UcVfAbiVersion ask = wanted;
  ask.patch = 0;   // (bits 7:0 of the request are zero)
  const uint32_t request[] = {hxg_request(HxgType::Request, abi::kActionVf2gucMatchVersion), uc_vf_abi_pack(ask)};
  const UcMmioStatus status = mmio_.send(ArrayView<const uint32_t>(request, 2), reply);
  if (status == UcMmioStatus::Ok) *found = uc_vf_abi_unpack(reply->response[1]);
  return status;
}

UcVfStatus UcVfGuc::match_version() {
  // A repeated handshake (after a reset or a migration) asks for exactly the version agreed the first time.
  const UcVfAbiVersion wanted = handshaken_ ? version_ : uc_vf_abi_wanted(platform_);
  const UcVfAbiVersion minimum = uc_vf_abi_wanted(platform_);
  UcVfAbiVersion found;
  UcMmioReply reply;
  const UcMmioStatus sent = version_query(wanted, &found, &reply);
  if (sent != UcMmioStatus::Ok) [[unlikely]] return mmio_failed(UcVfStep::Version, sent, reply);
  UcVfStatus result = UcVfStatus::Ok;
  if (handshaken_ && !(found == version_)) {
    result = UcVfStatus::RemoteChanged;
  } else if (found.major > wanted.major) {
    result = UcVfStatus::ProtocolError;
  } else if (found.major != wanted.major) {
    result = UcVfStatus::NoPackage;
  } else if (uc_vf_abi_compare(found, minimum) < 0) {
    result = UcVfStatus::TooOld;
  }
  if (result != UcVfStatus::Ok) [[unlikely]] {
    // Ask again with every field "any", to report what the GuC offers.
    UcVfAbiVersion offered;
    UcMmioReply any_reply;
    if (version_query(UcVfAbiVersion{}, &offered, &any_reply) == UcMmioStatus::Ok) failure_.offered = offered;
    return fail(UcVfStep::Version, result);
  }
  version_ = found;
  handshaken_ = true;
  return UcVfStatus::Ok;
}

// --- 2.3 Configuration
UcVfStatus UcVfGuc::query_klv(uint16_t key, uint32_t dwords, uint32_t* value) {
  failure_.key = key;
  const uint32_t request[] = {hxg_request(HxgType::Request, abi::kActionVf2gucQuerySingleKlv), key};
  UcMmioReply reply;
  const UcMmioStatus sent = mmio_.send(ArrayView<const uint32_t>(request, 2), &reply);
  if (sent != UcMmioStatus::Ok) [[unlikely]] return mmio_failed(UcVfStep::Config, sent, reply);
  if ((reply.data0 >> 16) & 0xFFF) [[unlikely]] return fail(UcVfStep::Config, UcVfStatus::ProtocolError);   // MBZ 27:16
  const uint32_t length = reply.data0 & 0xFFFF;
  if (length > dwords) [[unlikely]] return fail(UcVfStep::Config, UcVfStatus::Overflow);
  if (length < dwords) [[unlikely]] return fail(UcVfStep::Config, UcVfStatus::NoData);
  for (uint32_t i = 0; i < dwords; ++i) value[i] = reply.response[1 + i];
  return UcVfStatus::Ok;
}

UcVfStatus UcVfGuc::query_config() {
  UcVfConfig next;
  uint32_t v[2] = {};
  UcVfStatus status = query_klv(abi::kKlvVfCfgGgttStart, 2, v);
  if (status != UcVfStatus::Ok) [[unlikely]] return status;
  next.ggtt_start = v[0] | uint64_t{v[1]} << 32;
  status = query_klv(abi::kKlvVfCfgGgttSize, 2, v);
  if (status != UcVfStatus::Ok) [[unlikely]] return status;
  next.ggtt_size = v[0] | uint64_t{v[1]} << 32;
  if (next.ggtt_size == 0) [[unlikely]] return fail(UcVfStep::Config, UcVfStatus::NotProvisioned);
  const bool aligned = ((next.ggtt_start | next.ggtt_size) & (kUcGgttAlignment - 1)) == 0;
  if (!aligned || next.ggtt_size > UINT64_MAX - next.ggtt_start) [[unlikely]] return fail(UcVfStep::Config, UcVfStatus::BadValue);
  if (configured_ && next.ggtt_size != config_.ggtt_size) [[unlikely]] return fail(UcVfStep::Config, UcVfStatus::RemoteChanged);

  if (platform_.discrete && !platform_.media_gt) {
    status = query_klv(abi::kKlvVfCfgLmemSize, 2, v);
    if (status != UcVfStatus::Ok) [[unlikely]] return status;
    next.lmem_size = v[0] | uint64_t{v[1]} << 32;
    if (next.lmem_size == 0) [[unlikely]] return fail(UcVfStep::Config, UcVfStatus::NotProvisioned);
    if (configured_ && next.lmem_size != config_.lmem_size) [[unlikely]] return fail(UcVfStep::Config, UcVfStatus::RemoteChanged);
  }

  status = query_klv(abi::kKlvVfCfgNumContexts, 1, v);
  if (status != UcVfStatus::Ok) [[unlikely]] return status;
  next.contexts = v[0];
  status = query_klv(abi::kKlvVfCfgNumDoorbells, 1, v);
  if (status != UcVfStatus::Ok) [[unlikely]] return status;
  next.doorbells = v[0];
  if (configured_ && (next.contexts != config_.contexts || next.doorbells != config_.doorbells)) [[unlikely]]
    return fail(UcVfStep::Config, UcVfStatus::RemoteChanged);
  if (next.contexts == 0) [[unlikely]] return fail(UcVfStep::Config, UcVfStatus::NotProvisioned);

  if (uc_vf_abi_at_least(version_, 1, 26)) {
    status = query_klv(abi::kKlvGlobalCfgGroupSchedulingAvailable, 1, v);
    if (status != UcVfStatus::Ok) [[unlikely]] return status;
    if (v[0] > 1) [[unlikely]] return fail(UcVfStep::Config, UcVfStatus::BadValue);
    next.has_group_scheduling = true;
    next.group_scheduling = v[0] == 1;
  }
  if (uc_has_gmd_id(platform_) && uc_vf_abi_at_least(version_, 1, 2)) {
    // Not fatal (xe): without it the owner identifies the IP another way.
    if (query_klv(abi::kKlvGlobalCfgGmdId, 1, v) == UcVfStatus::Ok) {
      next.has_gmd_id = true;
      next.gmd_id = v[0];
    }
  }
  if (uc_vf_abi_at_least(version_, 1, 36)) {
    status = query_klv(abi::kKlvGlobalCfgNumPagingEngineInstances, 1, v);
    if (status != UcVfStatus::Ok) [[unlikely]] return status;
    next.has_paging_engines = true;
    next.paging_engines = v[0];
  }

  ggtt_shift_ = configured_ ? static_cast<int64_t>(next.ggtt_start - config_.ggtt_start) : 0;
  config_ = next;
  configured_ = true;
  failure_.key = 0;
  return UcVfStatus::Ok;
}

// --- 2.4 CT inside the VF's GGTT range
UcVfStatus UcVfGuc::start_ct() {
  const uint64_t floor = config_.ggtt_start;
  const uint64_t end = config_.ggtt_start + config_.ggtt_size;
  const uint64_t top = end < kGucGgttTop ? end : uint64_t{kGucGgttTop};
  if (!configured_ || floor >= top) [[unlikely]] return fail(UcVfStep::Ct, UcVfStatus::BadValue);
  if (ct_.has_value() && (ct_floor_ != floor || ct_top_ != top)) {
    // The range moved (a migration): the old buffers lie outside it.
    if (ct_->enabled()) (void)ct_->disable(false);
    relay_.reset();
    ct_->release();
    ct_.reset();
  }
  if (!ct_.has_value()) {
    ct_.emplace(mmio_, ggtt_, time_, platform_, floor, top);
    ct_->set_listener(this);
    ct_floor_ = floor;
    ct_top_ = top;
    relay_.emplace(*ct_, time_, UcRelay::Side::Vf);
    relay_->set_service(this);
  }
  // 7.2 step 2: the GuC's memirq slots before the channel, so that its first G2H interrupt already reaches the page.
  if (memirq_ != nullptr) {
    const UcVfStatus registered = register_memirq();
    if (registered != UcVfStatus::Ok) [[unlikely]] return registered;
  }
  const UcCtStatus status = ct_->enable();
  if (status != UcCtStatus::Ok) [[unlikely]] {
    failure_.ct = status;
    return fail(UcVfStep::Ct, status == UcCtStatus::OutOfMemory ? UcVfStatus::OutOfMemory : UcVfStatus::Ct);
  }
  return UcVfStatus::Ok;
}

// --- 2.5 / 4.3 Relay handshake and run-time registers
UcVfStatus UcVfGuc::relay_handshake() {
  if (!relay_.has_value()) [[unlikely]] return fail(UcVfStep::Handshake, UcVfStatus::WrongPhase);
  const uint32_t request[] = {hxg_request(HxgType::Request, abi::kSriovGucRelayActionVf2pfHandshake),
                              uint32_t{kRelayVersionMajor} << 16 | kRelayVersionMinor};
  uint32_t response[1] = {};
  UcRelayReply reply;
  const UcRelayStatus status = relay_->request(0, ArrayView<const uint32_t>(request, 2), ArrayView<uint32_t>(response, 1), &reply);
  if (status != UcRelayStatus::Ok) [[unlikely]] {
    failure_.relay = status;
    failure_.error = reply.error;
    failure_.hint = reply.hint;
    return fail(UcVfStep::Handshake, status == UcRelayStatus::ResponseTooLong ? UcVfStatus::ProtocolError : UcVfStatus::Relay);
  }
  if (reply.length != 1) [[unlikely]] return fail(UcVfStep::Handshake, UcVfStatus::ProtocolError);
  const uint16_t major = static_cast<uint16_t>(response[0] >> 16), minor = static_cast<uint16_t>(response[0]);
  // 0.0 is invalid; the PF may offer a lower minor of the same major, never more than asked for.
  const bool valid = (major | minor) != 0 && major == kRelayVersionMajor && minor <= kRelayVersionMinor;
  if (!valid) [[unlikely]] return fail(UcVfStep::Handshake, UcVfStatus::ProtocolError);
  relay_major_ = major;
  relay_minor_ = minor;
  return UcVfStatus::Ok;
}

UcVfStatus UcVfGuc::query_runtime() {
  if (!relay_.has_value() || relay_major_ == 0) [[unlikely]] return fail(UcVfStep::Runtime, UcVfStatus::WrongPhase);
  UcVfRuntimeRegister table[kVfRuntimeMax];
  uint32_t total = 0;   // the size the first answer announced
  uint32_t start = 0;
  for (;;) {
    const uint32_t request[] = {hxg_request(HxgType::Request, abi::kSriovGucRelayActionVf2pfQueryRuntime, kVfRuntimePage), start};
    uint32_t response[1 + 2 * kVfRuntimePage] = {};
    UcRelayReply reply;
    const UcRelayStatus status =
        relay_->request(0, ArrayView<const uint32_t>(request, 2), ArrayView<uint32_t>(response, 1 + 2 * kVfRuntimePage), &reply);
    if (status != UcRelayStatus::Ok) [[unlikely]] {
      failure_.relay = status;
      failure_.error = reply.error;
      failure_.hint = reply.hint;
      return fail(UcVfStep::Runtime, status == UcRelayStatus::ResponseTooLong ? UcVfStatus::ProtocolError : UcVfStatus::Relay);
    }
    // Header DATA0 = pairs returned; dword 1 = pairs remaining; then the pairs.
    if (reply.length < 1 || (reply.length - 1) % 2 != 0) [[unlikely]] return fail(UcVfStep::Runtime, UcVfStatus::ProtocolError);
    const uint32_t count = (reply.length - 1) / 2;
    const uint32_t remaining = response[0];
    if (reply.data0 != count || count > kVfRuntimePage) [[unlikely]] return fail(UcVfStep::Runtime, UcVfStatus::ProtocolError);
    if (start == 0) {
      if (remaining > kVfRuntimeMax - count) [[unlikely]] return fail(UcVfStep::Runtime, UcVfStatus::Overflow);
      total = count + remaining;
    } else if (count > total - start || remaining != total - start - count) [[unlikely]] {
      return fail(UcVfStep::Runtime, UcVfStatus::ProtocolError);
    }
    if (count == 0 && remaining != 0) [[unlikely]] return fail(UcVfStep::Runtime, UcVfStatus::ProtocolError);   // no progress
    for (uint32_t i = 0; i < count; ++i) table[start + i] = UcVfRuntimeRegister{response[1 + 2 * i], response[2 + 2 * i]};
    start += count;
    if (remaining == 0) break;
  }
  for (uint32_t i = 0; i < start; ++i) runtime_[i] = table[i];
  __atomic_store_n(&runtime_count_, start, __ATOMIC_RELEASE);
  return UcVfStatus::Ok;
}

uint32_t UcVfGuc::runtime_register(uint32_t offset) const {
  const uint32_t wanted = uc_adjusted_offset(platform_, offset);
  const uint32_t count = __atomic_load_n(&runtime_count_, __ATOMIC_ACQUIRE);
  for (uint32_t i = 0; i < count; ++i) {
    if (runtime_[i].offset == wanted) return runtime_[i].value;
  }
  return 0;
}

UcVfStatus UcVfGuc::register_memirq() {
  if (!memirq_->valid()) [[unlikely]] {
    failure_.memirq = UcMemirqStatus::NotReady;
    return fail(UcVfStep::Memirq, UcVfStatus::Memirq);
  }
  UcMmioReply reply;
  const UcMemirqStatus status = memirq_->register_guc(mmio_, platform_, &reply);
  failure_.memirq = status;
  if (status != UcMemirqStatus::Ok) [[unlikely]] {
    failure_.error = reply.error;
    failure_.hint = reply.hint;
    return fail(UcVfStep::Memirq, UcVfStatus::Memirq);
  }
  memirq_registered_ = memirq_->status_ggtt(0);
  return UcVfStatus::Ok;
}

// --- Interrupts and events
void UcVfGuc::handle_interrupt(uint16_t vector) {
  if ((vector & kGucIntrGuc2Host) && ct_.has_value() && ct_->enabled()) ct_->receive();
  if (vector & kGucIntrVfMigrated) owner_.migrated();
}

bool UcVfGuc::handle_memirq() {
  if (memirq_ == nullptr) [[unlikely]] return false;
  uint16_t vector = 0;
  if (!memirq_->take_guc(platform_, &vector)) return false;
  handle_interrupt(vector);
  memirq_->guc_handled(platform_, vector);   // software interrupt 0 only once it was handled (7.3 step 2)
  return true;
}

// --- 9.2 Post-migration recovery (VF side)
UcVfStatus UcVfGuc::resfix(uint16_t action, uint16_t marker, UcVfStep step) {
  // The marker sits in header DATA0 bits 27:16 (12 bits); the answer carries no data.
  const uint32_t request[] = {hxg_request(HxgType::Request, action, marker)};
  UcMmioReply reply;
  const UcMmioStatus sent = mmio_.send(ArrayView<const uint32_t>(request, 1), &reply);
  if (sent != UcMmioStatus::Ok) [[unlikely]] return mmio_failed(step, sent, reply);
  if (reply.data0 != 0) [[unlikely]] return fail(step, UcVfStatus::ProtocolError);
  return UcVfStatus::Ok;
}

UcVfStatus UcVfGuc::recover_migration() {
  kernel::ScopedMutex hold(lifecycle_mutex_);
  if (!running()) [[unlikely]] return UcVfStatus::WrongPhase;
  failure_ = UcVfFailure();
  if (memirq_ == nullptr) [[unlikely]] return fail(UcVfStep::Detect, UcVfStatus::NotSupported);
  const bool markers = uc_vf_abi_at_least(version_, 1, 27);   // before 1.27: no RESFIX_START, RESFIX_DONE without a marker
  for (uint32_t round = 0; round < kVfRecoveryAttempts; ++round) {
    const uint64_t memirq_before = memirq_registered_;
    uint16_t marker = 0;
    if (markers) {
      marker = static_cast<uint16_t>(1u + marker_counter_++);
      last_marker_ = marker;
      const UcVfStatus started = resfix(abi::kActionVf2gucResfixStart, marker, UcVfStep::ResfixStart);
      if (started != UcVfStatus::Ok) [[unlikely]] return started;
    }
    // Step 5: the configuration again (sizes must not change); the GGTT range may have moved.
    UcVfStatus status = query_config();
    if (status != UcVfStatus::Ok) [[unlikely]] return status;
    const uint64_t floor = config_.ggtt_start;
    const uint64_t end = config_.ggtt_start + config_.ggtt_size;
    const uint64_t top = end < kGucGgttTop ? end : uint64_t{kGucGgttTop};
    bool pages_moved = false;
    const UcMemirqStatus relocated = memirq_->relocate(floor, top, &pages_moved);
    if (relocated != UcMemirqStatus::Ok) [[unlikely]] {
      failure_.memirq = relocated;
      return fail(UcVfStep::Memirq, UcVfStatus::Memirq);
    }
    if (ct_floor_ != floor || ct_top_ != top) {
      // The CT buffers lie outside the new range: start_ct() builds and registers them again (and the memirq slots before them).
      status = start_ct();
    } else if (memirq_registered_ != memirq_->status_ggtt(0)) {
      // The other GT's recovery moved the tile's pages: this GuC must be given the new slots.
      status = register_memirq();
    }
    if (status != UcVfStatus::Ok) [[unlikely]] return status;
    if (!owner_.migration_fixups(ggtt_shift_, memirq_registered_ != memirq_before)) [[unlikely]] return fail(UcVfStep::Fixups, UcVfStatus::Owner);
    // Step 6, and step 7: VF_MIGRATED means another migration came in between: start again at step 4.
    status = resfix(abi::kActionVf2gucResfixDone, marker, UcVfStep::ResfixDone);
    if (status == UcVfStatus::Ok) {
      ++recoveries_;
      return UcVfStatus::Ok;
    }
    if (failure_.mmio != UcMmioStatus::VfMigrated) [[unlikely]] return status;
    failure_ = UcVfFailure();
  }
  return fail(UcVfStep::ResfixDone, UcVfStatus::MigrationLoop);
}

void UcVfGuc::on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) {
  if (relay_.has_value() && relay_->on_event(action, payload)) return;
  owner_.on_guc_event(action, data0, payload);
}

void UcVfGuc::on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) {
  owner_.on_fast_request_failed(fence, action, error, hint);
}

void UcVfGuc::on_broken(UcCtBreak) { owner_.reset_requested(); }

UcRelayAnswer UcVfGuc::serve(uint32_t, ArrayView<const uint32_t>, ArrayView<uint32_t>) {
  return UcRelayAnswer::failure(abi::kSriovGucRelayErrorInvalidRequestCode);
}

}  // namespace hardware::intel_uc
