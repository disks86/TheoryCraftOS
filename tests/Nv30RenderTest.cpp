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

// The 3D and 2D command layer (Nv30Render, Nv30Surface) against docs/Hardware/Nvidia/NV30NV40.md section 11: every sequence is
// recorded as (subchannel, method, data, incrementing) and compared with the document's words; refused requests must write nothing;
// a sink that fails part-way must stop the sequence with its status.
#include <stdint.h>
#include <string.h>
#include <vector>
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Methods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Render.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Surface.hpp"

using namespace hardware::nv_nv30;
using nv30test::g_failed;

namespace {

struct Header {
  uint32_t subchannel, method;
  bool repeat;
  std::vector<uint32_t> data;
};

// Records every header; after `fail_after` headers it answers `failure` and records nothing more.
class Recorder final : public INv30MethodSink {
 public:
  std::vector<Header> headers;
  int fail_after = -1;
  Nv30Status failure = Nv30Status::Timeout;

  Nv30Status method(uint32_t s, uint32_t m, ArrayView<const uint32_t> d) override { return add(s, m, d, false); }
  Nv30Status method_repeat(uint32_t s, uint32_t m, ArrayView<const uint32_t> d) override { return add(s, m, d, true); }

  // The method writes as the engine sees them: (subchannel, method, value) in order.
  struct Write {
    uint32_t subchannel, method, value;
  };
  std::vector<Write> writes() const {
    std::vector<Write> out;
    for (const Header& h : headers)
      for (size_t i = 0; i < h.data.size(); ++i) out.push_back({h.subchannel, h.repeat ? h.method : h.method + 4 * uint32_t(i), h.data[i]});
    return out;
  }
  // The last value written to (subchannel, method), or ~0 when none.
  uint32_t last(uint32_t s, uint32_t m) const {
    uint32_t v = ~0u;
    for (const Write& w : writes())
      if (w.subchannel == s && w.method == m) v = w.value;
    return v;
  }
  size_t count(uint32_t s, uint32_t m) const {
    size_t n = 0;
    for (const Write& w : writes()) n += w.subchannel == s && w.method == m;
    return n;
  }

