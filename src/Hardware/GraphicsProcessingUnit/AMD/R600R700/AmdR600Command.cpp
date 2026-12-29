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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Command.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Pm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600StateRegisters.hpp"

namespace hardware::amd_r600 {

namespace {

using amd_radeon::Family;

constexpr uint32_t kConfigBase = 0x8000, kConfigEnd = 0xAC00, kContextBase = 0x28000, kContextEnd = 0x29000;
constexpr uint32_t kCtlConstBase = 0x3CFF0, kLoopConstBase = 0x3E200, kBoolConstBase = 0x3E380;

// Context registers 11.1 step 7 sets to 0: (first register, count).
struct ZeroRun {
  uint32_t reg;
  uint8_t count;
};
constexpr ZeroRun kZeroRuns[] = {
    {st::kSqEsgsRingItemsize, 9},          // the nine ring item sizes
    {0x28140, 48},                         // ALU_CONST_BUFFER_SIZE_PS/VS/GS_0..15
    {st::kVgtOutputPathCntl, 13},          // VGT_OUTPUT_PATH_CNTL .. VGT_GS_MODE
    {st::kVgtPrimitiveidEn, 1},
    {st::kVgtInstanceStepRate_0, 2},
    {st::kVgtVtxCntEn, 1},
    {st::kVgtStrmoutBufferEn, 1},
    {st::kDbStencilClear, 1},
    {st::kSpiFogCntl, 3},                  // SPI_FOG_CNTL, _FUNC_SCALE, _FUNC_BIAS
    {st::kDbSresultsCompareState0, 3},     // DB_SRESULTS_COMPARE_STATE0/1, DB_PRELOAD_CONTROL
    {st::kPaClNaninfCntl, 1},
    {st::kPaScMpassPsCntl, 1},
    {st::kPaScWindowOffset, 1},
    {st::kSqPgmCfOffsetPs, 5},             // SQ_PGM_CF_OFFSET_PS/VS/GS/ES/FS
    {st::kVgtMinVtxIndx, 1},
    {st::kSqPgmResourcesFs, 1},
    {st::kDbDepthControl, 1},
    {st::kVgtStrmoutDrawOpaqueOffset, 1},
};

// 11.1 pools, one row per family in the order of amd_radeon::Family (R600 .. RV740).
constexpr AmdR600Pools kPoolR600 = {192, 56, 4, 0, 0, 136, 48, 4, 4, 128, 128, 0, 0};
constexpr AmdR600Pools kPoolRv630 = {84, 36, 4, 0, 0, 144, 40, 4, 4, 40, 40, 32, 16};
constexpr AmdR600Pools kPoolRv610 = {84, 36, 4, 0, 0, 120, 40, 16, 16, 40, 40, 32, 16};
constexpr AmdR600Pools kPoolRv670 = {144, 40, 4, 0, 0, 136, 48, 4, 4, 40, 40, 32, 16};
constexpr AmdR600Pools kPoolRv770 = {130, 56, 4, 31, 31, 180, 60, 4, 4, 128, 128, 128, 128};
constexpr AmdR600Pools kPoolRv730 = {84, 36, 4, 0, 0, 180, 60, 4, 4, 128, 128, 0, 0};
constexpr AmdR600Pools kPoolRv710 = {192, 56, 4, 0, 0, 136, 48, 4, 4, 128, 128, 0, 0};

namespace sf = emulation::softfloat;
using F = AmdR600F32;
constexpr F kF32Two = 0x40000000u, kF32Four = 0x40800000u, kF32Six = 0x40C00000u, kF32Sixteen = 0x41800000u;
constexpr F kF32Fifteen = 0x41700000u, kF32MinusSixteen = 0xC1800000u, kF32Range = 0x467FFC00u /* 16383 */;
constexpr F kF32MinusRange = 0xC67FFC00u;

F f_add(F a, F b) {
  sf::Env env;
  return static_cast<F>(sf::add(sf::Format::F32, a, b, env));
}
F f_sub(F a, F b) {
  sf::Env env;
  return static_cast<F>(sf::sub(sf::Format::F32, a, b, env));
}
F f_mul(F a, F b) {
  sf::Env env;
  return static_cast<F>(sf::mul(sf::Format::F32, a, b, env));
}
F f_div(F a, F b) {
  sf::Env env;
  return static_cast<F>(sf::div(sf::Format::F32, a, b, env));
}
bool f_less(F a, F b) {
  sf::Env env;
  return sf::compare(sf::Format::F32, a, b, false, env) == sf::Order::Less;
}
F min_f(F a, F b) { return f_less(b, a) ? b : a; }
F max_f(F a, F b) { return f_less(a, b) ? b : a; }
F floor_f(F a) {
  sf::Env env;
  return static_cast<F>(sf::round_to_integral(sf::Format::F32, a, sf::Rounding::Down, false, env));
}
F ceil_f(F a) {
  sf::Env env;
  return static_cast<F>(sf::round_to_integral(sf::Format::F32, a, sf::Rounding::Up, false, env));
}
bool f_is_zero(F a) { return (a & 0x7FFFFFFFu) == 0; }
// To an unsigned integer with `fraction` fractional bits, truncated and saturated to `bits` (negative values and NaN give 0).
uint32_t f_to_ufixed(F a, uint32_t bits, uint32_t fraction) {
  sf::Env env;
  return static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, a, sf::Rounding::TowardZero, bits, true, fraction, env));
}
int32_t f_to_sfixed(F a, uint32_t bits, uint32_t fraction) {
  sf::Env env;
  return static_cast<int32_t>(static_cast<uint32_t>(
      sf::to_integer_saturating(sf::Format::F32, a, sf::Rounding::TowardZero, bits, false, fraction, env)));
}
// Half sizes in 12.4 fixed point (11.5): size / 2 with 4 fractional bits = size with 3, limited to the 16-bit field.
uint32_t fixed_12_4_half(F size) { return f_to_ufixed(size, 16, 3); }
// Primitive codes the VGT takes (DI_PT_*; no patches, no TRI_WITH_WFLAGS).
constexpr uint32_t kValidPrimitives = 0x7Eu | 0x3C00u | 0x3E0000u;
bool line_like(uint32_t p) { return p == kPrimPointList || p == kPrimLineList || p == kPrimLineStrip || p == 0x12 || p == kPrimRectList; }

uint32_t stage_resource_base(AmdR600ProgramStage s) {
  constexpr uint32_t kBase[5] = {0, 160, 336, 160, 320};   // PS, VS, GS, ES (vertex stage range), FS
  return kBase[static_cast<uint32_t>(s) % 5];
}
uint32_t stage_sampler_base(AmdR600ProgramStage s) {
  constexpr uint32_t kBase[5] = {0, 18, 36, 18, 18};
  return kBase[static_cast<uint32_t>(s) % 5];
}

}  // namespace

