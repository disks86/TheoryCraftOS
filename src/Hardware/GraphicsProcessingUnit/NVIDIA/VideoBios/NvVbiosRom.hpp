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

// The NVIDIA video BIOS image as a driver reads it (docs/Hardware/Nvidia/VideoBios.md section 6, "Reading the ROM image" and "Image
// chain"): a view of the copied ROM, the chain of PCI expansion-ROM images it holds, and bounds-checked little-endian reads with the
// address relocation that puts the FWSEC images right after the PC-AT image.
//
// The image is untrusted input. Every read is checked against the view and reports failure instead of returning 0 (the reference returns
// 0, which turns into "table absent"; callers here decide). The object holds no memory of its own: the bytes must outlive it.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware {
namespace nv_vbios {

// The code types of the images of a VBIOS (PCIR +0x14).
inline constexpr uint8_t kImageTypePcAt = 0x00, kImageTypeEfi = 0x03, kImageTypeNbsi = 0x70, kImageTypeFwsec = 0xE0;
// ROM signatures at image +0 (0xAA55, and the two the reference also accepts) and PCI data structure signatures.
inline constexpr uint16_t kRomSignature = 0xAA55, kRomSignatureAlt = 0xBB77, kRomSignatureNv = 0x4E56;
inline constexpr uint32_t kPcirSignature = 0x52494350, kRgisSignature = 0x53494752, kNpdsSignature = 0x5344504E;
inline constexpr uint32_t kNpdeSignature = 0x4544504E;

struct NvVbiosImageInfo {
  uint32_t base = 0;           // offset of the image in the ROM
  uint32_t size = 0;           // bytes (512-byte units of the NPDE, or of the PCIR without one)
  uint8_t type = 0;            // kImageType*
  bool last = false;           // the chain ends after it (NPDE or PCIR flag; type 0x70 always)
  bool complete = false;       // all `size` bytes are inside the ROM view
  uint16_t rom_signature = 0;
  uint32_t pcir = 0;           // offset of the PCI data structure in the ROM
  uint32_t pcir_signature = 0;
  uint16_t vendor_id = 0, device_id = 0;
  uint16_t pcir_length = 0;
  uint8_t pcir_revision = 0;
  uint32_t class_code = 0;     // the three class-code bytes, +0x0d first in bits 7:0
  uint16_t code_revision = 0;
  uint16_t max_runtime_length = 0;
  bool has_npde = false;
  uint16_t npde_revision = 0, npde_length = 0;
};

enum class NvVbiosRomStatus : uint8_t {
  Ok,
  Empty,           // no bytes
  NoSignature,     // the first image does not start with a ROM signature
  NoPcir,          // the PCI data structure pointer is outside the image or its signature is wrong
  ZeroLength,      // an image claims 0 bytes
};
const char* rom_status_name(NvVbiosRomStatus status);

class NvVbiosRom {
 public:
  static constexpr uint32_t kMaxImages = 16;
  static constexpr uint32_t kImageUnit = 512;
  static constexpr uint32_t kScanLimit = 0x100000;   // the chain walk stops at 1 MiB (nova; the PROM and PRAMIN windows are 1 MiB)

  NvVbiosRom() = default;

  // Parses the image chain of `rom` (raw offsets, no relocation). Ok when at least the first image is valid; the walk stops quietly at the
  // first later position that is not an image (as the reference does) and after an image that does not fit in the view.
  [[nodiscard]] NvVbiosRomStatus open(ConstByteView rom);

  // The header of the image that starts at `base` (raw offset). Ok, or why it is not an image. Does not look at the rest of the chain.
  [[nodiscard]] static NvVbiosRomStatus parse_image(ConstByteView rom, uint32_t base, NvVbiosImageInfo* out);

  // A ROM file may carry data in front of the expansion ROM (BIT specification): the first 512-byte boundary holding 0x55 0xAA followed by
  // a valid PCI data structure. False if there is none.
  [[nodiscard]] static bool locate_expansion_rom(ConstByteView file, uint32_t* offset);

  ConstByteView data() const { return data_; }
  uint32_t image_count() const { return image_count_; }
  [[nodiscard]] const NvVbiosImageInfo* image(uint32_t index) const { return index < image_count_ ? &images_[index] : nullptr; }
  // The first image of `type`, nullptr if there is none.
  [[nodiscard]] const NvVbiosImageInfo* find_image(uint8_t type) const;

  // nvkm's image0_size and imaged_addr: the length of the first (PC-AT) image and the offset of the first image of type 0xE0 (0: none).
  uint32_t image0_size() const { return image0_size_; }
  uint32_t fwsec_address() const { return fwsec_address_; }
  // The bytes of every type 0xE0 image, concatenated in chain order (nova's "FWSEC section"; the EFI image between them is left out).
  uint64_t fwsec_section_size() const;

  // The relocation rule: an address at or past the end of the PC-AT image is rebased onto the first 0xE0 image, when there is one.
  uint64_t relocate(uint64_t address) const {
    return fwsec_address_ != 0 && address >= image0_size_ ? address - image0_size_ + fwsec_address_ : address;
  }

  // Relocated reads (every table pointer). False when any byte is outside the view.
  [[nodiscard]] bool rd8(uint64_t address, uint8_t* out) const { return raw8(relocate(address), out); }
  [[nodiscard]] bool rd16(uint64_t address, uint16_t* out) const { return raw16(relocate(address), out); }
  [[nodiscard]] bool rd32(uint64_t address, uint32_t* out) const { return raw32(relocate(address), out); }
  [[nodiscard]] bool rds8(uint64_t address, int8_t* out) const;
  [[nodiscard]] bool rds16(uint64_t address, int16_t* out) const;
  // `bytes` consecutive bytes from a relocated address, as one view.
  [[nodiscard]] bool view(uint64_t address, uint64_t bytes, ConstByteView* out) const;

  // Reads at raw offsets (the chain walk, signature searches).
  [[nodiscard]] bool raw8(uint64_t offset, uint8_t* out) const { return data_.try_get(offset, out); }
  [[nodiscard]] bool raw16(uint64_t offset, uint16_t* out) const;
  [[nodiscard]] bool raw32(uint64_t offset, uint32_t* out) const;

  // A read of the FWSEC section by section offset (nova's lookup: ROM address - image0 size). False past the section's end.
  [[nodiscard]] bool fwsec8(uint64_t offset, uint8_t* out) const;
  [[nodiscard]] bool fwsec32(uint64_t offset, uint32_t* out) const;

  // The first raw offset at or after `from` where `pattern` occurs; false if it does not.
  [[nodiscard]] bool find(ConstByteView pattern, uint64_t from, uint32_t* offset) const;

  // The 8-bit sum of the first image's bytes is 0 (a PC-AT image's checksum). False when the image is incomplete.
  [[nodiscard]] bool image_checksum_ok(uint32_t index) const;
  [[nodiscard]] static bool sum_is_zero(ConstByteView bytes);

 private:
  ConstByteView data_;
  NvVbiosImageInfo images_[kMaxImages];
  uint32_t image_count_ = 0;
  uint32_t image0_size_ = 0, fwsec_address_ = 0;
};

}  // namespace nv_vbios
}  // namespace hardware
