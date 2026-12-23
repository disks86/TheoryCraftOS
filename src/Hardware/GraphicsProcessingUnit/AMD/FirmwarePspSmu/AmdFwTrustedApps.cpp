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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwTrustedApps.hpp"

namespace hardware::amd_fw {

namespace {

static_assert(ras_layout::kBytes <= kTaSharedBytes && xgmi_layout::kBytes <= kTaSharedBytes && rap_layout::kBytes <= kTaSharedBytes &&
              securedisplay_layout::kBytes <= kTaSharedBytes, "every TA layout fits the 16 KiB shared buffer");
static_assert(xgmi_layout::kOutput == xgmi_layout::kInput + xgmi_layout::kNodesAt + xgmi_layout::kMaxNodes * xgmi_layout::kNodeBytes);
static_assert(xgmi_layout::kBytes == xgmi_layout::kOutput + xgmi_layout::kNodesAt + xgmi_layout::kMaxNodes * xgmi_layout::kExtendedPeerBytes);

// Little-endian stores and loads in the shared buffer. Every offset used is a constant inside the layout, which is inside the 16 KiB buffer;
// the bounds are still checked, and a failed store is reported.
[[nodiscard]] bool store(ByteView b, uint64_t at, uint64_t value, uint32_t bytes) {
  ByteView s;
  if (!b.try_subview(at, bytes, &s)) [[unlikely]] return false;
  for (uint32_t i = 0; i < bytes; ++i) s[i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}
uint64_t load(ConstByteView b, uint64_t at, uint32_t bytes) {
  ConstByteView s;
  if (!b.try_subview(at, bytes, &s)) [[unlikely]] return 0;
  uint64_t v = 0;
  for (uint32_t i = 0; i < bytes; ++i) v |= uint64_t{s[i]} << (8 * i);
  return v;
}
// A non-zero PSP status on a TA command is a warning (some PSP firmware never writes 0 there): the TA's own status in the shared buffer
// decides. Only a command that did not complete (timeout, no ring, ...) fails the TA call.
bool accepted(PspStatus s) { return s == PspStatus::Ok || s == PspStatus::CommandFailed; }

uint32_t load32(ConstByteView b, uint64_t at) { return static_cast<uint32_t>(load(b, at, 4)); }
uint8_t load8(ConstByteView b, uint64_t at) { return static_cast<uint8_t>(load(b, at, 1)); }

// Clears the part of the shared buffer a layout uses.
[[nodiscard]] bool clear(ByteView b, uint32_t bytes) {
  ByteView s;
  if (!b.try_subview(0, bytes, &s)) [[unlikely]] return false;
  s.fill(0);
  return true;
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------- TaContext

TaContext::~TaContext() { release_shared(); }

PspStatus TaContext::prepare() {
  if (shared_.valid()) return PspStatus::Ok;
  GpuBuffer b;
  if (!device_.allocate(kTaSharedBytes, kTaSharedAlignment, Placement::VramOrGtt, &b)) [[unlikely]] return PspStatus::NoMemory;
  if (b.cpu.size() < kTaSharedBytes) [[unlikely]] {
    device_.release(b);
    return PspStatus::NoMemory;
  }
  shared_ = b;
  return PspStatus::Ok;
}

void TaContext::release_shared() {
  if (shared_.valid()) device_.release(shared_);
  shared_ = GpuBuffer{};
}

PspStatus TaContext::load(ConstByteView image) {
  if (!shared_.valid()) [[unlikely]] return PspStatus::NoMemory;
  uint32_t session = 0;
  const PspStatus status = psp_.load_ta(image, shared_, false, &session, &response_);
  if (accepted(status)) {   // the PSP gave a session (6.4: a non-zero status is a warning on bare metal)
    session_ = session;
    loaded_ = true;
  }
  return status;
}

PspStatus TaContext::invoke(uint32_t command) {
  if (!loaded_) [[unlikely]] return PspStatus::NoRing;
  return psp_.invoke_ta(session_, command, &response_);
}

PspStatus TaContext::unload() {
  if (!loaded_) return PspStatus::Ok;
  const PspStatus status = psp_.unload_ta(session_, &response_);
  loaded_ = false;   // the session is gone for this driver whatever the PSP answered
  return status;
}

// ------------------------------------------------------------------------------------------------------------------------------------- RAS

GeccAction gecc_action(uint32_t boot_config, const GeccPolicy& p) {
  // GECC on, not the chip's default: left on (the user disables it through the RAS setting).
  if (boot_config == 1 && !p.default_ecc_enabled && p.umc_ras_supported) return GeccAction::None;
  if ((p.default_ecc_enabled || p.ras_forced_on) && p.umc_ras_supported) {
    // Wanted: enable it for the next boot unless it is on (also when the Get failed).
    return boot_config == 1 ? GeccAction::None : GeccAction::Enable;
  }
  // Not wanted: disable it unless it is off (also when the Get failed).
  return boot_config == 0 ? GeccAction::None : GeccAction::Disable;
}

PspStatus AmdFwRasTa::apply_gecc_policy(bool dynamic_boot_config, const GeccPolicy& policy, GeccAction* action) {
  *action = GeccAction::None;
  if (sriov_) [[unlikely]] return PspStatus::NotSupported;
  if (!dynamic_boot_config) return PspStatus::Ok;   // the VBIOS has no dynamic boot configuration: nothing to decide
  uint32_t config = kGeccUnknown;
  if (psp_.boot_config(PspBootConfigCommand::Get, 0, &config) != PspStatus::Ok) config = kGeccUnknown;   // decided as "unknown"
  const GeccAction decided = gecc_action(config, policy);
  if (decided == GeccAction::None) return PspStatus::Ok;
  constexpr uint32_t kGeccBit = 1;   // BOOT_CONFIG_GECC (Enums section 4)
  const PspStatus status = psp_.boot_config(PspBootConfigCommand::Set, decided == GeccAction::Enable ? kGeccBit : 0u);
  if (status == PspStatus::Ok) *action = decided;
  return status;
}

RasOutcome AmdFwRasTa::initialize(ConstByteView image, const RasInitFlags& f) {
  RasOutcome out;
  if (sriov_ || image.empty()) [[unlikely]] {
    out.result = RasResult::NotSupported;
    return out;
  }
  kernel::ScopedMutex guard(mutex_);
  out.psp = context_.prepare();
  if (out.psp != PspStatus::Ok) [[unlikely]] {
    out.result = RasResult::PspFailed;
    return out;
  }
  const ByteView b = context_.shared();
  using namespace ras_layout;
  bool ok = clear(b, kBytes);
  ok &= store(b, kInput + 0, f.poison_mode ? 1 : 0, 1);
  ok &= store(b, kInput + 1, f.dgpu_mode ? 1 : 0, 1);
  ok &= store(b, kInput + 2, f.xcc_mask, 2);
  ok &= store(b, kInput + 4, f.channel_dis_num, 1);
  ok &= store(b, kInput + 5, f.nps_mode, 1);
  ok &= store(b, kInput + 8, static_cast<uint32_t>(f.active_umc_mask), 4);
  ok &= store(b, kInput + 12, f.vram_type, 1);
  ok &= store(b, kInput + 16, static_cast<uint32_t>(f.active_umc_mask >> 32), 4);
  if (!ok) [[unlikely]] {
    out.result = RasResult::BadArgument;
    return out;
  }
  out.psp = context_.load(image);
  out.ras_status = load32(b, kStatus);
  if (!accepted(out.psp)) [[unlikely]] {
    out.result = RasResult::PspFailed;
    return out;
  }
  if (out.ras_status != 0) [[unlikely]] {
    (void)context_.unload();   // the TA refused its set-up: do not keep the session
    out.result = RasResult::TaStatus;
    return out;
  }
  initialized_ = true;
  return out;
}

RasOutcome AmdFwRasTa::send(RasTaCommand command) {
  // Called with the mutex held and the input already in the shared buffer.
  RasOutcome out;
  const ByteView b = context_.shared();
  using namespace ras_layout;
  if (!store(b, kCommand, static_cast<uint32_t>(command), 4)) [[unlikely]] {
    out.result = RasResult::BadArgument;
    return out;
  }
  out.psp = context_.invoke(static_cast<uint32_t>(command));
  out.ras_status = load32(b, kStatus);
  out.flags.init_success = load8(b, kOutput + 0) != 0;
  out.flags.inject_switch_disabled = load8(b, kOutput + 1) != 0;
  out.flags.register_access_failed = load8(b, kOutput + 2) != 0;
  if (__atomic_load_n(&fatal_error_, __ATOMIC_ACQUIRE)) {
    // After a fatal-error interrupt the TA's status is not reliable: only the PSP's own answer counts.
    out.result = accepted(out.psp) ? RasResult::Ok : RasResult::PspFailed;
    out.ras_status = 0;
    return out;
  }
  if (load32(b, kIfVersion) > kHostIfVersion) [[unlikely]] {
    out.result = RasResult::UnsupportedInterface;
    return out;
  }
  if (!accepted(out.psp)) [[unlikely]] {
    out.result = RasResult::PspFailed;
    return out;
  }
  // The ECC switch is off: RAS is not available whatever the TA answered.
  if (out.flags.inject_switch_disabled) [[unlikely]] out.ras_status = static_cast<uint32_t>(RasTaStatus::ErrorRasNotAvailable);
  if (out.ras_status == static_cast<uint32_t>(RasTaStatus::TeeErrorAccessDenied)) [[unlikely]] {
    out.result = RasResult::AccessDenied;
  } else if (out.ras_status != 0) [[unlikely]] {
    out.result = RasResult::TaStatus;
  }
  return out;
}

RasOutcome AmdFwRasTa::enable_features(RasTaBlock block, RasTaErrorType type, bool enable) {
  RasOutcome out;
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] {
    out.result = RasResult::NotLoaded;
    return out;
  }
  const ByteView b = context_.shared();
  using namespace ras_layout;
  bool ok = clear(b, kBytes);
  ok &= store(b, kInput + 0, static_cast<uint32_t>(block), 4);
  ok &= store(b, kInput + 4, static_cast<uint32_t>(type), 4);
  if (!ok) [[unlikely]] {
    out.result = RasResult::BadArgument;
    return out;
  }
  return send(enable ? RasTaCommand::EnableFeatures : RasTaCommand::DisableFeatures);
}

RasOutcome AmdFwRasTa::trigger_error(const RasTriggerError& e, uint32_t instance_mask) {
  RasOutcome out;
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] {
    out.result = RasResult::NotLoaded;
    return out;
  }
  using namespace ras_layout;
  const uint32_t sub_block = e.sub_block_index | ((instance_mask << kInstanceShift) & kInstanceMask);
  const ByteView b = context_.shared();
  bool ok = clear(b, kBytes);
  ok &= store(b, kInput + 0, static_cast<uint32_t>(e.block), 4);
  ok &= store(b, kInput + 4, static_cast<uint32_t>(e.type), 4);
  ok &= store(b, kInput + 8, sub_block, 4);
  ok &= store(b, kInput + 16, e.address, 8);
  ok &= store(b, kInput + 24, e.value, 8);
  if (!ok) [[unlikely]] {
    out.result = RasResult::BadArgument;
    return out;
  }
  return send(RasTaCommand::TriggerError);
}

RasOutcome AmdFwRasTa::query_address(const RasQueryAddress& in, RasQueryAddress* result) {
  RasOutcome out;
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] {
    out.result = RasResult::NotLoaded;
    return out;
  }
  using namespace ras_layout;
  const ByteView b = context_.shared();
  bool ok = clear(b, kBytes);
  ok &= store(b, kInput + 0, static_cast<uint32_t>(in.type), 4);
  ok &= store(b, kInput + 8, in.mca.error_address, 8);
  ok &= store(b, kInput + 16, in.mca.channel, 4);
  ok &= store(b, kInput + 20, in.mca.umc, 4);
  ok &= store(b, kInput + 24, in.mca.node, 4);
  ok &= store(b, kInput + 28, in.mca.socket, 4);
  ok &= store(b, kInput + 32, in.pa.address, 8);
  ok &= store(b, kInput + 40, in.pa.bank, 4);
  ok &= store(b, kInput + 44, in.pa.channel_index, 4);
  if (!ok) [[unlikely]] {
    out.result = RasResult::BadArgument;
    return out;
  }
  out = send(RasTaCommand::QueryAddress);
  if (out.result != RasResult::Ok) [[unlikely]] return out;
  if (context_.response_status() != 0) [[unlikely]] {   // the PSP's own status must be 0 as well
    out.result = RasResult::PspFailed;
    out.psp = PspStatus::CommandFailed;
    return out;
  }
  RasQueryAddress r;
  r.type = in.type;
  r.mca.error_address = load(b, kOutput + 8, 8);
  r.mca.channel = load32(b, kOutput + 16);
  r.mca.umc = load32(b, kOutput + 20);
  r.mca.node = load32(b, kOutput + 24);
  r.mca.socket = load32(b, kOutput + 28);
  r.pa.address = load(b, kOutput + 32, 8);
  r.pa.bank = load32(b, kOutput + 40);
  r.pa.channel_index = load32(b, kOutput + 44);
  *result = r;
  return out;
}

PspStatus AmdFwRasTa::terminate() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) return PspStatus::Ok;
  initialized_ = false;
  return context_.unload();
}

