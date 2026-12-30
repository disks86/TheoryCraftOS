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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gmc.hpp"

namespace hardware::amd_gfx9 {
namespace {

namespace pte = amd_core::pte;
using amd_core::Mtype;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kHdpReadBufferWatermark = 2;   // 7.2 step 5.4, HDP 4.4.0
constexpr uint32_t kVmidPasidMask = 0xFFFF;

constexpr uint32_t v(uint32_t major, uint32_t minor, uint32_t revision) { return ip_version(major, minor, revision); }

constexpr bool compute_9_4(Chip chip) { return chip == Chip::kArcturus || chip == Chip::kAldebaran; }

// 15.2: HDP 4.0.0, 4.0.1, 4.1.0 and 4.1.1 use HDP_MEM_POWER_LS; the other HDP 4.x versions HDP_MEM_POWER_CTRL.
bool hdp_uses_mem_power_ls(Chip chip) {
  const uint32_t hdp = chip_info(chip).ip.hdp;
  return hdp == v(4, 0, 0) || hdp == v(4, 0, 1) || hdp == v(4, 1, 0) || hdp == v(4, 1, 1);
}

}  // namespace

// --- MTYPE and PTEs (9.1, 9.4) -------------------------------------------------------------------------------------------------------

MtypeChoice choose_mtype(Chip chip, const MappingRequest& r) {
  const bool coherent = r.coherent || r.ext_coherent;
  MtypeChoice c;
  if (compute_9_4(chip)) {
    switch (r.location) {
      case MemoryLocation::kLocalVram:
        c.mtype = r.uncached ? Mtype::kUc : (coherent ? Mtype::kCc : Mtype::kRw);
        c.snooped = chip == Chip::kAldebaran && r.cpu_attached_xgmi;
        break;
      case MemoryLocation::kPeerVramHive:
      case MemoryLocation::kPeerVramPcie:
        c.mtype = (r.uncached || coherent) ? Mtype::kUc : Mtype::kNc;
        c.snooped = r.location == MemoryLocation::kPeerVramHive;
        break;
      case MemoryLocation::kSystem:
        c.mtype = (r.uncached || coherent) ? Mtype::kUc : Mtype::kNc;
        c.snooped = true;
        break;
    }
    return c;
  }
  c.mtype = (r.uncached || coherent) ? Mtype::kUc : Mtype::kNc;
  c.snooped = r.location == MemoryLocation::kSystem;
  return c;
}

uint64_t gfx9_mtype_bits(Mtype mtype) {
  // 9.4: NC 0, WC/RW 1, CC 2, UC 3 in bits 58:57.
  constexpr uint64_t kCode[] = {0, 1, 2, 1, 3};   // kNc, kWc, kCc, kRw, kUc
  const uint32_t index = static_cast<uint32_t>(mtype);
  return (index < 5 ? kCode[index] : 0) << pte::kMtypeShiftGc9;
}

uint64_t user_pte_flags(Chip chip, const MappingRequest& r) {
  const MtypeChoice c = choose_mtype(chip, r);
  uint64_t flags = gfx9_mtype_bits(c.mtype);
  flags |= r.readable ? pte::kReadable : 0;
  flags |= r.writeable ? pte::kWriteable : 0;
  flags |= r.executable ? pte::kExecutable : 0;
  // System memory and a peer's VRAM over PCIe are bus addresses.
  const bool system = r.location == MemoryLocation::kSystem || r.location == MemoryLocation::kPeerVramPcie;
  flags |= system ? pte::kSystem : 0;
  flags |= c.snooped ? pte::kSnooped : 0;
  flags |= r.prt ? pte::kPrt : pte::kValid;
  return flags;
}

uint64_t gart_pte_flags(bool system, bool writeable) {
  uint64_t flags = gfx9_mtype_bits(Mtype::kUc) | pte::kExecutable | pte::kValid | pte::kReadable;
  flags |= writeable ? pte::kWriteable : 0;
  flags |= system ? (pte::kSystem | pte::kSnooped) : 0;
  return flags;
}

// --- AmdGfx9Gart ---------------------------------------------------------------------------------------------------------------------

GmcStatus AmdGfx9Gart::attach(ArrayView<uint64_t> table, uint64_t table_mc, uint64_t gart_start, uint64_t gart_bytes) {
  const uint64_t pages = gart_bytes >> 12;
  if (pages == 0 || (gart_bytes & 0xFFF) != 0 || (gart_start & 0xFFF) != 0 || (table_mc & 0xFFF) != 0 ||
      (table_mc & ~kPteAddressMask) != 0 || table.size() < pages) [[unlikely]] {
    return GmcStatus::kBadValue;
  }
  table_ = table.first(pages);
  vram_ = nullptr;
  vram_offset_ = 0;
  table_mc_ = table_mc;
  gart_start_ = gart_start;
  pages_ = pages;
  for (uint64_t& e : table_) e = 0;
  return GmcStatus::kOk;
}

GmcStatus AmdGfx9Gart::attach_vram(AmdGfx9VramAccess& vram, uint64_t table_offset, uint64_t table_mc, uint64_t gart_start,
                                   uint64_t gart_bytes) {
  const uint64_t pages = gart_bytes >> 12;
  const uint64_t bytes = table_bytes(gart_bytes);
  if (pages == 0 || (gart_bytes & 0xFFF) != 0 || (gart_start & 0xFFF) != 0 || (table_mc & 0xFFF) != 0 ||
      (table_mc & ~kPteAddressMask) != 0 || (table_offset & 0xFFF) != 0 || bytes > vram.vram_bytes() ||
      table_offset > vram.vram_bytes() - bytes) [[unlikely]] {
    return GmcStatus::kBadValue;
  }
  if (!vram.fill32(table_offset, bytes, 0)) [[unlikely]] return GmcStatus::kBadValue;
  table_ = ArrayView<uint64_t>();
  vram_ = &vram;
  vram_offset_ = table_offset;
  table_mc_ = table_mc;
  gart_start_ = gart_start;
  pages_ = pages;
  return GmcStatus::kOk;
}

bool AmdGfx9Gart::put(uint64_t page, uint64_t value) {
  if (vram_) return vram_->write64(vram_offset_ + page * 8, value);
  table_[page] = value;
  return true;
}

uint64_t AmdGfx9Gart::entry(uint64_t page) const {
  if (page >= pages_) [[unlikely]] return 0;
  if (!vram_) return table_[page];
  uint64_t value = 0;
  return vram_->read64(vram_offset_ + page * 8, &value) ? value : 0;
}

GmcStatus AmdGfx9Gart::bind(uint64_t first_page, ArrayView<const uint64_t> pages, bool system, bool writeable) {
  if (first_page > pages_ || pages.size() > pages_ - first_page) [[unlikely]] return GmcStatus::kBadValue;
  for (const uint64_t address : pages) {
    if ((address & ~kPteAddressMask) != 0) [[unlikely]] return GmcStatus::kBadValue;   // misaligned or wider than 48 bits
  }
  const uint64_t flags = gart_pte_flags(system, writeable);
  uint64_t at = first_page;
  for (const uint64_t address : pages) {
    if (!put(at++, address | flags)) [[unlikely]] return GmcStatus::kBadValue;
  }
  return GmcStatus::kOk;
}

GmcStatus AmdGfx9Gart::bind_contiguous(uint64_t first_page, uint64_t first_address, uint64_t count, bool system, bool writeable) {
  if (first_page > pages_ || count > pages_ - first_page) [[unlikely]] return GmcStatus::kBadValue;
  // The last page must still fit the PTE address field (count is at most the GART's page count, so the product cannot wrap).
  if ((first_address & ~kPteAddressMask) != 0 || (count != 0 && ((count - 1) << 12) > kPteAddressMask - first_address)) [[unlikely]] {
    return GmcStatus::kBadValue;
  }
  const uint64_t flags = gart_pte_flags(system, writeable);
  for (uint64_t i = 0; i < count; ++i) {
    if (!put(first_page + i, (first_address + (i << 12)) | flags)) [[unlikely]] return GmcStatus::kBadValue;
  }
  return GmcStatus::kOk;
}

GmcStatus AmdGfx9Gart::unbind(uint64_t first_page, uint64_t count) {
  if (first_page > pages_ || count > pages_ - first_page) [[unlikely]] return GmcStatus::kBadValue;
  for (uint64_t i = 0; i < count; ++i) {
    if (!put(first_page + i, 0)) [[unlikely]] return GmcStatus::kBadValue;
  }
  return GmcStatus::kOk;
}

// --- Fault interrupt (9.7) -----------------------------------------------------------------------------------------------------------

bool decode_vm_fault_iv(Chip chip, uint32_t client_id, ArrayView<const uint32_t> src, VmFaultIv* out) {
  if (src.size() < 3) [[unlikely]] return false;
  VmFaultIv f;
  if (client_id == kClientUtcl2) {
    f.hub = HubId::kGfx;
  } else if (client_id == kClientVmc) {
    f.hub = HubId::kMm0;
  } else if (client_id == kClientVmc1 && chip == Chip::kArcturus) {
    f.hub = HubId::kMm1;
  } else [[unlikely]] {
    return false;
  }
  f.address = (uint64_t{src[0]} << 12) | (uint64_t{src[1] & 0xF} << 44);
  f.retry = (src[1] & 0x80) != 0;
  f.read = (src[1] & 0x40) != 0;
  f.write = (src[1] & 0x20) != 0;
  f.execute = (src[1] & 0x10) != 0;
  f.cam_entry = static_cast<uint16_t>(src[2] & 0x3FF);
  *out = f;
  return true;
}

// --- AmdGfx9Gmc ----------------------------------------------------------------------------------------------------------------------

AmdGfx9Gmc::AmdGfx9Gmc(amd_core::AmdCoreMmio& mmio, Chip chip, uint8_t rev_id, const Bases& bases, bool virtual_function)
    : mmio_(mmio), chip_(chip), rev_id_(rev_id), bases_(bases), virtual_function_(virtual_function), gfx_(mmio, chip, bases, HubId::kGfx),
      mm0_(mmio, chip, bases, HubId::kMm0), mm1_(mmio, chip, bases, HubId::kMm1) {}

GmcStatus AmdGfx9Gmc::read_xgmi(XgmiInfo* out) {
  const ChipInfo& info = chip_info(chip_);
  if (!info.xgmi) [[unlikely]] return GmcStatus::kAbsent;
  const uint32_t cntl_index = chip_ == Chip::kVega20 ? xgmi_reg::kLfbCntlVega20 : xgmi_reg::kLfbCntlArcturus;
  const uint32_t size_index = chip_ == Chip::kVega20 ? xgmi_reg::kLfbSizeVega20 : xgmi_reg::kLfbSizeArcturus;
  const uint32_t cntl = mmio_.read(bases_.gc[0] + cntl_index);
  const uint32_t size = mmio_.read(bases_.gc[0] + size_index);
  if (cntl == kAllOnes || size == kAllOnes) [[unlikely]] return GmcStatus::kDeviceLost;
  XgmiInfo x;
  const uint32_t max_region = xgmi_reg::kPfMaxRegion.take(cntl);
  x.node_id = xgmi_reg::kPfLfbRegion.take(cntl);
  x.enabled = max_region != 0;
  x.node_count = max_region + 1;
  x.segment_bytes = uint64_t{xgmi_reg::kPfLfbSize.take(size)} << 24;
  if (x.enabled) {
    // 9.2: the largest physical node ID GFXHUB 1.1 accepts is 3, 7 or 15.
    if (x.node_id >= info.max_hive_nodes || x.node_count > info.max_hive_nodes || x.node_id > max_region || x.segment_bytes == 0)
        [[unlikely]] {
      return GmcStatus::kBadValue;
    }
  } else {
    x.node_id = 0;
    x.node_count = 1;
    x.segment_bytes = 0;
  }
  xgmi_nodes_ = x.node_count;
  *out = x;
  return GmcStatus::kOk;
}

GmcStatus AmdGfx9Gmc::read_fb(AmdGfx9Nbio& nbio, FbInfo* out) {
  FbInfo fb;
  uint32_t base = 0, top = 0, offset = 0;
  const HubStatus s = mm0_.read_fb_location(&base, &top);
  if (s != HubStatus::kOk) [[unlikely]] return s == HubStatus::kDeviceLost ? GmcStatus::kDeviceLost : GmcStatus::kAbsent;
  const HubStatus o = gfx_.read_fb_offset(&offset);
  if (o != HubStatus::kOk) [[unlikely]] return o == HubStatus::kDeviceLost ? GmcStatus::kDeviceLost : GmcStatus::kAbsent;
  fb.fb_location_base = uint64_t{base} << 24;
  fb.fb_location_top = uint64_t{top} << 24;
  fb.vram_base_offset = uint64_t{offset} << 24;
  const uint32_t mib = nbio.config_memsize_mib();
  if (mib == kAllOnes) [[unlikely]] return GmcStatus::kDeviceLost;
  fb.vram_bytes = uint64_t{mib} << 20;
  if (chip_info(chip_).xgmi) {
    const GmcStatus x = read_xgmi(&fb.xgmi);
    if (x != GmcStatus::kOk) [[unlikely]] return x;
  }
  *out = fb;
  return GmcStatus::kOk;
}

GmcStatus AmdGfx9Gmc::place_windows(const FbInfo& fb, uint64_t extra_gart_bytes, bool agp_requested, bool pdb0,
                                    amd_core::McLayout* out) const {
  const uint64_t gart = gart_bytes(chip_);
  if (extra_gart_bytes > ~uint64_t{0} - gart) [[unlikely]] return GmcStatus::kBadValue;
  amd_core::McLayoutInput in;
  in.generation = amd_core::GmcGeneration::kGc9;
  in.gc = amd_core::IpVersion::decode(chip_info(chip_).ip.gc);
  in.fb_location_base = fb.fb_location_base;
  in.vram_bytes = fb.vram_bytes;
  in.gart_bytes = gart + extra_gart_bytes;
  in.virtual_function = virtual_function_;
  in.agp_requested = agp_requested;
  if (fb.xgmi.enabled) {
    in.xgmi_physical_node = fb.xgmi.node_id;
    in.xgmi_node_count = fb.xgmi.node_count;
    in.xgmi_node_segment_bytes = fb.xgmi.segment_bytes;
  }
  in.pdb0 = pdb0;
  const amd_core::McLayoutError e = amd_core::place_mc_windows(in, out);
  if (e == amd_core::McLayoutError::kNone) return GmcStatus::kOk;
  return e == amd_core::McLayoutError::kNoVram || e == amd_core::McLayoutError::kNoGart ? GmcStatus::kBadValue : GmcStatus::kNoRoom;
}

bool AmdGfx9Gmc::hdp_word(uint32_t index, uint32_t* out) const {
  if (bases_.hdp == 0) [[unlikely]] return false;
  *out = bases_.hdp + index;
  return true;
}

GmcStatus AmdGfx9Gmc::hdp_init(AmdGfx9Nbio& nbio, uint64_t vram_start) {
  uint32_t misc = 0, mmhub = 0, base = 0, base_hi = 0;
  if (!hdp_word(hdp_reg::kMiscCntl, &misc) || !hdp_word(hdp_reg::kMmhubCntl, &mmhub) || !hdp_word(hdp_reg::kNonsurfaceBase, &base) ||
      !hdp_word(hdp_reg::kNonsurfaceBaseHi, &base_hi)) [[unlikely]] {
    return GmcStatus::kAbsent;
  }
  const uint32_t hdp = chip_info(chip_).ip.hdp;
  {
    kernel::ScopedMutex guard(hdp_mutex_);
    if (hdp == v(4, 2, 1)) {
      (void)mmio_.update(mmhub, hdp_reg::kMmhubCntlGcc.mask(), hdp_reg::kMmhubCntlGcc.place(1));
    }
    if (!virtual_function_) {
      uint32_t mask = hdp_reg::kMiscFlushInvalidateCache.mask();
      uint32_t value = hdp_reg::kMiscFlushInvalidateCache.place(1);
      if (hdp == v(4, 4, 0)) {
        mask |= hdp_reg::kMiscReadBufferWatermark.mask();
        value |= hdp_reg::kMiscReadBufferWatermark.place(kHdpReadBufferWatermark);
      }
      (void)mmio_.update(misc, mask, value);
      mmio_.write(base, static_cast<uint32_t>(vram_start >> 8));
      mmio_.write(base_hi, static_cast<uint32_t>(vram_start >> 40));
    }
  }
  nbio.hdp_flush();
  return GmcStatus::kOk;
}

GmcStatus AmdGfx9Gmc::hdp_invalidate() {
  if (!hdp_invalidate_needed(chip_)) return GmcStatus::kOk;
  uint32_t w = 0;
  if (!hdp_word(hdp_reg::kReadCacheInvalidate, &w)) [[unlikely]] return GmcStatus::kAbsent;
  mmio_.write(w, 1);
  (void)mmio_.read(w);
  return GmcStatus::kOk;
}

GmcStatus AmdGfx9Gmc::set_hdp_light_sleep(bool enable) {
  if (!(clock_gating_flags(chip_) & kCgHdpLs)) return GmcStatus::kOk;
  uint32_t w = 0;
  if (!hdp_word(hdp_reg::kMemPower, &w)) [[unlikely]] return GmcStatus::kAbsent;
  const uint32_t bits = hdp_uses_mem_power_ls(chip_) ? hdp_reg::kMemPowerLsEnable : hdp_reg::kMemPowerCtrlLsBits;
  kernel::ScopedMutex guard(hdp_mutex_);
  const uint32_t old = mmio_.read(w);
  if (old == kAllOnes) [[unlikely]] return GmcStatus::kDeviceLost;
  const uint32_t value = enable ? (old | bits) : (old & ~bits);
  if (value != old) mmio_.write(w, value);
  return GmcStatus::kOk;
}

GmcStatus AmdGfx9Gmc::query_hdp_ras(uint32_t* uncorrectable) {
  if (!chip_info(chip_).ras) [[unlikely]] return GmcStatus::kAbsent;
  uint32_t w = 0;
  if (!hdp_word(hdp_reg::kEdcCnt, &w)) [[unlikely]] return GmcStatus::kAbsent;
  kernel::ScopedMutex guard(hdp_mutex_);
  const uint32_t count = mmio_.read(w);   // before HDP 4.4.0 this read also clears the counter
  if (count == kAllOnes) [[unlikely]] return GmcStatus::kDeviceLost;
  if (chip_info(chip_).ip.hdp >= v(4, 4, 0)) mmio_.write(w, 0);
  *uncorrectable += count;
  return GmcStatus::kOk;
}

GmcStatus AmdGfx9Gmc::hw_init(AmdGfx9Gc& gc, AmdGfx9Nbio& nbio, IGmcPlatform& platform, const GmcInitParams& p, HubStatus* hub_status) {
  HubStatus local = HubStatus::kOk;
  HubStatus& hs = hub_status ? *hub_status : local;
  hs = HubStatus::kOk;
  const ChipInfo& info = chip_info(chip_);
  // A hub this unit cannot program (Aldebaran's MMHUB 1.7) stops the sequence before anything is written.
  for (uint32_t i = 0; i < hub_count(); ++i) {
    if (!hub(static_cast<HubId>(i)).present()) [[unlikely]] {
      hs = HubStatus::kAbsent;
      return GmcStatus::kAbsent;
    }
  }
  // 1. MMHUB and ATHUB golden registers.
  if (gc.apply_golden_step(GoldenStep::kMmhubAthub, p.die_id) != GcStatus::kOk) [[unlikely]] return GmcStatus::kGoldenFailed;
  // 2. Legacy VGA off on the chips with display.
  if (info.display != Display::kNone && !platform.release_legacy_vga()) [[unlikely]] return GmcStatus::kPlatformFailed;
  // 3. MMHUB power gating through the SMU (Raven, Raven2).
  if (mmhub_power_gating(chip_) && !platform.request_mmhub_power_gating()) [[unlikely]] return GmcStatus::kPlatformFailed;
  // 4. HDP.
  const GmcStatus h = hdp_init(nbio, p.layout.vram_start);
  if (h != GmcStatus::kOk) [[unlikely]] return h;
  // 5. Fault defaults on every hub.
  for (uint32_t i = 0; i < hub_count(); ++i) {
    hs = hub(static_cast<HubId>(i)).set_fault_default(p.fault_redirect);
    if (hs != HubStatus::kOk) [[unlikely]] return GmcStatus::kHubFailed;
  }
  // 6. VMID 0 on every hub.
  hs = flush_vmid_all_hubs(0, FlushType::kLegacy);
  if (hs != HubStatus::kOk) [[unlikely]] return GmcStatus::kHubFailed;
  // 7. UMC RAS.
  if (info.ras && !platform.umc_init()) [[unlikely]] return GmcStatus::kPlatformFailed;
  // 8. GART: GFXHUB first, then the MMHUB(s).
  HubInitConfig c;
  c.virtual_function = virtual_function_;
  c.fb_start = p.layout.vram_start;
  c.fb_end = p.layout.vram_end;
  c.gart_pde = p.gart_pde;
  c.gart_start = p.layout.gart_start;
  c.gart_end = p.layout.gart_end;
  c.agp_start = p.layout.agp_start;
  c.agp_end = p.layout.agp_end;
  c.scratch_page = p.scratch_page;
  c.dummy_page = p.dummy_page;
  c.pdb0 = p.pdb0;
  c.xgmi_cpu_attached = p.xgmi_cpu_attached;
  c.retry_faults = p.retry_faults;
  c.geometry = geometry();
  for (uint32_t i = 0; i < hub_count(); ++i) {
    hs = hub(static_cast<HubId>(i)).init(c);
    if (hs != HubStatus::kOk) [[unlikely]] return GmcStatus::kHubFailed;
  }
  return GmcStatus::kOk;
}

GmcStatus AmdGfx9Gmc::gart_disable() {
  GmcStatus result = GmcStatus::kOk;
  for (uint32_t i = 0; i < hub_count(); ++i) {
    AmdGfx9Hub& h = hub(static_cast<HubId>(i));
    if (!h.present()) [[unlikely]] {
      result = GmcStatus::kAbsent;
      continue;
    }
    if (h.disable() != HubStatus::kOk || h.set_fault_interrupts(false) != HubStatus::kOk) [[unlikely]] result = GmcStatus::kHubFailed;
  }
  return result;
}

GmcStatus AmdGfx9Gmc::set_fault_interrupts(bool enable) {
  for (uint32_t i = 0; i < hub_count(); ++i) {
    const HubStatus s = hub(static_cast<HubId>(i)).set_fault_interrupts(enable);
    if (s == HubStatus::kAbsent) [[unlikely]] return GmcStatus::kAbsent;
    if (s != HubStatus::kOk) [[unlikely]] return GmcStatus::kHubFailed;
  }
  return GmcStatus::kOk;
}

void AmdGfx9Gmc::attach_kiq(amd_core::AmdCoreKiq* kiq, bool write_wait) {
  kernel::ScopedMutex guard(kiq_mutex_);
  kiq_ = kiq;
  kiq_write_wait_ = write_wait;
}

bool AmdGfx9Gmc::kiq_attached() {
  kernel::ScopedMutex guard(kiq_mutex_);
  return kiq_ != nullptr;
}

HubStatus AmdGfx9Gmc::flush_vmid(uint32_t vmid, HubId id, FlushType type) {
  {
    kernel::ScopedMutex guard(kiq_mutex_);
    if (kiq_ != nullptr) return hub(id).kiq_flush(*kiq_, vmid, type, kiq_write_wait_, hive_heavyweight_first());
  }
  return hub(id).flush(vmid, type, virtual_function_, hive_heavyweight_first());
}

HubStatus AmdGfx9Gmc::flush_vmid_all_hubs(uint32_t vmid, FlushType type) {
  for (uint32_t i = 0; i < hub_count(); ++i) {
    const HubStatus s = flush_vmid(vmid, static_cast<HubId>(i), type);
    if (s != HubStatus::kOk) [[unlikely]] return s;
  }
  return HubStatus::kOk;
}

HubStatus AmdGfx9Gmc::flush_pasid(uint32_t pasid, FlushType type, bool all_hubs, uint32_t* flushed) {
  if (pasid == 0 || pasid > kVmidPasidMask || static_cast<uint32_t>(type) > 2) [[unlikely]] return HubStatus::kBadConfig;
  {
    kernel::ScopedMutex guard(kiq_mutex_);
    if (kiq_ != nullptr) {
      if (flushed) *flushed = 0;
      if (hive_heavyweight_first() &&
          kiq_->invalidate_tlbs(pasid, static_cast<uint32_t>(FlushType::kHeavyweight), all_hubs) != amd_core::KiqStatus::kOk) [[unlikely]] {
        return HubStatus::kKiqFailed;
      }
      return kiq_->invalidate_tlbs(pasid, static_cast<uint32_t>(type), all_hubs) == amd_core::KiqStatus::kOk ? HubStatus::kOk
                                                                                                             : HubStatus::kKiqFailed;
    }
  }
  if (bases_.athub == 0) [[unlikely]] return HubStatus::kBadConfig;
  uint32_t mask = 0;
  for (uint32_t vmid = 1; vmid < kVmidCount; ++vmid) {
    const uint32_t mapping = mmio_.read(bases_.athub + reg::athub::kAtcVmid0PasidMapping.offset + vmid);
    if (mapping == kAllOnes) [[unlikely]] return HubStatus::kDeviceLost;
    const bool valid = reg::athub::kAtcVmid0PasidMapping_Valid.take(mapping) != 0;
    if (!valid || reg::athub::kAtcVmid0PasidMapping_Pasid.take(mapping) != pasid) continue;
    const HubStatus s = all_hubs ? flush_vmid_all_hubs(vmid, type) : flush_vmid(vmid, HubId::kGfx, type);
    if (s != HubStatus::kOk) [[unlikely]] return s;
    mask |= 1u << vmid;
  }
  if (flushed) *flushed = mask;
  return HubStatus::kOk;
}

}  // namespace hardware::amd_gfx9
