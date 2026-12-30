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

// Host test of the GFX9 full resets (AmdGfx9Reset, docs/Hardware/AMD/Vega.md 15.6; AmdgpuCore.md 15.3 / 15.4; FirmwarePspSmu.md 15.9;
// AtomBios.md 5.1 / 7.6):
//   - the PCI configuration snapshot against a configuration-space model with read-only identification and class dwords, a
//     write-one-to-clear status half, BARs that a reset clears and a Resizable BAR capability whose size a reset puts back to its
//     default: the restore order (BAR size before the BARs, header dwords 15 to 1, only what differs), the status bits left alone, the
//     read-back check, a device that is gone, a BAR that does not take its value, a corrupt capability list;
//   - the ATOM host's configuration accesses (byte, word, dword, the command byte that must not clear the status bits, refusals);
//   - mode 1 in AmdgpuCore's order with the PSP message, every failure on the way (no configuration space, refused message, a device
//     that never comes back, the restore after a refused message), and the engine-hung flag set before and cleared after;
//   - mode 2 with the SMU message (no configuration access), refused and lost device;
//   - the POST after a reset with a synthetic atomfirmware image whose ASIC_Init 2.1 records its parameters: the boot clocks with
//     memflag 0, BIOS_SCRATCH_7 bit 9 set, the hung flag cleared; an image without ASIC_Init, an ASIC_Init 1.1, no firmware_info, and
//     every allocation of the run failing.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Reset.hpp"

using namespace hardware;
using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScratch = 0x5C9;                  // BIOS_SCRATCH_0 of the image below (dword index)
constexpr uint32_t kScratch3 = kScratch + 3;
constexpr uint32_t kScratch7 = kScratch + 7;
constexpr uint32_t kEngineHung = 0x20000000u;         // ATOM_S3_ASIC_GUI_ENGINE_HUNG
constexpr uint32_t kPosted = 1u << 9;                 // BIOS_SCRATCH_7 bit 9
constexpr uint16_t kRebar = 0x100;                    // the Resizable BAR capability of the model
constexpr uint16_t kRebarControl = kRebar + 8;

std::vector<std::string>* g_events = nullptr;
void event(const std::string& e) {
  if (g_events) g_events->push_back(e);
}

// A type-0 configuration space: dword 0 and 2 read-only, the status half of dword 1 write-one-to-clear, BAR 0 a 64-bit memory BAR
// whose size the Resizable BAR control sets (bits 13:8, log2 MiB), BAR 2 / BAR 5 32-bit memory BARs.
class ConfigSpace final : public IPciBus {
 public:
  ConfigSpace() { power_on(); }
  void power_on() {
    for (uint32_t& d : dw) d = 0;
    dw[0] = 0x687F1002;                // Vega 10
    dw[1] = 0x00100000;                // status: capabilities list
    dw[2] = 0x030000C1;
    dw[3] = 0x00800010;
    dw[15] = 0x000001FF;
    if (rebar) {
      dw[kRebar / 4] = 0x00010015;     // ID 0x15, version 1, next 0
      dw[kRebar / 4 + 1] = 0x0000FFF0;
      dw[kRebarControl / 4] = (1u << 5) | (8u << 8);   // one resizable BAR (BAR 0), 256 MiB after power-on
    }
  }
  const char* name() const override { return "config space"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, PciDeviceInfo*) const override { return false; }
  uint32_t read32(PciAddress, uint16_t offset) const override {
    ++reads;
    if (gone || offset >= 4096 || (offset & 3)) return 0xFFFFFFFFu;
    return dw[offset / 4];
  }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
    if (gone || offset >= 4096 || (offset & 3)) return;
    writes.push_back({offset, value});
    event("cfg " + std::to_string(offset));
    const uint32_t i = offset / 4;
    if (i == 0 || i == 2) return;
    if (i == 1) {
      dw[1] = (dw[1] & ~(value & 0xFFFF0000u)) & 0xFFFF0000u;   // write one to clear
      dw[1] |= value & 0xFFFF;
      return;
    }
    if (i >= 4 && i <= 9 && stuck_bars) return;
    if (offset == kRebarControl) {
      dw[i] = (dw[i] & ~0x3F00u) | (value & 0x3F00u);
      return;
    }
    dw[i] = value;
  }
  uint64_t memory_bar(PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }

  struct Write {
    uint16_t offset;
    uint32_t value;
  };
  mutable uint32_t dw[1024] = {};
  mutable std::vector<Write> writes;
  mutable uint64_t reads = 0;
  bool gone = false, stuck_bars = false, rebar = true;
};

