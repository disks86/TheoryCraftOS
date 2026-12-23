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
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklMst.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint32_t kSlotsPerMtp = 64;
constexpr uint32_t kFecStall = 1u << 23;   // CHICKEN_TRANS.FECSTALL_DIS_DPTSTREAM_DPTTG

uint64_t range_mask(uint8_t start, uint8_t count) {
  const uint64_t ones = count >= 64 ? ~uint64_t{0} : (uint64_t{1} << count) - 1u;
  return ones << start;
}

}  // namespace

uint32_t dp_pbn(uint32_t pixel_clock_khz, uint32_t bpp_x16, bool fec) {
  // PBN = clock x bpp / 8 x 64 / 54 x 1.006, the clock in MHz: with kHz and bpp x 16 the divisor is 8 x 54 x 1000 x 1000 x 16.
  const uint64_t numerator = uint64_t(pixel_clock_khz) * bpp_x16 * 64u * 1006u;
  constexpr uint64_t kDivisor = 8ull * 54u * 1000u * 1000u * 16u;
  uint64_t pbn = (numerator + kDivisor - 1u) / kDivisor;
  // FEC: 2.4 % parity plus the FEC markers, the link carries 97.2261 % payload.
  if (fec) pbn = (pbn * 1000000u + 972261u - 1u) / 972261u;
  return pbn > 0xFFFFFFFFu ? 0xFFFFFFFFu : uint32_t(pbn);
}

uint32_t dp_mst_slots(uint32_t pbn, uint32_t port_clock, uint8_t lanes) {
  // Link payload in kB/s: 8b/10b one byte per symbol per lane at the port clock; 128b/132b the port clock is the bit rate / 10 and
  // 128 of 132 bits are payload.
  const bool uhbr = port_clock >= 1000000;
  const uint64_t link_kBps = uhbr ? uint64_t(port_clock) * lanes * 10u * 128u / (8u * 132u) : uint64_t(port_clock) * lanes;
  if (link_kBps == 0) [[unlikely]] return 0;
  // One slot carries link/64; one PBN is 54/64 MB/s: a slot holds link_MBps / 54 PBN.
  return uint32_t((uint64_t(pbn) * 54000u + link_kBps - 1u) / link_kBps);
}

bool mst_allowed(const DisplayInfo& info, uint8_t port, DdiOutput output) {
  if (output != DdiOutput::Dp || !info.has_port(port)) return false;
  if (port == kPortA && info.version < 12) return false;
  if (port == kPortE && info.version < 11) return false;
  return true;
}

uint32_t mst_dpt_max_bpp_x16(const DisplayInfo& info, uint32_t port_clock, uint32_t pixel_clock_khz, bool dsc) {
  if (!dsc || port_clock < 1000000 || info.version >= 20 || pixel_clock_khz == 0) return 0;
  // 128b/132b: 32-bit symbols; port_clock is the link rate in 10 kbit/s, so the symbol clock in kHz is port_clock x 10 / 32 (rounded).
  const uint64_t symbol_khz = (uint64_t(port_clock) * 10u + 16u) / 32u;
  const uint64_t bpp = symbol_khz * 72u * 967100u / (uint64_t(pixel_clock_khz) * 1030000u);
  return uint32_t(bpp > 0x0FFFFFFFu ? 0x0FFFFFFFu : bpp) * 16u;
}

const char* mst_status_name(MstStatus status) {
  constexpr const char* kNames[] = {"ok", "MST not offered", "too many streams", "no time slots", "transcoder busy", "no such stream", "port",
                                    "TRANS_DDI_FUNC_CTL", "transcoder clock", "M/N", "sink payload table", "ACT", "sink ACT", "VRR", "FEC",
                                    "transcoder", "DSC interface bandwidth"};
  return uint32_t(status) < sizeof(kNames) / sizeof(kNames[0]) ? kNames[uint32_t(status)] : "?";
}

bool IntelDisplaySklMst::stream_slots(uint8_t transcoder, uint8_t* start, uint8_t* count) const {
  for (const Active& a : active_) {
    if (a.transcoder != transcoder) continue;
    *start = a.start, *count = a.count;
    return true;
  }
  return false;
}

