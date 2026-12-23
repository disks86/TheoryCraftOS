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

// MDP5 (DisplayMdpDpu.md 5.16, 7.3, 9.4, 10.4, 14.3; Mdp5Catalog and Mdp4Mdp5Registers companions) against a register model of the
// MDP5 region and FakeResourceControl: the generated configurations, CTL_OP, staging, flush masks and their per-SoC rules, completion
// and its time-out, CTL_START, the SMP allocator (blocks, registers, watermarks, reserved blocks, exhaustion, release), the mixer
// blending, the video timing formulas, the tear check, the interrupt block and the bring-up of 7.3 with its failures.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp5.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
using hardware::driver::ResourceStatus;
namespace r = hardware::qcom_display::mdp_reg::mdp5;
namespace pipe = hardware::qcom_display::mdp_reg::mdp5_pipe;
namespace stage = hardware::qcom_display::mdp_reg::mdp_mixer_stage_id;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static const Mdp5Config& config(uint32_t minor) { return *mdp5_config_for_minor(minor); }
static constexpr uint32_t k8x74 = 2, k8084 = 3, k8x26 = 1, k8x96 = 7, k8937 = 14, k8x53 = 16;

template <class T>
static ArrayView<const T> view(const std::vector<T>& v) { return ArrayView<const T>(v.data(), v.size()); }

static void test_catalog() {
  CHECK(mdp5_config_count() == 12);
  const uint32_t minors[] = {1, 2, 3, 6, 8, 9, 7, 11, 12, 14, 15, 16};
  for (uint32_t m : minors) CHECK(mdp5_config_for_minor(m) != nullptr && mdp5_config_for_minor(m)->minor == m);
  CHECK(mdp5_config_for_minor(0) == nullptr && mdp5_config_for_minor(4) == nullptr && mdp5_config_for_minor(13) == nullptr);
  const Mdp5Config& c = config(k8x74);
  CHECK(StringView(c.name).equals("msm8x74") && c.has_smp() && c.smp.mmb_count == 22 && c.smp.mmb_size == 4096);
  CHECK(c.ctl.count == 5 && c.ctl.base[4] == 0x900 && c.ctl.flush_hw_mask == 0x3ffff);
  CHECK(c.smp.clients[pipe::kSsppVig0] == 1 && c.smp.clients[pipe::kSsppRgb2] == 18 && c.smp.clients[pipe::kSsppDma1] == 13);
  CHECK(c.pipe_base(pipe::kSsppVig1) == 0x1500 && c.pipe_base(pipe::kSsppDma1) == 0x2d00 && c.pipe_base(pipe::kSsppVig3) == 0);
  CHECK(c.pipe_base(pipe::kSsppCursor0) == 0 && c.pipe_base(0) == 0 && c.pipe_base(13) == 0);
  CHECK((c.pipe_caps(pipe::kSsppVig0) & mdp5_caps::kMdp5PipeCsc) != 0 && (c.pipe_caps(pipe::kSsppDma0) & mdp5_caps::kMdp5PipeScale) == 0);
  CHECK(c.lm.count == 5 && c.lm.instances[3].id == 3 && c.lm.instances[3].pp == -1 && c.lm.instances[3].caps == mdp5_caps::kMdp5LmWb);
  CHECK(c.intf.count == 4 && c.intf.connect[0] == mdp_reg::mdp5_intf_type::kIntfEdp && c.intf.connect[3] == mdp_reg::mdp5_intf_type::kIntfHdmi);
  CHECK(c.perf.ab_inefficiency == 200 && c.perf.clk_inefficiency == 125 && c.max_clk == 320'000'000);
  const Mdp5Config& a = config(k8084);
  CHECK(a.smp.reserved_state == 0xff && a.smp.reserved[16] == 2 && a.smp.reserved[22] == 2 && a.ad.count == 3);
  CHECK(a.intf.count == 5 && a.intf.base[4] == 0x12c00 && a.intf.connect[4] == mdp_reg::mdp5_intf_type::kIntfDisabled);
  CHECK(config(k8x53).lm.count == 2);   // the companion's count of 3 lists two mixers
  CHECK(!config(k8937).has_smp() && config(k8x96).pipe_base(pipe::kSsppCursor1) == 0x36000);
  // A minor-16 entry with an id that differs from its index.
  const Mdp5Config& m16 = *mdp5_config_for_minor(6);
  CHECK(m16.lm.instances[1].id == 3);
}

