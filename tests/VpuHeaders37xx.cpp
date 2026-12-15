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

// Part of VpuCompilerTest: what the compiler writes for Meteor Lake against structures filled in by name with the firmware's own headers, which Intel publishes with
// its Linux driver (MIT). They are not part of this tree; without a copy in build/npu-ref the comparison is left out and the test says so.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/NeuralProcessingUnit/Intel/Compiler/VpuProgram.hpp"

using namespace hardware::vpu;

#if __has_include("../build/npu-ref/intel/linux-npu-driver/firmware/include/api/vpu_nnrt_api_37xx.h")
#include <stddef.h>
#include "../build/npu-ref/intel/linux-npu-driver/firmware/include/api/vpu_nnrt_api_37xx.h"

template <class T>
static int compare(const char* what, const T& expected, const uint8_t* got) {
  const uint8_t* e = reinterpret_cast<const uint8_t*>(&expected);
  int differences = 0;
  for (size_t i = 0; i < sizeof(T); ++i)
    if (e[i] != got[i]) ++differences, printf("%s: byte %zu is %02x, by the headers %02x\n", what, i, got[i], e[i]);
  return differences;
}

int check_headers_37xx(const MatmulShape& shape, const MatmulAddresses& at, const uint8_t* program) {
  using namespace nn_public;
  const ProgramLayout layout(shape);
  const Schedule s(shape);
  int differences = 0;
  const uint32_t step = s.steps - 1, tile = step % shape.tiles, rows = shape.chunk_rows(step % shape.chunks()), buffer = s.buffer(step);
  const uint32_t slice = 0x2E000000 + tile * 0x200000, work = slice + 80 * 1024;
  const TaskBarriers barriers = compute_barriers(s, step);
  {
    VpuDPUInvariant v;
    memset(static_cast<void*>(&v), 0, sizeof v);
    auto& r = v.registers_;
    for (int i = 1; i < 4; ++i) r.se_sp_addr[i].se_addr = 0x200000 >> 4;
    r.z_config.z_config_bf.addr_format_sel = 1;
    auto& k = r.kernel_pad_cfg.kernel_pad_cfg_bf;
    k.kernel_x = k.kernel_y = 1, k.act_dense = k.wt_dense = 1, k.dynamic_bw_en = 1, k.rst_ctxt = 1;
    r.weight_start = work + TileBuffers::table(buffer);
    r.tensor_size0.tensor_size0_bf.tensor_size_x = shape.width(), r.tensor_size0.tensor_size0_bf.tensor_size_y = shape.height();
    r.tensor_size1.tensor_size1_bf.tensor_size_z = 256;
    r.tensor_mode.tensor_mode_bf.wmode = r.tensor_mode.tensor_mode_bf.amode = 2, r.tensor_mode.tensor_mode_bf.zm_input = 1;
    r.act_offset[0] = r.act_offset[1] = work + TileBuffers::inputs(buffer);
    r.base_offset_a = 0x200, r.base_offset_b = 0x602, r.wt_offset = work;
    auto& o = r.odu_cfg.odu_cfg_bf;
    o.dtype = 4, o.write_ac = 1, o.nthw = dpu_grid(shape).odu;
    r.te_dim0.te_dim0_bf.te_dim_y = shape.height() - 1, r.te_dim0.te_dim0_bf.te_dim_z = rows - 1, r.te_dim1.te_dim1_bf.te_dim_x = shape.width() - 1;
    r.base_ptr_a = 1, r.base_ptr_b = 0x403;
    r.base_adr[0] = r.base_adr[1] = work + TileBuffers::results(buffer);
    r.ppe_scale.ppe_scale_bf.ppe_scale_mult = 1, r.ppe_prelu.ppe_prelu_bf.ppe_prelu_mult = 1;
    r.ppe_scale_hclamp = 0x7FFFFFFF, r.ppe_scale_lclamp = 0x80000000;
    r.ppe_misc.ppe_misc_bf.ppe_fp16_clamp = 1, r.ppe_fp_cfg.ppe_fp_cfg_bf.ppe_fp_bypass = 1;
    v.hwp_cmx_base_offset_ = -1;
    v.barriers_.wait_mask_ = barriers.wait_mask(s.ring), v.barriers_.post_mask_ = barriers.update_mask(s.ring);
    v.barriers_.group_ = program[layout.invariants + step * sizeof v + 280], v.barriers_.mask_ = program[layout.invariants + step * sizeof v + 281];  // (checked by the pretend NPU)
    v.barriers_sched_.start_after_ = barriers.start_after(), v.barriers_sched_.clean_after_ = barriers.clean_after(s.barriers());
    v.variant_count_ = 1, v.cluster_ = static_cast<uint8_t>(tile);
    static_assert(sizeof v == 304);
    differences += compare("invariant", v, program + layout.invariants + step * sizeof v);
  }
  {
    VpuDPUVariant v;
    memset(static_cast<void*>(&v), 0, sizeof v);
    auto& r = v.registers_;
    r.workload_size0.workload_size0_bf.workload_size_x = shape.width(), r.workload_size0.workload_size0_bf.workload_size_y = shape.height();
    r.workload_size1.workload_size1_bf.workload_size_z = 256;
    auto& o = r.offset_addr.offset_addr_bf;
    o.nthw_ntk = dpu_grid(shape).idu, o.dense_se = 1, o.shave_l2_cache_en = 1, o.wt_swizzle_sel = 1;
    r.te_end0.te_end0_bf.te_end_y = shape.height() - 1, r.te_end0.te_end0_bf.te_end_z = rows - 1, r.te_end1.te_end1_bf.te_end_x = shape.width() - 1;
    r.weight_size = 256, r.weight_num = rows;
    const uint32_t ring = 0x2E000000 + 17 * 1024 + 256 * sizeof(VpuDMATask) + step % 32 * sizeof(VpuDPUInvariant);
    memcpy(static_cast<void*>(&v.invariant_), &ring, 4);
    v.invariant_index_ = step, v.weight_table_offset_ = work + TileBuffers::table(buffer), v.wload_id_ = -1, v.cluster_ = static_cast<uint8_t>(tile);
    static_assert(sizeof v == 64);
    differences += compare("variant", v, program + layout.variants + step * sizeof v);
  }
  {
    VpuDMATask v;
    memset(static_cast<void*>(&v), 0, sizeof v);
    auto& d = v.transaction_;
    const TaskBarriers b = load_barriers(s, 0);
    const Copy copy = weights_copy(shape, at, 0);
    d.link_address = 0x2E000000 + 17 * 1024 + 2 * sizeof v;
    auto& c = d.cfg_link.cfg_bits;
    c.type = 1, c.burst_length = 255, c.critical = 1, c.skip_nr = 63, c.barrier_en = 1;
    d.src = copy.memory, d.dst = 0x2E000000 + 80 * 1024 + copy.cmx, d.length = copy.bytes;
    d.attr2d.src_width = d.attr2d.dst_width = copy.bytes, d.attr2d.src_stride = d.attr2d.dst_stride = static_cast<int32_t>(copy.bytes);
    d.barriers.prod_mask = b.update_mask(s.ring), d.barriers.cons_mask = b.wait_mask(s.ring);
    v.barriers_sched_.start_after_ = b.start_after(), v.barriers_sched_.clean_after_ = b.clean_after(s.barriers());
    static_assert(sizeof v == 128);
    differences += compare("copy", v, program + layout.loads + sizeof v);
  }
  {
    VpuMappedInference v;
    memset(static_cast<void*>(&v), 0, sizeof v);
    v.vpu_nnrt_api_ver = 7u << 16;
    v.task_storage_counts_.dma_count = 256, v.task_storage_counts_.dpu_invariant_count = 32, v.task_storage_counts_.dpu_variant_count = 256;
    v.task_storage_counts_.act_range_count = 32, v.task_storage_counts_.act_invo_count = 64;
    uint64_t list = at.program + layout.loads;
    for (uint32_t t = 0; t < shape.tiles; ++t) {
      uint64_t count = 0;
      for (uint32_t i = t; i < s.steps; i += shape.tiles) count += i < s.distance ? 4 : 3;
      v.dma_tasks[t].address = list, v.dma_tasks[t].count = count;
      list += count * sizeof(VpuDMATask);
    }
    v.invariants.address = at.program + layout.invariants, v.variants.address = at.program + layout.variants, v.invariants.count = v.variants.count = s.steps;
    v.barrier_configs.address = at.program + layout.barriers, v.barrier_configs.count = s.barriers();
    static_assert(sizeof v == 448);
    differences += compare("mapped inference", v, program + layout.mapped);
  }
  return differences;
}
#else
int check_headers_37xx(const MatmulShape&, const MatmulAddresses&, const uint8_t*) { return -1; }
#endif
