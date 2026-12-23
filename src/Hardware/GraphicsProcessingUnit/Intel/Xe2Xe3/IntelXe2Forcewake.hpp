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

// The forcewake wells of both GTs of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 6.2), through the wave 1 IntelMemForcewake
// (the Meteor Lake scheme: GT and render wells on the primary GT; GT, VDBOX n, VEBOX n and GSC wells on the media GT at + 0x380000).
// This class picks the configuration for each GT from the identity and the media fuses, and maps engines to their wells (3.1).
//
// Threading: as IntelMemForcewake (every call takes that GT's mutex; not for interrupt context).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"

namespace hardware::intel_xe2 {

using intel_mem::Domain;
using intel_mem::DomainMask;
using intel_mem::ForcewakeStatus;

// The well an engine's registers need (3.1), as a mask for IntelMemForcewake::get().
DomainMask engine_domain(EngineId id);
// The media wells for the video engines `engines` has (bits of EngineMask): VDBOX n for vcs n, VEBOX n for vecs n.
intel_mem::MediaEngineMask media_engine_mask(EngineMask engines);

class IntelXe2Forcewake {
 public:
  // `media_engines`: the engines the media fuses allow (7.4); before the fuses are read pass every media engine.
  IntelXe2Forcewake(IntelXe2Mmio& mmio, driver::ITimeSource& time, const Xe2Identity& identity, EngineMask media_engines);
  IntelXe2Forcewake(const IntelXe2Forcewake&) = delete;
  IntelXe2Forcewake& operator=(const IntelXe2Forcewake&) = delete;

  intel_mem::IntelMemForcewake& gt(Gt which) { return which == Gt::Media ? media_ : primary_; }

  // Clears the request registers of both GTs (driver start, before suspend). Dead if either GT does not answer.
  [[nodiscard]] ForcewakeStatus reset();
  // The GT well of one GT (fuse reads, steering, early init: 7.1 step 11, 7.4).
  [[nodiscard]] ForcewakeStatus get_gt(Gt which) { return gt(which).get(intel_mem::domain_bit(Domain::Gt)); }
  void put_gt(Gt which) { gt(which).put(intel_mem::domain_bit(Domain::Gt)); }
  // Every well of one GT (7.2 steps 11 to 20).
  [[nodiscard]] ForcewakeStatus get_all(Gt which) { return gt(which).get(gt(which).domains()); }
  void put_all(Gt which) { gt(which).put(gt(which).domains()); }
  // The well of one engine.
  [[nodiscard]] ForcewakeStatus get_engine(EngineId id) { return gt(engine(id).gt).get(engine_domain(id)); }
  void put_engine(EngineId id) { gt(engine(id).gt).put(engine_domain(id)); }

 private:
  intel_mem::IntelMemForcewake primary_;
  intel_mem::IntelMemForcewake media_;
};

}  // namespace hardware::intel_xe2
