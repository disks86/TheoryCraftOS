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

// The CPU jobs of docs/Hardware/Broadcom/VideoCoreVIandVII.md section 17.4 on Vc6V3dDevice against the job model of FakeVc6V3dGpu.hpp: indirect
// CSD (counts patched into the CSD job's CFG0-2 and CFG4 by revision and into the uniform words, a zero count, a count too large), timestamp
// queries, their reset and copy (32/64-bit, partial, availability), performance query reset and copy, queue order behind GPU jobs, and every
// submission refusal.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeVc6V3dGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dDevice.hpp"

using namespace hardware::vc6_v3d;
using drivertest::FakeVc6V3dBoard;
using drivertest::RegisterModel;
using G = drivertest::FakeVc6V3dGpu;
using hardware::driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Rig {
  FakeVc6V3dBoard board;
  Vc6V3dDevice device;
  std::vector<Vc6V3dBuffer> buffers;
  explicit Rig(uint32_t version, uint32_t ip_revision = 0) : board(version, ip_revision) {}
  ~Rig() {
    for (Vc6V3dBuffer& b : buffers) device.destroy_buffer(b);
    device.stop();
  }
  bool start() { return device.start(board.config(chip_for(board.device))) == Vc6V3dDevice::StartError::None; }
  Vc6V3dBuffer* buffer(uint64_t bytes) {
    buffers.reserve(16);   // pointers into the vector stay valid (never more than 16 buffers)
    Vc6V3dBuffer b;
    CHECK(device.create_buffer(bytes, &b) == BufferError::None);
    buffers.push_back(static_cast<Vc6V3dBuffer&&>(b));
    return &buffers.back();
  }
};

void put32(const Vc6V3dBuffer* b, uint64_t offset, uint32_t v) {
  for (uint32_t i = 0; i < 4; ++i) b->view()[offset + i] = uint8_t(v >> (8 * i));
}
uint32_t get32(const Vc6V3dBuffer* b, uint64_t offset) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < 4; ++i) v |= uint32_t(b->view()[offset + i]) << (8 * i);
  return v;
}
uint64_t get64(const Vc6V3dBuffer* b, uint64_t offset) { return uint64_t(get32(b, offset)) | uint64_t(get32(b, offset + 4)) << 32; }
void put64(const Vc6V3dBuffer* b, uint64_t offset, uint64_t v) {
  put32(b, offset, uint32_t(v));
  put32(b, offset + 4, uint32_t(v >> 32));
}

std::vector<RegisterModel::Write> writes_to(const RegisterModel& m, uint64_t offset) {
  std::vector<RegisterModel::Write> out;
  for (const RegisterModel::Write& w : m.writes())
    if (w.offset == offset) out.push_back(w);
  return out;
}

Vc6V3dCpuSubmit indirect(Vc6V3dBuffer* counts, Vc6V3dBuffer* uniforms, uint32_t wg_size) {
  Vc6V3dCpuSubmit c;
  c.kind = CpuJobKind::IndirectCsd;
  c.buffer = counts;
  c.offset = 16;
  c.second = uniforms;
  c.workgroup_size = wg_size;
  c.uniform_offsets[0] = 3;
  c.uniform_offsets[1] = kNoUniformOffset;
  c.uniform_offsets[2] = 5;
  c.csd.cfg[0] = 0xAAAA0000u;   // replaced
  c.csd.cfg[1] = 0xBBBB0000u;
  c.csd.cfg[2] = 0xCCCC0000u;
  c.csd.cfg[3] = 64;            // workgroup size 64, one workgroup per supergroup
  c.csd.cfg[4] = 0x12345678u;   // replaced
  c.csd.cfg[5] = 0x00100000u;
  c.csd.cfg[6] = 0x00200000u;
  c.client = 3;
  return c;
}