 private:
  Nv30Status add(uint32_t s, uint32_t m, ArrayView<const uint32_t> d, bool repeat) {
    if (fail_after >= 0 && headers.size() >= size_t(fail_after)) return failure;
    // What the kernel channel accepts (section 10).
    if (s >= 8 || m > 0x1ffc || (m & 3) != 0 || d.empty() || d.size() > 2047) {
      printf("bad header: sub %u method 0x%x count %zu\n", s, m, size_t(d.size()));
      ++g_failed;
      return Nv30Status::BadArgument;
    }
    Header h{s, m, repeat, {}};
    for (uint32_t v : d) h.data.push_back(v);
    headers.push_back(h);
    return Nv30Status::Ok;
  }
};

uint32_t bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

Nv30RenderFamily family(uint8_t chipset) { return nv30_render_family(nv30test::chip(chipset)); }

// Every method the layer writes to the 3D subchannel must be a known 3D method of the class (named, or one of Mesa's raw methods).
void check_known(const Recorder& r, uint16_t object_class) {
  for (const Recorder::Write& w : r.writes()) {
    if (w.subchannel != kNv30Sub3d || w.method == 0) continue;
    Nv30MethodHit hit;
    if (!nv30_3d_method_find(object_class, w.method, &hit)) {
      printf("class 0x%04x: method 0x%04x unknown\n", object_class, w.method);
      ++g_failed;
    }
  }
}

void families() {
  CHECK(family(0x30).class_3d == 0x0397 && !family(0x30).curie);
  CHECK(family(0x34).class_3d == 0x0697);
  CHECK(family(0x35).class_3d == 0x0497);
  CHECK(family(0x40).class_3d == 0x4097 && family(0x40).curie && family(0x40).index_buffers());
  CHECK(family(0x44).class_3d == 0x4497 && !family(0x44).index_buffers());
  CHECK(!family(0x35).index_buffers());
  CHECK(family(0x30).color_targets() == 2 && family(0x40).color_targets() == 4);
  CHECK(family(0x30).vp_slots() == 256 && family(0x40).vp_slots() == 512);
  CHECK(family(0x30).vp_constants() == 256 && family(0x40).vp_constants() == 468);
}

const Nv30DmaHandles kDma = {0xbeef0201, 0xbeef0202, 0x30, 0xd001, 0xd002, 0xd003};
const Nv30ObjectHandles kObjects = {0x39, 0x62, 0x9e, 0x89, 0x97};

void startup() {
  // Rankine.
  {
    Recorder r;
    CHECK(nv30_3d_startup(r, family(0x31), kDma) == Nv30Status::Ok);
    const Header& slots = r.headers[0];
    CHECK(slots.method == 0x0180 && slots.subchannel == 7 && !slots.repeat && slots.data.size() == 13);
    const uint32_t expect[13] = {0xd001, 0xbeef0201, 0xbeef0202, 0xbeef0201, 0x30, 0xbeef0201, 0xbeef0201,
                                 0xbeef0201, 0xbeef0202, 0xd002, 0xd003, 0x30, 0x30};
    for (int i = 0; i < 13; ++i) CHECK(slots.data[i] == expect[i]);
    CHECK(r.last(7, 0x03b0) == 0x00100000);
    CHECK(r.last(7, 0x1d80) == 3);
    CHECK(r.last(7, 0x1e98) == 0);
    CHECK(r.last(7, 0x17e0) == 0 && r.last(7, 0x17e4) == 0 && r.last(7, 0x17e8) == 0x3f800000);
    for (uint32_t i = 0; i < 16; ++i) CHECK(r.last(7, 0x1f80 + 4 * i) == (i == 8 ? 0x0000ffffu : 0u));
    CHECK(r.last(7, 0x08fc) == 0);   // RC_ENABLE
    CHECK(r.count(7, 0x01b4) == 0);  // no COLOR2 on Rankine
    check_known(r, 0x0397);
  }
  // Curie.
  {
    Recorder r;
    CHECK(nv30_3d_startup(r, family(0x40), kDma) == Nv30Status::Ok);
    CHECK(r.headers[0].data.size() == 13);
    CHECK(r.last(7, 0x01b4) == 0xbeef0201 && r.last(7, 0x01b8) == 0xbeef0201);
    CHECK(r.last(7, 0x1450) == 4);
    CHECK(r.last(7, 0x1ea4) == 0x10 && r.last(7, 0x1ea8) == 0x01000100 && r.last(7, 0x1eac) == 0xff800006);
    CHECK(r.last(7, 0x1fc4) == 0x06144321);
    CHECK(r.last(7, 0x1fc8) == 0xedcba987 && r.last(7, 0x1fcc) == 0x6f);
    CHECK(r.last(7, 0x1fd0) == 0x00171615 && r.last(7, 0x1fd4) == 0x001b1a19);
    CHECK(r.last(7, 0x1ef8) == 0x0020ffff && r.last(7, 0x1d64) == 0x01d300d4);
    CHECK(r.last(7, 0x03b0) == 0x00100000);
    check_known(r, 0x4097);
  }
  // A missing DMA object: nothing written.
  {
    Recorder r;
    Nv30DmaHandles d = kDma;
    d.query = 0;   // a null object in the QUERY slot raises an interrupt
    CHECK(nv30_3d_startup(r, family(0x40), d) == Nv30Status::BadArgument && r.headers.empty());
  }
  // The object set.
  {
    Recorder r;
    CHECK(nv30_bind_object_set(r, kObjects, kDma) == Nv30Status::Ok);
    CHECK(r.last(2, 0) == 0x39 && r.last(3, 0) == 0x62 && r.last(4, 0) == 0x9e && r.last(5, 0) == 0x89 && r.last(7, 0) == 0x97);
    CHECK(r.last(5, 0x02fc) == 1);   // SIFM COLOR_CONVERSION = truncate
    CHECK(r.last(3, 0x0184) == 0xbeef0201 && r.last(3, 0x0188) == 0xbeef0201 && r.last(4, 0x0184) == 0xbeef0201);
    Nv30ObjectHandles o = kObjects;
    o.sifm = 0;
    Recorder bad;
    CHECK(nv30_bind_object_set(bad, o, kDma) == Nv30Status::BadArgument && bad.headers.empty());
  }
}

void render_targets() {
  // Rankine, one A8R8G8B8 target with Z24S8.
  {
    Recorder r;
    Nv30RenderTargets t;
    t.width = 640;
    t.height = 480;
    t.color_count = 1;
    t.color[0] = {0x100000, 2560};
    t.zeta = Nv30ZetaFormat::Z24S8;
    t.depth = {0x300000, 2560};
    Nv30TargetOrigin origin{9, 9};
    CHECK(nv30_set_render_targets(r, family(0x30), t, &origin) == Nv30Status::Ok);
    CHECK(origin.x == 0 && origin.y == 0);
    CHECK(r.headers[0].method == 0x1da4 && r.headers[0].data[0] == 0);
    CHECK(r.last(7, 0x0200) == (640u << 16) && r.last(7, 0x0204) == (480u << 16));
    CHECK(r.last(7, 0x0208) == (0x8u | 0x40u | 0x100u));
    CHECK(r.last(7, 0x020c) == (2560u << 16 | 2560u));   // Rankine: zeta pitch << 16 | colour pitch
    CHECK(r.last(7, 0x0210) == 0x100000 && r.last(7, 0x0214) == 0x300000);
    CHECK(r.last(7, 0x0220) == 1);
    CHECK(r.last(7, 0x02b8) == 0);
    CHECK(r.count(7, 0x022c) == 0);
    check_known(r, 0x0397);
  }
  // Curie, four targets (MRT) with Z16, 4x multisampling.
  {
    Recorder r;
    Nv30RenderTargets t;
    t.width = 256;
    t.height = 256;
    t.format = Nv30ColorFormat::X8R8G8B8;
    t.color_count = 4;
    for (uint32_t i = 0; i < 4; ++i) t.color[i] = {0x200000u * (i + 1), 2048};
    t.zeta = Nv30ZetaFormat::Z16;
    t.depth = {0x40000, 1024};
    t.samples = 4;
    Nv30TargetOrigin origin;
    CHECK(nv30_set_render_targets(r, family(0x43), t, &origin) == Nv30Status::Ok);
    CHECK(r.last(7, 0x0208) == (0x5u | 0x20u | 0x100u | 0x4000u));
    CHECK(r.last(7, 0x020c) == 2048 && r.last(7, 0x022c) == 1024);
    CHECK(r.last(7, 0x0218) == 0x400000 && r.last(7, 0x021c) == 2048);
    CHECK(r.last(7, 0x0280) == 2048 && r.last(7, 0x0284) == 2048 && r.last(7, 0x0288) == 0x600000 && r.last(7, 0x028c) == 0x800000);
    CHECK(r.last(7, 0x0220) == 0x1f);
    check_known(r, 0x4497);
    // 4x needs twice the width per row: 1024 bytes for 256 pixels is too little.
    t.color[0].pitch = 1024;
    Recorder bad;
    CHECK(nv30_set_render_targets(bad, family(0x43), t, &origin) == Nv30Status::BadArgument && bad.headers.empty());
  }
  // Swizzled target: log2 sizes.
  {
    Recorder r;
    Nv30RenderTargets t;
    t.width = 128;
    t.height = 32;
    t.swizzled = true;
    t.color_count = 1;
    t.color[0] = {0x1000, 0};
    Nv30TargetOrigin origin;
    CHECK(nv30_set_render_targets(r, family(0x40), t, &origin) == Nv30Status::Ok);
    CHECK(r.last(7, 0x0208) == (0x8u | 0x40u | 0x200u | 7u << 16 | 5u << 24));
  }
  // The tiny-target workaround: an offset 16 bytes off the grid is 4 pixels of A8R8G8B8.
  {
    Recorder r;
    Nv30RenderTargets t;
    t.width = 2;
    t.height = 2;
    t.color_count = 1;
    t.color[0] = {0x1010, 64};
    Nv30TargetOrigin origin;
    CHECK(nv30_set_render_targets(r, family(0x35), t, &origin) == Nv30Status::Ok);
    CHECK(origin.x == 4 && origin.y == 0);
    CHECK(r.last(7, 0x0210) == 0x1000 && r.last(7, 0x02b8) == 4);
    // 6 bytes is not whole pixels.
    t.color[0].offset = 0x1006;
    Recorder bad;
    CHECK(nv30_set_render_targets(bad, family(0x35), t, &origin) == Nv30Status::BadArgument && bad.headers.empty());
  }
  // Refusals: too many targets on Rankine, 8 samples, a swizzled multisampled target, non-power-of-two swizzled, unaligned zeta,
  // a pitch that is not a multiple of 64, nothing to draw to.
  {
    Nv30RenderTargets base;
    base.width = 64;
    base.height = 64;
    base.color_count = 1;
    base.color[0] = {0, 256};
    Nv30TargetOrigin origin;
    auto refused = [&](Nv30RenderTargets t, uint8_t chipset) {
      Recorder r;
      return nv30_set_render_targets(r, family(chipset), t, &origin) == Nv30Status::BadArgument && r.headers.empty();
    };
    Nv30RenderTargets t = base;
    t.color_count = 3;
    for (auto& c : t.color) c = {0, 256};
    CHECK(refused(t, 0x30));
    t = base;
    t.samples = 8;
    CHECK(refused(t, 0x40));
    t = base;
    t.swizzled = true;
    t.samples = 2;
    CHECK(refused(t, 0x40));
    t = base;
    t.swizzled = true;
    t.width = 48;
    CHECK(refused(t, 0x40));
    t = base;
    t.zeta = Nv30ZetaFormat::Z24S8;
    t.depth = {0x20, 256};
    CHECK(refused(t, 0x40));
    t = base;
    t.color[0].pitch = 260;
    CHECK(refused(t, 0x40));
    t = base;
    t.color_count = 0;
    CHECK(refused(t, 0x40));
    t = base;
    t.width = 4097;
    CHECK(refused(t, 0x40));
    Recorder r;
    CHECK(nv30_set_render_targets(r, family(0x40), base, nullptr) == Nv30Status::BadArgument);
  }
  // Multisample control.
  {
    Recorder r;
    CHECK(nv30_set_multisample(r, true, true, false, 0xffff) == Nv30Status::Ok);
    CHECK(r.last(7, 0x1d7c) == (0xffff0000u | 0x11u));
  }
}

void viewport_and_vertices() {
  {
    Recorder r;
    Nv30Viewport v;
    v.x = 10;
    v.y = 20;
    v.width = 300;
    v.height = 200;
    v.translate[0] = bits(160.0f);
    v.translate[1] = bits(120.0f);
    v.scale[0] = bits(150.0f);
    v.scale[1] = bits(-100.0f);
    v.scale[2] = bits(1.0f);
    CHECK(nv30_set_viewport(r, v) == Nv30Status::Ok);
    CHECK(r.last(7, 0x0a00) == (300u << 16 | 10u) && r.last(7, 0x0a04) == (200u << 16 | 20u));
    CHECK(r.last(7, 0x0a20) == bits(160.0f) && r.last(7, 0x0a24) == bits(120.0f));
    CHECK(r.last(7, 0x0a30) == bits(150.0f) && r.last(7, 0x0a34) == bits(-100.0f) && r.last(7, 0x0a38) == bits(1.0f));
    CHECK(r.last(7, 0x0394) == 0 && r.last(7, 0x0398) == bits(1.0f));
    v.width = 0;
    Recorder bad;
    CHECK(nv30_set_viewport(bad, v) == Nv30Status::BadArgument && bad.headers.empty());
  }
  {
    Recorder r;
    CHECK(nv30_set_scissor(r, 5, 6, 100, 50) == Nv30Status::Ok);
    CHECK(r.last(7, 0x08c0) == (100u << 16 | 5u) && r.last(7, 0x08c4) == (50u << 16 | 6u));
    CHECK(nv30_disable_scissor(r) == Nv30Status::Ok);
    CHECK(r.last(7, 0x08c0) == 0x10000000 && r.last(7, 0x08c4) == 0x10000000);
    CHECK(nv30_set_scissor(r, 4000, 0, 200, 1) == Nv30Status::BadArgument);
    CHECK(nv30_set_clip_planes(r, 0x05) == Nv30Status::Ok);
    CHECK(r.last(7, 0x1478) == (0x2u | 0x200u));
    CHECK(nv30_set_clip_planes(r, 0x40) == Nv30Status::BadArgument);
  }
  {
    Recorder r;
    Nv30VertexAttribute a[3];
    a[0] = {true, 0x1000, false, Nv30VertexType::V32Float, 3, 28};
    a[2] = {true, 0x2000, true, Nv30VertexType::B8G8R8A8Unorm, 4, 28};
    CHECK(nv30_set_vertex_attributes(r, ArrayView<const Nv30VertexAttribute>(a)) == Nv30Status::Ok);
    CHECK(r.headers.size() == 2 && r.headers[0].data.size() == 16 && r.headers[1].data.size() == 16);
    CHECK(r.last(7, 0x1680) == 0x1000 && r.last(7, 0x1684) == 0 && r.last(7, 0x1688) == (0x2000u | 0x80000000u));
    CHECK(r.last(7, 0x1740) == (0x2u | 3u << 4 | 28u << 8));
    CHECK(r.last(7, 0x1744) == 0x2);   // unused: V32_FLOAT, 0 components
    CHECK(r.last(7, 0x1748) == (0x0u | 4u << 4 | 28u << 8));
    CHECK(r.last(7, 0x177c) == 0x2);
    a[2].components = 3;   // B8G8R8A8 needs 4
    Recorder bad;
    CHECK(nv30_set_vertex_attributes(bad, ArrayView<const Nv30VertexAttribute>(a)) == Nv30Status::BadArgument && bad.headers.empty());
    a[2] = {true, 0x10000000, false, Nv30VertexType::V32Float, 1, 4};   // above 28 bits
    CHECK(nv30_set_vertex_attributes(bad, ArrayView<const Nv30VertexAttribute>(a)) == Nv30Status::BadArgument && bad.headers.empty());
  }
  {
    Recorder r;
    const uint32_t one[] = {bits(1.0f)}, two[] = {1, 2}, three[] = {1, 2, 3}, four[] = {1, 2, 3, 4};
    CHECK(nv30_set_constant_attribute(r, 3, ArrayView<const uint32_t>(one)) == Nv30Status::Ok);
    CHECK(nv30_set_constant_attribute(r, 3, ArrayView<const uint32_t>(two)) == Nv30Status::Ok);
    CHECK(nv30_set_constant_attribute(r, 3, ArrayView<const uint32_t>(three)) == Nv30Status::Ok);
    CHECK(nv30_set_constant_attribute(r, 3, ArrayView<const uint32_t>(four)) == Nv30Status::Ok);
    CHECK(r.headers[0].method == 0x1e40 + 12 && r.headers[1].method == 0x1880 + 24 && r.headers[2].method == 0x1500 + 48 &&
          r.headers[3].method == 0x1c00 + 48 && r.headers[3].data.size() == 4);
    CHECK(nv30_set_constant_attribute(r, 16, ArrayView<const uint32_t>(one)) == Nv30Status::BadArgument);
    CHECK(nv30_invalidate_vertex_cache(r) == Nv30Status::Ok && r.last(7, 0x1710) == 0);
  }
}

void draws() {
  // 1000 vertices from 5: four batch words, non-incrementing.
  {
    Recorder r;
    CHECK(nv30_draw_arrays(r, Nv30Primitive::Triangles, 5, 1000) == Nv30Status::Ok);
    CHECK(r.headers.size() == 3);
    CHECK(r.headers[0].method == 0x1808 && r.headers[0].data[0] == 5);
    const Header& b = r.headers[1];
    CHECK(b.method == 0x1814 && b.repeat && b.data.size() == 4);
    CHECK(b.data[0] == (255u << 24 | 5u) && b.data[1] == (255u << 24 | 261u) && b.data[2] == (255u << 24 | 517u) && b.data[3] == (231u << 24 | 773u));
    CHECK(r.headers[2].method == 0x1808 && r.headers[2].data[0] == 0);
  }
  // Many vertices: every header within the method count, the batches cover the range exactly.
  {
    Recorder r;
    const uint32_t n = 300000;
    CHECK(nv30_draw_arrays(r, Nv30Primitive::Points, 0, n) == Nv30Status::Ok);
    uint64_t covered = 0;
    uint32_t next = 0;
    for (const Header& h : r.headers) {
      if (h.method != 0x1814) continue;
      for (uint32_t w : h.data) {
        CHECK((w & 0xffffff) == next);
        next += (w >> 24) + 1;
        covered += (w >> 24) + 1;
      }
    }
    CHECK(covered == n);
  }
  {
    Recorder r;
    CHECK(nv30_draw_arrays(r, Nv30Primitive::Triangles, 0, 0) == Nv30Status::BadArgument);
    CHECK(nv30_draw_arrays(r, static_cast<Nv30Primitive>(11), 0, 3) == Nv30Status::BadArgument);
    CHECK(nv30_draw_arrays(r, Nv30Primitive::Triangles, 0xfffffe, 3) == Nv30Status::BadArgument);
    CHECK(r.headers.empty());
  }
  // Index buffers: only 0x4097.
  {
    Recorder r;
    Nv30IndexBuffer ib{0x4000, true, true};
    CHECK(nv30_draw_indexed(r, family(0x40), Nv30Primitive::TriangleStrip, ib, 0, 10, -2) == Nv30Status::Ok);
    CHECK(r.last(7, 0x173c) == uint32_t(-2));
    CHECK(r.last(7, 0x181c) == 0x4000 && r.last(7, 0x1820) == (0x1u | 0x10u));
    CHECK(r.last(7, 0x1824) == (9u << 24));
    CHECK(r.last(7, 0x1808) == 0);
    check_known(r, 0x4097);
    Recorder no;
    CHECK(nv30_draw_indexed(no, family(0x44), Nv30Primitive::Triangles, ib, 0, 3, 0) == Nv30Status::Unsupported && no.headers.empty());
    CHECK(nv30_draw_indexed(no, family(0x35), Nv30Primitive::Triangles, ib, 0, 3, 0) == Nv30Status::Unsupported && no.headers.empty());
    ib.offset = 0x4001;
    CHECK(nv30_draw_indexed(no, family(0x40), Nv30Primitive::Triangles, ib, 0, 3, 0) == Nv30Status::BadArgument && no.headers.empty());
  }
  // Inline 16-bit indices, odd count: the first through U32, the rest in pairs (first in the low half).
  {
    Recorder r;
    const uint16_t idx[] = {7, 1, 2, 3, 4};
    CHECK(nv30_draw_inline_u16(r, family(0x35), Nv30Primitive::Triangles, ArrayView<const uint16_t>(idx), 0) == Nv30Status::Ok);
    CHECK(r.headers.size() == 4);
    CHECK(r.headers[1].method == 0x1810 && r.headers[1].data[0] == 7);
    CHECK(r.headers[2].method == 0x180c && r.headers[2].repeat && r.headers[2].data.size() == 2);
    CHECK(r.headers[2].data[0] == (2u << 16 | 1u) && r.headers[2].data[1] == (4u << 16 | 3u));
    CHECK(r.count(7, 0x173c) == 0);   // no element base on Rankine
    // A base vertex on Rankine has no method.
    Recorder no;
    CHECK(nv30_draw_inline_u16(no, family(0x35), Nv30Primitive::Triangles, ArrayView<const uint16_t>(idx), 3) == Nv30Status::Unsupported && no.headers.empty());
  }
  // Inline 32-bit indices on Curie with a base.
  {
    Recorder r;
    std::vector<uint32_t> idx(600);
    for (uint32_t i = 0; i < idx.size(); ++i) idx[i] = i * 3;
    CHECK(nv30_draw_inline_u32(r, family(0x4e), Nv30Primitive::Lines, ArrayView<const uint32_t>(idx.data(), idx.size()), 100) == Nv30Status::Ok);
    CHECK(r.last(7, 0x173c) == 100);
    size_t total = 0;
    for (const Header& h : r.headers)
      if (h.method == 0x1810) {
        CHECK(h.repeat);
        for (uint32_t v : h.data) CHECK(v == total++ * 3);
      }
    CHECK(total == 600);
  }
  // Primitive restart (Curie only).
  {
    Recorder r;
    CHECK(nv30_set_primitive_restart(r, family(0x47), true, 0xffff) == Nv30Status::Ok);
    CHECK(r.last(7, 0x1dac) == 1 && r.last(7, 0x1db0) == 0xffff);
    CHECK(nv30_set_primitive_restart(r, family(0x31), true, 0xffff) == Nv30Status::Unsupported);
  }
}

void clears_and_programs() {
  {
    Recorder r;
    CHECK(nv30_clear(r, family(0x31), 0xffffff00, 0xff00ff00, 0xf3) == Nv30Status::Ok);
    CHECK(r.headers.size() == 2);   // Rankine: twice
    for (const Header& h : r.headers) CHECK(h.method == 0x1d8c && h.data.size() == 3 && h.data[0] == 0xffffff00 && h.data[1] == 0xff00ff00 && h.data[2] == 0xf3);
    Recorder c;
    CHECK(nv30_clear(c, family(0x40), 0, 0, 0x10) == Nv30Status::Ok && c.headers.size() == 1);
    CHECK(nv30_clear(c, family(0x40), 0, 0, 0) == Nv30Status::BadArgument);
    CHECK(nv30_clear(c, family(0x40), 0, 0, 0x4) == Nv30Status::BadArgument);
  }
  {
    uint32_t v = 0;
    CHECK(nv30_pack_clear_color(Nv30ColorFormat::A8R8G8B8, 0x11, 0x22, 0x33, 0x44, 0, &v) == Nv30Status::Ok && v == 0x44112233);
    CHECK(nv30_pack_clear_color(Nv30ColorFormat::A8B8G8R8, 0x11, 0x22, 0x33, 0x44, 0, &v) == Nv30Status::Ok && v == 0x44332211);
    CHECK(nv30_pack_clear_color(Nv30ColorFormat::R5G6B5, 0xff, 0x00, 0xff, 0, 0, &v) == Nv30Status::Ok && v == 0xf81f);
    CHECK(nv30_pack_clear_color(Nv30ColorFormat::R32Float, 0, 0, 0, 0, bits(0.5f), &v) == Nv30Status::Ok && v == bits(0.5f));
    CHECK(nv30_pack_clear_color(Nv30ColorFormat::A16B16G16R16Float, 0, 0, 0, 0, 0, &v) == Nv30Status::Unsupported);
    CHECK(nv30_pack_clear_depth(true, 0xffffff, 0x80, &v) == Nv30Status::Ok && v == 0xffffff80);
    CHECK(nv30_pack_clear_depth(false, 0xffff, 0x80, &v) == Nv30Status::Ok && v == 0xffff);
    CHECK(nv30_pack_clear_depth(false, 0x10000, 0, &v) == Nv30Status::BadArgument);
    CHECK(nv30_color_format_bytes(Nv30ColorFormat::A32B32G32R32Float) == 16 && nv30_color_format_code(Nv30ColorFormat::A8B8G8R8) == 0x10);
  }
  // Vertex program upload: 10 instructions from slot 100, one instruction per header with VP_UPLOAD_FROM_ID before each.
  {
    Recorder r;
    std::vector<uint32_t> code(40);
    for (uint32_t i = 0; i < 40; ++i) code[i] = 0x1000 + i;
    CHECK(nv30_upload_vertex_program(r, family(0x30), 100, ArrayView<const uint32_t>(code.data(), code.size())) == Nv30Status::Ok);
    CHECK(r.headers.size() == 20);
    for (uint32_t i = 0; i < 10 && r.headers.size() == 20; ++i) {
      CHECK(r.headers[2 * i].method == 0x1e9c && r.headers[2 * i].data[0] == 100 + i);
      const Header& h = r.headers[2 * i + 1];
      CHECK(h.method == 0x0b80 && !h.repeat && h.data.size() == 4 && h.data[0] == 0x1000 + 4 * i && h.data[3] == 0x1003 + 4 * i);
    }
    check_known(r, 0x0397);
    Recorder bad;
    CHECK(nv30_upload_vertex_program(bad, family(0x30), 250, ArrayView<const uint32_t>(code.data(), code.size())) == Nv30Status::BadArgument);
    CHECK(nv30_upload_vertex_program(bad, family(0x40), 500, ArrayView<const uint32_t>(code.data(), code.size())) == Nv30Status::Ok);
    CHECK(nv30_upload_vertex_program(bad, family(0x40), 0, ArrayView<const uint32_t>(code.data(), 6)) == Nv30Status::BadArgument);
  }
  {
    Recorder r;
    std::vector<uint32_t> c(48, 7);
    CHECK(nv30_upload_vertex_constants(r, family(0x40), 6, ArrayView<const uint32_t>(c.data(), c.size())) == Nv30Status::Ok);
    CHECK(r.headers.size() == 4 && r.headers[0].method == 0x1efc && r.headers[0].data[0] == 6 && r.headers[1].method == 0x1f00 &&
          r.headers[1].data.size() == 32 && r.headers[2].data[0] == 14 && r.headers[3].data.size() == 16);
    CHECK(nv30_upload_vertex_constants(r, family(0x30), 254, ArrayView<const uint32_t>(c.data(), 12)) == Nv30Status::BadArgument);
    CHECK(nv30_upload_vertex_constants(r, family(0x40), 466, ArrayView<const uint32_t>(c.data(), 8)) == Nv30Status::Ok);
  }
  {
    Recorder r;
    CHECK(nv30_bind_vertex_program(r, family(0x40), {12, 0x9, 0x4001}) == Nv30Status::Ok);
    CHECK(r.last(7, 0x1ea0) == 12 && r.last(7, 0x1ff0) == 0x9 && r.last(7, 0x1ff4) == 0x4001);
    Recorder k;
    CHECK(nv30_bind_vertex_program(k, family(0x30), {12, 0x9, 0x4001}) == Nv30Status::Ok);
    CHECK(k.count(7, 0x1ff0) == 0);
    CHECK(nv30_bind_vertex_program(k, family(0x30), {256, 0, 0}) == Nv30Status::BadArgument);
    CHECK(nv30_set_engine(r, nv30_engine_default(family(0x30))) == Nv30Status::Ok && r.last(7, 0x1e94) == 0x13);
    CHECK(nv30_engine_default(family(0x40)) == 0x11);
    CHECK(nv30_set_engine(r, 0x103) == Nv30Status::Ok);
    CHECK(nv30_set_engine(r, 0x20) == Nv30Status::BadArgument);
  }
  {
    Recorder r;
    CHECK(nv30_bind_fragment_program(r, family(0x31), {0x8000, false, 0x0000000f, 0x3}) == Nv30Status::Ok);
    CHECK(r.last(7, 0x08e4) == 0x8001 && r.last(7, 0x1d60) == 0xf && r.last(7, 0x1450) == 0x00010004 && r.last(7, 0x023c) == 0x3);
    Recorder c;
    CHECK(nv30_bind_fragment_program(c, family(0x40), {0x8000, true, 0x02000080, 0}) == Nv30Status::Ok);
    CHECK(c.last(7, 0x08e4) == 0x8002 && c.last(7, 0x1d60) == 0x02000080 && c.last(7, 0x0b40) == 0 && c.count(7, 0x023c) == 0);
    check_known(c, 0x4097);
    CHECK(nv30_bind_fragment_program(c, family(0x40), {0x8002, false, 0, 0}) == Nv30Status::BadArgument);
  }
}

void textures() {
  // Rankine swizzled 256x64 A8R8G8B8 with 3 levels, trilinear, 4x aniso, clamp to edge.
  {
    Nv30TextureDesc d;
    d.width = 256;
    d.height = 64;
    d.levels = 3;
    d.offset = 0x10000;
    d.wrap_s = d.wrap_t = Nv30Wrap::ClampToEdge;
    d.mip_filter = Nv30MipFilter::Linear;
    d.anisotropy = 4;
    d.max_lod = 2 * 256;
    d.border_argb = 0xff102030;
    Nv30TextureWords w;
    CHECK(nv30_texture_words(false, d, &w) == Nv30Status::Ok);
    CHECK(w.offset == 0x10000);
    CHECK(w.format == (0x1u | 0x8u | 0x20u | 0x600u | 0x10000u | 0x80000u | 8u << 20 | 6u << 24));
    CHECK(w.wrap == (3u | 3u << 8 | 1u << 16));
    CHECK(w.enable == (0x40000000u | 0u << 18 | 512u << 6 | 0x20u));
    CHECK(w.swizzle == kNv30SwizzleIdentity);
    CHECK(w.filter == (6u << 16 | 2u << 24));
    CHECK(w.npot_size == (256u << 16 | 64u) && w.border == 0xff102030);
    Recorder r;
    CHECK(nv30_set_texture(r, family(0x31), 2, w) == Nv30Status::Ok);
    CHECK(r.headers.size() == 1 && r.headers[0].method == 0x1a40 && r.headers[0].data.size() == 8);
    check_known(r, 0x0397);
    CHECK(nv30_set_texture(r, family(0x31), 8, w) == Nv30Status::BadArgument);
  }
  // Curie linear (pitch) 100x50 X8R8G8B8, unnormalized: LINEAR and RECT bits, TEX_SIZE1, alpha forced to one, 16x aniso.
  {
    Nv30TextureDesc d;
    d.format = Nv30TexelFormat::X8R8G8B8;
    d.layout = Nv30TextureLayout::Linear;
    d.width = 100;
    d.height = 50;
    d.pitch = 448;
    d.unnormalized = true;
    d.gart = true;
    d.anisotropy = 16;
    d.wrap_s = Nv30Wrap::MirrorClampToEdge;
    d.lod_bias = -256;
    d.signed_mask = 0x8;
    Nv30TextureWords w;
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::Ok);
    CHECK(w.format == (0x2u | 0x8u | 0x20u | 0x500u | 0x8000u | 1u << 16 | 0x2000u | 0x4000u));
    CHECK(w.size1 == (1u << 20 | 448u));
    CHECK(w.enable == (0x80000000u | (15u * 256 + 255) << 7 | 0x70u));
    CHECK(w.swizzle == ((0xaae4u & ~0x300u) | 0x100u));   // W: constant one
    CHECK(w.wrap == (6u | 1u << 8 | 1u << 16));
    CHECK(w.filter == ((uint32_t(-256) & 0x1fffu) | 2u << 16 | 2u << 24 | 0x80000000u));
    Recorder r;
    CHECK(nv30_set_texture(r, family(0x40), 0, w) == Nv30Status::Ok);
    CHECK(r.last(7, 0x1840) == w.size1);
    check_known(r, 0x4097);
    // On Rankine the same texture: RECT code A8R8G8B8_RECT 0x12, pitch in the swizzle word, no Curie modes.
    d.wrap_s = Nv30Wrap::ClampToEdge;
    d.anisotropy = 8;
    CHECK(nv30_texture_words(false, d, &w) == Nv30Status::Ok);
    CHECK(((w.format >> 8) & 0xff) == 0x12 && (w.swizzle >> 16) == 448 && (w.swizzle & 0x300) == 0x100);
    d.unnormalized = false;
    CHECK(nv30_texture_words(false, d, &w) == Nv30Status::BadArgument);
    d.unnormalized = true;
    d.anisotropy = 16;
    CHECK(nv30_texture_words(false, d, &w) == Nv30Status::Unsupported);
    d.anisotropy = 1;
    d.wrap_t = Nv30Wrap::MirrorClamp;
    CHECK(nv30_texture_words(false, d, &w) == Nv30Status::Unsupported);
  }
  // Swizzle sources, depth compare, float filtering, cube shape, DXT.
  {
    Nv30TextureDesc d;
    d.swizzle[0] = Nv30SwizzleSource::Z;
    d.swizzle[1] = Nv30SwizzleSource::Zero;
    d.swizzle[2] = Nv30SwizzleSource::X;
    d.swizzle[3] = Nv30SwizzleSource::One;
    d.format = Nv30TexelFormat::Z24;
    d.compare = true;
    d.compare_func = Nv30CompareFunc::LessEqual;
    Nv30TextureWords w;
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::Ok);
    // stage1: X<-Z(1) at 7:6, Y default Y(2), Z<-X(3), W default W(0); stage0: X picked, Y zero, Z picked, W one.
    CHECK((w.swizzle & 0xff) == (1u << 6 | 2u << 4 | 3u << 2 | 0u));
    CHECK(((w.swizzle >> 8) & 0xff) == (2u << 6 | 0u << 4 | 2u << 2 | 1u));
    CHECK((w.wrap >> 28) == 6);
    CHECK(((w.format >> 8) & 0x1f) == 0x10);
    d = Nv30TextureDesc();
    d.format = Nv30TexelFormat::RGBA32F;
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::BadArgument);   // float32: NEAREST only
    d.min_filter = d.mag_filter = Nv30Filter::Nearest;
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::Ok && ((w.format >> 8) & 0x1f) == 0x1b);
    d = Nv30TextureDesc();
    d.cube = true;
    d.width = 64;
    d.height = 32;
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::BadArgument);
    d.height = 64;
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::Ok && (w.format & 0x4) != 0);
    d = Nv30TextureDesc();
    d.format = Nv30TexelFormat::DXT5;
    CHECK(nv30_texture_words(false, d, &w) == Nv30Status::BadArgument);   // DXT must say Compressed
    d.layout = Nv30TextureLayout::Compressed;
    d.width = 64;
    d.height = 64;
    CHECK(nv30_texture_words(false, d, &w) == Nv30Status::Ok && ((w.format >> 8) & 0xff) == 0x0f);
    d = Nv30TextureDesc();
    d.format = Nv30TexelFormat::HILO16;
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::Unsupported);
    d.format = Nv30TexelFormat::A16L16;
    CHECK(nv30_texture_words(false, d, &w) == Nv30Status::Unsupported);
    d = Nv30TextureDesc();
    d.mip_filter = Nv30MipFilter::Nearest;   // one level only
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::BadArgument);
    d = Nv30TextureDesc();
    d.levels = 2;   // 1x1 has one level
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::BadArgument);
    d = Nv30TextureDesc();
    d.width = 48;   // swizzled needs powers of two
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::BadArgument);
    d = Nv30TextureDesc();
    d.min_lod = 300;
    d.max_lod = 200;
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::BadArgument);
    d = Nv30TextureDesc();
    d.lod_bias = 5000;
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::BadArgument);
    d = Nv30TextureDesc();
    d.anisotropy = 3;
    CHECK(nv30_texture_words(true, d, &w) == Nv30Status::Unsupported);
    // 3D swizzled on Rankine: log2 depth in bits 31:28.
    d = Nv30TextureDesc();
    d.dimensions = 3;
    d.width = 16;
    d.height = 8;
    d.depth = 4;
    CHECK(nv30_texture_words(false, d, &w) == Nv30Status::Ok && (w.format >> 28) == 2 && (w.format & 0xf0) == 0x30);
    d.depth = 1;
    d.dimensions = 2;
    d.height = 1;
    d.dimensions = 1;
    CHECK(nv30_texture_words(false, d, &w) == Nv30Status::Ok && (w.format & 0xf0) == 0x10);
  }
  {
    Recorder r;
    CHECK(nv30_disable_texture(r, 7) == Nv30Status::Ok && r.last(7, 0x1a0c + 0xe0) == 0);
    CHECK(nv30_flush_texture_cache(r, family(0x31)) == Nv30Status::Ok && r.headers.size() == 1);
    CHECK(nv30_flush_texture_cache(r, family(0x40)) == Nv30Status::Ok);
    CHECK(r.headers.size() == 4 && r.headers[1].method == 0x1fd8 && r.headers[1].data[0] == 2 && r.headers[2].data[0] == 1);
    CHECK(r.headers[3].method == 0x1718 && r.headers[3].repeat && r.headers[3].data.size() == 3);
  }
}

