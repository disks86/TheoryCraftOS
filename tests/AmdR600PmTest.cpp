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

// The power manager of the R600/R700 sequence driver (R600R700/AmdR600Pm, docs/Hardware/AMD/R600R700.md 15.7 and 7.2, R600R700.Dpm.md
// section 1): the method of each family and `dpm` option (R600 none, RV730/RV710/RV740 by default, the others only with On), the
// preconditions (power table of the right engine, ATOM queries, RLC image, R7xx SMC image), the RV6xx engine and the RV730 engine (over
// the SMC model) brought up with the boot state, the thermal interrupt reference taken once on the real AmdRadeonIrq counts and given
// back on stop, state changes by table index (with the UVD clocks handed to the UPLL), forced levels, the current clocks, display
// changes remembered across a stop, an enable that fails and is retried, release, and run-time calls from several threads.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "FakeAmdR600Alloc.hpp"
#include "FakeAmdR600DpmBios.hpp"
#include "FakeAmdR600PowerPlay.hpp"
#include "FakeAmdR600Smc.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Pm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
using namespace amd_r600_test;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kRef = 2700;
constexpr uint32_t kProfile = 0x6FC, kTargetCurrent = 0x70C;
constexpr uint32_t kSpeed = 0xA4;
constexpr uint32_t kEverSent = 1u << 23, kSupports = 1u << 24;

// BAR 2 with the PCIe port and index pairs, the RV6xx sequencer (current and target level: the lowest enabled level), SPLL_CHG_STATUS
// set, an RLC that answers the clock-gating request, and on R7xx the SMC model.
struct Board {
  FakeDriverTime time;
  RegisterModel bar{"bar2", 0x10000};
  AmdR600Chip chip;
  FakeAmdR600Smc smc_model{bar};
  AmdR600Mmio mmio;
  std::map<uint32_t, uint32_t> port, pcie;
  uint32_t port_index = 0, pcie_index = 0;
  std::mutex mutex;   // the port maps: run-time calls come from several threads in one test
  explicit Board(const AmdR600Chip& c) : chip(c), mmio(bar, chip, time) {
    bar.define(0x38).on_write([this](uint64_t v) { port_index = static_cast<uint32_t>(v); });
    bar.define(0x3C).on_read([this](uint64_t) {
      std::lock_guard<std::mutex> g(mutex);
      return uint64_t{port[port_index]};
    }).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex);
      port[port_index] = static_cast<uint32_t>(v);
    });
    bar.define(0x30).on_write([this](uint64_t v) { pcie_index = static_cast<uint32_t>(v); });
    bar.define(0x34).on_read([this](uint64_t) {
      std::lock_guard<std::mutex> g(mutex);
      return uint64_t{pcie[pcie_index]};
    }).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex);
      pcie[pcie_index] = static_cast<uint32_t>(v);
    });
    if (!chip.r7xx()) {
      bar.define(kTargetCurrent).on_read([this](uint64_t v) {
        const uint32_t level = lowest_enabled();
        return (v & ~uint64_t{0xF}) | level | (level << 2);
      });
    }
    bar.poke(r6::kCgSpllFuncCntl, r6::kCgSpllFuncCntl_SpllChgStatus.mask());
    bar.define(r6::kCgRlcReqAndRsp).on_write([this](uint64_t v) { if (v == 2) bar.poke(r6::kCgRlcReqAndRsp, 2 | (1u << 4)); });
    port[kSpeed] = kEverSent | kSupports;
  }
  bool enabled(uint32_t level) const { return (bar.peek(kProfile + 4 * (3 - level)) & (1u << 10)) != 0; }
  uint32_t lowest_enabled() const {
    for (uint32_t l = 0; l < 3; ++l) if (enabled(l)) return l;
    return 0;
  }
  bool global_pm() const {
    const uint32_t reg = chip.r7xx() ? r7::kGeneralPwrmgt : r6::kGeneralPwrmgt;
    return (bar.peek(reg) & 1) != 0;
  }
};

PpTableSpec rv6xx_spec() {
  PpTableSpec s;
  s.voltage_time = 1500;
  s.backbias_time = 200;
  s.platform_caps = dpm_caps::kBackBias | dpm_caps::kStepVddc;
  s.clocks = {
      {11000, 40000, 0, 1000, 0},
      {30000, 50000, 0, 1100, 0},
      {50000, 50000, 0, 1150, 0},
      {70000, 80000, 0, 1200, 0},
      {40000, 45000, 0, 1100, 0},
  };
  s.non_clocks = {{dpm_class::kBoot | 1, 0, 0, 0, 0}, {5, 0, 0, 0, 0}, {dpm_class::kUvd, 0, 0, 0, 0}};
  s.states = {{0, {0, 1, 2}}, {1, {1, 2, 3}}, {2, {4, 4, 4}}};
  return s;
}

