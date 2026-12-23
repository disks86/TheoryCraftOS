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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_a6xx {

using adreno_cs::WriterError;
namespace op = adreno_cs::op;

namespace {

// The events of the 11.8 table: code, and whether it writes a value. Indexed by code (0x00-0x3f); 0 = not an A6xx event of the table.
enum : uint8_t { kNone = 0, kPlain = 1, kValue = 2 };
constexpr uint8_t kEventKinds[64] = {
    // 0x00-0x0f
    kNone, kNone, kNone, kNone, kValue, kNone, kNone, kNone, kNone, kPlain, kNone, kPlain, kPlain, kPlain, kPlain, kPlain,
    // 0x10-0x1f
    kPlain, kPlain, kPlain, kPlain, kPlain, kPlain, kValue, kNone, kPlain, kPlain, kValue, kNone, kValue, kValue, kPlain, kNone,
    // 0x20-0x2f
    kNone, kNone, kNone, kNone, kNone, kPlain, kPlain, kNone, kNone, kNone, kNone, kNone, kPlain, kPlain, kNone, kNone,
    // 0x30-0x3f
    kNone, kPlain, kNone, kNone, kNone, kNone, kNone, kNone, kNone, kNone, kNone, kNone, kNone, kNone, kNone, kPlain,
};

constexpr uint32_t kGroupAll = adreno_cs::kDrawStateFlagBinning | adreno_cs::kDrawStateFlagGmem | adreno_cs::kDrawStateFlagSysmem;
constexpr uint32_t kGroupDraw = adreno_cs::kDrawStateFlagGmem | adreno_cs::kDrawStateFlagSysmem;
// 11.2, indexed by group id.
constexpr uint32_t kGroupPasses[kStateGroupCount] = {
    kGroupAll,  kGroupDraw, adreno_cs::kDrawStateFlagBinning, kGroupDraw, kGroupAll,   // 0-4
    kGroupAll,  kGroupAll,  kGroupAll,  kGroupAll,  kGroupAll,                         // 5-9
    kGroupAll,  kGroupAll,  kGroupAll,  kGroupAll,  kGroupAll,  kGroupDraw,            // 10-15 (FS_TEX: GMEM, SYSMEM)
    kGroupAll,  kGroupAll,  kGroupAll,  kGroupAll,  kGroupAll,  kGroupAll,  kGroupAll, // 16-22
    kGroupAll,  kGroupAll,  kGroupAll,  kGroupAll,  kGroupDraw,                        // 23-27 (FS_BINDLESS: GMEM, SYSMEM)
    adreno_cs::kDrawStateFlagSysmem | adreno_cs::kDrawStateFlagBinning,               // 28 PRIM_MODE_SYSMEM
    adreno_cs::kDrawStateFlagGmem,                                                     // 29 PRIM_MODE_GMEM
};

constexpr bool dword_aligned(uint64_t address) { return (address & 3) == 0; }

}  // namespace

Optional<StreamDevice> stream_device(uint16_t revn, uint64_t chip_id_with_bin) {
  const Optional<UserDevice> user = user_device(revn, chip_id_with_bin);
  const tables::MagicSet* magic = magic_registers(revn, chip_id_with_bin);
  if (!user || magic == nullptr) [[unlikely]] return {};
  StreamDevice device;
  device.params = user->params;
  device.properties = user->properties;
  device.magic = magic;
  device.gmem = gmem_device(*user->params, *user->properties);
  return device;
}

// ---- 11.8 ----

bool is_a6xx_event(uint8_t code) { return code < 64 && kEventKinds[code] != kNone; }

bool event_writes_value(Event event) {
  const uint8_t code = static_cast<uint8_t>(event);
  return code < 64 && kEventKinds[code] == kValue;
}

void emit_event(StreamWriter& out, Event event, const EventTarget& target, bool irq) {
  if (!out.ok()) [[unlikely]] return;
  const uint8_t code = static_cast<uint8_t>(event);
  if (!is_a6xx_event(code)) [[unlikely]] return out.reject(WriterError::BadArgument);
  if (event_writes_value(event)) {
    if (target.address == 0 || !dword_aligned(target.address)) [[unlikely]] return out.reject(WriterError::BadArgument);
    // Dword 0 bit 30 (TIMESTAMP): write the value to the following address (11.8).
    return out.event_write(code, irq, target.address, target.value, true);
  }
  if (target.address != 0) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.event_write(code, irq);
}

void emit_barrier(StreamWriter& out, const Barrier& b, const EventTarget& target, bool dirty_color, bool dirty_depth) {
  if (!out.ok()) [[unlikely]] return;
  const bool any = b.ccu_color_clean | b.ccu_depth_clean | b.ccu_color_invalidate | b.ccu_depth_invalidate | b.uche_clean | b.uche_invalidate |
                   b.wait_mem_writes | b.wait_for_idle | b.wait_for_me;
  if (!any) [[unlikely]] return out.reject(WriterError::BadArgument);
  // Section 16: invalidating a CCU that holds dirty data does not work.
  if ((b.ccu_color_invalidate & dirty_color & !b.ccu_color_clean) | (b.ccu_depth_invalidate & dirty_depth & !b.ccu_depth_clean)) [[unlikely]] {
    return out.reject(WriterError::BadArgument);
  }
  if (b.ccu_color_clean) emit_event(out, Event::PcCcuFlushColorTs, target);
  if (b.ccu_depth_clean) emit_event(out, Event::PcCcuFlushDepthTs, target);
  if (b.ccu_color_invalidate) emit_event(out, Event::PcCcuInvalidateColor);
  if (b.ccu_depth_invalidate) emit_event(out, Event::PcCcuInvalidateDepth);
  if (b.uche_clean) emit_event(out, Event::CacheFlushTs, target);
  if (b.uche_invalidate) emit_event(out, Event::CacheInvalidate);
  if (b.wait_mem_writes) out.wait_mem_writes();
  if (b.wait_for_idle) out.wait_for_idle();
  if (b.wait_for_me) out.wait_for_me();
}

Barrier render_to_sample_barrier() {
  Barrier b;
  b.ccu_color_clean = true;
  b.uche_invalidate = true;
  return b;
}

void emit_blit_begin_quirks(StreamWriter& out, const tables::DeviceProperties& properties) {
  if (!out.ok()) [[unlikely]] return;
  if (properties.blit_wfi_quirk | properties.QCTDD04536579) out.wait_for_idle();
  if (properties.QCTDD04536579) out.reg_rmw(reg::gpu::kRbDbgEcoCntl, ~kRbDbgEcoBlitBit, kRbDbgEcoBlitBit);
}

void emit_blit_end_quirks(StreamWriter& out, const tables::DeviceProperties& properties) {
  if (!out.ok()) [[unlikely]] return;
  if (!properties.QCTDD04536579) return;
  out.wait_for_idle();   // the blit has finished before the bit goes back (as Turnip does)
  out.reg_rmw(reg::gpu::kRbDbgEcoCntl, ~kRbDbgEcoBlitBit, 0);
}

// ---- 11.2 ----

uint32_t state_group_passes(StateGroup group) {
  const uint32_t id = static_cast<uint32_t>(group);
  return id < kStateGroupCount ? kGroupPasses[id] : 0;
}

void emit_draw_state(StreamWriter& out, ArrayView<const StateGroupBinding> bindings, uint32_t max_draw_states) {
  if (!out.ok()) [[unlikely]] return;
  constexpr uint32_t kMaxBindings = 32;
  if (bindings.empty() || bindings.size() > kMaxBindings || (max_draw_states != 32 && max_draw_states != 64)) [[unlikely]] {
    return out.reject(WriterError::BadArgument);
  }
  adreno_cs::DrawStateGroup groups[kMaxBindings];
  uint32_t n = 0;
  for (const StateGroupBinding& b : bindings) {
    const uint32_t id = static_cast<uint32_t>(b.group);
    const bool enabled = b.dwords != 0;
    if (id >= kStateGroupCount || id >= max_draw_states || enabled != (b.address != 0)) [[unlikely]] return out.reject(WriterError::BadArgument);
    adreno_cs::DrawStateGroup& g = groups[n++];
    g.id = static_cast<uint8_t>(id);
    g.flags = enabled ? kGroupPasses[id] : adreno_cs::kDrawStateFlagDisable;
    g.dwords = b.dwords;
    g.address = b.address;
  }
  adreno_cs::set_draw_state(out, ArrayView<const adreno_cs::DrawStateGroup>(groups, n), static_cast<uint8_t>(max_draw_states));
}

// ---- 11.1 ----

uint32_t sp_update_cntl_all() {
  using namespace reg::gpu;
  return kSpUpdateCntl_VsState.place(1) | kSpUpdateCntl_HsState.place(1) | kSpUpdateCntl_DsState.place(1) | kSpUpdateCntl_GsState.place(1) |
         kSpUpdateCntl_FsState.place(1) | kSpUpdateCntl_CsState.place(1) | kSpUpdateCntl_CsUav.place(1) | kSpUpdateCntl_GfxUav.place(1) |
         kSpUpdateCntl_CsSharedConst.place(1) | kSpUpdateCntl_GfxSharedConst.place(1) | kSpUpdateCntl_CsBindless.place(0x1f) |
         kSpUpdateCntl_GfxBindless.place(0x1f);
}

void emit_ccu_placement(StreamWriter& out, const GmemDevice& device, CcuMode mode, bool concurrent_resolve, bool wait_for_idle) {
  if (!out.ok()) [[unlikely]] return;
  CcuPlacement placement;
  if (!ccu_placement(device, mode, concurrent_resolve, &placement)) [[unlikely]] return out.reject(WriterError::BadArgument);
  if (wait_for_idle) out.wait_for_idle();
  out.write_register(reg::gpu::kRbCcuCntl, placement.rb_ccu_cntl);
}

void emit_state_restore(StreamWriter& out, const StreamDevice& device, uint64_t border_colors) {
  using namespace reg::gpu;
  if (!out.ok()) [[unlikely]] return;
  CcuPlacement sysmem;
  if (device.properties == nullptr || device.magic == nullptr || border_colors == 0 || border_colors % kBorderColorAlign != 0 ||
      !ccu_placement(device.gmem, CcuMode::Sysmem, false, &sysmem)) [[unlikely]] {
    return out.reject(WriterError::BadArgument);
  }
  const tables::DeviceProperties& p = *device.properties;
  // 1-4.
  adreno_cs::set_mode(out, 0);
  emit_event(out, Event::PcCcuInvalidateColor);
  emit_event(out, Event::PcCcuInvalidateDepth);
  emit_event(out, Event::CacheInvalidate);
  out.write_register(kSpUpdateCntl, sp_update_cntl_all());
  out.wait_for_idle();
  // 5, non-context registers: the magic set first, then the fixed values.
  for (const tables::MagicRegister& m : device.magic->registers) out.write_register(m.offset, m.value);
  out.write_register(kSpNcModeCntl2, kSpNcModeCntl2_F16NoInf.place(0));
  out.write_register(kVpcLbModeCntl, 0);
  out.write_register(kPcContextSwitchGfxPreemptionMode, 0);
  out.write_register(kSpPerfctrShaderMask, 0x3f);
  if (!p.is_a702) out.write_register(kTpl1UnknownB605, 0x44);
  out.write_register(kHlsqUnknownBe00, 0x80);
  out.write_register(kHlsqUnknownBe01, 0);
  out.write_register(kHlsqSharedConsts, 0);
  out.write_register(kVpcUnknown9211, 0);
  out.write_register(kGrasScScreenScissorCntl, 0);
  // Context registers.
  out.write_register(kSpGfxUsize, 0);
  out.write_register(kTpl1PsRotationCntl, 0);
  out.write_register(kSpUnknownA9a8, 0);
  out.write_register(kVfdModeCntl, kVfdModeCntl_Vertex.place(1) | kVfdModeCntl_Instance.place(1));
  out.write_register(kPcRastStreamCntl, 0);
  out.write_register(kRbModeCntl, 0x10);
  out.write_register(kGrasLrzPsInputCntl, 0);
  out.write_register(kGrasLrzPsSamplefreqCntl, 0);
  out.write_register(kGrasModeCntl, 2);
  const uint32_t rb_unknown[7] = {};
  out.write_registers(kRbUnknown8818, ArrayView<const uint32_t>(rb_unknown, 7));   // RB_UNKNOWN_8818..881E
  out.write_register(kRbUnknown88f0, 0);
  out.write_register(kVpcReplaceModeCntl, 0);
  out.write_register(kVpcRotationCntl, 0);
  out.write_register(kVpcSoOverride, kVpcSoOverride_Disable.place(1));
  out.write_register(kVpcRastStreamCntl, 0);
  out.write_register(kPcStereoRenderingCntl, 0);
  out.write_register(kTpl1PsSwizzleCntl, 0);
  out.write_register(kGrasSuConservativeRasCntl, 0);
  out.write_register(kGrasSuVsSivCntl, 0);
  out.write_register(kGrasScCntl, kGrasScCntl_Ccusinglecachelinesize.place(2));
  out.write_register(kVpcUnknown9210, 0);
  out.write_register(kSpRegProgId3, kSpRegProgId3_Linelengthregid.place(0xfc) | kSpRegProgId3_Foveationqualityregid.place(0xfc));
  out.write_register(kVfdRenderMode, kVfdRenderMode_RenderMode.place(0));   // RENDERING_PASS
  out.write_register(kVfdStereoRenderingCntl, 0);
  out.write_register(kVpcSoCntl, 0);
  out.write_register(kGrasLrzCntl, 0);
  out.write_register(kRbLrzCntl, 0);
  out.write_register(kRbDepthPlaneCntl, 0);
  out.write_register(kGrasSuDepthPlaneCntl, 0);
  // Stale vertex-buffer bases of another process are never fetched (section 16).
  for (uint32_t i = 0; i < kVfdVertexBufferSizeCount; ++i) out.write_register(kVfdVertexBufferSize + i * kVfdVertexBufferSizeStride, 0);
  out.write_register64(kTpl1GfxBorderColorBase, border_colors);
  out.write_register64(kTpl1CsBorderColorBase, border_colors);
  out.write_register(kPcDgenSuConservativeRasCntl, 0);
  if (p.has_early_preamble) out.write_register(kSpPsCntl0, 0);   // section 16, GEN3 early preamble
  adreno_cs::disable_all_draw_state_groups(out);
  // 6. Step 4's CP_WAIT_FOR_IDLE already idled the pipeline; nothing since then started work.
  out.write_register(kRbCcuCntl, sysmem.rb_ccu_cntl);
}

// ---- 11.10 ----

void emit_compute_program_state(StreamWriter& out, const ComputeProgramState& s) {
  using namespace reg::gpu;
  if (!out.ok()) [[unlikely]] return;
  out.write_register(kSpCsConfig, s.sp_cs_config);
  out.write_register(kSpCsConstConfig, s.sp_cs_const_config);
  out.write_register(kSpCsWgeCntl, s.sp_cs_wge_cntl);
  out.write_register(kSpCsWieCntl0, s.sp_cs_wie_cntl_0);
  out.write_register(kSpCsWieCntl1, s.sp_cs_wie_cntl_1);
  out.write_register(kSpPsWaveCntl, s.sp_ps_wave_cntl);
  out.write_register(kSpCsCntl1, s.sp_cs_cntl_1);
}

void emit_dispatch(StreamWriter& out, const Dispatch& d) {
  using namespace reg::gpu;
  if (!out.ok()) [[unlikely]] return;
  bool ok = (d.dimensions - 1u) < 3u && dword_aligned(d.indirect);
  uint32_t global[3] = {};
  for (uint32_t i = 0; i < 3; ++i) {
    ok &= (d.local[i] - 1u) < 1024u;
    if (d.indirect == 0) {
      uint64_t g = uint64_t{d.local[i]} * d.groups[i];
      ok &= d.groups[i] != 0 && g <= 0xffffffffull;
      global[i] = static_cast<uint32_t>(g);
    }
  }
  if (!ok) [[unlikely]] return out.reject(WriterError::BadArgument);
  adreno_cs::set_render_mode(out, adreno_cs::enums::a6xx_marker::kRm6Compute, false);
  const uint32_t ndrange0 = kSpCsNdrange0_Kerneldim.place(d.dimensions) | kSpCsNdrange0_Localsizex.place(d.local[0] - 1) |
                            kSpCsNdrange0_Localsizey.place(d.local[1] - 1) | kSpCsNdrange0_Localsizez.place(d.local[2] - 1);
  const uint32_t ndrange[7] = {ndrange0, global[0], d.offset[0], global[1], d.offset[1], global[2], d.offset[2]};
  out.write_registers(kSpCsNdrange0, ArrayView<const uint32_t>(ndrange, 7));
  const uint32_t one[3] = {1, 1, 1};
  out.write_registers(kSpCsKernelGroupX, ArrayView<const uint32_t>(one, 3));
  if (d.indirect == 0) return adreno_cs::exec_cs(out, d.groups[0], d.groups[1], d.groups[2]);
  // CP_EXEC_CS_INDIRECT (A5xx+ form): 0, address LO, HI, LOCALSIZEX/Y/Z (size - 1) at 11:2, 21:12, 31:22.
  const uint32_t local = ((d.local[0] - 1) << 2) | ((d.local[1] - 1) << 12) | ((d.local[2] - 1) << 22);
  out.packet(op::kCpExecCsIndirect, {0u, static_cast<uint32_t>(d.indirect), static_cast<uint32_t>(d.indirect >> 32), local});
}

// ---- Section 16 ----

void emit_indirect_draw_prelude(StreamWriter& out, const tables::DeviceProperties& properties) {
  if (!out.ok()) [[unlikely]] return;
  if (properties.indirect_draw_wfm_quirk) out.wait_for_me();
}

void emit_draw_auto_stride(StreamWriter& out, uint32_t stride) {
  using namespace reg::gpu;
  if (!out.ok()) [[unlikely]] return;
  if (stride > kPcAutoVertexStride_Value.mask()) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.write_register(kPcAutoVertexStride, stride);
}

bool pass_needs_sysmem(const tables::DeviceProperties& properties, const PassContents& contents) {
  return (properties.indirect_multi_binning_quirk & contents.indirect_multi_draw_with_zero_vertices_possible) |
         (properties.predicated_binning_quirk & contents.conditional_rendering_starts_inside);
}

}  // namespace hardware::adreno_a6xx
