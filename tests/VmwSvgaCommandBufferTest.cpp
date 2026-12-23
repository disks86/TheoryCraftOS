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

// The command-buffer engine (Svga.md 7.1 steps 15 and 17, 7.2 step 3, 10.3, 10.4 on SVGA3) against the device model: start and its failures (device
// context refused, memory running out at every allocation), the header and the COMMAND_HIGH/LOW writes, inline buffers before the pool, the 960-byte
// and 512 KiB / 4 MiB limits, DX-context buffers, context 1, 31 buffers in flight and the pending list, QUEUE_FULL, SUBMISSION_ERROR, CB_HEADER_ERROR,
// the error recovery of 10.3 (skip exactly one command, PREEMPT, resubmission order, restart; the dropped buffer and its replacement fence),
// PARTIAL_COMPLETE with ASYNC_STOP_QUEUE / EMPTY_CONTEXT_QUEUE / START_QUEUE, the drain and stop of 7.2 step 3 with and without stuck buffers, fences
// through command buffers with SVGA_REG_FENCE_GOAL, and several threads submitting at once.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVmwSvgaDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnable.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using hardware::driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Header = layout::SVGACBHeader;

struct Target final : IVmwSvgaMessageTarget {
  bool program_message(uint32_t) override { return true; }
  void clear_message() override {}
};

DeviceConfig svga3_config() {
  DeviceConfig c;
  c.personality = Personality::Svga3;
  c.max_id = reg::kId3;
  c.capabilities = reg::kCapIrqmask | reg::kCapCommandBuffers | reg::kCapGmr2 | reg::kCapPitchlock | reg::kCap3d | reg::kCapCap2Register;
  c.capabilities2 = 0;
  return c;
}

struct Rig : IVmwSvgaIrqListener, IVmwSvgaCbDropHook {
  explicit Rig(const DeviceConfig& c) : device(c), registers(c.personality, device), irq(registers, time), cbs(registers, arena, irq),
                                          fences(registers, nullptr, irq, time) {
    device.arena = &arena;
  }
  ~Rig() { irq.uninstall(); }   // (the thread half calls into the members below: stop it before they go)
  void on_irq_flags(uint32_t flags) override {
    if (flags & (reg::kIrqflagCommandBuffer | reg::kIrqflagError)) cbs.process();
    if (flags & (reg::kIrqflagAnyFence | reg::kIrqflagRegFenceGoal)) fences.update();
  }
  void buffer_dropped() override {
    ++drops;
    fences.note_commands_lost();
  }
  bool bring_up(bool with_line, bool pool = true) {
    if (identify(registers, nullptr, true, info) != IdentifyStatus::Ok) return false;
    const VmwSvgaEnableResult enabled = enable_device(registers, info, nullptr, false, saved);
    if (enabled.status != EnableStatus::Ok) return false;
    if (with_line) device.interrupt_line = [this] { (void)lines.raise(irq.line()); };
    (void)irq.install(info.has(reg::kCapIrqmask), with_line ? &lines : nullptr, with_line ? &target : nullptr, this);
    cbs.set_drop_hook(this);
    if (cbs.start(info) != CbStatus::Ok) return false;
    if (pool && cbs.enable_pool() != CbStatus::Ok) return false;
    fences.start(info, enabled.fence, &cbs);
    return true;
  }

  DmaArena arena;
  FakeVmwSvgaDevice device;
  VmwSvgaRegisterFile registers;
  FakeDriverTime time;
  FakeInterruptLines lines;
  Target target;
  VmwSvgaIrq irq;
  VmwSvgaCommandBuffers cbs;
  VmwSvgaFences fences;
  VmwSvgaDeviceInfo info;
  VmwSvgaSavedRegisters saved;
  std::atomic<int> drops{0};
};

