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

// DSB, flip queues and DPT (document 10.1, 10.2, 9.3, 12.16.2): every instruction's encoding checked by hand against the table of 10.1,
// padding, poll and non-posted preludes, the GOSUB placement of Wa_16024917128, overflows and bad arguments; the engine start order,
// the 1 ms wait with HALT, error bits, a dead device; flip-queue timing, enable, entries for versions 20 and 30 in pipe DMC memory, the
// atomic tails, a full queue, preempt time-outs, disable, Wa_18034343758; DPT layouts with and without the power-of-two remap,
// PTE filling with padding, PLANE_SURF, table alignment and the DPT enable bits.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDpt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklFlipQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.release = release;
  info.pipe_mask = 0xF;
  info.transcoder_mask = 0x0F;
  info.has_dmc = true;
  for (uint8_t& n : info.planes_per_pipe) n = 5;
  info.stepping.letter = 'C';
  return info;
}

// A 64-byte aligned memory block standing in for a GGTT-mapped buffer.
struct Memory {
  alignas(64) uint8_t bytes[1024] = {};
  DsbMemory view(uint32_t size = 1024, uint64_t ggtt = 0x10000) { return DsbMemory{ByteView(bytes, size), ggtt}; }
  uint32_t dword(uint32_t index) const {
    const uint8_t* p = bytes + index * 4;
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
  }
};

void test_buffer_encoding() {
  const DisplayInfo tgl = info_of(Platform::TigerLake, 12);
  Memory m;
  DsbBuffer b(tgl, 1, 2, m.view());
  CHECK(b.ok() && b.head() == 0x10000 && b.used_bytes() == 0);
  b.write(0x70180, 0x12345678);
  CHECK(m.dword(0) == 0x12345678 && m.dword(1) == ((0x1u << 24) | (0xFu << 20) | 0x70180));
  b.write_bytes(0x70184, 0x3, 0xBEEF);
  CHECK(m.dword(2) == 0xBEEF && m.dword(3) == ((0x1u << 24) | (0x3u << 20) | 0x70184));
  b.wait_us(10);
  CHECK(m.dword(4) == 11 && m.dword(5) == 0x02000000u);
  b.wait_vblanks(2);
  CHECK(m.dword(6) == 2 && m.dword(7) == 0x04000000u);
  b.wait_scanline_in(100, 0xFFFFF);   // upper spans both dwords
  const uint64_t window = 100u | (uint64_t{0xFFFFF} << 20);
  CHECK(m.dword(8) == uint32_t(window) && m.dword(9) == ((0x5u << 24) | uint32_t(window >> 32)));
  b.wait_scanline_out(5, 6);
  CHECK(m.dword(10) == (5u | (6u << 20)) && m.dword(11) == 0x06000000u);
  b.interrupt();
  CHECK(m.dword(12) == 0 && m.dword(13) == 0x07000000u);
  const uint32_t lut[3] = {0xA, 0xB, 0xC};
  b.indexed_write(0x4A404, ArrayView<const uint32_t>(lut));
  CHECK(m.dword(14) == 3 && m.dword(15) == ((0x9u << 24) | 0x4A404));
  CHECK(m.dword(16) == 0xA && m.dword(17) == 0xB && m.dword(18) == 0xC && m.dword(19) == 0);   // padded to 8 bytes
  CHECK(b.used_bytes() == 80);
  CHECK(b.finish() && b.finished() && b.used_bytes() == 128 && b.tail() == 0x10000 + 128);
  for (uint32_t i = 20; i < 32; ++i) CHECK(m.dword(i) == 0);
  // Nothing after finish.
  b.write(0x70180, 1);
  CHECK(!b.ok() && b.error() == DsbError::BadArgument);
  b.reset();
  CHECK(b.ok() && b.used_bytes() == 0);
  // An empty buffer finishes as one line of NOOPs.
  CHECK(b.finish() && b.used_bytes() == 64);
}

void test_buffer_preludes() {
  const DisplayInfo lnl = info_of(Platform::LunarLake, 20);
  Memory m;
  DsbBuffer b(lnl, 2, 1, m.view());
  b.poll(0x60400, 0x80000000u, 0, 3, 7);
  CHECK(m.dword(0) == 0x80000000u && m.dword(1) == ((0x1u << 24) | (0xFu << 20) | reg::DsbPollmask(2, 1)));
  CHECK(m.dword(2) == ((1u << 31) | (3u << 23) | (7u << 15)) && m.dword(3) == ((0x1u << 24) | (0xFu << 20) | reg::DsbPollfunc(2, 1)));
  for (uint32_t i = 4; i < 14; ++i) CHECK(m.dword(i) == 0);   // 5 NOOPs
  CHECK(m.dword(14) == 0 && m.dword(15) == ((0xAu << 24) | 0x60400));
  b.non_posted_begin();
  CHECK(m.dword(16) == ((1u << 31) | (1u << 8)) && m.dword(17) == ((0x1u << 24) | (0xFu << 20) | reg::DsbCtrl(2, 1)));
  for (uint32_t i = 18; i < 26; ++i) CHECK(m.dword(i) == 0);  // 4 NOOPs
  b.non_posted_end();
  CHECK(m.dword(26) == (1u << 31) && m.dword(27) == ((0x1u << 24) | (0xFu << 20) | reg::DsbCtrl(2, 1)));
  CHECK(b.ok() && b.used_bytes() == 112);
}