void layouts() {
  // The document's formula for 2D: Morton inside squares of the smaller dimension, squares in row order.
  auto formula = [](uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    const uint32_t k = nv30_log2_ceil(w < h ? w : h);
    uint64_t inner = 0;
    for (uint32_t i = 0; i < k; ++i) inner |= uint64_t((x >> i) & 1) << (2 * i) | uint64_t((y >> i) & 1) << (2 * i + 1);
    return inner + ((uint64_t(y >> k) * (w >> k) + (x >> k)) << (2 * k));
  };
  const uint32_t sizes[][2] = {{8, 8}, {16, 4}, {4, 16}, {64, 2}, {1, 32}, {32, 1}};
  for (const auto& s : sizes) {
    std::vector<bool> seen(s[0] * s[1], false);
    for (uint32_t y = 0; y < s[1]; ++y)
      for (uint32_t x = 0; x < s[0]; ++x) {
        const uint64_t i = nv30_swizzle_index(x, y, 0, s[0], s[1], 1);
        CHECK(i == formula(x, y, s[0], s[1]));
        if (i < seen.size()) {
          CHECK(!seen[i]);
          seen[i] = true;
        }
      }
  }
  CHECK(nv30_swizzle_index(1, 0, 0, 4, 4, 1) == 1 && nv30_swizzle_index(0, 1, 0, 4, 4, 1) == 2 && nv30_swizzle_index(3, 3, 0, 4, 4, 1) == 15);
  // 3D: x, y, z bits in that order while each has bits.
  CHECK(nv30_swizzle_index(0, 0, 1, 4, 4, 4) == 4 && nv30_swizzle_index(1, 1, 1, 4, 4, 4) == 7 && nv30_swizzle_index(2, 0, 0, 4, 4, 4) == 8);
  CHECK(nv30_swizzle_index(0, 0, 1, 4, 2, 2) == 4 && nv30_swizzle_index(2, 0, 0, 4, 2, 2) == 8);
  CHECK(nv30_swizzle_index(4, 0, 0, 4, 4, 1) == 0);   // outside

  // Swizzle copy of a 4x2 RGBA8 image from rows of 32 bytes.
  {
    std::vector<uint8_t> src(32 * 2, 0), dst(4 * 2 * 4, 0xee);
    for (uint32_t y = 0; y < 2; ++y)
      for (uint32_t x = 0; x < 4; ++x) src[y * 32 + x * 4] = uint8_t(y * 4 + x + 1);
    CHECK(nv30_swizzle_copy(ByteView(dst.data(), dst.size()), ConstByteView(src.data(), src.size()), 32, 4, 2, 1, 4) == Nv30Status::Ok);
    for (uint32_t y = 0; y < 2; ++y)
      for (uint32_t x = 0; x < 4; ++x) CHECK(dst[nv30_swizzle_index(x, y, 0, 4, 2, 1) * 4] == y * 4 + x + 1);
    CHECK(nv30_swizzle_copy(ByteView(dst.data(), dst.size() - 1), ConstByteView(src.data(), src.size()), 32, 4, 2, 1, 4) == Nv30Status::BadArgument);
    CHECK(nv30_swizzle_copy(ByteView(dst.data(), dst.size()), ConstByteView(src.data(), 32 + 15), 32, 4, 2, 1, 4) == Nv30Status::BadArgument);
    CHECK(nv30_swizzle_copy(ByteView(dst.data(), dst.size()), ConstByteView(src.data(), 32 + 16), 32, 4, 2, 1, 4) == Nv30Status::Ok);
    CHECK(nv30_swizzle_copy(ByteView(dst.data(), dst.size()), ConstByteView(src.data(), src.size()), 32, 3, 2, 1, 4) == Nv30Status::BadArgument);
    CHECK(nv30_swizzle_copy(ByteView(dst.data(), dst.size()), ConstByteView(src.data(), src.size()), 8, 4, 2, 1, 4) == Nv30Status::BadArgument);
    CHECK(nv30_swizzle_copy(ByteView(dst.data(), dst.size()), ConstByteView(src.data(), src.size()), 32, 4, 2, 1, 3) == Nv30Status::BadArgument);
  }

  // Mip levels follow each other without padding.
  {
    Nv30TextureDesc d;
    d.width = 64;
    d.height = 16;
    d.levels = 7;
    Nv30TextureLevels l;
    CHECK(nv30_texture_levels(d, &l) == Nv30Status::Ok);
    const uint64_t expect[7] = {0, 4096, 5120, 5376, 5440, 5456, 5464};
    for (int i = 0; i < 7; ++i) CHECK(l.offset[i] == expect[i]);
    CHECK(l.pitch[1] == 128 && l.rows[1] == 8 && l.pitch[6] == 4 && l.rows[6] == 1);
    CHECK(l.total_bytes == 5468);
  }
  // A swizzled cube map: each face padded to 128 bytes.
  {
    Nv30TextureDesc d;
    d.cube = true;
    d.width = d.height = 4;
    d.levels = 3;
    d.format = Nv30TexelFormat::L8;
    Nv30TextureLevels l;
    CHECK(nv30_texture_levels(d, &l) == Nv30Status::Ok);
    CHECK(l.face_bytes == 128 && l.total_bytes == 768);
  }
  // Linear: the level-0 pitch for every level; DXT: blocks.
  {
    Nv30TextureDesc d;
    d.layout = Nv30TextureLayout::Linear;
    d.width = 100;
    d.height = 10;
    d.pitch = 448;
    d.levels = 2;
    Nv30TextureLevels l;
    CHECK(nv30_texture_levels(d, &l) == Nv30Status::Ok);
    CHECK(l.offset[1] == 4480 && l.pitch[1] == 448 && l.rows[1] == 5 && l.total_bytes == 4480 + 448 * 5);
    d.pitch = 400;   // below 100 * 4
    CHECK(nv30_texture_levels(d, &l) == Nv30Status::BadArgument);
    d = Nv30TextureDesc();
    d.format = Nv30TexelFormat::DXT1;
    d.layout = Nv30TextureLayout::Compressed;
    d.width = 16;
    d.height = 8;
    d.levels = 5;
    CHECK(nv30_texture_levels(d, &l) == Nv30Status::Ok);
    CHECK(l.pitch[0] == 32 && l.rows[0] == 2 && l.offset[1] == 64 && l.pitch[1] == 16 && l.rows[1] == 1 && l.offset[2] == 80);
    CHECK(l.total_bytes == 64 + 16 + 8 + 8 + 8);
  }
}

