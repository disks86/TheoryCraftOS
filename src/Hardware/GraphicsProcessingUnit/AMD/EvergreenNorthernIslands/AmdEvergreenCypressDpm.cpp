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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenBtcDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRv7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTrinityDpm.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace eg = reg::eg;
namespace btc = reg::btc;
namespace r7 = reg::r7;
namespace r730 = reg::r730;
namespace sl = smc_layout;
using amd_radeon::IndexSpace;
using driver::RegisterField;

// R600R700.Dpm.md section 4: the display gap kinds.
constexpr uint32_t kGapVblankOrWm = 0, kGapVblank = 1, kGapIgnore = 3;
// The eight MRDCK* bits of MCLK_PWRMGT_CNTL (PDNB 15:8, RESET 23:16) and DLL_CNTL (BYPASS 31:24).
constexpr uint32_t kMrdckPdnb = 0xFFu << 8, kMrdckReset = 0xFFu << 16, kMrdckBypass = 0xFFu << 24;
// MEM_LS_ENABLE: bit 19 of every MC light-sleep register (the Evergreen companion names it on MC_CITF_MISC_VM_CG).
constexpr RegisterField kMemLsEnable = eg::kMcCitfMiscVmCg_MemLsEnable;
// The MC light-sleep registers.
constexpr uint32_t kMcLightSleep[] = {eg::kMcCitfMiscRdCg, eg::kMcCitfMiscWrCg, eg::kMcCitfMiscVmCg, eg::kMcHubMiscHubCg,
                                      eg::kMcHubMiscVmCg,  eg::kMcHubMiscSipCg, eg::kMcXpbClkGat,     eg::kVmL2Cg};
// The R600 trend-detection mode (R600_TD_DFLT): automatic.
constexpr uint32_t kSeqWaitChannels = 4;

uint32_t place(RegisterField f, uint32_t reg, uint32_t value) { return (reg & ~f.mask()) | f.place(value); }

// A big-endian writer over a fixed-size image; every put is bounds-checked against the view.
class BeWriter {
 public:
  explicit BeWriter(ByteView out) : out_(out) {}
  bool ok() const { return ok_; }
  void u8(uint32_t offset, uint32_t value) { put(offset, 1, value); }
  void u16(uint32_t offset, uint32_t value) { put(offset, 2, value); }
  void u32(uint32_t offset, uint32_t value) { put(offset, 4, value); }

 private:
  void put(uint32_t offset, uint32_t bytes, uint32_t value) {
    if (offset > out_.size() || bytes > out_.size() - offset) [[unlikely]] {
      ok_ = false;
      return;
    }
    for (uint32_t i = 0; i < bytes; ++i) out_[offset + i] = static_cast<uint8_t>(value >> (8 * (bytes - 1 - i)));
  }
  ByteView out_;
  bool ok_ = true;
};

void put_voltage(BeWriter& w, uint32_t base, const CySmcVoltage& v) {
  namespace vv = sl::rv770_smc_voltage_value;
  w.u16(base + vv::kValue, v.value);
  w.u8(base + vv::kIndex, v.index);
}

void put_level(BeWriter& w, uint32_t base, const CySmcLevel& l) {
  namespace pl = sl::rv770_smc_hw_performance_level;
  namespace sc = sl::rv770_smc_sclk_value;
  namespace mc = sl::rv770_smc_mclk_value;
  w.u8(base + pl::kArbValue, l.arb);
  w.u8(base + pl::kAcIndex, l.ac_index);   // the union with seqValue: Cypress uses ACIndex
  w.u8(base + pl::kDisplayWatermark, l.display_watermark);
  w.u8(base + pl::kGen2Pcie, l.gen2_pcie);
  w.u8(base + pl::kGen2Xsp, l.gen2_xsp);
  w.u8(base + pl::kBackbias, l.backbias);
  w.u8(base + pl::kStrobeMode, l.strobe_mode);
  w.u8(base + pl::kMcFlags, l.mc_flags);
  w.u32(base + pl::kAT, l.at);
  w.u32(base + pl::kBSp, l.bsp);
  const uint32_t s = base + pl::kSclk;
  w.u32(s + sc::kVCgSpllFuncCntl, l.spll_func_cntl);
  w.u32(s + sc::kVCgSpllFuncCntl2, l.spll_func_cntl_2);
  w.u32(s + sc::kVCgSpllFuncCntl3, l.spll_func_cntl_3);
  w.u32(s + sc::kVCgSpllSpreadSpectrum, l.spll_ss);
  w.u32(s + sc::kVCgSpllSpreadSpectrum2, l.spll_ss_2);
  w.u32(s + sc::kSclkValue, l.sclk);
  const uint32_t m = base + pl::kMclk;
  w.u32(m + mc::kVMpllAdFuncCntl, l.mpll_ad);
  w.u32(m + mc::kVMpllAdFuncCntl2, l.mpll_ad_2);
  w.u32(m + mc::kVMpllDqFuncCntl, l.mpll_dq);
  w.u32(m + mc::kVMpllDqFuncCntl2, l.mpll_dq_2);
  w.u32(m + mc::kVMclkPwrmgtCntl, l.mclk_pwrmgt);
  w.u32(m + mc::kVDllCntl, l.dll_cntl);
  w.u32(m + mc::kVMpllSs, l.mpll_ss1);
  w.u32(m + mc::kVMpllSs2, l.mpll_ss2);
  w.u32(m + mc::kMclkValue, l.mclk);
  put_voltage(w, base + pl::kVddc, l.vddc);
  put_voltage(w, base + pl::kMvdd, l.mvdd);
  put_voltage(w, base + pl::kVddci, l.vddci);
  w.u8(base + pl::kStateFlags, l.state_flags);
}

void put_state(BeWriter& w, uint32_t base, const CySmcSwState& state) {
  namespace ss = sl::rv770_smc_swstate;
  w.u8(base + ss::kFlags, state.flags);
  for (uint32_t i = 0; i < cy_dpm::kLevels; ++i) {
    w.u8(base + ss::kLevels + i * sl::rv770_smc_hw_performance_level::kSize, 0);   // the bounds check of the level's first byte
    put_level(w, base + ss::kLevels + i * sl::rv770_smc_hw_performance_level::kSize, state.levels[i]);
  }
}

static_assert(sl::rv770_smc_swstate::kLevelsBytes == cy_dpm::kLevels * sl::rv770_smc_hw_performance_level::kSize);
static_assert(sl::smc_evergreen_mcregisterset::kSize == cy_dpm::kMcSetRegisters * 4);
static_assert(sl::smc_evergreen_mcregisters::kDataBytes == cy_dpm::kMcSets * sl::smc_evergreen_mcregisterset::kSize);
static_assert(sl::smc_evergreen_mcregisters::kAddressBytes == cy_dpm::kMcSetRegisters * sl::smc_evergreen_mcregisteraddress::kSize);
static_assert(sl::rv770_smc_statetable::kLowSmioBytes == cy_dpm::kMaxVoltageSteps * 4);

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------
// Byte images.

bool cy_serialize_state(const CySmcSwState& state, ByteView out) {
  if (out.size() != sl::rv770_smc_swstate::kSize) [[unlikely]] return false;
  out.fill(0);
  BeWriter w(out);
  put_state(w, 0, state);
  return w.ok();
}

bool cy_serialize_table(const CySmcStateTable& table, ByteView out) {
  namespace st = sl::rv770_smc_statetable;
  namespace vm = sl::rv770_smc_voltagemasktable;
  if (out.size() != st::kSize) [[unlikely]] return false;
  out.fill(0);
  BeWriter w(out);
  w.u8(st::kThermalProtectType, table.thermal_protect_type);
  w.u8(st::kSystemFlags, table.system_flags);
  w.u8(st::kMaxVddcIndexInPpTable, table.max_vddc_index);
  w.u8(st::kExtraFlags, table.extra_flags);
  for (uint32_t i = 0; i < cy_dpm::kMaxVoltageSteps; ++i) {
    w.u8(st::kHighSmio + i, table.high_smio[i]);
    w.u32(st::kLowSmio + 4 * i, table.low_smio[i]);
  }
  for (uint32_t i = 0; i < 4; ++i) {
    w.u8(st::kVoltageMaskTable + vm::kHighMask + i, table.high_mask[i]);
    w.u32(st::kVoltageMaskTable + vm::kLowMask + 4 * i, table.low_mask[i]);
  }
  put_state(w, st::kInitialState, table.initial);
  put_state(w, st::kAcpiState, table.acpi);
  put_state(w, st::kDriverState, table.driver);
  put_state(w, st::kUlvState, table.ulv);
  return w.ok();
}

void cy_mc_address_list(CyMcRegisterTable* table) {
  struct Pair {
    uint32_t s0, s1;
  };
  static constexpr Pair kPairs[cy_dpm::kMcRegisters] = {
      {eg::kMcSeqRasTimingLp, eg::kMcSeqRasTiming},     {eg::kMcSeqCasTimingLp, eg::kMcSeqCasTiming},
      {eg::kMcSeqMiscTimingLp, eg::kMcSeqMiscTiming},   {eg::kMcSeqMiscTiming2Lp, eg::kMcSeqMiscTiming2},
      {eg::kMcSeqRdCtlD0Lp, eg::kMcSeqRdCtlD0},         {eg::kMcSeqRdCtlD1Lp, eg::kMcSeqRdCtlD1},
      {eg::kMcSeqWrCtlD0Lp, eg::kMcSeqWrCtlD0},         {eg::kMcSeqWrCtlD1Lp, eg::kMcSeqWrCtlD1},
      {eg::kMcSeqPmgCmdEmrsLp, eg::kMcPmgCmdEmrs},      {eg::kMcSeqPmgCmdMrsLp, eg::kMcPmgCmdMrs},
      {eg::kMcSeqPmgCmdMrs1Lp, eg::kMcPmgCmdMrs1},      {eg::kMcSeqMisc1, eg::kMcSeqMisc1},
      {eg::kMcSeqReserveM, eg::kMcSeqReserveM},         {eg::kMcSeqMisc3, eg::kMcSeqMisc3},
  };
  uint32_t i = 0;
  for (const Pair& p : kPairs) {
    table->addresses[i].s0 = static_cast<uint16_t>(p.s0 >> 2);
    table->addresses[i].s1 = static_cast<uint16_t>(p.s1 >> 2);
    ++i;
  }
  table->last = i;
}

uint32_t cy_mc_valid_mask(const CyMcRegisterTable& table) {
  uint32_t valid = 0;
  const uint32_t last = table.last < cy_dpm::kMcSetRegisters ? table.last : cy_dpm::kMcSetRegisters;
  const uint32_t entries = table.entry_count < cy_dpm::kMaxMcEntries ? table.entry_count : cy_dpm::kMaxMcEntries;
  for (uint32_t r = 0; r < last; ++r) {
    for (uint32_t e = 1; e < entries; ++e) {
      if (table.entries[e - 1].data[r] != table.entries[e].data[r]) {
        valid |= 1u << r;
        break;
      }
    }
  }
  return valid;
}