const char* cmd_status_name(AmdR600CmdStatus status) {
  switch (status) {
    case AmdR600CmdStatus::Ok: return "ok";
    case AmdR600CmdStatus::BadArgument: return "bad argument";
    case AmdR600CmdStatus::NotOnThisChip: return "not on this chip";
    case AmdR600CmdStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

const AmdR600Pools& pools_of(const AmdR600Chip& chip) {
  switch (chip.family()) {
    case Family::R600: return kPoolR600;
    case Family::RV630:
    case Family::RV635: return kPoolRv630;
    case Family::RV670: return kPoolRv670;
    case Family::RV770: return kPoolRv770;
    case Family::RV730:
    case Family::RV740: return kPoolRv730;
    case Family::RV710: return kPoolRv710;
    default: return kPoolRv610;   // RV610, RV620, RS780, RS880
  }
}

AmdR600GuardBand guard_band(const AmdR600Viewport& vp, F discard_distance) {
  // 11.5: the integer box of the viewport, its centre t and half size s per axis; rasterizer range 16383.
  const F xe = f_add(vp.x, vp.width), ye = f_add(vp.y, vp.height);
  const F x0 = floor_f(min_f(vp.x, xe)), x1 = ceil_f(max_f(vp.x, xe));
  const F y0 = floor_f(min_f(vp.y, ye)), y1 = ceil_f(max_f(vp.y, ye));
  auto axis = [&](F lo, F hi, F* clip, F* disc) {
    const F t = f_mul(f_add(lo, hi), kF32Half);
    F s = f_sub(hi, t);
    s = f_is_zero(s) ? kF32Half : s;
    const F left = f_div(f_sub(kF32MinusRange, t), s), right = f_div(f_sub(kF32Range, t), s);
    *clip = min_f(left ^ 0x80000000u, right);
    *disc = min_f(f_add(kF32One, f_div(discard_distance, f_mul(kF32Two, s))), *clip);
  };
  AmdR600GuardBand g{};
  axis(y0, y1, &g.vert_clip, &g.vert_disc);
  axis(x0, x1, &g.horz_clip, &g.horz_disc);
  return g;
}

void sample_locations(uint32_t samples, uint32_t* word0, uint32_t* word1, uint32_t* max_distance) {
  struct P {
    int8_t x, y;
  };
  constexpr P k2[4] = {{-4, 4}, {4, -4}, {-4, 4}, {4, -4}};
  constexpr P k4[4] = {{-2, -2}, {2, 2}, {-6, 6}, {6, -6}};
  constexpr P k8a[4] = {{-1, 1}, {1, 5}, {3, -5}, {5, 3}};
  constexpr P k8b[4] = {{-7, -1}, {-3, -7}, {7, -3}, {-5, 7}};
  auto pack = [](const P* p) {
    uint32_t w = 0;
    for (uint32_t i = 0; i < 4; ++i) w |= ((static_cast<uint32_t>(p[i].x) & 0xF) | (static_cast<uint32_t>(p[i].y) & 0xF) << 4) << (8 * i);
    return w;
  };
  *word0 = samples == 2 ? pack(k2) : samples == 4 ? pack(k4) : samples == 8 ? pack(k8a) : 0;
  *word1 = samples == 8 ? pack(k8b) : 0;
  *max_distance = samples == 2 ? 4 : samples == 4 ? 6 : samples == 8 ? 7 : 0;
}

AmdR600CommandStream::AmdR600CommandStream(const AmdR600Chip& chip, allocators::IAllocator& allocator)
    : chip_(chip), words_(allocator), relocs_(allocator) {}

bool AmdR600CommandStream::fail(AmdR600CmdStatus status) {
  if (status_ == AmdR600CmdStatus::Ok) status_ = status;
  return false;
}

bool AmdR600CommandStream::reserve(uint64_t words) {
  if (!ok()) [[unlikely]] return false;
  const uint64_t have = words_.count();
  if (words > (uint64_t{1} << 32) - have) [[unlikely]] return fail(AmdR600CmdStatus::BadArgument);
  // Grow geometrically, only when needed, so that put() never allocates.
  if (have + words <= words_.capacity()) return true;
  if (!words_.reserve(have + words + (have >> 1) + 64)) [[unlikely]] return fail(AmdR600CmdStatus::OutOfMemory);
  return true;
}

bool AmdR600CommandStream::relocation(uint32_t handle) {
  uint32_t index = static_cast<uint32_t>(relocs_.count());
  for (uint64_t i = 0; i < relocs_.count(); ++i) {
    if (relocs_[i] == handle) {
      index = static_cast<uint32_t>(i);
      break;
    }
  }
  if (index == relocs_.count() && !relocs_.push_back(handle)) [[unlikely]] return fail(AmdR600CmdStatus::OutOfMemory);
  if (!reserve(2)) [[unlikely]] return false;
  put(pm4::type3(pm4::kNop, 1));
  put(index * 4);
  return true;
}

void AmdR600CommandStream::set_regs(uint32_t opcode, uint32_t base, uint32_t start, uint32_t end, uint32_t reg,
                                    ArrayView<const uint32_t> values) {
  if (!ok()) [[unlikely]] return;
  const uint64_t n = values.size();
  if (n == 0 || n > 0x3FFE || (reg & 3) != 0 || reg < start || reg >= end || n > (end - reg) / 4) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  if (!reserve(n + 2)) [[unlikely]] return;
  put(pm4::type3(opcode, static_cast<uint32_t>(n + 1)));
  put((reg - base) >> 2);
  for (uint32_t v : values) put(v);
}

void AmdR600CommandStream::config(uint32_t reg, ArrayView<const uint32_t> values) {
  set_regs(pm4::kSetConfigReg, kConfigBase, kConfigBase, kConfigEnd, reg, values);
}
void AmdR600CommandStream::context(uint32_t reg, ArrayView<const uint32_t> values) {
  set_regs(pkt::kPkt3SetContextReg, kContextBase, kContextBase, kContextEnd, reg, values);
}
void AmdR600CommandStream::ctl_const(uint32_t reg, ArrayView<const uint32_t> values) {
  set_regs(pkt::kPkt3SetCtlConst, kCtlConstBase, kCtlConstBase, kLoopConstBase, reg, values);
}
void AmdR600CommandStream::loop_const(uint32_t reg, uint32_t value) {
  set_regs(pkt::kPkt3SetLoopConst, kLoopConstBase, kLoopConstBase, kBoolConstBase, reg, ArrayView<const uint32_t>(&value, 1));
}
void AmdR600CommandStream::bool_const(uint32_t reg, uint32_t value) {
  set_regs(pkt::kPkt3SetBoolConst, kBoolConstBase, kBoolConstBase, 0x40000, reg, ArrayView<const uint32_t>(&value, 1));
}
void AmdR600CommandStream::event(uint32_t type, uint32_t index) {
  if (!reserve(2)) [[unlikely]] return;
  put(pm4::type3(pkt::kPkt3EventWrite, 1));
  put((type & 0x3F) | (index & 0xF) << 8);
}
void AmdR600CommandStream::wait_until(uint32_t bits) { config1(r6::kWaitUntil, bits); }

void AmdR600CommandStream::context_reloc(uint32_t reg, uint32_t value, uint32_t handle) {
  context1(reg, value);
  (void)relocation(handle);
}

// A packet with an address split over a low word and bits 7:0 of the next word, followed by its relocation.
void AmdR600CommandStream::split_address(uint32_t opcode, uint32_t pre_count, const uint32_t* pre, AmdR600BufferRef where,
                                         uint32_t high_bits, uint32_t post_count, const uint32_t* post) {
  if (!reserve(3 + pre_count + post_count)) [[unlikely]] return;
  if (where.offset >= (uint64_t{1} << 40)) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  put(pm4::type3(opcode, pre_count + 2 + post_count));
  for (uint32_t i = 0; i < pre_count; ++i) put(pre[i]);
  put(static_cast<uint32_t>(where.offset));
  put(static_cast<uint32_t>(where.offset >> 32) | high_bits);
  for (uint32_t i = 0; i < post_count; ++i) put(post[i]);
  (void)relocation(where.handle);
}

// --- 11.1 -----------------------------------------------------------------------------------------------------------------------
void AmdR600CommandStream::start_of_stream() {
  const bool r7 = chip_.r7xx();
  // 1, 2, 3.
  if (chip_.is(Family::R600)) {
    if (!reserve(2)) [[unlikely]] return;
    put(pm4::type3(pkt::kPkt3Start_3dCmdbuf, 1));
    put(0);
  }
  if (!reserve(3)) [[unlikely]] return;
  put(pm4::type3(pkt::kPkt3ContextControl, 2));
  put(0x80000000u);
  put(0x80000000u);
  event(pkt::kEventTypePsPartialFlush, 4);
  event(pkt::kEventTypePipelinestatStart, 0);
  // 4: SQ_CONFIG, then the four pool registers after SQ_GPR_RESOURCE_MGMT_1.
  const AmdR600Pools& p = pools_of(chip_);
  config1(r6::kSqConfig, r6::kSqConfig_VcEnable.place(chip_.has_vertex_cache()) | r6::kSqConfig_Dx9Consts.place(0) |
                             r6::kSqConfig_AluInstPreferVector.place(1) | r6::kSqConfig_PsPrio.place(0) |
                             r6::kSqConfig_VsPrio.place(1) | r6::kSqConfig_GsPrio.place(2) | r6::kSqConfig_EsPrio.place(3));
  const uint32_t pool[4] = {
      r6::kSqGprResourceMgmt_2_NumGsGprs.place(p.gs_gprs) | r6::kSqGprResourceMgmt_2_NumEsGprs.place(p.es_gprs),
      r6::kSqThreadResourceMgmt_NumPsThreads.place(p.ps_threads) | r6::kSqThreadResourceMgmt_NumVsThreads.place(p.vs_threads) |
          r6::kSqThreadResourceMgmt_NumGsThreads.place(p.gs_threads) | r6::kSqThreadResourceMgmt_NumEsThreads.place(p.es_threads),
      r6::kSqStackResourceMgmt_1_NumPsStackEntries.place(p.ps_stack) | r6::kSqStackResourceMgmt_1_NumVsStackEntries.place(p.vs_stack),
      r6::kSqStackResourceMgmt_2_NumGsStackEntries.place(p.gs_stack) | r6::kSqStackResourceMgmt_2_NumEsStackEntries.place(p.es_stack)};
  config(r6::kSqGprResourceMgmt_2, ArrayView<const uint32_t>(pool, 4));
  // 5, 6.
  config1(st::kVcEnhance, 0);
  if (r7) {
    context1(st::kVgtEnhance, 4);
    config1(st::kSqDynGprCntlPsFlushReq, 0x4000);
    config1(st::kDbDebug, 0);
    config1(st::kDbWatermarks, 0x00420204);
    context1(st::kSpiThreadGrouping, 0);
  } else {
    config1(st::kSqDynGprCntlPsFlushReq, 0);
    config1(st::kDbDebug, 0x82000000u);
    config1(st::kDbWatermarks, 0x01020204);
    context1(st::kSpiThreadGrouping, 1);
  }
  // 7.
  const uint32_t zeros[48] = {};
  for (const ZeroRun& run : kZeroRuns) context(run.reg, ArrayView<const uint32_t>(zeros, run.count));
  // 8 to 12.
  context1(st::kVgtReuseOff, 1);
  const uint32_t zero = 0;
  ctl_const(st::kSqVtxBaseVtxLoc, ArrayView<const uint32_t>(&zero, 1));
  context1(st::kPaScCliprectRule, 0xFFFF);
  if (r7) context1(st::kPaScEdgerule, 0xAAAAAAAAu);
  const uint32_t clrcmp[4] = {0x01000000, 0, 0xFF, 0xFFFFFFFFu};
  context(st::kCbClrcmpControl, ArrayView<const uint32_t>(clrcmp, 4));
  const uint32_t scissor[2] = {0, 8192u | 8192u << 16};
  context(st::kPaScScreenScissorTl, ArrayView<const uint32_t>(scissor, 2));
  context(st::kPaScGenericScissorTl, ArrayView<const uint32_t>(scissor, 2));
  context1(st::kSqVtxSemanticClear, 0xFFFFFFFFu);
  context1(st::kVgtMaxVtxIndx, 0xFFFFFFFFu);
  // 13: every R7xx chip has stream-out.
  if (r7) {
    context1(st::kSxMisc, 0);
    context1(st::kSxSurfaceSync, st::kSxSurfaceSync_SurfaceSyncMask.place(0xF));
  }
  // 14.
  loop_const(kLoopConstBase, 0x01000FFF);
  loop_const(kLoopConstBase + 0x80, 0x01000FFF);
  loop_const(kLoopConstBase + 0x100, 0x01000FFF);
}

void AmdR600CommandStream::gpr_split(uint32_t gs_gprs) {
  const AmdR600Pools& p = pools_of(chip_);
  uint32_t ps = p.ps_gprs, vs = p.vs_gprs, gs = p.gs_gprs, es = p.es_gprs;
  if (gs_gprs > gs) {
    // Each of PS and VS gives up what the GS and ES need beyond their own pool.
    const uint32_t extra = gs_gprs - gs;
    if (extra >= ps || extra >= vs) [[unlikely]] {
      (void)fail(AmdR600CmdStatus::BadArgument);
      return;
    }
    ps -= extra;
    vs -= extra;
    gs = gs_gprs;
    es = gs_gprs;
  }
  if (gs_gprs) wait_until(r6::kWaitUntil_Wait_3dIdleBit.place(1));
  config1(r6::kSqGprResourceMgmt_1, r6::kSqGprResourceMgmt_1_NumPsGprs.place(ps) | r6::kSqGprResourceMgmt_1_NumVsGprs.place(vs) |
                                        r6::kSqGprResourceMgmt_1_NumClauseTempGprs.place(p.temp_gprs));
  if (gs_gprs) {
    config1(r6::kSqGprResourceMgmt_2, r6::kSqGprResourceMgmt_2_NumGsGprs.place(gs) | r6::kSqGprResourceMgmt_2_NumEsGprs.place(es));
  }
}

void AmdR600CommandStream::end_of_stream() {
  if (streamout_active_) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);   // stream-out must be ended (its filled sizes stored) first
    return;
  }
  event(pkt::kEventTypePipelinestatStop, 0);
  if (!chip_.r7xx()) context1(st::kSxMisc, 0);
}

