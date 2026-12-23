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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerRegisters.hpp"

namespace hardware::nv_kepler {

namespace {

namespace mf = nv_memfifo;

constexpr uint32_t kPtopFirstWord = 0x022700;
constexpr uint8_t kNoSlot = 0xff;

// PTOP engine type (5.3) -> slot; kNoSlot for a type outside the table or one this unit has no slot for.
constexpr uint8_t kSlotOfType[0x0c] = {
    static_cast<uint8_t>(NvKeplerEngineKind::Gr),     static_cast<uint8_t>(NvKeplerEngineKind::Ce0),
    static_cast<uint8_t>(NvKeplerEngineKind::Ce1),    static_cast<uint8_t>(NvKeplerEngineKind::Ce2),
    kNoSlot,                                          kNoSlot,
    kNoSlot,                                          kNoSlot,
    static_cast<uint8_t>(NvKeplerEngineKind::Mspdec), static_cast<uint8_t>(NvKeplerEngineKind::Msppp),
    static_cast<uint8_t>(NvKeplerEngineKind::Msvld),  static_cast<uint8_t>(NvKeplerEngineKind::Msenc),
};

constexpr const char* kKindNames[kNvKeplerEngineKinds] = {"GR", "CE0", "CE1", "CE2", "MSVLD", "MSPDEC", "MSPPP", "MSENC"};

constexpr const char* kUnitNames[kNvKeplerPmcUnits] = {"PFIFO", "PGRAPH", "PFB", "PTHERM", "PTIMER", "GPIO", "PMU", "LTC", "PDISP",
                                                       "PBUS",  "PRIV",   "CE0", "CE1", "CE2",    "MSVLD", "MSPDEC", "MSPPP", "MSENC"};

// The table 5.1a bits of the fixed units, indexed by NvKeplerPmcUnit (the engine units have none).
constexpr uint32_t kFixedBits[11] = {kNvKeplerPmcPfifo, kNvKeplerPmcPgraph, kNvKeplerPmcPfb,  kNvKeplerPmcPtherm,
                                     kNvKeplerPmcPtimer, kNvKeplerPmcGpio,  kNvKeplerPmcPmu,  kNvKeplerPmcLtc,
                                     kNvKeplerPmcPdisp,  kNvKeplerPmcPbus,  kNvKeplerPmcPrivRing};
constexpr uint32_t kFixedUnits = 11;

// The engine slot of an engine unit (Ce0 .. Msenc).
constexpr NvKeplerEngineKind kind_of_unit(uint32_t unit) {
  constexpr NvKeplerEngineKind kKinds[7] = {NvKeplerEngineKind::Ce0,   NvKeplerEngineKind::Ce1,    NvKeplerEngineKind::Ce2,
                                            NvKeplerEngineKind::Msvld, NvKeplerEngineKind::Mspdec, NvKeplerEngineKind::Msppp,
                                            NvKeplerEngineKind::Msenc};
  return kKinds[unit - kFixedUnits];
}

void copy_record(const mf::NvMemFifoEngine& record, NvKeplerEngine* slot) {
  slot->present = true;
  slot->instance = record.instance;
  slot->mmio_base = record.mmio_base;
  slot->has_runlist = record.has_runlist;
  slot->runlist = record.runlist;
  slot->has_engine_id = record.has_engine_id;
  slot->engine_id = record.engine_id;
  slot->has_interrupt = record.has_interrupt;
  slot->interrupt = record.interrupt;
  slot->has_reset = record.has_reset;
  slot->reset = record.reset;
  slot->has_fault_id = record.has_fault_id;
  slot->fault_id = record.fault_id;
}

}  // namespace

const char* nvk_engine_kind_name(NvKeplerEngineKind kind) {
  const uint8_t index = static_cast<uint8_t>(kind);
  return index < kNvKeplerEngineKinds ? kKindNames[index] : "?";
}

const char* nvk_pmc_unit_name(NvKeplerPmcUnit unit) {
  const uint8_t index = static_cast<uint8_t>(unit);
  return index < kNvKeplerPmcUnits ? kUnitNames[index] : "?";
}

uint32_t NvKeplerEngines::reset_bit(NvKeplerEngineKind kind) const {
  const NvKeplerEngine& e = (*this)[kind];
  return (e.present && e.has_reset) ? (1u << e.reset) : 0u;
}

uint32_t NvKeplerEngines::interrupt_bit(NvKeplerEngineKind kind) const {
  const NvKeplerEngine& e = (*this)[kind];
  return (e.present && e.has_interrupt) ? (1u << e.interrupt) : 0u;
}

bool NvKeplerEngines::kind_of_interrupt(uint32_t bit, NvKeplerEngineKind* kind) const {
  for (uint32_t i = 0; i < kNvKeplerEngineKinds; ++i) {
    const NvKeplerEngine& e = engine[i];
    if (e.present && e.has_interrupt && (1u << e.interrupt) == bit) {
      *kind = static_cast<NvKeplerEngineKind>(i);
      return true;
    }
  }
  return false;
}

bool NvKeplerEngines::kind_of_fault(uint32_t fault_id, NvKeplerEngineKind* kind) const {
  for (uint32_t i = 0; i < kNvKeplerEngineKinds; ++i) {
    const NvKeplerEngine& e = engine[i];
    if (e.present && e.has_fault_id && e.fault_id == fault_id) {
      *kind = static_cast<NvKeplerEngineKind>(i);
      return true;
    }
  }
  return false;
}

NvKeplerStatus nvk_engines_from_topology(const mf::NvMemFifoTopology& topology, NvKeplerEngines* out) {
  if (out == nullptr) [[unlikely]] return NvKeplerStatus::BadArgument;
  NvKeplerEngines engines;
  engines.truncated = topology.truncated;
  const uint32_t count = topology.count < mf::kNvmfPtopMaxEngines ? topology.count : mf::kNvmfPtopMaxEngines;
  for (uint32_t i = 0; i < count; ++i) {
    const mf::NvMemFifoEngine& record = topology.engines[i];
    uint8_t slot = kNoSlot;
    if (record.has_type && record.type < sizeof(kSlotOfType)) {
      slot = kSlotOfType[record.type];
    } else if (record.has_type && record.type == mf::kNvmfEngineCe && record.instance < 3) {
      slot = static_cast<uint8_t>(static_cast<uint8_t>(NvKeplerEngineKind::Ce0) + record.instance);
      if (engines.engine[slot].present) slot = kNoSlot;   // CE<n> already described by its own type: the instanced form is ignored
    }
    if (slot == kNoSlot) {
      ++engines.ignored;
      continue;
    }
    if (engines.engine[slot].present) {
      ++engines.duplicates;
      continue;
    }
    copy_record(record, &engines.engine[slot]);
  }

  // Checks against table 5.1a and 5.3.
  const NvKeplerEngine& gr = engines[NvKeplerEngineKind::Gr];
  if (!gr.present) [[unlikely]] return NvKeplerStatus::BadState;
  if (gr.has_interrupt && (1u << gr.interrupt) != kNvKeplerPmcPgraph) [[unlikely]] return NvKeplerStatus::BadState;
  if (!gr.has_interrupt) {
    // PGRAPH's PMC bit is fixed by table 5.1a; a record without the interrupt field still owns it.
    engines[NvKeplerEngineKind::Gr].has_interrupt = true;
    engines[NvKeplerEngineKind::Gr].interrupt = 12;
  }
  uint32_t seen = 0;
  for (uint32_t i = 0; i < kNvKeplerEngineKinds; ++i) {
    const NvKeplerEngine& e = engines.engine[i];
    if (!e.present) continue;
    if (e.has_interrupt) {
      const uint32_t bit = 1u << e.interrupt;
      if (i != static_cast<uint32_t>(NvKeplerEngineKind::Gr) && (bit & kNvKeplerPmcFixed) != 0) [[unlikely]] return NvKeplerStatus::BadState;
      if ((seen & bit) != 0) [[unlikely]] return NvKeplerStatus::BadState;
      seen |= bit;
    }
    if (e.has_reset && ((1u << e.reset) & (kNvKeplerEnablePfifo | kNvKeplerEnablePmu)) != 0) [[unlikely]] return NvKeplerStatus::BadState;
  }
  *out = engines;
  return NvKeplerStatus::Ok;
}

NvKeplerStatus nvk_ptop_read(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, NvKeplerEngines* out) {
  if (out == nullptr) [[unlikely]] return NvKeplerStatus::BadArgument;
  mf::NvMemFifoChip memfifo;
  if (!mf::nvmf_describe_chip(chip.chipset, &memfifo) || memfifo.generation != mf::NvMemFifoGeneration::Kepler) [[unlikely]] {
    return NvKeplerStatus::UnknownChip;
  }
  if (bar0.read32(kPtopFirstWord) == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
  // PTOP is read once, at bring-up (never in the interrupt routine), so the decoder's 64-record table can live on this stack.
  mf::NvMemFifoTopology topology;
  const bool complete = mf::nvmf_ptop_read(memfifo, bar0, &topology);
  if (!complete && !topology.truncated) [[unlikely]] return NvKeplerStatus::BadState;   // more records than the decoder holds
  return nvk_engines_from_topology(topology, out);
}

uint32_t nvk_pmc_sources(const NvKeplerEngines& engines, uint32_t units) {
  uint32_t bits = 0;
  for (uint32_t u = 0; u < kFixedUnits; ++u) bits |= ((units >> u) & 1u) ? kFixedBits[u] : 0u;
  for (uint32_t u = kFixedUnits; u < kNvKeplerPmcUnits; ++u) {
    if ((units >> u) & 1u) bits |= engines.interrupt_bit(kind_of_unit(u));
  }
  return bits;
}

NvKeplerStatus nvk_pmc_dispatch(driver::IRegisterSpace& bar0, const NvKeplerEngines& engines, INvKeplerPmcHandlers& handlers, bool msi,
                                NvKeplerPmcDispatch* out) {
  if (out == nullptr) [[unlikely]] return NvKeplerStatus::BadArgument;
  NvKeplerPmcDispatch d;
  nvk_mc_disarm(bar0);
  for (uint32_t leaf = 0; leaf < 2; ++leaf) {
    const uint32_t intr = bar0.read32(reg::kPmcIntr0 + 4 * leaf);
    if (intr == 0xffffffffu) [[unlikely]] {
      d.device_lost = true;
      *out = d;
      return NvKeplerStatus::DeviceLost;
    }
    const uint32_t mask = bar0.read32(reg::kPmcIntrMask0 + 4 * leaf);
    const uint32_t pending = intr & mask;
    d.pending[leaf] = pending;
    if (pending == 0) continue;
    uint32_t left = pending;
    uint32_t to_mask = 0;
    for (uint32_t u = 0; u < kNvKeplerPmcUnits; ++u) {
      const uint32_t bits = pending & nvk_pmc_sources(engines, 1u << u);
      if (bits == 0) continue;
      left &= ~bits;
      if (handlers.handle(static_cast<NvKeplerPmcUnit>(u), leaf)) {
        d.handled_units[leaf] |= 1u << u;
      } else {
        to_mask |= bits;
      }
    }
    to_mask |= left;   // a bit no unit owns (neither table 5.1a nor PTOP)
    if (to_mask != 0) [[unlikely]] {
      bar0.write32(reg::kPmcIntrMask0 + 4 * leaf, mask & ~to_mask);
      d.masked[leaf] = to_mask;
    }
  }
  nvk_mc_rearm(bar0);
  if (msi && d.ours()) nvk_msi_rearm(bar0);
  *out = d;
  return NvKeplerStatus::Ok;
}

}  // namespace hardware::nv_kepler
