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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoTopology.hpp"

namespace hardware::nv_memfifo {

namespace {

using G = NvMemFifoGeneration;

constexpr uint32_t kChain = 0x80000000u;

bool has_ptop(const NvMemFifoChip& chip) { return chip.known() && chip.runlist_per_engine && !chip.gsp_only; }
bool ga100_form(const NvMemFifoChip& chip) { return chip.per_runlist_blocks; }

// One GK104-TU10x word into the record being built.
void gk104_word(uint32_t w, NvMemFifoEngine& e) {
  switch (w & 3) {
    case 1:   // DATA
      if (w & (1u << 2)) {
        e.has_fault_id = true;
        e.fault_id = static_cast<uint8_t>((w >> 3) & 0x7f);
      }
      e.instance = static_cast<uint8_t>((w >> 26) & 0xf);
      e.mmio_base = w & 0x00fff000u;
      break;
    case 2:   // ENUM
      if (w & (1u << 5)) {
        e.has_engine_id = true;
        e.engine_id = static_cast<uint8_t>((w >> 26) & 0xf);
      }
      if (w & (1u << 4)) {
        e.has_runlist = true;
        e.runlist = static_cast<uint8_t>((w >> 21) & 0xf);
      }
      if (w & (1u << 3)) {
        e.has_interrupt = true;
        e.interrupt = static_cast<uint8_t>((w >> 15) & 0x1f);
      }
      if (w & (1u << 2)) {
        e.has_reset = true;
        e.reset = static_cast<uint8_t>((w >> 9) & 0x1f);
      }
      break;
    case 3:   // TYPE
      e.has_type = true;
      e.type = (w >> 2) & 0x1fffffffu;
      break;
    default:  // INVALID: skipped
      break;
  }
}

// Word `index` (0, 1, 2) of a GA100+ record; further words are ignored.
void ga100_word(uint32_t w, uint32_t index, NvMemFifoEngine& e) {
  switch (index) {
    case 0:
      e.has_type = true;
      e.type = (w >> 24) & 0x3f;
      e.instance = static_cast<uint8_t>((w >> 16) & 0xf);
      e.has_fault_id = true;
      e.fault_id = static_cast<uint8_t>(w & 0x7f);
      break;
    case 1:
      e.mmio_base = w & 0x00fff000u;
      e.has_reset = true;
      e.reset = static_cast<uint8_t>(w & 0x1f);
      break;
    case 2:
      e.runlist_block = w & 0x00fffc00u;
      e.has_engine_id = true;
      e.engine_id = static_cast<uint8_t>(w & 3);
      break;
    default:
      break;
  }
}

}  // namespace

const char* nvmf_engine_type_name(const NvMemFifoChip& chip, uint32_t type) {
  if (!has_ptop(chip)) return nullptr;
  if (ga100_form(chip)) {
    switch (type) {
      case kNvmfEngineGr: return "GR";
      case kNvmfEngineSec2: return "SEC2";
      case kNvmfEngineNvenc0: return "NVENC";
      case kNvmfEngineNvdec: return "NVDEC";
      case kNvmfEngineIoctrl: return "IOCTRL";
      case kNvmfEngineCe: return "CE";
      case kNvmfEngineGsp: return "GSP";
      case kNvmfEngineNvjpg: return "NVJPG";
      case kNvmfEngineOfa: return "OFA";
      case kNvmfEngineFla: return "FLA";
      default: return nullptr;
    }
  }
  switch (type) {
    case kNvmfEngineGr: return "GR";
    case kNvmfEngineCe0: return "CE0";
    case kNvmfEngineCe1: return "CE1";
    case kNvmfEngineCe2: return "CE2";
    case kNvmfEngineMspdec: return "MSPDEC";
    case kNvmfEngineMsppp: return "MSPPP";
    case kNvmfEngineMsvld: return "MSVLD";
    case kNvmfEngineMsenc: return "MSENC";
    case kNvmfEngineVic: return "VIC";
    case kNvmfEngineSec2: return "SEC2";
    case kNvmfEngineNvenc0: return "NVENC0";
    case kNvmfEngineNvenc1: return "NVENC1";
    case kNvmfEngineNvdec: return "NVDEC";
    case kNvmfEngineIoctrl: return "IOCTRL";
    case kNvmfEngineCe: return "CE";
    case kNvmfEngineGsp: return "GSP";
    case kNvmfEngineNvjpg: return "NVJPG";
    default: return nullptr;
  }
}

bool nvmf_ptop_decode(const NvMemFifoChip& chip, ArrayView<const uint32_t> words, NvMemFifoTopology* out) {
  *out = NvMemFifoTopology{};
  if (!has_ptop(chip)) [[unlikely]] return false;
  const bool ga100 = ga100_form(chip);
  NvMemFifoEngine record;
  bool open = false;          // a record has started
  uint32_t position = 0;      // GA100: index of the next word within the record
  bool overflow = false;
  for (const uint32_t w : words) {
    if (!open) {
      if (w == 0) continue;   // nothing starts here (GA100: a zero word; GK104: an invalid word with no chain)
      record = NvMemFifoEngine{};
      position = 0;
      open = true;
    }
    if (ga100) ga100_word(w, position++, record);
    else gk104_word(w, record);
    if (w & kChain) continue;
    open = false;
    if (!ga100 && !record.has_type && !record.has_engine_id && !record.has_runlist && record.mmio_base == 0 && !record.has_fault_id &&
        !record.has_reset && !record.has_interrupt)
      continue;               // only invalid words: no engine
    record.recognized = record.has_type && nvmf_engine_type_name(chip, record.type) != nullptr;
    if (out->count == kNvmfPtopMaxEngines) [[unlikely]] {
      overflow = true;
      continue;
    }
    out->engines[out->count++] = record;
  }
  out->truncated = open;
  return !open && !overflow;
}

bool nvmf_ptop_read(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, NvMemFifoTopology* out) {
  *out = NvMemFifoTopology{};
  if (!has_ptop(chip)) [[unlikely]] return false;
  uint32_t words[kNvmfPtopMaxWords] = {};
  uint32_t count = kNvmfPtopGk104Words;
  uint32_t base = kNvmfPtopGk104;
  if (ga100_form(chip)) {
    count = bar0.read32(kNvmfPtopGa100Count) >> 20;
    base = kNvmfPtopGa100;
    if (count > kNvmfPtopMaxWords) [[unlikely]] return false;
  }
  for (uint32_t i = 0; i < count; ++i) words[i] = bar0.read32(base + 4 * i);
  return nvmf_ptop_decode(chip, ArrayView<const uint32_t>(words, count), out);
}

const NvMemFifoEngine* nvmf_ptop_find(const NvMemFifoTopology& topology, uint32_t type, uint8_t instance) {
  for (uint32_t i = 0; i < topology.count && i < kNvmfPtopMaxEngines; ++i) {
    const NvMemFifoEngine& e = topology.engines[i];
    if (e.has_type && e.type == type && e.instance == instance) return &e;
  }
  return nullptr;
}

}  // namespace hardware::nv_memfifo
