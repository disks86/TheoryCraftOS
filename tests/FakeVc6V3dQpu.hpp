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

// A model of one V3D 4.2 or 7.1 QPU (16 lanes, one thread) that runs the code the shader compiler emits, written from
// docs/Hardware/Broadcom/VideoCoreVIandVII.Qpu.md without the unit's decoder: it reads the bit fields itself and knows the ops it is given by
// their opcode and selector values in the companion's tables. It models the latencies the companion states and reports a read that comes too
// early (an SFU result in the next instruction, ldvary's C coefficient before two instructions, a signal load before one), an op or address it
// does not know, and a uniform stream that runs out. Inputs: uniforms, the fragment payload, varyings (W-multiplied term and C per word), VPM
// rows, a sampler callback; outputs: VPM rows, TLB writes, the sample mask.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <array>
#include <deque>
#include <functional>
#include <map>
#include <new>
#include <string>
#include <vector>
#include "Allocators/IAllocator.hpp"

namespace vc6test {

// A host allocator that can be told to fail after a number of allocations (failure-path tests).
class HostAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return allocate_aligned(size, 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (size == 0) return nullptr;
    if (fail_after_ >= 0 && allocations_ >= fail_after_) return nullptr;
    ++allocations_;
    void* p = nullptr;
    if (posix_memalign(&p, alignment < sizeof(void*) ? sizeof(void*) : alignment, size) != 0) return nullptr;
    return p;
  }
  void deallocate(void* p) override { free(p); }
  void fail_after(int64_t n) {
    fail_after_ = n;
    allocations_ = 0;
  }
  int64_t allocations() const { return allocations_; }

 private:
  int64_t fail_after_ = -1;
  int64_t allocations_ = 0;
};

using Lanes = std::array<uint32_t, 16>;

inline uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}
inline float bitsf(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}
inline uint16_t f16(float f) {
  // round to nearest even float32 -> float16 (normal range and zero, which is all the tests need)
  const uint32_t x = fbits(f);
  const uint32_t sign = x >> 16 & 0x8000;
  const int32_t exp = int32_t(x >> 23 & 0xFF) - 127 + 15;
  uint32_t mant = x & 0x7FFFFF;
  if ((x & 0x7FFFFFFF) == 0) return uint16_t(sign);
  if (exp <= 0) return uint16_t(sign);
  if (exp >= 31) return uint16_t(sign | 0x7C00);
  uint32_t h = sign | uint32_t(exp) << 10 | mant >> 13;
  const uint32_t rest = mant & 0x1FFF;
  if (rest > 0x1000 || (rest == 0x1000 && (h & 1))) ++h;
  return uint16_t(h);
}

struct TmuRequest {
  std::vector<uint32_t> config;   // the wrtmuc words in order (P0, P1, P2)
  std::map<uint32_t, Lanes> writes;   // magic address -> value (tmut, tmur, tmui, tmub, ...)
  uint32_t retire = 0;            // tmus / tmuscm / ...
};

struct TlbWrite {
  uint32_t spec = 0;              // the specifier byte that applied to the output this write starts or continues
  bool loaded = false;            // tlbu: a specifier word was taken from the uniforms
  Lanes value{};
};

class QpuModel {
 public:
  explicit QpuModel(int version) : v_(version) {
    for (auto& r : rf_) r.fill(0);
    for (auto& a : acc_) a.fill(0);
    msf_.fill(1);
    for (uint32_t l = 0; l < 16; ++l) {
      fxcd_[l] = float(l % 4) + 0.5f;
      fycd_[l] = float(l / 4) + 0.5f;
    }
  }