void test_indirect_csd() {
  // CFG4 = ceil(64 / 16) * 3 * 2 * 1 = 24 batches: minus 1 below 7.1 rev 6 (23), the number itself from rev 6 (24).
  struct Case {
    uint32_t version, ip_revision, cfg4;
  };
  for (const Case k : {Case{42, 0, 23}, Case{71, 5, 23}, Case{71, 6, 24}}) {
    Rig r(k.version, k.ip_revision);
    CHECK(r.start());
    CHECK(r.device.features().csd_cfg4_is_batch_count == (k.cfg4 == 24));
    Vc6V3dBuffer* counts = r.buffer(4096);
    Vc6V3dBuffer* uniforms = r.buffer(4096);
    put32(counts, 16, 3);
    put32(counts, 20, 2);
    put32(counts, 24, 1);
    put32(uniforms, 4 * 4, 0xFEEDu);   // word 4 is not named: untouched
    const G& g = r.board.gpu;
    r.board.gpu.hw.core.clear_log();
    Vc6V3dSubmitted out;
    CHECK(r.device.submit_cpu(indirect(counts, uniforms, 64), &out) == SubmitError::None);
    CHECK(out.count == 3 && out.jobs[0].queue == Queue::Cpu && out.jobs[1].queue == Queue::Csd && out.jobs[2].queue == Queue::CacheClean);
    CHECK(out.last.queue == Queue::CacheClean);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    CHECK(r.device.finished(out.jobs[0]) && r.device.finished(out.jobs[1]));
    const std::vector<RegisterModel::Write> cfg0 = writes_to(g.hw.core, g.csd_cfg(0));
    const std::vector<RegisterModel::Write> cfg1 = writes_to(g.hw.core, g.csd_cfg(1));
    const std::vector<RegisterModel::Write> cfg4 = writes_to(g.hw.core, g.csd_cfg(4));
    const std::vector<RegisterModel::Write> cfg5 = writes_to(g.hw.core, g.csd_cfg(5));
    CHECK(cfg0.size() == 1 && cfg0[0].value == (3u << 16));
    CHECK(cfg1.size() == 1 && cfg1[0].value == (2u << 16));
    CHECK(cfg4.size() == 1 && cfg4[0].value == k.cfg4);
    CHECK(cfg5.size() == 1 && cfg5[0].value == 0x00100000u);
    CHECK(get32(uniforms, 3 * 4) == 3 && get32(uniforms, 5 * 4) == 1 && get32(uniforms, 4 * 4) == 0xFEEDu);
    CHECK(r.board.gpu.started_count('c') == 1);

    // A zero count: the CSD job completes without reaching the hardware, the uniforms are left alone.
    put32(counts, 20, 0);
    put32(uniforms, 3 * 4, 77);
    CHECK(r.device.submit_cpu(indirect(counts, uniforms, 64), &out) == SubmitError::None);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    CHECK(r.device.wait(out.jobs[1], 0) == FenceStatus::Done);
    CHECK(r.board.gpu.started_count('c') == 1 && get32(uniforms, 3 * 4) == 77);

    // A count above 65535: the CPU job fails, and the CSD job and the clean with it.
    put32(counts, 20, 0x10000);
    CHECK(r.device.submit_cpu(indirect(counts, uniforms, 64), &out) == SubmitError::None);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Failed);
    CHECK(r.device.job_error(out.jobs[0]) == JobError::BadCpuJob);
    CHECK(r.device.job_error(out.jobs[1]) == JobError::DependencyFailed);
    CHECK(r.board.gpu.started_count('c') == 1);
    // The CPU job waits for the jobs it is given: behind a CSD job, the dispatch reads the counts only once that job is done.
    put32(counts, 20, 4);
    Vc6V3dCsdSubmit plain;
    plain.cfg[0] = plain.cfg[1] = plain.cfg[2] = 1u << 16;
    plain.cfg[3] = 16;
    Vc6V3dSubmitted first;
    CHECK(r.device.submit_csd(plain, &first) == SubmitError::None);
    Vc6V3dCpuSubmit after = indirect(counts, uniforms, 16);
    after.waits.fences[0] = first.jobs[0];
    after.waits.count = 1;
    CHECK(r.device.submit_cpu(after, &out) == SubmitError::None);
    CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
    CHECK(r.board.gpu.started_count('c') == 3);
    CHECK(get32(uniforms, 3 * 4) == 3);
  }
}

