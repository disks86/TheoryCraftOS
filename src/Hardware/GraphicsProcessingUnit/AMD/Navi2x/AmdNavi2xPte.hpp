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

// GFX10.3 page-table entries (docs/Hardware/AMD/Navi2x.md 9.1 and 9.2, after Navi1x.md 9.1 and 9.2): four levels of 512 64-bit entries
// (PDB2, PDB1, PDB0, PTB), 4 KiB pages, 48-bit physical addresses. GFX10.3 gives meaning to NOALLOC [58] (the MALL does not allocate
// lines for the page). Pure functions; each refuses (false) an address or field the entry cannot hold.
#pragma once
#include <stdint.h>

namespace hardware::amd_navi2x::pte {

inline constexpr uint64_t kValid = 1ull << 0;
inline constexpr uint64_t kSystem = 1ull << 1;
inline constexpr uint64_t kSnooped = 1ull << 2;
inline constexpr uint64_t kTmz = 1ull << 3;
inline constexpr uint64_t kExecutable = 1ull << 4;
inline constexpr uint64_t kReadable = 1ull << 5;
inline constexpr uint64_t kWriteable = 1ull << 6;
inline constexpr uint32_t kFragmentShift = 7;          // FRAG [11:7]
inline constexpr uint64_t kAddressMask = 0x0000FFFFFFFFF000ull;
inline constexpr uint32_t kMtypeShift = 48;            // MTYPE [50:48]
inline constexpr uint64_t kPrt = 1ull << 51;
inline constexpr uint64_t kPdePte = 1ull << 54;
inline constexpr uint64_t kLog = 1ull << 55;
inline constexpr uint64_t kTranslateFurther = 1ull << 56;
inline constexpr uint64_t kNoAlloc = 1ull << 58;
inline constexpr uint32_t kBfsShift = 59;              // BFS [63:59], directory entries
inline constexpr uint32_t kEntriesPerTable = 512;
inline constexpr uint32_t kLevels = 4;
inline constexpr uint32_t kTranslateFurtherBfs = 9;    // PDB1 entries with translate-further

enum class Mtype : uint8_t { kNc = 0, kWc = 1, kCc = 2, kUc = 3 };

// What a mapping asks for (the reference takes MTYPE and NOALLOC from the request, NC by default).
struct Mapping {
  bool system = false;       // system memory (not video memory)
  bool snooped = false;
  bool tmz = false;
  bool executable = false;
  bool readable = true;
  bool writeable = true;
  uint8_t fragment = 0;      // the mapping is contiguous over 2^fragment pages (0-31)
  Mtype mtype = Mtype::kNc;
  bool no_alloc = false;     // NOALLOC: buffers streamed once (scan-out, staging)
};

// A leaf (PTB entry, or with `huge` a PDB0 entry that maps 2 MiB itself: PDE_PTE). With `translate_further` a PDB0 leaf becomes a TF
// entry (PDE_PTE clear, TF set). False: `physical` is not 4 KiB aligned or above 48 bits, or the fragment is above 31.
[[nodiscard]] constexpr bool leaf(uint64_t physical, const Mapping& m, bool huge, bool translate_further, uint64_t* out) {
  if ((physical & ~kAddressMask) != 0 || m.fragment > 31) [[unlikely]] return false;
  uint64_t e = physical | kValid;
  e |= m.system ? kSystem : 0;
  e |= m.snooped ? kSnooped : 0;
  e |= m.tmz ? kTmz : 0;
  e |= m.executable ? kExecutable : 0;
  e |= m.readable ? kReadable : 0;
  e |= m.writeable ? kWriteable : 0;
  e |= uint64_t{m.fragment} << kFragmentShift;
  e |= uint64_t{static_cast<uint8_t>(m.mtype)} << kMtypeShift;
  e |= m.no_alloc ? kNoAlloc : 0;
  if (huge) e |= translate_further ? kTranslateFurther : kPdePte;
  *out = e;
  return true;
}

// A sparse (PRT) page: PRT | SNOOPED | LOG | SYSTEM without VALID.
constexpr uint64_t sparse() { return kPrt | kSnooped | kLog | kSystem; }

// A GART entry: MTYPE UC plus EXECUTABLE, READABLE, WRITEABLE, VALID (SYSTEM and SNOOPED for system memory).
[[nodiscard]] constexpr bool gart(uint64_t physical, bool system_memory, uint64_t* out) {
  Mapping m;
  m.system = system_memory;
  m.snooped = system_memory;
  m.executable = true;
  m.mtype = Mtype::kUc;
  return leaf(physical, m, false, false, out);
}

// A directory entry: the next table's address | VALID, with BFS for the level below (9 on PDB1 entries with translate-further). The
// table address must have bits 63:48 and 5:0 clear (9.2) and be 4 KiB aligned (tables are pages); BFS is 5 bits.
[[nodiscard]] constexpr bool directory(uint64_t table, uint32_t bfs, uint64_t* out) {
  if ((table & ~kAddressMask) != 0 || bfs > 31) [[unlikely]] return false;
  *out = table | kValid | uint64_t{bfs} << kBfsShift;
  return true;
}

// The table index of `va` at `level` (0 = PDB2 ... 3 = PTB) for 48-bit addresses.
constexpr uint32_t index(uint64_t va, uint32_t level) {
  return static_cast<uint32_t>((va >> (12 + 9 * (kLevels - 1 - level))) & (kEntriesPerTable - 1));
}

constexpr uint64_t entry_address(uint64_t entry) { return entry & kAddressMask; }
constexpr Mtype entry_mtype(uint64_t entry) { return static_cast<Mtype>((entry >> kMtypeShift) & 7u); }

}  // namespace hardware::amd_navi2x::pte
