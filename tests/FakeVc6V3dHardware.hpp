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

// Host tests only: register models of the V3D hub, core 0, SMS, GCA and bridge windows, written from docs/Hardware/Broadcom/VideoCoreVIandVII.md
// (sections 1, 5, 9.3, 10.5, 15.2-15.4). The numbers here are the document's, typed from its tables, not taken from the unit's generated header,
// so that a wrong generator shows up as a test failure.
//
// Assumptions of this model (the document does not say, or marks them unverified):
//   - A busy bit (MMUC_CONTROL.FLUSHING, MMU_CTL.TLB_CLEARING, L2TCACTL.L2TFLS and TMUWCF) reads set for `busy_reads` reads after the write that
//     started the operation, then clear. The `*_stuck` switches keep it set for ever (the timeout paths).
//   - INT_STS is set by the model (raise_core/raise_hub) and cleared by writing 1s to INT_CLR; INT_MSK_STS follows INT_MSK_SET/INT_MSK_CLR.
//   - MMU_CTL keeps what is written except TLB_CLEAR (it starts a clear and reads back as TLB_CLEARING) and the four latched status bits (12, 20,
//     27 and the cap group's), which a write with the bit set clears ("writing the register back with its own value clears the latched fault").
//   - SMS: a TEE_CS write of CLEAR_POWER_OFF keeps STATE where it was for `busy_reads` reads, then 0 (idle); POWER_OFF moves it through 0xc to 0xd; a REE_CS write of
//     STATE = 4 moves it through 0xa and 0xb to 0. The REE_CS and TEE_CS views share one STATE.
//   - GMP: after STOP_REQ the outstanding read and write counts drain to 0 after `busy_reads` reads of GMP_STATUS.
//   - GCA: SAFE_SHUTDOWN_ACK reads 3 once SAFE_SHUTDOWN.EN was written.
#pragma once
#include <stdint.h>
#include <atomic>
#include "DriverEventLog.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

struct Vc6V3dIdentWords {
  uint32_t hub1, hub2, hub3, core0, core1, core2;
};

// The identification words of a part: HUB_IDENT1 TVER 3:0, REV 7:4, NCORES 11:8, WITH_TFU 17; HUB_IDENT2 WITH_MMU 8; HUB_IDENT3 IPREV 15:8,
// compat 23:16; core IDENT0 VER 31:24; IDENT1 REV 3:0, NSLC 7:4 (2), QUPS 11:8 (4), NTMU 15:12 (1), NSEM 23:16 (16), VPM_SIZE 31:28 (4).
inline Vc6V3dIdentWords vc6_ident_words(uint32_t major, uint32_t minor, uint32_t cores, uint32_t ip_revision, uint32_t compat) {
  Vc6V3dIdentWords w;
  w.hub1 = major | (minor << 4) | (cores << 8) | (1u << 17);
  w.hub2 = 1u << 8;
  w.hub3 = (ip_revision << 8) | (compat << 16);
  w.core0 = major << 24;
  w.core1 = minor | (2u << 4) | (4u << 8) | (1u << 12) | (16u << 16) | (4u << 28);
  w.core2 = 0;
  return w;
}

class FakeVc6V3dHardware {
 public:
  // Offsets of the document (hub window).
  static constexpr uint64_t kHubIdent1 = 0x00c, kHubIdent2 = 0x010, kHubIdent3 = 0x014, kHubAxicfg = 0x000;
  static constexpr uint64_t kHubIntSts = 0x050, kHubIntClr = 0x058, kHubIntMskSts = 0x05c, kHubIntMskSet = 0x060, kHubIntMskClr = 0x064;
  static constexpr uint64_t kMmucControl = 0x1000, kMmuCtl = 0x1200, kMmuPtPaBase = 0x1204, kMmuVioId = 0x122c, kMmuIllegalAddr = 0x1230,
                            kMmuVioAddr = 0x1234, kMmuDebugInfo = 0x1238;
  // Core window.
  static constexpr uint64_t kCoreIdent0 = 0x000, kCoreIdent1 = 0x004, kCoreIdent2 = 0x008, kMiscCfg = 0x018, kSlcactl = 0x024, kL2tcactl = 0x030,
                            kL2tflsta = 0x034, kL2tflend = 0x038;
  static constexpr uint64_t kCoreIntSts = 0x050, kCoreIntClr = 0x058, kCoreIntMskSts = 0x05c, kCoreIntMskSet = 0x060, kCoreIntMskClr = 0x064;
  // GMP: core window below 7.1, hub window on 7.1.
  uint64_t gmp_status() const { return version_ >= 71 ? 0x600 : 0x800; }
  uint64_t gmp_cfg() const { return version_ >= 71 ? 0x604 : 0x804; }
  // SMS, GCA, bridge.
  static constexpr uint64_t kSmsReeCs = 0x000, kSmsTeeCs = 0x400;
  static constexpr uint64_t kGcaCacheCtrl = 0x00c, kGcaSafeShutdown = 0x0b0, kGcaSafeShutdownAck = 0x0b4;
  static constexpr uint64_t kBridgeRevision = 0x000, kBridgeSwInit0 = 0x008, kBridgeSwInit1 = 0x00c;