void test_timestamps() {
  Rig r(71);
  CHECK(r.start());
  Vc6V3dBuffer* queries = r.buffer(4096);
  Vc6V3dBuffer* dest = r.buffer(4096);
  for (uint32_t i = 0; i < 64; ++i) put64(queries, i * 8, 0x1111111111111111ull);
  // Timestamp query of three queries (a multiview write): the time at the first, 0 at the others.
  r.board.time.advance(12345);
  Vc6V3dCpuSubmit t;
  t.kind = CpuJobKind::TimestampQuery;
  t.buffer = queries;
  t.count = 3;
  t.queries[0].offset = 8;
  t.queries[1].offset = 16;
  t.queries[2].offset = 32;
  const uint64_t now_ns = r.board.time.now_us() * 1000;
  Vc6V3dSubmitted stamp;
  CHECK(r.device.submit_cpu(t, &stamp) == SubmitError::None);
  CHECK(stamp.count == 1 && stamp.last.queue == Queue::Cpu);
  CHECK(r.device.wait(stamp.last, 1'000'000) == FenceStatus::Done);
  CHECK(get64(queries, 8) == now_ns && get64(queries, 16) == 0 && get64(queries, 32) == 0 && get64(queries, 24) == 0x1111111111111111ull);

  // Copy: query 0 available (the stamp's fence), query 1 never written (no fence); 64-bit with availability, stride 16.
  Vc6V3dCpuSubmit copy;
  copy.kind = CpuJobKind::CopyTimestampQuery;
  copy.buffer = dest;
  copy.second = queries;
  copy.offset = 64;
  copy.stride = 16;
  copy.count = 2;
  copy.do_64bit = true;
  copy.availability_bit = true;
  copy.queries[0].offset = 8;
  copy.queries[0].available = stamp.last;
  copy.queries[1].offset = 24;
  for (uint32_t i = 0; i < 8; ++i) put64(dest, 64 + i * 8, 0xEEEEEEEEEEEEEEEEull);
  Vc6V3dSubmitted out;
  CHECK(r.device.submit_cpu(copy, &out) == SubmitError::None);
  CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
  CHECK(get64(dest, 64) == now_ns && get64(dest, 72) == 1);
  CHECK(get64(dest, 80) == 0xEEEEEEEEEEEEEEEEull && get64(dest, 88) == 0);   // not available: value untouched, availability 0
  // Partial, 32-bit: the unavailable value is written too; availability right after each 32-bit value.
  copy.do_64bit = false;
  copy.do_partial = true;
  copy.offset = 256;
  copy.stride = 8;
  CHECK(r.device.submit_cpu(copy, &out) == SubmitError::None);
  CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
  CHECK(get32(dest, 256) == uint32_t(now_ns) && get32(dest, 260) == 1 && get32(dest, 264) == 0x11111111u && get32(dest, 268) == 0);
  // Without the availability bit nothing follows the value.
  put32(dest, 516, 0xABCD);
  copy.availability_bit = false;
  copy.offset = 512;
  copy.count = 1;
  CHECK(r.device.submit_cpu(copy, &out) == SubmitError::None);
  CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
  CHECK(get32(dest, 512) == uint32_t(now_ns) && get32(dest, 516) == 0xABCD);

  // Reset: four u64 from offset 8 zeroed, the next one kept.
  put64(queries, 40, 5);
  Vc6V3dCpuSubmit reset;
  reset.kind = CpuJobKind::ResetTimestampQuery;
  reset.buffer = queries;
  reset.offset = 8;
  reset.count = 4;
  CHECK(r.device.submit_cpu(reset, &out) == SubmitError::None);
  CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
  CHECK(get64(queries, 8) == 0 && get64(queries, 32) == 0 && get64(queries, 40) == 5);

  // Refusals: no buffer, no query, too many, an offset past the buffer (and one that wraps), an unknown availability fence.
  Vc6V3dCpuSubmit bad = t;
  bad.buffer = nullptr;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad = t;
  bad.count = 0;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad.count = kMaxCpuQueries + 1;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad = t;
  bad.queries[2].offset = 4096 - 4;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad = reset;
  bad.offset = 0xFFFFFFF8u;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad.offset = 8;
  bad.count = 512;   // 4096 bytes from 8
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad = copy;
  bad.second = nullptr;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad = copy;
  bad.offset = 4096 - 4;
  bad.availability_bit = true;   // the availability word would pass the end
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad = copy;
  bad.queries[0].available = Vc6V3dFence{Queue::Cpu, 1000};
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadFence);
  bad = t;
  bad.waits.fences[0] = Vc6V3dFence{Queue::Render, 5};
  bad.waits.count = 1;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadFence);
  // A CPU job does not power the GPU: after the idle power-down the copy runs with the device off.
  r.board.time.advance(kAutosuspendUs + 1000);
  r.device.poll();
  const bool was_off = !r.device.powered();
  CHECK(was_off);
  copy.offset = 1024;
  put32(dest, 1024, 0xEEEEu);
  CHECK(r.device.submit_cpu(copy, &out) == SubmitError::None);
  CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
  CHECK(get32(dest, 1024) == 0);   // query 0 was reset above
  CHECK(r.device.powered() == !was_off);
}