// ------------------------------------------------------------------------------------------------------------------------------------ XGMI

void xgmi_reflect(XgmiTopology& mirror, uint64_t source_node, const XgmiNode& info) {
  const uint32_t count = mirror.num_nodes < xgmi_layout::kMaxNodes ? mirror.num_nodes : xgmi_layout::kMaxNodes;
  for (uint32_t j = 0; j < count; ++j) {
    XgmiNode& n = mirror.nodes[j];
    if (n.node_id != source_node) continue;
    n.num_hops = info.num_hops;
    n.sharing = info.sharing;
    // A node without links is not reflected again (the reflection is decided by the hop count).
    if (info.num_links) {
      const uint32_t links = info.num_links < xgmi_layout::kMaxPorts ? info.num_links : xgmi_layout::kMaxPorts;
      n.num_links = info.num_links;
      for (uint32_t k = 0; k < links; ++k) {
        n.ports[k].src = info.ports[k].dst;   // the other side's frame of reference
        n.ports[k].dst = info.ports[k].src;
      }
    }
    return;
  }
}

bool AmdFwXgmiTa::extended_link_info() const {
  return options_.sriov ? options_.sriov_extended_links : (caps_ & xgmi_layout::kCapsExtendedPeerLinks) != 0;
}

bool AmdFwXgmiTa::peer_links_supported() const {
  return (options_.mp0.is(13, 0, 2) && options_.ta_version >= 0x2000000B) || options_.mp0.packed() >= ip(13, 0, 6).packed();
}

