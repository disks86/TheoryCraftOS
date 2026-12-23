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

// Host test of the whole-device reset of docs/Hardware/AMD/VolcanicIslandsPolaris.md 15.6 with the Baco companion's tables: the reset
// method choice, the support test, the table interpreter (write, modify without masking the value, wait with 5000 polls of 1 ms,
// delay, the "reuse the last register" rule), the BACO entry and exit of every chip against a model of BACO_CNTL that answers the
// handshakes, the failure of each checked table, the ignored preparation tables, and the PCI configuration reset.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <mutex>
#include <vector>
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBaco.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kGckSmcIndex = 0x80, kGckSmcData = 0x81;
constexpr uint32_t kSpllStatus = 0xC050015C;

// BACO_CNTL as the Baco companion's waits expect it (assumptions of this model: each status bit follows its control bit at once):
//   POWER_OFF (3) set -> BACO_MODE (6) set; POWER_OFF cleared -> PWRGOOD_BF (9); ISO_DIS (2) set -> PWRGOOD_GPIO/MEM/DVO (10..12);
//   RESET_EN (4) cleared after being set -> RCU_BIF_CONFIG_DONE (8); BACO_EN (0) cleared -> BACO_MODE cleared.
// The GCK SMC pair (0x80 / 0x81) is an indirect space of its own whose CG_SPLL_STATUS reads the SPLL acknowledge (bit 1).
class BacoModel final : public hardware::driver::IRegisterSpace {
 public:
  explicit BacoModel(FakeAmdPolarisGpu& gpu) : gpu_(gpu) {}
  bool mode_stuck = false, power_good_stuck = false, spll_ack = true;
  uint32_t smc(uint32_t address) { std::lock_guard<std::mutex> g(m_); return smc_[address]; }
  std::vector<uint32_t> baco_writes() { std::lock_guard<std::mutex> g(m_); return baco_writes_; }
  std::vector<uint64_t> baco_write_times() { std::lock_guard<std::mutex> g(m_); return baco_times_; }
  drivertest::FakeDriverTime* time = nullptr;

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    const uint32_t index = static_cast<uint32_t>(offset / 4);
    if (index == kGckSmcData) {
      std::lock_guard<std::mutex> g(m_);
      const uint32_t address = gpu_.peek(kGckSmcIndex);
      return address == kSpllStatus && spll_ack ? (smc_[address] | 0x2u) : smc_[address];
    }
    return gpu_.read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value64) override {
    const uint32_t index = static_cast<uint32_t>(offset / 4);
    const uint32_t value = static_cast<uint32_t>(value64);
    if (index == kGckSmcData) {
      std::lock_guard<std::mutex> g(m_);
      smc_[gpu_.peek(kGckSmcIndex)] = value;
      return;
    }
    if (index == kBacoCntl) {
      uint32_t next = value;
      {
        std::lock_guard<std::mutex> g(m_);
        const uint32_t old = gpu_.peek(kBacoCntl);
        if ((value & (1u << 3)) && !mode_stuck) next |= 1u << 6;
        if (!(value & (1u << 3)) && (old & (1u << 3)) && !power_good_stuck) next |= 1u << 9;
        if (value & (1u << 2)) next |= 0x1C00u;
        if (!(value & (1u << 4)) && (old & (1u << 4))) next |= 1u << 8;
        if (!(value & 1u)) next &= ~(1u << 6);
        baco_writes_.push_back(value);
        baco_times_.push_back(time ? time->now_us() : 0);
      }
      gpu_.write(offset, bytes, next);
      return;
    }
    gpu_.write(offset, bytes, value64);
  }
  uint64_t length() const override { return 0x40000; }

 private:
  FakeAmdPolarisGpu& gpu_;
  std::mutex m_;
  std::map<uint32_t, uint32_t> smc_;
  std::vector<uint32_t> baco_writes_;
  std::vector<uint64_t> baco_times_;
};

class FakePciConfig final : public IPolarisPciConfig {
 public:
  uint32_t read32(uint16_t offset) override { return space[offset]; }
  void write32(uint16_t offset, uint32_t value) override {
    space[offset] = value;
    writes.push_back({offset, value});
  }
  std::map<uint16_t, uint32_t> space;
  std::vector<std::pair<uint16_t, uint32_t>> writes;
};

