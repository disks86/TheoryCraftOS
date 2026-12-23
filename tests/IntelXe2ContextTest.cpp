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
// Contexts and ring contents of Xe2Xe3.md 10.2 to 10.6: the layout, the image skeleton of every class, the creation values, the
// indirect ring state page, the descriptor, the ring prologue, the sequence buffer, the workaround batch, the job forms, the
// migration job, the fake watchdog and the default-image job. Every expected dword is worked out here from the document's tables.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Jobs.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media, uint8_t graphics_rev = 0) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, graphics_rev),
                 FakeIntelXe2Device::gmd(media / 100, media % 100, 0), &id) == IdentifyStatus::Ok);
  return id;
}

using Dwords = std::vector<uint32_t>;

Dwords written(const Xe2CommandWriter& w) { return Dwords(w.written().begin(), w.written().end()); }

bool same(const Dwords& got, const Dwords& want) {
  if (got == want) return true;
  printf("  got %zu dwords, want %zu\n", got.size(), want.size());
  for (size_t i = 0; i < got.size() || i < want.size(); ++i) {
    const uint32_t g = i < got.size() ? got[i] : 0xFFFFFFFFu, x = i < want.size() ? want[i] : 0xFFFFFFFFu;
    if (g != x) printf("  [%zu] got 0x%08X want 0x%08X\n", i, g, x);
  }
  return false;
}

// Only `nonzero` positions may hold anything but zero.
bool zero_except(const Dwords& image, const std::vector<uint32_t>& nonzero) {
  for (size_t i = 0; i < image.size(); ++i) {
    bool allowed = false;
    for (uint32_t n : nonzero) allowed = allowed || n == i;
    if (!allowed && image[i] != 0) {
      printf("  dword 0x%zX = 0x%08X\n", i, image[i]);
      return false;
    }
  }
  return true;
}

constexpr uint32_t kLri15Posted = 0x1108101D, kLri9Posted = 0x11081011, kEnd = 0x05000001;

// --- 10.2

void test_layout() {
  CHECK(context_image_pages(EngineClass::Render, 2004) == 3 && context_image_pages(EngineClass::Render, 3000) == 3);
  CHECK(context_image_pages(EngineClass::Render, 3510) == 7 && context_image_pages(EngineClass::Compute, 2001) == 2);
  CHECK(context_image_pages(EngineClass::Compute, 3511) == 5 && context_image_pages(EngineClass::Copy, 3511) == 1);
  CHECK(context_image_pages(EngineClass::Video, 2000) == 1 && context_image_pages(EngineClass::VideoEnhance, 3000) == 1);
  CHECK(context_image_pages(EngineClass::Other, 3000) == 1);

  Xe2ContextLayout l;
  CHECK(context_layout(EngineClass::Render, 2004, kRingDefaultBytes, false, false, &l));
  CHECK(l.ring_bytes == 0x4000 && l.pphwsp_offset == 0x4000 && l.image_offset == 0x5000 && l.image_bytes == 0x3000);
  CHECK(!l.has_indirect_ring && !l.has_indirect_context && l.wa_batch_offset == 0x8000 && l.total_bytes == 0x9000);
  CHECK(context_layout(EngineClass::Compute, 3510, kRingDefaultBytes, true, true, &l));
  CHECK(l.image_bytes == 0x5000 && l.indirect_ring_offset == 0xA000 && l.indirect_context_offset == 0xB000);
  CHECK(l.wa_batch_offset == 0xC000 && l.total_bytes == 0xD000 && l.has_indirect_ring && l.has_indirect_context);
  CHECK(context_layout(EngineClass::Copy, 2001, kRingMinBytes, false, false, &l) && l.total_bytes == 0x1000 + 0x1000 + 0x1000 + 0x1000);
  CHECK(context_layout(EngineClass::Copy, 2001, kRingMaxBytes, false, false, &l));
  Xe2ContextLayout untouched;
  untouched.total_bytes = 77;
  CHECK(!context_layout(EngineClass::Copy, 2001, 0, false, false, &untouched) && untouched.total_bytes == 77);
  CHECK(!context_layout(EngineClass::Copy, 2001, 3 * 4096, false, false, &untouched));
  CHECK(!context_layout(EngineClass::Copy, 2001, 2048, false, false, &untouched));
  CHECK(!context_layout(EngineClass::Copy, 2001, kRingMaxBytes * 2, false, false, &untouched));

  const Xe2Identity nvlp = identity_of(0xD750, 3510, 3500);
  const Xe2Identity lnl = identity_of(0x64A0, 2004, 2000);
  CHECK(indirect_ring_state_usable(nvlp, Gt::Primary, false, 1, 0));
  CHECK(!indirect_ring_state_usable(nvlp, Gt::Primary, true, 1, 25) && indirect_ring_state_usable(nvlp, Gt::Primary, true, 1, 26));
  CHECK(indirect_ring_state_usable(nvlp, Gt::Primary, true, 2, 0) && !indirect_ring_state_usable(nvlp, Gt::Primary, true, 0, 99));
  CHECK(!indirect_ring_state_usable(nvlp, Gt::Media, false, 1, 26) && !indirect_ring_state_usable(lnl, Gt::Primary, false, 1, 26));
}