static void test_ctl_op_and_layers() {
  uint32_t op = 0;
  CHECK(mdp5_ctl_op({1, Mdp5CtlMode::Video, 2, false}, &op) == Mdp5Error::None && op == 0x20);
  CHECK(mdp5_ctl_op({0, Mdp5CtlMode::Command, 2, false}, &op) == Mdp5Error::None && op == (0x10 | r::kCtlOpCmdMode));
  CHECK(mdp5_ctl_op({-1, Mdp5CtlMode::Writeback, 2, false}, &op) == Mdp5Error::None && op == 5);
  CHECK(mdp5_ctl_op({-1, Mdp5CtlMode::Writeback, 0, false}, &op) == Mdp5Error::None && op == 3);
  CHECK(mdp5_ctl_op({3, Mdp5CtlMode::Video, 2, true}, &op) == Mdp5Error::None && op == (0x40 | r::kCtlOpPack3dEnable | (1u << 20)));
  CHECK(mdp5_ctl_op({4, Mdp5CtlMode::Video, 2, false}, &op) == Mdp5Error::BadArgument && op == 0);
  CHECK(mdp5_ctl_op({-1, Mdp5CtlMode::Video, 2, false}, &op) == Mdp5Error::BadArgument);
  CHECK(mdp5_ctl_op({0, Mdp5CtlMode::Writeback, 2, false}, &op) == Mdp5Error::BadArgument);
  CHECK(mdp5_ctl_op({-1, Mdp5CtlMode::Writeback, 3, false}, &op) == Mdp5Error::BadArgument);

  const Mdp5Config& c = config(k8x74);   // 5 stages: base .. STAGE3
  Mdp5LayerRegisters l{};
  std::vector<Mdp5StagedPipe> p = {{pipe::kSsppVig0, stage::kStageBase}, {pipe::kSsppRgb0, stage::kStage0}, {pipe::kSsppDma1, stage::kStage3}};
  CHECK(mdp5_encode_layers(c, view(p), &l) == Mdp5Error::None);
  CHECK(l.layer == (1u | 2u << 9 | 5u << 21) && l.layer_ext == 0);
  p = {{pipe::kSsppRgb1, stage::kStage1}};
  CHECK(mdp5_encode_layers(c, view(p), &l) == Mdp5Error::None && l.layer == (r::kCtlLayerRegBorderColor | 3u << 12));
  p = {{pipe::kSsppRgb1, stage::kStage4}};   // beyond nb_stages
  CHECK(mdp5_encode_layers(c, view(p), &l) == Mdp5Error::BadArgument);
  p = {{pipe::kSsppVig3, stage::kStageBase}};
  CHECK(mdp5_encode_layers(c, view(p), &l) == Mdp5Error::NotPresent);
  p = {{pipe::kSsppVig0, stage::kStageBase}, {pipe::kSsppVig0, stage::kStage0}};
  CHECK(mdp5_encode_layers(c, view(p), &l) == Mdp5Error::BadArgument);
  p = {{pipe::kSsppVig0, stage::kStage0}, {pipe::kSsppVig1, stage::kStage0}};   // no source split on 8x74
  CHECK(mdp5_encode_layers(c, view(p), &l) == Mdp5Error::BadArgument);
  CHECK(mdp5_encode_layers(config(k8084), view(p), &l) == Mdp5Error::None);   // apq8084 splits
  p = {{pipe::kSsppVig0, 0}};
  CHECK(mdp5_encode_layers(c, view(p), &l) == Mdp5Error::BadArgument);
  // STAGE6 (id 8) sets bit 3 in LAYER_EXT; cursors go into the EXT fields with CURSOR_OUT (msm8x96: 8 stages).
  const Mdp5Config& n = config(k8x96);
  p = {{pipe::kSsppVig0, stage::kStageBase}, {pipe::kSsppRgb3, stage::kStage6}, {pipe::kSsppCursor1, stage::kStage5}};
  CHECK(n.lm.nb_stages == 8 && mdp5_encode_layers(n, view(p), &l) == Mdp5Error::None);
  CHECK(l.layer == (1u | r::kCtlLayerRegCursorOut) && l.layer_ext == (r::kCtlLayerExtRegRgb3Bit3 | 7u << 26));
  // The 2-stage msm8x26: base and STAGE0 only.
  p = {{pipe::kSsppVig0, stage::kStageBase}, {pipe::kSsppRgb0, stage::kStage1}};
  CHECK(mdp5_encode_layers(config(k8x26), view(p), &l) == Mdp5Error::BadArgument);

  uint32_t step = 0;
  CHECK(mdp5_phase_step(1920, 1920, &step) == Mdp5Error::None && step == 1u << 21);
  CHECK(mdp5_phase_step(31 * 100 + 99, 100, &step) == Mdp5Error::None && step < (1u << 26));
  CHECK(mdp5_phase_step(3200, 100, &step) == Mdp5Error::BadArgument && step == 0);
  CHECK(mdp5_phase_step(10, 0, &step) == Mdp5Error::BadArgument);
  CHECK(mdp5_phase_step(960, 1920, &step) == Mdp5Error::None && step == 1u << 20);
}

