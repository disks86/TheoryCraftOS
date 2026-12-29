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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiClearState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiStateRegisters.hpp"

namespace hardware::amd_si {

namespace {

namespace s6 = state::gfx6;
namespace s7 = state::gfx7;
namespace en = state::enums;
namespace r6 = reg::gfx6;
namespace r7 = reg::gfx7;

// Context registers sit at the same offsets with the same fields in both generations (the companion's "6,7" rows).
static_assert(s6::kDbZInfo == s7::kDbZInfo && s6::kCbColor0Base == s7::kCbColor0Base && s6::kVgtShaderStagesEn == s7::kVgtShaderStagesEn);
static_assert(s6::kSpiShaderPgmLoPs == 0xB020 && s6::kSpiShaderPgmLoVs == 0xB120 && s6::kSpiShaderPgmLoGs == 0xB220 &&
              s6::kSpiShaderPgmLoEs == 0xB320 && s6::kSpiShaderPgmLoHs == 0xB420 && s6::kSpiShaderPgmLoLs == 0xB520);
// RSRC2.USER_SGPR is bits 5:1 in every graphics stage of both generations.
static_assert(s6::kSpiShaderPgmRsrc2Ps_UserSgpr.shift == 1 && s6::kSpiShaderPgmRsrc2Ps_UserSgpr.bits == 5 &&
              s7::kSpiShaderPgmRsrc2Ls_UserSgpr.shift == 1 && s7::kSpiShaderPgmRsrc2Hs_UserSgpr.bits == 5);
// The DB block from DB_DEPTH_INFO to DB_DEPTH_SLICE is one run of nine registers; the CB target's two runs.
static_assert(s6::kDbDepthSlice - s6::kDbDepthInfo == 8 * 4 && s6::kDbZReadBase == s6::kDbDepthInfo + 12);
static_assert(s6::kCbColor0Attrib - s6::kCbColor0Base == 5 * 4 && s6::kCbColor0ClearWord1 - s6::kCbColor0Cmask == 5 * 4);
static_assert(s6::kCbColor1Base - s6::kCbColor0Base == kColorTargetStride);
static_assert(s6::kDbDepthClear == s6::kDbStencilClear + 4);

constexpr uint32_t kSourceDma = en::kVgtDiSourceSelect_DiSrcSelDma;
constexpr uint32_t kSourceAuto = en::kVgtDiSourceSelect_DiSrcSelAutoIndex;
constexpr uint32_t kShRegisterStart = 0xB000;
constexpr uint32_t kShRegisterEnd = 0xC000;

bool fits(const AmdSiPm4Writer& writer, uint32_t words) { return writer.ok() && writer.remaining() >= words; }

uint64_t address_limit(Generation generation) {
  return generation == Generation::Gfx7 ? kGfx7PacketAddressLimit : kGfx6PacketAddressLimit;
}

bool field_fits(driver::RegisterField field, uint64_t value) { return value <= (field.mask() >> field.shift); }

uint32_t low(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t high(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// A global register: SET_CONFIG_REG on GFX6, SET_UCONFIG_REG on GFX7.
RegisterRange global_range(Generation generation) { return generation == Generation::Gfx6 ? RegisterRange::Config : RegisterRange::Uconfig; }

bool index_aligned(uint64_t address, IndexSize size) { return (address & (size == IndexSize::U32 ? 3u : 1u)) == 0; }

bool index_buffer_ok(Chip chip, uint64_t address, IndexSize size) {
  const Generation generation = chip_info(chip).generation;
  // Section 16: on GFX6 an index buffer at address 0 is clamped wrongly.
  return index_aligned(address, size) && address < address_limit(generation) && !(generation == Generation::Gfx6 && address == 0);
}

bool sh_register_ok(uint32_t offset) { return (offset & 3) == 0 && offset >= kShRegisterStart && offset < kShRegisterEnd; }

uint32_t after_draw_words(Chip chip, const DrawOptions& options) { return chip == Chip::Hawaii && options.streamout_enabled ? 2 : 0; }

void after_draw(AmdSiPm4Writer& writer, Chip chip, const DrawOptions& options) {
  if (chip == Chip::Hawaii && options.streamout_enabled) writer.event_write(en::kVgtEventType_VgtStreamoutSync, kEventIndexOther);
}

// Consecutive context registers written as runs: one SET_CONTEXT_REG per run.
uint32_t run_words(ArrayView<const RegisterValue> values) {
  uint32_t words = 0;
  for (uint32_t i = 0; i < values.size(); ++i) {
    const bool starts = i == 0 || values[i].offset != values[i - 1].offset + 4 || values[i].range != values[i - 1].range;
    words += starts ? 3 : 1;
  }
  return words;
}

void write_runs(AmdSiPm4Writer& writer, ArrayView<const RegisterValue> values) {
  uint32_t first = 0;
  uint32_t run[32];
  while (first < values.size()) {
    uint32_t count = 1;
    while (first + count < values.size() && count < 32 && values[first + count].offset == values[first + count - 1].offset + 4 &&
           values[first + count].range == values[first].range) {
      ++count;
    }
    for (uint32_t i = 0; i < count; ++i) run[i] = values[first + i].value;
    writer.set_registers(values[first].range, values[first].offset, ArrayView<const uint32_t>(run, count));
    first += count;
  }
}

}  // namespace

const char* draw_status_name(DrawStatus status) {
  switch (status) {
    case DrawStatus::Ok: return "ok";
    case DrawStatus::BadProgram: return "bad program";
    case DrawStatus::BadArgument: return "bad argument";
    case DrawStatus::BadAddress: return "bad address";
    case DrawStatus::WrongGeneration: return "not on this generation";
    case DrawStatus::NoRoom: return "no room";
  }
  return "?";
}

// --- 11.2 ---

uint32_t stage_program_register(ShaderStage stage) {
  constexpr uint32_t kLo[kShaderStageCount] = {s6::kSpiShaderPgmLoPs, s6::kSpiShaderPgmLoVs, s6::kSpiShaderPgmLoGs,
                                               s6::kSpiShaderPgmLoEs, s6::kSpiShaderPgmLoHs, s6::kSpiShaderPgmLoLs};
  return kLo[static_cast<uint32_t>(stage) % kShaderStageCount];
}

bool default_rsrc3(ShaderStage stage, uint32_t* value) {
  switch (stage) {
    case ShaderStage::Ps:
    case ShaderStage::Ls:
    case ShaderStage::Es:
      *value = s7::kSpiShaderPgmRsrc3Ps_CuEn.place(0xFFFF) | s7::kSpiShaderPgmRsrc3Ps_WaveLimit.place(0x3F);
      return true;
    case ShaderStage::Hs:
      *value = s7::kSpiShaderPgmRsrc3Hs_WaveLimit.place(0x3F);
      return true;
    case ShaderStage::Vs:
    case ShaderStage::Gs: break;
  }
  return false;
}

DrawStatus write_stage_program(AmdSiPm4Writer& writer, ShaderStage stage, const StageProgram& program) {
  const Generation generation = writer.generation();
  if (static_cast<uint32_t>(stage) >= kShaderStageCount) [[unlikely]] return DrawStatus::BadArgument;
  const uint32_t user_sgprs = s6::kSpiShaderPgmRsrc2Ps_UserSgpr.take(program.rsrc2);
  if ((program.code_address & 0xFF) != 0 || program.code_address >= address_limit(generation) ||
      program.user_data_count > kStageUserDataCount || program.user_data_count < user_sgprs) [[unlikely]] {
    return DrawStatus::BadProgram;
  }
  if (program.write_rsrc3 && generation != Generation::Gfx7) [[unlikely]] return DrawStatus::WrongGeneration;
  const uint32_t words = 2 + 4 + program.user_data_count + (program.write_rsrc3 ? 3 : 0);
  if (!fits(writer, words)) [[unlikely]] return DrawStatus::NoRoom;
  const uint32_t lo = stage_program_register(stage);
  uint32_t values[4 + kStageUserDataCount];
  values[0] = static_cast<uint32_t>(program.code_address >> 8);
  values[1] = static_cast<uint32_t>(program.code_address >> 40) & 0xFF;
  values[2] = program.rsrc1;
  values[3] = program.rsrc2;
  for (uint32_t i = 0; i < program.user_data_count; ++i) values[4 + i] = program.user_data[i];
  writer.set_registers(RegisterRange::Sh, lo, ArrayView<const uint32_t>(values, 4 + program.user_data_count));
  if (program.write_rsrc3) writer.set_register(RegisterRange::Sh, lo - 4, program.rsrc3);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_stage_setup(AmdSiPm4Writer& writer, const StageSetup& setup) {
  constexpr uint32_t kReserved = 3;
  const bool reserved = s6::kVgtShaderStagesEn_LsEn.take(setup.shader_stages_en) == kReserved ||
                        s6::kVgtShaderStagesEn_EsEn.take(setup.shader_stages_en) == kReserved ||
                        s6::kVgtShaderStagesEn_VsEn.take(setup.shader_stages_en) == kReserved;
  // Bits above DYNAMIC_HS (8) are not fields of the register.
  if (reserved || setup.shader_stages_en >> 9 != 0) [[unlikely]] return DrawStatus::BadArgument;
  if (!fits(writer, 9)) [[unlikely]] return DrawStatus::NoRoom;
  writer.set_register(RegisterRange::Context, s6::kVgtShaderStagesEn, setup.shader_stages_en);
  writer.set_register(RegisterRange::Context, s6::kVgtGsMode, setup.gs_mode);
  writer.set_register(RegisterRange::Context, s6::kVgtTfParam, setup.tf_param);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_gs_rings(AmdSiPm4Writer& writer, const GsRings& rings) {
  const Generation generation = writer.generation();
  constexpr uint64_t kMaxRing = uint64_t{0xFFFFFFFF} << 8;
  bool bad = (rings.esgs_bytes & 0xFF) != 0 || (rings.gsvs_bytes & 0xFF) != 0 || rings.esgs_bytes > kMaxRing || rings.gsvs_bytes > kMaxRing;
  bad = bad || !field_fits(s6::kVgtEsgsRingItemsize_Itemsize, rings.esgs_itemsize) || !field_fits(s6::kVgtGsvsRingItemsize_Itemsize, rings.gsvs_itemsize);
  for (const uint32_t size : rings.gs_vert_itemsize) bad = bad || !field_fits(s6::kVgtGsVertItemsize_Itemsize, size);
  if (bad) [[unlikely]] return DrawStatus::BadArgument;
  constexpr uint32_t kWords = 2 + 2 + 4 + 4 + 6;
  if (!fits(writer, kWords)) [[unlikely]] return DrawStatus::NoRoom;
  // 11.2: the ring sizes change only after a VS partial flush and a VGT flush.
  writer.event_write(en::kVgtEventType_VsPartialFlush, kEventIndexPartialFlush);
  writer.event_write(en::kVgtEventType_VgtFlush, kEventIndexOther);
  const uint32_t sizes[2] = {static_cast<uint32_t>(rings.esgs_bytes >> 8), static_cast<uint32_t>(rings.gsvs_bytes >> 8)};
  writer.set_registers(global_range(generation), generation == Generation::Gfx6 ? s6::kVgtEsgsRingSize : s7::kVgtEsgsRingSize, sizes);
  const uint32_t items[2] = {rings.esgs_itemsize, rings.gsvs_itemsize};
  writer.set_registers(RegisterRange::Context, s6::kVgtEsgsRingItemsize, items);
  writer.set_registers(RegisterRange::Context, s6::kVgtGsVertItemsize, rings.gs_vert_itemsize);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

uint32_t default_offchip_granularity(Chip chip) {
  return chip == Chip::Hawaii ? en::kVgtHsOffchipParamOffchipGranularity_X4kDwords : en::kVgtHsOffchipParamOffchipGranularity_X8kDwords;
}

DrawStatus write_tess_rings(AmdSiPm4Writer& writer, const TessRings& rings) {
  const Generation generation = writer.generation();
  const driver::RegisterField buffering =
      generation == Generation::Gfx6 ? s6::kVgtHsOffchipParam_OffchipBuffering : s7::kVgtHsOffchipParam_OffchipBuffering;
  if ((rings.tf_ring_address & 0xFF) != 0 || rings.tf_ring_address >= address_limit(generation) ||
      (rings.tf_ring_address >> 8) > 0xFFFFFFFFu || !field_fits(s6::kVgtTfRingSize_Size, rings.tf_ring_size) ||
      !field_fits(buffering, rings.offchip_buffering) || !field_fits(s6::kVgtHsOffchipParam_OffchipGranularity, rings.offchip_granularity))
      [[unlikely]] {
    return DrawStatus::BadArgument;
  }
  const uint32_t ring_size = s6::kVgtTfRingSize_Size.place(rings.tf_ring_size);
  const uint32_t offchip = buffering.place(rings.offchip_buffering) | s6::kVgtHsOffchipParam_OffchipGranularity.place(rings.offchip_granularity);
  const uint32_t base = static_cast<uint32_t>(rings.tf_ring_address >> 8);
  const uint32_t words = 4 + (generation == Generation::Gfx6 ? 9 : 5);
  if (!fits(writer, words)) [[unlikely]] return DrawStatus::NoRoom;
  writer.event_write(en::kVgtEventType_VsPartialFlush, kEventIndexPartialFlush);
  writer.event_write(en::kVgtEventType_VgtFlush, kEventIndexOther);
  if (generation == Generation::Gfx6) {
    writer.set_register(RegisterRange::Config, s6::kVgtTfRingSize, ring_size);
    writer.set_register(RegisterRange::Config, s6::kVgtHsOffchipParam, offchip);
    writer.set_register(RegisterRange::Config, s6::kVgtTfMemoryBase, base);
  } else {
    static_assert(s7::kVgtHsOffchipParam == s7::kVgtTfRingSize + 4 && s7::kVgtTfMemoryBase == s7::kVgtTfRingSize + 8);
    const uint32_t values[3] = {ring_size, offchip, base};
    writer.set_registers(RegisterRange::Uconfig, s7::kVgtTfRingSize, values);
  }
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

// --- 11.3 ---

DrawStatus write_raster_config(AmdSiPm4Writer& writer, Chip chip, const RbConfig& rbs) {
  const ChipInfo& info = chip_info(chip);
  const uint32_t engines = info.geometry.shader_engines;
  if (engines == 0 || engines > kMaxShaderEngines) [[unlikely]] return DrawStatus::BadArgument;
  bool uniform = true;
  for (uint32_t se = 1; se < engines; ++se) uniform &= rbs.raster_config[se] == rbs.raster_config[0];
  const bool gfx7 = info.generation == Generation::Gfx7;
  const uint32_t words = (uniform ? 3 : engines * 6 + 3) + (gfx7 ? 3 : 0);
  if (!fits(writer, words)) [[unlikely]] return DrawStatus::NoRoom;
  const RegisterRange grbm_range = global_range(info.generation);
  const uint32_t grbm = gfx7 ? r7::kGrbmGfxIndex : r6::kGrbmGfxIndex;
  const uint32_t broadcast = r6::kGrbmGfxIndex_ShBroadcastWrites.place(1) | r6::kGrbmGfxIndex_InstanceBroadcastWrites.place(1);
  if (uniform) {
    writer.set_register(RegisterRange::Context, s6::kPaScRasterConfig, rbs.raster_config[0]);
  } else {
    for (uint32_t se = 0; se < engines; ++se) {
      writer.set_register(grbm_range, grbm, broadcast | se << r6::kGrbmGfxIndex_SeIndexShift);
      writer.set_register(RegisterRange::Context, s6::kPaScRasterConfig, rbs.raster_config[se]);
    }
    writer.set_register(grbm_range, grbm, broadcast | r6::kGrbmGfxIndex_SeBroadcastWrites.place(1));
  }
  if (gfx7) writer.set_register(RegisterRange::Context, s7::kPaScRasterConfig1, default_raster_config(chip).config_1);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

// --- 11.4 ---

bool valid_primitive_type(uint32_t type) {
  const bool unused = type == en::kVgtDiPrimType_DiPtUnused0 || type == en::kVgtDiPrimType_DiPtUnused1 ||
                      type == en::kVgtDiPrimType_DiPtUnused3 || type == en::kVgtDiPrimType_DiPtUnused4;
  return type >= en::kVgtDiPrimType_DiPtPointlist && type <= en::kVgtDiPrimType_DiPtPolygon && !unused;
}

DrawStatus write_primitive_type(AmdSiPm4Writer& writer, uint32_t type) {
  if (!valid_primitive_type(type)) [[unlikely]] return DrawStatus::BadArgument;
  if (!fits(writer, 3)) [[unlikely]] return DrawStatus::NoRoom;
  const Generation generation = writer.generation();
  writer.set_register(global_range(generation), generation == Generation::Gfx6 ? s6::kVgtPrimitiveType : s7::kVgtPrimitiveType, type);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_index_type(AmdSiPm4Writer& writer, IndexSize size, uint32_t swap) {
  if (static_cast<uint32_t>(size) > 1 || swap > 3) [[unlikely]] return DrawStatus::BadArgument;
  if (!fits(writer, 2)) [[unlikely]] return DrawStatus::NoRoom;
  const uint32_t body[1] = {static_cast<uint32_t>(size) | swap << 2};
  writer.type3(r6::kPacket3IndexType, body);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_num_instances(AmdSiPm4Writer& writer, uint32_t instances) {
  if (instances == 0) [[unlikely]] return DrawStatus::BadArgument;
  if (!fits(writer, 2)) [[unlikely]] return DrawStatus::NoRoom;
  const uint32_t body[1] = {instances};
  writer.type3(r6::kPacket3NumInstances, body);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_primitive_restart(AmdSiPm4Writer& writer, bool enable, uint32_t index) {
  if (!fits(writer, 6)) [[unlikely]] return DrawStatus::NoRoom;
  writer.set_register(RegisterRange::Context, s6::kVgtMultiPrimIbResetEn, s6::kVgtMultiPrimIbResetEn_ResetEn.place(enable ? 1 : 0));
  writer.set_register(RegisterRange::Context, s6::kVgtMultiPrimIbResetIndx, index);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus ia_multi_vgt_param(Chip chip, const IaMultiVgtParam& param, uint32_t* value) {
  const ChipInfo& info = chip_info(chip);
  if (param.primgroup_size_field > 0xFFFF) [[unlikely]] return DrawStatus::BadArgument;
  if (param.wd_switch_on_eop && chip != Chip::Hawaii) [[unlikely]] return DrawStatus::WrongGeneration;
  // Section 16: GFX6 with one shader engine, primitive ID with instancing.
  const bool quirk = info.generation == Generation::Gfx6 && info.geometry.shader_engines == 1 && param.primitive_id_with_instancing;
  *value = s6::kIaMultiVgtParam_PrimgroupSize.place(param.primgroup_size_field) |
           s6::kIaMultiVgtParam_PartialVsWaveOn.place((param.partial_vs_wave_on | quirk) ? 1 : 0) |
           s6::kIaMultiVgtParam_SwitchOnEop.place(param.switch_on_eop ? 1 : 0) |
           s6::kIaMultiVgtParam_PartialEsWaveOn.place(param.partial_es_wave_on ? 1 : 0) |
           s6::kIaMultiVgtParam_SwitchOnEoi.place((param.switch_on_eoi | quirk) ? 1 : 0) |
           s6::kIaMultiVgtParam_WdSwitchOnEop.place(param.wd_switch_on_eop ? 1 : 0);
  return DrawStatus::Ok;
}

DrawStatus write_ia_multi_vgt_param(AmdSiPm4Writer& writer, Chip chip, const IaMultiVgtParam& param) {
  uint32_t value = 0;
  const DrawStatus status = ia_multi_vgt_param(chip, param, &value);
  if (status != DrawStatus::Ok) [[unlikely]] return status;
  if (!fits(writer, 3)) [[unlikely]] return DrawStatus::NoRoom;
  writer.set_register(RegisterRange::Context, s6::kIaMultiVgtParam, value);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

uint32_t draw_initiator(uint32_t source_select, uint32_t major_mode, bool use_opaque) {
  return s6::kVgtDrawInitiator_SourceSelect.place(source_select) | s6::kVgtDrawInitiator_MajorMode.place(major_mode) |
         s6::kVgtDrawInitiator_UseOpaque.place(use_opaque ? 1 : 0);
}

DrawStatus write_draw_indexed(AmdSiPm4Writer& writer, Chip chip, const IndexedDraw& draw, const DrawOptions& options) {
  if (draw.count == 0 || draw.count > draw.max_indices || options.major_mode > 1 || static_cast<uint32_t>(draw.index_size) > 1)
      [[unlikely]] {
    return DrawStatus::BadArgument;
  }
  if (!index_buffer_ok(chip, draw.index_buffer, draw.index_size)) [[unlikely]] return DrawStatus::BadAddress;
  if (!fits(writer, 6 + after_draw_words(chip, options))) [[unlikely]] return DrawStatus::NoRoom;
  const uint32_t body[5] = {draw.max_indices, low(draw.index_buffer), high(draw.index_buffer), draw.count,
                            draw_initiator(kSourceDma, options.major_mode, false)};
  writer.type3(r6::kPacket3DrawIndex2, body, false, options.predicate);
  after_draw(writer, chip, options);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_draw_auto(AmdSiPm4Writer& writer, Chip chip, uint32_t count, bool use_opaque, const DrawOptions& options) {
  // A stream-out draw takes its count from the filled size (11.8 step 5): its count word is 0.
  if ((count == 0 && !use_opaque) || options.major_mode > 1) [[unlikely]] return DrawStatus::BadArgument;
  if (!fits(writer, 3 + after_draw_words(chip, options))) [[unlikely]] return DrawStatus::NoRoom;
  const uint32_t body[2] = {count, draw_initiator(kSourceAuto, options.major_mode, use_opaque)};
  writer.type3(r6::kPacket3DrawIndexAuto, body, false, options.predicate);
  after_draw(writer, chip, options);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

namespace {

DrawStatus check_indirect(Chip chip, const IndirectDraw& draw, const DrawOptions& options) {
  const Generation generation = chip_info(chip).generation;
  if (options.major_mode > 1 || static_cast<uint32_t>(draw.index_size) > 1 || (draw.indexed && draw.index_count == 0) ||
      !sh_register_ok(draw.base_vertex_register) || !sh_register_ok(draw.start_instance_register)) [[unlikely]] {
    return DrawStatus::BadArgument;
  }
  if ((draw.arguments & 3) != 0 || draw.arguments >= address_limit(generation) || (draw.offset & 3) != 0 ||
      (draw.indexed && !index_buffer_ok(chip, draw.index_buffer, draw.index_size))) [[unlikely]] {
    return DrawStatus::BadAddress;
  }
  return DrawStatus::Ok;
}

uint32_t indirect_setup_words(const IndirectDraw& draw) { return 4 + (draw.indexed ? 3 + 2 : 0); }

void write_indirect_setup(AmdSiPm4Writer& writer, const IndirectDraw& draw) {
  const uint32_t base[3] = {kSetBaseDrawIndirect, low(draw.arguments), high(draw.arguments)};
  writer.type3(r6::kPacket3SetBase, base);
  if (draw.indexed) {
    const uint32_t index_base[2] = {low(draw.index_buffer), high(draw.index_buffer)};
    writer.type3(r6::kPacket3IndexBase, index_base);
    const uint32_t size[1] = {draw.index_count};
    writer.type3(r6::kPacket3IndexBufferSize, size);
  }
}

void write_indirect_packet(AmdSiPm4Writer& writer, const IndirectDraw& draw, uint32_t offset, const DrawOptions& options) {
  const uint32_t source = draw.indexed ? kSourceDma : kSourceAuto;
  const uint32_t body[4] = {offset, (draw.base_vertex_register - kShRegisterStart) >> 2, (draw.start_instance_register - kShRegisterStart) >> 2,
                            draw_initiator(source, options.major_mode, false)};
  writer.type3(draw.indexed ? r6::kPacket3DrawIndexIndirect : r6::kPacket3DrawIndirect, body, false, options.predicate);
}

}  // namespace

DrawStatus write_draw_indirect(AmdSiPm4Writer& writer, Chip chip, const IndirectDraw& draw, const DrawOptions& options) {
  const DrawStatus status = check_indirect(chip, draw, options);
  if (status != DrawStatus::Ok) [[unlikely]] return status;
  if (!fits(writer, indirect_setup_words(draw) + 5 + after_draw_words(chip, options))) [[unlikely]] return DrawStatus::NoRoom;
  write_indirect_setup(writer, draw);
  write_indirect_packet(writer, draw, draw.offset, options);
  after_draw(writer, chip, options);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_draw_indirect_multi(AmdSiPm4Writer& writer, Chip chip, const IndirectDraw& first, uint32_t count, uint32_t stride,
                                     const DrawOptions& options) {
  const DrawStatus status = check_indirect(chip, first, options);
  if (status != DrawStatus::Ok) [[unlikely]] return status;
  if (count == 0 || stride == 0 || (stride & 3) != 0) [[unlikely]] return DrawStatus::BadArgument;
  // The last draw's offset must still be a 32-bit word.
  if (uint64_t{count - 1} * stride > uint64_t{0xFFFFFFFFu} - first.offset) [[unlikely]] return DrawStatus::BadAddress;
  const uint64_t words = indirect_setup_words(first) + uint64_t{count} * (5 + after_draw_words(chip, options));
  if (words > 0xFFFFFFFFu || !fits(writer, static_cast<uint32_t>(words))) [[unlikely]] return DrawStatus::NoRoom;
  write_indirect_setup(writer, first);
  for (uint32_t i = 0; i < count; ++i) {
    write_indirect_packet(writer, first, first.offset + i * stride, options);
    after_draw(writer, chip, options);
  }
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

// --- 11.7 render targets ---

DrawStatus color_info(const ColorInfo& info, uint32_t* value) {
  const bool reserved = info.format == en::kColorformat_ColorReserved13 || info.format == en::kColorformat_ColorReserved15;
  if (info.format == en::kColorformat_ColorInvalid || info.format > en::kColorformat_ColorX24832Float || reserved ||
      !field_fits(s6::kCbColor0Info_NumberType, info.number_type) || !field_fits(s6::kCbColor0Info_CompSwap, info.comp_swap) ||
      !field_fits(s6::kCbColor0Info_Endian, info.endian)) [[unlikely]] {
    return DrawStatus::BadArgument;
  }
  *value = s6::kCbColor0Info_Endian.place(info.endian) | s6::kCbColor0Info_Format.place(info.format) |
           s6::kCbColor0Info_LinearGeneral.place(info.linear_general) | s6::kCbColor0Info_NumberType.place(info.number_type) |
           s6::kCbColor0Info_CompSwap.place(info.comp_swap) | s6::kCbColor0Info_FastClear.place(info.fast_clear) |
           s6::kCbColor0Info_Compression.place(info.compression) | s6::kCbColor0Info_BlendClamp.place(info.blend_clamp) |
           s6::kCbColor0Info_BlendBypass.place(info.blend_bypass) | s6::kCbColor0Info_SimpleFloat.place(info.simple_float) |
           s6::kCbColor0Info_RoundMode.place(info.round_mode);
  return DrawStatus::Ok;
}

DrawStatus color_attrib(uint32_t tile_mode_index, uint32_t fmask_tile_mode_index, uint32_t log2_samples, uint32_t log2_fragments,
                        bool force_dst_alpha_1, uint32_t* value) {
  if (!field_fits(s6::kCbColor0Attrib_TileModeIndex, tile_mode_index) || !field_fits(s6::kCbColor0Attrib_FmaskTileModeIndex, fmask_tile_mode_index) ||
      log2_samples > 3 || log2_fragments > 3 || log2_fragments > log2_samples) [[unlikely]] {
    return DrawStatus::BadArgument;
  }
  *value = s6::kCbColor0Attrib_TileModeIndex.place(tile_mode_index) | s6::kCbColor0Attrib_FmaskTileModeIndex.place(fmask_tile_mode_index) |
           s6::kCbColor0Attrib_NumSamples.place(log2_samples) | s6::kCbColor0Attrib_NumFragments.place(log2_fragments) |
           s6::kCbColor0Attrib_ForceDstAlpha1.place(force_dst_alpha_1);
  return DrawStatus::Ok;
}

DrawStatus write_color_target(AmdSiPm4Writer& writer, uint32_t index, const ColorTarget& target) {
  const uint64_t limit = address_limit(writer.generation());
  if (index >= kColorTargets) [[unlikely]] return DrawStatus::BadArgument;
  const bool bad_address = ((target.base | target.cmask | target.fmask) & 0xFF) != 0 || target.base >= limit || target.cmask >= limit ||
                           target.fmask >= limit || (target.base >> 8) > 0xFFFFFFFFu || (target.cmask >> 8) > 0xFFFFFFFFu ||
                           (target.fmask >> 8) > 0xFFFFFFFFu;
  if (bad_address) [[unlikely]] return DrawStatus::BadAddress;
  const uint64_t area = uint64_t{target.pitch} * target.height;
  if (target.pitch == 0 || target.height == 0 || (target.pitch & 7) != 0 || (area & 63) != 0 ||
      !field_fits(s6::kCbColor0Pitch_TileMax, target.pitch / 8 - 1) || !field_fits(s6::kCbColor0Slice_TileMax, area / 64 - 1) ||
      (target.fmask_pitch & 7) != 0 || (target.fmask_pitch != 0 && !field_fits(s6::kCbColor0Pitch_FmaskTileMax, target.fmask_pitch / 8 - 1)) ||
      !field_fits(s6::kCbColor0View_SliceStart, target.slice_start) || !field_fits(s6::kCbColor0View_SliceMax, target.slice_max) ||
      target.slice_start > target.slice_max || !field_fits(s6::kCbColor0CmaskSlice_TileMax, target.cmask_slice) ||
      !field_fits(s6::kCbColor0FmaskSlice_TileMax, target.fmask_slice)) [[unlikely]] {
    return DrawStatus::BadArgument;
  }
  if (!fits(writer, 2 + 6 + 2 + 6)) [[unlikely]] return DrawStatus::NoRoom;
  const uint32_t tile_max = target.pitch / 8 - 1;
  const uint32_t slice_max = static_cast<uint32_t>(area / 64 - 1);
  const uint32_t fmask_tile_max = target.fmask_pitch != 0 ? target.fmask_pitch / 8 - 1 : tile_max;
  const uint32_t first[6] = {static_cast<uint32_t>(target.base >> 8),
                             s6::kCbColor0Pitch_TileMax.place(tile_max) | s6::kCbColor0Pitch_FmaskTileMax.place(fmask_tile_max),
                             s6::kCbColor0Slice_TileMax.place(slice_max),
                             s6::kCbColor0View_SliceStart.place(target.slice_start) | s6::kCbColor0View_SliceMax.place(target.slice_max),
                             target.info,
                             target.attrib};
  const uint32_t offset = s6::kCbColor0Base + index * kColorTargetStride;
  writer.set_registers(RegisterRange::Context, offset, first);
  // Without an FMASK the FMASK registers point at the colour data and repeat its slice size, as the drivers program them.
  const uint64_t fmask = target.fmask != 0 ? target.fmask : target.base;
  const uint32_t fmask_slice = target.fmask != 0 ? target.fmask_slice : slice_max;
  const uint32_t second[6] = {static_cast<uint32_t>(target.cmask >> 8), s6::kCbColor0CmaskSlice_TileMax.place(target.cmask_slice),
                              static_cast<uint32_t>(fmask >> 8), s6::kCbColor0FmaskSlice_TileMax.place(fmask_slice),
                              target.clear_word[0], target.clear_word[1]};
  writer.set_registers(RegisterRange::Context, offset + (s6::kCbColor0Cmask - s6::kCbColor0Base), second);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_target_masks(AmdSiPm4Writer& writer, uint32_t target_mask, uint32_t shader_mask) {
  if (!fits(writer, 4)) [[unlikely]] return DrawStatus::NoRoom;
  static_assert(s6::kCbShaderMask == s6::kCbTargetMask + 4);
  const uint32_t values[2] = {target_mask, shader_mask};
  writer.set_registers(RegisterRange::Context, s6::kCbTargetMask, values);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus depth_target_values(const DepthTarget& target, uint32_t* z_info, uint32_t* stencil_info, uint32_t* render_override2) {
  if (target.z_format == en::kZformat_ZInvalid || target.z_format > en::kZformat_Z32Float || target.log2_samples > 3 ||
      !field_fits(s6::kDbZInfo_TileModeIndex, target.tile_mode_index) || !field_fits(s6::kDbStencilInfo_TileModeIndex, target.stencil_tile_mode_index) ||
      target.tile_split > en::kTilesplit_AddrSurfTileSplit4kb || target.stencil_tile_split > en::kTilesplit_AddrSurfTileSplit4kb) [[unlikely]] {
    return DrawStatus::BadArgument;
  }
  const bool htile = target.htile != 0;
  uint32_t z = s6::kDbZInfo_Format.place(target.z_format) | s6::kDbZInfo_NumSamples.place(target.log2_samples) |
               s6::kDbZInfo_TileSplit.place(target.tile_split) | s6::kDbZInfo_TileModeIndex.place(target.tile_mode_index);
  uint32_t s = s6::kDbStencilInfo_Format.place(target.stencil ? en::kStencilformat_Stencil8 : en::kStencilformat_StencilInvalid) |
               s6::kDbStencilInfo_TileSplit.place(target.stencil_tile_split) | s6::kDbStencilInfo_TileModeIndex.place(target.stencil_tile_mode_index);
  if (htile) {
    // 11.10: HTILE for depth, and for stencil only when the surface has one (single-sampled fast stencil clears only).
    z |= s6::kDbZInfo_TileSurfaceEnable.place(1) | s6::kDbZInfo_AllowExpclear.place(1) |
         s6::kDbZInfo_ZrangePrecision.place(target.last_clear_depth_zero ? 0 : 1);
    if (!target.stencil) s |= s6::kDbStencilInfo_TileStencilDisable.place(1);
    else if (target.log2_samples == 0) s |= s6::kDbStencilInfo_AllowExpclear.place(1);
  }
  *z_info = z;
  *stencil_info = s;
  *render_override2 = s6::kDbRenderOverride2_DecompressZOnFlush.place(htile && target.log2_samples >= 2 ? 1 : 0);
  return DrawStatus::Ok;
}

DrawStatus write_depth_target(AmdSiPm4Writer& writer, const DepthTarget& target) {
  const uint64_t limit = address_limit(writer.generation());
  uint32_t z_info = 0, stencil_info = 0, override2 = 0;
  const DrawStatus status = depth_target_values(target, &z_info, &stencil_info, &override2);
  if (status != DrawStatus::Ok) [[unlikely]] return status;
  const uint64_t stencil_base = target.stencil ? target.stencil_base : target.z_base;
  const bool bad_address = ((target.z_base | stencil_base | target.htile) & 0xFF) != 0 || target.z_base >= limit || stencil_base >= limit ||
                           target.htile >= limit || (target.z_base >> 8) > 0xFFFFFFFFu || (stencil_base >> 8) > 0xFFFFFFFFu ||
                           (target.htile >> 8) > 0xFFFFFFFFu;
  if (bad_address) [[unlikely]] return DrawStatus::BadAddress;
  if (target.pitch == 0 || target.height == 0 || ((target.pitch | target.height) & 7) != 0 ||
      !field_fits(s6::kDbDepthSize_PitchTileMax, target.pitch / 8 - 1) || !field_fits(s6::kDbDepthSize_HeightTileMax, target.height / 8 - 1) ||
      !field_fits(s6::kDbDepthView_SliceStart, target.slice_start) || !field_fits(s6::kDbDepthView_SliceMax, target.slice_max) ||
      target.slice_start > target.slice_max) [[unlikely]] {
    return DrawStatus::BadArgument;
  }
  const uint64_t slice = uint64_t{target.pitch} * target.height / 64 - 1;
  if (!field_fits(s6::kDbDepthSlice_SliceTileMax, slice)) [[unlikely]] return DrawStatus::BadArgument;
  const bool htile = target.htile != 0;
  if (!fits(writer, 11 + 3 + 3 + (htile ? 6 : 0))) [[unlikely]] return DrawStatus::NoRoom;
  const uint32_t z = static_cast<uint32_t>(target.z_base >> 8);
  const uint32_t st = static_cast<uint32_t>(stencil_base >> 8);
  const uint32_t block[9] = {target.depth_info, z_info, stencil_info, z, st, z, st,
                             s6::kDbDepthSize_PitchTileMax.place(target.pitch / 8 - 1) | s6::kDbDepthSize_HeightTileMax.place(target.height / 8 - 1),
                             s6::kDbDepthSlice_SliceTileMax.place(static_cast<uint32_t>(slice))};
  writer.set_registers(RegisterRange::Context, s6::kDbDepthInfo, block);
  writer.set_register(RegisterRange::Context, s6::kDbDepthView,
                      s6::kDbDepthView_SliceStart.place(target.slice_start) | s6::kDbDepthView_SliceMax.place(target.slice_max));
  writer.set_register(RegisterRange::Context, s6::kDbRenderOverride2, override2);
  if (htile) {
    writer.set_register(RegisterRange::Context, s6::kDbHtileDataBase, static_cast<uint32_t>(target.htile >> 8));
    writer.set_register(RegisterRange::Context, s6::kDbHtileSurface, s6::kDbHtileSurface_FullCache.place(1));
  }
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

// --- 11.7 defaults ---

DrawStatus write_context_defaults(AmdSiPm4Writer& writer, Chip chip, const RbConfig& rbs, uint64_t border_color_base) {
  const Generation generation = chip_info(chip).generation;
  const bool gfx7 = generation == Generation::Gfx7;
  // GFX6 keeps bits 39:8 in TA_BC_BASE_ADDR; GFX7 adds bits 47:40 in TA_BC_BASE_ADDR_HI.
  if ((border_color_base & 0xFF) != 0 || border_color_base >= address_limit(generation)) [[unlikely]] {
    return DrawStatus::BadAddress;
  }
  constexpr uint32_t kTessMax64 = 0x42800000;   // 64.0f
  constexpr uint32_t kScissor16384 = 16384;
  const uint32_t window_offset_disable = s6::kPaScGenericScissorTl_WindowOffsetDisable.place(1);
  // In offset order, so that neighbours share a packet. TA_BC_BASE_ADDR_HI is a GFX7 register (its own list).
  const RegisterValue context[] = {
      {RegisterRange::Context, s6::kPaScScreenScissorTl, 0},
      {RegisterRange::Context, s6::kTaBcBaseAddr, static_cast<uint32_t>(border_color_base >> 8)},
      {RegisterRange::Context, s6::kPaScWindowScissorTl, s6::kPaScWindowScissorTl_WindowOffsetDisable.place(1)},
      {RegisterRange::Context, s6::kPaScGenericScissorTl, window_offset_disable},
      {RegisterRange::Context, s6::kPaScGenericScissorBr,
       s6::kPaScGenericScissorBr_BrX.place(kScissor16384) | s6::kPaScGenericScissorBr_BrY.place(kScissor16384)},
      {RegisterRange::Context, s6::kVgtMaxVtxIndx, 0xFFFFFFFFu},
      {RegisterRange::Context, s6::kVgtMinVtxIndx, 0},
      {RegisterRange::Context, s6::kVgtIndxOffset, 0},
      {RegisterRange::Context, s6::kPaClNaninfCntl, 0},
      {RegisterRange::Context, s6::kPaScLineStipple, 0},
      {RegisterRange::Context, s6::kVgtHosMaxTessLevel, kTessMax64},
      {RegisterRange::Context, s6::kVgtHosMinTessLevel, 0},
      {RegisterRange::Context, s6::kVgtGsPerEs, 128},
      {RegisterRange::Context, s6::kVgtEsPerGs, 0x40},
      {RegisterRange::Context, s6::kVgtGsPerVs, 2},
      {RegisterRange::Context, s6::kVgtPrimitiveidReset, 0},
      {RegisterRange::Context, s6::kVgtInstanceStepRate0, 1},
      {RegisterRange::Context, s6::kVgtVtxCntEn, 0},
      {RegisterRange::Context, s6::kDbSresultsCompareState0, 0},
      {RegisterRange::Context, s6::kDbSresultsCompareState1, 0},
      {RegisterRange::Context, s6::kDbPreloadControl, 0},
      {RegisterRange::Context, s6::kVgtStrmoutBufferConfig, 0},
      {RegisterRange::Context, s6::kVgtVertexReuseBlockCntl, 14},
      {RegisterRange::Context, s6::kVgtOutDeallocCntl, 16},
  };
  const RegisterValue context7[] = {
      {RegisterRange::Context, s7::kTaBcBaseAddrHi, s7::kTaBcBaseAddrHi_Address.place(static_cast<uint32_t>(border_color_base >> 40))},
  };
  const ArrayView<const RegisterValue> context_view(context);
  const ArrayView<const RegisterValue> context7_view(context7, gfx7 ? 1 : 0);
  const RegisterValue global6[] = {
      {RegisterRange::Config, s6::kPaClEnhance, s6::kPaClEnhance_ClipVtxReorderEna.place(1) | s6::kPaClEnhance_NumClipSeq.place(3)},
      {RegisterRange::Config, s6::kPaSuLineStippleValue, 0},
      {RegisterRange::Config, s6::kPaScLineStippleState, 0},
  };
  const RegisterValue global7[] = {
      {RegisterRange::Uconfig, s7::kPaSuLineStippleValue, 0},
      {RegisterRange::Uconfig, s7::kPaScLineStippleState, 0},
  };
  const ArrayView<const RegisterValue> global = gfx7 ? ArrayView<const RegisterValue>(global7) : ArrayView<const RegisterValue>(global6);
  uint32_t raster_words = 0;
  {
    const uint32_t engines = chip_info(chip).geometry.shader_engines;
    bool uniform = true;
    for (uint32_t se = 1; se < engines && se < kMaxShaderEngines; ++se) uniform &= rbs.raster_config[se] == rbs.raster_config[0];
    raster_words = (uniform ? 3 : engines * 6 + 3) + (gfx7 ? 3 : 0);
  }
  if (!fits(writer, run_words(context_view) + run_words(context7_view) + run_words(global) + raster_words)) [[unlikely]] return DrawStatus::NoRoom;
  write_runs(writer, context_view);
  write_runs(writer, context7_view);
  write_runs(writer, global);
  const DrawStatus raster = write_raster_config(writer, chip, rbs);
  if (raster != DrawStatus::Ok) [[unlikely]] return raster;
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

}  // namespace hardware::amd_si