  // inputs
  std::vector<uint32_t> uniforms;
  struct Varying {
    std::array<float, 16> term{};
    std::array<float, 16> c{};
  };
  std::vector<Varying> varyings;
  std::map<uint32_t, Lanes> vpm_in;
  std::function<void(const TmuRequest&, uint32_t (*out)[16])> sampler;
  std::array<bool, 16> revf{};
  std::array<float, 16> fxcd_{}, fycd_{};
  // outputs
  std::map<uint32_t, Lanes> vpm_out;
  std::vector<TlbWrite> tlb;
  std::vector<TmuRequest> tmu_requests;
  std::array<uint32_t, 16> msf_{};
  bool vpmwt_seen = false;
  std::string error;
  size_t uniforms_used = 0, varyings_used = 0;
  uint32_t executed = 0;

  void set_payload(float w, float centroid_w, float z) {
    for (uint32_t l = 0; l < 16; ++l) {
      rf_[v_ == 42 ? 0 : 3][l] = fbits(w);
      rf_[1][l] = fbits(centroid_w);
      rf_[2][l] = fbits(z);
    }
  }
  void set_register(uint32_t r, const Lanes& v) { rf_[r] = v; }
  const Lanes& reg(uint32_t r) const { return rf_[r]; }

  bool run(const std::vector<uint64_t>& code, uint32_t start = 0) {
    int64_t end = -1;
    for (uint32_t i = start; i < code.size(); ++i) {
      land(i);
      if (!step(code[i], i)) return false;
      ++executed;
      if (thrsw_now_) end = int64_t(i) + 3;
      if (end >= 0 && int64_t(i) + 1 == end) {
        land(i + 1);
        land(i + 2);
        return true;
      }
    }
    error = "the program ran past its end without a thread end";
    return false;
  }

 private:
  struct Pending {
    uint32_t at;     // visible from this instruction on
    int kind;        // 0 rf, 1 accumulator
    uint32_t index;
    Lanes value;
  };

  bool fail(const std::string& why, uint32_t i) {
    if (error.empty()) error = why + " at " + std::to_string(i);
    return false;
  }

  void land(uint32_t i) {
    for (size_t k = 0; k < pending_.size();) {
      if (pending_[k].at <= i) {
        if (pending_[k].kind == 0) rf_[pending_[k].index] = pending_[k].value;
        else acc_[pending_[k].index] = pending_[k].value;
        pending_.erase(pending_.begin() + long(k));
      } else {
        ++k;
      }
    }
  }
  bool is_pending(int kind, uint32_t index) const {
    for (const Pending& p : pending_)
      if (p.kind == kind && p.index == index) return true;
    return false;
  }
  void later(uint32_t at, int kind, uint32_t index, const Lanes& v) { pending_.push_back(Pending{at, kind, index, v}); }

  bool take_uniform(uint32_t* w, uint32_t i) {
    if (uniforms_used >= uniforms.size()) return fail("the uniform stream ran out", i);
    *w = uniforms[uniforms_used++];
    return true;
  }

  // Reads an operand. 4.2: mux 0-5 r0-r5, 6 raddr_a, 7 raddr_b (or the small immediate). 7.1: a register address or a small immediate.
  bool read42(uint32_t mux, uint32_t ra, uint32_t rb, bool imm_b, Lanes* out, uint32_t i) {
    if (mux < 6) {
      if (is_pending(1, mux)) return fail("r" + std::to_string(mux) + " read before its value arrived", i);
      *out = acc_[mux];
      return true;
    }
    if (mux == 7 && imm_b) {
      out->fill(small_imm(rb));
      return true;
    }
    const uint32_t r = mux == 6 ? ra : rb;
    if (is_pending(0, r)) return fail("rf" + std::to_string(r) + " read before its value arrived", i);
    *out = rf_[r];
    return true;
  }
  bool read71(uint32_t raddr, bool imm, Lanes* out, uint32_t i) {
    if (imm) {
      out->fill(small_imm(raddr));
      return true;
    }
    if (is_pending(0, raddr)) return fail("rf" + std::to_string(raddr) + " read before its value arrived", i);
    *out = rf_[raddr];
    return true;
  }
  static uint32_t small_imm(uint32_t index) {
    if (index < 16) return index;
    if (index < 32) return uint32_t(int32_t(index) - 32);
    return fbits(ldexpf(1.0f, int(index) - 40));
  }

