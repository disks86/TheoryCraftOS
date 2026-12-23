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

// R600/R700 3D engine defaults (R600R700/AmdR600Engine) against register models: the backend map algorithm (ratios, remainders,
// disabled and forced backends), the tiling word for both RAMCFG layouts with its four (R7xx: five, RV730: eight) copies, the pipe
// and backend counts and the "every backend disabled" rule, and the values of 7.5 and 7.6 for R600, RV610, RV670, RV770, RV710,
// RV730 and RV740 computed by hand from the document.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBar2 = 0x10000;
using V = std::vector<uint64_t>;

// The value written through MM_INDEX/MM_DATA to a register at 0x10000 or above (the context registers): the data written right
// after the index.
std::vector<uint64_t> indirect_writes(const RegisterModel& bar, uint32_t reg) {
  std::vector<uint64_t> out;
  const std::vector<RegisterModel::Write> writes = bar.writes();
  for (size_t i = 0; i + 1 < writes.size(); ++i) {
    if (writes[i].offset == 0 && writes[i].value == reg && writes[i + 1].offset == 4) out.push_back(writes[i + 1].value);
  }
  return out;
}

void test_backend_map() {
  CHECK(backend_map(8, 4, 0) == 0xFA50);              // 3,3,2,2,1,1,0,0
  CHECK(backend_map(4, 4, 0) == 0xE4);                // 3,2,1,0
  CHECK(backend_map(4, 4, 0x2) == 0xF8);              // three enabled: 3 twice (remainder), 2, 0
  CHECK(backend_map(1, 1, 0) == 0);
  CHECK(backend_map(2, 1, 0) == 0);                   // 0,0
  CHECK(backend_map(4, 2, 0) == 0x50);                // 1,1,0,0
  CHECK(backend_map(2, 2, 0x1) == 0x5);               // only backend 1: 1,1
  CHECK(backend_map(8, 4, 0xF0) == 0xFA50);           // bits above the chip's backends change nothing
  CHECK(backend_map(0, 4, 0) == 0);
}

