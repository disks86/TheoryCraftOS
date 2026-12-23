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

// The device-specific memory facts of docs/Hardware/Intel/Gen4Gen5.md section 9 (and 7.2) that the MemoryAndSubmission library does not
// carry for these chips:
//
//  - GTT cache types (9.1): snooped ("system cached", type 3) entries exist on G4X and Ironlake only; the 965G/965GM take type 0.
//  - Stolen memory (7.2): the range from BSM and GMCH_CTRL as the firmware left it (to find its own mappings before the GTT is filled),
//    the Ironlake reserved hole of ELK_STOLEN_RESERVED (5.6; the library reads that register on G4X only), and the firmware's GTT
//    mappings into stolen memory (its framebuffer), kept when every other entry goes to scratch.
//  - Bit-6 swizzle (9.4): the detection with the 16-bit DRB reads of section 6, the Ironlake DISP_ARB_CTL tile-surface swizzle bit, the
//    XOR a CPU access to a tiled page's bytes must apply, and whether the pages of tiled objects must stay pinned.
//  - The GTT enable on resume (7.6 step 1) with the PGTBL_CTL value kept by 7.2 step 1.
//  - The state buffer of 9.5: dynamic state at increasing offsets with the documented alignment of each kind.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgttEntry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen4 {

using intel_mem::MemStatus;

// --- 9.1 GTT cache types

// Snooped entries let the GPU read cacheable pages coherently: G4X and Ironlake only.
inline bool supports_snooped_gtt(Group group) { return !is_gen4(group); }
// The library's cache level for a page: Cached (type 3, snooped) when `snooped` is asked for and the chip has it, else Uncached (type 0,
// "default"). `*granted` (may be null): whether snooping was granted.
intel_mem::CacheLevel gtt_cache_level(Group group, bool snooped, bool* granted = nullptr);

// --- 7.2 and 5.6 stolen memory

struct StolenRange {
  uint64_t base = 0;
  uint64_t bytes = 0;
  uint64_t end() const { return base + bytes; }
  bool contains(uint64_t address) const { return address >= base && address - base < bytes; }
};
// The stolen memory the firmware left: BSM (device config 0x5C) bits 31:20 and the GMCH_CTRL (bridge config 0x52) size field. Reads only.
// Dead if a register reads all-ones, Invalid for a size code the table of section 4 does not list.
[[nodiscard]] MemStatus firmware_stolen_range(const intel_mem::IntelMemDevice& device, driver::IRegisterSpace& bridge,
                                              driver::IRegisterSpace& device_config, StolenRange* out);

// 5.6: the hole a CTG/ELK_STOLEN_RESERVED value describes. False (no hole) unless bit 0 is set and the "address 2" field (bits 15:4) is
// nonzero; otherwise the hole starts at (value & 0xFFF0) << 16.
[[nodiscard]] bool decode_stolen_reserved(uint32_t value, uint64_t* hole_base);
// Ironlake: reads ELK_STOLEN_RESERVED (0x10048) and takes the hole out of `layout` (the library reads it on G4X only). A hole outside
// stolen memory makes stolen memory unusable (it could be firmware memory). Ok without a change on the other chips, or when the register
// reads as disabled (the document expects that on Ironlake). Dead if the register reads all-ones.
[[nodiscard]] MemStatus apply_ironlake_stolen_hole(IntelGen4Mmio& mmio, Group group, intel_mem::StolenLayout* layout);

// The address a 32-bit GTT entry of these chips points at (7.2): bits 31:12, and bits 7:4 as address bits 35:32.
constexpr uint64_t gtt_entry_address(uint32_t entry) { return (uint64_t{entry & 0xF0u} << 28) | (entry & 0xFFFFF000u); }

// The firmware's own mappings (7.2: stolen memory "is not mapped in the GTT by default except where the firmware mapped it"): the span
// from the first to the last valid entry among the first `entries` that points into `stolen`, as a GGTT range. `*bytes` 0: none.
void find_firmware_mappings(driver::IRegisterSpace& gtt, uint64_t entries, const StolenRange& stolen, uint64_t* start, uint64_t* bytes);

// --- 9.4 bit-6 swizzle

