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

// EU stall sampling (Xe2Xe3.md 13.3) against the steering model of tests/FakeIntelXe2Device.hpp: the record layouts of Xe2/Xe3 and
// Xe3P (with truncation and bit-flip cases), rates, the wrap-bit pointers, the open/poll/read/close sequence per Xe-core, overflow,
// reset detection, the 35.11 handshake of workaround 14027054324, the failure paths, and poll and read from several threads.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2EuStall.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kBase = 0xE520, kBaseUpper = 0xE524, kReport = 0xE528, kReport1 = 0xE52C, kCtrl = 0xE53C, kScratch = 0x4F000;

const Xe2PciId* first_id(Xe2Platform platform) {
  for (const Xe2PciId& row : pci_ids()) {
    if (row.platform == platform && row.subplatform == Xe2Subplatform::None) return &row;
  }
  return nullptr;
}

Xe2Identity make_identity(Xe2Platform platform, uint16_t graphics, uint16_t media) {
  Xe2Identity id;
  const Xe2PciId* pci = first_id(platform);
  id.platform = platform;
  id.device_id = pci ? pci->device : 0;
  id.pci_revision = 3;
  id.graphics = graphics_ip(graphics);
  id.media = media_ip(media);
  return id;
}

// Writes `bits` bits of `value` at bit `start` of a little-endian record, one bit at a time (independent of the decoder's method).
void put_bits(uint8_t* record, uint32_t start, uint32_t bits, uint64_t value) {
  for (uint32_t i = 0; i < bits; ++i) {
    const uint32_t b = start + i;
    const uint8_t mask = static_cast<uint8_t>(1u << (b % 8));
    if ((value >> i) & 1) {
      record[b / 8] |= mask;
    } else {
      record[b / 8] &= static_cast<uint8_t>(~mask);
    }
  }
}

struct DocLayout {
  uint32_t ip_bits, counts_start, eu_start, end_bit;
};
// 13.3, as printed.
constexpr DocLayout kDocXe2{29, 29, 109, 112};
constexpr DocLayout kDocXe3p{61, 61, 141, 144};

void make_record(uint8_t* record, const DocLayout& l, uint64_t ip, const uint8_t (&counts)[kEuStallReasons], uint8_t eu, bool end) {
  memset(record, 0, kEuStallRecordBytes);
  put_bits(record, 0, l.ip_bits, ip);
  for (uint32_t n = 0; n < kEuStallReasons; ++n) put_bits(record, l.counts_start + 8 * n, 8, counts[n]);
  put_bits(record, l.eu_start, 3, eu);
  put_bits(record, l.end_bit, 1, end ? 1 : 0);
}

bool same(const Xe2EuStallRecord& a, const Xe2EuStallRecord& b) {
  if (a.ip != b.ip || a.eu != b.eu || a.end != b.end) return false;
  for (uint32_t n = 0; n < kEuStallReasons; ++n) {
    if (a.counts[n] != b.counts[n]) return false;
  }
  return true;
}