uint32_t cy_mc_entry_for(const CyMcRegisterTable& table, uint32_t mclk_10khz) {
  const uint32_t entries = table.entry_count < cy_dpm::kMaxMcEntries ? table.entry_count : cy_dpm::kMaxMcEntries;
  uint32_t i = 0;
  for (; i < entries; ++i) {
    if (mclk_10khz <= table.entries[i].mclk_max) break;
  }
  return i == entries && i > 0 ? i - 1 : i;
}

bool cy_serialize_mc_set(const CyMcRegisterTable& table, uint32_t entry, ByteView out) {
  if (out.size() != sl::smc_evergreen_mcregisterset::kSize) [[unlikely]] return false;
  out.fill(0);
  if (entry >= cy_dpm::kMaxMcEntries) [[unlikely]] return false;
  BeWriter w(out);
  const uint32_t last = table.last < cy_dpm::kMcSetRegisters ? table.last : cy_dpm::kMcSetRegisters;
  uint32_t slot = 0;
  for (uint32_t r = 0; r < last; ++r) {
    if ((table.valid & (1u << r)) == 0) continue;
    w.u32(4 * slot, table.entries[entry].data[r]);
    ++slot;
  }
  return w.ok();
}

bool cy_serialize_mc_table(const CyMcRegisterTable& table, const CyState& boot, ByteView out, const CyLevel* ulv) {
  namespace mr = sl::smc_evergreen_mcregisters;
  namespace ma = sl::smc_evergreen_mcregisteraddress;
  constexpr uint32_t kSet = sl::smc_evergreen_mcregisterset::kSize;
  if (out.size() != mr::kSize) [[unlikely]] return false;
  out.fill(0);
  BeWriter w(out);
  const uint32_t last = table.last < cy_dpm::kMcSetRegisters ? table.last : cy_dpm::kMcSetRegisters;
  uint32_t slot = 0;
  for (uint32_t r = 0; r < last; ++r) {
    if ((table.valid & (1u << r)) == 0) continue;
    w.u16(mr::kAddress + slot * ma::kSize + ma::kS0, table.addresses[r].s0);
    w.u16(mr::kAddress + slot * ma::kSize + ma::kS1, table.addresses[r].s1);
    ++slot;
  }
  w.u8(mr::kLast, slot);
  if (!w.ok()) [[unlikely]] return false;
  const uint32_t sets[cy_dpm::kMcSets] = {cy_mc_entry_for(table, boot.levels[0].mclk_10khz),
                                          ulv ? cy_mc_entry_for(table, ulv->mclk_10khz) : 0,
                                          cy_mc_entry_for(table, boot.levels[0].mclk_10khz),
                                          cy_mc_entry_for(table, boot.levels[1].mclk_10khz),
                                          cy_mc_entry_for(table, boot.levels[2].mclk_10khz)};
  for (uint32_t i = 0; i < cy_dpm::kMcSets; ++i) {
    if (!cy_serialize_mc_set(table, sets[i], out.subview(mr::kData + i * kSet, kSet))) [[unlikely]] return false;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Level rules.

uint32_t cy_xclk(uint32_t cg_clkpin_cntl, uint32_t spll_reference_10khz) {
  if (r7::kCgClkpinCntl_MuxTclkToXclk.take(cg_clkpin_cntl)) return cy_dpm::kTclk10khz;
  if (r7::kCgClkpinCntl_XtalinDivide.take(cg_clkpin_cntl)) return spll_reference_10khz / 4;
  return spll_reference_10khz;
}

uint8_t cy_mclk_frequency_ratio(bool barts_or_later, uint32_t mclk, bool strobe_mode) {
  if (strobe_mode) {
    if (mclk < 10000) return 0x00;
    if (mclk > 47500) return 0x0F;
    return static_cast<uint8_t>((mclk - 10000) / 2500);
  }
  const uint32_t low = barts_or_later ? 65000 : 40000, high = barts_or_later ? 135000 : 115000, base = barts_or_later ? 60000 : 40000;
  if (mclk < low) return 0x00;
  if (mclk > high) return 0x0F;
  return static_cast<uint8_t>((mclk - base) / 5000);
}

uint8_t cy_strobe_mode(bool gddr5, bool barts_or_later, uint32_t mclk) {
  if (!gddr5) return 0;
  const bool strobe = mclk <= cy_dpm::kStrobeThreshold;
  const uint8_t ratio = cy_mclk_frequency_ratio(barts_or_later, mclk, strobe);
  return static_cast<uint8_t>(ratio | (strobe ? sl::kSmcStrobeEnable : 0));
}

uint32_t cy_ibias(uint32_t mpll_reference_10khz, uint32_t clkf) {
  const uint64_t vco = uint64_t{clkf} * mpll_reference_10khz;
  if (mpll_reference_10khz == 10000) {   // 100 MHz reference
    if (vco > 500000) return 0xC6;
    if (vco > 400000) return 0x9D;
    if (vco > 330000) return 0x6C;
    if (vco > 250000) return 0x2B;
    if (vco > 160000) return 0x5B;
    if (vco > 120000) return 0x0A;
    return 0x4B;
  }
  // 27 MHz reference
  if (vco > 250000) return 0x8B;
  if (vco > 200000) return 0xCC;
  if (vco > 150000) return 0x9B;
  return 0x6B;
}

uint32_t cy_dll_speed(bool gddr5, uint32_t mclk) {
  struct Row {
    uint16_t min, max;
    uint8_t code;
  };
  static constexpr Row kRows[] = {{270, 320, 0x0F}, {240, 270, 0x0E}, {200, 240, 0x0D}, {180, 200, 0x0C}, {160, 180, 0x0B},
                                  {140, 160, 0x0A}, {120, 140, 0x09}, {110, 120, 0x08}, {95, 110, 0x07},  {85, 95, 0x06},
                                  {78, 85, 0x05},   {70, 78, 0x04},   {65, 70, 0x03},   {60, 65, 0x02},   {42, 60, 0x01},
                                  {0, 42, 0x00}};
  const uint32_t rate = static_cast<uint16_t>(uint64_t{mclk} * (gddr5 ? 4 : 2) / 1000);
  if (rate < kRows[0].max) {
    for (const Row& r : kRows) {
      if (rate > r.min && rate <= r.max) return r.code;
    }
  }
  return 0x0F;
}

uint32_t cy_decoded_reference_divider(uint32_t encoded) {
  switch (encoded) {
    case 0: return 1;
    case 16: return 2;
    case 17: return 3;
    case 18: return 2;
    case 19: return 3;
    case 20: return 4;
    case 21: return 5;
    default: return 0;
  }
}

uint32_t cy_burst_time(bool gddr5, uint32_t sclk, uint32_t mclk) {
  const uint32_t half = mclk / 2;
  if (half == 0) [[unlikely]] return 0;
  const uint64_t multiplier = gddr5 ? 1 : 2;
  const uint64_t r = 4 * multiplier * sclk / half;
  if (r <= 4) return 0;
  if (r < 8) return static_cast<uint32_t>(r - 4);
  const uint64_t burst = r / 2;
  return burst > 18 ? 18 : static_cast<uint32_t>(burst);
}

uint32_t cy_refresh_rate(uint32_t ramcfg, uint32_t misc0, uint32_t sclk) {
  const uint64_t rows = uint64_t{1} << (r7::kMcArbRamcfg_NoofrowsMask.take(ramcfg) + 10);
  const uint64_t rate = uint64_t{1} << ((misc0 & 3) + 3);
  // u32 arithmetic of the reference: (sclk x 10 x rate / rows - 32) / 64, wrapping below 32.
  const uint32_t scaled = static_cast<uint32_t>(uint64_t{sclk} * 10 * rate / rows);
  return (scaled - 32) / 64;
}

bool cy_thresholds(const CyState& state, uint32_t bsp, uint32_t high_bsp, uint32_t at[cy_dpm::kLevels], const CyActivity& activity) {
  const int64_t low = state.levels[0].sclk_10khz, medium = state.levels[1].sclk_10khz, high = state.levels[2].sclk_10khz;
  const int64_t rlp = activity.rlp, rmp = activity.rmp, lhp = activity.lhp, lmp = activity.lmp;
  constexpr int64_t ah = cy_dpm::kActivityHysteresis;
  if (rlp > 100 || rmp > 100 || lhp > 100 || lmp > 100) [[unlikely]] return false;
  uint8_t l[cy_dpm::kLevels], r[cy_dpm::kLevels];
  l[0] = 0;
  r[2] = 100;
  int64_t a_n = medium * lmp + low * (ah - rlp);
  int64_t a_d = low * (100 - rlp) + medium * lmp;
  if (a_d == 0) [[unlikely]] return false;
  l[1] = static_cast<uint8_t>(lmp - lmp * a_n / a_d);
  r[0] = static_cast<uint8_t>(rlp + (100 - rlp) * a_n / a_d);
  a_n = high * lhp + medium * (ah - rmp);
  a_d = medium * (100 - rmp) + high * lhp;
  if (a_d == 0) [[unlikely]] return false;
  l[2] = static_cast<uint8_t>(lhp - lhp * a_n / a_d);
  r[1] = static_cast<uint8_t>(rmp + (100 - rmp) * a_n / a_d);
  for (uint32_t i = 0; i < cy_dpm::kLevels; ++i) {
    const uint64_t p = i + 1 < cy_dpm::kLevels ? bsp : high_bsp;
    at[i] = eg::kCgAt_CgR.place(static_cast<uint32_t>(r[i] * p / 200)) | eg::kCgAt_CgL.place(static_cast<uint32_t>(l[i] * p / 200));
  }
  return true;
}

bool cy_voltage_lookup(const CyVoltageTable& table, uint16_t mv, CySmcVoltage* out) {
  const uint32_t count = table.count < cy_dpm::kMaxVoltageSteps ? table.count : cy_dpm::kMaxVoltageSteps;
  for (uint32_t i = 0; i < count; ++i) {
    if (mv <= table.entries[i].mv) {
      out->index = static_cast<uint8_t>(i);
      out->value = table.entries[i].mv;
      return true;
    }
  }
  return false;
}

void cy_trim_voltage_table(CyVoltageTable* table, uint32_t source_count) {
  // The table holds at most 32 entries already; a source longer than that keeps its last 32 (the caller fills them in that order).
  table->count = source_count < cy_dpm::kMaxVoltageSteps ? source_count : cy_dpm::kMaxVoltageSteps;
}

const char* cy_dpm_status_name(CyDpmStatus status) {
  switch (status) {
    case CyDpmStatus::Ok: return "ok";
    case CyDpmStatus::NotSetUp: return "not set up";
    case CyDpmStatus::NotEvergreen: return "not a Cypress-DPM chip";
    case CyDpmStatus::AlreadyEnabled: return "DPM already enabled";
    case CyDpmStatus::NotEnabled: return "DPM not enabled";
    case CyDpmStatus::BadVoltageTable: return "no usable voltage table";
    case CyDpmStatus::BadState: return "state not representable";
    case CyDpmStatus::NoDivider: return "no PLL dividers";
    case CyDpmStatus::AtomFailed: return "DynamicMemorySettings failed";
    case CyDpmStatus::SmcFirmware: return "SMC firmware not loaded";
    case CyDpmStatus::NoTables: return "SMC firmware header without tables";
    case CyDpmStatus::SramFailed: return "SMC SRAM write failed";
    case CyDpmStatus::SmcFailed: return "SMC message failed";
    case CyDpmStatus::SmcBusy: return "SMC did not stop";
  }
  return "?";
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Register helpers.

uint32_t AmdEvergreenCypressDpm::read(uint32_t reg) { return hw_.mmio.read32(reg); }
void AmdEvergreenCypressDpm::write(uint32_t reg, uint32_t value) { hw_.mmio.write32(reg, value); }
void AmdEvergreenCypressDpm::update(uint32_t reg, uint32_t mask, uint32_t value) {
  const uint32_t old = hw_.mmio.read32(reg);
  hw_.mmio.write32(reg, (old & ~mask) | (value & mask));
}

bool AmdEvergreenCypressDpm::message(uint8_t id) { return smc_.send(id).ok(); }

bool AmdEvergreenCypressDpm::soft_register(uint32_t offset, uint32_t value) {
  return sram_.write(uint32_t{soft_registers_} + offset, value);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Set-up.

void AmdEvergreenCypressDpm::setup(const CyBoard& board, amd_radeon::IAmdRadeonUvdClocks* uvd) {
  kernel::ScopedMutex guard(lock_);
  board_ = board;
  uvd_ = uvd;
  // cypress_dpm_setup_asic: rv740_read_clock_registers, the SMIO register, the memory type, the PCIe gen 2 status, ACPI PM.
  clocks_.spll_func_cntl = read(eg::kCgSpllFuncCntl);
  clocks_.spll_func_cntl_2 = read(eg::kCgSpllFuncCntl2);
  clocks_.spll_func_cntl_3 = read(eg::kCgSpllFuncCntl3);
  clocks_.spll_ss = read(eg::kCgSpllSpreadSpectrum);
  clocks_.spll_ss_2 = read(eg::kCgSpllSpreadSpectrum2);
  clocks_.mpll_ad = read(eg::kMpllAdFuncCntl);
  clocks_.mpll_ad_2 = read(eg::kMpllAdFuncCntl2);
  clocks_.mpll_dq = read(eg::kMpllDqFuncCntl);
  clocks_.mpll_dq_2 = read(eg::kMpllDqFuncCntl2);
  clocks_.mclk_pwrmgt = read(eg::kMclkPwrmgtCntl);
  clocks_.dll_cntl = read(eg::kDllCntl);
  clocks_.mpll_ss1 = read(eg::kMpllSs1);
  clocks_.mpll_ss2 = read(eg::kMpllSs2);
  s0_smio_ = read(r7::kS0VidLowerSmioCntl);
  gddr5_ = r7::kMcSeqMisc0_McSeqMisc0Gddr5Mask.take(read(r7::kMcSeqMisc0)) == r7::kMcSeqMisc0_McSeqMisc0Gddr5Value;
  const uint32_t speed = hw_.windows.indexed_read(IndexSpace::PciePort, eg::kPcieLcSpeedCntl);
  pcie_gen2_ = eg::kPcieLcSpeedCntl_LcOtherSideEverSentGen2.take(speed) && eg::kPcieLcSpeedCntl_LcOtherSideSupportsGen2.take(speed);
  boot_in_gen2_ = pcie_gen2_ && eg::kPcieLcSpeedCntl_LcCurrentDataRate.take(speed);
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_StaticPmEn.mask(), eg::kGeneralPwrmgt_StaticPmEn.mask());
  xclk_ = cy_xclk(read(r7::kCgClkpinCntl), board.spll_reference_10khz);
  // cypress_dpm_init.
  vddc_control_ = board.vddc_control;
  vddci_control_ = board.vddci_control;
  mvdd_control_ = board.mvdd_control;
  const AmdEvergreenChip& chip = hw_.chip;
  dll_default_on_ = chip.is(Family::Cypress) || chip.is(Family::Hemlock) || chip.is(Family::Juniper);
  gfx_clock_gating_ = !(chip.is(Family::Cypress) || chip.is(Family::Hemlock));
  btc_ = chip.btc();
  if (btc_) gfx_clock_gating_ = btc_board_.gfx_clock_gating;
  set_up_ = true;
}

void AmdEvergreenCypressDpm::setup_btc(const CyBtcBoard& btc) {
  kernel::ScopedMutex guard(lock_);
  btc_board_ = btc;
  if (btc_) gfx_clock_gating_ = btc.gfx_clock_gating;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Voltage and MVDD.

bool AmdEvergreenCypressDpm::voltage_tables() {
  if (board_.vddc.count == 0 || board_.vddc.count > cy_dpm::kMaxVoltageSteps) [[unlikely]] return false;
  if (vddci_control_ && (board_.vddci.count == 0 || board_.vddci.count > cy_dpm::kMaxVoltageSteps)) [[unlikely]] return false;
  return true;
}

void AmdEvergreenCypressDpm::mvdd_configuration() {
  const uint32_t general = read(eg::kGeneralPwrmgt);
  if (!eg::kGeneralPwrmgt_BackbiasPadEn.take(general)) {
    mvdd_high_index_ = 0;
    mvdd_low_index_ = 1;
    mvdd_control_ = false;
    return;
  }
  mvdd_high_index_ = eg::kGeneralPwrmgt_BackbiasValue.take(general) ? 1 : 0;
  mvdd_low_index_ = mvdd_high_index_ == 0 ? 1 : 0;
  if (!board_.memory_info) {
    mvdd_control_ = false;
    return;
  }
  // MEM_TYPE_GDDR3 0x30, MEM_TYPE_DDR3 0xB0 (the module's ucMemoryType & 0xF0).
  mvdd_split_ = board_.memory_type == 0x30 || board_.memory_type == 0xB0 ? cy_dpm::kMvddSplit : 0;
  if (mvdd_split_ == 0) mvdd_control_ = false;
}

void AmdEvergreenCypressDpm::mvdd_value(uint32_t mclk, CySmcVoltage* out) const {
  const bool low = mvdd_control_ && mclk <= mvdd_split_;
  out->index = low ? mvdd_low_index_ : mvdd_high_index_;
  out->value = low ? cy_dpm::kMvddLow : cy_dpm::kMvddHigh;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Dynamic AC timing: the MC sequencer register sets.

void AmdEvergreenCypressDpm::mc_config_all() {
  const bool mcd = hw_.chip.is(Family::Cypress) || hw_.chip.is(Family::Hemlock);
  write(mcd ? eg::kMcConfigMcd : eg::kMcConfig, 0xF);
  write(mcd ? eg::kMcCgConfigMcd : eg::kMcCgConfig, 0xF);
}

void AmdEvergreenCypressDpm::wait_for_mc_sequencer(uint8_t value) {
  const AmdEvergreenChip& chip = hw_.chip;
  const bool mcd = chip.is(Family::Cypress) || chip.is(Family::Hemlock);
  const uint32_t channels = mcd ? kSeqWaitChannels : chip.is(Family::Cedar) ? 1 : 2;
  for (uint32_t channel = 0; channel < channels; ++channel) {
    if (mcd) {
      update(eg::kMcConfigMcd, eg::kMcCgConfigMcd_McRdEnableMcd.mask(), eg::kMcCgConfigMcd_McRdEnableMcd.place(channel));
      update(eg::kMcCgConfigMcd, eg::kMcCgConfigMcd_McRdEnableMcd.mask(), eg::kMcCgConfigMcd_McRdEnableMcd.place(channel));
    } else {
      update(eg::kMcConfig, eg::kMcCgConfig_McRdEnable.mask(), eg::kMcCgConfig_McRdEnable.place(channel));
      update(eg::kMcCgConfig, eg::kMcCgConfig_McRdEnable.mask(), eg::kMcCgConfig_McRdEnable.place(channel));
    }
    // Bounded: a sequencer that never answers costs usec_timeout per channel (the reference goes on the same way).
    for (uint64_t us = 0; us < defs::kUsecTimeout; ++us) {
      if (eg::kMcSeqCg_CgSeqResp.take(read(eg::kMcSeqCg)) == value) break;
      hw_.time.delay_us(1);
    }
  }
}

bool AmdEvergreenCypressDpm::wait_mc_powerstate(bool set) {
  for (uint64_t us = 0; us < defs::kUsecTimeout; ++us) {
    if ((eg::kMcSeqStatusM_PmgPwrstate.take(read(eg::kMcSeqStatusM)) != 0) == set) return true;
    hw_.time.delay_us(1);
  }
  return false;
}

void AmdEvergreenCypressDpm::force_mc_s1(const CyState& boot) {
  if (eg::kMcSeqStatusM_PmgPwrstate.take(read(eg::kMcSeqStatusM))) return;   // already S1
  (void)atom_.set_ac_timing(boot.levels[0].mclk_10khz);   // a failure leaves the sequencer's current timings, as the reference does
  (void)wait_for_mc_idle(hw_);
  mc_config_all();
  for (uint32_t crtc = 0; crtc < hw_.chip.crtc_count(); ++crtc) wait_for_vblank(hw_, crtc);
  write(eg::kMcSeqCg, cy_dpm::kSeqYclkSuspend);
  wait_for_mc_sequencer(cy_dpm::kSeqYclkSuspend);
  const uint8_t strobe = cy_strobe_mode(gddr5_, hw_.chip.dce5(), boot.levels[0].mclk_10khz);
  uint32_t seq = eg::kMcSeqCg_CgSeqReq.place(cy_dpm::kSeqDramconfS1) | eg::kMcSeqCg_SeqCgResp.place(strobe);
  write(eg::kMcSeqCg, seq);
  (void)wait_mc_powerstate(true);
  seq = place(eg::kMcSeqCg_CgSeqReq, seq, cy_dpm::kSeqYclkResume);
  write(eg::kMcSeqCg, seq);
  wait_for_mc_sequencer(cy_dpm::kSeqYclkResume);
}

void AmdEvergreenCypressDpm::force_mc_s0(const CyState& boot) {
  // The AC timings of S1 copied to the S0 (_LP) shadows first.
  for (uint32_t i = 0; i < mc_.last && i < cy_dpm::kMcSetRegisters; ++i) {
    write(uint32_t{mc_.addresses[i].s0} << 2, read(uint32_t{mc_.addresses[i].s1} << 2));
  }
  (void)wait_for_mc_idle(hw_);
  mc_config_all();
  for (uint32_t crtc = 0; crtc < hw_.chip.crtc_count(); ++crtc) wait_for_vblank(hw_, crtc);
  write(eg::kMcSeqCg, cy_dpm::kSeqYclkSuspend);
  wait_for_mc_sequencer(cy_dpm::kSeqYclkSuspend);
  const uint8_t strobe = cy_strobe_mode(gddr5_, hw_.chip.dce5(), boot.levels[0].mclk_10khz);
  uint32_t seq = eg::kMcSeqCg_CgSeqReq.place(cy_dpm::kSeqDramconfS0) | eg::kMcSeqCg_SeqCgResp.place(strobe);
  write(eg::kMcSeqCg, seq);
  (void)wait_mc_powerstate(false);
  seq = place(eg::kMcSeqCg_CgSeqReq, seq, cy_dpm::kSeqYclkResume);
  write(eg::kMcSeqCg, seq);
  wait_for_mc_sequencer(cy_dpm::kSeqYclkResume);
}

bool AmdEvergreenCypressDpm::read_ac_timings() {
  const uint32_t count = board_.mclk_range_count;
  if (count == 0 || count > cy_dpm::kMaxMcRanges) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) {
    if (board_.mclk_ranges[i] == 0) [[unlikely]] return false;
    mc_.entries[i].mclk_max = board_.mclk_ranges[i];
    if (!atom_.set_ac_timing(board_.mclk_ranges[i])) [[unlikely]] return false;
    for (uint32_t r = 0; r < mc_.last && r < cy_dpm::kMcSetRegisters; ++r) {
      mc_.entries[i].data[r] = read(uint32_t{mc_.addresses[r].s1} << 2);
    }
  }
  mc_.entry_count = count;
  mc_.valid = cy_mc_valid_mask(mc_);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The clock values of a level.

CyDpmStatus AmdEvergreenCypressDpm::sclk_value(uint32_t sclk, CySmcLevel* level) {
  CyDividers d;
  if (!atom_.engine_dividers(sclk, &d)) [[unlikely]] return CyDpmStatus::NoDivider;
  const uint32_t reference = board_.spll_reference_10khz;
  if (reference == 0) [[unlikely]] return CyDpmStatus::NoDivider;
  const uint32_t reference_divider = 1 + d.ref_div;
  const uint32_t fbdiv = static_cast<uint32_t>(uint64_t{sclk} * reference_divider * d.post_div * 16384 / reference);
  uint32_t spll = clocks_.spll_func_cntl, spll2 = clocks_.spll_func_cntl_2, spll3 = clocks_.spll_func_cntl_3;
  uint32_t ss = clocks_.spll_ss, ss2 = clocks_.spll_ss_2;
  spll = place(eg::kCgSpllFuncCntl_SpllRefDiv, spll, d.ref_div);
  spll = place(eg::kCgSpllFuncCntl_SpllPdivA, spll, d.post_div);
  spll2 = place(eg::kCgSpllFuncCntl2_SclkMuxSel, spll2, 2);
  spll3 = place(eg::kCgSpllFuncCntl3_SpllFbDiv, spll3, fbdiv);
  spll3 |= eg::kCgSpllFuncCntl3_SpllDithen.mask();
  CySpread spread;
  if (board_.engine_ss && atom_.engine_spread(sclk * d.post_div, &spread) && spread.rate != 0) {
    const uint32_t clk_s = reference * 5 / (reference_divider * spread.rate);
    if (clk_s != 0) {
      const uint32_t clk_v = static_cast<uint32_t>(uint64_t{4} * spread.percentage * fbdiv / (uint64_t{clk_s} * 10000));
      ss = place(r7::kCgSpllSpreadSpectrum_ClksMask, ss, clk_s) | eg::kCgSpllSpreadSpectrum_Ssen.mask();
      ss2 = place(r7::kCgSpllSpreadSpectrum2_ClkvMask, ss2, clk_v);
    }
  }
  level->spll_func_cntl = spll;
  level->spll_func_cntl_2 = spll2;
  level->spll_func_cntl_3 = spll3;
  level->spll_ss = ss;
  level->spll_ss_2 = ss2;
  level->sclk = sclk;
  return CyDpmStatus::Ok;
}

CyDpmStatus AmdEvergreenCypressDpm::mclk_value(uint32_t mclk, bool strobe, bool dll_on, CySmcLevel* level) {
  CyDividers d;
  if (!atom_.memory_dividers(mclk, strobe, &d)) [[unlikely]] return CyDpmStatus::NoDivider;
  // Non-strobe mode with MC_SEQ_MISC7 bit 27 set: post divider 1.
  if (!strobe && (read(eg::kMcSeqMisc7) & 0x08000000) != 0) d.post_div = 1;
  const uint32_t ibias = cy_ibias(board_.mpll_reference_10khz, d.whole_fb_div);
  auto dividers = [&](uint32_t reg) {
    reg = place(eg::kMpllAdFuncCntl_Clkr, reg, d.ref_div);
    reg = place(eg::kMpllAdFuncCntl_YclkPostDiv, reg, d.post_div);
    reg = place(eg::kMpllAdFuncCntl_Clkf, reg, d.whole_fb_div);
    reg = place(eg::kMpllAdFuncCntl_Clkfrac, reg, d.frac_fb_div);
    return place(eg::kMpllAdFuncCntl_Ibias, reg, ibias);
  };
  const uint32_t vco = eg::kMpllAdFuncCntl2_VcoMode.mask();
  uint32_t ad = dividers(clocks_.mpll_ad);
  uint32_t ad2 = d.vco_mode ? clocks_.mpll_ad_2 | vco : clocks_.mpll_ad_2 & ~vco;
  uint32_t dq = clocks_.mpll_dq, dq2 = clocks_.mpll_dq_2;
  if (gddr5_) {
    dq = dividers(dq);
    const uint32_t pdnb = eg::kMpllAdFuncCntl_Pdnb.mask();   // the DQ register has the AD layout
    dq = strobe ? dq & ~pdnb : dq | pdnb;
    dq2 = d.vco_mode ? dq2 | vco : dq2 & ~vco;
  }
  uint32_t ss1 = clocks_.mpll_ss1, ss2 = clocks_.mpll_ss2;
  CySpread spread;
  if (board_.memory_ss && atom_.memory_spread(mclk * d.post_div, &spread)) {
    const uint32_t decoded = cy_decoded_reference_divider(d.ref_div);
    if (decoded == 0 || spread.rate == 0) [[unlikely]] return CyDpmStatus::NoDivider;
    const uint32_t clk_s = board_.mpll_reference_10khz * 5 / (decoded * spread.rate);
    if (clk_s == 0) [[unlikely]] return CyDpmStatus::NoDivider;
    const uint64_t feedback = uint64_t{0x4000} * d.whole_fb_div + uint64_t{0x800} * d.frac_fb_div;
    const uint32_t clk_v = static_cast<uint32_t>(uint64_t{spread.percentage} * feedback / (uint64_t{clk_s} * 625));
    ss1 = place(eg::kMpllSs1_Clkv, ss1, clk_v);
    ss2 = place(eg::kMpllSs2_Clks, ss2, clk_s);
  }
  uint32_t pwrmgt = place(eg::kMclkPwrmgtCntl_DllSpeed, clocks_.mclk_pwrmgt, cy_dll_speed(gddr5_, mclk));
  pwrmgt = dll_on ? pwrmgt | kMrdckPdnb : pwrmgt & ~kMrdckPdnb;
  level->mclk = mclk;
  level->mpll_ad = ad;
  level->mpll_ad_2 = ad2;
  level->mpll_dq = dq;
  level->mpll_dq_2 = dq2;
  level->mclk_pwrmgt = pwrmgt;
  level->dll_cntl = clocks_.dll_cntl;
  level->mpll_ss1 = ss1;
  level->mpll_ss2 = ss2;
  return CyDpmStatus::Ok;
}

CyDpmStatus AmdEvergreenCypressDpm::level_value(const CyLevel& in, uint8_t watermark, CySmcLevel* out) {
  if (in.sclk_10khz == 0 || in.mclk_10khz == 0 || in.sclk_10khz > 0xFFFFFF || in.mclk_10khz > 0xFFFFFF) [[unlikely]] {
    return CyDpmStatus::BadState;
  }
  const bool gen2 = (in.flags & power_state::kFlagPcieGen2) != 0;
  out->gen2_pcie = pcie_gen2_ && gen2 ? 1 : 0;
  out->gen2_xsp = gen2 ? 1 : 0;
  out->backbias = (in.flags & power_state::kFlagBackbias) != 0 ? 1 : 0;
  out->display_watermark = watermark;
  CyDpmStatus status = sclk_value(in.sclk_10khz, out);
  if (status != CyDpmStatus::Ok) [[unlikely]] return status;
  // The stutter threshold of the Cypress chips is 0 (stutter off), so only EDC and strobe set mcFlags there; BTC enables self-refresh
  // stutter on GDDR5 for the levels at or below its threshold (15.7.1).
  out->mc_flags = 0;
  const uint32_t stutter = btc_ ? btc_board_.stutter_threshold_10khz : 0;
  if (gddr5_ && stutter != 0 && in.mclk_10khz <= stutter) out->mc_flags |= sl::kSmcMcStutterEn;
  const bool barts = hw_.chip.dce5();
  if (gddr5_) {
    out->mc_flags |= in.mclk_10khz > cy_dpm::kEdcReadThreshold ? sl::kSmcMcEdcRdFlag : 0;
    out->mc_flags |= in.mclk_10khz > cy_dpm::kEdcWriteThreshold ? sl::kSmcMcEdcWrFlag : 0;
    out->strobe_mode = cy_strobe_mode(true, barts, in.mclk_10khz);
    bool dll_on = dll_default_on_;
    if ((out->strobe_mode & sl::kSmcStrobeEnable) != 0) {
      const uint32_t limit = (read(eg::kMcSeqMisc7) >> 16) & 0xF;
      const uint32_t source = cy_mclk_frequency_ratio(barts, in.mclk_10khz, true) >= limit ? eg::kMcSeqMisc5 : eg::kMcSeqMisc6;
      dll_on = ((read(source) >> 1) & 1) != 0;
    }
    status = mclk_value(in.mclk_10khz, (out->strobe_mode & sl::kSmcStrobeEnable) != 0, dll_on, out);
  } else {
    status = mclk_value(in.mclk_10khz, true, true, out);
  }
  if (status != CyDpmStatus::Ok) [[unlikely]] return status;
  if (vddc_control_ && !cy_voltage_lookup(board_.vddc, in.vddc, &out->vddc)) [[unlikely]] return CyDpmStatus::BadState;
  if (vddci_control_ && !cy_voltage_lookup(board_.vddci, in.vddci, &out->vddci)) [[unlikely]] return CyDpmStatus::BadState;
  mvdd_value(in.mclk_10khz, &out->mvdd);
  return CyDpmStatus::Ok;
}

CyDpmStatus AmdEvergreenCypressDpm::state_value(const CyState& state, CySmcSwState* out) {
  *out = CySmcSwState();
  out->flags = state.disallow_on_dc ? 0 : sl::kPpsmcSwstateFlagDc;
  static constexpr uint8_t kWatermarks[cy_dpm::kLevels] = {sl::kPpsmcDisplayWatermarkLow, sl::kPpsmcDisplayWatermarkLow,
                                                            sl::kPpsmcDisplayWatermarkHigh};
  static constexpr uint8_t kArb[cy_dpm::kLevels] = {cy_dpm::kArbF1, cy_dpm::kArbF2, cy_dpm::kArbF3};
  uint32_t at[cy_dpm::kLevels];
  const CyActivity activity = btc_ ? btc_activity(state.uvd, btc_board_.uvd_high_speed) : CyActivity();
  if (!cy_thresholds(state, bsp_, high_bsp_, at, activity)) [[unlikely]] return CyDpmStatus::BadState;
  for (uint32_t i = 0; i < cy_dpm::kLevels; ++i) {
    CySmcLevel& level = out->levels[i];
    const CyDpmStatus status = level_value(state.levels[i], kWatermarks[i], &level);
    if (status != CyDpmStatus::Ok) [[unlikely]] return status;
    level.arb = kArb[i];
    level.ac_index = dynamic_ac_timing_ ? static_cast<uint8_t>(2 + i) : 0;
    level.bsp = i + 1 < cy_dpm::kLevels ? dsp_ : psp_;
    level.at = at[i];
  }
  return CyDpmStatus::Ok;
}

CyDpmStatus AmdEvergreenCypressDpm::initial_state(const CyState& boot) {
  CySmcLevel& l = table_.initial.levels[0];
  l = CySmcLevel();
  l.mpll_ad = clocks_.mpll_ad;
  l.mpll_ad_2 = clocks_.mpll_ad_2;
  l.mpll_dq = clocks_.mpll_dq;
  l.mpll_dq_2 = clocks_.mpll_dq_2;
  l.mclk_pwrmgt = clocks_.mclk_pwrmgt;
  l.dll_cntl = clocks_.dll_cntl;
  l.mpll_ss1 = clocks_.mpll_ss1;
  l.mpll_ss2 = clocks_.mpll_ss2;
  l.mclk = boot.levels[0].mclk_10khz;
  l.spll_func_cntl = clocks_.spll_func_cntl;
  l.spll_func_cntl_2 = clocks_.spll_func_cntl_2;
  l.spll_func_cntl_3 = clocks_.spll_func_cntl_3;
  l.spll_ss = clocks_.spll_ss;
  l.spll_ss_2 = clocks_.spll_ss_2;
  l.sclk = boot.levels[0].sclk_10khz;
  l.arb = cy_dpm::kArbF0;
  l.ac_index = 0;
  // The boot voltages must be in the tables (the reference ignores a miss and leaves index and value 0; here it is an error, since the
  // SMC would program the first table entry).
  if (vddc_control_ && !cy_voltage_lookup(board_.vddc, boot.levels[0].vddc, &l.vddc)) [[unlikely]] return CyDpmStatus::BadState;
  if (vddci_control_ && !cy_voltage_lookup(board_.vddci, boot.levels[0].vddci, &l.vddci)) [[unlikely]] return CyDpmStatus::BadState;
  l.mvdd.index = mvdd_high_index_;
  l.mvdd.value = cy_dpm::kMvddHigh;
  l.at = eg::kCgAt_CgR.place(0xFFFF) | eg::kCgAt_CgL.place(0);
  l.bsp = dsp_;
  l.gen2_pcie = boot_in_gen2_ ? 1 : 0;
  l.gen2_xsp = (boot.levels[0].flags & power_state::kFlagPcieGen2) != 0 ? 1 : 0;
  if (gddr5_) {
    l.strobe_mode = cy_strobe_mode(true, hw_.chip.dce5(), l.mclk);
    l.mc_flags = l.mclk > cy_dpm::kEdcReadThreshold ? sl::kSmcMcEdcRdFlag | sl::kSmcMcEdcWrFlag : 0;
  }
  table_.initial.levels[1] = l;
  table_.initial.levels[2] = l;
  table_.initial.flags |= sl::kPpsmcSwstateFlagDc;
  return CyDpmStatus::Ok;
}

CyDpmStatus AmdEvergreenCypressDpm::acpi_state() {
  table_.acpi = table_.initial;
  table_.acpi.flags &= static_cast<uint8_t>(~sl::kPpsmcSwstateFlagDc);
  CySmcLevel& l = table_.acpi.levels[0];
  if (board_.acpi_vddc != 0) {
    if (vddc_control_ && !cy_voltage_lookup(board_.vddc, board_.acpi_vddc, &l.vddc)) [[unlikely]] return CyDpmStatus::BadState;
    l.gen2_pcie = pcie_gen2_ && board_.acpi_pcie_gen2 ? 1 : 0;
    l.gen2_xsp = board_.acpi_pcie_gen2 ? 1 : 0;
  } else {
    if (vddc_control_ && !cy_voltage_lookup(board_.vddc, board_.min_vddc, &l.vddc)) [[unlikely]] return CyDpmStatus::BadState;
    l.gen2_pcie = 0;
  }
  if (board_.acpi_vddci != 0 && vddci_control_ && !cy_voltage_lookup(board_.vddci, board_.acpi_vddci, &l.vddci)) [[unlikely]] {
    return CyDpmStatus::BadState;
  }
  l.mpll_ad = clocks_.mpll_ad & ~eg::kMpllAdFuncCntl_Pdnb.mask();
  l.mpll_ad_2 = clocks_.mpll_ad_2 | eg::kMpllAdFuncCntl2_BiasGenPdnb.mask() | eg::kMpllAdFuncCntl2_ResetEn.mask();
  l.mpll_dq = gddr5_ ? clocks_.mpll_dq & ~eg::kMpllAdFuncCntl_Pdnb.mask() : clocks_.mpll_dq;
  l.mpll_dq_2 = clocks_.mpll_dq_2 | eg::kMpllAdFuncCntl2_BiasGenPdnb.mask() | eg::kMpllAdFuncCntl2_ResetEn.mask() |
                eg::kMpllAdFuncCntl2_Bypass.mask();
  l.mclk_pwrmgt = (clocks_.mclk_pwrmgt | kMrdckReset) & ~kMrdckPdnb;
  l.dll_cntl = clocks_.dll_cntl | kMrdckBypass;
  l.mclk = 0;
  uint32_t spll = clocks_.spll_func_cntl;
  if (!hw_.chip.at_least(Family::Palm)) {   // Evergreen only (<= Hemlock)
    spll |= eg::kCgSpllFuncCntl_SpllReset.mask() | eg::kCgSpllFuncCntl_SpllSleep.mask() | eg::kCgSpllFuncCntl_SpllBypassEn.mask();
  }
  l.spll_func_cntl = spll;
  l.spll_func_cntl_2 = place(eg::kCgSpllFuncCntl2_SclkMuxSel, clocks_.spll_func_cntl_2, 4);
  l.spll_func_cntl_3 = clocks_.spll_func_cntl_3;
  l.sclk = 0;
  mvdd_value(0, &l.mvdd);
  if (dynamic_ac_timing_) l.ac_index = btc_ ? 0 : 1;   // 15.7.1: BTC's ACPI state uses set 0 (set 1 is the ULV state's)
  table_.acpi.levels[1] = l;
  table_.acpi.levels[2] = l;
  return CyDpmStatus::Ok;
}

CyDpmStatus AmdEvergreenCypressDpm::ulv_state() {
  // 15.7.1 ULV: the level three times, arbiter set F0, MC register set 1, the DC flag; the ULV control registers.
  CySmcLevel level;
  const CyDpmStatus status = level_value(btc_board_.ulv_level, sl::kPpsmcDisplayWatermarkLow, &level);
  if (status != CyDpmStatus::Ok) [[unlikely]] return status;
  level.arb = cy_dpm::kArbF0;
  level.ac_index = dynamic_ac_timing_ ? 1 : 0;
  for (CySmcLevel& l : table_.ulv.levels) l = level;
  table_.ulv.flags |= sl::kPpsmcSwstateFlagDc;
  write(btc::kCgUlvControl, btc_dpm::kUlvControl);
  write(btc::kCgUlvParameter, btc_dpm::kUlvParameter);
  return CyDpmStatus::Ok;
}

bool AmdEvergreenCypressDpm::btc_mc_registers() {
  if (!btc_board_.vbios_mc) {
    btc_mc_status_ = BtcMcStatus::NoRanges;
    return false;
  }
  BtcMcInputs in;
  in.pmg_cmd_emrs = read(btc::kMcPmgCmdEmrs);
  in.pmg_cmd_mrs = read(btc::kMcPmgCmdMrs);
  in.pmg_cmd_mrs1 = read(btc::kMcPmgCmdMrs1);
  in.gddr5 = gddr5_;
  btc_mc_status_ = btc_mc_table(*btc_board_.vbios_mc, in, &mc_);
  return btc_mc_status_ == BtcMcStatus::Ok;
}

void AmdEvergreenCypressDpm::btc_arb_set0(const CyLevel& level) {
  // Arbiter set 0: the DRAM timings ATOM writes for the clock pair, the refresh rate (POWERMODE0) and the burst time (STATE0).
  (void)atom_.set_engine_dram_timings(level.sclk_10khz, level.mclk_10khz);   // a failure keeps the set's current timings
  const uint32_t refresh = cy_refresh_rate(read(r7::kMcArbRamcfg), read(r7::kMcSeqMisc0), level.sclk_10khz);
  update(btc::kMcArbRfshRate, btc::kMcArbRfshRate_Powermode0.mask(), btc::kMcArbRfshRate_Powermode0.place(refresh));
  const uint32_t burst = cy_burst_time(gddr5_, level.sclk_10khz, level.mclk_10khz);
  update(btc::kMcArbBurstTime, btc::kMcArbBurstTime_State0.mask(), btc::kMcArbBurstTime_State0.place(burst));
}

void AmdEvergreenCypressDpm::btc_clock_gating(bool enable) {
  const BtcCgSequences cg = btc_cg_sequences(hw_.chip);
  if (btc_board_.gfx_clock_gating) btc_apply_sequence(hw_.mmio, enable ? cg.cgcg_enable : cg.cgcg_disable);
  if (btc_board_.mg_clock_gating) btc_apply_sequence(hw_.mmio, enable ? cg.mgcg_enable : cg.mgcg_disable);
  if (btc_board_.light_sleep) btc_apply_sequence(hw_.mmio, enable ? cg.sysls_enable : cg.sysls_disable);
}

void AmdEvergreenCypressDpm::program_response_times() {
  // cypress_program_response_times, then rv770_program_response_times (7.8).
  (void)soft_register(sl::kRv770SmcSoftRegisterMclkSwitchLim, cy_dpm::kMclkSwitchLimit * xclk_ / 100);
  (void)soft_register(sl::kRv770SmcSoftRegisterMvddChgTime, cy_dpm::kMvddChangeTime);
  (void)soft_register(sl::kRv770SmcSoftRegisterMcBlockDelay, cy_dpm::kMcBlockDelay);
  const uint64_t voltage = board_.voltage_response_us != 0 ? board_.voltage_response_us : cy_dpm::kDefaultResponseUs;
  const uint64_t backbias = board_.backbias_response_us != 0 ? board_.backbias_response_us : cy_dpm::kDefaultResponseUs;
  (void)soft_register(sl::kRv770SmcSoftRegisterDelayVreg, static_cast<uint32_t>(voltage * xclk_ / 1600));
  (void)soft_register(sl::kRv770SmcSoftRegisterDelayBbias, static_cast<uint32_t>(backbias * xclk_ / 1600));
  (void)soft_register(sl::kRv770SmcSoftRegisterDelayAcpi, static_cast<uint32_t>(uint64_t{cy_dpm::kAcpiDelayUs} * xclk_ / 1600));
  (void)soft_register(sl::kRv770SmcSoftRegisterMclkChgTimeout,
                      static_cast<uint32_t>(uint64_t{cy_dpm::kVbiTimeoutUs} * xclk_ / 1600));
  if (board_.lombok) (void)soft_register(sl::kRv770SmcSoftRegisterIsAsicLombok, 1);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Clock gating, spread spectrum, PCIe.

void AmdEvergreenCypressDpm::gfx_clock_gating(bool on) {
  amd_radeon::AmdRadeonRegisterAccess& w = hw_.windows;
  const uint32_t sclk = eg::kSclkPwrmgtCntl;
  // Light sleep is on for every Cypress-DPM chip (eg_pi->light_sleep).
  if (on) {
    write(eg::kGrbmGfxIndex, cy_dpm::kGrbmBroadcast);
    for (uint32_t tile = eg::kCgCglsTile0; tile <= eg::kCgCglsTile11; ++tile) w.indexed_write(IndexSpace::Cg, tile, 0xFFFFFFFF);
    update(sclk, eg::kSclkPwrmgtCntl_DynLightSleepEn.mask(), eg::kSclkPwrmgtCntl_DynLightSleepEn.mask());
    update(sclk, eg::kSclkPwrmgtCntl_DynGfxClkOffEn.mask(), eg::kSclkPwrmgtCntl_DynGfxClkOffEn.mask());
    return;
  }
  update(sclk, eg::kSclkPwrmgtCntl_DynGfxClkOffEn.mask(), 0);
  update(sclk, eg::kSclkPwrmgtCntl_GfxClkForceOn.mask(), eg::kSclkPwrmgtCntl_GfxClkForceOn.mask());
  update(sclk, eg::kSclkPwrmgtCntl_GfxClkForceOn.mask(), 0);
  (void)read(eg::kGbAddrConfig);
  update(sclk, eg::kSclkPwrmgtCntl_DynLightSleepEn.mask(), 0);
  write(eg::kGrbmGfxIndex, cy_dpm::kGrbmBroadcast);
  for (uint32_t tile = eg::kCgCglsTile0; tile <= eg::kCgCglsTile11; ++tile) w.indexed_write(IndexSpace::Cg, tile, 0);
}

void AmdEvergreenCypressDpm::mg_clock_gating(bool on) {
  amd_radeon::AmdRadeonRegisterAccess& w = hw_.windows;
  write(eg::kGrbmGfxIndex, cy_dpm::kGrbmBroadcast);
  const uint32_t locals[] = {eg::kCgCgttLocal0, eg::kCgCgttLocal1, eg::kCgCgttLocal2, eg::kCgCgttLocal3};
  if (on) {
    // CYPRESS_MGCGTTLOCAL0..3_DFLT are all 0 (LOCAL1 written as value & 0xFFFFCFFF, still 0).
    for (const uint32_t reg : locals) w.indexed_write(IndexSpace::Cg, reg, 0);
    const AmdEvergreenChip& chip = hw_.chip;
    write(eg::kCgtsSmCtrlReg, chip.is(Family::Cedar)     ? cy_dpm::kCgtsSmCtrlCedar
                              : chip.is(Family::Redwood) ? cy_dpm::kCgtsSmCtrlRedwood
                                                         : cy_dpm::kCgtsSmCtrlOther);
    for (const uint32_t reg : kMcLightSleep) update(reg, kMemLsEnable.mask(), kMemLsEnable.mask());
    return;
  }
  for (const uint32_t reg : locals) w.indexed_write(IndexSpace::Cg, reg, 0xFFFFFFFF);
  write(eg::kCgtsSmCtrlReg, cy_dpm::kCgtsSmCtrlOff);
}

void AmdEvergreenCypressDpm::spread_spectrum(bool on) {
  if (on) {
    if (board_.engine_ss) update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_DynSpreadSpectrumEn.mask(), ~0u);
    if (board_.memory_ss) update(eg::kMpllCntlMode, eg::kMpllCntlMode_SsSsen.mask(), ~0u);
    return;
  }
  update(eg::kCgSpllSpreadSpectrum, eg::kCgSpllSpreadSpectrum_Ssen.mask(), 0);
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_DynSpreadSpectrumEn.mask(), 0);
  update(eg::kMpllCntlMode, eg::kMpllCntlMode_SsSsen.mask(), 0);
  update(eg::kMpllCntlMode, eg::kMpllCntlMode_SsDsmodeEn.mask(), 0);
}

void AmdEvergreenCypressDpm::dynamic_pcie_gen2(bool on) {
  amd_radeon::AmdRadeonRegisterAccess& w = hw_.windows;
  uint32_t speed = w.indexed_read(IndexSpace::PciePort, eg::kPcieLcSpeedCntl);
  const bool ever = eg::kPcieLcSpeedCntl_LcOtherSideEverSentGen2.take(speed) != 0;
  const bool supports = eg::kPcieLcSpeedCntl_LcOtherSideSupportsGen2.take(speed) != 0;
  if (on) {
    if (ever && supports && !boot_in_gen2_) {
      update(eg::kCgBifReqAndRsp, eg::kCgBifReqAndRsp_CgClientReq.mask(), eg::kCgBifReqAndRsp_CgClientReq.place(cy_dpm::kBifClientRequest));
      speed = place(eg::kPcieLcSpeedCntl_LcHwVoltageIfControl, speed, 1);
      speed |= eg::kPcieLcSpeedCntl_LcGen2EnStrap.mask() | eg::kPcieLcSpeedCntl_LcClrFailedSpdChangeCnt.mask();
      w.indexed_write(IndexSpace::PciePort, eg::kPcieLcSpeedCntl, speed);
      hw_.time.delay_us(10);
      speed &= ~eg::kPcieLcSpeedCntl_LcClrFailedSpdChangeCnt.mask();
      w.indexed_write(IndexSpace::PciePort, eg::kPcieLcSpeedCntl, speed);
    }
    update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_EnableGen2pcie.mask(), ~0u);
    return;
  }
  if (!boot_in_gen2_) speed &= ~(eg::kPcieLcSpeedCntl_LcHwVoltageIfControl.mask() | eg::kPcieLcSpeedCntl_LcGen2EnStrap.mask());
  if (ever || supports) w.indexed_write(IndexSpace::PciePort, eg::kPcieLcSpeedCntl, speed);
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_EnableGen2pcie.mask(), 0);
}

void AmdEvergreenCypressDpm::stop_dpm() {
  (void)message(sl::kPpsmcMsgTwoLevelsDisabled);   // "could not force DPM to low" is not an error of the stop
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_GlobalPwrmgtEn.mask(), 0);
  update(eg::kSclkPwrmgtCntl, eg::kSclkPwrmgtCntl_SclkPwrmgtOff.mask(), ~0u);
  update(eg::kMclkPwrmgtCntl, eg::kMclkPwrmgtCntl_MpllPwrmgtOff.mask(), ~0u);
}

void AmdEvergreenCypressDpm::reset_smio() {
  const uint32_t index = r7::kGeneralPwrmgt_SwSmioIndexMask.take(read(eg::kGeneralPwrmgt));
  if (index == 0) return;
  static constexpr uint32_t kSources[4] = {0, r7::kS1VidLowerSmioCntl, r7::kS2VidLowerSmioCntl, r7::kS3VidLowerSmioCntl};
  write(r7::kS0VidLowerSmioCntl, read(kSources[index & 3]));
  update(eg::kGeneralPwrmgt, r7::kGeneralPwrmgt_SwSmioIndexMask.mask(), 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Memory timing (R600R700.Dpm.md 7.7, RV740 form, with the Cypress burst time).

CyDpmStatus AmdEvergreenCypressDpm::memory_timing(const CyState& state) {
  uint32_t burst = read(eg::kMcArbBurstTime);
  burst = place(eg::kMcArbBurstTime_State1, burst, cy_burst_time(gddr5_, state.levels[0].sclk_10khz, state.levels[0].mclk_10khz));
  burst = place(eg::kMcArbBurstTime_State2, burst, cy_burst_time(gddr5_, state.levels[1].sclk_10khz, state.levels[1].mclk_10khz));
  burst = place(eg::kMcArbBurstTime_State3, burst, cy_burst_time(gddr5_, state.levels[2].sclk_10khz, state.levels[2].mclk_10khz));
  const uint32_t ramcfg = read(r7::kMcArbRamcfg), misc0 = read(r7::kMcSeqMisc0);
  uint32_t refresh = read(r7::kMcArbRfshRate);
  refresh = place(r7::kMcArbRfshRate_Powermode1Mask, refresh, cy_refresh_rate(ramcfg, misc0, state.levels[0].sclk_10khz));
  refresh = place(r7::kMcArbRfshRate_Powermode2Mask, refresh, cy_refresh_rate(ramcfg, misc0, state.levels[1].sclk_10khz));
  refresh = place(r7::kMcArbRfshRate_Powermode3Mask, refresh, cy_refresh_rate(ramcfg, misc0, state.levels[2].sclk_10khz));
  write(r7::kMcArbRfshRate, refresh);
  const uint32_t saved = read(r730::kMcArbDramTiming), saved2 = read(r730::kMcArbDramTiming2);
  struct Set {
    uint32_t level, timing, timing2;
  };
  // High into set 3, medium into set 2, low into set 1 (MC_ARB_DRAM_TIMING_n / MC_ARB_DRAM_TIMING2_n).
  static constexpr Set kSets[] = {{2, r730::kMcArbDramTiming3, r730::kMcArbDramTiming23},
                                  {1, r730::kMcArbDramTiming2_2, r730::kMcArbDramTiming22},
                                  {0, r730::kMcArbDramTiming1, r730::kMcArbDramTiming21}};
  CyDpmStatus status = CyDpmStatus::Ok;
  for (const Set& s : kSets) {
    const CyLevel& level = state.levels[s.level];
    if (!atom_.set_engine_dram_timings(level.sclk_10khz, level.mclk_10khz)) [[unlikely]] {
      status = CyDpmStatus::AtomFailed;
      break;
    }
    write(s.timing, read(r730::kMcArbDramTiming));
    write(s.timing2, read(r730::kMcArbDramTiming2));
  }
  write(r730::kMcArbDramTiming, saved);
  write(r730::kMcArbDramTiming2, saved2);
  write(eg::kMcArbBurstTime, burst);
  return status;
}

void AmdEvergreenCypressDpm::set_uvd(const CyState& state) {
  if (uvd_ && (state.vclk_10khz != current_.vclk_10khz || state.dclk_10khz != current_.dclk_10khz)) {
    (void)uvd_->set_uvd_clocks(state.vclk_10khz, state.dclk_10khz);   // a failed UPLL change leaves the old UVD clocks running
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Enable, disable, state change.

CyDpmStatus AmdEvergreenCypressDpm::enable(const AmdEvergreenFirmware& firmware, const CyState& boot) {
  kernel::ScopedMutex guard(lock_);
  if (!set_up_) [[unlikely]] return CyDpmStatus::NotSetUp;
  if (!hw_.chip.evergreen_discrete() && !hw_.chip.btc()) [[unlikely]] return CyDpmStatus::NotEvergreen;
  return enable_locked(firmware, boot);
}

CyDpmStatus AmdEvergreenCypressDpm::enable_locked(const AmdEvergreenFirmware& firmware, const CyState& boot) {
  const uint32_t general = read(eg::kGeneralPwrmgt);
  // 1. Restore clock gating after a reset (BTC: the default sequences of PowerTables section 1); refuse when DPM runs.
  if (btc_) {
    const BtcCgSequences cg = btc_cg_sequences(hw_.chip);
    if (btc_board_.gfx_clock_gating) btc_apply_sequence(hw_.mmio, cg.cgcg_default);
    if (eg::kGeneralPwrmgt_GlobalPwrmgtEn.take(general)) [[unlikely]] return CyDpmStatus::AlreadyEnabled;
    if (btc_board_.mg_clock_gating) btc_apply_sequence(hw_.mmio, cg.mgcg_default);
    if (btc_board_.light_sleep) btc_apply_sequence(hw_.mmio, cg.sysls_default);
  } else if (gfx_clock_gating_ && eg::kGeneralPwrmgt_GlobalPwrmgtEn.take(general) &&
             !eg::kSclkPwrmgtCntl_DynGfxClkOffEn.take(read(eg::kSclkPwrmgtCntl))) {
    update(eg::kSclkPwrmgtCntl, eg::kSclkPwrmgtCntl_DynGfxClkOffEn.mask(), ~0u);
  }
  if (eg::kGeneralPwrmgt_GlobalPwrmgtEn.take(general)) [[unlikely]] return CyDpmStatus::AlreadyEnabled;
  ulv_on_ = false;
  // 2. Voltage control and tables; MVDD.
  vddc_control_ = board_.vddc_control;
  vddci_control_ = board_.vddci_control;
  mvdd_control_ = board_.mvdd_control;
  if (vddc_control_) {
    update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_VoltPwrmgtEn.mask(), ~0u);
    if (!voltage_tables()) [[unlikely]] return CyDpmStatus::BadVoltageTable;
  }
  if (mvdd_control_) mvdd_configuration();
  // 3. Dynamic AC timing. BTC: the table comes from the VBIOS (no S0/S1 reads); then the stutter set-up of MC_PMG_AUTO_CFG.
  mc_ = CyMcRegisterTable();
  dynamic_ac_timing_ = true;
  if (btc_) {
    if (!btc_mc_registers()) dynamic_ac_timing_ = false;
    uint32_t cfg = 0;
    if (btc_pmg_auto_cfg(read(btc::kMcPmgAutoCfg), gddr5_, btc_board_.stutter_threshold_10khz, &cfg)) write(btc::kMcPmgAutoCfg, cfg);
  } else {
    cy_mc_address_list(&mc_);
    force_mc_s0(boot);
    if (!read_ac_timings()) dynamic_ac_timing_ = false;   // no memory-clock ranges: the levels run with ACIndex 0
    force_mc_s1(boot);
  }
  // 4. Back-bias, spread spectrum, thermal protection.
  if ((board_.platform_caps & power_state::kPlatformBackbias) != 0) {
    update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_BackbiasPadEn.mask(), ~0u);
  }
  if (board_.engine_ss || board_.memory_ss) spread_spectrum(true);
  const bool thermal_protection = board_.thermal_controller != power_state::kThermalNone;
  if (thermal_protection) update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_ThermalProtectionDis.mask(), 0);
  // 5. BSP, GIT, TP, TPP, SSTP, engine speed, display gap, VC.
  const UAndP low = calculate_u_and_p(cy_dpm::kSampleInterval, xclk_, 16);
  const UAndP high = calculate_u_and_p(cy_dpm::kHighSampleInterval, xclk_, 16);
  bsp_ = low.p;
  high_bsp_ = high.p;
  dsp_ = r7::kCgBsp_BspMask.place(low.p) | r7::kCgBsp_BsuMask.place(low.u);
  psp_ = r7::kCgBsp_BspMask.place(high.p) | r7::kCgBsp_BsuMask.place(high.u);
  write(r7::kCgBsp, dsp_);
  update(r7::kCgGit, r7::kCgGit_CgGicstMask.mask(), r7::kCgGit_CgGicstMask.place(cy_dpm::kGicst));
  for (uint32_t i = 0; i < cy_dpm::kTrendCoefficients; ++i) {
    const uint32_t c = i == 0 ? cy_dpm::kUtc0 : cy_dpm::kUtcN;
    write(r7::kCgFfct0 + 4 * i, r7::kCgFfct0_Utc0Mask.place(c) | r7::kCgFfct0_Dtc0Mask.place(c));
  }
  update(eg::kSclkPwrmgtCntl, eg::kSclkPwrmgtCntl_FirForceTrendSel.mask(), 0);   // automatic trend detection
  write(r7::kCgTpc, cy_dpm::kTpc);
  write(r7::kCgSsp, r7::kCgSsp_SstMask.place(cy_dpm::kSst) | r7::kCgSsp_SstuMask.place(0));
  update(r7::kSpllCntlMode, r7::kSpllCntlMode_SpllDivSync.mask(), ~0u);
  uint32_t gap = read(eg::kCgDisplayGapCntl);
  gap = place(eg::kCgDisplayGapCntl_Disp1Gap, gap, kGapIgnore);
  gap = place(eg::kCgDisplayGapCntl_Disp2Gap, gap, kGapIgnore);
  gap = place(eg::kCgDisplayGapCntl_Disp1GapMchg, gap, kGapVblank);
  gap = place(eg::kCgDisplayGapCntl_Disp2GapMchg, gap, kGapIgnore);
  write(eg::kCgDisplayGapCntl, gap);
  write(r7::kCgFtv, cy_dpm::kVoltageChangeTiming);
  // 6. Dynamic PCIe gen 2.
  dynamic_pcie_gen2(true);
  // 7. The SMC firmware, the table locations, the state table, the MC register table.
  if (!smc_.upload(firmware)) [[unlikely]] return CyDpmStatus::SmcFirmware;
  CyDpmStatus status = CyDpmStatus::Ok;
  if (!smc_.table_address(AmdEvergreenSmc::kStateTable, &state_table_) ||
      !smc_.table_address(AmdEvergreenSmc::kSoftRegisters, &soft_registers_) ||
      !smc_.table_address(AmdEvergreenSmc::kMcRegisterTable, &mc_register_table_)) [[unlikely]] {
    status = CyDpmStatus::NoTables;
  }
  uint8_t image[sl::rv770_smc_statetable::kSize];
  if (status == CyDpmStatus::Ok) {
    table_ = CySmcStateTable();
    if (board_.vddc.count != 0 && vddc_control_) {
      for (uint32_t i = 0; i < board_.vddc.count && i < cy_dpm::kMaxVoltageSteps; ++i) {
        table_.high_smio[i] = 0;
        table_.low_smio[i] |= board_.vddc.entries[i].smio_low;
      }
      table_.high_mask[sl::kRv770SmcVoltagemaskVddc] = 0;
      table_.low_mask[sl::kRv770SmcVoltagemaskVddc] = board_.vddc.mask_low;
      for (uint32_t i = 0; i < board_.vddc.count && i < cy_dpm::kMaxVoltageSteps; ++i) {
        if (board_.max_vddc <= board_.vddc.entries[i].mv) {
          table_.max_vddc_index = static_cast<uint8_t>(i);
          break;
        }
      }
    }
    if (board_.vddci.count != 0 && vddci_control_) {
      for (uint32_t i = 0; i < board_.vddci.count && i < cy_dpm::kMaxVoltageSteps; ++i) {
        table_.high_smio[i] = 0;
        table_.low_smio[i] |= board_.vddci.entries[i].smio_low;
      }
      table_.high_mask[sl::kRv770SmcVoltagemaskVddci] = 0;
      table_.low_mask[sl::kRv770SmcVoltagemaskVddci] = board_.vddci.mask_low;
    }
    const uint8_t thermal = board_.thermal_controller;
    table_.thermal_protect_type = thermal == power_state::kThermalEvergreen || thermal == power_state::kThermalEmc2103WithInternal
                                      ? sl::kPpsmcThermalProtectTypeInternal
                                  : thermal == power_state::kThermalNone ? sl::kPpsmcThermalProtectTypeNone
                                                                         : sl::kPpsmcThermalProtectTypeExternal;
    const uint32_t caps = board_.platform_caps;
    table_.system_flags |= (caps & power_state::kPlatformHardwareDc) != 0 ? sl::kPpsmcSystemflagGpioDc : 0;
    table_.system_flags |= (caps & power_state::kPlatformRegulatorHot) != 0 ? sl::kPpsmcSystemflagRegulatorHot : 0;
    table_.system_flags |= (caps & power_state::kPlatformStepVddc) != 0 ? sl::kPpsmcSystemflagStepvddc : 0;
    table_.system_flags |= gddr5_ ? sl::kPpsmcSystemflagGddr5 : 0;
    status = initial_state(boot);
    if (status == CyDpmStatus::Ok) status = acpi_state();
    if (status == CyDpmStatus::Ok && btc_ && btc_board_.ulv) status = ulv_state();
    if (status == CyDpmStatus::Ok) {
      table_.driver = table_.initial;
      if (!cy_serialize_table(table_, ByteView(image, sizeof image)) ||
          !sram_.copy_big_endian(state_table_, ConstByteView(image, sizeof image))) [[unlikely]] {
        status = CyDpmStatus::SramFailed;
      }
    }
  }
  if (status == CyDpmStatus::Ok && dynamic_ac_timing_) {
    uint8_t mc[sl::smc_evergreen_mcregisters::kSize];
    if (!soft_register(sl::kRv770SmcSoftRegisterSeqIndex, 1) || !cy_serialize_mc_table(mc_, boot, ByteView(mc, sizeof mc), btc_ && btc_board_.ulv ? &btc_board_.ulv_level : nullptr) ||
        !sram_.copy_big_endian(mc_register_table_, ConstByteView(mc, sizeof mc))) [[unlikely]] {
      status = CyDpmStatus::SramFailed;
    }
  }
  if (status != CyDpmStatus::Ok) [[unlikely]] {
    smc_.halt();
    return status;
  }
  // 8. Response times; the SMC starts.
  program_response_times();
  smc_.start();
  // 9. No display yet; SCLK and MCLK under DPM.
  if (!message(sl::kPpsmcMsgNoDisplay)) [[unlikely]] {
    smc_.halt();
    return CyDpmStatus::SmcFailed;
  }
  update(eg::kSclkPwrmgtCntl, eg::kSclkPwrmgtCntl_SclkPwrmgtOff.mask(), 0);
  update(eg::kMclkPwrmgtCntl, eg::kMclkPwrmgtCntl_MpllPwrmgtOff.mask(), 0);   // memory transitions are allowed
  // 10. Start.
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_GlobalPwrmgtEn.mask(), ~0u);
  // 11. Clock gating (BTC: the enable sequences); the thermal auto-throttle source (digital).
  if (btc_) {
    btc_clock_gating(true);
  } else {
    if (gfx_clock_gating_) gfx_clock_gating(true);
    mg_clock_gating(true);
  }
  update(r7::kCgThermalCtrl, r7::kCgThermalCtrl_DpmEventSrcMask.mask(), r7::kCgThermalCtrl_DpmEventSrcMask.place(2));
  update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_ThermalProtectionDis.mask(),
         thermal_protection ? 0 : eg::kGeneralPwrmgt_ThermalProtectionDis.mask());
  boot_ = boot;
  current_ = boot;
  enabled_ = true;
  return CyDpmStatus::Ok;
}

