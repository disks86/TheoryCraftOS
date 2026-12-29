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

// docs/Hardware/AMD/EvergreenNorthernIslands.md 11.11 and 11.13: the query packets and result blocks (occlusion, timers, stream-out
// statistics, pipeline statistics), SET_PREDICATION over a query, the stream-out registers and packets, draw-auto, and the GDS append
// counters of both paths. Expected words were worked out by hand from the document; every refusal must write nothing.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenQueries.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTables.hpp"

using namespace hardware::amd_evergreen;
using namespace hardware::amd_evergreen::query;
using hardware::amd_radeon::Family;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t V = kResultValidBit;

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

struct Ib {
  uint32_t words[128] = {};
  AmdEvergreenWordWriter out{ArrayView<uint32_t>(words, 128)};
};

void occlusion() {
  Ib ib;
  CHECK(emit_occlusion_begin(ib.out, 0x123456780ull));
  CHECK(emit_occlusion_end(ib.out, 0x123456780ull, 8));
  const uint32_t want[] = {
      0xC0024600u, 0x115, 0x23456780, 0x01,                               // ZPASS_DONE index 1 at the begin halves
      0xC0024600u, 0x115, 0x23456788, 0x01,                               // at the end halves
      0xC0044700u, 0x528, 0x23456800, 0x20000001, 0x80000000u, 0,        // BOTTOM_OF_PIPE_TS fence at + 8 x 16
  };
  CHECK(words_are(ib.words, ib.out.used(), want, 14));
  CHECK(kOcclusionBeginWords + kOcclusionEndWords == 14);

  // Refusals write nothing.
  Ib bad;
  CHECK(!emit_occlusion_begin(bad.out, 0x1004));             // not 8-byte aligned
  CHECK(!emit_occlusion_begin(bad.out, 1ull << 40));         // beyond 40 bits
  CHECK(!emit_occlusion_end(bad.out, 0x1000, 0));
  CHECK(!emit_occlusion_end(bad.out, 0x1000, 17));
  CHECK(!emit_occlusion_end(bad.out, (1ull << 40) - 64, 8));  // the fence would pass 40 bits
  CHECK(bad.out.used() == 0);
  uint32_t small[9] = {};
  AmdEvergreenWordWriter tight(ArrayView<uint32_t>(small, 9));
  CHECK(!emit_occlusion_end(tight, 0x1000, 4));
  CHECK(tight.used() == 0 && !tight.overflowed());

  // The block: 4 backends, backend 2 disabled.
  uint64_t block[10];
  for (uint64_t& w : block) w = 0x5A5A5A5A5A5A5A5Aull;
  CHECK(init_occlusion_block(ArrayView<uint64_t>(block, 10), 4, 0x4));
  CHECK(block[0] == 0 && block[1] == 0 && block[4] == V && block[5] == V && block[8] == 0 && block[9] == 0);
  CHECK(!init_occlusion_block(ArrayView<uint64_t>(block, 9), 4, 0));
  CHECK(!init_occlusion_block(ArrayView<uint64_t>(block, 10), 0, 0));
  // The GPU's writes: backend 3's end has not landed (no bit 63), so it does not count.
  block[0] = V | 100, block[1] = V | 150;
  block[2] = V | 0, block[3] = V | 7;
  block[6] = V | 10, block[7] = 30;
  uint64_t samples = 1000;
  CHECK(!occlusion_block_complete(ArrayView<const uint64_t>(block, 10), 4));
  CHECK(!accumulate_occlusion(ArrayView<const uint64_t>(block, 10), 4, &samples));
  CHECK(samples == 1000);
  block[8] = kQueryFenceValue;
  CHECK(accumulate_occlusion(ArrayView<const uint64_t>(block, 10), 4, &samples));
  CHECK(samples == 1057);   // spans add up
  CHECK(!accumulate_occlusion(ArrayView<const uint64_t>(block, 8), 4, &samples));   // truncated block
}

