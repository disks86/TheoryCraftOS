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
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2XeFacts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2EuStall.hpp"

namespace hardware::intel_xe2 {

namespace im = intel_mem;
namespace ux = intel_mem::uapi_xe;
namespace err = intel_mem::err;

namespace {

constexpr EngineMask kComputeMask = engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Ccs1) | engine_bit(EngineId::Ccs2) |
                                    engine_bit(EngineId::Ccs3);

constexpr Gt kGts[] = {Gt::Primary, Gt::Media};

// The fixed arrays of IntelMem's facts that this file fills by index without a run-time check.
static_assert(im::XeGtFacts::kMaxMasks >= 4, "xe_topology_masks writes up to four masks");
static_assert(im::XeEuStallFacts::kMaxRates >= kEuStallMaxMultiplier, "one sampling rate per EU stall multiplier");

uint16_t gt_id(Gt gt) { return gt == Gt::Media ? 1 : 0; }

const Xe2XeGtInput& gt_input(const Xe2XeFactsInputs& in, Gt gt) { return gt == Gt::Media ? in.media : in.primary; }

// Little-endian bytes of `words` into a mask of `bytes` bytes (bytes <= 4 x words.size()).
void put_words(ArrayView<const uint32_t> words, uint32_t bytes, uint16_t type, im::XeTopologyMask* mask) {
  mask->type = type;
  mask->num_bytes = static_cast<uint16_t>(bytes);
  for (uint32_t b = 0; b < bytes; ++b) {
    mask->bytes[b] = static_cast<uint8_t>(words[b / 4u] >> ((b % 4u) * 8u));
  }
}

// The L3 mask's length in bytes (7.4): 20.xx places four banks per node at 4k (16 nodes: 64 banks, 8 bytes); 35.xx is the one
// 32-bit register (4 bytes); 30.xx places 32 banks per node at 32k, so it covers the nodes up to the highest fused one.
uint32_t l3_mask_bytes(const Xe2Topology& t, uint16_t graphics_version) {
  if (graphics_version >= 3500) return 4;
  if (graphics_version < 3000) return 8;
  const uint32_t nodes = t.node_mask == 0 ? 1u : 32u - static_cast<uint32_t>(__builtin_clz(uint32_t{t.node_mask}));
  return 4u * nodes;
}

}  // namespace

const char* xe_facts_status_name(Xe2XeFactsStatus status) {
  switch (status) {
    case Xe2XeFactsStatus::Ok: return "ok";
    case Xe2XeFactsStatus::BadArgument: return "bad argument";
    case Xe2XeFactsStatus::NoSpace: return "no space";
  }
  return "?";
}

bool xe_engine_class(EngineId id, im::XeEngineClass* out) {
  if (static_cast<uint32_t>(id) >= kEngineCount) [[unlikely]] return false;
  uint8_t u = 0;
  if (!uapi_class(engine(id).engine_class, &u)) return false;
  *out = static_cast<im::XeEngineClass>(u);
  return true;
}

EngineMask xe_user_engines(const Xe2XeFactsInputs& in) {
  EngineMask mask = 0;
  for (const Gt gt : kGts) {
    const Xe2XeGtInput& g = gt_input(in, gt);
    if (g.topology == nullptr) continue;
    for (const Xe2Engine& e : engines()) {
      if (e.gt != gt || (g.topology->engines & engine_bit(e.id)) == 0) continue;
      im::XeEngineClass c;
      if (!xe_engine_class(e.id, &c)) continue;
      // 7.6: only the compute engines CCS mode gives to users; on the media GT there are none.
      if ((engine_bit(e.id) & kComputeMask) != 0 && (gt != Gt::Primary || (g.exposed_compute & engine_bit(e.id)) == 0)) continue;
      mask |= engine_bit(e.id);
    }
  }
  return mask;
}

bool xe_engine_instance(const Xe2XeFactsInputs& in, EngineId id, uint16_t* out) {
  const EngineMask user = xe_user_engines(in);
  if (static_cast<uint32_t>(id) >= kEngineCount || (user & engine_bit(id)) == 0) [[unlikely]] return false;
  const Xe2Engine& wanted = engine(id);
  uint16_t n = 0;
  for (const Xe2Engine& e : engines()) {
    if (e.id == id) {
      *out = n;
      return true;
    }
    n += (user & engine_bit(e.id)) != 0 && e.gt == wanted.gt && e.engine_class == wanted.engine_class;
  }
  return false;
}

