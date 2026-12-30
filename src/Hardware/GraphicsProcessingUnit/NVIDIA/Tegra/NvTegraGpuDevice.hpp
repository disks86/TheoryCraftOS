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

// The Tegra K1/X1/X2 integrated GPU as one device (`nvidia,gk20a`, `nvidia,gm20b`, `nvidia,gp10b`; docs/Hardware/Nvidia/Tegra.md 4.4, 7.7, 7.8,
// 8.5, 9.4, 11.4, 14.3, 15.5; checklist item G7 of the status file). It combines the parts written for G1-G6 in the order 7.7 step 6 and 7.8 give:
//
//   1. power       NvTegraGpu::power_up (7.7 steps 1-5 and the PMC_BOOT_0 check), clocks_init (15.2-15.4), scaling_init (15.5);
//   2. units       NvTegraGpuUnits::init: mc, privring, ltc (7.8);
//   3. memory      NvTegraGpuMemory (9.4) and its fb_init; one kernel address space in it whose every object is mapped at its own GPU address
//                  (identity: the GPU addresses of 9.4 fit the space, which covers [0, 2 << iommu_bit)); a TLB invalidate after each change;
//   4. firmware    the gr netlist files (8.5) and, for GM20B and GP10B with secure boot, the ACR's files: read once, at the first start();
//   5. ACR         GM20B, GP10B: NvTegraAcrBoot::boot on the PMU, its memory lent from 3. (INvTegraAcrMemory) through an ACR instance block bound
//                  to the kernel space (8.5);
//   6. GR          NvTegraGr::discover, init (11.4), start (FECS/GPCCS per boot mode), then the golden context on a temporary channel: an instance
//                  block, the context buffer and the three global buffers in instance memory, mapped in the kernel space; the image is kept
//                  (golden()) and the temporary objects freed;
//   7. interrupts  the "stall" line (14.3): the fast routine reads PMC_INTR(0), disarms the MC (GK20A, GM20B: PMC_INTR_EN_0 = 0; GP10B:
//                  PMC_INTR_EN_CLEAR_0 = ~0) and signals the deferred work, which services PRIVRING and LTC (NvTegraGpuUnits::service) and the PMU's
//                  bit (the RTOS message queue) and arms the MC again. Without a line poll() does the same;
//   8. scaling     every kGpuScalingIntervalMs one NvTegraGpu::scaling_step (15.5) from the device's thread, or from poll() without one.
//
// Upward it offers the ShaderIsa unit's NvIsaPreVoltaBackend for the chip's generation (SM 3.2, 5.3, 6.2 from the PMC_BOOT_0 chipset). It offers
// no graphics::IGraphicsDevice: that interface's header takes float parameters, which the AArch64 kernel (-mgeneral-regs-only, the only image
// this unit is built into) cannot compile (status file, open gap "G7 3D device" and its integration request). For the same reason it opens no
// channels: the GR interrupt (bit 12) and FIFO stay masked, since nothing submits work after the golden context.
//
// suspend() quiesces (thread, line) and powers the GPU down, freeing what lived in instance memory (system memory survives the sleep, but the
// GPU's state does not: everything is set up again); resume() runs steps 1-3 and 5-8 again with the firmware read at start().
//
// Thread safety: start/stop/suspend/resume/poll and the deferred work are serialised by one mutex. The fast interrupt routine touches only
// registers and atomics. shader_backend() is valid from a successful start() until stop() (it is software only and also works while suspended).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPreVoltaBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraAcr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuUnits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGrNetlist.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

// PMC interrupt registers the fast routine writes (NVE0Kepler.md 14.1, MaxwellPascal.md 5.1; the same ones NvTegraGpuUnits programs).
inline constexpr uint32_t kGpuPmcIntr0 = 0x000100;          // PMC_INTR(0): the stall tree
inline constexpr uint32_t kGpuPmcIntrEn0 = 0x000140;        // GK20A, GM20B: PMC_INTR_EN(0), 0 = hold off, 1 = deliver
inline constexpr uint32_t kGpuPmcIntrEnClear0 = 0x000180;   // GP10B: PMC_INTR_EN_CLEAR(0)
inline constexpr uint32_t kGpuAcrBuffers = 4;               // INvTegraAcrMemory blocks held at one time (the ACR uses two)

