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

// The Radeon submission request (RadeonKmsCore/AmdRadeonCs) against docs/Hardware/AMD/RadeonKmsCore.md 10.5 and 17: the ring table,
// chunk parsing from a fake user memory (faults, limits, zero lengths, the constant IB rule, the VM rules), every truncated prefix and
// every bit flip of a request and of an IB, the relocation priorities and domains, the validation order, the packet header in both
// layouts and the NOP relocation reference.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCs.hpp"
#include "DmaArena.hpp"

using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// User memory: regions at made-up addresses. A read must lie wholly inside one region.
class FakeUserMemory final : public IAmdRadeonUserMemory {
 public:
  std::map<uint64_t, std::vector<uint8_t>> regions;
  uint32_t reads = 0;
  bool copy_from_user(uint64_t address, ByteView out) override {
    ++reads;
    if (out.empty()) return true;
    for (const auto& [base, bytes] : regions) {
      if (address < base || address - base > bytes.size() || bytes.size() - (address - base) < out.size()) continue;
      memcpy(out.data(), bytes.data() + (address - base), out.size());
      return true;
    }
    return false;
  }
  bool copy_to_user(uint64_t address, ConstByteView in) override {
    for (auto& [base, bytes] : regions) {
      if (address < base || address - base > bytes.size() || bytes.size() - (address - base) < in.size()) continue;
      if (!in.empty()) memcpy(bytes.data() + (address - base), in.data(), in.size());
      return true;
    }
    return false;
  }
  void put_words(uint64_t address, const std::vector<uint32_t>& words) {
    std::vector<uint8_t> bytes(words.size() * 4);
    if (!bytes.empty()) memcpy(bytes.data(), words.data(), bytes.size());
    regions[address] = bytes;
  }
};

void le32(std::vector<uint8_t>& out, uint32_t value) { for (int i = 0; i < 4; ++i) out.push_back(uint8_t(value >> (8 * i))); }
void le64(std::vector<uint8_t>& out, uint64_t value) { for (int i = 0; i < 8; ++i) out.push_back(uint8_t(value >> (8 * i))); }

struct Chunk {
  uint32_t id;
  std::vector<uint32_t> data;
  uint32_t length_override = UINT32_MAX;
};

// Builds a request: the CS structure (returned), the pointer array at 0x10000, chunk headers at 0x20000 + 0x100*i, data at 0x100000 + 0x1000000*i.
std::vector<uint8_t> build(FakeUserMemory& memory, const std::vector<Chunk>& chunks, uint32_t count_override = UINT32_MAX) {
  std::vector<uint8_t> pointers;
  for (size_t i = 0; i < chunks.size(); ++i) {
    const uint64_t header = 0x20000 + 0x100 * i, data = 0x100000 + 0x1000000 * i;
    le64(pointers, header);
    std::vector<uint8_t> h;
    le32(h, chunks[i].id);
    le32(h, chunks[i].length_override != UINT32_MAX ? chunks[i].length_override : uint32_t(chunks[i].data.size()));
    le64(h, data);
    memory.regions[header] = h;
    memory.put_words(data, chunks[i].data);
  }
  memory.regions[0x10000] = pointers;
  std::vector<uint8_t> cs;
  le32(cs, count_override != UINT32_MAX ? count_override : uint32_t(chunks.size()));
  le32(cs, 7);
  le64(cs, 0x10000);
  le64(cs, 0);
  le64(cs, 0);
  return cs;
}

CsRingSupport all_rings(bool vm) {
  CsRingSupport support;
  support.vm_enabled = vm;
  for (uint32_t i = 0; i < kRingCount; ++i) support.checker[i] = support.vm_checker[i] = true;
  return support;
}

const AmdRadeonChip kR420(Family::R420, flag::kPcie, 0x4a49), kRv670(Family::RV670, flag::kPcie, 0x9505),
    kRv770(Family::RV770, flag::kPcie, 0x9440), kCayman(Family::Cayman, flag::kPcie, 0x6718), kTahiti(Family::Tahiti, flag::kPcie, 0x6798),
    kRs780(Family::RS780, flag::kIgp, 0x9610);

