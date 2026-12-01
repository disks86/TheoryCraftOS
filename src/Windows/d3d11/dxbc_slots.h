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

/* The shader resource and sampler registers of a Direct3D 11 shader, renumbered (d3d11.dll's slot plan, context.inc).
 *
 * Each stage of Direct3D 11 has its own t<n> and s<n>: the domain shader's t0 and the pixel shader's t0 are two bindings. Below d3d11.dll there is one table of
 * shader resources and one of samplers for a draw, read by every stage through the register's number. So when two stages of a draw declare the same register,
 * all but one of them have theirs moved to a number nobody uses, in a copy of the shader: the declarations (dcl_resource, dcl_resource_raw / _structured,
 * dcl_sampler) and every operand that names the register. Nothing else of the program changes, and neither does its length; the other parts of the
 * container (the signatures, the reflection data, the checksum, which nothing below reads) stay as they are.
 *
 * Portable C (tests/DxbcLinkTest.cpp runs it on the build host); needs dxbc_link.h before it for the walkers of the program. */
#ifndef TCOS_DXBC_SLOTS_H
#define TCOS_DXBC_SLOTS_H

#define DS_KEEP 0xFFu              /* a map's entry for a register that stays where it is */
#define DS_TEXTURES 128u           /* t0 .. t127 */
#define DS_SAMPLERS 16u            /* s0 .. s15 */

/* The register operand at word `at`, when it names a shader resource (`textures`) or a sampler by one immediate number: that number through the map. */
static void ds_patch_operand(uint32_t *w, uint32_t end, uint32_t at, const uint8_t *textures, const uint8_t *samplers) {
  const uint32_t t = w[at];
  const uint32_t type = (t >> 12) & 0xFF, dims = (t >> 20) & 3;
  if ((type != 7 /* resource */ && type != 6 /* sampler */) || dims == 0 || ((t >> 22) & 7) != 0 /* an immediate */) return;
  uint32_t k = at + 1;
  for (uint32_t ext = t; ext >> 31;) {
    if (k >= end) return;
    ext = w[k++];
  }
  if (k >= end) return;
  const uint32_t reg = w[k];
  if (type == 7 && reg < DS_TEXTURES && textures[reg] != DS_KEEP) w[k] = textures[reg];
  if (type == 6 && reg < DS_SAMPLERS && samplers[reg] != DS_KEEP) w[k] = samplers[reg];
}

/* The program of the container `dxbc` (a copy the caller owns: it is written in place) with its t<n> through `textures` (DS_TEXTURES entries) and its s<n>
 * through `samplers` (DS_SAMPLERS entries). DL_OK, or DL_INVALID when the container or the program is not what it should be (the copy is then to be thrown
 * away: part of it may have been changed). */
static int ds_remap(uint8_t *dxbc, size_t size, const uint8_t *textures, const uint8_t *samplers) {
  const uint8_t *part = NULL;
  uint32_t bytes = 0;
  int found = dl_find_part(dxbc, size, "SHEX", &part, &bytes);
  if (found == 0) found = dl_find_part(dxbc, size, "SHDR", &part, &bytes);
  if (found != 1 || bytes < 8 || (bytes & 3) != 0 || ((size_t)(part - dxbc) & 3) != 0 || ((uintptr_t)dxbc & 3) != 0) return DL_INVALID;
  /* (the program's words: the part lies at a multiple of four bytes of a block that is aligned for words - checked just above) */
  uint32_t *w = (uint32_t *)(void *)(dxbc + (part - dxbc));
  const uint32_t words = bytes / 4;
  if (w[1] > words || w[1] < 2) return DL_INVALID;
  const uint32_t end = w[1];
  for (uint32_t at = 2; at < end;) {
    const uint32_t length = dl_ins_length(w, end, at);
    if (!length) return DL_INVALID;
    const uint32_t op = w[at] & 0x7FF;
    if (op == 88 /* dcl_resource */ || op == 161 /* dcl_resource_raw */ || op == 162 /* dcl_resource_structured */ || op == 90 /* dcl_sampler */) {
      if (length < 2) return DL_INVALID;
      ds_patch_operand(w, at + length, at + 1, textures, samplers);
    } else if (!dl_is_declaration(op)) {
      uint32_t k = at + 1;
      for (uint32_t ext = w[at]; ext >> 31;) {      /* (the extended opcode words: what a sample_*_indexable names its resource's kind and type in) */
        if (k >= at + length) return DL_INVALID;
        ext = w[k++];
      }
      while (k < at + length) {
        const uint32_t n = dl_operand_length(w, at + length, k, 0);
        if (!n) return DL_INVALID;
        ds_patch_operand(w, at + length, k, textures, samplers);
        k += n;
      }
    }
    at += length;
  }
  return DL_OK;
}

#endif
