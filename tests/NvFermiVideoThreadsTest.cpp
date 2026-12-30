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

// NvFermiVideoCodec's shared state from several threads at once (tests/HostThreads.cpp: real threads), against the board of
// FakeNvFermiGpu.hpp with the video engines of FakeNvFermiVp.hpp:
//  - three engines, each on its own thread, open, decode pictures and read them back at the same time: every picture of every thread is
//    decoded on its own channel with its own tag, nothing is lost or mixed, every buffer goes back;
//  - a detach while the threads decode: each thread's next call fails (Detached), the memory of every open engine goes back exactly once,
//    and the engines close cleanly afterwards.
#include <stdio.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiGpu.hpp"
#include "FakeNvFermi3d.hpp"
#include "FakeNvFermiVp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVideo.hpp"

using namespace hardware;
using namespace hardware::nv_fermi;
using nvfermitest::FakeFermiBar1Window;
using nvfermitest::FakeFermiBoard;
using nvfermitest::FakeFermiVp;

namespace {

std::vector<uint8_t> pattern(uint32_t n, uint8_t seed) {
  std::vector<uint8_t> v(n);
  for (uint32_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 7);
  return v;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

struct Rig {
  Rig() : board(0xd9, 0x1040) {   // GF119 (VP5): no vuc files
    board.with_engines();
    board.host.device = &device;
    config = board.device_config();
    const char* const suffix[4] = {"084", "085d", "085c", "086"};
    for (uint32_t i = 0; i < 4; ++i) {
      names[i] = std::string("nouveau/nvd9_fuc") + suffix[i];
      images[i] = {StringView(names[i].c_str()), view(blobs[i])};
    }
    config.firmware = &firmware;
    vp.install();
  }
  FakeFermiBoard board;
  NvFermiDevice device{board.arena, board.bar0, board.time};
  std::string names[4];
  std::vector<uint8_t> blobs[4] = {pattern(0x300, 0x10), pattern(0x80, 0x20), pattern(0x200, 0x30), pattern(0x180, 0x40)};
  driver::MemoryFirmwareSource::Image images[4];
  driver::MemoryFirmwareSource firmware{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 4)};
  NvFermiDeviceConfig config;
  FakeFermiVp vp{board};
  FakeFermiBar1Window window{board, device};
  NvFermiVideoCodec codec{board.arena, device, window};
};

NvFermiVdConfig vd_config() {
  NvFermiVdConfig c;
  c.bar1_start = kNvfBar1Window + kNvfScanoutBytes;
  c.bar1_bytes = 32ull << 20;
  c.wait_us = 2'000'000;
  return c;
}

constexpr uint32_t kThreads = 3;
std::atomic<uint32_t> g_progress{0};   // pictures decoded by all threads
constexpr uint32_t kPictures = 12;

// One thread's work: its engine, `kPictures` pictures whose slice bytes give each a distinct tag, each read back and checked.
struct Worker {
  explicit Worker(NvFermiVideoCodec& codec) : engine(codec.shared()) {}
  NvFermiVdEngine engine;
  uint32_t decoded = 0, wrong = 0, failed = 0;
  NvFermiVdFailure last = NvFermiVdFailure::None;
  void run(uint32_t index, std::atomic<uint32_t>* ready, std::atomic<bool>* go, bool stop_on_failure) {
    const bool opened = engine.open(NvFermiVpCodec::H264, 64, 32, 2, ConstByteView(), 0);
    ready->fetch_add(1);
    while (!go->load()) std::this_thread::yield();
    if (!opened) {
      ++failed;
      last = engine.failure();
      return;
    }
    NvFermiVpH264Picture p;
    for (uint32_t k = 0; k < kPictures; ++k) {
      std::vector<uint8_t> slice = pattern(64 + index * 16 + k, static_cast<uint8_t>(index * 40 + k));
      uint32_t tag = 1;
      for (uint8_t b : slice) tag += b;
      const ConstByteView one[1] = {view(slice)};
      NvFermiVdPicture job;
      job.slices = ArrayView<const ConstByteView>(one, 1);
      job.add_start_codes = true;
      job.h264 = &p;
      job.target_slot = static_cast<uint8_t>(k % 3);
      if (!engine.decode(job)) {
        ++failed;
        last = engine.failure();
        if (stop_on_failure && engine.lost()) return;
        continue;
      }
      uint8_t row[16];
      if (!engine.read_row(0, 7, 4, ByteView(row, 16))) {
        // (a detach between the decode and the read: the picture is gone with the engine)
        if (stop_on_failure && engine.detached()) {
          ++failed;
          last = NvFermiVdFailure::Detached;
          return;
        }
        ++wrong;
        continue;
      }
      if (row[0] != static_cast<uint8_t>(tag + 4 + 21) || row[15] != static_cast<uint8_t>(tag + 19 + 21)) ++wrong;
      ++decoded;
      g_progress.fetch_add(1);
      std::this_thread::yield();
    }
  }
};

void parallel_sessions() {
  Rig rig;
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
  CHECK(rig.device.engines_up().video == 7);
  CHECK(rig.codec.initialize(vd_config()));
  const uint64_t vram_before = rig.device.vram_in_use();
  std::vector<UniquePointer<Worker>> workers;
  for (uint32_t i = 0; i < kThreads; ++i) workers.push_back(UniquePointer<Worker>::make(rig.board.arena, rig.codec));
  std::atomic<uint32_t> ready{0};
  std::atomic<bool> go{false};
  std::vector<std::thread> threads;
  for (uint32_t i = 0; i < kThreads; ++i) threads.emplace_back([&, i] { workers[i]->run(i, &ready, &go, false); });
  while (ready.load() < kThreads) std::this_thread::yield();
  go.store(true);
  for (std::thread& t : threads) t.join();
  uint32_t total = 0;
  for (const auto& w : workers) {
    CHECK(w->decoded == kPictures && w->wrong == 0 && w->failed == 0);
    total += w->decoded;
  }
  CHECK(rig.vp.errors == 0 && rig.vp.out_of_order == 0 && rig.vp.runs.size() == total);
  // Each channel's runs are its own engine's, in its own order.
  for (const auto& w : workers) {
    uint32_t sequence = 0;
    for (const auto& r : rig.vp.runs) {
      if (r.channel != w->engine.channel()) continue;
      CHECK(r.sequence == sequence + 1);
      sequence = r.sequence;
    }
    CHECK(sequence == kPictures);
  }
  workers.clear();
  CHECK(rig.device.vram_in_use() == vram_before);
}

void detach_while_decoding() {
  g_progress.store(0);
  Rig rig;
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
  CHECK(rig.codec.initialize(vd_config()));
  const uint64_t vram_before = rig.device.vram_in_use();
  std::vector<UniquePointer<Worker>> workers;
  for (uint32_t i = 0; i < kThreads; ++i) workers.push_back(UniquePointer<Worker>::make(rig.board.arena, rig.codec));
  std::atomic<uint32_t> ready{0};
  std::atomic<bool> go{false};
  std::vector<std::thread> threads;
  for (uint32_t i = 0; i < kThreads; ++i) threads.emplace_back([&, i] { workers[i]->run(i, &ready, &go, true); });
  while (ready.load() < kThreads) std::this_thread::yield();
  go.store(true);
  // Let some pictures through, then take the device away.
  while (g_progress.load() < 4) std::this_thread::yield();
  rig.codec.detach();
  const uint64_t after_detach = rig.device.vram_in_use();
  for (std::thread& t : threads) t.join();
  CHECK(after_detach == vram_before);
  for (const auto& w : workers) {
    CHECK(w->wrong == 0);
    CHECK(w->decoded + w->failed >= 1);
    if (w->decoded < kPictures) CHECK(w->last == NvFermiVdFailure::Detached);
    CHECK(w->engine.detached() && !w->engine.is_open());
  }
  workers.clear();
  CHECK(rig.device.vram_in_use() == vram_before);
}

}  // namespace

int main() {
  parallel_sessions();
  detach_while_decoding();
  return nvfermitest::report("NvFermiVideoThreadsTest");
}
