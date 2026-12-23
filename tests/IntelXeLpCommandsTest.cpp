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

// The command sequences of docs/Hardware/Intel/Gen12XeLP.md sections 6.5, 9.4, 10.5, 10.6 and 13.2. Every expected dword is worked out
// by hand from the document's encodings (10.1, the Commands companion) in this file, not taken from the unit's constants.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpCommands.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

struct Buffer {
  explicit Buffer(uint32_t dwords = 512) : storage(dwords, 0xCCCCCCCCu), writer(ArrayView<uint32_t>(storage.data(), storage.size())) {}
  std::vector<uint32_t> got() const { return std::vector<uint32_t>(storage.begin(), storage.begin() + static_cast<long>(writer.count())); }
  std::vector<uint32_t> storage;
  IntelMemCommandWriter writer;
};

bool same(const std::vector<uint32_t>& got, const std::vector<uint32_t>& want) {
  if (got == want) return true;
  fprintf(stderr, "  got %zu dwords, want %zu\n", got.size(), want.size());
  for (size_t i = 0; i < got.size() || i < want.size(); ++i) {
    const uint32_t g = i < got.size() ? got[i] : 0xFFFFFFFF, w = i < want.size() ? want[i] : 0xFFFFFFFF;
    if (g != w) fprintf(stderr, "  [%zu] got %08x want %08x\n", i, g, w);
  }
  return false;
}

// Every shorter space: NoSpace and not a dword of the sequence written.
template <typename Emit>
void check_no_space(uint32_t needed, Emit emit) {
  for (uint32_t n = 0; n < needed; ++n) {
    Buffer b(n);
    const MemStatus st = emit(b.writer);
    CHECK(st == MemStatus::NoSpace);
    for (uint32_t i = 0; i < n; ++i) CHECK(b.storage[i] == 0xCCCCCCCCu);
  }
}

// Hand-built pieces (10.1): PIPE_CONTROL header 0x7a000004 (dword 0 bit 9 HDC flush), MI_LOAD_REGISTER_IMM 0x11000000 | (2n - 1), MI_SEMAPHORE_WAIT
// register poll 0x0e000003 | 1 << 16 | 1 << 15 | 4 << 12 = 0x0e01c003.
constexpr uint32_t kPoll = 0x0e01c003;
constexpr uint32_t kFlushFlags = (1u << 28) | (1u << 12) | (1u << 0) | (1u << 13) | (1u << 5) | (1u << 7) | (1u << 21) | (1u << 14) | (1u << 20);
constexpr uint32_t kInvalidateFlags = (1u << 29) | (1u << 18) | (1u << 11) | (1u << 10) | (1u << 4) | (1u << 3) | (1u << 2) | (1u << 21) | (1u << 14) |
                                      (1u << 20);

}  // namespace

