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

// A model of one USC instance of a PowerVR Rogue core, for the shader backend's tests: it decodes USC code group by group from the bytes
// (the header, the parts in reverse phase order, the source blocks, ISS, destination and the padding, each part identified by its fixed
// fields, PowerVrRogue.UscIsa.md) and executes it with the meaning PowerVrRogue.UscSemantics.md gives: S0..S5 from the source blocks,
// FT0 from phase 0, FT1 from phase 1, IS0 = the source the mux names and FTE = IS0, the phase-2 test, pack and conditional move, W0 / W1
// through IS4 / IS5, the complex operations writing W0 themselves, the UVSW, FITR / FITRP (coefficient sets of A, B, C evaluated at the
// pixel, divided by the W set's plane for FITRP) with their data-return counter and WDF, the bitwise groups (pass-through, logical operation, second shift), the
// 64-bit multiply-add (high word to FTE), the end flag; conditional execution (section 9): the execute flag Pe and predicate P0 (written by a
// phase-2 test with pwen), the header's cc (run when Pe is set, with P0 or !P0, or whatever Pe holds), the CND st / ef / sm / end control
// instructions on the mask count in S0, written to W0, with their adjust and condition. A group that does not run is still decoded in full,
// and changes nothing. Texture sampling (SMP, section 10) through a TPU model (UscTpu below). Only what the backend emits is
// decoded; anything else is reported as an error, as are reads of undefined or still-pending temporaries and writes to read-only banks.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueUsc.hpp"

namespace pvrroguetest {

using namespace hardware::pvr_rogue;
using namespace hardware::pvr_rogue::usc_isa;

inline uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
inline float bitsf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

struct UscMachine {
  static constexpr uint32_t kTemps = 248, kVtxin = 256, kCoeff = 1024, kShared = 4096, kPixout = 8, kVo = 256;
  uint32_t temp[kTemps] = {};
  bool temp_defined[kTemps] = {};
  bool temp_pending[kTemps] = {};
  uint32_t vtxin[kVtxin] = {};
  uint32_t coeff[kCoeff] = {};
  uint32_t shared[kShared] = {};
  uint32_t pixout[kPixout] = {};
  bool pixout_written[kPixout] = {};
  uint32_t vo[kVo] = {};
  bool vo_written[kVo] = {};
  float x = 0, y = 0;            // the pixel's position for iteration
  bool endtask = false;          // UVSW ENDTASK seen
  bool ended = false;            // a group with the end flag ran
  uint32_t groups = 0;
  uint32_t fitr_groups = 0, wdf_groups = 0, uvsw_groups = 0, bitwise_groups = 0;
  uint32_t depth = 0;            // the value DEPTHF fed back (W0)
  uint32_t depthf_groups = 0;
  bool pe = true;                // the execute flag: an instance starts running
  bool p0 = false;               // predicate 0
  uint32_t cnd_groups = 0, skipped_groups = 0;
  // Texture memory the TPU model reads (GPU address `memory_base` is byte 0), and the LOD the TPU would derive from the quad's coordinate
  // derivatives (the model runs one instance, so the test says what it is).
  const uint8_t* memory = nullptr;
  uint64_t memory_base = 0, memory_size = 0;
  // A second region the TPU reads (a second texture somewhere else in the GPU's address space); unused when memory2 is null.
  const uint8_t* memory2 = nullptr;
  uint64_t memory2_base = 0, memory2_size = 0;
  float implicit_lod = 0;
  uint32_t smp_groups = 0;
  uint32_t smp_dmn = 0, smp_lodm = 0;   // of the last SMP
  bool smp_array = false, smp_pplod = false;
  std::string error;
};

// A model of the texture unit for SMP, from the state words of PowerVrRogue.ControlStream.md (rogue/texstate.xml). What the document does
// not give is the model's own choice, and the graphics device has to write the same: width, height and depth are stored minus one; the
// texels are stored linearly (row after row, slice after slice, level after level from level 0, each level max(1, size >> level); cube maps
// six faces +X, -X, +Y, -Y, +Z, -Z per layer); the STRIDE type (textype 4, STRIDE_IMAGE_WORD1) is a 2D image of one level whose rows are
// `stride` + 1 texels apart (Mesa's reading, see the status file); twiddled layouts, border colours and the OGL clamp are refused. Formats:
// U8U8U8U8 and U8 (with FCNORM), F32 and F32F32F32F32. Filters: point and linear, mipmaps nearest or linear (mipfilter). LOD: the normal LOD
// is UscMachine::implicit_lod, a bias adds S3, replace takes S3; then the sampler's dadjust bias, clamped to minlod..maxlod (4.6 fixed point).
namespace tpu {
inline uint64_t bits64(uint32_t lo, uint32_t hi) { return uint64_t{lo} | uint64_t{hi} << 32; }
inline uint32_t field(uint64_t w, uint32_t hi, uint32_t lo) { return static_cast<uint32_t>((w >> lo) & ((uint64_t{1} << (hi - lo + 1)) - 1)); }
inline uint64_t field64(uint64_t w, uint32_t hi, uint32_t lo) { return (w >> lo) & ((uint64_t{1} << (hi - lo + 1)) - 1); }

struct Texture {
  uint32_t textype = 0, format = 0, swiz[4] = {}, width = 1, height = 1, depth = 1, levels = 1;
  uint32_t row_texels = 0;   // STRIDE: texels from one row to the next (0: the level's width)
  bool mipmaps = false;
  uint64_t address = 0;
  uint32_t addr[3] = {}, mag = 0, min = 0;
  bool mipfilter = false, nncoords = false;
  float minlod = 0, maxlod = 0, bias = 0;
};

inline bool decode(const uint32_t image[4], const uint32_t sampler[4], Texture* t, std::string* error) {
  const uint64_t w0 = bits64(image[0], image[1]), w1 = bits64(image[2], image[3]), s0 = bits64(sampler[0], sampler[1]);
  t->textype = field(w0, 2, 0);
  t->format = field(w0, 33, 27);
  t->swiz[0] = field(w0, 16, 14);
  t->swiz[1] = field(w0, 13, 11);
  t->swiz[2] = field(w0, 10, 8);
  t->swiz[3] = field(w0, 7, 5);
  t->width = field(w0, 47, 34) + 1;
  t->height = field(w0, 61, 48) + 1;
  if (t->textype == 5 || t->textype == 6) { *error = "a texture type the TPU model does not read (PAGETILE, BUFFER_LOOKUP)"; return false; }
  if (t->textype == 4) {
    // STRIDE_IMAGE_WORD1: num_mip_levels 63:60, texaddr 53:16, mipmaps_present 15, stride 14:0 (texels minus one).
    t->row_texels = field(w1, 14, 0) + 1;
    t->levels = field(w1, 63, 60);
    t->mipmaps = field(w1, 15, 15);
    t->address = field64(w1, 53, 16) << 2;
    t->depth = 1;
    if (t->mipmaps || t->levels > 1) { *error = "a STRIDE image with mip levels (their layout is not modelled)"; return false; }
    if (t->row_texels < t->width) { *error = "a STRIDE image whose rows are shorter than its width"; return false; }
    if (field(w1, 59, 54) != 0) { *error = "STRIDE image state bits the TPU model does not read"; return false; }
  } else {
    t->depth = field(w1, 14, 4) + 1;
    t->levels = field(w1, 3, 0);
    t->mipmaps = field(w1, 15, 15);
    t->address = field64(w1, 53, 16) << 2;
    if (field(w1, 63, 54) != 0) { *error = "image state bits the TPU model does not read"; return false; }
  }
  if (field(w0, 63, 62) != 0 || field(w0, 26, 17) != 0 || field(w0, 4, 3) != 0) {
    *error = "image state bits the TPU model does not read";
    return false;
  }
  if (!t->mipmaps) t->levels = 1;
  if (t->levels == 0) t->levels = 1;
  t->addr[0] = field(s0, 43, 41);
  t->addr[1] = field(s0, 46, 44);
  t->addr[2] = field(s0, 58, 56);
  t->mag = field(s0, 37, 36);
  t->min = field(s0, 39, 38);
  t->mipfilter = field(s0, 40, 40);
  t->nncoords = field(s0, 49, 49);
  t->maxlod = field(s0, 32, 23) / 64.0f;
  t->minlod = field(s0, 22, 13) / 64.0f;
  t->bias = (static_cast<int32_t>(field(s0, 12, 0)) - 4095) / 256.0f;
  if (field(s0, 35, 33) != 0 || field(s0, 48, 47) != 0 || field(s0, 61, 59) != 0 || field(s0, 55, 50) != 0 || sampler[2] != 0 || sampler[3] != 0) {
    *error = "sampler state the TPU model does not read (anisotropy, lumakey, comparison, border, planes)";
    return false;
  }
  if (t->nncoords) { *error = "unnormalised coordinates are not modelled"; return false; }
  return true;
}

inline uint32_t texel_bytes(uint32_t format) { return format == 12 ? 4 : format == 0 ? 1 : format == 18 ? 4 : format == 61 ? 16 : 0; }

// Wraps an integer texel coordinate into 0..size-1 by the address mode; false for a mode the model does not run.
inline bool wrap(int32_t i, uint32_t size, uint32_t mode, uint32_t* out) {
  const int32_t n = static_cast<int32_t>(size);
  switch (mode) {
    case 0: *out = static_cast<uint32_t>(((i % n) + n) % n); return true;                                 // REPEAT
    case 1: { int32_t m = ((i % (2 * n)) + 2 * n) % (2 * n); *out = static_cast<uint32_t>(m < n ? m : 2 * n - 1 - m); return true; }   // FLIP
    case 2: *out = static_cast<uint32_t>(i < 0 ? 0 : i >= n ? n - 1 : i); return true;                     // CLAMP_TO_EDGE
    default: return false;
  }
}
}  // namespace tpu

namespace detail {

struct Decoded {
  uint32_t set = 0, variant = 0xFFFF, offset = 0, bytes = 0;
  bool present = false;
};

inline uint32_t get(BitSet set, uint32_t field, const uint8_t* p, uint32_t len) {
  uint32_t v = 0;
  if (!usc_unpack(set, field, ::ArrayView<const uint8_t>(p, len), &v)) return 0xFFFFFFFFu;
  return v;
}
template <class F>
inline uint32_t get(BitSet set, F field, const uint8_t* p, uint32_t len) { return get(set, static_cast<uint32_t>(field), p, len); }

// The variant among `candidates` whose fixed fields all hold at `p` (the one fixing the most fields when several do); 0xFFFF for none.
inline uint32_t match(BitSet set, const uint32_t* candidates, uint32_t n, const uint8_t* p, uint32_t available) {
  const auto variants = usc_variants(set);
  uint32_t best = 0xFFFF, best_fixed = 0;
  for (uint32_t k = 0; k < n; ++k) {
    const VariantDef& v = variants[candidates[k]];
    if (!v.usable || v.bytes > available) continue;
    bool ok = true;
    for (uint32_t i = 0; i < v.fixed_count && ok; ++i) {
      uint32_t value = 0;
      ok = usc_unpack(set, v.fixed[i].field, ::ArrayView<const uint8_t>(p, v.bytes), &value) && value == v.fixed[i].value;
    }
    if (ok && (best == 0xFFFF || v.fixed_count > best_fixed)) {
      best = candidates[k];
      best_fixed = v.fixed_count;
    }
  }
  return best;
}

inline float clamp01(float v) { return v < 0 ? 0.0f : (v > 1 ? 1.0f : v); }   // NaN goes to 1 here; the backend never relies on it

inline uint32_t fmod_bits(uint32_t bits, bool flr, bool abs, bool neg) {
  if (flr) bits = fbits(floorf(bitsf(bits)));
  if (abs) bits &= 0x7FFFFFFFu;
  if (neg) bits ^= 0x80000000u;
  return bits;
}
inline uint32_t imod(uint32_t v, bool abs, bool neg) {
  if (abs && static_cast<int32_t>(v) < 0) v = 0u - v;
  if (neg) v = 0u - v;
  return v;
}

}  // namespace detail

struct Operand {
  bool valid = false;
  uint32_t bank = 0, index = 0;
};

class UscModel {
 public:
  explicit UscModel(UscMachine& m) : m_(m) {}

