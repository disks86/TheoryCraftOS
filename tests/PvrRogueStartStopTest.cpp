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

// Starting and stopping the PowerVR Rogue firmware processor (PowerVrRogue/PvrRogueStartStop) against a register model: the exact write order of
// section 7 for a RISC-V, a MIPS and a META core (values worked out by hand from the register companion), the feature-dependent steps (SYS_BUS_SECURE,
// SOFT_RESET2, the PBE2 mask, SLC bits), the vendor additions, the META slave port and slave boot, every stop poll timing out after 1 s, and the
// configuration checks that must leave the registers untouched.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStartStop.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Offsets and values from docs/Hardware/Imagination/PowerVrRogue.Registers.md, typed here so that the test does not read the generated header.
constexpr uint64_t kSoftReset = 0x0100, kSoftReset2 = 0x0108, kSysBusSecure = 0xA100, kFwcoreBoot = 0x3090, kSlcCtrlMisc = 0x3800, kSlcCtrlBypass = 0x3828;
constexpr uint64_t kMetaBoot = 0x0BF8, kMtsGarten = 0x0B50, kAxi = 0x38C0, kCatBase0 = 0x1200, kFwcoreMemCatBase0 = 0x30F0, kMipsWrapperConfig = 0x0810;
constexpr uint64_t kMipsDebugConfig = 0x08C8, kSafetyEventEnable = 0xF390, kRemap12 = 0x3000 + 12 * 8, kRemap5 = 0x3000 + 5 * 8;
constexpr uint64_t kSidekickIdle = 0x03C8, kSlcIdle = 0x3898, kMarsIdle = 0x08F8, kBifStatusMmu = 0x1358, kBifpmStatusMmu = 0x1350;
constexpr uint64_t kBifReadsExt = 0x1320, kBifpmReadsExt = 0x1338, kSlcStatus1 = 0x3870, kSlcStatus2 = 0x3908;
constexpr uint64_t kIntctx0 = 0x0B40, kIntctx1 = 0x0B48, kBgctx0 = 0x0B30, kBgctx1 = 0x0B38;
constexpr uint64_t kCtrl0 = 0x0A10, kCtrl1 = 0x0A18, kDataX = 0x0A00, kDataT = 0x0A08;
constexpr uint64_t kFullDefault = 0xE7FFFFFFFFFC3Dull, kFullPbe2 = 0xFFEFFFFFFFFFFC3Dull;
constexpr uint64_t kRascalDusts = (1ull << 31) | (1ull << 29) | (1ull << 30) | (0x3Full << 35);
constexpr uint64_t kGarten = 1ull << 32;
constexpr uint64_t kAxiValue = (3ull << 8) | (3ull << 10) | (2ull << 16) | (2ull << 14) | (2ull << 12) | (2ull << 22) | (2ull << 26) | (2ull << 30);
constexpr uint64_t kCatalogue = 0x8'1234'5000ull;

// A model of the register bank with every register these sequences touch, at the width the document gives it.
struct Bank {
  RegisterModel regs{"pvr", 0x80000, nullptr, true};
  Bank() {
    for (uint64_t r : {kSoftReset, kSlcCtrlBypass, kMtsGarten, kAxi, kCatBase0, kFwcoreMemCatBase0, kMipsWrapperConfig, kRemap12, kRemap5, kSlcStatus1,
                       kSlcStatus2, uint64_t{0x0820}, uint64_t{0x0830}, uint64_t{0x0840}, uint64_t{0x0850}, uint64_t{0x0860}})
      regs.define(r).width(8);
    for (uint64_t r : {kSoftReset2, kSysBusSecure, kFwcoreBoot, kMetaBoot, kMipsDebugConfig, kSafetyEventEnable, kBifStatusMmu, kBifpmStatusMmu,
                       kBifReadsExt, kBifpmReadsExt, kIntctx0, kIntctx1, kBgctx0, kBgctx1, kCtrl0, kDataX, kDataT, uint64_t{0x0818}, uint64_t{0x0828},
                       uint64_t{0x0838}, uint64_t{0x0848}, uint64_t{0x0858}})
      regs.define(r).width(4);
    regs.define(kSlcCtrlMisc).width(4).reset_value(0xFFFFFFFF);   // the driver keeps only ENABLE_PSG_HAZARD_CHECK of what is there
    regs.define(kCtrl1).width(4).reset_value((1u << 24) | (1u << 26));
    regs.define(kSidekickIdle).width(4).reset_value(0x7F);
    regs.define(kSlcIdle).width(4).reset_value(0x3FF);
    regs.define(kMarsIdle).width(4).reset_value(0x7);
  }
};

