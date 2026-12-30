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

#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRender.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPackets.hpp"

namespace hardware::amd_polaris {

namespace {

using namespace gfx3d;

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

constexpr uint32_t kShBase = 0x2C00, kShEnd = 0x3000, kUconfigBase = 0xC000;
constexpr uint64_t kVa48 = uint64_t{1} << 48;
constexpr uint32_t kSetBaseDrawIndex = 1;   // SET_BASE base index 1: the draw / dispatch indirect arguments (11.3)

bool sh_register(uint32_t index) { return index >= kShBase && index < kShEnd; }

// Writes a sequence through `build`; on failure the writer is rolled back to where it was.
template <typename Build>
RenderStatus sequence(AmdPolarisCommandWriter& writer, Build&& build) {
  const uint64_t start = writer.size();
  if (!writer.ok()) [[unlikely]] return RenderStatus::TooLong;
  if (!build() || !writer.ok()) [[unlikely]] {
    writer.abandon(start);
    return RenderStatus::TooLong;
  }
  return RenderStatus::Ok;
}

bool set_base(AmdPolarisCommandWriter& writer, uint64_t address, bool compute) {
  const uint32_t body[] = {kSetBaseDrawIndex, lo32(address), hi32(address)};
  return pm4_packet(writer, pm4::kOpSetBase, body, compute);
}

}  // namespace

const char* render_status_name(RenderStatus status) {
  switch (status) {
    case RenderStatus::Ok: return "ok";
    case RenderStatus::TooLong: return "too long";
    case RenderStatus::BadArgument: return "bad argument";
    case RenderStatus::Unsupported: return "unsupported";
  }
  return "?";
}

// ------------------------------------------------------------------------------------------------------------------- 11.2

uint32_t offchip_workgroups_per_se(const ChipInfo& chip, const GfxConfig& gfx) {
  const uint32_t wanted = 4u * gfx.cu_per_sh * gfx.sh_per_se;
  const uint32_t limit = chip.offchip_wg_per_se_limit;
  return wanted < limit ? wanted : limit;
}

uint32_t offchip_param(const ChipInfo& chip, const GfxConfig& gfx) {
  const uint32_t total = offchip_workgroups_per_se(chip, gfx) * gfx.shader_engines;
  const uint32_t buffering = total ? total - 1 : 0;
  return VGT_HS_OFFCHIP_PARAM.OFFCHIP_BUFFERING.put(buffering) |
         VGT_HS_OFFCHIP_PARAM.OFFCHIP_GRANULARITY.put(VGT_HS_OFFCHIP_PARAM__OFFCHIP_GRANULARITY::X_8K_DWORDS);
}

RenderStatus pm4_graphics_preamble(AmdPolarisCommandWriter& writer, const PreambleArgs& a) {
  if (a.chip == nullptr || a.gfx == nullptr || (a.border_color_address & 0xFF) != 0 || a.border_color_address >= kVa48 || a.shader_address_hi > 0xFF) [[unlikely]] {
    return RenderStatus::BadArgument;
  }
  const ChipInfo& chip = *a.chip;
  const GfxConfig& gfx = *a.gfx;
  const uint32_t total_wg = offchip_workgroups_per_se(chip, gfx) * gfx.shader_engines;
  if (total_wg == 0 || !VGT_HS_OFFCHIP_PARAM.OFFCHIP_BUFFERING.fits(total_wg - 1)) [[unlikely]] return RenderStatus::BadArgument;
  return sequence(writer, [&] {
    const uint32_t control[] = {0x80000000u, 0x80000000u};   // the update-load and update-shadow enables
    const uint32_t clear[] = {0};
    bool ok = pm4_packet(writer, pm4::kOpContextControl, control) && pm4_packet(writer, pm4::kOpClearState, clear);
    const uint32_t scissor[] = {PA_SC_GENERIC_SCISSOR_TL.WINDOW_OFFSET_DISABLE.put(1),
                                PA_SC_GENERIC_SCISSOR_BR.BR_X.put(16384) | PA_SC_GENERIC_SCISSOR_BR.BR_Y.put(16384)};
    ok = ok && pm4_set_registers(writer, PA_SC_GENERIC_SCISSOR_TL.kIndex, scissor);
    ok = ok && pm4_set_register(writer, VGT_HOS_MAX_TESS_LEVEL.kIndex, kMaxTessLevelBits);
    const uint32_t border[] = {lo32(a.border_color_address >> 8), TA_BC_BASE_ADDR_HI.ADDRESS.put(static_cast<uint32_t>(a.border_color_address >> 40))};
    ok = ok && pm4_set_registers(writer, TA_BC_BASE_ADDR.kIndex, border);
    ok = ok && pm4_set_register(writer, PA_SU_LINE_STIPPLE_VALUE.kIndex, 0) && pm4_set_register(writer, PA_SC_LINE_STIPPLE_STATE.kIndex, 0);
    ok = ok && pm4_set_register(writer, SPI_SHADER_PGM_RSRC3_PS.kIndex,
                                SPI_SHADER_PGM_RSRC3_PS.CU_EN.put(a.cu_mask) | SPI_SHADER_PGM_RSRC3_PS.WAVE_LIMIT.put(0x3F));
    const uint32_t raster[] = {a.raster.config, a.raster.config_1};
    ok = ok && pm4_set_registers(writer, PA_SC_RASTER_CONFIG.kIndex, raster);
    const uint32_t gs_es[] = {VGT_GS_PER_ES.GS_PER_ES.put(128), VGT_ES_PER_GS.ES_PER_GS.put(0x40)};
    ok = ok && pm4_set_registers(writer, VGT_GS_PER_ES.kIndex, gs_es);
    const uint32_t vertex_range[] = {0xFFFFFFFFu, 0, 0};   // VGT_MAX_VTX_INDX, VGT_MIN_VTX_INDX, VGT_INDX_OFFSET
    ok = ok && pm4_set_registers(writer, VGT_MAX_VTX_INDX.kIndex, vertex_range);
    ok = ok && pm4_set_register(writer, SPI_SHADER_PGM_HI_LS.kIndex, SPI_SHADER_PGM_HI_LS.MEM_BASE.put(a.shader_address_hi));
    const uint32_t rsrc3_cu = SPI_SHADER_PGM_RSRC3_LS.CU_EN.put(a.cu_mask) | SPI_SHADER_PGM_RSRC3_LS.WAVE_LIMIT.put(0x3F);
    ok = ok && pm4_set_register(writer, SPI_SHADER_PGM_RSRC3_LS.kIndex, rsrc3_cu);
    ok = ok && pm4_set_register(writer, SPI_SHADER_PGM_RSRC3_ES.kIndex, rsrc3_cu);
    ok = ok && pm4_set_register(writer, SPI_SHADER_PGM_RSRC3_HS.kIndex, SPI_SHADER_PGM_RSRC3_HS.WAVE_LIMIT.put(0x3F));
    ok = ok && pm4_set_register(writer, VGT_GS_ONCHIP_CNTL.kIndex,
                                VGT_GS_ONCHIP_CNTL.ES_VERTS_PER_SUBGRP.put(64) | VGT_GS_ONCHIP_CNTL.GS_PRIMS_PER_SUBGRP.put(4));
    // DONUT_SPLIT sits in bits 31:24 (the Registers companion lists the field for GFX8.1; 11.2 programs it on every GFX8 part). TRAP_SPLIT,
    // which 11.2 adds on Fiji and Polaris 10 and later, has no field position in the documents and is not written (status file, gap).
    ok = ok && pm4_set_register(writer, VGT_TESS_DISTRIBUTION.kIndex,
                                VGT_TESS_DISTRIBUTION.ACCUM_ISOLINE.put(32) | VGT_TESS_DISTRIBUTION.ACCUM_TRI.put(11) |
                                    VGT_TESS_DISTRIBUTION.ACCUM_QUAD.put(11) | VGT_TESS_DISTRIBUTION.DONUT_SPLIT_GFX81.put(16));
    ok = ok && pm4_set_register(writer, VGT_INSTANCE_STEP_RATE_0.kIndex, 1);
    ok = ok && pm4_set_register(writer, VGT_HS_OFFCHIP_PARAM.kIndex, offchip_param(chip, gfx));
    return ok;
  });
}

// ------------------------------------------------------------------------------------------------------------------- 11.3

bool pm4_index_type(AmdPolarisCommandWriter& writer, IndexSize size) {
  const uint32_t body[] = {static_cast<uint32_t>(size)};
  return pm4_packet(writer, pm4::kOpIndexType, body);
}

bool pm4_num_instances(AmdPolarisCommandWriter& writer, uint32_t instances) {
  const uint32_t body[] = {instances};
  return pm4_packet(writer, pm4::kOpNumInstances, body);
}

bool pm4_primitive_type(AmdPolarisCommandWriter& writer, uint32_t primitive) {
  if (!VGT_PRIMITIVE_TYPE.PRIM_TYPE.fits(primitive)) [[unlikely]] return false;
  const uint32_t body[] = {(VGT_PRIMITIVE_TYPE.kIndex - kUconfigBase) | 1u << 28, primitive};
  return pm4_packet(writer, pm4::kOpSetUconfigReg, body);
}

bool pm4_index_base(AmdPolarisCommandWriter& writer, uint64_t address) {
  if ((address & 1) != 0 || address >= kVa48) [[unlikely]] return false;
  const uint32_t body[] = {lo32(address), hi32(address)};
  return pm4_packet(writer, pm4::kOpIndexBase, body);
}

bool pm4_index_buffer_size(AmdPolarisCommandWriter& writer, uint32_t indices) {
  const uint32_t body[] = {indices};
  return pm4_packet(writer, pm4::kOpIndexBufferSize, body);
}

uint32_t draw_initiator(bool indexed) {
  return VGT_DRAW_INITIATOR.SOURCE_SELECT.put(indexed ? VGT_DI_SOURCE_SELECT::DI_SRC_SEL_DMA : VGT_DI_SOURCE_SELECT::DI_SRC_SEL_AUTO_INDEX);
}

RenderStatus pm4_draw(AmdPolarisCommandWriter& writer, const DirectDraw& d) {
  const uint32_t index_bytes = d.index_size == IndexSize::U32 ? 4 : 2;
  const uint32_t max_indices = d.max_indices ? d.max_indices : d.count;
  if (d.count == 0 || d.instances == 0 || !VGT_PRIMITIVE_TYPE.PRIM_TYPE.fits(d.primitive)) [[unlikely]] return RenderStatus::BadArgument;
  if (d.indexed && ((d.index_address & (index_bytes - 1)) != 0 || d.index_address >= kVa48 || max_indices < d.count)) [[unlikely]] {
    return RenderStatus::BadArgument;
  }
  if ((d.base_vertex_register && !sh_register(d.base_vertex_register)) || (d.start_instance_register && !sh_register(d.start_instance_register)))
      [[unlikely]] {
    return RenderStatus::BadArgument;
  }
  return sequence(writer, [&] {
    bool ok = pm4_primitive_type(writer, d.primitive);
    // Adjacent user-data registers go in one packet.
    if (d.base_vertex_register && d.start_instance_register == d.base_vertex_register + 1) {
      const uint32_t values[] = {static_cast<uint32_t>(d.base_vertex), d.start_instance};
      ok = ok && pm4_set_registers(writer, d.base_vertex_register, values);
    } else {
      if (d.base_vertex_register) ok = ok && pm4_set_register(writer, d.base_vertex_register, static_cast<uint32_t>(d.base_vertex));
      if (d.start_instance_register) ok = ok && pm4_set_register(writer, d.start_instance_register, d.start_instance);
    }
    if (d.indexed) ok = ok && pm4_index_type(writer, d.index_size);
    ok = ok && pm4_num_instances(writer, d.instances);
    if (d.indexed) {
      const uint32_t body[] = {max_indices, lo32(d.index_address), hi32(d.index_address), d.count, draw_initiator(true)};
      ok = ok && pm4_packet(writer, pm4::kOpDrawIndex2, body);
    } else {
      const uint32_t body[] = {d.count, draw_initiator(false)};
      ok = ok && pm4_packet(writer, pm4::kOpDrawIndexAuto, body);
    }
    return ok;
  });
}

bool draw_indirect_multi_supported(Chip chip, uint32_t pfp_version, uint32_t me_version) {
  return is_polaris(chip) || chip == Chip::VegaM || (pfp_version >= 121 && me_version >= 87);
}

bool needs_streamout_sync(const ChipInfo& chip) { return chip.streamout_vgt_hang_bug; }

RenderStatus pm4_draw_indirect(AmdPolarisCommandWriter& writer, const IndirectDraw& d, bool multi_supported) {
  if ((d.argument_base & 7) != 0 || d.argument_base >= kVa48 || (d.data_offset & 3) != 0 || !sh_register(d.base_vertex_register) ||
      !sh_register(d.start_instance_register)) [[unlikely]] {
    return RenderStatus::BadArgument;
  }
  const uint32_t index_bytes = d.index_size == IndexSize::U32 ? 4 : 2;
  if (d.indexed && ((d.index_address & (index_bytes - 1)) != 0 || d.index_address >= kVa48)) [[unlikely]] return RenderStatus::BadArgument;
  const uint32_t record_bytes = d.indexed ? 20 : 16;
  if (d.multi) {
    if (!multi_supported) return RenderStatus::Unsupported;
    if (d.draw_count == 0 || (d.stride & 3) != 0 || d.stride < record_bytes || (d.count_address & 3) != 0 || d.count_address >= kVa48 ||
        (d.draw_id_register && !sh_register(d.draw_id_register))) [[unlikely]] {
      return RenderStatus::BadArgument;
    }
  }
  return sequence(writer, [&] {
    bool ok = set_base(writer, d.argument_base, false);
    if (d.indexed) {
      ok = ok && pm4_index_type(writer, d.index_size) && pm4_index_base(writer, d.index_address) && pm4_index_buffer_size(writer, d.index_count);
    }
    const uint32_t base_vertex = d.base_vertex_register - kShBase, start_instance = d.start_instance_register - kShBase;
    if (!d.multi) {
      const uint32_t body[] = {d.data_offset, base_vertex, start_instance, draw_initiator(d.indexed)};
      return ok && pm4_packet(writer, d.indexed ? pm4::kOpDrawIndexIndirect : pm4::kOpDrawIndirect, body);
    }
    const uint32_t draw_id = (d.draw_id_register ? (d.draw_id_register - kShBase) | 1u << 31 : 0) | (d.count_address ? 1u << 30 : 0);
    const uint32_t body[] = {d.data_offset, base_vertex, start_instance, draw_id, d.draw_count, lo32(d.count_address), hi32(d.count_address),
                             d.stride, draw_initiator(d.indexed)};
    return ok && pm4_packet(writer, d.indexed ? pm4::kOpDrawIndexIndirectMulti : pm4::kOpDrawIndirectMulti, body);
  });
}

// ------------------------------------------------------------------------------------------------------------------- 11.4

RenderStatus pm4_compute_state(AmdPolarisCommandWriter& writer, const GfxConfig& chip, Pm4Ring ring, const ComputeProgram& p) {
  const uint64_t threads = uint64_t{p.threads_x} * p.threads_y * p.threads_z;
  if ((p.address & 0xFF) != 0 || p.address >= kVa48 || p.user_data.size() > 16 || threads == 0 || threads > 1024 ||
      !COMPUTE_RESOURCE_LIMITS.WAVES_PER_SH.fits(p.waves_per_sh) || !COMPUTE_RESOURCE_LIMITS.TG_PER_CU.fits(p.tg_per_cu) ||
      !COMPUTE_RESOURCE_LIMITS.LOCK_THRESHOLD.fits(p.lock_threshold) || (p.scratch_wave_bytes & 1023) != 0 ||
      !COMPUTE_TMPRING_SIZE.WAVES.fits(p.scratch_waves) || !COMPUTE_TMPRING_SIZE.WAVESIZE.fits(p.scratch_wave_bytes / 1024) ||
      chip.shader_engines == 0 || chip.shader_engines > 4) [[unlikely]] {
    return RenderStatus::BadArgument;
  }
  const bool compute = ring == Pm4Ring::Graphics;
  return sequence(writer, [&] {
    const uint32_t start[] = {0, 0, 0,
                              COMPUTE_NUM_THREAD_X.NUM_THREAD_FULL.put(p.threads_x), COMPUTE_NUM_THREAD_Y.NUM_THREAD_FULL.put(p.threads_y),
                              COMPUTE_NUM_THREAD_Z.NUM_THREAD_FULL.put(p.threads_z)};
    bool ok = pm4_set_registers(writer, COMPUTE_START_X.kIndex, start, compute);
    const uint32_t program[] = {lo32(p.address >> 8), COMPUTE_PGM_HI.DATA.put(static_cast<uint32_t>(p.address >> 40))};
    ok = ok && pm4_set_registers(writer, COMPUTE_PGM_LO.kIndex, program, compute);
    const uint32_t rsrc[] = {p.rsrc1, p.rsrc2};
    ok = ok && pm4_set_registers(writer, COMPUTE_PGM_RSRC1.kIndex, rsrc, compute);
    // RESOURCE_LIMITS, STATIC_THREAD_MGMT_SE0, _SE1, TMPRING_SIZE are consecutive; SE2 and SE3 follow for the 4-SE parts.
    uint32_t mask[4];
    for (uint32_t se = 0; se < 4; ++se) {
      mask[se] = COMPUTE_STATIC_THREAD_MGMT_SE0.SH0_CU_EN.put(p.cu_mask[se][0]) |
                 COMPUTE_STATIC_THREAD_MGMT_SE0.SH1_CU_EN.put(chip.sh_per_se > 1 ? p.cu_mask[se][1] : 0);
      if (se >= chip.shader_engines) mask[se] = 0;
    }
    const uint32_t limits[] = {COMPUTE_RESOURCE_LIMITS.WAVES_PER_SH.put(p.waves_per_sh) | COMPUTE_RESOURCE_LIMITS.TG_PER_CU.put(p.tg_per_cu) |
                                   COMPUTE_RESOURCE_LIMITS.LOCK_THRESHOLD.put(p.lock_threshold),
                               mask[0], mask[1],
                               COMPUTE_TMPRING_SIZE.WAVES.put(p.scratch_waves) | COMPUTE_TMPRING_SIZE.WAVESIZE.put(p.scratch_wave_bytes / 1024)};
    ok = ok && pm4_set_registers(writer, COMPUTE_RESOURCE_LIMITS.kIndex, limits, compute);
    if (chip.shader_engines > 2) {
      const uint32_t upper[] = {mask[2], mask[3]};
      ok = ok && pm4_set_registers(writer, COMPUTE_STATIC_THREAD_MGMT_SE2.kIndex, upper, compute);
    }
    if (!p.user_data.empty()) ok = ok && pm4_set_registers(writer, COMPUTE_USER_DATA_0.kIndex, p.user_data, compute);
    return ok;
  });
}

uint32_t dispatch_initiator(bool thread_dimensions) {
  return COMPUTE_DISPATCH_INITIATOR.COMPUTE_SHADER_EN.put(1) | COMPUTE_DISPATCH_INITIATOR.FORCE_START_AT_000.put(1) |
         COMPUTE_DISPATCH_INITIATOR.ORDER_MODE.put(1) | COMPUTE_DISPATCH_INITIATOR.USE_THREAD_DIMENSIONS.put(thread_dimensions ? 1 : 0);
}

bool needs_thread_dimensions(const ChipInfo& chip, Pm4Ring ring) { return chip.async_compute_threadgroup_bug && ring == Pm4Ring::Compute; }

RenderStatus pm4_dispatch(AmdPolarisCommandWriter& writer, const ChipInfo& chip, Pm4Ring ring, const Dispatch& d) {
  if (ring == Pm4Ring::Kiq || d.groups_x == 0 || d.groups_y == 0 || d.groups_z == 0) [[unlikely]] return RenderStatus::BadArgument;
  const bool threads = needs_thread_dimensions(chip, ring);
  uint32_t x = d.groups_x, y = d.groups_y, z = d.groups_z;
  if (threads) {
    if (d.threads_x == 0 || d.threads_y == 0 || d.threads_z == 0 || __builtin_mul_overflow(x, d.threads_x, &x) ||
        __builtin_mul_overflow(y, d.threads_y, &y) || __builtin_mul_overflow(z, d.threads_z, &z)) [[unlikely]] {
      return RenderStatus::BadArgument;
    }
  }
  return sequence(writer, [&] {
    const uint32_t body[] = {x, y, z, dispatch_initiator(threads)};
    return pm4_packet(writer, pm4::kOpDispatchDirect, body, ring == Pm4Ring::Graphics);
  });
}

RenderStatus pm4_dispatch_indirect(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint64_t address) {
  if (ring == Pm4Ring::Kiq || (address & 3) != 0 || address >= kVa48) [[unlikely]] return RenderStatus::BadArgument;
  return sequence(writer, [&] {
    if (ring == Pm4Ring::Compute) {
      const uint32_t body[] = {lo32(address), hi32(address), dispatch_initiator(false)};
      return pm4_packet(writer, pm4::kOpDispatchIndirect, body);
    }
    const uint64_t base = address & ~uint64_t{7};
    const uint32_t body[] = {static_cast<uint32_t>(address - base), dispatch_initiator(false)};
    return set_base(writer, base, true) && pm4_packet(writer, pm4::kOpDispatchIndirect, body, true);
  });
}

// ------------------------------------------------------------------------------------------------------------------- 11.5

namespace {

constexpr uint32_t kDmaSelAddressL2 = 3, kDmaSelData = 2;

bool dma_packet(AmdPolarisCommandWriter& writer, uint32_t source_select, uint64_t source, uint64_t destination, uint32_t bytes, bool first,
                bool last) {
  const uint32_t control = pkt::DMA_DATA_WORD0.DST_SEL.put(kDmaSelAddressL2) | pkt::DMA_DATA_WORD0.SRC_SEL.put(source_select) |
                           pkt::DMA_DATA_WORD0.CP_SYNC.put(last ? 1 : 0);
  const uint32_t command = pkt::CP_DMA_COMMAND.BYTE_COUNT.put(bytes) | pkt::CP_DMA_COMMAND.DISABLE_WR_CONFIRM.put(last ? 0 : 1) |
                           pkt::CP_DMA_COMMAND.RAW_WAIT.put(first && source_select != kDmaSelData ? 1 : 0);
  const uint32_t body[] = {control, lo32(source), hi32(source), lo32(destination), hi32(destination), command};
  return pm4_packet(writer, pm4::kOpDmaData, body);
}

}  // namespace

bool dma_unaligned_slow(const ChipInfo& chip) { return chip.slow_unaligned_cp_dma; }

RenderStatus pm4_dma_fill(AmdPolarisCommandWriter& writer, uint64_t address, uint32_t value, uint64_t bytes) {
  if (bytes == 0 || (bytes & 3) != 0 || (address & 3) != 0 || address >= kVa48 || bytes > kVa48 - address) [[unlikely]] {
    return RenderStatus::BadArgument;
  }
  return sequence(writer, [&] {
    bool ok = true;
    uint64_t done = 0;
    while (ok && done < bytes) {
      const uint64_t left = bytes - done;
      const uint32_t chunk = left < kDmaMaxBytes ? static_cast<uint32_t>(left) : kDmaMaxBytes;
      ok = dma_packet(writer, kDmaSelData, value, address + done, chunk, done == 0, done + chunk == bytes);
      done += chunk;
    }
    return ok;
  });
}

RenderStatus pm4_dma_copy(AmdPolarisCommandWriter& writer, const ChipInfo& chip, uint64_t destination, uint64_t source, uint64_t bytes) {
  if (bytes == 0 || destination >= kVa48 || source >= kVa48 || bytes > kVa48 - destination || bytes > kVa48 - source) [[unlikely]] {
    return RenderStatus::BadArgument;
  }
  // Head (up to the destination's alignment), body (whole chunks), tail (the rest), each in packets of at most kDmaMaxBytes.
  uint64_t head = 0, tail = 0;
  if (dma_unaligned_slow(chip)) {
    const uint64_t misalign = destination & (kDmaUnalignedChunk - 1);
    head = misalign ? kDmaUnalignedChunk - misalign : 0;
    head = head < bytes ? head : bytes;
    tail = (bytes - head) & (kDmaUnalignedChunk - 1);
  }
  return sequence(writer, [&] {
    bool ok = true;
    uint64_t done = 0;
    auto copy = [&](uint64_t length) {
      const uint64_t end = done + length;
      while (ok && done < end) {
        const uint64_t left = end - done;
        const uint32_t chunk = left < kDmaMaxBytes ? static_cast<uint32_t>(left) : kDmaMaxBytes;
        ok = dma_packet(writer, kDmaSelAddressL2, source + done, destination + done, chunk, done == 0, done + chunk == bytes);
        done += chunk;
      }
    };
    copy(head);
    copy(bytes - head - tail);
    copy(tail);
    return ok;
  });
}

}  // namespace hardware::amd_polaris
