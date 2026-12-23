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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFifoInit.hpp"

namespace hardware::nv_maxwell {
namespace {

using nv_memfifo::NvMemFifoEngine;
using K = NvMaxwellEngineKind;

constexpr uint32_t kFifoChannelCount = 0x002008, kFifoIntrEnable = 0x002140;
constexpr uint8_t kNoBit = 0xff;

// 5.1: the PMC_INTR bits of fixed units (PFIFO, PFB x2, THERM, PTIMER, GPIO/I2C, PMU, LTC, DISP, PBUS, PRIVRING); Pascal adds the
// replayable fault buffer (9) and SW (31). An engine whose PTOP bit is one of these would make the interrupt decode ambiguous.
constexpr uint32_t kFixedIntrMaxwell = (1u << 8) | (1u << 13) | (1u << 27) | (1u << 18) | (1u << 20) | (1u << 21) | (1u << 24) | (1u << 25) |
                                       (1u << 26) | (1u << 28) | (1u << 30);
constexpr uint32_t kFixedIntrPascal = kFixedIntrMaxwell | (1u << 9) | (1u << 31);

// 14.3: the fault units with fixed numbers (bit = unit): Maxwell DISPLAY 1, CAPTURE 2, IFB 3, BAR1 4, BAR2 5, SCHED 6, HOST0..7 7-0xe,
// HOSTSR 0xf, PERF 0x13, PMU 0x17, PTP 0x18; Pascal the same without CAPTURE, HOST0..10 at 6-0x10 and PHYSICAL 0x1f.
constexpr uint32_t kFixedFaultMaxwellAll = 0x0000fffeu | (1u << 0x13) | (1u << 0x17) | (1u << 0x18);   // 1..0xf and the three above
constexpr uint32_t kFixedFaultPascalAll = (0x0001fffeu & ~(1u << 2)) | (1u << 0x13) | (1u << 0x17) | (1u << 0x18) | (1u << 0x1f);

// gp100-msi-intr.txt (5.1): the Pascal PMC_INTR bit of each engine; kNoBit for an instance it does not name.
constexpr uint8_t kPascalCeBits[6] = {5, 6, 7, 10, 11, 2};
constexpr uint8_t kPascalNvencBits[3] = {16, 1, 4};

uint8_t pascal_expected_bit(K kind, uint8_t instance) {
  switch (kind) {
    case K::Gr: return 12;
    case K::Sec2: return 15;
    case K::Nvdec: return instance == 0 ? 17 : kNoBit;
    case K::Nvenc: return instance < 3 ? kPascalNvencBits[instance] : kNoBit;
    case K::Ce: return instance < 6 ? kPascalCeBits[instance] : kNoBit;
  }
  return kNoBit;
}

// The kind and instance of a PTOP record of one of the five engine families of 5.3; false for any other type (ignored).
bool classify(const NvMemFifoEngine& e, K* kind, uint8_t* instance) {
  if (!e.has_type) return false;
  switch (e.type) {
    case nv_memfifo::kNvmfEngineGr: *kind = K::Gr; *instance = 0; return true;
    case nv_memfifo::kNvmfEngineCe0: case nv_memfifo::kNvmfEngineCe1: case nv_memfifo::kNvmfEngineCe2:
      *kind = K::Ce;                                   // Maxwell numbering: the type is the instance
      *instance = static_cast<uint8_t>(e.type - nv_memfifo::kNvmfEngineCe0);
      return true;
    case nv_memfifo::kNvmfEngineCe: *kind = K::Ce; *instance = e.instance; return true;
    case nv_memfifo::kNvmfEngineSec2: *kind = K::Sec2; *instance = 0; return true;
    case nv_memfifo::kNvmfEngineNvenc0: *kind = K::Nvenc; *instance = e.instance; return true;
    case nv_memfifo::kNvmfEngineNvenc1: *kind = K::Nvenc; *instance = 1; return true;   // the fixed instance of type 15
    case nv_memfifo::kNvmfEngineNvdec: *kind = K::Nvdec; *instance = e.instance; return true;
    default: return false;
  }
}

}  // namespace

const char* nvmaxwell_engine_kind_name(NvMaxwellEngineKind kind) {
  switch (kind) {
    case K::Gr: return "GR";
    case K::Ce: return "CE";
    case K::Nvdec: return "NVDEC";
    case K::Nvenc: return "NVENC";
    case K::Sec2: return "SEC2";
  }
  return "unknown";
}

const NvMaxwellEngine* NvMaxwellFifoInfo::find(NvMaxwellEngineKind kind, uint8_t instance) const {
  for (uint32_t i = 0; i < engine_count && i < kFifoMaxEngines; ++i) {
    if (engines[i].kind == kind && engines[i].instance == instance) return &engines[i];
  }
  return nullptr;
}

NvMaxwellStatus nvmaxwell_fifo_channels(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (chip.fifo == NvMaxwellFifo::Gm107) {
    *out = kFifoChannelsGm107;
    return NvMaxwellStatus::Ok;
  }
  const uint32_t value = bar0.read32(kFifoChannelCount);
  const NvMaxwellStatus read = nvmaxwell_check_read(value);
  if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
  if (value == 0 || value > kFifoMaxChannels) [[unlikely]] return NvMaxwellStatus::BadTopology;
  *out = value;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_fifo_engines(const NvMaxwellChip& chip, const nv_memfifo::NvMemFifoTopology& topology, uint8_t ce_fused,
                                       NvMaxwellFifoInfo* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (topology.truncated || topology.count > nv_memfifo::kNvmfPtopMaxEngines) [[unlikely]] return NvMaxwellStatus::BadTopology;
  const bool pascal = chip.is_pascal();
  const uint32_t fixed_intr = pascal ? kFixedIntrPascal : kFixedIntrMaxwell;
  const uint32_t fixed_fault = pascal ? kFixedFaultPascalAll : kFixedFaultMaxwellAll;
  out->engine_count = 0;
  out->unexpected_interrupts = 0;
  out->unfused_ce = 0;
  out->ignored_records = 0;
  uint64_t used_ids = 0, used_intr = 0, used_reset = 0;
  uint64_t used_fault[2] = {0, 0};   // fault IDs are 7 bits
  for (uint32_t r = 0; r < topology.count; ++r) {
    const NvMemFifoEngine& e = topology.engines[r];
    K kind = K::Gr;
    uint8_t instance = 0;
    if (!classify(e, &kind, &instance)) {
      out->ignored_records += 1;
      continue;
    }
    if (out->engine_count == kFifoMaxEngines) [[unlikely]] return NvMaxwellStatus::BadTopology;
    if (!e.has_runlist || !e.has_engine_id) [[unlikely]] return NvMaxwellStatus::BadTopology;
    if (kind == K::Gr && (!e.has_interrupt || !e.has_reset || !e.has_fault_id)) [[unlikely]] return NvMaxwellStatus::BadTopology;
    if (out->find(kind, instance) != nullptr) [[unlikely]] return NvMaxwellStatus::BadTopology;   // the same engine twice
    // Engine numbers index 0x002640 + 8n (5.8): unique and below 64; PMC bits and fault IDs unique and clear of the fixed units.
    if (e.engine_id >= 64 || ((used_ids >> e.engine_id) & 1) != 0) [[unlikely]] return NvMaxwellStatus::BadTopology;
    used_ids |= uint64_t{1} << e.engine_id;
    if (e.has_interrupt) {
      if (e.interrupt > 31 || ((fixed_intr >> e.interrupt) & 1) != 0 || ((used_intr >> e.interrupt) & 1) != 0) [[unlikely]]
        return NvMaxwellStatus::BadTopology;
      used_intr |= uint64_t{1} << e.interrupt;
    }
    if (e.has_reset) {
      if (e.reset > 31 || ((used_reset >> e.reset) & 1) != 0) [[unlikely]] return NvMaxwellStatus::BadTopology;
      used_reset |= uint64_t{1} << e.reset;
    }
    if (e.has_fault_id) {
      const uint32_t word = e.fault_id >> 6, bit = e.fault_id & 63;
      if (word > 1 || (e.fault_id < 32 && ((fixed_fault >> e.fault_id) & 1) != 0) || ((used_fault[word] >> bit) & 1) != 0) [[unlikely]]
        return NvMaxwellStatus::BadTopology;
      used_fault[word] |= uint64_t{1} << bit;
    }
    NvMaxwellEngine engine;
    engine.kind = kind;
    engine.instance = instance;
    engine.engine_id = e.engine_id;
    engine.runlist = e.runlist;
    engine.has_interrupt = e.has_interrupt;
    engine.interrupt = e.interrupt;
    engine.has_reset = e.has_reset;
    engine.reset = e.reset;
    engine.has_fault_id = e.has_fault_id;
    engine.fault_id = e.fault_id;
    engine.falcon_base = e.mmio_base;
    if (pascal) engine.interrupt_expected = e.has_interrupt && pascal_expected_bit(kind, instance) == e.interrupt;
    const uint32_t i = out->engine_count++;
    out->engines[i] = engine;
    out->engine_bits[i] = e.has_interrupt ? e.interrupt : kNoBit;
    if (!engine.interrupt_expected) out->unexpected_interrupts |= 1u << i;
    if (kind == K::Ce && (instance >= 8 || ((ce_fused >> instance) & 1) == 0)) out->unfused_ce |= 1u << (instance & 31);
  }
  if (out->find(K::Gr, 0) == nullptr) [[unlikely]] return NvMaxwellStatus::BadTopology;
  if (chip.sec2 != NvMaxwellSec2::None) {
    // GP102..GP108 boot FECS/GPCCS through SEC2 (8.8): its falcon base must come from PTOP (5.3).
    const NvMaxwellEngine* sec2 = out->find(K::Sec2, 0);
    if (sec2 == nullptr || sec2->falcon_base == 0) [[unlikely]] return NvMaxwellStatus::BadTopology;
  }
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_fifo_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const NvMaxwellFifoSetup& setup,
                                    NvMaxwellFifoInfo* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *out = NvMaxwellFifoInfo{};
  nv_memfifo::NvMemFifoChip mf;
  const NvMaxwellStatus described = nvmaxwell_memfifo_chip(chip, &mf);
  if (described != NvMaxwellStatus::Ok) [[unlikely]] return described;
  uint32_t channels = 0;
  const NvMaxwellStatus counted = nvmaxwell_fifo_channels(chip, bar0, &channels);
  if (counted != NvMaxwellStatus::Ok) [[unlikely]] return counted;
  // 7.7 step 5: channels x 0x200 bytes, 4 KiB aligned (0x002254 holds address >> 12 in 28 bits), inside BAR1.
  const uint64_t userd_bytes = uint64_t{channels} * kFifoUserdBytes;
  if ((setup.userd_bar1 & 0xfff) != 0 || (setup.userd_bar1 >> 12) > 0x0fffffffu || setup.userd_bar1 > setup.bar1_bytes ||
      userd_bytes > setup.bar1_bytes - setup.userd_bar1) [[unlikely]] {
    return NvMaxwellStatus::BadArgument;
  }

  NvMaxwellReadWatch watch(bar0);
  nv_memfifo::NvMemFifoPbdmas pbdmas;
  nv_memfifo::NvMemFifoTopology topology;
  const nv_memfifo::NvMemFifoWait result = nv_memfifo::nvmf_gk104_fifo_init(mf, watch, setup.userd_bar1, &pbdmas, &topology);
  NvMaxwellStatus status = NvMaxwellStatus::Ok;
  if (watch.bad_read() != NvMaxwellStatus::Ok) [[unlikely]] {
    status = watch.bad_read();   // a dead or PRI-error read anywhere, even one MemoryAndFifo took for data
  } else if (result == nv_memfifo::NvMemFifoWait::NoDevice) [[unlikely]] {
    status = NvMaxwellStatus::BadTopology;   // no PBDMA, or a PTOP the decoder refused, from registers that read as data
  } else if (result != nv_memfifo::NvMemFifoWait::Ok) [[unlikely]] {
    status = nvmaxwell_from_wait(result);
  } else if (pbdmas.count == 0 || pbdmas.count > kFifoMaxPbdmas) [[unlikely]] {
    status = NvMaxwellStatus::BadTopology;
  } else {
    status = nvmaxwell_fifo_engines(chip, topology, setup.ce_fused, out);
  }
  if (status != NvMaxwellStatus::Ok) [[unlikely]] {
    bar0.write32(kFifoIntrEnable, 0);
    *out = NvMaxwellFifoInfo{};
    return status;
  }
  out->pbdma_mask = pbdmas.mask;
  out->pbdma_count = pbdmas.count;
  for (uint32_t p = 0; p < kFifoMaxPbdmas; ++p) out->pbdma_runlists[p] = pbdmas.runlists[p];
  out->channels = channels;
  out->userd_bar1 = setup.userd_bar1;
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
