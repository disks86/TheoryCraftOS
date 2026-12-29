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

// The GVT-g guest side of docs/Hardware/Intel/Gen9Skylake.md 15.8 on the Gen9 GT model: the PVINFO page (every field, not a vGPU, major
// version 0, all-ones, a short space, every bit flip of the magic), the capability rule, the range rule with each refusal, the balloon
// spans worked by hand, the ballooning of a real IntelMemGgtt behind the range-restricted GTT window (no entry outside the ranges
// written, every allocation inside them until the GGTT is full, a span taken before the ballooning), the fence count, the policy and
// the i915 facts, the well handshake answered without touching the device's wells (also with wells that never wake), and the
// notifications in their exact order, with four threads announcing address spaces at once.
#include <stdio.h>
#include <string.h>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVgpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::GgttConfig;
using hardware::intel_mem::GgttPlacement;
using hardware::intel_mem::IntelMemForcewake;
using hardware::intel_mem::IntelMemGgtt;
using hardware::intel_mem::IntelMemTlb;
using hardware::intel_mem::MemStatus;
using drivertest::DmaArena;
using drivertest::FakeIntelSklGt;
using drivertest::RegisterModel;
using drivertest::skl_identity;

namespace {

constexpr uint64_t MiB = 1ull << 20;
constexpr uint64_t kPage = 4096;
constexpr uint64_t kAperture = 256 * MiB, kGgtt = 1024 * MiB;   // a 2 MiB GGTT table: 2^18 entries
constexpr uint32_t P = pvinfo::kPage;

// A PVINFO page as a GVT-g host fills it.
void write_pvinfo(RegisterModel& bar0, uint32_t caps, uint32_t mbase, uint32_t msize, uint32_t hbase, uint32_t hsize, uint32_t fences) {
  bar0.poke(P + 0x0, 0x76544776u);   // "vGTv"
  bar0.poke(P + 0x4, 0x47765447u);   // "GTvG"
  bar0.poke(P + 0x8, 1u | (0u << 16));   // major 1, minor 0
  bar0.poke(P + 0xC, 7);
  bar0.poke(P + 0x10, caps);
  bar0.poke(P + 0x40, mbase);
  bar0.poke(P + 0x44, msize);
  bar0.poke(P + 0x48, hbase);
  bar0.poke(P + 0x4C, hsize);
  bar0.poke(P + 0x50, fences);
}

IntelSklVgpuInfo info_of(uint64_t mbase, uint64_t msize, uint64_t hbase, uint64_t hsize, uint32_t caps = 0x0C) {
  IntelSklVgpuInfo i;
  i.major = 1;
  i.capabilities = caps;
  i.mappable_base = mbase;
  i.mappable_bytes = msize;
  i.hidden_base = hbase;
  i.hidden_bytes = hsize;
  i.fences = 4;
  return i;
}

void test_detect() {
  RegisterModel bar0("bar0", 16 * MiB);
  IntelSklVgpuInfo info;
  CHECK(!is_gvt_guest(bar0));
  CHECK(read_vgpu_info(bar0, &info) == MemStatus::NotReady);
  write_pvinfo(bar0, 0x1C, 0x4000000, 0x4000000, 0x20000000, 0x10000000, 4);
  bar0.poke(P + 0x8, 0x00030001u);   // major 1, minor 3
  CHECK(is_gvt_guest(bar0));
  CHECK(read_vgpu_info(bar0, &info) == MemStatus::Ok);
  CHECK(info.major == 1 && info.minor == 3 && info.instance_id == 7 && info.capabilities == 0x1C);
  CHECK(info.mappable_base == 0x4000000 && info.mappable_bytes == 0x4000000 && info.hidden_base == 0x20000000 && info.hidden_bytes == 0x10000000);
  CHECK(info.fences == 4 && info.full_ppgtt() && info.csb_emulation() && info.huge_pages());
  CHECK(info.mappable_end() == 0x8000000 && info.hidden_end() == 0x30000000);
  // Every access was a read inside the page (the guest writes nothing while detecting).
  for (const auto& a : bar0.accesses()) CHECK(!a.write && a.offset >= P && a.offset < P + pvinfo::kPageBytes);
  // Major version 0: not a vGPU this driver speaks to.
  bar0.poke(P + 0x8, 0x00010000u);
  CHECK(!is_gvt_guest(bar0));
  CHECK(read_vgpu_info(bar0, &info) == MemStatus::NotReady);
  bar0.poke(P + 0x8, 1u);
  // Every single bit flip of the magic.
  bool all = true;
  for (uint32_t bit = 0; bit < 64; ++bit) {
    const uint32_t reg = P + (bit < 32 ? 0u : 4u);
    const uint32_t good = bit < 32 ? 0x76544776u : 0x47765447u;
    bar0.poke(reg, good ^ (1u << (bit % 32)));
    all &= !is_gvt_guest(bar0) && read_vgpu_info(bar0, &info) == MemStatus::NotReady;
    bar0.poke(reg, good);
  }
  CHECK(all);
  CHECK(read_vgpu_info(bar0, &info) == MemStatus::Ok);
  // A device that reads all-ones.
  bar0.set_dead(true);
  CHECK(!is_gvt_guest(bar0));
  CHECK(read_vgpu_info(bar0, &info) == MemStatus::Dead);
  bar0.set_dead(false);
  // A space too short for the page, and no output.
  RegisterModel small("small", P + 0x100);
  CHECK(!is_gvt_guest(small));
  CHECK(read_vgpu_info(small, &info) == MemStatus::BadArgument);
  CHECK(small.accesses().empty());
  CHECK(read_vgpu_info(bar0, nullptr) == MemStatus::BadArgument);
}

void test_caps_and_policy() {
  IntelSklVgpuInfo i = info_of(0, kPage, kAperture, kPage, 0);
  CHECK(check_vgpu_caps(i) == VgpuRefusal::NoFullPpgtt);
  i.capabilities = 0x08;
  CHECK(check_vgpu_caps(i) == VgpuRefusal::NoFullPpgtt);
  i.capabilities = 0x04;
  CHECK(check_vgpu_caps(i) == VgpuRefusal::NoCsbEmulation);
  i.capabilities = 0x0C;
  CHECK(check_vgpu_caps(i) == VgpuRefusal::None);
  IntelSklGuestPolicy p = vgpu_policy(i);
  CHECK(!p.forcewake && !p.rc6 && !p.semaphores && !p.preemption && !p.time_slicing && !p.pages_64k);
  i.capabilities = 0x1C;
  CHECK(vgpu_policy(i).pages_64k);
  const IntelSklGuestPolicy n = native_policy();
  CHECK(n.forcewake && n.rc6 && n.semaphores && n.preemption && n.time_slicing && n.pages_64k);
  CHECK(strcmp(vgpu_refusal_text(VgpuRefusal::NoFullPpgtt), "GVT-g vGPU without full PPGTT") == 0);
  CHECK(strcmp(vgpu_refusal_text(VgpuRefusal::NoCsbEmulation), "GVT-g vGPU without status-buffer emulation") == 0);
}

void test_ranges() {
  CHECK(check_vgpu_ranges(info_of(64 * MiB, 64 * MiB, 512 * MiB, 256 * MiB), kAperture, kGgtt) == VgpuRefusal::None);
  // Edges: the mappable range ending at the aperture end, the hidden range starting there and ending at the GGTT end.
  CHECK(check_vgpu_ranges(info_of(0, kAperture, kAperture, kGgtt - kAperture), kAperture, kGgtt) == VgpuRefusal::None);
  CHECK(check_vgpu_ranges(info_of(64 * MiB, 0, 512 * MiB, 256 * MiB), kAperture, kGgtt) == VgpuRefusal::NoMappable);
  CHECK(check_vgpu_ranges(info_of(64 * MiB + 1, 64 * MiB, 512 * MiB, 256 * MiB), kAperture, kGgtt) == VgpuRefusal::NoMappable);
  CHECK(check_vgpu_ranges(info_of(64 * MiB, 64 * MiB + 2048, 512 * MiB, 256 * MiB), kAperture, kGgtt) == VgpuRefusal::NoMappable);
  CHECK(check_vgpu_ranges(info_of(200 * MiB, 64 * MiB, 512 * MiB, 256 * MiB), kAperture, kGgtt) == VgpuRefusal::NoMappable);
  CHECK(check_vgpu_ranges(info_of(64 * MiB, 64 * MiB, 512 * MiB, 256 * MiB), 2 * kGgtt, kGgtt) == VgpuRefusal::NoMappable);
  CHECK(check_vgpu_ranges(info_of(64 * MiB, 64 * MiB, 512 * MiB, 0), kAperture, kGgtt) == VgpuRefusal::NoHidden);
  CHECK(check_vgpu_ranges(info_of(64 * MiB, 64 * MiB, 255 * MiB, 64 * MiB), kAperture, kGgtt) == VgpuRefusal::NoHidden);
  CHECK(check_vgpu_ranges(info_of(64 * MiB, 64 * MiB, 900 * MiB, 200 * MiB), kAperture, kGgtt) == VgpuRefusal::NoHidden);
  CHECK(check_vgpu_ranges(info_of(64 * MiB, 64 * MiB, 512 * MiB + 16, 256 * MiB), kAperture, kGgtt) == VgpuRefusal::NoHidden);
  // Full 32-bit fields cannot wrap: 0xFFFFF000 + 0xFFFFF000 is still beyond a 4 GiB GGTT.
  CHECK(check_vgpu_ranges(info_of(64 * MiB, 64 * MiB, 0xFFFFF000u, 0xFFFFF000u), kAperture, 4096 * MiB) == VgpuRefusal::NoHidden);
  // owns(): inside, straddling, outside, empty.
  const IntelSklVgpuInfo i = info_of(64 * MiB, 64 * MiB, 512 * MiB, 256 * MiB);
  CHECK(i.owns(64 * MiB, kPage) && i.owns(128 * MiB - kPage, kPage) && i.owns(512 * MiB, 256 * MiB));
  CHECK(!i.owns(64 * MiB - kPage, 2 * kPage) && !i.owns(128 * MiB, kPage) && !i.owns(768 * MiB, kPage) && !i.owns(64 * MiB, 0));
  CHECK(!i.owns(~uint64_t{0} - 10, 20));
}

void test_spans() {
  const IntelSklVgpuInfo i = info_of(64 * MiB, 64 * MiB, 512 * MiB, 256 * MiB);
  VgpuSpan spans[kMaxBalloonSpans];
  CHECK(balloon_spans(i, kAperture, kGgtt, ArrayView<VgpuSpan>(spans)) == 4);
  CHECK(spans[0].start == 0 && spans[0].bytes == 64 * MiB);
  CHECK(spans[1].start == 128 * MiB && spans[1].bytes == 128 * MiB);
  CHECK(spans[2].start == 256 * MiB && spans[2].bytes == 256 * MiB);
  CHECK(spans[3].start == 768 * MiB && spans[3].bytes == 256 * MiB);
  // Ranges flush with the edges leave fewer spans.
  const IntelSklVgpuInfo edge = info_of(0, 128 * MiB, kAperture, kGgtt - kAperture);
  CHECK(balloon_spans(edge, kAperture, kGgtt, ArrayView<VgpuSpan>(spans)) == 1);
  CHECK(spans[0].start == 128 * MiB && spans[0].bytes == 128 * MiB);
  CHECK(balloon_spans(info_of(0, kAperture, kAperture, kGgtt - kAperture), kAperture, kGgtt, ArrayView<VgpuSpan>(spans)) == 0);
  // An output too small: nothing written.
  VgpuSpan two[2] = {{1, 1}, {1, 1}};
  CHECK(balloon_spans(i, kAperture, kGgtt, ArrayView<VgpuSpan>(two)) == 0);
  CHECK(two[0].start == 1 && two[1].start == 1);
}

// A GGTT on the model's GTT half behind the vGPU's window.
struct Rig {
  explicit Rig(const IntelSklVgpuInfo& vgpu)
      : gt(skl_identity(0x1912, 0x7)), split(gt.bar0()), window(split.gtt(), vgpu), tlb(gt.uncore()), ggtt(window, gt.uncore(), tlb, arena) {
    gt.gtt_entries(1u << 18);
  }
  GgttConfig config() const {
    GgttConfig c;
    c.entries = 1u << 18;
    c.mappable_bytes = kAperture;
    c.scratch_bus = 0x1234000;
    return c;
  }
  FakeIntelSklGt gt;
  IntelSklBar0 split;
  IntelSklVgpuGtt window;
  DmaArena arena;
  IntelMemTlb tlb;
  IntelMemGgtt ggtt;
};

void test_balloon() {
  const IntelSklVgpuInfo vgpu = info_of(64 * MiB, 64 * MiB, 512 * MiB, 256 * MiB);
  {
    Rig rig(vgpu);
    rig.gt.bar0().clear_log();
    CHECK(rig.ggtt.initialize(rig.config()) == MemStatus::Ok);
    // Only the vGPU's 81920 entries were written; the rest stayed with the host.
    uint64_t written = 0;
    bool inside = true;
    for (const auto& a : rig.gt.bar0().accesses()) {
      if (!a.write || a.offset < kGttOffset) continue;
      ++written;
      inside &= vgpu.owns(((a.offset - kGttOffset) / 8) * kPage, kPage);
    }
    CHECK(inside && written == (64 + 256) * MiB / kPage);
    CHECK(rig.window.dropped_writes() == (1u << 18) - written);
    CHECK(rig.window.read64(0) == 0 && rig.window.read64((64 * MiB / kPage) * 8) == rig.ggtt.scratch_entry());
    VgpuSpan spans[kMaxBalloonSpans];
    const uint32_t n = balloon_spans(vgpu, kAperture, kGgtt, ArrayView<VgpuSpan>(spans));
    CHECK(balloon_ggtt(rig.ggtt, ArrayView<const VgpuSpan>(spans).first(n)) == MemStatus::Ok);
    // Allocate 1 MiB objects until nothing fits: every one inside the vGPU's ranges, the hidden range filled to its end.
    GgttPlacement anywhere;
    GgttPlacement mappable;
    mappable.mappable = true;
    uint64_t address = 0, hidden_total = 0, mappable_total = 0;
    bool all_owned = true;
    while (rig.ggtt.allocate(MiB, anywhere, &address) == MemStatus::Ok) {
      all_owned &= vgpu.owns(address, MiB);
      (address >= kAperture ? hidden_total : mappable_total) += MiB;
    }
    while (rig.ggtt.allocate(MiB, mappable, &address) == MemStatus::Ok) {
      all_owned &= vgpu.owns(address, MiB) && address < kAperture;
      mappable_total += MiB;
    }
    CHECK(all_owned);
    CHECK(hidden_total == 256 * MiB && mappable_total == 64 * MiB);
  }
  {
    // A layout whose spans touch the GGTT's own pages (the mappable range from 1 MiB, the hidden range up to the end): balloon_ggtt
    // leaves the first two pages and the last entry out.
    const IntelSklVgpuInfo edge = info_of(MiB, 64 * MiB, 512 * MiB, kGgtt - 512 * MiB);
    Rig rig(edge);
    CHECK(rig.ggtt.initialize(rig.config()) == MemStatus::Ok);
    VgpuSpan spans[kMaxBalloonSpans];
    const uint32_t n = balloon_spans(edge, kAperture, kGgtt, ArrayView<VgpuSpan>(spans));
    CHECK(n == 3);
    CHECK(balloon_ggtt(rig.ggtt, ArrayView<const VgpuSpan>(spans).first(n)) == MemStatus::Ok);
    GgttPlacement anywhere;
    uint64_t address = 0;
    bool all_owned = true;
    uint32_t count = 0;
    while (rig.ggtt.allocate(16 * MiB, anywhere, &address) == MemStatus::Ok) {
      all_owned &= edge.owns(address, 16 * MiB);
      ++count;
    }
    CHECK(all_owned && count > 0);
  }
  {
    // An object placed before the ballooning sits in a span: NoSpace.
    Rig rig(vgpu);
    CHECK(rig.ggtt.initialize(rig.config()) == MemStatus::Ok);
    uint64_t address = 0;
    GgttPlacement anywhere;
    CHECK(rig.ggtt.allocate(MiB, anywhere, &address) == MemStatus::Ok);
    CHECK(!vgpu.owns(address, MiB));
    VgpuSpan spans[kMaxBalloonSpans];
    const uint32_t n = balloon_spans(vgpu, kAperture, kGgtt, ArrayView<VgpuSpan>(spans));
    CHECK(balloon_ggtt(rig.ggtt, ArrayView<const VgpuSpan>(spans).first(n)) == MemStatus::NoSpace);
  }
  {
    // Before initialize, and a span outside the GGTT.
    Rig rig(vgpu);
    const VgpuSpan one[1] = {{128 * MiB, MiB}};
    CHECK(balloon_ggtt(rig.ggtt, ArrayView<const VgpuSpan>(one)) == MemStatus::NotReady);
    CHECK(rig.ggtt.initialize(rig.config()) == MemStatus::Ok);
    const VgpuSpan beyond[1] = {{kGgtt, MiB}};
    CHECK(balloon_ggtt(rig.ggtt, ArrayView<const VgpuSpan>(beyond)) == MemStatus::BadArgument);
    const VgpuSpan empty[1] = {{MiB, 0}};
    CHECK(balloon_ggtt(rig.ggtt, ArrayView<const VgpuSpan>(empty)) == MemStatus::BadArgument);
  }
}

void test_fences_and_facts() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x7);
  IntelSklVgpuInfo i = info_of(64 * MiB, 64 * MiB, 512 * MiB, 256 * MiB);
  i.fences = 4;
  CHECK(vgpu_fence_count(i, id) == 4);
  i.fences = 40;
  CHECK(vgpu_fence_count(i, id) == 32);   // never more than the 32 of Gen9
  hardware::intel_mem::I915DeviceFacts facts = hardware::intel_mem::make_i915_facts(id.mem_device(), 0x1912);
  namespace u = hardware::intel_mem::uapi_i915;
  CHECK(facts.fence_count == 32 && (facts.scheduler_caps & u::kI915SchedulerCapPreemption) && (facts.scheduler_caps & u::kI915SchedulerCapSemaphores));
  const uint32_t before = facts.scheduler_caps;
  i.fences = 6;
  apply_vgpu_facts(i, id, &facts);
  CHECK(facts.fence_count == 6);
  CHECK(facts.scheduler_caps == (before & ~(u::kI915SchedulerCapPreemption | u::kI915SchedulerCapSemaphores)));
  CHECK((facts.scheduler_caps & u::kI915SchedulerCapEnabled) != 0);
  apply_vgpu_facts(i, id, nullptr);   // harmless
}

