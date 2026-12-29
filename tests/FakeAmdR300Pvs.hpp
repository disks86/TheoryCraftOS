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

// A model of the R300-R500 programmable vertex shader written from docs/Hardware/AMD/R300.md 11.8 (not from the driver): the vector
// memory filled through VAP_PVS_VECTOR_INDX_REG / VAP_PVS_UPLOAD_DATA (index auto-incrementing every four words), the code-control
// registers, and an interpreter of the instruction words for the opcodes whose arithmetic the document defines. It runs one vertex:
// inputs in, outputs out. An opcode the model does not know, a read outside the memory or a program window outside the code region
// marks the run as failed, so a test cannot pass on something the model did not check.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <vector>
#include "FakeAmdR300Stream.hpp"

namespace drivertest {

struct R300PvsModel {
  bool r500 = false;
  std::vector<uint32_t> memory;       // 4 words per vector
  uint32_t index = 0, word_in_vector = 0;
  uint32_t code_cntl0 = 0, code_cntl1 = 0, const_cntl = 0, vap_cntl = 0, flow_opc = 0;
  bool flushed = false;
  bool ok = true;

  explicit R300PvsModel(bool is_r500) : r500(is_r500), memory((is_r500 ? 2048 : 1536) * 4, 0) {}

  uint32_t constant_start() const { return r500 ? 1024 : 512; }
  uint32_t code_lines() const { return r500 ? 1024 : 256; }

  void write(uint32_t reg, uint32_t value) {
    switch (reg) {
      case 0x2284: flushed = true; break;
      case 0x2200: index = value, word_in_vector = 0; break;
      case 0x2208:
        if (index * 4 + word_in_vector >= memory.size()) { ok = false; break; }
        memory[index * 4 + word_in_vector] = value;
        if (++word_in_vector == 4) word_in_vector = 0, ++index;
        break;
      case 0x22D0: code_cntl0 = value; break;
      case 0x22D8: code_cntl1 = value; break;
      case 0x22D4: const_cntl = value; break;
      case 0x2080: vap_cntl = value; break;
      case 0x22DC: flow_opc = value; break;
      default: break;
    }
  }
  void apply(const R300Stream& stream) {
    if (!stream.ok) ok = false;
    for (const R300StreamItem& item : stream.items)
      if (item.is_register) write(item.reg, item.value);
  }

  static float f(uint32_t bits) { float v; memcpy(&v, &bits, 4); return v; }
  static uint32_t bits(float v) { uint32_t b; memcpy(&b, &v, 4); return b; }

  struct Vec { float v[4] = {0, 0, 0, 0}; };