struct Rig {
  EventLog log;
  FakeDriverTime time{&log};
  RegisterModel mdp{"mdp", 0x90000, &log};
};

static void test_smp() {
  Rig g;
  const Mdp5Config& c = config(k8x74);
  Mdp5Smp smp(g.mdp, c);
  CHECK(smp.entries_per_block() == 256 && smp.free_blocks() == (1ull << 22) - 1);
  CHECK(smp.blocks_for(1920, {4, 1}) == 4 && smp.blocks_for(1920, {1, 1}) == 1 && smp.blocks_for(2048, {1, 1}) == 1 && smp.blocks_for(2049, {1, 1}) == 2);
  CHECK(smp.blocks_for(1920, {2, 2}) == 1 && smp.blocks_for(100, {4, 0}) == 0);
  std::vector<uint32_t> one = {4};
  CHECK(smp.assign(pipe::kSsppVig0, view(one)) == Mdp5Error::None);
  CHECK(smp.blocks_of_client(1) == 0xf && smp.free_blocks() == (((1ull << 22) - 1) & ~0xfull));
  CHECK(g.mdp.peek(r::kSmpAllocWReg) == 0x010101 && g.mdp.peek(r::kSmpAllocWReg + 4) == 0x01 && g.mdp.peek(r::kSmpAllocRReg) == 0x010101);
  CHECK(g.mdp.peek(0x1100 + r::kPipeReqprioFifoWm0) == 256 && g.mdp.peek(0x1100 + r::kPipeReqprioFifoWm1) == 512 &&
        g.mdp.peek(0x1100 + r::kPipeReqprioFifoWm2) == 768);
  // NV12 on VIG1: Y client 4, CbCr client 5, from block 4 on.
  std::vector<uint32_t> two = {smp.blocks_for(1920, {1, 1}), smp.blocks_for(1920, {2, 2})};
  CHECK(smp.assign(pipe::kSsppVig1, view(two)) == Mdp5Error::None && smp.blocks_of_client(4) == 0x10 && smp.blocks_of_client(5) == 0x20);
  CHECK(g.mdp.peek(r::kSmpAllocWReg + 4) == (0x01 | 0x04 << 8 | 0x05 << 16));
  CHECK(g.mdp.peek(0x1500 + r::kPipeReqprioFifoWm0) == 128);
  // Reassigning a pipe gives its blocks back first.
  std::vector<uint32_t> small = {1};
  CHECK(smp.assign(pipe::kSsppVig0, view(small)) == Mdp5Error::None && smp.blocks_of_client(1) == 0x1);
  CHECK(g.mdp.peek(r::kSmpAllocWReg) == 0x000001 && g.mdp.peek(r::kSmpAllocWReg + 4) == (0x04 << 8 | 0x05 << 16));
  // Exhaustion: nothing written, the pipe holds nothing.
  g.mdp.clear_log();
  std::vector<uint32_t> huge = {20};
  CHECK(smp.assign(pipe::kSsppRgb0, view(huge)) == Mdp5Error::NoSpace && smp.blocks_of_client(16) == 0);
  CHECK(g.mdp.writes_to(r::kSmpAllocWReg).empty());
  std::vector<uint32_t> rest = {19};
  CHECK(smp.assign(pipe::kSsppRgb0, view(rest)) == Mdp5Error::None && smp.free_blocks() == 0);
  CHECK(g.mdp.peek(r::kSmpAllocWReg + 4 * 7) == 16);   // MMB 21, the last one
  // Release clears the client fields and the watermarks.
  smp.release(pipe::kSsppVig1);
  CHECK(smp.blocks_of_client(4) == 0 && smp.blocks_of_client(5) == 0 && (smp.free_blocks() & 0x30) == 0x30);
  CHECK((g.mdp.peek(r::kSmpAllocWReg + 4) & 0xffff00) == 0 && g.mdp.peek(0x1500 + r::kPipeReqprioFifoWm2) == 0);
  // Bad requests.
  std::vector<uint32_t> four = {1, 1, 1, 1};
  std::vector<uint32_t> none = {};
  CHECK(smp.assign(pipe::kSsppVig2, view(four)) == Mdp5Error::BadArgument && smp.assign(pipe::kSsppVig2, view(none)) == Mdp5Error::BadArgument);
  CHECK(smp.assign(pipe::kSsppVig3, view(one)) == Mdp5Error::NotPresent && smp.assign(0, view(one)) == Mdp5Error::NotPresent);
  CHECK(smp.assign(pipe::kSsppCursor0, view(one)) == Mdp5Error::NotPresent);
  // A SoC without SMP.
  Mdp5Smp none_smp(g.mdp, config(k8937));
  CHECK(none_smp.assign(pipe::kSsppVig0, view(one)) == Mdp5Error::NotPresent);
}

