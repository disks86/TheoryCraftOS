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

// NvFermiPmu against the PMU model of tests/FakeNvFermiPmu.hpp (NVC0Fermi.md 13.4, 14.2, 15.5): presence (no PMU on GF117) and the falcon
// facts, the bring-up of 15.5 steps 1-7 in order (interrupts off and the idle wait for a running PMU, the PMC bit 13 reset, the scrub
// wait, data then code with a tag every 64 words, the start, both queues, the three interrupt enables), every failure of it (busy, scrub,
// no queues, queues outside DMEM, an image too large, no image, a second start, a dead GPU), the I2C_ process, MEMX scripts with their
// checks and the GF119 VBLANK, the queue-full wait, and the PMU interrupt (messages, access fault, MMIO trap, halt).
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiPmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPmu.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_fermi;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvfermitest::FakeFermiPmu;
namespace nvfal = hardware::nv_falcon;

namespace {

constexpr uint64_t kBar0 = 16u << 20;
constexpr uint32_t kB = 0x10a000;

std::vector<uint8_t> image(uint32_t words, uint32_t seed) {
  std::vector<uint8_t> v(words * 4);
  for (uint32_t i = 0; i < words; ++i) {
    const uint32_t w = seed + i * 0x01010101u;
    for (uint32_t b = 0; b < 4; ++b) v[i * 4 + b] = static_cast<uint8_t>(w >> (8 * b));
  }
  return v;
}
uint32_t word(const std::vector<uint8_t>& v, uint32_t i) {
  return uint32_t{v[i * 4]} | uint32_t{v[i * 4 + 1]} << 8 | uint32_t{v[i * 4 + 2]} << 16 | uint32_t{v[i * 4 + 3]} << 24;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

struct Rig {
  RegisterModel bar{"bar0", kBar0};
  FakeDriverTime time;
  FakeFermiPmu fake{bar};
  NvFermiChip chip;
  NvFermiPmu pmu;
  std::vector<uint8_t> code = image(150, 0x11223344), data = image(40, 0x0a0b0c0d);
  explicit Rig(uint16_t chipset = 0xc0) : chip(nvfermitest::chip(chipset)), pmu(bar, time, chip) {
    bar.poke(0x000200, 0xffffffffu);   // 7.1 step 3: every engine out of reset (the PMU "running")
    fake.install();
  }
  NvFermiStatus start() { return pmu.start({view(code), view(data)}); }
};

bool clean(const FakeFermiPmu& f) {
  for (const auto& v : f.violations()) printf("  pmu violation: %s\n", v.c_str());
  return f.violations().empty();
}

void facts() {
  CHECK(nvf_pmu_present(nvfermitest::chip(0xc0)) && nvf_pmu_present(nvfermitest::chip(0xd9)) && nvf_pmu_present(nvfermitest::chip(0xcf)));
  CHECK(!nvf_pmu_present(nvfermitest::chip(0xd7)));
  nvfal::NvFalconConfig c;
  CHECK(nvf_pmu_falcon_config(nvfermitest::chip(0xc4), &c) == NvFermiStatus::Ok);
  CHECK(c.base == 0x10a000 && c.pmc_enable == 1u << 13 && c.pmc_interrupt == 1u << 24 && c.engine == nvfal::NvFalconEngine::Pmu);
  CHECK(nvf_pmu_falcon_config(nvfermitest::chip(0xd7), &c) == NvFermiStatus::Unsupported);
}

void bring_up() {
  Rig r;
  CHECK(!r.pmu.started());
  CHECK(r.start() == NvFermiStatus::Ok && r.pmu.started());
  CHECK(r.pmu.send_base() == 0x200 && r.pmu.receive_base() == 0x300);
  // Step 1 (the PMU was enabled): interrupts off, then the idle register read.
  const auto w = r.bar.writes();
  size_t first = w.size();
  for (size_t i = 0; i < w.size(); ++i)
    if (w[i].offset == kB + 0x014) { first = i; break; }
  CHECK(first < w.size() && w[first].value == 0xffff);
  // Step 2: PMC bit 13 cleared then set; the fake saw one reset.
  CHECK(r.fake.resets == 2);   // (one at install, one from the bring-up)
  const auto pmc = r.bar.writes_to(0x000200);
  CHECK(pmc.size() == 2 && (pmc[0] & (1u << 13)) == 0 && (pmc[1] & (1u << 13)) != 0);
  // Step 4: data through 0x10a1c0 = 0x01000000, code through 0x10a180 = 0x01000000 with a tag at words 0, 64, 128.
  CHECK(r.bar.writes_to(kB + 0x1c0).front() == 0x01000000u);
  CHECK(r.bar.writes_to(kB + 0x180).front() == 0x01000000u);
  CHECK(r.fake.imem.size() == 150);
  bool same = true;
  for (uint32_t i = 0; i < 150; ++i) same &= r.fake.imem[i] == word(r.code, i);
  CHECK(same);
  CHECK(r.fake.tags.size() == 3 && r.fake.tags[0] == std::make_pair(0u, 0u) && r.fake.tags[1] == std::make_pair(64u, 1u) &&
        r.fake.tags[2] == std::make_pair(128u, 2u));
  for (uint32_t i = 0; i < 40; ++i) same &= r.fake.dmem(i * 4) == word(r.data, i);
  CHECK(same);
  // Step 5 in order, then step 7.
  CHECK(r.bar.wrote_in_order({{kB + 0x1c0, 0x01000000u}, {kB + 0x180, 0x01000000u}, {kB + 0x10c, 0}, {kB + 0x104, 0}, {kB + 0x100, 2},
                              {kB + 0x010, 0xe0}}));
  CHECK(r.fake.starts == 1 && r.fake.irq_enables() == 0xe0);
  // A second start is refused; stop masks 0x60.
  CHECK(r.start() == NvFermiStatus::BadArgument);
  r.pmu.stop();
  CHECK(!r.pmu.started() && r.bar.writes_to(kB + 0x014).back() == 0x60 && r.fake.irq_enables() == 0x80);
  r.pmu.stop();   // (a second stop writes nothing)
  CHECK(r.bar.writes_to(kB + 0x014).size() == 2);
  // Started again after a stop: a fresh reset and upload.
  CHECK(r.start() == NvFermiStatus::Ok && r.fake.starts == 2);
  CHECK(clean(r.fake));
}

void bring_up_failures() {
  {
    Rig r(0xd7);   // GF117
    CHECK(r.start() == NvFermiStatus::Unsupported && r.bar.writes().empty());
  }
  {
    Rig r;
    CHECK(r.pmu.start({ConstByteView(), view(r.data)}) == NvFermiStatus::NoFirmware && r.bar.writes().empty());
  }
  {
    Rig r;
    r.fake.busy = true;
    CHECK(r.start() == NvFermiStatus::Timeout && !r.pmu.started() && r.fake.starts == 0);
  }
  {
    Rig r;
    r.fake.scrub_stuck = true;
    CHECK(r.start() == NvFermiStatus::Timeout && r.fake.starts == 0);
  }
  {
    Rig r;
    r.fake.publish_queues = false;
    CHECK(r.start() == NvFermiStatus::Timeout && !r.pmu.started());
    CHECK(r.bar.writes_to(kB + 0x014).back() == 0x60 && r.bar.writes_to(kB + 0x010).empty());
    uint8_t v = 0;
    CHECK(r.pmu.i2c_read8(0, 0x50, 0, &v) == NvFermiStatus::BadArgument);
  }
  {
    Rig r;
    r.fake.send_base = 0x3fc0;   // 16 KiB DMEM: the 128-byte queue does not fit
    CHECK(r.start() == NvFermiStatus::DeviceError && !r.pmu.started());
  }
  {
    Rig r;
    r.code = image(FakeFermiPmu::kImemBlocks * 64 + 1, 1);   // one word above IMEM
    CHECK(r.start() == NvFermiStatus::NoSpace && r.fake.starts == 0);
  }
  {
    Rig r;
    r.data = image(FakeFermiPmu::kDmemBlocks * 64 + 1, 1);
    CHECK(r.start() == NvFermiStatus::NoSpace && r.fake.starts == 0);
  }
  {
    Rig r;
    r.bar.set_dead(true);
    CHECK(r.start() == NvFermiStatus::NoDevice && !r.pmu.started());
  }
}

void i2c() {
  Rig r;
  CHECK(r.start() == NvFermiStatus::Ok);
  const uint32_t key = 3u << 24 | 0x50u << 14 | 0x12u;
  r.fake.i2c_registers[key] = 0xab;
  uint8_t v = 0;
  CHECK(r.pmu.i2c_read8(3, 0x50, 0x12, &v) == NvFermiStatus::Ok && v == 0xab);
  CHECK(r.fake.received.back().process == 0x5f433249 && r.fake.received.back().message == 0 && r.fake.received.back().data0 == key);
  // WR08 without sync: no reply waited for; with sync: bit 8 and the reply.
  CHECK(r.pmu.i2c_write8(1, 0x2d, 0x04, 0x99, false) == NvFermiStatus::Ok);
  CHECK(r.fake.received.back().message == 1 && r.fake.received.back().data0 == (1u << 24 | 0x2du << 14 | 0x04u) && r.fake.received.back().data1 == 0x99);
  CHECK(r.pmu.i2c_write8(1, 0x2d, 0x05, 0x42, true) == NvFermiStatus::Ok);
  CHECK(r.fake.received.back().data0 == (1u << 24 | 0x2du << 14 | 0x100u | 0x05u));
  CHECK(r.fake.i2c_registers[1u << 24 | 0x2du << 14 | 0x05u] == 0x42);
  // A failed transfer, an address above 10 bits, no reply.
  r.fake.i2c_status = 5;
  CHECK(r.pmu.i2c_read8(3, 0x50, 0x12, &v) == NvFermiStatus::DeviceError);
  CHECK(r.pmu.i2c_write8(3, 0x50, 0x12, 1, true) == NvFermiStatus::DeviceError);
  r.fake.i2c_status = 0;
  CHECK(r.pmu.i2c_read8(0, 0x400, 0, &v) == NvFermiStatus::BadArgument);
  r.fake.answer = false;
  CHECK(r.pmu.i2c_read8(0, 0x50, 0, &v) == NvFermiStatus::Timeout && v == 0);
  CHECK(r.fake.mutex_owner() == 0 && clean(r.fake));
}

void queue_full() {
  Rig r;
  CHECK(r.start() == NvFermiStatus::Ok);
  r.fake.consume = false;
  // 15.5: the queue is full when GET == PUT ^ 8, so eight asynchronous writes fit and the ninth waits 2 s.
  for (uint32_t i = 0; i < 8; ++i) CHECK(r.pmu.i2c_write8(0, 0x50, static_cast<uint8_t>(i), 0, false) == NvFermiStatus::Ok);
  CHECK(r.bar.peek(kB + 0x4a0) == 8);
  const uint64_t before = r.time.now_us();
  CHECK(r.pmu.i2c_write8(0, 0x50, 8, 0, false) == NvFermiStatus::NoSpace);
  CHECK(r.time.now_us() - before >= 2'000'000);
  // Slot index wraps: put 8 went to slot 0 again.
  CHECK(clean(r.fake));
}

void memx() {
  {
    Rig r;
    CHECK(r.start() == NvFermiStatus::Ok);
    uint32_t base = 0, size = 0;
    CHECK(r.pmu.memx_buffer(&base, &size) == NvFermiStatus::Ok && base == 0x1000 && size == 0x400);
    // A head active on GF100: VBLANK is emitted with the head.
    r.bar.poke(0x610050, 2u << 8);
    r.bar.poke(0x610b40 + 0x540, 1080u << 16 | 1920u);
    const NvFermiMemxOp ops[] = {
        {NvFermiMemxOpcode::Vblank},
        {NvFermiMemxOpcode::Enter},
        {NvFermiMemxOpcode::Wr32, 0x10f300, 0x11},
        {NvFermiMemxOpcode::Wr32, 0x10f304, 0x22},
        {NvFermiMemxOpcode::Wait, 0x10f910, 0x1, 0x3, 500000},
        {NvFermiMemxOpcode::Delay, 0, 0, 0, 1000},
        {NvFermiMemxOpcode::Leave},
    };
    nvfal::NvFalconMemxResult result;
    CHECK(r.pmu.run_memx(ArrayView<const NvFermiMemxOp>(ops, 7), &result) == NvFermiStatus::Ok);
    CHECK(result.start == 0x1000 && result.elapsed_ns == 4321 && result.input == 0x77 && result.end == r.fake.exec_end);
    const auto& s = r.fake.script;
    CHECK(s.size() == 6);
    if (s.size() == 6) {
      CHECK(s[0].opcode == 6 && s[0].args == std::vector<uint32_t>{1});
      CHECK(s[1].opcode == 1 && s[1].args.empty());
      CHECK(s[2].opcode == 3 && (s[2].args == std::vector<uint32_t>{0x10f300, 0x11, 0x10f304, 0x22}));
      CHECK(s[3].opcode == 4 && (s[3].args == std::vector<uint32_t>{0x10f910, 0x3, 0x1, 500000}));
      CHECK(s[4].opcode == 5 && s[4].args == std::vector<uint32_t>{1000});
      CHECK(s[5].opcode == 2);
    }
    // 0x10a1c0 = 0x01000000 | base under mutex 3 (taken and released).
    CHECK(r.bar.writes_to(kB + 0x1c0).back() != 0 && r.fake.mutex_owner() == 0 && clean(r.fake));
    // A script larger than the buffer: NoSpace, the mutex given back.
    r.fake.script_size = 16;
    CHECK(r.pmu.run_memx(ArrayView<const NvFermiMemxOp>(ops, 7), &result) == NvFermiStatus::NoSpace && r.fake.mutex_owner() == 0);
    // Not started.
    r.pmu.stop();
    CHECK(r.pmu.run_memx(ArrayView<const NvFermiMemxOp>(ops, 7), &result) == NvFermiStatus::BadArgument);
    CHECK(r.pmu.memx_buffer(&base, &size) == NvFermiStatus::BadArgument);
  }
  {
    // GF119: VBLANK is an empty operation (15.5), so it is not emitted.
    Rig r(0xd9);
    CHECK(r.start() == NvFermiStatus::Ok);
    r.bar.poke(0x610050, 2u);
    r.bar.poke(0x610b40, 768u << 16 | 1024u);
    const NvFermiMemxOp ops[] = {{NvFermiMemxOpcode::Vblank}, {NvFermiMemxOpcode::Delay, 0, 0, 0, 10}};
    nvfal::NvFalconMemxResult result;
    CHECK(r.pmu.run_memx(ArrayView<const NvFermiMemxOp>(ops, 2), &result) == NvFermiStatus::Ok);
    CHECK(r.fake.script.size() == 1 && r.fake.script[0].opcode == 5);
  }
  // The checks.
  const NvFermiMemxOp enter{NvFermiMemxOpcode::Enter}, leave{NvFermiMemxOpcode::Leave}, delay{NvFermiMemxOpcode::Delay, 0, 0, 0, 5};
  auto check = [](std::initializer_list<NvFermiMemxOp> ops) { return nvf_memx_check(ArrayView<const NvFermiMemxOp>(ops.begin(), ops.size())); };
  CHECK(nvf_memx_check(ArrayView<const NvFermiMemxOp>()) == NvFermiStatus::BadArgument);
  CHECK(check({enter, delay, leave}) == NvFermiStatus::Ok);
  CHECK(check({leave}) == NvFermiStatus::BadArgument);
  CHECK(check({enter, enter, leave}) == NvFermiStatus::BadArgument);
  CHECK(check({enter, delay}) == NvFermiStatus::BadArgument);
  CHECK(check({{NvFermiMemxOpcode::Wr32, 0x10f302, 1}}) == NvFermiStatus::BadArgument);
  CHECK(check({{NvFermiMemxOpcode::Wait, 0x1000000, 1, 1, 1}}) == NvFermiStatus::BadArgument);
  CHECK(check({{NvFermiMemxOpcode::Wr32, 0xfffffc, 1}}) == NvFermiStatus::Ok);
  CHECK(check({{NvFermiMemxOpcode::Train}}) == NvFermiStatus::Unsupported);
  CHECK(check({{static_cast<NvFermiMemxOpcode>(0)}}) == NvFermiStatus::BadArgument);
  CHECK(check({{static_cast<NvFermiMemxOpcode>(9)}}) == NvFermiStatus::BadArgument);
}

void interrupts() {
  Rig r;
  CHECK(r.pmu.interrupt() == 0);   // not started: nothing read
  CHECK(r.start() == NvFermiStatus::Ok);
  CHECK(r.pmu.interrupt() == 0 && r.pmu.events().interrupts == 0);
  // Bit 6: an unsolicited message.
  r.fake.push_message({0x46524550, 7, 1, 2});
  CHECK(r.fake.pmc_bit() != 0);
  CHECK(r.pmu.interrupt() == 0x40);
  CHECK(r.pmu.events().messages == 1 && r.pmu.events().last_message.process == 0x46524550 && r.pmu.events().last_message.data1 == 2);
  CHECK(r.fake.pmc_bit() == 0 && r.bar.peek(kB + 0x4cc) == 1);
  // Bit 5: the access fault, 0x10a16c cleared.
  r.fake.raise_fault(0x123456, 0xdead);
  CHECK(r.pmu.interrupt() == 0x20);
  CHECK(r.pmu.events().access_faults == 1 && r.pmu.events().fault_address == 0x123456 && r.pmu.events().fault_data == 0xdead);
  CHECK(r.bar.peek(kB + 0x16c) == 0 && (r.bar.peek(kB + 0x008) & 0x20) == 0);
  // Bit 7: the MMIO trap.
  r.fake.raise_trap(0x10f300, 0x55);
  CHECK(r.pmu.interrupt() == 0x80 && r.pmu.events().mmio_traps == 1 && r.pmu.events().trap_address == 0x10f300 && r.pmu.events().trap_data == 0x55);
  CHECK(r.fake.pmc_bit() == 0 && r.pmu.started());
  // A halt (bit 4) is only seen when enabled; enabled, it takes the PMU down.
  r.fake.halt();
  CHECK(r.pmu.interrupt() == 0);
  r.bar.poke(kB + 0x018, r.bar.peek(kB + 0x018) | 0x10);
  CHECK(r.pmu.interrupt() == 0x10 && r.pmu.events().halted && !r.pmu.started());
  CHECK(r.bar.writes_to(kB + 0x014).back() == 0x60);
  CHECK(r.pmu.events().interrupts == 4 && clean(r.fake));
  // A restart clears the events.
  CHECK(r.start() == NvFermiStatus::Ok && r.pmu.events().messages == 0 && !r.pmu.events().halted);
}

}  // namespace

int main() {
  facts();
  bring_up();
  bring_up_failures();
  i2c();
  queue_full();
  memx();
  interrupts();
  return nvfermitest::report("NvFermiPmuTest");
}
