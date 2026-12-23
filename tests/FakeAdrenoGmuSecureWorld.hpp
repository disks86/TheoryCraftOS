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

// Host tests only: the services the Adreno GMU unit takes from outside (AdrenoGmu/AdrenoGmuSecureWorld.hpp, AdrenoGmuLlc.hpp), written from
// docs/Hardware/Qualcomm/AdrenoGmu.md sections 8.2, 8.6, 9.5 and 15.9:
//
// - FakeAdrenoGmuSecureWorld: the SCM services (PAS readiness, the zap load-and-start of PAS 13, the GPU init-registers call, the aperture call),
//   each with a programmable answer, every call logged;
// - FakeAdrenoGmuGpuMemory: read-only GPU buffers backed by host vectors at increasing GPU addresses, with an allocation failure on demand;
// - FakeAdrenoGmuLlcc: the LLCC slices with their SCIDs, activation failures and an activation count per slice.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuLlc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"

namespace drivertest {

class FakeAdrenoGmuSecureWorld final : public hardware::adreno_gmu::IAdrenoGmuSecureWorld {
 public:
  using Status = hardware::adreno_gmu::SecureStatus;
  bool is_present = true;
  Status pas = Status::Ok, load = Status::Ok, init_registers = Status::Ok, aperture = Status::Ok;
  std::vector<std::string> calls;   // "pas_ready", "load 13 qcom/x.mbn direct", "init 0x9", "aperture 0"

  bool present() const override { return is_present; }
  Status pas_ready() override {
    calls.push_back("pas_ready");
    return pas;
  }
  Status load_and_start(uint32_t pas_id, StringView name, bool direct) override {
    calls.push_back("load " + std::to_string(pas_id) + " " + std::string(name.data(), name.size()) + (direct ? " direct" : " loader"));
    return load;
  }
  Status gpu_init_registers(uint32_t request) override {
    char text[32];
    snprintf(text, sizeof(text), "init 0x%x", request);
    calls.push_back(text);
    return init_registers;
  }
  Status set_gpu_aperture(uint32_t bank) override {
    calls.push_back("aperture " + std::to_string(bank));
    return aperture;
  }
};

class FakeAdrenoGmuGpuMemory final : public hardware::adreno_gmu::IAdrenoGmuGpuMemory {
 public:
  uint32_t fail_at = ~0u;   // the allocation with this index (from 0) fails
  uint32_t allocations = 0, releases = 0;
  std::map<uint64_t, std::vector<uint8_t>> buffers;   // by GPU address

  std::map<uint64_t, std::string> kinds;              // by GPU address: "ro", "rw" or "priv"

  bool allocate_read_only(uint64_t bytes, hardware::adreno_gmu::GpuBuffer* out) override { return allocate(bytes, "ro", out); }
  bool allocate_writable(uint64_t bytes, bool privileged, hardware::adreno_gmu::GpuBuffer* out) override {
    return allocate(bytes, privileged ? "priv" : "rw", out);
  }
  bool allocate(uint64_t bytes, const char* kind, hardware::adreno_gmu::GpuBuffer* out) {
    if (allocations++ == fail_at) return false;
    const uint64_t address = next_;
    next_ += (bytes + 0xfff) & ~uint64_t{0xfff};
    std::vector<uint8_t>& memory = buffers[address];
    memory.assign(bytes, 0xee);
    kinds[address] = kind;
    out->host = ByteView(memory.data(), memory.size());
    out->gpu_address = address;
    return true;
  }
  void release(const hardware::adreno_gmu::GpuBuffer& buffer) override {
    ++releases;
    buffers.erase(buffer.gpu_address);
    kinds.erase(buffer.gpu_address);
  }

 private:
  uint64_t next_ = 0x1'0000'0000;
};

class FakeAdrenoGmuLlcc final : public hardware::adreno_gmu::IAdrenoGmuLlcc {
 public:
  using Slice = hardware::adreno_gmu::LlcSlice;
  std::map<Slice, uint32_t> scids;   // slices the SoC has, with their SCIDs
  std::map<Slice, int> active;       // activation count per slice

  bool activate(Slice slice, uint32_t* scid) override {
    auto it = scids.find(slice);
    if (it == scids.end()) return false;
    ++active[slice];
    *scid = it->second;
    return true;
  }
  void deactivate(Slice slice) override { --active[slice]; }
  bool none_active() const {
    for (const auto& entry : active)
      if (entry.second != 0) return false;
    return true;
  }
};

}  // namespace drivertest
