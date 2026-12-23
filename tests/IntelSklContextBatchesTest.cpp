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

// The render context batches of docs/Hardware/Intel/Gen9Skylake.md 10.4, 10.5 step 2 and 7.4. The expected dwords are encoded by hand
// from the document (opcodes in 4.x of Gen9Skylake.Commands.md), not by the encoder under test.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklContextBatches.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::IntelMemCommands;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

IntelSklIdentity identity(uint16_t device, uint8_t revision) {
  IntelSklIdentity id;
  CHECK(identify(device, revision, &id));
  return id;
}

// The batch up to the chicken registers, for a scratch dword at GGTT 0x1000.
constexpr uint32_t kHead[] = {
    0x04000000u,                                         // MI_ARB_ON_OFF disable
    0x12400002u, 0x0000B118u, 0x00001000u, 0x00000000u,  // MI_STORE_REGISTER_MEM (GGTT) L3SQCREG4 to the scratch dword
    0x11000001u, 0x0000B118u, 0x40600000u,               // MI_LOAD_REGISTER_IMM L3SQCREG4 = 0x40400000 | 1 << 21
    0x7A000004u, 0x00100020u, 0u, 0u, 0u, 0u,            // PIPE_CONTROL CS stall | DC flush
    0x14C00002u, 0x0000B118u, 0x00001000u, 0x00000000u,  // MI_LOAD_REGISTER_MEM (GGTT) restore
    0x7A000004u, 0x09304000u, 0x000000D0u, 0u, 0u, 0u,   // PIPE_CONTROL flush L3 | store index | CS stall | qword write | global GTT
    0x11000005u, 0x00007014u, 0x10000000u, 0x00002088u, 0x00020002u, 0x00002090u, 0x10001000u,
    0x00000000u,                                         // MI_NOOP
};
constexpr uint32_t kHeadDwords = sizeof(kHead) / sizeof(kHead[0]);
static_assert(kHeadDwords == 32);

void test_indirect_batch() {
  const IntelMemCommands commands(identity(0x1912, 0x9).mem_device());
  uint32_t page[1024] = {};
  for (uint32_t& d : page) d = 0xDEADBEEFu;
  IndirectBatchConfig config;
  config.l3sqcreg4_scratch = 0x1000;
  uint32_t bytes = 0;
  CHECK(build_indirect_batch(commands, ArrayView<uint32_t>(page), config, &bytes) == MemStatus::Ok);
  CHECK(bytes == 192);
  for (uint32_t i = 0; i < kHeadDwords; ++i) CHECK(page[i] == kHead[i]);
  CHECK(page[32] == 0x04000001u);                                  // MI_ARB_ON_OFF enable
  for (uint32_t i = 33; i < 48; ++i) CHECK(page[i] == 0);          // MI_NOOP to 64 bytes
  CHECK(page[48] == 0xDEADBEEFu);                                  // nothing after, no MI_BATCH_BUFFER_END
  CHECK(indirect_ctx_slot(0x00ABC000, bytes) == 0x00ABC003u);
  CHECK(indirect_ctx_offset_slot() == 0x980);

  // With pooled EUs (Broxton 3x6) the MEDIA_POOL_STATE dwords come before the enable.
  const IntelMemCommands lp(identity(0x5A84, 0xC).mem_device());
  config.pooled_eu = true;
  CHECK(build_indirect_batch(lp, ArrayView<uint32_t>(page), config, &bytes) == MemStatus::Ok);
  CHECK(bytes == 192);
  for (uint32_t i = 0; i < kHeadDwords; ++i) CHECK(page[i] == kHead[i]);
  const uint32_t pool[6] = {0x70050004u, 0x80000000u, 0x00777000u, 0u, 0u, 0u};
  for (uint32_t i = 0; i < 6; ++i) CHECK(page[32 + i] == pool[i]);
  CHECK(page[38] == 0x04000001u && page[39] == 0 && page[47] == 0);
}

