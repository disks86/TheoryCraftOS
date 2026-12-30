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

// The video engines of a Navi 4x, VCN 5.0.0 and JPEG 5.0.0 (docs/Hardware/AMD/Navi4x.md 13.1, 18 step 15; VideoCodecs.md sections 4.2,
// 4.3, 7.8, 7.9, 9.2, 15.4, 18 items 2-8), brought up with the VideoCodecs unit's sequences over this GPU's registers, memory, doorbells
// and SMU:
//
//   per VCN instance the discovery table lists and the harvest table leaves (VideoCodecs 18 item 1):
//     1. the SMU powers the instance up (PowerUpVcn, VideoCodecs 4.4);
//     2. the VCPU buffer (9.2: stack, context and the VCN 5 fw_shared window, with the firmware itself at offset 256 when the PSP did not
//        load it) in GTT memory, fw_shared filled as before the first boot (UNIFIED_QUEUE, SMU_DPM_INTERFACE of a discrete GPU);
//     3. the unified ring (amd_video::AmdVideoRing, the VCN 4+ form) in memory below 4 GiB, which the engine reaches through the identity
//        AGP window of the memory plan (AmdNavi4xMemory.hpp), its doorbell D + 2 + 8 x instance (4.2, D = 0x188 << 1) routed by S2A entry 4
//        (instance 0) or 5 (instance 1);
//     4. the DPG start (7.7 with the VCN 5.0 differences, Sequences 4.2, amd_video::AmdVideoVcn4::start_dpg: anti-hang state, PG mode,
//        the VCPU, LMI and window writes, the unified ring with the fw_shared handshake). With the PSP running the writes are recorded
//        into the instance's SRAM image (a 4 KiB GTT buffer) and the PSP replays it (LOAD_IP_FW VCN0_RAM / VCN1_RAM); without a PSP
//        (the direct and backdoor load paths) they go through the LMA window. VideoInputs::vcn_dpg = false takes the start without DPG
//        (7.8: DLDO islands, windows, BLK_RST boot);
//     5. the ring test (END, the read pointer moves) and the IB test (the create and destroy messages of a dummy H.264 session in the
//        unified decode IB with its signature, each fence waited for);
//   then the JPEG block on instance 0's register bases (JPEG 5.0.0 is one block, 4.2: doorbell D + 1): PowerUpJpeg, the static start
//   (7.9: ONO1 island, clock gating off, address configuration, JMI, interrupt, doorbell, ring) or on Navi 48 (13.1: "on Navi 48 JPEG
//   does too", VideoInputs::jpeg_dpg) the DPG start (Sequences 6.5: anti-hang on, ONO1 off, JPEG_PG_MODE, the five records into the
//   JPEG SRAM image replayed by the PSP as JPEG_RAM, or through the LMA window without a PSP, doorbell, ring), the ring test
//   (JPEG_PITCH) and the IB test (JPEG_PITCH = 0xDEADBEEF read back after the fence).
//
// The firmware file is amdgpu/vcn_5_0_0.bin (8.1). On the PSP load path its microcode goes to the PSP as the VCN image (AMDGPU_UCODE_ID_VCN)
// and window 0 points at the address the PSP answered; on the other paths it is copied into the VCPU buffer.
//
// Power gating (13.1, 15.2): dynamic; the SMU's VCN / JPEG power-up message comes before either start and the power-down after the stop.
// The stop of 15.4 runs the form of the start (the DPG stop: unpause, gated, the ring drained, PG mode off). The DPG pause of 15.3 is
// not requested: from VCN 4 the firmware pauses itself for its own work, and the driver requests it only around encode work on separate
// encode rings, which the unified ring does not have (status file).
//
// Interrupts (4.3): client VCN (0x10, VCN1 0x0E for instance 1), source 119 the unified ring, 153 the JPEG ring, 114 ignored, 160-162 poison
// (counted; the RAS core that would act on it does not exist). handle_interrupt() routes an entry with amd_video::route_interrupt.
//
// Hang recovery (VideoCodecs 15.5): a unified ring whose oldest job ran past the job timeout is recovered by stopping and starting its
// instance (stop, the SMU power-down and power-up of the tile, fw_shared as before the first boot, the same start, the ring test), then
// the job it hung on fails and the later ones are emitted again; JPEG the same way with the whole JPEG block. check_hangs() finds them;
// the owner calls it from its recovery work (the engines' life-cycle lock held, as for start and stop). A restart that fails stops
// video (running() false) and the report names the step.
//
// Suspend (15.5 of VideoCodecs): the jobs in flight are failed, the instances stopped and powered down; resume starts them again from
// the same firmware (the sessions do not survive: every session on top must be closed first).
//
// The upper interface (H6b, AmdNavi4xVideoCodec) is an IAmdNavi4xVideoClient: told after every start, resume and reset of the instance it
// uses that the engines run (video_up), and before every stop, suspend and reset of that instance (video_down), so that it ends the
// sessions it gave to the engine before the rings go away.
//
// Thread safety: start, stop, suspend and resume are called by the engines' owner under its life-cycle lock. handle_interrupt() may run
// on the IH thread at any time and reads only what start() published before the interrupt handlers could see it; submissions go
// through the rings, which lock themselves.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVbios.hpp"   // AmdNavi4xWordSpace
#include "Hardware/RegisterMapper.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoFirmware.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoJpeg.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoShared.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn4.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi4x {

