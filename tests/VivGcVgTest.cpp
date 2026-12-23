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

// A GC355-class VG core (PIPE_VG with FE20) driven by VivGcGpu on the board of tests/FakeVivGcBoard.hpp, whose FE20 model runs the jobs
// (GCSeries.md section 13, with sections 9, 14 and 15): start with the VG reset and no ring, the MMUv1 table and linear window restored with
// the first job, each job's block (TLB flush, the user's stream, the pixel-engine event in the VG21 and the older form, END raising the stop
// id), one job on FE20 at a time with the next started by the stop interrupt, polled and interrupt-driven completion, a stop bit before or
// with the completion, spurious stop bits, the user-stream check (check_fe20_stream, with truncations and bit flips), refused pipes and
// performance requests, the hang check with the VG reset, the dump and the resubmission, runtime and system power management, throttling,
// stop() with FE20 busy, and a restart.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeVivGcBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcDump.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;
using driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kPipeVgBit = 1u << 26, kFe20Bit = 1u << 28, kVg21Bit = 1u << 18;
constexpr uint32_t kFlushMmu = 0x3810;

FakeVivGcBoard::Chip gc355(bool vg21) {
  FakeVivGcBoard::Chip chip;
  chip.model = 0x355;
  chip.revision = 0x1215;
  chip.features = kPipeVgBit | kFe20Bit;
  chip.minor[0] = vg21 ? kVg21Bit : 0;
  return chip;
}

// A VG stream: STATE marker = value (8 bytes), and optionally more values in one STATE.
std::vector<uint32_t> vg_stream(uint32_t value, uint32_t extra_values = 0) {
  std::vector<uint32_t> words(2 + extra_values + 2, 0);
  VivGcFe20Writer writer(ArrayView<uint32_t>(words.data(), words.size()));
  std::vector<uint32_t> values(1 + extra_values, value);
  writer.states(FakeVivGcBoard::kMarkerState, 0, ArrayView<const uint32_t>(values.data(), values.size()));
  words.resize(writer.position());
  return words;
}

SubmitStatus submit_vg(VivGcGpu& gpu, uint32_t value, uint64_t* fence, Pipe pipe = Pipe::Vg) {
  const std::vector<uint32_t> words = vg_stream(value);
  VivGcJob job;
  job.stream = ArrayView<const uint32_t>(words.data(), words.size());
  job.pipe = pipe;
  return gpu.submit(job, fence);
}

// The FE writes of one job, in order, from the board's record.
std::vector<std::pair<uint32_t, uint32_t>> writes(FakeVivGcBoard& board) { return board.fe.writes; }

