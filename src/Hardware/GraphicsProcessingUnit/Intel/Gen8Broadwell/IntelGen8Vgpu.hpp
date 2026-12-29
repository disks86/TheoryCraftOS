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

// Running as a guest under GVT-g (docs/Hardware/Intel/Gen8Broadwell.md 17.2).
//
//  - gen8_detect_vgpu(): the PVINFO page at BAR 0 + 0x78000: the "vGTvGTvG" magic, version 1.0 or later, the vGPU ID, the
//    capabilities, the guest's mappable and non-mappable GGTT ranges and its fence count. The page is written by the host, so every
//    value is checked before use: a guest refuses to run without full PPGTT or HWSP emulation (17.2 rule 1).
//  - gen8_vgpu_check_ranges() / gen8_vgpu_balloons(): rule 3, the two ranges inside the real aperture and GGTT, and the up to four
//    ranges outside them the guest must reserve ("balloon").
//  - IntelGen8VgpuNotifier: rules 6 and 7, the g2v_notify messages with the page-table roots or the context descriptor written first,
//    under one lock across the writes and the notification, and display_ready.
//
//  - IntelGen8GuestBar: rule 4's "do not use forcewake" for the memory-and-submission unit's forcewake code, which the GT runs over
//    this register space: on a guest the request writes of every well never reach the device (the host traps register access itself)
//    and the acknowledge registers and GT_THREAD_STATUS are answered from the requests, so a well "wakes" at once. Everything else
//    passes through. On bare metal it passes everything through.
//
// The bring-up policy (IntelGen8Gt::initialize): detection first; on a guest stolen memory is not used, the GGTT outside the guest's
// share is reserved before anything is placed in it, RC6 is never enabled, forcewake goes through IntelGen8GuestBar, every PPGTT and
// context the GT creates is announced and its destroy message sent before its memory goes. Rule 2 holds by construction: the unit maps
// only 4 KiB pages in the GGTT and the PPGTT (IntelGen8AddressSpace::map), with or without the huge-GTT capability. Rule 5: Gen8 in
// this unit uses no semaphores between engines and no preemption or timeslicing (10.9, F8).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

// PVINFO (17.2), offsets within BAR 0's register half.
inline constexpr uint32_t kPvinfoBase = 0x78000;
inline constexpr uint32_t kPvinfoBytes = 0x1000;
inline constexpr uint64_t kPvinfoMagic = 0x4776544776544776ull;   // "vGTvGTvG"
inline constexpr uint32_t kPvinfoMagicOffset = 0x00;
inline constexpr uint32_t kPvinfoVersionMajor = 0x08;              // 16 bit
inline constexpr uint32_t kPvinfoVersionMinor = 0x0a;              // 16 bit
inline constexpr uint32_t kPvinfoVgpuId = 0x0c;
inline constexpr uint32_t kPvinfoCapabilities = 0x10;
inline constexpr uint32_t kPvinfoMappableBase = 0x40;
inline constexpr uint32_t kPvinfoMappableSize = 0x44;
inline constexpr uint32_t kPvinfoUnmappableBase = 0x48;
inline constexpr uint32_t kPvinfoUnmappableSize = 0x4c;
inline constexpr uint32_t kPvinfoFenceCount = 0x50;
inline constexpr uint32_t kPvinfoDisplayReady = 0x804;
inline constexpr uint32_t kPvinfoG2vNotify = 0x818;
inline constexpr uint32_t kPvinfoCursorX = 0x830;
inline constexpr uint32_t kPvinfoCursorY = 0x834;
inline constexpr uint32_t kPvinfoPdp0Low = 0x838;                  // pdp[n].lo at 0x838 + 8n, .hi at 0x83c + 8n, n = 0..3
inline constexpr uint32_t kPvinfoContextDescriptorLow = 0x858;
inline constexpr uint32_t kPvinfoContextDescriptorHigh = 0x85c;

inline constexpr uint32_t kVgpuCapFullPpgtt = 1u << 2;
inline constexpr uint32_t kVgpuCapHwspEmulation = 1u << 3;
inline constexpr uint32_t kVgpuCapHugeGtt = 1u << 4;

// g2v_notify message numbers (17.2).
enum class Gen8VgpuMessage : uint32_t {
  Ppgtt3LevelCreate = 2,
  Ppgtt3LevelDestroy = 3,
  Ppgtt4LevelCreate = 4,
  Ppgtt4LevelDestroy = 5,
  ExeclistContextCreate = 6,
  ExeclistContextDestroy = 7,
};

