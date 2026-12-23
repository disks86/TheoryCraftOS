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

// Vc4DisplayChannel against a register model of the HVS window: committing a frame (docs/Hardware/Broadcom/Vc4Display.md 10.5: entries in display-list
// SRAM in z order, the END word, LBM and UPM allocations written into the entries, background, underrun mask, head write), flip completion and the
// freeing of the old list, every allocation failure leaving nothing behind, asynchronous updates and page flips (10.6) with their exact writes, and the
// fence-ordered flip queue.
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;
using table::Format;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t fx(uint32_t pixels) { return pixels << 16; }

struct HvsModel {
  RegisterModel regs;
  explicit HvsModel(const ChipInfo& chip) : regs("hvs", chip.hvs_window_bytes) {
    if (chip.generation != Generation::Gen6) {
      regs.define(reg::kScalerDispstat).write_one_to_clear();
      for (uint32_t x = 0; x < kFifoCount; ++x) regs.define(reg::scaler_dispstatx(x)).reset_value(reg::kScalerDispstatxEmpty);
    } else {
      regs.define(reg::kScaler6CxmSize).reset_value(8192).read_only();
    }
  }
};

struct Rig {
  const ChipInfo& chip;
  HvsModel model;
  Hvs hvs;
  std::unique_ptr<ChannelLists> lists;
  explicit Rig(Chip which) : chip(chip_info(which)), model(chip), hvs(model.regs, chip), lists(std::make_unique<ChannelLists>(hvs)) {
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    model.regs.clear_log();
  }
  uint32_t sram(uint32_t word) { return model.regs.peek(chip.dlist_offset + word * 4); }
  uint32_t sram_offset(uint32_t word) const { return chip.dlist_offset + word * 4; }
};

PlaneState rgb(Format format, uint32_t w, uint32_t h, uint32_t cpp, uint64_t address, int32_t x = 0, int32_t y = 0) {
  PlaneState s;
  s.format = format;
  s.fb_width = w;
  s.fb_height = h;
  s.pitch[0] = w * cpp;
  s.address[0] = address;
  s.src_w = fx(w);
  s.src_h = fx(h);
  s.crtc_x = x;
  s.crtc_y = y;
  s.crtc_w = w;
  s.crtc_h = h;
  return s;
}

PlaneState nv12_scaled() {
  PlaneState s;
  s.format = Format::Nv12;
  s.fb_width = 1920;
  s.fb_height = 1080;
  s.address[0] = 0x40000000;
  s.address[1] = 0x40200000;
  s.pitch[0] = s.pitch[1] = 1920;
  s.src_w = fx(1920);
  s.src_h = fx(1080);
  s.crtc_w = 960;
  s.crtc_h = 540;
  return s;
}

PlanePlan plan(const ChipInfo& chip, const PlaneState& state) {
  PlanePlan p;
  CrtcGeometry g;
  g.hdisplay = 1920;
  g.vdisplay = 1080;
  CHECK(plan_plane(chip, PlaneRules::Downstream, state, g, p) == PlaneError::Ok);
  return p;
}

