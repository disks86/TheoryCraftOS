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

// The generated command tables (IntelIclCommands.hpp from the Commands, VideoCommands, Structures and Blitter companions): headers
// and lengths the main document states, the consistency of every entry (header inside dword 0, DWord Length that fits its field),
// the constants the unit wrote by hand before the tables existed, intel_mem's encoders against the Gen11 tables, and the field helpers
// with out-of-range, truncated and bit-flipped input.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::MemStatus;

static bool same(const char* a, const char* b) {
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

static const CommandInfo* find(const char* name) {
  for (const CommandInfo& c : kCommandTable)
    if (same(c.name, name)) return &c;
  return nullptr;
}

static void test_document_facts() {
  // 10.6 / 11.8 / 11.4 of the main document.
  CHECK(command::mi_flush_dw::kHeader == 0x13000000 && command::mi_flush_dw::kLength == 5 && command::mi_flush_dw::kBias == 2);
  CHECK(command::mi_flush_dw::kEngines == (kEngineBlitter | kEngineVideo));
  CHECK(command::pipe_control::kHeader == 0x7A000000 && command::pipe_control::kLength == 6);
  CHECK(command::pipe_control::kCommandCacheInvalidateEnable.lo == 29 && command::pipe_control::kPsdSyncEnable.lo == 17);
  CHECK(command::pipe_control::kGlobalSnapshotCountReset.lo == 19 && command::pipe_control::kDcFlushEnable.lo == 5);
  CHECK(command::state_base_address::kLength == 22);   // 11.1: 22 dwords on Gen11
  CHECK(command::pipeline_select::kHeader == 0x69040000 && command::pipeline_select::kPipelineSelection_Gpgpu == 2);
  CHECK(command::media_vfe_state::kMaximumNumberOfThreads.dword == 3 && command::media_vfe_state::kMaximumNumberOfThreads.lo == 16);
  // Hand-written constants of IntelIclTopology against the generated ones.
  CHECK(kSliceTableStatePointersHeader == command::gfx3dstate_slice_table_state_pointers::kHeader);
  CHECK(k3dModeHeader == command::gfx3dstate_3d_mode::kHeader);
  // The STATE_BASE_ADDRESS MOCS fields must not be left zero (11.4 step 3): the table lists all eight.
  CHECK(sizeof(command::state_base_address::kNonzero) / sizeof(CommandField) == 8);
  // SLICE_HASH_TABLE: 16 rows of 64 bits (11.3).
  CHECK(structure::slice_hash_table::kLength == kSliceHashTableDwords && structure::slice_hash_table::kGroup0.bits == 64 &&
        structure::slice_hash_table::kGroup0.count == 16);
  // Blitter companion section 3 and 11.8.
  CHECK(blt::xy_src_copy_blt::kHeader == 0x54C00000 && blt::xy_src_copy_blt::kLength == 10 && blt::xy_src_copy_blt::kDwordLength == 8);
  CHECK(blt::xy_color_blt::kHeader == 0x54000000 && blt::xy_color_blt::kLength == 7);
  CHECK(blt::xy_fast_copy_blt::kHeader == 0x50800000 && blt::xy_fast_copy_blt::kLength == 10);
  CHECK(blt::xy_text_immediate_blt::kImmediate && blt::xy_text_immediate_blt::kLength == 3);
  CHECK(blt::xy_full_mono_pattern_blt::kLength == 14 && blt::xy_mono_pat_fixed_blt::kLength == 8);
  CHECK(sizeof(blt::kCommands) / sizeof(blt::kCommands[0]) == 25);
  // Video companion: HCP and MFX commands are video-engine commands of pipeline 2.
  const CommandInfo* hcp = find("HCP_TILE_STATE");
  CHECK(hcp != nullptr && hcp->video && hcp->header == 0x73910000);
  // Enumerations.
  CHECK(enums::gfx3d_prim_topo_type::kTrilist == 4 && enums::gfx3d_compare_function::kGequal == 7);
}

static void test_table_consistency() {
  uint32_t video = 0, total = 0;
  for (const CommandInfo& c : kCommandTable) {
    ++total;
    video += c.video;
    // A fixed-length command's DWord Length (length - bias) fits its field; the header has no length bits.
    if (c.length != 0 && c.length_bits != 0) {
      CHECK(c.length >= c.bias);
      CHECK(c.length - c.bias < (1u << c.length_bits));
      CHECK((c.header & ((1u << c.length_bits) - 1u)) == 0);
    }
    CHECK((c.header >> 29) == 0 || (c.header >> 29) == 3);   // MI or GFXPIPE commands only (the blitter's live in blt::)
  }
  CHECK(total == 230 && video == 87);
  // The XY_* table: DWord Length = total - 2 and opcodes unique.
  for (const blt::BltInfo& a : blt::kCommands) {
    CHECK(a.length == a.dword_length + 2);
    uint32_t same_opcode = 0;
    for (const blt::BltInfo& b : blt::kCommands) same_opcode += a.opcode == b.opcode;
    CHECK(same_opcode == 1);
  }
}

// intel_mem's encoders that the unit uses for Gen11 against the Gen11 companion.
static void test_intel_mem_against_tables() {
  intel_mem::IntelMemCommands c(1100);
  uint32_t space[16] = {};
  intel_mem::IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(c.flush_dw(w, 0, intel_mem::PostSync::Dword, 0x1000, 5, true) == MemStatus::Ok);
  CHECK(w.count() == 4);
  CHECK((space[0] & ~command::mi_flush_dw::kDwordLength.mask()) ==
        (command::mi_flush_dw::kHeader | command::mi_flush_dw::kPostSyncOperation.place(command::mi_flush_dw::kPostSyncOperation_WriteImmediateData)));
  CHECK(command::mi_flush_dw::kDwordLength.get(space[0]) == 2);   // the 4-dword form (status, readings of pass 3)
  CHECK(command::mi_flush_dw::kDestinationAddressType.get(space[1]) == command::mi_flush_dw::kDestinationAddressType_Ggtt);
  uint64_t address = 0;
  CHECK(get_field(ArrayView<const uint32_t>(space, 4), command::mi_flush_dw::kAddress, &address) && (address << 3) == 0x1000);

  intel_mem::IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
  CHECK(c.pipe_control(w2, intel_mem::cmd::kPipeControlCsStall | intel_mem::cmd::kPipeControlDcFlushEnable) == MemStatus::Ok);
  CHECK(w2.count() == command::pipe_control::kLength);
  CHECK((space[0] & ~command::pipe_control::kDwordLength.mask()) == command::pipe_control::kHeader);
  CHECK(command::pipe_control::kDwordLength.get(space[0]) == command::pipe_control::kLength - command::pipe_control::kBias);
  CHECK(command::pipe_control::kCommandStreamerStallEnable.get(space[1]) == 1 && command::pipe_control::kDcFlushEnable.get(space[1]) == 1);

  intel_mem::IntelMemCommandWriter w3{ArrayView<uint32_t>(space)};
  CHECK(c.load_register_imm(w3, 0x7034, 0x80000640) == MemStatus::Ok);
  CHECK((space[0] & ~command::mi_load_register_imm::kDwordLength.mask() & ~(0xFu << 8)) == command::mi_load_register_imm::kHeader);
  CHECK(command::mi_load_register_imm::kDwordLength.get(space[0]) == 1 && space[1] == 0x7034 && space[2] == 0x80000640);

  intel_mem::IntelMemCommandWriter w4{ArrayView<uint32_t>(space)};
  CHECK(c.batch_buffer_start(w4, 0x123456000ull, intel_mem::BatchMode::User) == MemStatus::Ok);
  CHECK((space[0] & 0xFF800000u) == command::mi_batch_buffer_start::kHeader);
  CHECK(command::mi_batch_buffer_start::kAddressSpaceIndicator.get(space[0]) == command::mi_batch_buffer_start::kAddressSpaceIndicator_Ppgtt);
  CHECK(command::mi_batch_buffer_start::kDwordLength.get(space[0]) == 1);
  CHECK(get_field(ArrayView<const uint32_t>(space, 3), command::mi_batch_buffer_start::kBatchBufferStartAddress, &address) &&
        (address << 2) == 0x123456000ull);
  CHECK(intel_mem::cmd::kMiNoop == command::mi_noop::kHeader);
}

static void test_field_helpers() {
  uint32_t d[4] = {};
  ArrayView<uint32_t> v(d);
  // A 48-bit address at DW1[47:2] spans DW1 and DW2.
  constexpr CommandField addr{1, 2, 46};
  CHECK(put_address(v, addr, 0x0000ABCD12345678ull));
  CHECK(d[1] == 0x12345678u && d[2] == 0x0000ABCDu && d[0] == 0 && d[3] == 0);
  uint64_t got = 0;
  CHECK(get_field(ArrayView<const uint32_t>(d, 4), addr, &got) && (got << 2) == 0x0000ABCD12345678ull);
  // Misaligned and too wide addresses are refused and nothing is written.
  CHECK(!put_address(v, addr, 0x1001));
  CHECK(!put_address(v, addr, 1ull << 48));
  CHECK(d[1] == 0x12345678u && d[2] == 0x0000ABCDu);
  // Fields outside the item (truncated buffers) are refused.
  CHECK(!put_field(ArrayView<uint32_t>(d, 2), addr, 4));
  CHECK(!get_field(ArrayView<const uint32_t>(d, 2), addr, &got));
  CHECK(!put_field(v, CommandField{4, 0, 1}, 1));
  CHECK(!put_field(v, CommandField{0, 32, 1}, 1));
  CHECK(!put_field(v, CommandField{0, 0, 65}, 1));
  CHECK(!put_field(v, CommandField{0, 0, 0}, 0));
  CHECK(!put_field(v, CommandField{0, 4, 4}, 16));   // value wider than the field
  // A narrow field keeps its neighbours, also with every other bit set.
  d[0] = 0xFFFFFFFFu;
  CHECK(put_field(v, CommandField{0, 8, 4}, 0x5));
  CHECK(d[0] == 0xFFFFF5FFu);
  // A 64-bit field starting at bit 0 of a dword and one starting mid-dword (three dwords).
  for (uint32_t& x : d) x = 0;
  CHECK(put_field(v, CommandField{0, 16, 64}, 0x8000000000000001ull));
  CHECK(d[0] == 0x00010000u && d[1] == 0 && d[2] == 0x00008000u);
  CHECK(get_field(ArrayView<const uint32_t>(d, 4), CommandField{0, 16, 64}, &got) && got == 0x8000000000000001ull);
  // Bit flips in the stored image change exactly the field bit they hit.
  for (uint32_t bit = 0; bit < 64; ++bit) {
    uint32_t e[3] = {d[0], d[1], d[2]};
    const uint32_t pos = 16 + bit;
    e[pos / 32] ^= 1u << (pos % 32);
    CHECK(get_field(ArrayView<const uint32_t>(e, 3), CommandField{0, 16, 64}, &got) && got == (0x8000000000000001ull ^ (1ull << bit)));
  }
  CHECK(CommandField{0, 0, 32}.mask() == 0xFFFFFFFFu && CommandField{0, 0, 32}.place(0xDEADBEEF) == 0xDEADBEEF);
  CHECK(command_length(command::mi_flush_dw::kLength, command::mi_flush_dw::kBias) == 3);
}

int main() {
  test_document_facts();
  test_table_consistency();
  test_intel_mem_against_tables();
  test_field_helpers();
  if (g_failed) {
    printf("IntelIclCommandsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclCommandsTest: all passed\n");
  return 0;
}
