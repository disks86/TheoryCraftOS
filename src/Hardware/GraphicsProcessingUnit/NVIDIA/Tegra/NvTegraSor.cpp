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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSor.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHdcpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;
using driver::ResourceStatus;
using namespace sor_reg;

namespace ss1 = SOR_SUPER_STATE1_;
namespace st1 = SOR_STATE1_;
namespace hs0 = SOR_HEAD_STATE0_;
namespace cc = SOR_CLK_CNTRL_;
namespace pwr = SOR_PWR_;
namespace tst = SOR_TEST_;
namespace pll0 = SOR_PLL0_;
namespace pll1 = SOR_PLL1_;
namespace pll2 = SOR_PLL2_;
namespace pll3 = SOR_PLL3_;
namespace cstm = SOR_CSTM_;
namespace crca = SOR_CRCA_;
namespace seq = SOR_SEQ_CTL_;
namespace lseq = SOR_LANE_SEQ_CTL_;
namespace inst = SOR_SEQ_INST_;
namespace pwmd = SOR_PWM_DIV_;
namespace pwmc = SOR_PWM_CTL_;
namespace lctl = SOR_DP_LINKCTL0_;
namespace pad = SOR_DP_PADCTL0_;
namespace pad2 = SOR_DP_PADCTL2_;
namespace spare = SOR_DP_SPARE0_;
namespace tpg = SOR_DP_TPG_;
namespace ifc = SOR_HDMI_AVI_INFOFRAME_CTRL_;
namespace acrl = SOR_HDMI_ACR_0320_SUBPACK_LOW_;
namespace acrh = SOR_HDMI_ACR_0320_SUBPACK_HIGH_;
namespace hctl = SOR_HDMI_CTRL_;
namespace hsp = SOR_HDMI_SPARE_;
namespace rc = SOR_REFCLK_;
namespace inc = SOR_INPUT_CONTROL_;
namespace ac = SOR_AUDIO_CNTRL_;
namespace asp = SOR_AUDIO_SPARE_;
namespace scr = SOR_AUDIO_HDA_CODEC_SCRATCH0_;
namespace pres = SOR_AUDIO_HDA_PRESENSE_;
namespace ints = SOR_INT_STATUS_;
namespace an = SOR_HDMI_AUDIO_N_;
namespace h2 = SOR_HDMI2_CTRL_;

constexpr NvTegraSorChip kChips[] = {
    {NvTegraSoc::Tegra124, false, true, false, true, false, false, false, {2, 1, 0, 3}, {0, 1, 2, 3, 4}},
    {NvTegraSoc::Tegra132, false, true, false, true, false, false, false, {2, 1, 0, 3}, {0, 1, 2, 3, 4}},
    {NvTegraSoc::Tegra210, false, false, false, true, false, false, false, {0, 1, 2, 3}, {2, 1, 0, 3, 4}},
    {NvTegraSoc::Tegra210, true, false, true, true, true, true, false, {0, 1, 2, 3}, {2, 1, 0, 3, 4}},
    {NvTegraSoc::Tegra186, false, false, true, true, true, true, true, {2, 1, 0, 3}, {0, 1, 2, 3, 4}},
    {NvTegraSoc::Tegra194, false, false, true, true, true, true, true, {2, 1, 0, 3}, {2, 1, 0, 3, 4}},
};

// The NVAL and AVAL registers in the order of sor_audio_pairs (12.11 audio step 7).
constexpr uint32_t kNval[kSorAudioPairs] = {SOR_AUDIO_NVAL_0320, SOR_AUDIO_NVAL_0441, SOR_AUDIO_NVAL_0882, SOR_AUDIO_NVAL_1764,
                                           SOR_AUDIO_NVAL_0480, SOR_AUDIO_NVAL_0960, SOR_AUDIO_NVAL_1920};
constexpr uint32_t kAval[kSorAudioPairs] = {SOR_AUDIO_AVAL_0320, SOR_AUDIO_AVAL_0441, SOR_AUDIO_AVAL_0882, SOR_AUDIO_AVAL_1764,
                                           SOR_AUDIO_AVAL_0480, SOR_AUDIO_AVAL_0960, SOR_AUDIO_AVAL_1920};

constexpr const char* kSupplies[2] = {"avdd-io-hdmi-dp", "vdd-hdmi-dp-pll"};
constexpr uint32_t kPdTxdAll = pad::SOR_DP_PADCTL_PD_TXD_0 | pad::SOR_DP_PADCTL_PD_TXD_1 | pad::SOR_DP_PADCTL_PD_TXD_2 | pad::SOR_DP_PADCTL_PD_TXD_3;
constexpr uint32_t kCmTxdAll = pad::SOR_DP_PADCTL_CM_TXD_0 | pad::SOR_DP_PADCTL_CM_TXD_1 | pad::SOR_DP_PADCTL_CM_TXD_2 | pad::SOR_DP_PADCTL_CM_TXD_3;
constexpr uint32_t kInfoframeOff = ifc::INFOFRAME_CTRL_SINGLE | ifc::INFOFRAME_CTRL_OTHER | ifc::INFOFRAME_CTRL_ENABLE;
constexpr uint32_t kProtocolTmds = st1::SOR_STATE_ASY_PROTOCOL_SINGLE_TMDS_A, kProtocolDp = st1::SOR_STATE_ASY_PROTOCOL_DP_A;

// DPCD addresses the document uses (12.11) that Dpcd does not name (DisplayPort 1.4 2.9.3.3).
constexpr uint32_t kDpcdTrainingLane01Set2 = 0x10F, kDpcdAdjustPostCursor2 = 0x20C, kDpcdChannelCodingSet = 0x108;
constexpr uint8_t kEdpAlternateScramblerReset = 0x01;   // EDP_CONFIGURATION_CAP bit 0, and _SET bit 0 (ALTERNATE_SCRAMBLER_RESET_ENABLE)
constexpr uint8_t kScramblingDisable = 0x20;            // TRAINING_PATTERN_SET bit 5

uint32_t base_color_size(uint32_t bpc) {
  namespace col = dc_reg::DC_DISP_DISP_COLOR_CONTROL_;
  switch (bpc) {
    case 6: return col::BASE_COLOR_SIZE_666;
    case 10: return col::BASE_COLOR_SIZE_101010;
    case 12: return col::BASE_COLOR_SIZE_121212;
    default: return col::BASE_COLOR_SIZE_888;
  }
}

uint32_t pack_bytes(const uint8_t (&b)[4]) { return uint32_t{b[0]} | uint32_t{b[1]} << 8 | uint32_t{b[2]} << 16 | uint32_t{b[3]} << 24; }

bool supported_bpc(uint32_t bpc) { return bpc == 6 || bpc == 8 || bpc == 10 || bpc == 12 || bpc == 16; }

}  // namespace

const NvTegraSorChip* sor_chip(NvTegraSoc soc, bool sor1) {
  for (const NvTegraSorChip& chip : kChips) {
    if (chip.soc == soc && chip.sor1 == (sor1 && soc == NvTegraSoc::Tegra210)) return &chip;
  }
  return nullptr;
}

NvTegraSorLayout sor_layout(NvTegraSoc soc) {
  NvTegraSorLayout l;
  switch (soc) {
    case NvTegraSoc::Tegra186:
      l.head_state0 = 0x151;
      l.head_state_stride = 3;
      l.pll0 = 0x163;
      l.pll4 = 0x167;
      l.padctl0 = 0x168;
      l.padctl2 = 0x16a;
      break;
    case NvTegraSoc::Tegra194:
      l.head_state0 = 0x151;
      l.head_state_stride = 4;
      l.pll0 = 0x169;
      l.pll4 = 0x16d;
      l.padctl0 = 0x16e;
      l.padctl2 = 0x16f;
      break;
    default:
      l.head_state0 = SOR_HEAD_STATE0(0);
      l.head_state_stride = SOR_HEAD_STATE1(0) - SOR_HEAD_STATE0(0);
      l.pll0 = SOR_PLL0;
      l.padctl0 = SOR_DP_PADCTL0;
      l.padctl2 = SOR_DP_PADCTL2;
      break;
  }
  l.pll1 = l.pll0 + 1;
  l.pll2 = l.pll0 + 2;
  l.pll3 = l.pll0 + 3;
  return l;
}

NvTegraDcClock sor_dc_clock(uint64_t pixel_hz) {
  NvTegraDcClock clock;
  clock.dc_hz = pixel_hz;
  clock.parent_hz = pixel_hz;
  clock.shift_divider = 0;
  return clock;
}

// --- the SOR

NvTegraSor::~NvTegraSor() {
  if (attached_) detach_interrupt();   // (first, so the line cannot signal work that is stopping)
  work_.stop();
}

bool NvTegraSor::initialize(const Config& config) {
  if (initialized_ || !config.device || !config.soc || !config.registers || !config.time) [[unlikely]] return false;
  const NvTegraSorChip* chip = sor_chip(config.soc->soc, config.sor1);
  if (!chip) [[unlikely]] return false;
  const NvTegraSorLayout layout = sor_layout(config.soc->soc);
  // The aperture must reach the highest word the SOR uses (SOR_HDMI2_CTRL and the moved PLL and pad words).
  uint32_t highest = SOR_HDMI2_CTRL > layout.padctl2 ? SOR_HDMI2_CTRL : layout.padctl2;
  highest = highest > layout.head_state(5, 3) ? highest : layout.head_state(5, 3);
  if (config.registers->length() < uint64_t{highest + 1} * 4) [[unlikely]] return false;
  uint32_t index = config.sor1 ? 1 : 0;
  if (chip->nvdisplay) {
    // nvdisplay: `nvidia,interface` (0-3); Tegra186 has SOR0-1.
    if (!config.index.has_value()) [[unlikely]] return false;
    index = config.index.value();
    if (index > (config.soc->soc == NvTegraSoc::Tegra186 ? 1u : 3u)) [[unlikely]] return false;
  }
  if (config.has_xbar) {
    for (const uint8_t lane : config.xbar) {
      if (lane >= kSorXbarLanes) [[unlikely]] return false;
    }
  }
  config_ = config;
  chip_ = chip;
  layout_ = layout;
  drive_ = sor_drive_tables(config.soc->soc);
  index_ = index;
  for (uint32_t i = 0; i < kSorXbarLanes; ++i) xbar_[i] = config.has_xbar ? config.xbar[i] : chip->xbar[i];
  initialized_ = true;
  // (Where no thread can be started the routine runs from poll(): work_started_ says the routine is set, threaded or not.)
  if (chip->audio) {
    (void)work_.start("tegra-sor", &work_routine, this);
    work_started_ = true;
  }
  (void)status_.assign("off");
  return true;
}

NvTegraSorConnector NvTegraSor::connector() const {
  if (!config_.aux) return config_.panel ? NvTegraSorConnector::Lvds : NvTegraSorConnector::Hdmi;
  return config_.panel ? NvTegraSorConnector::Edp : NvTegraSorConnector::Dp;
}

uint32_t NvTegraSor::read(uint32_t word) { return config_.registers->read32(uint64_t{word} * 4); }

void NvTegraSor::write(uint32_t word, uint32_t value) { config_.registers->write32(uint64_t{word} * 4, value); }

void NvTegraSor::update(uint32_t word, uint32_t mask, uint32_t value) { write(word, (read(word) & ~mask) | (value & mask)); }

bool NvTegraSor::wait_for(uint32_t word, uint32_t mask, uint32_t expected, uint32_t interval_us, uint32_t timeout_us) {
  return config_.registers->poll32(uint64_t{word} * 4, mask, expected, *config_.time, timeout_us, interval_us);
}

