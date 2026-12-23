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

// Logical ring contexts (MemoryAndSubmission.md 10.3.5, 10.4): image sizes per generation and flavour, the register state built from the
// generated layouts (headers, offsets, values), the Xe2 indirect ring state page, tails and force restore, the golden image, restore-time
// batches with the gen 12 timestamp restore, and the i915 and xe request framing. Expected values come from the document.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "DmaArena.hpp"

using namespace hardware::intel_mem;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kLri = 0x11000000;

uint32_t pages(Platform p, EngineClass c, DriverFlavour f) {
  ContextImageLayout l;
  return context_image_layout(make_device(p), c, f, &l) == MemStatus::Ok ? l.image_pages : 0;
}

void test_layouts() {
  using E = EngineClass;
  using F = DriverFlavour;
  // 10.4.1.
  CHECK(pages(Platform::Broadwell, E::Render, F::I915) == 20 && pages(Platform::Broadwell, E::Copy, F::I915) == 2);
  CHECK(pages(Platform::Skylake, E::Render, F::I915) == 22 && pages(Platform::Skylake, E::Video, F::I915) == 2);
  CHECK(pages(Platform::IceLake, E::Render, F::I915) == 14 && pages(Platform::TigerLake, E::Compute, F::I915) == 14);
  CHECK(pages(Platform::Dg2, E::Copy, F::I915) == 2);
  CHECK(pages(Platform::TigerLake, E::Render, F::Xe) == 14 && pages(Platform::Dg2, E::Compute, F::Xe) == 14 && pages(Platform::Dg2, E::Copy, F::Xe) == 2);
  CHECK(pages(Platform::LunarLake, E::Render, F::Xe) == 4 && pages(Platform::LunarLake, E::Compute, F::Xe) == 3 && pages(Platform::LunarLake, E::Copy, F::Xe) == 2);
  CHECK(pages(Platform::Haswell, E::Render, F::I915) == 0 && pages(Platform::Skylake, E::Render, F::Xe) == 0);
  CHECK(pages(Platform::LunarLake, E::Render, F::I915) == 0);   // i915 has no Xe2 support
  ContextImageLayout l;
  CHECK(context_image_layout(make_device(Platform::Skylake), E::Render, F::I915, &l) == MemStatus::Ok);
  CHECK(l.total_bytes == 22 * 4096 && l.per_context_batch == 0 && l.indirect_ring_state == 0);
  CHECK(context_image_layout(make_device(Platform::TigerLake), E::Copy, F::I915, &l) == MemStatus::Ok);
  CHECK(l.per_context_batch == 2 * 4096 && l.indirect_context_batch == 3 * 4096 && l.total_bytes == 4 * 4096);
  CHECK(context_image_layout(make_device(Platform::LunarLake), E::Render, F::Xe, &l) == MemStatus::Ok);
  CHECK(l.indirect_ring_state == 4 * 4096 && l.per_context_batch == 5 * 4096 && l.indirect_context_batch == 6 * 4096 && l.total_bytes == 7 * 4096);
  // Tables.
  CHECK(context_register_table(make_device(Platform::Broadwell), E::Video, F::I915) == &layout::kI915Gen8XcsOffsets);
  CHECK(context_register_table(make_device(Platform::IceLake), E::Copy, F::I915) == &layout::kI915Gen9XcsOffsets);
  CHECK(context_register_table(make_device(Platform::TigerLake), E::Compute, F::I915) == &layout::kI915Gen12RcsOffsets);
  CHECK(context_register_table(make_device(Platform::MeteorLake), E::Render, F::I915) == &layout::kI915MtlRcsOffsets);
  CHECK(context_register_table(make_device(Platform::Dg2), E::Copy, F::Xe) == &layout::kXeGen12XcsOffsets);
  CHECK(context_register_table(make_device(Platform::Dg2), E::Compute, F::Xe) == &layout::kXeDg2XcsOffsets);
  CHECK(context_register_table(make_device(Platform::LunarLake), E::Copy, F::Xe) == &layout::kXeXe2BcsOffsets);
  // Slots.
  CHECK(context_value_slot(layout::kI915Gen9RcsOffsets, 0x244) == 3 && context_value_slot(layout::kI915Gen9RcsOffsets, 0x270) == 0x33);
  CHECK(context_value_slot(layout::kI915Gen9RcsOffsets, 0x3a8) == 0x23 && context_value_slot(layout::kI915Gen9RcsOffsets, 0x12345) == -1);
  CHECK(context_value_slot(layout::kXeXe2IndirectRingStateOffsets, 0x588) == 0x19);   // the first of the duplicate rows
  CHECK(context_mi_mode_slot(make_device(Platform::Broadwell), E::Render) == 0x59 && context_mi_mode_slot(make_device(Platform::Broadwell), E::Copy) == -1);
  CHECK(context_mi_mode_slot(make_device(Platform::TigerLake), E::Copy) == 0x61 && context_mi_mode_slot(make_device(Platform::Dg2), E::Copy) == 0x71);
  CHECK(context_indirect_offset_default(make_device(Platform::Broadwell)) == 0x17 && context_indirect_offset_default(make_device(Platform::KabyLake)) == 0x26);
  CHECK(context_indirect_offset_default(make_device(Platform::IceLake)) == 0x1a && context_indirect_offset_default(make_device(Platform::Dg2)) == 0x0d);
}

