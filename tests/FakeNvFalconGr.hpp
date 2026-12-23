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

// Host tests only: the firmware side of FECS and GPCCS (docs/Hardware/Nvidia/Falcon.md 8.11, NVC0Fermi.md 8.2/8.3), written from the
// document: two FakeNvFalcon cores at 0x409000 and 0x41a000 on one FakeNvGpu, the start handshakes of the external and the built-in
// firmware, the FECS method FIFO (0x409500/0x409504) with its CC_SCRATCH results, the CC_SCRATCH_CLR register and the INTR_UP error
// report. Whatever the document says must be in place before a step (the DMACTLs cleared, GPCCS started before FECS, the status words
// cleared before a method) is checked and a breach recorded in violations().
#pragma once
#include <stdint.h>
#include <mutex>
#include <string>
#include <vector>
#include "FakeNvFalcon.hpp"

namespace drivertest {

class FakeNvFalconGr {
 public:
  enum class Firmware { External, Builtin };
  // How the next method is answered.
  enum class Answer { Normal, Error, Refuse, Silent };

  FakeNvFalconGr(FakeNvGpu& gpu, Firmware firmware, uint32_t dmem_bytes = 0x2000)
      : fecs(gpu, options(0x409000, dmem_bytes)),
        gpccs(gpu, options(0x41a000, dmem_bytes)),
        gpu_(gpu),
        firmware_(firmware) {
    gpu_.bar.define(0x409840).clears(0x409800);
    gpu_.bar.define(0x409c20).clears(0x409c18);
    gpu_.bar.define(0x409504).on_write([this](uint64_t v) { method(static_cast<uint32_t>(v)); });
    gpccs.on_start = [this](FakeNvFalcon&) {
      std::lock_guard<std::mutex> guard(m_);
      if (firmware_ == Firmware::External && peek(0x41a10c) != 0) violations_.push_back("GPCCS started with DMACTL set");
      gpccs_started_ = true;
    };
    fecs.on_start = [this](FakeNvFalcon&) { fecs_start(); };
  }

  FakeNvFalcon fecs;
  FakeNvFalcon gpccs;

  // What the firmware reports.
  uint32_t context_size = 0x2b000, zcull_size = 0x340, pm_size = 0x1200, reglist_size = 0x800;
  bool never_starts = false;
  Answer answer = Answer::Normal;

  // What the firmware saw.
  std::vector<uint32_t> methods() const { std::lock_guard<std::mutex> guard(m_); return methods_; }
  std::vector<uint32_t> arguments() const { std::lock_guard<std::mutex> guard(m_); return arguments_; }
  void clear_methods() {
    std::lock_guard<std::mutex> guard(m_);
    methods_.clear();
    arguments_.clear();
  }
  uint32_t watchdog() const { std::lock_guard<std::mutex> guard(m_); return watchdog_; }
  uint32_t bound() const { std::lock_guard<std::mutex> guard(m_); return bound_; }
  uint32_t reglist_instance() const { std::lock_guard<std::mutex> guard(m_); return reglist_instance_; }
  uint32_t reglist_address() const { std::lock_guard<std::mutex> guard(m_); return reglist_address_; }
  bool gpccs_started() const { std::lock_guard<std::mutex> guard(m_); return gpccs_started_; }
  bool fecs_started() const { std::lock_guard<std::mutex> guard(m_); return fecs_started_; }
  std::vector<std::string> violations() const {
    std::vector<std::string> all;
    {
      std::lock_guard<std::mutex> guard(m_);
      all = violations_;
    }
    for (const auto& v : fecs.violations()) all.push_back("fecs " + v);
    for (const auto& v : gpccs.violations()) all.push_back("gpccs " + v);
    return all;
  }

 private:
  static FakeNvFalcon::Options options(uint32_t base, uint32_t dmem_bytes) {
    FakeNvFalcon::Options o;
    o.base = base;
    o.version = 4;
    o.scrub = FakeNvFalcon::Scrub::None;
    o.imem_bytes = 0x8000;
    o.dmem_bytes = dmem_bytes;
    return o;
  }
  uint32_t peek(uint32_t reg) const { return static_cast<uint32_t>(gpu_.bar.peek(reg)); }
  void poke(uint32_t reg, uint32_t value) { gpu_.bar.poke(reg, value); }

