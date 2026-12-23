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

// Host test stand-ins for the Radeon video BIOS sources (RadeonKmsCore/AmdRadeonBios): a made-up 512-byte image laid out as section 7.2
// describes (signature, PCI data structure at 0x1c0 with code type 0, BIOS header at 0x100 with "ATOM" at +4 for an ATOM BIOS), and a
// source object that serves set images and records the order of the calls (A ATRM, V VFCT, B aperture, E expansion ROM, P platform).
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

inline allocators::IAllocator& host_allocator() {
  static DmaArena arena(4ull << 20);
  return arena;
}

// An allocator that never gives memory, for the out-of-memory paths.
class FailingAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t) override { return nullptr; }
  void* allocate_aligned(uint64_t, uint64_t) override { return nullptr; }
  void deallocate(void*) override {}
};

inline std::vector<uint8_t> make_bios_image(bool atom) {
  std::vector<uint8_t> image(0x200, 0);
  image[0] = 0x55;
  image[1] = 0xaa;
  image[2] = 0x01;          // 512 bytes in 512-byte units
  image[0x18] = 0xc0;       // PCI data structure at 0x1c0
  image[0x19] = 0x01;
  image[0x48] = 0x00;       // BIOS header at 0x100
  image[0x49] = 0x01;
  image[0x1c0] = 'P'; image[0x1c1] = 'C'; image[0x1c2] = 'I'; image[0x1c3] = 'R';
  image[0x1c0 + 0x14] = 0;  // code type: x86
  const char* magic = atom ? "ATOM" : "ATI ";
  for (int i = 0; i < 4; ++i) image[0x104 + i] = static_cast<uint8_t>(magic[i]);
  return image;
}

class FakeAmdRadeonBiosSources final : public hardware::amd_radeon::IAmdRadeonBiosSources {
 public:
  std::vector<uint8_t> atrm_image, vfct_image, expansion_image, platform_image, aperture;
  // When set, the expansion ROM answers only while the ROM-disable bit of BUS_CNTL (0x5420 bit 1) is clear in this model.
  RegisterModel* expansion_only_when_enabled = nullptr;
  std::string calls;

  bool atrm(ByteBuffer& out) override { calls += 'A'; return serve(atrm_image, out); }
  bool vfct(ByteBuffer& out) override { calls += 'V'; return serve(vfct_image, out); }
  bool expansion_rom(ByteBuffer& out) override {
    calls += 'E';
    if (expansion_only_when_enabled && (expansion_only_when_enabled->peek(0x5420) & 2)) return false;
    return serve(expansion_image, out);
  }
  bool platform_rom(ByteBuffer& out) override { calls += 'P'; return serve(platform_image, out); }
  bool read_aperture(ByteView out) override {
    calls += 'B';
    if (aperture.empty()) return false;
    out.fill(0);
    const uint64_t count = aperture.size() < out.size() ? aperture.size() : out.size();
    out.first(count).copy_from(ConstByteView(aperture.data(), count));
    return true;
  }

 private:
  static bool serve(const std::vector<uint8_t>& image, ByteBuffer& out) {
    if (image.empty()) return false;
    return out.append(ConstByteView(image.data(), image.size()));
  }
};

}  // namespace drivertest
