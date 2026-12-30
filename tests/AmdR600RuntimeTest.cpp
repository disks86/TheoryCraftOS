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

// The running GPU behind the driver instance (R600R700/AmdR600Runtime; docs/Hardware/AMD/R600R700.md 7.1, 7.2, 13, 15.4, 15.7, 17) on
// the made-up board (tests/FakeAmdR600Board.hpp) and UVD block (tests/FakeAmdR600Uvd.hpp):
// - start without a BIOS on R6xx and R7xx: the sequence driver accelerated, UVD running, the codec offered, the gate open, the section
//   17 state answering; the power manager's state for the chip's default method without a table;
// - the gate around suspend, resume and recovery: closed while the block stops (a stream check answers "not running", a client close
//   "not started"), the sessions forgotten, the codec withdrawn while UVD is off and offered again after resume;
// - the UVD idle check through poll(): the decode clocks raised by a check and dropped after a second without UVD work;
// - with an ATOM BIOS: the FirmwareInfo facts, the PowerPlay table parsed for the power manager (and its R7xx SMC precondition), an
//   unposted card posted through ASIC_Init on the interpreter; an unposted card without a BIOS fails with nothing left;
// - chips without UVD or without its file; missing inputs; allocation failure at every index with nothing leaked;
// - the PCI side: the configuration-space writes of the reset, bus mastering, and the upstream port's 5 GT/s support read from the
//   bridge's Link Capabilities (2).
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "FakeAmdR600Bios.hpp"
#include "FakeAmdR600Board.hpp"
#include "FakeAmdR600PowerPlay.hpp"
#include "FakeAmdR600Uvd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Atom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Runtime.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
using namespace amd_r600_test;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR600Chip r600() { return AmdR600Chip::for_tests(Family::R600, 0x9400); }
AmdR600Chip rv670() { return AmdR600Chip::for_tests(Family::RV670, 0x9501); }
AmdR600Chip rv770() { return AmdR600Chip::for_tests(Family::RV770, 0x9440); }
AmdR600Chip rv730() { return AmdR600Chip::for_tests(Family::RV730, 0x9490); }

class FakeUvdClocks final : public IAmdR600UvdClocks {
 public:
  bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override {
    std::lock_guard<std::mutex> guard(mutex);
    calls.push_back({vclk, dclk});
    return true;
  }
  std::pair<uint32_t, uint32_t> last() {
    std::lock_guard<std::mutex> guard(mutex);
    return calls.empty() ? std::pair<uint32_t, uint32_t>{0, 0} : calls.back();
  }
  std::vector<std::pair<uint32_t, uint32_t>> calls;
  std::mutex mutex;
};

class NoBuffers final : public IAmdR600UvdCsBuffers {
 public:
  bool buffer(uint32_t, AmdR600UvdCsBuffer*) override { return false; }
  bool read(uint32_t, uint64_t, ByteView) override { return false; }
};

struct Rig {
  explicit Rig(const AmdR600Chip& c, bool posted = true, bool uvd_file = true)
      : b(c, posted), model(b.bar, c.radeon().at_least(Family::RV730)) {
    model.resolve = [this](uint64_t a, uint64_t n) { return b.resolve(a, n); };
    model.on_trap = [this] { if (b.asic) (void)b.asic->service(); };
    if (uvd_file && c.firmware_names().uvd) {
      std::vector<uint8_t> image(0x3000);
      for (size_t i = 0; i < image.size(); ++i) image[i] = static_cast<uint8_t>(i * 29 + 3);
      b.files.push_back({c.firmware_names().uvd, image});
      b.refresh_source();
    }
  }
  AmdR600RuntimeInputs inputs() {
    AmdR600RuntimeInputs in;
    in.mmio = &b.mmio;
    in.allocator = &b.arena;
    in.time = &b.time;
    in.vram = &b.vram;
    in.visible_bytes = FakeAmdR600Board::kVramBytes;
    in.firmware = &b.source;
    in.uvd_clocks = &clocks;
    in.gtt_bytes = 64ull << 20;
    return in;
  }
  AmdR600RuntimeStatus start(const AmdR600RuntimeInputs& in) {
    const AmdR600RuntimeStatus status = runtime.start(in);
    b.asic = runtime.asic();
    return status;
  }
  void stop() {
    b.asic = nullptr;
    runtime.stop();
  }

