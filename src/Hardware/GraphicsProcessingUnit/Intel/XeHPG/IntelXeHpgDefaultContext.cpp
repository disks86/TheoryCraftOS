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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDefaultContext.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandTables.hpp"

namespace hardware::intel_xehpg {

using intel_mem::EngineClass;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using intel_mem::RegisterWrite;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;

bool direct(const WaEntry& e) { return (e.reg_flags & kWaRegMasked) != 0 || e.full_value(); }

// The steering of a read-modify-write source: false (and *steer false) for a register that is read plainly.
bool steering_for(const XeHpgIdentity& identity, const XeHpgTopology& topology, const XeHpgEngine& engine, const WaEntry& e, bool* steer,
                  uint32_t* value) {
  *steer = false;
  if ((e.reg_flags & kWaRegMcr) == 0) return true;
  const McrType type = mcr_type(identity, engine.gt, e.offset);
  if (type == McrType::None || type == McrType::Implicit) return true;
  SteerTarget target;
  if (!steer_target(identity, topology, type, &target)) return false;
  *steer = true;
  *value = cs_steering_value(target);
  return true;
}

constexpr uint32_t kRmwDwords = 3 + 9 + 9 + 3;   // LRR in, LRI of GPR1 / GPR2, MI_MATH of 8, LRR out
constexpr uint32_t kSteerDwords = 3;

}  // namespace

bool needs_default_state_headers(const XeHpgIdentity& identity, const XeHpgEngine& engine) {
  const uint16_t v = identity.graphics_version;
  return engine.engine_class == EngineClass::Render && (v == 1255 || (v >= 1270 && v <= 2004));
}

uint32_t default_context_batch_dwords(const XeHpgIdentity& identity, const XeHpgTopology& topology, const XeHpgEngine& engine,
                                      const WaRegisterList& list) {
  uint32_t direct_count = 0, rmw = 0, steered = 0;
  for (const WaEntry& e : list.entries()) {
    if (direct(e)) {
      ++direct_count;
      continue;
    }
    ++rmw;
    bool steer = false;
    uint32_t value = 0;
    if (steering_for(identity, topology, engine, e, &steer, &value) && steer) ++steered;
  }
  uint32_t n = direct_count ? 1 + 2 * direct_count : 0;
  n += rmw * kRmwDwords + steered * kSteerDwords;
  if (rmw) n += 1 + 2 * (6 + (steered ? 1 : 0));   // GPR0-2 both halves, the steering register
  if (needs_default_state_headers(identity, engine)) n += kDefaultContextCommandDwords;
  n += 1;
  return (n + 1) & ~1u;
}

XeHpgStatus build_default_context_batch(const XeHpgIdentity& identity, const XeHpgTopology& topology, const XeHpgEngine& engine,
                                        const WaRegisterList& list, ArrayView<uint32_t> page, uint32_t* bytes) {
  *bytes = 0;
  if (!identity.valid() || topology.gt != engine.gt) [[unlikely]] return XeHpgStatus::BadArgument;
  if (list.size() > 126) [[unlikely]] return XeHpgStatus::BadArgument;   // one MI_LOAD_REGISTER_IMM holds at most 126 registers
  for (const WaEntry& e : list.entries()) {
    bool steer = false;
    uint32_t value = 0;
    if (!direct(e) && !steering_for(identity, topology, engine, e, &steer, &value)) [[unlikely]] return XeHpgStatus::Invalid;
  }
  const uint32_t total = default_context_batch_dwords(identity, topology, engine, list);
  if (page.size() < total) [[unlikely]] return XeHpgStatus::NoSpace;
  IntelMemCommandWriter w(page.first(total));
  const intel_mem::IntelMemCommands mi(identity.mem());
  bool ok = true;
  auto step = [&](MemStatus st) { ok = ok && st == MemStatus::Ok; };

  // 2a. Every masked or full-value register in one MI_LOAD_REGISTER_IMM.
  RegisterWrite writes[WaRegisterList::kCapacity];
  uint32_t n = 0;
  for (const WaEntry& e : list.entries())
    if (direct(e)) writes[n++] = RegisterWrite{e.offset, (e.reg_flags & kWaRegMasked) ? e.masked_value() : e.set};
  if (n) step(mi.load_register_imm(w, ArrayView<const RegisterWrite>(writes, n)));

  // 2b. Read-modify-write through the GPRs: (GPR0 & ~GPR1) | GPR2.
  uint32_t rmw = 0;
  bool any_steered = false;
  for (const WaEntry& e : list.entries()) {
    if (direct(e)) continue;
    ++rmw;
    bool steer = false;
    uint32_t steering = 0;
    (void)steering_for(identity, topology, engine, e, &steer, &steering);
    if (steer) {
      any_steered = true;
      step(mi.load_register_imm(w, kCsMmioGroupInstanceSelect, steering, true));
    }
    step(mi.load_register_reg(w, e.offset, kCsGpr0, false, true));
    const RegisterWrite masks[4] = {{kCsGpr1, e.clear}, {kCsGpr1 + 4, 0}, {kCsGpr2, e.set}, {kCsGpr2 + 4, 0}};
    step(mi.load_register_imm(w, ArrayView<const RegisterWrite>(masks), true));
    const uint32_t math[9] = {kMiMathHeader | (8 - 1),
                              alu(kAluLoad, kAluSrcA, 0),    alu(kAluLoadInv, kAluSrcB, 1), alu(kAluAnd, 0, 0), alu(kAluStore, 0, kAluAccu),
                              alu(kAluLoad, kAluSrcA, 0),    alu(kAluLoad, kAluSrcB, 2),    alu(kAluOr, 0, 0),  alu(kAluStore, 0, kAluAccu)};
    ok = ok && w.emit(ArrayView<const uint32_t>(math));
    step(mi.load_register_reg(w, kCsGpr0, e.offset, true, false));
  }
  if (rmw) {
    RegisterWrite zero[7] = {{kCsGpr0, 0}, {kCsGpr0 + 4, 0}, {kCsGpr1, 0}, {kCsGpr1 + 4, 0}, {kCsGpr2, 0}, {kCsGpr2 + 4, 0},
                             {kCsMmioGroupInstanceSelect, 0}};
    step(mi.load_register_imm(w, ArrayView<const RegisterWrite>(zero, any_steered ? 7 : 6), true));
  }

  // 3. The 3D state headers with zero bodies (Wa_14019789679).
  if (needs_default_state_headers(identity, engine)) {
    for (const DefaultContextCommand& c : kDefaultContextCommands) {
      ok = ok && w.emit(c.header);
      for (uint32_t i = 1; i < c.dwords && ok; ++i) ok = w.emit(0u);
    }
  }
  ok = ok && w.emit(cmd::mi_batch_buffer_end::kHeader);
  if (ok && (w.count() & 1) != 0) ok = w.emit(0u);
  if (!ok || w.count() != total) [[unlikely]] return XeHpgStatus::NoSpace;
  driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(w.written())));
  *bytes = total * 4;
  return XeHpgStatus::Ok;
}

