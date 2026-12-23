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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaControlFlow.hpp"

namespace hardware::amd_isa {

namespace {

// Checks the wave size against the level and the saved register's alignment.
bool usable(AmdIsaAssembler& code, bool wave64, uint32_t saved) {
  const IsaLimits l = limits(code.target());
  if ((wave64 && !l.wave64) || (!wave64 && !l.wave32)) [[unlikely]] {
    code.set_error(EncodeStatus::NotOnTarget);
    return false;
  }
  if ((wave64 && (saved & 1u) != 0) || saved + (wave64 ? 1u : 0u) > 105) [[unlikely]] {
    code.set_error(EncodeStatus::BadOperand);
    return false;
  }
  return true;
}

void andn2(AmdIsaAssembler& code, bool wave64, const Operand& dst, const Operand& a, const Operand& b) {
  code.sop2(wave64 ? Sop2::s_andn2_b64 : Sop2::s_andn2_b32, dst, a, b);
}

}  // namespace

void begin_if(AmdIsaAssembler& code, bool wave64, const Operand& condition, uint32_t saved_sgpr, DivergentIf& block) {
  if (code.status() != EncodeStatus::Ok) return;
  if (block.open) [[unlikely]] {
    code.set_error(EncodeStatus::BadOperand);
    return;
  }
  if (!usable(code, wave64, saved_sgpr)) [[unlikely]] return;
  block = DivergentIf{};
  block.saved = saved_sgpr;
  block.wave64 = wave64;
  code.sop1(wave64 ? Sop1::s_and_saveexec_b64 : Sop1::s_and_saveexec_b32, sgpr(saved_sgpr), condition);
  block.skip = code.branch_forward(Sopp::s_cbranch_execz);
  block.open = code.status() == EncodeStatus::Ok;
}

void begin_else(AmdIsaAssembler& code, DivergentIf& block) {
  if (code.status() != EncodeStatus::Ok) return;
  if (!block.open || block.in_else) [[unlikely]] {
    code.set_error(EncodeStatus::BadOperand);
    return;
  }
  // The then part's skip lands on the s_andn2, which must run: with EXEC 0 it gives the whole saved mask.
  code.patch_branch(block.skip, code.label());
  andn2(code, block.wave64, exec(), sgpr(block.saved), exec());
  block.skip = code.branch_forward(Sopp::s_cbranch_execz);
  block.in_else = true;
}

void end_if(AmdIsaAssembler& code, DivergentIf& block) {
  if (code.status() != EncodeStatus::Ok) return;
  if (!block.open) [[unlikely]] {
    code.set_error(EncodeStatus::BadOperand);
    return;
  }
  code.patch_branch(block.skip, code.label());
  code.sop2(block.wave64 ? Sop2::s_or_b64 : Sop2::s_or_b32, exec(), exec(), sgpr(block.saved));
  block.open = false;
}

void begin_loop(AmdIsaAssembler& code, bool wave64, uint32_t saved_sgpr, DivergentLoop& loop) {
  if (code.status() != EncodeStatus::Ok) return;
  if (loop.open) [[unlikely]] {
    code.set_error(EncodeStatus::BadOperand);
    return;
  }
  if (!usable(code, wave64, saved_sgpr)) [[unlikely]] return;
  loop = DivergentLoop{};
  loop.saved = saved_sgpr;
  loop.wave64 = wave64;
  code.sop1(wave64 ? Sop1::s_mov_b64 : Sop1::s_mov_b32, sgpr(saved_sgpr), exec());
  loop.head = code.label();
  loop.open = code.status() == EncodeStatus::Ok;
}

void loop_break(AmdIsaAssembler& code, DivergentLoop& loop, const Operand& condition) {
  if (code.status() != EncodeStatus::Ok) return;
  if (!loop.open) [[unlikely]] {
    code.set_error(EncodeStatus::BadOperand);
    return;
  }
  if (loop.break_count == kMaxLoopBreaks) [[unlikely]] {
    code.set_error(EncodeStatus::FieldRange);
    return;
  }
  andn2(code, loop.wave64, exec(), exec(), condition);
  loop.breaks[loop.break_count++] = code.branch_forward(Sopp::s_cbranch_execz);
}

void end_loop(AmdIsaAssembler& code, DivergentLoop& loop) {
  if (code.status() != EncodeStatus::Ok) return;
  if (!loop.open) [[unlikely]] {
    code.set_error(EncodeStatus::BadOperand);
    return;
  }
  code.branch(Sopp::s_cbranch_execnz, loop.head);
  const uint32_t exit = code.label();
  for (uint32_t i = 0; i < loop.break_count; ++i) code.patch_branch(loop.breaks[i], exit);
  code.sop1(loop.wave64 ? Sop1::s_mov_b64 : Sop1::s_mov_b32, exec(), sgpr(loop.saved));
  loop.open = false;
}

}  // namespace hardware::amd_isa
