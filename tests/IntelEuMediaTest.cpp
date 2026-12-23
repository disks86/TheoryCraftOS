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

// Host test of the media block messages (docs/Hardware/Intel/ExecutionUnitIsa.Media.md section 1; part of checklist item G14):
//   - every example descriptor of the 1.1 table (vaapi, post-processing and VME kernels) rebuilt from the message fields, with the SFID;
//   - the field-access bits, the Gen5 sampler cache field mode, the pitch table of 1.3 and the response lengths the kernels use;
//   - every refusal, every function-control value through the parser per SFID, header code and SENDs.
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMedia.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Path = MediaReadPath;
using Field = MediaFieldAccess;

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};

// A message whose lengths give `mlen` / `rlen` (width 16: one register per two rows).
MediaBlockMessage msg(bool write, uint8_t bti, Path path, uint8_t registers, bool commit = false, Field field = Field::Surface) {
  MediaBlockMessage m;
  m.write = write;
  m.binding_table_index = bti;
  m.path = write ? Path::SamplerCache : path;
  m.width = 16;
  m.height = static_cast<uint8_t>(2 * registers);
  m.commit = commit;
  m.field = field;
  return m;
}

// The full descriptor as the kernels write it: on Gen4 and G45 with the SFID in bits 27:24.
uint32_t full(Generation g, const MediaBlockMessage& m) {
  const Optional<Descriptor> d = media_block_descriptor(g, m);
  const Optional<MediaBlockRoute> r = media_block_route(g, m);
  if (!d.has_value() || !r.has_value()) return 0xFFFFFFFFu;
  const uint32_t v = make_descriptor(g, d.value()).value();
  return g <= Generation::G45 ? v | uint32_t(r.value().sfid) << 24 : v;
}

