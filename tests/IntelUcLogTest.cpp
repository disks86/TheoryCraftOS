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

// The GuC log (GuCHuC/IntelUcLog, docs/Hardware/Intel/GuCHuC.md 8.10, 15.5): the valid-range rules of 8.10, the buffer written the way the
// GuC writes it (offsets typed in from 8.10), flush with LOG_BUFFER_FILE_FLUSH_COMPLETE, the capture section on its own, crash events,
// the log actions, snapshots, the LFD stream read back record by record, the state-capture parser with truncation at every length and
// bit flips, the capture stream split at every point, and the failure paths.
#include <stdint.h>
#include <stdio.h>
#include <cstring>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLog.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;
using Bytes = std::vector<uint8_t>;
constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;

struct Rig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  UcPlatform p;
  UcMmioTransport mmio;
  UcCtChannel ct;
  UcGucLog log;
  std::vector<Message> sent;
  bool refuse = false;
  Rig() : guc(time), model(guc, ggtt), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, kFloor, kTop), log(ggtt, kFloor, kTop) {
    p.platform = UcPlatformId::LunarLake;
    p.graphics_ip = 2004;
    p.media_ip = 2000;
    model.on_message = [this](const Message& m) {
      sent.push_back(m);
      if (m.hxg[0] >> 28 == 2) return std::vector<Message>{};   // a fast request: no answer
      return std::vector<Message>{refuse ? FakeIntelUcCtGuc::reply_failure(m.fence, 0x30, 0) : FakeIntelUcCtGuc::reply_success(m.fence, 0)};
    };
    CHECK(ct.enable() == UcCtStatus::Ok);
  }
  uint8_t* at(uint64_t offset, uint64_t bytes) { return ggtt.at(log.ggtt() + offset, bytes); }
  void put32(uint64_t offset, uint32_t v) {
    uint8_t* b = at(offset, 4);
    if (b) std::memcpy(b, &v, 4); else ++g_failed;
  }
  uint32_t get32(uint64_t offset) {
    uint32_t v = 0;
    uint8_t* b = at(offset, 4);
    if (b) std::memcpy(&v, b, 4); else ++g_failed;
    return v;
  }
  // The GuC's state header of section `s` (8.10: three 36-byte headers, event, crash, capture).
  void state(uint32_t s, uint32_t m0, uint32_t m1, uint32_t rd, uint32_t wr, uint32_t size, uint32_t sampled, uint32_t wrap, uint32_t flags,
             uint32_t version) {
    const uint32_t v[9] = {m0, m1, rd, wr, size, sampled, wrap, flags, version};
    for (uint32_t i = 0; i < 9; ++i) put32(s * 36 + 4 * i, v[i]);
  }
  // Section data offsets: header page, event, crash, capture.
  uint64_t section(uint32_t s) const {
    const UcLogSections& z = log.sections();
    return s == 0 ? 4096 : s == 1 ? 4096 + z.event_bytes : 4096 + z.event_bytes + z.crash_bytes;
  }
  void fill(uint32_t s, uint32_t from, uint32_t count, uint8_t seed) {
    uint8_t* b = at(section(s) + from, count);
    if (!b) { ++g_failed; return; }
    for (uint32_t i = 0; i < count; ++i) b[i] = static_cast<uint8_t>(seed + i);
  }
};

struct Sink final : IUcLogSink {
  struct Read {
    UcLogSection section;
    Bytes data;
    size_t split;
    bool whole;
  };
  std::vector<Read> reads;
  void on_log_data(UcLogSection section, ConstByteView first, ConstByteView second, bool whole) override {
    Read r{section, Bytes(first.begin(), first.end()), first.size(), whole};
    r.data.insert(r.data.end(), second.begin(), second.end());
    reads.push_back(r);
  }
};

Bytes seq(uint8_t seed, uint32_t count) {
  Bytes b(count);
  for (uint32_t i = 0; i < count; ++i) b[i] = static_cast<uint8_t>(seed + i);
  return b;
}

