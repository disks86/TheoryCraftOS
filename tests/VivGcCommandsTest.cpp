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

// The GC front-end command encodings (GCSeries.md section 10), the bounded stream writer and the MMUv1 user-stream validator, with
// truncated streams, flipped bits and wrong relocations. Expected words are worked out by hand from the document's bit layouts.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

using namespace hardware;
using namespace hardware::viv_gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool same(ArrayView<uint32_t> got, std::vector<uint32_t> want) {
  if (got.size() != want.size()) {
    printf("  length %llu, want %zu\n", static_cast<unsigned long long>(got.size()), want.size());
    return false;
  }
  for (uint64_t i = 0; i < want.size(); ++i) {
    if (got[i] != want[i]) {
      printf("  word %llu: 0x%08x, want 0x%08x\n", static_cast<unsigned long long>(i), got[i], want[i]);
      return false;
    }
  }
  return true;
}

void test_encodings() {
  uint32_t buffer[64];
  VivGcCommandWriter w{ArrayView<uint32_t>(buffer)};
  w.load_state(0x00600, 0x12345678);                              // LOAD_STATE count 1 at 0x600: header + value, already even
  CHECK(same(w.written(), {0x08010180, 0x12345678}));
  VivGcCommandWriter w2{ArrayView<uint32_t>(buffer)};
  const uint32_t two[] = {1, 2};
  w2.load_states(0x01400, ArrayView<const uint32_t>(two), true);  // count 2, FIXP: padded to 4 words
  CHECK(same(w2.written(), {0x0C020500, 1, 2, 0}));
  VivGcCommandWriter w3{ArrayView<uint32_t>(buffer)};
  w3.end();
  w3.end_with_event(29);
  w3.nop();
  w3.wait(200);
  w3.link(2, 0x10000040);
  w3.stall(cmd::Unit::Fe, cmd::Unit::Pe);
  w3.call(4, 0x1000, 2, 0x2000);
  w3.ret();
  CHECK(w3.ok());
  CHECK(same(w3.written(), {0x10000000, 0, 0x1000011D, 0, 0x18000000, 0, 0x380000C8, 0, 0x40000002, 0x10000040, 0x48000000, 0x0701,
                            0x50000004, 0x1000, 2, 0x2000, 0x58000000, 0}));
  VivGcCommandWriter w4{ArrayView<uint32_t>(buffer)};
  w4.draw_primitives(cmd::Primitive::Triangles, 3, 10);
  w4.draw_indexed_primitives(cmd::Primitive::TriangleStrip, 0, 5, 7);
  w4.draw_instanced(cmd::Primitive::Triangles, true, 0x123456, 0x10002, 9);
  w4.chip_select(0x3);
  w4.wait_fence(0x40, 0x80001000);
  w4.draw_indirect(cmd::Primitive::Lines, true, 0x400);
  w4.compute_indirect(0x800);
  w4.snap_pages();
  w4.multi_channel(cmd::MultiChannelOp::Event, 5);
  CHECK(w4.ok());
  CHECK(same(w4.written(), {0x28000000, 4, 3, 10, 0x30000000, 5, 0, 5, 7, 0, 0x60140002, 0x01123456, 9, 0, 0x68000003, 0,
                            0x78020040, 0x80001000, 0x80000102, 0x400, 0x88000000, 0x800, 0x9800001F, 0, 0xB0060005, 0x18000000}));
  VivGcCommandWriter w5{ArrayView<uint32_t>(buffer)};
  const VivGcRect rects[] = {{1, 2, 3, 4}, {0x100, 0x200, 0x300, 0x400}};
  w5.draw_2d(ArrayView<const VivGcRect>(rects));
  CHECK(same(w5.written(), {0x20000200, 0, 0x00020001, 0x00040003, 0x02000100, 0x04000300}));
  // SEM + STALL: the FE stalls itself with the STALL command, other units through GL_STALL_TOKEN.
  VivGcCommandWriter w6{ArrayView<uint32_t>(buffer)};
  w6.semaphore_stall(cmd::Unit::Fe, cmd::Unit::Pe);
  w6.semaphore_stall(cmd::Unit::Ra, cmd::Unit::Pe);
  CHECK(w6.ok());
  const uint32_t sem = 0x08010000 | (reg::kGlSemaphoreToken >> 2), stall = 0x08010000 | (reg::kGlStallToken >> 2);
  CHECK(same(w6.written(), {sem, 0x0701, 0x48000000, 0x0701, sem, 0x0705, stall, 0x0705}));
  CHECK(cmd::sync_token(cmd::Unit::Fe, cmd::Unit::Blt) == 0x1001);
}

