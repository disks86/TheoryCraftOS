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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerComputeMethods.hpp"

namespace hardware::nv_kepler {

namespace mf = nv_memfifo;
namespace m = mthd::a0c0;   // KEPLER_COMPUTE_B keeps every method used here at the same offset (MethodsOther.md: nothing changed)
namespace q = qmd0006a;   // identical in KEPLER_COMPUTE_B's QMD
using S = NvKeplerStatus;

namespace {

constexpr uint64_t k40Bits = uint64_t{1} << 40;
constexpr uint32_t kSharedAlign = 0x100;
constexpr uint32_t k16Bits = 0xffff;
constexpr uint32_t k24Bits = 0xffffff;

bool range_ok(uint64_t address, uint64_t bytes) { return address < k40Bits && bytes <= k40Bits - address; }

uint32_t upper(uint64_t address) { return static_cast<uint32_t>(address >> 32) & 0xff; }
uint32_t lower(uint64_t address) { return static_cast<uint32_t>(address); }

constexpr uint32_t shared_limit(NvKeplerL1Config c) { return static_cast<uint32_t>(c) * 0x4000; }   // 16, 32 or 48 KiB

bool release_ok(const NvKeplerQmdRelease& r) {
  if (!r.enable) return !r.reduction;
  const uint64_t align = r.one_word ? 4 : 16;
  if ((r.address & (align - 1)) != 0 || !range_ok(r.address, r.one_word ? 4 : 16)) [[unlikely]] return false;
  return !r.reduction || r.reduction_op <= q::kRelease0ReductionOp_RedXor;
}

}  // namespace

uint64_t nvk_compute_local_per_sm(uint64_t scratch_bytes, uint32_t sm_count) {
  if (sm_count == 0) [[unlikely]] return 0;
  const uint64_t per_sm = scratch_bytes / sm_count;
  // Only the low word is rounded down (11.7 step 1); the granule divides 2^32, so this is the same as rounding the whole value.
  return per_sm & ~uint64_t{kNvKeplerComputeLocalGranule - 1};
}

bool nvk_qmd_set(NvKeplerQmd& qmd, NvKeplerQmdField f, uint32_t value) {
  if (f.hi < f.lo || f.hi >= kNvKeplerQmdBytes * 8 || f.hi - f.lo >= 32) [[unlikely]] return false;
  const uint32_t bits = f.hi - f.lo + 1u;
  if (bits < 32 && (value >> bits) != 0) [[unlikely]] return false;
  const uint32_t word = f.lo / 32, shift = f.lo % 32;
  const uint64_t mask = (bits == 32 ? uint64_t{0xffffffff} : ((uint64_t{1} << bits) - 1)) << shift;
  uint64_t pair = qmd.words[word];
  const bool spans = shift + bits > 32;
  if (spans) pair |= uint64_t{qmd.words[word + 1]} << 32;
  pair = (pair & ~mask) | ((uint64_t{value} << shift) & mask);
  qmd.words[word] = static_cast<uint32_t>(pair);
  if (spans) qmd.words[word + 1] = static_cast<uint32_t>(pair >> 32);
  return true;
}

uint32_t nvk_qmd_get(const NvKeplerQmd& qmd, NvKeplerQmdField f) {
  if (f.hi < f.lo || f.hi >= kNvKeplerQmdBytes * 8 || f.hi - f.lo >= 32) [[unlikely]] return 0;
  const uint32_t bits = f.hi - f.lo + 1u;
  const uint32_t word = f.lo / 32, shift = f.lo % 32;
  uint64_t pair = qmd.words[word];
  if (shift + bits > 32) pair |= uint64_t{qmd.words[word + 1]} << 32;
  const uint64_t mask = bits == 32 ? uint64_t{0xffffffff} : ((uint64_t{1} << bits) - 1);
  return static_cast<uint32_t>((pair >> shift) & mask);
}

NvKeplerStatus nvk_compute_bind(mf::NvMemFifoPushWriter& push, const NvKeplerChip& chip, uint32_t subchannel) {
  if (subchannel > 3 || (chip.classes.compute != mthd::a0c0::kClass && chip.classes.compute != mthd::a1c0::kClass)) [[unlikely]] {
    return S::BadArgument;
  }
  return push.set_object(subchannel, chip.classes.compute) ? S::Ok : S::OutOfMemory;
}

NvKeplerStatus nvk_compute_setup(mf::NvMemFifoPushWriter& push, const NvKeplerChip& chip, uint32_t subchannel, const NvKeplerComputeSetup& s) {
  if (subchannel > 3) [[unlikely]] return S::BadArgument;
  if (!range_ok(s.scratch_address, s.scratch_bytes) || s.code_address >= k40Bits) [[unlikely]] return S::BadArgument;
  if (s.scratch_bytes != 0 && s.sm_count == 0) [[unlikely]] return S::BadArgument;
  const uint64_t per_sm = nvk_compute_local_per_sm(s.scratch_bytes, s.sm_count);
  if (per_sm >= k40Bits) [[unlikely]] return S::BadArgument;   // SIZE_UPPER is 8 bits

  const uint64_t start = push.size();
  bool ok = true;
  const uint32_t temp[2] = {upper(s.scratch_address), lower(s.scratch_address)};
  ok = ok && push.increasing(subchannel, m::kSetShaderLocalMemoryA, ArrayView<const uint32_t>(temp));
  const uint32_t sm = m::kSetShaderLocalMemoryNonThrottledC_MaxSmCount.place(kNvKeplerComputeMaxSmCount);
  const uint32_t sizes[6] = {upper(per_sm), lower(per_sm), sm, upper(per_sm), lower(per_sm), sm};
  ok = ok && push.increasing(subchannel, m::kSetShaderLocalMemoryNonThrottledA, ArrayView<const uint32_t>(sizes));
  ok = ok && push.method(subchannel, m::kSetShaderLocalMemoryWindow, kNvKeplerComputeLocalWindow);
  ok = ok && push.method(subchannel, m::kSetShaderSharedMemoryWindow, kNvKeplerComputeSharedWindow);
  const uint32_t code[2] = {upper(s.code_address), lower(s.code_address)};
  ok = ok && push.increasing(subchannel, m::kSetProgramRegionA, ArrayView<const uint32_t>(code));
  if (s.spa_version) ok = ok && push.method(subchannel, m::kSetSpaVersion, chip.spa_version & 0xffff);
  if (chip.cwd_ref_counters) {
    uint32_t counters[kNvKeplerCwdRefCounters];
    for (uint32_t k = 0; k < kNvKeplerCwdRefCounters; ++k) {
      const uint32_t i = kNvKeplerCwdRefCounters - 1 - k;   // 63 down to 0
      counters[k] = m::kSetCwdRefCounter_Value.place(kNvKeplerCwdRefValue) | m::kSetCwdRefCounter_Select.place(i);
    }
    ok = ok && push.non_increasing(subchannel, m::kSetCwdRefCounter, ArrayView<const uint32_t>(counters));
    ok = ok && push.method(subchannel, m::kWaitForIdle, 0);   // SERIALIZE
  }
  if (!ok) [[unlikely]] {
    (void)push.rewind(start);
    return S::OutOfMemory;
  }
  return S::Ok;
}

NvKeplerStatus nvk_qmd_build(const NvKeplerComputeLaunch& l, NvKeplerQmd* out) {
  if (out == nullptr) [[unlikely]] return S::BadArgument;
  if (l.grid[0] == 0 || l.grid[1] == 0 || l.grid[1] > k16Bits || l.grid[2] == 0 || l.grid[2] > k16Bits) [[unlikely]] return S::BadArgument;
  for (const uint32_t b : l.block) {
    if (b == 0 || b > k16Bits) [[unlikely]] return S::BadArgument;
  }
  const uint8_t l1 = static_cast<uint8_t>(l.l1);
  if (l1 < 1 || l1 > 3) [[unlikely]] return S::BadArgument;
  // The limits are multiples of 0x100, so a size within one stays within it after rounding up.
  if (l.shared_bytes > shared_limit(l.l1)) [[unlikely]] return S::BadArgument;
  const uint32_t shared = (l.shared_bytes + (kSharedAlign - 1)) & ~(kSharedAlign - 1);
  if (l.local_low_bytes > k24Bits || l.local_high_bytes > k24Bits || l.registers > 0xff || l.barriers > 0x1f) [[unlikely]] {
    return S::BadArgument;
  }
  for (const NvKeplerQmdConstantBuffer& cb : l.cb) {
    if (cb.bytes == 0) {
      if (cb.address != 0 || cb.invalidate) [[unlikely]] return S::BadArgument;
      continue;
    }
    if (cb.bytes > kNvKeplerQmdConstantBufferMaxBytes || (cb.address & (kNvKeplerQmdConstantBufferAlignment - 1)) != 0 ||
        !range_ok(cb.address, cb.bytes)) [[unlikely]] {
      return S::BadArgument;
    }
  }
  if (!release_ok(l.release[0]) || !release_ok(l.release[1])) [[unlikely]] return S::BadArgument;

  NvKeplerQmd d;
  bool ok = true;
  ok &= nvk_qmd_set(d, q::kInvalidateTextureHeaderCache, l.invalidate_texture_headers);
  ok &= nvk_qmd_set(d, q::kInvalidateTextureSamplerCache, l.invalidate_texture_samplers);
  ok &= nvk_qmd_set(d, q::kInvalidateTextureDataCache, l.invalidate_texture_data);
  ok &= nvk_qmd_set(d, q::kInvalidateShaderDataCache, l.invalidate_shader_data);
  ok &= nvk_qmd_set(d, q::kInvalidateInstructionCache, l.invalidate_instructions);
  ok &= nvk_qmd_set(d, q::kInvalidateShaderConstantCache, l.invalidate_constants);
  ok &= nvk_qmd_set(d, q::kProgramOffset, l.program_offset);
  ok &= nvk_qmd_set(d, q::kReleaseMembarType, q::kReleaseMembarType_FeSysmembar);
  ok &= nvk_qmd_set(d, q::kCwdMembarType, q::kCwdMembarType_L1Sysmembar);
  ok &= nvk_qmd_set(d, q::kThrottled, l.throttled);
  ok &= nvk_qmd_set(d, q::kApiVisibleCallLimit, q::kApiVisibleCallLimit_NoCheck);
  ok &= nvk_qmd_set(d, q::kSharedMemoryBankMapping, l.eight_byte_banks ? q::kSharedMemoryBankMapping_EightBytesPerBank
                                                                       : q::kSharedMemoryBankMapping_FourBytesPerBank);
  ok &= nvk_qmd_set(d, q::kSamplerIndex, l.sampler_via_header_index ? q::kSamplerIndex_ViaHeaderIndex : q::kSamplerIndex_Independently);
  ok &= nvk_qmd_set(d, q::kCtaRasterWidth, l.grid[0]);
  ok &= nvk_qmd_set(d, q::kCtaRasterHeight, l.grid[1]);
  ok &= nvk_qmd_set(d, q::kCtaRasterDepth, l.grid[2]);
  ok &= nvk_qmd_set(d, q::kSharedMemorySize, shared);
  ok &= nvk_qmd_set(d, q::kQmdVersion, kNvKeplerQmdVersion);
  ok &= nvk_qmd_set(d, q::kQmdMajorVersion, kNvKeplerQmdMajorVersion);
  ok &= nvk_qmd_set(d, q::kCtaThreadDimension0, l.block[0]);
  ok &= nvk_qmd_set(d, q::kCtaThreadDimension1, l.block[1]);
  ok &= nvk_qmd_set(d, q::kCtaThreadDimension2, l.block[2]);
  ok &= nvk_qmd_set(d, q::kL1Configuration, l1);
  for (uint32_t i = 0; i < kNvKeplerQmdConstantBuffers; ++i) {
    const NvKeplerQmdConstantBuffer& cb = l.cb[i];
    if (cb.bytes == 0) continue;
    ok &= nvk_qmd_set(d, q::kConstantBufferValid(i), q::kConstantBufferValid_True);
    ok &= nvk_qmd_set(d, q::kConstantBufferAddrLower(i), lower(cb.address));
    ok &= nvk_qmd_set(d, q::kConstantBufferAddrUpper(i), upper(cb.address));
    ok &= nvk_qmd_set(d, q::kConstantBufferInvalidate(i), cb.invalidate);
    ok &= nvk_qmd_set(d, q::kConstantBufferSize(i), cb.bytes);
  }
  const struct {
    NvKeplerQmdField enable, lo, hi, op, format, reduce, size, payload;
  } releases[2] = {
      {q::kSemaphoreReleaseEnable0, q::kRelease0AddressLower, q::kRelease0AddressUpper, q::kRelease0ReductionOp,
       q::kRelease0ReductionFormat, q::kRelease0ReductionEnable, q::kRelease0StructureSize, q::kRelease0Payload},
      {q::kSemaphoreReleaseEnable1, q::kRelease1AddressLower, q::kRelease1AddressUpper, q::kRelease1ReductionOp,
       q::kRelease1ReductionFormat, q::kRelease1ReductionEnable, q::kRelease1StructureSize, q::kRelease1Payload},
  };
  for (uint32_t i = 0; i < 2; ++i) {
    const NvKeplerQmdRelease& r = l.release[i];
    if (!r.enable) continue;
    const auto& f = releases[i];
    ok &= nvk_qmd_set(d, f.enable, 1);
    ok &= nvk_qmd_set(d, f.lo, lower(r.address));
    ok &= nvk_qmd_set(d, f.hi, upper(r.address));
    ok &= nvk_qmd_set(d, f.size, r.one_word ? q::kRelease0StructureSize_OneWord : q::kRelease0StructureSize_FourWords);
    ok &= nvk_qmd_set(d, f.payload, r.payload);
    if (r.reduction) {
      ok &= nvk_qmd_set(d, f.reduce, 1);
      ok &= nvk_qmd_set(d, f.op, r.reduction_op);
      ok &= nvk_qmd_set(d, f.format, r.reduction_signed ? q::kRelease0ReductionFormat_Signed32 : q::kRelease0ReductionFormat_Unsigned32);
    }
  }
  ok &= nvk_qmd_set(d, q::kShaderLocalMemoryLowSize, l.local_low_bytes);
  ok &= nvk_qmd_set(d, q::kBarrierCount, l.barriers);
  ok &= nvk_qmd_set(d, q::kShaderLocalMemoryHighSize, l.local_high_bytes);
  ok &= nvk_qmd_set(d, q::kRegisterCount, l.registers);
  ok &= nvk_qmd_set(d, q::kShaderLocalMemoryCrsSize, kNvKeplerQmdCrsBytes);
  ok &= nvk_qmd_set(d, q::kSassVersion, kNvKeplerQmdSassVersion);
  if (!ok) [[unlikely]] return S::BadArgument;   // a value wider than its field: the checks above rule it out
  *out = d;
  return S::Ok;
}

NvKeplerStatus nvk_compute_launch(mf::NvMemFifoPushWriter& push, uint32_t subchannel, uint64_t qmd_va, bool serialize) {
  if (subchannel > 3 || (qmd_va & (kNvKeplerQmdAlignment - 1)) != 0 || !range_ok(qmd_va, kNvKeplerQmdBytes)) [[unlikely]] {
    return S::BadArgument;
  }
  const uint64_t start = push.size();
  bool ok = push.method(subchannel, m::kSendPcasA, static_cast<uint32_t>(qmd_va >> 8));
  ok = ok && push.method(subchannel, m::kSendSignalingPcasB,
                         m::kSendSignalingPcasB_Invalidate.place(1) | m::kSendSignalingPcasB_Schedule.place(1));
  if (serialize) ok = ok && push.method(subchannel, m::kWaitForIdle, 0);
  if (!ok) [[unlikely]] {
    (void)push.rewind(start);
    return S::OutOfMemory;
  }
  return S::Ok;
}

NvKeplerStatus nvk_compute_indirect_patch(mf::NvMemFifoPushWriter& push, uint32_t ce_subchannel, uint64_t indirect_va, uint64_t qmd_va,
                                          const NvKeplerCeSemaphore& done) {
  if ((indirect_va & 3) != 0 || !range_ok(indirect_va, 12) || (qmd_va & (kNvKeplerQmdAlignment - 1)) != 0 ||
      !range_ok(qmd_va, kNvKeplerQmdBytes)) [[unlikely]] {
    return S::BadArgument;
  }
  NvKeplerCeCopy xy;
  xy.src.address = indirect_va;
  xy.dst.address = qmd_va + kNvKeplerQmdGridOffset;
  xy.line_bytes = 8;
  NvKeplerCeCopy z;
  z.src.address = indirect_va + 8;
  z.dst.address = qmd_va + kNvKeplerQmdGridDepthOffset;
  z.line_bytes = 4;
  z.semaphore = done;
  uint32_t check = 0;
  const S checked = nvk_ce_launch_value(z, &check);   // the semaphore is the only part a caller can get wrong
  if (checked != S::Ok) [[unlikely]] return checked;
  const uint64_t start = push.size();
  S s = nvk_ce_copy(push, ce_subchannel, xy);
  if (s == S::Ok) s = nvk_ce_copy(push, ce_subchannel, z);
  if (s != S::Ok) [[unlikely]] {
    (void)push.rewind(start);
    return s;
  }
  return S::Ok;
}

}  // namespace hardware::nv_kepler
