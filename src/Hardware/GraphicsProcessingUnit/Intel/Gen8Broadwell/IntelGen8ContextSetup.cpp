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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8ContextSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"

namespace hardware::intel_gen8 {
namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint32_t kModifyEnable = 1u << 0;

// 11.2 sample positions, x and y times 16.
constexpr Gen8SamplePosition k1x[1] = {{8, 8}};
constexpr Gen8SamplePosition k2x[2] = {{12, 12}, {4, 4}};
constexpr Gen8SamplePosition k4x[4] = {{6, 2}, {14, 6}, {2, 10}, {10, 14}};
constexpr Gen8SamplePosition k8x[8] = {{9, 5}, {7, 11}, {13, 9}, {5, 3}, {3, 13}, {1, 7}, {11, 15}, {15, 1}};

// One sample's byte: Y offset in bits 3:0, X offset in bits 7:4.
constexpr uint32_t sample_byte(Gen8SamplePosition p) { return (uint32_t{p.x16} << 4) | p.y16; }

// Four samples of a mode, sample n in byte n.
constexpr uint32_t pack4(const Gen8SamplePosition* p) {
  return sample_byte(p[0]) | (sample_byte(p[1]) << 8) | (sample_byte(p[2]) << 16) | (sample_byte(p[3]) << 24);
}

bool base_ok(uint64_t base) { return (base & 0xfffu) == 0 && base < kAddressLimit; }

MemStatus emit_dwords(IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) {
  return w.emit(dwords) ? MemStatus::Ok : MemStatus::NoSpace;
}

// A base address field: modify enable in bit 0, MOCS in 10:4, the address in 63:12.
void base_field(uint32_t* out, uint64_t base, uint32_t mocs) {
  out[0] = static_cast<uint32_t>(base) | (mocs << 4) | kModifyEnable;
  out[1] = static_cast<uint32_t>(base >> 32);
}

}  // namespace

MemStatus emit_state_base_address(IntelMemCommandWriter& w, const Gen8StateBases& b) {
  if (b.mocs == 0 || b.mocs > 0x7f) [[unlikely]] return MemStatus::BadArgument;
  if (!base_ok(b.surface) || !base_ok(b.dynamic) || !base_ok(b.indirect_object) || !base_ok(b.instruction)) [[unlikely]]
    return MemStatus::BadArgument;
  uint32_t d[16] = {};
  d[0] = cmd::kStateBaseAddress;
  base_field(&d[1], 0, b.mocs);              // general state: base 0
  d[3] = b.mocs << 16;                       // stateless data-port access MOCS
  base_field(&d[4], b.surface, b.mocs);
  base_field(&d[6], b.dynamic, b.mocs);
  base_field(&d[8], b.indirect_object, b.mocs);
  base_field(&d[10], b.instruction, b.mocs);
  const uint32_t size = (kStateBufferPages << 12) | kModifyEnable;
  d[12] = size;   // general state
  d[13] = size;   // dynamic state
  d[14] = size;   // indirect object
  d[15] = size;   // instruction
  return emit_dwords(w, ArrayView<const uint32_t>(d));
}

const Gen8SamplePosition* gen8_sample_positions(uint32_t samples) {
  switch (samples) {
    case 1: return k1x;
    case 2: return k2x;
    case 4: return k4x;
    case 8: return k8x;
    default: return nullptr;
  }
}

void gen8_sample_pattern(uint32_t (&d)[9]) {
  for (uint32_t& x : d) x = 0;
  d[0] = cmd::k3dstateSamplePattern;
  d[5] = pack4(&k8x[4]);
  d[6] = pack4(&k8x[0]);
  d[7] = pack4(k4x);
  d[8] = sample_byte(k2x[0]) | (sample_byte(k2x[1]) << 8) | (sample_byte(k1x[0]) << 16);
}

MemStatus IntelGen8ContextSetup::emit_bases(IntelMemCommandWriter& w, Gen8Pipeline pipeline, const Gen8StateBases& bases, uint64_t scratch) {
  if ((scratch & 7) != 0 || bases.mocs == 0 || bases.mocs > 0x7f) [[unlikely]] return MemStatus::BadArgument;
  MemStatus s = IntelGen8PipeControl::emit_before_state_base_address(w, pipeline, scratch);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if ((s = emit_state_base_address(w, bases)) != MemStatus::Ok) [[unlikely]] return s;
  return IntelGen8PipeControl::emit_after_state_base_address(w, pipeline, scratch);
}

