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

// Host test of getting the IP table (AmdgpuCore.md 7.2): a binary placed at the end of VRAM of the device model is read through MM_INDEX
// and parsed; from system memory on an APU; the forced and per-chip firmware-file overrides; the fixed table of a chip without a usable
// binary; and the failures (forced file missing, PSP never ready, a bit flip, truncation, no system-memory reader, out of memory, the RAS
// boot-status hint).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdCoreDevice.hpp"
#include "FakeAmdCoreDiscovery.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscoveryLoad.hpp"

using namespace hardware::amd_core;
using amdcoretest::DiscoveryBuilder;
using amdcoretest::FakeAmdCoreDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarWords = 0x20000;
constexpr uint32_t kVramMib = 4096;

std::vector<uint8_t> small_binary() {
  DiscoveryBuilder b;
  b.ip_header_version = 3;
  DiscoveryBuilder::Die die;
  die.ips.push_back({hwid::kGc, 0, 11, 0, 0, 0, {0x1260, 0xA000}});
  die.ips.push_back({hwid::kSdma0, 0, 6, 0, 0, 0, {0x1260}});
  b.dies.push_back(die);
  return b.build();
}

PciIdentity navi31() {
  PciIdentity id;
  id.vendor = 0x1002;
  id.device = 0x744C;
  id.class_code = 3;
  return id;
}

struct Bench {
  FakeAmdCoreDevice dev{kBarWords};
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio{dev.bar, time};
  drivertest::DmaArena arena{1ull << 20};
  ByteBuffer binary{arena};
  DiscoveryTable table;
  Bench() {
    dev.bar.poke(fixed_reg::kMp0SmnC2pmsg33 * 4, kPspBootDone);
    dev.bar.poke(fixed_reg::kRccConfigMemsize * 4, kVramMib);
  }
  uint64_t tail() const { return (uint64_t{kVramMib} << 20) - kDiscoveryTailBytes; }
};

struct FakeSystemMemory final : ISystemMemoryReader {
  uint64_t base = 0;
  std::vector<uint8_t> bytes;
  bool fail = false;
  bool read(uint64_t bus_address, ByteView out) override {
    if (fail || bus_address < base || bus_address - base > bytes.size() || out.size() > bytes.size() - (bus_address - base)) return false;
    memcpy(out.data(), bytes.data() + (bus_address - base), out.size());
    return true;
  }
};

void test_vram() {
  Bench b;
  const std::vector<uint8_t> bin = small_binary();
  b.dev.put_vram(b.tail(), bin);
  DiscoveryLoadInputs in;
  in.chip = Chip::kUnknown;
  in.identity = navi31();
  const DiscoveryLoadResult r = load_discovery(b.mmio, in, b.binary, b.table);
  CHECK(r.error == DiscoveryLoadError::kNone && r.source == DiscoverySource::kVram && b.table.valid);
  CHECK(r.location.offset == b.tail() && b.binary.size() == kDiscoveryDefaultBytes);
  CHECK(memcmp(b.binary.view().data(), bin.data(), bin.size()) == 0);
  const IpEntry* gc = b.table.find(Ip::kGc);
  CHECK(gc && gc->version.major == 11 && b.table.find(Ip::kSdma0) != nullptr);

  // A bit flip in the copy in VRAM: the checksum refuses it, and IP_DISCOVERY_VERSION 4 says the RAS status explains why.
  std::vector<uint8_t> flipped = bin;
  flipped[bin.size() - 3] ^= 0x10;
  b.dev.put_vram(b.tail(), flipped);
  b.dev.bar.poke(fixed_reg::kIpDiscoveryVersion * 4, 4);
  const DiscoveryLoadResult f = load_discovery(b.mmio, in, b.binary, b.table);
  CHECK(f.error == DiscoveryLoadError::kParse && f.parse == DiscoveryError::kBadChecksum && f.ras_status_hint && !b.table.valid);
  b.dev.bar.poke(fixed_reg::kIpDiscoveryVersion * 4, 0);
  CHECK(!load_discovery(b.mmio, in, b.binary, b.table).ras_status_hint);

  // The scratch location with a size shorter than the binary says: truncated.
  b.dev.vram.clear();
  const uint64_t at = 0x2000'0000;
  b.dev.put_vram(at, bin);
  b.dev.bar.poke(fixed_reg::kDriverScratch0 * 4, static_cast<uint32_t>(at));
  b.dev.bar.poke(fixed_reg::kDriverScratch1 * 4, 0);
  b.dev.bar.poke(fixed_reg::kDriverScratch2 * 4, 0x40);
  const DiscoveryLoadResult t = load_discovery(b.mmio, in, b.binary, b.table);
  CHECK(t.error == DiscoveryLoadError::kParse && t.parse == DiscoveryError::kTruncated && b.binary.size() == 0x40);
  // An odd size from the scratch register: read in whole words, kept at the size given.
  b.dev.bar.poke(fixed_reg::kDriverScratch2 * 4, static_cast<uint32_t>(bin.size() + 1));
  const DiscoveryLoadResult o = load_discovery(b.mmio, in, b.binary, b.table);
  CHECK(o.error == DiscoveryLoadError::kNone && b.binary.size() == bin.size() + 1 && b.table.valid);

  // Out of memory for a new buffer.
  ByteBuffer fresh(b.arena);
  b.arena.fail_after(0);
  const DiscoveryLoadResult m = load_discovery(b.mmio, in, fresh, b.table);
  CHECK(m.error == DiscoveryLoadError::kOutOfMemory && fresh.size() == 0 && !b.table.valid);
}

