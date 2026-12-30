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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_si {
namespace {

namespace sil = smc::si::SMC_SIslands_MCRegisters;
namespace sia = smc::si::SMC_SIslands_MCRegisterAddress;
namespace cil = smc::ci::SMU7_Discrete_MCRegisters;
namespace cia = smc::ci::SMU7_Discrete_MCRegisterAddress;
static_assert(sil::kSize == kSiMcTableBytes && sil::kDataElements == kSiMcSlots && sil::kAddressElements == kMcRegisterArray);
static_assert(cil::kSize == kCiMcTableBytes && cil::kDataElements == kCiMcSets && cil::kAddressElements == kMcRegisterArray);
static_assert(sil::kAddress == cil::kAddress && sil::kData == cil::kData && sil::kDataStride == cil::kDataStride && sil::kLast == cil::kLast);
static_assert(sia::kS0 == cia::kS0 && sia::kS1 == cia::kS1 && sia::kSize == 4 && sil::kAddressStride == 4);
static_assert(sil::kDataStride == 4 * kMcRegisterArray);

// Byte addresses of the registers 4.10 and 5.6 name.
constexpr uint32_t kMcSeqRasTiming = 0x28A0, kMcSeqCasTiming = 0x28A4, kMcSeqMiscTiming = 0x28A8, kMcSeqMiscTiming2 = 0x28AC;
constexpr uint32_t kMcSeqPmgTiming = 0x28B0, kMcSeqRdCtlD0 = 0x28B4, kMcSeqRdCtlD1 = 0x28B8, kMcSeqWrCtlD0 = 0x28BC, kMcSeqWrCtlD1 = 0x28C0;
constexpr uint32_t kMcPmgAutoCmd = 0x28D0;
constexpr uint32_t kMcSeqMisc0 = 0x2A00, kMcSeqMisc1 = 0x2A04, kMcSeqReserveM = 0x2A08, kMcPmgCmdEmrs = 0x2A0C;
constexpr uint32_t kHawaiiIoDebugIndex = 3;   // 5.6
constexpr uint32_t kMcPmgCmdMrs = 0x2AAC, kMcPmgCmdMrs1 = 0x2B44, kMcSeqWrCtl2 = 0x2B54, kMcPmgCmdMrs2 = 0x2B5C;
constexpr uint32_t kMcSeqG5pdxCtrl = 0x3604, kMcSeqG5pdxCmd0 = 0x360C, kMcSeqG5pdxCmd1 = 0x3614, kMcSeqPmgDvsCtl = 0x3628;
constexpr uint32_t kMcSeqPmgDvsCmd = 0x3630, kMcSeqDllStby = 0x3638;
constexpr uint32_t kBiosScratch4 = 0x1734;

struct ShadowPair {
  uint32_t live, shadow;
};
// 4.10 step 1.
constexpr ShadowPair kShadows[] = {
    {kMcSeqRasTiming, 0x2A6C},  {kMcSeqCasTiming, 0x2A70}, {kMcSeqMiscTiming, 0x2A74}, {kMcSeqMiscTiming2, 0x2A78},
    {kMcPmgCmdEmrs, 0x2A84},    {kMcPmgCmdMrs, 0x2A88},    {kMcPmgCmdMrs1, 0x2B48},    {kMcSeqWrCtlD0, 0x2A7C},
    {kMcSeqWrCtlD1, 0x2A80},    {kMcSeqRdCtlD0, 0x2B1C},   {kMcSeqRdCtlD1, 0x2B20},    {kMcSeqPmgTiming, 0x2B4C},
    {kMcPmgCmdMrs2, 0x2B60},    {kMcSeqWrCtl2, 0x2B58},
};
// 5.6: the GFX7 additions.
constexpr ShadowPair kShadowsGfx7[] = {
    {kMcSeqDllStby, 0x363C}, {kMcSeqG5pdxCmd0, 0x3610}, {kMcSeqG5pdxCmd1, 0x3618},
    {kMcSeqG5pdxCtrl, 0x3608}, {kMcSeqPmgDvsCmd, 0x3634}, {kMcSeqPmgDvsCtl, 0x362C},
};

constexpr uint16_t dword(uint32_t byte_address) { return static_cast<uint16_t>(byte_address >> 2); }

// Step 4: the shadow of a register (dword index), else the register itself.
uint16_t shadow_of(Generation generation, uint16_t index) {
  for (const ShadowPair& p : kShadows) {
    if (dword(p.live) == index) return dword(p.shadow);
  }
  if (generation == Generation::Gfx7) {
    for (const ShadowPair& p : kShadowsGfx7) {
      if (dword(p.live) == index) return dword(p.shadow);
    }
  }
  return index;
}

constexpr bool is_gddr5(uint32_t mc_seq_misc0) { return (mc_seq_misc0 >> 28) == 5; }

// 5.6 ci_register_patching_mc_seq, applied to the registers it names (Dpm.md section 7: radeon's comparison never matches).
void apply_sequencer_patch(McRegisterTable* t) {
  for (uint32_t r = 0; r < t->range_count; ++r) {
    McRegisterRange& range = t->ranges[r];
    const uint32_t clock = range.max_mclk_10khz;
    const bool low = clock == 125000, high = clock == 137500;
    if (!low && !high) continue;
    for (uint32_t i = 0; i < t->count; ++i) {
      uint32_t& v = range.values[i];
      const uint16_t s1 = t->address[i].s1;
      if (s1 == dword(kMcSeqMisc1)) {
        v = (v & ~0x7u) | 0x7u;
      } else if (s1 == dword(kMcSeqWrCtlD0) || s1 == dword(kMcSeqWrCtlD1)) {
        v = (v & 0xFFFF0F00u) | 0xD0DDu;
      } else if (s1 == dword(kMcSeqWrCtl2)) {
        v = 0;
      } else if (s1 == dword(kMcSeqCasTiming)) {
        v = (v & 0xFFE0FE0Fu) | (low ? 0x000C0140u : 0x000C0150u);
      } else if (s1 == dword(kMcSeqMiscTiming)) {
        v = (v & 0xFFFFFFE0u) | (low ? 0x30u : 0x35u);
      }
    }
  }
}

// Step 5. Every added register is checked for room before it is added (Dpm.md section 7: the intent of the drivers' bound checks).
McRegisterStatus add_special_registers(const McLiveRegisters& live, uint32_t bios_count, McRegisterTable* t) {
  const bool gddr5 = is_gddr5(live.mc_seq_misc0);
  auto add = [t](uint16_t s0, uint16_t s1) -> int32_t {
    if (t->count >= kMcRegisterArray) [[unlikely]] return -1;
    t->address[t->count] = {s0, s1};
    return static_cast<int32_t>(t->count++);
  };
  for (uint32_t i = 0; i < bios_count; ++i) {
    const uint16_t s1 = t->address[i].s1;
    if (s1 == dword(kMcSeqMisc1)) {
      const int32_t emrs = add(dword(0x2A84), dword(kMcPmgCmdEmrs));
      if (emrs < 0) [[unlikely]] return McRegisterStatus::TooManyRegisters;
      const int32_t mrs = add(dword(0x2A88), dword(kMcPmgCmdMrs));
      if (mrs < 0) [[unlikely]] return McRegisterStatus::TooManyRegisters;
      int32_t autocmd = -1;
      if (!gddr5) {
        autocmd = add(dword(kMcPmgAutoCmd), dword(kMcPmgAutoCmd));
        if (autocmd < 0) [[unlikely]] return McRegisterStatus::TooManyRegisters;
      }
      for (uint32_t r = 0; r < t->range_count; ++r) {
        uint32_t* v = t->ranges[r].values;
        const uint32_t misc1 = v[i];
        v[emrs] = (live.pmg_cmd_emrs & 0xFFFF0000u) | (misc1 >> 16);
        v[mrs] = (live.pmg_cmd_mrs & 0xFFFF0000u) | (misc1 & 0xFFFFu) | (gddr5 ? 0u : 0x100u);
        if (autocmd >= 0) v[autocmd] = misc1 >> 16;
      }
    } else if (s1 == dword(kMcSeqReserveM)) {
      const int32_t mrs1 = add(dword(0x2B48), dword(kMcPmgCmdMrs1));
      if (mrs1 < 0) [[unlikely]] return McRegisterStatus::TooManyRegisters;
      for (uint32_t r = 0; r < t->range_count; ++r) {
        uint32_t* v = t->ranges[r].values;
        v[mrs1] = (live.pmg_cmd_mrs1 & 0xFFFF0000u) | (v[i] & 0xFFFFu);
      }
    }
  }
  return McRegisterStatus::Ok;
}

void put_be16(ByteView out, uint32_t at, uint32_t value) {
  out[at] = static_cast<uint8_t>(value >> 8);
  out[at + 1] = static_cast<uint8_t>(value);
}
void put_be32(ByteView out, uint32_t at, uint32_t value) {
  put_be16(out, at, value >> 16);
  put_be16(out, at + 2, value);
}

// `last`, the reserved bytes and the address pairs of the valid registers in order.
void encode_addresses(const McRegisterTable& t, ByteView out) {
  out[sil::kLast] = static_cast<uint8_t>(t.valid_count());
  for (uint32_t k = 0; k < sil::kReservedElements; ++k) out[sil::kReserved + k] = 0;
  uint32_t n = 0;
  for (uint32_t i = 0; i < t.count; ++i) {
    if ((t.valid_mask >> i & 1u) == 0) continue;
    const uint32_t at = sil::kAddress + n * sil::kAddressStride;
    put_be16(out, at + sia::kS0, t.address[i].s0);
    put_be16(out, at + sia::kS1, t.address[i].s1);
    ++n;
  }
  for (; n < kMcRegisterArray; ++n) put_be32(out, sil::kAddress + n * sil::kAddressStride, 0);
}

// One set: the values of the valid registers of a range, in the order of the addresses, the rest 0.
void encode_set(const McRegisterTable& t, uint32_t range, ByteView set) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < t.count; ++i) {
    if ((t.valid_mask >> i & 1u) == 0) continue;
    put_be32(set, 4 * n, t.ranges[range].values[i]);
    ++n;
  }
  for (; n < kMcRegisterArray; ++n) put_be32(set, 4 * n, 0);
}

