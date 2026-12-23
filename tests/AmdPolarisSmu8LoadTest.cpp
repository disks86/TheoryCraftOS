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

// Host test of the SMU 8 firmware load of Carrizo and Stoney (docs/Hardware/AMD/VolcanicIslandsPolaris.md 8.3, FirmwarePspSmu.md 8.6):
// the firmware buffer layout and contents (page-aligned images, the CP images without their jump tables, the MEC jump table after the
// MEC image), the boot-up job of the TOC as the SMU reads it, the message sequence and the MEC pointing against the SMU 8 mailbox of
// tests/FakeAmdPolarisGpu.hpp, and every failure: bad images, allocation, GART space, the wrong chip, a refused message, a load that
// never completes.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSmu8Load.hpp"

using namespace hardware::amd_polaris;
using hardware::amd_fw::Smu8FwId;
using fakepolaris::FakeAmdPolarisGpu;
using fakepolaris::FakeAmdPolarisVram;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGartStart = 0xFFF0000000ull;
constexpr uint64_t kGartBytes = 64ull << 20;

struct Machine {
  explicit Machine(Chip chip)
      : gpu(true),
        access(gpu, time, chip_info(chip)),
        table(kGartBytes / 4096 * 8),
        gart(access, table, 0xF400000000ull, GartPlacement{kGartStart, kGartBytes}, 0x9000) {
    if (!gart.initialize()) printf("FAILED: GART initialize\n");
  }
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access;
  FakeAmdPolarisVram table;
  AmdPolarisGart gart;
  drivertest::DmaArena arena;
};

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

// Images CE, PFP, ME, MEC, RLC, SDMA0, SDMA1 with recognisable bytes: byte i of image n is n * 16 + (i & 15).
struct Images {
  std::vector<uint8_t> bytes[7];
  Smu8Images images;
  Images() {
    const uint32_t sizes[7] = {0x1900, 0x1900, 0x2000, 0x3000, 0x1400, 0xC00, 0xC00};
    for (uint32_t n = 0; n < 7; ++n) {
      bytes[n].resize(sizes[n]);
      for (uint32_t i = 0; i < sizes[n]; ++i) bytes[n][i] = static_cast<uint8_t>(n * 16 + (i & 15));
    }
    Smu8Image* slots[7] = {&images.ce, &images.pfp, &images.me, &images.mec, &images.rlc, &images.sdma0, &images.sdma1};
    for (uint32_t n = 0; n < 7; ++n) slots[n]->payload = ConstByteView(bytes[n].data(), bytes[n].size());
    images.ce.jt_size = 0x40;    // 0x100 bytes of jump table at the end
    images.pfp.jt_size = 0x40;
    images.me.jt_size = 0x40;
    images.mec.jt_offset = 0x2800 / 4;
    images.mec.jt_size = 0x100;   // 0x400 bytes at 0x2800
  }
};

uint32_t le32(ConstByteView v, uint64_t o) { return v[o] | v[o + 1] << 8 | v[o + 2] << 16 | uint32_t{v[o + 3]} << 24; }
uint32_t le16(ConstByteView v, uint64_t o) { return v[o] | v[o + 1] << 8; }

bool same(ConstByteView buffer, uint64_t at, const std::vector<uint8_t>& image, uint64_t from, uint64_t bytes) {
  return memcmp(buffer.subview(at, bytes).data(), image.data() + from, bytes) == 0;
}

