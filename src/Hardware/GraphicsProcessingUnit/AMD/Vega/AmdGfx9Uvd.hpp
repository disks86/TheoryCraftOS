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

// The UVD 7 decode engine of Vega 10 and Vega 12 (UVD 7.0, one instance) and Vega 20 (UVD 7.2, two instances), docs/Hardware/AMD/Vega.md
// 13.2 and 18 step 9, brought up on bare metal with the VideoCodecs unit's UVD 7 sequences (AmdVideoUvd7: VideoCodecs.md 7.4, 9.2,
// VideoCodecs.Sequences.md 3) over this GPU's register BAR, in the order of VideoCodecs.md 7.1:
//
//   1. the firmware is the PSP's (8.2, the `_uvd` image of AmdGfx9PspLoad: UVD for instance 0, UVD1 for instance 1): window 0 of each
//      instance is the TMR address the PSP answered for its ID. The image must allow 40 sessions (8.3: 1.80 or newer before Vega 20;
//      the Vega 20 split format always does), the session count the UVD 7 windows are laid out for;
//   2. the harvest fuse of each instance (UVD_PG0_CC_UVD_HARVESTING.UVD_DISABLE, bit 1, 13.2) is read; a fused-off instance gets
//      nothing (7.4: "skipping harvested ones");
//   3. per instance the VCPU buffer of 9.2 (heap, then stack and the 40 session areas; no firmware part with a PSP load) and its three
//      rings in GTT: decode (512 dwords, a power of two as UVD_RBC_RB_CNTL.RB_BUFSZ needs) and the two UVD-ENC rings (512 dwords each,
//      7.4: two encode rings per instance);
//   4. no SMU request: Vega 10/12/20 have no driver-side power gating (15.2: "none, except what the SMU does on its own"), and UVD 7 has
//      no clock-gating sequence in the document (VideoCodecs.md 15.1 covers the UVD of VI only; gap G-UVD7CG): the engine runs with
//      dynamic clock mode off, as Sequences 3 step 1 leaves it;
//   5. Sequences 3: DPG off and mc_resume on every used instance first, then the boot of each in turn (prepare / boot);
//   6. the ring tests of VideoCodecs.md 18.6 at 1 us x 100 ms on every used instance: decode (UVD_CONTEXT_ID seeded with 0xCAFEDEAD,
//      PACKET0 of its segment-1 MMIO dword with 0xDEADBEEF, UVD_RBC_RB_WPTR; the UVD 7 register list has no UVD_SCRATCH9, see the
//      status file), then each encode ring (END, UVD_RB_WPTR / UVD_RB_WPTR2, the read pointer moves). UVD 7 rings take their write
//      pointer in a register: no doorbells (VideoCodecs.md 4.2).
// A failure undoes what was done: every instance that was touched is stopped (Sequences 3 stop), the buffers given back. stop(true)
// (suspend, reset) keeps the buffers for the next start: they are GTT memory, whose content survives a suspend.
//
// Registers (4.2, AmdgpuCore.IpBlocks.md): instance 0 at the UVD bases 0x7800 / 0x7E00; instance 1 of Vega 20 at segment 1 = 0x9000
// with no segment 0 (every UVD 7 register lies in segment 1; Arcturus lists the same 0x9000 as its UVD[1] segment 1).
//
// Interrupts (VideoCodecs.md 4.3): IH client UVD (0x10) for instance 0 and UVD1 (0x0E) for instance 1; 124 decode, 119 + i encode ring
// i. route_uvd_interrupt() names the instance and ring of an entry.
//
// Not here: VCE 4.0 / 4.1 (the document gives no bare-metal VCE 4 start: gap G-VCE4START), the MMSCH start of a VF (AmdGfx9Mmsch; this
// driver binds bare-metal functions only), job submission and the codec device over these rings (G-VIDEOSUBMIT).
//
// Thread safety: start() and stop() run from the device's power path under its life-cycle serialisation; route_uvd_interrupt() is a
// pure function.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9VideoTypes.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvd7.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint32_t kUvdSegments = 2;
// 4.2: per instance, segment 0 and segment 1 (0: the segment has no base).
inline constexpr uint32_t kUvdBases[kUvdMaxInstances][kUvdSegments] = {{0x7800, 0x7E00}, {0, 0x9000}};
inline constexpr uint8_t kIhClientUvd = 0x10, kIhClientUvd1 = 0x0E;   // AmdgpuCore.Registers.md: SOC15_IH_CLIENTID_UVD / UVD1
inline constexpr uint32_t kUvdHarvestDword = 0xC7;                     // UVD_PG0_CC_UVD_HARVESTING, segment 1
inline constexpr uint32_t kUvdHarvestDisable = 1u << 1;               // UVD_DISABLE
inline constexpr uint32_t kUvd7MinSessions = amd_video::kUvd7Sessions;   // 40