void timers() {
  Ib ib;
  CHECK(emit_time_elapsed_begin(ib.out, 0x1000));
  CHECK(emit_time_elapsed_end(ib.out, 0x1000));
  CHECK(emit_timestamp(ib.out, 0x2000));
  const uint32_t want[] = {
      0xC0044700u, 0x528, 0x1000, 0x60000000, 0, 0,             // 64-bit counter at 0
      0xC0044700u, 0x528, 0x1008, 0x60000000, 0, 0,             // at 8
      0xC0044700u, 0x528, 0x1010, 0x20000000, 0x80000000u, 0,   // fence at 16
      0xC0044700u, 0x528, 0x2000, 0x60000000, 0, 0,             // TIMESTAMP at 0
      0xC0044700u, 0x528, 0x2008, 0x20000000, 0x80000000u, 0,   // fence at 8
  };
  CHECK(words_are(ib.words, ib.out.used(), want, 30));
  Ib bad;
  CHECK(!emit_time_elapsed_end(bad.out, 0x1004));
  CHECK(!emit_timestamp(bad.out, (1ull << 40) - 8));
  CHECK(!emit_query_fence(bad.out, 0x1002));
  CHECK(bad.out.used() == 0);

  uint64_t block[3] = {500, 27500, 0};
  uint64_t ticks = 0;
  CHECK(!time_elapsed_ticks(ArrayView<const uint64_t>(block, 3), &ticks));
  block[2] = kQueryFenceValue;
  CHECK(time_elapsed_ticks(ArrayView<const uint64_t>(block, 3), &ticks) && ticks == 27000);
  CHECK(!time_elapsed_ticks(ArrayView<const uint64_t>(block, 2), &ticks));
  block[1] = 10;
  CHECK(!time_elapsed_ticks(ArrayView<const uint64_t>(block, 3), &ticks));   // went backwards
  uint64_t stamp[2] = {123456, kQueryFenceValue};
  CHECK(timestamp_ticks(ArrayView<const uint64_t>(stamp, 2), &ticks) && ticks == 123456);
  CHECK(ticks_to_nanoseconds(27000, 27000) == 1000000);
  CHECK(ticks_to_nanoseconds(100, 100000) == 1000);
  CHECK(ticks_to_nanoseconds(5, 0) == 0);
  CHECK(ticks_to_nanoseconds(UINT64_MAX, 1) == UINT64_MAX);
}

void streamout_statistics() {
  Ib ib;
  CHECK(emit_streamout_stats_sample(ib.out, 0, 0x2000));
  CHECK(emit_streamout_stats_sample(ib.out, 2, 0x2010));
  const uint32_t want[] = {0xC0024600u, 0x320, 0x2000, 0, 0xC0024600u, 0x302, 0x2010, 0};
  CHECK(words_are(ib.words, ib.out.used(), want, 8));
  Ib bad;
  CHECK(!emit_streamout_stats_sample(bad.out, 4, 0x2000));
  CHECK(!emit_streamout_stats_sample(bad.out, 1, 0x2004));
  CHECK(bad.out.used() == 0);

  uint64_t block[4] = {10, 12, 15, 20};
  StreamoutStats stats;
  CHECK(streamout_stats(ArrayView<const uint64_t>(block, 4), &stats));
  CHECK(stats.primitives_written == 5 && stats.primitives_generated == 8 && stats.overflow);
  uint64_t fits[4] = {10, 10, 15, 15};
  CHECK(streamout_stats(ArrayView<const uint64_t>(fits, 4), &stats) && !stats.overflow);
  CHECK(!streamout_stats(ArrayView<const uint64_t>(block, 3), &stats));
  uint64_t backwards[4] = {10, 10, 5, 15};
  CHECK(!streamout_stats(ArrayView<const uint64_t>(backwards, 4), &stats));

  uint64_t all[16] = {};
  bool overflow = true;
  CHECK(streamout_overflow_any(ArrayView<const uint64_t>(all, 16), &overflow) && !overflow);
  all[15] = 1;   // stream 3 needed one more primitive than it wrote
  CHECK(streamout_overflow_any(ArrayView<const uint64_t>(all, 16), &overflow) && overflow);
  CHECK(!streamout_overflow_any(ArrayView<const uint64_t>(all, 15), &overflow));
}

