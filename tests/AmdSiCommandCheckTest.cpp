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

// Host test of the GFX6 user command-stream check (docs/Hardware/AMD/SouthernSeaIslands.md section 10.10). The register set is written
// here from the list of 10.10 with the offsets of the Registers companion; a reference checker written independently (one register at a
// time, no shortcuts) is compared with the unit's on every hand-made stream and on random streams with truncations and bit flips.
#include <stdio.h>
#include <string.h>
#include <random>
#include <set>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCommandCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPm4.hpp"

using namespace hardware::amd_si;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Words = std::vector<uint32_t>;

// 10.10 with the GFX6 offsets of the Registers companion.
const std::set<uint32_t> kListed = {
    0x802C /* GRBM_GFX_INDEX */,         0x84FC /* CP_STRMOUT_CNTL */,         0x88B0 /* VGT_VTX_VECT_EJECT_REG */,
    0x88C4 /* VGT_CACHE_INVALIDATION */, 0x88C8 /* VGT_ESGS_RING_SIZE */,      0x88CC /* VGT_GSVS_RING_SIZE */,
    0x88D4 /* VGT_GS_VERTEX_REUSE */,    0x8958 /* VGT_PRIMITIVE_TYPE */,      0x895C /* VGT_INDEX_TYPE */,
    0x8970 /* VGT_NUM_INDICES */,        0x8974 /* VGT_NUM_INSTANCES */,       0x8988 /* VGT_TF_RING_SIZE */,
    0x89B0 /* VGT_HS_OFFCHIP_PARAM */,   0x89B8 /* VGT_TF_MEMORY_BASE */,      0x8A14 /* PA_CL_ENHANCE */,
    0x8A60 /* PA_SU_LINE_STIPPLE_VALUE */, 0x8B10 /* PA_SC_LINE_STIPPLE_STATE */, 0x8BF0 /* PA_SC_ENHANCE */,
    0x8C08 /* SQC_CACHES */,             0x90E0 /* SPI_STATIC_THREAD_MGMT_1 */, 0x90E4 /* _2 */, 0x90E8 /* _3 */,
    0x90EC /* SPI_PS_MAX_WAVE_ID */,     0x9100 /* SPI_CONFIG_CNTL */,         0x913C /* SPI_CONFIG_CNTL_1 */,
    0x9508 /* TA_CNTL_AUX */,            0x950C /* TA_CS_BC_BASE_ADDR */,
};

bool model_register(uint64_t r) {
  if (r & 3) return false;
  if (r >= 0x28000) return true;
  if (r >= 0xB000 && r < 0xC000) return true;
  return kListed.count(static_cast<uint32_t>(r)) != 0;
}
bool model_registers(uint64_t first, uint64_t count) {
  for (uint64_t i = 0; i < count; ++i) {
    if (!model_register(first + 4 * i)) return false;
    if (first + 4 * i >= 0x28000) return true;   // everything above is allowed: no need to walk millions
  }
  return true;
}

// The lists of the reference checker, written from the opcode table of 10.1 and the radeon lists (status file).
const std::set<uint32_t> kModelCommon = {0x10, 0x11, 0x12, 0x15, 0x16, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x20, 0x22, 0x23, 0x28, 0x34,
                                         0x3C, 0x3D, 0x42, 0x43, 0x46, 0x47, 0x48, 0x69, 0x73, 0x76, 0x77, 0x85, 0x86, 0x8A, 0x7A,
                                         0x40, 0x37, 0x45, 0x3B, 0x41};
const std::set<uint32_t> kModelGraphicsOnly = {0x13, 0x24, 0x25, 0x26, 0x27, 0x2A, 0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x35, 0x36, 0x38, 0x3A, 0x68};
const std::set<uint32_t> kModelConstant = {0x10, 0x11, 0x89, 0x80, 0x81, 0x82, 0x83, 0x84, 0x87, 0x7F};
bool model_opcode(Gfx6IbKind kind, uint32_t op) {
  if (kind == Gfx6IbKind::Constant) return kModelConstant.count(op) != 0;
  if (kModelCommon.count(op)) return true;
  return kind == Gfx6IbKind::Graphics && kModelGraphicsOnly.count(op) != 0;
}

