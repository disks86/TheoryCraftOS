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

// A board for host tests of the A5xx unit through the driver registry (docs/Hardware/Qualcomm/AdrenoA5xx.md 4, 7, 9): a devicetree-like bus with
// the root node, the GPU node and its SMMU node, the GPU's register model with the multi-ring CP model behind it, an SMMU model whose context bank 0
// the CP's memory accesses go through, the platform's resources, interrupt lines, a virtual clock, DMA memory and the CP firmware files.
//
// Assumptions of the SMMU model (the ARM SMMU-v2 architecture and docs/Hardware/Qualcomm/AdrenoCommandStream.md 5.6 and 9.2, not the driver's code):
//   - SMMU_IDR1 (global space 0, byte 0x004) reads `idr1`: 4 KiB pages, NUMPAGENDXB 1 (four global pages), eight context banks by default, so
//     context bank 0 is at byte 0x4000 of the window.
//   - The CP's accesses are translated by context bank 0 when its SCTLR.M is set, through TTBR0 (no TTBR1: the A5xx space is one table): a
//     VMSAv8-64 4 KiB-granule walk of an input size of 32 bits, three levels (2, 9 and 9 index bits), bit 0 valid, bits 1:0 = 3 a table (or
//     a page at the last level), 1 a block. Output addresses are bits 47:12. Physical addresses are host pointers into the DmaArena (which
//     checks that each one is inside a live device allocation).
//   - TLBSTATUS (bank byte 0x7f4) reads 0 (the sync is done at once) unless `tlb_stuck`.
//   - The SMMU's registers keep their values across its power domain going off (no model of the loss): the test counts the re-programming instead.
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "FakeAdrenoA5xxRingCp.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "RegisterModel.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

namespace drivertest {

class FakeAdrenoA5xxSmmu final : public FakeAdrenoA5xxGpuMemory {
 public:
  static constexpr uint64_t kWindowBytes = 0x10000, kBank0 = 0x4000;
  static constexpr uint64_t kSctlr = 0x000, kTtbr0 = 0x020, kTlbStatus = 0x7f4;

  FakeAdrenoA5xxSmmu(DmaArena& arena, uint32_t idr1 = (1u << 28) | 8) : arena_(arena) {
    window.define(0x004).reset_value(idr1).read_only(~uint64_t{0});
    window.define(kBank0 + kTlbStatus).on_read([this](uint64_t) { return tlb_stuck ? uint64_t{1} : uint64_t{0}; });
  }

  RegisterModel window{"smmu", kWindowBytes};
  bool tlb_stuck = false;
  mutable uint32_t faults = 0;

  bool enabled() const { return (window.peek(kBank0 + kSctlr) & 1) != 0; }
  uint64_t ttbr0() const { return window.peek(kBank0 + kTtbr0) | window.peek(kBank0 + kTtbr0 + 4) << 32; }
  size_t sctlr_writes() const { return window.writes_to(kBank0 + kSctlr).size(); }

  // One page: the physical address behind `iova`, or 0.
  uint64_t walk(uint64_t iova) const {
    if (!enabled() || iova >> 32 != 0) return 0;
    uint64_t table = ttbr0() & 0x0000FFFFFFFFF000ull;
    static constexpr uint32_t kShift[3] = {30, 21, 12};
    static constexpr uint32_t kMask[3] = {0x3, 0x1FF, 0x1FF};
    for (uint32_t level = 0; level < 3; ++level) {
      const uint64_t address = table + ((iova >> kShift[level]) & kMask[level]) * 8;
      if (!arena_.device_range_ok(address, 8)) return 0;
      uint64_t entry = 0;
      memcpy(&entry, reinterpret_cast<const void*>(address), 8);
      if ((entry & 1) == 0) return 0;
      const uint64_t out = entry & 0x0000FFFFFFFFF000ull;
      if (level == 2) return (entry & 3) == 3 ? out : 0;
      if ((entry & 3) == 1) return (out & ~((uint64_t{1} << kShift[level]) - 1)) | (iova & ((uint64_t{1} << kShift[level]) - 1) & ~uint64_t{0xFFF});
      table = out;
    }
    return 0;
  }

  // FakeAdrenoA5xxGpuMemory: the range must be physically contiguous page by page (as the CP models read it in one piece).
  uint8_t* translate(uint64_t iova, uint64_t bytes) const override {
    if (bytes == 0) return nullptr;
    const uint64_t first = walk(iova & ~uint64_t{0xFFF});
    if (first == 0) return ++faults, nullptr;
    const uint64_t last_page = (iova + bytes - 1) & ~uint64_t{0xFFF};
    for (uint64_t page = (iova & ~uint64_t{0xFFF}) + 0x1000, n = 1; page <= last_page; page += 0x1000, ++n)
      if (walk(page) != first + n * 0x1000) return ++faults, nullptr;
    const uint64_t physical = first + (iova & 0xFFF);
    if (!arena_.device_range_ok(physical, bytes)) return ++faults, nullptr;
    return reinterpret_cast<uint8_t*>(physical);
  }

 private:
  DmaArena& arena_;
};

// The machine: `soc` names the root's SoC compatible and the chip the GPU node's.
class FakeAdrenoA5xxBoard {
 public:
  static constexpr uint64_t kGpuBase = 0x00b00000, kGpuBytes = 0x40000, kSmmuBase = 0x00b40000;
  static constexpr uint32_t kIrq = 332, kSmmuPhandle = 20;

  struct Options {
    const char* soc = "qcom,msm8937";
    const char* gpu = "qcom,adreno-505.0";
    const char* smmu = "qcom,msm8937-smmu-v2";
    bool interrupt = true;
    bool firmware = true;
    bool iommus = true;
    uint32_t idr1 = (1u << 28) | 8;
    uint64_t core_rate = 450'000'000;
  };

