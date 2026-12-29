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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrGolden.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFalconStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrPorts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_maxwell {

namespace {

using Entries = ArrayView<const NvMaxwellGrListEntry>;

// 7.10 step 4.4: the unit enables, each a masked write of one bit to 1.
struct BitWrite {
  uint32_t offset, bit;
};
constexpr BitWrite kUnitEnables[] = {
    {0x418c6c, 1u << 0}, {0x41980c, 1u << 4}, {0x41be08, 1u << 2}, {0x4064c0, 1u << 31}, {0x405800, 1u << 27}, {0x419c00, 1u << 3},
};

// 7.10 step 4.9, GM107: masked writes setting the bits.
constexpr BitWrite kGm107Fixups[] = {
    {0x419e00, 0x00808080u}, {0x419ccc, 1u << 31}, {0x419f80, 1u << 31}, {0x419f88, 1u << 31},
};

// 7.8 step 5 of the floorsweep list: the distribution skip table, 0x4064d0..0x4064ec.
constexpr uint32_t kSkipTableFirst = 0x4064d0, kSkipTableLast = 0x4064ec;
constexpr uint32_t kFloorsweepStep6 = 0x406500, kFloorsweepStep7 = 0x405b00;

bool is_gm107(const NvMaxwellChip& chip) { return chip.gr == NvMaxwellGr::Gm107; }
bool is_gm20b(const NvMaxwellChip& chip) { return chip.gr == NvMaxwellGr::Gm20b; }

// The method-default port's own checks (11.1), made before anything is written.
bool methods_valid(Entries methods) {
  for (const NvMaxwellGrListEntry& e : methods) {
    if (e.count == 0 || e.klass == 0 || (e.address & 3) != 0 || (e.stride & 3) != 0) [[unlikely]] return false;
    const uint64_t last = uint64_t{e.address} + uint64_t{e.count - 1u} * e.stride;
    if (last >= 0x4000) [[unlikely]] return false;
  }
  return true;
}
// The bundle port's own checks (11.1).
bool bundles_valid(Entries bundles) {
  for (const NvMaxwellGrListEntry& e : bundles) {
    if (e.count == 0) [[unlikely]] return false;
    if (uint64_t{e.address} + uint64_t{e.count - 1u} * e.stride > 0xffffffffu) [[unlikely]] return false;
  }
  return true;
}

NvMaxwellStatus set_bits(driver::IRegisterSpace& bar0, ArrayView<const BitWrite> writes) {
  for (const BitWrite& w : writes) {
    const NvMaxwellStatus s = nvmaxwell_update(bar0, w.offset, w.bit, w.bit);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  return NvMaxwellStatus::Ok;
}

// Applies the writes of `list` whose 11.2 part is in `parts` (bit n: part n).
void apply_parts(driver::IRegisterSpace& bar0, const NvMaxwellRegWrites& list, uint32_t parts) {
  for (const NvMaxwellRegWrite& w : list.view()) {
    if ((parts >> nvmaxwell_gr_buffer_write_part(w.offset)) & 1u) {
      if (w.mask == 0xffffffffu) bar0.write32(w.offset, w.value);
      else (void)bar0.update32(w.offset, w.mask, w.value & w.mask);
    }
  }
}

class Generation {
 public:
  Generation(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, nv_falcon::NvFalconGr& gr,
             const NvMaxwellGoldenInputs& in, const NvMaxwellGoldenMemory& memory, NvMaxwellGoldenReport& report)
      : chip_(chip), bar0_(bar0), time_(time), gr_(gr), in_(in), memory_(memory), report_(report) {}

  NvMaxwellStatus check() const;
  NvMaxwellStatus run(ByteBuffer& out);

 private:
  NvMaxwellStatus wait_idle() { return nvmaxwell_gr_wait_idle(bar0_, time_, in_.gr_engine); }
  NvMaxwellStatus falcon(nv_falcon::NvFalconStatus status) {
    report_.falcon = status;
    return nvmaxwell_from_falcon(status);
  }
  NvMaxwellStatus bind();
  NvMaxwellStatus save();
  NvMaxwellStatus buffer_writes();
  NvMaxwellStatus main_dgpu();
  NvMaxwellStatus main_gm20b();
  NvMaxwellStatus fixups();
  NvMaxwellStatus context_lists();
  NvMaxwellStatus save_idle_timeout() {
    report_.idle_timeout = bar0_.read32(golden::kIdleTimeout);
    const NvMaxwellStatus s = nvmaxwell_check_read(report_.idle_timeout);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
    bar0_.write32(golden::kIdleTimeout, 0);
    idle_saved_ = true;
    return NvMaxwellStatus::Ok;
  }
  void restore_idle_timeout() {
    if (!idle_saved_) return;
    bar0_.write32(golden::kIdleTimeout, report_.idle_timeout);
    idle_saved_ = false;
  }
  Entries bundles() const { return is_gm107(chip_) ? Entries(kNvMaxwellGm107Bundles) : in_.bundles; }
  Entries methods() const { return is_gm107(chip_) ? Entries(kNvMaxwellGm107Methods) : in_.methods; }

  const NvMaxwellChip& chip_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  nv_falcon::NvFalconGr& gr_;
  const NvMaxwellGoldenInputs& in_;
  const NvMaxwellGoldenMemory& memory_;
  NvMaxwellGoldenReport& report_;
  bool idle_saved_ = false;
};

NvMaxwellStatus Generation::check() const {
  if (!in_.topology || !in_.scratch || in_.context_size < kGrContextHeaderBytes) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (in_.nouveau_firmware && chip_.gr != NvMaxwellGr::Gm107 && chip_.gr != NvMaxwellGr::Gm200) [[unlikely]]
    return NvMaxwellStatus::Unsupported;   // 7.9 step 14: nouveau's firmware runs on GM107/GM108, and GM200..GM206 by choice
  // The lists: GM107/GM108 take the generated ones, every other chip the parsed firmware files.
  if (is_gm107(chip_)) {
    if (!in_.ctx.empty() || !in_.bundles.empty() || !in_.methods.empty()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  } else {
    if (in_.ctx.empty() || in_.bundles.empty() || in_.methods.empty()) [[unlikely]] return NvMaxwellStatus::BadArgument;
    if (!nvmaxwell_gr_list_valid(in_.ctx) || !bundles_valid(in_.bundles) || !methods_valid(in_.methods)) [[unlikely]]
      return NvMaxwellStatus::BadArgument;
  }
  // The memory.
  if ((memory_.instance_address & 0xfff) != 0 || memory_.instance_address >= (1ull << 40) || (memory_.instance_target & ~0x30000000u) != 0)
    [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  if (memory_.instance.size() < kInstanceGrContextHigh + 4) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (memory_.context.size() < uint64_t{kGrGoldenReserved} + in_.context_size) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if ((memory_.context_va & 0xfff) != 0 || memory_.context_va > kGrBufferVaLimit - kGrGoldenReserved - in_.context_size) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  return NvMaxwellStatus::Ok;
}

// 7.10 step 3.
NvMaxwellStatus Generation::bind() {
  const uint32_t word = report_.instance_word;
  if (!in_.nouveau_firmware) {
    const NvMaxwellStatus s = falcon(gr_.bind_pointer(word));
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
    // The ZCULL and PM words of the image being generated.
    const ByteView image = memory_.context.subview(kGrGoldenReserved, in_.context_size);
    bool ok = nv_memfifo::nvmf_store32(image, 0x1c, 1);
    ok &= nv_memfifo::nvmf_store32(image, 0x20, 0);
    ok &= nv_memfifo::nvmf_store32(image, 0x28, 0);
    ok &= nv_memfifo::nvmf_store32(image, 0x2c, 0);
    if (!ok) [[unlikely]] return NvMaxwellStatus::BadArgument;   // context_size >= the header: cannot happen
    return NvMaxwellStatus::Ok;
  }
  bar0_.write32(golden::kFecsScratchClr0, 0x80000000u);
  bar0_.write32(golden::kFecsMethodData, word);
  bar0_.write32(golden::kFecsMethodPush, golden::kNouveauLoadCommand);
  return nvmaxwell_poll(bar0_, time_, golden::kFecsScratch0, 0x80000000u, 0x80000000u);
}

// 7.10 step 5.
NvMaxwellStatus Generation::save() {
  if (!in_.nouveau_firmware) {
    const NvMaxwellStatus s = falcon(gr_.wfi_golden_save(report_.instance_word));
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
    return nvmaxwell_update(bar0_, golden::kFecsCurrentContext, 0x80000000u, 0);
  }
  NvMaxwellStatus s = nvmaxwell_update(bar0_, golden::kFecsNewContext, 0x80000000u, 0);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  bar0_.write32(golden::kFecsSaveTrigger, 0x100);
  return nvmaxwell_poll(bar0_, time_, golden::kFecsCurrentContext, 0x80000000u, 0);
}

NvMaxwellStatus Generation::buffer_writes() {
  NvMaxwellGrBufferSizes sizes;
  NvMaxwellStatus s = nvmaxwell_gr_buffer_sizes(chip_, *in_.topology, &sizes);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  return nvmaxwell_gr_buffer_writes(chip_, *in_.topology, memory_.buffers, sizes, in_.scratch);
}

// 7.10 step 4.1: the context register lists.
NvMaxwellStatus Generation::context_lists() {
  if (!is_gm107(chip_)) return nvmaxwell_gr_write_list(bar0_, in_.ctx);
  const Entries lists[] = {Entries(kNvMaxwellGm107CtxHub), Entries(kNvMaxwellGm107CtxGpc0), Entries(kNvMaxwellGm107CtxZcull),
                           Entries(kNvMaxwellGm107CtxGpc1), Entries(kNvMaxwellGm107CtxTpc), Entries(kNvMaxwellGm107CtxPpc)};
  for (Entries list : lists) {
    const NvMaxwellStatus s = nvmaxwell_gr_write_list(bar0_, list);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  return NvMaxwellStatus::Ok;
}

// 7.10 step 4.9.
NvMaxwellStatus Generation::fixups() {
  if (is_gm107(chip_)) return set_bits(bar0_, ArrayView<const BitWrite>(kGm107Fixups));
  if (chip_.gr == NvMaxwellGr::Gm200) {
    bar0_.write32(0x418e94, 0xc4230000u);
    bar0_.write32(0x418e4c, 0x70000000u);
  }
  if (chip_.gr != NvMaxwellGr::Gp10b) {   // GM200..GP108 (GM20B has its own order without fix-ups)
    const NvMaxwellStatus s = nvmaxwell_update(bar0_, 0x419a3c, (1u << 4) | (1u << 2), 0);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  if (chip_.id == NvMaxwellChipId::Gp102) return nvmaxwell_update(bar0_, 0x408840, 0x3, 0);
  return NvMaxwellStatus::Ok;
}

// 7.10 step 4, GM107..GP108 and GP10B.
NvMaxwellStatus Generation::main_dgpu() {
  NvMaxwellStatus s = context_lists();                                                     // 4.1
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = wait_idle(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;                    // 4.2
  if (s = save_idle_timeout(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = buffer_writes(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;                // 4.3
  apply_parts(bar0_, *in_.scratch, 0x7);
  if (s = set_bits(bar0_, ArrayView<const BitWrite>(kUnitEnables)); s != NvMaxwellStatus::Ok) [[unlikely]] return s;   // 4.4
  if (s = nvmaxwell_gr_floorsweep(chip_, *in_.topology, in_.scratch); s != NvMaxwellStatus::Ok) [[unlikely]] return s;  // 4.5
  in_.scratch->apply(bar0_);
  if (s = wait_idle(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;                    // 4.6
  if (s = nvmaxwell_gr_send_bundles(bar0_, time_, in_.gr_engine, bundles()); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  restore_idle_timeout();                                                                  // 4.7
  if (s = nvmaxwell_gr_send_method_defaults(bar0_, methods()); s != NvMaxwellStatus::Ok) [[unlikely]] return s;   // 4.8
  if (s = fixups(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;                       // 4.9
  return wait_idle();                                                                      // 4.10
}

// 7.10 step 4, the GM20B order.
NvMaxwellStatus Generation::main_gm20b() {
  NvMaxwellStatus s = context_lists();
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = wait_idle(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = save_idle_timeout(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = buffer_writes(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  apply_parts(bar0_, *in_.scratch, 1u << 2);   // attribute buffer and setup
  if (s = set_bits(bar0_, ArrayView<const BitWrite>(kUnitEnables)); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  // The floorsweep in the GM20B form: steps 1-3 of 7.8, the skip table cleared, 0x405b00, then 0x408908 from 0x410108, the TPC mask
  // (four bits per GPC on GM20B) and the SM ID configuration. Step 6 (0x406500) is not part of it.
  if (s = nvmaxwell_gr_floorsweep(chip_, *in_.topology, in_.scratch); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  for (const NvMaxwellRegWrite& w : in_.scratch->view()) {
    if (w.offset == kFloorsweepStep6) continue;
    const bool skip_table = w.offset >= kSkipTableFirst && w.offset <= kSkipTableLast;
    bar0_.write32(w.offset, skip_table ? 0 : w.value);   // GM20B's floorsweep list has no masked writes (step 8 is GM107's)
    if (w.offset == kFloorsweepStep7) {
      const uint32_t tpcs = bar0_.read32(golden::kGm20bTpcCount);
      if (s = nvmaxwell_check_read(tpcs); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
      bar0_.write32(golden::kGm20bTpcCountCopy, tpcs | 0x80000000u);
    }
  }
  if (s = wait_idle(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  restore_idle_timeout();
  if (s = wait_idle(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = nvmaxwell_gr_send_method_defaults(bar0_, methods()); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = wait_idle(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = nvmaxwell_gr_send_bundles(bar0_, time_, in_.gr_engine, bundles()); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (s = buffer_writes(); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  apply_parts(bar0_, *in_.scratch, 1u << 0);   // page pool
  apply_parts(bar0_, *in_.scratch, 1u << 1);   // bundle buffer
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus Generation::run(ByteBuffer& out) {
  // Step 1.
  NvMaxwellStatus s = nvmaxwell_gr_golden_reset(bar0_, time_, gr_, &report_.falcon);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  // Step 2: the context pointer (the image follows CB_RESERVED).
  if (s = nvmaxwell_gr_bind_context(memory_.instance, memory_.context_va + kGrGoldenReserved); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  report_.instance_word = golden::kInstanceValid | memory_.instance_target | static_cast<uint32_t>(memory_.instance_address >> 12);

  s = bind();
  if (s == NvMaxwellStatus::Ok) {
    report_.bound = true;
    s = is_gm20b(chip_) ? main_gm20b() : main_dgpu();
  }
  restore_idle_timeout();   // after a failed step: PGRAPH keeps its idle timeout
  if (s == NvMaxwellStatus::Ok) s = save();
  if (s == NvMaxwellStatus::Ok) {
    report_.saved = true;
    // Step 6: the image to system memory.
    out.clear();
    if (!out.append(memory_.context.subview(kGrGoldenReserved, in_.context_size))) [[unlikely]] s = NvMaxwellStatus::OutOfMemory;
    else report_.image_bytes = in_.context_size;
  }
  (void)nvmaxwell_gr_unbind_context(memory_.instance);   // the instance block is at least 0x218 bytes (checked)
  if (s != NvMaxwellStatus::Ok) [[unlikely]] out.clear();
  return s;
}

}  // namespace

uint32_t nvmaxwell_gr_buffer_write_part(uint32_t offset) {
  switch (offset) {
    case 0x40800c: case 0x408010: case 0x419004: case 0x419008: case 0x4064cc: case 0x418e30: return 0;
    case 0x408004: case 0x408008: case 0x418e24: case 0x418e28: case 0x4064c8: return 1;
    default: return 2;
  }
}

NvMaxwellStatus nvmaxwell_gr_golden_reset(driver::IRegisterSpace& bar0, driver::ITimeSource& time, nv_falcon::NvFalconGr& gr,
                                          nv_falcon::NvFalconStatus* falcon) {
  bar0.write32(golden::kFePowerMode, golden::kFePowerForceOn);
  NvMaxwellStatus s = nvmaxwell_poll(bar0, time, golden::kFePowerMode, golden::kFePowerBusy, 0);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  const nv_falcon::NvFalconStatus reset = gr.reset();
  if (falcon) *falcon = reset;
  if (reset != nv_falcon::NvFalconStatus::Ok) [[unlikely]] return nvmaxwell_from_falcon(reset);
  bar0.write32(golden::kFePowerMode, golden::kFePowerAuto);
  if (s = nvmaxwell_poll(bar0, time, golden::kFePowerMode, golden::kFePowerBusy, 0); s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  bar0.write32(golden::kSccRamInit, 1);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_gr_golden(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, nv_falcon::NvFalconGr& gr,
                                    const NvMaxwellGoldenInputs& in, const NvMaxwellGoldenMemory& memory, ByteBuffer& out,
                                    NvMaxwellGoldenReport* report) {
  NvMaxwellGoldenReport local;
  NvMaxwellGoldenReport& r = report ? *report : local;
  r = NvMaxwellGoldenReport{};
  Generation generation(chip, bar0, time, gr, in, memory, r);
  const NvMaxwellStatus s = generation.check();
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  return generation.run(out);
}

}  // namespace hardware::nv_maxwell
