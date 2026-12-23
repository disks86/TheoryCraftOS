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

// Host test of the SMU 7 firmware load (docs/Hardware/AMD/VolcanicIslandsPolaris.md 8.3): the entry set from the images (with the MEC
// jump table and its failures), the firmware buffer layout and contents, the table of contents as the SMC reads it from GPU memory,
// steps 3 to 7 against the SMC mailbox and SMC space of tests/FakeAmdPolarisGpu.hpp in the discrete, Topaz and SR-IOV forms, and every
// failure: allocation, GART space, message refusal, no soft registers, the wrong chip, a load that never completes.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSmu7Load.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;
using fakepolaris::FakeAmdPolarisVram;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGartStart = 0xFFF0000000ull;
constexpr uint64_t kGartBytes = 256ull << 20;
constexpr uint32_t kSoftRegisters = 0x3F000;

struct Machine {
  explicit Machine(Chip chip)
      : gpu(chip_info(chip).apu),
        access(gpu, time, chip_info(chip)),
        table(kGartBytes / 4096 * 8),
        gart(access, table, 0xF400000000ull, GartPlacement{kGartStart, kGartBytes}, 0x9000) {
    if (!gart.initialize()) printf("FAILED: GART initialize\n");
    gpu.set_smc(kSmu7SoftRegistersField, kSoftRegisters);
  }
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access;
  FakeAmdPolarisVram table;
  AmdPolarisGart gart;
  drivertest::DmaArena arena;
};

// Images with recognisable bytes: every byte of image n is n * 16 + (offset & 15).
struct Images {
  std::vector<uint8_t> bytes[7];
  Smu7Images images;
  explicit Images(uint32_t mec_bytes = 0x3000, uint32_t jt_offset = 0x2800 / 4, uint32_t jt_size = 0x100) {
    const uint32_t sizes[7] = {0x1800, 0x800, 0x2000, 0x2000, mec_bytes, 0x1400, 0x1400};
    for (uint32_t n = 0; n < 7; ++n) {
      bytes[n].resize(sizes[n]);
      for (uint32_t i = 0; i < sizes[n]; ++i) bytes[n][i] = static_cast<uint8_t>(n * 16 + (i & 15));
    }
    Smu7Image* slots[7] = {&images.rlc, &images.ce, &images.pfp, &images.me, &images.mec, &images.sdma0, &images.sdma1};
    for (uint32_t n = 0; n < 7; ++n) *slots[n] = Smu7Image{ConstByteView(bytes[n].data(), bytes[n].size()), 0x10000 + n * 0x11};
    images.mec_jt_offset = jt_offset;
    images.mec_jt_size = jt_size;
  }
};

