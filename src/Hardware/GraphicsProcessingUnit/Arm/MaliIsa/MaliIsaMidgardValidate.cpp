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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardValidate.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardAbi.hpp"

namespace hardware::mali_isa::midgard {

namespace {

constexpr uint8_t kBranchItem = 5;
constexpr uint8_t kConstantRegister = 26;
constexpr uint32_t kPipelineBudgetBytes = 32;   // 2 x 128 bits of r26/r27 per load/store bundle

uint32_t bundle_quadwords(const Bundle& b) { return b.kind == BundleKind::Alu ? alu_quadwords(b.alu).value_or(0) : 1; }

bool branch_uses_condition(const Branch& br) {
  if (br.extended) return br.cond != 0 && br.cond != 0xFFFF;
  return br.op != branch_op::kUnconditional && (br.cond == cond::kFalse || br.cond == cond::kTrue);
}

bool is_vector_csel(uint8_t op) { return op == 0xC0 || op == 0xC4; }
bool is_scalar_csel(uint8_t op) { return op == 0xC1 || op == 0xC5; }

uint8_t alu_op(const AluBundle& a, uint32_t u) { return is_vector_unit(u) ? a.vector[u].op : a.scalar[u].op; }

bool writes(const AluBundle& a, uint32_t u, uint8_t reg) { return a.present[u] && a.regs[u].out_reg == reg; }

// The 32-bit lane a scalar unit writes (output components count 16-bit halves).
uint8_t scalar_lane(const ScalarAlu& s) { return static_cast<uint8_t>(s.output_component >> 1); }

bool is_ld_special(uint8_t op) { return op >= 0x9C && op <= 0x9F; }
bool is_st_special(uint8_t op) { return op >= 0xDC && op <= 0xDF; }
bool is_ld_tilebuffer(uint8_t op) { return op >= 0xB8 && op <= 0xBA; }
bool is_typed_tile_load(uint8_t op) { return op == 0xB8 || op == 0xB9; }
bool is_colour_packing(uint8_t op) { return op >= 0x04 && op <= 0x0B; }
bool is_ubo_load(uint8_t op) { return op >= 0xA0 && op <= 0xB3; }
constexpr uint8_t kTrap = 0xFC;

uint32_t special_selector(const LoadStoreWord& w) { return (static_cast<uint32_t>(w.signed_offset) >> 9) & 0x1FF; }
bool reads_tile(const LoadStoreWord& w) {
  if (is_ld_tilebuffer(w.op)) return true;
  if (!is_ld_special(w.op)) return false;
  const uint32_t s = special_selector(w);
  return s == abi::special::kTileColour || s == abi::special::kTileRaw;
}

bool pipeline_selector(uint8_t selector) { return selector == arg_reg::kR26 || selector == arg_reg::kR27; }

// Bytes of r26/r27 a load/store word reads (section 7.6: the vector source up to 16 bytes, every further source 4).
uint32_t pipeline_bytes(const LoadStoreWord& w) {
  const LoadStoreOpcode* op = find_load_store(w.op);
  if (op == nullptr || w.op == kLoadStoreNop) return 0;
  uint32_t bytes = 0;
  if ((op->flags & ldst_flag::kStore) != 0 && (w.reg == 26 || w.reg == 27)) bytes += 16;
  const bool register_arg = (op->flags & (ldst_flag::kAddress | ldst_flag::kAttrib)) != 0 || (is_ubo_load(w.op) && (w.signed_offset & 1) == 0);
  if (register_arg && pipeline_selector(w.arg_reg)) bytes += 4;
  if ((op->flags & ldst_flag::kAddress) != 0 && pipeline_selector(w.index_reg)) bytes += 4;
  if (is_ubo_load(w.op) && pipeline_selector(w.index_reg)) bytes += 4;
  if ((op->flags & ldst_flag::kAtomic) != 0) bytes += 4;   // the value, from r26 or r27 (swizzle bit 2)
  return bytes;
}

// Registers r0 to r23 an item reads or writes.
uint32_t reg_bit(uint8_t reg) { return reg < abi::kRegisterFileRegisters ? 1u << reg : 0u; }

struct Usage {
  uint32_t read = 0, written = 0;
};

Usage bundle_usage(const Bundle& b, uint32_t quirks) {
  Usage u;
  switch (b.kind) {
    case BundleKind::Alu:
      for (uint32_t unit = 0; unit < kAluUnits; ++unit) {
        if (!b.alu.present[unit]) continue;
        const RegisterWord& r = b.alu.regs[unit];
        u.read |= reg_bit(r.src1_reg);
        if (!r.src2_imm) u.read |= reg_bit(r.src2_reg);
        u.written |= reg_bit(r.out_reg);
      }
      break;
    case BundleKind::LoadStore:
      for (const LoadStoreWord& w : b.load_store.words) {
        const LoadStoreOpcode* op = find_load_store(w.op);
        if (op == nullptr || w.op == kLoadStoreNop) continue;
        if ((op->flags & ldst_flag::kStore) != 0 || (op->flags & ldst_flag::kAtomic) != 0) {
          u.read |= reg_bit(w.reg);
        }
        if ((op->flags & ldst_flag::kStore) == 0) u.written |= reg_bit(w.reg);
      }
      break;
    case BundleKind::Texture:
      if (b.texture.op != tex_op::kBarrier) {
        u.read |= reg_bit(texture_input_register(b.texture, quirks));
        u.written |= reg_bit(texture_output_register(b.texture, quirks));
      }
      break;
  }
  return u;
}

MidgardValidateResult failure(MidgardRule rule, uint64_t bundle, uint8_t item) {
  return MidgardValidateResult{rule, static_cast<uint32_t>(bundle), item};
}

// The bundle starting at quadword `target`, or the bundle count when none does.
uint64_t bundle_starting_at(ArrayView<const Bundle> bundles, int64_t target) {
  int64_t q = 0;
  for (uint64_t i = 0; i < bundles.size(); ++i) {
    if (q == target) return i;
    if (q > target) break;
    q += bundle_quadwords(bundles[i]);
  }
  return bundles.size();
}

MidgardValidateResult check_alu(const AluBundle& a, uint64_t index, uint32_t own_start, const MidgardValidateOptions& options,
                                ArrayView<const Bundle> bundles, uint32_t own_tag) {
  const bool no_upper = (options.quirks & quirk::kNoUpperAlu) != 0;
  const bool writeout_branch = a.has_branch && (a.branch.op == branch_op::kWriteout || a.branch.op == branch_op::kTileWait);
  if (a.writeout && no_upper) [[unlikely]] return failure(MidgardRule::NoUpperAluTag, index, kBranchItem);
  if (!no_upper && a.writeout != writeout_branch) [[unlikely]] return failure(MidgardRule::WriteoutTag, index, kBranchItem);

  // Sources and immediates.
  for (uint32_t u = 0; u < kAluUnits; ++u) {
    if (!a.present[u]) continue;
    const RegisterWord& r = a.regs[u];
    const bool reads_constants = r.src1_reg == kConstantRegister || (!r.src2_imm && r.src2_reg == kConstantRegister);
    if (reads_constants && !a.has_constants) [[unlikely]] return failure(MidgardRule::ConstantsMissing, index, static_cast<uint8_t>(u));
    if (is_vector_unit(u) && r.src2_imm && (a.vector[u].reg_mode == reg_mode::k8 || a.vector[u].reg_mode == reg_mode::k64)) [[unlikely]] {
      return failure(MidgardRule::ImmediateMode, index, static_cast<uint8_t>(u));
    }
  }

  // Branches.
  if (a.has_branch) {
    const Branch& br = a.branch;
    if (br.extended && br.op == branch_op::kUnconditional) [[unlikely]] return failure(MidgardRule::UnconditionalExtended, index, kBranchItem);
    const int64_t next = int64_t{own_start} + bundle_quadwords(bundles[index]);
    const int64_t target = next + br.offset;
    if (br.op == branch_op::kTileWait || br.op == branch_op::kWriteout) {
      if (target != int64_t{own_start} || br.dest_tag != own_tag) [[unlikely]] return failure(MidgardRule::SelfLoop, index, kBranchItem);
      if (options.stage != MidgardStage::Fragment && options.stage != MidgardStage::Blend) [[unlikely]] {
        return failure(MidgardRule::Stage, index, kBranchItem);
      }
    } else if (br.op == branch_op::kDiscard) {
      if (options.stage != MidgardStage::Fragment) [[unlikely]] return failure(MidgardRule::Stage, index, kBranchItem);
    } else {
      const uint64_t t = bundle_starting_at(bundles, target);
      if (t == bundles.size()) [[unlikely]] return failure(MidgardRule::BranchTarget, index, kBranchItem);
      if (bundle_tag(bundles[t]).value_or(0) != br.dest_tag) [[unlikely]] return failure(MidgardRule::BranchTag, index, kBranchItem);
    }
  }

  // Conditions in r31 (section 7.2).
  const bool branch_condition = a.has_branch && branch_uses_condition(a.branch);
  const bool vector_csel = a.present[kVadd] && is_vector_csel(alu_op(a, kVadd));
  const bool scalar_csel = (a.present[kVadd] && is_scalar_csel(alu_op(a, kVadd))) || (a.present[kSmul] && is_scalar_csel(alu_op(a, kSmul)));
  const uint32_t consumers = (branch_condition ? 1u : 0u) + (vector_csel ? 1u : 0u) + (scalar_csel ? 1u : 0u) +
                             ((a.present[kVadd] && is_scalar_csel(alu_op(a, kVadd)) && a.present[kSmul] && is_scalar_csel(alu_op(a, kSmul))) ? 1u : 0u);
  if (consumers > 1) [[unlikely]] return failure(MidgardRule::TwoConditions, index, kBranchItem);
  bool any_r31 = false;
  for (uint32_t u = 0; u < kAluUnits; ++u) any_r31 = any_r31 || writes(a, u, kConditionRegister);
  constexpr uint32_t kScalarUnits[2] = {kSadd, kSmul};
  for (const uint32_t u : kScalarUnits) {
    if (writes(a, u, kConditionRegister) && scalar_lane(a.scalar[u]) != 3) [[unlikely]] return failure(MidgardRule::ConditionComponent, index, static_cast<uint8_t>(u));
  }
  if (branch_condition) {
    const bool smul = writes(a, kSmul, kConditionRegister), vadd = writes(a, kVadd, kConditionRegister);
    if (!smul && !vadd) [[unlikely]] return failure(any_r31 ? MidgardRule::ConditionStage : MidgardRule::ConditionMissing, index, kBranchItem);
    if (vadd && !smul && (a.vector[kVadd].mask & ~0xC0u) != 0) [[unlikely]] return failure(MidgardRule::ConditionComponent, index, kVadd);
  }
  if (vector_csel && !writes(a, kVmul, kConditionRegister)) [[unlikely]] {
    return failure(any_r31 ? MidgardRule::ConditionStage : MidgardRule::ConditionMissing, index, kVadd);
  }
  if (scalar_csel && !writes(a, kSadd, kConditionRegister)) [[unlikely]] {
    return failure(any_r31 ? MidgardRule::ConditionStage : MidgardRule::ConditionMissing, index, a.present[kSmul] ? kSmul : kVadd);
  }

  // The writeout bundle (section 11.2).
  if (a.has_branch && a.branch.op == branch_op::kWriteout) {
    bool argument = false, ret = false;
    for (uint32_t u = 0; u < kAluUnits; ++u) {
      if (!writes(a, u, abi::kWriteoutRegister)) continue;
      const bool is_argument = u == kSadd && a.scalar[u].output_full && scalar_lane(a.scalar[u]) == abi::kArgumentComponent;
      const bool is_return = u == kVadd && a.vector[u].reg_mode == reg_mode::k32 && a.vector[u].mask == 0xC0;
      if (!is_argument && !is_return) [[unlikely]] return failure(MidgardRule::WriteoutRegister, index, static_cast<uint8_t>(u));
      argument = argument || is_argument;
      ret = ret || is_return;
    }
    if (!argument || !ret) [[unlikely]] return failure(MidgardRule::WriteoutArgument, index, kBranchItem);
  }
  return MidgardValidateResult{};
}

MidgardValidateResult check_load_store(const LoadStoreBundle& b, uint64_t index, const MidgardValidateOptions& options) {
  uint32_t budget = 0;
  for (uint8_t i = 0; i < 2; ++i) {
    const LoadStoreWord& w = b.words[i];
    if (is_ld_tilebuffer(w.op) && (options.quirks & quirk::kNoLdTilebuffer) != 0) [[unlikely]] return failure(MidgardRule::TileBufferOpcode, index, i);
    if ((options.quirks & quirk::kBrokenBlendLoads) != 0) {
      const bool typed = is_typed_tile_load(w.op) || ((w.op == 0x9C || w.op == 0x9D) && special_selector(w) == abi::special::kTileColour);
      if (typed) [[unlikely]] return failure(MidgardRule::BrokenBlendLoad, index, i);
    }
    if (is_ld_special(w.op)) {
      const bool ok = abi::special_selector_valid(w.op, special_selector(w)) && w.index_reg == arg_reg::kZero && (w.signed_offset & 0x1FF) == 0;
      if (!ok) [[unlikely]] return failure(MidgardRule::SpecialSelector, index, i);
    }
    if (is_st_special(w.op)) [[unlikely]] return failure(MidgardRule::SpecialSelector, index, i);
    if (is_colour_packing(w.op) || w.op == kTrap) [[unlikely]] return failure(MidgardRule::UndocumentedOpcode, index, i);
    budget += pipeline_bytes(w);
  }
  if (budget > kPipelineBudgetBytes) [[unlikely]] return failure(MidgardRule::PipelineBudget, index, 0);
  return MidgardValidateResult{};
}

}  // namespace

const char* midgard_rule_name(MidgardRule rule) {
  static constexpr const char* kNames[] = {
      "none",          "not encodable",       "writeout tag",       "writeout tag on a NO_UPPER_ALU chip", "branch target", "branch tag",
      "unconditional extended branch", "self loop", "stage",        "condition missing",  "condition stage",  "condition component",
      "two conditions", "writeout register",  "writeout argument",  "immediate mode",     "constants missing", "tile buffer opcode",
      "broken blend load", "special selector", "undocumented opcode", "pipeline budget",  "texture input",    "uniform write",
      "work register", "blend register"};
  const uint32_t i = static_cast<uint32_t>(rule);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

uint8_t texture_input_register(const TextureWord& word, uint32_t quirks) {
  const uint8_t base = (quirks & quirk::kInterpipeRegAliasing) != 0 ? 26 : 28;
  return static_cast<uint8_t>(base + (word.in_reg_select ? 1 : 0));
}

uint8_t texture_output_register(const TextureWord& word, uint32_t quirks) {
  const uint8_t base = (quirks & quirk::kInterpipeRegAliasing) != 0 ? 0 : 28;
  return static_cast<uint8_t>(base + (word.out_reg_select ? 1 : 0));
}

MidgardValidateResult validate_program(ArrayView<const Bundle> bundles, const MidgardValidateOptions& options) {
  if (options.uniforms > abi::kMaxUniforms) [[unlikely]] return failure(MidgardRule::WorkRegister, 0, 0);
  const uint32_t uniforms = abi::uniform_register_mask(options.uniforms);
  const uint32_t work_mask = (1u << abi::max_work_registers(options.uniforms)) - 1;
  const uint32_t file_mask = (1u << abi::kRegisterFileRegisters) - 1;

  // Every bundle packs (the tags and sizes below depend on it).
  uint64_t index = 0;
  for (const Bundle& b : bundles) {
    uint8_t buffer[kMaxBundleBytes];
    uint32_t bytes = 0;
    BundleError e = BundleError::None;
    if (b.kind == BundleKind::Alu) {
      AluBundle a = b.alu;
      a.next_tag = kBreakTag;
      e = pack_alu_bundle(a, ArrayView<uint8_t>(buffer, kMaxBundleBytes), &bytes);
    } else if (b.kind == BundleKind::LoadStore) {
      LoadStoreBundle l = b.load_store;
      l.next_tag = kBreakTag;
      e = pack_load_store_bundle(l, ArrayView<uint8_t>(buffer, kMaxBundleBytes));
    } else {
      TextureWord t = b.texture;
      t.next_tag = kBreakTag;
      e = pack_texture(t, ArrayView<uint8_t>(buffer, kMaxBundleBytes));
    }
    if (e != BundleError::None) [[unlikely]] return failure(MidgardRule::NotEncodable, index, 0);
    ++index;
  }

  uint32_t written = 0;   // r0 to r31 written so far, in address order
  uint32_t start = 0;     // the bundle's first quadword
  index = 0;
  for (const Bundle& b : bundles) {
    const Usage usage = bundle_usage(b, options.quirks);
    if ((usage.written & uniforms) != 0) [[unlikely]] return failure(MidgardRule::UniformWrite, index, 0);
    if (((usage.read | usage.written) & ~(work_mask | uniforms) & file_mask) != 0) [[unlikely]] return failure(MidgardRule::WorkRegister, index, 0);
    if (options.stage == MidgardStage::Blend && ((usage.read | usage.written) & ~((1u << abi::kBlendMaxRegisters) - 1)) != 0) [[unlikely]] {
      return failure(MidgardRule::BlendRegister, index, 0);
    }
    switch (b.kind) {
      case BundleKind::Alu: {
        const MidgardValidateResult r = check_alu(b.alu, index, start, options, bundles, bundle_tag(b).value_or(0));
        if (r.rule != MidgardRule::None) [[unlikely]] return r;
        for (uint32_t u = 0; u < kAluUnits; ++u) written |= b.alu.present[u] ? 1u << b.alu.regs[u].out_reg : 0u;
        break;
      }
      case BundleKind::LoadStore: {
        const MidgardValidateResult r = check_load_store(b.load_store, index, options);
        if (r.rule != MidgardRule::None) [[unlikely]] return r;
        for (const LoadStoreWord& w : b.load_store.words) {
          const LoadStoreOpcode* op = find_load_store(w.op);
          if (op != nullptr && w.op != kLoadStoreNop && (op->flags & ldst_flag::kStore) == 0) written |= 1u << w.reg;
        }
        break;
      }
      case BundleKind::Texture:
        if (b.texture.op != tex_op::kBarrier) {
          if ((written & (1u << texture_input_register(b.texture, options.quirks))) == 0) [[unlikely]] {
            return failure(MidgardRule::TextureInput, index, 0);
          }
          written |= 1u << texture_output_register(b.texture, options.quirks);
        }
        break;
    }
    start += bundle_quadwords(b);
    ++index;
  }
  return MidgardValidateResult{};
}

Optional<MidgardProgramInfo> analyze_program(ArrayView<const Bundle> bundles, const MidgardValidateOptions& options) {
  MidgardProgramInfo info;
  for (const Bundle& b : bundles) {
    const Usage usage = bundle_usage(b, options.quirks);
    info.registers |= usage.read | usage.written;
    if (b.kind == BundleKind::LoadStore) {
      for (const LoadStoreWord& w : b.load_store.words) info.reads_tile_buffer = info.reads_tile_buffer || reads_tile(w);
    }
    if (b.kind != BundleKind::Alu) continue;
    const AluBundle& a = b.alu;
    const bool writeout = a.has_branch && a.branch.op == branch_op::kWriteout;
    info.writes_out = info.writes_out || writeout;
    info.discards = info.discards || (a.has_branch && a.branch.op == branch_op::kDiscard);
    if (writeout) continue;
    for (uint32_t u = 0; u < kAluUnits; ++u) {
      if (!writes(a, u, abi::kWriteoutRegister)) continue;
      bool x = false, y = false;
      if (is_vector_unit(u)) {
        x = (a.vector[u].mask & 0x03) != 0;
        y = (a.vector[u].mask & 0x0C) != 0;
      } else {
        x = scalar_lane(a.scalar[u]) == abi::kDepthComponent;
        y = scalar_lane(a.scalar[u]) == abi::kStencilComponent;
      }
      info.writes_depth = info.writes_depth || x;
      info.writes_stencil = info.writes_stencil || y;
    }
  }
  const Optional<uint32_t> count = abi::work_register_count(info.registers, options.uniforms);
  if (!count.has_value()) [[unlikely]] return {};
  info.work_registers = count.value();
  return info;
}

}  // namespace hardware::mali_isa::midgard