PpTableSpec rv770_spec() {
  PpTableSpec s;
  s.voltage_time = 1500;
  s.backbias_time = 400;
  s.platform_caps = dpm_caps::kBackBias | dpm_caps::kHardwareDc;
  s.clocks = {
      {50000, 35000, 0, 1100, 0},
      {20000, 20000, 0, 1000, dpm_flags::kLowPower},
      {40000, 30000, 0, 1100, dpm_flags::kPcieGen2},
      {60000, 40000, 0, 1150, dpm_flags::kPcieGen2},
      {30000, 25000, 0, 1050, 0},
      {10000, 10000, 0, 900, 0},
  };
  s.non_clocks = {{dpm_class::kBoot, 0, 0, 0, 0}, {0, 0, 0, 0, 0}, {dpm_class::kUvd, 0, 0, 0, 0}, {dpm_class::kAcpi, 0, 0, 0, 0}};
  s.states = {{0, {0, 0, 0}}, {1, {1, 2, 3}}, {2, {4, 4, 4}}, {3, {5, 5, 5}}};
  return s;
}

struct FakeFirmware final : driver::IFirmwareSource {
  std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
  bool read(StringView name, ByteBuffer& out) override {
    const std::string wanted(name.data(), name.size());
    for (const auto& [n, data] : files) {
      if (n == wanted) {
        out.clear();
        return out.append(ConstByteView(data.data(), data.size()));
      }
    }
    return false;
  }
};

class FakeIrqHardware final : public amd_radeon::IAmdRadeonIrqHardware {
 public:
  void set_enables(uint64_t enabled) override { last = enabled; }
  void clear_all() override { last = 0; }
  std::atomic<uint64_t> last{0};
};
class NoEvents final : public amd_radeon::IAmdRadeonIrqEvents {
 public:
  void hotplug(uint32_t) override {}
  void dp_short_pulse(uint32_t) override {}
  void audio_format(uint32_t) override {}
  void thermal() override {}
};

class FakeClocks final : public IAmdR600UvdClocks {
 public:
  bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override {
    std::lock_guard<std::mutex> g(mutex);
    calls.push_back({vclk, dclk});
    return true;
  }
  std::mutex mutex;
  std::vector<std::pair<uint32_t, uint32_t>> calls;
};

struct Rig {
  Board board;
  FakeAmdR600Alloc alloc;
  PpOpened pp;
  AmdR600PowerTable table{alloc};
  FakeAmdR600DpmBios bios;
  FakeFirmware firmware;
  AmdR600Microcode microcode{alloc};
  FakeIrqHardware irq_hw;
  NoEvents events;
  amd_radeon::AmdRadeonIrq irq{irq_hw, events};
  FakeClocks clocks;
  AmdR600PmConfig config;

  explicit Rig(const AmdR600Chip& chip, bool rlc = true, bool smc = true) : board(chip) {
    const bool r7xx = chip.r7xx();
    if (dpm_engine(chip) != AmdR600DpmEngine::None) {
      if (!pp.open(r7xx ? rv770_spec() : rv6xx_spec())) printf("PowerPlay table did not open\n");
      AmdR600PowerInputs in;
      in.default_sclk = r7xx ? 50000 : 60000;
      in.default_mclk = r7xx ? 35000 : 70000;
      in.default_vddc = 1100;
      in.max_vddc = 1250;
      if (table.parse(chip, pp.powerplay, in) != AmdR600PowerStatus::Ok) printf("power table did not parse\n");
    }
    bios.r7xx_memory = r7xx;
    bios.memory.ref_div = 1;
    bios.memory.post_div = 1;
    bios.memory.fb_div = 40;
    const AmdR600FirmwareNames n = chip.firmware_names();
    const AmdR600FirmwareSizes s = chip.firmware_sizes();
    firmware.files.push_back({n.pfp, std::vector<uint8_t>(s.pfp_bytes, 0x11)});
    firmware.files.push_back({n.me, std::vector<uint8_t>(s.me_bytes, 0x22)});
    if (rlc) firmware.files.push_back({n.rlc, std::vector<uint8_t>(s.rlc_bytes, 0x33)});
    if (smc && n.smc) firmware.files.push_back({n.smc, std::vector<uint8_t>(smc_file_bytes(chip), 0x44)});
    (void)microcode.fetch(firmware, chip);   // a missing RLC fails the fetch: has_rlc() stays false, as on a machine without it
    (void)irq.install();
    config.table = &table;
    config.bios = &bios;
    config.uvd_clocks = &clocks;
    config.rv6xx.sclk_reference_10khz = config.rv6xx.mclk_reference_10khz = kRef;
    config.rv770.xclk_10khz = config.rv770.sclk_reference_10khz = config.rv770.mclk_reference_10khz = kRef;
  }
  ~Rig() { irq.uninstall(); }
};