inline constexpr uint32_t kMaxVcnInstances = 2;      // S2A entries 4 and 5 (section 4); vcn_traits(5.0.0).max_instances
inline constexpr uint32_t kVcnSegments = 8;           // segment bases kept per instance (the VCN 5.0 registers use 0 and 1)
inline constexpr uint32_t kVcnDoorbellBase = 0x188;   // section 4: "VCN instance pairs" from 0x188 (64-bit doorbell units)
inline constexpr uint32_t kVideoRingBytes = 8192;     // the unified and the JPEG ring (a choice: 64 jobs of the largest framing fit)
inline constexpr uint64_t kVideoIbTestUs = 1'000'000; // AmdVideoRing::kIbTestTimeoutUs (bare metal)

// The SMU messages the video bring-up sends (FirmwarePspSmu.SwsmuMaps.md, smu_v14_0_2: PowerUpVcn 0x2A, PowerDownVcn 0x2B, PowerUpJpeg 0x2C,
// PowerDownJpeg 0x2D).
enum class VideoPower : uint8_t { kVcnUp, kVcnDown, kJpegUp, kJpegDown };

// What the video engines need from the rest of the GPU (AmdNavi4xEngines implements it).
class IAmdNavi4xVideoHost {
 public:
  // The SMU message for `instance` (argument instance << 16; status file). NotSupported when no SMU runs.
  [[nodiscard]] virtual amd_fw::SmuStatus video_power(VideoPower which, uint32_t instance) = 0;
  // A zeroed, CPU-coherent buffer the VCPU reaches at `out->gpu_address` (GTT through the GART), 4 KiB aligned. False: no memory.
  [[nodiscard]] virtual bool allocate_vcpu(uint64_t bytes, amd_fw::GpuBuffer* out) = 0;
  virtual void release_vcpu(amd_fw::GpuBuffer& buffer) = 0;
  // The PSP's loads of the DPG SRAM images while the security OS runs (AmdNavi4xPsp); nullptr when no PSP runs: the DPG starts then
  // write through the LMA window.
  virtual amd_video::AmdVideoPsp* video_psp() = 0;

 protected:
  constexpr IAmdNavi4xVideoHost() = default;
  ~IAmdNavi4xVideoHost() = default;
};

enum class VideoStep : uint8_t {
  kNone,
  kAbsent,         // no VCN 5.0.0 in the discovery table, every instance harvested, or no firmware file: nothing to bring up
  kBadFirmware,    // the file does not parse (report.firmware)
  kConfig,         // a configuration the sequences refuse (report.engine), or segment bases missing
  kAperture,       // the memory plan has no identity AGP window, or a ring lies outside it
  kNoSmu,          // the SMU is not running: the tiles cannot be powered
  kPower,          // the SMU refused a power message (report.smu)
  kOutOfMemory,
  kDoorbell,       // the S2A entry of the instance could not be programmed
  kVcnStart,       // AmdVideoVcn4::start (report.engine)
  kRingTest,       // report.ring
  kIbTest,         // report.ring
  kJpegStart,      // AmdVideoJpeg::start (report.engine)
  kJpegRingTest,
  kJpegIbTest,     // report.ring, or JPEG_PITCH did not read back 0xDEADBEEF (report.ring TestFailed)
  kNotReady,       // started twice, or resume without a suspend
};
const char* video_step_name(VideoStep step);

