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

// The engines of a Kepler GPU and the top-level interrupt (docs/Hardware/Nvidia/NVE0Kepler.md 5.1, 5.3, 7.1 step 4, 7.3 step 4, 14.1):
//
//   - PTOP: the device table is decoded by the MemoryAndFifo unit (nvmf_ptop_read); this file turns its records into the Kepler engine
//     slots (GR, CE0-CE2, MSVLD, MSPDEC, MSPPP, MSENC) with their PMC_ENABLE, PMC_INTR, runlist, engine and MMU fault ids, and checks
//     them against table 5.1a.
//   - The PMC source masks of 7.3 step 4: the fixed sources of table 5.1a plus the PTOP engine bits, for the units that have a handler.
//   - The PMC dispatch of 14.1: both leaves disarmed (0x000140 read back), every pending source of each leaf handed to its unit, a source
//     nobody handles taken out of INTR_MASK, both leaves re-armed and the MSI re-armed.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"

namespace hardware::nv_kepler {

// The engine slots of a Kepler GPU (5.3, 13).
enum class NvKeplerEngineKind : uint8_t { Gr, Ce0, Ce1, Ce2, Msvld, Mspdec, Msppp, Msenc };
inline constexpr uint32_t kNvKeplerEngineKinds = 8;
const char* nvk_engine_kind_name(NvKeplerEngineKind kind);

struct NvKeplerEngine {
  bool present = false;
  uint8_t instance = 0;
  uint32_t mmio_base = 0;          // 0: the record gives none
  bool has_runlist = false;
  uint8_t runlist = 0;
  bool has_engine_id = false;
  uint8_t engine_id = 0;           // index of ENGINE_STATUS (0x002640 + id * 8)
  bool has_interrupt = false;
  uint8_t interrupt = 0;           // bit number in PMC_INTR
  bool has_reset = false;
  uint8_t reset = 0;               // bit number in PMC_ENABLE
  bool has_fault_id = false;
  uint8_t fault_id = 0;            // MMU fault unit (14.3)
};

struct NvKeplerEngines {
  NvKeplerEngine engine[kNvKeplerEngineKinds];
  uint32_t ignored = 0;            // records of a type outside the table of 5.3 ("types not in the table are ignored")
  uint32_t duplicates = 0;         // a second record for a slot already filled (the first is kept)
  bool truncated = false;          // the table's last chain ran off the end (MemoryAndFifo's decoder dropped it)

