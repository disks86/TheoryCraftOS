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

// register_adreno_a7xx(): the A7xx GPU nodes (docs/Hardware/Qualcomm/AdrenoA7xx.md section 1.3: `qcom,adreno-<chipid>` plus `qcom,adreno`).
// The factory identifies the chip (1.2) and gives nodes of other generations to the next unit. The instance reads the board (section 4,
// from the bus and the device-tree blob of the UEFI configuration table), maps every window through driver_register_space(), reads the
// speed-bin fuse, and starts an AdrenoA7xxDevice. It offers the identification (probe()) and the ir3 shader compiler of the chip
// (shader_backend()) while it runs.
//
// What no service of DriverServices provides yet: the GPU and GMU stream context banks of the system SMMU (integration request R1), the AOSS
// mailbox (R2), the RPMh command database (R3), LLCC, the secure world and the power-domain framework (R4). The device is built with them
// null, so on a machine start() fails with the device's reason ("no GPU SMMU context bank ...") and leaves everything as it was.
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegistration.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FdtPlatformBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a7xx {

namespace {

constexpr StringView kCompatible[] = {"qcom,adreno"};

// The chip id of a GPU node as section 1.2 reads it (compatibles, else `qcom,chipid`).
Identity identify_device(const driver::IPlatformBus& bus, const driver::PlatformDevice& gpu) {
  ConstByteView chipid;
  const bool has_chipid = bus.property(gpu, "qcom,chipid", &chipid);
  return identify_node(gpu, has_chipid ? &chipid : nullptr);
}

class AdrenoA7xxInstance final : public driver::IDriverInstance {
 public:
  AdrenoA7xxInstance(const driver::DriverBindContext& context, const Identity& identity)
      : services_(context.services), gpu_(*context.platform_device), identity_(identity), probe_(*this) {}
  ~AdrenoA7xxInstance() { stop(); }

  const char* name() const override { return identity_.chip ? chip_name(identity_.chip->chip) : "Adreno A7xx"; }
  const char* status() const override { return status_; }

  bool start() override {
    if (device_) return true;
    const bool ok = bring_up();
    if (!ok) device_ = UniquePointer<AdrenoA7xxDevice>();
    return ok;
  }
  void stop() override {
#if defined(ADRENO_A7XX_GRAPHICS_DEVICE)
    // The 3D device's memory is the GPU's: it goes first.
    graphics_ = UniquePointer<AdrenoA7xxGraphicsDevice>();
    queue_ = UniquePointer<AdrenoA7xxDeviceQueue>();
#endif
    backend_ = UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend>();
    if (device_) device_->stop();
    device_ = UniquePointer<AdrenoA7xxDevice>();
    status_ = "stopped";
  }
  bool suspend() override { return !device_ || device_->suspend(); }
  bool resume() override {
    if (!device_) return true;
    if (device_->resume()) return true;
    status_ = device_->lost() ? device_error_name(DeviceError::Lost) : device_error_name(device_->report().error);
    return false;
  }

  IGpuProbe* probe() override { return device_ ? &probe_ : nullptr; }
  gpu::IShaderBackend* shader_backend() override { return device_ ? backend_.get() : nullptr; }
#if defined(ADRENO_A7XX_GRAPHICS_DEVICE)
  // The 3D device on ring 0 (H3). Not on AArch64, whose kernel is built without floating-point registers (see AdrenoA7xxGraphicsDevice.hpp).
  graphics::IGraphicsDevice* graphics_device() override { return device_ && graphics_ ? graphics_.get() : nullptr; }
#endif

  AdrenoA7xxDevice* device() { return device_.get(); }

 private:
  // Identification for the GPU pool: the chip, and that it runs.
  class Probe final : public IGpuProbe {
   public:
    explicit Probe(AdrenoA7xxInstance& owner) : owner_(owner) {}
    const char* name() const override { return owner_.name(); }
    const char* status() const override { return owner_.device_ ? "identified" : owner_.status(); }
    bool start() override { return owner_.device_ != nullptr; }
    bool resume() override { return owner_.device_ != nullptr && owner_.device_->powered(); }
    uint64_t vram_bytes() const override { return 0; }              // no memory of its own: the GPU uses system memory
    int32_t temperature_millicelsius() override { return -1; }      // section 15.10: the SoC's thermal sensors, not this block

   private:
    AdrenoA7xxInstance& owner_;
  };

  driver::IRegisterSpace* window(const driver::PlatformRange& range, driver::MmioRegisterSpace& storage) {
    if (range.bytes == 0) return nullptr;
    return driver::driver_register_space(services_, range.base, range.bytes, storage);
  }

  bool fail(const char* reason) {
    status_ = reason;
    return false;
  }

  bool bring_up() {
    if (identity_.status == IdentifyStatus::Refused && identity_.refused) [[unlikely]] return fail(identity_.refused->reason);
    if (identity_.status != IdentifyStatus::Supported) [[unlikely]] return fail(identify_status_name(identity_.status));
    const ChipConfig& chip = *identity_.chip;
    const ConstByteView tree = driver::uefi_device_tree(services_.system_table);
    if (tree.empty()) [[unlikely]] return fail("no device tree");
    BoardResources board;
    const BoardError board_error = read_board(chip, gpu_, *services_.platform, tree, &board);
    if (board_error != BoardError::None) [[unlikely]] return fail(board_error_name(board_error));
    if (board.gmu.base < board.gpu.base) [[unlikely]] return fail("GMU window below the GPU window");

    DeviceConfig config;
    config.chip = identity_.chip;
    config.gmu_chip = identity_.gmu;
    config.gpu = window(board.gpu, gpu_storage_);
    config.gmu = window(board.gmu, gmu_storage_);
    config.gmu_offset = board.gmu.base - board.gpu.base;
    if (!config.gpu || !config.gmu) [[unlikely]] return fail("GPU or GMU window not mappable");
    if (has_gmu(chip)) {
      config.rscc = window(board.rscc, rscc_storage_);
      config.pdc = window(board.gmu_pdc, pdc_storage_);
      config.cx_mem = window(board.cx_mem, cx_storage_);
      if (!config.rscc || !config.pdc || !config.cx_mem) [[unlikely]] return fail("GMU windows not mappable");
    }
    // Section 1.2: the speed bin filters the operating points.
    if (board.speed_bin.present) {
      driver::IRegisterSpace* qfprom = driver::driver_register_space(services_, board.speed_bin.physical, board.speed_bin.bytes, fuse_storage_);
      uint32_t fuse = 0;
      if (!qfprom || !read_fuse(*qfprom, board.speed_bin, &fuse)) [[unlikely]] return fail("speed-bin fuse not readable");
      config.speed_bin_fuse = fuse;
      config.supported_hw = speed_bin_of(chip, fuse).supported_hw;
    }
    config.board = board;
    config.allocator = services_.allocator;
    config.time = services_.time;
    config.resources = services_.resources;
    config.firmware = services_.firmware;
    config.interrupts = services_.interrupts;
    config.gpu_device = &gpu_;
    // R1-R4: no service lends the context banks, the cmd-db, the AOSS mailbox, the LLCC, the secure world or the domains (see the header).
    device_ = UniquePointer<AdrenoA7xxDevice>::make(*services_.allocator, config);
    if (!device_) [[unlikely]] return fail("out of memory");
    const DeviceError error = device_->start();
    if (error != DeviceError::None) [[unlikely]] return fail(device_error_name(error));
    backend_ = make_shader_backend(*services_.allocator, identity_.chip_id);
    if (!backend_) [[unlikely]] {
      device_->stop();
      return fail("no shader compiler for the chip");
    }
#if defined(ADRENO_A7XX_GRAPHICS_DEVICE)
    // The GPU runs without the 3D device when its memory or programs cannot be had; the status says so.
    queue_ = UniquePointer<AdrenoA7xxDeviceQueue>::make(*services_.allocator, *device_);
    if (queue_) graphics_ = UniquePointer<AdrenoA7xxGraphicsDevice>::make(*services_.allocator, *services_.allocator, chip, *queue_);
    if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_ = UniquePointer<AdrenoA7xxGraphicsDevice>();
    status_ = graphics_ ? "running, 3D device" : "running, no 3D device";
#else
    status_ = "running";
#endif
    return true;
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& gpu_;
  Identity identity_;
  Probe probe_;
  const char* status_ = "not started";
  driver::MmioRegisterSpace gpu_storage_, gmu_storage_, rscc_storage_, pdc_storage_, cx_storage_, fuse_storage_;
  UniquePointer<AdrenoA7xxDevice> device_;
  UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend> backend_;
#if defined(ADRENO_A7XX_GRAPHICS_DEVICE)
  UniquePointer<AdrenoA7xxDeviceQueue> queue_;
  UniquePointer<AdrenoA7xxGraphicsDevice> graphics_;
#endif
};

UniquePointer<driver::IDriverInstance> create_adreno_a7xx(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time || !services.platform) [[unlikely]]
    return UniquePointer<driver::IDriverInstance>();
  const Identity identity = identify_device(*services.platform, *context.platform_device);
  // Another generation, or no chip id: the next unit gets the node. A known A7xx-family chip this unit refuses gets an instance whose start()
  // fails with the reason, so that the boot log names it.
  if (identity.status != IdentifyStatus::Supported && identity.status != IdentifyStatus::Refused) return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<AdrenoA7xxInstance>(*services.allocator, context, identity);
}

}  // namespace

UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend> make_shader_backend(allocators::IAllocator& allocator, uint32_t chip_id) {
  const Optional<adreno_ir3::ChipInfo> isa = adreno_ir3::identify_chip(chip_id);
  if (!isa.has_value()) [[unlikely]] return UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend>();
  return UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend>::make(allocator, allocator, *isa);
}

void register_adreno_a7xx(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "adreno-a7xx";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible, sizeof(kCompatible) / sizeof(kCompatible[0]));
  description.create = &create_adreno_a7xx;
  (void)registry.add(description);
}

}  // namespace hardware::adreno_a7xx