PvrRogueDeviceInfo riscv_core() {
  PvrRogueDeviceInfo info;
  info.set(Feature::RiscvFwProcessor);
  info.set(Feature::Pbe2InXe);
  info.set(Feature::SlcCacheLineSizeBits, 512);
  info.set(Feature::PhysBusWidth, 40);
  info.set(Quirk::Brn71242);
  return info;
}

void test_start_riscv() {
  Bank bank;
  FakeDriverTime time;
  const PvrRogueDeviceInfo info = riscv_core();
  StartConfig config;
  config.info = &info;
  config.processor = FirmwareProcessor::RiscV;
  config.catalogue_physical = kCatalogue;
  config.code_gpu_address = 0xE1'C000'0000ull;
  config.data_gpu_address = 0xE1'C010'0000ull;
  CHECK(start_firmware(bank.regs, time, config) == StartStopError::None);
  const uint64_t size = 0x2000ull << 44;
  CHECK(bank.regs.wrote_exactly({
      {kFwcoreBoot, 0},
      {kSoftReset, kFullPbe2},
      {kSoftReset, kFullPbe2 ^ kRascalDusts},
      {kSoftReset, kGarten},
      {kSlcCtrlMisc, 0x2 | (32u << 16) | 0x1 | (1u << 24)},   // PSG hazard kept, PVR_HASH1, burst combiner bypass (512-bit lines), lazy write-back (BRN71242)
      {kRemap12, 0xE1'C000'0000ull | size | (1ull << 60)},
      {kRemap5, 0xE1'C010'0000ull | size | (1ull << 61)},
      {kMtsGarten, 0},
      {kAxi, kAxiValue},
      {kCatBase0, kCatalogue},
      {kFwcoreMemCatBase0, kCatalogue},
      {kSoftReset, 0},
      {kFwcoreBoot, 1},
  }));
  if (g_failed) bank.regs.dump_writes();
  CHECK(time.total_delay_us() == 9 && time.delay_count() == 3);
  CHECK(bank.regs.read_count(kSoftReset) == 4);   // a fence read after every SOFT_RESET write
  CHECK(bank.regs.violations().empty());
  CHECK(kAxiValue == 0x8882AF00ull);
  CHECK(soft_reset_rascal_dusts() == kRascalDusts && soft_reset_full_mask(info) == kFullPbe2 && soft_reset_full_mask(PvrRogueDeviceInfo()) == kFullDefault);

  // Misaligned or missing addresses: refused before any register is written.
  for (int bad = 0; bad < 4; ++bad) {
    Bank b;
    StartConfig c = config;
    if (bad == 0) c.catalogue_physical = kCatalogue + 8;
    if (bad == 1) c.code_gpu_address = 0;
    if (bad == 2) c.data_gpu_address = 0xE1'C010'0800ull;
    if (bad == 3) c.meta_slave_boot = true;
    CHECK(start_firmware(b.regs, time, c) == StartStopError::BadConfig);
    CHECK(b.regs.write_count() == 0);
  }
  StartConfig none;
  CHECK(start_firmware(bank.regs, time, none) == StartStopError::BadConfig);
}

