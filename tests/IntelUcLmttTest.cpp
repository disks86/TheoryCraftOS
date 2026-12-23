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

// The local memory translation table (GuCHuC/IntelUcLmtt, docs/Hardware/Intel/GuCHuC.SrIov.md 8) against a VRAM model and a table walker
// written here from the document (not from the unit): both layouts (two-level with HAW 35 and 37, multi-level across the 32 GiB boundary of
// a level-1 entry), the entry encodings, LMEM_CFG on every kind of GT (before Xe2, Xe2 primary by multicast and media, Crescent Island's
// MERT copy, the media read-back), the order of writes (leaves, directories, the root entry; on drop the root entry, the invalidation, then
// the tables), every argument check, allocation failure at every index, tables the owner gives wrongly, a failed invalidation, and four
// threads preparing, populating and dropping different VFs.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLmtt.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t MiB = 1ull << 20, GiB = 1ull << 30;

UcPlatform platform(UcPlatformId id, uint16_t graphics, bool discrete = true, bool media_gt = false, uint16_t media = 0) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media ? media : graphics;
  p.media_gt = media_gt;
  p.discrete = discrete;
  return p;
}
UcPlatform dg2() { return platform(UcPlatformId::Dg2, 1255); }
UcPlatform bmg() { return platform(UcPlatformId::Battlemage, 2001); }

// VRAM: blocks of host memory at device addresses from `next_vram`, 64 KiB aligned.
class FakeVram final : public IUcLmttOwner {
 public:
  struct Block {
    uint8_t* memory = nullptr;
    uint64_t vram = 0, bytes = 0;
    bool live = false;
  };
  uint64_t next_vram = 0x100000000ull;
  int64_t fail_countdown = -1;     // the n-th allocation from now fails (0 = the next)
  bool misalign = false, small = false;
  uint64_t place_at = 0;           // non-zero: the next table is placed at this VRAM address
  bool fail_invalidate = false;

  ~FakeVram() {
    for (Block& b : blocks_) free(b.memory);
  }
  bool allocate_table(uint64_t bytes, UcLmttBlock* out) override {
    std::lock_guard<std::mutex> guard(mutex_);
    ++allocations_;
    if (fail_countdown == 0) return false;
    if (fail_countdown > 0) --fail_countdown;
    const uint64_t rounded = (bytes + 0xFFFF) & ~0xFFFFull;
    Block b;
    b.memory = static_cast<uint8_t*>(aligned_alloc(4096, rounded));
    for (uint64_t i = 0; i < rounded; ++i) b.memory[i] = 0xCC;   // not zeroed: the unit must clear the entries itself
    b.vram = place_at ? place_at : next_vram + (misalign ? 0x1000 : 0);
    place_at = 0;
    next_vram += rounded + 0x10000;
    b.bytes = rounded;
    b.live = true;
    blocks_.push_back(b);
    out->cpu = ByteView(b.memory, small ? bytes - 4 : bytes);
    out->vram = b.vram;
    out->cookie = blocks_.size() - 1;
    log_.push_back("alloc " + std::to_string(bytes));
    return true;
  }
  void release_table(const UcLmttBlock& block) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (block.cookie >= blocks_.size() || !blocks_[block.cookie].live) {
      violations_.push_back("release of a block that is not live");
      return;
    }
    blocks_[block.cookie].live = false;
    log_.push_back("release");
  }
  void table_written(ConstByteView range) override {
    std::lock_guard<std::mutex> guard(mutex_);
    for (const Block& b : blocks_) {
      if (b.live && range.data() >= b.memory && range.data() + range.size() <= b.memory + b.bytes) {
        log_.push_back("write " + std::to_string(b.vram));
        return;
      }
    }
    violations_.push_back("table_written outside a live block");
  }
  void multicast_write32(uint32_t offset, uint32_t value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    multicast_.push_back({offset, value});
  }
  bool invalidate_lmtt() override {
    std::lock_guard<std::mutex> guard(mutex_);
    ++invalidations_;
    log_.push_back("invalidate");
    return !fail_invalidate;
  }

  // The device's view: a dword or qword at a VRAM address, or ~0 when nothing is there.
  uint32_t read32(uint64_t vram) const {
    std::lock_guard<std::mutex> guard(mutex_);
    for (const Block& b : blocks_) {
      if (b.live && vram >= b.vram && vram + 4 <= b.vram + b.bytes) {
        const uint8_t* p = b.memory + (vram - b.vram);
        return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24;
      }
    }
    return 0xFFFFFFFF;
  }
  uint64_t read64(uint64_t vram) const { return read32(vram) | uint64_t{read32(vram + 4)} << 32; }

  uint64_t live() const {
    std::lock_guard<std::mutex> guard(mutex_);
    uint64_t n = 0;
    for (const Block& b : blocks_) n += b.live;
    return n;
  }
  uint64_t allocations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return allocations_;
  }
  uint32_t invalidations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return invalidations_;
  }
  std::vector<std::string> take_log() {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<std::string> out = log_;
    log_.clear();
    return out;
  }
  std::vector<std::pair<uint32_t, uint32_t>> multicast() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return multicast_;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }

 private:
  mutable std::mutex mutex_;
  std::vector<Block> blocks_;
  std::vector<std::string> log_, violations_;
  std::vector<std::pair<uint32_t, uint32_t>> multicast_;
  uint64_t allocations_ = 0;
  uint32_t invalidations_ = 0;
};