  // Runs the program from offset 0 to the group with the end flag. False with m.error on anything the model does not accept.
  bool run(const uint8_t* code, uint32_t size, uint32_t max_groups = 200000) {
    if (size % kUscIcacheAlign != 0) return fail("the program does not end on an 8-byte boundary");
    uint32_t pc = 0;
    while (!m_.ended) {
      if (pc >= size) return fail("ran past the end of the code without an end flag");
      if (m_.groups++ >= max_groups) return fail("too many groups");
      uint32_t next = 0;
      if (!step(code + pc, size - pc, &next)) return false;
      pc += next;
    }
    if (pc != size) return fail("the end flag is not on the last group");
    return true;
  }

 private:
  bool fail(const char* what) {
    if (m_.error.empty()) m_.error = what;
    return false;
  }

  bool read(const Operand& o, uint32_t* v) {
    if (!o.valid) return fail("a source slot read that the group does not encode");
    if (!exec_) {   // a group the instance does not run reads nothing
      *v = 0;
      return true;
    }
    switch (static_cast<Regbank>(o.bank)) {
      case Regbank::kSpecial:
        switch (o.index) {
          case 0: *v = 0; return true;
          case 1: *v = 1; return true;
          case 64: *v = 0x3F800000u; return true;
          case 141: *v = 0x80000000u; return true;
          case 142: *v = 0x7F800000u; return true;
          case 143: *v = 0xFFFFFFFFu; return true;
          // x_p / y_p: the pixel's position, the point the model iterates at (the reading the status file records: Mesa reads them as
          // gl_FragCoord.xy, binary32 window coordinates of the pixel's centre).
          case 97: *v = fbits(m_.x); return true;
          case 100: *v = fbits(m_.y); return true;
          default: return fail("a special register the model does not know");
        }
      case Regbank::kTemp:
        if (o.index >= UscMachine::kTemps) return fail("temporary out of range");
        if (m_.temp_pending[o.index]) return fail("a temporary read before WDF returned its data");
        if (!m_.temp_defined[o.index]) return fail("an undefined temporary read");
        *v = m_.temp[o.index];
        return true;
      case Regbank::kVtxin:
        if (o.index >= UscMachine::kVtxin) return fail("vertex input out of range");
        *v = m_.vtxin[o.index];
        return true;
      case Regbank::kCoeff:
        if (o.index >= UscMachine::kCoeff) return fail("coefficient out of range");
        *v = m_.coeff[o.index];
        return true;
      case Regbank::kShared:
        if (o.index >= UscMachine::kShared) return fail("shared register out of range");
        *v = m_.shared[o.index];
        return true;
      default:
        return fail("a register bank the model does not read");
    }
  }

  bool write(const Operand& o, uint32_t v) {
    if (!exec_) return true;
    switch (static_cast<Regbank>(o.bank)) {
      case Regbank::kTemp:
        if (o.index >= UscMachine::kTemps) return fail("temporary out of range");
        m_.temp[o.index] = v;
        m_.temp_defined[o.index] = true;
        return true;
      case Regbank::kSpecial: {
        uint32_t n = 0xFF;
        if (o.index >= static_cast<uint32_t>(Sr::kPixout0) && o.index <= static_cast<uint32_t>(Sr::kPixout3)) n = o.index - static_cast<uint32_t>(Sr::kPixout0);
        if (o.index >= static_cast<uint32_t>(Sr::kPixout4) && o.index <= static_cast<uint32_t>(Sr::kPixout7)) n = 4 + o.index - static_cast<uint32_t>(Sr::kPixout4);
        if (n == 0xFF) return fail("a write to a read-only special register");
        m_.pixout[n] = v;
        m_.pixout_written[n] = true;
        return true;
      }
      default:
        return fail("a write to a bank the model does not write");
    }
  }

