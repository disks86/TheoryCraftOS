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

// The Tegra K1/X1/X2 GPU's gr "netlist" files (docs/Hardware/Nvidia/Tegra.md 8.1, 8.5): the register and bundle lists NVIDIA ships beside the
// context-switch firmware, read by GR init (11.4).
//
//   sw_nonctx.bin       av list   {u32 addr, u32 data}             registers written once at GR init
//   sw_ctx.bin          aiv list  {u32 addr, u32 index, u32 data}  registers written while the golden context is built
//   sw_bundle_init.bin  av list                                     bundles sent through the bundle port
//   sw_method_init.bin  method av {u32 addr, u32 data}             class = addr & 0xffff, method byte offset = (addr & 0xffff0000) >> 14,
//                                                                   at most 16 distinct classes
//   fecs_inst/fecs_data/gpccs_inst/gpccs_data.bin                   raw falcon code and data
//
// GK20A keeps the files in nvidia/gk20a/, GM20B and GP10B in nvidia/<chip>/gr/. The lists are parsed in place: a list is a view of its file plus
// the entry count, and an entry is decoded when it is read, so a list holds no copy and every read is bounds-checked.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuClock.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kGrAvBytes = 8;
inline constexpr uint32_t kGrAivBytes = 12;
inline constexpr uint32_t kGrMethodClassesMax = 16;     // 8.5: at most 16 distinct classes in sw_method_init
inline constexpr uint32_t kGrRegisterLimit = 0x1000000; // a register list entry must address BAR0 (16 MiB)
inline constexpr uint32_t kGrMethodIndexLimit = 0x1000; // the method-default port holds the method index in bits 27:16 (MaxwellPascal.md 11.1)
inline constexpr uint64_t kGrNetlistFileMax = 1u << 22; // no netlist list is near 4 MiB; a larger file is refused before it is walked

struct NvTegraGrAv {
  uint32_t address = 0, data = 0;
};
struct NvTegraGrAiv {
  uint32_t address = 0, index = 0, data = 0;
};
struct NvTegraGrMethod {
  uint32_t class_id = 0;   // bits 15:0
  uint32_t method = 0;     // byte offset ((addr & 0xffff0000) >> 14)
  uint32_t data = 0;
};

enum class NvTegraGrListKind : uint8_t {
  Registers,   // av: every address a 4-byte aligned BAR0 offset
  Bundles,     // av: any bundle address
  Context,     // aiv: every address a 4-byte aligned BAR0 offset
  Methods,     // method av: classes and method indices checked
};

// One parsed list. Empty lists are valid (count 0).
class NvTegraGrList {
 public:
  NvTegraGrList() = default;
  // 0, or -EINVAL for a size that is not a whole number of entries, a file above kGrNetlistFileMax, or an entry that breaks its kind's rule
  // (a register outside BAR0 or not aligned; a method with class 0, a method index past 12 bits, or a 17th class).
  [[nodiscard]] int parse(NvTegraGrListKind kind, ConstByteView file);

  NvTegraGrListKind kind() const { return kind_; }
  uint32_t count() const { return count_; }
  // The entries; `i` must be below count() (checked: a bad index reads the zero entry).
  NvTegraGrAv av(uint32_t i) const;
  NvTegraGrAiv aiv(uint32_t i) const;
  NvTegraGrMethod method(uint32_t i) const;
  // The distinct classes of a method list, in first-seen order.
  uint32_t class_count() const { return class_count_; }
  uint32_t class_at(uint32_t i) const { return i < class_count_ ? classes_[i] : 0; }

 private:
  uint32_t word(uint64_t offset) const;
  NvTegraGrListKind kind_ = NvTegraGrListKind::Registers;
  ConstByteView bytes_;
  uint32_t count_ = 0;
  uint32_t entry_bytes_ = kGrAvBytes;
  uint32_t classes_[kGrMethodClassesMax] = {};
  uint32_t class_count_ = 0;
};

// The files of one chip, owned. Which falcon images there are depends on the boot: GK20A loads all four by PIO; GM20B with secure boot has the ACR
// load FECS (fecs_inst/fecs_data are inside the WPR image) and loads GPCCS by PIO; GP10B has the ACR load both.
enum class NvTegraGrFile : uint8_t { SwNonctx, SwCtx, SwBundleInit, SwMethodInit, FecsInst, FecsData, GpccsInst, GpccsData, Count };
inline constexpr uint32_t kGrFileCount = static_cast<uint32_t>(NvTegraGrFile::Count);

// "nvidia/gk20a/sw_ctx.bin", "nvidia/gm20b/gr/fecs_inst.bin". False for a chip without these files (GV11B on: one NETx image, G8).
[[nodiscard]] bool nv_tegra_gr_file_name(NvTegraGpuChip chip, NvTegraGrFile file, FixedString<64>* out);

class NvTegraGrNetlist {
 public:
  explicit NvTegraGrNetlist(allocators::IAllocator& allocator)
      : files_{ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator),
               ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator), ByteBuffer(allocator)} {}
  NvTegraGrNetlist(const NvTegraGrNetlist&) = delete;
  NvTegraGrNetlist& operator=(const NvTegraGrNetlist&) = delete;

  // Reads the four lists, and the falcon images `with_falcons` names (a mask of 1 << NvTegraGrFile), and parses the lists. -ENOENT: a file is
  // missing (missing() names it); -EINVAL: a list breaks its rule (missing() names it too); -ENODEV: not a GK20A, GM20B or GP10B. On failure
  // nothing stays loaded.
  [[nodiscard]] int load(driver::IFirmwareSource& source, NvTegraGpuChip chip, uint32_t with_falcons);
  // The same from files already in memory (index = NvTegraGrFile; an empty view for a falcon image that is not wanted). Copies them.
  [[nodiscard]] int load_from(ArrayView<const ConstByteView> files, uint32_t with_falcons);
  void clear();
  bool loaded() const { return loaded_; }

  const NvTegraGrList& nonctx() const { return lists_[0]; }
  const NvTegraGrList& ctx() const { return lists_[1]; }
  const NvTegraGrList& bundles() const { return lists_[2]; }
  const NvTegraGrList& methods() const { return lists_[3]; }
  // A falcon image; empty when it was not loaded.
  ConstByteView image(NvTegraGrFile file) const;
  // The file a failed load stopped at.
  NvTegraGrFile missing() const { return missing_; }

  static constexpr uint32_t falcon_bit(NvTegraGrFile file) { return 1u << static_cast<uint32_t>(file); }
  static constexpr uint32_t kAllFalcons = (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7);
  static constexpr uint32_t kGpccsOnly = (1u << 6) | (1u << 7);

 private:
  [[nodiscard]] int parse_lists();
  ByteBuffer files_[kGrFileCount];
  NvTegraGrList lists_[4];
  bool loaded_ = false;
  NvTegraGrFile missing_ = NvTegraGrFile::SwNonctx;
};

}  // namespace hardware::nv_tegra
