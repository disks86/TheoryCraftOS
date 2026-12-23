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

// The vendor front ends of GCSeries.md section 10 and 13 (VivGcFrontEnds.hpp): the 64-bit fence out and WAIT_FENCE (encodings, the ring's
// commit stamp and fence wait, executed by the FE model), the asynchronous BLT FE (descriptor queueing, the free count, HI_BLT_INTR, a BLT
// buffer whose fence releases a 3D submission), the multi-channel FE (ring programming before and after the MMU, descriptors, the full
// ring, the idle rule, opcode 0x16 streams), and the GC355 FE20 (every command's encoding, the VG reset sequence, start and MMU).
#include <stdint.h>
#include <stdio.h>
#include <utility>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeVivGcFe.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommandArea.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFrontEnds.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRing.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;
using Block = VivGcCommandArea::Block;
using StateWrites = std::vector<std::pair<uint32_t, uint32_t>>;
using Writes = std::vector<RegisterModel::Write>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kIdleBoth = (1u << 16) | (1u << 17);
constexpr uint32_t kGpuBase = 0x00100000;
constexpr uint32_t kUserState = 0x00A00;
constexpr uint32_t kSem = 0x701;
constexpr uint32_t kSemBlt = 0x1001;

struct Board {
  EventLog log;
  FakeDriverTime time{&log};
  RegisterModel hi{"hi", 0x4000, &log};
  DmaArena arena;
  VivGcCommandArea area;
  VivGcIdentity id;
  Block ring_block;
  FakeVivGcFe fe;

  explicit Board(bool fence64 = true, bool blt = false) {
    id.model = 0x7000;
    id.revision = 0x6214;
    id.set(kFeatures_Pipe3d);
    if (fence64) id.set(kMinor11_Fence64bit);
    if (blt) id.set(kMinor5_BltEngine);
    derive_decisions(id);
    hi.define(reg::kHiClockControl).read_only(kIdleBoth).reset_value(kIdleBoth);
    hi.define(reg::kHiIdleState).read_only().reset_value(0x7FFFFFFF);
    if (!area.initialize(arena)) abort();
    area.set_gpu_base(kGpuBase);
    ring_block = *area.allocate(VivGcRing::kBytes);
    fe.memory = [this](uint32_t address, uint32_t words) -> const uint32_t* { return at(address, words); };
    fe.memory_write = [this](uint32_t address, uint32_t words) -> uint32_t* { return at(address, words); };
  }
  uint32_t* at(uint32_t address, uint32_t words) {
    if (address < kGpuBase || address - kGpuBase >= VivGcCommandArea::kBytes || words * 4 > VivGcCommandArea::kBytes - (address - kGpuBase))
      return nullptr;
    return reinterpret_cast<uint32_t*>(driver::dma_pointer(area.physical_base() + (address - kGpuBase)));
  }
  ArrayView<uint32_t> ring_words() { return area.words(ring_block); }
  uint32_t ring_gpu() { return area.gpu_address(ring_block); }

  VivGcSubmission user_buffer(uint32_t value, uint32_t event) {
    const Block block = *area.allocate(64);
    ArrayView<uint32_t> words = area.words(block).first(VivGcCommandArea::user_copy_bytes(24) / 4);
    VivGcCommandWriter writer(words);
    writer.load_state(kUserState, value);
    writer.draw_primitives(cmd::Primitive::Triangles, 0, 1);
    VivGcSubmission s;
    s.buffer = words;
    s.buffer_gpu = area.gpu_address(block);
    s.pipe = Pipe::ThreeD;
    s.event = event;
    return s;
  }
  // An 8-byte fence in the command area.
  bool fence(VivGcFence64* fence) {
    const Block block = *area.allocate(64);
    return fence->attach(area.words(block).first(2).cast<uint64_t>(), area.gpu_address(block));
  }
};

// --- Encodings ----------------------------------------------------------------------------------------------------------------------------