  // Source block: the operands of one triple.
  bool sources(const uint8_t* p, uint32_t available, bool upper, Operand* out, bool* mux, uint32_t* mux_value, uint32_t* used) {
    static const uint32_t kLower[] = {0, 1, 2, 3, 4, 5, 6, 7}, kUpper[] = {8, 9, 10, 11, 12, 13, 14, 15};
    const uint32_t v = detail::match(BitSet::kSrc, upper ? kUpper : kLower, 8, p, available);
    if (v == 0xFFFF) return fail("a source block the model does not recognise");
    const auto variants = usc_variants(BitSet::kSrc);
    const uint32_t len = variants[v].bytes;
    struct Form { uint8_t slots; SrcField sb[3], s[3]; int mux; };
    static const Form kForms[16] = {
        {1, {SrcField::kSbA1bitB0}, {SrcField::kSA6bitB0}, -1},
        {1, {SrcField::kSbA3bitB1}, {SrcField::kSA11bitB2}, static_cast<int>(SrcField::kMux2bitB1)},
        {2, {SrcField::kSbA1bitB0, SrcField::kSbB1bitB1}, {SrcField::kSA6bitB0, SrcField::kSB5bitB1}, -1},
        {2, {SrcField::kSbA2bitB2, SrcField::kSbB2bitB2}, {SrcField::kSA7bitB2, SrcField::kSB7bitB2}, static_cast<int>(SrcField::kMux2bitB2)},
        {2, {SrcField::kSbA3bitB3, SrcField::kSbB2bitB2}, {SrcField::kSA11bitB3, SrcField::kSB8bitB3}, static_cast<int>(SrcField::kMux3bitB3)},
        {3, {SrcField::kSbA2bitB2, SrcField::kSbB2bitB2, SrcField::kSbC2bitB3}, {SrcField::kSA7bitB2, SrcField::kSB7bitB2, SrcField::kSC6bitB3},
         static_cast<int>(SrcField::kMux2bitB2)},
        {3, {SrcField::kSbA3bitB4, SrcField::kSbB2bitB2, SrcField::kSbC3bitB4}, {SrcField::kSA8bitB4, SrcField::kSB8bitB4, SrcField::kSC8bitB4},
         static_cast<int>(SrcField::kMux3bitB4)},
        {3, {SrcField::kSbA3bitB4, SrcField::kSbB2bitB2, SrcField::kSbC3bitB4}, {SrcField::kSA11bitB5, SrcField::kSB8bitB4, SrcField::kSC11bitB5},
         static_cast<int>(SrcField::kMux3bitB4)},
        {1, {SrcField::kSbA1bitB0}, {SrcField::kSA6bitB0}, -1},
        {1, {SrcField::kSbA3bitB1}, {SrcField::kSA11bitB2}, -1},
        {2, {SrcField::kSbA1bitB0, SrcField::kSbB1bitB1}, {SrcField::kSA6bitB0, SrcField::kSB5bitB1}, -1},
        {2, {SrcField::kSbA2bitB2, SrcField::kSbB2bitB2}, {SrcField::kSA7bitB2, SrcField::kSB7bitB2}, -1},
        {2, {SrcField::kSbA3bitB3, SrcField::kSbB2bitB2}, {SrcField::kSA11bitB3, SrcField::kSB8bitB3}, -1},
        {3, {SrcField::kSbA2bitB2, SrcField::kSbB2bitB2, SrcField::kSbC2bitB3}, {SrcField::kSA7bitB2, SrcField::kSB7bitB2, SrcField::kSC6bitB3}, -1},
        {3, {SrcField::kSbA3bitB4, SrcField::kSbB2bitB2, SrcField::kSbC2bitB3}, {SrcField::kSA8bitB4, SrcField::kSB8bitB4, SrcField::kSC8bitB4}, -1},
        {3, {SrcField::kSbA3bitB4, SrcField::kSbB2bitB2, SrcField::kSbC2bitB3}, {SrcField::kSA11bitB5, SrcField::kSB8bitB4, SrcField::kSC8bitB4}, -1},
    };
    const Form& form = kForms[v];
    for (uint32_t k = 0; k < form.slots; ++k) {
      out[k].valid = true;
      out[k].bank = detail::get(BitSet::kSrc, form.sb[k], p, len);
      out[k].index = detail::get(BitSet::kSrc, form.s[k], p, len);
    }
    *mux = form.mux >= 0;
    *mux_value = form.mux >= 0 ? detail::get(BitSet::kSrc, static_cast<uint32_t>(form.mux), p, len) : 0;
    *used = len;
    return true;
  }

  // The result of a phase-0 / phase-1 main instruction on its triple (a, b, c), or W0 for the complex operations.
  bool alu(const uint8_t* p, uint32_t variant, uint32_t len, const Operand* s, uint32_t* ft, bool* writes_w0, uint32_t* w0) {
    const BitSet M = BitSet::kMain;
    auto g = [&](MainField f) { return detail::get(M, f, p, len); };
    uint32_t a = 0, b = 0, c = 0;
    switch (static_cast<MainVariant>(variant)) {
      case MainVariant::kFadd: case MainVariant::kFmul: {
        if (!read(s[0], &a) || !read(s[1], &b)) return false;
        const float x = bitsf(detail::fmod_bits(a, g(MainField::kS0flrFam), g(MainField::kS0absFam), g(MainField::kS0negFam)));
        const float y = bitsf(detail::fmod_bits(b, false, g(MainField::kS1absFam), false));
        float r = static_cast<MainVariant>(variant) == MainVariant::kFadd ? x + y : x * y;
        if (g(MainField::kSatFam)) r = detail::clamp01(r);
        *ft = fbits(r);
        return true;
      }
      case MainVariant::kFmad: case MainVariant::kFmadExt: {
        if (!read(s[0], &a) || !read(s[1], &b) || !read(s[2], &c)) return false;
        const bool ext = static_cast<MainVariant>(variant) == MainVariant::kFmadExt;
        const float x = bitsf(detail::fmod_bits(a, false, g(MainField::kS0absFma), g(MainField::kS0negFma)));
        const float y = bitsf(detail::fmod_bits(b, false, ext && g(MainField::kS1absFma), ext && g(MainField::kS1negFma)));
        const float z = bitsf(detail::fmod_bits(c, ext && g(MainField::kS2flrFma), ext && g(MainField::kS2absFma), g(MainField::kS2negFma)));
        float r = x * y + z;
        if (g(MainField::kSatFma)) r = detail::clamp01(r);
        *ft = fbits(r);
        return true;
      }
      case MainVariant::kSngl: case MainVariant::kSnglExt: {
        if (!read(s[0], &a)) return false;
        const bool ext = static_cast<MainVariant>(variant) == MainVariant::kSnglExt;
        const uint32_t x = detail::fmod_bits(a, false, ext && g(MainField::kS0absSngl), ext && g(MainField::kS0negSngl));
        const float xf = bitsf(x);
        switch (static_cast<SnglOp>(g(MainField::kSnglOp))) {
          case SnglOp::kByp: *ft = x; return true;
          case SnglOp::kRcp: *writes_w0 = true; *w0 = fbits(1.0f / xf); return true;
          case SnglOp::kRsq: *writes_w0 = true; *w0 = fbits(1.0f / sqrtf(xf)); return true;
          case SnglOp::kLog: *writes_w0 = true; *w0 = fbits(log2f(xf)); return true;
          case SnglOp::kExp: *writes_w0 = true; *w0 = fbits(exp2f(xf)); return true;
          default: return fail("a single-source operation the model does not run");
        }
      }
      case MainVariant::kUpck: {
        if (!read(s[0], &a)) return false;
        if (g(MainField::kUpckElem) != 0 || g(MainField::kScaleRtz) != 0) return fail("an unpack form the model does not run");
        switch (static_cast<PckFormat>(g(MainField::kPckFormat))) {
          case PckFormat::kS32: *ft = fbits(static_cast<float>(static_cast<int32_t>(a))); return true;
          case PckFormat::kU32: *ft = fbits(static_cast<float>(a)); return true;
          default: return fail("an unpack format the model does not run");
        }
      }
      case MainVariant::kInt3264: case MainVariant::kInt3264Ext: {
        if (!read(s[0], &a) || !read(s[1], &b) || !read(s[2], &c)) return false;
        const bool ext = static_cast<MainVariant>(variant) == MainVariant::kInt3264Ext;
        if (g(MainField::kInt3264Op) == static_cast<uint32_t>(Int3264Op::kMadd64)) {
          // S0 x S1 + (IS0 << 32 | S2): FT0 the low word, FTE the high word (unsigned, without modifiers in what the backend emits).
          if (ext || g(MainField::kSI3264) || g(MainField::kS2negI3264)) return fail("a 64-bit multiply-add form the model does not run");
          if (!is0_valid_) return fail("a 64-bit multiply-add without its high addend in IS0");
          const uint64_t r = uint64_t{a} * b + ((uint64_t{is0_} << 32) | c);
          *ft = static_cast<uint32_t>(r);
          madd64_high_ = static_cast<uint32_t>(r >> 32);
          madd64_ = true;
          return true;
        }
        if (g(MainField::kInt3264Op) != static_cast<uint32_t>(Int3264Op::kMadd32)) return fail("an integer operation the model does not run");
        if (ext && g(MainField::kCinI3264)) return fail("carry-in is not modelled");
        a = detail::imod(a, ext && g(MainField::kS0absI3264), ext && g(MainField::kS0negI3264));
        b = detail::imod(b, ext && g(MainField::kS1absI3264), ext && g(MainField::kS1negI3264));
        c = detail::imod(c, ext && g(MainField::kS2absI3264), g(MainField::kS2negI3264));
        *ft = a * b + c;
        return true;
      }
      default:
        return fail("a main instruction the model does not run");
    }
  }

