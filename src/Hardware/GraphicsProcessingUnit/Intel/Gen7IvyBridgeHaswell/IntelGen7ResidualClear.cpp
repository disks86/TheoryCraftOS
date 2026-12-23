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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7ResidualClear.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7GoldenState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kPage = 4096;
constexpr uint32_t round_up(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

// Commands of the stream (section 10's list).
constexpr uint32_t kPipeControl5 = 0x7a000003;   // the 5-dword PIPE_CONTROL of the "invalidate" pair
constexpr uint32_t kFlushBits = pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kDcFlush | pc::kCsStall;
constexpr uint32_t kLri2 = 0x11000003;           // MI_LOAD_REGISTER_IMM, two pairs
constexpr uint32_t kPipelineSelectMedia = 0x69040001;
constexpr uint32_t kStateBaseAddress = 0x61010008;
constexpr uint32_t kMediaVfeState = 0x70000006;
constexpr uint32_t kMediaInterfaceDescriptorLoad = 0x70020002;
constexpr uint32_t kMediaObject = 0x71000007;
constexpr uint32_t kMediaObjectInline = 0x1e00;
constexpr uint32_t kModify = 1;
constexpr uint32_t kDescriptorBytes = 32;
// State contents.
constexpr uint32_t kSurface2d = 1u << 29, kFormatB8G8R8A8Unorm = 0x0c0u << 18, kRenderCacheReadWrite = 1u << 8;
constexpr uint32_t kChannelSelects = (4u << 25) | (5u << 22) | (6u << 19) | (7u << 16);
constexpr uint32_t kDescriptorDw1 = (1u << 7) | (1u << 13);

// Fixed part of the stream: everything but the MEDIA_OBJECTs, MI_BATCH_BUFFER_END and its padding.
constexpr uint32_t kFlushDwords = 4, kInvalidateDwords = 10;
constexpr uint32_t kFixedDwords = (kFlushDwords + kInvalidateDwords)                       // 1
                                  + 5                                                       // 2
                                  + (kInvalidateDwords + kFlushDwords + kInvalidateDwords)  // 3
                                  + 2                                                       // 4
                                  + (kInvalidateDwords + kFlushDwords)                      // 5
                                  + 10 + kInvalidateDwords                                  // 6, 7
                                  + 8 + 4;                                                  // 8, 9
static_assert(kFixedDwords == 91);

bool emit_flush(intel_mem::IntelMemCommandWriter& w) { return w.emit(pc::kHeader) && w.emit(kFlushBits) && w.emit(0u) && w.emit(0u); }
bool emit_invalidate(intel_mem::IntelMemCommandWriter& w) {
  const uint32_t first[] = {kPipeControl5, pc::kStallAtScoreboard | pc::kCsStall, 0, 0, 0};
  const uint32_t second[] = {kPipeControl5, pc::kStateCacheInvalidate, 0, 0, 0};
  return w.emit(ArrayView<const uint32_t>(first)) && w.emit(ArrayView<const uint32_t>(second));
}

}  // namespace

ResidualClearLayout residual_clear_layout(const Gen7Variant& variant) {
  const doc::ClearParameters& p = clear_parameters(variant);
  ResidualClearLayout l;
  l.threads = p.threads;
  l.height = p.height;
  l.width = p.width;
  l.haswell_kernel = p.haswell_kernel;
  const uint32_t stream = kFixedDwords + l.threads * 9 + 1;
  l.command_dwords = stream + (stream & 1u);
  l.state_start = round_up(1024 + l.threads * 64, kPage);
  l.kernel = l.state_start;
  const uint32_t kernel_dwords = l.haswell_kernel ? golden::kClearKernelHswDwords : golden::kClearKernelIvbDwords;
  l.surface_state = round_up(l.kernel + kernel_dwords * 4, 32);
  l.binding_table = round_up(l.surface_state + 8 * 4, 32);
  l.descriptor = round_up(l.binding_table + 8 * 4, 32);
  l.surface_start = l.state_start + kPage;
  l.total = l.surface_start + l.height * l.width;
  return l;
}