void NvTegraSor::fail(const char* step) {
  status_.clear();
  (void)status_.append("sor: ");
  (void)status_.append(step);
}

int NvTegraSor::resource_error(const char* what, StringView name, ResourceStatus status) {
  status_.clear();
  (void)status_.append("sor: ");
  (void)status_.append(what);
  (void)status_.append(" ");
  (void)status_.append(name);
  (void)status_.append(": ");
  (void)status_.append(driver::resource_status_name(status));
  return status == ResourceStatus::Timeout ? E::kEtimedout : E::kEio;
}

// 15.1 init. Unsupported (firmware-owned) counts as done; NotFound for a supply or for "safe"/"dp" means the node does not list it.
int NvTegraSor::start() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (started_) return 0;
  driver::IResourceControl* r = config_.resources;
  if (r) {
    const driver::PlatformDevice& d = *config_.device;
    for (uint32_t i = 0; i < 2; ++i) {
      const ResourceStatus s = r->supply_enable(d, kSupplies[i]);
      if (s == ResourceStatus::Ok) supplies_on_[i] = true;
      if (s == ResourceStatus::Ok || s == ResourceStatus::NotFound || s == ResourceStatus::Unsupported) continue;
      for (uint32_t j = i; j-- > 0;) {
        if (supplies_on_[j]) (void)r->supply_disable(d, kSupplies[j]);
        supplies_on_[j] = false;
      }
      return resource_error("supply", kSupplies[i], s);
    }
    const auto undo_supplies = [&] {
      for (uint32_t j = 2; j-- > 0;) {
        if (supplies_on_[j]) (void)r->supply_disable(d, kSupplies[j]);
        supplies_on_[j] = false;
      }
    };
    ResourceStatus s = r->reset_assert(d, "sor");
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] {
      undo_supplies();
      return resource_error("reset", "sor", s);
    }
    s = r->clock_enable(d, "sor");
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] {
      undo_supplies();
      return resource_error("clock", "sor", s);
    }
    config_.time->delay_us(1000);
    s = r->reset_release(d, "sor");
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] {
      (void)r->clock_disable(d, "sor");
      undo_supplies();
      return resource_error("reset", "sor", s);
    }
    const char* const extra[2] = {"safe", "dp"};
    for (uint32_t i = 0; i < 2; ++i) {
      s = r->clock_enable(d, extra[i]);
      if (s == ResourceStatus::Ok || s == ResourceStatus::Unsupported || s == ResourceStatus::NotFound) continue;
      if (i == 1) (void)r->clock_disable(d, extra[0]);
      (void)r->reset_assert(d, "sor");
      (void)r->clock_disable(d, "sor");
      undo_supplies();
      return resource_error("clock", extra[i], s);
    }
  }
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  started_ = true;
  (void)status_.assign("off");
  return 0;
}

void NvTegraSor::stop() {
  if (enabled()) (void)disable();
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  started_ = false;
  driver::IResourceControl* r = config_.resources;
  if (powered_ && r) runtime_suspend();
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  if (r) {
    const driver::PlatformDevice& d = *config_.device;
    (void)r->clock_disable(d, "dp");
    (void)r->clock_disable(d, "safe");
    for (uint32_t j = 2; j-- > 0;) {
      if (supplies_on_[j]) (void)r->supply_disable(d, kSupplies[j]);
      supplies_on_[j] = false;
    }
  }
  (void)status_.assign("stopped");
}

// 15.1 runtime suspend: reset asserted, 1-2 ms, clock off.
void NvTegraSor::runtime_suspend() {
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  driver::IResourceControl* r = config_.resources;
  if (!r) return;
  const driver::PlatformDevice& d = *config_.device;
  (void)r->reset_assert(d, "sor");
  config_.time->delay_us(1000);
  (void)r->clock_disable(d, "sor");
}

// 15.1 runtime resume: clock on, 1-2 ms, reset released.
int NvTegraSor::runtime_resume() {
  if (powered_) return 0;
  driver::IResourceControl* r = config_.resources;
  if (r) {
    const driver::PlatformDevice& d = *config_.device;
    ResourceStatus s = r->clock_enable(d, "sor");
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] return resource_error("clock", "sor", s);
    config_.time->delay_us(1000);
    s = r->reset_release(d, "sor");
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] {
      (void)r->clock_disable(d, "sor");
      return resource_error("reset", "sor", s);
    }
  }
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  return 0;
}

int NvTegraSor::set_parent(StringView clock, StringView parent) {
  if (!config_.parents) return 0;   // (R7: the firmware's choice stands; recorded in the status file)
  const ResourceStatus s = config_.parents->set_parent(*config_.device, clock, parent);
  if (s == ResourceStatus::Ok || s == ResourceStatus::Unsupported) return 0;
  return resource_error("clock parent", parent, s);
}

// 15.6: the PMC I/O pad of the SOR: HDMI_DP0 + index on nvdisplay, else "hdmi" for the HDMI SOR and "lvds" for the eDP/LVDS one.
int NvTegraSor::io_pad(bool on) {
  if (pad_on_ == on) return 0;
  driver::IResourceControl* r = config_.resources;
  if (r) {
    FixedString<16> name;
    if (chip_->nvdisplay) {
      (void)name.assign("hdmi-dp");
      const char digit[2] = {static_cast<char>('0' + index_), 0};
      (void)name.append(digit);
    } else {
      (void)name.assign(chip_->hdmi ? "hdmi" : "lvds");
    }
    const ResourceStatus s = on ? r->power_on(*config_.device, name.view()) : r->power_off(*config_.device, name.view());
    if (on && s != ResourceStatus::Ok && s != ResourceStatus::Unsupported && s != ResourceStatus::NotFound) [[unlikely]] {
      return resource_error("io pad", name.view(), s);
    }
  }
  pad_on_ = on;
  return 0;
}

int NvTegraSor::hdmi_supply(bool on) {
  driver::IResourceControl* r = config_.resources;
  if (!r || hdmi_supply_on_ == on) return 0;
  if (!on) {
    (void)r->supply_disable(*config_.device, "hdmi");
    hdmi_supply_on_ = false;
    return 0;
  }
  const ResourceStatus s = r->supply_enable(*config_.device, "hdmi");
  if (s == ResourceStatus::Ok) hdmi_supply_on_ = true;
  if (s == ResourceStatus::Ok || s == ResourceStatus::NotFound || s == ResourceStatus::Unsupported) return 0;
  return resource_error("supply", "hdmi", s);
}

// --- 6.3 and 12.11 common sequences

void NvTegraSor::state_update() {
  write(SOR_STATE0, 0);
  write(SOR_STATE0, 1);
  write(SOR_STATE0, 0);
}

void NvTegraSor::super_update() {
  write(SOR_SUPER_STATE0, 0);
  write(SOR_SUPER_STATE0, 1);
  write(SOR_SUPER_STATE0, 0);
}

int NvTegraSor::attach() {
  write(SOR_SUPER_STATE1, read(SOR_SUPER_STATE1) | ss1::SOR_SUPER_STATE_HEAD_MODE_AWAKE | ss1::SOR_SUPER_STATE_MODE_NORMAL);
  super_update();
  write(SOR_SUPER_STATE1, read(SOR_SUPER_STATE1) | ss1::SOR_SUPER_STATE_ATTACHED);
  super_update();
  if (!wait_for(SOR_TEST, tst::SOR_TEST_ATTACHED, tst::SOR_TEST_ATTACHED, 25, kSorSequenceTimeoutUs)) [[unlikely]] {
    fail("attach timed out");
    return E::kEtimedout;
  }
  return 0;
}

int NvTegraSor::wake_up() {
  if (!wait_for(SOR_TEST, tst::SOR_TEST_HEAD_MODE_MASK, tst::SOR_TEST_HEAD_MODE_AWAKE, 25, kSorSequenceTimeoutUs)) [[unlikely]] {
    fail("wake-up timed out");
    return E::kEtimedout;
  }
  return 0;
}

int NvTegraSor::detach() {
  write(SOR_SUPER_STATE1, read(SOR_SUPER_STATE1) & ~ss1::SOR_SUPER_STATE_MODE_NORMAL);
  super_update();
  if (!wait_for(SOR_PWR, pwr::SOR_PWR_MODE_SAFE, pwr::SOR_PWR_MODE_SAFE, 25, kSorSequenceTimeoutUs)) [[unlikely]] {
    fail("safe mode timed out");
    return E::kEtimedout;
  }
  write(SOR_SUPER_STATE1, read(SOR_SUPER_STATE1) & ~ss1::SOR_SUPER_STATE_HEAD_MODE_MASK);
  super_update();
  write(SOR_SUPER_STATE1, read(SOR_SUPER_STATE1) & ~ss1::SOR_SUPER_STATE_ATTACHED);
  super_update();
  if (!wait_for(SOR_TEST, tst::SOR_TEST_ATTACHED, 0, 25, kSorSequenceTimeoutUs)) [[unlikely]] {
    fail("detach timed out");
    return E::kEtimedout;
  }
  return 0;
}

int NvTegraSor::power_up() {
  write(SOR_PWR, read(SOR_PWR) | pwr::SOR_PWR_TRIGGER | pwr::SOR_PWR_NORMAL_STATE_PU);
  if (!wait_for(SOR_PWR, pwr::SOR_PWR_TRIGGER, 0, 25, kSorSequenceTimeoutUs)) [[unlikely]] {
    fail("power up timed out");
    return E::kEtimedout;
  }
  return 0;
}

// 12.11 power down with the tail the reference never reaches (16): the safe clock, PORT_POWERDOWN, the PLL off, the PLL capacitors powered down. The
// tail runs also after a timeout of the power sequence, so the PLL never stays on.
int NvTegraSor::power_down() {
  write(SOR_PWR, (read(SOR_PWR) & ~pwr::SOR_PWR_NORMAL_STATE_PU) | pwr::SOR_PWR_TRIGGER);
  const bool settled = wait_for(SOR_PWR, pwr::SOR_PWR_TRIGGER, 0, 25, kSorSequenceTimeoutUs);
  const int parent = set_parent("sor", "safe");
  write(layout_.pll2, read(layout_.pll2) | pll2::SOR_PLL2_PORT_POWERDOWN);
  config_.time->delay_us(20);
  write(layout_.pll0, read(layout_.pll0) | pll0::SOR_PLL0_VCOPD | pll0::SOR_PLL0_PWR);
  write(layout_.pll2, read(layout_.pll2) | pll2::SOR_PLL2_SEQ_PLLCAPPD | pll2::SOR_PLL2_SEQ_PLLCAPPD_ENFORCE);
  config_.time->delay_us(20);
  if (!settled) [[unlikely]] {
    fail("power down timed out");
    return E::kEtimedout;
  }
  return parent;
}

// 12.11 HDMI step 16 (and DP step 12): SOR_XBAR_POL = 0; channel i takes crossbar value xbar[i] on link 0 and i on link 1.
void NvTegraSor::program_xbar() {
  write(SOR_XBAR_POL, 0);
  uint32_t value = 0;
  for (uint32_t i = 0; i < kSorXbarLanes; ++i) value |= SOR_XBAR_CTRL_::SOR_XBAR_CTRL_LINK0_XSEL(xbar_[i], i) | SOR_XBAR_CTRL_::SOR_XBAR_CTRL_LINK1_XSEL(i, i);
  write(SOR_XBAR_CTRL, value);
}

