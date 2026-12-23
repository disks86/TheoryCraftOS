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

// The i915 command parser of the Intel memory-and-submission unit (MemoryAndSubmission.md 17.1, CommandParser companion): which engines
// parse, table lookup and default lengths, register whitelists with the Haswell write restrictions, field checks with conditions, the
// gen 7 trampoline fallback, the gen 9 blitter's EACCES and jump rules, every truncated prefix and every single-bit flip of valid
// batches, and several threads parsing at once. Expected dwords are worked out from the document.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandParser.hpp"
#include <thread>

using namespace hardware::intel_mem;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kBbe = 0x05000000;           // MI_BATCH_BUFFER_END
constexpr uint32_t kNoop = 0x00000000;
constexpr uint64_t kBatchAddress = 0x0010'0000;

uint32_t lri(uint32_t registers) { return 0x11000000u | (2u * registers - 1u); }

struct Run {
  std::vector<uint32_t> shadow;
  ParseResult result;
};

Run parse(Platform platform, ParserEngine engine, const std::vector<uint32_t>& batch, uint64_t address = kBatchAddress) {
  Run run;
  const bool gen9 = engine == ParserEngine::Gen9Blitter;
  run.shadow.assign(batch.size() + (gen9 ? 0 : kParserTrampolineDwords), 0xDEADBEEF);
  run.result = parse_batch(make_device(platform), engine, ArrayView<const uint32_t>(batch.data(), batch.size()), address,
                           ArrayView<uint32_t>(run.shadow.data(), run.shadow.size()));
  return run;
}

bool privileged_shape(const Run& run, const std::vector<uint32_t>& batch) {
  if (run.result.verdict != ParseVerdict::Privileged) return false;
  for (size_t i = 0; i < batch.size(); ++i)
    if (run.shadow[i] != batch[i]) return false;
  return run.shadow[batch.size()] == kBbe && run.shadow[batch.size() + 1] == kNoop;
}

bool fallback_shape(const Run& run, const std::vector<uint32_t>& batch, uint32_t bbs_header, uint64_t address = kBatchAddress) {
  if (run.result.verdict != ParseVerdict::Unprivileged || run.result.error() != 0) return false;
  if (run.shadow[0] != kBbe) return false;
  for (size_t i = 1; i < batch.size(); ++i)
    if (run.shadow[i] != batch[i]) return false;
  return run.shadow[batch.size()] == bbs_header && run.shadow[batch.size() + 1] == static_cast<uint32_t>(address);
}

constexpr uint32_t kIvbTrampoline = 0x18800000u | 0x100u;            // MI_BATCH_BUFFER_START | MI_BATCH_NON_SECURE_I965
constexpr uint32_t kHswTrampoline = 0x18800000u | 0x100u | 0x2000u;  // | MI_BATCH_PPGTT_HSW | MI_BATCH_NON_SECURE_HSW

void test_engines() {
  CHECK(parser_engine(make_device(Platform::IvyBridge), EngineClass::Render) == ParserEngine::IvyBridgeRender);
  CHECK(parser_engine(make_device(Platform::Valleyview), EngineClass::Render) == ParserEngine::IvyBridgeRender);
  CHECK(parser_engine(make_device(Platform::Valleyview), EngineClass::Copy) == ParserEngine::IvyBridgeBlitter);
  CHECK(parser_engine(make_device(Platform::IvyBridge), EngineClass::Video) == ParserEngine::Gen7Video);
  CHECK(parser_engine(make_device(Platform::IvyBridge), EngineClass::VideoEnhance) == ParserEngine::None);
  CHECK(parser_engine(make_device(Platform::Haswell), EngineClass::Render) == ParserEngine::HaswellRender);
  CHECK(parser_engine(make_device(Platform::Haswell), EngineClass::Video) == ParserEngine::Gen7Video);
  CHECK(parser_engine(make_device(Platform::Haswell), EngineClass::VideoEnhance) == ParserEngine::HaswellVideoEnhance);
  CHECK(parser_engine(make_device(Platform::Haswell), EngineClass::Copy) == ParserEngine::HaswellBlitter);
  for (Platform p : {Platform::Skylake, Platform::Broxton, Platform::KabyLake, Platform::Geminilake, Platform::CoffeeLake,
                     Platform::CometLake}) {
    CHECK(parser_engine(make_device(p), EngineClass::Copy) == ParserEngine::Gen9Blitter);
    CHECK(parser_engine(make_device(p), EngineClass::Render) == ParserEngine::None);
    CHECK(parser_engine(make_device(p), EngineClass::Video) == ParserEngine::None);
    CHECK(command_parser_version(make_device(p)) == 10);
  }
  for (Platform p : {Platform::IvyBridge, Platform::Valleyview, Platform::Haswell}) CHECK(command_parser_version(make_device(p)) == 10);
  for (Platform p : {Platform::I915G, Platform::Ironlake, Platform::SandyBridge, Platform::Broadwell, Platform::Cherryview,
                     Platform::IceLake, Platform::TigerLake, Platform::Dg2, Platform::LunarLake}) {
    CHECK(command_parser_version(make_device(p)) == 0);
    CHECK(parser_engine(make_device(p), EngineClass::Copy) == ParserEngine::None);
  }
  CHECK(!parser_runs(ParserEngine::IvyBridgeRender, 0) && parser_runs(ParserEngine::IvyBridgeRender, 8));
  CHECK(parser_runs(ParserEngine::Gen9Blitter, 0) && parser_runs(ParserEngine::Gen9Blitter, 8));
  CHECK(!parser_runs(ParserEngine::None, 8));
}