// The configuration a driver leaves: BARs placed, memory and bus mastering on, BAR 0 resized to 16 GiB.
void configure(ConfigSpace& c) {
  c.dw[1] |= 0x0006;
  c.dw[3] = 0x00804010;
  c.dw[4] = 0x0000000C;   // BAR 0: 64-bit prefetchable at 0x40_0000_0000
  c.dw[5] = 0x00000040;
  c.dw[6] = 0xE000000C;   // BAR 2 (doorbells)
  c.dw[7] = 0;
  c.dw[9] = 0xFCB00000;   // BAR 5 (registers)
  c.dw[11] = 0x0B361002;
  c.dw[15] = 0x0000010B;
  if (c.rebar) c.dw[kRebarControl / 4] = (c.dw[kRebarControl / 4] & ~0x3F00u) | (14u << 8);
}

// What a mode-1 reset does to the configuration space: everything back to power-on, a status error latched.
void lose_config(ConfigSpace& c) {
  c.power_on();
  c.dw[1] |= 0x20000000u;   // received master abort, a write-one-to-clear bit
}

class Firmware final : public IResetFirmware {
 public:
  bool psp_mode1_reset() override {
    event("psp mode1");
    ++mode1;
    if (refuse) return false;
    if (config) lose_config(*config);
    if (bar && memsize_dword) bar->poke(4 * uint64_t{memsize_dword}, 0xFFFFFFFFu);   // the memory controller is down for a while
    return true;
  }
  bool smu_mode2_reset() override {
    event("smu mode2");
    ++mode2;
    return !refuse;
  }
  ConfigSpace* config = nullptr;
  drivertest::RegisterModel* bar = nullptr;
  uint32_t memsize_dword = 0;
  bool refuse = false;
  uint32_t mode1 = 0, mode2 = 0;
};

constexpr PciAddress kAddress{3, 0, 0};

void test_snapshot() {
  {
    ConfigSpace c;
    configure(c);
    const std::vector<uint32_t> before(c.dw, c.dw + 1024);
    PciConfigSnapshot s;
    CHECK(!s.saved());
    CHECK(!s.restore(c, kAddress));   // nothing saved
    CHECK(s.save(c, kAddress));
    CHECK(s.saved() && s.rebar_controls() == 1);
    CHECK_EQ(s.header(4), 0x0000000C);
    CHECK_EQ(s.header(16), 0);         // outside the header
    CHECK(c.writes.empty());           // saving writes nothing
    lose_config(c);
    CHECK(s.restore(c, kAddress));
    // Every dword back, the status error still latched (never written as one), the BAR size first.
    for (uint32_t i = 3; i < 16; ++i) CHECK_EQ(c.dw[i], before[i]);
    CHECK_EQ(c.dw[1] & 0xFFFF, before[1] & 0xFFFF);
    CHECK((c.dw[1] & 0x20000000u) != 0);
    CHECK_EQ(c.dw[kRebarControl / 4] & 0x3F00u, 14u << 8);
    CHECK(!c.writes.empty() && c.writes.front().offset == kRebarControl);
    for (const ConfigSpace::Write& w : c.writes) {
      CHECK(w.offset != 0 && w.offset != 8);                    // read-only dwords are not written
      if (w.offset == 4) CHECK((w.value & 0xFFFF0000u) == 0);   // the status half written as 0
    }
    // Header writes go from dword 15 down.
    uint16_t last = 0xFFFF;
    for (size_t i = 1; i < c.writes.size(); ++i) {
      CHECK(c.writes[i].offset < last);
      last = c.writes[i].offset;
    }
    // Restoring again writes nothing: every dword already matches.
    c.writes.clear();
    CHECK(s.restore(c, kAddress));
    CHECK(c.writes.empty());
  }
  {
    // No Resizable BAR capability: the header alone.
    ConfigSpace c;
    c.rebar = false;
    c.power_on();
    configure(c);
    PciConfigSnapshot s;
    CHECK(s.save(c, kAddress) && s.rebar_controls() == 0);
    lose_config(c);
    CHECK(s.restore(c, kAddress));
    CHECK_EQ(c.dw[4], 0x0000000C);
  }
  {
    // A device that is gone: nothing saved; a device that left after the save: not restored.
    ConfigSpace c;
    configure(c);
    PciConfigSnapshot s;
    c.gone = true;
    CHECK(!s.save(c, kAddress) && !s.saved());
    c.gone = false;
    CHECK(s.save(c, kAddress));
    c.gone = true;
    CHECK(!s.restore(c, kAddress));
  }
  {
    // A BAR that does not take its value: the read-back check fails.
    ConfigSpace c;
    configure(c);
    PciConfigSnapshot s;
    CHECK(s.save(c, kAddress));
    lose_config(c);
    c.stuck_bars = true;
    CHECK(!s.restore(c, kAddress));
  }
  {
    // A capability list that loops: the walk stops, the header is still saved.
    ConfigSpace c;
    configure(c);
    c.dw[kRebar / 4] = (0x100u << 20) | 0x0001;   // ID 1 pointing at itself
    PciConfigSnapshot s;
    const uint64_t reads_before = c.reads;
    CHECK(s.save(c, kAddress) && s.rebar_controls() == 0);
    CHECK(c.reads - reads_before <= 16 + 64);
  }
}