void test_buffer_gosub() {
  const DisplayInfo ptl = info_of(Platform::PantherLake, 30);
  Memory sub_memory, main_memory;
  DsbBuffer sub(ptl, 0, 0, sub_memory.view(256, 0x2000040));
  sub.write(0x70180, 1);
  // Not finished yet.
  {
    DsbBuffer b(ptl, 0, 0, main_memory.view());
    b.gosub(sub);
    CHECK(b.error() == DsbError::NotFinished);
  }
  CHECK(sub.finish() && sub.tail() == 0x2000080);
  // In slot 1: the GOSUB goes at slot 1, the rest of the line is NOOPs.
  DsbBuffer b(ptl, 0, 0, main_memory.view());
  b.write(0x70180, 2);
  b.gosub(sub);
  const uint64_t value = (0x2000080u >> 6) | (uint64_t{0x2000040u >> 6} << 26);
  CHECK(main_memory.dword(2) == uint32_t(value) && main_memory.dword(3) == ((0xCu << 24) | (uint32_t(value >> 32) & 0xFFFFF)));
  CHECK(b.used_bytes() == 64);
  for (uint32_t i = 4; i < 16; ++i) CHECK(main_memory.dword(i) == 0);
  // In slot 6: two NOOPs first, then the GOSUB at slot 0 of the next line and 7 NOOPs.
  b.reset();
  for (int i = 0; i < 6; ++i) b.write(0x70180, 3);
  b.gosub(sub);
  CHECK(b.used_bytes() == 128 && (main_memory.dword(12) | main_memory.dword(13) | main_memory.dword(14) | main_memory.dword(15)) == 0);
  CHECK(main_memory.dword(17) >> 24 == 0xC);
  // Another engine's buffer, or a version without GOSUB.
  DsbBuffer other(ptl, 0, 1, main_memory.view());
  other.gosub(sub);
  CHECK(other.error() == DsbError::BadArgument);
  const DisplayInfo lnl = info_of(Platform::LunarLake, 20);
  DsbBuffer old(lnl, 0, 0, main_memory.view());
  old.gosub(sub);
  CHECK(old.error() == DsbError::Unsupported);
  // No room for the padding.
  Memory small;
  DsbBuffer tight(ptl, 0, 0, small.view(64));
  for (int i = 0; i < 6; ++i) tight.write(0x70180, 3);
  tight.gosub(sub);
  CHECK(tight.error() == DsbError::NoRoom && tight.used_bytes() == 48);
}

void test_buffer_failures() {
  Memory m;
  const DisplayInfo icl = info_of(Platform::IceLake, 11), tgl = info_of(Platform::TigerLake, 12);
  CHECK(DsbBuffer(icl, 0, 0, m.view()).error() == DsbError::Unsupported);
  CHECK(DsbBuffer(tgl, 0, 3, m.view()).error() == DsbError::Unsupported);
  CHECK(DsbBuffer(tgl, 0, 0, m.view(100)).error() == DsbError::BadMemory);
  CHECK(DsbBuffer(tgl, 0, 0, m.view(1024, 0x10020)).error() == DsbError::BadMemory);
  CHECK(DsbBuffer(tgl, 0, 0, DsbMemory{}).error() == DsbError::BadMemory);
  {
    DsbBuffer b(tgl, 0, 0, m.view());
    b.write(0x100000, 1);   // beyond [19:0]
    CHECK(b.error() == DsbError::BadRegister && b.used_bytes() == 0);
    CHECK(!b.finish());
  }
  {
    DsbBuffer b(tgl, 0, 0, m.view());
    b.write(0x70182, 1);    // misaligned
    CHECK(b.error() == DsbError::BadRegister);
  }
  {
    DsbBuffer b(tgl, 0, 0, m.view());
    b.write_bytes(0x70180, 0, 1);
    CHECK(b.error() == DsbError::BadArgument);
  }
  {
    DsbBuffer b(tgl, 0, 0, m.view());
    b.wait_scanline_in(10, 5);
    CHECK(b.error() == DsbError::BadArgument);
    DsbBuffer c(tgl, 0, 0, m.view());
    c.wait_scanline_in(0, 1u << 20);
    CHECK(c.error() == DsbError::BadArgument);
    DsbBuffer d(tgl, 0, 0, m.view());
    d.wait_us(UINT32_MAX);
    CHECK(d.error() == DsbError::BadArgument);
    DsbBuffer e(tgl, 0, 0, m.view());
    e.indexed_write(0x4A404, ArrayView<const uint32_t>());
    CHECK(e.error() == DsbError::BadArgument);
  }
  {
    // Overflow: 64 bytes hold 8 instructions; the 9th fails and nothing more is written.
    DsbBuffer b(tgl, 0, 0, m.view(64));
    for (int i = 0; i < 8; ++i) b.write(0x70180, 0xAAAA0000u + i);
    CHECK(b.ok());
    b.write(0x70180, 9);
    CHECK(b.error() == DsbError::NoRoom && b.used_bytes() == 64);
    // An indexed write that does not fit writes nothing.
    DsbBuffer c(tgl, 0, 0, m.view(64));
    uint32_t values[15] = {};
    c.indexed_write(0x4A404, ArrayView<const uint32_t>(values));
    CHECK(c.error() == DsbError::NoRoom && c.used_bytes() == 0);
    // A poll needs 8 slots at once.
    DsbBuffer d(tgl, 0, 0, m.view(64));
    d.write(0x70180, 1);
    d.poll(0x60400, 1, 1, 1, 1);
    CHECK(d.error() == DsbError::NoRoom && d.used_bytes() == 8);
  }
}

