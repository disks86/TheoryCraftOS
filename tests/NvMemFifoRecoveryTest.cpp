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

// Channel recovery against docs/Hardware/Nvidia/MemoryAndFifo.md 14.6 and the register tables 5.6, 5.7 and 5.9: engine status words of
// the three layouts, runlist block / unblock / preempt / fault clear, PBDMA idle waits and their shared 2000 ms budget, the whole
// recovery sequence on GF100, GK104, GV100 and GA100 register models (exact write order, engine resets chosen by the engine status, a
// timed-out PBDMA, a failed commit), the GF100-GP10x forced faults and the TU102 and GA100 timeout records.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRecovery.hpp"

using namespace hardware::nv_memfifo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using S = NvMemFifoContextState;

namespace {

struct Hooks final : INvMemFifoRecoveryHooks {
  RegisterModel* model = nullptr;
  std::vector<uint32_t> resets;
  int commits = 0;
  bool reset_ok = true;
  NvMemFifoWait commit_result = NvMemFifoWait::Ok;
  bool reset_engine(uint32_t engine) override {
    resets.push_back(engine);
    if (model) model->write(0x00f000, 4, engine);   // a marker in the write log's order
    return reset_ok;
  }
  NvMemFifoWait commit_runlist() override {
    ++commits;
    if (model) model->write(0x00f004, 4, 1);
    return commit_result;
  }
};

void engine_status() {
  // GK104: busy, faulted, next TSG 0x12, loading, previous channel 0x34.
  NvMemFifoEngineStatus s = nvmf_decode_engine_status(nvmftest::chip(0xe4), 0xd0122034u);
  CHECK(s.busy && s.faulted && s.next_tsg && s.next == 0x12 && s.state == S::Loading && !s.current_tsg && s.current == 0x34);
  CHECK(nvmf_engine_holds(s, 0x12, true) && !nvmf_engine_holds(s, 0x34, false) && !nvmf_engine_holds(s, 0x12, false));
  s = nvmf_decode_engine_status(nvmftest::chip(0xe4), 0x80001005u);   // valid, previous TSG 5
  CHECK(s.state == S::Valid && s.current_tsg && nvmf_engine_holds(s, 5, true) && !nvmf_engine_holds(s, 5, false));
  s = nvmf_decode_engine_status(nvmftest::chip(0xe4), 0x00078005u);   // switching from channel 5 to channel 7
  CHECK(s.state == S::Switching && nvmf_engine_holds(s, 5, false) && nvmf_engine_holds(s, 7, false));
  CHECK(nvmf_decode_engine_status(nvmftest::chip(0xe4), 0x4000u).state == S::Saving);
  // GF100: bit 28 busy, bit 20 saving, [6:0] channel (bits 14/12 ignored).
  s = nvmf_decode_engine_status(nvmftest::chip(0xc0), 0x1010507fu);
  CHECK(s.busy && s.state == S::Saving && s.current == 0x7f && nvmf_engine_holds(s, 0x7f, false));
  // GA100: [15:13] 6 loading, next 0x7ff, current 3.
  s = nvmf_decode_engine_status(nvmftest::chip(0x170), 0x87ffc003u);
  CHECK(s.busy && s.state == S::Loading && s.next == 0x7ff && s.current == 3 && nvmf_engine_holds(s, 0x7ff, true));
  CHECK(nvmf_decode_engine_status(nvmftest::chip(0x170), 0).state == S::Invalid && !nvmf_engine_holds(nvmf_decode_engine_status(nvmftest::chip(0x170), 0), 0, true));
  CHECK(nvmf_decode_engine_status(nvmftest::chip(0x170), 0x4000u).state == S::Unknown);
  // Registers.
  CHECK(nvmf_engine_status_register(nvmftest::chip(0xc0), 0, 3).value() == 0x00264c);
  CHECK(nvmf_engine_status_register(nvmftest::chip(0xe4), 0, 3).value() == 0x002658);
  CHECK(nvmf_engine_status_register(nvmftest::chip(0x170), 0x2000, 2).value() == 0x2280);
  CHECK(!nvmf_engine_status_register(nvmftest::chip(0x170), 0x2000, 3).has_value());
  CHECK(!nvmf_engine_status_register(nvmftest::chip(0x170), 0x2010, 0).has_value());
  CHECK(!nvmf_engine_status_register(nvmftest::chip(0x84), 0, 0).has_value());
  CHECK(!nvmf_engine_status_register(nvmftest::chip(0xe4), 0, 32).has_value());
}

void runlist_control() {
  FakeDriverTime time;
  NvMemFifoRecoveryTarget t;
  t.runlist = 2;
  RegisterModel gk("gk104", 0x1000000);
  gk.poke(0x002630, 0x1);
  CHECK(nvmf_runlist_block(nvmftest::chip(0xe4), gk, t) == NvMemFifoWait::Ok);
  CHECK(nvmf_runlist_fault_clear(nvmftest::chip(0xe4), gk, t) == NvMemFifoWait::Ok);
  CHECK(nvmf_runlist_unblock(nvmftest::chip(0xe4), gk, t) == NvMemFifoWait::Ok);
  CHECK(gk.wrote_exactly({{0x002630, 0x5}, {0x00262c, 0x4}, {0x002630, 0x1}}));
  CHECK(nvmf_recovery_runlist_preempt(nvmftest::chip(0xe4), gk, time, t) == NvMemFifoWait::Unsupported);
  t.runlist = 11;
  CHECK(nvmf_runlist_block(nvmftest::chip(0xe4), gk, t) == NvMemFifoWait::BadArgument);
  // GF100 uses the engine mask.
  RegisterModel gf("gf100", 0x1000000);
  t.gf100_block_mask = 0x3;
  CHECK(nvmf_runlist_block(nvmftest::chip(0xc0), gf, t) == NvMemFifoWait::Ok && gf.wrote_exactly({{0x002630, 0x3}}));
  CHECK(nvmf_runlist_fault_clear(nvmftest::chip(0xc0), gf, t) == NvMemFifoWait::Unsupported);
  CHECK(nvmf_pbdmas_wait_idle(nvmftest::chip(0xc0), gf, time, 1) == NvMemFifoWait::Unsupported);
  t.gf100_block_mask = 0;
  CHECK(nvmf_runlist_block(nvmftest::chip(0xc0), gf, t) == NvMemFifoWait::BadArgument);
  // GV100 runlist preempt: written, bit polled until it clears; timeout when it never does.
  RegisterModel gv("gv100", 0x1000000);
  gv.define(0x002638).self_clearing(0x2, 3);
  t.runlist = 1;
  CHECK(nvmf_recovery_runlist_preempt(nvmftest::chip(0x140), gv, time, t) == NvMemFifoWait::Ok && gv.writes_to(0x002638) == std::vector<uint64_t>{2});
  RegisterModel stuck("stuck", 0x1000000);
  const uint64_t start = time.now_us();
  CHECK(nvmf_recovery_runlist_preempt(nvmftest::chip(0x140), stuck, time, t) == NvMemFifoWait::Timeout);
  CHECK(time.now_us() - start >= 2'000'000);
  // GA100: SCHED_DISABLE bit 0 in the block; the preempt is the runlist preempt.
  RegisterModel ga("ga100", 0x1000000);
  t.block = 0x2000;
  ga.poke(0x2094, 0x10);
  CHECK(nvmf_runlist_block(nvmftest::chip(0x170), ga, t) == NvMemFifoWait::Ok);
  CHECK(nvmf_recovery_runlist_preempt(nvmftest::chip(0x170), ga, time, t) == NvMemFifoWait::Ok);
  CHECK(nvmf_runlist_unblock(nvmftest::chip(0x170), ga, t) == NvMemFifoWait::Ok);
  CHECK(ga.wrote_exactly({{0x2094, 0x11}, {0x2098, 0}, {0x2094, 0x10}}));
  CHECK(nvmf_runlist_fault_clear(nvmftest::chip(0x170), ga, t) == NvMemFifoWait::Unsupported);
  t.block = 0x2004;
  CHECK(nvmf_runlist_block(nvmftest::chip(0x170), ga, t) == NvMemFifoWait::BadArgument);
  // GSP-owned and pre-GF100 chips.
  CHECK(nvmf_runlist_block(nvmftest::chip(0x84), ga, t) == NvMemFifoWait::Unsupported);
}

void pbdma_idle() {
  FakeDriverTime time;
  RegisterModel gk("gk104", 0x1000000);
  gk.define(0x003084).script({0x2000, 0x8000, 0});
  CHECK(nvmf_pbdmas_wait_idle(nvmftest::chip(0xe4), gk, time, 0x3) == NvMemFifoWait::Ok);
  CHECK(gk.read_count(0x003080) >= 1 && gk.read_count(0x003084) == 3);
  // The budget is shared: PBDMA 0 takes 1.5 s, PBDMA 1 never idles; the call ends near 2 s, not 3.5.
  RegisterModel slow("slow", 0x1000000);
  const uint64_t start = time.now_us();
  slow.define(0x003080).on_read([&](uint64_t) -> uint64_t { return time.now_us() - start < 1'500'000 ? 0x2000 : 0; });
  slow.poke(0x003084, 0x4000);
  CHECK(nvmf_pbdmas_wait_idle(nvmftest::chip(0xe4), slow, time, 0x3) == NvMemFifoWait::Timeout);
  const uint64_t spent = time.now_us() - start;
  CHECK(spent >= 2'000'000 && spent < 2'100'000);
  // GA100: 0x04015c + 0x800p.
  RegisterModel ga("ga100", 0x1000000);
  ga.poke(0x04095c, 0xe000);
  CHECK(nvmf_pbdmas_wait_idle(nvmftest::chip(0x170), ga, time, 0x2) == NvMemFifoWait::Timeout && ga.read_count(0x04095c) > 1);
}

void recover_gk104() {
  FakeDriverTime time;
  RegisterModel bar0("gk104", 0x1000000);
  Hooks hooks;
  hooks.model = &bar0;
  const uint32_t engines[] = {0, 1, 2};
  NvMemFifoRecoveryTarget t;
  t.runlist = 1;
  t.pbdma_mask = 0x1;
  t.engines = ArrayView<const uint32_t>(engines);
  bar0.poke(0x002640, 0x80000009u);    // engine 0: channel 9 (killed)
  bar0.poke(0x002648, 0x80001003u);    // engine 1: TSG 3 (killed)
  bar0.poke(0x002650, 0x80000004u);    // engine 2: channel 4 (alive)
  NvMemFifoChannelRef ch;
  ch.id = 9;
  const NvMemFifoChannelRef killed[] = {ch};
  const uint32_t tsgs[] = {3};
  NvMemFifoRecoveryReport r;
  CHECK(nvmf_recover_runlist(nvmftest::chip(0xe4), bar0, time, t, ArrayView<const NvMemFifoChannelRef>(killed), ArrayView<const uint32_t>(tsgs),
                             hooks, &r) == NvMemFifoWait::Ok);
  CHECK(hooks.resets == (std::vector<uint32_t>{0, 1}) && hooks.commits == 1 && r.engines_reset == 0x3 && r.channels_disabled == 1);
  CHECK(!r.preempt_timed_out && !r.pbdmas_timed_out && r.result == NvMemFifoWait::Ok);
  CHECK(bar0.wrote_exactly({{0x002630, 0x2},
                            {0x80004c, 0x800},
                            {0x00f000, 0},
                            {0x00f000, 1},
                            {0x00f004, 1},
                            {0x00262c, 0x2},
                            {0x002630, 0}}));
  // A PBDMA that never idles is reported; recovery still resets and unblocks. A failed reset is the result.
  RegisterModel hung("hung", 0x1000000);
  hung.poke(0x003080, 0xe000);
  hung.poke(0x002640, 0x80000009u);
  Hooks h2;
  h2.reset_ok = false;
  CHECK(nvmf_recover_runlist(nvmftest::chip(0xe4), hung, time, t, ArrayView<const NvMemFifoChannelRef>(killed), {}, h2, &r) ==
        NvMemFifoWait::Timeout);
  CHECK(r.pbdmas_timed_out && r.engine_reset_failed == 0x1 && h2.commits == 1 && hung.writes_to(0x002630).back() == 0);
  // A failed commit is passed up after unblocking.
  RegisterModel c("commit", 0x1000000);
  Hooks h3;
  h3.commit_result = NvMemFifoWait::Timeout;
  CHECK(nvmf_recover_runlist(nvmftest::chip(0xe4), c, time, t, {}, {}, h3, &r) == NvMemFifoWait::Timeout && c.writes_to(0x002630).back() == 0);
  // A channel the chip cannot disable: unblocked, nothing reset.
  NvMemFifoChannelRef bad;
  bad.id = 0x10000;
  const NvMemFifoChannelRef bads[] = {bad};
  RegisterModel b("bad", 0x1000000);
  Hooks h4;
  CHECK(nvmf_recover_runlist(nvmftest::chip(0xe4), b, time, t, ArrayView<const NvMemFifoChannelRef>(bads), {}, h4, &r) ==
        NvMemFifoWait::BadArgument);
  CHECK(h4.commits == 0 && b.wrote_exactly({{0x002630, 0x2}, {0x002630, 0}}));
  // An engine without a status register is refused before anything is written.
  const uint32_t far[] = {40};
  t.engines = ArrayView<const uint32_t>(far);
  RegisterModel f("far", 0x1000000);
  CHECK(nvmf_recover_runlist(nvmftest::chip(0xe4), f, time, t, {}, {}, h4, &r) == NvMemFifoWait::BadArgument && f.write_count() == 0);
}

void recover_gf100_gv100_ga100() {
  FakeDriverTime time;
  // GF100: engine mask block, channel disable clears 0x003004 + 8c bit 0, no PBDMA wait, no fault clear.
  RegisterModel gf("gf100", 0x1000000);
  Hooks hooks;
  hooks.model = &gf;
  const uint32_t engines[] = {0};
  NvMemFifoRecoveryTarget t;
  t.gf100_block_mask = 0x1;
  t.pbdma_mask = 0x1;
  t.engines = ArrayView<const uint32_t>(engines);
  gf.poke(0x003014, 0x001f0001);
  gf.poke(0x002640, 0x10000002);
  NvMemFifoChannelRef ch;
  ch.id = 2;
  const NvMemFifoChannelRef killed[] = {ch};
  NvMemFifoRecoveryReport r;
  CHECK(nvmf_recover_runlist(nvmftest::chip(0xc0), gf, time, t, ArrayView<const NvMemFifoChannelRef>(killed), {}, hooks, &r) == NvMemFifoWait::Ok);
  CHECK(gf.wrote_exactly({{0x002630, 0x1}, {0x003014, 0x001f0000}, {0x00f000, 0}, {0x00f004, 1}, {0x002630, 0}}));
  CHECK(gf.read_count(0x003080) == 0);
  // GV100: the runlist preempt between block and disable.
  RegisterModel gv("gv100", 0x1000000);
  Hooks h2;
  h2.model = &gv;
  t.runlist = 0;
  t.engines = {};
  t.pbdma_mask = 0;
  CHECK(nvmf_recover_runlist(nvmftest::chip(0x140), gv, time, t, {}, {}, h2, &r) == NvMemFifoWait::Ok);
  CHECK(r.preempt_timed_out);   // nothing clears the preempt bit in this model: reported, recovery goes on
  CHECK(gv.wrote_in_order({{0x002630, 0x1}, {0x002638, 0x1}, {0x00f004, 1}, {0x00262c, 0x1}, {0x002630, 0}}));
  // GA100: TSG 7 on engine 1 of the block; channel RAM disable command; PBDMA idle via 0x04015c.
  RegisterModel ga("ga100", 0x1000000);
  Hooks h3;
  h3.model = &ga;
  const uint32_t ga_engines[] = {0, 1};
  NvMemFifoRecoveryTarget g;
  g.block = 0x2000;
  g.pbdma_mask = 0x1;
  g.engines = ArrayView<const uint32_t>(ga_engines);
  ga.poke(0x2200, 0x00002005u);   // engine 0: valid, TSG 5
  ga.poke(0x2240, 0x00002007u);   // engine 1: valid, TSG 7
  NvMemFifoChannelRef gc;
  gc.id = 3;
  gc.block = 0x2000;
  gc.channel_ram = 0x10000;
  gc.block_channels = 64;
  const NvMemFifoChannelRef gk[] = {gc};
  const uint32_t tsgs[] = {7};
  CHECK(nvmf_recover_runlist(nvmftest::chip(0x170), ga, time, g, ArrayView<const NvMemFifoChannelRef>(gk), ArrayView<const uint32_t>(tsgs), h3, &r) ==
        NvMemFifoWait::Ok);
  CHECK(h3.resets == std::vector<uint32_t>{1} && r.engines_reset == 0x2);
  CHECK(ga.wrote_exactly({{0x2094, 0x1}, {0x2098, 0}, {0x1000c, 0x3}, {0x00f000, 1}, {0x00f004, 1}, {0x2094, 0}}));
  CHECK(ga.read_count(0x04015c) == 1);
}

void ctxsw_timeouts() {
  // GF100-GP10x forced faults.
  RegisterModel gm("gm107", 0x1000000);
  gm.poke(0x002140, 0xffffffffu);
  const NvMemFifoForcedFault faults[] = {{0, 0x00}, {2, 0x15}};
  CHECK(nvmf_gf100_forced_faults_begin(nvmftest::chip(0x117), gm, ArrayView<const NvMemFifoForcedFault>(faults)) == NvMemFifoWait::Ok);
  CHECK(nvmf_gf100_fault_forced(gm, 2) && !nvmf_gf100_fault_forced(gm, 1));
  CHECK(nvmf_gf100_forced_faults_end(nvmftest::chip(0x117), gm, ArrayView<const NvMemFifoForcedFault>(faults)) == NvMemFifoWait::Ok);
  CHECK(gm.wrote_exactly({{0x002140, 0xfffffeffu}, {0x002a30, 0x100}, {0x002a38, 0x115}, {0x002a30, 0}, {0x002a38, 0}, {0x002140, 0xffffffffu}}));
  const NvMemFifoForcedFault wide[] = {{0, 0x100}};
  CHECK(nvmf_gf100_forced_faults_begin(nvmftest::chip(0x117), gm, ArrayView<const NvMemFifoForcedFault>(wide)) == NvMemFifoWait::BadArgument);
  CHECK(nvmf_gf100_forced_faults_begin(nvmftest::chip(0x140), gm, ArrayView<const NvMemFifoForcedFault>(faults)) == NvMemFifoWait::Unsupported);
  RegisterModel dead("dead", 0x1000000);
  dead.set_dead(true);
  CHECK(!nvmf_gf100_fault_forced(dead, 0));
  // Records: LOAD takes the next TSG shifted down; SAVE the previous; status other than 0 is not recovered.
  NvMemFifoCtxswTimeout t = nvmf_decode_ctxsw_timeout(4, (0x0123u << 16) | (1u << 14) | 0x0045);
  CHECK(t.engine == 4 && t.state == NvMemFifoCtxswState::Load && t.tsg == 0x123 && t.previous_tsg == 0x45 && t.recover);
  t = nvmf_decode_ctxsw_timeout(0, (2u << 30) | (2u << 14) | 0x3fff);
  CHECK(t.state == NvMemFifoCtxswState::Save && t.tsg == 0x3fff && t.status == NvMemFifoCtxswStatus::AckReceived && !t.recover);
  t = nvmf_decode_ctxsw_timeout(0, (3u << 14) | 9);
  CHECK(t.state == NvMemFifoCtxswState::Switch && t.tsg == 9);
  // TU102: engines 1 and 5; room for one: only engine 1 acknowledged.
  RegisterModel tu("tu102", 0x1000000);
  tu.poke(0x002a30, 0x22);
  tu.poke(0x003204, (1u << 14) | (0x10u << 16));
  tu.poke(0x003214, (1u << 30) | (2u << 14) | 0x11);
  NvMemFifoCtxswTimeout out[2];
  CHECK(nvmf_tu102_ctxsw_timeouts(nvmftest::chip(0x162), tu, ArrayView<NvMemFifoCtxswTimeout>(out, 1)).value() == 1);
  CHECK(out[0].engine == 1 && out[0].tsg == 0x10 && tu.wrote_exactly({{0x002a30, 0x2}}));
  RegisterModel tu2("tu102b", 0x1000000);
  tu2.poke(0x002a30, 0x22);
  tu2.poke(0x003214, (1u << 30) | (2u << 14) | 0x11);
  CHECK(nvmf_tu102_ctxsw_timeouts(nvmftest::chip(0x162), tu2, ArrayView<NvMemFifoCtxswTimeout>(out)).value() == 2);
  CHECK(out[1].engine == 5 && out[1].tsg == 0x11 && out[1].status == NvMemFifoCtxswStatus::EngineReset && !out[1].recover);
  CHECK(tu2.wrote_exactly({{0x002a30, 0x22}}));
  CHECK(!nvmf_tu102_ctxsw_timeouts(nvmftest::chip(0x140), tu2, ArrayView<NvMemFifoCtxswTimeout>(out)).has_value());
  CHECK(!nvmf_tu102_ctxsw_timeouts(nvmftest::chip(0x162), dead, ArrayView<NvMemFifoCtxswTimeout>(out)).has_value());
  // GA100: INTR_0 bit 2 (bit 4 is not a timeout).
  RegisterModel ga("ga100", 0x1000000);
  ga.poke(0x2100, 0x14);
  ga.poke(0x22a4, (1u << 14) | (0x7u << 16));
  CHECK(nvmf_ga100_ctxsw_timeouts(nvmftest::chip(0x170), ga, 0x2000, ArrayView<NvMemFifoCtxswTimeout>(out)).value() == 1);
  CHECK(out[0].engine == 2 && out[0].tsg == 7 && ga.wrote_exactly({{0x2100, 0x4}}));
  CHECK(!nvmf_ga100_ctxsw_timeouts(nvmftest::chip(0x170), ga, 0, ArrayView<NvMemFifoCtxswTimeout>(out)).has_value());
}

}  // namespace

int main() {
  engine_status();
  runlist_control();
  pbdma_idle();
  recover_gk104();
  recover_gf100_gv100_ga100();
  ctxsw_timeouts();
  return nvmftest::report("NvMemFifoRecoveryTest");
}
