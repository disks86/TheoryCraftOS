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

// Interrupt delivery of the Turing-and-later family (docs/Hardware/Nvidia/TuringAndLater.md sections 5.1, 5.2, 5.5, 7.3 and 14.1):
//
//   - the vector tree of the virtual function region (BAR0 0xb81000): vector v is bit v % 32 of leaf v / 32, eight leaves, the top
//     register's bit n for leaves 2n and 2n + 1, disarm and re-arm of the whole tree, and the handler outline of 14.1 (disarm, walk the
//     top and the leaves, let each vector's handler clear its source, clear the leaf bit, re-arm);
//   - the PMC tree that Turing uses without GSP-RM (0x000100 stall, 0x000104 non-stall, enable set 0x000160 + 4 leaf, clear 0x000180 +
//     4 leaf) with its unit bits;
//   - the vectors that are discovered rather than fixed: the graphics engine's (0x400154, 0x400160), the fault unit's (0x100ee0,
//     0x100ee4 + 4i) and the fixed GA100+ leaf 4 bits of the units that used PMC bits before.
//
// Everything here only reads and writes registers, so the service functions may run in the fast interrupt routine. The handlers it calls
// must obey the same rule (registers and atomics only); the work they find goes to the driver's deferred thread.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

// ---- 5.2, 14.1: the vector tree ----

inline constexpr uint32_t kNvTuringVfn = 0xb80000;
inline constexpr uint32_t kNvTuringIntrLeaf = kNvTuringVfn + 0x1000;        // + 4 leaf: pending, write 1 to clear
inline constexpr uint32_t kNvTuringIntrLeafEnSet = kNvTuringVfn + 0x1200;   // + 4 leaf
inline constexpr uint32_t kNvTuringIntrLeafEnClr = kNvTuringVfn + 0x1400;   // + 4 leaf
inline constexpr uint32_t kNvTuringIntrTop = kNvTuringVfn + 0x1600;
inline constexpr uint32_t kNvTuringIntrTopEnSet = kNvTuringVfn + 0x1608;
inline constexpr uint32_t kNvTuringIntrTopEnClr = kNvTuringVfn + 0x1610;
inline constexpr uint32_t kNvTuringIntrTopAll = 0xf;                        // the four top bits of eight leaves
inline constexpr uint32_t kNvTuringIntrLeaves = 8;
inline constexpr uint32_t kNvTuringIntrVectors = kNvTuringIntrLeaves * 32;  // vectors 0 to 255

// Enables or disables one vector (its bit in the leaf's enable set / clear register). False for a vector above 255.
[[nodiscard]] bool nv_turing_vector_enable(driver::IRegisterSpace& bar0, uint32_t vector, bool enable);
// Clears one vector's pending bit (write 1 to the leaf). False for a vector above 255.
[[nodiscard]] bool nv_turing_vector_clear(driver::IRegisterSpace& bar0, uint32_t vector);
// Whether the vector's leaf bit is pending (one read). False for a vector above 255.
[[nodiscard]] bool nv_turing_vector_pending(driver::IRegisterSpace& bar0, uint32_t vector);
// The whole tree: 0xf to 0xb81610 (disarm) or 0xb81608 (re-arm).
void nv_turing_vector_tree_arm(driver::IRegisterSpace& bar0, bool arm);

// What the service routine calls for each pending vector. `handle` clears the vector's source (the unit's own status register) and
// answers whether it knew the vector; the service routine then clears the leaf bit. A vector nobody knows is disabled, so that it cannot
// keep the line asserted.
class INvTuringVectorHandler {
 public:
  virtual bool handle(uint32_t vector) = 0;

 protected:
  constexpr INvTuringVectorHandler() = default;
  ~INvTuringVectorHandler() = default;
};

struct NvTuringVectorReport {
  bool device_gone = false;   // the top register read all-ones: nothing was touched beyond the disarm
  uint32_t handled = 0;       // vectors whose handler answered true
  uint32_t unknown = 0;       // vectors disabled because no handler knew them
  uint32_t first_unknown = 0; // the lowest such vector, for the log
  bool any() const { return handled != 0 || unknown != 0; }
};

// 14.1 steps 1 to 4 once. Returns whether any vector was pending (false: the interrupt was not this device's tree).
[[nodiscard]] bool nv_turing_service_vectors(driver::IRegisterSpace& bar0, INvTuringVectorHandler& handler, NvTuringVectorReport* report);

// ---- 5.1, 14.1: the PMC tree (Turing without GSP-RM) ----

inline constexpr uint32_t kNvTuringPmcIntrStall = 0x000100;      // INTR(0)
inline constexpr uint32_t kNvTuringPmcIntrNonStall = 0x000104;   // INTR(1)
inline constexpr uint32_t kNvTuringPmcIntrEnSet = 0x000160;      // + 4 leaf
inline constexpr uint32_t kNvTuringPmcIntrEnClr = 0x000180;      // + 4 leaf

