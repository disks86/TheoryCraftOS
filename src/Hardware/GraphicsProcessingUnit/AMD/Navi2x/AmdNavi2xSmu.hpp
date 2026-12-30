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

// The SMU (MP1) of GC 10.3 through the FirmwarePspSmu unit (docs/Hardware/AMD/Navi2x.md 8, 15.1, 15.3, 15.4, 15.6, 15.7;
// FirmwarePspSmu.md 6.5, 6.8, 7.3, 15.4, 15.6, 15.9, 15.10):
//   - AmdNavi2xFwDevice: the IAmdFwDevice the firmware unit works through: the register BAR, the MP0 / MP1 / THM / SMUIO / GC / PWR /
//     NBIO segment bases of the discovery table, SMN through the NBIO PCIE pair, and the HDP and GPU memory of the platform;
//   - AmdNavi2xSmu: the swsmu mailbox of the chip's MP1 version (MP1 11.0.7 to 11.0.13 Sienna Cichlid, 11.5.0 / 11.5.2 Van Gogh, 13.0.1 /
//     13.0.3 / 13.0.8 Yellow Carp, 13.0.5), the version reads, the driver table, the bring-up of FirmwarePspSmu 7.3 with this chip's
//     hooks (VCN and JPEG power-up on the APUs, the DPM level tables, the thermal range of the power-play table), the temperatures and fan
//     of the metrics table, the GFXOFF vote with CPU-access holds, mode 1 / mode 2, the PrepareMp1 notices and the suspend plan of 15.10.
// The SMU image itself is loaded by the PSP (D1); the APUs' SMU firmware is part of the system firmware (8).
//
// Locking: the mailbox serialises messages (its own mutex). The GFXOFF state is under its own mutex, the metrics copy under another;
// neither is held while the other is taken.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMetrics.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuStart.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xUmc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi2x {

// ------------------------------------------------------------------------------------------------------------------------------------ device

// What the firmware unit needs from the rest of the driver besides registers: HDP and GPU memory (the GMC of 9 and the HDP of 9.4).
class IFwMemory {
 public:
  virtual void hdp_flush() = 0;
  virtual void hdp_invalidate() = 0;
  [[nodiscard]] virtual bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) = 0;
  virtual void release(amd_fw::GpuBuffer& buffer) = 0;
  virtual uint64_t vram_bytes() const = 0;

 protected:
  constexpr IFwMemory() = default;
  ~IFwMemory() = default;
};

inline constexpr uint32_t kFwIps = static_cast<uint32_t>(amd_fw::Ip::Count);
inline constexpr uint32_t kFwInstances = 2;
inline constexpr uint32_t kFwSegments = amd_core::kMaxSegments;

// The discovery block of a firmware-unit IP (MP0, MP1, THM, SMUIO, GC, PWR, NBIO).
amd_core::Ip discovery_ip(amd_fw::Ip ip);

class AmdNavi2xFwDevice final : public amd_fw::IAmdFwDevice {
 public:
  AmdNavi2xFwDevice(amd_core::AmdCoreMmio& mmio, IFwMemory& memory) : mmio_(mmio), memory_(memory) {}
  AmdNavi2xFwDevice(const AmdNavi2xFwDevice&) = delete;
  AmdNavi2xFwDevice& operator=(const AmdNavi2xFwDevice&) = delete;

  // Takes the segment bases of instances 0 and 1 of every firmware-unit IP from the table. False: MP0 or MP1 has no segment 0 (the PSP and
  // the SMU cannot be reached).
  [[nodiscard]] bool load_bases(const amd_core::DiscoveryTable& table);
  void set_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t dword_base);

  driver::IRegisterSpace& registers() override { return mmio_.space(); }
  [[nodiscard]] bool segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const override;
  // SMN through the PCIE pair; a refused access reads all-ones (and a write is dropped), the value a device that is gone gives.
  uint32_t smn_read32(uint32_t address) override;
  void smn_write32(uint32_t address, uint32_t value) override;
  void hdp_flush() override { memory_.hdp_flush(); }
  void hdp_invalidate() override { memory_.hdp_invalidate(); }
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) override {
    return memory_.allocate(bytes, alignment, placement, out);
  }
  void release(amd_fw::GpuBuffer& buffer) override { memory_.release(buffer); }
  uint64_t vram_bytes() const override { return memory_.vram_bytes(); }

 private:
  amd_core::AmdCoreMmio& mmio_;
  IFwMemory& memory_;
  uint32_t bases_[kFwIps][kFwInstances][kFwSegments] = {};
  bool present_[kFwIps][kFwInstances][kFwSegments] = {};
};

