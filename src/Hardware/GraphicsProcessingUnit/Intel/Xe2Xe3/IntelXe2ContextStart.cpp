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
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2ContextStart.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2MesaWorkarounds.hpp"

namespace hardware::intel_xe2 {

namespace {

using cmd::CmdField;
namespace x2 = cmd::xe2;
namespace x3 = cmd::xe3;
namespace x3p = cmd::xe3p;

// Mesa's MOCS index (9.6: index 1 for every usage) as a MOCS field holds it (index << 1, bit 0 the protected-content bit).
constexpr uint32_t kMesaMocsField = 1u << 1;
constexpr uint32_t kSurfTypeNull = 7;      // STATE_SURFACE_TYPE (Structures companion): 7 = SURFTYPE_NULL
constexpr uint32_t kApiModeDx101 = x2::pkt_3dstate_raster::kApiModeDx101;
constexpr uint32_t kL1WriteBack = x2::pkt_state_base_address::kL1CacheControlWb;
constexpr uint32_t kDrawingRectangleMax = 0xFFFF;   // 11.2 step 1: 0, 0 to 65535, 65535
constexpr uint32_t kLriOneDwords = 3;               // MI_LOAD_REGISTER_IMM with one pair

constexpr uint64_t field_limit(uint16_t bits) { return bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1; }

// ORs `value` into `field` of `out` (fields may continue into the next dwords). The caller has checked that the value fits.
void put(ArrayView<uint32_t> out, CmdField field, uint64_t value) {
  uint32_t dw = field.dw, shift = field.shift, remaining = field.bits;
  while (remaining != 0) {
    const uint32_t take = remaining < 32 - shift ? remaining : 32 - shift;
    const uint32_t mask = take == 32 ? ~0u : (1u << take) - 1;
    out[dw] |= (static_cast<uint32_t>(value) & mask) << shift;
    value >>= take;   // take is at most 32, so the shift of the 64-bit value is defined
    remaining -= take;
    ++dw;
    shift = 0;
  }
}
bool fits(CmdField field, uint64_t value) { return value <= field_limit(field.bits); }
// An address field holds address bits [shift + bits - 1 : shift] in place: the address must be aligned to the field's first bit.
bool address_fits(CmdField field, uint64_t address) {
  const uint64_t low = (uint64_t{1} << field.shift) - 1;
  const uint32_t top = static_cast<uint32_t>(field.shift) + field.bits;   // 64 for every address field here
  return (address & low) == 0 && (top >= 64 || (address >> top) == 0);
}
void put_address(ArrayView<uint32_t> out, CmdField field, uint64_t address) { put(out, field, address >> field.shift); }

// A zeroed packet of `length` dwords starting with `header`; empty when it does not fit.
ArrayView<uint32_t> packet(Xe2CommandWriter& w, uint32_t header, uint32_t length) {
  ArrayView<uint32_t> out = w.take(length);
  if (out.size() != length) [[unlikely]] return out;
  for (uint32_t& d : out) d = 0;
  out[0] = header;
  return out;
}
// A packet whose body is all zero.
bool zero_packet(Xe2CommandWriter& w, uint32_t header, uint32_t length) { return packet(w, header, length).size() == length; }

bool lri(Xe2CommandWriter& w, uint32_t reg, uint32_t value) {
  const uint32_t pairs[2] = {reg, value};
  return mi_load_register_imm(w, ArrayView<const uint32_t>(pairs));
}

// --- 3DSTATE_SAMPLE_PATTERN

struct Position {
  uint8_t x, y;   // sixteenths of a pixel
};
// docs/Hardware/Intel/Gen9Skylake.md 11.4, sample 0 first, times 16.
constexpr Position k1x[] = {{8, 8}};
constexpr Position k2x[] = {{12, 12}, {4, 4}};
constexpr Position k4x[] = {{6, 2}, {14, 6}, {2, 10}, {10, 14}};
constexpr Position k8x[] = {{9, 5}, {7, 11}, {13, 9}, {5, 3}, {3, 13}, {1, 7}, {11, 15}, {15, 1}};
constexpr Position k16x[] = {{9, 9}, {7, 5}, {5, 10}, {12, 7}, {3, 6},  {10, 13}, {13, 11}, {11, 3},
                             {6, 14}, {8, 1}, {4, 2}, {2, 12}, {0, 8}, {15, 4}, {14, 15}, {1, 0}};

namespace sp = x2::pkt_3dstate_sample_pattern;
struct SampleFields {
  CmdField x, y;
};
constexpr SampleFields k1xFields[] = {{sp::kN1xSample0XOffset, sp::kN1xSample0YOffset}};
constexpr SampleFields k2xFields[] = {{sp::kN2xSample0XOffset, sp::kN2xSample0YOffset}, {sp::kN2xSample1XOffset, sp::kN2xSample1YOffset}};
constexpr SampleFields k4xFields[] = {{sp::kN4xSample0XOffset, sp::kN4xSample0YOffset}, {sp::kN4xSample1XOffset, sp::kN4xSample1YOffset},
                                      {sp::kN4xSample2XOffset, sp::kN4xSample2YOffset}, {sp::kN4xSample3XOffset, sp::kN4xSample3YOffset}};
constexpr SampleFields k8xFields[] = {{sp::kN8xSample0XOffset, sp::kN8xSample0YOffset}, {sp::kN8xSample1XOffset, sp::kN8xSample1YOffset},
                                      {sp::kN8xSample2XOffset, sp::kN8xSample2YOffset}, {sp::kN8xSample3XOffset, sp::kN8xSample3YOffset},
                                      {sp::kN8xSample4XOffset, sp::kN8xSample4YOffset}, {sp::kN8xSample5XOffset, sp::kN8xSample5YOffset},
                                      {sp::kN8xSample6XOffset, sp::kN8xSample6YOffset}, {sp::kN8xSample7XOffset, sp::kN8xSample7YOffset}};
constexpr SampleFields k16xFields[] = {
    {sp::kN16xSample0XOffset, sp::kN16xSample0YOffset},   {sp::kN16xSample1XOffset, sp::kN16xSample1YOffset},
    {sp::kN16xSample2XOffset, sp::kN16xSample2YOffset},   {sp::kN16xSample3XOffset, sp::kN16xSample3YOffset},
    {sp::kN16xSample4XOffset, sp::kN16xSample4YOffset},   {sp::kN16xSample5XOffset, sp::kN16xSample5YOffset},
    {sp::kN16xSample6XOffset, sp::kN16xSample6YOffset},   {sp::kN16xSample7XOffset, sp::kN16xSample7YOffset},
    {sp::kN16xSample8XOffset, sp::kN16xSample8YOffset},   {sp::kN16xSample9XOffset, sp::kN16xSample9YOffset},
    {sp::kN16xSample10XOffset, sp::kN16xSample10YOffset}, {sp::kN16xSample11XOffset, sp::kN16xSample11YOffset},
    {sp::kN16xSample12XOffset, sp::kN16xSample12YOffset}, {sp::kN16xSample13XOffset, sp::kN16xSample13YOffset},
    {sp::kN16xSample14XOffset, sp::kN16xSample14YOffset}, {sp::kN16xSample15XOffset, sp::kN16xSample15YOffset}};
static_assert(sizeof(k8x) / sizeof(k8x[0]) == sizeof(k8xFields) / sizeof(k8xFields[0]), "one field pair per 8x sample");
static_assert(sizeof(k16x) / sizeof(k16x[0]) == sizeof(k16xFields) / sizeof(k16xFields[0]), "one field pair per 16x sample");
static_assert(sp::kLength == kSamplePatternDwords, "3DSTATE_SAMPLE_PATTERN is 9 dwords");

template <uint32_t N>
void put_pattern(ArrayView<uint32_t> out, const Position (&positions)[N], const SampleFields (&fields)[N]) {
  for (uint32_t i = 0; i < N; ++i) {
    put(out, fields[i].x, positions[i].x);
    put(out, fields[i].y, positions[i].y);
  }
}

bool compute_mode(Xe2CommandWriter& w, const ContextStartParams& p) {
  namespace scm = x2::pkt_state_compute_mode;
  ArrayView<uint32_t> out = packet(w, scm::kHeader, scm::kLength);
  if (out.size() != scm::kLength) [[unlikely]] return false;
  put(out, scm::kMask1, 0xFFFF);
  put(out, scm::kMask2, 0xFFFF);
  put(out, scm::kUavCoherencyMode, scm::kUavCoherencyModeFlushDataportL1);
  if (p.variable_register_allocation) put(out, x3::pkt_state_compute_mode::kEnableVariableRegisterSizeAllocation, 1);
  return true;
}

bool cfe_state(Xe2CommandWriter& w, const ContextStartParams& p) {
  namespace cfe = x2::pkt_cfe_state;
  ArrayView<uint32_t> out = packet(w, cfe::kHeader, cfe::kLength);
  if (out.size() != cfe::kLength) [[unlikely]] return false;
  put(out, cfe::kMaximumNumberOfThreads, p.max_compute_threads);
  put(out, cfe::kStackIdControl, p.stack_id_control);
  if (p.dynamic_stack_id) put(out, x3::pkt_cfe_state::kDynamicStackIdControl, 1);
  return true;
}

// 11.2 step 6: PIPE_CONTROL, STATE_BASE_ADDRESS, 3DSTATE_BTD when ray tracing is used, CS_CHICKEN1 preemption, the fence address.
bool step6(Xe2CommandWriter& w, EngineClass engine_class, uint32_t engine_base, const ContextStartParams& p) {
  PipeControl pc;
  pc.dw1_flags = PipeControlBits::kCsStall;
  // The render target cache exists only on the render engine; a compute engine's PIPE_CONTROL carries the stall alone.
  if (engine_class == EngineClass::Render) pc.dw1_flags |= PipeControlBits::kRenderTargetCacheFlush;
  namespace cr = context_reg;
  return pipe_control(w, pc) && state_base_address(w, p.generation, p.base) && (!p.ray_tracing || btd_state(w, p.generation, p.btd)) &&
         lri(w, engine_base + cr::kCsChicken1, cr::masked(cr::kCsChicken1PreemptionMask,
                                                          cr::kPreemptionThreadGroup << cr::kCsChicken1PreemptionShift)) &&
         state_system_mem_fence_address(w, p.fence_page);
}

uint32_t step6_dwords(const ContextStartParams& p) {
  return 6 + kStateBaseAddressDwords + (p.ray_tracing ? kBtdDwords : 0) + kLriOneDwords + kMemFenceAddressDwords;
}

bool battlemage_g31(const ContextStartParams& p) {
  return p.platform == Xe2Platform::Battlemage && p.subplatform != Xe2Subplatform::BattlemageG21;
}

bool sba_valid(RenderGeneration generation, const StateBaseAddresses& s) {
  namespace sba = x2::pkt_state_base_address;
  const bool aligned = address_fits(sba::kGeneralStateBaseAddress, s.general.address) &&
                       address_fits(sba::kSurfaceStateBaseAddress, s.surface.address) &&
                       address_fits(sba::kDynamicStateBaseAddress, s.dynamic.address) &&
                       address_fits(sba::kIndirectObjectBaseAddress, s.indirect_object.address) &&
                       address_fits(sba::kInstructionBaseAddress, s.instruction.address) &&
                       address_fits(sba::kBindlessSurfaceStateBaseAddress, s.bindless_surface.address) &&
                       address_fits(sba::kBindlessSamplerStateBaseAddress, s.bindless_sampler.address);
  const bool sizes = fits(sba::kGeneralStateBufferSize, s.general.size_pages) && fits(sba::kDynamicStateBufferSize, s.dynamic.size_pages) &&
                     fits(sba::kIndirectObjectBufferSize, s.indirect_object.size_pages) &&
                     fits(sba::kInstructionBufferSize, s.instruction.size_pages) &&
                     fits(sba::kBindlessSamplerStateBufferSize, s.bindless_sampler.size_pages);
  // Areas without a size field must not claim one, so that a caller's size is never silently dropped.
  const bool no_stray_size = (s.surface.size_pages | s.bindless_surface.size_pages) == 0;
  const bool disable_ok = !s.base_address_disable || generation == RenderGeneration::Xe3P;
  return aligned && sizes && no_stray_size && disable_ok;
}

bool btd_valid(RenderGeneration, const BtdState& b) {
  namespace bt = x2::pkt_3dstate_btd;
  return address_fits(bt::kMemoryBackedBufferBasePointer, b.memory_backed_buffer) &&
         (b.per_dss_buffer_size <= bt::kPerDssMemoryBackedBufferSizeN128kb) && fits(bt::kDispatchTimeoutCounter, b.dispatch_timeout) &&
         fits(bt::kControlsTheMaximumNumberOfOutstandingRayQueriesPerSs, b.max_ray_queries) &&
         fits(bt::kScratchSpaceBuffer, b.scratch_space_buffer);
}

bool params_valid(EngineClass engine_class, const ContextStartParams& p) {
  if ((p.fence_page & 0xFFFu) != 0) [[unlikely]] return false;
  const bool render_or_compute = engine_class == EngineClass::Render || engine_class == EngineClass::Compute;
  if (!render_or_compute) return true;   // copy, video and other engines take the fence page alone
  const bool xe3_or_later = p.generation != RenderGeneration::Xe2;
  const bool ok = sba_valid(p.generation, p.base) && (!p.ray_tracing || btd_valid(p.generation, p.btd)) &&
                  (p.max_compute_threads != 0) && fits(x2::pkt_cfe_state::kMaximumNumberOfThreads, p.max_compute_threads) &&
                  fits(x2::pkt_cfe_state::kStackIdControl, p.stack_id_control) && (!p.dynamic_stack_id || xe3_or_later) &&
                  (!p.variable_register_allocation || xe3_or_later);
  return ok;
}

}  // namespace

bool mi_mem_fence(Xe2CommandWriter& w, MemFenceType type) {
  const uint32_t t = static_cast<uint32_t>(type);
  if (t > 3 || t == 2) [[unlikely]] return w.refuse();
  const uint32_t dw[1] = {x2::pkt_mi_mem_fence::kHeader | t};
  return w.raw(ArrayView<const uint32_t>(dw));
}

bool state_system_mem_fence_address(Xe2CommandWriter& w, uint64_t page) {
  namespace f = x2::pkt_state_system_mem_fence_address;
  if (!address_fits(f::kSystemMemoryFenceAddress, page)) [[unlikely]] return w.refuse();
  ArrayView<uint32_t> out = packet(w, f::kHeader, f::kLength);
  if (out.size() != f::kLength) [[unlikely]] return false;
  put_address(out, f::kSystemMemoryFenceAddress, page);
  return true;
}

bool state_base_address(Xe2CommandWriter& w, RenderGeneration generation, const StateBaseAddresses& s) {
  namespace sba = x2::pkt_state_base_address;
  if (!sba_valid(generation, s)) [[unlikely]] return w.refuse();
  ArrayView<uint32_t> out = packet(w, sba::kHeader, sba::kLength);
  if (out.size() != sba::kLength) [[unlikely]] return false;
  struct Area {
    CmdField enable, mocs, address;
    uint64_t value;
  };
  const Area areas[] = {
      {sba::kGeneralStateBaseAddressModifyEnable, sba::kGeneralStateMocs, sba::kGeneralStateBaseAddress, s.general.address},
      {sba::kSurfaceStateBaseAddressModifyEnable, sba::kSurfaceStateMocs, sba::kSurfaceStateBaseAddress, s.surface.address},
      {sba::kDynamicStateBaseAddressModifyEnable, sba::kDynamicStateMocs, sba::kDynamicStateBaseAddress, s.dynamic.address},
      {sba::kIndirectObjectBaseAddressModifyEnable, sba::kIndirectObjectMocs, sba::kIndirectObjectBaseAddress, s.indirect_object.address},
      {sba::kInstructionBaseAddressModifyEnable, sba::kInstructionMocs, sba::kInstructionBaseAddress, s.instruction.address},
      {sba::kBindlessSurfaceStateBaseAddressModifyEnable, sba::kBindlessSurfaceStateMocs, sba::kBindlessSurfaceStateBaseAddress,
       s.bindless_surface.address},
      {sba::kBindlessSamplerStateBaseAddressModifyEnable, sba::kBindlessSamplerStateMocs, sba::kBindlessSamplerStateBaseAddress,
       s.bindless_sampler.address},
  };
  for (const Area& a : areas) {
    put(out, a.enable, 1);
    put(out, a.mocs, kMesaMocsField);
    put_address(out, a.address, a.value);
  }
  struct Size {
    CmdField enable, size;
    uint32_t value;
  };
  const Size sizes[] = {
      {sba::kGeneralStateBufferSizeModifyEnable, sba::kGeneralStateBufferSize, s.general.size_pages},
      {sba::kDynamicStateBufferSizeModifyEnable, sba::kDynamicStateBufferSize, s.dynamic.size_pages},
      {sba::kIndirectObjectBufferSizeModifyEnable, sba::kIndirectObjectBufferSize, s.indirect_object.size_pages},
      {sba::kInstructionBufferSizeModifyEnable, sba::kInstructionBufferSize, s.instruction.size_pages},
  };
  for (const Size& z : sizes) {
    put(out, z.enable, 1);
    put(out, z.size, z.value);
  }
  put(out, sba::kBindlessSurfaceStateSize, s.bindless_surface_size);
  put(out, sba::kBindlessSamplerStateBufferSize, s.bindless_sampler.size_pages);
  put(out, sba::kStatelessDataPortAccessMocs, kMesaMocsField);
  put(out, sba::kL1CacheControl, kL1WriteBack);
  if (s.base_address_disable) put(out, x3p::pkt_state_base_address::kBaseAddressDisable, 1);
  return true;
}

bool btd_state(Xe2CommandWriter& w, RenderGeneration generation, const BtdState& b) {
  namespace bt = x2::pkt_3dstate_btd;
  if (!btd_valid(generation, b)) [[unlikely]] return w.refuse();
  ArrayView<uint32_t> out = packet(w, bt::kHeader, bt::kLength);
  if (out.size() != bt::kLength) [[unlikely]] return false;
  put(out, bt::kDispatchTimeoutCounter, b.dispatch_timeout);
  put(out, bt::kControlsTheMaximumNumberOfOutstandingRayQueriesPerSs, b.max_ray_queries);
  put(out, bt::kBtdMidThreadPreemption, generation == RenderGeneration::Xe3P ? 0 : 1);
  if (generation != RenderGeneration::Xe2) put(out, x3::pkt_3dstate_btd::kRtMemStructures64bModeEnable, 1);
  put(out, bt::kPerDssMemoryBackedBufferSize, b.per_dss_buffer_size);
  put_address(out, bt::kMemoryBackedBufferBasePointer, b.memory_backed_buffer);
  put(out, bt::kScratchSpaceBuffer, b.scratch_space_buffer);
  return true;
}

bool standard_sample_pattern(Xe2CommandWriter& w) {
  ArrayView<uint32_t> out = packet(w, sp::kHeader, sp::kLength);
  if (out.size() != sp::kLength) [[unlikely]] return false;
  put_pattern(out, k1x, k1xFields);
  put_pattern(out, k2x, k2xFields);
  put_pattern(out, k4x, k4xFields);
  put_pattern(out, k8x, k8xFields);
  put_pattern(out, k16x, k16xFields);
  return true;
}

uint32_t context_start_dwords(EngineClass engine_class, const ContextStartParams& p) {
  if (!params_valid(engine_class, p)) [[unlikely]] return 0;
  if (engine_class == EngineClass::Compute) return 3 + step6_dwords(p) + 6;
  if (engine_class != EngineClass::Render) return kMemFenceAddressDwords;
  uint32_t n = 3 + 4 + 2 + 5 + 2 + 6 + kSamplePatternDwords;                      // step 1
  n += battlemage_g31(p) ? kLriOneDwords : 0;                                     // step 2
  n += kLriOneDwords + (p.generation != RenderGeneration::Xe2 ? kLriOneDwords : 0);   // step 3 (and CHICKEN_RASTER_2 on Xe3+)
  n += 5 * 2;                                                                     // step 4
  n += kLriOneDwords;                                                             // step 5
  n += step6_dwords(p);                                                           // step 6
  n += 2 + 8;                                                                     // step 7
  n += 3 + 3 + 3 + 6;                                                             // step 8
  n += 5;                                                                         // step 9
  return n;
}

bool emit_context_start(Xe2CommandWriter& w, EngineClass engine_class, uint32_t engine_base, const ContextStartParams& p) {
  const uint32_t need = context_start_dwords(engine_class, p);
  if (need == 0 || need > w.space()) [[unlikely]] return w.refuse();

  if (engine_class == EngineClass::Compute) {
    return compute_mode(w, p) && step6(w, engine_class, engine_base, p) && cfe_state(w, p);
  }
  if (engine_class != EngineClass::Render) return state_system_mem_fence_address(w, p.fence_page);

  namespace cr = context_reg;
  // Step 1: the non-pipelined 3D state.
  bool ok = zero_packet(w, x2::pkt_3dstate_aa_line_parameters::kHeader, x2::pkt_3dstate_aa_line_parameters::kLength);
  {
    namespace dr = x2::pkt_3dstate_drawing_rectangle_fast;
    ArrayView<uint32_t> out = packet(w, dr::kHeader, dr::kLength);
    ok = ok && out.size() == dr::kLength;
    if (ok) {
      put(out, dr::kClippedDrawingRectangleXMax, kDrawingRectangleMax);
      put(out, dr::kClippedDrawingRectangleYMax, kDrawingRectangleMax);
    }
  }
  ok = ok && zero_packet(w, x2::pkt_3dstate_wm_chromakey::kHeader, x2::pkt_3dstate_wm_chromakey::kLength);
  {
    namespace ra = x2::pkt_3dstate_raster;
    ArrayView<uint32_t> out = ok ? packet(w, ra::kHeader, ra::kLength) : ArrayView<uint32_t>();
    ok = ok && out.size() == ra::kLength;
    if (ok) put(out, ra::kApiMode, kApiModeDx101);
  }
  ok = ok && zero_packet(w, x2::pkt_3dstate_multisample::kHeader, x2::pkt_3dstate_multisample::kLength) &&
       zero_packet(w, x2::pkt_3dstate_wm_hz_op::kHeader, x2::pkt_3dstate_wm_hz_op::kLength) && standard_sample_pattern(w);
  // Step 2: CS_CHICKEN1 waits for step 6; Battlemage G31 enables MSAA fast clears.
  if (battlemage_g31(p)) ok = ok && lri(w, cr::kCacheMode0, cr::masked(cr::kCacheMode0MsaaFastClear, cr::kCacheMode0MsaaFastClear));
  // Step 3, and on Xe3 and later the explicit clear of "disable any-MCTR response fix" (11.3).
  ok = ok && lri(w, cr::kChickenRaster1, cr::masked(cr::kChickenRaster1AaLineQualityFix, cr::kChickenRaster1AaLineQualityFix));
  if (p.generation != RenderGeneration::Xe2) ok = ok && lri(w, cr::kChickenRaster2, cr::masked(cr::kChickenRaster2DisableAnyMctrFix, 0));
  // Step 4: zeroed binding-table pointers of the five 3D stages.
  const uint32_t binding_tables[] = {
      x2::pkt_3dstate_binding_table_pointers_vs::kHeader, x2::pkt_3dstate_binding_table_pointers_hs::kHeader,
      x2::pkt_3dstate_binding_table_pointers_ds::kHeader, x2::pkt_3dstate_binding_table_pointers_gs::kHeader,
      x2::pkt_3dstate_binding_table_pointers_ps::kHeader};
  for (uint32_t header : binding_tables) ok = ok && zero_packet(w, header, 2);
  // Step 5: absolute constant-buffer addresses.
  ok = ok && lri(w, engine_base + cr::kCsDebugMode2,
                 cr::masked(cr::kCsDebugMode2ConstantBufferOffsetDisable, cr::kCsDebugMode2ConstantBufferOffsetDisable));
  // Step 6.
  ok = ok && step6(w, engine_class, engine_base, p);
  // Step 7: coarse pixel state pointers and a null coarse-pixel control buffer.
  ok = ok && zero_packet(w, x2::pkt_3dstate_cps_pointers::kHeader, x2::pkt_3dstate_cps_pointers::kLength);
  {
    namespace cb = x2::pkt_3dstate_cpsize_control_buffer;
    ArrayView<uint32_t> out = ok ? packet(w, cb::kHeader, cb::kLength) : ArrayView<uint32_t>();
    ok = ok && out.size() == cb::kLength;
    if (ok) put(out, cb::kSurfaceType, kSurfTypeNull);
  }
  // Step 8.
  ok = ok && compute_mode(w, p) &&
       zero_packet(w, x2::pkt_3dstate_mesh_control::kHeader, x2::pkt_3dstate_mesh_control::kLength) &&
       zero_packet(w, x2::pkt_3dstate_task_control::kHeader, x2::pkt_3dstate_task_control::kLength) && cfe_state(w, p);
  // Step 9: 3DSTATE_3D_MODE (the Xe3P layout keeps these fields where Xe2 has them).
  {
    namespace m = x2::pkt_3dstate_3d_mode;
    ArrayView<uint32_t> out = ok ? packet(w, m::kHeader, m::kLength) : ArrayView<uint32_t>();
    ok = ok && out.size() == m::kLength;
    if (ok) {
      put(out, m::kDx10OglBorderModeForYcrcb, 1);
      put(out, m::kDx10OglBorderModeForYcrcbMask, 1);
      if (mesa_workaround_applies(kWaOooReadsInRcpb, p.platform, p.pci_revision)) {
        put(out, m::kEnableOooReadsInRcpb, 1);
        put(out, m::kEnableOooReadsInRcpbMask, 1);
      }
      if (mesa_workaround_applies(kWaRccRhwoDisable, p.platform, p.pci_revision)) {
        put(out, m::kRccRhwoOptimizationDisable, 1);
        put(out, m::kRccRhwoOptimizationDisableMask, 1);
      }
    }
  }
  return ok;
}

}  // namespace hardware::intel_xe2
