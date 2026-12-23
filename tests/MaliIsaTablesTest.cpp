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

// Host test of the generated Midgard opcode tables (MaliIsaMidgardTables.*) and Bifrost message properties (MaliIsaBifrostMessages.*) against
// docs/Hardware/Arm/MaliShaderIsa.Midgard.md and MaliShaderIsa.BifrostMessages.md: spot rows of each table, the lookups and their misses, the
// tag sizes, and a cross-check of every Bifrost message row with the Bifrost instruction tables (each names an encodable instruction of its unit).
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardTables.hpp"

using namespace hardware::mali_isa;
namespace md = hardware::mali_isa::midgard;
namespace bf = hardware::mali_isa::bifrost;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool same(const char* a, const char* b) { return StringView(a) == StringView(b); }

void test_midgard_tags() {
  CHECK(md::tag(0).kind == md::TagKind::Invalid && md::tag(0).quadwords == 0);
  CHECK(md::tag(1).kind == md::TagKind::Break);
  CHECK(md::tag(5).kind == md::TagKind::LoadStore && md::tag(5).quadwords == 1);
  CHECK(md::tag(3).kind == md::TagKind::Texture && md::tag(2).kind == md::TagKind::TextureVertex && md::tag(4).kind == md::TagKind::TextureBarrier);
  for (uint8_t t = 8; t < 16; ++t) {
    CHECK(md::is_alu_tag(t));
    CHECK(md::tag(t).quadwords == (t & 3) + 1);
    CHECK(md::tag(t).kind == ((t & 4) ? md::TagKind::AluWriteout : md::TagKind::Alu));
  }
  for (uint8_t t = 0; t < 8; ++t) CHECK(!md::is_alu_tag(t));
  CHECK(md::tag(0x1B).kind == md::TagKind::Alu && md::tag(0x1B).quadwords == 4);   // only the low 4 bits count
}

void test_midgard_opcodes() {
  const md::AluOpcode* fadd = md::find_alu(uint8_t{0x10});
  CHECK(fadd && same(fadd->name, "fadd") && same(fadd->mnemonic, "FADD") && fadd->units == (md::unit::kSadd | md::unit::kVadd) &&
        (fadd->flags & md::alu_flag::kCommutative) != 0);
  const md::AluOpcode* fma = md::find_alu(StringView("ffma"));
  CHECK(fma && fma->opcode == 0x38 && fma->units == md::unit::kVlut && fma->flags == 0);
  const md::AluOpcode* fmov = md::find_alu(uint8_t{0x30});
  CHECK(fmov && (fmov->flags & md::alu_flag::kMoveLike) != 0 && fmov->units == 0x1F);
  // iadd and ishladd share the spelling ADD; the names tell them apart.
  CHECK(md::find_alu(StringView("iadd"))->opcode == 0x40 && md::find_alu(StringView("ishladd"))->opcode == 0x41);
  const md::AluOpcode* freduce = md::find_alu(uint8_t{0x3F});
  CHECK(freduce && freduce->units == 0);   // listed without units
  uint32_t reductions = 0, conversions = 0;
  for (const md::AluOpcode& op : md::kAluOpcodes) {
    reductions += op.channels != 0;
    conversions += (op.flags & md::alu_flag::kConversion) != 0;
    CHECK(md::find_alu(op.opcode) == &op && md::find_alu(StringView(op.name)) == &op);
  }
  CHECK(reductions == 23 && conversions == 28);
  CHECK(md::find_alu(uint8_t{0x00}) == nullptr && md::find_alu(StringView("nope")) == nullptr && md::find_alu(StringView()) == nullptr);

  const md::LoadStoreOpcode* aadd = md::find_load_store(uint8_t{0x40});
  CHECK(aadd && aadd->size == 32 && aadd->flags == (md::ldst_flag::kSideEffects | md::ldst_flag::kAddress | md::ldst_flag::kAtomic));
  CHECK(md::find_load_store(uint8_t{0x41})->size == 64);
  const md::LoadStoreOpcode* trap = md::find_load_store(uint8_t{0xFC});
  CHECK(trap && trap->mnemonic[0] == 0 && trap->flags == md::ldst_flag::kNoProperties && trap->size == 0);
  CHECK(md::find_load_store(uint8_t{0x03})->flags == 0 && md::find_load_store(uint8_t{0x0D})->flags == md::ldst_flag::kAttrib);
  uint32_t stores = 0;
  for (const md::LoadStoreOpcode& op : md::kLoadStoreOpcodes) {
    stores += (op.flags & md::ldst_flag::kStore) != 0;
    CHECK(op.size == 0 || op.size == 16 || op.size == 32 || op.size == 64);
    CHECK(md::find_load_store(op.opcode) == &op);
  }
  CHECK(stores == 25);
  CHECK(md::find_load_store(uint8_t{0x00}) == nullptr);

  CHECK(same(md::find_texture(uint8_t{1})->mnemonic, "TEX") && same(md::find_texture(uint8_t{11})->name, "barrier"));
  CHECK(md::find_texture(StringView("derivative"))->opcode == 13);
  CHECK(md::find_texture(uint8_t{0}) == nullptr && md::find_texture(uint8_t{3}) == nullptr && md::find_texture(uint8_t{16}) == nullptr &&
        md::find_texture(uint8_t{0xF1}) == nullptr);
}

