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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Falcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pmc.hpp"

namespace hardware::nv_nv50 {

namespace fc = nv_falcon;
using FS = fc::NvFalconStatus;

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kIrqMethodError = 0x40, kIrqHalted = 0x10;   // 13.5 steps 3 and 4
constexpr uint64_t kBootstrapAlign = 256;                        // 8.2 step 4

fc::NvFalconEngine falcon_engine(Nv50Engine engine) {
  switch (engine) {
    case Nv50Engine::Msvld: return fc::NvFalconEngine::Msvld;
    case Nv50Engine::Mspdec: return fc::NvFalconEngine::Mspdec;
    case Nv50Engine::Msppp: return fc::NvFalconEngine::Msppp;
    case Nv50Engine::Sec: return fc::NvFalconEngine::Sec;
    default: return fc::NvFalconEngine::Ce;
  }
}

}  // namespace

const char* nv50_falcon_state_name(Nv50FalconState state) {
  switch (state) {
    case Nv50FalconState::Absent: return "absent";
    case Nv50FalconState::NoFirmware: return "no firmware";
    case Nv50FalconState::Failed: return "failed";
    case Nv50FalconState::Running: return "running";
    case Nv50FalconState::Halted: return "halted";
  }
  return "?";
}

uint32_t nv50_falcon_base(Nv50Engine engine) {
  switch (engine) {
    case Nv50Engine::Msvld: return 0x084000;
    case Nv50Engine::Mspdec: return 0x085000;
    case Nv50Engine::Msppp: return 0x086000;
    case Nv50Engine::Sec: return 0x087000;
    case Nv50Engine::Ce0: return 0x104000;
    default: return 0;
  }
}

int Nv50Falcons::index_of(Nv50Engine engine) {
  for (uint32_t i = 0; i < kNv50FalconCount; ++i) {
    if (kNv50FalconEngines[i] == engine) return static_cast<int>(i);
  }
  return -1;
}

Nv50FalconState Nv50Falcons::state(Nv50Engine engine) const {
  const int i = index_of(engine);
  return i < 0 ? Nv50FalconState::Absent : states_[i];
}

fc::NvFalconStatus Nv50Falcons::last_status(Nv50Engine engine) const {
  const int i = index_of(engine);
  return i < 0 ? FS::Unsupported : status_[i];
}

Nv50EngineSet Nv50Falcons::running() const {
  Nv50EngineSet set = 0;
  for (uint32_t i = 0; i < kNv50FalconCount; ++i) {
    if (states_[i] == Nv50FalconState::Running || states_[i] == Nv50FalconState::Halted) set |= nv50_engine_bit(kNv50FalconEngines[i]);
  }
  return set;
}

Nv50EngineSet Nv50Falcons::start(Nv50EngineSet present, const Nv50FalconFirmware& firmware) {
  Nv50EngineSet started = 0;
  for (uint32_t i = 0; i < kNv50FalconCount; ++i) {
    const Nv50Engine engine = kNv50FalconEngines[i];
    if (slots_[i]) continue;   // already running
    states_[i] = Nv50FalconState::Absent;
    status_[i] = FS::Unsupported;
    if (!nv50_has(present, engine)) continue;
    const FS status = start_one(engine, firmware, static_cast<int>(i));
    status_[i] = status;
    if (status == FS::Ok) {
      states_[i] = Nv50FalconState::Running;
      started |= nv50_engine_bit(engine);
      continue;
    }
    states_[i] = status == FS::NoFirmware ? Nv50FalconState::NoFirmware : Nv50FalconState::Failed;
    if (slots_[i]) {
      // Interrupts masked (init did that already when it got so far), the buffer freed.
      slots_[i]->falcon.disable_interrupts();
      if (slots_[i]->bootstrap.valid()) (void)instmem_.release(slots_[i]->bootstrap);
      slots_[i].reset();
    }
  }
  return started;
}

