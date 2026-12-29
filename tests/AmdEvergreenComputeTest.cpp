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

// docs/Hardware/AMD/EvergreenNorthernIslands.md 11.9: the compute start state of both paths, the two halves of a dispatch, the
// compute bit on every packet, the wavefront count, the LDS limits, Cayman's DEALLOC_STATE after the dispatch, and every refusal
// writing nothing. The expected IB words were worked out by hand from the document and the StateRegisters companion.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTables.hpp"

using namespace hardware::amd_evergreen;
using namespace hardware::amd_evergreen::compute;
using hardware::amd_radeon::Family;
using shader_state::AmdEvergreenCacheFlusher;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip_of(Family family) {
  for (const tables::DeviceRow& row : tables::kDevices) {
    if (static_cast<uint32_t>(Family::Cedar) + row.family != static_cast<uint32_t>(family)) continue;
    AmdEvergreenChip chip;
    if (AmdEvergreenChip::identify(row.device, &chip)) return chip;
  }
  printf("FAILED: no device of family %u\n", static_cast<unsigned>(family));
  ++g_failed;
  return AmdEvergreenChip{};
}

bool words_are(const uint32_t* got, uint32_t used, const uint32_t* want, uint32_t count) {
  if (used != count) {
    printf("  %u words, expected %u\n", used, count);
    return false;
  }
  bool same = true;
  for (uint32_t i = 0; i < count; ++i) {
    if (got[i] != want[i]) {
      printf("  word %u: 0x%08X, expected 0x%08X\n", i, got[i], want[i]);
      same = false;
    }
  }
  return same;
}

void start_state() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  uint32_t ib[64] = {};
  AmdEvergreenWordWriter out(ArrayView<uint32_t>(ib, 64));
  CHECK(compute_start_words(cypress, true) == 32);
  CHECK(emit_compute_start(out, cypress, true));
  const uint32_t want[32] = {
      0xC0001202u, 0,                                                    // CLEAR_STATE (VM)
      0xC0004602u, 0x407,                                                // CS_PARTIAL_FLUSH, index 4
      0xC0016802u, 0x256, 1,                                             // VGT_PRIMITIVE_TYPE = POINTLIST
      0xC0056802u, 0x306, 0, 0x8000, 0, 0, 0x02000000,                   // thread and stack management (512 LS entries)
      0xC0016802u, 0x38B, 0x20000000,                                    // SQ_LDS_RESOURCE_MGMT = NUM_LS_LDS(8192)
      0xC0016902u, 0x20E, 0x3DEF7BDE,                                    // SQ_DYN_GPR_RESOURCE_LIMIT_1
      0xC0016902u, 0x290, 0x24000,                                       // VGT_GS_MODE
      0xC0016902u, 0x2D5, 2,                                             // VGT_SHADER_STAGES_EN = CS_ON
      0xC0016902u, 0x1BA, 7,                                             // SPI_COMPUTE_INPUT_CNTL
      0xC0016C02u, 160, 0x01000FFF,                                      // loop constant 160
  };
  CHECK(words_are(ib, out.used(), want, 32));

  const AmdEvergreenChip cedar = chip_of(Family::Cedar);
  uint32_t ib2[64] = {};
  AmdEvergreenWordWriter out2(ArrayView<uint32_t>(ib2, 64));
  CHECK(compute_start_words(cedar, false) == 30);
  CHECK(emit_compute_start(out2, cedar, false));
  CHECK(out2.used() == 30 && ib2[0] == 0xC0004602u && ib2[11] == 0x01000000);   // 256 LS stack entries
  CHECK(compute_ls_stack_entries(Family::Juniper) == 512 && compute_ls_stack_entries(Family::Hemlock) == 512 &&
        compute_ls_stack_entries(Family::Sumo2) == 512 && compute_ls_stack_entries(Family::Barts) == 512 &&
        compute_ls_stack_entries(Family::Redwood) == 256 && compute_ls_stack_entries(Family::Sumo) == 256 &&
        compute_ls_stack_entries(Family::Turks) == 256 && compute_ls_stack_entries(Family::Caicos) == 256 &&
        compute_ls_stack_entries(Family::Palm) == 256);

  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  uint32_t ib3[64] = {};
  AmdEvergreenWordWriter out3(ArrayView<uint32_t>(ib3, 64));
  CHECK(compute_start_words(cayman, false) == 20);
  CHECK(emit_compute_start(out3, cayman, false));
  const uint32_t want3[20] = {
      0xC0004602u, 0x407,
      0xC0016802u, 0x256, 1,
      0xC0016902u, 0x1BF, 0xFF00,      // SPI_LDS_MGMT = NUM_LS_LDS(255)
      0xC0016902u, 0x290, 0x24000,
      0xC0016902u, 0x2D5, 2,
      0xC0016902u, 0x1BA, 7,
      0xC0016C02u, 160, 0x01000FFF,
  };
  CHECK(words_are(ib3, out3.used(), want3, 20));

  // Too small: nothing written.
  uint32_t ib4[31] = {};
  AmdEvergreenWordWriter out4(ArrayView<uint32_t>(ib4, 31));
  CHECK(!emit_compute_start(out4, cypress, true) && out4.used() == 0);
}