void gen4_commit_and_flip() {
  Rig r(Chip::Bcm2835);
  const PlanePlan planes[2] = {plan(r.chip, rgb(Format::Xrgb8888, 1920, 1080, 4, 0x40000000)),
                               plan(r.chip, rgb(Format::Argb8888, 64, 64, 4, 0x41000000, 10, 10))};
  // Channel 1 runs, with its underrun interrupt enabled.
  r.model.regs.poke(reg::scaler_dispctrlx(1), reg::kScalerDispctrlxEnable);
  r.model.regs.poke(reg::kScalerDispctrl, r.model.regs.peek(reg::kScalerDispctrl) | reg::scaler_dispctrl_dspeislur(1));
  CHECK(r.lists->commit(1, planes, 1920, 1080) == CommitStatus::Ok);
  // The kernel takes words 32..42: the list starts at 43, two 7-word entries, END at 57.
  CHECK(r.lists->pending_head(1) == 43 && r.lists->flip_pending(1) && !r.lists->has_live(1));
  PlaneEntry e0, e1;
  KernelWords k;
  k.default_kernel = 32;
  CHECK(build_entry(r.chip, k, planes[0], e0) && build_entry(r.chip, k, planes[1], e1));
  for (uint32_t i = 0; i < 7; ++i) CHECK(r.sram(43 + i) == e0.words[i] && r.sram(50 + i) == e1.words[i]);
  CHECK(r.sram(57) == 0x80000000u);
  CHECK(r.model.regs.peek(reg::scaler_displistx(1)) == 43);
  CHECK(r.model.regs.peek(reg::scaler_dispbkgndx(1)) & reg::kScalerDispbkgndFill);
  CHECK((r.model.regs.peek(reg::kScalerDispctrl) & reg::scaler_dispctrl_dspeislur(1)) == 0);   // masked
  // The mask comes before the head write (10.5 steps 5 and 6).
  const std::vector<W> writes = r.model.regs.writes();
  size_t mask_at = writes.size(), head_at = writes.size();
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == reg::kScalerDispctrl && mask_at == writes.size()) mask_at = i;
    if (writes[i].offset == reg::scaler_displistx(1)) head_at = i;
  }
  CHECK(mask_at < head_at && head_at < writes.size());

  // Not yet: DISPLACT still shows the old list.
  CHECK(!r.lists->complete_flip(1) && r.lists->flip_pending(1));
  CHECK(r.lists->commit(1, planes, 1920, 1080) == CommitStatus::Busy);
  r.model.regs.clear_log();
  r.model.regs.poke(reg::scaler_displactx(1), 43);
  CHECK(r.lists->complete_flip(1) && r.lists->has_live(1) && r.lists->live_head(1) == 43 && r.lists->live_planes(1) == 2);
  CHECK(r.model.regs.writes_to(reg::kScalerDispstat).size() == 1 && r.model.regs.writes_to(reg::kScalerDispstat)[0] == reg::scaler_dispstat_euflow(1));
  CHECK(r.model.regs.peek(reg::kScalerDispctrl) & reg::scaler_dispctrl_dspeislur(1));
  CHECK(!r.lists->complete_flip(1));

  // A second frame with one plane: the old list stays until the flip completes.
  CHECK(r.lists->commit(1, ArrayView<const PlanePlan>(&planes[1], 1), 1920, 1080) == CommitStatus::Ok);
  CHECK(r.lists->pending_head(1) == 58 && r.hvs.dlist().allocation_count() == 3);
  r.model.regs.poke(reg::scaler_displactx(1), 58);
  CHECK(r.lists->complete_flip(1) && r.hvs.dlist().allocation_count() == 2 && r.lists->live_planes(1) == 1);
  // A channel that does not run takes the list at once.
  CHECK(r.lists->commit(0, planes, 1920, 1080) == CommitStatus::Ok && r.lists->has_live(0) && !r.lists->flip_pending(0));
  CHECK(r.model.regs.peek(reg::scaler_displistx(0)) == r.lists->live_head(0));
  r.lists->release(1);
  r.lists->release(0);
  CHECK(r.hvs.dlist().allocation_count() == 1 && !r.lists->has_live(0) && !r.lists->has_live(1));
  CHECK(r.lists->commit(3, planes, 1920, 1080) == CommitStatus::BadFifo);
  // An empty frame is just END.
  CHECK(r.lists->commit(2, ArrayView<const PlanePlan>(), 1920, 1080) == CommitStatus::Ok && r.sram(r.lists->live_head(2)) == 0x80000000u);
  r.lists->release(2);
  CHECK(r.model.regs.violations().empty());
  for (uint32_t s = 0; s <= static_cast<uint32_t>(CommitStatus::OutOfDlistMemory); ++s) CHECK(commit_status_name(static_cast<CommitStatus>(s))[0] != 'u');
}