void check_layout(EuStallLayout layout, const DocLayout& doc) {
  const uint8_t counts[kEuStallReasons] = {0x11, 0xFF, 0x33, 0x80, 0x01, 0x7E, 0x42, 0xA5, 0x5A, 0xC3};
  const uint64_t ip = doc.ip_bits >= 64 ? ~uint64_t{0} : ((uint64_t{1} << doc.ip_bits) - 1) & 0x1D2C3B4A59687Full;
  uint8_t record[kEuStallRecordBytes];
  make_record(record, doc, ip, counts, 5, true);
  Xe2EuStallRecord r;
  CHECK(decode_eu_stall_record(ConstByteView(record, sizeof(record)), layout, &r));
  CHECK(r.ip == ip && r.ip_byte_offset() == ip << 3 && r.eu == 5 && r.end);
  for (uint32_t n = 0; n < kEuStallReasons; ++n) CHECK(r.counts[n] == counts[n]);
  CHECK(r.count(EuStallReason::ThreadDependency) == 0x11 && r.count(EuStallReason::Active) == 0xC3);
  // Every field at its extremes, alone.
  const uint8_t zero[kEuStallReasons] = {};
  make_record(record, doc, (uint64_t{1} << doc.ip_bits) - 1, zero, 0, false);
  CHECK(decode_eu_stall_record(ConstByteView(record, sizeof(record)), layout, &r) && r.ip == (uint64_t{1} << doc.ip_bits) - 1 &&
        r.eu == 0 && !r.end);
  for (uint32_t n = 0; n < kEuStallReasons; ++n) CHECK(r.counts[n] == 0);
  make_record(record, doc, 0, zero, 7, false);
  CHECK(decode_eu_stall_record(ConstByteView(record, sizeof(record)), layout, &r) && r.ip == 0 && r.eu == 7 && !r.end);

  // Bit flips: flipping one bit of the record changes exactly the field the document puts it in, by that bit, or nothing.
  make_record(record, doc, ip, counts, 5, true);
  Xe2EuStallRecord base;
  CHECK(decode_eu_stall_record(ConstByteView(record, sizeof(record)), layout, &base));
  for (uint32_t bit = 0; bit < kEuStallRecordBytes * 8; ++bit) {
    uint8_t flipped[kEuStallRecordBytes];
    memcpy(flipped, record, sizeof(record));
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Xe2EuStallRecord got;
    CHECK(decode_eu_stall_record(ConstByteView(flipped, sizeof(flipped)), layout, &got));
    Xe2EuStallRecord want = base;
    if (bit < doc.ip_bits) {
      want.ip ^= uint64_t{1} << bit;
    } else if (bit >= doc.counts_start && bit < doc.counts_start + 8 * kEuStallReasons) {
      const uint32_t k = (bit - doc.counts_start) / 8;
      want.counts[k] = static_cast<uint8_t>(want.counts[k] ^ (1u << ((bit - doc.counts_start) % 8)));
    } else if (bit >= doc.eu_start && bit < doc.eu_start + 3) {
      want.eu = static_cast<uint8_t>(want.eu ^ (1u << (bit - doc.eu_start)));
    } else if (bit == doc.end_bit) {
      want.end = !want.end;
    }
    if (!same(got, want)) {
      printf("  layout %u bit %u decoded wrong\n", static_cast<unsigned>(layout), bit);
      CHECK(false);
    }
  }
  // Truncation and over-length: never decoded, `out` untouched.
  std::vector<uint8_t> big(kEuStallRecordBytes + 1, 0xFF);
  for (uint32_t size = 0; size <= kEuStallRecordBytes + 1; ++size) {
    if (size == kEuStallRecordBytes) continue;
    Xe2EuStallRecord untouched;
    untouched.ip = 0x1234;
    CHECK(!decode_eu_stall_record(ConstByteView(big.data(), size), layout, &untouched));
    CHECK(untouched.ip == 0x1234);
  }
}

void test_records() {
  CHECK(eu_stall_layout(2001) == EuStallLayout::Xe2);
  CHECK(eu_stall_layout(2004) == EuStallLayout::Xe2);
  CHECK(eu_stall_layout(3000) == EuStallLayout::Xe2);
  CHECK(eu_stall_layout(3005) == EuStallLayout::Xe2);
  CHECK(eu_stall_layout(3510) == EuStallLayout::Xe3p);
  CHECK(eu_stall_layout(3511) == EuStallLayout::Xe3p);
  check_layout(EuStallLayout::Xe2, kDocXe2);
  check_layout(EuStallLayout::Xe3p, kDocXe3p);
}