McRegisterStatus table_address(AmdSiSmc& smc, Generation generation, uint32_t bytes, uint32_t* address) {
  uint32_t a = 0;
  const SmcStatus s = generation == Generation::Gfx6 ? smc.header_address(SmcHeaderField::McRegisterTable, &a)
                                                     : smc.smu7_header_word(Smu7HeaderField::McRegisterTable, &a);
  if (s != SmcStatus::Ok) [[unlikely]] return McRegisterStatus::SmcFailed;
  const uint32_t limit = smc.ram_limit();
  if (a == 0 || (a & 3) != 0 || a > limit || limit - a < bytes) [[unlikely]] return McRegisterStatus::NoFirmwareTable;
  *address = a;
  return McRegisterStatus::Ok;
}

bool level_clocks_fit(const SiMcSlotClocks& c) { return c.level_count <= kSiMcLevelSlots; }

}  // namespace

const char* mc_register_status_name(McRegisterStatus status) {
  switch (status) {
    case McRegisterStatus::Ok: return "ok";
    case McRegisterStatus::NoBiosTable: return "no BIOS MC register table";
    case McRegisterStatus::NoMemory: return "no memory";
    case McRegisterStatus::TooManyRegisters: return "too many registers";
    case McRegisterStatus::TooManyRanges: return "too many ranges";
    case McRegisterStatus::NoRanges: return "no ranges";
    case McRegisterStatus::TooManyLevels: return "too many levels";
    case McRegisterStatus::BadOutput: return "bad output size";
    case McRegisterStatus::SmcFailed: return "SMC failed";
    case McRegisterStatus::NoFirmwareTable: return "no firmware table";
    case McRegisterStatus::NoRegisterSpace: return "no MC_SEQ_IO_DEBUG space";
  }
  return "unknown";
}