void queries_and_blits() {
  {
    Recorder r;
    CHECK(nv30_query_reset(r, kNv30ReportOcclusion) == Nv30Status::Ok && r.last(7, 0x17c8) == 1);
    CHECK(nv30_query_enable(r, true) == Nv30Status::Ok && r.last(7, 0x17cc) == 1);
    CHECK(nv30_query_get(r, 1, 0x40) == Nv30Status::Ok && r.last(7, 0x1800) == (1u << 24 | 0x40u));
    CHECK(r.count(7, 0x1804) == 0);
    CHECK(nv30_query_get(r, 3, 0x50) == Nv30Status::Ok && r.last(7, 0x1804) == 1 && r.last(7, 0x1800) == (3u << 24 | 0x50u));
    const size_t before = r.headers.size();
    CHECK(nv30_query_get(r, 1, 0x44) == Nv30Status::BadArgument);
    CHECK(nv30_query_get(r, 6, 0x40) == Nv30Status::BadArgument);
    CHECK(nv30_query_get(r, 1, 0x1000000) == Nv30Status::BadArgument);
    CHECK(nv30_query_reset(r, 0) == Nv30Status::BadArgument);
    CHECK(r.headers.size() == before);
    CHECK(nv30_conditional_render(r, true, 0x40, true) == Nv30Status::Ok);
    CHECK(r.headers[r.headers.size() - 2].method == 0x0110 && r.last(7, 0x1e98) == 0x02000040);
    CHECK(nv30_conditional_render(r, false, 0, false) == Nv30Status::Ok && r.last(7, 0x1e98) == 0x01000000);
    CHECK(nv30_conditional_render(r, true, 0x41, false) == Nv30Status::BadArgument);
    CHECK(nv30_3d_fence(r, 77) == Nv30Status::Ok && r.last(7, 0x1d6c) == 0 && r.last(7, 0x1d70) == 77);
    check_known(r, 0x4097);
  }
  {
    uint8_t report[16] = {0x10, 0, 0, 0, 0x02, 0, 0, 0, 0x2a, 0, 0, 0, 0, 0, 0, 0x01};
    Nv30Report rep;
    CHECK(nv30_read_report(ConstByteView(report, 16), &rep) && rep.timestamp == 0x0000000200000010ull && rep.value == 42 && !rep.done);
    report[15] = 0;
    CHECK(nv30_read_report(ConstByteView(report, 16), &rep) && rep.done);
    CHECK(!nv30_read_report(ConstByteView(report, 15), &rep));
  }
  // SIFM into a 256x256 swizzled texture from a 100x60 linear image, bilinear.
  {
    Recorder r;
    Nv30SifmBlit b;
    b.source_handle = 0xbeef0202;
    b.source_offset = 0x1000;
    b.source_pitch = 448;
    b.source_width = 101;
    b.source_height = 60;
    b.bilinear = true;
    b.dest_offset = 0x40000;
    b.dest_width = b.dest_height = 256;
    b.out_width = 202;
    b.out_height = 120;
    b.out_x = 4;
    b.out_y = 2;
    CHECK(nv30_sifm_blit(r, kObjects, b) == Nv30Status::Ok);
    CHECK(r.last(4, 0x0300) == (0xau | 8u << 16 | 8u << 24) && r.last(4, 0x0304) == 0x40000);
    CHECK(r.last(5, 0x0198) == kObjects.swizzled && r.last(5, 0x0184) == 0xbeef0202);
    CHECK(r.last(5, 0x0300) == 3 && r.last(5, 0x0304) == 3);
    CHECK(r.last(5, 0x0308) == (2u << 16 | 4u) && r.last(5, 0x030c) == (120u << 16 | 202u));
    CHECK(r.last(5, 0x0310) == (2u << 16 | 4u) && r.last(5, 0x0314) == (120u << 16 | 202u));
    CHECK(r.last(5, 0x0318) == uint32_t((101ull << 20) / 202) && r.last(5, 0x031c) == uint32_t((60ull << 20) / 120));
    CHECK(r.last(5, 0x0400) == (60u << 16 | 102u));   // width rounded up to even
    CHECK(r.last(5, 0x0404) == (448u | 0x20000u | 0x1000000u));
    CHECK(r.last(5, 0x0408) == 0x1000 && r.last(5, 0x040c) == 0);
    // Linear destination: the 2D surfaces object.
    Recorder l;
    b.dest_swizzled = false;
    b.dest_pitch = 1024;
    b.bilinear = false;
    b.source_x = 3 << 4;
    b.source_y = 1 << 4;
    CHECK(nv30_sifm_blit(l, kObjects, b) == Nv30Status::Ok);
    CHECK(l.last(3, 0x0300) == 0xa && l.last(3, 0x0304) == (1024u << 16 | 1024u) && l.last(3, 0x030c) == 0x40000);
    CHECK(l.last(5, 0x0198) == kObjects.surface2d && l.count(4, 0x0300) == 0);
    CHECK(l.last(5, 0x0404) == (448u | 0x10000u) && l.last(5, 0x040c) == (1u << 20 | 3u << 4));
    // Refusals.
    auto refused = [&](Nv30SifmBlit x) {
      Recorder z;
      return nv30_sifm_blit(z, kObjects, x) == Nv30Status::BadArgument && z.headers.empty();
    };
    Nv30SifmBlit x = b;
    x.source_width = 1;
    CHECK(refused(x));
    x = b;
    x.source_height = 1025;
    CHECK(refused(x));
    x = b;
    x.dest_offset = 0x40010;
    CHECK(refused(x));
    x = b;
    x.dest_width = 4096;
    CHECK(refused(x));
    x = b;
    x.dest_pitch = 1000;
    CHECK(refused(x));
    x = b;
    x.dest_swizzled = true;
    x.dest_width = 200;
    CHECK(refused(x));
    x = b;
    x.out_x = 900;
    CHECK(refused(x));
    x = b;
    x.source_pitch = 100;
    CHECK(refused(x));
    x = b;
    x.source_handle = 0;
    CHECK(refused(x));
  }
  CHECK(nv30_surface2d_class(false) == 0x0362 && nv30_surface2d_class(true) == 0x3062);
  CHECK(nv30_swizzled_class(false) == 0x039e && nv30_swizzled_class(true) == 0x309e);
  CHECK(nv30_sifm_class(false) == 0x0389 && nv30_sifm_class(true) == 0x3089);
}

