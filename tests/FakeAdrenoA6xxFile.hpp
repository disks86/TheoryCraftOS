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

// Models for the AdrenoA6xxFile tests: the device (IAdrenoA6xxFileHost with real per-process AdrenoCsAddressSpaces over a DmaArena, the MSM
// parameters through adreno_cs::uapi::get_param, submits recorded and their fences signalled by the test), the process's memory and its sync
// files and syncobjs.
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFile.hpp"

namespace fake_a6xx_file {

using namespace hardware;
using namespace hardware::adreno_a6xx;
using adreno_cs::uapi::Err;

struct RecordedJob {
  std::vector<adreno_cs::SubmitCmd> cmds;
  uint32_t context_id = 0;
  bool has_pagetable = false;
  uint64_t ttbr0 = 0;
  bool sysprof = false;
  uint64_t fence = 0;
};

class Host final : public IAdrenoA6xxFileHost, public adreno_cs::uapi::IParamSource {
 public:
  explicit Host(drivertest::DmaArena& arena) : arena_(arena) {}

  Properties props;
  adreno_cs::uapi::DeviceInfo device;
  std::vector<RecordedJob> jobs;
  GpuStatus next_status = GpuStatus::Ok;   // what submit() answers (Ok writes the job)
  uint32_t busy_answers = 0;               // that many QueueFull answers before next_status
  uint32_t submit_calls = 0;
  uint64_t now = 1'000'000'000;            // monotonic ns
  int32_t holds = 0;
  uint32_t spaces_open = 0;
  bool refuse_space = false;
  driver::FenceTimeline line;

  Properties properties() const override { return props; }
  [[nodiscard]] Err get_param(const adreno_cs::uapi::ParamArgs& args, const adreno_cs::uapi::FileState& file, uint64_t* value) override {
    return adreno_cs::uapi::get_param(args, device, file, *this, value);
  }
  [[nodiscard]] adreno_cs::VmStatus open_process_space(adreno_cs::uapi::FileState& file, UniquePointer<adreno_cs::AdrenoCsAddressSpace>* out) override {
    if (refuse_space) return adreno_cs::VmStatus::OutOfMemory;
    if (file.vm_exists) return adreno_cs::VmStatus::BadArgument;
    auto space = UniquePointer<adreno_cs::AdrenoCsAddressSpace>::make(arena_, arena_, adreno_cs::SpaceKind::Process, 48, false, false, file.vm_bind_mode);
    if (!space || !space->initialize()) return adreno_cs::VmStatus::OutOfMemory;
    file.vm_exists = true;
    file.per_process_vm = true;
    file.va_start = space->range().start;
    file.va_size = space->range().bytes;
    ++spaces_open;
    *out = static_cast<UniquePointer<adreno_cs::AdrenoCsAddressSpace>&&>(space);
    return adreno_cs::VmStatus::Ok;
  }
  void close_process_space(UniquePointer<adreno_cs::AdrenoCsAddressSpace>& space) override {
    if (space) --spaces_open;
    space = UniquePointer<adreno_cs::AdrenoCsAddressSpace>();
  }
  [[nodiscard]] GpuStatus submit(const AdrenoA6xxSubmission& job, uint64_t* fence) override {
    ++submit_calls;
    if (busy_answers) {
      --busy_answers;
      return GpuStatus::QueueFull;
    }
    if (next_status != GpuStatus::Ok) return next_status;
    RecordedJob r;
    r.cmds.assign(job.cmds.begin(), job.cmds.end());
    r.context_id = job.context_id;
    r.has_pagetable = job.has_pagetable;
    r.ttbr0 = job.ttbr0;
    r.sysprof = job.sysprof;
    r.fence = line.create();
    *fence = r.fence;
    jobs.push_back(r);
    return GpuStatus::Ok;
  }
  // The test signals fences itself; a wait of a second or more stands for "the GPU finishes everything" (the destructor's wait).
  [[nodiscard]] driver::FenceStatus wait(uint64_t fence, uint64_t timeout_us) override {
    __atomic_add_fetch(&waits, 1u, __ATOMIC_RELAXED);   // (several threads wait at once in the threaded test)
    __atomic_store_n(&last_timeout_us, timeout_us, __ATOMIC_RELAXED);
    if (timeout_us >= 1'000'000 && !line.finished(fence)) line.signal(line.last_created());
    return line.wait(fence, 0);
  }
  driver::FenceTimeline& timeline() override { return line; }
  uint64_t monotonic_ns() override { return now; }
  void hold_awake(bool hold) override { holds += hold ? 1 : -1; }
  AdrenoA6xxPerfcntrs* perfcntrs() override { return counters; }
  AdrenoA6xxPerfcntrs* counters = nullptr;   // PERFCNTR_CONFIG answers ENXIO without

