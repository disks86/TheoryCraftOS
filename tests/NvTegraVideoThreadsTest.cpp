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

// Host test of the NVDEC video device with real threads (tests/HostThreads.cpp) and host1x interrupts: several decoders on several threads at once
// share the engine (the link serializes the jobs) and each must still give back exactly the CPU decoder's frames; then the device is shut down while
// decoders on other threads are in the middle of their streams: every thread must come to a stop (its packets refused), every session's hardware is
// given back, and the decoders can be destroyed afterwards.
//
// Run: tests/run_host_tests.sh NvTegraVideoThreadsTest
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "FakeNvTegraNvdec.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideo.hpp"
#include "Hardware/VideoCodec/Software/Mpeg2.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> read_file(const char* path) {
  std::vector<uint8_t> data;
  FILE* f = fopen(path, "rb");
  if (!f) return data;
  uint8_t buffer[4096];
  size_t n;
  while ((n = fread(buffer, 1, sizeof(buffer), f)) > 0) data.insert(data.end(), buffer, buffer + n);
  fclose(f);
  return data;
}

std::vector<std::vector<uint8_t>> packets_of(const std::vector<uint8_t>& s) {
  std::vector<std::vector<uint8_t>> out;
  size_t start = 0;
  bool seen = false;
  for (size_t i = 0; i + 3 < s.size(); ++i) {
    if (s[i] == 0 && s[i + 1] == 0 && s[i + 2] == 1 && s[i + 3] == 0) {
      if (seen) {
        out.emplace_back(s.begin() + long(start), s.begin() + long(i));
        start = i;
      }
      seen = true;
    }
  }
  if (start < s.size()) out.emplace_back(s.begin() + long(start), s.end());
  return out;
}

std::vector<uint8_t> bytes_of_frame(const VideoFrame& f) {
  std::vector<uint8_t> out;
  for (uint32_t p = 0; p < f.format.plane_count(); ++p) {
    const uint32_t rows = f.format.plane_height(p), bytes = f.format.plane_stride(p);
    for (uint32_t y = 0; y < rows; ++y) out.insert(out.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + bytes);
  }
  return out;
}

struct HeapAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t a = alignment < 16 ? 16 : alignment;
    return aligned_alloc(a, (size + a - 1) / a * a);
  }
  void deallocate(void* p) override { free(p); }
};

// Decodes the packets; false when a packet was refused (the device went away).
bool decode(IVideoDecoder& d, const std::vector<std::vector<uint8_t>>& packets, std::vector<std::vector<uint8_t>>* frames) {
  VideoFrame f;
  for (const std::vector<uint8_t>& p : packets) {
    VideoPacket packet;
    packet.data = ConstByteView(p.data(), p.size());
    for (;;) {
      const SubmitResult r = d.submit(packet);
      if (r == SubmitResult::Invalid) return false;
      if (r == SubmitResult::Accepted) break;
      while (d.receive(&f)) frames->push_back(bytes_of_frame(f));
    }
    while (d.receive(&f)) frames->push_back(bytes_of_frame(f));
  }
  d.flush();
  while (d.receive(&f)) frames->push_back(bytes_of_frame(f));
  return true;
}

class CountingEngine final : public INvTegraEngine {
 public:
  int get() override {
    users.fetch_add(1);
    return 0;
  }
  void put() override { users.fetch_sub(1); }
  std::atomic<int> users{0};
};

struct Rig {
  FakeNvTegraBoard board;
  FakeNvTegraNvdec nvdec;
  NvTegraHost1x host1x;
  CountingEngine power;
  NvTegraVideoDevice device;
  bool started = false;

  explicit Rig(NvTegraSoc soc) : board(soc), nvdec(board.host1x, board.arena) {
    NvTegraNvdecLink::Config c;
    c.host1x = &host1x;
    c.client.host1x_class = host1x_class::kNvDec;
    c.client.engine = &power;
    c.allocator = &board.arena;
    started = host1x.start(board.config()) == NvTegraHost1x::StartError::None && device.start(c);
  }
  UniquePointer<IVideoDecoder> decoder() {
    DecoderConfig config;
    config.codec = VideoCodec::Mpeg2;
    config.output = PixelFormat::I420;
    return device.create_decoder(config);
  }
};