void test_lookup() {
  // Fixed lengths and length masks of the rows.
  CHECK(parser_lookup(ParserEngine::IvyBridgeRender, 0x00000000).length == 1);
  CHECK(parser_lookup(ParserEngine::IvyBridgeRender, 0x12000000).length == 3);        // SRM: fixed 3 whatever the header says
  CHECK(parser_lookup(ParserEngine::Gen9Blitter, 0x12000002).length == 4);            // SRM gen 8: fixed 4
  CHECK(parser_lookup(ParserEngine::IvyBridgeRender, lri(3)).length == 7);
  CHECK(parser_lookup(ParserEngine::IvyBridgeRender, 0x7a000003).length == 5);        // PIPE_CONTROL
  const ParsedCommand row = parser_lookup(ParserEngine::HaswellRender, 0x07000000);
  CHECK(row.row && row.length == 1);                                                   // MI_SET_APPID (in two tables)
  // Default masks: render client 3, sub-client 2 (media) 0xffff, others 0xff.
  CHECK(parser_lookup(ParserEngine::IvyBridgeRender, 0x7300ffff).row == nullptr);
  CHECK(parser_lookup(ParserEngine::IvyBridgeRender, 0x7300ffff).length == 0xffffu + 2);
  CHECK(parser_lookup(ParserEngine::IvyBridgeRender, 0x7801ffff).length == 0xffu + 2);
  CHECK(parser_lookup(ParserEngine::IvyBridgeRender, 0x000000ff).length == 1);        // MI_NOOP row
  CHECK(parser_lookup(ParserEngine::IvyBridgeRender, 0x0f0000ff).length == 0x3fu + 2); // unknown MI command: mask 0x3f
  CHECK(parser_lookup(ParserEngine::IvyBridgeRender, 0x54c00006).length == 0);        // blitter client unknown to render
  CHECK(parser_lookup(ParserEngine::IvyBridgeRender, 0x20000000).length == 0);        // client 1
  // Video: sub-client 2 with opcode 6 0xffff, other sub-client 2 0xfff, other sub-clients 0xff.
  CHECK(parser_lookup(ParserEngine::Gen7Video, 0x7600ffff).length == 0xffffu + 2);
  CHECK(parser_lookup(ParserEngine::Gen7Video, 0x7100ffff).length == 0xfffu + 2);
  CHECK(parser_lookup(ParserEngine::HaswellVideoEnhance, 0x7800ffff).length == 0xffu + 2);
  CHECK(parser_lookup(ParserEngine::Gen7Video, 0x54c00006).length == 0);
  // Blitters: gen 7 MI 0x3f, gen 9 MI 0xff; client 2 0xff; render client unknown.
  CHECK(parser_lookup(ParserEngine::IvyBridgeBlitter, 0x0f0000ff).length == 0x3fu + 2);
  CHECK(parser_lookup(ParserEngine::Gen9Blitter, 0x0f0000ff).length == 0xffu + 2);
  CHECK(parser_lookup(ParserEngine::Gen9Blitter, 0x54c00006).length == 8);
  CHECK(parser_lookup(ParserEngine::IvyBridgeBlitter, 0x7a000003).length == 0);
  CHECK(parser_lookup(ParserEngine::None, 0).length == 0);
}