// --- 10.3 skeletons

void test_skeletons() {
  Dwords image(3 * 1024, 0xCCCCCCCCu);
  CHECK(write_image_skeleton(ArrayView<uint32_t>(image.data(), image.size()), EngineId::Rcs0, 2004, false, false));
  CHECK(image[0x00] == 0 && image[0x01] == kLri15Posted);
  const uint32_t common1[15] = {0x244, 0x034, 0x030, 0x038, 0x03C, 0x168, 0x140, 0x110, 0x1C0, 0x1C4, 0x1C8, 0x180, 0x2B4, 0x120, 0x124};
  for (uint32_t i = 0; i < 15; ++i) CHECK(image[0x02 + 2 * i] == 0x2000 + common1[i] && image[0x03 + 2 * i] == 0);
  CHECK(image[0x20] == 0 && image[0x21] == kLri9Posted);
  const uint32_t common2[9] = {0x3A8, 0x3AC, 0x108, 0x284, 0x280, 0x27C, 0x278, 0x274, 0x270};
  for (uint32_t i = 0; i < 9; ++i) CHECK(image[0x22 + 2 * i] == 0x2000 + common2[i]);
  CHECK(image[0x36] == 0x11081003 && image[0x37] == 0x25A8 && image[0x39] == 0x25AC);
  CHECK(image[0x41] == 0x11080001 && image[0x42] == 0x20C8 && image[0x44] == kEnd);   // R_PWR_CLK_STATE is not posted
  std::vector<uint32_t> nonzero = {0x01, 0x21, 0x36, 0x37, 0x39, 0x41, 0x42, 0x44};
  for (uint32_t i = 0; i < 15; ++i) nonzero.push_back(0x02 + 2 * i);
  for (uint32_t i = 0; i < 9; ++i) nonzero.push_back(0x22 + 2 * i);
  CHECK(zero_except(image, nonzero));   // every other dword of the three pages is MI_NOOP
  // Too small for its class.
  Dwords small(3 * 1024 - 1);
  CHECK(!write_image_skeleton(ArrayView<uint32_t>(small.data(), small.size()), EngineId::Rcs0, 2004, false, false));
  CHECK(!write_image_skeleton(ArrayView<uint32_t>(image.data(), image.size()), EngineId::Rcs0, 3510, false, false));   // 7 pages
  CHECK(!write_image_skeleton(ArrayView<uint32_t>(image.data(), image.size()), EngineId::Count, 2004, false, false));

  // Copy: thirteen no-ops, BCS_SWCTRL and BLIT_CCTL at 0x41, the end at 0x46.
  Dwords copy(1024, 0xCCCCCCCCu);
  CHECK(write_image_skeleton(ArrayView<uint32_t>(copy.data(), copy.size()), EngineId::Bcs0, 2001, false, false));
  CHECK(copy[0x02] == 0x22244 && copy[0x32] == 0x22270);
  CHECK(copy[0x41] == 0x11081003 && copy[0x42] == 0x22200 && copy[0x44] == 0x22204 && copy[0x46] == kEnd);
  for (uint32_t i = 0x34; i < 0x41; ++i) CHECK(copy[i] == 0);
  // Every other class: the common part, then the end at 0x34.
  Dwords video(1024, 0xCCCCCCCCu);
  CHECK(write_image_skeleton(ArrayView<uint32_t>(video.data(), video.size()), EngineId::Vcs0, 2001, false, false));
  CHECK(video[0x02] == 0x1C0244 && video[0x34] == kEnd && video[0x35] == 0);
  Dwords compute(2 * 1024);
  CHECK(write_image_skeleton(ArrayView<uint32_t>(compute.data(), compute.size()), EngineId::Ccs1, 2001, false, false));
  CHECK(compute[0x02] == 0x1C244 && compute[0x34] == kEnd);

  // The interrupt loads of 10.3 with MSI-X: RING_IMR from the enable page, three report registers.
  CHECK(write_image_skeleton(ArrayView<uint32_t>(video.data(), video.size()), EngineId::Vcs0, 2001, true, true));
  CHECK(video[0x50] == 0x14C80002 && video[0x51] == 0xA8 && video[0x55] == 0x11081005);
  CHECK(video[0x56] == 0xAC && video[0x58] == 0xA4 && video[0x5A] == 0x1B8 && video[0x34] == kEnd);
  CHECK(write_image_skeleton(ArrayView<uint32_t>(video.data(), video.size()), EngineId::Vcs0, 2001, true, false));
  CHECK(video[0x55] == 0x11081003 && video[0x5A] == 0);

  // 10.5: the indirect ring state page.
  Dwords page(1024, 0xCCCCCCCCu);
  CHECK(write_indirect_ring_skeleton(ArrayView<uint32_t>(page.data(), page.size()), EngineId::Ccs0));
  CHECK(page[0] == 0 && page[1] == 0x11081009);
  CHECK(page[0x02] == 0x1A034 && page[0x04] == 0x1A030 && page[0x06] == 0x1A038 && page[0x08] == 0x1A048 && page[0x0A] == 0x1A03C);
  for (uint32_t i = 0x0C; i < 0x11; ++i) CHECK(page[i] == 0);
  CHECK(page[0x11] == 0x11081011 && page[0x12] == 0x1A168 && page[0x14] == 0x1A140 && page[0x16] == 0x1A110);
  for (uint32_t i = 0; i < 6; ++i) CHECK(page[0x18 + 2 * i] == 0x1A588);
  for (uint32_t i = 0x24; i < 0x30; ++i) CHECK(page[i] == 0);
  CHECK(page[0x30] == kEnd && page[0x31] == 0 && page[1023] == 0);
  Dwords short_page(1023);
  CHECK(!write_indirect_ring_skeleton(ArrayView<uint32_t>(short_page.data(), short_page.size()), EngineId::Ccs0));
}