  void flags(uint32_t pf, const Lanes& result, const Lanes& a, const Lanes& b, int kind) {
    // kind 0 integer result, 1 fcmp(a, b), 2 fmov (float result), 3 sub, 4 min
    if (pf == 0) return;
    for (uint32_t l = 0; l < 16; ++l) {
      bool f = false;
      if (kind == 1) {
        const float x = bitsf(a[l]), y = bitsf(b[l]);
        f = pf == 1 ? x == y : pf == 2 ? x < y : x <= y;
      } else if (kind == 2) {
        const float x = bitsf(result[l]);
        f = pf == 1 ? x == 0.0f : pf == 2 ? x < 0.0f : false;
      } else {
        if (pf == 1) f = result[l] == 0;
        else if (pf == 2) f = (result[l] >> 31) != 0;
        else if (kind == 3) f = a[l] < b[l];
        else if (kind == 4) f = int32_t(a[l]) > int32_t(b[l]);
      }
      fb_[l] = fa_[l];
      fa_[l] = f;
    }
  }
  bool cond_on(uint32_t cond, uint32_t l) const {
    switch (cond) {
      case 1: return fa_[l];
      case 2: return fb_[l];
      case 3: return !fa_[l];
      case 4: return !fb_[l];
      default: return true;
    }
  }

  // Writes an ALU result to its destination (register or magic) under the condition.
  bool write(bool magic, uint32_t waddr, const Lanes& value, uint32_t cond, uint32_t i, uint32_t latency, bool* sfu) {
    Lanes v = value;
    if (!magic) {
      Lanes old = rf_[waddr];
      for (const Pending& p : pending_)
        if (p.kind == 0 && p.index == waddr) old = p.value;
      for (uint32_t l = 0; l < 16; ++l) v[l] = cond_on(cond, l) ? value[l] : old[l];
      later(i + latency, 0, waddr, v);
      return true;
    }
    if (cond != 0 && waddr != 6) return fail("a conditional magic write", i);
    if (v_ == 42 && waddr <= 5) {
      later(i + 1, 1, waddr, v);
      return true;
    }
    switch (waddr) {
      case 6: return true;
      case 7: case 8: {
        TlbWrite w;
        if (waddr == 8) {
          uint32_t word;
          if (!take_uniform(&word, i)) return false;
          spec_reg_ = word;
          w.loaded = true;
          words_left_ = 0;
        }
        if (words_left_ == 0) {
          current_spec_ = spec_reg_ & 0xFF;
          spec_reg_ = spec_reg_ >> 8 | 0xFF000000u;
          const uint32_t type = current_spec_ >> 6;
          words_left_ = type == 3 ? ((current_spec_ & 1) ? 2 : 1) : type == 2 ? 1 : (current_spec_ & 3) + 1;
        }
        w.spec = current_spec_;
        w.value = v;
        tlb.push_back(w);
        --words_left_;
        return true;
      }
      case 19: case 20: case 21: case 22: case 23:
        if (v_ != 42) return fail("an SFU magic write on 7.1", i);
        *sfu = true;
        later(i + 2, 1, 4, sfu_op(waddr - 19, v, i));
        return true;
      case 33: case 34: case 35: case 36: case 37: case 40:
        tmu_.writes[waddr] = v;
        if (waddr == 33 || waddr == 40) {
          tmu_.retire = waddr;
          tmu_requests.push_back(tmu_);
          uint32_t out[4][16] = {};
          if (sampler) sampler(tmu_, out);
          for (uint32_t c = 0; c < 4; ++c) {
            Lanes r;
            for (uint32_t l = 0; l < 16; ++l) r[l] = out[c][l];
            tmu_results_.push_back(r);
          }
          tmu_ = TmuRequest{};
        }
        return true;
      default:
        return fail("an unknown magic address " + std::to_string(waddr), i);
    }
  }