CyDpmStatus AmdEvergreenCypressDpm::late_enable() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return CyDpmStatus::NotEnabled;
  const uint8_t thermal = board_.thermal_controller;
  if (thermal != power_state::kThermalEvergreen && thermal != power_state::kThermalEmc2103WithInternal) return CyDpmStatus::Ok;
  // Section 4 "Thermal range": clamp to 0 .. 255 C.
  const uint32_t low = cy_dpm::kThermalMinMilliC / 1000, high = cy_dpm::kThermalMaxMilliC / 1000;
  update(r7::kCgThermalInt, r7::kCgThermalInt_DigThermInthMask.mask() | r7::kCgThermalInt_DigThermIntlMask.mask(),
         r7::kCgThermalInt_DigThermInthMask.place(high) | r7::kCgThermalInt_DigThermIntlMask.place(low));
  update(r7::kCgThermalCtrl, r7::kCgThermalCtrl_DigThermDpmMask.mask(), r7::kCgThermalCtrl_DigThermDpmMask.place(high));
  if (!message(sl::kPpsmcMsgEnableThermalInterrupt)) [[unlikely]] return CyDpmStatus::SmcFailed;
  return CyDpmStatus::Ok;
}

void AmdEvergreenCypressDpm::disable() {
  kernel::ScopedMutex guard(lock_);
  if (!eg::kGeneralPwrmgt_GlobalPwrmgtEn.take(read(eg::kGeneralPwrmgt)) && !enabled_) return;
  write(r7::kCgFtv, 0);
  if (board_.thermal_controller != power_state::kThermalNone) {
    update(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_ThermalProtectionDis.mask(), ~0u);
  }
  dynamic_pcie_gen2(false);
  if (btc_) {
    if (ulv_on_) (void)message(sl::kPpsmcMsgDisableUlv);   // the SMC is stopped next either way
    ulv_on_ = false;
    btc_clock_gating(false);
  } else {
    if (gfx_clock_gating_) gfx_clock_gating(false);
    mg_clock_gating(false);
  }
  stop_dpm();
  smc_.halt();
  spread_spectrum(false);
  if (dynamic_ac_timing_ && !btc_) force_mc_s1(boot_);
  reset_smio();
  enabled_ = false;
}

