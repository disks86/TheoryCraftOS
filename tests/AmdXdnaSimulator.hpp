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

#pragma once
// A pretend AMD NPU for host tests, as far as its registers go: the SMU and PSP mailboxes, and firmware that answers management messages.
#include <stdlib.h>
#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "Hardware/NeuralProcessingUnit/AMD/AmdXdnaDevice.hpp"

using namespace hardware;

// Plain memory for the firmware buffers, so the pretend PSP can look at what it was given.
struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  bool fail = false;
  int64_t left = -1;                    // allocations until they start to fail, or -1
  std::map<uint64_t, uint64_t> blocks;  // address to size
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (fail || left == 0) return nullptr;
    left -= left > 0;
    void* p = aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
    if (p) ++live, blocks[reinterpret_cast<uint64_t>(p)] = size;
    return p;
  }
  void deallocate(void* p) override {
    if (p) { --live; blocks.erase(reinterpret_cast<uint64_t>(p)); free(p); }
  }
};

// A clock that moves on a millisecond every time it is read: one-second waits end after about a thousand polls.
struct TestClock final : IClock {
  mutable uint64_t now = 0;
  uint64_t step = 1000;
  const char* name() const override { return "test clock"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint64_t now_us() const override { return now += step; }
};

struct SimBar final : INpuRegisters {
  std::map<uint64_t, uint32_t> regs;
  std::function<void(uint64_t, uint32_t)> on_write;
  std::function<void(uint64_t)> on_read;
  uint32_t read32(uint64_t offset) override {
    if (on_read) on_read(offset);
    auto it = regs.find(offset);
    return it == regs.end() ? 0 : it->second;
  }
  void write32(uint64_t offset, uint32_t value) override {
    regs[offset] = value;
    if (on_write) on_write(offset, value);
  }
  void write64(uint64_t offset, uint64_t value) override {
    write32(offset, static_cast<uint32_t>(value));
    write32(offset + 4, static_cast<uint32_t>(value >> 32));
  }
};

constexpr uint32_t kTomb = AmdXdnaMailbox::kTombstone;

struct PspCall {
  uint32_t cmd, arg0, arg1, size;
};

// A pretend NPU: SMU and PSP mailboxes, the firmware's management channel description, and the firmware's side of the rings.
struct SimNpu {
  AmdXdnaIdentity id;
  const AmdXdnaLayout& layout;
  SimBar bar[6];
  AmdXdnaBars bars;
  TestClock clock;

  // SMU
  std::vector<std::pair<uint32_t, uint32_t>> smu_log;  // (command, argument)
  bool smu_silent = false;
  uint32_t smu_result = 1, smu_fail_cmd = 0;
  // PSP
  std::vector<PspCall> psp_log;
  bool psp_never_ready = false, psp_hang = false;
  uint32_t psp_error = 0, psp_fail_cmd = 0;
  std::vector<uint8_t> firmware_seen, cert_seen;
  bool firmware_aligned = true;
  // firmware
  bool fw_running = false, fw_never_alive = false, wait_mode_stuck = false;
  uint32_t magic = AmdXdnaHw::kMgmtMagic, prot_major = 6, prot_minor = 18;
  uint32_t mbox_regs = 0, x2i_off = 0x20000, i2x_off = 0x21000, info_off = 0x30000, x2i_size = 0x400, i2x_size = 0x400;
  int32_t ring_shift = 0;  // moves the published i2x ring by this much (to push it outside the BAR)
  // firmware side of the rings (offsets inside each ring)
  uint32_t dev_x2i_head = 0, dev_i2x_tail = 0;
  bool respond = true, i2x_fill_to_end = false;
  std::vector<std::pair<uint32_t, std::vector<uint32_t>>> received;  // (opcode, payload words)
  std::function<bool(uint32_t opcode, const std::vector<uint32_t>& req, std::vector<uint32_t>& resp)> responder;
  std::function<void(std::vector<uint32_t>& message)> corrupt;  // header + payload words, before they go into the ring
  std::deque<std::vector<uint32_t>> held;                        // responses not yet delivered when `respond` is off
  uint32_t status_for = 0, status_value = 0;                     // answer this opcode with this status
  std::function<void(uint8_t bar, uint64_t offset)> after_write;  // for what else the firmware watches
  uint32_t ring_reads_outside = 0;
  uint32_t x2i_tombstones = 0, i2x_tombstones = 0, i2x_exact_end = 0;  // how often each ring wrapped, and how

