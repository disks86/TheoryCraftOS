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

// The descriptor layer of Mali Bifrost against docs/Hardware/Arm/MaliBifrost.Descriptors.md: spot checks of the generated tables (field positions, sizes,
// defaults, the v6/v7 split), the bit packer (every encoding, bounds, nothing written on failure, truncated views), and the kernel-built jobs (Null, Write
// value, Cache flush) byte for byte, with truncation and bit-flip cases for the readers.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostJobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRegisters.hpp"

using namespace hardware::mali_bifrost;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

namespace jh = desc::common::job_header;

uint64_t load64(const uint8_t* p) {
  uint64_t v;
  memcpy(&v, p, 8);
  return v;
}
uint32_t load32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}

void test_generated_tables() {
  // Job Header (Descriptors.md "Job Header"): 32 bytes, 64-byte aligned.
  CHECK(jh::kSize == 32 && jh::kAlign == 64);
  CHECK(jh::kExceptionStatus.bit == 0 && jh::kExceptionStatus.width == 32);
  CHECK(jh::kFaultPointer.bit == 64 && jh::kFaultPointer.width == 64);
  CHECK(jh::kIs64b.bit == 128 && jh::kIs64b.width == 1 && jh::kIs64b.has_default && jh::kIs64b.default_value == 1);
  CHECK(jh::kType.bit == 129 && jh::kType.width == 7);
  CHECK(jh::kBarrier.bit == 136 && jh::kSuppressPrefetch.bit == 139);
  CHECK(jh::kIndex.bit == 144 && jh::kIndex.width == 16 && jh::kDependency1.bit == 160 && jh::kDependency2.bit == 176);
  CHECK(jh::kNext.bit == 192 && jh::kNext.width == 64);
  // The job types and write-value types of section 10.
  CHECK(desc::common::job_type::kNull == 1 && desc::common::job_type::kWriteValue == 2 && desc::common::job_type::kCacheFlush == 3);
  CHECK(desc::common::job_type::kFragment == 9 && desc::common::job_type::kIndexedVertex == 10);
  CHECK(desc::common::write_value_type::kZero == 3 && desc::common::write_value_type::kImmediate64 == 7);
  // Aggregates: header then payload.
  CHECK(desc::common::write_value_job::kHeader == 0 && desc::common::write_value_job::kPayload == 32 && desc::common::write_value_job::kSize == 56);
  CHECK(desc::common::write_value_job_payload::kAddress.bit == 0 && desc::common::write_value_job_payload::kType.bit == 64);
  CHECK(desc::common::write_value_job_payload::kImmediateValue.bit == 128 && desc::common::write_value_job_payload::kImmediateValue.width == 64);
  // A field named Size keeps its own constant apart from the structure's size.
  CHECK(desc::common::attribute_buffer::kSize == 16 && desc::common::attribute_buffer::kSizeField.bit == 96);
  // v6 and v7 namespaces see the shared tables.
  CHECK(desc::v6::job_header::kSize == 32 && desc::v7::job_header::kNext.bit == 192);
}

void test_encodings() {
  uint64_t stored = 0, value = 0;
  const desc::DescField plain{0, 8, desc::Encoding::Plain, 0, false, 0};
  CHECK(desc::encode(plain, 0xFF, &stored) && stored == 0xFF);
  CHECK(!desc::encode(plain, 0x100, &stored));
  const desc::DescField minus{0, 4, desc::Encoding::MinusOne, 0, false, 0};
  CHECK(desc::encode(minus, 16, &stored) && stored == 15 && desc::decode(minus, 15, &value) && value == 16);
  CHECK(!desc::encode(minus, 0, &stored) && !desc::encode(minus, 17, &stored));
  const desc::DescField shifted{6, 58, desc::Encoding::Shifted, 6, false, 0};
  CHECK(desc::encode(shifted, 0x1000, &stored) && stored == 0x40 && desc::decode(shifted, 0x40, &value) && value == 0x1000);
  CHECK(!desc::encode(shifted, 0x1001, &stored));   // the low bits must be zero
  const desc::DescField log2{0, 5, desc::Encoding::Log2, 0, false, 0};
  CHECK(desc::encode(log2, 64, &stored) && stored == 6 && desc::decode(log2, 6, &value) && value == 64);
  CHECK(!desc::encode(log2, 48, &stored) && !desc::encode(log2, 0, &stored));
  // Padded: (2 x odd + 1) << shift; 1, 3, 5, ... 15 times a power of two.
  uint32_t padded = 0;
  CHECK(desc::encode_padded(1, &padded) && desc::decode_padded(padded) == 1);
  CHECK(desc::encode_padded(12, &padded) && desc::decode_padded(padded) == 12);
  CHECK(desc::encode_padded(15u << 20, &padded) && desc::decode_padded(padded) == 15u << 20);
  CHECK(!desc::encode_padded(17, &padded) && !desc::encode_padded(0, &padded));
}