// The hardware's walk, from 8: LMEM_CFG -> root -> (level 1 ->) leaf. False when an entry on the way is invalid.
bool walk(const FakeVram& vram, uint32_t lmem_cfg, bool multi_level, uint32_t haw, uint32_t vfid, uint64_t offset, uint64_t* out) {
  if (!(lmem_cfg & 0x80000000u)) return false;
  const uint64_t root = uint64_t{lmem_cfg & 0x7FFFFFFF} * 0x10000;
  if (!multi_level) {
    const uint32_t pde = vram.read32(root + 4 * vfid);
    if (!(pde & 1)) return false;
    const uint64_t pt = uint64_t{(pde >> 4) & ((1u << (haw - 13 - 4 + 1)) - 1)} * 0x10000;
    const uint32_t pte = vram.read32(pt + 4 * (offset >> 21));
    if (!(pte & 1)) return false;
    *out = uint64_t{(pte >> 5) & ((1u << (haw - 17 - 5 + 1)) - 1)} * (2 * MiB) + (offset & (2 * MiB - 1));
    return true;
  }
  const uint64_t l2 = vram.read64(root + 8 * vfid);
  if (!(l2 & 1)) return false;
  const uint64_t l1 = vram.read64(((l2 >> 4) & 0xFFFFFFFFull) * 0x10000 + 8 * (offset >> 35));
  if (!(l1 & 1)) return false;
  const uint32_t l0 = vram.read32(((l1 >> 4) & 0xFFFFFFFFull) * 0x10000 + 4 * ((offset >> 21) & 0x3FFF));
  if (!(l0 & 1)) return false;
  *out = uint64_t{l0 >> 5} * (2 * MiB) + (offset & (2 * MiB - 1));
  return true;
}