struct Stream {
  std::vector<uint8_t> bytes;
  void word(uint32_t w) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(w >> (8 * i)));
  }
  Stream& fence(uint32_t v) {
    word(cmd::kFence);
    word(v);
    return *this;
  }
  Stream& nop() {
    word(cmd::kNop);
    return *this;
  }
  Stream& nop_error() {
    word(cmd::kNopError);
    return *this;
  }
  Stream& update(uint32_t x) {
    word(cmd::kUpdate);
    word(x);
    word(0);
    word(1);
    word(1);
    return *this;
  }
  ConstByteView view() const { return ConstByteView(bytes.data(), bytes.size()); }
};

std::vector<uint32_t> executed_fences(const FakeVmwSvgaDevice& d) {
  std::vector<uint32_t> out;
  for (const auto& e : d.executed)
    if (e.id == cmd::kFence) out.push_back(e.words[1]);
  return out;
}

void test_start_and_header() {
  Rig rig(svga3_config());
  CHECK(rig.bring_up(false, false));
  CHECK(rig.device.device_commands.size() == 1);
  CHECK(rig.device.device_commands[0] == (std::vector<uint32_t>{def::kDcCmdStartStopContext, 1, 0}));   // 7.1 step 15.3
  CHECK(rig.device.context_running(0) && rig.device.context_running(1));
  CHECK(rig.device.reg_value(reg::kRegIrqmask) == reg::kIrqflagError);                                  // 15.2
  CHECK(!rig.cbs.has_pool());

  // Before the pool: inline buffers only.
  Stream small;
  small.update(5).fence(9);
  const size_t first = rig.device.register_writes.size();
  CHECK(rig.cbs.submit(0, small.view()) == CbStatus::Ok);
  const auto& sub = rig.device.submissions.back();
  CHECK(sub.context == 0 && sub.status == def::kCbStatusNone);
  // COMMAND_HIGH, then COMMAND_LOW with the context in bits 5..0.
  std::vector<std::pair<uint32_t, uint32_t>> cmdw;
  for (size_t i = first; i < rig.device.register_writes.size(); ++i)
    if (rig.device.register_writes[i].first == reg::kRegCommandHigh || rig.device.register_writes[i].first == reg::kRegCommandLow)
      cmdw.push_back(rig.device.register_writes[i]);
  CHECK(cmdw.size() == 2 && cmdw[0].first == reg::kRegCommandHigh && cmdw[1].first == reg::kRegCommandLow);
  CHECK(cmdw[0].second == static_cast<uint32_t>(sub.header >> 32) && cmdw[1].second == static_cast<uint32_t>(sub.header));
  CHECK(rig.device.mem32(sub.header + Header::status) == def::kCbStatusCompleted);
  CHECK(rig.device.mem32(sub.header + Header::flags) == 0);
  CHECK(rig.device.mem32(sub.header + Header::length) == small.bytes.size());
  CHECK(rig.device.mem64(sub.header + Header::ptr) == sub.header + 64);                 // inline: right after the header
  CHECK(rig.device.mem64(sub.header + Header::id) != 0);
  CHECK(rig.device.mem32(sub.header + Header::offset) == 0 && rig.device.mem32(sub.header + Header::dxContext) == 0);
  CHECK(executed_fences(rig.device) == std::vector<uint32_t>{9});
  rig.cbs.process();
  CHECK(rig.cbs.in_flight(0) == 0);
  CHECK(rig.cbs.statistics().completed == 1);

  // A command above 960 bytes needs the pool.
  Stream big;
  for (int i = 0; i < 300; ++i) big.nop();
  CHECK(rig.cbs.submit(0, big.view()) == CbStatus::Ok);   // 1200 bytes of single NOPs: split into inline buffers
  Stream one_large;
  one_large.word(cmd::k3dSurfaceDestroy);                   // a 3D command of 2000 bytes (trailing data allowed after the fixed body)
  one_large.word(1996);
  one_large.word(1);
  for (int i = 0; i < 498; ++i) one_large.word(0);
  CHECK(rig.cbs.submit(0, one_large.view()) == CbStatus::NoMemory);
  CHECK(rig.cbs.enable_pool() == CbStatus::Ok);
  CHECK(rig.cbs.submit(0, one_large.view()) == CbStatus::Ok);
  const auto& pooled = rig.device.submissions.back();
  CHECK(rig.device.mem64(pooled.header + Header::ptr) != pooled.header + 64);
  CHECK(rig.device.mem32(pooled.header + Header::length) == 2004);

  // Bad input.
  Stream unknown;
  unknown.word(7);   // not a defined 2D id
  CHECK(rig.cbs.submit(0, unknown.view()) == CbStatus::BadStream);
  CHECK(rig.cbs.submit(0, ConstByteView()) == CbStatus::BadStream);
  CHECK(rig.cbs.submit(1, small.view()) == CbStatus::BadContext);   // no HP_CMD_QUEUE
  CHECK(rig.cbs.submit(5, small.view()) == CbStatus::BadContext);
  CHECK(rig.cbs.start_queue(0) == CbStatus::BadContext);
}

