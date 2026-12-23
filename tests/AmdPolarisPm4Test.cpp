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

// Host test of the GFX8 PM4 and SDMA encoders (docs/Hardware/AMD/VolcanicIslandsPolaris.md 10.2 to 10.4, 10.6, 10.8, 9.4 and 13.1): every
// packet word by word against the document's tables, the register ranges and their edges, padding, the 10.3 job sequence, the KIQ
// packets, the SDMA sequences with and without the SDMA 3.x NOP and burst NOP, splitting of long copies and fills, the argument checks,
// a writer that runs out of room at every possible point (nothing partial is kept), and the two register-side operations of 10.4.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSdmaPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVm.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Buffer {
  std::vector<uint32_t> words;
  AmdPolarisCommandWriter writer;
  explicit Buffer(size_t n = 4096) : words(n, 0x5A5A5A5A), writer(ArrayView<uint32_t>(words.data(), words.size())) {}
};

void expect_words(const AmdPolarisCommandWriter& writer, std::initializer_list<uint32_t> expected, int line) {
  const auto got = writer.written();
  if (got.size() != expected.size()) {
    printf("FAILED line %d: %llu words, expected %zu\n", line, (unsigned long long)got.size(), expected.size());
    ++g_failed;
    return;
  }
  size_t i = 0;
  for (const uint32_t want : expected) {
    if (got[i] != want) {
      printf("FAILED line %d: word %zu = 0x%08x, expected 0x%08x\n", line, i, got[i], want);
      ++g_failed;
    }
    ++i;
  }
}
#define EXPECT_WORDS(writer, ...) expect_words(writer, {__VA_ARGS__}, __LINE__)

uint32_t h3(uint32_t op, uint32_t body) { return pm4_type3(op, body); }

// Runs `build` on writers of every size from 0 up to the full length and checks that each either succeeds with exactly `full` or fails
// having kept nothing it wrote.
template <typename F>
void check_all_sizes(F build, int line) {
  Buffer big;
  if (!build(big.writer) || !big.writer.ok()) {
    printf("FAILED line %d: the full build failed\n", line);
    ++g_failed;
    return;
  }
  const uint64_t full = big.writer.size();
  for (uint64_t n = 0; n < full; ++n) {
    std::vector<uint32_t> words(n + 1, 0x77777777);
    AmdPolarisCommandWriter writer(ArrayView<uint32_t>(words.data(), n));
    const bool ok = build(writer);
    if (ok || writer.ok() || writer.size() != 0 || words[n] != 0x77777777) {
      printf("FAILED line %d: room %llu: ok %d, writer ok %d, kept %llu\n", line, (unsigned long long)n, ok, writer.ok(),
             (unsigned long long)writer.size());
      ++g_failed;
    }
  }
}
#define CHECK_ALL_SIZES(build) check_all_sizes(build, __LINE__)

// ------------------------------------------------------------------------------------------------------------------- 10.2

void test_headers() {
  CHECK_EQ(pm4_type3(pm4::kOpNop, 0x4000), kPm4NopPad);
  CHECK_EQ(pm4_type3(0x37, 4), 0xC0033700u);
  CHECK_EQ(pm4_type3(0x15, 3, true, true), 0xC0021503u);
  CHECK_EQ(pm4_type0(0x1234, 3), 0x00021234u);
  CHECK_EQ(kPm4Type2, 0x80000000u);

  Buffer b;
  const uint32_t body[] = {1, 2, 3};
  CHECK(pm4_packet(b.writer, 0x10, ArrayView<const uint32_t>(body, 3)));
  EXPECT_WORDS(b.writer, 0xC0021000u, 1, 2, 3);
  CHECK(!pm4_packet(b.writer, 0x10, ArrayView<const uint32_t>()));
  std::vector<uint32_t> huge(kPm4MaxBody + 1, 0);
  CHECK(!pm4_packet(b.writer, 0x10, ArrayView<const uint32_t>(huge.data(), huge.size())));
  CHECK(b.writer.ok());   // argument errors do not fail the writer

  Buffer pad;
  CHECK(pm4_pad(pad.writer, 250, kPm4RingAlignDwords));
  CHECK_EQ(pad.writer.size(), 6);
  for (const uint32_t w : pad.writer.written()) CHECK_EQ(w, kPm4NopPad);
  CHECK(pm4_pad(pad.writer, 250, kPm4RingAlignDwords));
  CHECK_EQ(pad.writer.size(), 6);   // already aligned
  CHECK(!pm4_pad(pad.writer, 0, 12));
  Buffer tight(3);
  CHECK(!pm4_pad(tight.writer, 1, 8));
  CHECK(!tight.writer.ok());
  CHECK_EQ(tight.writer.size(), 0);
}

