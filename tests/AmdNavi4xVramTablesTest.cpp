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

// Host test of the per-process page tables in video memory of docs/Hardware/AMD/Navi4x.md (9.2, 9.4, 10.6): the SDMA 7.0 WRITE
// packet, the fenced submission on the kernel SDMA ring (waiting for room, time-outs, refusals), and AmdNavi4xVramAddressSpace driven
// against an SDMA engine model that executes NOP, WRITE, FENCE, CONSTANT_FILL and PTEPDE GEN into a model of video memory (the MC
// addresses of the plan) and into the ring's write-back page. After every change the test walks the tables the way the hub would, from
// the root's physical address through the directory entries in video memory, and compares the leaves with what was mapped: tables
// cleared before use, directory entries VALID with the physical address and no SYSTEM bit, leaves with IS_PTE, runs as one PTEPDE GEN,
// table and level boundaries, the upper half, refusals that change nothing, partial unmaps, binding to a VMID and its flushes, an
// engine that stops (the space goes stale and the next change rewrites every table), video memory lost and rewritten, video memory
// and system memory running out, batches larger than the ring, and two address spaces mapping from two threads on one ring.
#include <stdio.h>
#include <string.h>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDoorbell.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSdmaPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVramTables.hpp"

using namespace hardware::amd_navi4x;
namespace core = hardware::amd_core;
using drivertest::DmaArena;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xVram;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kFbBaseField = 0x8000;
constexpr uint32_t kVramMib = 16384;
constexpr uint64_t kApertureBytes = 4ull << 20;

reg::Reg nth(reg::Reg r, uint32_t stride, uint32_t n) { return reg::Reg{r.block, r.segment, r.index + stride * n}; }

// Video memory as the engine writes it: sparse pages filled with 0xA5 until written.
class VideoMemory {
 public:
  explicit VideoMemory(uint64_t mc_start, uint64_t bytes) : start_(mc_start), bytes_(bytes) {}
  bool contains(uint64_t mc, uint64_t bytes) const { return mc >= start_ && mc - start_ <= bytes_ && bytes <= bytes_ - (mc - start_); }
  uint8_t* byte(uint64_t mc) {
    std::vector<uint8_t>& page = pages_[(mc - start_) / 4096];
    if (page.empty()) page.assign(4096, 0xA5);
    return page.data() + ((mc - start_) & 4095);
  }
  void store64(uint64_t mc, uint64_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    memcpy(byte(mc), &value, 8);
  }
  void store32(uint64_t mc, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    memcpy(byte(mc), &value, 4);
  }
  uint64_t load64(uint64_t mc) {
    std::lock_guard<std::mutex> guard(mutex_);
    uint64_t value = 0;
    memcpy(&value, byte(mc), 8);
    return value;
  }
  void lose() {   // S3: video memory does not keep its contents
    std::lock_guard<std::mutex> guard(mutex_);
    pages_.clear();
  }
  uint64_t start() const { return start_; }

 private:
  std::mutex mutex_;
  uint64_t start_, bytes_;
  std::map<uint64_t, std::vector<uint8_t>> pages_;
};

// An SDMA 7.0 engine behind the doorbell: the packets a page-table update uses, executed in order.
class TableEngine {
 public:
  TableEngine(AmdNavi4xSdmaRing& ring, VideoMemory& vram) : ring_(ring), vram_(vram) {}
  bool running = true;
  uint64_t doorbells = 0, fences = 0, writes = 0, fills = 0, generates = 0, generated_entries = 0;
  std::vector<std::string> errors;

  void rang(uint64_t pointer_bytes) {
    std::lock_guard<std::mutex> guard(mutex_);
    ++doorbells;
    if (!running) return;
    const uint64_t target = pointer_bytes >> 2;
    ArrayView<uint32_t> words = ring_.ring_words();
    const uint64_t mask = words.size() - 1;
    while (rptr_ < target) {
      const uint64_t used = run(words, rptr_, mask);
      if (used == 0) return;
      rptr_ += used;
    }
    uint64_t* report = reinterpret_cast<uint64_t*>(ring_.writeback().subview(AmdNavi4xSdmaRing::kRptrOffset, 8).data());
    __atomic_store_n(report, rptr_ << 2, __ATOMIC_RELEASE);
  }
  // The engine starts working again from where its read pointer stands.
  void resume() {
    running = true;
    rang(ring_.wptr() << 2);
  }

