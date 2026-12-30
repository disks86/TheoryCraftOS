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

// The video engines of GC 10.3 as a block of the device bring-up (docs/Hardware/AMD/Navi2x.md 13, 18 item 10; VideoCodecs.md 7.1, 7.8,
// 7.9, 9.2, 15.2 to 15.5, 18 items 3 to 9 and 12), built from VideoCodecs' sequences (AmdVideoVcn25 for VCN 3.0 / 3.1, AmdVideoJpeg
// for JPEG 3.0, AmdVideoRing, AmdVideoPowerManager, AmdVideoVcpuSave) and driven by AmdgpuCore's sequencer after SDMA:
//   software init  per VCN instance listed and not harvested: the VCPU buffer in VRAM (vcn_layout with PSP loading: stack, context and
//                  fw_shared; window 0 is the image the PSP placed), fw_shared filled for the version, the DPG SRAM page when the start
//                  is indirect, a test page in VRAM, the decode ring and the encode rings (none on VCN 3.0.33) and, with instance 0,
//                  the JPEG ring (JPEG 3.0 lives in VCN instance 0's space and exists only when that instance does, and not on Navi 24);
//   hardware init  per instance: PowerUpVcn through the SMU, the VCN start (static, or DPG when the chip's flags have VCN DPG: the SRAM
//                  records loaded by the PSP, or through the LMA window on the Steam Deck firmware of 13), the JPEG power-up and start;
//                  every ring tested (decode: UVD_SCRATCH9, encode: END, JPEG: UVD_JPEG_PITCH), then the IB tests of 18 item 8
//                  (decode create and destroy messages, encode session create and close when the firmware reports an encoder
//                  interface, the JPEG pitch IB with the register read back);
//   power          the idle power-down of 7.1 step 8 per instance (VideoCodecs' power manager over this block's power control: the
//                  engine stopped and gated, PowerDownVcn / PowerDownJpeg; started again on the next submission) once late init turned
//                  power gating on (poll()), and the DPG pause around encode work (15.3);
//   suspend        S3 and S0ix alike (15.7 step 3: VCN and JPEG are suspended normally): the rings drained, the engines stopped, the VCPU
//                  buffer saved to system memory (15.5); resume restores it (or fw_shared is filled again when nothing was saved), starts
//                  the engines and tests every ring.
// The rings live in DMA memory and are given to the engines by their bus address, so the GMC must have the bus window of
// place_bus_window (IVcnPlatform::bus_window_end); a ring outside it is refused at software init. Every ring uses its write-pointer register (the
// doorbells of 4.1 are not used: the register path is the one the start sequences program). A virtual function's VCN (MMSCH, 7.10) is
// refused.
//
// Threads: the IAmdBlock calls run one at a time. Submissions go to the rings (decode(), encode(), jpeg()) from any thread after hardware
// init; the power managers serialize power changes against them. poll() and handle_interrupt() may run on other threads at the same
// time as submissions, but not during the IAmdBlock calls (the caller stops its idle timer and the interrupt source before suspend and
// teardown, as it does for every block).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoInterrupt.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoJpeg.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPower.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoShared.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoSuspend.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoTestIbs.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn25.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint32_t kVcnMaxInstances = 2;
inline constexpr uint32_t kVcnRingBytes = 2048;                 // 512 dwords (VideoCodecs.md 7.1 step 3)
inline constexpr uint64_t kVcnTestPageBytes = 64 * 1024;        // messages, IBs and the encode session buffer of the IB tests
inline constexpr uint64_t kVcnSramBytes = 4096;                 // the DPG records (35 pairs on VCN 3.0) for the PSP
inline constexpr uint64_t kVcnDrainTimeoutUs = 1'000'000;       // suspend: the rings drained within the job timeout's half
inline constexpr uint32_t kVcnTestHandle = 1;                   // the session handle of the decode IB test
// The test page: decode create / destroy messages, their IBs, the encode IBs, the JPEG IB, and the encode session buffer.
inline constexpr uint64_t kVcnTestCreateMessage = 0x0000, kVcnTestDestroyMessage = 0x0400, kVcnTestIbs = 0x0800, kVcnTestIbStride = 0x100,
                          kVcnTestSession = 0x8000, kVcnTestSessionBytes = 0x8000;