// The reference checker: true when the stream is accepted.
bool model_check(Gfx6IbKind kind, const Words& s) {
  if (s.empty()) return false;
  size_t k = 0;
  while (k < s.size()) {
    const uint32_t h = s[k];
    const uint32_t type = h >> 30;
    if (type == 2) {
      ++k;
      continue;
    }
    if (type != 3) return false;
    const uint32_t op = (h >> 8) & 0xFF;
    const size_t n = ((h >> 16) & 0x3FFF) + 1;
    if (!model_opcode(kind, op)) return false;
    if (k + 1 + n > s.size()) return false;
    const uint32_t* b = &s[k + 1];
    switch (op) {
      case 0x37:
        if (n < 3) return false;
        if (((b[0] >> 8) & 0xF) == 0 && !model_registers(uint64_t{b[1]} * 4, (b[0] & 0x10000) ? 1 : n - 3)) return false;
        break;
      case 0x40:
        if (n < 5) return false;
        if (((b[0] >> 8) & 0xF) == 0 && !model_register(uint64_t{b[3]} * 4)) return false;
        break;
      case 0x45:
        if (n < 8) return false;
        if (!(b[0] & 0x100) && !model_register(uint64_t{b[5]} * 4)) return false;
        break;
      case 0x3B:
        if (n < 5) return false;
        if (!(b[0] & 0x2) && !model_register(uint64_t{b[3]} * 4)) return false;
        break;
      case 0x41: {
        if (n < 5) return false;
        const uint32_t cmd = b[4], bytes = cmd & 0x1FFFFF;
        if ((cmd & (1u << 26)) && ((b[1] >> 29) & 3) == 0) {
          const uint64_t c = (cmd & (1u << 28)) ? 1 : bytes;
          if (!model_registers(uint64_t{b[0]} * 4, c) || !model_registers(b[0] & ~3u, c)) return false;
        }
        if ((cmd & (1u << 27)) && ((b[1] >> 20) & 3) == 0) {
          const uint64_t c = (cmd & (1u << 29)) ? 1 : bytes;
          if (!model_registers(uint64_t{b[2]} * 4, c) || !model_registers(b[2] & ~3u, c)) return false;
        }
        break;
      }
      case 0x68: {
        const uint64_t first = 0x8000 + uint64_t{b[0]} * 4;
        for (size_t i = 0; i + 1 < n; ++i) {
          if (first + 4 * i >= 0xB000) return false;
        }
        if (first >= 0xB000) return false;
        if (!model_registers(first, n - 1)) return false;
        break;
      }
      case 0x76: {
        const uint64_t first = 0xB000 + uint64_t{b[0]} * 4;
        if (first >= 0xC000 || first + 4 * (n - 1) > 0xC000) return false;
        break;
      }
      case 0x77:
        if (0xB000 + uint64_t{b[0]} * 4 >= 0xC000) return false;
        break;
      default: break;
    }
    k += 1 + n;
  }
  return true;
}

uint32_t hdr(uint32_t op, uint32_t body) { return 0xC0000000u | (body - 1) << 16 | op << 8; }