 private:
  void store32(uint64_t address, uint32_t value) {
    if (vram_.contains(address, 4)) {
      vram_.store32(address, value);
      return;
    }
    const uint64_t base = ring_.writeback_gpu(0);
    if (address < base || address - base > 4092) {
      errors.push_back("address outside video memory and the write-back page");
      return;
    }
    __atomic_store_n(reinterpret_cast<uint32_t*>(ring_.writeback().data() + (address - base)), value, __ATOMIC_RELEASE);
  }
  void store64(uint64_t address, uint64_t value) {
    if (!vram_.contains(address, 8) || (address & 7) != 0) {
      errors.push_back("entry outside video memory or misaligned");
      return;
    }
    vram_.store64(address, value);
  }
  uint64_t run(ArrayView<uint32_t> words, uint64_t at, uint64_t mask) {
    auto w = [&](uint64_t i) { return words[(at + i) & mask]; };
    const uint32_t header = w(0);
    switch (header & 0xFF) {
      case 0: return ((header >> 16) & 0x3FFF) + 1;
      case 2: {   // WRITE linear
        if (((header >> 8) & 0xFF) != 0) errors.push_back("write without the linear sub-opcode");
        const uint64_t address = w(1) | (uint64_t{w(2)} << 32);
        const uint32_t count = w(3) + 1;
        for (uint32_t i = 0; i < count; ++i) store32(address + 4 * i, w(4 + i));
        ++writes;
        return 4 + count;
      }
      case 5: {
        store32(w(1) | (uint64_t{w(2)} << 32), w(3));
        ++fences;
        return 4;
      }
      case 11: {
        if ((header & (1u << 16)) == 0 || (header >> 30) != 2) errors.push_back("fill without compress or dword size");
        const uint64_t address = w(1) | (uint64_t{w(2)} << 32), bytes = uint64_t{w(4) & 0x3FFFFFFF} + 1;
        if (!vram_.contains(address, bytes)) {
          errors.push_back("fill outside video memory");
          return 0;
        }
        for (uint64_t i = 0; i < bytes; i += 4) vram_.store32(address + i, w(3));
        ++fills;
        return 5;
      }
      case 12: {
        const uint64_t address = w(1) | (uint64_t{w(2)} << 32), flags = w(3) | (uint64_t{w(4)} << 32);
        uint64_t value = w(5) | (uint64_t{w(6)} << 32);
        const uint64_t count = uint64_t{w(9)} + 1;
        for (uint64_t i = 0; i < count; ++i, value += w(7)) store64(address + 8 * i, value | flags);
        ++generates;
        generated_entries += count;
        return 10;
      }
      default:
        errors.push_back("unexpected opcode " + std::to_string(header & 0xFF));
        return 0;
    }
  }

  AmdNavi4xSdmaRing& ring_;
  VideoMemory& vram_;
  std::mutex mutex_;
  uint64_t rptr_ = 0;
};

struct Rig {
  FakeNavi4xGpu gpu;
  FakeNavi4xVram aperture{kApertureBytes};
  DmaArena arena;
  AmdNavi4xMemory memory;
  drivertest::RegisterModel doorbells{"doorbells", 4096};
  Rig(uint32_t vram_mib = kVramMib) : memory(gpu.mmio, aperture, arena, hdp_remap(gpu.mmio, 4096, false), false) {
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbLocationBase), kFbBaseField);
    gpu.regs.poke(gpu.at(reg::kMmmcVmFbOffset), 0);
    gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), vram_mib);
    for (Hub h : {Hub::kGfx, Hub::kMm}) {
      const HubRegisters& r = hub_registers(h);
      gpu.regs.define(gpu.at(nth(r.inv_sem0, 1, 17))).on_read([](uint64_t) -> uint64_t { return 1; });
      gpu.regs.poke(gpu.at(nth(r.inv_ack0, 1, 17)), 0xFFFF);
    }
    CHECK(memory.init(IpVersion{12, 0, 1}, 0xC0, 0x10000) == MemoryStatus::kOk);
    memory.tlb().set_gfx_powered(true);
  }
  void attach(TableEngine& engine) {
    doorbells.define(doorbell::byte_offset(doorbell::kSdmaEngine[0])).width(8).on_write([&engine](uint64_t v) { engine.rang(v); });
  }
};

// A started ring of `dwords` on engine 0 with its engine model, over the rig's video memory.
struct Ring {
  VideoMemory vram;
  AmdNavi4xSdmaRing ring;
  TableEngine engine;
  Ring(Rig& rig, uint32_t dwords = 1024)
      : vram(rig.memory.plan().mc.vram_start, rig.memory.plan().vram.bytes),
        ring(rig.gpu.mmio, rig.arena, rig.memory.gart(), rig.doorbells, 0), engine(ring, vram) {
    rig.attach(engine);
    CHECK(ring.initialize(dwords) == SdmaStatus::kOk && ring.start() == SdmaStatus::kOk);
  }
};

core::MappingFlags rw() {
  core::MappingFlags f;
  f.readable = true;
  f.writeable = true;
  return f;
}

// The hub's walk: from the root's physical address through the directory entries in video memory. 0 for a missing level.
uint64_t walk(VideoMemory& vram, const MemoryPlan& plan, uint64_t root_physical, uint64_t va, std::vector<std::string>* errors = nullptr) {
  const uint64_t folded = core::va_fold(va, 48).value();
  uint64_t table = root_physical;
  for (uint32_t level = 0; level < 4; ++level) {
    const uint64_t index = (folded >> (12 + 9 * (3 - level))) & 511;
    const uint64_t mc = table - plan.physical(0) + plan.mc.vram_start;
    const uint64_t entry = vram.load64(mc + index * 8);
    if (level == 3) return entry;
    if ((entry & core::pte::kValid) == 0) return 0;
    if (errors && (entry & (core::pte::kSystem | core::pte::kSnooped | core::pte::kIsPteGc12)) != 0) errors->push_back("directory entry flags");
    if (errors && (entry & 0xFFFF00000000003Full) != core::pte::kValid) errors->push_back("directory entry address bits");
    table = entry & AmdNavi4xPageFormat::kDirectoryAddressMask;
  }
  return 0;
}