  Lanes sfu_op(uint32_t which, const Lanes& a, uint32_t i) {
    Lanes r;
    for (uint32_t l = 0; l < 16; ++l) {
      const float x = bitsf(a[l]);
      float y = 0;
      switch (which) {
        case 0: y = 1.0f / x; break;
        case 1: y = 1.0f / sqrtf(x); break;
        case 2: y = exp2f(x); break;
        case 3: y = log2f(x); break;
        case 4:
          if (fabsf(x) > 0.5001f) fail("sin outside [-0.5, 0.5]", i);
          y = sinf(x * float(M_PI));
          break;
      }
      r[l] = fbits(y);
    }
    return r;
  }

  bool step(uint64_t w, uint32_t i) {
    thrsw_now_ = false;
    const uint32_t op_mul = uint32_t(w >> 58 & 63), sig = uint32_t(w >> 53 & 31), cond = uint32_t(w >> 46 & 127);
    const bool mm = w >> 45 & 1, ma = w >> 44 & 1;
    const uint32_t waddr_m = uint32_t(w >> 38 & 63), waddr_a = uint32_t(w >> 32 & 63), op_add = uint32_t(w >> 24 & 255);
    if (op_mul == 0) return fail("a branch (the compiler emits none)", i);
    // signals
    bool thrsw = false, ldunifrf = false, ldtmu = false, ldvary = false, wrtmuc = false, imm_a = false, imm_b = false, imm_c = false, imm_d = false;
    switch (sig) {
      case 0: break;
      case 1: thrsw = true; break;
      case 4: ldtmu = true; break;
      case 8: ldvary = true; break;
      case 12: ldunifrf = true; break;
      case 14: if (v_ == 71) imm_a = true; else return fail("signal 14", i); break;
      case 15: imm_b = true; break;
      case 18: wrtmuc = true; break;
      case 30: if (v_ == 71) imm_c = true; else return fail("signal 30", i); break;
      case 31: if (v_ == 71) imm_d = true; else return fail("signal 31", i); break;
      default: return fail("a signal the model does not know: " + std::to_string(sig), i);
    }
    thrsw_now_ = thrsw;
    const bool writes_addr = ldunifrf || ldtmu || ldvary;
    uint32_t ac = 0, mc = 0, apf = 0, mpf = 0;
    if (!writes_addr) {
      // the cond field table
      if (cond == 0) {
      } else if (cond < 4) apf = cond;
      else if (cond < 16) return fail("an update flag", i);
      else if (cond == 16) return fail("cond 16", i);
      else if (cond < 20) mpf = cond & 3;
      else if (cond < 32) return fail("an update flag", i);
      else if (cond < 48) { ac = (cond >> 2 & 3) + 1; mpf = cond & 3; }
      else if (cond < 64) { mc = (cond >> 2 & 3) + 1; apf = cond & 3; }
      else if ((cond & 0xC) == 0) { mc = (cond >> 4 & 3) + 1; ac = (cond & 3) + 1; }
      else return fail("an update flag", i);
    }
    // operands
    const uint32_t ra = uint32_t(w >> 6 & 63), rb = uint32_t(w & 63);
    Lanes aa{}, ab{}, ma_{}, mb{};
    uint32_t add_sel = 0, mul_sel = 0;
    if (v_ == 42) {
      const uint32_t mul_b = uint32_t(w >> 21 & 7), mul_a = uint32_t(w >> 18 & 7), add_b = uint32_t(w >> 15 & 7), add_a = uint32_t(w >> 12 & 7);
      add_sel = add_b << 3 | add_a;
      mul_sel = mul_b << 3 | mul_a;
      // read lazily below through these lambdas
      read_add_ = [=, this](int which, Lanes* o) { return read42(which == 0 ? add_a : add_b, ra, rb, imm_b, o, i); };
      read_mul_ = [=, this](int which, Lanes* o) { return read42(which == 0 ? mul_a : mul_b, ra, rb, imm_b, o, i); };
    } else {
      const uint32_t rc = uint32_t(w >> 18 & 63), rd = uint32_t(w >> 12 & 63);
      add_sel = rb;
      mul_sel = rd;
      read_add_ = [=, this](int which, Lanes* o) { return which == 0 ? read71(ra, imm_a, o, i) : read71(rb, imm_b, o, i); };
      read_mul_ = [=, this](int which, Lanes* o) { return which == 0 ? read71(rc, imm_c, o, i) : read71(rd, imm_d, o, i); };
    }
    bool sfu = false;
    // ---- add ALU
    {
      Lanes r{};
      bool has_result = true;
      int flag_kind = 0;
      uint32_t latency = 1;
      const uint32_t b_mux = add_sel >> 3, a_mux = add_sel & 7;
      auto two = [&]() { return read_add_(0, &aa) && read_add_(1, &ab); };
      auto one = [&]() { return read_add_(0, &aa); };
      auto fl = [&](auto f) { for (uint32_t l = 0; l < 16; ++l) r[l] = fbits(f(bitsf(aa[l]), bitsf(ab[l]))); };
      auto in = [&](auto f) { for (uint32_t l = 0; l < 16; ++l) r[l] = f(aa[l], ab[l]); };
      // Which op: the companion's tables (only no-modifier forms are known: unpack none = 1, pack none = 0).
      auto sel71 = [&](uint32_t s) { return v_ == 71 && add_sel == s; };
      // The float ops whose opcode carries the modifiers: base + (pack << 4 | A unpack << 2 | B unpack), unpack 0 abs, 1 none (L and H, the
      // float16 halves, are not used by the compiler and are refused here), pack 0 none.
      const uint32_t fbase = op_add < 48 ? 0 : (op_add >= 64 && op_add < 112) ? 64 : (op_add >= 128 && op_add < 176) ? 128
                           : (op_add >= 192 && op_add < (v_ == 42 ? 240u : 208u)) ? 192 : 999;
      if (fbase != 999) {
        const uint32_t m = op_add - fbase, pack = m >> 4, ua = m >> 2 & 3, ub = m & 3;
        if (pack != 0 || ua > 1 || ub > 1) return fail("a float16 modifier", i);
        if (!two()) return false;
        if (ua == 0) for (auto& x : aa) x &= 0x7FFFFFFFu;
        if (ub == 0) for (auto& x : ab) x &= 0x7FFFFFFFu;
        if (fbase == 0) fl([](float x, float y) { return x + y; });
        else if (fbase == 64) fl([](float x, float y) { return x - y; });
        else if (fbase == 128) {
          // fmin and fmax share the opcodes: fmax when A's operand key is the larger (4.2: unpack * 8 + mux; 7.1: small immediate * 256 +
          // unpack * 64 + raddr)
          bool is_max;
          if (v_ == 71) is_max = (imm_a ? 256 : 0) + ua * 64 + ra > (imm_b ? 256 : 0) + ub * 64 + rb;
          else is_max = ua * 8 + a_mux > ub * 8 + b_mux;
          fl([&](float x, float y) { return is_max ? fmaxf(x, y) : fminf(x, y); });
        } else {
          has_result = false;
          flag_kind = 1;
        }
      }
      else if (op_add == 53) {                                                                          // vfpack, none/none
        if (!two()) return false;
        for (uint32_t l = 0; l < 16; ++l) r[l] = uint32_t(f16(bitsf(aa[l]))) | uint32_t(f16(bitsf(ab[l]))) << 16;
      }
      else if (op_add == 56) { if (!two()) return false; in([](uint32_t x, uint32_t y) { return x + y; }); }
      else if (op_add == 60) { if (!two()) return false; in([](uint32_t x, uint32_t y) { return x - y; }); flag_kind = 3; }
      else if (op_add == 120) { if (!two()) return false; in([](uint32_t x, uint32_t y) { return int32_t(x) < int32_t(y) ? x : y; }); flag_kind = 4; }
      else if (op_add == 121) { if (!two()) return false; in([](uint32_t x, uint32_t y) { return int32_t(x) > int32_t(y) ? x : y; }); }
      else if (op_add == 122) { if (!two()) return false; in([](uint32_t x, uint32_t y) { return x < y ? x : y; }); }
      else if (op_add == 123) { if (!two()) return false; in([](uint32_t x, uint32_t y) { return x > y ? x : y; }); }
      else if (op_add == 124) { if (!two()) return false; in([](uint32_t x, uint32_t y) { return x << (y & 31); }); }
      else if (op_add == 125) { if (!two()) return false; in([](uint32_t x, uint32_t y) { return x >> (y & 31); }); }
      else if (op_add == 126) { if (!two()) return false; in([](uint32_t x, uint32_t y) { return uint32_t(int32_t(x) >> (y & 31)); }); }
      else if (op_add == 181) { if (!two()) return false; in([](uint32_t x, uint32_t y) { return x & y; }); }
      else if (op_add == 182) { if (!two()) return false; in([](uint32_t x, uint32_t y) { return x | y; }); }
      else if (op_add == 183) { if (!two()) return false; in([](uint32_t x, uint32_t y) { return x ^ y; }); }
      else if (op_add == 186 && (v_ == 42 ? b_mux == 0 : add_sel == 0)) { if (!one()) return false; in([](uint32_t x, uint32_t) { return ~x; }); }
      else if (op_add == 186 && (v_ == 42 ? b_mux == 1 : add_sel == 1)) { if (!one()) return false; in([](uint32_t x, uint32_t) { return 0u - x; }); }
      else if (op_add == 186 && (v_ == 42 ? b_mux == 6 : add_sel == 6)) {                               // setmsf
        if (!one()) return false;
        for (uint32_t l = 0; l < 16; ++l)
          if (cond_on(ac, l)) msf_[l] = aa[l];
        r = aa;
      }
      else if (op_add == 187 && (v_ == 42 ? (b_mux == 0 && a_mux == 0) : add_sel == 0)) { has_result = false; }   // nop
      else if (op_add == 187 && (v_ == 42 ? (b_mux == 1 && a_mux == 0) : add_sel == 32)) { for (uint32_t l = 0; l < 16; ++l) r[l] = fbits(fxcd_[l]); }
      else if (op_add == 187 && (v_ == 42 ? (b_mux == 1 && a_mux == 4) : add_sel == 36)) { for (uint32_t l = 0; l < 16; ++l) r[l] = fbits(fycd_[l]); }
      else if (op_add == 187 && (v_ == 42 ? (b_mux == 2 && a_mux == 1) : add_sel == 11)) { for (uint32_t l = 0; l < 16; ++l) r[l] = revf[l] ? 1 : 0; }
      else if (op_add == 187 && (v_ == 42 ? (b_mux == 2 && a_mux == 6) : add_sel == 16)) { has_result = false; vpmwt_seen = true; }   // vpmwt
      else if (op_add == 188 && (v_ == 42 ? b_mux == 0 : add_sel == 0) && !ma) {                         // ldvpmv_in
        if (!one()) return false;
        for (uint32_t l = 0; l < 16; ++l) {
          auto it = vpm_in.find(aa[l]);
          if (it == vpm_in.end()) return fail("a VPM row that holds nothing: " + std::to_string(aa[l]), i);
          r[l] = it->second[l];
        }
        latency = 1;
      }
      else if (v_ == 42 && op_add == 248 && waddr_a == 0 && !ma) {                                       // stvpmv (index, value)
        if (!two()) return false;
        has_result = false;
        for (uint32_t l = 0; l < 16; ++l) vpm_out[aa[l]][l] = ab[l];
      }
      else if (v_ == 71 && op_add == 190 && waddr_a == 0 && !ma) {
        if (!two()) return false;
        has_result = false;
        for (uint32_t l = 0; l < 16; ++l) vpm_out[aa[l]][l] = ab[l];
      }
      else if ((v_ == 42 && op_add == 245 && b_mux == 0) || (sel71(4) && op_add == 245)) { if (!one()) return false; fl([](float x, float) { return nearbyintf(x); }); }   // fround
      else if ((v_ == 42 && op_add == 245 && b_mux == 4) || (sel71(20) && op_add == 245)) { if (!one()) return false; fl([](float x, float) { return truncf(x); }); }
      else if ((v_ == 42 && op_add == 246 && b_mux == 0) || (sel71(36) && op_add == 245)) { if (!one()) return false; fl([](float x, float) { return floorf(x); }); }
      else if ((v_ == 42 && op_add == 246 && b_mux == 4) || (sel71(52) && op_add == 245)) { if (!one()) return false; fl([](float x, float) { return ceilf(x); }); }
      else if ((v_ == 42 && op_add == 245 && b_mux == 3) || (sel71(7) && op_add == 245)) {               // ftoin
        if (!one()) return false;
        for (uint32_t l = 0; l < 16; ++l) r[l] = uint32_t(int32_t(nearbyintf(bitsf(aa[l]))));
      }
      else if ((v_ == 42 && op_add == 245 && b_mux == 7) || (sel71(23) && op_add == 245)) {              // ftoiz
        if (!one()) return false;
        for (uint32_t l = 0; l < 16; ++l) r[l] = uint32_t(int32_t(truncf(bitsf(aa[l]))));
      }
      else if ((v_ == 42 && op_add == 246 && b_mux == 3) || (sel71(39) && op_add == 245)) {              // ftouz
        if (!one()) return false;
        for (uint32_t l = 0; l < 16; ++l) { const float x = bitsf(aa[l]); r[l] = x <= 0 ? 0u : uint32_t(truncf(x)); }
      }
      else if ((v_ == 42 && op_add == 252 && b_mux == 0) || (sel71(32) && op_add == 246)) {              // itof
        if (!one()) return false;
        for (uint32_t l = 0; l < 16; ++l) r[l] = fbits(float(int32_t(aa[l])));
      }
      else if ((v_ == 42 && op_add == 252 && b_mux == 4) || (sel71(36) && op_add == 246)) {              // utof
        if (!one()) return false;
        for (uint32_t l = 0; l < 16; ++l) r[l] = fbits(float(aa[l]));
      }
      else if (v_ == 71 && op_add == 188 && add_sel >= 32 && add_sel <= 36) {                            // 7.1 SFU ops
        if (!one()) return false;
        r = sfu_op(add_sel - 32, aa, i);
        sfu = true;
        latency = 2;
      }
      else return fail("an add op the model does not know: " + std::to_string(op_add) + "/" + std::to_string(add_sel), i);
      flags(apf, r, aa, ab, flag_kind);
      if (has_result && !write(ma, waddr_a, r, ac, i, latency, &sfu)) return false;
    }
    // ---- mul ALU
    {
      Lanes r{};
      bool has_result = true;
      int flag_kind = 0;
      const uint32_t b_mux = mul_sel >> 3;
      auto two = [&]() { return read_mul_(0, &ma_) && read_mul_(1, &mb); };
      auto one = [&]() { return read_mul_(0, &ma_); };
      if (op_mul >= 16) {                                                                               // fmul: (pack + 1) << 4 | A << 2 | B
        const uint32_t pack = (op_mul >> 4) - 1, ua = op_mul >> 2 & 3, ub = op_mul & 3;
        if (pack != 0 || ua > 1 || ub > 1) return fail("a float16 modifier on fmul", i);
        if (!two()) return false;
        if (ua == 0) for (auto& x : ma_) x &= 0x7FFFFFFFu;
        if (ub == 0) for (auto& x : mb) x &= 0x7FFFFFFFu;
        for (uint32_t l = 0; l < 16; ++l) r[l] = fbits(bitsf(ma_[l]) * bitsf(mb[l]));
      } else if ((v_ == 42 && op_mul == 15 && b_mux == 4 && (mul_sel & 7) == 0) || (v_ == 71 && op_mul == 14 && mul_sel == 63)) {
        has_result = false;                                                                             // nop
      } else if ((v_ == 42 && op_mul == 15 && b_mux == 7) || (v_ == 71 && op_mul == 14 && mul_sel == 3)) {   // mov
        if (!one()) return false;
        r = ma_;
      } else if ((v_ == 42 && op_mul == 14 && (b_mux == 1 || b_mux == 0)) || (v_ == 71 && op_mul == 14 && (mul_sel == 4 || mul_sel == 0))) {
        // fmov: unpack none (1) or abs (0)
        if (!one()) return false;
        const bool abs = v_ == 42 ? b_mux == 0 : mul_sel == 0;
        for (uint32_t l = 0; l < 16; ++l) r[l] = abs ? ma_[l] & 0x7FFFFFFFu : ma_[l];
        flag_kind = 2;
      } else if (op_mul == 3) {                                                                          // umul24
        if (!two()) return false;
        for (uint32_t l = 0; l < 16; ++l) {
          r[l] = (ma_[l] & 0xFFFFFF) * (mb[l] & 0xFFFFFF) + (rtop_valid_ ? rtop_[l] : 0);
        }
        rtop_valid_ = false;
      } else if (op_mul == 10) {                                                                         // multop: the rest of the 32-bit product
        if (!two()) return false;
        for (uint32_t l = 0; l < 16; ++l) rtop_[l] = ma_[l] * mb[l] - (ma_[l] & 0xFFFFFF) * (mb[l] & 0xFFFFFF);
        rtop_valid_ = true;
        has_result = false;
      } else {
        return fail("a mul op the model does not know: " + std::to_string(op_mul) + "/" + std::to_string(mul_sel), i);
      }
      if (thrsw) rtop_valid_ = false;
      flags(mpf, r, ma_, mb, flag_kind);
      if (has_result && !write(mm, waddr_m, r, mc, i, 1, &sfu)) return false;
    }
    if (sfu) {
      if (last_sfu_ >= 0 && int64_t(i) == last_sfu_ + 1) return fail("an SFU right after an SFU", i);
      last_sfu_ = i;
    }
    // signals with destinations land one instruction later (ldvary's C two later).
    if (writes_addr) {
      const bool magic = (cond & 64) != 0;
      const uint32_t dest = cond & 63;
      if (magic) return fail("a signal to a magic address", i);
      Lanes v{};
      if (ldunifrf) {
        uint32_t word;
        if (!take_uniform(&word, i)) return false;
        v.fill(word);
      } else if (ldtmu) {
        if (tmu_results_.empty()) return fail("ldtmu with no TMU result", i);
        v = tmu_results_.front();
        tmu_results_.pop_front();
      } else {
        if (varyings_used >= varyings.size()) return fail("ldvary past the varyings", i);
        const Varying& vy = varyings[varyings_used++];
        Lanes c;
        for (uint32_t l = 0; l < 16; ++l) {
          v[l] = fbits(vy.term[l]);
          c[l] = fbits(vy.c[l]);
        }
        if (v_ == 42) later(i + 2, 1, 5, c);
        else later(i + 2, 0, 0, c);
      }
      later(i + 1, 0, dest, v);
    }
    if (wrtmuc) {
      uint32_t word;
      if (!take_uniform(&word, i)) return false;
      tmu_.config.push_back(word);
    }
    return true;
  }

  int v_;
  Lanes rf_[64];
  Lanes acc_[6];
  bool fa_[16] = {}, fb_[16] = {};
  std::vector<Pending> pending_;
  std::deque<Lanes> tmu_results_;
  TmuRequest tmu_;
  uint32_t spec_reg_ = 0xFFFFFFFFu, current_spec_ = 0xFF, words_left_ = 0;
  uint32_t rtop_[16] = {};
  bool rtop_valid_ = false;
  int64_t last_sfu_ = -10;
  bool thrsw_now_ = false;
  std::function<bool(int, Lanes*)> read_add_, read_mul_;
};

}  // namespace vc6test
