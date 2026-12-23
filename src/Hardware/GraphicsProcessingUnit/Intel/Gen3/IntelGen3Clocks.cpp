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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Clocks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"

namespace hardware::intel_gen3 {

namespace {

// 15.3, indexed by bits 2:0 (0: no value in the table).
constexpr uint16_t kRender915[8] = {166, 200, 0, 0, 333, 0, 0, 0};
constexpr uint16_t kRender945[8] = {166, 200, 0, 250, 0, 400, 0, 0};
// 15.3, Pineview display core clock by bits 6:4.
constexpr uint16_t kDisplayPineview[8] = {267, 333, 444, 0, 0, 200, 133, 167};

}  // namespace

RenderClocks decode_gcfgc(const Chip& chip, uint16_t gcfgc) {
  RenderClocks c;
  c.gcfgc = gcfgc;
  c.low_frequency_mode = (gcfgc & (1u << 7)) != 0;
  const uint32_t render = gcfgc & 7u, display = (gcfgc >> 4) & 7u;
  if (chip.i915_class()) c.render_mhz = kRender915[render];
  if (chip.is(ChipClass::I945)) c.render_mhz = kRender945[render];
  if (chip.is(ChipClass::Pineview)) c.display_core_mhz = kDisplayPineview[display];
  return c;
}

Status read_render_clocks(const Chip& chip, driver::IRegisterSpace& bridge, RenderClocks* out) {
  *out = {};
  if (!chip.gen3()) return Status::Unsupported;   // 4.2: GCFGC exists from the 915 on
  const uint16_t gcfgc = bridge.read16(reg::kBridgeGcfgc);
  if (gcfgc == 0xFFFF) [[unlikely]] return Status::Dead;
  *out = decode_gcfgc(chip, gcfgc);
  return Status::Ok;
}

}  // namespace hardware::intel_gen3