// --- packets and the fenced submission ----------------------------------------------------------------------------------------------

void test_write_packet() {
  using namespace sdma7;
  uint32_t out[8] = {};
  const uint32_t data[3] = {0x11, 0x22, 0x33};
  CHECK(encode_write(ArrayView<uint32_t>(out, 7), 0x1'2345'6780ull, ArrayView<const uint32_t>(data, 3)));
  CHECK(out[0] == 2 && out[1] == 0x23456780u && out[2] == 1 && out[3] == 2 && out[4] == 0x11 && out[5] == 0x22 && out[6] == 0x33);
  // Refusals write nothing.
  uint32_t untouched[8];
  for (uint32_t& u : untouched) u = 0xEEEEEEEE;
  CHECK(!encode_write(ArrayView<uint32_t>(untouched, 7), 0x1002, ArrayView<const uint32_t>(data, 3)));   // misaligned
  CHECK(!encode_write(ArrayView<uint32_t>(untouched, 8), 0x1000, ArrayView<const uint32_t>(data, 3)));   // wrong size
  CHECK(!encode_write(ArrayView<uint32_t>(untouched, 4), 0x1000, ArrayView<const uint32_t>()));          // no data
  CHECK(!encode_write(ArrayView<uint32_t>(untouched, 7), ~uint64_t{0} - 7, ArrayView<const uint32_t>(data, 3)));   // wraps
  std::vector<uint32_t> big(kMaxWriteDwords + 1, 0), big_out(kMaxWriteDwords + 5, 0);
  CHECK(!encode_write(ArrayView<uint32_t>(big_out.data(), big_out.size()), 0x1000, ArrayView<const uint32_t>(big.data(), big.size())));
  for (uint32_t u : untouched) CHECK(u == 0xEEEEEEEE);
}

void test_submit_fenced() {
  Rig rig;
  AmdNavi4xSdmaRing ring(rig.gpu.mmio, rig.arena, rig.memory.gart(), rig.doorbells, 0);
  VideoMemory vram(rig.memory.plan().mc.vram_start, rig.memory.plan().vram.bytes);
  TableEngine engine(ring, vram);
  rig.attach(engine);
  const uint32_t nop[1] = {0};
  CHECK(ring.max_fenced_dwords() == 0 && ring.submit_fenced(ArrayView<const uint32_t>(nop, 1)) == SdmaStatus::kBadConfig);
  CHECK(ring.initialize(256) == SdmaStatus::kOk);
  CHECK(ring.max_fenced_dwords() == 256 - 1 - 4 - 15);
  CHECK(ring.submit_fenced(ArrayView<const uint32_t>(nop, 1)) == SdmaStatus::kNotReady);
  CHECK(ring.start() == SdmaStatus::kOk);
  CHECK(ring.submit_fenced(ArrayView<const uint32_t>()) == SdmaStatus::kBadConfig);
  std::vector<uint32_t> too_big(ring.max_fenced_dwords() + 1, 0);
  CHECK(ring.submit_fenced(ArrayView<const uint32_t>(too_big.data(), too_big.size())) == SdmaStatus::kBadConfig && ring.wptr() == 0);
  // One packet and the fence: written, padded to 16 dwords, and waited for.
  uint32_t fill[sdma7::kFillDwords];
  const uint64_t target = rig.memory.plan().mc.vram_start + 0x5000;
  CHECK(sdma7::encode_fill(ArrayView<uint32_t>(fill, sdma7::kFillDwords), target, 0x12345678, 16));
  CHECK(ring.submit_fenced(ArrayView<const uint32_t>(fill, sdma7::kFillDwords)) == SdmaStatus::kOk);
  CHECK(ring.wptr() == 16 && engine.fences == 1 && engine.fills == 1 && vram.load64(target + 8) == 0x1234567812345678ull);
  CHECK(engine.errors.empty());
  // Many submissions wrap the ring; each waits for its own fence.
  for (int i = 0; i < 40; ++i) CHECK(ring.submit_fenced(ArrayView<const uint32_t>(fill, sdma7::kFillDwords)) == SdmaStatus::kOk);
  CHECK(engine.fences == 41 && ring.wptr() == 41 * 16);
  // An engine that stops: the fence never comes (kTimeout, the packets stay committed); then no room is left (kFull, nothing committed).
  engine.running = false;
  std::vector<uint32_t> half(200, 0);
  CHECK(ring.submit_fenced(ArrayView<const uint32_t>(half.data(), half.size())) == SdmaStatus::kTimeout);
  const uint64_t wptr = ring.wptr(), doorbells = engine.doorbells;
  CHECK(ring.submit_fenced(ArrayView<const uint32_t>(half.data(), half.size())) == SdmaStatus::kFull);
  CHECK(ring.wptr() == wptr && engine.doorbells == doorbells);
  // Running again: the queued work drains and a new submission goes through.
  engine.resume();
  CHECK(ring.submit_fenced(ArrayView<const uint32_t>(fill, sdma7::kFillDwords)) == SdmaStatus::kOk && engine.errors.empty());
  // The fence slot starts again from 0 on a fresh start.
  ring.shutdown();
  CHECK(rig.aperture.violations().empty() && rig.gpu.regs.violations().empty() && rig.doorbells.violations().empty());
}

