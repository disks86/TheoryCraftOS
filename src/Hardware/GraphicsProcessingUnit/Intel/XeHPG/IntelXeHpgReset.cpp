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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgInterrupts.hpp"

namespace hardware::intel_xehpg {

using intel_mem::EngineClass;

namespace {

constexpr uint32_t kGdrstOffset = 0x941c;
constexpr uint32_t kMediaGtOffset = 0x380000;

intel_mem::EngineSet single(EngineClass engine_class, uint32_t instance) {
  intel_mem::EngineSet set;
  const uint16_t bit = static_cast<uint16_t>(1u << instance);
  switch (engine_class) {
    case EngineClass::Render: set.render = bit; break;
    case EngineClass::Video: set.video = bit; break;
    case EngineClass::VideoEnhance: set.video_enhance = bit; break;
    case EngineClass::Copy: set.copy = bit; break;
    case EngineClass::Compute: set.compute = bit; break;
    case EngineClass::Other: set.gsc = true; break;
  }
  return set;
}

}  // namespace

uint32_t documented_reset_bit(EngineClass engine_class, uint32_t instance) {
  switch (engine_class) {
    case EngineClass::Render: return instance == 0 ? kGdrstRender : 0u;
    case EngineClass::Compute: return instance < 4 ? kGdrstRender : 0u;
    case EngineClass::Copy: return instance == 0 ? kGdrstCopy : 0u;
    case EngineClass::Video: return instance < 8 ? gdrst_vcs(instance) : 0u;
    case EngineClass::VideoEnhance: return instance < 4 ? gdrst_vecs(instance) : 0u;
    case EngineClass::Other: return instance == kGscInstance ? kGdrstGsc : 0u;
  }
  return 0;
}

intel_mem::ResetConfig XeHpgGtReset::make_config(const XeHpgEngineList& engines, ResetFlavour flavour) {
  intel_mem::ResetConfig config;
  config.engines = IntelXeHpgInterrupts::engine_set(engines, nullptr);
  config.xe_flavour = flavour == ResetFlavour::Xe;
  return config;
}

XeHpgGtReset::XeHpgGtReset(const XeHpgIdentity& identity, const XeHpgEngineList& engines, intel_mem::IntelMemUncore& uncore, ResetFlavour flavour)
    : identity_(identity), engines_(engines), uncore_(uncore), config_(make_config(engines, flavour)), reset_(uncore, config_) {}

XeHpgStatus XeHpgGtReset::check_reset_domains(const XeHpgEngine** bad) const {
  if (bad) *bad = nullptr;
  const uint32_t want = uncore_.media_gt() ? kMediaGtOffset + kGdrstOffset : kGdrstOffset;
  if (intel_mem::IntelMemReset::kGdrst != kGdrstOffset || uncore_.bar_offset(intel_mem::IntelMemReset::kGdrst) != want) [[unlikely]] {
    return XeHpgStatus::Invalid;
  }
  for (const XeHpgEngine& e : engines_.view()) {
    const uint32_t documented = documented_reset_bit(e.engine_class, e.instance);
    if (documented == 0 || reset_.domain_bit(e.engine_class, e.instance) != documented) [[unlikely]] {
      if (bad) *bad = &e;
      return XeHpgStatus::Invalid;
    }
  }
  return XeHpgStatus::Ok;
}

uint32_t XeHpgGtReset::shared_domain_mask(uint32_t index) const {
  if (index >= engines_.count) [[unlikely]] return 0;
  const XeHpgEngine& target = engines_.engines[index];
  const uint32_t bit = documented_reset_bit(target.engine_class, target.instance);
  uint32_t mask = 0;
  for (uint32_t i = 0; i < engines_.count; ++i) {
    const XeHpgEngine& e = engines_.engines[i];
    mask |= (documented_reset_bit(e.engine_class, e.instance) == bit && bit != 0) ? (1u << i) : 0u;
  }
  return mask | (1u << index);
}

XeHpgStatus XeHpgGtReset::reset_engine(EngineClass engine_class, uint32_t instance, uint32_t* affected) {
  if (affected) *affected = 0;
  uint32_t index = engines_.count;
  for (uint32_t i = 0; i < engines_.count; ++i) {
    if (engines_.engines[i].engine_class == engine_class && engines_.engines[i].instance == instance) index = i;
  }
  if (index == engines_.count) [[unlikely]] return XeHpgStatus::BadArgument;
  const XeHpgStatus s = from_mem_status(reset_.reset_engines(single(engine_class, instance)));
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  if (affected) *affected = shared_domain_mask(index);
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgGtReset::reset_gt(bool gsc_idle) {
  if (!identity_.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  // Wa_22011100796 on ATS-M (IntelMemReset applies it to DG2 itself): each engine domain alone first, errors ignored.
  if (identity_.family() == Family::AtsM) {
    for (const XeHpgEngine& e : engines_.view()) (void)reset_.reset_engines(single(e.engine_class, e.instance));
  }
  return from_mem_status(reset_.reset_full(gsc_idle));
}

}  // namespace hardware::intel_xehpg
