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

// The PSP bring-up and load order of docs/Hardware/AMD/FirmwarePspSmu.md section 7.2 (hardware init and resume) and its suspend: memory
// training, the bootloader stages, the PSP interrupt, the KM ring, the firmware reservation query, LOAD_TOC and the TMR, the centralised PMFW,
// SETUP_TMR / SETUP_VMR, every other image by LOAD_IP_FW in microcode-ID order with its skips, AUTOLOAD_RLC, the ASD, the RLC register list,
// the XGMI TA of an SR-IOV VF in reset, and the RAS, HDCP, DTM, RAP and secure-display TAs.
//
// AmdFwPspLoader runs on the single init / resume / suspend path of one device and drives an AmdFwPsp that init() has prepared (its buffers are
// the ring memory of step 2). It owns the TMR and the TA shared buffers; the TMR survives suspend (it is allocated once) and both are given
// back in the destructor. What the PSP answers with a non-zero status is, as section 6.4 says, only a warning on bare metal (collected in the
// report); under SR-IOV a refused LOAD_IP_FW fails the load unless the PSP says it does not support it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

// One non-PSP image, already copied into the firmware buffer (8.6.1, FirmwareBufferLayout): where it is and how many bytes the PSP reads.
struct PspUcode {
  UcodeId id = UcodeId::Maximum;
  uint64_t gpu_address = 0;
  uint32_t size = 0;
};

// A set of microcode IDs.
struct UcodeMask {
  uint64_t bits[2] = {};
  constexpr void set(UcodeId id) { bits[static_cast<uint32_t>(id) >> 6] |= 1ull << (static_cast<uint32_t>(id) & 63); }
  constexpr bool has(UcodeId id) const {
    const uint32_t i = static_cast<uint32_t>(id);
    return i < kUcodeIdCount && (bits[i >> 6] >> (i & 63)) & 1;
  }
};

constexpr uint8_t ta_bit(TaImage ta) { return static_cast<uint8_t>(1u << static_cast<uint32_t>(ta)); }
// The TAs step 14 starts, in its order.
inline constexpr TaImage kStep14Tas[] = {TaImage::Ras, TaImage::Hdcp, TaImage::Dtm, TaImage::Rap, TaImage::SecureDisplay};

struct PspLoadOptions {
  bool apu = false;                 // the P2S version gate of 13.0.6 / 13.0.14 differs for APUs
  bool in_reset = false;            // a GPU reset (not a cold init)
  bool resume = false;              // resume from suspend
  bool runtime_pm_baco = false;     // runtime power management with BACO or BAMACO: the PMFW kept running
  bool ras_enabled = false;
  bool display_hardware = true;
  bool xgmi_hive = false;           // more than one physical node in the hive
  bool memory_training = false;     // step 1: a GDDR6 dGPU with a long-training request (8.11, 8.12)
  UcodeId sriov_autoload_id = UcodeId::RlcG;   // the chip's autoload ID under SR-IOV (step 10)
  UcodeMask skip;                   // images the chip loads otherwise, or the SR-IOV host loads
  uint8_t tas = 0xFF;               // ta_bit() of the TAs the caller wants started (RAS only with RAS, HDCP/DTM only with a display, ...)
};

struct PspLoadInputs {
  const PspContainer* sos = nullptr;   // the parsed `_sos` file; null when the chip has none (APUs: no bootloader stages)
  const TaContainer* ta = nullptr;     // the parsed `_ta` file; null when there is none
  ConstByteView asd;                   // the ASD image (TA container or `_asd.bin`); empty when there is none
  ArrayView<const PspUcode> ucodes;    // every image in the firmware buffer, any order, each ID at most once
};

// Where a load stopped.
enum class PspLoadStep : uint8_t {
  None, Training, Bootloader, Interrupt, Ring, Reservation, Toc, Tmr, CentralisedSmu, SetupTmr, IpFirmware, Autoload, Asd, RegList,
};
const char* psp_load_step_name(PspLoadStep step);

// A command the PSP answered with a non-zero status that did not stop the load.
struct PspWarning {
  PspCommand command = PspCommand::LoadIpFw;
  UcodeId ucode = UcodeId::Maximum;   // Maximum: not a LOAD_IP_FW of a microcode image
  uint32_t status = 0;
};
inline constexpr uint32_t kPspMaxWarnings = 16;

// The firmware reservation of step 6: the region the caller marks reserved in VRAM (sizes rounded up to 1 MiB).
struct PspFwReservation {
  bool valid = false;                 // queried, non-empty and placed where step 6 says (top of usable VRAM)
  uint64_t address = 0, size = 0;
  uint64_t ext_address = 0, ext_size = 0;
};

struct PspLoadReport {
  PspLoadStep failed_step = PspLoadStep::None;
  PspFwReservation reservation;
  uint64_t tmr_size = 0;              // the TMR size used (default, or LOAD_TOC's); 0 with a boot-time TMR and no allocation
  uint32_t sos_version = 0;           // C2PMSG_58, else the container's sOS version
  UcodeMask loaded;                   // the images LOAD_IP_FW accepted (or warned about) in this run
  uint64_t tmr_address[kUcodeIdCount] = {};   // where the PSP placed each image (the response's firmware address)
  bool smu_loaded = false;
  bool prepared_mp1_for_unload = false;
  bool prepare_mp1_failed = false;    // PrepareMp1ForUnload failed (logged, the image is still loaded)
  bool autoload_started = false;
  bool reservation_misplaced = false; // the PSP answered a reservation that is not at the top of usable VRAM: ignored (a warning)
  bool asd_loaded = false;
  bool reg_list_already_loaded = false;   // 13.0.2 answered TEE_ERROR_CANCEL to REG_LIST
  bool xgmi_loaded = false;
  uint8_t tas_loaded = 0;             // ta_bit() of the TAs running
  uint8_t tas_failed = 0;             // ta_bit() of the TAs that did not start (logged, the load goes on)
  PspWarning warnings[kPspMaxWarnings];
  uint32_t warning_count = 0;
  uint32_t warnings_dropped = 0;
};