void test_start_mips() {
  Bank bank;
  FakeDriverTime time;
  PvrRogueDeviceInfo info;
  info.set(Feature::Mips);
  info.set(Feature::PhysBusWidth, 36);
  info.set(Feature::XeTpu2);
  info.set(Feature::SysBusSecureReset);
  info.set(Feature::SlcCacheLineSizeBits, 1024);
  info.set(Feature::GpuMulticoreSupport);
  info.set(Quirk::Brn71242);   // with multicore support: no lazy write-back override
  info.set(Quirk::Brn63553);
  StartConfig config;
  config.info = &info;
  config.processor = FirmwareProcessor::Mips;
  config.boot_code_physical = 0x8'0000'1000ull;
  config.boot_data_physical = 0x8'0000'2000ull;
  config.exception_code_physical = 0x8'0000'3000ull;
  CHECK(start_firmware(bank.regs, time, config) == StartStopError::None);
  CHECK(bank.regs.wrote_exactly({
      {kSysBusSecure, 0},
      {kSoftReset, kFullDefault},
      {kSoftReset2, 0x1FFFFF},
      {kSoftReset, kFullDefault ^ kRascalDusts},
      {kSoftReset2, 0},
      {kSoftReset, kGarten},
      {kSoftReset2, 0},
      {kSlcCtrlMisc, 0x2 | (32u << 16)},
      {kMipsWrapperConfig, 0xCF80 | (1u << 16)},
      {0x0818, 0x1FC00001},
      {0x0820, 0x8'0000'1000ull | 12},
      {0x0828, 0x1FC01001},
      {0x0830, 0x8'0000'2000ull | 12},
      {0x0838, 0x1FC02001},
      {0x0840, 0x8'0000'3000ull | 12},
      {0x0858, 0x1},
      {0x0860, 0x8'0000'1000ull | 12},
      {kMtsGarten, 0},
      {kMipsDebugConfig, 0},
      {kAxi, kAxiValue},
      {kSoftReset, 0},
  }));
  if (g_failed) bank.regs.dump_writes();
  CHECK(bank.regs.read_count(kSysBusSecure) == 1 && bank.regs.read_count(kSoftReset2) == 3);
  CHECK(bank.regs.violations().empty());

  // MIPS on a 32-bit bus is refused (as Linux does), as is a misaligned boot page.
  info.set(Feature::PhysBusWidth, 32);
  Bank narrow;
  CHECK(start_firmware(narrow.regs, time, config) == StartStopError::BadConfig && narrow.regs.write_count() == 0);
  info.set(Feature::PhysBusWidth, 36);
  config.exception_code_physical += 0x10;
  CHECK(start_firmware(narrow.regs, time, config) == StartStopError::BadConfig && narrow.regs.write_count() == 0);
}

