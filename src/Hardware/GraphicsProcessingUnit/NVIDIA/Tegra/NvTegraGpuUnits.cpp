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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuUnits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;

// mc (NVE0Kepler.md 5.1a, 7.3 step 4; MaxwellPascal.md 5.1, 7.1).
constexpr uint32_t kPmcIntr = 0x000100;          // + 4 leaf
constexpr uint32_t kPmcIntrEn = 0x000140;        // + 4 leaf: GK20A, GM20B master enable
constexpr uint32_t kPmcIntrEnSet = 0x000160;     // + 4 leaf: GP10B
constexpr uint32_t kPmcIntrEnClear = 0x000180;   // + 4 leaf: GP10B
constexpr uint32_t kPmcIntrLtc = 0x00017c;       // GK20A, GM20B
constexpr uint32_t kPmcIntrLtcPascal = 0x0001c0; // GP10B
constexpr uint32_t kPmcEnable = 0x000200;
constexpr uint32_t kPmcEnablePrivRing = 0x20;    // bit 5
constexpr uint32_t kPmcElpgEnable = 0x00020c;    // GP10B
constexpr uint32_t kPmcIntrMask = 0x000640;      // + 4 leaf: GK20A, GM20B per-source enable

// privring (Tegra.md 7.8; MaxwellPascal.md 5.4, 7.3).
constexpr uint32_t kTimerPriTimeout = 0x009080;
constexpr uint32_t kTimerPriTimeoutValue = 0x800186a0;   // enabled, period 100000
constexpr uint32_t kRingCommand = 0x12004c;
constexpr uint32_t kRingCommandMask = 0x3f;
constexpr uint32_t kRingCommandAck = 0x2;
constexpr uint32_t kRingCommandEnumerateAndStart = 0x4;
constexpr uint32_t kRingIntrStatus0 = 0x120058;
constexpr uint32_t kRingIntrStatus1 = 0x12005c;
constexpr uint32_t kRingDown = 0x7;                      // status 0 bits 2:0: connectivity, disconnect, overflow
constexpr uint32_t kRingEnumLtc = 0x12006c;
constexpr uint32_t kRingEnumHub = 0x120070;
constexpr uint32_t kRingEnumFbp = 0x120074;
constexpr uint32_t kRingEnumGpc = 0x120078;
constexpr uint32_t kRingCountMask = 0x1f;
constexpr uint32_t kRingMasterCg1 = 0x1200a8;
constexpr uint32_t kSysDecodeConfig = 0x122204;
constexpr uint32_t kSysDecodeConfigValue = 0x2;
constexpr uint32_t kHubStationError = 0x122120;          // + 0x800 i: address, data, status
constexpr uint32_t kFbpStationError = 0x124120;
constexpr uint32_t kGpcStationError = 0x128120;
constexpr uint32_t kStationStride = 0x800;
constexpr uint32_t kSysMasterConfig15 = 0x122354;
constexpr uint32_t kGpcMasterConfig0a = 0x128328;
constexpr uint32_t kFbpMasterConfig8 = 0x124320;
constexpr uint32_t kRingClockTimeout = 0x800;
constexpr uint32_t kGpc2clkOut = 0x137250;
constexpr uint32_t kGpc2clkOutBypassDivider = 0x3f;
constexpr uint64_t kRingResetDelayUs = 20;
constexpr uint64_t kTwoSecondsUs = 2'000'000;
constexpr uint64_t kRingAckIntervalUs = 20;