void test_prepare(Chip chip) {
  const bool stoney = chip == Chip::Stoney;
  Machine m(chip);
  Images in;
  AmdPolarisSmu8Loader loader;
  CHECK(loader.prepare(m.arena, m.gart, in.images, chip) == Smu8LoadStatus::Done);
  CHECK(loader.prepared());
  const ConstByteView fw = loader.firmware();
  const uint64_t base = loader.image_address(Smu8FwId::CpCe);
  CHECK(base >= kGartStart && base < kGartStart + kGartBytes);
  CHECK_EQ(base & 0xFFF, 0);
  // CE 0x1800 (of 0x1900) at 0, PFP 0x1800 at 0x2000, ME 0x1F00 at 0x4000, MEC 0x3000 at 0x6000 (its code 0x2800 copied), the jump
  // table 0x400 at 0x9000, RLC 0x1400 at 0xA000, SDMA0 0xC00 at 0xC000, SDMA1 at 0xD000.
  CHECK_EQ(loader.image_bytes(Smu8FwId::CpCe), 0x1800);
  CHECK_EQ(loader.image_address(Smu8FwId::CpPfp), base + 0x2000);
  CHECK_EQ(loader.image_bytes(Smu8FwId::CpPfp), 0x1800);
  CHECK_EQ(loader.image_address(Smu8FwId::CpMe), base + 0x4000);
  CHECK_EQ(loader.image_bytes(Smu8FwId::CpMe), 0x1F00);
  CHECK_EQ(loader.mec_address(), base + 0x6000);
  CHECK_EQ(loader.image_address(Smu8FwId::CpMecJt1), base + 0x9000);
  CHECK_EQ(loader.image_bytes(Smu8FwId::CpMecJt1), 0x400);
  CHECK_EQ(loader.image_address(Smu8FwId::RlcG), base + 0xA000);
  CHECK_EQ(loader.image_address(Smu8FwId::Sdma0), base + 0xC000);
  CHECK_EQ(loader.image_bytes(Smu8FwId::Sdma0), 0xC00);
  if (stoney) {
    CHECK_EQ(loader.image_address(Smu8FwId::Sdma1), 0);
    CHECK_EQ(loader.image_address(Smu8FwId::CpMecJt2), 0);
    CHECK_EQ(fw.size(), 0xD000);
  } else {
    CHECK_EQ(loader.image_address(Smu8FwId::Sdma1), base + 0xD000);
    CHECK_EQ(loader.image_address(Smu8FwId::CpMecJt2), base + 0x9000);
    CHECK_EQ(fw.size(), 0xE000);
  }
  CHECK(same(fw, 0, in.bytes[0], 0, 0x1800));
  CHECK_EQ(fw[0x1800], 0);   // the jump table is not copied
  CHECK(same(fw, 0x2000, in.bytes[1], 0, 0x1800));
  CHECK(same(fw, 0x4000, in.bytes[2], 0, 0x1F00));
  CHECK(same(fw, 0x6000, in.bytes[3], 0, 0x2800));
  CHECK_EQ(fw[0x8800], 0);
  CHECK(same(fw, 0x9000, in.bytes[3], 0x2800, 0x400));
  CHECK(same(fw, 0xA000, in.bytes[4], 0, 0x1400));
  CHECK(same(fw, 0xC000, in.bytes[5], 0, 0xC00));
  if (!stoney) CHECK(same(fw, 0xD000, in.bytes[6], 0, 0xC00));
  // The boot-up job as the SMU walks it.
  const ConstByteView toc = loader.toc_bytes();
  CHECK_EQ(toc.size(), 4096);
  CHECK(loader.toc_address() >= kGartStart && loader.scratch_address() >= kGartStart);
  std::vector<Smu8FwId> expected = {Smu8FwId::Sdma0, Smu8FwId::Sdma1, Smu8FwId::CpCe, Smu8FwId::CpPfp,
                                    Smu8FwId::CpMe,  Smu8FwId::CpMecJt1, Smu8FwId::CpMecJt2, Smu8FwId::RlcG};
  if (stoney) expected = {Smu8FwId::Sdma0, Smu8FwId::CpCe, Smu8FwId::CpPfp, Smu8FwId::CpMe, Smu8FwId::CpMecJt1, Smu8FwId::RlcG};
  uint32_t task = loader.toc().boot_up, walked = 0;
  for (const Smu8FwId id : expected) {
    if (task == 0xFFFF || walked > 16) break;
    const uint64_t at = 32 + uint64_t{task} * 16;
    CHECK_EQ(toc[at], 1);   // ucode load
    CHECK_EQ(toc[at + 1], static_cast<uint32_t>(id));
    const uint64_t address = uint64_t{le32(toc, at + 4)} << 32 | le32(toc, at + 8);
    CHECK_EQ(address, loader.image_address(id));
    CHECK_EQ(le32(toc, at + 12), loader.image_bytes(id));
    task = le16(toc, at + 2);
    ++walked;
  }
  CHECK_EQ(walked, expected.size());
  CHECK_EQ(task, 0xFFFF);
  // Release returns every page to the GART.
  loader.release();
  CHECK(!loader.prepared());
  const Optional<uint64_t> whole = m.gart.allocate(kGartBytes);
  CHECK(whole.has_value());
}

