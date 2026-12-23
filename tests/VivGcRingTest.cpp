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

// The kernel ring of GCSeries.md section 10 and the PPU flop reset of section 7, executed by the FE model (tests/FakeVivGcFe.hpp): ring
// setup and FE start, submissions with and without a prologue (pipe switch, MMUv1 and MMUv2 flushes), the return block per pipe and with
// the BLT engine, the galcore options, wrapping round the 4 KiB ring, sync points and the restart at FE_DMA_ADDRESS + 2, stopping, and every
// refusal leaving the FE idling where it was.
#include <stdint.h>
#include <stdio.h>
#include <utility>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeVivGcFe.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommandArea.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRing.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;
using Block = VivGcCommandArea::Block;
using StateWrites = std::vector<std::pair<uint32_t, uint32_t>>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kIdleBoth = (1u << 16) | (1u << 17);
constexpr uint32_t kGpuBase = 0x00100000;   // where the command area is reached (as after an MMUv2 mapping, or a linear window)
constexpr uint32_t kUserState = 0x00A00;    // PA_VIEWPORT_SCALE_X: any plain state
constexpr uint32_t kSem = 0x701;            // FE -> PE
constexpr uint32_t kSemBlt = 0x1001;        // FE -> BLT
constexpr uint32_t kEventPe = 0x40, kEventBlt = 0x80;

struct Board {
  EventLog log;
  FakeDriverTime time{&log};
  RegisterModel hi{"hi", 0x4000, &log};
  DmaArena arena;
  VivGcCommandArea area;
  VivGcIdentity id;
  Block ring_block;
  FakeVivGcFe fe;

  explicit Board(uint32_t model = 0x2000, uint32_t revision = 0x5108, bool pipe2d = false, bool blt = false) {
    id.model = model;
    id.revision = revision;
    id.set(kFeatures_Pipe3d);
    if (pipe2d) id.set(kFeatures_Pipe2d);
    if (blt) id.set(kMinor5_BltEngine);
    derive_decisions(id);
    hi.define(reg::kHiClockControl).read_only(kIdleBoth).reset_value(kIdleBoth);
    hi.define(reg::kHiIdleState).read_only().reset_value(0x7FFFFFFF);
    if (!area.initialize(arena)) abort();
    area.set_gpu_base(kGpuBase);
    ring_block = *area.allocate(VivGcRing::kBytes);
    fe.memory = [this](uint32_t address, uint32_t words) -> const uint32_t* {
      if (address < kGpuBase || address - kGpuBase >= VivGcCommandArea::kBytes || words * 4 > VivGcCommandArea::kBytes - (address - kGpuBase))
        return nullptr;
      return reinterpret_cast<const uint32_t*>(driver::dma_pointer(area.physical_base() + (address - kGpuBase)));
    };
  }
  ArrayView<uint32_t> ring_words() { return area.words(ring_block); }
  uint32_t ring_gpu() { return area.gpu_address(ring_block); }

  // A user stream: LOAD_STATE kUserState = value, DRAW_PRIMITIVES; copied into a fresh block with the 8 spare bytes.
  VivGcSubmission user_buffer(uint32_t value, Pipe pipe, uint32_t event) {
    const Block block = *area.allocate(64);
    ArrayView<uint32_t> words = area.words(block).first(VivGcCommandArea::user_copy_bytes(24) / 4);
    VivGcCommandWriter writer(words);
    writer.load_state(kUserState, value);
    writer.draw_primitives(cmd::Primitive::Triangles, 0, 1);
    VivGcSubmission s;
    s.buffer = words;
    s.buffer_gpu = area.gpu_address(block);
    s.pipe = pipe;
    s.event = event;
    return s;
  }
};