bool AmdFwXgmiTa::extended_data_supported() const { return !options_.connected_to_cpu && options_.mp0.is(13, 0, 2); }

PspStatus AmdFwXgmiTa::invoke(XgmiTaCommand command) {
  const ByteView b = context_.shared();
  if (!store(b, xgmi_layout::kCommand, static_cast<uint32_t>(command), 4)) [[unlikely]] return PspStatus::BadArgument;
  const PspStatus status = context_.invoke(static_cast<uint32_t>(command));
  last_status_ = load32(b, xgmi_layout::kStatus);
  if (!accepted(status)) [[unlikely]] return status;
  // The TA's own status decides (the reference driver does not look at it; this unit does not report a failed command as done).
  return last_status_ == static_cast<uint32_t>(XgmiTaStatus::Success) ? PspStatus::Ok : PspStatus::CommandFailed;
}

PspStatus AmdFwXgmiTa::initialize(ConstByteView image, bool extended_data, bool load_ta) {
  kernel::ScopedMutex guard(mutex_);
  if (load_ta) {
    if (image.empty()) [[unlikely]] return PspStatus::NotSupported;   // no XGMI TA in the TA container
    const PspStatus prepared = context_.prepare();
    if (prepared != PspStatus::Ok) [[unlikely]] return prepared;
    if (!context_.loaded()) {
      const PspStatus loaded = context_.load(image);
      if (!accepted(loaded)) [[unlikely]] return loaded;
    }
  } else if (!context_.loaded()) [[unlikely]] {
    return PspStatus::NoRing;
  }
  const ByteView b = context_.shared();
  if (!clear(b, xgmi_layout::kBytes) || !store(b, xgmi_layout::kExtendFlag, extended_data ? 1 : 0, 1)) [[unlikely]] return PspStatus::BadArgument;
  const PspStatus status = invoke(XgmiTaCommand::Initialize);
  caps_ = load8(b, xgmi_layout::kCaps);   // noted whatever the answer, as the TA wrote it
  return status;
}

