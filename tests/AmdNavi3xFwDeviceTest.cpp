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

// Host test of the firmware unit's device over a GC 11 GPU (AmdNavi3xFwDevice; FirmwarePspSmu.md section 4) and of the kernel VRAM
// buffers under it (AmdNavi3xMemory::allocate_vram, Navi3x.md 9.1): segment bases from an IP discovery table, SMN through the NBIO 4.3
// pair and the refusal on NBIF 6.3.1 (no pair: 0xFFFFFFFF, counted), the HDP flush and its failure count, every placement (VRAM, GTT,
// VRAM-or-GTT on discrete and APU parts, the fallback when VRAM is full), alignment, zeroing, release, refusals before the memory is set
// up, and concurrent allocation from several threads.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi3xNbio.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFwDevice.hpp"

using namespace hardware::amd_navi3x;
using drivertest::DmaArena;
using drivertest::FakeAmdNavi3xNbio;
using drivertest::FakeDriverTime;
namespace amd_core = hardware::amd_core;
namespace amd_fw = hardware::amd_fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramMc = 0x0000008000000000ull;
constexpr uint64_t kVramBytes = 1ull << 30;
constexpr uint64_t kGartStart = 0x00007FFF00000000ull;
constexpr uint64_t kGartBytes = 64ull << 20;       // a 128 KiB table
constexpr uint64_t kVisible = 8ull << 20;

struct Hdp final : IHdpFlush {
  bool ok = true;
  int calls = 0;
  bool flush_hdp() override {
    ++calls;
    return ok;
  }
};

void add(amd_core::DiscoveryTable& t, amd_core::Ip ip, uint8_t major, std::vector<uint32_t> bases, uint8_t instance = 0) {
  amd_core::IpEntry& e = t.entries[t.entry_count++];
  e.hw_id = amd_core::kIpHardwareId[static_cast<uint32_t>(ip)];
  e.instance = instance;
  e.version = amd_core::IpVersion{major, 0, 0, 0, 0};
  e.base_count = static_cast<uint8_t>(bases.size());
  e.bases_listed = e.base_count;
  for (size_t i = 0; i < bases.size(); ++i) e.base[i] = bases[i];
}

struct Rig {
  explicit Rig(bool apu = false, NbioModel model = NbioModel::kNbio43)
      : fake(model), nbio(mmio, model, ArrayView<const uint32_t>(FakeAmdNavi3xNbio::kBases, 6)),
        table(std::make_unique<amd_core::DiscoveryTable>()),
        device(fake.bar, *table, nbio, hdp, memory, kVramBytes, apu) {
    table->valid = true;
    add(*table, amd_core::Ip::kMp0, 13, {0x16000, 0x00DC0000});
    add(*table, amd_core::Ip::kMp1, 13, {0x16000, 0x00DC0000, 0x00E00000});
    add(*table, amd_core::Ip::kNbio, 4, {0x0, 0x14});
    add(*table, amd_core::Ip::kSmuio, 14, {0x16800});
    (void)nbio.configure_indirect();
  }
  KernelMemoryConfig config() {
    KernelMemoryConfig c;
    c.layout.vram_start = kVramMc;
    c.layout.vram_end = kVramMc + kVramBytes - 1;
    c.layout.gart_start = kGartStart;
    c.layout.gart_bytes = kGartBytes;
    c.layout.gart_end = kGartStart + kGartBytes - 1;
    c.vram.fb_base = kVramMc;
    c.vram.vram_bytes = kVramBytes;
    c.vram_cpu = ByteView(vram.data(), vram.size());
    return c;
  }
  FakeAmdNavi3xNbio fake;
  FakeDriverTime time;
  amd_core::AmdCoreMmio mmio{fake.bar, time};
  AmdNavi3xNbio nbio;
  std::unique_ptr<amd_core::DiscoveryTable> table;
  Hdp hdp;
  DmaArena arena;
  std::vector<uint8_t> vram = std::vector<uint8_t>(kVisible, 0xAA);
  AmdNavi3xMemory memory{arena};
  AmdNavi3xFwDevice device;
};

bool all(ConstByteView v, uint8_t value) {
  for (uint8_t b : v) {
    if (b != value) return false;
  }
  return true;
}