void test_load(Chip chip) {
  const bool stoney = chip == Chip::Stoney;
  Machine m(chip);
  Images in;
  AmdPolarisSmu8Loader loader;
  CHECK(loader.prepare(m.arena, m.gart, in.images, chip) == Smu8LoadStatus::Done);
  m.gpu.set_smc(hardware::amd_fw::kSmu8UcodeLoadStatus, 0xFFFFFFFF);   // a stale value: cleared first
  m.gpu.poke(hardware::amd_fw::kGc8CpCpcIcBaseCntl, 0x0180000F);
  const uint32_t mask = stoney ? 0x13D : 0x17F;
  m.time.at(20, [&] { m.gpu.set_smc(hardware::amd_fw::kSmu8UcodeLoadStatus, mask); });
  CHECK(loader.load(m.access) == Smu8LoadStatus::Done);
  CHECK_EQ(hardware::amd_fw::smu8_load_mask(stoney), mask);
  const auto messages = m.gpu.messages();
  CHECK_EQ(messages.size(), 6);
  if (messages.size() == 6) {
    CHECK_EQ(messages[0].first, 0x33);
    CHECK_EQ(messages[0].second, loader.toc_address() >> 32);
    CHECK_EQ(messages[1].first, 0x34);
    CHECK_EQ(messages[1].second, loader.toc_address() & 0xFFFFFFFF);
    CHECK_EQ(messages[2].first, 0x252);
    CHECK_EQ(messages[3].first, 0x254);
    CHECK_EQ(messages[3].second, loader.toc().aram_save);
    CHECK_EQ(messages[4].second, loader.toc().power_profiling);
    CHECK_EQ(messages[5].first, 0x254);
    CHECK_EQ(messages[5].second, loader.toc().boot_up);
  }
  // The status was cleared before the first message, and the MEC points at its image.
  bool cleared = false;
  for (const auto& w : m.gpu.writes_to(reg::kMp0pubIndIndex)) cleared |= w == hardware::amd_fw::kSmu8UcodeLoadStatus;
  CHECK(cleared);
  CHECK_EQ(m.gpu.peek(hardware::amd_fw::kGc8CpMecCntl) & 0x50000000, 0x50000000);
  CHECK_EQ(m.gpu.peek(hardware::amd_fw::kGc8CpCpcIcBaseCntl), 1u << 27);
  CHECK_EQ(m.gpu.peek(hardware::amd_fw::kGc8CpCpcIcBaseLo), loader.mec_address() & 0xFFFFF000);
  CHECK_EQ(m.gpu.peek(hardware::amd_fw::kGc8CpCpcIcBaseHi), loader.mec_address() >> 32);
}

void test_prepare_failures() {
  // Bad images.
  {
    Machine m(Chip::Carrizo);
    AmdPolarisSmu8Loader loader;
    const auto bad = [&](void (*edit)(Smu8Images&)) {
      Images in;
      edit(in.images);
      return loader.prepare(m.arena, m.gart, in.images, Chip::Carrizo);
    };
    CHECK(bad([](Smu8Images& i) { i.ce.payload = ConstByteView(); }) == Smu8LoadStatus::BadImages);
    CHECK(bad([](Smu8Images& i) { i.pfp.jt_size = 0x640; }) == Smu8LoadStatus::BadImages);   // the whole payload
    CHECK(bad([](Smu8Images& i) { i.mec.jt_size = 0; }) == Smu8LoadStatus::BadImages);
    CHECK(bad([](Smu8Images& i) { i.mec.jt_offset = 0; }) == Smu8LoadStatus::BadImages);
    CHECK(bad([](Smu8Images& i) { i.mec.jt_offset = 0x2C01 / 4 + 1; }) == Smu8LoadStatus::BadImages);   // the table runs past the end
    CHECK(bad([](Smu8Images& i) { i.mec.jt_offset = 0xFFFFFFFF; }) == Smu8LoadStatus::BadImages);
    CHECK(bad([](Smu8Images& i) { i.sdma1.payload = ConstByteView(); }) == Smu8LoadStatus::BadImages);
    CHECK(bad([](Smu8Images& i) { i.rlc.payload = ConstByteView(); }) == Smu8LoadStatus::BadImages);
    CHECK(!loader.prepared());
    // Stoney needs no SDMA1.
    Images in;
    in.images.sdma1.payload = ConstByteView();
    CHECK(loader.prepare(m.arena, m.gart, in.images, Chip::Stoney) == Smu8LoadStatus::Done);
    // Not an SMU 8 chip.
    CHECK(loader.prepare(m.arena, m.gart, in.images, Chip::Polaris10) == Smu8LoadStatus::NotSmu8);
    CHECK(!loader.prepared());
  }
  // Each of the three allocations failing: nothing kept, the GART empty again.
  for (int64_t fail = 0; fail < 3; ++fail) {
    Machine m(Chip::Carrizo);
    Images in;
    AmdPolarisSmu8Loader loader;
    FailingArena allocator(m.arena, fail);
    CHECK(loader.prepare(allocator, m.gart, in.images, Chip::Carrizo) == Smu8LoadStatus::OutOfMemory);
    CHECK(!loader.prepared());
    CHECK(m.gart.allocate(kGartBytes).has_value());
  }
  // The GART window full.
  {
    Machine m(Chip::Carrizo);
    Images in;
    AmdPolarisSmu8Loader loader;
    const Optional<uint64_t> taken = m.gart.allocate(kGartBytes - 0x4000);
    CHECK(taken.has_value());
    CHECK(loader.prepare(m.arena, m.gart, in.images, Chip::Carrizo) == Smu8LoadStatus::NoSpace);
    CHECK(!loader.prepared());
  }
}