// --- the address space --------------------------------------------------------------------------------------------------------------

void test_map_and_walk() {
  Rig rig;
  Ring r(rig);
  const MemoryPlan& plan = rig.memory.plan();
  const uint64_t pinned = rig.memory.vram().usage().pinned;
  AmdNavi4xVramAddressSpace vm(rig.arena, rig.memory.vram(), plan, r.ring, rig.memory.tlb());
  core::BufferKind vram_buffer;
  CHECK(vm.map(0x10000, 0x1000, 0x1000, rw(), vram_buffer) == MemoryStatus::kNotReady);
  CHECK(!vm.allocate(0x1000).has_value());
  CHECK(vm.initialize() == MemoryStatus::kOk && vm.ready() && vm.table_count() == 1);
  CHECK(vm.initialize() == MemoryStatus::kNotReady);
  // The root: a page of video memory, cleared by the engine (the model holds 0xA5 until written), at a physical address of 4 KiB.
  CHECK(rig.memory.vram().usage().pinned == pinned + 4096);
  CHECK((vm.root() & 0xFFF) == 0 && vm.root_mc() == vm.root() - plan.physical(0) + plan.mc.vram_start);
  for (uint64_t i = 0; i < 512; ++i) CHECK(r.vram.load64(vm.root_mc() + i * 8) == 0);
  CHECK(r.engine.fills == 1 && r.engine.fences == 1);

  // Three pages: three new tables (levels 1-3), each cleared and pointed to by a WRITE, then one PTEPDE GEN for the leaves.
  const Optional<uint64_t> va = vm.allocate(0x3000);
  CHECK(va.has_value() && va.value() >= 0x10000 && va.value() + 0x3000 <= core::reserved_va(48).trap_start);
  const uint64_t fills = r.engine.fills, writes = r.engine.writes, generates = r.engine.generates;
  CHECK(vm.map(va.value(), 0x2'0000'0000ull, 0x3000, rw(), vram_buffer) == MemoryStatus::kOk);
  CHECK(vm.table_count() == 4 && r.engine.fills == fills + 3 && r.engine.writes == writes + 3 && r.engine.generates == generates + 1);
  std::vector<std::string> errors;
  for (uint64_t i = 0; i < 3; ++i) {
    const uint64_t entry = walk(r.vram, plan, vm.root(), va.value() + i * 0x1000, &errors);
    uint64_t cpu = 0;
    CHECK(vm.entry_for(va.value() + i * 0x1000, &cpu) && cpu == entry);
    CHECK((entry & AmdNavi4xPageFormat::kAddressMask) == 0x2'0000'0000ull + i * 0x1000);
    CHECK((entry & core::pte::kIsPteGc12) != 0 && (entry & core::pte::kValid) != 0 && (entry & core::pte::kWriteable) != 0 &&
          (entry & core::pte::kSystem) == 0);
  }
  CHECK(errors.empty());
  CHECK(walk(r.vram, plan, vm.root(), va.value() + 0x3000) == 0);   // the entry after the mapping stays clear
  CHECK(vm.translate(va.value() + 0x1234).value() == 0x2'0000'1234ull && !vm.translate(va.value() + 0x3000).has_value());

  // 4 MiB across leaf-table boundaries and a level-2 boundary (1 GiB): one PTEPDE GEN per leaf table it touches.
  const uint64_t big = 0x3FF00000ull;   // 1 MiB below 1 GiB
  const uint64_t before_generates = r.engine.generates;
  CHECK(vm.map(big, 0x3'0000'0000ull, 4ull << 20, rw(), vram_buffer) == MemoryStatus::kOk);
  CHECK(r.engine.generates == before_generates + 3);   // 1 MiB, 2 MiB, 1 MiB
  for (uint64_t off = 0; off < (4ull << 20); off += 0x1000) {
    const uint64_t entry = walk(r.vram, plan, vm.root(), big + off, &errors);
    if ((entry & AmdNavi4xPageFormat::kAddressMask) != 0x3'0000'0000ull + off) {
      CHECK((entry & AmdNavi4xPageFormat::kAddressMask) == 0x3'0000'0000ull + off);
      break;
    }
  }
  CHECK(errors.empty());

  // System memory (a bus address): SYSTEM and SNOOPED in the leaves; DCC and uncached.
  core::MappingFlags system = rw();
  system.system = true;
  system.snooped = true;
  CHECK(vm.map(0x8000'0000ull, 0x1234'5000ull, 0x1000, system, vram_buffer) == MemoryStatus::kOk);
  uint64_t entry = walk(r.vram, plan, vm.root(), 0x8000'0000ull);
  CHECK((entry & core::pte::kSystem) != 0 && (entry & core::pte::kSnooped) != 0 &&
        (entry & AmdNavi4xPageFormat::kAddressMask) == 0x1234'5000ull);
  core::BufferKind dcc;
  dcc.gfx12_dcc = true;
  dcc.uncached = true;
  CHECK(vm.map(0x9000'0000ull, 0x4'0000'0000ull, 0x1000, rw(), dcc) == MemoryStatus::kOk);
  entry = walk(r.vram, plan, vm.root(), 0x9000'0000ull);
  CHECK((entry & core::pte::kDccGc12) != 0 && ((entry >> 54) & 3) == 3);

  // The upper half folds onto bit 47.
  CHECK(vm.map(0xFFFF'8000'0000'0000ull, 0x5'0000'0000ull, 0x1000, rw(), vram_buffer) == MemoryStatus::kOk);
  CHECK((walk(r.vram, plan, vm.root(), 0xFFFF'8000'0000'0000ull) & AmdNavi4xPageFormat::kAddressMask) == 0x5'0000'0000ull);
  CHECK(vm.translate(0xFFFF'8000'0000'0000ull).value() == 0x5'0000'0000ull);

  // Refusals change nothing (no packet sent, no table made).
  const uint64_t doorbells = r.engine.doorbells;
  const uint32_t tables = vm.table_count();
  CHECK(vm.map(va.value() + 0x2000, 0x1000, 0x2000, rw(), vram_buffer) == MemoryStatus::kBadRange);   // partly mapped already
  CHECK(vm.map(0x0000'8000'0000'0000ull, 0x1000, 0x1000, rw(), vram_buffer) == MemoryStatus::kBadRange);   // the hole
  CHECK(vm.map(0x0000'7FFF'FFFF'F000ull, 0x1000, 0x2000, rw(), vram_buffer) == MemoryStatus::kBadRange);   // runs into it
  CHECK(vm.map(0x200000, 0x1000, 0x1001, rw(), vram_buffer) == MemoryStatus::kBadRange);
  CHECK(vm.map(0x200800, 0x1000, 0x1000, rw(), vram_buffer) == MemoryStatus::kBadRange);
  CHECK(vm.map(0x200000, 0x1800, 0x1000, rw(), vram_buffer) == MemoryStatus::kBadRange);
  CHECK(vm.map(0x200000, 1ull << 48, 0x1000, rw(), vram_buffer) == MemoryStatus::kBadRange);
  CHECK(vm.map(0x200000, 0x1000, 0, rw(), vram_buffer) == MemoryStatus::kBadRange);
  core::MappingFlags noalloc = rw();
  noalloc.noalloc = true;
  CHECK(vm.map(0x200000, 0x1000, 0x1000, noalloc, vram_buffer) == MemoryStatus::kBadRange);
  CHECK(r.engine.doorbells == doorbells && vm.table_count() == tables);

  // Unmap the middle page: cleared in video memory, its neighbours kept; unmapping it again sends nothing.
  CHECK(vm.unmap(va.value() + 0x1000, 0x1000) == MemoryStatus::kOk);
  CHECK(walk(r.vram, plan, vm.root(), va.value() + 0x1000) == 0 && walk(r.vram, plan, vm.root(), va.value()) != 0 &&
        walk(r.vram, plan, vm.root(), va.value() + 0x2000) != 0);
  const uint64_t after = r.engine.doorbells;
  CHECK(vm.unmap(va.value() + 0x1000, 0x1000) == MemoryStatus::kOk && r.engine.doorbells == after);
  CHECK(vm.unmap(0x7000'0000'0000ull, 0x1000) == MemoryStatus::kOk && r.engine.doorbells == after);   // no tables there
  CHECK(vm.unmap(0x200800, 0x1000) == MemoryStatus::kBadRange);
  // The whole range, holes included: the two remaining pages cleared as two runs.
  const uint64_t fills_before = r.engine.fills;
  CHECK(vm.unmap(va.value(), 0x3000) == MemoryStatus::kOk && r.engine.fills == fills_before + 2);
  CHECK(walk(r.vram, plan, vm.root(), va.value()) == 0 && walk(r.vram, plan, vm.root(), va.value() + 0x2000) == 0);
  // The tables stay for the next map, which needs no new table.
  CHECK(vm.table_count() == tables && vm.map(va.value(), 0x6'0000'0000ull, 0x1000, rw(), vram_buffer) == MemoryStatus::kOk &&
        vm.table_count() == tables);
  CHECK(vm.release(va.value()) && !vm.release(va.value()));
  CHECK(r.engine.errors.empty());

  vm.shutdown();
  CHECK(!vm.ready() && vm.table_count() == 0 && rig.memory.vram().usage().pinned == pinned);
  CHECK(rig.aperture.violations().empty() && rig.gpu.regs.violations().empty() && rig.doorbells.violations().empty());
}

void test_bind_and_flush() {
  Rig rig;
  Ring r(rig);
  AmdNavi4xVramAddressSpace vm(rig.arena, rig.memory.vram(), rig.memory.plan(), r.ring, rig.memory.tlb());
  CHECK(vm.bind(Hub::kMm, 3) == HubStatus::kBadConfig);   // not initialised
  CHECK(vm.initialize() == MemoryStatus::kOk);
  CHECK(vm.bind(Hub::kMm, 0) == HubStatus::kBadVmid && vm.bind(Hub::kMm, 16) == HubStatus::kBadVmid);
  const HubRegisters& m = hub_registers(Hub::kMm);
  const uint64_t request = rig.gpu.at(nth(m.inv_req0, 1, 17));
  CHECK(vm.bind(Hub::kMm, 3) == HubStatus::kOk);
  // 9.4: the root's physical address | 1 in context 3, then a flush of VMID 3.
  CHECK(rig.gpu.regs.peek(rig.gpu.at(nth(m.context0_base_lo, 2, 3))) == ((vm.root() & 0xFFFFFFFF) | 1));
  CHECK(rig.gpu.regs.peek(rig.gpu.at(nth(m.context0_base_hi, 2, 3))) == (vm.root() >> 32));
  const uint64_t flushes = rig.gpu.regs.writes_to(request).size();
  CHECK(flushes >= 1 && rig.gpu.regs.writes_to(request).back() == 0x00F80008);
  CHECK(vm.map(0x100000, 0x2'0000'0000ull, 0x2000, rw(), core::BufferKind{}) == MemoryStatus::kOk);
  CHECK(rig.gpu.regs.writes_to(request).size() == flushes + 1);
  CHECK(vm.unmap(0x100000, 0x2000) == MemoryStatus::kOk && rig.gpu.regs.writes_to(request).size() == flushes + 2);
  // A failed acknowledge: the entries are written, the map reports kFlush.
  rig.gpu.regs.poke(rig.gpu.at(nth(m.inv_ack0, 1, 17)), 0);
  CHECK(vm.map(0x100000, 0x2'0000'0000ull, 0x1000, rw(), core::BufferKind{}) == MemoryStatus::kFlush);
  CHECK(walk(r.vram, rig.memory.plan(), vm.root(), 0x100000) != 0);
  rig.gpu.regs.poke(rig.gpu.at(nth(m.inv_ack0, 1, 17)), 0xFFFF);
  // Unbound: no more flushes.
  vm.unbind();
  const uint64_t now = rig.gpu.regs.writes_to(request).size();
  CHECK(vm.unmap(0x100000, 0x1000) == MemoryStatus::kOk && rig.gpu.regs.writes_to(request).size() == now);
  CHECK(r.engine.errors.empty());
}

// The engine stops in the middle: the map fails with kEngine, the CPU copy forgets it, and the next change rewrites every table.
void test_engine_failure() {
  Rig rig;
  Ring r(rig);
  const MemoryPlan& plan = rig.memory.plan();
  AmdNavi4xVramAddressSpace vm(rig.arena, rig.memory.vram(), plan, r.ring, rig.memory.tlb());
  CHECK(vm.initialize() == MemoryStatus::kOk);
  CHECK(vm.map(0x100000, 0x2'0000'0000ull, 0x4000, rw(), core::BufferKind{}) == MemoryStatus::kOk);
  r.engine.running = false;
  CHECK(vm.map(0x4000'0000ull, 0x3'0000'0000ull, 0x2000, rw(), core::BufferKind{}) == MemoryStatus::kEngine);
  CHECK(vm.stale() && !vm.translate(0x4000'0000ull).has_value() && vm.translate(0x100000).has_value());
  // Still stopped: the repair cannot run, so nothing else happens.
  CHECK(vm.map(0x8000'0000ull, 0x3'0000'0000ull, 0x1000, rw(), core::BufferKind{}) == MemoryStatus::kEngine && vm.stale());
  CHECK(vm.unmap(0x100000, 0x1000) == MemoryStatus::kEngine && vm.translate(0x100000).has_value());
  // The engine runs the queued work late (the update the space gave up on, then the two repairs that failed to finish in time), and
  // the next change repairs once more and goes on.
  r.engine.resume();
  CHECK(vm.map(0x8000'0000ull, 0x3'0000'0000ull, 0x1000, rw(), core::BufferKind{}) == MemoryStatus::kOk && !vm.stale());
  CHECK(walk(r.vram, plan, vm.root(), 0x4000'0000ull) == 0 && walk(r.vram, plan, vm.root(), 0x4000'1000ull) == 0);
  for (uint64_t i = 0; i < 4; ++i) {
    CHECK((walk(r.vram, plan, vm.root(), 0x100000 + i * 0x1000) & AmdNavi4xPageFormat::kAddressMask) == 0x2'0000'0000ull + i * 0x1000);
  }
  CHECK((walk(r.vram, plan, vm.root(), 0x8000'0000ull) & AmdNavi4xPageFormat::kAddressMask) == 0x3'0000'0000ull);
  // An unmap the engine did not finish: the CPU copy says unmapped and the repair clears video memory too.
  r.engine.running = false;
  CHECK(vm.unmap(0x100000, 0x1000) == MemoryStatus::kEngine && vm.stale() && !vm.translate(0x100000).has_value());
  r.engine.resume();
  CHECK(vm.rewrite() == MemoryStatus::kOk && !vm.stale() && walk(r.vram, plan, vm.root(), 0x100000) == 0 &&
        walk(r.vram, plan, vm.root(), 0x101000) != 0);
  CHECK(r.engine.errors.empty());
  // initialize() on a stopped engine gives the root back.
  {
    const uint64_t pinned = rig.memory.vram().usage().pinned;
    AmdNavi4xVramAddressSpace other(rig.arena, rig.memory.vram(), plan, r.ring, rig.memory.tlb());
    r.engine.running = false;
    CHECK(other.initialize() == MemoryStatus::kEngine && !other.ready() && rig.memory.vram().usage().pinned == pinned);
    r.engine.resume();
    CHECK(other.initialize() == MemoryStatus::kOk);
  }
}

// Video memory lost (S3, BACO): rewrite() puts every table back from the CPU copy, runs of leaves as PTEPDE GEN and scattered entries
// as WRITE packets, in several submissions when the ring is small.
void test_rewrite() {
  Rig rig;
  Ring r(rig, 256);
  const MemoryPlan& plan = rig.memory.plan();
  AmdNavi4xVramAddressSpace vm(rig.arena, rig.memory.vram(), plan, r.ring, rig.memory.tlb());
  CHECK(vm.initialize() == MemoryStatus::kOk);
  CHECK(vm.map(0x200000, 0x2'0000'0000ull, 0x100000, rw(), core::BufferKind{}) == MemoryStatus::kOk);   // a run of 256 leaves
  for (uint64_t i = 0; i < 64; ++i) {   // every other page of the next leaf table: 64 runs of one
    CHECK(vm.map(0x400000 + i * 0x2000, 0x3'0000'0000ull + i * 0x5000, 0x1000, rw(), core::BufferKind{}) == MemoryStatus::kOk);
  }
  r.vram.lose();
  CHECK(walk(r.vram, plan, vm.root(), 0x200000) != vm.translate(0x200000).value());
  const uint64_t fences = r.engine.fences, generates = r.engine.generates;
  CHECK(vm.rewrite() == MemoryStatus::kOk);
  CHECK(r.engine.fences > fences + 1);                 // more than the ring can take at once: several submissions
  CHECK(r.engine.generates == generates + 1);          // the 256-page run
  for (uint64_t off = 0; off < 0x100000; off += 0x1000) {
    uint64_t cpu = 0;
    CHECK(vm.entry_for(0x200000 + off, &cpu) && walk(r.vram, plan, vm.root(), 0x200000 + off) == cpu);
  }
  for (uint64_t i = 0; i < 128; ++i) {
    uint64_t cpu = 0;
    CHECK(vm.entry_for(0x400000 + i * 0x1000, &cpu) && walk(r.vram, plan, vm.root(), 0x400000 + i * 0x1000) == cpu);
    CHECK((cpu != 0) == (i % 2 == 0));
  }
  // The rest of every table is clear again (not 0xA5).
  uint64_t leaf_mc = 0;
  CHECK(vm.leaf_table(0x400000, &leaf_mc));
  for (uint64_t i = 128; i < 512; ++i) CHECK(r.vram.load64(leaf_mc + i * 8) == 0);
  CHECK(!vm.leaf_table(0x7000'0000'0000ull, &leaf_mc));
  CHECK(r.engine.errors.empty());
  // 6 MiB at once: three leaf tables of one PTEPDE GEN each.
  CHECK(vm.map(0x1000'0000ull, 0x4'0000'0000ull, 6ull << 20, rw(), core::BufferKind{}) == MemoryStatus::kOk);
  CHECK((walk(r.vram, plan, vm.root(), 0x1000'0000ull + (5ull << 20)) & AmdNavi4xPageFormat::kAddressMask) == 0x4'0000'0000ull + (5ull << 20));
}

// Video memory running out while the tables of a map are made: nothing of the map stays mapped; the tables made before stay, written.
// Then system memory for the CPU copy running out: the table's video memory is given back.
void test_out_of_memory() {
  Rig rig;
  Ring r(rig);
  const MemoryPlan& plan = rig.memory.plan();
  AmdNavi4xVramAddressSpace vm(rig.arena, rig.memory.vram(), plan, r.ring, rig.memory.tlb());
  CHECK(vm.initialize() == MemoryStatus::kOk);
  // Take all video memory (halving sizes: one block of each size at most), then free exactly two pages.
  struct Block {
    uint64_t offset, bytes;
  };
  std::vector<Block> taken;
  for (uint64_t size = 1ull << 34; size >= 4096; size >>= 1) {
    for (;;) {
      const Optional<uint64_t> got = rig.memory.vram().allocate(size, 4096);
      if (!got.has_value()) break;
      taken.push_back({got.value(), size});
    }
  }
  CHECK(!rig.memory.vram().allocate(4096, 4096).has_value());
  size_t pick = taken.size();
  while (pick > 0 && taken[pick - 1].bytes < 8192) --pick;
  CHECK(pick > 0);
  const Block freed = taken[pick - 1];
  CHECK(rig.memory.vram().release(freed.offset));
  taken.erase(taken.begin() + static_cast<ptrdiff_t>(pick - 1));
  if (freed.bytes > 8192) {
    const Optional<uint64_t> back = rig.memory.vram().allocate(freed.bytes - 8192, 4096);
    CHECK(back.has_value());
    if (back.has_value()) taken.push_back({back.value(), freed.bytes - 8192});
  }
  // A map that needs three tables: two are made (and pointed to), the third cannot be.
  CHECK(vm.map(0x100000, 0x2'0000'0000ull, 0x1000, rw(), core::BufferKind{}) == MemoryStatus::kOutOfMemory);
  CHECK(vm.table_count() == 3 && !vm.translate(0x100000).has_value() && !vm.stale());
  std::vector<std::string> errors;
  CHECK(walk(r.vram, plan, vm.root(), 0x100000, &errors) == 0 && errors.empty());
  // Freed memory: the map now completes on the tables already there.
  CHECK(rig.memory.vram().release(taken.back().offset));
  taken.pop_back();
  CHECK(vm.map(0x100000, 0x2'0000'0000ull, 0x1000, rw(), core::BufferKind{}) == MemoryStatus::kOk && vm.table_count() == 4);
  CHECK((walk(r.vram, plan, vm.root(), 0x100000, &errors) & AmdNavi4xPageFormat::kAddressMask) == 0x2'0000'0000ull && errors.empty());
  for (const Block& block : taken) CHECK(rig.memory.vram().release(block.offset));

  // System memory: every map below needs three new tables; the CPU copy grows by a block of the hive once the first eight are used, and
  // that allocation fails. The table's video memory goes back, nothing of the map stays, and the space is not stale.
  AmdNavi4xVramAddressSpace other(rig.arena, rig.memory.vram(), plan, r.ring, rig.memory.tlb());
  const uint64_t base = rig.memory.vram().usage().pinned;
  CHECK(other.initialize() == MemoryStatus::kOk);
  bool refused = false;
  for (uint64_t i = 1; i <= 6; ++i) {
    const uint64_t va = i << 39;   // a new entry of the root each time
    rig.arena.fail_after(0);
    const MemoryStatus status = other.map(va, 0x2'0000'0000ull + i * 0x1000, 0x1000, rw(), core::BufferKind{});
    rig.arena.clear_failures();
    CHECK(status == MemoryStatus::kOk || status == MemoryStatus::kOutOfMemory);
    if (status == MemoryStatus::kOutOfMemory) {
      refused = true;
      CHECK(!other.translate(va).has_value() && !other.stale());
      CHECK(other.map(va, 0x2'0000'0000ull + i * 0x1000, 0x1000, rw(), core::BufferKind{}) == MemoryStatus::kOk);
    }
    CHECK(rig.memory.vram().usage().pinned - base == 4096ull * other.table_count());
    CHECK((walk(r.vram, plan, other.root(), va) & AmdNavi4xPageFormat::kAddressMask) == 0x2'0000'0000ull + i * 0x1000);
  }
  CHECK(refused && r.engine.errors.empty());
}

// Two address spaces in two threads on one ring: every update waits for its own fence; both end up exactly as mapped.
void test_threads() {
  Rig rig;
  Ring r(rig, 512);
  const MemoryPlan& plan = rig.memory.plan();
  AmdNavi4xVramAddressSpace a(rig.arena, rig.memory.vram(), plan, r.ring, rig.memory.tlb());
  AmdNavi4xVramAddressSpace b(rig.arena, rig.memory.vram(), plan, r.ring, rig.memory.tlb());
  CHECK(a.initialize() == MemoryStatus::kOk && b.initialize() == MemoryStatus::kOk);
  auto work = [&](AmdNavi4xVramAddressSpace& vm, uint64_t physical) {
    for (uint64_t i = 0; i < 64; ++i) {
      CHECK(vm.map(0x100000 + i * 0x300000, physical + i * 0x10000, 0x3000, rw(), core::BufferKind{}) == MemoryStatus::kOk);
      if (i % 3 == 0) CHECK(vm.unmap(0x100000 + i * 0x300000 + 0x1000, 0x1000) == MemoryStatus::kOk);
    }
  };
  std::thread t1([&] { work(a, 0x2'0000'0000ull); });
  std::thread t2([&] { work(b, 0x6'0000'0000ull); });
  t1.join();
  t2.join();
  for (uint64_t i = 0; i < 64; ++i) {
    for (uint64_t p = 0; p < 3; ++p) {
      const uint64_t va = 0x100000 + i * 0x300000 + p * 0x1000;
      const bool hole = i % 3 == 0 && p == 1;
      const uint64_t ea = walk(r.vram, plan, a.root(), va), eb = walk(r.vram, plan, b.root(), va);
      CHECK(hole ? ea == 0 : (ea & AmdNavi4xPageFormat::kAddressMask) == 0x2'0000'0000ull + i * 0x10000 + p * 0x1000);
      CHECK(hole ? eb == 0 : (eb & AmdNavi4xPageFormat::kAddressMask) == 0x6'0000'0000ull + i * 0x10000 + p * 0x1000);
    }
  }
  CHECK(r.engine.errors.empty());
}

}  // namespace

int main() {
  test_write_packet();
  test_submit_fenced();
  test_map_and_walk();
  test_bind_and_flush();
  test_engine_failure();
  test_rewrite();
  test_out_of_memory();
  test_threads();
  if (g_failed) {
    printf("AmdNavi4xVramTablesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xVramTablesTest: all passed\n");
  return 0;
}
