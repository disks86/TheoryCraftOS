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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_icl {
namespace {

using intel_mem::MemStatus;
namespace cmd = intel_mem::cmd;

constexpr uint32_t bit(uint32_t n) { return 1u << n; }

// 16.1.
constexpr IclWorkaround kGt[] = {
    {kMcrSelector, kMcrSliceSubsliceMask, 0, kWaSteering, "default steering"},
    {0x4B80, 0x300Fu, bit(12) | bit(0), 0, "WaModifyGamTlbPartitioning"},
    {0xB43C, 0, bit(7) | bit(9), 0, "Wa_1405766107"},
    {0x4080, 0, bit(7), 0, "Wa_220166154"},
    {0x4AB8, 0, bit(31), 0, "Wa_1406463099"},
    {0x9434, 0, bit(3) | bit(8), 0, "Wa_1408615072, Wa_1407596294"},
    {0x94E4, 0, bit(5), 0, "Wa_1407352427"},
    {0x9524, 0, bit(16), kWaMulticast, "Wa_1406680159"},
    {0x94D4, 0, bit(16) | bit(17), kWa1607087056, "Wa_1607087056"},
    {0x9550, bit(9), 0, kWaMulticast, "DFR enable"},
};

// 16.2, render engine.
constexpr IclWorkaround kRender[] = {
    {0x2090, 0, bit(5), kWaMasked, "AA line quality"},
    {0xB004, 0, 0x0FC00000u, 0, "Wa_1405543622"},
    {0xB004, 0x7Fu, bit(0), 0, "Wa_1604223664"},
    {0xB404, 0xFE0u, bit(5), 0, "Wa_1604223664"},
    {0xB118, 0, bit(6), kWaMulticast, "Wa_1405733216"},
    {0xB000, 0, bit(30), 0, "Wa_1606682166"},
    {0xB140, bit(19), 0, kWaMulticast, "Wa_1409178092"},
    {0x20D4, 0, bit(7), kWaMasked, "32 clip/cull plane mode"},
    {0x20A0, 0, bit(19), 0, "Wa_1408767742, Wa_1605460711"},
    {0x20EC, 0, bit(1), kWaMasked, "Wa_22010271021"},
    {0x20E0, 0, bit(14), kWaMasked, "per-context preemption control"},
    {0xE18C, 0, bit(0), kWaMasked | kWaMulticast, "sampler state base override"},
};

// 16.3, render contexts. A full-register write clears everything.
constexpr IclWorkaround kContext[] = {
    {0x7034, 0xFFFFFFFFu, 0x00000200u, 0, "Wa_1406697149"},
    {0xE5F4, 0, bit(4), kWaMasked | kWaMulticast, "WaForceEnableNonCoherent"},
    {0xE420, 0, bit(4), kWaMasked | kWaMulticast | kWaNoVerify, "float blend optimisation"},
    {0x2580, 0x6u, 0x2u, kWaMasked, "WaDisableGPGPUMidThreadPreemption"},
    {0xE18C, 0, bit(5), kWaMasked | kWaMulticast, "headerless sampler messages"},
    {0x7020, 0xFFFFFFFFu, 0xFFFFFFFEu, 0, "Wa_1604278689"},
    {0x7024, 0xFFFFFFFFu, 0xFFFFFFFFu, 0, "Wa_1604278689"},
    {0xE48C, 0, bit(7), kWaMasked | kWaMulticast, "Wa_1406306137"},
    {0x7000, 0, bit(15), kWaMasked | kWaEhlJslOnly, "disable repacking for compression"},
};

// 9.4: the listed indices; everything else is index 1.
struct MocsRow {
  uint8_t index;
  uint32_t control;
  uint16_t l3cc;
};
constexpr MocsRow kMocs[] = {
    {0, 0x00000005, 0x0010},  {1, 0x00000000, 0x0030},  {2, 0x00000037, 0x0030},  {3, 0x00000005, 0x0010},
    {4, 0x00000005, 0x0030},  {5, 0x00000037, 0x0010},  {6, 0x00000017, 0x0010},  {7, 0x00000017, 0x0030},
    {8, 0x00000027, 0x0010},  {9, 0x00000027, 0x0030},  {10, 0x00000077, 0x0010}, {11, 0x00000077, 0x0030},
    {12, 0x00000057, 0x0010}, {13, 0x00000057, 0x0030}, {14, 0x00000067, 0x0010}, {15, 0x00000067, 0x0030},
    {16, 0x00004005, 0x0010}, {17, 0x00004005, 0x0030}, {18, 0x00060037, 0x0030}, {19, 0x00000737, 0x0030},
    {20, 0x00000337, 0x0030}, {21, 0x00000137, 0x0030}, {22, 0x000003B7, 0x0030}, {23, 0x000007B7, 0x0030},
    {62, 0x00000037, 0x0010}, {63, 0x00000037, 0x0010},
};

uint32_t row_mask(const IclWorkaround& row) { return row.clear | row.set; }

}  // namespace

ArrayView<const IclWorkaround> gt_workarounds() { return ArrayView<const IclWorkaround>(kGt); }
ArrayView<const IclWorkaround> render_workarounds() { return ArrayView<const IclWorkaround>(kRender); }
ArrayView<const IclWorkaround> context_workarounds() { return ArrayView<const IclWorkaround>(kContext); }

bool workaround_applies(const IclWorkaround& row, const IclDevice& device) {
  if ((row.flags & kWaEhlJslOnly) && device.platform() == IclPlatform::IceLake) return false;
  if ((row.flags & kWa1607087056) && !needs_wa_1607087056(device.platform(), device.stepping)) return false;
  return true;
}

bool whitelist_slot(const WhitelistEntry& entry, uint32_t* value) {
  uint32_t range = 0;
  switch (entry.registers) {
    case 1: range = 0; break;
    case 4: range = 1; break;
    case 16: range = 2; break;
    case 64: range = 3; break;
    default: return false;
  }
  if ((entry.offset & 3u) != 0 || entry.offset > 0x03FFFFFCu || static_cast<uint32_t>(entry.access) > 2) [[unlikely]] return false;
  *value = entry.offset | (static_cast<uint32_t>(entry.access) << 28) | range;
  return true;
}

uint32_t engine_whitelist(IclEngine engine, WhitelistEntry (&out)[kWhitelistSlots]) {
  const uint32_t base = engine_info(engine).base;
  uint32_t n = 0;
  switch (engine) {
    case IclEngine::Rcs0:
      out[n++] = {0xE194, WhitelistAccess::ReadWrite, 1};   // HALF_SLICE_CHICKEN7
      out[n++] = {0xE18C, WhitelistAccess::ReadWrite, 1};   // SAMPLER_MODE
      out[n++] = {0x731C, WhitelistAccess::ReadWrite, 1};   // SLICE_COMMON_ECO_CHICKEN1
      out[n++] = {0x2348, WhitelistAccess::ReadOnly, 4};    // PS_INVOCATION_COUNT and PS_DEPTH_COUNT
      break;
    case IclEngine::Vcs0:
    case IclEngine::Vcs2:
      out[n++] = {base + 0x2000, WhitelistAccess::ReadOnly, 1};   // HuC status
      out[n++] = {base + 0x2014, WhitelistAccess::ReadOnly, 1};   // HuC firmware header info
      out[n++] = {base + 0x23B0, WhitelistAccess::ReadOnly, 1};   // HuC status 2
      out[n++] = {base + 0x3A8, WhitelistAccess::ReadOnly, 1};    // CTX_TIMESTAMP
      break;
    case IclEngine::Bcs0:
    case IclEngine::Vecs0:
      out[n++] = {base + 0x3A8, WhitelistAccess::ReadOnly, 1};
      break;
  }
  return n;
}

MocsEntry mocs_entry(uint32_t index) {
  for (const MocsRow& row : kMocs) {
    if (row.index == index) return MocsEntry{row.control, row.l3cc};
  }
  return MocsEntry{kMocs[1].control, kMocs[1].l3cc};
}

uint32_t mocs_table_base(IclEngine engine) {
  switch (engine) {
    case IclEngine::Rcs0: return 0xC800;
    case IclEngine::Vcs0: return 0xC900;
    case IclEngine::Vecs0: return 0xCB00;
    case IclEngine::Bcs0: return 0xCC00;
    case IclEngine::Vcs2: return 0x10000;
  }
  return 0;
}

uint32_t l3cc_register_value(uint32_t register_index) {
  const uint32_t low = mocs_entry(2 * register_index).l3cc;
  const uint32_t high = mocs_entry(2 * register_index + 1).l3cc;
  return low | (high << 16);
}

IntelIclWorkarounds::IntelIclWorkarounds(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr& mcr, const IclDevice& device,
                                         const IclTopology& topology)
    : uncore_(uncore), mcr_(mcr), device_(device), topology_(topology) {}

uint32_t IntelIclWorkarounds::expected_set(const IclWorkaround& row) const {
  if (row.flags & kWaSteering) return default_steering_subslice(topology_) << 24;
  return row.set;
}

uint32_t IntelIclWorkarounds::verify_mask(const IclWorkaround& row) {
  const uint32_t mask = row_mask(row);
  return (row.flags & kWaMasked) ? (mask & 0xFFFFu) : mask;
}

MemStatus IntelIclWorkarounds::write(uint32_t offset, uint32_t value) {
  if (!uncore_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus IntelIclWorkarounds::read(uint32_t offset, uint32_t* value) {
  const MemStatus status = mcr_.read(offset, value);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (*value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;   // no row read-modify-writes a register that may hold all-ones
  return MemStatus::Ok;
}

MemStatus IntelIclWorkarounds::apply(const IclWorkaround& row) {
  if (!workaround_applies(row, device_)) return MemStatus::Ok;
  const uint32_t set = expected_set(row);
  if (row.flags & kWaMasked) {
    const uint32_t mask = row_mask(row) & 0xFFFFu;
    return write(row.offset, (mask << 16) | (set & mask));
  }
  uint32_t value = 0;
  if (row.clear != 0xFFFFFFFFu) {
    const MemStatus status = read(row.offset, &value);
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  return write(row.offset, (value & ~row.clear) | set);
}

void IntelIclWorkarounds::check(const IclWorkaround& row, uint32_t value, WaReport* report) const {
  const uint32_t mask = verify_mask(row);
  const uint32_t expected = expected_set(row);
  ++report->checked;
  if (((value ^ expected) & mask) != 0) report->add(WaMismatch{row.offset, expected & mask, mask, value});
}

MemStatus IntelIclWorkarounds::verify(const IclWorkaround& row, WaReport* report) {
  if (!workaround_applies(row, device_) || (row.flags & kWaNoVerify)) return MemStatus::Ok;
  uint32_t value = 0;
  const MemStatus status = mcr_.read(row.offset, &value);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  check(row, value, report);
  return MemStatus::Ok;
}

MemStatus IntelIclWorkarounds::check_plain(uint32_t offset, uint32_t expected, WaReport* report) {
  uint32_t value = 0;
  const MemStatus status = mcr_.read(offset, &value);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  ++report->checked;
  if (value != expected) report->add(WaMismatch{offset, expected, 0xFFFFFFFFu, value});
  return MemStatus::Ok;
}

MemStatus IntelIclWorkarounds::apply_gt() {
  for (const IclWorkaround& row : kGt) {
    const MemStatus status = apply(row);
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  return MemStatus::Ok;
}

MemStatus IntelIclWorkarounds::program_whitelist(IclEngine engine) {
  if (!topology_.has(engine)) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t base = engine_info(engine).base;
  WhitelistEntry entries[kWhitelistSlots];
  const uint32_t count = engine_whitelist(engine, entries);
  for (uint32_t slot = 0; slot < kWhitelistSlots; ++slot) {
    uint32_t value = base + kNopid;   // unused slots: the engine's NOPID, read/write, one register
    if (slot < count && !whitelist_slot(entries[slot], &value)) [[unlikely]] return MemStatus::BadArgument;
    const MemStatus status = write(base + kWhitelistSlotBase + 4 * slot, value);
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  return MemStatus::Ok;
}

MemStatus IntelIclWorkarounds::program_mocs(IclEngine engine) {
  if (!topology_.has(engine)) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t base = mocs_table_base(engine);
  for (uint32_t index = 0; index < kMocsEntries; ++index) {
    const MemStatus status = write(base + 4 * index, mocs_entry(index).control);
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  return MemStatus::Ok;
}

MemStatus IntelIclWorkarounds::program_l3cc() {
  for (uint32_t i = 0; i < kL3ccRegisters; ++i) {
    const MemStatus status = write(kL3ccBase + 4 * i, l3cc_register_value(i));
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  return MemStatus::Ok;
}

MemStatus IntelIclWorkarounds::apply_engine_lists(IclEngine engine) {
  if (!topology_.has(engine)) [[unlikely]] return MemStatus::Unsupported;
  if (engine == IclEngine::Rcs0) {
    for (const IclWorkaround& row : kRender) {
      const MemStatus status = apply(row);
      if (status != MemStatus::Ok) [[unlikely]] return status;
    }
  }
  return program_whitelist(engine);
}

MemStatus IntelIclWorkarounds::apply_engine(IclEngine engine) {
  MemStatus status = apply_engine_lists(engine);
  if (status == MemStatus::Ok) status = program_mocs(engine);
  return status;
}

MemStatus IntelIclWorkarounds::verify_gt(WaReport* report) {
  for (const IclWorkaround& row : kGt) {
    const MemStatus status = verify(row, report);
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  return report->mismatches ? MemStatus::Invalid : MemStatus::Ok;
}

MemStatus IntelIclWorkarounds::verify_engine(IclEngine engine, WaReport* report) {
  if (!topology_.has(engine)) [[unlikely]] return MemStatus::Unsupported;
  if (engine == IclEngine::Rcs0) {
    for (const IclWorkaround& row : kRender) {
      const MemStatus status = verify(row, report);
      if (status != MemStatus::Ok) [[unlikely]] return status;
    }
  }
  const uint32_t base = engine_info(engine).base;
  WhitelistEntry entries[kWhitelistSlots];
  const uint32_t count = engine_whitelist(engine, entries);
  for (uint32_t slot = 0; slot < kWhitelistSlots; ++slot) {
    uint32_t value = base + kNopid;
    if (slot < count && !whitelist_slot(entries[slot], &value)) [[unlikely]] return MemStatus::BadArgument;
    const MemStatus status = check_plain(base + kWhitelistSlotBase + 4 * slot, value, report);
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  const uint32_t mocs = mocs_table_base(engine);
  for (uint32_t index = 0; index < kMocsEntries; ++index) {
    const MemStatus status = check_plain(mocs + 4 * index, mocs_entry(index).control, report);
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  return report->mismatches ? MemStatus::Invalid : MemStatus::Ok;
}

MemStatus IntelIclWorkarounds::verify_l3cc(WaReport* report) {
  for (uint32_t i = 0; i < kL3ccRegisters; ++i) {
    const MemStatus status = check_plain(kL3ccBase + 4 * i, l3cc_register_value(i), report);
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  return report->mismatches ? MemStatus::Invalid : MemStatus::Ok;
}

uint32_t IntelIclWorkarounds::context_workaround_dwords(const IclDevice& device) {
  uint32_t rows = 0;
  for (const IclWorkaround& row : kContext) rows += workaround_applies(row, device) ? 1u : 0u;
  const uint32_t pc = intel_mem::IntelMemCommands::pipe_control_dwords(1100);
  return pc + 1 + 2 * rows + 1 + pc;
}

MemStatus IntelIclWorkarounds::emit_context_workarounds(intel_mem::IntelMemCommandWriter& writer) const {
  if (!writer.room(context_workaround_dwords(device_))) [[unlikely]] {
    writer.fail();
    return MemStatus::NoSpace;
  }
  intel_mem::RegisterWrite writes[sizeof(kContext) / sizeof(kContext[0])];
  uint32_t count = 0;
  for (const IclWorkaround& row : kContext) {
    if (!workaround_applies(row, device_)) continue;
    const uint32_t mask = row_mask(row);
    // Masked registers carry their enable bits; the others are whole-register values.
    const uint32_t value = (row.flags & kWaMasked) ? (((mask & 0xFFFFu) << 16) | (row.set & mask)) : row.set;
    writes[count++] = intel_mem::RegisterWrite{row.offset, value};
  }
  const intel_mem::IntelMemCommands commands(1100);
  MemStatus status = emit_render_invalidate(writer);
  if (status == MemStatus::Ok) status = commands.load_register_imm(writer, ArrayView<const intel_mem::RegisterWrite>(writes, count));
  if (status == MemStatus::Ok) status = commands.noop(writer);
  if (status == MemStatus::Ok) status = emit_render_invalidate(writer);
  return status;
}

uint32_t render_invalidate_flags() {
  return cmd::kPipeControlCsStall | cmd::kPipeControlCommandCacheInvalidate | cmd::kPipeControlTlbInvalidate |
         cmd::kPipeControlInstructionCacheInvalidate | cmd::kPipeControlTextureCacheInvalidate | cmd::kPipeControlVfCacheInvalidate |
         cmd::kPipeControlConstCacheInvalidate | cmd::kPipeControlStateCacheInvalidate | cmd::kPipeControlQwWrite |
         cmd::kPipeControlStoreDataIndex;
}

uint32_t render_flush_flags() {
  return cmd::kPipeControlCsStall | cmd::kPipeControlTileCacheFlush | cmd::kPipeControlRenderTargetCacheFlush |
         cmd::kPipeControlDepthCacheFlush | cmd::kPipeControlDcFlushEnable | cmd::kPipeControlFlushEnable | cmd::kPipeControlQwWrite |
         cmd::kPipeControlStoreDataIndex;
}

MemStatus emit_render_invalidate(intel_mem::IntelMemCommandWriter& writer) {
  const intel_mem::IntelMemCommands commands(1100);
  return commands.pipe_control(writer, render_invalidate_flags(), kPphwspScratch, 0, false);
}

MemStatus emit_render_flush(intel_mem::IntelMemCommandWriter& writer) {
  const intel_mem::IntelMemCommands commands(1100);
  return commands.pipe_control(writer, render_flush_flags(), kPphwspScratch, 0, false);
}

}  // namespace hardware::intel_icl
