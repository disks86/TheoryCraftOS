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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"

namespace hardware::nv_isa {
namespace {

struct ChipsetRange {
  uint16_t first, last;
  uint8_t sm;
};

// ShaderIsa.md 1.1: the chipset table and Mesa's pre-Fermi mapping below it. Ranges in increasing order of the id; 0xc8 (GF110, SM 2.0) and
// 0x17b (GA10B, SM 8.7) are cut out of their neighbours' ranges, and 0x180 (GH100, SM 9.0) sits between Ampere and Ada.
constexpr ChipsetRange kChipsets[] = {
    {0x050, 0x050, 10},  {0x080, 0x09f, 11},  {0x0a0, 0x0a2, 13},  {0x0a3, 0x0af, 12},  {0x0c0, 0x0c0, 20},  {0x0c1, 0x0c7, 21},
    {0x0c8, 0x0c8, 20},  {0x0c9, 0x0df, 21},  {0x0e0, 0x0e9, 30},  {0x0ea, 0x0ef, 32},  {0x0f0, 0x10f, 35},  {0x110, 0x11f, 50},
    {0x120, 0x12a, 52},  {0x12b, 0x12f, 53},  {0x130, 0x131, 60},  {0x132, 0x13a, 61},  {0x13b, 0x13f, 62},  {0x140, 0x14a, 70},
    {0x14b, 0x15f, 72},  {0x160, 0x16f, 75},  {0x170, 0x171, 80},  {0x172, 0x17a, 86},  {0x17b, 0x17b, 87},  {0x17c, 0x17f, 86},
    {0x180, 0x18f, 90},  {0x190, 0x19f, 89},  {0x1a0, 0x1af, 100}, {0x1b0, 0x1ff, 120},
};

// 1.2. The shared-memory configurations in KiB per SM.
constexpr uint16_t kShared16[] = {16};
constexpr uint16_t kShared16_48[] = {16, 48};
constexpr uint16_t kShared16_32_48[] = {16, 32, 48};
constexpr uint16_t kShared80_96_112[] = {80, 96, 112};
constexpr uint16_t kShared64[] = {64};
constexpr uint16_t kShared96[] = {96};
constexpr uint16_t kSharedVolta[] = {0, 8, 16, 32, 64, 96};
constexpr uint16_t kSharedTuring[] = {32, 64};
constexpr uint16_t kSharedGa100[] = {0, 8, 16, 32, 64, 100, 132, 164};
constexpr uint16_t kSharedGa10x[] = {0, 8, 16, 32, 64, 100};
constexpr uint16_t kSharedHopper[] = {0, 8, 16, 32, 64, 100, 132, 164, 196, 228};

struct ResourceRow {
  uint8_t sm;
  uint16_t warps, workgroups;
  uint8_t sms_per_tpc;
  ArrayView<const uint16_t> shared;
};

constexpr ResourceRow kResources[] = {
    {10, 24, 8, 1, kShared16},        {11, 24, 8, 1, kShared16},       {12, 32, 8, 1, kShared16},       {13, 32, 8, 1, kShared16},
    {20, 48, 8, 1, kShared16_48},     {21, 48, 8, 1, kShared16_48},    {30, 64, 16, 1, kShared16_32_48}, {32, 64, 16, 1, kShared16_32_48},
    {35, 64, 16, 1, kShared16_32_48}, {37, 64, 16, 1, kShared80_96_112}, {50, 64, 32, 1, kShared64},     {53, 64, 32, 1, kShared64},
    {60, 64, 32, 1, kShared64},       {62, 64, 32, 1, kShared64},      {52, 64, 32, 1, kShared96},      {61, 64, 32, 1, kShared96},
    {70, 64, 32, 2, kSharedVolta},    {72, 64, 32, 2, kSharedVolta},   {75, 32, 16, 2, kSharedTuring},  {80, 64, 32, 2, kSharedGa100},
    {87, 48, 16, 2, kSharedGa100},    {86, 48, 16, 2, kSharedGa10x},   {89, 48, 24, 2, kSharedGa10x},   {90, 64, 32, 2, kSharedHopper},
    {100, 64, 32, 2, kSharedHopper},  {120, 48, 24, 2, kSharedGa10x},
};

}  // namespace

bool family_for_sm(uint32_t sm, Family* out) {
  Family family;
  if (sm >= 10 && sm <= 13) family = Family::Tesla;
  else if (sm >= 20 && sm <= 29) family = Family::Fermi;
  else if (sm >= 30 && sm <= 31) family = Family::KeplerA;
  else if (sm >= 32 && sm <= 39) family = Family::KeplerB;
  else if (sm >= 50 && sm <= 59) family = Family::Maxwell;
  else if (sm >= 60 && sm <= 69) family = Family::Pascal;
  else if (sm >= 70 && sm <= 72) family = Family::Volta;
  else if (sm >= 73 && sm <= 79) family = Family::Turing;
  else if (sm >= 80 && sm <= 88) family = Family::Ampere;
  else if (sm == 89) family = Family::Ada;
  else if (sm >= 90 && sm <= 99) family = Family::Hopper;
  else if (sm >= 100 && sm <= 109) family = Family::BlackwellA;
  else if (sm >= 120 && sm <= 129) family = Family::BlackwellB;
  else [[unlikely]] return false;
  *out = family;
  return true;
}

const char* family_name(Family family) {
  static constexpr const char* kNames[] = {"Tesla", "Fermi", "Kepler A", "Kepler B", "Maxwell", "Pascal", "Volta",
                                           "Turing", "Ampere", "Ada", "Hopper", "Blackwell A", "Blackwell B"};
  const uint32_t index = static_cast<uint32_t>(family);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

bool generation_for_chipset(uint32_t chipset, Generation* out) {
  const ChipsetRange* row = nullptr;
  for (const ChipsetRange& range : kChipsets)
    if (chipset >= range.first && chipset <= range.last) row = &range;
  if (!row) [[unlikely]] return false;
  Generation g;
  g.chipset = static_cast<uint16_t>(chipset);
  g.sm = row->sm;
  if (!family_for_sm(g.sm, &g.family)) [[unlikely]] return false;
  const uint8_t sm = g.sm;
  g.nak = sm >= 20;
  if (sm < 20) {
    g.encoder = Encoder::Nv50;
    g.framing = Framing::None;
    g.codegen = CodegenEmitter::Nv50;
  } else if (sm < 30) {
    g.encoder = Encoder::Sm20;
    g.framing = Framing::None;
    g.codegen = CodegenEmitter::Nvc0;
  } else if (sm < 32) {
    g.encoder = Encoder::Sm20;   // Kepler A: Fermi encodings, Kepler framing
    g.framing = Framing::KeplerSm30;
    g.codegen = CodegenEmitter::Nvc0;
  } else if (sm < 50) {
    g.encoder = Encoder::Sm32;
    g.framing = Framing::KeplerSm32;
    g.codegen = CodegenEmitter::Gk110;
  } else if (sm < 70) {
    g.encoder = Encoder::Sm50;
    g.framing = Framing::Maxwell;
    g.codegen = CodegenEmitter::Gm107;
  } else {
    g.encoder = Encoder::Sm70;
    g.framing = Framing::Volta;
    // The Gallium winsys accepts chipset families 0x140, 0x160, 0x170 and 0x190 (Volta, Turing, Ampere, Ada), not Hopper or Blackwell.
    const uint32_t family_id = chipset & 0xff0u;
    const bool gallium = (chipset >= 0x140 && chipset < 0x180) || (family_id >= 0x190 && family_id < 0x1a0);
    g.codegen = gallium ? CodegenEmitter::Gv100 : CodegenEmitter::None;
  }
  g.instruction_bytes = sm >= 70 ? 16 : 8;
  g.group_instructions = g.framing == Framing::KeplerSm30 || g.framing == Framing::KeplerSm32 ? 7 : g.framing == Framing::Maxwell ? 3 : 0;
  g.group_bytes = g.group_instructions == 7 ? 64 : g.group_instructions == 3 ? 32 : 0;
  g.uniform_datapath = sm >= 73;
  g.ampere_memory_order = sm >= 80;
  g.wide_uniform_registers = sm >= 100;
  g.control_yield_reuse = sm >= 50 && sm < 120;
  *out = g;
  return true;
}

RegisterFiles register_files(const Generation& generation) {
  RegisterFiles files;
  const uint8_t sm = generation.sm;
  if (generation.encoder == Encoder::Nv50) {
    files.gprs = 127;
    files.discard_register = 127;
    files.condition_codes = 4;
    files.address_registers = 4;
    return files;
  }
  files.predicates = 7;
  files.true_predicate = 7;
  if (sm < 32) {
    files.gprs = 63;
    files.zero_register = 63;
  } else if (sm < 70) {
    files.gprs = 255;
    files.zero_register = 255;
  } else {
    files.gprs = 253;
    files.zero_register = 255;
    files.reserved_gprs = 2;
    files.barriers = 16;
  }
  files.carry = sm < 70;
  if (generation.uniform_datapath) {
    files.uniform_gprs = sm >= 100 ? 80 : 63;
    files.uniform_zero = sm >= 100 ? 255 : 63;
    files.uniform_predicates = 7;
  }
  return files;
}

bool hardware_register_count(const Generation& generation, uint32_t used, uint32_t* out) {
  const RegisterFiles files = register_files(generation);
  if (used > files.gprs) [[unlikely]] return false;
  const uint32_t count = used + files.reserved_gprs;
  *out = count < 4 ? 4 : count;
  return true;
}

uint32_t register_alignment(uint32_t registers) {
  static constexpr uint8_t kAlignment[] = {0, 1, 2, 4, 4};
  return registers < sizeof(kAlignment) ? kAlignment[registers] : 0;
}

bool sm_resources(const Generation& generation, uint32_t sm, SmResources* out) {
  *out = SmResources{};
  const ResourceRow* row = nullptr;
  for (const ResourceRow& r : kResources)
    if (r.sm == sm) row = &r;
  if (!row) [[unlikely]] return false;
  SmResources resources;
  resources.max_warps = row->warps;
  resources.max_workgroups = row->workgroups;
  resources.sms_per_tpc = row->sms_per_tpc;
  if (generation.chipset == 0x130) resources.sms_per_tpc = 2;   // GP100 is the only chip before Volta with two SMs per TPC
  resources.shared_configurations = row->shared;
  // 5.1: 65536 registers from GK104 (SM 3.0) on, 131072 on GK210 (1.2), 32768 on Fermi; no source gives NV50's.
  resources.register_file = sm == 37 ? 131072u : sm >= 30 ? 65536u : sm >= 20 ? 32768u : 0u;
  resources.max_workgroup_shared_kib = sm == 37 ? 48 : 0;
  *out = resources;
  return true;
}

uint32_t occupancy_warps(const SmResources& resources, uint32_t registers) {
  if (resources.register_file == 0 || registers == 0) [[unlikely]] return 0;
  const uint32_t rounded = (registers + 7) & ~7u;
  const uint32_t by_registers = ((resources.register_file / 32) / rounded) & ~3u;
  return by_registers < resources.max_warps ? by_registers : resources.max_warps;
}

bool guard_field(const Generation& generation, GuardField* out) {
  switch (generation.encoder) {
    case Encoder::Sm20: *out = {10, 13}; return true;
    case Encoder::Sm32: *out = {18, 21}; return true;
    case Encoder::Sm50: *out = {16, 19}; return true;
    case Encoder::Sm70: *out = {12, 15}; return true;
    case Encoder::Nv50: break;
  }
  return false;
}

bool nvc0_condition(Nv50Condition condition, uint8_t* out) {
  const uint8_t value = static_cast<uint8_t>(condition);
  // 6.2: the NVC0 flow-control field takes the NV50 comparison values (0-0xf) unchanged and renumbers the flag tests.
  if (value <= 0x6 || (value >= 0x9 && value <= 0xf)) {
    *out = value;
    return true;
  }
  switch (condition) {
    case Nv50Condition::A: *out = 0x14; return true;
    case Nv50Condition::Na: *out = 0x13; return true;
    case Nv50Condition::S: *out = 0x15; return true;
    case Nv50Condition::Ns: *out = 0x12; return true;
    case Nv50Condition::C: *out = 0x16; return true;
    case Nv50Condition::Nc: *out = 0x11; return true;
    case Nv50Condition::O: *out = 0x17; return true;
    case Nv50Condition::No: *out = 0x10; return true;
    default: break;
  }
  return false;
}

}  // namespace hardware::nv_isa