ContextSetup setup(EngineClass c, DriverFlavour f = DriverFlavour::I915) {
  ContextSetup s;
  s.engine_class = c;
  s.flavour = f;
  s.image_ggtt = 0x100000;
  s.ring_ggtt = 0x200000;
  s.ring_size = 16 * 1024;
  s.root = 0xABCDE000ull | (uint64_t{0x12} << 32);
  return s;
}

void test_skylake_image() {
  const IntelMemDevice skl = make_device(Platform::Skylake);
  std::vector<uint32_t> image(22 * 1024, 0xDEADBEEF);
  IntelMemLogicalContext ctx(skl);
  ContextSetup s = setup(EngineClass::Render);
  s.per_context_batch = 0x180000;
  s.indirect_context_batch = 0x181000;
  s.indirect_context_bytes = 128;
  s.power_clock_state = 0x80000000;
  CHECK(ctx.create(s, ArrayView<uint32_t>(image.data(), image.size())) == MemStatus::Ok);
  const uint32_t* st = image.data() + 1024;
  CHECK(image[0] == 0 && image[1023] == 0);                      // the status page is cleared
  CHECK(st[0] == 0);                                              // MI_NOOP
  CHECK(st[1] == (kLri | 27 | (1u << 12)));                      // 14 registers, posted, no bit 19 before gen 11
  // CONTEXT_CONTROL: inhibit sync switch and restore inhibit set; gen 8 to 10 also clear save inhibit and the resource streamer.
  CHECK(st[2] == 0x2244 && st[3] == ((0xFu << 16) | 0x9));
  CHECK(st[4] == 0x2034 && st[5] == 0 && st[6] == 0x2030 && st[7] == 0);
  CHECK(st[8] == 0x2038 && st[9] == 0x200000 && st[10] == 0x203c && st[11] == ((16 * 1024 - 4096) | 1));
  CHECK(st[0x18] == 0x21c0 && st[0x19] == (0x180000 | 4 | 1));
  CHECK(st[0x1a] == 0x21c4 && st[0x1b] == (0x181000 | 2));
  CHECK(st[0x1c] == 0x21c8 && st[0x1d] == (0x26u << 6));
  CHECK(st[0x21] == (kLri | 17 | (1u << 12)));
  CHECK(st[0x32] == 0x2270 && st[0x33] == 0xABCDE000 && st[0x30] == 0x2274 && st[0x31] == 0x12);
  CHECK(st[0x41] == (kLri | 1) && st[0x42] == 0x20c8 && st[0x43] == 0x80000000);
  CHECK(st[layout::kI915Gen9RcsOffsets.end_dword] == 0x05000000);
  CHECK(image[22 * 1024 - 1] == 0);                               // the whole image cleared
  // Tails: the first submission is not a forced restore; a tail that does not move forward is.
  bool force = true;
  CHECK(ctx.set_tail(0x40, &force) == MemStatus::Ok && !force && st[7] == 0x40);
  CHECK(ctx.set_tail(0x80, &force) == MemStatus::Ok && !force);
  CHECK(ctx.set_tail(0x80, &force) == MemStatus::Ok && force);
  CHECK(ctx.set_tail(0x10, &force) == MemStatus::Ok && force);    // wrapped
  CHECK(ctx.set_tail(0x44, &force) == MemStatus::BadArgument && ctx.set_tail(16 * 1024, &force) == MemStatus::BadArgument);
  // The hardware saved HEAD; a reset puts HEAD = TAIL there and forces the next restore.
  image[1024 + 5] = 0x00200100;
  CHECK(ctx.saved_head() == 0x100);
  CHECK(ctx.reset_ring(0x100) == MemStatus::Ok && st[5] == 0x100 && st[7] == 0x100);
  CHECK(ctx.set_tail(0x200, &force) == MemStatus::Ok && force);
  CHECK(ctx.set_tail(0x240, &force) == MemStatus::Ok && !force);
  image[1024 + 0x23] = 12345;
  CHECK(ctx.saved_timestamp() == 12345);
  CHECK(ctx.state_ggtt(0x23) == 0x100000 + 4096 + 0x23 * 4);
  // The descriptor carries the image address and the force-restore decision.
  uint64_t d = 0;
  DescriptorFields f;
  f.software_id = 5;
  CHECK(ctx.descriptor(f, true, &d) == MemStatus::Ok && d == ((uint64_t{5} << 32) | 0x100000 | (1u << 8) | (3u << 3) | 4 | 1));
}

