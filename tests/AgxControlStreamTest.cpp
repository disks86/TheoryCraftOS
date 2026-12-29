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

// The generated structures (Agx.Structures.md), the VDM and CDM control streams (Agx.md 10.3 to 10.6), PPP state records (11.1), USC word
// blocks (11.2) and coefficient binding tables (11.5). Expected words are worked out by hand from the document's bit tables, not from the
// generated code: the field encodings at their limits, Mesa's barrier and terminate words, the exact words of draws, state updates and
// launches, the chunk link at the 0x800-byte reserve, the CDM end-address convention, nested calls, and the walkers and record readers on
// every truncation and every single-bit flip.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxControlStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxStateRecords.hpp"

using namespace hardware;
using namespace hardware::agx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t word_at(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}

// GPU memory for streams: chunks at increasing addresses from 0x1_0000_0000; fails after `fail_after` allocations.
class FakeMemory final : public IAgxStreamMemory, public IAgxStreamReader {
 public:
  static constexpr uint64_t kBase = 0x100000000ull;
  std::vector<std::vector<uint8_t>> chunks;
  std::vector<uint64_t> addresses;
  int fail_after = -1;
  uint64_t next = kBase;

  Status allocate(uint64_t bytes, uint64_t alignment, ByteView* cpu, uint64_t* gpu) override {
    if (fail_after == 0) return Status::OutOfMemory;
    if (fail_after > 0) --fail_after;
    next = (next + alignment - 1) & ~(alignment - 1);
    chunks.emplace_back(bytes, 0xcd);   // garbage: the writer must clear it
    addresses.push_back(next);
    *cpu = ByteView(chunks.back().data(), bytes);
    *gpu = next;
    next += bytes + 0x4000;   // a gap: reading past a chunk fails
    return Status::Ok;
  }

  bool read(uint64_t gpu, ByteView out) const override {
    for (size_t i = 0; i < chunks.size(); ++i) {
      if (gpu >= addresses[i] && gpu + out.size() <= addresses[i] + chunks[i].size()) {
        memcpy(out.data(), chunks[i].data() + (gpu - addresses[i]), out.size());
        return true;
      }
    }
    return false;
  }

  uint32_t word(uint64_t gpu) const {
    uint8_t b[4];
    if (!read(gpu, ByteView(b, 4))) return 0xdeadbeef;
    return word_at(b);
  }
};

// A reader over a flat byte array at a fixed address (for truncation and bit flips).
class FlatReader final : public IAgxStreamReader {
 public:
  uint64_t base;
  std::vector<uint8_t> bytes;
  bool read(uint64_t gpu, ByteView out) const override {
    if (gpu < base || gpu - base + out.size() > bytes.size()) return false;
    memcpy(out.data(), bytes.data() + (gpu - base), out.size());
    return true;
  }
};

template <class S>
uint32_t pack_word(const S& value) {
  uint8_t b[S::kBytes > 4 ? S::kBytes : 4] = {};
  if (!cs::pack(value, ByteView(b, S::kBytes))) return 0xffffffff;
  return word_at(b);
}

void test_encodings() {
  uint64_t raw = 0;
  // minus(1)
  CHECK(agx_encode_field(14, AgxEncoding::Minus, 1, 16384, &raw) && raw == 16383);
  CHECK(!agx_encode_field(14, AgxEncoding::Minus, 1, 0, &raw));
  CHECK(!agx_encode_field(14, AgxEncoding::Minus, 1, 16385, &raw));
  // shr(4)
  CHECK(agx_encode_field(36, AgxEncoding::Shr, 4, 0xff'ffff'fff0ull, &raw) && raw == 0xf'ffff'ffffull);
  CHECK(!agx_encode_field(36, AgxEncoding::Shr, 4, 0x18, &raw));
  CHECK(!agx_encode_field(36, AgxEncoding::Shr, 4, 1ull << 40, &raw));
  // groups(64) over 3 bits: 0 -> 1, 64 -> 1, 65 -> 2, 448 -> 7, 512 -> 0, 513 refused
  CHECK(agx_encode_field(3, AgxEncoding::Groups, 64, 0, &raw) && raw == 1);
  CHECK(agx_encode_field(3, AgxEncoding::Groups, 64, 64, &raw) && raw == 1);
  CHECK(agx_encode_field(3, AgxEncoding::Groups, 64, 65, &raw) && raw == 2);
  CHECK(agx_encode_field(3, AgxEncoding::Groups, 64, 448, &raw) && raw == 7);
  CHECK(agx_encode_field(3, AgxEncoding::Groups, 64, 512, &raw) && raw == 0);
  CHECK(!agx_encode_field(3, AgxEncoding::Groups, 64, 513, &raw));
  CHECK(agx_decode_field(3, AgxEncoding::Groups, 64, 0) == 512 && agx_decode_field(3, AgxEncoding::Groups, 64, 3) == 192);
  // log2
  CHECK(agx_encode_field(3, AgxEncoding::Log2, 0, 16, &raw) && raw == 4);
  CHECK(!agx_encode_field(3, AgxEncoding::Log2, 0, 12, &raw) && !agx_encode_field(3, AgxEncoding::Log2, 0, 0, &raw));
  CHECK(!agx_encode_field(2, AgxEncoding::Log2, 0, 16, &raw));
  // lod: 0..0x380
  CHECK(agx_encode_field(10, AgxEncoding::Lod, 0, 0x380, &raw) && raw == 0x380 && !agx_encode_field(10, AgxEncoding::Lod, 0, 0x381, &raw));

  // Fixed fields are written and checked: a USC Uniform tag 0x1D, the Preshader's 0xC08000.
  cs::USCPreshader pre;
  pre.code = 0x12345678;
  uint8_t b[8];
  CHECK(cs::pack(pre, ByteView(b, 8)) && word_at(b) == 0xc0800038 && word_at(b + 4) == 0x12345678);
  cs::USCPreshader back;
  CHECK(cs::unpack(ConstByteView(b, 8), &back) && back.code == 0x12345678);
  b[2] ^= 1;
  CHECK(!cs::unpack(ConstByteView(b, 8), &back));   // the fixed 0xC08000 differs
  CHECK(!cs::unpack(ConstByteView(b, 7), &back));   // short
  CHECK(!cs::pack(pre, ByteView(b, 7)));

  // Fragment control: Unk 1 (bit 9) always set; pass type at 29..31.
  cs::FragmentControl fc;
  fc.pass_type = cs::PassType::kPunchThrough;
  fc.scissor_enable = true;
  CHECK(pack_word(fc) == (1u << 9 | 1u << 16 | 2u << 29));
  // Region clip: max stored minus one.
  cs::RegionClip clip;
  CHECK(agx_region_clip(0, 1920, 32, 1080, &clip));
  uint8_t rc[8];
  CHECK(cs::pack(clip, ByteView(rc, 8)) && word_at(rc) == (59u | 0u << 16 | 1u << 31) && word_at(rc + 4) == (33u | 1u << 16));
  // Counts: 128 uniform halves -> 2, 9 textures -> 2, 4 compact samplers -> 1, 0 preshader registers -> 1, 3 bindings.
  AgxResourceCounts counts;
  counts.uniform_halves = 128;
  counts.texture_states = 9;
  counts.sampler_states = cs::SamplerStates::k4Compact;
  uint32_t word = 0;
  CHECK(agx_counts_word(counts, 3, &word) && word == (2u << 1 | 2u << 4 | 1u << 9 | 1u << 12 | 3u << 16));
  counts.uniform_halves = 513;
  CHECK(!agx_counts_word(counts, 0, &word));
  counts.uniform_halves = 512;
  CHECK(agx_counts_word(counts, 0, &word) && (word & 0xe) == 0);
}

