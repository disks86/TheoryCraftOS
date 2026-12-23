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

// Microsequences and the shared job structures (Agx.md 10.11, 10.16, 17.4; Agx.Firmware.md 2 and 3): the operation headers of the 10.11
// table, the builder (offsets, restart branch, overflow, absent fields), the walker with truncation at every length and bit flips, the
// attachment decoder (limits, rounding, pad and flags, truncation and bit flips) and writer, the register list, JobMeta, EncoderParams and
// the timestamp pointers at the offsets typed from the tables.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxJob.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxMicrosequence.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxWorkQueue.hpp"

using namespace hardware;
using namespace hardware::agx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace M = fw::microseq;
namespace J = fw::job;
using fw::Combination;

constexpr Combination kAll[] = {Combination::G13_V12_3, Combination::G14_V12_4, Combination::G13_V13_5, Combination::G14_V13_5, Combination::G14X_V13_5};

template <class T>
T get(const uint8_t* p) {
  T v;
  memcpy(&v, p, sizeof(T));
  return v;
}
template <class T>
void put(uint8_t* p, T v) {
  memcpy(p, &v, sizeof(T));
}

void test_headers() {
  CHECK(microseq::wait_for_idle_header(microseq::Pipe::Vertex) == 0x101);
  CHECK(microseq::wait_for_idle_header(microseq::Pipe::Fragment) == 0x10001);
  CHECK(microseq::wait_for_idle_header(microseq::Pipe::Compute) == 0x800001);
  CHECK(microseq::kWaitForIdle2Header == 0x02);
  CHECK(microseq::timestamp_header(true) == 0x80000019u && microseq::timestamp_header(false) == 0x19);
  CHECK(microseq::kRetireStampHeader == 0x40000018u);
  // Sizes per combination, typed from Agx.Firmware.md 3.
  const uint32_t start_compute[5] = {0x154, 0x154, 0x16c, 0x16c, 0x174}, finalize_compute[5] = {0x64, 0x6c, 0x7c, 0x7c, 0x7c};
  const uint32_t start_vertex[5] = {0x17c, 0x17c, 0x18c, 0x18c, 0x194}, finalize_vertex[5] = {0x74, 0x7c, 0x84, 0x84, 0x84};
  const uint32_t start_fragment[5] = {0x194, 0x194, 0x1ac, 0x1ac, 0x1b4}, finalize_fragment[5] = {0x9c, 0xa4, 0xb4, 0xb4, 0xb4};
  const uint32_t timestamp[5] = {0x34, 0x34, 0x3c, 0x3c, 0x3c};
  for (uint32_t i = 0; i < 5; ++i) {
    const Combination c = kAll[i];
    CHECK(agx_microsequence_op_bytes(microseq::kOpStartCompute, c) == start_compute[i]);
    CHECK(agx_microsequence_op_bytes(microseq::kOpFinalizeCompute, c) == finalize_compute[i]);
    CHECK(agx_microsequence_op_bytes(microseq::kOpStartVertex, c) == start_vertex[i]);
    CHECK(agx_microsequence_op_bytes(microseq::kOpFinalizeVertex, c) == finalize_vertex[i]);
    CHECK(agx_microsequence_op_bytes(microseq::kOpStartFragment, c) == start_fragment[i]);
    CHECK(agx_microsequence_op_bytes(microseq::kOpFinalizeFragment, c) == finalize_fragment[i]);
    CHECK(agx_microsequence_op_bytes(microseq::kOpTimestamp, c) == timestamp[i]);
    CHECK(agx_microsequence_op_bytes(microseq::kOpWaitForIdle, c) == 4 && agx_microsequence_op_bytes(microseq::kOpWaitForIdle2, c) == 4 &&
          agx_microsequence_op_bytes(microseq::kOpRetireStamp, c) == 4);
    // Opcodes the document gives no layout for.
    for (uint32_t op : {0x00u, 0x03u, 0x04u, 0x0eu, 0x16u, 0x26u, 0x27u, 0x2bu, 0x2cu, 0x3fu}) CHECK(agx_microsequence_op_bytes(op, c) == 0);
    // The longest sequence fits the inline buffer.
    CHECK(start_fragment[i] + 2 * timestamp[i] + 4 + finalize_fragment[i] + 4 <= microseq::kMaxBytes);
  }
}