struct VideoReport {
  VideoStep step = VideoStep::kNone;
  uint32_t instance = 0;
  amd_video::FirmwareError firmware = amd_video::FirmwareError::None;
  amd_video::EngineStatus engine = amd_video::EngineStatus::Ok;
  amd_video::RingStatus ring = amd_video::RingStatus::Ok;
  amd_fw::SmuStatus smu = amd_fw::SmuStatus::Ok;
};

// One VCN instance as the discovery table gives it.
struct VideoInstanceInput {
  bool present = false;                 // listed and not harvested
  uint32_t bases[kVcnSegments] = {};    // segment bases (dwords)
  uint32_t base_count = 0;
  uint32_t codec_disable = 0;           // the VCN_INFO fuse word (amd_video::kCodecDisable* bits)
};

struct VideoInputs {
  amd_video::IpVersion vcn;             // must be 5.0.0
  VideoInstanceInput instance[kMaxVcnInstances];
  uint32_t gb_addr_config = 0;          // GB_ADDR_CONFIG (7.6)
  bool agp_identity = false;            // MemoryPlan::agp_identity()
  uint64_t agp_end = 0;                 // the window's last MC address
  bool psp_load = false;                // the PSP load path: the PSP loaded the VCN image at psp_tmr (refused with psp_tmr 0)
  uint64_t psp_tmr = 0;                 // where the PSP placed the VCN image
  bool vcn_dpg = true;                  // 13.1: VCN uses dynamic power gating (false: the static start of 7.8)
  bool jpeg_dpg = false;                // 13.1: JPEG too on Navi 48 (GC 12.0.1); Navi 44 starts JPEG statically
};

// The SRAM images: one 4 KiB GTT buffer per VCN instance and one for JPEG (the PSP reads them by MC address). The VCN image holds at
// most amd_video::kVcn4DpgRecords records and the JPEG image amd_video::kJpegDpgRecords.
inline constexpr uint64_t kDpgSramBytes = 4096;
static_assert(amd_video::kVcn4DpgRecords * 8 <= kDpgSramBytes && amd_video::kJpegDpgRecords * 8 <= kDpgSramBytes);

// Video memory the sessions of the upper interface work in (AmdVcnWorkMemory): `bytes` at MC address `gpu`, reached by the CPU at
// physical address `physical` (BAR 0) through `mapper`; `vram_offset` is its place in the VRAM allocator.
struct VideoWorkMemory {
  IRegisterMapper* mapper = nullptr;
  uint64_t gpu = 0, physical = 0, bytes = 0, vram_offset = 0;
  bool valid() const { return bytes != 0; }
};

// Its sizes are multiples of this, and so are the offsets the engines hand out.
inline constexpr uint64_t kVideoWorkAlignment = 64 * 1024;

// The engines' owner hands out that memory (CPU-visible video memory, aligned to kVideoWorkAlignment).
class IAmdNavi4xVideoWork {
 public:
  [[nodiscard]] virtual bool allocate_video_work(uint64_t bytes, VideoWorkMemory* out) = 0;
  virtual void release_video_work(VideoWorkMemory& memory) = 0;

 protected:
  constexpr IAmdNavi4xVideoWork() = default;
  ~IAmdNavi4xVideoWork() = default;
};

class AmdNavi4xVideo;

// What the upper interface tells of its GPU (IVideoCodecDevice::gpu_location, gpu_memory_bytes).
struct VideoCodecFacts {
  bool has_gpu = false;
  PciAddress gpu;
  uint64_t vram_bytes = 0;
};