void gen4_lbm_and_failures() {
  Rig r(Chip::Bcm2835);
  const PlanePlan scaled = plan(r.chip, nv12_scaled());
  CHECK(scaled.lbm_size == 7680);
  // A first LBM allocation so that the plane's start is not 0 (GEN4 aligns to 32 words).
  const Optional<uint32_t> first = r.hvs.lbm().allocate(32);
  CHECK(first && *first == 0);
  const uint32_t lbm_free = r.hvs.lbm().free_units();
  CHECK(r.lists->commit(2, ArrayView<const PlanePlan>(&scaled, 1), 1920, 1080) == CommitStatus::Ok);
  const PlaneEntry* live = r.lists->live_entry(2, 0);
  CHECK(live && live->lbm == 14 && r.sram(r.lists->live_head(2) + 14) == 32 && r.hvs.lbm().free_units() == lbm_free - 7680);
  r.lists->release(2);
  CHECK(r.hvs.lbm().free_units() == lbm_free && r.hvs.dlist().allocation_count() == 1);

  // Out of LBM: nothing allocated, nothing written.
  const Optional<uint32_t> rest = r.hvs.lbm().allocate(r.hvs.lbm().free_units() - 32);
  CHECK(rest.has_value());
  r.model.regs.clear_log();
  const PlanePlan two[2] = {plan(r.chip, rgb(Format::Xrgb8888, 64, 64, 4, 0x40000000)), scaled};
  CHECK(r.lists->commit(2, two, 1920, 1080) == CommitStatus::OutOfLbm);
  CHECK(r.model.regs.writes().empty() && r.hvs.dlist().allocation_count() == 1 && !r.lists->has_live(2) && !r.lists->flip_pending(2));
  CHECK(r.hvs.lbm().release(*rest));

  // Out of display-list memory: the LBM taken for the plane is given back.
  const uint32_t dlist_free = r.hvs.dlist().free_words();
  const Optional<uint32_t> fill = r.hvs.dlist().allocate(dlist_free - 10);
  CHECK(fill.has_value());
  const uint32_t lbm_before = r.hvs.lbm().free_units();
  CHECK(r.lists->commit(2, two, 1920, 1080) == CommitStatus::OutOfDlistMemory);
  CHECK(r.hvs.lbm().free_units() == lbm_before && r.model.regs.writes().empty());
  CHECK(r.hvs.dlist().release(*fill));

  // Too many planes: 33 visible planes, nothing kept.
  std::vector<PlanePlan> many(33, two[0]);
  CHECK(r.lists->commit(2, ArrayView<const PlanePlan>(many.data(), many.size()), 1920, 1080) == CommitStatus::TooManyPlanes);
  CHECK(r.hvs.lbm().free_units() == lbm_before && r.hvs.dlist().allocation_count() == 1);
  // Invisible plans are left out, so they do not count.
  PlanePlan hidden;
  std::vector<PlanePlan> with_hidden(40, hidden);
  with_hidden[0] = two[0];
  CHECK(r.lists->commit(2, ArrayView<const PlanePlan>(with_hidden.data(), with_hidden.size()), 1920, 1080) == CommitStatus::Ok);
  CHECK(r.lists->live_planes(2) == 1);
  r.lists->release(2);
}