void test_atom_host() {
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  amd_core::AmdCoreMmio mmio(gpu.bar, time);
  ConfigSpace c;
  configure(c);
  AmdGfx9AtomHost host(mmio, &c, kAddress);
  uint32_t v = 0;
  CHECK(host.read_config(0, 4, &v) && v == 0x687F1002);
  CHECK(host.read_config(2, 2, &v) && v == 0x687F);
  CHECK(host.read_config(8, 1, &v) && v == 0xC1);
  CHECK(host.read_config(0x0F, 1, &v) && v == 0x00);
  CHECK(!host.read_config(3, 2, &v));     // crosses a dword
  CHECK(!host.read_config(0, 3, &v));
  CHECK(!host.read_config(4096, 1, &v));
  CHECK(!host.write_config(2, 4, 0));
  // A byte write to the command register: the status half written as 0, its latched bit stays.
  c.dw[1] |= 0x20000000u;
  c.writes.clear();
  CHECK(host.write_config(4, 1, 0x07));
  CHECK(c.writes.size() == 1 && c.writes[0].value == 0x00000007);
  CHECK((c.dw[1] & 0x20000000u) != 0 && (c.dw[1] & 0xFF) == 0x07);
  CHECK(host.write_config(0x3D, 1, 0x02));
  CHECK_EQ(c.dw[15], 0x0000020B);
  CHECK(host.write_config(0x2E, 2, 0x1234));
  CHECK_EQ(c.dw[11], 0x12341002);
  CHECK(host.write_config(0x3C, 4, 0x55));
  CHECK_EQ(c.dw[15], 0x55);
  // Registers through the BAR; no PLL or MC.
  host.write_register(0x1234, 0xCAFE);
  CHECK_EQ(gpu.bar.peek(4 * 0x1234), 0xCAFE);
  CHECK_EQ(host.read_register(0x1234), 0xCAFE);
  CHECK(!host.read_pll(0, &v) && !host.write_pll(0, 0) && !host.read_mc(0, &v) && !host.write_mc(0, 0));
  AmdGfx9AtomHost no_bus(mmio, nullptr, kAddress);
  CHECK(!no_bus.read_config(0, 4, &v) && !no_bus.write_config(0, 4, 0));
}