// The upper interface over the running engines (contract 4.5).
class IAmdNavi4xVideoClient {
 public:
  virtual ~IAmdNavi4xVideoClient() = default;
  // The engines run: after start(), resume() and a reset_vcn() of codec_instance() that recovered it.
  virtual void video_up(AmdNavi4xVideo& video, IAmdNavi4xVideoWork& work) = 0;
  // Before stop(), suspend() and reset_vcn() of codec_instance(): every session on the engine ended, the engine path given up, the work
  // memory given back. A second call without an up between does nothing.
  virtual void video_down() = 0;
  // What the driver instance offers as video_codec().
  virtual IVideoCodecDevice* codec_device() = 0;
};

// How the driver instance makes its upper interface (the registration passes create_amd_navi4x_video_codec; nullptr: none).
using VideoClientFactory = UniquePointer<IAmdNavi4xVideoClient> (*)(allocators::IAllocator& allocator, driver::ITimeSource& time,
                                                                   const VideoCodecFacts& facts);

class AmdNavi4xVideo final : private amd_video::AmdVideoDoorbells {
 public:
  AmdNavi4xVideo(AmdNavi4xMmio& mmio, driver::IRegisterSpace& doorbells, allocators::IAllocator& allocator, IAmdNavi4xVideoHost& host);
  ~AmdNavi4xVideo() {
    stop();
    release();
  }
  AmdNavi4xVideo(const AmdNavi4xVideo&) = delete;
  AmdNavi4xVideo& operator=(const AmdNavi4xVideo&) = delete;

  // Takes the firmware file (owned by the caller, valid until stop()) and checks its header (8.2). kBadFirmware with report.firmware.
  [[nodiscard]] VideoStep set_firmware(ConstByteView file, VideoReport* report = nullptr);
  bool has_firmware() const { return !image_.empty(); }
  // The microcode the PSP loads as the VCN image (empty before set_firmware).
  ConstByteView psp_image() const { return image_; }
  uint32_t firmware_version() const { return header_.ucode_version; }

  // The bring-up of the header comment. Any failure undoes everything (every instance stopped and powered down, every buffer given back)
  // and names the step and the instance.
  [[nodiscard]] VideoStep start(const VideoInputs& inputs, VideoReport* report = nullptr);
  // Rings detached (their jobs failed), JPEG stopped and powered down, every instance stopped and powered down, the doorbell ranges
  // closed. A stop that the engine refuses (amd_video Busy: a wait ran out) still powers the tile down. The rings and buffers stay
  // until release(), so that an interrupt handler already past its running() check still finds them: the owner calls release()
  // once no handler can run any more (after the IH is shut down), and before the GTT allocator goes away.
  void stop();
  // The rings, the VCPU buffers (given back through the host) and the test memory. start() and resume() release first.
  void release();
  // As stop(), keeping the firmware and the inputs; resume() is start() with them.
  void suspend();
  // `inputs`, when given, replaces the ones of start() (the PSP may have placed the VCN image elsewhere on its resume load).
  [[nodiscard]] VideoStep resume(VideoReport* report = nullptr, const VideoInputs* inputs = nullptr);

  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  bool suspended() const { return suspended_; }
  uint32_t instances_running() const;
  // The unified ring of `instance` and the JPEG ring once their engine started (during the bring-up's tests too); nullptr otherwise.
  // Submissions belong to running() (the codec device is offered only then).
  amd_video::AmdVideoRing* unified_ring(uint32_t instance) const;
  amd_video::AmdVideoRing* jpeg_ring() const;
  // Whether `instance` runs in DPG mode, and the bytes of SRAM records its last start had the PSP replay (0: LMA window or static).
  bool vcn_dpg(uint32_t instance) const;
  uint32_t vcn_dpg_sram_bytes(uint32_t instance) const;
  // Whether JPEG runs in DPG mode, and the bytes of its SRAM image the PSP replayed (0: LMA window or static).
  bool jpeg_dpg() const;
  uint32_t jpeg_dpg_sram_bytes() const;
  // The codec-disable word of a running instance (AmdVideoCodecDeviceConfig::codec_disable_mask).
  uint32_t codec_disable(uint32_t instance) const { return instance < kMaxVcnInstances ? inputs_.instance[instance].codec_disable : 0; }
  amd_video::IpVersion vcn_version() const { return inputs_.vcn; }
  // The instance the upper interface uses: the first one running (kMaxVcnInstances when none runs).
  uint32_t codec_instance() const;
  // The upper interface and the memory its sessions get (both outlive this object's running state; nullptr: none).
  void set_client(IAmdNavi4xVideoClient* client, IAmdNavi4xVideoWork* work) {
    client_ = client;
    work_ = work;
  }