  bool step(const uint8_t* g, uint32_t available, uint32_t* consumed) {
    if (available < 2) return fail("a truncated group header");
    const uint32_t length_units = g[0] & 0xF;
    const uint32_t total = (length_units == 0 ? 16 : length_units) * 2;
    const uint32_t da = g[0] >> 4;
    if (total > available) return fail("a group longer than the code");
    const bool ext = (g[1] >> 7) & 1;
    if (ext && total < 3) return fail("a group shorter than its header");
    uint32_t header = 2, alutype = 0, oporg = 0, end = 0, cc = 0, w0p = 0, w1p = 0, olchk = 0, rpt = 1, atom = 0;
    const BitSet H = BitSet::kIgrpHdr;
    if (!ext) {
      oporg = detail::get(H, IgrpHdrField::kOporg, g, 2);
      cc = detail::get(H, IgrpHdrField::kCc1, g, 2);
    } else {
      header = 3;
      alutype = detail::get(H, IgrpHdrField::kAlutype, g, 3);
      cc = detail::get(H, IgrpHdrField::kCc, g, 3);
      if (alutype == static_cast<uint32_t>(Alutype::kMain)) {
        oporg = detail::get(H, IgrpHdrField::kOporg, g, 3);
        end = detail::get(H, IgrpHdrField::kEnd, g, 3);
        rpt = detail::get(H, IgrpHdrField::kRpt, g, 3);
        atom = detail::get(H, IgrpHdrField::kAtom, g, 3);
      } else if (alutype == static_cast<uint32_t>(Alutype::kBitwise)) {
        oporg = detail::get(H, IgrpHdrField::kOpcnt, g, 3);
        end = detail::get(H, IgrpHdrField::kEnd, g, 3);
        rpt = detail::get(H, IgrpHdrField::kRpt, g, 3);
        atom = detail::get(H, IgrpHdrField::kAtom, g, 3);
      } else if (alutype != static_cast<uint32_t>(Alutype::kControl)) {
        return fail("an ALU type that does not exist");
      }
    }
    w0p = detail::get(H, IgrpHdrField::kW0p, g, header);
    w1p = detail::get(H, IgrpHdrField::kW1p, g, header);
    olchk = detail::get(H, IgrpHdrField::kOlchk, g, header);
    if (rpt != 1 || atom || olchk) return fail("repeated, atomic or olchk groups are not modelled");
    switch (static_cast<Cc>(cc)) {
      case Cc::kE1Zx: exec_ = m_.pe; break;
      case Cc::kE1Z1: exec_ = m_.pe && m_.p0; break;
      case Cc::kExZx: exec_ = true; break;
      case Cc::kE1Z0: exec_ = m_.pe && !m_.p0; break;
      default: return fail("a condition code that does not exist");
    }
    if (!exec_) ++m_.skipped_groups;
    uint32_t pos = header;
    auto rem = [&](uint32_t at) { return at <= total ? total - at : 0u; };

    if (ext && alutype == static_cast<uint32_t>(Alutype::kControl)) {
      const uint32_t ctrlop = detail::get(H, IgrpHdrField::kCtrlop, g, 3);
      const uint32_t misc = detail::get(H, IgrpHdrField::kMiscctl, g, 3);
      if (ctrlop == static_cast<uint32_t>(Ctrlop::kCnd)) return cnd(g, total, da, misc, w0p, w1p, consumed);
      if (da != 0 || w0p || w1p) return fail("a control group with operands");
      if (ctrlop == static_cast<uint32_t>(Ctrlop::kWdf)) {
        for (uint32_t i = 0; i < UscMachine::kTemps; ++i) m_.temp_pending[i] = false;   // the model has one counter in use (DRC0)
        if (misc != 0) return fail("WDF on a counter the program never used");
        ++m_.wdf_groups;
      } else if (ctrlop == static_cast<uint32_t>(Ctrlop::kNop)) {
        if (pos >= total || g[pos] != 0) return fail("a NOP with reserved bits set");
        pos += 1;
        if (misc) m_.ended = true;
      } else {
        return fail("a control operation the model does not run");
      }
      if (!padding(g, pos, total)) return false;
      *consumed = total;
      return true;
    }

    if (ext && alutype == static_cast<uint32_t>(Alutype::kBitwise)) return bitwise(g, total, da, oporg, w0p, w1p, end, consumed);

    const bool has_p0 = oporg == 0 || oporg == 3 || oporg == 4 || oporg == 5 || oporg == 6 || oporg == 7;
    const bool has_p1 = oporg == 3 || oporg == 5 || oporg == 7;
    const bool has_p2 = oporg == 1 || oporg == 4 || oporg == 5 || oporg == 6 || oporg == 7;
    const bool has_be = oporg == 2 || oporg == 6 || oporg == 7;

    // Backend.
    uint32_t be_variant = 0xFFFF, be_off = 0;
    if (has_be) {
      static const uint32_t kBe[] = {static_cast<uint32_t>(BackendVariant::kUvswWriteImm), static_cast<uint32_t>(BackendVariant::kUvswWriteEmitEndtaskImm),
                                     static_cast<uint32_t>(BackendVariant::kUvswEmitEndtask), static_cast<uint32_t>(BackendVariant::kFitr),
                                     static_cast<uint32_t>(BackendVariant::kVistestDepthf), static_cast<uint32_t>(BackendVariant::kSmpBrief),
                                     static_cast<uint32_t>(BackendVariant::kSmpExta), static_cast<uint32_t>(BackendVariant::kSmpExtab),
                                     static_cast<uint32_t>(BackendVariant::kSmpExtabc)};
      be_variant = detail::match(BitSet::kBackend, kBe, 9, g + pos, rem(pos));
      if (be_variant == 0xFFFF) return fail("a backend instruction the model does not run");
      be_off = pos;
      pos += usc_variants(BitSet::kBackend)[be_variant].bytes;
    }
    // Phase 2: move, test, pack, in that order, up to `da`.
    uint32_t mov_v = 0xFFFF, mov_off = 0, tst_v = 0xFFFF, tst_off = 0, pck_off = 0;
    bool pck = false;
    if (has_p2) {
      static const uint32_t kMov[] = {static_cast<uint32_t>(MainVariant::kMovc), static_cast<uint32_t>(MainVariant::kMovcExt)};
      static const uint32_t kTst[] = {static_cast<uint32_t>(MainVariant::kTst), static_cast<uint32_t>(MainVariant::kTstExt)};
      static const uint32_t kPck[] = {static_cast<uint32_t>(MainVariant::kPck)};
      if (pos < da) {
        mov_v = detail::match(BitSet::kMain, kMov, 2, g + pos, da - pos);
        if (mov_v != 0xFFFF) { mov_off = pos; pos += usc_variants(BitSet::kMain)[mov_v].bytes; }
      }
      if (pos < da) {
        tst_v = detail::match(BitSet::kMain, kTst, 2, g + pos, da - pos);
        if (tst_v != 0xFFFF) { tst_off = pos; pos += usc_variants(BitSet::kMain)[tst_v].bytes; }
      }
      if (pos < da) {
        if (detail::match(BitSet::kMain, kPck, 1, g + pos, da - pos) != 0xFFFF) { pck = true; pck_off = pos; pos += 2; }
      }
      if (mov_v == 0xFFFF && tst_v == 0xFFFF && !pck) return fail("phase 2 announced and empty");
    }
    if (pos != da) return fail("the decode-assist offset does not point past phase 2");
    static const uint32_t kAlu[] = {static_cast<uint32_t>(MainVariant::kFadd), static_cast<uint32_t>(MainVariant::kFmul),
                                    static_cast<uint32_t>(MainVariant::kSngl), static_cast<uint32_t>(MainVariant::kSnglExt),
                                    static_cast<uint32_t>(MainVariant::kUpck), static_cast<uint32_t>(MainVariant::kInt3264),
                                    static_cast<uint32_t>(MainVariant::kInt3264Ext), static_cast<uint32_t>(MainVariant::kFmad),
                                    static_cast<uint32_t>(MainVariant::kFmadExt)};
    uint32_t p1_v = 0xFFFF, p1_off = 0, p0_v = 0xFFFF, p0_off = 0;
    if (has_p1) {
      p1_v = detail::match(BitSet::kMain, kAlu, 9, g + pos, rem(pos));
      if (p1_v == 0xFFFF) return fail("a phase-1 instruction the model does not run");
      p1_off = pos;
      pos += usc_variants(BitSet::kMain)[p1_v].bytes;
    }
    if (has_p0) {
      p0_v = detail::match(BitSet::kMain, kAlu, 9, g + pos, rem(pos));
      if (p0_v == 0xFFFF) return fail("a phase-0 instruction the model does not run");
      p0_off = pos;
      pos += usc_variants(BitSet::kMain)[p0_v].bytes;
    }
    // Which source blocks are there: phase 0, a pack alone and the backend read the lower triple; phase 1 and FITR the upper one.
    const bool fitr = be_variant == static_cast<uint32_t>(BackendVariant::kFitr);
    const bool uvsw_reads = be_variant == static_cast<uint32_t>(BackendVariant::kUvswWriteImm) ||
                            be_variant == static_cast<uint32_t>(BackendVariant::kUvswWriteEmitEndtaskImm) ||
                            be_variant == static_cast<uint32_t>(BackendVariant::kVistestDepthf);
    const bool smp = be_variant >= static_cast<uint32_t>(BackendVariant::kSmpBrief) && be_variant <= static_cast<uint32_t>(BackendVariant::kSmpExtabc);
    const bool lower = has_p0 || pck || uvsw_reads || fitr || smp;
    const bool upper = has_p1 || fitr || smp;
    Operand s[6];
    bool mux = false;
    uint32_t mux_value = 0, used = 0;
    if (lower) {
      if (!sources(g + pos, rem(pos), false, s, &mux, &mux_value, &used)) return false;
      pos += used;
    }
    if (upper) {
      bool unused_mux = false;
      uint32_t unused_value = 0;
      if (!sources(g + pos, rem(pos), true, s + 3, &unused_mux, &unused_value, &used)) return false;
      pos += used;
    }
    if (pos >= total) return fail("no ISS byte");
    const uint8_t iss = g[pos++];
    Operand dst;
    if (w1p) return fail("W1 destinations are not modelled");
    if (w0p) {
      static const uint32_t kDst[] = {static_cast<uint32_t>(DstVariant::k11b6i), static_cast<uint32_t>(DstVariant::k13b11i)};
      const uint32_t v = detail::match(BitSet::kDst, kDst, 2, g + pos, rem(pos));
      if (v == 0xFFFF) return fail("a destination block the model does not recognise");
      const uint32_t len = usc_variants(BitSet::kDst)[v].bytes;
      dst.valid = true;
      if (v == static_cast<uint32_t>(DstVariant::k11b6i)) {
        dst.bank = detail::get(BitSet::kDst, DstField::kDbN1bitB0, g + pos, len);
        dst.index = detail::get(BitSet::kDst, DstField::kDN6bitB0, g + pos, len);
      } else {
        dst.bank = detail::get(BitSet::kDst, DstField::kDbN3bitB1, g + pos, len);
        dst.index = detail::get(BitSet::kDst, DstField::kDN11bitB1, g + pos, len);
      }
      pos += len;
    }
    if (!padding(g, pos, total)) return false;
    if (!exec_) {
      if (end) m_.ended = true;
      *consumed = total;
      return true;
    }

    // Execute.
    const uint32_t is5 = (iss >> 6) & 3, is4 = (iss >> 4) & 3, is3 = (iss >> 2) & 3, is2 = (iss >> 1) & 1, is1 = iss & 1;
    uint32_t is0v = 0;
    bool fte_valid = false;
    if (mux) {
      static const uint32_t kSel[6] = {0, 3, 4, 5, 1, 2};   // is0_sel: s0, s3, s4, s5, s1, s2
      if (mux_value > 5) return fail("an IS0 selector out of range");
      if (!read(s[kSel[mux_value]], &is0v)) return false;
      fte_valid = true;
    }
    uint32_t ft0 = 0, ft1 = 0, ft2 = 0;
    bool ft0_valid = false, ft1_valid = false, ft2_valid = false;
    bool direct_w0 = false;
    uint32_t w0v = 0;
    is0_ = is0v;
    is0_valid_ = fte_valid;
    madd64_ = false;
    if (has_p0) {
      if (!alu(g + p0_off, p0_v, usc_variants(BitSet::kMain)[p0_v].bytes, s, &ft0, &direct_w0, &w0v)) return false;
      ft0_valid = !direct_w0;
      if (madd64_) is0v = madd64_high_;   // FTE holds the high word
    }
    if (has_p1) {
      bool d = false;
      uint32_t unused = 0;
      if (!alu(g + p1_off, p1_v, usc_variants(BitSet::kMain)[p1_v].bytes, s + 3, &ft1, &d, &unused)) return false;
      if (d) return fail("a complex operation in phase 1 (not used by the backend)");
      ft1_valid = true;
    }
    auto sel = [&](uint32_t which, uint32_t* v) -> bool {   // 0 ft0, 1 ft1, 2 ft2, 3 fte
      const bool ok[4] = {ft0_valid, ft1_valid, ft2_valid, fte_valid};
      const uint32_t vals[4] = {ft0, ft1, ft2, is0v};
      if (which > 3 || !ok[which]) return fail("an internal source selects a feed-through nothing wrote");
      *v = vals[which];
      return true;
    };
    if (pck) {
      const uint32_t len = 2;
      const uint8_t* pp = g + pck_off;
      const uint32_t fmt = detail::get(BitSet::kMain, MainField::kPckFormat, pp, len);
      if (detail::get(BitSet::kMain, MainField::kProg, pp, len) || detail::get(BitSet::kMain, MainField::kScale, pp, len))
        return fail("a pack form the model does not run");
      const bool rtz = detail::get(BitSet::kMain, MainField::kRtz, pp, len);
      if (fmt == static_cast<uint32_t>(PckFormat::kZero)) {
        ft2 = 0;
      } else {
        uint32_t in = 0;
        if (!sel(is3 == 2 ? 3 : is3, &in)) return false;   // is3_sel: ft0, ft1, -, fte
        if (is3 == 2) return fail("an IS3 selector that does not exist");
        const float x = bitsf(in);
        if (!rtz) return fail("pack rounding other than toward zero is not modelled");
        if (fmt == static_cast<uint32_t>(PckFormat::kS32)) {
          ft2 = isnan(x) ? 0u : x >= 2147483647.0f ? 0x7FFFFFFFu : x <= -2147483648.0f ? 0x80000000u : static_cast<uint32_t>(static_cast<int32_t>(x));
        } else if (fmt == static_cast<uint32_t>(PckFormat::kU32)) {
          ft2 = isnan(x) || x <= 0 ? 0u : x >= 4294967295.0f ? 0xFFFFFFFFu : static_cast<uint32_t>(x);
        } else {
          return fail("a pack format the model does not run");
        }
      }
      ft2_valid = true;
    }
    bool ftt = false;
    if (tst_v != 0xFFFF) {
      const uint32_t len = usc_variants(BitSet::kMain)[tst_v].bytes;
      const uint8_t* tp = g + tst_off;
      const bool text = tst_v == static_cast<uint32_t>(MainVariant::kTstExt);
      const uint32_t op = text ? detail::get(BitSet::kMain, MainField::kTstOp4bit, tp, len) : detail::get(BitSet::kMain, MainField::kTstOp3bit, tp, len);
      const uint32_t type = text ? detail::get(BitSet::kMain, MainField::kTstType, tp, len) : 0;
      const bool pwen = detail::get(BitSet::kMain, MainField::kPwenTst, tp, len) == 1;
      if (text && detail::get(BitSet::kMain, MainField::kTstElem, tp, len)) return fail("element tests are not modelled");
      uint32_t a = 0, b = 0;
      if (!sel(is1 ? 3 : 0, &a)) return false;
      const bool two = op >= static_cast<uint32_t>(TstOp::kE);
      if (two && !sel(is2 ? 3 : 1, &b)) return false;
      int cmp = 0;   // -1, 0, 1, or 2 for unordered
      if (type == static_cast<uint32_t>(TstType::kF32)) {
        const float x = bitsf(a), y = two ? bitsf(b) : 0.0f;
        cmp = (isnan(x) || isnan(y)) ? 2 : x < y ? -1 : x > y ? 1 : 0;
      } else if (type == static_cast<uint32_t>(TstType::kU32)) {
        const uint32_t y = two ? b : 0;
        cmp = a < y ? -1 : a > y ? 1 : 0;
      } else if (type == static_cast<uint32_t>(TstType::kS32)) {
        const int32_t x = static_cast<int32_t>(a), y = two ? static_cast<int32_t>(b) : 0;
        cmp = x < y ? -1 : x > y ? 1 : 0;
      } else {
        return fail("a test type the model does not run");
      }
      switch (static_cast<TstOp>(op)) {
        case TstOp::kZ: case TstOp::kE: ftt = cmp == 0; break;
        case TstOp::kGz: case TstOp::kG: ftt = cmp == 1; break;
        case TstOp::kGez: case TstOp::kGe: ftt = cmp == 1 || cmp == 0; break;
        case TstOp::kNe: ftt = cmp != 0; break;
        case TstOp::kL: ftt = cmp == -1; break;
        case TstOp::kLe: ftt = cmp == -1 || cmp == 0; break;
        default: return fail("a test the model does not run");
      }
      if (pwen) m_.p0 = ftt;
    }
    // W0.
    uint32_t w0 = 0;
    bool w0_valid = false;
    if (mov_v != 0xFFFF) {
      if (tst_v == 0xFFFF) return fail("a conditional move without a test");
      if (mov_v != static_cast<uint32_t>(MainVariant::kMovc)) return fail("an extended conditional move (not used by the backend)");
      const uint32_t movw0 = detail::get(BitSet::kMain, MainField::kMovw0, g + mov_off, 1);
      if (!sel(ftt ? movw0 : is4, &w0)) return false;
      w0_valid = true;
    } else if (direct_w0) {
      w0 = w0v;
      w0_valid = true;
    } else if (has_p0 || has_p2 || uvsw_reads) {
      if (!sel(is4, &w0)) return false;
      w0_valid = true;
    }
    (void)is5;
    // Backend.
    if (has_be) {
      const uint8_t* bp = g + be_off;
      const uint32_t len = usc_variants(BitSet::kBackend)[be_variant].bytes;
      switch (static_cast<BackendVariant>(be_variant)) {
        case BackendVariant::kUvswWriteImm:
        case BackendVariant::kUvswWriteEmitEndtaskImm: {
          if (detail::get(BitSet::kBackend, BackendField::kDsel, bp, len) != 0) return fail("UVSW of W1 (not used)");
          const uint32_t addr = detail::get(BitSet::kBackend, BackendField::kImmAddrUvsw, bp, len);
          if (!w0_valid) return fail("UVSW with no W0");
          m_.vo[addr] = w0;
          m_.vo_written[addr] = true;
          ++m_.uvsw_groups;
          if (be_variant == static_cast<uint32_t>(BackendVariant::kUvswWriteEmitEndtaskImm)) m_.endtask = true;
          break;
        }
        case BackendVariant::kUvswEmitEndtask:
          m_.endtask = true;
          break;
        case BackendVariant::kVistestDepthf:
          // UscSemantics section 10: depth feedback from W0.
          if (!w0_valid) return fail("DEPTHF with no W0");
          if (m_.depthf_groups != 0) return fail("a second DEPTHF in one instance");
          m_.depth = w0;
          ++m_.depthf_groups;
          break;
        case BackendVariant::kFitr: {
          const bool p = detail::get(BitSet::kBackend, BackendField::kPFitr, bp, len);
          if (detail::get(BitSet::kBackend, BackendField::kDrc, bp, len) != 0 || detail::get(BitSet::kBackend, BackendField::kSatFitr, bp, len) ||
              detail::get(BitSet::kBackend, BackendField::kIterMode, bp, len) != 0)
            return fail("a FITR form the model does not run");
          const uint32_t count = detail::get(BitSet::kBackend, BackendField::kCountFitr, bp, len);
          if (!s[0].valid || s[0].bank != static_cast<uint32_t>(Regbank::kCoeff) || !s[3].valid || s[3].bank != static_cast<uint32_t>(Regbank::kTemp))
            return fail("FITR operands of the wrong banks");
          if (p && (!s[2].valid || s[2].bank != static_cast<uint32_t>(Regbank::kCoeff))) return fail("FITRP without a W coefficient register");
          for (uint32_t k = 0; k < count; ++k) {
            const uint32_t c0 = s[0].index + 4 * k;
            if (c0 + 2 >= UscMachine::kCoeff || s[3].index + k >= UscMachine::kTemps) return fail("FITR out of range");
            float v = bitsf(m_.coeff[c0]) * m_.x + bitsf(m_.coeff[c0 + 1]) * m_.y + bitsf(m_.coeff[c0 + 2]);
            if (p) {
              const uint32_t w = s[2].index;
              v /= bitsf(m_.coeff[w]) * m_.x + bitsf(m_.coeff[w + 1]) * m_.y + bitsf(m_.coeff[w + 2]);
            }
            m_.temp[s[3].index + k] = fbits(v);
            m_.temp_defined[s[3].index + k] = true;
            m_.temp_pending[s[3].index + k] = true;
          }
          ++m_.fitr_groups;
          break;
        }
        case BackendVariant::kSmpBrief: case BackendVariant::kSmpExta: case BackendVariant::kSmpExtab: case BackendVariant::kSmpExtabc:
          if (!sample(bp, be_variant, len, s)) return false;
          break;
        default:
          return fail("a backend instruction the model does not run");
      }
    }
    if (dst.valid) {
      if (!w0_valid) return fail("a destination with nothing in W0");
      if (!write(dst, w0)) return false;
    }
    if (end) m_.ended = true;
    *consumed = total;
    return true;
  }

