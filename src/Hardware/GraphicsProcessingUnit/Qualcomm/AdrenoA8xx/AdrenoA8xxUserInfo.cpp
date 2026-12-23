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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxUserInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

namespace hardware::adreno_a8xx {

namespace g = reg::gpu;
using adreno_cs::uapi::Err;

namespace {

constexpr uint32_t kKib = 1024, kMib = 1024 * 1024;

constexpr FamilyProperties kFamilies[] = {
    // GEN1: 96 vec4, CCU sysmem 128 KiB FULL / 256 KiB FULL, GMEM 16 KiB EIGHTH / 256 KiB FULL, FS texture prefetch, QCTDD10982019.
    {96, {128, CcuFraction::Full}, {256, CcuFraction::Full}, {16, CcuFraction::Eighth}, {256, CcuFraction::Full}, true, true},
    // GEN2: 128 vec4, CCU sysmem 128 KiB FULL / 192 KiB THREE_QUARTER, GMEM as GEN1, no FS texture prefetch, no QCTDD10982019.
    {128, {128, CcuFraction::Full}, {192, CcuFraction::ThreeQuarter}, {16, CcuFraction::Eighth}, {256, CcuFraction::Full}, false, false},
};

// Section 11, "Per-device values from Mesa", in the table's order.
constexpr UserDevice kDevices[] = {
    {"A810/A812", {0x44010000, 0x44010200, 0}, MesaFamily::Gen1, 576 * kKib, 1, 1, 32, 16, 16384, VpcClass::Small, false, false, 0, 0, false,
     false},
    {"A825", {0x44030000, 0, 0}, MesaFamily::Gen1, 2432 * kKib, 4, 2, 64, 32, 16384, VpcClass::Medium, true, true, 0, 0, false, false},
    {"A829", {0x44030a20, 0, 0}, MesaFamily::Gen2, 2432 * kKib, 4, 2, 64, 32, 16384, VpcClass::Medium, true, false, 32, 16, true, false},
    {"A830/A831", {0x44050000, 0x44050001, 0x44050100}, MesaFamily::Gen1, 12 * kMib, 6, 3, 96, 32, 16416, VpcClass::Large, true, true, 0, 0, false,
     true},
    {"A840 (3 slices)", {0x44050a31, 0, 0}, MesaFamily::Gen2, 18 * kMib, 6, 3, 96, 32, 16416, VpcClass::Large, true, false, 32, 16, true, false},
    {"A840 (2 slices)", {0x44050a21, 0, 0}, MesaFamily::Gen2, 12 * kMib, 4, 2, 64, 32, 16384, VpcClass::Large, true, false, 32, 16, true, false},
    {"X2-85", {0x44070031, 0x44060030, 0}, MesaFamily::Gen2, 15 * kMib + 768 * kKib, 6, 3, 96, 32, 16416, VpcClass::Large, true, false, 0, 0,
     false, false},
    {"X2-45", {0x44060020, 0, 0}, MesaFamily::Gen2, 10 * kMib + 512 * kKib, 4, 2, 64, 32, 16384, VpcClass::Large, true, false, 0, 0, false, false},
    {"X2-90", {0x44070041, 0, 0}, MesaFamily::Gen2, 21 * kMib, 8, 4, 64, 64, 16384, VpcClass::Large, true, false, 0, 0, false, false},
};

// Section 11 VPC cache sizes (KiB), indexed by VpcClass.
constexpr VpcCacheSizes kVpc[] = {
    {32, 12, 20, 16, 12, 20},    // small
    {128, 48, 24, 48, 24, 24},   // medium
    {128, 64, 32, 48, 24, 32},   // large
};

constexpr RegisterValue kPreamble[] = {
    {g::kGrasBinFoveatXyFdmOffset.at(0), 0}, {g::kGrasBinFoveatXyFdmOffset.at(1), 0}, {g::kGrasBinFoveatXyFdmOffset.at(2), 0},
    {g::kGrasBinFoveatXyFdmOffset.at(3), 0}, {g::kGrasBinFoveatXyFdmOffset.at(4), 0}, {g::kGrasBinFoveatXyFdmOffset.at(5), 0},
    {g::kRbUnknown8818, 0}, {g::kRbUnknown8819, 0}, {g::kRbUnknown881a, 0}, {g::kRbUnknown881b, 0}, {g::kRbUnknown881c, 0},
    {g::kRbUnknown881d, 0}, {g::kRbUnknown881e, 0},
    {g::kRbLrzCntl2, 0}, {g::kRbResolveCntl5, 1}, {g::kSpUnknownAb01, 0}, {g::kSpHlsqModeCntl, 0}, {g::kSpUnknownAb23, 0},
    {g::kTpl1PsRotationCntl, 4}, {g::kTpl1PsSwizzleCntl, 0}, {g::kPcUnknown980b, 0x00800280}, {g::kPcModeCntl, 0x3f00},
};

constexpr uint32_t kKernelOwned[] = {g::kSpUpdateCntl, g::kSpNcModeCntl2, g::kVpcLbModeCntl, g::kPcContextSwitchGfxPreemptionMode};

// Section 11 LRZ block sizes: [slices - 1][log2 samples].
constexpr LrzBlock kLrzBlocks[4][4] = {
    {{64, 128}, {64, 64}, {32, 64}, {32, 32}},
    {{128, 128}, {128, 64}, {64, 64}, {64, 32}},
    {{192, 128}, {192, 64}, {96, 64}, {96, 32}},
    {{128, 256}, {128, 128}, {64, 128}, {64, 64}},
};

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }

}  // namespace

