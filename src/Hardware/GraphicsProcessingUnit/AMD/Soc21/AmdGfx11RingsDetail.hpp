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

#pragma once

// Shared by AmdGfx11Rings.cpp and AmdGfx11Mes.cpp, which implement one class: the packet helpers, the write-back slots and the waits.
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Rings.hpp"

namespace hardware {

namespace gfx11 {
// PM4 type-3 packets (nvd.h).
constexpr uint32_t packet3(uint32_t op, uint32_t count) { return 3u << 30 | (op & 0xFF) << 8 | (count & 0x3FFF) << 16; }
constexpr uint32_t kNop = 0x10, kClearState = 0x12, kContextControl = 0x28, kPreambleCntl = 0x4A, kSetContextReg = 0x69, kSetUconfigReg = 0x79;
constexpr uint32_t kPreambleBeginClearState = 2u << 28, kPreambleEndClearState = 3u << 28;
constexpr uint32_t kSetContextRegStart = 0xa000, kSetUconfigRegStart = 0xc000;
constexpr uint32_t kGfxNop = packet3(kNop, 0x3FFF);   // the one-dword NOP the gfx ring pads with
constexpr uint32_t kGfxAlignMask = 0xff, kSdmaAlignMask = 0xf;
constexpr uint32_t kMaxHwContexts = 8;
// SDMA 6 packets (sdma_v6_0_0_pkt_open.h).
constexpr uint32_t kSdmaOpNop = 0, kSdmaOpWrite = 2, kSdmaSubopWriteLinear = 0;
// SDMA_UTCL1_PAGE policies (sdma_common.h): reads CACHE_READ_POLICY_L2__NOA, writes CACHE_WRITE_POLICY_L2__BYPASS, and LLC_NOALLOC.
constexpr uint32_t kSdmaReadPolicy = 2, kSdmaWritePolicy = 3, kSdmaLlcNoalloc = 1u << 24;
// amdgpu's usec_timeout (AMDGPU_MAX_USEC_TIMEOUT): the ring tests and the CP_STAT wait.
constexpr uint64_t kTimeoutUs = 100000;
// The write-back block's slots (bytes): 64-bit pointers, then the SDMA test's target.
constexpr uint64_t kGfxRptrSlot = 0, kGfxWptrSlot = 8, kSdmaRptrSlot = 16, kSdmaWptrSlot = 24, kSdmaTestSlot = 32, kGfx1RptrSlot = 40, kGfx1WptrSlot = 48,
                   kKiqRptrSlot = 56, kKiqWptrSlot = 64, kComputeRptrSlot = 72, kComputeWptrSlot = 80, kIbTestSlot = 88, kFenceSlot = 96;
// WRITE_DATA's control word for the KIQ (gfx_v11_0_ring_emit_wreg): a register, no address increment.
constexpr uint32_t kKiqWriteDataControl = 1u << 16;
// MAP_QUEUES' engine selection for gfx (gfx11_kiq_map_queues: ME 0, engine 4).
constexpr uint32_t kGfxEngineSel = 4;
constexpr uint32_t kMecMe1Halt = 1u << 30, kMecMe2Halt = 1u << 28;   // CP_MEC_CNTL

constexpr uint32_t set_field(uint32_t value, uint32_t mask, uint32_t shift, uint32_t field) { return (value & ~mask) | ((field << shift) & mask); }
constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t log2_of(uint32_t power_of_two) { return static_cast<uint32_t>(__builtin_ctz(power_of_two)); }
}  // namespace gfx11

template <typename F>
inline bool AmdGfx11Rings::poll(uint64_t us, F done) {
  const uint64_t start = now();
  for (uint64_t polls = 0;; ++polls) {
    if (done()) return true;
    const uint64_t spent = clock_ ? now() - start : polls;
    if (spent >= us) return false;
  }
}

template <typename F>
inline AmdGfx11Rings::Status::Kick AmdGfx11Rings::settle(Ring& ring, F done) {
  // The way that worked before was used by commit; when it does not work this time (on the Framework Desktop the KIQ once missed a doorbell
  // after taking two), the others are tried too, and the one that works becomes the ring's way.
  const Status::Kick used = ring.way != Status::Kick::None ? ring.way
                            : doorbells_.valid()           ? Status::Kick::Doorbell
                            : ring.me                      ? Status::Kick::Poll
                                                           : Status::Kick::Register;
  if (poll(gfx11::kTimeoutUs, done)) {
    ring.way = used;
    return used;
  }
  // The ways in amdgpu's order of preference: the doorbell, then (the MEC only) write-pointer polling, then the register.
  constexpr Status::Kick kWays[] = {Status::Kick::Doorbell, Status::Kick::Poll, Status::Kick::Register};
  for (Status::Kick way : kWays) {
    if (way == used || (way == Status::Kick::Doorbell && !doorbells_.valid()) || (way == Status::Kick::Poll && ring.me == 0)) continue;
    kick(ring, way);
    if (poll(gfx11::kTimeoutUs, done)) {
      ring.way = way;
      return way;
    }
  }
  return Status::Kick::None;
}

}  // namespace hardware
