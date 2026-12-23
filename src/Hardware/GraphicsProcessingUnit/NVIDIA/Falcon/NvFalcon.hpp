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

// One falcon microcontroller as the host sees it (docs/Hardware/Nvidia/Falcon.md sections 3 to 7, 9 and 14): capabilities, reset, IMEM / DMEM
// / EMEM PIO, DMA, boot and wait, the PC trace, instance binding and the interrupt causes. Every loader and protocol of the unit is built on it.
//
// The falcon is reached through the BAR0 register space of its GPU (an IRegisterSpace the family unit lends; PMC_ENABLE and PMC_BOOT_0 are
// in the same space) and waits through the ITimeSource it was given. Not synchronized: the owner of a falcon serializes its calls (one
// falcon, one thread at a time; different falcons of one GPU may be driven from different threads, since they share no register).
// interrupt_pending() is the exception: it only reads, and may run in an interrupt routine.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_falcon {

// Timeouts of section 6 ("Polling and timeouts used by the reference drivers"), in microseconds, and the poll intervals the unit uses (the
// document gives no intervals except for FSP; these are the unit's choice).
inline constexpr uint64_t kResetReadyTimeoutUs = 150;
inline constexpr uint64_t kScrubDmactlTimeoutUs = 10'000;
inline constexpr uint64_t kScrubLegacyTimeoutUs = 2'000'000;
inline constexpr uint64_t kScrubHwcfg2TimeoutUs = 20'000;
inline constexpr uint64_t kCoreSelectTimeoutUs = 10'000;
inline constexpr uint64_t kHaltTimeoutUs = 2'000'000;
inline constexpr uint64_t kBindTimeoutUs = 10'000;
inline constexpr uint64_t kDmaChunkTimeoutUs = 2'000'000;
inline constexpr uint64_t kBootRomHaltTimeoutUs = 2'000'000;
inline constexpr uint64_t kShortPollUs = 10;      // waits of 10 to 20 ms
inline constexpr uint64_t kLongPollUs = 100;      // waits of 2 s
inline constexpr uint64_t kEngineResetDelayUs = 10;

inline constexpr uint32_t kBlockBytes = 256;      // IMEM block, DMA chunk
inline constexpr uint32_t kEmemAddress = 0x01000000;   // DMEM addresses at or above this are EMEM (section 6)
inline constexpr uint32_t kMailboxSentinel = 0xcafebeef;

// HWCFG1 / HWCFG (section 1).
struct NvFalconCapabilities {
  uint8_t version = 0;          // core version 0..7 (0 on chips without HWCFG1)
  uint8_t security_model = 0;   // 0 none, 2 light secure, 3 heavy secure
  uint8_t subversion = 0;
  uint8_t imem_ports = 0, dmem_ports = 0;
  uint32_t imem_bytes = 0, dmem_bytes = 0;
  bool secret = false;          // has a secret key: the boot ROM must halt before a load (7.6). Version 0: SEC only; later: security model != 0
};

// Memory target of a DMA index (FBIF_TRANSCFG bits 1:0) and of an instance block (NXTCTX bits 29:28).
enum class NvFalconDmaTarget : uint8_t { LocalFb = 0, CoherentSystem = 1, NonCoherentSystem = 2 };
enum class NvFalconInstanceTarget : uint8_t { Vram = 0, CoherentSystem = 2, NonCoherentSystem = 3 };

// One DMA load into IMEM or DMEM (section 6, "DMA transfers"). The image lies in device memory (`source`, from IAllocator::allocate_dma or
// allocate_device: its pointer is its bus address). `tag` is the FBOFFS of the first 256-byte chunk: for IMEM it becomes the virtual address
// (tag) of the blocks written; for DMEM it does too when set_dmtag is set. DMATRFBASE is programmed as (source + source_offset - tag) >> 8, so
// that source + source_offset is what lands at falcon_address. The transfer moves whole 256-byte chunks: `bytes` is rounded up, and the
// rounded range must lie inside `source`.
struct NvFalconDmaLoad {
  ConstByteView source;
  uint64_t source_offset = 0;
  uint32_t bytes = 0;
  uint32_t falcon_address = 0;
  uint32_t tag = 0;
  bool imem = false;
  bool secure = false;          // IMEM blocks marked secure (DMATRFCMD bit 2)
  bool set_dmtag = false;       // DMEM: tag the blocks with FBOFFS (DMATRFCMD bit 16; NVIDIA RM, never set by the Linux drivers)
  uint8_t dma_index = 0;        // DMATRFCMD ctxdma (both Linux drivers use 0)
};

