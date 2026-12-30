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

// The engines on host1x as clients of the Tegra DRM device (docs/Hardware/Nvidia/Tegra.md 4.3, 7.4, 7.5, 8, 13, 15.1): gr2d, gr3d, VIC, NVDEC, NVJPG,
// NVENC, OFA and the second NVJPG of Tegra234. Each is one devicetree node; an engine object holds its power (counted: INvTegraEngine), its firmware
// (read and parsed once, kept in device memory for the engine's lifetime, 7.5), and describes itself to NvTegraDrmDevice::add_client.
//
//   NvTegraEngine engine;
//   if (!engine.initialize(config)) ...                         // the node is not an engine of this SoC
//   (void)drm.add_client(engine.client());                      // CHANNEL_OPEN of its class now powers it (get) and boots its firmware
//
// Power is runtime power: the first get() powers the engine up and boots it, the last put() powers it down (15.1). suspend() powers a used engine down
// and keeps the count; resume() brings it back and boots it again.
//
// Thread safety: get(), put(), suspend(), resume() and the accessors may be called from any thread; one mutex serializes the power changes (a boot
// sleeps in its polls). Lock order: callers may hold the DRM file's mutex, never the device's.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDrm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraFalconImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraIommu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

enum class NvTegraEngineKind : uint8_t { Gr2d, Gr3d, Vic, NvDec, NvJpg, NvEnc, Ofa, NvJpg1 };
const char* engine_kind_name(NvTegraEngineKind kind);   // "vic"

// The engine node a compatible string names (1.2, 13). `kind` may still change through "nvidia,host1x-class" (the second NVJPG of Tegra234).
struct NvTegraEngineMatch {
  const char* compatible;
  NvTegraEngineKind kind;
};
ArrayView<const NvTegraEngineMatch> engine_matches();
// The match of the node's most specific compatible string; null when it is not an engine node.
const NvTegraEngineMatch* engine_for_device(const driver::PlatformDevice& device);
// The engine a node with class property `host1x_class` (0: none) is: NVJPG with class 0x07 is NVJPG1. Empty when the class does not belong to the kind.
[[nodiscard]] Optional<NvTegraEngineKind> engine_kind_for_class(NvTegraEngineKind kind, uint32_t host1x_class);
// The host1x class an engine's channel is opened with (5.3).
uint32_t engine_class(NvTegraEngineKind kind);
// The firmware image of an engine on a SoC (8.1, 13); null when the engine boots without a file (gr2d, gr3d, the Tegra234 NVDEC) or the SoC has none.
const char* engine_firmware(NvTegraEngineKind kind, NvTegraSoc soc);

// Where the memory controller placed the carveouts (the Tegra234 NVDEC firmware lives in carveout 1, 8.4). Provided by the platform's memory controller.
class INvTegraCarveouts {
 public:
  // The bus address of carveout `index`; false when it is not known.
  [[nodiscard]] virtual bool carveout_base(uint32_t index, uint64_t* base) = 0;

 protected:
  constexpr INvTegraCarveouts() = default;
  ~INvTegraCarveouts() = default;
};

// The six offsets of `nvidia,{bl,os}-{manifest,code,data}-offset` into carveout 1 (8.4).
struct NvTegraBootRomOffsets {
  uint64_t bl_manifest = 0, bl_code = 0, bl_data = 0;
  uint64_t os_manifest = 0, os_code = 0, os_data = 0;
  bool all_zero() const { return (bl_manifest | bl_code | bl_data | os_manifest | os_code | os_data) == 0; }
};

class NvTegraEngine final : public INvTegraEngine {
 public:
  struct Config {
    const driver::PlatformDevice* device = nullptr;
    const NvTegraSocInfo* soc = nullptr;             // host1x's SoC
    NvTegraEngineKind kind = NvTegraEngineKind::Gr2d;
    driver::IRegisterSpace* registers = nullptr;     // the engine's aperture; required by every engine but gr2d and gr3d (the CPU never touches theirs)
    driver::IResourceControl* resources = nullptr;   // null: the power is the firmware's
    driver::ITimeSource* time = nullptr;
    allocators::IAllocator* allocator = nullptr;
    driver::IFirmwareSource* firmware = nullptr;     // null: an engine that needs an image cannot boot (get() is -ENOENT)
    INvTegraCarveouts* carveouts = nullptr;          // the Tegra234 NVDEC
    NvTegraBootRomOffsets boot_rom;                  // the Tegra234 NVDEC
    uint32_t stream_id = kStreamIdBypass;            // Tegra186+: the engine's stream ID (its `iommus`); the bypass ID when it has none
    // The shared domain of the host1x clients (9.1; null: no IOMMU). initialize() attaches the node's `iommus` master to it; the engine then sees GEM
    // objects at their shared IOVA and its firmware image is mapped into the carveout. Outlives the engine.
    NvTegraIovaSpace* shared = nullptr;
  };

