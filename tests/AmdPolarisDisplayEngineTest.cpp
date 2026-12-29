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

// AmdPolarisDisplayEngine (VolcanicIslandsPolaris.md 12 through DisplayCore.md 7.1, 12.2.6, 12.10, 12.15, 8.3): the identification of
// every GFX8 chip, the board read (FirmwareInfo, the display object table, GPIO_Pin_LUT on DC_GPIO_HPD_A), the 7.1 bring-up as the
// VBIOS tables and the DCE registers see it, the HPD set-up and interrupts, a panel with the DMCU and ABM, the scan-out, stop and
// restart, every failure, and four threads. The VBIOS is synthetic: each command table copies its parameter space to its own record
// registers, so every call is seen in order with its parameters. The DCE model is tests/FakeAmdPolarisDce.hpp.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdPolarisDce.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisSink.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplayEngine.hpp"

using namespace hardware;
using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisDce;
using fakepolaris::FakeAmdPolarisGpu;
namespace atomcmd = amd_atom::command;
namespace atomdata = amd_atom::data;
namespace disp = amd_display;
using R = disp::AmdDisplayReg;
using ES = DisplayEngineStatus;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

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

std::vector<uint8_t> recorder(uint32_t base, uint32_t dwords, bool write_back = false, uint32_t answer = 0) {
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
};