  // AIE2 address helpers: BAR offsets of the rings and registers
  uint8_t ring_bar() const { return layout.sram_bar; }
  uint8_t reg_bar() const { return layout.mbox_bar; }
  bool aie4() const { return id.generation == AmdXdnaGeneration::Aie4; }
  uint32_t x2i_head_reg() const { return mbox_regs + 0x0; }
  uint32_t x2i_tail_reg() const { return mbox_regs + 0x4; }
  uint32_t i2x_head_reg() const { return mbox_regs + 0x10; }   // the interrupt register follows it at +0x14
  uint32_t i2x_tail_reg() const { return mbox_regs + 0x18; }

  SimNpu(uint16_t device, uint8_t revision) : id(amd_xdna_identify(device, revision)), layout(amd_xdna_layout(id.model)) {
    mbox_regs = 0x8000;
    if (aie4()) { x2i_off = 0x1000; i2x_off = 0x2000; info_off = 0; }
    for (uint8_t i = 0; i < 6; ++i)
      if (layout.bar_window[i]) bars.bar[i] = {&bar[i], layout.bar_window[i]};
    const AmdXdnaRegister status = layout.psp[static_cast<uint8_t>(AmdXdnaPspReg::Status)];
    if (status.present()) bar[status.bar].regs[status.offset] = AmdXdnaHw::kPspStatusReady;
    for (uint8_t i = 0; i < 6; ++i) {
      bar[i].on_write = [this, i](uint64_t off, uint32_t v) { written(i, off, v); };
    }
    bar[ring_bar()].on_read = [this](uint64_t off) {
      const bool in_x2i = off >= x2i_off && off < x2i_off + x2i_size;
      const bool in_i2x = off >= i2x_off && off < i2x_off + i2x_size;
      const bool in_info = off >= info_off && off < info_off + 64;
      const bool alive = !aie4() && off == layout.fw_alive_offset;
      if (!in_x2i && !in_i2x && !in_info && !alive) ++ring_reads_outside;
    };
    responder = [this](uint32_t opcode, const std::vector<uint32_t>& req, std::vector<uint32_t>& resp) { return default_answer(opcode, req, resp); };
  }

  uint32_t& reg(AmdXdnaRegister r) { return bar[r.bar].regs[r.offset]; }
  bool is(AmdXdnaRegister r, uint8_t b, uint64_t off) const { return r.present() && r.bar == b && r.offset == off; }
  AmdXdnaRegister smu(AmdXdnaSmuReg r) const { return layout.smu[static_cast<uint8_t>(r)]; }
  AmdXdnaRegister psp(AmdXdnaPspReg r) const { return layout.psp[static_cast<uint8_t>(r)]; }

  void written(uint8_t b, uint64_t off, uint32_t v) {
    if (is(smu(AmdXdnaSmuReg::Intr), b, off) && v == 1) smu_kick();
    if (is(psp(AmdXdnaPspReg::Intr), b, off) && v == layout.psp_notify && v != 0) psp_kick();
    if (fw_running && b == reg_bar() && off == x2i_tail_reg()) firmware_consume();
    if (fw_running && after_write) after_write(b, off);
  }

  void smu_kick() {
    const uint32_t cmd = reg(smu(AmdXdnaSmuReg::Cmd)), arg = reg(smu(AmdXdnaSmuReg::Arg));
    smu_log.push_back({cmd, arg});
    if (smu_silent) return;
    if (cmd == 5 || cmd == 6) reg(smu(AmdXdnaSmuReg::Out)) = arg;  // the clock actually set
    reg(smu(AmdXdnaSmuReg::Resp)) = cmd == smu_fail_cmd ? 0xFF : smu_result;
  }

