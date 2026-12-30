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

// Host test: the PMU of the GT215 family and MCP89 (Nv50Pmu, docs/Hardware/Nvidia/NV50Tesla.md 15.3) against the Falcon unit's falcon
// model (tests/FakeNvFalcon.hpp, written from Falcon.md) with its model of nouveau's PMU firmware protocol (tests/FakeNvFalconPmu.hpp),
// both used read-only. The checks are the 15.3 facts: base 0x10a000, the 0x022210 bit 0 reset, data then code, the start, the queue
// registers, interrupts 5-7 enabled, the stop with 0x10a014 = 0x60, the I2C_ and MEMX processes and the interrupt bits 5-7.
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeNv50Check.hpp"
#include "FakeNvFalcon.hpp"
#include "FakeNvFalconPmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pmu.hpp"

using namespace hardware::nv_nv50;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvFalconPmuFuc;
using drivertest::FakeNvGpu;
using FS = hardware::nv_falcon::NvFalconStatus;

namespace {

std::vector<uint8_t> pattern(size_t bytes, uint8_t seed) {
  std::vector<uint8_t> out(bytes);
  for (size_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(seed + i * 5 + (i >> 8));
  return out;
}
ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

// One GT215-family GPU with its PMU, as 15.3 describes it.
struct Board {
  FakeNvGpu gpu;
  Nv50Chip chip;
  std::unique_ptr<FakeNvFalcon> model;
  std::unique_ptr<FakeNvFalconPmuFuc> fuc;
  std::unique_ptr<Nv50Pmu> pmu;
  std::vector<uint8_t> code = pattern(0x700, 0x31), data = pattern(0x120, 0x47);

  explicit Board(uint16_t chipset) : gpu(uint32_t{chipset} << 20) {
    chip = nv50test::chip(chipset);
    FakeNvFalcon::Options o;
    o.base = kNv50PmuBase;
    o.fbif = 0xe00;
    o.version = 3;
    o.imem_bytes = 0x4000;
    o.dmem_bytes = 0x3000;
    o.scrub_us = 200;
    o.reset_register = kNv50PmuReset;
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    fuc = std::make_unique<FakeNvFalconPmuFuc>(*model);
    pmu = std::make_unique<Nv50Pmu>(chip, gpu.bar, gpu.time);
  }
  FS start() { return pmu->start(view(code), view(data)); }
  bool clean() const {
    bool ok = true;
    for (const auto& v : model->violations()) {
      printf("  falcon violation: %s\n", v.c_str());
      ok = false;
    }
    for (const auto& v : fuc->violations()) {
      printf("  pmu violation: %s\n", v.c_str());
      ok = false;
    }
    return ok;
  }
  // Every write the PMU path made into the falcon window or the reset register.
  size_t pmu_writes() const {
    size_t count = gpu.bar.writes_to(kNv50PmuReset).size();
    for (uint32_t offset = 0; offset < 0x1000; offset += 4) count += gpu.bar.writes_to(kNv50PmuBase + offset).size();
    return count;
  }
};

void test_presence() {
  for (uint16_t chipset : nv50test::kChipsets) {
    const Nv50Chip c = nv50test::chip(chipset);
    const bool expected = chipset == 0xa3 || chipset == 0xa5 || chipset == 0xa8 || chipset == 0xaf;
    CHECK(nv50_pmu_present(c, c.engines) == expected);
    // Fused off (not among the present engines): no PMU.
    CHECK(!nv50_pmu_present(c, c.engines & ~nv50_engine_bit(Nv50Engine::Pmu)));
  }
}

void test_boot(uint16_t chipset) {
  Board b(chipset);
  CHECK(b.pmu->state() == Nv50PmuState::Absent);
  CHECK(b.start() == FS::Ok);
  CHECK(b.pmu->state() == Nv50PmuState::Running);
  CHECK(b.pmu->running());
  CHECK(b.pmu->legacy() != nullptr);
  // Step 2: 0x022210 bit 0 cleared, then set (the reset); the falcon is out of reset afterwards.
  const auto resets = b.gpu.bar.writes_to(kNv50PmuReset);
  CHECK(resets.size() >= 2);
  if (resets.size() >= 2) {
    CHECK((resets[resets.size() - 2] & 1) == 0);
    CHECK((resets.back() & 1) == 1);
  }
  CHECK(!b.model->in_reset());
  CHECK(b.model->starts() == 1);
  // Steps 3-4: data at DMEM 0, code at IMEM 0.
  CHECK(b.model->dmem(0, static_cast<uint32_t>(b.data.size())) == b.data);
  CHECK(b.model->imem(0, static_cast<uint32_t>(b.code.size())) == b.code);
  // Step 5: boot vector 0.
  CHECK(b.model->boot_vector_at_start() == 0);
  // Step 7: interrupts 5, 6, 7.
  CHECK(b.model->irqmask() == 0xe0);
  CHECK(b.clean());
  // A second boot runs step 1 on the running PMU (masked, idle awaited) and resets it again.
  CHECK(b.start() == FS::Ok);
  CHECK(b.model->starts() == 2);
  CHECK(b.model->resets() >= 2);
  CHECK(b.clean());
  // 15.3 "Stop": 0x10a014 = 0x60; held in reset as well.
  b.pmu->stop(true);
  CHECK(b.gpu.bar.writes_to(kNv50PmuBase + 0x014).back() == 0x60);
  CHECK(b.model->in_reset());
  CHECK(b.pmu->state() == Nv50PmuState::Stopped);
  CHECK(b.pmu->legacy() == nullptr);
  // Booted again from there.
  CHECK(b.start() == FS::Ok);
  CHECK(b.pmu->running());
  // Stop without the reset: masked, still out of reset.
  b.pmu->stop(false);
  CHECK(!b.model->in_reset());
  CHECK(b.pmu->state() == Nv50PmuState::Stopped);
  CHECK(b.clean());
}

void test_refusals() {
  // No code image: nothing touched.
  {
    Board b(0xa5);
    CHECK(b.pmu->start(ConstByteView(), view(b.data)) == FS::NoFirmware);
    CHECK(b.pmu->state() == Nv50PmuState::NoFirmware);
    CHECK(b.pmu_writes() == 0);
    b.pmu->stop(true);
    CHECK(b.pmu_writes() == 0);
    CHECK(b.pmu->intr() == false);
  }
  // A chip without the 15.3 PMU: Unsupported, nothing touched.
  for (uint16_t chipset : {uint16_t{0x50}, uint16_t{0x94}, uint16_t{0xa0}, uint16_t{0xac}}) {
    Board b(chipset);
    CHECK(b.start() == FS::Unsupported);
    CHECK(b.pmu->state() == Nv50PmuState::Absent);
    CHECK(b.pmu_writes() == 0);
  }
  // The firmware never publishes its queues (step 6 runs out): Failed, masked, held in reset.
  {
    Board b(0xa8);
    b.fuc->publish_queues = false;
    CHECK(b.start() == FS::Timeout);
    CHECK(b.pmu->state() == Nv50PmuState::Failed);
    CHECK(b.pmu->last_status() == FS::Timeout);
    CHECK(b.model->in_reset());
    CHECK(b.model->irqmask() == 0);
    CHECK(b.gpu.time.total_delay_us() >= 2'000'000);
    uint8_t value = 0;
    CHECK(b.pmu->i2c_read8(0, 0x50, 0, &value) == FS::BadArgument);
    uint32_t base = 0, size = 0;
    CHECK(b.pmu->memx_info(false, &base, &size) == FS::BadArgument);
    CHECK(!b.pmu->intr());
    // A stop after the failure keeps it in reset and writes nothing that starts it.
    b.pmu->stop(true);
    CHECK(b.model->in_reset());
  }
  // Queue registers outside DMEM: Protocol, held in reset.
  {
    Board b(0xa3);
    b.fuc->send_base = 0x2fc0;
    CHECK(b.start() == FS::Protocol);
    CHECK(b.pmu->state() == Nv50PmuState::Failed);
    CHECK(b.model->in_reset());
  }
  // A device that answers all-ones.
  {
    Board b(0xa3);
    b.gpu.bar.set_dead(true);
    CHECK(b.start() != FS::Ok);
    CHECK(b.pmu->state() == Nv50PmuState::Failed);
  }
}

void test_processes() {
  Board b(0xa3);
  CHECK(b.start() == FS::Ok);
  // I2C_ RD08: data0 = port << 24 | address << 14 | register, the value in data1.
  b.fuc->i2c_registers[(2u << 24) | (0x4cu << 14) | 0x07] = 0x5a;
  uint8_t value = 0;
  CHECK(b.pmu->i2c_read8(2, 0x4c, 0x07, &value) == FS::Ok);
  CHECK(value == 0x5a);
  // WR08 with sync (data0 bit 8): the firmware replies.
  CHECK(b.pmu->i2c_write8(1, 0x2d, 0x10, 0xa5, true) == FS::Ok);
  CHECK(b.fuc->i2c_registers[(1u << 24) | (0x2du << 14) | 0x10] == 0xa5);
  // Without sync: no reply is awaited.
  CHECK(b.pmu->i2c_write8(1, 0x2d, 0x11, 0x3c, false) == FS::Ok);
  CHECK(b.fuc->i2c_registers[(1u << 24) | (0x2du << 14) | 0x11] == 0x3c);
  // The address field is 10 bits.
  CHECK(b.pmu->i2c_read8(0, 0x400, 0, &value) == FS::BadArgument);
  // A failed transfer (status in data0).
  b.fuc->i2c_status = 3;
  CHECK(b.pmu->i2c_read8(2, 0x4c, 0x07, &value) == FS::FirmwareError);
  b.fuc->i2c_status = 0;
  // MEMX INFO: the script area and the training area.
  uint32_t base = 0, size = 0;
  CHECK(b.pmu->memx_info(false, &base, &size) == FS::Ok);
  CHECK(base == b.fuc->script_base && size == b.fuc->script_size);
  CHECK(b.pmu->memx_info(true, &base, &size) == FS::Ok);
  CHECK(base == b.fuc->train_base && size == b.fuc->train_size);
  // A MEMX script through the PMU this file hands out (15.6 packets).
  {
    hardware::nv_falcon::NvFalconMemx memx(*b.pmu->legacy());
    CHECK(memx.begin() == FS::Ok);
    memx.wr32(0x100200, 0x800);
    memx.wr32(0x100210, 0x1);
    memx.delay(2000);
    hardware::nv_falcon::NvFalconMemxResult result;
    CHECK(memx.finish(&result) == FS::Ok);
    const auto script = b.fuc->script();
    CHECK(script.size() == 2);
    if (script.size() == 2) {
      CHECK(script[0].opcode == 3 && script[0].args.size() == 4 && script[0].args[0] == 0x100200 && script[0].args[3] == 1);
      CHECK(script[1].opcode == 5 && script[1].args.size() == 1 && script[1].args[0] == 2000);
    }
    CHECK(result.elapsed_ns == b.fuc->elapsed_ns);
  }
  // The firmware stops answering: the call times out.
  b.fuc->answer = false;
  CHECK(b.pmu->i2c_read8(2, 0x4c, 0x07, &value) == FS::Timeout);
  b.fuc->answer = true;
  CHECK(b.clean());
}

void test_interrupts() {
  Board b(0xaf);
  CHECK(b.start() == FS::Ok);
  // Nothing pending.
  CHECK(!b.pmu->intr());
  // An unsolicited message (bit 6): drained and acknowledged with 0x10a004 = 0x40.
  b.fuc->post({0x584d454d, 7, 0x11, 0x22});
  CHECK(b.pmu->intr());
  CHECK(b.pmu->events().messages == 1);
  CHECK(b.pmu->events().last_message.message == 7 && b.pmu->events().last_message.data1 == 0x22);
  CHECK(b.gpu.bar.writes_to(kNv50PmuBase + 0x004).back() == 0x40);
  // An access fault (bit 5 with 0x10a16c bit 31): reported, 0x10a16c cleared.
  b.gpu.bar.poke(kNv50PmuBase + 0x16c, 0x80000012);
  b.gpu.bar.poke(kNv50PmuBase + 0x168, 0x00345678);
  b.model->raise(0x20);
  CHECK(b.pmu->intr());
  CHECK(b.pmu->events().uas_faults == 1);
  CHECK(b.pmu->events().last_fault_status == 0x80000012 && b.pmu->events().last_fault_address == 0x00345678);
  CHECK(b.gpu.bar.writes_to(kNv50PmuBase + 0x16c).back() == 0);
  // An MMIO trap (bit 7): the address and data, acknowledged.
  b.gpu.bar.poke(kNv50PmuBase + 0x7a0, 0x00610000);
  b.gpu.bar.poke(kNv50PmuBase + 0x7a4, 0xdeadbeef);
  b.model->raise(0x80);
  CHECK(b.pmu->intr());
  CHECK(b.pmu->events().mmio_traps == 1);
  CHECK(b.pmu->events().last_trap_address == 0x00610000 && b.pmu->events().last_trap_data == 0xdeadbeef);
  {
    // (bit 5 of the earlier fault stays in the model's IRQSTAT, since 15.3 clears it through 0x10a16c: it is acknowledged as "other")
    const auto acks = b.gpu.bar.writes_to(kNv50PmuBase + 0x004);
    bool trap_acked = false;
    for (uint64_t ack : acks) trap_acked |= ack == 0x80;
    CHECK(trap_acked);
  }
  CHECK(b.pmu->events().interrupts == 3);
  // A bit that is not enabled (bit 4) is not this handler's.
  b.model->raise(0x10);
  CHECK(!b.pmu->intr());
  // A device that fell off the bus.
  b.gpu.bar.set_dead(true);
  CHECK(!b.pmu->intr());
  b.gpu.bar.set_dead(false);
  // After stop() nothing is serviced.
  b.pmu->stop(true);
  b.fuc->post({0x584d454d, 8, 0, 0});
  CHECK(!b.pmu->intr());
  CHECK(b.clean());
}

}  // namespace

int main() {
  test_presence();
  for (uint16_t chipset : {uint16_t{0xa3}, uint16_t{0xa5}, uint16_t{0xa8}, uint16_t{0xaf}}) test_boot(chipset);
  test_refusals();
  test_processes();
  test_interrupts();
  return nv50test::report("Nv50PmuTest");
}
