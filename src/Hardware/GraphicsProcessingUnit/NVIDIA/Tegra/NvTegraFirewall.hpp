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

// What stands between user command buffers and host1x (docs/Hardware/Nvidia/Tegra.md 10.7, 10.8, 11.1, 11.2): relocations, gather size limits, and
// the two software firewalls, which differ:
//
// - the host1x firewall (legacy SUBMIT): SETCLASS, INCR, NONINCR, MASK, IMM and EXTEND only; SETCLASS to the client's classes only; every data word
//   written to an address register must carry a relocation at exactly that word, with shift 0, the relocations consumed in order;
// - the Tegra DRM firewall (CHANNEL_SUBMIT): also SETPYLD, INCR_W and NONINCR_W (the wide forms need an earlier SETPYLD for their count); EXTEND,
//   GATHER, RESTART, SETSTRMID and SETAPPID refused; IMM to an address register refused; a word written to an address register must lie inside one
//   of the job's mappings.
//
// Both take the gather after it was copied out of user memory, so nothing can change it between the check and the fetch. Pure functions over views:
// a word count or a field that points past the end is an error, never a read past it.
//
//   NvTegraFirewallResult result = host1x_firewall(words, client, sites);
//   if (result.error != NvTegraFirewallError::None) return refuse(result.word);
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kMaxGatherWords = 16383;   // the GATHER count field is 14 bits (10.8)

enum class NvTegraFirewallError : uint8_t {
  None,
  BadOpcode,                  // an opcode the firewall does not allow
  BadClass,                   // SETCLASS to a class the client does not accept
  Truncated,                  // the command's data words run past the end of the gather
  AddressWithoutRelocation,   // host1x firewall: an address-register write with no relocation at that word
  RelocationNotAtAddress,     // host1x firewall: a relocation at a word that is not an address-register write (or out of order)
  RelocationShift,            // host1x firewall: a relocation with a shift other than 0 on an address register
  ImmediateAddress,           // IMM to an address register
  MissingPayload,             // INCR_W / NONINCR_W without an earlier SETPYLD
  AddressOutsideMapping,      // DRM firewall: an address-register value outside every mapping of the job
  RelocationOutside,          // a relocation patches a word outside the gather, or targets past its buffer
  NoGather,                   // a job without gather data
  GatherTooLarge,             // more than 16383 words in one gather
  GatherOverflow,             // the gathers' sizes do not add up to the data given (or the sum overflows)
};
const char* firewall_error_name(NvTegraFirewallError error);

struct NvTegraFirewallResult {
  NvTegraFirewallError error = NvTegraFirewallError::None;
  uint32_t word = 0;   // the word index at which it was found
  bool ok() const { return error == NvTegraFirewallError::None; }
};

// The engine a job is for, and the classes its command stream may select.
struct NvTegraClient {
  uint32_t engine_class = 0;
  ArrayView<const uint32_t> classes;   // the engine class first; gr2d accepts GR2D and GR2D_SB
};

// True if a data word written to `offset` in `class_id` is a memory address (11.1 gr2d, 11.2 gr3d, the host class word 0x2b of 5.3).
bool is_address_register(uint32_t class_id, uint32_t offset);

// A relocation site as the host1x firewall sees it: the gather word it patches and its shift.
struct NvTegraRelocationSite {
  uint32_t word = 0;
  uint32_t shift = 0;
};

// One relocation: patch gather word `word` with (address | bit 39 when sector_layout) >> shift (10.8). `address` is the buffer's IOVA plus the
// target offset, which the caller has checked lies inside the buffer (target_inside).
struct NvTegraRelocation {
  uint32_t word = 0;
  uint32_t shift = 0;
  uint64_t address = 0;
  bool sector_layout = false;
};

// A buffer the job maps: [iova, iova + bytes).
struct NvTegraMapping {
  uint64_t iova = 0;
  uint64_t bytes = 0;
};

// Applies every relocation; RelocationOutside (and nothing patched) if one points outside the gather or has a shift of 64 or more.
[[nodiscard]] NvTegraFirewallResult apply_relocations(ArrayView<uint32_t> words, ArrayView<const NvTegraRelocation> relocations);
// The address of a relocation target, or false when the offset does not lie inside the buffer (or the sum wraps).
[[nodiscard]] bool relocation_target(const NvTegraMapping& buffer, uint64_t target_offset, uint64_t* address);

// The gathers' sizes (10.8): at least one, none above 16383 words, together exactly `data_words` without overflow.
[[nodiscard]] NvTegraFirewallResult check_gather_sizes(ArrayView<const uint32_t> gather_words, uint64_t data_words);

// The host1x firewall over one gather; `sites` sorted by word.
[[nodiscard]] NvTegraFirewallResult host1x_firewall(ArrayView<const uint32_t> words, const NvTegraClient& client, ArrayView<const NvTegraRelocationSite> sites);
// The Tegra DRM firewall over one gather (after its relocations were applied). `class_state`, when given, is the class selected when the gather starts
// (the client's class for the job's first gather) and gets the class it leaves selected: a job's gathers are checked as one stream.
[[nodiscard]] NvTegraFirewallResult drm_firewall(ArrayView<const uint32_t> words, const NvTegraClient& client, ArrayView<const NvTegraMapping> mappings,
                                                 uint32_t* class_state = nullptr);

}  // namespace hardware::nv_tegra