  FakeAmdR600Board b;
  FakeAmdR600Uvd model;
  FakeUvdClocks clocks;
  AmdR600Runtime runtime;
};

// A refused IB through the gate (an IB of one type-2 word names no message): Refused while open, NotRunning while closed.
AmdR600UvdCsStatus check_once(IAmdR600UvdSubmissions& s) {
  uint32_t words[4] = {0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u};
  NoBuffers buffers;
  amd_radeon::CsError error = amd_radeon::CsError::Ok;
  return s.check(ArrayView<uint32_t>(words, 4), ArrayView<const uint32_t>(), false, buffers, 7, &error);
}

void test_start(const AmdR600Chip& chip) {
  Rig r(chip);
  const uint64_t heap = r.b.arena.live_heap_allocations();
  CHECK(r.start(r.inputs()) == AmdR600RuntimeStatus::Ok);
  AmdR600Asic* asic = r.runtime.asic();
  CHECK(asic && asic->running() && asic->accelerated() && r.runtime.running());
  CHECK(asic && asic->uvd_running() && r.runtime.asic_status() == AmdR600AsicStatus::Ok);
  CHECK(r.runtime.video_codec() != nullptr && r.runtime.video_engine() && r.runtime.video_engine()->usable());
  CHECK(r.runtime.gate_open() && r.runtime.submissions() != nullptr);
  CHECK(r.runtime.info() && r.runtime.info()->accel_working() && r.runtime.info()->ring_ready(amd_radeon::RingIndex::Uvd));
  // No BIOS: no facts, no table; the default method (RV730: DPM, else off) finds no table.
  CHECK(r.runtime.bios().crystal_10khz == 0 && r.runtime.power_table() == nullptr);
  CHECK(r.runtime.power() && r.runtime.power()->state() == (chip.radeon().family() == Family::RV730 ? AmdR600PmState::NoTable
                                                                                                     : AmdR600PmState::Off));
  CHECK(r.runtime.info()->current_sclk_10khz() == 0);   // the firmware default from the BIOS facts, which are 0
  // The codec's facts.
  IVideoCodecDevice* codec = r.runtime.video_codec();
  CHECK(codec && codec->initialize() && codec->gpu_memory_bytes() == FakeAmdR600Board::kVramBytes);

  // The idle check: a refused check still raised the clocks; one second without UVD work drops them.
  IAmdR600UvdSubmissions* s = r.runtime.submissions();
  r.clocks.calls.clear();
  CHECK(check_once(*s) == AmdR600UvdCsStatus::Refused && s->clocks_up());
  CHECK(r.runtime.poll() && s->clocks_up());
  r.b.time.advance(2'000'000);
  CHECK(!r.runtime.poll() && !s->clocks_up() && r.clocks.last() == (std::pair<uint32_t, uint32_t>{0, 0}));

  // Suspend: the gate closes, the sessions are forgotten, the codec is withdrawn while UVD is off.
  CHECK(check_once(*s) == AmdR600UvdCsStatus::Refused);
  CHECK(r.runtime.suspend() == AmdR600AsicStatus::Ok);
  CHECK(!r.runtime.gate_open() && r.runtime.video_codec() == nullptr && !s->clocks_up());
  CHECK(check_once(*s) == AmdR600UvdCsStatus::NotRunning);
  CHECK(s->close_client(asic->scheduler(), asic->ib_pool(), 7) == AmdR600UvdStatus::NotStarted);
  CHECK(s->session_count() == 0 && !r.runtime.poll());
  CHECK(!r.runtime.info()->accel_working());
  // Resume: UVD back, the gate open, the codec offered again.
  CHECK(r.runtime.resume() == AmdR600AsicStatus::Ok);
  CHECK(r.runtime.gate_open() && r.runtime.video_codec() == codec && asic->uvd_running());
  CHECK(check_once(*s) == AmdR600UvdCsStatus::Refused);
  // A recovery closes and opens the gate around the reset (the board's soft reset leaves the chip idle).
  CHECK(r.runtime.recover() == AmdR600AsicStatus::Ok && r.runtime.gate_open() && asic->running());
  CHECK(asic->reset_count() == 1 && r.runtime.video_codec() == codec);
  r.stop();
  CHECK(r.runtime.asic() == nullptr && r.runtime.video_codec() == nullptr && r.runtime.info() == nullptr);
  CHECK(r.runtime.suspend() == AmdR600AsicStatus::NotRunning && r.runtime.resume() == AmdR600AsicStatus::NotRunning);
  CHECK(!r.runtime.poll() && !r.runtime.handle_interrupt());
  r.stop();   // twice is fine
  CHECK(r.b.arena.live_heap_allocations() == heap);
}