void test_dx_context_and_context_one() {
  DeviceConfig c = svga3_config();
  c.capabilities |= reg::kCapHpCmdQueue;
  Rig rig(c);
  CHECK(rig.bring_up(false));
  Stream s;
  s.fence(3);
  CHECK(rig.cbs.submit(0, s.view(), 7) == CbStatus::Ok);
  const auto& sub = rig.device.submissions.back();
  CHECK(rig.device.mem32(sub.header + Header::flags) == def::kCbFlagDxContext);
  CHECK(rig.device.mem32(sub.header + Header::dxContext) == 7);
  CHECK(rig.device.mem32(sub.header + Header::status) == def::kCbStatusCompleted);
  CHECK(rig.cbs.submit(1, s.view()) == CbStatus::Ok);
  CHECK(rig.device.submissions.back().context == 1);
  CHECK(rig.device.executed.back().source == 1);
}

void test_start_failures() {
  {
    Rig rig(svga3_config());
    rig.device.refuse_device_context = true;
    CHECK(identify(rig.registers, nullptr, true, rig.info) == IdentifyStatus::Ok);
    (void)rig.irq.install(true, nullptr, nullptr, &rig);
    const uint64_t live = rig.arena.live_device_allocations();
    CHECK(rig.cbs.start(rig.info) == CbStatus::DeviceRefused);
    CHECK(rig.device.reg_value(reg::kRegIrqmask) == 0 && rig.irq.enabled() == 0);
    CHECK(rig.arena.live_device_allocations() == live);
    CHECK(!rig.cbs.running());
    Stream s;
    s.nop();
    CHECK(rig.cbs.submit(0, s.view()) == CbStatus::NotStarted);
  }
  {
    DeviceConfig c = svga3_config();
    c.capabilities &= ~reg::kCapCommandBuffers;
    Rig rig(c);
    CHECK(identify(rig.registers, nullptr, true, rig.info) == IdentifyStatus::Ok);
    CHECK(rig.cbs.start(rig.info) == CbStatus::NotStarted);
  }
  // Memory running out at every allocation of start() and enable_pool().
  for (uint32_t n = 0;; ++n) {
    Rig rig(svga3_config());
    CHECK(identify(rig.registers, nullptr, true, rig.info) == IdentifyStatus::Ok);
    (void)rig.irq.install(true, nullptr, nullptr, &rig);
    const uint64_t live = rig.arena.live_device_allocations();
    rig.arena.fail_after(n, true);
    const CbStatus started = rig.cbs.start(rig.info);
    if (started != CbStatus::Ok) {
      CHECK(started == CbStatus::NoMemory);
      CHECK(rig.arena.live_device_allocations() == live);
      CHECK(rig.irq.enabled() == 0);
      continue;
    }
    const CbStatus pooled = rig.cbs.enable_pool();
    rig.arena.clear_failures();
    if (pooled != CbStatus::Ok) {
      CHECK(pooled == CbStatus::NoMemory);
      Stream s;
      s.fence(1);
      CHECK(rig.cbs.submit(0, s.view()) == CbStatus::Ok);   // inline buffers keep working
      (void)rig.cbs.stop();
      CHECK(rig.arena.live_device_allocations() == live);
      continue;
    }
    (void)rig.cbs.stop();
    CHECK(rig.arena.live_device_allocations() == live);
    CHECK(n == 2);   // two allocations: slots, pool
    break;
  }
}