void test_ranges() {
  UcLogRange r = uc_log_valid_range(100, 300, 4096, false);
  CHECK(!r.whole && r.first == 100 && r.first_bytes == 200 && r.second_bytes == 0 && r.new_read == 300);
  r = uc_log_valid_range(4000, 50, 4096, false);
  CHECK(!r.whole && r.first == 4000 && r.first_bytes == 96 && r.second_bytes == 50 && r.new_read == 50 && r.total() == 146);
  r = uc_log_valid_range(77, 77, 4096, false);
  CHECK(!r.whole && r.total() == 0 && r.new_read == 77);
  r = uc_log_valid_range(77, 77, 4096, true);   // the buffer-full count moved: everything
  CHECK(r.whole && r.first == 0 && r.first_bytes == 4096 && r.second_bytes == 0 && r.new_read == 77);
  r = uc_log_valid_range(5000, 10, 4096, false);   // nonsense read pointer
  CHECK(r.whole && r.total() == 4096 && r.new_read == 10);
  r = uc_log_valid_range(10, 5000, 4096, false);   // nonsense write pointer: the next read starts at 0
  CHECK(r.whole && r.total() == 4096 && r.new_read == 0);
  r = uc_log_valid_range(4096, 4096, 4096, false);
  CHECK(!r.whole && r.total() == 0);
}

void test_create() {
  Rig rig;
  UcLogSections bad;
  bad.event_bytes = 5 * 1024;   // not a whole number of 4 KiB units
  CHECK(rig.log.create(bad) == UcLogStatus::BadSize && !rig.log.created());
  UcLogSections huge;
  huge.event_bytes = 17 * 4096;   // 4-bit field: 16 units at most
  CHECK(rig.log.create(huge) == UcLogStatus::BadSize);
  uint32_t word = 0;
  CHECK(!rig.log.boot_param(&word));
  Sink sink;
  CHECK(rig.log.flush(&rig.ct, &sink) == UcLogStatus::NotCreated && rig.log.read_capture(&sink) == UcLogStatus::NotCreated);
  rig.ggtt.fail_after(0);
  CHECK(rig.log.create(UcLogSections()) == UcLogStatus::OutOfMemory);
  rig.ggtt.fail_after(-1);
  CHECK(rig.log.create(UcLogSections()) == UcLogStatus::Ok && rig.log.created());
  CHECK(rig.log.total_bytes() == 4096 + 16 * 1024 + 64 * 1024 + 1024 * 1024);
  CHECK(rig.log.ggtt() % 4096 == 0 && rig.log.ggtt() >= kFloor);
  // LOG_PARAMS (7.3): valid, notify on half full, capture unit 1 MiB (field 0), log unit 4 KiB, crash 4 units - 1, event 16 - 1, page.
  CHECK(rig.log.boot_param(&word) && word == (1u | 2u | 4u | 3u << 4 | 15u << 6 | 0u << 10 | (rig.log.ggtt() & ~0xFFFu)));
  rig.log.release();
  CHECK(!rig.log.created() && rig.ggtt.live() == 2);   // (the two CT blocks stay)
}

