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

// Host test of the Mali shader ABI helpers (MaliIsaAbi.*) against docs/Hardware/Arm/MaliShaderIsa.md sections 5.2, 9.6 and 11.1: the preload
// registers of each stage and architecture, the v6/v7 preload bits (fragment coverage on bit 7), the v9 to v14 mask (r60, r61 always for
// fragment shaders), the v15 mask, the register allocation and count fields, the v15 program pointer and resident thread count, the FAU slots.
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaAbi.hpp"

using namespace hardware::mali_isa::abi;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t r(uint32_t n) { return uint64_t{1} << n; }

void test_preload_registers() {
  // Vertex: the table of section 11.1.
  CHECK(preload_register(Stage::Vertex, Preload::PositionResultPointer, 0x60).value() == 58);
  CHECK(!preload_register(Stage::Vertex, Preload::PositionResultPointer, 0x90).has_value());
  CHECK(preload_register(Stage::Vertex, Preload::VertexId, 0x72).value() == 61 && preload_register(Stage::Vertex, Preload::VertexId, 0x90).value() == 60);
  CHECK(preload_register(Stage::Vertex, Preload::InstanceId, 0x60).value() == 62 && preload_register(Stage::Vertex, Preload::InstanceId, 0xA0).value() == 61);
  CHECK(preload_register(Stage::Vertex, Preload::InternalVertexIndex, 0x90).value() == 59);
  CHECK(preload_register(Stage::Vertex, Preload::DrawId, 0xC0).value() == 62 && preload_register(Stage::Vertex, Preload::ViewId, 0xE0).value() == 63);
  CHECK(!preload_register(Stage::Vertex, Preload::DrawId, 0x70).has_value());
  // Fragment: the same from v6 on.
  for (uint8_t arch : {uint8_t{0x60}, uint8_t{0x70}, uint8_t{0x90}, uint8_t{0xE0}}) {
    CHECK(preload_register(Stage::Fragment, Preload::PrimitiveId, arch).value() == 57);
    CHECK(preload_register(Stage::Fragment, Preload::PrimitiveFlags, arch).value() == 58);
    CHECK(preload_register(Stage::Fragment, Preload::PixelPosition, arch).value() == 59);
    CHECK(preload_register(Stage::Fragment, Preload::Coverage, arch).value() == 60);
    CHECK(preload_register(Stage::Fragment, Preload::SampleInfo, arch).value() == 61);
    CHECK(preload_register(Stage::Fragment, Preload::FrameArgument, arch).value() == 62);
    CHECK(preload_register(Stage::Compute, Preload::LocalIdXY, arch).value() == 55);
    CHECK(preload_register(Stage::Compute, Preload::LocalIdZ, arch).value() == 56);
    CHECK(preload_register(Stage::Compute, Preload::WorkgroupIdZ, arch).value() == 59);
    CHECK(preload_register(Stage::Compute, Preload::GlobalIdX, arch).value() == 60);
    CHECK(preload_register(Stage::Compute, Preload::GlobalIdZ, arch).value() == 62);
  }
  // A value of another stage; Midgard; v15 (not documented).
  CHECK(!preload_register(Stage::Compute, Preload::VertexId, 0x90).has_value());
  CHECK(!preload_register(Stage::Fragment, Preload::Coverage, 0x50).has_value());
  CHECK(!preload_register(Stage::Compute, Preload::GlobalIdX, 0xF0).has_value());
  CHECK(preload_width(Preload::FrameArgument) == 2 && preload_width(Preload::PositionResultPointer) == 2 && preload_width(Preload::VertexId) == 1);
}