uint32_t McRegisterTable::range_for(uint32_t mclk_10khz) const {
  if (range_count == 0) [[unlikely]] return 0;
  for (uint32_t r = 0; r < range_count; ++r) {
    if (mclk_10khz <= ranges[r].max_mclk_10khz) return r;
  }
  return range_count - 1;
}

void mc_copy_shadow_registers(AmdSiRegisterAccess& access, Generation generation) {
  for (const ShadowPair& p : kShadows) access.write(p.shadow, access.read(p.live));
  if (generation == Generation::Gfx7) {
    for (const ShadowPair& p : kShadowsGfx7) access.write(p.shadow, access.read(p.live));
  }
}

McLiveRegisters mc_read_live_registers(AmdSiRegisterAccess& access) {
  McLiveRegisters live;
  live.mc_seq_misc0 = access.read(kMcSeqMisc0);
  live.pmg_cmd_emrs = access.read(kMcPmgCmdEmrs);
  live.pmg_cmd_mrs = access.read(kMcPmgCmdMrs);
  live.pmg_cmd_mrs1 = access.read(kMcPmgCmdMrs1);
  return live;
}

bool ci_mc_sequencer_patch_applies(const McBoard& board, uint32_t mc_seq_misc0) {
  const bool device = board.device_id == 0x67B0 || board.device_id == 0x67B1;
  return board.generation == Generation::Gfx7 && device && board.revision == 0 && ((mc_seq_misc0 >> 8) & 0xF) == 3;
}