  // Runs the program window of VAP_PVS_CODE_CNTL_0 on one vertex. `inputs`: 16 vectors. Returns the output vectors.
  std::vector<Vec> run(const std::vector<Vec>& inputs, uint32_t output_count) {
    std::vector<Vec> temps(32), outputs(output_count), alt(32);
    const uint32_t first = code_cntl0 & 0x3FF, last = (code_cntl0 >> 20) & 0x3FF;
    if (last < first || last >= code_lines()) { ok = false; return outputs; }
    for (uint32_t pc = first; pc <= last; ++pc) {
      const uint32_t* w = &memory[pc * 4];
      auto read = [&](uint32_t s) {
        Vec r;
        const uint32_t type = s & 3, idx = (s >> 5) & 0xFF;
        const Vec* base = nullptr;
        Vec c;
        if (type == 0) base = idx < 32 ? &temps[idx] : nullptr;
        else if (type == 3) base = idx < 32 ? &alt[idx] : nullptr;
        else if (type == 1) base = idx < inputs.size() ? &inputs[idx] : nullptr;
        else {
          const uint32_t at = constant_start() + idx;
          for (int k = 0; k < 4; ++k) c.v[k] = f(memory[at * 4 + k]);
          base = &c;
        }
        if (!base) { ok = false; return r; }
        for (int k = 0; k < 4; ++k) {
          const uint32_t sel = (s >> (13 + 3 * k)) & 7;
          float v = sel < 4 ? base->v[sel] : sel == 4 ? 0.0f : sel == 5 ? 1.0f : NAN;
          if (sel > 5) ok = false;
          if (s & (1u << 3)) v = fabsf(v);
          if (s & (1u << (25 + k))) v = -v;
          r.v[k] = v;
        }
        return r;
      };
      const Vec a = read(w[1]), b = read(w[2]), c = read(w[3]);
      const uint32_t op = w[0] & 0x3F;
      const bool math = (w[0] >> 6) & 1, macro = (w[0] >> 7) & 1;
      Vec r;
      bool write_result = true;
      if (macro) {
        if (op != 0) { ok = false; return outputs; }
        for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] * b.v[k] + c.v[k];
      } else if (math) {
        float x = a.v[0], v = 0;
        switch (op) {
          case 0: write_result = false; break;
          case 6: case 7: case 19: v = 1.0f / x; break;
          case 8: case 9: case 20: v = 1.0f / sqrtf(fabsf(x)); break;
          case 1: case 11: v = exp2f(x); break;
          case 2: case 12: case 18: v = log2f(fabsf(x)); break;
          case 5: case 13: case 14: case 15: v = powf(x, c.v[0]); break;
          case 16: v = sinf(x); break;
          case 17: v = cosf(x); break;
          default: ok = false; return outputs;
        }
        if ((w[0] >> 25) & 1) v = v < 0 ? 0 : v > 1 ? 1 : v;
        for (int k = 0; k < 4; ++k) r.v[k] = v;
      } else {
        switch (op) {
          case 0: write_result = false; break;
          case 1: { float d = a.v[0] * b.v[0] + a.v[1] * b.v[1] + a.v[2] * b.v[2] + a.v[3] * b.v[3]; for (float& x : r.v) x = d; break; }
          case 2: for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] * b.v[k]; break;
          case 3: for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] + b.v[k]; break;
          case 4: for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] * b.v[k] + c.v[k]; break;
          case 5: r.v[0] = 1, r.v[1] = a.v[1] * b.v[1], r.v[2] = a.v[2], r.v[3] = b.v[3]; break;
          case 6: for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] - floorf(a.v[k]); break;
          case 7: for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] > b.v[k] ? a.v[k] : b.v[k]; break;
          case 8: for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] < b.v[k] ? a.v[k] : b.v[k]; break;
          case 9: for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] >= b.v[k] ? 1.0f : 0.0f; break;
          case 10: for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] < b.v[k] ? 1.0f : 0.0f; break;
          case 25: for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] < 0 ? c.v[k] : b.v[k]; break;   // (c, b, a): c < 0 ? a : b
          case 26: for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] > b.v[k] ? 1.0f : 0.0f; break;
          case 27: for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] == b.v[k] ? 1.0f : 0.0f; break;
          case 28: for (int k = 0; k < 4; ++k) r.v[k] = a.v[k] != b.v[k] ? 1.0f : 0.0f; break;
          default: ok = false; return outputs;
        }
      }
      if (!macro && !math && ((w[0] >> 24) & 1))
        for (float& x : r.v) x = x < 0 ? 0 : x > 1 ? 1 : x;
      if (!write_result) continue;
      const uint32_t dtype = (w[0] >> 8) & 0xF, didx = (w[0] >> 13) & 0x7F, mask = (w[0] >> 20) & 0xF;
      Vec* dst = nullptr;
      if (dtype == 0) dst = didx < 32 ? &temps[didx] : nullptr;
      else if (dtype == 4) dst = didx < 32 ? &alt[didx] : nullptr;
      else if (dtype == 2) dst = didx < outputs.size() ? &outputs[didx] : nullptr;
      if (!dst) { ok = false; return outputs; }
      for (int k = 0; k < 4; ++k)
        if (mask & (1u << k)) dst->v[k] = r.v[k];
    }
    return outputs;
  }
};

}  // namespace drivertest