  // 15.5 hang recovery of VCN `instance` (its unified ring) or of the JPEG block. `failed` (optional) receives the number of jobs failed
  // (the oldest one, the job the engine hung on). kNotReady when video is not running or the engine is not started; any other step:
  // the restart failed and video is stopped (the buffers stay until release()).
  [[nodiscard]] VideoStep reset_vcn(uint32_t instance, uint64_t now_us, VideoReport* report = nullptr, uint32_t* failed = nullptr);
  [[nodiscard]] VideoStep reset_jpeg(uint64_t now_us, VideoReport* report = nullptr, uint32_t* failed = nullptr);
  // Every running ring whose oldest job was submitted amd_video::AmdVideoRing::kJobTimeoutUs or longer before `now_us` is recovered.
  // Returns the engines restarted; a restart that failed stops video and leaves its report in `report`.
  uint32_t check_hangs(uint64_t now_us, VideoReport* report = nullptr);
  uint64_t resets() const { return __atomic_load_n(&resets_, __ATOMIC_RELAXED); }

  // 4.3 / 14: an IH entry of client VCN or VCN1. True when it was one of the video engines' (fences processed, poison counted).
  bool handle_interrupt(const amd_core::IvEntry& iv);
  uint64_t fence_interrupts() const { return __atomic_load_n(&fence_interrupts_, __ATOMIC_RELAXED); }
  uint64_t poison_interrupts() const { return __atomic_load_n(&poison_interrupts_, __ATOMIC_RELAXED); }

  // The doorbell indices (32-bit units) the rings use (4.2).
  static uint32_t unified_doorbell(uint32_t instance);
  static uint32_t jpeg_doorbell();

 private:
  struct Instance;
  struct Jpeg;

  void write32(uint32_t index, uint32_t value) override;
  amd_video::AmdVideoDoorbells& doorbell_sink() { return *this; }
  [[nodiscard]] VideoStep bring_up(VideoReport& r);
  [[nodiscard]] VideoStep fail(VideoStep step, VideoReport& r);
  [[nodiscard]] bool in_window(uint64_t bus, uint64_t bytes) const;
  [[nodiscard]] VideoStep start_instance(uint32_t index, VideoReport& r);
  [[nodiscard]] VideoStep start_jpeg(VideoReport& r);
  [[nodiscard]] VideoStep unified_ib_test(Instance& instance, VideoReport& r);
  [[nodiscard]] VideoStep jpeg_ib_test(VideoReport& r);
  void stop_instance(Instance& instance);
  void stop_jpeg();
  [[nodiscard]] VideoStep stop_failed(VideoStep step, VideoReport& r);
  [[nodiscard]] bool init_shared(Instance& instance);

  AmdNavi4xMmio& mmio_;
  AmdNavi4xWordSpace space_;   // the register BAR as one dword space for the VideoCodecs register access
  driver::IRegisterSpace& doorbells_;
  allocators::IAllocator& allocator_;
  IAmdNavi4xVideoHost& host_;
  ConstByteView file_, image_;
  amd_video::FirmwareHeader header_;
  VideoInputs inputs_;
  UniquePointer<Instance> instance_[kMaxVcnInstances];
  UniquePointer<Jpeg> jpeg_;
  driver::DmaBuffer test_memory_;   // the IB tests' message and IB (below 4 GiB: reached through the AGP window)
  void client_up();
  void client_down();
  IAmdNavi4xVideoClient* client_ = nullptr;
  IAmdNavi4xVideoWork* work_ = nullptr;
  bool running_ = false, suspended_ = false;
  uint64_t fence_interrupts_ = 0, poison_interrupts_ = 0, resets_ = 0;
};

}  // namespace hardware::amd_navi4x
