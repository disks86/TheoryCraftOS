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

#pragma once
#include <stdint.h>
#include "Hardware/Clock/IClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdCarveOut.hpp"
#include "Hardware/Mmio.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcn1.hpp"

namespace hardware {

// The kernel's own rings on a booted graphics 11 engine (F32 command processor, SDMA 6), set up the way amdgpu does with the module option
// async_gfx_ring=0: the read pointers come back by write-back to memory, and completion is polled (there is no interrupt handler yet). A new
// write pointer is handed over through the engine's register; if the engine does not move, and the doorbell page is mapped, through its doorbell
// as amdgpu does (gfx ring 0 at doorbell 0x8B * 2, SDMA 0 at 0x100 * 2). Each test reports which way worked.
//
//  - init_clear_state: gfx_v11_0_rlc_resume with PSP loading: the clear-state buffer (gfx11_cs_data, PA_SC_TILE_STEERING_OVERRIDE) given to the
//    RLC through RLC_CSIB, and its save/restore machine on.
//  - start_gfx: gfx_v11_0_cp_gfx_resume for pipe 0 and gfx_v11_0_cp_gfx_start: CP_RB0 programmed, the ME and PFP unhalted, and the clear state
//    loaded through the ring (PREAMBLE, CONTEXT_CONTROL, SET_CONTEXT_REG runs, CLEAR_STATE).
//  - test_gfx: gfx_v11_0_ring_test_ring: SET_UCONFIG_REG writes 0xDEADBEEF to SCRATCH_REG0.
//  - start_sdma: sdma_v6_0_start and sdma_v6_0_gfx_resume_instance for SDMA 0, queue 0.
//  - test_sdma: sdma_v6_0_ring_test_ring: a WRITE_LINEAR packet stores 0xDEADBEEF in memory.
//
// Everything lives in the carve-out, at the GPU addresses of the graphics hub's system aperture (VM 0), so the graphics hub must be on.
class AmdGfx11Rings {
 public:
  struct Bases {
    uint64_t gc0 = 0, gc1 = 0;   // graphics' first two register bases (dwords)
  };
  enum class Error : uint8_t { None, NoMemory, BadState, Timeout };

  struct Status {
    uint32_t grbm_status = 0, cp_stat = 0, rptr = 0, wptr = 0;   // CP_RB0 or SDMA queue 0, as last read (dwords for both)
    uint32_t written_back = 0;   // the read pointer the engine wrote back to memory
    uint32_t sdma_status = 0;    // SDMA0_STATUS_REG
    uint32_t value = 0;          // what the test's target held when it ended
    uint64_t microseconds = 0;   // how long the test took
    enum class Kick : uint8_t { None, Register, Doorbell } kick = Kick::None;   // what made the engine move
    // The command processor when the test ended (the registers amdgpu's gfx_v11_0 hang dump reads); CP_STAT once the ME and PFP were unhalted.
    uint32_t cp_stat_started = 0, pfp_ip = 0, pfp_ip_later = 0, me_ip = 0, stalled1 = 0, stalled2 = 0, stalled3 = 0, busy = 0, cpf_status = 0,
             cpf_busy = 0, gfx_error = 0, cpf_utcl1 = 0, poll_cntl = 0, pfp_header = 0, me_header = 0, doorbell_control = 0;
    uint32_t cp_stat_before = 0, me_cntl_before = 0;   // as the RLC's autoload left them, before the rings were set up
    uint32_t ring1_rptr = 0;                           // ring 1's written-back read pointer (its CLEAR_STATE)
  };

  AmdGfx11Rings(IVcnRegisters& registers, uint64_t bar_dwords, Bases bases, AmdCarveOut& memory, const IClock* clock)
      : regs_(registers), bar_dwords_(bar_dwords), b_(bases), memory_(memory), clock_(clock) {}
  ~AmdGfx11Rings() { stop(); }
  AmdGfx11Rings(const AmdGfx11Rings&) = delete;
  AmdGfx11Rings& operator=(const AmdGfx11Rings&) = delete;

  // The first page of the doorbell BAR (BAR 2): the fallback for handing over write pointers.
  void set_doorbells(const MmioRegion& page) { doorbells_ = page; }

