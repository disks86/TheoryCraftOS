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

// Spilled render targets: their descriptor pair and the image accesses that replace the tilebuffer (Agx.md 11.3, 11.4, 11.9).
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxSpilledTarget.hpp"

namespace hardware::agx {
namespace {

// Registers of the emitter (32-bit units).
constexpr uint32_t kX = 64, kY = 65, kSampleIndex = 66;   // r64..r66: the load coordinates (x, y, sample)
constexpr uint32_t kAddress = 68;                          // r68:r69, 64-bit
constexpr uint32_t kOffset = 70;                           // r70:r71, 64-bit (the high word 0)
constexpr uint32_t kWords = 72;                            // r72, r73: the texture descriptor's first 8 bytes
constexpr uint32_t kSoftware = 74;                         // r74, r75: the PBE's software words (bytes 16..23)
constexpr uint32_t kWidthM1 = 76, kHeightM1 = 77;
constexpr uint32_t kTemp = 78, kTemp2 = 79;
constexpr uint32_t kPixelBase = 80;                        // the pixel's first sample index (multisampled)
constexpr uint32_t kIndex = 81;
constexpr uint32_t kStoreX = 82, kStoreY = 83;             // r82, r83: imgw coordinates of a buffer-image write
constexpr uint32_t kHandle = 84;                           // the descriptor's byte offset in the heap
constexpr uint32_t kTileWidthLog2 = 85, kTileHeightLog2 = 86, kAlignedWidth = 87, kMaskX = 88, kMaskY = 89;
static_assert(kMaskY == kAgxSpillLastRegister && kX == kAgxSpillFirstRegister && kAgxSpillCoverage == 67, "the register block");

constexpr uint32_t kBufferWidthLog2 = 14;
static_assert((1u << kBufferWidthLog2) == kAgxBufferTextureWidth, "the buffer image width");

AgxOperand r32(uint32_t reg) { return AgxOperand::reg(reg * 2, 32); }
AgxOperand r16(uint32_t reg) { return AgxOperand::reg(reg * 2, 16); }
AgxOperand r64(uint32_t reg) { return AgxOperand::reg(reg * 2, 64); }
AgxOperand heap() { return AgxOperand::uniform(kAgxSpillHeapUniform, 64); }

cs::Channel pbe_swizzle(const AgxFormatInfo& format, uint32_t position) {
  for (uint32_t c = 0; c < 4; ++c)
    if (format.swizzle[c] == position) return static_cast<cs::Channel>(c);
  return cs::Channel::kR;
}

uint32_t log2_of(uint32_t power_of_two) { return 31u - static_cast<uint32_t>(__builtin_clz(power_of_two)); }

}  // namespace

Status agx_spilled_target_descriptors(const AgxImageDesc& desc, const AgxImagePlan& plan, uint64_t address, const AgxView& view, ByteView out) {
  if (out.size() < kAgxSpillEntryBytes || !view.format || desc.kind != AgxImageKind::D2 || view.level_count != 1 ||
      view.layer_count != 1 || view.sparse || plan.compressed || desc.compressed || (desc.samples != 1 && desc.samples != 2 && desc.samples != 4))
      [[unlikely]]
    return Status::Invalid;
  const cs::TextureDimension want = desc.samples > 1 ? cs::TextureDimension::k2DMultisampled : cs::TextureDimension::k2D;
  if (view.dimension != want) [[unlikely]] return Status::Invalid;
  Status s = agx_texture_descriptor(desc, plan, address, view, out.subview(0, kAgxDescriptorBytes));
  if (s != Status::Ok) [[unlikely]] return s;
  ByteView pbe_out = out.subview(kAgxDescriptorBytes, kAgxDescriptorBytes);
  if (desc.samples == 1) return agx_pbe_descriptor(desc, plan, address, view, pbe_out);

  // Multisampled: the level as a linear image of samples, 16384 wide, with the software words of the sample layout.
  const AgxFormatInfo& format = *view.format;
  const AgxChannelGeometry* geometry = agx_channel_geometry(format.channels);
  if (!geometry || geometry->compressed || format.render_format == kAgxNoRenderFormat || plan.layout == AgxLayout::Linear ||
      view.first_level >= plan.levels || view.first_layer >= plan.layer_count || plan.element_bytes != geometry->bytes * desc.samples)
      [[unlikely]]
    return Status::Invalid;
  const AgxLevelPlan& level = plan.level[view.first_level];
  const uint64_t base = address + static_cast<uint64_t>(view.first_layer) * plan.layer_stride + level.offset;
  const uint64_t sample_count = level.bytes / geometry->bytes;
  const uint64_t rows = (sample_count + kAgxBufferTextureWidth - 1) / kAgxBufferTextureWidth;
  const uint64_t aligned_width = static_cast<uint64_t>(level.tiles_per_row) * level.tile_width;
  const bool powers = level.tile_width != 0 && level.tile_height != 0 && (level.tile_width & (level.tile_width - 1)) == 0 &&
                      (level.tile_height & (level.tile_height - 1)) == 0;
  if ((base & 15) != 0 || base >= (1ull << 40) || rows == 0 || rows > kAgxImageMaxDimension || !powers || aligned_width >= (1u << 15) ||
      level.tile_width > (1u << 15) || level.tile_height > (1u << 15) || (plan.layer_stride & 127) != 0 || (plan.layer_stride >> 7) >= (1u << 27))
      [[unlikely]]
    return Status::Invalid;
  cs::PBE p;
  p.dimension = cs::TextureDimension::k2D;
  p.layout = cs::Layout::kLinear;
  p.channels = static_cast<cs::Channels>(format.channels);
  p.type = static_cast<cs::TextureType>(format.type);
  p.swizzle_r = pbe_swizzle(format, 0);
  p.swizzle_g = pbe_swizzle(format, 1);
  p.swizzle_b = pbe_swizzle(format, 2);
  p.swizzle_a = pbe_swizzle(format, 3);
  p.width = kAgxBufferTextureWidth;
  p.height = rows;
  p.buffer = base;
  p.srgb = format.srgb;
  p.stride.set(static_cast<uint64_t>(kAgxBufferTextureWidth) * geometry->bytes - 4);
  p.aligned_width_msaa_sw.set(aligned_width);
  p.sample_count_log2_sw.set(desc.samples == 4 ? 2 : 1);
  p.tile_width_sw.set(level.tile_width);
  p.tile_height_sw.set(level.tile_height);
  p.layer_stride_sw.set(plan.layer_stride);
  if (!cs::pack(p, pbe_out)) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

template <uint64_t N>
void AgxSpillEmitter::emit(AgxOp op, const AgxOperand (&operands)[N]) {
  (void)w_.emit(op, ArrayView<const AgxOperand>(operands));
}
template <uint64_t N, uint64_t M>
void AgxSpillEmitter::emit(AgxOp op, const AgxOperand (&operands)[N], const AgxFieldValue (&fields)[M]) {
  (void)w_.emit(op, ArrayView<const AgxOperand>(operands), ArrayView<const AgxFieldValue>(fields));
}
template <uint64_t M>
void AgxSpillEmitter::fields_only(AgxOp op, const AgxFieldValue (&fields)[M]) {
  (void)w_.emit(op, ArrayView<const AgxOperand>(), ArrayView<const AgxFieldValue>(fields));
}
void AgxSpillEmitter::ldimm(uint32_t reg, uint32_t value) { emit(AgxOp::Ldimm32, {r32(reg)}, {{AgxField::Imm, value}}); }

void AgxSpillEmitter::begin() {
  emit(AgxOp::Ldimm16, {AgxOperand::reg(0, 16)}, {{AgxField::Imm, 0}});   // r0l: every thread active, no level open
  ldimm(kX, 0);
  ldimm(kY, 0);
  ldimm(kAgxSpillCoverage, 0);
  emit(AgxOp::Mfsr, {r16(kX)}, {{AgxField::Sr, static_cast<uint32_t>(AgxSr::ThreadInGridX)}});
  emit(AgxOp::Mfsr, {r16(kY)}, {{AgxField::Sr, static_cast<uint32_t>(AgxSr::ThreadInGridY)}});
}

// r68:r69 = u0 + offset.
void AgxSpillEmitter::descriptor_address(uint32_t offset) {
  emit(AgxOp::Mov, {r32(kAddress), AgxOperand::uniform(kAgxSpillHeapUniform, 32)});
  emit(AgxOp::Mov, {r32(kAddress + 1), AgxOperand::uniform(kAgxSpillHeapUniform + 2, 32)});
  ldimm(kOffset, offset);
  ldimm(kOffset + 1, 0);
  emit(AgxOp::Iadd, {r64(kAddress), r64(kAddress), r64(kOffset)});
}

// r(dest), r(dest + 1) = the two 32-bit words at r68:r69, then a wait.
void AgxSpillEmitter::load_words(uint32_t dest) {
  AgxOperand d = r32(dest);
  d.count = 2;
  d.mask = 0x3;
  const AgxFieldValue fields[] = {{AgxField::Format, static_cast<uint32_t>(AgxFormat::I32)},
                                  {AgxField::Mask, 0x3},
                                  {AgxField::Shift, 0},
                                  {AgxField::Coherency, static_cast<uint32_t>(AgxCoherent::Incoherent)},
                                  {AgxField::Waitgroup, static_cast<uint32_t>(AgxGroup::A)}};
  emit(AgxOp::Load, {d, r64(kAddress), AgxOperand::imm(0)}, fields);
  fields_only(AgxOp::Wait, {{AgxField::Group, static_cast<uint32_t>(AgxGroup::A)}});
}

void AgxSpillEmitter::begin_target(uint32_t target) {
  // The size: Width - 1 = bits 28..41, Height - 1 = bits 42..55 of the texture descriptor.
  descriptor_address(agx_spill_texture_offset(target));
  load_words(kWords);
  emit(AgxOp::Shr, {r32(kWidthM1), r32(kWords), AgxOperand::imm(28)});
  ldimm(kTemp, 0x3FF);
  emit(AgxOp::And, {r32(kTemp), r32(kWords + 1), r32(kTemp)});
  emit(AgxOp::Shl, {r32(kTemp), r32(kTemp), AgxOperand::imm(4)});
  emit(AgxOp::Or, {r32(kWidthM1), r32(kWidthM1), r32(kTemp)});
  emit(AgxOp::Shr, {r32(kHeightM1), r32(kWords + 1), AgxOperand::imm(10)});
  ldimm(kTemp, 0x3FFF);
  emit(AgxOp::And, {r32(kHeightM1), r32(kHeightM1), r32(kTemp)});
  // Outside: x > width - 1 or y > height - 1.
  const AgxFieldValue ugt[] = {{AgxField::Condition, static_cast<uint32_t>(AgxIcond::Ugt)}};
  emit(AgxOp::Icsel, {r32(kTemp2), r32(kX), r32(kWidthM1), AgxOperand::imm(1), AgxOperand::imm(0)}, ugt);
  emit(AgxOp::Icsel, {r32(kTemp2), r32(kY), r32(kHeightM1), AgxOperand::imm(1), r32(kTemp2)}, ugt);
  emit(AgxOp::IfIcmp, {r32(kTemp2), AgxOperand::imm(0)}, {{AgxField::Nest, 1}, {AgxField::Cond, static_cast<uint32_t>(AgxIcond::Ieq)}});
  if (samples_ == 1) return;

  // The sample layout from the PBE's software words: aligned width = bits 128..142, log2 tile width = 155..158, log2 tile height =
  // 159..162, that is word 4 bits 0..14 and 27..30, and word 4 bit 31 with word 5 bits 0..2.
  ldimm(kOffset, kAgxDescriptorBytes + 16);
  emit(AgxOp::Iadd, {r64(kAddress), r64(kAddress), r64(kOffset)});
  load_words(kSoftware);
  ldimm(kTemp, 0x7FFF);
  emit(AgxOp::And, {r32(kAlignedWidth), r32(kSoftware), r32(kTemp)});
  emit(AgxOp::Shr, {r32(kTileWidthLog2), r32(kSoftware), AgxOperand::imm(27)});
  emit(AgxOp::And, {r32(kTileWidthLog2), r32(kTileWidthLog2), AgxOperand::imm(0xF)});
  emit(AgxOp::Shr, {r32(kTileHeightLog2), r32(kSoftware), AgxOperand::imm(31)});
  emit(AgxOp::And, {r32(kTemp), r32(kSoftware + 1), AgxOperand::imm(0x7)});
  emit(AgxOp::Shl, {r32(kTemp), r32(kTemp), AgxOperand::imm(1)});
  emit(AgxOp::Or, {r32(kTileHeightLog2), r32(kTileHeightLog2), r32(kTemp)});
  // Masks of the position inside a tile.
  ldimm(kMaskX, 1);
  emit(AgxOp::Shl, {r32(kMaskX), r32(kMaskX), r32(kTileWidthLog2)});
  emit(AgxOp::Isub, {r32(kMaskX), r32(kMaskX), AgxOperand::imm(1)});
  ldimm(kMaskY, 1);
  emit(AgxOp::Shl, {r32(kMaskY), r32(kMaskY), r32(kTileHeightLog2)});
  emit(AgxOp::Isub, {r32(kMaskY), r32(kMaskY), AgxOperand::imm(1)});
  // Inside the tile: Morton order (x in the even bits).
  emit(AgxOp::And, {r32(kTemp), r32(kX), r32(kMaskX)});
  emit(AgxOp::And, {r32(kTemp2), r32(kY), r32(kMaskY)});
  emit(AgxOp::Intl, {r32(kPixelBase), r16(kTemp), r16(kTemp2)});
  // The tile's row: (y rounded down to the tile) x aligned width.
  emit(AgxOp::Shr, {r32(kTemp), r32(kY), r32(kTileHeightLog2)});
  emit(AgxOp::Shl, {r32(kTemp), r32(kTemp), r32(kTileHeightLog2)});
  emit(AgxOp::Imul, {r32(kTemp), r32(kTemp), r32(kAlignedWidth)});
  emit(AgxOp::Iadd, {r32(kPixelBase), r32(kPixelBase), r32(kTemp)});
  // The tile's column: (x rounded down to the tile) x tile height.
  emit(AgxOp::Shr, {r32(kTemp), r32(kX), r32(kTileWidthLog2)});
  emit(AgxOp::Shl, {r32(kTemp), r32(kTemp), r32(kTileWidthLog2)});
  emit(AgxOp::Shl, {r32(kTemp), r32(kTemp), r32(kTileHeightLog2)});
  emit(AgxOp::Iadd, {r32(kPixelBase), r32(kPixelBase), r32(kTemp)});
  // All samples of a pixel are together.
  emit(AgxOp::Shl, {r32(kPixelBase), r32(kPixelBase), AgxOperand::imm(log2_of(samples_))});
}

void AgxSpillEmitter::begin_sample(uint32_t sample, bool check_coverage) {
  if (!check_coverage) return;
  emit(AgxOp::And, {r32(kTemp), r32(kAgxSpillCoverage), AgxOperand::imm(1u << sample)});
  emit(AgxOp::IfIcmp, {r32(kTemp), AgxOperand::imm(0)}, {{AgxField::Nest, 1}, {AgxField::Cond, static_cast<uint32_t>(AgxIcond::Ine)}});
}

void AgxSpillEmitter::load(uint32_t target, uint32_t sample, uint32_t dest, uint32_t mask, uint32_t txf_sampler) {
  ldimm(kHandle, agx_spill_texture_offset(target));
  if (samples_ > 1) ldimm(kSampleIndex, sample);
  AgxOperand d = r32(dest);
  d.mask = static_cast<uint8_t>(mask);
  const AgxFieldValue fields[] = {{AgxField::Dim, static_cast<uint32_t>(samples_ > 1 ? AgxDim::V2dMs : AgxDim::V2d)},
                                  {AgxField::Mask, mask},
                                  {AgxField::LodType, static_cast<uint32_t>(AgxLodType::AutoLod)}};
  emit(AgxOp::Smpi, {d, heap(), r32(kHandle), AgxOperand::of(AgxValueKind::Ss, txf_sampler), r32(kX), AgxOperand::imm(0), AgxOperand::none()},
       fields);
  fields_only(AgxOp::Wait, {{AgxField::Group, static_cast<uint32_t>(AgxGroup::A)}});
}

void AgxSpillEmitter::store(uint32_t target, uint32_t sample, uint32_t source) {
  uint32_t coord = kX;
  if (samples_ > 1) {
    emit(AgxOp::Iadd, {r32(kIndex), r32(kPixelBase), AgxOperand::imm(sample)});
    ldimm(kTemp, kAgxBufferTextureWidth - 1);
    emit(AgxOp::And, {r32(kStoreX), r32(kIndex), r32(kTemp)});
    emit(AgxOp::Shr, {r32(kStoreY), r32(kIndex), AgxOperand::imm(kBufferWidthLog2)});
    coord = kStoreX;
  }
  ldimm(kHandle, agx_spill_pbe_offset(target));
  AgxOperand value = r32(source);
  value.count = 4;
  const AgxFieldValue fields[] = {{AgxField::Dim, static_cast<uint32_t>(AgxDim::V2d)},
                                  {AgxField::Coherency, static_cast<uint32_t>(AgxCoherent::Incoherent)}};
  emit(AgxOp::Imgw, {value, heap(), r32(kHandle), r32(coord), AgxOperand::imm(0)}, fields);
}

void AgxSpillEmitter::end_sample(bool check_coverage) {
  if (check_coverage) fields_only(AgxOp::PopExec, {{AgxField::Nest, 1}});
}

void AgxSpillEmitter::end_target() { fields_only(AgxOp::PopExec, {{AgxField::Nest, 1}}); }

}  // namespace hardware::agx
