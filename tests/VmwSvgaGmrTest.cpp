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

// Guest memory regions (Svga.md 5.2, 9.2) against the device model: the version-1 descriptor chain (runs, links, the end marker, the slot count, its
// limits, truncated and corrupted chains), GMR2 through the FIFO (SVGA II) and through command buffers (SVGA3): define, remap in 31 KiB pieces with
// PPN32 or PPN64, SINGLE_PPN, destroy and its fence, the id and page budgets, every refusal, version-1 regions through GMR_ID / GMR_DESCRIPTOR with the
// wait before deletion, and several threads at once.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaGmr.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;
using hardware::driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

DeviceConfig gmr1_config() {
  DeviceConfig c;
  c.capabilities = reg::kCapExtendedFifo | reg::kCapIrqmask | reg::kCapGmr | reg::kCapPitchlock;
  return c;
}

std::vector<uint64_t> range(uint64_t first, uint64_t count, uint64_t stride = 1) {
  std::vector<uint64_t> out;
  for (uint64_t i = 0; i < count; ++i) out.push_back(first + i * stride);
  return out;
}
ArrayView<const uint64_t> view(const std::vector<uint64_t>& v) { return ArrayView<const uint64_t>(v.data(), v.size()); }

// The pages of a live device allocation of `pages` pages.
struct Pages {
  hardware::driver::DmaBuffer buffer;
  Pages(drivertest::DmaArena& arena, uint64_t pages) { (void)buffer.allocate(arena, pages * 4096, 4096); }
  std::vector<uint64_t> ppns(uint64_t stride = 1) const { return range(buffer.bus() / 4096, buffer.size() / 4096 / stride, stride); }
};

void test_descriptor_plan() {
  GmrDescriptorPlan plan;
  CHECK(plan_gmr_descriptors({}, plan) == GmrStatus::Empty);
  std::vector<uint64_t> one = {5};
  CHECK(plan_gmr_descriptors(view(one), plan) == GmrStatus::Ok && plan.runs == 1 && plan.pages == 1 && plan.slots == 2);
  // Consecutive pages are one run; a gap starts a new one.
  std::vector<uint64_t> runs = {10, 11, 12, 20, 21, 30};
  CHECK(plan_gmr_descriptors(view(runs), plan) == GmrStatus::Ok && plan.runs == 3 && plan.slots == 4);
  // 511 runs fill one page with the end marker; 512 need a link and a second page.
  CHECK(plan_gmr_descriptors(view(range(2, 511, 2)), plan) == GmrStatus::Ok && plan.pages == 1 && plan.slots == 512);
  CHECK(plan_gmr_descriptors(view(range(2, 512, 2)), plan) == GmrStatus::Ok && plan.pages == 2 && plan.slots == 514);
  CHECK(plan_gmr_descriptors(view(range(2, 1022, 2)), plan) == GmrStatus::Ok && plan.pages == 2);
  CHECK(plan_gmr_descriptors(view(range(2, 1023, 2)), plan) == GmrStatus::Ok && plan.pages == 3);
  // Page 0 ends the list and 32-bit numbers only.
  std::vector<uint64_t> zero = {3, 0};
  CHECK(plan_gmr_descriptors(view(zero), plan) == GmrStatus::BadPage);
  std::vector<uint64_t> high = {3, uint64_t{1} << 32};
  CHECK(plan_gmr_descriptors(view(high), plan) == GmrStatus::BadPage);
}

// Reads a chain back as the device would (independently of the writer), from memory whose first page has number `first`.
bool read_chain(const std::vector<uint8_t>& memory, uint64_t first, std::vector<uint64_t>& pages, uint32_t& slots) {
  pages.clear();
  slots = 0;
  uint64_t page = first;
  for (uint32_t slot = 0; slot < 512; ++slot) {
    const uint64_t at = (page - first) * 4096 + slot * 8;
    if (at + 8 > memory.size()) return false;
    uint32_t p, n;
    memcpy(&p, &memory[at], 4);
    memcpy(&n, &memory[at + 4], 4);
    ++slots;
    if (p == 0 && n == 0) return true;
    if (n == 0) {
      page = p;
      slot = ~0u;
      continue;
    }
    for (uint32_t i = 0; i < n; ++i) pages.push_back(uint64_t{p} + i);
  }
  return false;
}

