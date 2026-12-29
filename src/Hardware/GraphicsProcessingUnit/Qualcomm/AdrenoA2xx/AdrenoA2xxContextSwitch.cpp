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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxContextSwitch.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_a2xx {

namespace op = adreno_cs::op;

// --- Layout ---

ContextLayout context_layout(const ChipInfo& chip, bool shadow_writes) {
  ContextLayout l;
  l.shadow_writes = shadow_writes;
  l.command_bytes = shadow_writes ? kCommandAreaBytes : kCommandAreaBytesNoShadow;
  l.fetch_shadow = kCommandAreaOffset + l.command_bytes;
  l.shader_shadow = (l.fetch_shadow + kFetchShadowBytes + kShaderShadowAlignment) & ~(kShaderShadowAlignment - 1);
  l.shader_shadow_bytes = chip.istore_instructions * kInstructionDwords * 4;
  l.total_bytes = l.shader_shadow + kShaderStages * l.shader_shadow_bytes;
  return l;
}

namespace {

constexpr RegisterRange kRangesA20x[] = {
    {0x2000, 0x2002}, {0x2006, 0x200f}, {0x2080, 0x2082}, {0x2100, 0x2109}, {0x210c, 0x2114}, {0x2180, 0x2184}, {0x2200, 0x2208},
    {0x2280, 0x2283}, {0x2293, 0x2293}, {0x2300, 0x2308}, {0x2312, 0x2312}, {0x2316, 0x231d}, {0x2324, 0x2326}, {0x2380, 0x2383},
};
constexpr RegisterRange kRangesA220[] = {
    {0x2000, 0x2002}, {0x2006, 0x200f}, {0x2080, 0x2082}, {0x2100, 0x2102}, {0x2104, 0x2109}, {0x210c, 0x2114}, {0x2180, 0x2184},
    {0x2200, 0x2202}, {0x2204, 0x2206}, {0x2208, 0x220a}, {0x2280, 0x2282}, {0x2300, 0x2308}, {0x2312, 0x2312}, {0x2316, 0x2316},
    {0x2318, 0x231d}, {0x2324, 0x2326}, {0x2380, 0x2383},
};
constexpr RegisterRange kRangesA225[] = {
    {0x2000, 0x2005}, {0x2006, 0x200f}, {0x2080, 0x2082}, {0x2100, 0x2103}, {0x2104, 0x2109}, {0x210c, 0x2114}, {0x2180, 0x2184},
    {0x2200, 0x2202}, {0x2204, 0x2206}, {0x2208, 0x220a}, {0x2280, 0x2282}, {0x2300, 0x2308}, {0x2312, 0x2312}, {0x2316, 0x2316},
    {0x2318, 0x231d}, {0x2324, 0x2326}, {0x2340, 0x2357}, {0x2360, 0x2360}, {0x2380, 0x2383},
};

// KGSL's table of bytes per pixel and texture formats, by COLORX format (0 = not in the table).
struct ColorxEntry {
  uint8_t bytes;
  uint8_t texture_format;
};
constexpr ColorxEntry kColorx[15] = {
    {2, 15},   // 4_4_4_4 -> FMT_4_4_4_4
    {2, 3},    // 1_5_5_5 -> FMT_1_5_5_5
    {2, 4},    // 5_6_5 -> FMT_5_6_5
    {1, 2},    // 8 -> FMT_8
    {2, 10},   // 8_8 -> FMT_8_8
    {4, 6},    // 8_8_8_8 -> FMT_8_8_8_8
    {4, 6},    // S8_8_8_8 -> FMT_8_8_8_8
    {2, 30},   // 16_FLOAT
    {4, 31},   // 16_16_FLOAT
    {8, 32},   // 16_16_16_16_FLOAT
    {4, 36},   // 32_FLOAT
    {8, 37},   // 32_32_FLOAT
    {16, 38},  // 32_32_32_32_FLOAT
    {0, 0},    // 2_3_3: not in KGSL's table
    {0, 0},    // 8_8_8: not in KGSL's table
};
static_assert(kColorx[kGmemShadowFormat].bytes == 4 && kColorx[kGmemShadowFormat].texture_format == reg::e::a2xx_sq_surfaceformat::kFmt8_8_8_8);
static_assert(kColorx[reg::e::a2xx_colorformatx::kColorx32_32_32_32Float].texture_format == reg::e::a2xx_sq_surfaceformat::kFmt32_32_32_32Float);
static_assert(kColorx[reg::e::a2xx_colorformatx::kColorx4_4_4_4].texture_format == reg::e::a2xx_sq_surfaceformat::kFmt4_4_4_4);

}  // namespace

ArrayView<const RegisterRange> switched_register_ranges(const ChipInfo& chip) {
  if (chip.a20x) return ArrayView<const RegisterRange>(kRangesA20x);
  if (chip.a225) return ArrayView<const RegisterRange>(kRangesA225);
  return ArrayView<const RegisterRange>(kRangesA220);
}

Optional<GmemShadowSize> gmem_shadow_size(uint32_t gmem_bytes) {
  if (gmem_bytes == 0 || gmem_bytes > (16u << 20)) [[unlikely]] return {};
  GmemShadowSize s;
  s.width = 64;
  s.height = 64;
  const uint32_t pixels = (gmem_bytes + 3) / 4;
  bool grow_height = true;
  while (s.width * s.height < pixels) {
    // Alternately: height first, then width (both stay below 2^13 for 16 MiB).
    s.height <<= grow_height ? 1 : 0;
    s.width <<= grow_height ? 0 : 1;
    grow_height = !grow_height;
  }
  s.bytes = s.width * s.height * 4;
  return s;
}

Optional<uint32_t> colorx_bytes_per_pixel(uint32_t colorx) {
  if (colorx >= 15 || kColorx[colorx].bytes == 0) [[unlikely]] return {};
  return uint32_t{kColorx[colorx].bytes};
}
Optional<uint32_t> colorx_texture_format(uint32_t colorx) {
  if (colorx >= 15 || kColorx[colorx].bytes == 0) [[unlikely]] return {};
  return uint32_t{kColorx[colorx].texture_format};
}

// --- Programs ---

namespace {

isa::AluSource register_operand(uint8_t r) {
  isa::AluSource s;
  s.index = r;
  return s;
}
isa::AluSource constant_operand(uint8_t c) {
  isa::AluSource s;
  s.is_register = false;
  s.index = c;
  return s;
}
isa::AluInstruction export_move(uint8_t dest, isa::AluSource source) {
  isa::AluInstruction a;
  a.vector_opcode = isa::kVecMaxv;   // MAXv a, a: a move
  a.scalar_opcode = isa::kScaScalarNone;
  a.vector_dest = dest;
  a.scalar_dest = dest;
  a.vector_write_mask = 0xF;
  a.export_data = true;
  a.src[0] = source;
  a.src[1] = source;
  a.src[2] = source;
  return a;
}
isa::VertexFetch quad_fetch(uint8_t dst, uint8_t sub_slot, uint8_t format, uint8_t stride, uint16_t swizzle) {
  isa::VertexFetch f;
  f.dst_reg = dst;
  f.src_reg = 0;   // R0.x: the vertex index
  f.const_index = static_cast<uint8_t>(kQuadSlot);
  f.const_index_sel = sub_slot;
  f.format = format;
  f.stride = stride;
  f.dst_swizzle = swizzle;
  return f;
}

isa::ProgramError build_copy_vs(allocators::IAllocator& allocator, bool texcoords, ShaderProgram& out) {
  namespace sf = reg::e::a2xx_sq_surfaceformat;
  isa::ProgramBuilder b(allocator);
  b.vertex_fetch(quad_fetch(1, kQuadSubSlot, sf::kFmt32_32_32_32Float, 16, isa::fetch_dst_swizzle(isa::kDstX, isa::kDstY, isa::kDstZ, isa::kDstW)));
  if (texcoords) {
    b.vertex_fetch(quad_fetch(2, kTexcoordSubSlot, sf::kFmt32_32Float, 8, isa::fetch_dst_swizzle(isa::kDstX, isa::kDstY, isa::kDstZero, isa::kDstOne)));
  }
  b.alloc(isa::kBufferSqPosition, 0);
  b.alu(export_move(isa::kExportVsPosition, register_operand(1)));
  b.alloc(isa::kBufferSqParameterPixel, 0);
  b.alu(export_move(0, register_operand(texcoords ? 2 : 1)));
  return b.finish(out.words, &out.info);
}

}  // namespace

isa::ProgramError ContextSwitchPrograms::build() {
  built_ = false;
  isa::ProgramError error = build_copy_vs(allocator_, false, save_vs);
  if (error != isa::ProgramError::None) [[unlikely]] return error;
  error = build_copy_vs(allocator_, true, restore_vs);
  if (error != isa::ProgramError::None) [[unlikely]] return error;
  {
    // Colour 0 = 1.0 in every component: an export with both write masks set writes the constant 1 (Isa companion).
    isa::ProgramBuilder b(allocator_);
    b.alloc(isa::kBufferSqParameterPixel, 0);
    isa::AluInstruction a = export_move(0, constant_operand(0));
    a.scalar_write_mask = 0xF;
    b.alu(a);
    error = b.finish(save_ps.words, &save_ps.info);
    if (error != isa::ProgramError::None) [[unlikely]] return error;
  }
  {
    isa::ProgramBuilder b(allocator_);
    isa::TextureFetch t;
    t.dst_swizzle = isa::fetch_dst_swizzle(isa::kDstX, isa::kDstY, isa::kDstZ, isa::kDstW);
    t.src_swizzle = isa::tex_source_swizzle(0, 1, 2);
    t.mag_filter = isa::kTexFilterPoint;
    t.min_filter = isa::kTexFilterPoint;
    t.mip_filter = isa::kTexFilterBasemap;
    t.dimension = isa::kDimension2d;
    b.texture_fetch(t);
    b.alloc(isa::kBufferSqParameterPixel, 0);
    b.alu(export_move(0, register_operand(0)));
    error = b.finish(restore_ps.words, &restore_ps.info);
    if (error != isa::ProgramError::None) [[unlikely]] return error;
  }
  built_ = true;
  return isa::ProgramError::None;
}

// --- Command buffers ---

namespace {

void store_le32(ByteView bytes, uint64_t at, uint32_t value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
  bytes[at + 2] = static_cast<uint8_t>(value >> 16);
  bytes[at + 3] = static_cast<uint8_t>(value >> 24);
}

// CP_REG_TO_MEM of one register as KGSL writes it: [register, address] (CNT 0).
void copy_register(StreamWriter& w, uint32_t reg, uint32_t address) { w.packet(op::kCpRegToMem, {reg, address}); }

// Builds IBs one after the other in the command area: each is assembled in `list_` and copied to the next free dword.
class CommandArea {
 public:
  CommandArea(allocators::IAllocator& allocator, ByteView gpustate, uint32_t gpustate_address, uint32_t start, uint32_t end)
      : list_(allocator), gpustate_(gpustate), base_(gpustate_address), cursor_(start), end_(end) {}

  StreamWriter begin() {
    list_.clear();
    return StreamWriter(adreno_cs::Generation::A2xx, list_);
  }
  // The GPU address dword `index` of the IB being built will have.
  uint32_t address_of(uint32_t index) const { return base_ + cursor_ + index * 4; }
  ContextBuildError place(const StreamWriter& w, IbRef& out) {
    if (w.error() == adreno_cs::WriterError::OutOfMemory) [[unlikely]] return ContextBuildError::OutOfMemory;
    if (!w.ok() || list_.count() == 0) [[unlikely]] return ContextBuildError::BadArgument;
    const uint64_t bytes = list_.count() * 4;
    if (bytes > end_ - cursor_) [[unlikely]] return ContextBuildError::TooLarge;
    for (uint64_t i = 0; i < list_.count(); ++i) store_le32(gpustate_, cursor_ + i * 4, list_[i]);
    out.address = base_ + cursor_;
    out.dwords = static_cast<uint32_t>(list_.count());
    cursor_ += static_cast<uint32_t>(bytes);
    return ContextBuildError::None;
  }
  // Raw data (the quad) at the cursor.
  [[nodiscard]] bool data(ArrayView<const uint32_t> words, uint32_t& address) {
    if (words.size() * 4 > end_ - cursor_) [[unlikely]] return false;
    for (uint64_t i = 0; i < words.size(); ++i) store_le32(gpustate_, cursor_ + i * 4, words[i]);
    address = base_ + cursor_;
    cursor_ += static_cast<uint32_t>(words.size() * 4);
    return true;
  }

 private:
  List<uint32_t> list_;
  ByteView gpustate_;
  uint32_t base_, cursor_, end_;
};

// The state common to the GMEM save and restore IBs (section 8 steps 1-5), up to the programs.
void gmem_copy_state(StreamWriter& w, const ChipInfo& chip, const ContextCommands& c, uint32_t chicken_value_address, bool restore,
                     const ContextSwitchPrograms& programs, const GmemShadowSize& size) {
  // 1. Keep TP0_CHICKEN for the chicken-restore IB, then 0 for the copy; no multisampling.
  copy_register(w, reg::kTp0Chicken, chicken_value_address);
  w.wait_for_idle();
  w.write_register(reg::kTp0Chicken, 0);
  w.write_register(reg::kPaScAaConfig, 0);
  // 2. The quad (fetch slot 11.2; the restore also the texture coordinates in 11.1), the texture cache invalidated.
  uint32_t quad[2] = {}, tex[2] = {};
  if (!vertex_constant(c.quad_address, kQuadBytes, ArrayView<uint32_t>(quad, 2)) ||
      !vertex_constant(c.texcoord_address, kTexcoordBytes, ArrayView<uint32_t>(tex, 2))) [[unlikely]] {
    w.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  if (restore) {
    const uint32_t v[4] = {tex[0], tex[1], quad[0], quad[1]};
    set_constant(w, ConstantSpace::Fetch, vertex_constant_offset(kQuadSlot, kTexcoordSubSlot), ArrayView<const uint32_t>(v, 4));
  } else {
    const uint32_t v[3] = {0, quad[0], quad[1]};
    set_constant(w, ConstantSpace::Fetch, kQuadFetchDword, ArrayView<const uint32_t>(v, 3));
  }
  w.write_register(reg::kTcCntlStatus, 1);
  // 3. Vertex index bounds, sample mask, colour control.
  const uint32_t vgt[3] = {0x00FFFFFF, 0, 0};
  set_context_registers(w, reg::kVgtMaxVtxIndx, ArrayView<const uint32_t>(vgt, 3));
  set_context_register(w, reg::kPaScAaMask, 0xFFFF);
  set_context_register(w, reg::kRbColorcontrol, kCopyColorControl);
  // 4. The copy programs at the start of each stage's part of the store, with KGSL's split.
  w.write_register(reg::kSqInstStoreManagment, chip.pixel_start);
  w.invalidate_state(kInvalidateShaders);
  set_shader_bases(w, shader_bases_word(chip));
  const ShaderProgram& vs = restore ? programs.restore_vs : programs.save_vs;
  const ShaderProgram& ps = restore ? programs.restore_ps : programs.save_ps;
  im_load_immediate(w, ShaderStage::Vertex, 0, vs.words.view());
  im_load_immediate(w, ShaderStage::Pixel, 0, ps.words.view());
  // 5. Program and surface state.
  set_context_register(w, reg::kSqProgramCntl, restore ? kRestoreProgramCntl : (chip.a20x ? kSaveProgramCntlA20x : kSaveProgramCntlA22x));
  set_context_register(w, reg::kSqContextMisc, kCopyContextMisc);
  if (restore) set_context_register(w, reg::kSqInterpolatorCntl, 0xFFFFFFFFu);
  set_context_register(w, reg::kPaClVteCntl, kCopyVteCntl);
  set_context_register(w, reg::kRbSurfaceInfo, size.width);
  set_context_register(w, reg::kRbColorInfo, kGmemShadowFormat);   // GMEM base 0
  set_context_register(w, reg::kRbDepthcontrol, chip.a20x ? 0u : 8u);
  set_context_register(w, reg::kPaSuScModeCntl, kCopyScModeCntl);
  const uint32_t screen[2] = {0, kCopyScissorMax};
  set_context_registers(w, reg::kPaScScreenScissorTl, ArrayView<const uint32_t>(screen, 2));
  const uint32_t window[2] = {kWindowOffsetDisable, kCopyScissorMax};
  set_context_registers(w, reg::kPaScWindowScissorTl, ArrayView<const uint32_t>(window, 2));
  const uint32_t z[2] = {kFloatMinusOne, kFloatZero};
  set_context_registers(w, reg::kPaClVportZscale, ArrayView<const uint32_t>(z, 2));
  set_context_register(w, reg::kRbColorMask, 0xF);
  set_context_register(w, reg::kRbColorDestMask, 0xFFFFFFFFu);
  const uint32_t wrapping[2] = {0, 0};
  set_context_registers(w, reg::kSqWrapping0, ArrayView<const uint32_t>(wrapping, 2));
}

void gmem_copy_draw(StreamWriter& w, const ChipInfo& chip) {
  if (chip.a20x) {
    draw_a20x(w, a20x_initiator(Primitive::RectList, IndexSource::AutoIndex, IndexSize::Bits16, 3));
  } else {
    set_context_register(w, reg::kA220RbLrzVscControl, 0);
    draw_a22x(w, a22x_initiator(Primitive::RectList, IndexSource::AutoIndex, IndexSize::Bits16), 3);
  }
}

}  // namespace

ContextBuildError build_context_commands(allocators::IAllocator& allocator, const ChipInfo& chip, const ContextLayout& layout,
                                         uint32_t gpustate_address, ByteView gpustate, const ContextSwitchPrograms& programs,
                                         const ContextBuildOptions& options, ContextCommands& out) {
  out = ContextCommands();
  const uint32_t shadow_address = options.gmem_shadow_address;
  if ((gpustate_address & (kGpustateAlignment - 1)) != 0 || gpustate_address == 0 || gpustate.size() < layout.total_bytes ||
      layout.total_bytes == 0 || uint64_t{gpustate_address} + layout.total_bytes > 0xFFFFFFFFull || !programs.built() ||
      (shadow_address & 0xFFFu) != 0) [[unlikely]]
    return ContextBuildError::BadArgument;
  const Optional<GmemShadowSize> size = gmem_shadow_size(chip.gmem_bytes);
  if (!size) [[unlikely]] return ContextBuildError::BadArgument;
  const uint32_t register_image = gpustate_address + kRegisterShadowOffset, alu_image = gpustate_address + kAluShadowOffset,
                 fetch_image = gpustate_address + layout.fetch_shadow;
  const uint32_t shadow_bit = layout.shadow_writes ? kShadowEnable : 0u;
  CommandArea area(allocator, gpustate, gpustate_address, kCommandAreaOffset, kCommandAreaOffset + layout.command_bytes);
  ContextBuildError e = ContextBuildError::None;

  // The quad: (0, 0), (w, 0), (0, h) as (x, y, 0, 1); texture coordinates (0, 0), (1, 0), (0, 1).
  {
    const uint32_t fw = float_bits_of_uint(size->width), fh = float_bits_of_uint(size->height);
    const uint32_t quad[12] = {kFloatZero, kFloatZero, kFloatZero, kFloatOne, fw, kFloatZero, kFloatZero, kFloatOne, kFloatZero, fh, kFloatZero, kFloatOne};
    const uint32_t tex[6] = {kFloatZero, kFloatZero, kFloatOne, kFloatZero, kFloatZero, kFloatOne};
    if (!area.data(ArrayView<const uint32_t>(quad), out.quad_address) || !area.data(ArrayView<const uint32_t>(tex), out.texcoord_address)) [[unlikely]]
      return ContextBuildError::TooLarge;
  }

  // TP0_CHICKEN restore (section 5 step 4): CP_WAIT_FOR_IDLE, TP0_CHICKEN = the value the GMEM IBs kept.
  uint32_t chicken_value = 0;
  {
    StreamWriter w = area.begin();
    w.wait_for_idle();
    chicken_value = area.address_of(w.dwords() + 1);
    w.write_register(reg::kTp0Chicken, 0);
    if ((e = area.place(w, out.chicken_restore)) != ContextBuildError::None) [[unlikely]] return e;
  }

  // Shader restore (section 6 step 4): the program pointers invalidated, the split, the partition, the three stages from their images.
  uint32_t bases_value = 0, partition_value = 0, im_size_value[kShaderStages] = {};
  {
    StreamWriter w = area.begin();
    w.invalidate_state(kInvalidatePrograms);
    bases_value = area.address_of(w.dwords() + 1);
    set_shader_bases(w, shader_bases_word(chip));
    partition_value = area.address_of(w.dwords() + 1);
    w.write_register(reg::kSqInstStoreManagment, chip.pixel_start);
    for (uint32_t s = 0; s < kShaderStages; ++s) {
      im_size_value[s] = area.address_of(w.dwords() + 2);
      // start << 16 | size: written by CP_IM_STORE before this IB is ever run (shaders_saved).
      w.packet(op::kCpImLoad, {(gpustate_address + shader_shadow_offset(layout, static_cast<ShaderStage>(s))) | s, 0u});
    }
    if ((e = area.place(w, out.shader_restore)) != ContextBuildError::None) [[unlikely]] return e;
  }

  // Fixup (section 5 step 3): CP_SCRATCH_REG2 = the saved partition with the store size code, copied into the restore's CP_SET_SHADER_BASES.
  uint32_t fixup_value = 0;
  {
    StreamWriter w = area.begin();
    fixup_value = area.address_of(w.dwords() + 1);
    w.write_register(reg::kCpScratchReg2, 0);
    w.reg_rmw(reg::kCpScratchReg2, 0x0FFF0FFFu, shader_bases_word(chip) & 0xE0000000u);
    copy_register(w, reg::kCpScratchReg2, bases_value);
    if ((e = area.place(w, out.fixup)) != ContextBuildError::None) [[unlikely]] return e;
  }

  // Register restore (section 6 step 3).
  uint32_t gpr_value = 0, chicken_restore_value = 0, vsc_value = 0, bool_value = 0, loop_value = 0;
  {
    StreamWriter w = area.begin();
    w.wait_for_idle();
    const ArrayView<const RegisterRange> ranges = switched_register_ranges(chip);
    List<uint32_t> payload(allocator);
    bool ok = payload.push_back(register_image | (layout.shadow_writes ? 0u : kForceMismatch));
    bool first = true;
    for (const RegisterRange& r : ranges) {
      ok = ok && payload.push_back(cp_reg(r.first) | (first ? shadow_bit : 0u)) && payload.push_back(uint32_t{r.last} - r.first + 1u);
      first = false;
    }
    if (!ok) [[unlikely]] return ContextBuildError::OutOfMemory;
    w.packet(op::kCpLoadConstantContext, payload.view());
    gpr_value = area.address_of(w.dwords() + 1);
    w.write_register(reg::kSqGprManagement, kGprManagementInitial);
    w.wait_for_idle();
    chicken_restore_value = area.address_of(w.dwords() + 1);
    w.write_register(reg::kTp0Chicken, 0);
    if (chip.a22x()) {
      const uint32_t zeros[kVscRegisters] = {};
      vsc_value = area.address_of(w.dwords() + 1);
      w.write_registers(kVscFirst, ArrayView<const uint32_t>(zeros));
    }
    w.packet(op::kCpLoadConstantContext, {alu_image, shadow_bit | constant_header(ConstantSpace::Alu, 0), kConstantSpaceDwords[0]});
    w.packet(op::kCpLoadConstantContext, {fetch_image, shadow_bit | constant_header(ConstantSpace::Fetch, 0), kConstantSpaceDwords[1]});
    const uint32_t zeros[kLoopDwords] = {};
    bool_value = area.address_of(w.dwords() + 2);
    set_constant(w, ConstantSpace::Boolean, 0, ArrayView<const uint32_t>(zeros, kBooleanDwords));
    loop_value = area.address_of(w.dwords() + 2);
    set_constant(w, ConstantSpace::Loop, 0, ArrayView<const uint32_t>(zeros, kLoopDwords));
    if ((e = area.place(w, out.register_restore)) != ContextBuildError::None) [[unlikely]] return e;
  }

  // Register save (section 5 step 1; section 3 without shadow writes).
  {
    StreamWriter w = area.begin();
    // Two idles: the CP times out reading the SQ boolean constants while the SQ is busy.
    w.wait_for_idle();
    w.wait_for_idle();
    if (layout.shadow_writes) {
      // The images are current: stop shadowing so the next context's writes do not land in them.
      w.packet(op::kCpLoadConstantContext, {register_image, constant_header(ConstantSpace::Register, 0), 0u});
      w.packet(op::kCpLoadConstantContext, {alu_image, constant_header(ConstantSpace::Alu, 0), 0u});
      w.packet(op::kCpLoadConstantContext, {fetch_image, constant_header(ConstantSpace::Fetch, 0), 0u});
    } else {
      // Every register and constant read back one dword at a time, the hardware context brought up to date first.
      w.context_update();
      for (const RegisterRange& r : switched_register_ranges(chip)) {
        for (uint32_t reg = r.first; reg <= r.last; ++reg) copy_register(w, reg, register_image + (reg - kContextRegisterFirst) * 4);
      }
      for (uint32_t i = 0; i < kConstantSpaceDwords[0]; ++i) copy_register(w, kAluConstantRegister + i, alu_image + i * 4);
      for (uint32_t i = 0; i < kConstantSpaceDwords[1]; ++i) copy_register(w, kFetchConstantRegister + i, fetch_image + i * 4);
    }
    copy_register(w, reg::kSqGprManagement, gpr_value);
    copy_register(w, reg::kTp0Chicken, chicken_restore_value);
    if (chip.a22x()) {
      for (uint32_t i = 0; i < kVscRegisters; ++i) copy_register(w, kVscFirst + i, vsc_value + i * 4);
    }
    for (uint32_t i = 0; i < kBooleanDwords; ++i) copy_register(w, kBooleanConstantRegister + i, bool_value + i * 4);
    for (uint32_t i = 0; i < kLoopDwords; ++i) copy_register(w, kLoopConstantRegister + i, loop_value + i * 4);
    if ((e = area.place(w, out.register_save)) != ContextBuildError::None) [[unlikely]] return e;
  }

  // Shader save (section 5 step 2): the partition into the restore and the fixup, each stage to its image with its start and size.
  {
    StreamWriter w = area.begin();
    w.wait_for_idle();
    copy_register(w, reg::kSqInstStoreManagment, partition_value);
    copy_register(w, reg::kSqInstStoreManagment, fixup_value);
    for (uint32_t s = 0; s < kShaderStages; ++s) {
      w.packet(op::kCpImStore, {(gpustate_address + shader_shadow_offset(layout, static_cast<ShaderStage>(s))) | s, im_size_value[s]});
    }
    w.wait_for_idle();
    if ((e = area.place(w, out.shader_save)) != ContextBuildError::None) [[unlikely]] return e;
  }

  if (shadow_address == 0) return ContextBuildError::None;

  // GMEM save (section 8): a copy draw from GMEM to the shadow surface.
  {
    StreamWriter w = area.begin();
    gmem_copy_state(w, chip, out, chicken_value, false, programs, *size);
    const uint32_t bpp = *colorx_bytes_per_pixel(kGmemShadowFormat);
    set_context_register(w, reg::kRbCopyControl, 0);
    set_context_register(w, reg::kRbCopyDestBase, shadow_address & ~0xFFFu);
    set_context_register(w, reg::kRbCopyDestPitch, size->width / 32);
    set_context_register(w, reg::kRbCopyDestInfo, kCopyDestInfoBase | kGmemShadowFormat << 4);
    set_context_register(w, reg::kRbCopyDestOffset, (shadow_address & 0xFFFu) / bpp);
    set_context_register(w, reg::kRbModecontrol, kModeEdramCopy);
    set_context_register(w, reg::kPaClClipCntl, kCopyClipCntl);
    gmem_copy_draw(w, chip);
    if ((e = area.place(w, out.gmem_save)) != ContextBuildError::None) [[unlikely]] return e;
  }
  // GMEM restore: the shadow surface drawn back into GMEM as texture 0.
  {
    StreamWriter w = area.begin();
    gmem_copy_state(w, chip, out, chicken_value, true, programs, *size);
    const uint32_t texture[kTextureConstantDwords] = {
        2u | (size->width / 32) << 22,
        shadow_address | *colorx_texture_format(kGmemShadowFormat) | 0x800u,
        (size->width - 1) | (size->height - 1) << 13,
        0u << 1 | 1u << 4 | 2u << 7 | 3u << 10 | 2u << 23,
        0,
        1u << 9,
    };
    set_constant(w, ConstantSpace::Fetch, texture_constant_offset(0), ArrayView<const uint32_t>(texture));
    set_context_register(w, reg::kRbModecontrol, kModeColorDepth);
    set_context_register(w, reg::kPaClClipCntl, kCopyClipCntl);
    gmem_copy_draw(w, chip);
    if ((e = area.place(w, out.gmem_restore)) != ContextBuildError::None) [[unlikely]] return e;
  }
  out.gmem = true;
  return ContextBuildError::None;
}

// --- Ring sequences ---

namespace {
void call(StreamWriter& w, const IbRef& ib) { w.indirect_buffer(ib.address, ib.dwords); }
}  // namespace

void emit_context_save(StreamWriter& out, const ChipInfo& chip, const ContextCommands& commands, const SwitchEnvironment& environment,
                       bool save_shaders, bool preserve_gmem, ContextSwitchState& state, uint32_t& switches_without_draw) {
  if (!out.ok()) [[unlikely]] return;
  if (commands.register_save.dwords == 0 || (preserve_gmem && !commands.gmem)) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  // 1. Registers and constants (protection stays on).
  call(out, commands.register_save);
  // 2-3. Shaders, if the context may have loaded any: the store copied with protection off, then the fixup in an IB of its own.
  if (save_shaders && state.ran_since_save) {
    if (environment.protection) out.set_protected_mode(false);
    call(out, commands.shader_save);
    if (environment.protection) out.set_protected_mode(true);
    call(out, commands.fixup);
    state.shaders_saved = true;
  }
  state.ran_since_save = false;
  // 4. GMEM, which draws; otherwise the switch workarounds of section 9.
  if (preserve_gmem) {
    if (environment.protection) out.set_protected_mode(false);
    call(out, commands.gmem_save);
    call(out, commands.chicken_restore);
    if (environment.protection) out.set_protected_mode(true);
    state.gmem_saved = true;
    switches_without_draw = 0;
    return;
  }
  if (chip.a225) {
    // The PC cache is only flushed by draws: after too many idles without one, an empty draw.
    if (++switches_without_draw > kA225SwitchesBeforeDraw) {
      if (environment.protection) out.set_protected_mode(false);
      set_context_register(out, reg::kPaSuScModeCntl, 0);
      out.packet(op::kCpDrawIndx, {0u, kA225DummyInitiator, 0u, environment.scratch_address, 0u});
      out.wait_for_idle();
      if (environment.protection) out.set_protected_mode(true);
      switches_without_draw = 0;
    }
  } else {
    // A20x, A220: the CP waits forever when it drops the "shader space reuse" events; re-sending the split avoids it.
    set_shader_bases(out, shader_bases_word(chip));
  }
}

void emit_context_restore(StreamWriter& out, const ChipInfo& chip, const ContextCommands& commands, const SwitchEnvironment& environment,
                          uint32_t context_id, uint32_t bin_base_offset, const ContextSwitchState& state) {
  if (!out.ok()) [[unlikely]] return;
  if (commands.register_restore.dwords == 0 || (state.gmem_saved && !commands.gmem) || environment.context_id_address == 0) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  // 1. The context marker for post-mortem dumps, and the context id.
  out.nop_payload(ArrayView<const uint32_t>(&kContextMarker, 1));
  out.mem_write(environment.context_id_address, ArrayView<const uint32_t>(&context_id, 1));
  // 2. GMEM, if it was saved.
  if (state.gmem_saved) {
    if (environment.protection) out.set_protected_mode(false);
    call(out, commands.gmem_restore);
    call(out, commands.chicken_restore);
    if (environment.protection) out.set_protected_mode(true);
  }
  // 3. Registers and constants, shadowing on again.
  call(out, commands.register_restore);
  // 4. The instruction store.
  if (state.shaders_saved) call(out, commands.shader_restore);
  // 5. A20x: the bin base offset is per context.
  if (chip.a20x) set_draw_init_flags(out, bin_base_offset);
}

}  // namespace hardware::adreno_a2xx
