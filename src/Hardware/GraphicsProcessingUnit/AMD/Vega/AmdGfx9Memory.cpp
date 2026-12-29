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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Memory.hpp"

namespace hardware::amd_gfx9 {
namespace {

constexpr uint16_t kExtendedCapabilityStart = 0x100;
constexpr uint16_t kRebarCapabilityId = 0x15;
constexpr uint32_t kMaxExtendedCapabilities = 64;   // a loop in a corrupt list stops here
constexpr uint64_t kPage = 4096;

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

}  // namespace

uint64_t bar_bytes_from_rebar(const IPciBus& pci, PciAddress address, uint8_t bar) {
  uint16_t at = kExtendedCapabilityStart;
  for (uint32_t walked = 0; walked < kMaxExtendedCapabilities && at >= kExtendedCapabilityStart; ++walked) {
    const uint32_t header = pci.read32(address, at);
    if (header == 0 || header == 0xFFFFFFFFu) return 0;   // no extended space (or no device)
    if ((header & 0xFFFF) == kRebarCapabilityId) {
      // The first control register (at +8) gives the number of resizable BARs in bits 7:5; each BAR has a capability / control pair.
      const uint32_t first_control = pci.read32(address, static_cast<uint16_t>(at + 8));
      uint32_t count = (first_control >> 5) & 0x7;
      count = count == 0 || count > 6 ? 6 : count;
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t control = pci.read32(address, static_cast<uint16_t>(at + 8 + 8 * i));
        if ((control & 0x7) != bar) continue;
        const uint32_t log2_mib = (control >> 8) & 0x3F;
        // Sizes above 2^63 bytes cannot be expressed in a 64-bit window.
        return log2_mib <= 43 ? (uint64_t{1} << 20) << log2_mib : 0;
      }
      return 0;
    }
    at = static_cast<uint16_t>(header >> 20);
  }
  return 0;
}

ReservationError vbios_reservation(Chip chip, const PreOsDisplay& display, uint64_t vram_bytes, bool virtual_function,
                                   amd_core::StolenVram* out) {
  *out = amd_core::StolenVram{};
  const bool has_display = chip_info(chip).display != Display::kNone;
  if (virtual_function || !has_display) return ReservationError::kNone;
  if (!display.known) [[unlikely]] return ReservationError::kUnknownDisplay;
  amd_core::StolenVramInput input;
  input.virtual_function = false;
  input.has_display = true;
  input.vram_bytes = vram_bytes;
  input.scanout_bytes = display.vga_mode ? kVgaReservationBytes : uint64_t{display.width} * display.height * 4;
  input.keep_9mib = amd_core::stolen_vram_keeps_9mib(amd_core::Chip::kUnknown, amd_core::IpVersion::decode(chip_info(chip).ip.gc), false);
  *out = amd_core::stolen_vram(input);
  return ReservationError::kNone;
}

// --- AmdGfx9VramHeap -------------------------------------------------------------------------------------------------------------------

bool AmdGfx9VramHeap::init(uint64_t vram_bytes, const amd_core::StolenVram& stolen) {
  kernel::ScopedMutex guard(mutex_);
  vram_bytes_ = 0;
  reserved_bytes_ = 0;
  const uint64_t reserved = stolen.total();
  if (vram_bytes == 0 || reserved >= vram_bytes) [[unlikely]] return false;
  if (!ranges_.reset(0, vram_bytes)) [[unlikely]] return false;
  // Round the reservation up to whole pages so that nothing handed out shares a page with the pre-OS frame buffer.
  const uint64_t rounded = (reserved + kPage - 1) & ~(kPage - 1);
  if (rounded != 0 && (rounded >= vram_bytes || !ranges_.reserve(0, rounded))) [[unlikely]] return false;
  vram_bytes_ = vram_bytes;
  reserved_bytes_ = rounded;
  return true;
}

Optional<uint64_t> AmdGfx9VramHeap::allocate(uint64_t bytes, uint64_t alignment) {
  if (bytes == 0 || !power_of_two(alignment) || alignment < kPage || bytes > UINT64_MAX - (kPage - 1)) [[unlikely]] return {};
  kernel::ScopedMutex guard(mutex_);
  if (vram_bytes_ == 0) [[unlikely]] return {};
  return ranges_.allocate((bytes + kPage - 1) & ~(kPage - 1), alignment);
}

bool AmdGfx9VramHeap::release(uint64_t offset) {
  kernel::ScopedMutex guard(mutex_);
  return ranges_.release(offset);
}

bool AmdGfx9VramHeap::reserve(uint64_t offset, uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  if (bytes == 0 || bytes > vram_bytes_ || offset > vram_bytes_ - bytes) [[unlikely]] return false;
  if (!ranges_.reserve(offset, bytes)) [[unlikely]] return false;
  reserved_bytes_ += bytes;
  return true;
}

