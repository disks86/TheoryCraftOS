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
// A Polaris 10 board for the AmdPolaris host tests: the firmware files of 8.1 in their containers (FirmwarePspSmu.md 3,
// VolcanicIslandsPolaris.md 8.2; synthetic payloads), a legacy video BIOS (AtomBios.md 3.1, 7.6, 12.7: FirmwareInfo with boot clocks,
// GFX info 2.1, an ASIC_Init that writes register 0x3A5 = 0x1234, an I2C table that records its parameter space in 0x3A6 / 0x3A7), and
// the GPU, CP and SDMA models wired together: the CP and SDMA translate through the GART the driver under test owns (`translate`), both
// doorbell clients share one BAR, and a ticker on the fake clock plays the SMC's side of the 8.3 firmware load (LoadUcodes 0x254 answered
// with every image loaded, unless `load_never_completes`).
//
// Assumptions not in the documents: the SMC soft-register block is at 0x3F000; 67DF revision E7 asks for the kicker SMC image.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdPolarisCp.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisSdma.hpp"
#include "FakeAmdPolarisVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSmu7Load.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVm.hpp"

namespace fakepolaris {

using namespace hardware;
using namespace hardware::amd_polaris;
namespace atomcmd = amd_atom::command;
namespace atomdata = amd_atom::data;

// --- firmware files (the containers of FirmwarePspSmu.md 3 and VolcanicIslandsPolaris.md 8.2)

inline void put32(std::vector<uint8_t>& out, uint64_t at, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) out[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
inline void put16(std::vector<uint8_t>& out, uint64_t at, uint16_t value) {
  out[at] = static_cast<uint8_t>(value);
  out[at + 1] = static_cast<uint8_t>(value >> 8);
}
inline void common(std::vector<uint8_t>& f, uint16_t major, uint16_t minor, uint32_t header_bytes, uint32_t payload_bytes) {
  f.assign(header_bytes + payload_bytes, 0);
  put32(f, 0, static_cast<uint32_t>(f.size()));
  put32(f, 4, header_bytes);
  put16(f, 8, major);
  put16(f, 10, minor);
  put16(f, 12, 8);
  put32(f, 16, 0x12345);
  put32(f, 20, payload_bytes);
  put32(f, 24, header_bytes);
  for (uint32_t i = 0; i < payload_bytes; i += 4) put32(f, header_bytes + i, 0xC0DE0000u | i);
}
// gfx v1.0: feature version, jump-table offset and size in dwords.
inline std::vector<uint8_t> gfx_file(uint32_t feature, uint32_t jt_offset, uint32_t jt_size, uint32_t payload = 0x1000) {
  std::vector<uint8_t> f;
  common(f, 1, 0, 44, payload);
  put32(f, 32, feature);
  put32(f, 36, jt_offset);
  put32(f, 40, jt_size);
  return f;
}
// rlc v2.0 (as AmdPolarisFirmwareTest builds it): a direct list, two empty blocks, an 8-word restore list.
inline std::vector<uint8_t> rlc_file() {
  std::vector<uint8_t> f;
  const uint32_t header = kRlcV2HeaderBytes, arrays = 24 * 4, payload = 0x800;
  common(f, 2, 0, header + arrays, payload);
  const uint32_t fields[18] = {7, 2, 4, 0, 0, 0, 0x10, 0x20, 0, 0x60, 16 * 4, header, 8 * 4, header + 64, 0, header, 0, header};
  for (uint32_t i = 0; i < 18; ++i) put32(f, 32 + i * 4, fields[i]);
  for (uint32_t i = 0; i < 14; ++i) put32(f, header + i * 4, 0x100 + i);
  put32(f, header + 14 * 4, 0xFFFFFFFF);
  put32(f, header + 15 * 4, 0xFFFFFFFF);
  for (uint32_t i = 0; i < 8; ++i) put32(f, header + 64 + i * 4, 0x200 + i);
  return f;
}
inline std::vector<uint8_t> sdma_file() {
  std::vector<uint8_t> f;
  common(f, 1, 1, 52, 0x400);
  put32(f, 32, 31);
  put32(f, 36, 5);
  put32(f, 40, 1);
  put32(f, 44, 2);
  put32(f, 48, 20);
  return f;
}
inline std::vector<uint8_t> mc_file() {
  std::vector<uint8_t> f;
  common(f, 1, 0, 40 + 16, 64);
  put32(f, 32, 16);
  put32(f, 36, 40);
  put32(f, 40, 0x9F);
  put32(f, 44, 0x11);
  put32(f, 48, 0xA0);
  put32(f, 52, 0x22);
  return f;
}
inline std::vector<uint8_t> smc_file() {
  std::vector<uint8_t> f;
  common(f, 1, 0, 36, 0x400);
  put32(f, 32, 0x20000);
  return f;
}

// A firmware source over named files; `reads` counts every name asked for.
class Files final : public driver::IFirmwareSource {
 public:
  bool read(StringView name, ByteBuffer& out) override {
    const std::string key(name.data(), name.size());
    ++reads[key];
    const auto found = files.find(key);
    if (found == files.end() || found->second.empty()) return false;
    out.clear();
    return out.append(ConstByteView(found->second.data(), found->second.size()));
  }
  std::map<std::string, std::vector<uint8_t>> files;
  std::map<std::string, uint32_t> reads;
};

inline std::string first_name(Chip chip, Image image) {
  FirmwareCandidates c;
  if (!firmware_candidates(chip_info(chip), Variants{}, image, 0, &c)) return std::string();
  return std::string(c.names[0].view().data(), c.names[0].view().size());
}

inline void polaris10_files(Files& f, bool mec2 = true) {
  const Chip chip = Chip::Polaris10;
  f.files[first_name(chip, Image::Pfp)] = gfx_file(0x30, 0, 0);
  f.files[first_name(chip, Image::Me)] = gfx_file(0x31, 0, 0);
  f.files[first_name(chip, Image::Ce)] = gfx_file(0x32, 0, 0);
  f.files[first_name(chip, Image::Mec)] = gfx_file(0x33, 0x100, 0x10);
  if (mec2) f.files[first_name(chip, Image::Mec2)] = gfx_file(0x34, 0x100, 0x10);
  f.files[first_name(chip, Image::Rlc)] = rlc_file();
  f.files[first_name(chip, Image::Sdma0)] = sdma_file();
  f.files[first_name(chip, Image::Sdma1)] = sdma_file();
  f.files[first_name(chip, Image::Mc)] = mc_file();
}

// --- the video BIOS

inline std::vector<uint8_t> atom_words(std::initializer_list<uint32_t> values) {
  using namespace amdatomtest;
  std::vector<uint8_t> out;
  for (uint32_t v : values) out.insert(out.end(), {lo(v), hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)});
  return out;
}

// A legacy image: FirmwareInfo with the boot clocks, GFX info 2.1 with Polaris 10's counts, an ASIC_Init that writes 0x3A5 = 0x1234,
// and the I2C channel table that records its parameter space in two registers.
// With `display`: FirmwareInfo long enough for the 27 MHz crystal (usCoreReferenceClock at 0x52) and the default DISPCLK (0x28, 600 MHz), a
// display object table with one DP connector on UNIPHY A whose HPD record names HPD1 (GPIO_Pin_LUT on DC_GPIO_HPD_A 0x488D, bit 0), and
// display command tables that record their parameter space from register 0x3B0 on (AmdPolarisDisplayEngineTest has the full board).
inline void polaris10_display_tables(amdatomtest::ImageBuilder& b) {
  using namespace amdatomtest;
  std::vector<uint8_t> t(0x100, 0);
  auto u16 = [&t](uint32_t at, uint32_t v) { t[at] = lo(v); t[at + 1] = hi(v); };
  u16(0x04, 0x0008);   // DFP1
  u16(0x06, 0x80);     // connectors
  u16(0x0A, 0x60);     // encoders
  u16(0x0E, 0x20);     // paths
  t[0x20] = 1;
  u16(0x24, 0x0008); u16(0x26, 10); u16(0x28, 0x3113); u16(0x2A, 0x1100); u16(0x2C, 0x211E);
  t[0x60] = 1; u16(0x64, 0x211E); u16(0x68, 0x78); t[0x78] = 0xFF; t[0x79] = 2;
  t[0x80] = 1; u16(0x84, 0x3113); u16(0x88, 0xA0);
  t[0xA0] = 2; t[0xA1] = 4; t[0xA2] = 0x40; t[0xA3] = 1; t[0xA4] = 0xFF; t[0xA5] = 2;
  b.data(atomdata::kObject_Header, std::vector<uint8_t>(t.begin() + 4, t.end()), 1, 3);
  b.data(atomdata::kGPIO_Pin_LUT, {0x8D, 0x48, 0, 0x40});
  auto recorder = [](uint32_t base, uint32_t dwords) {
    std::vector<uint8_t> code;
    for (uint32_t i = 0; i < dwords; ++i) {
      const uint32_t r = base + i;
      code.insert(code.end(), {static_cast<uint8_t>(kMove + kDReg), attr(kSPs), lo(r), hi(r), static_cast<uint8_t>(i)});
    }
    code.push_back(kEot);
    return code;
  };
  b.command(atomcmd::kEnableDispPowerGating, recorder(0x3B0, 1), 0, 4, 2, 1);
  b.command(atomcmd::kUNIPHYTransmitterControl, recorder(0x3B4, 4), 0, 16, 1, 6);
  b.command(atomcmd::kSetDCEClock, recorder(0x3BC, 2), 0, 16, 2, 1);
  b.command(atomcmd::kSetCRTC_UsingDTDTiming, recorder(0x3C0, 6), 0, 24, 1, 3);
  b.command(atomcmd::kEnableCRTC, recorder(0x3C8, 1), 0, 4, 1, 1);
}

inline std::vector<uint8_t> polaris10_bios(bool gfx_info = true, bool i2c = true, bool display = false) {
  using namespace amdatomtest;
  ImageBuilder b;
  std::vector<uint8_t> firmware = atom_words({0x00010203, 60000, 175000, 0, 0, 0});
  firmware.resize((display ? 0x60 : 72) - 4, 0);
  if (display) {
    for (uint32_t i = 0; i < 4; ++i) firmware[0x28 - 4 + i] = static_cast<uint8_t>(70000u >> (8 * i));
    firmware[0x52 - 4] = lo(2700);
    firmware[0x53 - 4] = hi(2700);
    polaris10_display_tables(b);
  }
  b.data(atomdata::kFirmwareInfo, firmware, 2, 2);
  if (gfx_info) {
    // +4 minor, +5 major, +6 SEs, +7 tile pipes, +8 CUs per SH, +9 SHs per SE, +0xA RBs per SE, +0xB texture channel caches.
    b.data(atomdata::kGFX_Info, {8, 0, 4, 8, 9, 1, 4, 16}, 2, 1);
  }
  // MOVE_REG reg[0x3A5] = imm32 0x1234; EOT.
  b.command(atomcmd::kASIC_Init, {static_cast<uint8_t>(kMove + kDReg), attr(kSImm), lo(0x3A5), hi(0x3A5), 0x34, 0x12, 0, 0, kEot}, 0, 64);
  if (i2c) {
    // ProcessI2cChannelTransaction: PS dword 0 to register 0x3A6, PS dword 1 to 0x3A7.
    b.command(atomcmd::kProcessI2cChannelTransaction,
              {static_cast<uint8_t>(kMove + kDReg), attr(kSPs), lo(0x3A6), hi(0x3A6), 0, static_cast<uint8_t>(kMove + kDReg), attr(kSPs), lo(0x3A7),
               hi(0x3A7), 1, kEot},
              0, 8);
  }
  return b.build();
}

// --- the board

inline constexpr uint32_t kSoftRegisters = 0x3F000;

// Both doorbell clients behind one BAR.
class Doorbells final : public driver::IRegisterSpace {
 public:
  Doorbells(fakepolaris::FakeAmdPolarisCpDoorbells& cp, fakepolaris::FakeAmdPolarisSdmaDoorbells& sdma) : cp_(cp), sdma_(sdma) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override { return cp_.read(offset, bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    cp_.write(offset, bytes, value);
    sdma_.write(offset, bytes, value);
  }
  uint64_t length() const override { return 4096; }

 private:
  fakepolaris::FakeAmdPolarisCpDoorbells& cp_;
  fakepolaris::FakeAmdPolarisSdmaDoorbells& sdma_;
};

// The board's hardware. The CP and SDMA translate through the GART `gart_of` returns (the driver's, once it has started).
struct BoardHardware {
  explicit BoardHardware(Chip chip_ = Chip::Polaris10)
      : chip(chip_),
        gpu(chip_info(chip_).apu),
        cp(gpu, [this](uint64_t page) { return translate(page); }),
        sdma(gpu, [this](uint64_t page) { return translate(page); }),
        bar(gpu, cp),
        cp_doorbells(cp),
        sdma_doorbells(gpu, sdma),
        doorbells(cp_doorbells, sdma_doorbells),
        vram(1ull << 20) {
    polaris10_files(files);
    files.files["amdgpu/polaris10_k_smc.bin"] = smc_file();   // 67DF revision E7 is a kicker part (8.1)
    files.files["amdgpu/polaris10_smc.bin"] = smc_file();
    gpu.poke(reg::kMcVmFbLocation, 0x00FF00F4);
    gpu.poke(reg::kMcSeqMisc0, 0x50000000u | 0x80u);   // GDDR5; the training-done bit the Polaris MC load waits for
    gpu.set_smc(kSmu7SoftRegistersField, kSoftRegisters);
    smc_running(true);
    tick();
  }
  BoardHardware(const BoardHardware&) = delete;
  BoardHardware& operator=(const BoardHardware&) = delete;