void test_descriptor_write() {
  for (uint64_t count : {1ull, 7ull, 511ull, 512ull, 1500ull}) {
    const std::vector<uint64_t> ppns = range(100, count, 3);
    GmrDescriptorPlan plan;
    CHECK(plan_gmr_descriptors(view(ppns), plan) == GmrStatus::Ok);
    std::vector<uint8_t> memory(plan.pages * 4096, 0xEE);
    CHECK(write_gmr_descriptors(view(ppns), plan, ByteView(memory.data(), memory.size()), 1000) == GmrStatus::Ok);
    std::vector<uint64_t> back;
    uint32_t slots = 0;
    CHECK(read_chain(memory, 1000, back, slots) && back == ppns && slots == plan.slots);
  }
  // A long consecutive run is one descriptor.
  const std::vector<uint64_t> run = range(7, 5000);
  GmrDescriptorPlan plan;
  CHECK(plan_gmr_descriptors(view(run), plan) == GmrStatus::Ok && plan.runs == 1);
  std::vector<uint8_t> memory(4096);
  CHECK(write_gmr_descriptors(view(run), plan, ByteView(memory.data(), memory.size()), 9) == GmrStatus::Ok);
  uint32_t n;
  memcpy(&n, &memory[4], 4);
  CHECK(n == 5000);
  // Wrong memory size, page 0 or a chain past 2^32 as the descriptor pages.
  std::vector<uint8_t> small(100);
  CHECK(write_gmr_descriptors(view(run), plan, ByteView(small.data(), small.size()), 9) == GmrStatus::NoMemory);
  CHECK(write_gmr_descriptors(view(run), plan, ByteView(memory.data(), memory.size()), 0) == GmrStatus::BadPage);
  CHECK(write_gmr_descriptors(view(run), plan, ByteView(memory.data(), memory.size()), 0xFFFFFFFFu) == GmrStatus::BadPage);
  // Truncation and bit flips: whatever the input, the writer never runs past its memory and the reader finds the end or a bad chain.
  for (uint32_t trial = 0; trial < 200; ++trial) {
    std::vector<uint64_t> ppns = range(50, 600 + trial, 2);
    ppns[trial % ppns.size()] ^= uint64_t{1} << (trial % 31);
    GmrDescriptorPlan p;
    if (plan_gmr_descriptors(view(ppns), p) != GmrStatus::Ok) continue;
    std::vector<uint8_t> m(p.pages * 4096);
    const bool truncated = trial % 3 == 0 && p.pages > 1;
    if (truncated) m.resize((p.pages - 1) * 4096);
    const GmrStatus status = write_gmr_descriptors(view(ppns), p, ByteView(m.data(), m.size()), 4000);
    CHECK(truncated ? status == GmrStatus::NoMemory : status == GmrStatus::Ok);
    if (!truncated) {
      std::vector<uint64_t> back;
      uint32_t slots = 0;
      CHECK(read_chain(m, 4000, back, slots) && back == ppns);
    }
  }
}