void ring_selection() {
  RingIndex ring = RingIndex::Vce2;
  CHECK(cs_select_ring(kR420, cs::kRingGfx, 0, &ring) && ring == RingIndex::Gfx);
  CHECK(cs_select_ring(kR420, cs::kRingCompute, 5, &ring) && ring == RingIndex::Gfx);
  CHECK(cs_select_ring(kCayman, cs::kRingCompute, 5, &ring) && ring == RingIndex::Gfx);   // compute rings only from Tahiti
  CHECK(cs_select_ring(kTahiti, cs::kRingCompute, 1, &ring) && ring == RingIndex::Cp1);
  CHECK(cs_select_ring(kTahiti, cs::kRingCompute, 0, &ring) && ring == RingIndex::Cp2);
  CHECK(cs_select_ring(kTahiti, cs::kRingCompute, -3, &ring) && ring == RingIndex::Cp2);
  CHECK(!cs_select_ring(kR420, cs::kRingDma, 0, &ring) && !cs_select_ring(kRv670, cs::kRingDma, 1, &ring));
  CHECK(cs_select_ring(kRv770, cs::kRingDma, 0, &ring) && ring == RingIndex::Dma0);
  CHECK(cs_select_ring(kCayman, cs::kRingDma, 1, &ring) && ring == RingIndex::Dma0);
  CHECK(cs_select_ring(kCayman, cs::kRingDma, 0, &ring) && ring == RingIndex::Dma1);
  CHECK(cs_select_ring(kRv770, cs::kRingUvd, 0, &ring) && ring == RingIndex::Uvd);
  CHECK(cs_select_ring(kTahiti, cs::kRingVce, 9, &ring) && ring == RingIndex::Vce1);
  CHECK(!cs_select_ring(kTahiti, 5, 0, &ring) && !cs_select_ring(kTahiti, 0xffffffff, 0, &ring));
  CHECK(cs_errno(CsError::Invalid) == -22 && cs_errno(CsError::Fault) == -14 && cs_errno(CsError::NoMemory) == -12 && cs_errno(CsError::Ok) == 0);
}