// A sink that fails part-way: every sequence stops at the failure and passes its status up.
void failing_sink() {
  for (int after = 0; after < 6; ++after) {
    Recorder r;
    r.fail_after = after;
    r.failure = Nv30Status::Timeout;
    CHECK(nv30_3d_startup(r, family(0x40), kDma) == Nv30Status::Timeout);
    CHECK(r.headers.size() == size_t(after));
    Recorder d;
    d.fail_after = after % 3;
    CHECK(nv30_draw_arrays(d, Nv30Primitive::Triangles, 0, 3) == Nv30Status::Timeout);
    Recorder c;
    c.fail_after = after % 2;
    CHECK(nv30_clear(c, family(0x30), 0, 0, 1) == Nv30Status::Timeout);
  }
  Recorder s;
  s.fail_after = 3;
  s.failure = Nv30Status::NoDevice;
  Nv30SifmBlit b;
  b.source_handle = 1;
  b.source_pitch = 64;
  b.source_width = b.source_height = 16;
  b.dest_width = b.dest_height = 16;
  b.out_width = b.out_height = 16;
  CHECK(nv30_sifm_blit(s, kObjects, b) == Nv30Status::NoDevice && s.headers.size() == 3);
}

}  // namespace

int main() {
  families();
  startup();
  render_targets();
  viewport_and_vertices();
  draws();
  clears_and_programs();
  textures();
  layouts();
  queries_and_blits();
  failing_sink();
  return nv30test::report("Nv30RenderTest");
}