PspStatus AmdFwXgmiTa::hive_id(uint64_t* id) {
  kernel::ScopedMutex guard(mutex_);
  if (!context_.loaded()) [[unlikely]] return PspStatus::NoRing;
  const ByteView b = context_.shared();
  if (!clear(b, xgmi_layout::kBytes)) [[unlikely]] return PspStatus::BadArgument;
  const PspStatus status = invoke(XgmiTaCommand::GetHiveId);
  if (status != PspStatus::Ok) [[unlikely]] return status;
  *id = load(b, xgmi_layout::kOutput, 8);
  return PspStatus::Ok;
}

PspStatus AmdFwXgmiTa::node_id(uint64_t* id) {
  kernel::ScopedMutex guard(mutex_);
  if (!context_.loaded()) [[unlikely]] return PspStatus::NoRing;
  const ByteView b = context_.shared();
  if (!clear(b, xgmi_layout::kBytes)) [[unlikely]] return PspStatus::BadArgument;
  const PspStatus status = invoke(XgmiTaCommand::GetNodeId);
  if (status != PspStatus::Ok) [[unlikely]] return status;
  own_node_ = load(b, xgmi_layout::kOutput, 8);
  have_own_node_ = true;
  *id = own_node_;
  return PspStatus::Ok;
}

