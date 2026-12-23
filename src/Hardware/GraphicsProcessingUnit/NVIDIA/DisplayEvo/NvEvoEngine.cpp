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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {
namespace {

constexpr bool all_ones(uint32_t v) { return v == 0xffffffffu; }

}  // namespace

// --- Initialisation (7.2 to 7.4)

NvEvoStatus NvEvoEngine::init(const NvEvoInitParams& params) {
  initialized_ = false;
  if (chip_.family == NvEvoFamily::Nv04 || chip_.family == NvEvoFamily::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (params.gsp_rm) return NvEvoStatus::GspOwned;   // GSP-RM brings the engine up itself (3.3)
  if (chip_.gsp == NvEvoGsp::Required) [[unlikely]] return NvEvoStatus::Unsupported;
  if (params.instance_address & 0xffffu) [[unlikely]] return NvEvoStatus::BadArgument;
  if (all_ones(bar0_.read32(common::kBoot0))) [[unlikely]] return NvEvoStatus::DeviceLost;

  NvEvoStatus status;
  switch (chip_.family) {
    case NvEvoFamily::Evo1: status = init_evo1(params); break;
    case NvEvoFamily::Evo2: status = init_evo2(params); break;
    case NvEvoFamily::NvDisplay: status = init_nvd(params); break;
    default: return NvEvoStatus::Unsupported;
  }
  if (status != NvEvoStatus::Ok) [[unlikely]] return status;
  initialized_ = true;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoEngine::take_ownership() {
  // EVO: the VBIOS asks for release through bit 8 of INTR_1 (EVO1) or INTR_SUPER (EVO2); acknowledge it, drop the VBIOS owner bit and wait
  // for its status bit. NVDisplay: status bit 1 of 0x6254e8 says the VBIOS owns the display.
  uint32_t owner;
  if (chip_.family == NvEvoFamily::NvDisplay) {
    owner = nvd::kVbiosOwner;
    if (!(bar0_.read32(owner) & bits::kVbiosStatus)) return NvEvoStatus::Ok;
  } else {
    const uint32_t intr = chip_.family == NvEvoFamily::Evo1 ? evo1::kIntr1 : evo2::kIntrSuper;
    owner = chip_.family == NvEvoFamily::Evo1 ? evo1::kVbiosOwner : evo2::kVbiosOwner;
    if (!(bar0_.read32(intr) & bits::kVbiosRelease)) return NvEvoStatus::Ok;
    bar0_.write32(intr, bits::kVbiosRelease);
  }
  bar0_.clear_bits32(owner, bits::kVbiosOwns);
  if (!bar0_.poll32(owner, bits::kVbiosStatus, 0, time_, kTimeoutUs, kPollUs)) [[unlikely]] return NvEvoStatus::Timeout;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoEngine::init_evo1(const NvEvoInitParams& params) {
  if (params.instance_memory != NvEvoMemory::Vram || (params.instance_address >> 40)) [[unlikely]] return NvEvoStatus::BadArgument;
  // 1. Capability copies: the engine reads what exists from them.
  bar0_.write32(evo1::kCaps, bar0_.read32(evo1::kCapsSource));
  for (uint32_t h = 0; h < evo1::kMaxHeads; ++h)
    for (uint32_t w = 0; w < 4; ++w) bar0_.write32(evo1::head_caps(h, w), bar0_.read32(evo1::head_caps_source(h, w)));
  for (uint32_t i = 0; i < evo1::kMaxDacs; ++i) bar0_.write32(evo1::dac_caps(i), bar0_.read32(evo1::dac_caps_source(i)));
  const uint32_t sors = nv_evo_evo1_sors(chip_);
  for (uint32_t i = 0; i < sors; ++i) bar0_.write32(evo1::sor_caps(i), bar0_.read32(evo1::sor_caps_source(i)));
  for (uint32_t i = 0; i < evo1::kMaxPiors; ++i) bar0_.write32(evo1::pior_caps(i), bar0_.read32(evo1::pior_caps_source(i)));
  // 2. Ownership.
  NvEvoStatus status = take_ownership();
  if (status != NvEvoStatus::Ok) [[unlikely]] return status;
  // 3. Instance block.
  bar0_.write32(evo1::kInst, static_cast<uint32_t>(params.instance_address >> 8) | 9u);
  // 4. Supervisor and VBIOS interrupts on, channel interrupts off until each channel starts.
  bar0_.write32(evo1::kIntrEn1, 0x370);
  bar0_.write32(evo1::kIntrEn0, 0);
  return nv_evo_read_resources(bar0_, chip_, resources_);
}

NvEvoStatus NvEvoEngine::init_evo2(const NvEvoInitParams& params) {
  if (params.instance_memory != NvEvoMemory::Vram || (params.instance_address >> 40)) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoStatus status = nv_evo_read_resources(bar0_, chip_, resources_);
  if (status != NvEvoStatus::Ok) [[unlikely]] return status;
  // 1 to 3. Capability copies for the heads, DACs and SORs that exist.
  for (uint32_t h = 0; h < evo2::kMaxHeads; ++h) {
    if (!(resources_.head_mask & (1u << h))) continue;
    for (uint32_t w = 0; w < 3; ++w) bar0_.write32(evo2::head_caps(h, w), bar0_.read32(evo2::head_caps_source(h, w)));
  }
  for (uint32_t i = 0; i < evo2::kMaxDacs; ++i)
    if (resources_.dac_mask & (1u << i)) bar0_.write32(evo2::dac_caps(i), bar0_.read32(evo1::dac_caps_source(i)));
  for (uint32_t i = 0; i < evo2::kMaxSors; ++i)
    if (resources_.sor_mask & (1u << i)) bar0_.write32(evo2::sor_caps(i), bar0_.read32(evo1::sor_caps_source(i)));
  // 4. Ownership.
  status = take_ownership();
  if (status != NvEvoStatus::Ok) [[unlikely]] return status;
  // 5. Instance block.
  bar0_.write32(evo2::kInst, static_cast<uint32_t>(params.instance_address >> 8) | 9u);
  // 6. Interrupts: awaken and exceptions per channel at channel start; supervisor and VBIOS now.
  bar0_.write32(evo2::kIntrEnAwaken, 0);
  bar0_.write32(evo2::kIntrEnExc, 0);
  bar0_.write32(evo2::kIntrEnSuper, 0x307);
  // 7. Underflow reporting off (some GK104 VBIOSes leave it on and flood the interrupt handler).
  for (uint32_t h = 0; h < evo2::kMaxHeads; ++h)
    if (resources_.head_mask & (1u << h)) bar0_.update32(evo2::head_underflow(h), 0x111, 0x010);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoEngine::init_nvd(const NvEvoInitParams& params) {
  const uint32_t target = nv_evo_push_target(params.instance_memory);
  if (target == 0 || (params.instance_address >> 47)) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoStatus status = nv_evo_read_resources(bar0_, chip_, resources_);
  if (status != NvEvoStatus::Ok) [[unlikely]] return status;
  const bool tu102 = chip_.display >= NvEvoDisplayImpl::Tu102;

  // 1. Ownership.
  status = take_ownership();
  if (status != NvEvoStatus::Ok) [[unlikely]] return status;
  // 2. Lock pins.
  bar0_.write32(nvd::kCapLockPins, tu102 ? 0x21u : bar0_.read32(nvd::kLockPinCaps));
  // 3. SORs: existence bit and capabilities.
  for (uint32_t i = 0; i < nvd::kMaxSors; ++i) {
    if (!(resources_.sor_mask & (1u << i))) continue;
    bar0_.set_bits32(nvd::kCapSys, 1u << (8 + i));
    bar0_.write32(nvd::cap_sor(i), bar0_.read32(nvd::sor_caps_source(i)));
  }
  // 4. Heads: existence bit (SYS_CAP, 5.10), RG and post-compositor capabilities.
  const uint32_t postcomp_words = tu102 ? 5u : 6u;
  for (uint32_t h = 0; h < nvd::kMaxHeads; ++h) {
    if (!(resources_.head_mask & (1u << h))) continue;
    bar0_.set_bits32(nvd::kCapSys, 1u << h);
    bar0_.write32(nvd::cap_rg(h), bar0_.read32(nvd::rg_caps_source(h)));
    for (uint32_t w = 0; w < postcomp_words; ++w) bar0_.write32(nvd::cap_postcomp(h, w, tu102), bar0_.read32(nvd::postcomp_caps_source(h, w, tu102)));
  }
  // 5. Windows.
  for (uint32_t n = 0; n < nvd::kMaxWindows; ++n) {
    if (!(resources_.window_mask & (1u << n))) continue;
    bar0_.set_bits32(nvd::kCapSysB, 1u << n);
    for (uint32_t w = 0; w < 6; ++w) bar0_.write32(nvd::cap_window(n, w, tu102), bar0_.read32(nvd::window_caps_source(n, w, tu102)));
  }
  if (tu102) bar0_.set_bits32(nvd::kCapMisc, 1u << 8);
  // 6. IHUB.
  const uint32_t ihub_words = tu102 ? 3u : 4u;
  for (uint32_t i = 0; i < ihub_words; ++i) bar0_.write32(nvd::cap_ihub(i), bar0_.read32(nvd::ihub_caps_source(i)));
  // 7. Lock the capability area.
  bar0_.set_bits32(nvd::kLockCaps, 1u);
  // 8. Instance memory.
  bar0_.write32(nvd::kInst, 8u | target);
  bar0_.write32(nvd::kInstHi, static_cast<uint32_t>(params.instance_address >> 16));
  // 9. Interrupt routing: everything to the host, enables off except CTRL_DISP; channels enable their exceptions when they start.
  bar0_.write32(nvd::kCtrlDispMask, 0x187);
  bar0_.write32(nvd::kCtrlDispEn, 0x187);
  bar0_.write32(nvd::kExcOtherMask, (resources_.head_mask << 16) | 1u);
  bar0_.write32(nvd::kExcOtherEn, 0);
  bar0_.write32(nvd::kExcWindowImmMask, resources_.window_mask);
  bar0_.write32(nvd::kExcWindowImmEn, 0);
  bar0_.write32(nvd::kExcWindowMask, resources_.window_mask);
  bar0_.write32(nvd::kExcWindowEn, 0);
  for (uint32_t h = 0; h < nvd::kMaxHeads; ++h) {
    if (!(resources_.head_mask & (1u << h))) continue;
    bar0_.write32(nvd::head_timing_mask(h), 4);
    bar0_.write32(nvd::head_timing_en(h), 0);
  }
  bar0_.write32(nvd::kOrMask, 0);
  bar0_.write32(nvd::kOrEn, 0);
  return NvEvoStatus::Ok;
}

void NvEvoEngine::fini() {
  switch (chip_.family) {
    case NvEvoFamily::Evo1:
      // 7.2: Linux writes 0 to the status registers; neither it nor xf86-video-nv clears the enables (section 19).
      bar0_.write32(evo1::kIntr1, 0);
      bar0_.write32(evo1::kIntr0, 0);
      break;
    case NvEvoFamily::Evo2: bar0_.write32(evo2::kIntrEnSuper, 0); break;
    case NvEvoFamily::NvDisplay: bar0_.write32(nvd::kCtrlDispEn, 0); break;
    default: break;
  }
  initialized_ = false;
}

// --- Channels (6.3)

uint32_t NvEvoEngine::chan_ctrl_offset(const NvEvoChannelId& channel) const {
  switch (chip_.family) {
    case NvEvoFamily::Evo1: return evo1::chan_ctrl(channel.ctrl);
    case NvEvoFamily::Evo2: return evo2::chan_ctrl(channel.ctrl);
    case NvEvoFamily::NvDisplay: return nvd::chan_ctrl(channel.ctrl);
    default: return 0;
  }
}

void NvEvoEngine::unstick_core(uint32_t ctrl) {
  // A core channel the VBIOS left in a state that never completes a start (6.3 step 1).
  if ((bar0_.read32(ctrl) & 0x009f0000u) == 0x00020000u) bar0_.set_bits32(ctrl, 0x00800000u);
  if ((bar0_.read32(ctrl) & 0x003f0000u) == 0x00030000u) bar0_.set_bits32(ctrl, 0x00600000u);
}

void NvEvoEngine::enable_channel_exceptions(const NvEvoChannelId& channel) { set_channel_exceptions(channel, true); }

void NvEvoEngine::set_channel_exceptions(const NvEvoChannelId& channel, bool on) {
  const auto set = [this, on](uint32_t reg, uint32_t bit) { bar0_.update32(reg, bit, on ? bit : 0u); };
  switch (chip_.family) {
    case NvEvoFamily::Evo1:
      // Error on, awaken off (14.2 / 5.4 INTR_EN_0). Only the DMA channels 0 to 4 have error and awaken bits.
      if (channel.ctrl > 4) break;
      bar0_.update32(evo1::kIntrEn0, 0x00010001u << channel.ctrl, on ? 0x00010000u << channel.ctrl : 0u);
      break;
    case NvEvoFamily::Evo2: set(evo2::kIntrEnExc, 1u << channel.ctrl); break;
    case NvEvoFamily::NvDisplay:
      switch (channel.kind) {
        case NvEvoChannelKind::Core: set(nvd::kExcOtherEn, 1u); break;
        case NvEvoChannelKind::Cursor: set(nvd::kExcOtherEn, 1u << (16 + channel.index)); break;
        case NvEvoChannelKind::Window: set(nvd::kExcWindowEn, 1u << channel.index); break;
        case NvEvoChannelKind::WindowImm: set(nvd::kExcWindowImmEn, 1u << channel.index); break;
        default: break;
      }
      break;
    default: break;
  }
}

NvEvoStatus NvEvoEngine::abandon_start(const NvEvoChannelId& channel, bool dma) {
  // A start that timed out: the channel is not left half enabled (CTRL back to off, PUT writes refused) and its exception interrupt is
  // turned off again, so a channel the caller gives up on raises nothing (6.3, 14.3: "enabled per channel at channel start").
  const uint32_t ctrl = chan_ctrl_offset(channel);
  bar0_.clear_bits32(ctrl, dma ? (bits::kChanEnable | bits::kChanDma | bits::kChanPutEnable) : bits::kChanEnable);
  set_channel_exceptions(channel, false);
  return NvEvoStatus::Timeout;
}

bool NvEvoEngine::wait_nvd_idle(const NvEvoChannelId& channel) {
  if (channel.kind == NvEvoChannelKind::Core) return bar0_.poll32(nvd::kCoreState, 0x001f0000u, 0x000b0000u, time_, kTimeoutUs, kPollUs);
  const uint32_t mask = channel.kind == NvEvoChannelKind::Cursor ? 0x70000u : 0xf0000u;
  return bar0_.poll32(nvd::channel_state(channel.ctrl), mask, 0x40000u, time_, kTimeoutUs, kPollUs);
}

NvEvoStatus NvEvoEngine::start_dma(const NvEvoChannelId& channel, uint64_t push_address, NvEvoMemory push_memory, uint32_t put_bytes) {
  if (!ready()) [[unlikely]] return NvEvoStatus::BadArgument;
  if (nv_evo_channel_is_pio(chip_.family, channel.kind)) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t target = nv_evo_push_target(push_memory);
  if (target == 0 || (push_address & 0xfffu) || (put_bytes & ~0xffcu)) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint64_t push_word = target | (push_address >> 8);
  const bool core = channel.kind == NvEvoChannelKind::Core;
  const uint32_t ctrl = chan_ctrl_offset(channel);
  const NvEvoUserArea user = nv_evo_user_area(chip_, channel);

  if (chip_.family == NvEvoFamily::NvDisplay) {
    if (push_address >> 47) [[unlikely]] return NvEvoStatus::BadArgument;
    enable_channel_exceptions(channel);
    bar0_.write32(nvd::chan_push_lo(channel.ctrl), static_cast<uint32_t>(push_word));
    bar0_.write32(nvd::chan_push_hi(channel.ctrl), static_cast<uint32_t>(push_word >> 32));
    bar0_.write32(nvd::chan_subdevice(channel.ctrl), 1);
    bar0_.write32(nvd::chan_client(channel.ctrl), kNvEvoClientId);
    bar0_.set_bits32(ctrl, bits::kChanPutEnable);
    bar0_.write32(user.offset + 0, put_bytes);
    bar0_.update32(ctrl, 0x13, 0x13);
    if (!wait_nvd_idle(channel)) [[unlikely]] return abandon_start(channel, true);
    return NvEvoStatus::Ok;
  }

  // EVO1 and EVO2: the push word is 32 bits (target | address >> 8).
  if (push_word >> 32) [[unlikely]] return NvEvoStatus::BadArgument;
  enable_channel_exceptions(channel);
  if (core) unstick_core(ctrl);
  if (chip_.family == NvEvoFamily::Evo1) {
    bar0_.write32(evo1::chan_push(channel.ctrl), static_cast<uint32_t>(push_word));
    bar0_.write32(evo1::chan_push2(channel.ctrl), 0x00010000);
    bar0_.write32(evo1::chan_push3(channel.ctrl), channel.ctrl);
  } else {
    const bool gp102 = chip_.gp102_push_registers;
    bar0_.write32(evo2::chan_push(channel.ctrl, gp102), static_cast<uint32_t>(push_word));
    bar0_.write32(evo2::chan_push2(channel.ctrl, gp102), 0x00010000);
    bar0_.write32(evo2::chan_push3(channel.ctrl, gp102), 1);
  }
  bar0_.set_bits32(ctrl, bits::kChanPutEnable);
  bar0_.write32(user.offset + 0, put_bytes);
  bar0_.write32(ctrl, core ? 0x01000013u : 0x00000013u);
  if (!bar0_.poll32(ctrl, bits::kChanBusy, 0, time_, kTimeoutUs, kPollUs)) [[unlikely]] return abandon_start(channel, true);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoEngine::stop_dma(const NvEvoChannelId& channel, uint32_t& saved_put) {
  saved_put = 0;
  if (nv_evo_channel_is_pio(chip_.family, channel.kind)) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t ctrl = chan_ctrl_offset(channel);
  const NvEvoUserArea user = nv_evo_user_area(chip_, channel);
  bool idle;
  if (chip_.family == NvEvoFamily::NvDisplay) {
    bar0_.clear_bits32(ctrl, bits::kChanPutEnable);
    idle = wait_nvd_idle(channel);
    bar0_.clear_bits32(ctrl, bits::kChanDma);
  } else if (chip_.family == NvEvoFamily::Evo1 || chip_.family == NvEvoFamily::Evo2) {
    if (channel.kind == NvEvoChannelKind::Core) {
      bar0_.clear_bits32(ctrl, bits::kChanPutEnable);
    } else {
      bar0_.update32(ctrl, bits::kChanPutEnable | bits::kChanErrCheck, bits::kChanErrCheck);
    }
    bar0_.clear_bits32(ctrl, bits::kChanEnable | bits::kChanDma);
    idle = bar0_.poll32(ctrl, 0x001e0000u, 0, time_, kTimeoutUs, kPollUs);
  } else {
    return NvEvoStatus::Unsupported;
  }
  const uint32_t put = bar0_.read32(user.offset + 0);
  saved_put = all_ones(put) ? 0 : put & 0xffcu;
  if (all_ones(put)) [[unlikely]] return NvEvoStatus::DeviceLost;
  if (!idle) [[unlikely]] return NvEvoStatus::Timeout;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoEngine::start_pio(const NvEvoChannelId& channel) {
  if (!ready()) [[unlikely]] return NvEvoStatus::BadArgument;
  if (!nv_evo_channel_is_pio(chip_.family, channel.kind)) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t ctrl = chan_ctrl_offset(channel);
  enable_channel_exceptions(channel);
  if (chip_.family == NvEvoFamily::NvDisplay) {
    bar0_.write32(ctrl, 1);
    if (!wait_nvd_idle(channel)) [[unlikely]] return abandon_start(channel, false);
    return NvEvoStatus::Ok;
  }
  if (chip_.family == NvEvoFamily::Evo1) {
    bar0_.write32(ctrl, 0x00002000);
    if (!bar0_.poll32(ctrl, 0x30000u, 0, time_, kTimeoutUs, kPollUs)) [[unlikely]] return abandon_start(channel, false);
  }
  bar0_.write32(ctrl, 0x00000001);
  if (!bar0_.poll32(ctrl, 0x30000u, 0x10000u, time_, kTimeoutUs, kPollUs)) [[unlikely]] return abandon_start(channel, false);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoEngine::stop_pio(const NvEvoChannelId& channel) {
  if (!nv_evo_channel_is_pio(chip_.family, channel.kind)) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t ctrl = chan_ctrl_offset(channel);
  if (chip_.family == NvEvoFamily::NvDisplay) {
    bar0_.set_bits32(ctrl, bits::kChanPutEnable);
    const bool idle = wait_nvd_idle(channel);
    bar0_.clear_bits32(ctrl, bits::kChanEnable);
    return idle ? NvEvoStatus::Ok : NvEvoStatus::Timeout;
  }
  bar0_.clear_bits32(ctrl, bits::kChanEnable);
  if (!bar0_.poll32(ctrl, 0x30000u, 0, time_, kTimeoutUs, kPollUs)) [[unlikely]] return NvEvoStatus::Timeout;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoEngine::pio_write(const NvEvoChannelId& channel, uint32_t method, ArrayView<const uint32_t> data) {
  if (!nv_evo_channel_is_pio(chip_.family, channel.kind)) [[unlikely]] return NvEvoStatus::BadArgument;
  const NvEvoUserArea user = nv_evo_user_area(chip_, channel);
  if ((method & 3u) || data.empty() || data.size() > 0x3f || method >= user.size || data.size() * 4 > user.size - method) [[unlikely]]
    return NvEvoStatus::BadArgument;
  const uint32_t wanted = static_cast<uint32_t>(data.size());
  uint32_t free = 0;
  const bool room = driver::IRegisterSpace::poll(time_, kPioFreeTimeoutUs, kPollUs, [&] {
    const uint32_t value = bar0_.read32(user.offset + 8);
    free = all_ones(value) ? 0xffffffffu : value & 0x3fu;
    return all_ones(value) || free >= wanted;
  });
  if (free == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
  if (!room) [[unlikely]] return NvEvoStatus::Timeout;
  uint32_t at = user.offset + method;
  for (const uint32_t word : data) {
    bar0_.write32(at, word);
    at += 4;
  }
  return NvEvoStatus::Ok;
}

void NvEvoEngine::set_awaken(const NvEvoChannelId& channel, bool enable) {
  if (channel.ctrl > 16) return;   // (NVDisplay channel numbers; EVO uses 0 to 16)
  const uint32_t bit = 1u << channel.ctrl;
  switch (chip_.family) {
    case NvEvoFamily::Evo1:
      if (channel.ctrl > 4) break;    // only the DMA channels 0 to 4 have awaken bits (5.4)
      if (enable) bar0_.write32(evo1::kIntr0, bit);   // acknowledge a stale awaken first (5.4)
      bar0_.update32(evo1::kIntrEn0, bit, enable ? bit : 0u);
      break;
    case NvEvoFamily::Evo2:
      if (enable) bar0_.write32(evo2::kIntrAwaken, bit);
      bar0_.update32(evo2::kIntrEnAwaken, bit, enable ? bit : 0u);
      break;
    default: break;
  }
}

}  // namespace hardware::nv_evo
