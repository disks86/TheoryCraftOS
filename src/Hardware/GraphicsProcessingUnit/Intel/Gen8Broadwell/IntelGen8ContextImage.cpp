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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8ContextImage.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Registers.hpp"

namespace hardware::intel_gen8 {

namespace {

// Register offsets from the engine base (10.5).
constexpr uint32_t kBbAddrUdw = 0x168, kBbAddr = 0x140, kBbState = 0x110, kSbbAddrUdw = 0x11c, kSbbAddr = 0x114, kSbbState = 0x118;
constexpr uint32_t kBbPerCtxPtr = 0x1c0, kIndirectCtx = 0x1c4, kIndirectCtxOffset = 0x1c8, kCtxTimestamp = 0x3a8;
constexpr uint32_t kPdp0Low = 0x270, kPowerClock = 0xc8, kMiMode = 0x9c, kBbOffset = 0x158;
constexpr uint32_t kStopRing = 1u << 8, kStopRingMask = 1u << 24;
constexpr uint32_t kPage = 4096;

static_assert(reg::kRingMiMode == kMiMode, "5.1");

intel_mem::EngineClass class_of(Gen8Engine engine) { return gen8_engine_info(engine).engine_class; }

// A dword of a byte view (little-endian), 0 outside it.
uint32_t dword_at(ConstByteView bytes, uint32_t index) {
  ConstByteView word;
  if (!bytes.try_subview(uint64_t{index} * 4, 4, &word)) [[unlikely]] return 0;
  return uint32_t{word[0]} | (uint32_t{word[1]} << 8) | (uint32_t{word[2]} << 16) | (uint32_t{word[3]} << 24);
}

}  // namespace

IntelGen8ContextImage::IntelGen8ContextImage(const Gen8DeviceInfo& device, const intel_mem::IntelMemDevice& mem_device)
    : device_(device), logical_(mem_device) {}

MemStatus IntelGen8ContextImage::image_bytes(const intel_mem::IntelMemDevice& mem_device, Gen8Engine engine, uint32_t* bytes) {
  if (engine >= Gen8Engine::Count) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::ContextImageLayout layout;
  const MemStatus s = intel_mem::context_image_layout(mem_device, class_of(engine), intel_mem::DriverFlavour::I915, &layout);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  *bytes = layout.total_bytes;
  return MemStatus::Ok;
}

MemStatus IntelGen8ContextImage::setup_of(const Gen8ContextParams& p, intel_mem::ContextSetup* out) const {
  if (p.engine >= Gen8Engine::Count || !gen8_has_engine(device_, p.engine)) [[unlikely]] return MemStatus::BadArgument;
  const bool render = p.engine == Gen8Engine::Rcs;
  if (!render && (p.wa_batch_ggtt != 0 || p.power_clock_state != 0)) [[unlikely]] return MemStatus::BadArgument;
  if (p.wa_batch_ggtt != 0 && (p.wa_batch_ggtt % 64 != 0 || p.wa_batch_ggtt >= (1ull << 32) || p.wa_batch_bytes == 0 ||
                               p.wa_batch_bytes % 64 != 0 || p.wa_batch_bytes / 64 > 63)) [[unlikely]]
    return MemStatus::BadArgument;
  intel_mem::ContextSetup s;
  const Gen8EngineInfo& info = gen8_engine_info(p.engine);
  s.engine_class = info.engine_class;
  s.instance = info.instance;
  s.flavour = intel_mem::DriverFlavour::I915;
  s.image_ggtt = p.image_ggtt;
  s.ring_ggtt = p.ring_ggtt;
  s.ring_size = p.ring_size;
  if (device_.platform == Gen8Platform::Cherryview) {
    s.levels = 3;
    for (uint32_t n = 0; n < 4; ++n) {
      if (p.page_directories[n] == 0 || (p.page_directories[n] % kPage) != 0) [[unlikely]] return MemStatus::BadArgument;
      s.pdp[n] = p.page_directories[n];
    }
    if (p.pml4 != 0) [[unlikely]] return MemStatus::BadArgument;
  } else {
    s.levels = 4;
    if (p.pml4 == 0 || (p.pml4 % kPage) != 0) [[unlikely]] return MemStatus::BadArgument;
    for (uint64_t d : p.page_directories)
      if (d != 0) [[unlikely]] return MemStatus::BadArgument;
    s.root = p.pml4;
  }
  s.power_clock_state = p.power_clock_state;
  s.indirect_context_batch = p.wa_batch_ggtt;
  s.indirect_context_bytes = p.wa_batch_ggtt != 0 ? p.wa_batch_bytes : 0;
  *out = s;
  return MemStatus::Ok;
}

int32_t IntelGen8ContextImage::find_value_slot(ArrayView<const uint32_t> state, uint32_t address, uint32_t fixed) {
  if (fixed + 1 < state.size() && state[fixed] == address) return static_cast<int32_t>(fixed + 1);
  for (uint32_t i = 0; i + 1 < state.size(); ++i) {
    if (state[i] == address) return static_cast<int32_t>(i + 1);
  }
  return -1;
}

void IntelGen8ContextImage::write_common(const Gen8ContextParams& p) {
  const intel_mem::layout::Table& table = *logical_.table();
  ArrayView<uint32_t> state = logical_.register_state();
  auto put = [&](uint32_t offset, uint32_t value) {
    const int32_t slot = intel_mem::context_value_slot(table, offset);
    if (slot >= 0) state[static_cast<uint32_t>(slot)] = value;
  };
  // The batch-buffer state of the "values to store" table: 0 in every new context.
  static constexpr uint32_t kBatchState[] = {kBbAddrUdw, kBbAddr, kBbState, kSbbAddrUdw, kSbbAddr, kSbbState};
  for (uint32_t offset : kBatchState) put(offset, 0);
  put(kCtxTimestamp, p.timestamp);
  if (device_.platform == Gen8Platform::Broadwell) {
    for (uint32_t n = 1; n < 4; ++n) {   // a 4-level context uses PDP0 only
      put(kPdp0Low + 8 * n, 0);
      put(kPdp0Low + 8 * n + 4, 0);
    }
  }
  if (p.engine == Gen8Engine::Rcs) {
    put(kBbPerCtxPtr, 0);   // no per-context batch on Gen8
    put(kPowerClock, p.power_clock_state);
    put(kIndirectCtx, p.wa_batch_ggtt != 0 ? static_cast<uint32_t>(p.wa_batch_ggtt) | (p.wa_batch_bytes / 64) : 0u);
    put(kIndirectCtxOffset, hw::kIndirectCtxOffsetGen8 << 6);
  }
}

MemStatus IntelGen8ContextImage::create(const Gen8ContextParams& p, ArrayView<uint32_t> image) {
  intel_mem::ContextSetup setup;
  MemStatus s = setup_of(p, &setup);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if ((s = logical_.create(setup, image)) != MemStatus::Ok) [[unlikely]] return s;
  write_common(p);
  mi_mode_slot_ = -1;
  bb_offset_slot_ = -1;
  driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(logical_.register_state())));
  return MemStatus::Ok;
}