  [[nodiscard]] bool read_always_on(uint64_t* value) override {
    *value = 0x1234;
    return true;
  }
  uint64_t global_faults() override { return 0; }
  uint64_t suspends() override { return 0; }

  uint32_t waits = 0;
  uint64_t last_timeout_us = 0;

 private:
  drivertest::DmaArena& arena_;
};

// The process's memory: [kBase, kBase + size).
class User final : public IAdrenoA6xxUserMemory {
 public:
  static constexpr uint64_t kBase = 0x7000'0000;
  explicit User(uint64_t bytes = 1 << 20) : memory(bytes, 0) {}
  std::vector<uint8_t> memory;
  uint32_t reads = 0;

  uint64_t address(uint64_t offset) const { return kBase + offset; }
  uint8_t* at(uint64_t address) { return memory.data() + (address - kBase); }
  [[nodiscard]] bool read(uint64_t address, ByteView out) override {
    __atomic_add_fetch(&reads, 1u, __ATOMIC_RELAXED);
    if (address < kBase || address - kBase > memory.size() || out.size() > memory.size() - (address - kBase)) return false;
    memcpy(out.data(), at(address), out.size());
    return true;
  }
  [[nodiscard]] bool write(uint64_t address, ConstByteView in) override {
    if (address < kBase || address - kBase > memory.size() || in.size() > memory.size() - (address - kBase)) return false;
    memcpy(at(address), in.data(), in.size());
    return true;
  }
  void put32(uint64_t address, uint32_t v) { memcpy(at(address), &v, 4); }
  void put64(uint64_t address, uint64_t v) { memcpy(at(address), &v, 8); }
  uint32_t get32(uint64_t address) {
    uint32_t v;
    memcpy(&v, at(address), 4);
    return v;
  }
};

class Sync final : public IAdrenoA6xxSync {
 public:
  std::map<int32_t, bool> fence_fds;                 // fd -> exists
  std::map<uint32_t, uint64_t> syncobjs;            // handle -> attached device fence (0: none)
  std::vector<std::pair<int32_t, uint64_t>> waited_fds;
  std::vector<std::pair<uint32_t, uint64_t>> waited_syncobjs, signalled;
  std::vector<uint32_t> resets;
  std::vector<uint64_t> exported;
  int32_t next_fd = 40;
  Err export_error = Err::Ok;

  [[nodiscard]] Err wait_fence_fd(int32_t fd) override {
    if (!fence_fds.count(fd)) return Err::Inval;
    waited_fds.push_back({fd, 0});
    return Err::Ok;
  }
  [[nodiscard]] Err wait_syncobj(uint32_t handle, uint64_t point) override {
    auto it = syncobjs.find(handle);
    if (it == syncobjs.end()) return Err::NoEnt;
    if (it->second == 0) return Err::Inval;
    waited_syncobjs.push_back({handle, point});
    return Err::Ok;
  }
  [[nodiscard]] Err find_syncobj(uint32_t handle) override { return syncobjs.count(handle) ? Err::Ok : Err::NoEnt; }
  void reset_syncobj(uint32_t handle) override {
    resets.push_back(handle);
    syncobjs[handle] = 0;
  }
  [[nodiscard]] Err export_fence(driver::FenceTimeline&, uint64_t fence, int32_t* fd) override {
    if (export_error != Err::Ok) return export_error;
    exported.push_back(fence);
    *fd = next_fd++;
    return Err::Ok;
  }
  [[nodiscard]] Err signal_syncobj(uint32_t handle, uint64_t point, driver::FenceTimeline&, uint64_t fence) override {
    signalled.push_back({handle, point});
    syncobjs[handle] = fence ? fence : 1;
    return Err::Ok;
  }
  // PERFCNTR_CONFIG streams: the descriptor's owner and stream id.
  [[nodiscard]] Err open_perf_stream(AdrenoA6xxPerfcntrs& owner, uint64_t stream, int32_t* fd) override {
    if (stream_error != Err::Ok) return stream_error;
    streams.push_back({&owner, stream});
    *fd = next_fd++;
    return Err::Ok;
  }
  std::vector<std::pair<AdrenoA6xxPerfcntrs*, uint64_t>> streams;
  Err stream_error = Err::Ok;
};

// Little-endian argument structures.
struct Args {
  uint8_t bytes[128] = {};
  ByteView view(uint64_t size) { return ByteView(bytes, size); }
  void put32(uint64_t at, uint32_t v) { memcpy(bytes + at, &v, 4); }
  void put64(uint64_t at, uint64_t v) { memcpy(bytes + at, &v, 8); }
  uint32_t get32(uint64_t at) const {
    uint32_t v;
    memcpy(&v, bytes + at, 4);
    return v;
  }
  uint64_t get64(uint64_t at) const {
    uint64_t v;
    memcpy(&v, bytes + at, 8);
    return v;
  }
};

}  // namespace fake_a6xx_file