void test_setup_and_start() {
  Board board;
  VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
  VivGcHardware hw(board.hi, board.id, board.time);
  CHECK(!ring.start(hw));                       // not set up: nothing written
  CHECK(board.hi.write_count() == 0);
  CHECK(ring.setup(400));
  ArrayView<uint32_t> words = board.ring_words();
  CHECK(words[0] == ((7u << 27) | 400u) && words[2] == ((8u << 27) | 2u) && words[3] == board.ring_gpu());
  CHECK(ring.used() == 16 && ring.start_prefetch() == 2 && ring.last_wait_address() == board.ring_gpu());
  CHECK(ring.pipe() == Pipe::None);
  CHECK(ring.start(hw));
  CHECK(board.hi.wrote_exactly({{reg::kFeCommandAddress, board.ring_gpu()}, {reg::kFeCommandControl, (1u << 16) | 2u}}));
  CHECK(board.fe.start(board.ring_gpu(), ring.start_prefetch()) == FakeVivGcFe::Stop::Idle);
  CHECK(board.fe.idle_wait == board.ring_gpu() && board.fe.violations.empty());
  // Refusals.
  VivGcRing short_ring(board.ring_words().first(512), board.ring_gpu(), board.id);
  CHECK(!short_ring.setup(400));
  VivGcRing odd(board.ring_words(), board.ring_gpu() + 4, board.id);
  CHECK(!odd.setup(400));
  CHECK(!ring.setup(0x10000));
  VivGcFlopReset unprepared;
  CHECK(!ring.setup(400, &unprepared));
}

void test_submit_3d() {
  Board board;
  VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
  CHECK(ring.setup(200));
  CHECK(board.fe.start(board.ring_gpu(), ring.start_prefetch()) == FakeVivGcFe::Stop::Idle);

  // First submission: no pipe selected yet, so a prologue selects 3D (flushing nothing).
  VivGcSubmission first = board.user_buffer(0x1111, Pipe::ThreeD, 3);
  CHECK(ring.submit(first));
  CHECK(ring.pipe() == Pipe::ThreeD);
  CHECK(first.buffer[first.buffer.size() - 2] >> 27 == 0x08);   // the buffer ends in a LINK
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
  CHECK(board.fe.idle_wait == ring.last_wait_address());
  const StateWrites wanted = {
      {reg::kGlFlushCache, 0}, {reg::kGlSemaphoreToken, kSem}, {reg::kGlPipeSelect, 0},
      {kUserState, 0x1111},
      {reg::kGlFlushCache, 0x23}, {reg::kTsFlushCache, 1}, {reg::kGlSemaphoreToken, kSem}, {reg::kGlEvent, kEventPe | 3},
  };
  CHECK(board.fe.writes == wanted);
  CHECK(board.fe.events.size() == 1 && board.fe.events[0].id == 3 && board.fe.events[0].source == 2);
  CHECK(board.fe.draws.size() == 1 && board.fe.violations.empty());

  // Second: same pipe, no flush: the WAIT becomes a LINK straight to the buffer (prefetch = buffer length / 8).
  board.fe.clear_record();
  const uint32_t old_wait = ring.last_wait_offset();
  VivGcSubmission second = board.user_buffer(0x2222, Pipe::ThreeD, 4);
  CHECK(ring.submit(second));
  CHECK(board.ring_words()[old_wait / 4] == ((8u << 27) | 4u) && board.ring_words()[old_wait / 4 + 1] == second.buffer_gpu);
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
  const StateWrites wanted2 = {
      {kUserState, 0x2222}, {reg::kGlFlushCache, 0x23}, {reg::kTsFlushCache, 1}, {reg::kGlSemaphoreToken, kSem}, {reg::kGlEvent, kEventPe | 4},
  };
  CHECK(board.fe.writes == wanted2);

  // MMUv1 flush: a prologue with GL_FLUSH_MMU and the LINK, no pipe switch.
  board.fe.clear_record();
  VivGcSubmission third = board.user_buffer(0x3333, Pipe::ThreeD, 5);
  third.flush.kind = VivGcMmuFlush::Kind::V1;
  CHECK(ring.submit(third));
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
  CHECK(board.fe.writes.size() == 6 && board.fe.writes[0] == std::make_pair(reg::kGlFlushMmu, 0x1Fu) && board.fe.writes[1].second == 0x3333);

  // MMUv2 flush (non-secure): CONFIGURATION = MODE_MASK | FLUSH | MTLB, SEM + STALL.
  board.fe.clear_record();
  VivGcSubmission fourth = board.user_buffer(0x4444, Pipe::ThreeD, 6);
  fourth.flush.kind = VivGcMmuFlush::Kind::V2;
  fourth.flush.mtlb = 0x00A00000;
  CHECK(ring.submit(fourth));
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
  CHECK(board.fe.writes[0] == std::make_pair(reg::kMmuv2Configuration, 0x00A00018u));
  CHECK(board.fe.writes[1] == std::make_pair(reg::kGlSemaphoreToken, kSem));
  CHECK(board.fe.writes[2].second == 0x4444);
  CHECK(board.fe.violations.empty());
}

