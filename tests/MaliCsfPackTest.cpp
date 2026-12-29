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

// The descriptor packer and the user command-stream builder of the Mali CSF GPUs (MaliValhallCsf/MaliCsfPack, MaliCsfStream) against
// docs/Hardware/Arm/MaliValhallCsf.Descriptors.md and .Commands.md: spot values of the generated tables written out from the document, every
// modifier (minus, shr, log2, align, signed fields), defaults, the sticky errors, a round trip of every field of every layout, bit flips and
// truncation of the raw bit access, the arena; the instruction templates with their defaults per architecture, the register and scoreboard rules of
// 10.9, the padding, and the FAU register value of 11.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStream.hpp"

using namespace hardware;
using namespace hardware::mali_csf;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t word_at(const std::vector<uint8_t>& m, uint32_t w) {
  return uint32_t{m[w * 4]} | uint32_t{m[w * 4 + 1]} << 8 | uint32_t{m[w * 4 + 2]} << 16 | uint32_t{m[w * 4 + 3]} << 24;
}

void test_tables() {
  // Shader Program, v10-v11: 32 bytes, 32-byte aligned, Binary at word 2 (64 bits); v12-v14 adds Max Warps at word 1 [31:16]; v15 has Register Count.
  const desc::Layout* spd10 = find_layout("Shader Program", 10);
  const desc::Layout* spd12 = find_layout("shader program", 12);
  const desc::Layout* spd15 = find_layout("Shader Program", 15);
  CHECK(spd10 && spd12 && spd15 && spd10 != spd12 && spd12 == find_layout("Shader Program", 14) && spd10 == find_layout("Shader Program", 11));
  CHECK(spd10 && layout_bytes(*spd10) == 32 && layout_alignment(*spd10) == 32);
  const desc::Field* binary = spd10 ? find_field(*spd10, "Binary") : nullptr;
  CHECK(binary && binary->shift == 64 && binary->bits == 64 && binary->kind == desc::Kind::Address);
  CHECK(spd10 && !find_field(*spd10, "Max Warps") && spd12 && find_field(*spd12, "Max Warps") && find_field(*spd12, "Max Warps")->shift == 48);
  CHECK(!find_layout("Shader Program", 9) && !find_layout("No such layout", 10));
  // Tiler Context: Effective Tile Size from v12 at word 2 [23:20]; Layer offset gone on v14.
  const desc::Layout* tc10 = find_layout("Tiler Context", 10);
  const desc::Layout* tc12 = find_layout("Tiler Context", 12);
  const desc::Layout* tc14 = find_layout("Tiler Context", 14);
  CHECK(tc10 && tc12 && tc14 && !find_field(*tc10, "Effective Tile Size") && find_field(*tc12, "Effective Tile Size")->shift == 84);
  CHECK(tc14 && !find_field(*tc14, "Layer offset") && layout_bytes(*tc14) == 128 && layout_alignment(*tc14) == 64);
  // Framebuffer Parameters has no size: v10 ends with Tiler at word 14 (64 bytes), v11 with the VRS plane at word 16 (72 bytes); the aggregate puts
  // the padding right after.
  CHECK(layout_bytes(*find_layout("Framebuffer Parameters", 10)) == 64 && layout_bytes(*find_layout("Framebuffer Parameters", 11)) == 72);
  CHECK(aggregate_offset("Framebuffer", "Padding", 10) == 64 && aggregate_offset("Framebuffer", "Padding", 12) == 72);
  CHECK(aggregate_offset("Framebuffer", "Parameters", 13) == 0 && aggregate_offset("Framebuffer", "Padding", 14) == -1);
  // Enums.
  CHECK(descriptor_enum("Descriptor Type", "Buffer", 10) == 9 && descriptor_enum("Shader stage", "Compute", 14) == 1 &&
        descriptor_enum("Task Axis", "Z", 12) == 2 && descriptor_enum("Descriptor Type", "Nothing", 10) == -1);
}

