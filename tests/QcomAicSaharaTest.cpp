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

// Host test of the Sahara protocol (QcomAicSahara, docs/Hardware/Qualcomm/CloudAi100.md 8.3-8.5, 9.4, 16.6) through the real MHI host controller
// against the MHI device model and the Sahara device model (tests/FakeQcomAicSahara.hpp): image service in both transfer modes, every RESET rule,
// END_OF_IMAGE and DONE, the memory dump with its chunk rule and file layout, every abandoned-dump path, a request that overtakes its data's
// completion, every truncated prefix and bit flip of the device's packets, and allocation failure at every index. Single-threaded.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeQcomAicBench.hpp"
#include "FakeQcomAicSahara.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicSahara.hpp"

using namespace hardware::qcom_aic;
using drivertest::FakeQcomAicSahara;
using drivertest::QcomAicBench;
using Step = FakeQcomAicSahara::Step;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> pattern(uint64_t bytes, uint8_t seed) {
  std::vector<uint8_t> v(bytes);
  for (uint64_t i = 0; i < bytes; ++i) v[i] = static_cast<uint8_t>(seed + i * 13 + (i >> 11));
  return v;
}

// Images 1 (larger than one non-streaming reply) and 2 for AIC100, 5 and 12 for AIC200.
struct Files {
  std::vector<uint8_t> fw1 = pattern(0x90000 + 123, 1), fw2 = pattern(3000, 2), uefi = pattern(0x30000 + 3, 5), nsp = pattern(70000, 12);
  hardware::driver::MemoryFirmwareSource::Image list[4] = {
      {StringView("qcom/aic100/fw1.bin"), ConstByteView(fw1.data(), fw1.size())},
      {StringView("qcom/aic100/fw2.bin"), ConstByteView(fw2.data(), fw2.size())},
      {StringView("qcom/aic200/uefi.elf"), ConstByteView(uefi.data(), uefi.size())},
      {StringView("qcom/aic200/aic200-nsp.bin"), ConstByteView(nsp.data(), nsp.size())},
  };
  hardware::driver::MemoryFirmwareSource source{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(list)};
};

struct Rig {
  Files files;
  QcomAicBench bench;
  FakeQcomAicSahara device;
  QcomAicDumpBuffer dumps;
  QcomAicSahara sahara;
  explicit Rig(Family family = Family::Aic100, bool with_firmware = true, bool with_sink = true, uint64_t dump_limit = 1 << 24)
      : bench(family), device(bench.model), dumps(bench.arena, dump_limit),
        sahara(bench.mhi, bench.arena, family_config(family), with_firmware ? &files.source : nullptr, with_sink ? &dumps : nullptr) {
    device.streaming = family_config(family).sahara_streaming;
    device.images[1] = files.fw1;
    device.images[2] = files.fw2;
    device.images[5] = files.uefi;
    device.images[12] = files.nsp;
    bench.router.bind(2, &sahara);
  }
  bool up() { return bench.up({2}) && sahara.open() == MhiStatus::Ok; }
  void run() { bench.pump(); }
  bool clean(int line) {
    bool ok = bench.clean(line);
    if (!device.violations.empty()) {
      printf("FAILED line %d: Sahara model violations:\n", line);
      for (const std::string& v : device.violations) printf("  %s\n", v.c_str());
      ok = false;
    }
    return ok;
  }
};

Step read(uint32_t image, uint32_t offset, uint32_t length) { return Step{Step::Read, image, offset, length, 0, {}, true}; }
Step end(uint32_t image, uint32_t status) { return Step{Step::End, image, 0, 0, status, {}, true}; }

// --------------------------------------------------------------------------------------------------------------------------------------------------