  void fecs_start() {
    std::lock_guard<std::mutex> guard(m_);
    fecs_started_ = true;
    if (firmware_ == Firmware::External) {
      if (!gpccs_started_) violations_.push_back("FECS started before GPCCS");
      if (peek(0x40910c) != 0) violations_.push_back("FECS started with DMACTL set");
      if (peek(0x409800) != 0) violations_.push_back("FECS started with CC_SCRATCH[0] not cleared");
      if (!never_starts) poke(0x409800, peek(0x409800) | 1);
      return;
    }
    if (peek(0x40910c) != 0) violations_.push_back("FECS started with DMACTL set");
    gpccs_started_ = true;   // the built-in FECS firmware starts the GPCCS units itself
    if (!never_starts) {
      poke(0x409804, context_size);
      poke(0x409800, peek(0x409800) | 0x80000000u);
    }
  }

  void method(uint32_t number) {
    std::lock_guard<std::mutex> guard(m_);
    const uint32_t argument = peek(0x409500);
    methods_.push_back(number);
    arguments_.push_back(argument);
    if (!fecs_started_) violations_.push_back("method " + std::to_string(number) + " before FECS started");
    const Answer how = answer;
    answer = Answer::Normal;
    if (how == Answer::Silent) return;
    const uint32_t scratch0 = peek(0x409800);
    if (how == Answer::Refuse) {
      poke(0x409814, 1);   // BAD_COMMAND
      poke(0x409c18, peek(0x409c18) | 1);
      return;
    }
    const bool fail = how == Answer::Error;
    switch (number) {
      case 0x03:
        if (scratch0 & 0x30) violations_.push_back("bind pointer with CC_SCRATCH[0] bits 5:4 set");
        if (!fail) bound_ = argument;
        poke(0x409800, scratch0 | (fail ? 0x20u : 0x10u));
        break;
      case 0x04:
      case 0x38:
      case 0x39:
        if (peek(0x409804) != 0xffffffffu || scratch0 != 0 || argument != 0xffffffffu) violations_.push_back("halt-type method without its set-up");
        poke(0x409804, fail ? 2u : 1u);
        break;
      case 0x09:
        if (scratch0 & 0x3) violations_.push_back("golden save with CC_SCRATCH[0] bits 1:0 set");
        poke(0x409800, scratch0 | (fail ? 0x2u : 0x1u));
        break;
      case 0x10:
      case 0x16:
      case 0x25:
      case 0x30: {
        if (scratch0 != 0) violations_.push_back("size query with CC_SCRATCH[0] not cleared");
        if (argument != (number == 0x30 ? 1u : 0u)) violations_.push_back("size query with the wrong argument");
        const uint32_t size = number == 0x10 ? context_size : number == 0x16 ? zcull_size : number == 0x25 ? pm_size : reglist_size;
        poke(0x409800, size);
        break;
      }
      case 0x21:
        if (scratch0 != 0) violations_.push_back("watchdog with CC_SCRATCH[0] not cleared");
        watchdog_ = argument;
        break;
      case 0x31:
      case 0x32:
        if (scratch0 != 0 || argument != 1) violations_.push_back("register-list method without its set-up");
        if (number == 0x31) reglist_instance_ = peek(0x409810);
        else reglist_address_ = peek(0x409810);
        poke(0x409800, fail ? 2u : 1u);
        break;
      default:
        poke(0x409814, 1);
        poke(0x409c18, peek(0x409c18) | 1);
        break;
    }
  }

  FakeNvGpu& gpu_;
  Firmware firmware_;
  mutable std::mutex m_;
  bool gpccs_started_ = false, fecs_started_ = false;
  std::vector<uint32_t> methods_, arguments_;
  uint32_t watchdog_ = 0, bound_ = 0, reglist_instance_ = 0, reglist_address_ = 0;
  std::vector<std::string> violations_;
};

}  // namespace drivertest
