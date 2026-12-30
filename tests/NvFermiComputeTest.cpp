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

// The compute grid launch of NVC0Fermi.md 11.9 (NvFermiCompute): the exact method stream of a launch with two constant buffers and
// parameters, worked out by hand from NVC0Fermi.MethodsOther.md's field layouts; FERMI_COMPUTE_B's WIDTH_UPPER; the method count; and
// every refusal (class, alignment, each limit, repeated slots, parameters that do not fit, 40-bit ranges) and the short output.
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiCompute.hpp"

using namespace hardware::nv_fermi;

namespace {

struct M {
  uint32_t method, value;
};

NvFermiComputeLaunch base_launch(const NvFermiConstantBinding* buffers, uint32_t n, const uint32_t* params, uint32_t words) {
  NvFermiComputeLaunch l;
  l.class_compute = 0x90c0;
  l.program_offset = 0x1c0;
  l.local_bytes = 0x30;
  l.shared_bytes = 0x123;          // rounded to 0x200
  l.registers = 20;
  l.barriers = 1;
  l.block[0] = 16, l.block[1] = 8, l.block[2] = 2;   // 256 threads
  l.grid[0] = 300, l.grid[1] = 7, l.grid[2] = 1;
  l.buffers = ArrayView<const NvFermiConstantBinding>(buffers, n);
  l.params = ArrayView<const uint32_t>(params, words);
  l.params_buffer = NvFermiConstantBinding{0, 0x12'3456'7800ull, 0x100};
  return l;
}

void stream() {
  const NvFermiConstantBinding buffers[2] = {{1, 0x40'0000'0100ull, 0x10000}, {3, 0x2000, 0x40}};
  const uint32_t params[3] = {0xa, 0xb, 0xc};
  const NvFermiComputeLaunch l = base_launch(buffers, 2, params, 3);
  CHECK(nvf_compute_launch_count(l) == 2 * 4 + 5 + 3 + 20);
  std::vector<NvFermiPushMethod> out(64);
  uint32_t count = 0;
  CHECK(nvf_compute_launch_methods(l, ArrayView<NvFermiPushMethod>(out.data(), out.size()), &count) == NvFermiStatus::Ok);
  const std::vector<M> want = {
      // 1. Constant buffers: SIZE, ADDRESS_UPPER, ADDRESS_LOWER, BIND (VALID | SHADER_SLOT << 8).
      {0x2380, 0x10000}, {0x2384, 0x40}, {0x2388, 0x100}, {0x1694, 0x101},
      {0x2380, 0x40}, {0x2384, 0}, {0x2388, 0x2000}, {0x1694, 0x301},
      // 2. Parameters into slot 0 at offset 0, one LOAD_CONSTANT_BUFFER per word, then bound.
      {0x2380, 0x100}, {0x2384, 0x12}, {0x2388, 0x34567800}, {0x238c, 0}, {0x2390, 0xa}, {0x2390, 0xb}, {0x2390, 0xc}, {0x1694, 0x001},
      // 3. Program start, local LOW/HIGH/CRS, shared (0x123 -> 0x200), threads 256, barriers, registers.
      {0x03b4, 0x1c0}, {0x0204, 0x30}, {0x0208, 0}, {0x020c, 0x800}, {0x024c, 0x200}, {0x0250, 256}, {0x0254, 1}, {0x02c0, 20},
      // 4. SET_GRID_PARAM, SET_LAUNCH_ID, INVALIDATE_SHADER_CACHES_NO_WFI (GLOBAL_DATA bit 4, UNIFORM bit 8).
      {0x0780, 1}, {0x036c, 0}, {0x1698, 0x110},
      // 5. Block D0 | D1 << 16, D2; grid WIDTH | HEIGHT << 16, DEPTH.
      {0x03ac, 16 | 8u << 16}, {0x03b0, 2}, {0x0238, 300 | 7u << 16}, {0x023c, 1},
      // 6. BEGIN_GRID, SET_LAUNCH_SIZE, LAUNCH, END_GRID, WAIT_REF_COUNT (FLUSH_SYS_MEM bit 0).
      {0x029c, 0}, {0x0a08, 0}, {0x0368, 0x1000}, {0x0a04, 0}, {0x0360, 1}};
  CHECK(count == want.size());
  bool same = count == want.size();
  for (uint32_t i = 0; same && i < count; ++i) {
    same = out[i].method == want[i].method && out[i].value == want[i].value && out[i].subchannel == kNvfSubcCompute;
    if (!same) printf("method %u: 0x%04x = 0x%x\n", i, out[i].method, out[i].value);
  }
  CHECK(same);
  // A launch without buffers or parameters: 20 methods; the short output is NoSpace and writes no count.
  const NvFermiComputeLaunch bare = base_launch(nullptr, 0, nullptr, 0);
  CHECK(nvf_compute_launch_count(bare) == 20);
  count = 99;
  CHECK(nvf_compute_launch_methods(bare, ArrayView<NvFermiPushMethod>(out.data(), 19), &count) == NvFermiStatus::NoSpace && count == 0);
  CHECK(nvf_compute_launch_methods(bare, ArrayView<NvFermiPushMethod>(out.data(), 20), &count) == NvFermiStatus::Ok && count == 20);
}

void compute_b() {
  // FERMI_COMPUTE_B: widths above 0xffff, the upper half in SET_CTA_RASTER_SIZE_B WIDTH_UPPER[31:16].
  NvFermiComputeLaunch l = base_launch(nullptr, 0, nullptr, 0);
  l.class_compute = 0x91c0;
  l.grid[0] = 0x12345;
  l.grid[2] = 3;
  std::vector<NvFermiPushMethod> out(32);
  uint32_t count = 0;
  CHECK(nvf_compute_launch_methods(l, ArrayView<NvFermiPushMethod>(out.data(), out.size()), &count) == NvFermiStatus::Ok);
  bool a = false, b = false;
  for (uint32_t i = 0; i < count; ++i) {
    if (out[i].method == 0x0238) a = out[i].value == (0x2345u | 7u << 16);
    if (out[i].method == 0x023c) b = out[i].value == (3u | 1u << 16);
  }
  CHECK(a && b);
  // COMPUTE_A has no WIDTH_UPPER: the same width is refused there.
  l.class_compute = 0x90c0;
  CHECK(nvf_compute_launch_count(l) == 0);
  CHECK(nvf_compute_launch_methods(l, ArrayView<NvFermiPushMethod>(out.data(), out.size()), &count) == NvFermiStatus::BadArgument);
}

void refusals() {
  const NvFermiConstantBinding good[1] = {{2, 0x1000, 0x100}};
  const uint32_t params[2] = {1, 2};
  std::vector<NvFermiPushMethod> out(64);
  const ArrayView<NvFermiPushMethod> view(out.data(), out.size());
  auto refused = [&](const NvFermiComputeLaunch& l) {
    uint32_t count = 99;
    return nvf_compute_launch_count(l) == 0 && nvf_compute_launch_methods(l, view, &count) == NvFermiStatus::BadArgument && count == 0;
  };
  const NvFermiComputeLaunch ok = base_launch(good, 1, params, 2);
  CHECK(nvf_compute_launch_count(ok) != 0);
  NvFermiComputeLaunch l = ok;
  l.class_compute = 0x9097;                      // a 3D class
  CHECK(refused(l));
  l = ok, l.program_offset = 0x1c4;              // not 0x40-aligned
  CHECK(refused(l));
  l = ok, l.local_bytes = 0x31;                  // not a multiple of 16
  CHECK(refused(l));
  l = ok, l.local_bytes = 0x1000000;
  CHECK(refused(l));
  l = ok, l.crs_bytes = 0x200000;
  CHECK(refused(l));
  l = ok, l.shared_bytes = 48 * 1024 + 1;
  CHECK(refused(l));
  l = ok, l.shared_bytes = 48 * 1024;
  CHECK(!refused(l));
  l = ok, l.registers = 0;
  CHECK(refused(l));
  l = ok, l.registers = 64;
  CHECK(refused(l));
  l = ok, l.registers = 63;
  CHECK(!refused(l));
  l = ok, l.barriers = 0x100;
  CHECK(refused(l));
  l = ok, l.block[1] = 0;
  CHECK(refused(l));
  l = ok, l.block[0] = 256, l.block[1] = 256, l.block[2] = 1;   // 65536 threads: above SET_CTA_THREAD_COUNT V[15:0]
  CHECK(refused(l));
  l = ok, l.block[0] = 0xffff, l.block[1] = 1, l.block[2] = 1;
  CHECK(!refused(l));
  l = ok, l.grid[2] = 0;
  CHECK(refused(l));
  l = ok, l.grid[1] = 0x10000;
  CHECK(refused(l));
  // Constant buffers: slot range, size (0, not 16-byte, above 64 KiB), alignment, the 40-bit end, a repeated slot.
  const NvFermiConstantBinding bad[] = {{32, 0x1000, 0x100}, {2, 0x1000, 0}, {2, 0x1000, 0x108}, {2, 0x1000, 0x10010},
                                        {2, 0x1080, 0x100}, {2, (uint64_t{1} << 40) - 0x100, 0x200}};
  for (const NvFermiConstantBinding& b : bad) {
    l = ok;
    l.buffers = ArrayView<const NvFermiConstantBinding>(&b, 1);
    CHECK(refused(l));
  }
  const NvFermiConstantBinding twice[2] = {{5, 0x1000, 0x100}, {5, 0x2000, 0x100}};
  l = ok, l.buffers = ArrayView<const NvFermiConstantBinding>(twice, 2);
  CHECK(refused(l));
  // The parameters: their slot taken by a buffer, a bad buffer, more words than the buffer holds.
  l = ok, l.params_buffer.slot = 2;
  CHECK(refused(l));
  l = ok, l.params_buffer.address = 0x10;
  CHECK(refused(l));
  std::vector<uint32_t> many(0x100 / 4 + 1, 7);
  l = ok, l.params = ArrayView<const uint32_t>(many.data(), many.size());
  CHECK(refused(l));
  l.params = ArrayView<const uint32_t>(many.data(), many.size() - 1);
  CHECK(!refused(l));
  // Without parameters the parameters' buffer is not looked at.
  l = ok, l.params = ArrayView<const uint32_t>(), l.params_buffer = NvFermiConstantBinding{99, 1, 0};
  CHECK(!refused(l));
}

}  // namespace

int main() {
  stream();
  compute_b();
  refusals();
  return nvfermitest::report("NvFermiComputeTest");
}
