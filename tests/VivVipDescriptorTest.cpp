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

// Host test of the VIP NPU descriptor packers (src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDescriptor): the vendor's stored NN
// and TP jobs rebuilt word for word from their parameters (VipNpu.VendorReference.md 2 and 5), the split fields, the range checks, and a
// round trip through the unpacker with every single-bit flip of a descriptor.
#include <stdio.h>
#include <string.h>
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDescriptor.hpp"

using namespace hardware::viv_vip;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

// VendorReference 2: the i.MX 8M Plus flop-reset NN job.
VivVipNnDescriptor vendor_nn() {
  VivVipNnDescriptor d;
  d.no_z_offset = true;
  d.kernel_xy_size = 2;
  d.kernel_z_size = 1;
  d.kernels_per_core = 1;
  d.pooling_xy_size = 1;
  d.layer_flush = true;
  d.in_x_size = 3;
  d.in_y_size = 2;
  d.in_x_stride = 3;
  d.in_y_stride = 2;
  d.offset_bits = 5;
  d.post_multiplier = 0x8081;   // bit 0, bits 14:7 = 1, bits 22:15 = 1
  d.post_shift = 0xA;
  d.out_x_size = 2;
  d.out_y_size = 1;
  d.out_z_size = 1;
  d.rounding_mode = 1;
  d.tile_x = 2;
  d.tile_y = 1;
  d.kernel_address = 0x037FD200u << 6;
  d.in_address = 0xDFF6F000;
  d.out_address = 0xDFF6E000;
  d.kernel_caching = CacheMode::Full;
  d.kernel_y_size = 2;
  d.out_y_stride = 1;
  d.out_x_stride = 2;
  d.kernel_cache_start = 0x800;
  d.kernel_cache_end = 0x880;
  d.image_cache_end = 0x800;
  d.vendor_word18_bit28 = true;
  d.mesa_words_28_30 = false;
  return d;
}

constexpr uint32_t kVendorNnWords[32] = {0xA010004A, 0x001000C0, 0x54000000, 0x00080080, 0x02084001, 0x037FD200, 0xDFF6F000, 0xDFF6E000,
                                         0x00012004, 0, 0, 0x00000800, 0x00000880, 0, 0x00000800, 0,
                                         0x00020003, 0x01000002, 0x10000000, 0x03FFFFFF, 0, 0x03FFFFFF, 0x00040000, 0,
                                         0, 0, 0, 0, 0, 0, 0, 0};

void test_vendor_nn() {
  uint32_t words[32];
  const DescriptorResult r = pack_nn_descriptor(vendor_nn(), ArrayView<uint32_t>(words));
  CHECK(r.ok);
  for (uint32_t i = 0; i < 32; ++i)
    if (words[i] != kVendorNnWords[i]) {
      printf("NN word %u = 0x%08x, expected 0x%08x\n", i, words[i], kVendorNnWords[i]);
      ++g_failed;
    }
  // The 192-byte form: bytes 128 to 191 zero, the first 128 the same.
  uint32_t wide[48];
  for (uint32_t& w : wide) w = 0xFFFFFFFF;
  CHECK(pack_nn_descriptor(vendor_nn(), ArrayView<uint32_t>(wide)).ok);
  for (uint32_t i = 0; i < 32; ++i) CHECK_EQ(wide[i], kVendorNnWords[i]);
  for (uint32_t i = 32; i < 48; ++i) CHECK_EQ(wide[i], 0);
  // Mesa's words 28 to 30.
  VivVipNnDescriptor mesa = vendor_nn();
  mesa.mesa_words_28_30 = true;
  CHECK(pack_nn_descriptor(mesa, ArrayView<uint32_t>(words)).ok);
  CHECK_EQ(words[28], 0x03FFFFFF);
  CHECK_EQ(words[29], 0x7F800000);
  CHECK_EQ(words[30], 0xFF800000);
}

