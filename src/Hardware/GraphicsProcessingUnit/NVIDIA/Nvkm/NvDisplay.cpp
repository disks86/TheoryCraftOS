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

// The sequences follow nouveau (MIT license): nvkm/engine/disp/nv50.c, gf119.c, gv100.c, tu102.c, ga102.c (the *_disp_init and *_core_init/fini
// functions), nvkm/core/ramht.c, nvkm/engine/dma/user*.c and dispnv50/core*.c / wndwc37e.c (the update and surface methods), compared with the
// nouveau module of Linux 7.2. All numbers are in NvDisplayHw.hpp.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplayHw.hpp"

namespace hardware {
namespace nv {

using namespace disp_hw;

namespace {

// The one place the display code turns bytes of GPU-visible memory into 32-bit words. Memory the GPU writes (notifiers) or reads (push
// buffers, RAMHT, context DMAs) has to be read and written with single aligned 32-bit accesses that the compiler neither merges nor drops:
// the offset is checked against the view and to be a multiple of 4, the view itself starts aligned (INvMemory gives at least 256-byte
// alignment), so the cast is to an aligned uint32_t inside the view; volatile keeps each access.
bool store32(ByteView memory, uint64_t offset, uint32_t value) {
  ByteView word;
  if ((offset & 3) || !memory.try_subview(offset, 4, &word) || (reinterpret_cast<uint64_t>(word.data()) & 3)) return false;
  *reinterpret_cast<volatile uint32_t*>(word.data()) = value;   // little endian, as the GPU reads it (x86 and the hosts tested are LE)
  return true;
}
bool load32(ByteView memory, uint64_t offset, uint32_t* value) {
  ByteView word;
  if ((offset & 3) || !memory.try_subview(offset, 4, &word) || (reinterpret_cast<uint64_t>(word.data()) & 3)) return false;
  *value = *reinterpret_cast<volatile const uint32_t*>(word.data());
  return true;
}

constexpr uint32_t kProbePattern = 0x5ac3a53c;
constexpr uint32_t kLatchPolls = 50;       // ms: the armed state follows the notifier within a frame
constexpr uint32_t kScanPolls = 5000;      // 5000 * 10 us: three frames at 60 Hz

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

}  // namespace

DisplayClass display_class(const Chip& chip) {
  switch (chip.family) {
    case Family::Tesla: return DisplayClass::Nv50;
    // GF100..GF110 kept the Tesla display (nouveau: gt215_disp_new); GF117 and GF119 brought the 907d one.
    case Family::Fermi: return (chip.chipset == 0xd7 || chip.chipset == 0xd9) ? DisplayClass::Gf119 : DisplayClass::Nv50;
    case Family::Kepler:
    case Family::Maxwell:
    case Family::Pascal: return DisplayClass::Gf119;
    case Family::Volta: return DisplayClass::Gv100;
    case Family::Turing: return DisplayClass::Tu102;
    // GA102..GA107: nouveau drives their display without GSP (ga102_disp). GA100 has none.
    case Family::Ampere: return chip.chipset == 0x170 ? DisplayClass::Gsp : DisplayClass::Ga102;
    case Family::Hopper:
    case Family::Ada:
    case Family::Blackwell: return DisplayClass::Gsp;
    default: return DisplayClass::None;
  }
}

const char* display_class_name(DisplayClass display_class) {
  switch (display_class) {
    case DisplayClass::Nv50: return "NV50 (507d)";
    case DisplayClass::Gf119: return "GF119 (907d)";
    case DisplayClass::Gv100: return "GV100 (c37d)";
    case DisplayClass::Tu102: return "TU102 (c57d)";
    case DisplayClass::Ga102: return "GA102 (c67d)";
    case DisplayClass::Gsp: return "GSP-managed";
    default: return "none";
  }
}

const char* display_status_text(DisplayStatus status) {
  switch (status) {
    case DisplayStatus::Ok: return "ok";
    case DisplayStatus::NotNative: return "the display engine of this chip is not programmed natively";
    case DisplayStatus::NeedsGsp: return "the display of Ada and later chips runs through the GSP firmware";
    case DisplayStatus::NoHeads: return "the display reports no heads";
    case DisplayStatus::NoMemory: return "no video memory for the display engine";
    case DisplayStatus::OwnershipTimeout: return "the VBIOS did not hand the display over";
    case DisplayStatus::ChannelTimeout: return "a display channel did not come up";
    case DisplayStatus::PushTimeout: return "the display engine did not fetch its push buffer";
    case DisplayStatus::NotifierTimeout: return "the display engine did not complete the update";
    case DisplayStatus::NotLatched: return "the display engine did not take the new state";
    case DisplayStatus::NoFirmwareSurface: return "no head shows the firmware's framebuffer";
    case DisplayStatus::UnsupportedSurface: return "the surface is not linear 32-bit or out of range";
    case DisplayStatus::BadArgument: return "bad argument";
    case DisplayStatus::NotClaimed: return "the display has not been taken over";
    case DisplayStatus::VramNotLinear: return "the CPU's window on video memory does not show the address the display engine uses";
    case DisplayStatus::NotScanning: return "the head does not scan out";
    case DisplayStatus::NotImplemented: return "not implemented for this display generation";
    case DisplayStatus::LinkTraining: return "DisplayPort link training failed";
    case DisplayStatus::NoOutput: return "the output cannot be routed to a head";
  }
  return "?";
}

bool ScanoutSurface::linear_32bpp() const { return pitch_linear && (format == kFormatA8R8G8B8 || format == kFormatX8R8G8B8); }

// ---------------------------------------------------------------------------------------------------------------------------------------
// MethodList
// ---------------------------------------------------------------------------------------------------------------------------------------
bool MethodList::add(uint32_t method, uint32_t value) {
  if (count_ >= kCapacity || (method & 3) || method > 0xfffc) {
    overflow_ = true;
    return false;
  }
  method_[count_] = method;
  value_[count_] = value;
  ++count_;
  return true;
}

uint32_t MethodList::push_words() const {
  uint32_t words = 0;
  for (uint32_t i = 0; i < count_; ++i) {
    const bool continues = i > 0 && method_[i] == method_[i - 1] + 4;
    words += continues ? 1 : 2;
  }
  return words;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// NvDisplayEngine
// ---------------------------------------------------------------------------------------------------------------------------------------
NvDisplayEngine::NvDisplayEngine(INvRegisters& registers, INvMemory& memory, const Chip& chip, DisplayTimeouts timeouts)
    : r_(registers), memory_(memory), chip_(chip), timeouts_(timeouts) {}

NvDisplayEngine::~NvDisplayEngine() {
  shutdown();
  if (instance_.valid() && !keep_instance_) memory_.release(instance_);
  if (notifier_.valid()) memory_.release(notifier_);
}

uint32_t NvDisplayEngine::vram_handle() { return kHandleVram; }

DisplayStatus NvDisplayEngine::fail(DisplayStatus status, const char* why) {
  reason_ = why ? why : display_status_text(status);
  return status;
}

bool NvDisplayEngine::wait_register(uint32_t offset, uint32_t mask, uint32_t value) {
  for (uint32_t i = 0; i < timeouts_.attempts; ++i) {
    if ((r_.read32(offset) & mask) == value) return true;
    r_.delay_us(timeouts_.poll_us);
  }
  return false;
}

// nv50_dmac_kick: CPU writes that went through a BAR are in VRAM before the engine is told to read them.
void NvDisplayEngine::flush_vram(const GpuMemory& memory) {
  memory_.flush(memory);
  if (memory.target != MemoryTarget::Vram) return;
  r_.write32(kVramFlush, 1);
  (void)wait_register(kVramFlush, kVramFlushBusy, 0);     // (nouveau goes on after a timeout as well)
}

uint32_t NvDisplayEngine::usable_push_words() const { return pre_volta() ? kPushUsableWordsEvo : kPushUsableWordsGv100; }

uint32_t NvDisplayEngine::pramin_read32(uint64_t vram_address) {
  const uint32_t before = r_.read32(kPraminBase);
  r_.write32(kPraminBase, static_cast<uint32_t>(vram_address >> 20) << 4);
  const uint32_t value = r_.read32(kPramin + static_cast<uint32_t>(vram_address & (kPraminBytes - 1)));
  r_.write32(kPraminBase, before);
  return value;
}

bool NvDisplayEngine::vram_reaches(const GpuMemory& memory) {
  if (!memory.valid() || memory.target != MemoryTarget::Vram) return true;
  const uint64_t visible = memory.cpu.size() & ~uint64_t{3};
  if (visible < 4 || (memory.gpu_address >> 40) != 0) [[unlikely]] return false;
  const uint64_t offsets[2] = {0, visible - 4};
  bool same = true;
  for (const uint64_t offset : offsets) {
    uint32_t before = 0;
    if (!load32(memory.cpu, offset, &before)) [[unlikely]] return false;
    // Two values, so that a word that happens to hold one of them does not pass; different ones at both ends.
    const uint32_t patterns[2] = {kProbePattern ^ static_cast<uint32_t>(offset), ~kProbePattern ^ static_cast<uint32_t>(offset)};
    for (const uint32_t pattern : patterns) {
      (void)store32(memory.cpu, offset, pattern);
      flush_vram(memory);
      same = same && pramin_read32(memory.gpu_address + offset) == pattern;
    }
    (void)store32(memory.cpu, offset, before);
  }
  flush_vram(memory);
  return same;
}

bool NvDisplayEngine::head_scanning(uint32_t head) {
  const uint32_t at = (pre_volta() ? kNv50HeadRgLine : kGv100HeadRgLine) + head * kHeadRgStride;
  const uint32_t first = r_.read32(at) & 0xffff;
  for (uint32_t i = 0; i < kScanPolls; ++i) {
    if ((r_.read32(at) & 0xffff) != first) return true;
    r_.delay_us(10);
  }
  return false;
}

// An UPDATE arms the whole assembly state of its channel. nouveau fills all of it in after taking the display; the takeover only sends the
// surface, so whatever else the assembly state holds has to be what is armed already. The context DMA handles the firmware set are the other
// trap: they name objects of the VBIOS's RAMHT, which is gone.
const char* NvDisplayEngine::takeover_blocker(uint32_t heads) {
  static constexpr const char* kChanged = "the display channel does not hold the firmware's mode any more";
  static constexpr const char* kLut = "the firmware's picture goes through a colour table or has a cursor";
  static constexpr const char* kOtherHead = "another head shows something else";
  if (!claimed_) return "the display has not been taken over";
  if (class_ == DisplayClass::Nv50) {
    const auto differs = [this](uint32_t reg) { return r_.read32(reg) != r_.read32(reg + kNv50ArmedDelta); };
    static constexpr uint32_t kHeadState[] = {kNv50StateRasterSize, kNv50StateSyncEnd,   kNv50StateBlankEnd, kNv50StateBlankStart, kNv50StateVertBlank2,
                                              kNv50StatePixelClock, kNv50StateSizeIn,    kNv50StateSizeOut,  kNv50StateSizeOutMin, kNv50StateLut,
                                              kNv50StateCursor};
    for (uint32_t h = 0; h < heads_; ++h) {
      const uint32_t b = h * kNv50HeadStateStride;
      for (const uint32_t reg : kHeadState)
        if (differs(reg + b)) [[unlikely]] return kChanged;
      if ((r_.read32(kNv50StateLut + b + kNv50ArmedDelta) | r_.read32(kNv50StateCursor + b + kNv50ArmedDelta)) & m907d::kLutCursorEnable) [[unlikely]] return kLut;
      ScanoutSurface other;
      if (!(heads & (1u << h)) && armed_surface(h, &other) && other.context_dma != 0) [[unlikely]] return kOtherHead;
    }
    const uint32_t sor = chip_.chipset < 0x94 || chip_.chipset == 0xa0 ? kNv50StateSor : kG94StateSor;
    for (uint32_t i = 0; i < 4; ++i)
      if ((sor_mask_ & (1u << i)) && differs(sor + i * kNv50StateOrStride)) [[unlikely]] return kChanged;
    for (uint32_t i = 0; i < kNv50Dacs; ++i)
      if (differs(kNv50StateDac + i * kNv50StateOrStride) || differs(kNv50StatePior + i * kNv50StateOrStride)) [[unlikely]] return kChanged;
    return nullptr;
  }
  if (class_ == DisplayClass::Gf119) {
    const auto differs = [this](uint32_t method) { return r_.read32(kGf119Assembly + method) != r_.read32(kGf119Armed + method); };
    static constexpr uint32_t kHeadState[] = {m907d::kHeadOutputResource, m907d::kHeadControl,        m907d::kHeadRasterSize,       m907d::kHeadSyncEnd,
                                              m907d::kHeadBlankEnd,       m907d::kHeadBlankStart,     m907d::kHeadVertBlank2,       m907d::kHeadLut,
                                              m907d::kHeadPixelClock,     m907d::kHeadPixelClockConfig, m907d::kHeadPixelClockMax,  m907d::kHeadCursor,
                                              m907d::kHeadViewportPointOut, m907d::kHeadViewportSizeIn, m907d::kHeadViewportSizeOut, m907d::kHeadViewportSizeOut + 4,
                                              m907d::kHeadViewportSizeOut + 8};
    for (uint32_t h = 0; h < kMaxHeads; ++h) {
      if (!(head_mask_ & (1u << h))) continue;
      const uint32_t b = h * m907d::kHeadStride;
      for (const uint32_t method : kHeadState)
        if (differs(method + b)) [[unlikely]] return kChanged;
      if ((armed(m907d::kHeadLut + b) | armed(m907d::kHeadCursor + b)) & m907d::kLutCursorEnable) [[unlikely]] return kLut;
      ScanoutSurface other;
      if (!(heads & (1u << h)) && armed_surface(h, &other) && other.context_dma != 0) [[unlikely]] return kOtherHead;
    }
    for (uint32_t i = 0; i < kMaxSors; ++i)
      if ((sor_mask_ & (1u << i)) && differs(m907d::kSorControl + i * m907d::kSorStride)) [[unlikely]] return kChanged;
    for (uint32_t i = 0; i < 4; ++i)
      if (differs(m907d::kDacControl + i * m907d::kDacStride)) [[unlikely]] return kChanged;
    return nullptr;
  }
  // Volta and later: only the window's UPDATE is sent. From SET_SIZE to SET_PRESENT_CONTROL, less what surface_methods() sends itself.
  const uint32_t w = window_.window * kWindowUserStride;
  for (uint32_t method = mc37e::kSize; method <= mc37e::kPresentControl; method += 4) {
    const bool sent = (method >= mc37e::kSize && method <= mc37e::kPlanarStorage) || method == mc37e::kIso || method == mc37e::kOffset || method == mc37e::kPointIn ||
                      method == mc37e::kSizeIn || method == mc37e::kSizeOut;
    if (!sent && r_.read32(kGv100WindowAssembly + w + method) != r_.read32(kGv100WindowArmed + w + method)) [[unlikely]] return kChanged;
  }
  const uint32_t ilut = class_ == DisplayClass::Gv100 ? mc37e::kContextDmaIlutC37e : mc37e::kContextDmaIlutC57e;
  if (window_armed(window_.window, ilut) != 0) [[unlikely]] return kLut;
  if (window_armed(window_.window, mc37e::kContextDmaSemaphore) != 0) [[unlikely]] return "the firmware's window waits for a semaphore";
  return nullptr;
}

// Whether a window's surface is linear. c67e's SET_STORAGE does not say (its context DMA does): the one this driver made is.
bool NvDisplayEngine::storage_linear(uint32_t storage, uint32_t context_dma) const {
  return class_ == DisplayClass::Ga102 ? context_dma == kHandleVram : (storage & mc37e::kStorageLayoutPitch) != 0;
}

DisplayStatus NvDisplayEngine::probe() {
  class_ = nv::display_class(chip_);
  probed_ = false;
  if (class_ == DisplayClass::Gsp) return fail(DisplayStatus::NeedsGsp, nullptr);
  // (Chip::display_native covers Tesla..Turing, the chips whose boot display is taken over; GA102's display is driven only from scratch.)
  if (class_ == DisplayClass::None || (class_ != DisplayClass::Ga102 && !chip_.display_native)) [[unlikely]] return fail(DisplayStatus::NotNative, nullptr);
  switch (class_) {
    case DisplayClass::Nv50: {
      heads_ = kNv50Heads;
      head_mask_ = (1u << kNv50Heads) - 1;
      const uint32_t present = r_.read32(kNv50SorPresent);
      if (present == 0xffffffffu) [[unlikely]] return fail(DisplayStatus::NoHeads, "the display engine does not answer");
      // nv50_sor_cnt (two SORs: before G94, and GT200) / g94_sor_cnt
      sor_mask_ = (present >> 24) & (chip_.chipset < 0x94 || chip_.chipset == 0xa0 ? 0x3 : 0xf);
      if (sor_mask_ == 0) sor_mask_ = 0x3;     // NV50 itself has two SORs and may not report them
      break;
    }
    case DisplayClass::Gf119: {
      const uint32_t count = r_.read32(kGf119HeadCount), present = r_.read32(kGf119Present);
      if (count == 0xffffffffu || present == 0xffffffffu) [[unlikely]] return fail(DisplayStatus::NoHeads, "the display engine does not answer");
      heads_ = count & 0xf;
      head_mask_ = present & 0xf;
      sor_mask_ = (present >> 8) & 0xff;
      break;
    }
    case DisplayClass::Gv100:
    case DisplayClass::Tu102:
    case DisplayClass::Ga102: {
      const uint32_t counts = r_.read32(kGv100Counts), present = r_.read32(kGv100Present);
      if (counts == 0xffffffffu || present == 0xffffffffu) [[unlikely]] return fail(DisplayStatus::NoHeads, "the display engine does not answer");
      heads_ = counts & 0xf;
      head_mask_ = present & 0xff;
      sor_mask_ = (present >> 8) & 0xff;
      windows_ = (counts >> 20) & 0x3f;
      window_mask_ = r_.read32(kGv100WindowsPresent);
      break;
    }
    default: break;
  }
  if (heads_ > kMaxHeads) heads_ = kMaxHeads;
  head_mask_ &= (1u << kMaxHeads) - 1;
  if (heads_ == 0 || head_mask_ == 0) [[unlikely]] return fail(DisplayStatus::NoHeads, nullptr);
  probed_ = true;
  reason_ = "probed";
  return DisplayStatus::Ok;
}

uint32_t NvDisplayEngine::armed(uint32_t method) const {
  return r_.read32((class_ == DisplayClass::Gf119 ? kGf119Armed : kGv100Armed) + method);
}

uint32_t NvDisplayEngine::window_armed(uint32_t window, uint32_t method) const {
  return r_.read32(kGv100WindowArmed + window * kWindowUserStride + method);
}

bool NvDisplayEngine::armed_surface(uint32_t head, ScanoutSurface* out, uint32_t* window) {
  if (!probed_ || !out || head >= kMaxHeads || !(head_mask_ & (1u << head))) return false;
  ScanoutSurface s;
  switch (class_) {
    case DisplayClass::Nv50: {
      const uint32_t h = head * kNv50HeadStateStride + kNv50ArmedDelta;
      s.offset = uint64_t{r_.read32(kNv50StateOffset + h)} << 8;
      const uint32_t size = r_.read32(kNv50StateSize + h), storage = r_.read32(kNv50StateStorage + h);
      s.width = size & 0xffff;
      s.height = size >> 16;
      s.pitch_linear = storage & m507d::kStorageLayoutPitch;
      s.pitch_bytes = s.pitch_linear ? (storage & 0x3ff00) : 0;
      s.format = static_cast<uint8_t>(r_.read32(kNv50StateParams + h) >> 8);
      s.context_dma = r_.read32(kNv50StateIso + h);
      s.point_in = r_.read32(kNv50StatePointIn + h);
      break;
    }
    case DisplayClass::Gf119: {
      const uint32_t h = head * m907d::kHeadStride;
      s.offset = uint64_t{armed(m907d::kHeadOffset + h)} << 8;
      const uint32_t size = armed(m907d::kHeadSize + h), storage = armed(m907d::kHeadStorage + h);
      s.width = size & 0xffff;
      s.height = size >> 16;
      s.pitch_linear = storage & m907d::kStorageLayoutPitch;
      s.pitch_bytes = s.pitch_linear ? (storage & 0x3ff00) : 0;
      s.format = static_cast<uint8_t>(armed(m907d::kHeadParams + h) >> 8);
      s.context_dma = armed(m907d::kHeadIso + h);
      s.point_in = armed(m907d::kHeadPointIn + h);
      break;
    }
    case DisplayClass::Gv100:
    case DisplayClass::Tu102:
    case DisplayClass::Ga102: {
      bool found = false;
      for (uint32_t w = 0; w < kMaxWindows && !found; ++w) {
        if (!(window_mask_ & (1u << w))) continue;
        if ((armed(mc37d::kWindowControl + w * mc37d::kWindowStride) & mc37d::kWindowOwnerMask) != head) continue;
        ScanoutSurface t;
        const uint32_t size = window_armed(w, mc37e::kSize);
        t.width = size & 0xffff;
        t.height = size >> 16;
        if (t.width == 0 || t.height == 0) continue;
        t.offset = uint64_t{window_armed(w, mc37e::kOffset)} << 8;
        t.context_dma = window_armed(w, mc37e::kIso);
        t.pitch_linear = storage_linear(window_armed(w, mc37e::kStorage), t.context_dma);
        t.pitch_bytes = t.pitch_linear ? (window_armed(w, mc37e::kPlanarStorage) & mc37e::kPlanarPitchMask) * mc37e::kPlanarPitchUnit : 0;
        t.format = static_cast<uint8_t>(window_armed(w, mc37e::kParams) & mc37e::kFormatMask);
        t.point_in = window_armed(w, mc37e::kPointIn);
        t.size_in = window_armed(w, mc37e::kSizeIn);
        t.size_out = window_armed(w, mc37e::kSizeOut);
        s = t;
        if (window) *window = w;
        found = true;
      }
      if (!found) return false;
      break;
    }
    default: return false;
  }
  *out = s;
  return s.valid();
}

// The "inform EVO of the display capabilities" copies of *_disp_init.
void NvDisplayEngine::write_capabilities() {
  switch (class_) {
    case DisplayClass::Nv50:
      r_.write32(kNv50CapsMirror, r_.read32(kNv50Caps));
      for (uint32_t h = 0; h < heads_; ++h)
        for (uint32_t j = 0; j < 4; ++j) r_.write32(kNv50HeadCapsMirror + h * 0x10 + j * 4, r_.read32(kNv50HeadCaps + h * 0x800 + j * 4));
      for (uint32_t i = 0; i < kNv50Dacs; ++i) r_.write32(kNv50DacCapsMirror + i * 4, r_.read32(kNv50DacCaps + i * 0x800));
      for (uint32_t i = 0; i < kMaxSors; ++i)
        if (sor_mask_ & (1u << i)) r_.write32(kNv50SorCapsMirror + i * 4, r_.read32(kNv50SorCaps + i * kSorStride));
      for (uint32_t i = 0; i < kNv50Piors; ++i) r_.write32(kNv50PiorCapsMirror + i * 4, r_.read32(kNv50PiorCaps + i * 0x800));
      break;
    case DisplayClass::Gf119: {
      for (uint32_t h = 0; h < kMaxHeads; ++h) {
        if (!(head_mask_ & (1u << h))) continue;
        for (uint32_t j = 0; j < 3; ++j) r_.write32(kGf119HeadCapsMirror + h * 0x800 + j * 4, r_.read32(kGf119HeadCaps + h * 0x800 + j * 4));
      }
      const uint32_t dacs = (r_.read32(kGf119Present) >> 4) & 0xf;
      for (uint32_t i = 0; i < 4; ++i)
        if (dacs & (1u << i)) r_.write32(kGf119DacCapsMirror + i * 0x800, r_.read32(kGf119DacCaps + i * 0x800));
      for (uint32_t i = 0; i < kMaxSors; ++i)
        if (sor_mask_ & (1u << i)) r_.write32(kGf119SorCapsMirror + i * 0x800, r_.read32(kGf119SorCaps + i * kSorStride));
      break;
    }
    case DisplayClass::Gv100:
    case DisplayClass::Tu102:
    case DisplayClass::Ga102: {
      const bool turing = class_ == DisplayClass::Tu102 || class_ == DisplayClass::Ga102;   // (ga102_disp.init = tu102_disp_init)
      r_.write32(kGv100LockPinsMirror, turing ? kTu102LockPinsValue : r_.read32(kGv100LockPins));
      for (uint32_t i = 0; i < kMaxSors; ++i) {
        if (!(sor_mask_ & (1u << i))) continue;
        const uint32_t caps = r_.read32(kGf119SorCaps + i * kSorStride);
        r_.mask(kGv100CapsEnable, 0x100u << i, 0x100u << i);
        r_.write32(kGv100SorCapsMirror + i * 8, caps);
      }
      for (uint32_t h = 0; h < kMaxHeads; ++h) {
        if (!(head_mask_ & (1u << h))) continue;
        r_.write32(kGv100HeadRgMirror + h * 0x20, r_.read32(kGv100HeadRgCaps + h * 0x800));
        const uint32_t words = turing ? kTu102PostcompWords : kGv100PostcompWords;
        for (uint32_t j = 0; j < words; ++j) {
          const uint32_t from = (turing ? kTu102HeadPostcomp : kGv100HeadPostcomp) + h * 0x800 + j * 4;
          r_.write32((turing ? kTu102HeadPostcompMirror : kGv100HeadPostcompMirror) + h * 0x20 + j * 4, r_.read32(from));
        }
      }
      for (uint32_t w = 0; w < kMaxWindows; ++w) {
        if (!(window_mask_ & (1u << w))) continue;
        r_.mask(kGv100WindowCapsEnable, 1u << w, 1u << w);
        for (uint32_t j = 0; j < 6; ++j) {
          if (turing) r_.write32(kTu102WindowCapsMirror + w * 0x20 + j * 4, r_.read32(kTu102WindowCaps + w * 0x800 + j * 4));
          else r_.write32(kGv100WindowCapsMirror + w * 0x20 + j * 4, r_.read32(kGv100WindowCaps + w * 0x800 + j * 4));
        }
        if (turing) r_.mask(kTu102WindowCapsValid, kTu102WindowCapsValidBit, kTu102WindowCapsValidBit);
      }
      for (uint32_t i = 0; i < (turing ? 3u : 4u); ++i) r_.write32(kGv100IhubMirror + i * 4, r_.read32(kGv100Ihub + i * 4));
      r_.mask(kGv100Misc, 1, 1);
      break;
    }
    default: break;
  }
}

DisplayStatus NvDisplayEngine::take_from_vbios() {
  if (pre_volta()) {
    const uint32_t owner = class_ == DisplayClass::Nv50 ? kNv50VbiosOwner : kGf119VbiosOwner;
    if (!(r_.read32(owner) & kVbiosOwnerBit)) return DisplayStatus::Ok;
    r_.write32(owner, kVbiosOwnerBit);
    r_.mask(kVbiosHandshake, kHandshakeRequest, 0);
    if (!wait_register(kVbiosHandshake, kHandshakeBusy, 0)) return fail(DisplayStatus::OwnershipTimeout, nullptr);
    return DisplayStatus::Ok;
  }
  if (!(r_.read32(kGv100Handshake) & kHandshakeBusy)) return DisplayStatus::Ok;
  r_.mask(kGv100Handshake, kHandshakeRequest, 0);
  if (!wait_register(kGv100Handshake, kHandshakeBusy, 0)) return fail(DisplayStatus::OwnershipTimeout, nullptr);
  return DisplayStatus::Ok;
}

bool NvDisplayEngine::push_target(const GpuMemory& memory, uint32_t* target) const {
  switch (memory.target) {
    case MemoryTarget::Vram: *target = kPushTargetVram; return true;
    case MemoryTarget::SystemNoncoherent: *target = kPushTargetNoncoherent; return true;
    case MemoryTarget::SystemCoherent: *target = kPushTargetCoherent; return true;
  }
  return false;
}

// The RAMHT (nvkm_ramht_hash / nvkm_ramht_insert): the handle folded into the table's bits, the channel id mixed in, linear probing.
// 4 KiB (9 bits) before Volta, 8 KiB (10 bits) from Volta on.
bool NvDisplayEngine::ramht_insert(uint32_t chid, uint32_t handle, uint32_t object_offset) {
  const uint32_t entries = ramht_bytes() / 8;
  const uint32_t bits = pre_volta() ? kRamhtBits : kGv100RamhtBits;
  uint32_t hash = 0;
  for (uint32_t h = handle; h; h >>= bits) hash ^= h & (entries - 1);
  hash ^= chid << (bits - 4);
  hash &= entries - 1;
  uint32_t context = 0;
  switch (class_) {
    case DisplayClass::Nv50: context = (object_offset << kNv50RamhtShift) | (chid << 28) | chid; break;
    case DisplayClass::Gf119: context = (object_offset << kGf119RamhtShift) | (chid << 27) | 1; break;
    default: context = (object_offset << kGv100RamhtShift) | (chid << 25) | 0x40; break;
  }
  for (uint32_t i = 0; i < entries; ++i) {
    const uint32_t slot = (hash + i) & (entries - 1);
    uint32_t used = 0;
    if (!load32(instance_.cpu, slot * 8 + 4, &used)) return false;
    if (used != 0) continue;
    return store32(instance_.cpu, slot * 8, handle) && store32(instance_.cpu, slot * 8 + 4, context);
  }
  return false;
}

// A context DMA object in the instance memory (nv50_dmaobj_bind / gf119_dmaobj_bind / gv100_dmaobj_bind), for VRAM [start, limit].
bool NvDisplayEngine::add_context_dma(uint32_t chid, uint32_t handle, uint64_t start, uint64_t limit, bool scanout) {
  const uint64_t object = align_up(instance_used_, kCtxDmaAlign);
  if (object + kCtxDmaAlign > instance_.cpu.size() || object >= kInstanceBytes) return false;
  instance_used_ = static_cast<uint32_t>(object + kCtxDmaAlign);
  uint32_t words[6] = {};
  switch (class_) {
    case DisplayClass::Nv50:
      words[0] = scanout ? kNv50CtxDmaScanout : kNv50CtxDmaVram;
      words[1] = static_cast<uint32_t>(limit);
      words[2] = static_cast<uint32_t>(start);
      words[3] = static_cast<uint32_t>(limit >> 32) << 24 | static_cast<uint32_t>(start >> 32);
      // (GF100..GF110 have Tesla's display, but their own DMA objects: gf100_dmaobj)
      words[5] = chip_.family == Family::Tesla ? kNv50CtxDmaFlags5 : scanout ? kGf100CtxDmaScanoutFlags5 : kGf100CtxDmaFlags5;
      break;
    case DisplayClass::Gf119:
      words[0] = scanout ? kGf119CtxDmaScanout : kGf119CtxDmaVram;
      words[1] = static_cast<uint32_t>(start >> 8);
      words[2] = static_cast<uint32_t>(limit >> 8);
      break;
    default:
      words[0] = scanout ? kGv100CtxDmaScanout : kGv100CtxDmaVram;
      words[1] = static_cast<uint32_t>(start >> 8);
      words[2] = static_cast<uint32_t>(start >> 40);
      words[3] = static_cast<uint32_t>(limit >> 8);
      words[4] = static_cast<uint32_t>(limit >> 40);
      break;
  }
  for (uint32_t i = 0; i < 6; ++i)
    if (!store32(instance_.cpu, object + i * 4, words[i])) return false;
  return ramht_insert(chid, handle, static_cast<uint32_t>(object));
}

bool NvDisplayEngine::allocate_push(Channel& channel) {
  if (!channel.push.valid()) channel.push = memory_.allocate(MemoryTarget::Vram, kPushBytes, kPushBytes);
  if (!channel.push.valid()) channel.push = memory_.allocate(MemoryTarget::SystemCoherent, kPushBytes, kPushBytes);
  uint32_t target = 0;
  if (!channel.push.valid() || channel.push.cpu.size() < kPushBytes || !push_target(channel.push, &target) || (channel.push.gpu_address >> 40) != 0) [[unlikely]]
    return false;
  channel.push.cpu.fill(0);
  flush_vram(channel.push);
  return true;
}

// Only while the display engine does not know the addresses.
void NvDisplayEngine::release_memory() {
  GpuMemory* const all[] = {&instance_, &notifier_, &core_.push, &window_.push};
  for (GpuMemory* memory : all) {
    if (memory->valid()) memory_.release(*memory);
    *memory = GpuMemory();
  }
}

// Everything claim() needs, had and checked before the first register is written: a display that is not going to be driven is not taken.
DisplayStatus NvDisplayEngine::allocate_memory() {
  if (!instance_.valid()) instance_ = memory_.allocate(MemoryTarget::Vram, kInstanceBytes, kInstanceBytes);
  if (!notifier_.valid()) notifier_ = memory_.allocate(MemoryTarget::Vram, kNotifierBytes, kNotifierBytes);
  if (!instance_.valid() || !notifier_.valid() || instance_.cpu.size() < kInstanceBytes || notifier_.cpu.size() < kNotifierBytes ||
      (instance_.gpu_address & (kInstanceBytes - 1)) || (instance_.gpu_address >> 40) != 0) [[unlikely]]
    return fail(DisplayStatus::NoMemory, "no video memory for the display's instance memory or notifier");
  if (!allocate_push(core_) || (!pre_volta() && !allocate_push(window_))) [[unlikely]]
    return fail(DisplayStatus::NoMemory, "no memory for a display channel's push buffer");
  if (!vram_reaches(instance_) || !vram_reaches(notifier_) || !vram_reaches(core_.push) || !vram_reaches(window_.push)) [[unlikely]]
    return fail(DisplayStatus::VramNotLinear, nullptr);
  instance_.cpu.fill(0);
  notifier_.cpu.fill(0);
  instance_used_ = ramht_bytes();
  return DisplayStatus::Ok;
}

void NvDisplayEngine::setup_instance() {
  if (pre_volta()) {
    r_.write32(kInstance, static_cast<uint32_t>(instance_.gpu_address >> 8) | kInstanceEnableNv50);
  } else {
    r_.write32(kInstance, kGv100InstanceEnable | kPushTargetVram);
    r_.write32(kGv100InstanceAddress, static_cast<uint32_t>(instance_.gpu_address >> 16));
  }
}

DisplayStatus NvDisplayEngine::start_core() {
  uint32_t target = 0;
  if (!push_target(core_.push, &target)) [[unlikely]] return fail(DisplayStatus::NoMemory, nullptr);
  core_.chid = 0;
  core_.cursor = 0;
  if (!pre_volta()) return start_gv100_channel(core_, 0, kCoreUserGv100);
  const uint32_t push = target | static_cast<uint32_t>(core_.push.gpu_address >> 8);
  const bool nv50 = class_ == DisplayClass::Nv50;
  const bool gp102 = chip_.family == Family::Pascal && chip_.chipset >= 0x132;    // gp102_disp_core_init: GP102..GP108, not GP100
  const uint32_t ctrl = nv50 ? kNv50CoreCtrl : kGf119CoreCtrl;
  if (nv50) {   // "attempt to unstick channel from some unknown state"
    if ((r_.read32(ctrl) & 0x009f0000) == 0x00020000) r_.mask(ctrl, 0x00800000, 0x00800000);
    if ((r_.read32(ctrl) & 0x003f0000) == 0x00030000) r_.mask(ctrl, 0x00600000, 0x00600000);
  }
  r_.write32(nv50 ? kNv50CorePush : gp102 ? kGp102CorePush : kGf119CorePush, push);
  r_.write32(nv50 ? kNv50CorePush1 : gp102 ? kGp102CorePush1 : kGf119CorePush1, kCorePush1Value);
  r_.write32(nv50 ? kNv50CorePush2 : gp102 ? kGp102CorePush2 : kGf119CorePush2, nv50 ? kNv50CorePush2Value : kGf119CorePush2Value);
  r_.mask(ctrl, kCtrlPutEnable, kCtrlPutEnable);
  r_.write32(kCoreUserPre + kUserPut, 0);
  r_.write32(ctrl, kCtrlStartCore);
  core_.user = kCoreUserPre;
  core_.up = true;                 // (from here on it has to be stopped, also when it does not come up)
  if (!wait_register(ctrl, kCtrlBusy, 0)) [[unlikely]] {
    stop_channel(core_);
    return fail(DisplayStatus::ChannelTimeout, "the core channel did not start");
  }
  return DisplayStatus::Ok;
}

bool NvDisplayEngine::wait_gv100_idle(uint32_t chid) {
  if (chid == 0) return wait_register(kGv100CoreStatus, kGv100CoreStatusMask, kGv100CoreStatusIdle);
  return wait_register(kGv100WindowIdle + (chid - 1) * 4, kGv100WindowIdleMask, kGv100WindowIdleValue);
}

// gv100_disp_core_init, and gv100_disp_dmac_init for the windows and their immediate channels.
DisplayStatus NvDisplayEngine::start_gv100_channel(Channel& channel, uint32_t chid, uint32_t user) {
  uint32_t target = 0;
  if (!push_target(channel.push, &target)) [[unlikely]] return fail(DisplayStatus::NoMemory, nullptr);
  const uint32_t poff = chid * kGv100ChannelStride, ctrl = kGv100ChannelCtrl + chid * 4;
  channel.chid = chid;
  channel.user = user;
  channel.cursor = 0;
  r_.write32(kGv100PushLow + poff, target | static_cast<uint32_t>(channel.push.gpu_address >> 8));
  r_.write32(kGv100PushHigh + poff, 0);
  r_.write32(kGv100Push2 + poff, kGv100Push2Value);
  r_.write32(kGv100Push3 + poff, kGv100Push3Value);
  r_.mask(ctrl, kCtrlPutEnable, kCtrlPutEnable);
  r_.write32(user + kUserPut, 0);
  r_.write32(ctrl, kGv100CtrlStart);
  channel.up = true;
  if (!wait_gv100_idle(chid)) [[unlikely]] {
    stop_channel(channel);
    return fail(DisplayStatus::ChannelTimeout, chid == 0 ? "the core channel did not start" : "a window channel did not start");
  }
  return DisplayStatus::Ok;
}

DisplayStatus NvDisplayEngine::start_window(uint32_t window) {
  if (window >= kMaxWindows || !(window_mask_ & (1u << window))) [[unlikely]] return fail(DisplayStatus::BadArgument, "no such window");
  window_.window = window;
  return start_gv100_channel(window_, 1 + window, kWindowUserGv100 + window * kWindowUserStride);
}

// The window's immediate channel (gv100_disp_wimm: a DMA channel like the window's, without context DMAs: it names no memory).
DisplayStatus NvDisplayEngine::start_window_immediate() {
  if (wimm_.up) return DisplayStatus::Ok;
  if (pre_volta() || !window_.up) [[unlikely]] return fail(DisplayStatus::NotClaimed, "no window channel");
  if (!allocate_push(wimm_)) [[unlikely]] {
    if (wimm_.push.valid()) memory_.release(wimm_.push);
    wimm_.push = GpuMemory();
    return fail(DisplayStatus::NoMemory, "no memory for the window immediate channel's push buffer");
  }
  wimm_.window = window_.window;
  const uint32_t chid = kGv100WimmChid + window_.window;
  return start_gv100_channel(wimm_, chid, kWindowUserGv100 + (chid - 1) * kWindowUserStride);
}

DisplayStatus NvDisplayEngine::claim(uint32_t window) {
  if (!probed_) [[unlikely]] return fail(DisplayStatus::NotClaimed, "claim before probe");
  if (claimed_) return DisplayStatus::Ok;
  if (!pre_volta() && (window >= kMaxWindows || !(window_mask_ & (1u << window)))) [[unlikely]] return fail(DisplayStatus::BadArgument, "no such window");
  DisplayStatus s = allocate_memory();
  if (s != DisplayStatus::Ok) [[unlikely]] {
    release_memory();
    return s;
  }
  // The context DMAs: the notifier page and all of VRAM, for the core channel (and the window channel on Volta+).
  const uint64_t vram = memory_.vram_bytes() ? memory_.vram_bytes() : (uint64_t{1} << 40);
  const uint64_t ntfy_start = notifier_.gpu_address, ntfy_limit = notifier_.gpu_address + notifier_.bytes - 1;
  bool ok = add_context_dma(0, kHandleNotifier, ntfy_start, ntfy_limit, false) && add_context_dma(0, kHandleVram, 0, vram - 1, true);
  if (ok && !pre_volta())
    ok = add_context_dma(1 + window, kHandleNotifier, ntfy_start, ntfy_limit, false) && add_context_dma(1 + window, kHandleVram, 0, vram - 1, true);
  if (!ok) [[unlikely]] {
    release_memory();
    return fail(DisplayStatus::NoMemory, "the display's instance memory is full");
  }
  flush_vram(instance_);
  // nv50_disp_init and gf119_disp_init copy the capabilities before they take the display, gv100_disp_init and tu102_disp_init after.
  if (pre_volta()) write_capabilities();
  s = take_from_vbios();
  if (s != DisplayStatus::Ok) [[unlikely]] {
    release_memory();       // (the engine was not told about any of it yet)
    return s;
  }
  if (!pre_volta()) write_capabilities();
  setup_instance();
  // No interrupts: completion is polled (and the supervisor too, NvDisplayMode).
  if (class_ == DisplayClass::Nv50) {
    r_.write32(kNv50IntrEnable1, 0);
    r_.write32(kNv50IntrEnable0, 0);
  } else if (class_ == DisplayClass::Gf119) {
    r_.write32(kGf119IntrEnable0, 0);
    r_.write32(kGf119IntrEnableErr, 0);
    r_.write32(kGf119IntrEnableSuper, 0);
    for (uint32_t h = 0; h < kMaxHeads; ++h)
      if (head_mask_ & (1u << h)) r_.mask(kGf119UnderflowReport + h * 0x800, 0x111, 0x010);
  } else {
    // Recorded as nouveau has them, but none of them interrupts.
    r_.write32(kGv100CtrlDispMask, kGv100CtrlDispEvents);
    r_.write32(kGv100CtrlDispEnable, 0);
    r_.write32(kGv100ExcOtherMask, head_mask_ << 16 | 1);
    r_.write32(kGv100ExcOtherEnable, 0);
    r_.write32(kGv100ExcWimmMask, window_mask_);
    r_.write32(kGv100ExcWimmEnable, 0);
    r_.write32(kGv100ExcWindowMask, window_mask_);
    r_.write32(kGv100ExcWindowEnable, 0);
    for (uint32_t h = 0; h < kMaxHeads; ++h) {
      if (!(head_mask_ & (1u << h))) continue;
      r_.write32(kGv100HeadTimingMask + h * 4, kGv100HeadTimingEvents);
      r_.write32(kGv100HeadTimingEnable + h * 4, 0);
    }
    r_.write32(kGv100OrMask, 0);
    r_.write32(kGv100OrEnable, 0);
  }
  s = start_core();
  if (s != DisplayStatus::Ok) [[unlikely]] return s;
  if (!pre_volta()) {
    s = start_window(window);
    if (s != DisplayStatus::Ok) [[unlikely]] {
      stop_channel(core_);
      return s;
    }
  }
  claimed_ = true;
  reason_ = "claimed";
  return DisplayStatus::Ok;
}

// nv50/gf119_disp_core_fini, gv100_disp_core_fini, gv100_disp_dmac_fini.
void NvDisplayEngine::stop_channel(Channel& channel) {
  bool stopped = true;
  if (channel.up) {
    if (pre_volta()) {
      const uint32_t ctrl = class_ == DisplayClass::Nv50 ? kNv50CoreCtrl : kGf119CoreCtrl;
      r_.mask(ctrl, kCtrlPutEnable, 0);
      r_.mask(ctrl, kCtrlEnableBits, 0);
      stopped = wait_register(ctrl, kCtrlStopBusyMask, 0);
    } else {
      const uint32_t ctrl = kGv100ChannelCtrl + channel.chid * 4;
      r_.mask(ctrl, kCtrlPutEnable, 0);
      stopped = wait_gv100_idle(channel.chid);
      r_.mask(ctrl, kGv100CtrlStopBit, 0);
    }
    channel.up = false;
  }
  // The push buffer of a channel that did not stop stays allocated for good: the engine may still read it.
  if (channel.push.valid() && stopped) memory_.release(channel.push);
  channel.push = GpuMemory();
}

void NvDisplayEngine::shutdown() {
  stop_channel(wimm_);
  stop_channel(window_);
  stop_channel(core_);
  claimed_ = false;
}

// Writes `methods` into the push buffer and moves PUT; waits for GET to catch up. A batch that does not fit before the end of the buffer
// starts at its beginning (a jump word, as nv50_dmac_wind).
DisplayStatus NvDisplayEngine::submit(Channel& channel, const MethodList& methods) {
  if (!channel.up) [[unlikely]] return fail(DisplayStatus::NotClaimed, nullptr);
  if (methods.overflowed()) [[unlikely]] return fail(DisplayStatus::BadArgument, "too many methods in one batch");
  const uint32_t total = usable_push_words();
  const uint32_t needed = methods.push_words();
  if (needed + 1 >= total) [[unlikely]] return fail(DisplayStatus::BadArgument, "batch larger than the push buffer");
  if (channel.cursor + needed + 1 > total) {
    if (!store32(channel.push.cpu, uint64_t{channel.cursor} * 4, kPushJumpToStart)) [[unlikely]] return fail(DisplayStatus::BadArgument, nullptr);
    flush_vram(channel.push);
    channel.cursor = 0;
    r_.write32(channel.user + kUserPut, 0);
    if (!wait_register(channel.user + kUserGet, kUserPointerMask, 0)) return fail(DisplayStatus::PushTimeout, nullptr);
  }
  uint32_t cursor = channel.cursor;
  for (uint32_t i = 0; i < methods.size();) {
    uint32_t run = 1;
    while (i + run < methods.size() && run < kPushCountMax && methods.method(i + run) == methods.method(i) + run * 4) ++run;
    bool ok = store32(channel.push.cpu, uint64_t{cursor++} * 4, (run << kPushCountShift) | methods.method(i));
    for (uint32_t j = 0; j < run && ok; ++j) ok = store32(channel.push.cpu, uint64_t{cursor++} * 4, methods.value(i + j));
    if (!ok) [[unlikely]] return fail(DisplayStatus::BadArgument, nullptr);
    i += run;
  }
  flush_vram(channel.push);
  channel.cursor = cursor;
  r_.write32(channel.user + kUserPut, cursor * 4);
  if (!wait_register(channel.user + kUserGet, kUserPointerMask, cursor * 4)) return fail(DisplayStatus::PushTimeout, nullptr);
  return DisplayStatus::Ok;
}

bool NvDisplayEngine::wait_notifier(uint32_t offset, bool c37) {
  for (uint32_t i = 0; i < timeouts_.attempts; ++i) {
    uint32_t word = 0;
    if (!load32(notifier_.cpu, offset, &word)) return false;
    const uint32_t status = (word >> kNotifierStatusShift) & kNotifierStatusMask;
    // (A window's notifier says FINISHED only once a later image replaced it: shown is BEGUN. See NvDisplayHw.hpp.)
    const bool done = !c37 ? (word & kNotifierDoneEvo) != 0 : status == kNotifierFinished || (offset == kWindowNotifierOffset && status == kNotifierBegun);
    if (done) return true;
    if (poller_) poller_->poll();
    r_.delay_us(timeouts_.poll_us);
  }
  return false;
}

// The notifier armed, the methods, UPDATE (core507d_update / core907d / corec37d_update / wndwc37e_update), and the wait for the notifier.
DisplayStatus NvDisplayEngine::update(Channel& channel, const MethodList& methods, bool window) {
  if (!channel.up) [[unlikely]] return fail(DisplayStatus::NotClaimed, nullptr);
  const uint32_t offset = window ? kWindowNotifierOffset : kCoreNotifierOffset;
  for (uint32_t i = 0; i < 4; ++i) (void)store32(notifier_.cpu, offset + i * 4, 0);
  flush_vram(notifier_);
  MethodList list;
  bool ok = true;
  if (pre_volta()) {
    ok = list.add(m907d::kContextDmaNotifier, kHandleNotifier) && list.add(m907d::kNotifierControl, m907d::kNotifierEnable | offset);
  } else if (!window) {
    ok = list.add(mc37d::kContextDmaNotifier, kHandleNotifier) && list.add(mc37d::kNotifierControl, mc37d::kNotifierEnable | offset);
  } else {
    ok = list.add(mc37e::kContextDmaNotifier, kHandleNotifier) && list.add(mc37e::kNotifierControl, offset);
  }
  for (uint32_t i = 0; i < methods.size() && ok; ++i) ok = list.add(methods.method(i), methods.value(i));
  if (pre_volta()) {
    ok = ok && list.add(m907d::kUpdate, 0) && list.add(m907d::kNotifierControl, 0);
  } else if (!window) {
    ok = ok && list.add(mc37d::kInterlockFlags, 0) && list.add(mc37d::kWindowInterlockFlags, 0) && list.add(mc37d::kUpdate, mc37d::kUpdateValue) &&
         list.add(mc37d::kNotifierControl, 0);
  } else {
    ok = ok && list.add(mc37e::kInterlockFlags, 0) && list.add(mc37e::kWindowInterlockFlags, 0) && list.add(mc37e::kUpdate, mc37e::kUpdateValue);
  }
  if (!ok || methods.overflowed()) [[unlikely]] return fail(DisplayStatus::BadArgument, "too many methods in one update");
  const DisplayStatus s = submit(channel, list);
  if (s != DisplayStatus::Ok) [[unlikely]] return s;
  if (!wait_notifier(offset, !pre_volta())) return fail(DisplayStatus::NotifierTimeout, nullptr);
  return DisplayStatus::Ok;
}

DisplayStatus NvDisplayEngine::core_update(const MethodList& methods) {
  if (!claimed_) [[unlikely]] return fail(DisplayStatus::NotClaimed, nullptr);
  return update(core_, methods, false);
}

DisplayStatus NvDisplayEngine::core_send(const MethodList& methods) {
  if (!claimed_) [[unlikely]] return fail(DisplayStatus::NotClaimed, nullptr);
  return submit(core_, methods);
}

DisplayStatus NvDisplayEngine::window_update(const MethodList& methods) {
  if (!claimed_ || pre_volta() || !window_.up) [[unlikely]] return fail(DisplayStatus::NotClaimed, nullptr);
  return update(window_, methods, true);
}

DisplayStatus NvDisplayEngine::window_immediate_update(const MethodList& methods) {
  if (!claimed_ || pre_volta()) [[unlikely]] return fail(DisplayStatus::NotClaimed, nullptr);
  DisplayStatus s = start_window_immediate();
  if (s != DisplayStatus::Ok) [[unlikely]] return s;
  MethodList list;
  bool ok = true;
  for (uint32_t i = 0; i < methods.size() && ok; ++i) ok = list.add(methods.method(i), methods.value(i));
  if (!ok || methods.overflowed() || !list.add(mc37b::kUpdate, mc37b::kUpdateValue)) [[unlikely]] return fail(DisplayStatus::BadArgument, "too many methods in one update");
  return submit(wimm_, list);
}

void NvDisplayEngine::surface_methods(uint32_t head, const ScanoutSurface& s, MethodList* out) const {
  const uint32_t size = s.height << 16 | (s.width & 0xffff);
  switch (class_) {
    case DisplayClass::Nv50: {
      const uint32_t h = head * m507d::kHeadStride;
      (void)(out->add(m507d::kHeadOffset + h, static_cast<uint32_t>(s.offset >> 8)) && out->add(m507d::kHeadSize + h, size) &&
             out->add(m507d::kHeadStorage + h, m507d::kStorageLayoutPitch | (s.pitch_bytes & 0x3ff00)) &&
             out->add(m507d::kHeadParams + h, uint32_t{s.format} << 8) && out->add(m507d::kHeadIso + h, s.context_dma) &&
             out->add(m507d::kHeadPointIn + h, s.point_in));
      break;
    }
    case DisplayClass::Gf119: {
      const uint32_t h = head * m907d::kHeadStride;
      (void)(out->add(m907d::kHeadOffset + h, static_cast<uint32_t>(s.offset >> 8)) && out->add(m907d::kHeadSize + h, size) &&
             out->add(m907d::kHeadStorage + h, m907d::kStorageLayoutPitch | (s.pitch_bytes & 0x3ff00)) &&
             out->add(m907d::kHeadParams + h, uint32_t{s.format} << 8) && out->add(m907d::kHeadIso + h, s.context_dma) &&
             out->add(m907d::kHeadPointIn + h, s.point_in));
      break;
    }
    default:
      (void)(out->add(mc37e::kSize, size) && out->add(mc37e::kStorage, class_ == DisplayClass::Ga102 ? 0 : mc37e::kStorageLayoutPitch) && out->add(mc37e::kParams, s.format) &&
             out->add(mc37e::kPlanarStorage, (s.pitch_bytes / mc37e::kPlanarPitchUnit) & mc37e::kPlanarPitchMask) &&
             out->add(mc37e::kIso, s.context_dma) && out->add(mc37e::kOffset, static_cast<uint32_t>(s.offset >> 8)) &&
             out->add(mc37e::kPointIn, s.point_in) && out->add(mc37e::kSizeIn, s.size_in ? s.size_in : size) &&
             out->add(mc37e::kSizeOut, s.size_out ? s.size_out : size));
      break;
  }
}

DisplayStatus NvDisplayEngine::set_surface(uint32_t head, const ScanoutSurface& surface) {
  return set_surfaces(head < kMaxHeads ? 1u << head : 0, surface);
}

bool NvDisplayEngine::shows(uint32_t head, const ScanoutSurface& surface) {
  ScanoutSurface now;
  return armed_surface(head, &now) && now.offset == surface.offset && now.pitch_bytes == surface.pitch_bytes && now.width == surface.width &&
         now.height == surface.height && now.context_dma == surface.context_dma;
}

DisplayStatus NvDisplayEngine::set_surfaces(uint32_t heads, const ScanoutSurface& surface) {
  if (!claimed_) [[unlikely]] return fail(DisplayStatus::NotClaimed, nullptr);
  if (heads == 0 || (heads & ~head_mask_) != 0) [[unlikely]] return fail(DisplayStatus::BadArgument, "no such head");
  const uint32_t head = static_cast<uint32_t>(__builtin_ctz(heads));
  if (!pre_volta() && heads != 1u << head) [[unlikely]] return fail(DisplayStatus::NotImplemented, "one window shows on one head");
  const uint32_t pitch_unit = pre_volta() ? 256 : mc37e::kPlanarPitchUnit;
  const uint32_t pitch_max = pre_volta() ? 0x3ff00 : mc37e::kPlanarPitchMask * mc37e::kPlanarPitchUnit;
  if (!surface.valid() || !surface.linear_32bpp() || (surface.offset & 0xff) || (surface.offset >> 40) || (surface.pitch_bytes % pitch_unit) ||
      surface.pitch_bytes > pitch_max || surface.width > 0x7fff || surface.height > 0x7fff || uint64_t{surface.width} * 4 > surface.pitch_bytes) [[unlikely]]
    return fail(DisplayStatus::UnsupportedSurface, nullptr);
  ScanoutSurface before;
  uint32_t window = 0;
  const bool had_before = armed_surface(head, &before, &window);
  if (!pre_volta() && (!had_before || window != window_.window || !window_.up)) [[unlikely]]
    return fail(DisplayStatus::NotImplemented, "the head's window is not the one this driver brought up");
  Channel& channel = pre_volta() ? core_ : window_;
  MethodList methods;
  // Cloned heads change in one UPDATE: each one arms every head, so a head left for later would be armed with the firmware's context DMA.
  for (uint32_t h = 0; h < kMaxHeads; ++h)
    if (heads & (1u << h)) surface_methods(h, surface, &methods);
  DisplayStatus s = update(channel, methods, !pre_volta());
  if (s == DisplayStatus::PushTimeout) return s;    // the engine is not listening: sending the old surface again would not be heard either
  if (s == DisplayStatus::Ok) {
    uint32_t shown = 0;
    for (uint32_t i = 0; i < kLatchPolls && shown != heads; ++i) {
      if (i != 0) r_.delay_us(1000);
      for (uint32_t h = 0; h < kMaxHeads; ++h)
        if ((heads & (1u << h)) && shows(h, surface)) shown |= 1u << h;
    }
    if (shown == heads) return DisplayStatus::Ok;
  }
  if (s == DisplayStatus::Ok) s = fail(DisplayStatus::NotLatched, nullptr);
  const char* why = reason_;
  if (had_before && before.linear_32bpp()) {
    before.context_dma = kHandleVram;   // the firmware's handle means nothing in this driver's RAMHT (its offsets are taken as VRAM offsets)
    MethodList back;
    for (uint32_t h = 0; h < kMaxHeads; ++h)
      if (heads & (1u << h)) surface_methods(h, before, &back);
    (void)update(channel, back, !pre_volta());
  }
  reason_ = why;
  return s;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// NvNativeDisplay
// ---------------------------------------------------------------------------------------------------------------------------------------
// The firmware's framebuffer, as the CPU sees it, is the surface at `vram_offset` (a pixel at both ends is changed and put back).
bool NvNativeDisplay::firmware_picture_at(const NvFirmwareFramebuffer& firmware, uint64_t bytes, uint64_t vram_offset) {
  if (firmware.pixels.empty()) return true;      // (nothing to look through)
  GpuMemory picture;
  picture.gpu_address = vram_offset;
  picture.bytes = bytes;
  picture.target = MemoryTarget::Vram;
  picture.cpu = ByteView(firmware.pixels).first(bytes);
  return engine_.vram_reaches(picture);
}

bool NvNativeDisplay::heads_show(uint32_t heads, uint64_t offset) {
  for (uint32_t h = 0; h < NvDisplayEngine::kMaxHeads; ++h) {
    ScanoutSurface now;
    if ((heads & (1u << h)) && (!engine_.armed_surface(h, &now) || now.offset != offset)) return false;
  }
  return true;
}

bool NvNativeDisplay::engage_display(const NvFirmwareFramebuffer& firmware, ByteView* memory) {
  if (!memory) [[unlikely]] return fail("bad argument");
  if (engaged_) {
    *memory = memory_view_;
    return true;
  }
  if (firmware.width == 0 || firmware.height == 0 || firmware.pitch_bytes == 0 || uint64_t{firmware.width} * 4 > firmware.pitch_bytes) [[unlikely]]
    return fail("the firmware's mode is not a 32-bit one");
  const uint64_t picture = uint64_t{firmware.pitch_bytes} * firmware.height;
  if (!firmware.pixels.empty() && firmware.pixels.size() < picture) [[unlikely]] return fail("the firmware's framebuffer is smaller than its mode");
  DisplayStatus s = engine_.probe();
  if (s != DisplayStatus::Ok) [[unlikely]] return fail(engine_.reason());
  if (engine_.display_class() == DisplayClass::Ga102) [[unlikely]]   // (the boot display of an Ampere card: its GOP mode stays, no GSP is booted here)
    return fail("the takeover is not done on GA102: its boot display stays the firmware's (no GSP is run; mode setting from scratch only)");

  // The heads that show the firmware's picture (several when it is cloned), all from the same surface.
  uint32_t heads = 0, window = 0;
  ScanoutSurface original;
  for (uint32_t h = 0; h < NvDisplayEngine::kMaxHeads; ++h) {
    ScanoutSurface surface;
    uint32_t w = 0;
    if (!engine_.armed_surface(h, &surface, &w)) continue;
    if (surface.width != firmware.width || surface.height != firmware.height || surface.pitch_bytes != firmware.pitch_bytes || !surface.linear_32bpp()) continue;
    if (heads != 0 && surface.offset != original.offset) continue;
    if (heads == 0) {
      original = surface;
      window = w;
    }
    heads |= 1u << h;
    if (engine_.display_class() == DisplayClass::Gv100 || engine_.display_class() == DisplayClass::Tu102) break;   // one window channel
  }
  if (heads == 0) [[unlikely]] return fail(display_status_text(DisplayStatus::NoFirmwareSurface));

  if (!framebuffer_.valid()) {
    const uint64_t bytes = (picture + 0xffff) & ~uint64_t{0xffff};
    framebuffer_ = memory_.allocate(MemoryTarget::Vram, bytes, 0x10000);
    if (!framebuffer_.valid()) [[unlikely]] return fail("no video memory for the framebuffer");
    if (framebuffer_.cpu.size() < picture || (framebuffer_.gpu_address & 0xff)) [[unlikely]] {
      release_framebuffer();
      return fail("the framebuffer in video memory is not visible to the CPU");
    }
  }
  // Nothing has been changed so far, and nothing is unless all of this holds: what the CPU writes is where the display engine would read it
  // (the BAR1 window of the firmware is linear), the firmware's picture is where its surface says (so it can be put back), the head runs.
  if (!engine_.vram_reaches(framebuffer_) || !firmware_picture_at(firmware, picture, original.offset)) [[unlikely]] {
    release_framebuffer();
    return fail(display_status_text(DisplayStatus::VramNotLinear));
  }
  for (uint32_t h = 0; h < NvDisplayEngine::kMaxHeads; ++h) {
    if (!(heads & (1u << h)) || engine_.head_scanning(h)) continue;
    release_framebuffer();
    return fail(display_status_text(DisplayStatus::NotScanning));
  }
  ByteView view = framebuffer_.cpu.first(picture);
  if (!firmware.pixels.empty()) (void)view.copy_from(ConstByteView(firmware.pixels.first(picture)));
  memory_.flush(framebuffer_);

  s = engine_.claim(window);
  if (s != DisplayStatus::Ok) [[unlikely]] {
    release_framebuffer();
    return fail(engine_.reason());
  }
  if (const char* blocker = engine_.takeover_blocker(heads)) [[unlikely]] {   // no UPDATE was sent: the firmware's picture stays
    release_framebuffer();
    return fail(blocker);
  }
  ScanoutSurface target = original;
  target.offset = framebuffer_.gpu_address;
  target.context_dma = NvDisplayEngine::vram_handle();
  ScanoutSurface back = original;
  back.context_dma = NvDisplayEngine::vram_handle();
  engine_.keep_instance();      // from here on the armed surface, the new one or the firmware's put back, names a context DMA in it
  s = engine_.set_surfaces(heads, target);
  const char* why = engine_.reason();
  if (s == DisplayStatus::Ok) {
    for (uint32_t h = 0; h < NvDisplayEngine::kMaxHeads && s == DisplayStatus::Ok; ++h)
      if ((heads & (1u << h)) && !engine_.head_scanning(h)) s = DisplayStatus::NotScanning;
    if (s != DisplayStatus::Ok) [[unlikely]] {
      why = display_status_text(s);
      (void)engine_.set_surfaces(heads, back);
    }
  }
  if (s != DisplayStatus::Ok) [[unlikely]] {
    // (a batch the engine did not fetch may still be fetched later)
    framebuffer_in_doubt_ = framebuffer_in_doubt_ || s == DisplayStatus::PushTimeout || !heads_show(heads, original.offset);
    release_framebuffer();
    return fail(why);
  }
  heads_ = heads;
  original_ = original;
  firmware_ = firmware;
  memory_view_ = view;
  engaged_ = true;
  status_ = "engaged";
  *memory = view;
  return true;
}

void NvNativeDisplay::disengage_display() {
  if (!engaged_) return;
  if (!firmware_.pixels.empty()) (void)firmware_.pixels.copy_from(ConstByteView(memory_view_));
  ScanoutSurface back = original_;
  back.context_dma = NvDisplayEngine::vram_handle();
  const DisplayStatus s = engine_.set_surfaces(heads_, back);
  if (s == DisplayStatus::PushTimeout || !heads_show(heads_, original_.offset)) framebuffer_in_doubt_ = true;
  engaged_ = false;
  heads_ = 0;
  memory_view_ = ByteView();
  status_ = framebuffer_in_doubt_ ? "the firmware's framebuffer could not be put back" : "not engaged";
  release_framebuffer();
}

void NvNativeDisplay::release_framebuffer() {
  if (!framebuffer_.valid() || framebuffer_in_doubt_) return;   // one a head may still be fetching stays allocated for good
  memory_.release(framebuffer_);
  framebuffer_ = GpuMemory();
}

}  // namespace nv
}  // namespace hardware