void test_ranges() {
  struct Case {
    uint32_t index;
    bool in;
    Pm4RegisterRange range;
  } cases[] = {
      {0x1FFF, false, {}},
      {0x2000, true, Pm4RegisterRange::Config},
      {0x2BFF, true, Pm4RegisterRange::Config},
      {0x2C00, true, Pm4RegisterRange::Sh},
      {0x2FFF, true, Pm4RegisterRange::Sh},
      {0x3000, false, {}},
      {0x9FFF, false, {}},
      {0xA000, true, Pm4RegisterRange::Context},
      {0xA7FF, true, Pm4RegisterRange::Context},
      {0xA800, false, {}},
      {0xBFFF, false, {}},
      {0xC000, true, Pm4RegisterRange::Uconfig},
      {0xFFFF, true, Pm4RegisterRange::Uconfig},
      {0x10000, false, {}},
  };
  for (const Case& c : cases) {
    Pm4RegisterRange r = Pm4RegisterRange::Config;
    CHECK_EQ(pm4_register_range(c.index, &r), c.in);
    if (c.in) CHECK(r == c.range);
  }
  // The generated vid.h constants agree with the document's bases.
  CHECK_EQ(pm4::kSetConfigRegStart, 0x2000);
  CHECK_EQ(pm4::kSetContextRegStart, 0xA000);
  CHECK_EQ(pm4::kSetShRegStart, 0x2C00);
  CHECK_EQ(pm4::kSetUconfigRegStart, 0xC000);

  Buffer b;
  CHECK(pm4_set_register(b.writer, 0xC040, 0xDEADBEEF));
  EXPECT_WORDS(b.writer, h3(0x79, 2), 0x40, 0xDEADBEEF);
  b.writer.reset();
  const uint32_t values[] = {7, 8, 9};
  CHECK(pm4_set_registers(b.writer, 0xA0D4, ArrayView<const uint32_t>(values, 3)));
  EXPECT_WORDS(b.writer, h3(0x69, 4), 0xD4, 7, 8, 9);
  b.writer.reset();
  CHECK(pm4_set_registers(b.writer, 0x2E00, ArrayView<const uint32_t>(values, 3), true));
  EXPECT_WORDS(b.writer, pm4_type3(0x76, 4, true), 0x200, 7, 8, 9);
  b.writer.reset();
  CHECK(pm4_set_register(b.writer, 0x2348, 5));
  EXPECT_WORDS(b.writer, h3(0x68, 2), 0x348, 5);
  b.writer.reset();
  // Crossing the end of a range, outside every range, none.
  CHECK(!pm4_set_registers(b.writer, 0x2BFE, ArrayView<const uint32_t>(values, 3)));
  CHECK(pm4_set_registers(b.writer, 0x2BFD, ArrayView<const uint32_t>(values, 3)));
  b.writer.reset();
  CHECK(!pm4_set_register(b.writer, 0x1000, 1));
  CHECK(!pm4_set_registers(b.writer, 0xC000, ArrayView<const uint32_t>()));
  CHECK_EQ(b.writer.size(), 0);
  CHECK(pm4_ring_test(b.writer));
  EXPECT_WORDS(b.writer, h3(0x79, 2), 0x40, kRingTestValue);
}

// ------------------------------------------------------------------------------------------------------------------- 10.4

void test_writes() {
  Buffer b;
  CHECK(pm4_write_register(b.writer, Pm4Ring::Graphics, 0x54F, 0x1234));
  CHECK(pm4_write_register(b.writer, Pm4Ring::Kiq, 0x54F, 0x1234));
  CHECK(pm4_write_register(b.writer, Pm4Ring::Compute, 0x54F, 0x1234));
  EXPECT_WORDS(b.writer, h3(0x37, 4), 0x40100000, 0x54F, 0, 0x1234, h3(0x37, 4), 0x00010000, 0x54F, 0, 0x1234, h3(0x37, 4), 0x00100000,
               0x54F, 0, 0x1234);
  b.writer.reset();
  const uint32_t values[] = {0xA, 0xB};
  CHECK(pm4_write_memory(b.writer, Pm4Engine::Ce, 0x123456789ABCull, ArrayView<const uint32_t>(values, 2)));
  EXPECT_WORDS(b.writer, h3(0x37, 5), 0x80100500, 0x56789ABC, 0x1234, 0xA, 0xB);
  CHECK(!pm4_write_memory(b.writer, Pm4Engine::Me, 0x1002, ArrayView<const uint32_t>(values, 2)));
  b.writer.reset();
  CHECK(pm4_copy_register_to_memory(b.writer, 0x3045, 0x1'0000'1000ull));
  EXPECT_WORDS(b.writer, h3(0x40, 5), 0x00100500, 0x3045, 0, 0x1000, 0x1);
  CHECK(!pm4_copy_register_to_memory(b.writer, 0x3045, 0x1001));
}