void test_performance_queries() {
  Rig r(42);
  CHECK(r.start());
  Vc6V3dBuffer* dest = r.buffer(8192);
  const uint8_t sources[3] = {1, 2, 3};
  uint32_t a = 0, b = 0;
  CHECK(r.device.perfmon_create(sources, 3, &a) == PerfmonError::None);
  CHECK(r.device.perfmon_create(sources, 2, &b) == PerfmonError::None);
  // A CSD job counted by monitor a; the model adds 10, 20, 30 to the counters at its start.
  r.board.gpu.job_counts[0] = 10;
  r.board.gpu.job_counts[1] = 20;
  r.board.gpu.job_counts[2] = 30;
  Vc6V3dCsdSubmit c;
  c.cfg[0] = c.cfg[1] = c.cfg[2] = 1u << 16;
  c.cfg[3] = 16;
  c.perfmon = a;
  Vc6V3dSubmitted job;
  CHECK(r.device.submit_csd(c, &job) == SubmitError::None);
  CHECK(r.device.wait(job.last, 1'000'000) == FenceStatus::Done);
  for (uint32_t& n : r.board.gpu.job_counts) n = 0;
  uint64_t values[3] = {};
  CHECK(r.device.perfmon_values(a, values, 3) == PerfmonError::None);
  CHECK(values[0] == 10 && values[1] == 20 && values[2] == 30);

  // Copy: query 0 = monitors {a, b} available through the CSD job's fence, query 1 = {b, a} not available. 64-bit, 35 counters (a's 32
  // elements, then b's first three), availability after them.
  Vc6V3dCpuSubmit copy;
  copy.kind = CpuJobKind::CopyPerformanceQuery;
  copy.buffer = dest;
  copy.offset = 0;
  copy.stride = 1024;
  copy.count = 2;
  copy.do_64bit = true;
  copy.availability_bit = true;
  copy.perfmons_per_query = 2;
  copy.counters = 35;
  copy.queries[0].perfmons[0] = a;
  copy.queries[0].perfmons[1] = b;
  copy.queries[0].available = job.jobs[0];
  copy.queries[1].perfmons[0] = b;
  copy.queries[1].perfmons[1] = a;
  for (uint32_t i = 0; i < 2048; i += 4) put32(dest, i, 0x5A5A5A5Au);
  Vc6V3dSubmitted out;
  CHECK(r.device.submit_cpu(copy, &out) == SubmitError::None);
  CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
  CHECK(get64(dest, 0) == 10 && get64(dest, 8) == 20 && get64(dest, 16) == 30 && get64(dest, 24) == 0);
  CHECK(get64(dest, 31 * 8) == 0 && get64(dest, 32 * 8) == 0 && get64(dest, 34 * 8) == 0);   // b counted nothing
  CHECK(get64(dest, 35 * 8) == 1);                                                           // availability
  CHECK(get64(dest, 1024) == 0x5A5A5A5A5A5A5A5Aull && get64(dest, 1024 + 35 * 8) == 0);      // query 1: only availability 0
  // Partial and 32-bit: query 1 is written too ({b, a}: a's values from element 32).
  copy.do_64bit = false;
  copy.do_partial = true;
  copy.offset = 4096;
  copy.stride = 512;
  CHECK(r.device.submit_cpu(copy, &out) == SubmitError::None);
  CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
  CHECK(get32(dest, 4096) == 10 && get32(dest, 4096 + 35 * 4) == 1);
  CHECK(get32(dest, 4096 + 512) == 0 && get32(dest, 4096 + 512 + 32 * 4) == 10 && get32(dest, 4096 + 512 + 34 * 4) == 30);
  CHECK(get32(dest, 4096 + 512 + 35 * 4) == 0);

  // Reset: a's values zeroed.
  Vc6V3dCpuSubmit reset;
  reset.kind = CpuJobKind::ResetPerformanceQuery;
  reset.count = 1;
  reset.perfmons_per_query = 1;
  reset.queries[0].perfmons[0] = a;
  CHECK(r.device.submit_cpu(reset, &out) == SubmitError::None);
  CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
  CHECK(r.device.perfmon_values(a, values, 3) == PerfmonError::None && values[0] == 0 && values[2] == 0);

  // Refusals: an unknown monitor (-ENOENT), no monitors per query or too many, no counters or more than the monitors hold, a destination too
  // small, a copy without a destination.
  Vc6V3dCpuSubmit bad = reset;
  bad.queries[0].perfmons[0] = 999;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::NoSuchPerfmon);
  bad = reset;
  bad.perfmons_per_query = 0;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad.perfmons_per_query = kMaxQueryPerfmons + 1;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad = copy;
  bad.counters = 0;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad.counters = 65;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad = copy;
  bad.offset = 8192 - 35 * 4;   // the availability word passes the end
  bad.count = 1;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
  bad.availability_bit = false;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::None);
  CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
  bad = copy;
  bad.buffer = nullptr;
  CHECK(r.device.submit_cpu(bad, &out) == SubmitError::BadJob);
}

