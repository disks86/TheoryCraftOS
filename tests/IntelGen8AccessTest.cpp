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

// The access patterns of docs/Hardware/Intel/Gen8Broadwell.md section 6 on the Gen8 GT model, checked against the document's own
// tables rather than the memory-and-submission unit's:
//  - 6.2 the forcewake domain of every row of the Cherryview range table (first, last and middle offset, and the gaps between rows),
//    the Broadwell single domain below 0x40000, the shadowed registers, the wake sequence (acknowledge 0 first, 0x00010001, acknowledge
//    1, Broadwell's GT_THREAD_STATUS wait), its timeouts, the start-up clear (0xffff0000) with the acknowledge read back, a dead GT;
//  - 6.4 / 15.2 the pcode command 0x1a: RPe from bits 15:8 of the reply, clamped into [RPn, RP0], RP1 when the mailbox fails;
//  - 6.5 the Cherryview IOSF sideband for the Punit, CCK and NC: the doorbell words, the order of the writes, busy and timeout, and the
//    Cherryview RPS limits read through it;
//  - 9.2 the Cherryview aperture exclusion: a GGTT update waits while a CPU copy through the aperture runs (Broadwell: it does not).
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <map>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Access.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"

using namespace hardware::intel_gen8;
using namespace hardware::intel_mem;
using drivertest::IntelGen8Rig;
using drivertest::RegisterModel;
namespace dl = hardware::intel_display_legacy;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr DomainMask R = domain_bit(Domain::Render), M = domain_bit(Domain::Media);

// 6.2, Cherryview: the document's table.
struct DocRange {
  uint32_t first, last;
  DomainMask domains;
};
constexpr DocRange kChvRanges[] = {
    {0x02000, 0x03fff, R},     {0x04000, 0x04fff, R | M}, {0x05200, 0x07fff, R},     {0x08000, 0x082ff, R | M},
    {0x08300, 0x084ff, R},     {0x08500, 0x085ff, R | M}, {0x08800, 0x088ff, M},     {0x09000, 0x0afff, R | M},
    {0x0b000, 0x0b47f, R},     {0x0d000, 0x0d7ff, M},     {0x0e000, 0x0e7ff, R},     {0x0f000, 0x0ffff, R | M},
    {0x12000, 0x13fff, M},     {0x1a000, 0x1bfff, M},     {0x1e800, 0x1e9ff, M},     {0x30000, 0x37fff, M},
};
constexpr uint32_t kShadowed[] = {0x2030, 0x12030, 0x1a030, 0x22030, 0xa008, 0xa00c};

void test_domain_tables() {
  IntelGen8Rig chv(0x22b0);
  for (const DocRange& r : kChvRanges) {
    const uint32_t mid = (r.first + (r.last - r.first) / 2) & ~3u;
    for (uint32_t at : {r.first, mid, r.last & ~3u}) {
      bool shadow = false;
      for (uint32_t s : kShadowed) shadow |= s == at;
      CHECK(chv.uncore.read_domains(at) == r.domains);
      if (!shadow) CHECK(chv.uncore.write_domains(at) == r.domains);
    }
  }
  // Anything not listed needs no forcewake.
  for (uint32_t at : {0x0u, 0x1ffcu, 0x5000u, 0x51fcu, 0x8600u, 0x8700u, 0x8900u, 0xb480u, 0xc000u, 0xd800u, 0xe800u, 0x10000u, 0x11ffcu,
                      0x14000u, 0x1c000u, 0x1e7fcu, 0x1ea00u, 0x22000u, 0x38000u, 0x40000u, 0x44200u, 0x1300b0u})
    CHECK(chv.uncore.read_domains(at) == 0);
  IntelGen8Rig bdw(0x1616);
  for (uint32_t at : {0x0u, 0x2000u, 0x12000u, 0x22000u, 0x1a000u, 0x3fffcu}) CHECK(bdw.uncore.read_domains(at) == R);
  for (uint32_t at : {0x40000u, 0x44200u, 0x101008u, 0x138124u, 0x145998u}) CHECK(bdw.uncore.read_domains(at) == 0);
  // Shadowed: a write needs no well, a read still does.
  for (uint32_t s : kShadowed) {
    CHECK(bdw.uncore.write_domains(s) == 0);
    CHECK(chv.uncore.write_domains(s) == 0);
    CHECK(bdw.uncore.read_domains(s) == R);
  }
  CHECK(bdw.fw.domains() == R);
  CHECK(chv.fw.domains() == (R | M));
}

