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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClasses.hpp"

namespace hardware::nv_fermi {

namespace {

namespace cp = cls::fermi_compute_a;
namespace cpb = cls::fermi_compute_b;

constexpr uint64_t k40Bits = uint64_t{1} << 40;
constexpr uint32_t kMaxRegisters = 63;
constexpr uint32_t kMethodsPerBuffer = 4;      // selector A, B, C, bind
constexpr uint32_t kMethodsProgram = 8;        // start, local low/high/crs, shared, threads, barriers, registers
constexpr uint32_t kMethodsHandshake = 3;      // grid param, launch id, invalidate
constexpr uint32_t kMethodsDimensions = 4;     // block A/B, raster A/B
constexpr uint32_t kMethodsLaunch = 5;         // begin, launch size, launch, end, wait ref count

bool buffer_valid(const NvFermiConstantBinding& b) {
  return b.slot < kNvfComputeConstantSlots && b.bytes != 0 && b.bytes <= kNvfComputeConstantMax && (b.bytes & 0xf) == 0 &&
         (b.address & (kNvfConstantBufferAlign - 1)) == 0 && b.address < k40Bits && b.bytes <= k40Bits - b.address;
}

bool valid(const NvFermiComputeLaunch& l) {
  const bool compute_b = l.class_compute == cpb::kClass;
  if (l.class_compute != cp::kClass && !compute_b) return false;
  if ((l.program_offset & (kNvfProgramAlign - 1)) != 0) return false;
  if ((l.local_bytes & 0xf) != 0 || l.local_bytes > kNvfComputeLocalMax || l.crs_bytes > kNvfComputeCrsMax) return false;
  if (l.shared_bytes > kNvfComputeSharedMax) return false;
  if (l.registers == 0 || l.registers > kMaxRegisters || l.barriers > 0xff) return false;
  uint32_t threads = 1;
  for (uint32_t d : l.block) {
    if (d == 0 || d > 0xffff) return false;
    threads *= d;   // (each factor below 2^16: the product of the first two fits, checked before the third)
    if (threads > 0xffff) return false;
  }
  const uint32_t width_max = compute_b ? 0xffffffffu : 0xffffu;
  if (l.grid[0] == 0 || l.grid[0] > width_max || l.grid[1] == 0 || l.grid[1] > 0xffff || l.grid[2] == 0 || l.grid[2] > 0xffff) return false;
  uint32_t slots = 0;   // bit per slot already bound
  for (const NvFermiConstantBinding& b : l.buffers) {
    if (!buffer_valid(b) || (slots & (1u << b.slot)) != 0) return false;
    slots |= 1u << b.slot;
  }
  if (!l.params.empty()) {
    if (!buffer_valid(l.params_buffer) || (slots & (1u << l.params_buffer.slot)) != 0) return false;
    if (l.params.size() > l.params_buffer.bytes / 4) return false;
  }
  return true;
}

class Writer {
 public:
  explicit Writer(ArrayView<NvFermiPushMethod> out) : out_(out) {}
  void put(uint32_t method, uint32_t value) {
    if (n_ < out_.size()) out_[n_] = NvFermiPushMethod{method, value, kNvfSubcCompute};
    ++n_;
  }
  uint32_t count() const { return n_; }

