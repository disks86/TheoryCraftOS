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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpMstStreams.hpp"

namespace hardware::qcom_display {
namespace {
namespace d = dp_mst_dpcd;

// A factor of 0 means "none" (DpMstStreamRequest); anything else must not shrink the PBN below its base.
fixed::Fp effective_factor(fixed::Fp f) { return f == 0 ? fixed::kOne : f; }
}  // namespace

uint32_t dp_mst_pbn(uint32_t pixel_khz, uint32_t bpp_x16) {
  if (pixel_khz == 0 || bpp_x16 == 0) [[unlikely]] return 0;
  // 128-bit: the product of two 32-bit inputs and 64 * 1006 does not fit 64 bits.
  const unsigned __int128 num = static_cast<unsigned __int128>(uint64_t{pixel_khz} * bpp_x16) * (64u * 1006u);
  constexpr uint64_t kDen = 16ull * 54u * 8u * 1000u * 1000u;
  const unsigned __int128 pbn = (num + kDen - 1) / kDen;
  return pbn > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(pbn);
}

uint32_t dp_mst_slots_for_pbn(uint32_t pbn, uint32_t link_rate_khz, uint32_t lanes) {
  if (pbn == 0 || link_rate_khz == 0 || lanes == 0) [[unlikely]] return 0;
  const uint64_t num = uint64_t{pbn} * 54'000u;
  const uint64_t den = uint64_t{link_rate_khz} * lanes;
  const uint64_t slots = (num + den - 1) / den;
  return slots > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(slots);
}

uint32_t DpMstStreams::next_free_slot() const {
  uint32_t next = 1;
  for (const DpMstStreamState& s : streams_) {
    if (!s.active) continue;
    const uint32_t end = uint32_t{s.slots.start} + s.slots.count;
    next = end > next ? end : next;
  }
  return next;
}

void DpMstStreams::current_slots(DpMstSlots (&out)[DpMst::kStreams]) const {
  for (uint32_t i = 0; i < DpMst::kStreams; ++i) out[i] = streams_[i].active ? streams_[i].slots : DpMstSlots{};
}

DpMstStreamError DpMstStreams::wait_status(uint8_t bit, DpMstStreamError timeout) {
  for (uint32_t i = 0; i < kPolls; ++i) {
    uint8_t status = 0;
    if (!aux_.dpcd_read(d::kPayloadTableUpdateStatus, ByteView(&status, 1))) [[unlikely]] return DpMstStreamError::AuxFailed;
    if (status & bit) return DpMstStreamError::None;
    time_.delay_us(kPollUs);
  }
  return timeout;
}

DpMstStreamError DpMstStreams::update_table(uint8_t vcpi, uint8_t start, uint8_t count) {
  const uint8_t clear = d::kTableUpdated;
  if (!aux_.dpcd_write(d::kPayloadTableUpdateStatus, ConstByteView(&clear, 1))) [[unlikely]] return DpMstStreamError::AuxFailed;
  const uint8_t entry[3] = {vcpi, start, count};   // one AUX transaction, as the payload table requires
  if (!aux_.dpcd_write(d::kPayloadAllocateSet, ConstByteView(entry))) [[unlikely]] return DpMstStreamError::AuxFailed;
  return wait_status(d::kTableUpdated, DpMstStreamError::TableTimeout);
}

DpMstStreamError DpMstStreams::trigger_act() {
  if (source_.trigger_act() != DpMstError::None) [[unlikely]] return DpMstStreamError::ActTimeout;
  return wait_status(d::kActHandled, DpMstStreamError::ActTimeout);
}

DpMstStreamError DpMstStreams::write_source(const DpMstSlots (&slots)[DpMst::kStreams]) {
  switch (source_.set_allocation(slots)) {
    case DpMstError::None: return DpMstStreamError::None;
    case DpMstError::NoStream: return DpMstStreamError::NoStream;
    default: return DpMstStreamError::BadArgument;
  }
}

DpMstStreamError DpMstStreams::begin(uint32_t link_rate_khz, uint32_t lanes) {
  if (active_) [[unlikely]] return DpMstStreamError::StreamBusy;
  if (link_rate_khz == 0 || (lanes != 1 && lanes != 2 && lanes != 4)) [[unlikely]] return DpMstStreamError::BadArgument;
  uint8_t cap = 0;
  if (!aux_.dpcd_read(d::kMstmCap, ByteView(&cap, 1))) [[unlikely]] return DpMstStreamError::AuxFailed;
  if ((cap & d::kMstCap) == 0) [[unlikely]] return DpMstStreamError::NotMstCapable;
  const uint8_t ctrl = d::kMstEn | d::kUpReqEn | d::kUpstreamIsSrc;
  if (!aux_.dpcd_write(d::kMstmCtrl, ConstByteView(&ctrl, 1))) [[unlikely]] return DpMstStreamError::AuxFailed;
  const DpMstStreamError e = update_table(0, 0, d::kClearAllCount);
  if (e != DpMstStreamError::None) [[unlikely]] {
    const uint8_t off = 0;
    (void)aux_.dpcd_write(d::kMstmCtrl, ConstByteView(&off, 1));   // best effort: the failure being reported is `e`
    return e;
  }
  source_.enable();
  for (DpMstStreamState& s : streams_) s = DpMstStreamState{};
  link_rate_khz_ = link_rate_khz, lanes_ = lanes;
  active_ = true;
  return DpMstStreamError::None;
}

DpMstStreamError DpMstStreams::end() {
  if (!active_) return DpMstStreamError::None;
  DpMstStreamError first = DpMstStreamError::None;
  // Last payload first, so that no removal moves another payload.
  for (;;) {
    int32_t last = -1;
    for (uint32_t i = 0; i < DpMst::kStreams; ++i)
      if (streams_[i].active && (last < 0 || streams_[i].slots.start > streams_[last].slots.start)) last = static_cast<int32_t>(i);
    if (last < 0) break;
    const DpMstStreamError e = remove_stream(static_cast<uint8_t>(last));
    if (first == DpMstStreamError::None) first = e;
  }
  source_.disable();
  const uint8_t off = 0;
  if (!aux_.dpcd_write(d::kMstmCtrl, ConstByteView(&off, 1)) && first == DpMstStreamError::None) [[unlikely]] first = DpMstStreamError::AuxFailed;
  active_ = false;
  return first;
}

DpMstStreamError DpMstStreams::add_stream(uint8_t stream, const DpMstStreamRequest& request) {
  if (!active_) [[unlikely]] return DpMstStreamError::NotActive;
  if (stream >= DpMst::kStreams || request.pixel_khz == 0 || request.bpp == 0 || request.bpp > 0xffffffffu / 16) [[unlikely]]
    return DpMstStreamError::BadArgument;
  if (request.dsc_overhead < 0 || (request.dsc_overhead != 0 && request.dsc_overhead < fixed::kOne) || request.fec_overhead < 0 ||
      (request.fec_overhead != 0 && request.fec_overhead < fixed::kOne)) [[unlikely]]
    return DpMstStreamError::BadArgument;
  if (streams_[stream].active) [[unlikely]] return DpMstStreamError::StreamBusy;
  if (topology_ == nullptr) [[unlikely]] return DpMstStreamError::NoTopology;

  // Bandwidth: the mode's PBN (whole bits), then the DSC and FEC overheads; the rate governor takes the PBN before them.
  const uint32_t base_pbn = dp_mst_pbn(request.pixel_khz, request.bpp * 16);
  const fixed::Fp scaled = fixed::mul(fixed::mul(fixed::fp(base_pbn), effective_factor(request.dsc_overhead)),
                                      effective_factor(request.fec_overhead));
  const int64_t pbn64 = fixed::ceil_int(scaled);
  if (base_pbn == 0 || pbn64 <= 0 || pbn64 > 0xffff) [[unlikely]] return DpMstStreamError::BadArgument;   // PBN fields are 16 bits
  const uint32_t pbn = static_cast<uint32_t>(pbn64);

  DpRateGovernorInput rg_in;
  rg_in.pixel_khz = request.pixel_khz, rg_in.bpp = request.bpp, rg_in.link_rate_khz = link_rate_khz_, rg_in.lanes = lanes_;
  rg_in.pbn = base_pbn, rg_in.dsc_overhead = request.dsc_overhead, rg_in.fec_overhead = request.fec_overhead;
  DpRateGovernor rg;
  if (!compute_dp_rate_governor(rg_in, &rg)) [[unlikely]] return DpMstStreamError::BadArgument;

  const uint32_t count = dp_mst_slots_for_pbn(pbn, link_rate_khz_, lanes_);
  const uint32_t start = next_free_slot();
  if (count == 0 || count > DpMst::kSlots || start + count - 1 > DpMst::kSlots) [[unlikely]] return DpMstStreamError::NoSlots;

  uint32_t available = 0;
  if (!topology_->available_pbn(request.port, &available)) [[unlikely]] return DpMstStreamError::TopologyFailed;
  if (available < pbn) [[unlikely]] return DpMstStreamError::NoBandwidth;

  // The lowest VC payload id that no stream holds (1..63).
  uint64_t used = 0;
  for (const DpMstStreamState& s : streams_) used |= s.active ? uint64_t{1} << s.vcpi : 0;
  const uint8_t vcpi = static_cast<uint8_t>(__builtin_ctzll(~used & ~uint64_t{1}));   // bit 0 is never a VC id; at most 4 in use

  DpMstSlots before[DpMst::kStreams];
  current_slots(before);
  DpMstSlots after[DpMst::kStreams];
  current_slots(after);
  after[stream] = DpMstSlots{static_cast<uint8_t>(start), static_cast<uint8_t>(count)};

  // 1. The first branch's payload table.
  DpMstStreamError e = update_table(vcpi, static_cast<uint8_t>(start), static_cast<uint8_t>(count));
  if (e != DpMstStreamError::None) [[unlikely]] {
    (void)update_table(vcpi, static_cast<uint8_t>(start), 0);   // a table that took the entry but never said so
    return e;
  }
  // 2. The source's slots and rate governor.
  e = write_source(after);
  if (e == DpMstStreamError::None && source_.set_rate_governor(stream, rg) != DpMstError::None) [[unlikely]] e = DpMstStreamError::NoStream;
  if (e != DpMstStreamError::None) [[unlikely]] {
    (void)write_source(before);
    (void)update_table(vcpi, static_cast<uint8_t>(start), 0);
    return e;
  }
  // 3. ACT.
  e = trigger_act();
  if (e != DpMstStreamError::None) [[unlikely]] {
    (void)update_table(vcpi, static_cast<uint8_t>(start), 0);
    (void)write_source(before);
    (void)trigger_act();
    return e;
  }
  // 4. The branch devices down the path.
  if (!topology_->allocate_payload(request.port, vcpi, pbn)) [[unlikely]] {
    (void)update_table(vcpi, static_cast<uint8_t>(start), 0);
    (void)write_source(before);
    (void)trigger_act();
    (void)topology_->allocate_payload(request.port, vcpi, 0);   // whichever branches took it
    return DpMstStreamError::TopologyFailed;
  }
  DpMstStreamState& s = streams_[stream];
  s.active = true, s.vcpi = vcpi, s.port = request.port, s.pbn = pbn, s.slots = after[stream];
  return DpMstStreamError::None;
}

DpMstStreamError DpMstStreams::remove_stream(uint8_t stream) {
  if (!active_) [[unlikely]] return DpMstStreamError::NotActive;
  if (stream >= DpMst::kStreams) [[unlikely]] return DpMstStreamError::BadArgument;
  DpMstStreamState& gone = streams_[stream];
  if (!gone.active) [[unlikely]] return DpMstStreamError::NoStream;

  // The packed table closes the gap: every payload after this one moves down by its count.
  DpMstSlots after[DpMst::kStreams];
  for (uint32_t i = 0; i < DpMst::kStreams; ++i) {
    DpMstSlots s = streams_[i].active && i != stream ? streams_[i].slots : DpMstSlots{};
    if (s.count != 0 && s.start > gone.slots.start) s.start = static_cast<uint8_t>(s.start - gone.slots.count);
    after[i] = s;
  }
  DpMstStreamError first = update_table(gone.vcpi, gone.slots.start, 0);
  const DpMstStreamError source = write_source(after);
  if (first == DpMstStreamError::None) first = source;
  const DpMstStreamError act = trigger_act();
  if (first == DpMstStreamError::None) first = act;
  if (topology_ != nullptr && !topology_->allocate_payload(gone.port, gone.vcpi, 0) && first == DpMstStreamError::None) [[unlikely]]
    first = DpMstStreamError::TopologyFailed;
  for (uint32_t i = 0; i < DpMst::kStreams; ++i)
    if (streams_[i].active && i != stream) streams_[i].slots = after[i];
  gone = DpMstStreamState{};
  return first;
}

}  // namespace hardware::qcom_display
