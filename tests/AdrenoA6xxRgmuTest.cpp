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

// The A612 on an RGMU node (docs/Hardware/Qualcomm/AdrenoA6xx.md 15.2 "RGMU", 7.6 item 8, 8.1, 15.6), against the RGMU model of
// tests/FakeAdrenoGmuRgmu.hpp, the resource-control and interrupt-line fakes:
// - load_rgmu_firmware: both lookups, a chip without an RGMU image, no source, a missing file, images that are not raw ITCM images (odd size,
//   above 32 KiB), and bit flips of a good image (still raw: accepted unchanged, the image is opaque to the host);
// - AdrenoA6xxRgmuPower: the boot in order (CX, the 200 MHz `gmu` rate, the node's clocks, the RGMU start, the lines attached by name), the
//   firmware version, a failure at every resource step and an RGMU that never initialises leaving nothing on, the slumber (GBIF arbiter halt,
//   RBBM_BLOCK_GX_RETENTION_CNTL = 0, clocks and CX off, lines detached), force_off with and without a domain provider;
// - the fault path: GMU2HOST bit 24 (a firmware error) through the attached `kgsl_oob` line and through polling makes poll_fault() true once,
//   halts the core and opens the fence; other error bits and the AO fence error do not; a node without the lines is polled;
// - host_power(): the A612 on an RGMU node is Rgmu, on a wrapper node Wrapper; hw_init's RGMU writes of 7.6 item 8 are made only then.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA6xxGpu.hpp"
#include "FakeAdrenoGmuRgmu.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRgmu.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using driver::ResourceStatus;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
constexpr uint32_t kOobIrq = 301, kRgmuIrq = 302;

void add(driver::PlatformDevice& device, driver::PlatformReferenceKind kind, const char* name) {
  driver::PlatformReference reference;
  reference.kind = kind;
  (void)reference.name.assign(name);
  device.references[device.reference_count++] = reference;
}

void add_irq(driver::PlatformDevice& device, const char* name, uint32_t number) {
  driver::PlatformInterrupt irq;
  (void)irq.name.assign(name);
  irq.number = number;
  device.interrupts[device.interrupt_count++] = irq;
}

std::vector<uint8_t> image(uint32_t dwords) {
  std::vector<uint8_t> out;
  for (uint32_t i = 0; i < dwords; ++i)
    for (int b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>((0xc3000000u + i) >> (8 * b)));
  return out;
}

class FakeDomains final : public adreno_gmu::IAdrenoGmuDomains {
 public:
  ResourceStatus force_off_and_wait(const driver::PlatformDevice& device, StringView domain, uint64_t timeout_us) override {
    calls.push_back(std::string(device.name.c_str()) + " " + std::string(domain.data(), domain.size()) + " " + std::to_string(timeout_us));
    return answer;
  }
  ResourceStatus synchronized_off(const driver::PlatformDevice&, StringView) override { return ResourceStatus::Unsupported; }
  std::vector<std::string> calls;
  ResourceStatus answer = ResourceStatus::Ok;
};

struct Notified {
  uint32_t count = 0;
  static void routine(void* context) { ++static_cast<Notified*>(context)->count; }
};

struct Board {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  drivertest::FakeDriverTime time;
  drivertest::EventLog log;
  drivertest::FakeResourceControl resources{log};
  drivertest::FakeInterruptLines lines{&log};
  drivertest::FakeAdrenoGmuRgmu rgmu{gmu, gpu, kGmuOffset, time};
  driver::PlatformDevice gpu_device, gmu_device;
  ChipInfo chip;
  adreno_gmu::AdrenoGmuRegisterMap map;
  std::vector<uint8_t> firmware = image(2048);
  FakeDomains domains;
  Notified notified;
  bool ok = true;