Board standard_board() {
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

void put16(std::vector<uint8_t>& t, uint32_t at, uint32_t v) {
  t.at(at) = static_cast<uint8_t>(v);
  t.at(at + 1) = static_cast<uint8_t>(v >> 8);
}

// Object_Header crev 3 (AtomBios.md 12.2): header, then the path, encoder and connector tables, records after them.
std::vector<uint8_t> object_header(const Board& b) {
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

std::vector<uint8_t> pin_lut() {
  // HPD1..6 on DC_GPIO_HPD_A bits 0, 8, 16, 24, 26, 28; one HPD-like id on another register (no HPD).
  std::vector<uint8_t> b;
  const uint8_t shifts[6] = {0, 8, 16, 24, 26, 28};
  for (uint32_t i = 0; i < 6; ++i) b.insert(b.end(), {static_cast<uint8_t>(kDcGpioHpdA), static_cast<uint8_t>(kDcGpioHpdA >> 8), shifts[i], kHpdGpio[i]});
  b.insert(b.end(), {0x34, 0x12, 0, 0x4F});
  return b;
}

std::vector<uint8_t> board_bios(const Board& o, uint32_t* object_at = nullptr, uint32_t* object_bytes = nullptr) {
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
  b.command(atomcmd::kUNIPHYTransmitterControl, o.failing_transmitter ? fail : recorder(kTransmitterRecord, 4), 0, 16, 1, 6);
  b.command(atomcmd::kSetPixelClock, recorder(kPixelRecord, 4), 0, 16, 1, 7);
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

disp::AmdDisplayIdentity identity_of(Chip chip) {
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

void test_helpers() {
  // UNIPHY A..G: ids 0x1E (A, B), 0x20 (C, D), 0x21 (E, F), 0x25 (G, no link B); type 2; enum 1 link A, enum 2 link B.
  const struct {
    uint16_t object;
    bool ok;
    uint8_t transmitter;
  } cases[] = {{0x211E, true, 0}, {0x221E, true, 1}, {0x2120, true, 2}, {0x2220, true, 3}, {0x2121, true, 4}, {0x2221, true, 5},
               {0x2125, true, 6}, {0x2225, false, 0}, {0x231E, false, 0}, {0x201E, false, 0}, {0x2115, false, 0}, {0x2123, false, 0},
               {0x311E, false, 0}, {0x291E, false, 0}, {0xA11E, false, 0}};
  for (const auto& c : cases) {
    uint8_t t = 0xEE;
    CHECK(uniphy_transmitter_of(c.object, &t) == c.ok);
    if (c.ok) CHECK_EQ(t, c.transmitter);
  }
  // The inverse of AmdPolarisDisplay's object table.
  for (uint32_t t = 0; t < 7; ++t) {
    uint8_t id = 0, back = 0xEE;
    CHECK(uniphy_encoder_object(t, &id));
    CHECK(uniphy_transmitter_of(static_cast<uint16_t>(0x2000 | ((t & 1) ? 0x200 : 0x100) | id), &back));
    CHECK_EQ(back, t);
  }
  using CT = amd_atom::AtomConnectorType;
  const struct {
    CT type;
    bool ok;
    disp::AmdVbiosEncoderMode mode;
    disp::AmdDisplayHpdConnector hpd;
  } modes[] = {{CT::DisplayPort, true, disp::AmdVbiosEncoderMode::DisplayPort, disp::AmdDisplayHpdConnector::DisplayPort},
               {CT::Edp, true, disp::AmdVbiosEncoderMode::DisplayPort, disp::AmdDisplayHpdConnector::Edp},
               {CT::HdmiA, true, disp::AmdVbiosEncoderMode::Hdmi, disp::AmdDisplayHpdConnector::Hdmi},
               {CT::HdmiB, true, disp::AmdVbiosEncoderMode::Hdmi, disp::AmdDisplayHpdConnector::Hdmi},
               {CT::DviI, true, disp::AmdVbiosEncoderMode::Dvi, disp::AmdDisplayHpdConnector::Dvi},
               {CT::DviD, true, disp::AmdVbiosEncoderMode::Dvi, disp::AmdDisplayHpdConnector::Dvi},
               {CT::Lvds, true, disp::AmdVbiosEncoderMode::Lvds, disp::AmdDisplayHpdConnector::Lvds},
               {CT::Vga, false, {}, {}}, {CT::DviA, false, {}, {}}, {CT::Svideo, false, {}, {}}, {CT::Composite, false, {}, {}},
               {CT::Din9, false, {}, {}}, {CT::Unknown, false, {}, {}}};
  for (const auto& m : modes) {
    disp::AmdVbiosEncoderMode mode{};
    disp::AmdDisplayHpdConnector hpd{};
    CHECK(connector_modes(m.type, &mode, &hpd) == m.ok);
    if (m.ok) {
      CHECK(mode == m.mode);
      CHECK(hpd == m.hpd);
    }
  }
  CHECK(display_engine_status_name(ES::Done) != display_engine_status_name(ES::Failed));
  CHECK(from_display_status(disp::AmdDisplayStatus::Timeout) == ES::Timeout);
  CHECK(from_display_status(disp::AmdDisplayStatus::Ok) == ES::Done);
  // The literal places of DisplayCore.RegistersDce.md (DCE 11.2) agree with the map the model uses.
  Rig rig;
  CHECK_EQ(rig.dce.index(R::CrtcControl, 0), 0x1B9C);
  CHECK_EQ(rig.dce.index(R::CrtcControl, 3), 0x419C);
  CHECK_EQ(rig.dce.index(R::CrtcBlankControl, 1), 0x1D9D);
  CHECK_EQ(rig.dce.index(R::CrtcMasterUpdateMode, 5), 0x45BE);
  CHECK_EQ(rig.dce.index(R::DcHpdControl, 2), 0x189A + 2 * 8);
  CHECK_EQ(rig.dce.index(R::DcHpdIntControl, 0), 0x1899);
  CHECK_EQ(rig.dce.index(R::DcHpdIntStatus, 5), 0x1898 + 5 * 8);
  CHECK_EQ(rig.dce.index(R::DcHpdToggleFiltCntl, 4), 0x189C + 4 * 8);
  CHECK_EQ(rig.dce.index(R::GrphEnable, 4), 0x4200);
  CHECK_EQ(rig.dce.index(R::MasterCommCntlReg), 0x1620);
  CHECK_EQ(rig.dce.index(R::DcDmcuScratch), 0x1618);
}

// --- start on every chip

void test_no_display() {
  // Topaz has no DCE; a virtual function leaves the display to the host. Nothing is touched.
  Rig topaz(standard_board(), Chip::Topaz);
  CHECK(topaz.open());
  topaz.gpu.clear_log();
  CHECK(topaz.engine.start() == ES::NoDisplay);
  CHECK(!topaz.engine.started());
  CHECK(topaz.gpu.writes().empty());
  Rig vf;
  CHECK(vf.open());
  vf.gpu.clear_log();
  CHECK(vf.engine.start(true) == ES::NoDisplay);
  CHECK(vf.gpu.writes().empty());
  CHECK(vf.engine.program_scanout(0, {}, {}) == ES::NotStarted);
  bool b = true;
  CHECK(vf.engine.connected(0, &b) == ES::NotStarted && !b);
  CHECK(vf.engine.handle_hotplug(0, &b) == ES::NotStarted);
  CHECK(vf.engine.handle_hpd_rx(0) == ES::NotStarted);
  CHECK(vf.engine.flip(0, 0x100000, false) == ES::NotStarted);
  CHECK(vf.engine.flip_pending(0, &b) == ES::NotStarted);
  CHECK(vf.engine.disable_scanout(0) == ES::NotStarted);
  // A Polaris 10 whose external revision DisplayCore reads as DCE 10 (Tonga's 20) disagrees with section 1.
  Rig wrong(standard_board(), Chip::Polaris10, 20);
  CHECK(wrong.open());
  CHECK(wrong.engine.start() == ES::UnknownDisplay);
  Rig none(standard_board(), Chip::Polaris10, 5);
  CHECK(none.open());
  CHECK(none.engine.start() == ES::UnknownDisplay);
}

void test_start_chips() {
  const struct {
    Chip chip;
    disp::AmdDisplayVersion version;
  } chips[] = {{Chip::Tonga, disp::AmdDisplayVersion::Dce100},    {Chip::Fiji, disp::AmdDisplayVersion::Dce100},
               {Chip::Carrizo, disp::AmdDisplayVersion::Dce110},  {Chip::Stoney, disp::AmdDisplayVersion::Dce110},
               {Chip::Polaris10, disp::AmdDisplayVersion::Dce112}, {Chip::Polaris11, disp::AmdDisplayVersion::Dce112},
               {Chip::Polaris12, disp::AmdDisplayVersion::Dce112}, {Chip::VegaM, disp::AmdDisplayVersion::Dce1122}};
  for (const auto& c : chips) {
    Rig rig(standard_board(), c.chip);
    CHECK(rig.open());
    const ES status = rig.engine.start();
    if (status != ES::Done) printf("  chip %u: %s\n", static_cast<unsigned>(c.chip), display_engine_status_name(status));
    CHECK(status == ES::Done);
    const DisplayEngineReport r = rig.engine.report();
    CHECK(r.version == c.version);
    // The part's own pipe count (DisplayCore.md 1.2), not the table's instances (DCE 10 lists a seventh CRTC).
    disp::AmdDisplayResources resources;
    CHECK(disp::amd_display_resources(identity_of(c.chip), &resources));
    CHECK_EQ(r.pipes, resources.pipes);
    CHECK(r.pipes >= 2 && r.pipes <= kMaxDisplayCrtcs);
    CHECK(r.pipes <= rig.dce.instances(R::CrtcControl));
    // 7.1 step 2: INIT for controller 1 once, then DISABLE for every controller, in pipe order.
    const std::vector<uint32_t> gating = rig.gpu.writes_to(kGatingRecord);
    CHECK_EQ(gating.size(), r.pipes + 1);
    if (gating.size() == r.pipes + 1) {
      CHECK_EQ(gating[0] & 0xFFFF, 0x0700);   // ucDispPipeId 0, ATOM_INIT
      for (uint32_t p = 0; p < r.pipes; ++p) CHECK_EQ(gating[p + 1] & 0xFFFF, p);   // pipe p, ATOM_DISABLE
    }
    CHECK_EQ(r.connectors, 3);
    CHECK_EQ(r.skipped_paths, 2);
    CHECK_EQ(r.hpd_pins, 0x15);
  }
}

void test_start_polaris() {
  Rig rig;
  CHECK(rig.open());
  // The firmware left CRTC 2 running.
  rig.set(R::CrtcControl, 2, 1u << 16);
  rig.set(R::CrtcMasterUpdateMode, 0, 2);   // what EnableDispPowerGating leaves (7.1 step 2)
  CHECK(rig.engine.start() == ES::Done);
  CHECK(rig.engine.started());
  const DisplayEngineReport r = rig.engine.report();
  CHECK(r.version == disp::AmdDisplayVersion::Dce112);
  CHECK_EQ(r.crystal_khz, 27000);
  // 60000 (600 MHz) in the table becomes 625 MHz (AtomBios.md 12.11: 53900 to 60000 is raised for DP).
  CHECK_EQ(r.default_dispclk_khz, 625000);
  CHECK_EQ(r.dispclk_khz, 600000);   // what the synthetic table answers
  CHECK_EQ(r.pipes, 6);
  CHECK_EQ(r.blanked_crtcs, 1u << 2);
  CHECK_EQ(r.panels, 0);
  CHECK(!r.dmcu_running);
  // SetDCEClock: 600 MHz in 10 kHz, DISPCLK.
  CHECK_EQ(rig.gpu.writes_to(kDceClockRecord).size(), 1);
  CHECK_EQ(rig.gpu.writes_to(kDceClockRecord)[0], 62500);
  // The connectors in table order, with their transmitters, DIGs, HPD pins and DDC lines.
  DisplayConnector list[kMaxDisplayConnectors];
  CHECK_EQ(rig.engine.connectors(ArrayView<DisplayConnector>(list, kMaxDisplayConnectors)), 3);
  CHECK(list[0].type == amd_atom::AtomConnectorType::DisplayPort);
  CHECK_EQ(list[0].transmitter.transmitter, 0);
  CHECK_EQ(list[0].transmitter.dig, 0);
  CHECK(list[0].has_hpd);
  CHECK_EQ(list[0].hpd, 0);
  CHECK(list[0].has_ddc);
  CHECK_EQ(list[0].ddc_line, 0x90);
  CHECK(list[0].transmitter.mode == disp::AmdVbiosEncoderMode::DisplayPort);
  CHECK_EQ(list[0].encoder_object, kUniphyA);
  CHECK(list[1].type == amd_atom::AtomConnectorType::HdmiA);
  CHECK_EQ(list[1].transmitter.transmitter, 3);
  CHECK_EQ(list[1].transmitter.dig, 3);
  CHECK_EQ(list[1].hpd, 2);
  CHECK(list[1].transmitter.mode == disp::AmdVbiosEncoderMode::Hdmi);
  CHECK(list[2].type == amd_atom::AtomConnectorType::DviD);
  CHECK_EQ(list[2].transmitter.transmitter, 4);
  CHECK_EQ(list[2].hpd, 4);
  CHECK(!list[2].panel);
  // A short view gets only what fits; the count is still the whole.
  DisplayConnector one;
  CHECK_EQ(rig.engine.connectors(ArrayView<DisplayConnector>(&one, 1)), 3);
  CHECK_EQ(one.connector_object, kConnDp);
  // 7.1 step 4: INIT of each transmitter (crev 6: ucPhyId 0, ucAction 1 = 7, ucHPDSel 8 = pin + 1, ucConnObjId 10).
  const std::vector<uint32_t> tx = rig.gpu.writes_to(kTransmitterRecord);
  CHECK_EQ(tx.size(), 3);
  const std::vector<uint32_t> tx2 = rig.gpu.writes_to(kTransmitterRecord + 2);
  const std::vector<uint32_t> tx_hpd = tx2;
  if (tx.size() == 3 && tx2.size() == 3) {
    const uint8_t phy[3] = {0, 3, 4}, hpd[3] = {1, 3, 5}, conn[3] = {0x13, 0x0C, 0x03};
    for (uint32_t i = 0; i < 3; ++i) {
      CHECK_EQ(tx[i] & 0xFF, phy[i]);
      CHECK_EQ((tx[i] >> 8) & 0xFF, 7);
      CHECK_EQ(tx2[i] & 0xFF, hpd[i]);
      CHECK_EQ((tx2[i] >> 16) & 0xFF, conn[i]);
    }
  }
  // Step 2: CRTC_MASTER_UPDATE_MODE 0 on every CRTC; step 5: VGA off, blank double-buffered, then blank data on.
  for (uint32_t c = 0; c < 6; ++c) {
    CHECK_EQ(rig.at(R::CrtcMasterUpdateMode, c) & 7, 0);
    CHECK((rig.at(R::CrtcDoubleBufferControl, c) & (1u << 16)) != 0);
    CHECK((rig.at(R::CrtcBlankControl, c) & (1u << 8)) != 0);
    CHECK_EQ(rig.at(R::CrtcBlankControl, c) & 1, c == 2 ? 1u : 0u);
  }
  // 12.15: HPD1, 3, 5 enabled (DC_HPD_EN bit 28); debounce DP 8 / 0, HDMI and DVI 50 / 10 (connect bits 7:0, disconnect 27:20);
  // interrupts armed with the polarity opposite the sense (not connected: 1) on all three, RX only on the DP pin.
  for (uint32_t pin = 0; pin < 6; ++pin) {
    const bool used = pin == 0 || pin == 2 || pin == 4;
    CHECK(((rig.at(R::DcHpdControl, pin) >> 28) & 1) == used);
    const uint32_t control = rig.at(R::DcHpdIntControl, pin);
    CHECK(((control >> 16) & 1) == used);
    CHECK(((control >> 8) & 1) == used);
    CHECK(((control >> 24) & 1) == (pin == 0));
  }
  CHECK_EQ(rig.at(R::DcHpdToggleFiltCntl, 0), 8);
  CHECK_EQ(rig.at(R::DcHpdToggleFiltCntl, 2), 50 | (10u << 20));
  CHECK_EQ(rig.at(R::DcHpdToggleFiltCntl, 4), 50 | (10u << 20));
  // Nothing scans out yet.
  CHECK_EQ(rig.engine.active_crtcs(), 0);
}

// --- failures of the start

void test_start_failures() {
  {
    Rig rig;   // the BIOS never opened
    CHECK(rig.engine.start() == ES::BiosNotReady);
    CHECK(!rig.engine.started());
  }
  {
    Board b = standard_board();
    b.firmware_info = false;
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::BiosNotReady);   // the display tables need FirmwareInfo first
  }
  {
    Board b = standard_board();
    b.refclk_10khz = 0;
    Rig rig(b);
    CHECK(rig.open());
    rig.gpu.clear_log();
    CHECK(rig.engine.start() == ES::NoFirmwareInfo);
    CHECK(rig.gpu.writes_to(kGatingRecord).empty());
  }
  {
    Board b = standard_board();
    b.object_header = false;
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::NoDisplayPaths);
    CHECK(rig.gpu.writes_to(kGatingRecord).empty());
  }
  {
    Board b = standard_board();
    b.pin_lut = false;   // an HPD record with no GPIO_Pin_LUT
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::NoDisplayPaths);
  }
  {
    // A pin id that is not on DC_GPIO_HPD_A: the connector has no HPD.
    Board b;
    b.paths = {{kDfp1, kConnDp, kUniphyA, 0x4F, 0}};
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    DisplayConnector c;
    CHECK_EQ(rig.engine.connectors(ArrayView<DisplayConnector>(&c, 1)), 1);
    CHECK(!c.has_hpd);
    CHECK_EQ(rig.engine.report().hpd_pins, 0);
    bool connected = true;
    CHECK(rig.engine.connected(0, &connected) == ES::BadArgument);
  }
  {
    Board b;
    // 17 distinct DP, HDMI and DVI-D connector objects (enum ids 1 to 7 of each).
    const uint16_t ids[3] = {0x3013, 0x300C, 0x3003};
    for (uint32_t i = 0; i < 17; ++i) b.paths.push_back({kDfp1, static_cast<uint16_t>(ids[i / 7] + ((i % 7 + 1) << 8)), kUniphyA, 0, 0});
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::TooManyConnectors);
    CHECK(!rig.engine.started());
  }
  {
    Board b = standard_board();
    b.failing_gating = true;
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Failed);
    CHECK(rig.gpu.writes_to(kTransmitterRecord).empty());
  }
  {
    Board b = standard_board();
    b.failing_transmitter = true;
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Failed);
    // HPD was not set up.
    CHECK_EQ((rig.at(R::DcHpdControl, 0) >> 28) & 1, 0);
  }
  {
    // A running CRTC that never reports blank.
    Rig rig;
    CHECK(rig.open());
    rig.set(R::CrtcControl, 1, 1u << 16);
    rig.dce.blank_stuck = true;
    CHECK(rig.engine.start() == ES::Timeout);
    CHECK(!rig.engine.started());
  }
  {
    // Out of memory for the path table.
    Rig rig;
    CHECK(rig.open());
    rig.allocator.fail_at = 0;
    CHECK(rig.engine.start() == ES::OutOfMemory);
    rig.allocator.fail_at = -1;
    CHECK(rig.engine.start() == ES::Done);
  }
}