CommandCheckResult run(Gfx6IbKind kind, const Words& s) {
  return check_gfx6_user_commands(kind, ArrayView<const uint32_t>(s.data(), s.size()));
}
// The unit and the reference agree, and the unit's answer is `accepted`.
void expect(Gfx6IbKind kind, const Words& s, bool accepted, CommandCheck why = CommandCheck::Ok, int line = 0) {
  const CommandCheckResult r = run(kind, s);
  if (r.ok() != accepted || model_check(kind, s) != accepted || (!accepted && why != CommandCheck::Ok && r.status != why)) {
    printf("FAILED line %d: got %s (word %u, op 0x%x, reg 0x%llx), model %d, expected %d\n", line, command_check_name(r.status), r.word,
           r.opcode, (unsigned long long)r.register_offset, model_check(kind, s), accepted);
    ++g_failed;
  }
}
#define EXPECT_OK(kind, s) expect(kind, s, true, CommandCheck::Ok, __LINE__)
#define EXPECT_REFUSED(kind, s, why) expect(kind, s, false, why, __LINE__)

void test_registers() {
  for (const uint32_t r : kListed) {
    CHECK(gfx6_user_register_allowed(r));
    CHECK(!gfx6_user_register_allowed(r + 2));
  }
  uint32_t allowed_config = 0;
  for (uint32_t r = 0; r < 0x30000; r += 4) {
    CHECK_EQ(gfx6_user_register_allowed(r), model_register(r));
    allowed_config += (r >= 0x8000 && r < 0xB000 && gfx6_user_register_allowed(r));
  }
  CHECK_EQ(allowed_config, kListed.size());
  CHECK(!gfx6_user_register_allowed(0xC100));   // CP_RB0_BASE
  CHECK(!gfx6_user_register_allowed(0x5480));   // HDP_MEM_COHERENCY_FLUSH_CNTL
  CHECK(!gfx6_user_register_allowed(0x85E8));   // CP_COHER_CNTL2: kernel only
  CHECK(gfx6_user_register_allowed(0xB000) && gfx6_user_register_allowed(0xBFFC) && !gfx6_user_register_allowed(0xC000));
  CHECK(gfx6_user_register_allowed(0x28000) && gfx6_user_register_allowed(0x3FFFC) && gfx6_user_register_allowed(uint64_t{1} << 33));
  CHECK(!gfx6_user_register_allowed(0x27FFC));
  uint64_t refused = 0;
  CHECK(gfx6_user_registers_allowed(0x90E0, 4, &refused));            // SPI_STATIC_THREAD_MGMT_1..3, SPI_PS_MAX_WAVE_ID
  CHECK(!gfx6_user_registers_allowed(0x90E0, 5, &refused));
  CHECK_EQ(refused, 0x90F0);
  CHECK(!gfx6_user_registers_allowed(0xBFF8, 0x10000000, &refused));   // the walk goes on past the shader range: 0xC000 is refused
  CHECK_EQ(refused, 0xC000);
  CHECK(!gfx6_user_registers_allowed(0xBFF8, 3, &refused));
  CHECK_EQ(refused, 0xC000);
  CHECK(gfx6_user_registers_allowed(0xB000, 0x400, &refused));
  CHECK(!gfx6_user_registers_allowed(0xB000, 0x401, &refused));
  CHECK(gfx6_user_registers_allowed(0x27FFC, 0, &refused));
  CHECK(!gfx6_user_registers_allowed(0x27FFC, 1, &refused));
  CHECK(gfx6_user_registers_allowed(0x28000, 0xFFFFFFFFull, &refused));
  CHECK(!gfx6_user_registers_allowed(0x28002, 1, &refused));
  CHECK_EQ(refused, 0x28002);
}

