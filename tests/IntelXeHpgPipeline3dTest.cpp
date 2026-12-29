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

// Host test of docs/Hardware/Intel/XeHPG.md section 11.7 (IntelXeHpgPipeline3d.cpp). Every expected dword is worked out by hand from the
// field tables of XeHPG.Commands3D.md and XeHPG.Commands.md (not from the generated header), and the workaround choices from the rows of
// XeHPG.Workarounds.md section 4 for DG2-G10, DG2-G11, Meteor Lake H and Arrow Lake H:
//  - the mesh pipeline commands (controls, shaders, data, distribution, SBE and clip), the URB allocations with the limits of 1.4, the
//    URB reset after a task shader (Wa_16014390852), TBIMR tile passes and the null push constants, VFG and TE with their workarounds,
//    the CPS control buffer;
//  - XeHpgDrawState: geometry and mesh stages never together, the DS re-sent before tessellated draws (Wa_22018402687), the PIPE_CONTROL
//    after every third 3DPRIMITIVE (Wa_16014538804), indirect draws by register loads and by EXECUTE_INDIRECT_DRAW (Arrow Lake H), mesh
//    draws;
//  - every refusal, and every writer too short for a command or a sequence (nothing written, or the writer marked failed).
#include <stdio.h>
#include <vector>

#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPipeline3d.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity discrete(uint16_t id = 0x56A0) {
  XeHpgIdentity out;
  if (identify(id, 8, nullptr, &out) != XeHpgStatus::Ok) printf("identify failed\n");
  return out;
}

XeHpgIdentity integrated(uint16_t device, uint32_t release, uint32_t revision) {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl(release, revision);
  XeHpgIdentity out;
  if (identify(device, 0, &bar0.regs, &out) != XeHpgStatus::Ok) printf("identify failed\n");
  return out;
}

struct Batch {
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  explicit Batch(uint32_t dwords) : space(dwords + 1, 0xDEADBEEFu), w(ArrayView<uint32_t>(space.data(), dwords)) {}
  uint32_t operator[](uint32_t i) const { return space[i]; }
  uint32_t count() const { return static_cast<uint32_t>(w.count()); }
  bool equals(uint32_t at, std::initializer_list<uint32_t> dwords) const {
    uint32_t i = at;
    for (uint32_t d : dwords) {
      if (i >= count() || space[i] != d) {
        printf("  dword %u: 0x%08x, expected 0x%08x\n", i, i < space.size() ? space[i] : 0u, d);
        return false;
      }
      ++i;
    }
    return true;
  }
};

const XeHpgIdentity kDg2G10 = discrete(0x56A0);
const XeHpgIdentity kDg2G11 = discrete(0x56A5);

void test_helpers() {
  CHECK(mesh_stage_threads(128, XeHpgShaderSimd::Simd16) == 8);
  CHECK(mesh_stage_threads(33, XeHpgShaderSimd::Simd32) == 2);
  CHECK(mesh_stage_threads(1, XeHpgShaderSimd::Simd8) == 1);
  CHECK(urb_kib_per_slice(0) == 768 && urb_kib_per_slice(512) == 512);
  CHECK(urb_limits(XeHpgUrbStage::Vs).min_entries == 64 && urb_limits(XeHpgUrbStage::Vs).max_entries == 3832);
  CHECK(urb_limits(XeHpgUrbStage::Hs).min_entries == 0 && urb_limits(XeHpgUrbStage::Hs).max_entries == 1548);
  CHECK(urb_limits(XeHpgUrbStage::Ds).min_entries == 34 && urb_limits(XeHpgUrbStage::Ds).max_entries == 3576);
  CHECK(urb_limits(XeHpgUrbStage::Gs).min_entries == 2 && urb_limits(XeHpgUrbStage::Gs).max_entries == 1548);
  CHECK(urb_limits(XeHpgUrbStage::Task).max_entries == 1548 && urb_limits(XeHpgUrbStage::Mesh).max_entries == 1548);
  uint32_t c = 0, r = 0;
  CHECK(cps_control_extent(1920, 1080, &c, &r) && c == 240 && r == 135);
  CHECK(cps_control_extent(1921, 1, &c, &r) && c == 241 && r == 1);
  CHECK(!cps_control_extent(0, 8, &c, &r) && !cps_control_extent(8, 0, &c, &r));

  const XeHpgIdentity mtl = integrated(0x7D55, 70, 4);
  const XeHpgIdentity arl_h = integrated(0x7D51, 74, 0);
  CHECK(needs_null_push_constant_tbimr(kDg2G10) && needs_null_push_constant_tbimr(mtl) && needs_null_push_constant_tbimr(arl_h));
  CHECK(!needs_null_push_constant_tbimr(XeHpgIdentity{}));
  CHECK(needs_task_urb_reset(kDg2G10) && needs_task_urb_reset(kDg2G11) && !needs_task_urb_reset(mtl) && !needs_task_urb_reset(arl_h));
  CHECK(hardware_indirect_draw(arl_h) && !hardware_indirect_draw(mtl) && !hardware_indirect_draw(kDg2G10));
}

