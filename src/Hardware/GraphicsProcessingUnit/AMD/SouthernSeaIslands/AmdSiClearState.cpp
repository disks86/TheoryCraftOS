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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiClearState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiContextState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;

constexpr uint32_t kContextControlNoLoad = 0x80000000u;
// 7.12: SET_CONTEXT_REG index 0x316 (byte offset 0x28C58) with VGT_VERTEX_REUSE_BLOCK_CNTL = 14, VGT_OUT_DEALLOC_CNTL = 16.
constexpr uint32_t kVgtReuseOffset = 0x28000 + 4 * 0x316;
constexpr uint32_t kVgtReuseValues[2] = {0x0000000E, 0x00000010};

struct List {
  ArrayView<const tables::ContextRun> runs;
  ArrayView<const uint32_t> values;
};

List clear_list(Generation generation) {
  if (generation == Generation::Gfx6) return {tables::kClearStateGfx6Runs, tables::kClearStateGfx6Values};
  return {tables::kClearStateGfx7Runs, tables::kClearStateGfx7Values};
}

List default_list(Generation generation) {
  if (generation == Generation::Gfx6) return {tables::kDefaultStateGfx6Runs, tables::kDefaultStateGfx6Values};
  return {tables::kDefaultStateGfx7Runs, tables::kDefaultStateGfx7Values};
}

void emit_list(AmdSiPm4Writer& writer, const List& list) {
  for (const tables::ContextRun& run : list.runs) writer.set_registers(RegisterRange::Context, run.offset, list.values.subview(run.first, run.count));
}

// Words of the SET_CONTEXT_REG packets of a list: a header and an index word per run.
uint32_t list_words(const List& list) { return static_cast<uint32_t>(list.values.size() + 2 * list.runs.size()); }

void emit_raster_config(AmdSiPm4Writer& writer, Chip chip) {
  const RasterConfigDefault raster = default_raster_config(chip);
  if (chip_info(chip).generation == Generation::Gfx6) {
    writer.set_register(RegisterRange::Context, g6::kPaScRasterConfig, raster.config);
    return;
  }
  const uint32_t values[2] = {raster.config, raster.config_1};
  writer.set_registers(RegisterRange::Context, g6::kPaScRasterConfig, values);
}

}  // namespace

RasterConfigDefault default_raster_config(Chip chip) {
  switch (chip) {
    case Chip::CapeVerde: return {0x0000124A, 0};
    case Chip::Oland: return {0x00000082, 0};
    case Chip::Bonaire: return {0x16000012, 0};
    case Chip::Tahiti:
    case Chip::Pitcairn: return {0x2A00126A, 0};
    case Chip::Hawaii: return {0x3A00161A, 0x0000002E};
    case Chip::Hainan:
    case Chip::Kabini:
    case Chip::Mullins:
    case Chip::Kaveri:   // the kernel's clear state: 0 (Mesa uses 2, section 11.3)
    case Chip::Count: break;
  }
  return {0, 0};
}

void emit_clear_state(AmdSiPm4Writer& writer, Chip chip) {
  writer.preamble_begin_clear_state();
  writer.context_control(kContextControlNoLoad, kContextControlNoLoad);
  emit_list(writer, clear_list(writer.generation()));
  emit_raster_config(writer, chip);
  writer.preamble_end_clear_state();
  writer.clear_state();
}

uint32_t clear_state_words(Generation generation) {
  // PREAMBLE 2, CONTEXT_CONTROL 3, the extents, the raster configuration 3 (GFX6) or 4 (GFX7), PREAMBLE 2, CLEAR_STATE 2.
  return 2 + 3 + list_words(clear_list(generation)) + (generation == Generation::Gfx6 ? 3 : 4) + 2 + 2;
}

void emit_start_state(AmdSiPm4Writer& writer, Chip chip, StartStateStyle style) {
  if (style == StartStateStyle::Amdgpu) {
    emit_clear_state(writer, chip);
  } else {
    writer.preamble_begin_clear_state();
    if (writer.generation() == Generation::Gfx7) writer.context_control(kContextControlNoLoad, kContextControlNoLoad);
    emit_list(writer, default_list(writer.generation()));
    writer.preamble_end_clear_state();
    writer.clear_state();
  }
  writer.set_registers(RegisterRange::Context, kVgtReuseOffset, kVgtReuseValues);
}

uint32_t start_state_words(Generation generation, StartStateStyle style) {
  if (style == StartStateStyle::Amdgpu) return clear_state_words(generation) + 4;
  return 2 + (generation == Generation::Gfx7 ? 3 : 0) + list_words(default_list(generation)) + 2 + 2 + 4;
}

}  // namespace hardware::amd_si
