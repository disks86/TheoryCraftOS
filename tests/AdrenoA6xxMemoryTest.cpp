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

// The Adreno A6xx GPU memory, ring memory and SQE loading (AdrenoA6xxMemory, AdrenoA6xxFirmware; docs/Hardware/Qualcomm/AdrenoA6xx.md 8.1, 9.2,
// 9.3, 10.1, 17) over the shared kernel address space (AdrenoCsAddressSpace, TTBR1) and DmaArena:
// - buffers: page rounding, zeroed memory, the page-table entry each kMap* flag makes, cached-coherent only with the quirk, the 64 slots, every
//   bad argument, free and its NotFound, an allocation failure at every index leaving nothing behind;
// - ring memory: sizes, flags with and without HW_APRIV, the shadow address, zero_shadow, failure at every index;
// - load_sqe: the lookup order, the four images' version rules, truncation at every length and bit flips in the version dword, a failure of
//   every allocation, a reload releasing the old image; chip_id_parameter.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxMemory.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using adreno_cs::AdrenoCsAddressSpace;
using adreno_cs::SpaceKind;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ChipInfo chip_for(uint32_t id, const char* soc) {
  StringView machine[1] = {StringView(soc)};
  ChipInfo chip;
  if (!find_chip(id, ArrayView<const StringView>(machine, 1), &chip)) printf("no chip %08x\n", id);
  return chip;
}

struct Space {
  DmaArena arena;
  AdrenoCsAddressSpace space{arena, SpaceKind::Kernel, 48, false};
  bool ok = space.initialize();
};

bool all_zero(ByteView v) {
  for (const uint8_t b : v) {
    if (b != 0) return false;
  }
  return true;
}