// Every single-bit flip of the display object table (and of the pin table after it): start() returns a status, never reads outside the
// image (ASan), and whatever it accepts has transmitters A..G, pins 0..5 and at most kMaxDisplayConnectors connectors.
void test_bit_flips() {
  uint32_t at = 0, bytes = 0;
  const std::vector<uint8_t> base = board_bios(standard_board(), &at, &bytes);
  CHECK(at != 0 && bytes > 0x40);
  // The header and path area, the encoder and connector tables and the records (the rest of the 0x800 bytes is zero padding).
  const uint32_t ranges[][2] = {{0, 0x60}, {0x200, 0x220}, {0x300, 0x330}, {0x500, 0x520}};
  uint32_t accepted = 0, runs = 0;
  for (const auto& range : ranges) {
    for (uint32_t offset = range[0]; offset < range[1] && offset < bytes; ++offset) {
      for (uint32_t bit = 0; bit < 8; ++bit) {
        Rig rig;
        rig.image = base;
        rig.image[at + offset] ^= static_cast<uint8_t>(1u << bit);
        if (!rig.open()) continue;
        ++runs;
        const ES status = rig.engine.start();
        if (status != ES::Done) continue;
        ++accepted;
        DisplayConnector list[kMaxDisplayConnectors];
        const uint32_t count = rig.engine.connectors(ArrayView<DisplayConnector>(list, kMaxDisplayConnectors));
        CHECK(count <= kMaxDisplayConnectors);
        for (uint32_t i = 0; i < count && i < kMaxDisplayConnectors; ++i) {
          CHECK(list[i].uniphy);
          CHECK(list[i].transmitter.transmitter < 7);
          CHECK(!list[i].has_hpd || list[i].hpd < 6);
        }
      }
    }
  }
  CHECK(runs > 500);
  CHECK(accepted > 0);
  // Every truncation of the image inside the object table: the image is refused or start() fails cleanly.
  for (uint32_t n = at; n < at + 0x60; n += 3) {
    Rig rig;
    rig.image.assign(base.begin(), base.begin() + n);
    if (!rig.open()) continue;
    (void)rig.engine.start();
  }
}