void test_vdm_stream() {
  FakeMemory memory;
  AgxStreamWriter vdm(memory, AgxDataMaster::Vdm);
  CHECK(vdm.ppp_state(0x1000, 4) == Status::Invalid);   // before begin
  AgxStreamWriter writer(memory, AgxDataMaster::Vdm);
  CHECK(writer.begin() == Status::Ok);
  const uint64_t start = writer.start_address();
  CHECK(start == FakeMemory::kBase);
  CHECK(writer.vdm_barrier(kAgxVdmBarrierPassStart) == Status::Ok);
  CHECK(writer.ppp_state(0x12'3456'7890ull, 6) == Status::Ok);
  AgxVdmStateUpdate state;
  state.has_vertex_shader = true;
  state.counts.uniform_halves = 64;
  state.counts.texture_states = 8;
  state.pipeline = 0x1000'0040;
  state.has_outputs = true;
  state.output_count = 12;
  state.has_vertex_unknown = true;
  state.vertex_unknown.generate_primitive_id = true;
  CHECK(writer.vdm_state(state) == Status::Ok);
  AgxDraw draw;
  draw.primitive = cs::Primitive::kTriangleStrip;
  draw.indexed = true;
  draw.index_size = cs::IndexSize::kU32;
  draw.index_buffer = 0xab'1234'5678ull;
  draw.index_buffer_bytes = 401;
  draw.restart = true;
  draw.count = 100;
  draw.instances = 3;
  draw.start = 7;
  CHECK(writer.draw(draw) == Status::Ok);
  uint64_t end = 0;
  CHECK(writer.terminate(&end) == Status::Ok);
  CHECK(writer.draw(draw) == Status::Invalid);   // after the terminate
  const uint32_t expect[] = {
      0x20000008,                                      // barrier
      0x12u | 6u << 8, 0x34567890,                     // PPP state: pointer hi, size, type 0; pointer lo
      0x4000002e,                                      // VDM state: words 0, 1, outputs, unknown (bits 1, 2, 3, 5), type 2
      1u << 1 | 1u << 4 | 1u << 12, 0x10000040,       // word 0 counts (64 -> 1, 8 -> 1, preshader 0 -> 1); word 1 pipeline
      12u | 12u << 8,                                  // outputs
      1u << 6,                                         // vertex unknown: generate primitive ID
      // 7 words so far in the state block: 1 + 2 + 1 + 1 = 5 words, padded to 6
      0,
      0x60000000u | 0xab | 9u << 8 | 1u << 16 | 2u << 17 | 1u << 20 | 1u << 21 | 1u << 22 | 1u << 23 | 1u << 24,
      0x12345678, 100, 3, 7, 404 >> 2,                 // buffer lo, count, instances, start, buffer size (aligned to 4) >> 2
      0xc0000000, 0, 0, 0, 0, 0, 0, 0,                 // the 32-byte terminate
  };
  uint64_t at = start;
  for (uint32_t i = 0; i < sizeof(expect) / 4; ++i, at += 4) {
    if (memory.word(at) != expect[i]) {
      printf("word %u: %08x expected %08x\n", i, memory.word(at), expect[i]);
      ++g_failed;
    }
  }
  CHECK(end == at);

  // The walker reads it back.
  std::vector<AgxBlockKind> kinds;
  AgxDraw seen;
  CHECK(agx_walk_stream(memory, AgxDataMaster::Vdm, start, AgxWalkLimits{}, [&](const AgxStreamBlock& block) {
          kinds.push_back(block.kind);
          if (block.kind == AgxBlockKind::IndexList) seen = block.draw;
          if (block.kind == AgxBlockKind::VdmState) {
            CHECK(block.state.pipeline == 0x10000040 && block.state.output_count == 12 && block.state.counts.uniform_halves == 64);
            CHECK(block.bytes == 24);
          }
          if (block.kind == AgxBlockKind::PppState) CHECK(block.target == 0x12'3456'7890ull && block.ppp_words == 6);
          return true;
        }) == Status::Ok);
  CHECK(kinds.size() == 5 && kinds[4] == AgxBlockKind::Terminate);
  CHECK(seen.index_buffer == 0xab'1234'5678ull && seen.count == 100 && seen.instances == 3 && seen.start == 7 && seen.restart &&
        seen.index_buffer_bytes == 404 && seen.primitive == cs::Primitive::kTriangleStrip);

  // Refusals: misaligned or high record, zero words, bad barrier type, misaligned index buffer, no instances, restart without indices.
  AgxStreamWriter w2(memory, AgxDataMaster::Vdm);
  CHECK(w2.begin() == Status::Ok);
  CHECK(w2.ppp_state(0x1002, 1) == Status::Invalid);
  AgxStreamWriter w3(memory, AgxDataMaster::Vdm);
  CHECK(w3.begin() == Status::Ok && w3.ppp_state(1ull << 40, 1) == Status::Invalid);
  AgxStreamWriter w4(memory, AgxDataMaster::Vdm);
  CHECK(w4.begin() == Status::Ok && w4.ppp_state(0x1000, 0) == Status::Invalid && w4.status() == Status::Invalid);
  CHECK(w4.vdm_barrier(kAgxVdmBarrierG13G) == Status::Invalid);   // sticky
  AgxStreamWriter w5(memory, AgxDataMaster::Vdm);
  CHECK(w5.begin() == Status::Ok && w5.vdm_barrier(0x40000000) == Status::Invalid);
  for (int c = 0; c < 4; ++c) {
    AgxStreamWriter w(memory, AgxDataMaster::Vdm);
    CHECK(w.begin() == Status::Ok);
    AgxDraw bad;
    bad.count = 3;
    if (c == 0) bad.instances = 0;
    if (c == 1) bad.restart = true;
    if (c == 2) { bad.indexed = true; bad.index_size = cs::IndexSize::kU32; bad.index_buffer = 0x1002; bad.index_buffer_bytes = 4; }
    if (c == 3) { bad.indirect = true; bad.indirect_buffer = 0x1001; }
    CHECK(w.draw(bad) == Status::Invalid);
  }
  // A launch on the VDM is refused.
  AgxStreamWriter w6(memory, AgxDataMaster::Vdm);
  CHECK(w6.begin() == Status::Ok && w6.launch(AgxCdmLaunch{}) == Status::Invalid);

  // Indirect draw words: header (bit 26) then the 8-byte record address.
  AgxStreamWriter w7(memory, AgxDataMaster::Vdm);
  CHECK(w7.begin() == Status::Ok);
  AgxDraw indirect;
  indirect.indirect = true;
  indirect.indirect_buffer = 0x5'0000'1000ull;
  indirect.primitive = cs::Primitive::kPoints;
  CHECK(w7.draw(indirect) == Status::Ok);
  CHECK(memory.word(w7.start_address()) == (0x60000000u | 1u << 17 | 1u << 26));
  CHECK(memory.word(w7.start_address() + 4) == 5 && memory.word(w7.start_address() + 8) == 0x1000);
}