void test_examples() {
  struct Row { Generation g; MediaBlockMessage m; uint32_t desc; uint8_t sfid; };
  // The examples of the 1.1 table without their response lengths where the table gives none (Gen4 to Gen5 reads quote rlen 0).
  MediaBlockMessage gen4_read_rc = msg(false, 0, Path::RenderCache, 1);
  MediaBlockMessage gen4_read_sc = msg(false, 0, Path::SamplerCache, 1);
  const Row rows[] = {
      {Generation::Gen4, msg(true, 0, Path::SamplerCache, 0), 0x05102000u, 5},
      {Generation::Gen4, msg(true, 0, Path::SamplerCache, 0, true), 0x0511A000u, 5},
      {Generation::Gen5, msg(true, 0, Path::SamplerCache, 0), 0x02082000u, 5},
      {Generation::Gen5, msg(true, 0, Path::SamplerCache, 0, true), 0x0218A000u, 5},
      {Generation::Gen5, msg(true, 7, Path::SamplerCache, 8), 0x12082007u, 5},
      {Generation::Gen6, msg(false, 4, Path::SamplerCache, 1), 0x02188004u, 4},
      {Generation::Gen6, msg(true, 8, Path::SamplerCache, 1), 0x04094008u, 5},
      {Generation::Gen7, msg(false, 4, Path::SamplerCache, 1), 0x02190004u, 4},
      {Generation::Gen7, msg(true, 0x1C, Path::SamplerCache, 1), 0x040A801Cu, 5},
      {Generation::Gen7, msg(true, 0x18, Path::SamplerCache, 8), 0x120A8018u, 5},
      {Generation::Gen7_5, msg(false, 4, Path::SamplerCache, 1), 0x02190004u, 4},
      {Generation::Gen8, msg(false, 4, Path::DataCache1, 2), 0x02290004u, 12},
      {Generation::Gen8, msg(true, 0x18, Path::SamplerCache, 8), 0x120A8018u, 12},
      {Generation::Gen9, msg(false, 4, Path::DataCache1, 1), 0x02190004u, 12},
      {Generation::Gen9, msg(false, 5, Path::DataCache1, 2), 0x02290005u, 12},
      {Generation::Gen9, msg(true, 0x18, Path::SamplerCache, 8), 0x120A8018u, 12},
  };
  for (const Row& r : rows) {
    MediaBlockMessage m = r.m;
    if (m.write && m.height == 0) m.height = 1;   // a header-only quote: the block's registers are in mlen
    const uint32_t v = full(r.g, m);
    // Writes quoted with mlen 1 carry no data (the vaapi Gen4/5 header-only descriptors): compare without the length fields.
    const bool header_only = r.m.write && r.m.height == 0;
    if (header_only) {
      const Descriptor d = media_block_descriptor(r.g, m).value();
      const Descriptor quoted = parse_descriptor(r.g, r.desc);
      CHECK(d.function_control == quoted.function_control && d.rlen == quoted.rlen && d.header_present == quoted.header_present);
    } else {
      CHECK(v == r.desc);
    }
    CHECK(media_block_route(r.g, m).value().sfid == r.sfid);
  }
  // Gen4 reads (render 0x04106000, sampler 0x0410A000) and their G45 meaning; Gen5 reads 0x02086000 and 0x0208A000; the Gen5 field reads
  // from the sampler cache field mode 0x0208E600 and 0x0208E700; Gen4 field reads keep cache 2 (0x0410A600, 0x0410A700).
  CHECK((full(Generation::Gen4, gen4_read_rc) & ~0x000F0000u) == 0x04106000u);
  CHECK((full(Generation::Gen4, gen4_read_sc) & ~0x000F0000u) == 0x0410A000u);
  CHECK((full(Generation::G45, gen4_read_rc) & ~0x000F0000u) == 0x04106000u);
  CHECK((full(Generation::Gen5, gen4_read_rc) & ~0x01F00000u) == 0x02086000u);
  CHECK((full(Generation::Gen5, gen4_read_sc) & ~0x01F00000u) == 0x0208A000u);
  CHECK((full(Generation::Gen5, msg(false, 0, Path::SamplerCacheFieldMode, 1, false, Field::TopField)) & ~0x01F00000u) == 0x0208E600u);
  CHECK((full(Generation::Gen5, msg(false, 0, Path::SamplerCacheFieldMode, 1, false, Field::BottomField)) & ~0x01F00000u) == 0x0208E700u);
  CHECK((full(Generation::Gen4, msg(false, 0, Path::SamplerCache, 1, false, Field::TopField)) & ~0x000F0000u) == 0x0410A600u);
  CHECK((full(Generation::Gen4, msg(false, 0, Path::SamplerCache, 1, false, Field::BottomField)) & ~0x000F0000u) == 0x0410A700u);
  // 1.4: the Gen4 control-data read, 16 by 16 from the sampler cache with response length 8.
  MediaBlockMessage cd = gen4_read_sc;
  cd.height = 16;
  CHECK(full(Generation::Gen4, cd) == (0x0410A000u | 8u << 16));
  CHECK(media_block_header_dw2(cd).value() == 0x000F000Fu);
}

void test_lengths() {
  const uint8_t pitches[][2] = {{1, 4}, {4, 4}, {5, 8}, {8, 8}, {9, 16}, {16, 16}, {17, 32}, {32, 32}, {33, 64}, {64, 64}};
  const uint8_t heights[] = {64, 64, 32, 32, 16, 16, 8, 8, 4, 4};
  for (uint32_t i = 0; i < 10; ++i) {
    CHECK(media_block_pitch(pitches[i][0]).value() == pitches[i][1]);
    CHECK(media_block_max_height(pitches[i][0]).value() == heights[i]);
  }
  CHECK(!media_block_pitch(0).has_value() && !media_block_pitch(65).has_value());
  // The vaapi response lengths: 32x1 -> 1, 4x16 -> 2, 4x8 -> 1, 16x16 -> 8, 13x8 -> 4, 13x13 -> 7, 10x5 -> 3, 8x13 -> 4, 32x8 -> 8, 20x1 -> 1.
  const uint8_t cases[][3] = {{32, 1, 1}, {4, 16, 2}, {4, 8, 1}, {16, 16, 8}, {13, 8, 4}, {13, 13, 7}, {10, 5, 3}, {8, 13, 4}, {32, 8, 8}, {20, 1, 1}};
  for (const auto& c : cases) CHECK(media_block_registers(c[0], c[1]).value() == c[2]);
  CHECK(!media_block_registers(16, 17).has_value() && !media_block_registers(64, 5).has_value() && !media_block_registers(4, 0).has_value());
  // Header DW2 examples of the G45 PRM: 16x16 0x000F000F, 32x1 0x0000001F, 4x16 0x000F0003, 4x8 0x00070003.
  MediaBlockMessage m;
  const uint8_t dims[][2] = {{16, 16}, {32, 1}, {4, 16}, {4, 8}};
  const uint32_t dw2[] = {0x000F000Fu, 0x0000001Fu, 0x000F0003u, 0x00070003u};
  for (uint32_t i = 0; i < 4; ++i) {
    m.width = dims[i][0];
    m.height = dims[i][1];
    CHECK(media_block_header_dw2(m).value() == dw2[i]);
  }
}

