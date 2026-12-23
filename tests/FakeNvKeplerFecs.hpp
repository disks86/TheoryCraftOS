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

// Host tests only: FECS and GPCCS running NVIDIA's external context-switch firmware, as docs/Hardware/Nvidia/NVE0Kepler.md 8.2 and 11.5
// describe them from the host's side, written from the document and not from the unit's code:
//
//   - the two falcons' capability registers (HWCFG: IMEM and DMEM sizes in 256-byte blocks; HWCFG1: core version 4, "fuc4"), and their
//     IMEM (0x180 control, 0x184 data, 0x188 tag) and DMEM (0x1c0 control, 0x1c4 data) ports, which record the words uploaded;
//   - MC_UNK260 (0x000260): an upload while it is 1 is a violation on the chips that toggle it (8.2 step 1);
//   - the start: 0x409800 must have been cleared and both DMACTLs written 0, GPCCS must be started (0x41a100 bit 1) before FECS
//     (0x409100 bit 1); then 0x409800 bit 0 reports "ready";
//   - the method FIFO (argument 0x409500, method 0x409504) with the completions of 8.2's table, CC_SCRATCH_CLR (0x409840) clearing bits
//     of 0x409800, BIND_POINTER setting 0x409b00, and WFI_GOLDEN_SAVE writing the context image.
//
// Assumptions of this model:
//  - WFI_GOLDEN_SAVE finds the image the way 10.3 and 11.5 say: the bound instance block's GR pointer (0x210/0x214, bit 2 = virtual), the
//    instance block's page directory (9.4), and the channel VM's PTEs (FakeNvKeplerVram's walker), page by page. Every page must be
//    mapped, in VRAM, privileged. The model then writes its own image: byte i = pattern(i), the FECS header magic 0x600dc0de at 0xfc,
//    and keeps the header words the driver wrote at 0x1c-0x2c (the firmware reads them, it does not clear them).
//  - BIND_POINTER refuses (bit 5) an argument without bit 31, with an aperture other than VRAM in bits 29:28, or whose block has no
//    virtual GR pointer; WFI_GOLDEN_SAVE refuses (bit 1) an argument other than the bound one, or a save before the header word 0x1c
//    reads 1 (11.5 step 6 comes before step 8).
//  - The real firmware's image layout belongs to NVIDIA; nothing here depends on it beyond the header words named in 11.5.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "FakeNvKeplerVram.hpp"
#include "RegisterModel.hpp"

namespace nvktest {

class FakeNvKeplerFecs {
 public:
  static constexpr uint32_t kFecs = 0x409000, kGpccs = 0x41a000;

  FakeNvKeplerFecs(drivertest::RegisterModel& bar0, FakeNvKeplerVram& vram, bool toggles_unk260) : bar0_(bar0), vram_(vram), unk260_(toggles_unk260) {
    for (uint32_t base : {kFecs, kGpccs}) {
      bar0_.poke(base + 0x108, uint64_t{imem_blocks} | (uint64_t{dmem_blocks} << 9));
      bar0_.poke(base + 0x12c, 4);   // core version 4, one IMEM and one DMEM port
      Port& code = base == kFecs ? fecs_code_ : gpccs_code_;
      Port& data = base == kFecs ? fecs_data_ : gpccs_data_;
      bar0_.define(base + 0x180).on_write([this, &code](uint64_t v) { code.control(v, this); });
      bar0_.define(base + 0x184).on_write([this, &code](uint64_t v) { code.word(static_cast<uint32_t>(v), this); });
      bar0_.define(base + 0x188).on_write([&code](uint64_t v) { code.tags.push_back(static_cast<uint32_t>(v)); });
      bar0_.define(base + 0x1c0).on_write([this, &data](uint64_t v) { data.control(v, this); });
      bar0_.define(base + 0x1c4).on_write([this, &data](uint64_t v) { data.word(static_cast<uint32_t>(v), this); });
    }
    bar0_.define(0x41a100).on_write([this](uint64_t v) {
      if ((v & 2) == 0) return;
      if (bar0_.writes_to(0x41a10c).empty() || bar0_.peek(0x41a10c) != 0) note("GPCCS started with its DMACTL not cleared");
      gpccs_started = true;
    });
    bar0_.define(0x409100).on_write([this](uint64_t v) {
      if ((v & 2) == 0) return;
      if (!gpccs_started) note("FECS started before GPCCS");
      if (bar0_.writes_to(0x40910c).empty() || bar0_.peek(0x40910c) != 0) note("FECS started with its DMACTL not cleared");
      if (bar0_.writes_to(0x409800).empty()) note("FECS started without 0x409800 cleared");
      fecs_started = true;
      ++starts;
      if (!never_starts) bar0_.poke_bits(0x409800, 1);
    });
    bar0_.define(0x409840).clears(0x409800);
    bar0_.define(0x409504).on_write([this](uint64_t v) { method(static_cast<uint32_t>(v)); });
  }

  // Configuration.
  uint32_t imem_blocks = 0x100, dmem_blocks = 0x40;
  uint32_t context_size = 0x2c000, zcull_size = 0x400, pm_size = 0x1200;
  bool never_starts = false, refuse_bind = false, refuse_save = false;