// --- HPD

void test_hotplug() {
  Rig rig;
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  bool connected = true;
  CHECK(rig.engine.connected(0, &connected) == ES::Done);
  CHECK(!connected);
  // A monitor on HDMI (HPD3): debounced sense (bit 4) set, the interrupt fires.
  rig.set(R::DcHpdIntStatus, 2, (1u << 4) | (1u << 1) | 1u);
  CHECK(rig.engine.connected(1, &connected) == ES::Done);
  CHECK(connected);
  rig.gpu.clear_log();
  CHECK(rig.engine.handle_hotplug(2, &connected) == ES::Done);
  CHECK(connected);
  // Acknowledged (bit 0), then re-armed on the opposite of the sense (polarity 0), still enabled.
  const std::vector<uint32_t> w = rig.writes(R::DcHpdIntControl, 2);
  bool acked = false;
  for (const uint32_t v : w) acked |= (v & 1u) != 0;
  CHECK(acked);
  CHECK_EQ((rig.at(R::DcHpdIntControl, 2) >> 8) & 1, 0);
  CHECK_EQ((rig.at(R::DcHpdIntControl, 2) >> 16) & 1, 1);
  // Unplugged again: polarity back to 1.
  rig.set(R::DcHpdIntStatus, 2, 0);
  CHECK(rig.engine.handle_hotplug(2, &connected) == ES::Done);
  CHECK(!connected);
  CHECK_EQ((rig.at(R::DcHpdIntControl, 2) >> 8) & 1, 1);
  // Through the decoded interrupt.
  rig.set(R::DcHpdIntStatus, 0, 1u << 4);
  DisplayInterrupt hotplug{DisplayInterruptKind::Hotplug, 0};
  CHECK(rig.engine.handle_interrupt(hotplug, &connected) == ES::Done);
  CHECK(connected);
  // DP short pulse on HPD1: the RX acknowledge (bit 20).
  rig.gpu.clear_log();
  CHECK(rig.engine.handle_interrupt(DisplayInterrupt{DisplayInterruptKind::HpdRx, 0}, &connected) == ES::Done);
  bool rx_acked = false;
  for (const uint32_t v : rig.writes(R::DcHpdIntControl, 0)) rx_acked |= (v & (1u << 20)) != 0;
  CHECK(rx_acked);
  // RX on the HDMI pin, a pin no connector uses, a pin beyond HPD6, a CRTC interrupt: refused, nothing written.
  rig.gpu.clear_log();
  CHECK(rig.engine.handle_hpd_rx(2) == ES::BadArgument);
  CHECK(rig.engine.handle_hotplug(1, &connected) == ES::BadArgument);
  CHECK(rig.engine.handle_hotplug(6, &connected) == ES::BadArgument);
  CHECK(rig.engine.handle_hpd_rx(9) == ES::BadArgument);
  CHECK(rig.engine.handle_interrupt(DisplayInterrupt{DisplayInterruptKind::VUpdate, 0}, &connected) == ES::BadArgument);
  CHECK(rig.engine.handle_interrupt(DisplayInterrupt{DisplayInterruptKind::PageFlip, 1}, &connected) == ES::BadArgument);
  CHECK(rig.engine.connected(3, &connected) == ES::BadArgument);
  CHECK(rig.gpu.writes().empty());
}

