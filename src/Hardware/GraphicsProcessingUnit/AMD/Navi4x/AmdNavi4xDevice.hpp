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

// One Navi 4x GPU (docs/Hardware/AMD/Navi4x.md section 18; sections 1, 2, 4, 7.1, 7.2, 15.5). start() does:
//
//   1. the PCI function must answer (configuration space not all ones); memory decoding is switched on if the firmware left it off;
//   2. BAR 5 (registers), BAR 2 (doorbells) and BAR 0 (the video memory aperture) are sized and mapped (BAR 0 by its Resizable BAR
//      control when the function has one, otherwise by the standard sizing probe with memory decoding off around it);
//   3. a register BAR that reads all ones is refused;
//   4. the IP discovery table is located and read (amd_core::load_discovery: frame-buffer aperture first, then MM_INDEX);
//   5. the graphics core must be GC 12.0.0 or 12.0.1 (anything else is not this unit's);
//   6. every block's segment bases come from the table (a missing required block is named in status());
//   7. the facts of section 1 are read: silicon and external revision, product name, video memory size, the IP versions of the other
//      blocks, the firmware names' inputs, and the reset decision inputs of 7.1;
//   8. the bring-up of 18 steps 3-13 (AmdNavi4xEngines: common set-up, GMC, IH, PSP, GFX with MES and the kernel rings, SDMA, clock
//      gating), with the IH on an MSI (x86-64) or polled. A missing firmware file fails start() with its name (the pool offers the
//      device again once the file system is mounted, DriverArchitecture.md section 12).
//
// Without a firmware source at all (an image with no file system) the instance stays an identification probe and says so in status().
// With one, section 18 step 2 comes before the bring-up: the video BIOS is read (AmdNavi4xVbios: the VRAM copy, the expansion ROM, the
// SMUIO ROM port; a card without one fails start() with kNoVbios), and when 7.1 says the chip needs a reset first (the security OS is
// alive) the mode-1 reset of 15.4 runs (AmdNavi4xMode1: SMU debug message 2, PCI configuration saved and restored, PSP bootloader, memory
// size), followed by ASIC_Init v2.1 from the video BIOS; a failure there fails start() with kReset and names the step. resume() does the
// same when the engines' S3 check finds the security OS still running: the reset, then a fresh bring-up (video memory is lost). A failed start() leaves the device as it found it: every engine stopped, every buffer given back, memory decoding and bus
// mastering switched off again when start() switched them on.
//
// temperature_millicelsius() reads the edge temperature from the SMU metrics table (15.7) while the engines run with the SMU, else -1.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscoveryLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSriov.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi4x {

// Section 4 BARs.
inline constexpr uint8_t kFrameBufferBar = 0, kDoorbellBar = 2, kRegisterBar = 5;
// The register window mapped: at least 512 KiB (the HDP remap page of section 4 is its last 4 KiB page), at most 2 MiB; registers beyond
// it go through the RSMU pair (AmdNavi4xMmio).
inline constexpr uint64_t kRegisterWindowMinBytes = 0x80000, kRegisterWindowMaxBytes = 0x200000;
// The kernel doorbell page: every index of the section 4 table (up to 0x190, 8 bytes each) lies in the first 4 KiB of BAR 2.
inline constexpr uint64_t kKernelDoorbellBytes = 0x1000;
// The part of the video memory aperture mapped for the kernel (the GART table and the CPU's buffers live there). A larger BAR is used
// up to this size; the rest is reached by the GPU only.
inline constexpr uint64_t kApertureMapMaxBytes = 256ull << 20;

// The size of a memory BAR by the standard probe (all ones written with memory decoding off, the mask read back, everything restored).
// 0 for an I/O BAR, an unimplemented one, or a function that answers all ones. A 64-bit BAR is sized over both dwords.
[[nodiscard]] uint64_t pci_bar_bytes(const IPciBus& bus, PciAddress address, uint8_t bar);