// ------------------------------------------------------------------------------------------------------------------------------------ SMU

inline amd_fw::IpVersion fw_version(IpVersion v) { return amd_fw::ip(v.major, v.minor, v.revision); }

// The back end a GC 10.3 chip's MP1 version is served by (15.6). False: not an MP1 version of this family.
[[nodiscard]] bool navi2x_smu_backend(IpVersion mp1, amd_fw::swsmu::Backend* out);

// What prepare_smu() resolved: the traits of the MP1 version and the mailboxes as BAR offsets.
struct SmuSetup {
  amd_fw::IpVersion gc;
  amd_fw::IpVersion mp1;
  amd_fw::IpVersion thm;
  bool apu = false;
  bool virtual_function = false;
  amd_fw::SmuTraits traits;
  amd_fw::ResolvedMailbox mailbox;
  amd_fw::ResolvedMailbox debug;
  bool has_debug = false;
  uint32_t bios_scratch0_dword = 0;   // AtomBios: firmware_info.bios_scratch_reg_startaddr (BACO exit clears scratch 6 and 7)
};
enum class SmuSetupStatus : uint8_t { kOk, kNotNavi2x, kUnknownMp1, kNoMailbox };
const char* smu_setup_status_name(SmuSetupStatus status);
// `thm` is the THM version of the discovery table (0.0.0: none listed).
[[nodiscard]] SmuSetupStatus prepare_smu(amd_fw::IAmdFwDevice& device, IpVersion gc, IpVersion mp1, IpVersion thm, bool apu,
                                         bool virtual_function, uint32_t bios_scratch0_dword, SmuSetup* out);

// One clock's DPM levels as the firmware reports them (FirmwarePspSmu.md 7.3 step 12).
inline constexpr uint32_t kMaxDpmLevels = 16;
struct DpmClockTable {
  bool valid = false;            // the clock's DPM feature is enabled and the levels were read
  bool fine_grained = false;     // only the minimum and the maximum are levels; anything between may be set
  uint32_t count = 0;            // levels kept (at most kMaxDpmLevels; 2 for a fine-grained clock)
  uint32_t mhz[kMaxDpmLevels] = {};
  uint32_t min_mhz() const { return count ? mhz[0] : 0; }
  uint32_t max_mhz() const { return count ? mhz[count - 1] : 0; }
};
// The clocks the DPM tables are built for, in this order.
inline constexpr amd_fw::swsmu::Clock kDpmClocks[] = {
    amd_fw::swsmu::Clock::Gfxclk, amd_fw::swsmu::Clock::Socclk, amd_fw::swsmu::Clock::Uclk, amd_fw::swsmu::Clock::Fclk,
    amd_fw::swsmu::Clock::Dcefclk, amd_fw::swsmu::Clock::Vclk, amd_fw::swsmu::Clock::Dclk,
};
inline constexpr uint32_t kDpmClockCount = sizeof(kDpmClocks) / sizeof(kDpmClocks[0]);
// The DPM feature that governs a clock of kDpmClocks (VCLK and DCLK: MM_DPM_PG on the discrete chips, VCN_DPM on the APUs).
amd_fw::swsmu::Feature dpm_feature_of(amd_fw::swsmu::Clock clock, bool apu);

// The inputs of the bring-up that come from outside the SMU: the power-play table and its thermal range (AtomBios powerplayinfo or the
// SMU firmware header, FirmwarePspSmu.md 7.3 step 6), and the PCIe levels of the slot.
struct SmuStartInputs {
  amd_fw::SwsmuStartConfig config;   // driver_table is filled by start()
  bool thermal_known = false;
  int32_t thermal_minimum_c = 0, shutdown_c = 0;
};

