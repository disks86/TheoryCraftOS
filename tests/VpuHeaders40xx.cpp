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

// Part of VpuCompilerTest: the same as VpuHeaders37xx.cpp for Lunar Lake, and for what both generations have in common, the command buffer and the inference's header.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/NeuralProcessingUnit/Intel/Compiler/VpuProgram.hpp"

using namespace hardware::vpu;

#if __has_include("../build/npu-ref/intel/linux-npu-driver/firmware/include/api/vpu_nnrt_api_40xx.h")
#include <stddef.h>
#include <initializer_list>
#include "../build/npu-ref/intel/linux-npu-driver/firmware/include/api/vpu_jsm_job_cmd_api.h"
#include "../build/npu-ref/intel/linux-npu-driver/firmware/include/api/vpu_nnrt_api.h"
#include "../build/npu-ref/intel/linux-npu-driver/firmware/include/api/vpu_nnrt_api_40xx.h"

template <class T>
static int compare(const char* what, const T& expected, const uint8_t* got) {
  const uint8_t* e = reinterpret_cast<const uint8_t*>(&expected);
  int differences = 0;
  for (size_t i = 0; i < sizeof(T); ++i)
    if (e[i] != got[i]) ++differences, printf("%s: byte %zu is %02x, by the headers %02x\n", what, i, got[i], e[i]);
  return differences;
}