void test_registers() {
  Rig r;
  CHECK(&r.device.registers() == &r.fake.bar);
  uint32_t base = 0;
  CHECK(r.device.segment_base(amd_fw::Ip::Mp0, 0, 0, &base) && base == 0x16000);
  CHECK(r.device.segment_base(amd_fw::Ip::Mp1, 0, 2, &base) && base == 0x00E00000);
  CHECK(r.device.segment_base(amd_fw::Ip::Smuio, 0, 0, &base) && base == 0x16800);
  CHECK(!r.device.segment_base(amd_fw::Ip::Mp0, 0, 2, &base));   // a segment the entry does not list
  CHECK(!r.device.segment_base(amd_fw::Ip::Mp0, 1, 0, &base));   // a second instance
  CHECK(!r.device.segment_base(amd_fw::Ip::Thm, 0, 0, &base));   // not in the table
  CHECK(!r.device.segment_base(amd_fw::Ip::Count, 0, 0, &base));
  amd_core::Ip ip = amd_core::Ip::kGc;
  CHECK(discovery_ip(amd_fw::Ip::Pwr, &ip) && ip == amd_core::Ip::kPwr);
  CHECK(!discovery_ip(amd_fw::Ip::Count, &ip));

  // SMN through the PCIE_INDEX2 / DATA2 pair.
  r.fake.indirect[0x03B10A08] = 0xCAFE;
  CHECK(r.device.smn_read32(0x03B10A08) == 0xCAFE);
  r.device.smn_write32(0x03B10A0C, 7);
  CHECK(r.fake.indirect[0x03B10A0C] == 7 && r.device.smn_failures() == 0);
  // An unaligned address is refused by the pair: all-ones, counted.
  CHECK(r.device.smn_read32(0x03B10A0A) == 0xFFFFFFFFu && r.device.smn_failures() == 1);

  // NBIF 6.3.1 has no indexed pair: every SMN access fails and is counted, nothing is written.
  Rig nbif(true, NbioModel::kNbif631);
  CHECK(nbif.device.smn_read32(0x100) == 0xFFFFFFFFu);
  nbif.device.smn_write32(0x100, 1);
  CHECK(nbif.device.smn_failures() == 2 && nbif.fake.total_writes() == 0);

  // The HDP flush goes to the device's flush; HDP 6 has nothing to invalidate.
  r.device.hdp_flush();
  r.device.hdp_invalidate();
  CHECK(r.hdp.calls == 1 && r.device.hdp_failures() == 0);
  r.hdp.ok = false;
  r.device.hdp_flush();
  CHECK(r.hdp.calls == 2 && r.device.hdp_failures() == 1);
  CHECK(r.device.vram_bytes() == kVramBytes);
}

