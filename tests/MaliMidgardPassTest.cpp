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

// Host test: a render pass laid out in GPU memory (MaliMidgardPass; docs/Hardware/Arm/MaliMidgard.md 10.3, 10.6, 11.1 to 11.8). The arena
// is walked as the job manager and the tiler would walk it, from the chain head through each job's Next: the job types, indices and
// dependencies of rules 1 to 7, the write-value job on the polygon list, every Draw pointer resolved inside the arena to the record it must
// name (RSD with the shader pointer and tag, attribute records and buffers with the vertex/instance-ID specials at records 16 and 17,
// varying records and buffers shared between the vertex and tiler jobs, the fragment special records, the position buffer, viewport,
// uniform buffer, push uniforms, textures, samplers), the Primitive section, the framebuffer descriptor's tiler context and the fragment
// job. Passes on v5 (T860, hierarchical) and v4 (T720, flat), with and without draws; and every failure: arguments and an arena too small at
// every size, without a crash or a write outside the arena.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardJobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPass.hpp"

using namespace hardware::mali_midgard;

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    ++g_checks;                                                       \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static constexpr uint32_t kArenaWords = 1u << 18;   // 1 MiB
static constexpr uint64_t kArenaVa = 0x1000'0000;
static uint32_t g_arena[kArenaWords + 64];           // 64 guard words after the arena
static constexpr uint32_t kGuard = 0x5A5A5A5A;

static bool in_arena(uint64_t va, uint64_t bytes) { return va >= kArenaVa && va - kArenaVa + bytes <= uint64_t{kArenaWords} * 4; }
// The CPU view of `words` words at GPU address `va` (empty when outside the arena).
static ConstWords at(uint64_t va, uint32_t words) {
  if (!in_arena(va, uint64_t{words} * 4) || (va & 3) != 0) return ConstWords();
  return ConstWords(g_arena + (va - kArenaVa) / 4, words);
}
static uint64_t field(ConstWords w, desc::DescriptorField f) {
  uint64_t v = 0;
  if (!unpack(w, f, &v)) return ~uint64_t{0};
  return v;
}
// The pointer of a varying/attribute buffer record (low 6 bits are the type or special).
static uint64_t buffer_pointer(ConstWords record) { return field(record, desc::AttributeBuffer::kPointer) << 6; }

static rsd::ShaderState vertex_shader(uint32_t attributes, uint32_t uniforms) {
  rsd::ShaderState s;
  s.stage = rsd::Stage::kVertex;
  s.code = 0x0200'0000;
  s.first_tag = 9;
  s.work_registers = 6;
  s.uniform_count = static_cast<uint8_t>(uniforms);
  s.attributes = static_cast<uint16_t>(attributes);
  s.varyings = 4;
  return s;
}
static rsd::ShaderState fragment_shader() {
  rsd::ShaderState s;
  s.stage = rsd::Stage::kFragment;
  s.code = 0x0300'0000;
  s.first_tag = 4;
  s.work_registers = 4;
  s.uniform_buffers = 1;
  s.samplers = 1;
  s.textures = 1;
  s.varyings = 4;
  return s;
}

static framebuffer::Pass pass_of(uint8_t arch, uint32_t width, uint32_t height) {
  framebuffer::Pass p;
  p.width = width;
  p.height = height;
  framebuffer::ColorTarget& c = p.color[0];
  c.present = true;
  c.internal_format = desc::enums::ColorBufferInternalFormat::kR8g8b8a8;
  c.writeback_format = arch == 5 ? desc::enums::v5::ColorFormat::kR8g8b8a8 : desc::enums::v4::ColorFormat::kR8g8b8a8;
  c.swizzle = 0x688;
  c.base = 0x4000'0000;
  c.row_stride = width * 4;
  c.clear = true;
  return p;
}

static const uint32_t kVertexPush[8] = {0x3F800000, 0xBF800000, 0x3F000000, 0, 0x3F800000, 0x3F800000, 0x3F000000, 0};
static const uint64_t kTextures[1] = {0x0500'0040};
static uint32_t g_sampler[texture::kSamplerWords] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};