// --- AmdGfx9Gtt --------------------------------------------------------------------------------------------------------------------------

AmdGfx9Gtt::~AmdGfx9Gtt() {
  for (Slot& slot : slots_) {
    if (!slot.used) continue;
    // The device is being given up: unbind so that a stray access faults instead of reaching freed memory.
    (void)gart_.unbind(slot.gart_offset >> 12, slot.pages);
    slot.memory.release();
    slot.used = false;
  }
  if (live_ != 0) (void)flush_.gart_changed();
}

GttStatus AmdGfx9Gtt::init() {
  kernel::ScopedMutex guard(mutex_);
  if (live_ != 0) [[unlikely]] return GttStatus::kBadArgument;
  ready_ = false;
  if (!gart_.attached()) [[unlikely]] return GttStatus::kNotReady;
  if (!ranges_.reset(0, gart_.gart_bytes())) [[unlikely]] return GttStatus::kNotReady;
  ready_ = true;
  return GttStatus::kOk;
}

GttStatus AmdGfx9Gtt::allocate(uint64_t bytes, uint64_t alignment, GttBuffer* out) {
  *out = GttBuffer{};
  if (bytes == 0 || !power_of_two(alignment) || bytes > UINT64_MAX - (kPage - 1)) [[unlikely]] return GttStatus::kBadArgument;
  if (alignment < kPage) alignment = kPage;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  kernel::ScopedMutex guard(mutex_);
  if (!ready_) [[unlikely]] return GttStatus::kNotReady;
  Slot* slot = nullptr;
  uint32_t index = 0;
  for (uint32_t i = 0; i < kSlots; ++i) {
    if (!slots_[i].used) {
      slot = &slots_[i];
      index = i;
      break;
    }
  }
  if (!slot) [[unlikely]] return GttStatus::kNoMemory;
  const Optional<uint64_t> range = ranges_.allocate(rounded, alignment);
  if (!range) return GttStatus::kNoSpace;
  // The GPU sees the block through 4 KiB GART pages, so page alignment of the memory is enough whatever the GPU alignment.
  if (!slot->memory.allocate(allocator_, rounded, kPage, driver::DmaZone::Anywhere)) [[unlikely]] {
    (void)ranges_.release(*range);
    return GttStatus::kNoMemory;
  }
  const uint64_t bus = slot->memory.bus();
  slot->memory.clean();   // the zeroes reach memory before the GPU can read the block
  const uint64_t pages = rounded >> 12;
  if (gart_.bind_contiguous(*range >> 12, bus, pages, true, true) != GmcStatus::kOk || !flush_.gart_changed()) [[unlikely]] {
    (void)gart_.unbind(*range >> 12, pages);
    (void)flush_.gart_changed();
    slot->memory.release();
    (void)ranges_.release(*range);
    return GttStatus::kGartFailed;
  }
  slot->gart_offset = *range;
  slot->pages = pages;
  slot->used = true;
  ++live_;
  out->cpu = slot->memory.view();
  out->gpu_address = gart_.gart_start() + *range;
  out->bus_address = bus;
  out->slot = index + 1;
  return GttStatus::kOk;
}

GttStatus AmdGfx9Gtt::restore() {
  kernel::ScopedMutex guard(mutex_);
  if (!ready_) [[unlikely]] return GttStatus::kNotReady;
  for (Slot& slot : slots_) {
    if (!slot.used) continue;
    if (gart_.bind_contiguous(slot.gart_offset >> 12, slot.memory.bus(), slot.pages, true, true) != GmcStatus::kOk) [[unlikely]] {
      return GttStatus::kGartFailed;
    }
  }
  return live_ == 0 || flush_.gart_changed() ? GttStatus::kOk : GttStatus::kGartFailed;
}

void AmdGfx9Gtt::release(GttBuffer& buffer) {
  if (!buffer.valid()) return;
  kernel::ScopedMutex guard(mutex_);
  const uint32_t index = buffer.slot - 1;
  buffer = GttBuffer{};
  if (index >= kSlots || !slots_[index].used) [[unlikely]] return;
  Slot& slot = slots_[index];
  // Unbind and flush before the memory goes back: the GPU must not reach it afterwards. If either fails the block is kept (still
  // counted as live) rather than handed back while a stale translation may point at it; the destructor tries once more.
  const bool unbound = gart_.unbind(slot.gart_offset >> 12, slot.pages) == GmcStatus::kOk;
  if (!unbound || !flush_.gart_changed()) [[unlikely]] {
    ++quarantined_;
    return;
  }
  slot.memory.release();
  (void)ranges_.release(slot.gart_offset);
  slot.used = false;
  --live_;
}

}  // namespace hardware::amd_gfx9
