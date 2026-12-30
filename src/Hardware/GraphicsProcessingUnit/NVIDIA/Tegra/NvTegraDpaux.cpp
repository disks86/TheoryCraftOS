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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDpaux.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;
using driver::ResourceStatus;
using namespace dpaux_reg;
namespace ctl = DPAUX_DP_AUXCTL_;
namespace stat = DPAUX_DP_AUXSTAT_;
namespace intr = DPAUX_INTR_AUX_;
namespace pad = DPAUX_HYBRID_PADCTL_;

constexpr uint32_t kAllInterrupts = intr::DPAUX_INTR_AUX_DONE | intr::DPAUX_INTR_IRQ_EVENT | intr::DPAUX_INTR_UNPLUG_EVENT | intr::DPAUX_INTR_PLUG_EVENT;
constexpr uint64_t kParentHz = 270'000'000;
constexpr uint32_t kDoneTimeoutUs = 250'000;
constexpr uint32_t kDpcdTries = 32;
constexpr uint32_t kDpcdRetryUs = 500;

uint32_t load_le(const uint8_t* bytes, uint32_t count) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < count; ++i) value |= uint32_t{bytes[i]} << (8 * i);
  return value;
}

}  // namespace

uint32_t dpaux_drvi(NvTegraSoc soc) {
  switch (soc) {
    case NvTegraSoc::Tegra124:
    case NvTegraSoc::Tegra132: return 0x18;
    case NvTegraSoc::Tegra210:
    case NvTegraSoc::Tegra186: return 0x30;
    case NvTegraSoc::Tegra194: return 0x2C;
    default: return 0;
  }
}

uint32_t dpaux_padctl(NvTegraSoc soc, NvTegraDpauxPadMode mode) {
  const uint32_t common = pad::DPAUX_HYBRID_PADCTL_AUX_CMH(2) | pad::DPAUX_HYBRID_PADCTL_AUX_DRVZ(4) | pad::DPAUX_HYBRID_PADCTL_AUX_DRVI(dpaux_drvi(soc));
  if (mode == NvTegraDpauxPadMode::Aux) return common | pad::DPAUX_HYBRID_PADCTL_AUX_INPUT_RCV | pad::DPAUX_HYBRID_PADCTL_MODE_AUX;
  return pad::DPAUX_HYBRID_PADCTL_I2C_SDA_INPUT_RCV | pad::DPAUX_HYBRID_PADCTL_I2C_SCL_INPUT_RCV | common | pad::DPAUX_HYBRID_PADCTL_MODE_I2C;
}

NvTegraDpaux::~NvTegraDpaux() {
  if (attached_) {
    config_.interrupts->detach(config_.interrupt_number, &interrupt_routine, this);
    attached_ = false;
  }
}

bool NvTegraDpaux::initialize(const Config& config) {
  if (initialized_ || !config.device || !config.soc || !config.registers || !config.time) [[unlikely]] return false;
  if (dpaux_drvi(config.soc->soc) == 0 || config.registers->length() < uint64_t{DPAUX_SCRATCH_REG2 + 1} * 4) [[unlikely]] return false;
  config_ = config;
  initialized_ = true;
  (void)status_.assign("off");
  return true;
}

uint32_t NvTegraDpaux::read(uint32_t word) { return config_.registers->read32(uint64_t{word} * 4); }

void NvTegraDpaux::write(uint32_t word, uint32_t value) { config_.registers->write32(uint64_t{word} * 4, value); }

int NvTegraDpaux::resource_error(const char* what, StringView name, ResourceStatus status) {
  status_.clear();
  (void)status_.append("dpaux: ");
  (void)status_.append(what);
  (void)status_.append(" ");
  (void)status_.append(name);
  (void)status_.append(": ");
  (void)status_.append(driver::resource_status_name(status));
  return status == ResourceStatus::Timeout ? E::kEtimedout : E::kEio;
}

// 15.1 resume: clocks on ("parent", then the module clock "dpaux"), 1-2 ms, reset released, 1-2 ms.
int NvTegraDpaux::power_up() {
  if (powered_) return 0;
  driver::IResourceControl* r = config_.resources;
  const driver::PlatformDevice& d = *config_.device;
  if (r) {
    auto ok = [](ResourceStatus s) { return s == ResourceStatus::Ok || s == ResourceStatus::Unsupported; };
    ResourceStatus s = r->clock_enable(d, "parent");
    if (!ok(s)) [[unlikely]] return resource_error("clock", "parent", s);
    s = r->clock_enable(d, "dpaux");
    if (!ok(s)) [[unlikely]] {
      (void)r->clock_disable(d, "parent");
      return resource_error("clock", "dpaux", s);
    }
    config_.time->delay_us(1000);
    s = r->reset_release(d, "dpaux");
    if (!ok(s)) [[unlikely]] {
      (void)r->clock_disable(d, "dpaux");
      (void)r->clock_disable(d, "parent");
      return resource_error("reset", "dpaux", s);
    }
    config_.time->delay_us(1000);
  }
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  return 0;
}