void gen6_commit() {
  Rig r(Chip::Bcm2712C0);
  // Take UPM space and a handle first, so the plane gets base 1 and handle 2.
  const Optional<uint32_t> upm0 = r.hvs.upm().allocate(256);
  const Optional<uint32_t> handle0 = r.hvs.upm().take_handle();
  CHECK(upm0 && *upm0 == 0 && handle0 && *handle0 == 1);
  const PlanePlan opaque = plan(r.chip, rgb(Format::Xrgb8888, 1920, 1080, 4, 0x123456000ull));
  CHECK(r.lists->commit(0, ArrayView<const PlanePlan>(&opaque, 1), 1920, 1080) == CommitStatus::Ok);
  const uint32_t head = r.lists->live_head(0);
  CHECK(head < kGen6HeadLimit && (r.model.regs.peek(reg::scaler6_dispx_lptrs(false, 0)) & 0xfff) == head);
  // PTR0: UPM_BASE 1, UPM_HANDLE 1 (handle 2), BUFF_SIZE 0, UPPER_ADDR 1; PTR1 the low bits; the entry's trailing END, then the list's END.
  CHECK(r.sram(head + 5) == ((1u << 16) | (1u << 10) | 1u) && r.sram(head + 6) == 0x23456000u);
  CHECK(r.sram(head + 8) == 0x80000000u && r.sram(head + 9) == 0x80000000u);
  CHECK(r.hvs.upm().handles_in_use() == 2);
  // An opaque full-screen bottom plane needs no background.
  CHECK((r.model.regs.peek(reg::scaler6_dispx_ctrl1(false, 0)) & reg::kScaler6DispxCtrl1Bgenb) == 0);
  r.lists->release(0);
  CHECK(r.hvs.upm().handles_in_use() == 1 && r.hvs.dlist().allocation_count() == 1);
  // A bottom plane with alpha, or not covering the screen, does.
  const PlanePlan alpha = plan(r.chip, rgb(Format::Argb8888, 1920, 1080, 4, 0x1000));
  CHECK(r.lists->commit(0, ArrayView<const PlanePlan>(&alpha, 1), 1920, 1080) == CommitStatus::Ok);
  CHECK(r.model.regs.peek(reg::scaler6_dispx_ctrl1(false, 0)) & reg::kScaler6DispxCtrl1Bgenb);
  r.lists->release(0);
  const PlanePlan small = plan(r.chip, rgb(Format::Xrgb8888, 64, 64, 4, 0x1000, 5, 5));
  CHECK(r.lists->commit(0, ArrayView<const PlanePlan>(&small, 1), 1920, 1080) == CommitStatus::Ok);
  CHECK(r.model.regs.peek(reg::scaler6_dispx_ctrl1(false, 0)) & reg::kScaler6DispxCtrl1Bgenb);
  r.lists->release(0);

  // Out of UPM handles: nothing leaks.
  std::vector<uint32_t> taken;
  while (Optional<uint32_t> h = r.hvs.upm().take_handle()) taken.push_back(*h);
  const uint32_t upm_free = r.hvs.upm().free_units();
  r.model.regs.clear_log();
  CHECK(r.lists->commit(0, ArrayView<const PlanePlan>(&opaque, 1), 1920, 1080) == CommitStatus::OutOfUpm);
  CHECK(r.hvs.upm().free_units() == upm_free && r.hvs.dlist().allocation_count() == 1 && r.model.regs.writes().empty());
  for (const uint32_t h : taken) CHECK(r.hvs.upm().give_handle(h));
  // Out of UPM space for the second pointer of an NV12 plane: the first pointer's allocation and handle are given back.
  PlaneState nv = nv12_scaled();
  nv.pitch[0] = nv.pitch[1] = 65536;
  const PlanePlan big = plan(r.chip, nv);
  const Optional<uint32_t> hog = r.hvs.upm().allocate((r.hvs.upm().free_units() - big.upm_bytes[0] / kUpmUnitBytes) * kUpmUnitBytes);
  CHECK(hog.has_value());
  const uint32_t handles = r.hvs.upm().handles_in_use(), free_units = r.hvs.upm().free_units();
  CHECK(r.lists->commit(0, ArrayView<const PlanePlan>(&big, 1), 1920, 1080) == CommitStatus::OutOfUpm);
  CHECK(r.hvs.upm().handles_in_use() == handles && r.hvs.upm().free_units() == free_units);
  CHECK(r.hvs.upm().release(*hog));

  // A running channel: the flip completes when DL.LACT shows the new head.
  r.model.regs.poke(reg::scaler6_dispx_ctrl0(false, 1), reg::kScaler6DispxCtrl0Enb);
  CHECK(r.lists->commit(1, ArrayView<const PlanePlan>(&opaque, 1), 1920, 1080) == CommitStatus::Ok && r.lists->flip_pending(1));
  CHECK(!r.lists->complete_flip(1));
  r.model.regs.poke(reg::scaler6_dispx_dl(false, 1), r.lists->pending_head(1));
  CHECK(r.lists->complete_flip(1) && r.lists->has_live(1));
  r.lists->release(1);
  CHECK(r.model.regs.violations().empty());
}

