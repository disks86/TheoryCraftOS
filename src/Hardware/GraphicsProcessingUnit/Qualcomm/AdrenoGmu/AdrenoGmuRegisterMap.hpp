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

// How the Adreno GMU unit reaches its registers (docs/Hardware/Qualcomm/AdrenoGmu.md, sections 4 and 5):
//
// - GMU registers are numbered in the GPU's dword space but live in the separately mapped `gmu` window; register r is at byte
//   r * 4 - gmu_offset of that window, where gmu_offset = gmu_resource_start - gpu_resource_start (section 4.3).
// - RSCC registers are at rscc_base + r * 4, where the RSCC base is the `rscc` resource (A650 family, A7xx), the GPU block + 0x50000 bytes
//   (A8xx) or the `gmu` mapping + 0x23000 bytes (others); PDC, PDC sequencer and CX_MISC registers at their resource + r * 4.
// - Several registers move between generations (A8xx above all); AdrenoGmuRegisterSet holds the offsets of the running chip so the sequences
//   are written once.
//
// The map does not lock: its owner serializes read-modify-write sequences (the IRegisterSpace rule).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"

namespace hardware::adreno_gmu {

// The offsets of the running chip for every register whose place or meaning depends on the generation. Dword offsets in the GPU numbering
// (GMU registers) or in the GPU block (GPU registers); 0 where the chip has no such register.
struct AdrenoGmuRegisterSet {
  // GMU
  uint32_t keepalive, preempt_keepalive, rpmh_power_state, cx_fal_intf, cx_falnext_intf;
  uint32_t log_address;        // GENERAL_8 (A7xx, A8xx) or PWR_COL_CP_MSG (A6xx): the log buffer address and size at boot
  uint32_t log_write_index;    // GENERAL_9 (A7xx, A8xx) or PWR_COL_CP_RESP (A6xx)
  uint32_t chip_id;            // GENERAL_10 (A7xx, A8xx) or HFI_SFR_ADDR (A6xx)
  uint32_t power_counter_enable, power_counter_select_0, power_counter_select_1, xoclk0_low, xoclk0_high;
  uint32_t always_on_low, always_on_high;   // CX_AO_COUNTER on the A750 family, the A8xx ALWAYS_ON_COUNTER on A8xx
  uint32_t gx_status;          // SPTPRAC_PWR_CLK_STATUS (A6xx, A7xx), GMU_PWR_CLK_STATUS (A8xx)
  uint32_t gx_off_mask;        // the bits of gx_status that say GX is off (A6xx 6 and 7, A7xx/A8xx 0 and 1)
  // GPU
  uint32_t cp_sqe_cntl, cp_sqe_instr_base, cp_aqe_instr_base_0, cp_crash_dump_script_base, cp_crash_dump_cntl, cp_crash_dump_status;
  uint32_t cp_context_switch_cntl;   // the first register of the fenced range (section 7.4 step 7)
  uint32_t rbbm_gbif_halt, rbbm_gbif_halt_ack, rbbm_sw_reset_cmd, rbbm_int_0_status, rbbm_status;
  uint32_t rbbm_clock_cntl_global, rbbm_cgc_global_load_cmd, rbbm_cgc_p2s_trig_cmd, rbbm_cgc_p2s_status, rbbm_cgc_0_pc;
};

AdrenoGmuRegisterSet register_set(const ChipInfo& chip);

// A part of another register space at a byte offset, that can be set after construction (driver::RegisterWindow binds a reference for life).
// An access outside the part reads all-ones, drops a write, and is counted: the map validates its windows up front so a correct driver never
// makes one.
class AdrenoGmuSubWindow final : public driver::IRegisterSpace {
 public:
  AdrenoGmuSubWindow() = default;
  [[nodiscard]] bool bind(driver::IRegisterSpace* inner, uint64_t offset, uint64_t length);
  bool bound() const { return inner_ != nullptr; }
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return length_; }
  uint32_t bad_accesses() const { return __atomic_load_n(&bad_accesses_, __ATOMIC_RELAXED); }

 private:
  bool inside(uint64_t offset, uint8_t bytes) const { return offset <= length_ && bytes <= length_ - offset; }
  driver::IRegisterSpace* inner_ = nullptr;
  uint64_t offset_ = 0, length_ = 0;
  uint32_t bad_accesses_ = 0;
};

class AdrenoGmuRegisterMap {
 public:
  // The spaces the unit was given: the GPU block, the `gmu` window and where it starts relative to the GPU block (bytes; may be negative
  // in principle, but every binding places the GMU above the GPU), and the optional ones (null when the node has no such resource).
  struct Spaces {
    driver::IRegisterSpace* gpu = nullptr;
    driver::IRegisterSpace* gmu = nullptr;
    uint64_t gmu_offset = 0;
    driver::IRegisterSpace* rscc = nullptr;      // the `rscc` resource
    driver::IRegisterSpace* pdc = nullptr;       // `gmu_pdc`
    driver::IRegisterSpace* pdc_seq = nullptr;   // `gmu_pdc_seq`
    driver::IRegisterSpace* cx_misc = nullptr;   // `cx_mem`
  };
  enum class Status : uint8_t { Ok, NoGpu, NoGmu, GmuWindowTooSmall, NoRscc, RsccOutside };