// 13: Van Gogh (VCN 3.0.2) on the Steam Deck system firmware F7A0113 or F7A0114 must not use the indirect SRAM of the DPG start.
bool vcn_indirect_sram(Chip chip, IpVersion vcn, StringView system_firmware_version);

enum class VcnBlockStep : uint8_t {
  kNone,
  kConfig,       // a configuration the block cannot drive (a VF, a version that is not VCN 3.x, no instance, no bus window)
  kMemory,       // a buffer or ring could not be allocated, or fw_shared could not be bound or filled
  kBusWindow,    // a ring's DMA memory lies outside the bus window
  kPower,        // the SMU refused PowerUpVcn / PowerUpJpeg
  kFirmware,     // the PSP has not placed the instance's VCN image (no TMR address)
  kStart,        // the VCN start refused (engine_status() says why)
  kJpegStart,    // the JPEG start refused (engine_status())
  kRingTest,     // a ring test (failed_instance(), failed_ring())
  kIbTest,       // an IB test (the same)
  kSuspend,      // a ring would not drain or an engine would not stop
  kResume,       // the VCPU buffer could not be put back, or the engines did not start again
  kNotReady,     // a call out of order
};
const char* vcn_block_step_name(VcnBlockStep step);

// What the VCN block needs from the rest of the bring-up: the SMU's power messages (AmdNavi2xSmu::set_vcn_power / set_jpeg_power), the
// PSP's VCN image, its placement and the SRAM load (IAmdNavi2xPspBlock), and the end of the GMC's bus window.
class IVcnPlatform {
 public:
  [[nodiscard]] virtual bool set_vcn_power(uint32_t instance, bool on) = 0;
  [[nodiscard]] virtual bool set_jpeg_power(bool on) = 0;
  // The VCN image the PSP block read in its software init (ucode_size_bytes, ucode_version). False: none.
  [[nodiscard]] virtual bool vcn_image(uint32_t* ucode_bytes, uint32_t* ucode_version) const = 0;
  virtual uint64_t vcn_tmr_address(uint32_t instance) const = 0;
  [[nodiscard]] virtual bool load_vcn_sram(uint32_t instance, uint64_t address, uint32_t bytes) = 0;
  // One past the last bus address the GPU reaches in VMID 0 through the bus window (0: there is none).
  virtual uint64_t bus_window_end() const = 0;

 protected:
  constexpr IVcnPlatform() = default;
  ~IVcnPlatform() = default;
};

struct VcnBlockConfig {
  bool virtual_function = false;
  uint32_t cg_flags = 0, pg_flags = 0;   // effective_cg_flags() / effective_pg_flags() (15.3)
  uint32_t gb_addr_config = 0;           // GB_ADDR_CONFIG (written into UVD_GFX10_ADDR_CONFIG and JPEG_DEC_GFX10_ADDR_CONFIG)
  // Read GB_ADDR_CONFIG from the register BAR at every engine start instead of taking `gb_addr_config`: the device's case, where the
  // GC block's golden registers (7.4) may rewrite it after this block was configured and before its hardware init runs.
  bool gb_addr_config_from_register = false;
  bool indirect_sram = true;             // vcn_indirect_sram()
};

class AmdNavi2xVcnBlock;

// One VCN instance (and, on instance 0, JPEG). Its power control is what VideoCodecs' power manager calls.
class AmdNavi2xVcnInstance final : private amd_video::AmdVideoPowerControl, private amd_video::AmdVideoPsp {
 public:
  AmdNavi2xVcnInstance(AmdNavi2xVcnBlock& block, uint32_t index, bool with_jpeg);
  AmdNavi2xVcnInstance(const AmdNavi2xVcnInstance&) = delete;
  AmdNavi2xVcnInstance& operator=(const AmdNavi2xVcnInstance&) = delete;
  ~AmdNavi2xVcnInstance();

  uint32_t index() const { return index_; }
  bool has_jpeg() const { return with_jpeg_; }
  uint32_t encode_rings() const { return encode_rings_; }
  bool dpg() const { return dpg_; }
  amd_video::AmdVideoRing& decode() { return decode_; }
  amd_video::AmdVideoRing& encode(uint32_t ring) { return encode_[ring < 2 ? ring : 0]; }
  amd_video::AmdVideoRing& jpeg() { return jpeg_ring_; }
  amd_video::AmdVideoPowerManager* power() { return power_.get(); }
  amd_video::AmdVideoRegisters& registers() { return regs_; }
  const amd_video::AmdVideoVcn25Config& vcn_config() const { return cfg_; }
  const amd_fw::GpuBuffer& vcpu_buffer() const { return vcpu_; }
  bool encode_tested() const { return encode_tested_; }