void test_wells() {
  for (bool refuse : {false, true}) {
    FakeIntelSklGt gt(skl_identity(0x1912, 0x7));
    gt.refuse_wake(refuse);   // the device's own wells never wake: the guest must not depend on them
    IntelMemForcewake::Config config;
    config.device = skl_identity(0x1912, 0x7).mem_device();
    const IntelMemForcewake probe(gt.bar0(), gt.time(), config);
    IntelSklVgpuWells::Well wells[IntelSklVgpuWells::kMaxWells];
    uint32_t n = 0;
    for (uint32_t d = 0; d < hardware::intel_mem::kDomainCount && n < IntelSklVgpuWells::kMaxWells; ++d) {
      hardware::intel_mem::ForcewakeRegisters r;
      if (probe.registers_of(static_cast<hardware::intel_mem::Domain>(d), &r)) wells[n++] = IntelSklVgpuWells::Well{r.request, r.ack};
    }
    CHECK(n == 3);
    IntelSklVgpuWells space(gt.bar0(), ArrayView<const IntelSklVgpuWells::Well>(wells).first(n));
    CHECK(space.well_count() == 3 && space.length() == gt.bar0().length());
    IntelMemForcewake fw(space, gt.time(), config);
    gt.bar0().clear_log();
    CHECK(fw.reset() == hardware::intel_mem::ForcewakeStatus::Ok);
    CHECK(fw.get(fw.domains()) == hardware::intel_mem::ForcewakeStatus::Ok);
    CHECK(fw.awake() == fw.domains());
    fw.put_now(fw.domains());
    CHECK(fw.awake() == 0);
    CHECK(fw.failed_wakes() == 0 && fw.fallback_wakes() == 0);
    // Nothing reached the device's request or acknowledge registers.
    for (uint32_t offset : {FakeIntelSklGt::kRenderRequest, FakeIntelSklGt::kGtRequest, FakeIntelSklGt::kMediaRequest, FakeIntelSklGt::kRenderAck,
                            FakeIntelSklGt::kGtAck, FakeIntelSklGt::kMediaAck}) {
      CHECK(gt.bar0().writes_to(offset).empty() && gt.bar0().read_count(offset) == 0);
    }
    CHECK(space.absorbed_writes() >= 6);
    // The masked request: a set then a clear of bit 0, read back through the acknowledge.
    space.write32(FakeIntelSklGt::kRenderRequest, 0x00010001u);
    CHECK(space.read32(FakeIntelSklGt::kRenderAck) == 1u && space.read32(FakeIntelSklGt::kRenderRequest) == 1u);
    space.write32(FakeIntelSklGt::kRenderRequest, 0x80008000u);
    CHECK(space.read32(FakeIntelSklGt::kRenderAck) == 0x8001u);
    space.write32(FakeIntelSklGt::kRenderRequest, 0x00000001u);   // no mask bit: no change
    space.write32(FakeIntelSklGt::kRenderRequest, 0x80010000u);
    CHECK(space.read32(FakeIntelSklGt::kRenderAck) == 0u);
    // Any other offset goes to the device.
    space.write32(0x2030, 0x55);
    CHECK(gt.bar0().peek(0x2030) == 0x55 && space.read32(0x2030) == 0x55);
  }
}