void test_failures() {
  const IntelMemDevice skl = make_device(Platform::Skylake);
  std::vector<uint32_t> image(22 * 1024, 0);
  ArrayView<uint32_t> view(image.data(), image.size());
  IntelMemLogicalContext ctx(skl);
  bool force = false;
  CHECK(ctx.set_tail(0, &force) == MemStatus::NotReady);
  ContextSetup s = setup(EngineClass::Render);
  CHECK(ctx.create(s, view.first(21 * 1024)) == MemStatus::BadArgument);   // too short
  ContextSetup b = s;
  b.image_ggtt = 0x100800;
  CHECK(ctx.create(b, view) == MemStatus::BadArgument);
  b = s;
  b.image_ggtt = 0xFFFF0000;   // runs past 4 GiB
  CHECK(ctx.create(b, view) == MemStatus::BadArgument);
  b = s;
  b.ring_size = 6000;
  CHECK(ctx.create(b, view) == MemStatus::BadArgument);
  b = s;
  b.levels = 2;
  CHECK(ctx.create(b, view) == MemStatus::BadArgument);
  b = s;
  b.indirect_context_batch = 0x181000;
  b.indirect_context_bytes = 64 * 64;   // more than 63 cache lines
  CHECK(ctx.create(b, view) == MemStatus::BadArgument);
  b.indirect_context_bytes = 100;
  CHECK(ctx.create(b, view) == MemStatus::BadArgument);
  b = s;
  b.run_alone = true;   // 12.70 and later
  CHECK(ctx.create(b, view) == MemStatus::BadArgument);
  b = s;
  b.asid = 3;           // Xe2
  CHECK(ctx.create(b, view) == MemStatus::Unsupported);
  b = s;
  b.engine_class = EngineClass::Copy;
  b.power_clock_state = 1;   // the copy engine's image has no R_PWR_CLK_STATE
  std::vector<uint32_t> small(2 * 1024);
  CHECK(ctx.create(b, ArrayView<uint32_t>(small.data(), small.size())) == MemStatus::Unsupported);
  IntelMemLogicalContext old(make_device(Platform::Haswell));
  CHECK(old.create(s, view) == MemStatus::Unsupported);
  // Three-level tables: the four directories.
  ContextSetup three = s;
  three.levels = 3;
  three.pdp[0] = 0x1000;
  three.pdp[1] = 0x2000;
  three.pdp[2] = 0x3000;
  three.pdp[3] = 0x4000 | (uint64_t{1} << 32);
  CHECK(ctx.create(three, view) == MemStatus::Ok);
  const uint32_t* st = image.data() + 1024;
  CHECK(st[0x33] == 0x1000 && st[0x2f] == 0x2000 && st[0x2b] == 0x3000 && st[0x27] == 0x4000 && st[0x25] == 1);
  uint64_t d = 0;
  CHECK(ctx.descriptor(DescriptorFields{}, false, &d) == MemStatus::Ok && ((d >> 3) & 3) == 1);
  three.pdp[2] = 0x3800;
  CHECK(ctx.create(three, view) == MemStatus::BadArgument);
}