void test_r600() {
  FakeDriverTime time;
  RegisterModel bar("bar2", kBar2);
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::R600, 0x9400), time);
  // RAMCFG: NOOFBANK 1 (8 banks), NOOFROWS 4 (clamped to 3), BURSTLENGTH 1.
  bar.poke(r6::kRamcfg, (1u << 0) | (4u << 2) | (1u << 8));
  bar.poke(r6::kSxDebug_1, 0x100);
  bar.poke(r6::kArbPop, 0x1);
  bar.poke(r6::kHdpHostPathCntl, 0x1234);
  bar.poke(r6::kSqConfig, 0xFF000000u);
  const AmdR600EngineConfig c = program_engine_defaults(mmio);
  const uint32_t tiling = (3u << 1) | (1u << 4) | (1u << 6) | (3u << 8) | (1u << 11) | (3u << 14) | (0xFA50u << 16);
  CHECK(c.tiling_config == tiling && c.tile_pipes == 8 && c.banks == 8 && c.row_tiling == 3 && c.backend_map == 0xFA50);
  CHECK(c.group_bytes == 256 && c.enabled_backends == 4 && c.active_simds == 4 && c.active_quad_pipes == 4 && c.dealloc_pipes == 8);
  CHECK(bar.writes_to(r6::kGbTilingConfig) == V({tiling}));
  CHECK(bar.writes_to(r6::kDcpTilingConfig) == V({tiling & 0xFFFF}) && bar.writes_to(r6::kHdpTilingConfig) == V({tiling & 0xFFFF}));
  CHECK(bar.writes_to(r6::kDmaTilingConfig) == V({tiling & 0xFFFF}));
  CHECK(bar.writes_to(r6::kGrbmCntl) == V({0xFF}));
  CHECK(bar.writes_to(kHdpSurfaceFirst) == V({0}));
  CHECK(indirect_writes(bar, r6::kVgtOutDeallocCntl) == V({32}) && indirect_writes(bar, r6::kVgtVertexReuseBlockCntl) == V({30}));
  CHECK(bar.peek(r6::kCpQueueThresholds) == (0x16u | (0x2Bu << 8)) && bar.peek(r6::kCpMeqThresholds) == ((0x40u << 16) | (0x40u << 24)));
  CHECK(bar.peek(r6::kTaCntlAux) == ((1u << 1) | (1u << 24) | (1u << 25) | (1u << 26)));
  CHECK(bar.writes_to(r6::kArbGdecRdCntl).empty());
  CHECK(bar.peek(r6::kSxDebug_1) == (0x100u | 1u));   // R600: no ENABLE_NEW_SMX_ADDRESS
  CHECK(bar.peek(r6::kDbDebug) == (1u << 31));
  CHECK(bar.peek(r6::kDbWatermarks) == (4u | (16u << 5) | (4u << 15) | (16u << 20)));
  CHECK(bar.writes_to(r6::kPaScMultiChipCntl) == V({0}) && bar.writes_to(r6::kVgtNumInstances) == V({0}));
  CHECK(bar.peek(r6::kSqConfig) == (0x4u | 0x1u | (1u << 26) | (2u << 28) | (3u << 30)));
  CHECK(bar.peek(r6::kSqGprResourceMgmt_1) == (124u | (124u << 16) | (4u << 28)));
  CHECK(bar.peek(r6::kSqGprResourceMgmt_2) == 0);
  CHECK(bar.peek(r6::kSqThreadResourceMgmt) == (136u | (48u << 8) | (4u << 16) | (4u << 24)));
  CHECK(bar.peek(r6::kSqStackResourceMgmt_1) == (128u | (128u << 16)) && bar.peek(r6::kSqStackResourceMgmt_2) == 0);
  CHECK(bar.peek(r6::kVgtCacheInvalidation) == 2);
  CHECK(bar.peek(r6::kPaScAaSampleLocs_2s) == 0xC44C && bar.peek(r6::kPaScAaSampleLocs_4s) == 0xA66A22EEu);
  CHECK(bar.peek(r6::kPaScAaSampleLocs_8sWd0) == 0xEA61C4BEu && bar.peek(r6::kPaScAaSampleLocs_8sWd1) == 0x874B0016u);
  CHECK(bar.peek(r6::kVgtGsPerEs) == 64 && bar.peek(r6::kVgtEsPerGs) == 128 && bar.peek(r6::kVgtGsPerVs) == 2 && bar.peek(r6::kVgtGsVertexReuse) == 16);
  CHECK(indirect_writes(bar, r6::kVgtStrmoutEn) == V({0}) && indirect_writes(bar, r6::kSxMisc) == V({0}));
  for (uint32_t i = 0; i < 8; ++i) CHECK(indirect_writes(bar, r6::kCbColor0Base + 4 * i) == V({0}));
  CHECK(indirect_writes(bar, r6::kSpiPsInControl_0) == V({2}));
  CHECK(bar.peek(r6::kTcCntl) == (1u << 9));
  CHECK(bar.writes_to(r6::kHdpHostPathCntl) == V({0x1234}));
  CHECK(bar.peek(r6::kArbPop) == (0x1u | (1u << 30)));
  CHECK(bar.peek(r6::kPaClEnhance) == (1u | (3u << 1)) && bar.peek(r6::kPaScEnhance) == 4095 && bar.writes_to(r6::kVcEnhance) == V({0}));
  CHECK(bar.writes_to(r6::kSqMsFifoSizes) .size() == 1);   // R600: only DONE_FIFO_HIWATER changed
  CHECK(r6::kSqMsFifoSizes_DoneFifoHiwater.take(static_cast<uint32_t>(bar.peek(r6::kSqMsFifoSizes))) == 4);
}

