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

// The golden render state builder, the context image layout and the semaphore encoders of Sandy Bridge (Gen6SandyBridge.md 10.3, 10.5,
// 10.6, the GoldenState and ContextImage companions), checked against values worked out from the documents by hand.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Semaphores.hpp"

using namespace hardware::intel_gen6;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;
namespace ci = hardware::intel_gen6::context_image;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_golden() {
  std::vector<uint32_t> buffer(kGoldenBufferBytes / 4, 0xDEADBEEFu);
  const uint64_t ggtt = 0x00340000;
  CHECK(build_golden_state(ArrayView<uint32_t>(buffer.data(), buffer.size()), ggtt) == MemStatus::Ok);
  // The batch: PIPELINE_SELECT first, MI_BATCH_BUFFER_END at 0x1EC (GoldenState companion), 0x1F0 bytes long.
  CHECK(buffer[0] == 0x69040000u);
  CHECK(golden_batch_bytes() == 0x1F0);
  CHECK(buffer[0x1EC / 4] == 0x05000000u);
  // STATE_BASE_ADDRESS at 0x18: dwords 2, 3 and 5 are 1 + the buffer address; the vertex buffer's start and end (0x1E0, 0x1E4) 0x448 +
  // the address.
  CHECK(buffer[0x18 / 4] == 0x61010008u);
  CHECK(buffer[0x20 / 4] == 0x00340001u && buffer[0x24 / 4] == 0x00340001u && buffer[0x2C / 4] == 0x00340001u);
  CHECK(buffer[0x28 / 4] == 0 && buffer[0x30 / 4] == 0);   // the others are not relocated
  CHECK(buffer[0x1E0 / 4] == 0x00340448u && buffer[0x1E4 / 4] == 0x00340448u);
  // Indirect data: the binding table at 0x200 (entries 0x220, 0x240), the CC viewport floats at 0x420, the blend state at 0x440.
  CHECK(buffer[0x200 / 4] == 0x220u && buffer[0x204 / 4] == 0x240u);
  CHECK(buffer[0x420 / 4] == 0xF99A130Cu && buffer[0x424 / 4] == 0x799A130Cu);
  CHECK(buffer[0x440 / 4] == 0x80000031u && buffer[0x444 / 4] == 0x00000003u);
  // The rest of the two pages is zero (the old contents are gone).
  CHECK(buffer[golden::kGoldenDwords] == 0 && buffer.back() == 0);
  // Every command of the list starts where the previous one ended, and its header's length field agrees (3D: bits 7:0 + 2).
  uint32_t at = 0;
  for (const golden::GoldenCommand& c : golden::kGoldenCommandList) {
    CHECK(c.offset == at);
    const uint32_t header = golden::kGoldenState[c.offset / 4];
    if ((header >> 29) == 3 && (header >> 16) != 0x6904) CHECK((header & 0xFF) + 2 == c.dwords);
    at += 4u * c.dwords;
  }
  CHECK(at == golden::kGoldenBatchBytes);
  // Failures: a short buffer, an unaligned address, a buffer whose end passes 4 GiB.
  CHECK(build_golden_state(ArrayView<uint32_t>(buffer.data(), buffer.size() - 1), ggtt) == MemStatus::BadArgument);
  CHECK(build_golden_state(ArrayView<uint32_t>(buffer.data(), buffer.size()), ggtt + 4) == MemStatus::BadArgument);
  CHECK(build_golden_state(ArrayView<uint32_t>(buffer.data(), buffer.size()), 0xFFFFF000u) == MemStatus::BadArgument);
  CHECK(build_golden_state(ArrayView<uint32_t>(buffer.data(), buffer.size()), 0xFFFFE000u) == MemStatus::Ok);
  CHECK(buffer[0x1E0 / 4] == 0xFFFFE448u);
}