void test_gen7_render() {
  const std::vector<uint32_t> good = {
      kNoop,
      lri(2), 0x2358, 1, 0x2400, 2,                // whitelisted (RING_TIMESTAMP, MI_PREDICATE_SRC0)
      0x12000001, 0x2310, 0x1000,                  // SRM of IA_VERTICES_COUNT, PPGTT (bit 22 clear)
      0x7a000003, 0x00000000, 0x01000000, 0, 0,    // PIPE_CONTROL: bit 24 without a post-sync op is fine
      0x10000002, 0x1000, 0, 7,                    // MI_STORE_DWORD_IMM, PPGTT
      0x7300ffff - 0xffff + 1, 0, 0,               // media client: default length mask 0xffff -> 3 dwords
      0x15000001, 0x2600, 0x2604,                  // LRR is in no Ivy Bridge table: accepted with the default length
      kBbe,
      0x02800000};                                 // after the end: never looked at
  const Run run = parse(Platform::IvyBridge, ParserEngine::IvyBridgeRender, good);
  CHECK(privileged_shape(run, good));
  CHECK(run.result.offset == 24 && run.result.error() == 0);

  struct Bad {
    std::vector<uint32_t> batch;
    const char* row;
  };
  const Bad bad[] = {
      {{0x01000000, kBbe}, "MI_USER_INTERRUPT"},
      {{kNoop, lri(1), 0x2360, 0, kBbe}, "MI_LOAD_REGISTER_IMM(1)"},                 // not whitelisted
      {{lri(2), 0x2358, 0, 0x7000, 0, kBbe}, "MI_LOAD_REGISTER_IMM(1)"},              // the second register is not
      {{0x12000001, 0x2310 | 0x400000, 0x1000, kBbe}, "MI_STORE_REGISTER_MEM"},       // the register mask keeps bit 22: 0x402310
      {{0x12400001, 0x2310, 0x1000, kBbe}, "MI_STORE_REGISTER_MEM"},                  // the GGTT bit (22)
      {{0x14c00001, 0x2310, 0x1000, kBbe}, "MI_LOAD_REGISTER_MEM"},
      {{0x10400002, 0x1000, 0, 7, kBbe}, "MI_STORE_DWORD_IMM"},
      {{0x7a000003, 0x00800000, 0, 0, 0, kBbe}, "GFX_OP_PIPE_CONTROL(5)"},             // bit 23 forbidden
      {{0x7a000003, 0x00000100, 0, 0, 0, kBbe}, "GFX_OP_PIPE_CONTROL(5)"},             // bit 8 forbidden
      {{0x7a000003, 0x01004000, 0, 0, 0, kBbe}, "GFX_OP_PIPE_CONTROL(5)"},             // bit 24 with a post-sync op
      {{0x7a000003, 0x00204000, 0, 0, 0, kBbe}, "GFX_OP_PIPE_CONTROL(5)"},             // bit 21 with a post-sync op
      {{0x70000004, 0, 0x8, 0, 0, 0, kBbe}, "MEDIA_VFE_STATE"},
      {{0x14000002, 0x1, 0, 0, kBbe}, "MI_REPORT_PERF_COUNT"},
      {{0x18800000, 0x1000, kBbe}, "MI_BATCH_BUFFER_START"},                          // any jump on gen 7
      {{0x0c000000, 0, kBbe}, "MI_SET_CONTEXT"},
  };
  for (const Bad& b : bad) {
    const Run r = parse(Platform::IvyBridge, ParserEngine::IvyBridgeRender, b.batch);
    CHECK(fallback_shape(r, b.batch, kIvbTrampoline));
    CHECK(r.result.command && __builtin_strcmp(r.result.command, b.row) == 0);
    if (!r.result.command || __builtin_strcmp(r.result.command, b.row) != 0)
      printf("  case %s: verdict %d at %u (%s)\n", b.row, static_cast<int>(r.result.verdict), r.result.offset,
             r.result.command ? r.result.command : "-");
  }
  // The fallback stops at the first disallowed command: what follows is the hardware's business (it runs unprivileged).
  const std::vector<uint32_t> later_garbage = {0x01000000, 0x20000000};
  CHECK(fallback_shape(parse(Platform::IvyBridge, ParserEngine::IvyBridgeRender, later_garbage), later_garbage, kIvbTrampoline));
  // A trampoline cannot start a user batch above 4 GiB on gen 7.
  const Run high = parse(Platform::IvyBridge, ParserEngine::IvyBridgeRender, {0x01000000, kBbe}, 0x1'0000'0000ull);
  CHECK(high.result.verdict == ParseVerdict::Invalid && high.shadow[0] == 0x01000000 && high.shadow[2] == kBbe);

  // EINVAL cases.
  const std::vector<uint32_t> invalid[] = {
      {},                                   // empty: no end
      {kNoop, kNoop},                       // no MI_BATCH_BUFFER_END
      {0x54c00006, 0, 0, 0, 0, 0, 0, 0, kBbe},   // blitter client on render
      {0x20000000, kBbe},                   // client 1
      {0x7a000003, 0, 0, kBbe},             // PIPE_CONTROL runs past the batch
      {lri(2), 0x2358, 1, kBbe},            // LRI runs past the batch
  };
  for (const auto& batch : invalid) {
    const Run r = parse(Platform::IvyBridge, ParserEngine::IvyBridgeRender, batch);
    CHECK(r.result.verdict == ParseVerdict::Invalid && r.result.error() == 22);
  }

  // Bad arguments: wrong shadow size, engine of another device, unaligned address, no engine.
  std::vector<uint32_t> batch = {kNoop, kBbe};
  std::vector<uint32_t> shadow(3);
  const auto view = ArrayView<const uint32_t>(batch.data(), batch.size());
  CHECK(parse_batch(make_device(Platform::IvyBridge), ParserEngine::IvyBridgeRender, view, kBatchAddress,
                    ArrayView<uint32_t>(shadow.data(), shadow.size())).verdict == ParseVerdict::Invalid);
  shadow.assign(4, 0);
  CHECK(parse_batch(make_device(Platform::IvyBridge), ParserEngine::HaswellRender, view, kBatchAddress,
                    ArrayView<uint32_t>(shadow.data(), shadow.size())).verdict == ParseVerdict::Invalid);
  CHECK(parse_batch(make_device(Platform::Broadwell), ParserEngine::IvyBridgeRender, view, kBatchAddress,
                    ArrayView<uint32_t>(shadow.data(), shadow.size())).verdict == ParseVerdict::Invalid);
  CHECK(parse_batch(make_device(Platform::IvyBridge), ParserEngine::None, view, kBatchAddress,
                    ArrayView<uint32_t>(shadow.data(), shadow.size())).verdict == ParseVerdict::Invalid);
  CHECK(parse_batch(make_device(Platform::IvyBridge), ParserEngine::IvyBridgeRender, view, kBatchAddress + 2,
                    ArrayView<uint32_t>(shadow.data(), shadow.size())).verdict == ParseVerdict::Invalid);
  CHECK(parse_batch(make_device(Platform::IvyBridge), ParserEngine::IvyBridgeRender, view, kBatchAddress,
                    ArrayView<uint32_t>(shadow.data(), shadow.size())).verdict == ParseVerdict::Privileged);
}

