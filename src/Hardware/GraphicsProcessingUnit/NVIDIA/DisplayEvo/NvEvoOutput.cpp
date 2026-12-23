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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {
namespace {

constexpr uint32_t kApply = 0x80000000u;   // the SETTING_NEW / trigger bit of the OR power registers (12.5, 12.6.1, 12.14.2)
constexpr uint64_t kPollUs = 100;

// OR register blocks (12.5, 12.6, 12.14.2, 12.3.3).
constexpr uint32_t dac_pwr(uint32_t i) { return 0x61a004u + i * 0x800u; }
constexpr uint32_t dac_load_reg(uint32_t i) { return 0x61a00cu + i * 0x800u; }
constexpr uint32_t sor_pwr(uint32_t i) { return 0x61c004u + i * 0x800u; }
constexpr uint32_t sor_seq_ctl(uint32_t i) { return 0x61c030u + i * 0x800u; }
constexpr uint32_t sor_seq_slot(uint32_t i, uint32_t pc) { return 0x61c040u + i * 0x800u + pc * 4u; }
constexpr uint32_t pior_pwr(uint32_t i) { return 0x61e004u + i * 0x800u; }
constexpr uint32_t evo1_sor_clk(uint32_t i) { return 0x614300u + i * 0x800u; }
constexpr uint32_t gf119_sor_clk(uint32_t i) { return 0x612300u + i * 0x800u; }
constexpr uint32_t g94_rpll2 = 0xe840;
constexpr uint32_t kSeqBusy = 1u << 28;   // 0x61c030 bit 28: the power sequencer is running

constexpr bool all_ones(uint32_t v) { return v == 0xffffffffu; }
constexpr uint32_t lowest_bit_index(uint32_t mask) { return static_cast<uint32_t>(__builtin_ctz(mask)); }

uint32_t heads_of(const NvEvoChip& chip) {
  switch (chip.family) {
    case NvEvoFamily::Evo1: return evo1::kMaxHeads;
    case NvEvoFamily::Evo2: return evo2::kMaxHeads;
    case NvEvoFamily::NvDisplay: return nvd::kMaxHeads;
    default: return 0;
  }
}

// EVO depth code from bits per colour (12.4.2: 6 -> 18_444, 8 -> 24_444, 10 -> 30_444).
constexpr uint8_t depth_from_bpc(uint32_t bpc) { return bpc == 6 ? 2 : bpc == 8 ? 5 : bpc == 10 ? 6 : 0; }

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// Protocol and SOR choice (12.4.2, 12.4.3)

NvEvoStatus nv_evo_choose_protocol(const NvEvoProtocolRequest& r, NvEvoProtocolChoice& out) {
  out = NvEvoProtocolChoice{};
  const NvEvoDcbOutput& o = r.output;
  if (o.location != 0) {
    // An external encoder behind a PIOR: EXT_TMDS_ENC for TMDS and DP alike (12.14.5), twice the pixel clock (12.14.4).
    if (o.type != dcb_type::kTmds && o.type != dcb_type::kDp) [[unlikely]] return NvEvoStatus::BadArgument;
    out.type = NvEvoOrType::Pior;
    out.protocol = 0;
    out.link = 0;
    out.depth = depth_from_bpc(r.dp_bpc);
    out.double_clock = true;
    return NvEvoStatus::Ok;
  }
  switch (o.type) {
    case dcb_type::kCrt:
      out.type = NvEvoOrType::Dac;
      out.protocol = 0;   // RGB_CRT
      return NvEvoStatus::Ok;
    case dcb_type::kTmds: {
      out.type = NvEvoOrType::Sor;
      const uint8_t link = o.link == 0 ? 1 : o.link;
      if (link & 1u) {
        const bool dual = r.pixel_clock_khz >= 165000 && o.link == 3 && !r.hdmi_sink;
        out.protocol = dual ? sor_protocol::kTmdsDual : sor_protocol::kTmdsA;
        out.link = dual ? 3 : 1;
      } else {
        out.protocol = sor_protocol::kTmdsB;
        out.link = 2;
      }
      return NvEvoStatus::Ok;
    }
    case dcb_type::kLvds: {
      out.type = NvEvoOrType::Sor;
      out.protocol = sor_protocol::kLvdsCustom;
      const bool by_clock = r.panel.dual_link_clock_khz != 0 && r.pixel_clock_khz >= r.panel.dual_link_clock_khz;
      const bool dual = r.panel.dual_link || r.panel_strap_dual || by_clock;
      out.link = dual ? 3 : 1;
      out.depth = r.panel.bpc8 ? 5 : 2;
      return NvEvoStatus::Ok;
    }
    case dcb_type::kDp: {
      const uint8_t depth = depth_from_bpc(r.dp_bpc);
      if (depth == 0) [[unlikely]] return NvEvoStatus::BadArgument;
      out.type = NvEvoOrType::Sor;
      const bool a = o.link == 0 || (o.link & 1u);
      out.protocol = a ? sor_protocol::kDpA : sor_protocol::kDpB;
      out.link = a ? 1 : 2;
      out.depth = depth;
      return NvEvoStatus::Ok;
    }
    default: return NvEvoStatus::BadArgument;   // TV and SDI have no OR protocol here
  }
}

NvEvoStatus nv_evo_choose_sor(const NvEvoSorChoiceRequest& r, uint32_t& sor) {
  if (r.identity) {
    if (r.identity_sor >= 32) [[unlikely]] return NvEvoStatus::BadArgument;
    sor = r.identity_sor;
    return NvEvoStatus::Ok;
  }
  if (r.armed_sor >= 0 && r.armed_sor < 32) {
    sor = static_cast<uint32_t>(r.armed_sor);
    return NvEvoStatus::Ok;
  }
  const uint32_t matching = r.free_mask & (r.audio ? r.hda_mask : ~r.hda_mask);
  const uint32_t pick = matching != 0 ? matching : r.free_mask;
  if (pick == 0) [[unlikely]] return NvEvoStatus::NoSpace;
  sor = lowest_bit_index(pick);
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// DP transfer unit and watermark (12.7.6)

NvEvoStatus nv_evo_dp_tu(const NvEvoDpTuInput& in, NvEvoDpTu& out) {
  out = NvEvoDpTu{};
  if (in.lanes == 0 || in.bw == 0 || in.pixel_khz == 0) {
    out.skipped = true;
    return NvEvoStatus::Ok;
  }
  constexpr uint64_t kSymbol = 100000;
  const uint64_t link_kbps = uint64_t{in.bw} * 27000u;
  const uint64_t khz = in.pixel_khz;
  const uint64_t nr = in.lanes;
  const uint64_t ef = in.enhanced_framing ? 1u : 0u;
  // Steps 1 and 2: unsigned 64-bit, so a very short blanking wraps instead of going negative; the registers keep the low bits.
  const uint64_t h = (uint64_t{in.h_blank_end} + in.h_total - in.h_blank_start - 7u) * link_kbps / khz - 3u * ef - 12u / nr;
  const uint64_t v = (uint64_t{in.v_blank_start} - in.v_blank_end - 25u) * link_kbps / khz - (36u / nr + 3u) - 1u;
  out.h_symbols = static_cast<uint32_t>(h);
  out.v_symbols = static_cast<uint32_t>(v);
  // Step 4.
  const uint64_t link_ratio = ((khz * in.depth_bits / 8u) / nr) * kSymbol / link_kbps;
  if (link_ratio >= kSymbol) [[unlikely]] return NvEvoStatus::BadArgument;   // the mode needs the whole link or more
  // Step 5: the TU search in 32-bit unsigned arithmetic, as the document gives it.
  uint32_t best_tu = 64;
  if (in.tu_registers) {
    constexpr uint32_t symbol = static_cast<uint32_t>(kSymbol);
    const uint32_t ratio = static_cast<uint32_t>(link_ratio);
    uint32_t best_error = 64u * symbol;
    bool found = false;
    for (uint32_t tu = 64; tu >= 32; --tu) {
      const uint32_t tu_valid = ratio * tu;
      uint32_t vtu_i = tu_valid / symbol;
      uint32_t calc = vtu_i * symbol;
      const uint32_t diff = tu_valid - calc;
      uint32_t vtu_a = 0, vtu_f = 1, error = 0;
      if (diff == 0) {
        // An exact fit: the hardware does not take a zero fraction.
        vtu_a = 0;
        vtu_f = 1;
        vtu_i -= 1;
        error = 0;
      } else if (diff >= symbol / 2) {
        vtu_f = symbol / (symbol - diff);
        if (symbol - vtu_f * diff) ++vtu_f;
        if (vtu_f <= 15) {
          vtu_a = 1;
          calc += symbol - symbol / vtu_f;
        } else {
          vtu_a = 0;
          vtu_f = 1;
          calc += symbol;
        }
        error = calc - tu_valid;
      } else {
        vtu_a = 0;
        vtu_f = symbol / diff < 15 ? symbol / diff : 15;
        calc += symbol / vtu_f;
        error = calc - tu_valid;
      }
      if (error < best_error) {
        best_error = error;
        best_tu = tu;
        out.vtu_i = vtu_i, out.vtu_f = vtu_f, out.vtu_a = vtu_a;
        found = true;
        if (error == 0) break;
      }
    }
    if (!found) [[unlikely]] return NvEvoStatus::BadArgument;
  }
  out.tu = best_tu;
  // Step 7 (64-bit).
  out.watermark = static_cast<uint32_t>(((kSymbol - link_ratio) * best_tu * link_ratio / kSymbol) / kSymbol + 6u);
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// eDP panel power (12.6.4)

NvEvoStatus NvEvoPanelPower::on() {
  bool on = false;
  if (const NvEvoStatus s = gpio_.get(bios_, gpio_function::kPanelPower, NvEvoGpio::kAnyLine, on); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!on) {
    if (const NvEvoStatus s = gpio_.set(bios_, gpio_function::kPanelPower, NvEvoGpio::kAnyLine, true); s != NvEvoStatus::Ok) [[unlikely]] return s;
    turned_on_ = true;
  }
  time_.delay_us(300'000);   // whether or not the panel was already on
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoPanelPower::off() {
  if (!turned_on_) return NvEvoStatus::Ok;
  if (const NvEvoStatus s = gpio_.set(bios_, gpio_function::kPanelPower, NvEvoGpio::kAnyLine, false); s != NvEvoStatus::Ok) [[unlikely]] return s;
  turned_on_ = false;
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// NvEvoOutputs

NvEvoOutputs::NvEvoOutputs(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip, bool gsp_rm)
    : bar0_(bar0), time_(time), chip_(chip), gsp_rm_(gsp_rm) {}

NvEvoStatus NvEvoOutputs::usable() const {
  if (chip_.family != NvEvoFamily::Evo1 && chip_.family != NvEvoFamily::Evo2 && chip_.family != NvEvoFamily::NvDisplay) [[unlikely]] {
    return NvEvoStatus::Unsupported;
  }
  if (gsp_rm_) [[unlikely]] return NvEvoStatus::GspOwned;
  return NvEvoStatus::Ok;
}

uint32_t NvEvoOutputs::sor_limit() const {
  switch (chip_.family) {
    case NvEvoFamily::Evo1: return nv_evo_evo1_sors(chip_);
    case NvEvoFamily::Evo2: return evo2::kMaxSors;
    case NvEvoFamily::NvDisplay: return nvd::kMaxSors;
    default: return 0;
  }
}

NvEvoStatus NvEvoOutputs::wait_clear(uint32_t reg, uint32_t mask) {
  uint32_t last = 0;
  if (bar0_.poll32(reg, mask, 0, time_, kNvEvoOrTimeoutUs, kPollUs, &last)) return NvEvoStatus::Ok;
  return all_ones(last) ? NvEvoStatus::DeviceLost : NvEvoStatus::Timeout;
}

NvEvoStatus NvEvoOutputs::or_power(uint32_t reg, uint32_t field_bits, uint32_t value_bits, bool alternate, uint32_t extra_mask) {
  const uint32_t shift = alternate ? 16u : 0u;
  if (const NvEvoStatus s = wait_clear(reg, kApply); s != NvEvoStatus::Ok) [[unlikely]] return s;
  bar0_.update32(reg, field_bits << shift | kApply | extra_mask, kApply | value_bits << shift);
  return wait_clear(reg, kApply);
}

NvEvoStatus NvEvoOutputs::dac_power(uint32_t dac, bool alternate, uint8_t field) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (chip_.family == NvEvoFamily::NvDisplay) [[unlikely]] return NvEvoStatus::Unsupported;
  const uint32_t limit = chip_.family == NvEvoFamily::Evo1 ? evo1::kMaxDacs : evo2::kMaxDacs;
  if (dac >= limit) [[unlikely]] return NvEvoStatus::BadArgument;
  // Mask 0xc0000000 | 0x55 << shift (12.5): the apply bit, bit 30, and the four controls of the chosen state.
  return or_power(dac_pwr(dac), dac_power::kAllOff, field & dac_power::kAllOff, alternate, 0x40000000u);
}

NvEvoStatus NvEvoOutputs::dac_load(uint32_t dac, uint32_t load_value, uint8_t& rgb) {
  rgb = 0;
  if (load_value >= 0x00100000u) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t value = load_value != 0 ? load_value : kNvEvoDacLoadDefault;
  if (const NvEvoStatus s = dac_power(dac, true, dac_power::kLoadDetect); s != NvEvoStatus::Ok) [[unlikely]] return s;
  bar0_.write32(dac_load_reg(dac), 0x00100000u | value);
  time_.delay_us(kNvEvoDacLoadWaitUs);
  const uint32_t result = bar0_.read32(dac_load_reg(dac));
  bar0_.write32(dac_load_reg(dac), 0);
  const NvEvoStatus back = dac_power(dac, true, dac_power::kAllOff);
  if (all_ones(result)) [[unlikely]] return NvEvoStatus::DeviceLost;
  if (back != NvEvoStatus::Ok) [[unlikely]] return back;
  if (!(result & 0x80000000u)) [[unlikely]] return NvEvoStatus::Timeout;   // the sense did not complete
  rgb = static_cast<uint8_t>((result >> 27) & 7u);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputs::sor_power(uint32_t sor, bool on, bool alternate) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (sor >= sor_limit()) [[unlikely]] return NvEvoStatus::BadArgument;
  if (const NvEvoStatus s = or_power(sor_pwr(sor), 0x1u, on ? 1u : 0u, alternate, 0); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return wait_clear(sor_seq_ctl(sor), kSeqBusy);
}

NvEvoStatus NvEvoOutputs::sor_clock(uint32_t sor, uint8_t protocol, uint8_t link_mask, uint32_t pixel_khz) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (sor >= sor_limit()) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool dual = link_mask == 3;
  const bool tmds = nv_evo_protocol_tmds(protocol);
  const bool high_speed = tmds && pixel_khz > 340000;
  if (chip_.family == NvEvoFamily::Evo1) {
    const uint32_t div = dual ? 1u : 0u;
    bar0_.update32(evo1_sor_clk(sor), 0x00000707u, div << 8 | div);
    return NvEvoStatus::Ok;
  }
  if (chip_.display >= NvEvoDisplayImpl::Ga102) {
    // 12.6.2: 0x00ec04 takes div2, which is 1 for a dual link as well as for high-speed TMDS.
    bar0_.write32(0x00ec08u + sor * 0x10u, 0);
    bar0_.write32(0x00ec04u + sor * 0x10u, dual || high_speed ? 1u : 0u);
    return NvEvoStatus::Ok;
  }
  if (tmds) bar0_.update32(gf119_sor_clk(sor), 0x007c0000u, (high_speed ? 0x14u : 0x0au) << 18);
  const uint32_t div1 = dual ? 1u : 0u;
  const uint32_t div2 = dual || high_speed ? 1u : 0u;
  bar0_.update32(gf119_sor_clk(sor), 0x00000707u, div2 << 8 | div1);
  return NvEvoStatus::Ok;
}

bool NvEvoOutputs::g94_war_needed(uint32_t sor, uint8_t protocol) {
  if (chip_.display != NvEvoDisplayImpl::G94 || !nv_evo_protocol_tmds(protocol)) return false;
  const uint32_t mode = (bar0_.read32(evo1_sor_clk(sor)) >> 16) & 3u;
  return mode == 0 || mode == 3;
}

NvEvoStatus NvEvoOutputs::g94_war_stage2(uint32_t sor, uint8_t protocol) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (sor >= sor_limit()) [[unlikely]] return NvEvoStatus::BadArgument;
  if (!g94_war_needed(sor, protocol)) return NvEvoStatus::Ok;
  const uint32_t base = nv_evo_sor_base(sor);
  bar0_.update32(g94_rpll2, 0x80000000u, 0x80000000u);                // 1
  bar0_.update32(evo1_sor_clk(sor), 0x03000000u, 0x03000000u);        // 2
  bar0_.update32(base + 0x10c, 0x00000001u, 0x00000001u);             // 3
  bar0_.update32(base + 0x00c, 0x0f000000u, 0);                       // 4
  bar0_.update32(base + 0x008, 0xff000000u, 0x14000000u);             // 5
  time_.delay_us(400);
  bar0_.update32(base + 0x008, 0xff000000u, 0);
  bar0_.update32(base + 0x00c, 0x0f000000u, 0x01000000u);             // 6
  if (bar0_.read32(sor_pwr(sor)) & 1u) {                              // 7
    const uint32_t pc = bar0_.read32(sor_seq_ctl(sor)) & 0xfu;
    bar0_.write32(sor_seq_slot(sor, pc), 0x1f008000u);
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputs::g94_war_stage3(uint32_t sor, uint8_t protocol) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (sor >= sor_limit()) [[unlikely]] return NvEvoStatus::BadArgument;
  if (!g94_war_needed(sor, protocol)) return NvEvoStatus::Ok;
  NvEvoStatus status = NvEvoStatus::Ok;
  const uint32_t power = bar0_.read32(sor_pwr(sor));
  if (all_ones(power)) [[unlikely]] return NvEvoStatus::DeviceLost;
  const bool powered = power & 1u;
  if (powered) {                                                       // 1
    const uint32_t ctl = bar0_.read32(sor_seq_ctl(sor));
    const uint32_t pd_pc = (ctl >> 8) & 0xfu, pu_pc = ctl & 0xfu;
    bar0_.write32(sor_seq_slot(sor, pd_pc), 0x1f008000u);
    status = wait_clear(sor_seq_ctl(sor), kSeqBusy);
    bar0_.update32(sor_pwr(sor), 0x80000001u, 0x80000000u);
    if (const NvEvoStatus s = wait_clear(sor_seq_ctl(sor), kSeqBusy); s != NvEvoStatus::Ok && status == NvEvoStatus::Ok) [[unlikely]] status = s;
    bar0_.write32(sor_seq_slot(sor, pd_pc), 0x00002000u);
    bar0_.write32(sor_seq_slot(sor, pu_pc), 0x1f000000u);
  }
  bar0_.update32(nv_evo_sor_base(sor) + 0x10c, 0x00000001u, 0);       // 2
  bar0_.update32(evo1_sor_clk(sor), 0x03000000u, 0);
  if (powered) bar0_.update32(sor_pwr(sor), 0x80000001u, 0x80000001u);   // 3
  bool still_used = false;                                             // 4
  for (uint32_t i = 0; i < nv_evo_evo1_sors(chip_); ++i) {
    const uint32_t source = (bar0_.read32(evo1_sor_clk(i)) >> 24) & 3u;
    still_used |= source == 2 || source == 3;
  }
  if (!still_used) bar0_.update32(g94_rpll2, 0x80000000u, 0);
  return status;
}

NvEvoStatus NvEvoOutputs::pior_power(uint32_t pior, bool on, bool alternate) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  // 12.14.2 gives the PIOR registers for G80 to GF116 only; later classes have PIOR methods but no published PIOR register block.
  if (chip_.family != NvEvoFamily::Evo1) [[unlikely]] return NvEvoStatus::Unsupported;
  if (pior >= evo1::kMaxPiors) [[unlikely]] return NvEvoStatus::BadArgument;
  return or_power(pior_pwr(pior), 0x101u, on ? 1u : 0u, alternate, 0);
}

NvEvoStatus NvEvoOutputs::pior_clock(uint32_t pior) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (chip_.family != NvEvoFamily::Evo1) [[unlikely]] return NvEvoStatus::Unsupported;
  if (pior >= evo1::kMaxPiors) [[unlikely]] return NvEvoStatus::BadArgument;
  bar0_.update32(0x614380u + pior * 0x800u, 0x00000707u, 1u);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputs::dac_clock(uint32_t dac) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (chip_.family == NvEvoFamily::NvDisplay) [[unlikely]] return NvEvoStatus::Unsupported;
  const bool evo1 = chip_.family == NvEvoFamily::Evo1;
  if (dac >= (evo1 ? evo1::kMaxDacs : evo2::kMaxDacs)) [[unlikely]] return NvEvoStatus::BadArgument;
  bar0_.update32((evo1 ? 0x614280u : 0x612280u) + dac * 0x800u, 0x07070707u, 0);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputs::rg_divider(uint32_t head, uint32_t divider) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (head >= heads_of(chip_) || divider > 0xfu) [[unlikely]] return NvEvoStatus::BadArgument;
  bar0_.update32((chip_.family == NvEvoFamily::Evo1 ? 0x614200u : 0x612200u) + head * 0x800u, 0x0000000fu, divider);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputs::route(uint32_t pad, uint8_t output_link, int32_t sor, uint32_t sor_link) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (chip_.display < NvEvoDisplayImpl::Gm200) [[unlikely]] return NvEvoStatus::Unsupported;
  const uint8_t links = output_link == 0 ? 1u : output_link & 3u;
  const uint32_t used = static_cast<uint32_t>(__builtin_popcount(links));
  if (pad >= 4 || links == 0 || (sor >= 0 && (static_cast<uint32_t>(sor) >= sor_limit() || sor_link + used > 2))) [[unlikely]] {
    return NvEvoStatus::BadArgument;
  }
  uint32_t next = sor_link;
  for (uint32_t s = 0; s < 2; ++s) {
    if (!(links & (1u << s))) continue;
    const uint32_t value = sor < 0 ? 0u : (next << 4 | (static_cast<uint32_t>(sor) + 1u));
    bar0_.update32(0x612308u + (2u * pad + s) * 0x80u, 0x0000001fu, value);
    ++next;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputs::route_get(uint32_t pad, uint8_t output_link, bool& routed, uint32_t& sor, uint8_t& link_mask) {
  routed = false;
  sor = 0;
  link_mask = 0;
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (chip_.display < NvEvoDisplayImpl::Gm200) [[unlikely]] return NvEvoStatus::Unsupported;
  const uint8_t links = output_link == 0 ? 1u : output_link & 3u;
  if (pad >= 4 || links == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  uint32_t frontend = 0;
  uint8_t mask = 0;
  for (uint32_t s = 0; s < 2; ++s) {
    if (!(links & (1u << s))) continue;
    const uint32_t value = bar0_.read32(0x612308u + (2u * pad + s) * 0x80u);
    if (all_ones(value)) [[unlikely]] return NvEvoStatus::DeviceLost;
    const uint32_t fe = value & 0xfu;
    if (fe == 0 || (frontend != 0 && fe != frontend)) return NvEvoStatus::Ok;   // not routed (or two SORs: not one output's route)
    frontend = fe;
    mask = static_cast<uint8_t>(mask | 1u << ((value >> 4) & 1u));
  }
  routed = true;
  sor = frontend - 1u;
  link_mask = mask;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputs::dp_tu_program(uint32_t sor, uint8_t link_mask, uint32_t head, const NvEvoDpTu& tu, bool tu_registers) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!chip_.has_dp) [[unlikely]] return NvEvoStatus::Unsupported;
  if (sor >= sor_limit() || head >= heads_of(chip_)) [[unlikely]] return NvEvoStatus::BadArgument;
  if (tu.skipped) return NvEvoStatus::Ok;
  if (chip_.family == NvEvoFamily::Evo1) {
    // The audio symbol registers are the SOR's (no sublink offset); the TU and watermark fields are the sublink's (see Open gaps of the
    // status file: the document's table puts every register at + loff).
    const uint32_t soff = nv_evo_sor_base(sor);
    const uint32_t base = soff + nv_evo_dp_loff(link_mask);
    bar0_.update32(soff + 0x1e8, 0x0000ffffu, tu.h_symbols & 0xffffu);
    bar0_.update32(soff + 0x1ec, 0x00ffffffu, tu.v_symbols & 0xffffffu);
    if (tu_registers) {
      bar0_.update32(base + 0x10c, 0x000001fcu, (tu.tu & 0x7fu) << 2);
      bar0_.update32(base + 0x128, 0x010f7f00u, (tu.vtu_a & 1u) << 24 | (tu.vtu_f & 0xfu) << 16 | (tu.vtu_i & 0x7fu) << 8);
    }
    bar0_.update32(base + 0x128, 0x0000003fu, tu.watermark & 0x3fu);
    return NvEvoStatus::Ok;
  }
  const uint32_t hoff = head * 0x800u;
  if (chip_.family == NvEvoFamily::Evo2) {
    bar0_.update32(0x616620u + hoff, 0x0000ffffu, tu.h_symbols & 0xffffu);
    bar0_.update32(0x616624u + hoff, 0x00ffffffu, tu.v_symbols & 0xffffffu);
    bar0_.update32(0x616610u + hoff, 0x0800003fu, 0x08000000u | (tu.watermark & 0x3fu));
    return NvEvoStatus::Ok;
  }
  bar0_.update32(0x616568u + hoff, 0x0001ffffu, tu.h_symbols & 0x1ffffu);
  bar0_.update32(0x61656cu + hoff, 0x001fffffu, tu.v_symbols & 0x1fffffu);
  bar0_.update32(0x616550u + hoff, 0x0c00003fu, 0x08000000u | (tu.watermark & 0x3fu));
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputs::hda_sors(uint32_t sor_count, uint32_t& mask) {
  mask = 0;
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (sor_count > sor_limit()) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t all = sor_count >= 32 ? 0xffffffffu : (1u << sor_count) - 1u;
  if (!chip_.has_hda) return NvEvoStatus::Ok;
  if (chip_.display < NvEvoDisplayImpl::Gm200) {
    mask = all;
    return NvEvoStatus::Ok;
  }
  uint32_t value = bar0_.read32(0x08a15c);
  if (all_ones(value)) [[unlikely]] return NvEvoStatus::DeviceLost;
  if (!(value & (1u << 30)) && chip_.display < NvEvoDisplayImpl::Tu102) {
    switch (chip_.display) {
      case NvEvoDisplayImpl::Gm200: value = bar0_.read32(0x101034); break;
      case NvEvoDisplayImpl::Gp100:
      case NvEvoDisplayImpl::Gp102: value = bar0_.read32(0x10ebb0) >> 8; break;
      default: value = bar0_.read32(0x118fb0) >> 8; break;   // GV100
    }
  }
  mask = value & all;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputs::hda_plug(uint32_t sor, uint32_t head, ConstByteView eld) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!chip_.has_hda) [[unlikely]] return NvEvoStatus::Unsupported;
  constexpr uint32_t kEldBytes = 0x60;
  if (sor >= sor_limit() || eld.size() > kEldBytes) [[unlikely]] return NvEvoStatus::BadArgument;
  if (chip_.family == NvEvoFamily::Evo1) {
    const uint32_t base = nv_evo_sor_base(sor);
    bar0_.update32(base + 0x448, 0x00000001u, 0x00000001u);   // present
    if (eld.empty()) return NvEvoStatus::Ok;
    for (uint32_t k = 0; k < kEldBytes; ++k) bar0_.write32(base + 0x440, k << 8 | (k < eld.size() ? eld[k] : 0u));
    bar0_.update32(base + 0x448, 0x80000002u, 0x80000002u);   // ELD valid
    return NvEvoStatus::Ok;
  }
  // The GF119+ codec block keeps four heads per SOR (0x10ec00 + i*0x30 + h*4, presence at +0x10).
  if (head >= 4) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t device = (chip_.family == NvEvoFamily::NvDisplay ? 0x616528u : 0x616548u) + head * 0x800u;
  const uint32_t data = 0x10ec00u + sor * 0x30u + head * 4u;
  const uint32_t control = data + 0x10u;
  bar0_.update32(device, 0x00000070u, head << 4);
  bar0_.update32(control, 0x80000001u, 0x80000001u);
  if (eld.empty()) return NvEvoStatus::Ok;
  for (uint32_t k = 0; k < kEldBytes; ++k) bar0_.write32(data, k << 8 | (k < eld.size() ? eld[k] : 0u));
  bar0_.update32(control, 0x80000002u, 0x80000002u);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoOutputs::hda_unplug(uint32_t sor, uint32_t head) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!chip_.has_hda) [[unlikely]] return NvEvoStatus::Unsupported;
  if (sor >= sor_limit()) [[unlikely]] return NvEvoStatus::BadArgument;
  if (chip_.family == NvEvoFamily::Evo1) {
    bar0_.update32(nv_evo_sor_base(sor) + 0x448, 0x00000003u, 0);
    return NvEvoStatus::Ok;
  }
  if (head >= 4) [[unlikely]] return NvEvoStatus::BadArgument;
  bar0_.update32(0x10ec10u + sor * 0x30u + head * 4u, 0x80000003u, 0x80000000u);
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