void test_wake_sequence() {
  // Broadwell: request 0xa188, acknowledge 0x130044, then the thread status.
  IntelGen8Rig bdw(0x1616);
  ForcewakeRegisters fr;
  CHECK(bdw.fw.registers_of(Domain::Render, &fr) && fr.request == 0xa188 && fr.ack == 0x130044);
  uint32_t value = 0;
  bdw.gt.regs.poke(0x2000 + 0x9c, 0x1234);
  CHECK(bdw.uncore.read32(0x209c, &value) && value == 0x1234);
  const auto acc = bdw.gt.regs.accesses();
  // ack read (expecting 0), request write, ack read (expecting 1), thread status read, then the access.
  int step = 0;
  for (const auto& a : acc) {
    if (step == 0 && !a.write && a.offset == 0x130044) step = 1;
    else if (step == 1 && a.write && a.offset == 0xa188 && a.value == 0x00010001u) step = 2;
    else if (step == 2 && !a.write && a.offset == 0x130044) step = 3;
    else if (step == 3 && !a.write && a.offset == 0x13805c) step = 4;
    else if (step == 4 && !a.write && a.offset == 0x209c) step = 5;
  }
  CHECK(step == 5);
  bdw.fw.put_now(R);   // the uncore keeps its own references balanced; the hold is released here
  // Cherryview: both wells for a render+media register, no thread status.
  IntelGen8Rig chv(0x22b0);
  CHECK(chv.fw.registers_of(Domain::Render, &fr) && fr.request == 0x1300b0 && fr.ack == 0x1300b4);
  CHECK(chv.fw.registers_of(Domain::Media, &fr) && fr.request == 0x1300b8 && fr.ack == 0x1300bc);
  CHECK(chv.uncore.read32(0x4000, &value));
  CHECK(chv.gt.regs.writes_to(0x1300b0).size() == 1 && chv.gt.regs.writes_to(0x1300b0)[0] == 0x00010001u);
  CHECK(chv.gt.regs.writes_to(0x1300b8).size() == 1 && chv.gt.regs.writes_to(0x1300b8)[0] == 0x00010001u);
  CHECK(chv.gt.regs.read_count(0x13805c) == 0);
  // A render-only register on Cherryview wakes only the render well.
  IntelGen8Rig chv2(0x22b0);
  CHECK(chv2.uncore.read32(0x2000, &value));
  CHECK(chv2.gt.regs.writes_to(0x1300b8).empty());
  // A shadowed write: no well woken.
  IntelGen8Rig sh(0x1616);
  CHECK(sh.uncore.write32(0x2030, 0x100));
  CHECK(sh.gt.regs.writes_to(0xa188).empty());
  CHECK(sh.gt.regs.writes_to(0x2030).size() == 1);
}