AmdR600Chip rv610() { return AmdR600Chip::for_tests(Family::RV610, 0x94C1, false, false, true); }
AmdR600Chip rv730() { return AmdR600Chip::for_tests(Family::RV730, 0x9490); }

void test_method() {
  {  // R600: no engine, whatever the option.
    Rig r(AmdR600Chip::for_tests(Family::R600, 0x9400));
    r.config.dpm = AmdR600DpmOption::On;
    AmdR600PowerManager pm(r.board.mmio, r.config);
    CHECK(pm.state() == AmdR600PmState::NotPrepared);
    pm.prepare(r.microcode);
    CHECK(pm.state() == AmdR600PmState::NoEngine && pm.engine() == AmdR600DpmEngine::None);
    pm.start();
    CHECK(pm.state() == AmdR600PmState::NoEngine && !r.board.global_pm());
  }
  {  // RV610 and RV770: off by default (Linux needs dpm=1), off with Off.
    for (const AmdR600Chip& chip : {rv610(), AmdR600Chip::for_tests(Family::RV770, 0x9440)}) {
      Rig r(chip);
      AmdR600PowerManager pm(r.board.mmio, r.config);
      pm.prepare(r.microcode);
      CHECK(pm.state() == AmdR600PmState::Off);
      pm.start();
      CHECK(!r.board.global_pm());
    }
    Rig r(rv730());
    r.config.dpm = AmdR600DpmOption::Off;
    AmdR600PowerManager pm(r.board.mmio, r.config);
    pm.prepare(r.microcode);
    CHECK(pm.state() == AmdR600PmState::Off);
  }
  {  // RV730 by default: prepared (the R7xx engine, its 7.1 set-up passed).
    Rig r(rv730());
    AmdR600PowerManager pm(r.board.mmio, r.config);
    pm.prepare(r.microcode);
    CHECK(pm.state() == AmdR600PmState::Ready && pm.engine() == AmdR600DpmEngine::Rv770 && pm.dpm_status() == AmdR600DpmStatus::Ok);
  }
  {  // The preconditions, in order.
    Rig r(rv610());
    r.config.dpm = AmdR600DpmOption::On;
    AmdR600PmConfig c = r.config;
    c.table = nullptr;
    AmdR600PowerManager a(r.board.mmio, c);
    a.prepare(r.microcode);
    CHECK(a.state() == AmdR600PmState::NoTable);
    Rig other(rv730());   // a table of the R7xx engine on an RV6xx chip
    c = r.config;
    c.table = &other.table;
    AmdR600PowerManager b(r.board.mmio, c);
    b.prepare(r.microcode);
    CHECK(b.state() == AmdR600PmState::NoTable);
    c = r.config;
    c.bios = nullptr;
    AmdR600PowerManager d(r.board.mmio, c);
    d.prepare(r.microcode);
    CHECK(d.state() == AmdR600PmState::NoBios);
    Rig no_rlc(rv610(), false);
    no_rlc.config.dpm = AmdR600DpmOption::On;
    AmdR600PowerManager e(no_rlc.board.mmio, no_rlc.config);
    e.prepare(no_rlc.microcode);
    CHECK(e.state() == AmdR600PmState::NoRlc);
    Rig no_smc(rv730(), true, false);
    AmdR600PowerManager f(no_smc.board.mmio, no_smc.config);
    f.prepare(no_smc.microcode);
    CHECK(f.state() == AmdR600PmState::NoSmc && !no_smc.microcode.has_smc() && no_smc.microcode.has_rlc());
    f.start();
    CHECK(f.state() == AmdR600PmState::NoSmc && !no_smc.board.global_pm());
  }
  {  // The engine's set-up refusing (R7xx 7.1 with zero clock references): InitFailed with the reason, start does nothing.
    Rig r(rv730());
    r.config.rv770.xclk_10khz = r.config.rv770.sclk_reference_10khz = r.config.rv770.mclk_reference_10khz = 0;
    AmdR600PowerManager pm(r.board.mmio, r.config);
    pm.prepare(r.microcode);
    CHECK(pm.state() == AmdR600PmState::InitFailed && pm.dpm_status() != AmdR600DpmStatus::Ok);
    pm.start();
    CHECK(pm.state() == AmdR600PmState::InitFailed && !r.board.global_pm());
  }
  for (AmdR600PmState s : {AmdR600PmState::NotPrepared, AmdR600PmState::EnableFailed, AmdR600PmState::Running}) {
    CHECK(pm_state_name(s)[0] != 0 && pm_state_name(s)[0] != 'u');
  }
  CHECK(pm_state_name(static_cast<AmdR600PmState>(200))[0] == 'u');
}