struct ResetRig {
  ResetRig() : mmio(gpu.bar, time), host(mmio, &config, kAddress) {
    configure(config);
    memsize = bases(Chip::kVega10).nbio[2] + 0xC3;
    // RCC_CONFIG_MEMSIZE answers all ones for `down_reads` reads after the reset, then the size again.
    gpu.bar.define(4 * uint64_t{memsize}).on_read([this](uint64_t v) -> uint64_t {
      if (v != 0xFFFFFFFFu) return v;
      if (down_reads > 0 && --down_reads == 0) return 8192;   // the hook's answer becomes the register's value
      return v;
    });
    gpu.bar.poke(4 * uint64_t{memsize}, 8192);
    gpu.bar.define(4 * uint64_t{kScratch3}).on_write([](uint64_t v) { event("scratch3 " + std::to_string(v)); });
    firmware.config = &config;
    firmware.bar = &gpu.bar;
    firmware.memsize_dword = memsize;
    target.mmio = &mmio;
    target.pci = &config;
    target.address = kAddress;
    target.atom = &host;
    target.scratch_base = kScratch;
    target.memsize_dword = memsize;
    g_events = &events;
  }
  ~ResetRig() { g_events = nullptr; }
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  amd_core::AmdCoreMmio mmio;
  ConfigSpace config;
  AmdGfx9AtomHost host;
  Firmware firmware;
  ResetTarget target;
  uint32_t memsize = 0;
  uint32_t down_reads = 50;
  std::vector<std::string> events;
};

size_t index_of(const std::vector<std::string>& events, const std::string& e) {
  for (size_t i = 0; i < events.size(); ++i) {
    if (events[i] == e) return i;
  }
  return events.size();
}

void test_mode1() {
  {
    ResetRig rig;
    rig.gpu.bar.poke(4 * uint64_t{kScratch3}, 0x5);
    CHECK(gfx9_mode1_reset(rig.target, rig.firmware) == ResetStatus::kOk);
    CHECK_EQ(rig.firmware.mode1, 1);
    CHECK_EQ(rig.firmware.mode2, 0);
    // The order of AmdgpuCore.md 15.3: hung flag, bus mastering off (command written without bit 2), the PSP, the restore, the flag.
    const size_t hung = index_of(rig.events, "scratch3 " + std::to_string(0x5 | kEngineHung));
    const size_t master_off = index_of(rig.events, "cfg 4");
    const size_t psp = index_of(rig.events, "psp mode1");
    const size_t restore = index_of(rig.events, "cfg " + std::to_string(kRebarControl));
    const size_t cleared = index_of(rig.events, "scratch3 5");
    CHECK(hung < master_off && master_off < psp && psp < restore && restore < cleared && cleared < rig.events.size());
    CHECK(rig.config.writes.size() > 1 && rig.config.writes[0].offset == 4 && (rig.config.writes[0].value & 0x4) == 0);
    // After: the configuration as the driver left it, bus mastering on again, the flag clear, the memory controller back.
    CHECK_EQ(rig.config.dw[4], 0x0000000C);
    CHECK_EQ(rig.config.dw[9], 0xFCB00000);
    CHECK((rig.config.dw[1] & 0x6) == 0x6);
    CHECK_EQ(rig.config.dw[kRebarControl / 4] & 0x3F00u, 14u << 8);
    CHECK_EQ(rig.gpu.bar.peek(4 * uint64_t{kScratch3}), 0x5);
    CHECK_EQ(rig.down_reads, 0);
  }
  {
    // The PSP refuses: the configuration space is restored anyway, the flag stays set.
    ResetRig rig;
    rig.firmware.refuse = true;
    configure(rig.config);
    CHECK(gfx9_mode1_reset(rig.target, rig.firmware) == ResetStatus::kResetFailed);
    CHECK((rig.config.dw[1] & 0x4) != 0);   // bus mastering back on
    CHECK((rig.gpu.bar.peek(4 * uint64_t{kScratch3}) & kEngineHung) != 0);
  }
  {
    // The memory controller never comes back.
    ResetRig rig;
    rig.down_reads = 0xFFFFFFFFu;
    CHECK(gfx9_mode1_reset(rig.target, rig.firmware, 1000) == ResetStatus::kMemsizeTimeout);
    CHECK((rig.gpu.bar.peek(4 * uint64_t{kScratch3}) & kEngineHung) != 0);
  }
  {
    // The device is not on the bus: nothing sent.
    ResetRig rig;
    rig.config.gone = true;
    CHECK(gfx9_mode1_reset(rig.target, rig.firmware) == ResetStatus::kSaveFailed);
    CHECK_EQ(rig.firmware.mode1, 0);
  }
  {
    // The device does not come back on the bus after the message.
    ResetRig rig;
    rig.config.stuck_bars = true;
    CHECK(gfx9_mode1_reset(rig.target, rig.firmware) == ResetStatus::kRestoreFailed);
  }
  {
    // No VBIOS: no flag written; no bus or MMIO: refused.
    ResetRig rig;
    rig.target.atom = nullptr;
    CHECK(gfx9_mode1_reset(rig.target, rig.firmware) == ResetStatus::kOk);
    CHECK(rig.gpu.bar.writes_to(4 * uint64_t{kScratch3}).empty());
    ResetTarget empty;
    CHECK(gfx9_mode1_reset(empty, rig.firmware) == ResetStatus::kNotSupported);
    CHECK(gfx9_mode2_reset(empty, rig.firmware) == ResetStatus::kNotSupported);
  }
}