void parsing() {
  drivertest::DmaArena arena;
  {
    FakeUserMemory memory;
    const auto cs = build(memory, {{cs::kChunkRelocs, {5, 2, 0, 3, 6, 4, 4, 1}}, {cs::kChunkIb, {0xc0001000, 0, 1, 2}},
                                   {cs::kChunkFlags, {cs::kFlagEndOfFrame, cs::kRingDma, 1}}});
    AmdRadeonCsRequest request(arena);
    CHECK(request.parse(kCayman, all_rings(false), ConstByteView(cs.data(), cs.size()), memory) == CsError::Ok);
    CHECK(request.cs_id() == 7 && request.has_ib() && request.has_relocs() && request.ib().size() == 4 && request.ib()[0] == 0xc0001000);
    CHECK(request.reloc_count() == 2 && request.flags() == cs::kFlagEndOfFrame && request.ring() == RingIndex::Dma0 && request.priority() == 1);
    CsReloc reloc;
    CHECK(cs_reloc_at(request.relocs(), 1, &reloc) && reloc.handle == 6 && reloc.read_domains == 4 && reloc.write_domain == 4 && reloc.flags == 1);
    CHECK(!cs_reloc_at(request.relocs(), 2, &reloc));
  }
  {  // No chunks: nothing to do, success, and nothing read past the structure.
    FakeUserMemory memory;
    const auto cs = build(memory, {});
    AmdRadeonCsRequest request(arena);
    memory.reads = 0;
    CHECK(request.parse(kR420, all_rings(false), ConstByteView(cs.data(), cs.size()), memory) == CsError::Ok && !request.has_ib() && memory.reads == 0);
  }
  {  // The FLAGS chunk with one word: flags only, ring stays GFX; trailing partial reloc entry is not an entry.
    FakeUserMemory memory;
    const auto cs = build(memory, {{cs::kChunkFlags, {cs::kFlagKeepTiling}}, {cs::kChunkIb, {0x80000000}}, {cs::kChunkRelocs, {1, 2, 0, 0, 9, 9}}});
    AmdRadeonCsRequest request(arena);
    CHECK(request.parse(kR420, all_rings(false), ConstByteView(cs.data(), cs.size()), memory) == CsError::Ok);
    CHECK(request.ring() == RingIndex::Gfx && request.flags() == cs::kFlagKeepTiling && request.reloc_count() == 1);
  }
  {  // Zero-length IB, constant IB and FLAGS chunks are rejected; a zero-length RELOCS chunk is an empty list.
    for (uint32_t id : {cs::kChunkIb, cs::kChunkConstIb, cs::kChunkFlags}) {
      FakeUserMemory memory;
      const auto cs = build(memory, {{id, {}}});
      AmdRadeonCsRequest request(arena);
      CHECK(request.parse(kTahiti, all_rings(true), ConstByteView(cs.data(), cs.size()), memory) == CsError::Invalid);
    }
    FakeUserMemory memory;
    const auto cs = build(memory, {{cs::kChunkRelocs, {}}, {cs::kChunkIb, {0x80000000}}});
    AmdRadeonCsRequest request(arena);
    CHECK(request.parse(kR420, all_rings(false), ConstByteView(cs.data(), cs.size()), memory) == CsError::Ok && request.has_relocs() &&
          request.reloc_count() == 0);
  }
  {  // Unknown chunks are carried, not read; a repeated IB chunk: the last one counts.
    FakeUserMemory memory;
    const auto cs = build(memory, {{9, {1, 2, 3}}, {cs::kChunkIb, {1}}, {cs::kChunkIb, {2, 3}}});
    memory.regions.erase(0x100000);   // the unknown chunk's data cannot even be read
    AmdRadeonCsRequest request(arena);
    CHECK(request.parse(kR420, all_rings(false), ConstByteView(cs.data(), cs.size()), memory) == CsError::Ok && request.ib().size() == 2 &&
          request.ib()[0] == 2);
  }
  {  // The constant IB: kept for a Tahiti VM submission, dropped otherwise.
    FakeUserMemory memory;
    const auto cs = build(memory, {{cs::kChunkConstIb, {1, 2}}, {cs::kChunkIb, {3}}, {cs::kChunkFlags, {cs::kFlagUseVm}}});
    AmdRadeonCsRequest request(arena);
    CHECK(request.parse(kTahiti, all_rings(true), ConstByteView(cs.data(), cs.size()), memory) == CsError::Ok && request.has_const_ib() &&
          request.const_ib().size() == 2 && request.use_vm());
    CHECK(request.parse(kCayman, all_rings(true), ConstByteView(cs.data(), cs.size()), memory) == CsError::Ok && !request.has_const_ib());
    FakeUserMemory plain;
    const auto cs2 = build(plain, {{cs::kChunkConstIb, {1, 2}}, {cs::kChunkIb, {3}}});
    CHECK(request.parse(kTahiti, all_rings(true), ConstByteView(cs2.data(), cs2.size()), plain) == CsError::Ok && !request.has_const_ib());
  }
  {  // VM rules: the flag without a running VM manager, the IB size limit, the per-ring checkers.
    FakeUserMemory memory;
    const auto cs = build(memory, {{cs::kChunkIb, {3}}, {cs::kChunkFlags, {cs::kFlagUseVm, cs::kRingGfx}}});
    AmdRadeonCsRequest request(arena);
    CHECK(request.parse(kCayman, all_rings(false), ConstByteView(cs.data(), cs.size()), memory) == CsError::Invalid);
    CHECK(request.parse(kCayman, all_rings(true), ConstByteView(cs.data(), cs.size()), memory) == CsError::Ok);
    CsRingSupport no_vm_checker = all_rings(true);
    no_vm_checker.vm_checker[0] = false;
    CHECK(request.parse(kCayman, no_vm_checker, ConstByteView(cs.data(), cs.size()), memory) == CsError::Invalid);
    std::vector<uint32_t> big(cs::kIbVmMaxWords + 1, 0x80000000);
    FakeUserMemory large;
    const auto cs2 = build(large, {{cs::kChunkIb, big}, {cs::kChunkFlags, {cs::kFlagUseVm}}});
    CHECK(request.parse(kCayman, all_rings(true), ConstByteView(cs2.data(), cs2.size()), large) == CsError::Invalid);
    FakeUserMemory large_plain;
    const auto cs3 = build(large_plain, {{cs::kChunkIb, big}});
    CHECK(request.parse(kCayman, all_rings(true), ConstByteView(cs3.data(), cs3.size()), large_plain) == CsError::Ok);   // no VM: no 64 Ki limit
    CsRingSupport no_checker = all_rings(true);
    no_checker.checker[static_cast<uint32_t>(RingIndex::Dma0)] = false;
    FakeUserMemory dma;
    const auto cs4 = build(dma, {{cs::kChunkIb, {3}}, {cs::kChunkFlags, {0, cs::kRingDma, 1}}});
    CHECK(request.parse(kCayman, no_checker, ConstByteView(cs4.data(), cs4.size()), dma) == CsError::Invalid);   // DMA 0 requires VM here
    CHECK(request.parse(kRv670, all_rings(false), ConstByteView(cs4.data(), cs4.size()), dma) == CsError::Invalid);   // no DMA ring use before RV770
    FakeUserMemory uvd;
    const auto cs5 = build(uvd, {{cs::kChunkIb, {3}}, {cs::kChunkFlags, {0, cs::kRingUvd}}});
    CHECK(request.parse(kR420, all_rings(false), ConstByteView(cs5.data(), cs5.size()), uvd) == CsError::Invalid);   // no UVD ring
    CHECK(request.parse(kRv770, all_rings(false), ConstByteView(cs5.data(), cs5.size()), uvd) == CsError::Ok && request.ring() == RingIndex::Uvd);
  }
  {  // Limits and faults.
    FakeUserMemory memory;
    const auto cs = build(memory, {{cs::kChunkIb, {3}}}, cs::kMaxChunks + 1);
    AmdRadeonCsRequest request(arena);
    CHECK(request.parse(kR420, all_rings(false), ConstByteView(cs.data(), cs.size()), memory) == CsError::Invalid);
    FakeUserMemory huge;
    const auto cs2 = build(huge, {{cs::kChunkIb, {3}, cs::kMaxChunkWords + 1}});
    CHECK(request.parse(kR420, all_rings(false), ConstByteView(cs2.data(), cs2.size()), huge) == CsError::Invalid);
    FakeUserMemory short_data;
    const auto cs3 = build(short_data, {{cs::kChunkIb, {3}, 2}});   // claims 2 words, holds 1
    CHECK(request.parse(kR420, all_rings(false), ConstByteView(cs3.data(), cs3.size()), short_data) == CsError::Fault);
    FakeUserMemory no_array;
    const auto cs4 = build(no_array, {{cs::kChunkIb, {3}}}, 2);   // the pointer array holds one pointer
    CHECK(request.parse(kR420, all_rings(false), ConstByteView(cs4.data(), cs4.size()), no_array) == CsError::Fault);
    FakeUserMemory no_header;
    const auto cs5 = build(no_header, {{cs::kChunkIb, {3}}});
    no_header.regions.erase(0x20000);
    CHECK(request.parse(kR420, all_rings(false), ConstByteView(cs5.data(), cs5.size()), no_header) == CsError::Fault);
    // Memory runs out for each copy in turn.
    FakeUserMemory three;
    const auto cs6 = build(three, {{cs::kChunkRelocs, {1, 2, 0, 0}}, {cs::kChunkIb, {3}}});
    for (uint32_t n = 0; n < 2; ++n) {
      drivertest::DmaArena tight;
      tight.fail_after(n);
      AmdRadeonCsRequest limited(tight);
      CHECK(limited.parse(kR420, all_rings(false), ConstByteView(cs6.data(), cs6.size()), three) == CsError::NoMemory);
    }
  }
  {  // Every truncated prefix of the structure, and every bit flip of the structure, the chunk headers and the FLAGS data.
    FakeUserMemory memory;
    const auto cs = build(memory, {{cs::kChunkRelocs, {5, 2, 0, 3}}, {cs::kChunkIb, {0xc0001000, 0, 1}}, {cs::kChunkFlags, {0, 0, 0}}});
    AmdRadeonCsRequest request(arena);
    for (size_t n = 0; n < cs.size(); ++n) {
      CHECK(request.parse(kCayman, all_rings(false), ConstByteView(cs.data(), n), memory) == CsError::Invalid);
    }
    for (size_t bit = 0; bit < cs.size() * 8; ++bit) {
      std::vector<uint8_t> flipped = cs;
      flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
      const CsError error = request.parse(kCayman, all_rings(false), ConstByteView(flipped.data(), flipped.size()), memory);
      const bool count_bit = bit < 32, id_bit = bit >= 32 && bit < 64, tail_bit = bit >= 128;
      if (id_bit || tail_bit) CHECK(error == CsError::Ok);   // the id and the limits are outputs
      if (count_bit) {
        const uint32_t count = uint32_t(flipped[0]) | uint32_t(flipped[1]) << 8 | uint32_t(flipped[2]) << 16 | uint32_t(flipped[3]) << 24;
        if (count <= 2) CHECK(error == CsError::Ok);                        // fewer chunks of the same list
        else if (count <= cs::kMaxChunks) CHECK(error == CsError::Fault);   // the pointer array holds three
        else CHECK(error == CsError::Invalid);
      }
    }
    for (uint64_t header : {0x20000ull, 0x20100ull, 0x20200ull, 0x2100000ull}) {
      const std::vector<uint8_t> original = memory.regions[header];
      for (size_t bit = 0; bit < original.size() * 8; ++bit) {
        memory.regions[header] = original;
        memory.regions[header][bit / 8] ^= uint8_t(1u << (bit % 8));
        const CsError error = request.parse(kCayman, all_rings(false), ConstByteView(cs.data(), cs.size()), memory);
        if (error == CsError::Ok) CHECK(request.ib().size() <= cs::kMaxChunkWords);
      }
      memory.regions[header] = original;
    }
    CHECK(request.parse(kCayman, all_rings(false), ConstByteView(cs.data(), cs.size()), memory) == CsError::Ok);
  }
}