Dispatch kernel() {
  Dispatch d;
  d.program.address = 0x10000, d.program.num_gprs = 12, d.program.stack_size = 1, d.program.dx10_clamp = true;
  d.block[0] = 8, d.block[1] = 8, d.block[2] = 2;
  d.grid[0] = 4, d.grid[1] = 2, d.grid[2] = 1;
  d.lds_dwords = 1024;
  return d;
}

void dispatches() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  AmdEvergreenCacheFlusher flusher(cypress);
  DispatchBegin begin;
  begin.rat_target_mask = 0xF, begin.rat_targets = 1;
  uint32_t ib[128] = {};
  AmdEvergreenWordWriter out(ArrayView<uint32_t>(ib, 128));
  CHECK(dispatch_begin_words(cypress, flusher, begin) == 21);
  CHECK(emit_dispatch_begin(out, cypress, flusher, begin) == DispatchError::Ok);
  const uint32_t want_begin[21] = {
      0xC0036802u, 0x301, 0x40000000, 0, 0,             // SQ_GPR_RESOURCE_MGMT_1..3: clause temporaries only
      0xC0016802u, 0x363, 0x100,                        // SQ_DYN_GPR_CNTL_PS_FLUSH_REQ
      0xC0016802u, 0x10, 0x8000,                        // WAIT_UNTIL WAIT_3D_IDLE
      0xC0004602u, 0x16,                                // CACHE_FLUSH_AND_INV_EVENT
      0xC0034302u, 0x1B800040, 0xFFFFFFFFu, 0, 10,      // SURFACE_SYNC
      0xC0016902u, 0x8E, 0xF,                           // CB_TARGET_MASK
  };
  CHECK(words_are(ib, out.used(), want_begin, 21));

  const Dispatch d = kernel();
  CHECK(wavefronts_per_group(cypress, 128) == 2 && wavefronts_per_group(cypress, 129) == 3);
  CHECK(dispatch_words(cypress, flusher, d) == 34);
  uint32_t ib2[64] = {};
  AmdEvergreenWordWriter out2(ArrayView<uint32_t>(ib2, 64));
  CHECK(emit_dispatch(out2, cypress, flusher, d) == DispatchError::Ok);
  const uint32_t want[34] = {
      0xC0036902u, 0x234, 0x100, 0x0020010C, 0,         // SQ_PGM_START_LS, RESOURCES_LS, RESOURCES_2_LS
      0xC0016802u, 0x25C, 128,                          // VGT_NUM_INDICES
      0xC0036802u, 0x267, 0, 0, 0,                      // VGT_COMPUTE_START_X/Y/Z
      0xC0016802u, 0x26B, 128,                          // VGT_COMPUTE_THREAD_GROUP_SIZE
      0xC0036902u, 0x1BB, 8, 8, 2,                      // SPI_COMPUTE_NUM_THREAD_X/Y/Z
      0xC0016902u, 0x23A, 0x8400,                       // SQ_LDS_ALLOC = 1024 | 2 waves << 14
      0xC0031502u, 4, 2, 1, 1,                          // DISPATCH_DIRECT
      0xC0034302u, 0x09800000, 0xFFFFFFFFu, 0, 10,      // invalidate constant, vertex and texture caches
  };
  CHECK(words_are(ib2, out2.used(), want, 34));
  CHECK(!flusher.dispatch_pending());

  // Cayman: no GPR configuration; CS_PARTIAL_FLUSH and DEALLOC_STATE before the invalidation; the LDS limit 8160.
  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  AmdEvergreenCacheFlusher cm(cayman);
  CHECK(dispatch_begin_words(cayman, cm, begin) == 13);
  uint32_t ib3[64] = {};
  AmdEvergreenWordWriter out3(ArrayView<uint32_t>(ib3, 64));
  CHECK(emit_dispatch_begin(out3, cayman, cm, begin) == DispatchError::Ok && out3.used() == 13 && ib3[0] == 0xC0016802u);
  CHECK(dispatch_words(cayman, cm, d) == 38);
  uint32_t ib4[64] = {};
  AmdEvergreenWordWriter out4(ArrayView<uint32_t>(ib4, 64));
  CHECK(emit_dispatch(out4, cayman, cm, d) == DispatchError::Ok && out4.used() == 38);
  CHECK(ib4[24] == 0xC0031502u && ib4[29] == 0xC0004602u && ib4[30] == 0x407 && ib4[31] == 0xC0001402u && ib4[32] == 0);
  CHECK(ib4[33] == 0xC0034302u && !cm.dispatch_pending());
  Dispatch big = d;
  big.lds_dwords = 8160;
  CHECK(dispatch_words(cayman, cm, big) == 38);
  big.lds_dwords = 8161;
  CHECK(emit_dispatch(out4, cayman, cm, big) == DispatchError::LdsTooLarge && out4.used() == 38);
  big.lds_dwords = 8192;
  CHECK(dispatch_words(cypress, flusher, big) == 34);
  big.lds_dwords = 8193;
  CHECK(emit_dispatch(out2, cypress, flusher, big) == DispatchError::LdsTooLarge);

  // Cedar: two pipes, 32 threads a wavefront.
  const AmdEvergreenChip cedar = chip_of(Family::Cedar);
  CHECK(wavefronts_per_group(cedar, 128) == 4 && wavefronts_per_group(cedar, 129) == 5 && wavefronts_per_group(cedar, 1) == 1);

  // Refusals write nothing and leave the flusher as it was.
  uint32_t ib5[64] = {};
  AmdEvergreenWordWriter out5(ArrayView<uint32_t>(ib5, 64));
  Dispatch bad = d;
  bad.block[2] = 0;
  CHECK(emit_dispatch(out5, cypress, flusher, bad) == DispatchError::BadGrid);
  bad = d, bad.grid[1] = 0;
  CHECK(emit_dispatch(out5, cypress, flusher, bad) == DispatchError::BadGrid);
  bad = d, bad.block[0] = 65536, bad.block[1] = 65536, bad.block[2] = 1;
  CHECK(emit_dispatch(out5, cypress, flusher, bad) == DispatchError::BadGrid);
  bad = d, bad.block[0] = 65536, bad.block[1] = 256, bad.block[2] = 256;
  CHECK(emit_dispatch(out5, cypress, flusher, bad) == DispatchError::BadGrid);
  bad = d, bad.program.address = 0x10010;
  CHECK(emit_dispatch(out5, cypress, flusher, bad) == DispatchError::BadProgram);
  bad = d, bad.program.clamp_consts = true;   // PS only
  CHECK(emit_dispatch(out5, cypress, flusher, bad) == DispatchError::BadProgram);
  CHECK(dispatch_words(cypress, flusher, bad) == 0);
  DispatchBegin bad_begin;
  bad_begin.rat_targets = 1u << 12;
  CHECK(emit_dispatch_begin(out5, cypress, flusher, bad_begin) == DispatchError::BadMask);
  CHECK(dispatch_begin_words(cypress, flusher, bad_begin) == 0);
  CHECK(out5.used() == 0);
  uint32_t ib6[37] = {};
  AmdEvergreenWordWriter out6(ArrayView<uint32_t>(ib6, 37));
  CHECK(emit_dispatch(out6, cayman, cm, d) == DispatchError::NoRoom && out6.used() == 0 && !cm.dispatch_pending());
  uint32_t ib7[20] = {};
  AmdEvergreenWordWriter out7(ArrayView<uint32_t>(ib7, 20));
  CHECK(emit_dispatch_begin(out7, cypress, flusher, begin) == DispatchError::NoRoom && out7.used() == 0);
  CHECK(dispatch_error_name(DispatchError::LdsTooLarge)[0] != '\0');
}