void test_method() {
  for (const Chip chip : {Chip::Carrizo, Chip::Stoney}) {
    CHECK(reset_method(chip, true) == ResetMethod::None);
    CHECK(reset_method(chip, true, ResetMethodOverride::Baco) == ResetMethod::None);
  }
  for (const Chip chip : {Chip::Topaz, Chip::Tonga, Chip::Fiji, Chip::Polaris10, Chip::Polaris11, Chip::Polaris12}) {
    CHECK(reset_method(chip, true) == ResetMethod::Baco);
    CHECK(reset_method(chip, false) == ResetMethod::PciConfig);
    CHECK(reset_method(chip, true, ResetMethodOverride::Legacy) == ResetMethod::PciConfig);
    CHECK(reset_method(chip, false, ResetMethodOverride::Baco) == ResetMethod::Baco);
  }
  CHECK(reset_method(Chip::VegaM, true) == ResetMethod::PciConfig);
  CHECK(reset_method(Chip::VegaM, true, ResetMethodOverride::Baco) == ResetMethod::Baco);

  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  CHECK(!baco_supported(access, kPowerPlayCapBaco));
  gpu.poke(reg::kCcBifBxFusestrap0, kBifPxCapable);
  CHECK(baco_supported(access, kPowerPlayCapBaco | 0x1));
  CHECK(!baco_supported(access, 0x10000));
  FakeAmdPolarisGpu apu(true);
  AmdPolarisAccess apu_access(apu, time, chip_info(Chip::Carrizo));
  apu.poke(reg::kCcBifBxFusestrap0, kBifPxCapable);
  CHECK(!baco_supported(apu_access, kPowerPlayCapBaco));
  BacoSequence s;
  CHECK(!baco_sequence(Chip::Carrizo, &s));
  CHECK(!baco_sequence(Chip::Stoney, &s));
}

void test_interpreter() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Tonga));
  gpu.poke(0x100, 0xF0F0F0F0);
  const BacoOp table[] = {
      {BacoOpKind::Write, 0x101, 0, 4, 0x3},          // 0x30
      {BacoOpKind::Modify, 0x100, 0xF0, 0, 0x3333},   // the value is not masked: (x & ~0xF0) | 0x3333
      {BacoOpKind::Delay, 0, 0, 0, 7},
      {BacoOpKind::Modify, 0, 0x1, 0, 0x1},           // the last register again
      {BacoOpKind::Wait, 0x101, 0x30, 0, 0x30},
  };
  const uint64_t start = time.total_delay_us();
  CHECK(run_baco_table(access, ArrayView<const BacoOp>(table, 5)));
  CHECK_EQ(gpu.peek(0x101), 0x30);
  CHECK_EQ(gpu.peek(0x100), (0xF0F0F0F0u & ~0xF0u) | 0x3333u | 1u);
  CHECK_EQ(time.total_delay_us() - start, 7);
  // A wait that never succeeds: 5000 polls of 1 ms, and the rows after it are not run.
  const BacoOp stuck[] = {{BacoOpKind::Wait, 0x102, 0x1, 0, 0x1}, {BacoOpKind::Write, 0x103, 0, 0, 0x55}};
  const uint64_t before = time.total_delay_us();
  CHECK(!run_baco_table(access, ArrayView<const BacoOp>(stuck, 2)));
  CHECK_EQ(time.total_delay_us() - before, uint64_t{kBacoWaitPolls} * kBacoWaitIntervalUs);
  CHECK_EQ(gpu.read_count(0x102), kBacoWaitPolls);
  CHECK_EQ(gpu.peek(0x103), 0);
}

