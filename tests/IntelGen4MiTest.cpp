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

// The flush commands and the request of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md 10.2, 10.4, 10.5): MI_FLUSH flags per
// generation, PIPE_CONTROL encoding and every rule of 10.2, the invalidating flush and breadcrumb dword by dword, the whole request on
// the render and video rings, the Ironlake context switch brackets and the forced restore, and NoSpace at every writer size.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mi.hpp"

using namespace hardware::intel_gen4;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Buffer {
  explicit Buffer(size_t n) : space(n, 0xDEADBEEFu), w(ArrayView<uint32_t>(space.data(), space.size())) {}
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  std::vector<uint32_t> out() const {
    const auto v = w.written();
    return std::vector<uint32_t>(v.begin(), v.end());
  }
};

void test_mi_flush() {
  Buffer b(8);
  CHECK(mi_flush(GenIndex::Gen4, kMiFlushInvalidate, b.w) == MemStatus::Ok);
  CHECK(mi_flush(GenIndex::Gen4, kMiFlushInvalidateIndirectState, b.w) == MemStatus::BadArgument);   // bit 5 not on 965
  CHECK(mi_flush(GenIndex::G4x, kMiFlushInvalidate | kMiFlushInvalidateIndirectState, b.w) == MemStatus::Ok);
  CHECK(mi_flush(GenIndex::Ironlake, 1u, b.w) == MemStatus::BadArgument);   // bit 0 stays 0
  CHECK(mi_flush(GenIndex::Ironlake, 1u << 6, b.w) == MemStatus::BadArgument);
  CHECK(b.out() == std::vector<uint32_t>({0x02000002, 0x02000022}));
  Buffer none(0);
  CHECK(mi_flush(GenIndex::Gen4, 0, none.w) == MemStatus::NoSpace);
}

void test_pipe_control() {
  {
    Buffer b(4);
    PipeControl pc;
    pc.post_sync = PostSync::WriteImmediate;
    pc.address = 0x1000;
    pc.immediate = 0x1'0000'0002ull;
    pc.write_cache_flush = true;
    pc.instruction_cache_invalidate = true;
    CHECK(pipe_control(GenIndex::Gen4, pc, b.w) == MemStatus::Ok);
    CHECK(b.out() == std::vector<uint32_t>({0x7A000002u | (1u << 14) | (1u << 12) | (1u << 11), 0x1000u | 4u, 2u, 1u}));
  }
  {
    // The 10.4 invalidating PIPE_CONTROL: 0x7A004002, scratch | 4, 0, 0.
    Buffer b(4);
    PipeControl pc;
    pc.post_sync = PostSync::WriteImmediate;
    pc.address = 0x00A00000;
    CHECK(pipe_control(GenIndex::Ironlake, pc, b.w) == MemStatus::Ok);
    CHECK(b.out() == std::vector<uint32_t>({0x7A004002u, 0x00A00004u, 0, 0}));
  }
  Buffer b(64);
  PipeControl bad;
  bad.instruction_cache_invalidate = true;
  CHECK(pipe_control(GenIndex::Ironlake, bad, b.w) == MemStatus::BadArgument);
  bad = {};
  bad.texture_cache_flush = true;
  CHECK(pipe_control(GenIndex::Gen4, bad, b.w) == MemStatus::BadArgument);
  CHECK(pipe_control(GenIndex::G4x, bad, b.w) == MemStatus::Ok);
  bad = {};
  bad.depth_stall = true;
  bad.write_cache_flush = true;
  CHECK(pipe_control(GenIndex::G4x, bad, b.w) == MemStatus::BadArgument);
  bad = {};
  bad.post_sync = PostSync::WriteDepthCount;
  bad.address = 0x2000;
  bad.write_cache_flush = true;
  CHECK(pipe_control(GenIndex::G4x, bad, b.w) == MemStatus::BadArgument);
  bad.post_sync = PostSync::WriteTimestamp;
  CHECK(pipe_control(GenIndex::G4x, bad, b.w) == MemStatus::BadArgument);
  bad = {};
  bad.post_sync = PostSync::WriteImmediate;
  bad.address = 0x2004;   // not 8-byte aligned
  CHECK(pipe_control(GenIndex::G4x, bad, b.w) == MemStatus::BadArgument);
  bad = {};
  bad.address = 0x2000;   // an address without a post-sync operation
  CHECK(pipe_control(GenIndex::G4x, bad, b.w) == MemStatus::BadArgument);
  bad = {};
  bad.post_sync = PostSync::WriteDepthCount;
  bad.address = 0x2000;
  bad.immediate = 5;      // immediate data only with WriteImmediate
  CHECK(pipe_control(GenIndex::G4x, bad, b.w) == MemStatus::BadArgument);
  bad = {};
  bad.stall_at_pixel_scoreboard = true;
  CHECK(pipe_control(GenIndex::G4x, bad, b.w) == MemStatus::BadArgument);   // Ironlake only
  CHECK(pipe_control(GenIndex::Ironlake, bad, b.w) == MemStatus::Ok);
  bad.post_sync = PostSync::WriteImmediate;
  bad.address = 0x2000;
  CHECK(pipe_control(GenIndex::Ironlake, bad, b.w) == MemStatus::BadArgument);   // not with a post-sync write
  CHECK(b.w.count() == 8);   // only the two accepted commands were written
  Buffer small(3);
  CHECK(pipe_control(GenIndex::Gen4, PipeControl{}, small.w) == MemStatus::NoSpace);
  CHECK(small.w.count() == 0);
}