// --- 10.3 creation values

void test_context_values() {
  const Xe2Identity lnl = identity_of(0x64A0, 2004, 2000);
  Dwords image(3 * 1024);
  ArrayView<uint32_t> view(image.data(), image.size());
  CHECK(write_image_skeleton(view, EngineId::Rcs0, 2004, false, false));
  Xe2ContextSetup s;
  s.ggtt_address = 0x100000;
  CHECK(context_layout(EngineClass::Render, 2004, kRingDefaultBytes, false, false, &s.layout));
  s.has_vm = true;
  s.root_table_entry = 0x0000001234567003ull;
  s.asid_valid = true;
  s.asid = 0x55;
  s.thread_group_preemption = true;
  CHECK(write_context_values(view, ArrayView<uint32_t>(), EngineId::Rcs0, 2004, lnl, s, false));
  CHECK(image[0x03] == 0x00090009);                  // inhibit synchronous switches, restore inhibit
  CHECK(image[0x09] == 0x100000 && image[0x05] == 0 && image[0x07] == 0 && image[0x0B] == 0x3001);
  CHECK(image[0x13] == 0x108001);                    // the workaround batch, valid
  CHECK(image[0x23] == 0 && image[0x25] == 0 && image[0x2F] == 0x55);
  CHECK(image[0x31] == 0x12 && image[0x33] == 0x34567003);
  CHECK(image[0x12F] == 0x00060002);                 // thread-group preemption, masked
  CHECK(image[0x15] == 0 && image[0x17] == 0 && image[0x27] == 0);   // no indirect context; INDIRECT_CTX_OFFSET not written
  CHECK(image[0x2B] == 0 && image[0xD1] == 0);

  // From the golden image: restore inhibit cleared; run alone and PXP; the CS_CHICKEN1 slot keeps its other bits.
  image[0x12F] = 0x00000007;
  image[0xD1] = 0xAAAA;
  s.run_alone = true;
  s.protected_content = true;
  s.ring_tail = 0x40;
  s.access_counters = true;
  s.access_counter_threshold = 0x1F;
  CHECK(write_context_values(view, ArrayView<uint32_t>(), EngineId::Rcs0, 2004, lnl, s, true));
  CHECK(image[0x03] == ((0x489u << 16) | 0x488u));
  CHECK(image[0x05] == 0x40 && image[0x07] == 0x40 && image[0x12F] == 0x00060003 && image[0x2B] == 0x1F);
  CHECK(image[0xD1] == 0xAAAA);                      // render has no multi-queue
  s.run_alone = s.protected_content = s.access_counters = false;
  s.ring_tail = 0;
  // Fresh with run alone: masked enable of both.
  s.run_alone = true;
  CHECK(write_context_values(view, ArrayView<uint32_t>(), EngineId::Rcs0, 2004, lnl, s, false) && image[0x03] == 0x00890089);
  s.run_alone = false;

  // Memory interrupts with MSI-X: the enable page, both report pointers and CS_INT_VEC = vector << 16 | vector.
  Dwords video(1024);
  ArrayView<uint32_t> vview(video.data(), video.size());
  CHECK(write_image_skeleton(vview, EngineId::Vcs0, 2004, true, true));
  Xe2ContextSetup v;
  v.ggtt_address = 0x200000;
  CHECK(context_layout(EngineClass::Video, 2004, kRingDefaultBytes, false, true, &v.layout));
  v.memory_interrupts = true;
  v.interrupt_enable_ggtt = 0x3000;
  v.interrupt_status_ggtt = 0x3400;
  v.interrupt_source_ggtt = 0x3500;
  v.msix = true;
  v.msix_vector = 5;
  v.indirect_context_dwords = 32;
  CHECK(write_context_values(vview, ArrayView<uint32_t>(), EngineId::Vcs0, 2004, lnl, v, false));
  CHECK(video[0x52] == 0x3000 && video[0x57] == 0x3400 && video[0x59] == 0x3500 && video[0x5B] == 0x00050005);
  CHECK(video[0x15] == ((0x200000u + v.layout.indirect_context_offset) | 2u));
  CHECK(video[0x13] == ((0x200000u + v.layout.wa_batch_offset) | 1u));
  // Indirect context lengths must be whole 16-dword units of at most a page.
  v.indirect_context_dwords = 24;
  CHECK(!write_context_values(vview, ArrayView<uint32_t>(), EngineId::Vcs0, 2004, lnl, v, false));
  v.indirect_context_dwords = 0;
  CHECK(!write_context_values(vview, ArrayView<uint32_t>(), EngineId::Vcs0, 2004, lnl, v, false));
  v.indirect_context_dwords = 2048;
  CHECK(!write_context_values(vview, ArrayView<uint32_t>(), EngineId::Vcs0, 2004, lnl, v, false));

  // Xe3P compute with indirect ring state: the ring registers go into that page; the queue timestamp slots are cleared.
  const Xe2Identity nvlp = identity_of(0xD750, 3510, 3500);
  Dwords cimage(5 * 1024, 0);
  Dwords ring_page(1024, 0);
  ArrayView<uint32_t> cview(cimage.data(), cimage.size()), rview(ring_page.data(), ring_page.size());
  CHECK(write_image_skeleton(cview, EngineId::Ccs0, 3510, false, false));
  CHECK(write_indirect_ring_skeleton(rview, EngineId::Ccs0));
  cimage[0xD1] = cimage[0xD3] = 0xBBBB;
  Xe2ContextSetup c;
  c.ggtt_address = 0x400000;
  c.ring_tail = 0x18;
  CHECK(context_layout(EngineClass::Compute, 3510, kRingDefaultBytes, true, false, &c.layout));
  CHECK(write_context_values(cview, rview, EngineId::Ccs0, 3510, nvlp, c, false));
  CHECK(cimage[0x03] == 0x00190019 && cimage[0x27] == 0x400000u + c.layout.indirect_ring_offset);
  CHECK(cimage[0x09] == 0 && cimage[0x05] == 0 && cimage[0x0B] == 0);      // not in the main image
  CHECK(ring_page[0x07] == 0x400000 && ring_page[0x09] == 0 && ring_page[0x03] == 0x18 && ring_page[0x05] == 0x18);
  CHECK(ring_page[0x0B] == 0x3001);
  CHECK(cimage[0xD1] == 0 && cimage[0xD3] == 0);
  // Without the page.
  CHECK(!write_context_values(cview, ArrayView<uint32_t>(), EngineId::Ccs0, 3510, nvlp, c, false));

  // Refused setups.
  Xe2ContextSetup bad = s;
  bad.ggtt_address = 0x100800;
  CHECK(!write_context_values(view, ArrayView<uint32_t>(), EngineId::Rcs0, 2004, lnl, bad, false));
  bad = s;
  bad.ggtt_address = 0xFFFFF000u;   // the buffer would run past 4 GiB
  CHECK(!write_context_values(view, ArrayView<uint32_t>(), EngineId::Rcs0, 2004, lnl, bad, false));
  bad = s;
  bad.ring_tail = kRingDefaultBytes;
  CHECK(!write_context_values(view, ArrayView<uint32_t>(), EngineId::Rcs0, 2004, lnl, bad, false));
  bad.ring_tail = 0x44;   // not 8-byte aligned
  CHECK(!write_context_values(view, ArrayView<uint32_t>(), EngineId::Rcs0, 2004, lnl, bad, false));
  bad = s;
  CHECK(!write_context_values(view.first(2 * 1024), ArrayView<uint32_t>(), EngineId::Rcs0, 2004, lnl, bad, false));
  CHECK(!write_context_values(view, ArrayView<uint32_t>(), EngineId::Ccs0, 2004, lnl, bad, false));   // layout of another class
  bad.layout = Xe2ContextLayout{};
  CHECK(!write_context_values(view, ArrayView<uint32_t>(), EngineId::Rcs0, 2004, lnl, bad, false));
  CHECK(!write_context_values(view, ArrayView<uint32_t>(), EngineId::Count, 2004, lnl, s, false));
}