  void psp_kick() {
    const AmdXdnaRegister cmdr = psp(AmdXdnaPspReg::Cmd), arg2r = psp(AmdXdnaPspReg::Arg2);
    const uint32_t c = reg(cmdr);
    PspCall call{};
    if (cmdr.bar == arg2r.bar && cmdr.offset == arg2r.offset) {  // AIE4: ARG2 replaced the command register: command in the top byte
      call.cmd = c >> 24;
      call.size = c & 0xFFFFFF;
    } else {
      call.cmd = c;
      call.size = reg(arg2r);
    }
    call.arg0 = reg(psp(AmdXdnaPspReg::Arg0));
    call.arg1 = reg(psp(AmdXdnaPspReg::Arg1));
    psp_log.push_back(call);
    if (psp_hang) return;
    uint32_t result = (call.cmd == psp_fail_cmd) ? psp_error : 0;
    if (call.cmd == 1 || call.cmd == 4) {  // validate: look at the buffer
      const uint64_t addr = (uint64_t{call.arg1} << 32) | call.arg0;
      const uint32_t align = call.cmd == 1 ? 0x10000 : 0x8000;
      if (addr % align != 0 || call.size % align != 0 || call.size == 0) firmware_aligned = false;
      const uint8_t* p = reinterpret_cast<const uint8_t*>(addr);
      (call.cmd == 1 ? firmware_seen : cert_seen).assign(p, p + call.size);
    }
    if (call.cmd == 2 && result == 0 && !fw_never_alive) publish_channel();
    if (call.cmd == 3) fw_running = false;
    reg(psp(AmdXdnaPspReg::Resp)) = result;
    reg(psp(AmdXdnaPspReg::Status)) |= AmdXdnaHw::kPspStatusReady;
  }

  void sram(uint32_t off, uint32_t v) { bar[ring_bar()].regs[off] = v; }

  void publish_channel() {
    fw_running = true;
    dev_x2i_head = dev_i2x_tail = 0;
    bar[reg_bar()].regs[x2i_head_reg()] = 0;
    bar[reg_bar()].regs[x2i_tail_reg()] = 0;
    bar[reg_bar()].regs[i2x_head_reg()] = 0;
    bar[reg_bar()].regs[i2x_tail_reg()] = 0;
    const uint32_t i2x_published = static_cast<uint32_t>(static_cast<int64_t>(i2x_off) + ring_shift);
    if (aie4()) {
      const uint32_t words[12] = {1, prot_major, prot_minor, x2i_tail_reg(), x2i_head_reg(), x2i_off, x2i_size, i2x_tail_reg(), i2x_head_reg(), i2x_published, i2x_size, 3};
      for (uint32_t i = 0; i < 12; ++i) sram(info_off + i * 4, words[i]);
      return;
    }
    const uint32_t m = layout.mbox_dev_addr, s = layout.sram_dev_addr;
    const uint32_t words[12] = {m + x2i_tail_reg(), m + x2i_head_reg(), s + x2i_off, x2i_size, m + i2x_tail_reg(), m + i2x_head_reg(), s + i2x_published,
                                i2x_size, magic, 2, prot_major, prot_minor};
    for (uint32_t i = 0; i < 12; ++i) sram(info_off + i * 4, words[i]);
    sram(layout.fw_alive_offset, s + info_off);
  }

  uint32_t ring(uint32_t start, uint32_t off) { return bar[ring_bar()].regs[start + off]; }
  void ring_put(uint32_t start, uint32_t off, uint32_t v) { bar[ring_bar()].regs[start + off] = v; }