void test_without_uvd() {
  {  // R600 has no UVD: no sessions, no codec.
    Rig r(r600());
    CHECK(r.start(r.inputs()) == AmdR600RuntimeStatus::Ok && r.runtime.asic()->accelerated());
    CHECK(r.runtime.video_codec() == nullptr && r.runtime.submissions() == nullptr && !r.runtime.gate_open());
    CHECK(r.runtime.asic()->uvd_status() == AmdR600UvdStatus::Absent);
    CHECK(r.runtime.suspend() == AmdR600AsicStatus::Ok && r.runtime.resume() == AmdR600AsicStatus::Ok);
    r.stop();
  }
  {  // No UVD file: the sessions exist (UVD may come back), the codec is not offered.
    Rig r(rv670(), true, false);
    CHECK(r.start(r.inputs()) == AmdR600RuntimeStatus::Ok);
    CHECK(r.runtime.asic()->uvd_status() == AmdR600UvdStatus::NoFirmware && r.runtime.video_codec() == nullptr);
    CHECK(r.runtime.submissions() != nullptr && check_once(*r.runtime.submissions()) == AmdR600UvdCsStatus::NotRunning);
    r.stop();
  }
  {  // No microcode at all: mode setting only, no sessions.
    Rig r(rv770());
    AmdR600RuntimeInputs in = r.inputs();
    in.firmware = nullptr;
    CHECK(r.start(in) == AmdR600RuntimeStatus::Ok && r.runtime.running() && !r.runtime.asic()->accelerated());
    CHECK(r.runtime.video_codec() == nullptr && r.runtime.submissions() == nullptr && !r.runtime.info()->accel_working());
    r.stop();
  }
}

// An ATOM image: FirmwareInfo 1.4 (crystal 27 MHz, boot 500/700 MHz, capability 0x20), an ASIC_Init that writes CONFIG_MEMSIZE (64 MiB)
// the way a post brings the memory up, and optionally a PowerPlay table.
std::vector<uint8_t> bios_image(const PpTableSpec* powerplay) {
  namespace atom = hardware::amd_atom;
  ImageBuilder ib;
  (void)ib.data(atom::data::kFirmwareInfo, amdr600test::firmware_info_body(amdr600test::BoardOptions()), 1, 4);
  const uint32_t memsize_index = r6::kConfigMemsize / 4;
  const uint32_t bytes = static_cast<uint32_t>(FakeAmdR600Board::kVramBytes);
  (void)ib.command(atom::command::kASIC_Init,
                   {kMove + kDReg, attr(kSImm), lo(memsize_index), hi(memsize_index), lo(bytes), hi(bytes),
                    static_cast<uint8_t>(bytes >> 16), static_cast<uint8_t>(bytes >> 24), kEot},
                   0, 64);
  if (powerplay) (void)ib.data(atom::data::kPowerPlayInfo, build_powerplay(*powerplay), 4, 1);
  return ib.build();
}

