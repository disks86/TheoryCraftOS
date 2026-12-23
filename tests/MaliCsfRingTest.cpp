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

// The kernel ring sequence of the Mali CSF GPUs (MaliValhallCsf/MaliCsfRing) against docs/Hardware/Arm/MaliValhallCsf.md section 10.8: the
// sequence on every architecture compared word for word with the document's literal encodings, profiling (19 instructions, padded to 24), the
// submit checks, the ring copy with wrap-around and room, and the sync object layouts; plus spot checks of the generated opcode tables.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRing.hpp"

using namespace hardware;
using namespace hardware::mali_csf;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// The document's words (10.8), written out independently of the encoder.
uint64_t doc_move48(uint64_t reg, uint64_t v) { return (uint64_t{1} << 56) | (reg << 48) | v; }
uint64_t doc_move32(uint64_t reg, uint64_t v) { return (uint64_t{2} << 56) | (reg << 48) | v; }
uint64_t doc_store_state(uint64_t reg, uint64_t state) { return (uint64_t{40} << 56) | (reg << 40) | (state << 32); }

JobDescription job_of(uint32_t regs) {
  JobDescription job;
  job.cs_reg_count = regs;
  job.latest_flush = 0x0012'3456;
  job.stream_addr = 0x0000'8000'1234'0040ull;
  job.stream_size = 0x188;
  job.sync_address = 0x0000'7FFF'F000'0010ull;
  return job;
}

void test_generated_tables() {
  CHECK(cs::cs_opcode("RUN_TILING", 10) == 5 && cs::cs_opcode("RUN_TILING", 11) == -1 && cs::cs_opcode("SYNC_WAIT64", 12) == 53);
  CHECK(cs::cs_opcode("run_idvs2", 12) >= 0 && cs::cs_opcode("RUN_IDVS2", 10) == -1 && cs::cs_opcode("RUN_FRAGMENT2", 14) >= 0 && cs::cs_opcode("RUN_FRAGMENT2", 13) == -1);
  CHECK(cs::cs_opcode("NOSUCH", 10) == -1 && cs::cs_opcode("NOP", 9) == -1);
  const cs::Placement p = cs::cs_field("FLUSH_CACHE2", "Latest Flush ID", 12);
  CHECK(p.valid() && p.shift == 40 && p.bits == 8 && p.mask() == (uint64_t{0xFF} << 40) && p.place(0x1FF) == (uint64_t{0xFF} << 40) && p.take(uint64_t{7} << 40) == 7);
  CHECK(p.fits(255) && !p.fits(256) && !cs::cs_field("FLUSH_CACHE2", "Defer Mode", 10).valid() && cs::cs_field("FLUSH_CACHE2", "Defer Mode", 13).valid());
  CHECK(cs::cs_field("WAIT", "wait mask", 14).shift == 16 && cs::kOpcodeField.shift == 56);
}