// Boot and wait (7.5).
struct NvFalconBoot {
  uint32_t boot_vector = 0;
  bool has_mailbox0 = false;     // false: MAILBOX0 = 0xcafebeef as a sentinel
  uint32_t mailbox0 = 0;
  bool has_mailbox1 = false;
  uint32_t mailbox1 = 0;
  bool force_cpuctl = false;     // nouveau's HS boot always writes CPUCTL; otherwise CPUCTL_ALIAS when CPUCTL bit 6 is set
  bool wait = true;              // poll for the halt (HS images); false: start and return (RTOS images)
  uint64_t timeout_us = kHaltTimeoutUs;
  bool check_mailbox0 = false;   // compare MAILBOX0 with expected_mailbox0 after the halt (the success values of 8.4)
  uint32_t expected_mailbox0 = 0;
  uint32_t irqsclr = 0;          // interrupt bits to clear after the halt (0x10 for most pre-Turing ACR images); 0 = none
};
struct NvFalconBootResult {
  uint32_t mailbox0 = 0, mailbox1 = 0;
};

// The PC trace and the security state at a halt (14, step 3).
struct NvFalconTrace {
  uint32_t sctl = 0;
  uint32_t count = 0;           // entries read (TRACEIDX bits 23:16)
  uint32_t pc[256] = {};
};

// The exception and external-error registers (Falcon.Registers.md EXCI, EXTERRADDR/EXTERRSTAT).
struct NvFalconException {
  uint32_t pc = 0;              // EXPC with EXPC_HIGH above bit 19
  uint8_t cause = 0;            // EXCAUSE
};
struct NvFalconExternalError {
  bool valid = false;
  uint32_t address = 0;         // EXTERRADDR
  uint32_t pc = 0;              // EXTERRSTAT bits 23:0
  uint8_t status = 0;           // EXTERRSTAT bits 27:24: 0 ACK_POS, 1 ACK_TOUT
};
const char* nv_falcon_exception_name(uint8_t cause);

// What a caller of service_interrupts() wants done with each cause (14). The routines run in the caller's thread (not an interrupt routine).
class INvFalconInterruptHandler {
 public:
  virtual void on_message() = 0;                                      // SWGEN0: drain the queues
  virtual void on_halt(const NvFalconTrace& trace) = 0;               // HALT: the firmware stopped
  virtual void on_other(uint32_t bits) = 0;                           // anything else (reported, then cleared)

 protected:
  INvFalconInterruptHandler() = default;
  ~INvFalconInterruptHandler() = default;
};

class NvFalcon {
 public:
  NvFalcon(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFalconConfig& config) : bar0_(bar0), time_(time), config_(config) {}
  NvFalcon(const NvFalcon&) = delete;
  NvFalcon& operator=(const NvFalcon&) = delete;

  const NvFalconConfig& config() const { return config_; }
  driver::IRegisterSpace& bar0() { return bar0_; }
  driver::ITimeSource& time() { return time_; }

  // --- Registers (offsets from the falcon base / the PFALCON2 base). 32-bit accesses only (section 4).
  uint32_t read(uint32_t offset) { return bar0_.read32(uint64_t{config_.base} + offset); }
  void write(uint32_t offset, uint32_t value) { bar0_.write32(uint64_t{config_.base} + offset, value); }
  uint32_t mask(uint32_t offset, uint32_t bits, uint32_t value) { return bar0_.update32(uint64_t{config_.base} + offset, bits, value); }
  uint32_t read2(uint32_t offset) { return bar0_.read32(uint64_t{config_.base} + config_.falcon2 + offset); }
  void write2(uint32_t offset, uint32_t value) { bar0_.write32(uint64_t{config_.base} + config_.falcon2 + offset, value); }
  [[nodiscard]] bool poll(uint32_t offset, uint32_t bits, uint32_t expected, uint64_t timeout_us, uint64_t interval_us, uint32_t* last = nullptr) {
    return bar0_.poll32(uint64_t{config_.base} + offset, bits, expected, time_, timeout_us, interval_us, last);
  }