struct Atom {
  Atom(FakeAmdR600Board& b, std::vector<uint8_t> image_bytes) : bytes(std::move(image_bytes)), host(b.mmio, nullptr, PciAddress{}) {
    ok = image.open(ConstByteView(bytes.data(), bytes.size())) == hardware::amd_atom::AtomError::None;
    interpreter = std::make_unique<hardware::amd_atom::AmdAtomInterpreter>(image, host, b.time, b.arena);
    hardware::amd_atom::AmdAtomInterpreter::Config config;
    config.scratch_bytes = 4096;
    ok = ok && interpreter->initialize(config) == hardware::amd_atom::AtomError::None;
  }
  std::vector<uint8_t> bytes;
  hardware::amd_atom::AmdAtomImage image;
  AmdR600AtomHost host;
  std::unique_ptr<hardware::amd_atom::AmdAtomInterpreter> interpreter;
  bool ok = false;
};

PpTableSpec r7xx_table() {
  PpTableSpec s;
  s.voltage_time = 1500;
  s.backbias_time = 400;
  s.platform_caps = dpm_caps::kBackBias | dpm_caps::kHardwareDc;
  s.clocks = {{50000, 70000, 0, 1100, 0}, {20000, 20000, 0, 1000, dpm_flags::kLowPower}, {60000, 70000, 0, 1150, dpm_flags::kPcieGen2}};
  s.non_clocks = {{dpm_class::kBoot, 0, 0, 0, 0}, {0, 0, 0, 0, 0}};
  s.states = {{0, {0, 0, 0}}, {1, {1, 2, 2}}};
  return s;
}

void test_bios() {
  {  // RV730, unposted: ASIC_Init on the interpreter brings the memory up; the facts and the table come from the image.
    Rig r(rv730(), false);
    r.b.bar.poke(r7::kMcArbRamcfg, 1u << 8);
    r.b.bar.poke(r6::kChmap, 1u << 12);
    const PpTableSpec table = r7xx_table();
    Atom atom(r.b, bios_image(&table));
    CHECK(atom.ok);
    AmdR600RuntimeInputs in = r.inputs();
    in.interpreter = atom.interpreter.get();
    in.image = &atom.image;
    CHECK(r.start(in) == AmdR600RuntimeStatus::Ok && r.runtime.asic()->accelerated());
    CHECK(r.b.bar.peek(r6::kConfigMemsize) == FakeAmdR600Board::kVramBytes && r.b.posts == 0);   // the runtime's board posted
    const AmdR600BiosFacts& facts = r.runtime.bios();
    CHECK(facts.crystal_10khz == 2700 && facts.mclk_reference_10khz == 2700);
    CHECK(facts.boot_sclk_10khz == 50000 && facts.boot_mclk_10khz == 70000 && facts.capability == 0x20);
    CHECK(r.runtime.power_table() && r.runtime.power_table()->count() == 2 && r.runtime.power_table_status() == AmdR600PowerStatus::Ok);
    // DPM by default on RV730; the board has no SMC image, so it stops at that precondition (15.7).
    CHECK(r.runtime.power()->state() == AmdR600PmState::NoSmc);
    CHECK(r.runtime.info()->current_sclk_10khz() == 50000 && r.runtime.info()->current_mclk_10khz() == 70000);
    // Resume posts again through the interpreter (the post re-runs when CONFIG_MEMSIZE reads 0 after the power loss).
    CHECK(r.runtime.suspend() == AmdR600AsicStatus::Ok);
    r.b.bar.poke(r6::kConfigMemsize, 0);
    CHECK(r.runtime.resume() == AmdR600AsicStatus::Ok && r.b.bar.peek(r6::kConfigMemsize) == FakeAmdR600Board::kVramBytes);
    r.stop();
  }
  {  // RV670 with the option off: the table is still read, DPM stays off.
    Rig r(rv670());
    PpTableSpec table = r7xx_table();
    Atom atom(r.b, bios_image(&table));
    AmdR600RuntimeInputs in = r.inputs();
    in.interpreter = atom.interpreter.get();
    in.image = &atom.image;
    in.dpm = AmdR600DpmOption::Off;
    CHECK(r.start(in) == AmdR600RuntimeStatus::Ok);
    CHECK(r.runtime.power_table() != nullptr && r.runtime.power()->state() == AmdR600PmState::Off);
    r.stop();
  }
  {  // An image without PowerPlay: DPM has no table.
    Rig r(rv730());
    Atom atom(r.b, bios_image(nullptr));
    AmdR600RuntimeInputs in = r.inputs();
    in.interpreter = atom.interpreter.get();
    in.image = &atom.image;
    CHECK(r.start(in) == AmdR600RuntimeStatus::Ok);
    CHECK(r.runtime.power_table() == nullptr && r.runtime.power_table_status() == AmdR600PowerStatus::TableError);
    CHECK(r.runtime.power()->state() == AmdR600PmState::NoTable && r.runtime.bios().crystal_10khz == 2700);
    r.stop();
  }
  {  // Unposted without a BIOS: the sequence driver cannot post; nothing is left.
    Rig r(rv670(), false);
    const uint64_t heap = r.b.arena.live_heap_allocations();
    CHECK(r.start(r.inputs()) == AmdR600RuntimeStatus::AsicFailed && r.runtime.asic_status() == AmdR600AsicStatus::NotPosted);
    CHECK(r.runtime.asic() == nullptr && r.runtime.power() == nullptr && r.runtime.video_codec() == nullptr);
    CHECK(r.b.arena.live_heap_allocations() == heap);
    r.stop();
  }
  {  // read_bios_facts on an image without FirmwareInfo.
    ImageBuilder ib;
    std::vector<uint8_t> bytes = ib.build();
    hardware::amd_atom::AmdAtomImage image;
    CHECK(image.open(ConstByteView(bytes.data(), bytes.size())) == hardware::amd_atom::AtomError::None);
    AmdR600BiosFacts facts;
    facts.crystal_10khz = 1;
    CHECK(!read_bios_facts(image, &facts) && facts.crystal_10khz == 0 && facts.capability == 0);
  }
}