void test_encodings() {
  CHECK(uc_lmtt2_pde(0x30000) == 0x31 && uc_lmtt2_pte(0x400000) == 0x41);
  CHECK(uc_lmttml_pde(0x10000) == 0x11 && uc_lmttml_pde(0xFFFFFFFF0000ull) == 0xFFFFFFFF1ull && uc_lmttml_pte(0xFFFFFFE00000ull) == 0xFFFFFFE1u);
  CHECK(uc_lmem_cfg(0x20000) == 0x80000002u && uc_lmem_cfg(0) == 0x80000000u);
  CHECK(uc_lmtt_layout(dg2()) == UcLmttLayout::TwoLevel && uc_lmtt_layout(platform(UcPlatformId::Pvc, 1260)) == UcLmttLayout::MultiLevel);
  CHECK(uc_lmtt_layout(bmg()) == UcLmttLayout::MultiLevel && uc_has_lmtt(bmg()) && !uc_has_lmtt(platform(UcPlatformId::LunarLake, 2004, false)));
  FakeVram vram;
  UcLmtt a(vram, dg2()), b(vram, dg2(), UcLmttOptions{true}), c(vram, bmg());
  CHECK(a.haw() == 35 && a.max_vf_bytes() == 32 * GiB && b.haw() == 37 && b.max_vf_bytes() == 128 * GiB && c.haw() == 48);
  UcLmtt integrated(vram, platform(UcPlatformId::LunarLake, 2004, false));
  RegisterModel gt("gt", 0x200000);
  CHECK(integrated.init() == UcLmttStatus::NotDiscrete && integrated.program(gt, platform(UcPlatformId::LunarLake, 2004, false)) == UcLmttStatus::NotDiscrete);
  CHECK(a.program(gt, dg2()) == UcLmttStatus::NotReady && a.prepare(1, 2 * MiB) == UcLmttStatus::NotReady);
  CHECK(vram.allocations() == 0);
}

void test_program() {
  {
    // Before Xe2: 0xcf58.
    FakeVram vram;
    UcLmtt lmtt(vram, dg2());
    CHECK(lmtt.init() == UcLmttStatus::Ok && (lmtt.root_vram() & 0xFFFF) == 0);
    RegisterModel gt("gt", 0x200000);
    CHECK(lmtt.program(gt, dg2()) == UcLmttStatus::Ok);
    const std::vector<RegisterModel::Write> w = gt.writes();
    CHECK(w.size() == 1 && w[0].offset == 0xcf58 && w[0].value == (0x80000000u | (lmtt.root_vram() >> 16)));
    CHECK(vram.multicast().empty());
    CHECK(lmtt.init() == UcLmttStatus::Ok && vram.allocations() == 1);   // once
  }
  {
    // Xe2: the primary GT by multicast, the media GT directly (read back from media version 35).
    FakeVram vram;
    UcLmtt lmtt(vram, bmg());
    CHECK(lmtt.init() == UcLmttStatus::Ok);
    RegisterModel gt("gt", 0x200000), media("media", 0x200000);
    CHECK(lmtt.program(gt, bmg()) == UcLmttStatus::Ok);
    CHECK(gt.writes().empty() && vram.multicast().size() == 1 && vram.multicast()[0].first == 0x48b0);
    const uint32_t value = vram.multicast()[0].second;
    CHECK(value == (0x80000000u | (lmtt.root_vram() >> 16)));
    CHECK(lmtt.program(media, platform(UcPlatformId::Battlemage, 2001, true, true, 2000)) == UcLmttStatus::Ok);
    CHECK(media.writes().size() == 1 && media.writes()[0].offset == 0x48b0 && media.writes()[0].value == value);
    RegisterModel stuck("stuck", 0x200000);
    stuck.define(0x48b0).read_only();
    const UcPlatform ptl_media = platform(UcPlatformId::PantherLake, 3000, true, true, 3500);
    CHECK(lmtt.program(stuck, ptl_media) == UcLmttStatus::ReadBackMismatch);
    RegisterModel fine("fine", 0x200000);
    CHECK(lmtt.program(fine, ptl_media) == UcLmttStatus::Ok);
  }
  {
    // Crescent Island: the multicast register and MERT_LMEM_CFG.
    FakeVram vram;
    const UcPlatform cri = platform(UcPlatformId::CrescentIsland, 3511);
    UcLmtt lmtt(vram, cri);
    CHECK(lmtt.init() == UcLmttStatus::Ok);
    RegisterModel gt("gt", 0x200000);
    CHECK(lmtt.program(gt, cri) == UcLmttStatus::Ok);
    CHECK(gt.writes().size() == 1 && gt.writes()[0].offset == 0x1448b0 && vram.multicast().size() == 1);
  }
  {
    // A root the owner gives wrongly: misaligned, short, or beyond what LMEM_CFG holds.
    FakeVram vram;
    UcLmtt lmtt(vram, dg2());
    vram.misalign = true;
    CHECK(lmtt.init() == UcLmttStatus::BadTable);
    vram.misalign = false;
    vram.small = true;
    CHECK(lmtt.init() == UcLmttStatus::BadTable);
    vram.small = false;
    vram.place_at = 1ull << 47;
    CHECK(lmtt.init() == UcLmttStatus::BadTable);
    vram.fail_countdown = 0;
    CHECK(lmtt.init() == UcLmttStatus::OutOfMemory);
    CHECK(vram.live() == 0 && vram.violations().empty());
  }
}