// VendorReference 5: the three TP fully-connected descriptors.
VivVipTpDescriptor vendor_tp(uint32_t core) {
  static constexpr uint32_t kUnits[3] = {22, 21, 21};
  static constexpr uint32_t kOutOffset[3] = {0, 0x16, 0x2B};
  VivVipTpDescriptor d;
  d.in_x_size = 1;
  d.in_y_size = 1;
  d.in_z_size = 2;
  d.in_stride = 1;
  d.in_slice = 1;
  d.in_tile_sequence = 3;
  d.in_image_global_mem = true;
  d.alu_i2f = true;
  d.alu_horz_proc_count = kUnits[core] - 1;
  d.alu_f2i = true;
  d.alu_load_pwl_lut_global_mem = true;
  d.in_tile_x_size = d.in_tile_y_size = d.in_tile_x_inc = d.in_tile_y_inc = 1;
  d.in_address = 0xDFF6F000;
  d.alu_load_pwl_lut_address = 0xDFF62000 + core * 0x140;
  d.out_image_global_mem = true;
  d.no_flush = core != 2;
  d.last = true;
  d.out_address = 0xDFF6E000 + kOutOffset[core];
  d.out_loop_inc[4] = 1;
  d.out_loop_count[4] = kUnits[core];
  d.flat_rounding_mode = 1;
  d.integer_rounding_mode = 1;
  d.alu_output_postshift = 9;
  d.alu_output_post_multiplier = 0x81;
  return d;
}

void test_vendor_tp() {
  for (uint32_t core = 0; core < 3; ++core) {
    uint32_t words[32];
    CHECK(pack_tp_descriptor(vendor_tp(core), ArrayView<uint32_t>(words)).ok);
    uint32_t expected[32] = {1, 0x00020001, 1, 1, 0, 0, 0, 0, 0x00010001, 0x00010001, 0xDFF6F000, 0, 0, 0, 0, 0,
                             0x00010001, 0, 0, 0x00010001, 1, 0, 0, 0, 0x0000240A, 0, 0x03FFFFFF, 0, 0x03FFFFFF, 0, 0x00008100, 0};
    expected[6] = core == 0 ? 0xA0002A1B : 0xA000281B;
    expected[11] = 0xDFF62000 + core * 0x140;
    expected[12] = core == 2 ? 0x80000002 : 0xC0000002;
    expected[13] = 0xDFF6E000 + (core == 0 ? 0 : core == 1 ? 0x16 : 0x2B);
    expected[22] = core == 0 ? 0x00010016 : 0x00010015;
    for (uint32_t i = 0; i < 32; ++i)
      if (words[i] != expected[i]) {
        printf("TP core %u word %u = 0x%08x, expected 0x%08x\n", core, i, words[i], expected[i]);
        ++g_failed;
      }
  }
}