// What the loader asks the rest of the driver for.
class IPspLoadHooks {
 public:
  // Step 1 (8.11): run the memory training. Asked only when PspLoadOptions::memory_training is set.
  [[nodiscard]] virtual PspStatus train_memory() = 0;
  // Step 10: send PrepareMp1ForUnload to the SMU (MP0 11.0.2 / 11.0.4 in a reset with RAS). False: the SMU refused or did not answer.
  [[nodiscard]] virtual bool prepare_mp1_for_unload() = 0;
  // A TA is loaded (session, its 16 KiB shared buffer): run its own initialisation (RAS init flags, XGMI INITIALIZE, RAP INITIALIZE,
  // the secure-display query; nothing for HDCP and DTM). False: the TA did not start; the loader unloads it.
  [[nodiscard]] virtual bool ta_started(TaImage ta, uint32_t session, const GpuBuffer& shared) = 0;

 protected:
  constexpr IPspLoadHooks() = default;
  ~IPspLoadHooks() = default;
};

// Section 4: the TMR is 4 MiB (8 MiB on Aldebaran, MP0 13.0.2) unless LOAD_TOC gives a size; 1 MiB aligned.
inline constexpr uint64_t kTmrDefaultBytes = 4ull << 20, kTmrAldebaranBytes = 8ull << 20, kTmrAlignment = 1ull << 20;
uint64_t default_tmr_bytes(IpVersion mp0);
// 7.2 step 9: SETUP_TMR / SETUP_VMR is skipped for an SR-IOV VF on MP0 >= 11.0.7, and on bare metal with a boot-time TMR and autoload.
bool tmr_setup_skipped(IpVersion mp0, const PspTraits& traits, bool sriov);
// The LOAD_IP_FW firmware type of a microcode ID (Enums section 29: the common map, 15.0.3 and 15.0.8 their own). kNoFwType: none.
uint16_t psp_fw_type(IpVersion mp0, UcodeId id);

class AmdFwPspLoader {
 public:
  AmdFwPspLoader(IAmdFwDevice& device, AmdFwPsp& psp, IPspLoadHooks& hooks) : device_(device), psp_(psp), hooks_(hooks) {}
  ~AmdFwPspLoader();
  AmdFwPspLoader(const AmdFwPspLoader&) = delete;
  AmdFwPspLoader& operator=(const AmdFwPspLoader&) = delete;

  // Hardware init or resume (7.2 steps 1 to 14). `mp0` and `sriov` must be those AmdFwPsp::init() was given. On failure the KM ring is
  // destroyed (and from step 10 on the TA shared buffers given back); `report->failed_step` says where it stopped.
  [[nodiscard]] PspStatus load(IpVersion mp0, bool sriov, const PspLoadInputs& inputs, const PspLoadOptions& options, PspLoadReport* report);
  // Suspend (7.2): unload the TAs and the ASD, DESTROY_TMR / DESTROY_VMR (unless step 9 was skipped), disable the PSP interrupt, stop the
  // ring. The TMR stays allocated for the resume.
  [[nodiscard]] PspStatus suspend();

  const GpuBuffer& tmr() const { return tmr_; }
  uint32_t ta_session(TaImage ta) const { return sessions_[static_cast<uint32_t>(ta)]; }
  bool ta_running(TaImage ta) const { return (running_tas_ & ta_bit(ta)) != 0; }

 private:
  [[nodiscard]] PspStatus run(const PspLoadInputs& inputs, const PspLoadOptions& options, PspLoadReport* report);
  [[nodiscard]] PspStatus tmr_init(const PspLoadInputs& inputs, PspLoadReport* report);
  [[nodiscard]] PspStatus load_smu(const PspUcode& smu, const PspLoadOptions& options, PspLoadReport* report);
  [[nodiscard]] PspStatus load_non_psp(const PspLoadInputs& inputs, const PspLoadOptions& options, PspLoadReport* report);
  [[nodiscard]] PspStatus load_ucode(const PspUcode& ucode, PspLoadReport* report);
  [[nodiscard]] PspStatus reservation(PspLoadReport* report);
  void start_ta(TaImage ta, ConstByteView image, PspLoadReport* report);
  void warn(PspLoadReport* report, PspCommand command, UcodeId ucode, uint32_t status);
  // A non-zero response status on a command other than an SR-IOV LOAD_IP_FW: a warning, or nothing if an SR-IOV VF is told "not supported".
  [[nodiscard]] PspStatus soft(PspStatus status, const PspResponse& response, PspCommand command, PspLoadReport* report);
  void release_ta_buffers();

  IAmdFwDevice& device_;
  AmdFwPsp& psp_;
  IPspLoadHooks& hooks_;
  IpVersion mp0_;
  bool sriov_ = false;
  bool in_reset_ = false;
  GpuBuffer tmr_;
  uint64_t tmr_bytes_ = 0;
  GpuBuffer ta_shared_[kTaImageCount];
  uint32_t sessions_[kTaImageCount] = {};
  uint8_t running_tas_ = 0;
  bool asd_running_ = false;
  uint32_t asd_session_ = 0;
};

}  // namespace hardware::amd_fw