  // Checks the windows against the chip: the GMU window must hold every GMU register from CM3_ITCM_START to AO_SPARE_CNTL (wrapper chips: from
  // the CGC registers they still write), and the RSCC must be reachable where the chip has one. Status::Ok or what is missing.
  [[nodiscard]] Status bind(const ChipInfo& chip, PowerControl power, const Spaces& spaces);

  const AdrenoGmuRegisterSet& set() const { return set_; }
  driver::IRegisterSpace& gpu() { return *spaces_.gpu; }
  bool has_rscc() const { return rscc_.bound(); }
  driver::IRegisterSpace& rscc() { return rscc_; }
  bool has_pdc() const { return spaces_.pdc != nullptr; }
  bool has_pdc_seq() const { return spaces_.pdc_seq != nullptr; }
  bool has_cx_misc() const { return spaces_.cx_misc != nullptr; }
  uint64_t pdc_bytes() const { return spaces_.pdc ? spaces_.pdc->length() : 0; }
  uint64_t pdc_seq_bytes() const { return spaces_.pdc_seq ? spaces_.pdc_seq->length() : 0; }
  uint64_t cx_misc_bytes() const { return spaces_.cx_misc ? spaces_.cx_misc->length() : 0; }

  // GMU registers by their dword number in the GPU numbering.
  uint32_t gmu_read(uint32_t reg) { return gmu_.read32(gmu_byte(reg)); }
  void gmu_write(uint32_t reg, uint32_t value) { gmu_.write32(gmu_byte(reg), value); }
  uint32_t gmu_update(uint32_t reg, uint32_t mask, uint32_t value) { return gmu_.update32(gmu_byte(reg), mask, value); }
  [[nodiscard]] bool gmu_poll(uint32_t reg, uint32_t mask, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us, uint64_t interval_us,
                              uint32_t* last = nullptr) {
    return gmu_.poll32(gmu_byte(reg), mask, expected, time, timeout_us, interval_us, last);
  }
  // GPU registers by their dword offset in the GPU block.
  uint32_t gpu_read(uint32_t reg) { return spaces_.gpu->read32(uint64_t{reg} * 4); }
  void gpu_write(uint32_t reg, uint32_t value) { spaces_.gpu->write32(uint64_t{reg} * 4, value); }
  // A 64-bit GPU register as two dwords, low first (the register database's 64-bit registers).
  void gpu_write64(uint32_t reg, uint64_t value) {
    gpu_write(reg, static_cast<uint32_t>(value));
    gpu_write(reg + 1, static_cast<uint32_t>(value >> 32));
  }
  [[nodiscard]] bool gpu_poll(uint32_t reg, uint32_t mask, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us, uint64_t interval_us,
                              uint32_t* last = nullptr) {
    return spaces_.gpu->poll32(uint64_t{reg} * 4, mask, expected, time, timeout_us, interval_us, last);
  }
  uint32_t rscc_read(uint32_t reg) { return rscc_.read32(uint64_t{reg} * 4); }
  [[nodiscard]] bool rscc_poll(uint32_t reg, uint32_t mask, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us, uint64_t interval_us,
                               uint32_t* last = nullptr) {
    return rscc_.poll32(uint64_t{reg} * 4, mask, expected, time, timeout_us, interval_us, last);
  }
  void rscc_write(uint32_t reg, uint32_t value) { rscc_.write32(uint64_t{reg} * 4, value); }
  uint32_t pdc_read(uint32_t reg) { return spaces_.pdc->read32(uint64_t{reg} * 4); }
  void pdc_write(uint32_t reg, uint32_t value) { spaces_.pdc->write32(uint64_t{reg} * 4, value); }
  void pdc_seq_write(uint32_t reg, uint32_t value) { spaces_.pdc_seq->write32(uint64_t{reg} * 4, value); }
  uint32_t cx_misc_read(uint32_t reg) { return spaces_.cx_misc->read32(uint64_t{reg} * 4); }
  void cx_misc_write(uint32_t reg, uint32_t value) { spaces_.cx_misc->write32(uint64_t{reg} * 4, value); }

  // The byte offset of GMU register `reg` in the `gmu` window (section 4.3). Registers below the window land outside it and are counted.
  uint64_t gmu_byte(uint32_t reg) const { return uint64_t{reg} * 4 - spaces_.gmu_offset; }
  // The bound `gmu` window holds GMU register `reg` (registers past the range bind() checks, such as the RGMU's AO GLM block).
  bool gmu_covers(uint32_t reg) const {
    return spaces_.gmu && uint64_t{reg} * 4 >= spaces_.gmu_offset && gmu_byte(reg) < spaces_.gmu->length() && spaces_.gmu->length() - gmu_byte(reg) >= 4;
  }
  uint32_t bad_accesses() const { return gmu_.bad_accesses() + rscc_.bad_accesses(); }

 private:
  Spaces spaces_;
  AdrenoGmuSubWindow gmu_;    // the whole `gmu` window, checked
  AdrenoGmuSubWindow rscc_;
  AdrenoGmuRegisterSet set_{};
};

}  // namespace hardware::adreno_gmu