void pipeline_statistics() {
  Ib ib;
  CHECK(emit_pipeline_stat_begin(ib.out, 0x4000));
  CHECK(emit_pipeline_stat_end(ib.out, 0x4000));
  emit_pipeline_stat_counting(ib.out, true);
  emit_pipeline_stat_counting(ib.out, false);
  const uint32_t want[] = {
      0xC0024600u, 0x21E, 0x4000, 0,                               // SAMPLE_PIPELINESTAT index 2, begin
      0xC0024600u, 0x21E, 0x4058, 0,                               // end at 88
      0xC0044700u, 0x528, 0x40B0, 0x20000000, 0x80000000u, 0,      // fence at 176
      0xC0004600u, 0x19, 0xC0004600u, 0x1A,                        // PIPELINESTAT_START, _STOP
  };
  CHECK(words_are(ib.words, ib.out.used(), want, 18));
  Ib bad;
  CHECK(!emit_pipeline_stat_end(bad.out, 0x4004));
  CHECK(!emit_pipeline_stat_begin(bad.out, (1ull << 40) - 176));
  CHECK(bad.out.used() == 0);

  uint64_t block[23] = {};
  for (uint32_t i = 0; i < kPipelineStatCounters; ++i) {
    block[i] = 100 * i;
    block[11 + i] = 100 * i + i + 1;
  }
  uint64_t out[kPipelineStatCounters] = {};
  CHECK(!accumulate_pipeline_stats(ArrayView<const uint64_t>(block, 23), ArrayView<uint64_t>(out, kPipelineStatCounters)));
  block[22] = kQueryFenceValue;
  CHECK(accumulate_pipeline_stats(ArrayView<const uint64_t>(block, 23), ArrayView<uint64_t>(out, kPipelineStatCounters)));
  CHECK(out[static_cast<uint32_t>(PipelineStat::PsInvocations)] == 1);
  CHECK(out[static_cast<uint32_t>(PipelineStat::CsInvocations)] == 11);
  CHECK(accumulate_pipeline_stats(ArrayView<const uint64_t>(block, 23), ArrayView<uint64_t>(out, kPipelineStatCounters)));
  CHECK(out[static_cast<uint32_t>(PipelineStat::IaVertices)] == 16);
  CHECK(!accumulate_pipeline_stats(ArrayView<const uint64_t>(block, 22), ArrayView<uint64_t>(out, kPipelineStatCounters)));
  CHECK(!accumulate_pipeline_stats(ArrayView<const uint64_t>(block, 23), ArrayView<uint64_t>(out, 10)));
  block[3] = 1000;   // VS invocations went backwards: nothing is added
  const uint64_t before = out[0];
  CHECK(!accumulate_pipeline_stats(ArrayView<const uint64_t>(block, 23), ArrayView<uint64_t>(out, kPipelineStatCounters)));
  CHECK(out[0] == before);
}

void predication() {
  Ib ib;
  const uint64_t blocks[3] = {0x10000, 0x110000010ull, 0x10020};
  CHECK(emit_predicate(ib.out, ArrayView<const uint64_t>(blocks, 3), PredicateOp::Zpass, true, true));
  const uint64_t overflow_blocks[1] = {0x20000};
  CHECK(emit_predicate(ib.out, ArrayView<const uint64_t>(overflow_blocks, 1), PredicateOp::PrimCount, false, false));
  CHECK(emit_predicate_clear(ib.out));
  const uint32_t want[] = {
      0xC0012000u, 0x10000, 0x00010100,              // ZPASS, DRAW_VISIBLE, wait
      0xC0012000u, 0x10000010, 0x80010101,           // CONTINUE, bits 39:32 = 1
      0xC0012000u, 0x10020, 0x80010100,
      0xC0012000u, 0x20000, 0x00021100,              // render if no overflow: DRAW_VISIBLE set; HINT_NOWAIT
      0xC0012000u, 0, 0,                             // clear
  };
  CHECK(words_are(ib.words, ib.out.used(), want, 15));
  CHECK(predicate_words(3) == 9);
  CHECK(predicated(0xC0012D00u) == 0xC0012D01u);

  Ib bad;
  const uint64_t misaligned[2] = {0x10000, 0x10008};
  CHECK(!emit_predicate(bad.out, ArrayView<const uint64_t>(misaligned, 2), PredicateOp::Zpass, true, true));
  CHECK(!emit_predicate(bad.out, ArrayView<const uint64_t>(blocks, 0), PredicateOp::Zpass, true, true));
  CHECK(!emit_predicate(bad.out, ArrayView<const uint64_t>(blocks, 1), PredicateOp::Clear, true, true));
  CHECK(!emit_set_predication(bad.out, 0x10000, PredicateOp::Clear, false, true, false));   // clear takes no address
  CHECK(!emit_set_predication(bad.out, 1ull << 40, PredicateOp::Bool64, true, true, false));
  CHECK(bad.out.used() == 0);
  uint32_t small[8] = {};
  AmdEvergreenWordWriter tight(ArrayView<uint32_t>(small, 8));
  CHECK(!emit_predicate(tight, ArrayView<const uint64_t>(blocks, 3), PredicateOp::Zpass, true, true));
  CHECK(tight.used() == 0);
}

