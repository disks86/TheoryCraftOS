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
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRing.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRegisters.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoTestIbs.hpp"

namespace hardware::amd_si {

namespace av = amd_video;

namespace {

constexpr uint32_t kRingDwords = AmdSiVideo::kRingBytes / 4;
constexpr uint32_t kRingMask = kRingDwords - 1;
static_assert((kRingDwords & kRingMask) == 0, "the rings are a power of two in size");
constexpr uint32_t kSubmitPolls = 1000, kSubmitPollUs = 100;   // room on a ring: 100 ms
constexpr uint32_t kStagingDwords = 64;                        // the largest bring-up submission is 26 dwords before padding
// VCE boot clocks without DPM (VideoCodecs.Legacy.md 1.10: radeon sets EVCLK 53300 and ECCLK 40000 while VCE is in use).
constexpr uint32_t kVceEvclk = 53300, kVceEcclk = 40000;

constexpr av::TestMessage kTestMessages[2] = {av::TestMessage::Create, av::TestMessage::Destroy};

constexpr uint32_t byte_offset(av::reg::Reg r) { return r.dword * 4; }
constexpr uint32_t kUvdWptr = byte_offset(av::reg::uvd42::kUvdRbcRbWptr), kUvdRptr = byte_offset(av::reg::uvd42::kUvdRbcRbRptr);
static_assert(av::reg::uvd31::kUvdRbcRbWptr.dword == av::reg::uvd42::kUvdRbcRbWptr.dword &&
              av::reg::uvd31::kUvdRbcRbRptr.dword == av::reg::uvd42::kUvdRbcRbRptr.dword);
// VCE 1.0 and 2.0 keep the ring registers at the same dwords.
static_assert(av::reg::vce10::kVceRbWptr.dword == av::reg::vce20::kVceRbWptr.dword &&
              av::reg::vce10::kVceRbRptr2.dword == av::reg::vce20::kVceRbRptr2.dword);
constexpr uint32_t kVceWptr[2] = {byte_offset(av::reg::vce20::kVceRbWptr), byte_offset(av::reg::vce20::kVceRbWptr2)};
constexpr uint32_t kVceRptr[2] = {byte_offset(av::reg::vce20::kVceRbRptr), byte_offset(av::reg::vce20::kVceRbRptr2)};

// The blocks are page aligned and every offset used here is a multiple of 4, so the dwords are aligned; the view lives no longer than the
// block it was taken from.
ArrayView<uint32_t> device_words(ByteView bytes) { return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4); }

uint64_t page_round(uint64_t bytes) { return (bytes + kPageBytes - 1) & ~(kPageBytes - 1); }
// The smallest power of two not below `bytes` (and not below a page).
uint64_t power_of_two(uint64_t bytes) {
  if (bytes <= kPageBytes) return kPageBytes;
  return uint64_t{1} << (64 - __builtin_clzll(bytes - 1));
}
bool clock_ok(VideoClockStatus s) { return s == VideoClockStatus::Done || s == VideoClockStatus::Bypassed; }

}  // namespace

av::Chip video_chip(Chip chip) {
  switch (chip) {
    case Chip::Tahiti: return av::Chip::Tahiti;
    case Chip::Pitcairn: return av::Chip::Pitcairn;
    case Chip::CapeVerde: return av::Chip::Verde;
    case Chip::Oland: return av::Chip::Oland;
    case Chip::Hainan: return av::Chip::Hainan;
    case Chip::Bonaire: return av::Chip::Bonaire;
    case Chip::Hawaii: return av::Chip::Hawaii;
    case Chip::Kaveri: return av::Chip::Kaveri;
    case Chip::Kabini: return av::Chip::Kabini;
    case Chip::Mullins: return av::Chip::Mullins;
    case Chip::Count: break;
  }
  return av::Chip::Count;
}

av::UvdModel si_uvd_model(const ChipInfo& info) {
  if (info.uvd_major == 3 && info.uvd_minor == 1) return av::UvdModel::Uvd31;
  if (info.uvd_major == 4 && info.uvd_minor == 2) return av::UvdModel::Uvd42;
  return av::UvdModel::None;
}

av::VceModel si_vce_model(const ChipInfo& info) {
  if (info.vce_major == 1 && info.vce_minor == 0) return av::VceModel::Vce10;
  if (info.vce_major == 2 && info.vce_minor == 0) return av::VceModel::Vce20;
  return av::VceModel::None;
}

