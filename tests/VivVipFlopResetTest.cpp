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

// Host test of the vendor NN and TP flop reset (src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipFlopReset; VipNpu.md 16.3): the
// descriptors built from the job parameters equal the stored words of VipNpu.VendorReference.md 2 and 5 at the vendor's placeholder
// addresses, the two streams equal VendorReference 1 and 4, the buffer holds the stored coefficient and kernel buffers and the inputs,
// the idle rule, and the failures.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipFlopReset.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipVendorReference.hpp"

using namespace hardware::viv_vip;
using hardware::viv_gc::VivGcCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

uint32_t le32(const std::vector<uint8_t>& bytes, uint32_t at) {
  return bytes[at] | (bytes[at + 1] << 8) | (bytes[at + 2] << 16) | (static_cast<uint32_t>(bytes[at + 3]) << 24);
}

void test_descriptors_match_the_vendor() {
  // VendorReference 2: kernel 0x037FD200 << 6, input 0xDFF6F000, output 0xDFF6E000.
  uint32_t words[kNnDescriptorMaxWords];
  CHECK(pack_nn_descriptor(flop_reset_nn_descriptor(0x037FD200u << 6, 0xDFF6F000, 0xDFF6E000), ArrayView<uint32_t>(words).first(32)).ok);
  for (uint32_t i = 0; i < 32; ++i) CHECK_EQ(words[i], vendor::kNnDescriptor[i]);
  // VendorReference 5: input 0xDFF6F000, kernel 0xDFF62000 (+0x140 per core), output 0xDFF6E000 (+22, +43).
  for (uint32_t core = 0; core < vendor::kTpCores; ++core) {
    CHECK(pack_tp_descriptor(flop_reset_tp_descriptor(core, 0xDFF6F000, 0xDFF62000, 0xDFF6E000), ArrayView<uint32_t>(words).first(32)).ok);
    for (uint32_t i = 0; i < 32; ++i) CHECK_EQ(words[i], vendor::kTpDescriptors[core][i]);
  }
}

struct Pair {
  uint32_t header, value;
};

void check_stream(ArrayView<uint32_t> written, ArrayView<const Pair> expected) {
  CHECK_EQ(written.size(), expected.size() * 2);
  if (written.size() != expected.size() * 2) return;
  for (uint32_t i = 0; i < expected.size(); ++i) {
    CHECK_EQ(written[2 * i], expected[i].header);
    CHECK_EQ(written[2 * i + 1], expected[i].value);
  }
}

void test_streams_match_the_vendor() {
  // VendorReference 1 with the descriptor at 0xDFF47000.
  static constexpr Pair kNn[] = {
      {0x08010E4E, 0x00400000}, {0x08010E4E, 0x00400000}, {0x08010E4F, 0}, {0x08010E50, 0}, {0x08010E4C, 0x40}, {0x08010E54, 0},
      {0x08010E27, 0},          {0x08010428, 0xDFF47000}, {0x08010429, 0}, {0x08010E03, 0xC23}, {0x08010E03, 0xC23},
  };
  uint32_t words[kFlopResetStreamWords];
  VivGcCommandWriter nn{ArrayView<uint32_t>(words)};
  append_flop_reset_nn(nn, 0xDFF47000 - kFlopResetLayout.nn_descriptor);
  CHECK(nn.ok());
  check_stream(nn.written(), ArrayView<const Pair>(kNn));
  // VendorReference 4 with the descriptors at 0xDFF61000, 128 bytes apart.
  static constexpr Pair kTp[] = {
      {0x08010E4E, 0x00400000}, {0x08010E4E, 0x00400000}, {0x08010E4F, 0}, {0x08010E50, 0}, {0x08010E53, 0}, {0x08010E54, 8},
      {0x08010E27, 0},          {0x0801042E, 0xDFF61001}, {0x08010E4E, 0x00400000}, {0x08010E4F, 0}, {0x08010E50, 0},
      {0x08010E53, 0},          {0x08010E54, 8},          {0x08010E27, 0}, {0x0801042E, 0xDFF61081}, {0x08010E4E, 0x00400000},
      {0x08010E4F, 0},          {0x08010E50, 0},          {0x08010E53, 0}, {0x08010E54, 0}, {0x08010E27, 0}, {0x0801042E, 0xDFF61100},
      {0x08010429, 0},          {0x08010E03, 0xC23},      {0x08010E03, 0xC23},
  };
  VivGcCommandWriter tp{ArrayView<uint32_t>(words)};
  append_flop_reset_tp(tp, 0xDFF61000 - kFlopResetLayout.tp_descriptors);
  CHECK(tp.ok());
  check_stream(tp.written(), ArrayView<const Pair>(kTp));
  // Every truncation of the writer fails instead of writing past it.
  for (uint32_t room = 0; room < 50; ++room) {
    VivGcCommandWriter small{ArrayView<uint32_t>(words).first(room)};
    append_flop_reset_tp(small, 0x10000);
    CHECK(!small.ok());
  }
}

