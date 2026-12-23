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

// The "dummy query" buffer of Svga.md 7.1 step 18: one page holding an SVGA3dQueryResult {totalSize = 12, state = PENDING, result32 = 0xFF}. It gives
// the device somewhere to write when a context with an outstanding query is destroyed: before that destroy the driver emits a wait of type occlusion
// against it (write_wait()). On guest-backed devices it is a one-page MOB (WAIT_FOR_GB_QUERY {cid, type, mobid, offset 0}); on devices with GMRs and
// no MOBs a one-page GMR (WAIT_FOR_QUERY {cid, type, SVGAGuestPtr {gmrId, 0}}).
//
// Not locked: created and released by the bring-up and shut-down path; write_wait() only reads.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaGmr.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaMobs.hpp"

namespace hardware::vmw_svga {

class VmwSvgaDummyQuery {
 public:
  static constexpr uint32_t kResultBytes = 12;    // sizeof(SVGA3dQueryResult)
  static constexpr uint32_t kPendingResult = 0xFF;

  VmwSvgaDummyQuery() = default;
  VmwSvgaDummyQuery(const VmwSvgaDummyQuery&) = delete;
  VmwSvgaDummyQuery& operator=(const VmwSvgaDummyQuery&) = delete;

  // A one-page MOB.
  [[nodiscard]] MobLifeStatus create(VmwSvgaMobs& mobs);
  // A one-page GMR over a page allocated here; `fences` orders its release.
  [[nodiscard]] GmrStatus create(VmwSvgaGmrs& gmrs, allocators::IAllocator& allocator, VmwSvgaFences& fences);
  bool valid() const { return mob_ != nullptr || gmr_valid_; }
  bool in_mob() const { return mob_ != nullptr; }
  uint32_t mob_id() const { return mob_ != nullptr ? mob_->id : 0; }
  uint32_t gmr_id() const { return gmr_; }
  // The result as the device left it (state, result32): for tests and diagnostics.
  ConstByteView result() const;

  // The wait of type occlusion for context `context_id` against the buffer (WAIT_FOR_GB_QUERY or WAIT_FOR_QUERY). False if none or no room.
  [[nodiscard]] bool write_wait(VmwSvgaCommandWriter& writer, uint32_t context_id) const;

  // Destroys it on the device and frees it after a fence (the MOB through its manager's retirement). False if the device did not confirm (a GMR's
  // page is then kept until this object goes).
  [[nodiscard]] bool release();

 private:
  VmwSvgaMobs* mobs_ = nullptr;
  VmwSvgaMob* mob_ = nullptr;
  VmwSvgaGmrs* gmrs_ = nullptr;
  VmwSvgaFences* fences_ = nullptr;
  driver::DmaBuffer page_;
  uint32_t gmr_ = 0;
  bool gmr_valid_ = false;
};

}  // namespace hardware::vmw_svga
