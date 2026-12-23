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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInterrupts.hpp"

namespace hardware::intel_display_legacy {

namespace {

// Section 14.1 and 14.2 registers that the companion register table does not list (absolute addresses).
inline constexpr reg::Reg kGen2Ier{0x20A0, reg::Base::Absolute, 0, 0, 0, {}};
inline constexpr reg::Reg kGen2Iir{0x20A4, reg::Base::Absolute, 0, 0, 0, {}};
inline constexpr reg::Reg kGen2Imr{0x20A8, reg::Base::Absolute, 0, 0, 0, {}};
inline constexpr reg::Reg kGen2Eir{0x20B0, reg::Base::Absolute, 0, 0, 0, {}};
inline constexpr reg::Reg kGen2Emr{0x20B4, reg::Base::Absolute, 0, 0, 0, {}};
inline constexpr reg::Reg kVlvMasterIer{0x4400C, reg::Base::Absolute, 0, 0, 0, {}};

// GMCH IIR bits (14.1), Valleyview/Cherryview additions (14.2).
inline constexpr uint32_t kIirAsle = 1u << 0;
inline constexpr uint32_t kIirPipeBEvent = 1u << 4;
inline constexpr uint32_t kIirPipeBVblank = 1u << 5;
inline constexpr uint32_t kIirPipeAEvent = 1u << 6;
inline constexpr uint32_t kIirPipeAVblank = 1u << 7;
inline constexpr uint32_t kIirPipeCEventChv = 1u << 9;
inline constexpr uint32_t kIirPlaneBFlip = 1u << 10;
inline constexpr uint32_t kIirPlaneAFlip = 1u << 11;
inline constexpr uint32_t kIirLpeC = 1u << 12;
inline constexpr uint32_t kIirMasterError = 1u << 15;
inline constexpr uint32_t kIirDisplayPort = 1u << 17;
inline constexpr uint32_t kIirMipiA = 1u << 18;
inline constexpr uint32_t kIirMipiC = 1u << 19;
inline constexpr uint32_t kIirLpeA = 1u << 20;
inline constexpr uint32_t kIirLpeB = 1u << 21;
inline constexpr uint32_t kMasterEnable = 1u << 31;   // VLV_MASTER_IER, GEN8_MASTER_IRQ, DEIER (DE_MASTER_IRQ_CONTROL)

constexpr uint32_t gmch_pipe_event_bit(uint8_t pipe) {
  return pipe == 0 ? kIirPipeAEvent : (pipe == 1 ? kIirPipeBEvent : kIirPipeCEventChv);
}

// PIPESTAT (14.1, 14.2): status bit, enable bit and the event each reports.
struct PipestatBit {
  uint32_t event;
  uint8_t status;
  uint8_t enable;
};
inline constexpr PipestatBit kPipestatGen2[] = {
    {kPipeVblank, 1, 17}, {kPipeLineCompare, 8, 24}, {kPipeVsync, 9, 25}, {kPipeCrcDone, 12, 28}, {kPipeCrcError, 13, 29}};
inline constexpr PipestatBit kPipestatGen3[] = {{kPipeVblank, 1, 17},  {kPipeLineCompare, 8, 24}, {kPipeVsync, 9, 25},
                                                {kPipeCrcDone, 12, 28}, {kPipeCrcError, 13, 29},  {kPipeDpst, 7, 23}};
inline constexpr PipestatBit kPipestatGen4[] = {{kPipeVblank, 2, 18},  {kPipeLineCompare, 8, 24}, {kPipeVsync, 9, 25},
                                                {kPipeCrcDone, 12, 28}, {kPipeCrcError, 13, 29},  {kPipeDpst, 7, 23}};
inline constexpr PipestatBit kPipestatVlv[] = {{kPipeVblank, 2, 18},          {kPipeLineCompare, 8, 24},     {kPipeVsync, 9, 25},
                                               {kPipeCrcDone, 12, 28},         {kPipeCrcError, 13, 29},       {kPipePrimaryFlipDone, 10, 26},
                                               {kPipeSpriteFlipDone, 14, 22},  {kPipeSprite1FlipDone, 15, 30}};
inline constexpr uint32_t kPipestatUnderrun = 1u << 31;
inline constexpr uint32_t kPipestatGmbusStatus = 1u << 11, kPipestatGmbusEnable = 1u << 27;      // pipe A, Gen4+ and VLV/CHV
inline constexpr uint32_t kPipestatBlcStatus = 1u << 6, kPipestatBlcEnable = 1u << 22;          // legacy backlight (ASLE), GMCH

struct PipestatTable {
  const PipestatBit* bits;
  uint8_t count;
};
PipestatTable pipestat_table(Platform platform) {
  if (is_vlv_or_chv(platform)) return {kPipestatVlv, sizeof(kPipestatVlv) / sizeof(kPipestatVlv[0])};
  if (is_gen2(platform)) return {kPipestatGen2, sizeof(kPipestatGen2) / sizeof(kPipestatGen2[0])};
  if (is_gen3(platform)) return {kPipestatGen3, sizeof(kPipestatGen3) / sizeof(kPipestatGen3[0])};
  return {kPipestatGen4, sizeof(kPipestatGen4) / sizeof(kPipestatGen4[0])};
}

// DE bits per pipe (14.3, 14.4). 0xFF: the layout has no bit for the event on that pipe.
struct PipeBit {
  uint32_t event;
  uint8_t bit[kMaxPipes];
};
inline constexpr PipeBit kIlkDeBits[] = {
    {kPipeVblank, {7, 15, 0xFF}},       {kPipeEvenField, {6, 14, 0xFF}},       {kPipeOddField, {5, 13, 0xFF}},
    {kPipeLineCompare, {4, 12, 0xFF}},  {kPipeVsync, {3, 11, 0xFF}},           {kPipeCrcDone, {2, 10, 0xFF}},
    {kPipeFifoUnderrun, {0, 8, 0xFF}},  {kPipePrimaryFlipDone, {26, 27, 0xFF}}, {kPipeSpriteFlipDone, {28, 29, 0xFF}},
};
inline constexpr PipeBit kIvbDeBits[] = {
    {kPipeVblank, {0, 5, 10}}, {kPipePrimaryFlipDone, {3, 8, 13}}, {kPipeSpriteFlipDone, {4, 9, 14}}};
inline constexpr PipeBit kBdwPipeBits[] = {
    {kPipeVblank, {0, 0, 0}},          {kPipeVsync, {1, 1, 1}},          {kPipeLineCompare, {2, 2, 2}},
    {kPipePrimaryFlipDone, {4, 4, 4}}, {kPipeSpriteFlipDone, {5, 5, 5}}, {kPipeCrcDone, {28, 28, 28}},
    {kPipeCrcError, {29, 29, 29}},     {kPipeFifoUnderrun, {31, 31, 31}}};
inline constexpr uint32_t kBdwPipeFaults = reg::kGen8PipePrimaryFault | reg::kGen8PipeSpriteFault | reg::kGen8PipeCursorFault;

// Ironlake/Sandy Bridge DE device bits.
inline constexpr uint32_t kIlkDeGse = 1u << 18, kIlkDePortAHotplug = 1u << 19, kIlkDeAuxA = 1u << 20, kIlkDePch = 1u << 21,
                          kIlkDePoison = 1u << 23, kIlkDeGttFault = 1u << 24, kIlkDePcu = 1u << 25;
// Ivy Bridge/Haswell DE device bits.
inline constexpr uint32_t kIvbDePsr = 1u << 19, kIvbDeAuxA = 1u << 26, kIvbDePortAHotplug = 1u << 27, kIvbDePch = 1u << 28,
                          kIvbDeGse = 1u << 29, kIvbDeErrInt = 1u << 30;
// GEN7_ERR_INT (14.3).
constexpr uint32_t err_int_underrun(uint8_t pipe) { return 1u << (3 * pipe); }
constexpr uint32_t err_int_crc_done(uint8_t pipe) { return 1u << (3 * pipe + 2); }
inline constexpr uint32_t kErrIntUnclaimed = 1u << 13;
inline constexpr uint32_t kErrIntPlaneFaults = 0x1FFu << 15;
inline constexpr uint32_t kErrIntPoison = 1u << 31;
// Broadwell groups (14.4).
inline constexpr uint32_t kBdwMasterGt = 0x7Fu, kBdwMasterPcu = 1u << 30;
inline constexpr uint32_t kBdwPortAuxA = 1u << 0, kBdwPortAHotplug = 1u << 3;
constexpr uint32_t bdw_master_pipe(uint8_t pipe) { return 1u << (16 + pipe); }

// SDE (14.3). IBX and CPT/PPT/LPT layouts.
struct SdeBits {
  uint32_t gmbus, aux[3], hotplug[3], crt, sdvo_b, fdi[3], poison, error;
};
inline constexpr SdeBits kIbxSde{1u << 24, {1u << 13, 1u << 14, 1u << 15}, {1u << 8, 1u << 9, 1u << 10}, 1u << 11, 1u << 6,
                                 {1u << 16, 1u << 17, 0}, 1u << 19, 0};
inline constexpr SdeBits kCptSde{1u << 17, {1u << 25, 1u << 26, 1u << 27}, {1u << 21, 1u << 22, 1u << 23}, 1u << 19, 1u << 18,
                                 {1u << 0, 1u << 4, 1u << 8}, 0, 1u << 16};
constexpr uint32_t ibx_trans_underrun(uint8_t t) { return 1u << (3 * t); }
constexpr uint32_t ibx_trans_crc_error(uint8_t t) { return 1u << (3 * t + 1); }
constexpr uint32_t ibx_trans_crc_done(uint8_t t) { return 1u << (3 * t + 2); }
constexpr uint32_t serr_underrun(uint8_t t) { return 1u << (3 * t); }

// PORT_HOTPLUG_EN bits (12.18) per pin; 0: not on PORT_HOTPLUG_EN.
inline constexpr uint32_t kGmchHotplugEnable[kHotplugPins] = {
    0, reg::kPortbHotplugIntEn, reg::kPortcHotplugIntEn, reg::kPortdHotplugIntEn, reg::kCrtHotplugIntEn, reg::kTvHotplugIntEn,
    reg::kSdvobHotplugIntEn, reg::kSdvocHotplugIntEn};
// PORT_HOTPLUG_STAT: ports B/C/D long/short pulses at 18:17, 20:19, 22:21; CRT 11; TV 10; AUX B/C/D 6:4.
inline constexpr uint32_t kStatPortsBcd = 0x7E0000u;
inline constexpr uint32_t kStatCrt = reg::kCrtHotplugIntStatus;
inline constexpr uint32_t kStatTv = reg::kTvHotplugIntStatus;
inline constexpr uint32_t kStatAuxBcd = 0x70u;
inline constexpr uint32_t kPortHotplugClearTries = 10;

// PCH_PORT_HOTPLUG (12.18): enable, pulse duration and status fields of B, C, D.
inline constexpr uint32_t kPchHotplugEnable[3] = {reg::kPortbHotplugEnable, reg::kPortcHotplugEnable, reg::kPortdHotplugEnable};
inline constexpr uint32_t kPchHotplugStatusShift[3] = {0, 8, 16};
inline constexpr uint32_t kPchHotplugFields = 0x001F1F1Fu;   // enable, duration and status of B (4:0), C (12:8), D (20:16)
inline constexpr uint32_t kPchHotplugStatus = 0x00030303u;
// DIGITAL_PORT_HOTPLUG_CNTRL.
inline constexpr uint32_t kPortAStatus = 0x3u;
inline constexpr uint32_t kPortAFields = 0x1Fu;
// PCH ADPA hotplug configuration (12.11): ENABLE | PERIOD_128 | WARMUP_10MS | SAMPLE_4S | VOLTAGE_50 | VOLREF_325MV, in bits 23:16.
inline constexpr uint32_t kAdpaHotplugFields = 0x00FF0000u;
inline constexpr uint32_t kAdpaHotplugConfig = reg::kAdpaCrtHotplugEnable | reg::kAdpaCrtHotplugPeriod128 | reg::kAdpaCrtHotplugWarmup10MS |
                                               reg::kAdpaCrtHotplugSample4S | reg::kAdpaCrtHotplugVoltage50 |
                                               reg::kAdpaCrtHotplugVolref325MV;

constexpr uint16_t pin(HotplugPin p) { return static_cast<uint16_t>(1u << p); }

uint32_t load(const uint32_t* p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }

// `value` when `condition` holds, else 0, without a branch.
constexpr uint32_t bit_if(bool condition, uint32_t value) { return value & (0u - static_cast<uint32_t>(condition)); }

}  // namespace

bool DisplayEvents::any() const {
  uint32_t bits = device | hotplug_long | hotplug_short | pch_underrun | pch_crc_done | pch_crc_error | error_status;
  for (const uint32_t p : pipe) bits |= p;
  return bits != 0;
}

InterruptLayout interrupt_layout(Platform platform) {
  if (is_vlv_or_chv(platform)) return InterruptLayout::Vlv;
  if (platform == Platform::Broadwell) return InterruptLayout::Bdw;
  if (platform == Platform::IvyBridge || platform == Platform::Haswell) return InterruptLayout::Ivb;
  if (platform == Platform::Ironlake || platform == Platform::SandyBridge) return InterruptLayout::Ilk;
  return InterruptLayout::Gmch;
}

DisplayInterrupts::DisplayInterrupts(const DisplayIo& io, const InterruptConfig& config)
    : io_(io),
      config_(config),
      caps_(capabilities(io.chip())),
      layout_(interrupt_layout(io.platform())),
      pipes_(io.map().pipes()),
      gen2_(is_gen2(io.platform())),
      has_pch_(is_pch_split(io.platform()) && io.chip().pch != Pch::None),
      cpt_sde_(io.chip().pch != Pch::IbexPeak) {
  static_assert(sizeof(Pending) <= kCacheLineSeparation, "pending events fit their separated block");
}

// --- register helpers -----------------------------------------------------------------------------------------------------------

void DisplayInterrupts::shadow_update(uint32_t* shadow, uint32_t clear, uint32_t set) {
  uint32_t old = __atomic_load_n(shadow, __ATOMIC_RELAXED);
  while (!__atomic_compare_exchange_n(shadow, &old, (old & ~clear) | set, true, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
  }
}

bool DisplayInterrupts::is_mask_shadow(const uint32_t* shadow) const {
  bool mask = shadow == &main_imr_ || shadow == &sde_imr_ || shadow == &gen8_port_imr_ || shadow == &gen8_misc_imr_;
  for (const uint32_t& pipe_imr : gen8_pipe_imr_) mask |= shadow == &pipe_imr;
  return mask;
}

void DisplayInterrupts::publish(uint32_t address, const uint32_t* shadow, uint32_t first_extra, bool narrow) const {
  // Package C8 (15.5): the masks stay at their parked values; unpark writes the shadows.
  if (__atomic_load_n(&parked_, __ATOMIC_ACQUIRE) && is_mask_shadow(shadow)) return;
  uint32_t value = load(shadow);
  uint32_t extra = first_extra;
  for (;;) {
    if (narrow) {
      io_.mmio().write16(address, static_cast<uint16_t>(value | extra));
    } else {
      io_.mmio().write32(address, value | extra);
    }
    extra = 0;
    // Another writer changed the shadow while this one wrote: its value may have been overwritten, so write the newest one.
    const uint32_t again = load(shadow);
    if (again == value) return;
    value = again;
  }
}

uint32_t DisplayInterrupts::main_read(const reg::Reg& r) const {
  return gen2_ ? io_.mmio().read16(io_.address(r)) : io_.read(r);
}

void DisplayInterrupts::main_write(const reg::Reg& r, uint32_t value) const {
  if (gen2_) {
    io_.mmio().write16(io_.address(r), static_cast<uint16_t>(value));
  } else {
    io_.write(r, value);
  }
}

void DisplayInterrupts::publish_main_imr() const {
  const reg::Reg& imr = layout_ == InterruptLayout::Gmch ? kGen2Imr : (layout_ == InterruptLayout::Vlv ? reg::kVlvImr : reg::kDeimr);
  publish(io_.address(imr), &main_imr_, 0, gen2_);
}

uint8_t DisplayInterrupts::pch_transcoders() const {
  if (!has_pch_) return 0;
  const Pch pch = io_.chip().pch;
  if (pch == Pch::LynxPointH || pch == Pch::LynxPointLp) return 1;   // LPT has transcoder A only (section 12.10)
  return pipes_;
}

uint32_t DisplayInterrupts::port_hotplug_status_mask() const {
  const Platform p = io_.platform();
  uint32_t mask = kStatCrt;
  if ((caps_.outputs & kOutputTv) != 0) mask |= kStatTv;
  if (is_g4x(p) || is_vlv_or_chv(p)) {
    mask |= kStatPortsBcd | kStatAuxBcd;
    if (is_g4x(p)) mask |= reg::kSdvobHotplugIntStatusG4x | reg::kSdvocHotplugIntStatusG4x;
  } else if (is_gen4(p)) {
    mask |= reg::kSdvobHotplugIntStatusI965 | reg::kSdvocHotplugIntStatusI965;
  } else {
    mask |= reg::kSdvobHotplugIntStatusI915 | reg::kSdvocHotplugIntStatusI915;
  }
  return mask;
}

// --- event bit mapping ------------------------------------------------------------------------------------------------------------

uint32_t DisplayInterrupts::supported_pipe_events() const {
  uint32_t events = 0;
  switch (layout_) {
    case InterruptLayout::Gmch:
    case InterruptLayout::Vlv: {
      const PipestatTable table = pipestat_table(io_.platform());
      for (uint8_t i = 0; i < table.count; ++i) events |= table.bits[i].event;
      if (gen2_ || is_gen3(io_.platform())) events |= kPipeFlipPending | kPipeDirectVblank;
      break;
    }
    case InterruptLayout::Ilk:
      for (const PipeBit& b : kIlkDeBits) events |= b.event;
      break;
    case InterruptLayout::Ivb:
      for (const PipeBit& b : kIvbDeBits) events |= b.event;
      events |= kPipeCrcDone;   // GEN7_ERR_INT 3n+2, filtered in software
      break;
    case InterruptLayout::Bdw:
      for (const PipeBit& b : kBdwPipeBits) events |= b.event;
      break;
  }
  return events & ~kPipeFifoUnderrun;
}

uint32_t DisplayInterrupts::pipestat_enables_for(uint8_t, uint32_t events) const {
  const PipestatTable table = pipestat_table(io_.platform());
  uint32_t enables = 0;
  for (uint8_t i = 0; i < table.count; ++i) {
    if ((events & table.bits[i].event) != 0) enables |= 1u << table.bits[i].enable;
  }
  return enables;
}

uint32_t DisplayInterrupts::pipe_mask_bits(uint8_t pipe, uint32_t events) const {
  uint32_t bits = 0;
  auto collect = [&](const PipeBit* table, size_t count) {
    for (size_t i = 0; i < count; ++i) {
      if ((events & table[i].event) != 0 && table[i].bit[pipe] != 0xFF) bits |= 1u << table[i].bit[pipe];
    }
  };
  switch (layout_) {
    case InterruptLayout::Ilk: collect(kIlkDeBits, sizeof(kIlkDeBits) / sizeof(kIlkDeBits[0])); break;
    case InterruptLayout::Ivb: collect(kIvbDeBits, sizeof(kIvbDeBits) / sizeof(kIvbDeBits[0])); break;
    case InterruptLayout::Bdw: collect(kBdwPipeBits, sizeof(kBdwPipeBits) / sizeof(kBdwPipeBits[0])); break;
    case InterruptLayout::Gmch:
    case InterruptLayout::Vlv:
      // Gen2/Gen3 direct IIR bits.
      if ((events & kPipeFlipPending) != 0) bits |= pipe == 0 ? kIirPlaneAFlip : kIirPlaneBFlip;
      if ((events & kPipeDirectVblank) != 0) bits |= pipe == 0 ? kIirPipeAVblank : kIirPipeBVblank;
      break;
  }
  return bits;
}

// --- install / uninstall ----------------------------------------------------------------------------------------------------------

void DisplayInterrupts::reset_registers() {
  const uint32_t all = gen2_ ? 0xFFFFu : 0xFFFFFFFFu;
  auto reset_group = [&](const reg::Reg& imr, const reg::Reg& ier, const reg::Reg& iir, uint32_t index) {
    if (gen2_) {   // Gen2: only the 16-bit GEN2 group exists
      main_write(imr, all);
      main_write(ier, 0);
      // The IIR can hold a second queued event behind the first: clear it twice (reference driver, gen3_irq_reset).
      main_write(iir, all);
      (void)main_read(iir);
      main_write(iir, all);
      (void)main_read(iir);
      return;
    }
    io_.write(imr, 0xFFFFFFFFu, index);
    io_.write(ier, 0, index);
    io_.write(iir, 0xFFFFFFFFu, index);
    io_.post(iir, index);
    io_.write(iir, 0xFFFFFFFFu, index);
    io_.post(iir, index);
  };
  auto reset_pipestat = [&]() {
    for (uint8_t p = 0; p < pipes_; ++p) io_.write(reg::kPipestat, kPipestatUnderrun | 0xFFFFu, p);
  };
  auto reset_port_hotplug = [&]() {
    if (!caps_.gmch_hotplug) return;
    io_.write(reg::kPortHotplugEn, 0);
    io_.write(reg::kPortHotplugStat, io_.read(reg::kPortHotplugStat));
  };
  auto reset_sde = [&]() {
    if (!has_pch_) return;
    reset_group(reg::kSdeimr, reg::kSdeier, reg::kSdeiir, 0);
    if (cpt_sde_) io_.write(reg::kSerrInt, 0xFFFFFFFFu);
  };

  switch (layout_) {
    case InterruptLayout::Gmch:
      reset_group(kGen2Imr, kGen2Ier, kGen2Iir, 0);
      reset_pipestat();
      reset_port_hotplug();
      break;
    case InterruptLayout::Vlv:
      reset_group(reg::kVlvImr, reg::kVlvIer, reg::kVlvIir, 0);
      reset_pipestat();
      reset_port_hotplug();
      break;
    case InterruptLayout::Ilk:
    case InterruptLayout::Ivb:
      reset_group(reg::kDeimr, reg::kDeier, reg::kDeiir, 0);
      if (layout_ == InterruptLayout::Ivb) io_.write(reg::kGen7ErrInt, 0xFFFFFFFFu);
      reset_sde();
      break;
    case InterruptLayout::Bdw:
      for (uint8_t p = 0; p < pipes_; ++p) reset_group(reg::kGen8DePipeImr, reg::kGen8DePipeIer, reg::kGen8DePipeIir, p);
      reset_group(reg::kGen8DePortImr, reg::kGen8DePortIer, reg::kGen8DePortIir, 0);
      reset_group(reg::kGen8DeMiscImr, reg::kGen8DeMiscIer, reg::kGen8DeMiscIir, 0);
      reset_sde();
      break;
  }
}

void DisplayInterrupts::install() {
  const Platform p = io_.platform();
  const bool asle_gmch = config_.asle && io_.chip().mobile && !gen2_;

  // Master enable off while the groups are reset.
  switch (layout_) {
    case InterruptLayout::Vlv:
      io_.write(p == Platform::Cherryview ? reg::kGen8MasterIrq : kVlvMasterIer, 0);
      break;
    case InterruptLayout::Bdw:
      io_.write(reg::kGen8MasterIrq, 0);
      break;
    default:
      break;
  }
  reset_registers();

  __atomic_store_n(&underrun_enabled_, (1u << pipes_) - 1u, __ATOMIC_RELEASE);
  __atomic_store_n(&pch_underrun_enabled_, (1u << pch_transcoders()) - 1u, __ATOMIC_RELEASE);
  for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) {
    __atomic_store_n(&pipe_events_[pipe], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&pipestat_enables_[pipe], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gen8_pipe_imr_[pipe], ~0u, __ATOMIC_RELEASE);
  }

  // Every source this unit may ever unmask goes into IER; IMR then selects.
  uint32_t optional_pipe_bits = 0;
  for (uint8_t pipe = 0; pipe < pipes_; ++pipe) optional_pipe_bits |= pipe_mask_bits(pipe, supported_pipe_events() | kPipeFifoUnderrun);

  switch (layout_) {
    case InterruptLayout::Gmch:
    case InterruptLayout::Vlv: {
      uint32_t always = 0;
      for (uint8_t pipe = 0; pipe < pipes_; ++pipe) always |= gmch_pipe_event_bit(pipe);
      if (layout_ == InterruptLayout::Gmch) {
        always |= kIirMasterError | config_.gmch_gt_bits;
        if (caps_.gmch_hotplug) always |= kIirDisplayPort;
        if (asle_gmch) always |= kIirAsle;
      } else {
        always |= kIirDisplayPort;
      }
      main_ier_ = always | optional_pipe_bits;
      __atomic_store_n(&main_imr_, ~always & (gen2_ ? 0xFFFFu : 0xFFFFFFFFu), __ATOMIC_RELEASE);
      // PIPESTAT: GMBUS on pipe A (Gen4 and later, VLV/CHV), the legacy backlight request (ASLE) on pipe B (Gen3) or A and B (Gen4).
      if (!gen2_ && !is_gen3(p)) shadow_update(&pipestat_enables_[0], 0, kPipestatGmbusEnable);
      if (asle_gmch && layout_ == InterruptLayout::Gmch) {
        if (pipes_ > 1) shadow_update(&pipestat_enables_[1], 0, kPipestatBlcEnable);
        if (is_gen4(p)) shadow_update(&pipestat_enables_[0], 0, kPipestatBlcEnable);
      }
      for (uint8_t pipe = 0; pipe < pipes_; ++pipe) publish(io_.address(reg::kPipestat, pipe), &pipestat_enables_[pipe], 0);
      const reg::Reg& ier = layout_ == InterruptLayout::Gmch ? kGen2Ier : reg::kVlvIer;
      main_write(ier, main_ier_);
      publish_main_imr();
      break;
    }
    case InterruptLayout::Ilk:
    case InterruptLayout::Ivb: {
      const bool ivb = layout_ == InterruptLayout::Ivb;
      uint32_t always = ivb ? (kIvbDeErrInt | kIvbDeAuxA) : (kIlkDeAuxA | kIlkDePoison);
      if (has_pch_) always |= ivb ? kIvbDePch : kIlkDePch;
      if (config_.asle) always |= ivb ? kIvbDeGse : kIlkDeGse;
      if (!ivb) always |= pipe_mask_bits(0, kPipeFifoUnderrun) | pipe_mask_bits(1, kPipeFifoUnderrun);
      uint32_t optional = optional_pipe_bits | (ivb ? kIvbDePortAHotplug : kIlkDePortAHotplug);
      if (p == Platform::Haswell) optional |= kIvbDePsr;
      if (!ivb) optional |= kIlkDeGttFault | kIlkDePcu;
      main_ier_ = always | optional;
      __atomic_store_n(&main_imr_, ~always, __ATOMIC_RELEASE);
      break;
    }
    case InterruptLayout::Bdw: {
      gen8_pipe_ier_ = kBdwPipeFaults;
      for (const PipeBit& b : kBdwPipeBits) gen8_pipe_ier_ |= 1u << b.bit[0];
      for (uint8_t pipe = 0; pipe < pipes_; ++pipe) {
        __atomic_store_n(&gen8_pipe_imr_[pipe], ~(reg::kGen8PipeFifoUnderrun | kBdwPipeFaults), __ATOMIC_RELEASE);
      }
      gen8_port_ier_ = kBdwPortAuxA | kBdwPortAHotplug;
      __atomic_store_n(&gen8_port_imr_, ~kBdwPortAuxA, __ATOMIC_RELEASE);
      gen8_misc_ier_ = reg::kGen8DeMiscGse | reg::kGen8DeEdpPsr;
      __atomic_store_n(&gen8_misc_imr_, config_.asle ? ~reg::kGen8DeMiscGse : ~0u, __ATOMIC_RELEASE);
      restore_pipe_groups(static_cast<uint8_t>((1u << pipes_) - 1u));
      io_.write(reg::kGen8DePortIer, gen8_port_ier_);
      publish(io_.address(reg::kGen8DePortImr), &gen8_port_imr_, 0);
      io_.write(reg::kGen8DeMiscIer, gen8_misc_ier_);
      publish(io_.address(reg::kGen8DeMiscImr), &gen8_misc_imr_, 0);
      break;
    }
  }

  if (has_pch_) {
    const SdeBits& sde = cpt_sde_ ? kCptSde : kIbxSde;
    uint32_t always = sde.gmbus | sde.aux[0] | sde.aux[1] | sde.aux[2];
    if (cpt_sde_) {
      always |= sde.error;
    } else {
      always |= sde.poison | ibx_trans_underrun(0) | ibx_trans_underrun(1);
    }
    uint32_t optional = sde.hotplug[0] | sde.hotplug[1] | sde.hotplug[2] | sde.crt | sde.sdvo_b;
    if (!cpt_sde_) optional |= ibx_trans_crc_done(0) | ibx_trans_crc_done(1) | ibx_trans_crc_error(0) | ibx_trans_crc_error(1);
    sde_ier_ = always | optional;
    __atomic_store_n(&sde_imr_, ~always, __ATOMIC_RELEASE);
    io_.write(reg::kSdeier, sde_ier_);
    publish(io_.address(reg::kSdeimr), &sde_imr_, 0);
  }

  // Hotplug configuration as last asked (reset cleared it).
  apply_hotplug(hotplug_pins());

  switch (layout_) {
    case InterruptLayout::Ilk:
    case InterruptLayout::Ivb:
      publish_main_imr();
      io_.write(reg::kDeier, main_ier_ | kMasterEnable);
      break;
    case InterruptLayout::Vlv:
      io_.write(p == Platform::Cherryview ? reg::kGen8MasterIrq : kVlvMasterIer, kMasterEnable);
      break;
    case InterruptLayout::Bdw:
      io_.write(reg::kGen8MasterIrq, kMasterEnable);
      break;
    case InterruptLayout::Gmch:
      break;
  }
}

void DisplayInterrupts::uninstall() {
  const Platform p = io_.platform();
  switch (layout_) {
    case InterruptLayout::Vlv: io_.write(p == Platform::Cherryview ? reg::kGen8MasterIrq : kVlvMasterIer, 0); break;
    case InterruptLayout::Bdw: io_.write(reg::kGen8MasterIrq, 0); break;
    case InterruptLayout::Ilk:
    case InterruptLayout::Ivb: io_.write(reg::kDeier, 0); break;
    case InterruptLayout::Gmch: main_write(kGen2Ier, 0); break;
  }
  __atomic_store_n(&hotplug_pins_, uint16_t{0}, __ATOMIC_RELEASE);
  apply_hotplug(0);
  reset_registers();
  for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) {
    __atomic_store_n(&pipe_events_[pipe], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&pipestat_enables_[pipe], 0u, __ATOMIC_RELEASE);
  }
  __atomic_store_n(&main_imr_, ~0u, __ATOMIC_RELEASE);
  __atomic_store_n(&sde_imr_, ~0u, __ATOMIC_RELEASE);
}