struct EngineModel {
  RegisterModel r{"de", 0x200000};
  FakeDriverTime time;
  uint32_t pipe, id;
  EngineModel(uint32_t p, uint32_t i) : pipe(p), id(i) {
    r.define(reg::DsbInterrupt(p, i)).write_one_to_clear(0x3F);
  }
  // Writing TAIL makes the engine busy for `busy_us`, then sets the given interrupt status.
  void run_for(uint64_t busy_us, uint32_t status = 1) {
    r.define(reg::DsbTail(pipe, id)).on_write([this, busy_us, status](uint64_t) {
      r.poke_bits(reg::DsbCtrl(pipe, id), 1);
      time.at(busy_us, [this, status] {
        r.poke_bits(reg::DsbCtrl(pipe, id), 0, 1);
        r.poke_bits(reg::DsbInterrupt(pipe, id), status);
      });
    });
  }
};

void test_engine() {
  const DisplayInfo adl = info_of(Platform::AlderLakeP, 13);
  Memory m;
  DsbBuffer b(adl, 1, 2, m.view(1024, 0x40000));
  b.write(0x71180, 7);
  // Not finished.
  {
    EngineModel e(1, 2);
    IntelDisplaySklDsbEngine engine(e.r, adl, e.time, 1, 2);
    CHECK(engine.start(b, {}) == DsbStatus::NotFinished);
  }
  CHECK(b.finish());
  {
    EngineModel e(1, 2);
    e.run_for(200);
    IntelDisplaySklDsbEngine engine(e.r, adl, e.time, 1, 2);
    DsbStartOptions options;
    options.wait_for_vblank = true;
    options.vrr_safe_window = true;
    CHECK(engine.start(b, options) == DsbStatus::Ok && engine.running());
    const uint32_t chicken = (1u << 15) | (1u << 14) | (1u << 7) | (1u << 6);
    CHECK(e.r.wrote_exactly({{reg::DsbCtrl(1, 2), (1u << 31) | (1u << 28)},
                             {reg::DsbChicken(1, 2), chicken},
                             {reg::DsbInterrupt(1, 2), 0x3Fu | (0x1Fu << 16)},
                             {reg::DsbPmctrl(1, 2), 0},
                             {reg::DsbHead(1, 2), 0x40000},
                             {reg::DsbTail(1, 2), 0x40040}}));
    CHECK(engine.busy());
    CHECK(engine.start(b, {}) == DsbStatus::Busy);
    CHECK(engine.wait() == DsbStatus::Ok && !engine.running());
    CHECK(e.r.writes_to(reg::DsbCtrl(1, 2)).back() == 0);
    CHECK((e.r.peek(reg::DsbInterrupt(1, 2)) & 0x3Fu) == 0);
  }
  {
    // Never finishes: HALT after 1 ms, then CTRL = 0.
    EngineModel e(1, 2);
    e.run_for(5000);
    IntelDisplaySklDsbEngine engine(e.r, adl, e.time, 1, 2);
    const uint64_t before = e.time.now_us();
    CHECK(engine.run(b, {}) == DsbStatus::Timeout);
    const std::vector<uint64_t> ctrl = e.r.writes_to(reg::DsbCtrl(1, 2));
    CHECK(ctrl.size() == 3 && ctrl[1] == ((1u << 31) | (1u << 16)) && ctrl[2] == 0);
    CHECK(e.time.now_us() - before >= 1000 && e.time.now_us() - before < 1100);
  }
  {
    // Error bits.
    EngineModel e(1, 2);
    e.run_for(10, 1u | (1u << 1));
    IntelDisplaySklDsbEngine engine(e.r, adl, e.time, 1, 2);
    CHECK(engine.run(b, {}) == DsbStatus::PollError);
    EngineModel g(1, 2);
    g.run_for(10, 1u << 3);
    IntelDisplaySklDsbEngine engine_g(g.r, adl, g.time, 1, 2);
    CHECK(engine_g.run(b, {}) == DsbStatus::GttFault);
  }
  {
    // The interrupt half.
    EngineModel e(1, 2);
    e.r.poke(reg::DsbInterrupt(1, 2), (1u << 16) | 1u | (1u << 2));
    IntelDisplaySklDsbEngine engine(e.r, adl, e.time, 1, 2);
    bool done = false;
    CHECK(engine.take_interrupt(&done) == DsbStatus::ResponseTimeout && done);
    CHECK(e.r.peek(reg::DsbInterrupt(1, 2)) == (1u << 16));
  }
  {
    // Wrong engine, missing pipe, dead device, a version without DSB.
    EngineModel e(1, 2);
    IntelDisplaySklDsbEngine other(e.r, adl, e.time, 1, 1);
    CHECK(other.start(b, {}) == DsbStatus::BadEngine);
    e.r.set_dead(true);
    IntelDisplaySklDsbEngine engine(e.r, adl, e.time, 1, 2);
    CHECK(engine.start(b, {}) == DsbStatus::DeviceNotAnswering);
    bool done = true;
    CHECK(engine.take_interrupt(&done) == DsbStatus::DeviceNotAnswering && !done);
    const DisplayInfo icl = info_of(Platform::IceLake, 11);
    IntelDisplaySklDsbEngine none(e.r, icl, e.time, 1, 2);
    CHECK(none.start(b, {}) == DsbStatus::Unsupported);
  }
}