void test_rv6xx() {
  Rig r(rv610());
  r.config.dpm = AmdR600DpmOption::On;
  AmdR600PowerManager pm(r.board.mmio, r.config);
  uint32_t sclk = 0, mclk = 0;
  CHECK(pm.set_state(1) == AmdR600DpmStatus::NotRunning && !pm.current_clocks(&sclk, &mclk));
  pm.display_configuration(1, 60);   // remembered for the start
  pm.prepare(r.microcode);
  CHECK(pm.state() == AmdR600PmState::Ready && pm.engine() == AmdR600DpmEngine::Rv6xx);
  pm.start();
  CHECK(pm.state() == AmdR600PmState::Running && r.board.global_pm());
  CHECK(pm.current_index() == r.table.boot_index());
  CHECK(!pm.thermal_interrupt_on() && r.irq.count(amd_radeon::IrqSource::Thermal) == 0);   // only the late start takes it
  pm.late_start(r.irq);
  CHECK(pm.thermal_interrupt_on() && r.irq.count(amd_radeon::IrqSource::Thermal) == 1);
  CHECK((r.irq_hw.last & amd_radeon::irq_bit(amd_radeon::IrqSource::Thermal)) != 0);
  pm.late_start(r.irq);   // once only
  CHECK(r.irq.count(amd_radeon::IrqSource::Thermal) == 1);
  // The current clocks: the level the sequencer runs (the lowest enabled level after enable) of the boot state.
  CHECK(pm.current_clocks(&sclk, &mclk) && sclk == 60000 && mclk == 70000);
  // State change by index; outside the table; the UVD state hands its clocks to the UPLL.
  CHECK(pm.set_state(1) == AmdR600DpmStatus::Ok && pm.current_index() == 1);
  CHECK(pm.set_state(99) == AmdR600DpmStatus::BadState && pm.current_index() == 1);
  CHECK(pm.set_state(2) == AmdR600DpmStatus::Ok && pm.current_index() == 2);
  CHECK(!r.clocks.calls.empty() && r.clocks.calls.back() == (std::pair<uint32_t, uint32_t>{40000, 30000}));
  CHECK(pm.force_level(AmdR600ForcedLevel::High) == AmdR600DpmStatus::Ok);
  CHECK(pm.force_level(AmdR600ForcedLevel::Auto) == AmdR600DpmStatus::Ok);
  pm.display_configuration(3, 75);
  // Stop: DPM off, the thermal reference given back, state changes refused; start again (resume) runs the boot state.
  pm.stop();
  CHECK(pm.state() == AmdR600PmState::Ready && !r.board.global_pm());
  CHECK(!pm.thermal_interrupt_on() && r.irq.count(amd_radeon::IrqSource::Thermal) == 0);
  CHECK(pm.set_state(1) == AmdR600DpmStatus::NotRunning && pm.force_level(AmdR600ForcedLevel::Low) == AmdR600DpmStatus::NotRunning);
  pm.stop();   // twice is harmless
  pm.start();
  CHECK(pm.state() == AmdR600PmState::Running && r.board.global_pm() && pm.current_index() == r.table.boot_index());
  pm.late_start(r.irq);
  CHECK(r.irq.count(amd_radeon::IrqSource::Thermal) == 1);
  pm.release();
  CHECK(pm.state() == AmdR600PmState::NotPrepared && !r.board.global_pm() && r.irq.count(amd_radeon::IrqSource::Thermal) == 0);
  pm.start();
  CHECK(pm.state() == AmdR600PmState::NotPrepared);
}