bool AmdEvergreenCypressDpm::enabled() const {
  kernel::ScopedMutex guard(lock_);
  return enabled_;
}

CyDpmStatus AmdEvergreenCypressDpm::set_state(const CyState& state) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return CyDpmStatus::NotEnabled;
  // The new software state is built before the SMC is halted, so that a state the table cannot hold leaves the old one running.
  CySmcSwState smc_state;
  CyDpmStatus status = state_value(state, &smc_state);
  if (status != CyDpmStatus::Ok) [[unlikely]] return status;
  uint8_t image[sl::rv770_smc_swstate::kSize];
  if (!cy_serialize_state(smc_state, ByteView(image, sizeof image))) [[unlikely]] return CyDpmStatus::SramFailed;
  uint8_t sets[3 * sl::smc_evergreen_mcregisterset::kSize];
  if (dynamic_ac_timing_) {
    for (uint32_t i = 0; i < cy_dpm::kLevels; ++i) {
      constexpr uint32_t kSet = sl::smc_evergreen_mcregisterset::kSize;
      const uint32_t entry = cy_mc_entry_for(mc_, state.levels[i].mclk_10khz);
      if (!cy_serialize_mc_set(mc_, entry, ByteView(sets + i * kSet, kSet))) [[unlikely]] return CyDpmStatus::SramFailed;
    }
  }
  // BTC: ULV off and the boot state's timings in arbiter set 0 before anything else.
  const bool ulv = btc_ && btc_board_.ulv;
  if (ulv) {
    if (!message(sl::kPpsmcMsgDisableUlv)) [[unlikely]] return CyDpmStatus::SmcFailed;
    ulv_on_ = false;
    btc_arb_set0(boot_.levels[0]);
  }
  // Restrict the levels.
  if (!message(sl::kPpsmcMsgNoForcedLevel) || !message(sl::kPpsmcMsgTwoLevelsDisabled)) [[unlikely]] return CyDpmStatus::SmcFailed;
  const bool lowering = state.levels[2].sclk_10khz < current_.levels[2].sclk_10khz;
  if (lowering) set_uvd(state);
  if (!message(sl::kPpsmcMsgHalt)) [[unlikely]] return CyDpmStatus::SmcFailed;
  if (!smc_.wait_for_inactive()) [[unlikely]] return CyDpmStatus::SmcBusy;
  // BTC: the SMC is told whether the new state is a UVD state (its activity values are in the state built above).
  if (btc_ && !soft_register(sl::kRv770SmcSoftRegisterUvdEnabled, state.uvd ? 1 : 0)) [[unlikely]] return CyDpmStatus::SramFailed;
  if (!sram_.copy_big_endian(uint32_t{state_table_} + sl::rv770_smc_statetable::kDriverState, ConstByteView(image, sizeof image)))
      [[unlikely]] {
    return CyDpmStatus::SramFailed;
  }
  if (dynamic_ac_timing_) {
    const uint32_t address = uint32_t{mc_register_table_} + sl::smc_evergreen_mcregisters::kData + 2 * sl::smc_evergreen_mcregisterset::kSize;
    if (!sram_.copy_big_endian(address, ConstByteView(sets, sizeof sets))) [[unlikely]] return CyDpmStatus::SramFailed;
  }
  status = memory_timing(state);
  if (!message(sl::kPpsmcMsgResume)) [[unlikely]] return CyDpmStatus::SmcFailed;
  (void)message(sl::kPpsmcMsgSwitchToSwState);   // R600R700.Dpm.md 7.10 step 7: only logged
  if (!lowering) set_uvd(state);
  current_ = state;
  table_.driver = smc_state;
  // BTC: ULV when the new state's low level can drop to it.
  const CyLevel& u = btc_board_.ulv_level;
  if (ulv && state.levels[0].mclk_10khz == u.mclk_10khz && state.levels[0].vddci == u.vddci) {
    btc_arb_set0(u);
    if (!message(sl::kPpsmcMsgEnableUlv)) [[unlikely]] return CyDpmStatus::SmcFailed;
    ulv_on_ = true;
  }
  return status;
}