void test_gmr2_fifo() {
  FifoRig rig(DeviceConfig{});
  CHECK(rig.bring_up());
  VmwSvgaGmrs gmrs(rig.registers, rig.arena, &rig.sink, &rig.fences);
  uint32_t id = 99;
  CHECK(gmrs.define(view(range(1, 4)), &id) == GmrStatus::NotStarted);
  CHECK(gmrs.start(rig.info) == GmrStatus::Ok && gmrs.kind() == GmrKind::Gmr2 && gmrs.id_limit() == 64 && gmrs.page_budget() == 65536);
  // 10000 pages below 2^32: PPN32, 7936 then 2064 (31 KiB of page numbers per command).
  const std::vector<uint64_t> pages = range(0x1000, 10000);
  CHECK(gmrs.define(view(pages), &id) == GmrStatus::Ok && id == 0);
  uint64_t fence = 0;
  CHECK(rig.fences.emit(&fence) == FenceEmitStatus::Ok && rig.fences.wait(fence) == FenceStatus::Done);
  const auto defines = executed_with(rig.device, cmd::kDefineGmr2);
  const auto remaps = executed_with(rig.device, cmd::kRemapGmr2);
  CHECK(defines.size() == 1 && defines[0][1] == 0 && defines[0][2] == 10000);
  CHECK(remaps.size() == 2);
  CHECK(remaps[0][2] == kRemapGmr2Ppn32 && remaps[0][3] == 0 && remaps[0][4] == 7936 && remaps[0].size() == 5 + 7936);
  CHECK(remaps[1][2] == kRemapGmr2Ppn32 && remaps[1][3] == 7936 && remaps[1][4] == 2064);
  CHECK(rig.device.gmrs.count(0) && rig.device.gmrs[0] == pages);
  CHECK(gmrs.pages(0) == 10000 && gmrs.pages_in_use() == 10000 && gmrs.regions() == 1);
  // A page above 2^32: PPN64 pieces of 3968.
  std::vector<uint64_t> wide = range(0x2000, 5000);
  wide[4000] = uint64_t{5} << 32;
  CHECK(gmrs.define(view(wide), &id) == GmrStatus::Ok && id == 1);
  CHECK(rig.fences.emit(&fence) == FenceEmitStatus::Ok && rig.fences.wait(fence) == FenceStatus::Done);
  const auto remaps2 = executed_with(rig.device, cmd::kRemapGmr2);
  CHECK(remaps2.size() == 4);
  CHECK(rig.device.gmrs[1] == wide);
  // (the first piece of 7936 entries holds the high page, so it is sent as PPN64 with 3968, then the rest)
  CHECK(remaps2[2][2] == kRemapGmr2Ppn64 && remaps2[2][4] == 3968 && remaps2[3][3] == 3968 && remaps2[3][4] == 1032);
  // Remap part of a region; fill a range with one page.
  CHECK(gmrs.remap(0, 5, view(range(0x9000, 3))) == GmrStatus::Ok);
  CHECK(gmrs.fill(0, 100, 50, 0x7777) == GmrStatus::Ok);
  CHECK(gmrs.fill(1, 0, 2, uint64_t{9} << 32) == GmrStatus::Ok);
  CHECK(rig.fences.emit(&fence) == FenceEmitStatus::Ok && rig.fences.wait(fence) == FenceStatus::Done);
  CHECK(rig.device.gmrs[0][5] == 0x9000 && rig.device.gmrs[0][7] == 0x9002 && rig.device.gmrs[0][8] == pages[8]);
  CHECK(rig.device.gmrs[0][100] == 0x7777 && rig.device.gmrs[0][149] == 0x7777 && rig.device.gmrs[0][150] == pages[150]);
  CHECK(rig.device.gmrs[1][0] == (uint64_t{9} << 32) && rig.device.gmrs[1][1] == (uint64_t{9} << 32));
  const auto fills = executed_with(rig.device, cmd::kRemapGmr2);
  CHECK(fills[fills.size() - 2][2] == kRemapGmr2SinglePpn && fills.back()[2] == (kRemapGmr2SinglePpn | kRemapGmr2Ppn64));
  // Refusals.
  CHECK(gmrs.remap(0, 9999, view(range(1, 2))) == GmrStatus::OutOfRange);
  CHECK(gmrs.remap(0, 10001, view(range(1, 1))) == GmrStatus::OutOfRange);
  CHECK(gmrs.fill(0, 9990, 11, 1) == GmrStatus::OutOfRange);
  CHECK(gmrs.fill(0, 0, 0, 1) == GmrStatus::Empty);
  CHECK(gmrs.remap(7, 0, view(range(1, 1))) == GmrStatus::UnknownId);
  CHECK(gmrs.remap(0, 0, {}) == GmrStatus::Empty);
  CHECK(gmrs.define({}, &id) == GmrStatus::Empty);
  CHECK(gmrs.define(view(range(1, 65536 - 15000 + 1)), &id) == GmrStatus::OverBudget);
  // Destroy: DEFINE_GMR2 {id, 0}, then a fence; the pages are free after it.
  CHECK(gmrs.destroy(0, &fence) == GmrStatus::Ok && fence != 0);
  CHECK(rig.fences.wait(fence) == FenceStatus::Done);
  CHECK(!rig.device.gmrs.count(0) && gmrs.pages_in_use() == 5000 && gmrs.pages(0) == 0);
  CHECK(executed_with(rig.device, cmd::kDefineGmr2).back()[2] == 0);
  CHECK(gmrs.destroy(0, &fence) == GmrStatus::UnknownId);
  // The freed id comes back first.
  CHECK(gmrs.define(view(range(1, 2)), &id) == GmrStatus::Ok && id == 0);
  CHECK(rig.device.object_errors.empty());
  // A locked-up device: 40000 64-bit page numbers (320 KiB) do not fit the ring; the define fails, its id comes back, nothing is counted.
  const uint32_t regions = gmrs.regions(), in_use = gmrs.pages_in_use();
  rig.device.stalled = true;
  CHECK(gmrs.define(view(range(uint64_t{1} << 32, 40000)), &id) == GmrStatus::SinkFailed);
  CHECK(gmrs.regions() == regions && gmrs.pages_in_use() == in_use);
  gmrs.stop();
  CHECK(gmrs.kind() == GmrKind::None && gmrs.define(view(range(1, 2)), &id) == GmrStatus::NotStarted);
}

