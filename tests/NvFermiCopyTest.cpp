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

// The copy method streams of NVC0Fermi.md sections 13.1 and 13.2 (NvFermiCopy): the built-in copy-engine firmware's methods for a
// linear copy with FORMAT remapping and a query, a tiled-to-linear copy, every valid-bits refusal, the output running short at every
// length, nouveau's buffer move split at 8191 pages, and the M2MF inline upload with its byte packing.
#include <utility>
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiCopy.hpp"

using namespace hardware::nv_fermi;

namespace {

bool equal(const NvFermiMethodWrite* got, uint32_t n, const std::vector<NvFermiMethodWrite>& want) {
  if (n != want.size()) return false;
  for (uint32_t i = 0; i < n; ++i) {
    if (got[i].method != want[i].method || got[i].value != want[i].value) return false;
  }
  return true;
}

NvFermiCeCopy linear_copy() {
  NvFermiCeCopy c;   // 16 lines of 64 RGBA8 pixels, swapping R and B, alpha from const 1, short query
  c.src.address = 0x12'0000'0100;
  c.src.pitch = 0x400;
  c.dst.address = 0x00'8000'0000;
  c.dst.pitch = 0x100;
  c.line_length = 64;
  c.lines = 16;
  c.format = true;
  c.select[0] = 2;
  c.select[1] = 1;
  c.select[2] = 0;
  c.select[3] = ce::kSelectConst1;
  c.component_bytes = 1;
  c.src_components = 4;
  c.dst_components = 4;
  c.const0 = 0x11;
  c.const1 = 0xff;
  c.query = NvFermiCeQuery::Short;
  c.query_address = 0x3'0000'0010;
  c.query_counter = 42;
  return c;
}

void copies() {
  NvFermiMethodWrite m[kNvfCeCopyMaxMethods];
  uint32_t n = 0;
  CHECK(nvf_ce_copy_methods(linear_copy(), m, &n) == NvFermiStatus::Ok);
  CHECK(equal(m, n, {{0x030c, 0x12}, {0x0310, 0x100}, {0x031c, 0x400}, {0x0314, 0}, {0x0318, 0x80000000}, {0x0320, 0x100},
                     {0x0324, 64}, {0x0328, 16}, {0x032c, 0x03305012}, {0x0330, 0x11}, {0x0334, 0xff},
                     {0x0338, 3}, {0x033c, 0x10}, {0x0340, 42}, {0x0300, 0x3111}}));
  // Tiled source (16 GOBs high), linear destination, plain bytes, long query off.
  NvFermiCeCopy t;
  t.src.linear = false;
  t.src.address = 0x40000000;
  t.src.tile_mode = 0x40;
  t.src.width = 1024;
  t.src.height = 128;
  t.src.depth = 1;
  t.src.x = 64;
  t.src.y = 8;
  t.dst.address = 0x50000000;
  t.dst.pitch = 256;
  t.line_length = 256;
  t.lines = 4;
  CHECK(nvf_ce_copy_methods(t, m, &n) == NvFermiStatus::Ok);
  CHECK(equal(m, n, {{0x0200, 0x40}, {0x0204, 1024}, {0x0208, 128}, {0x020c, 1}, {0x0210, 0}, {0x0214, 64}, {0x0218, 8},
                     {0x030c, 0}, {0x0310, 0x40000000}, {0x0314, 0}, {0x0318, 0x50000000}, {0x0320, 256},
                     {0x0324, 256}, {0x0328, 4}, {0x0300, 0x100}}));
  // A long query: bit 12 only. A narrow-GOB tiled destination.
  NvFermiCeCopy q = linear_copy();
  q.query = NvFermiCeQuery::Long;
  q.dst.linear = false;
  q.dst.tile_mode = 0x52e;
  q.dst.width = 64;
  q.dst.height = 64;
  CHECK(nvf_ce_copy_methods(q, m, &n) == NvFermiStatus::Ok && m[n - 1].method == 0x0300 && m[n - 1].value == 0x1011);
  // Every length short of the stream is NoSpace.
  CHECK(nvf_ce_copy_methods(linear_copy(), m, &n) == NvFermiStatus::Ok);
  const uint32_t full = n;
  for (uint32_t len = 0; len < full; ++len) {
    uint32_t k = 0xdead;
    CHECK(nvf_ce_copy_methods(linear_copy(), ArrayView<NvFermiMethodWrite>(m, len), &k) == NvFermiStatus::NoSpace && k == 0xdead);
  }
}

void refusals() {
  NvFermiMethodWrite m[kNvfCeCopyMaxMethods];
  uint32_t n = 0;
  void (*const changes[])(NvFermiCeCopy&) = {
      [](NvFermiCeCopy& c) { c.src.pitch = 0x80000; },
      [](NvFermiCeCopy& c) { c.dst.address = uint64_t{1} << 40; },
      [](NvFermiCeCopy& c) { c.line_length = 0; },
      [](NvFermiCeCopy& c) { c.line_length = 0x10000; },
      [](NvFermiCeCopy& c) { c.lines = 0; },
      [](NvFermiCeCopy& c) { c.lines = 0x2000; },
      [](NvFermiCeCopy& c) { c.select[2] = 16; },
      [](NvFermiCeCopy& c) { c.component_bytes = 0; },
      [](NvFermiCeCopy& c) { c.component_bytes = 5; },
      [](NvFermiCeCopy& c) { c.src_components = 5; },
      [](NvFermiCeCopy& c) { c.dst_components = 0; },
      [](NvFermiCeCopy& c) { c.query_address = uint64_t{1} << 40; },
      [](NvFermiCeCopy& c) { c.query = static_cast<NvFermiCeQuery>(3); },
      [](NvFermiCeCopy& c) { c.src.linear = false; c.src.tile_mode = 0x60; },
      [](NvFermiCeCopy& c) { c.src.linear = false; c.src.tile_mode = 0x600; },
      [](NvFermiCeCopy& c) { c.src.linear = false; c.src.tile_mode = 0x1; },
      [](NvFermiCeCopy& c) { c.src.linear = false; c.src.tile_mode = 0x1000; },
      [](NvFermiCeCopy& c) { c.src.linear = false; c.src.width = 0x80000; },
      [](NvFermiCeCopy& c) { c.src.linear = false; c.src.height = 0x2000; },
      [](NvFermiCeCopy& c) { c.src.linear = false; c.src.depth = 0x800; },
      [](NvFermiCeCopy& c) { c.src.linear = false; c.src.z = 0x1000; },
      [](NvFermiCeCopy& c) { c.src.linear = false; c.src.y = 0x2000; },
  };
  for (auto change : changes) {
    NvFermiCeCopy c = linear_copy();
    change(c);
    CHECK(nvf_ce_copy_methods(c, m, &n) == NvFermiStatus::BadArgument);
  }
  // Without FORMAT the remapping fields are not looked at.
  NvFermiCeCopy plain = linear_copy();
  plain.format = false;
  plain.component_bytes = 9;
  plain.query = NvFermiCeQuery::None;
  CHECK(nvf_ce_copy_methods(plain, m, &n) == NvFermiStatus::Ok && n == 9 && m[8].value == 0x110);
}

void moves() {
  const uint64_t bytes = (uint64_t{8191} + 2) * kNvfCePage;
  CHECK(nvf_ce_move_method_count(bytes) == 18);
  std::vector<NvFermiMethodWrite> m(18);
  uint32_t n = 0;
  CHECK(nvf_ce_move_methods(0xff'ffff'0000, 0x1000, bytes, ArrayView<NvFermiMethodWrite>(m.data(), m.size()), &n) ==
        NvFermiStatus::BadArgument);   // the source runs past 1 << 40
  const uint64_t src = 0x1'0000'0000, dst = 0x2'0000'0000;
  CHECK(nvf_ce_move_methods(src, dst, bytes, ArrayView<NvFermiMethodWrite>(m.data(), m.size()), &n) == NvFermiStatus::Ok && n == 18);
  const uint64_t moved = uint64_t{8191} * kNvfCePage;
  CHECK(equal(m.data(), 9, {{0x030c, 1}, {0x0310, 0}, {0x0314, 2}, {0x0318, 0}, {0x031c, 4096}, {0x0320, 4096}, {0x0324, 4096},
                            {0x0328, 8191}, {0x0300, 0x110}}));
  CHECK(equal(m.data() + 9, 9, {{0x030c, static_cast<uint32_t>((src + moved) >> 32)}, {0x0310, static_cast<uint32_t>(src + moved)},
                                {0x0314, static_cast<uint32_t>((dst + moved) >> 32)}, {0x0318, static_cast<uint32_t>(dst + moved)},
                                {0x031c, 4096}, {0x0320, 4096}, {0x0324, 4096}, {0x0328, 2}, {0x0300, 0x110}}));
  CHECK(nvf_ce_move_methods(src, dst, bytes, ArrayView<NvFermiMethodWrite>(m.data(), 17), &n) == NvFermiStatus::NoSpace);
  CHECK(nvf_ce_move_methods(src, dst, 0, ArrayView<NvFermiMethodWrite>(m.data(), m.size()), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_ce_move_methods(src, dst, 4097, ArrayView<NvFermiMethodWrite>(m.data(), m.size()), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_ce_move_methods(src, (uint64_t{1} << 40) - 4096, 4096, ArrayView<NvFermiMethodWrite>(m.data(), m.size()), &n) ==
        NvFermiStatus::Ok && n == 9);
}

void m2mf() {
  const uint8_t data[] = {1, 2, 3, 4, 5, 6};
  NvFermiMethodWrite m[8];
  uint32_t n = 0;
  CHECK(nvf_m2mf_upload_method_count(6) == 7);
  CHECK(nvf_m2mf_upload_methods(0x12'3456'7890, data, true, m, &n) == NvFermiStatus::Ok);
  CHECK(equal(m, n, {{0x0238, 0x12}, {0x023c, 0x34567890}, {0x031c, 6}, {0x0320, 1}, {0x0300, 0x1101}, {0x0304, 0x04030201},
                     {0x0304, 0x0605}}));
  CHECK(nvf_m2mf_upload_methods(0x1000, ArrayView<const uint8_t>(data, 4), false, m, &n) == NvFermiStatus::Ok && n == 6);
  CHECK(m[4].value == 0x101 && m[5].value == 0x04030201);
  CHECK(nvf_m2mf_upload_methods(0x1000, data, false, ArrayView<NvFermiMethodWrite>(m, 6), &n) == NvFermiStatus::NoSpace);
  CHECK(nvf_m2mf_upload_methods(0x1000, ArrayView<const uint8_t>(), false, m, &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_m2mf_upload_methods((uint64_t{1} << 40) - 4, data, false, m, &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_m2mf_upload_methods((uint64_t{1} << 40) - 6, data, false, m, &n) == NvFermiStatus::Ok);
}

// An M2MF copy of 64 x 16 bytes from a block-linear surface (256 bytes x 64 rows, 4-GOB blocks, origin 16, 8) to pitch memory, with
// the one-word semaphore; worked out by hand from NVC0Fermi.MethodsOther.md 0x9039.
NvFermiM2mfCopy tiled_copy() {
  NvFermiM2mfCopy c;
  c.src.address = 0x01'2000'0000;
  c.src.pitch = false;
  c.src.width_bytes = 256;
  c.src.height = 64;
  c.src.block_height = 2;
  c.src.x_bytes = 16;
  c.src.y = 8;
  c.dst.address = 0x00'4000'0100;
  c.dst.pitch_bytes = 0x100;
  c.line_bytes = 64;
  c.lines = 16;
  c.semaphore = true;
  c.semaphore_address = 0x02'0000'0010;
  c.payload = 7;
  return c;
}

void m2mf_copies() {
  NvFermiMethodWrite m[kNvfM2mfCopyMaxMethods];
  uint32_t n = 0;
  CHECK(nvf_m2mf_copy_methods(tiled_copy(), m, &n) == NvFermiStatus::Ok);
  CHECK(equal(m, n, {{0x030c, 0x01}, {0x0310, 0x20000000}, {0x0238, 0x00}, {0x023c, 0x40000100}, {0x0204, 0x20}, {0x0208, 256},
                     {0x020c, 64}, {0x0210, 1}, {0x0214, 0}, {0x0344, 16}, {0x0348, 8}, {0x0318, 0x100}, {0x031c, 64}, {0x0320, 16},
                     {0x032c, 0x02}, {0x0330, 0x10}, {0x0334, 7}, {0x0300, 0x00102100}}));
  // Pitch to block linear, flush only: the destination's block methods, DST_MEMORY_LAYOUT block linear, SRC pitch.
  NvFermiM2mfCopy back = tiled_copy();
  std::swap(back.src, back.dst);
  back.semaphore = false;
  CHECK(nvf_m2mf_copy_methods(back, m, &n) == NvFermiStatus::Ok && n == 15);
  CHECK(m[4].method == 0x0314 && m[4].value == 0x100 && m[5].method == 0x0220 && m[5].value == 0x20 && m[11].method == 0x0350 &&
        m[11].value == 8 && m[14].method == 0x0300 && m[14].value == 0x1010);
  // Both pitch without a flush: LAUNCH_DMA 0x110.
  NvFermiM2mfCopy linear;
  linear.src.address = 0x1000;
  linear.src.pitch_bytes = 64;
  linear.dst.address = 0x2000;
  linear.dst.pitch_bytes = 64;
  linear.line_bytes = 64;
  linear.lines = 2;
  linear.flush = false;
  CHECK(nvf_m2mf_copy_methods(linear, m, &n) == NvFermiStatus::Ok && n == 9 && m[8].value == 0x110);
  // Every short output.
  NvFermiM2mfCopy full = tiled_copy();
  for (uint32_t size = 0; size < 18; ++size) {
    CHECK(nvf_m2mf_copy_methods(full, ArrayView<NvFermiMethodWrite>(m, size), &n) == NvFermiStatus::NoSpace);
  }
  // Refusals.
  const auto refused = [&](void (*change)(NvFermiM2mfCopy&)) {
    NvFermiM2mfCopy c = tiled_copy();
    change(c);
    return nvf_m2mf_copy_methods(c, m, &n) == NvFermiStatus::BadArgument;
  };
  CHECK(refused([](NvFermiM2mfCopy& c) { c.line_bytes = 0; }));
  CHECK(refused([](NvFermiM2mfCopy& c) { c.lines = 0; }));
  CHECK(refused([](NvFermiM2mfCopy& c) { c.src.address = uint64_t{1} << 40; }));
  CHECK(refused([](NvFermiM2mfCopy& c) { c.src.address += 0x100; }));            // not on a GOB
  CHECK(refused([](NvFermiM2mfCopy& c) { c.src.block_height = 6; }));
  CHECK(refused([](NvFermiM2mfCopy& c) { c.src.block_depth = 6; }));
  CHECK(refused([](NvFermiM2mfCopy& c) { c.src.width_bytes = 0; }));
  CHECK(refused([](NvFermiM2mfCopy& c) { c.src.layer = 1; }));                   // depth 1
  CHECK(refused([](NvFermiM2mfCopy& c) { c.src.x_bytes = 256 - 63; }));          // the line leaves the surface
  CHECK(refused([](NvFermiM2mfCopy& c) { c.src.y = 49; }));                      // the lines leave it
  CHECK(refused([](NvFermiM2mfCopy& c) { c.dst.pitch_bytes = 63; }));
  CHECK(refused([](NvFermiM2mfCopy& c) { c.dst.address = (uint64_t{1} << 40) - 0x100 * 15; }));
  CHECK(refused([](NvFermiM2mfCopy& c) { c.semaphore_address = 0x11; }));
  CHECK(refused([](NvFermiM2mfCopy& c) { c.semaphore_address = (uint64_t{1} << 40) - 4; }));
  NvFermiM2mfCopy edge = tiled_copy();
  edge.dst.address = (uint64_t{1} << 40) - 0x100 * 15 - 64;   // the last line ends exactly at the limit
  CHECK(nvf_m2mf_copy_methods(edge, m, &n) == NvFermiStatus::Ok);
}

}  // namespace

int main() {
  copies();
  refusals();
  moves();
  m2mf();
  m2mf_copies();
  return nvfermitest::report("NvFermiCopyTest");
}