CyDpmStatus AmdEvergreenCypressDpm::force_level(CyForcedLevel level) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return CyDpmStatus::NotEnabled;
  bool ok = false;
  switch (level) {
    case CyForcedLevel::High: ok = message(sl::kPpsmcMsgZeroLevelsDisabled) && message(sl::kPpsmcMsgForceHigh); break;
    case CyForcedLevel::Low: ok = message(sl::kPpsmcMsgNoForcedLevel) && message(sl::kPpsmcMsgTwoLevelsDisabled); break;
    case CyForcedLevel::Auto: ok = message(sl::kPpsmcMsgNoForcedLevel) && message(sl::kPpsmcMsgZeroLevelsDisabled); break;
  }
  return ok ? CyDpmStatus::Ok : CyDpmStatus::SmcFailed;
}

CyDpmStatus AmdEvergreenCypressDpm::display_changed(uint32_t active_crtc_mask) {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) [[unlikely]] return CyDpmStatus::NotEnabled;
  const uint32_t crtcs = hw_.chip.crtc_count();
  const uint32_t mask = active_crtc_mask & ((1u << crtcs) - 1);
  const uint32_t count = static_cast<uint32_t>(__builtin_popcount(mask));
  uint32_t gap = read(eg::kCgDisplayGapCntl);
  gap = place(eg::kCgDisplayGapCntl_Disp1Gap, gap, count > 0 ? kGapVblankOrWm : kGapIgnore);
  gap = place(eg::kCgDisplayGapCntl_Disp2Gap, gap, count > 1 ? kGapVblankOrWm : kGapIgnore);
  write(eg::kCgDisplayGapCntl, gap);
  const uint32_t slow = read(eg::kDccgDispSlowSelectReg);
  const uint32_t pipe = eg::kDccgDispSlowSelectReg_DccgDisp1SlowSelect.take(slow);
  if (count > 0 && (mask & (1u << pipe)) == 0) {
    const uint32_t first = static_cast<uint32_t>(__builtin_ctz(mask));   // mask is not 0 here
    write(eg::kDccgDispSlowSelectReg, place(eg::kDccgDispSlowSelectReg_DccgDisp1SlowSelect, slow, first));
  }
  if (!message(count > 0 ? sl::kPpsmcMsgHasDisplay : sl::kPpsmcMsgNoDisplay)) [[unlikely]] return CyDpmStatus::SmcFailed;
  return CyDpmStatus::Ok;
}

CySmcStateTable AmdEvergreenCypressDpm::table() const {
  kernel::ScopedMutex guard(lock_);
  return table_;
}

CyMcRegisterTable AmdEvergreenCypressDpm::mc_table() const {
  kernel::ScopedMutex guard(lock_);
  return mc_;
}

bool AmdEvergreenCypressDpm::dynamic_ac_timing() const {
  kernel::ScopedMutex guard(lock_);
  return dynamic_ac_timing_;
}

bool AmdEvergreenCypressDpm::ulv_enabled() const {
  kernel::ScopedMutex guard(lock_);
  return ulv_on_;
}

BtcMcStatus AmdEvergreenCypressDpm::btc_mc_status() const {
  kernel::ScopedMutex guard(lock_);
  return btc_mc_status_;
}

bool AmdEvergreenCypressDpm::gddr5() const {
  kernel::ScopedMutex guard(lock_);
  return gddr5_;
}

uint32_t AmdEvergreenCypressDpm::xclk() const {
  kernel::ScopedMutex guard(lock_);
  return xclk_;
}

CyState AmdEvergreenCypressDpm::current() const {
  kernel::ScopedMutex guard(lock_);
  return current_;
}

}  // namespace hardware::amd_evergreen
