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

/* The checks behind Direct3DShaderValidatorCreate9 (IDirect3DShaderValidator9): a shader of Direct3D 9 bytecode sent one instruction at a time, the
 * way fxc.exe and The Sims 2 send it (Begin, Instruction for the version token, Instruction for each instruction, Instruction for the end token, End).
 * Plain C with no dependencies, so d3d9.dll and a host test can both compile it.
 *
 * The callback receives a diagnostic as Windows hands it to the program: `file` and `line` are the ones Instruction was given (NULL / -1 for a call
 * order error), `message_id` Windows' numeric id (the ones its tests record: 0xEF and 0xF0 for an instruction before or instead of the version
 * token, 0x12C for a declaration of an input register past the shader's count, 0x167 for a use of an input register it did not declare) and a
 * message. An instruction with a diagnostic still returns S_OK, as Windows does; End returns E_FAIL when any was reported. */
#ifndef TCOS_D3D9_SHADER_VALIDATOR_H
#define TCOS_D3D9_SHADER_VALIDATOR_H

#include <stdint.h>
#include <stddef.h>

#ifdef _WIN32
#define SV_CALL __stdcall
#else
#define SV_CALL
#endif

/* HRESULT WINAPI (*)(const char *file, int line, DWORD_PTR arg3, DWORD_PTR message_id, const char *message, void *context) */
typedef long (SV_CALL *ShaderValidatorReport)(const char *file, int line, uintptr_t arg3, uintptr_t message_id, const char *message, void *context);

typedef struct ShaderValidatorState {
  ShaderValidatorReport report;
  void *context;
  int active;          /* between Begin and End */
  int failed;          /* a diagnostic was reported (or the stream is malformed): End answers E_FAIL */
  int had_error;       /* a diagnostic was reported by this validator (a later Begin without a callback is refused, as Windows' test records) */
  int version;         /* the version token was seen */
  int vertex;          /* 1 vertex shader, 0 pixel shader */
  unsigned major, minor;
  int ended;           /* the end token was seen */
  uint32_t declared;   /* input registers declared by dcl (bit n: v<n>) */
} ShaderValidatorState;

#define SV_OK 1
#define SV_FAILED 0

/* The message ids Windows has been recorded to report (Wine's test_shader_validator). */
#define SV_MSG_CALL_ORDER 0xEFu      /* a call out of order / an instruction that cannot be read */
#define SV_MSG_VERSION 0xF0u         /* the version token is missing or wrong */
#define SV_MSG_DECL_RANGE 0x12Cu     /* a declaration of an input register out of range */
#define SV_MSG_UNDECLARED 0x167u     /* a use of an input register that was not declared */

static void sv_report(ShaderValidatorState *s, const char *file, int line, uint32_t id, const char *message) {
  s->had_error = 1;
  if (s->report) s->report(file, line, 0, (uintptr_t)id, message, s->context);
}

static void sv_reset(ShaderValidatorState *s) {
  s->active = s->failed = s->version = s->ended = 0;
  s->vertex = 0;
  s->major = s->minor = 0;
  s->declared = 0;
}

/* Begin: a callback may be NULL (diagnostics are then only counted); a validator that has already reported a diagnostic refuses to begin without one
 * (Windows' test_shader_validator records E_FAIL there, and S_OK for a fresh validator begun without a callback). */
static int sv_begin(ShaderValidatorState *s, ShaderValidatorReport report, void *context) {
  if (!report && s->had_error) return SV_FAILED;
  if (s->active) return SV_FAILED;      /* already begun: an improper call */
  sv_reset(s);
  s->report = report;
  s->context = context;
  s->active = 1;
  return SV_OK;
}

