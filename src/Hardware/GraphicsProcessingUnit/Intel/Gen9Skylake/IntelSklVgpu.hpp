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

// Running as a GVT-g guest (docs/Hardware/Intel/Gen9Skylake.md 15.8): the PVINFO page at 0x78000 of BAR 0 and the guest rules.
//
//   read_vgpu_info()      rule 1: the magic and a major version of at least 1, then every field of the page the guest reads.
//   check_vgpu_caps()     rule 2: full PPGTT (bit 2) and status-page emulation (bit 3) are required; bit 4 allows 64 KiB pages.
//   check_vgpu_ranges()   rule 3: the mappable range inside the aperture, the non-mappable range between the aperture and the GGTT end.
//   balloon_spans()       rule 3: everything outside the two ranges (at most four spans), and balloon_ggtt() reserves them in the GGTT
//                         so that nothing is ever placed there.
//   vgpu_fence_count()    rule 4: the fence registers the guest may use.
//   vgpu_policy()         rule 5: no forcewake, no RC6, no semaphores, no preemption, no time slicing; 4 KiB pages unless bit 4.
//   apply_vgpu_facts()    the i915 facts of section 17 under rules 4 and 5 (NUM_FENCES_AVAIL, the scheduler capabilities).
//   IntelSklVgpuWells     rule 5 for the shared forcewake code: a register space that answers the well handshake itself, so no
//                         forcewake request reaches the host.
//   IntelSklVgpuGtt       the GTT window of BAR 0 restricted to the vGPU's two ranges: entry writes outside them are not sent to the
//                         host (it owns those entries), reads there return 0.
//   IntelSklVgpuChannel   the guest-to-host notifications: the root pointers into the PDP fields, then the code into 0x818 (codes 2 to
//                         7), the execlist descriptor for codes 6 and 7, and the display-ready word.
//
// Threading: the info functions are pure. IntelSklVgpuWells and IntelSklVgpuGtt are used under the locks of their users (the forcewake
// object's and the GGTT's) and keep their own state atomic. IntelSklVgpuChannel serialises a notification (fields, then code) under its
// own mutex, so two address spaces created at once do not mix their root pointers.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_skl {

// Section 15.8: the PVINFO page of a GVT-g vGPU (offsets from BAR 0).
namespace pvinfo {
inline constexpr uint32_t kPage = 0x78000;
inline constexpr uint32_t kPageBytes = 0x1000;
inline constexpr uint64_t kMagic = 0x4776544776544776ull;   // "vGTvGTvG"
inline constexpr uint32_t kVersionMajor = 0x8;              // 2 bytes
inline constexpr uint32_t kVersionMinor = 0xA;              // 2 bytes
inline constexpr uint32_t kInstanceId = 0xC;
inline constexpr uint32_t kCapabilities = 0x10;
inline constexpr uint32_t kMappableBase = 0x40, kMappableSize = 0x44;
inline constexpr uint32_t kHiddenBase = 0x48, kHiddenSize = 0x4C;
inline constexpr uint32_t kFenceCount = 0x50;
inline constexpr uint32_t kDisplayReady = 0x804;
inline constexpr uint32_t kNotify = 0x818;
inline constexpr uint32_t kCursorX = 0x830, kCursorY = 0x834;
inline constexpr uint32_t kPdp = 0x838;                     // PDP0 to PDP3, each low then high: 0x838 to 0x857
inline constexpr uint32_t kPdpCount = 4;
inline constexpr uint32_t kExeclistDescriptorLow = 0x858, kExeclistDescriptorHigh = 0x85C;
inline constexpr uint32_t kCapFullPpgtt = 1u << 2;
inline constexpr uint32_t kCapCsbEmulation = 1u << 3;
inline constexpr uint32_t kCapHugeGtt = 1u << 4;
}  // namespace pvinfo

// The notification codes written to 0x818 (code 1 is accepted and ignored by the host, so the guest never sends it).
enum class VgpuNotify : uint32_t {
  Ppgtt3Create = 2,
  Ppgtt3Destroy = 3,
  Ppgtt4Create = 4,
  Ppgtt4Destroy = 5,
  ExeclistContextCreate = 6,
  ExeclistContextDestroy = 7,
};