// A compute-shaped sequence: Start, Timestamp, wait, Timestamp, Finalize, Retire.
std::vector<uint8_t> sample_sequence(Combination c, uint32_t* finalize_at = nullptr, int32_t* restart = nullptr) {
  AgxMicrosequenceBuilder b(c);
  uint32_t start = 99;
  AgxFwView s = b.add<M::StartCompute>(&start);
  s.set(M::StartCompute::header, microseq::kOpStartCompute);
  b.absorb(s);
  AgxFwView t = b.add<M::Timestamp>();
  t.set(M::Timestamp::header, microseq::timestamp_header(true));
  b.absorb(t);
  AgxFwView w = b.add<M::WaitForIdle>();
  w.set(M::WaitForIdle::header, microseq::wait_for_idle_header(microseq::Pipe::Compute));
  b.absorb(w);
  AgxFwView t2 = b.add<M::Timestamp>();
  t2.set(M::Timestamp::header, microseq::timestamp_header(false));
  b.absorb(t2);
  const int32_t off = b.offset_to(start);
  uint32_t fin_at = 0;
  AgxFwView f = b.add<M::FinalizeCompute>(&fin_at);
  f.set(M::FinalizeCompute::header, microseq::kOpFinalizeCompute);
  f.set_signed(M::FinalizeCompute::restart_branch_offset, off);
  b.absorb(f);
  AgxFwView r = b.add<M::RetireStamp>();
  r.set(M::RetireStamp::header, microseq::kRetireStampHeader);
  b.absorb(r);
  CHECK(b.ok() && start == 0);
  if (finalize_at) *finalize_at = fin_at;
  if (restart) *restart = off;
  std::vector<uint8_t> out(b.size());
  CHECK(b.copy_to(ByteView(out.data(), out.size())) == Status::Ok);
  return out;
}

void test_builder() {
  for (uint32_t i = 0; i < 5; ++i) {
    const Combination c = kAll[i];
    uint32_t fin = 0;
    int32_t restart = 0;
    const std::vector<uint8_t> seq = sample_sequence(c, &fin, &restart);
    const uint32_t sc = agx_microsequence_op_bytes(microseq::kOpStartCompute, c), ts = agx_microsequence_op_bytes(microseq::kOpTimestamp, c);
    const uint32_t fc = agx_microsequence_op_bytes(microseq::kOpFinalizeCompute, c);
    CHECK(seq.size() == sc + 2 * ts + 4 + fc + 4);
    CHECK(fin == sc + 2 * ts + 4 && restart == -static_cast<int32_t>(fin));   // back to offset 0
    CHECK(get<uint32_t>(seq.data()) == 0x29 && get<uint32_t>(seq.data() + sc) == 0x80000019u && get<uint32_t>(seq.data() + sc + ts) == 0x800001);
    CHECK(get<uint32_t>(seq.data() + sc + ts + 4) == 0x19 && get<uint32_t>(seq.data() + fin) == 0x2a);
    const uint32_t restart_at[5] = {0x5c, 0x64, 0x58, 0x58, 0x58};   // FinalizeCompute restart_branch_offset (3.12)
    CHECK(get<int32_t>(seq.data() + fin + restart_at[i]) == restart);
    CHECK(get<uint32_t>(seq.data() + seq.size() - 4) == 0x40000018u);
    // Walk it back.
    std::vector<AgxMicrosequenceOp> ops;
    CHECK(agx_walk_microsequence(ConstByteView(seq.data(), seq.size()), c, [&](const AgxMicrosequenceOp& op) { ops.push_back(op); }) == Status::Ok);
    CHECK(ops.size() == 6 && ops[0].opcode == 0x29 && ops[1].opcode == 0x19 && ops[2].opcode == 0x01 && ops[2].header == 0x800001 && ops[3].opcode == 0x19 &&
          ops[4].opcode == 0x2a && ops[4].offset == fin && ops[5].opcode == 0x18 && ops[5].offset + 4 == seq.size());
  }
  // A field the combination lacks fails the operation and, absorbed, the sequence.
  {
    AgxMicrosequenceBuilder b(Combination::G13_V12_3);
    AgxFwView s = b.add<M::StartCompute>();
    s.set(M::StartCompute::counter, 1);   // V >= 13.0b4 only
    CHECK(!s.ok());
    b.absorb(s);
    CHECK(!b.ok());
    uint8_t out[0x400];
    CHECK(b.copy_to(ByteView(out, sizeof(out))) == Status::Invalid);
  }
  // A value too wide for its field.
  {
    AgxMicrosequenceBuilder b(Combination::G13_V13_5);
    AgxFwView f = b.add<M::FinalizeCompute>();
    f.set_signed(M::FinalizeCompute::restart_branch_offset, -0x80000001ll);
    b.absorb(f);
    CHECK(!b.ok());
  }
  // Overflow of the inline buffer: StartFragment repeatedly.
  {
    AgxMicrosequenceBuilder b(Combination::G14X_V13_5);
    uint32_t added = 0;
    while (b.ok() && added < 10) {
      AgxFwView s = b.add<M::StartFragment>();
      if (s.ok()) ++added;
      b.absorb(s);
    }
    CHECK(!b.ok() && added == microseq::kMaxBytes / 0x1b4 && b.size() == added * 0x1b4);
  }
  // copy_to: short target, empty builder.
  {
    AgxMicrosequenceBuilder b(Combination::G13_V13_5);
    uint8_t out[8];
    CHECK(b.copy_to(ByteView(out, sizeof(out))) == Status::Invalid);   // empty
    AgxFwView r = b.add<M::RetireStamp>();
    r.set(M::RetireStamp::header, microseq::kRetireStampHeader);
    b.absorb(r);
    CHECK(b.copy_to(ByteView(out, 3)) == Status::Invalid && b.copy_to(ByteView(out, 4)) == Status::Ok && get<uint32_t>(out) == 0x40000018u);
    CHECK(b.offset_to(0) == -4);
  }
}