// Why start() failed (status() gives the text).
enum class StartError : uint8_t {
  kNone,
  kServices,          // allocator, time or PCI bus missing
  kNotAmd,
  kGone,              // the configuration space reads all ones
  kDecode,            // memory decoding could not be switched on
  kNoRegisterBar,
  kRegisterBarSize,   // BAR 5 smaller than 512 KiB
  kMapRegisters,
  kNoDoorbellBar,
  kMapDoorbells,
  kNoFrameBufferBar,
  kMapAperture,
  kOutOfMemory,
  kAllOnes,           // the register BAR reads all ones
  kDiscovery,         // no usable IP discovery table
  kNoGc,              // the table lists no graphics core
  kNotNavi4x,         // a graphics core other than 12.0.0 / 12.0.1
  kMissingBlock,      // a required block has no bases (status names it)
  kVramNotReady,      // RCC_CONFIG_MEMSIZE reads 0 or all ones
  kNoFirmware,        // no firmware source, or a file missing (status names it)
  kBringup,           // a bring-up step failed (status names it; bringup_report() has the detail)
  kNoVbios,           // section 18 step 2: no source gave a usable video BIOS (status names why)
  kReset,             // 7.1 / 15.4: the mode-1 reset or the ASIC_Init after it failed (status names the step)
};

// What start() read (section 1 and 7.1).
struct DeviceFacts {
  Chip chip = Chip::kNavi48;
  IpVersion gc, sdma, mp0, mp1, vcn, dcn, nbio, osssys, hdp, mmhub, smuio, lsdma;
  uint32_t sdma_engines = 0, vcn_instances = 0;
  uint8_t pci_revision = 0;
  uint8_t silicon_revision = 0;      // STRAP_ATI_REV_ID_DEV0_F0
  uint8_t external_revision = 0;     // + 0x40 / + 0x50
  const char* product = "AMD Unknown";
  uint64_t vram_bytes = 0;
  uint64_t aperture_bytes = 0;       // the whole of BAR 0
  uint64_t aperture_mapped = 0;      // the part mapped (min(BAR 0, kApertureMapMaxBytes))
  uint64_t aperture_physical = 0;    // BAR 0's CPU physical address (the video sessions' work memory, H6b)
  uint64_t doorbell_bus = 0;         // BAR 2's bus address (for the self-ring aperture, section 4)
  uint64_t doorbell_bar_bytes = 0;
  uint64_t register_window = 0;      // bytes of BAR 5 mapped
  bool sos_alive = false;            // 7.1: MPASP_SMN_C2PMSG_81 non-zero
  bool reset_needed = false;         // 7.1: a discrete card whose security OS is alive (never on a virtual function: the host resets)
  uint32_t virtualization = 0;       // 15.9: the amd_core::sriov_cap word from RCC_IOV_FUNC_IDENTIFIER
  uint32_t resets = 0;               // mode-1 resets done by this instance (7.1 at start, 15.5 at resume)
  uint32_t vram_lost = 0;            // section 17 VRAM_LOST_COUNTER: resumes of running engines (15.5 takes video memory as lost)
  uint32_t gpu_resets = 0;           // section 17 GPU_RESET_COUNTER of the engines before the current ones (full resets, ring recoveries)
  amd_core::GcInfo gc_info;          // the discovery GC table
  FirmwareTarget firmware;           // inputs of the firmware names (8.1)
};

