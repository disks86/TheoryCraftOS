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

// Host tests only: a GFX10.3 GPU as the probe sees it. The register BAR and the VRAM reached through MM_INDEX / MM_DATA are those of
// AmdgpuCore's FakeAmdCoreDevice (the unit this one depends on); the discovery binary is built by its DiscoveryBuilder from the block
// versions and segment bases of docs/Hardware/AMD/Navi2x.md 1.3 and 4.2 and placed where AmdgpuCore.md 7.2 says it is (the last 64 KiB
// of VRAM). Plus a PCI bus, a register-space source and a counting allocator that can fail the n-th allocation.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <vector>
#include "FakeAmdCoreDevice.hpp"
#include "FakeAmdCoreDiscovery.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"

namespace navi2xtest {

class CountingAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return take() ? malloc(size ? size : 1) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!take()) return nullptr;
    const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
    return aligned_alloc(alignment, rounded ? rounded : alignment);
  }
  void deallocate(void* p) override { free(p); }
  int64_t fail_at = -1;   // the index of the first allocation that fails (-1: none)
  int64_t count = 0;

 private:
  bool take() { return fail_at < 0 || count++ < fail_at; }
};

inline constexpr uint64_t kBarBase = 0xFC000000;
inline constexpr uint64_t kBarWords = 0x20000;   // 512 KiB

class FakePci final : public hardware::IPciBus {
 public:
  const char* name() const override { return "fake navi2x pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info;
    return true;
  }
  uint32_t read32(hardware::PciAddress, uint16_t offset) const override { return offset == 0x08 ? (0x03000000u | revision) : 0; }
  void write32(hardware::PciAddress, uint16_t, uint32_t) const override {}
  uint64_t memory_bar(hardware::PciAddress, uint8_t index) const override { return index == 5 ? bar_base : 0; }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }

  hardware::PciDeviceInfo info{{3, 0, 0}, 0x1002, 0x73BF, 0x03, 0x00, 0x00};
  uint8_t revision = 0xC3;
  uint64_t bar_base = kBarBase;
};

class Spaces final : public hardware::driver::IRegisterSpaceSource {
 public:
  explicit Spaces(hardware::driver::IRegisterSpace* space) : space_(space) {}
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    last_bytes = bytes;
    return physical == kBarBase && bytes <= kBarWords * 4 ? space_ : nullptr;
  }
  uint64_t last_bytes = 0;

 private:
  hardware::driver::IRegisterSpace* space_;
};

enum class Kind { kNavi21, kRaphael, kNavi10 };

// The discovery binary of a chip of 1.3 (the versions and bases of 4.2; Raphael's bases are made-up discovered ones).
inline std::vector<uint8_t> discovery_binary(Kind kind) {
  using namespace hardware::amd_core;
  amdcoretest::DiscoveryBuilder b;
  b.ip_header_version = 3;
  amdcoretest::DiscoveryBuilder::Die die;
  auto ip = [&](uint16_t hw, uint8_t instance, uint8_t major, uint8_t minor, uint8_t revision, std::vector<uint64_t> bases) {
    die.ips.push_back({hw, instance, major, minor, revision, 0, bases});
  };
  if (kind == Kind::kRaphael) {
    ip(hwid::kGc, 0, 10, 3, 6, {0x1260, 0xA000});
    ip(hwid::kHdp, 0, 5, 2, 1, {0x0F20});
    ip(hwid::kMmhub, 0, 2, 4, 0, {0x13200, 0x1A000});
    ip(hwid::kNbif, 0, 7, 5, 0, {0x0000, 0x0014, 0x0D20, 0x10400});
    ip(hwid::kOsssys, 0, 5, 2, 1, {0x10A0});
    ip(hwid::kSmuio, 0, 13, 0, 3, {0x16800, 0x16A00});
    ip(hwid::kMp1, 0, 13, 0, 5, {0x16000});
    ip(hwid::kSdma0, 0, 5, 2, 6, {0x1260});
    ip(hwid::kUvd, 0, 3, 1, 2, {0x7800, 0x7E00});
    ip(hwid::kDmu, 0, 3, 1, 5, {0x12, 0xC0, 0x34C0, 0x9000});
  } else {
    ip(hwid::kGc, 0, 10, kind == Kind::kNavi10 ? 1 : 3, 0, {0x1260, 0xA000, 0x1C000});
    ip(hwid::kHdp, 0, 5, 2, 0, {0x0F20});
    ip(hwid::kMmhub, 0, 2, 1, 0, {0x1A000});
    ip(hwid::kNbif, 0, 3, 3, 0, {0x0000, 0x0014, 0x0D20, 0x10400});
    ip(hwid::kOsssys, 0, 5, 2, 0, {0x10A0});
    ip(hwid::kSmuio, 0, 11, 0, 0, {0x16800, 0x16A00});
    ip(hwid::kMp1, 0, 11, 0, 7, {0x16000});
    ip(hwid::kSdma0, 0, 5, 2, 0, {0x1260});
    ip(hwid::kSdma1, 0, 5, 2, 0, {0x1260});
    ip(hwid::kSdma2, 0, 5, 2, 0, {0x1C000});
    ip(hwid::kSdma3, 0, 5, 2, 0, {0x1C000});
    // VCN segments 0 and 1 of 4.2 on instance 0; instance 1 has no base in the document, the model places it after instance 0's
    // segment 1 (which ends at 0x82B0) and below the DCN's segment 3.
    ip(hwid::kUvd, 0, 3, 0, 0, {0x7800, 0x7E00});
    ip(hwid::kUvd, 1, 3, 0, 0, {0x8400, 0x8A00});
    ip(hwid::kDmu, 0, 3, 0, 0, {0x12, 0xC0, 0x34C0, 0x9000});
  }
  b.dies.push_back(die);
  return b.build();
}

// A GPU with `vram_mib` of VRAM, its PSP booted, the discovery binary at the end of VRAM and the revision strap set.
struct FakeNavi2xGpu {
  explicit FakeNavi2xGpu(Kind kind, uint32_t vram_mib = 16384, uint32_t strap_revision = 1) : dev(kBarWords) {
    using namespace hardware::amd_core;
    dev.bar.poke(fixed_reg::kMp0SmnC2pmsg33 * 4, kPspBootDone);
    dev.bar.poke(0x0378C, vram_mib);
    dev.bar.poke(kind == Kind::kRaphael ? 0x034D4 : 0x034C4, strap_revision << 24);
    dev.put_vram((uint64_t{vram_mib} << 20) - kDiscoveryTailBytes, discovery_binary(kind));
  }
  amdcoretest::FakeAmdCoreDevice dev;
};

}  // namespace navi2xtest