MemStatus IntelGen8ContextImage::create_from_default(const Gen8ContextParams& p, ArrayView<uint32_t> image, ConstByteView default_image) {
  intel_mem::ContextSetup setup;
  MemStatus s = setup_of(p, &setup);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if ((s = logical_.create_from_golden(setup, image, default_image)) != MemStatus::Ok) [[unlikely]] return s;
  write_common(p);
  mi_mode_slot_ = -1;
  bb_offset_slot_ = -1;
  ArrayView<uint32_t> state = logical_.register_state();
  if (p.engine == Gen8Engine::Rcs) {
    const uint32_t base = gen8_engine_info(p.engine).base;
    const ArrayView<const uint32_t> view(state);
    mi_mode_slot_ = find_value_slot(view, base + kMiMode, kGen8MiModeRegDword);
    bb_offset_slot_ = find_value_slot(view, base + kBbOffset, kGen8BbOffsetRegDword);
    if (mi_mode_slot_ > 0) {
      // The saved value with STOP_RING cleared and its mask bit set (the copy step above may have written the slot already: take the
      // value from the default image itself).
      const uint32_t saved = dword_at(default_image, static_cast<uint32_t>(mi_mode_slot_));
      state[static_cast<uint32_t>(mi_mode_slot_)] = (saved & ~kStopRing) | kStopRingMask;
    }
    if (bb_offset_slot_ > 0) state[static_cast<uint32_t>(bb_offset_slot_)] = 0;
  }
  driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(state)));
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen8