const char* video_status_name(VideoStatus status) {
  switch (status) {
    case VideoStatus::Off: return "off";
    case VideoStatus::Running: return "running";
    case VideoStatus::NoEngine: return "no engine";
    case VideoStatus::NoFirmware: return "no firmware";
    case VideoStatus::BadFirmware: return "bad firmware";
    case VideoStatus::NoMemory: return "no memory";
    case VideoStatus::AddressRange: return "address out of reach";
    case VideoStatus::ClockFailed: return "clocks failed";
    case VideoStatus::EngineFailed: return "engine failed";
    case VideoStatus::RingTestFailed: return "ring test failed";
    case VideoStatus::IbTestFailed: return "IB test failed";
  }
  return "?";
}

// --- AmdSiVideoPlatform ------------------------------------------------------------------------------------------------------------------

uint32_t AmdSiVideoPlatform::uvd_context_read(uint32_t index) {
  uint32_t value = 0;
  if (!access_.indirect_read(IndirectSpace::UvdContext, index & 0x1FF, &value)) [[unlikely]] return 0xFFFFFFFFu;
  return value;
}

void AmdSiVideoPlatform::uvd_context_write(uint32_t index, uint32_t value) {
  (void)access_.indirect_write(IndirectSpace::UvdContext, index & 0x1FF, value);   // a 9-bit index cannot be refused
}

void AmdSiVideoPlatform::uvd_block_reset(bool assert) {
  (void)access_.update(kVideoSrbmSoftReset, kSoftResetUvd, assert ? kSoftResetUvd : 0);
  (void)access_.read(kVideoSrbmSoftReset);   // posts the write before the caller's delay
}

bool AmdSiVideoPlatform::uvd_power_gated() {
  if (!is_gfx7(info_)) return false;
  return (access_.smc_read(info_.apu ? kCurrentPgStatusApu : kCurrentPgStatus) & kCurrentPgStatusUvd) != 0;
}

bool AmdSiVideoPlatform::vce_busy() {
  const uint32_t value = access_.read(is_gfx7(info_) ? kVideoSrbmStatus2Gfx7 : kVideoSrbmStatus2Gfx6);
  return value == 0xFFFFFFFFu || (value & kSrbmStatus2VceBusy) != 0;   // a device that fell off the bus is never idle
}

bool AmdSiVideoPlatform::select_vce_pipe(uint32_t) { return false; }

// --- AmdSiVideo --------------------------------------------------------------------------------------------------------------------------

AmdSiVideo::AmdSiVideo(const VideoSetup& s)
    : access_(*s.access),
      chip_(s.chip),
      allocator_(*s.allocator),
      gart_(*s.gart),
      firmware_(s.firmware),
      clocks_(*s.clocks),
      gating_(s.gating),
      engines_(s.engines),
      gb_addr_config_(s.gb_addr_config),
      window_(*s.access),
      regs_(window_),
      platform_(*s.access, *s.info),
      uvd_engine_(regs_, platform_, s.access->time()),
      vce_engine_(regs_, platform_, s.access->time()),
      uvd_model_(si_uvd_model(*s.info)),
      vce_model_(si_vce_model(*s.info)) {
  if (uvd_model_ != av::UvdModel::None && !av::decode_ring_regs(uvd_model_, 0, &decode_regs_)) [[unlikely]] uvd_model_ = av::UvdModel::None;
}

bool AmdSiVideo::start() {
  const VideoStatus uvd = start_uvd();
  const VideoStatus vce = start_vce();
  return (uvd == VideoStatus::Running || uvd == VideoStatus::NoEngine) && (vce == VideoStatus::Running || vce == VideoStatus::NoEngine);
}

void AmdSiVideo::stop() {
  stop_vce();
  stop_uvd();
}

void AmdSiVideo::video_interrupt(IhSource source, uint32_t source_data) {
  if (source == IhSource::Uvd) {
    __atomic_fetch_add(&uvd_traps_, 1, __ATOMIC_ACQ_REL);
  } else if (source == IhSource::Vce && source_data < 2) {
    __atomic_fetch_add(&vce_traps_[source_data], 1, __ATOMIC_ACQ_REL);
  } else {
    __atomic_fetch_add(&stray_, 1, __ATOMIC_ACQ_REL);
  }
}