void test_bits() {
  uint8_t bytes[16] = {};
  ByteView view(bytes, sizeof(bytes));
  CHECK(desc::write_bits(view, 3, 13, 0x1ABC));
  uint64_t out = 0;
  CHECK(desc::read_bits(ConstByteView(bytes, sizeof(bytes)), 3, 13, &out) && out == 0x1ABC);
  CHECK(bytes[0] == static_cast<uint8_t>(0x1ABC << 3) && bytes[1] == static_cast<uint8_t>(0x1ABC >> 5));
  // Across a 64-bit boundary, and 64 bits wide.
  CHECK(desc::write_bits(view, 60, 64, 0x0123456789ABCDEFull));
  CHECK(desc::read_bits(ConstByteView(bytes, sizeof(bytes)), 60, 64, &out) && out == 0x0123456789ABCDEFull);
  // Out of range: nothing changes.
  uint8_t before[16];
  memcpy(before, bytes, sizeof(bytes));
  CHECK(!desc::write_bits(view, 120, 9, 1));
  CHECK(!desc::write_bits(view, 0, 65, 1));
  CHECK(!desc::write_bits(view, 0, 0, 1));
  CHECK(!desc::write_bits(view, 0, 4, 0x10));   // wider than the field
  CHECK(memcmp(before, bytes, sizeof(bytes)) == 0);
  CHECK(!desc::read_bits(ConstByteView(bytes, sizeof(bytes)), 125, 4, &out));
  // pack/unpack with an encoding; a short view refuses.
  CHECK(!desc::pack(view, jh::kIndex, 0xBEEF));   // bit 144 lies past a 16-byte view
  CHECK(!desc::unpack(ConstByteView(bytes, sizeof(bytes)), jh::kIndex, &out));
  uint8_t header[32] = {};
  CHECK(desc::pack(ByteView(header, 32), jh::kIndex, 0xBEEF));
  CHECK(desc::unpack(ConstByteView(header, 32), jh::kIndex, &out) && out == 0xBEEF);
  CHECK(header[18] == 0xEF && header[19] == 0xBE);
}

