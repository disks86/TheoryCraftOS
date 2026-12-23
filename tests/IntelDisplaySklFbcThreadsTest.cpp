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

// Frame buffer compression (12.16.3) and the FIFO underrun reaction (15.6) from two threads: the pipe's commit enables, flips and
// disables FBC while the interrupt layer's thread half reports underruns (IntelDisplaySklSuspend::fifo_underrun's call). Once an
// underrun report has returned, FBC must be off in the hardware and stay off until the commit side clears the underrun: an enable
// that passed its underrun check before the report must not switch FBC back on after it.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklFbc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint64_t kMiB = 1024u * 1024u;

// Stolen memory with one block: the CFB is only reached under the FBC instance lock.
struct OneBlockStolen final : IFbcStolenMemory {
  uint32_t live = 0, allocations = 0;
  uint64_t stolen_size() const override { return 64 * kMiB; }
  bool allocate(uint64_t bytes, uint64_t, uint64_t end, uint64_t* offset) override {
    if (live != 0 || 1 * kMiB + bytes > end) return false;
    *offset = 1 * kMiB;
    ++live, ++allocations;
    return true;
  }
  void release(uint64_t) override { --live; }
};

FbcPlane plane_1080p() {
  FbcPlane p;
  p.width = 1920, p.height = 1080;
  p.stride_bytes = 7680;
  p.modifier = Modifier::XTiled;
  p.max_plane_width = 5120;
  return p;
}

void test_threads() {
  DisplayInfo info;
  info.platform = Platform::TigerLake;
  info.version = 12;
  info.pipe_mask = 0xF;
  info.transcoder_mask = 0x0F;
  info.fbc_mask = 0x1;
  info.stepping.letter = 'C';
  RegisterModel r("mmio", 0x200000);
  OneBlockStolen stolen;
  const FbcConditions c;
  const FbcPlane p = plane_1080p();
  FbcPlane taller = p;
  taller.height = 2160;

  constexpr uint32_t kUnderruns = 400;
  std::atomic<bool> may_clear{false}, done{false};
  std::atomic<uint32_t> on_after_report{0}, enabled{0}, bad_status{0};
  IntelDisplaySklFbc fbc(r, info, stolen, 0, nullptr);

  std::thread commit([&] {
    uint32_t i = 0;
    while (!done.load()) {
      const FbcStatus s = fbc.enable((i & 1u) ? taller : p, c);
      if (s == FbcStatus::Ok) enabled.fetch_add(1);
      else if (s != FbcStatus::UnderrunBlocked) bad_status.fetch_add(1);
      (void)fbc.flip(p);
      fbc.nuke();
      if (i % 7 == 0) fbc.disable();
      if (may_clear.load()) {
        fbc.clear_underrun();
        may_clear.store(false);
      }
      ++i;
    }
    fbc.disable();
  });

  std::thread irq([&] {
    for (uint32_t n = 0; n < kUnderruns; ++n) {
      fbc.underrun();
      // The report has returned: nothing may switch FBC on until the commit clears the underrun.
      for (int k = 0; k < 20; ++k) {
        if (r.peek(reg::IlkDpfcControl(0)) & IntelDisplaySklFbc::kCtlEnable) on_after_report.fetch_add(1);
        if (!fbc.blocked_by_underrun()) on_after_report.fetch_add(1);
        std::this_thread::yield();
      }
      may_clear.store(true);
      while (may_clear.load()) std::this_thread::yield();
    }
    done.store(true);
  });

  irq.join();
  commit.join();
  CHECK(on_after_report.load() == 0);
  CHECK(bad_status.load() == 0);
  CHECK(enabled.load() > 0);
  CHECK(stolen.live == 0 && !fbc.allocated());
  CHECK(!(r.peek(reg::IlkDpfcControl(0)) & IntelDisplaySklFbc::kCtlEnable));
}

}  // namespace

int main() {
  test_threads();
  if (g_failed) {
    printf("IntelDisplaySklFbcThreadsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklFbcThreadsTest: all passed\n");
  return 0;
}