void test_haswell() {
  // HSW_SCRATCH1 (0xb038): only LRI, only with (data & 0xf7ffffff) == 0. HSW_ROW_CHICKEN3 (0xe49c): (data & 0xffbfffbf) == 0.
  const std::vector<uint32_t> good = {lri(2), 0xb038, 0x08000000, 0xe49c, 0x00400040,
                                      0x15000001, 0x2600, 0x2608,   // LRR between GPRs
                                      0x07800000,                   // MI_RS_CONTEXT
                                      kBbe};
  CHECK(privileged_shape(parse(Platform::Haswell, ParserEngine::HaswellRender, good), good));
  const std::vector<uint32_t> bad[] = {
      {lri(1), 0xb038, 0x00000001, kBbe},
      {lri(1), 0xe49c, 0x00000001, kBbe},
      {0x15000001, 0x2600, 0xb038, kBbe},           // LRR into a restricted register
      {0x15000001, 0x2600, 0x7000, kBbe},           // LRR to a register off the list
      {0x14800001, 0xb038, 0x1000, kBbe},           // LRM into a restricted register
      {0x09000000, 0, kBbe},                        // MI_LOAD_SCAN_LINES_INCL
  };
  for (const auto& b : bad) CHECK(fallback_shape(parse(Platform::Haswell, ParserEngine::HaswellRender, b), b, kHswTrampoline));
  // On Ivy Bridge the Haswell rows do not exist: 0xb038 is not whitelisted.
  CHECK(fallback_shape(parse(Platform::IvyBridge, ParserEngine::IvyBridgeRender, good), good, kIvbTrampoline));

  // Video and video enhance: no register is whitelisted; MI_FLUSH_DW conditions.
  const std::vector<uint32_t> video_good = {0x13000001, 0, 0x4, 0x68000000, 0x7600ffff - 0xffff + 2, 0, 0, 0, kBbe};
  CHECK(privileged_shape(parse(Platform::Haswell, ParserEngine::Gen7Video, video_good), video_good));
  CHECK(privileged_shape(parse(Platform::Haswell, ParserEngine::HaswellVideoEnhance, {0x13000001, 0, 0, kBbe}),
                         {0x13000001, 0, 0, kBbe}));
  const std::vector<uint32_t> video_bad[] = {
      {0x13004001, 0x4, 0, kBbe},       // post-sync op with dword 1 bit 2 (GGTT store)
      {0x13204001, 0x0, 0, kBbe},       // post-sync op with bit 21
      {0x13000101, 0, 0, kBbe},         // bit 8
      {0x12000001, 0x2358, 0, kBbe},    // SRM: no register on the video whitelist
  };
  for (const auto& b : video_bad) {
    CHECK(fallback_shape(parse(Platform::Haswell, ParserEngine::Gen7Video, b), b, kHswTrampoline));
    CHECK(fallback_shape(parse(Platform::Haswell, ParserEngine::HaswellVideoEnhance, b), b, kHswTrampoline));
  }

  // Blitters.
  const std::vector<uint32_t> blit = {0x54c00006, 0, 0, 0, 0, 0, 0, 0, lri(1), 0x22200, 0, kBbe};
  CHECK(privileged_shape(parse(Platform::Haswell, ParserEngine::HaswellBlitter, blit), blit));
  CHECK(privileged_shape(parse(Platform::IvyBridge, ParserEngine::IvyBridgeBlitter, blit), blit));
  const std::vector<uint32_t> scan = {0x09000000, 0, kBbe};
  CHECK(fallback_shape(parse(Platform::Haswell, ParserEngine::HaswellBlitter, scan), scan, kHswTrampoline));
  CHECK(privileged_shape(parse(Platform::IvyBridge, ParserEngine::IvyBridgeBlitter, scan), scan));   // not in the Ivy Bridge tables
  CHECK(parse(Platform::IvyBridge, ParserEngine::IvyBridgeBlitter, {0x7a000003, 0, 0, 0, 0, kBbe}).result.verdict ==
        ParseVerdict::Invalid);
}