void test_inputs() {
  Rig r(rv670());
  Atom atom(r.b, bios_image(nullptr));
  for (int missing = 0; missing < 6; ++missing) {
    AmdR600RuntimeInputs in = r.inputs();
    if (missing == 0) in.mmio = nullptr;
    if (missing == 1) in.allocator = nullptr;
    if (missing == 2) in.time = nullptr;
    if (missing == 3) in.vram = nullptr;
    if (missing == 4) in.visible_bytes = 0;
    if (missing == 5) in.image = &atom.image;   // an image without its interpreter
    CHECK(r.start(in) == AmdR600RuntimeStatus::BadInputs && r.runtime.asic() == nullptr);
  }
  CHECK(r.b.bar.writes().empty());
  CHECK(std::string(runtime_status_name(AmdR600RuntimeStatus::AsicFailed)) == "the start-up sequence failed");
}

void test_allocation_failures() {
  bool started = false;
  for (uint32_t n = 0; n < 400 && !started; ++n) {
    Rig r(rv770());
    const uint64_t heap = r.b.arena.live_heap_allocations();
    r.b.arena.fail_after(n);
    const AmdR600RuntimeStatus status = r.start(r.inputs());
    r.b.arena.fail_after(~0u);
    // Failing allocations inside the sequence driver turn acceleration or UVD off; the runtime's own report NoMemory.
    started = status == AmdR600RuntimeStatus::Ok && r.runtime.asic()->accelerated() && r.runtime.video_codec() != nullptr;
    if (status != AmdR600RuntimeStatus::Ok) CHECK(r.runtime.asic() == nullptr);
    r.stop();
    CHECK(r.b.arena.live_heap_allocations() == heap);
  }
  CHECK(started);
}