// --- a laptop panel with the DMCU

void test_panel() {
  Board b;
  b.paths = {{kLcd1, kConnEdp, kUniphyA, kHpdGpio[0], 0x90}, {kDfp1, kConnHdmi, kUniphyD, kHpdGpio[1], 0x91}};
  {
    // No DMCU firmware (state 0): the panel's backlight is set up, no ABM.
    Rig rig(b, Chip::Carrizo);
    CHECK(rig.open());
    rig.gpu.clear_log();
    CHECK(rig.engine.start() == ES::Done);
    const DisplayEngineReport r = rig.engine.report();
    CHECK_EQ(r.panels, 1);
    CHECK(!r.dmcu_running);
    CHECK(rig.writes(R::DcAbm1HgSampleRate).empty());
    // The VBIOS left the PWM unset: the defaults of 12.10.2.
    CHECK_EQ(rig.at(R::BlPwmCntl), 0x8000FA00u);
    DisplayConnector list[2];
    CHECK_EQ(rig.engine.connectors(ArrayView<DisplayConnector>(list, 2)), 2);
    CHECK(list[0].panel);
    // eDP: the pin enabled but its filter left alone and no connect interrupt; DP-mode RX armed. HDMI: armed.
    CHECK_EQ((rig.at(R::DcHpdControl, 0) >> 28) & 1, 1);
    CHECK(rig.writes(R::DcHpdToggleFiltCntl, 0).empty());
    CHECK_EQ((rig.at(R::DcHpdIntControl, 0) >> 16) & 1, 0);
    CHECK_EQ((rig.at(R::DcHpdIntControl, 0) >> 24) & 1, 1);
    CHECK_EQ((rig.at(R::DcHpdIntControl, 1) >> 16) & 1, 1);
    bool connected = false;
    CHECK(rig.engine.handle_hotplug(0, &connected) == ES::BadArgument);   // a panel's pin is not armed for plugs
  }
  {
    // The VBIOS's DMCU firmware is running (state 2): ABM initialised at the PWM's level.
    Rig rig(b, Chip::Carrizo);
    CHECK(rig.open());
    rig.set(R::DcDmcuScratch, 0, 2);
    rig.set(R::BlPwmCntl, 0, 0x80008000u);   // the VBIOS set the PWM (duty 0x8000)
    CHECK(rig.engine.start() == ES::Done);
    CHECK(rig.engine.report().dmcu_running);
    const std::vector<uint32_t> hg = rig.writes(R::DcAbm1HgSampleRate);
    CHECK_EQ(hg.size(), 2);
    if (hg.size() == 2) {
      CHECK_EQ(hg[0], 0x103);
      CHECK_EQ(hg[1], 0x101);
    }
  }
  {
    // Two panels share DCE's one power sequencer: refused.
    Board two;
    two.paths = {{kLcd1, kConnEdp, kUniphyA, kHpdGpio[0], 0}, {kDfp1, kConnLvds, kUniphyD, 0, 0}};
    Rig rig(two, Chip::Carrizo);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::NotSupported);
  }
}