static void test_register_commands() {
  // LRI: bit 19 relative, bit 17 remap, bit 12 posted, length 2n - 1.
  {
    Buffer b;
    const RegisterWrite w[] = {{0x244, 0x00090009}, {0x034, 0}};
    XeLpRegisterAccess a;
    a.engine_relative = true;
    a.in_context_image = true;
    CHECK(emit_lri(b.writer, ArrayView<const RegisterWrite>(w, 2), a, true) == MemStatus::Ok);
    CHECK(same(b.got(), {0x11081003, 0x244, 0x00090009, 0x034, 0}));
    // The context image of 10.2 starts with 0x11081019 (13 registers, relative, posted).
    CHECK(lri_header(13, a, true) == 0x11081019 && lri_header(9, a, true) == 0x11081011 && lri_header(1, a, false) == 0x11080001);
    // Inside an image a relative offset is limited to bits 11:2.
    const RegisterWrite far[] = {{0x1000, 0}};
    CHECK(emit_lri(b.writer, ArrayView<const RegisterWrite>(far, 1), a) == MemStatus::BadArgument);
    a.in_context_image = false;
    CHECK(emit_lri(b.writer, ArrayView<const RegisterWrite>(far, 1), a) == MemStatus::Ok);
    // 6.5 example: 0x2000 relative on the render engine. The offset field is bits 22:2.
    XeLpRegisterAccess remap;
    remap.remap = true;
    Buffer c;
    CHECK(emit_lri(c.writer, 0x4218, 1, remap) == MemStatus::Ok && same(c.got(), {0x11020001, 0x4218, 1}));
    CHECK(emit_lri(c.writer, 0x800000, 1) == MemStatus::BadArgument);
    CHECK(emit_lri(c.writer, 0x4002, 1) == MemStatus::BadArgument);
    CHECK(emit_lri(c.writer, ArrayView<const RegisterWrite>()) == MemStatus::BadArgument);
    std::vector<RegisterWrite> many(129, RegisterWrite{0x2000, 0});
    Buffer big(1024);
    CHECK(emit_lri(big.writer, ArrayView<const RegisterWrite>(many.data(), 129)) == MemStatus::BadArgument);
    CHECK(emit_lri(big.writer, ArrayView<const RegisterWrite>(many.data(), 128)) == MemStatus::Ok && big.storage[0] == 0x110000FF);
  }
  // LRM 0x14800002, SRM 0x12000002 (bit 22 GGTT, 19 relative, 17 remap); LRR 0x15000001 with 18/16 source, 19/17 destination.
  {
    Buffer b;
    XeLpRegisterAccess rel;
    rel.engine_relative = true;
    CHECK(emit_lrm(b.writer, 0x600, 0x12345678ABCull, true, rel) == MemStatus::Ok);
    CHECK(emit_srm(b.writer, 0x358, 0x1000, false) == MemStatus::Ok);
    XeLpRegisterAccess src_remap;
    src_remap.remap = true;
    CHECK(emit_lrr(b.writer, 0x600, 0x3a8, src_remap, rel) == MemStatus::Ok);
    CHECK(emit_lrr(b.writer, 0x600, 0x3a8, rel, src_remap) == MemStatus::Ok);
    CHECK(same(b.got(), {0x14c80002, 0x600, 0x45678ABC, 0x123, 0x12000002, 0x358, 0x1000, 0, 0x15090001, 0x600, 0x3a8, 0x15060001, 0x600, 0x3a8}));
    CHECK(emit_lrm(b.writer, 0x600, 0x1002, true) == MemStatus::BadArgument);
    CHECK(emit_lrm(b.writer, 0x600, 1ull << 48, true) == MemStatus::BadArgument);
  }
  // PIPE_CONTROL: dword 0 only takes the HDC flush; store-data-index addresses are not GGTT.
  {
    Buffer b;
    CHECK(emit_pipe_control(b.writer, 1u << 9, 1u << 20) == MemStatus::Ok && same(b.got(), {0x7a000204, 1u << 20, 0, 0, 0, 0}));
    CHECK(emit_pipe_control(b.writer, 1u << 10, 0) == MemStatus::BadArgument);
    CHECK(emit_pipe_control(b.writer, 0, 1u << 14, 0xd4) == MemStatus::BadArgument);              // post-sync, not 8-byte aligned
    CHECK(emit_pipe_control(b.writer, 0, (1u << 14) | (1u << 21), 0xd0, 0, true) == MemStatus::BadArgument);
    CHECK(emit_pipe_control(b.writer, 0, 1u << 24) == MemStatus::BadArgument);                     // the GGTT bit is the encoder's
  }
}

