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

// GuC-to-GuC channels between the GTs of one device (docs/Hardware/Intel/GuCHuC.md 8.7): the slot arithmetic, the memory layout (a 4 KiB
// area of 64-byte descriptors, then one 4 KiB ring per slot), REGISTER_G2G/DEREGISTER_G2G for both slots towards every other GuC, and the
// test-only TEST_G2G_SEND/TEST_G2G_RECV exchange xe's self-test uses. No current driver turns G2G on in normal operation; this exists so the
// layout can be checked on hardware (GuCHuC.md 19, "Needs a hardware test").
//
// Not synchronized: set up by the thread that brings the GTs up; the CT channel serialises the messages.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

// One GuC of the device: its tile and its GT on that tile (0 primary, 1 media).
struct UcG2gGt {
  uint8_t tile = 0, dev = 0;
};
constexpr bool operator==(UcG2gGt a, UcG2gGt b) { return a.tile == b.tile && a.dev == b.dev; }

inline constexpr uint32_t kG2gTypeIn = 0, kG2gTypeOut = 1;
inline constexpr uint32_t kG2gDescriptorBytes = 64;
inline constexpr uint32_t kG2gDescriptorAreaBytes = 4096;
inline constexpr uint32_t kG2gRingBytes = 4096;
inline constexpr uint32_t kG2gMaxGts = 8;   // n(n-1) descriptors of 64 bytes must fit the 4 KiB area

struct UcG2gTopology {
  uint32_t gt_count = 1;     // GuCs in the device (n)
  uint32_t tile_count = 1;
  bool fold_dev() const { return gt_count > tile_count; }
};

// Channels and slots for n GuCs: n(n-1)/2 channels, two slots each.
constexpr uint32_t uc_g2g_slot_count(uint32_t gt_count) { return gt_count < 2 ? 0 : gt_count * (gt_count - 1); }
constexpr uint64_t uc_g2g_bytes(uint32_t gt_count) { return kG2gDescriptorAreaBytes + uint64_t{uc_g2g_slot_count(gt_count)} * kG2gRingBytes; }
// The slot of the channel from `near` to `far` for `type` (8.7 steps 1 to 3). False when there is none: the same GuC, an id outside the
// topology, or a type other than 0/1.
[[nodiscard]] bool uc_g2g_slot(UcG2gGt near, UcG2gGt far, uint32_t type, const UcG2gTopology& topology, uint32_t* slot);
// The first parameter of REGISTER_G2G / DEREGISTER_G2G: bit 16 device, 15:12 tile, 11:8 type, 7:0 size / 4096 - 1 (registration only).
constexpr uint32_t uc_g2g_register_param(UcG2gGt far, uint32_t type, uint32_t ring_bytes) {
  return (uint32_t{far.dev} & 1) << 16 | (uint32_t{far.tile} & 0xF) << 12 | (type & 0xF) << 8 | ((ring_bytes / 4096 - 1) & 0xFF);
}
constexpr uint32_t uc_g2g_deregister_param(UcG2gGt far, uint32_t type) {
  return (uint32_t{far.dev} & 1) << 16 | (uint32_t{far.tile} & 0xF) << 12 | (type & 0xF) << 8;
}

enum class UcG2gStatus : uint8_t { Ok, BadTopology, OutOfMemory, NoMemory, Transport, AlreadyRegistered };

struct UcG2gTestMessage {
  UcG2gGt sender;
  ArrayView<const uint32_t> payload;
};
// TEST_G2G_RECV's payload: sender tile, sender device, payload length in dwords, payload. False when the length runs past the message.
[[nodiscard]] bool uc_g2g_decode_test_recv(ArrayView<const uint32_t> event_payload, UcG2gTestMessage* out);

class UcG2g {
 public:
  UcG2g(UcCtChannel& ct, IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top, UcG2gGt self, const UcG2gTopology& topology)
      : ct_(ct), ggtt_(ggtt), floor_(ggtt_floor), top_(ggtt_top), self_(self), topology_(topology) {}

  // This GuC's own allocation (xe's default placement), zeroed.
  [[nodiscard]] UcG2gStatus allocate();
  // A buffer shared by every GuC of the device (the self-test's other two placements): `cpu` maps `ggtt`, at least uc_g2g_bytes() long.
  [[nodiscard]] UcG2gStatus use_shared(ByteView cpu, uint64_t ggtt);
  uint64_t base() const { return base_; }
  uint64_t descriptor_ggtt(uint32_t slot) const { return base_ + uint64_t{slot} * kG2gDescriptorBytes; }
  uint64_t ring_ggtt(uint32_t slot) const { return base_ + kG2gDescriptorAreaBytes + uint64_t{slot} * kG2gRingBytes; }

  // Zeroes the descriptors and registers both slots (in and out) towards every GuC in `gts` other than this one (each named once).
  // AlreadyRegistered until deregister_all() ran.
  [[nodiscard]] UcG2gStatus register_all(ArrayView<const UcG2gGt> gts);
  // DEREGISTER_G2G for every slot registered.
  [[nodiscard]] UcG2gStatus deregister_all();
  uint32_t registered() const { return registered_count_; }

  // TEST_G2G_SEND (blocking) to `far` with an opaque payload.
  [[nodiscard]] UcCtStatus test_send(UcG2gGt far, ArrayView<const uint32_t> payload);

 private:
  UcCtChannel& ct_;
  IUcGgtt& ggtt_;
  const uint64_t floor_, top_;
  const UcG2gGt self_;
  const UcG2gTopology topology_;
  UcGgttAllocation memory_;
  ByteView cpu_;
  uint64_t base_ = 0;
  struct Registered {
    UcG2gGt far;
    uint32_t type = 0;
  };
  Registered registered_[2 * kG2gMaxGts];
  uint32_t registered_count_ = 0;
};

}  // namespace hardware::intel_uc