// --- scan-out

disp::AmdDceTiming cea_1080p() {
  disp::AmdDceTiming t;
  t.h_total = 2200;
  t.h_active = 1920;
  t.h_front_porch = 88;
  t.h_sync_width = 44;
  t.v_total = 1125;
  t.v_active = 1080;
  t.v_front_porch = 4;
  t.v_sync_width = 5;
  return t;
}

disp::AmdDceSurface surface_1080p(uint64_t address) {
  disp::AmdDceSurface s;
  s.format = disp::AmdDceGrphFormat::Argb8888;
  s.width = 1920;
  s.height = 1080;
  s.pitch_pixels = 1920;
  s.address = address;
  return s;
}

void test_scanout() {
  Rig rig;
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  rig.gpu.clear_log();
  CHECK(rig.engine.program_scanout(1, cea_1080p(), surface_1080p(0xF400100000ull)) == ES::Done);
  CHECK_EQ(rig.engine.active_crtcs(), 1u << 1);
  // SetCRTC_UsingDTDTiming: usH_Size 1920, blanking 280, usV_Size 1080, blanking 45, sync offsets 88 / 4, ucCRTC 1.
  CHECK_EQ(rig.gpu.peek(kDtdRecord) & 0xFFFF, 1920);
  CHECK_EQ(rig.gpu.peek(kDtdRecord) >> 16, 280);
  CHECK_EQ(rig.gpu.peek(kDtdRecord + 1) & 0xFFFF, 1080);
  CHECK_EQ(rig.gpu.peek(kDtdRecord + 2) & 0xFFFF, 88);
  CHECK_EQ(rig.byte(kDtdRecord, 0x14), 1);
  // EnableCRTC (crtc 1, enable) after the surface: GRPH_ENABLE set, the primary address written.
  CHECK_EQ(rig.gpu.writes_to(kCrtcRecord).size(), 1);
  CHECK_EQ(rig.gpu.peek(kCrtcRecord) & 0xFFFF, 0x0101);
  CHECK_EQ(rig.at(R::GrphEnable, 1) & 1, 1);
  CHECK_EQ(rig.at(R::GrphPrimarySurfaceAddress, 1) & ~0xFFu, 0x00100000u);
  // A flip to another buffer and its pending state.
  CHECK(rig.engine.flip(1, 0xF400900000ull, false) == ES::Done);
  CHECK_EQ(rig.at(R::GrphPrimarySurfaceAddress, 1) & ~0xFFu, 0x00900000u);
  bool pending = true;
  rig.set(R::GrphUpdate, 1, 1u << 2);
  CHECK(rig.engine.flip_pending(1, &pending) == ES::Done);
  CHECK(pending);
  rig.set(R::GrphUpdate, 1, 0);
  CHECK(rig.engine.flip_pending(1, &pending) == ES::Done);
  CHECK(!pending);
  // Refusals: a CRTC beyond the table, a flip on a CRTC that is not scanning out, an unaligned address, a bad timing.
  CHECK(rig.engine.program_scanout(6, cea_1080p(), surface_1080p(0)) == ES::BadArgument);
  CHECK(rig.engine.flip(0, 0x100000, false) == ES::BadArgument);
  CHECK(rig.engine.flip(1, 0xF400900010ull, false) == ES::BadArgument);
  CHECK(rig.engine.flip_pending(7, &pending) == ES::BadArgument);
  disp::AmdDceTiming bad = cea_1080p();
  bad.h_active = 2300;   // beyond the total
  rig.gpu.clear_log();
  CHECK(rig.engine.program_scanout(2, bad, surface_1080p(0x100000)) == ES::BadArgument);
  CHECK_EQ(rig.engine.active_crtcs(), 1u << 1);
  // Disabled: the surface off, then EnableCRTC (crtc 1, disable).
  rig.gpu.clear_log();
  CHECK(rig.engine.disable_scanout(1) == ES::Done);
  CHECK_EQ(rig.at(R::GrphEnable, 1) & 1, 0);
  CHECK_EQ(rig.gpu.peek(kCrtcRecord) & 0xFFFF, 0x0001);
  CHECK_EQ(rig.engine.active_crtcs(), 0);
  CHECK(rig.engine.disable_scanout(9) == ES::BadArgument);
}

void test_scanout_failure() {
  Board b = standard_board();
  b.failing_crtc = true;
  Rig rig(b);
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  // EnableCRTC fails: the surface is turned off again and the CRTC is not counted.
  CHECK(rig.engine.program_scanout(0, cea_1080p(), surface_1080p(0x200000)) == ES::Failed);
  CHECK_EQ(rig.at(R::GrphEnable, 0) & 1, 0);
  CHECK_EQ(rig.engine.active_crtcs(), 0);
}

// --- stop, restart