  Optional<uint64_t> translate(uint64_t page) {
    AmdPolarisGart* gart = gart_of ? gart_of() : nullptr;
    return gart ? gart->translate(page) : Optional<uint64_t>();
  }
  void smc_running(bool on) {
    gpu.set_smc(amd_fw::smu7::kSmcSysconClockCntl0, on ? 0u : amd_fw::smu7::kSmcSysconClockCntl0CkDisableMask);
    gpu.set_smc(amd_fw::smu7::kSmcPcC, on ? amd_fw::kSmcRunningPc : 0u);
  }
  // The video BIOS in the ROM (read through SMC ROM_INDEX / ROM_DATA).
  void set_bios(const std::vector<uint8_t>& image) {
    std::vector<uint32_t> rom((image.size() + 3) / 4, 0);
    for (uint64_t i = 0; i < image.size(); ++i) rom[i / 4] |= uint32_t{image[i]} << (8 * (i % 4));
    gpu.set_rom(rom);
  }
  // The SMC's side of 8.3: once LoadUcodes (0x254) is sent, every image is reported loaded.
  void tick() {
    if (!load_never_completes) {
      for (const auto& message : gpu.messages()) {
        if (message.first == 0x254) gpu.set_smc(kSoftRegisters + 0x6C, message.second | 1);
      }
    }
    time.at(5, [this] { tick(); });
  }
  bool gart_on() { return (gpu.peek(reg::kVmContext0Cntl) & 1u) != 0; }
  bool ih_on() { return (gpu.peek(reg::kIhRbCntl) & 1u) != 0; }

  Chip chip;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena;
  Files files;
  FakeAmdPolarisGpu gpu;
  FakeAmdPolarisCp cp;
  FakeAmdPolarisSdmaEngine sdma;
  FakeAmdPolarisCpBar bar;
  FakeAmdPolarisCpDoorbells cp_doorbells;
  FakeAmdPolarisSdmaDoorbells sdma_doorbells;
  Doorbells doorbells;
  FakeAmdPolarisVram vram;
  std::function<AmdPolarisGart*()> gart_of;
  bool load_never_completes = false;
};

}  // namespace fakepolaris