void test_fence_encodings() {
  uint32_t words[32] = {};
  VivGcCommandWriter writer{ArrayView<uint32_t>(words)};
  emit_fence_out(writer, 0x12340008, 0x1122334455667788ull);
  CHECK(writer.ok() && writer.position() == kFenceOutUnits * 2);
  const uint32_t gl[6] = {0x08010000u | (0x3868 / 4), 0x12340008, 0x08010000u | (0x3898 / 4), 0x11223344, 0x08010000u | (0x386C / 4), 0x55667788};
  for (uint32_t i = 0; i < 6; ++i) CHECK(words[i] == gl[i]);

  VivGcCommandWriter blt{ArrayView<uint32_t>(words)};
  emit_blt_fence_out(blt, 0x40, 0x0000000200000001ull);
  CHECK(blt.ok() && blt.position() == kBltFenceOutUnits * 2);
  const uint32_t bw[10] = {0x08010000u | (0x140B8 / 4), 1, 0x08010000u | (0x140A4 / 4), 0x40, 0x08010000u | (0x140B4 / 4), 2,
                           0x08010000u | (0x140A8 / 4), 1, 0x08010000u | (0x140B8 / 4), 0};
  for (uint32_t i = 0; i < 10; ++i) CHECK(words[i] == bw[i]);

  VivGcCommandWriter wait{ArrayView<uint32_t>(words)};
  emit_wait_fence(wait, 0x1000, 0xAABBCCDD00000005ull, 300);
  CHECK(wait.ok() && wait.position() == kWaitFenceUnits * 2);
  CHECK(words[0] == (0x08010000u | (0x7F4 / 4)) && words[1] == 0xAABBCCDD);
  CHECK(words[2] == (0x08010000u | (0x7E8 / 4)) && words[3] == 5);
  CHECK(words[4] == ((0x0Fu << 27) | (2u << 16) | 300u) && words[5] == 0x1000);

  // Refusals: misaligned addresses, a WAITCOUNT above 16 bits.
  VivGcCommandWriter bad1{ArrayView<uint32_t>(words)};
  emit_fence_out(bad1, 0x1004, 1);
  CHECK(!bad1.ok() && bad1.position() == 0);
  VivGcCommandWriter bad2{ArrayView<uint32_t>(words)};
  emit_blt_fence_out(bad2, 0x1001, 1);
  CHECK(!bad2.ok() && bad2.position() == 0);
  VivGcCommandWriter bad3{ArrayView<uint32_t>(words)};
  emit_wait_fence(bad3, 0x1000, 1, 0x10000);
  CHECK(!bad3.ok() && bad3.position() == 0);
  VivGcCommandWriter bad4{ArrayView<uint32_t>(words)};
  emit_wait_fence(bad4, 0x1002, 1, 1);
  CHECK(!bad4.ok());
  // Truncation: a writer too short for the whole sequence fails.
  for (uint32_t room = 0; room < 6; room += 2) {
    VivGcCommandWriter shorter{ArrayView<uint32_t>(words).first(room)};
    emit_fence_out(shorter, 0x1000, 1);
    CHECK(!shorter.ok());
  }
}

void test_fence64() {
  Board board;
  VivGcFence64 fence;
  CHECK(!fence.attached() && fence.read() == 0);
  uint64_t two[2] = {};
  CHECK(!fence.attach(ArrayView<uint64_t>(two), 0x1000));        // two words
  CHECK(!fence.attach(ArrayView<uint64_t>(two).first(1), 0x1004));   // misaligned GPU address
  CHECK(!fence.attached());
  CHECK(board.fence(&fence));
  fence.reset(0x0123456789ABCDEFull);
  CHECK(fence.read() == 0x0123456789ABCDEFull);
  const uint32_t* words = board.at(fence.gpu_address(), 2);
  CHECK(words[0] == 0x89ABCDEF && words[1] == 0x01234567);   // little-endian, as the device writes it
}

// --- Ring: commit stamp and WAIT_FENCE ------------------------------------------------------------------------------------------------------

void test_commit_stamp() {
  {
    Board plain(false);
    VivGcFence64 fence;
    CHECK(plain.fence(&fence));
    VivGcRingOptions options;
    options.commit_stamp_address = fence.gpu_address();
    VivGcRing ring(plain.ring_words(), plain.ring_gpu(), plain.id, options);
    CHECK(!ring.setup(200));   // no FENCE_64BIT
    VivGcRingOptions odd;
    odd.commit_stamp_address = 0x1004;
    Board board;
    VivGcRing odd_ring(board.ring_words(), board.ring_gpu(), board.id, odd);
    CHECK(!odd_ring.setup(200));
  }
  for (const bool blt : {false, true}) {
    Board board(true, blt);
    VivGcFence64 fence;
    CHECK(board.fence(&fence));
    fence.reset(0);
    VivGcRingOptions options;
    options.commit_stamp_address = fence.gpu_address();
    options.blt_events = blt;
    VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id, options);
    CHECK(ring.setup(200));
    CHECK(board.fe.start(board.ring_gpu(), ring.start_prefetch()) == FakeVivGcFe::Stop::Idle);
    for (uint32_t job = 1; job <= 3; ++job) {
      board.fe.clear_record();
      CHECK(ring.submit(board.user_buffer(job, job)));
      CHECK(ring.last_commit_stamp() == job);
      CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
      CHECK(fence.read() == job);
      CHECK(board.fe.fence_writes.size() == 1 && board.fe.fence_writes[0] == std::make_pair(fence.gpu_address(), uint64_t{job}));
      // The stamp is written after the pipe finished (SEM + STALL FE->PE) and before the event.
      const auto& w = board.fe.writes;
      size_t sem = w.size(), fence_low = w.size(), event = w.size();
      for (size_t i = 0; i < w.size(); ++i) {
        if (w[i].first == reg::kGlSemaphoreToken && w[i].second == kSem && sem == w.size()) sem = i;
        if (w[i].first == (blt ? reg::kBltFenceOutDataLow : reg::kGlFenceOutDataLow)) fence_low = i;
        if (w[i].first == reg::kGlEvent) event = i;
      }
      CHECK(sem < fence_low && fence_low < event && event < w.size());
      CHECK(board.fe.violations.empty());
    }
    // Stamps keep counting across a new setup (after a reset): never reused.
    CHECK(ring.setup(200));
    CHECK(board.fe.start(board.ring_gpu(), ring.start_prefetch()) == FakeVivGcFe::Stop::Idle);
    CHECK(ring.submit(board.user_buffer(9, 9)));
    CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);
    CHECK(ring.last_commit_stamp() == 4 && fence.read() == 4);
  }
}