void test_fences() {
  Buffer b;
  const uint32_t ev = 0x14 | (5u << 8) | (1u << 15) | (1u << 16) | (1u << 17);
  CHECK(pm4_fence_graphics(b.writer, 0x0000'1234'5678'9AB0ull, 0x1'0000'0005ull, true, true));
  EXPECT_WORDS(b.writer, h3(0x47, 5), ev, 0x56789AB0, 0x1234 | (2u << 29) | (0u << 24), 4, 1, h3(0x47, 5), ev, 0x56789AB0,
               0x1234 | (2u << 29) | (2u << 24), 5, 1);
  b.writer.reset();
  CHECK(pm4_fence_graphics(b.writer, 0x2000, 1, false, false, true));
  EXPECT_WORDS(b.writer, h3(0x47, 5), ev | (1u << 28), 0x2000, 1u << 29, 0, 0, h3(0x47, 5), ev | (1u << 28), 0x2000, 1u << 29, 1, 0);
  CHECK(!pm4_fence_graphics(b.writer, 0x2004, 1, true, false));
  b.writer.reset();
  CHECK(pm4_fence_compute(b.writer, 0x1'0000'2008ull, 9, true, true));
  EXPECT_WORDS(b.writer, h3(0x49, 6), ev, (2u << 29) | (2u << 24), 0x2008, 1, 9, 0);
  b.writer.reset();
  CHECK(pm4_fence_kiq(b.writer, 0x3000, 7, false));
  EXPECT_WORDS(b.writer, h3(0x37, 4), 0x00100500, 0x3000, 0, 7);
  b.writer.reset();
  CHECK(pm4_fence_kiq(b.writer, 0x3000, 7, true));
  EXPECT_WORDS(b.writer, h3(0x37, 4), 0x00100500, 0x3000, 0, 7, h3(0x37, 4), 0x00100000, 0x30B5, 0, 0x20000000);
  CHECK_ALL_SIZES([](AmdPolarisCommandWriter& w) { return pm4_fence_graphics(w, 0x1000, 3, false, true); });
  CHECK_ALL_SIZES([](AmdPolarisCommandWriter& w) { return pm4_fence_kiq(w, 0x1000, 3, true); });
}

void test_sync_and_flushes() {
  Buffer b;
  CHECK(pm4_pipeline_sync(b.writer, Pm4Ring::Graphics, 0x1'0000'4000ull, 42));
  CHECK(pm4_pipeline_sync(b.writer, Pm4Ring::Compute, 0x4000, 42));
  EXPECT_WORDS(b.writer, h3(0x3C, 6), 3 | (1u << 4) | (1u << 8), 0x4000, 1, 42, 0xFFFFFFFF, 4, h3(0x3C, 6), 3 | (1u << 4), 0x4000, 0, 42,
               0xFFFFFFFF, 4);
  CHECK_EQ(pm4_hdp_flush_bit(Pm4Ring::Graphics, 0, 0), 1u << 0);
  CHECK_EQ(pm4_hdp_flush_bit(Pm4Ring::Compute, 1, 0), 1u << 2);
  CHECK_EQ(pm4_hdp_flush_bit(Pm4Ring::Compute, 1, 3), 1u << 5);
  CHECK_EQ(pm4_hdp_flush_bit(Pm4Ring::Kiq, 2, 1), 1u << 7);
  b.writer.reset();
  CHECK(pm4_hdp_flush(b.writer, Pm4Ring::Graphics, 0, 0));
  CHECK(pm4_hdp_flush(b.writer, Pm4Ring::Compute, 2, 2));
  EXPECT_WORDS(b.writer, h3(0x3C, 6), 3 | (1u << 6) | (1u << 8), 0x1537, 0x1538, 1, 1, 0x20, h3(0x3C, 6), 3 | (1u << 6), 0x1537, 0x1538,
               1u << 8, 1u << 8, 0x20);
  b.writer.reset();
  const uint32_t actions = (1u << 22) | (1u << 23) | (1u << 27) | (1u << 29) | (1u << 18);
  CHECK(pm4_cache_flush(b.writer, Pm4Ring::Graphics));
  CHECK(pm4_cache_flush(b.writer, Pm4Ring::Compute));
  EXPECT_WORDS(b.writer, h3(0x43, 4), actions, 0xFFFFFFFF, 0, 0xA, h3(0x58, 6), actions, 0xFFFFFFFF, 0xFF, 0, 0, 0xA);
  b.writer.reset();
  CHECK(pm4_event_write(b.writer, kEventVsPartialFlush, 4));
  CHECK(pm4_event_write(b.writer, kEventVgtFlush, 0));
  CHECK(pm4_pfp_sync_me(b.writer));
  EXPECT_WORDS(b.writer, h3(0x46, 1), 0x40F, h3(0x46, 1), 0x24, h3(0x42, 1), 0);
}

void test_vm_operations() {
  Buffer b;
  CHECK(pm4_vm_flush(b.writer, Pm4Ring::Graphics, 3, 0x1'2345'6000ull));
  EXPECT_WORDS(b.writer, h3(0x37, 4), 0x40100000, 0x552, 0, 0x123456, h3(0x37, 4), 0x40100000, 0x51E, 0, 1u << 3, h3(0x3C, 6), 1u << 8,
               0x51E, 0, 0, 0, 0x20, h3(0x42, 1), 0);
  b.writer.reset();
  CHECK(pm4_vm_flush(b.writer, Pm4Ring::Compute, 9, 0x7000));
  EXPECT_WORDS(b.writer, h3(0x37, 4), 0x00100000, 0x50F, 0, 7, h3(0x37, 4), 0x00100000, 0x51E, 0, 1u << 9, h3(0x3C, 6), 0, 0x51E, 0, 0, 0,
               0x20);
  CHECK(!pm4_vm_flush(b.writer, Pm4Ring::Compute, 16, 0x7000));
  CHECK(!pm4_vm_flush(b.writer, Pm4Ring::Compute, 1, 0x7004));
  CHECK_ALL_SIZES([](AmdPolarisCommandWriter& w) { return pm4_vm_flush(w, Pm4Ring::Graphics, 1, 0x1000); });
  b.writer.reset();
  CHECK(pm4_set_vmid_pasid(b.writer, Pm4Ring::Graphics, 5, 0xBEEF));
  EXPECT_WORDS(b.writer, h3(0x37, 4), 0x40100000, reg::kIhVmid0Lut + 5, 0, 0xBEEF);
  CHECK(!pm4_set_vmid_pasid(b.writer, Pm4Ring::Graphics, 16, 1));

  b.writer.reset();
  Pm4GdsPartition p;
  p.gds_base = 0x100;
  p.gds_size = 0x200;
  p.gws_base = 4;
  p.gws_size = 8;
  p.oa_base = 2;
  p.oa_size = 3;
  CHECK(pm4_gds_switch(b.writer, Pm4Ring::Compute, 2, p));
  EXPECT_WORDS(b.writer, h3(0x37, 4), 0x00100000, 0x3304, 0, 0x100, h3(0x37, 4), 0x00100000, 0x3305, 0, 0x200, h3(0x37, 4), 0x00100000,
               0x3322, 0, 4 | (8u << 16), h3(0x37, 4), 0x00100000, 0x3332, 0, 0x1C);
  p.oa_size = 15;
  CHECK(!pm4_gds_switch(b.writer, Pm4Ring::Compute, 2, p));
  p.oa_base = 0;
  p.oa_size = 16;
  b.writer.reset();
  CHECK(pm4_gds_switch(b.writer, Pm4Ring::Compute, 0, p));
  CHECK_EQ(b.writer.written()[19], 0xFFFF);
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& w) { return pm4_gds_switch(w, Pm4Ring::Graphics, 1, p); });

  b.writer.reset();
  CHECK(pm4_wave_limit(b.writer, Pm4Ring::Compute, true, 0b0101));
  EXPECT_WORDS(b.writer, h3(0x37, 4), 0x00100000, 0x31C7, 0, 0x1F, h3(0x37, 4), 0x00100000, 0x31CA, 0, 1, h3(0x37, 4), 0x00100000, 0x31CC,
               0, 1);
  b.writer.reset();
  CHECK(pm4_wave_limit(b.writer, Pm4Ring::Compute, false, 0));
  CHECK_EQ(b.writer.size(), 25);
  CHECK_EQ(b.writer.written()[4], 0x07FFFFFF);
  CHECK_EQ(b.writer.written()[24], 0x7F);
  CHECK_ALL_SIZES([](AmdPolarisCommandWriter& w) { return pm4_wave_limit(w, Pm4Ring::Compute, true, 0); });
  b.writer.reset();
  CHECK(pm4_reset_wave_id(b.writer, 0x7FF));
  EXPECT_WORDS(b.writer, h3(0x68, 2), 0x1348, 0x7FF);
}

