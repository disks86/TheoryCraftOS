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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosShadow.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace hardware {
namespace nv_vbios {

namespace {

constexpr uint32_t kRomShadowEnable = 0x50;

// Reads `out.size()` bytes starting at byte `start` of a 32-bit-only BAR0 window at `window`, one aligned word per four bytes.
void read_window(driver::IRegisterSpace& bar0, uint32_t window, uint32_t start, ByteView out) {
  uint32_t word = 0, word_at = ~0u;
  uint32_t at = start;
  for (uint8_t& byte : out) {
    const uint32_t aligned = at & ~3u;
    if (aligned != word_at) {
      word = bar0.read32(window + aligned);
      word_at = aligned;
    }
    byte = static_cast<uint8_t>(word >> (8 * (at & 3)));
    ++at;
  }
}

// True when [offset, offset + bytes) lies within [0, limit).
bool within(uint32_t offset, uint64_t bytes, uint32_t limit) { return offset <= limit && bytes <= uint64_t{limit} - offset; }

}  // namespace

const char* shadow_kind_name(NvVbiosShadowKind kind) {
  switch (kind) {
    case NvVbiosShadowKind::OpenFirmware: return "OpenFirmware";
    case NvVbiosShadowKind::Pramin: return "PRAMIN";
    case NvVbiosShadowKind::Prom: return "PROM";
    case NvVbiosShadowKind::AcpiFast: return "ACPI (fast)";
    case NvVbiosShadowKind::AcpiSlow: return "ACPI (slow)";
    case NvVbiosShadowKind::PciRom: return "PCIROM";
    case NvVbiosShadowKind::Platform: return "PLATFORM";
    case NvVbiosShadowKind::Count: break;
  }
  return "?";
}

NvVbiosShadowPolicy shadow_policy(NvVbiosShadowKind kind) {
  switch (kind) {
    case NvVbiosShadowKind::OpenFirmware: return {0, false, false, true};
    case NvVbiosShadowKind::Pramin: return {0, true, false, false};
    case NvVbiosShadowKind::Prom: return {0, false, false, false};
    case NvVbiosShadowKind::AcpiFast: return {0, false, true, false};
    case NvVbiosShadowKind::AcpiSlow: return {4, false, false, false};
    case NvVbiosShadowKind::PciRom: return {1, false, false, false};
    case NvVbiosShadowKind::Platform: return {1, false, false, false};
    case NvVbiosShadowKind::Count: break;
  }
  return {0, false, false, false};
}

// --- PROM --------------------------------------------------------------------------------------------------------------------------------

uint32_t pci_config_mirror(uint16_t chipset) {
  if (chipset < 0x10) return 0x001800;
  if (chipset >= 0x180 && chipset < 0x190) return 0x092000;
  return 0x088000;
}

bool NvVbiosPromSource::begin() {
  rom_offset_ = 0;
  ifr_version_ = 0;
  // NV4x IGPs have no PROM window.
  if (chip_is_nv40_family(chipset_) && chipset_ >= 0x4c) return false;
  bar0_.clear_bits32(pci_config_mirror(chipset_) + kRomShadowEnable, 1u << 0);
  shadow_cleared_ = true;
  if (!locate_rom()) [[unlikely]] {
    end();
    return false;
  }
  return true;
}

bool NvVbiosPromSource::locate_rom() {
  if (word(0) != kIfrSignature) return true;   // the flash starts with the ROM itself
  const uint32_t fixed1 = word(4);
  ifr_version_ = static_cast<uint8_t>(fixed1 >> 8);
  const uint32_t fixed_size = (fixed1 >> 16) & 0x7fff;
  uint32_t offset = 0;
  if (ifr_version_ == 1 || ifr_version_ == 2) {
    const uint32_t at = fixed_size + 4;
    if ((at & 3) != 0 || !within(at, 4, kShadowScanLimit)) [[unlikely]] return false;
    offset = word(at);
  } else if (ifr_version_ == 3) {
    const uint32_t total = word(8) & 0xfffff;
    if ((total & 3) != 0 || !within(total, 4, kShadowScanLimit)) [[unlikely]] return false;
    const uint32_t directory = word(total) + 4096;
    if (directory < 4096 || (directory & 3) != 0 || !within(directory, 12, kShadowScanLimit)) [[unlikely]] return false;
    if (word(directory) != kRfrdSignature) [[unlikely]] return false;
    offset = word(directory + 8);
    if ((offset & 3) != 0) [[unlikely]] return false;   // open RM: the option ROM offset is 4-byte aligned
  } else {
    return false;
  }
  if (offset >= kShadowScanLimit - 1) [[unlikely]] return false;
  uint8_t signature[2] = {};
  read_window(bar0_, kPromWindow, offset, ByteView(signature, 2));
  if (signature[0] != 0x55 || signature[1] != 0xaa) [[unlikely]] return false;
  rom_offset_ = offset;
  return true;
}

bool NvVbiosPromSource::read(uint32_t offset, ByteView out) {
  if (!within(offset, out.size(), size())) [[unlikely]] return false;
  read_window(bar0_, kPromWindow, rom_offset_ + offset, out);
  return true;
}

void NvVbiosPromSource::end() {
  if (!shadow_cleared_) return;
  bar0_.set_bits32(pci_config_mirror(chipset_) + kRomShadowEnable, 1u << 0);
  shadow_cleared_ = false;
}

// --- PRAMIN ------------------------------------------------------------------------------------------------------------------------------

bool NvVbiosPraminSource::begin() {
  if (chip_is_pre_nv50(chipset_)) return false;
  if (!display_present(bar0_, chipset_)) return false;
  const uint32_t window = bar0_.read32(chip_is_volta_or_later(chipset_) ? kVgaWindowGv100 : kVgaWindowNv50);
  if ((window & 0x8) == 0 || (window & 0x3) != 1) return false;   // disabled, or not in VRAM
  address_ = uint64_t{window & 0xffffff00} << 8;
  fallback_ = address_ == 0;
  saved_base_ = bar0_.read32(kPraminBase);
  if (fallback_) address_ = (uint64_t{saved_base_} << 16) + 0xf0000;   // nouveau only (an open gap of the document)
  bar0_.write32(kPraminBase, static_cast<uint32_t>(address_ >> 16));
  active_ = true;
  return true;
}

bool NvVbiosPraminSource::read(uint32_t offset, ByteView out) {
  if (!active_ || !within(offset, out.size(), kShadowScanLimit)) [[unlikely]] return false;
  read_window(bar0_, kPraminWindow, offset, out);
  return true;
}

void NvVbiosPraminSource::end() {
  if (!active_) return;
  bar0_.write32(kPraminBase, saved_base_);
  active_ = false;
}

// --- ACPI --------------------------------------------------------------------------------------------------------------------------------

bool NvVbiosAcpiSource::read(uint32_t offset, ByteView out) {
  if (!within(offset, out.size(), kShadowScanLimit)) [[unlikely]] return false;
  if (fast_) return acpi_.call(offset, out) == out.size();
  uint64_t done = 0;
  while (done < out.size()) {
    const uint64_t left = out.size() - done;
    const uint32_t chunk = left < kAcpiRomChunk ? static_cast<uint32_t>(left) : kAcpiRomChunk;
    if (acpi_.call(offset + static_cast<uint32_t>(done), out.subview(done, chunk)) != chunk) [[unlikely]] return false;
    done += chunk;
  }
  return true;
}

// --- View sources ------------------------------------------------------------------------------------------------------------------------

uint32_t NvVbiosViewSource::size() const {
  return bytes_.size() < kShadowScanLimit ? static_cast<uint32_t>(bytes_.size()) : kShadowScanLimit;
}

bool NvVbiosViewSource::read(uint32_t offset, ByteView out) {
  ConstByteView part;
  if (!within(offset, out.size(), size()) || !bytes_.try_subview(offset, out.size(), &part)) [[unlikely]] return false;
  return out.copy_from(part);
}

// --- Scoring -----------------------------------------------------------------------------------------------------------------------------

NvVbiosShadowScore score_source(INvVbiosRomSource& source, ByteView buffer) {
  NvVbiosShadowScore result;
  if (!source.begin()) return result;
  const NvVbiosShadowPolicy policy = shadow_policy(source.kind());
  uint64_t limit = buffer.size() < kShadowScanLimit ? buffer.size() : kShadowScanLimit;
  if (source.size() != 0 && source.size() < limit) limit = source.size();

  uint64_t base = 0;
  while (base < limit) {
    // The header first (up to 4 KiB), then the whole image.
    const uint64_t header = limit - base < kShadowHeaderBytes ? limit - base : kShadowHeaderBytes;
    if (!source.read(static_cast<uint32_t>(base), buffer.subview(base, header))) break;
    NvVbiosImageInfo info;
    const ConstByteView read_so_far(buffer.data(), base + header);
    if (NvVbiosRom::parse_image(read_so_far, static_cast<uint32_t>(base), &info) != NvVbiosRomStatus::Ok) break;
    if (info.size > limit - base) break;   // does not fit in the source, the window or the buffer
    if (info.size > header && !source.read(static_cast<uint32_t>(base + header), buffer.subview(base + header, info.size - header))) {
      break;
    }
    const ConstByteView image(buffer.data() + base, info.size);
    uint32_t points = 1;
    if (info.type == kImageTypePcAt && !policy.ignore_checksum && !NvVbiosRom::sum_is_zero(image)) {
      result.bad_checksum = true;
      if (policy.require_checksum) break;   // the image is rejected
      points += policy.read_write ? 2 : 1;
    } else {
      points += 3;
    }
    result.score += points;
    ++result.images;
    result.bytes = static_cast<uint32_t>(base + info.size);
    if (info.last) break;
    base += info.size;   // a multiple of 512: the next image is already aligned
  }
  source.end();
  return result;
}

NvVbiosShadowResult choose_shadow(ArrayView<INvVbiosRomSource* const> sources, ByteView work, ByteView result_buffer,
                                  NvVbiosShadowKind only) {
  NvVbiosShadowResult result;
  for (uint32_t k = 0; k < static_cast<uint32_t>(NvVbiosShadowKind::Count); ++k) {
    const NvVbiosShadowKind kind = static_cast<NvVbiosShadowKind>(k);
    if (only != NvVbiosShadowKind::Count && kind != only) continue;
    INvVbiosRomSource* source = nullptr;
    for (INvVbiosRomSource* candidate : sources) {
      if (candidate != nullptr && candidate->kind() == kind) {
        source = candidate;
        break;
      }
    }
    if (source == nullptr) continue;
    const NvVbiosShadowPolicy policy = shadow_policy(kind);
    if (only == NvVbiosShadowKind::Count && policy.threshold != 0 && result.score.score >= policy.threshold) continue;
    result.tried[k] = true;
    const NvVbiosShadowScore score = score_source(*source, work);
    result.scores[k] = score.score;
    if (score.score <= result.score.score) continue;   // ties go to the earlier source
    ByteView keep;
    if (!result_buffer.try_subview(0, score.bytes, &keep)) [[unlikely]] continue;
    if (!keep.copy_from(ConstByteView(work.data(), score.bytes))) [[unlikely]] continue;
    result.found = true;
    result.kind = kind;
    result.score = score;
    result.image_ = ConstByteView(result_buffer.data(), score.bytes);
  }
  return result;
}

}  // namespace nv_vbios
}  // namespace hardware
