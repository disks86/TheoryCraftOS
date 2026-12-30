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
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Xe3State.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2StructureTables.hpp"

namespace hardware::intel_xe2 {

namespace {

using cmd::CmdField;
namespace x2 = cmd::xe2;
namespace x3 = cmd::xe3;
namespace x3p = cmd::xe3p;
namespace s2 = cmd::st::xe2;
namespace s3 = cmd::st::xe3;
namespace s3p = cmd::st::xe3p;
namespace r2 = cmd::st::xe2_rt;
namespace r3 = cmd::st::xe3_rt;

constexpr uint64_t field_limit(uint16_t bits) { return bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1; }

// Fills the fields of one packet or structure placed `base` dwords into `out` (a zeroed area). Every setter checks its operand; the
// first failure is kept in ok() and the caller then gives nothing back.
class Packer {
 public:
  Packer(ArrayView<uint32_t> out, uint32_t base) : out_(out), base_(base) {}

  bool ok() const { return ok_; }
  void fail() { ok_ = false; }
  void check(bool condition) { ok_ = ok_ && condition; }

  // `value` into `field`; refused when it does not fit.
  void set(CmdField field, uint64_t value) {
    if (value > field_limit(field.bits)) [[unlikely]] {
      ok_ = false;
      return;
    }
    put(field, value);
  }
  void flag(CmdField field, bool value) { put(field, value ? 1 : 0); }
  // A two's-complement value into a signed field of `field.bits` bits.
  void set_signed(CmdField field, int64_t value) {
    const int64_t half = int64_t{1} << (field.bits - 1);
    if (value < -half || value >= half) [[unlikely]] {
      ok_ = false;
      return;
    }
    put(field, static_cast<uint64_t>(value) & field_limit(field.bits));
  }
  // An address field holds address bits [shift + bits - 1 : shift] in place: the address must be aligned to the field's first bit
  // (and to `align`, when that is stricter) and fit its top.
  void address(CmdField field, uint64_t address, uint64_t align = 1) {
    const uint64_t low = (uint64_t{1} << field.shift) - 1;
    const uint32_t top = static_cast<uint32_t>(field.shift) + field.bits;
    if ((address & low) != 0 || (address & (align - 1)) != 0 || (top < 64 && (address >> top) != 0)) [[unlikely]] {
      ok_ = false;
      return;
    }
    put(field, address >> field.shift);
  }
 private:
  void put(CmdField field, uint64_t value) {
    uint32_t dw = base_ + field.dw, shift = field.shift, remaining = field.bits;
    while (remaining != 0) {
      const uint32_t take = remaining < 32 - shift ? remaining : 32 - shift;
      const uint32_t mask = take == 32 ? ~0u : (1u << take) - 1;
      if (dw >= out_.size()) [[unlikely]] {
        ok_ = false;
        return;
      }
      out_[dw] |= (static_cast<uint32_t>(value) & mask) << shift;
      value >>= take;   // take is at most 32
      remaining -= take;
      ++dw;
      shift = 0;
    }
  }