McRegisterStatus mc_build_register_table(const McBoard& board, const amd_atom::AtomMcRegisterTable& bios, const McLiveRegisters& live,
                                         McRegisterTable* out) {
  *out = McRegisterTable{};
  // Step 3.
  if (bios.register_count > kMcRegisterArray) [[unlikely]] return McRegisterStatus::TooManyRegisters;
  if (bios.range_count > kMcAcTimingEntries) [[unlikely]] return McRegisterStatus::TooManyRanges;
  if (bios.range_count == 0) [[unlikely]] return McRegisterStatus::NoRanges;
  McRegisterTable t;
  t.count = bios.register_count;
  t.range_count = bios.range_count;
  // Step 4.
  for (uint32_t i = 0; i < t.count; ++i) {
    const uint16_t index = bios.registers[i].index;
    t.address[i] = {shadow_of(board.generation, index), index};
  }
  for (uint32_t r = 0; r < t.range_count; ++r) {
    t.ranges[r].max_mclk_10khz = bios.ranges[r].max_mclk_10khz;
    for (uint32_t i = 0; i < t.count; ++i) t.ranges[r].values[i] = bios.ranges[r].values[i];
  }
  // 5.6: the Hawaii patch runs before the special registers, so they see the patched MC_SEQ_MISC1.
  if (ci_mc_sequencer_patch_applies(board, live.mc_seq_misc0)) apply_sequencer_patch(&t);
  // Step 5.
  if (const McRegisterStatus s = add_special_registers(live, bios.register_count, &t); s != McRegisterStatus::Ok) [[unlikely]] return s;
  // Step 6.
  uint32_t mask = 0;
  for (uint32_t r = 1; r < t.range_count; ++r) {
    for (uint32_t i = 0; i < t.count; ++i) mask |= uint32_t{t.ranges[r].values[i] != t.ranges[r - 1].values[i]} << i;
  }
  t.valid_mask = mask;
  *out = t;
  return McRegisterStatus::Ok;
}