void test_gen12_and_golden() {
  const IntelMemDevice tgl = make_device(Platform::TigerLake);
  ContextImageLayout l;
  CHECK(context_image_layout(tgl, EngineClass::Render, DriverFlavour::I915, &l) == MemStatus::Ok);
  std::vector<uint32_t> image(l.total_bytes / 4, 0xDEADBEEF);
  ArrayView<uint32_t> view(image.data(), image.size());
  IntelMemLogicalContext ctx(tgl);
  ContextSetup s = setup(EngineClass::Render);
  CHECK(ctx.create(s, view) == MemStatus::Ok);
  const uint32_t* st = image.data() + 1024;
  CHECK(st[1] == (kLri | 25 | (1u << 12) | (1u << 19)));   // 13 registers, posted, engine-relative (gen 11+)
  CHECK(st[3] == ((0x9u << 16) | 0x9));                     // gen 11+: no save-inhibit/resource-streamer clears
  CHECK(st[layout::kI915Gen12RcsOffsets.end_dword] == 0x05000001);
  // The state-setup request ran and the engine saved its image: some of what follows is the hardware's.
  image[1024 + 0x60] = 0x209c;      // RING_MI_MODE in the saved image, one dword before the gen 12 slot
  image[1024 + 0x61] = 0x00000100;  // saved with STOP_RING
  image[1024 + 0x200] = 0x5A5A5A5A;
  drivertest::DmaArena allocator(1u << 20);
  IntelMemGoldenContext golden(allocator);
  CHECK(!golden.valid());
  CHECK(golden.capture(ctx) == MemStatus::Ok && golden.valid() && golden.bytes().size() == 13 * 4096);
  // A new context from it: the hardware state is kept, the ring and table slots are this context's, restore inhibit is clear.
  std::vector<uint32_t> image2(l.total_bytes / 4, 0xDEADBEEF);
  IntelMemLogicalContext ctx2(tgl);
  ContextSetup s2 = setup(EngineClass::Render);
  s2.image_ggtt = 0x300000;
  s2.ring_ggtt = 0x400000;
  CHECK(ctx2.create_from_golden(s2, ArrayView<uint32_t>(image2.data(), image2.size()), golden.bytes()) == MemStatus::Ok);
  const uint32_t* st2 = image2.data() + 1024;
  CHECK(image2[0] == 0 && st2[0x200] == 0x5A5A5A5A);
  CHECK(st2[3] == ((0x9u << 16) | 0x8) && st2[9] == 0x400000);
  CHECK(st2[0x61] == 0x01000000);                           // MI_MODE: restart a ring saved while stopping
  CHECK(image2[image2.size() - 1] == 0);                    // the batch pages after the image
  CHECK(ctx2.create_from_golden(s2, ArrayView<uint32_t>(image2.data(), image2.size()), golden.bytes().first(4096)) == MemStatus::BadArgument);
  IntelMemLogicalContext empty(tgl);
  CHECK(golden.capture(empty) == MemStatus::NotReady);

  // The indirect-context batch with the timestamp restore (10.4.5).
  ArrayView<uint32_t> batch_page = view.subview(l.indirect_context_batch / 4, 1024);
  IntelMemContextBatch batch(batch_page);
  CHECK(emit_timestamp_restore(tgl, ctx, EngineClass::Render, batch.writer()) == MemStatus::Ok);
  uint32_t bytes = 0;
  CHECK(batch.finish(true, &bytes) == MemStatus::Ok && bytes == 128);   // 19 dwords: two cache lines
  const uint32_t lrm = (0x29u << 23) | 2 | (1u << 22) | (1u << 19), lrr = (0x2Au << 23) | 1 | (1u << 18) | (1u << 19);
  const uint64_t img = 0x100000 + 4096;
  const uint32_t want[] = {lrm, 0x600, static_cast<uint32_t>(img + 0x23 * 4), 0, lrr, 0x600, 0x3a8, lrr, 0x600, 0x3a8,
                           lrm, 0x84, static_cast<uint32_t>(img + 0xb7 * 4), 0, lrm, 0x600, static_cast<uint32_t>(img + 0x75 * 4), 0, 0x05000000};
  bool same = true;
  for (uint32_t i = 0; i < sizeof(want) / 4; ++i) same = same && batch_page[i] == want[i];
  CHECK(same);
  for (uint32_t i = sizeof(want) / 4; i < 32; ++i) CHECK(batch_page[i] == 0);   // MI_NOOP to a multiple of 64 bytes
  CHECK(emit_timestamp_restore(make_device(Platform::IceLake), ctx, EngineClass::Render, batch.writer()) == MemStatus::Unsupported);
  // A copy engine: no CMD_BUF_CCTL.
  IntelMemContextBatch copy(batch_page);
  CHECK(emit_timestamp_restore(tgl, ctx, EngineClass::Copy, copy.writer()) == MemStatus::Ok && copy.writer().count() == 14);
  // A batch that does not fit.
  uint32_t tiny_space[2];
  IntelMemContextBatch tiny{ArrayView<uint32_t>(tiny_space)};
  CHECK(emit_timestamp_restore(tgl, ctx, EngineClass::Render, tiny.writer()) == MemStatus::NoSpace);
  std::vector<uint32_t> big(2048);
  IntelMemContextBatch large{ArrayView<uint32_t>(big.data(), big.size())};
  for (int i = 0; i < 1100; ++i) (void)large.writer().emit(0);
  CHECK(large.finish(true, &bytes) == MemStatus::BadArgument);
  IntelMemContextBatch per_ctx(batch_page);
  CHECK(per_ctx.writer().emit(0x12345678) && per_ctx.finish(false, &bytes) == MemStatus::Ok && bytes == 8);
}

