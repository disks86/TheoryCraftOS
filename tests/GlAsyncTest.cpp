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

// The memory a queued GL stream reads (src/OpenGl/GlStream.hpp KeptMemory), on the host: the kept values and nothing else. Queued streams are submitted
// through D3DKMTSubmitCommand and run by dxgkrnl's worker (docs/OpenGLOnDxgkrnl.md); the kernel's GL submission queue is covered by DxgkrnlTest and
// Win32kDxgTest.
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <thread>
#include <vector>
#include "OpenGl/GlStream.hpp"

namespace {

int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

void test_kept_memory() {
  uint8_t kept[16];
  for (int i = 0; i < 16; ++i) kept[i] = static_cast<uint8_t>(i + 1);
  opengl::KeptMemory memory(0x4000, ConstByteView(kept, 16));
  uint8_t out[16] = {};
  CHECK(memory.read(0x4000, ByteView(out, 16)) && out[0] == 1 && out[15] == 16);
  CHECK(memory.read(0x400C, ByteView(out, 4)) && out[0] == 13 && out[3] == 16);
  CHECK(memory.read(0x4010, ByteView(out, 0)));                  // nothing, at the very end
  // outside the kept values: before them, past their end by a byte, far away, and an address that would wrap
  CHECK(!memory.read(0x3FFF, ByteView(out, 4)));
  CHECK(!memory.read(0x400D, ByteView(out, 4)));
  CHECK(!memory.read(0x4011, ByteView(out, 1)));
  CHECK(!memory.read(0, ByteView(out, 1)));
  CHECK(!memory.read(~uint64_t{0}, ByteView(out, 2)));
  CHECK(!memory.read(~uint64_t{0} - 0x4000 + 1, ByteView(out, 8)));
  // nothing is written or handed out
  CHECK(!memory.write(0x4000, ConstByteView(kept, 4)) && memory.allocate(4096) == 0);
  opengl::KeptMemory none(0x4000, ConstByteView());
  CHECK(!none.read(0x4000, ByteView(out, 1)) && none.read(0x4000, ByteView(out, 0)));
}

// Several threads read the same kept values (the library's copies) at once: what the worker does while others run their own.
void test_threads() {
  uint8_t kept[64];
  for (int i = 0; i < 64; ++i) kept[i] = static_cast<uint8_t>(i * 3 + 1);
  opengl::KeptMemory memory(0x8000, ConstByteView(kept, sizeof(kept)));
  std::atomic<int> wrong{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([&] {
      uint8_t out[64];
      for (int i = 0; i < 20000; ++i) {
        const uint64_t offset = uint64_t(i % 32);
        if (!memory.read(0x8000 + offset, ByteView(out, 16)) || out[0] != kept[offset] || out[15] != kept[offset + 15]) ++wrong;
      }
    });
  for (auto& t : threads) t.join();
  CHECK(wrong.load() == 0);
}

}  // namespace

int main() {
  test_kept_memory();
  test_threads();
  if (g_failed) {
    printf("GlAsyncTest: %d of %d checks failed\n", g_failed, g_checks);
    return 1;
  }
  printf("GlAsyncTest: all %d checks passed\n", g_checks);
  return 0;
}