void test_ring_fence_wait() {
  Board board;
  VivGcFence64 fence;
  CHECK(board.fence(&fence));
  fence.reset(3);
  VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
  CHECK(ring.setup(200));
  CHECK(board.fe.start(board.ring_gpu(), ring.start_prefetch()) == FakeVivGcFe::Stop::Idle);
  CHECK(ring.submit(board.user_buffer(1, 1)));   // selects the pipe
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::Idle);

  // A submission that waits for the fence to reach 5: the FE stops at the WAIT_FENCE before the buffer runs.
  board.fe.clear_record();
  VivGcSubmission s = board.user_buffer(0x5555, 2);
  s.fence_wait.address = fence.gpu_address();
  s.fence_wait.value = 5;
  CHECK(ring.submit(s));
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::FenceWait);
  const StateWrites reference = {{reg::kFeFenceWaitDataHigh, 0}, {reg::kFeFenceWaitDataLow, 5}};
  CHECK(board.fe.writes == reference);
  fence.reset(4);
  CHECK(board.fe.resume_fence() == FakeVivGcFe::Stop::FenceWait);   // still below
  fence.reset(5);
  CHECK(board.fe.resume_fence() == FakeVivGcFe::Stop::Idle);
  CHECK(board.fe.writes.size() > 2 && board.fe.writes[2] == std::make_pair(kUserState, 0x5555u));
  CHECK(board.fe.events.size() == 1 && board.fe.events[0].id == 2);
  CHECK(board.fe.violations.empty());

  // A 64-bit reference: the high word counts.
  board.fe.clear_record();
  VivGcSubmission high = board.user_buffer(0x6666, 3);
  high.fence_wait.address = fence.gpu_address();
  high.fence_wait.value = 0x100000000ull;
  CHECK(ring.submit(high));
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::FenceWait);
  fence.reset(0x100000000ull);
  CHECK(board.fe.resume_fence() == FakeVivGcFe::Stop::Idle);
  CHECK(board.fe.violations.empty());

  // Refusals leave the FE idling where it was: a misaligned fence, and a core without FENCE_64BIT.
  const uint32_t wait = ring.last_wait_offset();
  const uint32_t wait_word = board.ring_words()[wait / 4];
  VivGcSubmission odd = board.user_buffer(7, 4);
  odd.fence_wait.address = fence.gpu_address() + 4;
  CHECK(!ring.submit(odd));
  CHECK(ring.last_wait_offset() == wait && board.ring_words()[wait / 4] == wait_word);
  Board plain(false);
  VivGcRing plain_ring(plain.ring_words(), plain.ring_gpu(), plain.id);
  CHECK(plain_ring.setup(200));
  VivGcSubmission no_feature = plain.user_buffer(8, 5);
  no_feature.fence_wait.address = 0x00100800;
  CHECK(!plain_ring.submit(no_feature));
  CHECK(plain_ring.pipe() == Pipe::None);
}

// --- Asynchronous BLT FE --------------------------------------------------------------------------------------------------------------------

struct AsyncBoard : Board {
  uint32_t avail = 4;
  std::vector<std::pair<uint32_t, uint32_t>> descriptors;
  uint32_t pending_start = 0;
  uint32_t blt_interrupt = 0;

  AsyncBoard() : Board(true, true) {
    id.set(kMinor10_AsyncBlt);
    hi.define(reg::kFeDescAvail).read_only().on_read([this](uint64_t) { return uint64_t{avail} | 0xFFFFFF80u; });   // bits 31:7 noise
    hi.define(reg::kFeDescStart).on_write([this](uint64_t v) { pending_start = static_cast<uint32_t>(v); });
    hi.define(reg::kFeDescEnd).on_write([this](uint64_t v) {
      descriptors.emplace_back(pending_start, static_cast<uint32_t>(v));
      if (avail) --avail;
    });
    hi.define(reg::kHiBltIntr).on_read([this](uint64_t) {
      const uint32_t value = blt_interrupt;
      blt_interrupt = 0;
      return uint64_t{value};
    });
  }
};