void test_mode2() {
  {
    ResetRig rig;
    CHECK(gfx9_mode2_reset(rig.target, rig.firmware) == ResetStatus::kOk);
    CHECK_EQ(rig.firmware.mode2, 1);
    CHECK_EQ(rig.firmware.mode1, 0);
    CHECK(rig.config.writes.empty());   // the configuration space is kept (15.9)
    CHECK(index_of(rig.events, "scratch3 " + std::to_string(kEngineHung)) < index_of(rig.events, "smu mode2"));
    CHECK((rig.gpu.bar.peek(4 * uint64_t{kScratch3}) & kEngineHung) != 0);   // the POST clears it
  }
  {
    ResetRig rig;
    rig.firmware.refuse = true;
    CHECK(gfx9_mode2_reset(rig.target, rig.firmware) == ResetStatus::kResetFailed);
  }
  {
    ResetRig rig;
    rig.gpu.bar.poke(4 * uint64_t{rig.memsize}, 0xFFFFFFFFu);
    rig.down_reads = 0xFFFFFFFFu;
    CHECK(gfx9_mode2_reset(rig.target, rig.firmware) == ResetStatus::kMemsizeTimeout);
  }
}

// --- POST ----------------------------------------------------------------------------------------------------------------------------------

std::vector<uint8_t> words(std::initializer_list<uint32_t> values) {
  std::vector<uint8_t> out;
  for (uint32_t v : values) {
    out.insert(out.end(), {amdatomtest::lo(v), amdatomtest::hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)});
  }
  return out;
}

// firmware_info 3.1: revision, boot sclk, boot mclk, capability, parser entry, BIOS_SCRATCH base, padded to 72 bytes.
std::vector<uint8_t> firmware_info(uint32_t scratch_base) {
  std::vector<uint8_t> body = words({0x00010203, 85200, 94500, 0, 0, scratch_base});
  body.resize(72 - 4, 0);
  return body;
}

// ASIC_Init: REG[0x100] <- PS0 (sclk word), REG[0x101] <- PS1 (mclk word), REG[scratch7] |= 0x200.
std::vector<uint8_t> asic_init_code() {
  using namespace amdatomtest;
  return {kMove + kDReg, attr(kSPs), 0x00, 0x01, 0, kMove + kDReg, attr(kSPs), 0x01, 0x01, 1,
          kOr + kDReg, attr(kSImm, 1, 0), lo(kScratch7), hi(kScratch7), 0x00, 0x02, kEot};
}

struct Image {
  std::vector<uint8_t> bytes;
  amd_atom::AmdAtomImage image;
  bool open(amdatomtest::ImageBuilder& b) {
    bytes = b.build();
    return image.open(ConstByteView(bytes.data(), bytes.size())) == amd_atom::AtomError::None;
  }
};

amdatomtest::ImageBuilder atomfirmware(bool with_firmware_info = true) {
  amdatomtest::ImageBuilder b;
  b.bytes()[amdatomtest::ImageBuilder::kRomHeader + 2] = 2;
  if (with_firmware_info) b.data(amd_atom::data::kFirmwareInfo, firmware_info(kScratch), 3, 1);
  return b;
}