void test_sequences() {
  for (uint32_t arch = 10; arch <= 14; ++arch) {
    RingEncoding e;
    CHECK(e.resolve(arch) && e.ready() && e.scoreboards == (arch == 10 ? 8u : 16u));
    const uint32_t regs = 96;
    const uint64_t x = regs - 4;
    JobDescription job = job_of(regs);
    JobSequence seq;
    CHECK(build_job_sequence(e, job, &seq) == Status::Ok && seq.count() == 16 && seq.bytes() == 128);
    const uint64_t sb_mask = (uint64_t{1} << e.scoreboards) - 1;
    const uint64_t expected[16] = {
        doc_move32(x + 2, job.latest_flush),
        (uint64_t{36} << 56) | ((x + 2) << 40) | 0x233,
        doc_move48(x, job.stream_addr),
        doc_move32(x + 2, job.stream_size),
        (uint64_t{3} << 56) | (uint64_t{1} << 16),
        (uint64_t{32} << 56) | (x << 40) | ((x + 2) << 32),
        doc_move48(x, job.sync_address),
        doc_move48(x + 2, 1),
        (uint64_t{3} << 56) | (sb_mask << 16),
        (uint64_t{51} << 56) | (x << 40) | ((x + 2) << 32) | 1,
        uint64_t{47} << 56,
        0, 0, 0, 0, 0,
    };
    for (uint32_t i = 0; i < 16; ++i) {
      CHECK(seq.words()[i] == expected[i]);
      if (seq.words()[i] != expected[i])
        printf("  arch %u word %u: %016llx, wanted %016llx\n", arch, i, static_cast<unsigned long long>(seq.words()[i]), static_cast<unsigned long long>(expected[i]));
    }
    // Profiling both: 19 instructions, padded to 24 (three 64-byte lines).
    job.profile = kProfileCycles | kProfileTimestamp;
    job.profile_slot = 0x0000'7FFF'E000'0040ull;
    CHECK(build_job_sequence(e, job, &seq) == Status::Ok && seq.count() == JobSequence::kMaxWords);
    const ArrayView<const uint64_t> w = seq.words();
    CHECK(w[2] == doc_move48(x, job.profile_slot) && w[3] == doc_store_state(x, 1));
    CHECK(w[4] == doc_move48(x + 2, job.profile_slot + 16) && w[5] == doc_store_state(x + 2, 0));
    CHECK(w[6] == expected[2] && w[9] == expected[5]);
    CHECK(w[10] == doc_move48(x, job.profile_slot + 8) && w[11] == doc_store_state(x, 1));
    CHECK(w[12] == doc_move48(x + 2, job.profile_slot + 24) && w[13] == doc_store_state(x + 2, 0));
    CHECK(w[14] == expected[6] && w[18] == expected[10] && w[19] == 0 && w[23] == 0);
    // Cycles only: 15, padded to 16.
    job.profile = kProfileCycles;
    CHECK(build_job_sequence(e, job, &seq) == Status::Ok && seq.count() == 16 && seq.words()[3] == doc_store_state(x, 1) && seq.words()[14] == expected[10]);
  }
  RingEncoding none;
  CHECK(!none.resolve(9) && !none.resolve(15) && !none.ready());
  JobSequence seq;
  CHECK(build_job_sequence(none, job_of(96), &seq) == Status::Unsupported && seq.count() == 0);
}

void test_submit_checks() {
  RingEncoding e;
  CHECK(e.resolve(10));
  JobSequence seq;
  JobDescription job = job_of(96);
  CHECK(check_submit(job) == Status::Ok);
  job.stream_addr += 8;
  CHECK(check_submit(job) == Status::InvalidArgument && build_job_sequence(e, job, &seq) == Status::InvalidArgument);
  job = job_of(96);
  job.stream_size = 0x184;
  CHECK(check_submit(job) == Status::InvalidArgument);
  job = job_of(96);
  job.stream_size = 0;
  CHECK(check_submit(job) == Status::InvalidArgument);   // size 0 with an address
  job.stream_addr = 0;
  CHECK(check_submit(job) == Status::Ok && build_job_sequence(e, job, &seq) == Status::InvalidArgument);   // the empty submit: nothing to write
  job = job_of(96);
  job.stream_addr = 0;
  CHECK(check_submit(job) == Status::InvalidArgument);
  job = job_of(96);
  job.latest_flush = 0x0100'0000;
  CHECK(check_submit(job) == Status::InvalidArgument);
  job.latest_flush = 0x8000'0000;   // bit 31 is allowed
  CHECK(check_submit(job) == Status::Ok);
  job = job_of(96);
  job.stream_addr = uint64_t{1} << 48;
  CHECK(check_submit(job) == Status::InvalidArgument);
  for (uint32_t regs : {0u, 6u, 7u, 97u, 258u}) {
    job = job_of(regs);
    CHECK(build_job_sequence(e, job, &seq) == Status::InvalidArgument && seq.count() == 0);
  }
  job = job_of(8);
  CHECK(build_job_sequence(e, job, &seq) == Status::Ok && seq.words()[0] == doc_move32(6, job.latest_flush));
  job = job_of(256);
  CHECK(build_job_sequence(e, job, &seq) == Status::Ok && seq.words()[5] == ((uint64_t{32} << 56) | (uint64_t{252} << 40) | (uint64_t{254} << 32)));
  job = job_of(96);
  job.sync_address = uint64_t{1} << 48;
  CHECK(build_job_sequence(e, job, &seq) == Status::InvalidArgument);
  job = job_of(96);
  job.profile = kProfileTimestamp;
  job.profile_slot = 0x1004;
  CHECK(build_job_sequence(e, job, &seq) == Status::InvalidArgument);
  job.profile_slot = (uint64_t{1} << 48) - 16;
  CHECK(build_job_sequence(e, job, &seq) == Status::InvalidArgument);
  job.profile = 4;
  job.profile_slot = 0x1000;
  CHECK(build_job_sequence(e, job, &seq) == Status::InvalidArgument);
}

