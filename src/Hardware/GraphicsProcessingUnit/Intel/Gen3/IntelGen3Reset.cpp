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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Setup.hpp"

namespace hardware::intel_gen3 {

namespace {

// 5.4 INSTDONE, indexed by bit; null = not defined.
constexpr const char* kInstdoneGen3[32] = {
    "ring 0 enabled", "ring 1 enabled", "ring 2 enabled", nullptr, nullptr, nullptr, "map L2 cache idle", "map filter",
    "colour calculator", "pixel shader", "bypass FIFO", "filter", "sampler cache", "texture decompression", "texture fetch", "quad cache",
    "dependent address calculation", "projection and LOD", "dispatcher", "perspective interpolation", "intermediate Z", "windowizer",
    "setup engine", "strips and fans", "binner", "frame buffer compression", "instruction parser", "VLD", "PR", "IQ", "IDCT", nullptr};
constexpr const char* kInstdoneGen2[32] = {
    "primary ring 0", "primary ring 1", "secondary ring 0", "secondary ring 1", "secondary ring 2", "secondary ring 3", "map L2 cache",
    "blitter", "EF", "windowizer", "TB", "QCC", "PC", "MEC", "MG", "IT", "texture fetch", "DCMP", "DG", "colour calculator", "MCSTP", "MCD",
    "MECO", "MPEG", "binner", "frame buffer compression", "GMBUS", nullptr, nullptr, nullptr, nullptr, nullptr};

constexpr uint32_t defined_mask(const char* const (&names)[32]) {
  uint32_t mask = 0;
  for (uint32_t i = 0; i < 32; ++i) mask |= names[i] ? 1u << i : 0u;
  return mask;
}
constexpr uint32_t kInstdoneGen3Mask = defined_mask(kInstdoneGen3);
constexpr uint32_t kInstdoneGen2Mask = defined_mask(kInstdoneGen2);

// 5.2 PGTBL_ER on Gen3.
constexpr const char* kPgtblErGen3[32] = {
    "host invalid GTT PTE", "host invalid PTE data", nullptr, nullptr, "display A invalid GTT PTE", nullptr, "display A invalid tiling",
    nullptr, "display B invalid GTT PTE", nullptr, "display B invalid tiling", nullptr, "display C invalid GTT PTE", nullptr,
    "display C invalid tiling", nullptr, "overlay invalid GTT PTE", nullptr, "overlay invalid tiling",
    "command streamer invalid GTT", "command streamer instruction invalid GTT PTE", "command streamer vertex data invalid GTT PTE",
    "binner instruction invalid GTT PTE", "binner vertex data invalid GTT PTE", "render cache invalid GTT PTE",
    "render cache invalid tiling", "mapping engine invalid GTT PTE", "mapping engine invalid tiling", "cursor B invalid GTT PTE",
    "cursor A invalid GTT PTE", nullptr, nullptr};

constexpr const char* kGen2IgtClient[16] = {nullptr, "overlay TLB", "display A TLB", "host TLB", "render TLB", "display C TLB",
                                            "mapping TLB", "command stream TLB", "vertex buffer TLB", "display B TLB",
                                            "reserved system memory", "compressor TLB", "binner TLB", nullptr, nullptr, nullptr};
constexpr const char* kGen2IgtError[8] = {"invalid GTT", "invalid GTT PTE", "invalid memory", "invalid TLB miss", "invalid PTE data",
                                          "local memory not present", "invalid tiling", "host to CAM"};
constexpr const char* kGen2I810Client[8] = {"capture", "overlay", "display", "host", "render", "blitter", "mapping", "command parser"};
constexpr const char* kGen2I810Error[8] = {"invalid table", "invalid PTE", "mixed types", "page miss", "illegal transaction", "local memory",
                                           "tiled", nullptr};

}  // namespace

void capture_error_state(const Chip& chip, driver::IRegisterSpace& mmio, const IntelGen3Engine& engine, ErrorState* out) {
  *out = ErrorState{};
  out->ring_head = mmio.read32(reg::kRingHead);
  out->ring_tail = mmio.read32(reg::kRingTail);
  out->ring_start = mmio.read32(reg::kRingStart);
  out->ring_ctl = mmio.read32(reg::kRingCtl);
  out->acthd = mmio.read32(reg::kActhd);
  out->ipeir = mmio.read32(reg::kIpeir);
  out->ipehr = mmio.read32(reg::kIpehr);
  out->instdone = mmio.read32(reg::kInstdone);
  out->instpm = mmio.read32(reg::kInstpm);
  out->eir = mmio.read32(reg::kEir);
  out->pgtbl_er = mmio.read32(reg::kPgtblEr);
  if (chip.gen3()) out->bbaddr = mmio.read32(reg::kBbaddr);
  else out->dma_fadd = mmio.read32(reg::kDmaFadd);
  out->fence_count = chip.fence_count();
  for (uint32_t i = 0; i < out->fence_count; ++i) out->fences[i] = mmio.read32(reg::fence(i));
  out->seqno = engine.completed();
}

uint32_t instdone_busy_units(const Chip& chip, uint32_t instdone) {
  const uint32_t defined = chip.gen2() ? kInstdoneGen2Mask : kInstdoneGen3Mask;
  return ~instdone & defined;
}

const char* instdone_unit_name(const Chip& chip, uint32_t bit) {
  if (bit >= 32) [[unlikely]] return nullptr;
  return chip.gen2() ? kInstdoneGen2[bit] : kInstdoneGen3[bit];
}

const char* pgtbl_er_gen3_name(uint32_t bit) { return bit < 32 ? kPgtblErGen3[bit] : nullptr; }

Gen2PageTableError decode_gen2_pgtbl_er(uint32_t value) {
  Gen2PageTableError e;
  e.igt_client = kGen2IgtClient[(value >> 3) & 0xFu];
  e.igt_error = kGen2IgtError[value & 7u];
  e.i810_client = kGen2I810Client[(value >> 3) & 7u];
  e.i810_error = kGen2I810Error[value & 7u];
  e.i810_address = value & 0xFFFFF000u;
  return e;
}

bool IntelGen3HangCheck::sample(uint64_t now_us, bool outstanding, uint32_t completed, uint32_t acthd, uint32_t ring_head) {
  if (!outstanding) {
    valid_ = false;
    return false;
  }
  const bool moved = !valid_ || completed != completed_ || acthd != acthd_ || ring_head != head_;
  if (moved) {
    valid_ = true;
    since_ = now_us;
    completed_ = completed;
    acthd_ = acthd;
    head_ = ring_head;
    return false;
  }
  return now_us - since_ >= timeout_us_;
}

Status IntelGen3Gdrst::pulse(const Chip& chip, driver::IRegisterSpace& config, driver::ITimeSource& time) {
  if (!chip.has_gdrst()) return Status::Unsupported;   // 15.2: Gen2 has no usable reset; the ring is restarted instead
  uint8_t last = 0;
  const auto wait_for = [&](uint8_t mask, uint8_t expected) {
    return driver::IRegisterSpace::poll(time, kPollTimeoutUs, kPollUs, [&] {
      last = config.read8(reg::kDeviceGdrst);
      return (last & mask) == expected;
    });
  };
  if (chip.gdrst_self_clearing()) {
    config.write8(reg::kDeviceGdrst, 0x01);
    if (!wait_for(0x01, 0)) [[unlikely]] return last == 0xFF ? Status::Dead : Status::Timeout;
    return Status::Ok;
  }
  config.write8(reg::kDeviceGdrst, 0x01);
  time.delay_us(kSettleUs);
  if (!wait_for(0x02, 0x02)) [[unlikely]] return last == 0xFF ? Status::Dead : Status::Timeout;
  config.write8(reg::kDeviceGdrst, 0x00);
  time.delay_us(kSettleUs);
  if (!wait_for(0x02, 0)) [[unlikely]] return last == 0xFF ? Status::Dead : Status::Timeout;
  return Status::Ok;
}

Status reset_and_recover(const ResetParts& p) {
  if (!p.chip || !p.mmio || !p.bridge || !p.device_config || !p.time || !p.engine || !p.interrupts || !p.gtt || !p.fences) [[unlikely]] {
    return Status::BadArgument;
  }
  // 1. Stop the ring and disable interrupts; save the display.
  (void)p.engine->stop();   // a hung ring may not stop: the reset follows anyway
  p.interrupts->disable_and_clear();
  if (p.display) p.display->save();
  // 2 to 5. The pulse.
  const Status pulsed = IntelGen3Gdrst::pulse(*p.chip, *p.device_config, *p.time);
  if (pulsed != Status::Ok && pulsed != Status::Unsupported) [[unlikely]] return pulsed;
  // After any reset: the GTT, the errors, the fences, the clock gating, the display, the ring, the interrupts.
  const Status gtt = p.gtt->enable(*p.bridge, p.saved_pgtbl_ctl);
  if (gtt != Status::Ok) [[unlikely]] return gtt;
  (void)clear_error_state(*p.chip, *p.mmio);
  const Status fences = p.fences->restore();
  if (fences != Status::Ok) [[unlikely]] return fences;
  const Status gating = apply_clock_gating(*p.chip, *p.mmio);
  if (gating != Status::Ok) [[unlikely]] return gating;
  if (p.display && !p.display->restore()) [[unlikely]] return Status::Invalid;
  (void)p.engine->skip_guilty();   // false: the outstanding requests were dropped with the ring
  const Status ring = p.engine->start(true);
  if (ring != Status::Ok) [[unlikely]] return ring;
  p.interrupts->enable();
  return Status::Ok;
}

}  // namespace hardware::intel_gen3