  const NvKeplerEngine& operator[](NvKeplerEngineKind kind) const { return engine[static_cast<uint8_t>(kind)]; }
  NvKeplerEngine& operator[](NvKeplerEngineKind kind) { return engine[static_cast<uint8_t>(kind)]; }
  // PMC_ENABLE bit of an engine (0 when it is absent or has no reset bit).
  uint32_t reset_bit(NvKeplerEngineKind kind) const;
  // PMC_INTR bit of an engine (0 when it is absent or has no interrupt bit).
  uint32_t interrupt_bit(NvKeplerEngineKind kind) const;
  // The slot whose PMC_INTR bit is `bit` (a single bit); false when none.
  [[nodiscard]] bool kind_of_interrupt(uint32_t bit, NvKeplerEngineKind* kind) const;
  // The slot whose MMU fault id is `fault_id`; false when none.
  [[nodiscard]] bool kind_of_fault(uint32_t fault_id, NvKeplerEngineKind* kind) const;
};

// Fixed PMC sources of table 5.1a, and the fixed PMC_ENABLE bits of engines PTOP gives no reset bit for (5.3).
inline constexpr uint32_t kNvKeplerPmcPfifo = 0x00000100;
inline constexpr uint32_t kNvKeplerPmcPgraph = 0x00001000;
inline constexpr uint32_t kNvKeplerPmcPfb = 0x08002000;     // both bits
inline constexpr uint32_t kNvKeplerPmcPtherm = 0x00040000;
inline constexpr uint32_t kNvKeplerPmcPtimer = 0x00100000;
inline constexpr uint32_t kNvKeplerPmcGpio = 0x00200000;
inline constexpr uint32_t kNvKeplerPmcPmu = 0x01000000;
inline constexpr uint32_t kNvKeplerPmcLtc = 0x02000000;
inline constexpr uint32_t kNvKeplerPmcPdisp = 0x04000000;
inline constexpr uint32_t kNvKeplerPmcPbus = 0x10000000;
inline constexpr uint32_t kNvKeplerPmcPrivRing = 0x40000000;
inline constexpr uint32_t kNvKeplerPmcFixed = kNvKeplerPmcPfifo | kNvKeplerPmcPgraph | kNvKeplerPmcPfb | kNvKeplerPmcPtherm |
                                              kNvKeplerPmcPtimer | kNvKeplerPmcGpio | kNvKeplerPmcPmu | kNvKeplerPmcLtc |
                                              kNvKeplerPmcPdisp | kNvKeplerPmcPbus | kNvKeplerPmcPrivRing;
inline constexpr uint32_t kNvKeplerEnablePfifo = 0x00000100;
inline constexpr uint32_t kNvKeplerEnablePmu = 0x00002000;

// Turns decoded PTOP records into engine slots. Types 0x00-0x03 and 0x08-0x0b fill GR, CE0-CE2, MSPDEC, MSPPP, MSVLD and MSENC; type
// 0x13 (instanced CE) fills CE<instance> when that slot is empty; every other type is counted in `ignored`. BadState when GR is missing,
// when GR's interrupt bit is not PGRAPH's (bit 12, table 5.1a), when another engine's interrupt bit is a fixed source of table 5.1a or
// is shared by two engines (the dispatch could not tell them apart), or when a reset bit is PFIFO's or PMU's fixed enable bit.
[[nodiscard]] NvKeplerStatus nvk_engines_from_topology(const nv_memfifo::NvMemFifoTopology& topology, NvKeplerEngines* out);

// 7.1 step 4: reads PTOP through MemoryAndFifo and fills `out`. DeviceLost for an all-ones table; BadState for a table the decoder
// refused (more records than it holds) or that nvk_engines_from_topology refuses. A truncated last chain is kept as `truncated`.
[[nodiscard]] NvKeplerStatus nvk_ptop_read(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, NvKeplerEngines* out);

// The PMC units of the dispatch. The first eleven are the fixed sources of table 5.1a, the rest the PTOP engines.
enum class NvKeplerPmcUnit : uint8_t {
  Pfifo, Pgraph, Pfb, Ptherm, Ptimer, Gpio, Pmu, Ltc, Pdisp, Pbus, PrivRing, Ce0, Ce1, Ce2, Msvld, Mspdec, Msppp, Msenc,
};
inline constexpr uint32_t kNvKeplerPmcUnits = 18;
const char* nvk_pmc_unit_name(NvKeplerPmcUnit unit);
constexpr uint32_t nvk_pmc_unit_bit(NvKeplerPmcUnit unit) { return 1u << static_cast<uint8_t>(unit); }

// The PMC_INTR bits of a set of units (`units`: nvk_pmc_unit_bit values ORed) on this board: the table 5.1a bits of the fixed units,
// the PTOP interrupt bits of the engines that are present. This is the INTR_MASK value of 7.3 step 4 for the units with a handler.
uint32_t nvk_pmc_sources(const NvKeplerEngines& engines, uint32_t units);

// What each unit's handler is given. A handler returns true when it handled its source (the bit is then left enabled); false means it
// has no handler for it, and the dispatch takes the unit's bits out of that leaf's INTR_MASK so it cannot storm (14.1: only sources
// with a handler stay enabled). Handlers run in the interrupt routine: register accesses only, no sleeping (3.11).
class INvKeplerPmcHandlers {
 public:
  virtual bool handle(NvKeplerPmcUnit unit, uint32_t leaf) = 0;

 protected:
  constexpr INvKeplerPmcHandlers() = default;
  ~INvKeplerPmcHandlers() = default;
};

struct NvKeplerPmcDispatch {
  bool device_lost = false;        // INTR(0) read all-ones: nothing dispatched, the leaves are left disarmed
  uint32_t pending[2] = {};        // INTR(leaf) & INTR_MASK(leaf) as read
  uint32_t handled_units[2] = {};  // nvk_pmc_unit_bit values whose handler returned true
  uint32_t masked[2] = {};         // bits taken out of INTR_MASK: a unit without a handler, or a bit no unit owns
  bool ours() const { return (pending[0] | pending[1]) != 0; }
};

// One pass of the PMC interrupt (14.1): disarm both leaves (0x000140 read back), for leaf 0 then leaf 1 read INTR & INTR_MASK and hand
// each pending unit to `handlers` in the order of NvKeplerPmcUnit, mask what nobody handled, then re-arm both leaves and, when `msi`,
// re-arm the MSI (byte 0x68 of the configuration mirror). With nothing pending the leaves are re-armed and no MSI write is made.
// DeviceLost for an all-ones INTR(0) (the leaves stay disarmed).
[[nodiscard]] NvKeplerStatus nvk_pmc_dispatch(driver::IRegisterSpace& bar0, const NvKeplerEngines& engines, INvKeplerPmcHandlers& handlers,
                                              bool msi, NvKeplerPmcDispatch* out);

}  // namespace hardware::nv_kepler