static void test_aux_commands() {
  XeLpAuxRegisters r;
  CHECK(aux_registers(EngineClass::Render, 0, &r) && r.base == 0x4200 && r.invalidate == 0x4208);
  CHECK(aux_registers(EngineClass::Video, 0, &r) && r.base == 0x4210 && r.invalidate == 0x4218);
  CHECK(aux_registers(EngineClass::Video, 2, &r) && r.base == 0x4290 && r.invalidate == 0x4298);
  CHECK(aux_registers(EngineClass::VideoEnhance, 0, &r) && r.base == 0x4230 && r.invalidate == 0x4238);
  CHECK(aux_registers(EngineClass::Copy, 0, &r) && r.base == 0 && r.invalidate == 0x4248);
  CHECK(!aux_registers(EngineClass::Video, 1, &r) && !aux_registers(EngineClass::VideoEnhance, 1, &r) && !aux_registers(EngineClass::Compute, 0, &r));
  // Base: 2-register LRI, low then high; 32 KiB alignment.
  {
    Buffer b;
    CHECK(emit_aux_table_base(b.writer, EngineClass::Render, 0, 0x8000ABCD8000ull) == MemStatus::Ok);
    CHECK(same(b.got(), {0x11000003, 0x4200, 0xABCD8000, 0x4204, 0x8000}));
    CHECK(emit_aux_table_base(b.writer, EngineClass::Render, 0, 0x8000ABCD4000ull) == MemStatus::BadArgument);
    CHECK(emit_aux_table_base(b.writer, EngineClass::Copy, 0, 0x8000) == MemStatus::Unsupported);
    Buffer v;
    CHECK(emit_aux_table_base_any_video(v.writer, 0x10000) == MemStatus::Ok);
    CHECK(same(v.got(), {0x11000007, 0x4210, 0x10000, 0x4214, 0, 0x4290, 0x10000, 0x4294, 0}));
  }
  // Invalidation: LRI (remap) of 1, then the register poll equal to 0.
  {
    Buffer b;
    CHECK(emit_aux_invalidate(b.writer, EngineClass::Video, 2, true) == MemStatus::Ok);
    CHECK(same(b.got(), {0x11020001, 0x4298, 1, kPoll, 0, 0x4298, 0, 0}));
    check_no_space(8, [](IntelMemCommandWriter& w) { return emit_aux_invalidate(w, EngineClass::Render, 0, true); });
  }
  // From a render batch (9.4 steps 1 to 3), and the compute variant.
  {
    Buffer b;
    CHECK(emit_render_aux_table_invalidate(b.writer, false) == MemStatus::Ok);
    const uint32_t flags = (1u << 5) | (1u << 27) | (1u << 20) | (1u << 12) | (1u << 0) | (1u << 13);
    CHECK(same(b.got(), {0x7a000004, flags, 0, 0, 0, 0, 0x11000001, 0x4208, 1, kPoll, 0, 0x4208, 0, 0}));
    Buffer c;
    CHECK(emit_render_aux_table_invalidate(c.writer, true) == MemStatus::Ok && c.storage[1] == ((1u << 5) | (1u << 27) | (1u << 20)));
    check_no_space(14, [](IntelMemCommandWriter& w) { return emit_render_aux_table_invalidate(w, false); });
  }
}

static void test_flushes() {
  // Render invalidate (10.5 steps 0 to 4).
  {
    Buffer b;
    CHECK(emit_render_invalidate(b.writer, false) == MemStatus::Ok);
    CHECK(same(b.got(), {0x7a000204, kFlushFlags, 0xd0, 0, 0, 0,                 // 0. flush, no L3 fabric flush
                         0x02800101,                                               // 1. pre-parser off
                         0x7a000004, kInvalidateFlags, 0xd0, 0, 0, 0,              // 2.
                         0x11020001, 0x4208, 1, kPoll, 0, 0x4208, 0, 0,            // 3.
                         0x02800100}));                                            // 4.
    Buffer l3;
    CHECK(emit_render_invalidate(l3.writer, true) == MemStatus::Ok && l3.storage[1] == (kFlushFlags | (1u << 27)));
    check_no_space(22, [](IntelMemCommandWriter& w) { return emit_render_invalidate(w, false); });
    Buffer f;
    CHECK(emit_render_flush(f.writer) == MemStatus::Ok && same(f.got(), {0x7a000204, kFlushFlags | (1u << 27), 0xd0, 0, 0, 0}));
  }
  // Other engines: MI_FLUSH_DW 0x13000002 | store index (21) | post-sync dword (14), address 0xd0, data 0.
  {
    Buffer b;
    CHECK(emit_engine_flush(b.writer, EngineClass::Copy, 0, false) == MemStatus::Ok);
    CHECK(same(b.got(), {0x13204002, 0xd0, 0, 0}));
    Buffer v;
    CHECK(emit_engine_flush(v.writer, EngineClass::Video, 0, false) == MemStatus::Ok && same(v.got(), {0x13204082, 0xd0, 0, 0}));
    Buffer bi;
    CHECK(emit_engine_flush(bi.writer, EngineClass::Copy, 0, true) == MemStatus::Ok);
    CHECK(same(bi.got(), {0x02800101, 0x13254002, 0xd0, 0, 0, 0x11020001, 0x4248, 1, kPoll, 0, 0x4248, 0, 0, 0x02800100}));
    Buffer vi;
    CHECK(emit_engine_flush(vi.writer, EngineClass::Video, 2, true) == MemStatus::Ok);
    CHECK(same(vi.got(), {0x02800101, 0x13244082, 0xd0, 0, 0, 0x11020001, 0x4298, 1, kPoll, 0, 0x4298, 0, 0, 0x02800100}));
    Buffer ve;
    CHECK(emit_engine_flush(ve.writer, EngineClass::VideoEnhance, 0, true) == MemStatus::Ok && ve.storage[1] == 0x13244002 && ve.storage[6] == 0x4238);
    CHECK(emit_engine_flush(ve.writer, EngineClass::Render, 0, true) == MemStatus::BadArgument);
    CHECK(emit_engine_flush(ve.writer, EngineClass::Video, 1, true) == MemStatus::BadArgument);
    check_no_space(14, [](IntelMemCommandWriter& w) { return emit_engine_flush(w, EngineClass::Copy, 0, true); });
  }
}