// 12.11 head timing: HEAD_STATE0 full range RGB, STATE1 (CRC mode, owner, polarities, depth, protocol), HEAD_STATE1..5. (The mode was checked.)
void NvTegraSor::program_head_state(const NvTegraMode& mode, uint32_t bpc, uint32_t protocol) {
  const uint32_t pipe = dc_->pipe();
  update(layout_.head_state(0, pipe), hs0::SOR_HEAD_STATE_RANGECOMPRESS_MASK | hs0::SOR_HEAD_STATE_DYNRANGE_MASK | hs0::SOR_HEAD_STATE_COLORSPACE_MASK,
         hs0::SOR_HEAD_STATE_DYNRANGE_VESA | hs0::SOR_HEAD_STATE_COLORSPACE_RGB);
  uint32_t state = read(SOR_STATE1);
  state &= ~(st1::SOR_STATE_ASY_CRC_MODE_MASK | st1::SOR_STATE_ASY_OWNER_MASK | st1::SOR_STATE_ASY_HSYNCPOL | st1::SOR_STATE_ASY_VSYNCPOL |
             st1::SOR_STATE_ASY_PIXELDEPTH_MASK | st1::SOR_STATE_ASY_PROTOCOL_MASK);
  state |= st1::SOR_STATE_ASY_CRC_MODE_COMPLETE | st1::SOR_STATE_ASY_OWNER(pipe + 1) | sor_pixel_depth(bpc) | protocol;
  if (mode.hsync_negative) state |= st1::SOR_STATE_ASY_HSYNCPOL;
  if (mode.vsync_negative) state |= st1::SOR_STATE_ASY_VSYNCPOL;
  write(SOR_STATE1, state);
  const NvTegraSorHeadTiming t = sor_head_timing(mode).value();
  write(layout_.head_state(1, pipe), t.state1);
  write(layout_.head_state(2, pipe), t.state2);
  write(layout_.head_state(3, pipe), t.state3);
  write(layout_.head_state(4, pipe), t.state4);
  write(layout_.head_state(5, pipe), t.state5);
}

// The lane sequencer (12.11 HDMI step 10, DP configure steps 4 and 5) with the timeout 16 asks for.
int NvTegraSor::lane_sequence(bool up, uint32_t delay, uint32_t interval_us) {
  if (!wait_for(SOR_LANE_SEQ_CTL, lseq::SOR_LANE_SEQ_CTL_STATE_BUSY, 0, interval_us, kSorSequenceTimeoutUs)) [[unlikely]] {
    fail("lane sequencer busy");
    return E::kEtimedout;
  }
  const uint32_t value = lseq::SOR_LANE_SEQ_CTL_TRIGGER | (up ? lseq::SOR_LANE_SEQ_CTL_SEQUENCE_DOWN | lseq::SOR_LANE_SEQ_CTL_POWER_STATE_UP
                                                              : lseq::SOR_LANE_SEQ_CTL_SEQUENCE_UP | lseq::SOR_LANE_SEQ_CTL_POWER_STATE_DOWN) |
                         lseq::SOR_LANE_SEQ_CTL_DELAY(delay);
  write(SOR_LANE_SEQ_CTL, value);
  if (!wait_for(SOR_LANE_SEQ_CTL, lseq::SOR_LANE_SEQ_CTL_TRIGGER, 0, interval_us, kSorSequenceTimeoutUs)) [[unlikely]] {
    fail(up ? "lane power-up timed out" : "lane power-down timed out");
    return E::kEtimedout;
  }
  return 0;
}

// The head's colour set-up (12.11 HDMI steps 26, 27, DP step 19): legacy: VSYNC_H_POSITION(1); nvdisplay: the output LUT, interpolated, and CMU_ENABLE;
// both: no dithering and the base colour size of the depth.
int NvTegraSor::dc_colour(NvTegraDc& dc, uint64_t lut, uint32_t bpc) {
  if (dc.nvdisplay()) {
    const int error = dc.set_output_lut(lut);
    if (error != 0) [[unlikely]] return error;
  }
  dc.locked([&](NvTegraDc& d) {
    namespace col = dc_reg::DC_DISP_DISP_COLOR_CONTROL_;
    if (!d.nvdisplay()) d.write(dc_reg::DC_DISP_DISP_TIMING_OPTIONS, dc_reg::DC_DISP_DISP_TIMING_OPTIONS_::VSYNC_H_POSITION(1));
    const uint32_t color = d.read(dc_reg::DC_DISP_DISP_COLOR_CONTROL) & ~(col::DITHER_CONTROL_MASK | col::BASE_COLOR_SIZE_MASK);
    d.write(dc_reg::DC_DISP_DISP_COLOR_CONTROL, color | base_color_size(bpc));
  });
  return 0;
}

// The head drives the SOR (12.11 HDMI step 34, DP step 20, 12.6): SOR_ENABLE (and SOR1_TIMING_CYA for SOR1 on the legacy DC), on nvdisplay the SOR
// protocol, then the commit. Off: the bits cleared and committed.
int NvTegraSor::dc_output(NvTegraDc& dc, bool on, uint32_t protocol) {
  const uint32_t bits = NvTegraDc::sor_enable_bit(index_) | (!dc.nvdisplay() && index_ == 1 ? dc_reg::DC_DISP_DISP_WIN_OPTIONS_::SOR1_TIMING_CYA : 0);
  if (!on) {
    if (!dc.enabled()) return 0;
    const int error = dc.set_output_bits(bits, 0);
    dc.locked([](NvTegraDc& d) { d.commit_general(); });
    return error;
  }
  int error = dc.set_output_bits(bits, bits);
  if (error == 0 && dc.nvdisplay()) error = dc.set_sor_protocol(index_, protocol >> 8);
  if (error != 0) [[unlikely]] return error;
  dc.locked([](NvTegraDc& d) { d.commit_general(); });
  return 0;
}

// --- HDMI (12.11)

void NvTegraSor::write_infoframe(uint32_t ctrl, uint32_t header, const NvTegraInfoframe& frame, uint32_t subpacks) {
  disable_infoframe(ctrl);
  write(header, infoframe_header_word(frame));
  const uint32_t count = infoframe_subpacks(frame) < subpacks ? infoframe_subpacks(frame) : subpacks;
  for (uint32_t k = 0; k < count; ++k) {
    write(header + 1 + 2 * k, infoframe_subpack_low(frame, k));
    write(header + 2 + 2 * k, infoframe_subpack_high(frame, k));
  }
  write(ctrl, read(ctrl) | ifc::INFOFRAME_CTRL_CHECKSUM_ENABLE | ifc::INFOFRAME_CTRL_ENABLE);
}

void NvTegraSor::disable_infoframe(uint32_t ctrl) { write(ctrl, read(ctrl) & ~kInfoframeOff); }

bool NvTegraSor::scdc_write(uint8_t offset, uint8_t value) {
  if (!config_.ddc) [[unlikely]] return false;
  uint8_t bytes[2] = {offset, value};
  II2cBus::Message message;
  message.address = kScdcAddress;
  message.read = false;
  message.data = ByteView(bytes, 2);
  return config_.ddc->transfer(ArrayView<II2cBus::Message>(&message, 1));
}

bool NvTegraSor::scdc_read(uint8_t offset, uint8_t* value) {
  if (!config_.ddc) [[unlikely]] return false;
  uint8_t out = offset;
  II2cBus::Message messages[2];
  messages[0].address = kScdcAddress;
  messages[0].data = ByteView(&out, 1);
  messages[1].address = kScdcAddress;
  messages[1].read = true;
  messages[1].data = ByteView(value, 1);
  return config_.ddc->transfer(ArrayView<II2cBus::Message>(messages, 2));
}

// HDMI 2.0 (12.11): the sink's 1/40 clock ratio and scrambling over SCDC, then SOR_HDMI2_CTRL.
int NvTegraSor::scdc_start() {
  if (!sor_hdmi_link(uint64_t{hdmi_sink_.mode.clock_khz} * 1000).scrambling) return 0;
  if (!scdc_write(kScdcTmdsConfig, kScdcClockRatio40 | kScdcScramblingEnable)) [[unlikely]] {
    fail("SCDC write failed");
    return E::kEio;
  }
  write(SOR_HDMI2_CTRL, read(SOR_HDMI2_CTRL) | h2::SOR_HDMI2_CTRL_SCRAMBLE | h2::SOR_HDMI2_CTRL_CLOCK_MODE_DIV_BY_4);
  scrambling_ = true;
  scdc_checked_us_ = config_.time->now_us();
  return 0;
}

void NvTegraSor::scdc_stop() {
  if (!scrambling_) return;
  (void)scdc_write(kScdcTmdsConfig, 0);   // (a sink that is gone does not answer: nothing more to do)
  write(SOR_HDMI2_CTRL, read(SOR_HDMI2_CTRL) & ~(h2::SOR_HDMI2_CTRL_SCRAMBLE | h2::SOR_HDMI2_CTRL_CLOCK_MODE_DIV_BY_4));
  scrambling_ = false;
}

// 12.11 audio prepare: the codec scratch interrupts, the ELD, PRESENSE.
void NvTegraSor::audio_prepare() {
  write(SOR_INT_ENABLE, ints::SOR_INT_CODEC_SCRATCH1 | ints::SOR_INT_CODEC_SCRATCH0);
  write(SOR_INT_MASK, ints::SOR_INT_CODEC_SCRATCH1 | ints::SOR_INT_CODEC_SCRATCH0);
  const uint32_t size = hdmi_sink_.eld_size < kSorEldBytes ? hdmi_sink_.eld_size : kSorEldBytes;
  for (uint32_t i = 0; i < kSorEldBytes; ++i) write(SOR_AUDIO_HDA_ELD_BUFWR, i << 8 | (i < size ? hdmi_sink_.eld[i] : 0));
  write(SOR_AUDIO_HDA_PRESENSE, pres::SOR_AUDIO_HDA_PRESENSE_ELDV | pres::SOR_AUDIO_HDA_PRESENSE_PD);
}

void NvTegraSor::audio_unprepare() {
  write(SOR_AUDIO_HDA_PRESENSE, 0);
  write(SOR_INT_MASK, 0);
  write(SOR_INT_ENABLE, 0);
}

// 12.11 audio enable steps 1-9 for sample_rate_/channels_.
void NvTegraSor::audio_enable() {
  const uint32_t source = ac::SOR_AUDIO_CNTRL_SOURCE_SELECT(ac::SOURCE_SELECT_HDA) | (channels_ == 2 ? ac::SOR_AUDIO_CNTRL_INJECT_NULLSMPL : 0);
  write(SOR_AUDIO_CNTRL, source | ac::SOR_AUDIO_CNTRL_AFIFO_FLUSH);
  write(SOR_AUDIO_CNTRL, source);
  write(SOR_AUDIO_SPARE, asp::SOR_AUDIO_SPARE_HBR_ENABLE);
  write(SOR_HDMI_ACR_CTRL, 0);
  write(SOR_HDMI_SPARE, hsp::SOR_HDMI_SPARE_ACR_PRIORITY_HIGH | hsp::SOR_HDMI_SPARE_CTS_RESET(1) | hsp::SOR_HDMI_SPARE_HW_CTS_ENABLE);
  write(SOR_HDMI_ACR_0441_SUBPACK_LOW, acrl::SOR_HDMI_ACR_SUBPACK_LOW_SB1(0));
  write(SOR_HDMI_ACR_0441_SUBPACK_HIGH, acrh::SOR_HDMI_ACR_SUBPACK_HIGH_ENABLE);
  write(SOR_HDMI_AUDIO_N, an::SOR_HDMI_AUDIO_N_RESET | an::SOR_HDMI_AUDIO_N_LOOKUP);
  NvTegraSorAudioPair pairs[kSorAudioPairs];
  sor_audio_pairs(sample_rate_, pairs);
  for (uint32_t i = 0; i < kSorAudioPairs; ++i) {
    write(kAval[i], pairs[i].aval);
    write(kNval[i], pairs[i].nval);
  }
  write(SOR_HDMI_AUDIO_N, read(SOR_HDMI_AUDIO_N) & ~an::SOR_HDMI_AUDIO_N_RESET);
  write_infoframe(SOR_HDMI_AUDIO_INFOFRAME_CTRL, SOR_HDMI_AUDIO_INFOFRAME_HEADER, audio_infoframe(channels_), 1);
  audio_on_ = true;
}