void test_xe2_indirect_ring_state() {
  const IntelMemDevice lnl = make_device(Platform::LunarLake);
  ContextImageLayout l;
  CHECK(context_image_layout(lnl, EngineClass::Render, DriverFlavour::Xe, &l) == MemStatus::Ok);
  std::vector<uint32_t> image(l.total_bytes / 4, 0xDEADBEEF);
  IntelMemLogicalContext ctx(lnl);
  ContextSetup s = setup(EngineClass::Render, DriverFlavour::Xe);
  s.ring_ggtt = 0x200000;
  s.asid = 7;
  s.run_alone = true;
  CHECK(ctx.create(s, ArrayView<uint32_t>(image.data(), image.size())) == MemStatus::Ok);
  const uint32_t* st = image.data() + 1024;
  const uint32_t* ind = image.data() + l.indirect_ring_state / 4;
  CHECK(st[3] == ((0x99u << 16) | 0x99));   // inhibit sync switch, restore inhibit, indirect ring state (bit 4), run alone (bit 7)
  CHECK(st[0x26] == 0x2108 && st[0x27] == 0x100000 + l.indirect_ring_state);
  CHECK(ind[1] == (kLri | 9 | (1u << 12) | (1u << 19)));
  CHECK(ind[2] == 0x2034 && ind[3] == 0 && ind[4] == 0x2030 && ind[5] == 0 && ind[6] == 0x2038 && ind[7] == 0x200000);
  CHECK(ind[8] == 0x2048 && ind[9] == 0 && ind[0xa] == 0x203c && ind[0xb] == ((16 * 1024 - 4096) | 1));
  CHECK(ind[0x30] == 0x05000001);
  CHECK(st[context_value_slot(layout::kXeXe2RcsOffsets, 0x278)] == 7);
  bool force = true;
  CHECK(ctx.set_tail(0x100, &force) == MemStatus::Ok && ind[5] == 0x100 && !force);
  image[l.indirect_ring_state / 4 + 3] = 0xC0;
  CHECK(ctx.saved_head() == 0xC0);
  CHECK(ctx.reset_ring(0x40) == MemStatus::Ok && ind[3] == 0x40 && ind[5] == 0x40);
  // Preemption granularity: the slot is the hardware's; only an image that names CS_CHICKEN1 at 0x12e takes it.
  CHECK(ctx.set_preemption_granularity(PreemptGranularity::ThreadGroup) == MemStatus::NotReady);
  image[1024 + 0x12e] = 0x2580;
  CHECK(ctx.set_preemption_granularity(PreemptGranularity::ThreadGroup) == MemStatus::Ok && st[0x12f] == 0x00060002);
  CHECK(ctx.set_preemption_granularity(static_cast<PreemptGranularity>(3)) == MemStatus::BadArgument);
  // Without the indirect page.
  ContextSetup plain = s;
  plain.indirect_ring_state = false;
  CHECK(ctx.create(plain, ArrayView<uint32_t>(image.data(), image.size())) == MemStatus::Ok && ctx.layout().indirect_ring_state == 0);
  CHECK((st[3] & 0x10) == 0);
  // Xe2 has no three-level tables.
  plain.levels = 3;
  CHECK(ctx.create(plain, ArrayView<uint32_t>(image.data(), image.size())) == MemStatus::BadArgument);
}