static void test_request() {
  XeLpRequest r;
  r.engine = EngineClass::Render;
  r.batch = 0x7fff00001000ull;
  r.sequence = 42;
  r.sequence_address = 0x10100;   // dword 0x40 of a status page at 0x10000
  r.preempt_address = 0x100c8;    // dword 0x32
  {
    Buffer b;
    CHECK(emit_request(b.writer, r) == MemStatus::Ok);
    std::vector<uint32_t> want = {0x10400002, 0x10100, 0, 41, 0, 0x02800000};   // start marker
    const std::vector<uint32_t> inval = {0x7a000204, kFlushFlags, 0xd0, 0, 0, 0, 0x02800101, 0x7a000004, kInvalidateFlags, 0xd0, 0, 0, 0,
                                         0x11020001, 0x4208, 1, kPoll, 0, 0x4208, 0, 0, 0x02800100};
    want.insert(want.end(), inval.begin(), inval.end());
    const std::vector<uint32_t> rest = {
        0x04000001, 0x18800101, 0x00001000, 0x7fff, 0x04000000, 0,   // the batch
        0x7a000204, (1u << 20) | (1u << 18) | (1u << 28) | (1u << 12) | (1u << 0) | (1u << 5) | (1u << 7) | (1u << 27) | (1u << 13), 0, 0, 0, 0,
        0x7a000004, (1u << 7) | (1u << 20) | (1u << 14) | (1u << 24), 0x10100, 0, 42, 0,
        0x01000000, 0x04000001,                                           // user interrupt, arbitration on
        0x02800000, 0x0e000003 | (1u << 22) | (1u << 15) | (4u << 12), 0, 0x100c8, 0, 0,   // preemption busy-wait
        0x02800000, 0};
    want.insert(want.end(), rest.begin(), rest.end());
    CHECK(same(b.got(), want));
    CHECK(request_dwords(r) == want.size() && want.size() % 2 == 0);
    check_no_space(request_dwords(r), [&](IntelMemCommandWriter& w) { return emit_request(w, r); });
  }
  // The blitter without the busy-wait, privileged batch: MI_FLUSH_DW and MI_STORE_DWORD_IMM in place of the two PIPE_CONTROLs.
  {
    XeLpRequest c = r;
    c.engine = EngineClass::Copy;
    c.user_batch = false;
    c.invalidate = false;
    c.preempt_busy_wait = false;
    Buffer b;
    CHECK(emit_request(b.writer, c) == MemStatus::Ok);
    CHECK(same(b.got(), {0x10400002, 0x10100, 0, 41, 0, 0x02800000, 0x04000001, 0x18800001, 0x00001000, 0x7fff, 0x04000000, 0,
                         0x13204002, 0xd0, 0, 0, 0x10400002, 0x10100, 0, 42, 0x01000000, 0x04000001, 0x02800000, 0}));
    CHECK(request_dwords(c) == 24);
    c.invalidate = true;
    Buffer i;
    CHECK(emit_request(i.writer, c) == MemStatus::Ok && i.writer.count() == request_dwords(c) && i.writer.count() % 2 == 0);
  }
  // Refusals.
  XeLpRequest bad = r;
  bad.sequence = 0;
  Buffer b;
  CHECK(emit_request(b.writer, bad) == MemStatus::BadArgument);
  bad = r;
  bad.sequence_address = 0x10104;
  CHECK(emit_request(b.writer, bad) == MemStatus::BadArgument);
  bad = r;
  bad.preempt_address = 0;
  CHECK(emit_request(b.writer, bad) == MemStatus::BadArgument);
  bad = r;
  bad.engine = EngineClass::Video;
  bad.instance = 1;
  CHECK(emit_request(b.writer, bad) == MemStatus::BadArgument);
  bad = r;
  bad.batch = 0x1002;
  CHECK(emit_request(b.writer, bad) == MemStatus::BadArgument);
  CHECK(b.writer.count() == 0);
}