void test_image_tables() {
  // The register/state context tiles dwords 0 to 0x39F (the generator checks it too); the first cache line needs software
  // initialisation and is restored even by an inhibited switch; the statistics are saved in both modes.
  uint32_t at = 0;
  for (const ci::Range& r : ci::kRegisterContext) {
    CHECK(r.first == at);
    at = r.first + r.count;
  }
  CHECK(at == 0x3A0);
  const ci::Range* control = context_range_of(0x00);
  CHECK(control && (control->flags & ci::kSoftwareInit) != 0);
  CHECK(context_range_restored(*control, true, true));
  CHECK(!context_range_restored(*control, false, false));   // "PPGTT off: X"
  CHECK(context_range_saved(*control, true) && !context_range_saved(*control, false));
  const ci::Range* tail = context_range_of(0x02);
  CHECK(tail && context_range_restored(*tail, false, true) && !context_range_saved(*tail, true));   // tail: restored only
  const ci::Range* bb = context_range_of(0x03);
  CHECK(bb && !context_range_restored(*bb, true, true));   // NR
  const ci::Range* stats = context_range_of(0x31);
  CHECK(stats && stats->first == 0x30 && stats->count == 2 && strcmp(stats->name, "IA_VERTICES_COUNT") == 0);
  CHECK(context_range_saved(*stats, false) && context_range_saved(*stats, true) && !context_range_restored(*stats, true, true));
  const ci::Range* sba = context_range_of(0x65);
  CHECK(sba && sba->first == 0x61 && sba->count == 10);
  CHECK(context_range_of(0x3A0) == nullptr);
  CHECK(ci::kPipeX3dstateWm == 0x10A && ci::kPipeX3dstateConstantPs == 0x11F && ci::kPipeX3dstateVertexBuffers == 0x003);
  CHECK(ci::kVideoMfxStatePointer0To3 == 0x08 && ci::kStatusFreeForMiStoreDataIndexMiStoreDataImm == 0x20);
}

void test_image_reader() {
  std::vector<uint32_t> words(11 * 1024, 0);
  for (uint32_t i = 0; i < words.size(); ++i) words[i] = i;
  ByteView bytes(reinterpret_cast<uint8_t*>(words.data()), words.size() * 4);
  IntelGen6ContextImage image(bytes, true);
  CHECK(image.valid());
  uint32_t v = 0;
  CHECK(image.dword(0x60, &v) && v == 0x60);
  CHECK(!image.dword(0x3A0, &v));
  ArrayView<const uint32_t> out;
  CHECK(image.range(ci::kRegisterContext[0], &out) && out.size() == ci::kRegisterContext[0].count && out[0] == 0);
  uint64_t counter = 0;
  CHECK(image.counter(ContextCounter::PsDepth, &counter) && counter == ((uint64_t{0x49} << 32) | 0x48));
  CHECK(image.counter(ContextCounter::IaVertices, &counter) && counter == ((uint64_t{0x31} << 32) | 0x30));
  // Pipelined state on page 2, the status page on page 10.
  const ci::Range wm{ci::kPipeX3dstateWm, 9, 0, "3DSTATE_WM"};
  CHECK(image.pipelined(wm, &out) == MemStatus::Ok && out[0] == 2 * 1024 + 0x10A && out.size() == 9);
  const ci::Range bad{0x1FF, 2, 0, "past the end"};
  CHECK(image.pipelined(bad, &out) == MemStatus::BadArgument);
  CHECK(image.status_page(&out) == MemStatus::Ok && out.size() == 1024 && out[0] == 10 * 1024);
  uint32_t rv = 0, rb = 0;
  CHECK(image.mailboxes(&rv, &rb) && rv == 0x58 && rb == 0x59);
  CHECK(image.clear_mailboxes());
  CHECK(image.mailboxes(&rv, &rb) && rv == 0 && rb == 0);
  CHECK(words[0x57] == 0x57 && words[0x5A] == 0x5A);   // nothing else touched
  // Without the per-process GTT: one page is enough, the pipelined state and the status page are not documented there.
  IntelGen6ContextImage flat(ByteView(bytes.data(), 4096), false);
  CHECK(flat.valid());
  CHECK(flat.pipelined(wm, &out) == MemStatus::Unsupported);
  CHECK(flat.status_page(&out) == MemStatus::Unsupported);
  // Too small or not whole pages.
  CHECK(!IntelGen6ContextImage(ByteView(bytes.data(), 4096), true).valid());
  CHECK(!IntelGen6ContextImage(ByteView(bytes.data(), 4100), false).valid());
  IntelGen6ContextImage small(ByteView(bytes.data(), 100), false);
  CHECK(!small.dword(0, &v) && !small.mailboxes(&rv, &rb) && !small.clear_mailboxes() && !small.counter(ContextCounter::PsDepth, &counter));
}