void test_stop_restart() {
  Rig rig;
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  CHECK(rig.engine.program_scanout(0, cea_1080p(), surface_1080p(0x200000)) == ES::Done);
  CHECK(rig.engine.program_scanout(3, cea_1080p(), surface_1080p(0x800000)) == ES::Done);
  rig.gpu.clear_log();
  rig.engine.stop();
  CHECK(!rig.engine.started());
  CHECK_EQ(rig.engine.active_crtcs(), 0);
  // Both CRTCs disabled through EnableCRTC (0 then 3), their surfaces off; every HPD interrupt and pin off.
  const std::vector<uint32_t> crtc = rig.gpu.writes_to(kCrtcRecord);
  CHECK_EQ(crtc.size(), 2);
  if (crtc.size() == 2) {
    CHECK_EQ(crtc[0] & 0xFFFF, 0x0000);
    CHECK_EQ(crtc[1] & 0xFFFF, 0x0003);
  }
  CHECK_EQ(rig.at(R::GrphEnable, 0) & 1, 0);
  CHECK_EQ(rig.at(R::GrphEnable, 3) & 1, 0);
  for (uint32_t pin = 0; pin < 6; ++pin) {
    CHECK_EQ((rig.at(R::DcHpdControl, pin) >> 28) & 1, 0);
    CHECK_EQ((rig.at(R::DcHpdIntControl, pin) >> 16) & 1, 0);
    CHECK_EQ((rig.at(R::DcHpdIntControl, pin) >> 24) & 1, 0);
  }
  rig.engine.stop();   // idempotent
  bool connected = false;
  CHECK(rig.engine.connected(0, &connected) == ES::NotStarted);
  // Resume: the whole sequence again.
  rig.gpu.clear_log();
  CHECK(rig.engine.start() == ES::Done);
  CHECK_EQ(rig.gpu.writes_to(kGatingRecord).size(), 7);
  CHECK_EQ(rig.engine.report().connectors, 3);
  CHECK_EQ((rig.at(R::DcHpdControl, 0) >> 28) & 1, 1);
  // A start while running restarts (the scan-out is turned off first).
  CHECK(rig.engine.program_scanout(0, cea_1080p(), surface_1080p(0x200000)) == ES::Done);
  CHECK(rig.engine.start() == ES::Done);
  CHECK_EQ(rig.engine.active_crtcs(), 0);
}

// --- threads