  // The bases must place the registers the packets name where the packets can reach them (SET_UCONFIG_REG counts from 0xc000, SET_CONTEXT_REG
  // from 0xa000), and every register inside the BAR.
  bool bases_valid() const;

  [[nodiscard]] Error init_clear_state();
  [[nodiscard]] Error start_gfx();
  [[nodiscard]] Error test_gfx(Status* status);
  [[nodiscard]] Error start_sdma();
  [[nodiscard]] Error test_sdma(Status* status);
  // gfx_v11_0_hw_fini and sdma_v6_0_hw_fini for these rings: SDMA's queue and IBs off and the engine halted, then the ME and PFP halted.
  void stop();

  bool gfx_running() const { return gfx_on_; }
  bool sdma_running() const { return sdma_on_; }
  // The clear-state buffer's length in dwords (gfx_v11_0_get_csb_size).
  static uint32_t clear_state_dwords();

  // Graphics 11 registers (gc_11_0_0_offset.h, the same in 11.5): {segment, offset}.
  struct Reg {
    uint8_t segment;
    uint32_t offset;
  };
  static constexpr Reg kCpStat{0, 0x0f40}, kCpMeCntl{1, 0x0803}, kCpRbWptrDelay{0, 0x0f61}, kCpRbVmid{0, 0x1df1}, kGrbmGfxCntl{1, 0x0900},
      kCpRb0Cntl{0, 0x1de1}, kCpRb0Wptr{0, 0x1df4}, kCpRb0WptrHi{0, 0x1df5}, kCpRb0Rptr{0, 0x0f60}, kCpRb0RptrAddr{0, 0x1de3}, kCpRb0RptrAddrHi{0, 0x1de4},
      kCpRbWptrPollAddrLo{0, 0x1e8b}, kCpRbWptrPollAddrHi{0, 0x1e8c}, kCpRb0Base{0, 0x1de0}, kCpRb0BaseHi{0, 0x1e51}, kCpRbActive{0, 0x1f40},
      kCpMaxContext{0, 0x1e4e}, kCpDeviceId{0, 0x1deb}, kCpRbDoorbellControl{0, 0x1e8d}, kScratchReg0{1, 0x2040}, kGrbmStatus{0, 0x0da4},
      kRlcCsibAddrLo{1, 0x0987}, kRlcCsibAddrHi{1, 0x0988}, kRlcCsibLength{1, 0x0989}, kRlcSrmCntl{1, 0x4c80}, kPaScTileSteeringOverride{1, 0x00d7},
      kSdmaSemWaitFailTimerCntl{0, 0x0022}, kSdmaRbCntl{0, 0x0080}, kSdmaRbBase{0, 0x0081}, kSdmaRbBaseHi{0, 0x0082}, kSdmaRbRptr{0, 0x0083},
      kSdmaRbRptrHi{0, 0x0084}, kSdmaRbWptr{0, 0x0085}, kSdmaRbWptrHi{0, 0x0086}, kSdmaRbRptrAddrHi{0, 0x0088}, kSdmaRbRptrAddrLo{0, 0x0089},
      kSdmaIbCntl{0, 0x008a}, kSdmaDoorbell{0, 0x0092}, kSdmaWptrPollAddrHi{0, 0x00b2}, kSdmaWptrPollAddrLo{0, 0x00b3}, kSdmaMinorPtrUpdate{0, 0x00b5},
      kSdmaStatus{0, 0x0025}, kSdmaDoorbellOffset{0, 0x00ab}, kCpPfpInstrPntr{0, 0x0f45}, kCpMeInstrPntr{0, 0x0f46}, kCpStalledStat1{0, 0x0f3d},
      kCpStalledStat2{0, 0x0f3e}, kCpStalledStat3{0, 0x0f3c}, kCpBusyStat{0, 0x0f3f}, kCpCpfStatus{0, 0x0e27}, kCpCpfBusyStat{0, 0x0e28},
      kCpGfxError{0, 0x1ddb}, kCpfUtcl1Status{0, 0x1f56}, kCpRbDoorbellRangeLower{0, 0x1dfa}, kCpRbDoorbellRangeUpper{0, 0x1dfb},
      kCpRbWptrPollCntl{0, 0x0f62}, kCpPfpHeaderDump{0, 0x0f42}, kCpMeHeaderDump{0, 0x0f41}, kCpRb1Cntl{0, 0x1e01}, kCpRb1Wptr{0, 0x1df6},
      kCpRb1WptrHi{0, 0x1df7}, kCpRb1RptrAddr{0, 0x1e02}, kCpRb1RptrAddrHi{0, 0x1e03}, kCpRb1Base{0, 0x1e00}, kCpRb1BaseHi{0, 0x1e52},
      kCpRb1Active{0, 0x1f41}, kGrbmCntl{0, 0x0da0}, kDbRingControl{0, 0x13bb}, kTcpCntl{1, 0x19a2}, kShMemConfigReg{1, 0x09e4}, kShMemBases{1, 0x09e3},
      kGdsVmid0Base{0, 0x20a0}, kGdsVmid0Size{0, 0x20a1}, kGdsGwsVmid0{0, 0x20c0}, kGdsOaVmid0{0, 0x20d0},
      kSdmaWatchdogCntl{0, 0x002e}, kSdmaUtcl1Cntl{0, 0x003c}, kSdmaUtcl1Page{0, 0x003f}, kSdmaF32Cntl{1, 0x589a};

