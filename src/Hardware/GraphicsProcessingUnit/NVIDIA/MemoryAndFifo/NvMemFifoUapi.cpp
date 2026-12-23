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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.hpp"

namespace hardware::nv_memfifo {

namespace {

using D = NvMemFifoIoctlDirection;
using E = NvMemFifoErrno;
using G = NvMemFifoGeneration;
using I = NvMemFifoIoctl;

// Table 17.1.
constexpr NvMemFifoIoctlInfo kIoctls[] = {
    {I::GetParam, "GETPARAM", D::ReadWrite, sizeof(NvMemFifoUapiGetParam), true},
    {I::SetParam, "SETPARAM", D::None, 0, false},
    {I::ChannelAlloc, "CHANNEL_ALLOC", D::ReadWrite, sizeof(NvMemFifoUapiChannelAlloc), true},
    {I::ChannelFree, "CHANNEL_FREE", D::Write, sizeof(NvMemFifoUapiChannelFree), true},
    {I::GrObjAlloc, "GROBJ_ALLOC", D::None, 0, false},
    {I::NotifierObjAlloc, "NOTIFIEROBJ_ALLOC", D::ReadWrite, sizeof(NvMemFifoUapiNotifierObjAlloc), false},
    {I::GpuObjFree, "GPUOBJ_FREE", D::None, 0, false},
    {I::Nvif, "NVIF", D::None, 0, false},
    {I::SvmInit, "SVM_INIT", D::ReadWrite, sizeof(NvMemFifoUapiSvmInit), true},
    {I::SvmBind, "SVM_BIND", D::ReadWrite, sizeof(NvMemFifoUapiSvmBind), true},
    {I::VmInit, "VM_INIT", D::ReadWrite, sizeof(NvMemFifoUapiVmInit), true},
    {I::VmBind, "VM_BIND", D::ReadWrite, sizeof(NvMemFifoUapiVmBind), true},
    {I::Exec, "EXEC", D::ReadWrite, sizeof(NvMemFifoUapiExec), true},
    {I::GetZcullInfo, "GET_ZCULL_INFO", D::Read, sizeof(NvMemFifoUapiZcullInfo), true},
    {I::GemNew, "GEM_NEW", D::ReadWrite, sizeof(NvMemFifoUapiGemNew), true},
    {I::GemPushbuf, "GEM_PUSHBUF", D::ReadWrite, sizeof(NvMemFifoUapiGemPushbuf), true},
    {I::GemCpuPrep, "GEM_CPU_PREP", D::Write, sizeof(NvMemFifoUapiCpuPrep), true},
    {I::GemCpuFini, "GEM_CPU_FINI", D::Write, sizeof(NvMemFifoUapiCpuFini), true},
    {I::GemInfo, "GEM_INFO", D::ReadWrite, sizeof(NvMemFifoUapiGemInfo), true},
};

constexpr uint32_t kIoctlTypeDrm = 'd';
constexpr uint64_t kGpAddressBits = 40;
constexpr uint64_t kGpExtendedBits = 17;   // SET_PB_SEGMENT_EXTENDED_BASE word 0 [24:8]

bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

uint32_t default_big_page(const NvMemFifoChip& chip, uint32_t big_page_bytes) {
  if (big_page_bytes != 0) return big_page_bytes;
  return chip.chipset >= 0x120 ? 0x10000 : 0x20000;   // as NvMemFifoSpaceConfig: 128 KiB before GM200, 64 KiB from GM200
}

}  // namespace

const char* nvmf_errno_name(NvMemFifoErrno error) {
  switch (error) {
    case E::Ok: return "ok";
    case E::Enoent: return "ENOENT";
    case E::Enomem: return "ENOMEM";
    case E::Efault: return "EFAULT";
    case E::Ebusy: return "EBUSY";
    case E::Enodev: return "ENODEV";
    case E::Einval: return "EINVAL";
    case E::Enospc: return "ENOSPC";
    case E::Enosys: return "ENOSYS";
  }
  return "unknown";
}

// ---- Ioctls ----

const NvMemFifoIoctlInfo* nvmf_ioctl_info(uint32_t number) {
  for (const NvMemFifoIoctlInfo& info : kIoctls) {
    if (static_cast<uint32_t>(info.number) == number) return &info;
  }
  return nullptr;
}

uint32_t nvmf_ioctl_code(const NvMemFifoIoctlInfo& info) {
  if (info.size == 0) return 0;
  return (static_cast<uint32_t>(info.direction) << 30) | (uint32_t{info.size} << 16) | (kIoctlTypeDrm << 8) |
         (kNvmfDrmCommandBase + static_cast<uint32_t>(info.number));
}

NvMemFifoErrno nvmf_ioctl_decode(uint32_t code, const NvMemFifoIoctlInfo** out) {
  *out = nullptr;
  const uint32_t type = (code >> 8) & 0xff;
  const uint32_t nr = code & 0xff;
  if (type != kIoctlTypeDrm || nr < kNvmfDrmCommandBase) [[unlikely]] return E::Einval;
  const NvMemFifoIoctlInfo* info = nvmf_ioctl_info(nr - kNvmfDrmCommandBase);
  if (info == nullptr || !info->offered || nvmf_ioctl_code(*info) != code) [[unlikely]] return E::Einval;
  *out = info;
  return E::Ok;
}

// ---- GETPARAM ----

uint32_t nvmf_uapi_exec_push_max(const NvMemFifoChip& chip) {
  constexpr uint32_t kIbMax = 1023;
  return chip.gpfifo ? kIbMax / 2 - 1 : 0;
}

NvMemFifoErrno nvmf_uapi_getparam(const NvMemFifoChip& chip, INvMemFifoUapiDevice& device, uint64_t param, uint64_t* value) {
  const bool soc = device.bus_type() == NvMemFifoBusType::Soc;
  switch (param) {
    case kNvmfParamPciVendor: *value = soc ? 0 : device.pci_vendor(); return E::Ok;
    case kNvmfParamPciDevice: *value = soc ? 0 : device.pci_device(); return E::Ok;
    case kNvmfParamBusType: *value = static_cast<uint64_t>(device.bus_type()); return E::Ok;
    case kNvmfParamFbSize: *value = device.vram_for_buffers(); return E::Ok;
    case kNvmfParamAgpSize: *value = device.gart_for_buffers(); return E::Ok;
    case kNvmfParamChipsetId: *value = chip.chipset; return E::Ok;
    case kNvmfParamVmVramBase: *value = 0; return E::Ok;
    case kNvmfParamGraphUnits: {
      const Optional<uint64_t> units = device.graph_units();
      if (!units.has_value()) [[unlikely]] return E::Einval;
      *value = units.value();
      return E::Ok;
    }
    case kNvmfParamPtimerTime: *value = device.gpu_time_ns(); return E::Ok;
    case kNvmfParamHasBoUsage:
    case kNvmfParamHasPageflip:
    case kNvmfParamHasVmaTilemode: *value = 1; return E::Ok;
    case kNvmfParamExecPushMax: *value = nvmf_uapi_exec_push_max(chip); return E::Ok;
    case kNvmfParamVramBarSize: *value = device.bar1_bytes(); return E::Ok;
    case kNvmfParamVramUsed: *value = device.vram_in_use(); return E::Ok;
    default: return E::Einval;
  }
}

// ---- CHANNEL_ALLOC ----

NvMemFifoErrno nvmf_uapi_channel_engine(const NvMemFifoChip& chip, uint32_t fb_ctxdma_handle, uint32_t tt_ctxdma_handle,
                                        uint32_t engines_with_runlist, NvMemFifoUapiEngine* out) {
  constexpr uint32_t kNone = ~0u;
  NvMemFifoUapiEngine engine = NvMemFifoUapiEngine::Gr;
  if (chip.at_least(G::Kepler) && fb_ctxdma_handle == kNone) {
    switch (tt_ctxdma_handle) {
      case 0x01: engine = NvMemFifoUapiEngine::Gr; break;
      case 0x02: engine = NvMemFifoUapiEngine::Mspdec; break;
      case 0x04: engine = NvMemFifoUapiEngine::Msppp; break;
      case 0x08: engine = NvMemFifoUapiEngine::Msvld; break;
      case 0x30: engine = NvMemFifoUapiEngine::Ce; break;
      case 0x300: engine = NvMemFifoUapiEngine::Nvdec; break;
      default: return E::Enosys;
    }
  } else if (fb_ctxdma_handle == kNone || tt_ctxdma_handle == kNone) [[unlikely]] {
    return E::Einval;
  }
  if ((engines_with_runlist & nvmf_uapi_engine_bit(engine)) == 0) [[unlikely]] return E::Einval;
  *out = engine;
  return E::Ok;
}

NvMemFifoErrno nvmf_uapi_channel_reply(const NvMemFifoChip& chip, const NvMemFifoUapiChannelReply& reply, NvMemFifoUapiChannelAlloc* out) {
  if (!chip.channel_usable(reply.channel)) [[unlikely]] return E::Einval;
  uint32_t domains = kNvmfDomainVram | kNvmfDomainGart;
  if (!chip.gpfifo) {
    if (reply.ring_domain != kNvmfDomainVram && reply.ring_domain != kNvmfDomainGart) [[unlikely]] return E::Einval;
    domains = reply.ring_domain;
  }
  out->channel = static_cast<int32_t>(reply.channel);
  out->pushbuf_domains = domains;
  out->notifier_handle = reply.notifier_handle;
  for (NvMemFifoUapiSubchannel& s : out->subchan) s = NvMemFifoUapiSubchannel{0, 0};
  out->nr_subchan = 0;
  if (chip.generation == G::Nv04) {
    out->subchan[1] = NvMemFifoUapiSubchannel{reply.software_handle, kNvmfSoftwareClass};
    out->nr_subchan = 2;
  }
  return E::Ok;
}

// ---- The client ----

uint64_t NvMemFifoUapiClient::va_end() const {
  const uint64_t chip_end = chip_.va_bits >= 64 ? ~uint64_t{0} : uint64_t{1} << chip_.va_bits;
  return chip_end < kNvmfUapiVaEnd ? chip_end : kNvmfUapiVaEnd;
}

NvMemFifoErrno NvMemFifoUapiClient::vm_init(const NvMemFifoUapiVmInit& args) {
  if (!chip_.gpfifo || mode_ != Mode::Undecided) [[unlikely]] return E::Enosys;
  const uint64_t start = args.kernel_managed_addr;
  const uint64_t size = args.kernel_managed_size;
  if (size > ~uint64_t{0} - start || start + size > va_end()) [[unlikely]] return E::Einval;
  kernel_start_ = start;
  kernel_end_ = start + size;
  mode_ = Mode::VmBind;
  return E::Ok;
}

bool NvMemFifoUapiClient::user_range(uint64_t addr, uint64_t range) const {
  if (range == 0 || range > ~uint64_t{0} - addr) [[unlikely]] return false;
  const uint64_t end = addr + range;
  if (end > va_end()) [[unlikely]] return false;
  return end <= kernel_start_ || addr >= kernel_end_;
}

// ---- GEM_NEW and GEM_INFO ----

NvMemFifoUapiPageCaps nvmf_uapi_page_caps(const NvMemFifoChip& chip, uint32_t big_page_bytes, uint8_t page_shift) {
  NvMemFifoUapiPageCaps caps;
  const bool vram = !chip.tegra;   // Tegra has no VRAM: every page maps system memory (9.5.2, 9.5.3)
  if (page_shift == 12) {
    caps = NvMemFifoUapiPageCaps{chip.mmu != NvMemFifoMmuFormat::None, vram, true, false};
    return caps;
  }
  switch (chip.mmu) {
    case NvMemFifoMmuFormat::None: break;
    case NvMemFifoMmuFormat::Nv50:
      // 64 KiB: VRAM, compressible except on the MCP7x/MCP89 (stolen memory). 16 KiB (GT215+) has no row in the table of 9.5.1.
      if (page_shift == 16) caps = NvMemFifoUapiPageCaps{true, true, false, !chip.stolen_memory};
      break;
    case NvMemFifoMmuFormat::Gf100: {
      const uint32_t big = default_big_page(chip, big_page_bytes);
      if ((big == 0x10000 || big == 0x20000) && (uint32_t{1} << page_shift) == big) {
        caps = NvMemFifoUapiPageCaps{true, vram, chip.tegra, vram};
      }
      break;
    }
    case NvMemFifoMmuFormat::Ver2:
    case NvMemFifoMmuFormat::Ver3:
      if (page_shift == 16 || page_shift == 21) caps = NvMemFifoUapiPageCaps{true, vram, chip.tegra, vram};
      break;
  }
  return caps;
}

NvMemFifoErrno nvmf_uapi_gem_new(const NvMemFifoChip& chip, const NvMemFifoUapiGemNew& args, uint32_t big_page_bytes,
                                 bool compression_available, NvMemFifoUapiBufferLayout* out) {
  const NvMemFifoUapiGemInfo& info = args.info;
  const uint32_t placement = info.domain & (kNvmfDomainCpu | kNvmfDomainVram | kNvmfDomainGart);
  if (info.size == 0 || (info.domain & ~kNvmfDomainAll) != 0 || placement == 0) [[unlikely]] return E::Einval;
  if (args.align != 0 && !power_of_two(args.align)) [[unlikely]] return E::Einval;

  NvMemFifoUapiBufferLayout layout;
  layout.domains = info.domain;
  layout.tile_mode = info.tile_mode;
  layout.noncontig = (info.tile_flags & kNvmfTileNonContig) != 0;
  const uint32_t flags = info.tile_flags;
  bool want_compress = false;
  if (chip.mmu == NvMemFifoMmuFormat::None) {
    if ((flags & ~(0x7u | kNvmfTileNonContig)) != 0) [[unlikely]] return E::Einval;
    layout.legacy_tiling = static_cast<uint8_t>(flags & 0x7);
  } else if (chip.mmu == NvMemFifoMmuFormat::Nv50) {
    if ((flags & ~(0x7f00u | 0x30000u | kNvmfTileNonContig)) != 0) [[unlikely]] return E::Einval;
    layout.requested_kind = static_cast<uint8_t>((flags >> 8) & 0x7f);
    layout.nv50_comp = static_cast<uint8_t>((flags >> 16) & 0x3);
    if (layout.nv50_comp > 2 || !nvmf_kind_valid(chip, layout.requested_kind)) [[unlikely]] return E::Einval;
    want_compress = layout.nv50_comp != 0;
  } else {
    if ((flags & ~(0xff00u | kNvmfTileNonContig)) != 0) [[unlikely]] return E::Einval;
    layout.requested_kind = static_cast<uint8_t>((flags >> 8) & 0xff);
    if (!nvmf_kind_valid(chip, layout.requested_kind)) [[unlikely]] return E::Einval;
    want_compress = nvmf_kind_compressed(chip, layout.requested_kind);
  }

  // VRAM needs VRAM-capable pages (system memory on Tegra, which has none); GART and CPU need host-capable pages.
  const bool needs_vram = (placement & kNvmfDomainVram) != 0 && !chip.tegra;
  const bool needs_host = (placement & (kNvmfDomainGart | kNvmfDomainCpu)) != 0 || ((placement & kNvmfDomainVram) != 0 && chip.tegra);
  const bool nv50_comp_asked = chip.mmu == NvMemFifoMmuFormat::Nv50 && want_compress;
  want_compress = want_compress && compression_available && !needs_host;
  if (nv50_comp_asked && !want_compress) [[unlikely]] return E::Einval;   // NV50: refused, not dropped (9.5.1)

  uint8_t shift = 12;
  if (chip.mmu != NvMemFifoMmuFormat::None) {
    constexpr uint8_t kShifts[] = {21, 17, 16, 12};
    for (int pass = 0; pass < 2; ++pass) {
      bool found = false;
      for (const uint8_t s : kShifts) {
        const NvMemFifoUapiPageCaps caps = nvmf_uapi_page_caps(chip, big_page_bytes, s);
        const bool fits = caps.exists && (!needs_vram || caps.vram) && (!needs_host || caps.host) && (!want_compress || caps.compress) &&
                          (s == 12 || (uint64_t{1} << s) <= info.size);
        if (fits) {
          shift = s;
          found = true;
          break;
        }
      }
      if (found) break;
      // No compression-capable size fits: GF100+ falls back to the uncompressed kind; NV50 refuses.
      if (nv50_comp_asked) [[unlikely]] return E::Einval;
      want_compress = false;
    }
    NvMemFifoKindChoice choice;
    const NvMemFifoAperture aperture = needs_host ? NvMemFifoAperture::SystemCoherent : NvMemFifoAperture::Vram;
    const NvMemFifoKindStatus status = nvmf_choose_kind(chip, layout.requested_kind, aperture, shift, want_compress,
                                                        want_compress ? layout.nv50_comp : 0, &choice);
    if (status != NvMemFifoKindStatus::Ok) [[unlikely]] return E::Einval;
    layout.kind = choice.kind;
    layout.compressed = choice.compressed;
    if (!layout.compressed) layout.nv50_comp = 0;
  }

  const uint64_t page = uint64_t{1} << shift;
  if (info.size > ~uint64_t{0} - (page - 1)) [[unlikely]] return E::Einval;
  layout.page_shift = shift;
  layout.size = (info.size + page - 1) & ~(page - 1);
  layout.align = args.align > page ? args.align : page;
  *out = layout;
  return E::Ok;
}

uint32_t nvmf_uapi_tile_flags(const NvMemFifoChip& chip, const NvMemFifoUapiBufferLayout& layout) {
  uint32_t flags = layout.noncontig ? kNvmfTileNonContig : 0;
  if (chip.mmu == NvMemFifoMmuFormat::None) return flags | layout.legacy_tiling;
  flags |= uint32_t{layout.kind} << 8;
  if (chip.mmu == NvMemFifoMmuFormat::Nv50) flags |= uint32_t{layout.nv50_comp} << 16;
  return flags;
}

void nvmf_uapi_gem_info(const NvMemFifoChip& chip, uint32_t handle, uint32_t placement_domain, const NvMemFifoUapiBufferLayout& layout,
                        uint64_t gpu_va, uint64_t map_handle, NvMemFifoUapiGemInfo* out) {
  out->handle = handle;
  out->domain = placement_domain;
  out->size = layout.size;
  out->offset = gpu_va;
  out->map_handle = map_handle;
  out->tile_mode = layout.tile_mode;
  out->tile_flags = nvmf_uapi_tile_flags(chip, layout);
}

// ---- GEM_CPU_PREP ----

NvMemFifoUapiCpuWait nvmf_uapi_cpu_prep(const NvMemFifoUapiCpuPrep& args) {
  NvMemFifoUapiCpuWait wait;
  wait.no_wait = (args.flags & kNvmfCpuPrepNoWait) != 0;
  wait.for_write = (args.flags & kNvmfCpuPrepWrite) != 0;
  return wait;
}

// ---- Syncs, VM_BIND header, EXEC ----

NvMemFifoErrno nvmf_uapi_check_sync(const NvMemFifoUapiSync& sync, NvMemFifoSyncType* type) {
  const uint32_t t = sync.flags & kNvmfSyncTypeMask;
  if ((sync.flags & ~kNvmfSyncTypeMask) != 0 || t > static_cast<uint32_t>(NvMemFifoSyncType::Timeline)) [[unlikely]] return E::Einval;
  *type = static_cast<NvMemFifoSyncType>(t);
  return E::Ok;
}

NvMemFifoErrno nvmf_uapi_check_vm_bind(const NvMemFifoUapiClient& client, const NvMemFifoUapiVmBind& args) {
  if (!client.vm_bind_enabled()) [[unlikely]] return E::Enosys;
  if ((args.flags & ~kNvmfVmBindRunAsync) != 0) [[unlikely]] return E::Einval;
  if ((args.flags & kNvmfVmBindRunAsync) == 0 && (args.wait_count != 0 || args.sig_count != 0)) [[unlikely]] return E::Einval;
  return E::Ok;
}

NvMemFifoErrno NvMemFifoUapiGpBuilder::emit(const NvMemFifoGpEntry& entry) {
  if (count_ >= out_.size()) [[unlikely]] return E::Enospc;
  uint32_t w0 = 0;
  uint32_t w1 = 0;
  if (nvmf_encode_gp_entry(chip_, entry, &w0, &w1) != NvMemFifoGpError::None) [[unlikely]] return E::Einval;
  out_[count_++] = entry;
  return E::Ok;
}

NvMemFifoErrno NvMemFifoUapiGpBuilder::add(uint64_t va, uint64_t bytes, bool no_prefetch) {
  if (!chip_.gpfifo) [[unlikely]] return E::Enosys;
  if (bytes == 0 || ((va | bytes) & 3) != 0 || bytes > kNvmfMaxSegmentBytes) [[unlikely]] return E::Einval;
  const bool extended = chip_.at_least(G::Volta);
  const uint64_t top = uint64_t{1} << (extended ? kGpAddressBits + kGpExtendedBits : kGpAddressBits);
  if (va >= top || bytes > top - va) [[unlikely]] return E::Einval;
  const uint64_t last = va + bytes - 1;
  if ((va >> kGpAddressBits) != (last >> kGpAddressBits)) [[unlikely]] return E::Einval;   // one segment cannot cross a 2^40 boundary
  const uint32_t high = static_cast<uint32_t>(va >> kGpAddressBits);
  if (high != base_) {
    NvMemFifoGpEntry control;
    control.control_opcode = 4;   // SET_PB_SEGMENT_EXTENDED_BASE
    control.extended_base = high;
    const E e = emit(control);
    if (e != E::Ok) [[unlikely]] return e;
    base_ = high;
  }
  NvMemFifoGpEntry entry;
  entry.address = va & ((uint64_t{1} << kGpAddressBits) - 1);
  entry.length_words = static_cast<uint32_t>(bytes / 4);
  // NO_PREFETCH is GP_ENTRY1 bit 31 (SYNC) from GF100; the NV50/G84 classes have no such bit, so the hint has nothing to set there.
  entry.sync = no_prefetch && chip_.at_least(G::Fermi);
  return emit(entry);
}

NvMemFifoErrno NvMemFifoUapiGpBuilder::finish() {
  if (base_ == 0) return E::Ok;
  NvMemFifoGpEntry control;
  control.control_opcode = 4;
  control.extended_base = 0;
  const E e = emit(control);
  if (e != E::Ok) [[unlikely]] return e;
  base_ = 0;
  return E::Ok;
}

NvMemFifoErrno nvmf_uapi_exec(const NvMemFifoChip& chip, const NvMemFifoUapiClient& client, NvMemFifoUapiChannelState channel,
                              const NvMemFifoUapiExec& args, ArrayView<const NvMemFifoUapiExecPush> pushes,
                              ArrayView<NvMemFifoGpEntry> entries, uint64_t* entry_count) {
  *entry_count = 0;
  if (!chip.gpfifo || !client.vm_bind_enabled()) [[unlikely]] return E::Enosys;
  if (channel == NvMemFifoUapiChannelState::Unknown) [[unlikely]] return E::Enoent;
  if (channel == NvMemFifoUapiChannelState::Killed) [[unlikely]] return E::Enodev;
  if (args.push_count > nvmf_uapi_exec_push_max(chip) || pushes.size() != args.push_count) [[unlikely]] return E::Einval;
  for (const NvMemFifoUapiExecPush& push : pushes) {
    if ((push.flags & ~kNvmfExecNoPrefetch) != 0 || push.va_len > kNvmfMaxSegmentBytes) [[unlikely]] return E::Einval;
  }
  NvMemFifoUapiGpBuilder builder(chip, entries);
  for (const NvMemFifoUapiExecPush& push : pushes) {
    const E e = builder.add(push.va, push.va_len, (push.flags & kNvmfExecNoPrefetch) != 0);
    if (e != E::Ok) [[unlikely]] return e;
  }
  const E e = builder.finish();
  if (e != E::Ok) [[unlikely]] return e;
  *entry_count = builder.count();
  return E::Ok;
}

// ---- SVM ----

NvMemFifoErrno nvmf_uapi_check_svm_bind(const NvMemFifoUapiSvmBind& args, uint64_t cpu_page_bytes, NvMemFifoUapiSvmCommand* out) {
  if (!power_of_two(cpu_page_bytes)) [[unlikely]] return E::Einval;
  NvMemFifoUapiSvmCommand command;
  command.command = static_cast<uint8_t>(args.header & 0xff);
  command.priority = static_cast<uint8_t>((args.header >> 8) & 0xff);
  command.target = static_cast<uint32_t>(args.header >> 16);
  if ((args.header >> 48) != 0 || command.command != 0 || command.target != kNvmfSvmTargetVram) [[unlikely]] return E::Einval;
  if (args.reserved0 != 0 || args.reserved1 != 0) [[unlikely]] return E::Einval;
  if (args.va_start >= args.va_end || ((args.va_start | args.va_end) & (cpu_page_bytes - 1)) != 0) [[unlikely]] return E::Einval;
  *out = command;
  return E::Ok;
}

}  // namespace hardware::nv_memfifo
