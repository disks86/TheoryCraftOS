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

// PowerVR Rogue free lists and HWRT data sets (PowerVrRogue/PvrRogueFreeList, PvrRogueHwrt), read back through the firmware model of
// tests/FakePvrRogueFwProcessor.hpp: the validation of section 10, the initial fill from the top of the list and the ready pages, the firmware object,
// FREELIST_GROW and its reply, growth stopping at max_pages, reconstruction (list rewritten, stack top and counts, the HWRT data reset), CLEANUP with
// the FWCCB drained between the two tries, the HWRT arithmetic (tiles, macrotiles, TE/ISP/PPP values, sample positions, TE_AA for each
// ISP_SAMPLES_PER_PIXEL), the HWRT objects, and memory running out.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include <set>
#include <vector>
#include "FakePvrRogueFwBench.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFreeListRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueHwrt.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pvrtest::Bench;
using pvrtest::FwProc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Fl = fwif::RogueFwifFreelist;
constexpr uint64_t kList = 0x80'0010'0000ull;

struct NullFlusher final : IMmuFlusher {
  FwStatus flush_mmu(uint32_t) override { return FwStatus::Ok; }
};
struct Recorder final : IKccbSender {
  std::vector<FwCommand> sent;
  FwStatus result = FwStatus::Ok;
  FwStatus send_kccb(const FwCommand& command) override {
    sent.push_back(command);
    return result;
  }
};
struct CountingDrain final : IFwccbHandler {
  std::vector<uint32_t> types;
  void on_fwccb(const FwCommand& command) override { types.push_back(command.type()); }
};

uint32_t le32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}

struct World {
  Bench bench{FwProc::RiscV};
  NullFlusher flusher;
  SharedPointer<PvrRogueVmContext> vm;
  SharedPointer<PvrRogueBuffer> list;   // 1024 entries, PM_FW_PROTECT
  bool ok = false;
  World() {
    if (!bench.ok || !bench.boot()) return;
    vm = SharedPointer<PvrRogueVmContext>::make(bench.arena, bench.arena);
    list = SharedPointer<PvrRogueBuffer>::make(bench.arena, bench.arena);
    if (!vm || vm->create(bench.heap) != GpuStatus::Ok || list->create(4096, kBoPmFwProtect, true) != GpuStatus::Ok) return;
    ok = vm->map(list, 0, kList, 4096, 0, bench.info, flusher) == GpuStatus::Ok;
  }
  ~World() {
    if (vm) vm->destroy(flusher);
  }
  uint32_t entry(uint32_t index) {
    uint32_t v = 0;
    (void)list->read32(uint64_t{index} * 4, &v);
    return v;
  }
  uint32_t fw(const PvrRogueFreeList& f, fwif::Member m) { return bench.firmware.fw_read32(f.fw_address(), m.offset); }
};

FreeListArgs list_args(uint32_t initial, uint32_t max, uint32_t grow, uint32_t threshold) {
  FreeListArgs a;
  a.gpu_address = kList;
  a.initial_pages = initial;
  a.max_pages = max;
  a.grow_pages = grow;
  a.grow_threshold = threshold;
  a.id = 42;
  return a;
}

void test_rules() {
  CHECK(free_list_ready_pages(64, 50, 32) == 32 && free_list_ready_pages(64, 10, 32) == 4 && free_list_ready_pages(70, 10, 32) == 4);
  CHECK(free_list_ready_pages(100, 100, 16) == 16 && free_list_ready_pages(0, 50, 32) == 0 && free_list_ready_pages(524288, 100, 524288) == 524288);
  PvrRogueDeviceInfo info;
  CHECK(free_list_min_pages(info) == 50);
  info.set(Feature::Roguexe);
  CHECK(free_list_min_pages(info) == 25);
  info.set(Quirk::Brn66011);
  CHECK(free_list_min_pages(info) == 40);
  CHECK(kFreeListMaxPages == 524288);
}

