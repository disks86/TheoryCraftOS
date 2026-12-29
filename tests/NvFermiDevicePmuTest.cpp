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

// NvFermiDevice with the PMU (NVC0Fermi.md 7.1 step 7, 13.4, 14.1, 14.2, 15.5) on the board model with FakeFermiPmu: the PMU brought up in
// the driving tier from config.pmu and armed in PMC (bit 24 in 0x000640), its I2C_ and MEMX processes through the device, an unsolicited
// message and a halted firmware through the deferred work (the halt takes the PMU and its bit away), the PMU left off without images, on
// GF117, in the probe tier and when its bring-up fails (the device still drives PFIFO), and the PMU brought up again by a new start.
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"

using namespace hardware::nv_fermi;
using nvfermitest::FakeFermiBoard;
namespace nvfal = hardware::nv_falcon;

namespace {

constexpr uint32_t kB = 0x10a000;
constexpr uint32_t kPmuBit = 1u << 24;

std::vector<uint8_t> image(uint32_t words, uint8_t seed) {
  std::vector<uint8_t> v(words * 4);
  for (uint32_t i = 0; i < v.size(); ++i) v[i] = static_cast<uint8_t>(seed + i);
  return v;
}

struct Rig {
  explicit Rig(uint16_t chipset = 0xc0, uint16_t device_id = 0x06c0, bool with_images = true) : board(chipset, device_id), device(board.arena, board.bar0, board.time) {
    board.with_pmu();
    board.host.device = &device;
    config = board.device_config();
    if (with_images) config.pmu = {ConstByteView(code.data(), code.size()), ConstByteView(data.data(), data.size())};
  }
  std::vector<uint8_t> code = image(300, 0x10), data = image(64, 0x80);
  FakeFermiBoard board;
  NvFermiDevice device;
  NvFermiDeviceConfig config;
};

bool clean(const nvfermitest::FakeFermiPmu& f) {
  for (const auto& v : f.violations()) printf("  pmu violation: %s\n", v.c_str());
  return f.violations().empty();
}

void bring_up() {
  Rig rig;
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.tier() == NvFermiTier::Driving);
  CHECK(rig.device.pmu_up() && rig.device.pmu_status() == NvFermiStatus::Ok);
  CHECK(rig.board.pmu.starts == 1 && rig.board.pmu.imem.size() == 300 && rig.board.pmu.irq_enables() == 0xe0);
  const drivertest::RegisterModel& r = rig.board.bar0.regs;
  // 14.1: bit 24 among the armed units, after the PMU's start (0x10a010 = 0xe0 before 0x000640 takes the bit).
  CHECK((rig.device.armed_units() & kPmuBit) != 0 && (r.peek(0x000640) & kPmuBit) != 0);
  CHECK(r.wrote_in_order({{kB + 0x100, 2}, {kB + 0x010, 0xe0}, {0x000640, r.peek(0x000640)}}));

  // The processes through the device.
  rig.board.pmu.i2c_registers[2u << 24 | 0x48u << 14 | 0x01u] = 0x3c;
  uint8_t v = 0;
  CHECK(rig.device.pmu_i2c_read8(2, 0x48, 0x01, &v) == NvFermiStatus::Ok && v == 0x3c);
  CHECK(rig.device.pmu_i2c_write8(2, 0x48, 0x02, 0x7f, true) == NvFermiStatus::Ok);
  const NvFermiMemxOp ops[] = {{NvFermiMemxOpcode::Enter}, {NvFermiMemxOpcode::Wr32, 0x10f300, 5}, {NvFermiMemxOpcode::Leave}};
  nvfal::NvFalconMemxResult result;
  CHECK(rig.device.pmu_run_memx(ArrayView<const NvFermiMemxOp>(ops, 3), &result) == NvFermiStatus::Ok && result.elapsed_ns == 4321);
  CHECK(rig.board.pmu.script.size() == 3 && rig.board.pmu.script[1].opcode == 3);
  const NvFermiMemxOp train[] = {{NvFermiMemxOpcode::Train}};
  CHECK(rig.device.pmu_run_memx(ArrayView<const NvFermiMemxOp>(train, 1), &result) == NvFermiStatus::Unsupported);

  // An unsolicited message: PMC bit 24, the deferred work drains the queue.
  rig.board.pmu.push_message({0x454c4449, 3, 9, 10});
  rig.device.poll();
  NvFermiInterruptStats stats = rig.device.interrupt_stats();
  CHECK(stats.pmu == 1 && stats.last_pmu.messages == 1 && stats.last_pmu.last_message.process == 0x454c4449);
  CHECK(rig.board.pmu.pmc_bit() == 0 && rig.device.pmu_up());
  // An access fault.
  rig.board.pmu.raise_fault(0x00abcd, 7);
  rig.device.poll();
  stats = rig.device.interrupt_stats();
  CHECK(stats.pmu == 2 && stats.last_pmu.access_faults == 1 && stats.last_pmu.fault_address == 0xabcd && rig.board.pmu.pmc_bit() == 0);