// The generated tables agree with the document (a few rows by hand).
void test_tables() {
  CHECK_EQ(sizeof(kBacoTongaEnterBacoTbl) / sizeof(BacoOp), 12);
  CHECK(kBacoTongaEnterBacoTbl[11].kind == BacoOpKind::Wait && kBacoTongaEnterBacoTbl[11].mask == 0x40 &&
        kBacoTongaEnterBacoTbl[11].value == 0x40);
  CHECK_EQ(sizeof(kBacoTongaExitBacoTblIceland) / sizeof(BacoOp), 13);
  CHECK(kBacoTongaExitBacoTblIceland[3].kind == BacoOpKind::Delay && kBacoTongaExitBacoTblIceland[3].value == 20000);
  CHECK_EQ(sizeof(kBacoFijiCleanBacoTbl) / sizeof(BacoOp), 16);
  CHECK_EQ(kBacoFijiCleanBacoTbl[15].reg, 0x5D8);
  CHECK(kBacoTongaGpioTbl[7].kind == BacoOpKind::Modify && kBacoTongaGpioTbl[7].reg == 0x4860 && kBacoTongaGpioTbl[7].value == 0x3333333);
  CHECK(kBacoPolarisTurnOffPllsTblVg[1].kind == BacoOpKind::Delay && kBacoPolarisTurnOffPllsTblVg[1].value == 1);
  BacoSequence s;
  CHECK(baco_sequence(Chip::Topaz, &s) && s.prepare_count == 4 && s.prepare[0].size() == 4 && s.clean.size() == 1);
  CHECK(baco_sequence(Chip::Fiji, &s) && s.prepare_count == 5 && s.clean.size() == 16);
  CHECK(baco_sequence(Chip::VegaM, &s) && s.prepare[2].data() == kBacoPolarisUseBclkTblVg);
  CHECK(baco_sequence(Chip::Polaris12, &s) && s.prepare[2].data() == kBacoPolarisUseBclkTbl && s.clean.size() == 2);
}

void test_baco_cycle() {
  for (const Chip chip : {Chip::Topaz, Chip::Tonga, Chip::Fiji, Chip::Polaris10, Chip::Polaris11, Chip::Polaris12}) {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    BacoModel model(gpu);
    model.time = &time;
    AmdPolarisAccess access(model, time, chip_info(chip));
    for (uint32_t i = 0; i < 16; ++i) gpu.poke(kBiosScratch0 + i, 0x1000 + i);
    gpu.poke(reg::kBifFbEn, 3);
    CHECK(baco_reset(access) == BacoStatus::Done);
    CHECK(!in_baco(access));
    // Entry: BACO_EN, BIF_SCLK_SWITCH, BCLK_OFF, ISO_DIS cleared, ANA_ISO_DIS cleared, POWER_OFF; exit as the table says.
    const auto w = model.baco_writes();
    CHECK(w.size() >= 6 + 8);
    if (w.size() >= 14) {
      CHECK_EQ(w[0] & 1u, 1);
      CHECK_EQ(w[1] & (1u << 18), 1u << 18);
      CHECK_EQ(w[5] & (1u << 3), 1u << 3);
      CHECK_EQ(w[6] & (1u << 4), 1u << 4);   // exit: RESET_EN first
      CHECK_EQ(w.back() & 1u, 0);           // and BACO_EN cleared last
      // At least 20 ms between the entry and the exit (Topaz: 20 ms more inside the exit table).
      const auto t = model.baco_write_times();
      CHECK(t[6] - t[5] >= kBacoRegulatorDelayUs);
      if (chip == Chip::Topaz) CHECK(t[9] - t[8] >= 20000);
    }
    // The preparation ran: pads to inputs, frame-buffer requests rejected.
    CHECK_EQ(gpu.peek(0x182), 0xFF77FFFF);
    CHECK_EQ(gpu.peek(reg::kBifFbEn), 0);
    CHECK_EQ(model.smc(0xC0300024) & 1u, 1);
    // The scratch registers: Topaz _7, Tonga and Polaris _6 and _7, Fiji all 16.
    for (uint32_t i = 0; i < 16; ++i) {
      bool cleared = chip == Chip::Fiji || i == 7 || (i == 6 && chip != Chip::Topaz);
      CHECK_EQ(gpu.peek(kBiosScratch0 + i), cleared ? 0u : 0x1000u + i);
    }
    if (chip == Chip::Topaz) CHECK_EQ(gpu.peek(0x4866), 0);   // no DC GPIO rows on Topaz (no display)
  }
}