Xe2XeFactsStatus xe_topology_masks(const Xe2Topology& t, uint16_t graphics_version, im::XeGtFacts* gt) {
  const uint32_t dss_words = t.gt == Gt::Media ? 1u : t.dss_words;
  if (dss_words == 0 || dss_words > kMaxDssWords) [[unlikely]] return Xe2XeFactsStatus::BadArgument;
  const uint32_t dss_bytes = 4u * dss_words;
  const uint32_t l3_bytes = t.gt == Gt::Primary ? l3_mask_bytes(t, graphics_version) : 0u;
  if (dss_bytes > im::XeTopologyMask::kMaxBytes || l3_bytes > im::XeTopologyMask::kMaxBytes) [[unlikely]]
    return Xe2XeFactsStatus::NoSpace;
  // A fused L3 bank beyond the reported length would be lost: refuse rather than report a short mask.
  for (uint32_t w = l3_bytes / 4u; t.gt == Gt::Primary && w < kL3BankWords; ++w) {
    if (t.l3_banks[w] != 0) [[unlikely]] return Xe2XeFactsStatus::NoSpace;
  }
  const uint32_t eu_word[1] = {t.eu_mask};
  gt->mask_count = 0;
  put_words(ArrayView<const uint32_t>(t.geometry_dss, kMaxDssWords), dss_bytes, ux::kDrmXeTopoDssGeometry, &gt->masks[gt->mask_count++]);
  put_words(ArrayView<const uint32_t>(t.compute_dss, kMaxDssWords), dss_bytes, ux::kDrmXeTopoDssCompute, &gt->masks[gt->mask_count++]);
  if (l3_bytes != 0) {
    put_words(ArrayView<const uint32_t>(t.l3_banks, kL3BankWords), l3_bytes, ux::kDrmXeTopoL3Bank, &gt->masks[gt->mask_count++]);
  }
  put_words(ArrayView<const uint32_t>(eu_word, 1), 4, ux::kDrmXeTopoSimd16EuPerDss, &gt->masks[gt->mask_count++]);
  return Xe2XeFactsStatus::Ok;
}

uint64_t xe_oa_capabilities() {
  // IntelXe2Oa takes the buffer size (13.2.3) and runs OAM units (13.2.1), and every unit has its GT id. It has no sync objects or
  // wait-for-N-reports, so those bits stay clear.
  return ux::kDrmXeOaCapsBase | ux::kDrmXeOaCapsOaBufferSize | ux::kDrmXeOaCapsOam | ux::kDrmXeOaCapsOaUnitGtId;
}