  explicit Board(bool with_lines = true) {
    StringView machine[1] = {StringView("qcom,sm6150")};
    ok &= find_chip(0x06010200, ArrayView<const StringView>(machine, 1), &chip);
    (void)gpu_device.name.assign("gpu@5000000");
    (void)gmu_device.name.assign("rgmu@506a000");
    using Kind = driver::PlatformReferenceKind;
    add(gmu_device, Kind::Clock, "gmu");
    add(gmu_device, Kind::Clock, "core");
    add(gmu_device, Kind::Clock, "apb_pclk");
    add(gmu_device, Kind::PowerDomain, "cx");
    if (with_lines) {
      add_irq(gmu_device, "kgsl_oob", kOobIrq);
      add_irq(gmu_device, "kgsl_rgmu", kRgmuIrq);
    }
    if (!ok) {
      printf("board setup failed\n");
      return;
    }
    adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset};
    ok &= map.bind(*chip.gmu, adreno_gmu::PowerControl::Rgmu, spaces) == adreno_gmu::AdrenoGmuRegisterMap::Status::Ok;
    gmu.define(g(adreno_gmu::reg::gmu::kGmuAoHostInterruptClr)).clears(g(adreno_gmu::reg::gmu::kGmuAoHostInterruptStatus));
    if (!ok) printf("map bind failed\n");
  }
  uint64_t g(uint32_t reg) const { return map.gmu_byte(reg); }

  RgmuPowerConfig config(bool with_domains = false, bool with_interrupts = true) {
    RgmuPowerConfig c;
    c.map = &map;
    c.chip = chip;
    c.time = &time;
    c.platform.resources = &resources;
    c.platform.gmu = &gmu_device;
    c.platform.gpu = &gpu_device;
    c.platform.domains = with_domains ? &domains : nullptr;
    c.firmware = ConstByteView(firmware.data(), firmware.size());
    c.interrupts = with_interrupts ? &lines : nullptr;
    return c;
  }
};

// ------------------------------------------------------------------------------------------------------------------- firmware

void test_firmware_lookup() {
  Board b;
  drivertest::FakeA6xxFirmwareSource files;
  drivertest::DmaArena arena(1 << 20);
  ByteBuffer out(arena);
  // Not found: both names asked, in order.
  RgmuLoadReport report = load_rgmu_firmware(&files, b.chip, out);
  CHECK(report.status == RgmuLoad::NotFound && out.size() == 0);
  CHECK(files.requests.size() == 2 && files.requests[0] == "qcom/a612_rgmu.bin" && files.requests[1] == "a612_rgmu.bin");
  // Found under the second name, then under the first.
  files.files["a612_rgmu.bin"] = image(16);
  report = load_rgmu_firmware(&files, b.chip, out);
  CHECK(report.ok() && report.lookup == 1 && out.size() == 64);
  files.files["qcom/a612_rgmu.bin"] = image(32);
  report = load_rgmu_firmware(&files, b.chip, out);
  CHECK(report.ok() && report.lookup == 0 && out.size() == 128 && std::string(report.name) == "a612_rgmu.bin");
  // No source.
  CHECK(load_rgmu_firmware(nullptr, b.chip, out).status == RgmuLoad::NoSource && out.size() == 0);
  // A chip with no RGMU image (A610, a wrapper part; A630, a full GMU).
  ChipInfo other;
  CHECK(find_chip(0x06010000, ArrayView<const StringView>(), &other));
  CHECK(load_rgmu_firmware(&files, other, out).status == RgmuLoad::NotRgmu);
  CHECK(find_chip(0x06030001, ArrayView<const StringView>(), &other));
  CHECK(load_rgmu_firmware(&files, other, out).status == RgmuLoad::NotRgmu);
}

void test_firmware_bad_images() {
  Board b;
  drivertest::FakeA6xxFirmwareSource files;
  drivertest::DmaArena arena(1 << 20);
  ByteBuffer out(arena);
  // Truncated by every byte count that leaves partial dwords, empty, and above 32 KiB.
  std::vector<uint8_t> good = image(64);
  for (uint32_t cut = 1; cut < 4; ++cut) {
    files.files["qcom/a612_rgmu.bin"] = std::vector<uint8_t>(good.begin(), good.end() - cut);
    CHECK(load_rgmu_firmware(&files, b.chip, out).status == RgmuLoad::BadImage && out.size() == 0);
  }
  files.files["qcom/a612_rgmu.bin"] = {};
  CHECK(load_rgmu_firmware(&files, b.chip, out).status == RgmuLoad::BadImage);
  files.files["qcom/a612_rgmu.bin"] = image(0x8000 / 4 + 1);
  CHECK(load_rgmu_firmware(&files, b.chip, out).status == RgmuLoad::BadImage);
  files.files["qcom/a612_rgmu.bin"] = image(0x8000 / 4);
  CHECK(load_rgmu_firmware(&files, b.chip, out).ok());
  // A raw image has no header: a flipped bit is still a raw image, taken unchanged.
  for (uint32_t bit = 0; bit < 64 * 32; bit += 37) {
    std::vector<uint8_t> flipped = good;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    files.files["qcom/a612_rgmu.bin"] = flipped;
    CHECK(load_rgmu_firmware(&files, b.chip, out).ok() && out.size() == flipped.size() && out.view()[bit / 8] == flipped[bit / 8]);
  }
}