// The Raspberry Pi kernel's freeing rule (Vc4Display.Downstream.md section 5): old lists wait for the frame counter to pass their target.
void retire_after_frame() {
  Rig r(Chip::Bcm2835);
  r.lists = std::make_unique<ChannelLists>(r.hvs, RetireRule::AfterFrame);
  auto set_frame = [&](uint32_t n) {
    r.model.regs.poke(reg::kScalerDispstat1, (r.model.regs.peek(reg::kScalerDispstat1) & ~(63u << 12)) | (n << 12));
  };
  const PlanePlan p = plan(r.chip, rgb(Format::Xrgb8888, 1920, 1080, 4, 0x40000000));
  const ArrayView<const PlanePlan> one(&p, 1);
  r.model.regs.poke(reg::scaler_dispctrlx(1), reg::kScalerDispctrlxEnable);
  auto flip = [&]() {
    CHECK(r.lists->commit(1, one, 1920, 1080) == CommitStatus::Ok);
    r.model.regs.poke(reg::scaler_displactx(1), r.lists->pending_head(1));
    CHECK(r.lists->complete_flip(1));
  };
  flip();
  CHECK(r.lists->retired_lists(1) == 0);
  set_frame(5);
  flip();   // the first list waits for frame 6 to pass
  CHECK(r.lists->retired_lists(1) == 1 && r.hvs.dlist().allocation_count() == 3);
  CHECK(r.lists->end_of_frame(1) == 0);
  set_frame(6);
  CHECK(r.lists->end_of_frame(1) == 0 && r.lists->retired_lists(1) == 1);
  set_frame(7);
  CHECK(r.lists->end_of_frame(1) == 1 && r.lists->retired_lists(1) == 0 && r.hvs.dlist().allocation_count() == 2);
  // Across the wrap of the 6-bit counter: retired at 63, target 0, freed at 1, kept at 0.
  set_frame(63);
  flip();
  set_frame(0);
  CHECK(r.lists->end_of_frame(1) == 0);
  set_frame(1);
  CHECK(r.lists->end_of_frame(1) == 1);
  // Four lists waiting: the next commit waits too; one frame later all four go.
  set_frame(10);
  for (int i = 0; i < 4; ++i) flip();
  CHECK(r.lists->retired_lists(1) == 4 && r.lists->commit(1, one, 1920, 1080) == CommitStatus::Busy);
  set_frame(12);
  CHECK(r.lists->end_of_frame(1) == 4 && r.lists->commit(1, one, 1920, 1080) == CommitStatus::Ok);
  r.model.regs.poke(reg::scaler_displactx(1), r.lists->pending_head(1));
  CHECK(r.lists->complete_flip(1) && r.lists->retired_lists(1) == 1);
  // A stopped channel frees at once, at end of frame and at the flip.
  r.model.regs.poke(reg::scaler_dispctrlx(1), 0);
  CHECK(r.lists->end_of_frame(1) == 1 && r.lists->retired_lists(1) == 0);
  CHECK(r.lists->commit(1, one, 1920, 1080) == CommitStatus::Ok && r.lists->retired_lists(1) == 0 && r.hvs.dlist().allocation_count() == 2);
  // release() frees waiting lists too.
  r.model.regs.poke(reg::scaler_dispctrlx(1), reg::kScalerDispctrlxEnable);
  flip();
  CHECK(r.lists->retired_lists(1) == 1);
  r.lists->release(1);
  CHECK(r.lists->retired_lists(1) == 0 && r.hvs.dlist().allocation_count() == 1 && r.lists->end_of_frame(3) == 0);

  // The HVS end-of-frame interrupt: GEN4 enable bit 7 + 2x, status EOF(x) bit 8 + 8x, acknowledged with the channel's group.
  r.hvs.set_eof_interrupt(1, true);
  CHECK(r.model.regs.peek(reg::kScalerDispctrl) & (1u << 9));
  r.hvs.set_eof_interrupt(1, false);
  CHECK((r.model.regs.peek(reg::kScalerDispctrl) & (1u << 9)) == 0);
  r.model.regs.poke(reg::kScalerDispstat, 1u << 16);
  uint32_t eof = 0;
  CHECK(r.hvs.handle_interrupt(&eof) == 0 && eof == 2 && r.model.regs.peek(reg::kScalerDispstat) == 0);
  Rig g5(Chip::Bcm2711);
  g5.hvs.set_eof_interrupt(2, true);
  CHECK(g5.model.regs.peek(reg::kScalerDispctrl) & (1u << 15));

  // GEN6: a running channel switches its background at the end of frame, from the last commit's need.
  Rig g6(Chip::Bcm2712C0);
  g6.lists = std::make_unique<ChannelLists>(g6.hvs, RetireRule::AfterFrame);
  const uint32_t ctrl1 = reg::scaler6_dispx_ctrl1(false, 0);
  const PlanePlan opaque = plan(g6.chip, rgb(Format::Xrgb8888, 1920, 1080, 4, 0x1000));
  const PlanePlan alpha = plan(g6.chip, rgb(Format::Argb8888, 1920, 1080, 4, 0x1000));
  CHECK(g6.lists->commit(0, ArrayView<const PlanePlan>(&opaque, 1), 1920, 1080) == CommitStatus::Ok);   // stopped: at once
  CHECK((g6.model.regs.peek(ctrl1) & reg::kScaler6DispxCtrl1Bgenb) == 0);
  g6.model.regs.poke(reg::scaler6_dispx_ctrl0(false, 0), reg::kScaler6DispxCtrl0Enb);
  g6.model.regs.poke(reg::scaler6_dispx_status(false, 0), 20u << 16);
  CHECK(g6.lists->commit(0, ArrayView<const PlanePlan>(&alpha, 1), 1920, 1080) == CommitStatus::Ok);
  CHECK((g6.model.regs.peek(ctrl1) & reg::kScaler6DispxCtrl1Bgenb) == 0);
  g6.model.regs.poke(reg::scaler6_dispx_dl(false, 0), g6.lists->pending_head(0));
  CHECK(g6.lists->complete_flip(0) && g6.lists->retired_lists(0) == 1);
  CHECK(g6.lists->end_of_frame(0) == 0 && (g6.model.regs.peek(ctrl1) & reg::kScaler6DispxCtrl1Bgenb));
  g6.model.regs.poke(reg::scaler6_dispx_status(false, 0), 22u << 16);
  CHECK(g6.lists->end_of_frame(0) == 1);
  uint32_t none = 7;
  CHECK(g6.hvs.handle_interrupt(&none) == 0 && none == 0);
  g6.lists->release(0);
  CHECK(r.model.regs.violations().empty() && g6.model.regs.violations().empty());
}