void test_rates_and_pointers() {
  const uint32_t doc[] = {251, 502, 753, 1004, 1255, 1506, 1757};
  for (uint32_t m = 1; m <= 7; ++m) {
    CHECK(eu_stall_rate_cycles(m) == doc[m - 1]);
    uint32_t got = 0;
    CHECK(eu_stall_multiplier(doc[m - 1], &got) && got == m);
  }
  CHECK(eu_stall_rate_cycles(0) == 0 && eu_stall_rate_cycles(8) == 0 && eu_stall_rate_cycles(0xFFFFFFFFu) == 0);
  for (uint32_t bad : {0u, 1u, 250u, 252u, 500u, 2008u, 0xFFFFFFFFu}) {
    uint32_t got = 99;
    CHECK(!eu_stall_multiplier(bad, &got) && got == 99);
  }
  // Pointers: 64-byte lines over twice the 512 KiB area (8192 lines, one wrap bit).
  CHECK(kEuStallAreaLines == 8192 && kEuStallPointerModulus == 16384);
  CHECK(eu_stall_span(0, 0).valid && eu_stall_span(0, 0).bytes == 0);
  CHECK(eu_stall_span(5, 5).bytes == 0);
  CHECK(eu_stall_span(0, 3).bytes == 3 * 64);
  CHECK(eu_stall_span(0, 8192).valid && eu_stall_span(0, 8192).bytes == 512 * 1024);       // full: only the wrap bit differs
  CHECK(eu_stall_span(8192, 0).valid && eu_stall_span(8192, 0).bytes == 512 * 1024);
  CHECK(eu_stall_span(16383, 0).bytes == 64);                                               // across the pointer wrap
  CHECK(eu_stall_span(8190, 8194).bytes == 4 * 64);
  CHECK(!eu_stall_span(0, 8193).valid && eu_stall_span(0, 8193).bytes == 0);
  CHECK(!eu_stall_span(100, 99).valid);
  CHECK(eu_stall_area_offset(0) == 0 && eu_stall_area_offset(8191) == 8191 * 64 && eu_stall_area_offset(8192) == 0 &&
        eu_stall_area_offset(8194) == 128);

  Xe2Topology t;
  CHECK(eu_stall_buffer_bytes(t) == 0);
  t.geometry_dss[0] = 1;
  CHECK(eu_stall_buffer_bytes(t) == 512 * 1024);
  t.compute_dss[0] = 1u << 5;
  CHECK(eu_stall_buffer_bytes(t) == 6 * 512 * 1024);   // Xe-cores 0 to 5; fused-off ones keep their area
  t.compute_dss[2] = 1u << 3;
  CHECK(eu_stall_buffer_bytes(t) == (64 + 3 + 1) * uint64_t{512 * 1024});
}

// A primary GT with Xe-cores 0, 1, 3 and 5 (2 and 4 fused off), four per steering group.
struct Rig {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio{dev.regs, false};
  Xe2Identity id;
  Xe2Topology topology;
  IntelXe2Steering steering;
  IntelXe2Forcewake forcewake;
  std::vector<uint8_t> buffer;
  std::atomic<uint32_t> scratch_writes{0};