PspStatus AmdFwXgmiTa::topology(uint32_t devices, XgmiTopology* t, bool extended_data, IXgmiHive* hive) {
  using namespace xgmi_layout;
  if (devices > kMaxNodes || t->num_nodes > kMaxNodes) [[unlikely]] return PspStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  if (!context_.loaded()) [[unlikely]] return PspStatus::NoRing;
  const ByteView b = context_.shared();
  bool ok = clear(b, kBytes);
  ok &= store(b, kExtendFlag, extended_data ? 1 : 0, 1);
  ok &= store(b, kInput, devices, 4);
  for (uint32_t i = 0; i < devices; ++i) {
    const uint64_t at = kInput + kNodesAt + uint64_t{i} * kNodeBytes;
    const XgmiNode& n = t->nodes[i];
    ok &= store(b, at, n.node_id, 8);
    ok &= store(b, at + 8, n.num_hops, 1);
    ok &= store(b, at + 9, n.sharing ? 1 : 0, 1);
    ok &= store(b, at + 12, static_cast<uint32_t>(n.sdma_engine), 4);
  }
  if (!ok) [[unlikely]] return PspStatus::BadArgument;
  PspStatus status = invoke(XgmiTaCommand::GetTopologyInfo);
  if (status != PspStatus::Ok) [[unlikely]] return status;
  const uint32_t reported = load32(b, kOutput);
  if (reported > kMaxNodes) [[unlikely]] return PspStatus::BadArgument;   // a TA answer that does not fit the layout
  t->num_nodes = reported;
  for (uint32_t i = 0; i < reported; ++i) {
    const uint64_t at = kOutput + kNodesAt + uint64_t{i} * kNodeBytes;
    XgmiNode& n = t->nodes[i];
    const uint8_t hops = load8(b, at + 8);
    if (hops) n.num_hops = hops;   // extended data is either 0 or the same as the basic data
    if (!extended_data) {
      n.node_id = load(b, at, 8);
      n.sharing = load8(b, at + 9) != 0;
      n.sdma_engine = static_cast<int32_t>(load32(b, at + 12));
    }
  }
  if (!peer_links_supported()) return PspStatus::Ok;

  // The link query takes the node ids in the output union (the TA's convention for GET_PEER_LINKS / GET_EXTEND_PEER_LINKS).
  const bool extended_links = extended_link_info();
  const bool reflect = (extended_data_supported() && extended_data) || options_.mp0.is(13, 0, 6) || options_.mp0.is(13, 0, 14) ||
                       options_.sriov;
  if (reflect && (!hive || !have_own_node_)) [[unlikely]] return PspStatus::BadArgument;   // the reflection needs the hive and node_id() first
  const uint32_t stride = extended_links ? kExtendedPeerBytes : kPeerBytes;
  ok = store(b, kOutput, t->num_nodes, 4);
  for (uint32_t i = 0; i < t->num_nodes; ++i) ok &= store(b, kOutput + kNodesAt + uint64_t{i} * stride, t->nodes[i].node_id, 8);
  if (!ok) [[unlikely]] return PspStatus::BadArgument;
  status = invoke(extended_links ? XgmiTaCommand::GetExtendPeerLinks : XgmiTaCommand::GetPeerLinks);
  if (status != PspStatus::Ok) [[unlikely]] return status;
  for (uint32_t i = 0; i < t->num_nodes; ++i) {
    const uint64_t at = kOutput + kNodesAt + uint64_t{i} * stride;
    XgmiNode& n = t->nodes[i];
    const uint8_t links = load8(b, at + 8);
    if (extended_data) {
      n.num_links = static_cast<uint8_t>(n.num_links + links);   // accumulated over the two record sets
    } else {
      n.num_links = reflect && n.num_links ? n.num_links : links;
    }
    if (extended_links && n.num_links) {
      for (uint32_t k = 0; k < kMaxPorts; ++k) {
        n.ports[k].dst = load8(b, at + 9 + 2 * k);
        n.ports[k].src = load8(b, at + 10 + 2 * k);
      }
    }
    if (reflect && n.num_hops) hive->reflect(own_node_, n);
  }
  return PspStatus::Ok;
}

