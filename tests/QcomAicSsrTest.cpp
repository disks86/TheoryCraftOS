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

// Host test of subsystem restart (docs/Hardware/Qualcomm/CloudAi100.md 15.4) through the real MHI host controller and data path, against the MHI,
// SSR and DMA Bridge models: the event sequence and the DBC states (BEFORE_SHUTDOWN releases the DBC and puts it under SSR, AFTER_POWER_UP sets it
// IDLE), the answers, the drop rules, a crash dump read table first and region by region in chunks, its file layout, publish and discard, every
// refusal of an offer, every failure that resets the SoC, AFTER_POWER_UP during a dump, the decoders on truncated input, and allocation failure
// at every index. Single-threaded (tests/KernelStubs.cpp).
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeQcomAicBench.hpp"
#include "FakeQcomAicDbc.hpp"
#include "FakeQcomAicSsr.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicSsr.hpp"

using namespace hardware::qcom_aic;
namespace driver = hardware::driver;
using drivertest::FakeQcomAicDbc;
using drivertest::FakeQcomAicSsr;
using drivertest::QcomAicBench;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Rig {
  QcomAicBench bench;
  FakeQcomAicSsr device;
  FakeQcomAicDbc dbcm;
  QcomAicDataPath data;
  QcomAicDumpBuffer dumps;
  std::unique_ptr<QcomAicSsr> ssr;
  bool ok = false;

  explicit Rig(bool with_sink = true, uint64_t dump_limit = 16 * 1024 * 1024)
      : device(bench.model), dbcm(bench.arena), data(dbcm.regs, bench.time, bench.arena), dumps(bench.arena, dump_limit) {
    data.set_online(true);
    ssr = std::make_unique<QcomAicSsr>(bench.mhi, data, bench.arena, with_sink ? &dumps : nullptr);
    bench.router.bind(reg::kChannelSsr, ssr.get());
    ok = bench.up({reg::kChannelSsr}) && ssr->open() == MhiStatus::Ok;
  }
  void deliver(const Bytes& m) {
    device.send(m);
    bench.pump();
  }
  bool assign(uint32_t dbc, uint32_t client) {
    driver::DmaBuffer queue;
    dbc::QueueLayout layout;
    return data.allocate_queue(16, &queue, &layout) == DataStatus::Ok &&
           data.install(dbc, client, static_cast<driver::DmaBuffer&&>(queue), layout) == DataStatus::Ok;
  }
  bool clean(int line) {
    bool good = bench.clean(line);
    for (const auto* list : {&device.violations, &dbcm.violations}) {
      for (const std::string& v : *list) {
        printf("FAILED line %d: model violation: %s\n", line, v.c_str());
        good = false;
      }
    }
    return good;
  }
};

Bytes pattern(size_t n, uint8_t seed) {
  Bytes v(n);
  for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 11 + (i >> 10));
  return v;
}
uint64_t q(const Bytes& b, size_t at) { return FakeQcomAicSsr::qword(b, at); }