class AmdNavi4xDevice final : public driver::IDriverInstance, public IGpuProbe, private IIhBusMaster {
 public:
  // `video`: how the upper video interface is made (the registration's create_amd_navi4x_video_codec); nullptr: no video_codec().
  explicit AmdNavi4xDevice(const driver::DriverBindContext& context, VideoClientFactory video = nullptr);
  AmdNavi4xDevice(const AmdNavi4xDevice&) = delete;
  AmdNavi4xDevice& operator=(const AmdNavi4xDevice&) = delete;

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;   // 15.5 through the engines (an identification-only probe keeps no device state)
  [[nodiscard]] bool resume() override;
  // Runtime power management (15.4 BACO): the engines down as for suspend(), then the chip off with the bus kept (BAMACO when the table
  // allows it); `audio` arms the transition for the D3 entry instead (the HD-audio function is in use). False with the device unchanged
  // when BACO is not usable (runtime_pm_available()). The shared driver layer has no runtime-PM hook yet (status file R6): these are the
  // calls a power-management caller makes, and the tests do.
  bool runtime_pm_available() const;
  [[nodiscard]] bool runtime_suspend(bool audio);
  [[nodiscard]] bool runtime_resume();
  // 15.4 full reset: the engines report that only the chip reset helps (a hung kernel ring neither the queue nor the pipe reset
  // recovered, or the ATHUB fatal-error event of 15.8).
  bool reset_requested() const;
  // 15.4: the engines torn down (every job they hold ends with ENODEV), the mode-1 reset with ASIC_Init (7.1), then the bring-up from
  // 7.2 again; video memory is lost (VRAM_LOST_COUNTER) and GPU_RESET_COUNTER moves. False when the device has no running engines (or is
  // suspended) with nothing done, or when the reset or the bring-up failed (the device is then released, error() and status() say why).
  // Called by the owner of the device's scheduler work when reset_requested() is true: the schedulers' time-out call cannot run it,
  // since it destroys them.
  [[nodiscard]] bool reset_gpu();
  IGpuProbe* probe() override { return started_ ? this : nullptr; }
  // H6b (contract 4.5): the video sessions, on the VCN 5.0 engine where its self-tests pass and on the CPU otherwise. Made with the first
  // bring-up that has a factory and kept for the life of the instance (it lives on across suspend, resume and resets).
  IVideoCodecDevice* video_codec() override { return video_client_ ? video_client_->codec_device() : nullptr; }
  IAmdNavi4xVideoClient* video_client() { return video_client_ ? video_client_.get() : nullptr; }
#if defined(AMD_NAVI4X_GRAPHICS_DEVICE)
  // H7c-4 (contract 4.3): the GFX12 3D device on the kernel graphics ring (AmdNavi4xGdRingQueue over the GART). Made when the engines
  // come up (start, resume, runtime resume, the bring-up after a reset) and destroyed with every object made on it before they stop,
  // suspend or reset: the pointer is valid until the next stop(), suspend(), runtime_suspend() or reset_gpu(), and null while the
  // engines are down or when the device could not be made (graphics_status() says why). Not on AArch64 (the interface carries floats).
  graphics::IGraphicsDevice* graphics_device() override;
  GdDeviceStatus graphics_status() const { return graphics_status_; }
  AmdNavi4xGdRingQueue* graphics_queue() { return gd_queue_ ? gd_queue_.get() : nullptr; }
#endif

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  int32_t temperature_millicelsius() override;   // -1 without a running SMU (header comment)

  StartError error() const { return error_; }
  bool started() const { return started_; }
  // 15.9: this function is an SR-IOV virtual function. Such a function is identified only: its engines belong to the host until the VF
  // bring-up of 15.9 (mailbox exclusive access, RLCG register path, the VF PSP ring) asks for them, which the unit does not do yet.
  bool virtual_function() const { return amd_core::sriov_is_vf(facts_.virtualization); }
  const DeviceFacts& facts() const { return facts_; }
  const amd_core::DiscoveryTable* discovery() const { return table_ ? table_.get() : nullptr; }
  AmdNavi4xMmio* mmio() { return mmio_ ? mmio_.get() : nullptr; }
  amd_core::AmdCoreMmio* core_mmio() { return core_ ? core_.get() : nullptr; }
  driver::IRegisterSpace* doorbells() { return doorbells_; }
  driver::IRegisterSpace* aperture() { return aperture_; }
  // The engines (null for an identification-only probe or before start()); valid during start() from step 8 on, so a test model can
  // follow them.
  AmdNavi4xEngines* engines() { return engines_ ? engines_.get() : nullptr; }
  const EngineReport& bringup_report() const { return report_; }
  // Section 18 step 2: the video BIOS read before the bring-up (null for an identification-only probe).
  const AmdNavi4xVbios* vbios() const { return vbios_ ? vbios_.get() : nullptr; }
  // The video BIOS facts the last bring-up used (boot clocks, ECC, memory kind).
  const VbiosBoardFacts& board() const { return board_; }
  // FirmwarePspSmu 8.11 / 8.12 as the last PSP bring-up decided them: the runtime database (SCPM, boot configuration), the training
  // data area, and whether the PSP load trained the memory.
  const MemoryTrainingPlan& memory_training() const { return training_; }
  // The configuration the next start() brings the engines up with (load path, ring sizes, clock gating).
  void set_engine_config(const EngineConfig& config) { engine_config_ = config; }
  bool interrupt_line() const { return line_attached_; }
  // Section 17: the DEV_INFO state that identification alone determines (the topology and clocks come with the GFX and SMU bring-up).
  void device_state(amd_core::AmdInfoDeviceState& out) const;
  // The same with the harvesting of 7.6 read by the graphics bring-up: the compute-unit bitmap and count and the enabled render
  // backends (fill_cu_info).
  void device_state(amd_core::AmdInfoDeviceState& out, const Topology& topology) const;
  // Section 17: the render node's INFO answers (AmdNavi4xInfo). Lives as long as the device; safe to call from any thread at any time.
  amd_core::IAmdInfoDevice& info() { return info_; }

