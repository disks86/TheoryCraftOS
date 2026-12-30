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

// Host test of docs/Hardware/Intel/XeHPG.md 13.4 (IntelXeHpgSriov.cpp): VF detection, the VF count per part, the GGTT entries handed to
// a VF (bits 11:2 and the present bit, through IntelMemGgtt), the LMTT entry encodings of both widths worked out by hand from 13.4, the
// directory and page tables in a model of local memory reached through BAR 2 (walked back independently of the unit), LMEM_CFG, and every
// refusal: other parts, bad VFs and chunks, a VF assigned twice, a window that does not reach the tables, dead and stuck memory, a full
// allocator, and four threads assigning and releasing VFs at once.
#include <stdio.h>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#define XEHPG_TEST_RIG
#include "DmaArena.hpp"
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgSriov.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::CacheLevel;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kMiB = 1ull << 20;
constexpr uint64_t kGiB = 1ull << 30;

XeHpgIdentity make(uint16_t id, uint8_t rev = 8) {
  XeHpgIdentity out;
  if (identify(id, rev, nullptr, &out) != XeHpgStatus::Ok) printf("identify 0x%x failed\n", id);
  return out;
}

// The CPU's window onto local memory (BAR 2): sparse 32-bit cells, all zero until written; stale contents can be planted first.
class FakeLocalWindow final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeLocalWindow(uint64_t length) : length_(length) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> g(mutex_);
    if (dead || offset + bytes > length_) return ~uint64_t{0};
    if (bytes == 8) return cell(offset) | (uint64_t{cell(offset + 4)} << 32);
    return cell(offset);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> g(mutex_);
    ++writes;
    if (dead || stuck || offset + bytes > length_) return;
    cells_[offset] = static_cast<uint32_t>(value);
    if (bytes == 8) cells_[offset + 4] = static_cast<uint32_t>(value >> 32);
  }
  uint64_t length() const override { return length_; }
  void plant(uint64_t offset, uint32_t value) { cells_[offset] = value; }
  uint32_t peek(uint64_t offset) {
    std::lock_guard<std::mutex> g(mutex_);
    return cell(offset);
  }
  bool dead = false, stuck = false;
  uint64_t writes = 0;

 private:
  uint32_t cell(uint64_t offset) const {
    auto it = cells_.find(offset);
    return it == cells_.end() ? 0 : it->second;
  }
  uint64_t length_;
  std::map<uint64_t, uint32_t> cells_;
  std::mutex mutex_;
};

LocalMemoryLayout layout(uint64_t usable, uint64_t visible) {
  LocalMemoryLayout l;
  l.usable_bytes = usable;
  l.cpu_visible_bytes = visible;
  return l;
}

// An independent walk of 13.4's 37-bit tables: root entry bits 24:4 x 64 KiB, PTE bits 20:5 x 2 MiB.
bool walk37(FakeLocalWindow& w, uint64_t directory, uint32_t vf, uint64_t offset, uint64_t* physical) {
  const uint32_t root = w.peek(directory + 4ull * vf);
  if ((root & 1) == 0) return false;
  const uint64_t table = uint64_t{(root >> 4) & 0x1fffff} * 65536;
  const uint32_t pte = w.peek(table + 4 * (offset >> 21));
  if ((pte & 1) == 0) return false;
  *physical = uint64_t{(pte >> 5) & 0xffff} * (2 * kMiB) + (offset & (2 * kMiB - 1));
  return true;
}