uint32_t cfg_of(const UcLmtt& lmtt) { return uc_lmem_cfg(lmtt.root_vram()); }

void test_two_level() {
  for (const bool large : {false, true}) {
    FakeVram vram;
    UcLmtt lmtt(vram, dg2(), UcLmttOptions{large});
    CHECK(lmtt.init() == UcLmttStatus::Ok);
    vram.take_log();
    const uint32_t haw = large ? 37 : 35;
    CHECK(lmtt.prepare(3, 1 * GiB) == UcLmttStatus::Ok && lmtt.prepared_bytes(3) == 1 * GiB);
    // One whole page table (16384 or 65536 entries of 4 bytes), then the root entry, then the invalidation.
    const std::vector<std::string> log = vram.take_log();
    CHECK(log.size() == 4 && log[0] == std::string("alloc ") + std::to_string(large ? 256 * 1024 : 64 * 1024));
    CHECK(log.size() == 4 && log[2] == "write " + std::to_string(lmtt.root_vram()) && log[3] == "invalidate");
    uint64_t out = 0;
    CHECK(!walk(vram, cfg_of(lmtt), false, haw, 3, 0, &out));   // nothing mapped yet
    const uint64_t far = large ? 100 * GiB : 30 * GiB;            // VRAM beyond 4 GiB, within the HAW
    const UcLmttExtent extents[] = {{0x200000000ull, 512 * MiB}, {far, 512 * MiB}};
    CHECK(lmtt.populate(3, 0, ArrayView<const UcLmttExtent>(extents, 2)) == UcLmttStatus::Ok);
    for (uint64_t offset = 0; offset < 1 * GiB; offset += 2 * MiB) {
      const uint64_t expected = offset < 512 * MiB ? 0x200000000ull + offset : far + (offset - 512 * MiB);
      CHECK(walk(vram, cfg_of(lmtt), false, haw, 3, offset + 0x1234, &out) && out == expected + 0x1234);
      uint64_t mine = 0;
      CHECK(lmtt.translate(3, offset + 0x1234, &mine) && mine == out);
    }
    CHECK(!walk(vram, cfg_of(lmtt), false, haw, 3, 1 * GiB, &out) && !lmtt.translate(3, 1 * GiB, &out));
    CHECK(!walk(vram, cfg_of(lmtt), false, haw, 3, lmtt.max_vf_bytes() - 2 * MiB, &out));   // the table covers the whole HAW
    for (uint32_t vf = 0; vf < 64; ++vf) {
      if (vf != 3) CHECK(!walk(vram, cfg_of(lmtt), false, haw, vf, 0, &out));
    }
    // Exact leaf dword: VRAM / 2 MiB in bits (HAW-17):5, valid.
    const uint64_t pt = uint64_t{(vram.read32(lmtt.root_vram() + 12) >> 4) & ((1u << (haw - 16)) - 1)} << 16;
    CHECK(vram.read32(pt) == ((0x200000000ull >> 21) << 5 | 1));
    // Remap a part.
    const UcLmttExtent again[] = {{0x40000000, 4 * MiB}};
    CHECK(lmtt.populate(3, 512 * MiB, ArrayView<const UcLmttExtent>(again, 1)) == UcLmttStatus::Ok);
    CHECK(walk(vram, cfg_of(lmtt), false, haw, 3, 514 * MiB, &out) && out == 0x40000000 + 2 * MiB);
    CHECK(walk(vram, cfg_of(lmtt), false, haw, 3, 516 * MiB, &out) && out == far + 4 * MiB);
    // Drop: the root entry, the invalidation, then the table.
    vram.take_log();
    CHECK(lmtt.drop(3) == UcLmttStatus::Ok);
    const std::vector<std::string> dropped = vram.take_log();
    CHECK(dropped.size() == 3 && dropped[0] == "write " + std::to_string(lmtt.root_vram()) && dropped[1] == "invalidate" && dropped[2] == "release");
    CHECK(vram.read32(lmtt.root_vram() + 12) == 0 && lmtt.prepared_bytes(3) == 0 && vram.live() == 1);
    CHECK(lmtt.drop(3) == UcLmttStatus::Ok);   // nothing to drop
    CHECK(vram.violations().empty());
  }
}

