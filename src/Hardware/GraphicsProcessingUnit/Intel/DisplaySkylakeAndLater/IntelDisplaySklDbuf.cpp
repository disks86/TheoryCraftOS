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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDbuf.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

// The slice tables of 12.9.5, indexed by the active-pipe mask (bit 0 = pipe A): one nibble of slice bits per pipe (pipe A in bits 3:0).
// 0: the set is not listed.
constexpr uint16_t kVersion11[16] = {0, 0x0001, 0x0010, 0x0021, 0x0200, 0x0201, 0x0210, 0x0211, 0, 0, 0, 0, 0, 0, 0, 0};
constexpr uint16_t kVersion12[16] = {0,      0x0003, 0x0030, 0x0012, 0x0300, 0x0201, 0x0210, 0x0211,
                                     0x3000, 0x2001, 0x2010, 0x2011, 0x2100, 0x2201, 0x2210, 0x2211};
constexpr uint16_t kVersion13[16] = {0,      0x0003, 0x00C0, 0x00C3, 0x0C00, 0x0C03, 0x0CC0, 0x0CC3,
                                     0x3000, 0x3003, 0x30C0, 0x30C3, 0x3C00, 0x3C03, 0x3CC0, 0x3CC3};
constexpr uint16_t kVersion13Joined[16] = {0, 0x000F, 0x00F0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
constexpr uint16_t kDg2[16] = {0,      0x0003, 0x0030, 0x0021, 0x0C00, 0x0C03, 0x0C30, 0x0C21,
                               0xC000, 0xC003, 0xC030, 0xC021, 0x8400, 0x8403, 0x8430, 0x8421};

constexpr uint32_t ceil_div(uint32_t a, uint32_t b) { return (a + b - 1u) / b; }

}  // namespace