void test_mesh_controls() {
  Batch b(64);
  XeHpgMeshStageControl c;
  c.enable = true;
  c.max_threadgroups = 64;
  c.high_priority = true;
  c.statistics = true;
  c.scratch_space_buffer = 0x1000;
  CHECK(emit_mesh_control(b.w, c) == XeHpgStatus::Ok);
  CHECK(b.equals(0, {0x78770001u, 0xD0000040u, 0x00010000u}));
  c.fused_eu_dispatch = true;
  CHECK(emit_task_control(b.w, c) == XeHpgStatus::Ok);
  CHECK(b.equals(3, {0x787C0001u, 0xF0000040u, 0x00010000u}));
  CHECK(emit_mesh_control(b.w, XeHpgMeshStageControl{}) == XeHpgStatus::Ok);
  CHECK(b.equals(6, {0x78770001u, 0, 0}));
  // A disabled stage writes zeros whatever else is set.
  XeHpgMeshStageControl off = c;
  off.enable = false;
  CHECK(emit_task_control(b.w, off) == XeHpgStatus::Ok);
  CHECK(b.equals(9, {0x787C0001u, 0, 0}));
  const uint32_t at = b.count();
  XeHpgMeshStageControl bad = c;
  bad.scratch_space_buffer = 0x1010;
  CHECK(emit_mesh_control(b.w, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.max_threadgroups = 512;
  CHECK(emit_task_control(b.w, bad) == XeHpgStatus::BadArgument);
  CHECK(b.count() == at);

  XeHpgMeshDistribution d;
  d.mesh_distribution_disable = true;
  d.round_robin_free = true;
  d.mesh_batch_size = 3;
  d.task_batch_size = 4;
  CHECK(emit_mesh_distribution(b.w, d) == XeHpgStatus::Ok);
  CHECK(b.equals(at, {0x78780000u, 0x00001035u}));
  d.task_batch_size = 16;
  CHECK(emit_mesh_distribution(b.w, d) == XeHpgStatus::BadArgument);

  XeHpgTaskRedistribution r;
  r.mode = XeHpgTaskRedistributionMode::RoundRobinFree;
  r.level = XeHpgTaskRedistributionLevel::Bom;
  r.target_mesh_batch_size = 5;
  r.small_task_threshold = 3;
  r.local_bot_accumulator_threshold = 2;
  CHECK(emit_task_redistribution(b.w, r) == XeHpgStatus::Ok);
  CHECK(b.equals(at + 2, {0x78790000u, 0x00020C56u}));
  r.small_task_threshold = 8;
  CHECK(emit_task_redistribution(b.w, r) == XeHpgStatus::BadArgument);
  r.small_task_threshold = 0;
  r.mode = static_cast<XeHpgTaskRedistributionMode>(3);
  CHECK(emit_task_redistribution(b.w, r) == XeHpgStatus::BadArgument);

  XeHpgSbeMesh s{2, 1, 3, 4};
  CHECK(emit_sbe_mesh(b.w, s) == XeHpgStatus::Ok);
  CHECK(b.equals(at + 4, {0x78820000u, 0x00041822u}));
  s.per_vertex_read_length = 32;
  CHECK(emit_sbe_mesh(b.w, s) == XeHpgStatus::BadArgument);
  s.per_vertex_read_length = 0;
  s.per_primitive_read_offset = 64;
  CHECK(emit_sbe_mesh(b.w, s) == XeHpgStatus::BadArgument);

  XeHpgClipMesh clip{0x0F, 0xF0, true};
  CHECK(emit_clip_mesh(b.w, clip) == XeHpgStatus::Ok);
  CHECK(b.equals(at + 6, {0x78810000u, 0x0001F00Fu}));
  CHECK(b.count() == at + 8);

  XeHpgMeshStageData data;
  data.indirect_data_start = 0x40;
  for (uint32_t i = 0; i < 8; ++i) data.inline_data[i] = i + 1;
  CHECK(emit_mesh_shader_data(b.w, data) == XeHpgStatus::Ok);
  CHECK(b.equals(at + 8, {0x787B0008u, 0x40u, 1, 2, 3, 4, 5, 6, 7, 8}));
  CHECK(emit_task_shader_data(b.w, data) == XeHpgStatus::Ok);
  CHECK(b.equals(at + 18, {0x787E0008u, 0x40u, 1, 2, 3, 4, 5, 6, 7, 8}));
  data.indirect_data_start = 0x44;
  CHECK(emit_mesh_shader_data(b.w, data) == XeHpgStatus::BadArgument);
  CHECK(emit_task_shader_data(b.w, data) == XeHpgStatus::BadArgument);
  CHECK(b.count() == at + 28);
}

XeHpgMeshStageShader mesh_kernel() {
  XeHpgMeshStageShader s;
  s.kernel_start = 0x1000;
  s.local_x = 128;
  s.simd = XeHpgShaderSimd::Simd16;
  s.message_simd = XeHpgShaderSimd::Simd16;
  s.slm_bytes = 4096;           // code 3
  s.preferred_slm_bytes = 0;    // code 8
  s.barriers = 1;
  s.indirect_data_length = 64;
  s.emit_inline = true;
  return s;
}

void test_mesh_shaders() {
  const XeHpgIdentity mtl = integrated(0x7D55, 70, 4);
  XeHpgMeshOutput out;
  out.max_primitives = 256;
  out.per_primitive_pitch = 2;
  out.per_vertex_pitch = 3;
  out.index_format = XeHpgMeshIndexFormat::U32;
  out.topology = XeHpgMeshTopology::Triangle;
  out.per_primitive_data = true;
  {
    Batch b(16);
    CHECK(emit_mesh_shader(kDg2G10, b.w, mesh_kernel(), out) == XeHpgStatus::Ok && b.count() == 8);
    CHECK(b.equals(0, {0x787A0006u, 0x1000u, 0, 0x7Fu, 0x18030008u, 0x50080040u, 0x0000FFFFu, 0xA63020FFu}));
    CHECK(emit_task_shader(mtl, b.w, mesh_kernel()) == XeHpgStatus::Ok && b.count() == 15);
    CHECK(b.equals(8, {0x787D0005u, 0x1000u, 0, 0x7Fu, 0x18030008u, 0x50080040u, 0x0000FFFFu}));
  }
  {
    // 100 threads in SIMD32: 4 threads, the last with 4 channels; every flag of dword 3 and 5; rounding RTZ, 64 KiB SLM, 256 KiB preferred.
    XeHpgMeshStageShader s = mesh_kernel();
    s.kernel_start = 0x0000'0012'3456'7840ull;
    s.local_x = 100;
    s.simd = XeHpgShaderSimd::Simd32;
    s.message_simd = XeHpgShaderSimd::Simd8;
    s.software_exception = s.mask_stack_exception = s.alternate_floating_point = s.single_program_flow = s.denorm_set_by_kernel = true;
    s.l3_prefetch_disable = s.emit_local_id_x = s.accesses_uav = s.xp0_required = true;
    s.emit_inline = false;
    s.systolic = true;
    s.rounding = XeHpgRounding::Rtz;
    s.slm_bytes = 64 * 1024;             // code 7
    s.preferred_slm_bytes = 256 * 1024;  // code 15
    s.barriers = 0;
    s.indirect_data_length = 128 * 1024 - 1;
    Batch b(8);
    CHECK(emit_task_shader(kDg2G10, b.w, s) == XeHpgStatus::Ok);
    // dword 3: 99 | 1<<10 | 1<<11 | 1<<16 | 1<<18 | 1<<19; dword 4: 4 | 7<<16 | 3<<22 | 15<<24; dword 5: 0x1FFFF | bits 17, 18, 20, 21, 22
    // | message SIMD8 (0) | SIMD32 (2 << 30).
    CHECK(b.equals(0, {0x787D0005u, 0x34567840u, 0x12u, 0x000D0C63u, 0x0FC70004u, 0x8077FFFFu, 0x0000000Fu}));
    Batch u(8);
    CHECK(emit_task_shader(mtl, u.w, s) == XeHpgStatus::Unsupported && u.count() == 0);
    CHECK(emit_task_shader(integrated(0x7D51, 74, 0), u.w, s) == XeHpgStatus::Ok && u.count() == 7);
  }
  // Refusals: nothing written.
  Batch b(16);
  auto refused = [&](XeHpgMeshStageShader s, XeHpgMeshOutput o) {
    const bool mesh = emit_mesh_shader(kDg2G10, b.w, s, o) == XeHpgStatus::BadArgument;
    return mesh && b.count() == 0;
  };
  XeHpgMeshStageShader s = mesh_kernel();
  s.kernel_start = 0x1020;
  CHECK(refused(s, out));
  s = mesh_kernel();
  s.kernel_start = uint64_t{1} << 48;
  CHECK(refused(s, out));
  s = mesh_kernel();
  s.local_x = 0;
  CHECK(refused(s, out));
  s.local_x = 1025;
  CHECK(refused(s, out));
  s = mesh_kernel();
  s.slm_bytes = 64 * 1024 + 1;
  CHECK(refused(s, out));
  s = mesh_kernel();
  s.preferred_slm_bytes = 256 * 1024 + 1;
  CHECK(refused(s, out));
  s = mesh_kernel();
  s.barriers = 8;
  CHECK(refused(s, out));
  s = mesh_kernel();
  s.indirect_data_length = 128 * 1024;
  CHECK(refused(s, out));
  s = mesh_kernel();
  s.simd = static_cast<XeHpgShaderSimd>(3);
  CHECK(refused(s, out));
  XeHpgMeshOutput o = out;
  o.max_primitives = 0;
  CHECK(refused(mesh_kernel(), o));
  o.max_primitives = 1025;
  CHECK(refused(mesh_kernel(), o));
  o = out;
  o.index_format = static_cast<XeHpgMeshIndexFormat>(2);
  CHECK(refused(mesh_kernel(), o));
  o = out;
  o.topology = static_cast<XeHpgMeshTopology>(3);
  CHECK(refused(mesh_kernel(), o));
  o = out;
  o.per_vertex_pitch = 32;
  CHECK(refused(mesh_kernel(), o));
  CHECK(emit_task_shader(XeHpgIdentity{}, b.w, mesh_kernel()) == XeHpgStatus::BadArgument && b.count() == 0);
  o = out;
  o.max_primitives = 1024;
  CHECK(emit_mesh_shader(kDg2G10, b.w, mesh_kernel(), o) == XeHpgStatus::Ok && (b[7] & 0x3FFu) == 1023);
  // Too short a writer: NoSpace, nothing written.
  for (uint32_t n = 0; n < 8; ++n) {
    Batch t(n);
    CHECK(emit_mesh_shader(kDg2G10, t.w, mesh_kernel(), out) == XeHpgStatus::NoSpace && t.count() == 0);
  }
}

void test_urb() {
  Batch b(64);
  XeHpgUrbAllocation a{3, 4, 5, 128, 256};
  CHECK(emit_urb_allocation(b.w, XeHpgUrbStage::Vs, a) == XeHpgStatus::Ok);
  CHECK(b.equals(0, {0x78580001u, 0x00A01003u, 0x01000080u}));
  const uint32_t headers[] = {0x78580001u, 0x78590001u, 0x785A0001u, 0x785B0001u, 0x78800001u, 0x787F0001u};
  for (uint32_t i = 0; i < kUrbStageCount; ++i) {
    Batch one(3);
    CHECK(emit_urb_allocation(one.w, static_cast<XeHpgUrbStage>(i), a) == XeHpgStatus::Ok);
    CHECK(one.equals(0, {headers[i], 0x00A01003u, 0x01000080u}));
  }
  const uint32_t at = b.count();
  auto refused = [&](XeHpgUrbStage stage, XeHpgUrbAllocation x) { return emit_urb_allocation(b.w, stage, x) == XeHpgStatus::BadArgument; };
  CHECK(refused(XeHpgUrbStage::Vs, {0, 0, 0, 63, 0}));
  CHECK(refused(XeHpgUrbStage::Vs, {0, 0, 0, 64, 3833}));
  CHECK(refused(XeHpgUrbStage::Ds, {0, 0, 0, 33, 0}));
  CHECK(refused(XeHpgUrbStage::Gs, {0, 0, 0, 0, 1}));
  CHECK(refused(XeHpgUrbStage::Hs, {0, 0, 0, 1549, 0}));
  CHECK(refused(XeHpgUrbStage::Mesh, {0, 0, 0, 0, 1549}));
  CHECK(refused(XeHpgUrbStage::Task, {1024, 0, 0, 0, 0}));
  CHECK(refused(XeHpgUrbStage::Task, {0, 256, 0, 0, 0}));
  CHECK(refused(XeHpgUrbStage::Task, {0, 0, 256, 0, 0}));
  CHECK(refused(static_cast<XeHpgUrbStage>(6), a));
  CHECK(b.count() == at);
  CHECK(emit_urb_allocation(b.w, XeHpgUrbStage::Vs, {0, 0, 0, 0, 0}) == XeHpgStatus::Ok);       // a stage that is off
  CHECK(emit_urb_allocation(b.w, XeHpgUrbStage::Ds, {1, 0, 0, 34, 3576}) == XeHpgStatus::Ok);
  CHECK(emit_urb_allocation(b.w, XeHpgUrbStage::Gs, {1, 0, 0, 2, 1548}) == XeHpgStatus::Ok);
  CHECK(emit_urb_allocation(b.w, XeHpgUrbStage::Task, {1, 0, 0, 1, 1}) == XeHpgStatus::Ok);

  // Wa_16014390852 on DG2: six zero allocations in the order VS, HS, DS, GS, MESH, TASK, then the post-sync write.
  Batch r(kTaskUrbResetDwords);
  CHECK(emit_task_urb_reset(kDg2G10, r.w, 0x1'2345'6780ull) == XeHpgStatus::Ok && r.count() == 24);
  CHECK(r.equals(0, {0x78580001u, 0, 0, 0x78590001u, 0, 0, 0x785A0001u, 0, 0, 0x785B0001u, 0, 0, 0x787F0001u, 0, 0, 0x78800001u, 0, 0}));
  CHECK(r.equals(18, {0x7A000004u, 0x00004000u, 0x23456780u, 0x1u, 0, 0}));
  Batch m(32);
  CHECK(emit_task_urb_reset(integrated(0x7D55, 70, 4), m.w, 0x1000) == XeHpgStatus::Ok && m.count() == 0);
  CHECK(emit_task_urb_reset(kDg2G10, m.w, 0) == XeHpgStatus::BadArgument);
  CHECK(emit_task_urb_reset(kDg2G10, m.w, 0x1004) == XeHpgStatus::BadArgument);
  CHECK(emit_task_urb_reset(kDg2G10, m.w, uint64_t{1} << 48) == XeHpgStatus::BadArgument);
  CHECK(m.count() == 0 && m.w.ok());
  for (uint32_t n = 0; n < kTaskUrbResetDwords; ++n) {
    Batch t(n);
    CHECK(emit_task_urb_reset(kDg2G10, t.w, 0x1000) == XeHpgStatus::NoSpace && t.count() == 0);
  }
}

void test_tbimr() {
  XeHpgTbimrTiling t{256, 128, 3, true, true};
  uint32_t across = 0, down = 0;
  CHECK(tbimr_tile_counts(1920, 1080, t, &across, &down) && across == 8 && down == 9);
  CHECK(tbimr_tile_counts(2048, 1024, t, &across, &down) && across == 8 && down == 8);
  Batch b(16);
  CHECK(emit_tbimr_tile_pass_info(b.w, 1920, 1080, t) == XeHpgStatus::Ok);
  CHECK(b.equals(0, {0x786E0002u, 0x01000080u, 0x00080009u, 0x0000001Du}));
  CHECK(emit_tbimr_tile_pass_info(b.w, 0, 1080, t) == XeHpgStatus::BadArgument);
  CHECK(emit_tbimr_tile_pass_info(b.w, 1920, 0, t) == XeHpgStatus::BadArgument);
  CHECK(emit_tbimr_tile_pass_info(b.w, 1920, 1080, {0, 128, 0, false, false}) == XeHpgStatus::BadArgument);
  CHECK(emit_tbimr_tile_pass_info(b.w, 1920, 1080, {256, 0, 0, false, false}) == XeHpgStatus::BadArgument);
  CHECK(emit_tbimr_tile_pass_info(b.w, 1920, 1080, {16384, 128, 0, false, false}) == XeHpgStatus::BadArgument);
  CHECK(emit_tbimr_tile_pass_info(b.w, 70000, 16, {1, 16, 0, false, false}) == XeHpgStatus::BadArgument);
  CHECK(emit_tbimr_tile_pass_info(b.w, 1920, 1080, {256, 128, 8, false, false}) == XeHpgStatus::BadArgument);
  CHECK(b.count() == 4);
  CHECK(emit_null_ps_push_constants(b.w, 3) == XeHpgStatus::Ok);
  CHECK(b.equals(4, {0x786D1000u, 0x00000006u}));
  CHECK(emit_null_ps_push_constants(b.w, 64) == XeHpgStatus::BadArgument && b.count() == 6);
  Batch s(3);
  CHECK(emit_tbimr_tile_pass_info(s.w, 1920, 1080, t) == XeHpgStatus::NoSpace && s.count() == 0);
  Batch s1(1);
  CHECK(emit_null_ps_push_constants(s1.w, 0) == XeHpgStatus::NoSpace && s1.count() == 0);
}

void test_vfg_te() {
  const XeHpgIdentity mtl = integrated(0x7D55, 70, 4);
  const XeHpgIdentity arl_h = integrated(0x7D51, 74, 0);
  CHECK(vfg_granularity(kDg2G10, true) == 1 && vfg_granularity(mtl, true) == 1 && vfg_granularity(arl_h, true) == 1);
  CHECK(vfg_granularity(kDg2G10, false) == 0);
  CHECK(vfg_threshold_disable(kDg2G10) && vfg_threshold_disable(kDg2G11) && !vfg_threshold_disable(mtl) && !vfg_threshold_disable(arl_h));
  CHECK(vfg_distribution_mode(true) == 0 && vfg_distribution_mode(false) == 1);

  Batch b(32);
  XeHpgVfgState v;
  v.tessellation = true;
  v.primitive_id = true;
  v.list1_scale = 1, v.list2_scale = 2, v.list3_scale = 3, v.listn_scale = 4, v.strip_scale = 5, v.patch_scale = 6;
  v.patch_multiplier = 7;
  CHECK(emit_vfg(kDg2G10, b.w, v) == XeHpgStatus::Ok);
  CHECK(b.equals(0, {0x78570002u, 0x00000005u, 0x04030201u, 0x00070605u}));
  XeHpgVfgState plain;
  plain.list_cut_index = true;
  CHECK(emit_vfg(mtl, b.w, plain) == XeHpgStatus::Ok);
  CHECK(b.equals(4, {0x78570002u, 0x00000018u, 0, 0}));
  v.strip_scale = 8;
  CHECK(emit_vfg(kDg2G10, b.w, v) == XeHpgStatus::BadArgument);
  v.strip_scale = 0;
  v.patch_multiplier = 32;
  CHECK(emit_vfg(kDg2G10, b.w, v) == XeHpgStatus::BadArgument);
  CHECK(emit_vfg(XeHpgIdentity{}, b.w, plain) == XeHpgStatus::BadArgument && b.count() == 8);

  CHECK(te_distribution(kDg2G10, false, false) == XeHpgTeDistribution::Off);
  CHECK(te_distribution(kDg2G10, true, false) == XeHpgTeDistribution::RoundRobinStrict);   // Wa_22012699309
  CHECK(te_distribution(kDg2G11, true, false) == XeHpgTeDistribution::RoundRobinFree);     // not on G11
  CHECK(te_distribution(kDg2G10, true, true) == XeHpgTeDistribution::Off);                 // Wa_14015055625
  CHECK(te_distribution(kDg2G11, true, true) == XeHpgTeDistribution::Off);
  CHECK(te_distribution(mtl, true, true) == XeHpgTeDistribution::RoundRobinFree);
  CHECK(te_distribution(discrete(0x56C0), true, false) == XeHpgTeDistribution::RoundRobinStrict);   // ATS-M Flex 170 (G10 silicon)

  XeHpgTessellation t;
  t.enable = true;
  t.domain = XeHpgTeDomain::Tri;
  t.topology = XeHpgTeTopology::TriCcw;
  t.partitioning = XeHpgTePartitioning::OddFractional;
  t.header_layout = XeHpgPatchHeaderLayout::Reversed;
  t.float16_factors = true;
  t.scale_factor_enable = true;
  t.scale_factor_bits = 0x3F800000u;   // 1.0
  t.small_patch_threshold = 2;
  t.target_block_size = 5;
  t.local_bop_accumulator_threshold = 1;
  Batch te(32);
  CHECK(emit_te(kDg2G10, te.w, t) == XeHpgStatus::Ok);
  CHECK(te.equals(0, {0x781C0003u, 0x56985311u, 0x427C0000u, 0x42800000u, 0x3F800000u}));
  CHECK(emit_te(kDg2G11, te.w, t) == XeHpgStatus::Ok);
  CHECK(te.equals(5, {0x781C0003u, 0x56989311u}));
  XeHpgTessellation pid = t;
  pid.primitive_id = true;
  CHECK(emit_te(kDg2G10, te.w, pid) == XeHpgStatus::Ok);
  CHECK(te.equals(10, {0x781C0003u, 0x56981311u}));
  CHECK(emit_te(mtl, te.w, XeHpgTessellation{}) == XeHpgStatus::Ok);
  CHECK(te.equals(15, {0x781C0003u, 0, 0, 0, 0}));
  const uint32_t at = te.count();
  XeHpgTessellation bad = t;
  bad.header_layout = static_cast<XeHpgPatchHeaderLayout>(1);
  CHECK(emit_te(kDg2G10, te.w, bad) == XeHpgStatus::BadArgument);
  bad = t;
  bad.max_factor_odd_bits = 0xBF800000u;   // -1.0
  CHECK(emit_te(kDg2G10, te.w, bad) == XeHpgStatus::BadArgument);
  bad = t;
  bad.max_factor_even_bits = 0x7FC00000u;  // NaN
  CHECK(emit_te(kDg2G10, te.w, bad) == XeHpgStatus::BadArgument);
  bad = t;
  bad.scale_factor_bits = 0x7F800000u;     // infinity
  CHECK(emit_te(kDg2G10, te.w, bad) == XeHpgStatus::BadArgument);
  bad = t;
  bad.target_block_size = 16;
  CHECK(emit_te(kDg2G10, te.w, bad) == XeHpgStatus::BadArgument);
  bad = t;
  bad.domain = static_cast<XeHpgTeDomain>(3);
  CHECK(emit_te(kDg2G10, te.w, bad) == XeHpgStatus::BadArgument);
  bad = t;
  bad.partitioning = static_cast<XeHpgTePartitioning>(3);
  CHECK(emit_te(kDg2G10, te.w, bad) == XeHpgStatus::BadArgument);
  CHECK(te.count() == at);
  Batch s(4);
  CHECK(emit_te(kDg2G10, s.w, t) == XeHpgStatus::NoSpace && s.count() == 0);
}

void test_cps() {
  XeHpgCpsBuffer c;
  c.address = 0x1'0000'0000ull;
  c.surface_type = 1;
  c.pitch = 239;
  c.width = 239;
  c.height = 134;
  c.tiling = XeHpgCpsTiling::Tile4;
  c.compressed = true;
  c.mocs_index = 2;
  c.qpitch = 5;
  c.lod = 1;
  c.mip_tail_start_lod = 15;
  c.minimum_array_element = 2;
  c.render_target_view_extent = 3;
  Batch b(16);
  CHECK(emit_cps_control_buffer(b.w, c) == XeHpgStatus::Ok);
  CHECK(b.equals(0, {0x78830006u, 0x220000EFu, 0, 1, 0x010C01DEu, 0x00000204u, 0xFC000000u, 0x00610005u}));
  XeHpgCpsBuffer bad = c;
  bad.tiling = static_cast<XeHpgCpsTiling>(2);
  CHECK(emit_cps_control_buffer(b.w, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.address = 0x0000'8000'0000'0000ull;
  CHECK(emit_cps_control_buffer(b.w, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.width = 1u << 14;
  CHECK(emit_cps_control_buffer(b.w, bad) == XeHpgStatus::BadArgument);
  bad = c;
  bad.mocs_index = 64;
  CHECK(emit_cps_control_buffer(b.w, bad) == XeHpgStatus::BadArgument);
  CHECK(b.count() == 8);
  bad = c;
  bad.address = 0xFFFF'8000'0000'0000ull;   // canonical upper half
  CHECK(emit_cps_control_buffer(b.w, bad) == XeHpgStatus::Ok && b[10] == 0 && b[11] == 0xFFFF8000u);
}

std::vector<uint32_t> ds_packet() {
  std::vector<uint32_t> ds(11);
  ds[0] = 0x781D0009u;
  for (uint32_t i = 1; i < 11; ++i) ds[i] = 0x100 + i;
  return ds;
}

void test_draws_dg2() {
  XeHpgDrawState state(kDg2G10);
  Batch b(256);
  CHECK(state.set_stages(b.w, {true, false, false, false, false, true}, 0x1000) == XeHpgStatus::BadArgument);   // VS with mesh
  CHECK(state.set_stages(b.w, {false, false, false, false, true, false}, 0x1000) == XeHpgStatus::BadArgument);  // task without mesh
  CHECK(state.set_stages(b.w, {false, false, false, true, true, true}, 0x1000) == XeHpgStatus::BadArgument);    // GS with mesh
  CHECK(state.set_stages(b.w, {true, true, true, false, false, false}, 0x1000) == XeHpgStatus::Ok && b.count() == 0);

  XeHpgDraw d;
  d.topology = 4;
  d.vertex_count = 3;
  CHECK(state.draw(b.w, d) == XeHpgStatus::NotReady && b.count() == 0);   // tessellated, no DS remembered yet (Wa_22018402687)
  std::vector<uint32_t> bad_ds = ds_packet();
  bad_ds[0] = 0x781E0009u;
  CHECK(state.remember_ds(ArrayView<const uint32_t>(bad_ds.data(), 11)) == XeHpgStatus::BadArgument);
  const std::vector<uint32_t> ds = ds_packet();
  CHECK(state.remember_ds(ArrayView<const uint32_t>(ds.data(), 10)) == XeHpgStatus::BadArgument);
  CHECK(state.remember_ds(ArrayView<const uint32_t>(ds.data(), 11)) == XeHpgStatus::Ok);

  for (uint32_t n = 0; n < 3; ++n) CHECK(state.draw(b.w, d) == XeHpgStatus::Ok);
  // DS, 3DPRIMITIVE three times, then the Wa_16014538804 PIPE_CONTROL.
  CHECK(b.count() == 3 * 18 + 6);
  for (uint32_t n = 0; n < 3; ++n) {
    CHECK(b.equals(n * 18, {0x781D0009u, 0x101, 0x102, 0x103, 0x104, 0x105, 0x106, 0x107, 0x108, 0x109, 0x10A}));
    CHECK(b.equals(n * 18 + 11, {0x7B000005u, 4, 3, 0, 1, 0, 0}));
  }
  CHECK(b.equals(54, {0x7A000004u, 0, 0, 0, 0, 0}));
  CHECK(state.primitives_since_flush() == 0);
  // A writer too short for the draw and the flush: nothing written.
  CHECK(state.draw(b.w, d) == XeHpgStatus::Ok && state.primitives_since_flush() == 1);
  CHECK(state.draw(b.w, d) == XeHpgStatus::Ok && state.primitives_since_flush() == 2);
  {
    Batch t(18 + 5);
    CHECK(state.draw(t.w, d) == XeHpgStatus::NoSpace && t.count() == 0 && state.primitives_since_flush() == 2);
    Batch u(18 + 6);
    CHECK(state.draw(u.w, d) == XeHpgStatus::Ok && u.count() == 24 && state.primitives_since_flush() == 0);
  }
  // Not tessellated: no DS. A base vertex on a non-indexed draw is refused; an indexed one is signed.
  CHECK(state.set_stages(b.w, {true, false, false, false, false, false}, 0x1000) == XeHpgStatus::Ok);
  const uint32_t at = b.count();
  XeHpgDraw idx = d;
  idx.base_vertex = -5;
  CHECK(state.draw(b.w, idx) == XeHpgStatus::BadArgument && b.count() == at);
  idx.indexed = true;
  idx.instance_count = 2;
  idx.start_instance = 7;
  idx.start_vertex = 9;
  idx.predicate = idx.uav_coherency = idx.tbimr = true;
  CHECK(state.draw(b.w, idx) == XeHpgStatus::Ok);
  CHECK(b.equals(at, {0x7B002305u, 0x104u, 3, 9, 2, 7, 0xFFFFFFFBu}));
  idx.topology = 64;
  CHECK(state.draw(b.w, idx) == XeHpgStatus::BadArgument && b.count() == at + 7);

  // Leaving a task shader: the Wa_16014390852 reset first.
  CHECK(state.set_stages(b.w, {false, false, false, false, true, true}, 0x1000) == XeHpgStatus::Ok);
  CHECK(state.draw(b.w, d) == XeHpgStatus::NotReady);
  const uint32_t before = b.count();
  CHECK(state.set_stages(b.w, {true, false, false, false, false, false}, 0) == XeHpgStatus::BadArgument && state.stages().task);
  CHECK(state.set_stages(b.w, {true, false, false, false, false, false}, 0x2000) == XeHpgStatus::Ok && !state.stages().task);
  CHECK(b.count() == before + kTaskUrbResetDwords);
  CHECK(b.equals(before, {0x78580001u, 0, 0}) && b.equals(before + 18, {0x7A000004u, 0x00004000u, 0x2000u, 0, 0, 0}));

  // Indirect draws on DG2: register loads; the PIPE_CONTROL counting goes on.
  XeHpgIndirectDraw ind;
  ind.arguments = 0x1'0000'1000ull;
  ind.topology = 4;
  Batch c(64);
  CHECK(state.draw_indirect(c.w, ind) == XeHpgStatus::Ok && c.count() == 19 + 7);
  CHECK(c.equals(0, {0x14800002u, 0x2430u, 0x1000u, 1u, 0x14800002u, 0x2438u, 0x1004u, 1u, 0x14800002u, 0x2434u, 0x1008u, 1u}));
  CHECK(c.equals(12, {0x14800002u, 0x243Cu, 0x100Cu, 1u, 0x11000001u, 0x2440u, 0}));
  CHECK(c.equals(19, {0x7B000405u, 4, 0, 0, 0, 0, 0}));
}

void test_draws_integrated() {
  const XeHpgIdentity mtl = integrated(0x7D55, 70, 4);
  XeHpgDrawState state(mtl);
  Batch b(128);
  CHECK(state.set_stages(b.w, {true, false, false, false, false, false}, 0) == XeHpgStatus::Ok);
  XeHpgDraw d;
  d.vertex_count = 6;
  for (uint32_t n = 0; n < 4; ++n) CHECK(state.draw(b.w, d) == XeHpgStatus::Ok);
  CHECK(b.count() == 28 && state.primitives_since_flush() == 0);   // no flush on Meteor Lake
  // Tessellated on Meteor Lake: Wa_22018402687 applies there too.
  CHECK(state.set_stages(b.w, {true, true, true, false, false, false}, 0) == XeHpgStatus::Ok);
  CHECK(state.draw(b.w, d) == XeHpgStatus::NotReady);
  const std::vector<uint32_t> ds = ds_packet();
  CHECK(state.remember_ds(ArrayView<const uint32_t>(ds.data(), 11)) == XeHpgStatus::Ok);
  CHECK(state.draw(b.w, d) == XeHpgStatus::Ok && b.count() == 28 + 18);

  // Indexed indirect: five loads.
  CHECK(state.set_stages(b.w, {true, false, false, false, false, false}, 0) == XeHpgStatus::Ok);
  XeHpgIndirectDraw ind;
  ind.format = XeHpgIndirectFormat::DrawIndexed;
  ind.arguments = 0x2000;
  ind.topology = 5;
  Batch c(64);
  CHECK(state.draw_indirect(c.w, ind) == XeHpgStatus::Ok && c.count() == 27);
  CHECK(c.equals(0, {0x14800002u, 0x2430u, 0x2000u, 0, 0x14800002u, 0x2438u, 0x2004u, 0, 0x14800002u, 0x2434u, 0x2008u, 0}));
  CHECK(c.equals(12, {0x14800002u, 0x2440u, 0x200Cu, 0, 0x14800002u, 0x243Cu, 0x2010u, 0}));
  CHECK(c.equals(20, {0x7B000405u, 0x105u, 0, 0, 0, 0, 0}));
  // What needs the hardware's unrolling.
  XeHpgIndirectDraw x = ind;
  x.count_buffer = 0x3000;
  CHECK(state.draw_indirect(c.w, x) == XeHpgStatus::Unsupported);
  x = ind;
  x.max_count = 2;
  CHECK(state.draw_indirect(c.w, x) == XeHpgStatus::Unsupported);
  x = ind;
  x.arguments = 0x2002;
  CHECK(state.draw_indirect(c.w, x) == XeHpgStatus::BadArgument);
  x.arguments = 0;
  CHECK(state.draw_indirect(c.w, x) == XeHpgStatus::BadArgument);
  x = ind;
  x.max_count = 0;
  CHECK(state.draw_indirect(c.w, x) == XeHpgStatus::BadArgument);
  x = ind;
  x.format = XeHpgIndirectFormat::Mesh3d;
  CHECK(state.draw_indirect(c.w, x) == XeHpgStatus::NotReady);   // the mesh stage is off
  CHECK(c.count() == 27 && c.w.ok());
  // Every writer too short for the sequence: nothing written.
  for (uint32_t n = 0; n < 27; ++n) {
    Batch t(n);
    CHECK(state.draw_indirect(t.w, ind) == XeHpgStatus::NoSpace && t.count() == 0);
  }

  // Mesh draws.
  CHECK(state.set_stages(b.w, {false, false, false, false, false, true}, 0) == XeHpgStatus::Ok);
  CHECK(state.draw(b.w, d) == XeHpgStatus::NotReady);
  CHECK(state.draw_indirect(c.w, ind) == XeHpgStatus::NotReady);
  x.format = XeHpgIndirectFormat::Mesh3d;
  CHECK(state.draw_indirect(c.w, x) == XeHpgStatus::Unsupported);   // no unrolling on Meteor Lake
  Batch m(16);
  const uint32_t g1[3] = {5, 1, 1}, s1[3] = {2, 0, 0};
  CHECK(state.draw_mesh(m.w, g1, s1, false, false, false) == XeHpgStatus::Ok);
  CHECK(m.equals(0, {0x7B010001u, 5, 2}));
  const uint32_t g3[3] = {2, 3, 4}, s0[3] = {0, 0, 0};
  CHECK(state.draw_mesh(m.w, g3, s0, true, true, true) == XeHpgStatus::Ok);
  CHECK(m.equals(3, {0x7B022302u, 2, 3, 4}));
  CHECK(state.draw_mesh(m.w, g3, s1, false, false, false) == XeHpgStatus::BadArgument);
  const uint32_t g0[3] = {0, 1, 1};
  CHECK(state.draw_mesh(m.w, g0, s0, false, false, false) == XeHpgStatus::BadArgument);
  CHECK(m.count() == 7);
  Batch m2(2);
  CHECK(state.draw_mesh(m2.w, g1, s1, false, false, false) == XeHpgStatus::NoSpace && m2.count() == 0);
  CHECK(state.set_stages(b.w, {true, false, false, false, false, false}, 0) == XeHpgStatus::Ok);
  CHECK(state.draw_mesh(m.w, g1, s1, false, false, false) == XeHpgStatus::NotReady);
}

void test_draws_arrow_lake_h() {
  const XeHpgIdentity arl_h = integrated(0x7D51, 74, 0);
  XeHpgDrawState state(arl_h);
  Batch b(64);
  CHECK(state.set_stages(b.w, {true, false, false, false, false, false}, 0) == XeHpgStatus::Ok);
  XeHpgIndirectDraw ind;
  ind.format = XeHpgIndirectFormat::DrawIndexed;
  ind.arguments = 0x2000;
  ind.count_buffer = 0x1'0000'3000ull;
  ind.max_count = 16;
  ind.mocs_index = 2;
  ind.predicate = true;
  CHECK(state.draw_indirect(b.w, ind) == XeHpgStatus::Ok && b.count() == 6);
  CHECK(b.equals(0, {0x7C002504u, 16, 0x3001u, 1, 0x2000u, 0}));
  XeHpgIndirectDraw plain;
  plain.arguments = 0x4000;
  plain.tbimr = true;
  CHECK(state.draw_indirect(b.w, plain) == XeHpgStatus::Ok);
  CHECK(b.equals(6, {0x7C000204u, 1, 0, 0, 0x4000u, 0}));
  XeHpgIndirectDraw bad = ind;
  bad.mocs_index = 16;
  CHECK(state.draw_indirect(b.w, bad) == XeHpgStatus::BadArgument);
  bad = ind;
  bad.count_buffer = 0x3002;
  CHECK(state.draw_indirect(b.w, bad) == XeHpgStatus::BadArgument);
  CHECK(b.count() == 12);
  CHECK(state.set_stages(b.w, {false, false, false, false, true, true}, 0x1000) == XeHpgStatus::Ok);
  XeHpgIndirectDraw mesh;
  mesh.format = XeHpgIndirectFormat::Mesh1d;
  mesh.arguments = 0x5000;
  CHECK(state.draw_indirect(b.w, mesh) == XeHpgStatus::Ok);
  CHECK(b.equals(12, {0x7C000C04u, 1, 0, 0, 0x5000u, 0}));
  CHECK(state.draw_indirect(b.w, ind) == XeHpgStatus::NotReady);
  // Leaving the task shader on Arrow Lake H: no reset (the workaround is DG2 / ATS-M only).
  const uint32_t at = b.count();
  CHECK(state.set_stages(b.w, {true, false, false, false, false, false}, 0x1000) == XeHpgStatus::Ok && b.count() == at);
  Batch t(5);
  CHECK(state.draw_indirect(t.w, ind) == XeHpgStatus::NoSpace && t.count() == 0);
}

}  // namespace

int main() {
  test_helpers();
  test_mesh_controls();
  test_mesh_shaders();
  test_urb();
  test_tbimr();
  test_vfg_te();
  test_cps();
  test_draws_dg2();
  test_draws_integrated();
  test_draws_arrow_lake_h();
  if (g_failed) {
    printf("IntelXeHpgPipeline3dTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgPipeline3dTest: all passed\n");
  return 0;
}