  // SMP (UscSemantics section 10): image state at S0 and sampler state at S2 (four shared registers each), coordinates from S1 on (the
  // dimension's count, then the layer with .ARRAY), the LOD at S3 with bias / replace, the channels to S4 on (pending until WDF).
  bool sample(const uint8_t* bp, uint32_t variant, uint32_t len, const Operand* s) {
    const BitSet B = BitSet::kBackend;
    auto g = [&](BackendField f) { return detail::get(B, f, bp, len); };
    const bool exta = variant != static_cast<uint32_t>(BackendVariant::kSmpBrief);
    const bool extb = variant == static_cast<uint32_t>(BackendVariant::kSmpExtab) || variant == static_cast<uint32_t>(BackendVariant::kSmpExtabc);
    const bool extc = variant == static_cast<uint32_t>(BackendVariant::kSmpExtabc);
    const uint32_t dmn = g(BackendField::kDmn), chan = g(BackendField::kChan), lodm = g(BackendField::kLodm);
    const bool pplod = exta && g(BackendField::kPplod), array = extc && g(BackendField::kArray);
    if (g(BackendField::kDrc) != 0) return fail("SMP on a data-return counter the program never waits for");
    if (!g(BackendField::kFcnorm)) return fail("SMP without FCNORM (integer texel data) is not modelled");
    if (exta && (g(BackendField::kProj) || g(BackendField::kSbmode) || g(BackendField::kNncoords) || g(BackendField::kSno) || g(BackendField::kSoo) ||
                 g(BackendField::kTao)))
      return fail("an SMP modifier the model does not run");
    if (extb && (g(BackendField::kF16) || g(BackendField::kSwap) || g(BackendField::kCachemodeSmpLdSt) || g(BackendField::kSmpW))) return fail("an SMP option the model does not run");
    if (extc && g(BackendField::kInteger)) return fail("integer coordinates are not modelled");
    if (dmn == 0) return fail("SMP with no dimension");
    if (lodm == static_cast<uint32_t>(Lodm::kGradients)) return fail("SMP with gradients is not modelled");
    if (lodm != static_cast<uint32_t>(Lodm::kNormal) && !pplod) return fail("a task-wide LOD is not modelled");
    for (uint32_t k : {0u, 1u, 2u, 4u}) {
      if (!s[k].valid) return fail("SMP without its operands");
    }
    if (s[0].bank != static_cast<uint32_t>(Regbank::kShared) || s[2].bank != static_cast<uint32_t>(Regbank::kShared)) return fail("texture or sampler state outside the shared registers");
    if (s[1].bank != static_cast<uint32_t>(Regbank::kTemp) || s[4].bank != static_cast<uint32_t>(Regbank::kTemp)) return fail("SMP coordinates or destination outside the temporaries");
    if (s[0].index + 4 > UscMachine::kShared || s[2].index + 4 > UscMachine::kShared) return fail("state out of range");
    const uint32_t n = dmn + (array ? 1u : 0u);
    if (s[1].index + n > UscMachine::kTemps || s[4].index + chan > UscMachine::kTemps) return fail("SMP registers out of range");
    float coord[4] = {};
    for (uint32_t k = 0; k < n; ++k) {
      uint32_t v = 0;
      if (!read(Operand{true, s[1].bank, s[1].index + k}, &v)) return false;
      coord[k] = bitsf(v);
    }
    float lod = m_.implicit_lod;
    if (lodm != static_cast<uint32_t>(Lodm::kNormal)) {
      uint32_t v = 0;
      if (!s[3].valid || !read(s[3], &v)) return fail("SMP without its LOD");
      lod = lodm == static_cast<uint32_t>(Lodm::kBias) ? lod + bitsf(v) : bitsf(v);
    }
    tpu::Texture t;
    if (!tpu::decode(&m_.shared[s[0].index], &m_.shared[s[2].index], &t, &m_.error)) return false;
    // TEXTYPE 1D 0, 2D 1, 3D 2, CUBE 3 against the dimension.
    const uint32_t want_dmn = t.textype == 0 ? 1u : t.textype == 1 || t.textype == 4 ? 2u : 3u;
    if (dmn != want_dmn) return fail("the SMP dimension does not match the texture type");
    if (tpu::texel_bytes(t.format) == 0) return fail("a texture format the TPU model does not read");
    // Cube maps: the face by the major axis (+X, -X, +Y, -Y, +Z, -Z), its two coordinates; then 2D on that face.
    uint32_t dims = dmn;
    uint32_t layer = 0;
    float u[3] = {coord[0], coord[1], coord[2]};
    uint32_t face = 0;
    if (t.textype == 3) {
      const float x = coord[0], y = coord[1], z = coord[2], ax = fabsf(x), ay = fabsf(y), az = fabsf(z);
      float sc, tc, ma;
      if (ax >= ay && ax >= az) { face = x >= 0 ? 0 : 1; ma = ax; sc = x >= 0 ? -z : z; tc = -y; }
      else if (ay >= az) { face = y >= 0 ? 2 : 3; ma = ay; sc = x; tc = y >= 0 ? z : -z; }
      else { face = z >= 0 ? 4 : 5; ma = az; sc = z >= 0 ? x : -x; tc = -y; }
      if (ma == 0) return fail("a cube coordinate of length 0");
      u[0] = (sc / ma + 1) * 0.5f;
      u[1] = (tc / ma + 1) * 0.5f;
      dims = 2;
    }
    uint32_t layers = 1;
    if (array) {
      layers = t.depth;
      const float l = floorf(coord[dmn] + 0.5f);
      layer = l <= 0 ? 0u : l >= static_cast<float>(layers - 1) ? layers - 1 : static_cast<uint32_t>(l);
    } else if (t.textype != 2 && t.depth != 1) {
      return fail("a depth on a texture that is neither 3D nor an array");
    }
    const uint32_t faces = t.textype == 3 ? 6u : 1u;
    lod += t.bias;
    lod = lod < t.minlod ? t.minlod : lod > t.maxlod ? t.maxlod : lod;
    const float max_level = static_cast<float>(t.levels - 1);
    if (lod > max_level) lod = max_level;
    // Level offsets in the linear layout.
    auto level_size = [&](uint32_t base, uint32_t l) { const uint32_t v = base >> l; return v == 0 ? 1u : v; };
    const uint32_t bpt = tpu::texel_bytes(t.format);
    auto level_dim = [&](uint32_t l, uint32_t* w, uint32_t* h, uint32_t* d) {
      *w = level_size(t.width, l);
      *h = dims >= 2 ? level_size(t.height, l) : 1u;
      *d = t.textype == 2 ? level_size(t.depth, l) : 1u;
    };
    auto level_offset = [&](uint32_t level) {
      uint64_t off = 0;
      for (uint32_t l = 0; l < level; ++l) {
        uint32_t w, h, d;
        level_dim(l, &w, &h, &d);
        off += uint64_t{w} * h * d * faces * layers * bpt;
      }
      return off;
    };
    auto fetch_texel = [&](uint32_t level, uint32_t x, uint32_t y, uint32_t z, float out[4]) -> bool {
      uint32_t w, h, d;
      level_dim(level, &w, &h, &d);
      const uint64_t slice = (uint64_t{layer} * faces + face) * d + z;
      const uint64_t row = t.row_texels != 0 ? t.row_texels : w;   // (a STRIDE image has one level)
      const uint64_t addr = t.address + level_offset(level) + ((slice * h + y) * row + x) * bpt;
      const uint8_t* p = nullptr;
      if (m_.memory && addr >= m_.memory_base && addr - m_.memory_base + bpt <= m_.memory_size) p = m_.memory + (addr - m_.memory_base);
      else if (m_.memory2 && addr >= m_.memory2_base && addr - m_.memory2_base + bpt <= m_.memory2_size) p = m_.memory2 + (addr - m_.memory2_base);
      if (p == nullptr) return fail("a texel outside the texture memory");
      float c[4] = {0, 0, 0, 1};
      switch (t.format) {
        case 12: for (uint32_t k = 0; k < 4; ++k) c[k] = p[k] / 255.0f; break;
        case 0: c[0] = p[0] / 255.0f; break;
        case 18: memcpy(&c[0], p, 4); break;
        case 61: memcpy(c, p, 16); break;
        default: return fail("a texture format the TPU model does not read");
      }
      for (uint32_t k = 0; k < 4; ++k) {
        const uint32_t sw = t.swiz[k];
        out[k] = sw <= 3 ? c[sw] : sw == 4 ? 1.0f : 0.0f;
      }
      return true;
    };
    auto filter_level = [&](uint32_t level, uint32_t filter, float out[4]) -> bool {
      uint32_t size[3];
      level_dim(level, &size[0], &size[1], &size[2]);
      int32_t i0[3] = {0, 0, 0};
      float frac[3] = {0, 0, 0};
      const uint32_t fd = t.textype == 2 ? 3u : dims;
      for (uint32_t a = 0; a < fd; ++a) {
        const float x = u[a] * static_cast<float>(size[a]);
        if (filter == 0) {
          i0[a] = static_cast<int32_t>(floorf(x));
        } else {
          const float xs = x - 0.5f;
          i0[a] = static_cast<int32_t>(floorf(xs));
          frac[a] = xs - floorf(xs);
        }
      }
      if (filter > 1) return fail("bicubic filtering is not modelled");
      for (uint32_t k = 0; k < 4; ++k) out[k] = 0;
      const uint32_t taps = filter == 0 ? 1u : 1u << fd;
      for (uint32_t tap = 0; tap < taps; ++tap) {
        uint32_t idx[3] = {0, 0, 0};
        float weight = 1;
        for (uint32_t a = 0; a < fd; ++a) {
          const uint32_t hi = (tap >> a) & 1;
          // Cube faces clamp to their edge (seamless filtering is not modelled).
          if (!tpu::wrap(i0[a] + static_cast<int32_t>(hi), size[a], t.textype == 3 ? 2u : t.addr[a], &idx[a])) return fail("an address mode the TPU model does not run");
          weight *= filter == 0 ? 1.0f : (hi ? frac[a] : 1 - frac[a]);
        }
        float c[4];
        if (!fetch_texel(level, idx[0], idx[1], idx[2], c)) return false;
        for (uint32_t k = 0; k < 4; ++k) out[k] += weight * c[k];
      }
      return true;
    };
    float result[4];
    const uint32_t filter = lod > 0 ? t.min : t.mag;
    if (!t.mipfilter || lod <= 0) {
      // The nearest level (mipfilter clear: a point between levels), level 0 for a magnified lookup.
      uint32_t level = lod <= 0.5f ? 0u : static_cast<uint32_t>(ceilf(lod + 0.5f)) - 1u;
      if (level > t.levels - 1) level = t.levels - 1;
      if (t.mipfilter) level = 0;
      if (!filter_level(level, filter, result)) return false;
    } else {
      const uint32_t l0 = static_cast<uint32_t>(floorf(lod));
      const uint32_t l1 = l0 + 1 > t.levels - 1 ? t.levels - 1 : l0 + 1;
      const float f = lod - floorf(lod);
      float a[4], b[4];
      if (!filter_level(l0, filter, a) || !filter_level(l1, filter, b)) return false;
      for (uint32_t k = 0; k < 4; ++k) result[k] = a[k] * (1 - f) + b[k] * f;
    }
    for (uint32_t k = 0; k < chan; ++k) {
      m_.temp[s[4].index + k] = fbits(result[k]);
      m_.temp_defined[s[4].index + k] = true;
      m_.temp_pending[s[4].index + k] = true;
    }
    ++m_.smp_groups;
    m_.smp_dmn = dmn;
    m_.smp_lodm = lodm;
    m_.smp_array = array;
    m_.smp_pplod = pplod;
    return true;
  }