static pass::DrawCall triangle(uint8_t arch) {
  pass::DrawCall d;
  d.vertex.shader = vertex_shader(2, 2);
  d.vertex.push = ConstWords(kVertexPush, 8);
  d.fragment.shader = fragment_shader();
  d.fragment.constant_buffer = 0x0600'0000;
  d.fragment.constant_rows = 3;
  d.fragment.textures = ArrayView<const uint64_t>(kTextures, 1);
  d.fragment.samplers = ConstWords(g_sampler, texture::kSamplerWords);
  d.fragment_state.target_count = 1;
  d.fragment_state.targets[0].present = true;
  d.fragment_state.targets[0].blend = blend::translate_target(blend::TargetState{}, blend::TargetFormat{});
  d.attribute_count = 2;
  d.attributes[0] = {0, 0x000BC688u, 0};   // (any 22-bit format word)
  d.attributes[1] = {0, 0x000BC688u, 16};
  d.buffer_count = 1;
  d.buffers[0].address = 0x0700'0010;     // not 64-byte aligned: the remainder moves into the offsets
  d.buffers[0].stride = 32;
  d.buffers[0].size = 96;
  d.linked_varyings = 1;
  d.vertex_count = 3;
  d.viewport.scissor_max_x = 639;
  d.viewport.scissor_max_y = 479;
  (void)arch;
  return d;
}

struct Walk {
  uint64_t va[16] = {};
  uint32_t type[16] = {}, index[16] = {}, dep1[16] = {}, dep2[16] = {};
  uint32_t count = 0;
};
static Walk walk(uint64_t head) {
  Walk w;
  uint64_t va = head;
  while (va != 0 && w.count < 16) {
    const ConstWords h = at(va, jobs::kHeaderWords);
    if (h.size() == 0) break;
    jobs::JobHeader header;
    if (!jobs::decode_header(h, &header)) break;
    w.va[w.count] = va;
    w.type[w.count] = header.type;
    w.index[w.count] = header.index;
    w.dep1[w.count] = header.dependency1;
    w.dep2[w.count] = header.dependency2;
    ++w.count;
    va = header.next;
  }
  return w;
}