void DisplayInterrupts::restore_pipe_groups(uint8_t pipes) {
  if (layout_ != InterruptLayout::Bdw) return;
  for (uint8_t pipe = 0; pipe < pipes_; ++pipe) {
    if ((pipes & (1u << pipe)) == 0) continue;
    io_.write(reg::kGen8DePipeIer, gen8_pipe_ier_, pipe);
    publish(io_.address(reg::kGen8DePipeImr, pipe), &gen8_pipe_imr_[pipe], 0);
  }
}

// --- package C8 (15.5) -----------------------------------------------------------------------------------------------------------

DisplayStatus DisplayInterrupts::park_for_package_c8() {
  if ((layout_ != InterruptLayout::Ivb && layout_ != InterruptLayout::Bdw) || !is_ddi(io_.platform()) || !has_pch_) [[unlikely]] {
    return DisplayStatus::WrongPlatform;
  }
  if (parked()) return DisplayStatus::Ok;
  __atomic_store_n(&parked_, true, __ATOMIC_RELEASE);

  // CPU display: everything masked (Haswell keeps the PCH event, through which the B to D hotplug arrives), status cleared.
  if (layout_ == InterruptLayout::Ivb) {
    io_.write(reg::kDeimr, ~kIvbDePch);
    io_.post(reg::kDeimr);
    io_.write(reg::kGen7ErrInt, 0xFFFFFFFFu);
    io_.write(reg::kDeiir, ~kIvbDePch);
    io_.post(reg::kDeiir);
  } else {
    for (uint8_t pipe = 0; pipe < pipes_; ++pipe) {
      io_.write(reg::kGen8DePipeImr, 0xFFFFFFFFu, pipe);
      io_.write(reg::kGen8DePipeIir, 0xFFFFFFFFu, pipe);
    }
    io_.write(reg::kGen8DePortImr, 0xFFFFFFFFu);
    io_.write(reg::kGen8DePortIir, 0xFFFFFFFFu);
    io_.write(reg::kGen8DeMiscImr, 0xFFFFFFFFu);
    io_.write(reg::kGen8DeMiscIir, 0xFFFFFFFFu);
    io_.post(reg::kGen8DeMiscIir);
  }
  // DDI A hotplug detection off; its status (write-one-to-clear) is cleared by the same write.
  if ((hotplug_pins_supported() & pin(kHotplugA)) != 0) {
    io_.write(reg::kDigitalPortHotplugCntrl, io_.read(reg::kDigitalPortHotplugCntrl) & ~reg::kDigitalPortaHotplugEnable);
  }

  // PCH: only the enabled hotplug detections of B, C and D stay unmasked.
  const SdeBits& sde = cpt_sde_ ? kCptSde : kIbxSde;
  const uint16_t pins = hotplug_pins();
  uint32_t keep = 0;
  for (uint8_t port = 0; port < 3; ++port) {
    if ((pins & pin(static_cast<HotplugPin>(kHotplugB + port))) != 0) keep |= sde.hotplug[port];
  }
  io_.write(reg::kSdeimr, ~keep);
  io_.post(reg::kSdeimr);
  if (cpt_sde_) io_.write(reg::kSerrInt, 0xFFFFFFFFu);
  io_.write(reg::kSdeiir, ~keep);
  io_.post(reg::kSdeiir);

  // The PCH display interrupt line must read 0 for C8 to be entered.
  if ((io_.read(reg::kSdeiir) & keep) != 0) {
    unpark_after_package_c8();
    return DisplayStatus::WrongState;
  }
  return DisplayStatus::Ok;
}