void test_placement() {
  Rig r;
  amd_fw::GpuBuffer b;
  // Before the memory is set up nothing can be allocated.
  CHECK(!r.device.allocate(4096, 4096, amd_fw::Placement::Gtt, &b) && !r.device.allocate(4096, 4096, amd_fw::Placement::Vram, &b));
  VramBuffer early;
  CHECK(r.memory.allocate_vram(4096, 4096, &early) == MemoryStatus::kNotReady);
  CHECK(r.memory.init(r.config()) == MemoryStatus::kOk);
  // Bad sizes and alignments.
  CHECK(!r.device.allocate(0, 4096, amd_fw::Placement::Gtt, &b));
  CHECK(!r.device.allocate(4096, 0, amd_fw::Placement::Gtt, &b));
  CHECK(!r.device.allocate(4096, 3000, amd_fw::Placement::Vram, &b));

  // VRAM: zeroed, aligned, after the scratch page, the MC address over the VRAM base.
  amd_fw::GpuBuffer v;
  CHECK(r.device.allocate(0x40000, 0x40000, amd_fw::Placement::Vram, &v) && v.in_vram);
  CHECK(v.cpu.size() == 0x40000 && all(v.cpu, 0) && (v.vram_physical & 0x3FFFF) == 0);
  CHECK(v.vram_physical >= r.memory.scratch_offset() + 4096 && v.gpu_address == kVramMc + v.vram_physical);
  CHECK(v.cpu.data() == r.vram.data() + v.vram_physical && (v.cookie & AmdNavi3xFwDevice::kVramCookie) != 0);
  CHECK(r.memory.vram_buffers() == 1);
  // GTT: a GART address, zeroed, alignment honoured.
  amd_fw::GpuBuffer g;
  CHECK(r.device.allocate(0x3000, 0x10000, amd_fw::Placement::Gtt, &g) && !g.in_vram);
  CHECK(g.cpu.size() == 0x3000 && all(g.cpu, 0) && g.gpu_address >= kGartStart && (g.gpu_address & 0xFFFF) == 0);
  CHECK(r.memory.buffers() == 1);
  // VRAM-or-GTT on a discrete part: VRAM.
  amd_fw::GpuBuffer e;
  CHECK(r.device.allocate(0x1000, 0x1000, amd_fw::Placement::VramOrGtt, &e) && e.in_vram);
  // VRAM full: Vram fails, VramOrGtt falls back to GTT.
  amd_fw::GpuBuffer big, f;
  CHECK(!r.device.allocate(kVisible, 4096, amd_fw::Placement::Vram, &big));
  CHECK(r.device.allocate(kVisible, 4096, amd_fw::Placement::VramOrGtt, &f) && !f.in_vram && f.cpu.size() == kVisible);
  // Release gives each back; a released buffer is cleared, and a second release is harmless.
  r.device.release(v);
  r.device.release(e);
  r.device.release(g);
  r.device.release(f);
  CHECK(!v.valid() && !g.valid() && r.memory.vram_buffers() == 0 && r.memory.buffers() == 0);
  r.device.release(v);
  // The VRAM range is reusable after release.
  CHECK(r.device.allocate(0x40000, 0x40000, amd_fw::Placement::Vram, &v) && v.in_vram);
  // A VRAM buffer the memory did not hand out is not accepted.
  VramBuffer stranger;
  stranger.cpu = ByteView(r.vram.data() + 0x100, 0x100);
  stranger.offset = 0x100;
  CHECK(r.memory.release_vram(stranger) == MemoryStatus::kUnknown);
  CHECK(r.memory.release_vram(VramBuffer{}) == MemoryStatus::kUnknown);
  CHECK(r.memory.allocate_vram(0, 4096, &stranger) == MemoryStatus::kBadConfig);
  r.device.release(v);
  r.memory.fini();
  CHECK(r.arena.live_device_allocations() == 0);
}

void test_apu() {
  Rig r(true);
  CHECK(r.memory.init(r.config()) == MemoryStatus::kOk);
  amd_fw::GpuBuffer b, v;
  // VRAM-or-GTT goes to GTT on an APU; explicit VRAM still works (the carve-out).
  CHECK(r.device.allocate(0x2000, 4096, amd_fw::Placement::VramOrGtt, &b) && !b.in_vram);
  CHECK(r.device.allocate(0x2000, 4096, amd_fw::Placement::Vram, &v) && v.in_vram);
  r.device.release(b);
  r.device.release(v);
  CHECK(r.memory.buffers() == 0 && r.memory.vram_buffers() == 0);
}

void test_exhaustion() {
  Rig r;
  CHECK(r.memory.init(r.config()) == MemoryStatus::kOk);
  // At most kMaxVramBuffers ranges at once.
  std::vector<amd_fw::GpuBuffer> held;
  for (;;) {
    amd_fw::GpuBuffer b;
    if (!r.device.allocate(4096, 4096, amd_fw::Placement::Vram, &b)) break;
    held.push_back(b);
    if (held.size() > 64) break;
  }
  CHECK(held.size() >= 1 && held.size() <= AmdNavi3xMemory::kMaxVramBuffers);
  for (amd_fw::GpuBuffer& b : held) r.device.release(b);
  CHECK(r.memory.vram_buffers() == 0);
}

void test_threads() {
  Rig r;
  CHECK(r.memory.init(r.config()) == MemoryStatus::kOk);
  std::vector<std::thread> threads;
  std::vector<int> failures(4, 0);
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&r, &failures, t] {
      for (int i = 0; i < 200; ++i) {
        amd_fw::GpuBuffer b;
        const amd_fw::Placement p = (i + t) % 2 ? amd_fw::Placement::Vram : amd_fw::Placement::Gtt;
        if (!r.device.allocate(0x2000, 0x1000, p, &b)) {
          ++failures[t];
          continue;
        }
        b.cpu[0] = static_cast<uint8_t>(t);
        r.device.release(b);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  for (int f : failures) CHECK(f == 0);
  CHECK(r.memory.buffers() == 0 && r.memory.vram_buffers() == 0);
}

}  // namespace

int main() {
  test_registers();
  test_placement();
  test_apu();
  test_exhaustion();
  test_threads();
  if (g_failed) {
    printf("AmdNavi3xFwDeviceTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xFwDeviceTest: all checks passed\n");
  return 0;
}