static void test_v5_pass() {
  namespace D = desc::v5::Draw;
  namespace JT = desc::enums::JobType;
  memset(g_arena, 0xCC, sizeof(g_arena));
  for (uint32_t i = 0; i < 64; ++i) g_arena[kArenaWords + i] = kGuard;
  pass::Arena arena(Words(g_arena, kArenaWords), kArenaVa);
  static pass::PassBuilder builder(5, true, 4096, 4096);

  pass::DrawCall draws[2] = {triangle(5), triangle(5)};
  // The second draw: indexed (16-bit), instanced three times, vertices 10 .. 25, base vertex 10, a per-instance buffer.
  pass::DrawCall& b = draws[1];
  b.index_type = desc::enums::IndexType::kUint16;
  b.indices = 0x0800'0000;
  b.index_count = 36;
  b.index_bias = 10;
  b.vertex_start = 10;
  b.vertex_count = 16;
  b.instance_count = 3;
  b.buffer_count = 2;
  b.buffers[1].address = 0x0900'0000;
  b.buffers[1].stride = 16;
  b.buffers[1].size = 48;
  b.buffers[1].rate = attributes::Rate::kPerInstance;
  b.buffers[1].divisor = 1;
  b.attributes[1] = {1, 0x000BC688u, 0};
  b.vertex.shader.attributes = 18;   // reads gl_VertexID and gl_InstanceID too
  b.point_size = true;
  b.draw_mode = desc::enums::DrawMode::kPoints;

  pass::Built built;
  const uint64_t heap = 0x2000'0000;
  CHECK(builder.build(arena, pass_of(5, 640, 480), ArrayView<const pass::DrawCall>(draws, 2), heap, heap + (128ull << 20), &built) ==
        pass::Status::kOk);
  for (uint32_t i = 0; i < 64; ++i) CHECK(g_arena[kArenaWords + i] == kGuard);
  CHECK(built.draws == 2 && built.vertex_tiler_head != 0 && built.fragment_head != 0);
  CHECK((built.framebuffer & 1) == 1 && in_arena(built.framebuffer & ~uint64_t{63}, 128));

  // The chain: write value (index 2) -> vertex 1 -> tiler 3 -> vertex 4 -> tiler 5.
  const Walk w = walk(built.vertex_tiler_head);
  CHECK(w.count == 5);
  CHECK(w.type[0] == JT::kWriteValue && w.index[0] == 2 && w.dep1[0] == 0 && w.dep2[0] == 0);
  CHECK(w.type[1] == JT::kVertex && w.index[1] == 1 && w.dep1[1] == 0);
  CHECK(w.type[2] == JT::kTiler && w.index[2] == 3 && w.dep1[2] == 1 && w.dep2[2] == 2);
  CHECK(w.type[3] == JT::kVertex && w.index[3] == 4);
  CHECK(w.type[4] == JT::kTiler && w.index[4] == 5 && w.dep1[4] == 4 && w.dep2[4] == 3);
  // The write-value job zeroes the start of the polygon list.
  const ConstWords wv = at(w.va[0], jobs::kWriteValueJobWords);
  CHECK(field(wv.subview(8), desc::WriteValueJobPayload::kAddress) == built.polygon_list &&
        field(wv.subview(8), desc::WriteValueJobPayload::kType) == desc::enums::WriteValueType::kZero);

  for (uint32_t d = 0; d < 2; ++d) {
    const pass::DrawCall& call = draws[d];
    const ConstWords vjob = at(w.va[1 + 2 * d], draw::kComputeJobWordsV5);
    const ConstWords tjob = at(w.va[2 + 2 * d], draw::kTilerJobWords);
    CHECK(vjob.size() != 0 && tjob.size() != 0);
    const ConstWords vd = vjob.subview(16, draw::kDrawWords);
    const ConstWords td = tjob.subview(16, draw::kDrawWords);
    CHECK(field(vd, D::kFbd) == built.framebuffer && field(td, D::kFbd) == built.framebuffer);
    CHECK(field(vd, D::kOffsetStart) == call.vertex_start && field(td, D::kOffsetStart) == call.vertex_start);

    // RSDs: shader pointer with the tag; the fragment RSD is followed by its Blend.
    const ConstWords vr = at(field(vd, D::kState), rsd::kWords);
    const ConstWords fr = at(field(td, D::kState), rsd::kWords + rsd::kBlendWords);
    CHECK(vr.size() != 0 && vr[0] == 0x0200'0009 && ((vr[4] >> 21) & 0x1F) == 2);
    CHECK(fr.size() != 0 && fr[0] == 0x0300'0004 && (fr[16] & (1u << 9)) != 0 && fr[18] == call.fragment_state.targets[0].blend.equation);

    // Vertex inputs: the buffer record of the unaligned buffer starts 16 bytes lower, the attribute offsets move up by 16.
    const ConstWords ab = at(field(vd, D::kAttributeBuffers), 4 * 6);
    const ConstWords ar = at(field(vd, D::kAttributes), 2 * call.vertex.shader.attributes);
    CHECK(ab.size() != 0 && ar.size() != 0);
    CHECK(buffer_pointer(ab.subview(0, 4)) == 0x0700'0000);
    CHECK(field(ar.subview(0, 2), desc::Attribute::kOffset) == 16 && field(ar.subview(2, 2), desc::Attribute::kOffset) == (d == 0 ? 32u : 0u));
    if (d == 1) {
      // The per-instance buffer after the first (at an even index), then the vertex-ID and instance-ID records; records 16 and 17 name them.
      const uint64_t vid = field(ar.subview(2 * pass::kVertexIdRecord, 2), desc::Attribute::kBufferIndex);
      const uint64_t iid = field(ar.subview(2 * pass::kInstanceIdRecord, 2), desc::Attribute::kBufferIndex);
      CHECK(field(ar.subview(2, 2), desc::Attribute::kBufferIndex) == 2);
      CHECK(vid >= 3 && iid == vid + 1);
      CHECK(field(ab.subview(vid * 4, 4), desc::AttributeBuffer::kSpecial) == desc::enums::AttributeSpecial::kVertexId);
      CHECK(field(ab.subview(iid * 4, 4), desc::AttributeBuffer::kSpecial) == desc::enums::AttributeSpecial::kInstanceId);
      // Instanced: the padded count in Instance Size.
      const uint32_t padded = draw::padded_vertex_count(16);
      CHECK(field(vd, D::kInstanceSize) == draw::encode_padded(padded).value() && field(td, D::kInstanceSize) == draw::encode_padded(padded).value());
    }

    // Varyings: the vertex job's buffers 0 (position) and 3 (the linked varying) are the tiler job's position and buffer 3.
    const ConstWords vvb = at(field(vd, D::kVaryingBuffers), 4 * 4);
    const ConstWords fvb = at(field(td, D::kVaryingBuffers), 4 * 4);
    const ConstWords vvr = at(field(vd, D::kVaryings), 2 * 4);
    const ConstWords fvr = at(field(td, D::kVaryings), 2 * 4);
    CHECK(vvb.size() != 0 && fvb.size() != 0 && vvr.size() != 0 && fvr.size() != 0);
    const uint64_t position = buffer_pointer(vvb.subview(0, 4));
    CHECK(position == field(td, D::kPosition) && in_arena(position, 16));
    const uint32_t vertices = d == 0 ? 3 : draw::padded_vertex_count(16) * 3;
    CHECK(field(vvb.subview(0, 4), desc::AttributeBuffer::kStride) == 16 && field(vvb.subview(0, 4), desc::AttributeBuffer::kSize) == vertices * 16u);
    CHECK(buffer_pointer(vvb.subview(12, 4)) == buffer_pointer(fvb.subview(12, 4)) && in_arena(buffer_pointer(vvb.subview(12, 4)), vertices * 16u));
    CHECK(field(fvb.subview(0, 4), desc::AttributeBuffer::kSpecial) == desc::enums::AttributeSpecial::kFragCoord);
    CHECK(field(fvb.subview(4, 4), desc::AttributeBuffer::kSpecial) == desc::enums::AttributeSpecial::kPointCoordMinY);
    CHECK(field(fvb.subview(8, 4), desc::AttributeBuffer::kSpecial) == desc::enums::AttributeSpecial::kFrontFacing);
    CHECK(field(vvr.subview(6, 2), desc::Attribute::kBufferIndex) == 3 && field(fvr.subview(6, 2), desc::Attribute::kBufferIndex) == 3);
    CHECK(field(fvr.subview(4, 2), desc::Attribute::kBufferIndex) == 2);
    // The point size (draw 1): buffer 1 of fp16 and the Primitive Size section's array.
    const ConstWords primitive = tjob.subview(10, 6);
    if (d == 1) {
      const uint64_t sizes = buffer_pointer(vvb.subview(4, 4));
      CHECK(in_arena(sizes, vertices * 2u) && field(vvb.subview(4, 4), desc::AttributeBuffer::kStride) == 2);
      CHECK((uint64_t{tjob[46]} | uint64_t{tjob[47]} << 32) == sizes);
      CHECK(field(primitive, desc::Primitive::kIndexType) == desc::enums::IndexType::kUint16 && field(primitive, desc::Primitive::kIndices) == 0x0800'0000);
      CHECK(field(primitive, desc::Primitive::kIndexCount) == 35 && field(primitive, desc::Primitive::kBaseVertexOffset) == 0);
      CHECK(field(primitive, desc::Primitive::kDrawMode) == desc::enums::DrawMode::kPoints);
    } else {
      CHECK(tjob[46] == 0x3F800000 && field(primitive, desc::Primitive::kIndexCount) == 2 && field(primitive, desc::Primitive::kIndexType) == 0);
    }

    // Uniforms, textures, samplers, viewport.
    const ConstWords push = at(field(vd, D::kPushUniforms), 8);
    CHECK(push.size() != 0 && memcmp(push.data(), kVertexPush, sizeof(kVertexPush)) == 0);
    const ConstWords ubo = at(field(td, D::kUniformBuffers), 2);
    CHECK(ubo.size() != 0 && field(ubo, desc::UniformBuffer::kEntries) == 2 && (field(ubo, desc::UniformBuffer::kPointer) << 4) == 0x0600'0000);
    const ConstWords tex = at(field(td, D::kTextures), 2);
    CHECK(tex.size() != 0 && tex[0] == 0x0500'0040 && tex[1] == 0);
    const ConstWords smp = at(field(td, D::kSamplers), texture::kSamplerWords);
    CHECK(smp.size() != 0 && memcmp(smp.data(), g_sampler, sizeof(g_sampler)) == 0);
    CHECK(field(vd, D::kTextures) == 0 && field(vd, D::kUniformBuffers) == 0 && field(td, D::kPushUniforms) == 0);
    const ConstWords vp = at(field(td, D::kViewport), 8);
    CHECK(vp.size() != 0 && vp[0] == 0xFF800000 && vp[3] == 0x7F800000 && vp[5] == 0x3F800000 && vp[7] == (479u << 16 | 639u));
    CHECK(field(vd, D::kViewport) == 0 && field(vd, D::kPosition) == 0);
  }

  // The framebuffer descriptor's tiler context (byte 56 on v5) and the fragment job (whole frame: tiles 0..39 x 0..29).
  const ConstWords fbd = at(built.framebuffer & ~uint64_t{63}, 32);
  const ConstWords ctx = fbd.subview(14, 10);
  CHECK(field(ctx, desc::TilerContext::kPolygonList) == built.polygon_list && field(ctx, desc::TilerContext::kHeapStart) == heap &&
        field(ctx, desc::TilerContext::kHeapEnd) == heap + (128ull << 20));
  CHECK(field(ctx, desc::TilerContext::kHierarchyMask) == built.tiler.hierarchy_mask && !built.tiler.disabled);
  const Walk f = walk(built.fragment_head);
  CHECK(f.count == 1 && f.type[0] == JT::kFragment && f.index[0] == 1);
  const ConstWords fj = at(built.fragment_head, jobs::kFragmentJobWordsV5);
  CHECK(fj[8] == 0 && fj[9] == (29u << 16 | 39u) && field(fj.subview(8), desc::v5::FragmentJobPayload::kFramebuffer) == built.framebuffer);
  CHECK(built.fragment_job.size() == jobs::kFragmentJobWordsV5 && built.fragment_job.data() == fj.data());
}

static void test_v4_and_empty() {
  namespace JT = desc::enums::JobType;
  memset(g_arena, 0xCC, sizeof(g_arena));
  static pass::PassBuilder flat(4, false, 4096, 4096);
  static pass::PassBuilder hier(4, true, 4096, 4096);
  // v4 (T720, flat tiling): one draw; the SFBD's tiler context at byte 192.
  {
    pass::Arena arena(Words(g_arena, kArenaWords), kArenaVa);
    const pass::DrawCall d = triangle(4);
    pass::Built built;
    CHECK(flat.build(arena, pass_of(4, 320, 240), ArrayView<const pass::DrawCall>(&d, 1), 0x2000'0000, 0x2800'0000, &built) == pass::Status::kOk);
    CHECK((built.framebuffer & 63) == 0);
    const Walk w = walk(built.vertex_tiler_head);
    CHECK(w.count == 3 && w.type[0] == JT::kWriteValue && w.type[1] == JT::kVertex && w.type[2] == JT::kTiler);
    const ConstWords sfbd = at(built.framebuffer, framebuffer::kSfbdWords);
    CHECK(field(sfbd.subview(48, 10), desc::TilerContext::kPolygonList) == built.polygon_list);
    const ConstWords fj = at(built.fragment_head, jobs::kFragmentJobWordsV4);
    CHECK(fj[9] == (14u << 16 | 19u) && field(fj.subview(8), desc::v4::FragmentJobPayload::kFramebuffer) == built.framebuffer);
    // v4 vertex job: 48 words (192 bytes); the tiler's Draw names the SFBD itself.
    CHECK(field(at(w.va[2], 48).subview(16, 30), desc::v4::Draw::kFbd) == built.framebuffer);
  }
  // A pass without draws: no vertex/tiler chain, tiler disabled; flat parts get 0xA0000000 at byte 512 of the list, hierarchical ones zeros.
  {
    pass::Arena arena(Words(g_arena, kArenaWords), kArenaVa);
    pass::Built built;
    CHECK(flat.build(arena, pass_of(4, 64, 64), ArrayView<const pass::DrawCall>(), 0, 0, &built) == pass::Status::kOk);
    CHECK(built.vertex_tiler_head == 0 && built.tiler.disabled && built.fragment_head != 0);
    const ConstWords list = at(built.polygon_list, tiler::kDisabledAllocationBytes / 4);
    CHECK(list.size() != 0 && list[128] == tiler::kFlatEmptyListWord && list[0] == 0 && list[127] == 0);
    const ConstWords ctx = at(built.framebuffer, framebuffer::kSfbdWords).subview(48, 10);
    CHECK(field(ctx, desc::TilerContext::kHeapStart) == built.polygon_list && field(ctx, desc::TilerContext::kHeapEnd) == built.polygon_list);
    CHECK(field(ctx, desc::TilerContext::kHierarchyMask) == tiler::kFlatDisabled);
  }
  {
    pass::Arena arena(Words(g_arena, kArenaWords), kArenaVa);
    pass::Built built;
    CHECK(hier.build(arena, pass_of(4, 64, 64), ArrayView<const pass::DrawCall>(), 0, 0, &built) == pass::Status::kOk);
    const ConstWords list = at(built.polygon_list, tiler::kDisabledAllocationBytes / 4);
    bool zero = list.size() != 0;
    for (uint32_t x : list) zero &= x == 0;
    CHECK(zero);
    CHECK(field(at(built.framebuffer, framebuffer::kSfbdWords).subview(48, 10), desc::TilerContext::kHierarchyMask) == tiler::kHierarchyDisabled);
  }
}

static void test_arena() {
  uint32_t w[64];
  pass::Arena a(Words(w, 64), 0x1000'0004);
  Words v;
  uint64_t va = 0;
  CHECK(a.take(4, 4, &v, &va) && va == 0x1000'0004 && v.size() == 1);
  CHECK(a.take(8, 64, &v, &va) && va == 0x1000'0040 && v.size() == 2 && a.used_bytes() == 0x48 - 4);
  CHECK(!a.take(4, 3, &v, &va) && !a.take(4, 8192, &v, &va) && !a.take(0, 4, &v, &va));
  CHECK(!a.take(1024, 4, &v, &va));   // more than is left
  pass::Arena null_arena(Words(w, 64), 0);
  CHECK(!null_arena.take(4, 4, &v, &va));
  CHECK(pass::status_name(pass::Status::kArenaFull)[0] != 0);
}

static void test_failures() {
  static pass::PassBuilder builder(5, true, 4096, 4096);
  pass::Built built;
  const pass::DrawCall good = triangle(5);
  auto run = [&](const pass::DrawCall& d, uint32_t words = kArenaWords) {
    pass::Arena arena(Words(g_arena, words), kArenaVa);
    return builder.build(arena, pass_of(5, 640, 480), ArrayView<const pass::DrawCall>(&d, 1), 0x2000'0000, 0x2800'0000, &built);
  };
  CHECK(run(good) == pass::Status::kOk);
  // Every arena size below what the pass needs fails with kArenaFull, and nothing is written past the arena.
  pass::Arena measure(Words(g_arena, kArenaWords), kArenaVa);
  CHECK(builder.build(measure, pass_of(5, 640, 480), ArrayView<const pass::DrawCall>(&good, 1), 0x2000'0000, 0x2800'0000, &built) ==
        pass::Status::kOk);
  const uint32_t needed = static_cast<uint32_t>(measure.used_bytes() / 4);
  bool all_full = true;
  for (uint32_t words = 0; words < needed; words += 7) {
    for (uint32_t i = 0; i < 64; ++i) g_arena[words + i] = kGuard;
    all_full &= run(good, words) == pass::Status::kArenaFull;
    for (uint32_t i = 0; i < 64; ++i) all_full &= g_arena[words + i] == kGuard;
  }
  CHECK(all_full);
  CHECK(run(good, needed) == pass::Status::kOk);

  pass::DrawCall d = good;
  d.vertex_count = 0;
  CHECK(run(d) == pass::Status::kBadArgument);
  d = good;
  d.attributes[1].buffer_index = 1;   // only one buffer
  CHECK(run(d) == pass::Status::kBadArgument);
  d = good;
  d.vertex.push = ConstWords(kVertexPush, 4);   // two rows declared
  CHECK(run(d) == pass::Status::kBadArgument);
  d = good;
  static const uint64_t misaligned[1] = {0x0500'0020};
  d.fragment.textures = ArrayView<const uint64_t>(misaligned, 1);
  CHECK(run(d) == pass::Status::kBadArgument);
  d = good;
  d.fragment.textures = ArrayView<const uint64_t>();
  CHECK(run(d) == pass::Status::kBadArgument);
  d = good;
  d.fragment.constant_buffer = 0x0600'0008;
  CHECK(run(d) == pass::Status::kBadArgument);
  d = good;
  d.fragment.constant_rows = 0;
  CHECK(run(d) == pass::Status::kBadArgument);
  d = good;
  d.vertex.shader.stage = rsd::Stage::kFragment;
  CHECK(run(d) == pass::Status::kBadArgument);
  d = good;
  d.index_type = desc::enums::IndexType::kUint32;   // no index buffer
  CHECK(run(d) == pass::Status::kBadArgument);
  d = good;
  d.linked_varyings = 36;
  CHECK(run(d) == pass::Status::kBadArgument);
  d = good;
  d.viewport.scissor_min_x = 700;
  CHECK(run(d) == pass::Status::kBadArgument);
  d = good;
  d.fragment_state.targets[0].blend.needs_shader = true;   // no blend shader given: the RSD encoder refuses
  CHECK(run(d) == pass::Status::kRefused);
  d = good;
  d.draw_mode = 0xFF;   // not a draw mode
  CHECK(run(d) != pass::Status::kOk);
  // Draws without a heap; a frame too large; too many draws; another architecture.
  {
    pass::Arena arena(Words(g_arena, kArenaWords), kArenaVa);
    CHECK(builder.build(arena, pass_of(5, 640, 480), ArrayView<const pass::DrawCall>(&good, 1), 0, 0, &built) == pass::Status::kBadArgument);
    CHECK(builder.build(arena, pass_of(5, 70000, 480), ArrayView<const pass::DrawCall>(&good, 1), 0x2000'0000, 0x2800'0000, &built) ==
          pass::Status::kBadArgument);
    static pass::DrawCall many[pass::kMaxDraws + 1];
    CHECK(builder.build(arena, pass_of(5, 640, 480), ArrayView<const pass::DrawCall>(many, pass::kMaxDraws + 1), 0x2000'0000, 0x2800'0000,
                        &built) == pass::Status::kBadArgument);
    static pass::PassBuilder v6(6, true, 4096, 4096);
    CHECK(v6.build(arena, pass_of(5, 640, 480), ArrayView<const pass::DrawCall>(), 0, 0, &built) == pass::Status::kBadArgument);
  }
}

int main() {
  test_arena();
  test_v5_pass();
  test_v4_and_empty();
  test_failures();
  if (g_failed != 0) {
    printf("MaliMidgardPassTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardPassTest: all passed (%d checks)\n", g_checks);
  return 0;
}
