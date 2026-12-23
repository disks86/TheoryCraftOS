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

// The zero-bandwidth-clear tables of a Fermi GPU (docs/Hardware/Nvidia/NVC0Fermi.md sections 11.8, 9.7, 16 and 17): 16 clear colours and
// 16 clear depths, index 0 reserved ("no ZBC"), each held twice, by PGRAPH's data stream and by the L2. The table is the driver's copy:
// entries are added by the defaults at first init and by user space (FERMI_A ZBC_COLOR/ZBC_DEPTH), and the whole table is written to the
// hardware again after every PGRAPH reset or resume (7.6 step 16).
//
// Not synchronized: the device keeps it in a Synchronized<> and writes it under that lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"

namespace hardware::nv_fermi {

inline constexpr uint8_t kNvfZbcEntries = 16;   // index 0 is reserved

// The colour formats of the FERMI_A ZBC interface (11.8).
enum class NvFermiZbcColorFormat : uint8_t {
  Zero = 0x01,
  UnormOne = 0x02,
  Rf32Gf32Bf32Af32 = 0x04,
  R16G16B16A16 = 0x08,
  Rn16Gn16Bn16An16 = 0x0c,
  Rs16Gs16Bs16As16 = 0x10,
  Ru16Gu16Bu16Au16 = 0x14,
  Rf16Gf16Bf16Af16 = 0x16,
  A8R8G8B8 = 0x18,
  A8Rl8Gl8Bl8 = 0x1c,
  A2B10G10R10 = 0x20,
  Au2Bu10Gu10Ru10 = 0x24,
  A8B8G8R8 = 0x28,
  A8Bl8Gl8Rl8 = 0x2c,
  An8Bn8Gn8Rn8 = 0x30,
  As8Bs8Gs8Rs8 = 0x34,
  Au8Bu8Gu8Ru8 = 0x38,
  A2R10G10B10 = 0x3c,
  Bf10Gf11Rf11 = 0x40,
};
inline constexpr uint8_t kNvfZbcDepthFp32 = 0x01;   // the only depth format

// Whether `format` is one of the colour formats of 11.8.
bool nvf_zbc_color_format_valid(uint8_t format);

struct NvFermiZbcColor {
  uint8_t format = 0;          // 0: free
  uint32_t ds[4] = {};         // data-stream (PGRAPH) clear value
  uint32_t l2[4] = {};         // L2 clear value
};
struct NvFermiZbcDepth {
  uint8_t format = 0;          // 0: free
  uint32_t ds = 0;
  uint32_t l2 = 0;
};

class NvFermiZbc {
 public:
  // The defaults of 11.8: colours ZERO, UNORM_ONE, RF32 all 0.0 and RF32 all 1.0 at 1-4; depths 0.0 and 1.0 at 1-2.
  void set_defaults();
  // Adds a colour (or finds the same one): the index in `index` (1-15). BadArgument for a format outside 11.8, or for an entry with the
  // same format and data-stream value but another L2 value (the two halves of one clear must agree); NoSpace when all 15 are used.
  [[nodiscard]] NvFermiStatus add_color(uint8_t format, const uint32_t (&ds)[4], const uint32_t (&l2)[4], uint8_t* index);
  // The same for a depth (format 1, FP32).
  [[nodiscard]] NvFermiStatus add_depth(uint8_t format, uint32_t ds, uint32_t l2, uint8_t* index);

  const NvFermiZbcColor& color(uint8_t index) const { return colors_[index & 0xf]; }
  const NvFermiZbcDepth& depth(uint8_t index) const { return depths_[index & 0xf]; }

  // Writes every used entry to PGRAPH and the L2 (11.8), colours then depths, in index order.
  void write_all(driver::IRegisterSpace& bar0) const;
  static void write_color(driver::IRegisterSpace& bar0, uint8_t index, const NvFermiZbcColor& entry);
  static void write_depth(driver::IRegisterSpace& bar0, uint8_t index, const NvFermiZbcDepth& entry);

 private:
  NvFermiZbcColor colors_[kNvfZbcEntries];
  NvFermiZbcDepth depths_[kNvfZbcEntries];
};

}  // namespace hardware::nv_fermi