  Rig(Xe2Platform platform, uint16_t graphics, uint16_t media, uint32_t dss_word0 = 0x2B)
      : id(make_identity(platform, graphics, media)),
        topology(make_topology(dss_word0)),
        steering(mmio, time, graphics, media),
        forcewake(mmio, time, id, media_ip_engines(media)) {
    dev.add_xe2_wells();
    dev.add_steering(0);
    const std::vector<std::pair<uint32_t, uint32_t>> present = {{0, 0}, {0, 1}, {0, 3}, {1, 1}};
    dev.add_replicated(0, kBase, present);
    dev.add_replicated(0, kBaseUpper, present, 0xDEAD);
    dev.add_replicated(0, kReport, present, 0, true);
    dev.add_replicated(0, kReport1, present, 0, true);
    dev.add_replicated(0, kCtrl, present, 0, true);
    steering.set_targets(Gt::Primary, compute_steer_targets(topology, media, 4));
    steering.init(Gt::Primary);
    buffer.assign(eu_stall_buffer_bytes(topology), 0);
  }
  static Xe2Topology make_topology(uint32_t word0) {
    Xe2Topology t;
    t.gt = Gt::Primary;
    t.dss_words = 3;
    t.geometry_dss[0] = word0 & 0xF;
    t.compute_dss[0] = word0 & ~0xFu;
    return t;
  }
  // The scratch-register acknowledge of 14027054324: follows the request unless `never`.
  void add_handshake(bool ack_enable, bool ack_disable) {
    dev.regs.define(kScratch).on_write([this, ack_enable, ack_disable](uint64_t value) {
      scratch_writes.fetch_add(1);
      if ((value & (1u << 5)) && ack_enable) dev.regs.poke(kScratch, 3u << 5);
      if ((value & (1u << 6)) && ack_disable) dev.regs.poke(kScratch, 0);
      if ((value & (1u << 6)) && !ack_disable) dev.regs.poke(kScratch, 3u << 5);
    });
  }
  uint32_t value(uint32_t offset, uint32_t group, uint32_t instance) {
    uint32_t v = 0xFFFFFFFFu;
    CHECK(dev.instance_value(offset, group, instance, &v));
    return v;
  }
  // The hardware side: `lines` records written into Xe-core `core`'s area from pointer `from`; each record's IP names core and line.
  uint32_t produce(uint32_t core, uint32_t group, uint32_t instance, uint32_t from, uint32_t lines) {
    uint32_t p = from;
    for (uint32_t i = 0; i < lines; ++i) {
      uint8_t* rec = buffer.data() + core * kEuStallAreaBytes + eu_stall_area_offset(p);
      const uint8_t counts[kEuStallReasons] = {static_cast<uint8_t>(i), 0, 0, 0, 0, 0, 0, 0, 0, 1};
      make_record(rec, kDocXe2, (uint64_t{core} << 20) | (p % kEuStallAreaLines), counts, static_cast<uint8_t>(core & 7), false);
      p = (p + 1) % kEuStallPointerModulus;
    }
    const uint32_t old = value(kReport, group, instance);
    dev.set_instance_value(kReport, group, instance, (old & 0x2u) | (p << 2));
    return p;
  }
  Xe2EuStallConfig config(uint32_t multiplier = 3) {
    Xe2EuStallConfig c;
    c.ggtt_address = 0x00400000;
    c.buffer = ConstByteView(buffer.data(), buffer.size());
    c.rate_multiplier = multiplier;
    return c;
  }
};

uint64_t record_ip(const std::vector<uint8_t>& out, uint32_t index) {
  Xe2EuStallRecord r;
  if (!decode_eu_stall_record(ConstByteView(out.data() + index * 64, 64), EuStallLayout::Xe2, &r)) return ~uint64_t{0};
  return r.ip;
}

