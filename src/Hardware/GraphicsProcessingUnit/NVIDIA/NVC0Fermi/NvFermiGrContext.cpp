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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrContext.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMaster.hpp"

namespace hardware::nv_fermi {
namespace {

constexpr uint64_t k40Bits = uint64_t{1} << 40;

// 11.3 registers.
constexpr uint32_t kFePower = 0x404170;
constexpr uint32_t kFePowerForceOn = 0x12;
constexpr uint32_t kFePowerAuto = 0x10;
constexpr uint32_t kFePowerBusy = 0x10;       // bit 4
constexpr uint32_t kSccRamInit = 0x40802c;
constexpr uint32_t kIdleTimeout = 0x404154;
constexpr uint32_t kFinalMask = 0x419cb8;
constexpr uint32_t kFecsIntrTrigger = 0x409000;
constexpr uint32_t kFecsNextChannel = 0x409b04;
constexpr uint32_t kFecsCurrentChannel = 0x409b00;
constexpr uint32_t kCtxValid = 0x80000000u;   // bit 31 of 0x409b00 / 0x409b04

// The image header words of 11.2 item 3.
constexpr uint32_t kHeaderBytes = 0x100;

void put32(ByteView bytes, uint64_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}

bool add(NvFermiPatchList* list, uint32_t address, uint32_t value) {
  if (list->count >= kNvfMaxPatchPairs) [[unlikely]] return false;
  list->pairs[list->count++] = {address, value};
  return true;
}

}  // namespace

NvFermiAttribParams nvf_gr_attrib_params(const NvFermiChip& chip) {
  switch (chip.id) {
    case NvFermiChipId::Gf108:
    case NvFermiChipId::Gf119: return {NvFermiAttribForm::Alpha, 0x218, 0x324};
    case NvFermiChipId::Gf117: return {NvFermiAttribForm::Ppc, 0x324, 0x7ff};
    default: return {NvFermiAttribForm::Basic, 0, 0};
  }
}

uint32_t nvf_gr_attrib_buffer_bytes(const NvFermiChip& chip, const NvFermiGrTopology& topology) {
  const NvFermiAttribParams p = nvf_gr_attrib_params(chip);
  return 0x20u * (kNvfAttribNrMax + p.alpha_nr_max) * topology.tpc_total;   // at most 0x20 * 0xb23 * 16: no overflow
}

NvFermiStatus nvf_gr_patch_list(const NvFermiChip& chip, const NvFermiGrTopology& topology, const NvFermiGrGlobals& globals,
                                NvFermiPatchList* out) {
  if (!out || topology.tpc_total == 0 || topology.gpc_nr == 0 || topology.gpc_nr > kNvfMaxGpcs) [[unlikely]] return NvFermiStatus::BadArgument;
  const bool aligned = (globals.page_pool_va & (kNvfGlobalAlignment - 1)) == 0 && (globals.bundle_va & (kNvfGlobalAlignment - 1)) == 0 &&
                       (globals.attrib_va & (kNvfAttribAlignment - 1)) == 0;
  const bool fits = globals.page_pool_va < k40Bits && globals.bundle_va < k40Bits && globals.attrib_va < k40Bits;
  if (!aligned || !fits) [[unlikely]] return NvFermiStatus::BadArgument;
  NvFermiPatchList list;
  const uint32_t pool = static_cast<uint32_t>(globals.page_pool_va >> 8);
  const uint32_t bundle = static_cast<uint32_t>(globals.bundle_va >> 8);
  const uint32_t attrib = static_cast<uint32_t>(globals.attrib_va >> 12);   // < 2^28
  // Page pool.
  (void)add(&list, 0x40800c, pool);
  (void)add(&list, 0x408010, 0x80000000u);
  (void)add(&list, 0x419004, pool);
  (void)add(&list, 0x419008, 0);
  // Bundle buffer.
  (void)add(&list, 0x408004, bundle);
  (void)add(&list, 0x408008, 0x80000000u | (kNvfBundleBytes >> 8));
  (void)add(&list, 0x418808, bundle);
  (void)add(&list, 0x41880c, 0x80000000u | (kNvfBundleBytes >> 8));
  // Attribute buffer.
  (void)add(&list, 0x418810, 0x80000000u | attrib);
  (void)add(&list, 0x419848, 0x10000000u | attrib);
  // Attribute partitioning.
  const NvFermiAttribParams p = nvf_gr_attrib_params(chip);
  bool ok = true;
  if (p.form == NvFermiAttribForm::Basic) {
    ok &= add(&list, 0x405830, kNvfAttribNr << 16);
    uint32_t bo = 0;
    for (uint32_t g = 0; g < topology.gpc_nr; ++g) {
      for (uint32_t t = 0; t < topology.tpc_nr[g] && t < kNvfMaxTpcsPerGpc; ++t) {
        ok &= add(&list, nvf_tpc_unit(g, t, 0x520), kNvfAttribNr << 16 | bo);
        bo += kNvfAttribNrMax;
      }
    }
  } else {
    ok &= add(&list, 0x405830, kNvfAttribNr << 16 | p.alpha_nr);
    ok &= add(&list, 0x4064c4, (p.alpha_nr / 4) << 16 | 0xffffu);
    uint32_t bo = 0;
    uint32_t ao = kNvfAttribNrMax * topology.tpc_total;
    if (p.form == NvFermiAttribForm::Alpha) {
      for (uint32_t g = 0; g < topology.gpc_nr; ++g) {
        for (uint32_t t = 0; t < topology.tpc_nr[g] && t < kNvfMaxTpcsPerGpc; ++t) {
          ok &= add(&list, nvf_tpc_unit(g, t, 0x520), 1u << 28 | kNvfAttribNr << 16 | bo);
          ok &= add(&list, nvf_tpc_unit(g, t, 0x544), p.alpha_nr << 16 | ao);
          bo += kNvfAttribNrMax;
          ao += p.alpha_nr_max;
        }
      }
    } else {
      // GF117: one PPC per GPC (1.5, the m < 1 of 7.6), its TPCs from the mask read at bring-up.
      for (uint32_t g = 0; g < topology.gpc_nr; ++g) {
        const uint32_t n = static_cast<uint32_t>(__builtin_popcount(topology.ppc_tpc_mask[g]));
        if (n == 0) continue;
        ok &= add(&list, nvf_ppc_unit(g, 0, 0xc0), 1u << 28 | (kNvfAttribNr * n) << 16 | bo);
        bo += kNvfAttribNrMax * n;
        ok &= add(&list, nvf_ppc_unit(g, 0, 0xe4), (p.alpha_nr * n) << 16 | ao);
        ao += p.alpha_nr_max * n;
      }
    }
  }
  if (!ok) [[unlikely]] return NvFermiStatus::NoSpace;   // (cannot happen within the die counts of 1.5)
  *out = list;
  return NvFermiStatus::Ok;
}

void nvf_gr_write_patch_direct(driver::IRegisterSpace& bar0, const NvFermiPatchList& list) {
  for (const NvFermiPatchPair& pair : list.view()) bar0.write32(pair.address, pair.value);
}

NvFermiStatus nvf_gr_fill_channel_context(NvFermiCtxFirmware firmware, ConstByteView golden, const NvFermiPatchList& list, uint64_t patch_va,
                                          ByteView image, ByteView patch_buffer) {
  if (golden.size() < kHeaderBytes || image.size() != golden.size() || patch_buffer.size() != kNvfPatchListBytes) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  if ((patch_va & (kNvfGlobalAlignment - 1)) != 0 || patch_va >= k40Bits || list.count > kNvfMaxPatchPairs) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  (void)image.copy_from(golden);   // (same size)
  patch_buffer.fill(0);
  uint64_t offset = 0;
  for (const NvFermiPatchPair& pair : list.view()) {
    put32(patch_buffer, offset, pair.address);
    put32(patch_buffer, offset + 4, pair.value);
    offset += 8;
  }
  if (firmware == NvFermiCtxFirmware::BuiltIn) {
    put32(image, 0x00, list.count);
    put32(image, 0x04, static_cast<uint32_t>(patch_va >> 8));
  } else {
    put32(image, 0x10, list.count);
    put32(image, 0x14, static_cast<uint32_t>(patch_va));
    put32(image, 0x18, static_cast<uint32_t>(patch_va >> 32));
    put32(image, 0x1c, 1);
    put32(image, 0x20, 0);
    put32(image, 0x28, 0);
    put32(image, 0x2c, 0);
    put32(image, 0xf4, 0);
    put32(image, 0xf8, 0);
  }
  return NvFermiStatus::Ok;
}

const char* nvf_golden_step_name(NvFermiGoldenReport::Step step) {
  using S = NvFermiGoldenReport::Step;
  switch (step) {
    case S::None: return "none";
    case S::Power: return "front-end power on";
    case S::PowerAuto: return "front-end power auto";
    case S::Bind: return "context binding";
    case S::Current: return "channel current";
    case S::Lists: return "golden lists";
    case S::Idle: return "idle after the lists";
    case S::Patch: return "global buffers";
    case S::FloorSweep: return "floor-sweeping";
    case S::Icmd: return "bundle upload";
    case S::Mthd: return "method upload";
    case S::Final: return "final idle";
    case S::Save: return "save";
    case S::Done: return "done";
  }
  return "?";
}

NvFermiStatus nvf_gr_golden_generate(const NvFermiChip& chip, const NvFermiGrTopology& topology, const NvFermiGoldenParams& params,
                                     INvFermiGrContextBinding& binding, NvFermiFecs& fecs, driver::IRegisterSpace& bar0,
                                     driver::ITimeSource& time, ByteView golden, NvFermiGoldenReport* report) {
  using S = NvFermiGoldenReport::Step;
  NvFermiGoldenReport local;
  NvFermiGoldenReport& r = report ? *report : local;
  r.step = S::None;
  if (chip.lists == nullptr || chip.lists->icmd == nullptr || params.context_bytes < kHeaderBytes) [[unlikely]] return NvFermiStatus::BadArgument;
  if (params.firmware != fecs.firmware() || golden.size() != params.context_bytes) [[unlikely]] return NvFermiStatus::BadArgument;
  if ((params.instance & 0xfff) != 0 || params.instance >= k40Bits || (params.buffer_va & 0xfff) != 0) [[unlikely]] return NvFermiStatus::BadArgument;
  if (params.buffer_va >= k40Bits - kNvfGoldenDummyBytes - params.context_bytes) [[unlikely]] return NvFermiStatus::BadArgument;
  ByteView image;
  if (!params.buffer.try_subview(kNvfGoldenDummyBytes, params.context_bytes, &image)) [[unlikely]] return NvFermiStatus::BadArgument;
  NvFermiPatchList patch;
  NvFermiStatus status = nvf_gr_patch_list(chip, topology, params.globals, &patch);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;

  // 1-4.
  r.step = S::Power;
  bar0.write32(kFePower, kFePowerForceOn);
  if (!bar0.poll32(kFePower, kFePowerBusy, 0, time, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] return NvFermiStatus::Timeout;
  fecs.reset();
  r.step = S::PowerAuto;
  bar0.write32(kFePower, kFePowerAuto);
  if (!bar0.poll32(kFePower, kFePowerBusy, 0, time, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] return NvFermiStatus::Timeout;
  bar0.write32(kSccRamInit, 1);

  // 5. The context pointer of the channel at the image after the dummy area.
  r.step = S::Bind;
  status = binding.bind_graph_context(params.buffer_va + kNvfGoldenDummyBytes);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;

  bool gate_closed = false, timeout_saved = false;
  uint32_t saved_timeout = 0;
  auto fail = [&](NvFermiStatus failure) {
    if (timeout_saved) bar0.write32(kIdleTimeout, saved_timeout);
    if (gate_closed) nvf_firmware_gate(bar0, true);
    (void)binding.unbind_graph_context();   // (the failure being reported is the first one)
    return failure;
  };

  // 6. The channel made current.
  r.step = S::Current;
  status = fecs.bind_channel(params.instance);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(status);
  if (params.firmware == NvFermiCtxFirmware::Nvidia) {
    put32(image, 0x1c, 1);
    put32(image, 0x20, 0);
    put32(image, 0x28, 0);
    put32(image, 0x2c, 0);
  }

  // 7. The main sequence.
  r.step = S::Lists;
  nvf_firmware_gate(bar0, false);
  gate_closed = true;
  for (const tables::Lists& lists : chip.lists->golden) nvf_gr_write_lists(bar0, lists);
  r.step = S::Idle;
  status = nvf_gr_wait_idle(bar0, time);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(status);
  saved_timeout = bar0.read32(kIdleTimeout);
  timeout_saved = true;
  bar0.write32(kIdleTimeout, 0);
  r.step = S::Patch;
  nvf_gr_write_patch_direct(bar0, patch);
  nvf_gr_chip_extras(chip, bar0);
  r.step = S::FloorSweep;
  status = nvf_gr_floor_sweep(chip, topology, bar0);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(status);
  r.step = S::Icmd;
  status = nvf_gr_wait_idle(bar0, time);
  if (status == NvFermiStatus::Ok) status = nvf_gr_upload_icmd(bar0, time, *chip.lists->icmd);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(status);
  bar0.write32(kIdleTimeout, saved_timeout);
  timeout_saved = false;
  r.step = S::Mthd;
  nvf_gr_upload_mthd(bar0, chip.lists->mthd);
  r.step = S::Final;
  nvf_firmware_gate(bar0, true);
  gate_closed = false;
  (void)bar0.update32(kFinalMask, 0x00007c00u, 0);
  status = nvf_gr_wait_idle(bar0, time);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(status);

  // 8. Save.
  r.step = S::Save;
  if (params.firmware == NvFermiCtxFirmware::BuiltIn) {
    (void)bar0.update32(kFecsNextChannel, kCtxValid, 0);
    bar0.write32(kFecsIntrTrigger, 0x100);
    if (!bar0.poll32(kFecsCurrentChannel, kCtxValid, 0, time, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] return fail(NvFermiStatus::Timeout);
  } else {
    status = fecs.golden_save(params.instance);
    if (status != NvFermiStatus::Ok) [[unlikely]] return fail(status);
    (void)bar0.update32(kFecsCurrentChannel, kCtxValid, 0);
  }

  // 9. The copy, the binding cleared.
  (void)golden.copy_from(ConstByteView(image));   // (same size)
  status = binding.unbind_graph_context();
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  r.step = S::Done;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_gr_bring_up(const NvFermiChip& chip, const NvFermiGrTopology& topology, const NvFermiZbc& zbc, const NvFermiGrInitParams& params,
                              const NvFermiCtxImages& images, uint32_t golden_bytes, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                              NvFermiCtxInfo* info) {
  if (!info) [[unlikely]] return NvFermiStatus::BadArgument;
  NvFermiStatus status = nvf_gr_init_hw(chip, topology, zbc, params, bar0, time);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  status = nvf_ctx_load(chip, params.firmware, images, bar0, time, info);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  if (golden_bytes != 0 && info->context_bytes != golden_bytes) [[unlikely]] return NvFermiStatus::DeviceError;
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
