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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpContextState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_xelp {

using intel_mem::Domain;
using intel_mem::DomainMask;
using intel_mem::EngineClass;
using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }

constexpr uint32_t kRingModeDisableLegacy = 1u << 3;   // 5.2: execlists on
constexpr uint32_t kRingModePreParserStop = 1u << 10;  // 5.2 / 15.4: Wa_22011802037
constexpr uint32_t kStopRing = 1u << 8;
constexpr uint32_t kModeIdle = 1u << 9;

// 15.4: the idle wait, the forced-wakeup wait.
constexpr uint64_t kIdleSpinUs = 1'000, kIdleWaitUs = 100'000, kIdlePollUs = 100;
constexpr uint64_t kWakeSettleUs = 1, kWakeWaitUs = 5'000, kWakePollUs = 10;

// 10.2: ring sizes the RING_CTL field can describe.
constexpr uint32_t kRingMin = 4096, kRingMax = 2u << 20;

intel_mem::IntelMemDevice device_of(const XeLpIdentity& identity) { return mem_device(identity); }

}  // namespace

// ---------------------------------------------------------------- engines and wells

uint32_t present_engines(const XeLpIdentity& identity, const XeLpTopology& topology, ArrayView<XeLpEngine> out) {
  const intel_mem::IntelMemDevice device = device_of(identity);
  struct Candidate {
    EngineClass engine_class;
    uint8_t instance;
    bool present;
  };
  const Candidate candidates[] = {
      {EngineClass::Render, 0, true},
      {EngineClass::Copy, 0, true},
      {EngineClass::Video, 0, (topology.video & 1u) != 0},
      {EngineClass::Video, 2, (topology.video & 4u) != 0},
      {EngineClass::VideoEnhance, 0, (topology.video_enhance & 1u) != 0},
  };
  uint32_t n = 0;
  for (const Candidate& c : candidates) {
    if (!c.present || n >= out.size()) continue;
    uint32_t base = 0;
    if (!intel_mem::engine_base(device, c.engine_class, c.instance, &base)) [[unlikely]] continue;
    out[n++] = XeLpEngine{c.engine_class, c.instance, base};
  }
  return n;
}

intel_mem::EngineSet engine_set(const XeLpTopology& topology) {
  intel_mem::EngineSet set;
  set.render = 1;
  set.copy = 1;
  set.video = topology.video & 0x05u;   // Xe-LP exposes boxes 0 and 2 (4.2)
  set.video_enhance = topology.video_enhance & 0x01u;
  return set;
}

intel_mem::IntelMemForcewake::Config forcewake_config(const XeLpIdentity& identity, const XeLpTopology* fused) {
  intel_mem::IntelMemForcewake::Config config;
  config.device = device_of(identity);
  config.media_gt = false;
  if (fused) {
    config.engines = {static_cast<uint8_t>(fused->video & 0x05u), static_cast<uint8_t>(fused->video_enhance & 0x01u)};
  } else {
    const XeLpFeatures f = features_of(identity);
    config.engines = {f.possible_video, f.possible_video_enhance};
  }
  return config;
}

DomainMask engine_domains(const XeLpEngine& engine) {
  switch (engine.engine_class) {
    case EngineClass::Render: return intel_mem::domain_bit(Domain::Render);
    case EngineClass::Copy: return intel_mem::domain_bit(Domain::Gt);
    case EngineClass::Video:
      return engine.instance < 8 ? intel_mem::domain_bit(static_cast<Domain>(static_cast<uint32_t>(Domain::Vdbox0) + engine.instance)) : 0;
    case EngineClass::VideoEnhance:
      return engine.instance < 4 ? intel_mem::domain_bit(static_cast<Domain>(static_cast<uint32_t>(Domain::Vebox0) + engine.instance)) : 0;
    default: return 0;
  }
}

// ---------------------------------------------------------------- bring-up