 private:
  ArrayView<NvFermiPushMethod> out_;
  uint32_t n_ = 0;
};

void select(Writer& w, const NvFermiConstantBinding& b) {
  w.put(cp::kSetConstantBufferSelectorA, cp::kSetConstantBufferSelectorA_Size.place(b.bytes));
  w.put(cp::kSetConstantBufferSelectorB, cp::kSetConstantBufferSelectorB_AddressUpper.place(static_cast<uint32_t>(b.address >> 32)));
  w.put(cp::kSetConstantBufferSelectorC, cp::kSetConstantBufferSelectorC_AddressLower.place(static_cast<uint32_t>(b.address)));
}

void bind(Writer& w, const NvFermiConstantBinding& b) {
  w.put(cp::kBindConstantBuffer,
        cp::kBindConstantBuffer_Valid.place(cp::kBindConstantBuffer_Valid_TRUE) | cp::kBindConstantBuffer_ShaderSlot.place(b.slot));
}

void emit(const NvFermiComputeLaunch& l, Writer& w) {
  // 1.
  for (const NvFermiConstantBinding& b : l.buffers) {
    select(w, b);
    bind(w, b);
  }
  // 2.
  if (!l.params.empty()) {
    select(w, l.params_buffer);
    w.put(cp::kLoadConstantBufferOffset, cp::kLoadConstantBufferOffset_V.place(0));
    for (uint32_t word : l.params) w.put(cp::kLoadConstantBuffer, word);
    bind(w, l.params_buffer);
  }
  // 3.
  w.put(cp::kSetCtaProgramStart, cp::kSetCtaProgramStart_Offset.place(l.program_offset));
  w.put(cp::kSetShaderLocalMemoryLowSize, cp::kSetShaderLocalMemoryLowSize_V.place(l.local_bytes));
  w.put(cp::kSetShaderLocalMemoryHighSize, cp::kSetShaderLocalMemoryHighSize_V.place(0));
  w.put(cp::kSetShaderLocalMemoryCrsSize, cp::kSetShaderLocalMemoryCrsSize_V.place(l.crs_bytes));
  const uint32_t shared = (l.shared_bytes + kNvfComputeSharedAlign - 1) & ~(kNvfComputeSharedAlign - 1);
  w.put(cp::kSetShaderSharedMemorySize, cp::kSetShaderSharedMemorySize_V.place(shared));
  w.put(cp::kSetCtaThreadCount, cp::kSetCtaThreadCount_V.place(l.block[0] * l.block[1] * l.block[2]));
  w.put(cp::kSetCtaBarrierCount, cp::kSetCtaBarrierCount_V.place(l.barriers));
  w.put(cp::kSetCtaRegisterCount, cp::kSetCtaRegisterCount_V.place(l.registers));
  // 4.
  w.put(cp::kSetGridParam, cp::kSetGridParam_V.place(1));
  w.put(cp::kSetLaunchId, cp::kSetLaunchId_RefCnt.place(0));
  w.put(cp::kInvalidateShaderCachesNoWfi, cp::kInvalidateShaderCachesNoWfi_GlobalData.place(cp::kInvalidateShaderCachesNoWfi_GlobalData_TRUE) |
                                              cp::kInvalidateShaderCachesNoWfi_Uniform.place(cp::kInvalidateShaderCachesNoWfi_Uniform_TRUE));
  // 5.
  w.put(cp::kSetCtaThreadDimensionA, cp::kSetCtaThreadDimensionA_D0.place(l.block[0]) | cp::kSetCtaThreadDimensionA_D1.place(l.block[1]));
  w.put(cp::kSetCtaThreadDimensionB, cp::kSetCtaThreadDimensionB_D2.place(l.block[2]));
  w.put(cp::kSetCtaRasterSizeA, cp::kSetCtaRasterSizeA_Width.place(l.grid[0] & 0xffff) | cp::kSetCtaRasterSizeA_Height.place(l.grid[1]));
  const uint32_t raster_b = l.class_compute == cpb::kClass
                                ? cpb::kSetCtaRasterSizeB_Depth.place(l.grid[2]) | cpb::kSetCtaRasterSizeB_WidthUpper.place(l.grid[0] >> 16)
                                : cp::kSetCtaRasterSizeB_Depth.place(l.grid[2]);
  w.put(cp::kSetCtaRasterSizeB, raster_b);
  // 6.
  w.put(cp::kBeginGrid, cp::kBeginGrid_V.place(0));
  w.put(cp::kSetLaunchSize, cp::kSetLaunchSize_V.place(0));
  w.put(cp::kLaunch, kNvfComputeLaunch);
  w.put(cp::kEndGrid, cp::kEndGrid_V.place(0));
  w.put(cp::kWaitRefCount, cp::kWaitRefCount_FlushSysMem.place(cp::kWaitRefCount_FlushSysMem_TRUE));
}

}  // namespace

uint32_t nvf_compute_launch_count(const NvFermiComputeLaunch& launch) {
  if (!valid(launch)) [[unlikely]] return 0;
  uint32_t n = static_cast<uint32_t>(launch.buffers.size()) * kMethodsPerBuffer + kMethodsProgram + kMethodsHandshake +
               kMethodsDimensions + kMethodsLaunch;
  if (!launch.params.empty()) n += kMethodsPerBuffer + 1 + static_cast<uint32_t>(launch.params.size());   // + the offset
  return n;
}

NvFermiStatus nvf_compute_launch_methods(const NvFermiComputeLaunch& launch, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  *count = 0;
  const uint32_t needed = nvf_compute_launch_count(launch);
  if (needed == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  if (out.size() < needed) [[unlikely]] return NvFermiStatus::NoSpace;
  Writer w(out);
  emit(launch, w);
  *count = w.count();
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