// The audio stops with its infoframe (the document gives no other audio-off step).
void NvTegraSor::audio_disable() {
  disable_infoframe(SOR_HDMI_AUDIO_INFOFRAME_CTRL);
  audio_on_ = false;
}

void NvTegraSor::attach_interrupt() {
  if (attached_ || !config_.interrupts || !config_.has_interrupt) return;
  attached_ = config_.interrupts->attach(config_.interrupt_number, config_.interrupt_level, config_.interrupt_active_high, &interrupt_routine, this, "tegra-sor");
}

void NvTegraSor::detach_interrupt() {
  if (!attached_) return;
  config_.interrupts->detach(config_.interrupt_number, &interrupt_routine, this);
  attached_ = false;
}

bool NvTegraSor::interrupt_routine(void* context) { return static_cast<NvTegraSor*>(context)->acknowledge(); }

// The fast routine (12.11 audio "interrupt"): SOR_INT_STATUS written back; CODEC_SCRATCH0 hands the format to the deferred work.
bool NvTegraSor::acknowledge() {
  if (!__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) return false;
  const uint32_t status = read(SOR_INT_STATUS);
  if (status == 0) return false;
  write(SOR_INT_STATUS, status);
  if (status & ints::SOR_INT_CODEC_SCRATCH0) {
    __atomic_store_n(&scratch_pending_, true, __ATOMIC_RELEASE);
    work_.signal();
  }
  return true;
}

void NvTegraSor::work_routine(void* context) { static_cast<NvTegraSor*>(context)->service(); }

// CODEC_SCRATCH0: VALID decodes the format (14.2, with the corrected rate of 16) and enables the audio; otherwise the audio is disabled. A rate the
// decode gives as 0 (a reserved code) cannot be clocked: the audio stays off.
void NvTegraSor::service() {
  kernel::ScopedMutex guard(mutex_);
  if (!__atomic_exchange_n(&scratch_pending_, false, __ATOMIC_ACQ_REL)) return;
  if (!enabled_ || !hdmi_ || !powered_) return;
  __atomic_add_fetch(&scratch_events_, 1, __ATOMIC_ACQ_REL);
  const uint32_t value = read(SOR_AUDIO_HDA_CODEC_SCRATCH0);
  if (!(value & scr::SOR_AUDIO_HDA_CODEC_SCRATCH0_VALID)) {
    audio_disable();
    return;
  }
  const NvTegraHdaFormat format = decode_hda_format(value & scr::SOR_AUDIO_HDA_CODEC_SCRATCH0_FMT_MASK);
  sample_rate_ = format.rate_hz;
  channels_ = format.channels;
  if (sample_rate_ == 0) [[unlikely]] {
    audio_disable();
    return;
  }
  audio_enable();
}

// 12.11 HDMI steps 2-35 (step 1's resume and safe clock are done by enable_hdmi).
int NvTegraSor::hdmi_program(NvTegraDc& dc) {
  const NvTegraMode& mode = hdmi_sink_.mode;
  const uint64_t pixel_hz = uint64_t{mode.clock_khz} * 1000;
  const NvTegraSorHdmiLink link = sor_hdmi_link(pixel_hz);
  const tables::SorHdmiSettings& row = *sor_hdmi_settings(chip_->soc, pixel_hz);   // (checked by enable_hdmi)
  // 2. div from the SOR clock (on its safe parent now); a clock the platform cannot read is taken at the SOR clock this mode needs.
  uint64_t rate = config_.resources ? config_.resources->clock_rate(*config_.device, "sor") : 0;
  if (rate == 0) rate = link.sor_clock_hz;
  const uint32_t div = static_cast<uint32_t>(rate / 1'000'000 * 4);
  // 3. The I/O pad.
  int error = io_pad(true);
  if (error != 0) [[unlikely]] return error;
  config_.time->delay_us(20);
  // 4-8. The PLL up.
  write(layout_.pll2, read(layout_.pll2) & ~pll2::SOR_PLL2_BANDGAP_POWERDOWN);
  config_.time->delay_us(20);
  write(layout_.pll3, read(layout_.pll3) & ~pll3::SOR_PLL3_PLL_VDD_MODE_3V3);
  write(layout_.pll0, read(layout_.pll0) & ~(pll0::SOR_PLL0_VCOPD | pll0::SOR_PLL0_PWR));
  write(layout_.pll2, read(layout_.pll2) & ~pll2::SOR_PLL2_SEQ_PLLCAPPD_ENFORCE);
  config_.time->delay_us(200);
  write(layout_.pll2, read(layout_.pll2) & ~(pll2::SOR_PLL2_POWERDOWN_OVERRIDE | pll2::SOR_PLL2_PORT_POWERDOWN));
  config_.time->delay_us(20);
  // 9, 10. All four lanes, then the lane sequencer powers them up.
  write(layout_.padctl0, read(layout_.padctl0) | kPdTxdAll);
  error = lane_sequence(true, 5, 250);
  if (error != 0) [[unlikely]] return error;
  // 11-14.
  write(SOR_CLK_CNTRL, (read(SOR_CLK_CNTRL) & ~(cc::SOR_CLK_CNTRL_DP_LINK_SPEED_MASK | cc::SOR_CLK_CNTRL_DP_CLK_SEL_MASK)) | link.link_speed |
                           cc::SOR_CLK_CNTRL_DP_CLK_SEL_SINGLE_PCLK);
  config_.time->delay_us(250);
  update(SOR_DP_LINKCTL0, lctl::SOR_DP_LINKCTL_LANE_COUNT_MASK, lctl::SOR_DP_LINKCTL_LANE_COUNT(4));
  write(SOR_DP_SPARE0, read(SOR_DP_SPARE0) & ~(spare::SOR_DP_SPARE_DISP_VIDEO_PREAMBLE | spare::SOR_DP_SPARE_PANEL_INTERNAL |
                                              spare::SOR_DP_SPARE_SEQ_ENABLE | spare::SOR_DP_SPARE_MACRO_SOR_CLK));
  write(SOR_SEQ_CTL, seq::SOR_SEQ_CTL_PU_PC(0) | seq::SOR_SEQ_CTL_PU_PC_ALT(0) | seq::SOR_SEQ_CTL_PD_PC(8) | seq::SOR_SEQ_CTL_PD_PC_ALT(8));
  const uint32_t instruction = inst::SOR_SEQ_INST_DRIVE_PWM_OUT_LO | inst::SOR_SEQ_INST_HALT | inst::SOR_SEQ_INST_WAIT_VSYNC | inst::SOR_SEQ_INST_WAIT(1);
  write(SOR_SEQ_INST(0), instruction);
  write(SOR_SEQ_INST(8), instruction);
  // 15. Legacy DC: the reference clock.
  if (!dc.nvdisplay()) write(SOR_REFCLK, rc::SOR_REFCLK_DIV_INT(div) | rc::SOR_REFCLK_DIV_FRAC(div));
  // 16, 17. Crossbar; the SOR clock from the pad clock, the output clock from the parent at the link's SOR clock.
  program_xbar();
  error = set_parent("sor", "pad");
  if (error == 0) error = set_parent("out", "parent");
  if (error != 0) [[unlikely]] return error;
  if (config_.resources) {
    const ResourceStatus s = config_.resources->clock_set_rate(*config_.device, "parent", link.sor_clock_hz);
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported && s != ResourceStatus::NotFound) [[unlikely]] return resource_error("clock rate", "parent", s);
  }
  // 18. Legacy DC: the source head and the input range (16).
  if (!dc.nvdisplay()) {
    write(SOR_INPUT_CONTROL, inc::SOR_INPUT_CONTROL_HDMI_SRC_SELECT(dc.pipe()) | (pixel_hz < 75'000'000 ? inc::SOR_INPUT_CONTROL_ARM_VIDEO_RANGE_LIMITED : 0));
  }
  // 19, 20. HDMI_CTRL; the legacy head's H_PULSE2 as 12.8 step 4.
  write(SOR_HDMI_CTRL, hctl::SOR_HDMI_CTRL_ENABLE | hctl::SOR_HDMI_CTRL_MAX_AC_PACKET(sor_hdmi_max_ac_packet(mode)) | hctl::SOR_HDMI_CTRL_AUDIO_LAYOUT |
                           hctl::SOR_HDMI_CTRL_REKEY(kSorRekey));
  if (!dc.nvdisplay()) {
    const uint32_t start = hdmi_pulse2_start(mode).value();   // (checked by enable_hdmi)
    dc.locked([&](NvTegraDc& d) {
      namespace pp = dc_reg::DC_DISP_PP_SELECT_D_;
      d.write(dc_reg::DC_DISP_DISP_SIGNAL_OPTIONS0, dc_reg::DC_DISP_DISP_SIGNAL_OPTIONS0_::H_PULSE2_ENABLE);
      d.write(dc_reg::DC_DISP_H_PULSE2_CONTROL, pp::PULSE_LAST_END_A | pp::PULSE_QUAL_VACTIVE | pp::PULSE_POLARITY_HIGH | pp::PULSE_MODE_NORMAL);
      d.write(dc_reg::DC_DISP_H_PULSE2_POSITION_A, pp::PULSE_END(start + 8) | pp::PULSE_START(start));
    });
  }
  // 21. AVI on, audio infoframe off.
  write_infoframe(SOR_HDMI_AVI_INFOFRAME_CTRL, SOR_HDMI_AVI_INFOFRAME_HEADER, avi_infoframe(mode, hdmi_sink_.picture_aspect), 2);
  disable_infoframe(SOR_HDMI_AUDIO_INFOFRAME_CTRL);
  // 22. TMDS.
  update(SOR_STATE1, st1::SOR_STATE_ASY_PROTOCOL_MASK, kProtocolTmds);
  // 23-25. The production settings with the pad calibration powered.
  write(layout_.padctl0, read(layout_.padctl0) & ~pad::SOR_DP_PADCTL_PAD_CAL_PD);
  update(layout_.pll0, pll0::SOR_PLL0_ICHPMP_MASK | pll0::SOR_PLL0_FILTER_MASK | pll0::SOR_PLL0_VCOCAP_MASK,
         pll0::SOR_PLL0_ICHPMP(row.ichpmp) | pll0::SOR_PLL0_FILTER(row.filter) | pll0::SOR_PLL0_VCOCAP(row.vcocap));
  update(layout_.pll1, pll1::SOR_PLL1_LOADADJ_MASK | pll1::SOR_PLL1_TMDS_TERMADJ_MASK | pll1::SOR_PLL1_TMDS_TERM,
         pll1::SOR_PLL1_LOADADJ(row.loadadj) | pll1::SOR_PLL1_TMDS_TERMADJ(row.tmds_termadj) | pll1::SOR_PLL1_TMDS_TERM);
  update(layout_.pll3, pll3::SOR_PLL3_BG_TEMP_COEF_MASK | pll3::SOR_PLL3_BG_VREF_LEVEL_MASK | pll3::SOR_PLL3_AVDD10_LEVEL_MASK | pll3::SOR_PLL3_AVDD14_LEVEL_MASK,
         pll3::SOR_PLL3_BG_TEMP_COEF(row.bg_temp_coef) | pll3::SOR_PLL3_BG_VREF_LEVEL(row.bg_vref_level) | pll3::SOR_PLL3_AVDD10_LEVEL(row.avdd10_level) |
             pll3::SOR_PLL3_AVDD14_LEVEL(row.avdd14_level));
  write(SOR_LANE_DRIVE_CURRENT0, pack_bytes(row.drive_current));
  write(SOR_LANE_PREEMPHASIS0, pack_bytes(row.preemphasis));
  update(layout_.padctl0, pad::SOR_DP_PADCTL_TX_PU_ENABLE | pad::SOR_DP_PADCTL_TX_PU_MASK, pad::SOR_DP_PADCTL_TX_PU_ENABLE | pad::SOR_DP_PADCTL_TX_PU(row.tx_pu));
  update(layout_.padctl2, pad2::SOR_DP_PADCTL_SPAREPLL_MASK, pad2::SOR_DP_PADCTL_SPAREPLL(row.sparepll));
  write(layout_.padctl0, read(layout_.padctl0) | pad::SOR_DP_PADCTL_PAD_CAL_PD);
  // 26, 27. The head's colour.
  error = dc_colour(dc, hdmi_sink_.output_lut, hdmi_sink_.bpc);
  if (error != 0) [[unlikely]] return error;
  // 28-31: owner, power up, head state, update.
  update(SOR_STATE1, st1::SOR_STATE_ASY_OWNER_MASK, st1::SOR_STATE_ASY_OWNER(1 + dc.pipe()));
  error = power_up();
  if (error != 0) [[unlikely]] return error;
  program_head_state(mode, hdmi_sink_.bpc, kProtocolTmds);
  state_update();
  // 32-35.
  write(SOR_DP_SPARE0, read(SOR_DP_SPARE0) & ~spare::SOR_DP_SPARE_DISP_VIDEO_PREAMBLE);
  error = attach();
  if (error != 0) [[unlikely]] return error;
  error = dc_output(dc, true, kProtocolTmds);
  if (error != 0) [[unlikely]] return error;
  error = wake_up();
  if (error != 0) [[unlikely]] return error;
  error = scdc_start();
  if (error != 0) [[unlikely]] return error;
  if (chip_->audio) {
    attach_interrupt();
    audio_prepare();
  }
  return 0;
}