uint64_t word_at(const std::vector<uint8_t>& ring, uint64_t at) {
  uint64_t v = 0;
  for (int i = 7; i >= 0; --i) v = v << 8 | ring[at + static_cast<uint64_t>(i)];
  return v;
}

void test_ring() {
  RingEncoding e;
  CHECK(e.resolve(11));
  JobSequence seq;
  CHECK(build_job_sequence(e, job_of(96), &seq) == Status::Ok);
  std::vector<uint8_t> ring(4096, 0xEE);
  const ByteView view(ring.data(), ring.size());
  uint64_t insert = 0;
  CHECK(write_ring(view, 0, 0, seq.words(), &insert) == Status::Ok && insert == 128);
  CHECK(word_at(ring, 0) == seq.words()[0] && word_at(ring, 120) == seq.words()[15] && ring[128] == 0xEE);
  // Wrap-around: insert near the end of the ring (as a running counter: 3 times around plus 4096 - 64).
  const uint64_t at = 3 * 4096 + 4096 - 64;
  CHECK(write_ring(view, at, at - 1000, seq.words(), &insert) == Status::Ok && insert == at + 128);
  CHECK(word_at(ring, 4096 - 64) == seq.words()[0] && word_at(ring, 4096 - 8) == seq.words()[7] && word_at(ring, 0) == seq.words()[8] && word_at(ring, 56) == seq.words()[15]);
  // Room: exactly full is allowed, one word more is Busy; nothing is written then.
  CHECK(write_ring(view, 4096 - 128, 0, seq.words(), &insert) == Status::Ok && insert == 4096);
  std::vector<uint8_t> before = ring;
  uint64_t untouched = 77;
  CHECK(write_ring(view, 4096 - 120, 0, seq.words(), &untouched) == Status::Busy && untouched == 77 && ring == before);
  CHECK(write_ring(view, 4096, 0, seq.words(), &untouched) == Status::Busy);
  // Bad rings and pointers.
  std::vector<uint8_t> odd(96);
  CHECK(write_ring(ByteView(odd.data(), odd.size()), 0, 0, seq.words(), &untouched) == Status::InvalidArgument);
  CHECK(write_ring(ByteView(odd.data(), 32), 0, 0, seq.words(), &untouched) == Status::InvalidArgument);
  CHECK(write_ring(view, 4, 0, seq.words(), &untouched) == Status::InvalidArgument);
  CHECK(write_ring(view, 0, 8, seq.words(), &untouched) == Status::InvalidArgument);
  std::vector<uint8_t> small(64);
  CHECK(write_ring(ByteView(small.data(), small.size()), 0, 0, seq.words(), &untouched) == Status::InvalidArgument);   // the sequence is bigger than the ring
  CHECK(write_ring(view, 8, 8, ArrayView<const uint64_t>(), &insert) == Status::Ok && insert == 8);
}

void test_sync_objects() {
  uint8_t mem[16] = {0x05, 0, 0, 0, 0, 0, 0, 0x01, 0x22, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF};
  SyncObject s;
  CHECK(read_sync_object(ConstByteView(mem, 16), true, &s) && s.seqno == 0x0100'0000'0000'0005ull && s.status == 0x22);
  CHECK(read_sync_object(ConstByteView(mem, 8), false, &s) && s.seqno == 5 && s.status == 0x0100'0000);
  CHECK(!read_sync_object(ConstByteView(mem, 15), true, &s) && !read_sync_object(ConstByteView(mem, 7), false, &s));
  CHECK(sync_reached(5, 5) && sync_reached(6, 5) && !sync_reached(4, 5) && sync_reached(1, ~uint64_t{0}) && !sync_reached(~uint64_t{0}, 1));
}

}  // namespace

int main() {
  test_generated_tables();
  test_sequences();
  test_submit_checks();
  test_ring();
  test_sync_objects();
  if (g_failed) {
    printf("MaliCsfRingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfRingTest: all passed\n");
  return 0;
}