  void firmware_consume() {
    const uint32_t tail = bar[reg_bar()].regs[x2i_tail_reg()];
    for (int guard = 0; dev_x2i_head != tail && guard < 1000; ++guard) {
      uint32_t total = ring(x2i_off, dev_x2i_head);
      if (total == kTomb) { dev_x2i_head = 0; ++x2i_tombstones; continue; }
      const uint32_t id = ring(x2i_off, dev_x2i_head + 8), opcode = ring(x2i_off, dev_x2i_head + 12);
      std::vector<uint32_t> req;
      for (uint32_t i = 0; i < total / 4; ++i) req.push_back(ring(x2i_off, dev_x2i_head + 16 + i * 4));
      dev_x2i_head += 16 + total;
      received.push_back({opcode, req});
      std::vector<uint32_t> resp;
      if (!responder(opcode, req, resp)) continue;
      if (opcode == status_for && !resp.empty()) resp[0] = status_value;
      std::vector<uint32_t> message = {static_cast<uint32_t>(resp.size() * 4), static_cast<uint32_t>(resp.size() * 4) | (1u << 16), id, opcode};
      message.insert(message.end(), resp.begin(), resp.end());
      if (corrupt) corrupt(message);
      held.push_back(message);
    }
    bar[reg_bar()].regs[x2i_head_reg()] = dev_x2i_head;
    if (respond) deliver();
  }

  // The firmware writes held responses into the i2x ring (wrapping with a tombstone like the driver's writer).
  void deliver() {
    while (!held.empty()) {
      std::vector<uint32_t> message = held.front();
      held.pop_front();
      const uint32_t length = static_cast<uint32_t>(message.size() * 4);
      const uint32_t limit = i2x_fill_to_end ? i2x_size : i2x_size - 4;
      if (dev_i2x_tail + length > limit) {
        ring_put(i2x_off, dev_i2x_tail, kTomb);
        dev_i2x_tail = 0;
        ++i2x_tombstones;
      }
      for (uint32_t i = 0; i < message.size(); ++i) ring_put(i2x_off, dev_i2x_tail + i * 4, message[i]);
      dev_i2x_tail += length;
      if (dev_i2x_tail == i2x_size) {
        ++i2x_exact_end;
        bar[reg_bar()].regs[i2x_tail_reg()] = dev_i2x_tail;
        dev_i2x_tail = 0;  // the next write starts at 0; the host sees the head reach the end first
        continue;
      }
      bar[reg_bar()].regs[i2x_tail_reg()] = dev_i2x_tail;
    }
  }

  // The firmware's answers to the management messages (status first).
  bool default_answer(uint32_t opcode, const std::vector<uint32_t>& req, std::vector<uint32_t>& resp) {
    switch (opcode) {
      case 0x101:  // suspend: the firmware enters its wait mode
        if (psp(AmdXdnaPspReg::WaitMode).present()) reg(psp(AmdXdnaPspReg::WaitMode)) = wait_mode_stuck ? 0 : 1;
        resp = {0};
        return true;
      case 0x102: case 0x103: case 0x10A: case 0x113: case 0x3: case 0x106: case 0x115: resp = {0}; return true;
      case 0x10B: resp = {0, req.empty() ? 0u : req[0] * 10, 0}; return true;
      case 0x108: resp = {0, 1, 2, 3, 4}; return true;
      case 0xF: resp = {0, (2u << 16) | 1u}; return true;  // AIE version major 1? little-endian u16 pair: major = low half
      case 0xE: {
        // size 0x2000, version 2.0, 8 columns x 6 rows: 4 core rows from 2, 1 mem row at 1, 1 shim row at 0
        const uint16_t h[20] = {2, 0, 8, 6, 4, 1, 1, 2, 1, 0, 2, 6, 6, 16, 64, 16, 128, 128, 128, 0};
        resp = {0, 0x2000};
        for (uint32_t i = 0; i < 20; i += 2) resp.push_back(h[i] | (uint32_t{h[i + 1]} << 16));
        return true;
      }
      case 0x2: {
        resp = {0, 7, 5u | (1u << 16)};  // context 7, msix 5, one queue pair
        for (uint32_t q = 0; q < 16; ++q) resp.push_back(0x3000000 + q * 4);
        return true;
      }
      case 0x117: resp = {0, 3, 0xABCD}; return true;
      case 0x301: resp = {0, prot_major, prot_minor}; return true;
      default: resp = {0}; return true;
    }
  }

  std::vector<uint32_t> opcodes() const {
    std::vector<uint32_t> out;
    for (const auto& r : received) out.push_back(r.first);
    return out;
  }
};
