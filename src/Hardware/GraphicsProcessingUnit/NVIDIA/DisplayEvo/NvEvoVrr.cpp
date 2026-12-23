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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoVrr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCapClasses.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsEvo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsNvd.hpp"

namespace hardware::nv_evo {
namespace {

using Field = driver::RegisterField;
constexpr uint32_t kField15 = 0x7fffu, kField16 = 0xffffu;

namespace e = evo::c947d;
namespace n3 = nvd::cc37d;
namespace n8 = nvd::cc87d;
namespace n9 = nvd::cc97d;

// The EVO classes with STALL_LOCK agree on it (Methods.md 947d, 957d, 977d, 987d).
static_assert(evo::c957d::HeadSetStallLock::offset(3) == e::HeadSetStallLock::offset(3) &&
              evo::c977d::HeadSetStallLock::offset(1) == e::HeadSetStallLock::offset(1) &&
              evo::c987d::HeadSetStallLock::offset(2) == e::HeadSetStallLock::offset(2) && e::HeadSetStallLock::offset(1) == 0x868u);
static_assert(evo::c987d::HeadSetStallLock::kLockPin.shift == 2 && evo::c987d::HeadSetStallLock::kUnstallMode.shift == 7);
// NVDisplay: the fields are the c37d ones in every class; only the head stride changes (0x800 from c97d).
static_assert(nvd::cca7d::HeadSetStallLock::offset(1) == 0x2834u && nvd::cca7d::HeadSetStallLock::kTepolarity.shift == 14 &&
              nvd::cca7d::HeadSetStallLock::kUnstallMode.shift == 12 && nvd::cca7d::HeadSetStallLock::kLockPin.shift == 4);
static_assert(nvd::cc57d::HeadSetDisplayRate::offset(1) == 0x25a8u && nvd::cca7d::HeadSetDisplayRate::offset(1) == 0x29a8u &&
              nvd::cca7d::HeadSetDisplayRate::kMinRefreshInterval.shift == 4 && nvd::cca7d::HeadSetDisplayRate::kMinRefreshInterval.bits == 22);
static_assert(nvd::cc57d::HeadSetMinFrameIdle::offset(1) == 0x2618u && nvd::cca7d::HeadSetMinFrameIdle::offset(1) == 0x2a18u &&
              nvd::cca7d::HeadSetMinFrameIdle::kTrailingRasterLines.shift == 16);
static_assert(n8::HeadSetRasterSizeFraction::offset(1) == 0x27ccu && n9::HeadSetRasterSizeFraction::offset(1) == 0x2bccu &&
              n8::HeadSetRasterSize::offset(1) == 0x2464u && n9::HeadSetRasterSize::offset(1) == 0x2864u);
static_assert(n8::HeadSetInfoframeCtrl::offset(1) == 0x27a4u && n8::HeadSetInfoframeHeader::offset(0) == 0x23a8u &&
              n8::HeadSetInfoframeData0::offset(0) == 0x23acu && n8::HeadSetInfoframeData7::offset(0) == 0x23c8u &&
              n9::HeadSetInfoframeData7::offset(1) == 0x2bc8u);
static_assert(n8::HeadSetInfoframeCtrl::kModeEmpOthers == 3 && n8::HeadSetInfoframeCtrl::kLocationVsync == 0 &&
              n9::HeadSetInfoframeCtrl::kModeEmpOthers == 2 && n9::HeadSetInfoframeCtrl::kLocationVsync == 1 &&
              nvd::cca7d::HeadSetInfoframeCtrl::kModeEmpOthers == 2 && n9::HeadSetInfoframeCtrl::kFrequency.shift == 12 &&
              n9::HeadSetInfoframeCtrl::kMtdStateCtrl.shift == 14);
static_assert(nvd::cc57a::Update::kReleaseElv.shift == 0 && nvd::cca7a::Update::offset() == 0x200u);

bool evo_stall(const NvEvoChip& chip) {
  const uint16_t c = chip.classes.core;
  return c == 0x947d || c == 0x957d || c == 0x977d || c == 0x987d;
}
bool is_nvd_chip(const NvEvoChip& chip) { return chip.family == NvEvoFamily::NvDisplay && chip.head_layout >= NvEvoHeadLayout::Lc37d; }
uint32_t nvd_stride(const NvEvoChip& chip) { return chip.classes.core >= 0xc97d ? 0x800u : 0x400u; }
// c87d on: the head infoframe methods and the media-VRR raster (clc87d.h).
bool media_class(const NvEvoChip& chip) { return is_nvd_chip(chip) && chip.classes.core >= 0xc87d; }

[[nodiscard]] NvEvoStatus head_ok(const NvEvoChip& chip, uint32_t head) {
  return head < nv_evo_head_method_count(chip.head_layout) ? NvEvoStatus::Ok : NvEvoStatus::BadArgument;
}

constexpr bool all_ones(uint32_t v) { return v == 0xffffffffu; }

}  // namespace

// ---- Mode rules ----

NvEvoStatus nv_evo_vrr_gsync_raster(NvEvoRaster& r) {
  if (r.v_active + 2u > kField16 || r.v_blanks + 2u > kField16) [[unlikely]] return NvEvoStatus::BadArgument;
  r.v_active += 2;
  r.v_blanks += 2;
  r.v_blanke += 2;
  return NvEvoStatus::Ok;
}

NvEvoMinFrameIdle nv_evo_min_frame_idle(const NvEvoRaster& r, uint32_t out_height, int32_t y_adjust) {
  const NvEvoMinFrameIdle fallback;
  if (r.v_blanks < r.v_blanke) [[unlikely]] return fallback;
  const uint32_t active = r.v_blanks - r.v_blanke;
  if (out_height > active) [[unlikely]] return fallback;
  int64_t leading = int64_t(r.v_blanke) + (active - out_height) / 2 + y_adjust + 1;
  leading = leading < 2 ? 2 : leading;
  const int64_t trailing = int64_t(r.v_active) - leading - out_height;
  if (trailing < 0 || leading > kField15 || trailing > kField15) [[unlikely]] return fallback;
  NvEvoMinFrameIdle idle;
  idle.leading = static_cast<uint32_t>(leading);
  idle.trailing = static_cast<uint32_t>(trailing);
  return idle;
}

NvEvoStatus nv_evo_vrr_max_vblank_extension(const NvEvoRaster& r, uint64_t min_refresh_mhz, uint32_t& lines) {
  if (r.clock_khz == 0 || r.h_active == 0 || r.v_active == 0 || min_refresh_mhz == 0) [[unlikely]] return NvEvoStatus::BadArgument;
  // Lines in the longest frame: pixel clock / (minimum refresh * htotal); the excess over the mode's total is the extension.
  const uint64_t longest = uint64_t(r.clock_khz) * 1000u * 1000u / (min_refresh_mhz * r.h_active);
  const uint64_t ext = longest > r.v_active ? longest - r.v_active : 0u;
  lines = ext > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(ext);
  return NvEvoStatus::Ok;
}

// ---- Methods ----

NvEvoStatus nv_evo_lock_pin_code(NvEvoFamily family, NvEvoLockPin pin, uint32_t& code) {
  const bool is_nvd = family == NvEvoFamily::NvDisplay;
  if (!is_nvd && family != NvEvoFamily::Evo2) [[unlikely]] return NvEvoStatus::Unsupported;
  switch (pin.kind) {
    case NvEvoLockPinKind::None: code = is_nvd ? 0u : e::HeadSetStallLock::kLockPinUnspecified; return NvEvoStatus::Ok;
    case NvEvoLockPinKind::Pin:
      if (pin.index > 0xf) [[unlikely]] return NvEvoStatus::BadArgument;
      code = is_nvd ? 1u + pin.index : pin.index;
      return NvEvoStatus::Ok;
    case NvEvoLockPinKind::InternalFlip:
      if (pin.index > (is_nvd ? 3u : 1u)) [[unlikely]] return NvEvoStatus::BadArgument;
      code = (is_nvd ? 0x14u : 0x1eu) + pin.index;
      return NvEvoStatus::Ok;
    case NvEvoLockPinKind::InternalScan:
      if (pin.index > (is_nvd ? 7u : 3u)) [[unlikely]] return NvEvoStatus::BadArgument;
      code = 0x18u + pin.index;
      return NvEvoStatus::Ok;
  }
  return NvEvoStatus::BadArgument;
}

NvEvoStatus nv_evo_stall_lock(const NvEvoChip& chip, uint32_t head, const NvEvoStallLock& lock, NvEvoMethodList& out) {
  const bool evo = evo_stall(chip);
  if (!evo && !is_nvd_chip(chip)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  uint32_t pin = 0;
  if (const NvEvoStatus s = nv_evo_lock_pin_code(chip.family, lock.pin, pin); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (evo) {
    using S = e::HeadSetStallLock;
    if (lock.te_negative) [[unlikely]] return NvEvoStatus::BadArgument;
    const uint32_t word = S::kEnable.place(lock.enable) | S::kMode.place(lock.one_shot ? S::kModeOneShot : S::kModeContinuous) |
                          S::kLockPin.place(pin) | S::kUnstallMode.place(lock.line_lock ? S::kUnstallModeLineLock : S::kUnstallModeCrashLock);
    return out.add(S::offset(head), word);
  }
  using S = n3::HeadSetStallLock;
  const uint32_t word = S::kEnable.place(lock.enable) | S::kMode.place(lock.one_shot ? S::kModeOneShot : S::kModeContinuous) |
                        S::kLockPin.place(pin) | S::kUnstallMode.place(lock.line_lock ? S::kUnstallModeLineLock : S::kUnstallModeCrashLock) |
                        S::kTepolarity.place(lock.te_negative ? S::kTepolarityNegativeTrue : S::kTepolarityPositiveTrue);
  return out.add(S::offset(0) + head * nvd_stride(chip), word);
}

NvEvoStatus nv_evo_display_rate(const NvEvoChip& chip, uint32_t head, bool vrr, uint64_t min_refresh_mhz, NvEvoMethodList& out) {
  if (!is_nvd_chip(chip)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  using D = n3::HeadSetDisplayRate;
  uint32_t word = D::kRunMode.place(D::kRunModeContinuous);
  if (vrr) {
    const uint64_t max = D::kMinRefreshInterval.mask() >> D::kMinRefreshInterval.shift;
    uint64_t interval = min_refresh_mhz != 0 ? 1'000'000'000u / min_refresh_mhz : 0u;
    interval = interval > max ? max : interval;
    word = D::kRunMode.place(D::kRunModeOneShot) | D::kMinRefreshInterval.place(static_cast<uint32_t>(interval)) |
           D::kMinRefresh.place(interval != 0 ? D::kMinRefreshEnable : D::kMinRefreshDisable);
  }
  return out.add(D::offset(0) + head * nvd_stride(chip), word);
}

NvEvoStatus nv_evo_min_frame_idle_method(const NvEvoChip& chip, uint32_t head, const NvEvoMinFrameIdle& idle, NvEvoMethodList& out) {
  if (!is_nvd_chip(chip)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (idle.leading > kField15 || idle.trailing > kField15) [[unlikely]] return NvEvoStatus::BadArgument;
  using M = n3::HeadSetMinFrameIdle;
  return out.add(M::offset(0) + head * nvd_stride(chip), M::kLeadingRasterLines.place(idle.leading) | M::kTrailingRasterLines.place(idle.trailing));
}

NvEvoStatus nv_evo_vrr_head(const NvEvoChip& chip, uint32_t head, const NvEvoVrrHead& state, NvEvoMethodList& out) {
  NvEvoStallLock lock;
  lock.enable = state.active;
  if (evo_stall(chip)) {
    // 12.19.5: enable one shot, UNSPECIFIED, line lock; disable ENABLE = 0. The rest of G-SYNC on EVO is RM's.
    lock.one_shot = state.active;
    lock.line_lock = state.active;
    return nv_evo_stall_lock(chip, head, lock, out);
  }
  if (!is_nvd_chip(chip)) [[unlikely]] return NvEvoStatus::Unsupported;
  lock.one_shot = state.active;
  lock.pin = state.active ? state.frame_lock_pin : NvEvoLockPin{};
  lock.line_lock = !state.frame_lock_crash;
  if (const NvEvoStatus s = nv_evo_stall_lock(chip, head, lock, out); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return nv_evo_display_rate(chip, head, state.active, state.min_refresh_mhz, out);
}

NvEvoStatus nv_evo_vrr_media_raster(const NvEvoChip& chip, uint32_t head, uint32_t width, uint32_t vtotal, uint32_t fraction, NvEvoMethodList& out) {
  if (!media_class(chip)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (width == 0 || width > kField15 || vtotal == 0 || fraction > kField16) [[unlikely]] return NvEvoStatus::BadArgument;
  if (vtotal > kField15) {
    vtotal = kField15;
    fraction = 0;
  }
  using R = n8::HeadSetRasterSize;
  const uint32_t h = head * nvd_stride(chip);
  if (const NvEvoStatus s = out.add(R::offset(0) + h, R::kWidth.place(width) | R::kHeight.place(vtotal)); s != NvEvoStatus::Ok) [[unlikely]] {
    return s;
  }
  return out.add(n8::HeadSetRasterSizeFraction::offset(0) + h, n8::HeadSetRasterSizeFraction::kHeight.place(fraction));
}

NvEvoStatus nv_evo_vrr_cursor_release(const NvEvoChip& chip, NvEvoPioMethod& out) {
  const uint16_t c = chip.classes.cursor;
  // c57a, c67a, ca7a and later carry RELEASE_ELV in the cursor UPDATE; c37a has it too but nvkms does not use it; c87a and c97a lack it.
  const bool ok = is_nvd_chip(chip) && c >= 0xc57a && c != 0xc87a && c != 0xc97a;
  if (!ok) [[unlikely]] return NvEvoStatus::Unsupported;
  out.offset = nvd::cc57a::Update::offset();
  out.data = nvd::cc57a::Update::kReleaseElv.place(nvd::cc57a::Update::kReleaseElvTrue);
  return NvEvoStatus::Ok;
}

// ---- Adaptive-Sync ----

NvEvoStatus nv_evo_adaptive_sync_sdp(const NvEvoAdaptiveSyncSdp& sdp, ByteView out) {
  if (out.size() < kNvEvoAsSdpBytes || sdp.min_vtotal > kField16 || sdp.target_refresh > 0x3ffu) [[unlikely]] return NvEvoStatus::BadArgument;
  out.first(kNvEvoAsSdpBytes).fill(0);
  out[0] = 0x00;   // HB0 SDP ID
  out[1] = 0x22;   // HB1 type: Adaptive-Sync
  out[2] = 0x02;   // HB2 version
  out[3] = 0x09;   // HB3 length
  out[4] = static_cast<uint8_t>(static_cast<uint32_t>(sdp.mode) | uint32_t(sdp.disable_sync_in_replay) << 2 | uint32_t(sdp.rfb_update) << 3);
  out[5] = static_cast<uint8_t>(sdp.min_vtotal);
  out[6] = static_cast<uint8_t>(sdp.min_vtotal >> 8);
  out[7] = static_cast<uint8_t>(sdp.target_refresh);
  out[8] = static_cast<uint8_t>((sdp.target_refresh >> 8 & 0x03u) | uint32_t(sdp.target_divider) << 5);
  return NvEvoStatus::Ok;
}

bool nv_evo_has_adaptive_sync_sdp(const NvEvoChip& chip) {
  const uint16_t c = chip.classes.core;
  return c == 0xc77d || c == 0xc97d || c == 0xca7d;
}

NvEvoStatus nv_evo_vrr_msa_ignore(IDpcdAux& aux, bool ignore) {
  uint8_t value = 0;
  if (!aux.dpcd_read(Dpcd::kDownspreadCtrl, ByteView(&value, 1))) [[unlikely]] return NvEvoStatus::NoDevice;
  const uint8_t next = static_cast<uint8_t>((value & 0x7fu) | uint32_t(ignore) << 7);
  if (next == value) return NvEvoStatus::Ok;
  if (!aux.dpcd_write(Dpcd::kDownspreadCtrl, ConstByteView(&next, 1))) [[unlikely]] return NvEvoStatus::NoDevice;
  return NvEvoStatus::Ok;
}

// ---- VTEM ----

NvEvoStatus nv_evo_vtem(const NvEvoVtem& v, ByteView data) {
  if (data.size() < kNvEvoVtemDataBytes || v.base_refresh > 0x3ffu) [[unlikely]] return NvEvoStatus::BadArgument;
  data.first(kNvEvoVtemDataBytes).fill(0);
  // DB0 = PB1: bit 1 sync, 2 VFR, 6 end (disabling), 7 new.
  data[0] = static_cast<uint8_t>(uint32_t(v.sync) << 1 | uint32_t(v.vfr) << 2 | uint32_t(!v.enable) << 6 | 1u << 7);
  data[2] = 1;                         // PB3 organisation ID
  data[4] = 1;                         // PB5 data set tag (PB4 is the high byte)
  data[6] = v.enable ? 4 : 0;          // PB7 data set length (PB6 the high byte)
  // Metadata byte n is DB(7 + n).
  data[7] = static_cast<uint8_t>(v.qms ? (uint32_t(v.enable) << 1 | uint32_t(v.enable) << 2) : uint32_t(v.enable));
  if (v.it_timing) {
    data[8] = v.base_vfront;
    data[9] = static_cast<uint8_t>((v.base_refresh >> 8 & 0x03u) | uint32_t(v.hdmi21_rb) << 2);
    data[10] = static_cast<uint8_t>(v.base_refresh);
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_vtem_methods(const NvEvoChip& chip, uint32_t head, bool enable, ConstByteView data, NvEvoMethodList& out) {
  if (!media_class(chip)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (data.size() != kNvEvoVtemDataBytes) [[unlikely]] return NvEvoStatus::BadArgument;
  const bool c87 = chip.classes.core == 0xc87d;
  using C8 = n8::HeadSetInfoframeCtrl;
  using C9 = n9::HeadSetInfoframeCtrl;
  const uint32_t mode = c87 ? C8::kModeEmpOthers : C9::kModeEmpOthers;
  const uint32_t vsync = c87 ? C8::kLocationVsync : C9::kLocationVsync;
  const uint32_t ctrl = C9::kMode.place(mode) | C9::kLocation.place(vsync) |
                        C9::kFrequency.place(enable ? C9::kFrequencyEveryFrame : C9::kFrequencyOnce) | C9::kMtdStateCtrl.place(C9::kMtdStateCtrlActive);
  static_assert(C8::kMode.shift == C9::kMode.shift && C8::kLocation.shift == C9::kLocation.shift && C8::kFrequency.shift == C9::kFrequency.shift);
  const uint32_t h = head * nvd_stride(chip);
  if (const NvEvoStatus s = out.add(n8::HeadSetInfoframeCtrl::offset(0) + h, ctrl); s != NvEvoStatus::Ok) [[unlikely]] return s;
  // HB0 extended metadata packet, HB1 first and last packet, HB2 sequence index 0.
  if (const NvEvoStatus s = out.add(n8::HeadSetInfoframeHeader::offset(0) + h, 0x7fu | 0xc0u << 8); s != NvEvoStatus::Ok) [[unlikely]] return s;
  for (uint32_t w = 0; w < kNvEvoVtemDataBytes / 4; ++w) {
    const ConstByteView b = data.subview(w * 4u, 4);
    const uint32_t word = uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
    if (const NvEvoStatus s = out.add(n8::HeadSetInfoframeData0::offset(0) + h + w * 4u, word); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  return NvEvoStatus::Ok;
}

// ---- SF packet slots ----

NvEvoVrrPackets::NvEvoVrrPackets(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip)
    : bar0_(bar0), time_(time), chip_(chip) {}

NvEvoStatus NvEvoVrrPackets::adaptive_sync(uint32_t head, ConstByteView packet) {
  const uint16_t core = chip_.classes.core;
  const bool shared = core == 0xc77d, generic = core == 0xc97d || core == 0xca7d;
  if (!shared && !generic) [[unlikely]] return NvEvoStatus::Unsupported;
  if (const NvEvoStatus s = head_ok(chip_, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!packet.empty() && packet.size() != kNvEvoAsSdpBytes) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t sf = kSfBase + head * kSfStride;
  // The packet as 36 bytes: HB0 to HB3, DB0 to DB8, zeros.
  uint8_t bytes[36] = {};
  if (!packet.empty()) (void)ByteView(bytes, sizeof(bytes)).copy_from(packet);
  auto word = [&](uint32_t w) {
    return uint32_t(bytes[w * 4]) | uint32_t(bytes[w * 4 + 1]) << 8 | uint32_t(bytes[w * 4 + 2]) << 16 | uint32_t(bytes[w * 4 + 3]) << 24;
  };

  if (shared) {
    using C = caps::cc771::SfSharedGenericCtrl;
    const uint32_t ctrl = sf + C::offset(0, kAd102SdpSlot);
    bar0_.clear_bits32(ctrl, C::kEnable.mask());
    if (packet.empty()) return NvEvoStatus::Ok;
    bar0_.write32(sf + caps::cc771::SfSharedGenericInfoframeHeader::offset(0, kAd102SdpSlot), word(0));
    for (uint32_t k = 0; k < 8; ++k) {
      bar0_.write32(sf + caps::cc771::SfSharedGenericInfoframeSubpack0::offset(0, kAd102SdpSlot) + k * 4u, word(1 + k));
    }
    bar0_.write32(ctrl, C::kEnable.place(C::kEnableYes) | C::kLoc.place(C::kLocVsync));   // every frame (SINGLE no), no HW checksum
    return NvEvoStatus::Ok;
  }

  using G = caps::cca71::SfGenericInfoframeCtrl;
  const uint32_t ctrl = sf + G::offset(0, kGb202SdpSlot);
  bar0_.clear_bits32(ctrl, G::kEnable.mask());
  uint32_t last = 0;
  if (!bar0_.poll32(ctrl, G::kBusy.mask(), 0, time_, kBusyTimeoutUs, kPollUs, &last)) [[unlikely]] {
    return all_ones(last) ? NvEvoStatus::DeviceLost : NvEvoStatus::Timeout;
  }
  if (packet.empty()) return NvEvoStatus::Ok;
  bar0_.set_bits32(ctrl, G::kSent.mask());   // clears the sent status
  bar0_.write32(sf + caps::cca71::SfGenericInfoframeDataCtrl::offset(0), kGb202SdpSlot);
  for (uint32_t k = 0; k < 9; ++k) bar0_.write32(sf + caps::cca71::SfGenericInfoframeData::offset(0), word(k));
  bar0_.write32(sf + caps::cca71::SfGenericInfoframeConfig::offset(0, kGb202SdpSlot), 0);
  bar0_.write32(ctrl, G::kEnable.place(G::kEnableYes) | G::kRunMode.place(G::kRunModeAlways) | G::kLoc.place(G::kLocVsync) |
                          G::kOffset.place(kGb202SdpSlot));
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