void test_buffer() {
  const VivVipFlopResetLayout& l = kFlopResetLayout;
  // Parts in order, 64-byte aligned, none overlapping.
  const uint32_t parts[] = {l.nn_descriptor, l.nn_coefficients, l.nn_input, l.nn_output, l.tp_descriptors, l.tp_kernel, l.tp_input, l.tp_output, l.total};
  for (uint32_t i = 0; i < 8; ++i) CHECK(parts[i] % 64 == 0 && parts[i] < parts[i + 1]);
  CHECK(l.nn_coefficients - l.nn_descriptor >= 192 && l.tp_kernel - l.tp_descriptors == 3 * 128);
  constexpr uint32_t kBase = 0x00800000;
  for (const uint32_t size : {128u, 192u}) {
    std::vector<uint8_t> buffer(l.total, 0xEE);
    CHECK(fill_flop_reset_buffer(ByteView(buffer.data(), buffer.size()), kBase, size));
    // The NN descriptor at its real addresses: the vendor's words with words 5 to 7 replaced (VendorReference 2).
    for (uint32_t i = 0; i < size / 4; ++i) {
      uint32_t expected = i < 32 ? vendor::kNnDescriptor[i] : 0;
      if (i == 5) expected = (vendor::kNnDescriptor[5] & ~0x03FFFFFFu) | ((kBase + l.nn_coefficients) >> 6);
      if (i == 6) expected = kBase + l.nn_input;
      if (i == 7) expected = kBase + l.nn_output;
      CHECK_EQ(le32(buffer, l.nn_descriptor + 4 * i), expected);
    }
    for (uint32_t i = 0; i < vendor::kNnCoefficientBytes / 4; ++i) CHECK_EQ(le32(buffer, l.nn_coefficients + 4 * i), vendor::kNnCoefficients[i]);
    for (uint32_t i = 0; i < vendor::kTpKernelBytes / 4; ++i) CHECK_EQ(le32(buffer, l.tp_kernel + 4 * i), vendor::kTpKernel[i]);
    for (uint32_t core = 0; core < 3; ++core) {
      const uint32_t at = l.tp_descriptors + core * 128;
      CHECK_EQ(le32(buffer, at + 40), kBase + l.tp_input);
      CHECK_EQ(le32(buffer, at + 44), kBase + l.tp_kernel + core * 0x140);
      CHECK_EQ(le32(buffer, at + 52), kBase + l.tp_output + (core == 0 ? 0 : core == 1 ? 22 : 43));
    }
    for (uint32_t i = 0; i < vendor::kNnInputBytes; ++i) CHECK_EQ(buffer[l.nn_input + i], 0x33);
    for (uint32_t i = 0; i < vendor::kTpInputBytes; ++i) CHECK_EQ(buffer[l.tp_input + i], 0x33);
    CHECK_EQ(buffer[l.nn_input + vendor::kNnInputBytes], 0);   // the rest of each part cleared
    // The outputs: cleared, so they do not match until a job wrote them.
    CHECK(!flop_reset_outputs_match(ConstByteView(buffer.data(), buffer.size())));
    for (uint32_t i = 0; i < vendor::kNnOutputBytes; ++i) buffer[l.nn_output + i] = 0x33;
    CHECK(!flop_reset_outputs_match(ConstByteView(buffer.data(), buffer.size())));
    for (uint32_t i = 0; i < vendor::kTpOutputBytes; ++i) buffer[l.tp_output + i] = 0x33;
    CHECK(flop_reset_outputs_match(ConstByteView(buffer.data(), buffer.size())));
    buffer[l.tp_output + 63] = 0x34;
    CHECK(!flop_reset_outputs_match(ConstByteView(buffer.data(), buffer.size())));
    clear_flop_reset_outputs(ByteView(buffer.data(), buffer.size()));
    CHECK(buffer[l.tp_output] == 0 && buffer[l.nn_output] == 0 && buffer[l.nn_input] == 0x33);
  }
  // Failures: a short view, a misaligned or too high base, a descriptor size the chips do not have.
  std::vector<uint8_t> buffer(l.total);
  CHECK(!fill_flop_reset_buffer(ByteView(buffer.data(), l.total - 1), kBase, 128));
  CHECK(!fill_flop_reset_buffer(ByteView(buffer.data(), l.total), kBase + 32, 128));
  CHECK(!fill_flop_reset_buffer(ByteView(buffer.data(), l.total), 0xFFFFFF00u, 128));
  CHECK(!fill_flop_reset_buffer(ByteView(buffer.data(), l.total), kBase, 64));
  CHECK(!flop_reset_outputs_match(ConstByteView(buffer.data(), l.total - 1)));
}

void test_idle_rule() {
  VivVipChip chip;
  CHECK(describe_chip(0x8000, 0x8002, 0x5080009, 0x6000000, 0x9F, &chip) == ChipStatus::Npu);
  CHECK(chip.vendor_nn_tp_flop_reset);
  CHECK_EQ(flop_reset_idle_mask(chip), 0x7FFFFFFF);
  VivVipChipEntry entry = *chip.entry;
  entry.customer_id = 0x15;
  chip.entry = &entry;
  CHECK_EQ(flop_reset_idle_mask(chip), 0x7FFFBFFF);
  entry = *find_chip_entry(0x8000, 0x8002, 0x5080009, 0x6000000, 0x9F);
  entry.model = 0x7000;
  entry.revision = 0x6205;
  entry.product_id = 0x70007;
  entry.customer_id = 0x12;
  CHECK_EQ(flop_reset_idle_mask(chip), 0x7FFFBFFF);
  entry.customer_id = 0x13;
  CHECK_EQ(flop_reset_idle_mask(chip), 0x7FFFFFFF);
  CHECK_EQ(flop_reset_idle_mask(VivVipChip()), 0x7FFFFFFF);
  // Only the i.MX 8M Plus has the stored jobs (16.3 item 1).
  CHECK(describe_chip(0x8000, 0x7120, 0x45080009, 0, 0x88, &chip) == ChipStatus::Npu && !chip.vendor_nn_tp_flop_reset);
}

}  // namespace

int main() {
  test_descriptors_match_the_vendor();
  test_streams_match_the_vendor();
  test_buffer();
  test_idle_rule();
  if (g_failed) {
    printf("VivVipFlopResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivVipFlopResetTest: all passed\n");
  return 0;
}