void test_split_fields() {
  uint32_t words[32];
  VivVipNnDescriptor d;
  // Offsets: -1 in 5 bits is 0b11111: bits 2:0 in word 2, bit 3 in word 4 bits 16/17, bit 4 in word 18 bits 29/30.
  d.offset_bits = 5;
  d.in_x_offset = -1;
  d.in_y_offset = -16;
  CHECK(pack_nn_descriptor(d, ArrayView<uint32_t>(words)).ok);
  CHECK_EQ(kNnInImageXOffset.take(words[2]), 7);
  CHECK_EQ(kNnInImageYOffset.take(words[2]), 0);
  CHECK_EQ(kNnInImageXOffsetBit3.take(words[4]), 1);
  CHECK_EQ(kNnInImageYOffsetBit3.take(words[4]), 0);
  CHECK_EQ(kNnUnused72.take(words[18]), 1);
  CHECK_EQ(kNnUnused73Low.take(words[18]), 1);
  // 4-bit offsets: bit 4 is not written; -9 does not fit.
  d.offset_bits = 4;
  d.in_x_offset = -8;
  d.in_y_offset = 7;
  CHECK(pack_nn_descriptor(d, ArrayView<uint32_t>(words)).ok);
  CHECK_EQ(words[18] & (3u << 29), 0);
  CHECK_EQ(kNnInImageXOffsetBit3.take(words[4]), 1);
  CHECK_EQ(kNnInImageYOffset.take(words[2]), 7);
  d.in_x_offset = -9;
  DescriptorResult r = pack_nn_descriptor(d, ArrayView<uint32_t>(words));
  CHECK(!r.ok);
  d.in_x_offset = 8;
  CHECK(!pack_nn_descriptor(d, ArrayView<uint32_t>(words)).ok);
  // 3 bits: only word 2.
  d.offset_bits = 3;
  d.in_x_offset = -4;
  d.in_y_offset = 3;
  CHECK(pack_nn_descriptor(d, ArrayView<uint32_t>(words)).ok);
  CHECK_EQ(words[4] & (3u << 16), 0);
  d.offset_bits = 6;
  CHECK(!pack_nn_descriptor(d, ArrayView<uint32_t>(words)).ok);
  // Data types: BF16 (7) = bits 1:0 = 3, bit 2 = 1; code 8 sets the bit-3 fields.
  VivVipNnDescriptor t;
  t.kernel_type = DataType::Bf16;
  t.input_type = static_cast<DataType>(8);
  t.output_type = static_cast<DataType>(9);
  CHECK(pack_nn_descriptor(t, ArrayView<uint32_t>(words)).ok);
  CHECK_EQ(kNnKernelDataType.take(words[kNnKernelDataType.word]), 3);
  CHECK_EQ(kNnKernelDataTypeBit2.take(words[kNnKernelDataTypeBit2.word]), 1);
  CHECK_EQ(kNnUnused73High.take(words[18]), 0);
  CHECK_EQ(kNnUnused8High.take(words[19]), 1);
  CHECK_EQ(kNnUnused9Low.take(words[20]), 1);
  CHECK_EQ(kNnOutImageDataType.take(words[kNnOutImageDataType.word]), 1);
  t.output_type = static_cast<DataType>(16);
  CHECK(!pack_nn_descriptor(t, ArrayView<uint32_t>(words)).ok);
  // Multiplier and shift over their 23 and 7 bits.
  VivVipNnDescriptor m;
  m.post_multiplier = 0x7FFFFF;
  m.post_shift = 0x7F;
  CHECK(pack_nn_descriptor(m, ArrayView<uint32_t>(words)).ok);
  CHECK_EQ(kNnPostMultiplier.take(words[2]), 1);
  CHECK_EQ(kNnPostMultiplier1To6.take(words[15]), 0x3F);
  CHECK_EQ(kNnPostMultiplier7To14.take(words[17]), 0xFF);
  CHECK_EQ(kNnPostMultiplier15To22.take(words[22]), 0xFF);
  CHECK_EQ(kNnPostShift.take(words[2]), 0x1F);
  CHECK_EQ(kNnPostShiftBit56.take(words[15]), 3);
  m.post_multiplier = 0x800000;
  r = pack_nn_descriptor(m, ArrayView<uint32_t>(words));
  CHECK(!r.ok);
  m.post_multiplier = 1;
  m.post_shift = 0x80;
  CHECK(!pack_nn_descriptor(m, ArrayView<uint32_t>(words)).ok);
  // Kernel depth: 20 bits over word 0 and word 5.
  VivVipNnDescriptor z;
  z.kernel_z_size = 0xFFFFF;
  CHECK(pack_nn_descriptor(z, ArrayView<uint32_t>(words)).ok);
  CHECK_EQ(kNnKernelZSize.take(words[0]), 0x3FFF);
  CHECK_EQ(kNnKernelZSize2.take(words[5]), 0x3F);
  z.kernel_z_size = 0x100000;
  CHECK(!pack_nn_descriptor(z, ArrayView<uint32_t>(words)).ok);
  // TP post shift 7 bits split 5 + 2.
  VivVipTpDescriptor tp;
  tp.alu_output_postshift = 0x7F;
  CHECK(pack_tp_descriptor(tp, ArrayView<uint32_t>(words)).ok);
  CHECK_EQ(kTpAluOutputPostshift.take(words[24]), 0x1F);
  CHECK_EQ(kTpAluOutputPostshift56.take(words[24]), 3);
  tp.alu_output_postshift = 0x80;
  CHECK(!pack_tp_descriptor(tp, ArrayView<uint32_t>(words)).ok);
  // Signed TP window bounds.
  VivVipTpDescriptor win;
  win.in_window_x_start = -1;
  win.in_window_y_end = 32767;
  CHECK(pack_tp_descriptor(win, ArrayView<uint32_t>(words)).ok);
  CHECK_EQ(kTpInWindowXStart.take(words[kTpInWindowXStart.word]), 0xFFFF);
  win.in_window_x_start = -32769;
  CHECK(!pack_tp_descriptor(win, ArrayView<uint32_t>(words)).ok);
}

