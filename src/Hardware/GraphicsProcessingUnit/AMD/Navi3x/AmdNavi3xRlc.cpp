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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRlc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xTables.hpp"

namespace hardware::amd_navi3x {

namespace {

namespace gc = reg::gc;
namespace pk = amd_core::packet::pm4_gfx10;
using amd_core::pm4::type3_header;

constexpr uint32_t mask32(driver::RegisterField f) { return static_cast<uint32_t>(f.mask()); }


constexpr uint32_t compute_clear_state_words() {
  uint32_t words = 2 + 3 + 3 + 2 + 2;
  for (const tables::ContextExtent& e : tables::kContextExtents) words += 2 + e.count;
  return words;
}
constexpr uint32_t kClearStateWords = compute_clear_state_words();

// The merge walk below needs the defaults in address order, and every extent inside the SET_CONTEXT_REG window.
constexpr bool defaults_sorted() {
  for (uint32_t i = 1; i < sizeof(tables::kContextDefaults) / sizeof(tables::kContextDefaults[0]); ++i) {
    if (tables::kContextDefaults[i].byte <= tables::kContextDefaults[i - 1].byte) return false;
  }
  return true;
}
static_assert(defaults_sorted());
constexpr bool extents_in_window() {
  for (const tables::ContextExtent& e : tables::kContextExtents) {
    const uint32_t first = e.first_byte / 4;
    if ((e.first_byte & 3) != 0 || first < pk::set_context_reg::kStart || first + e.count > pk::set_context_reg::kEnd || e.count == 0) return false;
  }
  return true;
}
static_assert(extents_in_window());

// PA_SC_TILE_STEERING_OVERRIDE as a context register offset (the same index under every GC header).
constexpr uint32_t kTileSteeringOffset = reg::gc_dword(gc::PaScTileSteeringOverride::kRegister) - pk::set_context_reg::kStart;
static_assert(reg::gc_dword(gc::PaScTileSteeringOverride::kRegister) >= pk::set_context_reg::kStart && kTileSteeringOffset < 0x400);

constexpr uint32_t kGuiIdleBits = mask32(gc::CpIntCntlRing0::kCntxBusyIntEnable) | mask32(gc::CpIntCntlRing0::kCntxEmptyIntEnable) |
                                  mask32(gc::CpIntCntlRing0::kCmpBusyIntEnable) | mask32(gc::CpIntCntlRing0::kGfxIdleIntEnable);

}  // namespace

uint32_t clear_state_words() { return kClearStateWords; }

namespace {
// The words of the buffer in order, each handed to `put` (shared by the RLC copy and the ring submission, so neither needs a copy).
template <class Put>
void clear_state_sequence(Put&& put, uint32_t tile_steering_override) {
  put(type3_header(pk::preamble_cntl::kOpcode, 0));
  put(kPreambleBeginClearState);
  put(type3_header(pk::context_control::kOpcode, 1));
  put(kContextControlLoad);
  put(kContextControlLoad);
  const tables::ContextDefault* next = tables::kContextDefaults;
  const tables::ContextDefault* const end = next + sizeof(tables::kContextDefaults) / sizeof(tables::kContextDefaults[0]);
  for (const tables::ContextExtent& e : tables::kContextExtents) {
    put(type3_header(pk::set_context_reg::kOpcode, e.count));
    put(e.first_byte / 4 - pk::set_context_reg::kStart);
    for (uint32_t i = 0; i < e.count; ++i) {
      const uint32_t byte = e.first_byte + 4 * i;
      const bool is_default = next != end && next->byte == byte;
      put(is_default ? next->value : 0);
      next += is_default;
    }
  }
  put(type3_header(pk::set_context_reg::kOpcode, 1));
  put(kTileSteeringOffset);
  put(tile_steering_override);
  put(type3_header(pk::preamble_cntl::kOpcode, 0));
  put(kPreambleEndClearState);
  put(type3_header(pk::clear_state::kOpcode, 0));
  put(0);
}
}  // namespace

bool build_clear_state(ArrayView<uint32_t> out, uint32_t tile_steering_override) {
  if (out.size() < kClearStateWords) [[unlikely]] return false;
  uint32_t at = 0;
  clear_state_sequence([&](uint32_t value) { out[at++] = value; }, tile_steering_override);
  return true;
}

bool publish_clear_state(AmdNavi3xGc& gc, uint64_t gpu_address, uint32_t bytes) {
  if ((gpu_address >> 48) != 0 || (gpu_address & 3) != 0 || bytes == 0) [[unlikely]] return false;
  gc.write<gc::RlcCsibAddrHi>(static_cast<uint32_t>(gpu_address >> 32));
  gc.write<gc::RlcCsibAddrLo>(static_cast<uint32_t>(gpu_address) & 0xFFFFFFFCu);
  gc.write<gc::RlcCsibLength>(bytes);
  return true;
}

void program_gfx_context_limits(AmdNavi3xGc& gc) {
  gc.write<gc::CpMaxContext>(kCpMaxContext);
  gc.write<gc::CpDeviceId>(kCpDeviceId);
}

bool emit_clear_state(amd_core::AmdCorePm4Writer& writer, uint32_t ring, uint32_t tile_steering_override) {
  if (ring > 1) [[unlikely]] {
    writer.refuse();
    return false;
  }
  if (ring == 1) {
    writer.word(type3_header(pk::clear_state::kOpcode, 0));
    writer.word(0);
    return writer.ok();
  }
  if (writer.room() < kClearStateWords) [[unlikely]] {
    writer.refuse();
    return false;
  }
  clear_state_sequence([&](uint32_t value) { writer.word(value); }, tile_steering_override);
  return writer.ok();
}

bool rlc_enter_safe_mode(AmdNavi3xGc& gc, driver::ITimeSource& time) {
  const reg::Reg r = gc.at<gc::RlcSafeMode>();
  gc.write(r, kSafeModeEnter);
  const bool acknowledged = driver::IRegisterSpace::poll(time, kUsecTimeoutUs, kPollStepUs,
                                                         [&] { return (gc.read(r) & mask32(gc::RlcSafeMode::kCmd)) == 0; });
  if (!acknowledged || gc.faulted()) [[unlikely]] {
    gc.write(r, kSafeModeExit);
    return false;
  }
  return true;
}

void rlc_exit_safe_mode(AmdNavi3xGc& gc) { gc.write<gc::RlcSafeMode>(kSafeModeExit); }

void set_gui_idle_interrupt(AmdNavi3xGc& gc, bool enable) { (void)gc.update<gc::CpIntCntlRing0>(kGuiIdleBits, enable ? kGuiIdleBits : 0); }

void rlc_stop(AmdNavi3xGc& gc) { gc.set_field<gc::RlcCntl>(gc::RlcCntl::kRlcEnableF32, 0); }

void rlc_start(AmdNavi3xGc& gc, driver::ITimeSource& time, bool gfxoff) {
  if (!gfxoff) gc.set_field<gc::RlcPgCntl>(gc::RlcPgCntl::kSmuHandshakeDisable, 1);
  gc.set_field<gc::RlcCntl>(gc::RlcCntl::kRlcEnableF32, 1);
  time.delay_us(50);
}

void rlc_reset(AmdNavi3xGc& gc, driver::ITimeSource& time) {
  gc.set_field<gc::GrbmSoftReset>(gc::GrbmSoftReset::kSoftResetRlc, 1);
  time.delay_us(50);
  gc.set_field<gc::GrbmSoftReset>(gc::GrbmSoftReset::kSoftResetRlc, 0);
  time.delay_us(50);
}

void rlc_enable_srm(AmdNavi3xGc& gc) {
  const uint32_t bits = mask32(gc::RlcSrmCntl::kSrmEnable) | mask32(gc::RlcSrmCntl::kAutoIncrAddr);
  (void)gc.update<gc::RlcSrmCntl>(bits, bits);
}

LoadError rlc_resume(AmdNavi3xGc& gc, driver::ITimeSource& time, const RlcResumeConfig& config) {
  using M = amd_core::FirmwareLoadMethod;
  if ((config.csb_gpu >> 48) != 0 || (config.csb_gpu & 3) != 0 || config.csb_bytes == 0) [[unlikely]] return LoadError::BadImage;
  if (config.load == M::kSmu || (config.load == M::kDirect && config.image == nullptr)) [[unlikely]] return LoadError::NotApplicable;
  if (config.load == M::kPsp) {
    // The RLC already runs.
    if (!publish_clear_state(gc, config.csb_gpu, config.csb_bytes)) [[unlikely]] return LoadError::BadImage;
    rlc_enable_srm(gc);
    return gc.faulted() ? LoadError::Unreachable : LoadError::None;
  }
  rlc_stop(gc);
  set_gui_idle_interrupt(gc, false);
  gc.write<gc::RlcCgcgCglsCtrl>(0);
  gc.write<gc::RlcPgCntl>(0);
  if (config.load == M::kDirect) direct_load_rlc(gc, *config.image);
  if (!publish_clear_state(gc, config.csb_gpu, config.csb_bytes)) [[unlikely]] return LoadError::BadImage;
  rlc_start(gc, time, config.gfxoff);
  return gc.faulted() ? LoadError::Unreachable : LoadError::None;
}

}  // namespace hardware::amd_navi3x