void test_start_and_one_job(bool vg21, bool interrupts) {
  FakeVivGcBoard board(gc355(vg21));
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(interrupts)) == StartStatus::Done);
  CHECK(gpu.vg_core() && gpu.interrupt_driven() == interrupts);
  CHECK(gpu.identity().model == 0x355 && gpu.identity().mmu == MmuVersion::V1);
  CHECK(VivGcVgCore::has_fe20(gpu.identity()) && VivGcVgCore::vg21(gpu.identity()) == vg21);
  // The VG reset ran (one reset), the 3D FE was never started and no ring exists: nothing written to FE_COMMAND_CONTROL.
  CHECK(board.resets == 1 && board.starts == 0 && board.fe20_starts == 0);
  CHECK(board.gc.writes_to(reg::kFeCommandControl).empty());
  CHECK(board.gc.writes_to(reg::kPmModuleControls).size() >= 1 && board.gc.writes_to(reg::kPmModuleControls)[0] == 0);
  CHECK(!board.gc.writes_to(reg::kHiIntrEnbl).empty() && board.gc.writes_to(reg::kHiIntrEnbl).back() == 0xFFFFFFFFu);

  uint64_t fence = 0;
  CHECK(submit_vg(gpu, 0x51, &fence) == SubmitStatus::Done && fence == 1);
  CHECK(gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  CHECK(board.violations().empty());
  // The MMU: the linear window and the MMUv1 table, once.
  CHECK(board.gc.writes_to(reg::kMcMmuFePageTable).size() == 1 && board.gc.writes_to(reg::kMcMmuFePageTable)[0] == gpu.address_space()->root());
  CHECK(board.gc.writes_to(reg::kMcMmuRaPageTable).size() == 1 && board.gc.writes_to(reg::kMcMemoryBaseAddrFe).size() == 1);
  // The block: flush, the stream, the PE event, END (4 commands), started at a 64-byte aligned address through 0x500/0x504.
  CHECK(board.fe20_starts == 1 && board.fe20_runs.size() == 1);
  if (board.fe20_runs.size() == 1) CHECK((board.fe20_runs[0].first & 63) == 0 && board.fe20_runs[0].second == 4);
  CHECK(board.gc.writes_to(0x500).size() == 1 && board.gc.writes_to(0x504).size() == 1 && board.gc.writes_to(0x504)[0] == 4);
  const std::vector<std::pair<uint32_t, uint32_t>> w = writes(board);
  CHECK(w.size() == 3);
  if (w.size() == 3) {
    CHECK(w[0] == (std::pair<uint32_t, uint32_t>{kFlushMmu, 0x1F}));
    CHECK(w[1] == (std::pair<uint32_t, uint32_t>{FakeVivGcBoard::kMarkerState, 0x51}));
    CHECK(w[2].first == FakeVivGcBoard::kGlEvent);
    const uint32_t event = w[2].second & 0x1F;
    CHECK(event < kVgStopEvent);
    // VG21: EVENT_ID | SOURCE 0x07 (pixel engine and rasteriser); older cores: FROM_PE.
    CHECK(w[2].second == (vg21 ? (event | (0x07u << 8)) : (event | (1u << 6))));
  }
  CHECK(gpu.completed_fence() == 1 && gpu.jobs_in_flight() == 0);
  const VivGcStatistics stats = gpu.statistics();
  CHECK(stats.jobs_done == 1 && stats.vg_starts == 1 && stats.spurious_events == 0 && stats.hangs == 0);
  // FE_DMA_ADDRESS followed the FE to after its END.
  if (board.fe20_runs.size() == 1) CHECK(board.gc.peek(reg::kFeDmaAddress) == board.fe20_runs[0].first + 4 * 8);
  gpu.stop();
  CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0);
}

void test_queue_one_at_a_time() {
  FakeVivGcBoard board(gc355(true));
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  // Four jobs go in before the core runs: the first is started at once, the others wait for the stop interrupt of the one before.
  uint64_t fences[6] = {};
  for (uint32_t i = 0; i < 4; ++i) CHECK(submit_vg(gpu, 0x60 + i, &fences[i]) == SubmitStatus::Done);
  CHECK(gpu.jobs_in_flight() == 4 && gpu.statistics().vg_starts == 1);
  CHECK(board.gc.writes_to(0x504).size() == 1);
  // A fifth and sixth wait for a slot (at most four in flight).
  CHECK(submit_vg(gpu, 0x64, &fences[4]) == SubmitStatus::Done && submit_vg(gpu, 0x65, &fences[5]) == SubmitStatus::Done);
  for (uint32_t i = 0; i < 6; ++i) CHECK(gpu.wait(fences[i], 2'000'000) == FenceStatus::Done);
  CHECK(board.markers() == (std::vector<uint32_t>{0x60, 0x61, 0x62, 0x63, 0x64, 0x65}));
  CHECK(board.fe20_starts == 6 && gpu.statistics().vg_starts == 6 && gpu.statistics().jobs_done == 6);
  // Every run was one whole block, and no two jobs ran at once (each start came after the previous END).
  for (const auto& run : board.fe20_runs) CHECK((run.first & 63) == 0 && run.second == 4);
  CHECK(board.violations().empty());
  gpu.stop();
}