void streamout() {
  StateWrites w;
  CHECK(build_streamout_buffer(1, 0x100000, 64, 1024, 4, &w));
  CHECK(w.count() == 3);
  uint32_t value = 0;
  CHECK(w.find(0x28AE0, &value) && value == 272);
  CHECK(w.find(0x28AE4, &value) && value == 4);
  CHECK(w.find(0x28AE8, &value) && value == 0x1000);
  StateWrites refused;
  CHECK(!build_streamout_buffer(4, 0x100000, 0, 16, 4, &refused));
  CHECK(!build_streamout_buffer(0, 0x100080, 0, 16, 4, &refused));   // base not 256-byte aligned
  CHECK(!build_streamout_buffer(0, 0x100000, 2, 16, 4, &refused));
  CHECK(!build_streamout_buffer(0, 0x100000, 0, 18, 4, &refused));
  CHECK(!build_streamout_buffer(0, 0x100000, 0, 16, 0, &refused));
  CHECK(!build_streamout_buffer(0, 0x100000, 0x3FFFFFFFCull, 8, 4, &refused));   // more than 32 bits of dwords
  CHECK(!build_streamout_buffer(0, (1ull << 40) - 256, 0, 512, 4, &refused));     // past 40 bits
  CHECK(refused.count() == 0);

  StateWrites e;
  const uint8_t buffers[4] = {1, 2, 0, 0};
  CHECK(build_streamout_enable(0x3, 1, buffers, &e));
  CHECK(e.find(0x28B94, &value) && value == 0x13);
  CHECK(e.find(0x28B98, &value) && value == 0x21);
  const uint8_t orphan[4] = {1, 0, 4, 0};
  CHECK(!build_streamout_enable(0x1, 0, orphan, &refused));   // stream 2 writes a buffer but is off
  CHECK(!build_streamout_enable(0x1, 4, buffers, &refused));
  const uint8_t wide[4] = {0x10, 0, 0, 0};
  CHECK(!build_streamout_enable(0x1, 0, wide, &refused));
  CHECK(refused.count() == 0);

  Ib ib;
  CHECK(emit_streamout_start_offset(ib.out, 2, 16));
  CHECK(emit_streamout_start_append(ib.out, 1, 0x100000040ull));
  CHECK(emit_streamout_flush(ib.out));
  const uint32_t want[] = {
      0xC0043400u, 0x200, 0, 0, 16, 0,                           // buffer 2, offset from the packet
      0xC0043400u, 0x104, 0, 0, 0x40, 1,                         // buffer 1, from memory
      0xC0016800u, 0x13F, 0,                                     // CP_STRMOUT_CNTL = 0
      0xC0004600u, 0x1F,                                         // SO_VGTSTREAMOUT_FLUSH
      0xC0053C00u, 3, 0x213F, 0, 1, 1, 4,                        // wait for OFFSET_UPDATE_DONE
  };
  CHECK(words_are(ib.words, ib.out.used(), want, 24));

  Ib stop;
  const uint64_t slots[4] = {0x3000, 0, 0x3010, 0};
  CHECK(streamout_stop_words(0x5) == 30);
  CHECK(emit_streamout_stop(stop.out, 0x5, slots));
  const uint32_t want_stop[] = {
      0xC0016800u, 0x13F, 0, 0xC0004600u, 0x1F, 0xC0053C00u, 3, 0x213F, 0, 1, 1, 4,
      0xC0043400u, 0x007, 0x3000, 0, 0, 0,                       // buffer 0: none, store the filled size
      0xC0043400u, 0x207, 0x3010, 0, 0, 0,                       // buffer 2
      0xC0016900u, 0x2B4, 0,                                     // VGT_STRMOUT_BUFFER_SIZE_0 = 0
      0xC0016900u, 0x2BC, 0,                                     // VGT_STRMOUT_BUFFER_SIZE_2 = 0
  };
  CHECK(words_are(stop.words, stop.out.used(), want_stop, 30));

  Ib draw;
  CHECK(emit_draw_auto(draw.out, 4, 0x5000, true));
  const uint32_t want_draw[] = {
      0xC0016900u, 0x2CC, 4,                         // VGT_STRMOUT_DRAW_OPAQUE_VERTEX_STRIDE
      0xC0043B00u, 1, 0x5000, 0, 0xA2CB, 0,          // COPY_DW memory -> VGT_STRMOUT_DRAW_OPAQUE_BUFFER_FILLED_SIZE
      0xC0012D01u, 0, 0x42,                          // DRAW_INDEX_AUTO, predicated, auto index | USE_OPAQUE
  };
  CHECK(words_are(draw.words, draw.out.used(), want_draw, kDrawAutoWords));

  Ib bad;
  CHECK(!emit_streamout_start_offset(bad.out, 4, 0));
  CHECK(!emit_streamout_start_append(bad.out, 0, 0x3002));
  CHECK(!emit_streamout_start_append(bad.out, 0, 0));
  const uint64_t missing[4] = {0x3000, 0, 0, 0};
  CHECK(!emit_streamout_stop(bad.out, 0x3, missing));   // buffer 1 has no slot
  CHECK(!emit_streamout_stop(bad.out, 0, missing));
  CHECK(!emit_draw_auto(bad.out, 0, 0x5000, false));
  CHECK(!emit_draw_auto(bad.out, 4, 0x5001, false));
  CHECK(bad.out.used() == 0);
  uint32_t small[29] = {};
  AmdEvergreenWordWriter tight(ArrayView<uint32_t>(small, 29));
  CHECK(!emit_streamout_stop(tight, 0x5, slots));
  CHECK(tight.used() == 0);
}