static void test_indirect_context() {
  XeLpIndirectContext c;
  c.engine = EngineClass::Render;
  c.register_state = 0x200000 + 4096;
  const uint32_t rs = 0x201000;
  {
    Buffer b;
    uint32_t bytes = 0;
    CHECK(emit_indirect_context(b.writer, c, &bytes) == MemStatus::Ok);
    std::vector<uint32_t> want = {
        0x14c80002, 0x600, rs + 0x23 * 4, 0,   // 1. GPR0 <- CTX_TIMESTAMP slot
        0x150c0001, 0x600, 0x3a8, 0x150c0001, 0x600, 0x3a8,
        0x14c80002, 0x600, rs + 0xb7 * 4, 0, 0x150c0001, 0x600, 0x84,   // 2. CMD_BUF_CCTL
        0x14c80002, 0x600, rs + 0x75 * 4, 0,   // 3. GPR0 back
        0x11020001, 0x4208, 1, kPoll, 0, 0x4208, 0, 0,   // 4.
        0x11000001, 0x20d8, 0x00400040};       // 5. Wa_18022495364
    while (want.size() % 16) want.push_back(0);   // 6.
    CHECK(same(b.got(), want));
    CHECK(bytes == want.size() * 4 && bytes % 64 == 0);
    uint32_t v = 0;
    CHECK(indirect_ctx_value(0x203000, bytes, &v) == MemStatus::Ok && v == (0x203000u | (bytes / 64)));
  }
  // Video decode box 2: steps 1, 3, 4 and 6 with its own register.
  {
    XeLpIndirectContext v = c;
    v.engine = EngineClass::Video;
    v.instance = 2;
    Buffer b;
    uint32_t bytes = 0;
    CHECK(emit_indirect_context(b.writer, v, &bytes) == MemStatus::Ok);
    std::vector<uint32_t> want = {0x14c80002, 0x600, rs + 0x23 * 4, 0, 0x150c0001, 0x600, 0x3a8, 0x150c0001, 0x600, 0x3a8,
                                  0x14c80002, 0x600, rs + 0x75 * 4, 0, 0x11020001, 0x4298, 1, kPoll, 0, 0x4298, 0, 0};
    while (want.size() % 16) want.push_back(0);
    CHECK(same(b.got(), want) && bytes == 128);
    check_no_space(32, [&](IntelMemCommandWriter& w) {
      uint32_t n = 0;
      return emit_indirect_context(w, v, &n);
    });
  }
  uint32_t v = 0, bytes = 0;
  CHECK(indirect_ctx_value(0x203020, 64, &v) == MemStatus::BadArgument);
  CHECK(indirect_ctx_value(0x203000, 0, &v) == MemStatus::BadArgument);
  CHECK(indirect_ctx_value(0x203000, 64 * 64, &v) == MemStatus::BadArgument);
  CHECK(indirect_ctx_value(0x203000, 63 * 64, &v) == MemStatus::Ok && v == (0x203000u | 63));
  Buffer b;
  XeLpIndirectContext bad = c;
  bad.register_state = 0x201002;
  CHECK(emit_indirect_context(b.writer, bad, &bytes) == MemStatus::BadArgument);
  bad = c;
  bad.engine = EngineClass::Compute;
  CHECK(emit_indirect_context(b.writer, bad, &bytes) == MemStatus::BadArgument);
}