std::vector<uint32_t> emit(const IntelMemDevice& d, const ContextRequest& r, MemStatus* st) {
  std::vector<uint32_t> out(128, 0xDEADBEEF);
  IntelMemCommandWriter w{ArrayView<uint32_t>(out.data(), out.size())};
  *st = emit_i915_request(d, r, w);
  out.resize(w.count());
  return out;
}

void test_i915_request() {
  const IntelMemDevice skl = make_device(Platform::Skylake), tgl = make_device(Platform::TigerLake);
  ContextRequest r;
  r.engine_class = EngineClass::Copy;
  r.batch = 0x1'0000'0000ull;
  r.sequence = 10;
  r.sequence_address = 0x100100;
  r.scratch_address = 0x1000d0;
  r.preempt_address = 0x50c8;
  MemStatus st;
  std::vector<uint32_t> a = emit(skl, r, &st);
  CHECK(st == MemStatus::Ok && a.size() == i915_request_dwords(skl, r) && (a.size() & 1) == 0);
  const std::vector<uint32_t> want = {
      (0x20u << 23) | 2 | (1u << 22), 0x100100, 0, 9, 0, 0x05u << 23,                      // 1. start breadcrumb, MI_NOOP, MI_ARB_CHECK
      (0x26u << 23) | 2 | (1u << 18) | (1u << 14), 0x1000d0 | 4, 0, 0,                       // 2. MI_FLUSH_DW invalidate TLB, post-sync
      (0x08u << 23) | 1, (0x31u << 23) | 1 | (1u << 8), 0, 1, 0x08u << 23, 0,                // 3. arbitration on, batch, off, MI_NOOP
      (0x26u << 23) | 2 | (1u << 14), 0x100100 | 4, 0, 10,                                   // 4. the sequence number
      0x02u << 23, (0x08u << 23) | 1,                                                        // 5. interrupt, arbitration on
      0x05u << 23, (0x1Cu << 23) | 2 | (1u << 22) | (1u << 15) | (4u << 12), 0, 0x50c8, 0, 0,  // 6. busy-wait while the flag is set
      0x05u << 23, 0};                                                                         // 7., padding
  CHECK(a == want);
  // Gen 12 render: PIPE_CONTROL forms, a 5-dword semaphore wait without the MI_NOOP.
  r.engine_class = EngineClass::Render;
  std::vector<uint32_t> b = emit(tgl, r, &st);
  CHECK(st == MemStatus::Ok && b.size() == i915_request_dwords(tgl, r) && (b.size() & 1) == 0);
  CHECK(b[6] == 0x7A000004 && (b[7] & (1u << 20)) && (b[7] & (1u << 18)) && b[8] == 0x1000d0);   // invalidate with CS stall, TLB, post-sync
  // A family recipe replaces the generic flushes.
  const uint32_t before[3] = {0xAAAA0001, 0xAAAA0002, 0xAAAA0003}, after[1] = {0xBBBB0001};
  r.flush_before = ArrayView<const uint32_t>(before);
  r.flush_after = ArrayView<const uint32_t>(after);
  std::vector<uint32_t> c = emit(tgl, r, &st);
  CHECK(st == MemStatus::Ok && c.size() == i915_request_dwords(tgl, r) && c[6] == 0xAAAA0001 && c[8] == 0xAAAA0003);
  // Failures.
  ContextRequest bad = r;
  bad.sequence_address = 0x100104;
  CHECK(emit(tgl, bad, &st).empty() && st == MemStatus::BadArgument);
  bad = r;
  bad.preempt_address = 0;
  CHECK(emit(tgl, bad, &st).empty() && st == MemStatus::BadArgument);
  CHECK(emit(make_device(Platform::Haswell), r, &st).empty() && st == MemStatus::Unsupported);
  std::vector<uint32_t> small(10);
  IntelMemCommandWriter w{ArrayView<uint32_t>(small.data(), small.size())};
  CHECK(emit_i915_request(tgl, r, w) == MemStatus::NoSpace && w.count() == 0);
}

