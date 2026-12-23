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

// Host test of the VIP NPU job streams (src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipStream): the vendor's NN and TP streams
// (VipNpu.VendorReference.md 1 and 4) rebuilt word for word, Mesa's form (VipNpu.md 10.4), and the failures.
#include <stdio.h>
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipStream.hpp"

using namespace hardware::viv_vip;
using hardware::viv_gc::VivGcCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

struct Pair {
  uint32_t header, value;
};

void check_stream(const char* what, ArrayView<uint32_t> written, ArrayView<const Pair> expected) {
  if (written.size() != expected.size() * 2) {
    printf("%s: %u words, expected %u\n", what, static_cast<uint32_t>(written.size()), static_cast<uint32_t>(expected.size() * 2));
    ++g_failed;
    return;
  }
  for (uint32_t i = 0; i < expected.size(); ++i) {
    if (written[2 * i] != expected[i].header || written[2 * i + 1] != expected[i].value) {
      printf("%s: entry %u = 0x%08x 0x%08x, expected 0x%08x 0x%08x\n", what, i + 1, written[2 * i], written[2 * i + 1], expected[i].header,
             expected[i].value);
      ++g_failed;
    }
  }
}

void test_vendor_nn_stream() {
  // VendorReference 1, with the descriptor at 0xDFF47000 (galcore's placeholder; bits 4:0 zero).
  static constexpr Pair kExpected[] = {
      {0x08010E4E, 0x00400000}, {0x08010E4E, 0x00400000}, {0x08010E4F, 0}, {0x08010E50, 0}, {0x08010E4C, 0x40}, {0x08010E54, 0},
      {0x08010E27, 0},          {0x08010428, 0xDFF47000}, {0x08010429, 0}, {0x08010E03, 0xC23}, {0x08010E03, 0xC23},
  };
  uint32_t words[64];
  VivGcCommandWriter writer{ArrayView<uint32_t>(words)};
  VivVipChip chip;
  CHECK(describe_chip(0x8000, 0x8002, 0x5080009, 0x6000000, 0x9F, &chip) == ChipStatus::Npu);
  JobOptions options;
  options.form = JobForm::Vendor;
  // The generator's rule gives 0x50 for this chip (VivVipChipsTest); the stored flop-reset job writes 0x40 (SMALL_BATCH off), a value
  // galcore keeps for that job alone.
  CHECK_EQ(chip.nn_config, 0x50);
  options.nn_config = 0x40;
  append_nn_job(writer, 0xDFF47000, options);
  append_epilogue(writer);
  CHECK(writer.ok());
  check_stream("vendor NN", writer.written(), ArrayView<const Pair>(kExpected));
}

void test_vendor_tp_stream() {
  // VendorReference 4: three descriptors 128 bytes apart at 0xDFF61000.
  static constexpr Pair kExpected[] = {
      {0x08010E4E, 0x00400000}, {0x08010E4E, 0x00400000}, {0x08010E4F, 0}, {0x08010E50, 0}, {0x08010E53, 0}, {0x08010E54, 8},
      {0x08010E27, 0},          {0x0801042E, 0xDFF61001},
      {0x08010E4E, 0x00400000}, {0x08010E4F, 0}, {0x08010E50, 0}, {0x08010E53, 0}, {0x08010E54, 8}, {0x08010E27, 0},
      {0x0801042E, 0xDFF61081},
      {0x08010E4E, 0x00400000}, {0x08010E4F, 0}, {0x08010E50, 0}, {0x08010E53, 0}, {0x08010E54, 0}, {0x08010E27, 0},
      {0x0801042E, 0xDFF61100}, {0x08010429, 0},
      {0x08010E03, 0xC23},      {0x08010E03, 0xC23},
  };
  uint32_t words[128];
  VivGcCommandWriter writer{ArrayView<uint32_t>(words)};
  JobOptions options;
  options.form = JobForm::Vendor;
  for (uint32_t core = 0; core < 3; ++core) append_tp_job(writer, 0xDFF61000 + core * 0x80, core, 3, true, options);
  append_epilogue(writer);
  CHECK(writer.ok());
  check_stream("vendor TP", writer.written(), ArrayView<const Pair>(kExpected));
}