void test_images_non_streaming() {
  Rig r;
  CHECK(r.up());
  CHECK(r.sahara.state() == QcomAicSahara::State::Image);
  r.device.script = {read(1, 0, 0x80000), read(1, 0x80000, 0x1000), read(1, 0x81000, 0x9000 + 123), end(1, 0), read(2, 100, 2900), end(2, 0)};
  r.device.start(0);
  r.run();
  CHECK(r.device.idle());
  CHECK(r.device.hello_resp_mode == 0);
  CHECK(r.device.answers.size() == 7);
  if (r.device.answers.size() == 7) {
    CHECK(r.device.answers[0].cmd == FakeQcomAicSahara::HelloResp);
    CHECK(r.device.answers[1].cmd == FakeQcomAicSahara::ReadData && r.device.answers[1].data.size() == 0x80000 && r.device.answers[1].transfers == 1);
    CHECK(r.device.answers[2].cmd == FakeQcomAicSahara::ReadData && r.device.answers[2].data.size() == 0x1000);
    CHECK(r.device.answers[3].cmd == FakeQcomAicSahara::ReadData && r.device.answers[3].data.size() == 0x9000 + 123);
    CHECK(r.device.answers[4].cmd == FakeQcomAicSahara::Done);
    CHECK(r.device.answers[5].cmd == FakeQcomAicSahara::ReadData);
    CHECK(r.device.answers[6].cmd == FakeQcomAicSahara::Done);
  }
  const QcomAicSahara::Stats s = r.sahara.stats();
  CHECK(s.hellos == 1 && s.reads_served == 4 && s.bytes_served == 0x80000 + 0x1000 + 0x9000 + 123 + 2900 && s.images_done == 2);
  CHECK(s.resets_sent == 0 && s.ignored_packets == 0 && s.send_failures == 0);
  CHECK(r.sahara.open_image() == 0xffffffffu);
  CHECK(r.clean(__LINE__));
  // Messages on channel 2: HELLO_RESP, the 0x80000-byte reply as nine chained elements (8.4: eight of 0xffff and the rest), 0x1000 in one,
  // 0x9000 + 123 in one, DONE, 2900 in one, DONE.
  CHECK((r.bench.model.channels[2].message_elements == std::vector<uint32_t>{1, 9, 1, 1, 1, 1, 1}));
  r.sahara.close();
  CHECK(r.sahara.state() == QcomAicSahara::State::Closed);
}

void test_images_streaming() {
  Rig r(Family::Aic200);
  CHECK(r.up());
  r.device.script = {read(5, 0, 0x30000 + 3), end(5, 0), read(12, 5, 69995), end(12, 0)};
  r.device.start(1);
  r.run();
  CHECK(r.device.idle() && r.device.hello_resp_mode == 1);
  CHECK(r.device.answers.size() == 5);
  if (r.device.answers.size() == 5) {
    CHECK(r.device.answers[1].data.size() == 0x30003 && r.device.answers[1].transfers == 4);   // 3 x 0xffff + 6
    CHECK(r.device.answers[2].cmd == FakeQcomAicSahara::Done);
    CHECK(r.device.answers[3].data.size() == 69995 && r.device.answers[3].transfers == 2);
  }
  CHECK((r.bench.model.channels[2].message_elements == std::vector<uint32_t>{1, 1, 1, 1, 1, 1, 1, 1, 1}));   // every transfer complete in itself
  // Streaming has no 0x80000 limit: a 0x30003-byte read was served.
  CHECK(r.sahara.stats().reads_served == 2 && r.sahara.stats().resets_sent == 0);
  CHECK(r.clean(__LINE__));
}

void test_reset_answers() {
  Rig r;
  CHECK(r.up());
  r.device.script = {
      read(4, 0, 16),                   // in the table, no file (8.3.1: fw4.bin is not published)
      read(3, 0, 16),                   // not in the AIC100 table
      read(1, 0, 0x80001),              // longer than one non-streaming reply
      read(1, 0, 16),                   // served: image 1 open
      read(2, 0, 16),                   // a different image is open
      read(1, 0x90000 + 123, 1),        // offset at the end
      read(1, 0x90000, 124),            // runs past the end
      read(1, 0xffffffffu, 0xffffffffu),   // would overflow
      read(1, 0, 0),                    // nothing to send
      end(1, 0),
  };
  r.device.start(0);
  r.run();
  CHECK(r.device.idle());
  std::vector<uint32_t> cmds;
  for (const auto& a : r.device.answers) cmds.push_back(a.cmd);
  const std::vector<uint32_t> expected = {2, 7, 7, 7, 3, 7, 7, 7, 7, 7, 5};
  CHECK(cmds == expected);
  const QcomAicSahara::Stats s = r.sahara.stats();
  CHECK(s.resets_sent == 8 && s.missing_images == 2 && s.last_missing_image == 3 && s.reads_served == 1 && s.images_done == 1);
  CHECK(r.clean(__LINE__));
}

