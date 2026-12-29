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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Xtensa.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pmc.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_nv50 {

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kCodeRegion = 12, kDmaRegion = 15;   // 8.3 steps 5 and 7

}  // namespace

const char* nv50_xtensa_state_name(Nv50XtensaState state) {
  switch (state) {
    case Nv50XtensaState::Absent: return "absent";
    case Nv50XtensaState::NoFirmware: return "no firmware";
    case Nv50XtensaState::Failed: return "failed";
    case Nv50XtensaState::Loaded: return "loaded";
    case Nv50XtensaState::Running: return "running";
    case Nv50XtensaState::Hung: return "hung";
  }
  return "?";
}

uint32_t nv50_xtensa_base(Nv50Engine engine) {
  return engine == Nv50Engine::Pvp ? 0x00f000u : engine == Nv50Engine::Pbsp ? 0x103000u : 0u;
}

StringView nv50_xtensa_firmware_name(Nv50Engine engine) {
  if (engine == Nv50Engine::Pvp) return StringView("nouveau/nv84_xuc00f");
  if (engine == Nv50Engine::Pbsp) return StringView("nouveau/nv84_xuc103");
  return StringView();
}

int Nv50Xtensas::index_of(Nv50Engine engine) {
  for (uint32_t i = 0; i < kNv50XtensaCount; ++i) {
    if (kNv50XtensaEngines[i] == engine) return static_cast<int>(i);
  }
  return -1;
}

Nv50XtensaState Nv50Xtensas::state(Nv50Engine engine) const {
  const int i = index_of(engine);
  return i < 0 ? Nv50XtensaState::Absent : states_[i];
}

Nv50EngineSet Nv50Xtensas::loaded() const {
  Nv50EngineSet set = 0;
  for (uint32_t i = 0; i < kNv50XtensaCount; ++i) {
    if (images_[i].valid()) set |= nv50_engine_bit(kNv50XtensaEngines[i]);
  }
  return set;
}

Nv50EngineSet Nv50Xtensas::start(Nv50EngineSet present, driver::IFirmwareSource* source) {
  Nv50EngineSet started = 0;
  for (uint32_t i = 0; i < kNv50XtensaCount; ++i) {
    const Nv50Engine engine = kNv50XtensaEngines[i];
    if (images_[i].valid()) continue;   // already loaded
    states_[i] = Nv50XtensaState::Absent;
    if (!nv50_has(present, engine)) continue;
    states_[i] = start_one(engine, source, static_cast<int>(i));
    if (states_[i] == Nv50XtensaState::Loaded) started |= nv50_engine_bit(engine);
  }
  return started;
}

Nv50XtensaState Nv50Xtensas::start_one(Nv50Engine engine, driver::IFirmwareSource* source, int index) {
  // Step 1: the image first, so that an engine without one is never written to.
  if (source == nullptr) return Nv50XtensaState::NoFirmware;   // (no file system yet: an ordinary outcome)
  ByteBuffer image(allocator_);
  if (!source->read(nv50_xtensa_firmware_name(engine), image)) return Nv50XtensaState::NoFirmware;
  if (image.size() == 0 || image.size() > kNv50XtensaImageBytes) [[unlikely]] return Nv50XtensaState::Failed;
  const Optional<Nv50Object> buffer = instmem_.allocate(kNv50XtensaImageBytes, kNv50XtensaImageAlign);
  if (!buffer.has_value()) [[unlikely]] return Nv50XtensaState::Failed;
  Nv50Object object = buffer.value();
  ByteView view = object.view;
  if (view.size() < kNv50XtensaImageBytes || (object.address & (kNv50XtensaImageAlign - 1)) != 0) [[unlikely]] {
    (void)instmem_.release(object);
    return Nv50XtensaState::Failed;
  }
  (void)view.first(image.size()).copy_from(image.view());
  view.subview(image.size(), kNv50XtensaImageBytes - image.size()).fill(0);
  // The image must be in VRAM before the core fetches from it.
  if (instmem_.flush() != nv_memfifo::NvMemFifoWait::Ok) [[unlikely]] {
    (void)instmem_.release(object);
    return Nv50XtensaState::Failed;
  }
  images_[index] = object;

  const uint32_t base = nv50_xtensa_base(engine);
  const bool vp = engine == Nv50Engine::Pvp;
  // Step 2 (undocumented words, written as nvkm does).
  bar0_.write32(base + xt::kUnknownD10, 0x1fffffff);
  bar0_.write32(base + xt::kUnknownD08, 0x0fffffff);
  // Step 3: clock gating.
  bar0_.write32(base + xt::kCg, vp ? xt::kCgVp : xt::kCgBsp);
  // Step 4.
  bar0_.write32(base + xt::kIntr, xt::kIntrAll);
  bar0_.write32(base + xt::kIntrEn, xt::kIntrAll);
  // Step 5: the code window over the whole buffer, physical VRAM.
  bar0_.write32(base + xt::region_base(kCodeRegion), static_cast<uint32_t>(object.address >> 8));
  bar0_.write32(base + xt::region_setup(kCodeRegion), xt::kRegionPhysicalVram);
  bar0_.write32(base + xt::region_limit(kCodeRegion), static_cast<uint32_t>(kNv50XtensaImageBytes >> 8));
  // Step 6: the firmware reads PMC.BOOT_0 here.
  bar0_.write32(base + xt::kScratchH2x, bar0_.read32(kBoot0));
  // Step 7.
  bar0_.write32(base + xt::region_setup(kDmaRegion), xt::kRegionDmaSlot15);
  bar0_.write32(base + xt::kIntr, xt::kIntrAll);
  bar0_.write32(base + xt::kIntrEn, xt::kIntrAll);
  return Nv50XtensaState::Loaded;
}