void test_writer() {
  // Buffer (v11): Type Buffer (9) and Buffer type Simple (1) by default: word 0 = 0x19.
  std::vector<uint8_t> m(32, 0xAA);
  DescriptorWriter w(find_layout("Buffer", 11), 11, ByteView(m.data(), m.size()));
  w.set("Size", 0x1234).set("Address", 0x0000'0012'3456'7000ull).set("Size hi", 1);
  CHECK(w.finish() && word_at(m, 0) == 0x19 && word_at(m, 1) == 0x1234 && word_at(m, 2) == 0x3456'7000u && word_at(m, 3) == 0x12 && word_at(m, 5) == 1);
  CHECK(word_at(m, 7) == 0);   // zeroed before the defaults

  // Tiler Context (v10): FB Width minus 1, the default layer count 1 stored as 0, the default geometry buffer size 65536 stored >> 12 = 16.
  m.assign(128, 0xFF);
  DescriptorWriter tc(find_layout("Tiler Context", 10), 10, ByteView(m.data(), m.size()));
  tc.set("FB Width", 1920).set("FB Height", 1080).set_signed("Layer offset", -1).set("Hierarchy Mask", 0x1FFF);
  CHECK(tc.finish() && word_at(m, 3) == (1919u | 1079u << 16) && word_at(m, 4) == (0x1FFu << 8) && word_at(m, 8) == 16 && word_at(m, 2) == 0x1FFF);
  tc.set("FB Width", 0);                                            // minus 1: below the modifier
  CHECK(!tc.finish() && tc.error() == PackError::Range && strcmp(tc.error_field(), "FB Width") == 0);
  tc.set("Nothing", 1);                                             // the first error stays
  CHECK(tc.error() == PackError::Range && word_at(m, 3) == (1919u | 1079u << 16));
  DescriptorWriter t2(find_layout("Tiler Context", 10), 10, ByteView(m.data(), m.size()));
  CHECK(!t2.set_signed("Layer offset", 256).finish() && t2.error() == PackError::Range);
  DescriptorWriter t3(find_layout("Tiler Context", 10), 10, ByteView(m.data(), m.size()));
  CHECK(!t3.set_signed("Layer offset", -257).finish());
  DescriptorWriter t4(find_layout("Tiler Context", 10), 10, ByteView(m.data(), m.size()));
  CHECK(!t4.set("Hierarchy Mask", 0x2000).finish() && t4.error() == PackError::Range);
  DescriptorWriter t5(find_layout("Tiler Context", 10), 10, ByteView(m.data(), m.size()));
  CHECK(!t5.set("Geometry buffer", 0x1234'5800).finish() && t5.error() == PackError::Alignment);   // >> 12 would lose bits
  DescriptorWriter t6(find_layout("Tiler Context", 10), 10, ByteView(m.data(), m.size()));
  CHECK(t6.set("Geometry buffer", 0x1234'5000).finish() && word_at(m, 8) == (16u | 0x12345u << 12));

  // Log2: Framebuffer Parameters Sample Count; Local Storage WLS Instances default "no workgroup memory" (2^31) stored as 31.
  m.assign(64, 0);
  DescriptorWriter fb(find_layout("Framebuffer Parameters", 10), 10, ByteView(m.data(), m.size()));
  CHECK(fb.set("Sample Count", 4).finish() && (word_at(m, 11) & 7) == 2);
  CHECK(!fb.set("Sample Count", 3).finish() && fb.error() == PackError::NotPowerOfTwo);
  m.assign(32, 0);
  DescriptorWriter ls(find_layout("Local Storage", 12), 12, ByteView(m.data(), m.size()));
  CHECK(ls.finish() && (word_at(m, 1) & 0x1F) == 31);

  // v15 Register Count: aligned to 16, >> 3, - 1.
  m.assign(32, 0);
  DescriptorWriter v15(find_layout("Shader Program", 15), 15, ByteView(m.data(), m.size()));
  CHECK(v15.set("Register Count", 32).finish() && ((word_at(m, 0) >> 20) & 0x1F) == 3 && (word_at(m, 0) & 0xF) == 8);
  CHECK(!v15.set("Register Count", 24).finish() && v15.error() == PackError::Alignment);

  // Enums by name, nested structures by their bytes, wrong uses.
  m.assign(32, 0);
  DescriptorWriter spd(find_layout("Shader Program", 10), 10, ByteView(m.data(), m.size()));
  const uint8_t preload[2] = {0x34, 0x12};
  spd.set_enum("Stage", "Vertex").set_bytes("Preload", ConstByteView(preload));
  CHECK(spd.finish() && word_at(m, 0) == (8u | 3u << 4) && word_at(m, 1) == 0x1234);
  CHECK(!DescriptorWriter(find_layout("Shader Program", 10), 10, ByteView(m.data(), m.size())).set_enum("Stage", "Geometry").finish());
  DescriptorWriter wrong(find_layout("Shader Program", 10), 10, ByteView(m.data(), m.size()));
  CHECK(!wrong.set_bytes("Binary", ConstByteView(preload)).finish() && wrong.error() == PackError::WrongKind);
  DescriptorWriter wrong2(find_layout("Shader Program", 10), 10, ByteView(m.data(), m.size()));
  CHECK(!wrong2.set_enum("Binary", "Compute").finish() && wrong2.error() == PackError::WrongKind);
  const uint8_t three[3] = {1, 2, 3};
  DescriptorWriter wrong3(find_layout("Shader Program", 10), 10, ByteView(m.data(), m.size()));
  CHECK(!wrong3.set_bytes("Preload", ConstByteView(three)).finish() && wrong3.error() == PackError::Range);

  // Memory shorter than the layout: nothing is written, every call fails.
  std::vector<uint8_t> small(31, 0x5A);
  DescriptorWriter none(find_layout("Shader Program", 10), 10, ByteView(small.data(), small.size()));
  CHECK(!none.set("Binary", 0).finish() && none.error() == PackError::NoLayout && small[0] == 0x5A && small[30] == 0x5A);
  DescriptorWriter null_layout(nullptr, 10, ByteView(m.data(), m.size()));
  CHECK(!null_layout.finish() && null_layout.error() == PackError::NoLayout);
}

// Every field of every layout (64 bits or less): a stored pattern decodes to a value that encodes back to the same pattern and reads back the same.
void test_round_trip() {
  uint32_t checked = 0;
  for (const desc::Layout& layout : desc::kLayouts) {
    const uint32_t arch = layout.first_arch;
    const uint32_t bytes = layout_bytes(layout);
    std::vector<uint8_t> m(bytes + 8, 0);
    for (uint32_t i = 0; i < layout.field_count; ++i) {
      const desc::Field& f = desc::kFields[layout.first_field + i];
      if (f.bits > 64) continue;
      bool has_log2 = false;
      for (const desc::Modifier& mod : f.ops) has_log2 |= mod.op == desc::Op::Log2;
      const uint64_t mask = f.bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << f.bits) - 1;
      uint64_t pattern = 0x9E37'79B9'7F4A'7C15ull & mask;
      if (has_log2) pattern &= 0x1F;   // a log2 field stores a shift
      bool aligned_ok = true;
      for (const desc::Modifier& mod : f.ops) aligned_ok &= mod.op != desc::Op::Align;
      const uint64_t value = decode_field(f, pattern);
      uint64_t stored = 0;
      if (aligned_ok && !(has_log2 && pattern >= 64)) {
        const bool shr_overflow = [&] {
          for (const desc::Modifier& mod : f.ops)
            if (mod.op == desc::Op::Shr && (pattern >> (64 - mod.arg)) != 0) return true;
          return false;
        }();
        if (shr_overflow) continue;
        CHECK(encode_field(f, value, &stored) == PackError::None && stored == pattern);
        DescriptorWriter w(layout, arch, ByteView(m.data(), m.size()));
        w.set(f.name, value);
        uint64_t back = 0;
        CHECK(w.finish() && read_field(layout, ConstByteView(m.data(), m.size()), f.name, &back) && back == value);
        ++checked;
      }
    }
  }
  CHECK(checked > 1000);
}

void test_bits() {
  std::vector<uint8_t> m(16, 0);
  CHECK(insert_bits(ByteView(m.data(), 16), 60, 8, 0xAB) && m[7] == 0xB0 && m[8] == 0x0A);
  uint64_t v = 0;
  CHECK(extract_bits(ConstByteView(m.data(), 16), 60, 8, &v) && v == 0xAB);
  CHECK(insert_bits(ByteView(m.data(), 16), 64, 64, ~uint64_t{0}) && m[15] == 0xFF && m[8] == 0xFF);
  CHECK(!insert_bits(ByteView(m.data(), 16), 65, 64, 1) && !insert_bits(ByteView(m.data(), 16), 0, 0, 1) && !insert_bits(ByteView(m.data(), 16), 0, 65, 1));
  CHECK(!extract_bits(ConstByteView(m.data(), 15), 64, 64, &v) && !extract_bits(ConstByteView(), 0, 1, &v));
  // Bit flips: every single-bit change of a descriptor shows up in exactly the fields that cover that bit, and writing the read values back
  // reproduces the bytes.
  const desc::Layout* layout = find_layout("Tiler Context", 12);
  CHECK(layout != nullptr);
  if (!layout) return;
  const uint32_t bytes = layout_bytes(*layout);
  for (uint32_t bit = 0; bit < bytes * 8; ++bit) {
    std::vector<uint8_t> a(bytes, 0);
    a[bit / 8] = static_cast<uint8_t>(1u << (bit % 8));
    std::vector<uint8_t> b(bytes, 0);
    for (uint32_t i = 0; i < layout->field_count; ++i) {
      const desc::Field& f = desc::kFields[layout->first_field + i];
      if (f.bits > 64) continue;
      uint64_t raw = 0;
      CHECK(extract_bits(ConstByteView(a.data(), bytes), f.shift, f.bits, &raw));
      CHECK(insert_bits(ByteView(b.data(), bytes), f.shift, f.bits, raw));
    }
    const bool covered = [&] {
      for (uint32_t i = 0; i < layout->field_count; ++i) {
        const desc::Field& f = desc::kFields[layout->first_field + i];
        if (f.bits <= 64 && bit >= f.shift && bit < f.shift + f.bits) return true;
      }
      return false;
    }();
    CHECK(covered == (a == b));
  }
}

void test_arena() {
  std::vector<uint8_t> host(256, 0xEE);
  DescriptorArena arena(ByteView(host.data(), host.size()), 0x1000'0010);
  ByteView view;
  uint64_t va = 0;
  CHECK(arena.allocate(8, 1, &view, &va) && va == 0x1000'0010 && view.data() == host.data() && view[0] == 0);
  CHECK(arena.allocate(32, 64, &view, &va) && va == 0x1000'0040 && view.data() == host.data() + 0x30 && arena.used() == 0x50);
  CHECK(!arena.allocate(8, 3, &view, &va) && !arena.allocate(0, 8, &view, &va) && !arena.allocate(256, 8, &view, &va));
  CHECK(arena.used() == 0x50);
  CHECK(arena.allocate(0xB0, 16, &view, &va) && arena.used() == 256 && !arena.allocate(1, 1, &view, &va));
  arena.reset();
  CHECK(arena.used() == 0 && arena.allocate(256, 16, &view, &va) && va == 0x1000'0010);
}

// --- Streams.

uint64_t doc_move32(uint64_t reg, uint64_t v) { return (uint64_t{2} << 56) | (reg << 48) | v; }
uint64_t doc_move48(uint64_t reg, uint64_t v) { return (uint64_t{1} << 56) | (reg << 48) | v; }

void test_encoding() {
  CsEncoding e;
  CHECK(!e.resolve(9) && !e.resolve(15) && !e.ready());
  CHECK(e.resolve(10) && e.has(CsOp::RunIdvs) && !e.has(CsOp::RunIdvs2) && !e.has(CsOp::RunFragment2) && e.has(CsOp::SetSbEntry) &&
        !e.has(CsOp::SetStateImm32) && e.scoreboards() == 8);
  CHECK(e.resolve(11) && e.has(CsOp::RunIdvs) && e.has(CsOp::SetStateImm32) && e.scoreboards() == 16);
  CHECK(e.resolve(12) && !e.has(CsOp::RunIdvs) && e.has(CsOp::RunIdvs2) && e.has(CsOp::RunFragment) && !e.has(CsOp::RunFragment2));
  CHECK(e.resolve(14) && e.has(CsOp::RunFragment2) && !e.has(CsOp::RunFragment));
  // RUN_FRAGMENT2's defaults (Ep Offset 28, Staging Count 56, Base Register 0) are in the template.
  const CsTemplate* f2 = e.instruction(CsOp::RunFragment2);
  CHECK(f2 && f2->base == ((uint64_t{14} << 56) | (uint64_t{56} << 24) | (uint64_t{28} << 16)));
  // RUN_COMPUTE on v12 has the Stage field with its default Internal (IDVS Pipeline Stage).
  CHECK(e.resolve(12));
  const CsTemplate* rc = e.instruction(CsOp::RunCompute);
  const int64_t internal = descriptor_enum("IDVS Pipeline Stage", "Internal", 12);
  CHECK(rc && internal >= 0 && rc->base == ((uint64_t{4} << 56) | (static_cast<uint64_t>(internal) << 48)) && rc->find("Ep Limit") && rc->find("task axis"));
  CHECK(e.staging_register("COMPUTE", "JOB_SIZE_Z") == 39 && e.staging_register("IDVS", "FRAGMENT_SPD") == 18 && e.staging_register("IDVS", "SPD_1") == -1);
  CHECK(e.resolve(10) && e.staging_register("IDVS", "SPD_1") == 18 && e.staging_register("FRAGMENT", "FBD_POINTER") == 40);
  CHECK(e.resolve(14) && e.staging_register("FRAGMENT", "FBD_POINTER") == 54 && e.staging_register("FRAGMENT", "BBOX_MIN") == 28);
}

void test_builder() {
  CsEncoding e;
  CHECK(e.resolve(10));
  std::vector<uint64_t> words(16, ~uint64_t{0});
  CsBuilder b(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  CHECK(b.usable_registers() == 92);
  b.move32(5, 0x1234'5678);
  b.move48(6, 0x0000'8000'0000'1000ull);
  b.move64(8, 0x1234'5678'9ABC'DEF0ull);
  b.select_scoreboards(1, 2);
  b.wait(0x6);
  CHECK(b.ok() && b.count() == 6);
  CHECK(words[0] == doc_move32(5, 0x1234'5678) && words[1] == doc_move48(6, 0x0000'8000'0000'1000ull));
  CHECK(words[2] == doc_move32(8, 0x9ABC'DEF0) && words[3] == doc_move32(9, 0x1234'5678));
  CHECK(words[4] == ((uint64_t{23} << 56) | 0x21));                  // SET_SB_ENTRY endpoint 1 [3:0], other 2 [7:4]
  CHECK(words[5] == ((uint64_t{3} << 56) | (uint64_t{6} << 16)));    // WAIT mask [31:16]
  CHECK(b.finish() && b.count() == 8 && words[6] == 0 && words[7] == 0 && b.bytes() == 64);

  // Register rules: the kernel's top 4 and odd pairs.
  CsBuilder r(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  r.move32(92, 1);
  CHECK(!r.ok() && r.error() == CsError::BadRegister && r.count() == 0);
  CsBuilder r2(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  r2.move48(3, 1);
  CHECK(r2.error() == CsError::BadRegister);
  CsBuilder r3(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  r3.move48(90, 1);   // 90, 91 is the last usable pair
  r3.move48(4, uint64_t{1} << 48);
  CHECK(r3.error() == CsError::BadField && r3.count() == 1);
  CsBuilder r4(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  r4.load_multiple(80, 0x1000, 2, -8);   // r92 would be loaded
  CHECK(r4.error() == CsError::BadRegister);
  CsBuilder r5(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  r5.load_multiple(16, 0x00FF, 2, -8);
  CHECK(r5.ok() && words[0] == ((uint64_t{20} << 56) | (uint64_t{16} << 48) | (uint64_t{2} << 40) | (uint64_t{0xFF} << 16) | 0xFFF8));

  // Scoreboards: 8 entries on v10, never wait on the signalled slot.
  CsBuilder s(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  s.wait(1u << 8);
  CHECK(s.error() == CsError::BadScoreboard);
  CsBuilder s2(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  s2.heap_operation(1, 0x2, 1);
  CHECK(s2.error() == CsError::BadScoreboard);
  CsBuilder s3(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  s3.heap_operation(1, 0x2, 3);
  s3.sync_add64(4, 6, 0x1, 2);
  CHECK(s3.ok() && words[0] == ((uint64_t{49} << 56) | (uint64_t{3} << 48) | (uint64_t{1} << 32) | (uint64_t{2} << 16)));
  CHECK(words[1] == ((uint64_t{51} << 56) | (uint64_t{2} << 48) | (uint64_t{6} << 40) | (uint64_t{4} << 32) | (uint64_t{1} << 16) | 1));

  // A full buffer is sticky; the RUN_IDVS2 of v12 is missing on v10.
  std::vector<uint64_t> two(2);
  CsBuilder f(e, ArrayView<uint64_t>(two.data(), two.size()), 96);
  f.nop();
  f.nop();
  f.nop();
  CHECK(f.error() == CsError::Full && f.count() == 2 && !f.finish());
  CsBuilder m(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  m.emit(CsOp::RunIdvs2);
  CHECK(m.error() == CsError::Missing);
  CsBuilder bad(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  bad.emit(CsOp::RunCompute).set("Task Increment", 1u << 14);
  CHECK(bad.error() == CsError::BadField);
  CsBuilder bad2(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  bad2.emit(CsOp::RunCompute).set("No such field", 0);
  CHECK(bad2.error() == CsError::BadField);
  CsEncoding unresolved;
  CsBuilder nr(unresolved, ArrayView<uint64_t>(words.data(), words.size()), 96);
  CHECK(nr.error() == CsError::NotReady);

  // v11+: SET_STATE_IMM32 SB Sel Endpoint (0) and SB Sel Other (1), the value in [31:0], the state in [39:32].
  CHECK(e.resolve(11));
  CsBuilder v11(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  v11.select_scoreboards(3, 15);
  v11.select_scoreboards(16, 1);
  CHECK(v11.count() == 2 && words[0] == ((uint64_t{28} << 56) | 3) && words[1] == ((uint64_t{28} << 56) | (uint64_t{1} << 32) | 15) &&
        v11.error() == CsError::BadScoreboard);
  // REQ_RESOURCE bits.
  CsBuilder req(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  req.request_resources(0x9);
  req.request_resources(0x10);
  CHECK(req.count() == 1 && words[0] == ((uint64_t{34} << 56) | 0x9) && req.error() == CsError::BadField);
}

void test_fau() {
  uint64_t v = 0;
  CHECK(fau_register_value(0x0000'0080'0000'1000ull, 3, &v) && v == (0x0000'0080'0000'1000ull | (uint64_t{3} << 56)));
  CHECK(!fau_register_value(uint64_t{1} << 56, 1, &v) && !fau_register_value(0x1000, 256, &v) && !fau_register_value(0x1004, 1, &v));
}

}  // namespace

int main() {
  test_tables();
  test_writer();
  test_round_trip();
  test_bits();
  test_arena();
  test_encoding();
  test_builder();
  test_fau();
  if (g_failed) {
    printf("MaliCsfPackTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfPackTest: all passed\n");
  return 0;
}