struct IntelSklVgpuInfo {
  uint16_t major = 0, minor = 0;
  uint32_t instance_id = 0;
  uint32_t capabilities = 0;
  uint64_t mappable_base = 0, mappable_bytes = 0;   // the vGPU's part of the aperture (GGTT addresses)
  uint64_t hidden_base = 0, hidden_bytes = 0;       // its part of the GGTT above the aperture
  uint32_t fences = 0;                              // fence registers it may use

  bool full_ppgtt() const { return (capabilities & pvinfo::kCapFullPpgtt) != 0; }
  bool csb_emulation() const { return (capabilities & pvinfo::kCapCsbEmulation) != 0; }
  bool huge_pages() const { return (capabilities & pvinfo::kCapHugeGtt) != 0; }
  uint64_t mappable_end() const { return mappable_base + mappable_bytes; }
  uint64_t hidden_end() const { return hidden_base + hidden_bytes; }
  // True when [address, address + bytes) lies inside one of the two ranges.
  bool owns(uint64_t address, uint64_t bytes) const;
};

// Rule 1 only: the magic and the major version. False for a page that is too short to hold them.
[[nodiscard]] bool is_gvt_guest(driver::IRegisterSpace& bar0);
// Rule 1, then the fields of the page. NotReady: not a vGPU (no magic, or major version 0); Dead: the page reads all-ones; BadArgument: a
// register space too short for the PVINFO page.
[[nodiscard]] intel_mem::MemStatus read_vgpu_info(driver::IRegisterSpace& bar0, IntelSklVgpuInfo* out);

enum class VgpuRefusal : uint8_t {
  None,
  NoFullPpgtt,      // capability bit 2 clear
  NoCsbEmulation,   // capability bit 3 clear
  NoMappable,       // rule 3: the mappable range is empty, unaligned or outside the aperture
  NoHidden,         // rule 3: the non-mappable range is empty, unaligned, below the aperture end or beyond the GGTT
};
const char* vgpu_refusal_text(VgpuRefusal refusal);

// Rule 2.
VgpuRefusal check_vgpu_caps(const IntelSklVgpuInfo& info);
// Rule 3 against the aperture size (BAR 2: the mappable GGTT) and the GGTT address space. Both ranges must be page aligned (the GGTT maps
// 4 KiB pages) and non-empty (the unit places its objects in the non-mappable range and the CPU reaches the aperture only in its own part).
VgpuRefusal check_vgpu_ranges(const IntelSklVgpuInfo& info, uint64_t aperture_bytes, uint64_t ggtt_bytes);

struct VgpuSpan {
  uint64_t start = 0, bytes = 0;
};
inline constexpr uint32_t kMaxBalloonSpans = 4;
// Rule 3: the parts of [0, ggtt_bytes) outside the two ranges, in address order (below the mappable range, from its end to the aperture
// end, from the aperture end to the non-mappable range, from its end to the GGTT end), empty ones left out. Returns how many were
// written; 0 when `out` is too small for them (nothing written then). The ranges must have passed check_vgpu_ranges().
uint32_t balloon_spans(const IntelSklVgpuInfo& info, uint64_t aperture_bytes, uint64_t ggtt_bytes, ArrayView<VgpuSpan> out);
// Reserves the spans in `ggtt` so that no allocation lands in them. The pages IntelMemGgtt keeps for itself (the first two, the last
// entry) are already reserved and are left out of each span. NoSpace when a span is no longer free (an allocation was made before the
// ballooning, which is a caller error); the spans reserved before it stay reserved.
[[nodiscard]] intel_mem::MemStatus balloon_ggtt(intel_mem::IntelMemGgtt& ggtt, ArrayView<const VgpuSpan> spans);

// Rule 4: the fence registers the guest uses, never more than the device has (fence_count of the shared platform table).
uint32_t vgpu_fence_count(const IntelSklVgpuInfo& info, const IntelSklIdentity& identity);

// Rule 5 and the page-size half of rule 2.
struct IntelSklGuestPolicy {
  bool forcewake = true;      // request the wells (false: the host handles them)
  bool rc6 = true;
  bool semaphores = true;     // MI_SEMAPHORE_WAIT between requests (the busy-wait of 10.5 step 6 included)
  bool preemption = true;
  bool time_slicing = true;
  bool pages_64k = true;      // 64 KiB pages in the PPGTT (9.2)
};
IntelSklGuestPolicy native_policy();
IntelSklGuestPolicy vgpu_policy(const IntelSklVgpuInfo& info);