  // A bitwise group (UscSemantics section 1 and 8): phases 2, 1, 0 in that order up to `da`, the lower sources when phase 0 is there, the
  // upper ones when phase 1 or 2 is, no ISS, then the destination. Phase 0 passes S2 to FT2 (only the all-bypass form is modelled), phase 1
  // FT4 = FT2 op S3, phase 2 FT5 = FT4 shifted by S4; W0 takes the output of the last phase present. A shift count above 31 is refused, as
  // the hardware's behaviour for it is not documented.
  bool bitwise(const uint8_t* g, uint32_t total, uint32_t da, uint32_t opcnt, uint32_t w0p, uint32_t w1p, uint32_t end, uint32_t* consumed) {
    const BitSet B = BitSet::kBitwise;
    const bool has_p0 = opcnt & static_cast<uint32_t>(Opcnt::kP0), has_p1 = opcnt & static_cast<uint32_t>(Opcnt::kP1),
               has_p2 = opcnt & static_cast<uint32_t>(Opcnt::kP2);
    if (opcnt == 0) return fail("a bitwise group with no phase");
    uint32_t pos = 3;
    auto rem = [&](uint32_t at) { return at <= total ? total - at : 0u; };
    uint32_t p2_off = 0, p1_off = 0, p0_off = 0;
    if (has_p2) {
      static const uint32_t kP2[] = {static_cast<uint32_t>(BitwiseVariant::kPhase2)};
      if (detail::match(B, kP2, 1, g + pos, rem(pos)) == 0xFFFF) return fail("a bitwise phase-2 instruction the model does not recognise");
      p2_off = pos++;
    }
    if (has_p1) {
      static const uint32_t kP1[] = {static_cast<uint32_t>(BitwiseVariant::kPhase1)};
      if (detail::match(B, kP1, 1, g + pos, rem(pos)) == 0xFFFF) return fail("a bitwise phase-1 instruction the model does not recognise");
      p1_off = pos++;
    }
    if (has_p0) {
      static const uint32_t kP0[] = {static_cast<uint32_t>(BitwiseVariant::kPhase0Src)};
      if (detail::match(B, kP0, 1, g + pos, rem(pos)) == 0xFFFF) return fail("a bitwise phase-0 form the model does not run (immediates)");
      p0_off = pos++;
    }
    if (pos != da) return fail("the decode-assist offset does not point past the bitwise phases");
    Operand s[6];
    bool mux = false;
    uint32_t mux_value = 0, used = 0;
    if (has_p0) {
      if (!sources(g + pos, rem(pos), false, s, &mux, &mux_value, &used)) return false;
      if (mux && mux_value != 0) return fail("an IS0 selector in a bitwise group");
      pos += used;
    }
    if (has_p1 || has_p2) {
      if (!sources(g + pos, rem(pos), true, s + 3, &mux, &mux_value, &used)) return false;
      pos += used;
    }
    if (w1p) return fail("W1 destinations are not modelled");
    Operand dst;
    if (w0p && !destination(g, &pos, total, &dst)) return false;
    if (!padding(g, pos, total)) return false;
    if (!exec_) {
      if (end) m_.ended = true;
      *consumed = total;
      return true;
    }

    uint32_t ft2 = 0, ft4 = 0, ft5 = 0;
    bool ft2_valid = false, ft4_valid = false, ft5_valid = false;
    if (has_p0) {
      const uint8_t* p = g + p0_off;
      if (detail::get(B, BitwiseField::kCountOp, p, 1) != static_cast<uint32_t>(CountOp::kByp) ||
          detail::get(B, BitwiseField::kBitmaskSrcOp, p, 1) != static_cast<uint32_t>(BitmaskSrcOp::kByp) ||
          detail::get(B, BitwiseField::kShift1Op, p, 1) != static_cast<uint32_t>(Shift1Op::kByp))
        return fail("a bitwise phase-0 operation the model does not run");
      if (!read(s[2], &ft2)) return false;
      ft2_valid = true;
    }
    if (has_p1) {
      const uint8_t* p = g + p1_off;
      if (detail::get(B, BitwiseField::kMska, p, 1) || detail::get(B, BitwiseField::kMskb, p, 1)) return fail("masked logical operands are not modelled");
      if (!ft2_valid) return fail("a logical operation on an FT2 nothing wrote");
      uint32_t b = 0;
      if (!read(s[3], &b)) return false;
      switch (static_cast<LogicalOp>(detail::get(B, BitwiseField::kLogicalOp, p, 1))) {
        case LogicalOp::kOr: ft4 = ft2 | b; break;
        case LogicalOp::kAnd: ft4 = ft2 & b; break;
        case LogicalOp::kXor: ft4 = ft2 ^ b; break;
        case LogicalOp::kNor: ft4 = ~(ft2 | b); break;
        case LogicalOp::kNand: ft4 = ~(ft2 & b); break;
        case LogicalOp::kXnor: ft4 = ~(ft2 ^ b); break;
        default: return fail("a logical operation the model does not run");
      }
      ft4_valid = true;
    }
    if (has_p2) {
      const uint8_t* p = g + p2_off;
      if (detail::get(B, BitwiseField::kPwen, p, 1)) return fail("predicate writes are not modelled");
      if (!ft4_valid) return fail("a shift of an FT4 nothing wrote");
      uint32_t n = 0;
      if (!read(s[4], &n)) return false;
      if (n > 31) return fail("a shift count above 31 (undocumented)");
      switch (static_cast<Shift2Op>(detail::get(B, BitwiseField::kShift2Op, p, 1))) {
        case Shift2Op::kLsl: ft5 = ft4 << n; break;
        case Shift2Op::kShr: ft5 = ft4 >> n; break;
        case Shift2Op::kRol: ft5 = n == 0 ? ft4 : (ft4 << n) | (ft4 >> (32 - n)); break;
        case Shift2Op::kAsrTwb: ft5 = static_cast<uint32_t>(static_cast<int32_t>(ft4) >> n); break;
        default: return fail("a second-shift operation the model does not run");
      }
      ft5_valid = true;
    }
    if (dst.valid) {
      if (!ft4_valid && !ft5_valid) return fail("a bitwise destination with nothing in W0");
      if (!write(dst, ft5_valid ? ft5 : ft4)) return false;
    }
    ++m_.bitwise_groups;
    if (end) m_.ended = true;
    *consumed = total;
    return true;
  }