// ltc (NVE0Kepler.md 5.7, 7.4 step 4, 14.2; MaxwellPascal.md 5.6, 7.5).
constexpr uint32_t kFbpCount = 0x022438;
constexpr uint32_t kFbpDisableMask = 0x022554;
constexpr uint32_t kFbMmuControl = 0x100c80;             // bit 0: 64 KiB big pages
constexpr uint32_t kFbActiveLtcs = 0x100800;             // GP10B
constexpr uint32_t kL2Invalidate = 0x070004;
constexpr uint32_t kL2Flush = 0x070010;
constexpr uint32_t kL2Busy = 0x3;
constexpr uint64_t kL2PollIntervalUs = 10;
constexpr uint32_t kLtcStreamId = 0x160000;              // GP10B LTC_LTCA_G_AXI_PCTRL, USER_SID in bits 9:2
constexpr uint32_t kLtcsLtcCount = 0x17e000;
constexpr uint32_t kLtcsTagBaseGm200 = 0x17e278;
constexpr uint32_t kLtcsLtcCountGm107 = 0x17e27c;
constexpr uint32_t kLtcsCbcParam = 0x17e280;             // bits 31:28 slices per LTC
constexpr uint32_t kLtcsCtrl = 0x17e8c0;                 // bit 1: 128 KiB big pages (GK104)
constexpr uint32_t kLtcsCtrl128k = 0x2;
constexpr uint32_t kLtcsTagBaseGk104 = 0x17e8d4;
constexpr uint32_t kLtcsLtcCountGk104 = 0x17e8d8;
constexpr uint32_t kLtcsSlicesGk104 = 0x17e8dc;          // bits 31:28
constexpr uint32_t kLtsIntrGk104 = 0x141020;             // + 0x2000 c + 0x400 s
constexpr uint32_t kLtsIntrGm107 = 0x14040c;             // + 0x2000 c + 0x200 s
constexpr uint32_t kLtcStride = 0x2000;
constexpr uint32_t kLtsStrideGk104 = 0x400;
constexpr uint32_t kLtsStrideGm107 = 0x200;
constexpr uint32_t kLtsCauseMask = 0xffff;
constexpr uint32_t kZbcIndexGk104 = 0x17ea44, kZbcColorGk104 = 0x17ea48, kZbcDepthGk104 = 0x17ea58;
constexpr uint32_t kZbcIndexGm107 = 0x17e338, kZbcColorGm107 = 0x17e33c, kZbcDepthGm107 = 0x17e34c, kZbcStencilGp102 = 0x17e204;
constexpr uint32_t kZbcIndexMask = 0xf;

constexpr uint64_t kBar0Needed = 0x180000;   // past the last broadcast LTC register used (0x17ea58)

}  // namespace

bool NvTegraGpuUnits::initialize(const Config& config) {
  if (config.bar0 == nullptr || config.time == nullptr) [[unlikely]] return false;
  if (config.chip != NvTegraGpuChip::Gk20a && config.chip != NvTegraGpuChip::Gm20b && config.chip != NvTegraGpuChip::Gp10b) [[unlikely]] return false;
  if (config.bar0->length() < kBar0Needed) [[unlikely]] return false;
  config_ = config;
  initialized_ = true;
  return true;
}

int NvTegraGpuUnits::init() {
  if (!initialized_) [[unlikely]] return E::kEperm;
  mc_init();
  if (const int error = privring_init(); error != 0) [[unlikely]] return error;
  return ltc_init();
}

// --- mc

void NvTegraGpuUnits::mc_init() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return;
  write(kPmcEnable, 0xffffffff);
  if (pascal()) write(kPmcElpgEnable, 0xffffffff);
  (void)read(kPmcEnable);   // the write must have reached the units (MaxwellPascal.md 6)
  for (uint32_t& bits : allowed_) bits = 0;
  if (pascal()) {
    write(kPmcIntrEnClear, 0xffffffff);
    write(kPmcIntrEnClear + 4, 0xffffffff);
  } else {
    write(kPmcIntrMask, 0);
    write(kPmcIntrMask + 4, 0);
    write(kPmcIntrEn, 0);
    write(kPmcIntrEn + 4, 0);
    (void)read(kPmcIntrEn);
  }
  armed_ = false;
}

uint32_t NvTegraGpuUnits::mc_allowed(uint32_t leaf) const {
  kernel::ScopedMutex guard(mutex_);
  return leaf < kGpuMcLeaves ? allowed_[leaf] : 0;
}

uint32_t NvTegraGpuUnits::ring_restarts() const {
  kernel::ScopedMutex guard(mutex_);
  return ring_restarts_;
}

uint32_t NvTegraGpuUnits::privring_interrupts() const {
  kernel::ScopedMutex guard(mutex_);
  return privring_interrupts_;
}

uint32_t NvTegraGpuUnits::ltc_interrupts() const {
  kernel::ScopedMutex guard(mutex_);
  return ltc_interrupts_;
}

uint32_t NvTegraGpuUnits::ltc_spurious() const {
  kernel::ScopedMutex guard(mutex_);
  return ltc_spurious_;
}

uint32_t NvTegraGpuUnits::ltc_causes() const {
  kernel::ScopedMutex guard(mutex_);
  return ltc_causes_;
}

uint32_t NvTegraGpuUnits::privring_error_count() const {
  kernel::ScopedMutex guard(mutex_);
  return error_count_;
}

NvTegraPrivringError NvTegraGpuUnits::privring_error(uint32_t i) const {
  kernel::ScopedMutex guard(mutex_);
  return errors_[(error_next_ + kGpuPrivringErrorLog - error_count_ + i) % kGpuPrivringErrorLog];
}