void test_failures() {
  Bench b;
  DiscoveryLoadInputs in;
  in.identity = navi31();
  b.dev.bar.poke(fixed_reg::kMp0SmnC2pmsg33 * 4, 0);
  const DiscoveryLoadResult r = load_discovery(b.mmio, in, b.binary, b.table);
  CHECK(r.error == DiscoveryLoadError::kLocate && r.locate == LocateError::kPspNotReady && b.time.total_delay_us() == 2'000'000);
  // An APU without carved-out VRAM, but no reader of system memory.
  b.dev.bar.poke(fixed_reg::kMp0SmnC2pmsg33 * 4, kPspBootDone);
  b.dev.bar.poke(fixed_reg::kRccConfigMemsize * 4, 0);
  in.locate.tmr_offset = 0x8000'0000ull;
  in.locate.tmr_bytes = 0x100'0000ull;
  CHECK(load_discovery(b.mmio, in, b.binary, b.table).error == DiscoveryLoadError::kRead);
  // With one: the binary at the end of the TMR.
  FakeSystemMemory memory;
  memory.base = 0x8000'0000ull + 0x100'0000ull - 0x10000;
  memory.bytes = small_binary();
  memory.bytes.resize(kDiscoveryDefaultBytes, 0);
  in.system_memory = &memory;
  const DiscoveryLoadResult s = load_discovery(b.mmio, in, b.binary, b.table);
  CHECK(s.error == DiscoveryLoadError::kNone && s.source == DiscoverySource::kSystemMemory && b.table.valid);
  memory.fail = true;
  const DiscoveryLoadResult sf = load_discovery(b.mmio, in, b.binary, b.table);
  CHECK(sf.error == DiscoveryLoadError::kRead && b.binary.size() == 0 && !b.table.valid);
}

void test_files() {
  Bench b;
  const std::vector<uint8_t> bin = small_binary();
  std::vector<uint8_t> other = bin;
  other[other.size() - 1] ^= 1;   // a broken file
  hardware::driver::MemoryFirmwareSource::Image images[] = {
      {StringView("amdgpu/ip_discovery.bin"), ConstByteView(bin.data(), bin.size())},
      {StringView("amdgpu/vega10_ip_discovery.bin"), ConstByteView(bin.data(), bin.size())},
      {StringView("amdgpu/vega20_ip_discovery.bin"), ConstByteView(other.data(), other.size())},
  };
  hardware::driver::MemoryFirmwareSource files(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images, 3));
  DiscoveryLoadInputs in;
  in.identity = navi31();
  in.firmware = &files;
  in.forced_override = true;
  const DiscoveryLoadResult f = load_discovery(b.mmio, in, b.binary, b.table);
  CHECK(f.error == DiscoveryLoadError::kNone && f.source == DiscoverySource::kForcedFile && b.table.valid && b.binary.size() == bin.size());
  CHECK(b.dev.vram.empty() && b.time.total_delay_us() == 0);   // the device was not touched
  hardware::driver::MemoryFirmwareSource none{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>()};
  in.firmware = &none;
  CHECK(load_discovery(b.mmio, in, b.binary, b.table).error == DiscoveryLoadError::kNoForcedFile && !b.table.valid);
  in.firmware = nullptr;
  CHECK(load_discovery(b.mmio, in, b.binary, b.table).error == DiscoveryLoadError::kNoForcedFile);

  // Vega 10: its own file when there is one, else its fixed table.
  in.forced_override = false;
  in.firmware = &files;
  in.chip = Chip::kVega10;
  in.identity.device = 0x6860;
  const DiscoveryLoadResult v = load_discovery(b.mmio, in, b.binary, b.table);
  CHECK(v.error == DiscoveryLoadError::kNone && v.source == DiscoverySource::kOverrideFile && b.table.valid);
  in.firmware = &none;
  const DiscoveryLoadResult fixed = load_discovery(b.mmio, in, b.binary, b.table);
  CHECK(fixed.error == DiscoveryLoadError::kNone && fixed.source == DiscoverySource::kFixedTable && b.binary.size() == 0);
  CHECK(b.table.find(Ip::kGc) != nullptr && b.table.find(Ip::kGc)->version.major == 9);
  // A broken override file is reported, not replaced by the fixed table.
  in.firmware = &files;
  in.chip = Chip::kVega20;
  in.identity.device = 0x66A0;
  const DiscoveryLoadResult broken = load_discovery(b.mmio, in, b.binary, b.table);
  CHECK(broken.error == DiscoveryLoadError::kParse && broken.source == DiscoverySource::kOverrideFile && !broken.ras_status_hint);
}

}  // namespace

int main() {
  test_vram();
  test_failures();
  test_files();
  if (g_failed != 0) {
    printf("AmdCoreDiscoveryLoadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreDiscoveryLoadTest: all passed\n");
  return 0;
}