void DisplayInterrupts::unpark_after_package_c8() {
  if (!parked()) return;
  __atomic_store_n(&parked_, false, __ATOMIC_RELEASE);
  if (layout_ == InterruptLayout::Ivb) {
    publish_main_imr();
  } else {
    restore_pipe_groups(static_cast<uint8_t>((1u << pipes_) - 1u));
    publish(io_.address(reg::kGen8DePortImr), &gen8_port_imr_, 0);
    publish(io_.address(reg::kGen8DeMiscImr), &gen8_misc_imr_, 0);
  }
  publish(io_.address(reg::kSdeimr), &sde_imr_, 0);
  // The hotplug detection again (PCH_PORT_HOTPLUG, DDI A, the CRT on the PCH DAC) and its masks.
  apply_hotplug(hotplug_pins());
}

// --- pipe events, underruns -------------------------------------------------------------------------------------------------------

DisplayStatus DisplayInterrupts::enable_pipe_events(uint8_t pipe, uint32_t events) {
  if (pipe >= pipes_ || (events & ~supported_pipe_events()) != 0) [[unlikely]] return DisplayStatus::InvalidArgument;
  __atomic_fetch_or(&pipe_events_[pipe], events, __ATOMIC_ACQ_REL);
  switch (layout_) {
    case InterruptLayout::Gmch:
    case InterruptLayout::Vlv: {
      const uint32_t enables = pipestat_enables_for(pipe, events);
      const uint32_t newly = enables & ~load(&pipestat_enables_[pipe]);
      shadow_update(&pipestat_enables_[pipe], 0, enables);
      // Clear the stale status of the events switched on now (enable bit n + 16 has its status at bit n, except the VLV sprite bits).
      uint32_t stale = 0;
      const PipestatTable table = pipestat_table(io_.platform());
      for (uint8_t i = 0; i < table.count; ++i) {
        if ((newly & (1u << table.bits[i].enable)) != 0) stale |= 1u << table.bits[i].status;
      }
      publish(io_.address(reg::kPipestat, pipe), &pipestat_enables_[pipe], stale);
      const uint32_t direct = pipe_mask_bits(pipe, events);
      if (direct != 0) {
        shadow_update(&main_imr_, direct, 0);
        publish_main_imr();
      }
      break;
    }
    case InterruptLayout::Ilk:
    case InterruptLayout::Ivb:
      shadow_update(&main_imr_, pipe_mask_bits(pipe, events), 0);
      publish_main_imr();
      break;
    case InterruptLayout::Bdw:
      shadow_update(&gen8_pipe_imr_[pipe], pipe_mask_bits(pipe, events), 0);
      publish(io_.address(reg::kGen8DePipeImr, pipe), &gen8_pipe_imr_[pipe], 0);
      break;
  }
  return DisplayStatus::Ok;
}