struct FakeEvents final : IDmcEventControl {
  struct Call {
    uint32_t dmc, event;
    bool enable;
  };
  std::vector<Call> calls;
  bool answer = true;
  bool configure_event(uint32_t dmc_id, uint32_t event_id, bool enable) override {
    calls.push_back({dmc_id, event_id, enable});
    return answer;
  }
};

FlipQueueTimingInput mode_1080p() {
  FlipQueueTimingInput t;
  t.cdclk_khz = 652800;
  t.sagv_block_us = 20;
  t.pixel_clock_khz = 148500;
  t.htotal = 2200;
  t.vblank_start = 1080;
  return t;
}

void test_flip_queue_timing() {
  const DisplayInfo lnl = info_of(Platform::LunarLake, 20), ptl = info_of(Platform::PantherLake, 30);
  FlipQueueTiming t;
  CHECK(flip_queue_timing(lnl, mode_1080p(), &t));
  // 652800 x 280 / 540000 = 338.48 -> 339; 100 + 339 + 20 = 459 µs; 459 x 148500 / 2200000 = 30.98 -> 31 lines.
  CHECK(t.execution_us == 459 && t.lines == 31 && t.trigger_line == 1049);
  CHECK(flip_queue_timing(ptl, mode_1080p(), &t));
  // 652800 x 120 / 540000 = 145.07 -> 146; 266 µs; 266 x 148500 / 2200000 = 17.955 -> 18.
  CHECK(t.execution_us == 266 && t.lines == 18 && t.trigger_line == 1062);
  FlipQueueTimingInput bad = mode_1080p();
  bad.vblank_start = 32;   // 31 lines + 2 do not fit
  CHECK(!flip_queue_timing(lnl, bad, &t));
  bad = mode_1080p(), bad.htotal = 0;
  CHECK(!flip_queue_timing(lnl, bad, &t));
  CHECK(!flip_queue_timing(info_of(Platform::MeteorLake, 14), mode_1080p(), &t));
  // Usable: 20 with the DMC; 30+ only with the VRR timing generator always on.
  CHECK(flip_queue_usable(lnl, true, false) && !flip_queue_usable(lnl, false, false));
  CHECK(!flip_queue_usable(ptl, true, false) && flip_queue_usable(ptl, true, true));
  CHECK(!flip_queue_usable(info_of(Platform::MeteorLake, 14), true, true));
}

constexpr uint32_t kLoad = 0x90000;

struct QueueModel {
  RegisterModel r{"de", 0x200000};
  FakeDriverTime time;
  FakeEvents events;
  uint32_t pipe;
  explicit QueueModel(uint32_t p) : pipe(p) {
    // Setting PREEMPT makes the queue busy for 30 µs.
    r.define(reg::PipedmcFqCtrl(p)).on_write([this](uint64_t v) {
      if (v & 1) {
        r.poke_bits(reg::PipedmcFqStatus(pipe), 1u << 31);
        time.at(30, [this] { r.poke_bits(reg::PipedmcFqStatus(pipe), 0, 1u << 31); });
      }
    });
    r.poke(reg::PipedmcFpqTs(p), 0xFFFFFF00u);
    r.define(reg::PipedmcInterrupt(p)).write_one_to_clear(0xF);
  }
};

