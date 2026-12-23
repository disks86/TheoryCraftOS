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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspPower.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {
namespace {

using P = NvGspPowerStatus;
using St = NvGspPowerStep;

NvGspPowerResult fail(St step, P status, uint32_t code = 0) {
  NvGspPowerResult result;
  result.status = status;
  result.step = step;
  result.code = code;
  return result;
}

NvGspPowerResult rpc_fail(St step, NvGspRpcStatus rpc, uint32_t rm_status = 0) {
  NvGspPowerResult result = fail(step, P::Rpc);
  result.rpc = rpc;
  result.rm_status = rm_status;
  return result;
}

NvGspPowerResult rm_fail(St step, const NvGspRmResult& rm) { return rpc_fail(step, rm.status, rm.rm_status); }

NvGspPowerResult boot_fail(St step, const NvGspBootResult& boot) {
  NvGspPowerResult result = fail(step, boot.status == NvGspBootStatus::DeviceDead ? P::DeviceDead : P::Boot, boot.code);
  result.boot = boot;
  return result;
}

NvGspPowerResult prepare_fail(St step, NvGspPrepareStatus prepare) {
  NvGspPowerResult result = fail(step, prepare == NvGspPrepareStatus::DeviceDead ? P::DeviceDead : P::Prepare);
  result.prepare = prepare;
  return result;
}

NvGspPowerResult fsp_fail(St step, const NvGspFspResult& fsp) {
  NvGspPowerResult result = fail(step, fsp.status == NvGspFspStatus::DeviceDead ? P::DeviceDead : P::Fsp, fsp.code);
  result.fsp = fsp;
  return result;
}

// The first failure of a best-effort sequence is the one reported.
void keep_first(NvGspPowerResult& first, const NvGspPowerResult& next) {
  if (first.ok() && !next.ok()) {
    const bool skipped = first.booter_skipped;
    first = next;
    first.booter_skipped = skipped || next.booter_skipped;
  }
}

bool hwcfg2_readable(uint32_t value) { return value != 0 && (value & reg::kHwcfg2LockedMask) != reg::kHwcfg2LockedValue; }

// 15.2 FBSR step 2: Ampere and Ada, chip IDs 0x170..0x17f and 0x190..0x19f.
bool raw_compression_chip(const NvGspChip& chip) {
  const uint32_t id = chip.chip_id;
  return (uint32_t(id - 0x170u) < 0x10u) | (uint32_t(id - 0x190u) < 0x10u);
}

NvGspRmResult toggle_scheduling(NvGspRpc& rpc, NvGspInternal internal, bool disable) {
  namespace T = r570::NV2080_CTRL_CMD_INTERNAL_FIFO_TOGGLE_ACTIVE_CHANNEL_SCHEDULING_PARAMS;
  uint8_t params[T::kBytes] = {};
  put8(ByteView(params, sizeof(params)), T::kBDisableActiveChannels, disable ? 1 : 0);
  return nv_gsp_rm_control(rpc, internal.client, internal.subdevice, static_cast<uint32_t>(r570::NV2080_CTRL_CMD_INTERNAL_FIFO_TOGGLE_ACTIVE_CHANNEL_SCHEDULING),
                           ByteView(params, sizeof(params)));
}

NvGspRmResult program_raw_compression(NvGspRpc& rpc, NvGspInternal internal, bool raw) {
  namespace R = r570::NV2080_CTRL_INTERNAL_MEMSYS_PROGRAM_RAW_COMPRESSION_MODE_PARAMS;
  uint8_t params[R::kBytes] = {};
  put8(ByteView(params, sizeof(params)), R::kBRawMode, raw ? 1 : 0);
  return nv_gsp_rm_control(rpc, internal.client, internal.subdevice, static_cast<uint32_t>(r570::NV2080_CTRL_CMD_INTERNAL_MEMSYS_PROGRAM_RAW_COMPRESSION_MODE),
                           ByteView(params, sizeof(params)));
}

bool add_checked(uint64_t a, uint64_t b, uint64_t* sum) { return !__builtin_add_overflow(a, b, sum); }

}  // namespace

const char* nv_gsp_power_status_name(NvGspPowerStatus status) {
  switch (status) {
    case P::Ok: return "ok";
    case P::Rpc: return "RPC failed";
    case P::NotSuspended: return "GSP processor not suspended";
    case P::NotHalted: return "GSP RISC-V core not halted";
    case P::Boot: return "falcon step failed";
    case P::Wpr2StillSet: return "WPR2 still set";
    case P::Wpr2Lost: return "WPR2 lost on GC6 entry";
    case P::Fsp: return "FSP resume failed";
    case P::InitDone: return "no GSP_INIT_DONE after resume";
    case P::Firewall: return "BAR firewall engaged";
    case P::Prepare: return "preparation failed";
    case P::Objects: return "preserved host memory failed";
    case P::BadArgument: return "bad argument";
    case P::OutOfMemory: return "out of memory";
    case P::TooLarge: return "buffer too large for RM";
    case P::DeviceDead: return "device reads all-ones";
  }
  return "unknown";
}

const char* nv_gsp_power_step_name(NvGspPowerStep step) {
  switch (step) {
    case St::None: return "none";
    case St::FreeObjects: return "free RM objects";
    case St::UnloadMessage: return "UNLOADING_GUEST_DRIVER";
    case St::ProcessorSuspended: return "processor suspended";
    case St::GspReset: return "GSP reset";
    case St::FwsecSb: return "FWSEC-SB";
    case St::BooterUnload: return "booter_unload";
    case St::Wpr2: return "WPR2 check";
    case St::RiscvHalt: return "RISC-V halt";
    case St::SrBuffer: return "S/R buffer";
    case St::SrMeta: return "S/R metadata";
    case St::Scheduling: return "channel scheduling";
    case St::RawCompression: return "raw compression mode";
    case St::CompbitStore: return "compression backing store";
    case St::SaveObjects: return "save host objects";
    case St::FbsrBuffer: return "FBSR buffer";
    case St::FbsrInit: return "FBSR_INIT";
    case St::FbsrRegions: return "FBSR regions";
    case St::BarFirewall: return "BAR firewall";
    case St::GfwBoot: return "GFW boot";
    case St::FlushPage: return "flush page";
    case St::RmArguments: return "RM arguments";
    case St::BooterLoad: return "booter_load";
    case St::FspResume: return "FSP resume";
    case St::StartRm: return "GSP-RM start";
    case St::InitDone: return "GSP_INIT_DONE";
    case St::RestoreObjects: return "restore host objects";
  }
  return "unknown";
}

// --- the unload message and the waits

NvGspRpcStatus nv_gsp_send_unloading_guest_driver(NvGspRpc& rpc, const NvGspUnloadMessage& message, uint64_t timeout_us) {
  namespace U = r535::rpc_unloading_guest_driver_v1F_07;   // the same in 570.144
  uint8_t payload[U::kBytes] = {};
  const ByteView p(payload, sizeof(payload));
  put8(p, U::kBInPMTransition, message.pm_transition ? 1 : 0);
  put8(p, U::kBGc6Entering, message.gc6_entering ? 1 : 0);
  put32(p, U::kNewLevel, message.new_level);
  ByteBuffer reply(rpc.allocator());
  return rpc.call(Rpc::UnloadingGuestDriver, ConstByteView(payload, sizeof(payload)), NvGspWait::Reply, &reply, timeout_us);
}

NvGspPowerResult nv_gsp_wait_processor_suspended(NvGspFalcon& gsp, driver::ITimeSource& time, uint64_t timeout_us) {
  uint32_t last = 0;
  bool dead = false;
  const bool decided = driver::IRegisterSpace::poll(time, timeout_us, kPowerPollUs, [&] {
    last = gsp.read(reg::kFalconMailbox0);
    dead = last == 0xffffffffu;
    return dead || last == kLibosProcessorSuspended;
  });
  if (dead) [[unlikely]] return fail(St::ProcessorSuspended, P::DeviceDead, last);
  if (!decided) [[unlikely]] return fail(St::ProcessorSuspended, P::NotSuspended, last);
  return NvGspPowerResult{};
}

NvGspPowerResult nv_gsp_wait_riscv_halt(NvGspFalcon& gsp, driver::ITimeSource& time, uint64_t timeout_us) {
  bool dead = false;
  const bool halted = driver::IRegisterSpace::poll(time, timeout_us, kPowerPollUs, [&] {
    const uint32_t hwcfg2 = gsp.read(reg::kFalconHwcfg2);
    dead = hwcfg2 == 0xffffffffu;
    if (dead) return true;
    // RISCV_CPUCTL is read only once HWCFG2 is (Hopper and later: 0xbadf41xx until the FMC releases the PRIV target mask).
    return hwcfg2_readable(hwcfg2) && gsp.riscv_halted();
  });
  if (dead) [[unlikely]] return fail(St::RiscvHalt, P::DeviceDead);
  if (!halted) [[unlikely]] return fail(St::RiscvHalt, P::NotHalted);
  return NvGspPowerResult{};
}

// --- the booter teardown

NvGspPowerResult nv_gsp_booter_teardown(const NvGspTeardownInputs& in, NvGspTeardownMode mode, NvGspFalcon& gsp, NvGspFalcon& sec2,
                                        driver::IRegisterSpace& bar0, allocators::IAllocator& allocator) {
  if (in.chip == nullptr || !in.chip->booter() || (mode == NvGspTeardownMode::Suspend && in.sr_meta_address == 0)) [[unlikely]] {
    return fail(St::BooterUnload, P::BadArgument);
  }
  const NvGspChip& chip = *in.chip;
  NvGspPowerResult first;
  if (mode != NvGspTeardownMode::Gc6) {
    // Reset the GSP falcon (stops the RISC-V core), then FWSEC-SB (which loads FWSEC through its own reset).
    const NvGspFalconStatus reset = gsp.reset();
    if (reset != NvGspFalconStatus::Ok) [[unlikely]] {
      NvGspBootResult boot;
      boot.status = NvGspBootStatus::FalconFailed;
      boot.falcon = reset;
      keep_first(first, boot_fail(St::GspReset, boot));
    }
    const NvGspBootResult sb = nv_gsp_fwsec_sb(chip, gsp, bar0, in.fwsec, allocator);
    if (!sb.ok()) [[unlikely]] keep_first(first, boot_fail(St::FwsecSb, sb));
  }
  // booter_unload runs even after a failed FWSEC-SB, and is skipped when WPR2 is already down (NVIDIA's driver).
  const uint32_t before = bar0.read32(reg::kWpr2AddrHi);
  if (before == 0xffffffffu) [[unlikely]] {
    keep_first(first, fail(St::Wpr2, P::DeviceDead, before));
    return first;
  }
  if (before == 0) {
    first.booter_skipped = true;
    if (mode == NvGspTeardownMode::Gc6) [[unlikely]] keep_first(first, fail(St::Wpr2, P::Wpr2Lost));
    return first;
  }
  if (in.booter_unload == nullptr) [[unlikely]] {
    keep_first(first, fail(St::BooterUnload, P::BadArgument));
    return first;
  }
  const uint64_t argument = mode == NvGspTeardownMode::Unload    ? kBooterUnloadArgument
                            : mode == NvGspTeardownMode::Suspend ? in.sr_meta_address
                                                                 : kBooterGc6Argument;
  const NvGspBootResult unload = nv_gsp_run_booter(chip, sec2, bar0, *in.booter_unload, argument, allocator);
  if (!unload.ok()) [[unlikely]] keep_first(first, boot_fail(St::BooterUnload, unload));
  const uint32_t after = bar0.read32(reg::kWpr2AddrHi);
  if (after == 0xffffffffu) [[unlikely]] {
    keep_first(first, fail(St::Wpr2, P::DeviceDead, after));
  } else if (mode == NvGspTeardownMode::Gc6) {
    if (after == 0) [[unlikely]] keep_first(first, fail(St::Wpr2, P::Wpr2Lost));
  } else if (after != 0) [[unlikely]] {
    keep_first(first, fail(St::Wpr2, P::Wpr2StillSet, after));
  }
  return first;
}

// --- 15.1

bool NvGspPowerContext::valid() const {
  if (chip == nullptr || rpc == nullptr || gsp == nullptr || bar0 == nullptr || time == nullptr || allocator == nullptr) return false;
  return !chip->booter() || sec2 != nullptr;
}

NvGspPowerResult nv_gsp_unload(const NvGspPowerContext& context, ArrayView<NvGspRmClient* const> clients) {
  if (!context.valid()) [[unlikely]] return fail(St::None, P::BadArgument);
  NvGspPowerResult first;
  // Step 1: the host's objects, in reverse order.
  for (uint64_t i = clients.size(); i > 0; --i) {
    NvGspRmClient* client = clients[i - 1];
    if (client == nullptr || !client->created()) continue;
    const NvGspRmResult freed = client->destroy();
    if (!freed.ok()) [[unlikely]] keep_first(first, rm_fail(St::FreeObjects, freed));
  }
  // Steps 2 and 3.
  NvGspUnloadMessage message;
  const NvGspRpcStatus sent = nv_gsp_send_unloading_guest_driver(*context.rpc, message);
  if (sent != NvGspRpcStatus::Ok) [[unlikely]] keep_first(first, rpc_fail(St::UnloadMessage, sent));
  keep_first(first, nv_gsp_wait_processor_suspended(*context.gsp, *context.time, kUnloadSuspendedTimeoutUs));
  // Steps 4 and 5.
  if (context.chip->booter()) {
    NvGspTeardownInputs teardown;
    teardown.chip = context.chip;
    teardown.fwsec = context.fwsec;
    teardown.booter_unload = context.booter_unload;
    const NvGspPowerResult down = nv_gsp_booter_teardown(teardown, NvGspTeardownMode::Unload, *context.gsp, *context.sec2, *context.bar0,
                                                         *context.allocator);
    first.booter_skipped = first.booter_skipped || down.booter_skipped;
    keep_first(first, down);
  } else {
    keep_first(first, nv_gsp_wait_riscv_halt(*context.gsp, *context.time));
  }
  return first;
}

// --- 8.5.3

bool nv_gsp_parse_fw_wpr_layout(NvGspVersion version, ConstByteView reply, NvGspFwWprLayout* out) {
  *out = NvGspFwWprLayout{};
  namespace S = r570::GspStaticConfigInfo;
  namespace F = r570::FW_WPR_LAYOUT_OFFSET;
  if (version != NvGspVersion::R570 || reply.size() < S::kFwWprLayoutOffset + F::kBytes) [[unlikely]] return false;
  out->non_wpr_heap_offset = get64(reply, S::kFwWprLayoutOffset + F::kNonWprHeapOffset);
  out->frts_offset = get64(reply, S::kFwWprLayoutOffset + F::kFrtsOffset);
  return true;
}

void nv_gsp_record_fw_wpr_layout(const NvGspFwWprLayout& layout, ByteView wpr_meta) {
  namespace M = r570::GspFwWprMeta;
  put64(wpr_meta, M::kNonWprHeapOffset, layout.non_wpr_heap_offset);
  put64(wpr_meta, M::kFrtsOffset, layout.frts_offset);
}

// --- 15.2 steps 1 and 2

bool nv_gsp_sr_buffer_size(NvGspVersion version, ConstByteView meta, uint64_t* bytes) {
  namespace M = r535::GspFwWprMeta;   // the fields used here sit at the same offsets in 570.144
  *bytes = 0;
  if (meta.size() < kWprMetaBytes || get64(meta, M::kMagic) != kWprMetaMagic) [[unlikely]] return false;
  uint64_t end = 0, start = 0;
  if (version == NvGspVersion::R535) {
    end = get64(meta, M::kGspFwWprEnd);
    start = get64(meta, M::kGspFwWprStart);
  } else if (!add_checked(get64(meta, M::kFrtsOffset), get64(meta, M::kFrtsSize), &end) ||
             !add_checked(get64(meta, M::kNonWprHeapOffset), get64(meta, M::kNonWprHeapSize), &start)) [[unlikely]] {
    return false;
  }
  if (end <= start) [[unlikely]] return false;
  *bytes = end - start;
  return true;
}

void nv_gsp_fill_sr_meta(NvGspVersion version, uint64_t radix3_address, uint64_t bytes, uint8_t wpr_flags, ByteView out) {
  namespace M = r535::GspFwSRMeta;
  static_assert(M::kBytes == kSrMetaBytes && r570::GspFwSRMeta::kBytes == kSrMetaBytes);
  const ByteView meta = out.first(kSrMetaBytes);
  meta.fill(0);   // 535.113.01: the hash fields; 570.144: internal[32], subrevision
  put64(meta, M::kMagic, kSrMetaMagic);
  put64(meta, M::kRevision, kSrMetaRevision);
  put64(meta, M::kSysmemAddrOfSuspendResumeData, radix3_address);
  put64(meta, M::kSizeOfSuspendResumeData, bytes);
  if (version == NvGspVersion::R570) put32(meta, r570::GspFwSRMeta::kFlags, wpr_flags);
}

// --- NvGspSuspendResume

void NvGspSuspendResume::release() {
  radix3_.release();
  sr_.release();
  meta_.release();
  fbsr_.release();
  scheduling_stopped_ = raw_mode_off_ = objects_saved_ = suspended_ = false;
}

NvGspPowerResult NvGspSuspendResume::prepare_sr(const NvGspPowerContext&, const NvGspSuspendInputs& in) {
  uint64_t bytes = 0;
  if (!nv_gsp_sr_buffer_size(in.version, in.wpr_meta, &bytes)) [[unlikely]] return fail(St::SrBuffer, P::BadArgument);
  if (bytes > NvGspRadix3::kMaxBytes) [[unlikely]] return fail(St::SrBuffer, P::TooLarge);
  if (!sr_.allocate(bytes) || !radix3_.build(sr_)) [[unlikely]] return fail(St::SrBuffer, P::OutOfMemory);
  // GspFwSRMeta in its own DMA page (NVIDIA's driver: 256-byte aligned).
  if (!meta_.allocate(allocator_, kGspPageBytes, kGspPageBytes)) [[unlikely]] return fail(St::SrMeta, P::OutOfMemory);
  const uint8_t flags = in.version == NvGspVersion::R570 ? get8(in.wpr_meta, r570::GspFwWprMeta::kFlags) : 0;
  nv_gsp_fill_sr_meta(in.version, radix3_.level0_address(), bytes, flags, meta_.view());
  meta_.clean();
  return NvGspPowerResult{};
}

NvGspPowerResult NvGspSuspendResume::describe_fbsr(NvGspRpc& rpc, uint32_t client, uint32_t device, uint64_t bytes) {
  if (bytes == 0) [[unlikely]] return fail(St::FbsrBuffer, P::BadArgument);
  if (bytes > uint64_t{kMaxListPages} * kGspPageBytes) [[unlikely]] return fail(St::FbsrBuffer, P::TooLarge);
  if (!fbsr_.allocate(bytes)) [[unlikely]] return fail(St::FbsrBuffer, P::OutOfMemory);
  List<uint64_t> pages(allocator_);
  if (!pages.reserve(fbsr_.page_count())) [[unlikely]] return fail(St::FbsrBuffer, P::OutOfMemory);
  for (uint64_t i = 0; i < fbsr_.page_count(); ++i) (void)pages.push_back(fbsr_.page_address(i));
  NvGspMemoryList list;
  list.class_id = kMemoryListSystem;
  list.flags = nv_gsp_sysmem_list_flags();
  list.format = 0;
  list.length = fbsr_.size();
  list.pages = pages.view();
  const NvGspRpcStatus sent = nv_gsp_alloc_memory(rpc, client, device, kFbsrSysmemHandle, list);
  if (sent != NvGspRpcStatus::Ok) [[unlikely]] return rpc_fail(St::FbsrBuffer, sent);
  return NvGspPowerResult{};
}

NvGspPowerResult NvGspSuspendResume::fbsr_535(const NvGspPowerContext& context, const NvGspSuspendInputs& in, INvGspPreservedMemory& preserved) {
  namespace M = r535::GspFwWprMeta;
  NvGspRpc& rpc = *context.rpc;
  // Step 1: the regions, the non-WPR heap last.
  List<NvGspVramRegion> regions(allocator_);
  if (!preserved.list_preserved_regions(regions)) [[unlikely]] return fail(St::FbsrRegions, P::Objects);
  const uint64_t heap_size = get64(in.wpr_meta, M::kNonWprHeapSize);
  if (heap_size != 0 && !regions.push_back(NvGspVramRegion{get64(in.wpr_meta, M::kNonWprHeapOffset), heap_size})) [[unlikely]] {
    return fail(St::FbsrRegions, P::OutOfMemory);
  }
  if (regions.count() > kMaxFbsrRegions) [[unlikely]] return fail(St::FbsrRegions, P::TooLarge);
  uint64_t sum = 0;
  for (const NvGspVramRegion& region : regions.view()) {
    if (region.bytes == 0 || ((region.offset | region.bytes) % kGspPageBytes) != 0 || region.bytes / kGspPageBytes > kMaxListPages) [[unlikely]] {
      return fail(St::FbsrRegions, P::BadArgument);
    }
    if (!add_checked(sum, region.bytes, &sum)) [[unlikely]] return fail(St::FbsrRegions, P::TooLarge);
  }
  // Step 2: the buffer (the host's regions, then RM's own data).
  uint64_t total = 0;
  if (!add_checked(sum, in.rm_reserved, &total) || !add_checked(total, get64(in.wpr_meta, M::kVgaWorkspaceSize), &total)) [[unlikely]] {
    return fail(St::FbsrBuffer, P::TooLarge);
  }
  // Step 3: a temporary client and device; the buffer as a system-memory list; FBSR_INIT; the list freed.
  NvGspRmClient temporary(rpc);
  const NvGspRmResult created = temporary.create(kFbsrClientIndex, StringView("fbsr"), false);
  if (!created.ok()) [[unlikely]] return rm_fail(St::FbsrBuffer, created);
  NvGspPowerResult result = describe_fbsr(rpc, temporary.client(), temporary.device(), total);
  if (result.ok()) {
    namespace I = r535::NV2080_CTRL_INTERNAL_FBSR_INIT_PARAMS;
    uint8_t init[I::kBytes] = {};
    const ByteView p(init, sizeof(init));
    put32(p, I::kFbsrType, static_cast<uint32_t>(r535::FBSR_TYPE_DMA));
    put32(p, I::kNumRegions, static_cast<uint32_t>(regions.count()));
    put32(p, I::kHClient, temporary.client());
    put32(p, I::kHSysMem, kFbsrSysmemHandle);
    put64(p, I::kGspFbAllocsSysOffset, sum);
    const NvGspRmResult sent = nv_gsp_rm_control(rpc, internal_.client, internal_.subdevice, static_cast<uint32_t>(r535::NV2080_CTRL_CMD_INTERNAL_FBSR_INIT), p);
    if (!sent.ok()) [[unlikely]] result = rm_fail(St::FbsrInit, sent);
    const NvGspRmResult freed = nv_gsp_rm_free(rpc, temporary.client(), kFbsrSysmemHandle);
    if (!freed.ok()) [[unlikely]] keep_first(result, rm_fail(St::FbsrBuffer, freed));
  }
  // Step 4: each region as a VRAM list, SEND_REGION_INFO, the list freed.
  uint64_t offset = 0;
  List<uint64_t> pages(allocator_);
  for (uint64_t i = 0; i < regions.count() && result.ok(); ++i) {
    const NvGspVramRegion region = regions[i];
    const uint32_t handle = kFbsrRegionHandleBase + static_cast<uint32_t>(i);
    if (!nv_gsp_contiguous_pages(region.offset, region.bytes, &pages)) [[unlikely]] {
      result = fail(St::FbsrRegions, P::OutOfMemory);
      break;
    }
    NvGspMemoryList list;
    list.class_id = kMemoryListFbmem;
    list.flags = nv_gsp_vidmem_list_flags();
    list.format = kVramListFormat;
    list.length = region.bytes;
    list.pages = pages.view();
    const NvGspRpcStatus described = nv_gsp_alloc_memory(rpc, temporary.client(), temporary.device(), handle, list);
    if (described != NvGspRpcStatus::Ok) [[unlikely]] {
      result = rpc_fail(St::FbsrRegions, described);
      break;
    }
    namespace R = r535::NV2080_CTRL_INTERNAL_FBSR_SEND_REGION_INFO_PARAMS;
    uint8_t info[R::kBytes] = {};
    const ByteView p(info, sizeof(info));
    put32(p, R::kFbsrType, static_cast<uint32_t>(r535::FBSR_TYPE_DMA));
    put32(p, R::kHClient, temporary.client());
    put32(p, R::kHVidMem, handle);
    put64(p, R::kVidOffset, 0);
    put64(p, R::kSysOffset, offset);
    put64(p, R::kSize, region.bytes);
    const NvGspRmResult sent =
        nv_gsp_rm_control(rpc, internal_.client, internal_.subdevice, static_cast<uint32_t>(r535::NV2080_CTRL_CMD_INTERNAL_FBSR_SEND_REGION_INFO), p);
    if (!sent.ok()) [[unlikely]] result = rm_fail(St::FbsrRegions, sent);
    const NvGspRmResult freed = nv_gsp_rm_free(rpc, temporary.client(), handle);
    if (!freed.ok()) [[unlikely]] keep_first(result, rm_fail(St::FbsrRegions, freed));
    offset += region.bytes;   // cannot wrap: the sum was checked
  }
  // Step 5.
  const NvGspRmResult destroyed = temporary.destroy();
  if (!destroyed.ok()) [[unlikely]] keep_first(result, rm_fail(St::FbsrBuffer, destroyed));
  return result;
}

NvGspPowerResult NvGspSuspendResume::fbsr_570(const NvGspPowerContext& context, const NvGspSuspendInputs& in, INvGspPreservedMemory& preserved) {
  namespace M = r570::GspFwWprMeta;
  NvGspRpc& rpc = *context.rpc;
  // Step 1.
  NvGspRmResult rm = toggle_scheduling(rpc, internal_, true);
  if (!rm.ok()) [[unlikely]] return rm_fail(St::Scheduling, rm);
  scheduling_stopped_ = true;
  // Step 2 (NVIDIA bug 3172217).
  if (in.raw_mode_comptag && raw_compression_chip(*context.chip)) {
    rm = program_raw_compression(rpc, internal_, false);
    if (!rm.ok()) [[unlikely]] return rm_fail(St::RawCompression, rm);
    raw_mode_off_ = true;
  }
  // Step 3: the compression backing store, on RM's internal device.
  namespace C = r570::NV0080_CTRL_FB_GET_COMPBIT_STORE_INFO_PARAMS;
  uint8_t compbit[C::kBytes] = {};
  rm = nv_gsp_rm_control(rpc, internal_.client, internal_device_, static_cast<uint32_t>(r570::NV0080_CTRL_CMD_FB_GET_COMPBIT_STORE_INFO),
                         ByteView(compbit, sizeof(compbit)));
  if (!rm.ok()) [[unlikely]] return rm_fail(St::CompbitStore, rm);
  const uint64_t compbit_bytes = get64(ConstByteView(compbit, sizeof(compbit)), C::kSize);
  // Step 4.
  if (!preserved.save_objects()) [[unlikely]] return fail(St::SaveObjects, P::Objects);
  objects_saved_ = true;
  // Step 5: the buffer under RM's internal client and device; FBSR_INIT with the S/R metadata; the list freed.
  uint64_t total = 0;
  if (!add_checked(get64(in.wpr_meta, M::kNonWprHeapSize), in.rm_reserved, &total) || !add_checked(total, get64(in.wpr_meta, M::kVgaWorkspaceSize), &total) ||
      !add_checked(total, compbit_bytes, &total)) [[unlikely]] {
    return fail(St::FbsrBuffer, P::TooLarge);
  }
  NvGspPowerResult result = describe_fbsr(rpc, internal_.client, internal_device_, total);
  if (!result.ok()) [[unlikely]] return result;
  namespace I = r570::NV2080_CTRL_INTERNAL_FBSR_INIT_PARAMS;
  uint8_t init[I::kBytes] = {};
  const ByteView p(init, sizeof(init));
  put32(p, I::kHClient, internal_.client);
  put32(p, I::kHSysMem, kFbsrSysmemHandle);
  put8(p, I::kBEnteringGcoffState, 1);
  put64(p, I::kSysmemAddrOfSuspendResumeData, meta_.bus());
  rm = nv_gsp_rm_control(rpc, internal_.client, internal_.subdevice, static_cast<uint32_t>(r570::NV2080_CTRL_CMD_INTERNAL_FBSR_INIT), p);
  if (!rm.ok()) [[unlikely]] result = rm_fail(St::FbsrInit, rm);
  const NvGspRmResult freed = nv_gsp_rm_free(rpc, internal_.client, kFbsrSysmemHandle);
  if (!freed.ok()) [[unlikely]] keep_first(result, rm_fail(St::FbsrBuffer, freed));
  return result;
}

void NvGspSuspendResume::undo_570(const NvGspPowerContext& context, INvGspPreservedMemory& preserved) {
  // Best effort, in the resume's order (15.3 step 4): nothing more can be done about a failure here than reporting the original one.
  if (objects_saved_) (void)preserved.restore_objects();
  if (raw_mode_off_) (void)program_raw_compression(*context.rpc, internal_, true);
  if (scheduling_stopped_) (void)toggle_scheduling(*context.rpc, internal_, false);
  objects_saved_ = raw_mode_off_ = scheduling_stopped_ = false;
}

NvGspPowerResult NvGspSuspendResume::suspend(const NvGspPowerContext& context, const NvGspSuspendInputs& in, INvGspPreservedMemory& preserved) {
  if (!context.valid() || in.static_info == nullptr || suspended_ || meta_.valid() || context.rpc->version() != in.version) [[unlikely]] {
    return fail(St::None, P::BadArgument);
  }
  version_ = in.version;
  internal_.client = in.static_info->internal_client;
  internal_.subdevice = in.static_info->internal_subdevice;
  internal_device_ = in.static_info->internal_device;
  // Steps 1 to 3; a failure here leaves the GPU running.
  NvGspPowerResult result = prepare_sr(context, in);
  if (result.ok()) result = version_ == NvGspVersion::R535 ? fbsr_535(context, in, preserved) : fbsr_570(context, in, preserved);
  if (!result.ok()) [[unlikely]] {
    undo_570(context, preserved);
    release();
    return result;
  }
  // Step 4.
  if (in.delay_us != 0) context.time->delay_us(in.delay_us);
  // Step 5. From here on GSP-RM is going down: a failure leaves the memory for a resume or a GPU reset.
  suspended_ = true;
  NvGspUnloadMessage message;
  message.pm_transition = true;
  message.new_level = kPowerLevelSuspend;
  const NvGspRpcStatus sent = nv_gsp_send_unloading_guest_driver(*context.rpc, message);
  if (sent != NvGspRpcStatus::Ok) [[unlikely]] return rpc_fail(St::UnloadMessage, sent);
  result = nv_gsp_wait_processor_suspended(*context.gsp, *context.time, kSuspendSuspendedTimeoutUs);
  if (!result.ok()) [[unlikely]] return result;
  // Step 6.
  if (!context.chip->booter()) return nv_gsp_wait_riscv_halt(*context.gsp, *context.time);
  NvGspTeardownInputs teardown;
  teardown.chip = context.chip;
  teardown.fwsec = context.fwsec;
  teardown.booter_unload = context.booter_unload;
  teardown.sr_meta_address = meta_.bus();
  return nv_gsp_booter_teardown(teardown, NvGspTeardownMode::Suspend, *context.gsp, *context.sec2, *context.bar0, *context.allocator);
}

NvGspPowerResult NvGspSuspendResume::resume(const NvGspPowerContext& context, const NvGspResumeInputs& in, INvGspPreservedMemory& preserved) {
  if (!suspended_ || !context.valid() || in.libos == nullptr || !in.libos->allocated() || in.router == nullptr || in.flush_page == nullptr ||
      !in.flush_page->valid() || context.rpc->version() != version_) [[unlikely]] {
    return fail(St::None, P::BadArgument);
  }
  const NvGspChip& chip = *context.chip;
  driver::IRegisterSpace& bar0 = *context.bar0;
  driver::ITimeSource& time = *context.time;
  // Step 2's GB20x part comes first: no BAR0 access before the firewall is lifted.
  if (chip.family == NvGspFamily::Gb20x) {
    if (in.pci_config == nullptr) [[unlikely]] return fail(St::BarFirewall, P::BadArgument);
    const NvGspPowerResult lifted = nv_gsp_wait_bar_firewall(*in.pci_config, time);
    if (!lifted.ok()) [[unlikely]] return lifted;
  }
  // Step 1: GFW boot, the flush page, the RM arguments for resume over the kept queues.
  NvGspPrepareStatus prepared = nv_gsp_wait_gfw_boot(chip, bar0, time);
  if (prepared != NvGspPrepareStatus::Ok) [[unlikely]] return prepare_fail(St::GfwBoot, prepared);
  prepared = in.flush_page->program(chip, bar0);
  if (prepared != NvGspPrepareStatus::Ok) [[unlikely]] return prepare_fail(St::FlushPage, prepared);
  if (in.queues.shared_address == 0 || in.queues.page_count == 0) [[unlikely]] return fail(St::RmArguments, P::BadArgument);
  in.libos->write_rm_arguments(version_, in.queues, true);
  in.router->set_sequencer_context(in.sequencer);
  in.router->clear_init_done();
  // Step 2.
  if (chip.booter()) {
    if (context.booter_load == nullptr) [[unlikely]] return fail(St::BooterLoad, P::BadArgument);
    // As at the cold boot (7.2 step 4): the GSP into RISC-V with the kept libos page, then booter_load with the S/R metadata (no FWSEC-FRTS,
    // no scrubber: the booter restores FRTS).
    NvGspBootResult boot = nv_gsp_prepare_riscv(*context.gsp, in.libos->arguments_address());
    if (!boot.ok()) [[unlikely]] return boot_fail(St::GspReset, boot);
    boot = nv_gsp_run_booter(chip, *context.sec2, bar0, *context.booter_load, meta_.bus(), *context.allocator);
    if (!boot.ok()) [[unlikely]] return boot_fail(St::BooterLoad, boot);
  } else {
    if (in.fsp_boot == nullptr || in.fmc == nullptr) [[unlikely]] return fail(St::FspResume, P::BadArgument);
    NvGspFsp fsp(bar0, time, chip);
    NvGspFspResult fsp_result = fsp.wait_secure_boot();
    if (!fsp_result.ok()) [[unlikely]] return fsp_fail(St::FspResume, fsp_result);
    fsp_result = in.fsp_boot->resume(chip, *in.fmc, meta_.bus(), kGspDmaTargetCoherentSystem, *context.gsp, bar0, time);
    if (!fsp_result.ok()) [[unlikely]] return fsp_fail(St::FspResume, fsp_result);
  }
  // Step 3.
  const NvGspBootResult started = nv_gsp_start_rm(*context.gsp, time, in.app_version);
  if (!started.ok()) [[unlikely]] return boot_fail(St::StartRm, started);
  const NvGspPostInitResult init = nv_gsp_wait_init_done(*context.rpc, *in.router, time, in.init_timeout_us);
  if (!init.ok()) [[unlikely]] {
    NvGspPowerResult result = fail(St::InitDone, P::InitDone);
    result.init = init;
    return result;
  }
  // Step 4 (570.144).
  if (objects_saved_) {
    if (!preserved.restore_objects()) [[unlikely]] return fail(St::RestoreObjects, P::Objects);
    objects_saved_ = false;
  }
  if (raw_mode_off_) {
    const NvGspRmResult rm = program_raw_compression(*context.rpc, internal_, true);
    if (!rm.ok()) [[unlikely]] return rm_fail(St::RawCompression, rm);
    raw_mode_off_ = false;
  }
  if (scheduling_stopped_) {
    const NvGspRmResult rm = toggle_scheduling(*context.rpc, internal_, false);
    if (!rm.ok()) [[unlikely]] return rm_fail(St::Scheduling, rm);
    scheduling_stopped_ = false;
  }
  // Step 5.
  release();
  return NvGspPowerResult{};
}

// --- 15.3 step 2, GB20x

NvGspPowerResult nv_gsp_wait_bar_firewall(driver::IRegisterSpace& pci_config, driver::ITimeSource& time, uint64_t timeout_us) {
  const bool answered = driver::IRegisterSpace::poll(time, timeout_us, kBarFirewallPollUs, [&] { return pci_config.read16(0) != 0xffff; });
  if (!answered) [[unlikely]] return fail(St::BarFirewall, P::Firewall, 0xffffffffu);
  uint32_t last = 0;
  const bool lifted = driver::IRegisterSpace::poll(time, timeout_us, kBarFirewallPollUs, [&] {
    last = pci_config.read32(kPcfgVsecDebugSec2);
    return last != 0xffffffffu && (last & kBarFirewallEngage) == 0;
  });
  if (!lifted) [[unlikely]] return fail(St::BarFirewall, P::Firewall, last);
  return NvGspPowerResult{};
}

// --- GCx readiness

NvGspRmResult nv_gsp_gcx_entry_prerequisite(NvGspRpc& rpc, NvGspInternal internal, NvGspGcxReadiness* out) {
  *out = NvGspGcxReadiness{};
  if (rpc.version() != NvGspVersion::R570) [[unlikely]] {
    NvGspRmResult result;
    result.status = NvGspRpcStatus::NotInVersion;
    return result;
  }
  namespace G = r570::NV2080_CTRL_INTERNAL_GCX_ENTRY_PREREQUISITE_PARAMS;
  uint8_t params[G::kBytes] = {};
  const NvGspRmResult result = nv_gsp_rm_control(rpc, internal.client, internal.subdevice, static_cast<uint32_t>(r570::NV2080_CTRL_CMD_INTERNAL_GCX_ENTRY_PREREQUISITE),
                                                 ByteView(params, sizeof(params)));
  if (!result.ok()) [[unlikely]] return result;
  const ConstByteView reply(params, sizeof(params));
  out->gc6 = get8(reply, G::kBIsGC6Satisfied) != 0;
  out->gcoff = get8(reply, G::kBIsGCOFFSatisfied) != 0;
  return result;
}

}  // namespace hardware::nv_gsp