class AmdNavi2xSmu final : public IGfxoffControl {
 public:
  AmdNavi2xSmu(amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, allocators::IAllocator& allocator, const SmuSetup& setup);
  ~AmdNavi2xSmu();
  AmdNavi2xSmu(const AmdNavi2xSmu&) = delete;
  AmdNavi2xSmu& operator=(const AmdNavi2xSmu&) = delete;

  const SmuSetup& setup() const { return setup_; }
  amd_fw::swsmu::Backend backend() const { return setup_.traits.backend; }
  amd_fw::SwsmuMailbox& mailbox() { return mailbox_; }
  amd_fw::AmdFwSmuControl& control() { return control_; }
  amd_fw::AmdFwSmuPower& power() { return power_; }

  // 7.3 step 2: MP1 FIRMWARE_FLAGS.INTERRUPTS_ENABLED.
  bool pmfw_running();
  // 7.3 step 3: GetSmuVersion and GetDriverIfVersion; the metrics layout is chosen from both.
  [[nodiscard]] amd_fw::SmuStatus read_versions();
  uint32_t smu_version() const { return control_.smu_version(); }
  uint32_t driver_if_version() const { return if_version_; }

  // 6.8: the driver table (planned for the back end; `runtime_bytes` the power-play table size where the back end sizes a table at run time)
  // and the metrics copy. The table is kept until the destructor. Allocation failure is OutOfMemory-like: InvalidArgument.
  [[nodiscard]] amd_fw::SmuStatus setup_driver_table(uint64_t runtime_bytes);
  const amd_fw::GpuBuffer& driver_table() const { return driver_table_; }
  // The teardown of setup_driver_table(): the table given back (start() is refused again until a new one is set up).
  void release_driver_table();

  // 7.3 steps 2 to 12 with this chip's hooks; needs read_versions() and setup_driver_table() first (else InvalidArgument). `report` gets the
  // step that failed. Resume: the shortcut of 7.3 where the MP1 version has it and DPM kept running.
  [[nodiscard]] amd_fw::SmuStatus start(const SmuStartInputs& inputs, amd_fw::SwsmuStartReport* report);
  [[nodiscard]] amd_fw::SmuStatus resume(const SmuStartInputs& inputs, bool dpm_running, amd_fw::SwsmuStartReport* report);
  bool started() const { return started_; }
  const DpmClockTable& dpm_table(amd_fw::swsmu::Clock clock) const;

  // 15.4: one reading of the metrics table (millidegrees C, RPM, PWM 0-255). The table is fetched at most once per millisecond unless
  // `force`. InvalidArgument before setup_driver_table() and read_versions().
  [[nodiscard]] amd_fw::SmuStatus read_sensor(amd_fw::MetricsSensor sensor, uint32_t* value, bool force = false);
  // The edge temperature for IGpuProbe, or -1 when it cannot be read.
  int32_t temperature_millicelsius();
  // 17 (INFO SENSOR): the whole metrics table through the same 1 ms cache, `bytes` its size and `layout` the layout read_versions() chose.
  // InvalidArgument before start() or when `out` is smaller than the table; NotSupported when the firmware unit knows no layout.
  [[nodiscard]] amd_fw::SmuStatus copy_metrics(ByteView out, uint32_t* bytes, amd_fw::MetricsLayout* layout, bool force = false);

  // 9.7: the ECC information table (ECCINFO, EccInfoTable_t of the back end's interface header) moved into the driver table with
  // TransferTableSmu2Dram, and each entry's MCA status and address copies stored in `out` in table order (instance 0 channel 0, instance
  // 0 channel 1, ...). `channels` gets the number of entries stored (at most out.size()). NotSupported when the back end lists no such
  // table or the firmware refuses the transfer (the register path of AmdNavi2xUmc is then used); InvalidArgument before start().
  [[nodiscard]] amd_fw::SmuStatus read_ecc_info(ArrayView<UmcSmuChannel> out, uint32_t* channels);

  // --- 15.4 / 15.6 GFXOFF. The vote of the power-gating code (IGfxoffControl) and CPU-access holds: GFXOFF is allowed when the vote
  // allows it and no hold is active; AllowGfxOff / DisallowGfxOff are sent only when that changes. The first vote after start() sends.
  [[nodiscard]] bool set_gfxoff_allowed(bool allow) override;
  [[nodiscard]] bool hold_gfxoff();      // DisallowGfxOff before the first hold
  [[nodiscard]] bool release_gfxoff();   // AllowGfxOff after the last hold if the vote allows it
  bool gfxoff_allowed() const;           // the state the SMU was last told
  uint32_t gfxoff_holds() const;