void test_async_blt_fe() {
  {
    Board plain;
    VivGcHardware hw(plain.hi, plain.id, plain.time);
    VivGcAsyncBltFe fe;
    CHECK(fe.initialize(hw) == FrontEndStatus::NotSupported && !fe.ready());
    CHECK(plain.hi.write_count() == 0);
    CHECK(fe.submit(hw, plain.time, 0x1000, 64, 0) == FrontEndStatus::NotReady);
  }
  AsyncBoard board;
  VivGcHardware hw(board.hi, board.id, board.time);
  VivGcAsyncBltFe fe;
  CHECK(fe.initialize(hw) == FrontEndStatus::Done && fe.ready() && fe.available() == 4);
  CHECK(board.hi.wrote_exactly({{VivGcAsyncBltFe::kInterruptEnable, 0xFFFFFFFFu}}));

  // A BLT buffer: some BLT state, the BLT fence out, the event. Executed by the FE model as a descriptor buffer.
  VivGcFence64 fence;
  CHECK(board.fence(&fence));
  fence.reset(0);
  const Block block = *board.area.allocate(256);
  ArrayView<uint32_t> words = board.area.words(block);
  VivGcCommandWriter writer(words);
  writer.load_state(reg::kBltEnable, 1);
  writer.load_state(reg::kBltSetCommand, 1);
  writer.load_state(reg::kBltEnable, 0);
  VivGcAsyncBltFe::emit_fence(writer, fence.gpu_address(), 7);
  VivGcAsyncBltFe::emit_event(writer, 30);
  CHECK(writer.ok());
  const uint32_t gpu = board.area.gpu_address(block);
  board.hi.clear_log();
  CHECK(fe.submit(hw, board.time, gpu, writer.bytes(), 1000) == FrontEndStatus::Done);
  CHECK(board.hi.wrote_exactly({{reg::kFeDescStart, gpu}, {reg::kFeDescEnd, gpu + writer.bytes()}}));
  CHECK(fe.available() == 3 && fe.submitted() == 1);
  CHECK(board.descriptors.size() == 1);
  CHECK(board.fe.run_buffer(board.descriptors[0].first, board.descriptors[0].second) == FakeVivGcFe::Stop::Drained);
  CHECK(fence.read() == 7 && board.fe.violations.empty());
  CHECK(board.fe.events.size() == 1 && board.fe.events[0].id == 30 && board.fe.events[0].source == 4);   // FROM_BLT

  // The interrupt: HI_BLT_INTR bits 30:0 (bit 31 ignored), then FE_DESC_AVAIL re-read.
  board.blt_interrupt = 0xC0000000u;
  const VivGcInterruptCause cause = read_interrupt(board.hi, true);
  CHECK(cause.blt_events == 0x40000000u && cause.events == 0);
  board.avail = 4;
  fe.refresh(hw);
  CHECK(fe.available() == 4);

  // The 3D FE waits on the BLT fence (section 10 step 4): a ring submission with a fence wait for value 8 stops until the next BLT buffer
  // writes 8.
  VivGcRing ring(board.ring_words(), board.ring_gpu(), board.id);
  CHECK(ring.setup(200));
  CHECK(board.fe.start(board.ring_gpu(), ring.start_prefetch()) == FakeVivGcFe::Stop::Idle);
  VivGcSubmission s = board.user_buffer(0x3D, 2);
  s.fence_wait.address = fence.gpu_address();
  s.fence_wait.value = 8;
  CHECK(ring.submit(s));
  CHECK(board.fe.resume() == FakeVivGcFe::Stop::FenceWait);
  VivGcCommandWriter second(words);
  VivGcAsyncBltFe::emit_fence(second, fence.gpu_address(), 8);
  VivGcAsyncBltFe::emit_event(second, 1);
  CHECK(second.ok());
  CHECK(fe.submit(hw, board.time, gpu, second.bytes(), 1000) == FrontEndStatus::Done);
  CHECK(board.fe.run_buffer(gpu, gpu + second.bytes()) == FakeVivGcFe::Stop::Drained);
  CHECK(board.fe.resume_fence() == FakeVivGcFe::Stop::Idle);
  CHECK(board.fe.violations.empty());

  // No free descriptor: polled every kPollUs until one frees up, or Busy after the timeout (nothing written).
  board.avail = 0;
  fe.refresh(hw);
  board.hi.clear_log();
  CHECK(fe.submit(hw, board.time, gpu, 64, 1000) == FrontEndStatus::Busy);
  CHECK(board.hi.writes().empty() && board.hi.read_count(reg::kFeDescAvail) > 10);
  board.time.at(500, [&] { board.avail = 2; });
  CHECK(fe.submit(hw, board.time, gpu, 64, 1000) == FrontEndStatus::Done);
  CHECK(fe.available() == 1);

  // Bad buffers: empty, misaligned start or length, past 4 GiB.
  CHECK(fe.submit(hw, board.time, gpu, 0, 0) == FrontEndStatus::BadBuffer);
  CHECK(fe.submit(hw, board.time, gpu + 4, 64, 0) == FrontEndStatus::BadBuffer);
  CHECK(fe.submit(hw, board.time, gpu, 60, 0) == FrontEndStatus::BadBuffer);
  CHECK(fe.submit(hw, board.time, 0xFFFFFFF8u, 16, 0) == FrontEndStatus::BadBuffer);
  CHECK(fe.submit(hw, board.time, 0xFFFFFFF8u, 8, 0) == FrontEndStatus::Done);   // ends exactly at 4 GiB
  // The event range of HI_BLT_INTR.
  uint32_t small[8] = {};
  VivGcCommandWriter bad{ArrayView<uint32_t>(small)};
  VivGcAsyncBltFe::emit_event(bad, 31);
  CHECK(!bad.ok() && bad.position() == 0);
}