// --- 11.2 / 11.3 ----------------------------------------------------------------------------------------------------------------
void AmdR600CommandStream::colour_target(uint32_t n, const AmdR600ColourTarget& t) {
  if (!ok()) [[unlikely]] return;
  AmdR600ColourFormat f;
  const uint64_t slice = uint64_t{t.pitch} * t.height;
  const bool bad = n >= 8 || t.pitch == 0 || (t.pitch & 7) != 0 || t.height == 0 || (slice & 63) != 0 || t.pitch / 8 > 1024 ||
                   slice / 64 > (1u << 20) || t.first_slice > t.last_slice || t.last_slice >= 2048 || (t.buffer.offset & 0xFF) != 0 ||
                   (t.fmask && !t.cmask) || (t.cmask && (t.cmask_at.offset & 0xFF) != 0) || (t.fmask && (t.fmask_at.offset & 0xFF) != 0) ||
                   t.cmask_block_max >= 4096 || t.fmask_tile_max >= (1u << 20) || static_cast<uint32_t>(t.mode) == 3 ||
                   static_cast<uint32_t>(t.mode) > 4 || !colour_format(t.format, chip_.generation(), &f);
  if (bad) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  const uint32_t off = 4 * n;
  context_reloc(st::kCbColor0Base + off, static_cast<uint32_t>(t.buffer.offset >> 8), t.buffer.handle);
  context1(st::kCbColor0Size + off, st::kCbColor0Size_PitchTileMax.place(t.pitch / 8 - 1) |
                                        st::kCbColor0Size_SliceTileMax.place(static_cast<uint32_t>(slice / 64 - 1)));
  context1(st::kCbColor0View + off, st::kCbColor0View_SliceStart.place(t.first_slice) | st::kCbColor0View_SliceMax.place(t.last_slice));
  const uint32_t tile_mode = t.fmask ? 2u : t.cmask ? 1u : 0u;
  context_reloc(st::kCbColor0Info + off,
                f.info | st::kCbColor0Info_ArrayMode.place(static_cast<uint32_t>(t.mode)) | st::kCbColor0Info_TileMode.place(tile_mode),
                t.buffer.handle);
  // Without metadata the kernel points TILE and FRAG at the colour buffer (no relocation).
  if (t.cmask) context_reloc(st::kCbColor0Tile + off, static_cast<uint32_t>(t.cmask_at.offset >> 8), t.cmask_at.handle);
  else context1(st::kCbColor0Tile + off, 0);
  if (t.fmask) context_reloc(st::kCbColor0Frag + off, static_cast<uint32_t>(t.fmask_at.offset >> 8), t.fmask_at.handle);
  else context1(st::kCbColor0Frag + off, 0);
  context1(st::kCbColor0Mask + off, st::kCbColor0Mask_CmaskBlockMax.place(t.cmask_block_max) |
                                        st::kCbColor0Mask_FmaskTileMax.place(t.fmask_tile_max));
  base_updates_ |= 2u << n;
  bound_targets_ |= 1u << n;
  integer_targets_ = (integer_targets_ & ~(1u << n)) | (f.integer ? 1u << n : 0u);
}

void AmdR600CommandStream::colour_target_off(uint32_t n) {
  if (n >= 8) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  context1(st::kCbColor0Info + 4 * n, 0);   // COLOR_INVALID
  bound_targets_ &= ~(1u << n);
  integer_targets_ &= ~(1u << n);
}

void AmdR600CommandStream::depth_target(const AmdR600DepthTarget& t) {
  if (!ok()) [[unlikely]] return;
  AmdR600DepthFormat f;
  const uint64_t slice = uint64_t{t.pitch} * t.height;
  const bool bad = t.pitch == 0 || (t.pitch & 7) != 0 || t.height == 0 || (t.height & 7) != 0 || (slice & 63) != 0 ||
                   t.pitch / 8 > 1024 || slice / 64 > (1u << 20) || t.first_slice > t.last_slice || t.last_slice >= 2048 ||
                   (t.buffer.offset & 0xFF) != 0 || (t.htile && (t.htile_at.offset & 0xFF) != 0) ||
                   (t.mode != AmdR600ArrayMode::Tiled1DThin && t.mode != AmdR600ArrayMode::Tiled2DThin) || !depth_format(t.format, &f);
  if (bad) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  // R6xx: no HTILE above 7680 pixels in either dimension (section 16).
  const bool htile = t.htile && (chip_.r7xx() || (t.pitch <= 7680 && t.height <= 7680));
  context1(st::kDbDepthSize, st::kDbDepthSize_PitchTileMax.place(t.pitch / 8 - 1) |
                                 st::kDbDepthSize_SliceTileMax.place(static_cast<uint32_t>(slice / 64 - 1)));
  context1(st::kDbDepthView, st::kDbDepthView_SliceStart.place(t.first_slice) | st::kDbDepthView_SliceMax.place(t.last_slice));
  context_reloc(st::kDbDepthBase, static_cast<uint32_t>(t.buffer.offset >> 8), t.buffer.handle);
  context_reloc(st::kDbDepthInfo, st::kDbDepthInfo_ArrayMode.place(static_cast<uint32_t>(t.mode)) | st::kDbDepthInfo_Format.place(f.code) |
                                      st::kDbDepthInfo_TileSurfaceEnable.place(htile),
                t.buffer.handle);
  context1(st::kDbPrefetchLimit, t.height / 8 - 1);
  if (htile) {
    context1(st::kDbHtileSurface, st::kDbHtileSurface_HtileWidth.place(1) | st::kDbHtileSurface_HtileHeight.place(1) |
                                      st::kDbHtileSurface_FullCache.place(1));
    context_reloc(st::kDbHtileDataBase, static_cast<uint32_t>(t.htile_at.offset >> 8), t.htile_at.handle);
    context1(st::kDbDepthClear, t.clear_depth);
  }
  htile_bound_ = htile;
  base_updates_ |= 1;
}

void AmdR600CommandStream::depth_target_off() {
  context1(st::kDbDepthInfo, st::kDbDepthInfo_Format.place(st::kDbDepthInfo_DepthInvalid));
  htile_bound_ = false;
}

void AmdR600CommandStream::framebuffer(uint32_t width, uint32_t height, uint32_t colour_buffers) {
  if (width == 0 || height == 0 || width > 8192 || height > 8192 || colour_buffers > 8) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  const uint32_t scissor[2] = {st::kPaScWindowScissorTl_WindowOffsetDisable.place(1), width | height << 16};
  context(st::kPaScWindowScissorTl, ArrayView<const uint32_t>(scissor, 2));
  const uint32_t buffers = colour_buffers ? colour_buffers : 1;
  context1(st::kCbShaderControl, (1u << buffers) - 1);
  // CB_TARGET_MASK follows the bound targets: binding or unbinding them after blend() or pixel_inputs() must not leave the mask of
  // the previous set behind.
  emit_cb_misc();
  if (chip_.at_least(Family::RV610) && !chip_.r7xx() && base_updates_ != 0) {
    // Section 16: RV610 to RS880 pick up changed bases only with SURFACE_BASE_UPDATE.
    if (!reserve(2)) [[unlikely]] return;
    put(pm4::type3(pkt::kPkt3SurfaceBaseUpdate, 1));
    put(base_updates_);
  }
  base_updates_ = 0;
}

void AmdR600CommandStream::multisample(uint32_t samples, uint8_t sample_mask) {
  if (samples != 1 && samples != 2 && samples != 4 && samples != 8) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  uint32_t w0 = 0, w1 = 0, dist = 0;
  sample_locations(samples, &w0, &w1, &dist);
  if (samples > 1) {
    if (chip_.r7xx()) {
      context1(st::kPaScAaSampleLocsMctx, w0);
      if (samples == 8) context1(st::kPaScAaSampleLocs_8dWd1Mctx, w1);
    } else {
      const uint32_t reg = samples == 2 ? st::kPaScAaSampleLocs_2s : samples == 4 ? st::kPaScAaSampleLocs_2s + 4 : st::kPaScAaSampleLocs_2s + 8;
      config1(reg, w0);
      if (samples == 8) config1(reg + 4, w1);
    }
  }
  const uint32_t log2 = samples == 8 ? 3 : samples == 4 ? 2 : samples == 2 ? 1 : 0;
  context1(st::kPaScLineCntl, st::kPaScLineCntl_LastPixel.place(1) | st::kPaScLineCntl_ExpandLineWidth.place(samples > 1));
  context1(st::kPaScAaConfig, st::kPaScAaConfig_MsaaNumSamples.place(log2) | st::kPaScAaConfig_MaxSampleDist.place(dist));
  context1(st::kPaScAaMask, sample_mask * 0x01010101u);
  samples_ = samples;
  emit_db_misc();
  if (sc_mode_valid_ && chip_.is(Family::RV770)) emit_sc_mode();   // TILE_COVER_DISABLE follows the sample count
}

// --- 11.4 ---------------------------------------------------------------------------------------------------------------------
void AmdR600CommandStream::blend(const AmdR600BlendState& s) {
  if (!ok()) [[unlikely]] return;
  for (const AmdR600Blend& b : s.target) {
    if (b.colour_src > 0x14 || b.colour_dst > 0x14 || b.alpha_src > 0x14 || b.alpha_dst > 0x14 || b.colour_func > 4 || b.alpha_func > 4)
        [[unlikely]] {
      (void)fail(AmdR600CmdStatus::BadArgument);
      return;
    }
  }
  if (s.logic_op > 0xF) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  auto control = [](const AmdR600Blend& b) {
    // Min and max take factors ONE (11.4).
    const bool cminmax = b.colour_func == 2 || b.colour_func == 3, aminmax = b.alpha_func == 2 || b.alpha_func == 3;
    return st::kCbBlendControl_ColorSrcblend.place(cminmax ? 1u : b.colour_src) | st::kCbBlendControl_ColorCombFcn.place(b.colour_func) |
           st::kCbBlendControl_ColorDestblend.place(cminmax ? 1u : b.colour_dst) |
           st::kCbBlendControl_SeparateAlphaBlend.place(b.separate_alpha) |
           st::kCbBlendControl_AlphaSrcblend.place(aminmax ? 1u : b.alpha_src) | st::kCbBlendControl_AlphaCombFcn.place(b.alpha_func) |
           st::kCbBlendControl_AlphaDestblend.place(aminmax ? 1u : b.alpha_dst);
  };
  uint32_t enable = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    const AmdR600Blend& b = s.independent ? s.target[i] : s.target[0];
    enable |= b.enable ? 1u << i : 0u;
  }
  const bool r600 = chip_.is(Family::R600);
  if (r600) {
    context1(st::kCbBlendControl, control(s.target[0]));
  } else {
    uint32_t regs[8];
    for (uint32_t i = 0; i < 8; ++i) regs[i] = control(s.independent ? s.target[i] : s.target[0]);
    context(st::kCbBlend0Control, ArrayView<const uint32_t>(regs, 8));
  }
  const uint32_t rop = s.logic_op_enable ? (s.logic_op | s.logic_op << 4) : 0xCC;
  blend_control_ = st::kCbColorControl_TargetBlendEnable.place(enable) | st::kCbColorControl_PerMrtBlend.place(!r600 && s.independent) |
                   st::kCbColorControl_Rop3.place(rop) | st::kCbColorControl_MultiwriteEnable.place(s.multiwrite);
  colour_mask_ = s.colour_mask;
  context(st::kCbBlendRed, ArrayView<const uint32_t>(s.constant, 4));
  uint32_t a2m = st::kDbAlphaToMask_AlphaToMaskEnable.place(s.alpha_to_coverage);
  if (s.alpha_to_coverage_dither) {
    a2m |= chip_.r7xx() ? (st::kDbAlphaToMask_AlphaToMaskOffset0.place(3) | st::kDbAlphaToMask_AlphaToMaskOffset1.place(1) |
                           st::kDbAlphaToMask_AlphaToMaskOffset2.place(0) | st::kDbAlphaToMask_AlphaToMaskOffset3.place(2) |
                           st::kDbAlphaToMask_OffsetRound.place(1))
                        : (st::kDbAlphaToMask_AlphaToMaskOffset0.place(3) | st::kDbAlphaToMask_AlphaToMaskOffset1.place(1) |
                           st::kDbAlphaToMask_AlphaToMaskOffset2.place(1) | st::kDbAlphaToMask_AlphaToMaskOffset3.place(3));
  } else {
    a2m |= st::kDbAlphaToMask_AlphaToMaskOffset0.place(2) | st::kDbAlphaToMask_AlphaToMaskOffset1.place(2) |
           st::kDbAlphaToMask_AlphaToMaskOffset2.place(2) | st::kDbAlphaToMask_AlphaToMaskOffset3.place(2);
  }
  context1(st::kDbAlphaToMask, a2m);
  emit_cb_misc();
}

