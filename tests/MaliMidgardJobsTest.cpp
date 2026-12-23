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

// Host test: the descriptor field packer (MaliMidgardPack.hpp) and the job encoders (docs/Hardware/Arm/MaliMidgard.md 10.3): fields across
// word boundaries, refusal of values wider than a field and of fields outside the view, golden words for each job kind from the byte
// layout of 10.3, the header rules (types, indices, dependencies, Next alignment), v4 and v5 fragment payloads, read-back, and
// truncated and bit-flipped descriptors given to the readers.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardJobs.hpp"

using namespace hardware::mali_midgard;
namespace jt = hardware::mali_midgard::desc::enums::JobType;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static void test_pack() {
  uint32_t w[4] = {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
  Words words(w, 4);
  // A 12-bit field at bit 16 keeps every other bit.
  CHECK(pack(words, desc::DescriptorField{0, 16, 12}, 0x123));
  CHECK(w[0] == 0xF123FFFF);
  // A 64-bit field at word 1.
  CHECK(pack(words, desc::DescriptorField{1, 0, 64}, 0x0123456789ABCDEFull));
  CHECK(w[1] == 0x89ABCDEF && w[2] == 0x01234567 && w[3] == 0xFFFFFFFF);
  // A field crossing a word boundary at bit 28 (8 bits: 4 in word 0, 4 in word 1).
  CHECK(pack(words, desc::DescriptorField{0, 28, 8}, 0xA5));
  CHECK((w[0] >> 28) == 0x5 && (w[1] & 0xF) == 0xA);
  uint64_t v = 0;
  CHECK(unpack(ConstWords(w, 4), desc::DescriptorField{0, 28, 8}, &v) && v == 0xA5);
  CHECK(unpack(ConstWords(w, 4), desc::DescriptorField{0, 16, 12}, &v) && v == 0x123);
  // A 64-bit field at a non-zero shift spans three words.
  uint32_t z[3] = {};
  CHECK(pack(Words(z, 3), desc::DescriptorField{0, 8, 64}, 0xFFFFFFFFFFFFFFFFull));
  CHECK(z[0] == 0xFFFFFF00 && z[1] == 0xFFFFFFFF && z[2] == 0xFF);
  CHECK(unpack(ConstWords(z, 3), desc::DescriptorField{0, 8, 64}, &v) && v == ~0ull);
  CHECK(!pack(Words(z, 2), desc::DescriptorField{0, 8, 64}, 1));   // outside the view
  // Refusals leave the words unchanged.
  const uint32_t before = w[0];
  CHECK(!pack(words, desc::DescriptorField{0, 0, 4}, 0x10));        // wider than the field
  CHECK(!pack(words, desc::DescriptorField{4, 0, 1}, 1));           // outside
  CHECK(!pack(words, desc::DescriptorField{3, 31, 2}, 1));          // runs past the end
  CHECK(!pack(words, desc::DescriptorField{0, 0, 512}, 0));         // whole-descriptor union member
  CHECK(!pack(words, desc::DescriptorField{0, 0, 0}, 0));
  CHECK(!pack(words, desc::DescriptorField{0, 32, 1}, 0));
  CHECK(w[0] == before);
  CHECK(!unpack(ConstWords(w, 4), desc::DescriptorField{3, 16, 32}, &v));
  CHECK(!unpack(ConstWords(), desc::DescriptorField{0, 0, 1}, &v));
  // Signed fields.
  uint32_t s[1] = {};
  CHECK(pack_signed(Words(s, 1), desc::DescriptorField{0, 4, 8}, -1) && s[0] == 0xFF0);
  CHECK(pack_signed(Words(s, 1), desc::DescriptorField{0, 4, 8}, 127) && !pack_signed(Words(s, 1), desc::DescriptorField{0, 4, 8}, 128));
  CHECK(pack_signed(Words(s, 1), desc::DescriptorField{0, 4, 8}, -128) && !pack_signed(Words(s, 1), desc::DescriptorField{0, 4, 8}, -129));
  CHECK(fits(desc::DescriptorField{0, 0, 64}, ~0ull) && !fits(desc::DescriptorField{0, 0, 3}, 8));
}

static void test_header() {
  uint32_t w[jobs::kHeaderWords];
  memset(w, 0xAB, sizeof w);
  jobs::JobHeader h;
  h.type = jt::kTiler;
  h.index = 5;
  h.dependency1 = 4;
  h.dependency2 = 2;
  h.next = 0x0000'1234'5678'9AC0;
  h.barrier = h.invalidate_cache = h.suppress_prefetch = h.enable_texture_mapper = h.relax_dependency1 = h.relax_dependency2 = true;
  CHECK(jobs::encode_header(Words(w, 8), h));
  // Bytes 0-15 zero (written by the GPU); byte 16 = Is64b | type << 1; byte 17 = the control bits; 18-19 index; 20-23 dependencies.
  CHECK(w[0] == 0 && w[1] == 0 && w[2] == 0 && w[3] == 0);
  CHECK(w[4] == (1u | (7u << 1) | (1u << 8) | (1u << 9) | (1u << 11) | (1u << 12) | (1u << 14) | (1u << 15) | (5u << 16)));
  CHECK(w[5] == (4u | (2u << 16)) && w[6] == 0x56789AC0 && w[7] == 0x1234);
  jobs::JobHeader back;
  CHECK(jobs::decode_header(ConstWords(w, 8), &back));
  CHECK(back.type == h.type && back.index == 5 && back.dependency1 == 4 && back.dependency2 == 2 && back.next == h.next && back.barrier &&
        back.invalidate_cache && back.suppress_prefetch && back.enable_texture_mapper && back.relax_dependency1 && back.relax_dependency2);
  // The rules of 10.3.
  jobs::JobHeader bad = h;
  bad.type = 0;
  CHECK(!jobs::valid_header(bad));
  bad.type = 10;
  CHECK(!jobs::valid_header(bad));
  bad = h;
  bad.dependency1 = 5;   // not earlier
  CHECK(!jobs::valid_header(bad));
  bad = h;
  bad.dependency2 = 4;   // the same twice
  CHECK(!jobs::valid_header(bad));
  bad = h;
  bad.index = 0;         // no index with dependencies
  CHECK(!jobs::valid_header(bad));
  bad = h;
  bad.next = 0x1020;     // not 64-byte aligned
  CHECK(!jobs::valid_header(bad));
  bad.next = 1ull << 48;
  CHECK(!jobs::valid_header(bad));
  memset(w, 0xCD, sizeof w);
  CHECK(!jobs::encode_header(Words(w, 8), bad) && w[0] == 0xCDCDCDCD);   // nothing written
  CHECK(!jobs::encode_header(Words(w, 7), h));                           // too small
  jobs::JobHeader null;
  null.type = jt::kNull;
  CHECK(jobs::valid_header(null) && jobs::encode_header(Words(w, 8), null) && w[4] == (1u | (1u << 1)) && w[5] == 0);
  // A header without Is64b is not a Midgard descriptor.
  w[4] &= ~1u;
  CHECK(!jobs::decode_header(ConstWords(w, 8), &back));
  CHECK(!jobs::decode_header(ConstWords(w, 7), &back));
}

static void test_write_value_and_cache_flush() {
  uint32_t w[16];
  memset(w, 0xEE, sizeof w);
  jobs::JobHeader h;
  h.type = jt::kWriteValue;
  h.index = 2;
  h.next = 0x0200'0040;
  CHECK(jobs::encode_write_value_job(Words(w, 16), h, 0x0300'0008, desc::enums::WriteValueType::kZero));
  // 10.3: at 32 the target address, at 40 the type; the words past the 44 bytes are left alone.
  CHECK(w[4] == (1u | (2u << 1) | (2u << 16)) && w[6] == 0x02000040 && w[8] == 0x03000008 && w[9] == 0 && w[10] == 3 && w[11] == 0xEEEEEEEE);
  CHECK(!jobs::encode_write_value_job(Words(w, 10), h, 0x0300'0008, 3));        // 44 bytes needed
  CHECK(!jobs::encode_write_value_job(Words(w, 16), h, 0x0300'0004, 3));        // not 8-byte aligned
  CHECK(!jobs::encode_write_value_job(Words(w, 16), h, 0, 3));
  CHECK(!jobs::encode_write_value_job(Words(w, 16), h, 0x0300'0008, 0));
  CHECK(!jobs::encode_write_value_job(Words(w, 16), h, 0x0300'0008, 4));
  jobs::JobHeader wrong = h;
  wrong.type = jt::kCompute;
  CHECK(!jobs::encode_write_value_job(Words(w, 16), wrong, 0x0300'0008, 3));
  CHECK(w[10] == 3);   // the refused calls wrote nothing
  // Cache flush: flags at 32 (word 8) and 36 (word 9).
  jobs::JobHeader c;
  c.type = jt::kCacheFlush;
  c.index = 1;
  jobs::CacheFlush f;
  f.clean_shader_core_ls = f.invalidate_shader_core_other = f.job_manager_invalidate = f.tiler_clean = f.l2_clean = f.l2_invalidate = true;
  CHECK(jobs::encode_cache_flush_job(Words(w, 10), c, f));
  CHECK(w[4] == (1u | (3u << 1) | (1u << 16)) && w[8] == (1u | (1u << 2) | (1u << 17) | (1u << 24)) && w[9] == 3);
  CHECK(!jobs::encode_cache_flush_job(Words(w, 9), c, f));
  CHECK(!jobs::encode_cache_flush_job(Words(w, 10), h, f));
}

static void test_fragment() {
  uint32_t w[16];
  jobs::FragmentJob job;
  job.header.index = 1;
  job.min_x = 1;
  job.min_y = 2;
  job.max_x = 119;
  job.max_y = 67;
  job.framebuffer = 0x0400'0000 | 1;   // v5: MFBD tag in the low bits
  job.tile_enable_map = 0x0500'0000;
  job.tile_enable_map_row_stride = 16;
  memset(w, 0x11, sizeof w);
  CHECK(jobs::encode_fragment_job(Words(w, 16), 5, job));
  CHECK(w[4] == (1u | (9u << 1) | (1u << 16)) && w[5] == 0 && w[6] == 0 && w[7] == 0);
  CHECK(w[8] == (1u | (2u << 16)) && w[9] == (119u | (67u << 16) | (1u << 31)) && w[10] == 0x04000001 && w[11] == 0);
  CHECK(w[12] == 0x05000000 && w[13] == 0 && w[14] == 16 && w[15] == 0);
  CHECK(!jobs::encode_fragment_job(Words(w, 15), 5, job));
  // v4: 48 bytes, no tile-enable map, framebuffer 64-byte aligned.
  CHECK(!jobs::encode_fragment_job(Words(w, 12), 4, job));
  job.tile_enable_map = 0;
  job.tile_enable_map_row_stride = 0;
  CHECK(!jobs::encode_fragment_job(Words(w, 12), 4, job));   // tag bits on v4
  job.framebuffer = 0x0400'0000;
  memset(w, 0x22, sizeof w);
  CHECK(jobs::encode_fragment_job(Words(w, 12), 4, job));
  CHECK(w[8] == (1u | (2u << 16)) && w[9] == (119u | (67u << 16)) && w[10] == 0x04000000 && w[11] == 0 && w[12] == 0x22222222);
  CHECK(!jobs::encode_fragment_job(Words(w, 11), 4, job));
  CHECK(!jobs::encode_fragment_job(Words(w, 16), 6, job));
  jobs::FragmentJob bad = job;
  bad.min_x = 120;
  CHECK(!jobs::encode_fragment_job(Words(w, 16), 5, bad));
  bad = job;
  bad.max_y = 0x1000;
  bad.min_y = 0;
  CHECK(!jobs::encode_fragment_job(Words(w, 16), 5, bad));
  bad = job;
  bad.framebuffer = 0;
  CHECK(!jobs::encode_fragment_job(Words(w, 16), 5, bad));
  bad = job;
  bad.tile_enable_map_row_stride = 4;   // a stride without a map
  CHECK(!jobs::encode_fragment_job(Words(w, 16), 5, bad));
  // The header's type is forced to fragment.
  bad = job;
  bad.header.type = jt::kCompute;
  CHECK(jobs::encode_fragment_job(Words(w, 16), 5, bad) && ((w[4] >> 1) & 0x7F) == 9);
}

static void test_result_and_fuzz() {
  uint32_t w[8] = {0x58, 7, 0x0300'1000, 0, 0, 0, 0, 0};
  jobs::JobResult r;
  CHECK(jobs::read_result(ConstWords(w, 8), &r) && r.exception_status == 0x58 && r.first_incomplete_task == 7 && r.fault_pointer == 0x03001000);
  for (uint32_t n = 0; n < 4; ++n) CHECK(!jobs::read_result(ConstWords(w, n), &r));
  CHECK(jobs::read_result(ConstWords(w, 4), &r));
  // Bit flips of an encoded header: decode either refuses (Is64b cleared) or returns a header, never reads outside the view.
  jobs::JobHeader h;
  h.type = jt::kVertex;
  h.index = 3;
  h.dependency1 = 1;
  h.next = 0x0100'0000;
  uint32_t good[8];
  CHECK(jobs::encode_header(Words(good, 8), h));
  for (uint32_t bit = 0; bit < 256; ++bit) {
    uint32_t f[8];
    memcpy(f, good, sizeof f);
    f[bit / 32] ^= 1u << (bit % 32);
    jobs::JobHeader out;
    const bool ok = jobs::decode_header(ConstWords(f, 8), &out);
    CHECK(ok == (bit != 4 * 32));
    for (uint32_t n = 0; n < 8; ++n) CHECK(!jobs::decode_header(ConstWords(f, n), &out));
  }
}

int main() {
  test_pack();
  test_header();
  test_write_value_and_cache_flush();
  test_fragment();
  test_result_and_fuzz();
  if (g_failed) {
    printf("MaliMidgardJobsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardJobsTest: all passed\n");
  return 0;
}