void test_bifrost_rows() {
  const bf::MessageRow* blend = bf::find_row(StringView("BLEND"), table::Unit::Add);
  CHECK(blend && blend->message_type == bf::message::kBlend && blend->staging == bf::StagingUse::Read &&
        blend->staging_count == bf::kCountFromSrCount && blend->last_tuple_only && blend->destinations == 1);
  CHECK(bf::staging_registers(*blend, 4, 9) == 4);
  CHECK(bf::find_row(StringView("BLEND"), table::Unit::Fma) == nullptr);
  const bf::MessageRow* atest = bf::find_row(StringView("ATEST"), table::Unit::Add);
  CHECK(atest && atest->message_type == bf::message::kAtest && atest->no_t_sources && bf::staging_registers(*atest, 7, 7) == 1);
  const bf::MessageRow* cmp = bf::find_row(StringView("ACMPXCHG.i64"), table::Unit::Add);
  CHECK(cmp && cmp->staging == bf::StagingUse::ReadWrite && cmp->staging_count == 4 && cmp->message_type == bf::message::kAtomic);
  const bf::MessageRow* c = bf::find_row(StringView("ATOM_C.i32"), table::Unit::Fma);
  CHECK(c && !bf::is_message(*c) && c->last_tuple_only && c->destinations == 0 && bf::staging_registers(*c, 3, 3) == 0);
  const bf::MessageRow* barrier = bf::find_row(StringView("BARRIER"), table::Unit::Add);
  CHECK(barrier && barrier->message_type == bf::message::kBarrier && barrier->last_tuple_only);
  const bf::MessageRow* discard = bf::find_row(StringView("DISCARD.f32"), table::Unit::Add);
  CHECK(discard && discard->message_type == bf::kScheduleAsMessage && bf::is_message(*discard));
  uint32_t unknown = 0, by_format = 0, nops = 0, two = 0;
  for (const bf::MessageRow& row : bf::kMessageRows) {
    unknown += row.message_type == bf::kUnknownMessageType;
    by_format += row.staging_count == bf::kCountFromFormat;
    nops += row.encoding != 0;
    two += row.destinations == 2;
    CHECK((row.staging == bf::StagingUse::None) == (row.staging_count == 0));
    CHECK(bf::find_row(StringView(row.mnemonic), row.unit) == &row);
  }
  if (!(unknown == 2 && nops == 2 && two == 1 && by_format == 18)) printf("  %u %u %u %u\n", unknown, nops, two, by_format);
  CHECK(unknown == 2 && nops == 2 && two == 1 && by_format == 18);
  CHECK(bf::find_row(StringView("FADD.f32"), table::Unit::Fma) == nullptr && bf::find_row(StringView(), table::Unit::Add) == nullptr);
}

// The rows name instructions of the Bifrost tables in the same unit, and the two NOP rows decode to NOP from their encodings. The message document
// was made from a description shared with Valhall, and 25 of its rows name instructions that have no Bifrost encoding (a gap in the status file):
// those are listed here, so that a new mismatch fails.
constexpr const char* kNotInBifrost[] = {
    "ATOM.i32", "ATOM.i64", "ATOM1_RETURN.i32", "ATOM1_RETURN.i64", "ATOM_RETURN.i32", "ATOM_RETURN.i64", "BRANCHZI", "LD_PKA.i128", "LD_PKA.i16",
    "LD_PKA.i24", "LD_PKA.i32", "LD_PKA.i48", "LD_PKA.i64", "LD_PKA.i8", "LD_PKA.i96", "LD_TEX", "LD_TEX_IMM", "LD_VAR_BUF.f16", "LD_VAR_BUF.f32",
    "LD_VAR_BUF_IMM.f16", "LD_VAR_BUF_IMM.f32", "LEA_BUF_IMM", "TEXC_DUAL", "TEX_FETCH", "TEX_GATHER", "TEX_SINGLE"};

bool listed_missing(const char* mnemonic) {
  for (const char* m : kNotInBifrost) {
    if (StringView(m) == StringView(mnemonic)) return true;
  }
  return false;
}
void test_bifrost_cross_check() {
  const Codec codec(table::kBifrostTables);
  const Codec valhall(table::kValhallTables);
  uint32_t found = 0, missing = 0;
  for (const bf::MessageRow& row : bf::kMessageRows) {
    if (row.encoding != 0) {
      DecodedWord d;
      const CodecStatus st = codec.decode(row.encoding, 0x61, row.unit, &d);
      CHECK(st == CodecStatus::Ok && codec.tables().name(codec.instruction(d.index).name) == StringView("NOP.i32"));
      if (st == CodecStatus::Ok) CHECK(bf::row_of(codec, d.index) == &row);
      ++found;
      continue;
    }
    const Optional<uint16_t> index = codec.find(StringView(row.mnemonic), 0x61, row.unit);
    const Optional<uint16_t> index7 = codec.find(StringView(row.mnemonic), 0x72, row.unit);
    if (!index.has_value() && !index7.has_value()) {
      if (!listed_missing(row.mnemonic)) printf("  no instruction %s in its unit\n", row.mnemonic);
      CHECK(listed_missing(row.mnemonic));
      ++missing;
      continue;
    }
    ++found;
    CHECK(bf::row_of(codec, index.has_value() ? index.value() : index7.value()) == &row);
  }
  CHECK(missing == sizeof(kNotInBifrost) / sizeof(kNotInBifrost[0]) && found + missing == 139);
  // Plain operations have no row; other instruction sets and bad indices give none.
  CHECK(bf::row_of(codec, codec.find(StringView("FADD.f32"), 0x61, table::Unit::Fma).value()) == nullptr);
  CHECK(bf::row_of(codec, 0xFFFF) == nullptr && bf::row_of(valhall, 0) == nullptr);
}

}  // namespace

int main() {
  test_midgard_tags();
  test_midgard_opcodes();
  test_bifrost_rows();
  test_bifrost_cross_check();
  if (g_failed) {
    printf("MaliIsaTablesTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliIsaTablesTest: all passed\n");
  return 0;
}
