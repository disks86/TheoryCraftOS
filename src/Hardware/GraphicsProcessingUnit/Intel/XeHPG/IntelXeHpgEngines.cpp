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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgWorkarounds.hpp"

namespace hardware::intel_xehpg {

namespace {

using intel_mem::Domain;
using intel_mem::EngineClass;

// 5.2.
constexpr uint32_t kComputeBases[4] = {0x1a000, 0x1c000, 0x1e000, 0x26000};
constexpr uint32_t kVideoBases[8] = {0x1c0000, 0x1c4000, 0x1d0000, 0x1d4000, 0x1e0000, 0x1e4000, 0x1f0000, 0x1f4000};
constexpr uint32_t kVideoEnhanceBases[4] = {0x1c8000, 0x1d8000, 0x1e8000, 0x1f8000};
constexpr uint32_t kRenderBase = 0x2000, kCopyBase = 0x22000, kGscBase = 0x11a000;

constexpr const char* kComputeNames[4] = {"ccs0", "ccs1", "ccs2", "ccs3"};
constexpr const char* kVideoNames[8] = {"vcs0", "vcs1", "vcs2", "vcs3", "vcs4", "vcs5", "vcs6", "vcs7"};
constexpr const char* kVideoEnhanceNames[4] = {"vecs0", "vecs1", "vecs2", "vecs3"};

const char* engine_name(EngineClass engine_class, uint32_t instance) {
  switch (engine_class) {
    case EngineClass::Render: return "rcs0";
    case EngineClass::Copy: return "bcs0";
    case EngineClass::Compute: return instance < 4 ? kComputeNames[instance] : "ccs?";
    case EngineClass::Video: return instance < 8 ? kVideoNames[instance] : "vcs?";
    case EngineClass::VideoEnhance: return instance < 4 ? kVideoEnhanceNames[instance] : "vecs?";
    case EngineClass::Other: return "gsccs0";
  }
  return "?";
}

constexpr uint32_t popcount32(uint32_t v) { return static_cast<uint32_t>(__builtin_popcount(v)); }

// CCS_MODE: 3 bits per compute slice (XeHPG.Registers.md: CCS_MODE_CSLICE_0_3_MASK 11:0, slice mask 7).
constexpr uint32_t kCcsSliceBits = 3, kCcsUnassigned = 7, kCcsAllUnassigned = 0xfff;

}  // namespace

bool engine_base(EngineClass engine_class, uint32_t instance, uint32_t* base) {
  switch (engine_class) {
    case EngineClass::Render: if (instance != 0) return false; *base = kRenderBase; return true;
    case EngineClass::Copy: if (instance != 0) return false; *base = kCopyBase; return true;
    case EngineClass::Compute: if (instance >= 4) return false; *base = kComputeBases[instance]; return true;
    case EngineClass::Video: if (instance >= 8) return false; *base = kVideoBases[instance]; return true;
    case EngineClass::VideoEnhance: if (instance >= 4) return false; *base = kVideoEnhanceBases[instance]; return true;
    case EngineClass::Other: if (instance != kGscInstance) return false; *base = kGscBase; return true;
  }
  return false;
}

bool engine_domain(EngineClass engine_class, uint32_t instance, Domain* domain) {
  uint32_t base = 0;
  if (!engine_base(engine_class, instance, &base)) return false;
  switch (engine_class) {
    case EngineClass::Render:
    case EngineClass::Compute: *domain = Domain::Render; return true;
    case EngineClass::Copy: *domain = Domain::Gt; return true;
    case EngineClass::Video: *domain = static_cast<Domain>(static_cast<uint32_t>(Domain::Vdbox0) + instance); return true;
    case EngineClass::VideoEnhance: *domain = static_cast<Domain>(static_cast<uint32_t>(Domain::Vebox0) + instance); return true;
    case EngineClass::Other: *domain = Domain::Gsc; return true;
  }
  return false;
}

const XeHpgEngine* XeHpgEngineList::find(EngineClass engine_class, uint32_t instance) const {
  for (const XeHpgEngine& e : view()) {
    if (e.engine_class == engine_class && e.instance == instance) return &e;
  }
  return nullptr;
}

const XeHpgEngine* XeHpgEngineList::first_render_compute() const {
  if (const XeHpgEngine* render = find(EngineClass::Render, 0)) return render;
  const XeHpgEngine* best = nullptr;
  for (const XeHpgEngine& e : view()) {
    if (e.engine_class == EngineClass::Compute && (best == nullptr || e.instance < best->instance)) best = &e;
  }
  return best;
}

XeHpgStatus list_engines(const XeHpgTopology& topology, const CcsModePlan* plan, XeHpgEngineList* out) {
  *out = XeHpgEngineList{};
  XeHpgEngineList list;
  auto add = [&](EngineClass engine_class, uint32_t instance) -> bool {
    XeHpgEngine e;
    e.engine_class = engine_class;
    e.instance = static_cast<uint8_t>(instance);
    e.gt = topology.gt;
    if (!engine_base(engine_class, instance, &e.base) || !engine_domain(engine_class, instance, &e.domain)) [[unlikely]] return false;
    e.name = engine_name(engine_class, instance);
    if (list.count >= kMaxEngines) [[unlikely]] return false;
    list.engines[list.count++] = e;
    return true;
  };
  const intel_mem::EngineSet& set = topology.engines;
  if ((set.render & ~1u) != 0 || (set.copy & ~1u) != 0 || (set.compute & ~0xFu) != 0 || (set.video & ~0xFFu) != 0 ||
      (set.video_enhance & ~0xFu) != 0) [[unlikely]] {
    return XeHpgStatus::BadArgument;   // an engine 5.2 has no base for
  }
  const uint16_t compute = plan ? static_cast<uint16_t>(set.compute & plan->exposed) : set.compute;
  if (plan && (plan->exposed & ~set.compute) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  bool ok = true;
  if (set.render & 1u) ok &= add(EngineClass::Render, 0);
  if (set.copy & 1u) ok &= add(EngineClass::Copy, 0);
  for (uint32_t n = 0; n < 4; ++n) {
    if ((compute >> n) & 1u) ok &= add(EngineClass::Compute, n);
  }
  for (uint32_t n = 0; n < 8; ++n) {
    if ((set.video >> n) & 1u) ok &= add(EngineClass::Video, n);
  }
  for (uint32_t n = 0; n < 4; ++n) {
    if ((set.video_enhance >> n) & 1u) ok &= add(EngineClass::VideoEnhance, n);
  }
  if (set.gsc) ok &= add(EngineClass::Other, kGscInstance);
  if (!ok) [[unlikely]] return XeHpgStatus::BadArgument;
  *out = list;
  return XeHpgStatus::Ok;
}

XeHpgStatus plan_ccs_mode(const XeHpgIdentity& identity, const XeHpgTopology& topology, uint32_t engines_wanted, CcsModePlan* out) {
  *out = CcsModePlan{};
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (topology.gt != GtKind::Primary || topology.engines.compute == 0) [[unlikely]] return XeHpgStatus::Unsupported;
  CcsModePlan plan;
  for (uint32_t n = 0; n < 4; ++n) {
    if (((topology.dss_mask() >> (8 * n)) & 0xFFu) != 0) plan.slices = static_cast<uint8_t>(plan.slices | (1u << n));
  }
  const uint32_t slice_count = popcount32(plan.slices);
  const uint32_t present = popcount32(topology.engines.compute);
  if (engines_wanted == 0 || engines_wanted > present || slice_count == 0 || slice_count % engines_wanted != 0) [[unlikely]] {
    return XeHpgStatus::BadArgument;
  }
  // The first `engines_wanted` present CCS instances are exposed.
  uint32_t exposed_instances[4] = {};
  uint32_t taken = 0;
  for (uint32_t n = 0; n < 4 && taken < engines_wanted; ++n) {
    if ((topology.engines.compute >> n) & 1u) {
      exposed_instances[taken++] = n;
      plan.exposed = static_cast<uint16_t>(plan.exposed | (1u << n));
    }
  }
  const uint32_t enable = reg::kRcuMode_RcuModeCcsEnable.mask();
  if (identity.dg2_class()) {
    // Wa_14019159160, Wa_16019325821: fixed slice mode; the slices are handed out round-robin over the exposed engines (10.6).
    plan.fixed = true;
    const uint32_t bits = enable | reg::kRcuMode_RcuModeFixedSliceCcsMode.mask();
    plan.rcu_mode = (bits << 16) | bits;
    uint32_t mode = kCcsAllUnassigned;
    uint32_t k = 0;
    for (uint32_t slice = 0; slice < 4; ++slice) {
      if (((plan.slices >> slice) & 1u) == 0) continue;
      const uint32_t engine = exposed_instances[k % engines_wanted];
      mode = (mode & ~(kCcsUnassigned << (kCcsSliceBits * slice))) | (engine << (kCcsSliceBits * slice));
      ++k;
    }
    plan.ccs_mode = mode;
  } else {
    plan.rcu_mode = (enable << 16) | enable;   // 7.7: CCS enable only; one CCS, nothing to assign
  }
  *out = plan;
  return XeHpgStatus::Ok;
}

XeHpgStatus add_ccs_mode(const CcsModePlan& plan, WaRegisterList* engine_list) {
  if (plan.rcu_mode == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  WaEntry rcu;
  rcu.offset = reg::kRcuMode;
  rcu.reg_flags = kWaRegMasked;
  rcu.clear = plan.rcu_mode >> 16;
  rcu.set = plan.rcu_mode & 0xFFFFu;
  rcu.read_mask = rcu.clear;
  XeHpgStatus st = engine_list->add(rcu);
  if (st != XeHpgStatus::Ok || !plan.fixed) return st;
  WaEntry mode;
  mode.offset = reg::kCcsMode;
  mode.clear = 0xFFFFFFFFu;
  mode.set = plan.ccs_mode;
  mode.read_mask = reg::kCcsMode_CcsModeCslice03Mask.mask();
  return engine_list->add(mode);
}

intel_mem::IntelMemForcewake::Config forcewake_config(const XeHpgIdentity& identity, const XeHpgTopology& topology) {
  intel_mem::IntelMemForcewake::Config c;
  c.device = identity.mem();
  c.media_gt = topology.gt == GtKind::Media;
  c.engines = {static_cast<uint8_t>(topology.engines.video & 0xFFu), static_cast<uint8_t>(topology.engines.video_enhance & 0xFu)};
  return c;
}

intel_mem::DomainMask expected_domains(const XeHpgIdentity& identity, const XeHpgTopology& topology) {
  intel_mem::DomainMask mask = intel_mem::domain_bit(Domain::Gt);
  if (topology.gt == GtKind::Primary) mask |= intel_mem::domain_bit(Domain::Render);
  if (topology.gt == GtKind::Media) mask |= intel_mem::domain_bit(Domain::Gsc);
  if (topology.gt == GtKind::Media || identity.dg2_class()) {
    for (uint32_t n = 0; n < 8; ++n) {
      if ((topology.engines.video >> n) & 1u) mask |= intel_mem::domain_bit(static_cast<Domain>(static_cast<uint32_t>(Domain::Vdbox0) + n));
    }
    for (uint32_t n = 0; n < 4; ++n) {
      if ((topology.engines.video_enhance >> n) & 1u) {
        mask |= intel_mem::domain_bit(static_cast<Domain>(static_cast<uint32_t>(Domain::Vebox0) + n));
      }
    }
  }
  return mask;
}

bool documented_forcewake_registers(const XeHpgIdentity& identity, GtKind gt, Domain domain, intel_mem::ForcewakeRegisters* out) {
  const uint32_t gt_offset = gt == GtKind::Media ? intel_mem::kMediaGtOffset : 0u;
  const uint32_t d = static_cast<uint32_t>(domain);
  intel_mem::ForcewakeRegisters r;
  if (domain == Domain::Gt) {
    r = {0xa188, identity.dg2_class() ? 0x130044u : 0xdfcu};
  } else if (domain == Domain::Render) {
    r = {0xa278, 0xd84};
  } else if (domain == Domain::Gsc) {
    r = {0xa618, 0xdf8};
  } else if (d >= static_cast<uint32_t>(Domain::Vdbox0) && d <= static_cast<uint32_t>(Domain::Vdbox7)) {
    const uint32_t n = d - static_cast<uint32_t>(Domain::Vdbox0);
    r = {0xa540 + 4 * n, 0xd50 + 4 * n};
  } else if (d >= static_cast<uint32_t>(Domain::Vebox0) && d <= static_cast<uint32_t>(Domain::Vebox3)) {
    const uint32_t n = d - static_cast<uint32_t>(Domain::Vebox0);
    r = {0xa560 + 4 * n, 0xd70 + 4 * n};
  } else {
    return false;   // the gen 9 MEDIA well: not on this family
  }
  r.request += gt_offset;
  r.ack += gt_offset;
  *out = r;
  return true;
}

XeHpgStatus check_forcewake(const XeHpgIdentity& identity, const XeHpgTopology& topology, const intel_mem::IntelMemForcewake& forcewake,
                            Domain* bad) {
  const intel_mem::DomainMask want = expected_domains(identity, topology);
  for (uint32_t d = 0; d < intel_mem::kDomainCount; ++d) {
    const Domain domain = static_cast<Domain>(d);
    const bool expected = (want & intel_mem::domain_bit(domain)) != 0;
    intel_mem::ForcewakeRegisters have;
    const bool present = forcewake.registers_of(domain, &have);
    if (expected != present) [[unlikely]] {
      *bad = domain;
      return XeHpgStatus::Invalid;
    }
    if (!expected) continue;
    intel_mem::ForcewakeRegisters doc;
    if (!documented_forcewake_registers(identity, topology.gt, domain, &doc) || doc.request != have.request || doc.ack != have.ack) [[unlikely]] {
      *bad = domain;
      return XeHpgStatus::Invalid;
    }
  }
  return XeHpgStatus::Ok;
}

uint32_t cmd_cctl_value(uint32_t uncached_mocs) {
  // The generated list carries RING_CMD_CCTL's two fields under CS_MMIO_GROUP_INSTANCE_SELECT (the companion's order; XeHPG.md 5.2).
  constexpr reg::Field kWrite = reg::engine::kCsMmioGroupInstanceSelect_CmdCctlWriteOverrideMask;
  constexpr reg::Field kRead = reg::engine::kCsMmioGroupInstanceSelect_CmdCctlReadOverrideMask;
  const uint32_t mask = kWrite.mask() | kRead.mask();
  const uint32_t value = kWrite.place(uncached_mocs) | kRead.place(uncached_mocs);
  return (mask << 16) | value;
}

XeHpgStatus program_engine_defaults(const XeHpgIdentity& identity, const XeHpgEngine& engine, uint64_t status_page,
                                    intel_mem::IntelMemUncore& uncore) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((status_page & 0xFFFu) != 0 || status_page >= (uint64_t{1} << 32) || status_page == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((engine.gt == GtKind::Media) != uncore.media_gt()) [[unlikely]] return XeHpgStatus::BadArgument;
  intel_mem::IntelMemForcewake& fw = uncore.forcewake();
  const intel_mem::DomainMask well = intel_mem::domain_bit(engine.domain);
  if (fw.get(well) != intel_mem::ForcewakeStatus::Ok) [[unlikely]] return XeHpgStatus::NoWake;
  const uint32_t b = engine.base;
  const uint32_t page = static_cast<uint32_t>(status_page);
  XeHpgStatus status = XeHpgStatus::Ok;
  bool ok = uncore.write32(b + reg::engine::kRingHwstam, 0xFFFFFFFFu);
  ok &= uncore.write32(b + reg::engine::kRingHwsPga, page);
  ok &= uncore.masked_set(b + reg::engine::kGfxMode, static_cast<uint16_t>(reg::engine::kGfxMode_GfxDisableLegacyMode.mask()));
  ok &= uncore.write32(b + reg::engine::kRingCmdCctl, cmd_cctl_value(facts(identity.family()).uncached_mocs));
  if (engine.engine_class == intel_mem::EngineClass::Other) {
    // Step 6: the GSC engine must not keep the media GT awake.
    ok &= uncore.masked_clear(b + reg::engine::kRingPsmiCtl, static_cast<uint16_t>(reg::engine::kRingPsmiCtl_IdleMsgDisable.mask()));
    uint32_t count = 0;
    if (ok && uncore.read32(b + reg::engine::kRingPwrctxMaxcnt, &count)) {
      const reg::Field f = reg::engine::kRingPwrctxMaxcnt_IdleWaitTime;
      ok &= uncore.write32(b + reg::engine::kRingPwrctxMaxcnt, (count & ~f.mask()) | f.place(kGsccsIdleWaitTime));
    } else {
      ok = false;
    }
  }
  uint32_t back = 0;
  if (!ok || !uncore.read32(b + reg::engine::kRingHwsPga, &back)) [[unlikely]] {
    status = XeHpgStatus::NoWake;
  } else if (back == 0xFFFFFFFFu) [[unlikely]] {
    status = XeHpgStatus::Dead;
  } else if (back != page) [[unlikely]] {
    status = XeHpgStatus::Invalid;
  }
  fw.put(well);
  return status;
}

XeHpgStatus add_engine_context_defaults(const XeHpgIdentity& identity, const XeHpgEngine& engine, WaRegisterList* context_list) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (engine.engine_class != intel_mem::EngineClass::Copy) return XeHpgStatus::Ok;
  const uint32_t index = facts(identity.family()).uncached_mocs;
  WaEntry e;
  e.offset = engine.base + reg::engine::kBlitCctl;
  e.clear = reg::engine::kBlitCctl_BlitCctlDstMocsMask.mask() | reg::engine::kBlitCctl_BlitCctlSrcMocsMask.mask();
  e.set = reg::engine::kBlitCctl_BlitCctlDstMocsMask.place(index) | reg::engine::kBlitCctl_BlitCctlSrcMocsMask.place(index);
  e.read_mask = e.clear;
  return context_list->add(e);
}

}  // namespace hardware::intel_xehpg