void test_detection_and_counts() {
  drivertest::RegisterModel bar0("bar0", 16 * kMiB);
  bool vf = true;
  CHECK(detect_virtual_function(bar0, &vf) == XeHpgStatus::Ok && !vf);
  bar0.poke(kVfCapReg, 1);
  CHECK(detect_virtual_function(bar0, &vf) == XeHpgStatus::Ok && vf);
  bar0.poke(kVfCapReg, 0xfffffffe);   // only bit 0 counts
  CHECK(detect_virtual_function(bar0, &vf) == XeHpgStatus::Ok && !vf);
  bar0.poke(kVfCapReg, 0xffffffff);
  CHECK(detect_virtual_function(bar0, &vf) == XeHpgStatus::Dead);

  CHECK(sriov_total_vfs(make(0x56C0), 31) == 31);       // ATS-M150
  CHECK(sriov_total_vfs(make(0x56C1), 7) == 7);         // ATS-M75
  CHECK(sriov_total_vfs(make(0x56C0), 200) == 63);      // the root directory holds VFs 1 to 63
  CHECK(sriov_total_vfs(make(0x56A0), 31) == 0);        // DG2 consumer parts are not SR-IOV PFs
  CHECK(sriov_total_vfs(XeHpgIdentity{}, 31) == 0);
}

void test_ggtt_entries() {
  const XeHpgIdentity ats = make(0x56C0);
  uint64_t e = 0;
  CHECK(ggtt_vf_entry(ats, 1, &e) == XeHpgStatus::Ok && e == 0x5);
  CHECK(ggtt_vf_entry(ats, 63, &e) == XeHpgStatus::Ok && e == ((63ull << 2) | 1) && ggtt_entry_vf(e) == 63);
  CHECK(ggtt_vf_entry(ats, 0, &e) == XeHpgStatus::BadArgument);
  CHECK(ggtt_vf_entry(ats, 64, &e) == XeHpgStatus::BadArgument);
  CHECK(ggtt_vf_entry(make(0x56A0), 1, &e) == XeHpgStatus::Unsupported);
  CHECK(ggtt_entry_vf(0x12340000ull | (5ull << 2) | 3) == 5);

  // Through IntelMemGgtt: a reserved range handed to VF 3, the rest untouched, given back to the scratch page.
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  xehpgtest::GtRig rig(bar0, time, ats, false, {0xFFFFFFFF, 0xF, 0, 0, 4});
  hardware::intel_mem::IntelMemTlb tlb(rig.uncore, &rig.mcr);
  drivertest::RegisterModel gtt("gtt", kGgttEntries * 8);
  drivertest::DmaArena arena;
  auto ggtt = std::make_unique<hardware::intel_mem::IntelMemGgtt>(gtt, rig.uncore, tlb, arena);
  hardware::intel_mem::GgttConfig c;
  CHECK(ggtt_config(ats, 0x7fff0000, &c) == XeHpgStatus::Ok);
  CHECK(ggtt->initialize(c) == MemStatus::Ok);
  const uint64_t start = 256 * kMiB, bytes = 2 * kMiB + 4096;   // more than one batch of 256 entries
  CHECK(ggtt->reserve(start, bytes) == MemStatus::Ok);
  CHECK(assign_ggtt_to_vf(ats, *ggtt, start, bytes, 3) == XeHpgStatus::Ok);
  for (uint64_t i = 0; i < bytes / 4096; ++i) {
    if (gtt.peek(((start >> 12) + i) * 8) != ((3ull << 2) | 1)) {
      CHECK(!"VF entry");
      break;
    }
  }
  CHECK(gtt.peek(((start >> 12) - 1) * 8) == ggtt->scratch_entry());
  CHECK(gtt.peek(((start + bytes) >> 12) * 8) == ggtt->scratch_entry());
  CHECK(ggtt_entry_vf(ggtt->entry(start >> 12)) == 3);
  CHECK(ggtt->unbind(start, bytes) == MemStatus::Ok && gtt.peek((start >> 12) * 8) == ggtt->scratch_entry());
  // Refusals: unaligned, empty, outside an allocation (IntelMemGgtt's answer), VF 0, another part.
  CHECK(assign_ggtt_to_vf(ats, *ggtt, start + 1, 4096, 3) == XeHpgStatus::BadArgument);
  CHECK(assign_ggtt_to_vf(ats, *ggtt, start, 0, 3) == XeHpgStatus::BadArgument);
  CHECK(assign_ggtt_to_vf(ats, *ggtt, start, 100, 3) == XeHpgStatus::BadArgument);
  CHECK(assign_ggtt_to_vf(ats, *ggtt, 512 * kMiB, 4096, 3) == XeHpgStatus::BadArgument);
  CHECK(assign_ggtt_to_vf(ats, *ggtt, start, 4096, 0) == XeHpgStatus::BadArgument);
  CHECK(assign_ggtt_to_vf(make(0x56A0), *ggtt, start, 4096, 1) == XeHpgStatus::Unsupported);
}