// --- Multi-channel FE ----------------------------------------------------------------------------------------------------------------------

struct McfeBoard : Board {
  std::vector<Block> rings;
  McfeBoard() : Board(true, false) { id.set(kMinor10_Mcfe); }
  bool add(VivGcMcfe& mcfe, uint32_t channel, bool priority) {
    const Block b = *area.allocate(VivGcMcfe::kRingBytes);
    rings.push_back(b);
    return mcfe.add_ring(channel, priority, area.words(b), area.physical(b), area.gpu_address(b));
  }
};

void test_mcfe_rings() {
  McfeBoard board;
  VivGcHardware hw(board.hi, board.id, board.time);
  VivGcMcfe mcfe;
  CHECK(mcfe.program(hw, false) == FrontEndStatus::NotReady);   // no ring
  // add_ring refusals.
  const Block b = *board.area.allocate(VivGcMcfe::kRingBytes);
  ArrayView<uint32_t> words = board.area.words(b);
  CHECK(!mcfe.add_ring(0, true, words, board.area.physical(b), board.area.gpu_address(b)));            // no priority ring on channel 0
  CHECK(!mcfe.add_ring(VivGcMcfe::kMaxChannels, false, words, board.area.physical(b), board.area.gpu_address(b)));
  CHECK(!mcfe.add_ring(1, false, words.first(512), board.area.physical(b), board.area.gpu_address(b)));   // not 4 KiB
  CHECK(!mcfe.add_ring(1, false, words, board.area.physical(b) + 8, board.area.gpu_address(b)));       // not 64-byte aligned
  CHECK(!mcfe.add_ring(1, false, words, uint64_t{1} << 32, board.area.gpu_address(b)));                 // above 4 GiB
  CHECK(!mcfe.add_ring(1, false, words, board.area.physical(b), board.area.gpu_address(b) + 32));
  CHECK(mcfe.add_ring(0, false, words, board.area.physical(b), board.area.gpu_address(b)));
  CHECK(!mcfe.add_ring(0, false, words, board.area.physical(b), board.area.gpu_address(b)));            // twice
  CHECK(board.add(mcfe, 2, false) && board.add(mcfe, 2, true));

  // Not an MCFE core: nothing written.
  {
    Board plain;
    VivGcHardware plain_hw(plain.hi, plain.id, plain.time);
    CHECK(mcfe.program(plain_hw, false) == FrontEndStatus::NotSupported && plain.hi.write_count() == 0);
  }

  // Before the MMU: physical addresses; the write pointer starts at the hardware read pointer.
  board.hi.poke(VivGcMcfe::kStandardRead + 8, 17);
  board.hi.poke(VivGcMcfe::kPriorityRead + 8, 0x205);   // 0x205 & 511 = 5
  CHECK(mcfe.program(hw, false) == FrontEndStatus::Done && mcfe.ready());
  const uint32_t p0 = static_cast<uint32_t>(board.area.physical(b));
  const uint32_t p2 = static_cast<uint32_t>(board.area.physical(board.rings[0])), p2p = static_cast<uint32_t>(board.area.physical(board.rings[1]));
  CHECK(board.hi.wrote_exactly({{0x2400, p0}, {0x2500, 9}, {0x2408, p2}, {0x2508, 9}, {0x2808, p2p}, {0x2908, 9}, {reg::kHiIntrEnbl, 0xFFFFFFFFu}}));
  CHECK(mcfe.write_pointer(0, false) == 0 && mcfe.write_pointer(2, false) == 17 && mcfe.write_pointer(2, true) == 5);
  // After the MMU: GPU addresses.
  board.hi.clear_log();
  CHECK(mcfe.program(hw, true) == FrontEndStatus::Done);
  CHECK(board.hi.wrote_exactly({{0x2400, board.area.gpu_address(b)}, {0x2500, 9}, {0x2408, board.area.gpu_address(board.rings[0])}, {0x2508, 9},
                                {0x2808, board.area.gpu_address(board.rings[1])}, {0x2908, 9}, {reg::kHiIntrEnbl, 0xFFFFFFFFu}}));

  // Submissions: descriptor {start, end} at the write pointer, written back, then the new write pointer.
  board.hi.clear_log();
  CHECK(mcfe.submit(hw, board.time, 2, false, 0x00200000, 0x40, 0) == FrontEndStatus::Done);
  ArrayView<uint32_t> ring2 = board.area.words(board.rings[0]);
  CHECK(ring2[17 * 2] == 0x00200000 && ring2[17 * 2 + 1] == 0x00200040);
  CHECK(board.hi.wrote_exactly({{0x2608, 18}}));
  CHECK(mcfe.submit(hw, board.time, 2, true, 0x00300000, 0x80, 0) == FrontEndStatus::Done);
  CHECK(board.area.words(board.rings[1])[5 * 2 + 1] == 0x00300080);
  CHECK(board.hi.writes_to(0x2A08) == std::vector<uint64_t>{6});
  // Bad channel or buffer.
  CHECK(mcfe.submit(hw, board.time, 1, false, 0x1000, 8, 0) == FrontEndStatus::BadChannel);
  CHECK(mcfe.submit(hw, board.time, 0, true, 0x1000, 8, 0) == FrontEndStatus::BadChannel);
  CHECK(mcfe.submit(hw, board.time, 99, false, 0x1000, 8, 0) == FrontEndStatus::BadChannel);
  CHECK(mcfe.submit(hw, board.time, 0, false, 0x1004, 8, 0) == FrontEndStatus::BadBuffer);
  CHECK(mcfe.submit(hw, board.time, 0, false, 0x1000, 0, 0) == FrontEndStatus::BadBuffer);

  // Idle: HI_IDLE_STATE | bit 14 = 0x7FFFFFFF and read == write on every ring of the channel.
  CHECK(!mcfe.channel_idle(hw, 2));                           // the hardware has not read them yet
  board.hi.poke(VivGcMcfe::kStandardRead + 8, 18);
  CHECK(!mcfe.channel_idle(hw, 2));                           // the priority ring is still behind
  board.hi.poke(VivGcMcfe::kPriorityRead + 8, 6);
  CHECK(mcfe.channel_idle(hw, 2));
  board.hi.poke(reg::kHiIdleState, 0x7FFFBFFF);               // MC (bit 14) busy does not count
  CHECK(mcfe.channel_idle(hw, 2));
  board.hi.poke(reg::kHiIdleState, 0x7FFFFFFE);               // FE busy
  CHECK(!mcfe.channel_idle(hw, 2));
  board.hi.poke(reg::kHiIdleState, 0x7FFFFFFF);
  CHECK(mcfe.channel_idle(hw, 0));
}