void test_gen9_blitter() {
  const std::vector<uint32_t> good = {
      0x04000000,                        // MI_ARB_ON_OFF: allowed here
      0x54c00006, 0, 0, 0, 0, 0, 0, 0,   // XY blit: default mask
      lri(1), 0x22200, 0,
      0x12000002, 0x223a8, 0x1000, 0,    // SRM gen 8 of the context timestamp
      0x15000001, 0x22600, 0x22608,
      kBbe};
  Run run = parse(Platform::Skylake, ParserEngine::Gen9Blitter, good);
  CHECK(run.result.verdict == ParseVerdict::Unprivileged && run.result.error() == 0);
  for (size_t i = 0; i < good.size(); ++i) CHECK(run.shadow[i] == good[i]);

  const std::vector<uint32_t> denied[] = {
      {lri(1), 0x2600, 0, kBbe},                      // the render GPR is not on the blitter list
      {0x12000002, 0x2310, 0x1000, 0, kBbe},
      {0x15000001, 0x22600, 0xb038, kBbe},
  };
  for (const auto& b : denied) {
    const Run r = parse(Platform::Skylake, ParserEngine::Gen9Blitter, b);
    CHECK(r.result.verdict == ParseVerdict::Denied && r.result.error() == 13);
  }
  CHECK(parse(Platform::KabyLake, ParserEngine::Gen9Blitter, {0x7a000003, 0, 0, 0, 0, kBbe}).result.error() == 22);

  // Jumps: to itself, back to a passed boundary; not forward, not mid-command, not outside, not the 2-dword or GGTT form.
  const uint32_t lo = static_cast<uint32_t>(kBatchAddress);
  CHECK(parse(Platform::Skylake, ParserEngine::Gen9Blitter, {kNoop, 0x18800101, lo + 4, 0}).result.verdict == ParseVerdict::Unprivileged);
  CHECK(parse(Platform::Skylake, ParserEngine::Gen9Blitter, {kNoop, lri(1), 0x22200, 0, 0x18800101, lo + 4, 0}).result.verdict ==
        ParseVerdict::Unprivileged);
  CHECK(parse(Platform::Skylake, ParserEngine::Gen9Blitter, {kNoop, lri(1), 0x22200, 0, 0x18800101, lo, 0}).result.verdict ==
        ParseVerdict::Unprivileged);
  const std::vector<uint32_t> bad_jumps[] = {
      {kNoop, lri(1), 0x22200, 0, 0x18800101, lo + 8, 0},     // into the LRI's register dword
      {kNoop, 0x18800101, lo + 16, 0, kNoop, kBbe},            // forward
      {kNoop, 0x18800101, lo - 4, 0},                          // before the batch
      {kNoop, 0x18800101, lo + 0x1000, 0},                     // past the batch
      {kNoop, 0x18800101, lo + 4, 1},                          // high dword: elsewhere
      {kNoop, 0x18800101, lo + 6, 0},                          // not dword aligned
      {kNoop, 0x18800000, lo + 4, kBbe},                       // 2-dword form
      {kNoop, 0x18800001, lo + 4, 0},                          // GGTT (bit 8 clear)
  };
  for (const auto& b : bad_jumps) CHECK(parse(Platform::Skylake, ParserEngine::Gen9Blitter, b).result.verdict == ParseVerdict::Invalid);
  // With the shadow elsewhere, an allowed jump is rewritten to the same offset in the shadow (above 4 GiB here: both dwords).
  {
    const std::vector<uint32_t> b = {kNoop, lri(1), 0x22200, 0, 0x18800101, lo + 4, 0};
    std::vector<uint32_t> sh(b.size(), 0);
    const uint64_t shadow_address = 0x1'2345'0000ull;
    CHECK(parse_batch(make_device(Platform::Skylake), ParserEngine::Gen9Blitter, ArrayView<const uint32_t>(b.data(), b.size()),
                      kBatchAddress, ArrayView<uint32_t>(sh.data(), sh.size()), shadow_address)
              .verdict == ParseVerdict::Unprivileged);
    CHECK(sh[5] == static_cast<uint32_t>(shadow_address + 4) && sh[6] == 1 && sh[4] == 0x18800101 && sh[1] == lri(1));
  }
  // A jump with the shadow larger than the batch (the caller's page-rounded copy).
  std::vector<uint32_t> batch = {kNoop, kBbe};
  std::vector<uint32_t> shadow(16, 0);
  CHECK(parse_batch(make_device(Platform::Skylake), ParserEngine::Gen9Blitter, ArrayView<const uint32_t>(batch.data(), 2), kBatchAddress,
                    ArrayView<uint32_t>(shadow.data(), shadow.size())).verdict == ParseVerdict::Unprivileged);
  CHECK(parse_batch(make_device(Platform::Skylake), ParserEngine::Gen9Blitter, ArrayView<const uint32_t>(batch.data(), 2), kBatchAddress,
                    ArrayView<uint32_t>(shadow.data(), 1)).verdict == ParseVerdict::Invalid);
}