void test_refusals() {
  for (Generation g : kAll) {
    MediaBlockMessage r = msg(false, 1, g >= Generation::Gen9 ? Path::DataCache1 : Path::SamplerCache, 1);
    CHECK(media_block_route(g, r).has_value() == (g <= Generation::Gen12));
    MediaBlockMessage w = msg(true, 1, Path::SamplerCache, 1);
    CHECK(media_block_route(g, w).has_value() == (g <= Generation::Gen12));
    r.path = Path::RenderCache;
    CHECK(media_block_route(g, r).has_value() == (g <= Generation::Gen5));
    r.path = Path::DataCache1;
    CHECK(media_block_route(g, r).has_value() == (g >= Generation::Gen7_5 && g <= Generation::Gen12));
    r.path = Path::SamplerCache;
    CHECK(media_block_route(g, r).has_value() == (g <= Generation::Gen8));
    r.path = Path::SamplerCacheFieldMode;
    r.field = Field::TopField;
    CHECK(media_block_route(g, r).has_value() == (g == Generation::Gen5));
    r.field = Field::Frame;   // stride 0: not field mode
    CHECK(!media_block_route(g, r).has_value());
    w.commit = true;
    CHECK(media_block_route(g, w).has_value() == (g <= Generation::Gen5));
    // Widths: up to 32 on Gen4 to Gen5, multiples of 4 for their writes (and Gen4 reads).
    w.commit = false;
    w.width = 64;
    w.height = 4;
    CHECK(media_block_route(g, w).has_value() == (g >= Generation::Gen6 && g <= Generation::Gen12));
    w.width = 6;
    w.height = 2;
    CHECK(media_block_route(g, w).has_value() == (g >= Generation::Gen6 && g <= Generation::Gen12));
    MediaBlockMessage odd = msg(false, 1, g >= Generation::Gen9 ? Path::DataCache1 : Path::SamplerCache, 1);
    odd.width = 6;
    CHECK(media_block_route(g, odd).has_value() == (g >= Generation::G45 && g <= Generation::Gen12));
  }
  MediaBlockMessage w = msg(true, 1, Path::SamplerCache, 1);
  w.path = Path::RenderCache;   // writes name no path
  CHECK(!media_block_route(Generation::Gen5, w).has_value());
  MediaBlockMessage r = msg(false, 1, Path::SamplerCache, 1);
  r.commit = true;
  CHECK(!media_block_route(Generation::Gen5, r).has_value());
  r.commit = false;
  r.field = static_cast<Field>(4);
  CHECK(!media_block_route(Generation::Gen5, r).has_value());
}