// 15.1 suspend: reset asserted, 1-2 ms, clocks off.
void NvTegraDpaux::power_down() {
  if (!powered_) return;
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  driver::IResourceControl* r = config_.resources;
  if (!r) return;
  const driver::PlatformDevice& d = *config_.device;
  (void)r->reset_assert(d, "dpaux");
  config_.time->delay_us(1000);
  (void)r->clock_disable(d, "dpaux");
  (void)r->clock_disable(d, "parent");
}

void NvTegraDpaux::write_padctl(NvTegraDpauxPadMode mode) {
  write(DPAUX_HYBRID_PADCTL, dpaux_padctl(config_.soc->soc, mode));
  write(DPAUX_HYBRID_SPARE, read(DPAUX_HYBRID_SPARE) & ~DPAUX_HYBRID_SPARE_::DPAUX_HYBRID_SPARE_PAD_POWER_DOWN);
  mode_ = mode;
  pad_powered_ = true;
}

int NvTegraDpaux::start() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (started_ || sleeping_) [[unlikely]] return E::kEbusy;
  int error = power_up();
  if (error != 0) [[unlikely]] return error;
  driver::IResourceControl* r = config_.resources;
  if (r) {
    const driver::PlatformDevice& d = *config_.device;
    const ResourceStatus s = r->clock_set_rate(d, "parent", kParentHz);
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] {
      error = resource_error("clock rate", "parent", s);
      power_down();
      return error;
    }
    const ResourceStatus v = r->supply_enable(d, "vdd");   // optional (4.2)
    if (v != ResourceStatus::Ok && v != ResourceStatus::NotFound && v != ResourceStatus::Unsupported) [[unlikely]] {
      error = resource_error("supply", "vdd", v);
      power_down();
      return error;
    }
    vdd_on_ = v == ResourceStatus::Ok;
  }
  write_padctl(NvTegraDpauxPadMode::I2c);
  if (config_.interrupts && config_.has_interrupt && !attached_) {
    attached_ = config_.interrupts->attach(config_.interrupt_number, config_.interrupt_level, config_.interrupt_active_high, &interrupt_routine, this, "tegra-dpaux");
  }
  write(DPAUX_INTR_EN_AUX, kAllInterrupts);
  write(DPAUX_INTR_AUX, kAllInterrupts);
  started_ = true;
  (void)status_.assign(attached_ ? "running, interrupts" : "running, polled");
  return 0;
}

void NvTegraDpaux::stop() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  write(DPAUX_INTR_EN_AUX, 0);
  if (attached_) {
    config_.interrupts->detach(config_.interrupt_number, &interrupt_routine, this);
    attached_ = false;
  }
  write(DPAUX_HYBRID_SPARE, read(DPAUX_HYBRID_SPARE) | DPAUX_HYBRID_SPARE_::DPAUX_HYBRID_SPARE_PAD_POWER_DOWN);
  pad_powered_ = false;
  if (vdd_on_ && config_.resources) (void)config_.resources->supply_disable(*config_.device, "vdd");
  vdd_on_ = false;
  power_down();
  started_ = false;
  (void)status_.assign("off");
}

int NvTegraDpaux::set_pad_mode(NvTegraDpauxPadMode mode) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return E::kEnodev;
  write_padctl(mode);
  return 0;
}

int NvTegraDpaux::power_down_pad() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return E::kEnodev;
  write(DPAUX_HYBRID_SPARE, read(DPAUX_HYBRID_SPARE) | DPAUX_HYBRID_SPARE_::DPAUX_HYBRID_SPARE_PAD_POWER_DOWN);
  pad_powered_ = false;
  return 0;
}

bool NvTegraDpaux::interrupt_routine(void* context) { return static_cast<NvTegraDpaux*>(context)->acknowledge(); }

