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

// Host test of the generated descriptor tables (MaliValhallJmDescriptors.hpp, from docs/Hardware/Arm/MaliValhallJm.Descriptors.md) and of the field
// writer/reader (MaliValhallJmPack.*): every field of every structure written with its largest value and read back, against a bit-by-bit reference,
// with nothing outside the field changed; the storage rules; refusals; and golden words worked out by hand from the document.
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"

using namespace hardware::mali_valhall_jm;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// The reference: bit N is bit N % 8 of byte N / 8.
bool bit_of(const std::vector<uint8_t>& bytes, uint32_t bit) { return (bytes[bit / 8] >> (bit % 8)) & 1; }

void test_every_field() {
  uint32_t checked = 0;
  for (const desc::NamedField& named : desc::kAllFields) {
    const desc::DescriptorField& f = named.field;
    // Every field lies inside its structure when the document gives a size.
    if (named.structure_bytes) CHECK(uint32_t{f.bit} + f.width <= named.structure_bytes * 8);
    if (f.width > 64) {
      // An embedded structure: put() and get() refuse it.
      uint8_t record[128] = {};
      CHECK(!pack::put_raw(ByteView(record), f, 0));
      CHECK(!pack::get_raw(ConstByteView(record), f).has_value());
      continue;
    }
    const uint32_t bytes = (uint32_t{f.bit} + f.width + 7) / 8 + 3;
    for (uint8_t background : {uint8_t{0x00}, uint8_t{0xFF}, uint8_t{0x5A}}) {
      std::vector<uint8_t> record(bytes, background);
      const std::vector<uint8_t> before = record;
      const uint64_t stored = f.width == 64 ? ~uint64_t{0} : (uint64_t{1} << f.width) - 1;
      const uint64_t pattern = stored & 0xA5A5A5A5A5A5A5A5ULL;
      for (uint64_t value : {stored, pattern, uint64_t{0}}) {
        CHECK(pack::put_raw(ByteView(record.data(), record.size()), f, value));
        for (uint32_t b = 0; b < bytes * 8; ++b) {
          const bool inside = b >= f.bit && b < uint32_t{f.bit} + f.width;
          const bool want = inside ? ((value >> (b - f.bit)) & 1) != 0 : bit_of(before, b);
          if (bit_of(record, b) != want) {
            printf("  field %s bit %u\n", named.name, b);
            CHECK(false);
            break;
          }
        }
        const Optional<uint64_t> back = pack::get_raw(ConstByteView(record.data(), record.size()), f);
        CHECK(back.has_value() && *back == value);
      }
      // A value one bit too wide is refused and nothing changes.
      if (f.width < 64) {
        std::vector<uint8_t> copy = record;
        CHECK(!pack::put_raw(ByteView(record.data(), record.size()), f, uint64_t{1} << f.width));
        CHECK(copy == record);
      }
      // A record one byte too short for the field is refused.
      const uint32_t needed = (uint32_t{f.bit} + f.width + 7) / 8;
      CHECK(!pack::put_raw(ByteView(record.data(), needed - 1), f, 0));
      CHECK(!pack::get_raw(ConstByteView(record.data(), needed - 1), f).has_value());
      CHECK(pack::get_raw(ConstByteView(record.data(), needed), f).has_value());
    }
    ++checked;
  }
  CHECK(checked > 500);
}

void test_storage_rules() {
  const desc::DescriptorField minus_one{0, 4, desc::Store::MinusOne, 0};
  CHECK(!pack::encode(minus_one, 0).has_value());
  CHECK(*pack::encode(minus_one, 1) == 0);
  CHECK(*pack::encode(minus_one, 16) == 15);
  CHECK(!pack::encode(minus_one, 17).has_value());
  CHECK(pack::decode(minus_one, 15) == 16);
  const desc::DescriptorField shifted{8, 8, desc::Store::Shift, 6};
  CHECK(!pack::encode(shifted, 0x41).has_value());   // low bits set
  CHECK(*pack::encode(shifted, 0x40) == 1);
  CHECK(*pack::encode(shifted, 0xFF << 6) == 0xFF);
  CHECK(!pack::encode(shifted, 0x100 << 6).has_value());
  CHECK(pack::decode(shifted, 3) == 0xC0);
  const desc::DescriptorField log2{0, 5, desc::Store::Log2, 0};
  CHECK(!pack::encode(log2, 0).has_value());
  CHECK(!pack::encode(log2, 12).has_value());
  CHECK(*pack::encode(log2, 4096) == 12);
  CHECK(pack::decode(log2, 12) == 4096);
  uint8_t record[8] = {};
  CHECK(pack::put(ByteView(record), shifted, 0x3FC0));
  CHECK(record[1] == 0xFF && record[0] == 0);
  CHECK(*pack::get(ConstByteView(record), shifted) == 0x3FC0);
  CHECK(!pack::put(ByteView(record), minus_one, 0));
  CHECK(record[0] == 0);
}