void test_flip_queue_v20() {
  const DisplayInfo lnl = info_of(Platform::LunarLake, 20);
  QueueModel q(1);
  IntelDisplaySklFlipQueue fq(q.r, lnl, q.time, q.events, 1, kLoad);
  FlipQueueEntry entry;
  entry.first = {0x123440, 128, 2};
  CHECK(fq.queue(FlipQueueId::Plane1, entry) == FlipQueueStatus::NotEnabled);
  CHECK(fq.reset() == FlipQueueStatus::Ok);
  const uint32_t b = 0x400;
  CHECK(q.r.wrote_exactly({{0x5F078 + b, 0}, {0x5F120 + b, 0}, {0x5F124 + b, 0},
                           {0x5F128 + b, 0}, {0x5F130 + b, 0}, {0x5F138 + b, 0}, {0x5F140 + b, 0}, {0x5F168 + b, 0}, {0x5F170 + b, 0},
                           {0x5F174 + b, 0}, {0x5F17C + b, 0}, {0x5F180 + b, 0}, {0x5F188 + b, 0}, {0x5F0A0 + b, 0}}));
  q.r.clear_log();
  CHECK(fq.enable(mode_1080p()) == FlipQueueStatus::Ok && fq.enabled());
  CHECK(q.r.wrote_exactly({{0x5F124 + b, 1049}, {0x5F120 + b, (1u << 31) | 1047}, {0x5F078 + b, 1u << 31}}));   // no firmware variables on 20
  CHECK(q.events.calls.size() == 1 && q.events.calls[0].dmc == 2 && q.events.calls[0].event == 0x2D && q.events.calls[0].enable);
  q.r.clear_log();
  entry.delay = 0x200;   // wraps past the counter
  entry.interrupt = true;
  CHECK(fq.queue(FlipQueueId::Plane1, entry) == FlipQueueStatus::Ok);
  // Entry 0 of plane 1 at load + 0x008.
  CHECK(q.r.peek(kLoad + 0x008) == 0x100 && q.r.peek(kLoad + 0x00C) == 0x123440 &&
        q.r.peek(kLoad + 0x010) == ((1u << 31) | (2u << 29) | 2u) && q.r.peek(kLoad + 0x014) == 0);
  CHECK(fq.tail(FlipQueueId::Plane1) == 1 && q.r.peek(reg::PipedmcFpqAtomicTp(1)) == (1u << 12));
  CHECK(q.r.wrote_in_order({{0x5F078 + b, (1u << 31) | 1u}, {kLoad + 0x008, 0x100}, {0x5F0A0 + b, 1u << 12}, {0x5F078 + b, 1u << 31},
                            {0x5F160 + b, 1}}));
  // General queue with two buffers.
  FlipQueueEntry two;
  two.first = {0x200000, 64, 0};
  two.second = {0x300000, 192, 1};
  CHECK(fq.queue(FlipQueueId::General, two) == FlipQueueStatus::Ok);
  CHECK(q.r.peek(kLoad + 0x308 + 4) == 0x200000 && q.r.peek(kLoad + 0x308 + 8) == 1u && q.r.peek(kLoad + 0x308 + 16) == 0x300000 &&
        q.r.peek(kLoad + 0x308 + 20) == ((1u << 29) | 3u));
  CHECK(q.r.peek(reg::PipedmcFpqAtomicTp(1)) == ((1u << 12) | 1u));
  // A second buffer in a plane queue, push flags before 30, bad sizes.
  CHECK(fq.queue(FlipQueueId::Plane2, two) == FlipQueueStatus::BadEntry);
  FlipQueueEntry bad = entry;
  bad.need_push = true;
  CHECK(fq.queue(FlipQueueId::Plane1, bad) == FlipQueueStatus::BadEntry);
  bad = entry, bad.first.size_bytes = 100;
  CHECK(fq.queue(FlipQueueId::Plane1, bad) == FlipQueueStatus::BadEntry);
  bad = entry, bad.first.engine = 3;
  CHECK(fq.queue(FlipQueueId::Plane1, bad) == FlipQueueStatus::BadEntry);
  // Full: 16 entries hold 15.
  for (int i = 1; i < 15; ++i) CHECK(fq.queue(FlipQueueId::Plane1, entry) == FlipQueueStatus::Ok);
  CHECK(fq.tail(FlipQueueId::Plane1) == 15);
  CHECK(fq.queue(FlipQueueId::Plane1, entry) == FlipQueueStatus::Full);
  q.r.poke(0x5F130 + b, 3);   // the DMC has run three
  CHECK(fq.queue(FlipQueueId::Plane1, entry) == FlipQueueStatus::Ok && fq.tail(FlipQueueId::Plane1) == 0);
  // Interrupts.
  q.r.poke(reg::PipedmcInterrupt(1), 0x9);
  FlipQueueInterrupt irq;
  CHECK(fq.take_interrupt(&irq) && irq.programming_done && irq.ats_fault && !irq.error && q.r.peek(reg::PipedmcInterrupt(1)) == 0);
  // Disable.
  q.r.clear_log();
  CHECK(fq.disable() == FlipQueueStatus::Ok && !fq.enabled());
  CHECK(q.events.calls.back().event == 0x2D && !q.events.calls.back().enable);
  CHECK(q.r.wrote_in_order({{0x5F078 + b, (1u << 31) | 1u}, {0x5F078 + b, 0}, {0x5F120 + b, 0}, {0x5F124 + b, 0}}));
}