void test_encodings() {
  // 37-bit: root pointer bits 24:4 in 64 KiB units, PTE bits 20:5 in 2 MiB units, bit 0 valid.
  uint32_t e = 0;
  CHECK(lmtt_root_entry(LmttWidth::Bits37, 0x30000, &e) && e == ((3u << 4) | 1));
  CHECK(lmtt_root_entry(LmttWidth::Bits37, (1ull << 37) - 65536, &e) && e == ((0x1fffffu << 4) | 1));
  CHECK(!lmtt_root_entry(LmttWidth::Bits37, 1ull << 37, &e));
  CHECK(!lmtt_root_entry(LmttWidth::Bits37, 0x31000, &e));
  CHECK(lmtt_page_entry(LmttWidth::Bits37, 6 * kMiB, &e) && e == ((3u << 5) | 1));
  CHECK(lmtt_page_entry(LmttWidth::Bits37, (1ull << 37) - 2 * kMiB, &e) && e == ((0xffffu << 5) | 1));
  CHECK(!lmtt_page_entry(LmttWidth::Bits37, 1ull << 37, &e));
  CHECK(!lmtt_page_entry(LmttWidth::Bits37, 3 * kMiB, &e));
  // 35-bit: bits 22:4 and 18:5, below 32 GiB.
  CHECK(lmtt_root_entry(LmttWidth::Bits35, (1ull << 35) - 65536, &e) && e == ((0x7ffffu << 4) | 1));
  CHECK(!lmtt_root_entry(LmttWidth::Bits35, 1ull << 35, &e));
  CHECK(lmtt_page_entry(LmttWidth::Bits35, (1ull << 35) - 2 * kMiB, &e) && e == ((0x3fffu << 5) | 1));
  CHECK(!lmtt_page_entry(LmttWidth::Bits35, 1ull << 35, &e));
  CHECK(lmtt_format(LmttWidth::Bits37).entries_per_table == 65536 && lmtt_table_bytes(LmttWidth::Bits37) == 256 * 1024);
  CHECK(lmtt_format(LmttWidth::Bits35).entries_per_table == 16384 && lmtt_table_bytes(LmttWidth::Bits35) == 64 * 1024);
  // Decoders, and the valid bit.
  CHECK(lmtt_root_address(LmttWidth::Bits37, (3u << 4) | 1) == 0x30000);
  CHECK(lmtt_root_address(LmttWidth::Bits37, 3u << 4) == 0);
  CHECK(lmtt_root_address(LmttWidth::Bits35, (0xffffffu << 4) | 1) == (0x7ffffull << 16));   // bits above 22 are not the 35-bit pointer
  CHECK(lmtt_page_address(LmttWidth::Bits37, (3u << 5) | 1) == 6 * kMiB);
  CHECK(lmtt_page_address(LmttWidth::Bits35, (0xffffu << 5) | 1) == (0x3fffull << 21));
  // LMEM_CFG: bit 31 | directory / 64 KiB.
  uint32_t v = 0;
  CHECK(lmem_cfg_value(LmttWidth::Bits37, 0x120000, &v) && v == (0x80000000u | 0x12));
  CHECK(!lmem_cfg_value(LmttWidth::Bits37, 0x121000, &v));
  CHECK(!lmem_cfg_value(LmttWidth::Bits35, 1ull << 35, &v));
}

