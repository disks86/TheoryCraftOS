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

// Vc6V3dUapi with real threads (HostThreads, so the device has its interrupt work and housekeeping threads): two files, each used by two
// threads at once, sharing one buffer through PRIME import; every thread makes and closes buffers and syncobjs, submits CL and TFU jobs on its
// own buffers and the shared one, waits on them with WAIT_BO and syncobjs, and reads parameters; a fifth thread opens and closes files with
// jobs still running. Under ASan this checks the buffers' lifetimes across files, jobs and handles.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeVc6V3dGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dUapi.hpp"

using namespace hardware::vc6_v3d;
using namespace hardware::vc6_v3d::uapi;
using drivertest::FakeVc6V3dBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

class UserMemory final : public IVc6V3dUserMemory {
 public:
  static constexpr uint64_t kBase = 0x7f0000000000ull;
  bool read(uint64_t address, ByteView out) override {
    if (address < kBase || address - kBase + out.size() > bytes_.size()) return false;
    if (out.size()) memcpy(out.data(), bytes_.data() + (address - kBase), out.size());
    return true;
  }
  bool write(uint64_t address, ConstByteView in) override {
    if (address < kBase || address - kBase + in.size() > bytes_.size()) return false;
    if (in.size()) memcpy(bytes_.data() + (address - kBase), in.data(), in.size());
    return true;
  }
  uint64_t put(const std::vector<uint32_t>& values) {
    memcpy(bytes_.data(), values.data(), 4 * values.size());
    return kBase;
  }

 private:
  std::vector<uint8_t> bytes_ = std::vector<uint8_t>(4096);
};

template <class T>
int32_t call(Vc6V3dFile& f, uint32_t nr, T& argument, UserMemory& user) {
  return f.ioctl(nr, bytes_of(argument), user);
}

void run(uint32_t version) {
  FakeVc6V3dBoard board(version);
  Vc6V3dDevice device;
  CHECK(device.start(board.config(chip_for(board.device))) == Vc6V3dDevice::StartError::None);
  CHECK(device.threaded());
  Vc6V3dDrm drm(board.arena, device);
  UniquePointer<Vc6V3dFile> files[2] = {drm.open(true), drm.open(true)};
  UserMemory setup;
  CreateBo shared = {16384, 0, 0, 0};
  CHECK(call(*files[0], kIoctlCreateBo, shared, setup) == 0);
  uint32_t shared_handle[2] = {shared.handle, 0};
  CHECK(files[1]->import_buffer(files[0]->lookup(shared.handle), &shared_handle[1]) == 0);

  constexpr uint32_t kRounds = 30;
  std::atomic<uint32_t> submitted{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      Vc6V3dFile& f = *files[t & 1];
      const uint32_t shared_here = shared_handle[t & 1];
      UserMemory user;
      for (uint32_t round = 0; round < kRounds; ++round) {
        CreateBo c = {8192 + 4096 * (round & 3), 0, 0, 0};
        if (call(f, kIoctlCreateBo, c, user) != 0) {
          CHECK(false);
          continue;
        }
        uint32_t out = 0;
        CHECK(f.syncobj_create(0, &out) == 0);
        if ((round & 1) == 0) {
          SubmitCl s = {};
          s.rcl_start = c.offset;
          s.rcl_end = c.offset + 64;
          s.bo_handles = user.put({c.handle, shared_here});
          s.bo_handle_count = 2;
          s.out_sync = out;
          s.flags = (round & 2) ? kSubmitClFlushCache : 0;
          CHECK(call(f, kIoctlSubmitCl, s, user) == 0);
        } else {
          SubmitTfu s = {};
          s.bo_handles[0] = c.handle;
          s.bo_handles[1] = shared_here;
          s.out_sync = out;
          CHECK(call(f, kIoctlSubmitTfu, s, user) == 0);
        }
        submitted.fetch_add(1);
        if (round % 3 == 0) {
          WaitBo w = {c.handle, 0, 2'000'000'000ull};
          CHECK(call(f, kIoctlWaitBo, w, user) == 0);
        } else if (round % 3 == 1) {
          CHECK(f.syncobj_wait(out, 2'000'000'000ull) == 0);
        }
        // Closed while the job may still run: the job keeps the buffer.
        CHECK(f.close_handle(c.handle) == 0);
        CHECK(f.syncobj_destroy(out) == 0);
        GetParam g = {kParamContextResetCounter, 0, 0};
        CHECK(call(f, kIoctlGetParam, g, user) == 0 && g.value == 0);
      }
    });
  }
  threads.emplace_back([&] {
    UserMemory user;
    for (uint32_t round = 0; round < 10; ++round) {
      UniquePointer<Vc6V3dFile> f = drm.open(true);
      CreateBo c = {4096, 0, 0, 0};
      CHECK(call(*f, kIoctlCreateBo, c, user) == 0);
      SubmitTfu s = {};
      s.bo_handles[0] = c.handle;
      CHECK(call(*f, kIoctlSubmitTfu, s, user) == 0);
      f.reset();   // closes with the job possibly still queued
    }
  });
  for (std::thread& th : threads) th.join();
  CHECK(submitted.load() == 4 * kRounds);
  WaitBo w = {shared.handle, 0, 5'000'000'000ull};
  UserMemory user;
  CHECK(call(*files[0], kIoctlWaitBo, w, user) == 0);
  CHECK(board.gpu.violations().empty());
  files[0].reset();
  files[1].reset();
  device.stop();
}

}  // namespace

int main() {
  run(42);
  run(71);
  if (g_failed) {
    printf("Vc6V3dUapiThreadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dUapiThreadTest: all passed\n");
  return 0;
}