  explicit FakeVc6V3dHardware(uint32_t version, EventLog* log = nullptr, uint32_t ip_revision = 0)
      : hub("hub", 0x4000, log), core("core", version >= 71 ? 0x6000 : 0x4000, log), sms("sms", 0x700, log), gca("gca", 0x100, log),
        bridge("bridge", 0x100, log), version_(version) {
    const Vc6V3dIdentWords w = vc6_ident_words(version / 10, version % 10, 1, ip_revision ? ip_revision : (version >= 71 ? 6 : 14), 0);
    hub.define(kHubIdent1).reset_value(w.hub1).read_only();
    hub.define(kHubIdent2).reset_value(w.hub2).read_only();
    hub.define(kHubIdent3).reset_value(w.hub3).read_only();
    core.define(kCoreIdent0).reset_value(w.core0).read_only();
    core.define(kCoreIdent1).reset_value(w.core1).read_only();
    core.define(kCoreIdent2).reset_value(w.core2).read_only();
    // MMU_DEBUG_INFO: VA_WIDTH 2 (32 bits), PA_WIDTH 5 (35 bits).
    hub.define(kMmuDebugInfo).reset_value((2u << 4) | (5u << 8) | 1u).read_only();
    define_interrupts(hub, kHubIntSts, kHubIntClr, kHubIntMskSts, kHubIntMskSet, kHubIntMskClr);
    define_interrupts(core, kCoreIntSts, kCoreIntClr, kCoreIntMskSts, kCoreIntMskSet, kCoreIntMskClr);
    define_busy(hub, kMmucControl, 1u << 1, 1u << 2, mmu_cache_stuck);
    hub.define(kMmuCtl).on_write([this](uint64_t v) {
      uint32_t value = static_cast<uint32_t>(v);
      const uint32_t latched = (1u << 12) | (1u << 20) | (1u << 27);
      uint32_t kept = (mmu_ctl_ & latched) & ~(value & latched);   // written 1: cleared
      uint32_t next = (value & ~(latched | (1u << 2) | (1u << 7))) | kept;
      if (value & (1u << 2)) {
        ++tlb_clears;
        next |= 1u << 7;
        tlb_left_ = busy_reads;
      }
      mmu_ctl_ = next;
      hub.poke(kMmuCtl, mmu_ctl_);
    }).on_read([this](uint64_t) {
      if (mmu_ctl_ & (1u << 7)) {
        if (!tlb_stuck && tlb_left_ == 0) mmu_ctl_ &= ~(1u << 7);
        else if (tlb_left_) --tlb_left_;
      }
      return uint64_t{mmu_ctl_};
    });
    // L2TCACTL: L2TFLS (0) and TMUWCF (8) are start-and-busy bits.
    core.define(kL2tcactl).on_write([this](uint64_t v) {
      const uint32_t value = static_cast<uint32_t>(v);
      if (l2t_ & 1u && !(value & 1u)) ++gfxh1897_violations;   // a 0 written to a busy L2TFLS (GFXH-1897)
      if (l2t_ & (1u << 8) && !(value & (1u << 8))) ++gfxh1897_violations;
      l2t_ = value & 0x107;
      if (value & 1u) l2t_flush_left_ = busy_reads, ++l2t_flushes;
      if (value & (1u << 8)) wcf_left_ = busy_reads, ++wcf_flushes;
      core.poke(kL2tcactl, l2t_);
    }).on_read([this](uint64_t) {
      if ((l2t_ & 1u) && !l2t_stuck) {
        if (l2t_flush_left_ == 0) l2t_ &= ~1u; else --l2t_flush_left_;
      }
      if ((l2t_ & (1u << 8)) && !wcf_stuck) {
        if (wcf_left_ == 0) l2t_ &= ~(1u << 8); else --wcf_left_;
      }
      return uint64_t{l2t_};
    });
    // SMS.
    auto sms_write = [this](uint64_t v, bool tee) {
      const uint32_t value = static_cast<uint32_t>(v);
      if (tee && (value & (1u << 29))) sms_target_ = 0x0, sms_path_ = sms_state_, sms_left_ = busy_reads;
      else if (tee && (value & (1u << 30))) sms_target_ = 0xd, sms_path_ = 0xc, sms_left_ = busy_reads;
      else if (!tee && (value & 0xF) == 4) sms_target_ = 0x0, sms_path_ = 0xa, sms_left_ = busy_reads, ++sms_resets;
      sms_state_ = sms_path_;
      if (sms_left_ == 0) sms_state_ = sms_target_;
    };
    auto sms_read = [this](uint64_t) {
      if (sms_state_ != sms_target_ && !sms_stuck) {
        if (sms_left_ == 0) sms_state_ = sms_target_;
        else {
          --sms_left_;
          if (sms_state_ == 0xa) sms_state_ = 0xb;
        }
      }
      return uint64_t{sms_state_};
    };
    sms.define(kSmsReeCs).on_write([sms_write](uint64_t v) { sms_write(v, false); }).on_read(sms_read);
    sms.define(kSmsTeeCs).on_write([sms_write](uint64_t v) { sms_write(v, true); }).on_read(sms_read);
    // GMP.
    hub.define(0x600);
    hub.define(0x604);
    core.define(0x800);
    core.define(0x804);
    RegisterModel& gmp = version >= 71 ? hub : core;
    gmp.define(gmp_cfg()).on_write([this](uint64_t v) {
      if (v & 2u) gmp_left_ = busy_reads;
    });
    gmp.define(gmp_status()).on_read([this](uint64_t) {
      const bool stopping = (gmp_cfg_window().peek(gmp_cfg()) & 2u) != 0;
      if (!stopping || gmp_stuck) return uint64_t{(3u << 16) | (2u << 24) | (gmp_stuck ? 8u : 0u)};   // reads and writes outstanding
      if (gmp_left_) {
        --gmp_left_;
        return uint64_t{(1u << 16) | (1u << 24)};
      }
      return uint64_t{0};
    });
    // GCA, bridge.
    gca.define(kGcaCacheCtrl);
    gca.define(kGcaSafeShutdown).on_write([this](uint64_t v) {
      if ((v & 1u) && !gca_stuck) gca.poke(kGcaSafeShutdownAck, 3);
    });
    gca.define(kGcaSafeShutdownAck).read_only();
    bridge.define(kBridgeRevision).reset_value(version == 33 ? 0x0200 : 0x0700).read_only();
    bridge.define(kBridgeSwInit0);
    bridge.define(kBridgeSwInit1);
  }