  // A halted firmware (bit 4, enabled here so the device sees it): the PMU goes, its PMC bit is taken out of 0x000640.
  rig.board.bar0.regs.poke(kB + 0x018, rig.board.bar0.regs.peek(kB + 0x018) | 0x10);
  rig.board.pmu.halt();
  rig.device.poll();
  stats = rig.device.interrupt_stats();
  CHECK(stats.pmu == 3 && stats.last_pmu.halted);
  CHECK(!rig.device.pmu_up() && rig.device.pmu_status() == NvFermiStatus::DeviceError);
  CHECK((rig.device.armed_units() & kPmuBit) == 0 && (r.peek(0x000640) & kPmuBit) == 0);
  CHECK(rig.device.pmu_i2c_read8(2, 0x48, 0x01, &v) == NvFermiStatus::Unsupported && v == 0);
  CHECK(clean(rig.board.pmu));

  // A new start (as after a resume) brings the PMU up again.
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == 0);
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.pmu_up() && rig.board.pmu.starts == 2);
  CHECK((rig.device.armed_units() & kPmuBit) != 0);
  // stop() shuts the PMU down (0x10a014 = 0x60) and gives everything back.
  rig.device.stop();
  CHECK(r.writes_to(kB + 0x014).back() == 0x60 && rig.board.arena.live_heap_allocations() == 0 && rig.board.arena.live_device_allocations() == 0);
}

void left_off() {
  {
    // No images: the ordinary case (G6). Nothing written to the PMU, bit 24 not armed.
    Rig rig(0xc0, 0x06c0, false);
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.tier() == NvFermiTier::Driving);
    CHECK(!rig.device.pmu_up() && rig.device.pmu_status() == NvFermiStatus::NoFirmware);
    CHECK(rig.board.bar0.regs.writes_to(kB + 0x100).empty() && (rig.device.armed_units() & kPmuBit) == 0);
    uint8_t v = 0;
    CHECK(rig.device.pmu_i2c_read8(0, 0x50, 0, &v) == NvFermiStatus::Unsupported);
    CHECK(rig.device.pmu_i2c_write8(0, 0x50, 0, 0, false) == NvFermiStatus::Unsupported);
    nvfal::NvFalconMemxResult result;
    const NvFermiMemxOp ops[] = {{NvFermiMemxOpcode::Delay, 0, 0, 0, 1}};
    CHECK(rig.device.pmu_run_memx(ArrayView<const NvFermiMemxOp>(ops, 1), &result) == NvFermiStatus::Unsupported);
  }
  {
    // The bring-up fails (the queues are never published): PFIFO still runs, the PMU's interrupts are masked again.
    Rig rig;
    rig.board.pmu.publish_queues = false;
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.tier() == NvFermiTier::Driving);
    CHECK(!rig.device.pmu_up() && rig.device.pmu_status() == NvFermiStatus::Timeout);
    CHECK((rig.device.armed_units() & kPmuBit) == 0 && rig.board.bar0.regs.writes_to(kB + 0x014).back() == 0x60);
    uint32_t id = 0;
    CHECK(rig.device.create_channel(NvFermiChannelConfig{}, &id) == NvFermiStatus::Ok);
    rig.device.stop();
    CHECK(rig.board.arena.live_heap_allocations() == 0);
  }
  {
    // The probe tier (no apertures): the PMU is not touched.
    Rig rig;
    rig.config.bar1 = nullptr;
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.tier() == NvFermiTier::Probe);
    CHECK(!rig.device.pmu_up() && rig.device.pmu_status() == NvFermiStatus::NoFirmware && rig.board.bar0.regs.writes_to(kB + 0x100).empty());
  }
  {
    // GF117 has no PMU (13.4): Unsupported even with images, the falcon never written.
    Rig rig(0xd7, 0x1140);
    const NvFermiStatus started = rig.device.start(rig.config);
    CHECK(started == NvFermiStatus::Ok);
    if (started == NvFermiStatus::Ok) {
      CHECK(rig.device.tier() == NvFermiTier::Driving && !rig.device.pmu_up() && rig.device.pmu_status() == NvFermiStatus::Unsupported);
      CHECK(rig.board.bar0.regs.writes_to(kB + 0x100).empty() && (rig.device.armed_units() & kPmuBit) == 0);
    } else {
      printf("  GF117 start: %s at %s\n", rig.device.status(), nvf_start_step_name(rig.device.failed_step()));
    }
  }
}

}  // namespace

int main() {
  bring_up();
  left_off();
  return nvfermitest::report("NvFermiDevicePmuTest");
}