void test_multi_level() {
  FakeVram vram;
  UcLmtt lmtt(vram, bmg());
  CHECK(lmtt.init() == UcLmttStatus::Ok);
  vram.take_log();
  // 40 GiB: two level-0 tables (each 32 GiB), one level-1 table.
  CHECK(lmtt.prepare(5, 40 * GiB) == UcLmttStatus::Ok);
  const std::vector<std::string> log = vram.take_log();
  // (each new table is cleared and written back first)
  CHECK(log.size() == 7 && log[0] == "alloc 65536" && log[2] == "alloc 131072");
  CHECK(log.size() == 7 && log[5] == "write " + std::to_string(lmtt.root_vram()) && log[6] == "invalidate");
  // Level 2 entry: next table / 64 KiB in 35:4, valid.
  const uint64_t l2 = vram.read64(lmtt.root_vram() + 8 * 5);
  CHECK((l2 & 1) && (l2 >> 36) == 0);
  // VRAM above 4 GiB and above 2^40, across the 32 GiB boundary of the level-1 entries.
  const UcLmttExtent extents[] = {{0x30000000000ull, 31 * GiB}, {0x1000000000ull, 2 * GiB}, {0x200000ull, 7 * GiB}};
  CHECK(lmtt.populate(5, 0, ArrayView<const UcLmttExtent>(extents, 3)) == UcLmttStatus::Ok);
  uint64_t out = 0;
  const uint64_t probes[] = {0, 31 * GiB - 2 * MiB, 31 * GiB, 32 * GiB - 2 * MiB, 32 * GiB, 33 * GiB - 2 * MiB, 33 * GiB, 40 * GiB - 2 * MiB};
  const uint64_t expect[] = {0x30000000000ull, 0x30000000000ull + 31 * GiB - 2 * MiB, 0x1000000000ull, 0x1000000000ull + GiB - 2 * MiB,
                             0x1000000000ull + GiB, 0x1000000000ull + 2 * GiB - 2 * MiB, 0x200000ull, 0x200000ull + 7 * GiB - 2 * MiB};
  for (size_t i = 0; i < 8; ++i) {
    CHECK(walk(vram, cfg_of(lmtt), true, 48, 5, probes[i] + 77, &out) && out == expect[i] + 77);
    uint64_t mine = 0;
    CHECK(lmtt.translate(5, probes[i] + 77, &mine) && mine == out);
  }
  CHECK(!walk(vram, cfg_of(lmtt), true, 48, 5, 40 * GiB, &out) && !walk(vram, cfg_of(lmtt), true, 48, 5, 64 * GiB, &out));
  CHECK(!walk(vram, cfg_of(lmtt), true, 48, 4, 0, &out) && !lmtt.translate(4, 0, &out));
  // The highest VRAM a leaf holds (bits 31:5 of VRAM / 2 MiB: below 2^48).
  const UcLmttExtent top[] = {{(1ull << 48) - 2 * MiB, 2 * MiB}};
  CHECK(lmtt.populate(5, 0, ArrayView<const UcLmttExtent>(top, 1)) == UcLmttStatus::Ok);
  CHECK(walk(vram, cfg_of(lmtt), true, 48, 5, 0, &out) && out == (1ull << 48) - 2 * MiB);
  const UcLmttExtent beyond[] = {{1ull << 48, 2 * MiB}};
  CHECK(lmtt.populate(5, 0, ArrayView<const UcLmttExtent>(beyond, 1)) == UcLmttStatus::BadAddress);
  CHECK(lmtt.drop(5) == UcLmttStatus::Ok && vram.live() == 1);
  // The largest VF: 2^48 bytes needs 8192 level-0 tables (512 MiB of VRAM); more is refused before any allocation.
  const uint64_t before = vram.allocations();
  CHECK(lmtt.prepare(6, (1ull << 48) + 2 * MiB) == UcLmttStatus::BadSize && vram.allocations() == before);
  CHECK(vram.violations().empty());
}