void test_writer_bounds() {
  uint32_t buffer[6];
  VivGcCommandWriter w{ArrayView<uint32_t>(buffer)};
  w.draw_primitives(cmd::Primitive::Points, 0, 1);
  CHECK(w.ok() && w.room() == 2);
  w.draw_indexed_primitives(cmd::Primitive::Points, 0, 1, 0);   // 6 words: does not fit
  CHECK(!w.ok() && w.position() == 4);
  w.nop();                                                      // after a failure: nothing more
  CHECK(w.position() == 4);
  // Field ranges.
  struct Bad {
    void (*make)(VivGcCommandWriter&);
  };
  for (const Bad& b : {Bad{[](VivGcCommandWriter& x) { x.end_with_event(32); }}, Bad{[](VivGcCommandWriter& x) { x.wait(0x10000); }},
                       Bad{[](VivGcCommandWriter& x) { x.link(0x10000, 0); }}, Bad{[](VivGcCommandWriter& x) { x.link(1, 4); }},
                       Bad{[](VivGcCommandWriter& x) { x.chip_select(0x10000); }}, Bad{[](VivGcCommandWriter& x) { x.wait_fence(0, 4); }},
                       Bad{[](VivGcCommandWriter& x) { x.snap_pages(0x20); }}, Bad{[](VivGcCommandWriter& x) { x.load_state(0x601, 0); }},
                       Bad{[](VivGcCommandWriter& x) { x.load_state(0x40000, 0); }}, Bad{[](VivGcCommandWriter& x) { x.draw_2d(ArrayView<const VivGcRect>()); }},
                       Bad{[](VivGcCommandWriter& x) { x.draw_instanced(cmd::Primitive::Points, false, 0x1000000, 1, 0); }},
                       Bad{[](VivGcCommandWriter& x) { x.multi_channel(cmd::MultiChannelOp::Event, 32); }},
                       Bad{[](VivGcCommandWriter& x) { x.call(1, 0x1000, 0, 0x1004); }}, Bad{[](VivGcCommandWriter& x) { x.put(0, 1); }}}) {
    uint32_t room[16];
    VivGcCommandWriter x{ArrayView<uint32_t>(room)};
    b.make(x);
    CHECK(!x.ok() && x.position() == 0);
  }
  // A LOAD_STATE of more than 1023 states is refused; 1023 is the largest.
  std::vector<uint32_t> big(2048), values(1024, 7);
  VivGcCommandWriter y{ArrayView<uint32_t>(big.data(), big.size())};
  y.load_states(0x10800, ArrayView<const uint32_t>(values.data(), 1024));
  CHECK(!y.ok() && y.position() == 0);
  VivGcCommandWriter z{ArrayView<uint32_t>(big.data(), big.size())};
  ArrayView<uint32_t> slots = z.load_states_reserve(0x10800, 1023);
  CHECK(z.ok() && slots.size() == 1023 && z.position() == 1024 && big[0] == (0x08000000u | (1023u << 16) | (0x10800 >> 2)));
  // An empty writer fails at once.
  VivGcCommandWriter none;
  none.nop();
  CHECK(!none.ok());
}

void test_address_states() {
  CHECK(is_address_state(0x01410));               // PE color address
  CHECK(is_address_state(0x02400) && is_address_state(0x02400 + 223 * 4) && !is_address_state(0x02400 + 224 * 4));
  CHECK(is_address_state(0x10800 + 511 * 4) && !is_address_state(0x10800 + 512 * 4));
  CHECK(!is_address_state(0x01412) && !is_address_state(0x00600));
  CHECK(address_states().size() == 46);
  CHECK(user_command_words(0x08010180) == 2 && user_command_words(0x08020180) == 4);
  CHECK(user_command_words(0x20000000) == 2 + 512);   // DRAW_2D count 0 = 256 rectangles
  CHECK(user_command_words(0x20010100) == 2 + 2 + 1 + 1);
  for (uint32_t op : {0x02u, 0x07u, 0x08u, 0x0Au, 0x0Bu, 0x0Du, 0x0Fu, 0x10u, 0x11u, 0x13u, 0x16u, 0x00u, 0x1Fu}) CHECK(user_command_words(op << 27) == 0);
}