  // A poll whose failure says why: Timeout, or DeviceLost / PrivBlocked when the last read was all-ones / a priv error.
  [[nodiscard]] NvFalconStatus wait(uint32_t offset, uint32_t bits, uint32_t expected, uint64_t timeout_us, uint64_t interval_us);

  // --- Capabilities (section 1). Reads HWCFG1 (unless the chip predates it) and HWCFG. PrivBlocked / DeviceLost when they read as errors.
  [[nodiscard]] NvFalconStatus probe();
  bool probed() const { return probed_; }
  const NvFalconCapabilities& capabilities() const { return capabilities_; }

  // --- Reset (7.1). reset() is nouveau's disable followed by enable; the halves are offered for teardown (disable) and resume.
  [[nodiscard]] NvFalconStatus reset();
  [[nodiscard]] NvFalconStatus disable();
  [[nodiscard]] NvFalconStatus enable();
  // The pieces, for the sequences that use them alone.
  void reset_prepare();                               // GA102+: HWCFG2 reset_ready, up to 150 us, never an error
  [[nodiscard]] NvFalconStatus engine_reset();         // reset_prepare, 0x3c0 bit 0 for 10 us, wait for scrubbing
  [[nodiscard]] NvFalconStatus wait_scrubbing();       // dummy RMW of MAILBOX0, then the configured wait
  [[nodiscard]] NvFalconStatus select_falcon_core();   // GA102+: BCR_CTRL = 0 if RISC-V is selected, poll VALID (10 ms)
  [[nodiscard]] NvFalconStatus reset_into_riscv();     // GA102+ GSP: engine reset, then BCR_CTRL = VALID | RISC-V | BRFETCH (0x111)
  bool riscv_active();                                // the RISC-V core is selected and running (TU102 0x240 bit 0, GA102 0x388 bit 7)
  bool riscv_halted();                                // GA102+ RISC-V halted (0x388 bit 4)
  void write_rm();                                    // RM (0x084) = PMC_BOOT_0
  // The falcon's PMC_ENABLE bits and reset register (GT215 PMU 0x022210 bit 0) set or cleared, nothing else: the legacy engines of 7.6 are
  // powered this way by their owner before init.
  void pmc_enable(bool on);
  bool pmc_enabled();                                 // every PMC bit and the reset register's bit 0 set (true when it has neither)

  // --- PIO (section 6). Addresses and sizes are checked against HWCFG; probe() first.
  // IMEM, version 3+: 256-byte aligned address, one tag per block starting at `tag`, the last block padded with zeros (unless `pad` is
  // false: then only the code's words are written, rounded up to a whole word, as nouveau's legacy PMU upload of 7.7 does).
  [[nodiscard]] NvFalconStatus imem_write(uint32_t address, ConstByteView code, uint32_t tag, bool secure, uint8_t port = 0, bool pad = true);
  // DMEM write / read: 4-byte aligned; a trailing partial word is written zero-filled and read from the whole last word. Addresses at or
  // above kEmemAddress go to EMEM on falcons that have it.
  [[nodiscard]] NvFalconStatus dmem_write(uint32_t address, ConstByteView data, uint8_t port = 0);
  [[nodiscard]] NvFalconStatus dmem_read(uint32_t address, ByteView out, uint8_t port = 0);
  // Version 0..2: the upload window at 0xff8/0xff4 (code from IMEM 0, data from DMEM 0). `zero_fill_to`, if larger than the data, is the
  // byte count up to which zero words follow it (7.6: the rest of DMEM after a PIO data upload).
  [[nodiscard]] NvFalconStatus legacy_upload(bool code, ConstByteView data, uint32_t zero_fill_to = 0);
  // Zero DMEM from `from` to its end (7.6 after a PIO data upload), version 3+ (version 0..2: legacy_upload's zero_fill_to).
  [[nodiscard]] NvFalconStatus dmem_zero_from(uint32_t from, uint8_t port = 0);