MemStatus IntelGen8ContextSetup::emit_push_constant_allocation(IntelMemCommandWriter& w) {
  static constexpr uint32_t kAlloc[5] = {cmd::k3dstatePushConstantAllocVs, cmd::k3dstatePushConstantAllocHs, cmd::k3dstatePushConstantAllocDs,
                                         cmd::k3dstatePushConstantAllocGs, cmd::k3dstatePushConstantAllocPs};
  static constexpr uint32_t kConstant[5] = {cmd::k3dstateConstantVs, cmd::k3dstateConstantHs, cmd::k3dstateConstantDs, cmd::k3dstateConstantGs,
                                            cmd::k3dstateConstantPs};
  if (!w.room(5 * 2 + 5 * 11)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const Gen8PushConstantSplit split = push_constant_split();
  for (uint32_t i = 0; i < 5; ++i) {
    const uint32_t d[2] = {kAlloc[i], push_constant_alloc_dw1(split.offset_kib[i], split.size_kib[i])};
    if (MemStatus s = emit_dwords(w, ArrayView<const uint32_t>(d)); s != MemStatus::Ok) [[unlikely]] return s;
  }
  for (uint32_t c : kConstant) {
    uint32_t d[11] = {};
    d[0] = c;   // MOCS (bits 14:8) must be 0 on Gen8 (11.5); every read length 0
    if (MemStatus s = emit_dwords(w, ArrayView<const uint32_t>(d)); s != MemStatus::Ok) [[unlikely]] return s;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8ContextSetup::emit_render(IntelMemCommandWriter& w, const Gen8RenderContextSetup& setup) {
  if ((setup.scratch & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  // Step 1: PIPELINE_SELECT 3D behind the rule-8 flushes.
  MemStatus s = IntelGen8PipeControl::emit_pipeline_select(w, setup.current, Gen8Pipeline::Render3D, setup.scratch);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  // Step 2: L3CNTLREG through the 11.3 change sequence (its last command is the MI_LOAD_REGISTER_IMM).
  if ((s = IntelGen8L3Urb::emit_change(w, setup.l3_cntlreg)) != MemStatus::Ok) [[unlikely]] return s;
  // Step 3: STATE_BASE_ADDRESS between the rule-9 flushes, then STATE_SIP 0.
  if ((s = emit_bases(w, Gen8Pipeline::Render3D, setup.bases, setup.scratch)) != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t sip[3] = {cmd::kStateSip, 0, 0};
  if ((s = emit_dwords(w, ArrayView<const uint32_t>(sip))) != MemStatus::Ok) [[unlikely]] return s;
  // Step 4: INSTPM.
  const uint32_t instpm[3] = {hw::mi_lri_header(1, false), hw::kRcsInstpm, kInstpmValue};
  if ((s = emit_dwords(w, ArrayView<const uint32_t>(instpm))) != MemStatus::Ok) [[unlikely]] return s;
  // Step 5: drawing rectangle (0,0)-(65535,65535), origin 0.
  const uint32_t rect[4] = {cmd::k3dstateDrawingRectangle, 0, 0xffffffffu, 0};
  if ((s = emit_dwords(w, ArrayView<const uint32_t>(rect))) != MemStatus::Ok) [[unlikely]] return s;
  // Step 6: sample pattern.
  uint32_t pattern[9];
  gen8_sample_pattern(pattern);
  if ((s = emit_dwords(w, ArrayView<const uint32_t>(pattern))) != MemStatus::Ok) [[unlikely]] return s;
  // Step 7: the zeroed packets.
  const uint32_t zeroed[12] = {cmd::k3dstateAaLineParameters, 0, 0,
                               cmd::k3dstateWmChromakey,      0,
                               cmd::k3dstateWmHzOp,           0, 0, 0, 0,
                               cmd::k3dstatePolyStippleOffset, 0};
  if ((s = emit_dwords(w, ArrayView<const uint32_t>(zeroed))) != MemStatus::Ok) [[unlikely]] return s;
  // Step 8.
  return emit_push_constant_allocation(w);
}

MemStatus IntelGen8ContextSetup::emit_compute(IntelMemCommandWriter& w, const Gen8ComputeContextSetup& setup) {
  if ((setup.scratch & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  // PIPELINE_SELECT GPGPU: emit_pipeline_select puts the empty 3DSTATE_CC_STATE_POINTERS of 16.3 before it.
  MemStatus s = IntelGen8PipeControl::emit_pipeline_select(w, setup.current, Gen8Pipeline::Gpgpu, setup.scratch);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if ((s = IntelGen8L3Urb::emit_change(w, setup.l3_cntlreg)) != MemStatus::Ok) [[unlikely]] return s;
  return emit_bases(w, Gen8Pipeline::Gpgpu, setup.bases, setup.scratch);
}

}  // namespace hardware::intel_gen8