int NvTegraSor::enable_hdmi(NvTegraDc& dc, const NvTegraSorHdmiSink& sink) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_ || !started_) [[unlikely]] return E::kEnodev;
  if (enabled_ || sleeping_) [[unlikely]] return E::kEbusy;
  const uint64_t pixel_hz = uint64_t{sink.mode.clock_khz} * 1000;
  const bool fast = sor_hdmi_link(pixel_hz).scrambling;
  const bool refused = !chip_->hdmi || connector() != NvTegraSorConnector::Hdmi || !dc.enabled() || sink.mode.clock_khz == 0 || sink.mode.interlaced ||
                       !sor_head_timing(sink.mode).has_value() || !sor_hdmi_settings(chip_->soc, pixel_hz) || !supported_bpc(sink.bpc) ||
                       sink.eld_size > kSorEldBytes || (fast && (!sink.scdc || !config_.ddc)) || (dc.nvdisplay() && sink.output_lut == 0) ||
                       (!dc.nvdisplay() && !hdmi_pulse2_start(sink.mode).has_value());
  if (refused) [[unlikely]] {
    fail("HDMI mode or sink not supported");
    return E::kEinval;
  }
  hdmi_sink_ = sink;
  dc_ = &dc;
  hdmi_ = true;
  lvds_ = false;
  // 1. Resume; the safe parent.
  int error = runtime_resume();
  if (error != 0) [[unlikely]] return error;
  error = hdmi_supply(true);
  if (error == 0) error = set_parent("sor", "safe");
  if (error == 0) error = hdmi_program(dc);
  if (error != 0) [[unlikely]] {
    // Undo in the order of the disable path; the failing step's status is kept.
    const FixedString<96> reason = status_;
    scdc_stop();
    if (chip_->audio) audio_unprepare();
    detach_interrupt();
    (void)dc_output(dc, false, 0);
    write(SOR_STATE1, 0);
    state_update();
    (void)power_down();
    (void)io_pad(false);
    (void)hdmi_supply(false);
    runtime_suspend();
    status_ = reason;
    return error;
  }
  __atomic_store_n(&enabled_, true, __ATOMIC_RELEASE);
  (void)status_.assign(scrambling_ ? "running (HDMI 2.0, scrambled)" : "running (HDMI)");
  return 0;
}

// 12.11 HDMI disable. Every step runs; the first failure is returned.
int NvTegraSor::hdmi_disable() {
  int result = 0;
  if (chip_->audio) {
    audio_disable();
    audio_unprepare();
  }
  detach_interrupt();
  __atomic_store_n(&scratch_pending_, false, __ATOMIC_RELEASE);
  scdc_stop();
  int error = detach();
  if (result == 0) result = error;
  write(SOR_STATE1, 0);
  state_update();
  if (dc_) {
    error = dc_output(*dc_, false, 0);
    if (result == 0) result = error;
  }
  error = power_down();
  if (result == 0) result = error;
  (void)io_pad(false);
  (void)hdmi_supply(false);
  runtime_suspend();
  return result;
}

// --- DisplayPort (12.11)

// Probe: the receiver capabilities; with alternate scrambler reset, EDP_DPCD_REV (0-3: eDP 1.1-1.4) and from eDP 1.4 the rate table.
int NvTegraSor::dp_probe() {
  IDpcdAux& aux = *config_.aux;
  uint8_t receiver[Dpcd::kReceiverBytes] = {};
  if (!aux.dpcd_read(Dpcd::kRevision, ByteView(receiver, sizeof(receiver)))) [[unlikely]] {
    fail("DPCD read failed");
    return E::kEio;
  }
  uint8_t edp = Dpcd::kNoEdp;
  uint8_t rates[2 * Dpcd::kMaxEdpRates] = {};
  link_ = NvTegraSorDpLink();
  if (receiver[Dpcd::kEdpConfigurationCap] & kEdpAlternateScramblerReset) {
    uint8_t revision = 0;
    if (!aux.dpcd_read(Dpcd::kEdpRevision, ByteView(&revision, 1))) [[unlikely]] {
      fail("DPCD read failed");
      return E::kEio;
    }
    if (revision <= Dpcd::kEdp14) {   // larger values: "not eDP" (12.11)
      edp = revision;
      link_.edp = true;
      link_.edp_revision = static_cast<uint8_t>(0x11 + revision);
      if (revision == Dpcd::kEdp14 && !aux.dpcd_read(Dpcd::kSupportedLinkRates, ByteView(rates, sizeof(rates)))) [[unlikely]] {
        fail("DPCD read failed");
        return E::kEio;
      }
    }
  }
  if (!Dpcd::parse_capabilities(ConstByteView(receiver, sizeof(receiver)), edp, ConstByteView(rates, sizeof(rates)), &link_.caps)) [[unlikely]] {
    fail("not a DisplayPort sink");
    return E::kEio;
  }
  // The highest rate the SOR drives (RBR, HBR, HBR2) of the sink's maximum and its eDP 1.4 table.
  uint32_t max_rate = 0;
  if (dp_rate_supported(link_.caps.max_link_rate_khz())) max_rate = link_.caps.max_link_rate_khz();
  else if (link_.caps.max_link_rate_khz() > kDpHbr2Khz) max_rate = kDpHbr2Khz;
  else if (link_.caps.max_link_rate_khz() > kDpHbrKhz) max_rate = kDpHbrKhz;
  else if (link_.caps.max_link_rate_khz() > kDpRbrKhz) max_rate = kDpRbrKhz;
  for (uint32_t i = 0; i < link_.caps.edp_rate_count; ++i) {
    const uint32_t r = link_.caps.edp_rates_khz[i];
    if (dp_rate_supported(r) && r > max_rate) max_rate = r;
  }
  link_.max_rate_khz = max_rate;
  return 0;
}

// 12.11 termination calibration: a binary search over TMDS_TERMADJ against TERM_COMPOUT.
void NvTegraSor::dp_calibrate_termination() {
  write(layout_.padctl0, read(layout_.padctl0) & ~pad::SOR_DP_PADCTL_PAD_CAL_PD);
  write(layout_.pll1, read(layout_.pll1) | pll1::SOR_PLL1_TMDS_TERM);
  uint32_t adjust = 0;
  for (uint32_t mask = 8; mask != 0; mask >>= 1) {
    adjust |= mask;
    update(layout_.pll1, pll1::SOR_PLL1_TMDS_TERMADJ_MASK, pll1::SOR_PLL1_TMDS_TERMADJ(adjust));
    config_.time->delay_us(100);
    if (read(layout_.pll1) & pll1::SOR_PLL1_TERM_COMPOUT) adjust &= ~mask;
  }
  update(layout_.pll1, pll1::SOR_PLL1_TMDS_TERMADJ_MASK, pll1::SOR_PLL1_TMDS_TERMADJ(adjust));
  write(layout_.padctl0, read(layout_.padctl0) | pad::SOR_DP_PADCTL_PAD_CAL_PD);
}

// 12.11 link configure: the SOR side (speed, lanes, LOADADJ, PANEL_INTERNAL, lane power-down and power-up, precharge), then the DPCD.
int NvTegraSor::dp_configure(uint32_t lanes, uint32_t rate_khz) {
  const Dpcd::Capabilities& caps = link_.caps;
  const uint8_t code = dp_bandwidth_code(rate_khz);
  // 1-3.
  update(SOR_CLK_CNTRL, cc::SOR_CLK_CNTRL_DP_LINK_SPEED_MASK, cc::SOR_CLK_CNTRL_DP_LINK_SPEED(code));
  update(SOR_DP_LINKCTL0, lctl::SOR_DP_LINKCTL_LANE_COUNT_MASK | lctl::SOR_DP_LINKCTL_ENHANCED_FRAME,
         lctl::SOR_DP_LINKCTL_LANE_COUNT(lanes) | (caps.enhanced_framing ? lctl::SOR_DP_LINKCTL_ENHANCED_FRAME : 0));
  config_.time->delay_us(400);
  update(layout_.pll1, pll1::SOR_PLL1_LOADADJ_MASK, pll1::SOR_PLL1_LOADADJ(dp_load_adjust(rate_khz)));
  update(SOR_DP_SPARE0, spare::SOR_DP_SPARE_PANEL_INTERNAL, link_.edp ? spare::SOR_DP_SPARE_PANEL_INTERNAL : 0);
  // 4. Every lane down.
  write(layout_.padctl0, read(layout_.padctl0) & ~kPdTxdAll);
  int error = lane_sequence(false, 0, 25);
  if (error != 0) [[unlikely]] return error;
  // 5. The lanes in use up (PD_TXD = 1 is "powered", 5.5).
  uint32_t used = 0, precharge = 0;
  for (uint32_t i = 0; i < lanes; ++i) {
    used |= pad::SOR_DP_PADCTL_PD_TXD(chip_->lane_map[i]);
    precharge |= pad::SOR_DP_PADCTL_CM_TXD(chip_->lane_map[i]);
  }
  update(layout_.padctl0, kPdTxdAll, used);
  error = lane_sequence(true, 0, 250);
  if (error != 0) [[unlikely]] return error;
  // 6. Precharge.
  update(layout_.padctl0, kCmTxdAll, precharge);
  config_.time->delay_us(15);
  write(layout_.padctl0, read(layout_.padctl0) & ~kCmTxdAll);
  // 7. The sink.
  IDpcdAux& aux = *config_.aux;
  const uint8_t setup[2] = {code, static_cast<uint8_t>(lanes | (caps.enhanced_framing ? Dpcd::kLaneCountEnhancedFraming : 0))};
  if (!aux.dpcd_write(Dpcd::kLinkBwSet, ConstByteView(setup, 2))) [[unlikely]] {
    fail("DPCD link setup failed");
    return E::kEio;
  }
  const uint8_t coding = caps.coding_8b10b ? 1 : 0;
  if (!aux.dpcd_write(kDpcdChannelCodingSet, ConstByteView(&coding, 1))) [[unlikely]] {
    fail("DPCD channel coding failed");
    return E::kEio;
  }
  if (link_.edp) {
    const uint8_t scrambler = kEdpAlternateScramblerReset;
    if (!aux.dpcd_write(Dpcd::kEdpConfigurationSet, ConstByteView(&scrambler, 1))) [[unlikely]] {
      fail("DPCD eDP configuration failed");
      return E::kEio;
    }
  }
  return 0;
}

