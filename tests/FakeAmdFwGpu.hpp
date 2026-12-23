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

// A fake IAmdFwDevice for the AMD firmware unit's host tests: a RegisterModel as the register BAR, segment bases set by the test (as an IP
// discovery table would give them), an SMN space, HDP flush/invalidate counters, and GPU buffers in host memory whose GPU address is a
// made-up aperture address (VRAM buffers from 0x8000'0000'0000, GTT from 0x4000'0000'0000) so that a test can find a buffer by the address
// the driver wrote into a register.
#pragma once
#include <map>
#include <memory>
#include <tuple>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "RegisterModel.hpp"

namespace amd_fw_test {

using namespace hardware::amd_fw;
using drivertest::EventLog;
using drivertest::RegisterModel;

class FakeAmdFwGpu : public IAmdFwDevice {
 public:
  explicit FakeAmdFwGpu(uint64_t bar_bytes = 0x4000000, EventLog* log = nullptr) : mmio("mmio", bar_bytes, log) {}

  // --- set-up
  void set_segment(Ip ip, uint8_t segment, uint32_t dword_base, uint8_t instance = 0) { segments_[{ip, instance, segment}] = dword_base; }
  // The byte offset of a register, as the driver should compute it.
  uint64_t at(Ip ip, uint8_t segment, uint32_t offset, uint8_t instance = 0) const {
    return 4 * (uint64_t{segments_.at({ip, instance, segment})} + offset);
  }
  std::map<uint32_t, uint32_t> smn;
  std::vector<std::pair<uint32_t, uint32_t>> smn_writes;
  int hdp_flushes = 0, hdp_invalidates = 0;
  uint64_t vram = 16ull << 30;
  int fail_allocations_after = -1;   // the n-th allocation from now (0 = the next) fails; -1 never

  // A buffer by the GPU address the driver handed out (the start of a buffer, or inside one); empty if none.
  ByteView buffer_at(uint64_t gpu_address, uint64_t bytes) {
    for (auto& b : buffers_) {
      if (!b->live) continue;
      if (gpu_address >= b->gpu && gpu_address - b->gpu <= b->bytes.size() && b->bytes.size() - (gpu_address - b->gpu) >= bytes)
        return ByteView(b->bytes.data() + (gpu_address - b->gpu), bytes);
    }
    return ByteView();
  }
  int live_buffers() const {
    int n = 0;
    for (const auto& b : buffers_) n += b->live;
    return n;
  }

  RegisterModel mmio;

  // --- IAmdFwDevice
  hardware::driver::IRegisterSpace& registers() override { return mmio; }
  bool segment_base(Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const override {
    auto it = segments_.find({ip, instance, segment});
    if (it == segments_.end()) return false;
    *dword_base = it->second;
    return true;
  }
  uint32_t smn_read32(uint32_t address) override {
    auto it = smn.find(address);
    return it == smn.end() ? 0 : it->second;
  }
  void smn_write32(uint32_t address, uint32_t value) override {
    smn[address] = value;
    smn_writes.emplace_back(address, value);
  }
  void hdp_flush() override { ++hdp_flushes; }
  void hdp_invalidate() override { ++hdp_invalidates; }
  bool allocate(uint64_t bytes, uint64_t alignment, Placement placement, GpuBuffer* out) override {
    if (fail_allocations_after == 0) {
      fail_allocations_after = -1;
      return false;
    }
    if (fail_allocations_after > 0) --fail_allocations_after;
    if (bytes == 0 || alignment == 0 || (alignment & (alignment - 1))) return false;
    auto b = std::make_unique<Buffer>();
    b->bytes.assign(bytes, 0);
    const bool in_vram = placement != Placement::Gtt;
    uint64_t& next = in_vram ? next_vram_ : next_gtt_;
    next = (next + alignment - 1) & ~(alignment - 1);
    b->gpu = next;
    next += (bytes + 0xFFF) & ~uint64_t{0xFFF};
    b->live = true;
    out->cpu = ByteView(b->bytes.data(), bytes);
    out->gpu_address = b->gpu;
    out->vram_physical = in_vram ? b->gpu - kVramBase : 0;
    out->cookie = buffers_.size();
    out->in_vram = in_vram;
    allocations.push_back({bytes, alignment, placement});
    buffers_.push_back(std::move(b));
    return true;
  }
  void release(GpuBuffer& buffer) override {
    if (!buffer.valid()) return;
    if (buffer.cookie < buffers_.size()) buffers_[buffer.cookie]->live = false;
    buffer = GpuBuffer{};
  }
  uint64_t vram_bytes() const override { return vram; }

  struct Allocation {
    uint64_t bytes, alignment;
    Placement placement;
  };
  std::vector<Allocation> allocations;

  static constexpr uint64_t kVramBase = 0x800000000000ull;
  static constexpr uint64_t kGttBase = 0x400000000000ull;

 private:
  struct Buffer {
    std::vector<uint8_t> bytes;
    uint64_t gpu = 0;
    bool live = false;
  };
  std::map<std::tuple<Ip, uint8_t, uint8_t>, uint32_t> segments_;
  std::vector<std::unique_ptr<Buffer>> buffers_;
  uint64_t next_vram_ = kVramBase + 0x100000, next_gtt_ = kGttBase + 0x100000;
};

}  // namespace amd_fw_test