void test_opcodes() {
  for (uint32_t op = 0; op < 256; ++op) {
    for (Gfx6IbKind kind : {Gfx6IbKind::Constant, Gfx6IbKind::Graphics, Gfx6IbKind::Compute}) {
      CHECK_EQ(gfx6_user_opcode_allowed(kind, static_cast<uint8_t>(op)), model_opcode(kind, op));
    }
  }
  // Kernel-only packets are refused everywhere.
  for (uint32_t op : {0x32u, 0x3Fu, 0x31u, 0x33u, 0x44u, 0x39u, 0x4Au, 0x8Bu, 0x21u, 0x57u, 0x5Fu, 0x60u, 0x61u}) {
    CHECK(!gfx6_user_opcode_allowed(Gfx6IbKind::Graphics, static_cast<uint8_t>(op)));
    CHECK(!gfx6_user_opcode_allowed(Gfx6IbKind::Compute, static_cast<uint8_t>(op)));
  }
  // Draws only on the graphics ring; CE packets only in a CE IB.
  CHECK(gfx6_user_opcode_allowed(Gfx6IbKind::Graphics, 0x27) && !gfx6_user_opcode_allowed(Gfx6IbKind::Compute, 0x27));
  CHECK(!gfx6_user_opcode_allowed(Gfx6IbKind::Compute, 0x68));
  CHECK(gfx6_user_opcode_allowed(Gfx6IbKind::Constant, 0x84) && !gfx6_user_opcode_allowed(Gfx6IbKind::Graphics, 0x84));
  CHECK(!gfx6_user_opcode_allowed(Gfx6IbKind::Constant, 0x27));
}