// 13.2: whether a chip's video engine is UVD 7 (Vega 10, Vega 12, Vega 20), and its UVD version (7.0 or 7.2) and instance count.
bool uvd7_chip(Chip chip);
amd_video::IpVersion uvd7_version(Chip chip);
uint32_t uvd7_instance_count(Chip chip);

struct UvdRoute {
  uint8_t instance = 0;
  VideoRing ring = VideoRing::kDecode;
};
// VideoCodecs.md 4.3: the instance and ring an IH entry names on a UVD 7 chip, or empty (another client or chip, an instance the chip
// does not have, an unknown source).
[[nodiscard]] Optional<UvdRoute> route_uvd_interrupt(Chip chip, const amd_core::IvEntry& iv);

class AmdGfx9Uvd {
 public:
  AmdGfx9Uvd(driver::IRegisterSpace& registers, driver::ITimeSource& time, IAmdGfx9VideoPlatform& platform);
  ~AmdGfx9Uvd() { stop(false); }
  AmdGfx9Uvd(const AmdGfx9Uvd&) = delete;
  AmdGfx9Uvd& operator=(const AmdGfx9Uvd&) = delete;

  // Steps 1-6 above. kNone: every ring of every used instance passed its test.
  [[nodiscard]] VideoStep start(const VideoInputs& inputs, VideoReport& report);
  // Every running instance stopped (Sequences 3 stop). `keep_buffers` (suspend, a reset): the buffers stay. Safe when not started.
  void stop(bool keep_buffers);

  bool running() const { return running_; }
  bool buffers_held() const;
  // Bit i: instance i is fused off (valid after a start got past step 2).
  uint32_t harvest_mask() const { return harvest_mask_; }
  // Whether instance i was brought up by the last successful start, and its configuration.
  bool instance_used(uint32_t instance) const { return instance < kUvdMaxInstances && units_[instance].used; }
  const amd_video::AmdVideoUvd7Config& config(uint32_t instance) const { return units_[instance < kUvdMaxInstances ? instance : 0].config; }

 private:
  struct Unit {
    Unit(driver::IRegisterSpace& space, driver::ITimeSource& time, uint32_t instance)
        : regs(space, ArrayView<const uint32_t>(kUvdBases[instance], kUvdSegments)), engine(regs, time) {}
    Unit(const Unit&) = delete;
    Unit& operator=(const Unit&) = delete;
    amd_video::AmdVideoRegisters regs;
    amd_video::AmdVideoUvd7 engine;
    amd_video::AmdVideoUvd7Config config;
    GttBuffer vcpu, decode, encode[2];
    uint64_t vcpu_bytes = 0;
    uint32_t decode_wptr = 0, encode_wptr[2] = {};
    bool used = false;      // not harvested, part of this start
    bool touched = false;   // prepare() ran: the stop must run on it
  };

  [[nodiscard]] VideoStep fail(VideoStep step, VideoReport& report);
  [[nodiscard]] bool get(GttBuffer& buffer, uint64_t bytes);
  void release(GttBuffer& buffer);
  void release_unit(Unit& unit);
  [[nodiscard]] VideoStep read_harvest(uint32_t instances, VideoReport& report);
  [[nodiscard]] VideoStep start_units(const VideoInputs& inputs, const amd_video::UvdLayout& layout, VideoReport& report);
  [[nodiscard]] bool decode_ring_test(uint32_t instance);
  [[nodiscard]] bool encode_ring_test(uint32_t instance, uint32_t ring);
  [[nodiscard]] static bool write_ring(GttBuffer& ring, uint32_t* wptr, ArrayView<const uint32_t> words);
  void stop_units();

  driver::ITimeSource& time_;
  IAmdGfx9VideoPlatform& platform_;
  Unit units_[kUvdMaxInstances];
  uint32_t harvest_mask_ = 0;
  bool running_ = false;
};

}  // namespace hardware::amd_gfx9
