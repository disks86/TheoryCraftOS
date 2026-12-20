/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Packed vertex commands (GL 3.3): glVertexP*, glColorP*, glNormalP*, glSecondaryColorP*, glTexCoordP*, glMultiTexCoordP*, glVertexAttribP*.
#include "OpenGl/GlApi.hpp"
#include "OpenGl/generated/GlEnums.inc"

namespace opengl {

namespace {
float clamp_unit(float v) { return v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v); }

// Unpacks the four components of GL_UNSIGNED_INT_2_10_10_10_REV / GL_INT_2_10_10_10_REV. False (and GL_INVALID_ENUM) for another type.
bool unpack_packed(GLenum type, GLuint value, int32_t out[4], bool* is_unsigned) {
  if (type == GL_UNSIGNED_INT_2_10_10_10_REV) {
    out[0] = static_cast<int32_t>(value & 1023u);
    out[1] = static_cast<int32_t>((value >> 10) & 1023u);
    out[2] = static_cast<int32_t>((value >> 20) & 1023u);
    out[3] = static_cast<int32_t>(value >> 30);
    *is_unsigned = true;
    return true;
  }
  if (type == GL_INT_2_10_10_10_REV) {
    const auto sx = [](uint32_t v, int bits) { return static_cast<int32_t>(v << (32 - bits)) >> (32 - bits); };
    out[0] = sx(value & 1023u, 10);
    out[1] = sx((value >> 10) & 1023u, 10);
    out[2] = sx((value >> 20) & 1023u, 10);
    out[3] = sx(value >> 30, 2);
    *is_unsigned = false;
    return true;
  }
  return false;
}

void packed_components(GLenum type, GLuint value, float out[4], bool* ok, bool normalized = true) {
  int32_t c[4] = {0, 0, 0, 1};
  bool is_unsigned = false;
  if (!unpack_packed(type, value, c, &is_unsigned)) { *ok = false; out[0] = out[1] = out[2] = 0; out[3] = 1; return; }
  *ok = true;
  for (int i = 0; i < 4; ++i) {
    if (!normalized) out[i] = static_cast<float>(c[i]);
    else if (is_unsigned) out[i] = static_cast<float>(c[i]) / (i == 3 ? 3.0f : 1023.0f);
    else out[i] = clamp_unit(static_cast<float>(c[i]) / (i == 3 ? 1.0f : 511.0f));
  }
}
}  // namespace

void GlApi::packed_vertex(uint32_t comps, GLenum type, GLuint value) {
  float c[4];
  bool ok = false;
  packed_components(type, value, c, &ok);
  if (!ok) { error(GL_INVALID_ENUM); return; }
  if (comps == 2) imm_vertex(c[0], c[1], 0.0f, 1.0f);
  else if (comps == 3) imm_vertex(c[0], c[1], c[2], 1.0f);
  else imm_vertex(c[0], c[1], c[2], c[3]);
}

void GlApi::packed_color(uint32_t comps, GLenum type, GLuint value) {
  float c[4];
  bool ok = false;
  packed_components(type, value, c, &ok);
  if (!ok) { error(GL_INVALID_ENUM); return; }
  set_color(c[0], c[1], c[2], comps == 3 ? 1.0f : c[3]);
}

void GlApi::packed_secondary_color(GLenum type, GLuint value) {
  float c[4];
  bool ok = false;
  packed_components(type, value, c, &ok);
  if (!ok) { error(GL_INVALID_ENUM); return; }
  set_secondary(c[0], c[1], c[2]);
}

void GlApi::packed_normal(GLenum type, GLuint value) {
  float c[4];
  bool ok = false;
  packed_components(type, value, c, &ok);
  if (!ok) { error(GL_INVALID_ENUM); return; }
  set_normal(c[0], c[1], c[2]);
}

void GlApi::packed_texcoord(uint32_t unit, uint32_t comps, GLenum type, GLuint value) {
  if (unit >= kMaxTexUnits) { error(GL_INVALID_ENUM); return; }
  float c[4];
  bool ok = false;
  packed_components(type, value, c, &ok);
  if (!ok) { error(GL_INVALID_ENUM); return; }
  if (comps == 1) set_texcoord(unit, c[0], 0.0f, 0.0f, 1.0f);
  else if (comps == 2) set_texcoord(unit, c[0], c[1], 0.0f, 1.0f);
  else if (comps == 3) set_texcoord(unit, c[0], c[1], c[2], 1.0f);
  else set_texcoord(unit, c[0], c[1], c[2], c[3]);
}

void GlApi::packed_attrib(uint32_t index, uint32_t comps, GLenum type, GLboolean normalized, GLuint value) {
  float c[4];
  bool ok = false;
  packed_components(type, value, c, &ok, normalized != 0);
  if (!ok) { error(GL_INVALID_ENUM); return; }
  if (comps == 1) set_attrib(index, c[0], 0.0f, 0.0f, 1.0f);
  else if (comps == 2) set_attrib(index, c[0], c[1], 0.0f, 1.0f);
  else if (comps == 3) set_attrib(index, c[0], c[1], c[2], 1.0f);
  else set_attrib(index, c[0], c[1], c[2], c[3]);
}

}  // namespace opengl