bool AmdSiVideo::load(bool uvd, ByteBuffer& file, av::FirmwareHeader* header, VideoEngineReport& report) {
  av::FirmwareName name;
  const av::Chip chip = video_chip(chip_);
  if (!(uvd ? av::uvd_firmware_name(chip, &name) : av::vce_firmware_name(chip, &name))) [[unlikely]] {
    report.status = VideoStatus::NoEngine;   // the catalog names no file: the chip has no such engine
    return false;
  }
  const StringView names[1] = {name.view()};
  report.firmware = av::load_firmware(firmware_, ArrayView<const StringView>(names, 1), file, header);
  if (report.firmware == av::FirmwareError::NoSource || report.firmware == av::FirmwareError::NotFound) {
    report.status = VideoStatus::NoFirmware;
    return false;
  }
  if (report.firmware != av::FirmwareError::None) [[unlikely]] {
    report.status = VideoStatus::BadFirmware;
    return false;
  }
  report.firmware_version = header->ucode_version;
  return true;
}

VideoStatus AmdSiVideo::allocate(Block& block, uint64_t bytes, uint64_t alignment) {
  release(block);
  if (!block.memory.allocate(allocator_, bytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return VideoStatus::NoMemory;
  const Optional<uint64_t> gpu = gart_.map_buffer(driver::dma_bus_address(block.memory.view().data()), block.memory.view().size(), true, alignment);
  if (!gpu.has_value()) [[unlikely]] {
    block.memory.release();
    return VideoStatus::NoMemory;
  }
  block.gpu = gpu.value();
  block.mapped = true;
  return VideoStatus::Running;
}

void AmdSiVideo::release(Block& block) {
  if (block.mapped && !gart_.unmap_buffer(block.gpu)) [[unlikely]] {
    // The GART table is already gone (the engines were stopped first): nothing maps the block any more.
  }
  block.mapped = false;
  block.gpu = 0;
  block.memory.release();
}

void AmdSiVideo::pump() {
  if (engines_) (void)engines_->process_interrupts();
}

bool AmdSiVideo::submit(Block& block, Ring& ring, uint32_t wptr_register, uint32_t rptr_register, ArrayView<const uint32_t> words) {
  if (words.size() >= kRingDwords) [[unlikely]] return false;
  for (uint32_t poll = 0;; ++poll) {
    const uint32_t rptr = access_.read(rptr_register);
    if (rptr == 0xFFFFFFFFu) [[unlikely]] return false;   // the device is gone
    const uint32_t room = (rptr - ring.wptr - 1) & kRingMask;
    if (room >= words.size()) break;
    if (poll >= kSubmitPolls) [[unlikely]] return false;
    access_.time().delay_us(kSubmitPollUs);
  }
  const ByteView memory = block.memory.view();
  for (const uint32_t word : words) {
    store_device_word(memory, ring.offset + 4 * ring.wptr, word);
    ring.wptr = (ring.wptr + 1) & kRingMask;
  }
  access_.write(wptr_register, ring.wptr);
  return true;
}

bool AmdSiVideo::wait_memory(Block& block, uint32_t offset, uint32_t wanted) {
  for (uint64_t waited = 0;; waited += kFencePollUs) {
    pump();
    if (load_device_word(block.memory.view(), offset) == wanted) return true;
    if (waited >= kFenceTimeoutUs) [[unlikely]] return false;
    access_.time().delay_us(kFencePollUs);
  }
}

// --- UVD ---------------------------------------------------------------------------------------------------------------------------------

VideoStatus AmdSiVideo::start_uvd() {
  stop_uvd();
  VideoEngineReport& r = uvd_report_;
  r = VideoEngineReport{};
  if (uvd_model_ == av::UvdModel::None) return r.status = VideoStatus::NoEngine;
  ByteBuffer file(allocator_);
  av::FirmwareHeader header;
  if (!load(true, file, &header, r)) return r.status;
  ConstByteView image;
  if (!av::firmware_image(file.view(), header, av::EngineKind::Uvd, &image)) [[unlikely]] {
    r.firmware = av::FirmwareError::UcodeOutside;
    return r.status = VideoStatus::BadFirmware;
  }
  const av::UvdFirmwareFeatures features = av::uvd_features(video_chip(chip_), av::decode_uvd_version(header.ucode_version, false));
  av::UvdLayout layout;
  if (image.size() > UINT32_MAX || !av::uvd_layout(uvd_model_, static_cast<uint32_t>(image.size()), features.max_sessions, 0, &layout))
      [[unlikely]] {
    r.firmware = av::FirmwareError::TooLarge;
    return r.status = VideoStatus::BadFirmware;
  }
  // The block: the VCPU buffer, the ring, then the page with the fence, the IB and the message.
  const uint64_t vcpu = page_round(layout.buffer_bytes);
  const uint64_t bytes = vcpu + kRingBytes + kPageBytes;
  if (bytes > (uint64_t{1} << 28)) [[unlikely]] return r.status = VideoStatus::NoMemory;   // cannot fit one 256 MiB segment
  uvd_ring_ = Ring{static_cast<uint32_t>(vcpu), 0};
  uvd_page_ = static_cast<uint32_t>(vcpu + kRingBytes);
  const VideoStatus placed = allocate(uvd_block_, bytes, power_of_two(bytes));
  if (placed != VideoStatus::Running) [[unlikely]] return r.status = placed;
  const uint64_t gpu = uvd_block_.gpu;
  r.block_gpu = gpu;
  r.block_bytes = bytes;
  // 9.1: one 256 MiB segment below 1 << 40 (the alignment guarantees the first), and the IB and message below 4 GiB (UVD_RBC_IB_BASE).
  if (!av::uvd_segment_ok(gpu, bytes) || gpu + bytes > (uint64_t{1} << 32) ||
      !av::uvd_layout(uvd_model_, static_cast<uint32_t>(image.size()), features.max_sessions, gpu, &layout)) [[unlikely]] {
    release(uvd_block_);
    return r.status = VideoStatus::AddressRange;
  }
  const ByteView memory = uvd_block_.memory.view();
  if (!memory.first(vcpu).copy_from(image)) [[unlikely]] {
    release(uvd_block_);
    r.firmware = av::FirmwareError::TooLarge;
    return r.status = VideoStatus::BadFirmware;
  }
  av::AmdVideoUvdConfig& c = uvd_config_;
  c = av::AmdVideoUvdConfig{};
  c.model = uvd_model_;
  c.vcpu_buffer = gpu;
  c.layout = layout;
  c.gb_addr_config = gb_addr_config_;
  c.ring = gpu + uvd_ring_.offset;
  c.ring_bytes = kRingBytes;
  if (uvd_model_ == av::UvdModel::Uvd31 && !av::uvd31_key_select(ConstByteView(memory.data(), image.size()), &c.key_select)) [[unlikely]] {
    release(uvd_block_);
    r.firmware = av::FirmwareError::Truncated;
    return r.status = VideoStatus::BadFirmware;
  }
  driver::dma_clean(memory);
  const av::UvdBootClocks boot = av::uvd_boot_clocks(uvd_model_);
  r.clocks = clocks_.set_uvd_clocks(boot.vclk, boot.dclk).status;
  if (!clock_ok(r.clocks)) [[unlikely]] {
    release(uvd_block_);
    return r.status = VideoStatus::ClockFailed;
  }
  if (uvd_model_ == av::UvdModel::Uvd42) {
    r.engine = uvd_engine_.set_power_gating(uvd_model_, false);
    if (r.engine != av::EngineStatus::Ok) [[unlikely]] {
      release(uvd_block_);
      return r.status = VideoStatus::EngineFailed;
    }
  }
  r.engine = uvd_engine_.hw_init(c);
  if (r.engine != av::EngineStatus::Ok) [[unlikely]] {
    // A boot time-out leaves the VCPU in reset with its clock off; a bad configuration wrote nothing.
    release(uvd_block_);
    return r.status = VideoStatus::EngineFailed;
  }
  r.status = VideoStatus::Running;   // stop_uvd() stops the engine from here on
  const VideoStatus tested = uvd_tests();
  if (tested != VideoStatus::Running) [[unlikely]] {
    stop_uvd();
    return r.status = tested;
  }
  return r.status;
}

VideoStatus AmdSiVideo::uvd_tests() {
  VideoEngineReport& r = uvd_report_;
  uint32_t staging[kStagingDwords];
  const uint32_t align = av::ring_align_mask(av::RingFormat::Decode);
  // 18: the ring test writes 0xDEADBEEF to UVD_CONTEXT_ID (UVD 3.1/4.2 have no GP_SCRATCH9: status file, open gaps), seeded first.
  const uint32_t context_id = decode_regs_.context_id * 4;
  access_.write(context_id, av::kRingTestSeed);
  {
    av::DwordWriter w(ArrayView<uint32_t>(staging, kStagingDwords));
    av::decode_ring_test(w, decode_regs_.context_id);
    if (!av::pad_ring(w, av::RingFormat::Decode, align, uvd_ring_.wptr + w.position(), decode_regs_.no_op) || !w.ok() ||
        !submit(uvd_block_, uvd_ring_, kUvdWptr, kUvdRptr, w.written())) [[unlikely]] {
      return VideoStatus::RingTestFailed;
    }
  }
  uint32_t value = 0;
  for (uint32_t poll = 0; poll < kRingTestPolls; ++poll) {
    value = access_.read(context_id);
    if (value == av::kDecodeRingTestValue) break;
    access_.time().delay_us(kRingTestPollUs);
  }
  r.ring_test_value = value;
  if (value != av::kDecodeRingTestValue) [[unlikely]] return VideoStatus::RingTestFailed;
  // 7.2: the semaphore time-outs through the ring.
  {
    av::DwordWriter w(ArrayView<uint32_t>(staging, kStagingDwords));
    if (!av::uvd_init_ring_packets(w, uvd_model_) ||
        !av::pad_ring(w, av::RingFormat::Decode, align, uvd_ring_.wptr + w.position(), decode_regs_.no_op) || !w.ok() ||
        !submit(uvd_block_, uvd_ring_, kUvdWptr, kUvdRptr, w.written())) [[unlikely]] {
      return VideoStatus::RingTestFailed;
    }
  }
  // 18: the IB test, a create and a destroy message, each with a fence.
  const ByteView memory = uvd_block_.memory.view();
  const uint64_t page = uvd_block_.gpu + uvd_page_;
  for (const av::TestMessage kind : kTestMessages) {
    const ArrayView<uint32_t> message = device_words(memory.subview(uvd_page_ + kUvdMessageOffset, av::kTestMessageDwords * 4));
    const ArrayView<uint32_t> ib = device_words(memory.subview(uvd_page_ + kUvdIbOffset, av::kDecodeMessageIbDwords * 4));
    av::DwordWriter ib_writer(ib);
    if (!av::uvd_test_message(message, kind, kTestHandle) || !av::decode_message_ib(ib_writer, decode_regs_, page + kUvdMessageOffset))
        [[unlikely]] {
      return VideoStatus::IbTestFailed;
    }
    driver::dma_clean(memory.subview(uvd_page_, kPageBytes));
    const uint32_t sequence = ++sequence_;
    av::DwordWriter w(ArrayView<uint32_t>(staging, kStagingDwords));
    if (!av::decode_ib(w, decode_regs_, 0, page + kUvdIbOffset, av::kDecodeMessageIbDwords) ||
        !av::decode_fence(w, decode_regs_, page + kFenceOffset, sequence) ||
        !av::pad_ring(w, av::RingFormat::Decode, align, uvd_ring_.wptr + w.position(), decode_regs_.no_op) || !w.ok() ||
        !submit(uvd_block_, uvd_ring_, kUvdWptr, kUvdRptr, w.written())) [[unlikely]] {
      return VideoStatus::IbTestFailed;
    }
    if (!wait_memory(uvd_block_, uvd_page_ + kFenceOffset, sequence)) [[unlikely]] return VideoStatus::IbTestFailed;
    ++r.fences;
  }
  return VideoStatus::Running;
}

void AmdSiVideo::stop_uvd() {
  if (uvd_report_.status == VideoStatus::Running) {
    const av::EngineStatus stopped = uvd_engine_.stop(uvd_model_);
    if (stopped != av::EngineStatus::Ok) [[unlikely]] uvd_report_.engine = stopped;
    if (uvd_model_ == av::UvdModel::Uvd42) {
      const av::EngineStatus gated = uvd_engine_.set_power_gating(uvd_model_, true);
      if (gated != av::EngineStatus::Ok) [[unlikely]] uvd_report_.engine = gated;
    }
    uvd_report_.status = VideoStatus::Off;
  }
  release(uvd_block_);
}

// --- VCE ---------------------------------------------------------------------------------------------------------------------------------

VideoStatus AmdSiVideo::start_vce() {
  stop_vce();
  VideoEngineReport& r = vce_report_;
  r = VideoEngineReport{};
  if (vce_model_ == av::VceModel::None) return r.status = VideoStatus::NoEngine;
  if (vce_retained_) [[unlikely]] {
    // An earlier stop found the engine busy and left it running with its memory: it cannot be started again.
    r.engine = av::EngineStatus::Busy;
    return r.status = VideoStatus::EngineFailed;
  }
  ByteBuffer file(allocator_);
  av::FirmwareHeader header;
  if (!load(false, file, &header, r)) return r.status;
  ConstByteView image;
  if (!av::firmware_image(file.view(), header, av::EngineKind::Vce, &image)) [[unlikely]] {
    r.firmware = av::FirmwareError::UcodeOutside;
    return r.status = VideoStatus::BadFirmware;
  }
  const av::Chip chip = video_chip(chip_);
  const av::VceFirmwareFeatures features = av::vce_features(chip, av::decode_vce_version(header.ucode_version));
  create_preencode_ = features.create_preencode;
  av::VceLayout layout;
  if (!av::vce_layout(vce_model_, 1, 0, &layout)) [[unlikely]] return r.status = VideoStatus::BadFirmware;
  // The block: the VCPU buffer, ring 0, ring 1, the fence and feedback page, the IB page (kVceTestIbDwords = one page).
  static_assert(av::kVceTestIbDwords * 4 == kPageBytes);
  const uint64_t vcpu = page_round(layout.buffer_bytes);
  const uint64_t bytes = vcpu + 2 * kRingBytes + 2 * kPageBytes;
  vce_rings_[0] = Ring{static_cast<uint32_t>(vcpu), 0};
  vce_rings_[1] = Ring{static_cast<uint32_t>(vcpu + kRingBytes), 0};
  vce_page_ = static_cast<uint32_t>(vcpu + 2 * kRingBytes);
  vce_ib_ = static_cast<uint32_t>(vce_page_ + kPageBytes);
  const VideoStatus placed = allocate(vce_block_, bytes, power_of_two(bytes));   // >= 32 KiB (VCE 1.0)
  if (placed != VideoStatus::Running) [[unlikely]] return r.status = placed;
  const uint64_t gpu = vce_block_.gpu;
  r.block_gpu = gpu;
  r.block_bytes = bytes;
  if (!av::vce_low4g_ok(gpu, bytes) || !av::vce_layout(vce_model_, 1, gpu, &layout)) [[unlikely]] {
    release(vce_block_);
    return r.status = VideoStatus::AddressRange;
  }
  const ByteView memory = vce_block_.memory.view();
  av::AmdVideoVceConfig& c = vce_config_;
  c = av::AmdVideoVceConfig{};
  if (vce_model_ == av::VceModel::Vce10) {
    // 8.2: the signature table entry of this chip, the nonce, length and signature around the firmware.
    const Optional<uint32_t> id = av::vce1_chip_id(chip);
    av::Vce1Image v1;
    r.firmware = id.has_value() ? av::parse_vce1_image(image, id.value(), &v1) : av::FirmwareError::NoChipEntry;
    if (r.firmware == av::FirmwareError::None && !av::write_vce1_buffer(v1, memory.first(vcpu))) [[unlikely]] {
      r.firmware = av::FirmwareError::TooLarge;
    }
    if (r.firmware != av::FirmwareError::None) [[unlikely]] {
      release(vce_block_);
      return r.status = VideoStatus::BadFirmware;
    }
    c.keyselect = v1.entry.keyselect;
  } else if (image.size() > av::kVce2FirmwareBytes || !memory.first(vcpu).copy_from(image)) [[unlikely]] {
    release(vce_block_);
    r.firmware = av::FirmwareError::TooLarge;
    return r.status = VideoStatus::BadFirmware;
  }
  driver::dma_clean(memory);
  r.clocks = clocks_.set_vce_clocks(kVceEvclk, kVceEcclk).status;
  if (!clock_ok(r.clocks)) [[unlikely]] {
    release(vce_block_);
    return r.status = VideoStatus::ClockFailed;
  }
  c.model = vce_model_;
  c.chip = chip;
  c.buffer = gpu;
  c.layout = layout;
  c.rings = 2;
  for (uint32_t i = 0; i < 2; ++i) c.ring[i] = av::AmdVideoVceConfig::Ring{gpu + vce_rings_[i].offset, kRingBytes, 0};
  r.engine = vce_engine_.start(c);
  if (r.engine != av::EngineStatus::Ok) [[unlikely]] {
    // A firmware that never loaded leaves the ECPU in reset with its clock off.
    release(vce_block_);
    return r.status = VideoStatus::EngineFailed;
  }
  r.status = VideoStatus::Running;
  const VideoStatus tested = vce_tests();
  if (tested != VideoStatus::Running) [[unlikely]] {
    stop_vce();
    return r.status = tested;
  }
  // 15.1 (J4): the GFX7 VCE medium-grain clock gating once the engine runs, hardware mode (nothing without kCgVceMgcg).
  if (gating_) gating_->vce_set_mgcg(true, false);
  return r.status;
}

VideoStatus AmdSiVideo::vce_tests() {
  VideoEngineReport& r = vce_report_;
  uint32_t staging[kStagingDwords];
  const uint32_t align = av::ring_align_mask(av::RingFormat::EncodeVce);
  // 18: each ring takes an END; the test passes when the read pointer moves.
  for (uint32_t ring = 0; ring < 2; ++ring) {
    const uint32_t before = access_.read(kVceRptr[ring]);
    av::DwordWriter w(ArrayView<uint32_t>(staging, kStagingDwords));
    av::encode_ring_test(w);
    if (!av::pad_ring(w, av::RingFormat::EncodeVce, align, vce_rings_[ring].wptr + w.position(), 0) || !w.ok() ||
        !submit(vce_block_, vce_rings_[ring], kVceWptr[ring], kVceRptr[ring], w.written())) [[unlikely]] {
      r.failed_ring = ring;
      return VideoStatus::RingTestFailed;
    }
    uint32_t now = before;
    for (uint32_t poll = 0; poll < kRingTestPolls && now == before; ++poll) {
      now = access_.read(kVceRptr[ring]);
      if (now == before) access_.time().delay_us(kRingTestPollUs);
    }
    r.ring_test_value = now;
    if (now == before || now == 0xFFFFFFFFu) [[unlikely]] {
      r.failed_ring = ring;
      return VideoStatus::RingTestFailed;
    }
  }
  // 18: the IB test on ring 0 (as amdgpu): a create and a destroy session, each with a fence.
  const ByteView memory = vce_block_.memory.view();
  const uint64_t page = vce_block_.gpu + vce_page_;
  const uint64_t ib_gpu = vce_block_.gpu + vce_ib_;
  for (const av::TestMessage kind : kTestMessages) {
    if (!av::vce_test_ib(device_words(memory.subview(vce_ib_, kPageBytes)), kind, kTestHandle, create_preencode_, page + kFeedbackOffset))
        [[unlikely]] {
      return VideoStatus::IbTestFailed;
    }
    driver::dma_clean(memory.subview(vce_ib_, kPageBytes));
    const uint32_t sequence = ++sequence_;
    av::DwordWriter w(ArrayView<uint32_t>(staging, kStagingDwords));
    av::vce_ib(w, ib_gpu, av::kVceTestIbDwords);
    av::enc_fence(w, page + kFenceOffset, sequence, true);
    if (!av::pad_ring(w, av::RingFormat::EncodeVce, align, vce_rings_[0].wptr + w.position(), 0) || !w.ok() ||
        !submit(vce_block_, vce_rings_[0], kVceWptr[0], kVceRptr[0], w.written())) [[unlikely]] {
      return VideoStatus::IbTestFailed;
    }
    if (!wait_memory(vce_block_, vce_page_ + kFenceOffset, sequence)) [[unlikely]] return VideoStatus::IbTestFailed;
    ++r.fences;
  }
  return VideoStatus::Running;
}

void AmdSiVideo::stop_vce() {
  if (vce_report_.status == VideoStatus::Running) {
    if (gating_) gating_->vce_set_mgcg(false, false);
    const av::EngineStatus stopped = vce_engine_.stop(vce_config_);
    vce_report_.status = VideoStatus::Off;
    if (stopped != av::EngineStatus::Ok) [[unlikely]] {
      vce_report_.engine = stopped;
      // Busy: the engine still runs and may read its memory; the block stays mapped until the object goes (after the device stopped
      // bus mastering) and the engine is not started again.
      if (stopped == av::EngineStatus::Busy) {
        vce_retained_ = true;
        return;
      }
    }
  }
  if (!vce_retained_) release(vce_block_);
}

AmdSiVideo::~AmdSiVideo() {
  stop();
  // A VCE block kept for a busy engine goes with the object: the device destroys it only after bus mastering is off.
  vce_retained_ = false;
  release(vce_block_);
}

}  // namespace hardware::amd_si