void test_flip_queue_v30() {
  const DisplayInfo ptl = info_of(Platform::PantherLake, 30);
  QueueModel q(0);
  IntelDisplaySklFlipQueue fq(q.r, ptl, q.time, q.events, 0, kLoad);
  CHECK(fq.reset() == FlipQueueStatus::Ok);
  CHECK(fq.enable(mode_1080p()) == FlipQueueStatus::Ok);
  CHECK(q.r.peek(kLoad + 0x6B8) == 18 && q.r.peek(kLoad + 0x6C0) == 100);
  CHECK(q.events.calls.back().event == 0x2B && q.events.calls.back().dmc == 1);
  FlipQueueEntry entry;
  entry.first = {0x400000, 64 * 3, 1};
  entry.need_push = true;
  entry.delay = 0x10;
  CHECK(fq.queue(FlipQueueId::Fast, entry) == FlipQueueStatus::Ok);
  CHECK(q.r.peek(kLoad + 0x3C8) == 0xFFFFFF10u && q.r.peek(kLoad + 0x3CC) == 0 && q.r.peek(kLoad + 0x3D0) == ((1u << 30) | (1u << 24) | 3u) &&
        q.r.peek(kLoad + 0x3D4) == 0x400000 && q.r.peek(kLoad + 0x3D8) == 0 && q.r.peek(kLoad + 0x3DC) == 0);
  CHECK(q.r.peek(reg::PipedmcFpqAtomicTp(0)) == (1u << 6));
  // Fast queue: 8 entries hold 7.
  for (int i = 1; i < 7; ++i) CHECK(fq.queue(FlipQueueId::Fast, entry) == FlipQueueStatus::Ok);
  CHECK(fq.queue(FlipQueueId::Fast, entry) == FlipQueueStatus::Full);
  // A preempt that never finishes: 266 µs rounds up to 1 ms; PREEMPT is cleared again.
  QueueModel stuck(0);
  stuck.r.define(reg::PipedmcFqCtrl(0)).on_write([](uint64_t) {});   // never finishes
  stuck.r.poke(reg::PipedmcFqStatus(0), 1u << 31);
  IntelDisplaySklFlipQueue fs(stuck.r, ptl, stuck.time, stuck.events, 0, kLoad);
  CHECK(fs.reset() == FlipQueueStatus::Ok && fs.enable(mode_1080p()) == FlipQueueStatus::Ok);
  const uint64_t before = stuck.time.now_us();
  CHECK(fs.queue(FlipQueueId::Plane3, entry) == FlipQueueStatus::PreemptTimeout);
  CHECK(stuck.time.now_us() - before >= 1000 && stuck.time.now_us() - before < 1100);
  CHECK((stuck.r.peek(reg::PipedmcFqCtrl(0)) & 1u) == 0 && fs.tail(FlipQueueId::Plane3) == 0);
  CHECK(fs.disable() == FlipQueueStatus::PreemptTimeout && !fs.enabled() && stuck.r.peek(reg::PipedmcFqCtrl(0)) == 0);
  // No DMC answering the event, no DMC at all, a dead device.
  QueueModel n(0);
  n.events.answer = false;
  IntelDisplaySklFlipQueue fn(n.r, ptl, n.time, n.events, 0, kLoad);
  CHECK(fn.enable(mode_1080p()) == FlipQueueStatus::NoDmc && !fn.enabled());
  DisplayInfo no_dmc = ptl;
  no_dmc.has_dmc = false;
  IntelDisplaySklFlipQueue fx(n.r, no_dmc, n.time, n.events, 0, kLoad);
  CHECK(fx.reset() == FlipQueueStatus::Unsupported);
  n.r.set_dead(true);
  IntelDisplaySklFlipQueue fd(n.r, ptl, n.time, n.events, 0, kLoad);
  CHECK(fd.reset() == FlipQueueStatus::DeviceNotAnswering && fd.enable(mode_1080p()) == FlipQueueStatus::DeviceNotAnswering);
}