// 12.11 training "apply": the SOR drive of each lane from the tables, the test pattern generator and TX_PU; then the sink's lane settings and pattern.
int NvTegraSor::dp_apply(uint32_t lanes, uint32_t rate_khz, uint8_t pattern) {
  const Dpcd::Capabilities& caps = link_.caps;
  uint32_t drive = 0, preemphasis = 0, postcursor = 0, tx_pu = 0, tpg = 0;
  uint8_t lane_byte = static_cast<uint8_t>(pattern == Dpcd::kTrainingPatternDisable ? tpg::SOR_DP_TPG_PATTERN_NONE | tpg::SOR_DP_TPG_SCRAMBLER_GALIOS
                                                                                      : pattern | tpg::SOR_DP_TPG_SCRAMBLER_NONE);
  if (caps.coding_8b10b) lane_byte |= tpg::SOR_DP_TPG_CHANNEL_CODING;
  for (uint32_t i = 0; i < lanes; ++i) {
    const uint32_t shift = chip_->lane_map[i] * 8u;
    const NvTegraSorLaneDrive d = sor_lane_drive(drive_.value(), vs_[i], pe_[i], pc_[i]);
    drive |= uint32_t{d.swing} << shift;
    preemphasis |= uint32_t{d.pre_emphasis} << shift;
    postcursor |= uint32_t{d.post_cursor} << shift;
    tx_pu = d.tx_pu > tx_pu ? d.tx_pu : tx_pu;
    tpg = tpg << 8 | lane_byte;
  }
  write(SOR_LANE_DRIVE_CURRENT0, drive);
  write(SOR_LANE_PREEMPHASIS0, preemphasis);
  if (caps.tps3) write(SOR_LANE_POSTCURSOR0, postcursor);
  write(SOR_DP_TPG, tpg);
  update(layout_.padctl0, pad::SOR_DP_PADCTL_TX_PU_MASK | pad::SOR_DP_PADCTL_TX_PU_ENABLE, pad::SOR_DP_PADCTL_TX_PU(tx_pu) | pad::SOR_DP_PADCTL_TX_PU_ENABLE);
  config_.time->delay_us(20);
  // The sink: TRAINING_LANEx_SET (with the max-reached flags of DisplayPort 1.4 3.5.1.3 at level 3), LANE0_1_SET2 for post cursor (DPCD 1.2+ at
  // 5.4 Gbps), TRAINING_PATTERN_SET.
  IDpcdAux& aux = *config_.aux;
  uint8_t sets[kSorLanes] = {};
  for (uint32_t i = 0; i < lanes; ++i) {
    sets[i] = static_cast<uint8_t>(vs_[i] | pe_[i] << Dpcd::kTrainPreEmphasisShift | (vs_[i] == 3 ? Dpcd::kTrainMaxSwingReached : 0) |
                                   (pe_[i] == 3 ? Dpcd::kTrainMaxPreEmphasisReached : 0));
  }
  if (!aux.dpcd_write(Dpcd::kTrainingLane0Set, ConstByteView(sets, lanes))) [[unlikely]] return E::kEio;
  if (caps.revision >= 0x12 && rate_khz == kDpHbr2Khz) {
    uint8_t set2[2] = {};
    for (uint32_t i = 0; i < lanes; ++i) set2[i / 2] = static_cast<uint8_t>(set2[i / 2] | pc_[i] << ((i % 2) * 4));
    if (!aux.dpcd_write(kDpcdTrainingLane01Set2, ConstByteView(set2, (lanes + 1) / 2))) [[unlikely]] return E::kEio;
  }
  const uint8_t set = static_cast<uint8_t>(pattern | (pattern != Dpcd::kTrainingPatternDisable ? kScramblingDisable : 0));
  if (!aux.dpcd_write(Dpcd::kTrainingPatternSet, ConstByteView(&set, 1))) [[unlikely]] return E::kEio;
  return 0;
}

// One full training at a link (12.11 steps 1-4): 0 trained, -EAGAIN when clock recovery or equalisation failed (downgrade), another error otherwise.
int NvTegraSor::dp_try(uint32_t lanes, uint32_t rate_khz) {
  for (uint32_t i = 0; i < kSorLanes; ++i) vs_[i] = pe_[i] = pc_[i] = 0;
  int error = dp_configure(lanes, rate_khz);
  if (error != 0) [[unlikely]] return error;
  IDpcdAux& aux = *config_.aux;
  const Dpcd::Capabilities& caps = link_.caps;
  const bool post_cursor = caps.revision >= 0x12 && rate_khz == kDpHbr2Khz;
  const auto adjust = [&](const Dpcd::LinkStatus& status) -> bool {
    uint8_t requests = 0;
    if (post_cursor && !aux.dpcd_read(kDpcdAdjustPostCursor2, ByteView(&requests, 1))) [[unlikely]] return false;
    for (uint32_t i = 0; i < lanes; ++i) {
      vs_[i] = status.adjust_voltage(i);
      pe_[i] = static_cast<uint8_t>(status.adjust_pre_emphasis(i) >> Dpcd::kTrainPreEmphasisShift);
      pc_[i] = post_cursor ? static_cast<uint8_t>(requests >> (2 * i) & 3) : 0;
    }
    return true;
  };
  // Clock recovery: TPS1.
  bool recovered = false;
  const uint32_t cr_wait = dp_aux_read_interval_us(caps.training_read_interval, caps.revision, true);
  for (uint32_t attempt = 0; attempt < kSorTrainingAttempts && !recovered; ++attempt) {
    error = dp_apply(lanes, rate_khz, Dpcd::kTrainingPattern1);
    if (error != 0) [[unlikely]] return error;
    config_.time->delay_us(cr_wait);
    Dpcd::LinkStatus status;
    ++link_.clock_recovery_reads;
    if (!Dpcd::read_link_status(aux, &status)) [[unlikely]] return E::kEio;
    recovered = status.clock_recovery_ok(lanes);
    if (!recovered && !adjust(status)) [[unlikely]] return E::kEio;
  }
  if (!recovered) return E::kEagain;
  // Channel equalisation: TPS3 if the sink has it, else TPS2.
  const uint8_t pattern = caps.tps3 ? Dpcd::kTrainingPattern3 : Dpcd::kTrainingPattern2;
  const uint32_t eq_wait = dp_aux_read_interval_us(caps.training_read_interval, caps.revision, false);
  for (uint32_t attempt = 0; attempt < kSorTrainingAttempts; ++attempt) {
    error = dp_apply(lanes, rate_khz, pattern);
    if (error != 0) [[unlikely]] return error;
    config_.time->delay_us(eq_wait);
    Dpcd::LinkStatus status;
    ++link_.channel_eq_reads;
    if (!Dpcd::read_link_status(aux, &status)) [[unlikely]] return E::kEio;
    if (!status.clock_recovery_ok(lanes)) return E::kEagain;
    if (status.channel_eq_ok(lanes)) return 0;
    if (!adjust(status)) [[unlikely]] return E::kEio;
  }
  return E::kEagain;
}

// 12.11 full training with the rate fallback (never fewer lanes, 16), always ending with the pattern off. On failure the link is configured again at
// the chosen rate without training (the enable goes on, as 12.11 step 15 says).
bool NvTegraSor::dp_train() {
  const uint32_t lanes = link_.lanes, chosen = link_.rate_khz;
  uint32_t rate = chosen;
  bool trained = false;
  for (;;) {
    const int result = dp_try(lanes, rate);
    if (result == 0) {
      trained = true;
      break;
    }
    if (result != E::kEagain) [[unlikely]] break;
    const Optional<uint32_t> lower = dp_lower_rate(rate);
    if (!lower.has_value()) break;
    rate = lower.value();
    ++link_.downgrades;
  }
  if (!trained && rate != chosen) {
    rate = chosen;
    for (uint32_t i = 0; i < kSorLanes; ++i) vs_[i] = pe_[i] = pc_[i] = 0;
    (void)dp_configure(lanes, rate);
  }
  (void)dp_apply(lanes, rate, Dpcd::kTrainingPatternDisable);
  link_.rate_khz = rate;
  link_.trained = trained;
  for (uint32_t i = 0; i < kSorLanes; ++i) {
    link_.swing[i] = vs_[i];
    link_.pre_emphasis[i] = pe_[i];
    link_.post_cursor[i] = pc_[i];
  }
  return trained;
}

// 12.11 eDP backlight PWM: period 0x400, 100 % duty, pixel clock, trigger.
int NvTegraSor::dp_pwm() {
  write(SOR_PWM_DIV, kSorPwmPeriod & pwmd::SOR_PWM_DIV_MASK);
  write(SOR_PWM_CTL, (kSorPwmPeriod & pwmc::SOR_PWM_CTL_DUTY_CYCLE_MASK) | pwmc::SOR_PWM_CTL_TRIGGER);
  if (!wait_for(SOR_PWM_CTL, pwmc::SOR_PWM_CTL_TRIGGER, 0, 25, kSorSequenceTimeoutUs)) [[unlikely]] {
    fail("PWM timed out");
    return E::kEtimedout;
  }
  return 0;
}