void test_stop_bit_order_and_spurious() {
  FakeVivGcBoard board(gc355(true));
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  board.hold_events = true;
  uint64_t f1 = 0, f2 = 0;
  CHECK(submit_vg(gpu, 1, &f1) == SubmitStatus::Done && submit_vg(gpu, 2, &f2) == SubmitStatus::Done);
  CHECK(gpu.wait(f1, 50'000) == FenceStatus::TimedOut);
  // FE20 ran the first job only: its completion event and the stop id are held.
  CHECK(board.fe20_starts == 1 && board.held.size() == 2);
  if (board.held.size() == 2) CHECK(board.held[0] < kVgStopEvent && board.held[1] == kVgStopEvent);
  // The stop bit alone: FE20 is free, the second job starts, but the first is not complete.
  const uint32_t completion = board.held.empty() ? 0 : board.held[0];
  board.held = {kVgStopEvent};
  board.deliver_held();
  gpu.poll();
  CHECK(gpu.statistics().vg_starts == 2 && gpu.completed_fence() == 0 && gpu.jobs_in_flight() == 2);
  // Then the first job's completion: fence 1; the second's events (completion and stop in one word) then complete it.
  board.raise(1u << completion);
  gpu.poll();
  CHECK(gpu.wait(f1, 0) == FenceStatus::Done && gpu.completed_fence() == 1);
  board.tick();
  CHECK(board.held.size() == 2);
  board.deliver_held();
  CHECK(gpu.wait(f2, 100'000) == FenceStatus::Done && gpu.jobs_in_flight() == 0);
  CHECK(gpu.statistics().spurious_events == 0);
  // A stop bit with FE20 not running is spurious and changes nothing.
  board.hold_events = false;
  board.raise(1u << kVgStopEvent);
  gpu.poll();
  CHECK(gpu.statistics().spurious_events == 1 && gpu.statistics().vg_starts == 2);
  // The stop id is never a job's event: 29 jobs in a row never use it.
  for (uint32_t i = 0; i < 29; ++i) {
    uint64_t fence = 0;
    CHECK(submit_vg(gpu, 0x100 + i, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  }
  for (const auto& write : board.fe.writes)
    if (write.first == FakeVivGcBoard::kGlEvent) CHECK((write.second & 0x1F) != kVgStopEvent);
  CHECK(board.violations().empty());
  gpu.stop();
}

void test_stream_check() {
  // Accepted: STATE commands of any length (padded), on any pipe, away from the kernel's states.
  std::vector<uint32_t> words(32, 0);
  VivGcFe20Writer writer(ArrayView<uint32_t>(words.data(), words.size()));
  const uint32_t three[3] = {1, 2, 3};
  writer.state(0x0C00, 5);
  writer.states(0x0A00, 2, ArrayView<const uint32_t>(three, 3));
  writer.states(reg::kGlEvent, 1, ArrayView<const uint32_t>(three, 1));   // GL_EVENT's offset on pipe 1 is another state
  writer.state(0x3FFC, 7);                                                // the last state
  CHECK(writer.ok());
  const ArrayView<const uint32_t> good(words.data(), writer.position());
  CHECK(check_fe20_stream(good).error == StreamError::None);

  struct Case {
    const char* name;
    std::vector<uint32_t> stream;
    StreamError error;
    uint32_t word;
  };
  const uint32_t state = 0x3u << 28;
  const std::vector<Case> cases = {
      {"odd length", {state | (1u << 16) | 0x300, 1, 0}, StreamError::Misaligned, 0},
      {"END", {0, 0}, StreamError::ForbiddenCommand, 0},
      {"FETCH", {0x5u << 28 | 1, 0x1000}, StreamError::ForbiddenCommand, 0},
      {"CALL after a state", {state | (1u << 16) | 0x300, 1, 0x6u << 28 | 1, 0x1000}, StreamError::ForbiddenCommand, 2},
      {"RETURN", {0x7u << 28, 0}, StreamError::ForbiddenCommand, 0},
      {"RESTART", {0x9u << 28 | (1u << 24), 0}, StreamError::ForbiddenCommand, 0},
      {"unknown opcode", {0xFu << 28, 0}, StreamError::ForbiddenCommand, 0},
      {"no values", {state | 0x300, 0}, StreamError::ForbiddenCommand, 0},
      {"bits 15:14", {state | (1u << 16) | (1u << 14) | 0x300, 1}, StreamError::ForbiddenCommand, 0},
      {"past the state space", {state | (2u << 16) | 0xFFF, 1, 2, 0}, StreamError::ForbiddenCommand, 0},
      {"values past the end", {state | (3u << 16) | 0x300, 1}, StreamError::Overrun, 0},
      {"GL_EVENT", {state | (1u << 16) | (reg::kGlEvent / 4), 0}, StreamError::KernelState, 0},
      {"a run over GL_EVENT", {state | (3u << 16) | (reg::kGlEvent / 4 - 1), 1, 2, 3}, StreamError::KernelState, 0},
      {"GL_FLUSH_MMU", {state | (1u << 16) | (kFlushMmu / 4), 0x1F}, StreamError::KernelState, 0},
  };
  for (const Case& c : cases) {
    const StreamCheck check = check_fe20_stream(ArrayView<const uint32_t>(c.stream.data(), c.stream.size()));
    if (check.error != c.error || check.word != c.word) printf("case %s: error %u word %u\n", c.name, unsigned(check.error), check.word);
    CHECK(check.error == c.error && check.word == c.word);
  }
  CHECK(check_fe20_stream(ArrayView<const uint32_t>(cases[11].stream.data(), 2)).state == reg::kGlEvent);
  CHECK(check_fe20_stream(ArrayView<const uint32_t>(cases[13].stream.data(), 2)).state == kFlushMmu);
  CHECK(stream_error_name(StreamError::KernelState)[0] != 0);
  // Truncations: every shorter prefix of an even length either is a whole stream or is refused, never read past.
  for (uint64_t length = 0; length < good.size(); length += 2) {
    const StreamCheck check = check_fe20_stream(good.first(length));
    CHECK(check.error == StreamError::None || check.error == StreamError::Overrun);
  }
  // Bit flips: every single-bit change of the good stream is checked within its bounds (the sanitizers watch the reads), and a flip into the
  // opcode is always refused.
  for (uint64_t i = 0; i < good.size(); ++i) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      std::vector<uint32_t> flipped(good.begin(), good.end());
      flipped[i] ^= 1u << bit;
      const StreamCheck check = check_fe20_stream(ArrayView<const uint32_t>(flipped.data(), flipped.size()));
      CHECK(check.word < flipped.size());
      const bool header = i == 0 || i == 2 || i == 6 || i == 8;
      if (header && bit >= 28) CHECK(check.error == StreamError::ForbiddenCommand);
    }
  }
}

void test_refusals() {
  {
    FakeVivGcBoard board(gc355(true));
    VivGcGpu gpu;
    board.gpu = &gpu;
    CHECK(gpu.start(board.config(true)) == StartStatus::Done);
    uint64_t fence = 7;
    // A VG core takes VG jobs only.
    CHECK(submit_vg(gpu, 1, &fence, Pipe::ThreeD) == SubmitStatus::BadPipe && fence == 0);
    CHECK(submit_vg(gpu, 1, &fence, Pipe::TwoD) == SubmitStatus::BadPipe);
    CHECK(submit_vg(gpu, 1, &fence, Pipe::None) == SubmitStatus::BadPipe);
    // The stream check.
    VivGcJob job;
    job.pipe = Pipe::Vg;
    const uint32_t end[2] = {0x0u << 28 | 3, 0};
    job.stream = ArrayView<const uint32_t>(end, 2);
    CHECK(gpu.submit(job, &fence) == SubmitStatus::BadStream && gpu.last_stream_check().error == StreamError::ForbiddenCommand);
    const uint32_t event[2] = {0x3u << 28 | (1u << 16) | (reg::kGlEvent / 4), 3};
    job.stream = ArrayView<const uint32_t>(event, 2);
    CHECK(gpu.submit(job, &fence) == SubmitStatus::BadStream && gpu.last_stream_check().error == StreamError::KernelState);
    const uint32_t odd[3] = {0, 0, 0};
    job.stream = ArrayView<const uint32_t>(odd, 3);
    CHECK(gpu.submit(job, &fence) == SubmitStatus::BadStream);
    // VG has no performance-counter domains (section 15).
    const std::vector<uint32_t> words = vg_stream(1);
    job.stream = ArrayView<const uint32_t>(words.data(), words.size());
    uint32_t result[4] = {};
    VivGcPerfRequest request;
    request.flags = kPerfPre;
    request.buffer = ArrayView<uint32_t>(result, 4);
    request.read_offset = 1;
    job.perf = ArrayView<const VivGcPerfRequest>(&request, 1);
    CHECK(gpu.submit(job, &fence) == SubmitStatus::BadPerfRequest && gpu.last_perf_error() == PerfRequestError::BadDomain);
    // The largest stream that fits: half the area less the block's 24 bytes; one more slot is refused.
    std::vector<uint32_t> big(VivGcCommandArea::kBytes / 2 / 4 - 6, 0);
    for (uint64_t i = 0; i < big.size(); i += 2) big[i] = 0x3u << 28 | (1u << 16) | 0x300;
    job.perf = {};
    job.stream = ArrayView<const uint32_t>(big.data(), big.size());
    CHECK(gpu.submit(job, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
    big.push_back(0x3u << 28 | (1u << 16) | 0x300);
    big.push_back(0);
    job.stream = ArrayView<const uint32_t>(big.data(), big.size());
    CHECK(gpu.submit(job, &fence) == SubmitStatus::BadStream);
    CHECK(gpu.statistics().jobs_submitted == 1 && board.violations().empty());
    gpu.stop();
  }
  {
    // A 3D core refuses VG jobs.
    FakeVivGcBoard board(FakeVivGcBoard::Chip{});
    VivGcGpu gpu;
    board.gpu = &gpu;
    CHECK(gpu.start(board.config(true)) == StartStatus::Done && !gpu.vg_core());
    uint64_t fence = 0;
    CHECK(submit_vg(gpu, 1, &fence) == SubmitStatus::BadPipe);
    gpu.stop();
  }
  {
    // A VG core with FE20 that reports MMUv2: no source describes it.
    FakeVivGcBoard::Chip chip = gc355(true);
    chip.minor[0] |= 1u << 21;     // MORE_MINOR_FEATURES
    chip.minor[1] = 1u << 28;      // MMU_VERSION
    FakeVivGcBoard board(chip);
    VivGcGpu gpu;
    board.gpu = &gpu;
    CHECK(gpu.start(board.config(true)) == StartStatus::Unsupported && !gpu.started());
    CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0);
    CHECK(strcmp(start_status_name(StartStatus::Unsupported), "unknown") != 0);
  }
}

void test_hang_recovery() {
  FakeVivGcBoard board(gc355(true));
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  board.hang_marker = 0xBAD;   // FE20 stops after writing 0xBAD: neither the completion nor the stop interrupt comes
  uint64_t f1 = 0, f2 = 0, f3 = 0;
  CHECK(submit_vg(gpu, 0xBAD, &f1) == SubmitStatus::Done && submit_vg(gpu, 0x22, &f2) == SubmitStatus::Done &&
        submit_vg(gpu, 0x33, &f3) == SubmitStatus::Done);
  const uint64_t before = board.clock.now_us();
  CHECK(gpu.wait(f1, 5'000'000) == FenceStatus::Failed);
  CHECK(board.clock.now_us() - before >= kHangCheckUs && board.clock.now_us() - before < 3 * kHangCheckUs);
  CHECK(board.resets == 2);   // start + recovery, both through the VG sequence
  CHECK(gpu.wait(f2, 1'000'000) == FenceStatus::Done && gpu.wait(f3, 1'000'000) == FenceStatus::Done);
  const std::vector<uint32_t> markers = board.markers();
  CHECK(markers == (std::vector<uint32_t>{0xBAD, 0x22, 0x33}));
  const VivGcStatistics stats = gpu.statistics();
  CHECK(stats.hangs == 1 && stats.recoveries == 1 && stats.jobs_failed == 1 && stats.jobs_done == 2 && stats.dumps == 1);
  CHECK(stats.vg_starts == 3 && board.fe20_starts == 3);
  // The MMU came back after the reset.
  CHECK(board.gc.writes_to(reg::kMcMmuFePageTable).size() == 2);
  // The dump: registers, MMU table, the three blocks in flight, END (no ring on a VG core).
  const std::vector<std::pair<uint32_t, uint32_t>> runs = board.fe20_runs;
  const ConstByteView dump = gpu.last_dump();
  uint32_t objects = 0;
  for (uint64_t at = 0; at + kDumpHeaderBytes <= dump.size(); at += kDumpHeaderBytes) {
    const uint32_t magic = uint32_t(dump[at]) | uint32_t(dump[at + 1]) << 8 | uint32_t(dump[at + 2]) << 16 | uint32_t(dump[at + 3]) << 24;
    if (magic != kDumpMagic) break;
    ++objects;
    if (dump[at + 4] == static_cast<uint8_t>(DumpType::End)) break;
    CHECK(dump[at + 4] != static_cast<uint8_t>(DumpType::Ring));
  }
  CHECK(objects == 6);
  CHECK(board.violations().empty());
  gpu.stop();
  CHECK(board.arena.live_device_allocations() == 0);
}

void test_runtime_pm_and_stop() {
  FakeVivGcBoard board(gc355(false));
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  uint64_t fence = 0;
  CHECK(submit_vg(gpu, 1, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  board.clock.advance(kAutosuspendUs);
  gpu.poll();
  CHECK(gpu.runtime_suspended() && !gpu.powered() && board.power_cuts == 1);
  // The next job powers up, restores the MMU and starts FE20 again.
  CHECK(submit_vg(gpu, 2, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  CHECK(gpu.powered() && gpu.statistics().runtime_resumes == 1);
  CHECK(board.gc.writes_to(reg::kMcMmuFePageTable).size() == 2 && board.fe20_starts == 2);
  CHECK(board.markers() == (std::vector<uint32_t>{1, 2}));
  // FE busy (HI_IDLE_STATE.FE clear): no autosuspend although no job is in flight.
  board.idle_state = 0x7FFFFFFE;
  board.clock.advance(kAutosuspendUs);
  gpu.poll();
  CHECK(gpu.powered());
  board.idle_state = 0x7FFFFFFF;
  board.clock.advance(kAutosuspendUs);
  gpu.poll();
  CHECK(gpu.runtime_suspended());
  // System suspend and resume.
  CHECK(gpu.suspend() && submit_vg(gpu, 3, &fence) == SubmitStatus::Suspended);
  CHECK(gpu.resume() && submit_vg(gpu, 3, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  // Throttling: the internal divider (no DYNAMIC_FREQUENCY_SCALING).
  CHECK(gpu.set_freq_scale(3) && gpu.freq_scale() == 3);
  CHECK(submit_vg(gpu, 4, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);

  // stop() while FE20 is busy (its events held): the jobs fail and the VG reset cuts FE20 off.
  board.hold_events = true;
  uint64_t f1 = 0, f2 = 0;
  CHECK(submit_vg(gpu, 5, &f1) == SubmitStatus::Done && submit_vg(gpu, 6, &f2) == SubmitStatus::Done);
  CHECK(gpu.wait(f2, 20'000) == FenceStatus::TimedOut);
  const uint32_t resets = board.resets;
  gpu.stop();
  CHECK(gpu.wait(f1, 0) == FenceStatus::Failed && gpu.wait(f2, 0) == FenceStatus::Failed);
  CHECK(board.resets == resets + 1);
  CHECK(!gpu.started() && board.resources.all_off() && board.arena.live_device_allocations() == 0);
  board.hold_events = false;
  // And it starts again as a VG core.
  CHECK(gpu.start(board.config(false)) == StartStatus::Done && gpu.vg_core());
  CHECK(submit_vg(gpu, 7, &fence) == SubmitStatus::Done && fence != 0 && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  gpu.stop();
}

}  // namespace

int main() {
  test_start_and_one_job(true, true);
  test_start_and_one_job(false, true);
  test_start_and_one_job(true, false);
  test_queue_one_at_a_time();
  test_stop_bit_order_and_spurious();
  test_stream_check();
  test_refusals();
  test_hang_recovery();
  test_runtime_pm_and_stop();
  if (g_failed) {
    printf("VivGcVgTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcVgTest: all passed\n");
  return 0;
}