void test_channel() {
  RegisterModel bar0("bar0", 16 * MiB);
  IntelSklVgpuChannel ch(bar0);
  constexpr uint32_t N = P + 0x818;
  CHECK(ch.notify_ppgtt4(true, 0x2345678000ull) == MemStatus::Ok);
  CHECK(bar0.wrote_exactly({{P + 0x838, 0x45678000u}, {P + 0x83C, 0x23u}, {N, 4}}));
  uint64_t from = bar0.write_count();
  CHECK(ch.notify_ppgtt4(false, 0x2345678000ull) == MemStatus::Ok);
  CHECK(bar0.wrote_exactly({{P + 0x838, 0x45678000u}, {P + 0x83C, 0x23u}, {N, 5}}, from));
  from = bar0.write_count();
  CHECK(ch.notify_ppgtt4(true, 0x1001) == MemStatus::BadArgument);
  CHECK(ch.notify_ppgtt4(true, 1ull << 39) == MemStatus::BadArgument);
  const uint64_t pdps[4] = {0x1000, 0x2000, 0x7FFFFFF000ull, 0x4000};
  CHECK(ch.notify_ppgtt3(true, pdps) == MemStatus::Ok);
  CHECK(bar0.wrote_exactly({{P + 0x838, 0x1000}, {P + 0x83C, 0}, {P + 0x840, 0x2000}, {P + 0x844, 0}, {P + 0x848, 0xFFFFF000u},
                            {P + 0x84C, 0x7F}, {P + 0x850, 0x4000}, {P + 0x854, 0}, {N, 2}}, from));
  from = bar0.write_count();
  CHECK(ch.notify_ppgtt3(false, pdps) == MemStatus::Ok);
  CHECK(bar0.writes().back().offset == N && bar0.writes().back().value == 3);
  from = bar0.write_count();
  const uint64_t bad[4] = {0x1000, 0x2008, 0x3000, 0x4000};
  CHECK(ch.notify_ppgtt3(true, bad) == MemStatus::BadArgument);
  CHECK(ch.notify_execlist_context(true, 0x1234000000000119ull) == MemStatus::Ok);
  CHECK(bar0.wrote_exactly({{P + 0x858, 0x119u}, {P + 0x85C, 0x12340000u}, {N, 6}}, from));
  from = bar0.write_count();
  CHECK(ch.notify_execlist_context(false, 0x1234000000000119ull) == MemStatus::Ok);
  CHECK(bar0.wrote_exactly({{P + 0x858, 0x119u}, {P + 0x85C, 0x12340000u}, {N, 7}}, from));
  from = bar0.write_count();
  CHECK(ch.notify_execlist_context(true, 0x118) == MemStatus::BadArgument);
  CHECK(bar0.write_count() == from);
  ch.set_display_ready(true);
  ch.set_display_ready(false);
  CHECK(bar0.wrote_exactly({{P + 0x804, 1}, {P + 0x804, 0}}, from));
  CHECK(ch.notifications() == 6);
}

