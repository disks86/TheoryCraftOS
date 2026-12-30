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

// The display board of the GFX8 display tests (AmdPolarisDisplayEngineTest, AmdPolarisScreenTest): a synthetic video BIOS whose command
// tables copy their parameter space to record registers (so every call is seen in order with its parameters), the display object table
// of a board's paths, GPIO_Pin_LUT, FirmwareInfo, and the rig of GPU model, BIOS, DCE model and display engine over them. Written from
// AtomBios.md 12.2, 12.4 and 12.11, not from the unit's code.
#pragma once
#include <stdint.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdPolarisDce.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplayEngine.hpp"

namespace fakepolaris_display {

using namespace hardware;
using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisDce;
using fakepolaris::FakeAmdPolarisGpu;
namespace atomcmd = amd_atom::command;
namespace atomdata = amd_atom::data;
namespace disp = amd_display;
using R = disp::AmdDisplayReg;

// --- the synthetic video BIOS

// Record registers of each command table (dword indices; not display registers of these versions).
constexpr uint32_t kGatingRecord = 0x3B0;       // EnableDispPowerGating: 1 dword
constexpr uint32_t kTransmitterRecord = 0x3B4;  // UNIPHYTransmitterControl: 4
constexpr uint32_t kDceClockRecord = 0x3BC;     // SetDCEClock: 2
constexpr uint32_t kDtdRecord = 0x3C0;          // SetCRTC_UsingDTDTiming: 6
constexpr uint32_t kCrtcRecord = 0x3C8;         // EnableCRTC: 1
constexpr uint32_t kPixelRecord = 0x3CC;        // SetPixelClock: 4
constexpr uint32_t kI2cRecord = 0x3D0;          // ProcessI2cChannelTransaction: 2
constexpr uint32_t kAuxRecord = 0x3D4;          // ProcessAuxChannelTransaction: 2
constexpr uint32_t kDigRecord = 0x3D8;          // DIGxEncoderControl: 3
constexpr uint32_t kSelectRecord = 0x3DB;       // SelectCRTC_Source: 1
constexpr uint32_t kSsRecord = 0x3DC;           // EnableSpreadSpectrumOnPPLL: 2

inline std::vector<uint8_t> recorder(uint32_t base, uint32_t dwords, bool write_back = false, uint32_t answer = 0) {
  using namespace amdatomtest;
  std::vector<uint8_t> code;
  for (uint32_t i = 0; i < dwords; ++i) {
    const uint32_t r = base + i;
    code.insert(code.end(), {static_cast<uint8_t>(kMove + kDReg), attr(kSPs), lo(r), hi(r), static_cast<uint8_t>(i)});
  }
  if (write_back) {
    code.insert(code.end(), {static_cast<uint8_t>(kMove + kDPs), attr(kSImm), 0, lo(answer), hi(answer), static_cast<uint8_t>(answer >> 16),
                             static_cast<uint8_t>(answer >> 24)});
  }
  code.push_back(kEot);
  return code;
}

struct Path {
  uint16_t tag;         // ATOM_DEVICE_*_SUPPORT
  uint16_t connector;   // connector object id
  uint16_t encoder;     // encoder object id
  uint8_t hpd_gpio = 0; // 0: no HPD record
  uint8_t ddc = 0;      // 0: no I2C record
};

// ATOM_DEVICE bits, connector and encoder object ids (ObjectID.h).
constexpr uint16_t kDfp1 = 0x0008, kDfp2 = 0x0080, kDfp3 = 0x0200, kDfp4 = 0x0400, kCrt1 = 0x0001, kLcd1 = 0x0002;
constexpr uint16_t kConnDp = 0x3113, kConnHdmi = 0x310C, kConnDviD = 0x3103, kConnVga = 0x3105, kConnEdp = 0x3114, kConnLvds = 0x310E;
constexpr uint16_t kUniphyA = 0x211E, kUniphyD = 0x2220, kUniphyE = 0x2121, kDac1 = 0x2115, kTravis = 0x2123;
// GPIO_Pin_LUT ids of HPD1..HPD6 in the synthetic table.
constexpr uint8_t kHpdGpio[6] = {0x40, 0x41, 0x42, 0x43, 0x44, 0x45};

struct Board {
  std::vector<Path> paths;
  bool firmware_info = true;
  bool object_header = true;
  bool pin_lut = true;
  uint16_t refclk_10khz = 2700;
  uint32_t dispclk_10khz = 60000;
  bool failing_transmitter = false;
  bool failing_gating = false;
  bool failing_crtc = false;
  bool failing_dig = false;
  bool failing_select = false;
  bool failing_pixel = false;
  uint8_t transmitter_crev = 6;
};

inline Board standard_board() {
  Board b;
  b.paths = {
      {kDfp1, kConnDp, kUniphyA, kHpdGpio[0], 0x90},      // DP on UNIPHY A, HPD1
      {kDfp2, kConnHdmi, kUniphyD, kHpdGpio[2], 0x91},    // HDMI on UNIPHY1 link B (transmitter D), HPD3
      {kDfp3, kConnDviD, kUniphyE, kHpdGpio[4], 0x92},    // DVI-D on UNIPHY2 link A (transmitter E), HPD5
      {kCrt1, kConnVga, kDac1, 0, 0x93},                  // VGA on the DAC: not driven by the unit
      {kDfp4, 0x3213, kTravis, kHpdGpio[1], 0x94},        // DP through an external bridge: not driven
  };
  return b;
}

inline void put16(std::vector<uint8_t>& t, uint32_t at, uint32_t v) {
  t.at(at) = static_cast<uint8_t>(v);
  t.at(at + 1) = static_cast<uint8_t>(v >> 8);
}

// Object_Header crev 3 (AtomBios.md 12.2): header, then the path, encoder and connector tables, records after them.
inline std::vector<uint8_t> object_header(const Board& b) {
  std::vector<uint8_t> t(0x800, 0);
  uint16_t support = 0;
  for (const Path& p : b.paths) support |= p.tag;
  put16(t, 0x04, support);
  put16(t, 0x06, 0x300);   // connectors
  put16(t, 0x08, 0);       // no routers
  put16(t, 0x0A, 0x200);   // encoders
  put16(t, 0x0E, 0x020);   // paths
  t[0x20] = static_cast<uint8_t>(b.paths.size());
  uint32_t at = 0x24;
  for (const Path& p : b.paths) {
    put16(t, at, p.tag);
    put16(t, at + 2, 10);
    put16(t, at + 4, p.connector);
    put16(t, at + 6, 0x1100);
    put16(t, at + 8, p.encoder);
    at += 10;
  }
  // Encoders, each with an empty record list at 0x2F0.
  std::vector<uint16_t> encoders;
  for (const Path& p : b.paths) {
    bool seen = false;
    for (const uint16_t e : encoders) seen |= e == p.encoder;
    if (!seen) encoders.push_back(p.encoder);
  }
  t[0x200] = static_cast<uint8_t>(encoders.size());
  for (size_t i = 0; i < encoders.size(); ++i) {
    put16(t, 0x204 + 8 * static_cast<uint32_t>(i), encoders[i]);
    put16(t, 0x208 + 8 * static_cast<uint32_t>(i), 0x2F0);
  }
  t[0x2F0] = 0xFF;
  t[0x2F1] = 2;
  // Connectors with their I2C and HPD records.
  t[0x300] = static_cast<uint8_t>(b.paths.size());
  uint32_t record = 0x500;
  for (size_t i = 0; i < b.paths.size(); ++i) {
    const Path& p = b.paths[i];
    put16(t, 0x304 + 8 * static_cast<uint32_t>(i), p.connector);
    put16(t, 0x308 + 8 * static_cast<uint32_t>(i), record);
    if (p.ddc != 0) {
      t[record] = 1; t[record + 1] = 4; t[record + 2] = p.ddc; t[record + 3] = 0;
      record += 4;
    }
    if (p.hpd_gpio != 0) {
      t[record] = 2; t[record + 1] = 4; t[record + 2] = p.hpd_gpio; t[record + 3] = 1;
      record += 4;
    }
    t[record] = 0xFF;
    t[record + 1] = 2;
    record += 2;
  }
  return std::vector<uint8_t>(t.begin() + 4, t.end());
}

inline std::vector<uint8_t> pin_lut() {
  // HPD1..6 on DC_GPIO_HPD_A bits 0, 8, 16, 24, 26, 28; one HPD-like id on another register (no HPD).
  std::vector<uint8_t> b;
  const uint8_t shifts[6] = {0, 8, 16, 24, 26, 28};
  for (uint32_t i = 0; i < 6; ++i) b.insert(b.end(), {static_cast<uint8_t>(kDcGpioHpdA), static_cast<uint8_t>(kDcGpioHpdA >> 8), shifts[i], kHpdGpio[i]});
  b.insert(b.end(), {0x34, 0x12, 0, 0x4F});
  return b;
}

inline std::vector<uint8_t> board_bios(const Board& o, uint32_t* object_at = nullptr, uint32_t* object_bytes = nullptr) {
  using namespace amdatomtest;
  ImageBuilder b;
  if (o.firmware_info) {
    // FirmwareInfo 2.2: ulDefaultDispEngineClkFreq at 0x28, usCoreReferenceClock at 0x52 (table offsets; the body starts after the header).
    std::vector<uint8_t> firmware(0x60 - 4, 0);
    for (uint32_t i = 0; i < 4; ++i) firmware[0x28 - 4 + i] = static_cast<uint8_t>(o.dispclk_10khz >> (8 * i));
    firmware[0x52 - 4] = static_cast<uint8_t>(o.refclk_10khz);
    firmware[0x53 - 4] = static_cast<uint8_t>(o.refclk_10khz >> 8);
    b.data(atomdata::kFirmwareInfo, firmware, 2, 2);
  }
  if (o.object_header) {
    const std::vector<uint8_t> body = object_header(o);
    const uint32_t at = b.data(atomdata::kObject_Header, body, 1, 3);
    if (object_at != nullptr) *object_at = at;
    if (object_bytes != nullptr) *object_bytes = static_cast<uint32_t>(body.size() + 4);
  }
  if (o.pin_lut) b.data(atomdata::kGPIO_Pin_LUT, pin_lut());
  const std::vector<uint8_t> fail = {0};   // opcode 0: the interpreter's InvalidOpcode
  b.command(atomcmd::kEnableDispPowerGating, o.failing_gating ? fail : recorder(kGatingRecord, 1), 0, 4, 2, 1);
  b.command(atomcmd::kUNIPHYTransmitterControl, o.failing_transmitter ? fail : recorder(kTransmitterRecord, 4), 0, 16, 1, o.transmitter_crev);
  b.command(atomcmd::kSetPixelClock, o.failing_pixel ? fail : recorder(kPixelRecord, 4), 0, 16, 1, 7);
  b.command(atomcmd::kDIGxEncoderControl, o.failing_dig ? fail : recorder(kDigRecord, 3), 0, 12, 1, 5);
  b.command(atomcmd::kSelectCRTC_Source, o.failing_select ? fail : recorder(kSelectRecord, 1), 0, 4, 1, 3);
  b.command(atomcmd::kEnableSpreadSpectrumOnPPLL, recorder(kSsRecord, 2), 0, 8, 1, 3);
  b.command(atomcmd::kSetDCEClock, recorder(kDceClockRecord, 2, true, 60000), 0, 16, 2, 1);
  b.command(atomcmd::kSetCRTC_UsingDTDTiming, recorder(kDtdRecord, 6), 0, 24, 1, 3);
  b.command(atomcmd::kEnableCRTC, o.failing_crtc ? fail : recorder(kCrtcRecord, 1), 0, 4, 1, 1);
  // The channel tables: the I2C table reports HW_ASSISTED_I2C_STATUS_SUCCESS (ucStatus, byte 1, = 1); the AUX table answers an ACK with
  // no data (ucReplyStatus and ucDataOutLen, bytes 5 and 6, = 0) after recording its parameters.
  b.command(atomcmd::kProcessI2cChannelTransaction, recorder(kI2cRecord, 2, true, 0x100), 0, 8, 1, 1);
  {
    using namespace amdatomtest;
    std::vector<uint8_t> aux = recorder(kAuxRecord, 2);
    aux.pop_back();
    aux.insert(aux.end(), {static_cast<uint8_t>(kMove + kDPs), attr(kSImm), 1, 0, 0, 0, 0});
    aux.push_back(kEot);
    b.command(atomcmd::kProcessAuxChannelTransaction, aux, 0, 8, 1, 2);
  }
  return b.build();
}

inline disp::AmdDisplayIdentity identity_of(Chip chip) {
  const ChipInfo& info = chip_info(chip);
  return disp::amd_display_identify_by_family(static_cast<uint16_t>(family(info)), static_cast<uint8_t>(external_revision(chip, 0)), 0x67DF);
}

struct Rig {
  explicit Rig(const Board& board = standard_board(), Chip chip = Chip::Polaris10, int64_t ext_rev = -1)
      : info(chip_info(chip)), gpu(info.apu), access(gpu, time, info), bios(arena, access, time, nullptr, PciAddress{0, 0, 0}),
        vbios(bios, access), dce(gpu, identity_of(chip)),
        engine(allocator, info, ext_rev < 0 ? external_revision(chip, 0) : static_cast<uint32_t>(ext_rev), 0x67DF, dce, time, bios, vbios),
        image(board_bios(board)) {}
  bool open() { return bios.use_image(ConstByteView(image.data(), image.size())) == BiosStatus::Done; }
  uint32_t at(R reg, uint32_t instance = 0) { return gpu.peek(dce.index(reg, instance)); }
  void set(R reg, uint32_t instance, uint32_t value) { gpu.poke(dce.index(reg, instance), value); }
  std::vector<uint32_t> writes(R reg, uint32_t instance = 0) { return gpu.writes_to(dce.index(reg, instance)); }
  // The byte `offset` of the parameters the table with record `base` was last called with.
  uint8_t byte(uint32_t base, uint32_t offset) { return static_cast<uint8_t>(gpu.peek(base + offset / 4) >> (8 * (offset % 4))); }

  const ChipInfo& info;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena;
  fakepolaris::TestAllocator allocator;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access;
  AmdPolarisBios bios;
  AmdPolarisDisplayVbios vbios;
  FakeAmdPolarisDce dce;
  AmdPolarisDisplayEngine engine;
  std::vector<uint8_t> image;
};

// --- helpers

}  // namespace fakepolaris_display