void test_indirect_failures() {
  const IntelMemCommands commands(identity(0x1912, 0x9).mem_device());
  uint32_t page[64] = {};
  IndirectBatchConfig config;
  uint32_t bytes = 7;
  CHECK(build_indirect_batch(commands, ArrayView<uint32_t>(page), config, &bytes) == MemStatus::BadArgument);   // no scratch
  config.l3sqcreg4_scratch = 0x1002;
  CHECK(build_indirect_batch(commands, ArrayView<uint32_t>(page), config, &bytes) == MemStatus::BadArgument);   // unaligned
  config.l3sqcreg4_scratch = 0x1000;
  CHECK(build_indirect_batch(commands, ArrayView<uint32_t>(page), config, nullptr) == MemStatus::BadArgument);
  // Every size short of the batch fails, and the size is not reported.
  for (uint32_t size = 0; size < 48; ++size) {
    bytes = 7;
    CHECK(build_indirect_batch(commands, ArrayView<uint32_t>(page, size), config, &bytes) == MemStatus::NoSpace);
    CHECK(bytes == 7);
  }
  CHECK(build_indirect_batch(commands, ArrayView<uint32_t>(page, 48), config, &bytes) == MemStatus::Ok && bytes == 192);
  // Slot rules.
  CHECK(indirect_ctx_slot(0x1001, 64) == 0);
  CHECK(indirect_ctx_slot(0x1000, 0) == 0 && indirect_ctx_slot(0x1000, 65) == 0 && indirect_ctx_slot(0x1000, 64 * 64) == 0);
  CHECK(indirect_ctx_slot(uint64_t{1} << 32, 64) == 0);
  CHECK(indirect_ctx_slot(0x1000, 63 * 64) == 0x103F);
}

void test_context_workaround_batch() {
  const IntelSklIdentity id = identity(0x1912, 0x9);
  const IntelMemCommands commands(id.mem_device());
  IntelSklWaList list;
  list.masked_set(0x7014, 1u << 13);
  list.masked_clear(0xE188, 1u << 3);
  list.masked_field(0x2580, 0x7, 0x4);
  uint32_t space[64] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(emit_context_workarounds(commands, w, list) == MemStatus::Ok);
  const uint32_t expect[] = {
      0x7A000004u, 0x00101021u, 0u, 0u, 0u, 0u,   // PIPE_CONTROL CS stall | RT flush | depth flush | DC flush
      0x11000005u, 0x7014u, 0x20002000u, 0xE188u, 0x00080000u, 0x2580u, 0x00070004u,
      0x00000000u,
      0x7A000004u, 0x00101021u, 0u, 0u, 0u, 0u,
  };
  CHECK(w.count() == sizeof(expect) / sizeof(expect[0]));
  for (uint32_t i = 0; i < sizeof(expect) / sizeof(expect[0]); ++i) CHECK(space[i] == expect[i]);

  // The real list of a Skylake GT2 goes in one command too.
  IntelSklTopology t;
  const uint32_t eu[3] = {0x0100u, 0, 0};
  CHECK(decode_topology(id, (1u << 25) | (0x8u << 20), eu, &t) == MemStatus::Ok);
  IntelSklWaList real;
  context_workarounds(id, t, real);
  IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
  CHECK(emit_context_workarounds(commands, w2, real) == MemStatus::Ok);
  CHECK(space[6] == (0x11000000u | (2 * real.size() - 1)) && w2.count() == 6 + 1 + 2 * real.size() + 1 + 6);

  // Refusals: an empty list, a non-masked entry, a failed list, no room.
  IntelSklWaList empty;
  IntelMemCommandWriter w3{ArrayView<uint32_t>(space)};
  CHECK(emit_context_workarounds(commands, w3, empty) == MemStatus::BadArgument);
  IntelSklWaList rmw;
  rmw.rmw_set(0x7014, 1);
  CHECK(emit_context_workarounds(commands, w3, rmw) == MemStatus::BadArgument);
  IntelSklWaList bad;
  bad.masked_set(0x7014, 0x10000);
  CHECK(emit_context_workarounds(commands, w3, bad) == MemStatus::BadArgument);
  for (uint32_t size = 0; size < 20; ++size) {
    IntelMemCommandWriter small{ArrayView<uint32_t>(space, size)};
    CHECK(emit_context_workarounds(commands, small, list) == MemStatus::NoSpace);
  }
}

}  // namespace

int main() {
  test_indirect_batch();
  test_indirect_failures();
  test_context_workaround_batch();
  if (g_failed) {
    printf("IntelSklContextBatchesTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklContextBatchesTest: all passed\n");
  return 0;
}