const FamilyProperties& family_properties(MesaFamily family) { return kFamilies[family == MesaFamily::Gen2 ? 1 : 0]; }

ArrayView<const UserDevice> user_devices() { return ArrayView<const UserDevice>(kDevices, sizeof(kDevices) / sizeof(kDevices[0])); }

const UserDevice* user_device(uint32_t chip_id) {
  for (const UserDevice& device : kDevices) {
    for (uint32_t id : device.chip_ids) {
      if (id != 0 && id == chip_id) return &device;
    }
  }
  return nullptr;
}

VpcCacheSizes vpc_cache_sizes(VpcClass vpc) {
  const uint32_t index = static_cast<uint32_t>(vpc);
  return kVpc[index < 3 ? index : 2];
}

ArrayView<const RegisterValue> stream_preamble() {
  return ArrayView<const RegisterValue>(kPreamble, sizeof(kPreamble) / sizeof(kPreamble[0]));
}

bool kernel_owned(uint32_t reg) {
  bool owned = false;
  for (uint32_t r : kKernelOwned) owned |= r == reg;
  return owned;
}

Optional<uint64_t> private_memory_bytes(MesaFamily family, uint32_t per_fiber_need, bool per_wave, uint32_t sp_count) {
  if (per_fiber_need == 0 || sp_count == 0) [[unlikely]] return {};
  const uint64_t aligned = align_up(per_fiber_need, 512);
  // Next power of two: 1 << (64 - clz(x - 1)) for x > 1; `aligned` is at least 512.
  const uint64_t per_fiber = uint64_t{1} << (64 - __builtin_clzll(aligned - 1));
  uint64_t per_sp = 0;
  if (__builtin_mul_overflow(per_fiber, uint64_t{kCommon.fibers_per_sp}, &per_sp)) [[unlikely]] return {};
  per_sp = align_up(per_sp, 4096);
  if (per_wave && family_properties(family).double_private_memory) {
    if (__builtin_mul_overflow(per_sp, uint64_t{2}, &per_sp)) [[unlikely]] return {};
  }
  uint64_t total = 0;
  if (__builtin_mul_overflow(per_sp, uint64_t{sp_count}, &total)) [[unlikely]] return {};
  return total;
}

Optional<LrzBlock> lrz_block(uint32_t slices, uint32_t samples) {
  if (slices == 0 || slices > 4) [[unlikely]] return {};
  uint32_t index;
  switch (samples) {
    case 1: index = 0; break;
    case 2: index = 1; break;
    case 4: index = 2; break;
    case 8: index = 3; break;
    default: return {};
  }
  return kLrzBlocks[slices - 1][index];
}