  // Raise interrupt bits as the hardware would.
  void raise_core(uint32_t bits) { core.poke_bits(kCoreIntSts, bits); }
  void raise_hub(uint32_t bits) { hub.poke_bits(kHubIntSts, bits); }
  // Latch an MMU fault: status bit in MMU_CTL, the client and the address.
  void latch_mmu_fault(uint32_t ctl_status_bit, uint32_t axi_id, uint32_t vio_addr, uint32_t hub_bit) {
    mmu_ctl_ |= ctl_status_bit;
    hub.poke(kMmuCtl, mmu_ctl_);
    hub.poke(kMmuVioId, axi_id);
    hub.poke(kMmuVioAddr, vio_addr);
    raise_hub(hub_bit);
  }
  uint32_t mmu_ctl() const { return mmu_ctl_; }
  uint32_t version() const { return version_; }

  RegisterModel hub, core, sms, gca, bridge;
  uint32_t busy_reads = 2;
  bool mmu_cache_stuck = false, tlb_stuck = false, l2t_stuck = false, wcf_stuck = false, sms_stuck = false, gmp_stuck = false, gca_stuck = false;
  std::atomic<uint32_t> tlb_clears{0}, mmu_cache_flushes{0}, l2t_flushes{0}, wcf_flushes{0}, gfxh1897_violations{0}, sms_resets{0};

 private:
  RegisterModel& gmp_cfg_window() { return version_ >= 71 ? hub : core; }

  static void define_interrupts(RegisterModel& m, uint64_t sts, uint64_t clr, uint64_t msk_sts, uint64_t msk_set, uint64_t msk_clr) {
    m.define(sts).read_only();
    m.define(clr).clears(sts);
    m.define(msk_sts).read_only();
    m.define(msk_set).on_write([&m, msk_sts](uint64_t v) { m.poke_bits(msk_sts, v); });
    m.define(msk_clr).on_write([&m, msk_sts](uint64_t v) { m.poke_bits(msk_sts, 0, v); });
  }
  void define_busy(RegisterModel& m, uint64_t offset, uint32_t start, uint32_t busy, bool& stuck) {
    m.define(offset).on_write([this, &m, offset, start, busy](uint64_t v) {
      uint32_t value = static_cast<uint32_t>(v) & ~busy;
      if (value & start) {
        ++mmu_cache_flushes;
        value = (value & ~start) | busy;
        cache_left_ = busy_reads;
      }
      m.poke(offset, value);
    }).on_read([this, busy, &stuck](uint64_t value) {
      if (value & busy) {
        if (!stuck && cache_left_ == 0) value &= ~uint64_t{busy};
        else if (cache_left_) --cache_left_;
      }
      return value;
    });
  }

  uint32_t version_;
  uint32_t mmu_ctl_ = 0, tlb_left_ = 0, cache_left_ = 0;
  uint32_t l2t_ = 0, l2t_flush_left_ = 0, wcf_left_ = 0;
  uint32_t sms_state_ = 0xd, sms_target_ = 0xd, sms_path_ = 0xd, sms_left_ = 0;   // powered off at reset
  uint32_t gmp_left_ = 0;
};

}  // namespace drivertest