static void test_smp_reserved() {
  // apq8084: MMBs 0..7 are the firmware's; RGB0 (client 16) has 2 of them.
  Rig g;
  const Mdp5Config& c = config(k8084);
  Mdp5Smp smp(g.mdp, c);
  CHECK(smp.free_blocks() == (((1ull << 44) - 1) & ~0xffull));
  std::vector<uint32_t> three = {3};
  CHECK(smp.assign(pipe::kSsppRgb0, view(three)) == Mdp5Error::None && smp.blocks_of_client(16) == 1ull << 8);
  CHECK(g.mdp.writes_to(r::kSmpAllocWReg).empty() && g.mdp.writes_to(r::kSmpAllocWReg + 8) == std::vector<uint64_t>{16 << 16});
  // WM from the one block assigned: 8192 / 16 = 512 entries, unit 512 / 4.
  CHECK(g.mdp.peek(c.pipe_base(pipe::kSsppRgb0) + r::kPipeReqprioFifoWm0) == 128);
  std::vector<uint32_t> two = {2};
  CHECK(smp.assign(pipe::kSsppRgb0, view(two)) == Mdp5Error::None && smp.blocks_of_client(16) == 0);   // all reserved
  // MMB 43: register 14 (beyond the companion's 8 entries).
  smp.reset();
  std::vector<uint32_t> all = {36};
  CHECK(smp.assign(pipe::kSsppVig0, view(all)) == Mdp5Error::None && smp.free_blocks() == 0 && g.mdp.peek(r::kSmpAllocWReg + 4 * 14) == (1 | 1 << 8));
}

static void test_ctl() {
  Rig g;
  const Mdp5Config& c = config(k8x74);
  Mdp5Ctl ctl(g.mdp, c, 1, g.time);
  CHECK(ctl.present() && ctl.base() == 0x600 && !Mdp5Ctl(g.mdp, c, 5, g.time).present());
  CHECK(ctl.set_op({1, Mdp5CtlMode::Video, 2, false}) == Mdp5Error::None && g.mdp.peek(0x600 + r::kCtlOp) == 0x20);
  CHECK(ctl.start(true) == Mdp5Error::BadArgument && g.mdp.writes_to(0x600 + r::kCtlStart).empty());
  std::vector<Mdp5StagedPipe> p = {{pipe::kSsppRgb0, stage::kStageBase}};
  CHECK(ctl.stage(2, view(p)) == Mdp5Error::None && g.mdp.peek(0x600 + 0x8) == (1u << 9) && g.mdp.peek(0x600 + 0x48) == 0);
  CHECK(ctl.stage(5, view(p)) == Mdp5Error::NotPresent);
  // First flush after staging carries the CTL bit; the cursor bit, missing in 8x74's mask, becomes the staged mixer's flush.
  const uint32_t written = ctl.flush(mdp5_pipe_flush(pipe::kSsppRgb0) | r::kCtlFlushCursor0 | mdp5_timing_flush(1));
  CHECK(written == (r::kCtlFlushRgb0 | r::kCtlFlushLm2 | r::kCtlFlushCtl) && g.mdp.peek(0x600 + r::kCtlFlush) == written);
  CHECK(ctl.flush(r::kCtlFlushRgb0) == r::kCtlFlushRgb0);   // no pending blend any more
  // Completion: the bits read 0 after three polls; a stuck bit times out after 84 ms.
  g.mdp.define(0x600 + r::kCtlFlush).script({r::kCtlFlushRgb0, r::kCtlFlushRgb0, 0});
  g.log.clear();
  CHECK(ctl.wait_flush(r::kCtlFlushRgb0) == Mdp5Error::None && g.mdp.read_count(0x600 + r::kCtlFlush) >= 3);
  CHECK(ctl.wait_flush(0) == Mdp5Error::None);
  RegisterModel stuck("stuck", 0x90000, &g.log);
  stuck.define(0x600 + r::kCtlFlush).reset_value(1).read_only();
  Mdp5Ctl s(stuck, c, 1, g.time);
  CHECK(s.wait_flush(1) == Mdp5Error::Timeout && stuck.read_count(0x600 + r::kCtlFlush) == 85);
  // Command mode: START only while the encoder runs; writeback always.
  CHECK(ctl.set_op({0, Mdp5CtlMode::Command, 2, false}) == Mdp5Error::None);
  CHECK(ctl.start(false) == Mdp5Error::BadArgument && ctl.start(true) == Mdp5Error::None && g.mdp.peek(0x600 + r::kCtlStart) == 1);
  CHECK(ctl.set_op({-1, Mdp5CtlMode::Writeback, 2, false}) == Mdp5Error::None && ctl.start(false) == Mdp5Error::None);
  CHECK(ctl.set_op({-1, Mdp5CtlMode::Video, 2, false}) == Mdp5Error::BadArgument);
  // msm8x96 keeps cursor and timing bits.
  const Mdp5Config& n = config(k8x96);
  Mdp5Ctl ctl96(g.mdp, n, 0, g.time);
  CHECK(ctl96.flush(r::kCtlFlushCursor0 | r::kCtlFlushTiming0) == (r::kCtlFlushCursor0 | r::kCtlFlushTiming0));
  // DISP_INTF_SEL fields.
  CHECK(mdp5_set_intf_select(g.mdp, c, 1, mdp_reg::mdp5_intf_type::kIntfDsi) == Mdp5Error::None);
  CHECK(mdp5_set_intf_select(g.mdp, c, 3, mdp_reg::mdp5_intf_type::kIntfHdmi) == Mdp5Error::None && g.mdp.peek(r::kDispIntfSel) == 0x03000100);
  CHECK(mdp5_set_intf_select(g.mdp, c, 4, 1) == Mdp5Error::BadArgument && mdp5_set_intf_select(g.mdp, config(k8x26), 0, 1) == Mdp5Error::NotPresent);
  CHECK(mdp5_lm_flush(5) == r::kCtlFlushLm5 && mdp5_lm_flush(6) == 0 && mdp5_dspp_flush(3) == r::kCtlFlushDspp3 && mdp5_timing_flush(4) == 0);
  CHECK(mdp5_pipe_flush(pipe::kSsppDma1) == r::kCtlFlushDma1 && mdp5_pipe_flush(pipe::kSsppVig3) == r::kCtlFlushVig3 && mdp5_pipe_flush(13) == 0);
}