void AmdR600CommandStream::emit_sc_mode() {
  // Section 16: RV770 with 8x MSAA and per-sample shading also needs TILE_COVER_DISABLE.
  const bool tile_cover_off = chip_.is(Family::RV770) && samples_ == 8 && sample_shading_;
  context1(st::kPaScModeCntl, sc_mode_ | st::kPaScModeCntl_TileCoverDisable.place(tile_cover_off));
}

void AmdR600CommandStream::emit_cb_misc() {
  // CB_TARGET_MASK: the colour mask of the targets bound and exported; SPECIAL_OP DISABLE when nothing is written.
  uint32_t bound = 0;
  for (uint32_t i = 0; i < 8; ++i) bound |= (bound_targets_ >> i & 1) ? 0xFu << (4 * i) : 0u;
  const uint32_t target = colour_mask_ & bound & shader_mask_;
  cb_target_mask_ = cb_special_active_ ? cb_special_target_ : target;
  const uint32_t special = cb_special_active_ ? cb_special_op_
                           : target           ? st::kCbColorControl_SpecialNormal
                                              : st::kCbColorControl_SpecialDisable;
  cb_color_control_ = blend_control_ | st::kCbColorControl_SpecialOp.place(special);
  context1(st::kCbColorControl, cb_color_control_);
  const uint32_t masks[2] = {cb_target_mask_, cb_special_active_ ? cb_special_shader_ : shader_mask_};
  context(st::kCbTargetMask, ArrayView<const uint32_t>(masks, 2));
}

void AmdR600CommandStream::depth_stencil(const AmdR600DepthStencilState& s, const AmdR600PixelShaderOutputs& ps, bool htile_bound,
                                         bool integer_target) {
  if (!ok()) [[unlikely]] return;
  const AmdR600StencilFace& f = s.front;
  const AmdR600StencilFace& b = s.two_sided ? s.back : s.front;
  if (s.depth_func > 7 || s.alpha_func > 7 || f.func > 7 || f.fail > 7 || f.zpass > 7 || f.zfail > 7 || b.func > 7 || b.fail > 7 ||
      b.zpass > 7 || b.zfail > 7) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  context1(st::kDbDepthControl,
           st::kDbDepthControl_ZEnable.place(s.depth_test) | st::kDbDepthControl_ZWriteEnable.place(s.depth_write) |
               st::kDbDepthControl_Zfunc.place(s.depth_func) | st::kDbDepthControl_StencilEnable.place(s.stencil) |
               st::kDbDepthControl_BackfaceEnable.place(s.stencil && s.two_sided) | st::kDbDepthControl_Stencilfunc.place(f.func) |
               st::kDbDepthControl_Stencilfail.place(f.fail) | st::kDbDepthControl_Stencilzpass.place(f.zpass) |
               st::kDbDepthControl_Stencilzfail.place(f.zfail) | st::kDbDepthControl_StencilfuncBf.place(b.func) |
               st::kDbDepthControl_StencilfailBf.place(b.fail) | st::kDbDepthControl_StencilzpassBf.place(b.zpass) |
               st::kDbDepthControl_StencilzfailBf.place(b.zfail));
  auto refmask = [](const AmdR600StencilFace& x) {
    return st::kDbStencilrefmask_Stencilref.place(x.ref) | st::kDbStencilrefmask_Stencilmask.place(x.read_mask) |
           st::kDbStencilrefmask_Stencilwritemask.place(x.write_mask);
  };
  const uint32_t refs[2] = {refmask(f), refmask(b)};
  context(st::kDbStencilrefmask, ArrayView<const uint32_t>(refs, 2));
  // Alpha test: bypassed where the bound target exports in a mode the test cannot use (integer formats).
  context1(st::kSxAlphaTestControl, st::kSxAlphaTestControl_AlphaFunc.place(s.alpha_func) |
                                        st::kSxAlphaTestControl_AlphaTestEnable.place(s.alpha_test) |
                                        st::kSxAlphaTestControl_AlphaTestBypass.place(integer_target));
  context1(st::kSxAlphaRef, s.alpha_ref);
  const bool late = s.alpha_test || ps.kills || ps.exports_depth || ps.exports_stencil || ps.exports_mask;
  context1(st::kDbShaderControl, st::kDbShaderControl_ZExportEnable.place(ps.exports_depth) |
                                     st::kDbShaderControl_StencilRefExportEnable.place(ps.exports_stencil) |
                                     st::kDbShaderControl_MaskExportEnable.place(ps.exports_mask) |
                                     st::kDbShaderControl_KillEnable.place(ps.kills) |
                                     st::kDbShaderControl_CoverageToMaskEnable.place(ps.coverage_to_mask) |
                                     st::kDbShaderControl_ZOrder.place(late ? st::kDbShaderControl_LateZ
                                                                            : st::kDbShaderControl_EarlyZThenLateZ));
  alpha_test_ = s.alpha_test;
  htile_bound_ = htile_bound;
  emit_db_misc();
}

void AmdR600CommandStream::occlusion_counting(bool active, bool precise) {
  occlusion_active_ = active;
  occlusion_precise_ = precise;
  emit_db_misc();
}

void AmdR600CommandStream::emit_db_misc() {
  // DB_RENDER_CONTROL (11.4): z-pass counting only while an occlusion query runs; R7xx precise counts and conservative z export.
  uint32_t control = st::kDbRenderControl_ZpassIncrementDisable.place(!occlusion_active_);
  if (chip_.r7xx()) {
    control |= st::kDbRenderControl_R700PerfectZpassCounts.place(occlusion_active_ && occlusion_precise_) |
               st::kDbRenderControl_ConservativeZExport.place(st::kDbRenderControl_ExportAnyZ);
  }
  // DB_RENDER_OVERRIDE: HiS off; HiZ off without HTILE, on R6xx with MSAA (section 16); shader z order with alpha test and HTILE;
  // no cull of no-op tiles while counting; RV770 8x MSAA limits the tiles in the DTT to 6.
  constexpr uint32_t kForceDisable = 2;
  control |= db_special_control_;
  const bool hiz_off = !htile_bound_ || (!chip_.r7xx() && samples_ > 1) || db_special_hiz_off_;
  uint32_t override_ = st::kDbRenderOverride_ForceHisEnable0.place(kForceDisable) |
                       st::kDbRenderOverride_ForceHisEnable1.place(kForceDisable) |
                       st::kDbRenderOverride_ForceHizEnable.place(hiz_off ? kForceDisable : 0) |
                       st::kDbRenderOverride_ForceShaderZOrder.place(alpha_test_ && htile_bound_) |
                       st::kDbRenderOverride_NoopCullDisable.place(occlusion_active_);
  if (chip_.is(Family::RV770) && samples_ == 8) override_ |= st::kDbRenderOverride_MaxTilesInDtt.place(6);
  override_ |= db_special_override_;
  const uint32_t regs[2] = {control, override_};
  context(st::kDbRenderControl, ArrayView<const uint32_t>(regs, 2));
}