// 12.11 DP/eDP steps 1-20 (the panel is prepared first and enabled last).
int NvTegraSor::dp_program(NvTegraDc& dc) {
  const NvTegraMode& mode = dp_sink_.mode;
  // 1.
  int error = set_parent("sor", "safe");
  if (error == 0) error = io_pad(true);
  if (error != 0) [[unlikely]] return error;
  config_.time->delay_us(20);
  if (config_.panel) {
    error = config_.panel->prepare();
    if (error != 0) [[unlikely]] {
      fail("panel prepare failed");
      return E::kEio;
    }
    panel_prepared_ = true;
  }
  // 2. AUX, the sink, the link.
  error = config_.aux->aux_enable();
  if (error != 0) [[unlikely]] {
    fail("DPAUX enable failed");
    return error;
  }
  aux_on_ = true;
  error = dp_probe();
  if (error != 0) [[unlikely]] return error;
  const Optional<NvTegraDpLink> choice = dp_choose_link(mode.clock_khz, dp_sink_.bpc, link_.caps.max_lanes, link_.max_rate_khz);
  if (!choice.has_value() || !dp_transfer_unit(mode, 3 * dp_sink_.bpc, choice.value().lanes, choice.value().rate_khz, link_.caps.enhanced_framing).has_value())
      [[unlikely]] {
    fail("no DP link carries the mode");
    return E::kErange;
  }
  link_.lanes = choice.value().lanes;
  link_.rate_khz = choice.value().rate_khz;
  // 3-7. The PLL up.
  write(layout_.pll2, read(layout_.pll2) & ~pll2::SOR_PLL2_BANDGAP_POWERDOWN);
  config_.time->delay_us(20);
  write(layout_.pll3, read(layout_.pll3) | pll3::SOR_PLL3_PLL_VDD_MODE_3V3);
  write(layout_.pll0, read(layout_.pll0) & ~(pll0::SOR_PLL0_VCOPD | pll0::SOR_PLL0_PWR));
  write(layout_.pll2, (read(layout_.pll2) & ~pll2::SOR_PLL2_SEQ_PLLCAPPD_ENFORCE) | pll2::SOR_PLL2_SEQ_PLLCAPPD);
  config_.time->delay_us(200);
  write(layout_.pll2, read(layout_.pll2) & ~(pll2::SOR_PLL2_POWERDOWN_OVERRIDE | pll2::SOR_PLL2_PORT_POWERDOWN));
  // 8-11.
  update(SOR_CLK_CNTRL, cc::SOR_CLK_CNTRL_DP_CLK_SEL_MASK, link_.edp ? cc::SOR_CLK_CNTRL_DP_CLK_SEL_SINGLE_DPCLK : cc::SOR_CLK_CNTRL_DP_CLK_SEL_DIFF_DPCLK);
  config_.time->delay_us(200);
  write(SOR_DP_SPARE0, (read(SOR_DP_SPARE0) & ~spare::SOR_DP_SPARE_PANEL_INTERNAL) | (link_.edp ? spare::SOR_DP_SPARE_PANEL_INTERNAL : 0) |
                           spare::SOR_DP_SPARE_SEQ_ENABLE);
  write(SOR_LVDS, 0);
  update(layout_.pll0, pll0::SOR_PLL0_ICHPMP_MASK | pll0::SOR_PLL0_VCOCAP_MASK | pll0::SOR_PLL0_RESISTOR_EXT,
         pll0::SOR_PLL0_ICHPMP(1) | pll0::SOR_PLL0_VCOCAP(3) | pll0::SOR_PLL0_RESISTOR_EXT);
  // 12, 13.
  program_xbar();
  error = set_parent("sor", "pad");
  if (error != 0) [[unlikely]] return error;
  update(SOR_STATE1, st1::SOR_STATE_ASY_PROTOCOL_MASK, kProtocolDp);
  write(SOR_DP_LINKCTL0, read(SOR_DP_LINKCTL0) | lctl::SOR_DP_LINKCTL_ENABLE);
  // 14, 15. Termination, training (a failure is recorded, not fatal), the sink powered (DPCD 1.1+).
  dp_calibrate_termination();
  const bool trained = dp_train();
  if (link_.caps.revision >= 0x11) {
    const uint8_t d0 = Dpcd::kPowerD0;
    if (!config_.aux->dpcd_write(Dpcd::kSetPower, ConstByteView(&d0, 1))) [[unlikely]] {
      fail("DPCD SET_POWER failed");
      return E::kEio;
    }
  }
  // 16. The transfer unit at the link in use, then the head timing.
  const Optional<NvTegraDpTu> tu = dp_transfer_unit(mode, 3 * dp_sink_.bpc, link_.lanes, link_.rate_khz, link_.caps.enhanced_framing);
  if (!tu.has_value()) [[unlikely]] {
    fail("the trained link does not carry the mode");
    return E::kErange;
  }
  link_.tu = tu.value();
  const NvTegraDpTuWords words = dp_tu_words(tu.value());
  update(SOR_DP_LINKCTL0, lctl::SOR_DP_LINKCTL_TU_SIZE_MASK, words.linkctl_tu);
  write(SOR_DP_CONFIG0, words.config0);
  write(SOR_DP_AUDIO_HBLANK_SYMBOLS, words.hblank);
  write(SOR_DP_AUDIO_VBLANK_SYMBOLS, words.vblank);
  program_head_state(mode, dp_sink_.bpc, kProtocolDp);
  // 17. eDP.
  if (connector() == NvTegraSorConnector::Edp) {
    write(SOR_CSTM, cstm::SOR_CSTM_LVDS | cstm::SOR_CSTM_LINK_ACT_A | cstm::SOR_CSTM_LINK_ACT_B | cstm::SOR_CSTM_UPPER);
    error = dp_pwm();
    if (error != 0) [[unlikely]] return error;
  }
  // 18-20.
  state_update();
  error = power_up();
  if (error == 0) error = attach();
  if (error == 0) error = dc_colour(dc, dp_sink_.output_lut, dp_sink_.bpc);
  if (error == 0) error = dc_output(dc, true, kProtocolDp);
  if (error == 0) error = wake_up();
  if (error != 0) [[unlikely]] return error;
  if (config_.panel) {
    error = config_.panel->enable();
    if (error != 0) [[unlikely]] {
      fail("panel enable failed");
      return E::kEio;
    }
    panel_enabled_ = true;
  }
  (void)status_.assign(trained ? "running (DP)" : "running (DP, link training failed)");
  return 0;
}

int NvTegraSor::enable_dp(NvTegraDc& dc, const NvTegraSorDpSink& sink) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_ || !started_) [[unlikely]] return E::kEnodev;
  if (enabled_ || sleeping_) [[unlikely]] return E::kEbusy;
  const bool refused = !chip_->dp || !config_.aux || !drive_.has_value() || !dc.enabled() || sink.mode.clock_khz == 0 || sink.mode.interlaced ||
                       !sor_head_timing(sink.mode).has_value() || !supported_bpc(sink.bpc) || (dc.nvdisplay() && sink.output_lut == 0);
  if (refused) [[unlikely]] {
    fail("DP mode or sink not supported");
    return E::kEinval;
  }
  dp_sink_ = sink;
  dc_ = &dc;
  hdmi_ = false;
  lvds_ = false;
  int error = runtime_resume();
  if (error != 0) [[unlikely]] return error;
  error = dp_program(dc);
  if (error != 0) [[unlikely]] {
    const FixedString<96> reason = status_;
    (void)dp_disable();
    status_ = reason;
    return error;
  }
  __atomic_store_n(&enabled_, true, __ATOMIC_RELEASE);
  return 0;
}

// 12.11 DP disable (also the undo of a failed enable: the steps not reached are harmless on a SOR that never got there). The first failure is returned.
int NvTegraSor::dp_disable() {
  int result = 0;
  if (panel_enabled_) {
    config_.panel->disable();
    panel_enabled_ = false;
  }
  if (aux_on_) {
    const uint8_t d3 = Dpcd::kPowerD3;
    (void)config_.aux->dpcd_write(Dpcd::kSetPower, ConstByteView(&d3, 1));   // (a disconnected sink does not answer)
  }
  const bool attached = (read(SOR_TEST) & tst::SOR_TEST_ATTACHED) != 0;
  if (attached) result = detach();
  write(SOR_STATE1, 0);
  state_update();
  if (dc_) {
    const int error = dc_output(*dc_, false, 0);
    if (result == 0) result = error;
  }
  write(SOR_STATE1, read(SOR_STATE1) & ~(st1::SOR_STATE_ASY_PROTOCOL_MASK | st1::SOR_STATE_ASY_SUBOWNER_MASK | st1::SOR_STATE_ASY_OWNER_MASK));
  state_update();
  const int parent = set_parent("sor", "safe");
  if (result == 0) result = parent;
  const int down = power_down();
  if (result == 0) result = down;
  (void)io_pad(false);
  if (aux_on_) {
    config_.aux->aux_disable();
    aux_on_ = false;
  }
  if (panel_prepared_) {
    config_.panel->unprepare();
    panel_prepared_ = false;
  }
  runtime_suspend();
  return result;
}

int NvTegraSor::disable_locked() {
  if (!enabled_) [[unlikely]] return E::kEinval;
  const int result = lvds_ ? lvds_disable() : hdmi_ ? hdmi_disable() : dp_disable();
  __atomic_store_n(&enabled_, false, __ATOMIC_RELEASE);
  audio_on_ = false;
  if (result == 0) (void)status_.assign("off");
  return result;
}

int NvTegraSor::disable() {
  kernel::ScopedMutex guard(mutex_);
  return disable_locked();
}

// --- LVDS (12.14, Tegra124/132)

uint32_t sor_lvds_value(const NvTegraSorLvdsSink& sink) {
  using namespace sor_lvds;
  const bool a3_off = sink.bpc == 6 && !sink.fourth_pair;
  return SOR_LVDS_LINKACTA | SOR_LVDS_UPPER | SOR_LVDS_PD_TXCB | SOR_LVDS_PD_TXDB_ALL | (a3_off ? SOR_LVDS_PD_TXDA_3 : 0);
}

namespace {
constexpr uint32_t kLvdsLinkSpeed = 7;                  // 12.14: CLK_CNTRL DP_LINK_SPEED for LVDS
constexpr uint32_t kLvdsLaneCurrent = 0x40404040;       // step 9
constexpr uint32_t kLvdsRotClk = 2;                     // step 2
constexpr uint32_t kLvdsStateUpdate = 0x9f00, kLvdsStateActivate = 0x9f;   // step 3: update, then activate, the general, window and cursor state
constexpr uint32_t kLvdsLaneDelay = 15;                 // step 12
constexpr uint32_t kLvdsSubownerBoth = st1::SOR_STATE_ASY_SUBOWNER_MASK;   // step 13: SUBOWNER both subheads (SUBOWNER_BOTH 0x30 fills the field)
}  // namespace

// 12.14 step 13: head ownership (both subheads) and the state update; ATTACHED in SLEEP and SAFE; then NORMAL; then AWAKE.
int NvTegraSor::lvds_attach() {
  write(SOR_STATE1, (read(SOR_STATE1) & ~st1::SOR_STATE_ASY_SUBOWNER_MASK) | kLvdsSubownerBoth);
  state_update();
  write(SOR_SUPER_STATE1, ss1::SOR_SUPER_STATE_HEAD_MODE_SLEEP | ss1::SOR_SUPER_STATE_ATTACHED);
  super_update();
  if (!wait_for(SOR_TEST, tst::SOR_TEST_ATTACHED, tst::SOR_TEST_ATTACHED, 25, kSorSequenceTimeoutUs)) [[unlikely]] {
    fail("attach timed out");
    return E::kEtimedout;
  }
  write(SOR_SUPER_STATE1, read(SOR_SUPER_STATE1) | ss1::SOR_SUPER_STATE_MODE_NORMAL);
  super_update();
  write(SOR_SUPER_STATE1, read(SOR_SUPER_STATE1) | ss1::SOR_SUPER_STATE_HEAD_MODE_AWAKE);
  super_update();
  return wake_up();
}