void test_vdm_chunks_and_calls() {
  // Fill past the reserve: the writer links to a new chunk when fewer than 0x800 bytes remain.
  FakeMemory memory;
  AgxStreamWriter writer(memory, AgxDataMaster::Vdm);
  CHECK(writer.begin() == Status::Ok);
  uint32_t barriers = 0;
  while (memory.chunks.size() == 1) {
    CHECK(writer.vdm_barrier(kAgxVdmBarrierG14X) == Status::Ok);
    ++barriers;
  }
  // The link sits where the free space dropped below 0x800 bytes.
  const uint64_t link_at = memory.addresses[0] + (kAgxStreamChunkBytes - kAgxStreamReserveBytes) + 4;
  CHECK(barriers == (kAgxStreamChunkBytes - kAgxStreamReserveBytes) / 4 + 2);
  CHECK(memory.word(link_at) == (0x80000000u | static_cast<uint32_t>(memory.addresses[1] >> 32)));
  CHECK(memory.word(link_at + 4) == static_cast<uint32_t>(memory.addresses[1]));
  CHECK(memory.chunks[1][0] == 0x60 && writer.linked());   // the new chunk was cleared of the allocator's garbage... and holds a barrier
  uint64_t end = 0;
  CHECK(writer.terminate(&end) == Status::Ok);
  uint32_t walked = 0;
  CHECK(agx_walk_stream(memory, AgxDataMaster::Vdm, writer.start_address(), AgxWalkLimits{}, [&](const AgxStreamBlock& b) {
          walked += b.kind == AgxBlockKind::VdmBarrier;
          return true;
        }) == Status::Ok);
  CHECK(walked == barriers);

  // Allocation failure of the second chunk is reported and sticks.
  FakeMemory small;
  small.fail_after = 1;
  AgxStreamWriter failing(small, AgxDataMaster::Vdm);
  CHECK(failing.begin() == Status::Ok);
  Status status = Status::Ok;
  for (uint32_t i = 0; i < 0x4000 && status == Status::Ok; ++i) status = failing.vdm_barrier(kAgxVdmBarrierG13G);
  CHECK(status == Status::OutOfMemory && failing.status() == Status::OutOfMemory);
  FakeMemory none;
  none.fail_after = 0;
  AgxStreamWriter never(none, AgxDataMaster::Vdm);
  CHECK(never.begin() == Status::OutOfMemory);

  // A call: the main stream links with return to a sub-stream that ends with the VDM return barrier.
  FakeMemory calls;
  AgxStreamWriter sub(calls, AgxDataMaster::Vdm);
  CHECK(sub.begin() == Status::Ok && sub.ppp_state(0x2000, 1) == Status::Ok && sub.vdm_return() == Status::Ok);
  AgxStreamWriter main_stream(calls, AgxDataMaster::Vdm);
  CHECK(main_stream.begin() == Status::Ok && main_stream.link(sub.start_address(), true) == Status::Ok);
  CHECK(main_stream.link(sub.start_address(), true) == Status::Ok && main_stream.terminate(nullptr) == Status::Ok);
  CHECK(calls.word(main_stream.start_address()) == (0x80000000u | 1u << 28 | 1u));
  uint32_t ppp = 0;
  CHECK(agx_walk_stream(calls, AgxDataMaster::Vdm, main_stream.start_address(), AgxWalkLimits{}, [&](const AgxStreamBlock& b) {
          ppp += b.kind == AgxBlockKind::PppState;
          return true;
        }) == Status::Ok);
  CHECK(ppp == 2);
  // Walking the sub-stream on its own: the return finds an empty stack.
  CHECK(agx_walk_stream(calls, AgxDataMaster::Vdm, sub.start_address(), AgxWalkLimits{}, [](const AgxStreamBlock&) { return true; }) ==
        Status::Invalid);
  // A stream that calls itself forever: refused at the depth limit.
  FakeMemory loop;
  AgxStreamWriter self(loop, AgxDataMaster::Vdm);
  CHECK(self.begin() == Status::Ok && self.link(self.start_address(), true) == Status::Ok);
  CHECK(agx_walk_stream(loop, AgxDataMaster::Vdm, self.start_address(), AgxWalkLimits{}, [](const AgxStreamBlock&) { return true; }) ==
        Status::Invalid);
  // A jump to itself: refused at the block budget.
  FakeMemory spin;
  AgxStreamWriter jump(spin, AgxDataMaster::Vdm);
  CHECK(jump.begin() == Status::Ok && jump.link(jump.start_address(), false) == Status::Ok);
  AgxWalkLimits limits;
  limits.max_blocks = 100;
  CHECK(agx_walk_stream(spin, AgxDataMaster::Vdm, jump.start_address(), limits, [](const AgxStreamBlock&) { return true; }) == Status::Invalid);
  // The visitor can stop the walk.
  CHECK(agx_walk_stream(calls, AgxDataMaster::Vdm, main_stream.start_address(), AgxWalkLimits{}, [](const AgxStreamBlock&) { return false; }) ==
        Status::Invalid);
}