 private:
  friend class AmdNavi4xInfo;

  [[nodiscard]] bool fail(StartError error, const char* detail = nullptr);
  void release();
  [[nodiscard]] bool map_bars();
  [[nodiscard]] bool identify();
  [[nodiscard]] bool read_facts();
  [[nodiscard]] bool read_vbios();
  [[nodiscard]] bool reset_chip();
  [[nodiscard]] bool bring_up();
  void attach_interrupt();
  void detach_interrupt();
  // H7c-4: the 3D device made on the running engines (a failure leaves the GPU running without one), and destroyed before the queue.
  void open_graphics();
  void close_graphics();
  [[nodiscard]] bool enable_bus_mastering() override;

  driver::DriverBindContext context_;
  AmdNavi4xPcieConfig pcie_config_;   // 15.3 steps 5 and 9 on this function
  FixedString<64> name_;
  FixedString<64> status_;
  StartError error_ = StartError::kNone;
  bool started_ = false;
  bool decode_switched_on_ = false;
  bool master_switched_on_ = false;
  bool line_attached_ = false;
  uint32_t line_ = 0;
  driver::MmioRegisterSpace register_storage_, doorbell_storage_, aperture_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  driver::IRegisterSpace* doorbells_ = nullptr;
  driver::IRegisterSpace* aperture_ = nullptr;
  UniquePointer<amd_core::AmdCoreMmio> core_;
  UniquePointer<amd_core::DiscoveryTable> table_;
  UniquePointer<ByteBuffer> binary_;
  UniquePointer<AmdNavi4xMmio> mmio_;
  DeviceFacts facts_;
  EngineConfig engine_config_;
  EngineReport report_;
  VideoClientFactory video_factory_ = nullptr;
  UniquePointer<IAmdNavi4xVideoClient> video_client_;   // before engines_: the engines' video calls it until they are gone
  UniquePointer<AmdNavi4xEngines> engines_;
  UniquePointer<AmdNavi4xVbios> vbios_;
#if defined(AMD_NAVI4X_GRAPHICS_DEVICE)
  UniquePointer<AmdNavi4xGdRingQueue> gd_queue_;          // uses engines_' GART and graphics ring: gone before they are
  UniquePointer<AmdNavi4xGraphicsDevice> graphics_;       // uses gd_queue_: gone before it is
  GdDeviceStatus graphics_status_ = GdDeviceStatus::kNoTarget;
#endif
  VbiosBoardFacts board_;
  MemoryTrainingPlan training_;
  // Held by start, stop, suspend, resume, the probe's sensor read and every INFO query (AmdNavi4xInfo).
  mutable kernel::Mutex lifecycle_;
  AmdNavi4xInfo info_{*this};
#if defined(__x86_64__)
  UniquePointer<PciMsi> msi_;   // PciMsi.cpp is in the x86-64 image only (the message form is x86's)
#endif
};

// Section 17 / 7.6: DEV_INFO's compute-unit bitmap ([4][4]: shader engine i, array j at [i % 4][j + (i / 4) * 2], each WGP two bits), the
// active compute-unit count and the enabled render-backend mask from the topology. Engines or arrays beyond the table are left out (a
// Navi 4x has 4 engines of 2 arrays). The always-on masks stay 0: Navi4x.md names no always-on compute units (see the status file).
void fill_cu_info(const Topology& topology, uint32_t shader_engines, uint32_t arrays_per_engine, amd_core::AmdInfoDeviceState& out);

// The factories of the two descriptions (AmdNavi4xRegistration.cpp): the named device ids, and any AMD display function the AmdgpuCore
// PCI table does not know (the class-wide pattern, index 3 of the patterns).
UniquePointer<driver::IDriverInstance> create_amd_navi4x(const driver::DriverBindContext& context);
UniquePointer<driver::IDriverInstance> create_amd_navi4x_by_class(const driver::DriverBindContext& context);
void register_amd_navi4x(driver::DriverRegistry& registry);

}  // namespace hardware::amd_navi4x