void test_pipe_switch_2d() {
  Board board(0x2000, 0x5108, true);
  VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
  CHECK(ring.setup(200));
  CHECK(board.fe.start(board.ring_gpu(), 2) == FakeVivGcFe::Stop::Idle);
  CHECK(ring.submit(board.user_buffer(1, Pipe::ThreeD, 0)));
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
  board.fe.clear_record();
  // Leaving 3D: flush DEPTH | COLOR, SEM + STALL, select 2D; the return block flushes PE2D.
  CHECK(ring.submit(board.user_buffer(2, Pipe::TwoD, 1)));
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
  const StateWrites to_2d = {
      {reg::kGlFlushCache, 0x3}, {reg::kGlSemaphoreToken, kSem}, {reg::kGlPipeSelect, 1},
      {kUserState, 2},
      {reg::kGlFlushCache, 0x8}, {reg::kGlSemaphoreToken, kSem}, {reg::kGlEvent, kEventPe | 1},
  };
  CHECK(board.fe.writes == to_2d);
  board.fe.clear_record();
  // Leaving 2D: flush PE2D.
  CHECK(ring.submit(board.user_buffer(3, Pipe::ThreeD, 2)));
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
  CHECK(board.fe.writes[0] == std::make_pair(reg::kGlFlushCache, 0x8u) && board.fe.writes[2] == std::make_pair(reg::kGlPipeSelect, 0u));
  CHECK(board.fe.violations.empty());
}

void test_blt_return_block() {
  Board board(0x7000, 0x6214, false, true);
  VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
  CHECK(ring.setup(200));
  CHECK(board.fe.start(board.ring_gpu(), 2) == FakeVivGcFe::Stop::Idle);
  CHECK(ring.submit(board.user_buffer(7, Pipe::ThreeD, 9)));
  const uint32_t before = ring.used();
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
  const StateWrites wanted = {
      {reg::kGlFlushCache, 0}, {reg::kGlSemaphoreToken, kSem}, {reg::kGlPipeSelect, 0},
      {kUserState, 7},
      {reg::kGlFlushCache, 0x23}, {reg::kTsFlushCache, 1},
      {reg::kBltEnable, 1}, {reg::kBltSetCommand, 1}, {reg::kBltEnable, 0},
      {reg::kGlSemaphoreToken, kSem},
      {reg::kBltEnable, 1}, {reg::kGlSemaphoreToken, kSemBlt}, {reg::kBltEnable, 0},
      {reg::kGlEvent, kEventPe | 9},
  };
  CHECK(board.fe.writes == wanted);
  CHECK(board.fe.violations.empty());
  // Idle loop 16 bytes, prologue 5 units, then the return block of the documented 14 units.
  CHECK(before == 16 + 5 * 8 + 14 * 8);
}

void test_galcore_options() {
  {
    // 64K_L2_CACHE idle loop: WAIT, GL_FLUSH_CACHE SHADER_L2, LINK(3).
    Board board;
    VivGcRingOptions options;
    options.idle_l2_flush = true;
    VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id, options);
    CHECK(ring.setup(200));
    CHECK(ring.idle_loop_units() == 3 && ring.start_prefetch() == 3);
    CHECK(board.ring_words()[2] == ((1u << 27) | (1u << 16) | (reg::kGlFlushCache >> 2)) && board.ring_words()[3] == 0x40);
    CHECK(board.ring_words()[4] == ((8u << 27) | 3u) && board.ring_words()[5] == board.ring_gpu());
    CHECK(board.fe.start(board.ring_gpu(), 3) == FakeVivGcFe::Stop::Idle && board.fe.idle_units == 3);
    CHECK(ring.submit(board.user_buffer(1, Pipe::ThreeD, 0)));
    CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
    CHECK(board.fe.violations.empty());
  }
  {
    // Extra event states: five zero writes to state 0x0400 after each pixel-engine event.
    Board board;
    VivGcRingOptions options;
    options.extra_event_states = true;
    VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id, options);
    CHECK(ring.setup(200));
    CHECK(board.fe.start(board.ring_gpu(), 2) == FakeVivGcFe::Stop::Idle);
    CHECK(ring.submit(board.user_buffer(1, Pipe::ThreeD, 2)));
    CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
    const StateWrites& w = board.fe.writes;
    CHECK(w.size() >= 6 && w[w.size() - 6] == std::make_pair(reg::kGlEvent, kEventPe | 2));
    for (uint32_t i = 0; i < 5; ++i) CHECK(w[w.size() - 5 + i] == std::make_pair(0x400u + 4 * i, 0u));
    CHECK(board.fe.violations.empty());
  }
  {
    // BLT-sourced events on a multi-cluster BLT core, and SNAP_PAGES after the flush.
    Board board(0x7000, 0x6214, false, true);
    VivGcRingOptions options;
    options.blt_events = true;
    options.blt_cluster_mask = 0x3;
    options.snap_pages = true;
    VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id, options);
    CHECK(ring.setup(200));
    CHECK(board.fe.start(board.ring_gpu(), 2) == FakeVivGcFe::Stop::Idle);
    CHECK(ring.submit(board.user_buffer(1, Pipe::ThreeD, 11)));
    CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
    const StateWrites& w = board.fe.writes;
    CHECK(w.size() >= 4);
    CHECK(w[w.size() - 4] == std::make_pair(reg::kBltEnable, 1u));
    CHECK(w[w.size() - 3] == std::make_pair(reg::kBltMultiClusterUnk14338, 3u));
    CHECK(w[w.size() - 2] == std::make_pair(reg::kGlEvent, kEventBlt | 11));
    CHECK(w[w.size() - 1] == std::make_pair(reg::kBltEnable, 0u));
    CHECK(board.fe.events.size() == 1 && board.fe.events[0].source == 4);
    bool snap = false;
    for (uint32_t word : board.ring_words()) snap = snap || word == ((0x13u << 27) | 0x1F);
    CHECK(snap);
    CHECK(board.fe.violations.empty());
  }
}