MemStatus build_residual_clear(const Gen7Variant& variant, uint32_t ggtt, ArrayView<uint32_t> buffer) {
  const ResidualClearLayout l = residual_clear_layout(variant);
  if ((ggtt & (kPage - 1)) != 0 || ggtt > 0xffffffffu - l.total || buffer.size() < l.total / 4) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  // (The state area must not overlap the commands: 1024 bytes of slack plus 64 per thread against 36 bytes per MEDIA_OBJECT.)
  if (l.command_dwords * 4 > l.state_start || l.descriptor + kDescriptorBytes > l.surface_start) [[unlikely]] return MemStatus::Invalid;
  ArrayView<uint32_t> object = buffer.first(l.total / 4);
  object.fill(0u);

  // State area.
  const ArrayView<const uint32_t> kernel = l.haswell_kernel ? ArrayView<const uint32_t>(golden::kClearKernelHsw)
                                                            : ArrayView<const uint32_t>(golden::kClearKernelIvb);
  if (!object.subview(l.kernel / 4, kernel.size()).copy_from(kernel)) [[unlikely]] return MemStatus::Invalid;
  const uint32_t surface[8] = {kSurface2d | kFormatB8G8R8A8Unorm | kRenderCacheReadWrite,
                               ggtt + l.surface_start,
                               ((l.height / 4 - 1) << 16) | (l.width / 4 - 1),
                               l.width,
                               0,
                               0,
                               0,
                               kChannelSelects};
  if (!object.subview(l.surface_state / 4, 8).copy_from(ArrayView<const uint32_t>(surface))) [[unlikely]] return MemStatus::Invalid;
  object[l.binding_table / 4] = l.surface_state - l.state_start;
  const uint32_t descriptor[8] = {l.kernel, kDescriptorDw1, 0, (l.binding_table - l.state_start) | 1u, 0, 0, 0, 0};
  if (!object.subview(l.descriptor / 4, 8).copy_from(ArrayView<const uint32_t>(descriptor))) [[unlikely]] return MemStatus::Invalid;

  // Commands.
  intel_mem::IntelMemCommandWriter w(object.first(l.command_dwords));
  const bool gt1_cache_mode = variant.chip == Chip::IvbGt1 || variant.chip == Chip::BayTrail;
  bool ok = emit_flush(w) && emit_invalidate(w);
  ok = ok && w.emit(kLri2) && w.emit(reg::kCacheMode0Gen7) && w.emit(gt1_cache_mode ? 0xffff0004u : 0xffff0000u) &&
       w.emit(reg::kCacheMode1) && w.emit(0xffff0040u);
  ok = ok && emit_invalidate(w) && emit_flush(w) && emit_invalidate(w);
  ok = ok && w.emit(kPipelineSelectMedia) && w.emit(mi::kNoop);
  ok = ok && emit_invalidate(w) && emit_flush(w);
  const uint32_t sba[10] = {kStateBaseAddress, ggtt | kModify,  (ggtt + l.descriptor) | kModify, ggtt | kModify, ggtt | kModify,
                            ggtt | kModify,    0,               kModify,                         0,              kModify};
  ok = ok && w.emit(ArrayView<const uint32_t>(sba)) && emit_invalidate(w);
  const uint32_t vfe[8] = {kMediaVfeState, 0, ((l.threads - 1) << 16) | (1u << 8), 0, 0, 0, 0, 0};
  const uint32_t idl[4] = {kMediaInterfaceDescriptorLoad, 0, kDescriptorBytes, l.descriptor};
  ok = ok && w.emit(ArrayView<const uint32_t>(vfe)) && w.emit(ArrayView<const uint32_t>(idl));
  for (uint32_t i = 0; ok && i < l.threads; ++i) {
    const uint32_t x = (i % 16) * 64, y = (i / 16) * 16;
    const uint32_t object_cmd[9] = {kMediaObject, 0, 0, 0, 0, 0, (y << 16) | x, 0, kMediaObjectInline};
    ok = w.emit(ArrayView<const uint32_t>(object_cmd));
  }
  ok = ok && w.emit(mi::kBatchBufferEnd) && w.pad_to(2);
  if (!ok || w.count() != l.command_dwords) [[unlikely]] return MemStatus::Invalid;   // (the layout and the stream disagree: a bug)
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
