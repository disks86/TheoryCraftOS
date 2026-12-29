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

// The incremental render of a Mali CSF tiler heap that reached max_chunks (MaliValhallCsf/MaliCsfIncremental) against
// docs/Hardware/Arm/MaliValhallCsf.md 10.9 and 10.10 and the Commands companion: the TILER_OOM exception handler run through the stream model
// (tests/FakeMaliCsfStream.hpp, with branches, stores and SYNC_ADD64) on v10..v14: the first framebuffer on the first incremental render and the middle one
// after it, FINISH_FRAGMENT on the completed chunk range, the counter incremented, the Tiler Context's fields at 0, 40 and 48 zeroed, the caches cleaned
// and invalidated, every register of the main stream restored, no wait on the main stream's scoreboard entries, the main selection restored; the final
// pass choosing the last framebuffer and resetting the counter; SET_EXCEPTION_HANDLER; every refused description and every buffer size below the needed one.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeMaliCsfStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfIncremental.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using fake_mali_csf::Memory;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kArenaVa = 0x0000'0040'0010'0000ull;
constexpr uint64_t kTilerVa = 0x0000'0040'0800'0000ull;
constexpr uint64_t kOomVa = 0x0000'0040'0A00'0000ull;
constexpr uint64_t kSamplesVa = 0x0000'0040'0900'0000ull;
constexpr uint64_t kColor0 = 0x0000'0050'0000'0000ull;
constexpr uint32_t kWidth = 640, kHeight = 480;
constexpr uint32_t kRegCount = 96;   // usable: 92
constexpr uint64_t kTop = 0x0000'0070'0000'1000ull | 0x20, kBottom = 0x0000'0070'0004'0000ull | 0x20;
constexpr uint64_t kPolygonList = 0x0000'0071'0000'0000ull;

struct Frame {
  ColorTarget color;
  FramebufferDesc desc;
  explicit Frame(bool clear) {
    color.format = ColorFormat::R8G8B8A8Unorm;
    color.va = kColor0;
    color.row_stride = kWidth * 4;
    color.clear = clear;
    color.clear_rgba8 = 0x11223344u;
    desc.width = kWidth;
    desc.height = kHeight;
    desc.colors = ArrayView<const ColorTarget>(&color, 1);
    CHECK(select_tile_size(TileBudget{8192, 4096}, 4, 0, 1, &desc.tile) == Status::Ok);
    desc.tiler_context_va = kTilerVa;
    desc.sample_positions_va = kSamplesVa;
  }
};