// The card side of a dump: a table at 0x8000'0000 listing regions at 0x9000'0000 (`a` bytes) and 0xA000'0000 (`b` bytes).
Bytes setup_dump(Rig& r, uint64_t a, uint64_t b) {
  Bytes table = FakeQcomAicSsr::table_entry(0x9000'0000, a, "first region", "first.bin");
  const Bytes second = FakeQcomAicSsr::table_entry(0xA000'0000, b, "second", "second.bin");
  table.insert(table.end(), second.begin(), second.end());
  r.device.memory[0x8000'0000] = table;
  r.device.memory[0x9000'0000] = pattern(a, 1);
  r.device.memory[0xA000'0000] = pattern(b, 2);
  return table;
}
void to_before_power_up(Rig& r, uint32_t dbc) {
  for (uint32_t e : {ssr::kBeforeShutdown, ssr::kAfterShutdown, ssr::kBeforePowerUp}) r.deliver(FakeQcomAicSsr::event(dbc, e));
}

// --------------------------------------------------------------------------------------------------------------------------------------------------

void test_decoders() {
  const Bytes header = FakeQcomAicSsr::event(3, 0x10);
  ssr::Header h;
  CHECK(ssr::decode_header(ConstByteView(header.data(), header.size()), &h) && h.command == 0x100 && h.length == 16 && h.dbc_id == 3);
  for (size_t n = 0; n < 12; ++n) CHECK(!ssr::decode_header(ConstByteView(header.data(), n), &h));
  const Bytes entry = FakeQcomAicSsr::table_entry(0x1234, 0x99, "01234567890123456789", "file");
  ssr::TableEntry e;
  CHECK(ssr::decode_table_entry(ConstByteView(entry.data(), entry.size()), &e) && e.base == 0x1234 && e.bytes == 0x99 &&
        strcmp(e.description, "01234567890123456789") == 0 && strcmp(e.file_name, "file") == 0);
  for (size_t n = 0; n < 64; ++n) CHECK(!ssr::decode_table_entry(ConstByteView(entry.data(), n), &e));
}

void test_events() {
  Rig r;
  CHECK(r.ok);
  CHECK(r.assign(3, 7) && r.data.owned_by(3, 7) && r.data.state(3) == DbcState::Assigned);
  r.deliver(FakeQcomAicSsr::event(3, ssr::kBeforeShutdown));
  CHECK(r.data.state(3) == DbcState::BeforeShutdown && r.data.under_ssr(3) && !r.data.owned_by(3, 7) && !r.data.has_queue(3));
  r.deliver(FakeQcomAicSsr::event(3, ssr::kAfterShutdown));
  CHECK(r.data.state(3) == DbcState::AfterShutdown && r.data.under_ssr(3));
  r.deliver(FakeQcomAicSsr::event(3, ssr::kBeforePowerUp));
  CHECK(r.data.state(3) == DbcState::BeforePowerUp);
  r.deliver(FakeQcomAicSsr::event(3, ssr::kAfterPowerUp));
  CHECK(r.data.state(3) == DbcState::Idle && !r.data.under_ssr(3));
  CHECK((r.device.event_answers == std::vector<uint32_t>{2, 4, 8, 0x10}));
  for (const Bytes& m : r.device.host_messages) CHECK(FakeQcomAicSsr::word(m, 8) == 3 && m.size() == 16);
  // An unknown event and a NACK from the device are answered NACK; the state does not move.
  r.deliver(FakeQcomAicSsr::event(4, 0x40));
  r.deliver(FakeQcomAicSsr::event(4, ssr::kNack));
  CHECK(r.device.event_answers.size() == 6 && r.device.event_answers[4] == 1 && r.device.event_answers[5] == 1 && r.data.state(4) == DbcState::Idle);
  // Dropped: DBC 16, a length above 32, a header longer than the message, an unknown command, a stray read response.
  const uint32_t answers = static_cast<uint32_t>(r.device.host_messages.size());
  r.deliver(FakeQcomAicSsr::event(16, ssr::kBeforeShutdown));
  Bytes long_event = FakeQcomAicSsr::event(2, ssr::kBeforeShutdown);
  long_event[4] = 33;
  long_event.resize(33, 0);
  r.deliver(long_event);
  Bytes short_event = FakeQcomAicSsr::event(2, ssr::kBeforeShutdown);
  short_event.resize(14);
  r.deliver(short_event);
  Bytes unknown = FakeQcomAicSsr::event(2, ssr::kBeforeShutdown);
  unknown[0] = 0x55;
  r.deliver(unknown);
  Bytes stray;
  for (uint32_t w : {0x008u, 20u, 2u, 0u, 0u}) FakeQcomAicSsr::put32(stray, w);
  r.deliver(stray);
  CHECK(r.device.host_messages.size() == answers && r.ssr->counters().dropped == 5 && r.data.state(2) == DbcState::Idle);
  // The receive buffer is posted again after every message.
  for (int i = 0; i < 20; ++i) r.deliver(FakeQcomAicSsr::event(5, ssr::kAfterShutdown));
  CHECK(r.device.event_answers.size() == 26 && r.device.waiting() == 0);
  CHECK(r.ssr->counters().events == 26 && r.ssr->counters().nacks == 2);
  r.ssr->close();
  CHECK(r.clean(__LINE__));
}

void test_dump() {
  Rig r;
  CHECK(r.ok);
  const uint64_t dev0 = r.bench.arena.live_device_allocations();
  const uint64_t a = 150'000, b = 10;
  const Bytes table = setup_dump(r, a, b);
  to_before_power_up(r, 9);
  r.deliver(FakeQcomAicSsr::offer(9, 0x8000'0000, table.size()));
  CHECK(r.device.info_answers == std::vector<uint32_t>{0});
  CHECK(!r.ssr->dumping() && r.dumps.has_dump() && r.ssr->counters().dumps_published == 1);
  // Reads: the table, then the first region in chunks of 64 KiB - 16, then the second; every one for DBC 9.
  const uint64_t chunk = QcomAicSsr::kReadChunkBytes;
  std::vector<FakeQcomAicSsr::Read> want = {{9, 0x8000'0000, table.size()}};
  for (uint64_t at = 0; at < a; at += chunk) want.push_back({9, 0x9000'0000 + at, a - at < chunk ? a - at : chunk});
  want.push_back({9, 0xA000'0000, b});
  CHECK(r.device.reads.size() == want.size());
  for (size_t i = 0; i < want.size() && i < r.device.reads.size(); ++i)
    CHECK(r.device.reads[i].dbc == want[i].dbc && r.device.reads[i].address == want[i].address && r.device.reads[i].bytes == want[i].bytes);
  CHECK(r.device.done_requests == 1);
  // The file (15.4): header, table, regions.
  ByteBuffer file(r.bench.arena);
  CHECK(r.dumps.copy_last(file));
  Bytes f(file.view().data(), file.view().data() + file.size());
  CHECK(f.size() == 32 + table.size() + a + b);
  if (f.size() == 32 + table.size() + a + b) {
    CHECK(q(f, 0) == 0x1234567890abcdefull && q(f, 8) == 1 && q(f, 16) == f.size() && q(f, 24) == table.size());
    CHECK(Bytes(f.begin() + 32, f.begin() + 32 + static_cast<long>(table.size())) == table);
    CHECK(Bytes(f.begin() + 32 + static_cast<long>(table.size()), f.end() - static_cast<long>(b)) == r.device.memory[0x9000'0000]);
    CHECK(Bytes(f.end() - static_cast<long>(b), f.end()) == r.device.memory[0xA000'0000]);
  }
  // The small buffer is back: events are handled again; the large one was freed.
  r.deliver(FakeQcomAicSsr::event(9, ssr::kAfterPowerUp));
  CHECK(r.data.state(9) == DbcState::Idle && r.device.event_answers.back() == ssr::kAfterPowerUp);
  CHECK(r.bench.arena.live_device_allocations() == dev0);

  // DONE_RSP with a nonzero ret: discarded (the last published one stays).
  r.device.done_ret = 1;
  to_before_power_up(r, 9);
  r.deliver(FakeQcomAicSsr::offer(9, 0x8000'0000, table.size()));
  CHECK(r.ssr->counters().dumps_discarded == 1 && r.dumps.complete_dumps() == 1 && r.dumps.abandoned_dumps() == 1);
  CHECK(r.clean(__LINE__));
}

void test_refused_offers() {
  Rig r;
  CHECK(r.ok);
  const Bytes table = setup_dump(r, 100, 100);
  r.deliver(FakeQcomAicSsr::offer(9, 0x8000'0000, table.size()));    // not in BEFORE_POWER_UP
  to_before_power_up(r, 9);
  r.deliver(FakeQcomAicSsr::offer(9, 0x8000'0000, 0));               // empty table
  r.deliver(FakeQcomAicSsr::offer(9, 0x8000'0000, 65));              // not a multiple of 64
  r.deliver(FakeQcomAicSsr::offer(9, 0x8000'0000, QcomAicSsr::kMaxTableBytes + 64));
  r.deliver(FakeQcomAicSsr::offer(8, 0x8000'0000, table.size()));    // another DBC, not under SSR
  CHECK((r.device.info_answers == std::vector<uint32_t>{1, 1, 1, 1, 1}) && r.device.reads.empty() && r.ssr->counters().dumps_refused == 5);
  Rig none(false);
  CHECK(none.ok);
  setup_dump(none, 100, 100);
  to_before_power_up(none, 9);
  none.deliver(FakeQcomAicSsr::offer(9, 0x8000'0000, 128));          // no sink
  CHECK(none.device.info_answers == std::vector<uint32_t>{1});
  // A second offer while a dump is read is refused.
  Rig busy;
  CHECK(busy.ok);
  setup_dump(busy, 100, 100);
  to_before_power_up(busy, 9);
  busy.device.read_override[0] = Bytes();   // the first read gets no answer: the dump stays in progress
  busy.deliver(FakeQcomAicSsr::offer(9, 0x8000'0000, 128));
  CHECK(busy.ssr->dumping() && busy.ssr->dump_dbc() == 9);
  busy.deliver(FakeQcomAicSsr::event(9, ssr::kAfterPowerUp));        // AFTER_POWER_UP while it downloads: abandoned, NACK
  CHECK(!busy.ssr->dumping() && busy.device.event_answers.back() == ssr::kNack && busy.data.state(9) == DbcState::BeforePowerUp);
  CHECK(busy.ssr->counters().dumps_abandoned == 1 && busy.bench.model.soc_resets == 0);
  // The events after it still arrive in the large buffer that stayed posted, then in the small one.
  busy.deliver(FakeQcomAicSsr::event(9, ssr::kAfterPowerUp));
  busy.deliver(FakeQcomAicSsr::event(9, ssr::kAfterShutdown));
  CHECK(busy.device.event_answers.back() == ssr::kAfterShutdown && busy.data.state(9) == DbcState::AfterShutdown);
  busy.device.violations.clear();   // the unanswered read was the test's doing
  CHECK(r.clean(__LINE__) && none.clean(__LINE__) && busy.clean(__LINE__));
}

void test_failures_reset_the_soc() {
  // Each case breaks one rule; the dump is abandoned and the SoC reset (15.6).
  for (int c = 0; c < 6; ++c) {
    Rig r(true, c == 5 ? 64 : 16 * 1024 * 1024);
    CHECK(r.ok);
    Bytes table = setup_dump(r, 1000, 100);
    if (c == 0) {   // the read answer names another DBC
      Bytes bad;
      for (uint32_t w : {0x008u, 16u + 128u, 4u, 0u}) FakeQcomAicSsr::put32(bad, w);
      bad.insert(bad.end(), table.begin(), table.end());
      r.device.read_override[0] = bad;
    } else if (c == 1) {   // more data than asked for
      Bytes bad;
      for (uint32_t w : {0x008u, 16u + 200u, 9u, 0u}) FakeQcomAicSsr::put32(bad, w);
      bad.resize(16 + 200, 0);
      r.device.read_override[0] = bad;
    } else if (c == 2) {   // no data at all
      Bytes bad;
      for (uint32_t w : {0x008u, 16u, 9u, 0u}) FakeQcomAicSsr::put32(bad, w);
      r.device.read_override[0] = bad;
    } else if (c == 3) {   // a table entry of length 0
      table = FakeQcomAicSsr::table_entry(0x9000'0000, 0, "empty", "e");
      r.device.memory[0x8000'0000] = table;
    } else if (c == 4) {   // a length above the buffer
      Bytes bad;
      for (uint32_t w : {0x008u, 65537u, 9u, 0u}) FakeQcomAicSsr::put32(bad, w);
      bad.resize(40, 0);
      r.device.read_override[1] = bad;
    }   // c == 5: the sink refuses the size (limit 64 bytes)
    to_before_power_up(r, 9);
    r.deliver(FakeQcomAicSsr::offer(9, 0x8000'0000, table.size()));
    if (!(r.bench.model.soc_resets == 1 && r.ssr->counters().dumps_failed == 1 && !r.ssr->dumping())) printf("case %d\n", c);
    CHECK(r.bench.model.soc_resets == 1 && r.ssr->counters().dumps_failed == 1 && !r.ssr->dumping() && !r.dumps.has_dump());
    r.device.violations.clear();
  }
}

void test_out_of_memory() {
  for (uint32_t k = 0;; ++k) {
    Rig r;
    CHECK(r.ok);
    const Bytes table = setup_dump(r, 70'000, 5);
    to_before_power_up(r, 9);
    const uint64_t dev0 = r.bench.arena.live_device_allocations();
    r.bench.arena.fail_after(k);
    r.deliver(FakeQcomAicSsr::offer(9, 0x8000'0000, table.size()));
    r.bench.arena.fail_after(UINT32_MAX);
    const QcomAicSsr::Counters c = r.ssr->counters();
    CHECK(!r.ssr->dumping());
    CHECK(c.dumps_published + c.dumps_refused + c.dumps_failed == 1);
    // Events work afterwards whatever happened.
    if (r.bench.model.soc_resets == 0) {
      r.deliver(FakeQcomAicSsr::event(9, ssr::kAfterPowerUp));
      CHECK(r.data.state(9) == DbcState::Idle);
      CHECK(r.bench.arena.live_device_allocations() == dev0);
    }
    r.device.violations.clear();
    if (c.dumps_published == 1) break;
    if (k > 200) {
      CHECK(false);
      break;
    }
  }
}

// Every truncated prefix and every bit flip of what the device sends: an SSR event, a dump offer, the table's read answer, a region's read
// answer and DONE_RSP. Nothing may crash or read outside a buffer; every host message still follows 15.4 (the model's checks); a dump ends in
// exactly one way (published, discarded, failed with a SoC reset, refused or still waiting for an answer that never comes) and, once it has
// ended, the host answers events again and holds no more device memory than before the offer.
void test_malformed() {
  struct Stage {
    const char* name;
    int which;   // 0 event, 1 offer, 2 table answer, 3 region answer, 4 DONE_RSP
  };
  const Stage stages[] = {{"event", 0}, {"offer", 1}, {"table answer", 2}, {"region answer", 3}, {"done answer", 4}};
  for (const Stage& stage : stages) {
    // The valid message of this stage, as the device would send it.
    Rig probe;
    const Bytes table = setup_dump(probe, 100, 40);
    Bytes base;
    if (stage.which == 0) base = FakeQcomAicSsr::event(9, ssr::kBeforeShutdown);
    if (stage.which == 1) base = FakeQcomAicSsr::offer(9, 0x8000'0000, table.size());
    if (stage.which == 2 || stage.which == 3) {
      const Bytes& data = stage.which == 2 ? table : probe.device.memory[0x9000'0000];
      for (uint32_t w : {0x008u, static_cast<uint32_t>(16 + data.size()), 9u, 0u}) FakeQcomAicSsr::put32(base, w);
      base.insert(base.end(), data.begin(), data.end());
    }
    if (stage.which == 4)
      for (uint32_t w : {0x020u, 16u, 9u, 0u}) FakeQcomAicSsr::put32(base, w);
    std::vector<Bytes> inputs;
    for (size_t n = 0; n < base.size(); ++n) inputs.emplace_back(base.begin(), base.begin() + static_cast<long>(n));
    for (size_t bit = 0; bit < base.size() * 8; ++bit) {
      Bytes flipped = base;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      inputs.push_back(flipped);
    }
    for (const Bytes& input : inputs) {
      Rig r;
      CHECK(r.ok);
      setup_dump(r, 100, 40);
      CHECK(r.assign(9, 7));
      if (stage.which >= 1) to_before_power_up(r, 9);
      const uint64_t dev0 = r.bench.arena.live_device_allocations();
      if (stage.which == 0) {
        r.deliver(input);
      } else if (stage.which == 1) {
        r.deliver(input);
      } else if (stage.which == 4) {
        // A whole dump first (the model answers every read and DONE), then the broken DONE_RSP, which arrives with no dump in progress and
        // must change nothing.
        r.deliver(FakeQcomAicSsr::offer(9, 0x8000'0000, table.size()));
        CHECK(r.ssr->counters().dumps_published == 1);
        r.deliver(input);
        CHECK(r.ssr->counters().dumps_published == 1 && r.dumps.complete_dumps() == 1);
      } else {
        r.device.read_override[stage.which == 2 ? 0u : 1u] = input;
        r.deliver(FakeQcomAicSsr::offer(9, 0x8000'0000, table.size()));
      }
      const QcomAicSsr::Counters c = r.ssr->counters();
      if (stage.which >= 1 && stage.which <= 3) {
        const uint64_t ended = c.dumps_published + c.dumps_discarded + c.dumps_failed + c.dumps_refused + c.dumps_abandoned;
        CHECK(ended + (r.ssr->dumping() ? 1u : 0u) <= 1);
        CHECK(c.dumps_failed == r.bench.model.soc_resets);
      }
      if (r.ssr->dumping()) {
        r.ssr->close();   // an answer that never comes: the owner's close() ends it
        CHECK(!r.ssr->dumping());
      } else if (r.bench.model.soc_resets == 0) {
        r.deliver(FakeQcomAicSsr::event(4, ssr::kAfterShutdown));
        CHECK(!r.device.event_answers.empty() && r.device.event_answers.back() == ssr::kAfterShutdown);
        CHECK(r.bench.arena.live_device_allocations() <= dev0);
      }
      // Only the model's complaints about the device side are expected (a read of memory a flipped table names, a message it cut).
      for (const std::string& v : r.device.violations)
        if (v.rfind("host message", 0) == 0 || v.rfind("unknown host command", 0) == 0 || v.find("not 16 bytes") != std::string::npos ||
            v.find("not 32 bytes") != std::string::npos || v.find("resv not 0") != std::string::npos) {
          printf("FAILED %s: host broke 15.4: %s\n", stage.name, v.c_str());
          ++g_failed;
        }
    }
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_decoders();
  test_events();
  test_dump();
  test_refused_offers();
  test_failures_reset_the_soc();
  test_out_of_memory();
  test_malformed();
  if (g_failed) {
    printf("QcomAicSsrTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomAicSsrTest: all passed\n");
  return 0;
}
