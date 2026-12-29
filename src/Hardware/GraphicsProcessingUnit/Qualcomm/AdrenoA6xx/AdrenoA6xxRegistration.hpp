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

// The AdrenoA6xx unit's registry entry, its factory and its device instance (docs/Hardware/DriverArchitecture.md 3.14; docs/Hardware/Qualcomm/
// AdrenoA6xx.md 7.1, 17 and 18).
//
// The GPU nodes carry a specific compatible ("qcom,adreno-630.2", "qcom,adreno-07000200") followed by "qcom,adreno"; the description lists the
// generic one, and the factory declines a node whose chip id is no A6xx of the catalog (the A2xx-A5xx, A7xx and A8xx units share the compatible).
//
// start() (7.1, 18 items 1-6):
//   1. describe_gpu: chip, machine, GMU node and kind, MMU-500, regions, interrupt, UBWC row (a node that fails here fails start with the reason);
//   2. the register windows through driver_register_space: the GPU block, the GMU (or wrapper) node's `gmu` window, `cx_mem` and the GMU node's
//      `rscc`, `gmu_pdc`, `gmu_pdc_seq` when present (4.1);
//      the register map binds them (the GMU window's offset is its distance from the GPU block);
//   3. the GPU's SMMU context bank 0 (9.1): the `iommus` provider's window, the bank located from SMMU_IDR1 (ARM SMMU architecture, status file),
//      the kernel table in TTBR1 with the walker's coherency from the SMMU node's `dma-coherent`;
//   4. the speed bin (7.1 step 2): the `speed_bin` nvmem cell located in the device-tree blob (AdrenoA6xxSpeedBin; the cell node has no
//      compatible, so the platform bus does not describe it), its QFPROM bytes read through driver_register_space, mapped by the catalog's table;
//   5. the SQE image (8.1) into a GPU read-only buffer; the UBWC program (7.5);
//   6. the power side: GMU-wrapper parts (A610, A612, A619 holi, A702/A704) AdrenoA6xxWrapperPower; GMU parts fail with "GMU power cycle not
//      available" (status file, H2), leaving nothing on;
//   7. the device core (AdrenoA6xxGpu::start: ring memory, power up, hw_init), then the interrupt line (polled when it cannot be attached).
// A failure at any step undoes the earlier ones; status() names the step.
//
// What it offers: probe() (identification; no VRAM of its own, no temperature sensor in the GPU block, 15.7), the MSM parameters of section 17
// through get_param(), open_file(): one AdrenoA6xxFile per open render-node file (the MSM ioctls of section 17), and shader_backend(): the
// Ir3 compiler of the chip (null for a chip the Ir3 unit does not know). graphics_device() is not offered yet (status file, I4b).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFile.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxParams.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxSpeedBin.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a6xx {

// ARM SMMU architecture (v2, the MMU-500 and the Qualcomm SMMU-v2 alike), not in the hardware document: SMMU_IDR1 in global register space 0 gives
// the page size (bit 31: 64 KiB, else 4 KiB) and NUMPAGENDXB (bits 30:28): the global spaces take NUMPAGE = 2^(NUMPAGENDXB + 1) pages, the
// translation context banks the next NUMPAGE pages, one page per bank; NUMCB (bits 7:0) counts the banks. Global register space 1 is page 1.
namespace smmu {
inline constexpr uint64_t kIdr1 = 0x004;
inline constexpr uint32_t kIdr1PageSize64K = 1u << 31;
inline constexpr uint32_t kIdr1NumPageShift = 28, kIdr1NumPageMask = 0x7;
inline constexpr uint32_t kIdr1NumCbMask = 0xff;
}  // namespace smmu