int NvTegraGpuUnits::mc_allow(uint32_t leaf, uint32_t bits) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEperm;
  if (leaf >= kGpuMcLeaves) [[unlikely]] return E::kEinval;
  allowed_[leaf] |= bits;
  if (pascal()) {
    if (armed_) write(kPmcIntrEnSet + 4 * leaf, bits);   // held off: mc_arm sets the whole allowed set
  } else {
    write(kPmcIntrMask + 4 * leaf, allowed_[leaf]);
  }
  return 0;
}

int NvTegraGpuUnits::mc_disallow(uint32_t leaf, uint32_t bits) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEperm;
  if (leaf >= kGpuMcLeaves) [[unlikely]] return E::kEinval;
  allowed_[leaf] &= ~bits;
  if (pascal()) {
    write(kPmcIntrEnClear + 4 * leaf, bits);
  } else {
    write(kPmcIntrMask + 4 * leaf, allowed_[leaf]);
  }
  return 0;
}

void NvTegraGpuUnits::mc_hold_off() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return;
  if (pascal()) {
    write(kPmcIntrEnClear, 0xffffffff);
    write(kPmcIntrEnClear + 4, 0xffffffff);
  } else {
    write(kPmcIntrEn, 0);
    write(kPmcIntrEn + 4, 0);
    (void)read(kPmcIntrEn);
  }
  armed_ = false;
}

void NvTegraGpuUnits::mc_arm() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return;
  if (pascal()) {
    write(kPmcIntrEnSet, allowed_[0]);
    write(kPmcIntrEnSet + 4, allowed_[1]);
  } else {
    write(kPmcIntrEn, 1);
    write(kPmcIntrEn + 4, 1);
    (void)read(kPmcIntrEn);
  }
  armed_ = true;
}

uint32_t NvTegraGpuUnits::mc_pending(uint32_t leaf) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_ || leaf >= kGpuMcLeaves) [[unlikely]] return 0;
  return read(kPmcIntr + 4 * leaf);
}

// --- privring

void NvTegraGpuUnits::privring_start() {
  if (pascal()) {
    // MaxwellPascal.md 7.3, GP10B: ring master SLCG on, enumerate and start, the SYS decode configuration read back, the PRI timeout.
    write(kRingMasterCg1, 0);
    write(kRingCommand, kRingCommandEnumerateAndStart);
    write(kSysDecodeConfig, kSysDecodeConfigValue);
    (void)read(kSysDecodeConfig);
    write(kTimerPriTimeout, kTimerPriTimeoutValue);
    return;
  }
  // Tegra.md 7.8 (GK20A, also GM20B): the GPC2CLK bypass divider cleared, the PRIV_RING unit pulsed through PMC_ENABLE (each write read back and
  // followed by 20 µs, MaxwellPascal.md 6 and 7.3 step 2), enumerate and start, then the three ring clock timeouts raised to 0x800.
  mask(kGpc2clkOut, kGpc2clkOutBypassDivider, 0);
  mask(kPmcEnable, kPmcEnablePrivRing, 0);
  (void)read(kPmcEnable);
  config_.time->delay_us(kRingResetDelayUs);
  mask(kPmcEnable, 0, kPmcEnablePrivRing);
  (void)read(kPmcEnable);
  config_.time->delay_us(kRingResetDelayUs);
  write(kRingCommand, kRingCommandEnumerateAndStart);
  write(kSysDecodeConfig, kSysDecodeConfigValue);
  (void)read(kSysDecodeConfig);
  write(kSysMasterConfig15, kRingClockTimeout);
  write(kGpcMasterConfig0a, kRingClockTimeout);
  write(kFbpMasterConfig8, kRingClockTimeout);
}

int NvTegraGpuUnits::privring_init() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEperm;
  privring_start();
  // The enumeration must be done before ENUM_LTC and the station counts are read (ltc_init, the interrupt): wait for the command to finish.
  if (!config_.bar0->poll32(kRingCommand, kRingCommandMask, 0, *config_.time, kTwoSecondsUs, kRingAckIntervalUs)) [[unlikely]] return E::kEtimedout;
  return 0;
}

void NvTegraGpuUnits::log_stations(NvTegraPrivringStation station, uint32_t base, uint32_t bits, uint32_t count) {
  // Only the stations the ring enumerated; `bits` has one bit per station from bit 0.
  if (count < 32) bits &= (1u << count) - 1;
  while (bits != 0) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(bits));
    bits &= bits - 1;
    const uint32_t at = base + i * kStationStride;
    NvTegraPrivringError& e = errors_[error_next_];
    e.address = read(at);
    e.data = read(at + 4);
    e.status = read(at + 8);
    e.station = station;
    e.index = static_cast<uint8_t>(i);
    error_next_ = (error_next_ + 1) % kGpuPrivringErrorLog;
    error_count_ += error_count_ < kGpuPrivringErrorLog;
  }
}