DisplayStatus DisplayInterrupts::disable_pipe_events(uint8_t pipe, uint32_t events) {
  if (pipe >= pipes_ || (events & ~supported_pipe_events()) != 0) [[unlikely]] return DisplayStatus::InvalidArgument;
  __atomic_fetch_and(&pipe_events_[pipe], ~events, __ATOMIC_ACQ_REL);
  switch (layout_) {
    case InterruptLayout::Gmch:
    case InterruptLayout::Vlv: {
      shadow_update(&pipestat_enables_[pipe], pipestat_enables_for(pipe, events), 0);
      publish(io_.address(reg::kPipestat, pipe), &pipestat_enables_[pipe], 0);
      const uint32_t direct = pipe_mask_bits(pipe, events);
      if (direct != 0) {
        shadow_update(&main_imr_, 0, direct);
        publish_main_imr();
      }
      break;
    }
    case InterruptLayout::Ilk:
    case InterruptLayout::Ivb:
      shadow_update(&main_imr_, 0, pipe_mask_bits(pipe, events));
      publish_main_imr();
      break;
    case InterruptLayout::Bdw:
      shadow_update(&gen8_pipe_imr_[pipe], 0, pipe_mask_bits(pipe, events));
      publish(io_.address(reg::kGen8DePipeImr, pipe), &gen8_pipe_imr_[pipe], 0);
      break;
  }
  return DisplayStatus::Ok;
}

uint32_t DisplayInterrupts::enabled_pipe_events(uint8_t pipe) const {
  return pipe < kMaxPipes ? load(&pipe_events_[pipe]) : 0;
}

bool DisplayInterrupts::underrun_reporting(uint8_t pipe) const {
  return pipe < kMaxPipes && (load(&underrun_enabled_) & (1u << pipe)) != 0;
}

void DisplayInterrupts::update_err_int_mask() {
  const uint32_t all = (1u << pipes_) - 1u;
  const bool every = (load(&underrun_enabled_) & all) == all;
  shadow_update(&main_imr_, every ? kIvbDeErrInt : 0, every ? 0 : kIvbDeErrInt);
  publish_main_imr();
}

void DisplayInterrupts::update_serr_mask() {
  const uint32_t all = (1u << pch_transcoders()) - 1u;
  const bool every = (load(&pch_underrun_enabled_) & all) == all;
  shadow_update(&sde_imr_, every ? kCptSde.error : 0, every ? 0 : kCptSde.error);
  publish(io_.address(reg::kSdeimr), &sde_imr_, 0);
}