void test_lmtt() {
  const XeHpgIdentity ats = make(0x56C0);
  XeHpgLocalMemory local;
  CHECK(local.initialize(layout(16 * kGiB, 256 * kMiB), 8 * kMiB) == XeHpgStatus::Ok);
  FakeLocalWindow window(256 * kMiB);
  // Stale bytes where the tables will go: every entry must be written, valid or not.
  for (uint64_t o = 8 * kMiB; o < 10 * kMiB; o += 4) window.plant(o, 0xdeadbeef);
  auto lmtt = std::make_unique<XeHpgLmtt>(ats, local, window);
  uint64_t chunks[3] = {1 * kGiB, 1 * kGiB + 2 * kMiB, 12 * kGiB};
  CHECK(lmtt->assign(1, ArrayView<const uint64_t>(chunks, 3)) == XeHpgStatus::NotReady);
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  xehpgtest::GtRig rig(bar0, time, ats, false, {0xFFFFFFFF, 0xF, 0, 0, 4});
  CHECK(lmtt->enable(rig.uncore) == XeHpgStatus::NotReady);

  CHECK(lmtt->initialize() == XeHpgStatus::Ok && lmtt->ready());
  CHECK(lmtt->initialize() == XeHpgStatus::Busy);
  const uint64_t dir = lmtt->directory();
  CHECK(dir == 8 * kMiB && (dir % 65536) == 0);
  for (uint32_t i = 0; i < 64; ++i) CHECK(window.peek(dir + 4 * i) == 0);

  CHECK(lmtt->assign(5, ArrayView<const uint64_t>(chunks, 3)) == XeHpgStatus::Ok);
  const uint64_t table = lmtt->table_of(5);
  CHECK(table != 0 && (table % 65536) == 0 && table + 256 * 1024 <= 256 * kMiB);
  CHECK(window.peek(dir + 4 * 5) == ((static_cast<uint32_t>(table >> 16) << 4) | 1));
  CHECK(window.peek(table) == ((512u << 5) | 1) && window.peek(table + 4) == ((513u << 5) | 1));
  CHECK(window.peek(table + 8) == ((6144u << 5) | 1));
  for (uint64_t i = 3; i < 65536; i += 997) CHECK(window.peek(table + 4 * i) == 0);
  CHECK(window.peek(table + 4 * 65535) == 0);
  CHECK(window.peek(dir + 4 * 4) == 0 && window.peek(dir + 4 * 6) == 0 && window.peek(dir) == 0);
  // The unit's walk and an independent one agree.
  uint64_t phys = 0;
  CHECK(walk37(window, dir, 5, 2 * kMiB + 0x1234, &phys) && phys == 1 * kGiB + 2 * kMiB + 0x1234);
  CHECK(lmtt->translate(5, 2 * kMiB + 0x1234).value_or(0) == 1 * kGiB + 2 * kMiB + 0x1234);
  CHECK(lmtt->translate(5, 4 * kMiB + 1).value_or(0) == 12 * kGiB + 1);
  CHECK(!lmtt->translate(5, 6 * kMiB).has_value());
  CHECK(!lmtt->translate(4, 0).has_value());
  CHECK(!lmtt->translate(5, 1ull << 37).has_value());

  // LMEM_CFG.
  bar0.regs.clear_log();
  CHECK(lmtt->enable(rig.uncore) == XeHpgStatus::Ok);
  CHECK(bar0.regs.writes_to(kLmemCfg).size() == 1 && bar0.regs.writes_to(kLmemCfg).back() == (0x80000000u | (dir >> 16)));
  CHECK(lmtt->disable(rig.uncore) == XeHpgStatus::Ok && bar0.regs.peek(kLmemCfg) == 0);
  bar0.regs.define(kLmemCfg).read_only();
  CHECK(lmtt->enable(rig.uncore) == XeHpgStatus::Invalid);
  bar0.regs.define(kLmemCfg).read_only().reset_value(0xffffffff);
  CHECK(lmtt->enable(rig.uncore) == XeHpgStatus::Dead);
  CHECK(lmtt->disable(rig.uncore) == XeHpgStatus::Dead);

  // Refusals.
  CHECK(lmtt->assign(5, ArrayView<const uint64_t>(chunks, 1)) == XeHpgStatus::Busy);
  CHECK(lmtt->assign(0, ArrayView<const uint64_t>(chunks, 1)) == XeHpgStatus::BadArgument);
  CHECK(lmtt->assign(64, ArrayView<const uint64_t>(chunks, 1)) == XeHpgStatus::BadArgument);
  CHECK(lmtt->assign(6, ArrayView<const uint64_t>()) == XeHpgStatus::BadArgument);
  const uint64_t odd = 1 * kGiB + kMiB, outside = 16 * kGiB, last = 16 * kGiB - 2 * kMiB;
  CHECK(lmtt->assign(6, ArrayView<const uint64_t>(&odd, 1)) == XeHpgStatus::BadArgument);
  CHECK(lmtt->assign(6, ArrayView<const uint64_t>(&outside, 1)) == XeHpgStatus::BadArgument);
  CHECK(lmtt->assign(6, ArrayView<const uint64_t>(&last, 1)) == XeHpgStatus::Ok);
  std::vector<uint64_t> too_many(65537, 0);
  CHECK(lmtt->assign(7, ArrayView<const uint64_t>(too_many.data(), too_many.size())) == XeHpgStatus::BadArgument);
  CHECK(lmtt->release(7) == XeHpgStatus::BadArgument);
  CHECK(lmtt->release(0) == XeHpgStatus::BadArgument);
  // A full table: 65536 chunks (128 GiB of VF space) fits the format; the allocator's memory is what limits it here.
  std::vector<uint64_t> full(65536, 2 * kMiB * 1000);
  CHECK(lmtt->assign(7, ArrayView<const uint64_t>(full.data(), full.size())) == XeHpgStatus::Ok);
  CHECK(window.peek(lmtt->table_of(7) + 4 * 65535) == ((1000u << 5) | 1));

  // Release: root entry invalid, table back to the allocator.
  const uint64_t before = local.free_visible_bytes();
  CHECK(lmtt->release(5) == XeHpgStatus::Ok);
  CHECK(window.peek(dir + 4 * 5) == 0 && lmtt->table_of(5) == 0 && !lmtt->translate(5, 0).has_value());
  CHECK(local.free_visible_bytes() == before + 256 * 1024);
  lmtt->shutdown();
  CHECK(!lmtt->ready() && local.free_visible_bytes() == 248 * kMiB);

  // Other parts; a window that does not reach the directory; dead and stuck memory; the allocator full.
  {
    XeHpgLmtt other(make(0x56A0), local, window);
    CHECK(other.initialize() == XeHpgStatus::Unsupported);
  }
  {
    FakeLocalWindow tiny(4 * kMiB);   // the directory is above it
    XeHpgLmtt t(ats, local, tiny);
    CHECK(t.initialize() == XeHpgStatus::Invalid && local.free_visible_bytes() == 248 * kMiB);
  }
  {
    FakeLocalWindow dead(256 * kMiB);
    dead.dead = true;
    XeHpgLmtt t(ats, local, dead);
    CHECK(t.initialize() == XeHpgStatus::Dead && local.free_visible_bytes() == 248 * kMiB);
  }
  {
    FakeLocalWindow w(256 * kMiB);
    XeHpgLmtt t(ats, local, w);
    CHECK(t.initialize() == XeHpgStatus::Ok);
    w.stuck = true;   // the root entry does not take the write: nothing kept
    CHECK(t.assign(2, ArrayView<const uint64_t>(chunks, 1)) == XeHpgStatus::Invalid && t.table_of(2) == 0);
    w.stuck = false;
    w.dead = true;
    CHECK(t.assign(2, ArrayView<const uint64_t>(chunks, 1)) == XeHpgStatus::Dead && t.table_of(2) == 0);
    w.dead = false;
    CHECK(local.free_visible_bytes() == 248 * kMiB - 64 * 1024);
    // The tables fill the visible region: NoSpace, nothing left behind.
    LocalAllocation hog;
    CHECK(local.allocate(local.free_visible_bytes() - 128 * 1024, 65536, true, &hog) == XeHpgStatus::Ok);
    CHECK(t.assign(2, ArrayView<const uint64_t>(chunks, 1)) == XeHpgStatus::NoSpace);
    CHECK(local.release(hog.offset) == XeHpgStatus::Ok);
  }
  CHECK(local.free_visible_bytes() == 248 * kMiB);

  // A window that ends inside the page table: Invalid, the table given back.
  {
    FakeLocalWindow w(8 * kMiB + 65536 + 1024);
    XeHpgLmtt t(ats, local, w);
    CHECK(t.initialize() == XeHpgStatus::Ok);
    CHECK(t.assign(2, ArrayView<const uint64_t>(chunks, 1)) == XeHpgStatus::Invalid && t.table_of(2) == 0);
  }
  CHECK(local.free_visible_bytes() == 248 * kMiB);
}