void append_counters() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  const uint64_t counters[2] = {0x6000, 0x6004};

  Ib eg;
  CHECK(append_counters_load_words(cypress, 2) == 8 && append_counters_store_words(cypress, 2) == 10);
  CHECK(emit_append_counters_load(eg.out, cypress, 1, ArrayView<const uint64_t>(counters, 2)));
  CHECK(emit_append_counters_store(eg.out, cypress, false, 1, ArrayView<const uint64_t>(counters, 2)));
  CHECK(emit_append_counters_fence(eg.out, false, 0x7000, 5));
  const uint32_t want_eg[] = {
      0xC0027500u, 0x01CC0003, 0x6000, 0,                    // SET_APPEND_CNT GDS_APPEND_COUNT_1 from memory
      0xC0027500u, 0x01CD0003, 0x6004, 0,
      0xC0034800u, 0x630, 0x6000, 0, 0xA1CC,                 // EOS PS_DONE, the counter's register
      0xC0034800u, 0x630, 0x6004, 0, 0xA1CD,
      0xC0034800u, 0x630, 0x7000, 0x40000000, 5,             // EOS data select 2: the fence value
      0xC0053C00u, 0x115, 0x7000, 0, 5, 0xFFFFFFFFu, 10,     // WAIT_REG_MEM memory >= on the PFP
  };
  CHECK(words_are(eg.words, eg.out.used(), want_eg, 30));

  Ib cm;
  CHECK(append_counters_load_words(cayman, 2) == 6 && append_counters_store_words(cayman, 2) == 5);
  CHECK(emit_append_counters_load(cm.out, cayman, 1, ArrayView<const uint64_t>(counters, 2)));
  CHECK(emit_append_counters_store(cm.out, cayman, true, 1, ArrayView<const uint64_t>(counters, 2)));
  const uint32_t want_cm[] = {
      0xC0044100u, 0x6000, 0x80100000, 4, 0, 0x08000008,    // CP_DMA to GDS byte 4, 8 bytes, DAS, CP_SYNC
      0xC0034800u, 0x62F, 0x6000, 0x20000000, 0x00020001,   // EOS CS_DONE, data select 1, first 1 | count 2
  };
  CHECK(words_are(cm.words, cm.out.used(), want_cm, 11));

  Ib bad;
  CHECK(!emit_append_counters_load(bad.out, cypress, 11, ArrayView<const uint64_t>(counters, 2)));   // past counter 11
  CHECK(!emit_append_counters_load(bad.out, cypress, 0, ArrayView<const uint64_t>(counters, 0)));
  const uint64_t odd[2] = {0x6000, 0x6002};
  CHECK(!emit_append_counters_load(bad.out, cypress, 0, ArrayView<const uint64_t>(odd, 2)));
  CHECK(!emit_append_counters_store(bad.out, cypress, false, 0, ArrayView<const uint64_t>(odd, 2)));
  CHECK(!emit_append_counters_store(bad.out, cayman, false, 12, ArrayView<const uint64_t>(counters, 1)));
  CHECK(!emit_append_counters_load(bad.out, cayman, 0, ArrayView<const uint64_t>(odd + 1, 1)));
  CHECK(!emit_append_counters_fence(bad.out, false, 0, 1));
  CHECK(!emit_append_counters_fence(bad.out, false, 0x7001, 1));
  CHECK(bad.out.used() == 0);
}

}  // namespace

int main() {
  occlusion();
  timers();
  streamout_statistics();
  pipeline_statistics();
  predication();
  streamout();
  append_counters();
  if (g_failed != 0) {
    printf("AmdEvergreenQueriesTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenQueriesTest: all checks passed\n");
  return 0;
}