void test_stream_sequence() {
  Rig rig(Xe2Platform::LunarLake, 2004, 2000);
  IntelXe2EuStall stall(rig.mmio, rig.steering, rig.forcewake, rig.time, rig.id, rig.topology, false);
  CHECK(stall.supported() && stall.layout() == EuStallLayout::Xe2);
  CHECK(rig.buffer.size() == 6 * kEuStallAreaBytes);
  // A previous session left Xe-core 1 with an overflow and its write pointer at 10, Xe-core 5 at 8190 (near the area's end).
  rig.dev.set_instance_value(kReport, 0, 1, (10u << 2) | 2u);
  rig.dev.set_instance_value(kReport, 1, 1, 8190u << 2);
  CHECK(stall.poll().status == EuStallStatus::NotOpen);
  CHECK(stall.close() == EuStallStatus::NotOpen);

  CHECK(stall.open(rig.config(3)) == EuStallStatus::Ok);
  CHECK(stall.is_open());
  CHECK(stall.open(rig.config(3)) == EuStallStatus::AlreadyOpen);
  CHECK(rig.forcewake.gt(Gt::Primary).users(Domain::Render) == 1 && rig.forcewake.gt(Gt::Primary).users(Domain::Gt) == 1);
  // Step 2: the overflow cleared, every read pointer at its write pointer.
  CHECK(rig.value(kReport, 0, 1) == (10u << 2));
  CHECK(rig.value(kReport1, 0, 0) == 0 && rig.value(kReport1, 0, 1) == (10u << 2) && rig.value(kReport1, 1, 1) == (8190u << 2));
  CHECK(rig.value(kReport1, 0, 3) == 0);
  // Step 3: MOCS = uncached index 3 x 2 in 9:3, rate 3 in 2:0; BASE_UPPER 0; BASE = address | size code 2 << 3 | enable.
  for (auto gi : {std::pair<uint32_t, uint32_t>{0, 0}, {0, 1}, {0, 3}, {1, 1}}) {
    CHECK(rig.value(kCtrl, gi.first, gi.second) == ((6u << 3) | 3u));
    CHECK(rig.value(kBaseUpper, gi.first, gi.second) == 0);
    CHECK(rig.value(kBase, gi.first, gi.second) == (0x00400000u | (2u << 3) | 2u));
  }
  CHECK(rig.scratch_writes.load() == 0 && rig.dev.regs.peek(kScratch) == 0);   // no handshake on 20.04

  EuStallPoll p = stall.poll();
  CHECK(p.status == EuStallStatus::Ok && p.bytes_available == 0 && !p.dropped);
  EuStallRead r = stall.read(ByteView(nullptr, 0));
  CHECK(r.status == EuStallStatus::Ok && r.bytes == 0 && !r.dropped);

  // Xe-core 0 writes 3 records; Xe-core 5 writes 4 across the end of its area (lines 8190, 8191, 0, 1).
  CHECK(rig.produce(0, 0, 0, 0, 3) == 3);
  CHECK(rig.produce(5, 1, 1, 8190, 4) == 8194);
  p = stall.poll();
  CHECK(p.status == EuStallStatus::Ok && p.bytes_available == 7 * 64 && !p.dropped);

  // An output of 5 records and a bit: whole records only.
  std::vector<uint8_t> out(5 * 64 + 10, 0xEE);
  r = stall.read(ByteView(out.data(), out.size()));
  CHECK(r.status == EuStallStatus::Ok && r.bytes == 5 * 64 && !r.dropped);
  CHECK(record_ip(out, 0) == 0 && record_ip(out, 1) == 1 && record_ip(out, 2) == 2);
  CHECK(record_ip(out, 3) == ((5u << 20) | 8190) && record_ip(out, 4) == ((5u << 20) | 8191));
  CHECK(out[5 * 64] == 0xEE);
  CHECK(rig.value(kReport1, 0, 0) == (3u << 2) && rig.value(kReport1, 1, 1) == (8192u << 2));
  p = stall.poll();
  CHECK(p.bytes_available == 2 * 64);
  r = stall.read(ByteView(out.data(), out.size()));
  CHECK(r.bytes == 2 * 64 && record_ip(out, 0) == (5u << 20) && record_ip(out, 1) == ((5u << 20) | 1));
  CHECK(rig.value(kReport1, 1, 1) == (8194u << 2));
  CHECK(stall.poll().bytes_available == 0);

  // A full area (pointers differ only in the wrap bit): 512 KiB, read in one go.
  rig.produce(3, 0, 3, 0, kEuStallAreaLines);
  CHECK(rig.value(kReport, 0, 3) == (8192u << 2));
  p = stall.poll();
  CHECK(p.bytes_available == kEuStallAreaBytes);
  std::vector<uint8_t> whole(kEuStallAreaBytes + 64);
  r = stall.read(ByteView(whole.data(), whole.size()));
  CHECK(r.bytes == kEuStallAreaBytes && record_ip(whole, 0) == (3u << 20) && record_ip(whole, 8191) == ((3u << 20) | 8191));
  CHECK(rig.value(kReport1, 0, 3) == (8192u << 2));

  // Overflow: poll reports it, read clears the bit (masked write of 0) and reports it once.
  rig.dev.set_instance_value(kReport, 0, 1, rig.value(kReport, 0, 1) | 2u);
  p = stall.poll();
  CHECK(p.dropped);
  r = stall.read(ByteView(out.data(), out.size()));
  CHECK(r.dropped && (rig.value(kReport, 0, 1) & 2u) == 0 && (rig.value(kReport, 0, 1) >> 2) == 10);
  CHECK(!stall.poll().dropped && !stall.read(ByteView(out.data(), out.size())).dropped);

  // A distance no hardware produces (more than one area): reported as lost data, and the area resynchronised.
  rig.dev.set_instance_value(kReport, 0, 0, (3u + 9000u) << 2);
  p = stall.poll();
  CHECK(p.dropped && p.bytes_available == 0);
  r = stall.read(ByteView(out.data(), out.size()));
  CHECK(r.dropped && r.bytes == 0 && rig.value(kReport1, 0, 0) == (9003u << 2));
  CHECK(!stall.poll().dropped);

  // A reset cleared the unit: EUSTALL_BASE reads 0.
  rig.dev.set_instance_value(kBase, 0, 0, 0);
  CHECK(stall.poll().status == EuStallStatus::Reset);
  CHECK(stall.read(ByteView(out.data(), out.size())).status == EuStallStatus::Reset);
  CHECK(stall.poll().status == EuStallStatus::Reset);   // stays reset until reopened
  CHECK(stall.close() == EuStallStatus::Ok);
  CHECK(!stall.is_open() && rig.value(kBase, 0, 1) == 0 && rig.value(kBase, 1, 1) == 0);
  CHECK(rig.forcewake.gt(Gt::Primary).users(Domain::Render) == 0 && rig.forcewake.gt(Gt::Primary).users(Domain::Gt) == 0);
  CHECK(stall.read(ByteView(out.data(), out.size())).status == EuStallStatus::NotOpen);
  // Reopened after the reset: works again.
  CHECK(stall.open(rig.config(7)) == EuStallStatus::Ok && rig.value(kCtrl, 0, 0) == ((6u << 3) | 7u));
  CHECK(stall.poll().status == EuStallStatus::Ok);
  CHECK(stall.close() == EuStallStatus::Ok);
  CHECK(rig.dev.protocol_errors() == 0);
}