// Unit bits of the stall tree (5.1, gp100 layout). Engine bits come from the device information table (4.4).
inline constexpr uint32_t kNvTuringPmcDisplay = 0x04000000;
inline constexpr uint32_t kNvTuringPmcFifo = 0x00000100;
inline constexpr uint32_t kNvTuringPmcMmuFault = 0x00000200;
inline constexpr uint32_t kNvTuringPmcPriRing = 0x40000000;
inline constexpr uint32_t kNvTuringPmcBus = 0x10000000;
inline constexpr uint32_t kNvTuringPmcFb = 0x08002000;
inline constexpr uint32_t kNvTuringPmcLtc = 0x02000000;
inline constexpr uint32_t kNvTuringPmcPmu = 0x01000000;
inline constexpr uint32_t kNvTuringPmcGpioI2c = 0x00200000;
inline constexpr uint32_t kNvTuringPmcTimer = 0x00100000;
inline constexpr uint32_t kNvTuringPmcThermal = 0x00040000;

enum class NvTuringPmcTree : uint8_t { Stall = 0, NonStall = 1 };

// Sets or clears enable bits of one PMC leaf. Unsupported (false) on chips other than TU10x/TU11x, whose PMC tree is not used.
[[nodiscard]] bool nv_turing_pmc_intr_enable(const NvTuringChip& chip, driver::IRegisterSpace& bar0, NvTuringPmcTree tree, uint32_t mask, bool enable);
// INTR(0) or INTR(1) as read; empty on other chips or when the GPU reads all-ones.
[[nodiscard]] Optional<uint32_t> nv_turing_pmc_intr_pending(const NvTuringChip& chip, driver::IRegisterSpace& bar0, NvTuringPmcTree tree);

// What the PMC service routine calls for each pending unit bit (one bit at a time, lowest first). The handler clears the unit's own status;
// the PMC register reflects it (it is not written to clear). A bit no handler knows is disabled in the tree.
class INvTuringPmcHandler {
 public:
  virtual bool handle(NvTuringPmcTree tree, uint32_t bit) = 0;

 protected:
  constexpr INvTuringPmcHandler() = default;
  ~INvTuringPmcHandler() = default;
};

struct NvTuringPmcReport {
  bool device_gone = false;
  uint32_t pending = 0;    // INTR as read
  uint32_t handled = 0;    // bits the handler took
  uint32_t disabled = 0;   // bits nobody knew, now disabled
};
[[nodiscard]] bool nv_turing_service_pmc(const NvTuringChip& chip, driver::IRegisterSpace& bar0, NvTuringPmcTree tree, INvTuringPmcHandler& handler,
                                         NvTuringPmcReport* report);

// ---- 5.5, 7.3, 14.1: discovered vectors ----

inline constexpr uint32_t kNvTuringGrIntrCtrl = 0x400154;         // stall vector, bits 11:0
inline constexpr uint32_t kNvTuringGrIntrNotifyCtrl = 0x400160;   // non-stall vector, bits 11:0
inline constexpr uint32_t kNvTuringFaultIntrVector = 0x100ee0;    // non-buffered fault, bits 15:0
inline constexpr uint32_t kNvTuringFaultBufIntrVector = 0x100ee4; // + 4 i: fault buffer i, bits 31:16

// The fixed leaf 4 bits of GA100 and later without GSP-RM (14.1).
inline constexpr uint32_t kNvTuringVectorDisplay = 154;
inline constexpr uint32_t kNvTuringVectorGpioI2c = 149;
inline constexpr uint32_t kNvTuringVectorPriRing = 158;

// A vector read from a register; `valid` false when the value does not name one of the 256 vectors of the tree (or reads all-ones).
struct NvTuringVector {
  bool valid = false;
  uint16_t vector = 0;
};

struct NvTuringVectors {
  NvTuringVector gr_stall, gr_nonstall;          // 0x400154 / 0x400160 [11:0]: chips with a graphics engine
  NvTuringVector fault;                          // the non-buffered fault (0x100ee0 [15:0])
  NvTuringVector fault_buffer[2];                // replayable (0) and non-replayable (1) buffers (0x100ee4 + 4i [31:16])
  NvTuringVector display, gpio_i2c, pri_ring;    // GA100 and later without GSP-RM: the fixed leaf 4 bits
};

// Reads the discovered vectors (non-GSP chips: the registers are GSP-RM's otherwise; empty result there). On Turing the display, GPIO
// and PRI ring sources are PMC bits, so their vectors stay invalid.
[[nodiscard]] NvTuringVectors nv_turing_discover_vectors(const NvTuringChip& chip, driver::IRegisterSpace& bar0);

}  // namespace hardware::nv_turing