void test_allocate() {
  Space s;
  CHECK(s.ok);
  AdrenoA6xxGpuMemory memory(s.arena, s.space, false);
  adreno_gmu::GpuBuffer a, b, c;
  CHECK(memory.allocate(1, 0, &a) == MemoryStatus::Ok);
  CHECK(a.host.size() == 4096 && (a.gpu_address & 0xfff) == 0 && a.gpu_address >= 0xFFFF'0000'0000'0000ull && all_zero(a.host));
  CHECK(s.space.translate(a.gpu_address + 0x10).value_or(0) == driver::dma_bus_address(a.host.data()) + 0x10);
  uint32_t flags = 99;
  CHECK(memory.flags_of(a.gpu_address, &flags) && flags == 0);
  uint64_t entry = 0;
  uint32_t level = 0;
  // Read-only: AP[2]. Privileged: AP[1] clear; not privileged: AP[1] set.
  CHECK(memory.allocate_read_only(8192, &b) && b.host.size() == 8192);
  CHECK(s.space.entry_for(b.gpu_address, &entry, &level) && (entry & adreno_cs::pte::kApReadOnly) != 0 && (entry & adreno_cs::pte::kApUnprivileged) != 0);
  CHECK(memory.flags_of(b.gpu_address, &flags) && flags == adreno_cs::kMapReadOnly);
  CHECK(memory.allocate_writable(4097, true, &c) && c.host.size() == 8192);
  CHECK(s.space.entry_for(c.gpu_address, &entry, &level) && (entry & adreno_cs::pte::kApReadOnly) == 0 && (entry & adreno_cs::pte::kApUnprivileged) == 0);
  CHECK(memory.flags_of(c.gpu_address, &flags) && flags == adreno_cs::kMapPrivileged);
  CHECK(memory.live() == 3);
  CHECK(memory.clean_at(b.gpu_address) && !memory.clean_at(b.gpu_address + 4096));
  // Bad arguments, the coherent rule.
  adreno_gmu::GpuBuffer bad;
  CHECK(memory.allocate(0, 0, &bad) == MemoryStatus::BadArgument);
  CHECK(memory.allocate(UINT64_MAX - 100, 0, &bad) == MemoryStatus::BadArgument);
  CHECK(memory.allocate(4096, 8, &bad) == MemoryStatus::BadArgument);
  CHECK(memory.allocate(4096, adreno_cs::kMapCachedCoherent, &bad) == MemoryStatus::NotAllowed);
  CHECK(memory.live() == 3);
  // Free: not found for a foreign or already freed buffer; the mapping goes.
  adreno_gmu::GpuBuffer foreign = a;
  foreign.gpu_address += 4096;
  CHECK(memory.free(foreign) == MemoryStatus::NotFound);
  CHECK(memory.free(a) == MemoryStatus::Ok && !s.space.translate(a.gpu_address));
  CHECK(memory.free(a) == MemoryStatus::NotFound);
  memory.release(b);
  CHECK(memory.live() == 1 && !memory.flags_of(b.gpu_address, &flags));
  memory.release_all();
  CHECK(memory.live() == 0 && !s.space.translate(c.gpu_address));
  CHECK(s.arena.live_device_bytes() <= 64 * 4096);   // (only the page tables are left)

  // With HAS_CACHED_COHERENT.
  AdrenoA6xxGpuMemory coherent(s.arena, s.space, true);
  CHECK(coherent.allocate(4096, adreno_cs::kMapCachedCoherent, &a) == MemoryStatus::Ok);
  CHECK(s.space.entry_for(a.gpu_address, &entry, &level) && ((entry >> adreno_cs::pte::kAttrIndxShift) & 7) == adreno_cs::kMairWriteBack);
}

void test_slots_and_failures() {
  Space s;
  AdrenoA6xxGpuMemory memory(s.arena, s.space, false);
  std::vector<adreno_gmu::GpuBuffer> held(AdrenoA6xxGpuMemory::kMaxBuffers);
  bool all = true;
  for (adreno_gmu::GpuBuffer& b : held) all &= memory.allocate(4096, 0, &b) == MemoryStatus::Ok;
  CHECK(all && memory.live() == AdrenoA6xxGpuMemory::kMaxBuffers);
  adreno_gmu::GpuBuffer extra;
  CHECK(memory.allocate(4096, 0, &extra) == MemoryStatus::NoSpace);
  CHECK(memory.free(held[10]) == MemoryStatus::Ok && memory.allocate(4096, 0, &extra) == MemoryStatus::Ok);
  memory.release_all();

  // Every allocation index fails once: OutOfMemory, nothing held; then it works.
  const uint64_t baseline = s.arena.live_device_allocations();
  uint32_t failures = 0;
  for (uint32_t i = 0; i < 16; ++i) {
    s.arena.fail_after(i);
    adreno_gmu::GpuBuffer b;
    // (a 2 MiB-aligned size makes the space consider a block; 3 pages need a new level-3 table the first time)
    const MemoryStatus status = memory.allocate(3 * 4096, 0, &b);
    s.arena.clear_failures();
    if (status == MemoryStatus::Ok) {
      CHECK(memory.free(b) == MemoryStatus::Ok);
      break;
    }
    ++failures;
    CHECK(status == MemoryStatus::OutOfMemory && memory.live() == 0);
  }
  CHECK(failures >= 1);
  CHECK(s.arena.live_device_allocations() <= baseline + 2);   // (tables the space keeps)
}

void test_ring_memory() {
  for (const bool apriv : {false, true}) {
    Space s;
    AdrenoA6xxGpuMemory memory(s.arena, s.space, false);
    AdrenoA6xxRingMemory rings;
    adreno_cs::RptrPolicy policy{};
    policy.privileged_buffers = apriv;
    CHECK(!rings.ready());
    CHECK(rings.allocate(memory, policy) == MemoryStatus::Ok && rings.ready());
    CHECK(rings.ring().ready() && rings.ring().size_dwords() == 8192 && rings.ring().gpu_address() == rings.ring_buffer().gpu_address);
    CHECK(rings.memptrs().valid() && rings.memptrs().gpu_address() == rings.memptrs_buffer().gpu_address);
    CHECK(rings.rptr_shadow_address() == rings.memptrs_buffer().gpu_address);
    uint32_t flags = 0;
    const uint32_t priv = apriv ? adreno_cs::kMapPrivileged : 0;
    CHECK(memory.flags_of(rings.ring_buffer().gpu_address, &flags) && flags == (adreno_cs::kMapReadOnly | priv));
    CHECK(memory.flags_of(rings.memptrs_buffer().gpu_address, &flags) && flags == priv);
    rings.memptrs().set_rptr(77);
    rings.memptrs().set_fence(5);
    rings.zero_shadow();
    CHECK(rings.memptrs().rptr() == 0 && rings.memptrs().fence() == 5);
    // A second allocate replaces the first.
    CHECK(rings.allocate(memory, policy) == MemoryStatus::Ok && memory.live() == 2);
    rings.release();
    CHECK(!rings.ready() && memory.live() == 0 && !rings.ring().ready());
    rings.zero_shadow();   // (nothing to do)
    // Failure at every index.
    for (uint32_t i = 0; i < 12; ++i) {
      s.arena.fail_after(i);
      const MemoryStatus status = rings.allocate(memory, policy);
      s.arena.clear_failures();
      if (status == MemoryStatus::Ok) break;
      CHECK(status == MemoryStatus::OutOfMemory && !rings.ready() && memory.live() == 0);
    }
    CHECK(rings.ready());
  }
}

void test_load_sqe() {
  Space s;
  AdrenoA6xxGpuMemory memory(s.arena, s.space, false);
  const ChipInfo a630 = chip_for(0x06030001, "qcom,sdm845");
  drivertest::FakeA6xxFirmwareSource source;
  adreno_gmu::AdrenoGmuSqe sqe;

  // No source, nothing found (both names asked, in order).
  CHECK(load_sqe(nullptr, s.arena, a630, memory, sqe).status == SqeLoad::NoSource);
  SqeLoadReport report = load_sqe(&source, s.arena, a630, memory, sqe);
  CHECK(report.status == SqeLoad::NotFound && std::string(report.name) == "a630_sqe.fw");
  CHECK(source.requests == std::vector<std::string>({"qcom/a630_sqe.fw", "a630_sqe.fw"}));

  // Found under the second name.
  const std::vector<uint8_t> good = drivertest::sqe_image(0x016ee207);
  source.files["a630_sqe.fw"] = good;
  report = load_sqe(&source, s.arena, a630, memory, sqe);
  CHECK(report.ok() && report.lookup == 1 && report.version_word == 0x016ee207 && report.where_am_i && sqe.loaded());
  uint32_t flags = 0;
  CHECK(memory.live() == 1 && memory.flags_of(sqe.sqe_address(), &flags) && flags == adreno_cs::kMapReadOnly);
  CHECK(s.space.translate(sqe.sqe_address()));
  // The image (the file from byte 4) is in the buffer.
  {
    const uint64_t bus = s.space.translate(sqe.sqe_address()).value_or(0);
    const uint8_t* host = reinterpret_cast<const uint8_t*>(bus);   // (DmaArena: bus address == host address)
    CHECK(std::vector<uint8_t>(host, host + good.size() - 4) == std::vector<uint8_t>(good.begin() + 4, good.end()));
  }
  // The first name wins; a reload releases the old buffer.
  source.files["qcom/a630_sqe.fw"] = good;
  report = load_sqe(&source, s.arena, a630, memory, sqe);
  CHECK(report.ok() && report.lookup == 0 && memory.live() == 1);

  // a630 rules: low 12 bits >= 0x190, or (low nibble 0xa and patch nibble >= 1).
  struct Case {
    uint32_t version, patch;
    SqeLoad expected;
  };
  for (const Case& c : {Case{0x016ee18f, 0, SqeLoad::TooOld}, Case{0x016ee190, 0, SqeLoad::Ok}, Case{0x016ee15a, 1, SqeLoad::Ok},
                        Case{0x016ee15a, 0, SqeLoad::TooOld}, Case{0x016ee15b, 1, SqeLoad::TooOld}}) {
    source.files["qcom/a630_sqe.fw"] = drivertest::sqe_image(c.version, c.patch);
    report = load_sqe(&source, s.arena, a630, memory, sqe);
    CHECK(report.status == c.expected);
    CHECK(memory.live() == (c.expected == SqeLoad::Ok ? 1u : 0u) && sqe.loaded() == (c.expected == SqeLoad::Ok));
  }
  // a650: >= 0x095. a660 and a702: anything.
  const ChipInfo a650 = chip_for(0x06050002, "qcom,sm8250");
  source.files["qcom/a650_sqe.fw"] = drivertest::sqe_image(0x016dd094);
  CHECK(load_sqe(&source, s.arena, a650, memory, sqe).status == SqeLoad::TooOld);
  source.files["qcom/a650_sqe.fw"] = drivertest::sqe_image(0x016dd095);
  CHECK(load_sqe(&source, s.arena, a650, memory, sqe).ok());
  const ChipInfo a660 = chip_for(0x06060001, "qcom,sm8350");
  source.files["qcom/a660_sqe.fw"] = drivertest::sqe_image(0x016dc001);
  CHECK(load_sqe(&source, s.arena, a660, memory, sqe).ok());
  const ChipInfo a702 = chip_for(0x07000200, "qcom,qcm2290");
  if (a702.entry) {
    source.files["qcom/a702_sqe.fw"] = drivertest::sqe_image(0x017aa000);
    CHECK(load_sqe(&source, s.arena, a702, memory, sqe).ok());
  }
  sqe.release(memory);
  CHECK(memory.live() == 0);

  // Truncation at every length: whole dwords of at least four dwords load (the version and patch dwords are kept from 16 bytes on).
  for (size_t length = 0; length <= good.size(); ++length) {
    source.files["qcom/a630_sqe.fw"] = std::vector<uint8_t>(good.begin(), good.begin() + length);
    report = load_sqe(&source, s.arena, a630, memory, sqe);
    if (length == 0) {
      CHECK(report.status == SqeLoad::NotFound || report.status == SqeLoad::BadImage);   // (an empty file is "no file" to the source)
    } else if (length >= 16 && length % 4 == 0) {
      CHECK(report.ok());
    } else {
      CHECK(report.status == SqeLoad::BadImage && memory.live() == 0);
    }
  }
  // Every bit of the version dword flipped: accepted exactly when the a630 rule says so.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    const uint32_t version = 0x016ee207 ^ (1u << bit);
    source.files["qcom/a630_sqe.fw"] = drivertest::sqe_image(version);
    const bool accept = (version & 0xfff) >= 0x190;   // (patch dword 0: the 0xa-nibble rule never accepts)
    report = load_sqe(&source, s.arena, a630, memory, sqe);
    CHECK(report.status == (accept ? SqeLoad::Ok : SqeLoad::TooOld));
  }
  // An allocation failure at every index: NoMemory, nothing held.
  source.files["qcom/a630_sqe.fw"] = good;
  bool loaded_once = false;
  for (uint32_t i = 0; i < 16 && !loaded_once; ++i) {
    s.arena.fail_after(i);
    report = load_sqe(&source, s.arena, a630, memory, sqe);
    s.arena.clear_failures();
    if (report.ok()) {
      loaded_once = true;
    } else {
      CHECK((report.status == SqeLoad::NoMemory || report.status == SqeLoad::NotFound) && memory.live() == 0 && !sqe.loaded());
    }
  }
  CHECK(loaded_once);
}

void test_chip_id_parameter() {
  adreno_gmu::SpeedBin bin;
  bin.reported = 0x00a1;
  const ChipInfo a630 = chip_for(0x06030001, "qcom,sdm845");   // revn 630
  CHECK(chip_id_parameter(a630, bin) == 0x06030001);
  const ChipInfo a663 = chip_for(0x06060300, "qcom,sa8775p");   // revn 0: the speed bin in bits 47:32
  if (a663.entry) CHECK(chip_id_parameter(a663, bin) == (0x06060300ull | 0x00a1ull << 32));
  bin.reported = 0xffff;
  if (a663.entry) CHECK(chip_id_parameter(a663, bin) == (0x06060300ull | 0xffffull << 32));
}

}  // namespace

int main() {
  test_allocate();
  test_slots_and_failures();
  test_ring_memory();
  test_load_sqe();
  test_chip_id_parameter();
  if (g_failed) {
    printf("AdrenoA6xxMemoryTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxMemoryTest: all passed\n");
  return 0;
}