// Where context bank `bank` and global space 1 lie in an SMMU window of `window_bytes`, from SMMU_IDR1. False when the window is too small for
// them or the SMMU has no such bank.
struct SmmuLayout {
  uint64_t page_bytes = 0;
  uint64_t global1 = 0;          // offset of global register space 1
  uint64_t bank = 0;             // offset of the bank
  uint32_t banks = 0;            // NUMCB
};
[[nodiscard]] bool smmu_layout(uint32_t idr1, uint64_t window_bytes, uint32_t bank, SmmuLayout* out);

// The input-address size the kernel table is built for (9.1: 48 bits on the usual configurations). The SMMU's own limit (SMMU_IDR2 IAS) is not
// read: status file.
inline constexpr uint32_t kKernelIas = 48;

// IGpuProbe of the instance: the chip's identity, no VRAM of its own (GMEM is on-chip, 9.5), no temperature (15.7: no sensor in the GPU block).
class AdrenoA6xxProbe final : public IGpuProbe {
 public:
  explicit AdrenoA6xxProbe(const ChipEntry& chip);
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return "identified"; }
  bool start() override { return true; }
  bool resume() override { return true; }
  uint64_t vram_bytes() const override { return 0; }
  int32_t temperature_millicelsius() override { return -1; }

 private:
  FixedString<32> name_;
};

class AdrenoA6xxInstance final : public driver::IDriverInstance {
 public:
  // `probe_error`: what describe_gpu() said about the node (start() fails with it unless None).
  AdrenoA6xxInstance(const driver::DriverBindContext& context, const GpuDescription& description, ProbeError probe_error = ProbeError::None);
  AdrenoA6xxInstance(const AdrenoA6xxInstance&) = delete;
  AdrenoA6xxInstance& operator=(const AdrenoA6xxInstance&) = delete;
  ~AdrenoA6xxInstance() { stop(); }

  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return started_ ? &probe_ : nullptr; }
  gpu::IShaderBackend* shader_backend() override { return started_ ? backend_.get() : nullptr; }
#if defined(ADRENO_A6XX_GRAPHICS_DEVICE)
  // The 3D device (AdrenoA6xxGraphicsDevice on ring 0), made at start() for a chip with Mesa device-table and Ir3 rows; none on AArch64, whose
  // kernel cannot build the interface (status file, integration request).
  graphics::IGraphicsDevice* graphics_device() override { return started_ ? graphics_.get() : nullptr; }