void test_wrap_around() {
  Board board;
  VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
  CHECK(ring.setup(200));
  CHECK(board.fe.start(board.ring_gpu(), 2) == FakeVivGcFe::Stop::Idle);
  VivGcSubmission s = board.user_buffer(0, Pipe::ThreeD, 0);
  bool wrapped = false;
  uint32_t events = 0;
  for (uint32_t i = 0; i < 200; ++i) {
    const uint32_t before = ring.used();
    s.event = i % kEventCount;
    VivGcCommandWriter writer(s.buffer);
    writer.load_state(kUserState, i);
    writer.draw_primitives(cmd::Primitive::Triangles, 0, 1);
    CHECK(ring.submit(s));
    wrapped = wrapped || ring.used() < before;
    board.fe.clear_record();
    CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
    CHECK(board.fe.writes_to(kUserState) == std::vector<uint32_t>{i});   // (the first one comes after the pipe-select prologue)
    events += board.fe.events.size() == 1 && board.fe.events[0].id == i % kEventCount;
  }
  CHECK(wrapped);
  CHECK(events == 200);
  CHECK(board.fe.violations.empty());
}

void test_sync_point() {
  Board board;
  VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
  CHECK(ring.setup(200));
  CHECK(board.fe.start(board.ring_gpu(), 2) == FakeVivGcFe::Stop::Idle);
  CHECK(!ring.sync_point(30));
  CHECK(ring.sync_point(5));
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::End);
  CHECK(board.fe.events.size() == 1 && board.fe.events[0].id == 5);
  // FE_DMA_ADDRESS after the END holds the address of what follows it; the restart is Linux's + 2 with the idle loop's prefetch.
  const uint32_t after_end = board.fe.end_address + 8;
  board.hi.define(reg::kFeDmaAddress).reset_value(after_end);
  VivGcHardware hw(board.hi, board.id, board.time);
  CHECK(ring.restart_after_sync_point(hw));
  CHECK(board.hi.read_count(reg::kFeDmaAddress) == 2);   // read twice (section 6)
  CHECK(board.hi.wrote_exactly({{reg::kFeCommandAddress, after_end + 2}, {reg::kFeCommandControl, (1u << 16) | 2u}}));
  CHECK(VivGcRing::sync_point_restart_address(0x1000) == 0x1002);
  // The FE ignores address bits 2:0 (the hardware test of section 19): it continues in the idle loop after the END.
  CHECK(board.fe.start((after_end + 2) & ~7u, 2) == FakeVivGcFe::Stop::Idle);
  CHECK(board.fe.idle_wait == after_end && ring.last_wait_address() == after_end);
  // Work continues from there.
  CHECK(ring.submit(board.user_buffer(9, Pipe::ThreeD, 6)));
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
  CHECK(board.fe.violations.empty());
}