void relocations() {
  constexpr uint32_t kCpu = 1, kGtt = 2, kVram = 4;
  CsPlacement placement;
  CHECK(cs_place_relocation(kCayman, RingIndex::Gfx, false, 0, {1, kGtt, kVram, 5}, {}, &placement) == CsError::Ok);
  CHECK(placement.priority == 11 && placement.preferred == kVram && placement.allowed == (kVram | kGtt) && !placement.shared);
  CHECK(cs_place_relocation(kCayman, RingIndex::Gfx, false, 0, {1, kGtt | kVram, 0, 0x13}, {}, &placement) == CsError::Ok);
  CHECK(placement.priority == 6 && placement.preferred == (kGtt | kVram) && placement.allowed == (kGtt | kVram) && placement.shared);
  CHECK(cs_place_relocation(kCayman, RingIndex::Gfx, false, 0, {1, kGtt, 0, 0}, {}, &placement) == CsError::Ok && placement.allowed == kGtt);
  CHECK(cs_place_relocation(kCayman, RingIndex::Gfx, false, 0, {1, kCpu | kGtt, 0, 0}, {}, &placement) == CsError::Invalid);
  CHECK(cs_place_relocation(kCayman, RingIndex::Gfx, false, 0, {1, kVram, kCpu, 0}, {}, &placement) == CsError::Invalid);
  // User pointers: GTT only.
  CsBufferFacts userptr;
  userptr.user_pointer = true;
  CHECK(cs_place_relocation(kCayman, RingIndex::Gfx, false, 0, {1, kGtt | kVram, 0, 0}, userptr, &placement) == CsError::Ok &&
        placement.preferred == kGtt && placement.allowed == kGtt);
  CHECK(cs_place_relocation(kCayman, RingIndex::Gfx, false, 0, {1, kVram, 0, 0}, userptr, &placement) == CsError::Invalid);
  // dma-buf: never VRAM.
  CsBufferFacts shared;
  shared.dma_buf_shared = true;
  CHECK(cs_place_relocation(kCayman, RingIndex::Gfx, false, 0, {1, kVram, 0, 0}, shared, &placement) == CsError::Ok && placement.allowed == kGtt &&
        placement.preferred == kVram);
  CHECK(cs_place_relocation(kCayman, RingIndex::Gfx, false, 0, {1, kGtt | kVram, kGtt | kVram, 0}, shared, &placement) == CsError::Ok &&
        placement.allowed == kGtt);
  CsBufferFacts both = shared;
  CHECK(cs_place_relocation(kCayman, RingIndex::Uvd, false, 0, {1, kGtt, 0, 0}, both, &placement) == CsError::Invalid);   // forced VRAM, shared
  // UVD: the first relocation forced into VRAM at 32; the others too on AGP boards and on RS780/RS880.
  CHECK(cs_place_relocation(kCayman, RingIndex::Uvd, false, 0, {1, kCpu, 0, 15}, {}, &placement) == CsError::Ok && placement.priority == 32 &&
        placement.preferred == kVram && placement.allowed == kVram);
  CHECK(cs_place_relocation(kCayman, RingIndex::Uvd, false, 1, {1, kGtt, 0, 0}, {}, &placement) == CsError::Ok && placement.allowed == kGtt);
  CHECK(cs_place_relocation(kCayman, RingIndex::Uvd, true, 1, {1, kGtt, 0, 0}, {}, &placement) == CsError::Ok && placement.allowed == kVram);
  CHECK(cs_place_relocation(kRs780, RingIndex::Uvd, false, 3, {1, kGtt, 0, 0}, {}, &placement) == CsError::Ok && placement.priority == 32);
  CHECK(cs_place_relocation(kRs780, RingIndex::Gfx, false, 0, {1, kGtt, 0, 0}, {}, &placement) == CsError::Ok && placement.priority == 0);

  drivertest::DmaArena arena;
  std::vector<CsPlacement> list(6);
  const uint32_t priorities[] = {3, 32, 3, 0, 31, 32};
  for (size_t i = 0; i < list.size(); ++i) list[i].priority = priorities[i];
  List<uint32_t> order(arena);
  CHECK(cs_validation_order(ArrayView<const CsPlacement>(list.data(), list.size()), order) && order.count() == 6);
  const uint32_t expected[] = {1, 5, 4, 0, 2, 3};
  for (uint32_t i = 0; i < 6; ++i) CHECK(order[i] == expected[i]);
  CHECK(cs_validation_order(ArrayView<const CsPlacement>(), order) && order.count() == 0);
  drivertest::DmaArena tight;
  tight.fail_after(0);
  List<uint32_t> failing(tight);
  CHECK(!cs_validation_order(ArrayView<const CsPlacement>(list.data(), list.size()), failing));
}

