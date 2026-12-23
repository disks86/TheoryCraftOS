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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Forcewake.hpp"

namespace hardware::intel_xe2 {

namespace {

intel_mem::IntelMemForcewake::Config config_for(const Xe2Identity& identity, bool media, EngineMask media_engines) {
  intel_mem::IntelMemForcewake::Config config;
  config.device = mem_device(identity);
  config.media_gt = media;
  config.engines = media_engine_mask(media_engines);
  return config;
}

}  // namespace

DomainMask engine_domain(EngineId id) { return intel_mem::domain_bit(engine(id).domain); }

intel_mem::MediaEngineMask media_engine_mask(EngineMask engines) {
  intel_mem::MediaEngineMask mask{0, 0};
  for (uint32_t n = 0; n < 8; ++n) {
    const EngineMask bit = engine_bit(static_cast<EngineId>(static_cast<uint32_t>(EngineId::Vcs0) + n));
    mask.video = static_cast<uint8_t>(mask.video | (((engines & bit) != 0 ? 1u : 0u) << n));
  }
  for (uint32_t n = 0; n < 4; ++n) {
    const EngineMask bit = engine_bit(static_cast<EngineId>(static_cast<uint32_t>(EngineId::Vecs0) + n));
    mask.video_enhance = static_cast<uint8_t>(mask.video_enhance | (((engines & bit) != 0 ? 1u : 0u) << n));
  }
  return mask;
}

IntelXe2Forcewake::IntelXe2Forcewake(IntelXe2Mmio& mmio, driver::ITimeSource& time, const Xe2Identity& identity,
                                     EngineMask media_engines)
    : primary_(mmio, time, config_for(identity, false, media_engines)), media_(mmio, time, config_for(identity, true, media_engines)) {}

ForcewakeStatus IntelXe2Forcewake::reset() {
  const ForcewakeStatus a = primary_.reset();
  const ForcewakeStatus b = media_.reset();
  if (a != ForcewakeStatus::Ok) [[unlikely]] return a;
  return b;
}

}  // namespace hardware::intel_xe2