  // What the firmware saw.
  std::vector<uint32_t> methods, arguments;
  uint32_t watchdog = 0, bound = 0, saves = 0, starts = 0;
  bool gpccs_started = false, fecs_started = false;
  std::vector<std::string> violations;

  static uint8_t pattern(uint64_t i) { return static_cast<uint8_t>(i * 13 + 5); }
  const std::vector<uint32_t>& fecs_code() const { return fecs_code_.words; }
  const std::vector<uint32_t>& fecs_data() const { return fecs_data_.words; }
  const std::vector<uint32_t>& gpccs_code() const { return gpccs_code_.words; }
  const std::vector<uint32_t>& gpccs_data() const { return gpccs_data_.words; }
  const std::vector<uint32_t>& fecs_tags() const { return fecs_code_.tags; }
  void forget_uploads() { fecs_code_ = Port(); fecs_data_ = Port(); gpccs_code_ = Port(); gpccs_data_ = Port(); }

 private:
  struct Port {
    bool open = false;
    std::vector<uint32_t> words, tags;
    void control(uint64_t v, FakeNvKeplerFecs* fecs) {
      // 8.2: 0x01000000 = address 0, auto-increment write.
      open = v == 0x01000000u;
      if (!open) fecs->note("an upload port opened at another address or mode");
    }
    void word(uint32_t v, FakeNvKeplerFecs* fecs) {
      if (!open) fecs->note("a word written to an upload port that was not opened");
      if (fecs->unk260_ && fecs->bar0_.peek(0x000260) != 0) fecs->note("an upload while MC_UNK260 is 1");
      words.push_back(v);
    }
  };

  void note(const std::string& text) { violations.push_back(text); }

  void method(uint32_t m) {
    const uint32_t arg = static_cast<uint32_t>(bar0_.peek(0x409500));
    methods.push_back(m);
    arguments.push_back(arg);
    if (!fecs_started) note("a method before FECS started");
    switch (m) {
      case 0x21: watchdog = arg; break;
      case 0x10: bar0_.poke(0x409800, context_size); break;
      case 0x16: bar0_.poke(0x409800, zcull_size); break;
      case 0x25: bar0_.poke(0x409800, pm_size); break;
      case 0x03: bind(arg); break;
      case 0x09: save(arg); break;
      default: note("an unexpected method");
    }
  }

  uint64_t block_of(uint32_t arg) const { return uint64_t{arg & 0x0fffffffu} << 12; }

  void bind(uint32_t arg) {
    if (bar0_.peek(0x409800) & 0x30) note("BIND_POINTER without bits 5:4 cleared");
    const uint64_t block = block_of(arg);
    const bool good = (arg & 0x80000000u) != 0 && ((arg >> 28) & 3) == 0 && block + 0x1000 <= vram_.size() && (vram_.read32(block + 0x210) & 4) != 0;
    if (refuse_bind || !good) {
      bar0_.poke_bits(0x409800, 0x20);
      return;
    }
    bound = arg;
    bar0_.poke(0x409b00, arg);
    bar0_.poke_bits(0x409800, 0x10);
  }

  void save(uint32_t arg) {
    if (bar0_.peek(0x409800) & 0x3) note("WFI_GOLDEN_SAVE without bits 1:0 cleared");
    const uint64_t block = block_of(arg);
    const uint32_t lo = vram_.read32(block + 0x210), hi = vram_.read32(block + 0x214);
    const uint64_t va = (uint64_t{lo} & ~uint64_t{0xfff}) | (uint64_t{hi & 0xff} << 32);
    const uint64_t pd = vram_.directory_of_block(block);
    std::vector<uint64_t> pages;
    bool good = !refuse_save && arg == bound && (lo & 4) != 0;
    for (uint64_t off = 0; good && off < context_size; off += 0x1000) {
      const std::optional<KeplerPte> pte = vram_.translate(pd, va + off);
      if (!pte || pte->aperture != 0 || !pte->privileged || pte->page_shift != 12) {
        good = false;
        note("the golden image is not mapped privileged in VRAM");
        break;
      }
      pages.push_back(pte->physical);
    }
    if (good && vram_.read32(pages[0] + 0x1c) != 1) {
      good = false;
      note("WFI_GOLDEN_SAVE before the image header was written");
    }
    if (!good) {
      bar0_.poke_bits(0x409800, 0x2);
      return;
    }
    for (uint64_t i = 0; i < context_size; ++i) {
      const uint64_t page = i >> 12, in = i & 0xfff;
      if ((i >= 0x1c && i < 0x30) || (i >= 0xfc && i < 0x100)) continue;
      vram_.data()[pages[page] + in] = pattern(i);
    }
    vram_.write32(pages[0] + 0xfc, 0x600dc0de);
    ++saves;
    bar0_.poke_bits(0x409800, 0x1);
  }

  drivertest::RegisterModel& bar0_;
  FakeNvKeplerVram& vram_;
  bool unk260_;
  Port fecs_code_, fecs_data_, gpccs_code_, gpccs_data_;
};

}  // namespace nvktest