// The bring-up step a failure stopped at (status() names it).
enum class NvTegraGpuStep : uint8_t { None, Config, Power, Clocks, Scaling, Units, Memory, Firmware, SecureBoot, Gr, Golden, Interrupts };
const char* nv_tegra_gpu_step_name(NvTegraGpuStep step);

class NvTegraGpuDevice {
 public:
  struct Config {
    const driver::PlatformDevice* device = nullptr;
    driver::IRegisterSpace* bar0 = nullptr;           // MEM resource 0 (4.4)
    driver::IResourceControl* resources = nullptr;    // required
    driver::ITimeSource* time = nullptr;              // required
    driver::IInterruptLines* interrupts = nullptr;    // null: poll()
    driver::IFirmwareSource* firmware = nullptr;      // required: the gr netlist (and on GM20B/GP10B the ACR files)
    INvTegraSocFuses* fuses = nullptr;                // R14
    INvTegraPmc* pmc = nullptr;                       // R15
    INvTegraGpuIommu* iommu = nullptr;                // R5 (null: instance memory below the DMA mask, physical GPU addresses)
    INvTegraCpuMapper* cpu = nullptr;                 // R16 (used only with an IOMMU)
    uint32_t stream_id = kGpuStreamIdNone;            // the first cell of the node's `iommus` (GP10B's L2 stream ID)
    bool secure_boot = true;                          // GM20B: false boots FECS and GPCCS by PIO with the WPR opened (11.4); GK20A never, GP10B always
    bool scaling_thread = true;                       // false: scaling only from poll() (a test that drives the clock itself)
  };

  explicit NvTegraGpuDevice(allocators::IAllocator& allocator);
  ~NvTegraGpuDevice() { stop(); }
  NvTegraGpuDevice(const NvTegraGpuDevice&) = delete;
  NvTegraGpuDevice& operator=(const NvTegraGpuDevice&) = delete;

  // Steps 1-8. 0, or the errno of the step that failed (failed_step(), status()); every step done is undone first. -EINVAL: a configuration
  // this device cannot drive (another compatible, a missing service, GP10B without secure boot); -EBUSY: already started.
  [[nodiscard]] int start(const Config& config);
  void stop();
  // 0, or -EIO / -EBUSY (not started). The device is left powered down either way.
  [[nodiscard]] int suspend();
  // Steps 1-3 and 5-8 again. An error leaves the device powered down and suspended (resume may be tried again).
  [[nodiscard]] int resume();
  // Services a pending interrupt (no line, or no thread: the deferred work is pumped) and runs a scaling step once a period has passed.
  void poll();

  bool started() const { return started_; }
  bool running() const { return running_; }   // started and not suspended
  bool interrupt_driven() const { return line_attached_; }
  bool threaded() const { return work_.threaded(); }
  NvTegraGpuStep failed_step() const { return failed_step_; }
  const char* status() const { return status_.c_str(); }
  const NvTegraGpuChipInfo* chip() const { return chip_; }

  gpu::IShaderBackend* shader_backend() { return started_ && backend_.has_value() ? &backend_.value() : nullptr; }
  ConstByteView golden() const { return golden_.view(); }

  NvTegraGpu& gpu() { return gpu_; }
  NvTegraGpuUnits& units() { return units_; }
  NvTegraGpuMemory& memory() { return memory_; }
  NvTegraGr& gr() { return gr_; }
  NvTegraAcrBoot* acr() { return acr_.has_value() ? &acr_.value() : nullptr; }
  uint32_t interrupts_serviced() const { return __atomic_load_n(&interrupts_serviced_, __ATOMIC_RELAXED); }
  uint32_t interrupts_unhandled() const { return __atomic_load_n(&interrupts_unhandled_, __ATOMIC_RELAXED); }   // bits nothing here owns
  uint32_t scaling_steps() const { return __atomic_load_n(&scaling_steps_, __ATOMIC_RELAXED); }
  uint32_t scaling_failures() const { return __atomic_load_n(&scaling_failures_, __ATOMIC_RELAXED); }

