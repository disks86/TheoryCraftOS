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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCore.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosURegisters.hpp"

namespace hardware::ethos_u {

namespace {

namespace r55 = reg::u55;
namespace r65 = reg::u65;
namespace r85 = reg::u85;

// The control registers sit at the same offsets on all three devices (5.1).
static_assert(r55::kStatus == r65::kStatus && r85::kStatus == r65::kStatus && r85::kCmd == r65::kCmd && r55::kReset == r65::kReset);
static_assert(r85::kQbase == r65::kQbase && r85::kQsize == r65::kQsize && r85::kQconfig == r65::kQconfig && r85::kQread == r65::kQread);
static_assert(r85::kRegioncfg == r65::kRegioncfg && r55::kRegioncfg == r65::kRegioncfg && r85::kBasep == r65::kBasep && r55::kBasep == r65::kBasep);
static_assert(r65::kStatus_IrqRaised.shift == 1 && r65::kStatus_CmdEndReached.shift == 5 && r85::kStatus_BranchFault.shift == 9 &&
              r65::kStatus_WdFault.shift == 7 && r65::kStatus_EccFault.shift == 8 && r65::kStatus_FaultingChannel.shift == 12);
static_assert(r65::kCmd_ClockQEnable.shift == 2 && r65::kCmd_PowerQEnable.shift == 3 && r65::kCmd_ClearIrqHistory.shift == 16);

constexpr uint32_t kRegionCfgLinux = [] {   // 7.2 step 4: region 2 on configuration 0 (SRAM), every other region on configuration 2 (DRAM)
  uint32_t value = 0;
  for (uint32_t n = 0; n < kRegionCount; ++n) value |= (n == 2 ? 0u : 2u) << (2 * n);
  return value;
}();
static_assert(kRegionCfgLinux == 0xAA8A);
// 7.4: Arm's U55 layout: region 0 (weights, read only) on configuration 3 (port M1), region 1 (IO) on 0, regions 2-7 on 1 (both port M0).
constexpr uint32_t kRegionCfgU55 = [] {
  uint32_t value = 3u | (0u << 2);
  for (uint32_t n = 2; n < kRegionCount; ++n) value |= 1u << (2 * n);
  return value;
}();
static_assert(kRegionCfgU55 == 0x5553);
constexpr uint32_t kQconfigDram = 2;   // the stream is in DRAM: configuration 2 (16, QCONFIG)

// The memory type encoding (5.2) and burst sizes used below.
constexpr uint32_t kMemDeviceNonBufferable = 0, kMemWriteBackReadWriteAllocate = 11;
constexpr uint32_t kBeats64 = 0, kBeats256 = 2;

constexpr uint32_t axi_limit_u65(uint32_t beats, uint32_t memtype, uint32_t reads, uint32_t writes) {
  return r65::kAxiLimit0_MaxBeats.place(beats) | r65::kAxiLimit0_Memtype.place(memtype) | r65::kAxiLimit0_MaxOutstandingReadM1.place(reads - 1) |
         r65::kAxiLimit0_MaxOutstandingWriteM1.place(writes - 1);
}
constexpr uint32_t axi_limit_u55(uint32_t beats, uint32_t memtype, uint32_t reads, uint32_t writes) {
  return r55::kAxiLimit0_MaxBeats.place(beats) | r55::kAxiLimit0_Memtype.place(memtype) | r55::kAxiLimit0_MaxOutstandingReadM1.place(reads - 1) |
         r55::kAxiLimit0_MaxOutstandingWriteM1.place(writes - 1);
}
constexpr uint32_t axi_port_u85(uint32_t beats, uint32_t reads, uint32_t writes) {
  return r85::kAxiSram_MaxBeats.place(beats) | r85::kAxiSram_MaxOutstandingReadM1.place(reads - 1) | r85::kAxiSram_MaxOutstandingWriteM1.place(writes - 1);
}
constexpr uint32_t mem_attr_u85(uint32_t domain, uint32_t port, uint32_t memtype) {
  return r85::kMemAttr_MemDomain.place(domain) | r85::kMemAttr_AxiPort.place(port) | r85::kMemAttr_Memtype.place(memtype);
}
// 5.2 "Decoded Linux values", and 7.4 for the U55.
constexpr uint32_t kU65AxiSram = axi_limit_u65(kBeats64, kMemWriteBackReadWriteAllocate, 64, 32);
constexpr uint32_t kU65AxiDram = axi_limit_u65(kBeats256, kMemDeviceNonBufferable, 64, 32);
constexpr uint32_t kU55AxiLimit = axi_limit_u55(kBeats64, kMemDeviceNonBufferable, 32, 16);
constexpr uint32_t kU85AxiPort = axi_port_u85(kBeats256, 64, 32);
constexpr uint32_t kU85MemSram = mem_attr_u85(0, 0, kMemDeviceNonBufferable);
constexpr uint32_t kU85MemDram = mem_attr_u85(3, 1, kMemWriteBackReadWriteAllocate);
static_assert(kU65AxiSram == 0x1F3F00B0 && kU65AxiDram == 0x1F3F0002 && kU55AxiLimit == 0x0F1F0000);
static_assert(kU85AxiPort == 0x00021F3F && kU85MemSram == 0 && kU85MemDram == 0xB7);

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

}  // namespace

const char* core_error_name(CoreError error) {
  switch (error) {
    case CoreError::None: return "ok";
    case CoreError::NoAnswer: return "no answer";
    case CoreError::Unidentified: return "not an Ethos-U the documents describe";
    case CoreError::ResetTimeout: return "reset did not complete";
    case CoreError::ResetFailed: return "error state after reset";
    case CoreError::Protection: return "PROT does not show the requested levels after reset";
    case CoreError::NotReady: return "not reset";
    case CoreError::Busy: return "a stream is running";
    case CoreError::BadStream: return "bad stream address or size";
    case CoreError::BadAddress: return "address beyond the device's reach";
    case CoreError::ShortWindow: return "register window shorter than the register block";
  }
  return "?";
}

uint32_t region_configuration(Product product) { return product == Product::U55 ? kRegionCfgU55 : kRegionCfgLinux; }

uint32_t error_bits(Product product) {
  const uint32_t common = status::kBusError | status::kParseError | status::kEccFault;
  return product == Product::U85 ? common | status::kBranchFault : common | status::kWeightDecoderFault;
}

JobOutcome judge_status(Product product, uint32_t value) {
  if (value & error_bits(product)) [[unlikely]] return JobOutcome::Failed;
  if (value & status::kRunning) return JobOutcome::Running;
  return (value & status::kEndReached) ? JobOutcome::Done : JobOutcome::Failed;
}

EthosUCore::EthosUCore(driver::IRegisterSpace& registers, driver::ITimeSource& time, const CoreSettings& settings)
    : registers_(registers), time_(time), settings_(settings) {}

CoreError EthosUCore::identify() {
  // A reset that is still running (the hard reset clears the internal RAMs) makes every other register read 0: wait for it first. All-ones is no device.
  uint32_t value = registers_.read32(r65::kStatus);
  if (value == kAllOnes) [[unlikely]] return CoreError::NoAnswer;
  if (value & status::kResetting) {
    if (!registers_.poll32(r65::kStatus, status::kResetting, 0, time_, kResetTimeoutUs, kResetPollUs, &value)) [[unlikely]] return CoreError::ResetTimeout;
  }
  const uint32_t id = registers_.read32(r65::kId);
  const uint32_t config = registers_.read32(r65::kConfig);
  identified_ = ethos_u::identify(id, config, &identity_, &identify_error_);
  if (!identified_) [[unlikely]] return identify_error_ == IdentifyError::NoAnswer ? CoreError::NoAnswer : CoreError::Unidentified;
  // (A devicetree `reg` that is too short for the product found: the PMU of a U85 would be read outside the window.)
  if (registers_.length() < register_block_bytes(identity_.product)) [[unlikely]] {
    identified_ = false;
    return CoreError::ShortWindow;
  }
  return CoreError::None;
}

CoreError EthosUCore::reset() {
  disarm();
  ready_ = false;
  if (!identified_) {
    const CoreError error = identify();
    if (error != CoreError::None) [[unlikely]] return error;
  } else {
    // After a power cycle the NPU clears its internal RAMs first (7.3 step 1: reset_status set); only STATUS may be read until that ends.
    uint32_t now = registers_.read32(r65::kStatus);
    if (now == kAllOnes) [[unlikely]] return CoreError::NoAnswer;
    if ((now & status::kResetting) && !registers_.poll32(r65::kStatus, status::kResetting, 0, time_, kResetTimeoutUs, kResetPollUs, &now)) [[unlikely]] {
      return CoreError::ResetTimeout;
    }
  }
  // 7.3 step 2: keep power, allow clock gating while stopped.
  const uint32_t idle = idle_q_bits();
  __atomic_store_n(&q_bits_, idle, __ATOMIC_RELAXED);
  registers_.write32(r65::kCmd, idle);
  // Step 3: the soft reset into the wanted levels; only STATUS may be read until it completes.
  registers_.write32(r65::kReset, r65::kReset_PendingCpl.place(settings_.privileged ? 1 : 0) | r65::kReset_PendingCsl.place(settings_.non_secure ? 1 : 0));
  uint32_t value = 0;
  if (!registers_.poll32(r65::kStatus, status::kResetting, 0, time_, kResetTimeoutUs, kResetPollUs, &value)) [[unlikely]] return CoreError::ResetTimeout;
  registers_.write32(r65::kCmd, idle);
  ++resets_;
  // The levels the NPU came out with (16: a write the APB protection rules refused leaves it at its power-on levels).
  const uint32_t prot = registers_.read32(r65::kProt);
  if (r65::kProt_ActiveCpl.take(prot) != (settings_.privileged ? 1u : 0u) || r65::kProt_ActiveCsl.take(prot) != (settings_.non_secure ? 1u : 0u)) [[unlikely]] {
    return CoreError::Protection;
  }
  // Step 4: everything the reset cleared.
  configure_memory();
  if (sram_) sram_->zero();   // 7.2 step 6: nothing an earlier job left in the SRAM survives a reset
  value = registers_.read32(r65::kStatus);
  if (value & (status::kRunning | status::kResetting | error_bits(identity_.product))) [[unlikely]] return CoreError::ResetFailed;
  // The PMU, cleared with everything else (15.2): its size, and the counter set that was running.
  const uint32_t pmcr = registers_.read32(r65::kPmcr + identity_.pmu_base());
  pmu_counters_ = r65::kPmcr_NumEventCnt.take(pmcr);
  pmu_.attach(registers_, identity_, pmu_counters_);
  pmu_.restore();
  ready_ = true;
  return CoreError::None;
}

void EthosUCore::configure_memory() {
  driver::IRegisterSpace& regs = registers_;
  switch (identity_.product) {
    case Product::U55:
      // 7.4 step 3 and 11.9: 32 reads and 16 writes on every limit; written regions on port M0.
      regs.write32(r55::kQconfig, kQconfigDram);
      regs.write32(r55::kRegioncfg, region_configuration(Product::U55));
      regs.write32(r55::kAxiLimit0, kU55AxiLimit);
      regs.write32(r55::kAxiLimit1, kU55AxiLimit);
      regs.write32(r55::kAxiLimit2, kU55AxiLimit);
      regs.write32(r55::kAxiLimit3, kU55AxiLimit);
      break;
    case Product::U65:
      regs.write32(r65::kQconfig, kQconfigDram);
      regs.write32(r65::kRegioncfg, kRegionCfgLinux);
      regs.write32(r65::kAxiLimit0, kU65AxiSram);
      regs.write32(r65::kAxiLimit2, kU65AxiDram);
      break;
    case Product::U85:
      regs.write32(r85::kQconfig, kQconfigDram);
      regs.write32(r85::kRegioncfg, kRegionCfgLinux);
      regs.write32(r85::kAxiSram, kU85AxiPort);
      regs.write32(r85::kAxiExt, kU85AxiPort);
      regs.write32(r85::kMemAttr + 0 * r85::kMemAttrStride, kU85MemSram);
      regs.write32(r85::kMemAttr + 2 * r85::kMemAttrStride, kU85MemDram);
      // 19: what mac_step_cycles does is not described; Arm's drivers write their default 0.
      regs.write32(r85::kPowerCtrl, 0);
      break;
  }
}

void EthosUCore::arm() { __atomic_store_n(&armed_, true, __ATOMIC_RELEASE); }

void EthosUCore::disarm() {
  __atomic_store_n(&armed_, false, __ATOMIC_SEQ_CST);
  while (__atomic_load_n(&in_routine_, __ATOMIC_SEQ_CST) != 0) {
    // A routine on another core is finishing its few register accesses.
  }
}

CoreError EthosUCore::start(const StreamStart& job) {
  if (!ready_) [[unlikely]] return CoreError::NotReady;
  if ((job.stream & 3) != 0 || job.bytes == 0 || (job.bytes & 3) != 0 || job.bytes > kMaxStreamBytes) [[unlikely]] return CoreError::BadStream;
  const uint64_t limit = uint64_t{1} << identity_.address_bits();
  if (job.stream >= limit || job.bytes > limit - job.stream) [[unlikely]] return CoreError::BadAddress;
  for (uint32_t n = 0; n < kRegionCount; ++n) {
    if (((job.regions >> n) & 1u) && job.region_base[n] >= limit) [[unlikely]] return CoreError::BadAddress;
  }
  const uint32_t now = registers_.read32(r65::kStatus);
  if (now == kAllOnes) [[unlikely]] return CoreError::NoAnswer;
  if (now & status::kResetting) [[unlikely]] return CoreError::NotReady;
  if (now & status::kRunning) [[unlikely]] return CoreError::Busy;   // 6: QBASE, QSIZE and BASEP must not change while a stream runs

  (void)__atomic_exchange_n(&event_, uint64_t{0}, __ATOMIC_ACQ_REL);
  const bool wide = identity_.product != Product::U55;   // the U55's high words are reserved (11.9)
  for (uint32_t n = 0; n < kRegionCount; ++n) {
    if (((job.regions >> n) & 1u) == 0) continue;
    const uint32_t at = r65::kBasep + n * r65::kBasepStride;
    registers_.write32(at, static_cast<uint32_t>(job.region_base[n]));
    if (wide) registers_.write32(at + 4, static_cast<uint32_t>(job.region_base[n] >> 32));
  }
  registers_.write32(r65::kQbase, static_cast<uint32_t>(job.stream));
  if (wide) registers_.write32(r65::kQbase + 4, static_cast<uint32_t>(job.stream >> 32));
  if (identity_.product == Product::U85) registers_.write32(r85::kQsize, 0);   // 10.1 step 4: Arm's core driver on U85
  registers_.write32(r65::kQsize, job.bytes);
  // Step 5: every configuration write (and the CPU's writes of the stream and the data) before the start bit.
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  __atomic_store_n(&q_bits_, 0u, __ATOMIC_RELAXED);   // both Q-channel enables clear while the stream runs (7.3, Arm's drivers)
  registers_.write32(r65::kCmd, command::kRun);
  return CoreError::None;
}

bool EthosUCore::running() { return (registers_.read32(r65::kStatus) & status::kRunning) != 0; }
uint32_t EthosUCore::read_status() { return registers_.read32(r65::kStatus); }
uint32_t EthosUCore::qread() { return registers_.read32(r65::kQread); }

bool EthosUCore::handle_interrupt() {
  if (!__atomic_load_n(&armed_, __ATOMIC_ACQUIRE)) return false;
  __atomic_fetch_add(&in_routine_, 1u, __ATOMIC_SEQ_CST);
  if (!__atomic_load_n(&armed_, __ATOMIC_SEQ_CST)) {
    __atomic_fetch_sub(&in_routine_, 1u, __ATOMIC_SEQ_CST);
    return false;
  }
  const uint32_t first = registers_.read32(r65::kStatus);
  if (first == kAllOnes || (first & status::kIrqRaised) == 0) {   // 14 step 1: not this device's (or a device that lost power)
    __atomic_fetch_sub(&in_routine_, 1u, __ATOMIC_SEQ_CST);
    return false;
  }
  // Step 2: acknowledge with the Q-channel bits of the state the NPU is in, and clear the history bits that were seen.
  const uint32_t q = (first & status::kRunning) ? 0u : idle_q_bits();
  __atomic_store_n(&q_bits_, q, __ATOMIC_RELAXED);
  const uint32_t history = first >> status::kHistoryShift;
  registers_.write32(r65::kCmd, q | command::kClearIrq | (history << command::kHistoryShift));
  // Step 3.
  const uint32_t after = registers_.read32(r65::kStatus);
  __atomic_fetch_or(&history_, history, __ATOMIC_RELAXED);
  __atomic_store_n(&event_, (uint64_t{first} << 32) | after, __ATOMIC_RELEASE);
  __atomic_fetch_add(&interrupts_, 1u, __ATOMIC_RELAXED);
  __atomic_fetch_sub(&in_routine_, 1u, __ATOMIC_SEQ_CST);
  if (completion_) completion_->signal();
  return true;
}

bool EthosUCore::take_event(InterruptEvent* event, uint32_t* history) {
  const uint64_t packed = __atomic_exchange_n(&event_, uint64_t{0}, __ATOMIC_ACQ_REL);
  if (history) *history = __atomic_exchange_n(&history_, 0u, __ATOMIC_ACQ_REL);
  if (packed == 0) return false;
  event->first = static_cast<uint32_t>(packed >> 32);
  event->after = static_cast<uint32_t>(packed);
  return true;
}

Progress EthosUCore::progress(uint32_t* qread_seen) {
  const uint32_t start = registers_.read32(r65::kQread);
  if (qread_seen) *qread_seen = start;
  if ((registers_.read32(r65::kStatus) & status::kRunning) == 0) return Progress::Stopped;
  const bool moved = driver::IRegisterSpace::poll(time_, kProgressWindowUs, kProgressPollUs, [&] { return registers_.read32(r65::kQread) != start; });
  return moved ? Progress::Moving : Progress::Stuck;
}

void EthosUCore::prepare_power_down() {
  disarm();
  ready_ = false;
  const uint32_t value = registers_.read32(r65::kStatus);
  const uint32_t idle = idle_q_bits();
  if (value != kAllOnes && (value & (status::kIrqRaised | status::kPmuIrq))) {
    registers_.write32(r65::kCmd, idle | command::kClearIrq | ((value >> status::kHistoryShift) << command::kHistoryShift));
  }
  __atomic_store_n(&q_bits_, idle | command::kPowerQ, __ATOMIC_RELAXED);
  registers_.write32(r65::kCmd, idle | command::kPowerQ);
}

}  // namespace hardware::ethos_u