void test_walker_failures() {
  for (const Combination c : kAll) {
    const std::vector<uint8_t> seq = sample_sequence(c);
    // Every truncation is refused (the end operation is the last 4 bytes).
    for (size_t n = 0; n < seq.size(); ++n) {
      uint32_t seen = 0;
      CHECK(agx_walk_microsequence(ConstByteView(seq.data(), n), c, [&](const AgxMicrosequenceOp&) { ++seen; }) == Status::Invalid);
      CHECK(seen <= 5);
    }
    // Trailing bytes after the end are not read.
    std::vector<uint8_t> longer = seq;
    longer.resize(seq.size() + 13, 0xAB);
    CHECK(agx_walk_microsequence(ConstByteView(longer.data(), longer.size()), c, [](const AgxMicrosequenceOp&) {}) == Status::Ok);
    // No end operation.
    std::vector<uint8_t> open = seq;
    put<uint32_t>(open.data() + open.size() - 4, microseq::kWaitForIdle2Header);
    CHECK(agx_walk_microsequence(ConstByteView(open.data(), open.size()), c, [](const AgxMicrosequenceOp&) {}) == Status::Invalid);
    // An opcode without a layout (Complete, Abort, the register writes).
    for (uint32_t op : {0x2bu, 0x2cu, 0x04u}) {
      std::vector<uint8_t> bad = seq;
      put<uint32_t>(bad.data(), op);
      CHECK(agx_walk_microsequence(ConstByteView(bad.data(), bad.size()), c, [](const AgxMicrosequenceOp&) {}) == Status::Invalid);
    }
    // Bit flips anywhere: the walker never reads past the buffer (ASan) and accepts only a sequence it can size to its end.
    for (size_t byte = 0; byte < seq.size(); ++byte) {
      for (uint32_t bit = 0; bit < 8; ++bit) {
        std::vector<uint8_t> flipped = seq;
        flipped[byte] ^= static_cast<uint8_t>(1u << bit);
        uint64_t covered = 0;
        const Status s = agx_walk_microsequence(ConstByteView(flipped.data(), flipped.size()), c, [&](const AgxMicrosequenceOp& op) {
          CHECK(op.offset == covered && op.bytes > 0 && op.offset + op.bytes <= flipped.size());
          covered += op.bytes;
        });
        if (s == Status::Ok) CHECK(covered <= flipped.size());
      }
    }
  }
}

std::vector<uint8_t> user_attachments(uint32_t count, uint64_t size = 1000) {
  std::vector<uint8_t> out(count * 24, 0);
  for (uint32_t i = 0; i < count; ++i) {
    put<uint64_t>(out.data() + i * 24, 0x1000000ull * (i + 1));
    put<uint64_t>(out.data() + i * 24 + 8, size + i);
  }
  return out;
}