void test_range_failures() {
  uint32_t words[32];
  uint32_t short_words[31];
  // Short views.
  DescriptorResult r = pack_nn_descriptor(VivVipNnDescriptor{}, ArrayView<uint32_t>(short_words));
  CHECK(!r.ok);
  CHECK(r.field != nullptr);
  CHECK(!pack_tp_descriptor(VivVipTpDescriptor{}, ArrayView<uint32_t>(short_words)).ok);
  // One field too wide at a time, each refused and named.
  struct Case {
    void (*apply)(VivVipNnDescriptor&);
  };
  static const Case kCases[] = {
      {[](VivVipNnDescriptor& d) { d.kernel_xy_size = 16; }},
      {[](VivVipNnDescriptor& d) { d.kernels_per_core = 128; }},
      {[](VivVipNnDescriptor& d) { d.in_x_size = 0x2000; }},
      {[](VivVipNnDescriptor& d) { d.in_y_stride = 0x10000; }},
      {[](VivVipNnDescriptor& d) { d.out_z_size = 0x4000; }},
      {[](VivVipNnDescriptor& d) { d.tile_x = 128; }},
      {[](VivVipNnDescriptor& d) { d.kernel_address = 0x40; d.kernel_address |= 0x20; }},
      {[](VivVipNnDescriptor& d) { d.border_mode = 4; }},
      {[](VivVipNnDescriptor& d) { d.out_circular_end = 0x4000000; }},
      {[](VivVipNnDescriptor& d) { d.kernel_pattern_msb = 64; }},
      {[](VivVipNnDescriptor& d) { d.rounding_mode = 4; }},
  };
  for (const Case& c : kCases) {
    VivVipNnDescriptor d;
    c.apply(d);
    r = pack_nn_descriptor(d, ArrayView<uint32_t>(words));
    CHECK(!r.ok);
    CHECK(r.field != nullptr);
  }
  VivVipTpDescriptor tp;
  tp.in_type = static_cast<DataType>(8);   // 3-bit field
  CHECK(!pack_tp_descriptor(tp, ArrayView<uint32_t>(words)).ok);
  VivVipTpDescriptor tp2;
  tp2.out_loop_count[5] = 0x10000;
  CHECK(!pack_tp_descriptor(tp2, ArrayView<uint32_t>(words)).ok);
}