void test_semaphore_tables() {
  // 10.6: RCS 0x2040 written by VCS (select 0), 0x2044 by BCS (select 2); VCS 0x12040 by BCS, 0x12044 by RCS; BCS 0x22040 by RCS,
  // 0x22044 by VCS.
  struct Row { Engine waiter, signaller; uint32_t offset, select; };
  const Row rows[] = {
      {Engine::Render, Engine::Video, 0x2040, 0},   {Engine::Render, Engine::Blitter, 0x2044, 2},
      {Engine::Video, Engine::Blitter, 0x12040, 0}, {Engine::Video, Engine::Render, 0x12044, 2},
      {Engine::Blitter, Engine::Render, 0x22040, 0}, {Engine::Blitter, Engine::Video, 0x22044, 2},
  };
  for (const Row& r : rows) {
    uint32_t offset = 0, select = 9;
    CHECK(semaphore_mailbox(r.waiter, r.signaller, &offset) && offset == r.offset);
    CHECK(semaphore_select(r.waiter, r.signaller, &select) && select == r.select);
  }
  uint32_t x = 0;
  CHECK(!semaphore_mailbox(Engine::Video, Engine::Video, &x));
  CHECK(!semaphore_select(Engine::Render, Engine::Render, &x));
  // Strictly greater, unsigned, no wrap.
  CHECK(semaphore_passes(5, 5) && semaphore_passes(6, 5) && !semaphore_passes(4, 5));
  CHECK(!semaphore_passes(0xFFFFFFFFu, 0));   // 0 can never be awaited
  CHECK(!semaphore_passes(1, 0xFFFFFFFEu));   // a wrapped mailbox never passes
}

void test_semaphore_encoders() {
  uint32_t space[64] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 64));
  CHECK(emit_semaphore_wait(Engine::Video, Engine::Render, 42, w) == MemStatus::Ok);
  // Header 0x0B000001 | compare (20) | compare register (18) | select 2 << 16; data 41; dword 2 = 0; MI_NOOP.
  CHECK(w.count() == 4 && space[0] == (0x0B000001u | (1u << 20) | (1u << 18) | (2u << 16)) && space[1] == 41 && space[2] == 0 && space[3] == 0);
  IntelMemCommandWriter s(ArrayView<uint32_t>(space, 64));
  CHECK(semaphore_signal_dwords(Engine::Render, 7) == 8);
  CHECK(emit_semaphore_signal(Engine::Render, 9, 7, s) == MemStatus::Ok);
  // MI_NOOP + MI_LOAD_REGISTER_IMM(VCS's VRSYNC 0x12044 = 9), MI_NOOP + MI_LOAD_REGISTER_IMM(BCS's BRSYNC 0x22040 = 9).
  const uint32_t expect[8] = {0, 0x11000001u, 0x12044, 9, 0, 0x11000001u, 0x22040, 9};
  CHECK(s.count() == 8 && memcmp(space, expect, sizeof expect) == 0);
  // Only the engines in use (no blitter): one pair.
  IntelMemCommandWriter t(ArrayView<uint32_t>(space, 64));
  CHECK(semaphore_signal_dwords(Engine::Render, 3) == 4);
  CHECK(emit_semaphore_signal(Engine::Render, 9, 3, t) == MemStatus::Ok && t.count() == 4 && space[2] == 0x12044);
  // Refusals write nothing.
  IntelMemCommandWriter u(ArrayView<uint32_t>(space, 64));
  CHECK(emit_semaphore_wait(Engine::Video, Engine::Video, 3, u) == MemStatus::BadArgument);
  CHECK(emit_semaphore_wait(Engine::Video, Engine::Render, 0, u) == MemStatus::BadArgument);
  CHECK(emit_semaphore_signal(Engine::Video, 0, 7, u) == MemStatus::BadArgument);
  CHECK(u.count() == 0);
  IntelMemCommandWriter tiny(ArrayView<uint32_t>(space, 3));
  CHECK(emit_semaphore_wait(Engine::Blitter, Engine::Video, 3, tiny) == MemStatus::NoSpace && tiny.count() == 0);
  IntelMemCommandWriter seven(ArrayView<uint32_t>(space, 7));
  CHECK(emit_semaphore_signal(Engine::Blitter, 3, 7, seven) == MemStatus::NoSpace && seven.count() == 0);
}

}  // namespace

int main() {
  test_golden();
  test_image_tables();
  test_image_reader();
  test_semaphore_tables();
  test_semaphore_encoders();
  if (g_failed) {
    printf("IntelGen6ContextTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6ContextTest: all passed\n");
  return 0;
}