// ------------------------------------------------------------------------------------------------------------------- 10.3

void test_indirect_and_job() {
  CHECK_EQ(pm4_context_control_load(true, false, false), 0x81018003u);
  CHECK_EQ(pm4_context_control_load(true, true, false), 0x91018003u);
  CHECK_EQ(pm4_context_control_load(false, true, true), 0x90000000u);
  CHECK_EQ(pm4_context_control_load(false, true, false), 0x80000000u);
  CHECK_EQ(pm4_context_control_load(false, false, true), 0x80000000u);

  Buffer b;
  CHECK(pm4_indirect_buffer(b.writer, Pm4Ring::Graphics, false, 0x1234'5678'9ABCull, 0x40, 3));
  CHECK(pm4_indirect_buffer(b.writer, Pm4Ring::Graphics, true, 0x1000, 0x10, 0, true));
  CHECK(pm4_indirect_buffer(b.writer, Pm4Ring::Compute, false, 0x2000, 0xFFFFF, 15));
  EXPECT_WORDS(b.writer, h3(0x3F, 3), 0x56789ABC, 0x1234, 0x40 | (3u << 24), h3(0x33, 3), 0x1000, 0, 0x10 | (1u << 21), h3(0x3F, 3),
               0x2000, 0, 0xFFFFF | (15u << 24) | (1u << 23));
  CHECK(!pm4_indirect_buffer(b.writer, Pm4Ring::Compute, true, 0x2000, 1, 0));    // CE only on the graphics ring
  CHECK(!pm4_indirect_buffer(b.writer, Pm4Ring::Graphics, false, 0x2002, 1, 0));
  CHECK(!pm4_indirect_buffer(b.writer, Pm4Ring::Graphics, false, 1ull << 48, 1, 0));
  CHECK(!pm4_indirect_buffer(b.writer, Pm4Ring::Graphics, false, 0x2000, 0, 0));
  CHECK(!pm4_indirect_buffer(b.writer, Pm4Ring::Graphics, false, 0x2000, 0x100000, 0));
  CHECK(!pm4_indirect_buffer(b.writer, Pm4Ring::Graphics, false, 0x2000, 1, 16));
  b.writer.reset();
  CHECK(pm4_cond_exec(b.writer, 0x1'0000'0040ull, 12));
  CHECK(pm4_switch_buffer(b.writer));
  EXPECT_WORDS(b.writer, h3(0x22, 4), 0x40, 1, 0, 12, h3(0x8B, 1), 0);

  // A whole job: VM flush, context switch, a CE and a DE IB, the switch buffers, the fence.
  const Pm4Ib ibs[] = {{0x10000, 16, true}, {0x20000, 64, false}};
  Pm4GraphicsJob job;
  job.ibs = ArrayView<const Pm4Ib>(ibs, 2);
  job.vmid = 2;
  job.vm_flush = true;
  job.directory_address = 0x5000;
  job.previous_fence_address = 0x800;
  job.previous_sequence = 10;
  job.context_switch = true;
  job.preamble = true;
  job.fence_address = 0x800;
  job.sequence = 11;
  b.writer.reset();
  CHECK(pm4_graphics_job(b.writer, job));
  const uint32_t ev = 0x14 | (5u << 8) | (1u << 15) | (1u << 16) | (1u << 17);
  EXPECT_WORDS(b.writer,
               // pipeline sync
               h3(0x3C, 6), 3 | (1u << 4) | (1u << 8), 0x800, 0, 10, 0xFFFFFFFF, 4,
               // VM flush
               h3(0x37, 4), 0x40100000, 0x551, 0, 5, h3(0x37, 4), 0x40100000, 0x51E, 0, 4, h3(0x3C, 6), 1u << 8, 0x51E, 0, 0, 0, 0x20,
               h3(0x42, 1), 0,
               // context switch
               h3(0x46, 1), 0x40F, h3(0x46, 1), 0x24, h3(0x28, 2), 0x91018003, 0,
               // IBs
               h3(0x33, 3), 0x10000, 0, 16 | (2u << 24), h3(0x3F, 3), 0x20000, 0, 64 | (2u << 24),
               // switch buffers
               h3(0x8B, 1), 0, h3(0x8B, 1), 0,
               // fence
               h3(0x47, 5), ev, 0x800, 1u << 29, 10, 0, h3(0x47, 5), ev, 0x800, (1u << 29) | (2u << 24), 11, 0);
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& w) { return pm4_graphics_job(w, job); });

  // No flush, no switch, no CE: CONTEXT_CONTROL, the IB, the fence.
  Pm4GraphicsJob plain;
  plain.ibs = ArrayView<const Pm4Ib>(ibs + 1, 1);
  plain.fence_address = 0x800;
  plain.sequence = 12;
  plain.interrupt = false;
  b.writer.reset();
  CHECK(pm4_graphics_job(b.writer, plain));
  CHECK_EQ(b.writer.size(), 3 + 4 + 12);
  CHECK_EQ(b.writer.written()[1], 0x80000000u);

  // An invalid IB in the middle gives back the words already written and fails the writer.
  const Pm4Ib bad[] = {{0x10000, 16, false}, {0x20002, 64, false}};
  plain.ibs = ArrayView<const Pm4Ib>(bad, 2);
  b.writer.reset();
  CHECK(!pm4_graphics_job(b.writer, plain));
  CHECK(!b.writer.ok());
  CHECK_EQ(b.writer.size(), 0);
  plain.ibs = ArrayView<const Pm4Ib>();
  b.writer.reset();
  CHECK(!pm4_graphics_job(b.writer, plain));
  CHECK(b.writer.ok());

  // 10.9 SR-IOV metadata, plain structures: CE payload at the CSA (4 zero dwords, CE engine, destination 8, confirm), DE payload at
  // CSA + 0x100 (17 dwords, PFP engine) with the GDS backup (dwords 12, 13) at CSA + 4096.
  const Pm4SriovMetadata meta{0x1'0000'4000ull, false};
  const uint32_t ce_control = (8u << 8) | (1u << 20) | (2u << 30);
  const uint32_t de_control = (8u << 8) | (1u << 20) | (1u << 30);
  b.writer.reset();
  CHECK(pm4_ce_metadata(b.writer, meta));
  EXPECT_WORDS(b.writer, h3(0x37, 7), ce_control, 0x4000, 1, 0, 0, 0, 0);
  b.writer.reset();
  CHECK(pm4_de_metadata(b.writer, meta));
  EXPECT_WORDS(b.writer, h3(0x37, 20), de_control, 0x4100, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x5000, 1, 0, 0, 0);
  // Chained-IB structures: CE 10 dwords, DE 27 dwords with the backup at dwords 22, 23.
  const Pm4SriovMetadata chained{0x4000, true};
  b.writer.reset();
  CHECK(pm4_ce_metadata(b.writer, chained));
  CHECK_EQ(b.writer.size(), 4 + 10);
  CHECK_EQ(b.writer.written()[0], h3(0x37, 13));
  b.writer.reset();
  CHECK(pm4_de_metadata(b.writer, chained));
  CHECK_EQ(b.writer.size(), 4 + 27);
  CHECK_EQ(b.writer.written()[2], 0x4100u);
  CHECK_EQ(b.writer.written()[4 + 22], 0x5000u);
  CHECK_EQ(b.writer.written()[4 + 23], 0u);
  for (uint32_t i = 0; i < 27; ++i) {
    if (i != 22) CHECK_EQ(b.writer.written()[4 + i], 0u);
  }
  CHECK(pm4_metadata_chained(46, 46));
  CHECK(!pm4_metadata_chained(45, 46));
  CHECK(!pm4_metadata_chained(46, 45));
  // Bad CSA addresses write nothing.
  b.writer.reset();
  CHECK(!pm4_ce_metadata(b.writer, Pm4SriovMetadata{0x4002, false}));
  CHECK(!pm4_de_metadata(b.writer, Pm4SriovMetadata{(uint64_t{1} << 48) - 0x800, false}));
  CHECK_EQ(b.writer.size(), 0);
  CHECK(b.writer.ok());
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& w) { return pm4_de_metadata(w, chained); });

  // A preemptible SR-IOV job with the guard: COND_EXEC (skip = everything up to the fence), CE metadata, CONTEXT_CONTROL, the CE IB as
  // is, the DE metadata, the DE IB with PRE_ENB, the switch buffers, the fence (never skipped).
  Pm4GraphicsJob vf;
  vf.ibs = ArrayView<const Pm4Ib>(ibs, 2);
  vf.vmid = 1;
  vf.fence_address = 0x800;
  vf.sequence = 3;
  vf.interrupt = false;
  vf.cond_exec_address = 0x900;
  vf.sriov = &meta;
  vf.preemptible = true;
  b.writer.reset();
  CHECK(pm4_graphics_job(b.writer, vf));
  const uint32_t guarded = 8 + 3 + 4 + 21 + 4 + 4;   // CE meta, CONTEXT_CONTROL, CE IB, DE meta, DE IB, two SWITCH_BUFFERs
  CHECK_EQ(b.writer.size(), 5 + guarded + 12);
  EXPECT_WORDS(b.writer,
               h3(0x22, 4), 0x900, 0, 0, guarded,
               h3(0x37, 7), ce_control, 0x4000, 1, 0, 0, 0, 0,
               h3(0x28, 2), 0x80000000, 0,
               h3(0x33, 3), 0x10000, 0, 16 | (1u << 24),
               h3(0x37, 20), de_control, 0x4100, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x5000, 1, 0, 0, 0,
               h3(0x3F, 3), 0x20000, 0, 64 | (1u << 24) | (1u << 21),
               h3(0x8B, 1), 0, h3(0x8B, 1), 0,
               h3(0x47, 5), ev, 0x800, 1u << 29, 2, 0, h3(0x47, 5), ev, 0x800, 1u << 29, 3, 0);
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& w) { return pm4_graphics_job(w, vf); });
  // Preemptible without the metadata is refused, nothing written.
  vf.sriov = nullptr;
  b.writer.reset();
  CHECK(!pm4_graphics_job(b.writer, vf));
  CHECK_EQ(b.writer.size(), 0);
  // SR-IOV, not preemptible: CE metadata only, no PRE_ENB, no DE metadata.
  vf.sriov = &meta;
  vf.preemptible = false;
  vf.cond_exec_address = 0;
  b.writer.reset();
  CHECK(pm4_graphics_job(b.writer, vf));
  CHECK_EQ(b.writer.size(), 8 + 3 + 4 + 4 + 4 + 12);
  CHECK_EQ(b.writer.written()[8 + 3 + 4 + 3], 64u | (1u << 24));
}