void packets() {
  // R100 type 0: register 0x1454 (index 0x515), two values, one-register bit.
  const uint32_t r100[] = {0x00018515u, 1, 2};
  CsPacket packet;
  CHECK(cs_parse_packet(ArrayView<const uint32_t>(r100), 0, false, &packet) == CsError::Ok && packet.type == CsPacketType::Register &&
        packet.reg == 0x1454 && packet.one_register && packet.count == 1 && packet.words == 3);
  CHECK(cs_parse_packet(ArrayView<const uint32_t>(r100), 0, true, &packet) == CsError::Ok && packet.reg == 0x8515 * 4 && !packet.one_register);
  const uint32_t too_short[] = {0x00028515u, 1, 2};   // three payload words claimed
  CHECK(cs_parse_packet(ArrayView<const uint32_t>(too_short), 0, false, &packet) == CsError::Invalid);
  const uint32_t type1[] = {0x40000000u, 0};
  CHECK(cs_parse_packet(ArrayView<const uint32_t>(type1), 0, false, &packet) == CsError::Invalid);
  const uint32_t filler[] = {0x80000000u};
  CHECK(cs_parse_packet(ArrayView<const uint32_t>(filler), 0, true, &packet) == CsError::Ok && packet.type == CsPacketType::Filler && packet.words == 1);
  CHECK(cs_parse_packet(ArrayView<const uint32_t>(filler), 1, true, &packet) == CsError::Invalid);
  // Type 3 SET_CONTEXT_REG-like opcode 0x69 with two payload words, then the NOP with relocation offset 4 (entry 1).
  const uint32_t ib[] = {0xc0016900u, 0x10, 0x1234, 0xc0001000u, 4, 0x80000000u};
  CHECK(cs_parse_packet(ArrayView<const uint32_t>(ib), 0, true, &packet) == CsError::Ok && packet.type == CsPacketType::Command &&
        packet.opcode == 0x69 && packet.words == 3);
  CHECK(cs_next_is_nop(ArrayView<const uint32_t>(ib), 3, true) && !cs_next_is_nop(ArrayView<const uint32_t>(ib), 0, true) &&
        !cs_next_is_nop(ArrayView<const uint32_t>(ib), 6, true));
  const uint32_t relocs[] = {10, 2, 0, 0, 11, 4, 4, 0x1};
  AmdRadeonCsCursor cursor(ArrayView<const uint32_t>(ib), true);
  CHECK(cursor.next(&packet) == CsError::Ok && cursor.index() == 3);
  uint32_t value = 0;
  CHECK(cursor.payload(packet, 1, &value) && value == 0x1234 && !cursor.payload(packet, 2, &value));
  CsRelocRef reference;
  CHECK(cursor.relocation(ArrayView<const uint32_t>(relocs), false, &reference) == CsError::Ok && reference.entry == 1 && cursor.index() == 5);
  CHECK(cursor.next(&packet) == CsError::Ok && packet.type == CsPacketType::Filler && cursor.at_end());
  CHECK(cursor.next(&packet) == CsError::Invalid);
  // The legacy form: offset from words 0 and 3 of the entry.
  uint32_t index = 3;
  CHECK(cs_next_relocation(ArrayView<const uint32_t>(ib), &index, true, ArrayView<const uint32_t>(relocs), true, &reference) == CsError::Ok &&
        reference.legacy_offset == ((uint64_t{1} << 32) | 11));
  // Failures: no chunk, not a NOP, an offset past the chunk or in a partial entry.
  index = 3;
  CHECK(cs_next_relocation(ArrayView<const uint32_t>(ib), &index, true, ArrayView<const uint32_t>(), false, &reference) == CsError::Invalid);
  index = 0;
  CHECK(cs_next_relocation(ArrayView<const uint32_t>(ib), &index, true, ArrayView<const uint32_t>(relocs), false, &reference) == CsError::Invalid);
  const uint32_t far[] = {0xc0001000u, 8};
  index = 0;
  CHECK(cs_next_relocation(ArrayView<const uint32_t>(far), &index, true, ArrayView<const uint32_t>(relocs), false, &reference) == CsError::Invalid);
  const uint32_t partial_relocs[] = {10, 2, 0, 0, 11, 4};
  const uint32_t second[] = {0xc0001000u, 4};
  index = 0;
  CHECK(cs_next_relocation(ArrayView<const uint32_t>(second), &index, true, ArrayView<const uint32_t>(partial_relocs), false, &reference) ==
        CsError::Invalid);
  const uint32_t unaligned[] = {0xc0001000u, 1};   // word 1 lies in entry 0: the reference takes entry 0, the legacy form reads words 1 and 4
  index = 0;
  CHECK(cs_next_relocation(ArrayView<const uint32_t>(unaligned), &index, true, ArrayView<const uint32_t>(relocs), false, &reference) == CsError::Ok &&
        reference.entry == 0);
  index = 0;
  CHECK(cs_next_relocation(ArrayView<const uint32_t>(unaligned), &index, true, ArrayView<const uint32_t>(relocs), true, &reference) == CsError::Ok &&
        reference.legacy_offset == ((uint64_t{11} << 32) | 2));
  const uint32_t nop_only[] = {0xc0001000u};   // a NOP header without its word
  index = 0;
  CHECK(cs_next_relocation(ArrayView<const uint32_t>(nop_only), &index, true, ArrayView<const uint32_t>(relocs), false, &reference) == CsError::Invalid);

  // Every truncated prefix and every bit flip of the IB: the walk never reads outside it and always moves forward.
  for (bool r600 : {false, true}) {
    for (size_t n = 0; n <= sizeof(ib) / 4; ++n) {
      AmdRadeonCsCursor walk(ArrayView<const uint32_t>(ib, n), r600);
      uint32_t steps = 0;
      while (!walk.at_end() && walk.next(&packet) == CsError::Ok) {
        CHECK(walk.index() <= n);
        ++steps;
      }
      CHECK(steps <= n);
    }
    for (size_t bit = 0; bit < sizeof(ib) * 8; ++bit) {
      uint32_t copy[sizeof(ib) / 4];
      memcpy(copy, ib, sizeof(ib));
      copy[bit / 32] ^= 1u << (bit % 32);
      AmdRadeonCsCursor walk(ArrayView<const uint32_t>(copy), r600);
      while (!walk.at_end()) {
        const uint32_t before = walk.index();
        if (walk.next(&packet) != CsError::Ok) break;
        CHECK(walk.index() > before && walk.index() <= sizeof(copy) / 4);
        if (cs_next_is_nop(ArrayView<const uint32_t>(copy), walk.index(), r600)) {
          if (walk.relocation(ArrayView<const uint32_t>(relocs), true, &reference) == CsError::Ok) CHECK(reference.entry < 2);
        }
      }
    }
  }
}

}  // namespace

int main() {
  ring_selection();
  parsing();
  relocations();
  packets();
  if (g_failed != 0) {
    printf("AmdRadeonCsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonCsTest: all passed\n");
  return 0;
}