void test_flip_queue_workaround() {
  Memory m;
  // Version 20: wait 2 µs first, PIPEDMC_CTL = 0 last.
  const DisplayInfo lnl = info_of(Platform::LunarLake, 20);
  DsbBuffer b(lnl, 2, 0, m.view());
  flip_queue_dsb_prologue(lnl, b);
  b.write(0x72180, 5);
  flip_queue_dsb_epilogue(lnl, b);
  CHECK(m.dword(0) == 3 && m.dword(1) == 0x02000000u);
  CHECK(m.dword(4) == 0 && m.dword(5) == ((0x1u << 24) | (0xFu << 20) | (0x5F064 + 0x800)));
  // Panther Lake A0 has it, C0 does not.
  DisplayInfo ptl = info_of(Platform::PantherLake, 30);
  ptl.stepping = step('A', 0);
  DsbBuffer a(ptl, 0, 0, m.view());
  flip_queue_dsb_prologue(ptl, a);
  CHECK(a.used_bytes() == 8);
  ptl.stepping = step('C', 0);
  DsbBuffer c(ptl, 0, 0, m.view());
  flip_queue_dsb_prologue(ptl, c);
  flip_queue_dsb_epilogue(ptl, c);
  CHECK(c.used_bytes() == 0);
  // The buffer of an entry.
  CHECK(b.finish());
  FlipQueueDsb dsb;
  CHECK(flip_queue_dsb_of(b, &dsb) && dsb.head == 0x10000 && dsb.size_bytes == 64 && dsb.engine == 0);
  DsbBuffer unfinished(lnl, 2, 1, m.view());
  CHECK(!flip_queue_dsb_of(unfinished, &dsb));
}

// Pages of a framebuffer object: PTE = page << 12 | 1, up to `count`.
struct FakePages final : IDptPages {
  uint64_t count = 1u << 20;
  bool pte(uint64_t page, uint64_t* out) const override {
    if (page >= count) return false;
    *out = (page << 12) | 1u;
    return true;
  }
  uint64_t padding_pte() const override { return 0xDEAD000u; }
};

