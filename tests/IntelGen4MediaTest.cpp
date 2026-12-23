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

// The media pipeline and video decode commands of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.Media.md): the feature map per
// group, the URB split, VFE_STATE, VFE_STATE_EX with the H.264 scoreboard, interface descriptors, MEDIA_STATE_POINTERS, MEDIA_OBJECT in
// generic and IS mode, MEDIA_OBJECT_EX, the 3D-to-media sequence of 2.2 on Ironlake, G45 and 965GM (quirk 48, the empty 3D URB, the
// URB_FENCE padding), the state change and the way back, VLD_STATE and VLD slices, the BSD error registers and every BSD command with
// the phantom slice, the 4.6 buffer sizes and the 4.8 command-buffer end. Dwords are worked out by hand from the companion's tables; every
// refusal is checked to leave the writer untouched.
#include <stdio.h>
#include <vector>
#include "FakeIntelGen4Rig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Media.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4UnitState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4VertexFetch.hpp"

using namespace hardware::intel_gen4;
using drivertest::IntelGen4Rig;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kG965 = 0x29A2, kG45 = 0x2E22, kIlkM = 0x0046;

struct Buffer {
  explicit Buffer(uint32_t n) : space(n, 0xDEADBEEFu), w(ArrayView<uint32_t>(space.data(), n)) {}
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  uint32_t operator[](uint32_t i) const { return space[i]; }
};

bool same(const uint32_t* got, std::initializer_list<uint32_t> want) {
  uint32_t i = 0;
  for (uint32_t v : want) {
    if (got[i] != v) {
      printf("  dword %u: 0x%08X, expected 0x%08X\n", i, got[i], v);
      return false;
    }
    ++i;
  }
  return true;
}

void test_features() {
  CHECK(!media_mode_supported(Group::I965G, MediaMode::Vld));   // quirk 49
  CHECK(media_mode_supported(Group::I965GM, MediaMode::Vld) && media_mode_supported(Group::G45, MediaMode::Vld) &&
        media_mode_supported(Group::Ironlake, MediaMode::Vld));
  for (Group g : {Group::I965G, Group::I965GM, Group::G45, Group::GM45, Group::Ironlake}) {
    CHECK(media_mode_supported(g, MediaMode::Generic) && media_mode_supported(g, MediaMode::Is));
    const bool ext = g != Group::I965G && g != Group::I965GM;
    CHECK(media_mode_supported(g, MediaMode::AvcIt) == ext && media_mode_supported(g, MediaMode::AvcMc) == ext &&
          media_mode_supported(g, MediaMode::Vc1It) == ext);
    CHECK(media_extended(g) == ext && media_bsd(g) == ext && media_scoreboard(g) == (g == Group::Ironlake));
  }
}

void test_urb() {
  MediaUrbLayout l;
  CHECK(plan_media_urb(Group::G45, kMediaUrbMpeg2Vld, &l) == MemStatus::Ok);
  CHECK(l.vfe_fence == 364 && l.cs_fence == 384 && l.max_threads_field == 27);
  CHECK(plan_media_urb(Group::I965GM, kMediaUrbMpeg2Vld, &l) == MemStatus::NoSpace);   // 364 rows > the 965's 256
  CHECK(plan_media_urb(Group::Ironlake, kMediaUrbAvcItIronlake, &l) == MemStatus::Ok && l.vfe_fence == 1008 && l.cs_fence == 1024 &&
        l.max_threads_field == 62);
  CHECK(plan_media_urb(Group::GM45, kMediaUrbAvcItG4x, &l) == MemStatus::Ok && l.vfe_fence == 368 && l.cs_fence == 384);
  CHECK(plan_media_urb(Group::Ironlake, {64, 16, 1, 1}, &l) == MemStatus::NoSpace);   // 1024 + 1
  CHECK(plan_media_urb(Group::Ironlake, {64, 16, 0, 0}, &l) == MemStatus::Ok && l.vfe_fence == 1024);
  CHECK(plan_media_urb(Group::G45, {0, 1, 0, 0}, &l) == MemStatus::BadArgument);
  CHECK(plan_media_urb(Group::G45, {65, 1, 0, 0}, &l) == MemStatus::BadArgument);
  CHECK(plan_media_urb(Group::G45, {1, 0, 0, 0}, &l) == MemStatus::BadArgument);
  CHECK(plan_media_urb(Group::Ironlake, {1, 513, 0, 0}, &l) == MemStatus::BadArgument);
  CHECK(plan_media_urb(Group::G45, {1, 1, 8, 1}, &l) == MemStatus::BadArgument);
  CHECK(plan_media_urb(Group::G45, {1, 1, 1, 0}, &l) == MemStatus::BadArgument);
  CHECK(plan_media_urb(Group::G45, {1, 1, 0, 1}, &l) == MemStatus::BadArgument);
  CHECK(plan_media_urb(Group::G45, {1, 1, 1, 33}, &l) == MemStatus::BadArgument);
}

