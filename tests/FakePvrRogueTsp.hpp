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

// A model of the PowerVR Rogue TSP's coefficient set-up for the host tests: what the iterations of a coefficient-loading PDS program (the
// DOUTI source words FakePds records) make of a triangle's three vertices, in the coefficient registers the fragment program's FITR / FITRP
// read. The DOUTI bit positions are typed here from PowerVrRogue.PdsIsa.md (DOUT_FIELDS_DOUTI_SRC0: ISSUE 63, DEST 61:54; DOUT_FIELDS_DOUTI_SRC:
// shademodel 25:24, size 19:18, f16 17, perspective 16, f32_offset 15:8), not taken from the unit's headers.
//
// The layout facts the document does not give are this model's reading, the one the status file records (open gap "Graphics device:
// varyings"): the TSP vertex is W (1 / w, when OUTPUT_SEL rhw_pres), the unclamped window depth (when OUTPUT_SEL tsp_unclamped_z_pres:
// Mesa's order, W before z) and then the vertex program's UVS from dword 4 on; f32_offset counts
// 16-bit units of it; DEST counts coefficient sets of four registers; an iteration of size n writes sets DEST .. DEST + n - 1 with the plane
// A x + B y + C of one value each (register 3 of a set 0), A and B 0 and C the chosen vertex's value for a flat shade model, and the value times
// 1 / w for a perspective one (FITRP then divides by the W plane). Anything outside that (an f16 iteration, an odd offset, a value past the TSP
// vertex, a perspective iteration without W, a register past the bank) is an error.
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

namespace pvrroguetest {

struct TspVertex {
  float x = 0, y = 0;            // the vertex in the frame (the same coordinates the USC model iterates at)
  float z = 0;                   // its window depth (the viewport's transform of the position's z / w), the TSP's unclamped z
  std::vector<uint32_t> uvs;     // the vertex program's outputs, the position at dwords 0..3
};

inline float tsp_float(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
inline uint32_t tsp_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

// Fills `coeff` (count registers) from the iterations; false with `error` set when one does not fit the model.
inline bool tsp_coefficients(const std::vector<uint64_t>& douti, bool rhw, uint32_t vtxsize, const TspVertex (&v)[3], uint32_t* coeff,
                             uint32_t count, std::string* error, bool z_present = false) {
  auto field = [](uint64_t w, uint32_t hi, uint32_t lo) { return static_cast<uint32_t>((w >> lo) & ((uint64_t{1} << (hi - lo + 1)) - 1)); };
  // The TSP vertices.
  std::vector<float> tsp[3];
  for (uint32_t i = 0; i < 3; ++i) {
    if (v[i].uvs.size() < vtxsize || vtxsize < 4) {
      *error = "a vertex shorter than vtxsize";
      return false;
    }
    if (rhw) tsp[i].push_back(1.0f / tsp_float(v[i].uvs[3]));
    if (z_present) tsp[i].push_back(v[i].z);
    for (uint32_t d = 4; d < vtxsize; ++d) tsp[i].push_back(tsp_float(v[i].uvs[d]));
  }
  // The plane through the three vertices' values.
  const double x0 = v[0].x, y0 = v[0].y, x1 = v[1].x, y1 = v[1].y, x2 = v[2].x, y2 = v[2].y;
  const double det = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
  if (det == 0) {
    *error = "a degenerate triangle";
    return false;
  }
  for (uint64_t w : douti) {
    const uint32_t dest = field(w, 61, 54), model = field(w, 25, 24), size = field(w, 19, 18) + 1, offset = field(w, 15, 8);
    const bool f16 = field(w, 17, 17) != 0, persp = field(w, 16, 16) != 0;
    if (f16 || (offset & 1) != 0) {
      *error = "an f16 iteration or an odd offset";
      return false;
    }
    if (persp && !rhw) {
      *error = "a perspective iteration without W in the TSP vertex";
      return false;
    }
    for (uint32_t c = 0; c < size; ++c) {
      const uint32_t at = offset / 2 + c, reg = 4 * (dest + c);
      if (at >= tsp[0].size() || reg + 3 >= count) {
        *error = "an iteration past the TSP vertex or the coefficient bank";
        return false;
      }
      double a[3];
      for (uint32_t i = 0; i < 3; ++i) a[i] = double(tsp[i][at]) * (persp ? double(tsp[i][0]) : 1.0);
      double A = 0, B = 0, C = 0;
      if (model != 3) {   // FLAT_VERTEX0..2
        C = a[model];
      } else {
        A = ((a[1] - a[0]) * (y2 - y0) - (a[2] - a[0]) * (y1 - y0)) / det;
        B = ((x1 - x0) * (a[2] - a[0]) - (x2 - x0) * (a[1] - a[0])) / det;
        C = a[0] - A * x0 - B * y0;
      }
      coeff[reg] = tsp_bits(static_cast<float>(A));
      coeff[reg + 1] = tsp_bits(static_cast<float>(B));
      coeff[reg + 2] = tsp_bits(static_cast<float>(C));
      coeff[reg + 3] = 0;
    }
  }
  return true;
}

}  // namespace pvrroguetest