void test_dpt() {
  const DisplayInfo adlp = info_of(Platform::AlderLakeP, 13), dg2 = info_of(Platform::Dg2, 13), mtl = info_of(Platform::MeteorLake, 14);
  const DisplayInfo tgl = info_of(Platform::TigerLake, 12);
  CHECK(!dpt_used(tgl, Modifier::Tile4) && !dpt_used(dg2, Modifier::Linear) && dpt_used(dg2, Modifier::Tile4));
  CHECK(dpt_pot_remap(adlp) && !dpt_pot_remap(dg2) && dpt_pot_remap(mtl));
  // 1920x1080 XRGB Tile 4: 15 tiles wide (128 B x 32 rows), 34 rows; source stride 16 tiles.
  DptPlaneInput p;
  p.source_stride_tiles = 16, p.width_tiles = 15, p.height_tiles = 34;
  CHECK(dpt_stride_tiles(adlp, p) == 16 && dpt_stride_tiles(dg2, p) == 16);
  p.width_tiles = 3;
  CHECK(dpt_stride_tiles(mtl, p) == 8);   // at least 8
  p.width_tiles = 9;
  CHECK(dpt_stride_tiles(mtl, p) == 16);
  p.ccs = true, p.source_stride_tiles = 40;
  CHECK(dpt_stride_tiles(mtl, p) == 64);  // CCS keeps the source stride (rounded up)

  // Two planes, remapped: the main view and a CCS plane at the next 2 MB boundary.
  DptPlaneInput planes[2];
  planes[0].source_stride_tiles = 20, planes[0].width_tiles = 15, planes[0].height_tiles = 34;
  planes[1].first_page = 680, planes[1].source_stride_tiles = 2, planes[1].width_tiles = 2, planes[1].height_tiles = 2;
  DptLayout layout;
  CHECK(dpt_layout(mtl, ArrayView<const DptPlaneInput>(planes), &layout) == DptError::None);
  CHECK(layout.planes == 2 && layout.plane[0].first_entry == 0 && layout.plane[0].stride_tiles == 16 &&
        layout.plane[0].entries == 16 * 33 + 15 && layout.plane[0].remapped);
  CHECK(layout.plane[1].first_entry == 1024 && layout.plane[1].stride_tiles == 8 && layout.plane[1].entries == 8 + 2);
  CHECK(layout.total_entries == 1034 && layout.bytes() == 1034 * 8);
  CHECK(dpt_plane_surface(0x800000, layout.plane[1]) == 0x800000 + 1024 * 8);
  std::vector<uint64_t> table(layout.total_entries, 0x5555);
  FakePages pages;
  CHECK(dpt_fill(layout, ArrayView<const DptPlaneInput>(planes), pages, ArrayView<uint64_t>(table.data(), table.size())) == DptError::None);
  // Row 0: pages 0..14 then one padding entry; row 1 starts at entry 16 with page 20.
  CHECK(table[0] == 1 && table[14] == ((14u << 12) | 1) && table[15] == 0xDEAD000u && table[16] == ((20u << 12) | 1));
  CHECK(table[16 * 33 + 14] == (uint64_t{33 * 20 + 14} << 12 | 1));
  CHECK(table[16 * 33 + 15] == 0xDEAD000u && table[1023] == 0xDEAD000u);   // up to the boundary
  CHECK(table[1024] == (680u << 12 | 1) && table[1025] == (681u << 12 | 1) && table[1026] == 0xDEAD000u &&
        table[1032] == (682u << 12 | 1) && table[1033] == (683u << 12 | 1));
  // Without the remap (DG2): the plane's pages as they are.
  CHECK(dpt_layout(dg2, ArrayView<const DptPlaneInput>(planes, 1), &layout) == DptError::None);
  CHECK(layout.plane[0].entries == 20 * 34 && layout.plane[0].stride_tiles == 20 && !layout.plane[0].remapped);
  std::vector<uint64_t> flat(layout.total_entries);
  CHECK(dpt_fill(layout, ArrayView<const DptPlaneInput>(planes, 1), pages, ArrayView<uint64_t>(flat.data(), flat.size())) == DptError::None);
  CHECK(flat[679] == (679u << 12 | 1));
  // Failures: a page the object lacks, too small a table, bad planes, version 12.
  FakePages few;
  few.count = 100;
  CHECK(dpt_fill(layout, ArrayView<const DptPlaneInput>(planes, 1), few, ArrayView<uint64_t>(flat.data(), flat.size())) == DptError::BadPage);
  CHECK(dpt_fill(layout, ArrayView<const DptPlaneInput>(planes, 1), pages, ArrayView<uint64_t>(flat.data(), 100)) == DptError::NoRoom);
  DptPlaneInput wrong = planes[0];
  wrong.source_stride_tiles = 10;   // narrower than the view
  CHECK(dpt_layout(mtl, ArrayView<const DptPlaneInput>(&wrong, 1), &layout) == DptError::BadPlane);
  wrong = planes[0], wrong.height_tiles = 0;
  CHECK(dpt_layout(mtl, ArrayView<const DptPlaneInput>(&wrong, 1), &layout) == DptError::BadPlane);
  wrong = planes[0], wrong.source_stride_tiles = 0x80000000u, wrong.width_tiles = 0x80000001u;
  CHECK(dpt_layout(mtl, ArrayView<const DptPlaneInput>(&wrong, 1), &layout) == DptError::BadPlane);
  wrong = planes[0], wrong.width_tiles = 0x80000001u, wrong.source_stride_tiles = 0x80000001u;
  CHECK(dpt_layout(mtl, ArrayView<const DptPlaneInput>(&wrong, 1), &layout) == DptError::TooLarge);
  wrong = planes[0], wrong.source_stride_tiles = 0x10000, wrong.width_tiles = 0x10000, wrong.height_tiles = 0x10001;
  CHECK(dpt_layout(mtl, ArrayView<const DptPlaneInput>(&wrong, 1), &layout) == DptError::TooLarge);
  CHECK(dpt_layout(tgl, ArrayView<const DptPlaneInput>(planes), &layout) == DptError::Unsupported);
  CHECK(dpt_layout(mtl, ArrayView<const DptPlaneInput>(), &layout) == DptError::BadPlane);
  // Table alignment: Tile 4 at 4 KB (x512 in DPT space / 512); CCS 16 KB on MTL; ADL-P asynchronous 16 KB.
  CHECK(dpt_table_alignment(mtl, Modifier::Tile4, false) == 4096 && dpt_table_alignment(mtl, Modifier::Tile4MtlRcCcs, false) == 16384);
  CHECK(dpt_table_alignment(adlp, Modifier::Tile4, true) == 16384);
  // Enable bits.
  RegisterModel r("de", 0x200000);
  r.poke(reg::kChickenMisc2, 0xFFFFFFFFu);
  CHECK(dpt_set_enabled(r, adlp, 0, 0, true) && r.peek(reg::kChickenMisc2) == ~(1u << 30));
  CHECK(dpt_set_enabled(r, adlp, 0, 0, false) && r.peek(reg::kChickenMisc2) == 0xFFFFFFFFu);
  CHECK(dpt_set_enabled(r, mtl, 2, 3, false) && r.peek(reg::PlaneChicken(2, 3)) == (1u << 19));
  CHECK(dpt_set_enabled(r, mtl, 2, 3, true) && r.peek(reg::PlaneChicken(2, 3)) == 0);
  CHECK(!dpt_set_enabled(r, mtl, 2, 5, true) && !dpt_set_enabled(r, tgl, 0, 0, true));
  CHECK(r.violations().empty());
}

}  // namespace

int main() {
  test_buffer_encoding();
  test_buffer_preludes();
  test_buffer_gosub();
  test_buffer_failures();
  test_engine();
  test_flip_queue_timing();
  test_flip_queue_v20();
  test_flip_queue_v30();
  test_flip_queue_workaround();
  test_dpt();
  if (g_failed) {
    printf("IntelDisplaySklDsbTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklDsbTest: all passed\n");
  return 0;
}