void test_failures() {
  {
    Rig rig(Xe2Platform::Battlemage, 2001, 1301);
    IntelXe2EuStall stall(rig.mmio, rig.steering, rig.forcewake, rig.time, rig.id, rig.topology, false);
    Xe2EuStallConfig c = rig.config();
    c.rate_multiplier = 0;
    CHECK(stall.open(c) == EuStallStatus::BadArgument);
    c.rate_multiplier = 8;
    CHECK(stall.open(c) == EuStallStatus::BadArgument);
    c = rig.config();
    c.ggtt_address = 0x00400020;   // not 64-byte aligned
    CHECK(stall.open(c) == EuStallStatus::BadArgument);
    c = rig.config();
    c.ggtt_address = 0xFFFC0000u;  // the buffer would cross 4 GiB
    CHECK(stall.open(c) == EuStallStatus::BadArgument);
    c = rig.config();
    c.ggtt_address = static_cast<uint32_t>((uint64_t{1} << 32) - rig.buffer.size());   // ends exactly at 4 GiB: fine
    CHECK(stall.open(c) == EuStallStatus::Ok);
    CHECK(stall.close() == EuStallStatus::Ok);
    c = rig.config();
    c.buffer = ConstByteView(rig.buffer.data(), rig.buffer.size() - 64);   // misses the end of Xe-core 5's area
    CHECK(stall.open(c) == EuStallStatus::BadArgument);
    CHECK(rig.dev.replicated_writes(kBase) == 2 && !stall.is_open());   // only the good open and its close touched BASE
    CHECK(rig.forcewake.gt(Gt::Primary).users(Domain::Render) == 0);
  }
  {
    // A virtual function, and a GT without Xe-cores.
    Rig rig(Xe2Platform::LunarLake, 2004, 2000);
    IntelXe2EuStall vf(rig.mmio, rig.steering, rig.forcewake, rig.time, rig.id, rig.topology, true);
    CHECK(!vf.supported() && vf.open(rig.config()) == EuStallStatus::Unsupported);
    Xe2Topology none;
    IntelXe2EuStall empty(rig.mmio, rig.steering, rig.forcewake, rig.time, rig.id, none, false);
    CHECK(!empty.supported() && empty.open(rig.config()) == EuStallStatus::Unsupported);
    Xe2Topology media = Rig::make_topology(0x2B);
    media.gt = Gt::Media;
    IntelXe2EuStall on_media(rig.mmio, rig.steering, rig.forcewake, rig.time, rig.id, media, false);
    CHECK(!on_media.supported());
    CHECK(rig.dev.replicated_writes(kBase) == 0);
  }
  {
    // The render well never acknowledges.
    FakeIntelXe2Device dev;
    dev.add_xe2_wells(FakeIntelXe2Device::Mode::Never);
    dev.add_steering(0);
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    const Xe2Identity id = make_identity(Xe2Platform::LunarLake, 2004, 2000);
    const Xe2Topology topology = Rig::make_topology(0x3);
    IntelXe2Steering steering(mmio, time, 2004, 2000);
    IntelXe2Forcewake forcewake(mmio, time, id, media_ip_engines(2000));
    std::vector<uint8_t> buffer(eu_stall_buffer_bytes(topology));
    IntelXe2EuStall stall(mmio, steering, forcewake, time, id, topology, false);
    Xe2EuStallConfig c;
    c.ggtt_address = 0x10000;
    c.buffer = ConstByteView(buffer.data(), buffer.size());
    CHECK(stall.open(c) == EuStallStatus::Forcewake && !stall.is_open());
  }
  {
    // A stream left open is closed by the destructor.
    Rig rig(Xe2Platform::PantherLake, 3000, 3000);
    {
      IntelXe2EuStall stall(rig.mmio, rig.steering, rig.forcewake, rig.time, rig.id, rig.topology, false);
      CHECK(stall.open(rig.config()) == EuStallStatus::Ok);
    }
    CHECK(rig.value(kBase, 0, 0) == 0 && rig.forcewake.gt(Gt::Primary).users(Domain::Render) == 0);
  }
  for (uint32_t s = 0; s < 8; ++s) CHECK(eu_stall_status_name(static_cast<EuStallStatus>(s))[0] != '?');
}