 private:
  // The ACR's memory (8.5): instance-memory objects, held acquired (the CPU view stays) and mapped in the kernel space at their GPU address.
  class AcrMemory final : public INvTegraAcrMemory {
   public:
    explicit AcrMemory(NvTegraGpuDevice& device) : device_(device) {}
    int allocate(uint64_t bytes, uint64_t align, NvTegraAcrBuffer* out) override;
    void free(const NvTegraAcrBuffer& buffer) override;
    uint64_t instance_address() const override;

   private:
    NvTegraGpuDevice& device_;
  };
  friend class AcrMemory;

  struct Mapped {
    NvTegraGpuObject* object = nullptr;
    bool mapped = false;     // in the kernel space
    bool acquired = false;   // the CPU view is held (the ACR's buffers)
  };

  [[nodiscard]] int describe(const Config& config);
  [[nodiscard]] int load_firmware();
  [[nodiscard]] int hardware_up();
  void hardware_down();
  [[nodiscard]] int memory_up();
  [[nodiscard]] int golden_context();
  [[nodiscard]] int quiesce_up();   // step 7 and 8
  void quiesce_down();
  [[nodiscard]] int fail(NvTegraGpuStep step, const char* detail, int error);
  void write_running_status(const char* prefix);

  // Instance memory in the kernel space.
  [[nodiscard]] int allocate_mapped(uint64_t bytes, uint32_t align, Mapped* out);
  void free_mapped(Mapped& mapped);
  [[nodiscard]] int invalidate_space();

  // Interrupts.
  static bool on_interrupt(void* context);
  static void on_work(void* context);
  static void scaling_main(void* context);
  void service_locked();
  void scaling_locked();
  uint32_t allowed_sources() const;

  allocators::IAllocator& allocator_;
  Config config_;
  const NvTegraGpuChipInfo* chip_ = nullptr;
  bool started_ = false, running_ = false;
  NvTegraGpuStep failed_step_ = NvTegraGpuStep::None;
  kernel::Mutex lock_;

  NvTegraGpu gpu_;
  NvTegraGpuUnits units_;
  bool units_ready_ = false;
  NvTegraGpuMemory memory_;
  nv_memfifo::NvMemFifoAddressSpace space_;
  Optional<nv_falcon::NvFalcon> fecs_, gpccs_, pmu_;
  uint32_t pmu_interrupt_bit_ = 0;
  Optional<NvTegraAcrBoot> acr_;
  AcrMemory acr_memory_{*this};
  Mapped acr_instance_;
  Mapped acr_buffers_[kGpuAcrBuffers];
  NvTegraGr gr_;
  NvTegraGrNetlist netlist_;
  ByteBuffer golden_;
  Optional<nv_isa::Generation> generation_;
  Optional<nv_isa::NvIsaPreVoltaBackend> backend_;

  // Interrupts and the scaling period.
  driver::DeferredWork work_;
  uint32_t line_ = 0;
  bool line_level_ = true, line_high_ = true, line_attached_ = false;
  uint32_t disarm_offset_ = 0, disarm_value_ = 0;   // the fast routine's MC hold-off write
  bool armed_ = false;                               // read by the fast routine
  kernel::Thread* scaling_thread_ = nullptr;
  bool scaling_stop_ = false;
  uint64_t last_scaling_us_ = 0;
  uint32_t interrupts_serviced_ = 0, interrupts_unhandled_ = 0, scaling_steps_ = 0, scaling_failures_ = 0;
  FixedString<192> status_;
};

}  // namespace hardware::nv_tegra