// ------------------------------------------------------------------------------------------------------------------- power

void test_boot_and_slumber() {
  using namespace adreno_gmu::reg::gmu;
  using namespace adreno_gmu::rgmu_reg;
  Board b;
  AdrenoA6xxRgmuPower power(b.config());
  power.set_fault_notify(&Notified::routine, &b.notified);
  CHECK(power.power_up());
  CHECK(power.powered() && power.power_ups() == 1 && power.firmware_version() == 0x01020304 && b.rgmu.running && b.rgmu.violations.empty());
  CHECK(b.log.in_order({"power_on rgmu@506a000 cx", "clock_enable rgmu@506a000 gmu", "clock_enable rgmu@506a000 core",
                        "clock_enable rgmu@506a000 apb_pclk", "irq attach 301 adreno-a6xx-rgmu-oob", "irq attach 302 adreno-a6xx-rgmu"}));
  CHECK(b.resources.rate(b.gmu_device, "gmu") == 200'000'000);
  CHECK(power.oob_line_attached() && power.rgmu_line_attached() && b.lines.attached(kOobIrq) == 1 && b.lines.attached(kRgmuIrq) == 1);
  // The image went into the ITCM; IFPC was not enabled (K2).
  CHECK(b.gmu.peek(b.g(kGmuCm3ItcmStart)) == 0xc3000000u && b.gmu.peek(b.g(kGmuCm3ItcmStart + 2047)) == 0xc30007ffu);
  CHECK(b.gmu.writes_to(b.g(kGmuPwrColInterFrameCtrl)).empty());
  // A second power_up changes nothing.
  CHECK(power.power_up() && b.rgmu.starts == 1 && power.power_ups() == 1);

  // Slumber.
  b.log.clear();
  b.gpu.poke(kRbbmBlockGxRetentionCntl * 4, 0x7fb);
  power.power_down();
  CHECK(!power.powered() && power.last_stop().ok());
  CHECK(b.gpu.peek(kRbbmBlockGxRetentionCntl * 4) == 0);
  CHECK(b.log.in_order({"irq detach 302", "irq detach 301", "clock_disable rgmu@506a000 apb_pclk", "clock_disable rgmu@506a000 core",
                        "clock_disable rgmu@506a000 gmu", "power_off rgmu@506a000 cx"}));
  CHECK(!b.resources.powered(b.gmu_device, "cx") && b.resources.enable_count(b.gmu_device, "gmu") == 0 && b.lines.total_attached() == 0);
  // The GBIF arbiter was halted and released.
  const auto halts = b.gpu.writes_to(drivertest::FakeAdrenoGmuRgmu::byte_gpu(drivertest::FakeAdrenoGmuRgmu::kGbifHalt));
  CHECK(halts.size() >= 2 && halts.back() == 0);
  // And it boots again (reset = slumber then boot).
  CHECK(power.power_up() && b.rgmu.starts == 2 && power.power_ups() == 2);
  power.power_down();
}