void test_handshake_14027054324() {
  {
    // Crescent Island (35.11): enable and disable handshakes; the Xe3P layout; uncached MOCS index 1.
    Rig rig(Xe2Platform::CrescentIsland, 3511, 3503);
    rig.add_handshake(true, true);
    IntelXe2EuStall stall(rig.mmio, rig.steering, rig.forcewake, rig.time, rig.id, rig.topology, false);
    CHECK(stall.layout() == EuStallLayout::Xe3p);
    CHECK(stall.open(rig.config(1)) == EuStallStatus::Ok);
    CHECK(rig.scratch_writes.load() == 1 && rig.dev.regs.peek(kScratch) == (3u << 5));
    CHECK(rig.value(kCtrl, 0, 0) == ((2u << 3) | 1u));
    CHECK(stall.close() == EuStallStatus::Ok);
    CHECK(rig.scratch_writes.load() == 2 && rig.dev.regs.peek(kScratch) == 0);
  }
  {
    // Nova Lake (35.10) has no handshake.
    Rig rig(Xe2Platform::NovaLakeP, 3510, 3500);
    rig.add_handshake(true, true);
    IntelXe2EuStall stall(rig.mmio, rig.steering, rig.forcewake, rig.time, rig.id, rig.topology, false);
    CHECK(stall.layout() == EuStallLayout::Xe3p);
    CHECK(stall.open(rig.config()) == EuStallStatus::Ok && stall.close() == EuStallStatus::Ok);
    CHECK(rig.scratch_writes.load() == 0);
  }
  {
    // No acknowledge: the open fails after 10 ms, withdraws the request and releases the wells.
    Rig rig(Xe2Platform::CrescentIsland, 3511, 3503);
    rig.add_handshake(false, true);
    IntelXe2EuStall stall(rig.mmio, rig.steering, rig.forcewake, rig.time, rig.id, rig.topology, false);
    const uint64_t before = rig.time.now_us();
    CHECK(stall.open(rig.config()) == EuStallStatus::HandshakeTimeout);
    CHECK(rig.time.now_us() - before >= kEuStallHandshakeTimeoutUs);
    CHECK(!stall.is_open() && rig.forcewake.gt(Gt::Primary).users(Domain::Render) == 0);
    CHECK(rig.scratch_writes.load() == 2 && rig.dev.replicated_writes(kBase) == 0);
  }
  {
    // The disable acknowledge never clears: closed anyway, the timeout reported.
    Rig rig(Xe2Platform::CrescentIsland, 3511, 3503);
    rig.add_handshake(true, false);
    IntelXe2EuStall stall(rig.mmio, rig.steering, rig.forcewake, rig.time, rig.id, rig.topology, false);
    CHECK(stall.open(rig.config()) == EuStallStatus::Ok);
    CHECK(stall.close() == EuStallStatus::HandshakeTimeout);
    CHECK(!stall.is_open() && rig.value(kBase, 0, 0) == 0 && rig.forcewake.gt(Gt::Primary).users(Domain::Gt) == 0);
  }
}