void test_indirect_refusals() {
  Rig r(71);
  CHECK(r.start());
  Vc6V3dBuffer* counts = r.buffer(4096);
  Vc6V3dBuffer* uniforms = r.buffer(4096);
  Vc6V3dSubmitted out;
  Vc6V3dCpuSubmit c = indirect(counts, uniforms, 64);
  c.offset = 4096 - 8;   // the third count passes the end
  CHECK(r.device.submit_cpu(c, &out) == SubmitError::BadJob);
  c = indirect(counts, uniforms, 0);
  CHECK(r.device.submit_cpu(c, &out) == SubmitError::BadJob);
  c = indirect(counts, uniforms, 257);
  CHECK(r.device.submit_cpu(c, &out) == SubmitError::BadJob);
  c = indirect(counts, nullptr, 64);   // uniform offsets named without a buffer
  CHECK(r.device.submit_cpu(c, &out) == SubmitError::BadJob);
  c.uniform_offsets[0] = c.uniform_offsets[2] = kNoUniformOffset;
  CHECK(r.device.submit_cpu(c, &out) == SubmitError::None);   // none named: no buffer needed
  CHECK(r.device.wait(out.last, 1'000'000) == FenceStatus::Done);
  c = indirect(counts, uniforms, 64);
  c.uniform_offsets[1] = 1024;   // word 1024 = byte 4096
  CHECK(r.device.submit_cpu(c, &out) == SubmitError::BadJob);
  c = indirect(counts, uniforms, 64);
  c.csd.perfmon = 42;
  CHECK(r.device.submit_cpu(c, &out) == SubmitError::NoSuchPerfmon);
  c = indirect(counts, uniforms, 64);
  c.buffer = nullptr;
  CHECK(r.device.submit_cpu(c, &out) == SubmitError::BadJob);
  // A stopped device takes no CPU job.
  {
    Rig stopped(71);
    CHECK(stopped.device.submit_cpu(indirect(counts, uniforms, 64), &out) == SubmitError::Stopped);
  }
  // 3.3 has no CSD: an indirect dispatch is refused, the queries are not.
  Rig old(33);
  CHECK(old.start());
  Vc6V3dBuffer* q33 = old.buffer(4096);
  CHECK(old.device.submit_cpu(indirect(q33, nullptr, 64), &out) == SubmitError::BadJob);   // uniform offsets without a buffer
  Vc6V3dCpuSubmit plain = indirect(q33, nullptr, 64);
  plain.uniform_offsets[0] = plain.uniform_offsets[2] = kNoUniformOffset;
  CHECK(old.device.submit_cpu(plain, &out) == SubmitError::Unsupported);
  Vc6V3dCpuSubmit stamp;
  stamp.kind = CpuJobKind::TimestampQuery;
  stamp.buffer = q33;
  stamp.count = 1;
  CHECK(old.device.submit_cpu(stamp, &out) == SubmitError::None);
  CHECK(old.device.wait(out.last, 1'000'000) == FenceStatus::Done);
  CHECK(job_error_name(JobError::BadCpuJob)[0] != '?');
}

}  // namespace

int main() {
  test_indirect_csd();
  test_timestamps();
  test_performance_queries();
  test_indirect_refusals();
  if (g_failed != 0) {
    printf("Vc6V3dCpuJobTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dCpuJobTest: all passed\n");
  return 0;
}