#endif

  // MSM GET_PARAM (17). NoEnt / Inval as AdrenoA6xxParams says; Inval before start().
  [[nodiscard]] adreno_cs::uapi::Err get_param(const adreno_cs::uapi::ParamArgs& args, const adreno_cs::uapi::FileState& file, uint64_t* value);
  // The VA range a file gets once its context has a per-process page table (9.1).
  [[nodiscard]] bool per_process_range(adreno_cs::uapi::FileState* file) const { return set_per_process_range(*description_.chip.entry, kKernelIas, file); }

  // 9.1, 10.4: a per-process address space (the TTBR0 half, from 4 GiB) for one file. The file gets its VA range (VA_START/VA_SIZE answer from
  // now on) and vm_exists; the space is kernel-managed, or VM_BIND-managed when the file asked for that (17.5). The first open space puts the
  // context bank in split mode (TCR with EPD0 clear, TTBR0 = that table); afterwards the CP installs each submit's table (CP_SMMU_TABLE_UPDATE,
  // AdrenoA6xxSubmission::ttbr0). Submits that run in the space use ttbr0 = space->ttbr(0) (ASID 0, 9.3).
  // NotReady before start(); OutOfMemory; BadArgument for a file that already has a VM; TlbTimeout when the bank did not take the table.
  [[nodiscard]] adreno_cs::VmStatus open_process_space(adreno_cs::uapi::FileState& file, UniquePointer<adreno_cs::AdrenoCsAddressSpace>* out);
  // Gives a space back once no submit of its file is in flight (the caller waited for the file's fences). The last one closed takes the bank
  // back to the kernel table alone (EPD0 set), as Linux does when its last pagetable goes.
  void close_process_space(UniquePointer<adreno_cs::AdrenoCsAddressSpace>& space);
  uint32_t process_spaces() const;

  // A render-node file (17) over this device: `user` reads and writes the process's memory, `sync` resolves its sync files and syncobjs (may be
  // null: the fence flags then answer Inval). Each file gets its own context id. Empty before start() or when memory ran out. Every file must be
  // closed (destroyed) before stop().
  [[nodiscard]] UniquePointer<AdrenoA6xxFile> open_file(IAdrenoA6xxUserMemory& user, IAdrenoA6xxSync* sync, bool perfmon_capable, bool privileged);
  // SYSPROF 2 holds (suspend() refuses while any is held).
  uint32_t awake_holds() const { return __atomic_load_n(&awake_holds_, __ATOMIC_ACQUIRE); }

  // For the tests and the integrator's tools.
  AdrenoA6xxGpu* gpu() { return gpu_.get(); }
  const GpuDescription& description() const { return description_; }
  const AdrenoA6xxWrapperPower* wrapper_power() const { return power_.get(); }
  const AdrenoA6xxRgmuPower* rgmu_power() const { return rgmu_power_.get(); }
  const adreno_gmu::SpeedBin& speed_bin() const { return speed_bin_; }
  bool interrupt_attached() const { return irq_attached_; }
  // The device-tree blob the platform bus was built from, for what the bus does not describe (the `speed_bin` cell). By default the UEFI
  // configuration table's (driver::uefi_device_tree); a host test hands its own blob. Call before start().
  void use_device_tree(ConstByteView blob) {
    device_tree_ = blob;
    device_tree_given_ = true;
  }
  bool started() const { return started_; }

 private:
  [[nodiscard]] bool bring_up();
  [[nodiscard]] bool map_windows();
  [[nodiscard]] bool attach_smmu();
  [[nodiscard]] bool read_speed_bin_fuse();
  [[nodiscard]] bool make_power(const adreno_gmu::FrequencyTable& table, IAdrenoA6xxPower** out);
  [[nodiscard]] bool fail(const char* why, const char* detail = nullptr);
  void tear_down();
  // The process spaces flush the context TLB through this, so a space a file keeps across a stop() never reaches a bank that is gone.
  class ProcessTlb final : public adreno_cs::ITlbFlush {
   public:
    explicit ProcessTlb(AdrenoA6xxInstance& instance) : instance_(instance) {}
    [[nodiscard]] bool flush_tlb() override;

   private:
    AdrenoA6xxInstance& instance_;
  };
  // IAdrenoA6xxFileHost for the files: the device's GPU, parameters and process spaces. The timeouts' monotonic clock is the driver time source.
  class FileHost final : public IAdrenoA6xxFileHost {
   public:
    explicit FileHost(AdrenoA6xxInstance& instance) : instance_(instance) {}
    Properties properties() const override;
    [[nodiscard]] adreno_cs::uapi::Err get_param(const adreno_cs::uapi::ParamArgs& args, const adreno_cs::uapi::FileState& file, uint64_t* value) override {
      return instance_.get_param(args, file, value);
    }
    [[nodiscard]] adreno_cs::VmStatus open_process_space(adreno_cs::uapi::FileState& file, UniquePointer<adreno_cs::AdrenoCsAddressSpace>* out) override {
      return instance_.open_process_space(file, out);
    }
    void close_process_space(UniquePointer<adreno_cs::AdrenoCsAddressSpace>& space) override { instance_.close_process_space(space); }
    [[nodiscard]] GpuStatus submit(const AdrenoA6xxSubmission& job, uint64_t* fence) override;
    [[nodiscard]] driver::FenceStatus wait(uint64_t fence, uint64_t timeout_us) override;
    driver::FenceTimeline& timeline() override { return instance_.gpu_->timeline(); }
    uint64_t monotonic_ns() override;
    void hold_awake(bool hold) override;
    AdrenoA6xxPerfcntrs* perfcntrs() override { return instance_.gpu_ ? &instance_.gpu_->perfcntrs() : nullptr; }

   private:
    AdrenoA6xxInstance& instance_;
  };
  // Puts the bank in split mode with the first live process space, or back to the kernel table alone without one (vm_mutex_ held).
  [[nodiscard]] adreno_cs::BankStatus program_split_locked();

  driver::DriverServices services_;
  const driver::PlatformDevice& device_;
  GpuDescription description_;
  ProbeError probe_error_;
  // Register windows (the storage the mapped windows live in, kept while used).
  driver::MmioRegisterSpace gpu_storage_, gmu_storage_, cx_storage_, rscc_storage_, pdc_storage_, pdc_seq_storage_, smmu_storage_, fuse_storage_,
      cx_dbgc_storage_;
  driver::IRegisterSpace* gpu_space_ = nullptr;
  driver::IRegisterSpace* gmu_space_ = nullptr;
  adreno_gmu::AdrenoGmuRegisterMap map_;
  // SMMU: the bank windows and the bank, then the kernel table (unmaps flush through the bank), then the buffers mapped in it.
  UniquePointer<driver::RegisterWindow> bank_window_, global1_window_;
  UniquePointer<adreno_cs::AdrenoCsContextBank> bank_;
  UniquePointer<adreno_cs::AdrenoCsAddressSpace> space_;
  UniquePointer<AdrenoA6xxGpuMemory> memory_;
  // Per-process spaces (E3): the ones files hold (not owned), under vm_mutex_, which also covers the bank's TTBR0/TCR.
  mutable kernel::Mutex vm_mutex_;
  List<const adreno_cs::AdrenoCsAddressSpace*> process_spaces_;
  ProcessTlb process_tlb_{*this};
  FileHost file_host_{*this};
  uint32_t next_context_id_ = 16;   // file contexts (the kernel's own submits use small ids)
  uint32_t awake_holds_ = 0;
  bool coherent_walk_ = false;
  adreno_gmu::AdrenoGmuSqe sqe_;
  bool sqe_loaded_ = false;
  UniquePointer<AdrenoA6xxWrapperPower> power_;
  // The A612 on an RGMU node (15.2 "RGMU"): its image (kept for every boot), the RGMU power and the OOB vote of hw_init.
  ByteBuffer rgmu_firmware_;
  UniquePointer<AdrenoA6xxRgmuPower> rgmu_power_;
  adreno_gmu::AdrenoGmuOob oob_;
  UniquePointer<AdrenoA6xxGpu> gpu_;
  UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend> backend_;   // made at start(), freed at stop()
#if defined(ADRENO_A6XX_GRAPHICS_DEVICE)
  UniquePointer<AdrenoA6xxDeviceQueue> graphics_queue_;          // made at start(), freed at stop() before the GPU memory
  UniquePointer<AdrenoA6xxGraphicsDevice> graphics_;
#endif
  UbwcProgram ubwc_{};
  adreno_gmu::SpeedBin speed_bin_{};
  ConstByteView device_tree_{};
  bool device_tree_given_ = false;
  ParamDevice params_{};
  AdrenoA6xxProbe probe_;
  FixedString<32> name_;
  FixedString<160> status_;
  bool irq_attached_ = false;
  bool started_ = false;
};

// The factory: an empty pointer for a node that is no A6xx of the catalog (or when a required service is missing).
// The Ir3 compiler of a chip, as a running instance offers it through shader_backend(). Null when the Ir3 unit does not know the chip id
// (A605, A608, A613 have no rows there either) or memory ran out.
UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend> make_shader_backend(allocators::IAllocator& allocator, uint32_t chip_id);

UniquePointer<driver::IDriverInstance> create_adreno_a6xx(const driver::DriverBindContext& context);
void register_adreno_a6xx(driver::DriverRegistry& registry);

}  // namespace hardware::adreno_a6xx