void test_start_meta() {
  PvrRogueDeviceInfo info;
  info.set(Feature::Meta, 3);
  info.set(Feature::SlcCacheLineSizeBits, 1024);
  info.set(Feature::SlcSizeInKilobytes, 8);
  info.set(Feature::EccRams, 1);
  StartConfig config;
  config.info = &info;
  config.processor = FirmwareProcessor::Meta;
  config.catalogue_physical = kCatalogue;
  {
    Bank bank;
    FakeDriverTime time;
    bank.regs.poke(kSlcCtrlBypass, 0x1);
    CHECK(start_firmware(bank.regs, time, config) == StartStopError::None);
    CHECK(bank.regs.wrote_exactly({
        {kSoftReset, kFullDefault},
        {kSoftReset, kFullDefault ^ kRascalDusts},
        {kSoftReset, kGarten},
        {kSlcCtrlMisc, 0x2 | (32u << 16)},
        {kSlcCtrlBypass, 0x1 | (1u << 15) | (1u << 25)},   // vendor: an 8 KiB SLC
        {kSafetyEventEnable, 0xFF},                          // vendor: ECC RAMs
        {kMetaBoot, 1},
        {kMtsGarten, 7ull << 40},
        {kAxi, kAxiValue},
        {kCatBase0, kCatalogue},
        {kSoftReset, 0},
    }));
    if (g_failed) bank.regs.dump_writes();
    CHECK(bank.regs.violations().empty());
  }
  {
    // Without the vendor additions: Linux's sequence.
    Bank bank;
    FakeDriverTime time;
    StartConfig linux_only = config;
    linux_only.vendor_additions = false;
    CHECK(start_firmware(bank.regs, time, linux_only) == StartStopError::None);
    CHECK(bank.regs.writes_to(kSlcCtrlBypass).empty() && bank.regs.writes_to(kSafetyEventEnable).empty());
  }
  {
    // Slave boot: META_BOOT 0, then through the slave port after the reset is released.
    Bank bank;
    FakeDriverTime time;
    bank.regs.poke(kDataX, 0x80000000u);   // TXUXXRXRQ reads DREADY at once
    StartConfig slave = config;
    slave.meta_slave_boot = true;
    CHECK(start_firmware(bank.regs, time, slave) == StartStopError::None);
    CHECK(bank.regs.wrote_in_order({
        {kMetaBoot, 0},
        {kSoftReset, 0},
        {kCtrl0, 0x04830030u}, {kDataT, 0x4},
        {kCtrl0, 0x0480FFF0u}, {kDataT, 0xC0000000u},
        {kCtrl0, 0x0480FFF8u}, {kDataT, 0x5},
        {kCtrl0, 0x0480FFF8u | 1},
        {kCtrl0, 0x048000E8u}, {kDataT, 0x80},
        {kCtrl0, 0x04800000u}, {kDataT, 1},
    }));
    CHECK(bank.regs.writes_to(kSoftReset).back() == 0);
    CHECK(bank.regs.violations().empty());
  }
  {
    // DREADY never comes: 1000 reads, then the full reset again.
    Bank bank;
    FakeDriverTime time;
    StartConfig slave = config;
    slave.meta_slave_boot = true;
    CHECK(start_firmware(bank.regs, time, slave) == StartStopError::SlaveRegisterTimeout);
    CHECK(bank.regs.read_count(kDataX) == 1000);
    CHECK(bank.regs.writes_to(kSoftReset).back() == kFullDefault);
  }
  {
    // The slave port never becomes ready: 1 s, then the full reset again.
    Bank bank;
    FakeDriverTime time;
    bank.regs.poke(kCtrl1, 1u << 24);   // READY without GBLPORT_IDLE
    StartConfig slave = config;
    slave.meta_slave_boot = true;
    CHECK(start_firmware(bank.regs, time, slave) == StartStopError::SlavePortTimeout);
    CHECK(time.total_delay_us() >= kPollTimeoutUs);
    CHECK(bank.regs.writes_to(kSoftReset).back() == kFullDefault);
  }
}

void test_slave_port() {
  Bank bank;
  FakeDriverTime time;
  PvrRogueMetaSlavePort port(bank.regs, time);
  bank.regs.poke(kDataX, 0x1234);
  uint32_t value = 0;
  CHECK(port.read(0x04820500u, &value) == StartStopError::None && value == 0x1234);
  CHECK(bank.regs.wrote_exactly({{kCtrl0, 0x04820501u}}));
  CHECK(bank.regs.read_count(kCtrl0) == 1 && bank.regs.read_count(kCtrl1) == 2);
  bank.regs.clear_log();
  CHECK(port.write(0x04830030u, 7) == StartStopError::None);
  CHECK(bank.regs.wrote_exactly({{kCtrl0, 0x04830030u}, {kDataT, 7}}));
  CHECK(bank.regs.read_count(kDataT) == 1);
  // Ready only after a while: the poll waits.
  bank.regs.poke(kCtrl1, 0);
  time.at(500, [&] { bank.regs.poke(kCtrl1, (1u << 24) | (1u << 26)); });
  CHECK(port.read(0x04820500u, &value) == StartStopError::None);
  CHECK(time.total_delay_us() >= 500);
  bank.regs.poke(kCtrl1, 0);
  CHECK(port.read(0x04820500u, &value) == StartStopError::SlavePortTimeout);
  CHECK(port.write(0x04820500u, 1) == StartStopError::SlavePortTimeout);
}

