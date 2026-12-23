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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSuperStage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {
namespace {

void keep_first(NvEvoStatus& first, NvEvoStatus s) {
  if (first == NvEvoStatus::Ok && s != NvEvoStatus::Ok) first = s;
}

// The DCB output type a SOR protocol carries (12.3.6 codes); kUnused for the custom code, which any SOR output type may use.
constexpr uint8_t dcb_type_of_sor_protocol(uint8_t protocol) {
  return nv_evo_protocol_tmds(protocol) ? dcb_type::kTmds
         : nv_evo_protocol_dp(protocol)  ? dcb_type::kDp
         : protocol == sor_protocol::kLvdsCustom ? dcb_type::kLvds
                                                  : dcb_type::kUnused;
}

constexpr bool sor_output_type(uint8_t type) { return type == dcb_type::kTmds || type == dcb_type::kLvds || type == dcb_type::kDp; }

}  // namespace

uint32_t nv_evo_depth_bits(NvEvoFamily family, uint8_t code) {
  if (family == NvEvoFamily::NvDisplay) {
    switch (code) {
      case 1: return 18;
      case 5: return 30;
      default: return 24;
    }
  }
  constexpr uint8_t kEvo[7] = {24, 16, 18, 20, 24, 24, 30};
  return code < 7 ? kEvo[code] : 24u;
}

NvEvoSuperStage::NvEvoSuperStage(driver::IRegisterSpace& bar0, const NvEvoChip& chip, const NvEvoResources& resources, NvEvoOutputs& outputs,
                                 INvEvoBios& bios)
    : bar0_(bar0), chip_(chip), resources_(resources), outputs_(outputs), bios_(bios) {}

NvEvoStatus NvEvoSuperStage::set_dp_link(uint32_t dcb_index, const NvEvoDpLinkConfig& link) {
  if (dcb_index >= kMaxOutputs) [[unlikely]] return NvEvoStatus::BadArgument;
  links_[dcb_index] = link.lanes == 0 ? NvEvoDpLinkConfig{} : link;
  return NvEvoStatus::Ok;
}

uint32_t NvEvoSuperStage::head_mask() const {
  const uint32_t limit = chip_.family == NvEvoFamily::Evo1 ? evo1::kMaxHeads : chip_.family == NvEvoFamily::Evo2 ? evo2::kMaxHeads : nvd::kMaxHeads;
  return resources_.head_mask & ((1u << limit) - 1u);
}

bool NvEvoSuperStage::match_output(const NvEvoHeadOr& o, uint32_t& dcb_index, NvEvoDcbOutput& out) {
  const uint32_t count = bios_.dcb_output_count();
  for (uint32_t i = 0; i < count; ++i) {
    NvEvoDcbOutput e;
    if (!bios_.dcb_output(i, e)) continue;
    bool match = false;
    switch (o.type) {
      case NvEvoOrType::Dac:
        match = e.location == 0 && (e.type == dcb_type::kCrt || e.type == dcb_type::kTv) && (e.or_mask >> o.index & 1u);
        break;
      case NvEvoOrType::Pior:
        match = e.location != 0 && (e.type == dcb_type::kTmds || e.type == dcb_type::kDp) && (e.or_mask >> o.index & 1u);
        break;
      case NvEvoOrType::Sor: {
        const uint8_t wanted = dcb_type_of_sor_protocol(o.state.protocol);
        if (e.location != 0 || !sor_output_type(e.type) || (wanted != dcb_type::kUnused && wanted != e.type) || e.or_mask == 0) break;
        if (chip_.display >= NvEvoDisplayImpl::Gm200) {
          // GM200+: the DCB names a pad, the routing names the SOR feeding it (12.4.3).
          bool routed = false;
          uint32_t sor = 0;
          uint8_t links = 0;
          const uint32_t pad = static_cast<uint32_t>(__builtin_ctz(e.or_mask));
          match = outputs_.route_get(pad, e.link, routed, sor, links) == NvEvoStatus::Ok && routed && sor == o.index;
        } else {
          match = (e.or_mask >> o.index & 1u) && (e.link == 0 || (e.link & o.state.link_mask) != 0);
        }
        break;
      }
    }
    if (match) {
      dcb_index = i;
      out = e;
      return true;
    }
  }
  return false;
}

NvEvoStatus NvEvoSuperStage::head_or(uint32_t head, bool armed, NvEvoHeadOr& out) {
  out = NvEvoHeadOr{};
  if (head >= 32 || !(head_mask() >> head & 1u)) [[unlikely]] return NvEvoStatus::BadArgument;
  struct Kind {
    NvEvoOrType type;
    uint32_t mask;
  };
  const Kind kinds[3] = {{NvEvoOrType::Dac, chip_.family == NvEvoFamily::NvDisplay ? 0u : resources_.dac_mask},
                         {NvEvoOrType::Sor, resources_.sor_mask},
                         {NvEvoOrType::Pior, chip_.family == NvEvoFamily::Evo1 ? resources_.pior_mask : 0u}};
  for (const Kind& k : kinds) {
    for (uint32_t mask = k.mask; mask != 0; mask &= mask - 1u) {
      const uint32_t index = static_cast<uint32_t>(__builtin_ctz(mask));
      NvEvoOrState state;
      const NvEvoStatus s = nv_evo_read_or_state(bar0_, chip_, k.type, index, armed, state);
      if (s == NvEvoStatus::BadArgument) continue;   // a mask bit past the family's table
      if (s != NvEvoStatus::Ok) [[unlikely]] return s;
      if (!(state.head_mask >> head & 1u)) continue;
      out.found = true;
      out.type = k.type;
      out.index = index;
      out.state = state;
      out.has_output = match_output(out, out.dcb_index, out.output);
      return NvEvoStatus::Ok;
    }
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoSuperStage::script(NvEvoIedScript which, uint32_t head, const NvEvoHeadOr& o, uint8_t protocol, uint8_t link, uint8_t flags,
                                    uint32_t khz, NvEvoSuperReport& r) {
  if (!o.has_output) {
    ++r.ors_without_output;
    return NvEvoStatus::Ok;
  }
  NvEvoIedRequest q;
  q.script = which;
  q.dcb_index = o.dcb_index;
  q.hasht = o.output.hasht();
  // 12.3.4: m = 0x100 << head | ffs(link) << 6 | the DCB entry's OR mask (a PIOR has no link: 0).
  q.hashm = static_cast<uint16_t>(0x100u << head | static_cast<uint32_t>(__builtin_ffs(link)) << 6 | (o.output.or_mask & 0xfu));
  q.protocol = protocol;
  q.flags = flags;
  q.clock_khz = khz;
  q.or_index = static_cast<uint8_t>(o.index);
  q.link = link;
  q.head = static_cast<uint8_t>(head);
  const NvEvoStatus s = bios_.run_ied_script(q);
  if (s == NvEvoStatus::NotFound) {
    ++r.scripts_missing;   // the board has no script for this OR: nothing to run (ordinary on many boards)
    return NvEvoStatus::Ok;
  }
  if (s != NvEvoStatus::Ok) [[unlikely]] return s;
  ++r.scripts_run;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoSuperStage::stage1(NvEvoSuperReport& r) {
  NvEvoStatus first = NvEvoStatus::Ok;
  for (uint32_t m = r.heads.affected; m != 0; m &= m - 1u) {
    const uint32_t head = static_cast<uint32_t>(__builtin_ctz(m));
    NvEvoHeadOr o;
    if (const NvEvoStatus s = head_or(head, true, o); s != NvEvoStatus::Ok) [[unlikely]] {
      keep_first(first, s);
      continue;
    }
    if (!o.found) {
      r.heads_without_or |= 1u << head;
      continue;
    }
    const uint8_t link = o.type == NvEvoOrType::Pior ? 0 : o.state.link_mask;
    keep_first(first, script(NvEvoIedScript::OffInt1, head, o, o.state.protocol, link, 0, 0, r));
  }
  return first;
}

NvEvoStatus NvEvoSuperStage::attach(uint32_t head, NvEvoSuperReport& r) {
  NvEvoHeadOr o;
  if (const NvEvoStatus s = head_or(head, false, o); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!o.found) {
    r.heads_without_or |= 1u << head;   // 12.3.5: nothing attached, nothing to do
    return NvEvoStatus::Ok;
  }
  NvEvoHeadState hs;
  if (const NvEvoStatus s = nv_evo_read_head_state(bar0_, chip_, head, false, hs); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const uint32_t khz = hs.pixel_clock_hz / 1000u;
  NvEvoStatus first = NvEvoStatus::Ok;
  uint8_t protocol = o.state.protocol;
  uint8_t link = o.type == NvEvoOrType::Pior ? 0 : o.state.link_mask;
  uint8_t depth = o.state.depth;
  uint8_t flags = 0;
  const bool lvds = o.type == NvEvoOrType::Sor && protocol == sor_protocol::kLvdsCustom;
  if (lvds) {
    // Step 1: the methods do not carry the LVDS depth and link; the VBIOS panel data does.
    NvEvoPanelInfo panel;
    const bool have = bios_.lvds_panel(panel);
    depth = have && panel.bpc8 ? 5 : 2;
    link = have && panel.dual_link ? 3 : 1;
    o.state.link_mask = link;
    flags |= depth == 5 ? ied_flag::kLvds24 : 0;
  }
  if (o.type == NvEvoOrType::Sor && link == 3) flags |= ied_flag::kDualLink;
  // Step 2: OnInt2 for the new pixel clock.
  keep_first(first, script(NvEvoIedScript::OnInt2, head, o, protocol, link, flags, khz, r));
  // Step 3: the RG divider (1 for a PIOR, 12.14.2; 0 otherwise).
  keep_first(first, outputs_.rg_divider(head, o.type == NvEvoOrType::Pior ? 1u : 0u));
  // Step 4: DP transfer unit and watermark.
  if (o.type == NvEvoOrType::Sor && nv_evo_protocol_dp(protocol) && o.has_output && o.dcb_index < kMaxOutputs) {
    const NvEvoDpLinkConfig& l = links_[o.dcb_index];
    NvEvoDpTuInput in;
    in.lanes = l.lanes;
    in.bw = l.bw;
    in.enhanced_framing = l.enhanced_framing;
    in.pixel_khz = khz;
    in.depth_bits = nv_evo_depth_bits(chip_.family, chip_.family == NvEvoFamily::Evo1 ? depth : hs.depth);
    in.h_total = hs.h_total, in.h_blank_start = hs.h_blank_start, in.h_blank_end = hs.h_blank_end;
    in.v_blank_start = hs.v_blank_start, in.v_blank_end = hs.v_blank_end;
    in.tu_registers = chip_.family == NvEvoFamily::Evo1;
    NvEvoDpTu tu;
    NvEvoStatus s = nv_evo_dp_tu(in, tu);
    if (s == NvEvoStatus::Ok) s = outputs_.dp_tu_program(o.index, link, head, tu, in.tu_registers);
    keep_first(first, s);
  }
  // Step 5: the OR clock.
  switch (o.type) {
    case NvEvoOrType::Dac: keep_first(first, outputs_.dac_clock(o.index)); break;
    case NvEvoOrType::Sor: keep_first(first, outputs_.sor_clock(o.index, protocol, link, khz)); break;
    case NvEvoOrType::Pior: keep_first(first, outputs_.pior_clock(o.index)); break;
  }
  // Step 6: the OR's stage 2 workaround.
  if (o.type == NvEvoOrType::Sor) keep_first(first, outputs_.g94_war_stage2(o.index, protocol));
  return first;
}

NvEvoStatus NvEvoSuperStage::stage2(NvEvoSuperReport& r) {
  NvEvoStatus first = NvEvoStatus::Ok;
  // 2.0: OffInt2 of the OR being detached.
  for (uint32_t m = r.heads.affected; m != 0; m &= m - 1u) {
    const uint32_t head = static_cast<uint32_t>(__builtin_ctz(m));
    NvEvoHeadOr o;
    if (const NvEvoStatus s = head_or(head, true, o); s != NvEvoStatus::Ok) [[unlikely]] {
      keep_first(first, s);
      continue;
    }
    if (!o.found) {
      r.heads_without_or |= 1u << head;
      continue;
    }
    const uint8_t link = o.type == NvEvoOrType::Pior ? 0 : o.state.link_mask;
    keep_first(first, script(NvEvoIedScript::OffInt2, head, o, o.state.protocol, link, 0, 0, r));
  }
  // 2.1: the VPLL of every head whose clock changes.
  for (uint32_t m = r.heads.clock_change; m != 0; m &= m - 1u) {
    const uint32_t head = static_cast<uint32_t>(__builtin_ctz(m));
    NvEvoHeadState hs;
    if (const NvEvoStatus s = nv_evo_read_head_state(bar0_, chip_, head, false, hs); s != NvEvoStatus::Ok) [[unlikely]] {
      keep_first(first, s);
      continue;
    }
    const uint32_t khz = hs.pixel_clock_hz / 1000u;
    if (khz == 0) continue;   // the head is being switched off: no clock to program
    const NvEvoStatus s = bios_.set_vpll(head, khz);
    if (s == NvEvoStatus::Ok) ++r.vplls;
    keep_first(first, s);
  }
  // 2.2: attach the new OR.
  for (uint32_t m = r.heads.affected; m != 0; m &= m - 1u) keep_first(first, attach(static_cast<uint32_t>(__builtin_ctz(m)), r));
  return first;
}

NvEvoStatus NvEvoSuperStage::stage3(NvEvoSuperReport& r) {
  NvEvoStatus first = NvEvoStatus::Ok;
  for (uint32_t m = r.heads.affected; m != 0; m &= m - 1u) {
    const uint32_t head = static_cast<uint32_t>(__builtin_ctz(m));
    NvEvoHeadOr o;
    if (const NvEvoStatus s = head_or(head, false, o); s != NvEvoStatus::Ok) [[unlikely]] {
      keep_first(first, s);
      continue;
    }
    if (!o.found) {
      r.heads_without_or |= 1u << head;
      continue;
    }
    NvEvoHeadState hs;
    if (const NvEvoStatus s = nv_evo_read_head_state(bar0_, chip_, head, false, hs); s != NvEvoStatus::Ok) [[unlikely]] {
      keep_first(first, s);
      continue;
    }
    uint8_t link = o.type == NvEvoOrType::Pior ? 0 : o.state.link_mask;
    uint8_t flags = 0;
    if (o.type == NvEvoOrType::Sor && o.state.protocol == sor_protocol::kLvdsCustom) {
      NvEvoPanelInfo panel;
      const bool have = bios_.lvds_panel(panel);
      link = have && panel.dual_link ? 3 : 1;
      flags |= have && panel.bpc8 ? ied_flag::kLvds24 : 0;
    }
    if (o.type == NvEvoOrType::Sor && link == 3) flags |= ied_flag::kDualLink;
    keep_first(first, script(NvEvoIedScript::OnInt3, head, o, o.state.protocol, link, flags, hs.pixel_clock_hz / 1000u, r));
    if (o.type == NvEvoOrType::Sor) keep_first(first, outputs_.g94_war_stage3(o.index, o.state.protocol));
  }
  return first;
}

NvEvoStatus NvEvoSuperStage::run(uint8_t stage_bits, NvEvoSuperReport* report) {
  NvEvoSuperReport r;
  r.stage = nv_evo_super_stage(stage_bits);
  NvEvoStatus status = NvEvoStatus::Ok;
  if (r.stage == 0) [[unlikely]] {
    status = NvEvoStatus::BadArgument;
  } else {
    status = nv_evo_super_heads(bar0_, chip_, r.stage, head_mask(), r.heads);
    if (status == NvEvoStatus::Ok) {
      switch (r.stage) {
        case 1: status = stage1(r); break;
        case 2: status = stage2(r); break;
        default: status = stage3(r); break;
      }
    }
    // Every stage is released, whatever happened in it (12.3.2).
    nv_evo_super_release(bar0_, chip_);
  }
  r.first_error = status;
  if (report) *report = r;
  return status;
}

void NvEvoSuperSink::on_display_events(const NvEvoEvents& events) {
  if (events.supervisor != 0 && !events.device_lost) {
    status_ = stage_.run(events.supervisor, &report_);
    ++runs_;
  }
  if (next_) next_->on_display_events(events);
}

}  // namespace hardware::nv_evo