void test_mcfe_full_ring_and_stream() {
  McfeBoard board;
  VivGcHardware hw(board.hi, board.id, board.time);
  VivGcMcfe mcfe;
  CHECK(board.add(mcfe, 0, false));
  CHECK(mcfe.program(hw, true) == FrontEndStatus::Done);
  // 511 descriptors fit (one slot stays free to tell full from empty); the 512th waits for the read pointer.
  for (uint32_t i = 0; i < VivGcMcfe::kDescriptors - 1; ++i) CHECK(mcfe.submit(hw, board.time, 0, false, 0x1000, 8, 0) == FrontEndStatus::Done);
  CHECK(mcfe.write_pointer(0, false) == 511);
  const uint64_t writes = board.hi.write_count();
  CHECK(mcfe.submit(hw, board.time, 0, false, 0x1000, 8, 500) == FrontEndStatus::Busy);
  CHECK(board.hi.write_count() == writes);
  board.time.at(200, [&] { board.hi.poke(VivGcMcfe::kStandardRead, 3); });
  CHECK(mcfe.submit(hw, board.time, 0, false, 0x1000, 8, 500) == FrontEndStatus::Done);
  CHECK(mcfe.write_pointer(0, false) == 0);   // wrapped
  CHECK(board.hi.writes_to(VivGcMcfe::kStandardWrite).back() == 0);

  // An MCFE command buffer: states, a semaphore pair and the event (opcode 0x16 with its NOP word), run as a descriptor buffer.
  const Block block = *board.area.allocate(128);
  VivGcCommandWriter writer(board.area.words(block));
  writer.load_state(kUserState, 0x77);
  VivGcMcfe::emit_send_semaphore(writer, 3);
  VivGcMcfe::emit_wait_semaphore(writer, 4);
  VivGcMcfe::emit_event(writer, 12);
  CHECK(writer.ok());
  const uint32_t* w = board.area.words(block).data();
  CHECK(w[2] == ((0x16u << 27) | (0x002u << 16) | 3u) && w[3] == 0x18000000u);
  CHECK(w[4] == ((0x16u << 27) | (0x003u << 16) | 4u) && w[6] == ((0x16u << 27) | (0x006u << 16) | 12u));
  const uint32_t gpu = board.area.gpu_address(block);
  CHECK(board.fe.run_buffer(gpu, gpu + writer.bytes()) == FakeVivGcFe::Stop::Drained);
  CHECK(board.fe.events.size() == 1 && board.fe.events[0].id == 12);
  CHECK(board.fe.semaphores_sent == std::vector<uint32_t>{3} && board.fe.semaphores_waited == std::vector<uint32_t>{4});
  CHECK(board.fe.violations.empty());
  // Out-of-range arguments.
  uint32_t small[8] = {};
  VivGcCommandWriter bad{ArrayView<uint32_t>(small)};
  VivGcMcfe::emit_send_semaphore(bad, 0xFFFF);
  CHECK(!bad.ok());
  VivGcCommandWriter bad2{ArrayView<uint32_t>(small)};
  VivGcMcfe::emit_event(bad2, 32);
  CHECK(!bad2.ok());
  // A WAIT/LINK in a descriptor buffer is what this FE does not have: the model flags it.
  VivGcCommandWriter wl(board.area.words(block));
  wl.wait(10);
  CHECK(board.fe.run_buffer(gpu, gpu + wl.bytes()) == FakeVivGcFe::Stop::Drained && !board.fe.violations.empty());
}

