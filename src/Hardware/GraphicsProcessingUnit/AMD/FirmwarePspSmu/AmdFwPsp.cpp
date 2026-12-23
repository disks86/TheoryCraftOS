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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"

#include "Utility/ByteStream.hpp"

namespace hardware::amd_fw {

const char* psp_status_name(PspStatus status) {
  switch (status) {
    case PspStatus::Ok: return "ok";
    case PspStatus::Timeout: return "timeout";
    case PspStatus::NoMemory: return "out of memory";
    case PspStatus::BadImage: return "bad image size";
    case PspStatus::NotSupported: return "not supported";
    case PspStatus::NoRing: return "no ring";
    case PspStatus::RingRejected: return "ring rejected";
    case PspStatus::CommandFailed: return "command failed";
    case PspStatus::BadArgument: return "bad argument";
  }
  return "?";
}

bool resolve_psp_registers(IAmdFwDevice& device, IpVersion mp0, bool sriov, PspRegisters* out) {
  PspRegisterMap map;
  if (!psp_registers(mp0, sriov, &map)) [[unlikely]] return false;
  PspRegisters r;
  for (uint32_t i = 0; i < kPspRegCount; ++i) {
    if (!map.present[i]) continue;
    RegisterName name = map.names[i];
    name.ip = Ip::Mp0;
    if (!register_offset(device, name, &r.at[i])) [[unlikely]] return false;
    r.present[i] = true;
  }
  *out = r;
  return true;
}

namespace {

constexpr uint32_t kReady = 0x80000000u;
constexpr uint32_t kRingStatusMask = 0x8000FFFFu;
constexpr uint64_t kPrivateBytes = 1u << 20;
constexpr uint64_t kPage = 0x1000;

// The bootloader command of each stage (8.10), in BootStage order.
constexpr uint32_t kStageCommand[static_cast<uint32_t>(BootStage::Count)] = {
    static_cast<uint32_t>(PspBootloaderCommand::LoadKeyDatabase),   // Kdb
    static_cast<uint32_t>(PspBootloaderCommand::LoadTosSplTable),   // Spl
    static_cast<uint32_t>(PspBootloaderCommand::LoadSysdrv),        // SysDrv
    static_cast<uint32_t>(PspBootloaderCommand::LoadSocdrv),        // SocDrv
    static_cast<uint32_t>(PspBootloaderCommand::LoadIntfdrv),       // IntfDrv
    static_cast<uint32_t>(PspBootloaderCommand::LoadDbgdrv),        // DbgDrv
    static_cast<uint32_t>(PspBootloaderCommand::LoadRasdrv),        // RasDrv
    static_cast<uint32_t>(PspBootloaderCommand::LoadIpkeymgrdrv),   // IpKeyMgr
    static_cast<uint32_t>(PspBootloaderCommand::LoadSpdmdrv),       // SpdmDrv
    static_cast<uint32_t>(PspBootloaderCommand::LoadSosdrv),        // Sos
};

// The container image of each stage, in BootStage order.
constexpr PspImage kStageImage[static_cast<uint32_t>(BootStage::Count)] = {
    PspImage::Kdb, PspImage::Spl, PspImage::SysDrv, PspImage::SocDrv, PspImage::IntfDrv,
    PspImage::DbgDrv, PspImage::RasDrv, PspImage::IpKeyMgrDrv, PspImage::SpdmDrv, PspImage::Sos,
};

// The PSP writes the fence dword by DMA while the CPU polls it: an atomic load keeps the compiler from caching it. The fence buffer is page aligned
// (so the dword at offset 0 is 4-byte aligned) and owned by AmdFwPsp for as long as it is polled.
uint32_t load_device_dword(ConstByteView view) {
  const uint32_t* dword = reinterpret_cast<const uint32_t*>(view.data());
  return __atomic_load_n(dword, __ATOMIC_ACQUIRE);
}

uint32_t le32_at(ConstByteView view, uint64_t offset) {
  ByteReader reader(view);
  if (!reader.seek(offset)) [[unlikely]] return 0;
  return reader.le32();
}

}  // namespace

AmdFwPsp::~AmdFwPsp() { release_buffers(); }

void AmdFwPsp::release_buffers() {
  device_.release(private_);
  device_.release(ring_);
  device_.release(fence_);
  device_.release(command_);
}

PspStatus AmdFwPsp::init(IpVersion mp0, bool sriov, bool vram_private) {
  if (!psp_traits(mp0, &traits_) || !resolve_psp_registers(device_, mp0, sriov, &regs_)) [[unlikely]] return PspStatus::NotSupported;
  mp0_ = mp0;
  sriov_ = sriov;
  release_buffers();
  if (!device_.allocate(kPrivateBytes, kPrivateBytes, vram_private ? Placement::Vram : Placement::Gtt, &private_) ||
      !device_.allocate(kPspRingBytes, kPage, Placement::VramOrGtt, &ring_) ||
      !device_.allocate(kPage, kPage, Placement::VramOrGtt, &fence_) ||
      !device_.allocate(kPage, kPage, Placement::VramOrGtt, &command_)) [[unlikely]] {
    release_buffers();
    return PspStatus::NoMemory;
  }
  ring_created_ = false;
  wptr_ = 0;
  fence_value_ = 0;
  initialized_ = true;
  return PspStatus::Ok;
}

bool AmdFwPsp::wait(PspReg reg, uint32_t mask, uint32_t expected, uint64_t polls) {
  driver::IRegisterSpace& r = device_.registers();
  return r.poll32(regs_[reg], mask, expected, time_, polls, 1);
}

bool AmdFwPsp::wait_bootloader_ready() {
  for (uint32_t attempt = 0; attempt < traits_.ready_retries; ++attempt) {
    if (wait(PspReg::C2p35, traits_.ready_mask, kReady)) return true;
  }
  return false;
}

bool AmdFwPsp::sos_alive() {
  // MP0 15.0.3 signals a running sOS with 0xAAAA in PCRU0 C2PMSG_35 (6.2); every other variant with a non-zero C2PMSG_81.
  if (traits_.variant == PspVariant::V15_0_3) {
    if (!regs_.has(PspReg::C2p35)) [[unlikely]] return false;
    return device_.registers().read32(regs_[PspReg::C2p35]) == kSos15_0_3Alive;
  }
  if (!regs_.has(PspReg::C2p81)) [[unlikely]] return false;
  return device_.registers().read32(regs_[PspReg::C2p81]) != 0;
}

PspStatus AmdFwPsp::wait_tos_unload() {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  if (traits_.variant != PspVariant::V11 || !regs_.has(PspReg::C2p81)) [[unlikely]] return PspStatus::NotSupported;
  driver::IRegisterSpace& r = device_.registers();
  for (uint32_t attempt = 0; attempt < kTosUnloadTries; ++attempt) {
    const uint32_t first = r.read32(regs_[PspReg::C2p81]);
    time_.delay_us(kTosUnloadIntervalUs);
    if (r.read32(regs_[PspReg::C2p81]) == first) return PspStatus::Ok;
  }
  return PspStatus::Timeout;
}

PspStatus AmdFwPsp::copy_to_private(ConstByteView image) {
  if (!bootloader_image_fits(image)) [[unlikely]] return PspStatus::BadImage;
  private_.cpu.fill(0);
  if (!private_.cpu.first(image.size()).copy_from(image)) [[unlikely]] return PspStatus::BadImage;
  device_.hdp_flush();
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::load_stage(BootStage stage, ConstByteView image) {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  const uint32_t index = static_cast<uint32_t>(stage);
  if (index >= static_cast<uint32_t>(BootStage::Count) || !(traits_.stages & stage_bit(stage))) [[unlikely]] return PspStatus::NotSupported;
  // The sign of life after the sOS stage is C2PMSG_81 (15.0.3 uses PCRU0 C2PMSG_35, which this layout does not name).
  if (!regs_.has(PspReg::C2p35) || !regs_.has(PspReg::C2p36) || (stage == BootStage::Sos && !regs_.has(PspReg::C2p81))) [[unlikely]]
    return PspStatus::NotSupported;
  driver::IRegisterSpace& r = device_.registers();
  if (traits_.wait_c2pmsg33_first) {
    bool ready = false;
    for (uint32_t attempt = 0; attempt < 3000 && !ready; ++attempt) ready = wait(PspReg::C2p33, 0xFFFFFFFFu, kReady);
    if (!ready) [[unlikely]] return PspStatus::Timeout;
  }
  if (!wait_bootloader_ready()) [[unlikely]] return PspStatus::Timeout;
  const PspStatus copied = copy_to_private(image);
  if (copied != PspStatus::Ok) [[unlikely]] return copied;
  const uint32_t sos_before = stage == BootStage::Sos ? r.read32(regs_[PspReg::C2p81]) : 0;
  r.write32(regs_[PspReg::C2p36], static_cast<uint32_t>(private_.gpu_address >> 20));
  r.write32(regs_[PspReg::C2p35], kStageCommand[index]);
  if (traits_.variant == PspVariant::V3_1 && stage == BootStage::SysDrv) time_.delay_us(kPspSettleUs);
  if (!wait_bootloader_ready()) [[unlikely]] return PspStatus::Timeout;
  if (stage == BootStage::Sos) {
    time_.delay_us(kPspSettleUs);
    const bool started = driver::IRegisterSpace::poll(time_, kPspBasicWaitPolls, 1, [&] { return r.read32(regs_[PspReg::C2p81]) != sos_before; });
    if (!started) [[unlikely]] return PspStatus::Timeout;
    if (traits_.sos_version_register && regs_.has(PspReg::C2p58)) sos_version_ = r.read32(regs_[PspReg::C2p58]);
  }
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::run_bootloader(const PspContainer& container) {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  spl_fell_back_ = false;
  if (traits_.stages == 0) return PspStatus::Ok;   // no stages on this variant
  if (sos_alive()) {
    // A warm reload: the stages are skipped, and the running sOS reports its version where the variant has the register (6.2).
    if (traits_.sos_version_register && regs_.has(PspReg::C2p58)) sos_version_ = device_.registers().read32(regs_[PspReg::C2p58]);
    return PspStatus::Ok;
  }
  for (uint32_t i = 0; i < static_cast<uint32_t>(BootStage::Count); ++i) {
    const BootStage stage = static_cast<BootStage>(i);
    if (!(traits_.stages & stage_bit(stage))) continue;
    const FirmwareImage& image = container.image(kStageImage[i]);
    if (!image.present()) continue;
    // The SPL stage sends the SPL image (the v14 behaviour the document recommends for every variant, 7.2 step 3). On v13 / v13.0.4, whose
    // mainline driver sends the KDB image with the SPL command, a refused SPL image (the bootloader does not report ready again) is retried
    // once with the KDB image, the behaviour the published firmware is known to accept.
    PspStatus status = load_stage(stage, image.bytes);
    if (status == PspStatus::Timeout && stage == BootStage::Spl && traits_.spl_sends_kdb && container.image(PspImage::Kdb).present()) {
      status = load_stage(stage, container.image(PspImage::Kdb).bytes);
      spl_fell_back_ = status == PspStatus::Ok;
    }
    if (status != PspStatus::Ok) [[unlikely]] return status;
  }
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::wait_ring_status(PspReg reg) {
  uint32_t last = 0;
  if (!device_.registers().poll32(regs_[reg], kReady, kReady, time_, kPspBasicWaitPolls, 1, &last)) [[unlikely]] return PspStatus::Timeout;
  if (last & 0xFFFFu) [[unlikely]] return PspStatus::RingRejected;
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::ih_reroute() {
  if (traits_.variant != PspVariant::V3_1 || sriov_) [[unlikely]] return PspStatus::NotSupported;
  driver::IRegisterSpace& r = device_.registers();
  const uint32_t pairs[2][2] = {{kIhRerouteVmcId, kIhRerouteVmcValue}, {kIhRerouteUmcId, kIhRerouteUmcValue}};
  for (const auto& pair : pairs) {
    r.write32(regs_[PspReg::C2p69], pair[0]);
    r.write32(regs_[PspReg::C2p70], pair[1]);
    r.write32(regs_[PspReg::C2p64], static_cast<uint32_t>(PspControl::GbrIhSet));
    time_.delay_us(kPspSettleUs);
    if (!wait(PspReg::C2p64, kRingStatusMask, kReady)) [[unlikely]] return PspStatus::Timeout;
  }
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::ring_create() {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  driver::IRegisterSpace& r = device_.registers();
  ring_.cpu.fill(0);
  fence_.cpu.fill(0);
  wptr_ = 0;
  if (sriov_) {
    if (!regs_.has(PspReg::C2p101) || !regs_.has(PspReg::C2p102) || !regs_.has(PspReg::C2p103)) [[unlikely]] return PspStatus::NotSupported;
    const PspStatus stopped = ring_stop();
    if (stopped != PspStatus::Ok) [[unlikely]] return stopped;
    r.write32(regs_[PspReg::C2p102], static_cast<uint32_t>(ring_.gpu_address));
    r.write32(regs_[PspReg::C2p103], static_cast<uint32_t>(ring_.gpu_address >> 32));
    const uint32_t command = traits_.variant == PspVariant::V3_1 ? kPspKmRingType << 16 : static_cast<uint32_t>(PspControl::InitGpcomRing);
    r.write32(regs_[PspReg::C2p101], command);
    if (!wait(PspReg::C2p101, kReady, kReady)) [[unlikely]] return PspStatus::Timeout;
    ring_created_ = true;
    return PspStatus::Ok;
  }
  if (!regs_.has(PspReg::C2p64) || !regs_.has(PspReg::C2p67) || !regs_.has(PspReg::C2p69) || !regs_.has(PspReg::C2p70) ||
      !regs_.has(PspReg::C2p71)) [[unlikely]]
    return PspStatus::NotSupported;
  if (traits_.variant == PspVariant::V3_1) {
    const PspStatus rerouted = ih_reroute();
    if (rerouted != PspStatus::Ok) [[unlikely]] return rerouted;
  }
  if (!wait(PspReg::C2p64, kRingStatusMask, kReady)) [[unlikely]] return PspStatus::Timeout;
  r.write32(regs_[PspReg::C2p69], static_cast<uint32_t>(ring_.gpu_address));
  r.write32(regs_[PspReg::C2p70], static_cast<uint32_t>(ring_.gpu_address >> 32));
  r.write32(regs_[PspReg::C2p71], kPspRingBytes);
  r.write32(regs_[PspReg::C2p64], kPspKmRingType << 16);
  time_.delay_us(kPspSettleUs);
  const PspStatus status = wait_ring_status(PspReg::C2p64);
  if (status != PspStatus::Ok) [[unlikely]] return status;
  ring_created_ = true;
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::ring_stop() {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  driver::IRegisterSpace& r = device_.registers();
  const PspReg reg = sriov_ ? PspReg::C2p101 : PspReg::C2p64;
  if (!regs_.has(reg)) [[unlikely]] return PspStatus::NotSupported;
  r.write32(regs_[reg], static_cast<uint32_t>(sriov_ ? PspControl::DestroyGpcomRing : PspControl::DestroyRings));
  time_.delay_us(kPspSettleUs);
  if (!wait(reg, kReady, kReady)) [[unlikely]] return PspStatus::Timeout;
  ring_created_ = false;
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::ring_destroy() {
  kernel::ScopedMutex guard(mutex_);
  return ring_stop();
}

PspStatus AmdFwPsp::program_register(uint32_t id, uint32_t value) {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  if (!sriov_ || !regs_.has(PspReg::C2p101)) [[unlikely]] return PspStatus::NotSupported;
  driver::IRegisterSpace& r = device_.registers();
  r.write32(regs_[PspReg::C2p101], static_cast<uint32_t>(PspControl::GbrIhSet));
  r.write32(regs_[PspReg::C2p102], id);
  r.write32(regs_[PspReg::C2p103], value);
  if (!wait(PspReg::C2p101, kReady, kReady)) [[unlikely]] return PspStatus::Timeout;
  return PspStatus::Ok;
}

void AmdFwPsp::write_wptr(uint32_t wptr) {
  driver::IRegisterSpace& r = device_.registers();
  if (sriov_) {
    r.write32(regs_[PspReg::C2p102], wptr);
    r.write32(regs_[PspReg::C2p101], static_cast<uint32_t>(PspControl::ConsumeCmd));
  } else {
    r.write32(regs_[PspReg::C2p67], wptr);
  }
}

uint32_t AmdFwPsp::read_fence() const { return load_device_dword(fence_.cpu); }

PspStatus AmdFwPsp::submit(PspCommand command, ConstByteView body, PspResponse* response) {
  if (body.size() > kPspResponseOffset - kPspCommandBodyOffset) [[unlikely]] return PspStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  if (!ring_created_) [[unlikely]] return PspStatus::NoRing;
  // 1. The command buffer.
  command_.cpu.fill(0);
  ByteWriter cmd(command_.cpu);
  cmd.le32(kPspCommandBytes);
  cmd.le32(1);
  cmd.le32(static_cast<uint32_t>(command));
  cmd.zeros(16);
  cmd.bytes(body);
  if (!cmd.ok()) [[unlikely]] return PspStatus::BadArgument;
  const uint32_t fence = ++fence_value_;
  // 2. The frame.
  const uint32_t ring_dwords = kPspRingBytes / 4;
  const uint32_t slot = (wptr_ % ring_dwords) / (kPspFrameBytes / 4);
  ByteView frame = ring_.cpu.subview(uint64_t{slot} * kPspFrameBytes, kPspFrameBytes);
  frame.fill(0);
  ByteWriter f(frame);
  f.le32(static_cast<uint32_t>(command_.gpu_address));
  f.le32(static_cast<uint32_t>(command_.gpu_address >> 32));
  f.le32(kPspCommandBytes);
  f.le32(static_cast<uint32_t>(fence_.gpu_address));
  f.le32(static_cast<uint32_t>(fence_.gpu_address >> 32));
  f.le32(fence);
  device_.hdp_flush();
  // 3. The write pointer.
  wptr_ = (wptr_ + kPspFrameBytes / 4) % ring_dwords;
  write_wptr(wptr_);
  // 4. The fence.
  bool done = false;
  for (uint32_t poll = 0; poll < kPspFencePolls; ++poll) {
    device_.hdp_invalidate();
    if (read_fence() == fence) {
      done = true;
      break;
    }
    time_.delay_us(kPspFenceIntervalUs);
  }
  if (!done) [[unlikely]] {
    device_.hdp_invalidate();
    if (read_fence() != fence) return PspStatus::Timeout;
  }
  // 5. The response.
  const ConstByteView reply = command_.cpu.subview(kPspResponseOffset, 96);
  PspResponse r;
  r.status = le32_at(reply, 0);
  r.session_id = le32_at(reply, 4);
  r.firmware_address = uint64_t{le32_at(reply, 8)} | (uint64_t{le32_at(reply, 12)} << 32);
  r.tmr_size = le32_at(reply, 16);
  for (uint32_t i = 0; i < 8; ++i) r.specific[i] = le32_at(reply, 64 + 4 * i);
  if (response) *response = r;
  if (r.status != 0) [[unlikely]] return PspStatus::CommandFailed;
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::load_toc(ConstByteView toc, uint32_t* tmr_size, PspResponse* out) {
  {
    kernel::ScopedMutex guard(mutex_);   // the private buffer is shared with TA loads
    const PspStatus copied = copy_to_private(toc);
    if (copied != PspStatus::Ok) [[unlikely]] return copied;
  }
  uint8_t body[12];
  ByteWriter w(ByteView(body, sizeof(body)));
  w.le32(static_cast<uint32_t>(private_.gpu_address));
  w.le32(static_cast<uint32_t>(private_.gpu_address >> 32));
  w.le32(static_cast<uint32_t>(toc.size()));
  PspResponse response;
  const PspStatus status = submit(PspCommand::LoadToc, ConstByteView(body, sizeof(body)), &response);
  if (out) *out = response;
  if (status != PspStatus::Ok) [[unlikely]] return status;
  if (tmr_size) *tmr_size = response.tmr_size;
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::setup_tmr(const GpuBuffer& tmr, uint64_t size, bool boot_time, PspResponse* response) {
  // With a boot-time TMR there is no buffer: address, size and physical address are 0.
  const uint64_t address = boot_time ? 0 : tmr.gpu_address;
  const uint64_t physical = boot_time ? 0 : tmr.vram_physical;
  const uint32_t bytes = boot_time ? 0 : static_cast<uint32_t>(size);
  if (!boot_time && (size == 0 || size > 0xFFFFFFFFu || !tmr.valid())) [[unlikely]] return PspStatus::BadArgument;
  uint8_t body[24];
  ByteWriter w(ByteView(body, sizeof(body)));
  w.le32(static_cast<uint32_t>(address));
  w.le32(static_cast<uint32_t>(address >> 32));
  w.le32(bytes);
  w.le32((sriov_ ? kTmrFlagSriov : 0u) | kTmrFlagVirtPhyAddr);
  w.le32(static_cast<uint32_t>(physical));
  w.le32(static_cast<uint32_t>(physical >> 32));
  return submit(sriov_ ? PspCommand::SetupVmr : PspCommand::SetupTmr, ConstByteView(body, sizeof(body)), response);
}

PspStatus AmdFwPsp::destroy_tmr(PspResponse* response) {
  return submit(sriov_ ? PspCommand::DestroyVmr : PspCommand::DestroyTmr, ConstByteView(), response);
}

PspStatus AmdFwPsp::load_ip_fw(uint64_t gpu_address, uint32_t size, uint32_t fw_type, PspResponse* response) {
  if (size == 0 || fw_type == kNoFwType) [[unlikely]] return PspStatus::BadArgument;
  uint8_t body[16];
  ByteWriter w(ByteView(body, sizeof(body)));
  w.le32(static_cast<uint32_t>(gpu_address));
  w.le32(static_cast<uint32_t>(gpu_address >> 32));
  w.le32(size);
  w.le32(fw_type);
  return submit(PspCommand::LoadIpFw, ConstByteView(body, sizeof(body)), response);
}

PspStatus AmdFwPsp::autoload_rlc(PspResponse* response) { return submit(PspCommand::AutoloadRlc, ConstByteView(), response); }

PspStatus AmdFwPsp::load_reg_list(ConstByteView image, PspResponse* response) {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  {
    kernel::ScopedMutex guard(mutex_);   // the private buffer is shared with LOAD_TOC and the TA loads
    const PspStatus copied = copy_to_private(image);
    if (copied != PspStatus::Ok) [[unlikely]] return copied;
  }
  return load_ip_fw(private_.gpu_address, static_cast<uint32_t>(image.size()), static_cast<uint32_t>(PspFwType::RegList), response);
}

PspStatus AmdFwPsp::fw_reservation(PspCommand command, uint64_t* address, uint32_t* size) {
  if (command != PspCommand::FbFwReservAddr && command != PspCommand::FbFwReservExtAddr) [[unlikely]] return PspStatus::BadArgument;
  PspResponse response;
  const PspStatus status = submit(command, ConstByteView(), &response);
  if (status == PspStatus::CommandFailed && response.status == kPspErrUnknownCommand) {
    *address = 0;   // a PSP without the query: nothing reserved
    *size = 0;
    return PspStatus::Ok;
  }
  if (status != PspStatus::Ok) [[unlikely]] return status;
  *address = (uint64_t{response.specific[0]} << 32) | response.specific[1];
  *size = response.specific[2];
  return PspStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ TAs (8.9)

PspStatus AmdFwPsp::load_ta(ConstByteView image, const GpuBuffer& shared, bool asd, uint32_t* session, PspResponse* out) {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  // The ASD has no shared buffer; every other TA has its 16 KiB one.
  if (!asd && (!shared.valid() || shared.cpu.size() < kTaSharedBytes)) [[unlikely]] return PspStatus::BadArgument;
  uint8_t body[24];
  {
    kernel::ScopedMutex guard(mutex_);   // the private buffer is shared with LOAD_TOC
    const PspStatus copied = copy_to_private(image);
    if (copied != PspStatus::Ok) [[unlikely]] return copied;
  }
  ByteWriter w(ByteView(body, sizeof(body)));
  w.le32(static_cast<uint32_t>(private_.gpu_address));
  w.le32(static_cast<uint32_t>(private_.gpu_address >> 32));
  w.le32(static_cast<uint32_t>(image.size()));
  w.le32(asd ? 0u : static_cast<uint32_t>(shared.gpu_address));
  w.le32(asd ? 0u : static_cast<uint32_t>(shared.gpu_address >> 32));
  w.le32(asd ? 0u : kTaSharedBytes);
  PspResponse response;
  const PspStatus status = submit(asd ? PspCommand::LoadAsd : PspCommand::LoadTa, ConstByteView(body, sizeof(body)), &response);
  if (out) *out = response;
  if (session && (status == PspStatus::Ok || status == PspStatus::CommandFailed)) *session = response.session_id;
  return status;
}

PspStatus AmdFwPsp::invoke_ta(uint32_t session, uint32_t ta_command, PspResponse* response) {
  uint8_t body[8];
  ByteWriter w(ByteView(body, sizeof(body)));
  w.le32(session);
  w.le32(ta_command);
  return submit(PspCommand::InvokeCmd, ConstByteView(body, sizeof(body)), response);
}

PspStatus AmdFwPsp::unload_ta(uint32_t session, PspResponse* response) {
  uint8_t body[4];
  ByteWriter w(ByteView(body, sizeof(body)));
  w.le32(session);
  return submit(PspCommand::UnloadTa, ConstByteView(body, sizeof(body)), response);
}

PspStatus AmdFwPsp::boot_config(PspBootConfigCommand sub, uint32_t features, uint32_t* config) {
  if (sriov_) [[unlikely]] return PspStatus::NotSupported;   // a VF does not change the boot configuration
  // Body: timestamp (0), sub-command, configuration, valid bits (the same bits as the configuration on Set). Layout of psp_gfx_if.h (status file).
  uint8_t body[16];
  ByteWriter w(ByteView(body, sizeof(body)));
  w.le32(0);
  w.le32(static_cast<uint32_t>(sub));
  w.le32(sub == PspBootConfigCommand::Set ? features : 0u);
  w.le32(sub == PspBootConfigCommand::Set ? features : 0u);
  PspResponse response;
  const PspStatus status = submit(PspCommand::BootCfg, ConstByteView(body, sizeof(body)), &response);
  if (status != PspStatus::Ok) [[unlikely]] return status;
  if (config) *config = response.specific[0];
  return PspStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ 8.12

PspStatus AmdFwPsp::mode1_reset() {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  if (!traits_.mode1_through_psp || !regs_.has(PspReg::C2p64) || !regs_.has(PspReg::C2p33)) [[unlikely]] return PspStatus::NotSupported;
  kernel::ScopedMutex guard(mutex_);   // no ring command may run across the reset
  if (!wait(PspReg::C2p64, kRingStatusMask, kReady)) [[unlikely]] return PspStatus::Timeout;
  device_.registers().write32(regs_[PspReg::C2p64], static_cast<uint32_t>(PspControl::Mode1Rst));
  time_.delay_us(kMode1WaitUs);
  ring_created_ = false;   // the reset took the ring with it
  if (traits_.variant == PspVariant::V3_1) {
    if (!wait(PspReg::C2p33, kReady, kReady)) [[unlikely]] return PspStatus::Timeout;
  } else if (traits_.variant == PspVariant::V12) {
    if (!wait(PspReg::C2p33, kRingStatusMask, kReady)) [[unlikely]] return PspStatus::Timeout;
  }
  return PspStatus::Ok;   // v11 does no further wait
}

PspStatus AmdFwPsp::fatal_error_quirk() {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  if (!mp0_.is(13, 0, 10) || !regs_.has(PspReg::C2p67)) [[unlikely]] return PspStatus::NotSupported;
  driver::IRegisterSpace& r = device_.registers();
  r.write32(regs_[PspReg::C2p67], r.read32(regs_[PspReg::C2p67]) + 0x10);
  time_.delay_us(kFatalQuirkWaitUs);
  return PspStatus::Ok;
}

bool AmdFwPsp::smu_firmware_running(bool* running) {
  uint32_t offset = 0;
  if (traits_.variant == PspVariant::V3_1) {
    offset = kSmuReloadFlagsV31;
  } else if (traits_.variant == PspVariant::V11 || traits_.variant == PspVariant::V12) {
    offset = kSmuReloadFlagsV11;
  } else {
    return false;
  }
  *running = (device_.smn_read32(mp1_smn(offset)) & 1u) != 0;
  return true;
}

bool AmdFwPsp::aux_sos_required() {
  if (!mp0_.is(13, 0, 6)) return false;
  return device_.smn_read32(kMp1PubScratch0Smn) < kAuxSosPmfwVersion;
}

bool AmdFwPsp::sos_reload_needed(uint32_t container_sos_version) {
  if (!(mp0_.is(13, 0, 2) || mp0_.is(13, 0, 6) || mp0_.is(13, 0, 14)) || !regs_.has(PspReg::C2p58)) return false;
  return device_.registers().read32(regs_[PspReg::C2p58]) != container_sos_version;
}

PspStatus AmdFwPsp::usbc_pd_load(const GpuBuffer& image) {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  const bool supported = (traits_.variant == PspVariant::V11 && (mp0_.is(11, 0, 0) || mp0_.is(11, 0, 7))) ||
                         traits_.variant == PspVariant::V13 || traits_.variant == PspVariant::V14 || traits_.variant == PspVariant::V15_0_3;
  if (!supported || !regs_.has(PspReg::C2p35) || !regs_.has(PspReg::C2p36)) [[unlikely]] return PspStatus::NotSupported;
  if (!image.valid() || (image.gpu_address & (kPspPrivateBufferBytes - 1)) != 0) [[unlikely]] return PspStatus::BadArgument;
  driver::IRegisterSpace& r = device_.registers();
  device_.hdp_flush();
  r.write32(regs_[PspReg::C2p36], static_cast<uint32_t>(image.gpu_address >> 20));
  if (!wait(PspReg::C2p35, kReady, kReady)) [[unlikely]] return PspStatus::Timeout;
  r.write32(regs_[PspReg::C2p35], kUsbcPdLoadCommand);
  uint32_t last = 0;
  if (!r.poll32(regs_[PspReg::C2p35], kReady, kReady, time_, kUsbcPdWaitUs, kUsbcPdPollUs, &last)) [[unlikely]] return PspStatus::Timeout;
  if (last & 0xFFFFu) [[unlikely]] return PspStatus::CommandFailed;
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::usbc_pd_version(uint32_t* version) {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  if (!regs_.has(PspReg::C2p35) || !regs_.has(PspReg::C2p36)) [[unlikely]] return PspStatus::NotSupported;
  driver::IRegisterSpace& r = device_.registers();
  if (!wait(PspReg::C2p35, kReady, kReady)) [[unlikely]] return PspStatus::Timeout;
  r.write32(regs_[PspReg::C2p35], kUsbcPdVersionCommand);
  if (!wait(PspReg::C2p35, kReady, kReady)) [[unlikely]] return PspStatus::Timeout;
  *version = r.read32(regs_[PspReg::C2p36]);
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::memory_training_command(uint64_t data_offset, bool long_train) {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  const bool supported = traits_.variant == PspVariant::V11 || traits_.variant == PspVariant::V13 || traits_.variant == PspVariant::V14 ||
                         traits_.variant == PspVariant::V15_0_3;
  if (!supported || !regs_.has(PspReg::C2p35) || !regs_.has(PspReg::C2p36)) [[unlikely]] return PspStatus::NotSupported;
  if ((data_offset & (kPspPrivateBufferBytes - 1)) != 0 || (data_offset >> 20) > 0xFFFFFFFFu) [[unlikely]] return PspStatus::BadArgument;
  driver::IRegisterSpace& r = device_.registers();
  const uint64_t start = time_.now_us();
  if (!r.poll32(regs_[PspReg::C2p35], kReady, kReady, time_, kMemoryTrainingWaitUs, 1)) [[unlikely]] return PspStatus::Timeout;
  const uint64_t spent = time_.now_us() - start;
  const uint64_t left = spent < kMemoryTrainingWaitUs ? kMemoryTrainingWaitUs - spent : 0;
  r.write32(regs_[PspReg::C2p36], static_cast<uint32_t>(data_offset >> 20));
  const PspBootloaderCommand command = long_train ? PspBootloaderCommand::DramLongTrain : PspBootloaderCommand::DramShortTrain;
  r.write32(regs_[PspReg::C2p35], static_cast<uint32_t>(command));
  uint32_t last = 0;
  // Training takes a long time: the completion is polled every millisecond, as the other long PSP services are (6.1).
  if (!r.poll32(regs_[PspReg::C2p35], kReady, kReady, time_, left, kMemoryTrainingPollUs, &last)) [[unlikely]] return PspStatus::Timeout;
  if (last & 0xFFFFu) [[unlikely]] return PspStatus::CommandFailed;
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::spi_command(uint32_t command, bool long_wait) {
  driver::IRegisterSpace& r = device_.registers();
  r.write32(regs_[PspReg::C2p115], command << 16);   // bit 31 (done) cleared with the command
  r.write32(regs_[PspReg::C2p73], 1);                 // the doorbell
  uint32_t last = 0;
  const bool done = long_wait ? r.poll32(regs_[PspReg::C2p115], kReady, kReady, time_, kSpiLongWaitUs, kSpiPollUs, &last)
                              : r.poll32(regs_[PspReg::C2p115], kReady, kReady, time_, kPspBasicWaitPolls, 1, &last);
  if (!done) [[unlikely]] return PspStatus::Timeout;
  if (last & 0xFFFFu) [[unlikely]] return PspStatus::CommandFailed;
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::spi_address(uint64_t address, uint32_t low_command, uint32_t high_command) {
  driver::IRegisterSpace& r = device_.registers();
  if (!wait(PspReg::C2p115, kReady, kReady)) [[unlikely]] return PspStatus::Timeout;   // the PSP is ready to start
  r.write32(regs_[PspReg::C2p116], static_cast<uint32_t>(address));
  PspStatus status = spi_command(low_command, false);
  if (status != PspStatus::Ok) [[unlikely]] return status;
  r.write32(regs_[PspReg::C2p116], static_cast<uint32_t>(address >> 32));
  return spi_command(high_command, false);
}

namespace {
bool spi_rom_supported(IpVersion mp0) {
  if (mp0.major == 13 && mp0.minor == 0) {
    static constexpr uint8_t kRevisions[] = {0, 7, 10, 12, 15};
    for (const uint8_t revision : kRevisions) {
      if (mp0.revision == revision) return true;
    }
    return false;
  }
  return mp0.is(14, 0, 2) || mp0.is(14, 0, 3);
}
}  // namespace

PspStatus AmdFwPsp::spi_rom_update(const GpuBuffer& image) {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  if (!spi_rom_supported(mp0_) || !regs_.has(PspReg::C2p115) || !regs_.has(PspReg::C2p116) || !regs_.has(PspReg::C2p73)) [[unlikely]]
    return PspStatus::NotSupported;
  if (!image.valid()) [[unlikely]] return PspStatus::BadArgument;
  device_.hdp_flush();
  const PspStatus status = spi_address(image.gpu_address, kSpiUpdateAddressLow, kSpiUpdateAddressHigh);
  if (status != PspStatus::Ok) [[unlikely]] return status;
  return spi_command(kSpiUpdateFlash, true);
}

PspStatus AmdFwPsp::spi_rom_dump(const GpuBuffer& image) {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  if (!spi_rom_supported(mp0_) || !regs_.has(PspReg::C2p115) || !regs_.has(PspReg::C2p116) || !regs_.has(PspReg::C2p73)) [[unlikely]]
    return PspStatus::NotSupported;
  if (!image.valid()) [[unlikely]] return PspStatus::BadArgument;
  PspStatus status = spi_address(image.gpu_address, kSpiDumpAddressLow, kSpiDumpAddressHigh);
  if (status != PspStatus::Ok) [[unlikely]] return status;
  status = spi_command(kSpiDumpFlash, true);
  if (status != PspStatus::Ok) [[unlikely]] return status;
  device_.hdp_invalidate();
  return PspStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ 14.3

namespace {
constexpr uint32_t kSwIntIdMask = 0xFFu, kSwIntValid = 1u << 8;
constexpr uint32_t kSwIntCtrlMask = 1u << 0, kSwIntCtrlAck = 1u << 8;
constexpr uint32_t kSwIntId = 0xFE;
}  // namespace

PspStatus AmdFwPsp::interrupt_enable() {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  if (traits_.variant != PspVariant::V15_0_8 || !regs_.has(PspReg::IhSwInt) || !regs_.has(PspReg::IhSwIntCtrl)) [[unlikely]]
    return PspStatus::NotSupported;
  driver::IRegisterSpace& r = device_.registers();
  r.update32(regs_[PspReg::IhSwInt], kSwIntIdMask | kSwIntValid, kSwIntId);
  r.update32(regs_[PspReg::IhSwIntCtrl], kSwIntCtrlMask, 0);
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::interrupt_disable() {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  if (traits_.variant != PspVariant::V15_0_8 || !regs_.has(PspReg::IhSwIntCtrl)) [[unlikely]] return PspStatus::NotSupported;
  device_.registers().update32(regs_[PspReg::IhSwIntCtrl], kSwIntCtrlMask, kSwIntCtrlMask);
  return PspStatus::Ok;
}

PspStatus AmdFwPsp::interrupt_ack() {
  if (!initialized_) [[unlikely]] return PspStatus::NoRing;
  if (traits_.variant != PspVariant::V15_0_8 || !regs_.has(PspReg::IhSwIntCtrl)) [[unlikely]] return PspStatus::NotSupported;
  device_.registers().update32(regs_[PspReg::IhSwIntCtrl], kSwIntCtrlAck, kSwIntCtrlAck);
  return PspStatus::Ok;
}

PspEventDecoded decode_psp_event(uint32_t source_data) {
  PspEventDecoded d;
  d.category = static_cast<uint8_t>(source_data >> 24);
  d.command = static_cast<uint8_t>(source_data);
  d.known = source_data == static_cast<uint32_t>(PspEvent::UalConfigUpdate) || source_data == static_cast<uint32_t>(PspEvent::UalPause) ||
            source_data == static_cast<uint32_t>(PspEvent::UalResume);
  return d;
}

}  // namespace hardware::amd_fw