void test_validator() {
  uint32_t buffer[32];
  VivGcCommandWriter w{ArrayView<uint32_t>(buffer)};
  w.load_state(0x00600, 1);                // not an address
  w.load_state(0x01410, 0x1000);           // PE color address: relocation at word 3 (byte 12)
  w.draw_primitives(cmd::Primitive::Triangles, 0, 1);
  w.stall(cmd::Unit::Fe, cmd::Unit::Pe);
  w.nop();
  CHECK(w.ok());
  const ArrayView<const uint32_t> stream(buffer, w.position());
  const uint32_t relocs[] = {12};
  StreamCheck c = check_user_stream(stream, ArrayView<const uint32_t>(relocs));
  CHECK(c.error == StreamError::None);
  // Missing relocation.
  c = check_user_stream(stream, ArrayView<const uint32_t>());
  CHECK(c.error == StreamError::MissingRelocation && c.word == 3 && c.state == 0x01410);
  const uint32_t wrong[] = {8};
  c = check_user_stream(stream, ArrayView<const uint32_t>(wrong));
  CHECK(c.error == StreamError::MissingRelocation);
  // Relocations out of order or unaligned.
  const uint32_t unordered[] = {12, 12};
  CHECK(check_user_stream(stream, ArrayView<const uint32_t>(unordered)).error == StreamError::Misaligned);
  const uint32_t odd[] = {13};
  CHECK(check_user_stream(stream, ArrayView<const uint32_t>(odd)).error == StreamError::Misaligned);
  // Truncation at every length: either accepted (a whole number of commands) or rejected as an overrun, never read past the end.
  uint32_t accepted = 0;
  for (uint32_t n = 0; n <= w.position(); ++n) {
    const StreamCheck t = check_user_stream(stream.first(n), ArrayView<const uint32_t>(relocs));
    const bool whole = n == 0 || n == 2 || n == 4 || n == 8 || n == 10 || n == 12;
    CHECK(whole ? t.error == StreamError::None || t.error == StreamError::MissingRelocation : t.error == StreamError::Overrun);
    accepted += t.error == StreamError::None;
  }
  CHECK(accepted == 6);   // every whole prefix: n == 0 and 2 have no address state, n >= 4 carries the relocation
  // Forbidden commands.
  for (uint32_t header : {0x10000000u, 0x380000C8u, 0x40000002u, 0x50000004u, 0x58000000u, 0x68000003u, 0x78020040u, 0x80000102u,
                          0x9800001Fu, 0xB0060005u}) {
    uint32_t s[4] = {header, 0, 0, 0};
    CHECK(check_user_stream(ArrayView<const uint32_t>(s), ArrayView<const uint32_t>()).error == StreamError::ForbiddenCommand);
  }
  // A LOAD_STATE spanning the 3D texture addresses needs one relocation per address word.
  std::vector<uint32_t> tex(2 + 4);
  tex[0] = 0x08000000 | (3u << 16) | (0x02400 >> 2);
  const uint32_t three[] = {4, 8, 12};
  CHECK(check_user_stream(ArrayView<const uint32_t>(tex.data(), 4), ArrayView<const uint32_t>(three)).error == StreamError::None);
  const uint32_t two[] = {4, 12};
  StreamCheck m = check_user_stream(ArrayView<const uint32_t>(tex.data(), 4), ArrayView<const uint32_t>(two));
  CHECK(m.error == StreamError::MissingRelocation && m.word == 2 && m.state == 0x02404);
  // Bit flips: every single-bit change of every word either passes or fails cleanly (sanitizers catch any read past the end).
  uint32_t errors = 0;
  for (uint32_t i = 0; i < w.position(); ++i) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      uint32_t copy[32];
      for (uint32_t k = 0; k < w.position(); ++k) copy[k] = buffer[k];
      copy[i] ^= 1u << bit;
      const StreamCheck f = check_user_stream(ArrayView<const uint32_t>(copy, w.position()), ArrayView<const uint32_t>(relocs));
      errors += f.error != StreamError::None;
      CHECK(f.word < w.position());
    }
  }
  CHECK(errors > 0);
  CHECK(stream_error_name(StreamError::Overrun)[0] != 0);
}

}  // namespace

int main() {
  test_encodings();
  test_writer_bounds();
  test_address_states();
  test_validator();
  if (g_failed) {
    printf("VivGcCommandsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcCommandsTest: all passed\n");
  return 0;
}