DisplayStatus DisplayInterrupts::set_underrun_reporting(uint8_t pipe, bool enabled) {
  if (pipe >= pipes_) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint32_t bit = 1u << pipe;
  if (!enabled) {
    __atomic_fetch_and(&underrun_enabled_, ~bit, __ATOMIC_ACQ_REL);
  }
  switch (layout_) {
    case InterruptLayout::Gmch:
    case InterruptLayout::Vlv:
      // No mask: the status is filtered in software. Clear the stale status before reporting again.
      if (enabled) publish(io_.address(reg::kPipestat, pipe), &pipestat_enables_[pipe], kPipestatUnderrun);
      break;
    case InterruptLayout::Ilk: {
      const uint32_t mask = pipe_mask_bits(pipe, kPipeFifoUnderrun);
      if (enabled) {
        io_.write(reg::kDeiir, mask);   // write one to clear the stale latch
        shadow_update(&main_imr_, mask, 0);
      } else {
        shadow_update(&main_imr_, 0, mask);
      }
      publish_main_imr();
      break;
    }
    case InterruptLayout::Ivb:
      if (enabled) {
        io_.write(reg::kGen7ErrInt, err_int_underrun(pipe));
        __atomic_fetch_or(&underrun_enabled_, bit, __ATOMIC_ACQ_REL);
      }
      update_err_int_mask();
      return DisplayStatus::Ok;
    case InterruptLayout::Bdw:
      if (enabled) {
        io_.write(reg::kGen8DePipeIir, reg::kGen8PipeFifoUnderrun, pipe);
        shadow_update(&gen8_pipe_imr_[pipe], reg::kGen8PipeFifoUnderrun, 0);
      } else {
        shadow_update(&gen8_pipe_imr_[pipe], 0, reg::kGen8PipeFifoUnderrun);
      }
      publish(io_.address(reg::kGen8DePipeImr, pipe), &gen8_pipe_imr_[pipe], 0);
      break;
  }
  if (enabled) __atomic_fetch_or(&underrun_enabled_, bit, __ATOMIC_ACQ_REL);
  return DisplayStatus::Ok;
}

DisplayStatus DisplayInterrupts::set_pch_underrun_reporting(uint8_t transcoder, bool enabled) {
  if (!has_pch_) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (transcoder >= pch_transcoders()) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint32_t bit = 1u << transcoder;
  if (cpt_sde_) {
    if (enabled) {
      io_.write(reg::kSerrInt, serr_underrun(transcoder));
      __atomic_fetch_or(&pch_underrun_enabled_, bit, __ATOMIC_ACQ_REL);
    } else {
      __atomic_fetch_and(&pch_underrun_enabled_, ~bit, __ATOMIC_ACQ_REL);
    }
    update_serr_mask();
    return DisplayStatus::Ok;
  }
  const uint32_t mask = ibx_trans_underrun(transcoder);
  if (enabled) {
    io_.write(reg::kSdeiir, mask);
    shadow_update(&sde_imr_, mask, 0);
    __atomic_fetch_or(&pch_underrun_enabled_, bit, __ATOMIC_ACQ_REL);
  } else {
    __atomic_fetch_and(&pch_underrun_enabled_, ~bit, __ATOMIC_ACQ_REL);
    shadow_update(&sde_imr_, 0, mask);
  }
  publish(io_.address(reg::kSdeimr), &sde_imr_, 0);
  return DisplayStatus::Ok;
}

// Reported once; then reporting stops until set_underrun_reporting(pipe, true) (an underrun repeats every frame).
void DisplayInterrupts::note_underrun(uint8_t pipe, DisplayEvents& ev) {
  const uint32_t bit = 1u << pipe;
  if ((__atomic_fetch_and(&underrun_enabled_, ~bit, __ATOMIC_ACQ_REL) & bit) == 0) return;
  ev.pipe[pipe] |= kPipeFifoUnderrun;
  switch (layout_) {
    case InterruptLayout::Ilk:
      shadow_update(&main_imr_, 0, pipe_mask_bits(pipe, kPipeFifoUnderrun));
      publish_main_imr();
      break;
    case InterruptLayout::Ivb:
      update_err_int_mask();
      break;
    case InterruptLayout::Bdw:
      shadow_update(&gen8_pipe_imr_[pipe], 0, reg::kGen8PipeFifoUnderrun);
      publish(io_.address(reg::kGen8DePipeImr, pipe), &gen8_pipe_imr_[pipe], 0);
      break;
    case InterruptLayout::Gmch:
    case InterruptLayout::Vlv:
      break;
  }
}

void DisplayInterrupts::note_pch_underrun(uint8_t transcoder, DisplayEvents& ev) {
  const uint32_t bit = 1u << transcoder;
  if ((__atomic_fetch_and(&pch_underrun_enabled_, ~bit, __ATOMIC_ACQ_REL) & bit) == 0) return;
  ev.pch_underrun |= static_cast<uint8_t>(bit);
  if (cpt_sde_) {
    update_serr_mask();
  } else {
    shadow_update(&sde_imr_, 0, ibx_trans_underrun(transcoder));
    publish(io_.address(reg::kSdeimr), &sde_imr_, 0);
  }
}

// --- the handler ------------------------------------------------------------------------------------------------------------------

void DisplayInterrupts::ack_pipestat(uint8_t pipe, DisplayEvents& ev) {
  const uint32_t enables = load(&pipestat_enables_[pipe]);
  const PipestatTable table = pipestat_table(io_.platform());
  uint32_t wanted = kPipestatUnderrun;
  for (uint8_t i = 0; i < table.count; ++i) {
    if ((enables & (1u << table.bits[i].enable)) != 0) wanted |= 1u << table.bits[i].status;
  }
  const bool vlv = layout_ == InterruptLayout::Vlv;
  if ((enables & kPipestatGmbusEnable) != 0) wanted |= kPipestatGmbusStatus;
  if (!vlv && (enables & kPipestatBlcEnable) != 0) wanted |= kPipestatBlcStatus;

  const uint32_t address = io_.address(reg::kPipestat, pipe);
  const uint32_t status = io_.mmio().read32(address) & wanted;
  if (status == 0) return;
  // Section 14.1 step 2: write the status bits (enables 0), then the enables again, so that a status bit that stays set makes a new
  // edge for the edge-triggered IIR.
  io_.mmio().write32(address, status);
  publish(address, &pipestat_enables_[pipe], 0);

  for (uint8_t i = 0; i < table.count; ++i) {
    if ((status & (1u << table.bits[i].status)) != 0) ev.pipe[pipe] |= table.bits[i].event;
  }
  if ((status & kPipestatGmbusStatus) != 0 && (enables & kPipestatGmbusEnable) != 0) ev.device |= kEventGmbus;
  if (!vlv && (status & kPipestatBlcStatus) != 0 && (enables & kPipestatBlcEnable) != 0) ev.device |= kEventAsle;
  if ((status & kPipestatUnderrun) != 0) note_underrun(pipe, ev);
}

void DisplayInterrupts::ack_port_hotplug(DisplayEvents& ev) {
  const Platform p = io_.platform();
  const uint32_t mask = port_hotplug_status_mask();
  // Section 12.18: new events can latch while clearing, so write back what was read until it reads 0 (at most 10 reads).
  uint32_t seen = 0;
  for (uint32_t i = 0; i < kPortHotplugClearTries; ++i) {
    const uint32_t status = io_.read(reg::kPortHotplugStat) & mask;
    if (status == 0) break;
    seen |= status;
    io_.write(reg::kPortHotplugStat, status);
  }
  if (seen == 0) return;

  const uint16_t enabled = hotplug_pins();
  uint16_t long_pins = 0, short_pins = 0;
  if (is_g4x(p) || is_vlv_or_chv(p)) {
    for (uint8_t port = 0; port < 3; ++port) {
      const uint32_t field = (seen >> (17 + 2 * port)) & 3u;
      const uint16_t bit = pin(static_cast<HotplugPin>(kHotplugB + port));
      long_pins |= (field & 2u) != 0 ? bit : 0;
      short_pins |= (field & 1u) != 0 ? bit : 0;
    }
    ev.device |= bit_if((seen & (1u << 4)) != 0, kEventAuxB);
    ev.device |= bit_if((seen & (1u << 5)) != 0, kEventAuxC);
    ev.device |= bit_if((seen & (1u << 6)) != 0, kEventAuxD);
  }
  if ((seen & kStatCrt) != 0) long_pins |= pin(kHotplugCrt);
  if ((seen & kStatTv & mask) != 0) long_pins |= pin(kHotplugTv);
  uint32_t sdvo_b = reg::kSdvobHotplugIntStatusI915, sdvo_c = reg::kSdvocHotplugIntStatusI915;
  if (is_g4x(p)) {
    sdvo_b = reg::kSdvobHotplugIntStatusG4x;
    sdvo_c = reg::kSdvocHotplugIntStatusG4x;
  } else if (is_gen4(p)) {
    sdvo_b = reg::kSdvobHotplugIntStatusI965;
    sdvo_c = reg::kSdvocHotplugIntStatusI965;
  }
  if (!is_vlv_or_chv(p)) {
    if ((seen & sdvo_b) != 0) long_pins |= pin(kHotplugSdvoB);
    if ((seen & sdvo_c) != 0) long_pins |= pin(kHotplugSdvoC);
  }
  long_pins &= enabled;
  short_pins &= enabled & ~long_pins;
  ev.hotplug_long |= long_pins;
  ev.hotplug_short |= short_pins;
  if ((long_pins | short_pins) != 0) ev.device |= kEventHotplug;
}

void DisplayInterrupts::handle_port_a_hotplug(DisplayEvents& ev) {
  const uint32_t address = io_.address(reg::kDigitalPortHotplugCntrl);
  const uint32_t status = io_.mmio().read32(address) & kPortAStatus;
  publish(address, &port_a_hotplug_ctl_, status);   // configuration from the shadow, the status bits written back to clear
  if ((hotplug_pins() & pin(kHotplugA)) == 0) return;
  // 1 short, 2 long; an event without a status is counted as long.
  if ((status & reg::kDigitalPortaHotplugLongDetect) != 0 || status == 0) {
    ev.hotplug_long |= pin(kHotplugA);
  } else {
    ev.hotplug_short |= pin(kHotplugA);
  }
  ev.device |= kEventHotplug;
}