void test_invalidating_flush() {
  for (GenIndex g : {GenIndex::Gen4, GenIndex::G4x, GenIndex::Ironlake}) {
    Buffer b(64);
    CHECK(emit_invalidating_flush(g, 0x00A00000, b.w) == MemStatus::Ok);
    const auto out = b.out();
    CHECK(out.size() == kInvalidatingFlushDwords && out.size() == 22);
    const uint32_t flush = g == GenIndex::Gen4 ? 0x02000002u : 0x02000022u;
    std::vector<uint32_t> want = {flush, 0x7A004002, 0x00A00004, 0, 0};
    for (int i = 0; i < 12; ++i) want.push_back(0x02000000);
    for (uint32_t d : {0x7A004002u, 0x00A00004u, 0u, 0u, flush}) want.push_back(d);
    CHECK(out == want);
  }
  Buffer b(64);
  CHECK(emit_invalidating_flush(GenIndex::G4x, 0, b.w) == MemStatus::BadArgument);
  CHECK(emit_invalidating_flush(GenIndex::G4x, 0x1008, b.w) == MemStatus::BadArgument);
  Buffer small(21);
  CHECK(emit_invalidating_flush(GenIndex::G4x, 0x1000, small.w) == MemStatus::NoSpace);
  CHECK(small.w.count() == 0);
}

void test_breadcrumb() {
  for (GenIndex g : {GenIndex::Gen4, GenIndex::G4x, GenIndex::Ironlake}) {
    Buffer b(128);
    CHECK(emit_breadcrumb(g, 0x1234, b.w) == MemStatus::Ok);
    const auto out = b.out();
    const uint32_t dummies = g == GenIndex::Ironlake ? 8 : 16;
    CHECK(out.size() == breadcrumb_dwords(g) && out.size() == 2 + 3 * (dummies + 8));
    CHECK(out.front() == 0x02000000 && out.back() == 0x01000000);
    for (uint32_t i = 0; i < dummies + 8; ++i) {
      CHECK(out[1 + 3 * i] == 0x10800001);
      CHECK(out[2 + 3 * i] == (i < dummies ? 0x200u : 0x100u));
      CHECK(out[3 + 3 * i] == 0x1234);
    }
  }
  CHECK(sequence_passed(5, 5) && sequence_passed(6, 5) && !sequence_passed(4, 5));
  CHECK(sequence_passed(2, 0xFFFFFFF0u) && !sequence_passed(0xFFFFFFF0u, 2));   // across the wrap
}