void test_lmtt_35bit() {
  const XeHpgIdentity ats = make(0x56C1);
  XeHpgLocalMemory local;
  CHECK(local.initialize(layout(64 * kGiB, 256 * kMiB)) == XeHpgStatus::Ok);
  FakeLocalWindow window(256 * kMiB);
  XeHpgLmtt lmtt(ats, local, window, LmttWidth::Bits35);
  CHECK(lmtt.initialize() == XeHpgStatus::Ok);
  const uint64_t ok = 32 * kGiB - 2 * kMiB, high = 32 * kGiB;
  CHECK(lmtt.assign(1, ArrayView<const uint64_t>(&high, 1)) == XeHpgStatus::BadArgument);   // the 35-bit layout ends at 32 GiB
  CHECK(lmtt.assign(1, ArrayView<const uint64_t>(&ok, 1)) == XeHpgStatus::Ok);
  const uint64_t table = lmtt.table_of(1);
  CHECK(window.peek(lmtt.directory() + 4) == ((static_cast<uint32_t>(table >> 16) << 4) | 1));
  CHECK(window.peek(table) == ((0x3fffu << 5) | 1) && window.peek(table + 4 * 16383) == 0);
  CHECK(lmtt.translate(1, 5).value_or(0) == ok + 5);
  CHECK(!lmtt.translate(1, 16384ull * 2 * kMiB).has_value());
  std::vector<uint64_t> too_many(16385, 0);
  CHECK(lmtt.assign(2, ArrayView<const uint64_t>(too_many.data(), too_many.size())) == XeHpgStatus::BadArgument);
}