void DisplayInterrupts::handle_sde(DisplayEvents& ev) {
  const uint32_t iir = io_.read(reg::kSdeiir);
  if (iir == 0) return;
  const SdeBits& sde = cpt_sde_ ? kCptSde : kIbxSde;
  const uint16_t enabled = hotplug_pins();

  ev.device |= bit_if((iir & sde.gmbus) != 0, kEventGmbus);
  ev.device |= bit_if((iir & sde.aux[0]) != 0, kEventAuxB);
  ev.device |= bit_if((iir & sde.aux[1]) != 0, kEventAuxC);
  ev.device |= bit_if((iir & sde.aux[2]) != 0, kEventAuxD);
  ev.device |= bit_if((iir & sde.fdi[0]) != 0, kEventFdiRxA);
  ev.device |= bit_if((iir & sde.fdi[1]) != 0, kEventFdiRxB);
  ev.device |= bit_if((sde.fdi[2] != 0 && (iir & sde.fdi[2]) != 0), kEventFdiRxC);

  const uint32_t ports = iir & (sde.hotplug[0] | sde.hotplug[1] | sde.hotplug[2]);
  if (ports != 0) {
    const uint32_t address = io_.address(reg::kPchPortHotplug);
    const uint32_t status = io_.mmio().read32(address) & kPchHotplugStatus;
    publish(address, &pch_hotplug_ctl_, status);
    for (uint8_t port = 0; port < 3; ++port) {
      if ((iir & sde.hotplug[port]) == 0) continue;
      const uint16_t bit = pin(static_cast<HotplugPin>(kHotplugB + port));
      if ((enabled & bit) == 0) continue;
      const uint32_t field = (status >> kPchHotplugStatusShift[port]) & 3u;
      if ((field & 2u) != 0 || field == 0) {
        ev.hotplug_long |= bit;
      } else {
        ev.hotplug_short |= bit;
      }
      ev.device |= kEventHotplug;
    }
  }
  if ((iir & sde.crt) != 0 && (enabled & pin(kHotplugCrt)) != 0) {
    ev.hotplug_long |= pin(kHotplugCrt);
    ev.device |= kEventHotplug;
  }
  if ((iir & sde.sdvo_b) != 0 && (enabled & pin(kHotplugSdvoB)) != 0) {
    ev.hotplug_long |= pin(kHotplugSdvoB);
    ev.device |= kEventHotplug;
  }

  if (cpt_sde_) {
    if ((iir & sde.error) != 0) {
      const uint32_t serr = io_.read(reg::kSerrInt);
      io_.write(reg::kSerrInt, serr);
      if ((serr & kErrIntPoison) != 0) ev.device |= kEventPoison;
      for (uint8_t t = 0; t < pch_transcoders(); ++t) {
        if ((serr & serr_underrun(t)) != 0) note_pch_underrun(t, ev);
      }
    }
  } else {
    if ((iir & sde.poison) != 0) ev.device |= kEventPoison;
    for (uint8_t t = 0; t < pch_transcoders(); ++t) {
      if ((iir & ibx_trans_underrun(t)) != 0) note_pch_underrun(t, ev);
      ev.pch_crc_done |= (iir & ibx_trans_crc_done(t)) != 0 ? static_cast<uint8_t>(1u << t) : 0;
      ev.pch_crc_error |= (iir & ibx_trans_crc_error(t)) != 0 ? static_cast<uint8_t>(1u << t) : 0;
    }
  }
  io_.write(reg::kSdeiir, iir);
}

void DisplayInterrupts::handle_gmch(DisplayEvents& ev, bool& ours) {
  const uint32_t iir = main_read(kGen2Iir);
  if (iir == 0) return;
  ours = true;
  for (uint8_t pipe = 0; pipe < pipes_; ++pipe) {
    if ((iir & gmch_pipe_event_bit(pipe)) != 0) ack_pipestat(pipe, ev);
  }
  if ((iir & kIirDisplayPort) != 0) ack_port_hotplug(ev);
  if ((iir & kIirMasterError) != 0) {
    const uint32_t eir = main_read(kGen2Eir);
    main_write(kGen2Eir, eir);
    // Bits that do not clear would raise the interrupt forever: mask them in EMR (reference driver, i9xx_error_irq_ack).
    const uint32_t stuck = main_read(kGen2Eir);
    if (stuck != 0) main_write(kGen2Emr, main_read(kGen2Emr) | stuck);
    ev.error_status |= eir;
    ev.device |= kEventMasterError;
  }
  const uint32_t gt = iir & config_.gmch_gt_bits;
  if (gt != 0 && config_.gt != nullptr) (void)config_.gt->gt_interrupt(gt);
  main_write(kGen2Iir, iir);

  if ((iir & kIirAsle) != 0) ev.device |= kEventAsle;
  if (gen2_ || is_gen3(io_.platform())) {
    for (uint8_t pipe = 0; pipe < pipes_ && pipe < 2; ++pipe) {
      ev.pipe[pipe] |= bit_if((iir & (pipe == 0 ? kIirPlaneAFlip : kIirPlaneBFlip)) != 0, kPipeFlipPending);
      ev.pipe[pipe] |= bit_if((iir & (pipe == 0 ? kIirPipeAVblank : kIirPipeBVblank)) != 0, kPipeDirectVblank);
    }
  }
}

void DisplayInterrupts::handle_vlv(DisplayEvents& ev, bool& ours) {
  const bool chv = io_.platform() == Platform::Cherryview;
  // Section 14.2: master off, VLV_IER saved and zeroed (a new edge for events that arrive while clearing), GT, acknowledge, restore.
  uint32_t master = 0;
  if (chv) {
    master = io_.read(reg::kGen8MasterIrq) & ~kMasterEnable;
    io_.write(reg::kGen8MasterIrq, 0);
  } else {
    io_.write(kVlvMasterIer, 0);
  }
  const uint32_t ier = io_.read(reg::kVlvIer);
  io_.write(reg::kVlvIer, 0);
  if (config_.gt != nullptr && config_.gt->gt_interrupt(master)) ours = true;

  const uint32_t iir = io_.read(reg::kVlvIir);
  if (iir != 0) {
    ours = true;
    for (uint8_t pipe = 0; pipe < pipes_; ++pipe) {
      if ((iir & gmch_pipe_event_bit(pipe)) != 0) ack_pipestat(pipe, ev);
    }
    if ((iir & kIirDisplayPort) != 0) ack_port_hotplug(ev);
    io_.write(reg::kVlvIir, iir);
  }
  io_.write(reg::kVlvIer, ier);
  io_.write(chv ? reg::kGen8MasterIrq : kVlvMasterIer, kMasterEnable);

  ev.device |= bit_if((iir & kIirMipiA) != 0, kEventMipiA);
  ev.device |= bit_if((iir & kIirMipiC) != 0, kEventMipiC);
  ev.device |= bit_if((iir & kIirLpeA) != 0, kEventLpeAudioA);
  ev.device |= bit_if((iir & kIirLpeB) != 0, kEventLpeAudioB);
  ev.device |= bit_if((chv && (iir & kIirLpeC) != 0), kEventLpeAudioC);
}

void DisplayInterrupts::handle_ilk_ivb(DisplayEvents& ev, bool& ours) {
  const bool ivb = layout_ == InterruptLayout::Ivb;
  // Section 14.3 step 1.
  const uint32_t de_ier = io_.read(reg::kDeier);
  io_.write(reg::kDeier, de_ier & ~kMasterEnable);
  uint32_t sde_ier = 0;
  if (has_pch_) {
    sde_ier = io_.read(reg::kSdeier);
    io_.write(reg::kSdeier, 0);
  }
  // Step 2.
  if (config_.gt != nullptr && config_.gt->gt_interrupt(0)) ours = true;
  // Step 3. The south IIR is cleared before the north PCH bit (else the next south event is lost), so the PCH is handled before
  // DEIIR is written back.
  const uint32_t de_iir = io_.read(reg::kDeiir);
  if (de_iir != 0) {
    ours = true;
    if ((de_iir & (ivb ? kIvbDePch : kIlkDePch)) != 0 && has_pch_) handle_sde(ev);
    io_.write(reg::kDeiir, de_iir);

    const PipeBit* table = ivb ? kIvbDeBits : kIlkDeBits;
    const size_t count = ivb ? sizeof(kIvbDeBits) / sizeof(kIvbDeBits[0]) : sizeof(kIlkDeBits) / sizeof(kIlkDeBits[0]);
    for (uint8_t pipe = 0; pipe < pipes_; ++pipe) {
      for (size_t i = 0; i < count; ++i) {
        const uint8_t bit = table[i].bit[pipe];
        if (bit == 0xFF || (de_iir & (1u << bit)) == 0) continue;
        if (table[i].event == kPipeFifoUnderrun) {
          note_underrun(pipe, ev);
        } else {
          ev.pipe[pipe] |= table[i].event;
        }
      }
    }
    if (ivb) {
      ev.device |= bit_if((de_iir & kIvbDeAuxA) != 0, kEventAuxA);
      ev.device |= bit_if((de_iir & kIvbDeGse) != 0, kEventAsle);
      ev.device |= bit_if((de_iir & kIvbDePsr) != 0, kEventPsr);
      if ((de_iir & kIvbDePortAHotplug) != 0) handle_port_a_hotplug(ev);
      // Step 4.
      if ((de_iir & kIvbDeErrInt) != 0) {
        const uint32_t err = io_.read(reg::kGen7ErrInt);
        io_.write(reg::kGen7ErrInt, err);
        for (uint8_t pipe = 0; pipe < pipes_; ++pipe) {
          if ((err & err_int_underrun(pipe)) != 0) note_underrun(pipe, ev);
          ev.pipe[pipe] |= bit_if((err & err_int_crc_done(pipe)) != 0, kPipeCrcDone);
        }
        ev.device |= bit_if((err & kErrIntPoison) != 0, kEventPoison);
        ev.device |= bit_if((err & kErrIntPlaneFaults) != 0, kEventPlaneFault);
        ev.device |= bit_if((err & kErrIntUnclaimed) != 0, kEventUnclaimedMmio);
      }
    } else {
      ev.device |= bit_if((de_iir & kIlkDeAuxA) != 0, kEventAuxA);
      ev.device |= bit_if((de_iir & kIlkDeGse) != 0, kEventAsle);
      ev.device |= bit_if((de_iir & kIlkDePoison) != 0, kEventPoison);
      ev.device |= bit_if((de_iir & kIlkDeGttFault) != 0, kEventGttFault);
      ev.device |= bit_if((de_iir & kIlkDePcu) != 0, kEventPcu);
      if ((de_iir & kIlkDePortAHotplug) != 0) handle_port_a_hotplug(ev);
    }
  }
  // Step 5.
  io_.write(reg::kDeier, de_ier);
  if (has_pch_) io_.write(reg::kSdeier, sde_ier);
}