void test_flush() {
  Rig rig;
  CHECK(rig.log.create(UcLogSections()) == UcLogStatus::Ok);
  const uint32_t ev = 64 * 1024, cr = 16 * 1024, cap = 1024 * 1024;
  rig.state(0, 0xCABBA9E6, 0xDEADFEED, 0, 9999, ev, 256, 0, 1, 3);                 // event: [0, 256), flush requested
  rig.state(1, 0xCABBA9E6, 0x8086DEAD, 0, 0, cr, 0, 0, 0, 3);                       // crash: nothing
  rig.state(2, 0xCABBA9F7, 0xBEEFFEED, cap - 16, 0, cap, 32, 0, 1 | 0, 3);          // capture: wraps, 16 + 32 bytes
  rig.fill(0, 0, 256, 1);
  rig.fill(2, cap - 16, 16, 100);
  rig.fill(2, 0, 32, 116);
  CHECK(!rig.log.flush_pending());
  CHECK(rig.log.handle_event(0x8003, {}) && rig.log.flush_pending());
  Sink sink;
  CHECK(rig.log.flush(&rig.ct, &sink) == UcLogStatus::Ok && !rig.log.flush_pending());
  CHECK(sink.reads.size() == 2);
  CHECK(sink.reads[0].section == UcLogSection::Event && sink.reads[0].data == seq(1, 256) && !sink.reads[0].whole);
  CHECK(sink.reads[1].section == UcLogSection::Capture && sink.reads[1].data == seq(100, 48) && sink.reads[1].split == 16);
  // read_ptr = the sampled write pointer, flush flag cleared.
  CHECK(rig.get32(0 * 36 + 8) == 256 && rig.get32(0 * 36 + 28) == 0);
  CHECK(rig.get32(2 * 36 + 8) == 32 && rig.get32(2 * 36 + 28) == 0);
  CHECK(rig.get32(1 * 36 + 8) == 0);
  // LOG_BUFFER_FILE_FLUSH_COMPLETE: a fast request (untracked fence) with parameter 0.
  CHECK(rig.sent.size() == 1 && rig.sent[0].hxg == Dwords({0x20000030, 0}) && (rig.sent[0].fence & 0x8000));

  // Second round: the event ring wraps; the capture section's full count moved (overrun); flags keep the full count bits.
  rig.state(0, 0xCABBA9E6, 0xDEADFEED, 256, 0, ev, 100, 0, 1, 3);
  rig.fill(0, 256, ev - 256, 7);
  rig.fill(0, 0, 100, 9);
  rig.state(2, 0xCABBA9F7, 0xBEEFFEED, 32, 0, cap, 64, 0, 1 | (2u << 1), 3);
  sink.reads.clear();
  CHECK(rig.log.flush(&rig.ct, &sink) == UcLogStatus::Ok);
  CHECK(sink.reads.size() == 2);
  Bytes expect = seq(7, ev - 256);
  const Bytes tail = seq(9, 100);
  expect.insert(expect.end(), tail.begin(), tail.end());
  CHECK(sink.reads[0].data == expect && sink.reads[0].split == ev - 256);
  CHECK(sink.reads[1].whole && sink.reads[1].data.size() == cap && rig.log.counters().overruns == 1);
  CHECK(rig.get32(2 * 36 + 8) == 64 && rig.get32(2 * 36 + 28) == (2u << 1));   // full count bits left alone
  // Same full count next time: not an overrun again.
  rig.state(2, 0xCABBA9F7, 0xBEEFFEED, 64, 0, cap, 64, 0, 2u << 1, 3);
  rig.state(0, 0xCABBA9E6, 0xDEADFEED, 100, 0, ev, 150, 0, 1, 3);
  sink.reads.clear();
  CHECK(rig.log.flush(&rig.ct, &sink) == UcLogStatus::Ok);
  CHECK(sink.reads.size() == 1 && sink.reads[0].section == UcLogSection::Event && rig.log.counters().overruns == 1);
  // A null sink still consumes; no CT: no flush-complete message.
  rig.state(0, 0xCABBA9E6, 0xDEADFEED, 100, 0, ev, 200, 0, 1, 3);
  const size_t before = rig.sent.size();
  CHECK(rig.log.flush(nullptr, nullptr) == UcLogStatus::Ok && rig.get32(8) == 200 && rig.sent.size() == before);
  // CT down: the answer fails.
  CHECK(rig.ct.disable(true) == UcCtStatus::Ok);
  CHECK(rig.log.flush(&rig.ct, nullptr) == UcLogStatus::Transport);
  const UcLogCounters c = rig.log.counters();
  CHECK(c.flush_events == 1 && c.flushes == 5);
  CHECK(rig.ggtt.violations().empty() && rig.model.violations().empty());
}

