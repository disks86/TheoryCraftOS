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

// Host tests only: synthetic GFX9 video BIOS images and the places a GPU keeps them (docs/Hardware/AMD/Vega.md 9.8, AtomBios.md 3.1,
// 5.1, 5.2, 7.1.1, 7.1.2, 7.5, 9.2):
//   - an atomfirmware image (ROM header format revision 2) with firmware_info 3.1 (boot clocks, firmware capability, the BIOS_SCRATCH
//     base) and either vram_info 2.3 (discrete: modules of the v9 layout, chosen by BIOS_SCRATCH_4 bits 23:16) or integratedsysteminfo
//     1.11 (APU: memory type and UMA channel count), built on the AtomBios unit's test image builder;
//   - the copy at VRAM offset 0 (FakeAmdGfx9Vram) and the SOC15 ROM port: SMUIO ROM_INDEX sets the flash address, every ROM_DATA read
//     returns the next dword (auto-increment), bytes past the image read 0xFF as an erased flash does.
#pragma once
#include <stdint.h>
#include <memory>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdGfx9Vram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "RegisterModel.hpp"

namespace amdgfx9test {

struct VbiosModule {
  uint8_t type = 0x60;        // atom_dgpu_vram_type: HBM2
  uint8_t channels = 16;
  uint8_t log2_width = 7;     // 16 x 128 = 2048 bits
  uint8_t vendor = 1;
};

struct VbiosSpec {
  bool apu = false;
  uint32_t scratch_base = 0x05C9;    // BIOS_SCRATCH_0 (dword index of the register BAR)
  uint32_t capability = 0x00000002;
  uint32_t sclk_10khz = 85200, mclk_10khz = 94500;
  bool firmware_info = true;
  bool short_firmware_info = false;  // a firmware_info that ends before bios_scratch_reg_startaddr
  bool memory_table = true;
  std::vector<VbiosModule> modules{VbiosModule{}};
  uint8_t apu_type = 0x18;           // DMI type 17: DDR4
  uint8_t apu_channels = 2;
  // ASIC_Init 2.1 bytecode (empty: no ASIC_Init command), for the POST after a reset (AtomBios.md 7.6).
  std::vector<uint8_t> asic_init;
};

inline std::vector<uint8_t> build_vbios(const VbiosSpec& spec) {
  namespace fw = hardware::amd_atom::fw;
  namespace data = hardware::amd_atom::data;
  amdatomtest::ImageBuilder b;
  b.bytes()[amdatomtest::ImageBuilder::kRomHeader + 2] = 2;   // atomfirmware ROM header
  if (spec.firmware_info) {
    namespace fi = fw::atom_firmware_info_v3_1;
    std::vector<uint8_t> body(fi::kSize - 4, 0);
    amdatomtest::put32(body, fi::bootup_sclk_in10khz.offset - 4, spec.sclk_10khz);
    amdatomtest::put32(body, fi::bootup_mclk_in10khz.offset - 4, spec.mclk_10khz);
    amdatomtest::put32(body, fi::firmware_capability.offset - 4, spec.capability);
    amdatomtest::put32(body, fi::bios_scratch_reg_startaddr.offset - 4, spec.scratch_base);
    if (spec.short_firmware_info) body.resize(fi::bios_scratch_reg_startaddr.offset - 4);
    (void)b.data(data::kFirmwareInfo, body, 3, 1);
  }
  if (spec.memory_table && spec.apu) {
    namespace isi = fw::atom_integrated_system_info_v1_11;
    std::vector<uint8_t> body(isi::kSize - 4, 0);
    body[isi::memorytype.offset - 4] = spec.apu_type;
    body[isi::umachannelnumber.offset - 4] = spec.apu_channels;
    (void)b.data(data::kintegratedsysteminfo, body, 1, 11);
  } else if (spec.memory_table) {
    namespace h = fw::atom_vram_info_header_v2_3;
    namespace m = fw::atom_vram_module_v9;
    std::vector<uint8_t> body(h::kSize - 4, 0);
    body[h::vram_module_num.offset - 4] = static_cast<uint8_t>(spec.modules.size());
    uint32_t at = h::vram_module.offset - 4;
    for (const VbiosModule& module : spec.modules) {
      if (body.size() < at + m::kSize) body.resize(at + m::kSize, 0);
      amdatomtest::put16(body, at + m::vram_module_size.offset, m::kSize);
      body[at + m::memory_type.offset] = module.type;
      body[at + m::channel_num.offset] = module.channels;
      body[at + m::channel_width.offset] = module.log2_width;
      body[at + m::vender_rev_id.offset] = module.vendor;
      at += m::kSize;
    }
    (void)b.data(data::kvram_info, body, 2, 3);
  }
  if (!spec.asic_init.empty()) (void)b.command(hardware::amd_atom::command::kASIC_Init, spec.asic_init, 0, 72, 2, 1);
  std::vector<uint8_t> image = b.build();
  image.resize(static_cast<size_t>(image[2]) * 512, 0);   // the length byte covers whole 512-byte blocks
  return image;
}

// The image at VRAM offset 0, as a posted VBIOS leaves it.
inline void place_vbios(FakeAmdGfx9Vram& vram, const std::vector<uint8_t>& image) {
  for (size_t i = 0; i < image.size(); i += 4) {
    uint32_t w = 0;
    for (size_t k = 0; k < 4 && i + k < image.size(); ++k) w |= uint32_t{image[i + k]} << (8 * k);
    vram.poke(i, w);
  }
}

// The SOC15 ROM port of a SMUIO version with ROM_INDEX / ROM_DATA at `index_dword` / `data_dword` (absolute dword indices).
class FakeAmdGfx9RomPort {
 public:
  FakeAmdGfx9RomPort(drivertest::RegisterModel& bar, uint32_t index_dword, uint32_t data_dword, std::vector<uint8_t> flash)
      : flash_(std::make_shared<State>()) {
    flash_->bytes = std::move(flash);
    auto state = flash_;
    bar.define(uint64_t{index_dword} * 4).on_write([state](uint64_t v) {
      state->address = static_cast<uint32_t>(v);
      ++state->index_writes;
    });
    bar.define(uint64_t{data_dword} * 4).on_read([state](uint64_t) -> uint64_t {
      uint32_t w = 0;
      for (uint32_t k = 0; k < 4; ++k) {
        const uint64_t at = uint64_t{state->address} + k;
        w |= uint32_t{at < state->bytes.size() ? state->bytes[at] : uint8_t{0xFF}} << (8 * k);
      }
      state->address += 4;
      ++state->data_reads;
      return w;
    });
  }
  uint32_t index_writes() const { return flash_->index_writes; }
  uint32_t data_reads() const { return flash_->data_reads; }

 private:
  struct State {
    std::vector<uint8_t> bytes;
    uint32_t address = 0;
    uint32_t index_writes = 0, data_reads = 0;
  };
  std::shared_ptr<State> flash_;
};

}  // namespace amdgfx9test