// The device arena with failure injection: the allocation numbered `fail_at` (0 = the first) fails, and every later one.
class FailingArena final : public allocators::IAllocator {
 public:
  explicit FailingArena(drivertest::DmaArena& arena, int64_t fail_at) : arena_(arena), fail_at_(fail_at) {}
  void* allocate(uint64_t size) override { return take() ? arena_.allocate(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return take() ? arena_.allocate_aligned(size, alignment) : nullptr; }
  void* allocate_dma(uint64_t size, uint64_t alignment) override { return take() ? arena_.allocate_dma(size, alignment) : nullptr; }
  void* allocate_device(uint64_t size, uint64_t alignment) override { return take() ? arena_.allocate_device(size, alignment) : nullptr; }
  void deallocate(void* pointer) override { arena_.deallocate(pointer); }

 private:
  bool take() { return count_++ < fail_at_; }
  drivertest::DmaArena& arena_;
  int64_t fail_at_, count_ = 0;
};

uint32_t le32(ConstByteView v, uint64_t o) { return v[o] | v[o + 1] << 8 | v[o + 2] << 16 | uint32_t{v[o + 3]} << 24; }
uint32_t le16(ConstByteView v, uint64_t o) { return v[o] | v[o + 1] << 8; }

void test_ucode_set() {
  Images in;
  Smu7UcodeSet set;
  CHECK(smu7_ucode_set(in.images, false, &set));
  CHECK_EQ(set.count, 9);
  const UcodeId order[] = {UcodeId::RlcG, UcodeId::CpCe, UcodeId::CpPfp, UcodeId::CpMe, UcodeId::CpMec,
                           UcodeId::CpMecJt1, UcodeId::CpMecJt2, UcodeId::Sdma0, UcodeId::Sdma1};
  for (uint32_t i = 0; i < 9; ++i) CHECK(set.entries[i].id == order[i]);
  CHECK_EQ(set.entries[4].data.size(), 0x2800);   // the MEC up to its jump table
  CHECK(set.entries[5].data.data() == in.bytes[4].data() + 0x2800);
  CHECK_EQ(set.entries[5].data.size(), 0x400);
  CHECK(set.entries[6].data.data() == set.entries[5].data.data());   // JT2 = JT1
  CHECK_EQ(set.entries[5].ucode_version, in.images.mec.ucode_version);
  // SR-IOV: MEC_STORAGE last.
  CHECK(smu7_ucode_set(in.images, true, &set));
  CHECK_EQ(set.count, 10);
  CHECK(set.entries[9].id == UcodeId::MecStorage);
  CHECK(set.entries[9].data.empty());
  CHECK_EQ(set.entries[9].reserve, kSmu7MecStorageBytes);
  CHECK_EQ(set.entries[9].size_bytes, 0x3000);
  // Failures leave `out` alone.
  Smu7UcodeSet untouched;
  untouched.count = 77;
  Images no_jt(0x3000, 0x2800 / 4, 0);
  CHECK(!smu7_ucode_set(no_jt.images, false, &untouched));
  Images outside(0x3000, 0x2C00 / 4, 0x200);   // 0x2C00 + 0x800 > 0x3000
  CHECK(!smu7_ucode_set(outside.images, false, &untouched));
  Images at_start(0x3000, 0, 0x100);
  CHECK(!smu7_ucode_set(at_start.images, false, &untouched));
  Images empty;
  empty.images.sdma1.payload = ConstByteView();
  CHECK(!smu7_ucode_set(empty.images, false, &untouched));
  CHECK_EQ(untouched.count, 77);
}

void test_prepare_layout() {
  Machine m(Chip::Polaris10);
  Images in;
  Smu7UcodeSet set;
  CHECK(smu7_ucode_set(in.images, false, &set));
  AmdPolarisSmu7Loader loader;
  CHECK(loader.prepare(m.arena, m.gart, set, Chip::Polaris10, false) == Smu7LoadStatus::Done);
  CHECK(loader.prepared());
  // Every copy page aligned in one buffer; JT2 shares JT1's copy.
  const uint64_t base = loader.entry_address(UcodeId::RlcG);
  CHECK_EQ(base & 0xFFF, 0);
  CHECK_EQ(loader.entry_address(UcodeId::CpCe), base + 0x2000);
  CHECK_EQ(loader.entry_address(UcodeId::CpPfp), base + 0x3000);
  CHECK_EQ(loader.entry_address(UcodeId::CpMe), base + 0x5000);
  CHECK_EQ(loader.entry_address(UcodeId::CpMec), base + 0x7000);
  CHECK_EQ(loader.entry_address(UcodeId::CpMecJt1), base + 0xA000);
  CHECK_EQ(loader.entry_address(UcodeId::CpMecJt2), base + 0xA000);
  CHECK_EQ(loader.entry_address(UcodeId::Sdma0), base + 0xB000);
  CHECK_EQ(loader.entry_address(UcodeId::Sdma1), base + 0xD000);
  CHECK_EQ(loader.entry_address(UcodeId::MecStorage), 0);
  CHECK_EQ(loader.firmware().size(), 0xF000);
  // The copies, through the GART as the SMC reads them.
  const ConstByteView fw = loader.firmware();
  CHECK(memcmp(fw.data(), in.bytes[0].data(), 0x1800) == 0);
  CHECK(memcmp(fw.data() + 0x7000, in.bytes[4].data(), 0x2800) == 0);
  CHECK(memcmp(fw.data() + 0xA000, in.bytes[4].data() + 0x2800, 0x400) == 0);
  CHECK(memcmp(fw.data() + 0xD000, in.bytes[6].data(), 0x1400) == 0);
  CHECK(m.gart.translate(base + 0xA000).value() == reinterpret_cast<uint64_t>(fw.data() + 0xA000));
  // The table of contents.
  const ConstByteView toc = loader.toc();
  CHECK_EQ(toc.size(), 8 + 9 * kTocEntryBytes);
  CHECK_EQ(le32(toc, 0), 1);
  CHECK_EQ(le32(toc, 4), 9);
  const uint32_t sizes[9] = {0x1800, 0x800, 0x2000, 0x2000, 0x2800, 0x400, 0x400, 0x1400, 0x1400};
  const uint64_t addresses[9] = {base, base + 0x2000, base + 0x3000, base + 0x5000, base + 0x7000, base + 0xA000, base + 0xA000,
                                 base + 0xB000, base + 0xD000};
  const uint32_t ids[9] = {10, 3, 4, 5, 6, 7, 8, 1, 2};
  for (uint32_t i = 0; i < 9; ++i) {
    const uint64_t e = 8 + i * kTocEntryBytes;
    CHECK_EQ(le16(toc, e), ids[i]);
    CHECK_EQ(le32(toc, e + 4), addresses[i] >> 32);
    CHECK_EQ(le32(toc, e + 8), static_cast<uint32_t>(addresses[i]));
    CHECK_EQ(le32(toc, e + 20), sizes[i]);
    CHECK_EQ(le16(toc, e + 24), (ids[i] == 10 || ids[i] == 6) ? 1 : 0);
  }
  CHECK(m.gart.translate(loader.toc_address()).has_value());
  CHECK(loader.scratch_address() != 0);
  CHECK(m.gart.translate(loader.scratch_address() + kSmu7ScratchBytes - 4096).has_value());
  // release() unmaps everything.
  const uint64_t toc_address = loader.toc_address();
  loader.release();
  CHECK(!loader.prepared());
  CHECK(!m.gart.translate(base).has_value());
  CHECK(!m.gart.translate(toc_address).has_value());
  CHECK(loader.load(m.access) == Smu7LoadStatus::NotPrepared);
}

void test_prepare_failures() {
  Machine m(Chip::Tonga);
  Images in;
  Smu7UcodeSet set;
  CHECK(smu7_ucode_set(in.images, false, &set));
  AmdPolarisSmu7Loader loader;
  // Empty and over-long sets, an empty entry.
  Smu7UcodeSet none;
  CHECK(loader.prepare(m.arena, m.gart, none, Chip::Tonga, false) == Smu7LoadStatus::BadImages);
  Smu7UcodeSet bad = set;
  bad.entries[3].data = ConstByteView();
  CHECK(loader.prepare(m.arena, m.gart, bad, Chip::Tonga, false) == Smu7LoadStatus::BadImages);
  bad = set;
  bad.count = kTocMaxEntries + 1;
  CHECK(loader.prepare(m.arena, m.gart, bad, Chip::Tonga, false) == Smu7LoadStatus::BadImages);
  // An SR-IOV entry shorter than its digest.
  bad = set;
  bad.entries[1].data = bad.entries[1].data.first(16);
  CHECK(loader.prepare(m.arena, m.gart, bad, Chip::Tonga, true) == Smu7LoadStatus::BadImages);
  CHECK(!loader.prepared());
  // Each allocation failing in turn leaves nothing mapped.
  for (int64_t fail = 0; fail < 3; ++fail) {
    FailingArena allocator(m.arena, fail);
    CHECK(loader.prepare(allocator, m.gart, set, Chip::Tonga, false) == Smu7LoadStatus::OutOfMemory);
    CHECK(!loader.prepared());
    const Optional<uint64_t> whole = m.gart.allocate(kGartBytes);   // the whole window is free again
    CHECK(whole.has_value());
    if (whole.has_value()) CHECK(m.gart.release(whole.value()));
  }
  // The GART window is full.
  const Optional<uint64_t> most = m.gart.allocate(kGartBytes - 0x10000);
  CHECK(most.has_value());
  CHECK(loader.prepare(m.arena, m.gart, set, Chip::Tonga, false) == Smu7LoadStatus::NoSpace);
  CHECK(m.gart.release(most.value()));
  CHECK(loader.prepare(m.arena, m.gart, set, Chip::Tonga, false) == Smu7LoadStatus::Done);
}

void test_load(Chip chip, bool sriov) {
  Machine m(chip);
  Images in;
  Smu7UcodeSet set;
  CHECK(smu7_ucode_set(in.images, sriov, &set));
  AmdPolarisSmu7Loader loader;
  CHECK(loader.prepare(m.arena, m.gart, set, chip, sriov) == Smu7LoadStatus::Done);
  const uint32_t field = chip == Chip::Topaz ? 0x68 : 0x6C;
  const uint32_t status_address = kSoftRegisters + field;
  const uint32_t mask = load_ucode_mask(chip);
  CHECK_EQ(mask, chip == Chip::Topaz ? 0x5FEu : 0x47Eu);
  m.gpu.set_smc(status_address, 0xFFFF0000);   // a stale value: cleared by step 3
  // The SMC reports the images loaded 30 us after the request.
  m.time.at(30, [&] { m.gpu.set_smc(status_address, mask | 1); });
  CHECK(loader.load(m.access) == Smu7LoadStatus::Done);
  CHECK_EQ(loader.load_status(), mask | 1);
  std::vector<std::pair<uint32_t, uint32_t>> want;
  if (chip != Chip::Topaz && !sriov) {
    want.push_back({0x252, static_cast<uint32_t>(loader.scratch_address() >> 32)});
    want.push_back({0x253, static_cast<uint32_t>(loader.scratch_address())});
  }
  want.push_back({0x250, static_cast<uint32_t>(loader.toc_address() >> 32)});
  want.push_back({0x251, static_cast<uint32_t>(loader.toc_address())});
  want.push_back({0x254, mask});
  CHECK(m.gpu.messages() == want);
  CHECK_EQ(loader.scratch_address() != 0, chip != Chip::Topaz && !sriov);
  // Under SR-IOV every size is less the 20-byte digest, and MEC_STORAGE (35) is the tenth entry.
  const ConstByteView toc = loader.toc();
  if (sriov) {
    CHECK_EQ(le32(toc, 4), 10);
    CHECK_EQ(le32(toc, 8 + 20), 0x1800 - 20);
    const uint64_t storage = 8 + 9 * kTocEntryBytes;
    CHECK_EQ(le16(toc, storage), 35);
    CHECK_EQ(le32(toc, storage + 20), 0x3000 - 20);
    CHECK(m.gart.translate(loader.entry_address(UcodeId::MecStorage) + kSmu7MecStorageBytes - 4096).has_value());
  } else {
    CHECK_EQ(le32(toc, 4), 9);
  }
}

void test_load_failures() {
  Images in;
  Smu7UcodeSet set;
  CHECK(smu7_ucode_set(in.images, false, &set));
  // No completion: timeout after usec_timeout, the last value kept.
  {
    Machine m(Chip::Polaris11);
    AmdPolarisSmu7Loader loader;
    CHECK(loader.prepare(m.arena, m.gart, set, Chip::Polaris11, false) == Smu7LoadStatus::Done);
    m.time.at(10, [&] { m.gpu.set_smc(kSoftRegisters + 0x6C, 0x7E); });   // everything but RLC_G
    CHECK(loader.load(m.access) == Smu7LoadStatus::Timeout);
    CHECK_EQ(loader.load_status(), 0x7E);
    CHECK(m.time.total_delay_us() >= kUsecTimeout);
  }
  // A refused message stops the sequence there.
  {
    Machine m(Chip::Polaris12);
    AmdPolarisSmu7Loader loader;
    CHECK(loader.prepare(m.arena, m.gart, set, Chip::Polaris12, false) == Smu7LoadStatus::Done);
    m.gpu.unsupported.insert(0x251);
    CHECK(loader.load(m.access) == Smu7LoadStatus::MessageFailed);
    CHECK_EQ(m.gpu.messages().size(), 4);
    m.gpu.unsupported.clear();
    m.gpu.unsupported.insert(0x252);
    CHECK(loader.load(m.access) == Smu7LoadStatus::MessageFailed);
    CHECK_EQ(m.gpu.messages().size(), 5);
  }
  // The SMC firmware is not running: no soft registers.
  {
    Machine m(Chip::Fiji);
    AmdPolarisSmu7Loader loader;
    CHECK(loader.prepare(m.arena, m.gart, set, Chip::Fiji, false) == Smu7LoadStatus::Done);
    m.gpu.set_smc(kSmu7SoftRegistersField, 0);
    CHECK(loader.load(m.access) == Smu7LoadStatus::NoSoftRegisters);
    CHECK(m.gpu.messages().empty());
  }
  // A loader prepared for another chip, and an APU.
  {
    Machine m(Chip::Fiji);
    AmdPolarisSmu7Loader loader;
    CHECK(loader.prepare(m.arena, m.gart, set, Chip::Tonga, false) == Smu7LoadStatus::Done);
    CHECK(loader.load(m.access) == Smu7LoadStatus::NotSmu7);
    Machine apu(Chip::Carrizo);
    AmdPolarisSmu7Loader other;
    CHECK(other.prepare(apu.arena, apu.gart, set, Chip::Carrizo, false) == Smu7LoadStatus::Done);
    CHECK(other.load(apu.access) == Smu7LoadStatus::NotSmu7);
    CHECK(apu.gpu.messages().empty());
  }
  CHECK(strcmp(smu7_load_status_name(Smu7LoadStatus::Timeout), "firmware load timeout") == 0);
}

}  // namespace

int main() {
  test_ucode_set();
  test_prepare_layout();
  test_prepare_failures();
  test_load(Chip::Polaris10, false);
  test_load(Chip::Tonga, false);
  test_load(Chip::Topaz, false);
  test_load(Chip::Tonga, true);
  test_load(Chip::VegaM, false);
  test_load_failures();
  if (g_failed) {
    printf("AmdPolarisSmu7LoadTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisSmu7LoadTest: all passed\n");
  return 0;
}