void test_cdm_stream() {
  FakeMemory memory;
  AgxStreamWriter writer(memory, AgxDataMaster::Cdm);
  CHECK(writer.begin() == Status::Ok);
  CHECK(writer.cdm_barrier(agx_cdm_command_start_barrier(ChipClass::G13X)) == Status::Ok);
  AgxCdmLaunch launch;
  launch.counts.uniform_halves = 32;
  launch.pipeline = 0x2000'0080;
  launch.global[0] = 1024;
  launch.global[1] = 2;
  launch.local[0] = 64;
  launch.g14x = true;
  CHECK(writer.launch(launch) == Status::Ok);
  CHECK(writer.cdm_barrier(kAgxCdmBarrier) == Status::Ok);
  AgxCdmLaunch indirect;
  indirect.pipeline = 0x40;
  indirect.mode = cs::CDMMode::kIndirectLocal;
  indirect.indirect = 0x3'0000'0010ull;
  indirect.g14x = true;
  CHECK(writer.launch(indirect) == Status::Ok);
  uint64_t end = 0;
  CHECK(writer.terminate(&end) == Status::Ok);
  const uint32_t expect[] = {
      0x60000178,
      1u << 1 | 1u << 4 | 1u << 12, 0x20000080, 0, 1u << 30, 1024, 2, 1, 64, 1, 1,   // launch: counts, pipeline, G14X word, global, local
      0x600fffff,
      1u << 1 | 1u << 4 | 1u << 12 | 2u << 27, 0x40, 0, 1u << 30, 3, 0x10,          // indirect local: counts+mode, pipeline, G14X, address
      0x40000000, 0,
  };
  uint64_t at = writer.start_address();
  bool all = true;
  for (uint32_t w : expect) {
    all &= memory.word(at) == w;
    at += 4;
  }
  CHECK(all);
  CHECK(end == at);   // not linked: the address after the terminate
  AgxWalkLimits limits;
  limits.g14x = true;
  uint32_t launches = 0;
  CHECK(agx_walk_stream(memory, AgxDataMaster::Cdm, writer.start_address(), limits, [&](const AgxStreamBlock& b) {
          if (b.kind == AgxBlockKind::Launch) {
            ++launches;
            if (b.launch.mode == cs::CDMMode::kDirect) CHECK(b.launch.global[0] == 1024 && b.launch.local[0] == 64 && b.launch.pipeline == 0x20000080);
            else CHECK(b.launch.indirect == 0x3'0000'0010ull);
          }
          return true;
        }) == Status::Ok);
  CHECK(launches == 2);
  // Without the G14X word the same bytes do not parse as the same stream.
  uint32_t direct_global = 0;
  (void)agx_walk_stream(memory, AgxDataMaster::Cdm, writer.start_address(), AgxWalkLimits{}, [&](const AgxStreamBlock& b) {
    if (b.kind == AgxBlockKind::Launch && b.launch.mode == cs::CDMMode::kDirect) direct_global = b.launch.global[0];
    return true;
  });
  CHECK(direct_global != 1024);

  // Refusals: workgroups above 1024 threads, zero sizes, unaligned pipeline or indirect address, the wrong barrier type.
  for (int c = 0; c < 6; ++c) {
    AgxStreamWriter w(memory, AgxDataMaster::Cdm);
    CHECK(w.begin() == Status::Ok);
    AgxCdmLaunch bad;
    bad.pipeline = 0x40;
    if (c == 0) { bad.local[0] = 32; bad.local[1] = 33; }
    if (c == 1) bad.local[2] = 0;
    if (c == 2) bad.global[1] = 0;
    if (c == 3) bad.pipeline = 0x20;
    if (c == 4) { bad.mode = cs::CDMMode::kIndirectGlobal; bad.indirect = 0x1002; }
    if (c == 5) bad.pipeline = 1ull << 32;
    CHECK(w.launch(bad) == Status::Invalid);
  }
  AgxStreamWriter wb(memory, AgxDataMaster::Cdm);
  CHECK(wb.begin() == Status::Ok && wb.cdm_barrier(kAgxVdmBarrierG13G) == Status::Invalid);

  // The end address after a link: start + 64 KiB (the Vulkan driver's convention).
  FakeMemory big;
  AgxStreamWriter linked(big, AgxDataMaster::Cdm);
  CHECK(linked.begin() == Status::Ok);
  while (big.chunks.size() == 1) CHECK(linked.cdm_barrier(kAgxCdmBarrier) == Status::Ok);
  CHECK(linked.terminate(&end) == Status::Ok && end == linked.start_address() + kAgxStreamChunkBytes);
  // A CDM call returns with the Stream return block.
  FakeMemory calls;
  AgxStreamWriter sub(calls, AgxDataMaster::Cdm);
  CHECK(sub.begin() == Status::Ok && sub.cdm_barrier(kAgxCdmBarrier) == Status::Ok && sub.cdm_return() == Status::Ok);
  CHECK(calls.word(sub.start_address() + 4) == 0x80000000u);
  AgxStreamWriter caller(calls, AgxDataMaster::Cdm);
  CHECK(caller.begin() == Status::Ok && caller.link(sub.start_address(), true) == Status::Ok && caller.terminate(nullptr) == Status::Ok);
  CHECK(calls.word(caller.start_address()) == (0x20000000u | 1u << 28 | 1u));
  CHECK(agx_walk_stream(calls, AgxDataMaster::Cdm, caller.start_address(), AgxWalkLimits{}, [](const AgxStreamBlock&) { return true; }) ==
        Status::Ok);
}