void test_in_flight_limit_and_pending() {
  Rig rig(svga3_config());
  CHECK(rig.bring_up(false));
  rig.device.cb_hold = true;
  Stream s;
  s.fence(1);
  for (int i = 0; i < 31; ++i) CHECK(rig.cbs.submit(0, s.view()) == CbStatus::Ok);
  CHECK(rig.cbs.in_flight(0) == 31 && rig.device.queued(0) == 31);
  CHECK(rig.cbs.submit(0, s.view()) == CbStatus::Ok);   // kept back: never a 32nd in flight
  CHECK(rig.cbs.in_flight(0) == 31 && rig.cbs.pending(0) == 1);
  // No room at all: the submitter waits; the device runs the queue after 2 ms.
  rig.time.at(2000, [&] { rig.device.run_command_buffers(); });
  CHECK(rig.cbs.submit(0, s.view()) == CbStatus::Ok);
  rig.device.run_command_buffers();
  CHECK(rig.cbs.drain());
  CHECK(rig.cbs.in_flight(0) == 0 && rig.cbs.pending(0) == 0);
  CHECK(executed_fences(rig.device).size() == 33);
  CHECK(rig.device.reg_value(reg::kRegIrqmask) == reg::kIrqflagError);   // COMMAND_BUFFER only while buffers are in flight
  // A device that never runs them: the submitter gives up after 10 s.
  for (int i = 0; i < 32; ++i) CHECK(rig.cbs.submit(0, s.view()) == CbStatus::Ok);
  const uint64_t t0 = rig.time.now_us();
  CHECK(rig.cbs.submit(0, s.view()) == CbStatus::TimedOut);
  CHECK(rig.time.now_us() - t0 >= VmwSvgaCommandBuffers::kRoomTimeoutUs);
}

void test_queue_full_and_refusals() {
  Rig rig(svga3_config());
  CHECK(rig.bring_up(false));
  Stream s;
  s.fence(4);
  rig.device.queue_full_next = 1;
  CHECK(rig.cbs.submit(0, s.view()) == CbStatus::Ok);
  CHECK(rig.cbs.pending(0) == 1 && rig.cbs.in_flight(0) == 0);
  CHECK(rig.cbs.statistics().queue_full == 1);
  rig.cbs.process();   // sent again
  CHECK(rig.cbs.pending(0) == 0);
  CHECK(executed_fences(rig.device) == std::vector<uint32_t>{4});

  rig.device.submission_error_next = 1;
  CHECK(rig.cbs.submit(0, s.view()) == CbStatus::DeviceRefused);
  rig.cbs.process();
  CHECK(rig.cbs.pending(0) == 0 && rig.cbs.in_flight(0) == 0);

  rig.device.header_error_next = 1;
  CHECK(rig.cbs.submit(0, s.view()) == CbStatus::Ok);   // accepted by the submission; the header error comes as a completion
  rig.cbs.process();
  CHECK(rig.cbs.statistics().header_errors == 1);
  for (int i = 0; i < 1000 && rig.drops == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));   // (the hook may run on the irq thread)
  CHECK(rig.drops == 1);
}