void test_vfe_state() {
  MediaUrbLayout mpeg2, avc, small;
  CHECK(plan_media_urb(Group::G45, kMediaUrbMpeg2Vld, &mpeg2) == MemStatus::Ok);
  CHECK(plan_media_urb(Group::Ironlake, kMediaUrbAvcItIronlake, &avc) == MemStatus::Ok);
  CHECK(plan_media_urb(Group::I965G, {8, 4, 0, 0}, &small) == MemStatus::Ok);
  uint32_t out[kVfeStateDwords] = {};
  VfeStateDesc d;
  d.mode = MediaMode::Vld;
  d.interface_descriptors = 0x1000;
  CHECK(build_vfe_state(Group::G45, d, mpeg2, ArrayView<uint32_t>(out)) == MemStatus::Ok);
  CHECK(same(out, {0, 0x360C3808, 0x1000}));
  d.scratch_base = 0x400;
  d.scratch_kib = 2;
  CHECK(build_vfe_state(Group::G45, d, mpeg2, ArrayView<uint32_t>(out)) == MemStatus::Ok && out[0] == 0x401);
  VfeStateDesc a;
  a.mode = MediaMode::AvcIt;
  a.extended = true;
  a.interface_descriptors = 0x2000;
  CHECK(build_vfe_state(Group::Ironlake, a, avc, ArrayView<uint32_t>(out)) == MemStatus::Ok);
  CHECK(same(out, {0x80, 0x7C0F7E38, 0x2000}));
  // Refusals; the output keeps what it held.
  out[0] = 0x1234;
  CHECK(build_vfe_state(Group::I965G, d, small, ArrayView<uint32_t>(out)) == MemStatus::Unsupported);   // no VLD (quirk 49)
  CHECK(build_vfe_state(Group::I965GM, a, small, ArrayView<uint32_t>(out)) == MemStatus::Unsupported);
  VfeStateDesc g;
  g.extended = true;
  CHECK(build_vfe_state(Group::I965GM, g, small, ArrayView<uint32_t>(out)) == MemStatus::Unsupported);
  VfeStateDesc v = d;
  v.children = true;
  CHECK(build_vfe_state(Group::G45, v, mpeg2, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  v = d;
  v.extended = true;
  CHECK(build_vfe_state(Group::G45, v, mpeg2, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  v = d;
  v.scratch_kib = 13;
  CHECK(build_vfe_state(Group::G45, v, mpeg2, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  v = d;
  v.scratch_base = 0x600;
  CHECK(build_vfe_state(Group::G45, v, mpeg2, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  v = d;
  v.scratch_kib = 0;
  CHECK(build_vfe_state(Group::G45, v, mpeg2, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);   // a base without size
  v = d;
  v.interface_descriptors = 0x1008;
  CHECK(build_vfe_state(Group::G45, v, mpeg2, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  CHECK(build_vfe_state(Group::G45, d, MediaUrbLayout{}, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  CHECK(build_vfe_state(Group::G45, d, mpeg2, ArrayView<uint32_t>(out, 2)) == MemStatus::BadArgument);
  CHECK(out[0] == 0x1234);
}

void test_vfe_state_ex() {
  VfeStateExDesc d;
  d.sub_fields = 3;
  d.residual_offset_dwords = 16;
  d.weight_grf = 4;
  d.residual_grf = 6;
  for (uint8_t i = 0; i < 16; ++i) d.remap[i] = i;
  avc_scoreboard(&d);
  uint32_t out[kVfeStateExDwords] = {};
  CHECK(build_vfe_state_ex(Group::Ironlake, MediaMode::AvcIt, d, ArrayView<uint32_t>(out)) == MemStatus::Ok);
  CHECK(same(out, {0, 0x03100406, 0x76543210, 0xFEDCBA98, 0x800000FF, 0xFFF1F00F, 0xEFE1E01F, 0}));
  // G4X has no scoreboard: the same without it.
  VfeStateExDesc g = d;
  g.scoreboard = false;
  g.scoreboard_mask = 0;
  for (auto& dep : g.dependencies) dep = ScoreboardDependency{};
  CHECK(build_vfe_state_ex(Group::G45, MediaMode::AvcIt, g, ArrayView<uint32_t>(out)) == MemStatus::Ok);
  CHECK(same(out, {0, 0x03100406, 0x76543210, 0xFEDCBA98, 0, 0, 0, 0}));
  out[1] = 0x5555;
  CHECK(build_vfe_state_ex(Group::G45, MediaMode::AvcIt, d, ArrayView<uint32_t>(out)) == MemStatus::Unsupported);
  CHECK(build_vfe_state_ex(Group::I965GM, MediaMode::Generic, g, ArrayView<uint32_t>(out)) == MemStatus::Unsupported);
  CHECK(build_vfe_state_ex(Group::Ironlake, MediaMode::Vld, g, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  CHECK(build_vfe_state_ex(Group::Ironlake, MediaMode::AvcMc, g, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  VfeStateExDesc mc = g;
  mc.residual_fixed_offset = true;
  CHECK(build_vfe_state_ex(Group::Ironlake, MediaMode::AvcMc, mc, ArrayView<uint32_t>(out)) == MemStatus::Ok && out[1] == 0x07100406);
  VfeStateExDesc bad = g;
  bad.sub_fields = 2;
  CHECK(build_vfe_state_ex(Group::G45, MediaMode::AvcIt, bad, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  bad = g;
  bad.residual_offset_dwords = 12;
  CHECK(build_vfe_state_ex(Group::G45, MediaMode::AvcIt, bad, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  bad.residual_offset_dwords = 256;
  CHECK(build_vfe_state_ex(Group::G45, MediaMode::AvcIt, bad, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  bad = g;
  bad.remap[15] = 16;
  CHECK(build_vfe_state_ex(Group::G45, MediaMode::AvcIt, bad, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  bad = g;
  bad.residual_grf = 32;
  CHECK(build_vfe_state_ex(Group::G45, MediaMode::AvcIt, bad, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  bad = d;
  bad.dependencies[3].dx = 8;
  CHECK(build_vfe_state_ex(Group::Ironlake, MediaMode::AvcIt, bad, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  bad = g;
  bad.scoreboard_mask = 1;   // a mask without the scoreboard
  CHECK(build_vfe_state_ex(Group::Ironlake, MediaMode::AvcIt, bad, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  CHECK(out[1] == 0x07100406);
}

void test_interface_descriptor() {
  InterfaceDescriptorDesc d;
  d.kernel = 0x2000;
  d.constant_read_length = 30;
  d.binding_table = 0x40;
  d.binding_entries = 5;
  uint32_t out[kInterfaceDescriptorDwords] = {};
  CHECK(build_interface_descriptor(Group::G45, d, ArrayView<uint32_t>(out)) == MemStatus::Ok);
  CHECK(same(out, {0x200F, 0x78000000, 0, 0x45}));
  InterfaceDescriptorDesc i = d;
  i.high_priority = true;
  i.samplers = 5;
  i.sampler_state = 0x100;
  i.grf_registers = 64;
  i.single_program_flow = true;
  i.alternate_float = true;
  i.constant_read_offset = 2;
  CHECK(build_interface_descriptor(Group::Ironlake, i, ArrayView<uint32_t>(out)) == MemStatus::Ok);
  CHECK(same(out, {0x2007, 0x78270000, 0x108, 0x45}));
  out[0] = 1;
  CHECK(build_interface_descriptor(Group::G45, i, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);   // priority: ILK only
  InterfaceDescriptorDesc b = d;
  for (uint32_t grf : {0u, 12u, 136u}) {
    b.grf_registers = grf;
    CHECK(build_interface_descriptor(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  }
  b = d;
  b.kernel = 0x2010;
  CHECK(build_interface_descriptor(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  b.kernel = 0;
  CHECK(build_interface_descriptor(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  b = d;
  b.binding_entries = 32;
  CHECK(build_interface_descriptor(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  b = d;
  b.binding_table = 0;
  CHECK(build_interface_descriptor(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  b = d;
  b.samplers = 17;
  b.sampler_state = 0x100;
  CHECK(build_interface_descriptor(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  b.samplers = 1;
  b.sampler_state = 0;
  CHECK(build_interface_descriptor(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  b = d;
  b.constant_read_length = 64;
  CHECK(build_interface_descriptor(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  b = d;
  b.binding_table = 0x48;
  CHECK(build_interface_descriptor(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  CHECK(out[0] == 1);
}

void test_state_pointers() {
  Buffer b(4);
  CHECK(emit_media_state_pointers(GenIndex::G4x, 0x40, 0x80, b.w) == MemStatus::Ok);
  CHECK(same(b.space.data(), {0x70000001, 0x41, 0x80}));
  CHECK(emit_media_state_pointers(GenIndex::G4x, 0, 0x80, b.w) == MemStatus::NoSpace);
  CHECK(b.w.count() == 3);
  Buffer c(3);
  CHECK(emit_media_state_pointers(GenIndex::Gen4, 0, 0x80, c.w) == MemStatus::Ok && same(c.space.data(), {0x70000001, 0, 0x80}));
  Buffer e(8);
  CHECK(emit_media_state_pointers(GenIndex::Gen4, 0, 0, e.w) == MemStatus::BadArgument);
  CHECK(emit_media_state_pointers(GenIndex::Gen4, 0, 0x90, e.w) == MemStatus::BadArgument);
  CHECK(emit_media_state_pointers(GenIndex::Gen4, 0x48, 0x80, e.w) == MemStatus::BadArgument);
  CHECK(e.w.count() == 0);
}

void test_media_object() {
  const uint32_t inline_data[3] = {1, 2, 3};
  MediaObjectDesc d;
  d.interface_descriptor = 5;
  d.indirect_bytes = 64;
  d.indirect_start = 0x100;
  d.inline_data = ArrayView<const uint32_t>(inline_data);
  Buffer b(16);
  CHECK(emit_media_object(Group::G45, d, b.w) == MemStatus::Ok);
  CHECK(b.w.count() == 7 && same(b.space.data(), {0x71000005, 5, 64, 0x100, 1, 2, 3}));
  MediaObjectDesc s = d;
  s.thread_sync = true;
  s.retain_urb_for_children = true;
  CHECK(emit_media_object(Group::I965GM, s, b.w) == MemStatus::Ok && b[9] == 0x11000040);
  CHECK(b.w.count() == 14);
  Buffer e(600);
  CHECK(emit_media_object(Group::I965G, s, e.w) == MemStatus::Unsupported);   // no URB retention on the 965G
  MediaObjectDesc x = d;
  x.indirect_bytes = 48;
  CHECK(emit_media_object(Group::G45, x, e.w) == MemStatus::BadArgument);   // generic: 32-byte multiples
  x.indirect_bytes = 1984 + 32;
  CHECK(emit_media_object(Group::G45, x, e.w) == MemStatus::BadArgument);   // above 496 dwords
  std::vector<uint32_t> big(503, 0);
  x = d;
  x.inline_data = ArrayView<const uint32_t>(big.data(), 503);
  x.indirect_bytes = 0;
  x.indirect_start = 0;
  CHECK(emit_media_object(Group::G45, x, e.w) == MemStatus::BadArgument);
  x.inline_data = ArrayView<const uint32_t>(big.data(), 400);   // 1600 bytes + 480 > 63 registers
  x.indirect_bytes = 480;
  CHECK(emit_media_object(Group::G45, x, e.w) == MemStatus::BadArgument);
  x.indirect_bytes = 416;   // 1600 + 416 = 2016: exactly 63 registers
  CHECK(emit_media_object(Group::G45, x, e.w) == MemStatus::Ok && e.w.count() == 404 && e[0] == 0x71000000u + 402u);
  x = d;
  x.indirect_bytes = 0;   // a start without data
  CHECK(emit_media_object(Group::G45, x, e.w) == MemStatus::BadArgument);
  x = d;
  x.interface_descriptor = 128;
  CHECK(emit_media_object(Group::G45, x, e.w) == MemStatus::BadArgument);
  x = d;
  x.indirect_start = 1u << 29;
  CHECK(emit_media_object(Group::G45, x, e.w) == MemStatus::BadArgument);
  x = d;
  x.mode = MediaMode::Vld;
  CHECK(emit_media_object(Group::G45, x, e.w) == MemStatus::BadArgument);
  x.mode = MediaMode::Is;   // fewer than 10 inline dwords
  CHECK(emit_media_object(Group::G45, x, e.w) == MemStatus::BadArgument);
  CHECK(e.w.count() == 404);
  Buffer small(6);
  CHECK(emit_media_object(Group::G45, d, small.w) == MemStatus::NoSpace && small.w.count() == 0 && small[0] == 0xDEADBEEFu);

  // IS mode (3.3): ten inline dwords and coefficient dwords.
  IsMacroblock mb;
  mb.motion_vertical_field_select = 5;
  mb.second_field = true;
  mb.motion_type = 2;
  mb.field_dct = true;
  mb.forward = true;
  mb.coded_block_pattern = 0x3F;
  mb.motion_vectors[0] = 0x00010002;
  mb.motion_vectors[3] = 0xFFFF0004;
  mb.picture_coding_type = 2;
  mb.picture_structure = 3;
  mb.mb_x = 10;
  mb.mb_y = 20;
  uint32_t is[kMediaIsInlineDwords] = {};
  CHECK(build_is_inline(mb, ArrayView<uint32_t>(is)) == MemStatus::Ok);
  CHECK(same(is, {0x5A220000, 0, 0xFC0, 0, 0x00010002, 0, 0, 0xFFFF0004, 0xB0000, 0x014000A0}));
  CHECK(is_coefficient(-2, 9, true) == 0xFFFE0013u && is_coefficient(300, 63, false) == 0x012C007Eu);
  MediaObjectDesc isd;
  isd.mode = MediaMode::Is;
  isd.inline_data = ArrayView<const uint32_t>(is);
  isd.indirect_bytes = 8;
  isd.indirect_start = 0x40;
  Buffer ib(16);
  CHECK(emit_media_object(Group::I965G, isd, ib.w) == MemStatus::Ok && ib.w.count() == 14 && ib[0] == 0x7100000C && ib[2] == 8);
  isd.indirect_bytes = 6;
  CHECK(emit_media_object(Group::I965G, isd, ib.w) == MemStatus::BadArgument);
  IsMacroblock bad = mb;
  bad.mb_x = 128;
  CHECK(build_is_inline(bad, ArrayView<uint32_t>(is)) == MemStatus::BadArgument);
  bad = mb;
  bad.picture_coding_type = 0;
  CHECK(build_is_inline(bad, ArrayView<uint32_t>(is)) == MemStatus::BadArgument);
  bad = mb;
  bad.coded_block_pattern = 64;
  CHECK(build_is_inline(bad, ArrayView<uint32_t>(is)) == MemStatus::BadArgument);
  CHECK(build_is_inline(mb, ArrayView<uint32_t>(is, 9)) == MemStatus::BadArgument);
}

void test_media_object_ex() {
  uint32_t inline_data[8] = {};
  MediaObjectExDesc d;
  d.mode = MediaMode::AvcIt;
  d.selector = 3;
  d.use_scoreboard = true;
  d.x = 5;
  d.y = 7;
  d.colour = 1;
  d.indirect_bytes = 128;
  d.indirect_start = 0x200;
  d.inline_data = ArrayView<const uint32_t>(inline_data);
  Buffer b(64);
  CHECK(emit_media_object_ex(Group::Ironlake, d, b.w) == MemStatus::Ok);
  CHECK(b.w.count() == 12 && same(b.space.data(), {0x7101000A, 0xF407F005, 0x03200080, 0x200, 0, 0}));
  MediaObjectExDesc g = d;
  g.use_scoreboard = false;
  g.x = g.y = g.colour = 0;
  g.thread_sync = true;
  CHECK(emit_media_object_ex(Group::G45, g, b.w) == MemStatus::Ok && b[13] == 0 && b[14] == 0x03100080);
  const uint64_t before = b.w.count();
  CHECK(emit_media_object_ex(Group::G45, d, b.w) == MemStatus::Unsupported);   // no scoreboard on G4X
  CHECK(emit_media_object_ex(Group::I965GM, g, b.w) == MemStatus::Unsupported);
  MediaObjectExDesc x = g;
  x.mode = MediaMode::Vld;
  CHECK(emit_media_object_ex(Group::G45, x, b.w) == MemStatus::BadArgument);
  x = g;
  x.mode = MediaMode::AvcMc;
  x.indirect_bytes = 36;
  CHECK(emit_media_object_ex(Group::G45, x, b.w) == MemStatus::BadArgument);   // AVC-MC: 8-dword multiples
  x.indirect_bytes = 6;
  x.mode = MediaMode::AvcIt;
  CHECK(emit_media_object_ex(Group::G45, x, b.w) == MemStatus::BadArgument);   // dword multiples
  x = g;
  x.inline_data = ArrayView<const uint32_t>();
  CHECK(emit_media_object_ex(Group::G45, x, b.w) == MemStatus::BadArgument);
  x = g;
  x.x = 1;   // a position without the scoreboard
  CHECK(emit_media_object_ex(Group::G45, x, b.w) == MemStatus::BadArgument);
  x = d;
  x.x = 512;
  CHECK(emit_media_object_ex(Group::Ironlake, x, b.w) == MemStatus::BadArgument);
  x = d;
  x.selector = 128;
  CHECK(emit_media_object_ex(Group::Ironlake, x, b.w) == MemStatus::BadArgument);
  CHECK(b.w.count() == before);
  Buffer small(11);
  CHECK(emit_media_object_ex(Group::Ironlake, d, small.w) == MemStatus::NoSpace && small.w.count() == 0);
  MediaObjectExDesc mc = g;
  mc.mode = MediaMode::AvcMc;
  mc.indirect_bytes = 64;
  CHECK(emit_media_object_ex(Group::GM45, mc, b.w) == MemStatus::Ok);
}

// The 3D state a batch used, for the transition before Ironlake.
UnitStatePointers transition_pointers(uint32_t empty_sf) {
  UnitStatePointers u;
  u.vs = 0x1000;
  u.clip_enable = true;
  u.clip = 0x1040;
  u.sf = empty_sf;
  u.wm = 0x1080;
  u.cc = 0x10C0;
  return u;
}

void test_pipeline() {
  // Ironlake: no empty-3D step, no quirk 48.
  {
    MediaPipelineSetup s;
    CHECK(plan_media_urb(Group::Ironlake, kMediaUrbMpeg2Vld, &s.urb) == MemStatus::Ok);
    s.bases.surface = 0x10000;
    s.bases.indirect_object = 0x200000;
    s.bases.instruction = 0x300000;
    s.vfe_state = 0x1000;
    s.extended_state = 0x1100;
    s.curbe.valid = true;
    s.curbe.address = 0x4000;
    s.curbe.units = 16;
    Buffer b(64);
    CHECK(emit_media_pipeline(Group::Ironlake, s, 0, b.w) == MemStatus::Ok);
    Buffer sba(8);
    CHECK(emit_state_base_address(GenIndex::Ironlake, s.bases, sba.w) == MemStatus::Ok && sba.w.count() == 8);
    CHECK(b.w.count() == 2 + 3 + 8 + 3 + 2 + 2);
    CHECK(same(b.space.data(), {0x02000000, 0x69040001, 0x60003001, 0, 0x4005B000}));
    CHECK(same(b.space.data() + 5, {sba[0], sba[1], sba[2], sba[3], sba[4], sba[5], sba[6], sba[7]}));
    CHECK(same(b.space.data() + 13, {0x70000001, 0x1101, 0x1000, 0x60010000, 0xF1, 0x60020100, 0x400F}));
  }
  // G45 from 3D: the empty 3D URB (pointers with the empty SF_STATE, a URB_FENCE of empty 3D sections), padding for the erratum.
  {
    uint32_t sf[16] = {};
    const uint32_t sf_dwords = sf_state_dwords(GenIndex::G4x);
    for (uint32_t i = 0; i < sf_dwords; ++i) sf[i] = 0x77;
    CHECK(build_empty_sf_state(Group::G45, ArrayView<uint32_t>(sf, sf_dwords)) == MemStatus::Ok);
    bool zero = true;
    for (uint32_t i = 0; i < sf_dwords; ++i) zero &= sf[i] == 0;
    CHECK(zero);
    CHECK(build_empty_sf_state(Group::Ironlake, ArrayView<uint32_t>(sf, sf_dwords)) == MemStatus::Unsupported);
    CHECK(build_empty_sf_state(Group::G45, ArrayView<uint32_t>(sf, sf_dwords - 1)) == MemStatus::BadArgument);

    MediaPipelineSetup s;
    CHECK(plan_media_urb(Group::G45, kMediaUrbMpeg2Vld, &s.urb) == MemStatus::Ok);
    s.transition = transition_pointers(0x1100);
    s.vfe_state = 0x2000;
    s.extended_state = 0x2040;
    Buffer pointers(8);
    CHECK(emit_pipelined_pointers(GenIndex::G4x, s.transition_bases, s.transition, pointers.w) == MemStatus::Ok);
    const uint32_t np = static_cast<uint32_t>(pointers.w.count());
    Buffer b(80);
    // The batch already holds 5 dwords: MI_FLUSH at 5, the pointers at 6..(5 + np), the 3D URB_FENCE would start at 6 + np.
    CHECK(emit_media_pipeline(Group::G45, s, 5, b.w) == MemStatus::Ok);
    CHECK(b[0] == 0x02000000);
    bool pointers_same = true;
    for (uint32_t i = 0; i < np; ++i) pointers_same &= b[1 + i] == pointers[i];
    CHECK(pointers_same);
    uint32_t at = 1 + np;
    const uint32_t pad = urb_fence_padding(5 + at);
    for (uint32_t i = 0; i < pad; ++i) CHECK(b[at + i] == 0);
    at += pad;
    CHECK(same(b.space.data() + at, {0x60000F01, 0, 0, 0x69040001}));
    at += 4;
    const uint32_t pad2 = urb_fence_padding(5 + at);
    at += pad2;
    CHECK(same(b.space.data() + at, {0x60003001, 0, (364u << 10) | (384u << 20)}));
    at += 3;
    Buffer sba(8);
    CHECK(emit_state_base_address(GenIndex::G4x, s.bases, sba.w) == MemStatus::Ok);
    const uint32_t nsba = static_cast<uint32_t>(sba.w.count());
    CHECK(nsba == 6);
    at += nsba;
    CHECK(same(b.space.data() + at, {0x70000001, 0x2041, 0x2000, 0x60010000, 0xF1}));
    CHECK(b.w.count() == at + 5);
    // With the batch at offset 0 the first fence lands at 1 + np = 8 and the second at 12 + 3 = ...: no padding needed there.
    Buffer c(80);
    CHECK(emit_media_pipeline(Group::G45, s, 0, c.w) == MemStatus::Ok);
    // Not from 3D: no transition.
    s.from_3d = false;
    Buffer d(80);
    CHECK(emit_media_pipeline(Group::G45, s, 0, d.w) == MemStatus::Ok);
    CHECK(same(d.space.data(), {0x02000000, 0x69040001, 0x60003001, 0, (364u << 10) | (384u << 20)}));
  }
  // 965GM from 3D: quirk 48 (the CACHE_MODE_1 toggle, the loader's vertex state), STATE_SIP, no CURBE.
  {
    MediaPipelineSetup s;
    CHECK(plan_media_urb(Group::I965GM, {16, 8, 1, 8}, &s.urb) == MemStatus::Ok);
    s.transition = transition_pointers(0x1100);
    s.vfe_state = 0x2000;
    s.write_sip = true;
    s.sip = 0x500;
    s.loader_buffer = 0x80000;
    s.loader_bytes = 0x1000;
    s.curbe.valid = true;
    s.curbe.address = 0x3000;
    s.curbe.units = 8;
    Buffer b(96);
    CHECK(emit_media_pipeline(Group::I965GM, s, 0, b.w) == MemStatus::Ok);
    Buffer pointers(8);
    CHECK(emit_pipelined_pointers(GenIndex::Gen4, s.transition_bases, s.transition, pointers.w) == MemStatus::Ok);
    const uint32_t np = static_cast<uint32_t>(pointers.w.count());
    uint32_t at = 1 + np;
    at += urb_fence_padding(at);
    CHECK(same(b.space.data() + at, {0x60000F01, 0, 0, 0x11000001, 0x2124, 0x10000000, 0x61040001, 0x11000001, 0x2124, 0x10001000}));
    at += 10;
    at += urb_fence_padding(at);
    CHECK(same(b.space.data() + at, {0x60003001, 0, (128u << 10) | (256u << 20)}));
    at += 3 + 6;   // STATE_BASE_ADDRESS
    CHECK(same(b.space.data() + at, {0x70000001, 0, 0x2000, 0x60010000, 0x71, 0x61020000, 0x500}));
    at += 7;
    Buffer vertex(16);
    VertexBuffer vb;
    vb.pitch = 0x20;
    vb.address = 0x80000;
    vb.size = 0x1000;
    CHECK(emit_vertex_buffers(GenIndex::Gen4, ArrayView<const VertexBuffer>(&vb, 1), vertex.w) == MemStatus::Ok);
    VertexAttribute el[2];
    for (uint32_t i = 0; i < 2; ++i) {
      el[i].offset = 16 * i;
      el[i].format = 0x002;
      el[i].integer = true;
    }
    VertexElementsRequest ve;
    ve.attributes = ArrayView<const VertexAttribute>(el);
    CHECK(emit_vertex_elements(GenIndex::Gen4, ve, vertex.w) == MemStatus::Ok);
    bool vertex_same = true;
    for (uint32_t i = 0; i < vertex.w.count(); ++i) vertex_same &= b[at + i] == vertex[i];
    CHECK(vertex_same);
    at += static_cast<uint32_t>(vertex.w.count());
    CHECK(same(b.space.data() + at, {0x60020100, 0x3007}));
    CHECK(b.w.count() == at + 2);

    // Refusals write nothing.
    Buffer e(96);
    MediaPipelineSetup x = s;
    x.loader_buffer = 0;
    CHECK(emit_media_pipeline(Group::I965GM, x, 0, e.w) == MemStatus::BadArgument);
    x = s;
    x.vfe_state = 0;
    CHECK(emit_media_pipeline(Group::I965GM, x, 0, e.w) == MemStatus::BadArgument);
    x = s;
    x.vfe_state = 0x2010;
    CHECK(emit_media_pipeline(Group::I965GM, x, 0, e.w) == MemStatus::BadArgument);
    x = s;
    x.curbe.units = 4;   // not the CS entry size
    CHECK(emit_media_pipeline(Group::I965GM, x, 0, e.w) == MemStatus::BadArgument);
    x = s;
    x.transition.vs = 0;   // no usable 3D state for the transition
    CHECK(emit_media_pipeline(Group::I965GM, x, 0, e.w) == MemStatus::BadArgument);
    x = s;
    x.write_sip = false;
    CHECK(emit_media_pipeline(Group::I965GM, x, 0, e.w) == MemStatus::BadArgument);   // a SIP that would not be written
    x = s;
    x.bases.instruction = 0x1000;   // no instruction base before Ironlake
    CHECK(emit_media_pipeline(Group::I965GM, x, 0, e.w) == MemStatus::BadArgument);
    CHECK(e.w.count() == 0 && e[0] == 0xDEADBEEFu);
    Buffer small(20);
    CHECK(emit_media_pipeline(Group::I965GM, s, 0, small.w) == MemStatus::NoSpace && small.w.count() == 0);
  }
  // State change and return.
  {
    Buffer b(6);
    CHECK(emit_media_state_change(GenIndex::G4x, 0x40, 0x80, b.w) == MemStatus::Ok);
    CHECK(same(b.space.data(), {0x02000000, 0x70000001, 0x41, 0x80}));
    CHECK(emit_return_to_3d(GenIndex::G4x, b.w) == MemStatus::Ok && b[4] == 0x02000000 && b[5] == 0x69040000);
    CHECK(emit_return_to_3d(GenIndex::Gen4, b.w) == MemStatus::NoSpace);
    Buffer c(3);
    CHECK(emit_media_state_change(GenIndex::G4x, 0, 0x80, c.w) == MemStatus::NoSpace && c.w.count() == 0);
    CHECK(emit_media_state_change(GenIndex::G4x, 0, 0, c.w) == MemStatus::BadArgument);
    Buffer d(2);
    CHECK(emit_return_to_3d(GenIndex::Gen4, d.w) == MemStatus::Ok && d[1] == 0x61040000);
  }
}

void test_vld() {
  VldPicture p;
  p.f_code[0][0] = 1;
  p.f_code[0][1] = 2;
  p.f_code[1][0] = 3;
  p.f_code[1][1] = 4;
  p.intra_dc_precision = 2;
  p.top_field_first = p.frame_pred_frame_dct = p.concealment_motion_vectors = true;
  p.q_scale_type = p.intra_vlc_format = p.alternate_scan = true;
  p.picture_coding_type = 2;
  for (uint8_t i = 0; i < 16; ++i) p.remap[i] = i;
  uint32_t out[kVldStateDwords] = {};
  CHECK(build_vld_state(Group::G45, p, ArrayView<uint32_t>(out)) == MemStatus::Ok);
  CHECK(same(out, {0x4321BFC0, 0x400, 0x76543210, 0xFEDCBA98}));
  out[0] = 9;
  CHECK(build_vld_state(Group::I965GM, p, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);   // erratum: no 8..15
  CHECK(build_vld_state(Group::I965G, p, ArrayView<uint32_t>(out)) == MemStatus::Unsupported);
  VldPicture f = p;
  f.picture_structure = 1;
  CHECK(build_vld_state(Group::G45, f, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);   // field: 8..15 do not exist
  for (uint32_t i = 8; i < 16; ++i) f.remap[i] = 0;
  CHECK(build_vld_state(Group::I965GM, f, ArrayView<uint32_t>(out)) == MemStatus::Ok && out[0] == 0x43219FC0 && out[3] == 0);
  VldPicture b = p;
  b.picture_structure = 0;
  CHECK(build_vld_state(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  b = p;
  b.picture_coding_type = 4;
  CHECK(build_vld_state(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  b = p;
  b.f_code[1][1] = 16;
  CHECK(build_vld_state(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);
  b = p;
  b.intra_dc_precision = 4;
  CHECK(build_vld_state(Group::G45, b, ArrayView<uint32_t>(out)) == MemStatus::BadArgument);

  VldSlice s;
  s.slice_offset = 0x1000;
  s.slice_bytes = 100;
  s.macroblock_offset_bits = 37;
  s.horizontal = 3;
  s.vertical = 7;
  s.quantiser_scale_code = 10;
  Buffer w(8);
  CHECK(emit_vld_slice(Group::G45, s, w.w) == MemStatus::Ok);
  CHECK(w.w.count() == 6 && same(w.space.data(), {0x71000004, 0, 96, 0x1004, 0x03077F05, 0x0A000000}));
  Buffer e(16);
  VldSlice x = s;
  x.slice_bytes = 4;   // nothing after the header bits
  CHECK(emit_vld_slice(Group::G45, x, e.w) == MemStatus::BadArgument);
  x.slice_bytes = kMediaVldMaxSliceBytes + 5;
  CHECK(emit_vld_slice(Group::G45, x, e.w) == MemStatus::BadArgument);
  x.slice_bytes = kMediaVldMaxSliceBytes + 4;   // exactly the limit after the skipped bytes
  CHECK(emit_vld_slice(Group::G45, x, e.w) == MemStatus::Ok && e[2] == kMediaVldMaxSliceBytes);
  x = s;
  x.quantiser_scale_code = 0;
  CHECK(emit_vld_slice(Group::G45, x, e.w) == MemStatus::BadArgument);
  x.quantiser_scale_code = 32;
  CHECK(emit_vld_slice(Group::G45, x, e.w) == MemStatus::BadArgument);
  x = s;
  x.horizontal = 128;
  CHECK(emit_vld_slice(Group::G45, x, e.w) == MemStatus::BadArgument);
  x = s;
  x.slice_offset = (1u << 29) - 4;
  CHECK(emit_vld_slice(Group::G45, x, e.w) == MemStatus::BadArgument);
  CHECK(emit_vld_slice(Group::I965G, s, e.w) == MemStatus::Unsupported);
  CHECK(e.w.count() == 6);
  Buffer small(5);
  CHECK(emit_vld_slice(Group::G45, s, small.w) == MemStatus::NoSpace && small.w.count() == 0);
}

void test_bsd_errors() {
  IntelGen4Rig rig(kG45);
  rig.regs.define(kAvcBsdErrorStatus).write_one_to_clear(0xF).reset_value(0xA);
  rig.regs.define(kAvcBsdErrorCount).reset_value(0x1234);
  BsdErrors e;
  CHECK(read_bsd_errors(Group::G45, rig.mmio, &e) == MemStatus::Ok);
  CHECK(e.premature_completion && !e.mv_out_of_range && e.vld && !e.bsd && e.count == 0x234);
  CHECK(rig.regs.peek(kAvcBsdErrorStatus) == 0);
  CHECK(rig.regs.wrote_exactly({{kAvcBsdErrorStatus, 0xA}}));
  CHECK(read_bsd_errors(Group::G45, rig.mmio, &e) == MemStatus::Ok && !e.premature_completion && !e.vld);
  CHECK(rig.regs.wrote_exactly({{kAvcBsdErrorStatus, 0xA}}));   // nothing set: nothing written
  rig.regs.set_dead(true);
  CHECK(read_bsd_errors(Group::G45, rig.mmio, &e) == MemStatus::Dead);
  IntelGen4Rig old(kG965);
  CHECK(read_bsd_errors(Group::I965G, old.mmio, &e) == MemStatus::Unsupported);
  CHECK(old.regs.accesses().empty());
}

void test_bsd_commands() {
  Buffer b(8);
  CHECK(emit_bsd_ind_obj_base(Group::G45, 0x100000, 0x200000, b.w) == MemStatus::Ok);
  CHECK(same(b.space.data(), {0x74040001, 0x100000, 0x200000}));
  CHECK(emit_bsd_ind_obj_base(Group::Ironlake, 0x100000, 0, b.w) == MemStatus::Ok && b[5] == 0);
  CHECK(emit_bsd_ind_obj_base(Group::G45, 0x100000, 0x100000, b.w) == MemStatus::BadArgument);
  CHECK(emit_bsd_ind_obj_base(Group::G45, 0x100800, 0, b.w) == MemStatus::BadArgument);
  CHECK(emit_bsd_ind_obj_base(Group::I965GM, 0x100000, 0, b.w) == MemStatus::Unsupported);
  CHECK(emit_bsd_ind_obj_base(Group::G45, 0x100000, 0, b.w) == MemStatus::NoSpace && b.w.count() == 6);

  // AVC_BSD_IMG_STATE for 1920x1088, CABAC, 8x8 transform.
  AvcPicture p;
  p.width_mb = 120;
  p.height_mb = 68;
  p.chroma_qp_offset = -2;
  p.second_chroma_qp_offset = 3;
  p.cabac = true;
  p.transform_8x8 = true;
  p.direct_8x8 = true;
  Buffer img(8);
  CHECK(emit_avc_bsd_img_state(Group::Ironlake, p, img.w) == MemStatus::Ok);
  CHECK(img.w.count() == 6 && same(img.space.data(), {0x74000004, 0x1FE0, 0x00440078, 0x031E1010, 0x59C, 0x7101000A}));
  AvcPicture x = p;
  x.structure = AvcStructure::BottomField;
  x.field_pic = true;
  x.frame_mbs_only = false;
  Buffer f(8);
  CHECK(emit_avc_bsd_img_state(Group::G45, x, f.w) == MemStatus::Ok && f[3] == 0x031E1310 && f[4] == 0x599);
  Buffer e(8);
  CHECK(emit_avc_bsd_img_state(Group::I965GM, p, e.w) == MemStatus::Unsupported);
  x = p;
  x.width_mb = 0;
  CHECK(emit_avc_bsd_img_state(Group::G45, x, e.w) == MemStatus::BadArgument);
  x.width_mb = 200;
  x.height_mb = 200;   // 40000 macroblocks
  CHECK(emit_avc_bsd_img_state(Group::G45, x, e.w) == MemStatus::BadArgument);
  x = p;
  x.chroma_format = 2;
  CHECK(emit_avc_bsd_img_state(Group::G45, x, e.w) == MemStatus::Unsupported);
  x = p;
  x.mbaff = true;   // MBAFF with frame_mbs_only
  CHECK(emit_avc_bsd_img_state(Group::G45, x, e.w) == MemStatus::BadArgument);
  x.frame_mbs_only = false;
  CHECK(emit_avc_bsd_img_state(Group::G45, x, e.w) == MemStatus::Ok && e[4] == 0x59A);
  x = p;
  x.structure = AvcStructure::TopField;   // without field_pic
  CHECK(emit_avc_bsd_img_state(Group::G45, x, e.w) == MemStatus::BadArgument);
  x = p;
  x.chroma_qp_offset = 13;
  CHECK(emit_avc_bsd_img_state(Group::G45, x, e.w) == MemStatus::BadArgument);
  CHECK(e.w.count() == 6);

  // AVC_BSD_QM_STATE: lists 0 and 6 sent, 1 default.
  AvcScalingLists q;
  q.present = 0x41;
  q.use_default = 0x02;
  for (uint8_t i = 0; i < 16; ++i) q.list4x4[0][i] = static_cast<uint8_t>(i + 1);
  for (uint8_t i = 0; i < 64; ++i) q.list8x8[0][i] = static_cast<uint8_t>(100 + i);
  Buffer qm(64);
  CHECK(emit_avc_bsd_qm_state(Group::G45, q, qm.w) == MemStatus::Ok);
  CHECK(qm.w.count() == 22 && qm[0] == 0x74010014 && qm[1] == 0x241 && qm[2] == 0x04030201 && qm[5] == 0x100F0E0D && qm[6] == 0x67666564 &&
        qm[21] == 0xA3A2A1A0);
  AvcScalingLists all;
  all.present = 0xFF;
  Buffer qa(64);
  CHECK(emit_avc_bsd_qm_state(Group::Ironlake, all, qa.w) == MemStatus::Ok && qa.w.count() == 58 && qa[0] == 0x74010038);
  q.use_default = 0x01;   // list 0 both sent and default
  CHECK(emit_avc_bsd_qm_state(Group::G45, q, qa.w) == MemStatus::BadArgument);
  CHECK(emit_avc_bsd_qm_state(Group::I965G, all, qa.w) == MemStatus::Unsupported);
  Buffer qs(57);
  CHECK(emit_avc_bsd_qm_state(Group::G45, all, qs.w) == MemStatus::NoSpace && qs.w.count() == 0);
}

void test_slice_state() {
  AvcSliceTables t;
  t.ref_present[0] = true;
  for (auto& r : t.ref[0]) r = kAvcRefNonExisting;
  t.ref[0][0] = avc_reference(2, false, false);
  t.ref[0][1] = avc_reference(3, true, false);
  t.weight_present[0] = true;
  t.weights[0][0][0] = {128, 5};
  t.weights[0][0][1] = {64, -1};
  t.weights[0][0][2] = {-128, 0};
  t.weights[0][1][0] = {1, 2};
  AvcWeight128 masks;
  Buffer b(128);
  CHECK(emit_avc_bsd_slice_state(Group::Ironlake, t, &masks, b.w) == MemStatus::Ok);
  CHECK(b.w.count() == 66 && b[0] == 0x74020040 && b[1] == 5 && b[2] == 0xFFFF4302);
  bool rest = true;
  for (uint32_t i = 3; i < 18; ++i) rest &= b[i] == 0xFFFFFFFFu;
  CHECK(rest);
  // Reference 0: Y (128 -> 0, offset 5), Cb (64, -1) in dword 18; Cr (-128, 0) and reference 1's Y (1, 2) in dword 19.
  CHECK(b[18] == 0x40FF0005 && b[19] == 0x01028000 && b[20] == 0);
  CHECK(masks.luma[0] == 1 && masks.chroma[0] == 0 && masks.luma[1] == 0 && masks.chroma[1] == 0);
  Buffer g(128);
  CHECK(emit_avc_bsd_slice_state(Group::G45, t, &masks, g.w) == MemStatus::Unsupported && g.w.count() == 0);   // weight 128 on G4X
  t.weights[0][0][0] = {127, 5};
  CHECK(emit_avc_bsd_slice_state(Group::G45, t, nullptr, g.w) == MemStatus::Ok && g[18] == 0x40FF7F05);
  // Only list 1's references: the command ends after them, list 0 non-existing.
  AvcSliceTables r;
  r.ref_present[1] = true;
  for (auto& v : r.ref[1]) v = 0x21;
  Buffer c(32);
  CHECK(emit_avc_bsd_slice_state(Group::G45, r, nullptr, c.w) == MemStatus::Ok && c.w.count() == 18 && c[0] == 0x74020010 && c[1] == 2 &&
        c[2] == 0xFFFFFFFFu && c[10] == 0x21212121u);
  AvcSliceTables none;
  CHECK(emit_avc_bsd_slice_state(Group::G45, none, nullptr, c.w) == MemStatus::BadArgument);
  AvcSliceTables w = t;
  w.weights[0][4][2] = {129, 0};
  CHECK(emit_avc_bsd_slice_state(Group::Ironlake, w, nullptr, c.w) == MemStatus::BadArgument);
  CHECK(emit_avc_bsd_slice_state(Group::I965G, t, nullptr, c.w) == MemStatus::Unsupported);
  Buffer small(65);
  CHECK(emit_avc_bsd_slice_state(Group::Ironlake, t, &masks, small.w) == MemStatus::NoSpace && small.w.count() == 0);
  // Both lists with weights: 114 dwords.
  AvcSliceTables full = t;
  full.ref_present[1] = full.weight_present[1] = true;
  Buffer fb(114);
  CHECK(emit_avc_bsd_slice_state(Group::Ironlake, full, &masks, fb.w) == MemStatus::Ok && fb.w.count() == 114 && fb[0] == 0x74020070 && fb[1] == 0xF);
}

void test_buf_base_and_object() {
  AvcBuffers a;
  a.bsd_row_store = 0x10000;
  a.mpr_row_store = 0x11000;
  a.it_commands = 0x20000;
  a.it_data = 0x100000;
  a.it_data_offset_lines = 2;
  a.ildb = 0x300000;
  a.direct_mv_read[0] = 0x400000;
  a.direct_mv_read[1] = 0x440000;
  a.direct_mv_top = 0x480000;
  a.direct_mv_bottom = 0x4C0000;
  a.poc[0] = 10;
  a.poc[1] = 11;
  a.poc[2] = -4;
  Buffer b(80);
  CHECK(emit_avc_bsd_buf_base_state(Group::G45, a, b.w) == MemStatus::Ok);
  CHECK(b.w.count() == 74 && same(b.space.data(), {0x74030048, 0x10000, 0x11000, 0x20000, 0x100080, 0x300000, 0x400000, 0x440000, 0}));
  CHECK(b[37] == 0 && b[38] == 0x480000 && b[39] == 0x4C0000 && b[40] == 10 && b[41] == 11 && b[42] == 0xFFFFFFFCu && b[73] == 0);
  Buffer e(80);
  AvcBuffers x = a;
  x.it_data = 0x100040;
  CHECK(emit_avc_bsd_buf_base_state(Group::G45, x, e.w) == MemStatus::BadArgument);
  x = a;
  x.bsd_row_store = 0x10020;
  CHECK(emit_avc_bsd_buf_base_state(Group::G45, x, e.w) == MemStatus::BadArgument);
  x = a;
  x.direct_mv_read[31] = 0x400010;
  CHECK(emit_avc_bsd_buf_base_state(Group::G45, x, e.w) == MemStatus::BadArgument);
  x = a;
  x.it_data_offset_lines = 64;
  CHECK(emit_avc_bsd_buf_base_state(Group::G45, x, e.w) == MemStatus::BadArgument);
  x = a;
  x.mpr_row_store = 0;
  CHECK(emit_avc_bsd_buf_base_state(Group::G45, x, e.w) == MemStatus::BadArgument);
  CHECK(emit_avc_bsd_buf_base_state(Group::I965GM, a, e.w) == MemStatus::Unsupported);
  CHECK(e.w.count() == 0);

  // AVC_BSD_OBJECT: a CAVLC P slice.
  AvcSlice s;
  s.data_bytes = 1000;
  s.data_start = 0x20;
  s.first_mb_bit = 3;
  s.conceal_from_reference = true;
  s.rewind = 2;
  s.conceal_picture = 0x21;
  s.type = AvcSliceType::P;
  s.num_ref_l0 = 2;
  s.luma_log2_denom = 5;
  s.chroma_log2_denom = 4;
  s.weighted_prediction = 1;
  s.deblocking_idc = 1;
  s.qp = 28;
  s.beta_offset_div2 = -2;
  s.alpha_offset_div2 = 3;
  s.vertical = 2;
  s.horizontal = 5;
  s.first_mb = 245;
  CHECK(avc_bsd_object_dwords(Group::G45) == 8 && avc_bsd_object_dwords(Group::Ironlake) == 16);
  Buffer o(32);
  CHECK(emit_avc_bsd_object(Group::G45, s, o.w) == MemStatus::Ok);
  CHECK(o.w.count() == 8 && same(o.space.data(), {0x74080006, 0x3E8, 0x20, 0x82210000, 0x00020405, 0x481C0E03, 0x020500F5, 0x84}));
  AvcSlice il = s;
  il.weight128.luma[0] = 1;
  il.weight128.chroma[1] = 0x80000000u;
  CHECK(emit_avc_bsd_object(Group::Ironlake, il, o.w) == MemStatus::Ok && o.w.count() == 24);
  CHECK(same(o.space.data() + 8, {0x7408000E, 0x3E8, 0x20, 0x82210000, 0x00020405, 0x481C0E03, 0x020500F5, 0x84, 0, 0, 0, 0, 1, 0, 0,
                                  0x80000000}));
  Buffer e2(32);
  CHECK(emit_avc_bsd_object(Group::G45, il, e2.w) == MemStatus::Unsupported);   // the bitmasks are Ironlake's
  AvcSlice y = s;
  y.cabac = true;
  CHECK(emit_avc_bsd_object(Group::G45, y, e2.w) == MemStatus::BadArgument);   // CABAC is byte aligned
  y.first_mb_bit = 0;
  CHECK(emit_avc_bsd_object(Group::G45, y, e2.w) == MemStatus::Ok && e2[7] == 0x87);
  y = s;
  y.type = AvcSliceType::I;
  CHECK(emit_avc_bsd_object(Group::G45, y, e2.w) == MemStatus::BadArgument);   // references in an I slice
  y = s;
  y.num_ref_l1 = 1;
  CHECK(emit_avc_bsd_object(Group::G45, y, e2.w) == MemStatus::BadArgument);   // list 1 in a P slice
  y = s;
  y.weighted_prediction = 2;
  CHECK(emit_avc_bsd_object(Group::G45, y, e2.w) == MemStatus::BadArgument);   // implicit is B only
  y = s;
  y.qp = 52;
  CHECK(emit_avc_bsd_object(Group::G45, y, e2.w) == MemStatus::BadArgument);
  y = s;
  y.beta_offset_div2 = 7;
  CHECK(emit_avc_bsd_object(Group::G45, y, e2.w) == MemStatus::BadArgument);
  y = s;
  y.data_bytes = 0;
  CHECK(emit_avc_bsd_object(Group::G45, y, e2.w) == MemStatus::BadArgument);
  y.data_bytes = 1u << 22;
  CHECK(emit_avc_bsd_object(Group::G45, y, e2.w) == MemStatus::BadArgument);
  y = s;
  y.first_mb = 0x8000;
  CHECK(emit_avc_bsd_object(Group::G45, y, e2.w) == MemStatus::BadArgument);
  y = s;
  y.rewind = 16;
  CHECK(emit_avc_bsd_object(Group::G45, y, e2.w) == MemStatus::BadArgument);
  CHECK(emit_avc_bsd_object(Group::I965G, s, e2.w) == MemStatus::Unsupported);
  CHECK(e2.w.count() == 8);
  Buffer small(15);
  CHECK(emit_avc_bsd_object(Group::Ironlake, s, small.w) == MemStatus::NoSpace && small.w.count() == 0);

  // The phantom slice.
  Buffer ph(40);
  CHECK(emit_avc_phantom_slice(Group::G45, 8160, false, ph.w) == MemStatus::Ok);
  CHECK(ph.w.count() == 8 && same(ph.space.data(), {0x74080006, 0, 0, 0, 0, 0, 8160, 0}));
  CHECK(emit_avc_phantom_slice(Group::Ironlake, 8160, true, ph.w) == MemStatus::Ok && ph.w.count() == 24 && ph[8] == 0x7408000E && ph[14] == 4080 &&
        ph[23] == 0);
  CHECK(emit_avc_phantom_slice(Group::G45, 0, false, ph.w) == MemStatus::BadArgument);
  CHECK(emit_avc_phantom_slice(Group::G45, 1, true, ph.w) == MemStatus::BadArgument);   // half of one macroblock
  CHECK(emit_avc_phantom_slice(Group::I965GM, 10, false, ph.w) == MemStatus::Unsupported);
  CHECK(ph.w.count() == 24);
}

void test_buffers_and_render_pass() {
  AvcBufferSizes s;
  CHECK(avc_buffer_sizes(120, 68, true, false, false, &s) == MemStatus::Ok);
  CHECK(s.bsd_row_store == 11520 && s.mpr_row_store == 7680 && s.it_commands == 522248 && s.it_data == 16711680 && s.ildb == 1044480 &&
        s.direct_mv == 557056);
  CHECK(avc_buffer_sizes(120, 68, false, true, true, &s) == MemStatus::Ok);
  CHECK(s.bsd_row_store == 5760 && s.mpr_row_store == 3840 && s.it_commands == 1044488 && s.it_data == 33423360);
  CHECK(avc_buffer_sizes(1, 1, false, false, false, &s) == MemStatus::Ok && s.bsd_row_store == 64 && s.mpr_row_store == 64);
  CHECK(avc_buffer_sizes(129, 68, false, false, false, &s) == MemStatus::BadArgument);
  CHECK(avc_buffer_sizes(0, 68, false, false, false, &s) == MemStatus::BadArgument);

  std::vector<uint32_t> cmds(2 * 16 * 2 + 2, 0x55u);
  uint32_t first = 99;
  CHECK(finish_avc_it_commands(ArrayView<uint32_t>(cmds.data(), 34), 2, false, &first) == MemStatus::Ok);
  CHECK(first == 0 && cmds[32] == 0x05000000u && cmds[33] == 0 && cmds[31] == 0x55u);
  CHECK(finish_avc_it_commands(ArrayView<uint32_t>(cmds.data(), 66), 2, true, &first) == MemStatus::Ok);
  CHECK(first == 128 && cmds[64] == 0x05000000u && cmds[65] == 0);
  CHECK(finish_avc_it_commands(ArrayView<uint32_t>(cmds.data(), 65), 2, true, &first) == MemStatus::BadArgument);
  CHECK(finish_avc_it_commands(ArrayView<uint32_t>(cmds.data(), 66), 0, false, &first) == MemStatus::BadArgument);

  Buffer j(4);
  CHECK(emit_avc_it_jump(GenIndex::Ironlake, 0x10000, j.w) == MemStatus::Ok);
  CHECK(j.w.count() == 2 && j[0] == 0x18800180u && j[1] == 0x10000);
  CHECK(emit_avc_it_jump(GenIndex::G4x, 0x10020, j.w) == MemStatus::BadArgument);
  CHECK(emit_avc_it_jump(GenIndex::G4x, 0, j.w) == MemStatus::BadArgument);
  CHECK(emit_avc_it_jump(GenIndex::G4x, 0x10040, j.w) == MemStatus::Ok && j.w.count() == 4);
  CHECK(emit_avc_it_jump(GenIndex::G4x, 0x10040, j.w) == MemStatus::NoSpace);
}

// The generated tables against the companion's facts that the encoders rely on.
void test_tables() {
  CHECK(media::kMediaStatePointersHeader == 0x70000001u && media::kMediaObjectHeader == 0x71000000u && media::kMediaObjectExHeader == 0x71010000u);
  CHECK(media::bsd_header(media::kAvcBsdObjectSub, 16) == 0x7408000Eu);
  CHECK(media::kAvcBsdObjectDwords[1] == 8 && media::kAvcBsdObjectDwords[2] == 16 && media::kAvcBsdObjectDwords[0] == 0);
  CHECK(media::AvcBsdBufBaseState::kDirectMvRead.first == 6 && media::AvcBsdBufBaseState::kDirectMvRead.count == 32);
  CHECK(media::AvcBsdBufBaseState::kPocList.first == 40 && media::AvcBsdBufBaseState::kPocList.count == 34);
  CHECK(!field_present(media::VfeState::kExtendedStatePresent, GenIndex::Gen4) && field_present(media::VfeState::kExtendedStatePresent, GenIndex::G4x));
  CHECK(field_present(media::InterfaceDescriptor::kThreadPriority, GenIndex::Ironlake) &&
        !field_present(media::InterfaceDescriptor::kThreadPriority, GenIndex::G4x));
  CHECK(!field_present(media::MediaObjectEx::kUseScoreboard, GenIndex::G4x) && field_present(media::MediaObjectEx::kInterfaceDescriptorSelector, GenIndex::G4x));
  CHECK(!field_present(media::AvcBsdObject::kLumaL0Weight128, GenIndex::G4x) && field_present(media::AvcBsdObject::kAesCounter, GenIndex::G4x));
}

}  // namespace

int main() {
  test_features();
  test_urb();
  test_vfe_state();
  test_vfe_state_ex();
  test_interface_descriptor();
  test_state_pointers();
  test_media_object();
  test_media_object_ex();
  test_pipeline();
  test_vld();
  test_bsd_errors();
  test_bsd_commands();
  test_slice_state();
  test_buf_base_and_object();
  test_buffers_and_render_pass();
  test_tables();
  if (g_failed) {
    printf("IntelGen4MediaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4MediaTest: all passed\n");
  return 0;
}