void test_jobs() {
  alignas(64) uint8_t job[64];
  memset(job, 0xA5, sizeof(job));
  JobHeader header;
  header.type = desc::common::job_type::kWriteValue;
  header.index = 3;
  header.dependency1 = 1;
  header.dependency2 = 2;
  header.barrier = true;
  header.next = 0x2000'0040;
  WriteValue value;
  value.address = 0x2000'1000;
  value.type = desc::common::write_value_type::kImmediate32;
  value.immediate = 0xCAFEF00D;
  CHECK(write_write_value_job(ByteView(job, 64), header, value));
  // Word 0-3 zero (written back by the GPU); word 4: Is64b | type << 1 | barrier << 8 | index << 16; word 5: deps; words 6-7: next.
  CHECK(load64(job) == 0 && load64(job + 8) == 0);
  CHECK(load32(job + 16) == (1u | 2u << 1 | 1u << 8 | 3u << 16));
  CHECK(load32(job + 20) == (1u | 2u << 16));
  CHECK(load64(job + 24) == 0x20000040ull);
  CHECK(load64(job + 32) == 0x20001000ull && load32(job + 40) == 6 && load64(job + 48) == 0xCAFEF00Dull);
  CHECK(job[56] == 0 && job[63] == 0);   // cleared to the job size
  JobHeader back;
  CHECK(read_job_header(ConstByteView(job, 64), &back));
  CHECK(back.type == 2 && back.index == 3 && back.dependency1 == 1 && back.dependency2 == 2 && back.barrier && !back.suppress_prefetch && back.next == 0x20000040);

  // Bad headers and payloads write nothing.
  memset(job, 0x5A, sizeof(job));
  JobHeader bad = header;
  bad.index = 0;
  CHECK(!write_write_value_job(ByteView(job, 64), bad, value));
  bad = header;
  bad.dependency1 = 3;   // not earlier than the job
  CHECK(!write_write_value_job(ByteView(job, 64), bad, value));
  bad = header;
  bad.next = 0x20000020;   // not 64-byte aligned
  CHECK(!write_write_value_job(ByteView(job, 64), bad, value));
  bad = header;
  bad.type = 11;
  CHECK(!write_job_header(ByteView(job, 64), bad));
  WriteValue wide = value;
  wide.type = desc::common::write_value_type::kImmediate8;
  wide.immediate = 0x100;
  CHECK(!write_write_value_job(ByteView(job, 64), header, wide));
  wide.type = 0;
  CHECK(!write_write_value_job(ByteView(job, 64), header, wide));
  CHECK(!write_write_value_job(ByteView(job, 40), header, value));   // truncated view
  for (uint8_t b : job) CHECK(b == 0x5A);

  // Null and cache-flush jobs.
  JobHeader null_header;
  CHECK(write_null_job(ByteView(job, 64), null_header));
  CHECK(load32(job + 16) == (1u | 1u << 1 | 1u << 16) && load64(job + 24) == 0);
  CacheFlush flush;
  flush.l2_clean = flush.l2_invalidate = flush.job_manager_clean = true;
  JobHeader flush_header;
  flush_header.type = desc::common::job_type::kCacheFlush;
  CHECK(write_cache_flush_job(ByteView(job, 64), flush_header, flush));
  uint64_t bit = 0;
  CHECK(desc::unpack(ConstByteView(job + 32, 32), desc::common::cache_flush_job_payload::kL2Clean, &bit) && bit == 1);
  CHECK(desc::unpack(ConstByteView(job + 32, 32), desc::common::cache_flush_job_payload::kL2Invalidate, &bit) && bit == 1);
  CHECK(desc::unpack(ConstByteView(job + 32, 32), desc::common::cache_flush_job_payload::kTilerClean, &bit) && bit == 0);
  CHECK(set_job_next(ByteView(job, 64), 0x40000) && load64(job + 24) == 0x40000);
  CHECK(!set_job_next(ByteView(job, 64), 0x40001));
  CHECK(!set_job_next(ByteView(job, 16), 0x40000));

  // The status the GPU writes back.
  const uint32_t status = reg::exception::kDataInvalidFault | 2u << 8;
  memcpy(job, &status, 4);
  const uint32_t task = 7;
  memcpy(job + 4, &task, 4);
  const uint64_t pointer = 0x1234'5678'9ABCull;
  memcpy(job + 8, &pointer, 8);
  JobStatus js;
  CHECK(read_job_status(ConstByteView(job, 64), &js));
  CHECK(js.exception() == 0x58 && js.access() == 2 && js.first_incomplete_task == 7 && js.fault_pointer == pointer);
  CHECK(!read_job_status(ConstByteView(job, 15), &js));
  CHECK(!read_job_header(ConstByteView(job, 31), &back));
}

// Bit flips of a valid header: the reader never fails on a full view, and the fields it reports are exactly the stored bits.
void test_header_bit_flips() {
  alignas(64) uint8_t job[64];
  JobHeader header;
  header.type = desc::common::job_type::kNull;
  header.index = 9;
  header.dependency1 = 4;
  CHECK(write_null_job(ByteView(job, 64), header));
  for (uint32_t bit = 0; bit < 256; ++bit) {
    uint8_t copy[64];
    memcpy(copy, job, sizeof(copy));
    copy[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    JobHeader back;
    CHECK(read_job_header(ConstByteView(copy, 64), &back));
    uint64_t raw_index = 0, raw_type = 0;
    CHECK(desc::unpack(ConstByteView(copy, 64), jh::kIndex, &raw_index) && back.index == raw_index);
    CHECK(desc::unpack(ConstByteView(copy, 64), jh::kType, &raw_type) && back.type == raw_type);
  }
  // Truncation at every length below the header.
  for (uint32_t length = 0; length < 32; ++length) {
    JobHeader back;
    CHECK(!read_job_header(ConstByteView(job, length), &back));
  }
}

}  // namespace

int main() {
  test_generated_tables();
  test_encodings();
  test_bits();
  test_jobs();
  test_header_bit_flips();
  if (g_failed) {
    printf("MaliBifrostDescriptorTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliBifrostDescriptorTest: all passed\n");
  return 0;
}