PspStatus AmdFwXgmiTa::set_topology(uint32_t devices, const XgmiTopology& t) {
  using namespace xgmi_layout;
  if (devices > kMaxNodes || t.num_nodes > kMaxNodes) [[unlikely]] return PspStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  if (!context_.loaded()) [[unlikely]] return PspStatus::NoRing;
  const ByteView b = context_.shared();
  bool ok = clear(b, kBytes);
  ok &= store(b, kInput, devices, 4);
  for (uint32_t i = 0; i < devices; ++i) {
    const uint64_t at = kInput + kNodesAt + uint64_t{i} * kNodeBytes;
    ok &= store(b, at, t.nodes[i].node_id, 8);
    ok &= store(b, at + 8, t.nodes[i].num_hops, 1);
    ok &= store(b, at + 9, 1, 1);   // sharing enabled on every node
    ok &= store(b, at + 12, static_cast<uint32_t>(t.nodes[i].sdma_engine), 4);
  }
  if (!ok) [[unlikely]] return PspStatus::BadArgument;
  return invoke(XgmiTaCommand::SetTopologyInfo);
}

PspStatus AmdFwXgmiTa::terminate() {
  kernel::ScopedMutex guard(mutex_);
  return context_.unload();
}

// ------------------------------------------------------------------------------------------------------------------------------------- RAP

RapOutcome AmdFwRapTa::invoke(RapTaCommand command, RapValidation* v) {
  RapOutcome out;
  using namespace rap_layout;
  const ByteView b = context_.shared();
  bool ok = clear(b, kBytes);
  ok &= store(b, kCommand, static_cast<uint32_t>(command), 4);
  ok &= store(b, kMethod, kMethodA, 4);
  if (!ok) [[unlikely]] {
    out.result = RapResult::BadArgument;
    return out;
  }
  out.psp = context_.invoke(static_cast<uint32_t>(command));
  if (!accepted(out.psp)) [[unlikely]] {
    out.result = RapResult::PspFailed;
    return out;
  }
  out.rap_status = load32(b, kStatus);
  if (v) {
    v->last_subsection = load32(b, kOutput + 0);
    v->total = load32(b, kOutput + 4);
    v->valid = load32(b, kOutput + 8);
    v->last_address = load32(b, kOutput + 12);
    v->last_value = load32(b, kOutput + 16);
    v->last_expected = load32(b, kOutput + 20);
  }
  if (out.rap_status != static_cast<uint32_t>(RapTaStatus::Success)) [[unlikely]] out.result = RapResult::TaStatus;
  return out;
}

RapOutcome AmdFwRapTa::initialize(ConstByteView image) {
  RapOutcome out;
  if (sriov_ || image.empty()) [[unlikely]] {
    out.result = RapResult::NotSupported;
    return out;
  }
  kernel::ScopedMutex guard(mutex_);
  out.psp = context_.prepare();
  if (out.psp == PspStatus::Ok) out.psp = context_.load(image);
  if (!accepted(out.psp)) [[unlikely]] {
    out.result = RapResult::PspFailed;
    return out;
  }
  out = invoke(RapTaCommand::Initialize, nullptr);
  if (out.result != RapResult::Ok) [[unlikely]] {
    (void)context_.unload();
    context_.release_shared();
  }
  return out;
}

RapOutcome AmdFwRapTa::validate_l0(RapValidation* v) {
  kernel::ScopedMutex guard(mutex_);
  if (!context_.loaded()) [[unlikely]] {
    RapOutcome out;
    out.result = RapResult::NotLoaded;
    return out;
  }
  return invoke(RapTaCommand::ValidateL0, v);
}

PspStatus AmdFwRapTa::terminate() {
  kernel::ScopedMutex guard(mutex_);
  return context_.unload();
}

// -------------------------------------------------------------------------------------------------------------------------- Secure display