// Four threads announce and withdraw address spaces at once: at every notification PDP0 holds one whole root pointer (both halves from
// the same thread).
void test_channel_threads() {
  RegisterModel bar0("bar0", 16 * MiB);
  IntelSklVgpuChannel ch(bar0);
  std::mutex m;
  std::vector<uint64_t> seen;
  bar0.define(P + 0x818).on_write([&](uint64_t) {
    const uint64_t root = bar0.peek(P + 0x838) | (bar0.peek(P + 0x83C) << 32);
    std::lock_guard<std::mutex> g(m);
    seen.push_back(root);
  });
  constexpr uint32_t kThreads = 4, kRounds = 500;
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&ch, t] {
      const uint64_t root = (uint64_t{t + 1} << 32) | (uint64_t{t + 1} << 12);
      for (uint32_t r = 0; r < kRounds; ++r) {
        if (ch.notify_ppgtt4(true, root) != MemStatus::Ok || ch.notify_ppgtt4(false, root) != MemStatus::Ok) return;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(seen.size() == kThreads * kRounds * 2 && ch.notifications() == kThreads * kRounds * 2);
  bool whole = true;
  for (uint64_t root : seen) whole &= (root >> 32) >= 1 && (root >> 32) <= kThreads && ((root >> 12) & 0xFFFFF) == (root >> 32);
  CHECK(whole);
}

}  // namespace

int main() {
  test_detect();
  test_caps_and_policy();
  test_ranges();
  test_spans();
  test_balloon();
  test_fences_and_facts();
  test_wells();
  test_channel();
  test_channel_threads();
  if (g_failed != 0) {
    printf("IntelSklVgpuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklVgpuTest: all passed\n");
  return 0;
}