  // --- DMA (section 6).
  // Physical DMA without a context: FBIF_CTL bit 7, DMACTL = 0, TRANSCFG(index) = physical | target under the mask 0x10007.
  void enable_physical_dma(uint8_t index = 0, NvFalconDmaTarget target = NvFalconDmaTarget::CoherentSystem);
  [[nodiscard]] NvFalconStatus dma_load(const NvFalconDmaLoad& load);

  // --- Instance binding (7.2). `address` is the instance block's address (4 KiB aligned). The PMU variant is used on configs with pmu_bind.
  [[nodiscard]] NvFalconStatus bind_instance(NvFalconInstanceTarget target, uint64_t address);
  uint32_t bind_state();

  // --- Boot (7.5).
  [[nodiscard]] NvFalconStatus boot(const NvFalconBoot& request, NvFalconBootResult* result = nullptr);
  void start_cpu(bool force_cpuctl = false);           // CPUCTL = 2, or CPUCTL_ALIAS = 2 when CPUCTL bit 6 is set
  bool halted() { return (read(reg::kCpuctl) & reg::kCpuctl_Halted.mask()) != 0; }

  // --- Debug.
  void read_trace(NvFalconTrace* out);
  NvFalconException read_exception();
  NvFalconExternalError read_external_error(bool clear);

  // --- Interrupts (14).
  // The causes routed to the host's normal interrupt: IRQSTAT & IRQDEST & ~(IRQDEST >> 16), or, while the RISC-V core is the active one,
  // IRQSTAT & RISCV_IRQMASK & RISCV_IRQDEST. 0 for a register that reads as a priv error or all-ones. Only reads: safe in an interrupt routine.
  uint32_t interrupt_pending();
  // Handles every pending cause once: SWGEN0 (handler, then IRQSCLR 0x40), HALT (trace, handler, IRQSCLR 0x10), the rest (handler, IRQSCLR);
  // INTR_RETRIGGER on GA100+ after all were handled. Returns the bits that were pending (0: not this falcon's interrupt).
  uint32_t service_interrupts(INvFalconInterruptHandler& handler);
  void enable_interrupts(uint32_t bits) { write(reg::kIrqmset, bits); }
  void disable_interrupts(uint32_t bits = 0xffffffffu) { write(reg::kIrqmclr, bits); }
  void set_interrupt_routing(uint32_t irqdest) { write(reg::kIrqdest, irqdest); }
  void raise_interrupt(uint32_t bits) { write(reg::kIrqsset, bits); }
  void clear_interrupts(uint32_t bits) { write(reg::kIrqsclr, bits); }

  // The GA102+ SEC2 vector in the Turing+ interrupt tree: the low byte of falcon + 0x3e0, read after the falcon core is selected (14).
  // Unsupported elsewhere (other falcons take their vector from PTOP, pre-Turing ones use config().pmc_interrupt).
  [[nodiscard]] NvFalconStatus interrupt_vector(uint8_t* out);

  // --- The debug-mode bit (8.3): bit 20 of the configured debug register. False when the falcon has none.
  bool debug_mode();

 private:
  [[nodiscard]] NvFalconStatus check_ready() const;
  [[nodiscard]] NvFalconStatus wait_bind_state(uint32_t state, bool with_interrupt);
  // The control/data register pair of a DMEM or EMEM access at `address`, after the range checks.
  [[nodiscard]] NvFalconStatus data_port(uint32_t address, uint64_t bytes, uint8_t port, uint32_t* control, uint32_t* data, uint32_t* offset) const;

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvFalconConfig config_;
  NvFalconCapabilities capabilities_;
  bool probed_ = false;
};

}  // namespace hardware::nv_falcon
