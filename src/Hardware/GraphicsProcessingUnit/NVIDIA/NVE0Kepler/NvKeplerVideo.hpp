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

// The Kepler video falcons MSVLD (0x084000), MSPDEC (0x085000) and MSPPP (0x086000): docs/Hardware/Nvidia/NVE0Kepler.md 7.9, 8.1, 8.4,
// 5.6, 10.3, 13.2 and 14.6.
//
//   - Bring-up (8.4 steps 1-7) through the Falcon unit's legacy engine loader: the boot-ROM wait of a secret falcon below version 4, all
//     interrupts masked, the firmware `nouveau/nvXX_fucYYY` as a self-bootstrapping image (copied into instance memory, 256-byte aligned,
//     and fetched by the falcon's DMA with 0x618 = 0x114, 0x11c = 0, 0x110 = address >> 8, 0x114 = 0, 0x118 = 0x6610) or else the
//     `...d` / `...c` pair through the PIO ports with the rest of DMEM zeroed, the start (0x10c = 1, 0x104 = 0, 0x100 = 2, 0x048 = 3) and
//     the init writes of 5.6 (+0x010 = +0x01c = 0xfff2).
//   - Interrupts (8.4, 14.6): status = +0x008 & +0x01c & ~(+0x01c >> 16), the current channel from +0x050 bits 29:0, bit 4 "ucode
//     halted", bit 6 engine-defined, every bit acknowledged through +0x004.
//   - Shutdown: +0x048 &= ~3, +0x014 = 0xffffffff.
//   - The per-channel context (10.3): a zeroed 256-byte object (a 4 KiB page of instance memory) mapped non-privileged in the channel's
//     VM, its pointer written at 0x270 / 0x250 / 0x260.
//
// The firmware is NVIDIA's, extracted from the proprietary driver (8.1, 13.2): without it the engine stays off and missing() names the
// file. The decode protocol the firmware speaks (NVE0Kepler.Video.md) belongs to the layer that builds decode jobs; this class only
// brings the falcon up. Not synchronized: the device's owner serializes the calls.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconLegacyEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVm.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_kepler {

enum class NvKeplerVideoEngine : uint8_t { Msvld, Mspdec, Msppp };
inline constexpr uint32_t kNvKeplerVideoEngines = 3;

// Table 13.2 and 10.3, per NvKeplerVideoEngine.
struct NvKeplerVideoFacts {
  uint32_t base;
  uint16_t object_class;
  uint16_t context_offset;   // the instance-block word of 10.3
  const char* name;
};
const NvKeplerVideoFacts& nvk_video_facts(NvKeplerVideoEngine engine);
inline constexpr uint32_t kNvKeplerVideoInitValue = 0x0000fff2;   // 5.6: +0x010 and +0x01c
inline constexpr uint32_t kNvKeplerVideoContextBytes = 256;       // 8.4
inline constexpr uint32_t kNvKeplerVideoIntrHalt = 0x10, kNvKeplerVideoIntrEngine = 0x40;

// One pass of the interrupt (8.4).
struct NvKeplerVideoIntr {
  uint32_t pending = 0;       // the routed bits, all acknowledged
  uint64_t instance = 0;      // the current channel's instance block (+0x050 bits 29:0 << 12)
  bool halted = false;        // bit 4: the firmware stopped
  bool engine = false;        // bit 6: engine-defined
  uint32_t other = 0;         // the other bits
};

// A video channel's engine context (10.3). Destroy it (or unbind()) before the channel: the pointer words are cleared first.
class NvKeplerVideoContext {
 public:
  NvKeplerVideoContext() = default;
  ~NvKeplerVideoContext() {
    if (bound()) (void)unbind();
  }
  NvKeplerVideoContext(const NvKeplerVideoContext&) = delete;
  NvKeplerVideoContext& operator=(const NvKeplerVideoContext&) = delete;

  // Allocates the object, maps it non-privileged (a privileged mapping faults with PRIV_VIOLATION, 10.3) and writes the pointer.
  // BadState when the channel is not live or the context is bound already; OutOfMemory for instance memory or VA; the channel's status
  // for the pointer write. On failure nothing stays allocated.
  [[nodiscard]] NvKeplerStatus bind(NvKeplerVideoEngine engine, NvKeplerInstmem& instmem, NvKeplerVm& vm, NvKeplerChannel& channel);
  // Writes 0 to both pointer words, unmaps and frees.
  [[nodiscard]] NvKeplerStatus unbind();
  bool bound() const { return channel_ != nullptr; }
  uint64_t va() const { return mapping_.va; }
  const NvKeplerObject& object() const { return object_; }

 private:
  void release();

  NvKeplerVideoEngine engine_ = NvKeplerVideoEngine::Msvld;
  NvKeplerInstmem* instmem_ = nullptr;
  NvKeplerVm* vm_ = nullptr;
  NvKeplerChannel* channel_ = nullptr;
  NvKeplerObject object_;
  NvKeplerMapping mapping_;
};

class NvKeplerVideo {
 public:
  NvKeplerVideo(allocators::IAllocator& allocator, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip,
                NvKeplerVideoEngine engine)
      : allocator_(allocator), bar0_(bar0), time_(time), chip_(chip), engine_(engine) {}
  ~NvKeplerVideo() { stop(); }
  NvKeplerVideo(const NvKeplerVideo&) = delete;
  NvKeplerVideo& operator=(const NvKeplerVideo&) = delete;

  // 8.4 steps 1-7. `reset_bit`: the engine's PMC_ENABLE bit from PTOP (0: the Falcon unit's fixed bit); it must be set (7.3 enables
  // every unit). NoFirmware when neither firmware form is there (missing() names the file); BadFirmware for an image that does not fit
  // the falcon; OutOfMemory for the bootstrap copy; UnknownChip / Unsupported for a chip without the engine; the falcon's Timeout and
  // DeviceLost. On failure the falcon is left masked with nothing allocated.
  [[nodiscard]] NvKeplerStatus start(driver::IFirmwareSource* firmware, NvKeplerInstmem& instmem, uint32_t reset_bit);
  // Shutdown, then the bootstrap copy given back. Nothing when not started.
  void stop();
  bool started() const { return engine_loader_.has_value() && engine_loader_->started(); }
  bool self_bootstrapped() const { return bootstrap_.valid(); }
  // The file that was not found by the last start() (empty after a successful one).
  const char* missing() const { return missing_.c_str(); }

  // 8.4 interrupts. DeviceLost for an all-ones status; BadState unless started.
  [[nodiscard]] NvKeplerStatus intr(NvKeplerVideoIntr* out);

  NvKeplerVideoEngine engine() const { return engine_; }

 private:
  void release_bootstrap();

  allocators::IAllocator& allocator_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvKeplerChip chip_;
  NvKeplerVideoEngine engine_;
  nv_falcon::NvFalconChip falcon_chip_;
  Optional<nv_falcon::NvFalcon> falcon_;
  Optional<nv_falcon::NvFalconLegacyEngine> engine_loader_;
  NvKeplerInstmem* instmem_ = nullptr;
  NvKeplerObject bootstrap_;
  FixedString<64> missing_;
};

}  // namespace hardware::nv_kepler