void test_preload_bits() {
  // v6/v7: bit n enables r(48 + n); fragment coverage r60 is bit 7.
  CHECK(bifrost_preload_bits(Stage::Compute, r(55) | r(62)).value() == ((1u << 7) | (1u << 14)));
  CHECK(bifrost_preload_bits(Stage::Compute, 0).value() == 0);
  CHECK(!bifrost_preload_bits(Stage::Compute, r(63)).has_value() && !bifrost_preload_bits(Stage::Compute, r(54)).has_value());
  CHECK(bifrost_preload_bits(Stage::Vertex, r(58) | r(59) | r(61) | r(62)).value() == ((1u << 10) | (1u << 11) | (1u << 13) | (1u << 14)));
  CHECK(!bifrost_preload_bits(Stage::Vertex, r(60)).has_value());
  CHECK(bifrost_preload_bits(Stage::Fragment, r(60)).value() == (1u << 7));
  CHECK(bifrost_preload_bits(Stage::Fragment, r(57) | r(58) | r(59) | r(61)).value() == ((1u << 9) | (1u << 10) | (1u << 11) | (1u << 13)));
  CHECK(!bifrost_preload_bits(Stage::Fragment, r(62)).has_value());
  // v9 to v14: one bit per register r48 to r63; fragment shaders always r60 and r61.
  CHECK(valhall_preload_mask(Stage::Fragment, 0).value() == ((1u << 12) | (1u << 13)));
  CHECK(valhall_preload_mask(Stage::Fragment, r(62) | r(63)).value() == ((1u << 12) | (1u << 13) | (1u << 14) | (1u << 15)));
  CHECK(valhall_preload_mask(Stage::Compute, r(55) | r(60)).value() == ((1u << 7) | (1u << 12)));
  CHECK(valhall_preload_mask(Stage::Vertex, r(59) | r(60) | r(61) | r(62) | r(63)).value() == 0xF800);
  CHECK(!valhall_preload_mask(Stage::Vertex, r(58)).has_value() && !valhall_preload_mask(Stage::Compute, r(3)).has_value());
  CHECK(!valhall_preload_mask(Stage::Compute, r(63)).has_value());
  // v15: the low 16 bits of the live-in mask.
  CHECK(v15_preload_mask(0x12345ULL) == 0x2345 && v15_preload_mask(r(16)) == 0);
  CHECK(with_v15_preload(0xABCD0000u, 0x00FF) == 0xABCD00FFu && with_v15_preload(0xABCD1234u, 0) == 0xABCD0000u);
}

void test_registers() {
  CHECK(fits_32_registers(0xFFFF00000000FFFFULL) && !fits_32_registers(r(16)) && !fits_32_registers(r(47)));
  CHECK(valhall_register_allocation(r(0) | r(63)) == 2 && valhall_register_allocation(r(20)) == 0);
  CHECK(with_valhall_register_allocation(0x3FFFFFFFu, 2) == 0xBFFFFFFFu && with_valhall_register_allocation(0xFFFFFFFFu, 0) == 0x3FFFFFFFu);
  CHECK(!has_register_allocation(0x60) && !has_register_allocation(0x61) && has_register_allocation(0x70) && has_register_allocation(0xE0));
  CHECK(!has_register_allocation(0xF0));
  // v15: count / 8 - 1 after rounding up to 16 (at least 16).
  CHECK(v15_register_count_field(0).value() == 1 && v15_register_count_field(16).value() == 1 && v15_register_count_field(17).value() == 3);
  CHECK(v15_register_count_field(128).value() == 15 && !v15_register_count_field(129).has_value());
  for (uint32_t n = 0; n <= 128; ++n) {
    const uint8_t f = v15_register_count_field(n).value();
    const uint32_t back = v15_registers_from_field(f).value();
    CHECK(back >= n && back % 16 == 0 && back >= 16 && back < n + 16 + (n == 0 ? 16 : 0));
  }
  CHECK(!v15_registers_from_field(0).has_value() && !v15_registers_from_field(2).has_value() && !v15_registers_from_field(17).has_value());
  CHECK(with_v15_register_count(0xFFFFFFFFu, 3) == (0xFFFFFFFFu & ~(0x1Fu << 20)) + (3u << 20));
  CHECK(v15_program_pointer(0x1000, 40).value() == (0x1000 | 5));
  CHECK(!v15_program_pointer(0x1010, 40).has_value() && !v15_program_pointer(0x1000, 200).has_value());
  CHECK(v15_program_pointer(0xFFFFFFFFE0ULL, 128).value() == 0xFFFFFFFFEFULL);
  // Resident threads: file / rounded count, down to the granularity, at most the maximum.
  CHECK(v15_resident_threads(65536, 40, 64, 2048) == 1344);   // 65536 / 48 = 1365, down to 1344
  CHECK(v15_resident_threads(65536, 16, 64, 2048) == 2048);
  CHECK(v15_resident_threads(65536, 200, 64, 2048) == 0);
  CHECK(v15_resident_threads(1000, 128, 0, 2048) == 7);
}

void test_uniforms() {
  CHECK(fau_uniform_slots(0).value() == 0 && fau_uniform_slots(1).value() == 1 && fau_uniform_slots(3).value() == 2);
  CHECK(fau_uniform_slots(128).value() == 64 && !fau_uniform_slots(129).has_value());
}

}  // namespace

