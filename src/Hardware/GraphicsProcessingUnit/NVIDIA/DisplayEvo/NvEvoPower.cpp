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

// DPMS and suspend / resume of the NV50+ display (DisplayEvo.md section 15).
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPower.hpp"

namespace hardware::nv_evo {

namespace {

bool nv50_plus(const NvEvoChip& chip) {
  return chip.family == NvEvoFamily::Evo1 || chip.family == NvEvoFamily::Evo2 || chip.family == NvEvoFamily::NvDisplay;
}

// Keeps the first failure of a sequence whose every step must run.
void keep_first(NvEvoStatus& first, NvEvoStatus s) {
  if (first == NvEvoStatus::Ok) first = s;
}

}  // namespace

// ---- DPMS ----

NvEvoStatus NvEvoDpms::off(const NvEvoDpmsOutput& output) {
  if (!nv50_plus(outputs_.chip())) [[unlikely]] return NvEvoStatus::Unsupported;   // NV04: nv_evo_nv04_dpms (12.1.6)
  NvEvoStatus first = NvEvoStatus::Ok;

  // The backlight first, so the panel goes dark before its signal stops (12.12). The level is kept for on().
  if (output.backlight != nullptr) {
    uint32_t level = 0;
    const NvEvoStatus got = output.backlight->get(level);
    if (got == NvEvoStatus::Ok) {
      saved_level_ = level;
      have_level_ = true;
      keep_first(first, output.backlight->set(0));
    } else {
      keep_first(first, got);
    }
  }
  // The DP link (12.7.5): DP script 4, the link marked off.
  if (output.dp != nullptr) keep_first(first, output.dp->link_off(output.dp_key));
  // The OR (12.5, 12.6.1, 12.14.2).
  switch (output.type) {
    case NvEvoOrType::Dac: keep_first(first, outputs_.dac_power(output.index, false, dac_power::kAllOff)); break;
    case NvEvoOrType::Sor: keep_first(first, outputs_.sor_power(output.index, false)); break;
    case NvEvoOrType::Pior: keep_first(first, outputs_.pior_power(output.index, false)); break;
  }
  // eDP panel power last (12.6.4): only a supply this driver turned on is turned off again.
  if (output.panel != nullptr) keep_first(first, output.panel->off());
  return first;
}

NvEvoStatus NvEvoDpms::on(const NvEvoDpmsOutput& output) {
  if (!nv50_plus(outputs_.chip())) [[unlikely]] return NvEvoStatus::Unsupported;
  if (output.panel != nullptr) {
    // NotFound: no PANEL_POWER entry, nothing to sequence.
    const NvEvoStatus s = output.panel->on();
    if (s != NvEvoStatus::Ok && s != NvEvoStatus::NotFound) [[unlikely]] return s;
  }
  NvEvoStatus s = NvEvoStatus::Ok;
  switch (output.type) {
    case NvEvoOrType::Dac: s = outputs_.dac_power(output.index, false, dac_power::kOn); break;
    case NvEvoOrType::Sor: s = outputs_.sor_power(output.index, true); break;
    case NvEvoOrType::Pior: s = outputs_.pior_power(output.index, true); break;
  }
  if (s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (output.backlight != nullptr && have_level_) {
    if (const NvEvoStatus b = output.backlight->set(saved_level_); b != NvEvoStatus::Ok) [[unlikely]] return b;
  }
  return NvEvoStatus::Ok;
}

// ---- Suspend and resume ----

NvEvoStatus NvEvoPowerState::suspend(ArrayView<NvEvoChannelSave> channels) {
  if (!nv50_plus(chip_)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (!engine_.initialized()) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoStatus first = NvEvoStatus::Ok;
  // The last started first, so the core channel (started first) stops last (6.3).
  for (uint64_t i = channels.size(); i-- > 0;) {
    NvEvoChannelSave& c = channels[i];
    c.restart = c.running;
    if (!c.running) continue;
    if (nv_evo_channel_is_pio(chip_.family, c.id.kind)) {
      keep_first(first, engine_.stop_pio(c.id));
    } else {
      keep_first(first, engine_.stop_dma(c.id, c.put));   // PUT is saved even on a timeout
    }
    c.running = false;
  }
  engine_.fini();   // interrupts off (14)
  suspended_ = true;
  return first;
}

NvEvoStatus NvEvoPowerState::resume(const NvEvoInitParams& params, bool vram_preserved, NvEvoInstance* instance,
                                    ArrayView<const NvEvoResumeObject> objects, ArrayView<NvEvoChannelSave> channels) {
  if (!nv50_plus(chip_)) [[unlikely]] return NvEvoStatus::Unsupported;
  // Instance memory lost with VRAM: the RAMHT and the ctxdmas are written again before any channel can look them up (6.5).
  if (!vram_preserved && params.instance_memory == NvEvoMemory::Vram && !params.gsp_rm) {
    if (instance == nullptr) {
      if (!objects.empty()) [[unlikely]] return NvEvoStatus::BadArgument;
    } else {
      if (const NvEvoStatus s = instance->reset(); s != NvEvoStatus::Ok) [[unlikely]] return s;
      for (const NvEvoResumeObject& o : objects) {
        uint32_t object = 0;
        if (const NvEvoStatus s = instance->create_ctxdma(o.dma, object); s != NvEvoStatus::Ok) [[unlikely]] return s;
        for (const uint32_t user : o.users) {
          if (const NvEvoStatus s = instance->bind(o.handle, user, object); s != NvEvoStatus::Ok) [[unlikely]] return s;
        }
      }
    }
  }
  if (const NvEvoStatus s = engine_.init(params); s != NvEvoStatus::Ok) [[unlikely]] return s;
  suspended_ = false;
  for (NvEvoChannelSave& c : channels) {
    if (!c.restart) continue;
    NvEvoStatus s;
    c.fresh_push = false;
    if (nv_evo_channel_is_pio(chip_.family, c.id.kind)) {
      s = engine_.start_pio(c.id);
    } else {
      const bool keep = push_survives(c, vram_preserved);
      c.fresh_push = !keep;
      s = engine_.start_dma(c.id, c.push_address, c.push_memory, keep ? c.put : 0u);
    }
    if (s != NvEvoStatus::Ok) [[unlikely]] return s;
    c.running = true;
    c.restart = false;
  }
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