struct Scene {
  Memory arena{kArenaVa, 16384};
  Memory tiler{kTilerVa, 128};
  Memory oom{kOomVa, kOomContextBytes};
  FramebufferEncoded first, middle, last, normal;
  Scene(uint32_t arch) {
    DescriptorArena a(ByteView(arena.host.data(), arena.host.size()), kArenaVa);
    Frame cleared(true), loaded(false);
    CHECK(encode_framebuffer(arch, cleared.desc, a, &first) == Status::Ok);
    CHECK(encode_framebuffer(arch, loaded.desc, a, &middle) == Status::Ok);
    CHECK(encode_framebuffer(arch, loaded.desc, a, &last) == Status::Ok);
    CHECK(encode_framebuffer(arch, cleared.desc, a, &normal) == Status::Ok);
    CHECK(init_oom_context(ByteView(oom.host.data(), oom.host.size())) == Status::Ok);
    fill_tiler();
  }
  void fill_tiler() {
    for (uint32_t w = 0; w < 32; ++w) tiler.put(kTilerVa + 4 * w, 0x5A5A'0000u + w);
    put64(tiler, kTilerVa, kPolygonList);
    put64(tiler, kTilerVa + 40, kTop);
    put64(tiler, kTilerVa + 48, kBottom);
  }
  static void put64(Memory& m, uint64_t at, uint64_t v) {
    m.put(at, static_cast<uint32_t>(v));
    m.put(at + 4, static_cast<uint32_t>(v >> 32));
  }
  uint64_t counter() const { return oom.word64(kOomVa, 0); }
};

IncrementalRender render_of(const Scene& s) {
  IncrementalRender r;
  r.oom_context_va = kOomVa;
  r.tiler_context_va = kTilerVa;
  r.first = s.first;
  r.middle = s.middle;
  r.address_reg = 88;
  r.counter_reg = 80;
  r.range_reg = 64;
  r.scratch_reg = 70;
  r.endpoint_slot = 4;
  r.other_slot = 5;
  r.finish_slot = 6;
  r.main_endpoint_slot = 1;
  r.main_other_slot = 2;
  return r;
}

void seed(fake_mali_csf::Stream& st) {
  for (uint32_t i = 0; i < st.regs.size(); ++i) st.regs[i] = 0xA000'0000u + i;
}

// The FBD the one fragment job of the run used.
uint64_t fragment_fbd(uint32_t arch, const fake_mali_csf::Stream& st, uint32_t* runs) {
  const auto events = st.find(arch < 14 ? 7 : 14);
  *runs = static_cast<uint32_t>(events.size());
  if (events.size() != 1) return 0;
  return arch < 14 ? events[0]->reg64(40) : events[0]->reg64(54);
}

uint64_t fbd_of(uint32_t arch, const FramebufferEncoded& fb) { return arch < 14 ? fb.fbd_pointer : fb.fbd_va; }

// Runs the handler once and checks everything it must leave behind; `expected` is the framebuffer it must use.
void run_handler(uint32_t arch, Scene& scene, ArrayView<const uint64_t> words, const FramebufferEncoded& expected, uint64_t counter_after) {
  fake_mali_csf::Stream st;
  seed(st);
  scene.fill_tiler();
  CHECK(st.execute(words, {&scene.arena, &scene.tiler, &scene.oom}));
  CHECK(!st.bad_load);
  uint32_t runs = 0;
  CHECK(fragment_fbd(arch, st, &runs) == fbd_of(arch, expected) && runs == 1);
  const auto finishes = st.find(11);
  CHECK(finishes.size() == 1);
  if (finishes.size() == 1) {
    const fake_mali_csf::Event& f = *finishes[0];
    CHECK(f.reg64(64) == kTop && f.reg64(66) == kBottom);
    // Increment [0], wait on the handler's endpoint and other entries (4, 5) [31:16], signal 6 [51:48].
    CHECK((f.word & 1) == 1 && ((f.word >> 16) & 0xFFFF) == 0x30 && ((f.word >> 48) & 0xF) == 6);
  }
  CHECK(scene.counter() == counter_after);
  CHECK(scene.oom.word(kOomVa, 2) == 0);   // the sync object's error word
  // The Tiler Context: the polygon list and the completed range zeroed, the rest untouched.
  for (uint32_t w = 0; w < 32; ++w) {
    const bool cleared = w == 0 || w == 1 || (w >= 10 && w <= 13);
    CHECK(scene.tiler.word(kTilerVa, w) == (cleared ? 0u : 0x5A5A'0000u + w));
  }
  // FLUSH_CACHE2: L2 and LSC clean + invalidate, other none, the flush ID register holding 0.
  const auto flushes = st.find(36);
  CHECK(flushes.size() == 1);
  if (flushes.size() == 1) {
    const fake_mali_csf::Event& f = *flushes[0];
    CHECK((f.word & 0xF) == 3 && ((f.word >> 4) & 0xF) == 3 && ((f.word >> 8) & 0xF) == 0 && f.regs[(f.word >> 40) & 0xFF] == 0);
  }
  // The counter's SYNC_ADD64 added 1 to the OOM context.
  const auto adds = st.find(51);
  CHECK(adds.size() == 1 && adds[0]->reg64((adds[0]->word >> 32) & 0xFF) == 1 && adds[0]->reg64((adds[0]->word >> 40) & 0xFF) == kOomVa);
  // Every register the main stream may use is back, the reserved pair aside; the kernel's top registers were never touched.
  for (uint32_t i = 0; i < kRegCount; ++i) {
    if (i == 88 || i == 89) continue;
    CHECK(st.regs[i] == 0xA000'0000u + i);
  }
  CHECK(st.reg64(88) == kOomVa);
  // Nothing waits on the main stream's entries (1, 2): its tiling is the work stalled on the OOM.
  for (const fake_mali_csf::Event& e : st.events)
    if (e.opcode == 3 || e.opcode == 11 || e.opcode == 36 || e.opcode == 51) CHECK(((e.word >> 16) & 0x6) == 0);
  // The selection: the handler's (4, 5) first, the main stream's (1, 2) last.
  if (arch == 10) {
    const auto selects = st.find(23);
    CHECK(selects.size() == 2);
    if (selects.size() == 2) {
      CHECK((selects[0]->word & 0xFF) == (4u | 5u << 4) && (selects[1]->word & 0xFF) == (1u | 2u << 4));
      CHECK(&st.events.back() == selects[1]);
    }
  } else {
    const auto selects = st.find(28);
    CHECK(selects.size() == 4);
    if (selects.size() == 4) {
      auto state = [](const fake_mali_csf::Event* e) { return static_cast<uint32_t>((e->word >> 32) & 0xFF); };
      auto value = [](const fake_mali_csf::Event* e) { return static_cast<uint32_t>(e->word); };
      CHECK(state(selects[0]) == 0 && value(selects[0]) == 4 && state(selects[1]) == 1 && value(selects[1]) == 5);
      CHECK(state(selects[2]) == 0 && value(selects[2]) == 1 && state(selects[3]) == 1 && value(selects[3]) == 2);
      CHECK(&st.events.back() == selects[3]);
    }
  }
}

void test_handler(uint32_t arch) {
  Scene scene(arch);
  CsEncoding e;
  CHECK(e.resolve(arch));
  std::vector<uint64_t> words(512);
  CsBuilder b(e, ArrayView<uint64_t>(words.data(), words.size()), kRegCount);
  const IncrementalRender r = render_of(scene);
  CHECK(encode_oom_handler(arch, r, b) == Status::Ok);
  const uint32_t needed = b.count();
  CHECK(b.finish());
  run_handler(arch, scene, b.words(), scene.first, 1);    // the first incremental render
  run_handler(arch, scene, b.words(), scene.middle, 2);   // the ones after it
  run_handler(arch, scene, b.words(), scene.middle, 3);

  // Every buffer size below the needed one: Full, never a partial success.
  for (uint32_t n = 0; n < needed; ++n) {
    std::vector<uint64_t> w(n + 1);
    CsBuilder small(e, ArrayView<uint64_t>(w.data(), n), kRegCount);
    CHECK(encode_oom_handler(arch, r, small) == Status::Unsupported && small.error() == CsError::Full);
  }

  // Refused descriptions: nothing is written.
  auto refused = [&](auto change) {
    IncrementalRender bad = r;
    change(bad);
    std::vector<uint64_t> w(512);
    CsBuilder c(e, ArrayView<uint64_t>(w.data(), w.size()), kRegCount);
    return encode_oom_handler(arch, bad, c) == Status::InvalidArgument && c.count() == 0;
  };
  CHECK(refused([](IncrementalRender& x) { x.oom_context_va = 0; }));
  CHECK(refused([](IncrementalRender& x) { x.oom_context_va = kOomVa + 32; }));
  CHECK(refused([](IncrementalRender& x) { x.tiler_context_va = 0; }));
  CHECK(refused([](IncrementalRender& x) { x.first = FramebufferEncoded{}; }));
  CHECK(refused([](IncrementalRender& x) { x.middle = FramebufferEncoded{}; }));
  CHECK(refused([](IncrementalRender& x) { x.address_reg = 87; }));
  CHECK(refused([](IncrementalRender& x) { x.counter_reg = 81; }));
  CHECK(refused([](IncrementalRender& x) { x.address_reg = 66; }));           // inside the range registers
  CHECK(refused([](IncrementalRender& x) { x.counter_reg = 70; }));           // the scratch pair
  CHECK(refused([](IncrementalRender& x) { x.counter_reg = 88; }));           // the reserved pair
  CHECK(refused([&](IncrementalRender& x) { x.address_reg = arch < 14 ? 40 : 20; }));   // a fragment staging register
  CHECK(refused([&](IncrementalRender& x) { x.counter_reg = arch < 14 ? 42 : 0; }));
  CHECK(refused([](IncrementalRender& x) { x.other_slot = x.endpoint_slot; }));
  CHECK(refused([](IncrementalRender& x) { x.finish_slot = x.other_slot; }));
  CHECK(refused([](IncrementalRender& x) { x.endpoint_slot = 1; }));          // a main stream entry
  CHECK(refused([](IncrementalRender& x) { x.finish_slot = 2; }));
  CHECK(refused([&](IncrementalRender& x) { x.finish_slot = e.scoreboards(); }));
  CHECK(refused([&](IncrementalRender& x) { x.main_other_slot = e.scoreboards(); }));
  {
    std::vector<uint64_t> w(512);
    CsEncoding other;
    CHECK(other.resolve(arch == 10 ? 11 : 10));
    CsBuilder c(other, ArrayView<uint64_t>(w.data(), w.size()), kRegCount);
    CHECK(encode_oom_handler(arch, r, c) == Status::InvalidArgument);
  }
  // A fragment job encode_fragment_job refuses (range registers among the v14 staging registers, or the v10..v13 FBD pointer).
  CHECK([&] {
    IncrementalRender bad = r;
    bad.range_reg = arch < 14 ? 40 : 48;
    std::vector<uint64_t> w(512);
    CsBuilder c(e, ArrayView<uint64_t>(w.data(), w.size()), kRegCount);
    return encode_oom_handler(arch, bad, c) == Status::InvalidArgument && c.count() == 0;
  }());
  // More registers than the save area holds.
  {
    std::vector<uint64_t> w(512);
    CsBuilder c(e, ArrayView<uint64_t>(w.data(), w.size()), kOomMaxRegisters + 8);
    CHECK(encode_oom_handler(arch, r, c) == Status::InvalidArgument && c.count() == 0);
  }
}

void test_final(uint32_t arch) {
  Scene scene(arch);
  CsEncoding e;
  CHECK(e.resolve(arch));
  std::vector<uint64_t> words(256);
  CsBuilder b(e, ArrayView<uint64_t>(words.data(), words.size()), kRegCount);
  FragmentJob job;
  job.tiler_context_va = kTilerVa;
  job.range_reg = 64;
  job.scratch_reg = 70;
  job.endpoint_slot = 1;
  job.other_slot = 2;
  job.finish_wait_mask = 0x6;
  job.finish_signal = 3;
  CHECK(encode_final_fragment(arch, scene.normal, scene.last, kOomVa, job, 80, 84, b) == Status::Ok);
  const uint32_t needed = b.count();
  CHECK(b.finish());
  for (uint64_t before : {uint64_t{2}, uint64_t{0}, uint64_t{1}}) {
    Scene::put64(scene.oom, kOomVa, before);
    fake_mali_csf::Stream st;
    seed(st);
    CHECK(st.execute(b.words(), {&scene.arena, &scene.tiler, &scene.oom}));
    CHECK(!st.bad_load);
    uint32_t runs = 0;
    CHECK(fragment_fbd(arch, st, &runs) == fbd_of(arch, before != 0 ? scene.last : scene.normal) && runs == 1);
    CHECK(st.find(11).size() == 1 && scene.counter() == 0);
  }
  auto refused = [&](const FramebufferEncoded& n, const FramebufferEncoded& l, uint64_t va, uint32_t counter, uint32_t address) {
    std::vector<uint64_t> w(256);
    CsBuilder c(e, ArrayView<uint64_t>(w.data(), w.size()), kRegCount);
    return encode_final_fragment(arch, n, l, va, job, counter, address, c) == Status::InvalidArgument && c.count() == 0;
  };
  CHECK(refused(FramebufferEncoded{}, scene.last, kOomVa, 80, 84));
  CHECK(refused(scene.normal, FramebufferEncoded{}, kOomVa, 80, 84));
  CHECK(refused(scene.normal, scene.last, 0, 80, 84));
  CHECK(refused(scene.normal, scene.last, kOomVa + 8, 80, 84));
  CHECK(refused(scene.normal, scene.last, kOomVa, 81, 84));
  CHECK(refused(scene.normal, scene.last, kOomVa, 80, 80));
  CHECK(refused(scene.normal, scene.last, kOomVa, 64, 84));
  CHECK(refused(scene.normal, scene.last, kOomVa, 80, 70));
  CHECK(refused(scene.normal, scene.last, kOomVa, 80, arch < 14 ? 40 : 10));
  CHECK(refused(scene.normal, scene.last, kOomVa, 80, 66));   // the range registers
  for (uint32_t n = 0; n < needed; ++n) {
    std::vector<uint64_t> w(n + 1);
    CsBuilder small(e, ArrayView<uint64_t>(w.data(), n), kRegCount);
    CHECK(encode_final_fragment(arch, scene.normal, scene.last, kOomVa, job, 80, 84, small) == Status::Unsupported && small.error() == CsError::Full);
  }
}

void test_install(uint32_t arch) {
  CsEncoding e;
  CHECK(e.resolve(arch));
  std::vector<uint64_t> words(16);
  CsBuilder b(e, ArrayView<uint64_t>(words.data(), words.size()), kRegCount);
  constexpr uint64_t kHandlerVa = 0x0000'0040'0020'0000ull;
  CHECK(encode_install_oom_handler(b, kHandlerVa, 512, 84, 82) == Status::Ok);
  fake_mali_csf::Stream st;
  st.run(b.words(), {});
  const auto sets = st.find(25);
  CHECK(sets.size() == 1);
  if (sets.size() == 1) {
    const fake_mali_csf::Event& s = *sets[0];
    // Exception type Tiler OOM (2) [7:0], length register [39:32], address pair [47:40].
    CHECK((s.word & 0xFF) == 2 && ((s.word >> 32) & 0xFF) == 82 && ((s.word >> 40) & 0xFF) == 84 && (s.word & 0xFFFF'FF00u) == 0);
    CHECK(s.reg64(84) == kHandlerVa && s.regs[82] == 512);
  }
  auto refused = [&](uint64_t va, uint32_t bytes, uint32_t address, uint32_t length) {
    std::vector<uint64_t> w(16);
    CsBuilder c(e, ArrayView<uint64_t>(w.data(), w.size()), kRegCount);
    return encode_install_oom_handler(c, va, bytes, address, length) == Status::InvalidArgument && c.count() == 0;
  };
  CHECK(refused(0, 512, 84, 82));
  CHECK(refused(kHandlerVa + 4, 512, 84, 82));
  CHECK(refused(kHandlerVa, 0, 84, 82));
  CHECK(refused(kHandlerVa, 500, 84, 82));
  CHECK(refused(kHandlerVa, 512, 85, 82));
  CHECK(refused(kHandlerVa, 512, 84, 85));
  CHECK(refused(kHandlerVa, 512, 84, 84));
  // The kernel's top registers (92..95) are refused by the builder.
  std::vector<uint64_t> w(16);
  CsBuilder c(e, ArrayView<uint64_t>(w.data(), w.size()), kRegCount);
  CHECK(encode_install_oom_handler(c, kHandlerVa, 512, 92, 82) == Status::Unsupported && c.error() == CsError::BadRegister);
}

void test_branch_limits() {
  CsEncoding e;
  CHECK(e.resolve(12));
  std::vector<uint64_t> words(40000);
  {
    CsBuilder b(e, ArrayView<uint64_t>(words.data(), words.size()), kRegCount);
    const uint32_t at = b.branch_forward(CsCondition::Equal, 3);
    CHECK(at == 0);
    for (uint32_t i = 0; i < 32767; ++i) b.nop();
    b.bind_branch(at);
    CHECK(b.ok() && (words[0] & 0xFFFF) == 32767 && ((words[0] >> 28) & 0xF) == 2 && ((words[0] >> 40) & 0xFF) == 3 && (words[0] >> 56) == 22);
  }
  {
    CsBuilder b(e, ArrayView<uint64_t>(words.data(), words.size()), kRegCount);
    const uint32_t at = b.branch_forward(CsCondition::Always, 3);
    for (uint32_t i = 0; i < 32768; ++i) b.nop();
    b.bind_branch(at);
    CHECK(b.error() == CsError::BadField);
  }
  {
    CsBuilder b(e, ArrayView<uint64_t>(words.data(), words.size()), kRegCount);
    CHECK(b.branch_forward(CsCondition::Equal, 92) == CsBuilder::kNoBranch && b.error() == CsError::BadRegister);
  }
  {
    CsBuilder b(e, ArrayView<uint64_t>(words.data(), words.size()), kRegCount);
    b.bind_branch(5);
    CHECK(b.error() == CsError::BadField);
  }
  {
    CsBuilder b(e, ArrayView<uint64_t>(words.data(), 0), kRegCount);
    CHECK(b.branch_forward(CsCondition::Equal, 3) == CsBuilder::kNoBranch && b.error() == CsError::Full);
  }
  std::vector<uint8_t> small(kOomContextBytes - 1);
  CHECK(init_oom_context(ByteView(small.data(), small.size())) == Status::InvalidArgument);
  std::vector<uint8_t> full(kOomContextBytes + 8, 0xEE);
  CHECK(init_oom_context(ByteView(full.data(), full.size())) == Status::Ok);
  bool zero = true;
  for (uint32_t i = 0; i < kOomContextBytes; ++i) zero = zero && full[i] == 0;
  CHECK(zero && full[kOomContextBytes] == 0xEE);
}

}  // namespace

int main() {
  for (uint32_t arch = 10; arch <= 14; ++arch) {
    test_handler(arch);
    test_final(arch);
    test_install(arch);
  }
  test_branch_limits();
  if (g_failed != 0) {
    printf("MaliCsfIncrementalTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfIncrementalTest: all checks passed\n");
  return 0;
}