  FakeAdrenoA5xxBoard() : FakeAdrenoA5xxBoard(Options()) {}
  explicit FakeAdrenoA5xxBoard(const Options& options) : smmu(arena, options.idr1), spaces_(*this) {
    using Kind = hardware::driver::PlatformReferenceKind;
    FakePlatformBus::Device root = FakePlatformBus::make("", "qcom,board");
    root.compatible[1].assign(options.soc);
    root.compatible_count = 2;
    root_index = bus.add(root);
    FakePlatformBus::Device g = FakePlatformBus::make("gpu@b00000", options.gpu);
    g.compatible[1].assign("qcom,adreno");
    g.compatible_count = 2;
    FakePlatformBus::add_range(g, "kgsl_3d0_reg_memory", kGpuBase, kGpuBytes);
    if (options.interrupt) FakePlatformBus::add_interrupt(g, "", kIrq);
    for (const char* c : {"core", "iface", "rbbmtimer", "mem", "mem_iface"}) FakePlatformBus::add_reference(g, Kind::Clock, c, 10, {1});
    FakePlatformBus::add_reference(g, Kind::PowerDomain, "", 11, {0});
    FakePlatformBus::add_reference(g, Kind::Interconnect, "gfx-mem", 12, {0, 1});
    if (options.iommus) FakePlatformBus::add_reference(g, Kind::Iommu, "", kSmmuPhandle, {0});
    gpu_index = bus.add(g);
    FakePlatformBus::Device s = FakePlatformBus::make("iommu@b40000", options.smmu);
    s.phandle = kSmmuPhandle;
    FakePlatformBus::add_range(s, "", kSmmuBase, FakeAdrenoA5xxSmmu::kWindowBytes);
    for (const char* c : {"iface", "bus"}) FakePlatformBus::add_reference(s, Kind::Clock, c, 10, {2});
    FakePlatformBus::add_reference(s, Kind::PowerDomain, "", 11, {1});
    smmu_index = bus.add(s);
    resources.set_rate(bus.at(gpu_index), "core", options.core_rate);
    // The GPU loses its state with its power domain: the CP model starts again from an empty ring.
    resources.observer = [this](const char* call, const hardware::driver::PlatformDevice& device, const std::string&) {
      if (std::string(call) == "power_off" && device.name.equals("gpu@b00000")) cp.power_cycle();
    };
    gpu.define(hardware::adreno_a5xx::reg::byte(hardware::adreno_a5xx::reg::kVbifXinHaltCtrl1)).reset_value(0xF);   // the halt is acknowledged
    names = {"qcom/a530_pm4.fw", "qcom/a530_pfp.fw"};
    data = {cp_file(0x4D000000, 300, false), cp_file(0x50000000, 200, true)};
    if (options.firmware)
      for (size_t i = 0; i < names.size(); ++i)
        images.push_back({StringView(names[i].data(), names[i].size()), ConstByteView(data[i].data(), data[i].size())});
    firmware = hardware::driver::MemoryFirmwareSource(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images.data(), images.size()));
    with_firmware = options.firmware;
  }

  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &spaces_;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = &resources;
    s.firmware = with_firmware ? &firmware : nullptr;
    s.platform = &bus;
    return s;
  }
  const hardware::driver::PlatformDevice& gpu_node() { return bus.at(gpu_index); }
  const hardware::driver::PlatformDevice& smmu_node() { return bus.at(smmu_index); }
  void deliver() {
    if (gpu.peek(hardware::adreno_a5xx::reg::byte(hardware::adreno_a5xx::reg::kRbbmInt0Status)) != 0) (void)lines.raise(kIrq);
  }

  EventLog log;
  DmaArena arena;
  FakeAdrenoA5xxSmmu smmu;
  RegisterModel gpu{"gpu", kGpuBytes};
  FakeAdrenoA5xxRingCp cp{gpu, smmu};
  FakeDriverTime time;
  FakeResourceControl resources{log};
  FakeInterruptLines lines;
  FakePlatformBus bus;
  uint32_t root_index = 0, gpu_index = 0, smmu_index = 0;
  std::vector<std::string> names;
  std::vector<std::vector<uint8_t>> data;
  std::vector<hardware::driver::MemoryFirmwareSource::Image> images;
  hardware::driver::MemoryFirmwareSource firmware{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>()};
  bool with_firmware = true;

 private:
  // A CP file (section 8): a header dword, then the microcode; PFP dwords 0 and 2 say CP_WHERE_AM_I is there.
  static std::vector<uint8_t> cp_file(uint32_t tag, uint32_t dwords, bool where_am_i) {
    std::vector<uint32_t> w{0x00000001};
    for (uint32_t i = 0; i < dwords; ++i) w.push_back(tag | i);
    w[1] = where_am_i ? 0x0000000a : 0x00000005;
    w[3] = where_am_i ? 0x00000001 : 0x00000000;
    std::vector<uint8_t> out;
    for (uint32_t v : w)
      for (uint32_t b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>(v >> (b * 8)));
    return out;
  }

  class Spaces final : public hardware::driver::IRegisterSpaceSource {
   public:
    explicit Spaces(FakeAdrenoA5xxBoard& board) : board_(board) {}
    hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      if (physical == kGpuBase && bytes <= kGpuBytes) return &board_.gpu;
      if (physical == kSmmuBase && bytes <= FakeAdrenoA5xxSmmu::kWindowBytes) return &board_.smmu.window;
      return nullptr;
    }

   private:
    FakeAdrenoA5xxBoard& board_;
  };
  Spaces spaces_;
};

}  // namespace drivertest