// ------------------------------------------------------------------------------------------------------------------- 10.6

void test_kiq() {
  CHECK_EQ(kiq_queue_bit(1, 0, 0), 1);
  CHECK_EQ(kiq_queue_bit(1, 3, 7), 1ull << 31);
  CHECK_EQ(kiq_queue_bit(2, 1, 0), 1ull << 40);
  Buffer b;
  CHECK(pm4_set_resources(b.writer, kiq_queue_bit(1, 0, 0) | kiq_queue_bit(2, 1, 0)));
  EXPECT_WORDS(b.writer, h3(0xA0, 7), 0, 1, 1u << 8, 0, 0, 0, 0);
  b.writer.reset();
  Pm4MapQueue q;
  q.doorbell = 0x10;
  q.me = 2;
  q.pipe = 1;
  q.queue = 3;
  q.mqd_address = 0x1'2345'6000ull;
  q.wptr_address = 0x2'0000'0008ull;
  CHECK(pm4_map_queues(b.writer, q));
  EXPECT_WORDS(b.writer, h3(0xA2, 6), 1u << 29, (0x10u << 2) | (3u << 26) | (1u << 29) | (1u << 31), 0x23456000, 1, 8, 2);
  q.me = 3;
  CHECK(!pm4_map_queues(b.writer, q));
  q.me = 1;
  q.queue = 8;
  CHECK(!pm4_map_queues(b.writer, q));
  q.queue = 0;
  q.mqd_address = 0x1002;
  CHECK(!pm4_map_queues(b.writer, q));
  b.writer.reset();
  CHECK(pm4_unmap_queues(b.writer, Pm4UnmapAction::Reset, 0x11));
  EXPECT_WORDS(b.writer, h3(0xA3, 5), 1 | (1u << 29), 0x11u << 2, 0, 0, 0);
  b.writer.reset();
  Pm4QueryStatus s;
  s.context_id = 0x123;
  s.interrupt_select = 2;
  s.command = 1;
  s.doorbell = 0x20;
  s.engine = 2;
  s.fence_address = 0x9000;
  s.fence_value = 0x1'0000'0002ull;
  CHECK(pm4_query_status(b.writer, s));
  EXPECT_WORDS(b.writer, h3(0xA4, 6), 0x123 | (2u << 28) | (1u << 30), (0x20u << 2) | (2u << 25), 0x9000, 0, 2, 1);
  s.fence_address = 0x9004;
  CHECK(!pm4_query_status(b.writer, s));
  s.fence_address = 0x9000;
  s.context_id = 0x10000000;
  CHECK(!pm4_query_status(b.writer, s));
}