void test_rv6xx_failures() {
  {  // Enable refused (GLOBAL_PWRMGT_EN already set, 5.5 step 1): EnableFailed with the reason; a later start retries.
    Rig r(rv610());
    r.config.dpm = AmdR600DpmOption::On;
    AmdR600PowerManager pm(r.board.mmio, r.config);
    pm.prepare(r.microcode);
    r.board.bar.poke(r6::kGeneralPwrmgt, 1);
    pm.start();
    CHECK(pm.state() == AmdR600PmState::EnableFailed && pm.dpm_status() == AmdR600DpmStatus::AlreadyRunning);
    pm.late_start(r.irq);
    CHECK(r.irq.count(amd_radeon::IrqSource::Thermal) == 0);
    r.board.bar.poke(r6::kGeneralPwrmgt, 0);
    pm.start();
    CHECK(pm.state() == AmdR600PmState::Running && pm.dpm_status() == AmdR600DpmStatus::Ok);
  }
  {  // No UPLL: a state change that needs new UVD clocks fails and the state index stays.
    Rig r(rv610());
    r.config.dpm = AmdR600DpmOption::On;
    r.config.uvd_clocks = nullptr;
    AmdR600PowerManager pm(r.board.mmio, r.config);
    pm.prepare(r.microcode);
    pm.start();
    CHECK(pm.state() == AmdR600PmState::Running);
    CHECK(pm.set_state(2) == AmdR600DpmStatus::UvdClocks && pm.current_index() == r.table.boot_index());
  }
  {  // The ATOM queries fail at enable time: enable fails, nothing stays on.
    Rig r(rv610());
    r.config.dpm = AmdR600DpmOption::On;
    AmdR600PowerManager pm(r.board.mmio, r.config);
    pm.prepare(r.microcode);
    r.bios.fail_engine = true;
    pm.start();
    CHECK(pm.state() == AmdR600PmState::EnableFailed && pm.dpm_status() == AmdR600DpmStatus::NoDividers && !r.board.global_pm());
  }
}

void test_rv730() {
  Rig r(rv730());
  AmdR600PowerManager pm(r.board.mmio, r.config);
  pm.prepare(r.microcode);
  pm.start();
  CHECK(pm.state() == AmdR600PmState::Running && pm.dpm_status() == AmdR600DpmStatus::Ok && r.board.global_pm());
  CHECK(r.board.smc_model.violations().empty());
  pm.late_start(r.irq);
  CHECK(pm.dpm_status() == AmdR600DpmStatus::Ok && r.irq.count(amd_radeon::IrqSource::Thermal) == 1);
  uint32_t sclk = 0, mclk = 0;
  r.board.bar.poke(r7::kTargetAndCurrentProfileIndex, 0);   // the SMC runs the low level of the boot state
  CHECK(pm.current_clocks(&sclk, &mclk) && sclk == 50000 && mclk == 35000);
  CHECK(pm.set_state(1) == AmdR600DpmStatus::Ok && pm.current_index() == 1);
  CHECK(pm.force_level(AmdR600ForcedLevel::Low) == AmdR600DpmStatus::Ok);
  pm.display_configuration(1, 60);
  pm.stop();
  CHECK(pm.state() == AmdR600PmState::Ready && !r.board.global_pm() && r.irq.count(amd_radeon::IrqSource::Thermal) == 0);
  // Resume: the power-state restore runs the boot state again (the SMC image loaded again).
  pm.start();
  CHECK(pm.state() == AmdR600PmState::Running && pm.current_index() == r.table.boot_index());
  CHECK(r.board.smc_model.violations().empty());
  pm.release();
  CHECK(!r.board.global_pm());
}

// Run-time calls from several threads while DPM runs: every change completes under the one lock, and the index is always one that was
// asked for.
void test_threads() {
  Rig r(rv610());
  r.config.dpm = AmdR600DpmOption::On;
  AmdR600PowerManager pm(r.board.mmio, r.config);
  pm.prepare(r.microcode);
  pm.start();
  pm.late_start(r.irq);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 20; ++i) {
        const uint32_t index = static_cast<uint32_t>((t + i) % 2);
        if (pm.set_state(index) != AmdR600DpmStatus::Ok) ++failures;
        uint32_t sclk = 0, mclk = 0;
        if (!pm.current_clocks(&sclk, &mclk) || sclk == 0) ++failures;
        pm.display_configuration(static_cast<uint32_t>(i & 3), 60);
        if (pm.current_index() > 1) ++failures;
        if (pm.state() != AmdR600PmState::Running) ++failures;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failures == 0);
  CHECK(r.irq.count(amd_radeon::IrqSource::Thermal) == 1);
  pm.stop();
  CHECK(r.irq.count(amd_radeon::IrqSource::Thermal) == 0);
}

}  // namespace

int main() {
  test_method();
  test_rv6xx();
  test_rv6xx_failures();
  test_rv730();
  test_threads();
  if (g_failed) {
    printf("AmdR600PmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600PmTest: all passed\n");
  return 0;
}