void test_parser() {
  for (Generation g : kAll) {
    if (g > Generation::Gen12) {
      CHECK(!parse_media_block_descriptor(g, 12, 0x02190004u).has_value());
      continue;
    }
    uint32_t accepted = 0;
    const uint32_t bits = g <= Generation::G45 ? 16 : 19;
    for (uint8_t sfid : {uint8_t(4), uint8_t(5), uint8_t(12), uint8_t(10)}) {
      for (uint32_t hi = 0; hi < (1u << (bits - 8)); ++hi) {
        for (uint8_t mlen = 1; mlen <= 9; mlen = static_cast<uint8_t>(mlen + 4)) {
          for (uint8_t rlen = 0; rlen <= 2; ++rlen) {
            Descriptor d;
            d.mlen = mlen;
            d.rlen = rlen;
            d.header_present = g >= Generation::Gen5;
            d.function_control = (hi << 8) | 0x33u;
            const Optional<uint32_t> v = make_descriptor(g, d);
            if (!v.has_value()) continue;
            const Optional<MediaBlockMessage> p = parse_media_block_descriptor(g, sfid, v.value());
            if (!p.has_value()) continue;
            ++accepted;
            CHECK(p.value().binding_table_index == 0x33);
            CHECK(make_descriptor(g, media_block_descriptor(g, p.value()).value()).value() == v.value());
            CHECK(media_block_route(g, p.value()).value().sfid == sfid);
          }
        }
      }
    }
    CHECK(accepted >= 4);
  }
}

void test_code_and_sends() {
  for (Generation g : {Generation::Gen4, Generation::Gen5, Generation::Gen6, Generation::Gen7, Generation::Gen8, Generation::Gen9,
                       Generation::Gen12}) {
    const DeviceTraits d = default_device_traits(g);
    MediaBlockMessage m = msg(false, 3, g >= Generation::Gen9 ? Path::DataCache1 : Path::SamplerCache, 0);
    m.width = 13;
    m.height = 13;
    if (g == Generation::Gen4) m.width = 12;
    Operand header = grf(10, 0, Type::UD);
    if (g == Generation::Gen6) header.file = RegFile::Mrf;
    const Optional<InstructionSequence> s = media_block_header_code(d, m, header, immediate(Type::D, uint32_t(-4)), grf(20, 4, Type::UD));
    CHECK(s.has_value() && s.value().count == 4);
    if (s.has_value()) {
      const InstructionSequence& q = s.value();
      CHECK(q.items[0].src[0].nr == 0 && q.items[1].dst.subnr == 0 && q.items[1].src[0].imm == 0xFFFFFFFCu && q.items[2].dst.subnr == 4 &&
            q.items[2].src[0].nr == 20 && q.items[3].dst.subnr == 8 && q.items[3].src[0].imm == ((uint32_t(m.width) - 1) | 12u << 16));
    }
    MediaBlockMessage w = m;
    w.write = true;
    w.path = Path::SamplerCache;
    w.width = 12;
    CHECK(!media_block_header_code(d, w, header, immediate(Type::UD, 2), immediate(Type::UD, 0)).has_value());   // write X % 4
    CHECK(media_block_header_code(d, w, header, immediate(Type::UD, 8), immediate(Type::UD, 0)).has_value());
    MediaBlockSend send;
    send.message = m;
    send.payload = g == Generation::Gen6 ? header : grf(10, 0, Type::UD);
    send.base_mrf = g <= Generation::Gen5 ? 1 : 0;
    send.response = grf_dst(40, 0, Type::UD);
    const Optional<Instruction> inst = build_media_block_send(d, send);
    CHECK(inst.has_value());
    if (inst.has_value()) {
      Word128 word;
      CHECK(encode(d, inst.value(), word) == EncodeStatus::Ok);
      Instruction back;
      CHECK(decode(d, word, back) == DecodeStatus::Ok && back == inst.value());
      const Optional<MessageLengths> l = message_lengths(g, back);
      CHECK(l.has_value() && l.value().mlen == 1 && l.value().rlen == 7);
    }
    send.response = null_operand(Type::UW);
    CHECK(!build_media_block_send(d, send).has_value());
  }
}

}  // namespace

int main() {
  test_examples();
  test_lengths();
  test_refusals();
  test_parser();
  test_code_and_sends();
  if (g_failed) {
    printf("IntelEuMediaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuMediaTest: all passed\n");
  return 0;
}