bool IntelDisplaySklMst::allocate(uint8_t count, uint8_t* start) const {
  if (count == 0 || count > kSlotsPerMtp) [[unlikely]] return false;
  for (uint32_t s = 0; s + count <= kSlotsPerMtp; ++s) {
    if ((slots_ & range_mask(uint8_t(s), count)) == 0) {
      *start = uint8_t(s);
      return true;
    }
  }
  return false;
}

void IntelDisplaySklMst::chicken_misc3(const DpPortConfig& c, uint8_t transcoder, bool on) {
  // ADL-P D0+ (Wa_14013163432) and E0+ (Wa_14014143976).
  if (info_.platform != Platform::AlderLakeP || info_.stepping.code() < step('D', 0).code()) return;
  const bool fec = c.fec, uhbr = c.link.uhbr;
  uint32_t clear = reg::DpMstFecBsJitterWa(transcoder), set = 0;
  set |= on && (fec || uhbr) ? reg::DpMstFecBsJitterWa(transcoder) : 0u;
  if (info_.stepping.code() >= step('E', 0).code()) {
    clear |= reg::DpMstShortHblankWa(transcoder) | reg::DpMstDptDptpAlignWa(transcoder);
    set |= on && uhbr ? reg::DpMstShortHblankWa(transcoder) : 0u;
    set |= on && (fec || uhbr) ? reg::DpMstDptDptpAlignWa(transcoder) : 0u;
  }
  r_.update32(reg::kChickenMisc3, clear, set);
}

void IntelDisplaySklMst::stream_off(const DpPortConfig& c, const Active& a, IMstStreamHooks& hooks, bool clear_func) {
  const uint8_t t = a.transcoder;
  const uint32_t chicken = chicken_trans(info_, t);
  if (info_.version >= 12 && chicken != 0xFFFFFFFFu) r_.clear_bits32(chicken, kFecStall);
  (void)ddi_.vc_payload(t, c.link, false);
  (void)dpcd_write_payload(aux_, time_, a.vcpi, 0, 0);
  (void)dpcd_wait_act_handled(aux_, time_);
  (void)hooks.vrr(t, false);
  if (clear_func) ddi_.write_func_ctl(t, 0, 0);
  chicken_misc3(c, t, false);
  if (c.link.uhbr && t != c.link.transcoder) ddi_.write_dp2(t, false, 0);
  const bool own_clock = info_.version < 12 || t != c.link.transcoder;
  if (own_clock) (void)hooks.trans_clock(t, false);
}