void test_events_and_actions() {
  Rig rig;
  CHECK(rig.log.create(UcLogSections()) == UcLogStatus::Ok);
  const uint32_t no_space[1] = {1};
  CHECK(rig.log.handle_event(0x8002, ArrayView<const uint32_t>(no_space, 1)) && rig.log.capture_pending());
  CHECK(rig.log.handle_event(0x8002, {}));
  CHECK(!rig.log.handle_event(0x1008, {}) && !rig.log.handle_event(0x8001, {}));
  rig.state(2, 0xCABBA9F7, 0xBEEFFEED, 0, 0, 1024 * 1024, 40, 0, 0, 3);
  rig.state(0, 0xCABBA9E6, 0xDEADFEED, 0, 0, 64 * 1024, 40, 0, 0, 3);
  rig.fill(2, 0, 40, 50);
  Sink sink;
  CHECK(rig.log.read_capture(&sink) == UcLogStatus::Ok && !rig.log.capture_pending());
  CHECK(sink.reads.size() == 1 && sink.reads[0].section == UcLogSection::Capture && sink.reads[0].data == seq(50, 40));
  CHECK(rig.get32(8) == 0 && rig.sent.empty());   // the event section was not touched; no flush complete
  // Crashes.
  CHECK(!rig.log.take_crash());
  CHECK(rig.log.handle_event(0x8004, {}) && rig.log.take_crash() && !rig.log.take_crash());
  CHECK(rig.log.handle_event(0x8005, {}) && rig.log.take_crash());
  UcScratchEvents scratch;
  rig.log.note_scratch_events(scratch);
  CHECK(!rig.log.take_crash());
  scratch.exception = true;
  rig.log.note_scratch_events(scratch);
  CHECK(rig.log.take_crash());
  scratch.crash_dump_posted = true;
  scratch.exception = false;
  rig.log.note_scratch_events(scratch);
  CHECK(rig.log.take_crash());
  const UcLogCounters c = rig.log.counters();
  CHECK(c.capture_events == 2 && c.capture_no_space == 1 && c.crash_dumps == 2 && c.exceptions == 2);
  // Actions.
  CHECK(rig.log.force_flush(rig.ct) == UcCtStatus::Ok && rig.sent.back().hxg == Dwords({0x00000302, 0}));
  CHECK(rig.log.set_logging(rig.ct, true, 3, false) == UcCtStatus::Ok && rig.sent.back().hxg == Dwords({0x00000040, 0x31}));
  CHECK(rig.log.set_logging(rig.ct, false, 0, true) == UcCtStatus::Ok && rig.sent.back().hxg == Dwords({0x00000040, 0x100}));
  const size_t n = rig.sent.size();
  CHECK(rig.log.set_logging(rig.ct, true, 16, false) == UcCtStatus::BadRequest && rig.sent.size() == n);
  rig.refuse = true;
  CHECK(rig.log.force_flush(rig.ct) == UcCtStatus::Failure);
  CHECK(rig.model.violations().empty());
}

// --- Snapshot and LFD

struct LfdRecord {
  uint16_t type;
  Dwords data;
};
bool read_lfd(const Bytes& s, uint32_t* version, std::vector<LfdRecord>* out) {
  if (s.size() < 12 || s.size() % 4) return false;
  uint64_t magic = 0;
  std::memcpy(&magic, s.data(), 8);
  std::memcpy(version, s.data() + 8, 4);
  if (magic != 0x8086AAAA474C5346ull) return false;
  size_t at = 12;
  while (at < s.size()) {
    if (s.size() - at < 8) return false;
    uint32_t header = 0, count = 0;
    std::memcpy(&header, s.data() + at, 4);
    std::memcpy(&count, s.data() + at + 4, 4);
    if ((header & 0xFFFF) != 0x8086 || (s.size() - at - 8) / 4 < count) return false;
    LfdRecord r{static_cast<uint16_t>(header >> 16), Dwords(count)};
    std::memcpy(r.data.data(), s.data() + at + 8, 4ull * count);
    out->push_back(r);
    at += 8 + 4ull * count;
  }
  return true;
}