static void test_mixer() {
  Rig g;
  const Mdp5Config& c = config(k8x74);
  Mdp5Mixer lm(g.mdp, c, 1);   // base 0x3500
  CHECK(lm.set_out_size(1080, 1920) == Mdp5Error::None && g.mdp.peek(0x3500 + r::kLmOutSize) == (1920u << 16 | 1080));
  CHECK(lm.set_out_size(2049, 100) == Mdp5Error::BadArgument && lm.set_out_size(0, 100) == Mdp5Error::BadArgument);
  CHECK(lm.flush_bit() == r::kCtlFlushLm1);
  std::vector<Mdp5StageBlend> s = {{stage::kStage0, 0xffff, PixelBlendMode::None, false},
                                   {stage::kStage1, 0x8000, PixelBlendMode::Premultiplied, true},
                                   {stage::kStage3, 0xffff, PixelBlendMode::Coverage, true}};
  CHECK(lm.set_blend(view(s), true) == Mdp5Error::None);
  CHECK(g.mdp.peek(0x3500 + 0x20) == 0x100 && g.mdp.peek(0x3500 + 0x24) == 0xff && g.mdp.peek(0x3500 + 0x28) == 0);
  CHECK(g.mdp.peek(0x3500 + 0x50) == ((2u << 8) | (1u << 11) | (1u << 12)) && g.mdp.peek(0x3500 + 0x54) == 0x80 && g.mdp.peek(0x3500 + 0x58) == 0x80);
  CHECK(g.mdp.peek(0x3500 + 0xb0) == (2u | (2u << 8) | (1u << 10)) && g.mdp.peek(0x3500 + 0xb4) == 0xff && g.mdp.peek(0x3500 + 0xb8) == 0);
  CHECK(g.mdp.peek(0x3500 + r::kLmBlendColorOut) == (r::kLmBlendColorOutSplitLeftRight | r::kLmBlendColorOutStage1FgAlpha | r::kLmBlendColorOutStage3FgAlpha));
  s = {{stage::kStage4, 0xffff, PixelBlendMode::None, false}};   // 8x74 has 5 stages: STAGE3 is the last
  CHECK(lm.set_blend(view(s), false) == Mdp5Error::BadArgument);
  s = {{stage::kStageBase, 0xffff, PixelBlendMode::None, false}};
  CHECK(lm.set_blend(view(s), false) == Mdp5Error::BadArgument);
  // STAGE4 on msm8x96 lives at the second bank (0x230).
  Mdp5Mixer lm96(g.mdp, config(k8x96), 0);
  s = {{stage::kStage4, 0x4000, PixelBlendMode::None, true}};
  CHECK(lm96.set_blend(view(s), false) == Mdp5Error::None && g.mdp.peek(config(k8x96).lm.base[0] + 0x230) == 0x100 &&
        g.mdp.peek(config(k8x96).lm.base[0] + 0x234) == 0x40 && g.mdp.peek(config(k8x96).lm.base[0] + 0x238) == 0xbf);
  lm.set_border_color(0x123, 0x456);
  CHECK(g.mdp.peek(0x3500 + 0x8) == 0x123 && g.mdp.peek(0x3500 + 0x10) == 0x456);
  CHECK(Mdp5Mixer(g.mdp, c, 5).set_out_size(1, 1) == Mdp5Error::NotPresent && Mdp5Mixer(g.mdp, c, 5).flush_bit() == 0);
}