/* Instruction: tokens[0] is the instruction's opcode token. */
static int sv_instruction(ShaderValidatorState *s, const char *file, int line, const uint32_t *tokens, unsigned count) {
  if (!s->active) return SV_FAILED;
  if (s->failed) return SV_OK;          /* (a failed shader still takes its remaining instructions: Windows answers S_OK to them) */
  if (!tokens || count == 0) {
    sv_report(s, file, line, SV_MSG_CALL_ORDER, "invalid shader instruction: no tokens");
    s->failed = 1;
    return SV_OK;
  }
  if (!s->version) {
    const uint32_t t = tokens[0];
    const int vertex = (t >> 16) == 0xFFFE;
    const int pixel = (t >> 16) == 0xFFFF;
    const unsigned major = (t >> 8) & 0xFF, minor = t & 0xFF;
    if ((vertex || pixel) && count == 1 && major >= 1 && major <= 3 &&
        (vertex || major > 1 || (minor >= 1 && minor <= 4))) {
      s->version = 1;
      s->vertex = vertex;
      s->major = major;
      s->minor = minor;
      return SV_OK;
    }
    /* An instruction before the shader version token (or something that is no version token at all). Windows reports the two call-order
     * diagnostics, with no file and lines -1 and 0, and the call itself fails. */
    sv_report(s, NULL, -1, SV_MSG_CALL_ORDER, "expected shader version token");
    sv_report(s, NULL, 0, SV_MSG_VERSION, "invalid shader version token");
    s->failed = 1;
    return SV_FAILED;
  }
  const uint32_t t = tokens[0];
  const unsigned op = t & 0xFFFFu;
  if (!s->ended && op == 0xFFFFu && count == 1) {      /* end token */
    s->ended = 1;
    return SV_OK;
  }
  if (s->ended) {
    sv_report(s, file, line, SV_MSG_CALL_ORDER, "instruction after the end token");
    s->failed = 1;
    return SV_OK;
  }
  if (op == 0x001Fu) {      /* dcl: opcode, declaration token, destination token */
    if (count < 3) {
      sv_report(s, file, line, SV_MSG_CALL_ORDER, "incomplete declaration instruction");
      s->failed = 1;
      return SV_OK;
    }
    const uint32_t dest = tokens[2];
    if (dest & 0x80000000u) {
      const unsigned regtype = (dest >> 28) & 0x7u;
      const unsigned reg = dest & 0x7FFu;
      if (regtype == 1u) {      /* an input register (v<n>) */
        /* A pixel shader 3.0 has ten input registers v0 .. v9; the other shader models here have v0 .. v15. */
        const unsigned limit = (!s->vertex && s->major >= 3) ? 10u : 16u;
        if (reg >= limit) {
          sv_report(s, file, line, SV_MSG_DECL_RANGE, "declaration of an input register out of range");
          s->failed = 1;
        } else {
          s->declared |= 1u << reg;
        }
      }
    }
    return SV_OK;
  }
  /* Any instruction that reads an input register (a parameter token with register type 1) must have its register declared by dcl. */
  for (unsigned i = 1; i < count; ++i) {
    const uint32_t p = tokens[i];
    if (!(p & 0x80000000u)) continue;      /* (an instruction or comparison token, not a parameter) */
    const unsigned regtype = (p >> 28) & 0x7u;
    if (regtype != 1u) continue;
    const unsigned reg = p & 0x7FFu;
    if (reg >= 16u || !((s->declared >> reg) & 1u)) {
      sv_report(s, file, line, SV_MSG_UNDECLARED, "use of an input register that was not declared");
      s->failed = 1;
      break;
    }
  }
  return SV_OK;
}

/* End: the shader must have had its version token and its end token, and no diagnostic may have been reported. */
static int sv_end(ShaderValidatorState *s) {
  if (!s->active) return SV_FAILED;
  if (!s->failed && (!s->version || !s->ended)) {
    sv_report(s, NULL, -1, SV_MSG_CALL_ORDER, s->version ? "shader has no end token" : "shader has no version token");
    s->failed = 1;
  }
  s->active = 0;
  const int ok = !s->failed;
  s->report = NULL;
  s->context = NULL;
  return ok ? SV_OK : SV_FAILED;
}

#endif
