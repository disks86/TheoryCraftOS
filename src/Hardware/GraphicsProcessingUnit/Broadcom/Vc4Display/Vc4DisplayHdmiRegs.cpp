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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiRegs.hpp"

namespace hardware::vc4_display {

namespace {

const reg::HdmiPlace& place(HdmiVariant variant, HdmiRegister r) {
  return reg::kHdmiPlacement[static_cast<uint32_t>(variant)][static_cast<uint32_t>(r)];
}

}  // namespace

Optional<HdmiVariant> hdmi_variant(Chip chip, uint8_t port) {
  switch (chip) {
    case Chip::Bcm2835:
    case Chip::Bcm2837:
      if (port == 0) return HdmiVariant::Bcm2835;
      return {};
    case Chip::Bcm2711:
      if (port == 0) return HdmiVariant::Bcm2711Hdmi0;
      if (port == 1) return HdmiVariant::Bcm2711Hdmi1;
      return {};
    case Chip::Bcm2712C0:
    case Chip::Bcm2712D0:
      if (port == 0) return HdmiVariant::Bcm2712Hdmi0;
      if (port == 1) return HdmiVariant::Bcm2712Hdmi1;
      return {};
    case Chip::Cygnus: return {};
  }
  return {};
}

StringView hdmi_block_name(HdmiBlock block) {
  switch (block) {
    case HdmiBlock::Hdmi: return "hdmi";
    case HdmiBlock::Hd: return "hd";
    case HdmiBlock::Cec: return "cec";
    case HdmiBlock::Csc: return "csc";
    case HdmiBlock::Dvp: return "dvp";
    case HdmiBlock::Phy: return "phy";
    case HdmiBlock::Ram: return "packet";
    case HdmiBlock::Rm: return "rm";
    case HdmiBlock::None: return "";
  }
  return "";
}

bool hdmi_has(HdmiVariant variant, HdmiRegister r) {
  if (static_cast<uint32_t>(variant) >= reg::kHdmiVariantCount || static_cast<uint32_t>(r) >= reg::kHdmiRegisterCount) [[unlikely]] return false;
  return place(variant, r).block != HdmiBlock::None;
}

uint32_t hdmi_blocks_used(HdmiVariant variant) {
  uint32_t used = 0;
  if (static_cast<uint32_t>(variant) >= reg::kHdmiVariantCount) [[unlikely]] return 0;
  for (const reg::HdmiPlace& p : reg::kHdmiPlacement[static_cast<uint32_t>(variant)]) used |= uint32_t{1} << static_cast<uint32_t>(p.block);
  return used & ~uint32_t{1};   // HdmiBlock::None is not a block
}

void HdmiRegs::attach(HdmiBlock block, driver::IRegisterSpace& space) {
  const uint32_t index = static_cast<uint32_t>(block);
  if (index == 0 || index >= reg::kHdmiBlockCount) [[unlikely]] return;
  blocks_[index] = &space;
}

bool HdmiRegs::complete() const {
  for (const reg::HdmiPlace& p : reg::kHdmiPlacement[static_cast<uint32_t>(variant_)]) {
    if (p.block == HdmiBlock::None) continue;
    const driver::IRegisterSpace* space = blocks_[static_cast<uint32_t>(p.block)];
    if (!space || space->length() < 4 || p.offset > space->length() - 4) [[unlikely]] return false;
  }
  return true;
}

driver::IRegisterSpace* HdmiRegs::space_for(HdmiRegister r, uint32_t* offset) {
  if (!hdmi_has(variant_, r)) [[unlikely]] {
    ++bad_accesses_;
    return nullptr;
  }
  const reg::HdmiPlace& p = place(variant_, r);
  driver::IRegisterSpace* space = blocks_[static_cast<uint32_t>(p.block)];
  if (!space || space->length() < 4 || p.offset > space->length() - 4) [[unlikely]] {
    ++bad_accesses_;
    return nullptr;
  }
  *offset = p.offset;
  return space;
}

uint32_t HdmiRegs::read(HdmiRegister r) {
  uint32_t offset = 0;
  driver::IRegisterSpace* space = space_for(r, &offset);
  return space ? space->read32(offset) : 0;
}

void HdmiRegs::write(HdmiRegister r, uint32_t value) {
  uint32_t offset = 0;
  if (driver::IRegisterSpace* space = space_for(r, &offset)) space->write32(offset, value);
}

uint32_t HdmiRegs::update(HdmiRegister r, uint32_t mask, uint32_t value) {
  uint32_t offset = 0;
  driver::IRegisterSpace* space = space_for(r, &offset);
  return space ? space->update32(offset, mask, value) : 0;
}

bool HdmiRegs::poll(HdmiRegister r, uint32_t mask, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us, uint64_t interval_us) {
  uint32_t offset = 0;
  driver::IRegisterSpace* space = space_for(r, &offset);
  if (!space) [[unlikely]] return false;
  return space->poll32(offset, mask, expected, time, timeout_us, interval_us);
}

bool HdmiRegs::write_after(HdmiRegister r, uint32_t byte_offset, uint32_t value) {
  uint32_t offset = 0;
  driver::IRegisterSpace* space = space_for(r, &offset);
  if (!space || (byte_offset & 3) != 0) [[unlikely]] return false;
  const uint64_t at = uint64_t{offset} + byte_offset;
  if (space->length() < 4 || at > space->length() - 4) [[unlikely]] return false;
  space->write32(at, value);
  return true;
}

Optional<uint32_t> HdmiRegs::offset_of(HdmiRegister r) const {
  if (!hdmi_has(variant_, r)) return {};
  return uint32_t{place(variant_, r).offset};
}

}  // namespace hardware::vc4_display