void test_stop() {
  {
    // No pipe ever selected: the WAIT becomes END.
    Board board;
    VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
    CHECK(ring.setup(200));
    CHECK(board.fe.start(board.ring_gpu(), 2) == FakeVivGcFe::Stop::Idle);
    VivGcHardware hw(board.hi, board.id, board.time);
    CHECK(ring.stop(hw));
    CHECK(board.ring_words()[0] == (2u << 27));
    CHECK(board.fe.resume() == FakeVivGcFe::Stop::End);
    CHECK(board.fe.writes.empty());
    CHECK(!ring.submit(board.user_buffer(1, Pipe::ThreeD, 0)));   // stopped: set up again first
  }
  {
    // 3D on a BLT core: the final flush block, then END.
    Board board(0x7000, 0x6214, false, true);
    VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
    CHECK(ring.setup(200));
    CHECK(board.fe.start(board.ring_gpu(), 2) == FakeVivGcFe::Stop::Idle);
    CHECK(ring.submit(board.user_buffer(1, Pipe::ThreeD, 0)));
    CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
    board.fe.clear_record();
    VivGcHardware hw(board.hi, board.id, board.time);
    CHECK(ring.stop(hw));
    CHECK(board.fe.resume() == FakeVivGcFe::Stop::End);
    const StateWrites wanted = {
        {reg::kGlSemaphoreToken, kSem},
        {reg::kBltEnable, 1}, {reg::kGlSemaphoreToken, kSemBlt}, {reg::kBltEnable, 0},
        {reg::kGlFlushCache, 0x57}, {reg::kTsFlushCache, 1},
        {reg::kBltEnable, 1}, {reg::kBltSetCommand, 1}, {reg::kBltEnable, 0},
        {reg::kGlSemaphoreToken, kSem},
        {reg::kBltEnable, 1}, {reg::kGlSemaphoreToken, kSemBlt}, {reg::kBltEnable, 0},
    };
    CHECK(board.fe.writes == wanted);
    CHECK(board.fe.violations.empty());
  }
  {
    // 2D: PE2D only. The core never goes idle: 100 ms of polling, then false.
    Board board(0x2000, 0x5108, true);
    board.hi.define(reg::kHiIdleState).read_only().reset_value(0x7FFFFFFE);
    VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
    CHECK(ring.setup(200));
    CHECK(board.fe.start(board.ring_gpu(), 2) == FakeVivGcFe::Stop::Idle);
    CHECK(ring.submit(board.user_buffer(1, Pipe::TwoD, 0)));
    CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
    board.fe.clear_record();
    VivGcHardware hw(board.hi, board.id, board.time);
    CHECK(!ring.stop(hw));
    CHECK(board.time.total_delay_us() >= VivGcRing::kStopTimeoutUs);
    CHECK(board.fe.resume() == FakeVivGcFe::Stop::End);
    const StateWrites wanted = {{reg::kGlSemaphoreToken, kSem}, {reg::kGlFlushCache, 0x8}, {reg::kGlSemaphoreToken, kSem}};
    CHECK(board.fe.writes == wanted);
  }
}

void test_refusals_leave_the_fe_idle() {
  Board board;   // 3D only
  VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
  CHECK(!ring.submit(board.user_buffer(1, Pipe::ThreeD, 0)));   // not set up
  CHECK(ring.setup(200));
  CHECK(board.fe.start(board.ring_gpu(), 2) == FakeVivGcFe::Stop::Idle);
  const uint32_t wait = ring.last_wait_offset();
  VivGcSubmission bad = board.user_buffer(1, Pipe::ThreeD, 30);
  CHECK(!ring.submit(bad));                                          // event 30 is the MMU bit
  bad.event = 0;
  bad.pipe = Pipe::TwoD;
  CHECK(!ring.submit(bad));                                          // no 2D pipe on this core
  bad.pipe = Pipe::None;
  CHECK(!ring.submit(bad));
  bad.pipe = Pipe::ThreeD;
  VivGcSubmission odd = bad;
  odd.buffer = bad.buffer.first(5);
  CHECK(!ring.submit(odd));                                          // not whole 64-bit slots
  odd.buffer = bad.buffer.first(1);
  CHECK(!ring.submit(odd));
  odd = bad;
  odd.buffer_gpu += 4;
  CHECK(!ring.submit(odd));                                          // misaligned
  CHECK(ring.last_wait_offset() == wait && ring.pipe() == Pipe::None);
  CHECK(board.ring_words()[wait / 4] >> 27 == 0x07);                 // still a WAIT
  board.fe.clear_record();
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle && board.fe.idle_wait == board.ring_gpu() + wait);
  CHECK(board.fe.writes.empty());
}