void test_error_recovery() {
  Rig rig(svga3_config());
  CHECK(rig.bring_up(false));
  rig.device.cb_hold = true;
  Stream a, b, c;
  a.fence(1).nop_error().fence(2);
  b.fence(3);
  c.fence(4);
  CHECK(rig.cbs.submit(0, a.view()) == CbStatus::Ok);
  const uint64_t a_header = rig.device.submissions.back().header;
  const uint64_t a_commands = rig.device.mem64(a_header + Header::ptr);
  CHECK(rig.cbs.submit(0, b.view()) == CbStatus::Ok);
  CHECK(rig.cbs.submit(0, c.view()) == CbStatus::Ok);
  rig.device.run_command_buffers();   // A fails at offset 8; the context stops with B and C queued
  CHECK(rig.device.mem32(a_header + Header::status) == def::kCbStatusCommandError);
  CHECK(rig.device.mem32(a_header + Header::errorOffset) == 8);
  CHECK(!rig.device.context_running(0));
  const size_t dc_before = rig.device.device_commands.size();
  rig.cbs.process();
  // PREEMPT {0, 0}, then START_STOP_CONTEXT {1, 0}.
  CHECK(rig.device.device_commands.size() == dc_before + 2);
  CHECK(rig.device.device_commands[dc_before] == (std::vector<uint32_t>{def::kDcCmdPreempt, 0, 0}));
  CHECK(rig.device.device_commands[dc_before + 1] == (std::vector<uint32_t>{def::kDcCmdStartStopContext, 1, 0}));
  // A again, trimmed past the failing command, then B, then C.
  CHECK(rig.device.queued(0) == 3);
  const auto& resent = rig.device.submissions[rig.device.submissions.size() - 3];
  CHECK(resent.header == a_header);
  CHECK(rig.device.mem64(a_header + Header::ptr) == a_commands + 12);
  CHECK(rig.device.mem32(a_header + Header::length) == 8);
  CHECK(rig.device.mem32(a_header + Header::errorOffset) == 0 && rig.device.mem32(a_header + Header::offset) == 0);
  rig.device.run_command_buffers();
  CHECK(rig.cbs.drain());
  CHECK(executed_fences(rig.device) == (std::vector<uint32_t>{1, 2, 3, 4}));   // nothing lost, nothing twice, in order
  const auto st = rig.cbs.statistics();
  CHECK(st.command_errors == 1 && st.preempted == 2 && st.dropped == 0);
  CHECK(rig.drops == 0);
}