// --- 11.5 ---------------------------------------------------------------------------------------------------------------------
void AmdR600CommandStream::rasterizer(const AmdR600RasterState& s, uint32_t depth_bits, bool depth_float) {
  if (!ok()) [[unlikely]] return;
  if (s.fill_front > 2 || s.fill_back > 2 || s.clip_plane_enable > 0x3F || s.stipple_repeat == 0 ||
      (depth_bits != 16 && depth_bits != 24 && depth_bits != 32 && depth_bits != 0)) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  const bool polymode = s.fill_front != 2 || s.fill_back != 2;
  su_sc_mode_ = st::kPaSuScModeCntl_CullFront.place(s.cull == AmdR600Cull::Front || s.cull == AmdR600Cull::Both) |
                st::kPaSuScModeCntl_CullBack.place(s.cull == AmdR600Cull::Back || s.cull == AmdR600Cull::Both) |
                st::kPaSuScModeCntl_Face.place(s.front_cw) | st::kPaSuScModeCntl_PolyMode.place(polymode) |
                st::kPaSuScModeCntl_PolymodeFrontPtype.place(s.fill_front) | st::kPaSuScModeCntl_PolymodeBackPtype.place(s.fill_back) |
                st::kPaSuScModeCntl_PolyOffsetFrontEnable.place(s.offset_fill) |
                st::kPaSuScModeCntl_PolyOffsetBackEnable.place(s.offset_fill) |
                st::kPaSuScModeCntl_PolyOffsetParaEnable.place(s.offset_point || s.offset_line) |
                st::kPaSuScModeCntl_ProvokingVtxLast.place(s.provoking_last);
  // R6xx re-emits it with every draw (section 16); R7xx keeps it with the rasterizer state.
  if (chip_.r7xx()) context1(st::kPaSuScModeCntl, su_sc_mode_);
  const uint32_t half = fixed_12_4_half(s.point_size);
  const uint32_t points[3] = {st::kPaSuPointSize_Height.place(half) | st::kPaSuPointSize_Width.place(half),
                              st::kPaSuPointMinmax_MinSize.place(fixed_12_4_half(s.point_min)) |
                                  st::kPaSuPointMinmax_MaxSize.place(fixed_12_4_half(s.point_max)),
                              st::kPaSuLineCntl_Width.place(fixed_12_4_half(s.line_width))};
  context(st::kPaSuPointSize, ArrayView<const uint32_t>(points, 3));
  context1(st::kSpiInterpControl_0, st::kSpiInterpControl_0_FlatShadeEna.place(s.flat_shade) |
                                        st::kSpiInterpControl_0_PntSpriteEna.place(s.point_sprite) |
                                        st::kSpiInterpControl_0_PntSpriteOvrdX.place(2) | st::kSpiInterpControl_0_PntSpriteOvrdY.place(3) |
                                        st::kSpiInterpControl_0_PntSpriteOvrdZ.place(0) | st::kSpiInterpControl_0_PntSpriteOvrdW.place(1) |
                                        st::kSpiInterpControl_0_PntSpriteTop_1.place(s.sprite_upper_left));
  uint32_t sc_mode = st::kPaScModeCntl_MsaaEnable.place(s.multisample) | st::kPaScModeCntl_LineStippleEnable.place(s.line_stipple) |
                     st::kPaScModeCntl_ForceEovCntdwnEnable.place(1);
  sc_mode |= chip_.r7xx() ? (st::kPaScModeCntl_ForceEovRezEnable.place(1) | st::kPaScModeCntl_R700ZmmLineOffset.place(1) |
                             st::kPaScModeCntl_R700VportScissorEnable.place(1))
                          : st::kPaScModeCntl_WalkAlign8PrimFitsSt.place(1);
  sc_mode_ = sc_mode;
  sample_shading_ = s.sample_shading;
  sc_mode_valid_ = true;
  emit_sc_mode();
  stipple_ = s.line_stipple ? (st::kPaScLineStipple_LinePattern.place(s.stipple_pattern) |
                               st::kPaScLineStipple_RepeatCount.place(s.stipple_repeat - 1u))
                            : 0;
  stipple_enabled_ = s.line_stipple;
  context1(st::kPaSuVtxCntl, st::kPaSuVtxCntl_PixCenterHalf.place(1) | st::kPaSuVtxCntl_RoundMode.place(st::kPaSuVtxCntl_XRoundToEven) |
                                 st::kPaSuVtxCntl_QuantMode.place(st::kPaSuVtxCntl_X_1_256th));
  context1(st::kPaClClipCntl, s.clip_plane_enable | st::kPaClClipCntl_DxClipSpaceDef.place(s.clip_halfz) |
                                  st::kPaClClipCntl_ZclipNearDisable.place(s.depth_clamp) |
                                  st::kPaClClipCntl_ZclipFarDisable.place(s.depth_clamp) |
                                  st::kPaClClipCntl_DxLinearAttrClipEna.place(1) |
                                  st::kPaClClipCntl_DxRasterizationKill.place(chip_.r7xx() && s.rasterizer_discard));
  if (!chip_.r7xx()) context1(st::kSxMisc, st::kSxMisc_Multipass.place(s.rasterizer_discard));
  context1(st::kPaClVteCntl, st::kPaClVteCntl_VtxW0Fmt.place(1) | st::kPaClVteCntl_VportXScaleEna.place(1) |
                                 st::kPaClVteCntl_VportXOffsetEna.place(1) | st::kPaClVteCntl_VportYScaleEna.place(1) |
                                 st::kPaClVteCntl_VportYOffsetEna.place(1) | st::kPaClVteCntl_VportZScaleEna.place(1) |
                                 st::kPaClVteCntl_VportZOffsetEna.place(1));
  // Polygon offset (11.5): scale * 16; units * 2 (24-bit), * 4 (16-bit), unchanged for float depth.
  const F units = depth_float ? s.offset_units : f_mul(s.offset_units, depth_bits == 16 ? kF32Four : kF32Two);
  const F scale = f_mul(s.offset_scale, kF32Sixteen);
  const uint32_t neg_bits = depth_float ? static_cast<uint32_t>(-23) & 0xFF : depth_bits == 16 ? static_cast<uint32_t>(-16) & 0xFF
                                                                                               : static_cast<uint32_t>(-24) & 0xFF;
  const uint32_t offset[6] = {st::kPaSuPolyOffsetDbFmtCntl_PolyOffsetNegNumDbBits.place(neg_bits) |
                                  st::kPaSuPolyOffsetDbFmtCntl_PolyOffsetDbIsFloatFmt.place(depth_float),
                              s.offset_clamp, scale, units, scale, units};
  context(st::kPaSuPolyOffsetDbFmtCntl, ArrayView<const uint32_t>(offset, 6));
  clip_halfz_ = s.clip_halfz;
}

void AmdR600CommandStream::viewports(ArrayView<const AmdR600Viewport> vps, ArrayView<const AmdR600Scissor> scissors, bool scissor_enable) {
  if (!ok()) [[unlikely]] return;
  if (vps.size() == 0 || vps.size() > 16 || (scissor_enable && scissors.size() < vps.size())) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  F bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
  for (uint64_t n = 0; n < vps.size(); ++n) {
    const AmdR600Viewport& v = vps[n];
    const F range = f_sub(v.max_depth, v.min_depth);
    const F zscale = clip_halfz_ ? range : f_mul(range, kF32Half);
    const F zoffset = clip_halfz_ ? v.min_depth : f_mul(f_add(v.max_depth, v.min_depth), kF32Half);
    const F hw = f_mul(v.width, kF32Half), hh = f_mul(v.height, kF32Half);
    const uint32_t vp[6] = {hw, f_add(v.x, hw), hh, f_add(v.y, hh), zscale, zoffset};
    context(st::kPaClVportXscale_0 + 24 * static_cast<uint32_t>(n), ArrayView<const uint32_t>(vp, 6));
    const uint32_t z[2] = {min_f(v.min_depth, v.max_depth), max_f(v.min_depth, v.max_depth)};
    context(st::kPaScVportZmin_0 + 8 * static_cast<uint32_t>(n), ArrayView<const uint32_t>(z, 2));
    // The scissor: the application's, or the viewport's box; at most 8192.
    const F xe = f_add(v.x, v.width), ye = f_add(v.y, v.height);
    const F x0 = floor_f(min_f(v.x, xe)), x1 = ceil_f(max_f(v.x, xe));
    const F y0 = floor_f(min_f(v.y, ye)), y1 = ceil_f(max_f(v.y, ye));
    auto coord = [](F c) {
      const uint32_t u = f_to_ufixed(c, 32, 0);
      return u > 8192 ? 8192u : u;
    };
    uint32_t sx0 = coord(x0), sy0 = coord(y0), sx1 = coord(x1), sy1 = coord(y1);
    sx1 = sx1 < sx0 ? sx0 : sx1;
    sy1 = sy1 < sy0 ? sy0 : sy1;
    if (scissor_enable) {
      const AmdR600Scissor& s = scissors[n];
      const uint32_t ex = s.x + s.width < s.x ? 8192 : s.x + s.width, ey = s.y + s.height < s.y ? 8192 : s.y + s.height;
      sx0 = s.x > 8192 ? 8192 : s.x;
      sy0 = s.y > 8192 ? 8192 : s.y;
      sx1 = ex > 8192 ? 8192 : ex;
      sy1 = ey > 8192 ? 8192 : ey;
    }
    const uint32_t sc[2] = {sx0 | sy0 << 16 | st::kPaScGenericScissorTl_WindowOffsetDisable.place(1), sx1 | sy1 << 16};
    context(st::kPaScVportScissor_0Tl + 8 * static_cast<uint32_t>(n), ArrayView<const uint32_t>(sc, 2));
    bx0 = n == 0 ? x0 : min_f(bx0, x0);
    by0 = n == 0 ? y0 : min_f(by0, y0);
    bx1 = n == 0 ? x1 : max_f(bx1, x1);
    by1 = n == 0 ? y1 : max_f(by1, y1);
  }
  guard_viewport_.x = bx0;
  guard_viewport_.y = by0;
  guard_viewport_.width = f_sub(bx1, bx0);
  guard_viewport_.height = f_sub(by1, by0);
  guard_valid_ = true;
  emit_guard_band();
}

void AmdR600CommandStream::emit_guard_band() {
  if (!guard_valid_) return;
  const AmdR600GuardBand g = guard_band(guard_viewport_, discard_distance_);
  const uint32_t regs[4] = {g.vert_clip, g.vert_disc, g.horz_clip, g.horz_disc};
  context(st::kPaClGbVertClipAdj, ArrayView<const uint32_t>(regs, 4));
}

void AmdR600CommandStream::guard_band_primitive(uint32_t primitive, F line_width, F point_size) {
  // 11.5 step 4: the discard distance is raised (never lowered) past a watermark that saturates at 6; rectangles leave it alone.
  if (primitive == kPrimRectList) return;
  F value = kF32Zero;
  if (primitive == kPrimPointList) value = point_size;
  else if (primitive == kPrimLineList || primitive == kPrimLineStrip || primitive == 0x12) value = line_width;
  if (f_less(discard_watermark_, value)) {
    discard_watermark_ = min_f(value, kF32Six);
    discard_distance_ = max_f(discard_distance_, value);
    emit_guard_band();
  }
}

void AmdR600CommandStream::clip_planes(ArrayView<const F> planes) {
  if (planes.size() % 4 != 0 || planes.size() > 24) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  if (planes.size() == 0) return;
  context(st::kPaClUcp0X, planes);
}

// --- 11.6 / 11.7 ----------------------------------------------------------------------------------------------------------------
void AmdR600CommandStream::shader(AmdR600ProgramStage stage, AmdR600BufferRef program, const AmdR600ProgramInfo& info) {
  constexpr uint32_t kStart[5] = {st::kSqPgmStartPs, st::kSqPgmStartVs, st::kSqPgmStartGs, st::kSqPgmStartEs, st::kSqPgmStartFs};
  constexpr uint32_t kResources[5] = {st::kSqPgmResourcesPs, st::kSqPgmResourcesVs, st::kSqPgmResourcesGs, st::kSqPgmResourcesEs,
                                      st::kSqPgmResourcesFs};
  const uint32_t s = static_cast<uint32_t>(stage);
  if (s > 4 || (program.offset & 0xFF) != 0 || program.offset >= (uint64_t{1} << 40)) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);   // programs start on 256-byte boundaries (11.6)
    return;
  }
  context_reloc(kStart[s], static_cast<uint32_t>(program.offset >> 8), program.handle);
  context1(kResources[s], info.resources);
  if (stage == AmdR600ProgramStage::Geometry) geometry_bound_ = true;
}

uint32_t gsvs_itemsize_rounded(const AmdR600Chip& chip, uint32_t words) {
  const uint32_t align = chip.is(Family::RV610) ? 32u
                         : (chip.is(Family::R600) || chip.is(Family::RV630) || chip.is(Family::RV670) || chip.is(Family::RV620) ||
                            chip.is(Family::RV635))
                             ? 16u
                             : 1u;
  return words > 0xFFFFFFFFu - (align - 1) ? 0xFFFFFFFFu & ~(align - 1) : (words + align - 1) & ~(align - 1);
}