void test_parallel_sessions() {
  const std::vector<std::vector<uint8_t>> packets = packets_of(read_file("tests/data/mpeg2_ibp.m2v"));
  CHECK(!packets.empty());
  NvdecReferenceObserver observer;
  std::vector<std::vector<uint8_t>> reference;
  {
    HeapAllocator heap;
    Mpeg2Decoder cpu(heap);
    cpu.set_frame_observer(&observer);
    VideoFrame f;
    for (const std::vector<uint8_t>& p : packets) {
      (void)cpu.decode(ConstByteView(p.data(), p.size()), 0);
      while (cpu.receive(&f)) reference.push_back(bytes_of_frame(f));
    }
    cpu.flush();
    while (cpu.receive(&f)) reference.push_back(bytes_of_frame(f));
  }
  Rig rig(NvTegraSoc::Tegra186);
  CHECK(rig.started);
  rig.nvdec.reference = &observer.pictures;
  constexpr int kThreads = 4;
  std::vector<UniquePointer<IVideoDecoder>> decoders;
  for (int i = 0; i < kThreads; ++i) decoders.push_back(rig.decoder());
  bool all = true;
  for (const UniquePointer<IVideoDecoder>& d : decoders) all &= d.get() != nullptr;
  CHECK(all);
  if (!all) return;
  std::vector<std::vector<std::vector<uint8_t>>> frames(kThreads);
  std::vector<std::thread> threads;
  for (int i = 0; i < kThreads; ++i) threads.emplace_back([&, i] { CHECK(decode(*decoders[i], packets, &frames[i])); });
  for (std::thread& t : threads) t.join();
  for (int i = 0; i < kThreads; ++i) CHECK(frames[i] == reference);
  CHECK(rig.nvdec.executes == kThreads * observer.pictures.size());
  for (const std::string& v : rig.nvdec.violations) printf("  NVDEC model: %s\n", v.c_str());
  CHECK(rig.nvdec.violations.empty() && rig.board.host1x.violations().empty());
  decoders.clear();
  CHECK(rig.power.users.load() == 0 && rig.device.sessions() == 0);
}

void test_shutdown_race() {
  const std::vector<std::vector<uint8_t>> packets = packets_of(read_file("tests/data/mpeg2_ipp.m2v"));
  for (int round = 0; round < 3; ++round) {
    Rig rig(NvTegraSoc::Tegra210);
    CHECK(rig.started);
    rig.nvdec.skip_checks = true;   // (the streams repeat: no reference to compare with)
    constexpr int kThreads = 3;
    std::vector<UniquePointer<IVideoDecoder>> decoders;
    for (int i = 0; i < kThreads; ++i) decoders.push_back(rig.decoder());
    bool all = true;
    for (const UniquePointer<IVideoDecoder>& d : decoders) all &= d.get() != nullptr;
    CHECK(all);
    if (!all) return;
    std::atomic<int> stopped{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < kThreads; ++i) {
      threads.emplace_back([&, i] {
        std::vector<std::vector<uint8_t>> frames;
        for (int loop = 0; loop < 1000; ++loop) {
          frames.clear();
          if (!decode(*decoders[i], packets, &frames)) break;
        }
        stopped.fetch_add(1);
      });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20 + 15 * round));
    rig.device.shutdown();
    for (std::thread& t : threads) t.join();
    CHECK(stopped.load() == kThreads && !rig.device.running());
    CHECK(rig.power.users.load() == 0);
    // Every channel is free again.
    std::vector<NvTegraChannel*> taken;
    while (NvTegraChannel* c = rig.host1x.acquire_channel()) taken.push_back(c);
    CHECK(taken.size() == rig.host1x.channel_count());
    for (NvTegraChannel* c : taken) rig.host1x.release_channel(c);
    decoders.clear();
    for (const std::string& v : rig.nvdec.violations) {
      if (v.find("outside device memory") != std::string::npos) {
        printf("FAILED: %s\n", v.c_str());
        ++g_failed;
      }
    }
    CHECK(rig.board.host1x.violations().empty());
  }
}

}  // namespace

int main() {
  test_parallel_sessions();
  test_shutdown_race();
  if (g_failed.load()) {
    printf("NvTegraVideoThreadsTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("NvTegraVideoThreadsTest: all passed\n");
  return 0;
}
