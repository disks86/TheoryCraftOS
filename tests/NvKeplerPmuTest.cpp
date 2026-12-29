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

// The Kepler PMU (docs/Hardware/Nvidia/NVE0Kepler.md 8.3) against an independent falcon model and a PMU program speaking 8.3's
// protocol (tests/FakeNvKeplerFalcon.hpp): the boot steps 1-8 in order with the IMEM tags every 64 words and the images read back, every
// refusal and timeout of the boot with the PMU left masked, the queues (mutex owners 1, 2, 3, the full queue), the interrupt of
// 8.3 "Receiving" with the routing word (a bit routed to the falcon is not the host's), the memory fault, debug print and other bits,
// MEMX scripts with merged commands and WAIT / DELAY on their own, the training result, an unsolicited message during a call, a lost
// device and the shutdown mask.
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPmu.hpp"

using namespace hardware::nv_kepler;
namespace fal = hardware::nv_falcon;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvktest::FakeNvKeplerFalcon;
using nvktest::FakeNvKeplerPmuFirmware;

namespace {

constexpr uint32_t kPmu = 0x10a000;
constexpr uint32_t kPerf = 0x46524550;

std::vector<uint8_t> words(uint32_t count, uint32_t seed) {
  std::vector<uint8_t> out;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t w = seed * 0x01000193u + i * 0x9e3779b9u;
    for (uint32_t b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>(w >> (8 * b)));
  }
  return out;
}
uint32_t word_of(const std::vector<uint8_t>& bytes, uint32_t i) {
  return uint32_t{bytes[4 * i]} | (uint32_t{bytes[4 * i + 1]} << 8) | (uint32_t{bytes[4 * i + 2]} << 16) | (uint32_t{bytes[4 * i + 3]} << 24);
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

struct Rig {
  explicit Rig(uint16_t chipset = 0x0e4)
      : chip(nvktest::chip(chipset)), bar0("bar0", nvktest::kBar0Bytes), falcon(bar0, kPmu, 0x8000, 0x8000, 4, 0, 0x2000),
        firmware(falcon, bar0), pmu(bar0, time, chip) {
    bar0.poke(0x000200, 0xffffffffu);   // 7.3: every unit enabled, the PMU among them
    bar0.poke(kPmu + 0x01c, 0x001000f8);  // the program routes bits 3, 5, 6, 7 to the host and bit 4 to itself
  }
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNvKeplerFalcon falcon;
  FakeNvKeplerPmuFirmware firmware;
  NvKeplerPmuEngine pmu;
  std::vector<uint8_t> code = words(300, 1), data = words(40, 2);
  bool boot() { return pmu.start(view(code), view(data)) == NvKeplerStatus::Ok; }
};

struct Sink final : INvKeplerPmuSink {
  std::vector<fal::NvFalconPmuMessage> got;
  void pmu_message(const fal::NvFalconPmuMessage& m) override { got.push_back(m); }
};

void boot() {
  for (const uint16_t chipset : {uint16_t{0x0e4}, uint16_t{0x0f1}, uint16_t{0x108}}) {
    Rig r(chipset);
    CHECK(r.boot() && r.pmu.started());
    // Steps 1-8 in order.
    CHECK(r.bar0.wrote_in_order({{kPmu + 0x014, 0x0000ffff},
                                 {0x000200, 0xffffdfffu},
                                 {0x000200, 0xffffffffu},
                                 {kPmu + 0x1c0, 0x01000000},
                                 {kPmu + 0x180, 0x01000000},
                                 {kPmu + 0x10c, 0},
                                 {kPmu + 0x104, 0},
                                 {kPmu + 0x100, 2},
                                 {kPmu + 0x010, 0xe0}}));
    CHECK(r.bar0.read_count(kPmu + 0x04c) >= 1);       // step 1: the idle wait
    CHECK(r.bar0.read_count(kPmu + 0x4d0) >= 1 && r.bar0.read_count(kPmu + 0x4dc) >= 1);
    CHECK(r.falcon.resets == 1 && r.falcon.starts == 1);
    // The images as uploaded, and a tag every 64 code words.
    bool same = true;
    for (uint32_t i = 0; i < 300; ++i) same &= r.falcon.imem[i] == word_of(r.code, i);
    for (uint32_t i = 0; i < 40; ++i) same &= r.falcon.dmem[i] == word_of(r.data, i);
    CHECK(same);
    CHECK(r.falcon.tags == (std::vector<uint32_t>{0, 1, 2, 3, 4}));
    CHECK(r.falcon.imem_words == 300);
    CHECK(r.pmu.send_base() == 0x800 && r.pmu.receive_base() == 0x900);
    CHECK(r.falcon.violations.empty());
  }
  {
    // A PMU that was off is not waited for (step 1 needs PMC_ENABLE bit 13).
    Rig r;
    r.bar0.poke(0x000200, 0xffffdfffu);
    CHECK(r.boot());
    CHECK(r.bar0.writes_to(kPmu + 0x014).empty() || r.bar0.writes_to(kPmu + 0x014).front() != 0xffff);
    CHECK(r.bar0.read_count(kPmu + 0x04c) == 0);
  }
}

void boot_failures() {
  {
    Rig r;
    const std::vector<uint8_t> ragged(7, 1);
    CHECK(r.pmu.start(ConstByteView(), view(r.data)) == NvKeplerStatus::BadArgument);
    CHECK(r.pmu.start(view(ragged), view(r.data)) == NvKeplerStatus::BadArgument);
    CHECK(r.pmu.start(view(r.code), view(ragged)) == NvKeplerStatus::BadArgument);
    CHECK(r.bar0.writes().empty() && !r.pmu.started());
  }
  {
    NvKeplerChip none;
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    NvKeplerPmuEngine pmu(bar0, time, none);
    const std::vector<uint8_t> code = words(4, 1);
    CHECK(pmu.start(view(code), ConstByteView()) == NvKeplerStatus::UnknownChip && bar0.writes().empty());
  }
  {
    // Step 1: the running PMU never goes idle.
    Rig r;
    r.bar0.poke(kPmu + 0x04c, 1);
    CHECK(r.pmu.start(view(r.code), view(r.data)) == NvKeplerStatus::Timeout && !r.pmu.started());
    CHECK(r.time.now_us() >= 2'000'000);
    CHECK(r.bar0.writes_to(kPmu + 0x014).back() == kNvKeplerPmuShutdownMask);
  }
  {
    // Step 3: scrubbing never ends.
    Rig r;
    r.falcon.scrub_reads = 1u << 30;
    CHECK(r.pmu.start(view(r.code), view(r.data)) == NvKeplerStatus::Timeout && r.falcon.starts == 0);
    CHECK(r.bar0.writes_to(kPmu + 0x100).empty());
  }
  {
    // Step 7: the program never publishes its queues.
    Rig r;
    r.firmware.publish = false;
    CHECK(r.pmu.start(view(r.code), view(r.data)) == NvKeplerStatus::Timeout && !r.pmu.started());
    CHECK(r.bar0.writes_to(kPmu + 0x010).empty());   // step 8 not reached
    CHECK(r.bar0.writes_to(kPmu + 0x014).back() == kNvKeplerPmuShutdownMask);
  }
  {
    // Queues outside DMEM.
    Rig r;
    r.firmware.receive_base = 0x7fc0;
    CHECK(r.pmu.start(view(r.code), view(r.data)) == NvKeplerStatus::BadFirmware && !r.pmu.started());
  }
  {
    // An image larger than IMEM.
    Rig r;
    const std::vector<uint8_t> big = words(0x8000 / 4 + 1, 3);
    CHECK(r.pmu.start(view(big), view(r.data)) == NvKeplerStatus::BadFirmware && !r.pmu.started());
    CHECK(r.falcon.starts == 0);
  }
  {
    Rig r;
    r.bar0.set_dead(true);
    CHECK(r.pmu.start(view(r.code), view(r.data)) == NvKeplerStatus::DeviceLost && !r.pmu.started());
  }
}

void memx() {
  {
    Rig r;
    CHECK(r.boot());
    const NvKeplerMemxOp script[] = {
        {NvKeplerMemxOpcode::Enter},
        {NvKeplerMemxOpcode::Wr32, 0x100000, 1},
        {NvKeplerMemxOpcode::Wr32, 0x100004, 2},
        {NvKeplerMemxOpcode::Wait, 0x100008, 0x1, 0xff, 1000},
        {NvKeplerMemxOpcode::Wait, 0x10000c, 0x0, 0xf, 2000},
        {NvKeplerMemxOpcode::Delay, 0, 500},
        {NvKeplerMemxOpcode::Vblank},
        {NvKeplerMemxOpcode::Wr32, 0x100010, 3},
        {NvKeplerMemxOpcode::Leave},
    };
    fal::NvFalconMemxResult result;
    CHECK(r.pmu.memx_run(ArrayView<const NvKeplerMemxOp>(script, 9), &result) == NvKeplerStatus::Ok);
    CHECK(result.elapsed_ns == 4321 && result.start == 0x1000 && result.end == r.firmware.script_end);
    // Merged WR32s, each WAIT and the DELAY on their own, no VBLANK on Kepler.
    const std::vector<FakeNvKeplerPmuFirmware::Command> want = {
        {1, {}},
        {3, {0x100000, 1, 0x100004, 2}},
        {4, {0x100008, 0xff, 0x1, 1000}},
        {4, {0x10000c, 0xf, 0x0, 2000}},
        {5, {500}},
        {3, {0x100010, 3}},
        {2, {}},
    };
    CHECK(r.firmware.script.size() == want.size());
    for (size_t i = 0; i < want.size() && i < r.firmware.script.size(); ++i) {
      CHECK(r.firmware.script[i].opcode == want[i].opcode && r.firmware.script[i].args == want[i].args);
    }
    // INFO(DATA) first, then EXEC with the range; the mutex 3 was taken and is free again.
    CHECK(r.firmware.received.size() == 2 && r.firmware.received[0].message == 0 && r.firmware.received[0].data0 == 0);
    CHECK(r.firmware.received[1].message == 1 && r.firmware.received[1].data0 == 0x1000 && r.firmware.received[1].data1 == r.firmware.script_end);
    bool took_three = false;
    for (const uint64_t v : r.bar0.writes_to(kPmu + 0x580)) took_three |= v == 3;
    CHECK(took_three && r.firmware.mutex_owner() == 0);
    CHECK(r.falcon.violations.empty());
  }
  {
    Rig r;
    CHECK(r.boot());
    fal::NvFalconMemxResult result;
    NvKeplerMemxOp bad[] = {{NvKeplerMemxOpcode::Enter}, {static_cast<NvKeplerMemxOpcode>(7)}};
    const uint64_t before = r.bar0.write_count();
    CHECK(r.pmu.memx_run(ArrayView<const NvKeplerMemxOp>(bad, 2), &result) == NvKeplerStatus::BadArgument);
    CHECK(r.pmu.memx_run(ArrayView<const NvKeplerMemxOp>(), &result) == NvKeplerStatus::BadArgument);
    CHECK(r.pmu.memx_run(ArrayView<const NvKeplerMemxOp>(bad, 1), nullptr) == NvKeplerStatus::BadArgument);
    CHECK(r.bar0.write_count() == before);
    // No reply: Timeout, the mutex released.
    r.firmware.answer = false;
    CHECK(r.pmu.memx_run(ArrayView<const NvKeplerMemxOp>(bad, 1), &result) == NvKeplerStatus::Timeout);
    CHECK(r.firmware.mutex_owner() == 0);
  }
  {
    // A script longer than the buffer the PMU offers.
    Rig r;
    r.firmware.script_size = 0x20;
    CHECK(r.boot());
    std::vector<NvKeplerMemxOp> ops(40, NvKeplerMemxOp{NvKeplerMemxOpcode::Wr32, 0x1000, 1});
    fal::NvFalconMemxResult result;
    CHECK(r.pmu.memx_run(ArrayView<const NvKeplerMemxOp>(ops.data(), ops.size()), &result) != NvKeplerStatus::Ok);
    CHECK(r.firmware.mutex_owner() == 0);
  }
  {
    // Training result (step 6).
    Rig r;
    CHECK(r.boot());
    for (uint32_t i = 0; i < 16; ++i) r.falcon.set_dmem_word(0x1800 + 4 * i, 0xa0000000u + i);
    uint32_t out[100] = {};
    uint32_t n = 0;
    CHECK(r.pmu.memx_train_result(ArrayView<uint32_t>(out, 100), &n) == NvKeplerStatus::Ok && n == 16);
    bool same = true;
    for (uint32_t i = 0; i < 16; ++i) same &= out[i] == 0xa0000000u + i;
    CHECK(same && out[16] == 0);
    CHECK(r.firmware.received.back().message == 0 && r.firmware.received.back().data0 == 1);
    CHECK(r.bar0.wrote_in_order({{kPmu + 0x580, 3}, {kPmu + 0x1c0, 0x02000000u | 0x1800}, {kPmu + 0x580, 0}}));
    // Fewer words wanted than the buffer holds.
    CHECK(r.pmu.memx_train_result(ArrayView<uint32_t>(out, 4), &n) == NvKeplerStatus::Ok && n == 4);
    CHECK(r.pmu.memx_train_result(ArrayView<uint32_t>(out, 4), nullptr) == NvKeplerStatus::BadArgument);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    NvKeplerPmuEngine idle(bar0, time, nvktest::chip(0xe4));
    fal::NvFalconMemxResult result;
    const NvKeplerMemxOp op{NvKeplerMemxOpcode::Enter};
    uint32_t out[2];
    uint32_t n = 0;
    fal::NvFalconPmuMessage reply;
    CHECK(idle.memx_run(ArrayView<const NvKeplerMemxOp>(&op, 1), &result) == NvKeplerStatus::BadState);
    CHECK(idle.memx_train_result(ArrayView<uint32_t>(out, 2), &n) == NvKeplerStatus::BadState);
    CHECK(idle.send({1, 2, 3, 4}) == NvKeplerStatus::BadState && idle.call({1, 2, 3, 4}, &reply) == NvKeplerStatus::BadState);
    CHECK(idle.service() == NvKeplerStatus::BadState);
  }
}

void queues() {
  {
    // An unsolicited message waiting in front of the reply goes to the sink.
    Rig r;
    Sink sink;
    r.pmu.set_sink(&sink);
    CHECK(r.boot());
    r.firmware.post({kPerf, 7, 8, 9});
    fal::NvFalconPmuMessage reply;
    CHECK(r.pmu.call({kNvKeplerMemxProcess, 0, 0, 0}, &reply) == NvKeplerStatus::Ok);
    CHECK(reply.process == kNvKeplerMemxProcess && reply.data0 == 0x1000 && reply.data1 == 0x400);
    CHECK(sink.got.size() == 1 && sink.got[0].process == kPerf && sink.got[0].data1 == 9);
    CHECK(r.falcon.violations.empty());
  }
  {
    // A full queue (the PMU stopped taking messages): eight go in, the ninth times out.
    Rig r;
    CHECK(r.boot());
    r.firmware.consume = false;
    for (uint32_t i = 0; i < 8; ++i) CHECK(r.pmu.send({kPerf, i, 0, 0}) == NvKeplerStatus::Ok);
    CHECK(r.pmu.send({kPerf, 8, 0, 0}) == NvKeplerStatus::Timeout);
    CHECK((r.bar0.peek(kPmu + 0x4a0) & 0xf) == 8);
    r.firmware.drain();
    CHECK(r.firmware.received.size() == 8 && r.firmware.received[7].message == 7);
    CHECK(r.pmu.send({kPerf, 9, 0, 0}) == NvKeplerStatus::Ok);
  }
  {
    // The mutex held by someone else.
    Rig r;
    CHECK(r.boot());
    r.firmware.hold_mutex(5);
    CHECK(r.pmu.send({kPerf, 1, 0, 0}) == NvKeplerStatus::Timeout);
    CHECK(r.firmware.received.empty());
  }
}

void interrupts() {
  Rig r;
  Sink sink;
  r.pmu.set_sink(&sink);
  CHECK(r.boot());
  uint32_t pending = 0;
  // Nothing pending: no write.
  uint64_t before = r.bar0.write_count();
  CHECK(r.pmu.service(&pending) == NvKeplerStatus::Ok && pending == 0 && r.bar0.write_count() == before);
  // Bit 4 is routed to the falcon (0x10a01c bit 20): not the host's.
  r.falcon.raise(0x10);
  CHECK(r.pmu.service(&pending) == NvKeplerStatus::Ok && pending == 0 && r.bar0.write_count() == before);
  r.bar0.poke(kPmu + 0x008, 0);
  // Messages: drained under owner 2, then 0x10a004 = 0x40.
  r.firmware.post({kPerf, 1, 2, 3});
  r.firmware.post({kPerf, 4, 5, 6});
  CHECK(r.pmu.service(&pending) == NvKeplerStatus::Ok && pending == 0x40);
  CHECK(sink.got.size() == 2 && sink.got[1].message == 4 && r.pmu.events().messages == 2);
  CHECK(r.bar0.writes_to(kPmu + 0x004).back() == 0x40 && (r.bar0.peek(kPmu + 0x008) & 0x40) == 0);
  CHECK((r.bar0.peek(kPmu + 0x4cc) & 0xf) == 2 && r.firmware.mutex_owner() == 0 && r.falcon.violations.empty());
  // A memory fault with the valid bit: recorded, 0x10a16c = 0 clears it (no 0x004 write for it).
  r.bar0.define(kPmu + 0x16c).on_write([&r](uint64_t v) {
    if (v == 0 && (r.bar0.peek(kPmu + 0x16c) & 0x80000000u) == 0) r.bar0.poke(kPmu + 0x008, r.bar0.peek(kPmu + 0x008) & ~uint64_t{0x20});
  });
  r.bar0.poke(kPmu + 0x16c, 0x80001234u);
  r.bar0.poke(kPmu + 0x168, 0x00abc000u);
  r.falcon.raise(0x20);
  before = r.bar0.writes_to(kPmu + 0x004).size();
  CHECK(r.pmu.service(&pending) == NvKeplerStatus::Ok && pending == 0x20);
  CHECK(r.pmu.events().uas_faults == 1 && r.pmu.events().last_uas_status == 0x80001234u && r.pmu.events().last_uas_address == 0x00abc000u);
  CHECK(r.bar0.writes_to(kPmu + 0x16c).back() == 0 && r.bar0.writes_to(kPmu + 0x004).size() == before);
  // Without the valid bit: step 5 acknowledges it.
  r.bar0.poke(kPmu + 0x16c, 0);
  r.falcon.raise(0x20);
  CHECK(r.pmu.service(&pending) == NvKeplerStatus::Ok && pending == 0x20);
  CHECK(r.pmu.events().uas_faults == 1 && r.pmu.events().other == 1 && r.bar0.writes_to(kPmu + 0x004).back() == 0x20);
  // Debug print and an unnamed bit (3).
  r.bar0.poke(kPmu + 0x7a0, 0x1234);
  r.bar0.poke(kPmu + 0x7a4, 0x5678);
  r.falcon.raise(0x88);
  CHECK(r.pmu.service(&pending) == NvKeplerStatus::Ok && pending == 0x88);
  CHECK(r.pmu.events().debug_prints == 1 && r.pmu.events().last_debug_address == 0x1234 && r.pmu.events().last_debug_value == 0x5678);
  CHECK(r.pmu.events().other == 2 && r.pmu.events().last_other == 0x08);
  CHECK(r.bar0.wrote_in_order({{kPmu + 0x004, 0x80}, {kPmu + 0x004, 0x08}}));
  CHECK((r.bar0.peek(kPmu + 0x008) & 0xe8) == 0);
  // No sink: counted as unclaimed.
  r.pmu.set_sink(nullptr);
  r.firmware.post({kPerf, 9, 9, 9});
  CHECK(r.pmu.service() == NvKeplerStatus::Ok && r.pmu.events().unclaimed == 1);
  // Lost device.
  r.bar0.set_dead(true);
  CHECK(r.pmu.service(&pending) == NvKeplerStatus::DeviceLost && pending == 0);
  r.bar0.set_dead(false);
  // Shutdown.
  r.pmu.stop();
  CHECK(r.bar0.writes_to(kPmu + 0x014).back() == kNvKeplerPmuShutdownMask && !r.pmu.started());
  before = r.bar0.write_count();
  r.pmu.stop();
  CHECK(r.bar0.write_count() == before);
}

}  // namespace

int main() {
  boot();
  boot_failures();
  memx();
  queues();
  interrupts();
  return nvktest::report("NvKeplerPmuTest");
}
