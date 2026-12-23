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

// The residual-clear batch (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 10): the layout of every chip (threads, state and
// surface offsets, total size) worked out by hand from the document's formulas, the command stream walked command by command against
// the document's list (the two PIPE_CONTROL forms, CACHE_MODE_0's Ivy Bridge GT1 / Bay Trail bit, STATE_BASE_ADDRESS with the surface
// base at the interface descriptor, MEDIA_VFE_STATE, the per-thread MEDIA_OBJECT coordinates, the end and its padding), the state area
// (kernel binary, surface state, binding table, descriptor), zeros everywhere else, and the refused arguments.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7GoldenState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7ResidualClear.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

struct Expect {
  uint16_t device;
  uint32_t threads, state_start, total;
  bool hsw;
  bool gt1_bit;
};
// state_start = round_up(1024 + threads x 64, 4096); total = state_start + 4096 + height x width.
constexpr Expect kExpect[] = {
    {0x0152, 36, 4096, 4096 + 4096 + 128 * 512, false, true},     // Ivy Bridge GT1
    {0x0162, 128, 12288, 12288 + 4096 + 128 * 512, false, false},  // Ivy Bridge GT2: 1024 + 8192 = 9216
    {0x0155, 36, 4096, 4096 + 4096 + 128 * 512, false, true},     // Bay Trail
    {0x0402, 70, 8192, 8192 + 4096 + 256 * 1024, true, false},    // Haswell GT1: 1024 + 4480 = 5504
    {0x0412, 140, 12288, 12288 + 4096 + 256 * 1024, true, false}, // Haswell GT2: 1024 + 8960 = 9984
    {0x0422, 280, 20480, 20480 + 4096 + 256 * 1024, true, false}, // Haswell GT3: 1024 + 17920 = 18944
};

// A walk through the stream: the next command's dwords.
struct Walk {
  const std::vector<uint32_t>& b;
  size_t at = 0;
  bool next(std::initializer_list<uint32_t> want) {
    bool ok = at + want.size() <= b.size();
    size_t i = at;
    for (uint32_t w : want) {
      if (!ok) break;
      if (b[i] != w) {
        printf("  dword %zu: %08x, wanted %08x\n", i, b[i], w);
        ok = false;
      }
      ++i;
    }
    at += want.size();
    return ok;
  }
};

constexpr uint32_t kFlush[] = {0x7a000002, (1u << 12) | (1u << 0) | (1u << 5) | (1u << 20), 0, 0};

bool flush(Walk& w) { return w.next({kFlush[0], kFlush[1], 0, 0}); }
bool invalidate(Walk& w) {
  return w.next({0x7a000003, (1u << 1) | (1u << 20), 0, 0, 0}) && w.next({0x7a000003, 1u << 2, 0, 0, 0});
}

