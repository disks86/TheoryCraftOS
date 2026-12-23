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

// The rings of an A5xx and what belongs to each (docs/Hardware/Qualcomm/AdrenoA5xx.md 7 probe steps 5 and 6, hardware-init steps 26 and 31, 9, 10):
//
//   - up to 4 rings of 32 KiB in priority order (ring 0 highest); 1 on A510 and whenever the PFP microcode lacks CP_WHERE_AM_I
//   - per ring a memptrs block (adreno_cs::Memptrs: read pointer at +0, fence at +4)
//   - with CP_WHERE_AM_I: the read-pointer shadow, one dword per ring, written by CP_WHERE_AM_I
//   - with more than one ring: a preemption record of 64 KiB + 64 bytes (mapped privileged) and a 64-byte counter area (unprivileged) per ring.
//     If any ring, the shadow or a record cannot be allocated, the unit falls back to one ring without preemption (keeping a shadow for it when
//     one dword can still be had).
//
// Not synchronized: the device owns it and serializes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"

namespace hardware::adreno_a5xx {

inline constexpr uint32_t kMaxRings = adreno_cs::kMaxRings;
inline constexpr uint32_t kRbCntl = 0x0800020C;     // 32 KiB, 32-byte blocks, NO_UPDATE (5, 7 step 29)
inline constexpr uint64_t kPreemptCounterBytes = 64;

// The preemption-record header fields the CPU writes (10).
namespace record {
inline constexpr uint32_t kMagic = 0x00, kInfo = 0x04, kData = 0x08, kCntl = 0x0c, kRptr = 0x10, kWptr = 0x14, kRptrAddr = 0x18, kRbase = 0x20,
                          kCounter = 0x28;
}  // namespace record

enum class RingsStatus : uint8_t { Ok, OutOfMemory, BadRing };

// The read pointer of one ring from its CP_WHERE_AM_I shadow dword.
class AdrenoA5xxShadowRptr final : public adreno_cs::IRptrReader {
 public:
  AdrenoA5xxShadowRptr() = default;
  void attach(ByteView dword) { dword_ = dword; }
  uint32_t read_rptr() override;

 private:
  ByteView dword_;
};

class AdrenoA5xxRings {
 public:
  AdrenoA5xxRings() = default;
  AdrenoA5xxRings(const AdrenoA5xxRings&) = delete;
  AdrenoA5xxRings& operator=(const AdrenoA5xxRings&) = delete;

  // Probe steps 5 and 6: the chip's ring count (one without CP_WHERE_AM_I), the rings and memptrs, then for more than one ring the records,
  // counter areas and shadow, falling back to one ring when any of those fails. OutOfMemory only when ring 0 itself cannot be made.
  [[nodiscard]] RingsStatus create(allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, const ChipInfo& chip, bool where_am_i);
  // Unmaps and frees everything. False when an unmap failed (that buffer is kept).
  [[nodiscard]] bool release(IAdrenoA5xxGpuMap& map);

  uint32_t count() const { return count_; }
  bool preemption() const { return count_ > 1; }
  bool has_shadow() const { return shadow_.ready(); }
  adreno_cs::Ring& ring(uint32_t index) { return slots_[index < count_ ? index : 0].ring; }
  adreno_cs::Memptrs& memptrs(uint32_t index) { return slots_[index < count_ ? index : 0].memptrs; }
  // The CP_WHERE_AM_I shadow dword of a ring (0 without shadow), its reader, the record and counter addresses (0 without preemption).
  uint64_t shadow_address(uint32_t index) const { return shadow_.ready() ? shadow_.gpu_address() + uint64_t{index} * 4 : 0; }
  adreno_cs::IRptrReader& shadow_reader(uint32_t index) { return slots_[index < count_ ? index : 0].shadow_reader; }
  uint64_t record_address(uint32_t index) const { return index < count_ && slots_[index].record.ready() ? slots_[index].record.gpu_address() : 0; }
  uint64_t counter_address(uint32_t index) const { return index < count_ && slots_[index].counter.ready() ? slots_[index].counter.gpu_address() : 0; }

  // Hardware-init step 26 (rings empty, memptrs.rptr 0, shadows 0) and, with preemption, step 31 (each record's data, info, wptr and rptr = 0,
  // rbase and rptr_addr rewritten). Everything is cleaned to memory.
  void reset_for_init();
  // Suspend step 4: the read-pointer shadows are zeroed (the hardware state is lost).
  void zero_shadows();
  // Preemption trigger step 4: the chosen ring's write pointer into its record.
  void set_record_wptr(uint32_t index, uint32_t wptr);
  // The record header as the CPU sees it (tests, dumps).
  ConstByteView record_header(uint32_t index) const;

 private:
  struct Slot {
    AdrenoA5xxGpuBuffer ring_buffer, memptrs_buffer, record, counter;
    adreno_cs::Ring ring;
    adreno_cs::Memptrs memptrs;
    AdrenoA5xxShadowRptr shadow_reader;
  };
  [[nodiscard]] bool create_ring(allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, Slot& slot);
  [[nodiscard]] bool create_records(allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, uint32_t rings);
  [[nodiscard]] bool drop_records(IAdrenoA5xxGpuMap& map);
  [[nodiscard]] bool drop_rings(IAdrenoA5xxGpuMap& map, uint32_t from_ring);
  void write_record_fields(uint32_t index);

  Slot slots_[kMaxRings];
  AdrenoA5xxGpuBuffer shadow_;
  uint32_t count_ = 0;
};

}  // namespace hardware::adreno_a5xx