void async_updates() {
  Rig r(Chip::Bcm2835);
  const PlanePlan base = plan(r.chip, rgb(Format::Argb8888, 64, 64, 4, 0x41000000, 10, 10));
  CHECK(r.lists->commit(0, ArrayView<const PlanePlan>(&base, 1), 1920, 1080) == CommitStatus::Ok);
  const uint32_t head = r.lists->live_head(0);
  r.model.regs.clear_log();
  // Moved and a new buffer: POS0, POS2, PTR0 in place, in that order.
  PlaneState moved = rgb(Format::Argb8888, 64, 64, 4, 0x42000000, 20, 30);
  const PlanePlan next = plan(r.chip, moved);
  CHECK(r.lists->async_update(0, 0, next) == AsyncStatus::Done);
  PlaneEntry expected;
  KernelWords k;
  k.default_kernel = 32;
  CHECK(build_entry(r.chip, k, next, expected));
  CHECK(r.model.regs.wrote_exactly({{r.sram_offset(head + 1), expected.words[1]}, {r.sram_offset(head + 2), expected.words[2]},
                                    {r.sram_offset(head + 4), 0x42000000}}));
  CHECK(r.lists->live_entry(0, 0)->words[1] == expected.words[1]);
  // A scaled plane needs more words: a normal commit.
  PlaneState scaled = moved;
  scaled.crtc_w = 128;
  CHECK(r.lists->async_update(0, 0, plan(r.chip, scaled)) == AsyncStatus::NeedsCommit);
  // A different format changes CTL0: a normal commit.
  PlaneState other = moved;
  other.format = Format::Abgr8888;
  CHECK(r.lists->async_update(0, 0, plan(r.chip, other)) == AsyncStatus::NeedsCommit);
  CHECK(r.lists->async_update(0, 1, next) == AsyncStatus::NoPlane && r.lists->async_update(1, 0, next) == AsyncStatus::NoPlane);

  // Page flip with a source offset: the pointer keeps it (the Raspberry Pi kernel's correction).
  PlaneState cropped = rgb(Format::Xrgb8888, 64, 64, 4, 0x43000000);
  cropped.src_x = fx(8);
  cropped.src_w = fx(56);
  cropped.crtc_w = 56;
  const PlanePlan crop = plan(r.chip, cropped);
  CHECK(crop.source_offset == 32);
  r.lists->release(0);
  CHECK(r.lists->commit(0, ArrayView<const PlanePlan>(&crop, 1), 1920, 1080) == CommitStatus::Ok);
  const uint32_t head2 = r.lists->live_head(0);
  r.model.regs.clear_log();
  CHECK(r.lists->page_flip(0, 0, 0x50000000) == AsyncStatus::Done);
  CHECK(r.model.regs.wrote_exactly({{r.sram_offset(head2 + 4), 0x50000020}}));
  CHECK(r.lists->page_flip(0, 0, 0x100000000ull) == AsyncStatus::BadAddress);
  CHECK(r.lists->page_flip(0, 5, 0x50000000) == AsyncStatus::NoPlane);
  // While a flip is pending, an asynchronous update waits (no list to update in place safely).
  r.model.regs.poke(reg::scaler_dispctrlx(0), reg::kScalerDispctrlxEnable);
  CHECK(r.lists->commit(0, ArrayView<const PlanePlan>(&crop, 1), 1920, 1080) == CommitStatus::Ok);
  CHECK(r.lists->async_update(0, 0, crop) == AsyncStatus::NoPlane);
  r.lists->release(0);
}

