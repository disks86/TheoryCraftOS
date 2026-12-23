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

// The device object of one Cloud AI 100 card (docs/Hardware/Qualcomm/CloudAi100.md 4.1, 4.2, 7.1-7.10, 14.1, 14.2, 15.2, 15.3, 15.5, 15.6): it
// takes the PCI function, maps the MHI and DBC BARs, attaches the interrupt (or polls), and boots the card through every stage, starting the
// protocols of each execution environment as the card reports it:
//
//   power-up (7.3) -> [card left in SBL: SoC reset, wait for PBL, power-up again (7.9)] -> PBL: the SBL image over BHI/BHIe (7.4); EDL fails ->
//   READY and M0 (7.5) -> EE SBL: Sahara, boot log, boot timesync (7.6, 7.7) -> EE AMSS (EXECENV read again to confirm): the SBL channels reset,
//   then the control channel and its bring-up (7.8), SSR, RAS and periodic timesync -> ONLINE (7.10).
//
// While it runs, a service pass (the interrupt's thread half, a poll tick, or poll() from a test) does the 14.2 thread part: MHISTATUS and
// EXECENV read, SYS_ERR handled (15.3: OFFLINE, every waiter woken, every DBC released, MHI powered down, the protocols closed, the retired
// memory of timed-out calls freed, then the card booted again; in RDDM nothing is done to the card, 14.2), a card that was reset (a SoC reset
// requested by RAS or SSR, 15.6, or a link that reads all-ones, 6.1) waited for in PBL and booted again; then the event ring, the DBC
// responses and the periodic timesync tick.
//
// Channels with no protocol in this unit (loopback, diag, QDSS, telemetry, debug, IPCR) are not started: as on Linux, a channel is started only
// when a protocol prepares it.
//
// Interrupts (4.2, 14.1): single-vector MSI, vector 0 shared by MHI and every DBC (gap G-MSI17), and only when the platform can say where the
// message goes (IQcomAicMessageAddress: integration request R2); otherwise everything is polled, which 14.4 and the contract allow.
//
// Threads and locks. device_mutex_ serializes boot, recovery, suspend, resume, stop and the service pass; it is never taken by the MHI listener
// (which only sets atomic flags) or by the fast routine. The work routine takes it with try_lock: while a boot holds it, the boot loop processes
// events itself, and the work routine drains only the DBC responses. Lock order: device_mutex_, then the protocols' locks, then the MHI's.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/PciFunctionPower.hpp"
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicBhi.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicBootLog.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicChannel.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicControl.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDataPath.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicFamily.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicManage.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhi.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicPci.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicRas.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicSahara.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicSsr.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicTimesync.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::qcom_aic {

// Where an MSI for `vector` must be sent (the x86 local APIC address of the core that takes the driver-unit vectors). The shared layer cannot tell a
// unit yet (integration request R2); until it can, nobody provides one and the card is polled.
class IQcomAicMessageAddress {
 public:
  [[nodiscard]] virtual bool message_address(uint32_t vector, uint64_t* address) = 0;

 protected:
  constexpr IQcomAicMessageAddress() = default;
  ~IQcomAicMessageAddress() = default;
};

// 15.4 / 8.5 crash dumps are kept in memory up to this size (a larger one is refused); the latest of each kind stays readable.
inline constexpr uint64_t kQcomAicDumpLimit = 64ull << 20;

class QcomAicDevice final : private IMhiListener, private IQcomAicControlEvents {
 public:
  enum class Phase : uint8_t {
    Stopped,          // nothing touched
    PowerUp,          // 7.3, 7.4, 7.5
    WaitEnvironment,  // in M0, waiting for the EE event of SBL or AMSS
    Sbl,              // the SBL protocols run (7.7)
    Online,           // 7.8 done: the control channel is up
    Crashed,          // SYS_ERR in RDDM: nothing is done to the card (14.2) until reset()
    Failed,           // a boot or a recovery failed (status() says where)
    Suspended,
  };
  static const char* phase_name(Phase phase);

  struct Options {
    bool polled_datapath = false;              // 14.4 datapath_polling
    bool service_thread = true;                // a thread that runs a service pass every service_interval_us (tests turn it off and call poll())
    uint64_t service_interval_us = 10'000;
    uint64_t boot_timeout_us = 120'000'000;    // from power-up to ONLINE (the document gives none: the unit's choice)
    uint64_t boot_poll_us = 10'000;            // the boot loop's delay when a round found nothing to do
    uint64_t control_timeout_us = kControlResponseTimeoutUs;
    IQcomAicWallClock* clock = nullptr;        // R3
    IQcomAicMessageAddress* msi = nullptr;     // R2
    // 8.6: the MHI RAM dump through the BHIe receive vector. 0: off, as qaic has it (no source gives the dump size, G-RDDM).
    uint64_t rddm_bytes = 0;
    uint32_t rddm_segment_bytes = 512 * 1024;
  };

  struct Counters {
    uint32_t boots = 0;           // boots that reached ONLINE
    uint32_t sys_errors = 0;      // SYS_ERR seen (15.3)
    uint32_t fatal_errors = 0;    // SYS_ERR in PBL, EDL or PTHRU (logged only, 15.3)
    uint32_t card_resets = 0;     // SoC resets seen (RAS, SSR, reset(), a lost link) and recovered from
    uint32_t sbl_recoveries = 0;  // 7.9
    uint32_t service_failures = 0;   // an AMSS or SBL service other than Sahara and control that could not start
    uint32_t interrupts = 0;
    uint32_t rddm_dumps = 0;      // RAM dumps collected (8.6)
    uint32_t rddm_failures = 0;   // RAM dumps the device reported an error for, or that did not arrive in time
  };

  // `services` as the bind context lends them (allocator, time and pci are required: start() fails without them).
  QcomAicDevice(const driver::DriverServices& services, const PciDeviceInfo& function, const Options& options);
  QcomAicDevice(const QcomAicDevice&) = delete;
  QcomAicDevice& operator=(const QcomAicDevice&) = delete;
  ~QcomAicDevice() { stop(); }

  // 7.1 and the whole boot to ONLINE. False leaves the function as it was found (decoding and bus mastering off, DMA released, interrupt
  // detached, nothing allocated); status() names the step.
  [[nodiscard]] bool start();
  // Powers MHI down (15.6 "removing the driver"), frees everything, and lets go of the function.
  void stop();
  // 15.5: refused (false, nothing changed) while a DBC has submissions in flight or the card is not ONLINE.
  [[nodiscard]] bool suspend();
  // 15.5: D0, the PCI header back, decoding and bus mastering, and a boot from scratch.
  [[nodiscard]] bool resume();
  // 15.6 "before a PCI reset" and "after a PCI reset".
  void before_reset();
  [[nodiscard]] bool after_reset();
  // A SoC reset (6.3) and a boot from scratch (also the way out of Crashed).
  [[nodiscard]] bool reset();
  // 8.6 step 4 outside a panic: MHICTRL.MHISTATE = SYS_ERR, then BHI_EXECENV every 2 ms for up to 200 ms until RDDM. True when the card is in
  // RDDM; the service pass then collects the RAM dump (with Options::rddm_bytes) and the device is Crashed until reset(). False when the device
  // is not ONLINE or the card never got there (it is left to its own SYS_ERR handling).
  [[nodiscard]] bool force_crash_dump();
  // One service pass from the caller's thread (the work routine's body): for tests without threads and for polling.
  void poll();

  const char* status() const { return __atomic_load_n(&status_, __ATOMIC_ACQUIRE); }
  Phase phase() const { return static_cast<Phase>(__atomic_load_n(&phase_, __ATOMIC_ACQUIRE)); }
  bool online() const { return phase() == Phase::Online; }
  const DeviceId& id() const { return *id_; }
  const FamilyConfig& config() const { return *config_; }
  bool interrupt_attached() const { return __atomic_load_n(&irq_attached_, __ATOMIC_ACQUIRE); }
  uint32_t serial_number() const { return serial_; }
  Counters counters();   // (takes device_mutex_: not from inside a boot)

  // The parts, while started (nullptr otherwise): what the upper layers use. Valid from a successful start() until stop().
  QcomAicMhi* mhi() { return card_ ? &card_->mhi : nullptr; }
  QcomAicControl* control() { return card_ ? &card_->control : nullptr; }
  QcomAicManage* manage() { return card_ ? &card_->manage : nullptr; }
  QcomAicDataPath* data_path() { return card_ ? &card_->data : nullptr; }
  QcomAicSahara* sahara() { return card_ ? &card_->sahara : nullptr; }
  QcomAicBootLog* boot_log() { return card_ ? &card_->boot_log : nullptr; }
  QcomAicBootTimesync* boot_timesync() { return card_ ? &card_->boot_timesync : nullptr; }
  QcomAicPeriodicTimesync* periodic_timesync() { return card_ ? &card_->periodic : nullptr; }
  QcomAicRas* ras() { return card_ ? &card_->ras : nullptr; }
  QcomAicSsr* ssr() { return card_ ? &card_->ssr : nullptr; }
  QcomAicDumpBuffer* sahara_dumps() { return card_ ? &card_->sahara_dumps : nullptr; }
  QcomAicDumpBuffer* ssr_dumps() { return card_ ? &card_->ssr_dumps : nullptr; }
  QcomAicDumpBuffer* rddm_dumps() { return card_ ? &card_->rddm_dumps : nullptr; }

 private:
  // Everything that needs the mapped BARs: made in start(), destroyed in stop().
  struct Card {
    Card(driver::IRegisterSpace& mhi_space, driver::IRegisterSpace& dbc_space, driver::ITimeSource& time, allocators::IAllocator& allocator,
         const FamilyConfig& config, driver::IFirmwareSource* firmware, const Options& options, IQcomAicControlEvents* events);
    QcomAicDumpBuffer sahara_dumps;
    QcomAicDumpBuffer ssr_dumps;
    QcomAicDumpBuffer rddm_dumps;
    QcomAicRddm rddm;
    QcomAicMhi mhi;
    QcomAicDataPath data;
    QcomAicSahara sahara;
    QcomAicBootLog boot_log;
    QcomAicBootTimesync boot_timesync;
    QcomAicControl control;
    QcomAicManage manage;
    QcomAicSsr ssr;
    QcomAicRas ras;
    QcomAicPeriodicTimesync periodic;
  };
  // What the listener saw since the last look (set from the event pass, taken by the device's thread).
  enum Seen : uint32_t { kSeenSbl = 1u << 0, kSeenAmss = 1u << 1, kSeenSysErr = 1u << 2, kSeenRddm = 1u << 3 };

  // --- IMhiListener (inside the event pass: atomics only)
  void on_execution_environment(reg::ExecEnv ee) override;
  void on_mhi_state(uint8_t state) override;
  void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) override;
  // --- IQcomAicControlEvents (forwarded to the MANAGE layer)
  void on_orphan_deactivate(uint32_t dbc_id) override;

  [[nodiscard]] bool fail(const char* text);   // status, Failed phase; returns false
  void set_phase(Phase phase) { __atomic_store_n(&phase_, static_cast<uint8_t>(phase), __ATOMIC_RELEASE); }
  void set_status(const char* text) { __atomic_store_n(&status_, text, __ATOMIC_RELEASE); }

  // --- under device_mutex_
  [[nodiscard]] bool boot();                     // power-up to ONLINE (the card is in any state the document allows at power-up)
  [[nodiscard]] bool power_up_and_load();        // 7.3, 7.9, 7.4, 7.5
  [[nodiscard]] bool load_first_stage();         // 7.4 steps 2-4
  // One round of the boot or service state machine: events, then what they asked for. True when it did something.
  bool advance();
  [[nodiscard]] bool enter_sbl();                // 7.6 SBL, 7.7
  [[nodiscard]] bool enter_mission_mode();       // 7.6 AMSS, 7.8
  void stop_sbl_services();
  void teardown();                               // 15.3 step 1-3 / 15.5 / 15.6 "before a reset": OFFLINE, released, powered down, closed
  [[nodiscard]] bool recover_after_reset();      // the card was reset: wait for PBL, boot again
  [[nodiscard]] bool recover_from_sys_err();     // 15.3
  void service_locked();                         // the 14.2 thread part and the rest of a service pass
  void release_function();                       // undoes start() up to the PCI function

  // --- interrupts
  [[nodiscard]] bool attach_interrupt();
  void detach_interrupt();
  static bool on_interrupt(void* context);       // fast routine: DBC responses noted, the work signalled
  static void on_work(void* context);            // thread half
  static void service_main(void* context);       // the service thread
  void stop_threads();

  driver::DriverServices services_;
  PciDeviceInfo function_;
  Options options_;
  const DeviceId* id_ = nullptr;
  const FamilyConfig* config_ = nullptr;

  Optional<QcomAicPci> pci_;
  Optional<PciMsi> msi_;
  PciSavedHeader saved_header_;
  driver::MmioRegisterSpace mhi_storage_, dbc_storage_;
  UniquePointer<Card> card_;
  Optional<QcomAicSessionIds> session_ids_;

  kernel::Mutex device_mutex_;
  driver::DeferredWork work_;
  kernel::Thread* service_thread_ = nullptr;
  bool service_stopping_ = false;   // atomic
  uint32_t irq_line_ = 0, irq_vector_ = 0;
  bool irq_attached_ = false;       // atomic

  uint32_t seen_ = 0;               // Seen bits (atomic)
  uint8_t phase_ = static_cast<uint8_t>(Phase::Stopped);
  const char* status_ = "stopped";
  uint32_t serial_ = 0;
  uint32_t ras_resets_seen_ = 0, ssr_resets_seen_ = 0;
  Counters counters_;               // written under device_mutex_ (interrupts: atomic)
};

}  // namespace hardware::qcom_aic
