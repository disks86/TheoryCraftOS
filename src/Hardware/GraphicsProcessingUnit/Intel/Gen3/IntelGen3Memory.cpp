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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"

namespace hardware::intel_gen3 {

namespace {

// 4.2: 85x, 865G and Gen3, bits 7:4 in MiB; 0 = not listed (code 0 means none and is handled before the table).
constexpr uint16_t kStolenMiB[16] = {0, 1, 4, 8, 16, 32, 48, 64, 128, 256, 96, 160, 224, 352, 0, 0};
constexpr uint64_t kLocalMiB[4] = {0, 16, 32, 64};
constexpr uint64_t kWindowMask = ~(reg::kMchbarBytes - 1);

}  // namespace

Status decode_stolen_size(const Chip& chip, uint16_t gmch_control, uint64_t* bytes, bool* local) {
  *bytes = 0;
  *local = false;
  if (chip.i830_class()) {
    switch ((gmch_control >> 4) & 7u) {
      case 0: return Status::Ok;
      case 1: *local = true; return Status::Ok;
      case 2: *bytes = 512 * kKiB; return Status::Ok;
      case 3: *bytes = kMiB; return Status::Ok;
      case 4: *bytes = 8 * kMiB; return Status::Ok;
      default: return Status::Invalid;
    }
  }
  const uint32_t code = (gmch_control >> 4) & 0xFu;
  if (code == 0) return Status::Ok;
  if (kStolenMiB[code] == 0) [[unlikely]] return Status::Invalid;
  *bytes = uint64_t{kStolenMiB[code]} * kMiB;
  return Status::Ok;
}

uint64_t local_memory_bytes(uint8_t channel_type) {
  const uint64_t ranks = ((channel_type >> 5) & 1u) + 1u;
  return ranks * kLocalMiB[(channel_type >> 3) & 3u] * kMiB;
}

uint64_t tseg_bytes(const Chip& chip, driver::IRegisterSpace& bridge, driver::IRegisterSpace* bridge_function1) {
  if (chip.is(ChipClass::I830)) {
    const uint8_t esmramc = bridge.read8(reg::kBridgeEsmramcI830);
    if ((esmramc & 1u) == 0) return 0;
    return (esmramc & 2u) ? kMiB : 512 * kKiB;
  }
  if (chip.is(ChipClass::I85x)) {
    if (!bridge_function1) return 0;
    return (bridge_function1->read8(reg::kBridgeF1Esmramc) & 1u) ? kMiB : 0;
  }
  if (chip.is(ChipClass::I845) || chip.is(ChipClass::I865)) {
    const uint8_t esmramc = bridge.read8(reg::kBridgeEsmramc845);
    if ((esmramc & 1u) == 0) return 0;
    const uint32_t code = (esmramc >> 1) & 3u;
    return code == 3 ? kMiB : code == 2 ? 512 * kKiB : 0;
  }
  return 0;
}

uint64_t g33_gtt_table_bytes(uint32_t pgtbl_ctl) {
  switch ((pgtbl_ctl >> 1) & 7u) {
    case 0: return 512 * kKiB;
    case 1: return 256 * kKiB;
    case 2: return 128 * kKiB;
    default: return 0;   // 3 = 1 MiB, 4 = 2 MiB, 5 = 1.5 MiB belong to later chips (5.2); 6, 7 are not listed
  }
}

Status probe_memory(const Chip& chip, const MemorySources& s, MemoryLayout* out) {
  *out = MemoryLayout{};
  if (!s.bridge || !s.mmio) [[unlikely]] return Status::BadArgument;
  if (chip.gen3() && !s.device) [[unlikely]] return Status::BadArgument;
  if (chip.is(ChipClass::I85x) && !s.bridge_function1) [[unlikely]] return Status::BadArgument;

  const uint16_t control = s.bridge->read16(reg::kBridgeGmchControl);
  if (control == 0xFFFF) [[unlikely]] return Status::Dead;
  out->gmch_control = control;
  const uint32_t pgtbl = s.mmio->read32(reg::kPgtblCtl);
  if (pgtbl == 0xFFFFFFFFu) [[unlikely]] return Status::Dead;
  out->pgtbl_ctl = pgtbl;

  // 9.2: number of entries.
  if (chip.gen2()) {
    const uint64_t aperture = (control & reg::kGmchGen2Aperture64) ? 64 * kMiB : 128 * kMiB;
    out->mappable_entries = out->total_entries = aperture / 4096;
  } else {
    if (s.aperture_bytes == 0 || (s.aperture_bytes & 4095) != 0) [[unlikely]] return Status::BadArgument;
    out->mappable_entries = s.aperture_bytes / 4096;
    if (chip.g33_class()) {
      const uint64_t table = g33_gtt_table_bytes(pgtbl);
      if (table == 0) [[unlikely]] return Status::Invalid;
      out->total_entries = table / 4;
      if (out->total_entries < out->mappable_entries) [[unlikely]] return Status::Invalid;   // the aperture is a part of the address space
    } else {
      out->total_entries = out->mappable_entries;
    }
  }
  if (!chip.g33_class()) out->gtt_bus = pgtbl & 0xFFFFF000u;

  // 9.1: size.
  uint64_t stolen = 0;
  bool local = false;
  const Status size = decode_stolen_size(chip, control, &stolen, &local);
  if (size != Status::Ok) [[unlikely]] return size;
  out->stolen_field_bytes = stolen;
  out->local_memory = local;
  if (local) {
    const uint8_t channel = s.mmio->read8(reg::kGen2LocalMemoryChannel);
    if (channel == 0xFF) [[unlikely]] return Status::Dead;
    out->local_memory_bytes = local_memory_bytes(channel);
  }

  // 9.1: base.
  if (stolen != 0) {
    if (chip.gen3()) {
      const uint32_t bsm = s.device->read32(reg::kDeviceBsm);
      if (bsm == 0xFFFFFFFFu) [[unlikely]] return Status::Dead;
      out->stolen_base = bsm & 0xFFF00000u;
    } else if (chip.is(ChipClass::I865)) {
      const uint16_t toud = s.bridge->read16(reg::kBridgeToud);
      if (toud == 0xFFFF) [[unlikely]] return Status::Dead;
      out->stolen_base = uint64_t{toud} * 64 * kKiB + tseg_bytes(chip, *s.bridge, s.bridge_function1);
    } else {
      const uint8_t drb3 = chip.is(ChipClass::I85x) ? s.bridge_function1->read8(reg::kBridgeF1Drb3) : s.bridge->read8(reg::kBridgeDrb3);
      if (drb3 == 0xFF) [[unlikely]] return Status::Dead;
      const uint64_t top = uint64_t{drb3} * 32 * kMiB;
      const uint64_t below = tseg_bytes(chip, *s.bridge, s.bridge_function1) + stolen;
      if (below > top) [[unlikely]] return Status::Invalid;
      out->stolen_base = top - below;
    }
  }
  out->stolen_bytes = stolen;

  // 9.1: Gen2, 915 and 945 may keep the GTT inside stolen memory: keep the larger piece beside it.
  if (stolen != 0 && !chip.g33_class()) {
    const uint64_t gtt = out->gtt_bus, gtt_end = gtt + out->gtt_table_bytes();
    const uint64_t end = out->stolen_base + out->stolen_bytes;
    if (gtt < end && gtt_end > out->stolen_base) {
      const uint64_t from = gtt > out->stolen_base ? gtt : out->stolen_base;
      const uint64_t to = gtt_end < end ? gtt_end : end;
      out->gtt_in_stolen_base = from;
      out->gtt_in_stolen_bytes = to - from;
      const uint64_t below = from - out->stolen_base, above = end - to;
      if (above > below) out->stolen_base = to;
      out->stolen_bytes = above > below ? above : below;
    }
  }
  out->stolen_usable = out->stolen_bytes != 0 && !s.vtd_active;
  return Status::Ok;
}

// ---------------------------------------------------------------- MCHBAR (4.4)

bool IntelGen3Mchbar::window_on() {
  if (chip_.mchbar_through_deven()) return (bridge_.read32(reg::kBridgeDeven) & reg::kDevenMchbar) != 0;
  return (bridge_.read32(reg::kBridgeMchbar) & reg::kMchbarEnable) != 0;
}

Status IntelGen3Mchbar::enable(IIntelGen3BusSpace* space) {
  const uint32_t value = bridge_.read32(reg::kBridgeMchbar);
  if (value == 0xFFFFFFFFu) [[unlikely]] return Status::Dead;
  address_ = value & kWindowMask;
  // 1. Already on: nothing to do (and nothing to undo).
  if (window_on()) return Status::Ok;
  // 2. An address the firmware reserved is kept; otherwise one is allocated.
  const bool keep = address_ != 0 && space != nullptr ? space->reserved_by_firmware(address_, reg::kMchbarBytes) : address_ != 0;
  if (!keep) {
    if (!space) [[unlikely]] return Status::Unsupported;
    uint64_t address = 0;
    if (!space->allocate(reg::kMchbarBytes, reg::kMchbarBytes, uint64_t{1} << 32, &address)) [[unlikely]] return Status::NoSpace;
    if ((address & ~kWindowMask) != 0 || address >= (uint64_t{1} << 32)) [[unlikely]] {
      space->release(address, reg::kMchbarBytes);
      return Status::Invalid;
    }
    space_ = space;
    allocated_ = true;
    address_ = address;
    // The low bits are kept as they were, except the enable bit of the chips that have it there (it is set in step 3).
    const uint32_t low = value & ~static_cast<uint32_t>(kWindowMask) & (chip_.mchbar_through_deven() ? ~0u : ~reg::kMchbarEnable);
    bridge_.write32(reg::kBridgeMchbar, static_cast<uint32_t>(address) | low);
  }
  // 3. Turn the window on.
  if (chip_.mchbar_through_deven()) {
    bridge_.write32(reg::kBridgeDeven, bridge_.read32(reg::kBridgeDeven) | reg::kDevenMchbar);
  } else {
    bridge_.write32(reg::kBridgeMchbar, bridge_.read32(reg::kBridgeMchbar) | reg::kMchbarEnable);
  }
  // 4. Remembered for unload.
  enabled_by_driver_ = true;
  return Status::Ok;
}

void IntelGen3Mchbar::disable() {
  if (!enabled_by_driver_) return;
  if (chip_.mchbar_through_deven()) {
    bridge_.write32(reg::kBridgeDeven, bridge_.read32(reg::kBridgeDeven) & ~reg::kDevenMchbar);
  } else {
    bridge_.write32(reg::kBridgeMchbar, bridge_.read32(reg::kBridgeMchbar) & ~reg::kMchbarEnable);
  }
  if (allocated_ && space_) {
    bridge_.write32(reg::kBridgeMchbar, bridge_.read32(reg::kBridgeMchbar) & ~static_cast<uint32_t>(kWindowMask));
    space_->release(address_, reg::kMchbarBytes);
  }
  allocated_ = false;
  enabled_by_driver_ = false;
  space_ = nullptr;
}

}  // namespace hardware::intel_gen3