int NvTegraGpuUnits::privring_interrupt_locked() {
  ++privring_interrupts_;
  const uint32_t status0 = read(kRingIntrStatus0);
  const uint32_t status1 = read(kRingIntrStatus1);
  // Status 0: bits 15:8 one per HUB station, bits 31:16 one per FBP (ROP) station; status 1: one per GPC station (MaxwellPascal.md 5.4).
  if ((status0 & 0xffffff00u) != 0) {
    log_stations(NvTegraPrivringStation::Hub, kHubStationError, (status0 >> 8) & 0xff, read(kRingEnumHub) & kRingCountMask);
    log_stations(NvTegraPrivringStation::Fbp, kFbpStationError, status0 >> 16, read(kRingEnumFbp) & kRingCountMask);
  }
  if (status1 != 0) log_stations(NvTegraPrivringStation::Gpc, kGpcStationError, status1, read(kRingEnumGpc) & kRingCountMask);
  if (!pascal()) {
    // GK20A, GM20B: a connectivity, disconnect or overflow fault means the ring is down: start it again (Tegra.md 7.8).
    if ((status0 & kRingDown) != 0) {
      ++ring_restarts_;
      privring_start();
      // Bits 5:0 read 0 once no command is pending (MaxwellPascal.md 5.4): let the start command finish, so that the OR below acknowledges
      // instead of turning a pending 4 into the undefined command 6.
      if (!config_.bar0->poll32(kRingCommand, kRingCommandMask, 0, *config_.time, kTwoSecondsUs, kRingAckIntervalUs)) [[unlikely]] return E::kEtimedout;
    }
    mask(kRingCommand, kRingCommandAck, kRingCommandAck);
  } else {
    mask(kRingCommand, kRingCommandMask, kRingCommandAck);
  }
  if (!config_.bar0->poll32(kRingCommand, kRingCommandMask, 0, *config_.time, kTwoSecondsUs, kRingAckIntervalUs)) [[unlikely]] return E::kEtimedout;
  return 0;
}

int NvTegraGpuUnits::privring_interrupt() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEperm;
  return privring_interrupt_locked();
}

// --- ltc

int NvTegraGpuUnits::ltc_init() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEperm;
  ltc_ready_ = false;
  uint32_t count = 0, slices = 0;
  if (gk20a()) {
    // GK104 scheme: the enabled FB partitions (NVE0Kepler.md 7.4 step 4.1).
    const uint32_t parts = read(kFbpCount);
    if (parts > 32) [[unlikely]] return E::kEio;
    const uint64_t present = (uint64_t{1} << parts) - 1;
    count = static_cast<uint32_t>(__builtin_popcountll(~uint64_t{read(kFbpDisableMask)} & present));
    slices = read(kLtcsSlicesGk104) >> 28;
  } else {
    // GM200 scheme (GM20B, GP10B): ENUM_LTC and CBC_PARAM (MaxwellPascal.md 7.5 step 1).
    const uint32_t value = read(kRingEnumLtc);
    if ((value & ~kRingCountMask) != 0) [[unlikely]] return E::kEio;   // a PRI error value, not a count
    count = value;
    slices = read(kLtcsCbcParam) >> 28;
  }
  if (count == 0 || slices == 0) [[unlikely]] return E::kEnodev;
  if (count > kGpuMaxLtcs || slices > kGpuMaxSlices) [[unlikely]] return E::kEio;
  ltc_count_ = count;
  slices_ = slices;
  // The tag base is 0 on every chip: these GPUs have no VRAM, so no compression tag RAM is allocated and compression stays off (status file).
  switch (config_.chip) {
    case NvTegraGpuChip::Gk20a: {
      const bool big_128k = (read(kFbMmuControl) & 1) == 0;
      write(kLtcsLtcCountGk104, count);
      write(kLtcsLtcCount, count);
      write(kLtcsTagBaseGk104, 0);
      mask(kLtcsCtrl, kLtcsCtrl128k, big_128k ? kLtcsCtrl128k : 0);
      break;
    }
    case NvTegraGpuChip::Gm20b:
      write(kLtcsTagBaseGm200, 0);
      break;
    default:   // GP10B (initialize admits nothing else)
      write(kLtcsLtcCountGm107, count);
      write(kLtcsLtcCount, count);
      write(kFbActiveLtcs, count);
      if (config_.stream_id != kGpuStreamIdNone) write(kLtcStreamId, (config_.stream_id & 0xff) << 2);
      break;
  }
  ltc_ready_ = true;
  return 0;
}