MstStatus IntelDisplaySklMst::enable_stream(const DpPortConfig& c, const BufTransView& table, const SignalLevelRequest& levels, IDdiHooks& port_hooks,
                                            IPhyLevels* phy_levels, const MstStream& stream, IMstStreamHooks& hooks) {
  if (!c.link.mst || !mst_allowed(info_, c.link.port, c.output)) [[unlikely]] return MstStatus::NotAllowed;
  if (count_ == kMaxStreams) [[unlikely]] return MstStatus::TooManyStreams;
  const uint8_t t = stream.transcoder;
  if (!info_.has_transcoder(t) || t > kTranscoderD) [[unlikely]] return MstStatus::NotFound;
  for (const Active& a : active_)
    if (a.transcoder == t) [[unlikely]] return MstStatus::Busy;
  const uint32_t dpt_cap = mst_dpt_max_bpp_x16(info_, c.port_clock, stream.pixel_clock_khz, stream.dsc);
  if (dpt_cap != 0 && stream.bpp_x16 > dpt_cap) [[unlikely]] return MstStatus::DscInterface;
  // Time slots: slot 0 carries the MTP header on 8b/10b.
  const uint32_t pbn = dp_pbn(stream.pixel_clock_khz, stream.bpp_x16, c.fec);
  const uint32_t need = dp_mst_slots(pbn, c.port_clock, c.link.lanes);
  if (need == 0 || need > kSlotsPerMtp) [[unlikely]] return MstStatus::NoSlots;
  if (!c.link.uhbr) slots_ |= 1u;
  uint8_t start = 0;
  if (!allocate(uint8_t(need), &start)) [[unlikely]] {
    if (count_ == 0) slots_ = 0;
    return MstStatus::NoSlots;
  }
  const bool first = count_ == 0;
  if (first) {
    const DpPortStatus ps = port_.enable_link(c, table, levels, port_hooks, phy_levels, nullptr);
    if (ps != DpPortStatus::Ok) [[unlikely]] {
      slots_ = 0;
      return MstStatus::Port;
    }
  }
  // The lowest free VC id (1..4; one is always free since fewer than four streams run).
  uint8_t vcpi = 1;
  for (uint8_t id = kMaxStreams; id >= 1; --id) {
    bool taken = false;
    for (const Active& used : active_) taken |= used.transcoder != 0xFF && used.vcpi == id;
    vcpi = taken ? vcpi : id;
  }
  Active a;
  a.transcoder = t, a.vcpi = vcpi, a.start = start, a.count = uint8_t(need);
  bool func_written = false;
  const auto fail = [&](MstStatus s) {
    stream_off(c, a, hooks, func_written);
    if (first) {
      port_.disable_link(c, port_hooks);
      slots_ = 0;
    }
    return s;
  };
  if (!dpcd_write_payload(aux_, time_, vcpi, start, uint8_t(need))) [[unlikely]] return fail(MstStatus::Payload);
  const bool own_clock = info_.version < 12 || t != c.link.transcoder;
  if (own_clock && !hooks.trans_clock(t, true)) [[unlikely]] return fail(MstStatus::Clock);
  if (!hooks.m_n(t, need)) [[unlikely]] return fail(MstStatus::MN);
  TransDdiConfig f = c.func;
  f.transcoder = t, f.mode = c.link.uhbr ? DdiMode::Dp128b132b : DdiMode::DpMst, f.mst_master = c.link.transcoder;
  f.bpc = stream.bpc, f.hsync_high = stream.hsync_high, f.vsync_high = stream.vsync_high, f.port_sync_master = 0xFF;
  uint32_t ctl = 0, ctl2 = 0;
  if (trans_ddi_func_ctl(info_, f, &ctl, &ctl2) != FuncCtlStatus::Ok) [[unlikely]] return fail(MstStatus::FuncCtl);
  func_written = true;
  if (info_.version >= 13 && !first) ddi_.write_func_ctl(t, ctl, ctl2);
  if (c.link.uhbr) ddi_.write_dp2(t, true, uint64_t(stream.pixel_clock_khz) * 1000u);
  chicken_misc3(c, t, true);
  ddi_.write_msa_misc(t, stream.msa_misc);
  ddi_.write_func_ctl(t, ctl | (1u << 31), ctl2);
  if (!hooks.vrr(t, true)) [[unlikely]] return fail(MstStatus::Vrr);
  if (ddi_.vc_payload(t, c.link, true) != DdiStatus::Ok) [[unlikely]] return fail(MstStatus::Act);
  if (!dpcd_wait_act_handled(aux_, time_)) [[unlikely]] return fail(MstStatus::SinkAct);
  if (first && c.fec && ddi_.wait_fec(c.link, true) != DdiStatus::Ok) [[unlikely]] return fail(MstStatus::Fec);
  const uint32_t chicken = chicken_trans(info_, t);
  if (info_.version >= 12 && chicken != 0xFFFFFFFFu) r_.update32(chicken, kFecStall, c.fec ? kFecStall : 0u);
  if (!hooks.transcoder_enable(t)) [[unlikely]] return fail(MstStatus::Transcoder);
  for (Active& slot : active_) {
    if (slot.transcoder != 0xFF) continue;
    slot = a;
    break;
  }
  slots_ |= range_mask(start, uint8_t(need));
  ++count_;
  return MstStatus::Ok;
}

MstStatus IntelDisplaySklMst::disable_stream(const DpPortConfig& c, IDdiHooks& port_hooks, uint8_t transcoder, IMstStreamHooks& hooks) {
  Active* found = nullptr;
  for (Active& a : active_)
    if (a.transcoder == transcoder) found = &a;
  if (found == nullptr) [[unlikely]] return MstStatus::NotFound;
  // From version 12 the master's DP_TP_CTL drives the port: it goes last.
  if (info_.version >= 12 && transcoder == c.link.transcoder && count_ > 1) [[unlikely]] return MstStatus::Busy;
  hooks.transcoder_disable(transcoder);
  stream_off(c, *found, hooks, true);
  slots_ &= ~range_mask(found->start, found->count);
  *found = Active{};
  --count_;
  if (count_ == 0) {
    port_.disable_link(c, port_hooks);
    slots_ = 0;
  }
  return MstStatus::Ok;
}

}  // namespace hardware::intel_display_skl