// 12.14 enable, steps 1-14 (the panel prepared first and enabled last).
int NvTegraSor::lvds_program(NvTegraDc& dc) {
  namespace dco = dc_reg::DC_CMD_DISPLAY_POWER_CONTROL_;
  const NvTegraMode& mode = lvds_sink_.mode;
  int error = set_parent("sor", "safe");
  if (error != 0) [[unlikely]] return error;
  error = config_.panel->prepare();
  if (error != 0) [[unlikely]] {
    fail("panel prepare failed");
    return E::kEio;
  }
  panel_prepared_ = true;
  // 1.
  dc.locked([](NvTegraDc& d) {
    d.write(dc_reg::DC_DISP_DISP_TIMING_OPTIONS, dc_reg::DC_DISP_DISP_TIMING_OPTIONS_::VSYNC_H_POSITION(1));
    d.write(dc_reg::DC_CMD_DISPLAY_COMMAND, dc_reg::DC_CMD_DISPLAY_COMMAND_::DISP_CTRL_MODE_C_DISPLAY);
  });
  // 2.
  program_head_state(mode, lvds_sink_.bpc, st1::SOR_STATE_ASY_PROTOCOL_LVDS);
  write(SOR_CSTM, cstm::SOR_CSTM_ROTCLK(kLvdsRotClk) | cstm::SOR_CSTM_LVDS);
  error = dp_pwm();
  if (error != 0) [[unlikely]] return error;
  // 3, 4.
  dc.locked([](NvTegraDc& d) {
    d.write(dc_reg::DC_CMD_STATE_CONTROL, kLvdsStateUpdate);
    d.write(dc_reg::DC_CMD_STATE_CONTROL, kLvdsStateActivate);
    d.write(dc_reg::DC_CMD_DISPLAY_POWER_CONTROL, dco::PW0_ENABLE | dco::PW1_ENABLE | dco::PW2_ENABLE | dco::PW3_ENABLE | dco::PW4_ENABLE |
                                                      dco::PM0_ENABLE | dco::PM1_ENABLE);
  });
  error = dc_output(dc, true, st1::SOR_STATE_ASY_PROTOCOL_LVDS);
  if (error != 0) [[unlikely]] return error;
  // 5-9.
  update(layout_.pll3, pll3::SOR_PLL3_PLL_VDD_MODE_3V3, pll3::SOR_PLL3_PLL_VDD_MODE_1V8);
  write(layout_.pll1, pll1::SOR_PLL1_TERM_COMPOUT | pll1::SOR_PLL1_TMDS_TERM);
  write(layout_.pll2, (read(layout_.pll2) & ~pll2::SOR_PLL2_SEQ_PLLCAPPD_ENFORCE) | pll2::SOR_PLL2_SEQ_PLLCAPPD);
  write(SOR_LVDS, sor_lvds_value(lvds_sink_));
  write(SOR_LANE_DRIVE_CURRENT0, kLvdsLaneCurrent);
  // 10. The pads: everything down, the I/O pad on, 5 us, the bandgap, 20 us, the PLL, 200 us, the port.
  write(layout_.pll2, read(layout_.pll2) | pll2::SOR_PLL2_PORT_POWERDOWN | pll2::SOR_PLL2_BANDGAP_POWERDOWN | pll2::SOR_PLL2_SEQ_PLLCAPPD_ENFORCE);
  write(layout_.pll0, read(layout_.pll0) | pll0::SOR_PLL0_PWR | pll0::SOR_PLL0_VCOPD);
  write(layout_.padctl0, read(layout_.padctl0) | pad::SOR_DP_PADCTL_PAD_CAL_PD);
  error = io_pad(true);
  if (error != 0) [[unlikely]] return error;
  config_.time->delay_us(5);
  write(layout_.pll2, read(layout_.pll2) & ~pll2::SOR_PLL2_BANDGAP_POWERDOWN);
  config_.time->delay_us(20);
  write(layout_.pll0, read(layout_.pll0) & ~(pll0::SOR_PLL0_PWR | pll0::SOR_PLL0_VCOPD));
  write(layout_.pll2, read(layout_.pll2) & ~pll2::SOR_PLL2_SEQ_PLLCAPPD_ENFORCE);
  config_.time->delay_us(200);
  write(layout_.pll2, read(layout_.pll2) & ~pll2::SOR_PLL2_PORT_POWERDOWN);
  // 11, 12.
  write(SOR_SEQ_INST(0), inst::SOR_SEQ_INST_LANE_SEQ_RUN | inst::SOR_SEQ_INST_HALT);
  write(SOR_DP_SPARE0, spare::SOR_DP_SPARE_SEQ_ENABLE | spare::SOR_DP_SPARE_PANEL_INTERNAL | spare::SOR_DP_SPARE_MACRO_SOR_CLK);
  error = lane_sequence(true, kLvdsLaneDelay, 25);
  if (error != 0) [[unlikely]] return error;
  update(SOR_CLK_CNTRL, cc::SOR_CLK_CNTRL_DP_LINK_SPEED_MASK, cc::SOR_CLK_CNTRL_DP_LINK_SPEED(kLvdsLinkSpeed));
  // 13.
  error = lvds_attach();
  if (error != 0) [[unlikely]] return error;
  // 14. The single pixel clock at link speed 7, the SOR on its pad (macro) clock, power up, and the NORMAL mode.
  write(SOR_CLK_CNTRL, cc::SOR_CLK_CNTRL_DP_CLK_SEL_SINGLE_PCLK | cc::SOR_CLK_CNTRL_DP_LINK_SPEED(kLvdsLinkSpeed));
  error = set_parent("sor", "pad");
  if (error == 0) error = power_up();
  if (error != 0) [[unlikely]] return error;
  if (!wait_for(SOR_PWR, pwr::SOR_PWR_MODE_SAFE, 0, 25, kSorSequenceTimeoutUs)) [[unlikely]] {
    fail("normal mode timed out");
    return E::kEtimedout;
  }
  error = config_.panel->enable();
  if (error != 0) [[unlikely]] {
    fail("panel enable failed");
    return E::kEio;
  }
  panel_enabled_ = true;
  (void)status_.assign(lvds_sink_.bpc == 6 ? "running (LVDS, 18-bit)" : "running (LVDS, 24-bit)");
  return 0;
}

int NvTegraSor::enable_lvds(NvTegraDc& dc, const NvTegraSorLvdsSink& sink) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_ || !started_) [[unlikely]] return E::kEnodev;
  if (enabled_ || sleeping_) [[unlikely]] return E::kEbusy;
  const bool refused = !chip_->lvds || connector() != NvTegraSorConnector::Lvds || !dc.enabled() || dc.nvdisplay() || sink.mode.clock_khz == 0 ||
                       sink.mode.interlaced || !sor_head_timing(sink.mode).has_value() || (sink.bpc != 6 && sink.bpc != 8);
  if (refused) [[unlikely]] {
    fail("LVDS mode or panel not supported");
    return E::kEinval;
  }
  lvds_sink_ = sink;
  dc_ = &dc;
  hdmi_ = false;
  lvds_ = true;
  int error = runtime_resume();
  if (error != 0) [[unlikely]] return error;
  error = lvds_program(dc);
  if (error != 0) [[unlikely]] {
    const FixedString<96> reason = status_;
    (void)lvds_disable();
    status_ = reason;
    return error;
  }
  __atomic_store_n(&enabled_, true, __ATOMIC_RELEASE);
  return 0;
}

// 12.14 disable (also the undo of a failed enable): the panel off, detach, the head's SOR bits off, the safe clock, the SOR powered down with the
// tail of 16, the pad off, the panel unprepared, the clock off and the reset asserted. The first failure is returned.
int NvTegraSor::lvds_disable() {
  int result = 0;
  if (panel_enabled_) {
    config_.panel->disable();
    panel_enabled_ = false;
  }
  if (read(SOR_TEST) & tst::SOR_TEST_ATTACHED) result = detach();
  write(SOR_STATE1, 0);
  state_update();
  if (dc_) {
    const int error = dc_output(*dc_, false, 0);
    if (result == 0) result = error;
  }
  const int parent = set_parent("sor", "safe");
  if (result == 0) result = parent;
  const int down = power_down();
  if (result == 0) result = down;
  (void)io_pad(false);
  if (panel_prepared_) {
    config_.panel->unprepare();
    panel_prepared_ = false;
  }
  runtime_suspend();
  return result;
}

// --- CRC, pad clock, poll, sleep

int NvTegraSor::read_crc(uint32_t* crc) {
  kernel::ScopedMutex guard(mutex_);
  if (!enabled_ || !crc) [[unlikely]] return E::kEinval;
  write(SOR_STATE1, read(SOR_STATE1) & ~st1::SOR_STATE_ASY_CRC_MODE_MASK);
  write(SOR_CRC_CNTRL, read(SOR_CRC_CNTRL) | SOR_CRC_CNTRL_::SOR_CRC_CNTRL_ENABLE);
  write(SOR_TEST, read(SOR_TEST) & ~tst::SOR_TEST_CRC_POST_SERIALIZE);
  if (!wait_for(SOR_CRCA, crca::SOR_CRCA_VALID, crca::SOR_CRCA_VALID, 100, kSorCrcTimeoutUs)) [[unlikely]] {
    fail("CRC timed out");
    return E::kEtimedout;
  }
  write(SOR_CRCA, crca::SOR_CRCA_RESET);
  *crc = read(SOR_CRCB);
  return 0;
}

int NvTegraSor::set_pad_clock_parent(uint32_t parent) {
  kernel::ScopedMutex guard(mutex_);
  if (!powered_ || parent > 1) [[unlikely]] return E::kEinval;
  update(SOR_CLK_CNTRL, cc::SOR_CLK_CNTRL_DP_CLK_SEL_MASK, parent ? cc::SOR_CLK_CNTRL_DP_CLK_SEL_SINGLE_DPCLK : cc::SOR_CLK_CNTRL_DP_CLK_SEL_SINGLE_PCLK);
  return 0;
}

Optional<uint32_t> NvTegraSor::pad_clock_parent() {
  kernel::ScopedMutex guard(mutex_);
  if (!powered_) [[unlikely]] return Optional<uint32_t>();
  // SINGLE_PCLK and DIFF_PCLK are parent 0, SINGLE_DPCLK and DIFF_DPCLK parent 1 (bit 1 of DP_CLK_SEL).
  return (read(SOR_CLK_CNTRL) & cc::SOR_CLK_CNTRL_DP_CLK_SEL_SINGLE_DPCLK) ? 1u : 0u;
}

void NvTegraSor::poll() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!attached_ && powered_ && enabled_ && hdmi_ && chip_->audio) (void)acknowledge();
    // HDMI 2.0: the sink's scrambling every 5 s; a sink that lost it (or does not answer) is set up again.
    if (enabled_ && hdmi_ && scrambling_ && config_.time->now_us() - scdc_checked_us_ >= kSorScdcRecheckUs) {
      scdc_checked_us_ = config_.time->now_us();
      uint8_t value = 0;
      if (!scdc_read(kScdcScramblerStatus, &value) || !(value & kScdcScramblingStatus)) {
        ++scdc_redone_;
        if (!scdc_write(kScdcTmdsConfig, kScdcClockRatio40 | kScdcScramblingEnable)) (void)status_.assign("running (HDMI 2.0, SCDC not answering)");
      }
    }
  }
  if (work_started_) (void)work_.pump();
}

void NvTegraSor::suspend() {
  kernel::ScopedMutex guard(mutex_);
  if (sleeping_) return;
  resume_enabled_ = enabled_;
  if (enabled_) (void)disable_locked();
  sleeping_ = true;
}

int NvTegraSor::resume() {
  NvTegraDc* dc;
  bool hdmi;
  NvTegraSorHdmiSink hdmi_sink;
  NvTegraSorDpSink dp_sink;
  NvTegraSorLvdsSink lvds_sink;
  bool lvds;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!sleeping_) return 0;
    sleeping_ = false;
    if (!resume_enabled_) return 0;
    resume_enabled_ = false;
    dc = dc_;
    hdmi = hdmi_;
    hdmi_sink = hdmi_sink_;
    dp_sink = dp_sink_;
    lvds_sink = lvds_sink_;
    lvds = lvds_;
  }
  if (!dc) [[unlikely]] return E::kEinval;
  if (lvds) return enable_lvds(*dc, lvds_sink);
  return hdmi ? enable_hdmi(*dc, hdmi_sink) : enable_dp(*dc, dp_sink);
}

}  // namespace hardware::nv_tegra