  // A CND control group: the instruction byte, the lower sources (S0 the mask count, S2 the new count for sm), the destination W0.
  bool cnd(const uint8_t* g, uint32_t total, uint32_t da, uint32_t misc, uint32_t w0p, uint32_t w1p, uint32_t* consumed) {
    const BitSet C = BitSet::kCtrl;
    uint32_t pos = 3;
    if (misc != 0) return fail("a CND with miscellaneous control bits");
    static const uint32_t kCnd[] = {static_cast<uint32_t>(CtrlVariant::kCnd)};
    if (detail::match(C, kCnd, 1, g + pos, pos < total ? total - pos : 0u) == 0xFFFF) return fail("a CND instruction with reserved bits set");
    const uint8_t* ip = g + pos;
    pos += 1;
    if (da != pos) return fail("the decode-assist offset of a CND group is wrong");
    Operand s[3];
    bool mux = false;
    uint32_t mux_value = 0, used = 0;
    if (!sources(g + pos, pos < total ? total - pos : 0u, false, s, &mux, &mux_value, &used)) return false;
    if (mux && mux_value != 0) return fail("an IS0 selector in a control group");
    pos += used;
    if (w1p || !w0p) return fail("a CND without exactly its W0 destination");
    Operand dst;
    if (!destination(g, &pos, total, &dst)) return false;
    if (!padding(g, pos, total)) return false;
    ++m_.cnd_groups;
    if (!exec_) {
      *consumed = total;
      return true;
    }
    const uint32_t adjust = detail::get(C, CtrlField::kAdjust, ip, 1);
    bool c = false;
    switch (static_cast<Pcnd>(detail::get(C, CtrlField::kPcnd, ip, 1))) {
      case Pcnd::kAlways: c = true; break;
      case Pcnd::kP0True: c = m_.p0; break;
      case Pcnd::kNever: c = false; break;
      case Pcnd::kP0False: c = !m_.p0; break;
    }
    uint32_t count = 0;
    if (!read(s[0], &count)) return false;
    switch (static_cast<Cndinst>(detail::get(C, CtrlField::kCndinst, ip, 1))) {
      case Cndinst::kSt:
        if (c && count == 0) { m_.pe = true; } else { count += adjust; m_.pe = false; }
        break;
      case Cndinst::kEf:
        if (count == 0) { count += adjust; m_.pe = adjust == 0; }
        else if (c && count == 1) { count = 0; m_.pe = true; }
        else { m_.pe = false; }
        break;
      case Cndinst::kSm: {
        uint32_t n = 0;
        if (!read(s[2], &n)) return false;
        if (c && count == 0) { count = n; m_.pe = n == 0; } else { m_.pe = count == 0; }
        break;
      }
      case Cndinst::kEnd:
        if (count > adjust) { count -= adjust; m_.pe = false; } else { count = 0; m_.pe = true; }
        break;
      default:
        return fail("a CND instruction the model does not run (loops and calls)");
    }
    if (!write(dst, count)) return false;
    *consumed = total;
    return true;
  }