void AmdR600CommandStream::geometry(const AmdR600GeometryState& g) {
  if (!ok()) [[unlikely]] return;
  const uint32_t gsvs = g.enabled ? gsvs_itemsize_rounded(chip_, g.gsvs_itemsize) : 0;
  const uint32_t item_limit = st::kSqGsvsRingItemsize_Itemsize.mask();
  if (g.enabled && (g.max_vertices == 0 || g.max_vertices > 1024 || g.output_primitive > 2 || g.vertex_itemsize > item_limit ||
                    g.esgs_itemsize > item_limit || gsvs > item_limit)) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  if (g.enabled) {
    const uint32_t cut = g.max_vertices <= 128   ? st::kVgtGsMode_GsCut_128
                         : g.max_vertices <= 256 ? st::kVgtGsMode_GsCut_256
                         : g.max_vertices <= 512 ? st::kVgtGsMode_GsCut_512
                                                 : st::kVgtGsMode_GsCut_1024;
    context1(st::kVgtGsMode, st::kVgtGsMode_Mode.place(st::kVgtGsMode_GsScenarioG) | st::kVgtGsMode_CutMode.place(cut));
    context1(st::kVgtGsOutPrimType, st::kVgtGsOutPrimType_OutprimType.place(g.output_primitive));
    context1(st::kVgtVtxCntEn, st::kVgtVtxCntEn_VtxCntEn.place(1));
    if (chip_.r7xx()) context1(st::kVgtGsMaxVertOut, st::kVgtGsMaxVertOut_MaxVertOut.place(g.max_vertices));
    config1(st::kVgtGsPerEs, 0x80);
    config1(st::kVgtEsPerGs, 0x100);
    config1(st::kVgtGsPerVs, 2);
  } else {
    context1(st::kVgtGsMode, st::kVgtGsMode_Mode.place(st::kVgtGsMode_GsOff));
    context1(st::kVgtVtxCntEn, 0);
  }
  context1(st::kSqEsgsRingItemsize, g.enabled ? g.esgs_itemsize : 0);
  context1(st::kSqGsvsRingItemsize, gsvs);
  context1(st::kSqGsVertItemsize, g.enabled ? g.vertex_itemsize : 0);
  context1(st::kVgtPrimitiveidEn, st::kVgtPrimitiveidEn_PrimitiveidEn.place(g.primitive_id));
  geometry_bound_ = g.enabled;
}

void AmdR600CommandStream::geometry_rings(AmdR600BufferRef esgs, uint64_t esgs_bytes, AmdR600BufferRef gsvs, uint64_t gsvs_bytes) {
  if (!ok()) [[unlikely]] return;
  auto bad = [](AmdR600BufferRef b, uint64_t bytes) {
    return (b.offset & 0xFF) != 0 || b.offset >= (uint64_t{1} << 40) || bytes == 0 || (bytes & 0xFF) != 0 || (bytes >> 8) > 0xFFFFFFFFu;
  };
  if (bad(esgs, esgs_bytes) || bad(gsvs, gsvs_bytes)) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  wait_until(r6::kWaitUntil_Wait_3dIdleBit.place(1));
  event(pkt::kEventTypeVgtFlush, 0);
  config1(st::kSqEsgsRingBase, static_cast<uint32_t>(esgs.offset >> 8));
  (void)relocation(esgs.handle);
  config1(st::kSqEsgsRingSize, static_cast<uint32_t>(esgs_bytes >> 8));
  config1(st::kSqGsvsRingBase, static_cast<uint32_t>(gsvs.offset >> 8));
  (void)relocation(gsvs.handle);
  config1(st::kSqGsvsRingSize, static_cast<uint32_t>(gsvs_bytes >> 8));
  wait_until(r6::kWaitUntil_Wait_3dIdleBit.place(1));
  event(pkt::kEventTypeVgtFlush, 0);
}

void AmdR600CommandStream::pixel_inputs(const AmdR600PixelInputs& in, uint32_t colour_exports, bool exports_depth) {
  if (in.count > 32 || colour_exports > 8 || in.position_gpr > 31 || in.front_face_gpr > 31) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  uint32_t cntl[32];
  for (uint32_t i = 0; i < in.count; ++i) {
    cntl[i] = st::kSpiPsInputCntl_0_Semantic.place(in.semantic[i]) | st::kSpiPsInputCntl_0_FlatShade.place(in.flat[i]);
  }
  if (in.count) context(st::kSpiPsInputCntl_0, ArrayView<const uint32_t>(cntl, in.count));
  const uint32_t control[2] = {
      st::kSpiPsInControl_0_NumInterp.place(in.count) | st::kSpiPsInControl_0_PerspGradientEna.place(in.count != 0) |
          st::kSpiPsInControl_0_PositionEna.place(in.position) | st::kSpiPsInControl_0_PositionAddr.place(in.position_gpr),
      st::kSpiPsInControl_1_FrontFaceEna.place(in.front_face) | st::kSpiPsInControl_1_FrontFaceAddr.place(in.front_face_gpr)};
  context(st::kSpiPsInControl_0, ArrayView<const uint32_t>(control, 2));
  // A shader that exports nothing writes 2 (one dummy colour export).
  const uint32_t exports = colour_exports == 0 && !exports_depth
                               ? 2u
                               : st::kSqPgmExportsPs_ExportColors.place(colour_exports) | st::kSqPgmExportsPs_ExportZ.place(exports_depth);
  context1(st::kSqPgmExportsPs, exports);
  shader_mask_ = colour_exports >= 8 ? 0xFFFFFFFFu : (1u << (4 * colour_exports)) - 1;
  emit_cb_misc();
}

void AmdR600CommandStream::vertex_outputs(ArrayView<const uint8_t> semantics, uint32_t vs_out_cntl) {
  if (semantics.size() > 32) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  uint32_t ids[10] = {};
  for (uint64_t i = 0; i < semantics.size(); ++i) ids[i / 4] |= uint32_t{semantics[i]} << (8 * (i % 4));
  context(st::kSpiVsOutId_0, ArrayView<const uint32_t>(ids, 10));
  const uint32_t count = semantics.size() ? static_cast<uint32_t>(semantics.size()) - 1 : 0;
  context1(st::kSpiVsOutConfig, st::kSpiVsOutConfig_VsExportCount.place(count));
  context1(st::kPaClVsOutCntl, vs_out_cntl);
}

void AmdR600CommandStream::vertex_buffer(uint32_t slot, AmdR600BufferRef buffer, uint32_t bytes, uint32_t stride) {
  // Fetch-shader buffers live in the FS range, 320 + slot (11.7).
  if (slot >= 16 || bytes == 0 || stride > 2047 || buffer.offset >= (uint64_t{1} << 40)) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  if (!reserve(9)) [[unlikely]] return;
  put(pm4::type3(pkt::kPkt3SetResource, 8));
  put((320 + slot) * 7);
  put(static_cast<uint32_t>(buffer.offset));
  put(bytes - 1);
  put(static_cast<uint32_t>(buffer.offset >> 32) | st::kSqVtxConstantWord2_0_Stride.place(stride));
  put(0);
  put(0);
  put(0);
  put(st::kSqTexResourceWord6_0_Type.place(st::kSqTexResourceWord6_0_SqTexVtxValidBuffer));
  (void)relocation(buffer.handle);
}

void AmdR600CommandStream::constant_buffer(AmdR600ProgramStage stage, uint32_t n, AmdR600BufferRef buffer, uint32_t bytes) {
  const uint32_t s = static_cast<uint32_t>(stage);
  if (s > 2 || n >= 16 || bytes == 0 || (buffer.offset & 0xFF) != 0 || buffer.offset >= (uint64_t{1} << 40)) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  // Size in 256-byte units, rounded up; the cache base >> 8 with relocation (11.7). PS, VS, GS blocks 0x40 bytes apart.
  context1(0x28140 + 0x40 * s + 4 * n, (bytes + 255) / 256);
  context_reloc(r6::kSqAluConstCachePs_0 + 0x40 * s + 4 * n, static_cast<uint32_t>(buffer.offset >> 8), buffer.handle);
}

void AmdR600CommandStream::texture(AmdR600ProgramStage stage, uint32_t slot, const AmdR600TextureView& v) {
  if (!ok()) [[unlikely]] return;
  AmdR600TextureFormat f;
  bool have = false;
  if (format_row(v.format).depth_stencil && v.format < kFormatCount) {
    have = depth_texture_format(v.format, v.stencil ? AmdR600DepthAspect::Stencil : AmdR600DepthAspect::Depth, &f);
    if (have) {
      // The depth view's selects composed with the view swizzle.
      uint8_t sel[4];
      const uint8_t first = static_cast<uint8_t>(st::kSqTexResourceWord4_0_DstSelX.take(f.word4));
      const uint8_t base[4] = {first, first, first, first};
      compose_swizzle(base, v.swizzle, sel);
      f.word4 = (f.word4 & ~(0xFFFu << 16)) | st::kSqTexResourceWord4_0_DstSelX.place(sel[0]) |
                st::kSqTexResourceWord4_0_DstSelY.place(sel[1]) | st::kSqTexResourceWord4_0_DstSelZ.place(sel[2]) |
                st::kSqTexResourceWord4_0_DstSelW.place(sel[3]);
    }
  } else {
    have = texture_format(v.format, v.swizzle, &f);
  }
  const uint32_t base = stage_resource_base(stage);
  const bool bad = !have || slot >= 160 || base + slot >= (stage == AmdR600ProgramStage::Fetch ? 336u : base + 160u) || v.dim > 7 ||
                   v.pitch == 0 || (v.pitch & 7) != 0 || v.pitch / 8 > 2048 || v.width == 0 || v.width > 8192 || v.height == 0 ||
                   v.height > 8192 || v.depth == 0 || v.depth > 8192 || v.last_level > 15 || v.base_level > v.last_level ||
                   v.first_layer > v.last_layer || v.last_layer >= 8192 || (v.base.offset & 0xFF) != 0 ||
                   (v.mips.offset & 0xFF) != 0 || static_cast<uint32_t>(v.mode) == 3 || static_cast<uint32_t>(v.mode) > 4;
  if (bad) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  if (!reserve(9)) [[unlikely]] return;
  put(pm4::type3(pkt::kPkt3SetResource, 8));
  put((base + slot) * 7);
  put(st::kSqTexResourceWord0_0_Dim.place(v.dim) | st::kSqTexResourceWord0_0_TileMode.place(static_cast<uint32_t>(v.mode)) |
      st::kSqTexResourceWord0_0_TileType.place(v.depth_tile) | st::kSqTexResourceWord0_0_Pitch.place(v.pitch / 8 - 1) |
      st::kSqTexResourceWord0_0_TexWidth.place(v.width - 1));
  put(f.word1 | (v.height - 1) | (v.depth - 1) << 13);
  put(static_cast<uint32_t>(v.base.offset >> 8));
  put(static_cast<uint32_t>(v.mips.offset >> 8));
  put(f.word4 | st::kSqTexResourceWord4_0_RequestSize.place(1) | st::kSqTexResourceWord4_0_BaseLevel.place(v.base_level));
  put(st::kSqTexResourceWord5_0_LastLevel.place(v.last_level) | st::kSqTexResourceWord5_0_BaseArray.place(v.first_layer) |
      st::kSqTexResourceWord5_0_LastArray.place(v.last_layer));
  put(st::kSqTexResourceWord6_0_MaxAniso.place(4) | st::kSqTexResourceWord6_0_Type.place(st::kSqTexResourceWord6_0_SqTexVtxValidTexture));
  (void)relocation(v.base.handle);
  (void)relocation(v.mips.handle);
}