void test_attachments() {
  AgxAttachments a;
  CHECK(agx_decode_attachments(ConstByteView(), &a) == Status::Ok && a.count == 0);
  std::vector<uint8_t> u = user_attachments(16);
  CHECK(agx_decode_attachments(ConstByteView(u.data(), u.size()), &a) == Status::Ok && a.count == 16);
  CHECK(a.list[0].address == 0x1000000 && a.list[0].cache_lines == 8 && a.list[15].address == 0x10000000 && a.list[15].cache_lines == 8);
  // A remainder shorter than one attachment is ignored.
  u.resize(u.size() + 23, 0xff);
  CHECK(agx_decode_attachments(ConstByteView(u.data(), u.size()), &a) == Status::Ok && a.count == 16);
  // 17 are too many.
  u = user_attachments(17);
  CHECK(agx_decode_attachments(ConstByteView(u.data(), u.size()), &a) == Status::Invalid && a.count == 0);
  // pad and flags must be zero.
  u = user_attachments(3);
  put<uint32_t>(u.data() + 24 + 16, 1);
  CHECK(agx_decode_attachments(ConstByteView(u.data(), u.size()), &a) == Status::Invalid);
  u = user_attachments(3);
  put<uint32_t>(u.data() + 48 + 20, 0x80000000u);
  CHECK(agx_decode_attachments(ConstByteView(u.data(), u.size()), &a) == Status::Invalid);
  // Rounding to 128-byte lines and the 32-bit limit.
  const struct {
    uint64_t size;
    bool ok;
    uint32_t lines;
  } sizes[] = {{0, true, 0}, {1, true, 1}, {128, true, 1}, {129, true, 2}, {0xFFFFFFFFull * 128, true, 0xFFFFFFFFu},
               {0xFFFFFFFFull * 128 + 1, false, 0}, {~0ull, false, 0}};
  for (const auto& s : sizes) {
    u = user_attachments(1, s.size);
    const Status st = agx_decode_attachments(ConstByteView(u.data(), u.size()), &a);
    CHECK((st == Status::Ok) == s.ok);
    if (s.ok) CHECK(a.list[0].cache_lines == s.lines);
  }
  // Bit flips: either accepted with sane counts, or Invalid.
  u = user_attachments(4);
  for (size_t byte = 0; byte < u.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = u;
      f[byte] ^= static_cast<uint8_t>(1u << bit);
      const Status st = agx_decode_attachments(ConstByteView(f.data(), f.size()), &a);
      const size_t field = byte % 24;
      bool expect = field < 16;   // pad and flags refuse; a size whose line count passes 32 bits too
      if (field >= 8 && field < 16) {
        const uint64_t size = get<uint64_t>(f.data() + (byte - field) + 8);
        expect = (size / 128 + (size % 128 != 0)) <= 0xFFFFFFFFull;
      }
      CHECK((st == Status::Ok) == expect);
      if (st == Status::Ok) CHECK(a.count == 4);
    }
  }
  // The firmware structure (3.1, 3.2, 13.1).
  u = user_attachments(2, 300);
  CHECK(agx_decode_attachments(ConstByteView(u.data(), u.size()), &a) == Status::Ok);
  for (const Combination c : kAll) {
    uint8_t mem[0x104];
    memset(mem, 0xEE, sizeof(mem));
    AgxFwView view(ByteView(mem, sizeof(mem)), M::Attachments::kLayout, c);
    agx_write_attachments(view, a);
    CHECK(view.ok());
    CHECK(get<uint64_t>(mem) == 0x1000000 && get<uint32_t>(mem + 8) == 3 && get<uint16_t>(mem + 0xc) == 0x17 && get<uint16_t>(mem + 0xe) == 1);
    CHECK(get<uint64_t>(mem + 0x10) == 0x2000000 && get<uint32_t>(mem + 0x18) == 3 && get<uint16_t>(mem + 0x1c) == 0x17 && get<uint16_t>(mem + 0x1e) == 1);
    CHECK(mem[0x20] == 0xEE);   // entries past the count are left as the caller zeroed them
    CHECK(get<uint32_t>(mem + 0x100) == 2);
  }
}

void test_register_list() {
  AgxRegisterList list;
  for (uint32_t i = 0; i < 128; ++i) list.add(0x10000 + i, 0x1111111100000000ull | i);
  CHECK(list.ok() && list.count() == 128);
  std::vector<uint8_t> mem(0x710, 0xEE);
  AgxFwView view(ByteView(mem.data(), mem.size()), J::RegisterArray::kLayout, Combination::G14X_V13_5);
  CHECK(list.write(view, 0xffffffa612340000ull) == Status::Ok);
  for (uint32_t i = 0; i < 128; ++i) CHECK(get<uint32_t>(mem.data() + 12 * i) == 0x10000 + i && get<uint64_t>(mem.data() + 12 * i + 4) == (0x1111111100000000ull | i));
  CHECK(get<uint64_t>(mem.data() + 0x700) == 0xffffffa612340000ull && get<uint16_t>(mem.data() + 0x708) == 128 && get<uint16_t>(mem.data() + 0x70a) == 0x600 &&
        get<uint32_t>(mem.data() + 0x70c) == 0);
  list.add(1, 2);   // the 129th
  CHECK(!list.ok() && list.count() == 128);
  AgxFwView again(ByteView(mem.data(), mem.size()), J::RegisterArray::kLayout, Combination::G14X_V13_5);
  CHECK(list.write(again, 0) == Status::Invalid);
  // A short list, and a view too small for it.
  AgxRegisterList small;
  small.add(0x1a440, 0x24201);
  CHECK(small.number(0) == 0x1a440 && small.value(0) == 0x24201 && small.number(5) == 0);
  std::vector<uint8_t> tiny(0x100, 0);
  AgxFwView short_view(ByteView(tiny.data(), tiny.size()), J::RegisterArray::kLayout, Combination::G14X_V13_5);
  CHECK(small.write(short_view, 0x1000) == Status::Invalid);
}