// 12.12 interrupts: DPAUX_INTR_AUX written back; AUX_DONE completes the transfer in progress; the plug events and the sink IRQ are counted.
bool NvTegraDpaux::acknowledge() {
  if (!__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) return false;
  const uint32_t status = read(DPAUX_INTR_AUX);
  if ((status & kAllInterrupts) == 0) return false;
  write(DPAUX_INTR_AUX, status);
  __atomic_add_fetch(&plugs_, (status & intr::DPAUX_INTR_PLUG_EVENT) ? 1 : 0, __ATOMIC_ACQ_REL);
  __atomic_add_fetch(&unplugs_, (status & intr::DPAUX_INTR_UNPLUG_EVENT) ? 1 : 0, __ATOMIC_ACQ_REL);
  __atomic_add_fetch(&irqs_, (status & intr::DPAUX_INTR_IRQ_EVENT) ? 1 : 0, __ATOMIC_ACQ_REL);
  if (status & intr::DPAUX_INTR_AUX_DONE) __atomic_store_n(&done_, true, __ATOMIC_RELEASE);
  return true;
}

void NvTegraDpaux::poll() {
  kernel::ScopedMutex guard(mutex_);
  if (started_ && !attached_) (void)acknowledge();
}

bool NvTegraDpaux::hot_plug_detected() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return false;
  return (read(DPAUX_DP_AUXSTAT) & stat::DPAUX_DP_AUXSTAT_HPD_STATUS) != 0;
}

int NvTegraDpaux::transfer(NvTegraAuxMessage& m) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return E::kEnodev;
  if (m.size > kAuxMaxBytes) [[unlikely]] return E::kEinval;
  const uint8_t base = static_cast<uint8_t>(m.request & ~kAuxI2cMot);
  const bool mot = (m.request & kAuxI2cMot) != 0;
  const bool i2c = base == kAuxI2cWrite || base == kAuxI2cRead || base == kAuxI2cWriteStatusUpdate;
  const bool native = base == kAuxNativeWrite || base == kAuxNativeRead;
  if ((!i2c && !native) || (native && mot)) [[unlikely]] return E::kEinval;
  // 1: a zero-byte message only for I2C (address only).
  if (m.size == 0 && !i2c) [[unlikely]] return E::kEinval;
  uint32_t value = m.size == 0 ? ctl::DPAUX_DP_AUXCTL_CMD_ADDRESS_ONLY : ctl::DPAUX_DP_AUXCTL_CMDLEN(m.size - 1);
  // 2: the command.
  switch (base) {
    case kAuxI2cWrite: value |= mot ? ctl::DPAUX_DP_AUXCTL_CMD_MOT_WR : ctl::DPAUX_DP_AUXCTL_CMD_I2C_WR; break;
    case kAuxI2cRead: value |= mot ? ctl::DPAUX_DP_AUXCTL_CMD_MOT_RD : ctl::DPAUX_DP_AUXCTL_CMD_I2C_RD; break;
    case kAuxI2cWriteStatusUpdate: value |= mot ? ctl::DPAUX_DP_AUXCTL_CMD_MOT_RQ : ctl::DPAUX_DP_AUXCTL_CMD_I2C_RQ; break;
    case kAuxNativeWrite: value |= ctl::DPAUX_DP_AUXCTL_CMD_AUX_WR; break;
    default: value |= ctl::DPAUX_DP_AUXCTL_CMD_AUX_RD; break;
  }
  const bool is_read = (base & kAuxI2cRead) != 0;   // native read 0x9 and I2C read 0x1
  // 3: address and command.
  write(DPAUX_DP_AUXADDR, m.address);
  write(DPAUX_DP_AUXCTL, value);
  // 4: write data, little-endian words.
  if (!is_read) {
    for (uint32_t i = 0; i < m.size; i += 4) {
      const uint32_t n = m.size - i < 4 ? m.size - i : 4;
      write(DPAUX_DP_AUXDATA_WRITE(i / 4), load_le(m.buffer + i, n));
    }
  }
  // 5, 6: start, wait for AUX_DONE.
  __atomic_store_n(&done_, false, __ATOMIC_RELEASE);
  write(DPAUX_DP_AUXCTL, read(DPAUX_DP_AUXCTL) | ctl::DPAUX_DP_AUXCTL_TRANSACTREQ);
  const bool done = driver::IRegisterSpace::poll(*config_.time, kDoneTimeoutUs, 50, [&] {
    if (!attached_) (void)acknowledge();
    return __atomic_load_n(&done_, __ATOMIC_ACQUIRE);
  });
  if (!done) [[unlikely]] return E::kEtimedout;
  // 7: status, errors cleared.
  const uint32_t status = read(DPAUX_DP_AUXSTAT);
  write(DPAUX_DP_AUXSTAT, 0xF00);
  if (status & stat::DPAUX_DP_AUXSTAT_TIMEOUT_ERROR) [[unlikely]] return E::kEtimedout;
  if (status & (stat::DPAUX_DP_AUXSTAT_RX_ERROR | stat::DPAUX_DP_AUXSTAT_SINKSTAT_ERROR | stat::DPAUX_DP_AUXSTAT_NO_STOP_ERROR)) [[unlikely]] return E::kEio;
  // 8: the reply.
  switch ((status & stat::DPAUX_DP_AUXSTAT_REPLY_TYPE_MASK) >> 16) {
    case 0: m.reply = NvTegraAuxReply::Ack; break;
    case 1: m.reply = NvTegraAuxReply::Nack; break;
    case 2: m.reply = NvTegraAuxReply::Defer; break;
    case 4: m.reply = NvTegraAuxReply::I2cNack; break;
    case 8: m.reply = NvTegraAuxReply::I2cDefer; break;
    default: [[unlikely]] return E::kEio;   // no other reply type exists
  }
  if (m.size == 0 || m.reply != NvTegraAuxReply::Ack) return 0;
  if (!is_read) return static_cast<int>(m.size);
  // 9: reads must return the size asked for, else the caller retries.
  const uint32_t count = status & stat::DPAUX_DP_AUXSTAT_REPLY_MASK;
  if (count != m.size) return E::kEbusy;
  for (uint32_t i = 0; i < count; i += 4) {
    const uint32_t word = read(DPAUX_DP_AUXDATA_READ(i / 4));
    for (uint32_t b = 0; b < 4 && i + b < count; ++b) m.buffer[i + b] = static_cast<uint8_t>(word >> (8 * b));
  }
  return static_cast<int>(count);
}

