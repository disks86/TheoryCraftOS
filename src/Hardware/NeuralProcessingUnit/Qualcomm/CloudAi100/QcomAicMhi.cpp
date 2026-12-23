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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhi.hpp"

namespace hardware::qcom_aic {

using reg::ExecEnv;
using reg::MhiState;

const char* mhi_status_name(MhiStatus status) {
  switch (status) {
    case MhiStatus::Ok:
      return "ok";
    case MhiStatus::LinkDown:
      return "PCIe link down";
    case MhiStatus::Timeout:
      return "MHI timeout";
    case MhiStatus::BadOffset:
      return "MHI register offset out of range";
    case MhiStatus::WrongEnvironment:
      return "wrong execution environment";
    case MhiStatus::NoMemory:
      return "out of memory";
    case MhiStatus::DeviceError:
      return "device reported a bad ring pointer";
    case MhiStatus::CommandFailed:
      return "MHI command failed";
    case MhiStatus::RingFull:
      return "ring full";
    case MhiStatus::BadChannel:
      return "bad MHI channel";
    case MhiStatus::BadArgument:
      return "bad argument";
    case MhiStatus::NotReady:
      return "MHI not ready";
  }
  return "?";
}

QcomAicMhi::QcomAicMhi(driver::IRegisterSpace& registers, driver::ITimeSource& time, allocators::IAllocator& allocator, const FamilyConfig& config)
    : registers_(registers), time_(time), allocator_(allocator), config_(config) {}

// ------------------------------------------------------------------------------------------------------------------------------- registers

MhiStatus QcomAicMhi::read_register(uint32_t offset, uint32_t* value) {
  const uint32_t v = registers_.read32(offset);
  if (v == kLinkDown) [[unlikely]] return MhiStatus::LinkDown;
  *value = v;
  return MhiStatus::Ok;
}

MhiStatus QcomAicMhi::read_exec_env(ExecEnv* ee) {
  uint32_t value = 0;
  const MhiStatus status = read_register(bhi_offset_ + reg::kBhiExecenv, &value);
  if (status != MhiStatus::Ok) [[unlikely]] return status;
  if (value >= reg::kExecEnvCount) [[unlikely]] return MhiStatus::WrongEnvironment;
  *ee = static_cast<ExecEnv>(value);
  return MhiStatus::Ok;
}

MhiStatus QcomAicMhi::read_serial_number(uint32_t* serial) { return read_register(bhi_offset_ + reg::kBhiSerialnu, serial); }

MhiStatus QcomAicMhi::read_qtimer(uint64_t* ticks) {
  for (uint32_t attempt = 0; attempt < 3; ++attempt) {
    const uint32_t high = registers_.read32(reg::kMhiQtimerHigh);
    const uint32_t low = registers_.read32(reg::kMhiQtimerLow);
    const uint32_t again = registers_.read32(reg::kMhiQtimerHigh);
    if ((high == kLinkDown && low == kLinkDown) || again == kLinkDown) [[unlikely]] return MhiStatus::LinkDown;
    if (high == again) {
      *ticks = (uint64_t{high} << 32) | low;
      return MhiStatus::Ok;
    }
  }
  return MhiStatus::DeviceError;   // the high word moved on every try: not a running counter
}

void QcomAicMhi::force_sys_err() {
  (void)registers_.update32(reg::kMhiMhictrl, reg::kMhiMhictrl_Mhistate.mask(), reg::kMhiMhictrl_Mhistate.place(static_cast<uint32_t>(MhiState::SysErr)));
}

void QcomAicMhi::soc_reset() {
  registers_.write32(reg::kMhiSocResetReq, kSocResetRequest);
  (void)registers_.read32(reg::kMhiSocResetReq);   // pushes the posted write out (6.3)
}

MhiStatus QcomAicMhi::recover_from_sbl() {
  soc_reset();
  return wait_for_pbl();
}

MhiStatus QcomAicMhi::wait_for_pbl() {
  {
    kernel::ScopedMutex rings(ring_mutex_);
    doorbells_known_ = false;
  }
  __atomic_store_n(&state_, static_cast<uint8_t>(MhiState::Reset), __ATOMIC_RELEASE);
  const uint64_t start = time_.now_us();
  for (;;) {
    time_.delay_us(kSblRecoveryIntervalUs);
    ExecEnv ee = ExecEnv::Sbl;
    // All-ones while the card resets is expected: keep polling until the deadline.
    if (read_exec_env(&ee) == MhiStatus::Ok && ee == ExecEnv::Pbl) {
      __atomic_store_n(&ee_, static_cast<uint8_t>(ee), __ATOMIC_RELEASE);
      return MhiStatus::Ok;
    }
    if (time_.now_us() - start >= kSblRecoveryTimeoutUs) [[unlikely]] return MhiStatus::Timeout;
  }
}

void QcomAicMhi::write_pair(uint32_t low_offset, uint64_t value) {
  registers_.write32(low_offset + 4, static_cast<uint32_t>(value >> 32));
  registers_.write32(low_offset, static_cast<uint32_t>(value));
}

void QcomAicMhi::ring_doorbell(uint32_t offset, uint64_t value) {
  // 6.4: the ring and context writes must be visible before the device sees the doorbell. 6.2: high half first, then low.
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  write_pair(offset, value);
}

// --------------------------------------------------------------------------------------------------------------------------- structures

MhiStatus QcomAicMhi::map(bool rddm) {
  uint32_t bhi = 0;
  MhiStatus status = read_register(reg::kMhiBhioff, &bhi);
  if (status != MhiStatus::Ok) [[unlikely]] return status;
  if (!block_offset_valid(bhi, kBhiBlockBytes) || (bhi & 3) != 0) [[unlikely]] return MhiStatus::BadOffset;
  bhi_offset_ = bhi;
  if (config_.sbl_over_bhie || rddm) {
    uint32_t bhie = 0;
    status = read_register(reg::kMhiBhieoff, &bhie);
    if (status != MhiStatus::Ok) [[unlikely]] return status;
    if (!block_offset_valid(bhie, kBhieBlockBytes) || (bhie & 3) != 0) [[unlikely]] return MhiStatus::BadOffset;
    bhie_offset_ = bhie;
  }
  if (rddm) {
    // 8.6 step 1: BHIE_RXVECADDR_LOW through BHIE_RXVECSTATUS have undefined reset values.
    for (uint32_t offset = reg::kBhieRxvecaddrLow; offset <= reg::kBhieRxvecstatus; offset += 4) registers_.write32(bhie_offset_ + offset, 0);
  }
  return MhiStatus::Ok;
}

bool QcomAicMhi::channel_known(uint32_t channel) const {
  const reg::ChannelPair* pair = channel_pair(channel);
  return channel < kChannelSlots && pair && family_has_channel(config_, *pair);
}

uint16_t QcomAicMhi::channel_elements(uint32_t channel) const {
  const reg::ChannelPair* pair = channel_pair(channel);
  return pair ? pair->elements : 0;
}

QcomAicMhi::Channel* QcomAicMhi::channel_slot(uint32_t channel) { return channel_known(channel) ? &channels_[channel] : nullptr; }
const QcomAicMhi::Channel* QcomAicMhi::channel_slot(uint32_t channel) const { return channel_known(channel) ? &channels_[channel] : nullptr; }

void QcomAicMhi::write_channel_context(uint32_t channel, const ContextFields& fields) {
  write_context(channel_contexts_.view(), uint64_t{channel} * kContextBytes, fields);
  driver::dma_clean(channel_contexts_.view().subview(uint64_t{channel} * kContextBytes, kContextBytes));
}

void QcomAicMhi::store_channel_wp(uint32_t channel, uint64_t wp) {
  ByteView context = channel_contexts_.view().subview(uint64_t{channel} * kContextBytes, kContextBytes);
  SharedWords::store64(context, kContextWp, wp);
  driver::dma_clean(context);
}

MhiStatus QcomAicMhi::initialize() {
  if (initialized()) return MhiStatus::Ok;
  if (!channel_contexts_.allocate(allocator_, uint64_t{kMaxChannels} * kContextBytes, 4096, driver::DmaZone::Anywhere) ||
      !event_context_.allocate(allocator_, kContextBytes, 64, driver::DmaZone::Anywhere) ||
      !command_context_.allocate(allocator_, kContextBytes, 64, driver::DmaZone::Anywhere) || !event_ring_.allocate(allocator_, kEventRingElements) ||
      !command_ring_.allocate(allocator_, kCommandRingElements)) [[unlikely]] {
    release();
    return MhiStatus::NoMemory;
  }
  // Every channel of the family: chtype by direction, event ring 0, DISABLED, no ring yet (7.2 step 1).
  for (const reg::ChannelPair& pair : reg::kChannelPairs) {
    if (!family_has_channel(config_, pair)) continue;
    ContextFields uplink;
    uplink.word0 = channel_config(ChannelState::Disabled, 0, 0);
    uplink.word1 = kChannelTypeOutbound;
    write_channel_context(pair.uplink, uplink);
    ContextFields downlink = uplink;
    downlink.word1 = kChannelTypeInbound;
    write_channel_context(pair.downlink, downlink);
  }
  reset_event_and_command_rings();
  return MhiStatus::Ok;
}

void QcomAicMhi::reset_event_and_command_rings() {
  // 7.2 steps 2-3: no interrupt moderation, a valid ring, MSI vector 0, base and length, both pointers at the base.
  event_ring_.reset_pointers();
  event_ring_.memory().fill(0);
  event_ring_.clean();
  ContextFields event;
  event.word0 = 0;
  event.word1 = kEventRingTypeValid;
  event.word2 = 0;
  event.rbase = event_ring_.base();
  event.rlen = event_ring_.length();
  event.rp = event.wp = event_ring_.base();
  write_context(event_context_.view(), 0, event);
  event_context_.clean();
  command_ring_.reset_pointers();
  command_ring_.memory().fill(0);
  command_ring_.clean();
  ContextFields command;
  command.rbase = command_ring_.base();
  command.rlen = command_ring_.length();
  command.rp = command.wp = command_ring_.base();
  write_context(command_context_.view(), 0, command);
  command_context_.clean();
}

void QcomAicMhi::drop_channel(uint32_t channel, Channel& slot) {
  slot.ring.release();
  slot.pending.reset();
  slot.started = false;
  ContextFields fields;
  fields.word0 = channel_config(ChannelState::Disabled, 0, 0);
  fields.word1 = (channel & 1) == 0 ? kChannelTypeOutbound : kChannelTypeInbound;
  write_channel_context(channel, fields);
}

void QcomAicMhi::release() {
  for (uint32_t channel = 0; channel < kChannelSlots; ++channel) {
    channels_[channel].ring.release();
    channels_[channel].pending.reset();
    channels_[channel].started = false;
  }
  event_ring_.release();
  command_ring_.release();
  channel_contexts_.release();
  event_context_.release();
  command_context_.release();
  doorbells_known_ = false;
}

// ------------------------------------------------------------------------------------------------------------------------------ power-up

MhiStatus QcomAicMhi::power_up(ExecEnv* ee) {
  if (!initialized()) [[unlikely]] return MhiStatus::NotReady;
  registers_.write32(bhi_offset_ + reg::kBhiIntvec, 0);   // 7.3 step 1
  ExecEnv found = ExecEnv::Pbl;
  MhiStatus status = read_exec_env(&found);
  if (status != MhiStatus::Ok) [[unlikely]] return status;
  *ee = found;
  __atomic_store_n(&ee_, static_cast<uint8_t>(found), __ATOMIC_RELEASE);
  if (found != ExecEnv::Pbl && found != ExecEnv::Pthru && found != ExecEnv::Edl && found != ExecEnv::Amss) [[unlikely]]
    return MhiStatus::WrongEnvironment;
  uint32_t mhi_status = 0;
  status = read_register(reg::kMhiMhistatus, &mhi_status);
  if (status != MhiStatus::Ok) [[unlikely]] return status;
  const uint8_t state = static_cast<uint8_t>(reg::kMhiMhistatus_Mhistate.take(mhi_status));
  __atomic_store_n(&state_, state, __ATOMIC_RELEASE);
  if (state == static_cast<uint8_t>(MhiState::SysErr)) {
    // 7.3 step 3: reset the state machine, wait for the device to clear RESET, and set INTVEC again (the reset clears it).
    (void)registers_.update32(reg::kMhiMhictrl, reg::kMhiMhictrl_Reset.mask(), reg::kMhiMhictrl_Reset.mask());
    uint32_t last = 0;
    if (!registers_.poll32(reg::kMhiMhictrl, reg::kMhiMhictrl_Reset.mask(), 0, time_, kMhiTimeoutUs, kMhiPollIntervalUs, &last)) [[unlikely]]
      return last == kLinkDown ? MhiStatus::LinkDown : MhiStatus::Timeout;
    registers_.write32(bhi_offset_ + reg::kBhiIntvec, 0);
  }
  return MhiStatus::Ok;
}

MhiStatus QcomAicMhi::enter_m0() {
  if (!initialized()) [[unlikely]] return MhiStatus::NotReady;
  uint32_t last = 0;
  // 7.5 steps 1-2.
  if (!registers_.poll32(reg::kMhiMhictrl, reg::kMhiMhictrl_Reset.mask(), 0, time_, kMhiTimeoutUs, kMhiPollIntervalUs, &last)) [[unlikely]]
    return last == kLinkDown ? MhiStatus::LinkDown : MhiStatus::Timeout;
  if (!registers_.poll32(reg::kMhiMhistatus, reg::kMhiMhistatus_Ready.mask(), reg::kMhiMhistatus_Ready.mask(), time_, kMhiTimeoutUs,
                         kMhiPollIntervalUs, &last)) [[unlikely]]
    return last == kLinkDown ? MhiStatus::LinkDown : MhiStatus::Timeout;
  __atomic_store_n(&state_, static_cast<uint8_t>(MhiState::Ready), __ATOMIC_RELEASE);
  // 7.5 step 3: the doorbell arrays, checked against the 4 KiB space.
  uint32_t chdboff = 0, erdboff = 0;
  MhiStatus status = read_register(reg::kMhiChdboff, &chdboff);
  if (status != MhiStatus::Ok) [[unlikely]] return status;
  if (!chdboff_valid(chdboff) || (chdboff & 7) != 0) [[unlikely]] return MhiStatus::BadOffset;
  status = read_register(reg::kMhiErdboff, &erdboff);
  if (status != MhiStatus::Ok) [[unlikely]] return status;
  if (!erdboff_valid(erdboff) || (erdboff & 7) != 0) [[unlikely]] return MhiStatus::BadOffset;
  {
    kernel::ScopedMutex rings(ring_mutex_);
    chdboff_ = chdboff;
    erdboff_ = erdboff;
    doorbells_known_ = true;
    write_pair(reg::kMhiCcabapLower, channel_contexts_.bus());
    write_pair(reg::kMhiEcabapLower, event_context_.bus());
    write_pair(reg::kMhiCrcbapLower, command_context_.bus());
    write_pair(reg::kMhiMhictrlbaseLower, 0);
    write_pair(reg::kMhiMhidatabaseLower, 0);
    write_pair(reg::kMhiMhictrllimitLower, kWindowLimit);
    write_pair(reg::kMhiMhidatalimitLower, kWindowLimit);
    (void)registers_.update32(reg::kMhiMhicfg, reg::kMhiMhicfg_Ner.mask(), reg::kMhiMhicfg_Ner.place(kEventRings));
    (void)registers_.update32(reg::kMhiMhicfg, reg::kMhiMhicfg_Nhwer.mask(), reg::kMhiMhicfg_Nhwer.place(kHardwareEventRings));
    // 7.5 step 4: every event element to the device.
    event_ring_.set_wp(event_ring_.last());
    SharedWords::store64(event_context_.view(), kContextWp, event_ring_.wp());
    event_context_.clean();
    ring_doorbell(event_doorbell(erdboff_, 0), event_ring_.wp());
  }
  // 7.5 step 5.
  (void)registers_.update32(reg::kMhiMhictrl, reg::kMhiMhictrl_Mhistate.mask(), reg::kMhiMhictrl_Mhistate.place(static_cast<uint8_t>(MhiState::M0)));
  // 7.5 step 6: the device reports M0 with a STATE_CHANGE event; the event pass does the doorbell round.
  const uint64_t start = time_.now_us();
  for (;;) {
    (void)process_events();
    const uint8_t state = mhi_state();
    if (state == static_cast<uint8_t>(MhiState::M0)) return MhiStatus::Ok;
    if (state == static_cast<uint8_t>(MhiState::SysErr)) [[unlikely]] return MhiStatus::WrongEnvironment;
    if (time_.now_us() - start >= kMhiTimeoutUs) [[unlikely]] {
      uint32_t check = 0;
      return read_register(reg::kMhiMhistatus, &check) == MhiStatus::LinkDown ? MhiStatus::LinkDown : MhiStatus::Timeout;
    }
    time_.delay_us(kCommandPollUs);
  }
}

void QcomAicMhi::m0_doorbell_round() {
  // Under ring_mutex_. 7.5 step 6: wake asserted, the event and command doorbells in mission mode, every enabled channel with elements, wake released.
  const uint32_t wake = channel_doorbell(chdboff_, kWakeDoorbellChannel);
  ring_doorbell(wake, 1);
  if (exec_env() == ExecEnv::Amss) {
    ring_doorbell(event_doorbell(erdboff_, 0), event_ring_.wp());
    if (command_ring_.wp() != command_ring_.rp()) ring_doorbell(reg::kMhiCrdbLower, command_ring_.wp());
  }
  for (uint32_t channel = 0; channel < kChannelSlots; ++channel) {
    const Channel& slot = channels_[channel];
    if (slot.started && slot.ring.wp() != slot.ring.rp()) ring_doorbell(channel_doorbell(chdboff_, channel), slot.ring.wp());
  }
  ring_doorbell(wake, 0);
}

MhiStatus QcomAicMhi::power_down() {
  if (!initialized()) [[unlikely]] return MhiStatus::NotReady;
  // 15.3 step 2: RESET first, so that the device has stopped using the rings before the host frees them.
  (void)registers_.update32(reg::kMhiMhictrl, reg::kMhiMhictrl_Reset.mask(), reg::kMhiMhictrl_Reset.mask());
  uint32_t last = 0;
  MhiStatus result = MhiStatus::Ok;
  if (!registers_.poll32(reg::kMhiMhictrl, reg::kMhiMhictrl_Reset.mask(), 0, time_, kMhiTimeoutUs, kMhiPollIntervalUs, &last)) [[unlikely]]
    result = last == kLinkDown ? MhiStatus::LinkDown : MhiStatus::Timeout;
  // The channels are dropped on the host side whatever the reset did (a dead link cannot be asked): every pending element completes as Invalid.
  for (uint32_t channel = 0; channel < kChannelSlots; ++channel) drop_locally(channel);
  if (result == MhiStatus::Ok) {
    registers_.write32(bhi_offset_ + reg::kBhiIntvec, 0);
    ExecEnv ee = ExecEnv::Pbl;
    result = read_exec_env(&ee);
    if (result == MhiStatus::Ok) {
      __atomic_store_n(&ee_, static_cast<uint8_t>(ee), __ATOMIC_RELEASE);
      if (ee != ExecEnv::Pbl &&
          !registers_.poll32(reg::kMhiMhistatus, reg::kMhiMhistatus_Ready.mask(), reg::kMhiMhistatus_Ready.mask(), time_, kMhiTimeoutUs,
                             kMhiPollIntervalUs, &last)) [[unlikely]]
        result = last == kLinkDown ? MhiStatus::LinkDown : MhiStatus::Timeout;
    }
  }
  {
    kernel::ScopedMutex rings(ring_mutex_);
    reset_event_and_command_rings();
    doorbells_known_ = false;
  }
  __atomic_store_n(&state_, static_cast<uint8_t>(MhiState::Reset), __ATOMIC_RELEASE);
  return result;
}

// ------------------------------------------------------------------------------------------------------------------------------- events

uint32_t QcomAicMhi::complete_transfers(const RingElement& event, uint32_t at) {
  const uint32_t channel = event.channel();
  Channel* slot = channel_slot(channel);
  const CompletionCode code = static_cast<CompletionCode>(event.code());
  if (!slot || !slot->started) [[unlikely]] {
    __atomic_fetch_add(&device_errors_, 1u, __ATOMIC_RELAXED);
    return 0;
  }
  MhiRing& ring = slot->ring;
  if (code == CompletionCode::DbMode || code == CompletionCode::Oob) {
    // 8.2: the device went back to doorbell mode; ring again if anything waits.
    if (ring.wp() != ring.rp()) ring_doorbell(channel_doorbell(chdboff_, channel), ring.wp());
    return 0;
  }
  // The element must be one that is pending: between the device-side read pointer and the write pointer.
  const uint32_t n = ring.elements();
  const uint32_t pending = (ring.index_of(ring.wp()) - ring.index_of(ring.rp())) & (n - 1);
  if (!ring.contains(event.ptr) || ((ring.index_of(event.ptr) - ring.index_of(ring.rp())) & (n - 1)) >= pending) [[unlikely]] {
    __atomic_fetch_add(&device_errors_, 1u, __ATOMIC_RELAXED);
    return 0;
  }
  uint32_t written = 0;
  List<Pending>& info = slot->pending.value();
  for (;;) {
    const uint64_t pointer = ring.rp();
    const uint32_t index = ring.index_of(pointer);
    const bool last = pointer == event.ptr;
    const Pending element = info[index];
    info[index] = Pending{};
    completions_[at + written] = Completion{channel, element.cookie, last ? (event.length() < element.bytes ? event.length() : element.bytes) : element.bytes,
                                            code};
    // (A receive buffer reports the bytes written into it; OVERFLOW reports the buffer full. Never more than the buffer.)
    ++written;
    ring.set_rp(ring.next(pointer));
    if (last || at + written >= kMaxCompletions) break;
  }
  return written;
}

MhiStatus QcomAicMhi::process_events(uint32_t* processed) {
  kernel::ScopedMutex events(event_mutex_);
  if (processed) *processed = 0;
  MhiStatus result = MhiStatus::Ok;
  bool gave_back = false;
  for (;;) {
    uint32_t completions = 0;
    bool ee_changed = false, state_changed = false;
    uint8_t new_ee = 0, new_state = 0;
    {
      kernel::ScopedMutex rings(ring_mutex_);
      if (!initialized() || !doorbells_known_) break;
      event_context_.invalidate();
      const uint64_t device_rp = SharedWords::load64(event_context_.view(), kContextRp);
      if (device_rp == event_ring_.rp()) break;
      if (!event_ring_.contains(device_rp)) [[unlikely]] {
        __atomic_fetch_add(&device_errors_, 1u, __ATOMIC_RELAXED);
        result = MhiStatus::DeviceError;
        break;
      }
      event_ring_.invalidate();
      const RingElement e = event_ring_.at(event_ring_.rp());
      switch (static_cast<ElementType>(e.type())) {
        case ElementType::StateChange:
          new_state = e.code();
          state_changed = true;
          __atomic_store_n(&state_, new_state, __ATOMIC_RELEASE);
          if (new_state == static_cast<uint8_t>(MhiState::M0)) m0_doorbell_round();
          break;
        case ElementType::ExecEnvChange:
          if (e.code() < reg::kExecEnvCount) {
            new_ee = e.code();
            ee_changed = true;
            __atomic_store_n(&ee_, new_ee, __ATOMIC_RELEASE);
          } else [[unlikely]] {
            __atomic_fetch_add(&device_errors_, 1u, __ATOMIC_RELAXED);
            result = MhiStatus::DeviceError;
          }
          break;
        case ElementType::CommandCompletion:
          if (!command_ring_.contains(e.ptr)) [[unlikely]] {
            __atomic_fetch_add(&device_errors_, 1u, __ATOMIC_RELAXED);
            result = MhiStatus::DeviceError;
            break;
          }
          command_ring_.set_rp(command_ring_.next(e.ptr));
          if (e.ptr == __atomic_load_n(&command_pointer_, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&command_code_, e.code(), __ATOMIC_RELAXED);
            __atomic_store_n(&command_done_, true, __ATOMIC_RELEASE);
          }
          break;
        case ElementType::TxEvent: {
          const uint32_t before = __atomic_load_n(&device_errors_, __ATOMIC_RELAXED);
          completions = complete_transfers(e, 0);
          if (__atomic_load_n(&device_errors_, __ATOMIC_RELAXED) != before) [[unlikely]] result = MhiStatus::DeviceError;
          break;
        }
        default:
          break;   // COALESCING, RSC_TX, TSYNC, BW_REQ: not used by these parts; given back
      }
      // 8.2 step 3: the element back to the device.
      event_ring_.set_rp(event_ring_.next(event_ring_.rp()));
      event_ring_.set_wp(event_ring_.next(event_ring_.wp()));
      SharedWords::store64(event_context_.view(), kContextWp, event_ring_.wp());
      gave_back = true;
    }
    if (processed) ++*processed;
    if (listener_) {
      if (state_changed) listener_->on_mhi_state(new_state);
      if (ee_changed) listener_->on_execution_environment(static_cast<ExecEnv>(new_ee));
      for (uint32_t i = 0; i < completions; ++i)
        listener_->on_transfer(completions_[i].channel, completions_[i].cookie, completions_[i].bytes, completions_[i].code);
    }
  }
  if (gave_back) {
    kernel::ScopedMutex rings(ring_mutex_);
    if (doorbells_known_) {
      event_context_.clean();
      ring_doorbell(event_doorbell(erdboff_, 0), event_ring_.wp());   // 8.2 step 4
    }
  }
  return result;
}

// ----------------------------------------------------------------------------------------------------------------------------- commands

MhiStatus QcomAicMhi::run_command(ElementType type, uint32_t channel) {
  kernel::ScopedMutex command(command_mutex_);
  {
    kernel::ScopedMutex rings(ring_mutex_);
    if (!doorbells_known_) [[unlikely]] return MhiStatus::NotReady;
    const uint64_t pointer = command_ring_.wp();
    if (!command_ring_.push(command_element(type, channel))) [[unlikely]] return MhiStatus::RingFull;
    command_ring_.clean();
    __atomic_store_n(&command_done_, false, __ATOMIC_RELAXED);
    __atomic_store_n(&command_pointer_, pointer, __ATOMIC_RELEASE);
    SharedWords::store64(command_context_.view(), kContextWp, command_ring_.wp());
    command_context_.clean();
    ring_doorbell(reg::kMhiCrdbLower, command_ring_.wp());
  }
  const uint64_t start = time_.now_us();
  for (;;) {
    (void)process_events();
    if (__atomic_load_n(&command_done_, __ATOMIC_ACQUIRE)) {
      __atomic_store_n(&command_pointer_, uint64_t{0}, __ATOMIC_RELAXED);
      return __atomic_load_n(&command_code_, __ATOMIC_RELAXED) == static_cast<uint8_t>(CompletionCode::Success) ? MhiStatus::Ok
                                                                                                             : MhiStatus::CommandFailed;
    }
    if (time_.now_us() - start >= kMhiTimeoutUs) [[unlikely]] {
      __atomic_store_n(&command_pointer_, uint64_t{0}, __ATOMIC_RELAXED);
      return MhiStatus::Timeout;
    }
    time_.delay_us(kCommandPollUs);
  }
}

MhiStatus QcomAicMhi::start_channel(uint32_t channel) {
  Channel* slot = channel_slot(channel);
  if (!slot) [[unlikely]] return MhiStatus::BadChannel;
  {
    kernel::ScopedMutex rings(ring_mutex_);
    if (!doorbells_known_) [[unlikely]] return MhiStatus::NotReady;
    if (slot->started) return MhiStatus::Ok;
    const uint16_t elements = channel_elements(channel);
    slot->pending.emplace(allocator_);
    if (!slot->ring.allocate(allocator_, elements) || !slot->pending.value().resize(elements)) [[unlikely]] {
      slot->ring.release();
      slot->pending.reset();
      return MhiStatus::NoMemory;
    }
    // 7.6 step 1.
    ContextFields fields;
    fields.word0 = channel_config(ChannelState::Enabled, kBurstDisabled, 0);
    fields.word1 = (channel & 1) == 0 ? kChannelTypeOutbound : kChannelTypeInbound;
    fields.word2 = 0;
    fields.rbase = slot->ring.base();
    fields.rlen = slot->ring.length();
    fields.rp = fields.wp = slot->ring.base();
    slot->ring.clean();
    write_channel_context(channel, fields);
  }
  const MhiStatus status = run_command(ElementType::StartChannel, channel);   // 7.6 steps 2-3
  kernel::ScopedMutex rings(ring_mutex_);
  if (status != MhiStatus::Ok) [[unlikely]] {
    drop_channel(channel, *slot);
    return status;
  }
  slot->started = true;
  return MhiStatus::Ok;
}

MhiStatus QcomAicMhi::start_pair(uint32_t uplink) {
  if ((uplink & 1) != 0) [[unlikely]] return MhiStatus::BadChannel;
  MhiStatus status = start_channel(uplink);
  if (status != MhiStatus::Ok) [[unlikely]] return status;
  status = start_channel(uplink + 1);
  if (status != MhiStatus::Ok) [[unlikely]] {
    (void)reset_channel(uplink);
    return status;
  }
  return MhiStatus::Ok;
}

MhiStatus QcomAicMhi::stop_channel(uint32_t channel) {
  if (!channel_slot(channel) || !channel_started(channel)) [[unlikely]] return MhiStatus::BadChannel;
  return run_command(ElementType::StopChannel, channel);
}

MhiStatus QcomAicMhi::reset_channel(uint32_t channel) {
  Channel* slot = channel_slot(channel);
  if (!slot) [[unlikely]] return MhiStatus::BadChannel;
  bool had_ring = false;
  {
    kernel::ScopedMutex rings(ring_mutex_);
    had_ring = slot->started;
  }
  const MhiStatus status = had_ring ? run_command(ElementType::ResetChannel, channel) : MhiStatus::Ok;
  // Whatever the device answered, the channel is dropped on the host side; pending elements complete with no code.
  drop_locally(channel);
  return status;
}

void QcomAicMhi::drop_locally(uint32_t channel) {
  Channel* slot = channel_slot(channel);
  if (!slot) [[unlikely]] return;
  kernel::ScopedMutex events(event_mutex_);
  uint32_t completions = 0;
  {
    kernel::ScopedMutex rings(ring_mutex_);
    if (!slot->started && !slot->ring.allocated()) return;
    if (slot->started && slot->pending.has_value()) {
      MhiRing& ring = slot->ring;
      while (ring.rp() != ring.wp() && completions < kMaxCompletions) {
        const Pending element = slot->pending.value()[ring.index_of(ring.rp())];
        completions_[completions++] = Completion{channel, element.cookie, 0, CompletionCode::Invalid};
        ring.set_rp(ring.next(ring.rp()));
      }
    }
    drop_channel(channel, *slot);
  }
  if (listener_)
    for (uint32_t i = 0; i < completions; ++i) listener_->on_transfer(channel, completions_[i].cookie, 0, CompletionCode::Invalid);
}

bool QcomAicMhi::channel_started(uint32_t channel) const {
  const Channel* slot = channel_slot(channel);
  return slot && slot->started;
}

// ---------------------------------------------------------------------------------------------------------------------------- transfers

MhiStatus QcomAicMhi::queue(uint32_t channel, ArrayView<const Buffer> buffers) {
  Channel* slot = channel_slot(channel);
  if (!slot || (channel & 1) != 0) [[unlikely]] return MhiStatus::BadChannel;
  if (buffers.empty() || buffers.size() >= kMaxChannelElements) [[unlikely]] return MhiStatus::BadArgument;
  for (const Buffer& b : buffers)
    if (b.bytes == 0 || b.bytes > kTreMaxLength) [[unlikely]] return MhiStatus::BadArgument;
  kernel::ScopedMutex rings(ring_mutex_);
  if (!slot->started || !doorbells_known_) [[unlikely]] return MhiStatus::BadChannel;
  MhiRing& ring = slot->ring;
  if (ring.free_elements() < buffers.size()) return MhiStatus::RingFull;   // 10.2.2: never half-queued
  List<Pending>& info = slot->pending.value();
  for (uint64_t i = 0; i < buffers.size(); ++i) {
    const bool last = i + 1 == buffers.size();
    const Buffer& b = buffers[i];
    info[ring.index_of(ring.wp())] = Pending{b.cookie, b.bytes};
    (void)ring.push(transfer_element(b.bus, static_cast<uint16_t>(b.bytes), last ? kTreIeot : kTreChain));
  }
  ring.clean();
  store_channel_wp(channel, ring.wp());
  ring_doorbell(channel_doorbell(chdboff_, channel), ring.wp());
  return MhiStatus::Ok;
}

MhiStatus QcomAicMhi::post_receive(uint32_t channel, const Buffer& buffer) {
  Channel* slot = channel_slot(channel);
  if (!slot || (channel & 1) == 0) [[unlikely]] return MhiStatus::BadChannel;
  if (buffer.bytes == 0 || buffer.bytes > kTreMaxLength) [[unlikely]] return MhiStatus::BadArgument;
  kernel::ScopedMutex rings(ring_mutex_);
  if (!slot->started || !doorbells_known_) [[unlikely]] return MhiStatus::BadChannel;
  MhiRing& ring = slot->ring;
  if (ring.full()) return MhiStatus::RingFull;
  slot->pending.value()[ring.index_of(ring.wp())] = Pending{buffer.cookie, buffer.bytes};
  (void)ring.push(transfer_element(buffer.bus, static_cast<uint16_t>(buffer.bytes), kTreIeot));
  ring.clean();
  store_channel_wp(channel, ring.wp());
  ring_doorbell(channel_doorbell(chdboff_, channel), ring.wp());
  return MhiStatus::Ok;
}

uint32_t QcomAicMhi::free_elements(uint32_t channel) {
  Channel* slot = channel_slot(channel);
  if (!slot) return 0;
  kernel::ScopedMutex rings(ring_mutex_);
  return slot->started ? slot->ring.free_elements() : 0;
}

}  // namespace hardware::qcom_aic