// Every truncated prefix and every single-bit flip of valid batches: no crash, no read outside the views (ASan), and the shape of the
// shadow always matches the verdict.
void test_truncation_and_flips() {
  struct Case {
    Platform platform;
    ParserEngine engine;
    std::vector<uint32_t> batch;
  };
  const Case cases[] = {
      {Platform::Haswell, ParserEngine::HaswellRender,
       {kNoop, lri(2), 0xb038, 0x08000000, 0x2358, 1, 0x7a000003, 0, 0x01000000, 0, 0, 0x15000001, 0x2600, 0x2608, kBbe}},
      {Platform::IvyBridge, ParserEngine::Gen7Video, {0x13000001, 0, 0x4, 0x68000000, 0x10000002, 0x1000, 0, 7, kBbe}},
      {Platform::Skylake, ParserEngine::Gen9Blitter,
       {kNoop, lri(1), 0x22200, 0, 0x12000002, 0x223a8, 0x1000, 0, 0x18800101, static_cast<uint32_t>(kBatchAddress) + 4, 0}},
  };
  for (const Case& c : cases) {
    const bool gen9 = c.engine == ParserEngine::Gen9Blitter;
    const Run whole = parse(c.platform, c.engine, c.batch);
    CHECK(whole.result.verdict == (gen9 ? ParseVerdict::Unprivileged : ParseVerdict::Privileged));
    for (size_t length = 0; length < c.batch.size(); ++length) {
      const std::vector<uint32_t> prefix(c.batch.begin(), c.batch.begin() + static_cast<long>(length));
      const Run r = parse(c.platform, c.engine, prefix);
      CHECK(r.result.verdict == ParseVerdict::Invalid);
    }
    for (size_t dword = 0; dword < c.batch.size(); ++dword) {
      for (uint32_t bit = 0; bit < 32; ++bit) {
        std::vector<uint32_t> flipped = c.batch;
        flipped[dword] ^= 1u << bit;
        const Run r = parse(c.platform, c.engine, flipped);
        switch (r.result.verdict) {
          case ParseVerdict::Privileged:
            CHECK(!gen9 && privileged_shape(r, flipped));
            break;
          case ParseVerdict::Unprivileged:
            if (gen9) {
              for (size_t i = 0; i < flipped.size(); ++i) CHECK(r.shadow[i] == flipped[i]);
            } else {
              CHECK(fallback_shape(r, flipped, c.platform == Platform::Haswell ? kHswTrampoline : kIvbTrampoline));
            }
            break;
          case ParseVerdict::Invalid:
          case ParseVerdict::Denied:
            CHECK(r.result.error() != 0);
            CHECK(r.result.verdict != ParseVerdict::Denied || gen9);
            break;
        }
      }
    }
  }
  // Specific flips that break a checked rule are refused.
  std::vector<uint32_t> hsw = {lri(1), 0xb038, 0x08000000, kBbe};
  hsw[2] ^= 1u;   // a forbidden bit of HSW_SCRATCH1
  CHECK(parse(Platform::Haswell, ParserEngine::HaswellRender, hsw).result.verdict == ParseVerdict::Unprivileged);
  std::vector<uint32_t> skl = {lri(1), 0x22200, 0, kBbe};
  skl[1] ^= 1u << 12;   // 0x23200: not on the list
  CHECK(parse(Platform::Skylake, ParserEngine::Gen9Blitter, skl).result.verdict == ParseVerdict::Denied);
}

void test_threads() {
  // The parser keeps no state: several threads parse different batches at once and each gets its own verdict.
  struct Shared {
    int failures = 0;
  } shared;
  std::vector<std::thread> threads;
  for (uint32_t index = 0; index < 8; ++index) {
    threads.emplace_back([&shared, index] {
      for (int round = 0; round < 200; ++round) {
        const bool bad = ((index + static_cast<uint32_t>(round)) & 1u) != 0;
        const std::vector<uint32_t> batch = {lri(1), bad ? 0x2360u : 0x2358u, 0, kBbe};
        const Run r = parse(Platform::IvyBridge, ParserEngine::IvyBridgeRender, batch);
        const bool ok = bad ? fallback_shape(r, batch, kIvbTrampoline) : privileged_shape(r, batch);
        if (!ok) __atomic_fetch_add(&shared.failures, 1, __ATOMIC_RELAXED);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(shared.failures == 0);
}

}  // namespace

int main() {
  test_engines();
  test_lookup();
  test_gen7_render();
  test_haswell();
  test_gen9_blitter();
  test_truncation_and_flips();
  test_threads();
  if (g_failed) {
    printf("IntelMemCommandParserTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemCommandParserTest: all passed\n");
  return 0;
}
