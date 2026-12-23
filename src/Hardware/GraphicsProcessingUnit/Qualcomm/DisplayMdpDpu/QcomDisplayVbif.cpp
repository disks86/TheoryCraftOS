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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayVbif.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"

namespace hardware::qcom_display {

namespace vbif_gen = dpu_reg::vbif;
static_assert(vbif_reg::kVersion == vbif_gen::kVbifVersion && vbif_reg::kWriteGatherEn == vbif_gen::kVbifWriteGatherEn &&
              vbif_reg::kInRdLimConf0 == vbif_gen::kVbifInRdLimConf0 && vbif_reg::kInWrLimConf0 == vbif_gen::kVbifInWrLimConf0 &&
              vbif_reg::kAmemtypeConf0 == vbif_gen::kVbifOutAxiAmemtypeConf0 && vbif_reg::kAmemtypeConf1 == vbif_gen::kVbifOutAxiAmemtypeConf1);
static_assert(vbif_reg::kXinPndErr == vbif_gen::kVbifXinPndErr && vbif_reg::kXinSrcErr == vbif_gen::kVbifXinSrcErr &&
              vbif_reg::kXinClrErr == vbif_gen::kVbifXinClrErr && vbif_reg::kXinHaltCtrl0 == vbif_gen::kVbifXinHaltCtrl0 &&
              vbif_reg::kXinHaltCtrl1 == vbif_gen::kVbifXinHaltCtrl1 && vbif_reg::kQosRpRemap000 == vbif_gen::kVbifXinlQosRpRemap000);

namespace {
// Forces a client clock on for the length of a scope, and releases it if it was this scope that turned it on.
class ScopedClockForce {
 public:
  ScopedClockForce(Top* top, const ClockClientRef& client) : top_(top), client_(client) {
    if (top_ == nullptr || client_.kind == ClockClientRef::Kind::None) return;
    // A client without a force control (NoSuchBlock) runs on its own clock: nothing to force.
    if (top_->force_clock(client_, true, &forced_) != BlockError::None) forced_ = false;
  }
  ~ScopedClockForce() {
    bool changed;
    if (forced_) (void)top_->force_clock(client_, false, &changed);
  }
  ScopedClockForce(const ScopedClockForce&) = delete;
  ScopedClockForce& operator=(const ScopedClockForce&) = delete;

 private:
  Top* top_;
  ClockClientRef client_;
  bool forced_ = false;
};
}  // namespace

void Vbif::init_memory_types() {
  uint32_t xin = 0;
  for (uint8_t type : config_.memtype) {
    if (xin >= vbif_reg::kMaxClients) break;   // two registers of eight clients
    const uint32_t offset = xin < 8 ? vbif_reg::kAmemtypeConf0 : vbif_reg::kAmemtypeConf1;
    const uint32_t shift = (xin % 8) * 4;
    vbif_.update32(offset, 7u << shift, uint32_t{type & 7u} << shift);
    ++xin;
  }
}

uint32_t Vbif::ot_limit_for(const OtLimitRequest& request) const {
  uint32_t limit = request.write ? config_.default_ot_wr_limit : config_.default_ot_rd_limit;
  if (!request.writeback_display || (config_.features & feature::kVbifQosOtLimit) == 0) return limit;
  const uint64_t pixel_rate = uint64_t{request.width} * request.height * request.fps;
  const ArrayView<const DynamicOt> table = request.write ? config_.dynamic_ot_wr : config_.dynamic_ot_rd;
  for (const DynamicOt& entry : table) {
    if (pixel_rate <= entry.pixels_per_second) {
      limit = entry.ot_limit;
      break;
    }
  }
  return limit;
}

OtResult Vbif::set_ot_limit(const OtLimitRequest& request, Top* top, const ClockClientRef& clock) {
  if (request.xin >= vbif_reg::kMaxClients) [[unlikely]] return OtResult::BadClient;
  const uint32_t xin_bit = 1u << request.xin;
  if (request.write) vbif_.set_bits32(vbif_reg::kWriteGatherEn, xin_bit);
  const uint32_t limit = ot_limit_for(request);
  if (limit == 0) return OtResult::Unchanged;
  const uint32_t offset = (request.write ? vbif_reg::kInWrLimConf0 : vbif_reg::kInRdLimConf0) + 4 * (request.xin / 4u);
  const uint32_t shift = (request.xin % 4u) * 8;
  if (((vbif_.read32(offset) >> shift) & 0xffu) == (limit & 0xffu)) return OtResult::Unchanged;

  ScopedClockForce force(top, clock);
  vbif_.update32(offset, 0xffu << shift, (limit & 0xffu) << shift);
  vbif_.set_bits32(vbif_reg::kXinHaltCtrl0, xin_bit);
  const bool acknowledged = vbif_.poll32(vbif_reg::kXinHaltCtrl1, xin_bit, xin_bit, time_, config_.xin_halt_timeout_us, vbif_reg::kHaltPollUs);
  vbif_.clear_bits32(vbif_reg::kXinHaltCtrl0, xin_bit);   // unconditional (5.14 step 4)
  if (!acknowledged) [[unlikely]] return OtResult::HaltTimeout;
  return OtResult::Updated;
}

BlockError Vbif::set_qos_remap(uint8_t xin, bool real_time, Top* top, const ClockClientRef& clock) {
  if ((config_.features & feature::kVbifQosRemap) == 0) [[unlikely]] return BlockError::Unsupported;
  if (xin >= vbif_reg::kMaxClients) [[unlikely]] return BlockError::BadArgument;
  const ArrayView<const uint8_t> levels = real_time ? config_.qos_rt : config_.qos_nrt;
  if (levels.size() == 0) return BlockError::None;   // the SoC has no remap table for this class
  ScopedClockForce force(top, clock);
  const uint32_t high = (xin >= 8) ? 4u : 0u;
  const uint32_t shift = (xin % 8u) * 4;
  uint32_t level = 0;
  for (uint8_t value : levels) {
    const uint32_t rp = vbif_reg::kQosRpRemap000 + 8 * level + high;
    const uint32_t lvl = rp + config_.qos_rp_remap_size;
    vbif_.update32(rp, 7u << shift, uint32_t{value & 7u} << shift);
    vbif_.update32(lvl, 7u << shift, uint32_t{value & 7u} << shift);
    ++level;
  }
  return BlockError::None;
}

VbifErrors Vbif::clear_errors() {
  VbifErrors errors{vbif_.read32(vbif_reg::kXinPndErr), vbif_.read32(vbif_reg::kXinSrcErr)};
  vbif_.write32(vbif_reg::kXinClrErr, 0xffffffffu);
  return errors;
}

}  // namespace hardware::qcom_display