void test_failures() {
  FakeVram vram;
  UcLmtt lmtt(vram, dg2());
  CHECK(lmtt.init() == UcLmttStatus::Ok);
  const UcLmttExtent one[] = {{0x200000, 2 * MiB}};
  // VF numbers and sizes.
  CHECK(lmtt.prepare(0, 2 * MiB) == UcLmttStatus::BadVf && lmtt.prepare(64, 2 * MiB) == UcLmttStatus::BadVf);
  CHECK(lmtt.populate(0, 0, ArrayView<const UcLmttExtent>(one, 1)) == UcLmttStatus::BadVf && lmtt.drop(64) == UcLmttStatus::BadVf);
  CHECK(lmtt.prepare(1, 0) == UcLmttStatus::BadSize && lmtt.prepare(1, 3 * MiB) == UcLmttStatus::BadSize);
  CHECK(lmtt.prepare(1, 32 * GiB + 2 * MiB) == UcLmttStatus::BadSize);
  CHECK(lmtt.populate(1, 0, ArrayView<const UcLmttExtent>(one, 1)) == UcLmttStatus::NotPrepared);
  CHECK(lmtt.prepare(1, 32 * GiB) == UcLmttStatus::Ok && lmtt.prepare(1, 2 * MiB) == UcLmttStatus::AlreadyPrepared);
  CHECK(lmtt.drop(1) == UcLmttStatus::Ok);
  CHECK(lmtt.prepare(1, 8 * MiB) == UcLmttStatus::Ok);
  // Extents: alignment, size 0, VRAM beyond the HAW, wrap, past the prepared size; nothing written on failure.
  const uint32_t invalidations = vram.invalidations();
  const UcLmttExtent bad_align[] = {{0x200000, 2 * MiB}, {0x300000, 2 * MiB}};
  const UcLmttExtent bad_size[] = {{0x200000, 1 * MiB}};
  const UcLmttExtent empty[] = {{0x200000, 0}};
  const UcLmttExtent too_high[] = {{32 * GiB, 2 * MiB}};
  const UcLmttExtent wraps[] = {{32 * GiB - 2 * MiB, 4 * MiB}};
  const UcLmttExtent too_much[] = {{0x200000, 6 * MiB}, {0x2000000, 4 * MiB}};
  CHECK(lmtt.populate(1, 0, ArrayView<const UcLmttExtent>(bad_align, 2)) == UcLmttStatus::BadAddress);
  CHECK(lmtt.populate(1, 0, ArrayView<const UcLmttExtent>(bad_size, 1)) == UcLmttStatus::BadAddress);
  CHECK(lmtt.populate(1, 0, ArrayView<const UcLmttExtent>(empty, 1)) == UcLmttStatus::BadAddress);
  CHECK(lmtt.populate(1, 0, ArrayView<const UcLmttExtent>(too_high, 1)) == UcLmttStatus::BadAddress);
  CHECK(lmtt.populate(1, 0, ArrayView<const UcLmttExtent>(wraps, 1)) == UcLmttStatus::BadAddress);
  CHECK(lmtt.populate(1, 0, ArrayView<const UcLmttExtent>(too_much, 2)) == UcLmttStatus::OutOfRange);
  CHECK(lmtt.populate(1, 1 * MiB, ArrayView<const UcLmttExtent>(one, 1)) == UcLmttStatus::BadAddress);
  CHECK(lmtt.populate(1, 10 * MiB, ArrayView<const UcLmttExtent>(one, 1)) == UcLmttStatus::OutOfRange);
  CHECK(lmtt.populate(1, 8 * MiB, ArrayView<const UcLmttExtent>(one, 1)) == UcLmttStatus::OutOfRange);
  CHECK(vram.invalidations() == invalidations);
  uint64_t out = 0;
  CHECK(!lmtt.translate(1, 0, &out));
  CHECK(lmtt.populate(1, 6 * MiB, ArrayView<const UcLmttExtent>(one, 1)) == UcLmttStatus::Ok && lmtt.translate(1, 6 * MiB, &out) && out == 0x200000);
  CHECK(lmtt.populate(1, 0, ArrayView<const UcLmttExtent>()) == UcLmttStatus::Ok);
  // A failed invalidation on drop keeps the tables (the device may still walk them); a later drop gives them back.
  vram.fail_invalidate = true;
  CHECK(lmtt.drop(1) == UcLmttStatus::InvalidateFailed && vram.live() == 2);
  vram.fail_invalidate = false;
  CHECK(lmtt.drop(1) == UcLmttStatus::Ok && vram.live() == 1);
  // A page table the owner places beyond what a directory entry holds (2^HAW).
  vram.place_at = 32 * GiB;
  CHECK(lmtt.prepare(2, 2 * MiB) == UcLmttStatus::BadTable && vram.live() == 1);
  // Allocation failure at every index of a multi-level prepare: nothing kept.
  FakeVram v2;
  UcLmtt ml(v2, bmg());
  CHECK(ml.init() == UcLmttStatus::Ok);
  for (int64_t index = 0; index < 2; ++index) {
    v2.fail_countdown = index;
    CHECK(ml.prepare(7, 40 * GiB) == UcLmttStatus::OutOfMemory && v2.live() == 1 && ml.prepared_bytes(7) == 0);
  }
  v2.fail_countdown = -1;
  v2.misalign = true;
  CHECK(ml.prepare(7, 40 * GiB) == UcLmttStatus::BadTable && v2.live() == 1);
  v2.misalign = false;
  CHECK(ml.prepare(7, 40 * GiB) == UcLmttStatus::Ok && v2.live() == 3);
  ml.release();
  CHECK(v2.live() == 0 && ml.prepare(7, 2 * MiB) == UcLmttStatus::NotReady);
  CHECK(vram.violations().empty() && v2.violations().empty());
}