void test_job_structures() {
  AgxReservation r;
  r.slot = 9;
  r.base = 0x09000300;
  r.count = 3;
  r.stamp_gpu = 0xffffffa800001024ull;
  r.fw_stamp_gpu = 0xffffffa000002024ull;
  r.event_seq = 41;
  const AgxEventInfo e = agx_event_info(r, 2, 0xffffffa000770000ull);
  CHECK(e.slot == 9 && e.value == 0x09000500 && e.completion() == r.value(2) && e.completion() == 0x09000600 && e.event_seq == 43 &&
        e.stamp_gpu == r.stamp_gpu && e.fw_stamp_gpu == r.fw_stamp_gpu && e.queue_info_gpu == 0xffffffa000770000ull);
  for (const Combination c : kAll) {
    uint8_t meta[0x2c];
    memset(meta, 0xEE, sizeof(meta));
    AgxFwView m(ByteView(meta, sizeof(meta)), J::JobMeta::kLayout, c);
    agx_write_job_meta(m, e, true, 0xffffbbbb);
    CHECK(m.ok() && get<uint16_t>(meta) == 0 && meta[2] == 0 && meta[3] == 0 && get<uint64_t>(meta + 4) == r.stamp_gpu && get<uint64_t>(meta + 0xc) == r.fw_stamp_gpu &&
          get<uint32_t>(meta + 0x14) == 0x09000600 && get<uint32_t>(meta + 0x18) == 9 && get<uint32_t>(meta + 0x1c) == 0 && get<uint32_t>(meta + 0x20) == 1 &&
          get<uint32_t>(meta + 0x24) == 0xffffbbbb && get<uint32_t>(meta + 0x28) == 43);
    uint8_t enc[0x28];
    memset(enc, 0xEE, sizeof(enc));
    AgxFwView p(ByteView(enc, sizeof(enc)), J::EncoderParams::kLayout, c);
    agx_write_encoder_params(p, 0x1234500000ull, 7);
    CHECK(p.ok() && get<uint32_t>(enc) == 0 && get<uint32_t>(enc + 4) == 0 && get<uint32_t>(enc + 8) == 0 && get<uint32_t>(enc + 0xc) == 0 && get<uint32_t>(enc + 0x10) == 0 &&
          get<uint32_t>(enc + 0x14) == 0xffffffffu && get<uint64_t>(enc + 0x18) == 0x1234500000ull && get<uint32_t>(enc + 0x20) == 7 && get<uint32_t>(enc + 0x24) == 8);
    uint8_t ts[0x10];
    AgxFwView t(ByteView(ts, sizeof(ts)), J::TimestampPointers::kLayout, c);
    agx_write_timestamp_pointers(t, 0x10, 0x18);
    CHECK(t.ok() && get<uint64_t>(ts) == 0x10 && get<uint64_t>(ts + 8) == 0x18);
  }
  // event_seq is a u32 in JobMeta: the low 32 bits.
  AgxEventInfo big = e;
  big.event_seq = 0x100000005ull;
  uint8_t meta[0x2c];
  AgxFwView m(ByteView(meta, sizeof(meta)), J::JobMeta::kLayout, Combination::G13_V13_5);
  agx_write_job_meta(m, big, false, 0);
  CHECK(m.ok() && get<uint32_t>(meta + 0x28) == 5 && get<uint32_t>(meta + 0x20) == 0);
}

}  // namespace

int main() {
  test_headers();
  test_builder();
  test_walker_failures();
  test_attachments();
  test_register_list();
  test_job_structures();
  if (g_failed != 0) {
    printf("AgxMicrosequenceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxMicrosequenceTest: all passed\n");
  return 0;
}