// --- FE20 ---------------------------------------------------------------------------------------------------------------------------------

void test_fe20_encoding() {
  uint32_t words[64] = {};
  VivGcFe20Writer writer{ArrayView<uint32_t>(words)};
  const uint32_t values[3] = {0xA, 0xB, 0xC};
  writer.states(0x0A00, 1, ArrayView<const uint32_t>(values));
  CHECK(writer.position() == 4);   // header + 3 values = 16 bytes
  CHECK(words[0] == ((0x3u << 28) | (3u << 16) | (1u << 12) | (0x0A00 / 4)) && words[1] == 0xA && words[3] == 0xC);
  writer.state(0x0A10, 0x55);
  CHECK(writer.position() == 6 && words[4] == ((0x3u << 28) | (1u << 16) | (0x0A10 / 4)) && words[5] == 0x55);
  writer.fetch(12, 0x00400000);
  CHECK(words[6] == ((0x5u << 28) | 12u) && words[7] == 0x00400000);
  writer.call(3, 0x00500008);
  CHECK(words[8] == ((0x6u << 28) | 3u) && words[9] == 0x00500008);
  writer.ret();
  CHECK(words[10] == (0x7u << 28) && words[11] == 0);
  writer.restart(0, 0x00600000);
  CHECK(words[12] == ((0x9u << 28) | (1u << 24)) && words[13] == 0x00600000);
  writer.restart(5, 0x00600000);
  CHECK(words[14] == ((0x9u << 28) | 5u));
  writer.end(17);
  CHECK(words[16] == 17u && words[17] == 0);
  writer.event_vg21(4, fe20::EventSource::Tessellator2);
  CHECK(words[18] == ((0x3u << 28) | (1u << 16) | (0x3804 / 4)) && words[19] == (4u | (0x12u << 8)));
  writer.event_legacy(5, fe20::LegacySource::Pe);
  CHECK(words[21] == (5u | 0x40u));
  writer.event_legacy(6, fe20::LegacySource::Fe);
  CHECK(words[23] == (6u | 0x20u));
  writer.flush_mmu();
  CHECK(words[24] == ((0x3u << 28) | (1u << 16) | (0x3810 / 4)) && words[25] == 0x1F);
  CHECK(writer.ok() && writer.bytes() == 104);

  // Refusals: each leaves the writer failed and writes nothing more.
  struct Bad {
    const char* what;
    void (*emit)(VivGcFe20Writer&);
  };
  static const uint32_t one = 1;
  static const Bad bad[] = {
      {"misaligned state", [](VivGcFe20Writer& w) { w.state(0x0A02, 1); }},
      {"state beyond 12 bits", [](VivGcFe20Writer& w) { w.state(0x4000, 1); }},
      {"run past the state space", [](VivGcFe20Writer& w) { const uint32_t v[2] = {1, 2}; w.states(0x3FFC, 0, ArrayView<const uint32_t>(v)); }},
      {"pipe 4", [](VivGcFe20Writer& w) { w.states(0x10, 4, ArrayView<const uint32_t>(&one, 1)); }},
      {"no values", [](VivGcFe20Writer& w) { w.states(0x10, 0, ArrayView<const uint32_t>()); }},
      {"fetch 0", [](VivGcFe20Writer& w) { w.fetch(0, 0x1000); }},
      {"fetch count above 21 bits", [](VivGcFe20Writer& w) { w.fetch(0x200000, 0x1000); }},
      {"misaligned fetch", [](VivGcFe20Writer& w) { w.call(1, 0x1004); }},
      {"restart misaligned", [](VivGcFe20Writer& w) { w.restart(1, 0x1001); }},
      {"interrupt 32", [](VivGcFe20Writer& w) { w.end(32); }},
      {"event 32", [](VivGcFe20Writer& w) { w.event_vg21(32, fe20::EventSource::PixelEngine); }},
  };
  for (const Bad& b : bad) {
    uint32_t space[16] = {};
    VivGcFe20Writer w{ArrayView<uint32_t>(space)};
    b.emit(w);
    if (w.ok() || w.position() != 0) printf("  refused case: %s\n", b.what);
    CHECK(!w.ok() && w.position() == 0);
  }
  // Truncation: a STATE with 3 values needs 4 words; a FETCH 2.
  uint32_t three[3] = {};
  VivGcFe20Writer tight{ArrayView<uint32_t>(three)};
  tight.states(0x10, 0, ArrayView<const uint32_t>(values));
  CHECK(!tight.ok() && tight.position() == 0);
  VivGcFe20Writer one_word{ArrayView<uint32_t>(three).first(1)};
  one_word.fetch(1, 0x1000);
  CHECK(!one_word.ok());
}