void test_descriptor_prologue_seqno_wa() {
  uint64_t d = 0;
  CHECK(context_descriptor(0x100000, true, false, 2, &d) && d == 0x100119u);
  CHECK(context_descriptor(0x100000, false, false, 0, &d) && d == 0x100019u);
  CHECK(context_descriptor(0x100000, true, true, 2, &d) && d == 0x100519u);
  CHECK(context_descriptor(0x100000, true, true, 1, &d) && d == 0x100319u);
  d = 7;
  CHECK(!context_descriptor(0x100040, true, false, 0, &d) && d == 7 && !context_descriptor(0x100000, true, true, 3, &d));

  uint32_t buf[8] = {};
  Xe2CommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(write_ring_prologue(w, false) && same(written(w), {0x04000001}));
  Xe2CommandWriter w2{ArrayView<uint32_t>(buf)};
  CHECK(write_ring_prologue(w2, true) && same(written(w2), {0x04000001, 0x11000001, 0x7304, 0x20002000}));
  uint32_t tiny[3] = {};
  Xe2CommandWriter w3{ArrayView<uint32_t>(tiny)};
  CHECK(!write_ring_prologue(w3, true));

  Dwords seq(1024, 0xFFu);
  CHECK(init_seqno_buffer(ArrayView<uint32_t>(seq.data(), seq.size()), 1) && seq[0] == 0 && seq[2] == 0 && seq[1] == 0 && seq[3] == 0);
  CHECK(init_seqno_buffer(ArrayView<uint32_t>(seq.data(), seq.size()), 100) && seq[0] == 99 && seq[2] == 99 && seq[1023] == 0);
  CHECK(!init_seqno_buffer(ArrayView<uint32_t>(seq.data(), 1000), 1));

  // 10.4: the workaround batch.
  Xe2ContextLayout l;
  CHECK(context_layout(EngineClass::Render, 2004, kRingDefaultBytes, false, false, &l));
  uint32_t wa[16] = {};
  Xe2CommandWriter ww{ArrayView<uint32_t>(wa)};
  CHECK(write_wa_batch(ww, 0x100000, l, false));
  CHECK(same(written(ww), {0x12480002, 0x8C, 0x104400, 0, 0x10400002, 0x10508C, 0, 1, 0x10400002, 0x105094, 0, 0, 0x05000000}));
  Xe2CommandWriter vf{ArrayView<uint32_t>(wa)};
  CHECK(write_wa_batch(vf, 0x100000, l, true) && same(written(vf), {0x05000000}));
  uint32_t few[12] = {};
  Xe2CommandWriter wf{ArrayView<uint32_t>(few)};
  CHECK(!write_wa_batch(wf, 0x100000, l, false));
  Xe2CommandWriter wz{ArrayView<uint32_t>(wa)};
  CHECK(!write_wa_batch(wz, 0x100000, Xe2ContextLayout{}, false) && !wz.ok());
}