XeHpgStatus emit_recording_ring(uint64_t batch_ggtt, IntelMemCommandWriter& w) {
  if ((batch_ggtt & 3) != 0 || batch_ggtt >= k4G) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!w.room(kRecordingRingDwords)) [[unlikely]] return XeHpgStatus::NoSpace;
  // Address Space Indicator 0: the GGTT (a privileged batch).
  const uint32_t ring[kRecordingRingDwords] = {cmd::mi_batch_buffer_start::kHeader, static_cast<uint32_t>(batch_ggtt), 0u, 0u};
  return w.emit(ArrayView<const uint32_t>(ring)) ? XeHpgStatus::Ok : XeHpgStatus::NoSpace;
}

// ---------------------------------------------------------------- the recorder

XeHpgStatus XeHpgDefaultContextRecorder::prepare(const XeHpgIdentity& identity, const XeHpgTopology& topology, const XeHpgEngine& engine,
                                                 const WaRegisterList& list, const XeHpgContextParams& params, ArrayView<uint32_t> image,
                                                 ArrayView<uint32_t> ring, uint64_t batch_ggtt, ArrayView<uint32_t> batch) {
  stage_ = Stage::Idle;
  context_.reset();
  intel_mem::ContextSetup setup;
  if (XeHpgStatus st = context_setup(identity, engine, params, &setup); st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (ring.size() * 4 < params.ring_size) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t bytes = 0;
  if (XeHpgStatus st = build_default_context_batch(identity, topology, engine, list, batch, &bytes); st != XeHpgStatus::Ok) [[unlikely]] return st;
  IntelMemCommandWriter w(ring.first(params.ring_size / 4));
  if (XeHpgStatus st = emit_recording_ring(batch_ggtt, w); st != XeHpgStatus::Ok) [[unlikely]] return st;
  driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(w.written())));
  context_.emplace(identity.mem());
  if (MemStatus st = context_.value().create(setup, image); st != MemStatus::Ok) [[unlikely]] {
    context_.reset();
    return from_mem_status(st);
  }
  identity_ = identity;
  image_ggtt_ = params.image_ggtt;
  tail_ = static_cast<uint32_t>(w.count() * 4);
  stage_ = Stage::Prepared;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgDefaultContextRecorder::recording_submission(uint32_t software_id, uint64_t* descriptor, uint32_t* tail) {
  if (stage_ != Stage::Prepared || !context_.has_value()) [[unlikely]] return XeHpgStatus::NotReady;
  bool force = false;
  if (MemStatus st = context_.value().set_tail(tail_, &force); st != MemStatus::Ok) [[unlikely]] return from_mem_status(st);
  if (XeHpgStatus st = context_descriptor(identity_, image_ggtt_, software_id, force, descriptor); st != XeHpgStatus::Ok) [[unlikely]] return st;
  *tail = tail_;
  stage_ = Stage::Submitted;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgDefaultContextRecorder::capture() {
  if (stage_ != Stage::Submitted || !context_.has_value()) [[unlikely]] return XeHpgStatus::NotReady;
  if (MemStatus st = golden_.capture(context_.value()); st != MemStatus::Ok) [[unlikely]] return from_mem_status(st);
  stage_ = Stage::Captured;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgDefaultContextRecorder::capture(intel_mem::IntelMemGoldenContext& into) {
  if (stage_ != Stage::Submitted || !context_.has_value()) [[unlikely]] return XeHpgStatus::NotReady;
  if (MemStatus st = into.capture(context_.value()); st != MemStatus::Ok) [[unlikely]] return from_mem_status(st);
  stage_ = Stage::Captured;
  return XeHpgStatus::Ok;
}

// ---------------------------------------------------------------- 10.2 step 4 on the direct port

XeHpgStatus idle_context_descriptor(const XeHpgIdentity& identity, uint64_t image_ggtt, uint64_t* out) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (image_ggtt == 0 || (image_ggtt & 0xFFF) != 0 || image_ggtt >= k4G) [[unlikely]] return XeHpgStatus::BadArgument;
  intel_mem::DescriptorFields f;
  f.context = image_ggtt;
  f.software_id = XeHpgSoftwareIds::kIdle;
  f.privileged = true;
  return from_mem_status(intel_mem::encode_descriptor(identity.mem(), f, out));
}

namespace {

constexpr uint32_t kRecordingTag = 1, kIdleTag = 2;

// Waits until the context with `tag` has left the engine and nothing runs any more (one context at a time, 10.3). `*completed` says
// whether it left complete.
XeHpgStatus wait_switched_out(intel_mem::IntelMemExeclistEngine& port, driver::ITimeSource& time, uint32_t tag, bool* completed) {
  bool out = false, idle = false;
  MemStatus failure = MemStatus::Ok;
  *completed = false;
  intel_mem::ExeclistEvent events[intel_mem::IntelMemExeclistEngine::kMaxEvents];
  auto ready = [&] {
    uint32_t count = 0;
    failure = port.process_csb(ArrayView<intel_mem::ExeclistEvent>(events), &count);
    if (failure != MemStatus::Ok) [[unlikely]] return true;
    for (uint32_t i = 0; i < count; ++i) {
      const intel_mem::ExeclistEvent& e = events[i];
      if (e.kind == intel_mem::ExeclistEventKind::SwitchedOut && e.tag == tag) {
        out = true;
        *completed = e.completed;
      }
      idle = idle || (out && e.kind == intel_mem::ExeclistEventKind::Idle);
    }
    return out && idle;
  };
  if (!driver::IRegisterSpace::poll(time, kRecordingTimeoutUs, 10, ready)) [[unlikely]] return XeHpgStatus::Timeout;
  if (failure != MemStatus::Ok) [[unlikely]] return from_mem_status(failure);
  return XeHpgStatus::Ok;
}

}  // namespace

XeHpgStatus run_default_context_recording(XeHpgDefaultContextRecorder& recorder, intel_mem::IntelMemExeclistEngine& port,
                                          uint32_t software_id, uint64_t idle_descriptor, driver::ITimeSource& time,
                                          intel_mem::IntelMemGoldenContext& golden) {
  if (recorder.stage() != XeHpgDefaultContextRecorder::Stage::Prepared) [[unlikely]] return XeHpgStatus::NotReady;
  if ((idle_descriptor & intel_mem::kDescriptorValid) == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  uint64_t descriptor = 0;
  uint32_t tail = 0;
  XeHpgStatus st = recorder.recording_submission(software_id, &descriptor, &tail);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  // The recording context: the batch of steps 2 and 3.
  const intel_mem::ExeclistElement recording[1] = {{descriptor, kRecordingTag}};
  st = from_mem_status(port.submit(ArrayView<const intel_mem::ExeclistElement>(recording)));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  bool completed = false;
  st = wait_switched_out(port, time, kRecordingTag, &completed);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (!completed) [[unlikely]] return XeHpgStatus::Invalid;
  // Step 4: the idle context on the same engine, so that the recording context is switched out and saved.
  const intel_mem::ExeclistElement idle[1] = {{idle_descriptor, kIdleTag}};
  st = from_mem_status(port.submit(ArrayView<const intel_mem::ExeclistElement>(idle)));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = wait_switched_out(port, time, kIdleTag, &completed);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (!completed) [[unlikely]] return XeHpgStatus::Invalid;
  // Step 5.
  return recorder.capture(golden);
}

}  // namespace hardware::intel_xehpg