 private:
  friend class AmdNavi2xVcnBlock;

  [[nodiscard]] bool allocate();
  void release();
  [[nodiscard]] bool fill_shared();
  // The engines up (SMU power, VCN start, JPEG power and start) with every ring at its write pointer and attached.
  [[nodiscard]] bool start_engines();
  // Rings detached, JPEG stopped and powered down, VCN stopped and powered down. False: the VCN would not stop (it is still powered,
  // the rings attached again).
  [[nodiscard]] bool stop_engines();
  // The stop of the teardown paths (a failed hardware init or resume, hw_fini): stop_engines(), and when that refuses (a ring that never
  // drains, an LMI that never reports clean, a JPEG tile that never gates) the engines are halted whatever the drain says, so that the
  // VCPU buffer, the SRAM page and the rings can be given back: VideoCodecs.md 15.4 steps 3 to 6 without their waits (UMC arbiter
  // stalled, VCPU disabled, held in reset with its clock off, the LMI_UMC / LMI / VCPU soft resets, UVD_STATUS 0; with DPG the dynamic
  // mode and the pause request taken back first), the JPEG decoder in its JMI soft reset, the tiles gated as far as they go (step 7,
  // not waited on), and the SMU power-downs sent. True when stop_engines() succeeded; false when the forced halt ran.
  bool stop_or_halt();
  void halt_engines();
  [[nodiscard]] bool ring_tests();
  [[nodiscard]] amd_video::RingStatus ring_test_in_use(amd_video::AmdVideoRing& ring);
  [[nodiscard]] bool ib_tests();
  [[nodiscard]] bool decode_ib_test(amd_video::TestMessage kind, uint64_t message_offset, uint32_t slot);
  [[nodiscard]] bool encode_ib_test(uint32_t ring, amd_video::TestMessage kind, uint32_t interface_version, uint32_t slot);
  [[nodiscard]] bool jpeg_ib_test(uint32_t slot);
  [[nodiscard]] bool make_power_manager();
  void attach_rings();
  void detach_rings();
  bool fail(VcnBlockStep step, uint32_t ring = 0);

  // --- AmdVideoPowerControl
  [[nodiscard]] bool power_up() override { return start_engines(); }
  [[nodiscard]] bool power_down() override { return stop_engines(); }
  [[nodiscard]] bool set_dpg_pause(bool pause) override;
  // --- AmdVideoPsp
  [[nodiscard]] bool load_dpg_sram(uint32_t instance, uint64_t address, uint32_t bytes) override;
  [[nodiscard]] bool load_jpeg_dpg_sram(uint32_t instance, uint64_t address, uint32_t bytes) override;
  [[nodiscard]] bool set_mmhub_eco_security_level() override;

  AmdNavi2xVcnBlock& block_;
  const uint32_t index_;
  const bool with_jpeg_;
  uint32_t bases_[2] = {};
  uint32_t encode_rings_ = 0;
  bool dpg_ = false;
  amd_video::AmdVideoRegisters regs_;
  amd_video::AmdVideoVcn25 vcn_;
  amd_video::AmdVideoVcn25Config cfg_;
  amd_video::FwShared shared_;
  amd_fw::GpuBuffer vcpu_, sram_, test_;
  amd_video::AmdVideoRing decode_;
  amd_video::AmdVideoRing encode_[2];
  amd_video::AmdVideoRing jpeg_ring_;
  amd_video::AmdVideoVcn25DecodePort decode_port_;
  amd_video::AmdVideoRegisterPort encode_ports_[2];
  amd_video::AmdVideoJpeg jpeg_;
  amd_video::AmdVideoJpegConfig jpeg_cfg_;
  amd_video::AmdVideoRegisterPort jpeg_port_;
  amd_video::JpegRingRegs jpeg_regs_;
  amd_video::DecodeRingRegs decode_regs_;
  UniquePointer<amd_video::AmdVideoPowerManager> power_;
  amd_video::AmdVideoVcpuSave save_;
  bool allocated_ = false;
  bool vcn_powered_ = false, vcn_started_ = false, jpeg_powered_ = false, jpeg_started_ = false;
  bool encode_tested_ = false;
  bool halted_ = false;   // halt_engines() left the VCPU soft reset set: the next start takes it back first
};