struct StopCase {
  Bank bank;
  FakeDriverTime time;
};

void test_stop() {
  const PvrRogueDeviceInfo riscv = riscv_core();
  {
    StopCase c;
    CHECK(stop_firmware(c.bank.regs, c.time, riscv, FirmwareProcessor::RiscV) == StartStopError::None);
    CHECK(c.bank.regs.wrote_exactly({{kIntctx0, 0}, {kBgctx0, 0}, {kSoftReset, kFullPbe2}}));
    CHECK(c.bank.regs.read_count(kSidekickIdle) == 3 && c.bank.regs.read_count(kSlcIdle) == 2 && c.bank.regs.read_count(kMarsIdle) == 0);
    CHECK(c.bank.regs.read_count(kSlcStatus1) == 1 && c.bank.regs.read_count(kBifReadsExt) == 1 && c.bank.regs.read_count(kSlcStatus2) == 0);
    CHECK(c.time.total_delay_us() == 0 && c.bank.regs.violations().empty());
  }
  // META: thread 1 too, and the halt check through the slave port.
  PvrRogueDeviceInfo meta;
  meta.set(Feature::Meta, 4);
  {
    StopCase c;
    CHECK(stop_firmware(c.bank.regs, c.time, meta, FirmwareProcessor::Meta) == StartStopError::None);
    CHECK(c.bank.regs.wrote_exactly({{kIntctx0, 0}, {kBgctx0, 0}, {kIntctx1, 0}, {kBgctx1, 0}, {kCtrl0, 0x04820501u}, {kSoftReset, kFullDefault}}));
  }
  {
    // GARTEN never idle: a running thread times out, a halted one skips the wait.
    StopCase c;
    c.bank.regs.poke(kSidekickIdle, 0x7B);
    CHECK(stop_firmware(c.bank.regs, c.time, meta, FirmwareProcessor::Meta) == StartStopError::ProcessorBusy);
    CHECK(c.time.total_delay_us() >= kPollTimeoutUs && c.bank.regs.writes_to(kSoftReset).empty());
    StopCase h;
    h.bank.regs.poke(kSidekickIdle, 0x7B);
    h.bank.regs.poke(kDataX, 1);
    CHECK(stop_firmware(h.bank.regs, h.time, meta, FirmwareProcessor::Meta) == StartStopError::None);
  }
  // LAYOUT_MARS: no sidekick or SLC idle polls, MARS_IDLE instead of GARTEN.
  PvrRogueDeviceInfo mars = riscv;
  mars.set(Feature::LayoutMars, 1);
  {
    StopCase c;
    c.bank.regs.poke(kSidekickIdle, 0);
    c.bank.regs.poke(kSlcIdle, 0);
    c.bank.regs.poke(kMarsIdle, 0x6);
    CHECK(stop_firmware(c.bank.regs, c.time, mars, FirmwareProcessor::RiscV) == StartStopError::None);
    CHECK(c.bank.regs.read_count(kSidekickIdle) == 0 && c.bank.regs.read_count(kSlcIdle) == 0 && c.bank.regs.read_count(kMarsIdle) == 1);
    StopCase busy;
    busy.bank.regs.poke(kMarsIdle, 0x2);
    CHECK(stop_firmware(busy.bank.regs, busy.time, mars, FirmwareProcessor::RiscV) == StartStopError::ProcessorBusy);
  }
  // Every poll of steps 1, 3 and 4 timing out.
  struct Timeout {
    uint64_t reg;
    uint64_t value;
    StartStopError error;
  };
  const Timeout timeouts[] = {
      {kSidekickIdle, 0x38, StartStopError::SidekickBusy}, {kSlcIdle, 0x7F, StartStopError::SlcBusy},
      {kBifStatusMmu, 1, StartStopError::MmuBusy},          {kBifpmStatusMmu, 0x80, StartStopError::MmuBusy},
      {kBifReadsExt, 1, StartStopError::ReadsPending},      {kBifpmReadsExt, 0x8000, StartStopError::ReadsPending},
      {kSlcStatus1, 1ull << 63, StartStopError::SlcBusy},
  };
  for (const Timeout& t : timeouts) {
    StopCase c;
    c.bank.regs.poke(t.reg, t.value);
    CHECK(stop_firmware(c.bank.regs, c.time, riscv, FirmwareProcessor::RiscV) == t.error);
    CHECK(c.time.total_delay_us() >= kPollTimeoutUs && c.time.total_delay_us() < kPollTimeoutUs + 100);
    CHECK(c.bank.regs.writes_to(kSoftReset).empty());
  }
  {
    // Bits outside the valid masks do not count; XT_TOP cores skip BIF_READS_EXT_STATUS.
    StopCase c;
    c.bank.regs.poke(kBifStatusMmu, 0x100);
    c.bank.regs.poke(kSidekickIdle, 0x7F & ~0x7);   // GARTEN, HOSTIF, SOCIF are not waited for at steps 1 and 4 (but GARTEN at step 6)
    PvrRogueDeviceInfo xt = riscv;
    xt.set(Feature::XtTopInfrastructure);
    c.bank.regs.poke(kBifReadsExt, 1);
    CHECK(stop_firmware(c.bank.regs, c.time, xt, FirmwareProcessor::RiscV) == StartStopError::ProcessorBusy);
    CHECK(c.bank.regs.read_count(kBifReadsExt) == 0);
  }
  {
    // Four SLC banks: SLC_STATUS2 polled too (vendor), not without the additions.
    PvrRogueDeviceInfo banks = riscv;
    banks.set(Feature::SlcBanks, 4);
    StopCase c;
    c.bank.regs.poke(kSlcStatus2, 1);
    CHECK(stop_firmware(c.bank.regs, c.time, banks, FirmwareProcessor::RiscV) == StartStopError::SlcBusy);
    StopCase d;
    d.bank.regs.poke(kSlcStatus2, 1);
    CHECK(stop_firmware(d.bank.regs, d.time, banks, FirmwareProcessor::RiscV, false) == StartStopError::None);
    // XE memory hierarchy: SLC_IDLE has ten valid bits.
    PvrRogueDeviceInfo xe = riscv;
    xe.set(Feature::XeMemoryHierarchy);
    StopCase e;
    e.bank.regs.poke(kSlcIdle, 0xFF);
    CHECK(stop_firmware(e.bank.regs, e.time, xe, FirmwareProcessor::RiscV) == StartStopError::SlcBusy);
  }
  {
    // A dead device (every register all-ones): busy counters never reach 0.
    StopCase c;
    c.bank.regs.set_dead(true);
    CHECK(stop_firmware(c.bank.regs, c.time, riscv, FirmwareProcessor::RiscV) == StartStopError::MmuBusy);
  }
  StopCase c;
  CHECK(stop_firmware(c.bank.regs, c.time, riscv, FirmwareProcessor::None) == StartStopError::BadConfig);
  for (StartStopError e : {StartStopError::None, StartStopError::ProcessorBusy, StartStopError::SlaveRegisterTimeout}) CHECK(start_stop_error_name(e)[0] != '?');
}

}  // namespace

int main() {
  test_start_riscv();
  test_start_mips();
  test_start_meta();
  test_slave_port();
  test_stop();
  if (g_failed) {
    printf("PvrRogueStartStopTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("PvrRogueStartStopTest: all passed\n");
  return 0;
}