McRegisterStatus mc_prepare_register_table(AmdSiRegisterAccess& access, const amd_atom::AmdAtomImage& image, const McBoard& board,
                                           allocators::IAllocator& allocator, McRegisterTable* out) {
  *out = McRegisterTable{};
  UniquePointer<amd_atom::AtomMcRegisterTable> bios = UniquePointer<amd_atom::AtomMcRegisterTable>::make(allocator);
  if (!bios) [[unlikely]] return McRegisterStatus::NoMemory;
  mc_copy_shadow_registers(access, board.generation);
  if (amd_atom::read_mc_register_table(image, access.read(kBiosScratch4), bios.get()) != amd_atom::AtomError::None) [[unlikely]] {
    return McRegisterStatus::NoBiosTable;
  }
  const McLiveRegisters live = mc_read_live_registers(access);
  if (const McRegisterStatus s = mc_build_register_table(board, *bios, live, out); s != McRegisterStatus::Ok) [[unlikely]] return s;
  if (ci_mc_sequencer_patch_applies(board, live.mc_seq_misc0)) {
    // MC_SEQ_IO_DEBUG_INDEX = 3, then DATA bits 18:16 = 1, under the pair's lock.
    if (!access.indirect_update(IndirectSpace::McIoDebug, kHawaiiIoDebugIndex, 0x7u << 16, 1u << 16)) [[unlikely]] {
      return McRegisterStatus::NoRegisterSpace;
    }
  }
  return McRegisterStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// GFX6

McRegisterStatus si_mc_encode(const McRegisterTable& t, const SiMcSlotClocks& c, ByteView out) {
  if (out.size() != kSiMcTableBytes) [[unlikely]] return McRegisterStatus::BadOutput;
  if (!level_clocks_fit(c)) [[unlikely]] return McRegisterStatus::TooManyLevels;
  encode_addresses(t, out);
  auto slot = [&](uint32_t s) { return out.subview(sil::kData + s * sil::kDataStride, sil::kDataStride); };
  encode_set(t, t.range_for(c.initial_mclk_10khz), slot(kSiMcInitialSlot));
  encode_set(t, 0, slot(kSiMcAcpiSlot));
  encode_set(t, c.ulv ? t.range_for(c.ulv_mclk_10khz) : 0, slot(kSiMcUlvSlot));
  for (uint32_t i = 0; i < kSiMcLevelSlots; ++i) {
    const ByteView s = slot(kSiMcFirstLevelSlot + i);
    if (i < c.level_count) {
      encode_set(t, t.range_for(c.level_mclk_10khz[i]), s);
    } else {
      s.fill(0);
    }
  }
  return McRegisterStatus::Ok;
}

McRegisterStatus si_mc_upload(AmdSiSmc& smc, const McRegisterTable& t, const SiMcSlotClocks& c) {
  uint8_t bytes[kSiMcTableBytes];
  const ByteView view(bytes, sizeof(bytes));
  if (const McRegisterStatus s = si_mc_encode(t, c, view); s != McRegisterStatus::Ok) [[unlikely]] return s;
  uint32_t table = 0, soft = 0;
  if (const McRegisterStatus s = table_address(smc, Generation::Gfx6, kSiMcTableBytes, &table); s != McRegisterStatus::Ok) [[unlikely]] return s;
  if (smc.header_address(SmcHeaderField::SoftRegisters, &soft) != SmcStatus::Ok) [[unlikely]] return McRegisterStatus::SmcFailed;
  const uint32_t limit = smc.ram_limit();
  if (soft == 0 || (soft & 3) != 0 || soft > limit || limit - soft < kSiSoftRegisterSeqIndex + 4) [[unlikely]] {
    return McRegisterStatus::NoFirmwareTable;
  }
  if (smc.write_ram_word(soft + kSiSoftRegisterSeqIndex, 1) != SmcStatus::Ok) [[unlikely]] return McRegisterStatus::SmcFailed;
  if (smc.write_ram(table, ConstByteView(bytes, sizeof(bytes))) != SmcStatus::Ok) [[unlikely]] return McRegisterStatus::SmcFailed;
  return McRegisterStatus::Ok;
}

McRegisterStatus si_mc_update_levels(AmdSiSmc& smc, const McRegisterTable& t, const SiMcSlotClocks& c) {
  if (!level_clocks_fit(c)) [[unlikely]] return McRegisterStatus::TooManyLevels;
  if (c.level_count == 0) return McRegisterStatus::Ok;
  uint32_t table = 0;
  if (const McRegisterStatus s = table_address(smc, Generation::Gfx6, kSiMcTableBytes, &table); s != McRegisterStatus::Ok) [[unlikely]] return s;
  uint8_t bytes[kSiMcLevelSlots * sil::kDataStride];
  const ByteView view(bytes, c.level_count * sil::kDataStride);
  for (uint32_t i = 0; i < c.level_count; ++i) {
    encode_set(t, t.range_for(c.level_mclk_10khz[i]), view.subview(i * sil::kDataStride, sil::kDataStride));
  }
  const uint32_t at = table + sil::kData + kSiMcFirstLevelSlot * sil::kDataStride;
  if (smc.write_ram(at, ConstByteView(bytes, view.size())) != SmcStatus::Ok) [[unlikely]] return McRegisterStatus::SmcFailed;
  return McRegisterStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// GFX7

McRegisterStatus ci_mc_encode(const McRegisterTable& t, const CiMcLevelClocks& levels, ByteView out) {
  if (out.size() != kCiMcTableBytes) [[unlikely]] return McRegisterStatus::BadOutput;
  if (levels.count > kCiMcSets) [[unlikely]] return McRegisterStatus::TooManyLevels;
  encode_addresses(t, out);
  for (uint32_t i = 0; i < kCiMcSets; ++i) {
    const ByteView set = out.subview(cil::kData + i * cil::kDataStride, cil::kDataStride);
    if (i < levels.count) {
      encode_set(t, t.range_for(levels.mclk_10khz[i]), set);
    } else {
      set.fill(0);
    }
  }
  return McRegisterStatus::Ok;
}

McRegisterStatus ci_mc_upload(AmdSiSmc& smc, const McRegisterTable& t, const CiMcLevelClocks& levels) {
  uint8_t bytes[kCiMcTableBytes];
  if (const McRegisterStatus s = ci_mc_encode(t, levels, ByteView(bytes, sizeof(bytes))); s != McRegisterStatus::Ok) [[unlikely]] return s;
  uint32_t table = 0;
  if (const McRegisterStatus s = table_address(smc, Generation::Gfx7, kCiMcTableBytes, &table); s != McRegisterStatus::Ok) [[unlikely]] return s;
  if (smc.write_ram(table, ConstByteView(bytes, sizeof(bytes))) != SmcStatus::Ok) [[unlikely]] return McRegisterStatus::SmcFailed;
  return McRegisterStatus::Ok;
}

McRegisterStatus ci_mc_update_sets(AmdSiSmc& smc, const McRegisterTable& t, const CiMcLevelClocks& levels) {
  if (levels.count > kCiMcSets) [[unlikely]] return McRegisterStatus::TooManyLevels;
  if (levels.count == 0) return McRegisterStatus::Ok;
  uint32_t table = 0;
  if (const McRegisterStatus s = table_address(smc, Generation::Gfx7, kCiMcTableBytes, &table); s != McRegisterStatus::Ok) [[unlikely]] return s;
  uint8_t bytes[kCiMcSets * cil::kDataStride];
  const ByteView view(bytes, levels.count * cil::kDataStride);
  for (uint32_t i = 0; i < levels.count; ++i) {
    encode_set(t, t.range_for(levels.mclk_10khz[i]), view.subview(i * cil::kDataStride, cil::kDataStride));
  }
  if (smc.write_ram(table + cil::kData, ConstByteView(bytes, view.size())) != SmcStatus::Ok) [[unlikely]] return McRegisterStatus::SmcFailed;
  return McRegisterStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The arbiter sets

bool mc_copy_and_switch_arbiter_set(AmdSiRegisterAccess& access, uint8_t from, uint8_t to) {
  // The same offsets on GFX6 and GFX7 (MC_ARB_DRAM_TIMING / _2 are in both register tables; the other sets from the reference drivers).
  constexpr uint32_t kMcCgConfig = 0x25BC, kMcCgConfigSwitch = 0xF, kMcArbCg = 0x27E8;
  constexpr driver::RegisterField kMcArbCgReq{0, 8};
  constexpr uint32_t kTiming[4] = {reg::gfx6::kMcArbDramTiming, 0x27F0, 0x27F4, 0x27F8};
  constexpr uint32_t kTiming2[4] = {reg::gfx6::kMcArbDramTiming2, 0x27FC, 0x2800, 0x2804};
  constexpr driver::RegisterField kBurst[4] = {reg::gfx6::kMcArbBurstTime_State0, reg::gfx6::kMcArbBurstTime_State1,
                                               reg::gfx6::kMcArbBurstTime_State2, reg::gfx6::kMcArbBurstTime_State3};
  static_assert(reg::gfx6::kMcArbDramTiming == reg::gfx7::kMcArbDramTiming && reg::gfx6::kMcArbBurstTime == reg::gfx7::kMcArbBurstTime);
  const uint32_t f = static_cast<uint32_t>(from) - kMcArbFreqF0, t = static_cast<uint32_t>(to) - kMcArbFreqF0;
  if (f > 3 || t > 3) [[unlikely]] return false;
  const uint32_t timing = access.read(kTiming[f]);
  const uint32_t timing2 = access.read(kTiming2[f]);
  const uint32_t burst = kBurst[f].take(access.read(reg::gfx6::kMcArbBurstTime));
  access.write(kTiming[t], timing);
  access.write(kTiming2[t], timing2);
  (void)access.update(reg::gfx6::kMcArbBurstTime, kBurst[t].mask(), kBurst[t].place(burst));
  access.write(kMcCgConfig, access.read(kMcCgConfig) | kMcCgConfigSwitch);
  (void)access.update(kMcArbCg, kMcArbCgReq.mask(), kMcArbCgReq.place(to));
  return true;
}

}  // namespace hardware::amd_si