  static constexpr uint32_t kGfxRingBytes = 64 * 1024, kSdmaRingBytes = 16 * 1024;
  static constexpr uint32_t kGfxPipes = 2;
  static constexpr uint32_t kTestValue = 0xDEADBEEFu, kTestSeed = 0xCAFEDEADu;
  // Doorbell indexes in dwords (soc21_init_doorbell_index: AMDGPU_NAVI10_DOORBELL_GFX_RING0 and _sDMA_ENGINE0, doubled for 64-bit doorbells).
  static constexpr uint32_t kGfxDoorbellIndex = 0x8B << 1, kSdmaDoorbellIndex = 0x100 << 1;

 private:
  uint32_t address(Reg r) const { return static_cast<uint32_t>((r.segment ? b_.gc1 : b_.gc0) + r.offset); }
  uint32_t read(Reg r) { return regs_.read(address(r)); }
  void write(Reg r, uint32_t value) { regs_.write(address(r), value); }
  uint64_t now() const { return clock_ ? clock_->now_us() : 0; }
  // Waits up to `us` (or as many polls without a clock) for done() to hold.
  template <typename F>
  bool poll(uint64_t us, F done);

  // A ring in the carve-out: its write pointer in dwords, with the write-back slots for the read pointer and the polled write pointer.
  struct Ring {
    AmdCarveOut::Block buffer;
    uint64_t wptr = 0;          // dwords written since the start
    uint32_t mask = 0;          // dwords - 1
    uint64_t rptr_slot = 0, wptr_slot = 0;   // offsets in the write-back block
  };
  void emit(Ring& ring, uint32_t dword);
  // Pads to the engine's fetch size (amdgpu_ring_pad_to_align) and hands the new write pointer over (memory shadow, then the register).
  void commit_gfx(Ring& ring, Reg wptr_lo, Reg wptr_hi);
  void select(uint32_t pipe, uint32_t vmid);
  void init_constants();
  bool allocate_ring(Ring& ring, uint32_t bytes, uint64_t rptr_slot, uint64_t wptr_slot);
  void commit_sdma();
  void ring_gfx_doorbell();
  void ring_sdma_doorbell();
  void dump_cp(Status* status);
  bool allocate_writeback();

  IVcnRegisters& regs_;
  uint64_t bar_dwords_;
  Bases b_;
  AmdCarveOut& memory_;
  const IClock* clock_;
  AmdCarveOut::Block writeback_, clear_state_;
  Ring gfx_, gfx1_, sdma_;
  uint32_t cp_stat_before_ = 0, me_cntl_before_ = 0;
  MmioRegion doorbells_;
  uint32_t cp_stat_started_ = 0;
  bool gfx_on_ = false, sdma_on_ = false;
};

}  // namespace hardware