void test_no_firmware_source() {
  Rig r(Family::Aic100, false);
  CHECK(r.up());
  r.device.script = {read(1, 0, 16)};
  r.device.start(0);
  r.run();
  CHECK(r.device.answers.size() == 2 && r.device.answers[1].cmd == FakeQcomAicSahara::Reset);
  CHECK(r.sahara.stats().missing_images == 1);
  CHECK(r.clean(__LINE__));
}

void test_bad_packets_ignored() {
  Rig r;
  CHECK(r.up());
  const std::vector<std::vector<uint8_t>> bad = {
      FakeQcomAicSahara::hello_packet(0, 1),                       // version 1
      FakeQcomAicSahara::hello_packet(3),                          // COMMAND mode
      FakeQcomAicSahara::hello_packet(0, 2, 0x2c),                 // short
      FakeQcomAicSahara::packet({3, 0x18, 1, 0, 16, 0}),           // READ_DATA with the wrong length
      FakeQcomAicSahara::packet({4, 0x14, 1, 0, 0}),               // END_OF_IMAGE with the wrong length
      FakeQcomAicSahara::packet({9, 0x14, 0, 0, 0}),               // MEM_DEBUG (32-bit): not handled
      FakeQcomAicSahara::packet({0x12, 0x20, 0, 0, 0, 0, 0, 0}),   // READ_DATA64: not handled
      FakeQcomAicSahara::packet({6, 8}),                           // DONE_RESP: ignored silently
      FakeQcomAicSahara::packet({3}),                              // shorter than a header
      FakeQcomAicSahara::packet({1, 0x34, 2, 2, 0, 0}),            // length field larger than the packet
  };
  for (const std::vector<uint8_t>& p : bad) {
    r.device.send(p);   // (the device waits for its receive buffer to come back before the next packet)
    r.run();
  }
  CHECK(r.device.answers.empty());
  CHECK(r.sahara.stats().ignored_packets == 9);
  // An END_OF_IMAGE for another image while one is open is ignored; a failed image gets no DONE.
  r.device.script = {read(1, 0, 32), Step{Step::Raw, 0, 0, 0, 0, FakeQcomAicSahara::packet({4, 0x10, 2, 0}), false}, end(1, 5), read(2, 0, 8), end(2, 0)};
  r.device.start(0);
  r.run();
  std::vector<uint32_t> cmds;
  for (const auto& a : r.device.answers) cmds.push_back(a.cmd);
  CHECK((cmds == std::vector<uint32_t>{2, 3, 3, 5}));
  CHECK(r.sahara.stats().images_failed == 1 && r.sahara.stats().images_done == 1);
  CHECK(r.clean(__LINE__));
}