// The v7 message preload (section 11.1, MaliBifrost.Descriptors.md "Message Preload").
void test_message_preload() {
  MessagePreload ld;
  ld.type = MessagePreloadType::LdVar;
  ld.varying_index = 19;
  ld.format = PreloadFormat::F16;
  ld.components = 3;
  // type 1 in 3:0, index 19 in 8:4, format 1 in 10:9, components - 1 = 2 in 12:11.
  CHECK(pack_message_preload(ld).value_or(0) == (1u | 19u << 4 | 1u << 9 | 2u << 11));
  MessagePreload tex;
  tex.type = MessagePreloadType::VarTex;
  tex.varying_index = 5;
  tex.texture_index = 3;
  tex.skip = true;
  tex.zero_lod = true;
  CHECK(pack_message_preload(tex).value_or(0) == (2u | 5u << 4 | 3u << 7 | 1u << 14 | 1u << 15));
  CHECK(pack_message_preload(MessagePreload{}).value_or(1) == 0);
  // Out of range.
  MessagePreload bad = ld;
  bad.varying_index = 32;
  CHECK(!pack_message_preload(bad).has_value());
  bad = ld;
  bad.components = 0;
  CHECK(!pack_message_preload(bad).has_value());
  bad.components = 5;
  CHECK(!pack_message_preload(bad).has_value());
  bad = tex;
  bad.varying_index = 8;
  CHECK(!pack_message_preload(bad).has_value());
  bad = tex;
  bad.texture_index = 4;
  CHECK(!pack_message_preload(bad).has_value());
  // Every 16-bit value: what unpacks packs back to itself; count the defined values (1 + 32 x 2 x 4 LD_VAR + 8 x 4 x 2 x 2 x 2 VAR_TEX).
  uint32_t valid = 0;
  for (uint32_t v = 0; v < 0x10000; ++v) {
    const Optional<MessagePreload> p = unpack_message_preload(static_cast<uint16_t>(v));
    if (!p.has_value()) continue;
    ++valid;
    CHECK(pack_message_preload(p.value()).value_or(0xFFFF) == v);
  }
  CHECK(valid == 1 + 256 + 256);
  CHECK(message_preload_word(0x1234, 0xABCD) == 0xABCD1234u);
  CHECK(message_preload_register(0, 0) == 0 && message_preload_register(0, 3) == 3 && message_preload_register(1, 0) == 4 && message_preload_register(1, 3) == 7);

  // Which messages become preloads.
  VaryingMessage m;
  m.varying_index = 2;
  m.components = 4;
  m.register_format = 0;
  const Optional<MessagePreload> p = message_preload_for(m, 0x72);
  CHECK(p.has_value() && p.value().type == MessagePreloadType::LdVar && p.value().varying_index == 2 && p.value().components == 4);
  CHECK(!message_preload_for(m, 0x60).has_value() && !message_preload_for(m, 0x90).has_value());   // v7 only
  m.sample = VaryingSample::Sample;
  CHECK(!message_preload_for(m, 0x70).has_value());
  m.sample_source_r61 = true;
  CHECK(message_preload_for(m, 0x70).has_value());
  m.sample = VaryingSample::Centroid;
  CHECK(!message_preload_for(m, 0x70).has_value());
  m.sample = VaryingSample::Center;
  m.update = VaryingUpdate::Retrieve;
  CHECK(!message_preload_for(m, 0x70).has_value());
  m.update = VaryingUpdate::Store;
  m.register_format = 2;   // auto
  CHECK(!message_preload_for(m, 0x70).has_value());
  m.register_format = 1;
  m.varying_index = 32;
  CHECK(!message_preload_for(m, 0x70).has_value());
  VaryingMessage t;
  t.texture = true;
  t.varying_index = 7;
  t.image_index = 1;
  t.register_format = 1;
  const Optional<MessagePreload> q = message_preload_for(t, 0x74);
  CHECK(q.has_value() && q.value().type == MessagePreloadType::VarTex && q.value().texture_index == 1 && q.value().zero_lod && !q.value().skip &&
        q.value().format == PreloadFormat::F16);
  t.sample = VaryingSample::Sample;
  t.sample_source_r61 = true;
  CHECK(!message_preload_for(t, 0x74).has_value());   // VAR_TEX has only .center
  t.sample = VaryingSample::Center;
  t.varying_index = 8;
  CHECK(!message_preload_for(t, 0x74).has_value());
}

int main() {
  test_preload_registers();
  test_message_preload();
  test_preload_bits();
  test_registers();
  test_uniforms();
  if (g_failed) {
    printf("MaliIsaAbiTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliIsaAbiTest: all passed\n");
  return 0;
}