void test_flop_reset() {
  Board board(0x8000, 0x6205);
  CHECK(board.id.needs_ppu_flop_reset);
  const Block buffers = *board.area.allocate(VivGcFlopReset::kBytes);
  VivGcFlopReset flop;
  CHECK(!flop.prepare(board.area.view(buffers), board.area.gpu_address(buffers) + 8));          // misaligned
  CHECK(!flop.prepare(board.area.view(buffers).first(100), board.area.gpu_address(buffers)));   // too small
  CHECK(flop.prepare(board.area.view(buffers), board.area.gpu_address(buffers)));
  ArrayView<uint32_t> memory = board.area.words(buffers);
  CHECK(memory[0] == 0x01010101 && memory[95] == 0x01010101 && memory[96] == 0);   // input 384 bytes, output zero
  CHECK(memory[192] == 0x78011779 && memory[207] == 0x00390018);                     // the shader at 768

  VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
  CHECK(ring.setup(200, &flop));
  CHECK(ring.start_prefetch() == ring.used() / 8 && ring.last_wait_offset() == ring.used() - 16);
  // Step 2's LOAD_STATE of four uniforms is padded with 0xFFFFFFFF (words 6..11 of the ring: header, 4 values, padding).
  CHECK(board.ring_words()[6] == ((1u << 27) | (4u << 16) | (0x36000u >> 2)) && board.ring_words()[11] == 0xFFFFFFFFu);
  CHECK(board.fe.start(board.ring_gpu(), ring.start_prefetch()) == FakeVivGcFe::Stop::Idle);
  CHECK(board.fe.violations.empty());
  const uint32_t base = board.area.gpu_address(buffers);
  const StateWrites& w = board.fe.writes;
  CHECK(w[0] == std::make_pair(reg::kGlApiMode, 2u) && w[1] == std::make_pair(reg::kGlSemaphoreToken, kSem));
  const StateWrites uniforms = {
      {0x36000, base}, {0x36004, 64}, {0x36008, 64u | (6u << 16)}, {0x3600C, 0x444051F0},
      {0x36010, base + 384}, {0x36014, 64}, {0x36018, 64u | (6u << 16)}, {0x3601C, 0x444051F0},
  };
  CHECK(StateWrites(w.begin() + 2, w.begin() + 10) == uniforms);
  CHECK(board.fe.state_or(reg::kClConfig, 0) == (2u | (3u << 24)));
  CHECK(board.fe.state_or(reg::kVsIcacheInvalidate, 0) == 0x1F);
  CHECK(board.fe.state_or(reg::kPsTempRegisterControl, 0) == 3);
  CHECK(board.fe.state_or(0x01090, 0) == 4);                        // PS_NEWRANGE_HIGH = shader bytes / 16
  CHECK(board.fe.state_or(reg::kPsInstAddr, 0) == base + 768);
  CHECK(board.fe.state_or(reg::kShConfig, 0) == 2);                 // RTNE_ROUNDING
  CHECK(board.fe.state_or(reg::kVsIcacheControl, 0) == 1);
  CHECK(board.fe.state_or(reg::kPsIcacheCount, 0) == 3);
  CHECK(board.fe.state_or(reg::kPsInputCount, 0) == 0x1F01);
  CHECK(board.fe.state_or(reg::kVsOutputCount, 0) == 1);
  CHECK(board.fe.state_or(reg::kClThreadAllocation, 0) == 1);
  const std::vector<uint32_t> workgroup = {0xF, 5, 0xFFFFFFFF, 0, 0, 0x3FF, 0, 4, 1};
  for (uint32_t i = 0; i < 9; ++i) CHECK(board.fe.state_or(reg::kClWorkgroupCountX + 4 * i, 0xDEAD) == workgroup[i]);
  CHECK(board.fe.writes_to(reg::kClKicker) == std::vector<uint32_t>{0xBADABEEB});
  CHECK(w.back() == std::make_pair(reg::kGlFlushCache, 0xC20u));   // SHADER_L1 | UNK10 | UNK11, the last write before the WAIT
}

}  // namespace

int main() {
  test_setup_and_start();
  test_submit_3d();
  test_pipe_switch_2d();
  test_blt_return_block();
  test_galcore_options();
  test_wrap_around();
  test_sync_point();
  test_stop();
  test_refusals_leave_the_fe_idle();
  test_flop_reset();
  if (g_failed) {
    printf("VivGcRingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcRingTest: all passed\n");
  return 0;
}
