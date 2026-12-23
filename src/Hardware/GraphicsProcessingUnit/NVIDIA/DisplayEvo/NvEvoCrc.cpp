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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCrc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsEvo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsNvd.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {
namespace {

namespace e9 = evo::c907d;
namespace e91 = evo::c917d;
namespace n3 = nvd::cc37d;
namespace n5 = nvd::cc57d;
namespace na = nvd::cca7d;

// The classes of a family share the CRC methods (companions); these checks keep it so.
static_assert(e91::HeadSetCrcControl::offset(3) == e9::HeadSetCrcControl::offset(3) &&
              evo::c987d::HeadSetCrcControl::offset(3) == e9::HeadSetCrcControl::offset(3) &&
              evo::c987d::HeadSetContextDmaCrc::offset(3) == e9::HeadSetContextDmaCrc::offset(3) &&
              e9::HeadSetCrcControl::kPrimaryOutput.mask() == e91::HeadSetCrcControl::kPrimaryOutput.mask());
static_assert(n5::HeadSetCrcControl::offset(7) == n3::HeadSetCrcControl::offset(7) &&
              nvd::cc87d::HeadSetCrcControl::offset(7) == n3::HeadSetCrcControl::offset(7) &&
              nvd::cc87d::HeadSetContextDmaCrc::offset(7) == n3::HeadSetContextDmaCrc::offset(7) &&
              n5::HeadSetCrcControl::kPrimaryCrc.mask() == n3::HeadSetCrcControl::kPrimaryCrc.mask());
static_assert(nvd::cc97d::HeadSetCrcControl::offset(5) == na::HeadSetCrcControl::offset(5) &&
              nvd::cc97d::HeadSetSurfaceAddressLoCrc::offset(5) == na::HeadSetSurfaceAddressLoCrc::offset(5) &&
              na::HeadSetCrcControl::kPrimaryCrc.mask() == n3::HeadSetCrcControl::kPrimaryCrc.mask());

enum class Family : uint8_t { None, E907, C37, C57, Ca7 };

Family family_of(const NvEvoChip& chip) {
  switch (chip.head_layout) {
    case NvEvoHeadLayout::L907d:
    case NvEvoHeadLayout::L917d: return Family::E907;
    case NvEvoHeadLayout::Lc37d: return Family::C37;
    case NvEvoHeadLayout::Lc57d: return Family::C57;
    case NvEvoHeadLayout::Lca7d: return Family::Ca7;
    default: return Family::None;
  }
}

NvEvoStatus head_ok(const NvEvoChip& chip, uint32_t head) {
  if (family_of(chip) == Family::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (head >= nv_evo_head_method_count(chip.head_layout)) [[unlikely]] return NvEvoStatus::BadArgument;
  return NvEvoStatus::Ok;
}

constexpr uint32_t kE907None = 0xfffu;
constexpr uint32_t kNvdSf = 0x30u, kNvdSor = 0x50u, kNvdPior = 0x60u;
constexpr uint32_t kNotifierAlign = 0x1000u;

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// Capture points and methods (12.15.1, 12.15.3)

NvEvoStatus nv_evo_crc_point_code(const NvEvoChip& chip, const NvEvoCrcPoint& p, uint32_t& code) {
  const Family f = family_of(chip);
  if (f == Family::None) [[unlikely]] return NvEvoStatus::Unsupported;
  const uint32_t heads = nv_evo_head_method_count(chip.head_layout);
  if (f == Family::E907) {
    switch (p.source) {
      case NvEvoCrcSource::None: code = kE907None; return NvEvoStatus::Ok;
      case NvEvoCrcSource::Dac:
        if (p.index >= evo2::kMaxDacs) [[unlikely]] return NvEvoStatus::BadArgument;
        code = 0xff0u + p.index;
        return NvEvoStatus::Ok;
      case NvEvoCrcSource::Rg:
        if (p.index >= heads) [[unlikely]] return NvEvoStatus::BadArgument;
        code = 0xff8u + p.index;
        return NvEvoStatus::Ok;
      case NvEvoCrcSource::Sor:
        if (p.index >= evo2::kMaxSors) [[unlikely]] return NvEvoStatus::BadArgument;
        code = 0xf0fu + p.index * 0x10u;
        return NvEvoStatus::Ok;
      case NvEvoCrcSource::Sf:
        if (p.index >= heads) [[unlikely]] return NvEvoStatus::BadArgument;
        code = 0xf8fu + p.index * 0x10u;
        return NvEvoStatus::Ok;
      case NvEvoCrcSource::Pior:
        if (chip.max_piors == 0) [[unlikely]] return NvEvoStatus::Unsupported;
        if (p.index >= chip.max_piors) [[unlikely]] return NvEvoStatus::BadArgument;
        code = 0x0ffu + p.index * 0x100u;
        return NvEvoStatus::Ok;
    }
    return NvEvoStatus::BadArgument;
  }
  switch (p.source) {
    case NvEvoCrcSource::None: code = 0; return NvEvoStatus::Ok;
    case NvEvoCrcSource::Sf: code = kNvdSf; return NvEvoStatus::Ok;   // the head's own SF
    case NvEvoCrcSource::Sor:
      if (p.index >= nvd::kMaxSors) [[unlikely]] return NvEvoStatus::BadArgument;
      code = kNvdSor + p.index;
      return NvEvoStatus::Ok;
    case NvEvoCrcSource::Pior:
      if (f != Family::C37) [[unlikely]] return NvEvoStatus::Unsupported;   // c57d dropped the PIOR codes
      if (chip.max_piors == 0) [[unlikely]] return NvEvoStatus::Unsupported;
      if (p.index >= chip.max_piors) [[unlikely]] return NvEvoStatus::BadArgument;
      code = kNvdPior + p.index;
      return NvEvoStatus::Ok;
    case NvEvoCrcSource::Dac:
    case NvEvoCrcSource::Rg: return NvEvoStatus::Unsupported;   // no DACs; the RG CRC is in every entry instead
  }
  return NvEvoStatus::BadArgument;
}

NvEvoCrcPoint nv_evo_crc_output_point(bool external, bool dp, bool analog, uint32_t or_index, uint32_t head) {
  NvEvoCrcPoint p;
  if (external) {
    p.source = NvEvoCrcSource::Pior, p.index = or_index;
  } else if (dp) {
    p.source = NvEvoCrcSource::Sf, p.index = head;
  } else if (analog) {
    p.source = NvEvoCrcSource::Dac, p.index = or_index;
  } else {
    p.source = NvEvoCrcSource::Sor, p.index = or_index;
  }
  return p;
}

uint32_t nv_evo_crc_default_channel(const NvEvoChip& chip, uint32_t head) {
  switch (family_of(chip)) {
    case Family::E907: return e9::HeadSetCrcControl::kControllingChannelCore;
    case Family::C37: return head * 4u;
    case Family::C57:
    case Family::Ca7: return n5::HeadSetCrcControl::kControllingChannelCore;
    case Family::None: break;
  }
  return 0;
}

NvEvoStatus nv_evo_crc_notifier(const NvEvoChip& chip, uint32_t head, const NvEvoSurfaceRef& notifier, bool attach, NvEvoMethodList& out) {
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  switch (family_of(chip)) {
    case Family::E907:
      if (attach && notifier.ctxdma == 0) [[unlikely]] return NvEvoStatus::BadArgument;
      return out.add(e9::HeadSetContextDmaCrc::offset(head), attach ? notifier.ctxdma : 0u);
    case Family::C37:
    case Family::C57:
      if (attach && notifier.ctxdma == 0) [[unlikely]] return NvEvoStatus::BadArgument;
      return out.add(n3::HeadSetContextDmaCrc::offset(head), attach ? notifier.ctxdma : 0u);
    case Family::Ca7: {
      using Lo = na::HeadSetSurfaceAddressLoCrc;
      if (!attach) return out.add(Lo::offset(head), Lo::kEnable.place(Lo::kEnableDisable));
      if ((notifier.offset & (kNotifierAlign - 1u)) != 0 || notifier.target > surface_target::kPciCoherent) [[unlikely]] {
        return NvEvoStatus::BadArgument;
      }
      if (const NvEvoStatus s = out.add(na::HeadSetSurfaceAddressHiCrc::offset(head), static_cast<uint32_t>(notifier.offset >> 32));
          s != NvEvoStatus::Ok) [[unlikely]] {
        return s;
      }
      return out.add(Lo::offset(head), Lo::kAddressLo.place(static_cast<uint32_t>(notifier.offset >> 4)) | Lo::kTarget.place(notifier.target) |
                                           Lo::kEnable.place(Lo::kEnableEnable));
    }
    case Family::None: break;
  }
  return NvEvoStatus::Unsupported;
}

NvEvoStatus nv_evo_crc_start(const NvEvoChip& chip, const NvEvoCrcStart& start, NvEvoMethodList& out) {
  if (const NvEvoStatus s = head_ok(chip, start.head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (start.primary.source == NvEvoCrcSource::None) [[unlikely]] return NvEvoStatus::BadArgument;
  uint32_t primary = 0, secondary = 0;
  if (const NvEvoStatus s = nv_evo_crc_point_code(chip, start.primary, primary); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = nv_evo_crc_point_code(chip, start.secondary, secondary); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const Family f = family_of(chip);
  const uint32_t channel = start.channel == kNvEvoCrcDefaultChannel ? nv_evo_crc_default_channel(chip, start.head) : start.channel;
  uint32_t control = 0;
  uint32_t control_offset = 0;
  switch (f) {
    case Family::E907: {
      using C = e9::HeadSetCrcControl;
      if (channel > C::kControllingChannelOverlay) [[unlikely]] return NvEvoStatus::BadArgument;
      control = C::kControllingChannel.place(channel) | C::kWidePipeCrc.place(start.wide_pipe ? C::kWidePipeCrcEnable : C::kWidePipeCrcDisable) |
                C::kPrimaryOutput.place(primary) | C::kSecondaryOutput.place(secondary);
      control_offset = C::offset(start.head);
      break;
    }
    case Family::C37: {
      using C = n3::HeadSetCrcControl;
      if (channel >= nvd::kMaxWindows) [[unlikely]] return NvEvoStatus::BadArgument;
      control = C::kControllingChannel.place(channel) | C::kPrimaryCrc.place(primary) | C::kSecondaryCrc.place(secondary);
      control_offset = C::offset(start.head);
      break;
    }
    case Family::C57:
    case Family::Ca7: {
      using C = n5::HeadSetCrcControl;
      if (channel >= nvd::kMaxWindows && channel != C::kControllingChannelCore) [[unlikely]] return NvEvoStatus::BadArgument;
      control = C::kControllingChannel.place(channel) | C::kPrimaryCrc.place(primary) | C::kSecondaryCrc.place(secondary);
      control_offset = f == Family::Ca7 ? na::HeadSetCrcControl::offset(start.head) : C::offset(start.head);
      break;
    }
    case Family::None: return NvEvoStatus::Unsupported;
  }
  // Check the pointer before anything is added, so that a bad one leaves the list as it was.
  NvEvoMethodList pointer;
  if (const NvEvoStatus s = nv_evo_crc_notifier(chip, start.head, start.notifier, true, pointer); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (out.size() + pointer.size() + 1u > NvEvoMethodList::kCapacity) [[unlikely]] return NvEvoStatus::NoSpace;
  for (uint32_t i = 0; i < pointer.size(); ++i) {
    if (const NvEvoStatus s = out.add(pointer.offsets()[i], pointer.data()[i]); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  return out.add(control_offset, control);
}

NvEvoStatus nv_evo_crc_stop(const NvEvoChip& chip, uint32_t head, NvEvoMethodList& out) {
  if (const NvEvoStatus s = head_ok(chip, head); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (out.size() + 2u > NvEvoMethodList::kCapacity) [[unlikely]] return NvEvoStatus::NoSpace;
  NvEvoStatus s = NvEvoStatus::Ok;
  switch (family_of(chip)) {
    case Family::E907: {
      using C = e9::HeadSetCrcControl;
      s = out.add(C::offset(head), C::kPrimaryOutput.place(C::kPrimaryOutputNone) | C::kSecondaryOutput.place(C::kSecondaryOutputNone));
      break;
    }
    case Family::C37:
    case Family::C57: s = out.add(n3::HeadSetCrcControl::offset(head), 0); break;
    case Family::Ca7: s = out.add(na::HeadSetCrcControl::offset(head), 0); break;
    case Family::None: return NvEvoStatus::Unsupported;
  }
  if (s != NvEvoStatus::Ok) [[unlikely]] return s;
  return nv_evo_crc_notifier(chip, head, NvEvoSurfaceRef{}, false, out);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Notifier (12.15.2)

NvEvoStatus nv_evo_crc_layout(const NvEvoChip& chip, NvEvoCrcLayout& out) {
  const Family f = family_of(chip);
  if (f == Family::None) [[unlikely]] return NvEvoStatus::Unsupported;
  const bool evo = f == Family::E907;
  out.header_words = evo ? 2u : 8u;
  out.entry_words = evo ? 4u : 8u;
  out.entries = evo ? 255u : 2047u;
  out.words = out.header_words + out.entries * out.entry_words;
  out.bytes = (out.words * 4u + kNotifierAlign - 1u) & ~(kNotifierAlign - 1u);
  out.flip_threshold = evo ? 245u : 2017u;
  out.overflow_mask = evo ? 0x3eu : 0x7eu;
  return NvEvoStatus::Ok;
}

NvEvoCtxDma nv_evo_crc_ctxdma(const NvEvoCrcLayout& layout, uint64_t start) {
  NvEvoCtxDma dma;
  dma.memory = NvEvoMemory::Vram;
  dma.read_only = false;
  dma.start = start;
  dma.limit = start + layout.bytes - 1u;
  return dma;
}

NvEvoStatus nv_evo_crc_read_status(const NvEvoCrcLayout& layout, ArrayView<const uint32_t> notifier, NvEvoCrcStatus& out) {
  if (layout.words == 0 || notifier.size() < layout.words) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t w = nv_evo_device_word(notifier, 0);
  const bool evo = layout.header_words == 2;
  out.raw = w;
  out.done = (w & 1u) != 0;
  out.overrun = (w & 2u) != 0;
  out.lost = (w & layout.overflow_mask) != 0;
  out.count = evo ? w >> 24 : (w >> 16) & 0xfffu;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_crc_read_entry(const NvEvoCrcLayout& layout, ArrayView<const uint32_t> notifier, uint32_t index, NvEvoCrcEntry& out,
                                  bool& written) {
  if (layout.words == 0 || notifier.size() < layout.words || index >= layout.entries) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint64_t base = layout.header_words + uint64_t{index} * layout.entry_words;
  const auto word = [&](uint32_t k) { return nv_evo_device_word(notifier, base + k); };
  out = NvEvoCrcEntry{};
  if (layout.header_words == 2) {
    const uint32_t status = word(0);
    out.timestamp = status & 0xfffffu;
    out.tag = (status >> 20) & 0xffu;
    out.present_interval_met = (status >> 30) & 1u;
    out.compositor = word(1);
    out.primary = word(2);
    out.secondary = word(3);
  } else {
    const uint32_t status0 = word(0);
    out.tag = (status0 >> 20) & 0xffu;
    out.present_interval_met = (status0 >> 31) & 1u;
    out.status1 = word(1);
    out.compositor = word(3);
    out.rg = word(4);
    out.primary = word(5);
    out.secondary = word(6);
  }
  written = out.primary != 0;
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_crc_reset(const NvEvoCrcLayout& layout, ArrayView<uint32_t> notifier) {
  if (layout.words == 0 || notifier.size() < layout.words) [[unlikely]] return NvEvoStatus::BadArgument;
  for (uint32_t i = 0; i < layout.words; ++i) nv_evo_device_store(notifier, i, 0);
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_crc_wait_done(const NvEvoCrcLayout& layout, ArrayView<const uint32_t> notifier, driver::ITimeSource& time) {
  if (layout.words == 0 || notifier.size() < layout.words) [[unlikely]] return NvEvoStatus::BadArgument;
  if (!nv_evo_poll_word(notifier, 0, 1u, 1u, time, kNvEvoCrcDoneTimeoutUs)) [[unlikely]] return NvEvoStatus::Timeout;
  return NvEvoStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Continuous capture (12.15.4)

NvEvoStatus NvEvoCrcCapture::init(ArrayView<uint32_t> notifier0, const NvEvoSurfaceRef& ref0, ArrayView<uint32_t> notifier1,
                                  const NvEvoSurfaceRef& ref1) {
  if (const NvEvoStatus s = head_ok(chip_, head_); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = nv_evo_crc_layout(chip_, layout_); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (notifier0.size() < layout_.words || notifier1.size() < layout_.words) [[unlikely]] return NvEvoStatus::BadArgument;
  notifiers_[0] = notifier0, notifiers_[1] = notifier1;
  refs_[0] = ref0, refs_[1] = ref1;
  if (const NvEvoStatus s = nv_evo_crc_reset(layout_, notifier0); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = nv_evo_crc_reset(layout_, notifier1); s != NvEvoStatus::Ok) [[unlikely]] return s;
  active_ = 0;
  next_ = 0;
  ready_ = true;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoCrcCapture::start(const NvEvoCrcPoint& primary, const NvEvoCrcPoint& secondary, uint32_t channel, NvEvoMethodList& out) {
  if (!ready_) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoCrcStart s;
  s.head = head_;
  s.primary = primary;
  s.secondary = secondary;
  s.channel = channel;
  s.notifier = refs_[active_];
  return nv_evo_crc_start(chip_, s, out);
}

NvEvoStatus NvEvoCrcCapture::drain(uint32_t which, ArrayView<NvEvoCrcEntry> out, uint32_t& got, bool& lost) {
  const ArrayView<const uint32_t> n(notifiers_[which].data(), notifiers_[which].size());
  NvEvoCrcStatus status;
  if (const NvEvoStatus s = nv_evo_crc_read_status(layout_, n, status); s != NvEvoStatus::Ok) [[unlikely]] return s;
  lost |= status.lost;
  const uint32_t count = status.count < layout_.entries ? status.count : layout_.entries;
  while (next_ < count && got < out.size()) {
    NvEvoCrcEntry e;
    bool written = false;
    if (const NvEvoStatus s = nv_evo_crc_read_entry(layout_, n, next_, e, written); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (!written) break;   // counted but not yet visible: the next read takes it
    out[got++] = e;
    ++next_;
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoCrcCapture::read(ArrayView<NvEvoCrcEntry> out, uint32_t& got, bool& lost) {
  got = 0;
  lost = false;
  if (!ready_) [[unlikely]] return NvEvoStatus::BadArgument;
  return drain(active_, out, got, lost);
}

bool NvEvoCrcCapture::flip_due() {
  if (!ready_) return false;
  NvEvoCrcStatus status;
  if (nv_evo_crc_read_status(layout_, active(), status) != NvEvoStatus::Ok) [[unlikely]] return false;
  return status.count >= layout_.flip_threshold;
}

NvEvoStatus NvEvoCrcCapture::flip(NvEvoMethodList& detach, NvEvoMethodList& attach) {
  if (!ready_) [[unlikely]] return NvEvoStatus::BadArgument;
  if (const NvEvoStatus s = nv_evo_crc_notifier(chip_, head_, NvEvoSurfaceRef{}, false, detach); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return nv_evo_crc_notifier(chip_, head_, refs_[active_ ^ 1u], true, attach);
}

NvEvoStatus NvEvoCrcCapture::flipped(ArrayView<NvEvoCrcEntry> out, uint32_t& got, bool& lost) {
  got = 0;
  lost = false;
  if (!ready_) [[unlikely]] return NvEvoStatus::BadArgument;
  if (const NvEvoStatus s = drain(active_, out, got, lost); s != NvEvoStatus::Ok) [[unlikely]] return s;
  // Zeroing drops what is left: refuse while `out` could not take every written entry (the caller reads the rest and calls again).
  NvEvoCrcEntry e;
  bool written = false;
  if (next_ < layout_.entries && nv_evo_crc_read_entry(layout_, active(), next_, e, written) == NvEvoStatus::Ok && written) [[unlikely]] {
    return NvEvoStatus::NoSpace;
  }
  if (const NvEvoStatus s = nv_evo_crc_reset(layout_, notifiers_[active_]); s != NvEvoStatus::Ok) [[unlikely]] return s;
  active_ ^= 1u;
  next_ = 0;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoCrcCapture::stop(NvEvoMethodList& out) {
  if (!ready_) [[unlikely]] return NvEvoStatus::BadArgument;
  return nv_evo_crc_stop(chip_, head_, out);
}

}  // namespace hardware::nv_evo