// ------------------------------------------------------------------------------------------------------------------- registers

void test_register_operations() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  gpu.clear_log();
  kill_vmid_waves(access, 6);
  const auto writes = gpu.writes();
  CHECK_EQ(writes.size(), 1);
  if (!writes.empty()) {
    CHECK_EQ(writes[0].index, 0x237B);
    CHECK_EQ(writes[0].value, 3 | (1u << 4) | (1u << 7) | (6u << 28));
  }
  gpu.poke(reg::kRlcGpuClockCountLsb, 0x89ABCDEF);
  gpu.poke(reg::kRlcGpuClockCountMsb, 0x01234567);
  kernel::Mutex lock;
  gpu.clear_log();
  CHECK_EQ(gpu_clock_counter(access, lock), 0x0123456789ABCDEFull);
  CHECK(gpu.writes_to(reg::kRlcCaptureGpuClockCount) == std::vector<uint32_t>{1});
  CHECK_EQ(gpu.read_count(reg::kRlcGpuClockCountLsb), 1);
  CHECK_EQ(gpu.read_count(reg::kRlcGpuClockCountMsb), 1);

  // Several threads read the counter under the one lock: every capture is followed by its own two reads.
  std::vector<std::thread> threads;
  std::atomic<int> wrong{0};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 200; ++i) wrong += gpu_clock_counter(access, lock) != 0x0123456789ABCDEFull;
    });
  }
  for (auto& t : threads) t.join();
  CHECK_EQ(wrong.load(), 0);
  const auto log = gpu.writes();
  uint32_t captures = 0;
  for (const auto& w : log) captures += w.index == reg::kRlcCaptureGpuClockCount;
  CHECK_EQ(captures, 1 + 800);
}

// ------------------------------------------------------------------------------------------------------------------- 13.1 SDMA

void test_sdma_config() {
  const SdmaConfig polaris = sdma_config(chip_info(Chip::Polaris10), 1, 31);
  CHECK(polaris.hang_workaround_nop);
  CHECK(polaris.burst_nop);
  CHECK_EQ(polaris.engine, 1);
  const SdmaConfig topaz = sdma_config(chip_info(Chip::Topaz), 0, 19);
  CHECK(!topaz.hang_workaround_nop);
  CHECK(!topaz.burst_nop);
  CHECK(sdma_config(chip_info(Chip::Carrizo), 0, 20).burst_nop);
}