void gen6_async() {
  Rig r(Chip::Bcm2712D0);
  // Take UPM space and a handle first, so the plane's UPM fields are not zero.
  CHECK(r.hvs.upm().allocate(256).has_value() && r.hvs.upm().take_handle().has_value());
  const PlanePlan base = plan(r.chip, rgb(Format::Xrgb8888, 64, 64, 4, 0x123400000ull, 0, 0));
  CHECK(r.lists->commit(2, ArrayView<const PlanePlan>(&base, 1), 1920, 1080) == CommitStatus::Ok);
  const uint32_t head = r.lists->live_head(2);
  const uint32_t ptr0 = r.sram(head + 5);
  CHECK((ptr0 & 0xff) == 1 && (ptr0 & 0x1fffff00u) != 0);   // upper byte and UPM fields
  // Position only: POS0, POS2 and PTR0 (unchanged, UPM fields kept) are written.
  r.model.regs.clear_log();
  const PlanePlan moved = plan(r.chip, rgb(Format::Xrgb8888, 64, 64, 4, 0x123400000ull, 100, 200));
  CHECK(r.lists->async_update(2, 0, moved) == AsyncStatus::Done);
  CHECK(r.model.regs.writes().size() == 3 && r.sram(head + 5) == ptr0 && r.sram(head + 1) == ((200u << 16) | 100u));
  // A new address changes PTR1: a normal commit on GEN6.
  CHECK(r.lists->async_update(2, 0, plan(r.chip, rgb(Format::Xrgb8888, 64, 64, 4, 0x123500000ull, 100, 200))) == AsyncStatus::NeedsCommit);
  // Page flip (D0 handled as C0): UPPER_ADDR rewritten in PTR0 with the UPM fields kept, then PTR1.
  r.model.regs.clear_log();
  CHECK(r.lists->page_flip(2, 0, 0x4500001000ull) == AsyncStatus::Done);
  CHECK(r.model.regs.wrote_exactly({{r.sram_offset(head + 5), (ptr0 & ~0xffu) | 0x45u}, {r.sram_offset(head + 6), 0x00001000}}));
  CHECK(r.lists->page_flip(2, 0, 0x10000000000ull) == AsyncStatus::BadAddress);
  r.lists->release(2);
  CHECK(r.hvs.upm().handles_in_use() == 1);
}