void DisplayInterrupts::handle_bdw(DisplayEvents& ev, bool& ours) {
  const uint32_t master = io_.read(reg::kGen8MasterIrq) & ~kMasterEnable;
  io_.write(reg::kGen8MasterIrq, 0);
  if (master == 0) {
    io_.write(reg::kGen8MasterIrq, kMasterEnable);
    return;
  }
  ours = true;
  if ((master & (kBdwMasterGt | kBdwMasterPcu)) != 0 && config_.gt != nullptr) (void)config_.gt->gt_interrupt(master);

  for (uint8_t pipe = 0; pipe < pipes_; ++pipe) {
    if ((master & bdw_master_pipe(pipe)) == 0) continue;
    const uint32_t iir = io_.read(reg::kGen8DePipeIir, pipe);
    if (iir == 0) continue;
    io_.write(reg::kGen8DePipeIir, iir, pipe);
    for (const PipeBit& b : kBdwPipeBits) {
      if ((iir & (1u << b.bit[pipe])) == 0) continue;
      if (b.event == kPipeFifoUnderrun) {
        note_underrun(pipe, ev);
      } else {
        ev.pipe[pipe] |= b.event;
      }
    }
    ev.pipe[pipe] |= bit_if((iir & kBdwPipeFaults) != 0, kPipePlaneFault);
  }
  if ((master & reg::kGen8DePortIrq) != 0) {
    const uint32_t iir = io_.read(reg::kGen8DePortIir);
    if (iir != 0) {
      io_.write(reg::kGen8DePortIir, iir);
      ev.device |= bit_if((iir & kBdwPortAuxA) != 0, kEventAuxA);
      if ((iir & kBdwPortAHotplug) != 0) handle_port_a_hotplug(ev);
    }
  }
  if ((master & reg::kGen8DeMiscIrq) != 0) {
    const uint32_t iir = io_.read(reg::kGen8DeMiscIir);
    if (iir != 0) {
      io_.write(reg::kGen8DeMiscIir, iir);
      ev.device |= bit_if((iir & reg::kGen8DeMiscGse) != 0, kEventAsle);
      ev.device |= bit_if((iir & reg::kGen8DeEdpPsr) != 0, kEventPsr);
    }
  }
  if ((master & reg::kGen8DePchIrq) != 0 && has_pch_) handle_sde(ev);
  io_.write(reg::kGen8MasterIrq, kMasterEnable);
}

void DisplayInterrupts::accumulate(const DisplayEvents& ev) {
  for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) {
    if (ev.pipe[pipe] != 0) __atomic_fetch_or(&pending_.pipe[pipe], ev.pipe[pipe], __ATOMIC_RELEASE);
    if ((ev.pipe[pipe] & (kPipeVblank | kPipeDirectVblank)) != 0) __atomic_fetch_add(&pending_.vblanks[pipe], 1u, __ATOMIC_RELEASE);
  }
  if (ev.device != 0) __atomic_fetch_or(&pending_.device, ev.device, __ATOMIC_RELEASE);
  const uint32_t hotplug = uint32_t{ev.hotplug_long} | uint32_t{ev.hotplug_short} << 16;
  if (hotplug != 0) __atomic_fetch_or(&pending_.hotplug, hotplug, __ATOMIC_RELEASE);
  const uint32_t pch = uint32_t{ev.pch_underrun} | uint32_t{ev.pch_crc_done} << 8 | uint32_t{ev.pch_crc_error} << 16;
  if (pch != 0) __atomic_fetch_or(&pending_.pch, pch, __ATOMIC_RELEASE);
  if (ev.error_status != 0) __atomic_fetch_or(&pending_.error_status, ev.error_status, __ATOMIC_RELEASE);
}

bool DisplayInterrupts::handle(DisplayEvents* out) {
  DisplayEvents ev;
  bool ours = false;
  switch (layout_) {
    case InterruptLayout::Gmch: handle_gmch(ev, ours); break;
    case InterruptLayout::Vlv: handle_vlv(ev, ours); break;
    case InterruptLayout::Ilk:
    case InterruptLayout::Ivb: handle_ilk_ivb(ev, ours); break;
    case InterruptLayout::Bdw: handle_bdw(ev, ours); break;
  }
  // Pipe events the caller did not ask for (ERR_INT CRC, a status that latched before a disable) are dropped; underruns and faults
  // are always reported.
  for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) {
    ev.pipe[pipe] &= load(&pipe_events_[pipe]) | kPipeFifoUnderrun | kPipePlaneFault;
  }
  accumulate(ev);
  if (out != nullptr) *out = ev;
  return ours;
}

DisplayEvents DisplayInterrupts::take_events() {
  DisplayEvents ev;
  for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) ev.pipe[pipe] = __atomic_exchange_n(&pending_.pipe[pipe], 0u, __ATOMIC_ACQ_REL);
  ev.device = __atomic_exchange_n(&pending_.device, 0u, __ATOMIC_ACQ_REL);
  const uint32_t hotplug = __atomic_exchange_n(&pending_.hotplug, 0u, __ATOMIC_ACQ_REL);
  ev.hotplug_long = static_cast<uint16_t>(hotplug);
  ev.hotplug_short = static_cast<uint16_t>(hotplug >> 16);
  const uint32_t pch = __atomic_exchange_n(&pending_.pch, 0u, __ATOMIC_ACQ_REL);
  ev.pch_underrun = static_cast<uint8_t>(pch);
  ev.pch_crc_done = static_cast<uint8_t>(pch >> 8);
  ev.pch_crc_error = static_cast<uint8_t>(pch >> 16);
  ev.error_status = __atomic_exchange_n(&pending_.error_status, 0u, __ATOMIC_ACQ_REL);
  return ev;
}

// --- hotplug ----------------------------------------------------------------------------------------------------------------------

uint16_t DisplayInterrupts::hotplug_pins_supported() const {
  const Platform p = io_.platform();
  const uint32_t out = caps_.outputs;
  uint16_t pins = 0;
  if (layout_ == InterruptLayout::Gmch || layout_ == InterruptLayout::Vlv) {
    if (!caps_.gmch_hotplug) return 0;
    if ((out & kOutputVga) != 0) pins |= pin(kHotplugCrt);
    if ((out & kOutputTv) != 0) pins |= pin(kHotplugTv);
    if ((out & kOutputSdvoB) != 0) pins |= pin(kHotplugSdvoB);
    if ((out & kOutputSdvoC) != 0) pins |= pin(kHotplugSdvoC);
    if ((out & (kOutputDpB | kOutputHdmiB)) != 0) pins |= pin(kHotplugB);
    if ((out & (kOutputDpC | kOutputHdmiC)) != 0) pins |= pin(kHotplugC);
    if ((out & (kOutputDpD | kOutputHdmiD)) != 0) pins |= pin(kHotplugD);
    (void)p;
    return pins;
  }
  if (!has_pch_) return 0;
  pins = pin(kHotplugB) | pin(kHotplugC) | pin(kHotplugD);
  if ((out & (kOutputDpA | kOutputDdiA)) != 0) pins |= pin(kHotplugA);
  const bool lpt_lp = io_.chip().pch == Pch::LynxPointLp;
  if ((out & kOutputVga) != 0 && !lpt_lp) pins |= pin(kHotplugCrt);
  if ((out & kOutputSdvoB) != 0) pins |= pin(kHotplugSdvoB);
  return pins;
}