void test_request_overtakes_completion() {
  // The next request reaches the event ring before the completion of the data it follows: it is held until the data is done.
  for (Family family : {Family::Aic100, Family::Aic200}) {
    Rig r(family);
    CHECK(r.up());
    r.bench.model.deliver_before_completion = true;
    const uint32_t image = family == Family::Aic100 ? 1 : 5;
    r.device.script = {read(image, 0, 0x20000), read(image, 0x20000, 0x100), end(image, 0)};
    r.device.start(0);
    r.run();
    CHECK(r.device.idle());
    CHECK(r.device.answers.size() == 4 && r.sahara.stats().reads_served == 2 && r.sahara.stats().images_done == 1);
    CHECK(r.sahara.stats().ignored_packets == 0);
    CHECK(r.clean(__LINE__));
  }
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Memory dump

struct DumpSetup {
  static constexpr uint64_t kTable = 0x8000'0000, kA = 0x1'0000'0000, kB = 0x2000, kC = 0x9000;
  std::vector<uint8_t> table, a = pattern(0x20000, 0xa), b = pattern(0x10, 0xb), c;
  explicit DumpSetup(FakeQcomAicSahara& device) {
    for (auto e : {FakeQcomAicSahara::table_entry(1, kA, 0x20000, "DDR region", "ddr.bin"), FakeQcomAicSahara::table_entry(2, kB, 0x10, "OCIMEM", "ocimem.bin"),
                   FakeQcomAicSahara::table_entry(3, kC, 0, "empty", "none.bin")})
      table.insert(table.end(), e.begin(), e.end());
    device.memory[kTable] = table;
    device.memory[kA] = a;
    device.memory[kB] = b;
  }
};

void test_dump() {
  Rig r;
  CHECK(r.up());
  DumpSetup d(r.device);
  r.device.start(2);
  r.run();
  CHECK(r.device.hello_resp_mode == 2);
  r.device.offer_dump(DumpSetup::kTable, d.table.size());
  r.run();
  // Reads: the table, then 0x20000 as 0xfff0, 0xfff0, 0x20, then the 0x10-byte entry as 8 + 8; the empty entry asks for nothing.
  std::vector<uint64_t> lengths, addresses;
  for (const auto& m : r.device.mem_reads) {
    addresses.push_back(FakeQcomAicSahara::qword(m, 8));
    lengths.push_back(FakeQcomAicSahara::qword(m, 16));
  }
  CHECK((lengths == std::vector<uint64_t>{192, 0xfff0, 0xfff0, 0x20, 8, 8}));
  CHECK((addresses == std::vector<uint64_t>{DumpSetup::kTable, DumpSetup::kA, DumpSetup::kA + 0xfff0, DumpSetup::kA + 0x1ffe0, DumpSetup::kB, DumpSetup::kB + 8}));
  CHECK(!r.device.dumping);   // RESET ended it
  CHECK(r.sahara.stats().dumps_complete == 1 && r.sahara.state() == QcomAicSahara::State::Image);
  ByteBuffer dump(r.bench.arena);
  CHECK(r.dumps.copy_last(dump));
  const ConstByteView v = dump.view();
  CHECK(v.size() == 32 + 192 + 0x20000 + 0x10);
  if (v.size() == 32 + 192 + 0x20000 + 0x10) {
    std::vector<uint8_t> bytes(v.data(), v.data() + v.size());
    CHECK(FakeQcomAicSahara::qword(bytes, 0) == 0x1234567890abcdefull && FakeQcomAicSahara::qword(bytes, 8) == 1);
    CHECK(FakeQcomAicSahara::qword(bytes, 16) == v.size() && FakeQcomAicSahara::qword(bytes, 24) == 192);
    for (int e = 0; e < 3; ++e) {
      const size_t at = 32 + 64 * e;
      CHECK(memcmp(bytes.data() + at, d.table.data() + 64 * e, 43) == 0 && bytes[at + 43] == 0);
      CHECK(memcmp(bytes.data() + at + 44, d.table.data() + 64 * e + 44, 19) == 0 && bytes[at + 63] == 0);
    }
    CHECK(memcmp(bytes.data() + 224, d.a.data(), d.a.size()) == 0);
    CHECK(memcmp(bytes.data() + 224 + 0x20000, d.b.data(), 0x10) == 0);
  }
  CHECK(r.clean(__LINE__));
  // The device can boot on after the dump: Sahara is back in image mode.
  r.device.script = {read(2, 0, 8)};
  r.device.start(0);
  r.run();
  CHECK(r.sahara.stats().reads_served == 1);
}

void test_dump_failures() {
  {
    Rig r;   // table length zero or not a multiple of 64: ignored
    CHECK(r.up());
    r.device.offer_dump(0x1000, 0);
    r.run();
    r.device.offer_dump(0x1000, 100);
    r.run();
    CHECK(r.device.mem_reads.empty() && r.device.answers.empty() && r.sahara.stats().ignored_packets == 2);
  }
  {
    Rig r;   // larger than one receive buffer: RESET
    CHECK(r.up());
    r.device.offer_dump(0x1000, 0x10000);
    r.run();
    CHECK(r.device.mem_reads.empty() && !r.device.dumping && r.sahara.stats().dumps_abandoned == 1);
  }
  {
    Rig r(Family::Aic100, true, false);   // nowhere to keep it: RESET
    CHECK(r.up());
    r.device.offer_dump(0x1000, 64);
    r.run();
    CHECK(r.device.mem_reads.empty() && !r.device.dumping);
  }
  // A reply of the wrong length, an END_OF_IMAGE in its place, a malformed 0x10-byte reply: abandoned with RESET, at the table and at the data.
  const std::vector<uint8_t> eoi = FakeQcomAicSahara::packet({4, 0x10, 0, 1});
  const std::vector<uint8_t> not_eoi = FakeQcomAicSahara::packet({9, 9, 9, 9});
  for (uint32_t at : {0u, 2u}) {
    for (const std::vector<uint8_t>& reply : {std::vector<uint8_t>(17, 1), eoi, not_eoi}) {
      Rig r;
      CHECK(r.up());
      DumpSetup d(r.device);
      r.device.dump_reply_override[at] = reply;
      r.device.offer_dump(DumpSetup::kTable, d.table.size());
      r.run();
      CHECK(r.device.mem_reads.size() == at + 1 && !r.device.dumping);
      CHECK(r.sahara.stats().dumps_abandoned == 1 && r.sahara.stats().dumps_complete == 0 && !r.dumps.has_dump());
      CHECK(r.sahara.state() == QcomAicSahara::State::Image);
      CHECK(r.clean(__LINE__));
    }
  }
  {
    Rig r(Family::Aic100, true, true, 1000);   // the sink refuses the size
    CHECK(r.up());
    DumpSetup d(r.device);
    r.device.offer_dump(DumpSetup::kTable, d.table.size());
    r.run();
    CHECK(r.device.mem_reads.size() == 1 && !r.device.dumping && r.dumps.refused_dumps() == 1 && r.sahara.stats().dumps_abandoned == 1);
  }
  {
    Rig r;   // the lengths overflow when summed
    CHECK(r.up());
    std::vector<uint8_t> table = FakeQcomAicSahara::table_entry(1, 0x1000, 0xffff'ffff'ffff'ff00ull, "a", "a");
    const std::vector<uint8_t> second = FakeQcomAicSahara::table_entry(1, 0x1000, 0x1000, "b", "b");
    table.insert(table.end(), second.begin(), second.end());
    r.device.memory[0x5000] = table;
    r.device.offer_dump(0x5000, 128);
    r.run();
    CHECK(r.device.mem_reads.size() == 1 && !r.device.dumping && r.sahara.stats().dumps_abandoned == 1 && r.dumps.refused_dumps() == 0);
  }
  {
    Rig r;   // a table whose entries are all empty: complete at once (header and table only)
    CHECK(r.up());
    r.device.memory[0x5000] = FakeQcomAicSahara::table_entry(1, 0x1000, 0, "a", "a");
    r.device.offer_dump(0x5000, 64);
    r.run();
    ByteBuffer dump(r.bench.arena);
    CHECK(r.device.mem_reads.size() == 1 && !r.device.dumping && r.dumps.copy_last(dump) && dump.size() == 96);
  }
  {
    Rig r;   // the channel is reset in the middle of a dump: close() abandons it
    CHECK(r.up());
    DumpSetup d(r.device);
    r.device.dump_reply_override[1] = {};   // (never answered: an empty message is not sent)
    r.device.offer_dump(DumpSetup::kTable, d.table.size());
    r.run();
    CHECK(r.sahara.state() == QcomAicSahara::State::DumpData);
    CHECK(r.bench.mhi.reset_channel(2) == MhiStatus::Ok && r.bench.mhi.reset_channel(3) == MhiStatus::Ok);
    r.sahara.close();
    CHECK(r.dumps.abandoned_dumps() == 1 && !r.dumps.has_dump() && r.sahara.state() == QcomAicSahara::State::Closed);
  }
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Malformed input: every truncated prefix and every bit flip of the device's packets, at every stage. Nothing may crash or read out of bounds;
// every answer is a legal Sahara packet.

void test_fuzz() {
  std::vector<std::vector<uint8_t>> valid = {
      FakeQcomAicSahara::hello_packet(0),
      FakeQcomAicSahara::packet({3, 0x14, 1, 0x100, 0x200}),
      FakeQcomAicSahara::packet({4, 0x10, 1, 0}),
  };
  {
    std::vector<uint8_t> p = FakeQcomAicSahara::packet({0x10, 0x18});
    FakeQcomAicSahara::put64(p, 0x5000);
    FakeQcomAicSahara::put64(p, 64);
    valid.push_back(p);
  }
  uint32_t cases = 0;
  for (const std::vector<uint8_t>& base : valid) {
    std::vector<std::vector<uint8_t>> inputs;
    for (size_t n = 0; n < base.size(); ++n) inputs.emplace_back(base.begin(), base.begin() + static_cast<long>(n));
    for (size_t bit = 0; bit < base.size() * 8; ++bit) {
      std::vector<uint8_t> flipped = base;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      inputs.push_back(flipped);
    }
    Rig r;
    CHECK(r.up());
    r.device.memory[0x5000] = FakeQcomAicSahara::table_entry(1, 0x6000, 0x40, "a", "a");
    r.device.memory[0x6000] = pattern(0x40, 3);
    r.device.unknown_memory_reads_zero = true;
    for (const std::vector<uint8_t>& input : inputs) {
      if (input.empty()) continue;
      r.device.dumping = true;   // so that a MEM_READ64 the host makes of a flipped MEM_DEBUG64 is answered
      r.device.send(input);
      r.run();
      ++cases;
    }
    // Still serving afterwards.
    CHECK(r.sahara.state() == QcomAicSahara::State::Image);
    r.device.dumping = false;
    r.device.answers.clear();
    r.device.script = {read(1, 0, 8)};   // (a flipped READ_DATA may have left image 1 open: no other image of the table has a file)
    r.device.start(0);
    r.run();
    CHECK(!r.device.answers.empty() && r.device.answers.back().cmd == FakeQcomAicSahara::ReadData);
    CHECK(r.bench.clean(__LINE__));
  }
  CHECK(cases > 600);
}

// --------------------------------------------------------------------------------------------------------------------------------------------------

void test_open_failures() {
  for (uint32_t n = 0;; ++n) {
    Rig r;
    CHECK(r.bench.up({2}));
    const uint64_t device = r.bench.arena.live_device_allocations(), heap = r.bench.arena.live_heap_allocations();
    r.bench.arena.fail_after(n);
    const MhiStatus status = r.sahara.open();
    r.bench.arena.clear_failures();
    if (status == MhiStatus::Ok) {
      CHECK(n == 3);
      break;
    }
    CHECK(status == MhiStatus::NoMemory && r.sahara.state() == QcomAicSahara::State::Closed);
    CHECK(r.bench.arena.live_device_allocations() == device && r.bench.arena.live_heap_allocations() == heap);
    if (n > 10) break;
  }
  {
    Rig r;   // the channel was never started: the post fails and nothing stays allocated
    CHECK(r.bench.up({}));
    const uint64_t device = r.bench.arena.live_device_allocations();
    CHECK(r.sahara.open() == MhiStatus::BadChannel && r.bench.arena.live_device_allocations() == device);
    CHECK(r.sahara.open() == MhiStatus::BadChannel);
  }
  {
    Rig r;
    CHECK(r.up());
    CHECK(r.sahara.open() == MhiStatus::BadArgument);   // twice
    // An image is read while the device asks: allocation failure there is a missing image (RESET), not a crash.
    r.device.script = {read(1, 0, 16), read(2, 0, 16)};
    r.device.start(0);
    r.bench.arena.fail_after(0);
    r.run();
    r.bench.arena.clear_failures();
    CHECK(r.device.answers.size() >= 2 && r.device.answers[1].cmd == FakeQcomAicSahara::Reset);
  }
}

void test_close_frees_everything() {
  Rig r;
  const uint64_t device = r.bench.arena.live_device_allocations(), heap = r.bench.arena.live_heap_allocations();
  CHECK(r.up());
  r.device.script = {read(1, 0, 0x100)};   // leaves image 1 open
  r.device.start(0);
  r.run();
  CHECK(r.sahara.open_image() == 1);
  CHECK(r.bench.mhi.reset_channel(2) == MhiStatus::Ok && r.bench.mhi.reset_channel(3) == MhiStatus::Ok);
  r.sahara.close();
  r.sahara.close();   // twice is harmless
  r.bench.mhi.release();
  CHECK(r.bench.arena.live_device_allocations() == device && r.bench.arena.live_heap_allocations() == heap);
}

}  // namespace

int main() {
  test_images_non_streaming();
  test_images_streaming();
  test_reset_answers();
  test_no_firmware_source();
  test_bad_packets_ignored();
  test_request_overtakes_completion();
  test_dump();
  test_dump_failures();
  test_fuzz();
  test_open_failures();
  test_close_frees_everything();
  if (g_failed) {
    printf("QcomAicSaharaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomAicSaharaTest: all passed\n");
  return 0;
}