void test_wake_failures() {
  // The well never acknowledges: 50 ms, the request withdrawn, nothing accessed.
  IntelGen8Rig a(0x1616);
  a.gt.wells_answer = false;
  uint32_t value = 0xdead;
  CHECK(!a.uncore.read32(0x2000, &value));
  CHECK(value == 0xdead);
  CHECK(a.gt.regs.read_count(0x2000) == 0);
  CHECK(a.time.total_delay_us() >= 50'000);
  CHECK(a.gt.regs.writes_to(0xa188).back() == 0x00010000u);
  // Broadwell: the GT thread stays busy past 5 ms.
  IntelGen8Rig b(0x1616);
  b.gt.regs.define(0x13805c).reset_value(0x7);
  b.gt.regs.reset();
  CHECK(!b.uncore.read32(0x2000, &value));
  CHECK(b.time.total_delay_us() >= 5'000 && b.time.total_delay_us() < 50'000);
  CHECK(b.gt.regs.writes_to(0xa188).back() == 0x00010000u);
  CHECK(b.gt.regs.read_count(0x2000) == 0);
}

void test_start() {
  for (uint16_t id : {uint16_t{0x1616}, uint16_t{0x22b0}}) {
    IntelGen8Rig rig(id);
    CHECK(gen8_start_register_access(rig.uncore) == MemStatus::Ok);
    for (uint32_t d = 0; d < kDomainCount; ++d) {
      ForcewakeRegisters r;
      if (!rig.fw.registers_of(static_cast<Domain>(d), &r)) continue;
      const auto w = rig.gt.regs.writes_to(r.request);
      CHECK(w.size() == 1 && w[0] == 0xffff0000u);
      CHECK(rig.gt.regs.read_count(r.ack) >= 1);
    }
    if (rig.info.platform == Gen8Platform::Cherryview) {
      // GTFIFOCTL bits 12 and 11 (7 step 2).
      const auto w = rig.gt.regs.writes_to(0x120008);
      CHECK(!w.empty() && (w.back() & ((1u << 12) | (1u << 11))) == ((1u << 12) | (1u << 11)));
    } else {
      CHECK(rig.gt.regs.writes_to(0x120008).empty());   // Gen8 has no GT FIFO
    }
    IntelGen8Rig dead(id);
    dead.gt.regs.set_dead(true);
    CHECK(gen8_start_register_access(dead.uncore) == MemStatus::Dead);
  }
}

// ---------------------------------------------------------------- pcode 0x1a

struct PcodeModel {
  RegisterModel& regs;
  uint32_t reply = 0;
  bool answer = true;     // false: the busy bit never clears
  uint32_t commands_1a = 0;
  explicit PcodeModel(RegisterModel& r) : regs(r) {
    regs.define(0x138124).on_write([this](uint64_t v) {
      if ((v & (1u << 31)) == 0 || !answer) return;
      const uint32_t cmd = static_cast<uint32_t>(v) & 0xFF;
      if (cmd == kPcodeReadEfficientFrequency) {
        ++commands_1a;
        regs.poke(0x138128, reply);
        regs.poke(0x138124, 0);   // done, status 0
      } else {
        regs.poke(0x138124, 1);   // illegal command
      }
    });
  }
};

void test_pcode_rpe() {
  struct Case {
    uint32_t reply, expected;
  };
  // RP_STATE_CAP: RP0 0x16 (1100 MHz), RP1 0x0c, RPn 0x06.
  const uint32_t cap = 0x16u | (0x0cu << 8) | (0x06u << 16);
  const Case cases[] = {{0x0a00, 0x0a}, {0x2000, 0x16}, {0x0300, 0x06}, {0x0cff, 0x0c}};
  for (const Case& c : cases) {
    IntelGen8Rig rig(0x1616);
    PcodeModel model(rig.gt.regs);
    model.reply = c.reply;
    rig.gt.regs.poke(0x145998, cap);
    IntelMemPcode pcode(rig.gt.regs, rig.time, rig.device);
    IntelMemRps rps(rig.uncore, &pcode, nullptr, gen8_rps_config(rig.info, 24, nullptr));
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(model.commands_1a == 1);
    CHECK(rps.limits().rp0 == 0x16 && rps.limits().rp1 == 0x0c && rps.limits().rpn == 0x06);
    CHECK(rps.limits().efficient == c.expected);
    // Data 0 went in as 0 (6.4 step 2), the mailbox word carried bit 31 and the command.
    const auto mb = rig.gt.regs.writes_to(0x138124);
    CHECK(!mb.empty() && mb[0] == (0x80000000u | kPcodeReadEfficientFrequency));
    CHECK(rig.gt.regs.writes_to(0x138128).size() >= 1 && rig.gt.regs.writes_to(0x138128)[0] == 0);
  }
  // The mailbox never answers: RPe is RP1, and the failure is counted.
  IntelGen8Rig rig(0x1616);
  PcodeModel model(rig.gt.regs);
  model.answer = false;
  rig.gt.regs.poke(0x145998, cap);
  IntelMemPcode pcode(rig.gt.regs, rig.time, rig.device);
  IntelMemRps rps(rig.uncore, &pcode, nullptr, gen8_rps_config(rig.info, 24, nullptr));
  CHECK(rps.read_limits() == MemStatus::Ok);
  CHECK(rps.limits().efficient == 0x0c);
  CHECK(rps.pcode_failures() >= 1);
  // The clock of the intervals is the 12.5 MHz timestamp.
  CHECK(gen8_rps_config(rig.info, 24, nullptr).clock.hz() == 12'500'000);
}

// ---------------------------------------------------------------- 6.5

struct SidebandModel {
  RegisterModel& regs;
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> units;   // (port, address) -> value
  std::vector<uint32_t> doorbells;
  bool answer = true;
  explicit SidebandModel(RegisterModel& r) : regs(r) {
    regs.define(0x182100).on_write([this](uint64_t v) {
      const uint32_t word = static_cast<uint32_t>(v);
      doorbells.push_back(word);
      if (!answer || (word & 1u) == 0) return;
      const uint32_t opcode = (word >> 16) & 0xFF, port = (word >> 8) & 0xFF;
      const uint32_t address = static_cast<uint32_t>(regs.peek(0x182108));
      if (opcode == 0x06 || opcode == 0x00) regs.poke(0x182104, units[{port, address}]);
      else units[{port, address}] = static_cast<uint32_t>(regs.peek(0x182104));
      regs.poke(0x182100, word & ~1u);
    });
  }
};

void test_sideband() {
  IntelGen8Rig rig(0x22b0);
  SidebandModel model(rig.gt.regs);
  dl::Sideband transport(rig.gt.regs, rig.time);
  IntelGen8Sideband sideband(transport);
  model.units[{0x04, 0x136}] = 0x11223344;
  uint32_t value = 0;
  CHECK(sideband.read(IIntelMemSideband::Unit::Punit, 0x136, &value) && value == 0x11223344);
  CHECK(model.doorbells.back() == 0x000604f1u);   // devfn 0, opcode 0x06, port 0x04, byte enables 0xf, busy
  // Address first, then data (0 for a read), then the doorbell.
  CHECK(rig.gt.regs.wrote_in_order({{0x182108, 0x136}, {0x182104, 0}, {0x182100, 0x000604f1u}}));
  CHECK(sideband.write(IIntelMemSideband::Unit::Cck, 0x67, 0x1f));
  CHECK(model.doorbells.back() == 0x000714f1u);
  CHECK((model.units[{0x14, 0x67}]) == 0x1f);
  CHECK(rig.gt.regs.wrote_in_order({{0x182108, 0x67}, {0x182104, 0x1f}, {0x182100, 0x000714f1u}}));
  CHECK(sideband.read(IIntelMemSideband::Unit::Nc, 0x1c, &value));
  CHECK(model.doorbells.back() == 0x000611f1u);
  CHECK(sideband.last_status() == dl::SidebandStatus::Ok);
  // Busy before the request for longer than 5 ms: nothing sent.
  rig.gt.regs.poke(0x182100, 1);
  const size_t before = model.doorbells.size();
  CHECK(!sideband.read(IIntelMemSideband::Unit::Punit, 0x136, &value));
  CHECK(model.doorbells.size() == before);
  CHECK(sideband.last_status() == dl::SidebandStatus::Busy);
  // Sent, never completed: 10 ms.
  rig.gt.regs.poke(0x182100, 0);
  model.answer = false;
  CHECK(!sideband.write(IIntelMemSideband::Unit::Punit, 0xd4, 0x80));
  CHECK(sideband.last_status() == dl::SidebandStatus::Timeout);
  CHECK(IntelGen8Sideband::unit_of(IIntelMemSideband::Unit::Cck).port == 0x14);
}

void test_cherryview_limits() {
  struct Case {
    uint32_t eus, shift;
  };
  for (const Case c : {Case{8, 24}, Case{12, 16}, Case{16, 8}, Case{14, 8}}) {
    IntelGen8Rig rig(0x22b0);
    SidebandModel model(rig.gt.regs);
    dl::Sideband transport(rig.gt.regs, rig.time);
    IntelGen8Sideband sideband(transport);
    model.units[{0x04, 0x136}] = (0xa0u << c.shift) | 0x60u;   // RP0 in the field of the EU count, RP1 in 7:0
    model.units[{0x04, 0xdf}] = 0x7a00u;                        // RPe bits 15:8
    model.units[{0x04, 0x137}] = 0x2400u;                       // RPn bits 15:8
    model.units[{0x04, 0xd8}] = 1u << 4;                        // GPLL enabled
    // CCK: HPLL VCO index 1 (1600 MHz), CZ divider 4, GPLL divider 3.
    model.units[{0x14, 0x08}] = 1;
    model.units[{0x14, 0x62}] = (4u << 8) | 4u;
    model.units[{0x14, 0x67}] = (3u << 8) | 3u;
    IntelMemRps rps(rig.uncore, nullptr, nullptr, gen8_rps_config(rig.info, c.eus, &sideband));
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.limits().rp0 == 0xa0);
    CHECK(rps.limits().rp1 == 0x60);
    CHECK(rps.limits().efficient == 0x7a);
    CHECK(rps.limits().rpn == 0x24);
  }
}