Xe2XeFactsStatus make_xe_facts(const Xe2XeFactsInputs& in, im::XeDeviceFacts* out) {
  if (out == nullptr || !in.identity.valid() || in.primary.topology == nullptr) [[unlikely]] return Xe2XeFactsStatus::BadArgument;
  const Xe2Identity& id = in.identity;
  const Xe2PlatformProperties& props = id.properties();
  if (props.discrete != (in.local != nullptr)) [[unlikely]] return Xe2XeFactsStatus::BadArgument;
  for (const Gt gt : kGts) {
    const Xe2XeGtInput& g = gt_input(in, gt);
    if (g.topology == nullptr) continue;
    if (g.topology->gt != gt || !g.clock.valid || g.clock.reference_hz == 0) [[unlikely]] return Xe2XeFactsStatus::BadArgument;
  }

  // XeDeviceFacts is several KiB: it is filled in place (not built in a copy on the kernel stack), after the checks above.
  im::XeDeviceFacts& f = *out;
  f = im::XeDeviceFacts{};
  f.device = mem_device(id);
  f.pci_device_id = id.device_id;
  f.pci_revision = id.pci_revision;
  f.discrete = props.discrete;
  f.needs_64k_vram_pages = false;
  f.sriov_vf = false;
  f.low_latency_hint = in.guc_submission;
  f.cpu_addr_mirror = false;
  f.no_compression_hint = true;
  f.disable_state_cache_fix = id.graphics != nullptr && id.graphics->has_render;
  f.purging = true;
  f.va_bits = props.va_bits;
  f.guc_submission = in.guc_submission;
  f.guc_major = in.guc_major;
  f.guc_minor = in.guc_minor;
  f.guc_patch = in.guc_patch;
  f.huc_running = false;
  f.pxp_status = -err::kNoDev;
  f.hwconfig = in.hwconfig;

  // Engines, in 3.1 order (primary GT first), with their per-class instances.
  const EngineMask user = xe_user_engines(in);
  uint16_t next[2][im::kXeEngineClassCount] = {};
  for (const Xe2Engine& e : engines()) {
    if ((user & engine_bit(e.id)) == 0) continue;
    im::XeEngineClass c;
    if (!xe_engine_class(e.id, &c)) [[unlikely]] continue;
    uint16_t& n = next[gt_id(e.gt)][static_cast<uint32_t>(c)];
    im::XeEngineFacts ef;
    ef.engine_class = c;
    ef.instance = n;
    ef.logical_instance = n;
    ef.gt_id = gt_id(e.gt);
    ef.mmio_base = e.base;   // IntelMemUncore of the media GT adds the displacement itself
    ++n;
    if (!f.add_engine(ef)) [[unlikely]] return Xe2XeFactsStatus::NoSpace;
  }

  // Memory regions (9.1).
  im::XeRegionFacts system;
  system.mem_class = 0;
  system.instance = 0;
  system.min_page_size = 4096;
  system.total_size = in.system_memory_bytes;
  if (!f.add_region(system)) [[unlikely]] return Xe2XeFactsStatus::NoSpace;
  if (in.local != nullptr) {
    im::XeRegionFacts vram;
    vram.mem_class = 1;
    vram.instance = 1;
    vram.min_page_size = 4096;
    vram.total_size = in.local->usable_size;
    vram.cpu_visible_size = in.local->cpu_visible_size < in.local->usable_size ? in.local->cpu_visible_size : in.local->usable_size;
    vram.tile_id = 0;
    if (!f.add_region(vram)) [[unlikely]] return Xe2XeFactsStatus::NoSpace;
  }

  // GTs and their topology (7.3, 7.4, 1.3).
  for (const Gt gt : kGts) {
    const Xe2XeGtInput& g = gt_input(in, gt);
    if (g.topology == nullptr) continue;
    im::XeGtFacts gf;
    gf.type = gt == Gt::Media ? ux::kDrmXeQueryGtTypeMedia : ux::kDrmXeQueryGtTypeMain;
    gf.tile_id = 0;
    gf.gt_id = gt_id(gt);
    gf.reference_clock = g.clock.reference_hz;
    const uint16_t version = gt == Gt::Media ? id.media_version() : id.graphics_version();
    gf.ip_ver_major = static_cast<uint16_t>(version / 100u);
    gf.ip_ver_minor = static_cast<uint16_t>(version % 100u);
    gf.ip_ver_rev = gt == Gt::Media ? id.media_step.revision : id.graphics_step.revision;
    const Xe2XeFactsStatus masks = xe_topology_masks(*g.topology, id.graphics_version(), &gf);
    if (masks != Xe2XeFactsStatus::Ok) [[unlikely]] return masks;
    if (!f.add_gt(gf)) [[unlikely]] return Xe2XeFactsStatus::NoSpace;
  }

  if (in.observation) {
    // OA units (13.2.1): the hardware units of the reported GTs, their engines in the user's numbering.
    const EngineMask fused = in.primary.topology->engines | (in.media.topology ? in.media.topology->engines : 0u);
    const Xe2OaUnits units = oa_units(id, fused);
    for (const Xe2OaUnit& u : units.view()) {
      const Xe2XeGtInput& g = gt_input(in, u.gt);
      if (g.topology == nullptr) continue;
      if (f.oa_unit_count >= im::XeDeviceFacts::kMaxOaUnits) [[unlikely]] return Xe2XeFactsStatus::NoSpace;
      im::XeOaUnitFacts& o = f.oa_units[f.oa_unit_count];
      o = im::XeOaUnitFacts{};
      o.oa_unit_id = u.id;
      o.oa_unit_type = static_cast<uint32_t>(u.type);
      o.capabilities = xe_oa_capabilities();
      o.oa_timestamp_freq = g.clock.reference_hz;   // 13.2.2: the GT's reference clock on every part here
      o.gt_id = gt_id(u.gt);
      for (const Xe2Engine& e : engines()) {
        if ((u.engines & user & engine_bit(e.id)) == 0) continue;
        im::XeEngineClass c;
        uint16_t instance = 0;
        if (!xe_engine_class(e.id, &c) || !xe_engine_instance(in, e.id, &instance)) [[unlikely]] continue;
        if (o.engine_count >= im::XeOaUnitFacts::kMaxEngines) [[unlikely]] return Xe2XeFactsStatus::NoSpace;
        o.engines[o.engine_count++] = ux::XeEngineClassInstance{static_cast<uint16_t>(c), instance, gt_id(e.gt), 0};
      }
      ++f.oa_unit_count;
    }
    // EU stall sampling (13.3) on a primary GT with Xe-cores.
    if (in.primary.topology->dss_count() != 0) {
      f.eu_stall.supported = true;
      f.eu_stall.record_size = kEuStallRecordBytes;
      f.eu_stall.per_xecore_buf_size = kEuStallAreaBytes;
      f.eu_stall.rate_count = 0;
      for (uint32_t m = 1; m <= kEuStallMaxMultiplier; ++m) {
        f.eu_stall.sampling_rates[f.eu_stall.rate_count++] = eu_stall_rate_cycles(m);
      }
    }
  }
  return Xe2XeFactsStatus::Ok;
}

im::XeDeviceConfig make_xe_config(const Xe2Identity& identity, bool flat_ccs, bool guc_submission) {
  im::XeDeviceConfig c;
  // Fault-mode VMs need the GuC page-fault handler, which is not implemented (F9): VM_CREATE refuses them with EINVAL.
  c.page_faults = false;
  c.scratch_with_faults = false;
  c.force_scratch = false;
  c.has_flat_ccs = identity.valid() && identity.properties().has_flat_ccs && flat_ccs;
  // 9.5 gives no PAT rule for imported buffers on these parts (see the status file).
  c.l2_flush_opt = false;
  c.multi_queue = identity.graphics != nullptr && identity.graphics->multi_queue;
  c.has_uc = guc_submission;
  c.parallel_class_mask = (1u << static_cast<uint32_t>(im::XeEngineClass::VideoDecode)) |
                          (1u << static_cast<uint32_t>(im::XeEngineClass::VideoEnhance));
  c.timeslice_default_us = 1000;   // 7.5
  return c;
}

}  // namespace hardware::intel_xe2
