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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8VideoStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"

namespace hardware::intel_gen8 {

namespace {

using R = Gen8VideoStatusRegister;

// 13.5, offsets from VCS0's 0x12000.
constexpr uint16_t kOffsets[kGen8VideoStatusRegisterCount] = {
    0x800, 0x850, 0x868, 0x8a0, 0x8a4, 0x8b4, 0x8b8, 0x8bc, 0x8d0,
    0x900, 0x904, 0x908, 0x910, 0x914, 0x918, 0x91c, 0x920, 0x924, 0x928,
};
static_assert(kOffsets[static_cast<uint32_t>(R::Vp8RateControl6)] == 0x928, "13.5: VP8 rate control runs 0x12910 to 0x12928");

constexpr R kDecode[] = {R::MfdErrorStatus, R::MfxFrameCrc, R::MfxMbCount};
constexpr R kAvcEncode[] = {R::MfcBitstreamBytecountFrame, R::MfcBitstreamSeBitcountFrame, R::MfcImageStatusMask,
                            R::MfcImageStatusControl,      R::MfcQpStatusCount,            R::MfcBitstreamBytecountSlice};
constexpr R kVp8Encode[] = {R::Vp8BitstreamCount0, R::Vp8BitstreamCount1, R::Vp8BitstreamStatus, R::Vp8RateControl0,
                            R::Vp8RateControl1,    R::Vp8RateControl2,    R::Vp8RateControl3,    R::Vp8RateControl4,
                            R::Vp8RateControl5,    R::Vp8RateControl6};

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kSrmDwords = 4;
constexpr uint32_t kGprCount = 16;

bool is_video(Gen8Engine engine) { return engine == Gen8Engine::Vcs0 || engine == Gen8Engine::Vcs1; }

}  // namespace

uint32_t gen8_video_status_offset(Gen8VideoStatusRegister reg) {
  const uint32_t index = static_cast<uint32_t>(reg);
  return index < kGen8VideoStatusRegisterCount ? kOffsets[index] : 0;
}

ArrayView<const Gen8VideoStatusRegister> gen8_video_status_set(Gen8VideoStatusSet set) {
  switch (set) {
    case Gen8VideoStatusSet::Decode: return ArrayView<const R>(kDecode);
    case Gen8VideoStatusSet::AvcEncode: return ArrayView<const R>(kAvcEncode);
    case Gen8VideoStatusSet::Vp8Encode: return ArrayView<const R>(kVp8Encode);
  }
  return {};
}

MemStatus emit_video_status(intel_mem::IntelMemCommandWriter& w, Gen8Engine engine, Gen8VideoStatusSet set, uint64_t address,
                            bool ggtt) {
  if (!is_video(engine)) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<const R> registers = gen8_video_status_set(set);
  if (registers.empty() || (address & 3u) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (address > kAddressLimit - registers.size() * 4) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(registers.size() * kSrmDwords)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint32_t base = gen8_engine_info(engine).base;
  const uint32_t header = hw::kMiStoreRegisterMem | (ggtt ? hw::kMiGgtt : 0u);
  uint64_t at = address;
  for (const R reg : registers) {
    const uint32_t dwords[kSrmDwords] = {header, base + gen8_video_status_offset(reg), static_cast<uint32_t>(at),
                                         static_cast<uint32_t>(at >> 32)};
    if (!w.emit(ArrayView<const uint32_t>(dwords))) [[unlikely]] return MemStatus::NoSpace;
    at += 4;
  }
  return MemStatus::Ok;
}

bool Gen8VideoStatusBlock::parse(Gen8VideoStatusSet set, ArrayView<const uint32_t> stored) {
  const ArrayView<const R> registers = gen8_video_status_set(set);
  if (registers.empty() || stored.size() < registers.size()) [[unlikely]] return false;
  present_ = 0;
  uint32_t slot = 0;
  for (const R reg : registers) {
    const uint32_t index = static_cast<uint32_t>(reg);
    values_[index] = stored[slot++];
    present_ |= 1u << index;
  }
  return true;
}

bool Gen8VideoStatusBlock::value(Gen8VideoStatusRegister reg, uint32_t* out) const {
  const uint32_t index = static_cast<uint32_t>(reg);
  if (out == nullptr || index >= kGen8VideoStatusRegisterCount || (present_ & (1u << index)) == 0) return false;
  *out = values_[index];
  return true;
}

uint32_t gen8_cs_gpr(Gen8Engine engine, uint32_t n) {
  if ((!is_video(engine) && engine != Gen8Engine::Vecs) || n >= kGprCount) [[unlikely]] return 0;
  return gen8_engine_info(engine).base + 0x600 + 8 * n;
}

}  // namespace hardware::intel_gen8
