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

// One GC 11 GPU (N1): the driver instance the registry builds for a PCI function (AmdNavi3xRegistration.cpp). start() does step 1 of
// Navi3x.md section 18 and the bus resources of section 4 (A7):
//
//   1. the function must answer; memory decoding and bus mastering are switched on (and off again by stop() or a failed start() when
//      start() switched them on);
//   2. BAR 5 (registers, at least 512 KiB), BAR 2 (doorbells) and BAR 0 are sized by the standard probe and the register and doorbell
//      windows mapped (driver_register_space);
//   3. the IP discovery table is located and read (amd_core::load_discovery: the frame-buffer aperture is not mapped yet, so MM_INDEX);
//   4. the GC version must be one of this document (chip_info), otherwise start() fails and the host offers the function to the next unit;
//   5. the facts of section 1 / 4 are read: the NBIO model, STRAP0 (silicon and external revision), the product name, the DCN model, the
//      VRAM size (RCC_CONFIG_MEMSIZE);
//   6. on a discrete chip BAR 0 is grown to cover VRAM (Resizable BAR, `rebar` option); on an APU the carve-out address is read from the
//      MMHUB (GCMC_VM_FB_OFFSET << 24); the CPU's VRAM window is mapped up to kApertureMapMaxBytes.
//
//   7. the video BIOS (AmdNavi3xVbios: the VRAM copy, the expansion ROM BAR, the SMUIO ROM port), its BIOS scratch base and board table;
//      no image is not a failure (facts().vbios says why); then the reset host (AmdNavi3xResetHost) and the POST (AmdNavi3xPost) over it;
//   8. on a discrete chip, 7.2 step 6: whether the PSP bootloader has already run (MP0_SMN_C2PMSG_81), i.e. the chip needs a reset before
//      the driver's init (facts().reset_needed); and on every chip 9.2 step 4: the frame buffer the boot firmware still scans out of,
//      read from the display engine's registers through DisplayCore (AmdNavi3xScanout, facts().scanout), and the reservation from VRAM
//      offset 0 that keeps it;
//   9. with InstanceOptions::bring_up, the POST of a GPU the boot firmware did not post (AmdgpuCore.md 7.5 rule 5), then the device
//      bring-up of AmdNavi3xBringUp (COMMON, GMC, IH, PSP, SMU, GC, SDMA, MES) over the CPU's byte view of the VRAM window (vram_cpu()),
//      with the reset host and the POST for the 7.2 step 6 reset, keeping the larger of the measured scan-out reservation and
//      InstanceOptions::reserved_vram_bytes out of the kernel's use. A GPU with a display engine whose scan-out cannot be measured (an
//      unknown DCN, a missing register, a size larger than VRAM) is not brought up unless reserved_vram_bytes says what to keep. A missing
//      firmware file fails start() cleanly (contract 12);
//  10. with the bring-up running, the render node's INFO answers (info(): AmdNavi3xInfoDevice over AmdNavi3xInfoHost, Navi3x.md 17.1):
//      attached at the end of start() and resume(), detached before stop(), suspend() and a failed start. Without the bring-up info()
//      answers as a device without running engines (runtime_resume: ENODEV).
//  11. with the bring-up running, the kernel ring schedulers (kernel_rings(): every kernel gfx, compute and SDMA ring the GC and SDMA
//      blocks built, each with its fence timeline) and the interrupt side (interrupts(): the router of 14.4 with those timelines bound,
//      sealed), attached at the end of start() and resume() and detached before stop() and suspend(). On x86-64 the IH's message goes to
//      the boot core as an MSI (the 0xFEE00000 | id << 12 form) and a work thread processes the IH; elsewhere the message address depends
//      on the interrupt controller, which the shared layer does not describe, so the owner polls (service_interrupts(); the fence waits
//      poll their slots as well).
//  12. with the bring-up running, the recovery of 15.4 (recovery(): AmdNavi3xRecovery over AmdNavi3xRecoveryEngines and the bring-up's
//      block sequencer, the chip reset by the method choose_reset_method picks for the MP1), attached and detached with the kernel
//      rings. service_interrupts() runs it: a fatal error asks for the full reset, a hung or faulted kernel ring for the ladder. On a
//      chip with the MSI line the owner still calls service_interrupts() for the job time-out (no watchdog thread of its own, status N1b-2).
//  13. with the bring-up running and user queues in InstanceOptions::queue_mode (`amdgpu_user_queue` 1 or 2 of 16.5), the device side of the
//      user queues of 17.2 (user_queues(): AmdNavi3xUserqDevice over the kernel memory and the MES block's MES), built once and kept
//      until stop() (the processes' queue managers use it), its MES set at every attach and cleared at every detach, held off during a
//      recovery; the user-queue end-of-pipe and SDMA fence interrupts go to it, and service_interrupts() runs its watchdog: a hung user
//      queue, or one the MES could not remove, takes the full reset of 15.4. The render-node file that builds a manager per process is
//      not here (status file R14), so INFO still reports no user-queue slots.
//
//  14. with the bring-up running and kernel queues in InstanceOptions::queue_mode (not `amdgpu_user_queue` = 2, where the kernel rings
//      take no user submission and INFO offers none of them), command submission through the kernel queues (17.3, M3: cs(), AmdNavi3xCs): a scheduler over every
//      kernel ring with the GC 11 frame of 10.5 / 10.7, the GFXHUB VMIDs, the job store, the rings by IP type and priority that AmdCore's
//      CS ioctls run on; attached with the kernel rings (rebuilt at resume) and handed to the recovery, so that a hung CS job is blamed
//      and the innocent ones are emitted again. service_interrupts() runs its schedulers. The render-node file that builds an
//      AmdCoreCsFile per process over it is not here (status file R14).
//
// The bring-up runs by default (BringUpMode::kWhenPossible) wherever it is safe: the firmware's frame buffer is measured and kept (step
// 8), and a GPU whose scan-out cannot be measured, or a host without a CPU view of VRAM or a firmware source, is left as the firmware
// set it up with probe() only and the reason in status(). No display (H1) and no user-space interface (R14, R16) sit on top of it yet. The temperature needs the SMU metrics table: temperature_millicelsius() answers -1 ("unknown").
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscoveryLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xBars.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfoDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfoHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xKernelRings.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRecovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xResetHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xScanout.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xUserqDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi3x {

// The register window mapped: the whole BAR 5 up to 2 MiB (registers beyond it go through the PCIE pair, AmdCoreMmio).
inline constexpr uint64_t kRegisterWindowMaxBytes = 0x200000;
// The kernel's share of the VRAM window (the rest is reached by the GPU only).
inline constexpr uint64_t kApertureMapMaxBytes = 256ull << 20;

enum class StartError : uint8_t {
  kNone,
  kServices,       // allocator, time or PCI bus missing
  kNotPci,
  kGone,           // the configuration space reads all-ones
  kEnable,         // memory decoding or bus mastering could not be switched on
  kBars,           // a BAR is missing, of the wrong kind or too small
  kMapRegisters,
  kMapDoorbells,
  kOutOfMemory,
  kAllOnes,        // the register BAR reads all-ones
  kDiscovery,      // no usable IP discovery table
  kNotNavi3x,      // the GC is not one of this document's versions
  kNoNbio,         // the discovery table lacks the NBIO block, or its model is not one of 1.1
  kVram,           // no VRAM size, or no CPU window onto it
  kMapAperture,
  kBringUp,        // the device bring-up failed (bring_up() says where), or it cannot run (no CPU view of VRAM, no firmware source)
};
const char* start_error_name(StartError error);

struct DeviceFacts {
  const ChipInfo* chip = nullptr;
  amd_core::IpVersion gc, nbio, mmhub, mp0, mp1, dcn;
  NbioModel nbio_model = NbioModel::kUnknown;
  DcnModel dcn_model = DcnModel::kUnknown;
  uint8_t pci_revision = 0;
  bool strap_read = false;            // STRAP0 had an index for this NBIO model
  uint8_t silicon_revision = 0;
  uint8_t external_revision = 0;
  const char* product = "AMD Radeon (GC 11)";
  uint64_t vram_bytes = 0;
  GpuBars bars;
  bool aperture_resized = false;
  amd_core::PciStatus resize_status = amd_core::PciStatus::kOk;
  VramWindow window;
  uint64_t aperture_mapped = 0;
  bool reset_checked = false;         // 7.2 step 6 was answered (discrete chips)
  bool reset_needed = false;          // the PSP bootloader has run: a reset before init
  // The video BIOS (AmdNavi3xVbios): where it came from, or why there is none. Not having one does not fail start(): the SMU then uses
  // the PMFW's own board table and the reset writes no engine-hung flag.
  VbiosError vbios = VbiosError::kNoImage;
  amd_atom::AtomSource vbios_source = amd_atom::AtomSource::Atrm;
  uint32_t vbios_bytes = 0;
  uint32_t bios_scratch_base = 0;
  bool vbios_needs_post = false;      // BIOS_SCRATCH_7 says the GPU was not posted (AtomBios.md 7.4)
  ScanoutReservation scanout;         // 9.2 step 4 (step 8)
  uint64_t reserved_vram = 0;         // what the bring-up kept from VRAM offset 0 (step 9)
  const char* bring_up_skipped = nullptr;   // kWhenPossible left the GPU probe-only: why (null: it ran, or the mode is kOff)
  PostStatus post = PostStatus::kNotRun;   // the POST of start() with the bring-up (AmdgpuCore.md 7.5 rule 5)
};

// Whether start() brings the device up (step 9).
enum class BringUpMode : uint8_t {
  kOff,            // probe only
  kWhenPossible,   // bring up when it can run safely: a CPU byte view of VRAM, a firmware source, and a measured firmware scan-out (or
                   // reserved_vram_bytes); otherwise probe only, status() says why. A bring-up that starts and fails fails start().
  kRequired,       // bring up, or fail start() with the reason
};

// Whether the bring-up may copy bytes through the VRAM window's mapping. `driver_register_space` maps it as uncached device memory (no
// write-combined mapping exists yet, integration request R9): x86-64 takes byte and unaligned accesses there, while Arm Device memory
// faults on unaligned accesses and RISC-V / LoongArch I/O regions need not take them either.
#if defined(__x86_64__)
inline constexpr bool kVramViewByteAccessSafe = true;
#else
inline constexpr bool kVramViewByteAccessSafe = false;
#endif

struct InstanceOptions {
  bool rebar = true;          // grow BAR 0 to cover VRAM (AmdgpuCore 4.1)
  bool passthrough = false;   // an APU passed through to a guest: VRAM through BAR 0
  BringUpMode bring_up = BringUpMode::kWhenPossible;   // run AmdNavi3xBringUp in start() (step 9)
  // VRAM from offset 0 the boot firmware still uses, kept out of the kernel's use in addition to the measured scan-out (step 8); also
  // what lets a GPU whose scan-out cannot be measured be brought up.
  uint64_t reserved_vram_bytes = 0;
  bool vbios = true;          // fetch the video BIOS in start() (AmdNavi3xVbios)
  Optional<amd_core::ResetMethod> reset_method;   // the reset-method option (15.4): mode 1, mode 2 or BACO where usable; else the default
  // The `amdgpu_user_queue` setting of 16.5 (queue_mode_from_setting): kernel queues only (0, the default), kernel and user queues (1:
  // step 13), or user queues only (2: one kernel gfx ring and no kernel compute ring, every VMID but 0 given to the MES, no command
  // submission through the kernel rings, step 14 skipped, step 13 built). Takes effect with bring_up.
  QueueMode queue_mode = QueueMode::kKernelOnly;
  // The VRAM window's mapping takes the bring-up's byte copies (kVramViewByteAccessSafe). Where it is false the bring-up is not safe:
  // kWhenPossible stays probe-only and kRequired fails. Set it only where the mapping is known to be write-combined or normal memory.
  bool vram_view_byte_access = kVramViewByteAccessSafe;
};

class AmdNavi3xInstance final : public driver::IDriverInstance, public IGpuProbe, private IIhBusMaster, private ICsHost {
 public:
  explicit AmdNavi3xInstance(const driver::DriverBindContext& context, const InstanceOptions& options = InstanceOptions());
  AmdNavi3xInstance(const AmdNavi3xInstance&) = delete;
  AmdNavi3xInstance& operator=(const AmdNavi3xInstance&) = delete;

  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }
  [[nodiscard]] bool start() override;
  void stop() override;
  // The probe keeps no state in the device: suspend saves the configuration space, resume restores it (15.3) and checks that the
  // function still answers with the same GC.
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  int32_t temperature_millicelsius() override { return -1; }

  StartError error() const { return error_; }
  bool started() const { return started_; }
  const DeviceFacts& facts() const { return facts_; }
  const amd_core::DiscoveryTable* discovery() const { return table_ ? table_.get() : nullptr; }
  driver::IRegisterSpace* registers() { return registers_; }
  driver::IRegisterSpace* doorbells() { return doorbells_; }
  driver::IRegisterSpace* aperture() { return aperture_; }
  // The CPU's bytes of the VRAM window (empty when the window was lent by the host as a register space, which has no byte view).
  ByteView vram_cpu() const { return vram_cpu_; }
  AmdNavi3xBringUp* bring_up() { return bring_up_.get(); }
  const AmdNavi3xVbios* vbios() const { return vbios_ && vbios_->present() ? vbios_.get() : nullptr; }
  // The IResetHost handed to the bring-up (7.2 step 6) and to later resets; null before start() or on an APU.
  AmdNavi3xResetHost* reset_host() { return reset_host_.get(); }
  // The POST over the video BIOS (AmdgpuCore.md 7.5), handed to the bring-up for its reset; null before start().
  AmdNavi3xPost* post() { return post_.get(); }
  // The INFO answers of the render node (attached while the bring-up runs).
  AmdNavi3xInfoDevice& info() { return info_; }
  // Resumes after which the GART table's reset magic was gone (VRAM lost, 15.4).
  uint32_t vram_lost_count() const { return vram_lost_; }
  // The kernel ring schedulers and the interrupt side (step 11); null without the bring-up.
  AmdNavi3xKernelRings* kernel_rings() { return kernel_rings_.get(); }
  AmdNavi3xInterrupts* interrupts() { return interrupts_.get(); }
  // The IH line is delivered as an MSI (x86-64); false: the owner polls service_interrupts().
  bool interrupt_line_attached() const { return interrupts_ && interrupts_->attached(); }
  // Processes the IH rings and every kernel timeline (the owner's poll without a line, or after a lost interrupt); the entries handled.
  uint32_t service_interrupts();
  // The recovery of step 12 (null without the bring-up); the recovery service_interrupts() ran last (absent: none was needed).
  AmdNavi3xRecovery* recovery() { return recovery_.get(); }
  const Optional<RecoveryReport>& last_recovery() const { return last_recovery_; }
  // The device side of the user queues (step 13); null without the option or the bring-up.
  AmdNavi3xUserqDevice* user_queues() { return userq_.get(); }
  // A fatal error or a hung kernel ring walks the 15.4 ladder; absent when nothing needed it (or no recovery is attached).
  Optional<RecoveryReport> recover_if_needed();
  // Command submission through the kernel queues (step 14); null without the bring-up.
  AmdNavi3xCs* cs() { return cs_.get(); }

 private:
  [[nodiscard]] bool fail(StartError error, const char* detail = nullptr);
  void release();
  [[nodiscard]] bool enable_function();
  [[nodiscard]] bool map_windows();
  [[nodiscard]] bool identify();
  [[nodiscard]] bool read_facts();
  [[nodiscard]] bool map_vram();
  void check_reset();
  void measure_scanout();
  [[nodiscard]] bool fetch_vbios();
  [[nodiscard]] bool make_reset_host();
  [[nodiscard]] bool start_bring_up();
  // Why the bring-up cannot run safely here (null: it can); sets facts_.reserved_vram when it can.
  [[nodiscard]] const char* bring_up_blocker();
  [[nodiscard]] bool attach_info();
  void detach_info();
  [[nodiscard]] bool attach_engines();
  void detach_engines();
  [[nodiscard]] bool attach_recovery();
  [[nodiscard]] bool attach_user_queues();
  [[nodiscard]] bool attach_cs();
  // ICsHost (step 14).
  bool accel_working() override;
  bool ras_fatal() override { return interrupts_ && interrupts_->fatal(); }
  uint32_t gpu_reset_counter() override { return recovery_ ? recovery_->recoveries() : 0; }
  uint32_t vram_lost_counter() override { return __atomic_load_n(&vram_lost_, __ATOMIC_ACQUIRE); }
  // No runtime power management: the device stays up while the bring-up runs.
  [[nodiscard]] int runtime_resume() override { return accel_working() ? 0 : -19; }
  void runtime_put() override {}
  [[nodiscard]] Optional<RecoveryReport> run_recovery();
  void attach_line();
  [[nodiscard]] bool enable_bus_mastering() override;   // IIhBusMaster (14.3)

  driver::DriverBindContext context_;
  InstanceOptions options_;
  FixedString<64> name_;
  FixedString<160> status_;
  StartError error_ = StartError::kNone;
  bool started_ = false;
  bool decode_switched_on_ = false, master_switched_on_ = false;
  driver::MmioRegisterSpace register_storage_, doorbell_storage_, aperture_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  driver::IRegisterSpace* doorbells_ = nullptr;
  driver::IRegisterSpace* aperture_ = nullptr;
  UniquePointer<amd_core::AmdCorePciFunction> function_;
  UniquePointer<amd_core::AmdCoreMmio> core_;
  UniquePointer<amd_core::DiscoveryTable> table_;
  UniquePointer<ByteBuffer> binary_;
  DeviceFacts facts_;
  ByteView vram_cpu_;
  UniquePointer<AmdNavi3xVbios> vbios_;
  UniquePointer<AmdNavi3xResetHost> reset_host_;
  UniquePointer<AmdNavi3xPost> post_;
  UniquePointer<AmdNavi3xBringUp> bring_up_;
  UniquePointer<AmdNavi3xInfoHost> info_host_;
  AmdNavi3xInfoDevice info_;
  uint32_t vram_lost_ = 0;
  UniquePointer<AmdNavi3xKernelRings> kernel_rings_;
  UniquePointer<AmdNavi3xInterrupts> interrupts_;
  RecoveryDeviceConfig recovery_config_;
  UniquePointer<AmdNavi3xRecoveryEngines> recovery_engines_;
  UniquePointer<AmdNavi3xRecovery> recovery_;
  Optional<RecoveryReport> last_recovery_;
  UniquePointer<AmdNavi3xUserqDevice> userq_;
  UniquePointer<AmdNavi3xCs> cs_;
#if defined(__x86_64__)
  UniquePointer<PciMsi> msi_;   // (the message form is x86's; elsewhere the IH is polled)
#endif
};

UniquePointer<driver::IDriverInstance> create_amd_navi3x(const driver::DriverBindContext& context);
void register_amd_navi3x(driver::DriverRegistry& registry);

}  // namespace hardware::amd_navi3x