static void test_intf_and_tear() {
  const DisplayMode cea1080{1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 60, false, false};
  Mdp5IntfTimingRegisters t{};
  CHECK(mdp5_intf_timing(cea1080, Mdp5IntfKind::Hdmi, 8, &t) == Mdp5Error::None);
  CHECK(t.hsync_ctl == (2200u << 16 | 44) && t.vsync_period == 2'475'000 && t.vsync_len == 11'000);
  CHECK(t.display_hctl == (2111u << 16 | 192) && t.display_v_start == 90'200 && t.display_v_end == 2'466'199);
  CHECK(t.polarity_ctl == 0 && t.panel_format == 0x213f);
  CHECK(mdp5_intf_timing(cea1080, Mdp5IntfKind::Edp, 6, &t) == Mdp5Error::None && t.display_v_start == 90'392 && t.display_v_end == 2'466'111 &&
        t.panel_format == 0x212a);
  DisplayMode neg = cea1080;
  neg.hsync_negative = neg.vsync_negative = true;
  CHECK(mdp5_intf_timing(neg, Mdp5IntfKind::Hdmi, 5, &t) == Mdp5Error::None && t.polarity_ctl == 3 && t.panel_format == 0x2115);
  CHECK(mdp5_intf_timing(neg, Mdp5IntfKind::Dsi, 4, &t) == Mdp5Error::None && t.polarity_ctl == 0 && t.panel_format == 0x2100);
  CHECK(mdp5_intf_timing(cea1080, Mdp5IntfKind::Hdmi, 10, &t) == Mdp5Error::BadArgument);
  DisplayMode bad = cea1080;
  bad.hsync_start = 1900;
  CHECK(mdp5_intf_timing(bad, Mdp5IntfKind::Hdmi, 8, &t) == Mdp5Error::BadArgument);
  bad = cea1080;
  bad.htotal = bad.hsync_end = 70000;
  CHECK(mdp5_intf_timing(bad, Mdp5IntfKind::Hdmi, 8, &t) == Mdp5Error::BadArgument);

  Rig g;
  const Mdp5Config& c = config(k8x96);   // INTF1 at 0x6a800, timing flush bits kept
  Mdp5Ctl ctl(g.mdp, c, 0, g.time);
  Mdp5Intf intf(g.mdp, c, 1, g.time);
  CHECK(mdp5_intf_timing(cea1080, Mdp5IntfKind::Hdmi, 8, &t) == Mdp5Error::None && intf.program(t) == Mdp5Error::None);
  const uint32_t b = 0x6a800;
  CHECK(g.mdp.peek(b + r::kIntfHsyncCtl) == t.hsync_ctl && g.mdp.peek(b + r::kIntfDisplayVendF0) == t.display_v_end &&
        g.mdp.peek(b + r::kIntfUnderflowColor) == 0xff && g.mdp.peek(b + r::kIntfFrameLineCountEn) == 3 && g.mdp.peek(b + r::kIntfPanelFormat) == 0x213f);
  CHECK(intf.enable(ctl) == Mdp5Error::None && g.mdp.wrote_in_order({{b, 1}, {c.ctl.base[0] + r::kCtlFlush, r::kCtlFlushTiming1}}));
  g.log.clear();
  CHECK(intf.disable(ctl, 16667) == Mdp5Error::None && g.mdp.peek(b) == 0 && g.log.contains("delay 16667"));
  CHECK(Mdp5Intf(g.mdp, config(k8x26), 0, g.time).program(t) == Mdp5Error::NotPresent);   // msm8x26 has no INTF0 (base 0)
  CHECK(Mdp5Intf(g.mdp, c, 5, g.time).program(t) == Mdp5Error::NotPresent);
  CHECK(Mdp5Intf(g.mdp, config(k8x26), 0, g.time).enable(ctl) == Mdp5Error::NotPresent);

  // Tear check on PINGPONG 0 of msm8x74 (0x12c00): AUTOREFRESH = 0 before TEAR_CHECK_EN = 1.
  const Mdp5Config& m = config(k8x74);
  CHECK(mdp5_program_tear_check(g.mdp, m, 0, 1920, 1936, 60) == Mdp5Error::None);
  CHECK(g.mdp.peek(0x12c00 + r::kPpSyncConfigVsync) == ((1u << 19) | (1u << 20) | 165) && g.mdp.peek(0x12c00 + r::kPpSyncConfigHeight) == 3872);
  CHECK(g.mdp.peek(0x12c00 + r::kPpRdPtrIrq) == 1921 && g.mdp.peek(0x12c00 + r::kPpSyncWrcount) == 1925 && g.mdp.peek(0x12c00 + r::kPpSyncThresh) == 0x40004);
  CHECK(g.mdp.wrote_in_order({{0x12c00 + r::kPpAutorefreshConfig, 0}, {0x12c00 + r::kPpTearCheckEn, 1}}));
  CHECK(mdp5_program_tear_check(g.mdp, m, 3, 1920, 1936, 60) == Mdp5Error::NotPresent);
  CHECK(mdp5_program_tear_check(g.mdp, m, 0, 1936, 1936, 60) == Mdp5Error::BadArgument);
}

static void test_interrupts() {
  Rig g;
  const Mdp5Config& c = config(k8x74);
  g.mdp.define(r::kIntrClear).write_one_to_clear().clears(r::kIntrStatus);
  Mdp5Interrupts irq(g.mdp, c);
  irq.reset();
  CHECK(g.mdp.wrote_in_order({{r::kIntrClear, 0xffffffff}, {r::kIntrEn, 0}}));
  const uint32_t vsync1 = mdp5_irq_intf_vsync(1), pp0 = mdp5_irq_pp_done(0);
  CHECK(vsync1 == (1u << 27) && pp0 == (1u << 8) && mdp5_irq_intf_underrun(3) == (1u << 30) && mdp5_irq_pp_rd_ptr(2) == (1u << 14));
  CHECK(mdp5_irq_wb_done(2) == (1u << 4) && mdp5_irq_wb_done(3) == 0 && mdp5_irq_intf_vsync(4) == 0 && mdp5_irq_pp_done(4) == 0);
  g.mdp.clear_log();
  irq.enable(vsync1 | pp0);
  CHECK(g.mdp.wrote_exactly({{r::kIntrClear, vsync1 | pp0}, {r::kIntrEn, vsync1 | pp0}}) && irq.enabled() == (vsync1 | pp0));
  g.mdp.poke(r::kIntrStatus, vsync1 | (1u << 0));   // WB0 done is not ours
  CHECK(irq.handle() == vsync1 && g.mdp.peek(r::kIntrStatus) == 1);
  CHECK(irq.handle() == 0);
  irq.disable(pp0);
  CHECK(g.mdp.peek(r::kIntrEn) == vsync1 && irq.enabled() == vsync1);
}

static PlatformDevice make_mdp(bool lut = false) {
  PlatformDevice d = FakePlatformBus::make("mdp@fd900100", "qcom,mdp5");
  for (const char* c : {"bus", "iface", "core", "vsync"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  if (lut) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "lut", 2);
  return d;
}

struct CoreRig {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  RegisterModel mdp{"mdp", 0x90000, &log};
  PlatformDevice device;
  Mdp5Core core;
  int attaches = 0, detaches = 0;
  bool refuse = false;
  explicit CoreRig(uint32_t version, bool lut = false) : device(make_mdp(lut)), core(mdp, resources, device, time) {
    mdp.define(r::kHwVersion).reset_value(version).read_only();
  }
  Mdp5Platform platform() {
    Mdp5Platform p;
    p.iommu_context = this;
    p.attach_iommu = [](void* c) {
      CoreRig* rig = static_cast<CoreRig*>(c);
      ++rig->attaches;
      rig->log.add("attach_iommu");
      return !rig->refuse;
    };
    p.detach_iommu = [](void* c) { ++static_cast<CoreRig*>(c)->detaches; };
    return p;
  }
};

static void test_core() {
  CoreRig g(0x10020000, true);   // MDP5 1.2: msm8x74
  g.mdp.poke(0x12600 + r::kIntfTimingEngineEn, 1);   // a splash on INTF1
  g.mdp.poke(0x600 + r::kCtlOp, 0x21);
  CHECK(g.core.bring_up(g.platform()) == Mdp5Error::None && g.core.running() && g.core.config() == &config(k8x74));
  CHECK(g.core.splash_intfs_stopped() == 1 && g.core.smp() != nullptr && g.core.interrupts() != nullptr && g.attaches == 1);
  CHECK(g.log.in_order({"clock_enable mdp@fd900100 bus", "clock_enable mdp@fd900100 iface", "clock_enable mdp@fd900100 core",
                        "clock_enable mdp@fd900100 vsync", "clock_enable mdp@fd900100 lut", "mdp r 0x0 0x10020000",
                        "clock_set_rate mdp@fd900100 core 320000000", "mdp w 0x18 0xffffffff", "mdp w 0x10 0x0", "mdp w 0x514 0x0",
                        "mdp w 0x914 0x0", "mdp w 0x4 0x0", "mdp w 0x12400 0x0", "mdp w 0x124a8 0x3", "mdp w 0x12a00 0x0",
                        "delay 16000", "attach_iommu"}));
  CHECK(g.mdp.peek(0x600 + r::kCtlOp) == 0 && g.mdp.peek(0x12600) == 0 && g.mdp.peek(0x126a8) == 3);
  CHECK(g.core.bring_up(g.platform()) == Mdp5Error::None && g.attaches == 1);
  g.core.suspend();
  CHECK(g.core.suspended() && g.resources.all_off());
  CHECK(g.core.resume() == Mdp5Error::None && !g.core.suspended() && g.resources.enable_count(g.device, "core") == 1);
  g.core.shut_down();
  CHECK(!g.core.running() && g.resources.all_off() && g.resources.unbalanced == 0 && g.detaches == 1);
  CHECK(g.core.resume() == Mdp5Error::NotRunning);

  // A SoC without SMP.
  CoreRig n(0x100e0000);
  CHECK(n.core.bring_up(n.platform()) == Mdp5Error::None && n.core.smp() == nullptr && n.core.config() == &config(k8937));
}

static void test_core_failures() {
  {
    CoreRig g(0xffffffff);
    CHECK(g.core.bring_up(g.platform()) == Mdp5Error::DeviceGone && g.resources.all_off() && g.attaches == 0);
  }
  {
    CoreRig g(0x20020000);   // major 2
    CHECK(g.core.bring_up(g.platform()) == Mdp5Error::WrongVersion && g.resources.all_off());
  }
  {
    CoreRig g(0x10050000);   // minor 5: no configuration
    CHECK(g.core.bring_up(g.platform()) == Mdp5Error::WrongVersion && g.resources.all_off());
  }
  {
    CoreRig g(0x10020000);
    g.resources.fail("clock_enable", "vsync", ResourceStatus::Timeout);
    CHECK(g.core.bring_up(g.platform()) == Mdp5Error::Clock && g.core.clock_status() == ResourceStatus::Timeout && g.resources.all_off() &&
          g.resources.unbalanced == 0);
  }
  {
    CoreRig g(0x10020000);
    g.resources.fail("clock_set_rate", "core", ResourceStatus::Failed);
    CHECK(g.core.bring_up(g.platform()) == Mdp5Error::Clock && g.resources.all_off());
  }
  {
    CoreRig g(0x10020000);
    g.resources.fail("clock_set_rate", "core", ResourceStatus::Unsupported);
    g.resources.fail("clock_enable", "bus", ResourceStatus::Unsupported);
    CHECK(g.core.bring_up(g.platform()) == Mdp5Error::None && g.core.unsupported_clocks() == 1);
    g.core.shut_down();
    CHECK(g.resources.all_off() && g.resources.unbalanced == 0);
  }
  {
    CoreRig g(0x10020000);
    g.refuse = true;
    CHECK(g.core.bring_up(g.platform()) == Mdp5Error::Iommu && g.detaches == 0 && g.resources.all_off() && g.core.smp() == nullptr);
  }
  {
    CoreRig g(0x10020000);
    CHECK(g.core.bring_up(g.platform()) == Mdp5Error::None);
    g.core.suspend();
    g.resources.fail("clock_enable", "core", ResourceStatus::Failed);
    CHECK(g.core.resume() == Mdp5Error::Clock && g.core.suspended() && g.resources.all_off());
    CHECK(g.core.resume() == Mdp5Error::None && !g.core.suspended());
  }
}

int main() {
  test_catalog();
  test_ctl_op_and_layers();
  test_smp();
  test_smp_reserved();
  test_ctl();
  test_mixer();
  test_intf_and_tear();
  test_interrupts();
  test_core();
  test_core_failures();
  if (g_failed) {
    printf("QcomDisplayMdp5Test: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayMdp5Test: all passed\n");
  return 0;
}