  // --- 13, FirmwarePspSmu 13: power of the video engines through the SMU (before a VCN or JPEG start, after its stop).
  // Discrete chips: PowerUpVcn / PowerDownVcn with 0x10000 x instance and PowerUpJpeg / PowerDownJpeg with 0, sent only while MM_DPM_PG
  // is enabled (the feature is the messages' prerequisite; without it the PMFW keeps the engines powered and Ok is returned with nothing
  // sent). APUs: the same messages with argument 0, always. NotSupported when the back end has no such message; InvalidArgument before
  // start() or for an instance above 1. `sent` (may be null) says whether a message went out.
  [[nodiscard]] amd_fw::SmuStatus set_vcn_power(uint32_t instance, bool on, bool* sent = nullptr);
  [[nodiscard]] amd_fw::SmuStatus set_jpeg_power(bool on, bool* sent = nullptr);

  // --- 15.1 / FirmwarePspSmu 15.9, 15.10.
  [[nodiscard]] amd_fw::SmuStatus mode1_reset();
  [[nodiscard]] amd_fw::SmuStatus mode2_reset();
  [[nodiscard]] amd_fw::SmuStatus prepare_mp1(amd_fw::Mp1Notice notice);
  // The plan of 15.10 for this chip and `reason`, and its SMU part.
  amd_fw::SuspendPlan suspend_plan(amd_fw::SuspendReason reason, bool uploading_custom_pptable, bool baco_in_use) const;
  [[nodiscard]] amd_fw::SmuStatus suspend(amd_fw::SuspendReason reason, bool uploading_custom_pptable, bool baco_in_use);

 private:
  class Hooks final : public amd_fw::ISwsmuStartHooks {
   public:
    explicit Hooks(AmdNavi2xSmu& smu) : smu_(smu) {}
    [[nodiscard]] amd_fw::SmuStatus apu_power_up(amd_fw::AmdFwSmuControl& control) override;
    [[nodiscard]] amd_fw::SmuStatus build_dpm_tables(amd_fw::AmdFwSmuControl& control, uint64_t enabled_features) override;
    [[nodiscard]] bool thermal_range(int32_t* minimum_c, int32_t* shutdown_c) override;
    const SmuStartInputs* inputs = nullptr;

   private:
    AmdNavi2xSmu& smu_;
  };

  static constexpr uint32_t kEccTableMaxBytes = 1024;   // the largest EccInfoTable_t the companions list

  [[nodiscard]] amd_fw::SmuStatus run_start(const SmuStartInputs& inputs, bool resume, bool dpm_running, amd_fw::SwsmuStartReport* report);
  [[nodiscard]] bool apply_gfxoff_locked();
  [[nodiscard]] amd_fw::SmuStatus send_video_power(amd_fw::swsmu::Message message, uint32_t argument, bool* sent);
  bool has_message(amd_fw::swsmu::Message message) const;

  amd_fw::IAmdFwDevice& device_;
  SmuSetup setup_;
  amd_fw::SwsmuMailbox mailbox_;
  amd_fw::AmdFwSmuControl control_;
  amd_fw::AmdFwSmuPower power_;
  Optional<amd_fw::AmdFwThermal> thermal_;
  Hooks hooks_;
  amd_fw::AmdFwMetricsReader metrics_;
  amd_fw::SmuMetricsCache metrics_cache_;
  ByteBuffer metrics_copy_;
  amd_fw::GpuBuffer driver_table_;
  uint32_t if_version_ = 0;
  bool versions_read_ = false;
  bool started_ = false;
  DpmClockTable dpm_[kDpmClockCount];
  kernel::Mutex metrics_lock_;
  mutable kernel::Mutex gfxoff_lock_;
  bool gfxoff_vote_ = false;       // the power-gating code allows GFXOFF
  uint32_t gfxoff_holds_ = 0;
  bool gfxoff_told_ = false;       // what the SMU was last told (false = disallowed, the state after start)
  bool gfxoff_known_ = false;      // whether anything was sent since start
};

}  // namespace hardware::amd_navi2x