void test_context_switch() {
  ContextSwitch sw;
  sw.image = 0x00300000;
  {
    Buffer b(16);
    CHECK(emit_context_switch(GenIndex::G4x, sw, b.w) == MemStatus::Ok);
    CHECK(b.out() == std::vector<uint32_t>({0, 0x0C000000, 0x00300000u | 0x100 | 0x8 | 0x1, 0}));
  }
  sw.image_valid = true;
  {
    Buffer b(16);
    CHECK(emit_context_switch(GenIndex::Ironlake, sw, b.w) == MemStatus::Ok);
    CHECK(b.out() == std::vector<uint32_t>({0x05800001, 0, 0x0C000000, 0x00300000u | 0x100 | 0x8 | 0x4, 0, 0x05800000}));
    CHECK(b.out().size() == context_switch_dwords(GenIndex::Ironlake, sw));
  }
  sw.forced_restore = true;
  sw.default_image = 0x00200000;
  {
    Buffer b(16);
    CHECK(emit_context_switch(GenIndex::Gen4, sw, b.w) == MemStatus::Ok);
    CHECK(b.out() == std::vector<uint32_t>({0, 0x0C000000, 0x00200000u | 0x100 | 0x1, 0, 0x0C000000, 0x00300000u | 0x10C, 0}));
  }
  Buffer b(16);
  sw.default_image = 0x00200800;
  CHECK(emit_context_switch(GenIndex::Gen4, sw, b.w) == MemStatus::BadArgument);
  sw.forced_restore = false;
  sw.image = 0x00300100;
  CHECK(emit_context_switch(GenIndex::Gen4, sw, b.w) == MemStatus::BadArgument);
  sw.image = 0;
  CHECK(emit_context_switch(GenIndex::Gen4, sw, b.w) == MemStatus::BadArgument);
  CHECK(b.w.count() == 0);
}

void test_request() {
  Request r;
  r.scratch = 0x00A00000;
  r.batch = 0x00400000;
  r.sequence = 7;
  for (GenIndex g : {GenIndex::Gen4, GenIndex::G4x, GenIndex::Ironlake}) {
    Buffer b(256);
    CHECK(emit_request(g, r, b.w) == MemStatus::Ok);
    const auto out = b.out();
    CHECK(out.size() == request_dwords(g, r));
    CHECK((out.size() & 1) == 0);
    CHECK(out[22] == 0x18800180u && out[23] == 0x00400000u);   // straight after the invalidating flush
    CHECK(out[24] == 0x02000000u);
  }
  {
    // Privileged batch, context switch on the render ring.
    Request p = r;
    p.mode = hardware::intel_mem::BatchMode::Privileged;
    p.switch_context = true;
    p.context.image = 0x00300000;
    Buffer b(256);
    CHECK(emit_request(GenIndex::Ironlake, p, b.w) == MemStatus::Ok);
    const auto out = b.out();
    CHECK(out[22] == 0x05800001u && out[27] == 0x05800000u);
    CHECK(out[28] == 0x18800080u);
    CHECK(out.size() == request_dwords(GenIndex::Ironlake, p));
  }
  {
    // The video ring: MI_FLUSH, MI_NOOP; no context switch; not on the 965.
    Request v = r;
    v.engine = Engine::Video;
    v.scratch = 0;
    Buffer b(256);
    CHECK(emit_request(GenIndex::G4x, v, b.w) == MemStatus::Ok);
    const auto out = b.out();
    CHECK(out[0] == 0x02000000u && out[1] == 0 && out[2] == 0x18800180u);
    CHECK(out.size() == request_dwords(GenIndex::G4x, v));
    CHECK(emit_request(GenIndex::Gen4, v, b.w) == MemStatus::BadArgument);
    v.switch_context = true;
    v.context.image = 0x1000;
    CHECK(emit_request(GenIndex::G4x, v, b.w) == MemStatus::BadArgument);
  }
  Buffer b(256);
  Request bad = r;
  bad.scratch = 0;
  CHECK(emit_request(GenIndex::G4x, bad, b.w) == MemStatus::BadArgument);
  bad = r;
  bad.batch = 0x400004;
  CHECK(emit_request(GenIndex::G4x, bad, b.w) == MemStatus::BadArgument);
  CHECK(b.w.count() == 0);
  // Every writer size short of the request fails without a partial command being left as success.
  const uint32_t need = request_dwords(GenIndex::G4x, r);
  for (uint32_t size = 0; size < need; ++size) {
    Buffer s(size);
    CHECK(emit_request(GenIndex::G4x, r, s.w) == MemStatus::NoSpace);
  }
}

}  // namespace

int main() {
  test_mi_flush();
  test_pipe_control();
  test_invalidating_flush();
  test_breadcrumb();
  test_context_switch();
  test_request();
  if (g_failed) {
    printf("IntelGen4MiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4MiTest: all passed\n");
  return 0;
}