void test_small_r6() {
  FakeDriverTime time;
  RegisterModel bar("bar2", kBar2);
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV610, 0x94C1), time);
  bar.poke(r6::kSqConfig, 0x1);   // VC_ENABLE set by reset: cleared on chips without a vertex cache
  bar.poke(r6::kSqMsFifoSizes, 0xFFFFFFFFu);
  // Two of the eight quad-pipe bits and one SIMD inactive.
  bar.poke(r6::kCcGcShaderPipeConfig, (0x3u << 8) | (0x1u << 16));
  const AmdR600EngineConfig c = program_engine_defaults(mmio);
  CHECK(c.tile_pipes == 1 && c.backend_map == 0 && c.dealloc_pipes == 6 && c.active_simds == 1 && c.active_quad_pipes == 0);
  CHECK(c.banks == 4 && c.row_tiling == 0);
  CHECK(indirect_writes(bar, r6::kVgtOutDeallocCntl) == V({24}) && indirect_writes(bar, r6::kVgtVertexReuseBlockCntl) == V({22}));
  CHECK(bar.peek(r6::kSqConfig) == (0x4u | (1u << 26) | (2u << 28) | (3u << 30)));
  CHECK(bar.peek(r6::kSqMsFifoSizes) == (0xAu | (0xAu << 8) | (0xE0u << 16) | (0x8u << 24)));
  CHECK(bar.peek(r6::kSqGprResourceMgmt_1) == (44u | (44u << 16) | (2u << 28)) && bar.peek(r6::kSqGprResourceMgmt_2) == (17u | (17u << 16)));
  CHECK(bar.peek(r6::kSqThreadResourceMgmt) == (79u | (78u << 8) | (4u << 16) | (31u << 24)));
  CHECK(bar.peek(r6::kSqStackResourceMgmt_1) == (40u | (40u << 16)) && bar.peek(r6::kSqStackResourceMgmt_2) == (32u | (16u << 16)));
  CHECK(bar.peek(r6::kVgtCacheInvalidation) == 1);
  CHECK(bar.peek(r6::kVgtGsPerEs) == 48);
  CHECK(bar.peek(r6::kTcCntl) == (8u << 5));
  CHECK(bar.peek(r6::kDbDebug) == (1u << 31));
  CHECK(bar.peek(r6::kSxDebug_1) == (1u | (1u << 16)));

  RegisterModel bar670("bar2", kBar2);
  AmdR600Mmio rv670(bar670, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
  bar670.poke(r6::kSqMsFifoSizes, 0x12345678);
  // Backends 1 and 3 disabled of four.
  bar670.poke(r6::kCcRbBackendDisable, 0xAu << 16);
  const AmdR600EngineConfig c670 = program_engine_defaults(rv670);
  CHECK(c670.tile_pipes == 4 && c670.enabled_backends == 2 && c670.backend_map == backend_map(4, 4, 0xA) && c670.backend_map == 0xA0);
  CHECK(bar670.writes_to(r6::kArbGdecRdCntl) == V({0x21}));
  CHECK(bar670.peek(r6::kDbDebug) == 0 && bar670.peek(r6::kTcCntl) == 0);
  CHECK(bar670.writes_to(r6::kSqMsFifoSizes).empty() && bar670.peek(r6::kSqMsFifoSizes) == 0x12345678);
  CHECK(bar670.peek(r6::kSqStackResourceMgmt_1) == (64u | (64u << 16)) && bar670.peek(r6::kSqStackResourceMgmt_2) == (64u | (64u << 16)));
  CHECK(bar670.peek(r6::kVgtGsPerEs) == 192);
  // Every backend of the chip marked disabled: treated as none.
  RegisterModel bar_all("bar2", kBar2);
  AmdR600Mmio all(bar_all, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
  bar_all.poke(r6::kCcRbBackendDisable, 0xFu << 16);
  const AmdR600EngineConfig c_all = program_engine_defaults(all);
  CHECK(c_all.disabled_backends == 0 && c_all.enabled_backends == 4 && c_all.backend_map == 0xE4);
}

void test_r7xx() {
  FakeDriverTime time;
  {  // RV770: BANK_TILING forced to 1; SMX_EVENT_CTL written, SMX_SAR_CTL0 and DB_DEBUG4 not.
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV770, 0x9440), time);
    bar.poke(r7::kMcArbRamcfg, (0u << 0) | (2u << 3) | (1u << 9));   // NOOFBANK 0, NOOFROWS 2, BURSTLENGTH 1
    bar.poke(r7::kSmxDcCtl0, 0xFFFFFFFFu);
    bar.poke(r7::kDbDebug3, 0xFFFFFFFFu);
    bar.poke(r7::kTaCntlAux, 0x80000000u);
    const AmdR600EngineConfig c = program_engine_defaults(mmio);
    const uint32_t tiling = (3u << 1) | (1u << 4) | (1u << 6) | (2u << 8) | (1u << 11) | (2u << 14) | (0xFA50u << 16);
    CHECK(c.tiling_config == tiling && c.banks == 8);
    CHECK(bar.writes_to(r7::kDmaTilingConfig) == V({tiling & 0xFFFF}) && bar.writes_to(r7::kDmaTilingConfig2) == V({tiling & 0xFFFF}));
    CHECK(bar.writes_to(r7::kUvdUdecTilingConfig).empty());
    CHECK(bar.writes_to(r6::kDmaTilingConfig).empty());   // the R6xx offset 0x3EC4 is not used on R7xx
    CHECK(bar.peek(r7::kSpiConfigCntl) == 0);
    for (uint32_t reg : {r7::kCgtsSysTccDisable, r7::kCgtsTccDisable, r7::kCgtsUserSysTccDisable, r7::kCgtsUserTccDisable}) {
      CHECK(bar.writes_to(reg) == V({0}));
    }
    CHECK(bar.peek(r7::kCpMeqThresholds) == 0x30);
    CHECK(bar.peek(r7::kTaCntlAux) == (0x80000000u | 0x2u));
    CHECK(bar.peek(r7::kSxDebug_1) == (1u << 16) && bar.writes_to(r6::kSxDebug_1).empty());
    CHECK(bar.peek(r7::kSmxDcCtl0) == ((0xFFFFFFFFu & ~(0x1FFu << 1)) | ((7u * 64 - 1) << 1)));
    CHECK(bar.peek(r7::kSmxEventCtl) == (4u | (4u << 3) | (3u << 6) | (1u << 8)));
    CHECK(bar.writes_to(r7::kSmxSarCtl0).empty() && bar.writes_to(r7::kDbDebug4).empty());
    CHECK(bar.peek(r7::kDbDebug3) == ((0xFFFFFFFFu & ~(0x1Fu << 11)) | (0x1Fu << 11)));
    CHECK(bar.peek(r7::kSxExportBufferSizes) == (31u | (3u << 8) | (27u << 16)));
    CHECK(bar.peek(r7::kPaScFifoSize) == (0xF9u | (0x30u << 12) | (0x130u << 20)));
    CHECK(bar.peek(r7::kVgtNumInstances) == 1 && bar.peek(r7::kSpiConfigCntl_1) == 4 && bar.writes_to(r7::kCpPerfmonCntl) == V({0}));
    CHECK(bar.peek(r7::kSqMsFifoSizes) == (32u | (1u << 8) | (0xE0u << 16) | (0x8u << 24)));
    CHECK(bar.peek(r7::kSqConfig) == (0x1u | 0x2u | 0x4u | (1u << 26) | (2u << 28) | (3u << 30)));
    // G 256, T 248, S 512, GS threads 32: PS/VS 96, temps 48 (only its low 4 bits fit at 31:28: 0), GS/ES 28, threads 124/62/31,
    // GS 31 > 32? no: 32 / 8 = 4; stacks 128; dynamic GPRs 152.
    CHECK(bar.peek(r7::kSqGprResourceMgmt_1) == (96u | (96u << 16)));
    CHECK(bar.peek(r7::kSqGprResourceMgmt_2) == (28u | (28u << 16)));
    CHECK(bar.peek(r7::kSqThreadResourceMgmt) == (124u | (62u << 8) | (4u << 16) | (31u << 24)));
    CHECK(bar.peek(r7::kSqStackResourceMgmt_1) == (128u | (128u << 16)) && bar.peek(r7::kSqStackResourceMgmt_2) == (128u | (128u << 16)));
    for (uint32_t i = 0; i < 8; ++i) CHECK(bar.peek(r7::kSqDynGprSizeSimdAb_0 + 4 * i) == 0x98989898u);
    CHECK(bar.peek(r7::kPaScForceEovMaxCnts) == (4095u | (255u << 16)));
    CHECK(bar.peek(r7::kVgtCacheInvalidation) == (2u | (3u << 6)));
    CHECK(bar.peek(r7::kVgtGsPerEs) == 256 && bar.peek(r7::kVgtEsPerGs) == 128);
    CHECK(bar.writes_to(r7::kTcpCntl) == V({0}) && bar.writes_to(r7::kVcEnhance) == V({0}));
    CHECK(indirect_writes(bar, r7::kPaScEdgerule) == V({0xAAAAAAAAu}) && indirect_writes(bar, r7::kPaScCliprectRule) == V({0xFFFF}));
    CHECK(indirect_writes(bar, r7::kVgtStrmoutEn) == V({0}));
  }
  {  // RV710: one quad pipe active of two -> DISABLE_INTERP_1; no vertex cache; TC only; GS_PER_ES 160; SMX_SAR_CTL0; DB_DEBUG4.
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV710, 0x9540), time);
    bar.poke(r6::kCcGcShaderPipeConfig, 0x2u << 8);
    bar.poke(r7::kMcArbRamcfg, 0x2u);   // NOOFBANK 2 -> BANK_TILING 1
    const AmdR600EngineConfig c = program_engine_defaults(mmio);
    CHECK(c.active_quad_pipes == 1 && c.dealloc_pipes == 7 && c.banks == 8);
    CHECK(bar.peek(r7::kSpiConfigCntl) == (1u << 5));
    CHECK((bar.peek(r7::kSqConfig) & 1u) == 0);
    CHECK(bar.peek(r7::kVgtCacheInvalidation) == (1u | (3u << 6)));
    CHECK(bar.peek(r7::kVgtGsPerEs) == 160);
    CHECK(bar.peek(r7::kSmxSarCtl0) == 0x3F3F && bar.peek(r7::kDbDebug4) == (1u << 6));
    CHECK(r7::kDbDebug3 && ((bar.peek(r7::kDbDebug3) >> 11) & 0x1F) == 2);
    CHECK(bar.peek(r7::kPaScFifoSize) == (0x40u | (0x30u << 12) | (0x130u << 20)));
    CHECK(bar.peek(r7::kSqMsFifoSizes) == (16u | (1u << 8) | (0xE0u << 16) | (0x8u << 24)));
    // G 256, T 192, GS threads 16: 192 / 8 = 24 > 16 -> 16.
    CHECK(bar.peek(r7::kSqThreadResourceMgmt) == (96u | (48u << 8) | (16u << 16) | (24u << 24)));
  }
  {  // RV730: the UVD tiling copies; NOOFBANK 0 -> 4 banks; both of its 2 backends disabled -> none.
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV730, 0x9490), time);
    bar.poke(r6::kCcRbBackendDisable, 0x3u << 16);
    const AmdR600EngineConfig c = program_engine_defaults(mmio);
    CHECK(c.banks == 4 && c.enabled_backends == 2 && c.backend_map == 0x50 && c.tile_pipes == 4);
    const uint32_t low = c.tiling_config & 0xFFFF;
    CHECK(bar.writes_to(r7::kUvdUdecTilingConfig) == V({low}) && bar.writes_to(r7::kUvdUdecDbTilingConfig) == V({low}) &&
          bar.writes_to(r7::kUvdUdecDbwTilingConfig) == V({low}));
    CHECK(bar.peek(r7::kSxExportBufferSizes) == (63u | (3u << 8) | (59u << 16)));
    CHECK(bar.peek(r7::kSmxEventCtl) != 0);
  }
  {  // RV740: no SMX_EVENT_CTL, FETCH_FIFO_HIWATER 4, prim FIFO 0x100.
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV740, 0x94B3), time);
    (void)program_engine_defaults(mmio);
    CHECK(bar.writes_to(r7::kSmxEventCtl).empty());
    CHECK(r7::kSqMsFifoSizes_FetchFifoHiwater.take(static_cast<uint32_t>(bar.peek(r7::kSqMsFifoSizes))) == 4);
    CHECK(bar.peek(r7::kPaScFifoSize) == (0x100u | (0x30u << 12) | (0x130u << 20)));
    CHECK(((bar.peek(r7::kDbDebug3) >> 11) & 0x1F) == 0x1F && bar.peek(r7::kDbDebug4) == (1u << 6));
  }
}

}  // namespace

int main() {
  test_backend_map();
  test_r600();
  test_small_r6();
  test_r7xx();
  if (g_failed) {
    printf("AmdR600EngineTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600EngineTest: all passed\n");
  return 0;
}