void test_baco_failures() {
  // Already in BACO: the entry does nothing; out of BACO: the exit does nothing.
  {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    BacoModel model(gpu);
    AmdPolarisAccess access(model, time, chip_info(Chip::Tonga));
    gpu.poke(kBacoCntl, kBacoCntlMode | 1u);
    CHECK(baco_enter(access) == BacoStatus::Done);
    CHECK(model.baco_writes().empty());
    CHECK(gpu.peek(0x182) == 0);
    gpu.poke(kBacoCntl, 0);
    CHECK(baco_exit(access) == BacoStatus::Done);
    CHECK(model.baco_writes().empty());
  }
  // BACO_MODE never comes: the entry fails, the exit is not tried.
  {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    BacoModel model(gpu);
    model.mode_stuck = true;
    AmdPolarisAccess access(model, time, chip_info(Chip::Polaris10));
    CHECK(baco_reset(access) == BacoStatus::EntryFailed);
    CHECK_EQ(model.baco_writes().size(), 6);
  }
  // PWRGOOD_BF never comes: the exit fails and the scratch registers are left.
  {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    BacoModel model(gpu);
    model.power_good_stuck = true;
    AmdPolarisAccess access(model, time, chip_info(Chip::Fiji));
    gpu.poke(kBiosScratch0, 0x77);
    CHECK(baco_reset(access) == BacoStatus::ExitFailed);
    CHECK_EQ(gpu.peek(kBiosScratch0), 0x77);
    CHECK(in_baco(access));
  }
  // A preparation table that times out (no SPLL acknowledge) is ignored: the entry still runs and succeeds.
  {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    BacoModel model(gpu);
    model.spll_ack = false;
    AmdPolarisAccess access(model, time, chip_info(Chip::Tonga));
    CHECK(baco_enter(access) == BacoStatus::Done);
    CHECK(in_baco(access));
    CHECK(time.total_delay_us() >= uint64_t{kBacoWaitPolls} * kBacoWaitIntervalUs);
  }
  // Plain storage: the control bits read back, but BACO_MODE never comes, so the last wait of the entry table fails.
  {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(Chip::Tonga));
    gpu.poke(kBacoCntl, 0);
    CHECK(baco_enter(access) == BacoStatus::EntryFailed);
  }
  {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(Chip::Carrizo));
    CHECK(baco_reset(access) == BacoStatus::NoTables);
    CHECK(gpu.writes().empty());
  }
  CHECK(strcmp(baco_status_name(BacoStatus::ExitFailed), "BACO exit failed") == 0);
}

void test_pci_config_reset() {
  {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(Chip::VegaM));
    FakePciConfig config;
    config.space[kPciCommand] = 0xFFFF0007;   // status bits set: never written back
    gpu.poke(kBiosScratch0 + 3, 0x5);
    gpu.poke(reg::kConfigMemsize, 0xFFFFFFFF);
    uint32_t scratch_during = 0;
    time.at(50, [&] { scratch_during = gpu.peek(kBiosScratch0 + 3); });
    time.at(300, [&] { gpu.poke(reg::kConfigMemsize, 8192); });
    CHECK(pci_config_reset(access, config));
    CHECK_EQ(scratch_during, 0x5 | kAsicGuiEngineHung);
    CHECK_EQ(gpu.peek(kBiosScratch0 + 3), 0x5);
    const std::vector<std::pair<uint16_t, uint32_t>> want = {{kPciCommand, 0x3}, {kPciConfigReset, kPciConfigResetValue}, {kPciCommand, 0x7}};
    CHECK(config.writes == want);
  }
  {
    drivertest::FakeDriverTime time;
    FakeAmdPolarisGpu gpu;
    AmdPolarisAccess access(gpu, time, chip_info(Chip::Tonga));
    FakePciConfig config;
    config.space[kPciCommand] = 0x7;
    gpu.poke(reg::kConfigMemsize, 0xFFFFFFFF);
    CHECK(!pci_config_reset(access, config));
    CHECK_EQ(config.writes.size(), 2);   // bus mastering stays off
    CHECK_EQ(config.space[kPciCommand], 0x3);
    CHECK_EQ(gpu.peek(kBiosScratch0 + 3) & kAsicGuiEngineHung, 0);   // cleared on a timeout too
  }
}

}  // namespace

int main() {
  test_method();
  test_interpreter();
  test_tables();
  test_baco_cycle();
  test_baco_failures();
  test_pci_config_reset();
  if (g_failed) {
    printf("AmdPolarisBacoTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisBacoTest: all passed\n");
  return 0;
}