void test_post() {
  {
    ResetRig rig;
    amdgfx9test::TestAllocator allocator;
    amdatomtest::ImageBuilder b = atomfirmware();
    b.command(amd_atom::command::kASIC_Init, asic_init_code(), 0, 72, 2, 1);
    Image img;
    CHECK(img.open(b));
    rig.gpu.bar.poke(4 * uint64_t{kScratch3}, kEngineHung | 0x1);
    amd_atom::AtomPostResult result;
    CHECK(post_after_gfx9_reset(allocator, rig.time, img.image, rig.host, kScratch, &result) == ResetStatus::kOk);
    CHECK(result.posted && result.needed && result.run.ok());
    CHECK_EQ(rig.gpu.bar.peek(4 * 0x100), 85200);                // sclk with the engine-init flag (0) in bits 31:24
    CHECK_EQ(rig.gpu.bar.peek(4 * 0x101), 94500);                // mclk, memflag 0 (VRAM is reinitialised)
    CHECK((rig.gpu.bar.peek(4 * uint64_t{kScratch7}) & kPosted) != 0);
    CHECK_EQ(rig.gpu.bar.peek(4 * uint64_t{kScratch3}), 0x1);    // the hung flag cleared
    // Every allocation of the run failing: no interpreter, nothing written.
    for (int64_t fail = 0; fail < 3; ++fail) {
      amdgfx9test::TestAllocator failing;
      failing.fail_at = fail;
      rig.gpu.bar.clear_log();
      const ResetStatus status = post_after_gfx9_reset(failing, rig.time, img.image, rig.host, kScratch, &result);
      if (status != ResetStatus::kOk) {
        CHECK(status == ResetStatus::kPostFailed && !result.posted);
        CHECK(rig.gpu.bar.writes_to(4 * 0x100).empty());
      }
    }
    amdgfx9test::TestAllocator none;
    none.fail_at = 0;
    CHECK(post_after_gfx9_reset(none, rig.time, img.image, rig.host, kScratch, &result) == ResetStatus::kPostFailed);
    CHECK(result.error == amd_atom::AtomError::OutOfMemory);
  }
  {
    // No ASIC_Init, an ASIC_Init 1.1 (the legacy form, refused for an atomfirmware POST), no firmware_info: nothing runs.
    for (int c = 0; c < 3; ++c) {
      ResetRig rig;
      amdgfx9test::TestAllocator allocator;
      amdatomtest::ImageBuilder b = atomfirmware(c != 2);
      if (c == 1) b.command(amd_atom::command::kASIC_Init, asic_init_code(), 0, 72, 1, 1);
      if (c == 2) b.command(amd_atom::command::kASIC_Init, asic_init_code(), 0, 72, 2, 1);
      Image img;
      CHECK(img.open(b));
      rig.gpu.bar.poke(4 * uint64_t{kScratch3}, kEngineHung);
      amd_atom::AtomPostResult result;
      CHECK(post_after_gfx9_reset(allocator, rig.time, img.image, rig.host, kScratch, &result) == ResetStatus::kPostFailed);
      CHECK(!result.posted && result.error != amd_atom::AtomError::None);
      CHECK(rig.gpu.bar.writes_to(4 * 0x100).empty());
      CHECK_EQ(rig.gpu.bar.peek(4 * uint64_t{kScratch3}), kEngineHung);   // still marked hung
    }
  }
}

void test_names() {
  for (uint32_t s = 0; s <= static_cast<uint32_t>(ResetStatus::kResumeFailed); ++s) {
    CHECK(std::string(reset_status_name(static_cast<ResetStatus>(s))) != "unknown");
  }
  CHECK(std::string(reset_method_name(ResetMethod::kMode1)) == "mode 1");
  CHECK(std::string(reset_method_name(ResetMethod::kBaco)) == "BACO");
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_names();
  test_snapshot();
  test_atom_host();
  test_mode1();
  test_mode2();
  test_post();
  if (g_failed) {
    printf("AmdGfx9ResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9ResetTest: all passed\n");
  return 0;
}