void test_threads() {
  Rig rig;
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (uint32_t n = 0; n < 4; ++n) {
    threads.emplace_back([&rig, &failures, n] {
      for (uint32_t i = 0; i < 100; ++i) {
        bool connected = false;
        if (n < 2) {
          failures += rig.engine.handle_hotplug(n == 0 ? 0 : 2, &connected) != ES::Done;
          failures += rig.engine.connected(n, &connected) != ES::Done;
          failures += rig.engine.handle_hpd_rx(0) != ES::Done;
        } else {
          const uint32_t crtc = n;   // CRTCs 2 and 3
          failures += rig.engine.program_scanout(crtc, cea_1080p(), surface_1080p(0x100000 * (i + 1))) != ES::Done;
          failures += rig.engine.flip(crtc, 0x100000 * (i + 2), (i & 1) != 0) != ES::Done;
          failures += rig.engine.disable_scanout(crtc) != ES::Done;
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(rig.engine.active_crtcs(), 0);
}


// 12.15 on connect: the EDID and the DPCD of each connector, through the sink model and through the board's VBIOS tables.
void test_edid() {
  using Reply = fakepolaris::FakeAmdPolarisSink::Reply;
  {
    Rig rig;
    fakepolaris::FakeAmdPolarisSink sink;
    sink.edid = fakepolaris::make_edid(1, 4);
    rig.engine.set_channel_tables(&sink);
    ByteBuffer out(rig.allocator);
    CHECK(rig.engine.read_edid(0, &out) == ES::NotStarted);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    // DP (connector 0): I2C over AUX on line 0x90, HPD1.
    CHECK(rig.engine.read_edid(0, &out) == ES::Done);
    CHECK_EQ(out.size(), 256);
    for (uint32_t i = 0; i < 256; ++i) CHECK_EQ(out.view()[i], sink.edid[i]);
    for (const auto& t : sink.log()) {
      CHECK_EQ(t.channel, 0x90);
      CHECK_EQ(t.hpd, 0);
    }
    CHECK(sink.i2c_log().empty());
    // HDMI (1) and DVI (2): the hardware I2C table on their DDC lines.
    sink.reset_logs();
    CHECK(rig.engine.read_edid(1, &out) == ES::Done);
    CHECK_EQ(out.size(), 256);
    CHECK(rig.engine.read_edid(2, &out) == ES::Done);
    CHECK(sink.log().empty());
    const auto i2c = sink.i2c_log();
    CHECK(!i2c.empty());
    CHECK_EQ(i2c.front().line, 0x91);
    CHECK_EQ(i2c.back().line, 0x92);
    CHECK(rig.engine.aux_failure() == AuxFailure::None);
    // A connector that does not exist.
    CHECK(rig.engine.read_edid(3, &out) == ES::BadArgument);

    // DPCD: the receiver capabilities of the DP sink; none on HDMI.
    for (uint32_t i = 0; i < 16; ++i) sink.dpcd[i] = static_cast<uint8_t>(0x10 + i);
    uint8_t caps[16] = {};
    CHECK(rig.engine.read_dpcd(0, 0x000, ByteView(caps, 16)) == ES::Done);
    CHECK_EQ(caps[1], 0x11);
    CHECK(rig.engine.read_dpcd(1, 0x000, ByteView(caps, 16)) == ES::BadArgument);
    CHECK(rig.engine.read_dpcd(0, 0x000, ByteView()) == ES::BadArgument);
    const uint8_t d0 = 1;
    CHECK(rig.engine.write_dpcd(0, 0x600, ConstByteView(&d0, 1)) == ES::Done);
    CHECK_EQ(sink.dpcd[0x600], 1);
    CHECK(rig.engine.write_dpcd(0, 0x600, ConstByteView()) == ES::BadArgument);
    CHECK(rig.engine.read_dpcd(0, 0xFFFFF, ByteView(caps, 2)) == ES::BadArgument);
    // A sink that NACKs: Failed, and why.
    sink.always(0x90, Reply::Nack);
    CHECK(rig.engine.read_dpcd(0, 0x000, ByteView(caps, 1)) == ES::Failed);
    CHECK(rig.engine.aux_failure() == AuxFailure::Nack);
    CHECK(rig.engine.read_edid(0, &out) == ES::Failed);
    CHECK(rig.engine.aux_failure() == AuxFailure::Nack);
    sink.clear(0x90);
    // A dead DDC line.
    sink.i2c_error = amd_atom::AtomError::I2cFailed;
    CHECK(rig.engine.read_edid(1, &out) == ES::Failed);
    sink.i2c_error = amd_atom::AtomError::None;
    // After stop: not started.
    rig.engine.stop();
    CHECK(rig.engine.read_edid(0, &out) == ES::NotStarted);
  }
  {
    // No DDC record, and a line the hardware I2C engine cannot drive (bit 7 clear) on HDMI; a DP connector on such a line still works.
    Board b;
    b.paths = {{kDfp1, kConnHdmi, kUniphyA, kHpdGpio[0], 0}, {kDfp2, kConnHdmi, kUniphyD, kHpdGpio[2], 0x12},
               {kDfp3, kConnDp, kUniphyE, kHpdGpio[4], 0x13}};
    Rig rig(b);
    fakepolaris::FakeAmdPolarisSink sink;
    rig.engine.set_channel_tables(&sink);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    ByteBuffer out(rig.allocator);
    CHECK(rig.engine.read_edid(0, &out) == ES::NotSupported);
    CHECK(rig.engine.read_edid(1, &out) == ES::NotSupported);
    CHECK(rig.engine.read_edid(2, &out) == ES::Done);
    CHECK_EQ(sink.log().front().channel, 0x13);
    CHECK_EQ(sink.log().front().hpd, 4);
  }
  {
    // Through the board's own VBIOS tables: the parameters each table is called with (AtomBios.md 12.6, 12.7).
    Rig rig;
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    ByteBuffer out(rig.allocator);
    // HDMI: the last run is the 128-byte read of block 0 (scratch zeros never check, so all four tries run).
    CHECK(rig.engine.read_edid(1, &out) == ES::Failed);
    CHECK_EQ(rig.byte(kI2cRecord, 0), amd_atom::kHwI2cSpeedKhz);
    CHECK_EQ(rig.byte(kI2cRecord, 4), 0);      // ucFlag: HW_I2C_READ
    CHECK_EQ(rig.byte(kI2cRecord, 5), 128);    // ucTransBytes
    CHECK_EQ(rig.byte(kI2cRecord, 6), 0xA0);   // 0x50 << 1
    CHECK_EQ(rig.byte(kI2cRecord, 7), 0x91);   // ucLineNumber
    // DP: the table ACKs a read with no data: a short reply. The last run is the stop on line 0x90 with HPD1 (0).
    CHECK(rig.engine.read_edid(0, &out) == ES::Failed);
    CHECK(rig.engine.aux_failure() == AuxFailure::ShortReply);
    CHECK_EQ(rig.byte(kAuxRecord, 0), amd_atom::kAuxRequestOffset);   // lpAuxRequest
    CHECK_EQ(rig.byte(kAuxRecord, 2), amd_atom::kAuxReplyOffset);     // lpDataOut
    CHECK_EQ(rig.byte(kAuxRecord, 4), 0x90);                          // ucChannelID
    CHECK_EQ(rig.byte(kAuxRecord, 7), 0);                             // ucHPD_ID
    // A native write through the table: an ACK with no M byte takes everything.
    const uint8_t d0 = 1;
    CHECK(rig.engine.write_dpcd(0, 0x600, ConstByteView(&d0, 1)) == ES::Done);
  }
}

// EDID reads on two connectors while hot-plug interrupts are handled on others.
void test_edid_threads() {
  Rig rig;
  fakepolaris::FakeAmdPolarisSink sink;
  sink.edid = fakepolaris::make_edid(2, 6);
  rig.engine.set_channel_tables(&sink);
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (uint32_t n = 0; n < 4; ++n) {
    threads.emplace_back([&rig, &failures, &sink, n] {
      for (uint32_t i = 0; i < 25; ++i) {
        if (n < 3) {
          ByteBuffer out(rig.allocator);
          // Two threads on the DP connector (serialised by its channel lock), one on HDMI (blocks 0 and 1 only).
          const uint32_t connector = n == 2 ? 1 : 0;
          failures += rig.engine.read_edid(connector, &out) != ES::Done;
          failures += out.size() != (connector == 0 ? 384u : 256u);
          for (uint32_t b = 128; b < out.size(); ++b) failures += out.view()[b] != sink.edid[b];
        } else {
          bool connected = false;
          failures += rig.engine.handle_hotplug(4, &connected) != ES::Done;
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(failures.load(), 0);
}

}  // namespace

int main() {
  test_helpers();
  test_no_display();
  test_start_chips();
  test_start_polaris();
  test_start_failures();
  test_bit_flips();
  test_hotplug();
  test_panel();
  test_scanout();
  test_scanout_failure();
  test_stop_restart();
  test_threads();
  test_edid();
  test_edid_threads();
  if (g_failed != 0) {
    printf("AmdPolarisDisplayEngineTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisDisplayEngineTest: all passed\n");
  return 0;
}