void AmdR600CommandStream::sampler(AmdR600ProgramStage stage, uint32_t slot, const AmdR600Sampler& s) {
  if (!ok()) [[unlikely]] return;
  if (slot >= 18 || stage == AmdR600ProgramStage::Fetch || s.wrap[0] > 7 || s.wrap[1] > 7 || s.wrap[2] > 7 || s.mag > 5 || s.min > 5 ||
      s.mip > 2 || s.max_aniso > 4 || s.border > 3 || s.compare > 7) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  // LODs in 4.6 fixed point (the bias signed), clamped to the field's range.
  auto lod = [](F v, F lo, F hi) { return static_cast<uint32_t>(f_to_sfixed(min_f(max_f(v, lo), hi), 32, 6)); };
  const uint32_t index = stage_sampler_base(stage) + slot;
  if (!reserve(5)) [[unlikely]] return;
  put(pm4::type3(pkt::kPkt3SetSampler, 4));
  put(index * 3);
  put(st::kSqTexSamplerWord0_0_ClampX.place(s.wrap[0]) | st::kSqTexSamplerWord0_0_ClampY.place(s.wrap[1]) |
      st::kSqTexSamplerWord0_0_ClampZ.place(s.wrap[2]) | st::kSqTexSamplerWord0_0_XyMagFilter.place(s.mag) |
      st::kSqTexSamplerWord0_0_XyMinFilter.place(s.min) | st::kSqTexSamplerWord0_0_ZFilter.place(s.mip ? 1u : 0u) |
      st::kSqTexSamplerWord0_0_MipFilter.place(s.mip) | st::kSqTexSamplerWord0_0_MaxAnisoRatio.place(s.max_aniso) |
      st::kSqTexSamplerWord0_0_BorderColorType.place(s.border) |
      st::kSqTexSamplerWord0_0_DepthCompareFunction.place(s.compare_enable ? s.compare : 0) |
      st::kSqTexSamplerWord0_0_TexArrayOverride.place(!s.array_target));
  put(st::kSqTexSamplerWord1_0_MinLod.place(lod(s.min_lod, kF32Zero, kF32Fifteen)) |
      st::kSqTexSamplerWord1_0_MaxLod.place(lod(s.max_lod, kF32Zero, kF32Fifteen)) |
      st::kSqTexSamplerWord1_0_LodBias.place(lod(s.lod_bias, kF32MinusSixteen, kF32Sixteen)));
  put(st::kSqTexSamplerWord2_0_Type.place(1));
  if (s.border == 3) {
    // Register border colour: four floats per sampler, 16 bytes apart (11.7).
    constexpr uint32_t kBorder[3] = {st::kTdPsSampler0BorderRed, st::kTdVsSampler0BorderRed, st::kTdGsSampler0BorderRed};
    const uint32_t which = stage == AmdR600ProgramStage::Pixel ? 0 : stage == AmdR600ProgramStage::Geometry ? 2 : 1;
    config(kBorder[which] + 16 * slot, ArrayView<const uint32_t>(s.border_colour, 4));
  }
}

// --- 11.8 / 11.9 ----------------------------------------------------------------------------------------------------------------
void AmdR600CommandStream::draw(const AmdR600Draw& d) {
  if (!ok()) [[unlikely]] return;
  const uint32_t index_bytes = d.index32 ? 4 : 2;
  if (d.primitive > 31 || ((kValidPrimitives >> d.primitive) & 1) == 0 || (d.indexed && (d.indices.offset & (index_bytes - 1)) != 0) ||
      (d.indexed && d.indices.offset >= (uint64_t{1} << 40))) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  if (d.count == 0 || d.instances == 0) return;   // nothing to draw
  const bool r6 = !chip_.r7xx();
  if (r6) {
    // Section 16: before each draw a pixel partial flush and the colour misc state again; PA_SU_SC_MODE_CNTL with CULL_FRONT
    // cleared for points, lines and rectangles.
    event(pkt::kEventTypePsPartialFlush, 4);
    context1(st::kCbColorControl, cb_color_control_);
    const uint32_t masks[2] = {cb_target_mask_, cb_special_active_ ? cb_special_shader_ : shader_mask_};
    context(st::kCbTargetMask, ArrayView<const uint32_t>(masks, 2));
    const uint32_t mode = line_like(d.primitive) ? su_sc_mode_ & ~st::kPaSuScModeCntl_CullFront.mask() : su_sc_mode_;
    context1(st::kPaSuScModeCntl, mode);
  }
  if (stipple_enabled_) {
    const uint32_t reset = d.primitive == kPrimLineStrip || d.primitive == 0x12 ? 2u : 1u;
    context1(st::kPaScLineStipple, stipple_ | st::kPaScLineStipple_AutoResetCntl.place(reset));
  }
  config1(st::kVgtPrimitiveType, d.primitive);
  context1(st::kVgtMultiPrimIbResetEn, d.restart ? 1u : 0u);
  context1(st::kVgtMultiPrimIbResetIndx, d.restart_index);
  context1(st::kVgtIndxOffset, static_cast<uint32_t>(d.index_bias));
  const uint32_t ctl[2] = {static_cast<uint32_t>(d.index_bias), d.start_instance};
  ctl_const(st::kSqVtxBaseVtxLoc, ArrayView<const uint32_t>(ctl, 2));
  if (!reserve(2)) [[unlikely]] return;
  put(pm4::type3(pkt::kPkt3NumInstances, 1));
  put(d.instances);
  if (d.indexed) {
    if (!reserve(2)) [[unlikely]] return;
    put(pm4::type3(pkt::kPkt3IndexType, 1));
    put(d.index32 ? pkt::kPkt3IndexType_VgtIndex_32 : pkt::kPkt3IndexType_VgtIndex_16);
    if (!reserve(5)) [[unlikely]] return;
    put(pm4::type3(pkt::kPkt3DrawIndex, 4, d.predicated));
    put(static_cast<uint32_t>(d.indices.offset));
    put(static_cast<uint32_t>(d.indices.offset >> 32) & 0xFF);
    put(d.count);
    put(st::kVgtDrawInitiator_SourceSelect.place(st::kVgtDrawInitiator_DiSrcSelDma));
    (void)relocation(d.indices.handle);
  } else {
    if (!reserve(3)) [[unlikely]] return;
    put(pm4::type3(pkt::kPkt3DrawIndexAuto, 2, d.predicated));
    put(d.count);
    put(st::kVgtDrawInitiator_SourceSelect.place(st::kVgtDrawInitiator_DiSrcSelAutoIndex));
  }
  draw_tail();
}

void AmdR600CommandStream::draw_tail() {
  if (chip_.r7xx()) return;
  // Section 16: SQ_NON_EVENT after every draw on R6xx; WAIT_UNTIL 3D idle after GS or stream-out draws on R600, RV610, RV630, RV635.
  event(pkt::kEventTypeSqNonEvent, 0);
  const bool smx = chip_.is(Family::R600) || chip_.is(Family::RV610) || chip_.is(Family::RV630) || chip_.is(Family::RV635);
  if (smx && (geometry_bound_ || streamout_active_)) wait_until(r6::kWaitUntil_Wait_3dIdleBit.place(1));
}

void AmdR600CommandStream::flush(uint32_t what) {
  if (!ok()) [[unlikely]] return;
  const bool r7 = chip_.r7xx();
  if (what & kFlushPartialPs) event(pkt::kEventTypePsPartialFlush, 4);
  uint32_t wait = 0;
  wait |= (what & kFlushWait3d) ? r6::kWaitUntil_Wait_3dIdleBit.place(1) : 0u;
  wait |= (what & kFlushWaitDma) ? r6::kWaitUntil_WaitCpDmaIdleBit.place(1) : 0u;
  if (wait) wait_until(wait);
  uint32_t cntl = 0;
  if (r7 && (what & kFlushColourMeta)) event(pkt::kEventTypeFlushAndInvCbMeta, 0);
  if (r7 && (what & kFlushDepthMeta)) {
    event(pkt::kEventTypeFlushAndInvDbMeta, 0);
    cntl |= st::kCpCoherCntl_FullCacheEna.place(1);
  }
  const bool cache_event = (what & (kFlushColour | kFlushDepth)) != 0 || (!r7 && (what & kFlushStreamOut));
  if (cache_event) event(pkt::kEventTypeCacheFlushAndInvEvent, 0);
  const bool vc = chip_.has_vertex_cache();
  const uint32_t vertex_bit = vc ? st::kCpCoherCntl_VcActionEna.place(1) : st::kCpCoherCntl_TcActionEna.place(1);
  uint32_t shader_flush = what & (kFlushConstants | kFlushVertexBuffers | kFlushTextures);
  if (what & kFlushStreamOut) shader_flush |= kFlushConstants | kFlushVertexBuffers | kFlushTextures;
  if (shader_flush & kFlushConstants) cntl |= st::kCpCoherCntl_ShActionEna.place(1) | vertex_bit;
  if (shader_flush & kFlushVertexBuffers) cntl |= vertex_bit;
  if (shader_flush & kFlushTextures) cntl |= st::kCpCoherCntl_TcActionEna.place(1) | (vc ? st::kCpCoherCntl_VcActionEna.place(1) : 0u);
  if (r7 && (what & kFlushColour)) {
    cntl |= st::kCpCoherCntl_CbActionEna.place(1) | 0xFFu << 6 /* CB0..7_DEST_BASE_ENA */ | st::kCpCoherCntl_SmxActionEna.place(1);
  }
  if (r7 && (what & kFlushStreamOut)) cntl |= 0xFu << 2 /* SO0..3_DEST_BASE_ENA */ | st::kCpCoherCntl_SmxActionEna.place(1);
  if (r7 && (what & kFlushDepth)) {
    cntl |= st::kCpCoherCntl_DbActionEna.place(1) | st::kCpCoherCntl_DbDestBaseEna.place(1) | st::kCpCoherCntl_SmxActionEna.place(1);
  }
  const bool dest_bug = chip_.is(Family::RV670) || chip_.is(Family::RS780) || chip_.is(Family::RS880);
  if (dest_bug && (cache_event || (what & kFlushStreamOut))) {
    cntl |= st::kCpCoherCntl_Cb1DestBaseEna.place(1) | st::kCpCoherCntl_DestBase_0Ena.place(1);
  }
  if (cntl == 0) return;
  if (!reserve(5)) [[unlikely]] return;
  put(pm4::type3(pkt::kPkt3SurfaceSync, 4));
  put(cntl);
  put(0xFFFFFFFFu);
  put(0);
  put(10);
}

// --- 11.11 to 11.13 -------------------------------------------------------------------------------------------------------------
void AmdR600CommandStream::query_begin(AmdR600Query q, AmdR600BufferRef r) { query_point(q, r, true); }
void AmdR600CommandStream::query_end(AmdR600Query q, AmdR600BufferRef r) { query_point(q, r, false); }

