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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisterMap.hpp"
#include "Utility/Bounds.hpp"

namespace hardware::intel_display_legacy {

RegisterMap::RegisterMap(const Chip& chip) {
  const Platform p = chip.platform;
  const bool vlv_chv = is_vlv_or_chv(p);
  const bool three_pipe_ivb_class = p == Platform::IvyBridge || p == Platform::Haswell || p == Platform::Broadwell;
  display_base_ = vlv_chv ? 0x180000 : 0;
  gmbus_base_ = vlv_chv ? 0x180000 : (is_pch_split(p) ? 0xC0000 : 0);
  pps_base_ = vlv_chv ? 0x1E1200 : (is_pch_split(p) ? 0xC7200 : 0x61200);
  pipes_ = (p == Platform::I845G || p == Platform::I865G) ? 1 : ((three_pipe_ivb_class || p == Platform::Cherryview) ? 3 : 2);
  edp_transcoder_ = is_ddi(p);
  if (p == Platform::Cherryview) {
    pipe_blocks_[2] = 0x74000;
    transcoder_blocks_[2] = 0x63000;
    cursor_blocks_[2] = 0x700E0;
  }
  if (three_pipe_ivb_class) {
    cursor_blocks_[1] = 0x71080;
    cursor_blocks_[2] = 0x72080;
  }
}

uint32_t RegisterMap::pipe_offset(uint8_t pipe) const {
  const bool valid = pipe < pipes_ || (pipe == kTranscoderEdp && edp_transcoder_);
  if (!valid) [[unlikely]] bounds_violation("intel_display_legacy pipe", pipe, pipes_);
  return display_base_ + pipe_blocks_[pipe] - pipe_blocks_[0];
}

uint32_t RegisterMap::transcoder_offset(uint8_t transcoder) const {
  const bool valid = transcoder < pipes_ || (transcoder == kTranscoderEdp && edp_transcoder_);
  if (!valid) [[unlikely]] bounds_violation("intel_display_legacy transcoder", transcoder, pipes_);
  return display_base_ + transcoder_blocks_[transcoder] - transcoder_blocks_[0];
}

uint32_t RegisterMap::cursor_offset(uint8_t pipe) const {
  if (pipe >= pipes_) [[unlikely]] bounds_violation("intel_display_legacy cursor", pipe, pipes_);
  return display_base_ + cursor_blocks_[pipe] - cursor_blocks_[0];
}

uint32_t RegisterMap::address(const reg::Reg& r, uint32_t index, uint32_t element) const {
  uint32_t base = 0;
  switch (r.base) {
    case reg::Base::Absolute: break;
    case reg::Base::Display: base = display_base_; break;
    case reg::Base::Pipe: base = pipe_offset(static_cast<uint8_t>(index > 0xFF ? 0xFF : index)); break;
    case reg::Base::Transcoder: base = transcoder_offset(static_cast<uint8_t>(index > 0xFF ? 0xFF : index)); break;
    case reg::Base::Cursor: base = cursor_offset(static_cast<uint8_t>(index > 0xFF ? 0xFF : index)); break;
    case reg::Base::Gmbus: base = gmbus_base_; break;
    case reg::Base::Pps: base = pps_base_; break;
  }
  const bool block = r.base == reg::Base::Pipe || r.base == reg::Base::Transcoder || r.base == reg::Base::Cursor;
  uint32_t instance = 0;
  if (r.table_count) {
    if (index >= r.table_count) [[unlikely]] bounds_violation("intel_display_legacy register table", index, r.table_count);
    instance = r.table[index];
  } else if (!block) {
    instance = index * r.stride;
  }
  if (r.element == 0 && element != 0) [[unlikely]] bounds_violation("intel_display_legacy register element", element, 1);
  const uint32_t element_offset = static_cast<uint32_t>(static_cast<int64_t>(r.element) * static_cast<int64_t>(element));
  return base + r.offset + instance + element_offset;
}

}  // namespace hardware::intel_display_legacy