void test_gmr2_ids_and_failures() {
  DeviceConfig c;
  c.gmr_max_ids = 3;
  c.gmr_max_pages = 100;
  FifoRig rig(c);
  CHECK(rig.bring_up());
  VmwSvgaGmrs gmrs(rig.registers, rig.arena, &rig.sink, &rig.fences);
  CHECK(gmrs.start(rig.info) == GmrStatus::Ok);
  uint32_t id = 0;
  for (uint32_t i = 0; i < 3; ++i) CHECK(gmrs.define(view(range(10 + i, 10)), &id) == GmrStatus::Ok && id == i);
  CHECK(gmrs.define(view(range(1, 1)), &id) == GmrStatus::NoId);
  uint64_t fence = 0;
  CHECK(gmrs.destroy(1, &fence) == GmrStatus::Ok);
  CHECK(gmrs.define(view(range(1, 81)), &id) == GmrStatus::OverBudget);   // 20 in use
  CHECK(gmrs.define(view(range(1, 80)), &id) == GmrStatus::Ok && id == 1);
  CHECK(rig.fences.wait(fence) == FenceStatus::Done);
  // No sink, no GMR support: not started.
  VmwSvgaGmrs no_sink(rig.registers, rig.arena, nullptr, nullptr);
  VmwSvgaDeviceInfo gmr2_only = rig.info;
  gmr2_only.capabilities &= ~reg::kCapGmr;
  CHECK(no_sink.start(gmr2_only) == GmrStatus::NotStarted);
  VmwSvgaDeviceInfo none = rig.info;
  none.capabilities &= ~(reg::kCapGmr | reg::kCapGmr2);
  CHECK(gmrs.start(none) == GmrStatus::NotStarted && gmrs.kind() == GmrKind::None);
  // The scratch buffer cannot be had.
  rig.arena.fail_after(0);
  VmwSvgaGmrs starved(rig.registers, rig.arena, &rig.sink, &rig.fences);
  CHECK(starved.start(rig.info) == GmrStatus::NoMemory && starved.kind() == GmrKind::None);
  rig.arena.clear_failures();
}

void test_gmr2_command_buffers() {
  CbRig rig(svga3_gb_config());
  CHECK(rig.bring_up());
  VmwSvgaGmrs gmrs(rig.registers, rig.arena, &rig.cbs, &rig.fences);
  CHECK(gmrs.start(rig.info) == GmrStatus::Ok && gmrs.kind() == GmrKind::Gmr2);
  Pages memory(rig.arena, 9000);
  const std::vector<uint64_t> ppns = memory.ppns();
  uint32_t id = 0;
  CHECK(gmrs.define(view(ppns), &id) == GmrStatus::Ok);
  CHECK(rig.device.gmrs.count(id) && rig.device.gmrs[id] == ppns);
  // Each remap is one command below 32 KiB, so it passes the command-buffer checks.
  for (const auto& r : executed_with(rig.device, cmd::kRemapGmr2)) CHECK(r.size() * 4 <= 32 * 1024);
  // The destroy is held in the device: its fence has not passed, so the pages must stay.
  rig.device.cb_hold = true;
  uint64_t fence = 0;
  CHECK(gmrs.destroy(id, &fence) == GmrStatus::Ok);
  CHECK(!rig.fences.finished(fence) && rig.device.gmrs.count(id));
  rig.device.run_command_buffers();
  rig.device.cb_hold = false;
  CHECK(rig.fences.wait(fence) == FenceStatus::Done && !rig.device.gmrs.count(id));
  CHECK(rig.device.object_errors.empty());
}