void AmdR600CommandStream::query_point(AmdR600Query q, AmdR600BufferRef r, bool begin) {
  if (!ok()) [[unlikely]] return;
  if ((r.offset & 7) != 0) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  AmdR600BufferRef at = r;
  switch (q) {
    case AmdR600Query::Occlusion: {
      if (begin) occlusion_counting(true, occlusion_precise_);
      at.offset += begin ? 0 : 8;
      const uint32_t w0 = pkt::kEventTypeZpassDone | 1u << 8;
      split_address(pkt::kPkt3EventWrite, 1, &w0, at, 0, 0, nullptr);
      if (!begin) occlusion_counting(false, occlusion_precise_);
      return;
    }
    case AmdR600Query::PipelineStatistics: {
      at.offset += begin ? 0 : 64;
      const uint32_t w0 = pkt::kEventTypeSamplePipelinestat | 2u << 8;
      split_address(pkt::kPkt3EventWrite, 1, &w0, at, 0, 0, nullptr);
      return;
    }
    case AmdR600Query::StreamOutStatistics: {
      at.offset += begin ? 0 : 16;
      const uint32_t w0 = pkt::kEventTypeSampleStreamoutstats | 3u << 8;
      split_address(pkt::kPkt3EventWrite, 1, &w0, at, 0, 0, nullptr);
      return;
    }
    case AmdR600Query::Timestamp:
      if (begin) return;   // a timestamp has only an end
      [[fallthrough]];
    case AmdR600Query::TimeElapsed: {
      if (q == AmdR600Query::TimeElapsed && !begin) at.offset += 8;
      // EVENT_WRITE_EOP BOTTOM_OF_PIPE_TS, index 5, data select 3 (the GPU clock), no interrupt.
      const uint32_t w0 = 0x28u | 5u << 8;
      const uint32_t post[2] = {0, 0};
      split_address(pkt::kPkt3EventWriteEop, 1, &w0, at, 3u << 29, 2, post);
      return;
    }
  }
}

void AmdR600CommandStream::occlusion_prepare(AmdR600BufferRef result, uint32_t enabled_backends) {
  if ((result.offset & 15) != 0) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  const uint32_t backends = chip_.capacity().backends;
  for (uint32_t b = 0; b < backends; ++b) {
    if (enabled_backends & (1u << b)) continue;
    for (uint32_t slot = 0; slot < 2; ++slot) {
      AmdR600BufferRef at = result;
      at.offset += 16u * b + 8u * slot;
      const uint32_t data[2] = {0, 0x80000000u};   // the high word marked written
      split_address(pm4::kMemWrite, 0, nullptr, at, 0, 2, data);
    }
  }
}

void AmdR600CommandStream::streamout_begin(ArrayView<const AmdR600BufferRef> buffers, ArrayView<const uint32_t> sizes,
                                           ArrayView<const uint32_t> strides, ArrayView<const uint32_t> offsets,
                                           AmdR600BufferRef* append_from) {
  if (!ok()) [[unlikely]] return;
  const uint64_t n = buffers.size();
  if (n == 0 || n > 4 || sizes.size() != n || strides.size() != n || offsets.size() != n) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  for (uint64_t i = 0; i < n; ++i) {
    if ((buffers[i].offset & 0xFF) != 0 || sizes[i] > 0xFFFFFFFFu - offsets[i] || (append_from && (append_from[i].offset & 3) != 0)) [[unlikely]] {
      (void)fail(AmdR600CmdStatus::BadArgument);
      return;
    }
  }
  // 1: flush and wait for the offsets.
  config1(st::kCpStrmoutCntl, 0);
  event(pkt::kEventTypeSoVgtstreamoutFlush, 0);
  if (!reserve(7)) [[unlikely]] return;
  put(pm4::type3(pkt::kPkt3WaitRegMem, 6));
  put(pkt::kPkt3WaitRegMem_WaitRegMemEqual);
  put(st::kCpStrmoutCntl >> 2);
  put(0);
  put(st::kCpStrmoutCntl_OffsetUpdateDone.place(1));
  put(st::kCpStrmoutCntl_OffsetUpdateDone.place(1));
  put(4);
  uint32_t mask = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t regs[3] = {offsets[i] + sizes[i], strides[i], static_cast<uint32_t>(buffers[i].offset >> 8)};
    context(st::kVgtStrmoutBufferSize_0 + 16 * i, ArrayView<const uint32_t>(regs, 3));
    (void)relocation(buffers[i].handle);   // for BUFFER_BASE, the last register of the write
    if (chip_.at_least(Family::RS780)) {
      if (!reserve(3)) [[unlikely]] return;
      put(pm4::type3(pkt::kPkt3StrmoutBaseUpdate, 2));
      put(i);
      put(static_cast<uint32_t>(buffers[i].offset >> 8));
      (void)relocation(buffers[i].handle);
    }
    // 3: the write offset, from the packet or from the saved filled size.
    if (append_from) {
      const uint32_t pre[3] = {i << 8 | pkt::kPkt3StrmoutBufferUpdate_StrmoutOffsetFromMem << 1, 0, 0};
      split_address(pkt::kPkt3StrmoutBufferUpdate, 3, pre, append_from[i], 0, 0, nullptr);
    } else {
      if (!reserve(6)) [[unlikely]] return;
      put(pm4::type3(pkt::kPkt3StrmoutBufferUpdate, 5));
      put(i << 8 | pkt::kPkt3StrmoutBufferUpdate_StrmoutOffsetFromPacket << 1);
      put(0);
      put(0);
      put(offsets[i]);
      put(0);
    }
    mask |= 1u << i;
  }
  if (chip_.at_least(Family::RV610) && !chip_.r7xx()) {
    if (!reserve(2)) [[unlikely]] return;
    put(pm4::type3(pkt::kPkt3SurfaceBaseUpdate, 1));
    put(mask << 9);   // SURFACE_BASE_UPDATE_STRMOUT(n) = 0x200 << n
  }
  context1(st::kVgtStrmoutBufferEn, mask);
  context1(st::kVgtStrmoutEn, 1);
  streamout_active_ = true;
  streamout_buffers_ = static_cast<uint8_t>(n);
}

void AmdR600CommandStream::streamout_end(ArrayView<const AmdR600BufferRef> filled) {
  if (!ok()) [[unlikely]] return;
  if (!streamout_active_ || filled.size() != streamout_buffers_) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  for (uint32_t i = 0; i < streamout_buffers_; ++i) {
    if ((filled[i].offset & 3) != 0) [[unlikely]] {
      (void)fail(AmdR600CmdStatus::BadArgument);
      return;
    }
    const uint32_t control = i << 8 | pkt::kPkt3StrmoutBufferUpdate_StrmoutOffsetNone << 1 |
                             pkt::kPkt3StrmoutBufferUpdate_StrmoutStoreBufferFilledSize;
    const uint32_t post[2] = {0, 0};
    split_address(pkt::kPkt3StrmoutBufferUpdate, 1, &control, filled[i], 0, 2, post);
    context1(st::kVgtStrmoutBufferSize_0 + 16 * i, 0);
  }
  context1(st::kVgtStrmoutEn, 0);
  context1(st::kVgtStrmoutBufferEn, 0);
  streamout_active_ = false;
  streamout_buffers_ = 0;
}

void AmdR600CommandStream::draw_auto(uint32_t primitive, uint32_t stride, AmdR600BufferRef filled) {
  if (primitive > 31 || ((kValidPrimitives >> primitive) & 1) == 0 || (filled.offset & 3) != 0 || stride == 0) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  config1(st::kVgtPrimitiveType, primitive);
  context1(st::kVgtStrmoutDrawOpaqueVertexStride, stride);
  // COPY_DW from memory (the saved filled size) to VGT_STRMOUT_DRAW_OPAQUE_BUFFER_FILLED_SIZE.
  const uint32_t control = 1;
  const uint32_t post[2] = {st::kVgtStrmoutDrawOpaqueBufferFilledSize >> 2, 0};
  split_address(pkt::kPkt3CopyDw, 1, &control, filled, 0, 2, post);
  if (!reserve(5)) [[unlikely]] return;
  put(pm4::type3(pkt::kPkt3NumInstances, 1));
  put(1);
  put(pm4::type3(pkt::kPkt3DrawIndexAuto, 2));
  put(0);
  put(st::kVgtDrawInitiator_SourceSelect.place(st::kVgtDrawInitiator_DiSrcSelAutoIndex) | st::kVgtDrawInitiator_UseOpaque.place(1));
  draw_tail();
}

void AmdR600CommandStream::predication(AmdR600BufferRef result, uint32_t operation, bool draw_if_visible, bool wait, uint32_t blocks) {
  if (operation < 1 || operation > 2 || blocks == 0 || blocks > 16 || (result.offset & 15) != 0) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  for (uint32_t i = 0; i < blocks; ++i) {
    AmdR600BufferRef at = result;
    at.offset += 16u * i;
    const uint32_t bits = operation << 16 | (draw_if_visible ? pkt::kPredicationDrawVisible : 0u) |
                          (wait ? pkt::kPredicationHintWait : pkt::kPredicationHintNowaitDraw) | (i ? pkt::kPredicationContinue : 0u);
    split_address(pkt::kPkt3SetPredication, 0, nullptr, at, bits, 0, nullptr);
  }
}

void AmdR600CommandStream::cp_dma(AmdR600BufferRef dst, AmdR600BufferRef src, uint32_t bytes, bool sync) {
  if (bytes == 0 || bytes > 0x1FFFFF || dst.offset >= (uint64_t{1} << 40) || src.offset >= (uint64_t{1} << 40)) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  if (!reserve(6)) [[unlikely]] return;
  put(pm4::type3(pm4::kCpDma, 5));
  put(static_cast<uint32_t>(src.offset));
  put((static_cast<uint32_t>(src.offset >> 32) & 0xFF) | (sync ? 1u << 31 : 0u));
  put(static_cast<uint32_t>(dst.offset));
  put(static_cast<uint32_t>(dst.offset >> 32) & 0xFF);
  put(bytes);
  (void)relocation(src.handle);
  (void)relocation(dst.handle);
}

void AmdR600CommandStream::cb_special(uint32_t special_op, uint32_t target_mask, uint32_t shader_mask) {
  if (special_op > 7) [[unlikely]] {
    (void)fail(AmdR600CmdStatus::BadArgument);
    return;
  }
  cb_special_active_ = true;
  cb_special_op_ = special_op;
  cb_special_target_ = target_mask;
  cb_special_shader_ = shader_mask;
  emit_cb_misc();
}

void AmdR600CommandStream::cb_special_off() {
  cb_special_active_ = false;
  emit_cb_misc();
}

void AmdR600CommandStream::db_special(uint32_t control_bits, uint32_t override_bits, bool force_hiz_off) {
  db_special_control_ = control_bits;
  db_special_override_ = override_bits;
  db_special_hiz_off_ = force_hiz_off;
  emit_db_misc();
}

void AmdR600CommandStream::predication_off() {
  if (!reserve(3)) [[unlikely]] return;
  put(pm4::type3(pkt::kPkt3SetPredication, 2));
  put(0);
  put(0);
}

}  // namespace hardware::amd_r600