// --- 10.6 jobs

Xe2JobContext render_context() {
  Xe2JobContext c;
  c.engine_class = EngineClass::Render;
  c.context_ggtt = 0x100000;
  c.pphwsp_ggtt = 0x104000;
  c.seqno_ggtt = 0x200000;
  return c;
}

const Dwords kUserInterrupt = {0x01000000, 0x04000001, 0x02800000};

Dwords cat(std::initializer_list<Dwords> parts) {
  Dwords out;
  for (const Dwords& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}

void test_render_jobs() {
  uint32_t ring[128] = {};
  Xe2Job job;
  job.batch_address = 0x0000123456780000ull;
  job.seqno = 7;
  Xe2JobContext c = render_context();
  Xe2CommandWriter w{ArrayView<uint32_t>(ring)};
  CHECK(emit_job(w, c, job));
  const Dwords render = cat({
      {0x12480002, 0x3A8, 0x104200, 0},                                   // context timestamp to the status page
      {0x02800101},                                                       // pre-parser disable
      {0x7A000404, 0x20304C1C, 0xD0, 0, 0, 0},                            // invalidate (L3 read-only with the VF invalidate)
      {0x02800100},
      {0x10400002, 0x200008, 0, 7},                                       // started sequence number
      {0x18800101, 0x56780000, 0x1234},                                   // the batch, in the VM
      {0x04000000},
      {0x7A000A04, 0x101010A1, 0, 0, 0, 0},                               // flush
      {0x7A000004, 0x01104080, 0x200000, 0, 7, 0},                        // completed sequence number
      kUserInterrupt,
  });
  CHECK(same(written(w), render));

  // Compute: no 3D-engine flags.
  c.engine_class = EngineClass::Compute;
  Xe2CommandWriter wc{ArrayView<uint32_t>(ring)};
  CHECK(emit_job(wc, c, job));
  Dwords got = written(wc);
  CHECK(got.size() == render.size() && got[5] == 0x7A000004 && got[6] == 0x20304C0C && got[20] == 0x7A000A04 && got[21] == 0x001000A0);
  CHECK(got[26] == 0x7A000004 && got[27] == 0x01104080);
  // A GT without a render engine (35.11): no 3D-architecture flags, no flush enable on the sequence write.
  c.gt_has_render = false;
  Xe2CommandWriter wn{ArrayView<uint32_t>(ring)};
  CHECK(emit_job(wn, c, job));
  got = written(wn);
  CHECK(got[6] == 0x2030480C && got[21] == 0x00100000 && got[27] == 0x01104000);
  // Multi-queue: the queue timestamp, queue drain instead of the stall; TLB invalidation; a user fence.
  c = render_context();
  c.multi_queue = true;
  job.invalidate_tlb = true;
  job.user_fence = true;
  job.fence_address = 0x7000;
  job.fence_value = 0x1111222233334444ull;
  Xe2CommandWriter wm{ArrayView<uint32_t>(ring)};
  CHECK(emit_job(wm, c, job));
  CHECK(same(written(wm), cat({
      {0x12480002, 0x4C0, 0x104200, 0},
      {0x02800101},
      {0x7A001404, 0x20244C1C, 0xD0, 0, 0, 0},
      {0x02800100},
      {0x10400002, 0x200008, 0, 7},
      {0x18800101, 0x56780000, 0x1234},
      {0x04000000},
      {0x7A001A04, 0x000010A1 | 0x10000000, 0, 0, 0, 0},
      {0x10200003, 0x7000, 0, 0x33334444, 0x11112222},                    // the user fence, one qword
      {0x7A001004, 0x01004080, 0x200000, 0, 7, 0},
      kUserInterrupt,
  })));

  // The fake watchdog in front of a job.
  c = render_context();
  job = Xe2Job{};
  job.batch_address = 0x10000;
  job.batch_ppgtt = false;
  job.force_reset = true;
  Xe2CommandWriter wr{ArrayView<uint32_t>(ring)};
  CHECK(emit_job(wr, c, job));
  got = written(wr);
  const Dwords watchdog = {0x11080003, 0x17C, 2, 0x178, 0, 0x0E40C003, 0xDEAD, 0x100000, 0, 0, 0x11080001, 0x178, 1};
  CHECK(got.size() > watchdog.size() && Dwords(got.begin(), got.begin() + 13) == watchdog);
  CHECK(got[13 + 4 + 1 + 6 + 1 + 4] == 0x18800001);   // the batch from the GGTT
  uint32_t wd[16] = {};
  Xe2CommandWriter ww{ArrayView<uint32_t>(wd)};
  CHECK(emit_fake_watchdog(ww, 0x100000) && same(written(ww), watchdog));

  // Refused: a sequence buffer that is not 8-byte aligned, a status page that is not page aligned, a misaligned fence, no room.
  Xe2JobContext bad = render_context();
  bad.seqno_ggtt = 0x200004;
  Xe2CommandWriter wb{ArrayView<uint32_t>(ring)};
  CHECK(!emit_job(wb, bad, job) && !wb.ok() && wb.size() == 0);
  bad = render_context();
  bad.pphwsp_ggtt = 0x104100;
  Xe2CommandWriter wb2{ArrayView<uint32_t>(ring)};
  CHECK(!emit_job(wb2, bad, job));
  Xe2Job fence = job;
  fence.user_fence = true;
  fence.fence_address = 0x7004;
  Xe2CommandWriter wb3{ArrayView<uint32_t>(ring)};
  CHECK(!emit_job(wb3, render_context(), fence));
  uint32_t short_ring[34] = {};   // the plain job takes 35
  Xe2Job plain;
  plain.seqno = 1;
  Xe2CommandWriter ws{ArrayView<uint32_t>(short_ring)};
  CHECK(!emit_job(ws, render_context(), plain) && !ws.ok());
}

void test_simple_jobs() {
  uint32_t ring[96] = {};
  Xe2JobContext c = render_context();
  c.engine_class = EngineClass::Video;
  Xe2Job job;
  job.batch_address = 0x20000;
  job.seqno = 9;
  Xe2CommandWriter w{ArrayView<uint32_t>(ring)};
  CHECK(emit_job(w, c, job));
  const Dwords head = {0x12480002, 0x3A8, 0x104200, 0};
  const Dwords tail = cat({{0x18800101, 0x20000, 0}, {0x04000000}, {0x13004002, 0x200004, 0, 9}, kUserInterrupt});
  CHECK(same(written(w), cat({head, {0x02800101, 0x02800100}, {0x10400002, 0x200008, 0, 9}, tail})));
  // With a TLB invalidation the flush writes the started number; with a user fence an empty flush comes first.
  job.invalidate_tlb = true;
  job.user_fence = true;
  job.fence_address = 0x8000;
  job.fence_value = 5;
  Xe2CommandWriter wt{ArrayView<uint32_t>(ring)};
  CHECK(emit_job(wt, c, job));
  CHECK(same(written(wt), cat({head, {0x02800101, 0x13044002, 0x20000C, 0, 9, 0x02800100}, {0x18800101, 0x20000, 0}, {0x04000000},
                               {0x13000002, 0, 0, 0}, {0x10200003, 0x8000, 0, 5, 0}, {0x13004002, 0x200004, 0, 9}, kUserInterrupt})));
  // Copy (and GSC): the pre-parser is touched only around the invalidating flush.
  c.engine_class = EngineClass::Copy;
  job = Xe2Job{};
  job.batch_address = 0x20000;
  job.seqno = 9;
  Xe2CommandWriter wc{ArrayView<uint32_t>(ring)};
  CHECK(emit_job(wc, c, job) && same(written(wc), cat({head, {0x10400002, 0x200008, 0, 9}, tail})));
  job.invalidate_tlb = true;
  c.engine_class = EngineClass::Other;
  Xe2CommandWriter wg{ArrayView<uint32_t>(ring)};
  CHECK(emit_job(wg, c, job) && same(written(wg), cat({head, {0x02800101, 0x13044002, 0x20000C, 0, 9, 0x02800100}, tail})));
  // Enhancement engines take the video form.
  c.engine_class = EngineClass::VideoEnhance;
  job.invalidate_tlb = false;
  Xe2CommandWriter we{ArrayView<uint32_t>(ring)};
  CHECK(emit_job(we, c, job) && written(we)[4] == 0x02800101);

  // 9.8 migration: update batch from the GGTT, invalidating flush with the started number, copy batch, final flush.
  Xe2JobContext m = render_context();
  m.engine_class = EngineClass::Copy;
  Xe2MigrationJob mj;
  mj.update_batch = 0x300000;
  mj.copy_batch = 0x4000000000ull;
  mj.seqno = 3;
  mj.final_flush_flags = kFlushDwInvalidateTlb | kFlushDwFlushCcs;
  Xe2CommandWriter wm{ArrayView<uint32_t>(ring)};
  CHECK(emit_migration_job(wm, m, mj));
  CHECK(same(written(wm), cat({head, {0x10400002, 0x200008, 0, 3}, {0x04000000}, {0x18800001, 0x300000, 0},
                               {0x02800101, 0x13044002, 0x20000C, 0, 3, 0x02800100}, {0x18800101, 0, 0x40},
                               {0x13054002, 0x200004, 0, 3}, kUserInterrupt})));
  mj.update_batch_ppgtt = true;
  Xe2CommandWriter wp{ArrayView<uint32_t>(ring)};
  CHECK(emit_migration_job(wp, m, mj) && written(wp)[9] == 0x18800101);
  Xe2CommandWriter wx{ArrayView<uint32_t>(ring)};
  CHECK(!emit_migration_job(wx, render_context(), mj) && wx.size() == 0);   // only a copy engine runs migration jobs
  mj.final_flush_flags = 1u << 3;
  Xe2CommandWriter wy{ArrayView<uint32_t>(ring)};
  CHECK(!emit_migration_job(wy, m, mj));
}

// --- 10.4 default image job

void test_default_image_job() {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Steering steering(mmio, time, 2004, 2000);
  Xe2Topology topo;
  topo.gt = Gt::Primary;
  topo.geometry_dss[0] = 0xF0;   // Xe-cores 4 to 7: group 1
  topo.l3_banks[0] = 0x2;
  steering.set_targets(Gt::Primary, compute_steer_targets(topo, 2000, 4));

  Xe2RegisterList list;
  CHECK(list.add({0x7044, 0x20, 0x20, 0x20, kSaveMasked | kSaveMcr}) == ListStatus::Ok);
  CHECK(list.add({0x7000, ~uint32_t{0}, 0x1234, ~uint32_t{0}, 0}) == ListStatus::Ok);
  CHECK(list.add({0x9400, 0xF0, 0x30, 0xF0, 0}) == ListStatus::Ok);   // outside every replicated range
  CHECK(list.add({0x6210, 0x18000, 0x18000, 0x18000, 0}) == ListStatus::Ok);    // replicated by the GT's table (6.3)
  const uint32_t select = cs_group_instance_select(steering.read_target(Gt::Primary, 0x6210));
  const Dwords math = {0x0D000007, 0x08008000, 0x48008401, 0x10200000, 0x18000031, 0x08008000, 0x08008402, 0x10300000, 0x18000031};
  const Dwords expect = cat({
      {0x11000003, 0x7044, 0x00200020, 0x7000, 0x1234},
      {0x15080001, 0x9400, 0x600, 0x11080003, 0x608, 0xF0, 0x610, 0x30}, math, {0x15040001, 0x600, 0x9400},
      {0x11000001, 0x20CC, select},
      {0x15080001, 0x6210, 0x600, 0x11080003, 0x608, 0x18000, 0x610, 0x18000}, math, {0x15040001, 0x600, 0x6210},
      {0x11080005, 0x600, 0, 0x608, 0, 0x610, 0},
      {0x11000001, 0x20CC, 0},
      {0x05000000},
  });
  Dwords buf(1024);
  Xe2CommandWriter w{ArrayView<uint32_t>(buf.data(), buf.size())};
  CHECK(emit_default_image_job(w, EngineId::Rcs0, Gt::Primary, list, steering, false, 2004));
  CHECK(same(written(w), expect));
  CHECK((select & (1u << 30)) != 0);

  // With the explicit 3D state of 14019789679: 50 packets, 321 dwords, the fast drawing rectangle last.
  CHECK(explicit_3d_state_dwords() == 321);
  Xe2CommandWriter w3{ArrayView<uint32_t>(buf.data(), buf.size())};
  CHECK(emit_default_image_job(w3, EngineId::Rcs0, Gt::Primary, list, steering, true, 2004));
  Dwords got = written(w3);
  CHECK(got.size() == expect.size() + 321);
  const size_t s0 = expect.size() - 1;
  CHECK(got[s0] == 0x78150009 && got[s0 + 1] == 0);                       // 3DSTATE_CONSTANT_VS, 11 dwords
  CHECK(got[s0 + 44] == 0x78090043);                                      // 3DSTATE_VERTEX_ELEMENTS, 69 dwords
  CHECK(got[got.size() - 5] == 0x78000002 && got.back() == 0x05000000);   // 3DSTATE_DRAWING_RECTANGLE_FAST, then the end
  // A compute engine never gets the 3D state.
  Xe2CommandWriter w4{ArrayView<uint32_t>(buf.data(), buf.size())};
  CHECK(emit_default_image_job(w4, EngineId::Ccs0, Gt::Primary, list, steering, true, 2004));
  CHECK(written(w4).size() == expect.size() && written(w4)[25] == 0x11000001 && written(w4)[26] == 0x1A0CC);
  // An empty list: only the end.
  Xe2RegisterList empty;
  Xe2CommandWriter w5{ArrayView<uint32_t>(buf.data(), buf.size())};
  CHECK(emit_default_image_job(w5, EngineId::Rcs0, Gt::Primary, empty, steering, false, 2004) && same(written(w5), {0x05000000}));
  // Refused: an engine of the other GT; too little room (also for the 3D state alone).
  Xe2CommandWriter w6{ArrayView<uint32_t>(buf.data(), buf.size())};
  CHECK(!emit_default_image_job(w6, EngineId::Vcs0, Gt::Primary, list, steering, false, 2004) && !w6.ok());
  Xe2CommandWriter w7{ArrayView<uint32_t>(buf.data(), 30)};
  CHECK(!emit_default_image_job(w7, EngineId::Rcs0, Gt::Primary, list, steering, false, 2004));
  Xe2CommandWriter w8{ArrayView<uint32_t>(buf.data(), 320)};
  CHECK(!emit_explicit_3d_state(w8, 2004) && w8.size() == 0);
  // Before version 20 the legacy drawing rectangle is kept.
  Xe2CommandWriter w9{ArrayView<uint32_t>(buf.data(), buf.size())};
  CHECK(emit_explicit_3d_state(w9, 1270) && written(w9)[317] == 0x79000002);
}

}  // namespace

int main() {
  test_layout();
  test_skeletons();
  test_context_values();
  test_descriptor_prologue_seqno_wa();
  test_render_jobs();
  test_simple_jobs();
  test_default_image_job();
  if (g_failed != 0) {
    printf("IntelXe2ContextTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2ContextTest: all passed\n");
  return 0;
}