// A bus with a bridge 0:1.0 (secondary bus 1) above the GPU at 1:0.0, the bridge's PCI Express capability at 0x40.
class BridgeBus final : public IPciBus {
 public:
  bool bridge = true, pcie = true;
  uint32_t link_caps = 0x2, link_caps2 = 0;   // Max Link Speed, Supported Link Speeds vector
  mutable std::vector<std::pair<uint16_t, uint32_t>> writes;
  uint32_t gpu_command = 0x00100006u;   // status bit 20 set (capabilities), memory and bus master on

  const char* name() const override { return "bridge-bus"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 2; }
  bool pci_device(uint32_t index, PciDeviceInfo* out) const override {
    if (index == 0) *out = {{0, 1, 0}, 0x1022, 0x1453, 0x06, 0x04, 0};
    else if (index == 1) *out = {{1, 0, 0}, 0x1002, 0x9440, 0x03, 0x00, 0};
    else return false;
    return true;
  }
  uint32_t read32(PciAddress a, uint16_t offset) const override {
    if (a.bus == 1) return offset == kPciCommand ? gpu_command : 0;
    switch (offset) {
      case kPciHeaderType: return bridge ? 0x00010000u : 0;
      case kPciBridgeBuses: return 0x00010100u;   // primary 0, secondary 1, subordinate 1
      case 0x40 + kPcieLinkCapabilities: return link_caps;
      case 0x40 + kPcieLinkCapabilities2: return link_caps2;
      default: return 0;
    }
  }
  void write32(PciAddress a, uint16_t offset, uint32_t value) const override { if (a.bus == 1) writes.push_back({offset, value}); }
  uint64_t memory_bar(PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(PciAddress a, uint8_t id) const override { return a.bus == 0 && pcie && id == 0x10 ? 0x40 : 0; }
};

void test_pci() {
  const PciAddress gpu{1, 0, 0};
  BridgeBus bus;
  CHECK(upstream_supports_5gt(bus, gpu));                  // Max Link Speed 2 (5 GT/s)
  bus.link_caps = 0x1;
  CHECK(!upstream_supports_5gt(bus, gpu));                 // 2.5 GT/s only
  bus.link_caps2 = 0x6;                                    // the vector, 2.5 and 5 GT/s: it wins over Max Link Speed
  CHECK(upstream_supports_5gt(bus, gpu));
  bus.link_caps = 0x3;
  bus.link_caps2 = 0x2;                                    // 2.5 GT/s only in the vector
  CHECK(!upstream_supports_5gt(bus, gpu));
  bus.link_caps2 = 0;
  bus.pcie = false;
  CHECK(!upstream_supports_5gt(bus, gpu));                 // a conventional bridge
  bus.pcie = true;
  bus.bridge = false;
  CHECK(!upstream_supports_5gt(bus, gpu));                 // no bridge above the function
  CHECK(!upstream_supports_5gt(bus, PciAddress{2, 0, 0}));

  AmdR600PciFunction function(bus, gpu);
  CHECK(function.config_write32(kPciResetOffset, kPciResetValue));
  CHECK(bus.writes.size() == 1 && bus.writes[0] == (std::pair<uint16_t, uint32_t>{kPciResetOffset, kPciResetValue}));
  CHECK(!function.config_write32(0x7E, 1) && !function.config_write32(0x100, 1) && bus.writes.size() == 1);
  function.set_bus_master(true);                           // already on: nothing written
  CHECK(bus.writes.size() == 1);
  function.set_bus_master(false);                          // off, the status half written as zeros (write-one-to-clear)
  CHECK(bus.writes.size() == 2 && bus.writes[1] == (std::pair<uint16_t, uint32_t>{kPciCommand, 0x0002u}));
}

}  // namespace

int main() {
  test_start(rv670());
  test_start(rv770());
  test_start(rv730());
  test_without_uvd();
  test_bios();
  test_inputs();
  test_allocation_failures();
  test_pci();
  if (g_failed) {
    printf("AmdR600RuntimeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600RuntimeTest: all passed\n");
  return 0;
}