void NvTegraGpuUnits::ltc_slice_interrupt(uint32_t ltc, uint32_t slice) {
  const uint32_t at = gk20a() ? kLtsIntrGk104 + ltc * kLtcStride + slice * kLtsStrideGk104 : kLtsIntrGm107 + ltc * kLtcStride + slice * kLtsStrideGm107;
  const uint32_t value = read(at);
  ltc_causes_ |= value & kLtsCauseMask;
  write(at, value);   // write the value back to clear
}

uint32_t NvTegraGpuUnits::ltc_interrupt_locked() {
  ++ltc_interrupts_;
  uint32_t pending = read(pascal() ? kPmcIntrLtcPascal : kPmcIntrLtc);
  const uint32_t before = ltc_causes_;
  ltc_causes_ = 0;
  while (pending != 0) {
    const uint32_t c = static_cast<uint32_t>(__builtin_ctz(pending));
    pending &= pending - 1;
    if (c >= ltc_count_) {
      ++ltc_spurious_;
      continue;
    }
    for (uint32_t s = 0; s < slices_; ++s) ltc_slice_interrupt(c, s);
  }
  const uint32_t now = ltc_causes_;
  ltc_causes_ = before | now;
  return now;
}

uint32_t NvTegraGpuUnits::ltc_interrupt() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_ || !ltc_ready_) [[unlikely]] return 0;
  return ltc_interrupt_locked();
}

int NvTegraGpuUnits::l2_op(uint32_t offset) {
  kernel::ScopedMutex guard(mutex_);
  if (!ltc_ready_) [[unlikely]] return E::kEperm;
  write(offset, 1);
  if (!config_.bar0->poll32(offset, kL2Busy, 0, *config_.time, kTwoSecondsUs, kL2PollIntervalUs)) [[unlikely]] return E::kEtimedout;
  return 0;
}

int NvTegraGpuUnits::l2_flush() { return l2_op(kL2Flush); }
int NvTegraGpuUnits::l2_invalidate() { return l2_op(kL2Invalidate); }

int NvTegraGpuUnits::zbc_color(uint32_t index, ArrayView<const uint32_t> color) {
  kernel::ScopedMutex guard(mutex_);
  if (!ltc_ready_) [[unlikely]] return E::kEperm;
  if (index >= kGpuZbcEntries || color.size() != 4) [[unlikely]] return E::kEinval;
  const uint32_t base = gk20a() ? kZbcColorGk104 : kZbcColorGm107;
  mask(gk20a() ? kZbcIndexGk104 : kZbcIndexGm107, kZbcIndexMask, index);
  uint32_t at = base;
  for (uint32_t word : color) {
    write(at, word);
    at += 4;
  }
  return 0;
}

int NvTegraGpuUnits::zbc_depth(uint32_t index, uint32_t depth) {
  kernel::ScopedMutex guard(mutex_);
  if (!ltc_ready_) [[unlikely]] return E::kEperm;
  if (index >= kGpuZbcEntries) [[unlikely]] return E::kEinval;
  mask(gk20a() ? kZbcIndexGk104 : kZbcIndexGm107, kZbcIndexMask, index);
  write(gk20a() ? kZbcDepthGk104 : kZbcDepthGm107, depth);
  return 0;
}

int NvTegraGpuUnits::zbc_stencil(uint32_t index, uint32_t stencil) {
  kernel::ScopedMutex guard(mutex_);
  if (!ltc_ready_) [[unlikely]] return E::kEperm;
  if (!pascal()) [[unlikely]] return E::kEnodev;
  if (index >= kGpuZbcEntries) [[unlikely]] return E::kEinval;
  mask(kZbcIndexGm107, kZbcIndexMask, index);
  write(kZbcStencilGp102, stencil);
  return 0;
}

// --- interrupts

uint32_t NvTegraGpuUnits::service_locked(uint32_t pending) {
  uint32_t handled = 0;
  if ((pending & kGpuMcIntrPrivring) != 0) {
    (void)privring_interrupt_locked();   // a timed-out acknowledge leaves the bit pending: the next interrupt tries again
    handled |= kGpuMcIntrPrivring;
  }
  if ((pending & kGpuMcIntrLtc) != 0 && ltc_ready_) {
    (void)ltc_interrupt_locked();
    handled |= kGpuMcIntrLtc;
  }
  return handled;
}

uint32_t NvTegraGpuUnits::service(uint32_t pending) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return 0;
  return service_locked(pending);
}

}  // namespace hardware::nv_tegra