void test_gmr_version1() {
  FifoRig rig(gmr1_config());
  rig.device.arena = &rig.arena;
  CHECK(rig.bring_up());
  VmwSvgaGmrs gmrs(rig.registers, rig.arena, &rig.sink, &rig.fences);
  CHECK(gmrs.start(rig.info) == GmrStatus::Ok && gmrs.kind() == GmrKind::Version1);
  Pages memory(rig.arena, 2400);
  // Every other page: 1200 runs, three descriptor pages with two links.
  const std::vector<uint64_t> ppns = memory.ppns(2);
  const uint64_t device_blocks = rig.arena.live_device_allocations();
  uint32_t id = 0;
  CHECK(gmrs.define(view(ppns), &id) == GmrStatus::Ok);
  CHECK(rig.device.gmrs.count(id) && rig.device.gmrs[id] == ppns && rig.device.gmr_descriptor_slots == 1200 + 2 + 1);
  // The chain was read during the write and is freed already.
  CHECK(rig.arena.live_device_allocations() == device_blocks);
  CHECK(gmrs.remap(id, 0, view(ppns)) == GmrStatus::Unsupported && gmrs.fill(id, 0, 1, ppns[0]) == GmrStatus::Unsupported);
  // GMR_ID then GMR_DESCRIPTOR, in that order.
  size_t gid = 0, gdesc = 0;
  for (size_t i = 0; i < rig.device.register_writes.size(); ++i) {
    if (rig.device.register_writes[i].first == reg::kRegGmrId) gid = i;
    if (rig.device.register_writes[i].first == reg::kRegGmrDescriptor) gdesc = i;
  }
  CHECK(gid != 0 && gdesc == gid + 1);
  // Destroy waits for a fence behind what was sent, then writes the descriptor 0.
  const uint32_t fences_before = static_cast<uint32_t>(executed_with(rig.device, cmd::kFence).size());
  uint64_t fence = 7;
  CHECK(gmrs.destroy(id, &fence) == GmrStatus::Ok && fence == 0);
  CHECK(executed_with(rig.device, cmd::kFence).size() == fences_before + 1u);
  CHECK(rig.device.register_writes.back().first == reg::kRegGmrDescriptor && rig.device.register_writes.back().second == 0);
  CHECK(!rig.device.gmrs.count(id) && gmrs.regions() == 0);
  // Refusals: page 0, a page above 2^32, a chain longer than GMR_MAX_DESCRIPTOR_LENGTH, no memory for the chain.
  std::vector<uint64_t> zero = {ppns[0], 0};
  CHECK(gmrs.define(view(zero), &id) == GmrStatus::BadPage);
  std::vector<uint64_t> high = {ppns[0], uint64_t{1} << 33};
  CHECK(gmrs.define(view(high), &id) == GmrStatus::BadPage);
  CHECK(gmrs.regions() == 0);
  rig.arena.fail_after(0, true);
  CHECK(gmrs.define(view(ppns), &id) == GmrStatus::NoMemory && gmrs.regions() == 0);
  rig.arena.clear_failures();
  CHECK(rig.device.object_errors.empty());

  DeviceConfig limited = gmr1_config();
  limited.gmr_descriptor_length = 100;
  FifoRig small(limited);
  CHECK(small.bring_up());
  VmwSvgaGmrs gmrs2(small.registers, small.arena, &small.sink, &small.fences);
  CHECK(gmrs2.start(small.info) == GmrStatus::Ok);
  CHECK(gmrs2.define(view(range(2, 99, 2)), &id) == GmrStatus::Ok);    // 99 runs + the end: 100 slots
  CHECK(gmrs2.define(view(range(2, 100, 2)), &id) == GmrStatus::TooManyDescriptors);
  CHECK(small.device.object_errors.empty());
}

void test_threads() {
  CbRig rig(svga3_gb_config());
  CHECK(rig.bring_up());
  VmwSvgaGmrs gmrs(rig.registers, rig.arena, &rig.cbs, &rig.fences);
  CHECK(gmrs.start(rig.info) == GmrStatus::Ok);
  Pages memory(rig.arena, 64);
  const std::vector<uint64_t> ppns = memory.ppns();
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([&, t] {
      for (int i = 0; i < 40; ++i) {
        uint32_t id = 0;
        if (gmrs.define(ArrayView<const uint64_t>(ppns.data() + t * 16, 16), &id) != GmrStatus::Ok) {
          ++failures;
          continue;
        }
        uint64_t fence = 0;
        if (gmrs.destroy(id, &fence) != GmrStatus::Ok || rig.fences.wait(fence) != FenceStatus::Done) ++failures;
      }
    });
  for (auto& t : threads) t.join();
  CHECK(failures == 0 && gmrs.regions() == 0 && gmrs.pages_in_use() == 0 && rig.device.gmrs.empty());
  CHECK(rig.device.object_errors.empty());
}

}  // namespace

int main() {
  test_descriptor_plan();
  test_descriptor_write();
  test_gmr2_fifo();
  test_gmr2_ids_and_failures();
  test_gmr2_command_buffers();
  test_gmr_version1();
  test_threads();
  if (g_failed) {
    printf("VmwSvgaGmrTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VmwSvgaGmrTest: all passed\n");
  return 0;
}