void test_mesa_form() {
  // 10.4: OCB 0/0, GL_NN_CONFIG, PS_NN_INST_ADDR, PS_UNK10A4.
  static constexpr Pair kNn[] = {{0x08010E4F, 0}, {0x08010E50, 0}, {0x08010E4C, 0x10}, {0x08010428, 0x12345640}, {0x08010429, 0}};
  uint32_t words[64];
  VivGcCommandWriter nn{ArrayView<uint32_t>(words)};
  JobOptions options;
  append_nn_job(nn, 0x12345640, options);
  CHECK(nn.ok());
  check_stream("Mesa NN", nn.written(), ArrayView<const Pair>(kNn));
  // A single-descriptor TP operation (a pad): no bit 0, GL_UNK03950 0, PS_UNK10A4 after.
  static constexpr Pair kTp[] = {{0x08010E4F, 0}, {0x08010E50, 0}, {0x08010E53, 0}, {0x08010E54, 0}, {0x0801042E, 0x1000}, {0x08010429, 0}};
  VivGcCommandWriter tp{ArrayView<uint32_t>(words)};
  append_tp_job(tp, 0x1000, 0, 1, true, options);
  CHECK(tp.ok());
  check_stream("Mesa TP", tp.written(), ArrayView<const Pair>(kTp));
  // Two descriptors of an operation that does not mark GL_UNK03950: bit 0 on the first, 0 in GL_UNK03950 on both.
  VivGcCommandWriter two{ArrayView<uint32_t>(words)};
  append_tp_job(two, 0x2000, 0, 2, false, options);
  append_tp_job(two, 0x2080, 1, 2, false, options);
  CHECK(two.ok());
  CHECK_EQ(two.position(), 2 * (5 + 6));
  CHECK_EQ(words[7], 0);           // GL_UNK03950
  CHECK_EQ(words[9], 0x2001);      // first address with bit 0
  CHECK_EQ(words[19], 0x2080);
  // First-submission block.
  static constexpr Pair kFirst[] = {{0x0801028A, 0x11}, {0x08010E13, 2}};
  VivGcCommandWriter first{ArrayView<uint32_t>(words)};
  append_first_submission(first);
  CHECK(first.ok());
  check_stream("first submission", first.written(), ArrayView<const Pair>(kFirst));
}

void test_failures() {
  uint32_t value = 0;
  CHECK(instruction_address(0x1000, 1, false, &value) && value == 0x1001);
  CHECK(!instruction_address(0x1020, 0, false, &value));
  CHECK(!instruction_address(0x1000, 0x20, false, &value));
  CHECK(instruction_address(0x1000, 0, true, &value) && value == 0x40);
  CHECK(!instruction_address(0x1000, 1, true, &value));
  uint32_t words[64];
  JobOptions options;
  // Misaligned descriptor: the writer fails.
  VivGcCommandWriter a{ArrayView<uint32_t>(words)};
  append_nn_job(a, 0x1010, options);
  CHECK(!a.ok());
  VivGcCommandWriter b{ArrayView<uint32_t>(words)};
  append_tp_job(b, 0x1008, 0, 1, false, options);
  CHECK(!b.ok());
  // Index out of range, count 0.
  VivGcCommandWriter c{ArrayView<uint32_t>(words)};
  append_tp_job(c, 0x1000, 1, 1, false, options);
  CHECK(!c.ok());
  VivGcCommandWriter d{ArrayView<uint32_t>(words)};
  append_tp_job(d, 0x1000, 0, 0, false, options);
  CHECK(!d.ok());
  // No room: every truncation of the vendor NN stream's buffer fails rather than writing past it.
  for (uint32_t size = 0; size < 22; ++size) {
    VivGcCommandWriter small{ArrayView<uint32_t>(words, size)};
    JobOptions vendor;
    vendor.form = JobForm::Vendor;
    append_nn_job(small, 0x1000, vendor);
    append_epilogue(small);
    CHECK(!small.ok());
    CHECK(small.position() <= size);
  }
  VivGcCommandWriter exact{ArrayView<uint32_t>(words, 22)};
  JobOptions vendor;
  vendor.form = JobForm::Vendor;
  append_nn_job(exact, 0x1000, vendor);
  append_epilogue(exact);
  CHECK(exact.ok());
}

}  // namespace

int main() {
  test_vendor_nn_stream();
  test_vendor_tp_stream();
  test_mesa_form();
  test_failures();
  if (g_failed) {
    printf("VivVipStreamTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivVipStreamTest: all passed\n");
  return 0;
}