// ---------------------------------------------------------------- 9.2

struct GgttRig {
  IntelGen8Rig rig;
  RegisterModel gtt{"gtt", 64 * 8};
  RegisterModel aperture{"aperture", 64 * 4096};
  drivertest::DmaArena arena{1u << 20};
  IntelMemTlb tlb;
  IntelMemGgtt ggtt;
  explicit GgttRig(uint16_t id) : rig(id), tlb(rig.uncore), ggtt(gtt, rig.uncore, tlb, arena) {
    for (uint32_t i = 0; i < 64; ++i) gtt.define(i * 8).width(8);
    GgttConfig config;
    config.entries = 64;
    config.mappable_bytes = 64 * 4096;
    config.scratch_bus = 0x1000;
    config.wc_mapping = true;
    CHECK(ggtt.initialize(config) == MemStatus::Ok);
  }
};

// While the aperture copy runs (inside the model's write hook), another thread binds GGTT entries. Returns whether the bind finished
// before the copy did.
bool bind_finished_during_copy(GgttRig& g) {
  uint64_t address = 0;
  GgttPlacement placement;
  CHECK(g.ggtt.allocate(4096, placement, &address) == MemStatus::Ok);
  std::atomic<bool> done{false};
  std::atomic<bool> seen_during{false};
  std::thread binder;
  bool started = false;
  g.aperture.define(0).on_write([&](uint64_t) {
    if (started) return;
    started = true;
    binder = std::thread([&] {
      const uint64_t page = 0x5000;
      CHECK(g.ggtt.bind(address, ArrayView<const uint64_t>(&page, 1), CacheLevel::Cached) == MemStatus::Ok);
      done = true;
    });
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    while (!done && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    seen_during = done.load();
  });
  IntelGen8Aperture aperture(g.aperture, g.ggtt);
  const uint8_t bytes[6] = {1, 2, 3, 4, 5, 6};
  CHECK(aperture.write(0, ConstByteView(bytes, sizeof bytes)) == MemStatus::Ok);
  if (binder.joinable()) binder.join();
  CHECK(done);
  return seen_during;
}

void test_aperture() {
  {
    GgttRig chv(0x22b0);
    CHECK(chv.ggtt.serialize_with_aperture());
    CHECK(!bind_finished_during_copy(chv));   // the update waited for the copy
  }
  {
    GgttRig bdw(0x1616);
    CHECK(!bdw.ggtt.serialize_with_aperture());
    CHECK(bind_finished_during_copy(bdw));
  }
  // The copy itself: dwords where aligned, bytes at the edges, the window checked.
  GgttRig g(0x1616);
  IntelGen8Aperture aperture(g.aperture, g.ggtt);
  const uint8_t bytes[7] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
  RegisterModel& a = g.aperture;
  a.define(0x101).width(1);
  a.define(0x102).width(1);
  a.define(0x103).width(1);
  a.define(0x108).width(1);
  CHECK(aperture.write(0x101, ConstByteView(bytes, sizeof bytes)) == MemStatus::Ok);
  CHECK(a.wrote_in_order({{0x101, 0x11}, {0x102, 0x22}, {0x103, 0x33}, {0x104, 0x77665544u}}));
  uint8_t back[7] = {};
  CHECK(aperture.read(0x101, ByteView(back, sizeof back)) == MemStatus::Ok);
  for (uint32_t i = 0; i < 7; ++i) CHECK(back[i] == bytes[i]);
  CHECK(aperture.write(64 * 4096 - 2, ConstByteView(bytes, 4)) == MemStatus::BadArgument);
  CHECK(aperture.read(~uint64_t{0}, ByteView(back, 1)) == MemStatus::BadArgument);
  CHECK(a.violations().empty());
}

}  // namespace

int main() {
  test_domain_tables();
  test_wake_sequence();
  test_wake_failures();
  test_start();
  test_pcode_rpe();
  test_sideband();
  test_cherryview_limits();
  test_aperture();
  if (g_failed) {
    printf("IntelGen8AccessTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8AccessTest: all passed\n");
  return 0;
}