fc::NvFalconStatus Nv50Falcons::start_one(Nv50Engine engine, const Nv50FalconFirmware& firmware, int index) {
  fc::NvFalconChip fchip;
  if (!fc::nv_falcon_chip(chip_.chipset, &fchip)) [[unlikely]] return FS::Unsupported;
  fc::NvFalconEngineSpec spec;
  spec.enable_mask = chip_.enable_bits(engine);
  fc::NvFalconConfig config;
  FS status = fc::nv_falcon_config(fchip, falcon_engine(engine), spec, &config);
  if (status != FS::Ok) [[unlikely]] return status;
  if (config.base != nv50_falcon_base(engine)) [[unlikely]] return FS::Unsupported;   // the two documents must agree (8.2)

  // The images first: an engine without them is not touched at all.
  ByteBuffer code(allocator_), data(allocator_);
  ConstByteView code_view, data_view;
  bool self_bootstrap = false;
  if (engine == Nv50Engine::Sec || engine == Nv50Engine::Ce0) {
    code_view = engine == Nv50Engine::Sec ? firmware.sec_code : firmware.ce_code;
    data_view = engine == Nv50Engine::Sec ? firmware.sec_data : firmware.ce_data;
    if (code_view.empty()) return FS::NoFirmware;   // (an ordinary outcome: the owner has no such microcode)
  } else {
    fc::NvFalconLegacyImages images;
    status = fc::nv_falcon_legacy_read_firmware(firmware.source, chip_.chipset, config.base, code, data, &images);
    if (status != FS::Ok) return status;
    code_view = code.view();
    data_view = data.view();
    self_bootstrap = images.self_bootstrap;
  }

  slots_[index] = UniquePointer<Slot>::make(allocator_, bar0_, time_, config, fchip);
  if (!slots_[index]) [[unlikely]] return FS::OutOfMemory;
  Slot& slot = *slots_[index];
  // Steps 1-3.
  status = slot.legacy.init();
  if (status != FS::Ok) [[unlikely]] return status;
  // Step 4.
  status = self_bootstrap ? load_self_bootstrap(slot, code_view) : slot.legacy.load(code_view, data_view);
  if (status != FS::Ok) [[unlikely]] return status;
  // Steps 5-6.
  return slot.legacy.start();
}

fc::NvFalconStatus Nv50Falcons::load_self_bootstrap(Slot& slot, ConstByteView image) {
  if (image.empty()) [[unlikely]] return FS::BadImage;
  const uint64_t bytes = (image.size() + kBootstrapAlign - 1) & ~(kBootstrapAlign - 1);
  if (bytes < image.size()) [[unlikely]] return FS::BadImage;
  const Optional<Nv50Object> buffer = instmem_.allocate(bytes, kBootstrapAlign);
  if (!buffer.has_value()) [[unlikely]] return FS::OutOfMemory;
  slot.bootstrap = buffer.value();
  ByteView view = slot.bootstrap.view;
  if (view.size() < bytes) [[unlikely]] return FS::OutOfMemory;
  (void)view.first(image.size()).copy_from(image);
  view.subview(image.size(), bytes - image.size()).fill(0);
  // The image must be in VRAM before the falcon's DMA reads it.
  if (instmem_.flush() != nv_memfifo::NvMemFifoWait::Ok) [[unlikely]] return FS::Timeout;
  return slot.legacy.load_self_bootstrap(slot.bootstrap.address);
}

void Nv50Falcons::stop_engine(Nv50Engine engine) {
  const int i = index_of(engine);
  if (i < 0 || !slots_[i]) return;
  // 8.2 step 7, only while PMC.ENABLE has the engine (a falcon in reset does not answer).
  const uint32_t bits = chip_.enable_bits(engine);
  const uint32_t enable = bar0_.read32(kPmcEnable);
  if (enable != kAllOnes && bits != 0 && (enable & bits) == bits) slots_[i]->legacy.stop();
  if (slots_[i]->bootstrap.valid()) (void)instmem_.release(slots_[i]->bootstrap);
  slots_[i].reset();
  states_[i] = Nv50FalconState::Absent;
}

void Nv50Falcons::stop() {
  for (Nv50Engine engine : kNv50FalconEngines) stop_engine(engine);
}

bool Nv50Falcons::intr(Nv50Engine engine, Nv50FalconInterrupt* out) {
  const int i = index_of(engine);
  if (i < 0 || !slots_[i]) return false;
  Slot& slot = *slots_[i];
  Nv50FalconInterrupt r;
  // Step 1 (interrupt_pending reads 0 for an all-ones or priv-error register).
  r.pending = slot.falcon.interrupt_pending();
  if (r.pending == 0) return false;
  // Step 2.
  r.instance = uint64_t{fc::reg::kCurctx_Inst.take(slot.falcon.read(fc::reg::kCurctx))} << 12;
  uint32_t left = r.pending;
  // Step 3: the dispatch error of SEC and CE (decoded and acknowledged by the Falcon unit); the video engines' microcode reports its
  // method errors in a form the document does not give, so their bit is only acknowledged.
  if (left & kIrqMethodError) {
    r.method_error = true;
    if (engine == Nv50Engine::Sec || engine == Nv50Engine::Ce0) {
      if (!slot.legacy.take_dispatch_error(&r.dispatch)) slot.falcon.clear_interrupts(kIrqMethodError);
    } else {
      slot.falcon.clear_interrupts(kIrqMethodError);
    }
    left &= ~kIrqMethodError;
  }
  // Step 4.
  if (left & kIrqHalted) {
    r.halted = true;
    states_[i] = Nv50FalconState::Halted;
    slot.falcon.clear_interrupts(kIrqHalted);
    left &= ~kIrqHalted;
  }
  // Step 5.
  if (left != 0) {
    r.other = left;
    slot.falcon.clear_interrupts(left);
  }
  if (out) *out = r;
  return true;
}

}  // namespace hardware::nv_nv50