const char* dbuf_status_name(DbufStatus status) {
  switch (status) {
    case DbufStatus::Ok: return "ok";
    case DbufStatus::PowerTimeout: return "DBUF slice power state did not follow the request";
    case DbufStatus::NotSupported: return "not supported on this platform";
    case DbufStatus::OutOfRange: return "MDCLK/CDCLK ratio does not fit its fields";
    case DbufStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

uint8_t dbuf_pipe_slices(const DisplayInfo& info, uint8_t active, bool joined, uint8_t pipe) {
  active &= 0xFu;
  if (pipe > 3 || !((active >> pipe) & 1u)) return 0;
  if (info.version < 11) return kDbufS1;
  const uint16_t* table = kVersion12;
  if (info.version == 11) table = kVersion11;
  else if (info.platform == Platform::Dg2) table = kDg2;
  else if (info.version >= 13) table = joined ? kVersion13Joined : kVersion13;
  return uint8_t((table[active] >> (4u * pipe)) & 0xFu);
}

uint8_t dbuf_slices_needed(const DisplayInfo& info, uint8_t active, bool joined) {
  uint8_t slices = kDbufS1;
  for (uint8_t pipe = 0; pipe < 4; ++pipe) slices |= dbuf_pipe_slices(info, active, joined, pipe);
  return slices;
}

bool dbuf_mbus_join_wanted(const DisplayInfo& info, uint8_t active) {
  return info.version >= 13 && info.platform != Platform::Dg2 && ((active & 0xFu) == 0x1u || (active & 0xFu) == 0x2u);
}

uint32_t dbuf_slice_blocks(const DisplayInfo& info) { return info.dbuf_slices ? info.dbuf_blocks / info.dbuf_slices : 0u; }

bool dbuf_pipe_range(const DisplayInfo& info, uint8_t active, bool joined, const uint16_t (&widths)[4], uint8_t pipe, DdbRange* out) {
  const uint8_t slices = dbuf_pipe_slices(info, active, joined, pipe);
  if (slices == 0) [[unlikely]] return false;
  // Weights of the pipes that share this slice set, in pipe order.
  uint64_t before = 0, total = 0, own = 0;
  for (uint8_t p = 0; p < 4; ++p) {
    if (dbuf_pipe_slices(info, active, joined, p) != slices) continue;
    if (widths[p] == 0) [[unlikely]] return false;
    if (p < pipe) before += widths[p];
    if (p == pipe) own = widths[p];
    total += widths[p];
  }
  const uint32_t slice = dbuf_slice_blocks(info);
  const uint64_t range = info.version < 11 ? uint64_t(info.dbuf_blocks) : uint64_t(__builtin_popcount(slices)) * slice;
  uint64_t base = info.version < 11 ? 0u : uint64_t(__builtin_ctz(slices)) * slice;
  // Without joining, S3/S4 are a separate MBUS: their blocks count from the start of S3.
  if (info.dbuf_slices == 4 && !joined && (slices & (kDbufS3 | kDbufS4)) && !(slices & (kDbufS1 | kDbufS2))) base -= 2u * slice;
  out->start = uint16_t(base + range * before / total);
  out->end = uint16_t(base + range * (before + own) / total);
  return true;
}

uint32_t dbuf_dbox_value(const DisplayInfo& info, uint8_t active, bool joined, uint8_t pipe) {
  if (info.version < 11) return 0;
  const uint32_t b2b = reg::MbusDboxB2bTransactionsMax(16) | reg::MbusDboxB2bTransactionsDelay(1) | reg::kMbusDboxRegulateB2bTransactionsEn.mask();
  if (info.version == 11) return reg::MbusDboxACredit(2) | reg::MbusDboxBCredit(8) | reg::MbusDboxBwCredit(1);
  if (info.platform == Platform::AlderLakeP) {
    return reg::MbusDboxACredit(joined ? 6 : 4) | reg::MbusDboxBCredit(8) | reg::MbusDboxBwCredit(2) | b2b;   // Wa_22010947358
  }
  if (info.version < 14) return reg::MbusDboxACredit(2) | reg::MbusDboxBCredit(12) | reg::MbusDboxBwCredit(2) | b2b;
  uint32_t value = reg::MbusDboxACredit(joined ? 12 : 8) | reg::MbusDboxBCredit(10) | reg::MbusDboxICredit(2) | b2b;
  if (info.version == 14 && info.release == 0) {
    // Banks: A/D and B/C. The 8-credit setting when the pipe is the only active one of its bank.
    const uint8_t partner = pipe == kPipeA ? kPipeD : pipe == kPipeD ? kPipeA : pipe == kPipeB ? kPipeC : kPipeB;
    value |= ((active >> partner) & 1u) ? reg::kMbusDboxBw4creditsMtl : reg::kMbusDboxBw8creditsMtl;
  }
  return value;
}

uint8_t dbuf_abox_credit_mask(const DisplayInfo& info) {
  if (info.version == 11 || info.platform == Platform::RocketLake) return 0x1;
  if (info.platform == Platform::Dg2) return 0x3;
  if (info.version == 12) return 0x7;   // Tiger Lake, DG1, Alder Lake-S: ABOX0 as well as ABOX1 and ABOX2
  return 0;                             // 9/10, Alder Lake-P, 14+
}

uint8_t dbuf_bw_buddy_mask(const DisplayInfo& info) {
  if (info.version < 12 || (info.discrete && info.platform != Platform::Dg1)) return 0;
  if (info.platform == Platform::RocketLake) return 0x1;
  if (info.version == 12) return 0x6;   // Tiger Lake, DG1, Alder Lake-S: ABOX1, ABOX2
  return 0x3;                           // 13+: ABOX0, ABOX1
}

uint32_t dbuf_bw_buddy_page_mask(const DisplayInfo& info, DramType type, uint8_t channels) {
  const bool lp = type == DramType::Lpddr4 || type == DramType::Lpddr5;
  const bool ddr = type == DramType::Ddr4 || type == DramType::Ddr5;
  // Wa_1409767108: Alder Lake-S, and Rocket Lake A steppings.
  const bool wa = info.platform == Platform::AlderLakeS || (info.platform == Platform::RocketLake && info.stepping.letter == 'A');
  if (wa) {
    if (channels == 1 && (ddr || lp)) return 0x1;
    if (channels == 2 && (ddr || lp)) return 0x3;
    return 0;
  }
  if (channels == 1 && ddr) return 0xF;
  if (channels == 2 && lp) return 0x1C;
  if (channels == 2 && type == DramType::Ddr4) return 0x1F;
  if (channels == 2 && type == DramType::Ddr5) return 0x1E;
  if (channels == 4 && lp) return 0x38;
  return 0;
}

DbufStatus IntelDisplaySklDbuf::set_slices(uint8_t slices) {
  DbufStatus result = DbufStatus::Ok;
  for (uint32_t s = 0; s < info_.dbuf_slices && s < 4; ++s) {
    const bool on = (slices >> s) & 1u;
    const uint32_t offset = reg::DbufCtlS(s);
    r_.update32(offset, reg::kDbufPowerRequest.mask(), on ? reg::kDbufPowerRequest.mask() : 0u);
    time_.delay_us(kSlicePowerUs);
    const uint32_t value = r_.read32(offset);
    if (value == 0xFFFFFFFFu) [[unlikely]] return DbufStatus::DeviceNotAnswering;
    if (bool(value & reg::kDbufPowerState.mask()) != on && result == DbufStatus::Ok) [[unlikely]] result = DbufStatus::PowerTimeout;
  }
  return result;
}

uint8_t IntelDisplaySklDbuf::enabled_slices() {
  uint8_t slices = 0;
  for (uint32_t s = 0; s < info_.dbuf_slices && s < 4; ++s) {
    const uint32_t value = r_.read32(reg::DbufCtlS(s));
    if (value == 0xFFFFFFFFu) [[unlikely]] return 0;
    slices |= (value & reg::kDbufPowerState.mask()) ? uint8_t(1u << s) : 0u;
  }
  return slices;
}

void IntelDisplaySklDbuf::init_trackers() {
  if (info_.version != 12 && info_.platform != Platform::Dg2) return;
  for (uint32_t s = 0; s < info_.dbuf_slices && s < 4; ++s) {
    r_.update32(reg::DbufCtlS(s), reg::kDbufTrackerStateServiceMask.mask(), reg::DbufTrackerStateService(8));
  }
}

void IntelDisplaySklDbuf::init_abox_credits() {
  const uint8_t mask = dbuf_abox_credit_mask(info_);
  const uint32_t fields = reg::kMbusAboxBtCreditPool1Mask.mask() | reg::kMbusAboxBtCreditPool2Mask.mask() | reg::kMbusAboxBCreditMask.mask() |
                          reg::kMbusAboxBwCreditMask.mask();
  const uint32_t value = reg::MbusAboxBtCreditPool1(16) | reg::MbusAboxBtCreditPool2(16) | reg::MbusAboxBCredit(1) | reg::MbusAboxBwCredit(1);
  for (uint32_t abox = 0; abox < 3; ++abox) {
    if ((mask >> abox) & 1u) r_.update32(reg::MbusAboxCtl(abox), fields, value);
  }
}

DbufStatus IntelDisplaySklDbuf::program_bw_buddy(DramType type, uint8_t channels) {
  const uint8_t aboxes = dbuf_bw_buddy_mask(info_);
  if (aboxes == 0) [[unlikely]] return DbufStatus::NotSupported;
  const uint32_t page_mask = dbuf_bw_buddy_page_mask(info_, type, channels);
  for (uint32_t i = 0; i < 3; ++i) {
    if (!((aboxes >> i) & 1u)) continue;
    if (page_mask == 0) {
      if (info_.version < 20) r_.set_bits32(reg::BwBuddyCtl(i), reg::kBwBuddyDisable.mask());
      continue;
    }
    r_.write32(reg::BwBuddyPageMask(i), page_mask);
    if (info_.version == 12) r_.update32(reg::BwBuddyCtl(i), reg::kBwBuddyTlbReqTimerMask.mask(), reg::BwBuddyTlbReqTimer(8));   // Wa_22010178259
  }
  return DbufStatus::Ok;
}

void IntelDisplaySklDbuf::mbus_join(uint8_t pipe) {
  const uint32_t select = pipe < 4 ? reg::kMbusJoinPipeSelectMask.place(pipe) : reg::kMbusJoinPipeSelectNone;
  r_.update32(reg::kMbusCtl, reg::kMbusJoin.mask() | reg::kMbusHashingModeMask.mask() | reg::kMbusJoinPipeSelectMask.mask(),
              reg::kMbusJoin.mask() | reg::kMbusHashingMode1x4 | select);
}

void IntelDisplaySklDbuf::mbus_unjoin() {
  r_.update32(reg::kMbusCtl, reg::kMbusJoin.mask() | reg::kMbusHashingModeMask.mask() | reg::kMbusJoinPipeSelectMask.mask(),
              reg::kMbusHashingMode2x2 | reg::kMbusJoinPipeSelectNone);
}

void IntelDisplaySklDbuf::program_dbox(uint8_t active, bool joined) {
  if (info_.version < 11) return;
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    if (((active >> pipe) & 1u) && info_.has_pipe(pipe)) r_.write32(reg::PipeMbusDboxCtl(pipe), dbuf_dbox_value(info_, active, joined, pipe));
  }
}

DbufStatus IntelDisplaySklDbuf::program_mdclk_ratio(uint32_t mdclk_khz, uint32_t cdclk_khz, bool joined) {
  if (info_.version < 20 || cdclk_khz == 0) [[unlikely]] return DbufStatus::NotSupported;
  const uint32_t ratio = ceil_div(mdclk_khz, cdclk_khz);
  if (ratio == 0) [[unlikely]] return DbufStatus::OutOfRange;
  const bool xe3p = info_.version >= 35;
  const driver::RegisterField throttle = xe3p ? reg::kXe3pMbusTranslationThrottleMinMask : reg::kMbusTranslationThrottleMinMask;
  const driver::RegisterField tracker = xe3p ? reg::kXe3pDbufMinTrackerStateServiceMask : reg::kDbufMinTrackerStateServiceMask;
  const uint32_t service = ratio * (joined ? 2u : 1u) - 1u;
  if (ratio - 1u > throttle.take(throttle.mask()) || service > tracker.take(tracker.mask())) [[unlikely]] return DbufStatus::OutOfRange;
  r_.update32(reg::kMbusCtl, throttle.mask(), throttle.place(ratio - 1u));
  for (uint32_t s = 0; s < info_.dbuf_slices && s < 4; ++s) r_.update32(reg::DbufCtlS(s), tracker.mask(), tracker.place(service));
  return DbufStatus::Ok;
}

}  // namespace hardware::intel_display_skl