void DisplayInterrupts::apply_hotplug(uint16_t pins) {
  const Platform p = io_.platform();
  if (layout_ == InterruptLayout::Gmch || layout_ == InterruptLayout::Vlv) {
    if (!caps_.gmch_hotplug) return;
    uint32_t enable = 0;
    for (uint8_t i = 0; i < kHotplugPins; ++i) {
      if ((pins & (1u << i)) != 0) enable |= kGmchHotplugEnable[i];
    }
    if ((pins & pin(kHotplugCrt)) != 0) {
      // CRT detection settings (12.18): activation period 64 on G4x, compare voltage 50 elsewhere (reference driver's choice).
      enable |= is_g4x(p) ? reg::kCrtHotplugActivationPeriod64 : reg::kCrtHotplugVoltageCompare50;
    }
    const uint32_t keep = io_.read(reg::kPortHotplugEn) & ~(reg::kHotplugIntEnMask | reg::kTvHotplugIntEn | reg::kPortdHotplugIntEn |
                                                           reg::kCrtHotplugActivationPeriod64 | 0x60u | reg::kCrtHotplugForceDetect);
    io_.write(reg::kPortHotplugEn, keep | enable);
    if (p == Platform::G45 && (pins & (pin(kHotplugB) | pin(kHotplugC) | pin(kHotplugD))) != 0) {
      io_.modify(reg::kPegBandGapData, 0xFu, 0xDu);   // G45 HDMI hotplug band-gap workaround
    }
    return;
  }
  if (!has_pch_) return;

  // PCH ports B, C, D: enable with 2 ms pulses.
  uint32_t ctl = io_.read(reg::kPchPortHotplug) & ~(kPchHotplugFields | kPchHotplugStatus);
  for (uint8_t port = 0; port < 3; ++port) {
    if ((pins & pin(static_cast<HotplugPin>(kHotplugB + port))) != 0) ctl |= kPchHotplugEnable[port];   // duration 0 = 2 ms
  }
  __atomic_store_n(&pch_hotplug_ctl_, ctl, __ATOMIC_RELEASE);
  publish(io_.address(reg::kPchPortHotplug), &pch_hotplug_ctl_, 0);

  // CPU port A.
  if ((hotplug_pins_supported() & pin(kHotplugA)) != 0) {
    uint32_t a = io_.read(reg::kDigitalPortHotplugCntrl) & ~(kPortAFields);
    if ((pins & pin(kHotplugA)) != 0) a |= reg::kDigitalPortaHotplugEnable | reg::kDigitalPortaPulseDuration2ms;
    __atomic_store_n(&port_a_hotplug_ctl_, a, __ATOMIC_RELEASE);
    publish(io_.address(reg::kDigitalPortHotplugCntrl), &port_a_hotplug_ctl_, 0);
  }

  // CRT on the PCH DAC (12.11 hotplug configuration value).
  if ((hotplug_pins_supported() & pin(kHotplugCrt)) != 0) {
    const uint32_t adpa = io_.read(reg::kPchAdpa) & ~kAdpaHotplugFields;
    io_.write(reg::kPchAdpa, adpa | ((pins & pin(kHotplugCrt)) != 0 ? kAdpaHotplugConfig : 0));
  }

  // Interrupt masks.
  const SdeBits& sde = cpt_sde_ ? kCptSde : kIbxSde;
  uint32_t sde_bits = 0, sde_on = 0;
  for (uint8_t port = 0; port < 3; ++port) {
    sde_bits |= sde.hotplug[port];
    if ((pins & pin(static_cast<HotplugPin>(kHotplugB + port))) != 0) sde_on |= sde.hotplug[port];
  }
  sde_bits |= sde.crt | sde.sdvo_b;
  if ((pins & pin(kHotplugCrt)) != 0) sde_on |= sde.crt;
  if ((pins & pin(kHotplugSdvoB)) != 0) sde_on |= sde.sdvo_b;
  shadow_update(&sde_imr_, sde_on, sde_bits & ~sde_on);
  publish(io_.address(reg::kSdeimr), &sde_imr_, 0);

  const bool a_on = (pins & pin(kHotplugA)) != 0;
  switch (layout_) {
    case InterruptLayout::Ilk:
      shadow_update(&main_imr_, a_on ? kIlkDePortAHotplug : 0, a_on ? 0 : kIlkDePortAHotplug);
      publish_main_imr();
      break;
    case InterruptLayout::Ivb:
      shadow_update(&main_imr_, a_on ? kIvbDePortAHotplug : 0, a_on ? 0 : kIvbDePortAHotplug);
      publish_main_imr();
      break;
    case InterruptLayout::Bdw:
      shadow_update(&gen8_port_imr_, a_on ? kBdwPortAHotplug : 0, a_on ? 0 : kBdwPortAHotplug);
      publish(io_.address(reg::kGen8DePortImr), &gen8_port_imr_, 0);
      break;
    default:
      break;
  }
}

DisplayStatus DisplayInterrupts::set_hotplug_pins(uint16_t pins) {
  if ((pins & ~hotplug_pins_supported()) != 0) [[unlikely]] return DisplayStatus::InvalidArgument;
  __atomic_store_n(&hotplug_pins_, pins, __ATOMIC_RELEASE);
  if (parked()) return DisplayStatus::Ok;   // package C8: programmed by unpark_after_package_c8()
  apply_hotplug(pins);
  return DisplayStatus::Ok;
}

// --- counters ---------------------------------------------------------------------------------------------------------------------

void DisplayInterrupts::set_scanline_counter(uint8_t pipe, bool on) {
  if (pipe >= pipes_ || pipe >= kMaxPipes) [[unlikely]] return;
  const uint32_t bit = 1u << pipe;
  if (on) __atomic_fetch_or(&scanline_pipes_, bit, __ATOMIC_RELEASE);
  else __atomic_fetch_and(&scanline_pipes_, ~bit, __ATOMIC_RELEASE);
}

bool DisplayInterrupts::uses_scanline_counter(uint8_t pipe) const {
  return pipe < kMaxPipes && (__atomic_load_n(&scanline_pipes_, __ATOMIC_ACQUIRE) & (1u << pipe)) != 0;
}

DisplayStatus DisplayInterrupts::scanout_line(uint8_t pipe, uint32_t htotal, uint32_t* line) const {
  if (line == nullptr || pipe >= pipes_ || pipe >= kMaxPipes) [[unlikely]] return DisplayStatus::InvalidArgument;
  // The pixel counter exists on the parts with the split 24-bit frame counter (Gen3, i965); G4x and later count lines in PIPEDSL.
  const bool pixel_counter = caps_.frame_counter && !caps_.frame_counter_32bit && !uses_scanline_counter(pipe);
  if (!pixel_counter) {
    *line = scanline(pipe);
    return DisplayStatus::Ok;
  }
  if (htotal == 0) [[unlikely]] return DisplayStatus::InvalidArgument;
  *line = reg::kPipePixelMask.take(io_.read(reg::kPipeframepixel, pipe)) / htotal;
  return DisplayStatus::Ok;
}

FrameCounter DisplayInterrupts::frame_counter(uint8_t pipe) const {
  FrameCounter c;
  if (!caps_.frame_counter || uses_scanline_counter(pipe)) {
    c.value = vblank_count(pipe);
    c.bits = 32;
    c.software = true;
    return c;
  }
  if (caps_.frame_counter_32bit) {
    c.value = io_.read(reg::kPipeFrmcountG4x, pipe);
    c.bits = 32;
    return c;
  }
  // Gen3/i965: high 16 bits in PIPEFRAME, low 8 in PIPEFRAMEPIXEL 31:24; read high, low, high and retry while the highs differ.
  c.bits = 24;
  uint32_t high = io_.read(reg::kPipeframe, pipe) & 0xFFFFu;
  for (uint32_t attempt = 0; attempt < 4; ++attempt) {
    const uint32_t low = io_.read(reg::kPipeframepixel, pipe) >> 24;
    const uint32_t again = io_.read(reg::kPipeframe, pipe) & 0xFFFFu;
    c.value = high << 8 | low;
    if (again == high) break;
    high = again;
  }
  return c;
}

uint32_t DisplayInterrupts::scanline(uint8_t pipe) const {
  return reg::kPipedslLineMask.take(io_.read(reg::kPipedsl, pipe));
}

DisplayStatus DisplayInterrupts::field(uint8_t pipe, bool* odd) const {
  const Platform p = io_.platform();
  if (display_generation(p) < 4 || p == Platform::I965G || p == Platform::I965GM) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= pipes_) [[unlikely]] return DisplayStatus::InvalidArgument;
  *odd = (io_.read(reg::kPipedsl, pipe) & reg::kPipedslCurrField) != 0;
  return DisplayStatus::Ok;
}

uint32_t DisplayInterrupts::vblank_count(uint8_t pipe) const {
  return pipe < kMaxPipes ? load(&pending_.vblanks[pipe]) : 0;
}

DisplayStatus DisplayInterrupts::flip_done(uint8_t pipe, uint32_t surface, bool* done) const {
  const Platform p = io_.platform();
  if (display_generation(p) < 4 || p == Platform::I965G || p == Platform::I965GM) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= pipes_) [[unlikely]] return DisplayStatus::InvalidArgument;
  *done = io_.read(reg::kDspsurflive, pipe) == surface;
  return DisplayStatus::Ok;
}

// --- storms -----------------------------------------------------------------------------------------------------------------------

uint16_t HotplugStormTracker::account(uint16_t pins, uint64_t now_us) {
  uint16_t stormed = 0;
  for (uint8_t i = 0; i < kHotplugPins; ++i) {
    const uint16_t bit = static_cast<uint16_t>(1u << i);
    if ((pins & bit) == 0 || (storming_ & bit) != 0) continue;
    PinState& s = pins_[i];
    if (s.count == 0 || now_us - s.window_start > kWindowUs) {
      s.window_start = now_us;
      s.count = 0;
    }
    ++s.count;
    if (s.count > kThreshold) {
      storming_ |= bit;
      stormed |= bit;
      s.storm_since = now_us;
      s.count = 0;
    }
  }
  return stormed;
}

uint16_t HotplugStormTracker::reenable_due(uint64_t now_us) {
  uint16_t due = 0;
  for (uint8_t i = 0; i < kHotplugPins; ++i) {
    const uint16_t bit = static_cast<uint16_t>(1u << i);
    if ((storming_ & bit) != 0 && now_us - pins_[i].storm_since >= kReenableUs) due |= bit;
  }
  storming_ &= static_cast<uint16_t>(~due);
  return due;
}

DisplayStatus process_hotplug(DisplayInterrupts& interrupts, HotplugStormTracker& storms, const DisplayEvents& events, uint16_t wanted_pins,
                              uint64_t now_us, HotplugReport* report) {
  HotplugReport r;
  const uint16_t seen = events.hotplug_long | events.hotplug_short;
  r.stormed = storms.account(seen, now_us);
  const uint16_t back = storms.reenable_due(now_us);
  r.long_pins = events.hotplug_long & ~storms.storming();
  r.short_pins = events.hotplug_short & ~storms.storming() & ~r.long_pins;
  // Pins back from a storm are re-detected once (their state may have changed while they were polled).
  r.long_pins |= back & wanted_pins;
  r.poll = storms.storming() & wanted_pins;
  const uint16_t detect = wanted_pins & ~storms.storming();
  DisplayStatus status = DisplayStatus::Ok;
  if (detect != interrupts.hotplug_pins()) status = interrupts.set_hotplug_pins(detect);
  if (report != nullptr) *report = r;
  return status;
}

}  // namespace hardware::intel_display_legacy