void test_threads() {
  FakeVram vram;
  UcLmtt lmtt(vram, bmg());
  CHECK(lmtt.init() == UcLmttStatus::Ok);
  std::atomic<int> bad{0};
  std::vector<std::thread> workers;
  for (uint32_t t = 0; t < 4; ++t) {
    workers.emplace_back([&, t] {
      for (uint32_t round = 0; round < 50; ++round) {
        const uint32_t vf = 1 + t * 8 + round % 8;
        const uint64_t base = (uint64_t{t} << 40) + uint64_t{round} * 64 * MiB;
        const UcLmttExtent e[] = {{base, 64 * MiB}};
        if (lmtt.prepare(vf, 64 * MiB) != UcLmttStatus::Ok) ++bad;
        if (lmtt.populate(vf, 0, ArrayView<const UcLmttExtent>(e, 1)) != UcLmttStatus::Ok) ++bad;
        uint64_t out = 0;
        if (!walk(vram, cfg_of(lmtt), true, 48, vf, 62 * MiB, &out) || out != base + 62 * MiB) ++bad;
        if (lmtt.drop(vf) != UcLmttStatus::Ok) ++bad;
      }
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK(bad == 0 && vram.live() == 1 && vram.violations().empty());
}

}  // namespace

int main() {
  test_encodings();
  test_program();
  test_two_level();
  test_multi_level();
  test_failures();
  test_threads();
  if (g_failed) {
    printf("IntelUcLmttTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcLmttTest: all passed\n");
  return 0;
}
