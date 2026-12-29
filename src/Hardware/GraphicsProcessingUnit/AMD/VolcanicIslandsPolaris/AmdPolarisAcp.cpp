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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAcp.hpp"

namespace hardware::amd_polaris {
namespace {

using namespace acp;

// 13.4: the streams, their channels, ports, default banks, byte counters (high, low) and Stoney resolution bits.
constexpr AcpStreamLayout kLayouts[kAcpStreamCount] = {
    {true, 12, 13, kPortSpeaker, 1, 0x51B1, 0x51B2, 1},       // speaker playback
    {false, 15, 14, kPortMicrophone, 5, 0x51F4, 0x51F5, 0},   // capture
    {true, 8, 9, kPortBtOut, 0, 0x51B3, 0x51B4, 2},           // Bluetooth out
    {false, 11, 10, kPortBtIn, 0, 0x51B5, 0x51B6, 2},         // Bluetooth in
    {true, 4, 5, kPortSpeaker2, 0, 0x51F6, 0x51F7, -1},       // second speaker
};

constexpr uint32_t div_round_up(uint32_t value, uint32_t unit) { return (value + unit - 1) / unit; }

}  // namespace

const char* acp_status_name(AcpStatus status) {
  switch (status) {
    case AcpStatus::Done: return "done";
    case AcpStatus::NotPresent: return "no ACP on this chip";
    case AcpStatus::BarTooSmall: return "register BAR too small for the ACP";
    case AcpStatus::WrongState: return "wrong state";
    case AcpStatus::BadArgument: return "bad argument";
    case AcpStatus::PowerFailed: return "SMU power message failed";
    case AcpStatus::ResetTimeout: return "soft reset acknowledge timeout";
    case AcpStatus::ClockTimeout: return "clock status timeout";
    case AcpStatus::BankTimeout: return "SRAM bank status timeout";
    case AcpStatus::ChannelTimeout: return "DMA channel reset timeout";
  }
  return "unknown";
}

const AcpStreamLayout& acp_stream_layout(AcpStream stream) {
  const uint32_t index = static_cast<uint32_t>(stream);
  return kLayouts[index < kAcpStreamCount ? index : 0];
}

AcpChildLayout acp_child_layout(Chip chip, bool jadeite) {
  AcpChildLayout layout{};
  layout.dma_window_end = kDmaWindowEnd;
  layout.interrupt_source = kInterruptSource;
  layout.i2s[0] = {0x14840, 0x148B4, 0x6C, 0x68, true, false};    // speaker playback
  layout.i2s[1] = {0x148B8, 0x1496C, 0xAC, 0xA8, false, true};    // capture
  layout.i2s[2] = {0x14970, 0x14A24, 0xAC, 0xA8, true, true};     // Bluetooth
  layout.i2s_count = 3;
  layout.sixteen_bit_quirk = chip == Chip::Stoney;
  if (chip == Chip::Stoney && jadeite) {
    // One combined playback / capture device; 13.4 does not say which window it uses: the speaker window (a gap of the status file).
    layout.i2s[0].capture = true;
    layout.i2s_count = 1;
  }
  layout.min_rate = 8000;
  layout.max_playback_rate = 96000;
  layout.max_capture_rate = 48000;
  return layout;
}

// ------------------------------------------------------------------------------------------------------------------- power, reset

AcpStatus AmdPolarisAcp::power(bool on) {
  const amd_fw::SmuStatus status = access_.smc_message(on ? kSmuAcpPowerOn : kSmuAcpPowerOff, 0, false);
  if (status != amd_fw::SmuStatus::Ok) [[unlikely]] return AcpStatus::PowerFailed;
  return AcpStatus::Done;
}

bool AmdPolarisAcp::wait_soft_reset_done() {
  return driver::IRegisterSpace::poll(access_.time(), uint64_t{kResetPolls} * kResetPollIntervalUs, kResetPollIntervalUs,
                                      [&] { return (access_.read(kSoftReset) & kSoftResetAudDone) != 0; });
}

bool AmdPolarisAcp::wait_clock(bool running) {
  const uint32_t wanted = running ? kClockRunning : 0u;
  return driver::IRegisterSpace::poll(access_.time(), uint64_t{kResetPolls} * kResetPollIntervalUs, kResetPollIntervalUs,
                                      [&] { return (access_.read(kStatus) & kClockRunning) == wanted; });
}

AcpStatus AmdPolarisAcp::bring_up_locked() {
  access_.update(kSoftReset, kSoftResetAud, kSoftResetAud);
  if (!wait_soft_reset_done()) [[unlikely]] return AcpStatus::ResetTimeout;
  access_.update(kControl, kClkEn, kClkEn);
  if (!wait_clock(true)) [[unlikely]] return AcpStatus::ClockTimeout;
  access_.update(kSoftReset, kSoftResetAud, 0);
  return AcpStatus::Done;
}

AcpStatus AmdPolarisAcp::shut_down_locked() {
  access_.update(kSoftReset, kSoftResetAud, kSoftResetAud);
  if (!wait_soft_reset_done()) [[unlikely]] return AcpStatus::ResetTimeout;
  access_.update(kControl, kClkEn, 0);
  // The audio driver's form: the clock bit must go to 0 (the GPU driver's hw_fini waits for 1, a copy of the bring-up test).
  if (!wait_clock(false)) [[unlikely]] return AcpStatus::ClockTimeout;
  return AcpStatus::Done;
}

AcpStatus AmdPolarisAcp::set_bank_locked(uint32_t bank, bool on) {
  const bool high = bank >= 32;
  const uint32_t request = high ? kMemShutDownReqHi : kMemShutDownReqLo;
  const uint32_t status = high ? kMemShutDownStsHi : kMemShutDownStsLo;
  const uint32_t all = high ? 0xFFFFu : 0xFFFFFFFFu;
  const uint32_t bit = 1u << (bank & 31);
  access_.update(request, bit, on ? 0u : bit);
  const bool settled = driver::IRegisterSpace::poll(access_.time(), uint64_t{kResetPolls} * kResetPollIntervalUs, kResetPollIntervalUs,
                                                    [&] { return (access_.read(status) & all) == all; });
  if (!settled) [[unlikely]] return AcpStatus::BankTimeout;
  return AcpStatus::Done;
}

AcpStatus AmdPolarisAcp::dma_setup_locked() {
  access_.write(kAxi2DagbOnionCntl, kAxi2DagbValue);
  access_.write(kAxi2DagbGarlicCntl, kAxi2DagbValue);
  access_.write(kDagbBaseAddrGrp1, (kPageTableAcpAddress & kDagbBaseMask) | kDagbSnoop | kDagbTargetMemory | kDagbGroupEnable);
  access_.write(kDagbPageSizeGrp1, kDagbPageSize4K);
  access_.write(kDmaDescBaseAddr, kDescriptorBase);
  access_.write(kDmaDescMaxNumDscr, kDescriptorLimit);
  access_.write(kExternalIntrCntl, kIocMask);
  if (access_.info().chip == Chip::Carrizo) {
    // Carrizo powers SRAM banks 1 to 47 down until a stream needs them; Stoney keeps them on.
    for (uint32_t bank = 1; bank < kSramBanks; ++bank) {
      const AcpStatus status = set_bank_locked(bank, false);
      if (status != AcpStatus::Done) [[unlikely]] return status;
    }
  }
  access_.update(kBtUartPadSel, 1u, config_.bt_uart_pads ? 0u : 1u);
  access_.write(kExternalIntrEnb, 1u);
  return AcpStatus::Done;
}

AcpStatus AmdPolarisAcp::start() {
  if (!present(access_.info().chip)) [[unlikely]] return AcpStatus::NotPresent;
  kernel::ScopedMutex guard(mutex_);
  if (running_ || path_ == AcpPath::HdAudio) [[unlikely]] return AcpStatus::WrongState;
  if (access_.bar().length() < kMinimumBarBytes) [[unlikely]] return AcpStatus::BarTooSmall;
  if (access_.read(kAzaliaI2sSelect) != 0) {
    // The board routes audio through HD audio: no audio devices, the ACP powered off.
    const AcpStatus off = power(false);
    if (off != AcpStatus::Done) [[unlikely]] return off;
    path_ = AcpPath::HdAudio;
    return AcpStatus::Done;
  }
  path_ = AcpPath::I2s;
  const AcpStatus on = power(true);
  if (on != AcpStatus::Done) [[unlikely]] return on;
  const AcpStatus up = bring_up_locked();
  if (up != AcpStatus::Done) [[unlikely]] return up;
  const AcpStatus dma = dma_setup_locked();
  if (dma != AcpStatus::Done) [[unlikely]] return dma;
  for (StreamState& stream : streams_) stream = StreamState{};
  running_ = true;
  return AcpStatus::Done;
}

AcpStatus AmdPolarisAcp::stop() {
  kernel::ScopedMutex guard(mutex_);
  if (path_ == AcpPath::HdAudio) {
    path_ = AcpPath::Unknown;
    return AcpStatus::Done;
  }
  if (!running_) [[unlikely]] return AcpStatus::WrongState;
  AcpStatus result = stop_all_locked();
  access_.write(kExternalIntrEnb, 0);
  const AcpStatus down = shut_down_locked();
  if (result == AcpStatus::Done) result = down;
  const AcpStatus off = power(false);
  if (result == AcpStatus::Done) result = off;
  running_ = false;
  for (StreamState& stream : streams_) stream = StreamState{};
  return result;
}

AcpStatus AmdPolarisAcp::suspend() {
  if (path_ == AcpPath::HdAudio) {
    kernel::ScopedMutex guard(mutex_);
    if (suspended_) [[unlikely]] return AcpStatus::WrongState;
    const AcpStatus on = power(true);
    if (on != AcpStatus::Done) [[unlikely]] return on;
    suspended_ = true;
    return AcpStatus::Done;
  }
  if (!running_) [[unlikely]] return AcpStatus::WrongState;
  const AcpStatus stopped = stop();
  suspended_ = true;
  return stopped;
}

AcpStatus AmdPolarisAcp::resume() {
  if (!suspended_) [[unlikely]] return AcpStatus::WrongState;
  suspended_ = false;
  if (path_ == AcpPath::HdAudio) {
    kernel::ScopedMutex guard(mutex_);
    return power(false);
  }
  return start();
}

AcpStatus AmdPolarisAcp::set_bank_power(uint32_t bank, bool on) {
  if (bank >= kSramBanks) [[unlikely]] return AcpStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return AcpStatus::WrongState;
  return set_bank_locked(bank, on);
}

// ------------------------------------------------------------------------------------------------------------------- SRAM, channels

void AmdPolarisAcp::sram_write_locked(uint32_t offset, uint32_t value) {
  access_.write(kSrbmTargIdxAddr, offset);
  access_.write(kSrbmTargIdxData, value);
}

void AmdPolarisAcp::write_descriptor_locked(uint32_t index, const AcpDescriptor& descriptor) {
  const uint32_t base = index * kDescriptorBytes;
  sram_write_locked(base + 0, descriptor.source);
  sram_write_locked(base + 4, descriptor.destination);
  sram_write_locked(base + 8, descriptor.transfer);
  sram_write_locked(base + 12, descriptor.reserved);
}

void AmdPolarisAcp::configure_channel_locked(uint32_t channel, uint32_t first, uint32_t count, bool high_priority) {
  access_.update(kDmaCntl0 + channel, kDmaChRun, 0);
  access_.write(kDmaDscrStrtIdx0 + channel, first & kDescriptorIndexMask);
  access_.write(kDmaDscrCnt0 + channel, count & kDescriptorIndexMask);
  access_.write(kDmaPrio0 + channel, high_priority ? 1u : 0u);
}

void AmdPolarisAcp::start_channel_locked(uint32_t channel, bool ioc, bool circular) {
  access_.write(kDagbAtuCtrl, 1);
  const uint32_t bits = kDmaChRun | (ioc ? kDmaChIocEn : 0u) | (circular ? kCircularDmaEn : 0u);
  access_.update(kDmaCntl0 + channel, kDmaChRun | kDmaChIocEn | kCircularDmaEn | kDmaChRst, bits);
}

AcpStatus AmdPolarisAcp::stop_channel_locked(uint32_t channel) {
  access_.update(kDmaCntl0 + channel, kDmaChRun | kDmaChIocEn, 0);
  const uint32_t bit = 1u << channel;
  if ((access_.read(kDmaChSts) & bit) == 0) return AcpStatus::Done;
  access_.update(kDmaCntl0 + channel, kDmaChRst, kDmaChRst);
  const bool idle = driver::IRegisterSpace::poll(access_.time(), uint64_t{kChannelPolls} * kChannelPollIntervalUs, kChannelPollIntervalUs,
                                                 [&] { return (access_.read(kDmaChSts) & bit) == 0; });
  access_.update(kDmaCntl0 + channel, kDmaChRst, 0);
  if (!idle) [[unlikely]] return AcpStatus::ChannelTimeout;
  return AcpStatus::Done;
}

uint64_t AmdPolarisAcp::counter_locked(const AcpStreamLayout& layout) {
  // The halves are separate registers: read high, low, high again, and the low half once more if the high half moved between.
  uint32_t high = access_.read(layout.counter_high);
  uint32_t low = access_.read(layout.counter_low);
  const uint32_t again = access_.read(layout.counter_high);
  if (again != high) {
    high = again;
    low = access_.read(layout.counter_low);
  }
  return (uint64_t{high} << 32) | low;
}

// ------------------------------------------------------------------------------------------------------------------- streams

AcpStatus AmdPolarisAcp::configure_stream(AcpStream stream, const AcpStreamConfig& stream_config, ArrayView<const uint64_t> pages) {
  const uint32_t index = static_cast<uint32_t>(stream);
  if (index >= kAcpStreamCount) [[unlikely]] return AcpStatus::BadArgument;
  const AcpStreamLayout& layout = kLayouts[index];
  const bool stoney = access_.info().chip == Chip::Stoney;
  const uint32_t period = stream_config.period_bytes;
  const uint32_t max_period = stoney ? 4096u : 16384u;
  if (period < 1024 || period > max_period) [[unlikely]] return AcpStatus::BadArgument;
  if (stream_config.sixteen_bit && (!stoney || layout.resolution_bit < 0)) [[unlikely]] return AcpStatus::BadArgument;
  const uint32_t buffer = period * 2;
  const uint32_t page_count = div_round_up(buffer, kPageBytes);
  if (stream_config.page_offset > kPageTableEntries || page_count > kPageTableEntries - stream_config.page_offset) [[unlikely]] {
    return AcpStatus::BadArgument;
  }
  if (pages.size() < page_count) [[unlikely]] return AcpStatus::BadArgument;
  for (uint64_t i = 0; i < page_count; ++i) {
    const uint64_t page = pages[i];
    if ((page & (kPageBytes - 1)) != 0 || (page >> 32) >= kPteValid) [[unlikely]] return AcpStatus::BadArgument;
  }
  const uint32_t first_bank = stream_config.sram_bank != 0 ? stream_config.sram_bank : layout.default_bank;
  const uint32_t banks = div_round_up(buffer, kSramBankBytes);
  if (first_bank == 0 || first_bank > kSramBanks || banks > kSramBanks - first_bank) [[unlikely]] return AcpStatus::BadArgument;

  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return AcpStatus::WrongState;
  StreamState& state = streams_[index];
  if (state.active) [[unlikely]] return AcpStatus::WrongState;
  // No two configured streams share SRAM banks or page-table entries.
  for (uint32_t other = 0; other < kAcpStreamCount; ++other) {
    const StreamState& o = streams_[other];
    if (other == index || !o.configured) continue;
    const bool banks_overlap = first_bank < uint32_t{o.first_bank} + o.banks && uint32_t{o.first_bank} < first_bank + banks;
    const bool pages_overlap = stream_config.page_offset < uint32_t{o.first_page} + o.pages && o.first_page < stream_config.page_offset + page_count;
    if (banks_overlap || pages_overlap) [[unlikely]] return AcpStatus::BadArgument;
  }

  // The page table: one 8-byte entry per page at SRAM 0x1000, low word, then the high word with the valid bit.
  for (uint32_t i = 0; i < page_count; ++i) {
    const uint64_t page = pages[i];
    const uint32_t offset = kPageTableSramOffset + (stream_config.page_offset + i) * 8;
    sram_write_locked(offset, static_cast<uint32_t>(page));
    sram_write_locked(offset + 4, static_cast<uint32_t>(page >> 32) | kPteValid);
  }

  // Descriptors: system memory through aperture window 0 (ACP address 0 + page offset x 4 KiB), the SRAM buffer at its bank.
  const uint32_t system = stream_config.page_offset * kPageBytes;
  const uint32_t sram = sram_address(first_bank);
  const uint32_t to_sram = stoney ? kAttrToSramStoney : kAttrToSramCarrizo;
  const uint32_t from_sram = stoney ? kAttrFromSramStoney : kAttrFromSramCarrizo;
  for (uint32_t half = 0; half < 2; ++half) {
    AcpDescriptor memory, i2s;
    if (layout.playback) {
      memory = {system + half * period, sram + half * period, transfer_word(period, to_sram, false), 0};
      i2s = {sram + half * period, 0, transfer_word(period, layout.port, true), 0};
    } else {
      i2s = {0, sram + half * period, transfer_word(period, layout.port, true), 0};
      memory = {sram + half * period, system + half * period, transfer_word(period, from_sram, false), 0};
    }
    write_descriptor_locked(memory_descriptor(stream, half), memory);
    write_descriptor_locked(i2s_descriptor(stream, half), i2s);
  }
  // Playback's memory channel loops over both halves; capture's copies one half per completion of the I2S channel.
  configure_channel_locked(layout.memory_channel, memory_descriptor(stream, 0), layout.playback ? 2 : 1, stream_config.high_priority);
  configure_channel_locked(layout.i2s_channel, i2s_descriptor(stream, 0), 2, stream_config.high_priority);
  if (stoney && layout.resolution_bit >= 0) {
    const uint32_t bit = 1u << layout.resolution_bit;
    access_.update(kI2s16BitResolutionEn, bit, stream_config.sixteen_bit ? bit : 0u);
  }

  state.configured = true;
  state.buffer_bytes = buffer;
  state.period_bytes = period;
  state.first_bank = static_cast<uint8_t>(first_bank);
  state.banks = static_cast<uint8_t>(banks);
  state.first_page = static_cast<uint16_t>(stream_config.page_offset);
  state.pages = static_cast<uint16_t>(page_count);
  state.high_priority = stream_config.high_priority;
  return AcpStatus::Done;
}

AcpStatus AmdPolarisAcp::start_stream(AcpStream stream) {
  const uint32_t index = static_cast<uint32_t>(stream);
  if (index >= kAcpStreamCount) [[unlikely]] return AcpStatus::BadArgument;
  const AcpStreamLayout& layout = kLayouts[index];
  kernel::ScopedMutex guard(mutex_);
  StreamState& state = streams_[index];
  if (!running_ || !state.configured || state.active) [[unlikely]] return AcpStatus::WrongState;
  if (access_.info().chip == Chip::Carrizo) {
    // Bank 0 (descriptors and page table) and the stream's banks.
    const AcpStatus zero = set_bank_locked(0, true);
    if (zero != AcpStatus::Done) [[unlikely]] return zero;
    for (uint32_t bank = state.first_bank; bank < uint32_t{state.first_bank} + state.banks; ++bank) {
      const AcpStatus status = set_bank_locked(bank, true);
      if (status != AcpStatus::Done) [[unlikely]] return status;
    }
  }
  state.start_count = counter_locked(layout);
  if (layout.playback) {
    start_channel_locked(layout.memory_channel, false, true);
    start_channel_locked(layout.i2s_channel, true, true);
  } else {
    start_channel_locked(layout.i2s_channel, true, true);
  }
  state.active = true;
  return AcpStatus::Done;
}

AcpStatus AmdPolarisAcp::stop_stream_locked(AcpStream stream) {
  const uint32_t index = static_cast<uint32_t>(stream);
  const AcpStreamLayout& layout = kLayouts[index];
  StreamState& state = streams_[index];
  // The I2S side first, so that the memory side does not refill a buffer nobody drains.
  const AcpStatus i2s = stop_channel_locked(layout.i2s_channel);
  const AcpStatus memory = stop_channel_locked(layout.memory_channel);
  state.active = false;
  if (i2s != AcpStatus::Done) [[unlikely]] return i2s;
  return memory;
}

AcpStatus AmdPolarisAcp::stop_stream(AcpStream stream) {
  const uint32_t index = static_cast<uint32_t>(stream);
  if (index >= kAcpStreamCount) [[unlikely]] return AcpStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  if (!running_ || !streams_[index].active) [[unlikely]] return AcpStatus::WrongState;
  return stop_stream_locked(stream);
}

AcpStatus AmdPolarisAcp::stop_all_locked() {
  AcpStatus result = AcpStatus::Done;
  for (uint32_t index = 0; index < kAcpStreamCount; ++index) {
    if (!streams_[index].active) continue;
    const AcpStatus status = stop_stream_locked(static_cast<AcpStream>(index));
    if (result == AcpStatus::Done) result = status;
  }
  return result;
}

uint32_t AmdPolarisAcp::position(AcpStream stream) {
  const uint32_t index = static_cast<uint32_t>(stream);
  if (index >= kAcpStreamCount) [[unlikely]] return 0;
  kernel::ScopedMutex guard(mutex_);
  const StreamState& state = streams_[index];
  if (!running_ || !state.active || state.buffer_bytes == 0) return 0;
  const uint64_t count = counter_locked(kLayouts[index]);
  return static_cast<uint32_t>((count - state.start_count) % state.buffer_bytes);
}

AcpInterrupt AmdPolarisAcp::handle_interrupt() {
  AcpInterrupt result;
  kernel::ScopedMutex guard(mutex_);
  if (!running_) [[unlikely]] return result;
  const uint32_t status = access_.read(kExternalIntrStat) & kIocMask;
  if (status == 0) return result;
  access_.write(kExternalIntrStat, status);
  result.channels = static_cast<uint16_t>(status >> 16);
  for (uint32_t index = 0; index < kAcpStreamCount; ++index) {
    const StreamState& state = streams_[index];
    const AcpStreamLayout& layout = kLayouts[index];
    if (!state.active || (result.channels & (1u << layout.i2s_channel)) == 0) continue;
    result.periods = static_cast<uint8_t>(result.periods | (1u << index));
    if (layout.playback) continue;
    // Capture: the I2S channel has moved on to the other half; copy the half it just filled to system memory, once.
    const AcpStream stream = static_cast<AcpStream>(index);
    const uint32_t current = access_.read(kDmaCurDscr0 + layout.i2s_channel) & kDescriptorIndexMask;
    const uint32_t filled = current == i2s_descriptor(stream, 1) ? 0u : 1u;
    const AcpStatus stopped = stop_channel_locked(layout.memory_channel);
    if (stopped != AcpStatus::Done) [[unlikely]] {
      result.copy_status = stopped;
      continue;
    }
    configure_channel_locked(layout.memory_channel, memory_descriptor(stream, filled), 1, state.high_priority);
    start_channel_locked(layout.memory_channel, false, false);
  }
  return result;
}

}  // namespace hardware::amd_polaris