void test_sdma_pad_and_ib() {
  SdmaConfig config;
  config.burst_nop = false;
  Buffer b;
  CHECK(sdma_pad(b.writer, config, 5, kSdmaRingAlignDwords));
  EXPECT_WORDS(b.writer, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  b.writer.reset();
  config.burst_nop = true;
  CHECK(sdma_pad(b.writer, config, 12, kSdmaRingAlignDwords));
  EXPECT_WORDS(b.writer, 3u << 16, 0, 0, 0);
  b.writer.reset();
  CHECK(sdma_pad(b.writer, config, 16, kSdmaRingAlignDwords));
  CHECK_EQ(b.writer.size(), 0);
  CHECK(sdma_pad(b.writer, config, 15, kSdmaRingAlignDwords));
  EXPECT_WORDS(b.writer, 0);
  CHECK(!sdma_pad(b.writer, config, 0, 6));

  for (uint64_t position = 0; position < 8; ++position) {
    b.writer.reset();
    CHECK(sdma_indirect(b.writer, position, 4, 0x1'2345'6780ull, 0x20));
    const uint64_t pad = (2 - position) & 7;
    CHECK_EQ(b.writer.size(), pad + 6);
    CHECK_EQ((position + b.writer.size()) & 7, 0);   // the packet ends on an 8-dword boundary
    const auto w = b.writer.written();
    CHECK_EQ(w[pad], 4u | (4u << 16));
    CHECK_EQ(w[pad + 1], 0x23456780);
    CHECK_EQ(w[pad + 2], 1);
    CHECK_EQ(w[pad + 3], 0x20);
    CHECK_EQ(w[pad + 4], 0);
    CHECK_EQ(w[pad + 5], 0);
  }
  CHECK(!sdma_indirect(b.writer, 0, 16, 0x1000, 1));
  CHECK(!sdma_indirect(b.writer, 0, 0, 0x1010, 1));
  CHECK(!sdma_indirect(b.writer, 0, 0, 0x1000, 0));
  CHECK(!sdma_indirect(b.writer, 0, 0, 0x1000, 0x100000));
  CHECK_ALL_SIZES([](AmdPolarisCommandWriter& w) { return sdma_indirect(w, 3, 1, 0x1000, 8); });
}

void test_sdma_sequences() {
  SdmaConfig v3;
  SdmaConfig v24;
  v24.hang_workaround_nop = false;
  Buffer b;
  CHECK(sdma_fence(b.writer, v3, 0x1'0000'1000ull, 0x2'0000'0003ull, true));
  EXPECT_WORDS(b.writer, 0, 5, 0x1000, 1, 3, 0, 5, 0x1004, 1, 2, 6, 0);
  b.writer.reset();
  CHECK(sdma_fence(b.writer, v24, 0x1000, 9, false));
  EXPECT_WORDS(b.writer, 5, 0x1000, 0, 9, 6, 0);
  CHECK(!sdma_fence(b.writer, v3, 0x1004, 9, true));
  CHECK(!sdma_fence(b.writer, v3, 0x1002, 9, false));
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& w) { return sdma_fence(w, v3, 0x1000, 9, true); });

  b.writer.reset();
  CHECK(sdma_pipeline_sync(b.writer, v3, 0x1'0000'2000ull, 77));
  EXPECT_WORDS(b.writer, 0, 8 | (3u << 28) | (1u << 31), 0x2000, 1, 77, 0xFFFFFFFF, (0xFFFu << 16) | 4);
  b.writer.reset();
  CHECK(sdma_pipeline_sync(b.writer, v24, 0x2000, 77));
  CHECK_EQ(b.writer.size(), 6);
  CHECK(!sdma_pipeline_sync(b.writer, v24, 0x2001, 77));

  b.writer.reset();
  CHECK(sdma_hdp_flush(b.writer, v3));
  SdmaConfig engine1;
  engine1.engine = 1;
  engine1.hang_workaround_nop = false;
  CHECK(sdma_hdp_flush(b.writer, engine1));
  EXPECT_WORDS(b.writer, 0, 8 | (1u << 26) | (3u << 28), 0x1538 << 2, 0x1537 << 2, 1u << 10, 1u << 10, (0xFFFu << 16) | 10,
               8 | (1u << 26) | (3u << 28), 0x1538 << 2, 0x1537 << 2, 1u << 11, 1u << 11, (0xFFFu << 16) | 10);

  b.writer.reset();
  CHECK(sdma_write_register(b.writer, 0x51E, 0x8));
  EXPECT_WORDS(b.writer, 14 | (0xFu << 28), 0x51E, 8);
  CHECK(!sdma_write_register(b.writer, 0x10000, 1));

  b.writer.reset();
  CHECK(sdma_vm_flush(b.writer, v3, 8, 0x3'0000'0000ull));
  EXPECT_WORDS(b.writer, 14 | (0xFu << 28), 0x50E, 0x300000, 14 | (0xFu << 28), 0x51E, 1u << 8, 0, 8, 0x51E << 2, 0, 0, 0,
               (0xFFFu << 16) | 10);
  CHECK(!sdma_vm_flush(b.writer, v3, 16, 0));
  CHECK(!sdma_vm_flush(b.writer, v3, 1, 0x800));
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& w) { return sdma_vm_flush(w, v3, 2, 0x1000); });
}