// Every truncation and single-bit flip of a stream: the walker never reads outside it and never crashes.
void test_walker_robustness() {
  FakeMemory memory;
  AgxStreamWriter writer(memory, AgxDataMaster::Vdm);
  CHECK(writer.begin() == Status::Ok);
  CHECK(writer.vdm_barrier(kAgxVdmBarrierPassStart) == Status::Ok && writer.ppp_state(0x4000, 3) == Status::Ok);
  AgxVdmStateUpdate state;
  state.has_restart_index = true;
  state.restart_index = 0xffff;
  state.has_vertex_shader = true;
  state.pipeline = 0x80;
  CHECK(writer.vdm_state(state) == Status::Ok);
  AgxDraw draw;
  draw.count = 3;
  CHECK(writer.draw(draw) == Status::Ok && writer.terminate(nullptr) == Status::Ok);
  const uint32_t bytes = static_cast<uint32_t>(writer.cursor_address() - writer.start_address());
  FlatReader flat;
  flat.base = writer.start_address();
  flat.bytes.assign(memory.chunks[0].begin(), memory.chunks[0].begin() + bytes);
  CHECK(agx_walk_stream(flat, AgxDataMaster::Vdm, flat.base, AgxWalkLimits{}, [](const AgxStreamBlock&) { return true; }) == Status::Ok);
  for (uint32_t cut = 0; cut < bytes; ++cut) {
    FlatReader truncated;
    truncated.base = flat.base;
    truncated.bytes.assign(flat.bytes.begin(), flat.bytes.begin() + cut);
    CHECK(agx_walk_stream(truncated, AgxDataMaster::Vdm, flat.base, AgxWalkLimits{}, [](const AgxStreamBlock&) { return true; }) ==
          Status::Invalid);
  }
  uint32_t accepted = 0;
  for (uint32_t bit = 0; bit < bytes * 8; ++bit) {
    FlatReader flipped = flat;
    flipped.bytes[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    AgxWalkLimits limits;
    limits.max_blocks = 64;
    accepted += agx_walk_stream(flipped, AgxDataMaster::Vdm, flat.base, limits, [](const AgxStreamBlock&) { return true; }) == Status::Ok;
  }
  CHECK(accepted < bytes * 8);   // flips of payload bits are fine; type and presence flips are not
  // Index list "Unk 1/Unk 2 present": refused (their words have no known length).
  FlatReader unk = flat;
  const uint32_t draw_at = 4 + 8 + 16;   // barrier, PPP, state (4 + 4 + 8 = 16 bytes)
  CHECK((word_at(&unk.bytes[draw_at]) >> 29) == 3);
  unk.bytes[draw_at + 3] |= 0x02;   // bit 25
  CHECK(agx_walk_stream(unk, AgxDataMaster::Vdm, flat.base, AgxWalkLimits{}, [](const AgxStreamBlock&) { return true; }) == Status::Invalid);
  // A Tessellate block (type 5) is refused: no driver emits it and its words are unverified.
  FlatReader tess = flat;
  tess.bytes[3] = 0xa0;
  CHECK(agx_walk_stream(tess, AgxDataMaster::Vdm, flat.base, AgxWalkLimits{}, [](const AgxStreamBlock&) { return true; }) == Status::Invalid);
  // CDM: every truncation and flip of a launch stream.
  FakeMemory cdm_memory;
  AgxStreamWriter cdm(cdm_memory, AgxDataMaster::Cdm);
  AgxCdmLaunch launch;
  launch.pipeline = 0x40;
  CHECK(cdm.begin() == Status::Ok && cdm.launch(launch) == Status::Ok && cdm.terminate(nullptr) == Status::Ok);
  FlatReader cflat;
  cflat.base = cdm.start_address();
  cflat.bytes.assign(cdm_memory.chunks[0].begin(), cdm_memory.chunks[0].begin() + 40);
  for (uint32_t cut = 0; cut < 40; ++cut) {
    FlatReader truncated;
    truncated.base = cflat.base;
    truncated.bytes.assign(cflat.bytes.begin(), cflat.bytes.begin() + cut);
    CHECK(agx_walk_stream(truncated, AgxDataMaster::Cdm, cflat.base, AgxWalkLimits{}, [](const AgxStreamBlock&) { return true; }) ==
          Status::Invalid);
  }
  for (uint32_t bit = 0; bit < 40 * 8; ++bit) {
    FlatReader flipped = cflat;
    flipped.bytes[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    AgxWalkLimits limits;
    limits.max_blocks = 64;
    (void)agx_walk_stream(flipped, AgxDataMaster::Cdm, cflat.base, limits, [](const AgxStreamBlock&) { return true; });
  }
}

void test_ppp() {
  // Mesa's initial record: header 0x1601_0000, W clamp 1e-10, then three zero words and the 8-byte varying word 2.
  uint8_t buffer[512];
  memset(buffer, 0xee, sizeof(buffer));
  uint32_t words = 0;
  CHECK(agx_ppp_write(agx_ppp_initial(), ByteView(buffer, sizeof(buffer)), &words) == Status::Ok);
  CHECK(words == 6 && word_at(buffer) == kAgxPppInitialHeader && word_at(buffer + 4) == 0x2edbe6ff);
  CHECK(word_at(buffer + 8) == 0 && word_at(buffer + 12) == 0 && word_at(buffer + 16) == 0 && word_at(buffer + 20) == 0);

  // A full record: every part, two viewports.
  AgxPppState s;
  s.has_fragment_control = s.has_fragment_control_2 = s.has_front_face = s.has_front_face_2 = s.has_front_stencil = true;
  s.has_back_face = s.has_back_face_2 = s.has_back_stencil = s.has_depth_bias_scissor = true;
  s.viewport_count = 2;
  s.has_region_clip = s.has_viewport = true;
  s.has_w_clamp = s.has_output_select = s.has_varying_counts_32 = s.has_varying_counts_16 = s.has_cull = s.has_cull_2 = true;
  s.has_fragment_shader = s.has_occlusion_query = s.has_occlusion_query_2 = s.has_output_unknown = s.has_output_size = true;
  s.has_varying_word_2 = true;
  s.front_face.depth_function = cs::ZSFunc::kGequal;
  s.front_stencil.compare = cs::ZSFunc::kAlways;
  s.front_stencil.write_mask = 0xff;
  s.viewport[1].scale_x = 0x3f800000;
  s.depth_bias_scissor.scissor = 7;
  s.output_size = 9;
  s.occlusion_query.index = 0x7fff;
  s.fragment_shader_1.pipeline = 0x1000;
  uint32_t bytes = 0;
  CHECK(agx_ppp_bytes(s, &bytes) == Status::Ok);
  CHECK(bytes == 4 + 9 * 4 + 2 * 8 + 4 + 2 * 24 + 4 + 4 + 4 + 4 + 4 + 4 + 16 + 4 + 4 + 4 + 4 + 8);
  CHECK(agx_ppp_write(s, ByteView(buffer, sizeof(buffer)), &words) == Status::Ok && words * 4 == bytes);
  // Header bits 0..8, 10, 11, count 2 - 1 at 12..15, 16..19, 21..28.
  CHECK(word_at(buffer) == (0x1ffu | 1u << 10 | 1u << 11 | 1u << 12 | 0xfu << 16 | 0xffu << 21));
  CHECK(word_at(buffer + 4 + 8) == (6u << 24));                                         // front face: depth function GEQUAL
  CHECK(word_at(buffer + 4 + 16) == (0xffu | 7u << 25));                               // front stencil: write mask, ALWAYS
  CHECK(word_at(buffer + 4 + 32) == 7);                                                 // depth bias / scissor
  const uint32_t viewport1 = 4 + 36 + 16 + 4 + 24;                                      // after the clips, the control word, viewport 0
  CHECK(word_at(buffer + viewport1 + 4) == 0x3f800000);
  AgxPppState back;
  CHECK(agx_ppp_read(ConstByteView(buffer, bytes), &back) == Status::Ok);
  CHECK(back.viewport_count == 2 && back.viewport[1].scale_x == 0x3f800000 && back.output_size == 9 && back.occlusion_query.index == 0x7fff &&
        back.fragment_shader_1.pipeline == 0x1000 && back.front_face.depth_function == cs::ZSFunc::kGequal);
  // The size must be exact; truncations and flips never crash the reader.
  CHECK(agx_ppp_read(ConstByteView(buffer, bytes + 4), &back) == Status::Invalid);
  for (uint32_t cut = 0; cut < bytes; ++cut) CHECK(agx_ppp_read(ConstByteView(buffer, cut), &back) == Status::Invalid);
  for (uint32_t bit = 0; bit < bytes * 8; ++bit) {
    std::vector<uint8_t> copy(buffer, buffer + bytes);
    copy[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const Status status = agx_ppp_read(ConstByteView(copy.data(), bytes), &back);
    if (bit < 32 && bit != 12 && bit != 13 && bit != 14 && bit != 15) CHECK(status == Status::Invalid);   // a presence bit changes the length
  }
  // Viewport count out of range; a record too large for the 8-bit size field; a short output view.
  s.viewport_count = 17;
  CHECK(agx_ppp_bytes(s, &bytes) == Status::Invalid);
  s.viewport_count = 0;
  CHECK(agx_ppp_write(s, ByteView(buffer, sizeof(buffer)), &words) == Status::Invalid);
  s.viewport_count = 2;
  CHECK(agx_ppp_write(s, ByteView(buffer, 40), &words) == Status::Invalid);

  // Values of 11.1 and 11.6.
  uint32_t width = 0;
  CHECK(agx_line_width(16, &width) && width == 15 && agx_line_width(16 * 40, &width) && width == 255 && !agx_line_width(0, &width));
  CHECK(agx_merge_upper(1) == 0x3fddb3d9 && agx_merge_upper(0) == 0);
  CHECK(agx_merge_upper(1024) == 0x3addb3d9);   // a power of two only changes the exponent
  uint64_t positions = 0;
  CHECK(agx_sample_positions(4, &positions) && positions == 0xeaa26e26 && !agx_sample_positions(8, &positions));
  cs::RegionClip clip;
  CHECK(!agx_region_clip(10, 5, 0, 1, &clip) && !agx_region_clip(0, 16385, 0, 1, &clip));
  CHECK(agx_region_clip(0, 0, 0, 0, &clip) && clip.max_x == 1 && clip.max_y == 1);
}

void test_usc() {
  uint8_t block[64];
  memset(block, 0, sizeof(block));
  AgxUscBuilder usc(ByteView(block, sizeof(block)));
  CHECK(usc.uniform(0, 64, 0x10'0000'0000ull) == Status::Ok);
  CHECK(usc.uniform(300, 4, 0x2000) == Status::Ok);
  CHECK(usc.texture(0, 2, 0x3000) == Status::Ok);
  CHECK(usc.sampler(1, 1, 0x4000) == Status::Ok);
  CHECK(usc.shared(agx_usc_shared_none()) == Status::Ok);
  CHECK(usc.shader(AgxUscKind::Fragment, 0x1234'5640, true) == Status::Ok);
  CHECK(usc.registers(AgxUscKind::Fragment, 96, 0, true) == Status::Ok);
  CHECK(usc.fragment_properties(false) == Status::Ok);
  uint32_t bytes = 0;
  CHECK(usc.finish(0, &bytes) == Status::Ok && bytes == 8 + 8 + 8 + 8 + 4 + 6 + 4 + 4 + 2);
  // Uniform: tag 0x1D, start 0, size 64 -> 0 (groups(1) over 6 bits), buffer >> 2 from bit 26.
  const uint64_t uniform = static_cast<uint64_t>(word_at(block)) | static_cast<uint64_t>(word_at(block + 4)) << 32;
  CHECK(uniform == (0x1dull | (0x10'0000'0000ull >> 2) << 26));
  CHECK(block[8] == 0x3d && block[9] == 44);                      // uniform high: start 300 - 256
  CHECK(block[16] == 0xdd && block[24] == 0x9d && block[25] == 1);
  CHECK(word_at(block + 32) == (0x4du | 0x24u << 10));            // shared: no local memory, 65536 bytes (0)
  CHECK(block[36] == 0x0d && block[37] == (1u | 2u << 2));        // shader: loads varyings, Unk 2 = 2
  CHECK(word_at(block + 38) == 0x12345640);
  CHECK(word_at(block + 42) == (0x8du | 12u << 8 | 1u << 13 | 1u << 24));
  CHECK(word_at(block + 46) == (0x58u | 1u << 8 | 1u << 9 | 0xfu << 12 | 2u << 16));
  CHECK(block[50] == 0x88);
  uint32_t walked = 0, end = 0;
  CHECK(agx_walk_usc(ConstByteView(block, bytes), [&](const AgxUscEntry&, ConstByteView) { return ++walked > 0; }, &end) == Status::Ok);
  CHECK(walked == 9 && end == bytes);
  for (uint32_t cut = 0; cut < bytes; ++cut)
    CHECK(agx_walk_usc(ConstByteView(block, cut), [](const AgxUscEntry&, ConstByteView) { return true; }, &end) == Status::Invalid);
  for (uint32_t bit = 0; bit < bytes * 8; ++bit) {
    std::vector<uint8_t> copy(block, block + bytes);
    copy[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    (void)agx_walk_usc(ConstByteView(copy.data(), copy.size()), [](const AgxUscEntry&, ConstByteView) { return true; }, &end);
  }

  // Order and limits.
  uint8_t b2[64];
  AgxUscBuilder late(ByteView(b2, sizeof(b2)));
  CHECK(late.texture(0, 1, 0x8) == Status::Ok && late.uniform(0, 1, 0x4) == Status::Invalid && late.status() == Status::Invalid);
  AgxUscBuilder no_shader(ByteView(b2, sizeof(b2)));
  CHECK(no_shader.finish(0, &bytes) == Status::Invalid);
  AgxUscBuilder cross(ByteView(b2, sizeof(b2)));
  CHECK(cross.uniform(250, 8, 0x4) == Status::Invalid);         // would cross into the high bank
  AgxUscBuilder bg(ByteView(b2, sizeof(b2)));
  CHECK(bg.shader(AgxUscKind::BackgroundOrEndOfTile, 0x40, false) == Status::Ok);
  CHECK(bg.registers(AgxUscKind::BackgroundOrEndOfTile, 8, 1, false) == Status::Invalid);   // must not spill
  AgxUscBuilder vertex(ByteView(b2, sizeof(b2)));
  CHECK(vertex.shader(AgxUscKind::Vertex, 0x40, true) == Status::Invalid);                  // only fragment shaders load varyings
  AgxUscBuilder tiny(ByteView(b2, 7));
  CHECK(tiny.uniform(0, 1, 4) == Status::Invalid);
  AgxUscBuilder pre(ByteView(b2, sizeof(b2)));
  CHECK(pre.shader(AgxUscKind::Compute, 0x80, false) == Status::Ok && pre.registers(AgxUscKind::Compute, 256, 15, false) == Status::Ok);
  CHECK(pre.finish(0x100, &bytes) == Status::Ok && bytes == 6 + 4 + 8 && b2[6 + 1] == 0 && word_at(b2 + 10) == 0xc0800038);
  CHECK(pre.finish(0x100, &bytes) == Status::Invalid);

  cs::USCShared shared;
  CHECK(agx_usc_shared_local(1000, &shared) && shared.uses_shared_memory && shared.bytes_per_threadgroup == 1000);
  CHECK(!agx_usc_shared_local(65537, &shared));
  CHECK(agx_usc_shared_image_block(20, &shared) && shared.sample_stride_in_8_bytes == 3 && shared.bytes_per_threadgroup == 3 * 8 * 1024);
  CHECK(!agx_usc_shared_image_block(65, &shared));
  CHECK(agx_scratch_bucket(0) == 0 && agx_scratch_bucket(8) == 1 && agx_scratch_bucket(9) == 2 && agx_scratch_bucket(64) == 4 &&
        agx_scratch_bucket(1u << 30) == 15);

  // Coefficient bindings: header then one word per binding.
  AgxCoefficientBinding bindings[2];
  bindings[0].components = 1;
  bindings[0].source = cs::CoefficientSource::kFragcoordZ;
  bindings[0].shade = cs::ShadeModel::kLinear;
  bindings[0].base_slot = 1;
  bindings[1].components = 4;
  bindings[1].base_slot = 2;
  bindings[1].base_register = 3;
  uint8_t cf[16];
  CHECK(agx_write_cf_bindings(6, 8, ArrayView<const AgxCoefficientBinding>(bindings, 2), ByteView(cf, sizeof(cf)), &bytes) == Status::Ok);
  CHECK(bytes == 12 && word_at(cf) == (6u | 8u << 8));
  CHECK(word_at(cf + 4) == (0u | 3u << 2 | 1u << 5 | 1u << 8) && word_at(cf + 8) == (3u | 7u << 2 | 2u << 8 | 3u << 16));
  bindings[1].components = 5;
  CHECK(agx_write_cf_bindings(6, 8, ArrayView<const AgxCoefficientBinding>(bindings, 2), ByteView(cf, sizeof(cf)), &bytes) == Status::Invalid);
  CHECK(agx_write_cf_bindings(0, 8, ArrayView<const AgxCoefficientBinding>(), ByteView(cf, sizeof(cf)), &bytes) == Status::Invalid);
}

// Every generated structure packs its defaults and reads them back; the unpacker refuses short input.
template <class S>
void roundtrip() {
  uint8_t bytes[S::kBytes];
  S value;
  if (!cs::pack(value, ByteView(bytes, S::kBytes))) {
    // Defaults that cannot be encoded are allowed only where a value is required (none here).
    printf("FAILED: default of a %u-byte structure does not pack\n", S::kBytes);
    ++g_failed;
    return;
  }
  S back;
  CHECK(cs::unpack(ConstByteView(bytes, S::kBytes), &back));
  CHECK(!cs::unpack(ConstByteView(bytes, S::kBytes - 1), &back));
}

void test_all_structures() {
  roundtrip<cs::CFBindingHeader>(); roundtrip<cs::CFBinding>(); roundtrip<cs::SparseBlock>(); roundtrip<cs::PBE>(); roundtrip<cs::Texture>();
  roundtrip<cs::Sampler>(); roundtrip<cs::Border>(); roundtrip<cs::Scissor>(); roundtrip<cs::DepthBias>(); roundtrip<cs::Counts>();
  roundtrip<cs::PPPHeader>(); roundtrip<cs::RegionClip>(); roundtrip<cs::ViewportControl>(); roundtrip<cs::Viewport>();
  roundtrip<cs::FragmentFace>(); roundtrip<cs::FragmentFace2>(); roundtrip<cs::FragmentStencil>(); roundtrip<cs::FragmentControl>();
  roundtrip<cs::FragmentOcclusionQuery>(); roundtrip<cs::FragmentOcclusionQuery2>(); roundtrip<cs::WClamp>(); roundtrip<cs::Cull>();
  roundtrip<cs::Cull2>(); roundtrip<cs::VaryingCounts>(); roundtrip<cs::Varying2>(); roundtrip<cs::OutputSelect>(); roundtrip<cs::OutputUnknown>();
  roundtrip<cs::OutputSize>(); roundtrip<cs::DepthBiasScissor>(); roundtrip<cs::FragmentShaderWord0>(); roundtrip<cs::FragmentShaderWord1>();
  roundtrip<cs::FragmentShaderWord2>(); roundtrip<cs::FragmentShaderWord3>(); roundtrip<cs::USCUniform>(); roundtrip<cs::USCUniformHigh>();
  roundtrip<cs::USCTexture>(); roundtrip<cs::USCSampler>(); roundtrip<cs::USCShared>(); roundtrip<cs::USCShader>(); roundtrip<cs::USCRegisters>();
  roundtrip<cs::USCNoPreshader>(); roundtrip<cs::USCPreshader>(); roundtrip<cs::USCFragmentProperties>(); roundtrip<cs::PPPState>();
  roundtrip<cs::VDMBarrier>(); roundtrip<cs::VDMState>(); roundtrip<cs::VDMStateRestartIndex>(); roundtrip<cs::VDMStateVertexShaderWord0>();
  roundtrip<cs::VDMStateVertexShaderWord1>(); roundtrip<cs::VDMStateVertexOutputs>(); roundtrip<cs::VDMStateTessellation>();
  roundtrip<cs::VDMStateTessellationScale>(); roundtrip<cs::VDMStateVertexUnknown>(); roundtrip<cs::IndexList>(); roundtrip<cs::IndexListBufferLo>();
  roundtrip<cs::IndexListCount>(); roundtrip<cs::IndexListInstances>(); roundtrip<cs::IndexListStart>(); roundtrip<cs::IndexListBufferSize>();
  roundtrip<cs::IndexListIndirectBuffer>(); roundtrip<cs::VDMStreamLink>(); roundtrip<cs::VDMTessellate>(); roundtrip<cs::VDMTessellateFactorBuffer>();
  roundtrip<cs::VDMTessellatePatchCount>(); roundtrip<cs::VDMTessellateInstanceCount>(); roundtrip<cs::VDMTessellateBasePatch>();
  roundtrip<cs::VDMTessellateBaseInstance>(); roundtrip<cs::VDMTessellateInstanceStride>(); roundtrip<cs::VDMTessellateIndirect>();
  roundtrip<cs::VDMTessellateFactorBufferSize>(); roundtrip<cs::VDMStreamTerminate>(); roundtrip<cs::CDMLaunchWord0>(); roundtrip<cs::CDMLaunchWord1>();
  roundtrip<cs::CDMUnkG14X>(); roundtrip<cs::CDMIndirect>(); roundtrip<cs::CDMGlobalSize>(); roundtrip<cs::CDMLocalSize>(); roundtrip<cs::CDMBarrier>();
  roundtrip<cs::CDMStreamLink>(); roundtrip<cs::CDMStreamTerminate>(); roundtrip<cs::CDMStreamReturn>(); roundtrip<cs::ZLSControl>();
  roundtrip<cs::CRISPZLSPixels>(); roundtrip<cs::CRPPPControl>();
  // The fixed words of the companion, by hand.
  CHECK(pack_word(cs::VDMStreamTerminate{}) == 0xc0000000 && pack_word(cs::CDMStreamTerminate{}) == 0x40000000);
  CHECK(pack_word(cs::CDMStreamReturn{}) == 0x80000000);
  cs::VDMBarrier barrier;
  barrier.returns = true;
  CHECK(pack_word(barrier) == kAgxVdmReturn);
  cs::CRPPPControl ppp;
  ppp.enable_w_clamp = true;
  ppp.fixed_point_format = 1;
  CHECK(pack_word(ppp) == kAgxPppControl);
  CHECK(agx_vdm_barrier(ChipClass::G13G) == 0x20100960 && agx_vdm_barrier(ChipClass::G14G) == 0x20100960 &&
        agx_vdm_barrier(ChipClass::G13X) == 0x25100970 && agx_vdm_barrier(ChipClass::G14X) == 0x21100960);
  // Mesa's barrier words decode as VDM barriers with the documented bits.
  cs::VDMBarrier decoded;
  uint8_t b[4];
  const uint32_t g13x = kAgxVdmBarrierG13X;
  memcpy(b, &g13x, 4);
  CHECK(cs::unpack(ConstByteView(b, 4), &decoded) && decoded.unk_4 && decoded.unk_24 && decoded.unk_26 && decoded.unk_5 && decoded.unk_20);
}

}  // namespace

int main() {
  test_encodings();
  test_all_structures();
  test_vdm_stream();
  test_vdm_chunks_and_calls();
  test_cdm_stream();
  test_walker_robustness();
  test_ppp();
  test_usc();
  if (g_failed != 0) {
    printf("AgxControlStreamTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxControlStreamTest: all passed\n");
  return 0;
}