void test_chip(const Expect& e) {
  const Gen7Variant v = variant(e.device);
  const ResidualClearLayout l = residual_clear_layout(v);
  CHECK(l.threads == e.threads && l.state_start == e.state_start && l.total == e.total && l.haswell_kernel == e.hsw);
  CHECK(l.kernel == l.state_start && l.surface_state == l.state_start + 832 && l.binding_table == l.surface_state + 32 &&
        l.descriptor == l.binding_table + 32 && l.surface_start == l.state_start + 4096);
  const uint32_t stream = 91 + 9 * e.threads + 1;
  CHECK(l.command_dwords == stream + (stream & 1));

  const uint32_t ggtt = 0x00a40000;
  std::vector<uint32_t> b(l.total / 4 + 16, 0xaaaaaaaau);
  CHECK(build_residual_clear(v, ggtt, ArrayView<uint32_t>(b.data(), b.size())) == MemStatus::Ok);

  Walk w{b};
  CHECK(flush(w) && invalidate(w));
  CHECK(w.next({0x11000003, 0x7000, e.gt1_bit ? 0xffff0004u : 0xffff0000u, 0x7004, 0xffff0040}));
  CHECK(invalidate(w) && flush(w) && invalidate(w));
  CHECK(w.next({0x69040001, 0}));
  CHECK(invalidate(w) && flush(w));
  CHECK(w.next({0x61010008, ggtt | 1, (ggtt + l.descriptor) | 1, ggtt | 1, ggtt | 1, ggtt | 1, 0, 1, 0, 1}));
  CHECK(invalidate(w));
  CHECK(w.next({0x70000006, 0, ((e.threads - 1) << 16) | (1u << 8), 0, 0, 0, 0, 0}));
  CHECK(w.next({0x70020002, 0, 32, l.descriptor}));
  for (uint32_t i = 0; i < e.threads; ++i) {
    const uint32_t x = (i % 16) * 64, y = (i / 16) * 16;
    if (!w.next({0x71000007, 0, 0, 0, 0, 0, (y << 16) | x, 0, 0x1e00})) {
      printf("  thread %u\n", i);
      ++g_failed;
      break;
    }
  }
  CHECK(w.next({0x05000000}));
  if ((stream & 1) != 0) CHECK(w.next({0}));
  CHECK(w.at == l.command_dwords);
  // Thread 17: x = 64, y = 16.
  CHECK(b[91 + 17 * 9 + 6] == ((16u << 16) | 64u));

  // State area.
  const uint32_t* kernel = e.hsw ? golden::kClearKernelHsw : golden::kClearKernelIvb;
  bool kernel_ok = true;
  for (uint32_t i = 0; i < 208; ++i) kernel_ok &= b[l.kernel / 4 + i] == kernel[i];
  CHECK(kernel_ok);
  const uint32_t ss = l.surface_state / 4;
  const uint32_t h = e.hsw ? 256 : 128, wd = e.hsw ? 1024 : 512;
  CHECK(b[ss] == ((1u << 29) | (0xc0u << 18) | (1u << 8)) && b[ss + 1] == ggtt + l.surface_start &&
        b[ss + 2] == (((h / 4 - 1) << 16) | (wd / 4 - 1)) && b[ss + 3] == wd && b[ss + 4] == 0 && b[ss + 5] == 0 && b[ss + 6] == 0 &&
        b[ss + 7] == ((4u << 25) | (5u << 22) | (6u << 19) | (7u << 16)));
  CHECK(b[l.binding_table / 4] == 832);
  for (uint32_t i = 1; i < 8; ++i) CHECK(b[l.binding_table / 4 + i] == 0);
  const uint32_t d = l.descriptor / 4;
  CHECK(b[d] == l.state_start && b[d + 1] == ((1u << 7) | (1u << 13)) && b[d + 2] == 0 && b[d + 3] == ((l.binding_table - l.state_start) | 1));
  for (uint32_t i = 4; i < 8; ++i) CHECK(b[d + i] == 0);
  // Zero everywhere else in the object; the dwords past it untouched.
  bool zeros = true;
  for (uint32_t i = l.command_dwords; i < l.kernel / 4; ++i) zeros &= b[i] == 0;
  for (uint32_t i = d + 8; i < l.total / 4; ++i) zeros &= b[i] == 0;
  CHECK(zeros);
  for (size_t i = l.total / 4; i < b.size(); ++i) CHECK(b[i] == 0xaaaaaaaau);
}

void test_refused() {
  const Gen7Variant v = variant(0x0162);
  const ResidualClearLayout l = residual_clear_layout(v);
  std::vector<uint32_t> b(l.total / 4, 0x55555555u);
  ArrayView<uint32_t> view(b.data(), b.size());
  CHECK(build_residual_clear(v, 0x1000 + 4, view) == MemStatus::BadArgument);
  CHECK(build_residual_clear(v, 0xfffff000u, view) == MemStatus::BadArgument);              // would pass 4 GiB
  CHECK(build_residual_clear(v, 0x1000, view.first(view.size() - 1)) == MemStatus::BadArgument);
  bool untouched = true;
  for (uint32_t x : b) untouched &= x == 0x55555555u;
  CHECK(untouched);
  CHECK(build_residual_clear(v, 0xffffffffu - l.total + 1 - 0xfff, view) == MemStatus::BadArgument);   // (misaligned too)
  CHECK(build_residual_clear(v, (0xffffffffu - l.total) & ~0xfffu, view) == MemStatus::Ok);
}

}  // namespace

int main() {
  for (const Expect& e : kExpect) test_chip(e);
  test_refused();
  if (g_failed != 0) {
    printf("IntelGen7ResidualClearTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7ResidualClearTest: all passed\n");
  return 0;
}