Optional<LrzLayout> lrz_layout(uint32_t slices, uint32_t samples, uint32_t width, uint32_t height, uint32_t layers) {
  const Optional<LrzBlock> block = lrz_block(slices, samples);
  if (!block.has_value() || width == 0 || height == 0 || layers == 0) [[unlikely]] return {};
  LrzLayout out;
  out.block = block.value();
  out.blocks_w = static_cast<uint32_t>((uint64_t{width} + out.block.width - 1) / out.block.width);
  out.blocks_h = static_cast<uint32_t>((uint64_t{height} + out.block.height - 1) / out.block.height);
  // Widths and heights are 32-bit and blocks at least 32 pixels: the products below stay inside 64 bits (at most 2^62) except for the layer
  // count, which is checked.
  out.pitch = align_up(uint64_t{out.blocks_w} * 8, 32);
  out.slice_pitch = uint64_t{out.blocks_h} * 16 * out.pitch * 2;
  out.layer_size = out.slice_pitch * slices;
  if (__builtin_mul_overflow(out.layer_size, uint64_t{layers}, &out.data_bytes)) [[unlikely]] return {};
  out.fc_slice_pitch = align_up(out.slice_pitch * 2 / 256, 256) / 8;
  out.fc_layer_pitch = align_up(out.fc_slice_pitch * slices, 64);
  out.fast_clear_offset = out.data_bytes;
  out.metadata_offset = out.fast_clear_offset + kLrzFc1Bytes + kLrzFc2Bytes;
  if (__builtin_add_overflow(out.data_bytes, uint64_t{kLrzFastClearBufferBytes}, &out.total_bytes)) [[unlikely]] return {};
  // Slice i's bits occupy [i * fc_slice_pitch, (i + 1) * fc_slice_pitch) of the flag RAM.
  uint32_t fit = 0;
  for (uint32_t i = 0; i < slices; ++i) fit += (uint64_t{i} + 1) * out.fc_slice_pitch <= kLrzFlagRamBytes;
  out.fast_clear_slices = fit;
  out.lrz_height = uint64_t{slices} * out.blocks_h * 16;
  uint64_t rows = 0;
  out.usable = !__builtin_mul_overflow(out.lrz_height, uint64_t{layers}, &rows) && rows <= kLrzMaxClearRows;
  return out;
}

uint32_t ubwc_swizzle_param(const UbwcPlatform& ubwc, bool level1) {
  return (level1 ? 1u : 0u) | (ubwc.level2_swizzle ? 2u : 0u) | (ubwc.level3_swizzle ? 4u : 0u);
}

uint32_t macrotile_param(const UbwcPlatform& ubwc) { return (ubwc.major > 3 || (ubwc.major == 3 && ubwc.minor >= 1)) ? 1u : 0u; }

adreno_cs::uapi::DeviceInfo param_device_info(const ParamInputs& in) {
  adreno_cs::uapi::DeviceInfo info;
  info.gpu_id = 0;   // A8xx parts are identified by chip id only: the speed bin goes in bits 63:32 of CHIP_ID
  if (in.chip != nullptr) {
    info.chip_id = chip_id_with_slices(*in.chip, in.device_chip_id, in.slice_mask);
    info.gmem_bytes = gmem_bytes(*in.chip, in.slice_mask);
  }
  info.speed_bin = in.speed_bin;
  info.max_freq_hz = in.max_freq_hz;
  info.gmem_base = kGmemBase;
  info.rings = in.rings;
  if (in.ubwc != nullptr) {
    info.highest_bank_bit = in.ubwc->highest_bank_bit;
    info.ubwc_swizzle = ubwc_swizzle_param(*in.ubwc, in.level1_swizzle);
    info.macrotile_mode = macrotile_param(*in.ubwc);
  }
  info.uche_trap_base = kUcheTrapBase;
  info.raytracing = in.raytracing;
  info.has_prr = in.has_prr;
  // Section 17: AQE needs the firmware and preemption (more than one ring).
  info.aqe = in.aqe_loaded && in.rings > 1;
  return info;
}

Err get_param(const adreno_cs::uapi::ParamArgs& args, const ParamInputs& in, const adreno_cs::uapi::FileState& file, adreno_cs::uapi::IParamSource& source,
              uint64_t* value) {
  if (in.chip == nullptr) [[unlikely]] return Err::Inval;
  const adreno_cs::uapi::Param param = static_cast<adreno_cs::uapi::Param>(args.param);
  const bool ubwc_param = param == adreno_cs::uapi::Param::HighestBankBit || param == adreno_cs::uapi::Param::UbwcSwizzle ||
                          param == adreno_cs::uapi::Param::MacrotileMode;
  if (args.pipe == adreno_cs::uapi::kPipe3d0 && ubwc_param && in.ubwc == nullptr) [[unlikely]] return Err::NoEnt;
  return adreno_cs::uapi::get_param(args, param_device_info(in), file, source, value);
}

}  // namespace hardware::adreno_a8xx
