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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaLatency.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_isa {
namespace latency_data {

inline constexpr uint8_t kNotAllowed = 0xff, kPlaceCoupled = 0xfe, kPlaceDecoupled = 0xfd, kNone = 0xff;

// When a category rule applies (ShaderIsa.Latencies.md op_category keys).
enum class CatCond : uint8_t {
  Any, Reader, Writer, ReaderSrc01, ReaderSrc2, ReaderOther, Uniform, NotUniform, Pair, NotPair, F32, NotF32, DstGpr, DstNotGpr, Mma,
};
struct CatRule {
  SchedOp op;
  CatCond cond;
  uint16_t shapes, dst_types, src_types;   // CatCond::Mma: bit n for MmaShape / MmaType value n
  uint8_t category;                         // or kNotAllowed, kPlaceCoupled, kPlaceDecoupled
};
enum class CellKind : uint8_t { None, Value, Pred, Scoreboard };
// A row of a Turing/Ampere case table: first match wins. first/second: category masks (first = the writer of RAW and WAW's earlier writer,
// the reader of WAR). read_idx: the reader's source index the row is limited to (255 any).
struct PairRule {
  uint64_t first, second;
  CellKind kind;
  uint8_t a, b;
  uint8_t read_idx;
};
struct Cell {
  CellKind kind;
  uint8_t a, b;
};
struct FileModel {
  ArrayView<const char* const> names;
  ArrayView<const CatRule> rules;
  ArrayView<const PairRule> raw, war, waw;
  ArrayView<const Cell> raw_matrix, war_matrix, waw_matrix;   // [second * names.size() + first]
  uint8_t stand_in;
  uint64_t scoreboard;
  uint8_t udp, coupled, coupled_bindless, decoupled, decoupled_bindless;
  uint8_t hmma, imma;
};

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaLatencyTables.inc"

}  // namespace latency_data

namespace {

using namespace latency_data;

bool is_fp64(const SchedInstr& i) {
  switch (i.op) {
    case SchedOp::DAdd: case SchedOp::DFma: case SchedOp::DMul: case SchedOp::DMnMx: case SchedOp::DSetP:
      return true;
    default:
      return i.fp64;
  }
}

bool is_fp16(const SchedInstr& i) {
  switch (i.op) {
    case SchedOp::HAdd2: case SchedOp::HFma2: case SchedOp::HMul2: case SchedOp::HSet2: case SchedOp::HSetP2: case SchedOp::HMnMx2:
      return true;
    default:
      return i.fp16;
  }
}

bool is_texture(SchedOp op) {
  return op == SchedOp::Tex || op == SchedOp::Tld || op == SchedOp::Tld4 || op == SchedOp::Tmml || op == SchedOp::Txd || op == SchedOp::Txq;
}

// Pre-Turing variable-latency list (6.6 step 1): memory, texture, surface, attribute and interpolation operations, conversions, MUFU, double
// precision, BREV/FLO/POPC, SHFL, matrix operations, flow control, barriers, S2R and similar. IMAD/IMUL are fixed-latency from SM 7.0.
bool variable_before_turing(const SchedInstr& i, uint32_t sm) {
  if (is_fp64(i)) return true;
  switch (i.op) {
    case SchedOp::Ipa: case SchedOp::AL2P: case SchedOp::ALd: case SchedOp::ASt: case SchedOp::Out: case SchedOp::OutFinal: case SchedOp::Ld:
    case SchedOp::St: case SchedOp::Atom: case SchedOp::Ldc: case SchedOp::Ldcg: case SchedOp::CCtl: case SchedOp::MemBar: case SchedOp::SuLd:
    case SchedOp::SuSt: case SchedOp::SuAtom: case SchedOp::PixLd: case SchedOp::Isberd: case SchedOp::Isbewr: case SchedOp::LdTram:
    case SchedOp::Ldsm: case SchedOp::Tex: case SchedOp::Tld: case SchedOp::Tld4: case SchedOp::Tmml: case SchedOp::Txd: case SchedOp::Txq:
    case SchedOp::TexDepBar: case SchedOp::I2I: case SchedOp::F2F: case SchedOp::F2I: case SchedOp::I2F: case SchedOp::FRnd: case SchedOp::MuFu:
    case SchedOp::BRev: case SchedOp::Flo: case SchedOp::PopC: case SchedOp::Shfl: case SchedOp::Hmma: case SchedOp::Imma: case SchedOp::Movm:
    case SchedOp::Bra: case SchedOp::BSSy: case SchedOp::BSync: case SchedOp::Break: case SchedOp::BMov: case SchedOp::BClear:
    case SchedOp::WarpSync: case SchedOp::Exit: case SchedOp::Kill: case SchedOp::Ssy: case SchedOp::Sync: case SchedOp::Brk: case SchedOp::Pbk:
    case SchedOp::Cont: case SchedOp::Pcnt: case SchedOp::Bar: case SchedOp::Nanosleep: case SchedOp::S2R: case SchedOp::R2UR:
    case SchedOp::Redux: case SchedOp::Match: case SchedOp::TtuOpen: case SchedOp::TtuGo: case SchedOp::TtuLd: case SchedOp::TtuSt:
      return true;
    case SchedOp::IMad: case SchedOp::IMad64: case SchedOp::IMul:
      return sm < 70;
    default:
      return false;
  }
}

const FileModel* file_model(LatencyFamily family, SchedFile file) {
  switch (family) {
    case LatencyFamily::Turing:
      return file == SchedFile::Gpr ? &kSm75Gpr : file == SchedFile::Pred ? &kSm75Pred : file == SchedFile::UGpr ? &kSm75UGpr
           : file == SchedFile::UPred ? &kSm75UPred : nullptr;
    case LatencyFamily::Ampere:
      return file == SchedFile::Gpr ? &kSm80Gpr : file == SchedFile::Pred ? &kSm80Pred : file == SchedFile::UGpr ? &kSm80UGpr
           : file == SchedFile::UPred ? &kSm80UPred : nullptr;
    case LatencyFamily::Blackwell:
      return file == SchedFile::Gpr ? &kSm120Gpr : file == SchedFile::Pred ? &kSm120Pred : file == SchedFile::UGpr ? &kSm120UGpr
           : file == SchedFile::UPred ? &kSm120UPred : nullptr;
    default:
      return nullptr;
  }
}

bool mask_has(uint16_t mask, uint8_t value) { return mask == 0xffff || ((mask >> value) & 1) != 0; }

bool condition_holds(const CatRule& rule, const SchedInstr& i, bool reader, uint32_t idx) {
  switch (rule.cond) {
    case CatCond::Any: return true;
    case CatCond::Reader: return reader;
    case CatCond::Writer: return !reader;
    case CatCond::ReaderSrc01: return reader && idx <= 1;
    case CatCond::ReaderSrc2: return reader && idx == 2;
    case CatCond::ReaderOther: return reader && idx > 2;
    case CatCond::Uniform: return i.uniform;
    case CatCond::NotUniform: return !i.uniform;
    case CatCond::Pair: return i.dst[0].count == 2;
    case CatCond::NotPair: return i.dst[0].count != 2;
    case CatCond::F32: return i.f32;
    case CatCond::NotF32: return !i.f32;
    case CatCond::DstGpr: return i.dst[0].file == SchedFile::Gpr;
    case CatCond::DstNotGpr: return i.dst[0].file != SchedFile::Gpr;
    case CatCond::Mma:
      return mask_has(rule.shapes, static_cast<uint8_t>(i.mma_shape)) && mask_has(rule.dst_types, static_cast<uint8_t>(i.mma_dst)) &&
             mask_has(rule.src_types, static_cast<uint8_t>(i.mma_src));
  }
  return false;
}

// The category of `i` in `model` (kNone: not allowed).
uint8_t category(const FileModel& model, const SchedInstr& i, bool reader, uint32_t idx) {
  for (const CatRule& rule : model.rules) {
    if (rule.op != i.op || !condition_holds(rule, i, reader, idx)) continue;
    uint8_t c = rule.category;
    if (c == kPlaceCoupled || c == kPlaceDecoupled) {
      const bool bindless = reader && idx < kSchedSrcs && ((i.bindless_sources >> idx) & 1) != 0;
      if (i.uniform) c = model.udp;
      else if (c == kPlaceCoupled) c = bindless ? model.coupled_bindless : model.coupled;
      else c = bindless ? model.decoupled_bindless : model.decoupled;
    }
    return c;
  }
  return kNone;
}

// A table distance; false for a pair the table does not allow.
bool lookup(const FileModel& model, ArrayView<const PairRule> rules, ArrayView<const Cell> matrix, uint8_t first, uint8_t second, uint32_t read_idx,
            bool first_predicated, uint32_t* out) {
  if (first == kNone || second == kNone) [[unlikely]] return false;
  Cell cell{CellKind::None, 0, 0};
  if (!matrix.empty()) {
    const uint64_t n = model.names.size();
    if (first >= n || second >= n) [[unlikely]] return false;
    cell = matrix[second * n + first];
  } else {
    for (const PairRule& rule : rules) {
      if (((rule.first >> first) & 1) == 0 || ((rule.second >> second) & 1) == 0) continue;
      if (rule.read_idx != 0xff && rule.read_idx != read_idx) continue;
      cell = Cell{rule.kind, rule.a, rule.b};
      break;
    }
  }
  switch (cell.kind) {
    case CellKind::None: return false;
    case CellKind::Value: case CellKind::Scoreboard: *out = cell.b; return true;
    case CellKind::Pred: *out = first_predicated ? uint32_t{cell.a} + cell.b : cell.b; return true;
  }
  return false;
}

uint32_t adjust(const FileModel& model, uint8_t c) { return (c != kNone && c == model.hmma) ? 9u : (c != kNone && c == model.imma) ? 7u : 0u; }

}  // namespace

LatencyModel::LatencyModel(const Generation& generation) : generation_(generation) {
  switch (generation.framing) {
    case Framing::None: family_ = LatencyFamily::None; break;
    case Framing::KeplerSm30: case Framing::KeplerSm32: family_ = LatencyFamily::Kepler; break;
    case Framing::Maxwell: family_ = LatencyFamily::Maxwell; break;
    case Framing::Volta:
      family_ = generation.sm >= 100 ? LatencyFamily::Blackwell
              : generation.sm >= 80 && generation.sm < 90 ? LatencyFamily::Ampere
              : generation.sm >= 73 && generation.sm < 80 ? LatencyFamily::Turing
              : LatencyFamily::Volta;   // SM 7.0, 7.2 and Hopper (SM 9.0)
      break;
  }
}

uint32_t LatencyModel::upper_bound() const {
  switch (family_) {
    case LatencyFamily::Kepler: return 24;
    case LatencyFamily::Maxwell: return 14;
    case LatencyFamily::Volta: return 15;
    case LatencyFamily::Turing: return 25;
    case LatencyFamily::Ampere: case LatencyFamily::Blackwell: return 30;
    case LatencyFamily::None: break;
  }
  return 0;
}

bool LatencyModel::scoreboard_exempt(SchedOp op) {
  switch (op) {
    case SchedOp::BClear: case SchedOp::Break: case SchedOp::BSSy: case SchedOp::BSync: case SchedOp::Ssy: case SchedOp::Sync: case SchedOp::Brk:
    case SchedOp::Pbk: case SchedOp::Cont: case SchedOp::Pcnt: case SchedOp::Bra: case SchedOp::Nanosleep: case SchedOp::Exit:
    case SchedOp::TtuOpen: case SchedOp::TtuGo:
      return true;
    default:
      return false;
  }
}

bool LatencyModel::variable_latency(const SchedInstr& instr) const {
  switch (family_) {
    case LatencyFamily::None: case LatencyFamily::Kepler: return false;
    case LatencyFamily::Maxwell: case LatencyFamily::Volta: return variable_before_turing(instr, generation_.sm);
    default: break;
  }
  // Turing and later: the needs_scoreboards rows, on the uniform model for uniform instructions.
  const FileModel* model = file_model(family_, instr.uniform ? SchedFile::UGpr : SchedFile::Gpr);
  const uint8_t c = category(*model, instr, false, 0);
  if (c == kNone) return true;   // no category: schedule it the safe way
  return ((model->scoreboard >> c) & 1) != 0;
}

uint32_t LatencyModel::exec_latency(const SchedInstr& instr) const {
  const SchedOp op = instr.op;
  switch (family_) {
    case LatencyFamily::Kepler:
      if (is_texture(op)) return 17;
      if (op == SchedOp::MemBar) return 16;
      if (op == SchedOp::Exit) return 15;
      if ((op == SchedOp::Cont || op == SchedOp::Brk) && generation_.sm == 30) return 5;
      return 1;
    case LatencyFamily::Maxwell:
      switch (op) {
        case SchedOp::CCtl: case SchedOp::MemBar: case SchedOp::Bra: case SchedOp::Sync: case SchedOp::Brk: case SchedOp::Cont:
        case SchedOp::Pbk: case SchedOp::Pcnt: case SchedOp::Ssy: case SchedOp::Exit: case SchedOp::Bar: case SchedOp::Kill:
        case SchedOp::OutFinal:
          return 13;
        default:
          return 1;
      }
    case LatencyFamily::Volta: case LatencyFamily::Turing: case LatencyFamily::Ampere: case LatencyFamily::Blackwell:
      switch (op) {
        case SchedOp::Bar: case SchedOp::MemBar: return generation_.sm >= 80 ? 6 : 5;
        case SchedOp::Nanosleep: return 5;
        case SchedOp::CCtl: return 11;
        // The ray-tracing operations take 1 to 6 cycles (6.6) without a per-operation value: the largest is used.
        case SchedOp::TtuOpen: case SchedOp::TtuGo: case SchedOp::TtuLd: case SchedOp::TtuSt: case SchedOp::TtuMacroFuse: return 6;
        default: return 1;
      }
    case LatencyFamily::None:
      break;
  }
  return 1;
}

bool LatencyModel::needs_trailing_nop(const SchedInstr& instr) const {
  return uses_scoreboards() && exec_latency(instr) > 1 && instr.op != SchedOp::TtuMacroFuse;
}

uint32_t LatencyModel::fixed_raw(const SchedInstr& w, SchedFile file, const SchedInstr* reader) const {
  const bool guard = reader == nullptr;
  switch (family_) {
    case LatencyFamily::Kepler: {
      // Predicates as GPRs; a predicate read by a later guard 13 (the larger of the two for an unknown reader).
      uint32_t v = 9;
      if (w.op == SchedOp::Ipa || w.op == SchedOp::IMul) v = 15;
      else if (w.op == SchedOp::Ld || w.op == SchedOp::ALd) v = 24;
      else if (w.op == SchedOp::ISetP || w.op == SchedOp::PSetP || ((w.op == SchedOp::IAdd2 || w.op == SchedOp::IAdd2X) && w.carry_out)) v = 13;
      else if (is_texture(w.op)) v = 17;
      if (is_fp64(w)) v = 20;
      if (guard && file == SchedFile::Pred && v < 13) v = 13;
      return v;
    }
    case LatencyFamily::Maxwell: {
      const bool wide = is_fp64(w) || is_fp16(w);
      if (file == SchedFile::Carry) return 6;
      if (file == SchedFile::Pred) return guard ? (wide ? 14u : 13u) : (wide ? 14u : 13u);
      return wide ? 13u : 6u;
    }
    case LatencyFamily::Volta: {
      const bool volta = generation_.sm < 80;
      const bool wide = volta && (is_fp64(w) || is_fp16(w));
      if (file == SchedFile::UGpr) return 12;
      if (file == SchedFile::UPred) return 11;
      if (file == SchedFile::Pred) {
        if (guard) {
          const uint32_t g = (volta && (w.op == SchedOp::DSetP || w.op == SchedOp::HSetP2)) ? 15u : 13u;
          const uint32_t r = wide ? 15u : 13u;   // an unknown reader may also be an ordinary predicate reader
          return g > r ? g : r;
        }
        return wide ? 15u : 13u;
      }
      return wide ? 13u : 6u;
    }
    default:
      break;
  }
  return upper_bound();
}

uint32_t LatencyModel::raw(const SchedInstr& writer, uint32_t dst_idx, SchedFile file, const SchedInstr* reader, uint32_t src_idx) const {
  if (family_ == LatencyFamily::None || file == SchedFile::Barrier) return 0;   // convergence barriers are scoreboarded in hardware
  if (family_ == LatencyFamily::Kepler) return fixed_raw(writer, file, reader);
  if (family_ == LatencyFamily::Maxwell || family_ == LatencyFamily::Volta) {
    // A variable-latency producer is covered by its scoreboard (or by the hardware for the exempt ones), except NAK's Volta-row rule for a
    // guard predicate, which names DSETP (variable-latency) itself: the guard distance applies on top of the scoreboard.
    const bool volta_guard = family_ == LatencyFamily::Volta && reader == nullptr && file == SchedFile::Pred;
    if (variable_latency(writer) && !volta_guard) return 1;
    return fixed_raw(writer, file, reader);
  }
  const FileModel* model = file_model(family_, file);
  if (model == nullptr) [[unlikely]] return upper_bound();
  const uint8_t w = category(*model, writer, false, dst_idx);
  const uint8_t r = reader != nullptr ? category(*model, *reader, true, src_idx) : model->stand_in;
  uint32_t v = 0;
  if (!lookup(*model, model->raw, model->raw_matrix, w, r, reader != nullptr ? src_idx : 0xff, writer.has_guard(), &v)) return upper_bound();
  if (family_ == LatencyFamily::Blackwell) {
    if (file == SchedFile::Gpr) {
      uint32_t a = adjust(*model, w), b = adjust(*model, r);
      a = a > b ? a : b;
      v += a > 1 ? a : 1;
    } else {
      v += 1;
    }
  }
  return v;
}

uint32_t LatencyModel::war(const SchedInstr& reader, uint32_t src_idx, const SchedInstr& writer, uint32_t dst_idx, SchedFile file) const {
  if (family_ == LatencyFamily::None || file == SchedFile::Barrier) return 0;
  if (family_ == LatencyFamily::Kepler || family_ == LatencyFamily::Maxwell || family_ == LatencyFamily::Volta) return 4;
  const FileModel* model = file_model(family_, file);
  if (model == nullptr) [[unlikely]] return upper_bound();
  const uint8_t r = category(*model, reader, true, src_idx);
  const uint8_t w = category(*model, writer, false, dst_idx);
  uint32_t v = 0;
  if (!lookup(*model, model->war, model->war_matrix, r, w, 0xff, reader.has_guard(), &v)) return upper_bound();
  if (family_ == LatencyFamily::Blackwell && file == SchedFile::Gpr) {
    const uint32_t a = adjust(*model, r), b = adjust(*model, w);
    v += a > b ? a : b;
  }
  return v;
}

uint32_t LatencyModel::waw(const SchedInstr& first, uint32_t first_dst, const SchedInstr& second, uint32_t second_dst, SchedFile file) const {
  if (family_ == LatencyFamily::None || file == SchedFile::Barrier) return 0;
  if (family_ == LatencyFamily::Kepler || family_ == LatencyFamily::Maxwell || family_ == LatencyFamily::Volta) {
    // As RAW of the first writer.
    return raw(first, first_dst, file, &second, 0);
  }
  const FileModel* model = file_model(family_, file);
  if (model == nullptr) [[unlikely]] return upper_bound();
  const uint8_t a = category(*model, first, false, first_dst);
  const uint8_t b = category(*model, second, false, second_dst);
  uint32_t v = 0;
  if (!lookup(*model, model->waw, model->waw_matrix, a, b, 0xff, first.has_guard(), &v)) return upper_bound();
  if (family_ == LatencyFamily::Blackwell && file == SchedFile::Gpr) {
    const uint32_t x = adjust(*model, a), y = adjust(*model, b);
    v += x > y ? x : y;
  }
  return v;
}

uint32_t LatencyModel::war_bound(const SchedInstr& reader, uint32_t src_idx, SchedFile file) const {
  if (family_ == LatencyFamily::None || file == SchedFile::Barrier) return 0;
  if (family_ == LatencyFamily::Kepler || family_ == LatencyFamily::Maxwell || family_ == LatencyFamily::Volta) return 4;
  const FileModel* model = file_model(family_, file);
  if (model == nullptr) [[unlikely]] return upper_bound();
  const uint8_t r = category(*model, reader, true, src_idx);
  if (r == kNone) return upper_bound();
  uint32_t best = 0;
  bool any = false;
  for (uint64_t w = 0; w < model->names.size(); ++w) {
    uint32_t v = 0;
    if (!lookup(*model, model->war, model->war_matrix, r, static_cast<uint8_t>(w), 0xff, reader.has_guard(), &v)) continue;
    if (family_ == LatencyFamily::Blackwell && file == SchedFile::Gpr) {
      const uint32_t a = adjust(*model, r), b = adjust(*model, static_cast<uint8_t>(w));
      v += a > b ? a : b;
    }
    best = v > best ? v : best;
    any = true;
  }
  return any ? best : upper_bound();
}

uint32_t LatencyModel::waw_bound(const SchedInstr& writer, uint32_t dst_idx, SchedFile file) const {
  if (family_ == LatencyFamily::None || file == SchedFile::Barrier) return 0;
  if (family_ == LatencyFamily::Kepler || family_ == LatencyFamily::Maxwell || family_ == LatencyFamily::Volta) return raw(writer, dst_idx, file, nullptr, 0);
  const FileModel* model = file_model(family_, file);
  if (model == nullptr) [[unlikely]] return upper_bound();
  const uint8_t a = category(*model, writer, false, dst_idx);
  if (a == kNone) return upper_bound();
  uint32_t best = 0;
  bool any = false;
  for (uint64_t b = 0; b < model->names.size(); ++b) {
    uint32_t v = 0;
    if (!lookup(*model, model->waw, model->waw_matrix, a, static_cast<uint8_t>(b), 0xff, writer.has_guard(), &v)) continue;
    if (family_ == LatencyFamily::Blackwell && file == SchedFile::Gpr) {
      const uint32_t x = adjust(*model, a), y = adjust(*model, static_cast<uint8_t>(b));
      v += x > y ? x : y;
    }
    best = v > best ? v : best;
    any = true;
  }
  return any ? best : upper_bound();
}

const char* LatencyModel::category_name(const SchedInstr& instr, SchedFile file, bool reader, uint32_t idx) const {
  const FileModel* model = file_model(family_, file);
  if (model == nullptr) return nullptr;
  const uint8_t c = category(*model, instr, reader, idx);
  return c < model->names.size() ? model->names[c] : nullptr;
}

}  // namespace hardware::nv_isa