void test_free_list() {
  World w;
  CHECK(w.ok);
  PvrRogueFreeList bad(w.bench.arena);
  // Section 10 validation.
  CHECK(bad.create(w.bench.heap, *w.vm, list_args(64, 256, 32, 101)) == GpuStatus::Invalid);
  CHECK(bad.create(w.bench.heap, *w.vm, list_args(260, 256, 32, 50)) == GpuStatus::Invalid);
  CHECK(bad.create(w.bench.heap, *w.vm, list_args(64, 256, 260, 50)) == GpuStatus::Invalid);
  CHECK(bad.create(w.bench.heap, *w.vm, list_args(0, 0, 0, 50)) == GpuStatus::Invalid);
  CHECK(bad.create(w.bench.heap, *w.vm, list_args(64, 256, 0, 50)) == GpuStatus::Invalid);     // initial < max needs a grow size
  CHECK(bad.create(w.bench.heap, *w.vm, list_args(256, 256, 4, 50)) == GpuStatus::Invalid);    // initial == max allows none
  CHECK(bad.create(w.bench.heap, *w.vm, list_args(62, 256, 32, 50)) == GpuStatus::Invalid);    // multiples of 4
  CHECK(bad.create(w.bench.heap, *w.vm, list_args(64, 258, 32, 50)) == GpuStatus::Invalid);
  CHECK(bad.create(w.bench.heap, *w.vm, list_args(64, 256, 30, 50)) == GpuStatus::Invalid);
  CHECK(bad.create(w.bench.heap, *w.vm, list_args(64, 1028, 32, 50)) == GpuStatus::Invalid);   // the BO is smaller than max * 4
  FreeListArgs away = list_args(64, 256, 32, 50);
  away.gpu_address = kList + 0x10'0000;
  CHECK(bad.create(w.bench.heap, *w.vm, away) == GpuStatus::Invalid);                           // nothing mapped there
  // The BO's flags: user-mappable, or not PM_FW_PROTECT.
  for (uint64_t flags : {uint64_t{kBoAllowCpuUserspaceAccess}, uint64_t{0}}) {
    SharedPointer<PvrRogueBuffer> other = SharedPointer<PvrRogueBuffer>::make(w.bench.arena, w.bench.arena);
    CHECK(other->create(4096, flags, true) == GpuStatus::Ok);
    CHECK(w.vm->map(other, 0, kList + 0x20'0000, 4096, 0, w.bench.info, w.flusher) == GpuStatus::Ok);
    FreeListArgs a = list_args(64, 256, 32, 50);
    a.gpu_address = kList + 0x20'0000;
    CHECK(bad.create(w.bench.heap, *w.vm, a) == GpuStatus::Invalid);
    CHECK(w.vm->unmap(kList + 0x20'0000, 4096, w.flusher) == GpuStatus::Ok);
  }
  CHECK(!bad.ready());

  // initial 64 of 256, grow 32, threshold 50: ready = min(32, 32) = 32, current = 32. The 64 pages sit at entries 192..255.
  PvrRogueFreeList fl(w.bench.arena);
  CHECK(fl.create(w.bench.heap, *w.vm, list_args(64, 256, 32, 50)) == GpuStatus::Ok);
  CHECK(fl.current_pages() == 32 && fl.ready_pages() == 32 && fl.block_count() == 1);
  std::set<uint32_t> pages;
  bool entries = true;
  for (uint32_t i = 0; i < 256; ++i) {
    const uint32_t e = w.entry(i);
    if (i < 192) entries &= e == 0;
    else {
      entries &= e != 0 && w.bench.arena.device_range_ok(uint64_t{e} << 12, 4096);
      pages.insert(e);
    }
  }
  CHECK(entries && pages.size() == 64);
  // The firmware object (section 10).
  CHECK(w.fw(fl, Fl::max_pages) == 256 && w.fw(fl, Fl::current_pages) == 32 && w.fw(fl, Fl::grow_pages) == 32 && w.fw(fl, Fl::ready_pages) == 32);
  CHECK(w.fw(fl, Fl::freelist_id) == 42 && w.fw(fl, Fl::current_stack_top) == 31 && w.fw(fl, Fl::grow_pending) == 0);
  CHECK(w.fw(fl, Fl::freelist_dev_addr) == uint32_t(kList) && w.fw(fl, {Fl::freelist_dev_addr.offset + 4, 4}) == uint32_t(kList >> 32));
  CHECK(w.fw(fl, Fl::current_dev_addr) == uint32_t((kList + (256 - 32) * 4) & ~15ull));

  // Grow: current 64, then 32 more at 160..191; ready 32; reply delta 32, new 96, ready 32.
  FwCommand reply = fl.grow_request();
  CHECK(reply.type() == kccb::kFreelistGrowUpdate);
  CHECK(reply.get32(8) == fl.fw_address() && reply.get32(12) == 32 && reply.get32(16) == 96 && reply.get32(20) == 32);
  CHECK(fl.current_pages() == 64 && fl.ready_pages() == 32 && fl.block_count() == 2);
  bool grown = true;
  for (uint32_t i = 160; i < 192; ++i) grown &= w.entry(i) != 0 && pages.insert(w.entry(i)).second;
  CHECK(grown && w.entry(159) == 0);
  // Until max: 128, 160, ..., 256 pages in all; the next grow adds nothing.
  for (int i = 0; i < 5; ++i) (void)fl.grow_request();
  CHECK(fl.current_pages() + fl.ready_pages() == 256 && w.entry(0) != 0);
  reply = fl.grow_request();
  CHECK(reply.get32(12) == 0 && reply.get32(16) == 256 && fl.block_count() == 7);
  // Memory running out in a grow: delta 0, nothing changed but the ready pages handed over.
  PvrRogueFreeList small(w.bench.arena);
  {
    SharedPointer<PvrRogueBuffer> list2 = SharedPointer<PvrRogueBuffer>::make(w.bench.arena, w.bench.arena);
    CHECK(list2->create(4096, kBoPmFwProtect, true) == GpuStatus::Ok);
    CHECK(w.vm->map(list2, 0, kList + 0x30'0000, 4096, 0, w.bench.info, w.flusher) == GpuStatus::Ok);
  }
  FreeListArgs sa = list_args(16, 64, 16, 0);
  sa.gpu_address = kList + 0x30'0000;
  sa.id = 43;
  CHECK(small.create(w.bench.heap, *w.vm, sa) == GpuStatus::Ok && small.ready_pages() == 0 && small.current_pages() == 16);
  w.bench.arena.fail_after(0, true);
  reply = small.grow_request();
  w.bench.arena.clear_failures();
  CHECK(reply.get32(12) == 0 && reply.get32(16) == 16 && small.block_count() == 1);

  // Reconstruction: the list rewritten from every block; the firmware's stack top from its own current_pages; counts zeroed; the HWRT data that use
  // the list as local reset.
  std::vector<uint32_t> before(256);
  for (uint32_t i = 0; i < 256; ++i) before[i] = w.entry(i);
  for (uint32_t i = 0; i < 256; ++i) CHECK(w.list->write32(uint64_t{i} * 4, 0));
  PvrRogueFwObject hwrt;
  CHECK(w.bench.heap.allocate(fwif::RogueFwifHwrtdata::kSize, false, hwrt) == FwMemoryError::None);
  hwrt.write32(fwif::RogueFwifHwrtdata::hwrt_data_flags.offset, 0x7);
  hwrt.write32(fwif::RogueFwifHwrtdata::state.offset, 3);
  CHECK(fl.add_hwrt(&hwrt));
  w.bench.firmware.fw_write32(fl.fw_address(), Fl::current_pages.offset, 100);
  w.bench.firmware.fw_write32(fl.fw_address(), Fl::allocated_page_count.offset, 7);
  w.bench.firmware.fw_write32(fl.fw_address(), Fl::allocated_mmu_page_count.offset, 8);
  const uint32_t ready = fl.ready_pages();
  fl.reconstruct();
  bool rebuilt = true;
  for (uint32_t i = 0; i < 256; ++i) rebuilt &= w.entry(i) == before[i];
  CHECK(rebuilt);
  CHECK(fl.current_pages() == 256 - ready && fl.ready_pages() == ready);
  CHECK(w.fw(fl, Fl::current_stack_top) == 99 && w.fw(fl, Fl::allocated_page_count) == 0 && w.fw(fl, Fl::allocated_mmu_page_count) == 0);
  CHECK(w.bench.firmware.fw_read32(hwrt.fw_address(), fwif::RogueFwifHwrtdata::state.offset) == kRtDataStateHwr);
  CHECK(w.bench.firmware.fw_read32(hwrt.fw_address(), fwif::RogueFwifHwrtdata::hwrt_data_flags.offset) == 0x3);
  fl.remove_hwrt(&hwrt);
  hwrt.write32(fwif::RogueFwifHwrtdata::state.offset, 3);
  fl.reconstruct();
  CHECK(w.bench.firmware.fw_read32(hwrt.fw_address(), fwif::RogueFwifHwrtdata::state.offset) == 3);   // no longer registered
  hwrt.release();
  // The reconstruction reply.
  const uint32_t ids[] = {42, 43};
  FwCommand update = make_freelists_reconstruction_update(ArrayView<const uint32_t>(ids));
  CHECK(update.type() == kccb::kFreelistsReconstructionUpdate && update.get32(8) == 2 && update.get32(12) == 42 && update.get32(16) == 43);
  std::vector<uint32_t> many(30, 5);
  CHECK(make_freelists_reconstruction_update(ArrayView<const uint32_t>(many.data(), many.size())).get32(8) == 18);

  // Hard reset: the firmware object written again from the host state.
  w.bench.firmware.fw_write32(fl.fw_address(), Fl::max_pages.offset, 0);
  fl.write_object();
  CHECK(w.fw(fl, Fl::max_pages) == 256 && w.fw(fl, Fl::current_pages) == fl.current_pages());

  // Cleanup: CLEANUP_BUSY, then the FWCCB drained (a grow request was waiting), then the second try.
  CountingDrain drain;
  std::vector<uint8_t> id(4);
  const uint32_t id42 = 42;
  memcpy(id.data(), &id42, 4);
  CHECK(w.bench.firmware.push_fwccb(fwccb::kFreelistGrow, id));
  w.bench.firmware.cleanup_busy = 1;
  const size_t commands = w.bench.firmware.commands.size();
  CHECK(fl.cleanup(w.bench.runtime, drain) == GpuStatus::Ok);
  CHECK(drain.types.size() == 1 && drain.types[0] == fwccb::kFreelistGrow);
  CHECK(w.bench.firmware.commands.size() == commands + 2);
  const auto& c = w.bench.firmware.commands.back();
  CHECK(c.type == kccb::kCleanup && le32(c.bytes.data() + 8) == 2 && le32(c.bytes.data() + 12) == fl.fw_address());
  w.bench.firmware.cleanup_busy = 2;
  CHECK(small.cleanup(w.bench.runtime, drain) == GpuStatus::Busy);
  w.bench.firmware.cleanup_busy = 0;
  CHECK(small.cleanup(w.bench.runtime, drain) == GpuStatus::Ok);
  const uint32_t objects = w.bench.heap.object_count();
  fl.release();
  small.release();
  CHECK(w.bench.heap.object_count() == objects - 2 && !fl.ready());

  // Memory running out at creation: the firmware object, then the pages.
  for (uint32_t n = 0; n < 3; ++n) {
    PvrRogueFreeList f(w.bench.arena);
    w.bench.arena.fail_after(n, true);
    CHECK(f.create(w.bench.heap, *w.vm, list_args(64, 256, 32, 50)) == GpuStatus::NoMemory);
    w.bench.arena.clear_failures();
    CHECK(!f.ready() && w.bench.heap.object_count() == objects - 2);
  }
  CHECK(w.bench.firmware.violations().empty());
}

FwCommand fwccb_command(uint32_t type, std::initializer_list<uint32_t> words) {
  FwCommand c(type);
  uint32_t offset = FwCommand::kPayload;
  for (uint32_t w : words) {
    c.set32(offset, w);
    offset += 4;
  }
  return c;
}

void test_registry() {
  World w;
  CHECK(w.ok);
  PvrRogueFreeListRegistry reg(w.bench.arena);
  const uint32_t a = reg.allocate_id(), b = reg.allocate_id();
  CHECK(a == 1 && b == 2);
  SharedPointer<PvrRogueFreeList> fl = SharedPointer<PvrRogueFreeList>::make(w.bench.arena, w.bench.arena);
  CHECK(!reg.add(fl));   // not created
  FreeListArgs args = list_args(64, 256, 32, 50);
  args.id = a;
  CHECK(fl->create(w.bench.heap, *w.vm, args) == GpuStatus::Ok);
  CHECK(reg.add(fl) && !reg.add(fl) && reg.count() == 1 && reg.find(a).get() == fl.get() && !reg.find(b));
  CHECK(reg.allocate_id() == 3);
  // An ID in use is skipped when the counter comes round to it.
  Recorder kccb;
  // FREELIST_GROW for the list, for an unknown one, and with the KCCB refusing.
  CHECK(reg.on_grow(fwccb_command(fwccb::kFreelistGrow, {a}), kccb) && kccb.sent.size() == 1);
  CHECK(kccb.sent[0].type() == kccb::kFreelistGrowUpdate && kccb.sent[0].get32(8) == fl->fw_address() && kccb.sent[0].get32(12) == 32);
  CHECK(!reg.on_grow(fwccb_command(fwccb::kFreelistGrow, {77}), kccb) && kccb.sent.size() == 1);
  kccb.result = FwStatus::Busy;
  CHECK(!reg.on_grow(fwccb_command(fwccb::kFreelistGrow, {a}), kccb));
  kccb.result = FwStatus::Ok;
  // FREELISTS_RECONSTRUCTION: count, hwr_counter, IDs; unknown IDs left out of the reply; a count above the array clamped.
  kccb.sent.clear();
  CHECK(reg.on_reconstruct(fwccb_command(fwccb::kFreelistsReconstruction, {3, 9, 77, a, 78}), kccb) && kccb.sent.size() == 1);
  CHECK(kccb.sent[0].type() == kccb::kFreelistsReconstructionUpdate && kccb.sent[0].get32(8) == 1 && kccb.sent[0].get32(12) == a);
  CHECK(reg.on_reconstruct(fwccb_command(fwccb::kFreelistsReconstruction, {0xFFFFFFFF, 1}), kccb) && kccb.sent.back().get32(8) == 0);
  CHECK(reg.on_reconstruct(fwccb_command(fwccb::kFreelistsReconstruction, {0, 1}), kccb) && kccb.sent.back().get32(8) == 0);
  // write_objects (hard reset).
  w.bench.firmware.fw_write32(fl->fw_address(), Fl::max_pages.offset, 0);
  reg.write_objects();
  CHECK(w.fw(*fl, Fl::max_pages) == 256);
  // Out of memory when adding.
  SharedPointer<PvrRogueFreeList> second = SharedPointer<PvrRogueFreeList>::make(w.bench.arena, w.bench.arena);
  {
    SharedPointer<PvrRogueBuffer> list2 = SharedPointer<PvrRogueBuffer>::make(w.bench.arena, w.bench.arena);
    CHECK(list2->create(4096, kBoPmFwProtect, true) == GpuStatus::Ok);
    CHECK(w.vm->map(list2, 0, kList + 0x30'0000, 4096, 0, w.bench.info, w.flusher) == GpuStatus::Ok);
  }
  FreeListArgs sa = list_args(16, 64, 16, 0);
  sa.gpu_address = kList + 0x30'0000;
  sa.id = a;
  CHECK(second->create(w.bench.heap, *w.vm, sa) == GpuStatus::Ok && !reg.add(second));   // the ID is taken
  second->release();
  sa.id = reg.allocate_id();
  CHECK(second->create(w.bench.heap, *w.vm, sa) == GpuStatus::Ok);
  CHECK(reg.add(second) && reg.count() == 2);
  const uint32_t refs = fl.use_count();
  reg.remove(fl.get());
  CHECK(reg.count() == 1 && fl.use_count() == refs - 1 && !reg.find(a));
  reg.remove(fl.get());   // (not there: nothing happens)
  reg.remove(second.get());
  CHECK(reg.count() == 0);
  second->release();
  fl->release();
  CHECK(w.bench.firmware.violations().empty());
}

void test_layout() {
  uint64_t v = 0;
  CHECK(!multisample_control(0, false, &v) && !multisample_control(16, false, &v));
  CHECK(multisample_control(1, false, &v) && v == 0x88);
  CHECK(multisample_control(2, false, &v) && v == ((uint64_t{0xCC}) | (uint64_t{0x44} << 8)));
  CHECK(multisample_control(3, false, &v) && v == 0x44CC);   // the 2-sample set
  CHECK(multisample_control(4, false, &v) && v == (0x26ull | 0x6Eull << 8 | 0xA2ull << 16 | 0xEAull << 24));
  uint64_t flipped = 0;
  CHECK(multisample_control(4, true, &flipped) && flipped == (0xE6ull | 0xAEull << 8 | 0x62ull << 16 | 0x2Aull << 24));
  CHECK(multisample_control(8, false, &v) && (v & 0xFF) == 0x59 && ((v >> 56) & 0xFF) == 0x1F);
  CHECK(multisample_control(15, false, &v) && (v & 0xFF) == 0x59);
  CHECK(multisample_control(1, true, &flipped) && flipped == 0x88);   // (16 - 8) & 15 = 8

  PvrRogueDeviceInfo info;
  HwrtLayout l;
  HwrtLayoutArgs a{1920, 1080, 4, 1};
  CHECK(!hwrt_layout(info, a, &l));   // no tile size
  info.set(Feature::TileSizeX, 32);
  info.set(Feature::TileSizeY, 32);
  CHECK(!hwrt_layout(info, a, &l));   // no ISP_SAMPLES_PER_PIXEL
  info.set(Feature::IspSamplesPerPixel, 1);
  CHECK(hwrt_layout(info, a, &l));
  // 1920 / 32 = 60 tiles, 1080 / 32 = 34 (33.75 up). Macrotiles: round_up(ceil(60 / 4) = 15, 4) = 16; y: ceil(34 / 4) = 9 -> 12.
  CHECK(l.tiles_x == 60 && l.tiles_y == 34 && l.mtile_x[0] == 16 && l.mtile_x[1] == 32 && l.mtile_x[2] == 48 && l.mtile_y[0] == 12 &&
        l.mtile_y[2] == 36);
  CHECK(l.tile_max_x == 59 && l.tile_max_y == 33 && l.te_screen == (59u | 33u << 12) && l.screen_pixel_max == (1919u | 1079u << 16));
  CHECK(l.te_mtile1 == (16u << 18 | 32u << 9 | 48u) && l.te_mtile2 == (12u << 18 | 24u << 9 | 36u) && l.mtile_stride == 16 * 12);
  // ISP_SAMPLES_PER_PIXEL 1, 4 samples: x and y doubled; TE_AA Y and X.
  CHECK(l.isp_mtile_size == (32u << 16 | 24u) && l.teaa == (1u << 2 | 1u << 1));
  // Simple parameter format 2, 16x16 tiles.
  PvrRogueDeviceInfo xe;
  xe.set(Feature::TileSizeX, 16);
  xe.set(Feature::TileSizeY, 16);
  xe.set(Feature::SimpleParameterFormatVersion, 2);
  xe.set(Feature::IspSamplesPerPixel, 2);
  HwrtLayoutArgs b{1000, 600, 8, 2};
  CHECK(hwrt_layout(xe, b, &l));
  // 63 x 38 tiles; mtile ceil(63 / 8) * 2 = 16, ceil(38 / 8) * 2 = 10; tile_max 63 and 37.
  CHECK(l.tiles_x == 63 && l.tiles_y == 38 && l.mtile_x[0] == 16 && l.mtile_y[0] == 10 && l.mtile_x[1] == 0 && l.mtile_y[2] == 0);
  CHECK(l.tile_max_x == 63 && l.tile_max_y == 37);
  // spp 2, 8 samples: x doubled at 8, y at >= 4; TE_AA X2, Y, X.
  CHECK(l.isp_mtile_size == (32u << 16 | 20u) && l.teaa == (1u << 0 | 1u << 2 | 1u << 1));
  xe.set(Feature::SimpleParameterFormatVersion, 3);
  CHECK(!hwrt_layout(xe, b, &l));
  xe.set(Feature::SimpleParameterFormatVersion, 2);
  xe.set(Feature::IspSamplesPerPixel, 4);
  b.samples = 2;
  CHECK(hwrt_layout(xe, b, &l) && l.isp_mtile_size == (16u << 16 | 10u) && l.teaa == 1u);
  b.samples = 8;
  CHECK(hwrt_layout(xe, b, &l) && l.isp_mtile_size == (16u << 16 | 20u) && l.teaa == (1u | 1u << 3 | 1u << 2));
  xe.set(Feature::IspSamplesPerPixel, 3);
  CHECK(!hwrt_layout(xe, b, &l));
  // Sizes outside the register fields, zero sizes.
  xe.set(Feature::IspSamplesPerPixel, 1);
  CHECK(!hwrt_layout(xe, HwrtLayoutArgs{0, 600, 1, 1}, &l) && !hwrt_layout(xe, HwrtLayoutArgs{1000, 600, 1, 0}, &l));
  CHECK(!hwrt_layout(xe, HwrtLayoutArgs{40000, 600, 1, 1}, &l) && !hwrt_layout(xe, HwrtLayoutArgs{1000, 600, 0, 1}, &l));
  CHECK(!hwrt_layout(xe, HwrtLayoutArgs{16384, 600, 1, 1}, &l));   // 1024 tiles: TE_SCREEN XMAX has 9 bits
}

void test_hwrt_set() {
  World w;
  CHECK(w.ok);
  w.bench.info.set(Feature::TileSizeX, 32);
  w.bench.info.set(Feature::TileSizeY, 32);
  w.bench.info.set(Feature::IspSamplesPerPixel, 1);
  SharedPointer<PvrRogueFreeList> local = SharedPointer<PvrRogueFreeList>::make(w.bench.arena, w.bench.arena);
  CHECK(local->create(w.bench.heap, *w.vm, list_args(64, 256, 32, 0)) == GpuStatus::Ok);   // threshold 0: no ready pages
  HwrtArgs args;
  args.geom = {0x80'0020'0000ull, 0x1000, 0x40, 0x80'0030'0000ull, 0x80'0040'0000ull};
  args.rt[0] = {0x80'0050'0000ull, 0x80'0060'0000ull, 0x80'0070'0000ull};
  args.rt[1] = {0x80'0051'0000ull, 0x80'0061'0000ull, 0x80'0071'0000ull};
  args.free_lists[0] = local;
  args.layout = {800, 600, 4, 3};
  args.isp_merge_lower_x = 0x3F000000;
  args.isp_merge_scale_y = 0x40000000;
  args.region_header_size = 0x2000;
  {
    PvrRogueHwrtSet set;
    HwrtArgs no_local = args;
    no_local.free_lists[0].reset();
    CHECK(set.create(w.bench.heap, w.bench.info, no_local) == GpuStatus::Invalid);
    HwrtArgs bad = args;
    bad.layout.samples = 0;
    CHECK(set.create(w.bench.heap, w.bench.info, bad) == GpuStatus::Invalid);
    // A local list below the minimum (50 pages).
    SharedPointer<PvrRogueFreeList> tiny = SharedPointer<PvrRogueFreeList>::make(w.bench.arena, w.bench.arena);
    SharedPointer<PvrRogueBuffer> list2 = SharedPointer<PvrRogueBuffer>::make(w.bench.arena, w.bench.arena);
    CHECK(list2->create(4096, kBoPmFwProtect, true) == GpuStatus::Ok);
    CHECK(w.vm->map(list2, 0, kList + 0x40'0000, 4096, 0, w.bench.info, w.flusher) == GpuStatus::Ok);
    FreeListArgs ta = list_args(48, 64, 16, 0);
    ta.gpu_address = kList + 0x40'0000;
    CHECK(tiny->create(w.bench.heap, *w.vm, ta) == GpuStatus::Ok);
    bad = args;
    bad.free_lists[0] = tiny;
    CHECK(set.create(w.bench.heap, w.bench.info, bad) == GpuStatus::Invalid);
    tiny->release();
    CHECK(!set.ready());
  }
  const uint32_t baseline = w.bench.heap.object_count();
  const uint32_t lrefs = local.use_count();   // this test's own references (local, args)
  PvrRogueHwrtSet set;
  CHECK(set.create(w.bench.heap, w.bench.info, args) == GpuStatus::Ok);
  CHECK(w.bench.heap.object_count() == baseline + 1 + 2 * 3);   // the common object, and per RT data its object and the two layer arrays
  auto fr = [&](uint32_t fw, fwif::Member m) { return w.bench.firmware.fw_read32(fw, m.offset); };
  using C = fwif::RogueFwifHwrtdataCommon;
  using D = fwif::RogueFwifHwrtdata;
  const uint32_t c = set.common().fw_address();
  const HwrtLayout& l = set.layout();
  CHECK(fr(c, C::screen_pixel_max) == (799u | 599u << 16) && fr(c, C::te_screen) == l.te_screen && fr(c, C::teaa) == l.teaa);
  CHECK(fr(c, C::te_mtile1) == l.te_mtile1 && fr(c, C::te_mtile2) == l.te_mtile2 && fr(c, C::mtile_stride) == l.mtile_stride);
  CHECK(fr(c, C::isp_mtile_size) == l.isp_mtile_size && fr(c, C::multi_sample_ctl) == uint32_t(l.multi_sample_ctl));
  CHECK(fr(c, {C::flipped_multi_sample_ctl.offset + 4, 4}) == uint32_t(l.flipped_multi_sample_ctl >> 32));
  CHECK(fr(c, C::tpc_stride) == 0x40 && fr(c, C::tpc_size) == 0x1000 && fr(c, C::isp_merge_lower_x) == 0x3F000000 &&
        fr(c, C::isp_merge_scale_y) == 0x40000000 && fr(c, C::rgn_header_size) == 0x2000 && fr(c, C::geom_caches_need_zeroing) == 0);
  bool rts = true;
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t d = set.rt_data_fw_address(i);
    rts &= fr(d, D::hwrt_data_common_fw_addr) == c && fr(d, D::freelists_fw_addr) == local->fw_address() &&
           fr(d, {D::freelists_fw_addr.offset + 4, 4}) == 0;
    rts &= fr(d, D::tail_ptrs_dev_addr) == 0x0020'0000 && fr(d, D::vheap_table_dev_addr) == 0x0030'0000 && fr(d, D::rtc_dev_addr) == 0x0040'0000;
    rts &= fr(d, D::pm_mlist_dev_addr) == uint32_t(args.rt[i].pm_mlist_dev_addr) && fr(d, D::macrotile_array_dev_addr) == uint32_t(args.rt[i].macrotile_array_dev_addr);
    rts &= fr(d, D::rgn_header_dev_addr) == uint32_t(args.rt[i].region_header_dev_addr);
    const uint32_t rta = D::rta_ctl.offset;
    rts &= fr(d, {rta + fwif::RogueFwifRtaCtl::max_rts.offset, 4}) == 3;
    rts &= fr(d, {rta + fwif::RogueFwifRtaCtl::valid_render_targets_fw_addr.offset, 4}) != 0 &&
           fr(d, {rta + fwif::RogueFwifRtaCtl::rta_num_partial_renders_fw_addr.offset, 4}) != 0;
    rts &= set.cleanup_state_fw_address(i) == d + D::cleanup_state.offset;
  }
  CHECK(rts);
  // A reconstruction of the local list resets both RT data.
  local->reconstruct();
  CHECK(fr(set.rt_data_fw_address(0), D::state) == kRtDataStateHwr && fr(set.rt_data_fw_address(1), D::state) == kRtDataStateHwr);
  // write_objects() (hard reset) puts the creation values back.
  set.write_objects();
  CHECK(fr(set.rt_data_fw_address(0), D::state) == 0 && fr(c, C::tpc_size) == 0x1000);
  // Cleanup: busy once.
  w.bench.firmware.cleanup_busy = 1;
  const size_t commands = w.bench.firmware.commands.size();
  CHECK(set.cleanup(w.bench.runtime) == GpuStatus::Busy && set.cleanup(w.bench.runtime) == GpuStatus::Ok);
  CHECK(w.bench.firmware.commands.size() == commands + 3 && le32(w.bench.firmware.commands.back().bytes.data() + 8) == 1);
  CHECK(local.use_count() == lrefs + 1);
  set.release();
  CHECK(local.use_count() == lrefs && w.bench.heap.object_count() == baseline);
  local->reconstruct();   // the set is no longer registered (nothing touched)
  // One layer: no arrays; memory running out at every object.
  args.layout.layers = 1;
  for (uint32_t n = 0; n < 3; ++n) {
    PvrRogueHwrtSet s;
    w.bench.arena.fail_after(n, true);
    CHECK(s.create(w.bench.heap, w.bench.info, args) == GpuStatus::NoMemory);
    w.bench.arena.clear_failures();
    CHECK(!s.ready() && w.bench.heap.object_count() == baseline && local.use_count() == lrefs);
  }
  PvrRogueHwrtSet one;
  CHECK(one.create(w.bench.heap, w.bench.info, args) == GpuStatus::Ok && w.bench.heap.object_count() == baseline + 3);
  CHECK(fr(one.rt_data_fw_address(0), {D::rta_ctl.offset + fwif::RogueFwifRtaCtl::valid_render_targets_fw_addr.offset, 4}) == 0);
  one.release();
  local->release();
  CHECK(w.bench.firmware.violations().empty());
}

}  // namespace

int main() {
  test_rules();
  test_free_list();
  test_registry();
  test_layout();
  test_hwrt_set();
  if (g_failed) {
    printf("PvrRogueFreeListTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueFreeListTest: all passed\n");
  return 0;
}