int NvTegraDpaux::dpcd_transfer(uint8_t request, uint32_t address, uint8_t* data, uint32_t size) {
  for (uint32_t tries = 0; tries < kDpcdTries; ++tries) {
    NvTegraAuxMessage m;
    m.request = request;
    m.address = address;
    m.size = size;
    if (request == kAuxNativeWrite) {
      for (uint32_t i = 0; i < size; ++i) m.buffer[i] = data[i];
    }
    const int result = transfer(m);
    if (result == E::kEbusy || (result >= 0 && m.reply == NvTegraAuxReply::Defer)) {
      config_.time->delay_us(kDpcdRetryUs);
      continue;
    }
    if (result < 0 || m.reply != NvTegraAuxReply::Ack || static_cast<uint32_t>(result) != size) [[unlikely]] return E::kEio;
    if (request == kAuxNativeRead) {
      for (uint32_t i = 0; i < size; ++i) data[i] = m.buffer[i];
    }
    return 0;
  }
  return E::kEtimedout;
}

bool NvTegraDpaux::dpcd_read(uint32_t address, ByteView out) {
  for (uint64_t offset = 0; offset < out.size(); offset += kAuxMaxBytes) {
    const uint32_t n = static_cast<uint32_t>(out.size() - offset < kAuxMaxBytes ? out.size() - offset : kAuxMaxBytes);
    uint8_t chunk[kAuxMaxBytes] = {};
    if (dpcd_transfer(kAuxNativeRead, address + static_cast<uint32_t>(offset), chunk, n) != 0) [[unlikely]] return false;
    (void)out.subview(offset, n).copy_from(ConstByteView(chunk).first(n));
  }
  return true;
}

bool NvTegraDpaux::dpcd_write(uint32_t address, ConstByteView data) {
  for (uint64_t offset = 0; offset < data.size(); offset += kAuxMaxBytes) {
    const uint32_t n = static_cast<uint32_t>(data.size() - offset < kAuxMaxBytes ? data.size() - offset : kAuxMaxBytes);
    uint8_t chunk[kAuxMaxBytes] = {};
    (void)ByteView(chunk).first(n).copy_from(data.subview(offset, n));
    if (dpcd_transfer(kAuxNativeWrite, address + static_cast<uint32_t>(offset), chunk, n) != 0) [[unlikely]] return false;
  }
  return true;
}

void NvTegraDpaux::suspend() {
  bool was_started;
  {
    kernel::ScopedMutex guard(mutex_);
    if (sleeping_) return;
    was_started = started_;
  }
  if (was_started) stop();
  kernel::ScopedMutex guard(mutex_);
  resume_started_ = was_started;
  sleeping_ = true;
}

int NvTegraDpaux::resume() {
  NvTegraDpauxPadMode mode;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!sleeping_) return 0;
    sleeping_ = false;
    if (!resume_started_) return 0;
    resume_started_ = false;
    mode = mode_;
  }
  int error = start();
  if (error != 0) [[unlikely]] return error;
  if (mode == NvTegraDpauxPadMode::Aux) error = set_pad_mode(mode);
  return error;
}

}  // namespace hardware::nv_tegra