SecureDisplayOutcome AmdFwSecureDisplayTa::run(SecureDisplayTaCommand command, uint32_t phy, uint8_t roi, ByteView i2c) {
  SecureDisplayOutcome out;
  using namespace securedisplay_layout;
  const ByteView b = context_.shared();
  // The buffer starts as a generic failure, so a TA that does not answer is not read as success.
  bool ok = clear(b, kBytes);
  ok &= store(b, kStatus, static_cast<uint32_t>(SecureDisplayTaStatus::GenericFailure), 4);
  ok &= store(b, kCommand, static_cast<uint32_t>(command), 4);
  if (command != SecureDisplayTaCommand::QueryTa) {
    ok &= store(b, kInput, phy, 4);
    if (command == SecureDisplayTaCommand::SendRoiCrcV2) ok &= store(b, kInput + 4, roi, 1);
  }
  if (!ok) [[unlikely]] {
    out.result = SecureDisplayResult::BadArgument;
    return out;
  }
  out.psp = context_.invoke(static_cast<uint32_t>(command));
  if (!accepted(out.psp)) [[unlikely]] {
    out.result = SecureDisplayResult::PspFailed;
    return out;
  }
  out.status = load32(b, kStatus);
  if (out.status != static_cast<uint32_t>(SecureDisplayTaStatus::Success)) [[unlikely]] {
    out.result = SecureDisplayResult::TaStatus;
    return out;
  }
  if (command == SecureDisplayTaCommand::QueryTa) {
    if (load32(b, kOutput) != kQueryAnswer) [[unlikely]] out.result = SecureDisplayResult::QueryFailed;
    return out;
  }
  ConstByteView answer;
  if (!ConstByteView(b).try_subview(kOutput, i2c.size(), &answer) || !i2c.copy_from(answer)) [[unlikely]] {
    out.result = SecureDisplayResult::BadArgument;
  }
  return out;
}

SecureDisplayOutcome AmdFwSecureDisplayTa::initialize(ConstByteView image, bool has_display) {
  SecureDisplayOutcome out;
  if (sriov_ || !has_display || image.empty()) [[unlikely]] {
    out.result = SecureDisplayResult::NotSupported;
    return out;
  }
  kernel::ScopedMutex guard(mutex_);
  out.psp = context_.prepare();
  if (out.psp == PspStatus::Ok) out.psp = context_.load(image);
  if (out.psp != PspStatus::Ok) [[unlikely]] {
    // Unlike the other TAs, a load with a non-zero PSP status is not used (and not retried by the caller).
    (void)context_.unload();
    context_.release_shared();
    out.result = SecureDisplayResult::PspFailed;
    return out;
  }
  out = run(SecureDisplayTaCommand::QueryTa, 0, 0, ByteView());
  if (out.result != SecureDisplayResult::Ok) [[unlikely]] {
    (void)context_.unload();
    context_.release_shared();
  }
  return out;
}

SecureDisplayOutcome AmdFwSecureDisplayTa::send_roi_crc(uint32_t phy, ByteView i2c) {
  kernel::ScopedMutex guard(mutex_);
  SecureDisplayOutcome out;
  if (!context_.loaded()) [[unlikely]] {
    out.result = SecureDisplayResult::NotLoaded;
    return out;
  }
  if (phy >= securedisplay_layout::kPhyCount || i2c.size() != securedisplay_layout::kI2cBytes) [[unlikely]] {
    out.result = SecureDisplayResult::BadArgument;
    return out;
  }
  return run(SecureDisplayTaCommand::SendRoiCrc, phy, 0, i2c);
}

SecureDisplayOutcome AmdFwSecureDisplayTa::send_roi_crc_v2(uint32_t phy, uint8_t roi, ByteView i2c) {
  kernel::ScopedMutex guard(mutex_);
  SecureDisplayOutcome out;
  if (!context_.loaded()) [[unlikely]] {
    out.result = SecureDisplayResult::NotLoaded;
    return out;
  }
  if (phy >= securedisplay_layout::kPhyCount || i2c.size() != securedisplay_layout::kI2cBytesV2) [[unlikely]] {
    out.result = SecureDisplayResult::BadArgument;
    return out;
  }
  return run(SecureDisplayTaCommand::SendRoiCrcV2, phy, roi, i2c);
}

PspStatus AmdFwSecureDisplayTa::terminate() {
  kernel::ScopedMutex guard(mutex_);
  return context_.unload();
}

}  // namespace hardware::amd_fw