void writes_packing() {
  // Runs break at a gap and at a space boundary, exactly like emit_state_writes, with the compute bit on every header.
  StateWrites w;
  w.add(0x8000, 1);
  w.add(0x8004, 2);
  w.add(0x800C, 3);
  w.add(0x28000, 4);
  CHECK(compute_writes_words(w.view()) == 4 + 3 + 3);
  CHECK(compute_writes_words(w.view()) == state_writes_words(w.view()));
  uint32_t ib[10] = {};
  AmdEvergreenWordWriter out(ArrayView<uint32_t>(ib, 10));
  CHECK(emit_compute_writes(out, w.view()));
  const uint32_t want[10] = {0xC0026802u, 0, 1, 2, 0xC0016802u, 3, 3, 0xC0016902u, 0, 4};
  CHECK(words_are(ib, out.used(), want, 10));
  StateWrites bad;
  bad.add(0x1000, 0);   // no space
  CHECK(compute_writes_words(bad.view()) == 0);
  uint32_t ib2[4] = {};
  AmdEvergreenWordWriter out2(ArrayView<uint32_t>(ib2, 4));
  CHECK(!emit_compute_writes(out2, bad.view()) && out2.used() == 0);
  StateWrites odd;
  odd.add(0x8002, 0);
  CHECK(!emit_compute_writes(out2, odd.view()) && out2.used() == 0);
}

}  // namespace

int main() {
  start_state();
  dispatches();
  writes_packing();
  if (g_failed != 0) {
    printf("AmdEvergreenComputeTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenComputeTest: passed\n");
  return 0;
}