static void test_watchdog() {
  CHECK(watchdog_threshold_ms(WatchdogWorkload::Decode, 1920, 1080) == 10);
  CHECK(watchdog_threshold_ms(WatchdogWorkload::Decode, 3840, 2160) == 20);
  CHECK(watchdog_threshold_ms(WatchdogWorkload::Decode, 7680, 4320) == 60);
  CHECK(watchdog_threshold_ms(WatchdogWorkload::Encode, 1280, 720) == 50);
  CHECK(watchdog_threshold_ms(WatchdogWorkload::Encode, 1920, 1080) == 100);
  CHECK(watchdog_threshold_ms(WatchdogWorkload::Encode, 3840, 2160) == 500);
  CHECK(watchdog_threshold_ms(WatchdogWorkload::Encode, 8192, 8192) == 2000);
  uint32_t counts = 0;
  CHECK(watchdog_counts(10, kWatchdogCountsPerMs, &counts) == MemStatus::Ok && counts == 192000);
  CHECK(watchdog_counts(0xFFFFFFFFu, 2, &counts) == MemStatus::BadArgument);
  Buffer b;
  CHECK(emit_watchdog_start(b.writer, 0x1d0000, 192000) == MemStatus::Ok);
  CHECK(emit_watchdog_stop(b.writer, 0x1d0000) == MemStatus::Ok);
  CHECK(same(b.got(), {0x11000005, 0x1d0178, 1, 0x1d017c, 192000, 0x1d0178, 0, 0x11000001, 0x1d0178, 1}));
  CHECK(emit_watchdog_start(b.writer, 0x1d0010, 1) == MemStatus::BadArgument);
  CHECK(emit_watchdog_stop(b.writer, 0) == MemStatus::BadArgument);
}

static void test_force_wakeup() {
  Buffer b;
  CHECK(emit_decode_force_wakeup(b.writer, EngineClass::Video, XeLpDecodeCodec::Avc) == MemStatus::Ok);
  CHECK(emit_decode_force_wakeup(b.writer, EngineClass::Video, XeLpDecodeCodec::Vp9) == MemStatus::Ok);
  CHECK(emit_force_wakeup(b.writer, EngineClass::Video, XeLpMediaWell::Mfx, false) == MemStatus::Ok);
  CHECK(same(b.got(), {0x0e800000, 0x02000200, 0x0e800000, 0x01000100, 0x0e800000, 0x02000000}));
  CHECK(decode_codec_well(XeLpDecodeCodec::Hevc) == XeLpMediaWell::Hevc);
  CHECK(decode_codec_well(XeLpDecodeCodec::Jpeg) == XeLpMediaWell::Mfx);
  CHECK(decode_codec_well(XeLpDecodeCodec::Mpeg2) == XeLpMediaWell::Mfx);
  CHECK(decode_codec_well(XeLpDecodeCodec::Vc1) == XeLpMediaWell::Mfx);
  CHECK(decode_codec_well(XeLpDecodeCodec::Vp8) == XeLpMediaWell::Mfx);
  CHECK(emit_force_wakeup(b.writer, EngineClass::Render, XeLpMediaWell::Mfx, true) == MemStatus::BadArgument);
  CHECK(emit_force_wakeup(b.writer, EngineClass::VideoEnhance, XeLpMediaWell::Hevc, true) == MemStatus::BadArgument);
  // No room for the second dword: nothing written.
  uint32_t one[1] = {0xdeadbeef};
  IntelMemCommandWriter small(ArrayView<uint32_t>(one, 1));
  CHECK(emit_force_wakeup(small, EngineClass::Video, XeLpMediaWell::Hevc, true) == MemStatus::NoSpace);
  CHECK(small.count() == 0 && one[0] == 0xdeadbeef);
}

int main() {
  test_register_commands();
  test_aux_commands();
  test_flushes();
  test_request();
  test_indirect_context();
  test_watchdog();
  test_force_wakeup();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpCommandsTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelXeLpCommandsTest: all passed\n");
  return 0;
}