void test_threads() {
  // A producer advances Xe-core 0 and Xe-core 5 one record at a time while two threads poll and read; every record arrives once.
  Rig rig(Xe2Platform::LunarLake, 2004, 2000);
  IntelXe2EuStall stall(rig.mmio, rig.steering, rig.forcewake, rig.time, rig.id, rig.topology, false);
  CHECK(stall.open(rig.config()) == EuStallStatus::Ok);
  constexpr uint32_t kSteps = 1500;
  std::atomic<bool> done{false};
  std::atomic<uint64_t> read_bytes{0};
  std::atomic<uint32_t> errors{0};
  std::thread producer([&] {
    for (uint32_t i = 0; i < kSteps; ++i) {
      // Only the pointers move (the record contents are not touched while readers copy).
      rig.dev.set_instance_value(kReport, 0, 0, ((i + 1) % kEuStallPointerModulus) << 2);
      rig.dev.set_instance_value(kReport, 1, 1, ((i + 1) % kEuStallPointerModulus) << 2);
    }
    done = true;
  });
  auto reader = [&] {
    std::vector<uint8_t> out(7 * 64);
    while (!done.load()) {
      const EuStallPoll p = stall.poll();
      if (p.status != EuStallStatus::Ok || p.dropped) errors.fetch_add(1);
      const EuStallRead r = stall.read(ByteView(out.data(), out.size()));
      if (r.status != EuStallStatus::Ok || r.dropped) errors.fetch_add(1);
      read_bytes.fetch_add(r.bytes);
    }
  };
  std::thread a(reader), b(reader);
  producer.join();
  a.join();
  b.join();
  std::vector<uint8_t> out(kEuStallAreaBytes);
  for (;;) {
    const EuStallRead r = stall.read(ByteView(out.data(), out.size()));
    if (r.bytes == 0) break;
    read_bytes.fetch_add(r.bytes);
  }
  CHECK(errors.load() == 0);
  CHECK(read_bytes.load() == uint64_t{2} * kSteps * 64);
  CHECK(rig.value(kReport1, 0, 0) == (kSteps << 2) && rig.value(kReport1, 1, 1) == (kSteps << 2));
  CHECK(stall.close() == EuStallStatus::Ok && rig.dev.protocol_errors() == 0);
}

}  // namespace

int main() {
  test_records();
  test_rates_and_pointers();
  test_stream_sequence();
  test_failures();
  test_handshake_14027054324();
  test_threads();
  if (g_failed) {
    printf("IntelXe2EuStallTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2EuStallTest: all passed\n");
  return 0;
}