// The facts of section 17 that the guest rules change: NUM_FENCES_AVAIL (rule 4) and the scheduler capabilities (no preemption, no
// semaphores: rule 5).
void apply_vgpu_facts(const IntelSklVgpuInfo& info, const IntelSklIdentity& identity, intel_mem::I915DeviceFacts* facts);

// Rule 5 for IntelMemForcewake: a register space over BAR 0 that keeps the masked request registers of the wells itself and answers each
// well's acknowledge register with them (bits 0 and 15, the kernel's and the fallback request). Every other offset goes to BAR 0.
class IntelSklVgpuWells final : public driver::IRegisterSpace {
 public:
  static constexpr uint32_t kMaxWells = 4;
  struct Well {
    uint32_t request = 0, ack = 0;
  };
  // `wells` are the request/acknowledge pairs of the GT (IntelMemForcewake::registers_of); at most kMaxWells, the rest ignored.
  IntelSklVgpuWells(driver::IRegisterSpace& bar0, ArrayView<const Well> wells);
  IntelSklVgpuWells(const IntelSklVgpuWells&) = delete;
  IntelSklVgpuWells& operator=(const IntelSklVgpuWells&) = delete;

  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return bar0_.length(); }
  uint32_t well_count() const { return count_; }
  // Request writes kept here instead of reaching the device (for diagnostics).
  uint64_t absorbed_writes() const { return __atomic_load_n(&absorbed_, __ATOMIC_RELAXED); }

 private:
  driver::IRegisterSpace& bar0_;
  Well wells_[kMaxWells];
  uint32_t state_[kMaxWells] = {};   // the request bits 15:0 (atomic)
  uint32_t count_ = 0;
  uint64_t absorbed_ = 0;            // atomic
};

// The GTT window (8-byte entries, entry i maps GGTT address i x 4 KiB) restricted to the vGPU's ranges.
class IntelSklVgpuGtt final : public driver::IRegisterSpace {
 public:
  static constexpr uint64_t kEntryBytes = 8;
  static constexpr uint64_t kPage = 4096;
  IntelSklVgpuGtt(driver::IRegisterSpace& gtt, const IntelSklVgpuInfo& info) : gtt_(gtt), info_(info) {}
  IntelSklVgpuGtt(const IntelSklVgpuGtt&) = delete;
  IntelSklVgpuGtt& operator=(const IntelSklVgpuGtt&) = delete;

  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return gtt_.length(); }
  // Entry writes outside the ranges that were not sent to the host.
  uint64_t dropped_writes() const { return __atomic_load_n(&dropped_, __ATOMIC_RELAXED); }

 private:
  bool owned(uint64_t offset) const { return info_.owns((offset / kEntryBytes) * kPage, kPage); }
  driver::IRegisterSpace& gtt_;
  IntelSklVgpuInfo info_;
  uint64_t dropped_ = 0;   // atomic
};

class IntelSklVgpuChannel {
 public:
  explicit IntelSklVgpuChannel(driver::IRegisterSpace& bar0) : bar0_(bar0) {}
  IntelSklVgpuChannel(const IntelSklVgpuChannel&) = delete;
  IntelSklVgpuChannel& operator=(const IntelSklVgpuChannel&) = delete;

  // A 4-level PPGTT: the PML4's address into PDP0, then code 4 (create) or 5 (destroy). BadArgument for an address that is not page
  // aligned or above 39 bits (the GPU's reach, 1.3).
  [[nodiscard]] intel_mem::MemStatus notify_ppgtt4(bool create, uint64_t pml4);
  // A 3-level PPGTT: the four page-directory pointers into PDP0 to PDP3, then code 2 or 3. BadArgument as above for any of them.
  [[nodiscard]] intel_mem::MemStatus notify_ppgtt3(bool create, const uint64_t (&pdps)[pvinfo::kPdpCount]);
  // An execlist context: its descriptor (10.1) into 0x858/0x85C, then code 6 or 7. BadArgument for a descriptor without the valid bit.
  [[nodiscard]] intel_mem::MemStatus notify_execlist_context(bool create, uint64_t descriptor);
  // 0x804: 1 when the guest owns its display, 0 when it gives it back.
  void set_display_ready(bool ready);
  uint32_t notifications() const { return __atomic_load_n(&sent_, __ATOMIC_RELAXED); }

 private:
  void send_locked(VgpuNotify code);
  driver::IRegisterSpace& bar0_;
  kernel::Mutex mutex_;
  uint32_t sent_ = 0;   // atomic
};

}  // namespace hardware::intel_skl