void test_error_drops_buffer_and_replaces_fence() {
  Rig rig(svga3_config());
  CHECK(rig.bring_up(false));
  // The fence sits behind the failing command at the end of the buffer: the buffer is dropped, the fence is lost, and the next wait emits a new one.
  rig.device.cb_hold = true;
  Stream a;
  a.nop_error();
  CHECK(rig.cbs.submit(0, a.view()) == CbStatus::Ok);
  uint64_t f = 0;
  CHECK(rig.fences.emit(&f) == FenceEmitStatus::Ok);   // in its own buffer, queued behind A
  rig.device.run_command_buffers();                     // A fails; the fence buffer stays queued (context stopped)
  rig.device.cb_hold = false;
  CHECK(rig.fences.wait(f) == FenceStatus::Done);
  // The drop hook runs after the scan that dropped A (on the interrupt layer's thread): wait for it.
  for (int i = 0; i < 1000 && rig.drops == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(rig.drops == 1);
  CHECK(rig.cbs.statistics().dropped == 1);
  CHECK(rig.device.context_running(0));
  // After a drop the next wait emits a replacement fence first: a waiter whose fence was in lost commands is released by it.
  rig.device.cb_hold = true;
  uint64_t g = 0;
  CHECK(rig.fences.emit(&g) == FenceEmitStatus::Ok);
  const uint64_t before = rig.fences.replacement_fences();
  rig.fences.note_commands_lost();
  rig.time.at(1000, [&] { rig.device.run_command_buffers(); });
  CHECK(rig.fences.wait(g) == FenceStatus::Done);
  CHECK(rig.fences.replacement_fences() == before + 1);
}

void test_partial_complete() {
  DeviceConfig c = svga3_config();
  c.capabilities |= reg::kCapHpCmdQueue;
  Rig rig(c);
  CHECK(rig.bring_up(false));
  Stream a;
  a.fence(1).fence(2).fence(3);
  rig.device.stop_after_bytes = 8;
  CHECK(rig.cbs.submit(0, a.view()) == CbStatus::Ok);   // runs F1, stops with PARTIAL_COMPLETE at 8
  CHECK(executed_fences(rig.device) == std::vector<uint32_t>{1});
  CHECK(rig.cbs.empty_context_queue(0) == CbStatus::BadContext);   // the queue is not stopped from the driver's side
  CHECK(rig.cbs.async_stop_queue(0) == CbStatus::Ok);
  CHECK(rig.cbs.empty_context_queue(0) == CbStatus::Ok);
  CHECK(rig.cbs.pending(0) == 1 && rig.cbs.in_flight(0) == 0);
  CHECK(rig.cbs.statistics().partial == 1);
  CHECK(rig.cbs.start_queue(0) == CbStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(executed_fences(rig.device) == (std::vector<uint32_t>{1, 2, 3}));
  const auto& dc = rig.device.device_commands;
  CHECK(dc[dc.size() - 3] == (std::vector<uint32_t>{def::kDcCmdAsyncStopQueue, 0}));
  CHECK(dc[dc.size() - 2] == (std::vector<uint32_t>{def::kDcCmdEmptyContextQueue, 0}));
  CHECK(dc[dc.size() - 1] == (std::vector<uint32_t>{def::kDcCmdStartQueue, 0}));
  // PREEMPT and START_STOP_CONTEXT as plain calls.
  CHECK(rig.cbs.preempt(true) == CbStatus::Ok);
  CHECK(dc.back() == (std::vector<uint32_t>{def::kDcCmdPreempt, 0, 1}));
  CHECK(rig.cbs.start_stop_context(false) == CbStatus::Ok);
  CHECK(!rig.device.context_running(0));
  CHECK(rig.cbs.start_stop_context(true) == CbStatus::Ok);
}

void test_split_at_512k() {
  Stream nops;
  for (int i = 0; i < 700 * 256; ++i) nops.nop();   // 700 KiB
  {
    Rig rig(svga3_config());
    CHECK(rig.bring_up(false));
    CHECK(rig.cbs.max_buffer_bytes() == 512 * 1024);
    const size_t before = rig.device.submissions.size();
    CHECK(rig.cbs.submit(0, nops.view()) == CbStatus::Ok);
    CHECK(rig.device.submissions.size() == before + 2);
    uint64_t total = 0;
    for (size_t i = before; i < rig.device.submissions.size(); ++i) {
      const uint32_t length = rig.device.submissions[i].length;
      CHECK(length <= 512 * 1024);
      total += length;
    }
    CHECK(total == nops.bytes.size());
  }
  {
    DeviceConfig c = svga3_config();
    c.capabilities2 = reg::kCap2CbMaxSize4mb;
    Rig rig(c);
    CHECK(rig.bring_up(false));
    const size_t before = rig.device.submissions.size();
    CHECK(rig.cbs.submit(0, nops.view()) == CbStatus::Ok);
    CHECK(rig.device.submissions.size() == before + 1);   // one buffer (bounded by the 1 MiB pool)
  }
}

void test_stop() {
  {
    Rig rig(svga3_config());
    const uint64_t live = rig.arena.live_device_allocations();
    CHECK(rig.bring_up(false));
    Stream s;
    s.fence(1);
    CHECK(rig.cbs.submit(0, s.view()) == CbStatus::Ok);
    CHECK(rig.cbs.stop());
    CHECK(rig.device.device_commands.back() == (std::vector<uint32_t>{def::kDcCmdStartStopContext, 0, 0}));
    CHECK(rig.device.reg_value(reg::kRegIrqmask) == 0);
    CHECK(rig.arena.live_device_allocations() == live);
    CHECK(rig.cbs.submit(0, s.view()) == CbStatus::NotStarted);
  }
  {  // buffers that never complete: 10 s, then taken back and dropped
    Rig rig(svga3_config());
    const uint64_t live = rig.arena.live_device_allocations();
    CHECK(rig.bring_up(false));
    rig.device.cb_hold = true;
    Stream s;
    s.fence(1);
    CHECK(rig.cbs.submit(0, s.view()) == CbStatus::Ok);
    const uint64_t t0 = rig.time.now_us();
    CHECK(!rig.cbs.stop());
    CHECK(rig.time.now_us() - t0 >= VmwSvgaCommandBuffers::kDrainTimeoutUs);
    const auto& dc = rig.device.device_commands;
    CHECK(dc[dc.size() - 2] == (std::vector<uint32_t>{def::kDcCmdPreempt, 0, 0}));
    CHECK(dc.back() == (std::vector<uint32_t>{def::kDcCmdStartStopContext, 0, 0}));
    CHECK(rig.device.queued(0) == 0);
    CHECK(rig.drops == 1);
    CHECK(rig.arena.live_device_allocations() == live);
  }
}

void test_fences_through_command_buffers() {
  DeviceConfig c = svga3_config();
  c.capabilities2 = reg::kCap2ExtraRegs;
  Rig rig(c);
  CHECK(rig.bring_up(true));
  CHECK(rig.fences.emits_commands() && rig.fences.uses_goal());
  rig.device.cb_hold = true;
  uint64_t f = 0;
  CHECK(rig.fences.emit(&f) == FenceEmitStatus::Ok);
  const uint32_t sequence = rig.fences.last_sequence();
  std::thread device_thread([&] {
    for (int i = 0; i < 2000 && (rig.device.reg_value(reg::kRegIrqmask) & reg::kIrqflagRegFenceGoal) == 0; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    rig.device.run_command_buffers();
  });
  CHECK(rig.fences.wait(f) == FenceStatus::Done);
  device_thread.join();
  CHECK(rig.device.reg_value(reg::kRegFenceGoal) == sequence);   // SVGA_REG_FENCE_GOAL = the sequence
  CHECK(rig.device.fence_register == sequence);
  CHECK((rig.irq.seen() & reg::kIrqflagRegFenceGoal) != 0);
  CHECK((rig.device.reg_value(reg::kRegIrqmask) & reg::kIrqflagRegFenceGoal) == 0);
}

void test_threads() {
  DeviceConfig c = svga3_config();
  c.capabilities |= reg::kCapHpCmdQueue;
  Rig rig(c);
  CHECK(rig.bring_up(true));
  std::atomic<int> done{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([&, t] {
      Stream s;
      s.update(static_cast<uint32_t>(t)).nop();
      for (int i = 0; i < 40; ++i) {
        if (rig.cbs.submit(static_cast<uint32_t>(t & 1), s.view()) != CbStatus::Ok) return;
        uint64_t f = 0;
        if (rig.fences.emit(&f) != FenceEmitStatus::Ok) return;
        if (rig.fences.wait(f) == FenceStatus::Done) ++done;
      }
    });
  for (std::thread& t : threads) t.join();
  CHECK(done == 160);
  CHECK(rig.cbs.drain());
  CHECK(rig.cbs.statistics().command_errors == 0);
  CHECK(rig.cbs.stop());
}

}  // namespace

int main() {
  test_start_and_header();
  test_dx_context_and_context_one();
  test_start_failures();
  test_in_flight_limit_and_pending();
  test_queue_full_and_refusals();
  test_error_recovery();
  test_error_drops_buffer_and_replaces_fence();
  test_partial_complete();
  test_split_at_512k();
  test_stop();
  test_fences_through_command_buffers();
  test_threads();
  if (g_failed) {
    printf("VmwSvgaCommandBufferTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VmwSvgaCommandBufferTest: all passed\n");
  return 0;
}