  ArrayView<uint32_t> out_;
  uint32_t base_;
  bool ok_ = true;
};

// Writes a fixed-length packet built by `fill` into the writer: whole or nothing.
template <typename Fill>
bool emit(Xe2CommandWriter& w, uint32_t header, uint32_t length, Fill&& fill) {
  uint32_t scratch[kExecuteIndirectDispatch2Dwords] = {};
  if (length > kExecuteIndirectDispatch2Dwords) [[unlikely]] return w.refuse();
  ArrayView<uint32_t> view(scratch, length);
  view[0] = header;
  Packer p(view, 0);
  fill(p, view);
  if (!p.ok()) [[unlikely]] return w.refuse();
  return w.raw(ArrayView<const uint32_t>(scratch, length));
}

template <uint32_t N>
bool one_of(uint32_t value, const uint32_t (&allowed)[N]) {
  bool found = false;
  for (uint32_t a : allowed) found |= a == value;
  return found;
}

// Encoding tables: the size in KiB of each value (the Structures companion's enumerations), smallest first where it matters.
struct Encoding {
  uint32_t value;
  uint32_t kib;
};
constexpr Encoding kSlmXe2[] = {{0, 0},   {1, 1},   {2, 2},    {3, 4},    {4, 8},    {5, 16},  {6, 32},
                                {7, 64},  {10, 96}, {11, 128}, {12, 192}, {13, 256}, {14, 384}};
constexpr Encoding kSlm2[] = {{0, 0},   {1, 1},   {2, 2},   {16, 3},  {3, 4},   {17, 5},  {18, 6},  {19, 7},  {4, 8},
                              {20, 9},  {21, 10}, {22, 11}, {23, 12}, {24, 13}, {25, 14}, {26, 15}, {5, 16},  {8, 24},
                              {6, 32},  {9, 48},  {7, 64},  {10, 96}, {11, 128}, {12, 192}, {13, 256}, {14, 320}, {15, 384}};
constexpr Encoding kPreferredSlm[] = {{0, 0},    {1, 16},   {2, 32},   {3, 64},   {4, 96},  {5, 128},
                                      {6, 160},  {7, 192},  {8, 224},  {9, 256},  {10, 384}};
constexpr Encoding kBarriers[] = {{0, 0}, {1, 1}, {2, 2}, {3, 4}, {4, 8}, {5, 16}, {6, 24}, {7, 32}};   // "kib" = barrier count

template <uint32_t N>
Optional<uint32_t> smallest_holding(const Encoding (&table)[N], uint64_t amount, uint64_t unit) {
  for (const Encoding& e : table) {
    if (uint64_t{e.kib} * unit >= amount) return e.value;
  }
  return {};
}
template <uint32_t N>
Optional<uint32_t> size_of(const Encoding (&table)[N], uint32_t value) {
  for (const Encoding& e : table) {
    if (e.value == value) return e.kib * 1024;
  }
  return {};
}

bool xe3_or_later(RenderGeneration g) { return g == RenderGeneration::Xe3 || g == RenderGeneration::Xe3P; }

// --- the compute structures of Xe3P

namespace idd = cmd::st::xe3p::st_interface_descriptor_data_2;
namespace ps2 = cmd::st::xe3p::st_postsync_data_2;
namespace body2 = cmd::st::xe3p::st_compute_walker_body_2;

constexpr uint32_t kAtomicOpcodes[] = {1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 33, 34, 35, 36,
                                       37, 38, 39, 40, 42, 43, 44, 45, 46, 135, 136, 138, 139, 142};

void interface_descriptor_2(Packer& p, uint32_t base, const InterfaceDescriptor2& d, ArrayView<uint32_t> out) {
  Packer q(out, base);
  q.address(idd::kKernelStartPointer, d.kernel_start);
  q.set(idd::kEuThreadSchedulingModeOverride, d.scheduling_override);
  q.flag(idd::kSoftwareExceptionEnable, d.software_exception);
  q.flag(idd::kIllegalOpcodeExceptionEnable, d.illegal_opcode_exception);
  q.flag(idd::kFloatingPointMode, d.alternate_float);
  q.flag(idd::kSingleProgramFlow, d.single_program_flow);
  q.flag(idd::kDenormMode, d.denorm_by_kernel);
  q.flag(idd::kThreadPreemption, d.thread_preemption);
  q.check(register_count(d.register_blocks) != 0);   // 6 (224 registers) and values above 7 are not allowed
  q.set(idd::kRegistersPerThread, d.register_blocks);
  q.check(d.threads_in_group != 0);
  q.set(idd::kNumberOfThreadsInGpgpuThreadGroup, d.threads_in_group);
  q.flag(idd::kBtdMode, d.btd_mode);
  q.flag(idd::kThreadGroupForwardProgressGuarantee, d.forward_progress);
  const Optional<uint32_t> slm = slm_size_encoding(RenderGeneration::Xe3P, d.slm_bytes);
  const Optional<uint32_t> dispatch = dispatch_size_encoding(RenderGeneration::Xe3P, d.dispatch_groups);
  const Optional<uint32_t> barriers = barrier_encoding(d.barriers);
  const Optional<uint32_t> preferred = preferred_slm_encoding(d.preferred_slm_bytes);
  q.check(slm.has_value() && dispatch.has_value() && barriers.has_value() && preferred.has_value());
  if (q.ok()) {
    q.set(idd::kSharedLocalMemorySize, slm.value());
    q.set(idd::kThreadGroupDispatchSize, dispatch.value());
    q.set(idd::kNumberOfBarriers, barriers.value());
    q.set(idd::kPreferredSlmAllocationSize, preferred.value());
  }
  q.set(idd::kRoundingMode, static_cast<uint32_t>(d.rounding));
  q.set(idd::kZPassAsyncComputeThreadLimit, d.z_pass_async_limit);
  q.set(idd::kNpZAsyncThrottleSettings, d.np_z_async_throttle);
  q.set(idd::kPsAsyncThreadLimit, d.ps_async_limit);
  q.set(idd::kDynamicPrefSlmIncrease, d.dynamic_preferred_slm_increase);
  p.check(q.ok());
}

void post_sync_2(Packer& p, uint32_t base, const PostSync2& s, ArrayView<uint32_t> out) {
  Packer q(out, base);
  const bool writes = s.operation != PostSyncOperation::None;
  uint64_t align = 1;
  switch (s.operation) {
    case PostSyncOperation::None: break;
    case PostSyncOperation::WriteImmediate: align = s.immediate_dword ? 4 : 8; break;
    case PostSyncOperation::Atomic: align = s.atomic_qword ? 8 : 4; break;
    case PostSyncOperation::WriteTimestamp: align = 8; break;
    default: q.fail(); break;
  }
  if (writes) {
    q.check(s.mocs != 0);   // the MOCS field is "nonzero" (Structures companion)
    q.address(ps2::kDestinationAddress, s.address, align);
  } else {
    q.check(s.address == 0 && s.immediate == 0);
  }
  if (s.operation == PostSyncOperation::Atomic) {
    q.check(one_of(s.atomic_opcode, kAtomicOpcodes));
    q.set(ps2::kAtomicOpcode, s.atomic_opcode);
  } else {
    q.check(s.atomic_opcode == 0 && !s.atomic_qword);
  }
  q.check(s.operation == PostSyncOperation::WriteImmediate || s.operation == PostSyncOperation::Atomic || !s.immediate_dword);
  q.check(!s.immediate_dword || (s.immediate >> 32) == 0);
  q.set(ps2::kOperation, static_cast<uint32_t>(s.operation));
  q.set(ps2::kMocs, s.mocs);
  q.flag(ps2::kDataportPipelineFlush, s.dataport_pipeline_flush);
  q.flag(ps2::kSystemMemoryFenceRequest, s.system_memory_fence);
  q.flag(ps2::kDataportSubsliceCacheFlush, s.dataport_subslice_flush);
  q.flag(ps2::kL2Flush, s.l2_flush);
  q.flag(ps2::kL2TransientFlush, s.l2_transient_flush);
  q.flag(ps2::kSerializePostsyncOps, s.serialize);
  q.flag(ps2::kAtomicDataSize, s.atomic_qword);
  q.flag(ps2::kImmediateDataSize, s.immediate_dword);
  q.set(ps2::kImmediateData, s.immediate);
  p.check(q.ok());
}

// COMPUTE_WALKER_BODY_2 at dword `base` of `out`.
void walker_body_2(Packer& p, uint32_t base, const ComputeWalker2& c, ArrayView<uint32_t> out) {
  Packer q(out, base);
  q.set(body2::kDebugObjectId, c.debug_object_id);
  q.flag(body2::kThreadDispatchPolicy, c.depth_wise_dispatch);
  q.set(body2::kStackIdControl, c.stack_id_control);
  q.flag(body2::kDynamicStackIdControl, c.dynamic_stack_id);
  q.flag(body2::kComputeOverdispatchDisable, c.overdispatch_disable);
  q.set(body2::kOverDispatchControl, c.overdispatch_control);
  q.set(body2::kThreadArbitrationPolicy, c.arbitration_policy);
  q.set(body2::kMaximumNumberOfThreads, c.max_threads);
  q.flag(body2::kComputeDispatchAllWalkerEnable, c.dispatch_all_walker);
  q.set(body2::kThreadGroupBatchSize, c.group_batch_size);
  q.check(c.dispatch_walk_order <= body2::kDispatchWalkOrderMorton2x2XyWalk);
  q.set(body2::kDispatchWalkOrder, c.dispatch_walk_order);
  q.flag(body2::kStatCountDisable, c.stat_count_disable);
  q.check(c.message_simd == body2::kMessageSimdSimt16 || c.message_simd == body2::kMessageSimdSimt32);
  q.set(body2::kMessageSimd, c.message_simd);
  q.check(c.tile_layout <= body2::kTileLayoutTiley128bpe);
  q.set(body2::kTileLayout, c.tile_layout);
  q.check(c.walk_order <= body2::kWalkOrderWalk210);
  q.set(body2::kWalkOrder, c.walk_order);
  q.flag(body2::kEmitInlineParameter, c.emit_inline);
  constexpr uint32_t kEmitLocal[] = {body2::kEmitLocalEmitNone, body2::kEmitLocalEmitX, body2::kEmitLocalEmitXy,
                                     body2::kEmitLocalEmitXyz};
  q.check(one_of(c.emit_local, kEmitLocal));
  q.set(body2::kEmitLocal, c.emit_local);
  q.flag(body2::kGenerateLocalId, c.generate_local_id);
  q.check(c.simd_size == body2::kSimdSizeSimt16 || c.simd_size == body2::kSimdSizeSimt32);
  q.set(body2::kSimdSize, c.simd_size);
  q.set(body2::kExecutionMask, c.execution_mask);
  q.set(body2::kLocalXMaximum, c.local_max[0]);
  q.set(body2::kLocalYMaximum, c.local_max[1]);
  q.set(body2::kLocalZMaximum, c.local_max[2]);
  q.set(body2::kThreadGroupIdXDimension, c.group_count[0]);
  q.set(body2::kThreadGroupIdYDimension, c.group_count[1]);
  q.set(body2::kThreadGroupIdZDimension, c.group_count[2]);
  q.set(body2::kThreadGroupIdStartingX, c.group_start[0]);
  q.set(body2::kThreadGroupIdStartingY, c.group_start[1]);
  q.set(body2::kThreadGroupIdStartingZ, c.group_start[2]);
  q.set(body2::kPartitionId, c.partition_id);
  q.set(body2::kPartitionType, c.partition_type);
  q.check(c.dispatch_all_mod <= body2::kDispatchAllModValueMod4);
  q.set(body2::kDispatchAllModValue, c.dispatch_all_mod);
  q.set(body2::kPartitionSize, c.partition_size);
  q.set(body2::kPreemptX, c.preempt[0]);
  q.set(body2::kPreemptY, c.preempt[1]);
  q.set(body2::kPreemptZ, c.preempt[2]);
  q.set(body2::kWalkerId, c.walker_id);
  q.set(body2::kOverDispatchTgCount, c.overdispatch_groups);
  q.set(body2::kPostsyncId, c.postsync_id);
  q.set(body2::kApqid, c.apq_id);
  p.check(q.ok());
  interface_descriptor_2(p, base + body2::kInterfaceDescriptor.dw, c.descriptor, out);
  constexpr CmdField kPostSyncs[kWalkerPostSyncs] = {body2::kPostSyncOpn0, body2::kPostSyncOpn1, body2::kPostSyncOpn2,
                                                     body2::kPostSyncOpn3};
  for (uint32_t i = 0; i < kWalkerPostSyncs; ++i) post_sync_2(p, base + kPostSyncs[i].dw, c.post_sync[i], out);
  for (uint32_t i = 0; i < kWalkerInlineDwords; ++i) out[base + body2::kGroupDword + i] = c.inline_data[i];
}

static_assert(body2::kGroupCount == kWalkerInlineDwords && body2::kGroupBits == 32, "16 inline dwords");
static_assert(idd::kLength * 32 == body2::kInterfaceDescriptor.bits, "the descriptor fills its field");
static_assert(ps2::kLength * 32 == body2::kPostSyncOpn0.bits, "a post-sync fills its field");
static_assert(x3p::pkt_compute_walker_2::kLength == kComputeWalker2Dwords && body2::kLength + 1 == kComputeWalker2Dwords,
              "COMPUTE_WALKER_2 is the header and its 63-dword body");
static_assert(x3p::pkt_execute_indirect_dispatch_2::kLength == kExecuteIndirectDispatch2Dwords &&
                  x3p::pkt_execute_indirect_dispatch_2::kBody.dw + body2::kLength == kExecuteIndirectDispatch2Dwords,
              "EXECUTE_INDIRECT_DISPATCH_2 ends with the body");

// --- sampler

constexpr uint32_t kFiltersXe2[] = {0, 1, 2, 6};
constexpr uint32_t kFiltersXe3[] = {0, 1, 2, 3, 6};
constexpr uint32_t kMipFilters[] = {0, 1, 3};
constexpr uint32_t kPreclamp[] = {0, 2};

// The fields SAMPLER_STATE and SAMPLER_STATE_EXTENDED share at the same places (dwords 0 to 3). `S` is the structure namespace.
template <typename Fields>
void sampler_common(Packer& q, RenderGeneration g, const SamplerState& s) {
  const bool fast = xe3_or_later(g);
  q.check(fast ? one_of(s.min_filter, kFiltersXe3) : one_of(s.min_filter, kFiltersXe2));
  q.check(fast ? one_of(s.mag_filter, kFiltersXe3) : one_of(s.mag_filter, kFiltersXe2));
  q.check(one_of(s.mip_filter, kMipFilters) && one_of(s.lod_preclamp, kPreclamp));
  q.set_signed(Fields::kLodBias, s.lod_bias);
  q.set(Fields::kMin, s.min_filter);
  q.set(Fields::kMag, s.mag_filter);
  q.set(Fields::kMip, s.mip_filter);
  q.set(Fields::kPreclamp, s.lod_preclamp);
  q.flag(Fields::kCps, s.cps_lod_compensation);
  q.flag(Fields::kDisable, s.disable);
  q.flag(Fields::kCube, s.cube_override);
  q.set(Fields::kShadow, s.shadow_function);
  q.flag(Fields::kKeyMode, s.chroma_key_replace_black);
  q.set(Fields::kKeyIndex, s.chroma_key_index);
  q.flag(Fields::kKey, s.chroma_key);
  q.set(Fields::kMaxLod, s.max_lod);
  q.set(Fields::kMinLod, s.min_lod);
  q.flag(Fields::kClampMag, s.lod_clamp_mip_filter);
  q.flag(Fields::kSrgb, s.skip_srgb_decode);
  q.flag(Fields::kGather4, s.force_gather4);
  q.set(Fields::kTcx, s.address_mode[0]);
  q.set(Fields::kTcy, s.address_mode[1]);
  q.set(Fields::kTcz, s.address_mode[2]);
  q.flag(Fields::kReductionEnable, s.reduction_enable);
  q.flag(Fields::kNonNormalized, s.non_normalized);
  q.set(Fields::kQuality, s.trilinear_quality);
  q.flag(Fields::kRMin, s.round_r_min);
  q.flag(Fields::kRMag, s.round_r_mag);
  q.flag(Fields::kVMin, s.round_v_min);
  q.flag(Fields::kVMag, s.round_v_mag);
  q.flag(Fields::kUMin, s.round_u_min);
  q.flag(Fields::kUMag, s.round_u_mag);
  q.set(Fields::kAniso, s.max_anisotropy);
  q.set(Fields::kReduction, s.reduction);
  q.flag(Fields::kLowLod, s.low_quality_lod);
  q.flag(Fields::kLowFilter, s.low_quality_filter);
}

#define XE2_SAMPLER_FIELDS(ns)                                                                                                     \
  static constexpr CmdField kLodBias = ns::kTextureLodBias, kMin = ns::kMinModeFilter, kMag = ns::kMagModeFilter,                    \
                            kMip = ns::kMipModeFilter, kPreclamp = ns::kLodPreclampMode, kCps = ns::kCpsLodCompensationEnable,       \
                            kDisable = ns::kSamplerDisable, kCube = ns::kCubeSurfaceControlMode, kShadow = ns::kShadowFunction,     \
                            kKeyMode = ns::kChromakeyMode, kKeyIndex = ns::kChromakeyIndex, kKey = ns::kChromakeyEnable,            \
                            kMaxLod = ns::kMaxLod, kMinLod = ns::kMinLod, kClampMag = ns::kLodClampMagnificationMode,               \
                            kSrgb = ns::kSrgbDecode, kGather4 = ns::kForceGather4Behavior, kTcx = ns::kTcxAddressControlMode,        \
                            kTcy = ns::kTcyAddressControlMode, kTcz = ns::kTczAddressControlMode,                                  \
                            kReductionEnable = ns::kReductionTypeEnable, kNonNormalized = ns::kNonNormalizedCoordinateEnable,       \
                            kRMin = ns::kRAddressMinFilterRoundingEnable, kRMag = ns::kRAddressMagFilterRoundingEnable,             \
                            kVMin = ns::kVAddressMinFilterRoundingEnable, kVMag = ns::kVAddressMagFilterRoundingEnable,             \
                            kUMin = ns::kUAddressMinFilterRoundingEnable, kUMag = ns::kUAddressMagFilterRoundingEnable,             \
                            kAniso = ns::kMaximumAnisotropy, kReduction = ns::kReductionType,                                       \
                            kLowLod = ns::kAllowLowQualityLodCalculation, kLowFilter = ns::kLowQualityFilter

// The fields of the 4-dword form that the extended form lacks.
#define XE2_SAMPLER_PLAIN_FIELDS(ns)                                                                                               \
  static constexpr CmdField kQuality = ns::kTrilinearFilterQuality, kAlgorithm = ns::kAnisotropicAlgorithm,                         \
                            kCoarseLod = ns::kCoarseLodQualityMode, kBorderMode = ns::kTextureBorderColorMode,                      \
                            kNullWeight = ns::kReturnFilterWeightForNullTexels,                                                     \
                            kBorderWeight = ns::kReturnFilterWeightForBorderTexels, kBorderPointer = ns::kBorderColorPointer

struct SamplerXe2 {
  XE2_SAMPLER_FIELDS(s2::st_sampler_state);
  XE2_SAMPLER_PLAIN_FIELDS(s2::st_sampler_state);
};
struct SamplerXe3 {
  XE2_SAMPLER_FIELDS(s3::st_sampler_state);
  XE2_SAMPLER_PLAIN_FIELDS(s3::st_sampler_state);
};
struct SamplerXe3p {
  XE2_SAMPLER_FIELDS(s3p::st_sampler_state);
  XE2_SAMPLER_PLAIN_FIELDS(s3p::st_sampler_state);
};
#undef XE2_SAMPLER_PLAIN_FIELDS
struct SamplerExtended {
  XE2_SAMPLER_FIELDS(s3p::st_sampler_state_extended);
  static constexpr CmdField kQuality = cmd::st::xe3p::st_sampler_state_extended::kMipFilterQuality;
};
#undef XE2_SAMPLER_FIELDS

// The fields only the 4-dword form has; the extended-only fields must be clear.
template <typename Fields>
void sampler_plain_only(Packer& q, const SamplerState& s) {
  q.flag(Fields::kAlgorithm, s.ewa_lod);
  q.set(Fields::kCoarseLod, s.coarse_lod_quality);
  q.flag(Fields::kBorderMode, s.dx9_border_color);
  q.flag(Fields::kNullWeight, s.null_texel_weight);
  q.flag(Fields::kBorderWeight, s.border_texel_weight);
  q.address(Fields::kBorderPointer, s.border_color_offset);   // an offset field: bits 31:6 in place, 64-byte aligned
  q.check(!s.low_quality_cube_corner && !s.ycrcb_border_passthrough);
  q.check(s.border_or_key[0] == 0 && s.border_or_key[1] == 0 && s.border_or_key[2] == 0 && s.border_or_key[3] == 0);
}

}  // namespace

// --- 3DSTATE_COARSE_PIXEL

bool coarse_pixel(Xe2CommandWriter& w, RenderGeneration generation, const CoarsePixel& state) {
  namespace cp = x3::pkt_3dstate_coarse_pixel;
  static_assert(cp::kLength == kCoarsePixelDwords, "3DSTATE_COARSE_PIXEL is 2 dwords");
  if (!xe3_or_later(generation)) [[unlikely]] return w.refuse();
  return emit(w, cp::kHeader, cp::kLength, [&](Packer& p, ArrayView<uint32_t>) {
    const uint32_t sx = static_cast<uint32_t>(state.size_x), sy = static_cast<uint32_t>(state.size_y);
    const uint32_t c0 = static_cast<uint32_t>(state.combiner0), c1 = static_cast<uint32_t>(state.combiner1);
    p.check(sx <= s3::enum_state_cps_size::kCpsize4 && sy <= s3::enum_state_cps_size::kCpsize4);
    p.check(c0 <= s3::enum_state_cps_combiner_opcode::kRelative && c1 <= s3::enum_state_cps_combiner_opcode::kRelative);
    p.set(cp::kCpsizex, sx);
    p.set(cp::kCpsizey, sy);
    p.set(cp::kCpsizecombiner0opcode, c0);
    p.set(cp::kCpsizecombiner1opcode, c1);
    p.flag(cp::kDisableCpsPointers, state.disable_cps_pointers);
  });
}

// --- the `_2` state pointers

namespace {
struct Pointer2Row {
  uint32_t header;
  CmdField pointer;
  CmdField valid;   // bits 0: no valid bit
};
constexpr Pointer2Row kPointer2[] = {
    {x3p::pkt_3dstate_viewport_state_pointers_cc_2::kHeader, x3p::pkt_3dstate_viewport_state_pointers_cc_2::kCcViewportPointer, {0, 0, 0}},
    {x3p::pkt_3dstate_viewport_state_pointers_sf_clip_2::kHeader,
     x3p::pkt_3dstate_viewport_state_pointers_sf_clip_2::kSfClipViewportPointer, {0, 0, 0}},
    {x3p::pkt_3dstate_scissor_state_pointers_2::kHeader, x3p::pkt_3dstate_scissor_state_pointers_2::kScissorRectPointer, {0, 0, 0}},
    {x3p::pkt_3dstate_cc_state_pointers_2::kHeader, x3p::pkt_3dstate_cc_state_pointers_2::kColorCalcStatePointer,
     x3p::pkt_3dstate_cc_state_pointers_2::kColorCalcStatePointerValid},
    {x3p::pkt_3dstate_blend_state_pointers_2::kHeader, x3p::pkt_3dstate_blend_state_pointers_2::kBlendStatePointer,
     x3p::pkt_3dstate_blend_state_pointers_2::kBlendStatePointerValid},
};
static_assert(sizeof(kPointer2) / sizeof(kPointer2[0]) == static_cast<uint32_t>(StatePointer2::Count), "one row per pointer");
static_assert(x3p::pkt_3dstate_blend_state_pointers_2::kLength == kStatePointer2Dwords &&
                  x3p::pkt_3dstate_viewport_state_pointers_cc_2::kLength == kStatePointer2Dwords,
              "the _2 pointer packets are 3 dwords");
}  // namespace

uint32_t state_pointer_2_alignment(StatePointer2 kind) {
  const uint32_t i = static_cast<uint32_t>(kind);
  return i < static_cast<uint32_t>(StatePointer2::Count) ? 1u << kPointer2[i].pointer.shift : 0;
}

bool state_pointer_2(Xe2CommandWriter& w, RenderGeneration generation, StatePointer2 kind, uint64_t address, bool valid) {
  const uint32_t i = static_cast<uint32_t>(kind);
  if (generation != RenderGeneration::Xe3P || i >= static_cast<uint32_t>(StatePointer2::Count)) [[unlikely]] return w.refuse();
  const Pointer2Row& row = kPointer2[i];
  if (row.valid.bits == 0 && !valid) [[unlikely]] return w.refuse();
  return emit(w, row.header, kStatePointer2Dwords, [&](Packer& p, ArrayView<uint32_t>) {
    p.address(row.pointer, address);
    if (row.valid.bits != 0) p.flag(row.valid, valid);
  });
}

// --- 3DSTATE_URB_MEMORY

bool urb_memory(Xe2CommandWriter& w, RenderGeneration generation, const UrbMemory& state) {
  namespace um = x3p::pkt_3dstate_urb_memory;
  namespace ub = s3p::st_3dstate_urb_memory_body;
  static_assert(um::kLength == kUrbMemoryDwords && um::kBody.dw + ub::kLength == kUrbMemoryDwords, "header and a 4-dword body");
  if (generation != RenderGeneration::Xe3P) [[unlikely]] return w.refuse();
  return emit(w, um::kHeader, um::kLength, [&](Packer& p, ArrayView<uint32_t> out) {
    if (!state.enable) {
      p.check(!state.not_in_stolen && state.bytes_per_slice == 0 && state.address == 0 && state.mocs == 0);
      return;
    }
    const uint64_t units = state.bytes_per_slice / kUrbMemoryUnitBytes;
    p.check(state.bytes_per_slice % kUrbMemoryUnitBytes == 0 && units >= 1 && units <= 16 && state.mocs != 0);
    Packer b(out, um::kBody.dw);
    b.flag(ub::kVertexMemoryUrbModeEnable, true);
    b.flag(ub::kMemoryInStolenMemoryDisable, state.not_in_stolen);
    if (p.ok()) b.set(ub::kVertexMemoryUrbSizePerslice, units - 1);
    b.address(ub::kMemoryUrbStartingAddress, state.address);
    b.set(ub::kMocs, state.mocs);
    p.check(b.ok());
  });
}

// --- MI_SEMAPHORE_WAIT_64

bool mi_semaphore_wait_64(Xe2CommandWriter& w, RenderGeneration generation, const SemaphoreWait64& wait) {
  namespace sw = x3p::pkt_mi_semaphore_wait_64;
  static_assert(sw::kLength == kSemaphoreWait64Dwords, "MI_SEMAPHORE_WAIT_64 is 7 dwords");
  if (generation != RenderGeneration::Xe3P) [[unlikely]] return w.refuse();
  return emit(w, sw::kHeader, sw::kLength, [&](Packer& p, ArrayView<uint32_t>) {
    const uint32_t op = static_cast<uint32_t>(wait.compare);
    p.check(op <= sw::kCompareOperationSadNotEqualSdd);
    p.set(sw::kCompareOperation, op);
    p.flag(sw::kCommandControlledInhibitContextSwitch, wait.inhibit_context_switch);
    p.flag(sw::kRegisterPollMode, wait.register_poll);
    p.flag(sw::kIndirectSemaphoreDataDword, wait.indirect_data);
    p.flag(sw::kWorkloadPartitionIdOffsetEnable, wait.partition_offset);
    p.flag(sw::kN64bCompareDisable, wait.compare_32bit);
    p.flag(sw::kMemoryType, wait.global_gtt);
    p.check(!wait.compare_32bit || (wait.data >> 32) == 0);
    p.set(sw::kSemaphoreDataDword, wait.data);
    const bool wide_memory = !wait.compare_32bit && !wait.register_poll;
    p.address(sw::kSemaphoreAddress, wait.address, wide_memory ? 8 : 4);
    p.set(sw::kWaitTokenNumber, wait.wait_token);
  });
}

// --- compute encodings

Optional<uint32_t> slm_size_encoding(RenderGeneration generation, uint32_t bytes) {
  return generation == RenderGeneration::Xe3P ? smallest_holding(kSlm2, bytes, 1024) : smallest_holding(kSlmXe2, bytes, 1024);
}
Optional<uint32_t> slm_size_bytes(RenderGeneration generation, uint32_t encoding) {
  return generation == RenderGeneration::Xe3P ? size_of(kSlm2, encoding) : size_of(kSlmXe2, encoding);
}
Optional<uint32_t> preferred_slm_encoding(uint32_t bytes) { return smallest_holding(kPreferredSlm, bytes, 1024); }
Optional<uint32_t> barrier_encoding(uint32_t count) { return smallest_holding(kBarriers, count, 1); }
Optional<uint32_t> dispatch_size_encoding(RenderGeneration generation, uint32_t groups) {
  uint32_t step;
  switch (groups) {
    case 8: step = 0; break;
    case 4: step = 1; break;
    case 2: step = 2; break;
    case 1: step = 3; break;
    default: return {};
  }
  return generation == RenderGeneration::Xe3P ? step * 2 : step;
}

// --- COMPUTE_WALKER_2, EXECUTE_INDIRECT_DISPATCH_2

bool compute_walker_2(Xe2CommandWriter& w, RenderGeneration generation, const ComputeWalker2& c) {
  namespace cw = x3p::pkt_compute_walker_2;
  if (generation != RenderGeneration::Xe3P) [[unlikely]] return w.refuse();
  return emit(w, cw::kHeader, cw::kLength, [&](Packer& p, ArrayView<uint32_t> out) {
    p.flag(cw::kPredicateEnable, c.predicate);
    p.flag(cw::kWorkloadPartitionEnable, c.workload_partition);
    p.flag(cw::kIndirectParameterEnable, c.indirect_parameters);
    p.flag(cw::kPreemptHighPri, c.preempt_high_priority);
    p.flag(cw::kDispatchComplete, c.dispatch_complete);
    p.flag(cw::kPostsyncAllocated, c.postsync_allocated);
    walker_body_2(p, cw::kBody.dw, c, out);
  });
}

bool execute_indirect_dispatch_2(Xe2CommandWriter& w, RenderGeneration generation, const ExecuteIndirectDispatch2& d) {
  namespace ei = x3p::pkt_execute_indirect_dispatch_2;
  if (generation != RenderGeneration::Xe3P) [[unlikely]] return w.refuse();
  const ComputeWalker2& b = d.body;
  if (b.predicate || b.workload_partition || b.indirect_parameters || b.preempt_high_priority || b.dispatch_complete ||
      b.postsync_allocated) [[unlikely]] {
    return w.refuse();
  }
  return emit(w, ei::kHeader, ei::kLength, [&](Packer& p, ArrayView<uint32_t> out) {
    p.flag(ei::kPredicateEnable, d.predicate);
    p.set(ei::kMocs, d.mocs);
    p.set(ei::kMaxCount, d.max_count);
    p.flag(ei::kCountBufferIndirectEnable, d.count_from_buffer);
    p.check(d.count_from_buffer || d.count_buffer == 0);
    p.address(ei::kCountBufferAddress, d.count_buffer);
    p.address(ei::kArgumentBufferStartAddress, d.argument_buffer);
    walker_body_2(p, ei::kBody.dw, b, out);
  });
}

// --- 3DSTATE_PUSH_CONSTANT_ALLOC_*

namespace {
struct PushRow {
  uint32_t header;
  CmdField size, offset;
};
constexpr PushRow kPushXe2[] = {
    {x2::pkt_3dstate_push_constant_alloc_vs::kHeader, x2::pkt_3dstate_push_constant_alloc_vs::kConstantBufferSize,
     x2::pkt_3dstate_push_constant_alloc_vs::kConstantBufferOffset},
    {x2::pkt_3dstate_push_constant_alloc_hs::kHeader, x2::pkt_3dstate_push_constant_alloc_hs::kConstantBufferSize,
     x2::pkt_3dstate_push_constant_alloc_hs::kConstantBufferOffset},
    {x2::pkt_3dstate_push_constant_alloc_ds::kHeader, x2::pkt_3dstate_push_constant_alloc_ds::kConstantBufferSize,
     x2::pkt_3dstate_push_constant_alloc_ds::kConstantBufferOffset},
    {x2::pkt_3dstate_push_constant_alloc_gs::kHeader, x2::pkt_3dstate_push_constant_alloc_gs::kConstantBufferSize,
     x2::pkt_3dstate_push_constant_alloc_gs::kConstantBufferOffset},
    {0, {0, 0, 0}, {0, 0, 0}},   // no pixel-shader packet before Xe3P
};
constexpr PushRow kPushXe3p[] = {
    {x3p::pkt_3dstate_push_constant_alloc_vs::kHeader, x3p::pkt_3dstate_push_constant_alloc_vs::kConstantBufferSize,
     x3p::pkt_3dstate_push_constant_alloc_vs::kConstantBufferOffset},
    {x3p::pkt_3dstate_push_constant_alloc_hs::kHeader, x3p::pkt_3dstate_push_constant_alloc_hs::kConstantBufferSize,
     x3p::pkt_3dstate_push_constant_alloc_hs::kConstantBufferOffset},
    {x3p::pkt_3dstate_push_constant_alloc_ds::kHeader, x3p::pkt_3dstate_push_constant_alloc_ds::kConstantBufferSize,
     x3p::pkt_3dstate_push_constant_alloc_ds::kConstantBufferOffset},
    {x3p::pkt_3dstate_push_constant_alloc_gs::kHeader, x3p::pkt_3dstate_push_constant_alloc_gs::kConstantBufferSize,
     x3p::pkt_3dstate_push_constant_alloc_gs::kConstantBufferOffset},
    {x3p::pkt_3dstate_push_constant_alloc_ps::kHeader, x3p::pkt_3dstate_push_constant_alloc_ps::kConstantBufferSize,
     x3p::pkt_3dstate_push_constant_alloc_ps::kConstantBufferOffset},
};
static_assert(sizeof(kPushXe2) / sizeof(kPushXe2[0]) == static_cast<uint32_t>(PushConstantStage::Count), "one row per stage");
static_assert(x3p::pkt_3dstate_push_constant_alloc_vs::kLength == kPushConstantAllocDwords, "2 dwords");
}  // namespace

bool push_constant_alloc(Xe2CommandWriter& w, RenderGeneration generation, PushConstantStage stage, uint32_t size, uint32_t offset) {
  const uint32_t i = static_cast<uint32_t>(stage);
  if (i >= static_cast<uint32_t>(PushConstantStage::Count)) [[unlikely]] return w.refuse();
  const PushRow& row = generation == RenderGeneration::Xe3P ? kPushXe3p[i] : kPushXe2[i];
  if (row.header == 0) [[unlikely]] return w.refuse();
  return emit(w, row.header, kPushConstantAllocDwords, [&](Packer& p, ArrayView<uint32_t>) {
    p.set(row.size, size);
    p.set(row.offset, offset);
  });
}

// --- shader dispatch

bool mesh_task_simd8_available(RenderGeneration generation) { return generation == RenderGeneration::Xe2; }
bool vs_simd32_available(RenderGeneration generation) { return generation == RenderGeneration::Xe3P; }

bool set_vs_simd32(ArrayView<uint32_t> vs, RenderGeneration generation, bool enable) {
  namespace v = x3p::pkt_3dstate_vs;
  if (!vs_simd32_available(generation) || vs.size() < v::kLength) [[unlikely]] return false;
  const uint32_t bit = 1u << v::kSimd32DispatchEnable.shift;
  vs[v::kSimd32DispatchEnable.dw] = enable ? (vs[v::kSimd32DispatchEnable.dw] | bit) : (vs[v::kSimd32DispatchEnable.dw] & ~bit);
  return true;
}
static_assert(x3p::pkt_3dstate_vs::kSimd32DispatchEnable.bits == 1, "one bit");
static_assert(x2::pkt_3dstate_mesh_shader::kMessageSimdSimd8 == 0 && x2::pkt_3dstate_mesh_shader::kSimdSizeSimd8 == 0,
              "SIMD8 is value 0 on Xe2");

// --- 3DSTATE_3D_MODE, 3DSTATE_TBIMR_TILE_PASS_INFO

namespace {
namespace m2 = x2::pkt_3dstate_3d_mode;
namespace m3p = x3p::pkt_3dstate_3d_mode;
struct ModeRow {
  CmdField value;
  CmdField mask;   // bits 0: none
};
// The Xe2 packet (Xe3 does not redefine it); Xe3P keeps these fields where they are (checked in the test) and adds the KSP1 bit.
constexpr ModeRow kMode3d[] = {
    {m2::kCrossSliceHashingMode, m2::kCrossSliceHashingModeMask},
    {m2::kN3dScoreboardHashingMode, m2::kN3dScoreboardHashingModeMask},
    {m2::kSubsliceHashingTableEnable, m2::kSubsliceHashingTableEnableMask},
    {m2::kSliceHashingTableEnable, m2::kSliceHashingTableEnableMask},
    {m2::kDx10OglBorderModeForYcrcb, m2::kDx10OglBorderModeForYcrcbMask},
    {m2::kEnableOooReadsInRcpb, m2::kEnableOooReadsInRcpbMask},
    {m2::kAmfsMocs, m2::kAmfsMocsMask},
    {m2::kStateCacheRedirectToCsSectionEnable, m2::kStateCacheRedirectToCsSectionEnableMask},
    {m2::kRccRhwoOptimizationDisable, m2::kRccRhwoOptimizationDisableMask},
    {m3p::kEnableRegisterPerThreadForKsp1, {0, 0, 0}},
};
static_assert(sizeof(kMode3d) / sizeof(kMode3d[0]) == static_cast<uint32_t>(Mode3dField::Count), "one row per field");
static_assert(m2::kLength == kMode3dDwords && m3p::kLength == kMode3dDwords && m2::kHeader == m3p::kHeader, "same packet length");
}  // namespace

bool mode_3d(Xe2CommandWriter& w, RenderGeneration generation, ArrayView<const Mode3dChange> changes) {
  return emit(w, m2::kHeader, kMode3dDwords, [&](Packer& p, ArrayView<uint32_t>) {
    uint32_t seen = 0;
    for (const Mode3dChange& c : changes) {
      const uint32_t i = static_cast<uint32_t>(c.field);
      if (i >= static_cast<uint32_t>(Mode3dField::Count)) [[unlikely]] {
        p.fail();
        return;
      }
      p.check((seen & (1u << i)) == 0);
      seen |= 1u << i;
      if (c.field == Mode3dField::Ksp1RegisterCount) p.check(generation == RenderGeneration::Xe3P);
      if (c.field == Mode3dField::CrossSliceHashing) {
        p.check(c.value == m2::kCrossSliceHashingModeNormalMode || c.value == m2::kCrossSliceHashingModeDisable ||
                c.value == m2::kCrossSliceHashingModeHashing32x32);
      }
      const ModeRow& row = kMode3d[i];
      p.set(row.value, c.value);
      if (row.mask.bits != 0) p.set(row.mask, field_limit(row.mask.bits));
    }
  });
}

bool tbimr_tile_pass(Xe2CommandWriter& w, RenderGeneration generation, const TbimrTilePass& t) {
  namespace tb = x2::pkt_3dstate_tbimr_tile_pass_info;
  namespace tb3p = x3p::pkt_3dstate_tbimr_tile_pass_info;
  static_assert(tb::kLength == kTbimrTilePassDwords && tb3p::kLength == kTbimrTilePassDwords && tb::kHeader == tb3p::kHeader,
                "4 dwords on every generation");
  const bool poly = generation == RenderGeneration::Xe3P;
  return emit(w, tb::kHeader, kTbimrTilePassDwords, [&](Packer& p, ArrayView<uint32_t>) {
    p.set(tb::kTileRectangleHeight, t.tile_height);
    p.set(tb::kTileRectangleWidth, t.tile_width);
    p.set(tb::kVerticalTileCount, t.vertical_tiles);
    p.set(tb::kHorizontalTileCount, t.horizontal_tiles);
    p.flag(tb::kWalkPattern, t.walk_pattern);
    p.flag(tb::kTileBoxCheck, t.tile_box_check);
    p.set(tb::kTbimrBatchSize, t.batch_size);
    if (poly) {
      p.set(tb3p::kPolyTriggerWidth, t.poly_trigger_width);
      p.set(tb3p::kPolyTriggerHeight, t.poly_trigger_height);
    } else {
      p.check(t.poly_trigger_width == 0 && t.poly_trigger_height == 0);
    }
  });
}

// --- SAMPLER_STATE, SAMPLER_STATE_EXTENDED, BLEND_STATE_ENTRY

bool sampler_state(ArrayView<uint32_t> out, RenderGeneration generation, const SamplerState& s) {
  if (out.size() < kSamplerStateDwords) [[unlikely]] return false;
  uint32_t scratch[kSamplerStateDwords] = {};
  ArrayView<uint32_t> view(scratch, kSamplerStateDwords);
  Packer q(view, 0);
  switch (generation) {
    case RenderGeneration::Xe2:
      sampler_common<SamplerXe2>(q, generation, s);
      sampler_plain_only<SamplerXe2>(q, s);
      q.check(s.sample_d_performance == 0);
      break;
    case RenderGeneration::Xe3:
      sampler_common<SamplerXe3>(q, generation, s);
      sampler_plain_only<SamplerXe3>(q, s);
      q.check(s.sample_d_performance == 0);
      break;
    case RenderGeneration::Xe3P:
      sampler_common<SamplerXe3p>(q, generation, s);
      sampler_plain_only<SamplerXe3p>(q, s);
      q.set(s3p::st_sampler_state::kSampleDPerformance, s.sample_d_performance);
      break;
    default: q.fail(); break;
  }
  if (!q.ok()) [[unlikely]] return false;
  for (uint32_t i = 0; i < kSamplerStateDwords; ++i) out[i] = scratch[i];
  return true;
}

bool sampler_state_extended(ArrayView<uint32_t> out, RenderGeneration generation, const SamplerState& s) {
  namespace se = s3p::st_sampler_state_extended;
  static_assert(se::kLength == kSamplerStateExtendedDwords, "SAMPLER_STATE_EXTENDED is 8 dwords");
  if (generation != RenderGeneration::Xe3P || out.size() < kSamplerStateExtendedDwords) [[unlikely]] return false;
  uint32_t scratch[kSamplerStateExtendedDwords] = {};
  ArrayView<uint32_t> view(scratch, kSamplerStateExtendedDwords);
  Packer q(view, 0);
  sampler_common<SamplerExtended>(q, generation, s);
  q.flag(se::kLodAlgorithm, s.ewa_lod);
  q.flag(se::kLowQualityCubeCornerModeEnabled, s.low_quality_cube_corner);
  q.flag(se::kYcrcbBorderMode, s.ycrcb_border_passthrough);
  q.set(se::kSampleDPerformance, s.sample_d_performance);
  // Fields of the 4-dword form that this one does not have.
  q.check(s.coarse_lod_quality == 0 && !s.dx9_border_color && !s.null_texel_weight && !s.border_texel_weight &&
          s.border_color_offset == 0);
  q.set(se::kBorderColorRed, s.border_or_key[0]);
  q.set(se::kBorderColorGreen, s.border_or_key[1]);
  q.set(se::kBorderColorBlue, s.border_or_key[2]);
  q.set(se::kBorderColorAlpha, s.border_or_key[3]);
  if (!q.ok()) [[unlikely]] return false;
  for (uint32_t i = 0; i < kSamplerStateExtendedDwords; ++i) out[i] = scratch[i];
  return true;
}

namespace {
constexpr uint32_t kBlendFactors[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 17, 18, 19, 20, 21, 23, 24, 25, 26};
}  // namespace

bool blend_state_entry(ArrayView<uint32_t> out, RenderGeneration generation, const BlendStateEntry& e) {
  namespace b2 = s2::st_blend_state_entry;
  namespace b3 = s3::st_blend_state_entry;
  static_assert(b2::kLength == kBlendStateEntryDwords && b3::kLength == kBlendStateEntryDwords, "2 dwords");
  if (out.size() < kBlendStateEntryDwords) [[unlikely]] return false;
  uint32_t scratch[kBlendStateEntryDwords] = {};
  ArrayView<uint32_t> view(scratch, kBlendStateEntryDwords);
  Packer q(view, 0);
  // The Xe3 entry is the Xe2 one plus "simple float blend enable"; the shared fields sit at the same places (checked in the test).
  q.flag(b2::kWriteDisableRed, e.write_disable_red);
  q.flag(b2::kWriteDisableGreen, e.write_disable_green);
  q.flag(b2::kWriteDisableBlue, e.write_disable_blue);
  q.flag(b2::kWriteDisableAlpha, e.write_disable_alpha);
  q.flag(b2::kColorBufferBlendEnable, e.blend);
  q.check(e.color_function <= s2::enum_3d_color_buffer_blend_function::kMax &&
          e.alpha_function <= s2::enum_3d_color_buffer_blend_function::kMax);
  q.check(one_of(e.source_factor, kBlendFactors) && one_of(e.destination_factor, kBlendFactors) &&
          one_of(e.source_alpha_factor, kBlendFactors) && one_of(e.destination_alpha_factor, kBlendFactors));
  q.set(b2::kColorBlendFunction, e.color_function);
  q.set(b2::kAlphaBlendFunction, e.alpha_function);
  q.set(b2::kSourceBlendFactor, e.source_factor);
  q.set(b2::kDestinationBlendFactor, e.destination_factor);
  q.set(b2::kSourceAlphaBlendFactor, e.source_alpha_factor);
  q.set(b2::kDestinationAlphaBlendFactor, e.destination_alpha_factor);
  q.flag(b2::kPostBlendColorClampEnable, e.post_blend_clamp);
  q.flag(b2::kPreBlendColorClampEnable, e.pre_blend_clamp);
  q.flag(b2::kPreBlendSourceOnlyClampEnable, e.pre_blend_source_only_clamp);
  q.check(e.clamp_range <= b2::kColorClampRangeColorclampRtformat);
  q.set(b2::kColorClampRange, e.clamp_range);
  q.flag(b2::kLogicOpEnable, e.logic_op);
  q.set(b2::kLogicOpFunction, e.logic_op_function);
  if (xe3_or_later(generation)) {
    q.flag(b3::kSimpleFloatBlendEnable, e.simple_float_blend);
  } else {
    q.check(!e.simple_float_blend);
  }
  if (!q.ok()) [[unlikely]] return false;
  for (uint32_t i = 0; i < kBlendStateEntryDwords; ++i) out[i] = scratch[i];
  return true;
}

// --- RT_DISPATCH_GLOBALS

uint32_t rt_dispatch_globals_dwords(RenderGeneration generation) {
  return generation == RenderGeneration::Xe2 ? kRtDispatchGlobalsXe2Dwords : kRtDispatchGlobalsXe3Dwords;
}

bool rt_dispatch_globals(ArrayView<uint32_t> out, RenderGeneration generation, const RtDispatchGlobals& g) {
  static_assert(r2::st_rt_dispatch_globals::kLength == kRtDispatchGlobalsXe2Dwords &&
                    r3::st_rt_dispatch_globals::kLength == kRtDispatchGlobalsXe3Dwords,
                "20 and 21 dwords");
  const uint32_t length = rt_dispatch_globals_dwords(generation);
  if (out.size() < length) [[unlikely]] return false;
  uint32_t scratch[kRtDispatchGlobalsXe3Dwords] = {};
  ArrayView<uint32_t> view(scratch, length);
  Packer q(view, 0);
  if (generation == RenderGeneration::Xe2) {
    namespace d = r2::st_rt_dispatch_globals;
    namespace h = r2::st_bindless_shader_record;
    namespace t = r2::st_rt_shader_table;
    q.address(d::kMemBaseAddress, g.memory_base);
    Packer handler(view, d::kCallStackHandler.dw);
    handler.address(h::kKernelStartPointer, g.call_stack_kernel);
    handler.set(h::kOffsetToLocalArguments, g.call_stack_local_arguments);
    handler.flag(h::kBindlessShaderDispatchMode, g.call_stack_simd8);
    q.check(handler.ok() && g.call_stack_registers == 0);
    q.set(d::kAsyncRtStackSize, g.async_stack_size);
    q.set(d::kNumDssRtStacks, g.dss_rt_stacks);
    q.set(d::kMaxBvhLevels, g.max_bvh_levels);
    q.flag(d::kFlags, g.depth_test_less_equal);
    const RtShaderTable* tables[3] = {&g.hit_groups, &g.miss_groups, &g.callable_groups};
    const uint32_t at[3] = {d::kHitGroupTable.dw, d::kMissGroupTable.dw, d::kCallableGroupTable.dw};
    for (uint32_t i = 0; i < 3; ++i) {
      Packer table(view, at[i]);
      table.address(t::kBaseAddress, tables[i]->base);
      table.set(t::kStride, tables[i]->stride);
      q.check(table.ok());
    }
    q.set(d::kSwStackSize, g.sw_stack_size);
    q.set(d::kLaunchWidth, g.launch[0]);
    q.set(d::kLaunchHeight, g.launch[1]);
    q.set(d::kLaunchDepth, g.launch[2]);
    q.address(d::kResumeShaderTable, g.resume_shader_table);
  } else {
    namespace d = r3::st_rt_dispatch_globals;
    namespace h = r3::st_call_stack_handler;
    q.address(d::kMemBaseAddress, g.memory_base);
    Packer handler(view, d::kCallStackHandler.dw);
    handler.address(h::kKernelStartPointer, g.call_stack_kernel);
    handler.set(h::kOffsetToLocalArguments, g.call_stack_local_arguments);
    handler.set(h::kRegistersPerThread, g.call_stack_registers);
    q.check(handler.ok() && !g.call_stack_simd8);   // Xe3 dispatches SIMD16 only
    q.set(d::kAsyncRtStackSize, g.async_stack_size);
    q.set(d::kNumDssRtStacks, g.dss_rt_stacks);
    q.set(d::kMaxBvhLevels, g.max_bvh_levels);
    q.set(d::kHitGroupStride, g.hit_groups.stride);
    q.set(d::kMissGroupStride, g.miss_groups.stride);
    q.flag(d::kFlags, g.depth_test_less_equal);
    q.address(d::kHitGroupTable, g.hit_groups.base);
    q.address(d::kMissGroupTable, g.miss_groups.base);
    q.set(d::kSwStackSize, g.sw_stack_size);
    q.set(d::kLaunchWidth, g.launch[0]);
    q.set(d::kLaunchHeight, g.launch[1]);
    q.set(d::kLaunchDepth, g.launch[2]);
    q.address(d::kCallableGroupTable, g.callable_groups.base);
    q.set(d::kCallableGroupStride, g.callable_groups.stride);
    q.address(d::kResumeShaderTable, g.resume_shader_table);
  }
  if (!q.ok()) [[unlikely]] return false;
  for (uint32_t i = 0; i < length; ++i) out[i] = scratch[i];
  return true;
}

}  // namespace hardware::intel_xe2