void test_vg_core() {
  Board board;
  board.id.set(kFeatures_PipeVg);
  CHECK(!VivGcVgCore::has_fe20(board.id));
  board.id.set(kFeatures_Fe20);
  CHECK(VivGcVgCore::has_fe20(board.id) && !VivGcVgCore::vg21(board.id));
  board.id.set(kMinor0_Vg21);
  CHECK(VivGcVgCore::vg21(board.id));
  VivGcHardware hw(board.hi, board.id, board.time);
  VivGcVgCore vg(hw, board.time);

  // The reset sequence: PM_MODULE_CONTROLS = 0, 1 ms, ISOLATE, ISOLATE | SOFT_RESET, 1 ms, ISOLATE, 0; then the idle checks.
  board.hi.poke(reg::kHiClockControl, kIdleBoth | 0x100);   // FSCALE bits kept
  board.hi.clear_log();
  board.log.clear();
  CHECK(vg.soft_reset() && vg.reset_attempts() == 1);
  const uint32_t isolate = 1u << 19, reset = 1u << 12;
  CHECK(board.hi.wrote_exactly({{reg::kPmModuleControls, 0},
                                {reg::kHiClockControl, kIdleBoth | 0x100 | isolate},
                                {reg::kHiClockControl, kIdleBoth | 0x100 | isolate | reset},
                                {reg::kHiClockControl, kIdleBoth | 0x100 | isolate},
                                {reg::kHiClockControl, kIdleBoth | 0x100}}));
  CHECK(board.log.in_order({"hi w 0x104 0x0", "delay 1000", "hi w 0x0 0xb0100", "hi w 0x0 0xb1100", "delay 1000", "hi w 0x0 0xb0100"}));
  // Not idle on the first attempt: repeated.
  board.hi.define(reg::kHiIdleState).read_only().reset_value(0x7FFFFFFF).script({0x7FFFFFFE});
  CHECK(vg.soft_reset() && vg.reset_attempts() == 2);
  // Never idle: false after the time limit.
  board.hi.define(reg::kHiIdleState).read_only().reset_value(0x7FFFFFFE);
  board.hi.reset();
  CHECK(!vg.soft_reset() && vg.reset_attempts() > 1);

  // MMU, events, FE start.
  board.hi.clear_log();
  vg.write_page_table(0x40000000);
  vg.enable_events(0x0000FFFF);
  CHECK(vg.start(0x00100040, 6));
  CHECK(board.hi.wrote_exactly({{0x400, 0x40000000}, {0x404, 0x40000000}, {0x408, 0x40000000}, {0x40C, 0x40000000}, {0x410, 0x40000000},
                                {reg::kHiIntrEnbl, 0xFFFF}, {0x500, 0x00100040}, {0x504, 6}}));
  board.hi.clear_log();
  CHECK(!vg.start(0x00100008, 6));         // not 64-byte aligned
  CHECK(!vg.start(0x00100040, 0));
  CHECK(!vg.start(0x00100040, 0x200000));
  CHECK(board.hi.write_count() == 0);
}

void test_status_names() {
  for (const FrontEndStatus s : {FrontEndStatus::Done, FrontEndStatus::NotSupported, FrontEndStatus::NotReady, FrontEndStatus::BadBuffer,
                                 FrontEndStatus::BadChannel, FrontEndStatus::Busy})
    CHECK(front_end_status_name(s)[0] != 0);
}

}  // namespace

int main() {
  test_fence_encodings();
  test_fence64();
  test_commit_stamp();
  test_ring_fence_wait();
  test_async_blt_fe();
  test_mcfe_rings();
  test_mcfe_full_ring_and_stream();
  test_fe20_encoding();
  test_vg_core();
  test_status_names();
  if (g_failed) {
    printf("VivGcFrontEndsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcFrontEndsTest: all passed\n");
  return 0;
}