  bool destination(const uint8_t* g, uint32_t* pos, uint32_t total, Operand* dst) {
    static const uint32_t kDst[] = {static_cast<uint32_t>(DstVariant::k11b6i), static_cast<uint32_t>(DstVariant::k13b11i)};
    const uint32_t at = *pos;
    const uint32_t v = detail::match(BitSet::kDst, kDst, 2, g + at, at <= total ? total - at : 0u);
    if (v == 0xFFFF) return fail("a destination block the model does not recognise");
    const uint32_t len = usc_variants(BitSet::kDst)[v].bytes;
    dst->valid = true;
    if (v == static_cast<uint32_t>(DstVariant::k11b6i)) {
      dst->bank = detail::get(BitSet::kDst, DstField::kDbN1bitB0, g + at, len);
      dst->index = detail::get(BitSet::kDst, DstField::kDN6bitB0, g + at, len);
    } else {
      dst->bank = detail::get(BitSet::kDst, DstField::kDbN3bitB1, g + at, len);
      dst->index = detail::get(BitSet::kDst, DstField::kDN11bitB1, g + at, len);
    }
    *pos = at + len;
    return true;
  }

  // One 0xFF for an odd body, then alignment padding: 0xF0 | (bytes / 2) and bytes - 1 of 0xFF.
  bool padding(const uint8_t* g, uint32_t pos, uint32_t total) {
    if (pos > total) return fail("a group longer than its length field");
    if (pos & 1) {
      if (g[pos] != 0xFF) return fail("odd-length padding is not 0xFF");
      ++pos;
    }
    if (pos == total) return true;
    const uint32_t extra = total - pos;
    if (g[pos] != (0xF0 | (extra / 2))) return fail("alignment padding of the wrong length");
    for (uint32_t k = 1; k < extra; ++k) {
      if (g[pos + k] != 0xFF) return fail("alignment padding is not 0xFF");
    }
    return true;
  }

  UscMachine& m_;
  uint32_t is0_ = 0, madd64_high_ = 0;
  bool is0_valid_ = false, madd64_ = false;
  bool exec_ = true;   // the current group runs (its cc against Pe and P0)
};

}  // namespace pvrroguetest