void Nv50Xtensas::stop_engine(Nv50Engine engine) {
  const int i = index_of(engine);
  if (i < 0 || !images_[i].valid()) return;
  // Step 9, only while PMC.ENABLE has the engine.
  const uint32_t bits = chip_.enable_bits(engine);
  const uint32_t enable = bar0_.read32(kPmcEnable);
  if (enable != kAllOnes && bits != 0 && (enable & bits) == bits) {
    const uint32_t base = nv50_xtensa_base(engine);
    bar0_.write32(base + xt::kIntrEn, 0);
    bar0_.write32(base + xt::kFifoCtrl, 0);
  }
  (void)instmem_.release(images_[i]);
  images_[i] = Nv50Object{};
  states_[i] = Nv50XtensaState::Absent;
}

void Nv50Xtensas::stop() {
  for (Nv50Engine engine : kNv50XtensaEngines) stop_engine(engine);
}

bool Nv50Xtensas::intr(Nv50Engine engine, Nv50XtensaInterrupt* out) {
  const int i = index_of(engine);
  if (i < 0 || !images_[i].valid()) return false;
  const uint32_t base = nv50_xtensa_base(engine);
  Nv50XtensaInterrupt r;
  r.channel = bar0_.read32(base + xt::kChannelCur);
  const uint32_t status_a = bar0_.read32(base + xt::kStatusA);
  const uint32_t status_b = bar0_.read32(base + xt::kStatusB);
  r.status = bar0_.read32(base + xt::kIntr);
  if (r.status == kAllOnes) [[unlikely]] return false;
  r.instance = uint64_t{r.channel & 0x3fffffffu} << 12;
  r.x2h = (r.status & xt::kIntrX2h) != 0;
  r.vm_fault = (r.status & xt::kIntrVmFault) != 0;
  r.watchdog = (r.status & xt::kIntrWatchdog) != 0;
  r.limit_fault = (r.status & xt::kIntrLimitFault) != 0;
  if (r.limit_fault) r.limit_address = bar0_.read32(base + xt::kLimitFaultAddr);
  if (r.watchdog) states_[i] = Nv50XtensaState::Hung;
  if (r.status != 0) {
    bar0_.write32(base + xt::kIntr, r.status);
    r.left = bar0_.read32(base + xt::kIntr);
  }
  // Step 8: the microcode has booted; open the method FIFO (FIFO_CTRL is ORed, as nvkm's mask does). nvkm checks this on every pass of
  // its handler, so the engine's PMC bit with INTR already clear also opens it.
  const bool booted = (status_a == xt::kBootedA) & (status_b == xt::kBootedB) & (r.channel != 0) & (r.left == 0);
  if (booted && states_[i] == Nv50XtensaState::Loaded) {
    const uint32_t ctrl = bar0_.read32(base + xt::kFifoCtrl);
    bar0_.write32(base + xt::kFifoCtrl, ctrl | (engine == Nv50Engine::Pvp ? xt::kFifoCtrlVp : xt::kFifoCtrlBsp));
    states_[i] = Nv50XtensaState::Running;
    r.fifo_opened = true;
  }
  if (r.status == 0 && !r.fifo_opened) return false;
  if (out) *out = r;
  return true;
}

}  // namespace hardware::nv_nv50