void test_load_failures() {
  Images in;
  // Not prepared; prepared for the other chip.
  {
    Machine m(Chip::Carrizo);
    AmdPolarisSmu8Loader loader;
    CHECK(loader.load(m.access) == Smu8LoadStatus::NotPrepared);
    CHECK(loader.prepare(m.arena, m.gart, in.images, Chip::Stoney) == Smu8LoadStatus::Done);
    CHECK(loader.load(m.access) == Smu8LoadStatus::NotSmu8);
    CHECK(m.gpu.messages().empty());
  }
  // A refused message stops the sequence there and leaves the MEC alone.
  {
    Machine m(Chip::Carrizo);
    AmdPolarisSmu8Loader loader;
    CHECK(loader.prepare(m.arena, m.gart, in.images, Chip::Carrizo) == Smu8LoadStatus::Done);
    m.gpu.unsupported.insert(0x252);
    CHECK(loader.load(m.access) == Smu8LoadStatus::MessageFailed);
    CHECK_EQ(m.gpu.messages().size(), 3);
    CHECK(m.gpu.writes_to(hardware::amd_fw::kGc8CpCpcIcBaseLo).empty());
  }
  // A load that never completes (one bit missing), and a mailbox that never answers.
  {
    Machine m(Chip::Carrizo);
    AmdPolarisSmu8Loader loader;
    CHECK(loader.prepare(m.arena, m.gart, in.images, Chip::Carrizo) == Smu8LoadStatus::Done);
    m.time.at(5, [&] { m.gpu.set_smc(hardware::amd_fw::kSmu8UcodeLoadStatus, 0x7F); });   // RLC_G missing
    CHECK(loader.load(m.access) == Smu8LoadStatus::Timeout);
    CHECK_EQ(m.gpu.messages().size(), 6);
    CHECK(m.gpu.writes_to(hardware::amd_fw::kGc8CpCpcIcBaseLo).empty());
  }
  {
    Machine m(Chip::Stoney);
    AmdPolarisSmu8Loader loader;
    CHECK(loader.prepare(m.arena, m.gart, in.images, Chip::Stoney) == Smu8LoadStatus::Done);
    m.gpu.smc_mailbox_stuck = true;
    CHECK(loader.load(m.access) == Smu8LoadStatus::Timeout);
    CHECK_EQ(m.gpu.messages().size(), 1);
  }
  CHECK(strcmp(smu8_load_status_name(Smu8LoadStatus::TocFailed), "TOC refused") == 0);
}

}  // namespace

int main() {
  test_prepare(Chip::Carrizo);
  test_prepare(Chip::Stoney);
  test_load(Chip::Carrizo);
  test_load(Chip::Stoney);
  test_prepare_failures();
  test_load_failures();
  if (g_failed) {
    printf("AmdPolarisSmu8LoadTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisSmu8LoadTest: all passed\n");
  return 0;
}
