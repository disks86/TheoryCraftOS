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

// The logical ring context image of docs/Hardware/Intel/Gen8Broadwell.md 10.5 for one Gen8 context.
//
// The layout (page 0 the per-process status page, page 1 the MI_LOAD_REGISTER_IMM register state of the RCS or the other engines'
// table) and the ring, page-table, CONTEXT_CONTROL and INDIRECT_CTX values are written by the memory-and-submission unit's
// IntelMemLogicalContext from its generated Gen8 tables; IntelGen8ContextImageTest checks them dword by dword against 10.5's own tables.
// This class adds what 10.5 asks beyond that:
//  - every slot of the "values to store" table rewritten in an image copied from the default (BB_STATE, BB_ADDR, SBB_*, CTX_TIMESTAMP,
//    BB_PER_CTX_PTR, R_PWR_CLK_STATE, the PDPs a 4-level context does not use), not only the ring and page-table slots;
//  - INDIRECT_CTX_OFFSET = 0x17 << 6 on the render engine whether or not a workaround batch is given;
//  - the render engine's slots in the hardware-saved part (MI_MODE, BB_OFFSET) at the fixed dwords of 10.5, or found by searching the
//    default image for the register address when it does not stand there; MI_MODE's saved value keeps its bits with bit 8 (STOP_RING)
//    cleared and bit 24 (its mask) set; BB_OFFSET's value 0.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

struct Gen8ContextParams {
  Gen8Engine engine = Gen8Engine::Rcs;
  uint64_t image_ggtt = 0;        // the context object (status page first), page aligned, below 4 GiB
  uint64_t ring_ggtt = 0;         // the ring, page aligned, below 4 GiB
  uint32_t ring_size = 0;         // 4 KiB to 2 MiB in 4 KiB steps
  uint64_t pml4 = 0;              // Broadwell: physical address of the PML4 page (PDP0)
  uint64_t page_directories[4] = {};   // Cherryview: the four page directories (PDP0 to PDP3)
  uint64_t wa_batch_ggtt = 0;     // render: the indirect-context workaround batch (10.7), 64-byte aligned; 0: none
  uint32_t wa_batch_bytes = 0;    // its length, a multiple of 64
  uint32_t power_clock_state = 0; // render: R_PWR_CLK_STATE (0, or a slice/subslice/EU request of 5.9)
  uint32_t timestamp = 0;         // CTX_TIMESTAMP: 0, or the saved run time when re-initialising
};

// Dword indices of 10.5 in the register-state page.
inline constexpr uint32_t kGen8MiModeRegDword = 0x58, kGen8BbOffsetRegDword = 0xc4, kGen8Gpr0RegDword = 0xd8;
inline constexpr uint32_t kGen8OaControlRegDword = 0x120, kGen8EuPerfCtl0RegDword = 0x2ce;

class IntelGen8ContextImage {
 public:
  IntelGen8ContextImage(const Gen8DeviceInfo& device, const intel_mem::IntelMemDevice& mem_device);
  IntelGen8ContextImage(const IntelGen8ContextImage&) = delete;
  IntelGen8ContextImage& operator=(const IntelGen8ContextImage&) = delete;

  // Bytes to allocate for a context of `engine` (status page, register state, the rest of the hardware image).
  [[nodiscard]] static MemStatus image_bytes(const intel_mem::IntelMemDevice& mem_device, Gen8Engine engine, uint32_t* bytes);
  // The memory-and-submission unit's setup of these parameters. BadArgument for an engine the device lacks or a page-table root the
  // platform does not use (Broadwell 4 levels: pml4; Cherryview 3 levels: four directories, page aligned).
  [[nodiscard]] MemStatus setup_of(const Gen8ContextParams& params, intel_mem::ContextSetup* out) const;

  // A context built from nothing (10.5 last paragraph): everything zeroed, the layout written, restore inhibit set.
  [[nodiscard]] MemStatus create(const Gen8ContextParams& params, ArrayView<uint32_t> image);
  // A context from the engine's default image (page 1 onwards, as IntelMemGoldenContext captured it): the copy, then every slot of 10.5
  // rewritten. BadArgument if the default image has the wrong size.
  [[nodiscard]] MemStatus create_from_default(const Gen8ContextParams& params, ArrayView<uint32_t> image, ConstByteView default_image);

  // Where the render engine's MI_MODE and BB_OFFSET values were found in the last default-based image (-1: not found / not render).
  int32_t mi_mode_slot() const { return mi_mode_slot_; }
  int32_t bb_offset_slot() const { return bb_offset_slot_; }
  // The value slot of register `address` (absolute MMIO) in a register-state page: the fixed register dword `fixed` if it holds the
  // address, otherwise the dword after the first occurrence of the address in the page; -1 if absent.
  static int32_t find_value_slot(ArrayView<const uint32_t> state, uint32_t address, uint32_t fixed);

  intel_mem::IntelMemLogicalContext& logical() { return logical_; }
  const intel_mem::IntelMemLogicalContext& logical() const { return logical_; }

 private:
  void write_common(const Gen8ContextParams& params);

  const Gen8DeviceInfo& device_;
  intel_mem::IntelMemLogicalContext logical_;
  int32_t mi_mode_slot_ = -1;
  int32_t bb_offset_slot_ = -1;
};

}  // namespace hardware::intel_gen8