// The Job Header of the document's companion, worked out by hand: a write-value job (type 2) with index 3, dependency 2 = 2, barrier, next 0x1_2345_6780.
void test_golden_job_header() {
  uint8_t header[desc::JobHeader::kBytes] = {};
  ByteView view(header);
  CHECK(desc::JobHeader::kBytes == 32 && desc::JobHeader::kAlign == 128);
  CHECK(pack::put(view, desc::JobHeader::kType, desc::JobType::kWriteValue));
  CHECK(pack::put(view, desc::JobHeader::kBarrier, 1));
  CHECK(pack::put(view, desc::JobHeader::kIndex, 3));
  CHECK(pack::put(view, desc::JobHeader::kDependency2, 2));
  CHECK(pack::put(view, desc::JobHeader::kNext, 0x123456780ULL));
  // Word 4: type at bit 1 (2 << 1 = 4), barrier bit 8, index at 16: 0x00030104. Word 5: dependency 2 at 16: 0x00020000. Words 6-7: next.
  CHECK(*pack::get_u32(ConstByteView(header), 16) == 0x00030104u);
  CHECK(*pack::get_u32(ConstByteView(header), 20) == 0x00020000u);
  CHECK(*pack::get_u64(ConstByteView(header), 24) == 0x123456780ULL);
  for (uint32_t i = 0; i < 16; ++i) CHECK(header[i] == 0);
  CHECK(desc::JobType::kNull == 1 && desc::JobType::kMallocVertex == 11 && desc::JobType::kFullscreen == 12);
  CHECK(desc::WriteValueType::kImmediate32 == 6);
  CHECK(desc::WriteValueJobLayout::kPayloadOffset == 32 && desc::MallocVertexJobLayout::kBytes == 384 && desc::MallocVertexJobLayout::kVaryingOffset == 320);
}

// Local Storage: WLS instances stored as log2, TLS base stored as is (the document's 48-bit pointer), the address mode in the top nibble of word 3.
void test_golden_local_storage() {
  uint8_t record[desc::LocalStorage::kBytes] = {};
  ByteView view(record);
  CHECK(pack::put(view, desc::LocalStorage::kTlsSize, 5));
  CHECK(pack::put(view, desc::LocalStorage::kWlsInstances, 8));       // log2: 3
  CHECK(pack::put(view, desc::LocalStorage::kTlsAddressMode, 1));
  CHECK(*pack::get_u32(ConstByteView(record), 0) == 5);
  CHECK(*pack::get_u32(ConstByteView(record), 4) == 3);
  CHECK(*pack::get_u32(ConstByteView(record), 12) == 0x10000000u);
  CHECK(!pack::put(view, desc::LocalStorage::kWlsInstances, 6));      // not a power of two
}

void test_word_helpers() {
  uint8_t record[12] = {};
  CHECK(pack::put_u64(ByteView(record), 4, 0x1122334455667788ULL));
  CHECK(record[4] == 0x88 && record[11] == 0x11);
  CHECK(!pack::put_u64(ByteView(record), 5, 0));
  CHECK(!pack::put_u32(ByteView(record), 9, 0));
  CHECK(!pack::put_u32(ByteView(record), ~uint64_t{0}, 0));
  CHECK(!pack::get_u64(ConstByteView(record), 6).has_value());
  CHECK(*pack::get_u32(ConstByteView(record), 8) == 0x11223344u);
}

}  // namespace

int main() {
  test_every_field();
  test_storage_rules();
  test_golden_job_header();
  test_golden_local_storage();
  test_word_helpers();
  if (g_failed) {
    printf("MaliValhallJmPackTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliValhallJmPackTest: all passed\n");
  return 0;
}