void test_threads() {
  const XeHpgIdentity ats = make(0x56C0);
  XeHpgLocalMemory local;
  CHECK(local.initialize(layout(16 * kGiB, 512 * kMiB)) == XeHpgStatus::Ok);
  FakeLocalWindow window(512 * kMiB);
  XeHpgLmtt lmtt(ats, local, window);
  CHECK(lmtt.initialize() == XeHpgStatus::Ok);
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t round = 0; round < 40; ++round) {
        for (uint32_t k = 0; k < 4; ++k) {
          const uint32_t vf = 1 + t * 15 + k;
          const uint64_t chunk = (uint64_t{vf} * 64 + round) * 2 * kMiB;
          if (lmtt.assign(vf, ArrayView<const uint64_t>(&chunk, 1)) != XeHpgStatus::Ok) ++errors;
          if (lmtt.translate(vf, 7).value_or(0) != chunk + 7) ++errors;
        }
        for (uint32_t k = 0; k < 4; ++k)
          if (lmtt.release(1 + t * 15 + k) != XeHpgStatus::Ok) ++errors;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(errors.load() == 0);
  for (uint32_t vf = 1; vf <= 63; ++vf) CHECK(window.peek(lmtt.directory() + 4 * vf) == 0);
}

}  // namespace

int main() {
  test_detection_and_counts();
  test_ggtt_entries();
  test_encodings();
  test_lmtt();
  test_lmtt_35bit();
  test_threads();
  if (g_failed) {
    printf("IntelXeHpgSriovTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgSriovTest: all passed\n");
  return 0;
}