void test_round_trip_and_bit_flips() {
  // Every word of the vendor descriptor unpacks to its parameters and packs back to the same words, and so does every one-bit change
  // of it (the layout has no bit two fields share, and none the packer drops), except where words 28-30 then match Mesa's values.
  uint32_t words[32];
  CHECK(pack_nn_descriptor(vendor_nn(), ArrayView<uint32_t>(words)).ok);
  VivVipNnDescriptor back;
  CHECK(unpack_nn_descriptor(ArrayView<const uint32_t>(words), 5, &back));
  uint32_t again[32];
  CHECK(pack_nn_descriptor(back, ArrayView<uint32_t>(again)).ok);
  for (uint32_t i = 0; i < 32; ++i) CHECK_EQ(again[i], words[i]);
  // A flipped bit must come back exactly when it lies in a field the descriptor carries: every named field, the six "unused" bits that
  // are the high offset and data-type bits (Descriptors.md 2), and bit 28 of word 18; the packer writes 0 to the rest ("unused" and
  // "further" ranges no source gives a meaning).
  auto carried = [](uint32_t word, uint32_t bit) {
    for (const VivVipNamedField& named : kNnFields) {
      const VivVipField f = named.field;
      if (f.word != word || bit < f.shift || bit >= f.shift + f.bits) continue;
      const bool unnamed = strncmp(named.name, "Unused", 6) == 0 || strncmp(named.name, "Further", 7) == 0;
      const bool used = strcmp(named.name, "Unused71") == 0 || strcmp(named.name, "Unused72") == 0 ||
                        strcmp(named.name, "Unused73Low") == 0 || strcmp(named.name, "Unused73High") == 0 ||
                        strcmp(named.name, "Unused8High") == 0 || strcmp(named.name, "Unused9Low") == 0;
      return !unnamed || used;
    }
    return false;
  };
  uint32_t mismatches = 0, covered = 0, wrong = 0;
  for (uint32_t word = 0; word < 28; ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      uint32_t flipped[32];
      for (uint32_t i = 0; i < 32; ++i) flipped[i] = words[i];
      flipped[word] ^= 1u << bit;
      VivVipNnDescriptor d;
      if (!unpack_nn_descriptor(ArrayView<const uint32_t>(flipped), 5, &d)) {
        ++mismatches;
        continue;
      }
      uint32_t packed[32];
      if (!pack_nn_descriptor(d, ArrayView<uint32_t>(packed)).ok) {
        ++mismatches;
        continue;
      }
      bool same = true;
      for (uint32_t i = 0; i < 32; ++i) same &= packed[i] == flipped[i];
      bool only_dropped = true;   // when not the same: the packer gave back the unflipped words
      for (uint32_t i = 0; i < 32; ++i) only_dropped &= packed[i] == words[i];
      covered += same;
      if (same != carried(word, bit) || (!same && !only_dropped)) {
        printf("word %u bit %u: same %d, expected %d\n", word, bit, same, carried(word, bit));
        ++wrong;
      }
    }
  }
  CHECK_EQ(mismatches, 0);
  CHECK_EQ(wrong, 0);
  CHECK_EQ(covered, 695);   // 896 bits of words 0 to 27 less 201 unnamed ones
  // Truncated input to the unpacker.
  CHECK(!unpack_nn_descriptor(ArrayView<const uint32_t>(words, 31), 5, &back));
  CHECK(!unpack_nn_descriptor(ArrayView<const uint32_t>(words), 2, &back));
  CHECK(!unpack_nn_descriptor(ArrayView<const uint32_t>(words), 5, nullptr));
  // Sign extension helpers.
  CHECK_EQ(static_cast<uint32_t>(sign_extend(0x1F, 5)), static_cast<uint32_t>(-1));
  CHECK_EQ(sign_extend(0x0F, 5), 15);
  CHECK_EQ(twos_complement(-16, 5), 0x10);
  CHECK_EQ(data_type_bytes(DataType::Int16), 2);
  CHECK_EQ(data_type_bytes(DataType::Int8), 1);
  CHECK_EQ(data_type_bytes(DataType::Int4), 0);
}

}  // namespace

int main() {
  test_vendor_nn();
  test_vendor_tp();
  test_split_fields();
  test_range_failures();
  test_round_trip_and_bit_flips();
  if (g_failed) {
    printf("VivVipDescriptorTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivVipDescriptorTest: all passed\n");
  return 0;
}