class AmdNavi2xVcnBlock final : public amd_core::IAmdBlock {
 public:
  // `id` gives the VCN version, the instances and their bases; `space` is the register BAR; `memory` the VRAM (the bring-up's GPU memory);
  // `allocator` the DMA memory of the rings and the system memory of the suspend copies. All outlive the block.
  AmdNavi2xVcnBlock(const Navi2xIdentity& id, driver::IRegisterSpace& space, driver::ITimeSource& time, IFwMemory& memory,
                    allocators::IAllocator& allocator, IVcnPlatform& platform, const VcnBlockConfig& config);
  AmdNavi2xVcnBlock(const AmdNavi2xVcnBlock&) = delete;
  AmdNavi2xVcnBlock& operator=(const AmdNavi2xVcnBlock&) = delete;
  ~AmdNavi2xVcnBlock();

  // --- IAmdBlock
  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kMm; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override;
  [[nodiscard]] bool late_init() override { return true; }
  // VCN 3.0's medium-grain clock gating is the dynamic mode the start programs from the MGCG flag (UVD_CGC_CTRL / JPEG_CGC_CTRL), and
  // the stop gates the clocks again; there is no separate late step, so the request is only recorded.
  void set_clock_gating(bool enable) override { clock_gating_ = enable; }
  // Power gating is the idle power-down of 7.1 step 8: allowed from late init on, held off while the sequencer has gating off.
  void set_power_gating(bool enable) override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override;
  void sw_fini() override;

  // The idle work of every instance (call it from a timer; it does nothing while power gating is off). Returns the instances powered down.
  uint32_t poll();
  // An IH entry of a VCN client: the fences of the ring it names are processed. False: no ring of these engines raises it.
  bool handle_interrupt(const amd_video::IhEntry& entry);

  bool running() const { return running_; }
  uint32_t instances() const;   // instances made by software init
  AmdNavi2xVcnInstance* instance(uint32_t index);
  bool clock_gating() const { return clock_gating_; }
  bool power_gating() const { return power_gating_; }
  amd_video::IpVersion version() const { return version_; }
  // What the last failing call stopped at.
  VcnBlockStep step() const { return step_; }
  amd_video::EngineStatus engine_status() const { return engine_status_; }
  amd_video::RingStatus ring_status() const { return ring_status_; }
  uint32_t failed_instance() const { return failed_instance_; }
  uint32_t failed_ring() const { return failed_ring_; }   // 0 decode, 1-2 encode, 3 JPEG
  // Instances halted by force on a teardown path since construction (AmdNavi2xVcnInstance::stop_or_halt).
  uint32_t forced_halts() const { return forced_halts_; }

 private:
  friend class AmdNavi2xVcnInstance;
  bool fail(VcnBlockStep step, uint32_t instance, uint32_t ring = 0) {
    if (step_ == VcnBlockStep::kNone) {
      step_ = step;
      failed_instance_ = instance;
      failed_ring_ = ring;
    }
    return false;
  }
  void stop_all();

  const Navi2xIdentity& id_;
  driver::IRegisterSpace& space_;
  driver::ITimeSource& time_;
  IFwMemory& memory_;
  allocators::IAllocator& allocator_;
  IVcnPlatform& platform_;
  VcnBlockConfig config_;
  amd_video::IpVersion version_;
  uint32_t ucode_bytes_ = 0, ucode_version_ = 0;   // the VCN image (IVcnPlatform::vcn_image), read in software init
  uint64_t bus_end_ = 0;                            // IVcnPlatform::bus_window_end(), read in software init
  UniquePointer<AmdNavi2xVcnInstance> instances_[kVcnMaxInstances];
  VcnBlockStep step_ = VcnBlockStep::kNone;
  amd_video::EngineStatus engine_status_ = amd_video::EngineStatus::Ok;
  amd_video::RingStatus ring_status_ = amd_video::RingStatus::Ok;
  uint32_t failed_instance_ = 0, failed_ring_ = 0;
  uint32_t forced_halts_ = 0;
  bool allocated_ = false;
  bool running_ = false;
  bool clock_gating_ = false;
  bool power_gating_ = false;
};

}  // namespace hardware::amd_navi2x