void test_xe_job() {
  const IntelMemDevice tgl = make_device(Platform::TigerLake), lnl = make_device(Platform::LunarLake);
  XeJob j;
  j.engine_class = EngineClass::Copy;
  j.batch = 0x7000'0000ull;
  j.sequence = 3;
  j.status_page = 0x100000;
  std::vector<uint32_t> out(128, 0xDEADBEEF);
  IntelMemCommandWriter w{ArrayView<uint32_t>(out.data(), out.size())};
  CHECK(emit_xe_job(lnl, j, w) == MemStatus::Ok && w.count() == xe_job_dwords(lnl, j));
  const std::vector<uint32_t> want = {
      (0x24u << 23) | 2 | (1u << 22) | (1u << 19), 0x3a8, 0x100200, 0,   // 1. RING_CTX_TIMESTAMP to the slot at 512
      (0x20u << 23) | 2 | (1u << 22), 0x100008, 0, 3,                     // 3. start sequence number
      (0x31u << 23) | 1 | (1u << 8), 0x70000000, 0, 0x08u << 23,           // 4. batch, arbitration off
      (0x26u << 23) | 2 | (1u << 14), 0x100000 | 4, 0, 3,                  // 6. done sequence number
      0x02u << 23, (0x08u << 23) | 1, 0x05u << 23, 0};                     // 7., padding
  std::vector<uint32_t> got(out.begin(), out.begin() + static_cast<long>(w.count()));
  CHECK(got == want);
  // Render with a TLB flush, the aux-table flush and a user fence.
  j.engine_class = EngineClass::Render;
  j.tlb_flush = j.aux_table = j.user_fence = true;
  j.user_fence_address = 0x8000'0000ull;
  j.user_fence_value = 0x1122334455667788ull;
  IntelMemCommandWriter r{ArrayView<uint32_t>(out.data(), out.size())};
  CHECK(emit_xe_job(tgl, j, r) == MemStatus::Ok && r.count() == xe_job_dwords(tgl, j));
  CHECK(out[4] == 0x7A000004 && out[10] == ((0x05u << 23) | 0x101));   // render flush, then pre-parser off
  CHECK((out[12] & (1u << 18)) && (out[12] & (1u << 21)) && out[13] == 0xD0);   // invalidate: TLB, store-data index to the scratch slot
  j.user_fence_address = 0x8000'0004ull;
  IntelMemCommandWriter f{ArrayView<uint32_t>(out.data(), out.size())};
  CHECK(emit_xe_job(tgl, j, f) == MemStatus::BadArgument && f.count() == 0);
  CHECK(emit_xe_job(make_device(Platform::IceLake), j, f) == MemStatus::Unsupported);
  IntelMemCommandWriter p{ArrayView<uint32_t>(out.data(), out.size())};
  CHECK(emit_xe_ring_prologue(lnl, p) == MemStatus::Ok && p.count() == 1 && out[0] == ((0x08u << 23) | 1));
  // CS_CHICKEN1 by MI_LOAD_REGISTER_IMM.
  IntelMemCommandWriter g{ArrayView<uint32_t>(out.data(), out.size())};
  CHECK(emit_preemption_granularity(tgl, EngineClass::Render, 0, PreemptGranularity::Command, g) == MemStatus::Ok);
  CHECK(g.count() == 3 && out[0] == ((0x22u << 23) | 1) && out[1] == 0x2580 && out[2] == 0x00060004);
  CHECK(emit_preemption_granularity(tgl, EngineClass::Copy, 0, PreemptGranularity::Command, g) == MemStatus::Unsupported);
  CHECK(emit_preemption_granularity(make_device(Platform::Broadwell), EngineClass::Render, 0, PreemptGranularity::Command, g) == MemStatus::Unsupported);
  IntelMemLogicalContext i915ctx(tgl);
  std::vector<uint32_t> img(18 * 1024);
  CHECK(i915ctx.create(setup(EngineClass::Render), ArrayView<uint32_t>(img.data(), img.size())) == MemStatus::Ok);
  CHECK(i915ctx.set_preemption_granularity(PreemptGranularity::MidThread) == MemStatus::Unsupported);
  // Sequence numbers in the status page.
  std::vector<uint32_t> page(1024, 0);
  page[0x40] = 77;
  CHECK(read_sequence(ArrayView<uint32_t>(page.data(), page.size()), 0x40) == 77);
}

}  // namespace

int main() {
  test_layouts();
  test_skylake_image();
  test_failures();
  test_gen12_and_golden();
  test_xe2_indirect_ring_state();
  test_i915_request();
  test_xe_job();
  if (g_failed) {
    printf("IntelMemContextTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemContextTest: all passed\n");
  return 0;
}