void test_sdma_data() {
  Buffer b;
  CHECK(sdma_copy(b.writer, 0x1'0000'0010ull, 0x2'0000'0020ull, 0x100));
  EXPECT_WORDS(b.writer, 1, 0x100, 0, 0x10, 1, 0x20, 2);
  CHECK(!sdma_copy(b.writer, 0, 0, 0));
  CHECK(!sdma_copy(b.writer, 0, 0, kSdmaMaxCopyBytes + 1));
  b.writer.reset();
  CHECK(sdma_fill(b.writer, 0x1'0000'0100ull, 0xA5A5A5A5, 0x40));
  EXPECT_WORDS(b.writer, 11, 0x100, 1, 0xA5A5A5A5, 0x40);
  CHECK(!sdma_fill(b.writer, 0x102, 0, 4));
  CHECK(!sdma_fill(b.writer, 0x100, 0, 6));

  b.writer.reset();
  const uint64_t big = 2 * kSdmaMaxCopyBytes + 0x100;
  CHECK(sdma_copy_all(b.writer, 0x1000, 0x10'0000'0000ull, big));
  CHECK_EQ(b.writer.size(), 21);
  const auto w = b.writer.written();
  CHECK_EQ(w[1], kSdmaMaxCopyBytes);
  CHECK_EQ(w[8], kSdmaMaxCopyBytes);
  CHECK_EQ(w[15], 0x100);
  CHECK_EQ(w[17], 0x1000 + 2 * kSdmaMaxCopyBytes);
  CHECK_EQ(w[19], 2 * kSdmaMaxCopyBytes);
  CHECK_EQ(w[20], 0x10);
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& wr) { return sdma_copy_all(wr, 0, 0, big); });
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& wr) { return sdma_fill_all(wr, 0, 1, big); });
  b.writer.reset();
  CHECK(sdma_fill_all(b.writer, 0x2000, 7, kSdmaMaxCopyBytes));
  CHECK_EQ(b.writer.size(), 5);
  CHECK(!sdma_fill_all(b.writer, 0x2000, 7, 0));
  CHECK(!sdma_copy_all(b.writer, 0x2000, 7, 0));

  b.writer.reset();
  const uint32_t values[] = {1, 2, 3};
  CHECK(sdma_write_memory(b.writer, 0x1'0000'0004ull, ArrayView<const uint32_t>(values, 3)));
  EXPECT_WORDS(b.writer, 2, 4, 1, 3, 1, 2, 3);
  CHECK(!sdma_write_memory(b.writer, 0x2, ArrayView<const uint32_t>(values, 3)));
  b.writer.reset();
  CHECK(sdma_ring_test(b.writer, 0x8000));
  EXPECT_WORDS(b.writer, 2, 0x8000, 0, 1, kRingTestValue);

  b.writer.reset();
  CHECK(sdma_copy_ptes(b.writer, 0x1000, 0x2000, 4));
  EXPECT_WORDS(b.writer, 1, 32, 0, 0x1000, 0, 0x2000, 0);
  CHECK(!sdma_copy_ptes(b.writer, 0x1004, 0x2000, 4));
  CHECK(!sdma_copy_ptes(b.writer, 0x1000, 0x2000, 0));
  b.writer.reset();
  uint64_t first_entry = 0;
  CHECK(pte_encode(0x1'2345'6000ull, pte::kSystem, 0, &first_entry));
  const uint64_t entries[] = {first_entry, 0xAABBCCDD'11223344ull};
  CHECK(sdma_write_ptes(b.writer, 0x3000, ArrayView<const uint64_t>(entries, 2)));
  EXPECT_WORDS(b.writer, 2, 0x3000, 0, 4, static_cast<uint32_t>(entries[0]), static_cast<uint32_t>(entries[0] >> 32), 0x11223344,
               0xAABBCCDD);
  CHECK(!sdma_write_ptes(b.writer, 0x3004, ArrayView<const uint64_t>(entries, 2)));
  b.writer.reset();
  CHECK(sdma_generate_ptes(b.writer, 0x1'0000'4000ull, 0x2'0000'0000ull, 0x1000, 0x73, 512));
  EXPECT_WORDS(b.writer, 12, 0x4000, 1, 0x73, 0, 0, 2, 0x1000, 0, 512);
  CHECK(!sdma_generate_ptes(b.writer, 0x4000, 0, 0x1000, 0, 0));
  CHECK(!sdma_generate_ptes(b.writer, 0x4000, 0, 0x1000, 0, kSdmaMaxGenerateEntries + 1));
  CHECK(!sdma_generate_ptes(b.writer, 0x4004, 0, 0x1000, 0, 1));
}

// The generated tables: the SDMA lengths of the packets the encoder writes match the document's layouts.
void test_generated() {
  CHECK_EQ(sdma::kCopyLinearDwords, 7);
  CHECK_EQ(sdma::kIndirectDwords, 6);
  CHECK_EQ(sdma::kFenceDwords, 4);
  CHECK_EQ(sdma::kPollRegmemDwords, 6);
  CHECK_EQ(sdma::kConstantFillDwords, 5);
  CHECK_EQ(sdma::kSrbmWriteDwords, 3);
  CHECK_EQ(sdma::kTrapDwords, 2);
  CHECK_EQ(sdma::kOpGenPtepde, 12);
  CHECK_EQ(pm4::kOpSetResources, 0xA0);
  CHECK_EQ(pm4::kOpSwitchBuffer, 0x8B);
  CHECK_EQ(pm4::kOpAcquireMem, 0x58);
}

}  // namespace

int main() {
  test_headers();
  test_ranges();
  test_writes();
  test_fences();
  test_sync_and_flushes();
  test_vm_operations();
  test_indirect_and_job();
  test_kiq();
  test_register_operations();
  test_sdma_config();
  test_sdma_pad_and_ib();
  test_sdma_sequences();
  test_sdma_data();
  test_generated();
  if (g_failed) {
    printf("AmdPolarisPm4Test: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisPm4Test: all passed\n");
  return 0;
}