UcLogSections small_sections() {
  UcLogSections s;
  s.event_bytes = 8192;
  s.crash_bytes = 4096;
  s.capture_bytes = 4096;
  return s;
}

void prepare_snapshot(Rig& rig) {
  CHECK(rig.log.create(small_sections()) == UcLogStatus::Ok);
  rig.state(0, 0xCABBA9E6, 0xDEADFEED, 8000, 64, 8192, 0, 8100, 0, 0x00010002);   // wrapped at 8100
  rig.state(1, 0xCABBA9E6, 0x8086DEAD, 0, 0, 4096, 0, 0, 0, 0x00010002);
  rig.state(2, 0xCABBA9F7, 0xBEEFFEED, 0, 0, 4096, 0, 0, 0, 0x00010002);
  // The log init config after the three headers: magic, version 1.0, data count, KLVs (key 31:16, length 15:0).
  const uint32_t lic[] = {0x8086900D, 0x00010000, 11, 0x00010001, 0x00460102, 0x00020001, 0x7D510000, 0x00030001, 38400,
                          0x00090002, 1, 2, 0x00040001, 0x14040000};
  for (uint32_t i = 0; i < sizeof(lic) / 4; ++i) rig.put32(108 + 4 * i, lic[i]);
  rig.fill(0, 8000, 100, 1);
  rig.fill(0, 0, 64, 101);
  rig.fill(1, 100, 3, 0xA0);
}