void test_boot_failures() {
  // A failure at every resource step of the boot leaves nothing on.
  const char* steps[][2] = {{"power_on", "cx"}, {"clock_set_rate", "gmu"}, {"clock_enable", "gmu"}, {"clock_enable", "core"}, {"clock_enable", "apb_pclk"}};
  for (const auto& step : steps) {
    Board b;
    AdrenoA6xxRgmuPower power(b.config());
    b.resources.fail(step[0], step[1], ResourceStatus::Failed);
    CHECK(!power.power_up());
    CHECK(power.last_failure() == RgmuFailure::Resource && power.last_resource() == ResourceStatus::Failed && !power.powered());
    CHECK(!b.resources.powered(b.gmu_device, "cx") && b.resources.enable_count(b.gmu_device, "gmu") == 0 &&
          b.resources.enable_count(b.gmu_device, "core") == 0 && b.lines.total_attached() == 0 && !b.rgmu.running);
    // The next try works.
    CHECK(power.power_up() && power.powered());
    power.power_down();
  }
  {
    // The firmware never reports init: the core is halted again, everything off, the status names the init timeout.
    Board b;
    b.rgmu.never_init = true;
    AdrenoA6xxRgmuPower power(b.config());
    const uint64_t before = b.time.now_us();
    CHECK(!power.power_up());
    CHECK(power.last_failure() == RgmuFailure::Start && power.last_start().status == adreno_gmu::RgmuStatus::InitTimeout);
    CHECK(b.time.now_us() - before >= 100'000 && !b.rgmu.running && !b.resources.powered(b.gmu_device, "cx") && b.lines.total_attached() == 0);
  }
  {
    // An image the RGMU start refuses (power-up of a configuration whose firmware is not raw).
    Board b;
    b.firmware.pop_back();
    AdrenoA6xxRgmuPower power(b.config());
    CHECK(!power.power_up() && power.last_failure() == RgmuFailure::Start && power.last_start().status == adreno_gmu::RgmuStatus::BadImage);
    CHECK(!b.resources.powered(b.gmu_device, "cx"));
  }
  {
    // Incomplete configurations: no firmware, a chip that is not the RGMU one.
    Board b;
    RgmuPowerConfig c = b.config();
    c.firmware = ConstByteView();
    AdrenoA6xxRgmuPower none(c);
    CHECK(!none.power_up() && none.last_failure() == RgmuFailure::Config && b.log.size() == 0);
    c = b.config();
    CHECK(find_chip(0x06010000, ArrayView<const StringView>(), &c.chip));
    AdrenoA6xxRgmuPower wrong(c);
    CHECK(!wrong.power_up() && wrong.last_failure() == RgmuFailure::Config);
    wrong.force_off();
    CHECK(wrong.last_collapse() == ResourceStatus::Failed);
  }
}

void test_force_off() {
  {
    Board b;
    AdrenoA6xxRgmuPower power(b.config(true));
    CHECK(power.power_up());
    power.force_off();
    CHECK(!power.powered() && power.last_collapse() == ResourceStatus::Ok);
    CHECK(b.domains.calls.size() == 1 && b.domains.calls[0] == "rgmu@506a000 cx 1000000");
    b.domains.answer = ResourceStatus::Timeout;
    CHECK(power.power_up());
    power.force_off();
    CHECK(power.last_collapse() == ResourceStatus::Timeout);
    // force_off on a GPU that is already off still forces the collapse.
    power.force_off();
    CHECK(b.domains.calls.size() == 3);
  }
  {
    // Without a domain provider the collapse is reported, not faked.
    Board b;
    AdrenoA6xxRgmuPower power(b.config(false));
    CHECK(power.power_up());
    power.force_off();
    CHECK(!power.powered() && power.last_collapse() == ResourceStatus::Unsupported && !b.resources.powered(b.gmu_device, "cx"));
  }
}

void test_fault_through_line() {
  using namespace adreno_gmu::reg::gmu;
  using namespace adreno_gmu::rgmu_reg;
  Board b;
  AdrenoA6xxRgmuPower power(b.config());
  power.set_fault_notify(&Notified::routine, &b.notified);
  CHECK(power.power_up());
  CHECK(!power.poll_fault());
  // An RGMU error message other than the firmware error (bit 25): handled by the line, counted, no recovery.
  b.rgmu.raise_error(1u << 25);
  CHECK(b.lines.raise(kOobIrq) && b.notified.count == 1);
  CHECK(!power.poll_fault() && power.interrupts().error_messages() == 1 && b.rgmu.running);
  // The AO fence error on `kgsl_rgmu`: counted only.
  b.gmu.poke(b.g(kGmuAoHostInterruptStatus), 1u << 3);
  CHECK(b.lines.raise(kRgmuIrq) && power.interrupts().fence_errors() == 1 && !power.poll_fault());
  // Nothing pending: the routines say so.
  CHECK(!b.lines.raise(kOobIrq) && !b.lines.raise(kRgmuIrq));
  // The firmware error: the notification runs, poll_fault() is true once, the core is halted and the fence opened.
  b.gmu.poke(b.g(kGmuAoAhbFenceCtrl), 2);
  b.rgmu.raise_error(1u << 24);
  CHECK(b.lines.raise(kOobIrq) && b.notified.count == 2);
  CHECK(power.poll_fault());
  CHECK(power.fault_halted() && power.faults() == 1 && !b.rgmu.running && b.rgmu.halts == 1 && b.gmu.peek(b.g(kGmuAoAhbFenceCtrl)) == 0);
  CHECK(b.gmu.peek(b.g(kGmuGmu2hostIntrMask)) == 0xffffffffu);
  CHECK(!power.poll_fault());
  // Recovery: force_off, then a new boot that clears the fault state.
  power.force_off();
  CHECK(!power.fault_halted() && power.power_up() && b.rgmu.running && b.rgmu.starts == 2 && !power.poll_fault());
  power.power_down();
}

void test_fault_polled() {
  // A node without the lines, and a platform that refuses them: the status registers are read by poll_fault().
  for (int variant = 0; variant < 2; ++variant) {
    Board b(variant == 1);
    b.lines.refuse_attach = variant == 1;
    AdrenoA6xxRgmuPower power(b.config(false, true));
    CHECK(power.power_up());
    CHECK(!power.oob_line_attached() && !power.rgmu_line_attached());
    CHECK(!power.poll_fault());
    b.rgmu.raise_error(1u << 24);
    CHECK(power.poll_fault() && !b.rgmu.running && power.faults() == 1);
    CHECK(!power.poll_fault());
    power.force_off();
  }
  {
    // No interrupt service at all.
    Board b;
    AdrenoA6xxRgmuPower power(b.config(false, false));
    CHECK(power.power_up() && !power.oob_line_attached());
    b.rgmu.raise_error(1u << 24);
    CHECK(power.poll_fault());
    power.force_off();
  }
  {
    // A powered-down RGMU is not read.
    Board b;
    AdrenoA6xxRgmuPower power(b.config());
    b.rgmu.raise_error(1u << 24);
    const uint64_t reads = b.gmu.read_count(b.g(adreno_gmu::reg::gmu::kGmuGmu2hostIntrInfo));
    CHECK(!power.poll_fault() && b.gmu.read_count(b.g(adreno_gmu::reg::gmu::kGmuGmu2hostIntrInfo)) == reads);
  }
}

// ------------------------------------------------------------------------------------------------------------------- host power

void test_host_power() {
  ChipInfo a612, a610, a630;
  CHECK(find_chip(0x06010200, ArrayView<const StringView>(), &a612));
  CHECK(find_chip(0x06010000, ArrayView<const StringView>(), &a610));
  CHECK(find_chip(0x06030001, ArrayView<const StringView>(), &a630));
  using adreno_gmu::PowerControl;
  CHECK(host_power(a612, PowerControl::Rgmu) == PowerControl::Rgmu && host_has_gmu(a612, PowerControl::Rgmu));
  CHECK(host_power(a612, PowerControl::Wrapper) == PowerControl::Wrapper && !host_has_gmu(a612, PowerControl::Wrapper));
  CHECK(host_power(a610, PowerControl::Wrapper) == PowerControl::Wrapper);
  CHECK(host_power(a630, PowerControl::LegacyGmu) == PowerControl::LegacyGmu);
}

}  // namespace

int main() {
  test_firmware_lookup();
  test_firmware_bad_images();
  test_boot_and_slumber();
  test_boot_failures();
  test_force_off();
  test_fault_through_line();
  test_fault_polled();
  test_host_power();
  if (g_failed) {
    printf("AdrenoA6xxRgmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxRgmuTest: all passed\n");
  return 0;
}
