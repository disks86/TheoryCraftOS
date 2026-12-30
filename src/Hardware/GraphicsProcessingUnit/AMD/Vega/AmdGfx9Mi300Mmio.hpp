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

// Register access for the MI300 family (docs/Hardware/AMD/Vega.Mi300.md 2.1): every XCC, AID and SDMA engine has its own copy of its
// block, with segment bases that only the on-chip IP discovery table gives (no image is published, 10). Mi300Bases holds those bases
// per physical instance; AmdGfx9Mi300Mmio resolves a register of the generated tables (AmdGfx9Mi300Registers.hpp) on one instance to
// its BAR word and reaches an NBIO register of AID i > 0 through the PCIE_INDEX2 / DATA2 pair at its SMN address (2.1).
//
// The bases are checked once, when the object is made: every present instance (from Mi300Topology) must list every segment its block's
// registers use (GC 0 and 1, MMHUB 0, SDMA 0, OSSSYS 0, NBIO 0, 2, 5 and 8). After that an access cannot miss: a Reg with a segment
// outside those (a programming error) reads all-ones, is not written, and is counted in misses() so the tests catch it.
//
// Threads: the object is immutable after construction; AmdCoreMmio serializes nothing, so the callers (the MI300 block classes) keep
// their own locks for read-modify-writes and for the indirect PCIE pair.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Topology.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_gfx9 {

enum class Mi300Status : uint8_t {
  kOk,
  kBadConfig,     // an argument outside its range, or an instance the topology does not have
  kMissingBase,   // the discovery table lacks an instance or segment a present block needs
  kTimeout,       // a poll did not end within the usual timeout
  kDeviceLost,    // the device reads all-ones
  kFirmware,      // the PSP or the SMU refused or did not answer
  kNotSupported,  // the step does not exist for this part or mode (the document says so)
};
const char* mi300_status_name(Mi300Status status);

enum class Mi300Block : uint8_t { kGc, kMmhub, kSdma, kOsssys, kNbio };

inline constexpr uint32_t kMi300MaxSegments = 10;   // NBIO 7.9 uses segment 8 (Vega.Mi300Registers.md)

struct Mi300InstanceBases {
  uint8_t count = 0;                        // segments listed
  uint32_t base[kMi300MaxSegments] = {};    // dword units
};

struct Mi300Bases {
  Mi300InstanceBases gc[kMi300MaxXcc];      // by physical XCC
  Mi300InstanceBases mmhub[kMi300MaxAid];   // by AID
  Mi300InstanceBases sdma[kMi300MaxSdma];   // by physical engine
  Mi300InstanceBases osssys;                // instance 0 (AID 0), the only one programmed (6.1, 10)
  Mi300InstanceBases nbio;                  // instance 0; other AIDs through SMN
};

// Whether every present instance lists the segments its block uses (segment counts only: a base of 0 is a valid base).
[[nodiscard]] Mi300Status mi300_check_bases(const Mi300Bases& bases, const Mi300Topology& topology);

// Fills `out` from a parsed discovery table: GC instance = physical XCC, MMHUB instance = AID, SDMA0 instance = physical engine,
// OSSSYS and NBIO instance 0. kMissingBase when a present instance or a needed segment is not in the table. AmdgpuCore keeps at most
// amd_core::kMaxSegments (8) bases per entry, so NBIO segment 8 (the DOORBELL0_CTRL_ENTRY / BIFC registers) cannot come from it
// (status file, gap G-MI300SEG8, request R7): `nbio_segment8` supplies it, and the call fails without it.
[[nodiscard]] Mi300Status mi300_bases_from_discovery(const amd_core::DiscoveryTable& table, const Mi300Topology& topology,
                                                     Optional<uint32_t> nbio_segment8, Mi300Bases* out);

class AmdGfx9Mi300Mmio {
 public:
  // Checks the bases (mi300_check_bases); status() is not kOk when they do not fit the topology, and every access is then refused.
  AmdGfx9Mi300Mmio(amd_core::AmdCoreMmio& mmio, const Mi300Topology& topology, const Mi300Bases& bases);
  AmdGfx9Mi300Mmio(const AmdGfx9Mi300Mmio&) = delete;
  AmdGfx9Mi300Mmio& operator=(const AmdGfx9Mi300Mmio&) = delete;

  Mi300Status status() const { return status_; }
  const Mi300Topology& topology() const { return topology_; }
  amd_core::AmdCoreMmio& core() const { return mmio_; }

  // The BAR word of a register on a physical instance (XCC, AID or engine number; 0 for OSSSYS and NBIO). Empty for an absent
  // instance or a segment the instance does not list.
  [[nodiscard]] Optional<uint32_t> word(Mi300Block block, uint32_t instance, reg::Reg r) const;

  // Direct accesses through word(); a miss reads 0xFFFFFFFF, writes nothing and counts in misses().
  uint32_t read(Mi300Block block, uint32_t instance, reg::Reg r);
  void write(Mi300Block block, uint32_t instance, reg::Reg r, uint32_t value);
  // Read-modify-write of the bits in `mask` (the caller serializes writers of the register). Returns the value written.
  uint32_t update(Mi300Block block, uint32_t instance, reg::Reg r, uint32_t mask, uint32_t value);
  // Polls every microsecond until (value & mask) == expected (the usual timeout); kDeviceLost when the last read was all-ones.
  [[nodiscard]] Mi300Status wait(Mi300Block block, uint32_t instance, reg::Reg r, uint32_t mask, uint32_t expected);

  // An NBIO register on AID `aid`: AID 0 directly, AID 1-3 through the PCIE_INDEX2 / DATA2 pair at the SMN address of the register's
  // byte offset (2.1). False for an absent AID or a refused indirect access.
  [[nodiscard]] bool nbio_aid_read(uint32_t aid, reg::Reg r, uint32_t* value);
  [[nodiscard]] bool nbio_aid_write(uint32_t aid, reg::Reg r, uint32_t value);

  uint32_t misses() const { return __atomic_load_n(&misses_, __ATOMIC_RELAXED); }

 private:
  const Mi300InstanceBases* instance(Mi300Block block, uint32_t instance) const;

  amd_core::AmdCoreMmio& mmio_;
  Mi300Topology topology_;
  Mi300Bases bases_;
  Mi300Status status_;
  uint32_t misses_ = 0;
};

}  // namespace hardware::amd_gfx9