using intel_mem::Swizzle;
using intel_mem::SwizzleModes;
inline constexpr uint32_t kDispArbCtl = 0x45000;
// DISP_ARB_CTL bit 13, display reads tiled surfaces swizzled. Taken from Gen6SandyBridge.md (0x45000 bit 13) and
// DisplaySkylakeAndLater.Registers.md (DISP_TILE_SURFACE_SWIZZLING [13]): the register came with Ironlake's display, and this document
// and DisplayLegacy.md do not give the bit (status file, open gaps).
inline constexpr uint32_t kDispTileSurfaceSwizzling = 1u << 13;

// The table of 9.4 for the group: Ironlake X 9,10 / Y 9 always; desktop 965 and G45 groups by C0DRB3 == C1DRB3 (16-bit reads), else
// unknown; mobile by DCC (all-ones: unknown), and unknown whenever DCC2 bit 20 is clear. Dead if a DRB register reads all-ones.
[[nodiscard]] MemStatus detect_swizzle(IntelGen4Mmio& mmio, Group group, bool mobile, SwizzleModes* out);
// Ironlake: sets the tile-surface swizzle bit of DISP_ARB_CTL (9.4: at init and after every reset or resume; quirk 42). The other chips
// have no such register to program (9.4), so nothing is written there. Dead if DISP_ARB_CTL reads all-ones.
[[nodiscard]] MemStatus program_swizzle_bit(IntelGen4Mmio& mmio, Group group);
// The byte offset the GPU's view gives `offset` of a tiled surface's page whose physical address is `physical` (bit 6 XOR the listed
// bits; bit 17 is a physical-address bit). None and Unknown leave the offset as it is.
uint64_t swizzle_offset(Swizzle swizzle, uint64_t offset, uint64_t physical);
// 9.4: with an unknown or a bit-17 swizzle the pages of tiled objects must stay where they are (never swapped out and back).
bool swizzle_needs_pinning(const SwizzleModes& modes);

// --- 7.2 step 1 and 7.6 step 1: PGTBL_CTL

// The value 7.2 keeps for resume: bit 0 forced to 1 on 965G/965GM, 0 elsewhere.
uint32_t kept_pgtbl_ctl(Group group, uint32_t pgtbl_ctl);
// 7.6 step 1: GFX_FLSH_CNTL = 0, PGTBL_CTL = kept, (965G/965GM: bit 0 must read back 1, else Invalid), GFX_FLSH_CNTL = 0.
[[nodiscard]] MemStatus resume_gtt_enable(IntelGen4Mmio& mmio, Group group, uint32_t kept);

// --- 9.5 driver-side buffers

enum class StateKind : uint8_t { UnitState, ColorCalcState, SurfaceState, BindingTable, SamplerState, BorderColor, ConstantBuffer, Viewport };
// 9.5: unit states 32, COLOR_CALC_STATE 64, surface states 32, binding tables 32, sampler states 32, border colour 32, constant buffer
// 64, viewport structures 32 bytes.
uint32_t state_alignment(StateKind kind);
inline constexpr uint32_t kCommandBufferStart = 20 * 1024, kCommandBufferMax = 256 * 1024;
inline constexpr uint32_t kStateBufferStart = 16 * 1024, kStateBufferMax = 64 * 1024;

// One batch's state buffer (9.5): dynamic state written at increasing offsets, each at its kind's alignment. Not synchronized (one batch
// is built by one thread).
class IntelGen4StateBuffer {
 public:
  // `memory` is the CPU view, `gpu_base` its GGTT address (64-byte aligned; offsets are relative to it, as STATE_BASE_ADDRESS takes them).
  [[nodiscard]] MemStatus init(ArrayView<uint8_t> memory, uint64_t gpu_base);
  // Room for `bytes` of `kind` at its alignment, zeroed. NoSpace when the buffer is full (the caller grows it up to kStateBufferMax or
  // starts a new batch), BadArgument for 0 bytes or before init.
  [[nodiscard]] MemStatus allocate(StateKind kind, uint32_t bytes, uint32_t* offset, ArrayView<uint8_t>* view);
  void reset() { used_ = 0; }
  uint32_t used() const { return used_; }
  uint64_t gpu_base() const { return gpu_base_; }

 private:
  ArrayView<uint8_t> memory_;
  uint64_t gpu_base_ = 0;
  uint32_t used_ = 0;
};

}  // namespace hardware::intel_gen4