// A stream as Mesa would write it, through the unit's own encoder (which pads with type-2 words on GFX6).
void test_mesa_like_stream() {
  std::vector<uint32_t> buffer(512);
  AmdSiPm4Writer w(Generation::Gfx6, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  const uint32_t ctx[3] = {1, 2, 3};
  w.set_registers(RegisterRange::Context, 0x28200, ArrayView<const uint32_t>(ctx, 3));
  w.set_register(RegisterRange::Sh, 0xB020, 0x1000);
  w.set_register(RegisterRange::Config, 0x8958, 4);   // VGT_PRIMITIVE_TYPE
  const uint32_t spi[3] = {0xFFFF, 0xFFFF, 0xFFFF};
  w.set_registers(RegisterRange::Config, 0x90E0, ArrayView<const uint32_t>(spi, 3));
  const uint32_t index_type[1] = {1};
  w.type3(0x2A, ArrayView<const uint32_t>(index_type, 1));
  const uint32_t draw[2] = {3, 2};
  w.type3(0x2D, ArrayView<const uint32_t>(draw, 2));
  w.event_write(kEventVsPartialFlush, 4);
  const uint32_t mem[2] = {7, 8};
  w.write_data(WriteDestination::Memory, Pm4Engine::Me, 0x100000, ArrayView<const uint32_t>(mem, 2));
  w.cp_dma_copy(0x200000, 0x300000, 4096);
  w.pad(8);
  CHECK(w.ok());
  const Words s(w.written().begin(), w.written().end());
  EXPECT_OK(Gfx6IbKind::Graphics, s);
  // The draw makes it a graphics-only stream.
  EXPECT_REFUSED(Gfx6IbKind::Compute, s, CommandCheck::OpcodeRefused);
  EXPECT_REFUSED(Gfx6IbKind::Constant, s, CommandCheck::OpcodeRefused);

  // Packets the encoder makes for the kernel are refused.
  w.reset();
  w.type0(0x8958, ArrayView<const uint32_t>(index_type, 1));
  EXPECT_REFUSED(Gfx6IbKind::Graphics, Words(w.written().begin(), w.written().end()), CommandCheck::Type0);
  w.reset();
  w.indirect_buffer(IbEngine::Draw, 0x1000, 8, 1);
  EXPECT_REFUSED(Gfx6IbKind::Graphics, Words(w.written().begin(), w.written().end()), CommandCheck::OpcodeRefused);
  w.reset();
  w.write_register(Pm4Engine::Me, 0x85E8, 0);   // CP_COHER_CNTL2 through WRITE_DATA
  EXPECT_REFUSED(Gfx6IbKind::Graphics, Words(w.written().begin(), w.written().end()), CommandCheck::RegisterRefused);
  w.reset();
  w.hdp_flush(RingKind::Graphics);
  EXPECT_REFUSED(Gfx6IbKind::Compute, Words(w.written().begin(), w.written().end()), CommandCheck::RegisterRefused);
  w.reset();
  w.set_register(RegisterRange::Config, 0x85E8, 1);
  EXPECT_REFUSED(Gfx6IbKind::Graphics, Words(w.written().begin(), w.written().end()), CommandCheck::RegisterRefused);
}

void test_packets() {
  const auto G = Gfx6IbKind::Graphics;
  const auto C = Gfx6IbKind::Compute;
  EXPECT_REFUSED(G, Words{}, CommandCheck::Empty);
  EXPECT_OK(G, (Words{0x80000000u, 0x80000000u}));
  EXPECT_REFUSED(G, (Words{0x40000000u}), CommandCheck::Type1);
  EXPECT_REFUSED(G, (Words{0x00000000u, 0}), CommandCheck::Type0);
  EXPECT_REFUSED(G, (Words{hdr(0x10, 3), 0, 0}), CommandCheck::Truncated);
  EXPECT_OK(G, (Words{hdr(0x10, 3), 0, 0, 0}));
  // The refusal names the packet.
  {
    const CommandCheckResult r = run(G, Words{0x80000000u, hdr(0x10, 1), 0, hdr(0x44, 1), 0});
    CHECK(r.status == CommandCheck::OpcodeRefused);
    CHECK_EQ(r.word, 3);
    CHECK_EQ(r.opcode, 0x44);
  }

  // WRITE_DATA: register destination checked, memory not; one-address form checks only the first.
  EXPECT_OK(G, (Words{hdr(0x37, 4), 0 << 8, 0x8958 / 4, 0, 1}));
  EXPECT_REFUSED(G, (Words{hdr(0x37, 4), 0 << 8, 0xC100 / 4, 0, 1}), CommandCheck::RegisterRefused);
  EXPECT_OK(G, (Words{hdr(0x37, 4), 1 << 8, 0xC100 / 4, 0, 1}));
  EXPECT_OK(G, (Words{hdr(0x37, 4), 5 << 8, 0xC100 / 4, 0, 1}));
  EXPECT_OK(G, (Words{hdr(0x37, 7), 0, 0x90E0 / 4, 0, 1, 2, 3, 4}));
  EXPECT_REFUSED(G, (Words{hdr(0x37, 8), 0, 0x90E0 / 4, 0, 1, 2, 3, 4, 5}), CommandCheck::RegisterRefused);
  EXPECT_OK(G, (Words{hdr(0x37, 8), 1u << 16, 0x90E0 / 4, 0, 1, 2, 3, 4, 5}));
  EXPECT_REFUSED(G, (Words{hdr(0x37, 2), 0, 0x8958 / 4}), CommandCheck::BadLength);
  {
    const CommandCheckResult r = run(C, Words{hdr(0x37, 6), 0, 0x90E8 / 4, 0, 1, 2, 3});
    CHECK(r.status == CommandCheck::RegisterRefused);
    CHECK_EQ(r.register_offset, 0x90F0);
  }
  // COPY_DATA: destination select 0 is a register.
  EXPECT_OK(G, (Words{hdr(0x40, 5), 0x0, 0, 0, 0x28000 / 4, 0}));
  EXPECT_REFUSED(G, (Words{hdr(0x40, 5), 0x0, 0, 0, 0xC100 / 4, 0}), CommandCheck::RegisterRefused);
  EXPECT_OK(G, (Words{hdr(0x40, 5), 0x500, 0, 0, 0xC100 / 4, 0}));
  EXPECT_REFUSED(G, (Words{hdr(0x40, 4), 0x0, 0, 0, 0x28000 / 4}), CommandCheck::BadLength);
  // COND_WRITE: write space bit 8 clear is a register.
  EXPECT_OK(C, (Words{hdr(0x45, 8), 0x100, 0, 0, 0, 0, 0xC100 / 4, 0, 1}));
  EXPECT_REFUSED(C, (Words{hdr(0x45, 8), 0x000, 0, 0, 0, 0, 0xC100 / 4, 0, 1}), CommandCheck::RegisterRefused);
  EXPECT_OK(C, (Words{hdr(0x45, 8), 0x000, 0, 0, 0, 0, 0xB000 / 4, 0, 1}));
  EXPECT_REFUSED(C, (Words{hdr(0x45, 7), 0x100, 0, 0, 0, 0, 0, 0}), CommandCheck::BadLength);
  // COPY_DW: destination bit 1 clear is a register.
  EXPECT_OK(G, (Words{hdr(0x3B, 5), 0x3, 0, 0, 0xC100 / 4, 0}));
  EXPECT_REFUSED(G, (Words{hdr(0x3B, 5), 0x1, 0, 0, 0xC100 / 4, 0}), CommandCheck::RegisterRefused);
  EXPECT_OK(G, (Words{hdr(0x3B, 5), 0x1, 0, 0, 0x8C08 / 4, 0}));
  // CP_DMA: memory to memory is not looked at; register operands are, in both readings of the address.
  EXPECT_OK(G, (Words{hdr(0x41, 5), 0x1000, 0, 0x2000, 0, 0x100}));
  EXPECT_REFUSED(G, (Words{hdr(0x41, 5), 0x1000, 0, 0xC100, 0, (1u << 27) | 4}), CommandCheck::RegisterRefused);
  EXPECT_REFUSED(G, (Words{hdr(0x41, 5), 0x1000, 0, 0xC100 / 4, 0, (1u << 27) | 4}), CommandCheck::RegisterRefused);
  EXPECT_OK(G, (Words{hdr(0x41, 5), 0x1000, 0, 0x28000, 0, (1u << 27) | 0x10}));
  EXPECT_OK(G, (Words{hdr(0x41, 5), 0x1000, 1u << 20, 0xC100, 0, (1u << 27) | 4}));   // destination GDS: not a register
  EXPECT_REFUSED(G, (Words{hdr(0x41, 5), 0xC100, 0, 0x2000, 0, (1u << 26) | (1u << 28) | 4}), CommandCheck::RegisterRefused);
  EXPECT_OK(G, (Words{hdr(0x41, 5), 0xC100, 2u << 29, 0x2000, 0, (1u << 26) | 4}));   // source "data": no register read
  EXPECT_REFUSED(G, (Words{hdr(0x41, 4), 0, 0, 0, 0}), CommandCheck::BadLength);
  // SET_CONFIG_REG: inside the config range and on the list.
  EXPECT_OK(G, (Words{hdr(0x68, 2), (0x950C - 0x8000) / 4, 0}));
  EXPECT_REFUSED(G, (Words{hdr(0x68, 3), (0x950C - 0x8000) / 4, 0, 0}), CommandCheck::RegisterRefused);
  EXPECT_REFUSED(G, (Words{hdr(0x68, 2), (0xB000 - 0x8000) / 4, 0}), CommandCheck::RangeRefused);
  EXPECT_REFUSED(G, (Words{hdr(0x68, 2), 0xFFFFFFFFu, 0}), CommandCheck::RangeRefused);
  EXPECT_REFUSED(G, (Words{hdr(0x68, 3), (0xAFFC - 0x8000) / 4, 0, 0}), CommandCheck::RangeRefused);
  EXPECT_OK(G, (Words{hdr(0x68, 1), (0x8958 - 0x8000) / 4}));
  // SET_SH_REG must stay in the shader range; SET_CONTEXT_REG cannot leave its own.
  EXPECT_OK(G, (Words{hdr(0x76, 3), (0xBFF8 - 0xB000) / 4, 0, 0}));
  EXPECT_REFUSED(G, (Words{hdr(0x76, 4), (0xBFF8 - 0xB000) / 4, 0, 0, 0}), CommandCheck::RangeRefused);
  EXPECT_REFUSED(G, (Words{hdr(0x76, 2), 0x400, 0}), CommandCheck::RangeRefused);
  EXPECT_REFUSED(G, (Words{hdr(0x76, 2), 0xFFFFFFFFu, 0}), CommandCheck::RangeRefused);
  EXPECT_OK(G, (Words{hdr(0x69, 2), 0xFFFFFFFFu, 0}));
  EXPECT_REFUSED(G, (Words{hdr(0x77, 3), 0x400, 0, 0}), CommandCheck::RangeRefused);
  // A constant-engine IB.
  EXPECT_OK(Gfx6IbKind::Constant, (Words{hdr(0x81, 3), 0, 1, 2, hdr(0x84, 1), 1}));
  EXPECT_REFUSED(Gfx6IbKind::Constant, (Words{hdr(0x81, 3), 0, 1, 2, hdr(0x37, 4), 0, 0x8958 / 4, 0, 1}), CommandCheck::OpcodeRefused);
}

// Random streams of valid and invalid packets, then truncated and with flipped bits: never a crash, always the reference's answer.
void test_random() {
  std::mt19937 rng(20261228);
  const uint32_t opcodes[] = {0x10, 0x37, 0x40, 0x45, 0x3B, 0x41, 0x68, 0x76, 0x69, 0x77, 0x2D, 0x27, 0x46, 0x47, 0x84, 0x81, 0x44, 0x32};
  const uint32_t interesting[] = {0x8958 / 4, 0x90E0 / 4, 0xC100 / 4, 0x28000 / 4, 0xB000 / 4, 0x950C / 4, 0x558, 0x3FF, 0x400, 0};
  uint32_t accepted = 0, refused = 0;
  for (int round = 0; round < 4000; ++round) {
    Words s;
    const int packets = 1 + static_cast<int>(rng() % 6);
    for (int p = 0; p < packets; ++p) {
      if (rng() % 8 == 0) {
        s.push_back(0x80000000u);
        continue;
      }
      const uint32_t op = opcodes[rng() % (sizeof(opcodes) / sizeof(opcodes[0]))];
      const uint32_t body = 1 + rng() % 9;
      s.push_back(hdr(op, body));
      for (uint32_t i = 0; i < body; ++i) {
        const uint32_t pick = rng() % 4;
        s.push_back(pick == 0 ? interesting[rng() % (sizeof(interesting) / sizeof(interesting[0]))]
                              : pick == 1 ? (rng() & 0x3F00030Fu) : pick == 2 ? rng() % 64 : rng());
      }
    }
    for (Gfx6IbKind kind : {Gfx6IbKind::Constant, Gfx6IbKind::Graphics, Gfx6IbKind::Compute}) {
      const bool unit = run(kind, s).ok();
      if (unit != model_check(kind, s)) {
        printf("FAILED random round %d kind %d: unit %d model %d\n", round, static_cast<int>(kind), unit, !unit);
        ++g_failed;
      }
      (unit ? accepted : refused)++;
      // Truncations.
      for (size_t cut = 0; cut < s.size(); ++cut) {
        const Words t(s.begin(), s.begin() + static_cast<long>(cut));
        if (run(kind, t).ok() != model_check(kind, t)) {
          printf("FAILED random round %d truncated at %zu\n", round, cut);
          ++g_failed;
        }
      }
      // Bit flips.
      for (int f = 0; f < 8; ++f) {
        Words t = s;
        t[rng() % t.size()] ^= 1u << (rng() % 32);
        if (run(kind, t).ok() != model_check(kind, t)) {
          printf("FAILED random round %d flip\n", round);
          ++g_failed;
        }
      }
    }
  }
  CHECK(accepted > 100);
  CHECK(refused > 100);
}

}  // namespace

int main() {
  test_registers();
  test_opcodes();
  test_mesa_like_stream();
  test_packets();
  test_random();
  if (g_failed) {
    printf("AmdSiCommandCheckTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdSiCommandCheckTest: passed\n");
  return 0;
}