void test_snapshot_lfd() {
  Rig rig;
  prepare_snapshot(rig);
  Bytes snap(rig.log.total_bytes());
  CHECK(!rig.log.snapshot(ByteView(snap.data(), snap.size() - 1)));
  CHECK(rig.log.snapshot(ByteView(snap.data(), snap.size())));
  CHECK(std::memcmp(snap.data(), rig.at(0, snap.size()), snap.size()) == 0);
  Bytes out(64 * 1024);
  ByteWriter writer(ByteView(out.data(), out.size()));
  UcLfdOptions options;
  options.os_build = StringView("TCOS 1");
  CHECK(uc_write_lfd(ConstByteView(snap.data(), snap.size()), small_sections(), options, writer) == UcLfdStatus::Ok);
  out.resize(writer.position());
  uint32_t version = 0;
  std::vector<LfdRecord> records;
  CHECK(read_lfd(out, &version, &records) && version == 0x00010000);
  // LIC items 1, 2, 3, 4 (the unknown key 9 is skipped), OS id, events, crash dump.
  CHECK(records.size() == 7);
  if (records.size() == 7) {
    CHECK(records[0].type == 1 && records[0].data == Dwords({0x00460102}));
    CHECK(records[1].type == 2 && records[1].data == Dwords({0x7D510000}));
    CHECK(records[2].type == 3 && records[2].data == Dwords({38400}));
    CHECK(records[3].type == 4 && records[3].data == Dwords({0x14040000}));
    CHECK(records[4].type == 0x4000 && records[4].data.size() == 3 && records[4].data[0] == 4);
    CHECK(std::memcmp(&records[4].data[1], "TCOS 1\0\0", 8) == 0);
    // Events: format version, then [8000, 8100) (wrap offset), then [0, 64): 164 bytes + 4 = 42 dwords.
    CHECK(records[5].type == 0x2000 && records[5].data.size() == 42 && records[5].data[0] == 0x00010002);
    Bytes events(reinterpret_cast<uint8_t*>(&records[5].data[1]), reinterpret_cast<uint8_t*>(&records[5].data[1]) + 164);
    Bytes expect = seq(1, 100);
    const Bytes tail = seq(101, 64);
    expect.insert(expect.end(), tail.begin(), tail.end());
    CHECK(events == expect);
    CHECK(records[6].type == 0x2001 && records[6].data.size() == 1024);
  }
  // Too little room: NoSpace at every size short of the whole stream.
  for (size_t room = 0; room < out.size(); room += 7) {
    Bytes small(room + 1);
    ByteWriter w(ByteView(small.data(), room));
    CHECK(uc_write_lfd(ConstByteView(snap.data(), snap.size()), small_sections(), options, w) == UcLfdStatus::NoSpace);
  }
  // A snapshot shorter than the buffer.
  {
    Bytes o(1024);
    ByteWriter w(ByteView(o.data(), o.size()));
    CHECK(uc_write_lfd(ConstByteView(snap.data(), snap.size() - 1), small_sections(), options, w) == UcLfdStatus::BadSnapshot);
  }
  // A LIC count past the header page, and a KLV longer than the data.
  {
    Bytes bad = snap;
    const uint32_t count = 2000;
    std::memcpy(bad.data() + 116, &count, 4);
    Bytes o(64 * 1024);
    ByteWriter w(ByteView(o.data(), o.size()));
    CHECK(uc_write_lfd(ConstByteView(bad.data(), bad.size()), small_sections(), options, w) == UcLfdStatus::BadSnapshot);
    bad = snap;
    const uint32_t klv = 0x0001000B;
    std::memcpy(bad.data() + 120, &klv, 4);
    ByteWriter w2(ByteView(o.data(), o.size()));
    CHECK(uc_write_lfd(ConstByteView(bad.data(), bad.size()), small_sections(), options, w2) == UcLfdStatus::BadSnapshot);
  }
  // Nothing unread and an all-zero crash dump: only the LIC and OS records.
  {
    rig.state(0, 0xCABBA9E6, 0xDEADFEED, 64, 64, 8192, 0, 0, 0, 0x00010002);
    for (uint32_t i = 0; i < 4096; ++i) rig.at(rig.section(1) + i, 1)[0] = 0;
    CHECK(rig.log.snapshot(ByteView(snap.data(), snap.size())));
    Bytes o(64 * 1024);
    ByteWriter w(ByteView(o.data(), o.size()));
    CHECK(uc_write_lfd(ConstByteView(snap.data(), snap.size()), small_sections(), UcLfdOptions(), w) == UcLfdStatus::Ok);
    o.resize(w.position());
    std::vector<LfdRecord> r;
    CHECK(read_lfd(o, &version, &r) && r.size() == 5 && r[4].type == 0x4000 && r[4].data == Dwords({4}));
  }
  // Nonsense pointers: the whole event section.
  {
    rig.state(0, 0xCABBA9E6, 0xDEADFEED, 9000, 64, 8192, 0, 0, 0, 7);
    CHECK(rig.log.snapshot(ByteView(snap.data(), snap.size())));
    Bytes o(64 * 1024);
    ByteWriter w(ByteView(o.data(), o.size()));
    CHECK(uc_write_lfd(ConstByteView(snap.data(), snap.size()), small_sections(), UcLfdOptions(), w) == UcLfdStatus::Ok);
    o.resize(w.position());
    std::vector<LfdRecord> r;
    CHECK(read_lfd(o, &version, &r) && r.size() == 6 && r[5].type == 0x2000 && r[5].data.size() == 1 + 2048 && r[5].data[0] == 7);
  }
  // Every single-bit flip of the header page: never out of bounds (ASan), and the stream still parses when the writer says Ok.
  prepare_snapshot(rig);
  CHECK(rig.log.snapshot(ByteView(snap.data(), snap.size())));
  for (uint32_t bit = 0; bit < 200 * 8; ++bit) {
    Bytes bad = snap;
    bad[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Bytes o(64 * 1024);
    ByteWriter w(ByteView(o.data(), o.size()));
    const UcLfdStatus st = uc_write_lfd(ConstByteView(bad.data(), bad.size()), small_sections(), options, w);
    CHECK(st == UcLfdStatus::Ok || st == UcLfdStatus::BadSnapshot);
    if (st == UcLfdStatus::Ok) {
      o.resize(w.position());
      std::vector<LfdRecord> r;
      CHECK(read_lfd(o, &version, &r));
    }
  }
}

// --- State capture

struct CaptureSink final : IUcCaptureSink {
  std::vector<UcCaptureGroup> groups;
  std::vector<UcCapture> captures;
  std::vector<std::vector<UcCaptureReg>> regs;
  void on_group(const UcCaptureGroup& group) override { groups.push_back(group); }
  void on_capture(const UcCaptureGroup&, const UcCapture& capture, ConstByteView registers) override {
    captures.push_back(capture);
    std::vector<UcCaptureReg> r;
    for (uint32_t i = 0; i < capture.entries; ++i) r.push_back(uc_capture_reg(registers, i));
    regs.push_back(r);
  }
};

void put(Bytes& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
// A group as 15.5 lays it out: header (owner, info), then captures (owner, info, lrca, guc_id, entries, guc_mmio_reg x n).
Bytes group_bytes(uint8_t vf, bool partial, uint32_t guc_id, uint32_t first_value) {
  Bytes b;
  put(b, vf);
  put(b, 3 | uint32_t{partial} << 8);
  const uint32_t infos[3] = {0x000, 0x001 | 3 << 4, 0x002 | 3 << 4 | 2 << 8};   // global; class 3; instance 2 of class 3
  const uint32_t counts[3] = {1, 0, 2};
  uint32_t value = first_value;
  for (int c = 0; c < 3; ++c) {
    put(b, vf);
    put(b, infos[c]);
    put(b, 0x1000 + c);
    put(b, guc_id);
    put(b, counts[c] | 0xFC00);   // bits above 9:0 are not part of the count
    for (uint32_t e = 0; e < counts[c]; ++e) {
      put(b, 0x2000 + 4 * e);
      put(b, value++);
      put(b, e);
      put(b, 0);
    }
  }
  return b;
}

void test_capture_parse() {
  const Bytes g1 = group_bytes(0, false, 7, 100), g2 = group_bytes(2, true, 9, 200);
  Bytes both = g1;
  both.insert(both.end(), g2.begin(), g2.end());
  CaptureSink sink;
  UcCaptureParse r = uc_parse_capture(ConstByteView(both.data(), both.size()), sink);
  CHECK(r.error == UcCaptureError::None && r.groups == 2 && r.consumed == both.size());
  CHECK(sink.groups.size() == 2 && !sink.groups[0].partial && sink.groups[1].partial && sink.groups[1].vf == 2 && sink.groups[0].captures == 3);
  CHECK(sink.captures.size() == 6);
  if (sink.captures.size() == 6) {
    CHECK(sink.captures[0].type == UcCaptureType::Global && sink.captures[0].entries == 1 && sink.captures[0].guc_id == 7);
    CHECK(sink.captures[1].type == UcCaptureType::EngineClass && sink.captures[1].capture_class == 3 && sink.captures[1].entries == 0);
    CHECK(sink.captures[2].type == UcCaptureType::EngineInstance && sink.captures[2].engine_instance == 2 && sink.captures[2].lrca == 0x1002);
    CHECK(sink.regs[2].size() == 2 && sink.regs[2][1].offset == 0x2004 && sink.regs[2][1].value == 102 && sink.regs[2][1].flags == 1);
    CHECK(sink.regs[5][0].value == 201 && sink.captures[5].vf == 2);
  }
  CHECK(uc_capture_reg(ConstByteView(both.data(), 16), 1).offset == 0);   // outside the view: zeros
  // Truncation at every length: never an error; whole groups only.
  for (size_t n = 0; n <= both.size(); ++n) {
    CaptureSink s;
    const UcCaptureParse t = uc_parse_capture(ConstByteView(both.data(), n), s);
    CHECK(t.error == UcCaptureError::None);
    const size_t expect = n < g1.size() ? 0 : n < both.size() ? g1.size() : both.size();
    CHECK(t.consumed == expect && s.groups.size() == t.groups);
  }
  // Malformed: zero captures, group type 2, capture type 3, capture class 6.
  const auto bad = [&](size_t at, uint32_t value, UcCaptureError error) {
    Bytes b = g1;
    std::memcpy(b.data() + at, &value, 4);
    CaptureSink s;
    const UcCaptureParse t = uc_parse_capture(ConstByteView(b.data(), b.size()), s);
    CHECK(t.error == error && t.consumed == 0 && s.groups.empty());
  };
  bad(4, 0, UcCaptureError::BadGroup);
  bad(4, 3 | 2 << 8, UcCaptureError::BadGroup);
  bad(12, 3, UcCaptureError::BadCapture);
  bad(12, 6 << 4, UcCaptureError::BadCapture);
  // Every bit flip: no out-of-bounds read (ASan), and consumed never passes the data.
  for (size_t bit = 0; bit < both.size() * 8; ++bit) {
    Bytes b = both;
    b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CaptureSink s;
    const UcCaptureParse t = uc_parse_capture(ConstByteView(b.data(), b.size()), s);
    CHECK(t.consumed <= b.size());
  }
}

void test_capture_stream() {
  DmaArena arena;
  const Bytes g1 = group_bytes(0, false, 7, 100), g2 = group_bytes(1, false, 8, 300);
  Bytes both = g1;
  both.insert(both.end(), g2.begin(), g2.end());
  // Split into two reads at every point, each read itself in two parts (as a wrapped ring gives it).
  for (size_t cut = 0; cut <= both.size(); ++cut) {
    UcCaptureStream stream(arena, 4096);
    CaptureSink s;
    const size_t half = cut / 2;
    CHECK(stream.append(ConstByteView(both.data(), half), ConstByteView(both.data() + half, cut - half), false, s));
    CHECK(stream.append(ConstByteView(both.data() + cut, both.size() - cut), ConstByteView(), false, s));
    CHECK(s.groups.size() == 2 && s.captures.size() == 6 && stream.pending_bytes() == 0 && stream.groups() == 2);
    if (s.regs.size() == 6) CHECK(s.regs[3][0].value == 300 && s.regs[5][1].value == 302);
  }
  // An overrun read drops what was kept and itself.
  UcCaptureStream stream(arena, 4096);
  CaptureSink s;
  CHECK(stream.append(ConstByteView(both.data(), 30), ConstByteView(), false, s) && stream.pending_bytes() == 30);
  CHECK(!stream.append(ConstByteView(both.data(), 10), ConstByteView(), true, s) && stream.pending_bytes() == 0 && stream.dropped_bytes() == 40);
  // Malformed: dropped.
  Bytes junk(16, 0);
  CHECK(!stream.append(ConstByteView(junk.data(), junk.size()), ConstByteView(), false, s) && stream.pending_bytes() == 0);
  // Over the limit.
  UcCaptureStream tight(arena, 128);
  CHECK(tight.append(ConstByteView(both.data(), 100), ConstByteView(), false, s) && tight.pending_bytes() == 100);
  CHECK(!tight.append(ConstByteView(both.data() + 100, 40), ConstByteView(), false, s) && tight.pending_bytes() == 0 && tight.dropped_bytes() == 140);
  // Back in step afterwards.
  CaptureSink s2;
  CHECK(tight.append(ConstByteView(g1.data(), 40), ConstByteView(g1.data() + 40, g1.size() - 40), false, s2) && s2.groups.size() == 1);
}

}  // namespace

int main() {
  test_ranges();
  test_create();
  test_flush();
  test_events_and_actions();
  test_snapshot_lfd();
  test_capture_parse();
  test_capture_stream();
  if (g_failed) {
    printf("IntelUcLogTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcLogTest: all passed\n");
  return 0;
}