  NvTegraEngine() = default;
  ~NvTegraEngine();
  NvTegraEngine(const NvTegraEngine&) = delete;
  NvTegraEngine& operator=(const NvTegraEngine&) = delete;

  // False (nothing touched) when the configuration lacks what the engine needs, or the SoC has no such engine.
  [[nodiscard]] bool initialize(const Config& config);
  // The description for NvTegraDrmDevice::add_client, with this object as its power.
  NvTegraEngineClient client();

  [[nodiscard]] int get() override;
  void put() override;
  bool memory_contexts() const override { return context_isolation(); }
  // System sleep: a powered engine is powered down (its users are kept). Never fails.
  void suspend();
  // Powers a used engine up again and boots it. False when that failed (the engine then stays off; the next get() tries again).
  [[nodiscard]] bool resume();

  NvTegraEngineKind kind() const { return config_.kind; }
  const Config& config() const { return config_; }
  uint32_t host1x_class() const { return engine_class(config_.kind); }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  uint32_t users() const { return __atomic_load_n(&users_, __ATOMIC_ACQUIRE); }
  uint32_t boots() const { return __atomic_load_n(&boots_, __ATOMIC_ACQUIRE); }
  // 7.5: VIC can give each context its own memory (stream ID) only with stream IDs and RISC-V or "new" Falcon firmware. Known once the image was read
  // (false before); false for every other engine. For the per-process memory contexts (status file H23).
  bool context_isolation() const;
  bool firmware_loaded() const { return __atomic_load_n(&loaded_, __ATOMIC_ACQUIRE); }
  const NvTegraFalconImage& image() const { return image_; }
  // Where the engine sees its image: in the carveout of the shared domain when it is attached there, else the bus address.
  uint64_t image_iova() const { return firmware_mapping_.mapped() ? firmware_mapping_.iova() : firmware_.bus(); }
  // Whether initialize() attached the engine to the shared domain.
  bool in_shared_domain() const { return attached_; }
  // "off", "running", or the step that failed ("vic: no firmware nvidia/tegra210/vic04_ucode.bin").
  const char* status() const { return status_.c_str(); }

 private:
  struct Undo {
    enum class Kind : uint8_t { ClockOff, PowerOff, ResetAssert } kind = Kind::ClockOff;
    FixedString<24> name;
  };
  static constexpr uint32_t kMaxUndo = 12;

  // (mutex_ held)
  [[nodiscard]] int power_up();
  void power_down();
  [[nodiscard]] bool unwind(bool report);
  [[nodiscard]] int remember(Undo::Kind kind, StringView name);
  [[nodiscard]] int clock_on(StringView name);
  [[nodiscard]] int domain_on(StringView name);
  [[nodiscard]] int release(StringView name);
  [[nodiscard]] int node_clocks_on();
  [[nodiscard]] int resource_error(const char* step, StringView name, driver::ResourceStatus status);
  [[nodiscard]] int load_firmware();
  [[nodiscard]] int boot();
  [[nodiscard]] int boot_rom();
  [[nodiscard]] int falcon_error(const char* step, NvTegraFalconStatus status);
  void program_stream_ids();
  void post_boot();
  void fail(const char* step, StringView detail = StringView());
  bool riscv() const;
  bool falcon_engine() const;

  Config config_;
  bool initialized_ = false;
  kernel::Mutex mutex_;
  uint32_t users_ = 0;
  bool powered_ = false;
  bool sleeping_ = false;    // between suspend() and resume()
  bool loaded_ = false;
  bool left_to_firmware_ = false;
  uint32_t boots_ = 0;
  driver::DmaBuffer firmware_;
  NvTegraIovaMapping firmware_mapping_;   // (after firmware_: unmapped before the memory goes)
  bool attached_ = false;
  NvTegraFalconImage image_;
  Undo undo_[kMaxUndo];
  uint32_t undo_count_ = 0;
  FixedString<128> status_;
};

}  // namespace hardware::nv_tegra