MemStatus start_engine(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr* mcr, const XeLpIdentity& identity, const XeLpEngine& engine,
                       uint8_t uncached, intel_mem::IntelMemExeclistEngine& execlist, intel_mem::IntelMemInterrupts* interrupts,
                       XeLpEngineStartReport* report) {
  XeLpEngineStartReport local;
  XeLpEngineStartReport& r = report ? *report : local;
  r = XeLpEngineStartReport{};
  if (engine.base == 0 || execlist.base() != engine.base) [[unlikely]] return MemStatus::BadArgument;
  XeLpWorkaroundList list;
  if (!engine_workarounds(identity, engine.engine_class, engine.base, uncached, &list) || list.count() == 0 ||
      list.view()[0].offset != engine.base + reg::eng::kCmdCctl) [[unlikely]]
    return MemStatus::BadArgument;
  XeLpWorkaroundList first, rest;
  for (uint32_t i = 0; i < list.count(); ++i) {
    if (!(i == 0 ? first : rest).add(list.view()[i])) [[unlikely]] return MemStatus::BadArgument;
  }

  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (MemStatus s = hold.status(); s != MemStatus::Ok) [[unlikely]] return s;

  // Step 1: CMD_CCTL.
  if (MemStatus s = apply_workarounds(uncore, mcr, first, &r.failed_workaround); s != MemStatus::Ok) [[unlikely]] return s;
  // Steps 2 to 7.
  MemStatus s = execlist.start(&r.esr);
  auto stop_ring = [&] { (void)uncore.write32(engine.base + reg::eng::kMiMode, masked_set(kStopRing)); };
  if (s != MemStatus::Ok) [[unlikely]] {
    stop_ring();
    return s;
  }
  if (!uncore.read32(engine.base + reg::eng::kRingMode, &r.ring_mode)) [[unlikely]] {
    stop_ring();
    return MemStatus::NoWake;
  }
  if (r.ring_mode == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if ((r.ring_mode & kRingModeDisableLegacy) == 0) [[unlikely]] {
    stop_ring();
    return MemStatus::Invalid;   // the masked write did not stick: the well was not awake
  }
  if (r.esr != 0) [[unlikely]] {
    stop_ring();
    return MemStatus::Invalid;   // 7.3 step 7: the engine needs a reset
  }
  // Step 8.
  s = apply_workarounds(uncore, mcr, rest, &r.failed_workaround);
  if (s == MemStatus::Ok) s = verify_workarounds(uncore, mcr, rest, &r.failed_workaround);
  if (s == MemStatus::Ok) s = write_whitelist(uncore, engine.base, whitelist(engine.engine_class, engine.base));
  if (s != MemStatus::Ok) [[unlikely]] {
    stop_ring();
    return s;
  }
  // Step 9.
  if (interrupts) {
    const bool waiting = interrupts->waiters(engine.engine_class, engine.instance) != 0;
    const uint32_t imr = intel_mem::IntelMemInterrupts::ring_imr_value(interrupts->config().execlists, waiting);
    if (!uncore.write32(engine.base + reg::eng::kImr, imr)) [[unlikely]] {
      stop_ring();
      return MemStatus::NoWake;
    }
  }
  return MemStatus::Ok;
}

MemStatus start_engine_guc(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr* mcr, const XeLpIdentity& identity, const XeLpEngine& engine,
                           uint8_t uncached, uint64_t status_page_ggtt, intel_mem::IntelMemInterrupts* interrupts, XeLpEngineStartReport* report) {
  XeLpEngineStartReport local;
  XeLpEngineStartReport& r = report ? *report : local;
  r = XeLpEngineStartReport{};
  // HWS_PGA holds a 4 KiB-aligned GGTT address below 4 GiB.
  if (engine.base == 0 || status_page_ggtt == 0 || (status_page_ggtt & 0xFFFu) != 0 || status_page_ggtt > 0xFFFFF000u) [[unlikely]]
    return MemStatus::BadArgument;
  XeLpWorkaroundList list;
  if (!engine_workarounds(identity, engine.engine_class, engine.base, uncached, &list) || list.count() == 0 ||
      list.view()[0].offset != engine.base + reg::eng::kCmdCctl) [[unlikely]]
    return MemStatus::BadArgument;
  XeLpWorkaroundList first, rest;
  for (uint32_t i = 0; i < list.count(); ++i) {
    if (!(i == 0 ? first : rest).add(list.view()[i])) [[unlikely]] return MemStatus::BadArgument;
  }
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (MemStatus s = hold.status(); s != MemStatus::Ok) [[unlikely]] return s;
  // Step 1.
  if (MemStatus s = apply_workarounds(uncore, mcr, first, &r.failed_workaround); s != MemStatus::Ok) [[unlikely]] return s;
  // Steps 2 and 5.
  uint32_t posted = 0;
  if (!uncore.write32(engine.base + reg::eng::kHwstam, kAllOnes) ||
      !uncore.write32(engine.base + reg::eng::kHwsPga, static_cast<uint32_t>(status_page_ggtt)) ||
      !uncore.read32(engine.base + reg::eng::kHwsPga, &posted)) [[unlikely]]
    return MemStatus::NoWake;
  if (posted == kAllOnes) [[unlikely]] return MemStatus::Dead;
  // Step 7.
  if (!uncore.write32(engine.base + reg::eng::kEmr, kAllOnes) || !uncore.write32(engine.base + reg::eng::kEir, kAllOnes) ||
      !uncore.read32(engine.base + reg::eng::kEsr, &r.esr)) [[unlikely]]
    return MemStatus::NoWake;
  if (r.esr == kAllOnes) [[unlikely]] return MemStatus::Dead;
  if (r.esr != 0) [[unlikely]] return MemStatus::Invalid;   // the engine needs a reset
  if (!uncore.write32(engine.base + reg::eng::kEmr, 0xFFFFFFFEu)) [[unlikely]] return MemStatus::NoWake;
  // Step 8.
  MemStatus s = apply_workarounds(uncore, mcr, rest, &r.failed_workaround);
  if (s == MemStatus::Ok) s = verify_workarounds(uncore, mcr, rest, &r.failed_workaround);
  if (s == MemStatus::Ok) s = write_whitelist(uncore, engine.base, whitelist(engine.engine_class, engine.base));
  if (s != MemStatus::Ok) [[unlikely]] return s;
  // Step 9.
  if (interrupts) {
    const bool waiting = interrupts->waiters(engine.engine_class, engine.instance) != 0;
    if (!uncore.write32(engine.base + reg::eng::kImr, intel_mem::IntelMemInterrupts::ring_imr_value(false, waiting))) [[unlikely]]
      return MemStatus::NoWake;
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- stopping

uint32_t idle_message_register(const XeLpEngine& engine) {
  switch (engine.engine_class) {
    case EngineClass::Render: return engine.instance == 0 ? 0x8000u : 0u;
    case EngineClass::Copy: return engine.instance == 0 ? 0x800cu : 0u;
    case EngineClass::VideoEnhance: return engine.instance == 0 ? 0x8010u : 0u;
    case EngineClass::Video: return engine.instance == 0 ? 0x8004u : engine.instance == 2 ? 0x80c0u : 0u;
    default: return 0;
  }
}

MemStatus stop_engine(intel_mem::IntelMemUncore& uncore, const XeLpEngine& engine, ArrayView<uint32_t> preempt_dword, XeLpEngineStopReport* report) {
  XeLpEngineStopReport local;
  XeLpEngineStopReport& r = report ? *report : local;
  r = XeLpEngineStopReport{};
  const uint32_t idle_message = idle_message_register(engine);
  if (engine.base == 0 || idle_message == 0) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::IntelMemWellHold hold(uncore.forcewake());
  if (MemStatus s = hold.status(); s != MemStatus::Ok) [[unlikely]] return s;
  // Step 1: a context at an arbitration point parks on the busy-wait.
  if (!preempt_dword.empty()) __atomic_store_n(&preempt_dword[0], 1u, __ATOMIC_RELEASE);
  // Step 2.
  bool ok = uncore.write32(engine.base + reg::eng::kMiMode, masked_set(kStopRing));
  ok = uncore.write32(engine.base + reg::eng::kRingMode, masked_set(kRingModePreParserStop)) && ok;
  if (!ok) [[unlikely]] return MemStatus::NoWake;
  // Step 3.
  driver::ITimeSource& time = uncore.time();
  bool dead = false;
  auto idle = [&] {
    const uint32_t v = uncore.raw_read32(engine.base + reg::eng::kMiMode);
    dead = v == kAllOnes;
    return dead || (v & kModeIdle) != 0;
  };
  r.idle = driver::IRegisterSpace::poll(time, kIdleSpinUs, 1, idle) ||
           driver::IRegisterSpace::poll(time, kIdleWaitUs, kIdlePollUs, idle);
  if (dead) [[unlikely]] return MemStatus::Dead;
  if (!r.idle) {
    const uint32_t head = uncore.raw_read32(engine.base + reg::eng::kRingHead);
    const uint32_t tail = uncore.raw_read32(engine.base + reg::eng::kRingTail);
    r.head_equals_tail = ((head ^ tail) & 0x001FFFFCu) == 0;   // the ring offset bits (20:2)
  }
  // Step 4: MI_FORCE_WAKEUP in flight.
  const uint32_t message = uncore.raw_read32(idle_message);
  if (message == kAllOnes) [[unlikely]] return MemStatus::Dead;
  r.pending_wakes = (message & (message >> 16) & 0x3e00u) >> 9;
  bool woken = true;
  if (r.pending_wakes != 0) {
    time.delay_us(kWakeSettleUs);
    woken = driver::IRegisterSpace::poll(time, kWakeWaitUs, kWakePollUs, [&] {
      return (uncore.raw_read32(reg::kPwrgtDomainStatus) & r.pending_wakes) == r.pending_wakes;
    });
    time.delay_us(kWakeSettleUs);
  }
  if ((!r.idle && !r.head_equals_tail) || !woken) [[unlikely]] return MemStatus::Timeout;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- contexts

MemStatus context_setup(const XeLpIdentity& identity, const XeLpContextParams& p, intel_mem::ContextSetup* out) {
  if (!identity.valid() || out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  if (p.ring_size < kRingMin || p.ring_size > kRingMax || (p.ring_size & 0xFFFu) != 0) [[unlikely]] return MemStatus::BadArgument;
  if ((p.image_ggtt & 0xFFFu) != 0 || (p.ring_ggtt & 0xFFFu) != 0 || p.image_ggtt >= (uint64_t{1} << 32) || p.ring_ggtt >= (uint64_t{1} << 32))
      [[unlikely]]
    return MemStatus::BadArgument;
  if ((p.pml4 & 0xFFFu) != 0 || (p.per_context_batch & 0x3Fu) != 0) [[unlikely]] return MemStatus::BadArgument;
  if ((p.indirect_context_bytes & 63u) != 0 || p.indirect_context_bytes > 4096) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::ContextImageLayout layout;
  const intel_mem::IntelMemDevice device = device_of(identity);
  if (MemStatus s = intel_mem::context_image_layout(device, p.engine.engine_class, intel_mem::DriverFlavour::I915, &layout); s != MemStatus::Ok)
      [[unlikely]]
    return s;
  intel_mem::ContextSetup setup;
  setup.engine_class = p.engine.engine_class;
  setup.instance = p.engine.instance;
  setup.flavour = intel_mem::DriverFlavour::I915;
  setup.image_ggtt = p.image_ggtt;
  setup.ring_ggtt = p.ring_ggtt;
  setup.ring_size = p.ring_size;
  setup.levels = 4;
  setup.root = p.pml4;
  setup.power_clock_state = 0;
  setup.per_context_batch = p.per_context_batch ? (p.per_context_batch | 1u | (p.force_per_context_batch ? 4u : 0u)) : 0;
  if (p.indirect_context_bytes) {
    if (layout.indirect_context_batch == 0) [[unlikely]] return MemStatus::Unsupported;
    setup.indirect_context_batch = p.image_ggtt + layout.indirect_context_batch;
    setup.indirect_context_bytes = p.indirect_context_bytes;
  }
  *out = setup;
  return MemStatus::Ok;
}

XeLpImageCheckResult check_register_state(const XeLpEngine& engine, ArrayView<const uint32_t> state, bool recorded) {
  const bool render = engine.engine_class == EngineClass::Render;
  ArrayView<const context_state::Dword> table = render ? ArrayView<const context_state::Dword>(context_state::kRender)
                                                       : ArrayView<const context_state::Dword>(context_state::kNonRender);
  XeLpImageCheckResult r;
  const uint32_t needed = uint32_t{table[table.size() - 1].index} + 1;
  if (state.size() < needed) [[unlikely]] {
    r.result = XeLpImageCheck::Short;
    r.dword = static_cast<uint32_t>(state.size());
    return r;
  }
  for (const context_state::Dword& d : table) {
    const uint32_t found = state[d.index];
    uint32_t expected = d.value;
    bool match = found == expected;
    XeLpImageCheck kind = XeLpImageCheck::Ok;
    switch (d.kind) {
      case context_state::Kind::Noop: kind = XeLpImageCheck::Padding; break;
      case context_state::Kind::Lri: kind = XeLpImageCheck::Header; break;
      case context_state::Kind::Offset:
        kind = XeLpImageCheck::Offset;
        expected = engine.base + d.value;
        match = found == expected;
        break;
      case context_state::Kind::End:
        kind = XeLpImageCheck::End;
        match = recorded ? (found | 1u) == (d.value | 1u) : found == d.value;
        break;
    }
    if (!match) [[unlikely]] {
      r.result = kind;
      r.dword = d.index;
      r.found = found;
      r.expected = expected;
      return r;
    }
  }
  return r;
}

MemStatus context_descriptor(const XeLpIdentity& identity, const XeLpEngine& engine, uint64_t image_ggtt, uint32_t software_id, uint8_t priority,
                             bool force_restore, uint64_t* descriptor) {
  if (descriptor == nullptr || software_id >= 0x7FFu || priority > 2) [[unlikely]] return MemStatus::BadArgument;
  if (engine.engine_class != EngineClass::Render && priority != 1) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::DescriptorFields f;
  f.context = image_ggtt;
  f.software_id = software_id;
  f.engine_class = engine.engine_class;
  f.engine_instance = engine.instance;
  f.legacy_32bit = false;
  f.privileged = true;
  f.priority = priority;
  f.force_restore = force_restore;
  return intel_mem::encode_descriptor(device_of(identity), f, descriptor);
}

// ---------------------------------------------------------------- scheduling

XeLpSchedulingParameters scheduling_parameters(EngineClass engine_class) {
  XeLpSchedulingParameters p;
  if (engine_class == EngineClass::Render) p.preempt_timeout_ms = 7500;
  return p;
}

}  // namespace hardware::intel_xelp