int check_headers_40xx(const MatmulShape& shape, const MatmulAddresses& at, const uint8_t* program) {
  using namespace nn_public;
  const ProgramLayout layout(shape);
  const Schedule s(shape);
  int differences = 0;
  const uint32_t tile = shape.tiles - 1, index = (s.steps - 1 - tile) / shape.tiles, step = tile + index * shape.tiles, rows = shape.chunk_rows(step % shape.chunks()), buffer = s.buffer(step);
  uint32_t before = 0;
  for (uint32_t t = 0; t < tile; ++t) before += (s.steps - t + shape.tiles - 1) / shape.tiles;
  constexpr uint32_t kWork = 96 * 1024, kRings = 15 * 1024;
  const uint32_t invariant = kRings + index % 64 * sizeof(VpuDPUInvariant), variant = kRings + 64 * sizeof(VpuDPUInvariant) + index % 128 * sizeof(VpuDPUVariant);
  const TaskBarriers barriers = compute_barriers(s, step);
  {
    VpuDPUInvariant v;
    memset(&v, 0, sizeof v);
    auto& r = v.registers_;
    r.cmx_slice0_low_addr = r.cmx_slice1_low_addr = r.cmx_slice2_low_addr = r.cmx_slice3_low_addr = 0x4000000, r.cmx_slice_size = 0x18000;
    r.z_config.z_config_bf.addr_format_sel = 1;
    auto& k = r.kernel_pad_cfg.kernel_pad_cfg_bf;
    k.kernel_x = k.kernel_y = 1, k.act_dense = k.wt_dense = 1, k.dynamic_bw_en = 1, k.rst_ctxt = 1;
    r.tensor_size0.tensor_size0_bf.tensor_size_x = shape.width(), r.tensor_size0.tensor_size0_bf.tensor_size_y = shape.height();
    r.tensor_size1.tensor_size1_bf.tensor_size_z = 256;
    auto& m = r.tensor_mode.tensor_mode_bf;
    m.wmode = m.amode = static_cast<uint8_t>(VpuInputTensorDType::I8), m.zm_input = 1, m.pad_value = invariant >> 5;
    for (uint32_t& a : r.act_offset) a = kWork + TileBuffers::inputs(buffer);
    r.base_offset_a = 0x200, r.wt_offset = kWork;
    auto& o = r.odu_cfg.odu_cfg_bf;
    o.dtype = 5, o.write_ac = 1, o.nthw = dpu_grid(shape).odu;
    r.te_dim0.te_dim0_bf.te_dim_y = shape.height() - 1, r.te_dim0.te_dim0_bf.te_dim_z = rows - 1, r.te_dim1.te_dim1_bf.te_dim_x = shape.width() - 1;
    r.ppe_prelu.ppe_prelu_bf.ppe_prelu_mult = 1, r.ppe_scale_hclamp = 0x7FFFFFFF, r.ppe_scale_lclamp = 0x80000000, r.ppe_fp_cfg.ppe_fp_cfg_bf.ppe_fp_bypass = 1;
    r.odu_ac_base.odu_ac_base_bf.ac_base = (kWork + TileBuffers::results(buffer)) >> 4;
    r.nvar_tag = index + 1;
    v.barriers_.wait_mask_lo_ = barriers.wait_mask(s.ring), v.barriers_.post_mask_lo_ = barriers.update_mask(s.ring);
    v.barriers_sched_.start_after_ = barriers.start_after(), v.barriers_sched_.clean_after_ = barriers.clean_after(s.barriers());
    v.variant_count_ = 1, v.cluster_ = static_cast<uint8_t>(tile);
    differences += compare("invariant", v, program + layout.invariants + (before + index) * sizeof v);
  }
  {
    VpuDPUVariant v;
    memset(static_cast<void*>(&v), 0, sizeof v);
    auto& r = v.registers_;
    r.invar_ptr.invar_ptr_bf.invar_ptr = invariant >> 5, r.invar_ptr.invar_ptr_bf.var_tag = index + 1;
    r.workload_size0.workload_size0_bf.workload_size_x = shape.width(), r.workload_size0.workload_size0_bf.workload_size_y = shape.height();
    r.workload_size1.workload_size1_bf.workload_size_z = 256;
    auto& o = r.offset_addr.offset_addr_bf;
    o.nthw_ntk = dpu_grid(shape).idu, o.dense_se = 1, o.wt_swizzle_sel = 1;
    r.var_cfg.var_cfg_bf.invar_lptr_force = 1;
    r.cbarrier_lo = barriers.wait_mask(s.ring), r.pbarrier_lo = barriers.update_mask(s.ring);
    auto& d = r.dpu_cfg.dpu_cfg_bf;
    d.workload_start_odu = d.workload_start_idu = d.workload_idu_auto_upd_0 = d.workload_odu_auto_upd = 1;
    d.cfg_Reserved_4 = variant >> 5 & 1, d.cfg_Reserved_6 = (variant >> 5 & ~1u) >> 2 & 0x3FFF, d.cfg_Reserved_5 = variant >> 6 & 1;
    r.te_end0.te_end0_bf.te_end_y = shape.height() - 1, r.te_end0.te_end0_bf.te_end_z = rows - 1, r.te_end1.te_end1_bf.te_end_x = shape.width() - 1;
    r.weight_size = 256, r.weight_num = rows, r.weight_start = kWork + TileBuffers::table(buffer);
    v.invariant_ = uint64_t{0x40000000} | 1u << (21 + tile) | invariant, v.invariant_index_ = index;
    differences += compare("variant", v, program + layout.variants + (before + index) * sizeof v);
  }
  for (const bool load : {true, false}) {
    VpuDMATask v;
    memset(&v, 0, sizeof v);
    auto& d = v.transaction_;
    const uint32_t which = load ? 1 : 0, ring = kRings + 64 * sizeof(VpuDPUInvariant) + 128 * sizeof(VpuDPUVariant) + 64 * sizeof(VpuActKernelRange) + 64 * sizeof(VpuActKernelInvocation);
    const TaskBarriers b = load ? load_barriers(s, 0) : store_barriers(s, 0);
    const Copy copy = load ? weights_copy(shape, at, 0) : results_copy(shape, at, 0);
    const uint64_t local = 0x40200000 + kWork + copy.cmx;
    d.link_address = 0x40200000 + ring + (load ? 0 : 64 * sizeof v) + (which + 1) * sizeof v;
    auto& c = d.cfg.fields;
    c.src_burst_length = c.dst_burst_length = 15, c.arb_qos = 255, c.ord = 1, c.barrier_en = 1, c.atp_en = 1, c.hwp_id_en = 1;
    d.width.src = d.width.dst = copy.bytes;
    d.src = load ? copy.memory : local, d.dst = load ? local : copy.memory;
    d.barrier.prod_mask_lower = b.update_mask(s.ring), d.barrier.cons_mask_lower = b.wait_mask(s.ring);
    v.barriers_sched_.start_after_ = b.start_after(), v.barriers_sched_.clean_after_ = b.clean_after(s.barriers());
    differences += compare(load ? "copy in" : "copy out", v, program + (load ? layout.loads : layout.stores) + which * sizeof v);
  }
  {
    VpuMappedInference v;
    memset(static_cast<void*>(&v), 0, sizeof v);
    v.vpu_nnrt_api_ver = VPU_NNRT_40XX_API_VER;
    auto& n = v.task_storage_counts_;
    n.dma_ddr_count = 64, n.dma_cmx_count = 16, n.dpu_invariant_count = 64, n.dpu_variant_count = 128, n.act_range_count = 64, n.act_invo_count = 64;
    v.dma_tasks_ddr_[0].address = at.program + layout.loads, v.dma_tasks_ddr_[0].count = 2 * s.steps + (s.steps < s.distance ? s.steps : s.distance);
    v.dma_tasks_cmx_[0].address = at.program + layout.stores, v.dma_tasks_cmx_[0].count = s.steps;
    uint64_t first = 0;
    for (uint32_t t = 0; t < shape.tiles; ++t) {
      const uint64_t count = (s.steps - t + shape.tiles - 1) / shape.tiles;
      v.invariants[t].address = at.program + layout.invariants + first * sizeof(VpuDPUInvariant), v.variants[t].address = at.program + layout.variants + first * sizeof(VpuDPUVariant);
      v.invariants[t].count = v.variants[t].count = count;
      first += count;
    }
    v.barrier_configs.address = at.program + layout.barriers, v.barrier_configs.count = s.barriers();
    differences += compare("mapped inference", v, program + layout.mapped);
  }
  {
    VpuHostParsedInference v;
    memset(static_cast<void*>(&v), 0, sizeof v);
    v.resource_requirements_.nn_slice_length_ = 1440 * 1024, v.resource_requirements_.nn_slice_count_ = static_cast<uint8_t>(shape.tiles), v.resource_requirements_.nn_barriers_ = static_cast<uint8_t>(s.ring);
    auto& p = v.performance_metrics_;
    p.freq_base = 700, p.freq_step = 100, p.bw_base = 2000, p.bw_step = 100;
    for (int i = 0; i < 5; ++i)
      for (int j = 0; j < 5; ++j) p.ticks[i][j] = static_cast<uint64_t>(10 + 2 * j), p.scalability[i][j] = static_cast<float>(j) / 5.0f;
    v.mapped_.address = at.program + layout.mapped, v.mapped_.count = 1;
    differences += compare("inference", v, program + layout.inference);
  }
  {
    struct { vpu_cmd_buffer_header_t header; uint8_t pad[16]; uint8_t save[VPU_CONTEXT_SAVE_AREA_SIZE]; vpu_cmd_inference_execute_t execute; vpu_cmd_header_t nop; } v;
    memset(static_cast<void*>(&v), 0, sizeof v);
    static_assert(offsetof(decltype(v), save) == 64 && offsetof(decltype(v), execute) == 128);
    v.header.cmd_buffer_size = 128 + sizeof(vpu_cmd_inference_execute_t) + 24, v.header.cmd_offset = 128;
    v.header.api_version = VPU_JSM_JOB_CMD_API_VER_MAJOR << 16 | VPU_JSM_JOB_CMD_API_VER_MINOR, v.header.context_save_area_address = at.program + 64;
    v.execute.header = {VPU_CMD_INFERENCE_EXECUTE, sizeof v.execute}, v.execute.inference_id = 1;
    v.execute.host_mapped_inference.address = at.program + layout.inference, v.execute.host_mapped_inference.width = sizeof(VpuHostParsedInference);
    v.nop = {VPU_CMD_NOP, 24};
    differences += compare("commands", v, program);
  }
  return differences;
}
#else
int check_headers_40xx(const MatmulShape&, const MatmulAddresses&, const uint8_t*) { return -1; }
#endif