struct Gen8VgpuInfo {
  uint16_t version_major = 0;
  uint16_t version_minor = 0;
  uint32_t vgpu_id = 0;
  uint32_t capabilities = 0;
  bool huge_gtt = false;                // rule 2: without it only 4 KiB GTT pages
  uint32_t mappable_base = 0, mappable_size = 0;       // bytes of GGTT address space
  uint32_t unmappable_base = 0, unmappable_size = 0;
  uint32_t fence_count = 0;
};

// Reads the PVINFO page. `present` is false (and Ok) when the magic is not there: bare metal. A page with the magic but version 0,
// or without full PPGTT or HWSP emulation, is Unsupported (17.2 rule 1: the guest refuses to run). Dead when the BAR reads all-ones,
// BadArgument when `registers` does not reach the page.
[[nodiscard]] MemStatus gen8_detect_vgpu(driver::IRegisterSpace& registers, bool* present, Gen8VgpuInfo* out);

// Rule 3: the mappable range must lie inside the aperture [0, aperture_bytes) and the non-mappable range inside [aperture_bytes,
// ggtt_bytes). Invalid otherwise (also for a size or base the host did not align to 4 KiB, or an empty mappable range).
[[nodiscard]] MemStatus gen8_vgpu_check_ranges(const Gen8VgpuInfo& info, uint64_t aperture_bytes, uint64_t ggtt_bytes);

struct Gen8GgttRange {
  uint64_t start = 0, end = 0;   // [start, end)
};
// The ranges outside the guest's share that it must reserve, in address order, empty ones left out. Writes up to four into `out`
// and the count into `count`. Runs gen8_vgpu_check_ranges first and returns its status.
[[nodiscard]] MemStatus gen8_vgpu_balloons(const Gen8VgpuInfo& info, uint64_t aperture_bytes, uint64_t ggtt_bytes,
                                           ArrayView<Gen8GgttRange> out, uint32_t* count);

// The guest-to-host notifications. One lock covers the root (or descriptor) writes and the message, so two announcements never mix.
class IntelGen8VgpuNotifier {
 public:
  explicit IntelGen8VgpuNotifier(driver::IRegisterSpace& registers) : registers_(registers) {}

  // A 4-level table: its PML4 address in pdp[0]. A 3-level table: its four page-directory addresses in pdp[0..3]. BadArgument for any
  // other root count or an address that is not 4 KiB aligned; nothing is written then.
  [[nodiscard]] MemStatus announce_ppgtt(bool create, ArrayView<const uint64_t> roots);
  // Messages 6 and 7 with the context descriptor written first.
  void announce_context(bool create, uint64_t descriptor);
  // Rule 7, once the display is initialised.
  void display_ready();

 private:
  driver::IRegisterSpace& registers_;
  kernel::Mutex lock_;
};

// Rule 4 for forcewake (see the top of this file). Thread-safe: the shadow requests are atomics.
class IntelGen8GuestBar final : public driver::IRegisterSpace {
 public:
  static constexpr uint32_t kMaxWells = 4;

  explicit IntelGen8GuestBar(driver::IRegisterSpace& bar) : bar_(bar) {}
  IntelGen8GuestBar(const IntelGen8GuestBar&) = delete;
  IntelGen8GuestBar& operator=(const IntelGen8GuestBar&) = delete;

  // Guest mode for the wells `wells` (their request and acknowledge registers, IntelMemForcewake::registers_of). Every shadow request
  // starts clear. BadArgument for more than kMaxWells wells or a well whose registers are the same; nothing changes then.
  [[nodiscard]] MemStatus set_guest(ArrayView<const intel_mem::ForcewakeRegisters> wells);
  // Back to plain pass-through (the GT stopped; the next start detects again).
  void set_bare_metal();
  bool guest() const { return __atomic_load_n(&guest_, __ATOMIC_ACQUIRE); }
  // Forcewake writes kept from the device since set_guest().
  uint64_t dropped_writes() const { return __atomic_load_n(&dropped_, __ATOMIC_RELAXED); }

  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return bar_.length(); }

 private:
  // The index of the well whose request (`ack` false) or acknowledge register (`ack` true) is at `offset`; kMaxWells if none.
  uint32_t well_at(uint64_t offset, bool ack) const;

  driver::IRegisterSpace& bar_;
  intel_mem::ForcewakeRegisters wells_[kMaxWells] = {};
  uint32_t shadow_[kMaxWells] = {};   // atomic: the request bits 15:0 as the masked writes left them
  uint32_t count_ = 0;
  bool guest_ = false;
  uint64_t dropped_ = 0;
};

}  // namespace hardware::intel_gen8