struct FakeFence final : IFlipFence {
  bool done = false;
  bool signalled() const override { return done; }
};

struct Completions {
  std::vector<uint64_t> cookies;
  std::vector<AsyncStatus> statuses;
};
void on_done(void* context, uint64_t cookie, AsyncStatus status) {
  Completions* c = static_cast<Completions*>(context);
  c->cookies.push_back(cookie);
  c->statuses.push_back(status);
}

void flip_queue() {
  Rig r(Chip::Bcm2711);
  const PlanePlan p = plan(r.chip, rgb(Format::Xrgb8888, 64, 64, 4, 0xc0000000));
  CHECK(r.lists->commit(0, ArrayView<const PlanePlan>(&p, 1), 1920, 1080) == CommitStatus::Ok);
  CHECK(r.lists->commit(1, ArrayView<const PlanePlan>(&p, 1), 1920, 1080) == CommitStatus::Ok);
  FlipQueue queue;
  FakeFence fence;
  Completions done;
  CHECK(queue.push(0, 0, 0xc1000000, &fence, 1) && queue.push(0, 0, 0xc2000000, nullptr, 2) && queue.push(1, 0, 0xc3000000, nullptr, 3));
  // Channel 0 waits behind its fence (the second flip too: order is kept); channel 1 goes.
  CHECK(queue.pump(*r.lists, &on_done, &done) == 1 && done.cookies == std::vector<uint64_t>{3} && queue.size() == 2);
  CHECK(r.sram(r.lists->live_head(1) + 5) == 0xc3000000u && r.sram(r.lists->live_head(0) + 5) == 0xc0000000u);
  fence.done = true;
  CHECK(queue.pump(*r.lists, &on_done, &done) == 2 && done.cookies == (std::vector<uint64_t>{3, 1, 2}) && queue.size() == 0);
  CHECK(r.sram(r.lists->live_head(0) + 5) == 0xc2000000u);
  // A flip whose plane is gone is reported, not retried.
  CHECK(queue.push(2, 0, 0xc4000000, nullptr, 4));
  CHECK(queue.pump(*r.lists, &on_done, &done) == 0 && done.statuses.back() == AsyncStatus::NoPlane && queue.size() == 0);
  // Full queue; dropping a channel reports its flips.
  fence.done = false;
  for (uint32_t i = 0; i < kMaxQueuedFlips; ++i) CHECK(queue.push(i & 1, 0, 0xc5000000, &fence, 10 + i));
  CHECK(!queue.push(0, 0, 0xc5000000, nullptr, 99));
  queue.drop(0, &on_done, &done);
  CHECK(queue.size() == kMaxQueuedFlips / 2 && done.cookies.back() == 10 + kMaxQueuedFlips - 2 && done.statuses.back() == AsyncStatus::NoPlane);
  queue.drop(1, nullptr, nullptr);
  CHECK(queue.size() == 0);
  r.lists->release(0);
  r.lists->release(1);
}

}  // namespace

int main() {
  gen4_commit_and_flip();
  gen4_lbm_and_failures();
  gen6_commit();
  retire_after_frame();
  async_updates();
  gen6_async();
  flip_queue();
  if (g_failed) {
    printf("Vc4DisplayChannelTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayChannelTest: all passed\n");
  return 0;
}
