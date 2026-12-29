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

// A model of the Gen3 render engine executing batch buffers, written from docs/Hardware/Intel/Gen3.md 10.3, 10.4 and 11.1 to 11.12 (it
// includes nothing of the unit but the MI constants): FakeIntelGen3Ring hands it the GGTT address of each MI_BATCH_BUFFER_START, and it
// walks the batch through the GTT, keeping the state the packets load and drawing into the buffers the state names.
//
// What it executes: MI_NOOP, MI_FLUSH, MI_BATCH_BUFFER_END; every single-dword 3D packet of 11.1 (anti-aliasing widths, raster rules, the
// back-face stencil packets, independent alpha, modes 4 and 5, fog colour, coordinate set bindings, scissor enable, depth sub-rectangle);
// the multi-dword packets map state, sampler state, load state immediate 1, program, constants, load indirect (with no blocks), drawing
// rectangle, scissor rectangle, stipple, destination variables, constant blend colour, fog mode, buffer info, depth offset scale, default
// Z, diffuse and specular, clear parameters; inline triangle lists, line lists, point lists and clear rectangles (11.11, 11.12); and
// XY_SRC_COPY_BLT (10.4). Pixels are shaded by FakeIntelGen3Fragment (the program of 11.10), tested against the scissor, the drawing
// rectangle's clip, the stencil (S5, modes 4, the back-face packets) and the 24-bit fixed depth (S6, format 2 of 11.4), blended (S6, the
// independent alpha packet, the constant colour) and written into an ARGB8888 colour buffer with the S5 write disables.
//
// It reports, in violations(), every word it does not take: a packet it does not know, a header length that does not match the packet's
// size, a vertex size in S1 that does not match S2 and S4, an inline primitive that is not a whole number of vertices or primitives,
// window coordinates outside 0 to 2047 (11.7), a draw without a program or colour or depth buffer, a texture read from a map that is not
// loaded, an address the GTT does not map, a batch that runs past its end without MI_BATCH_BUFFER_END.
//
// Assumptions where the document is open, or kept simple: pixel centres are at (x + 0.5, y + 0.5) of the window coordinates; triangles
// take a pixel whose centre is inside, edges by the top-left rule; lines step along their major axis, one pixel per column or row, without
// the last pixel unless S5 bit 26 asks for it; points cover the square of the S4 point width around the position; depth is interpolated
// linearly in screen space and the T sets with 1/w (W of the XYZW position), or linearly when S3 says so; texture reads take level 0 of
// a 2D ARGB8888 or ABGR8888 map with the nearest or bilinear filter and the address modes of 11.9 (no mip selection: the model has no
// derivatives); the alpha test, logic ops, fog, stipple and dithering are taken as state but not applied (the device under test does not
// use them), and the model refuses a draw that enables them.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeIntelGen3Fragment.hpp"
#include "FakeIntelGen3Ring.hpp"

namespace drivertest {

class FakeIntelGen3Render {
 public:
  explicit FakeIntelGen3Render(FakeIntelGen3Ring& ring) : ring_(ring) {
    ring_.on_batch = [this](uint64_t address) { run(address); };
  }
  ~FakeIntelGen3Render() { ring_.on_batch = nullptr; }
  FakeIntelGen3Render(const FakeIntelGen3Render&) = delete;
  FakeIntelGen3Render& operator=(const FakeIntelGen3Render&) = delete;

  const std::vector<std::string>& violations() const { return violations_; }
  void clear_violations() { violations_.clear(); }
  // Counters for the tests.
  uint32_t batches = 0, flushes = 0, triangles = 0, lines = 0, points = 0, clears = 0, blits = 0, pixels_written = 0, programs_loaded = 0;
  uint32_t culled = 0;
  uint32_t max_batch_dwords = 0;   // the longest batch seen (to MI_BATCH_BUFFER_END included)

 private:
  struct Stencil {
    uint32_t func = 0, fail = 0, zfail = 0, pass = 0, ref = 0, test_mask = 0xFF, write_mask = 0xFF;
  };
  struct Map {
    bool loaded = false;
    uint32_t ms2 = 0, ms3 = 0, ms4 = 0;
  };
  struct Sampler {
    bool loaded = false;
    uint32_t ss2 = 0, ss3 = 0, ss4 = 0;
  };
  struct Vertex {
    float x = 0, y = 0, z = 0, w = 1;   // window coordinates, w is 1/w
    float t[8][4] = {};
  };

  void violation(const std::string& what) {
    if (violations_.size() < 64) violations_.push_back(what);
  }

  // --- Memory through the GTT.
  bool read32(uint64_t ggtt, uint32_t* value) {
    uint8_t* p = ring_.translate(ggtt);
    if (!p || (ggtt & 3)) return false;
    memcpy(value, p, 4);
    return true;
  }
  bool write32(uint64_t ggtt, uint32_t value) {
    uint8_t* p = ring_.translate(ggtt);
    if (!p || (ggtt & 3)) return false;
    memcpy(p, &value, 4);
    return true;
  }

  // --- The batch.
  void run(uint64_t address) {
    ++batches;
    pc_ = address;
    start_ = address;
    ended_ = false;
    failed_ = false;
    // A batch longer than 64 KiB is taken as running away (the device's batches are at most 64 KiB).
    while (!ended_ && !failed_) {
      if (pc_ - start_ >= 65536) {
        violation("the batch runs past 64 KiB without MI_BATCH_BUFFER_END");
        break;
      }
      uint32_t h = 0;
      if (!fetch(&h)) break;
      execute(h);
    }
    const uint32_t dwords = static_cast<uint32_t>((pc_ - start_) / 4);
    if (dwords > max_batch_dwords) max_batch_dwords = dwords;
  }
  bool fetch(uint32_t* value) {
    if (!read32(pc_, value)) {
      violation("the batch reads an address the GTT does not map");
      failed_ = true;
      return false;
    }
    pc_ += 4;
    return true;
  }
  // The rest of a packet whose header says `total` dwords.
  bool body(uint32_t total, uint32_t* words) {
    for (uint32_t i = 1; i < total; ++i)
      if (!fetch(&words[i])) return false;
    return true;
  }

  void execute(uint32_t h) {
    namespace mi = hardware::intel_gen3::mi;
    if (h == mi::kMiNoop) return;
    if (h == mi::kMiBatchBufferEnd) {
      ended_ = true;
      return;
    }
    if ((h & 0xFF800000u) == mi::kMiFlush) {
      ++flushes;
      return;
    }
    const uint32_t client = h >> 29;
    if (client == 2) return blit(h);
    if (client != 3) {
      violation("an MI command the render model does not take: " + hex(h));
      failed_ = true;
      return;
    }
    const uint32_t opcode = (h >> 24) & 0x1F;
    switch (opcode) {
      case 0x06: case 0x07: case 0x0c: case 0x15: case 0x16: return;   // invariant and cache packets (11.3, 11.6)
      case 0x08:   // back-face stencil operations
        if (h & (1u << 23)) back_.ref = (h >> 15) & 0xFF;
        if (h & (1u << 14)) {
          back_.func = (h >> 11) & 7;
          back_.fail = (h >> 8) & 7;
          back_.zfail = (h >> 5) & 7;
          back_.pass = (h >> 2) & 7;
        }
        if (h & 2u) two_sided_ = (h & 1u) != 0;
        return;
      case 0x09:
        if (h & (1u << 17)) back_.test_mask = (h >> 8) & 0xFF;
        if (h & (1u << 16)) back_.write_mask = h & 0xFF;
        return;
      case 0x0b:   // independent alpha blend
        if (h & (1u << 23)) alpha_enable_ = (h & (1u << 22)) != 0;
        if (h & (1u << 21)) alpha_func_ = (h >> 16) & 7;
        if (h & (1u << 11)) alpha_src_ = (h >> 6) & 15;
        if (h & (1u << 5)) alpha_dst_ = h & 15;
        return;
      case 0x0d:   // modes 4
        if (h & (1u << 23)) logic_op_ = (h >> 18) & 15;
        if (h & (1u << 17)) front_.test_mask = (h >> 8) & 0xFF;
        if (h & (1u << 16)) front_.write_mask = h & 0xFF;
        return;
      case 0x1c:
        if ((h & 0x00FF0000u) == 0x00800000u) {   // scissor enable
          if (h & 2u) scissor_enable_ = (h & 1u) != 0;
          return;
        }
        if ((h & 0x00FF0000u) == 0x00880000u) return;   // depth sub-rectangle disable
        break;
      case 0x1d: return multi(h);
      case 0x1f: return primitive(h);
      default: break;
    }
    violation("a 3D packet the model does not know: " + hex(h));
    failed_ = true;
  }

  void multi(uint32_t h) {
    const uint32_t sub = (h >> 16) & 0xFF, length = h & 0xFFFF, total = length + 2;
    if (sub == 0x04) return load_state(h);
    // Fixed sizes from the table of 11.1.
    uint32_t want = 0;
    switch (sub) {
      case 0x80: want = 5; break;
      case 0x81: want = 3; break;
      case 0x83: case 0x85: case 0x88: case 0x97: case 0x98: case 0x99: case 0x9a: want = 2; break;
      case 0x89: want = 4; break;
      case 0x8e: want = 3; break;
      case 0x9c: want = 7; break;
      case 0x00: case 0x01: case 0x05: case 0x06: case 0x07: want = total; break;
      default:
        violation("a 0x1d packet the model does not know: " + hex(h));
        failed_ = true;
        return;
    }
    if (total != want || total > 2 + 4 * 32) {
      violation("a 0x1d packet with the wrong length: " + hex(h));
      failed_ = true;
      return;
    }
    uint32_t w[2 + 4 * 32] = {};
    w[0] = h;
    if (!body(total, w)) return;
    switch (sub) {
      case 0x00: return maps(w, total);
      case 0x01: return samplers(w, total);
      case 0x05: return program(w, total);
      case 0x06: return constants(w, total);
      case 0x07:
        if (total != 2 || w[1] != 0) violation("load indirect with blocks (the model takes the empty one of 11.3)");
        return;
      case 0x80:
        clip_min_x_ = w[2] & 0xFFFF;
        clip_min_y_ = w[2] >> 16;
        clip_max_x_ = w[3] & 0xFFFF;
        clip_max_y_ = w[3] >> 16;
        origin_x_ = w[4] & 0xFFFF;
        origin_y_ = w[4] >> 16;
        rect_valid_ = true;
        return;
      case 0x81:
        scissor_[0] = w[1] & 0xFFFF;
        scissor_[1] = w[1] >> 16;
        scissor_[2] = w[2] & 0xFFFF;
        scissor_[3] = w[2] >> 16;
        return;
      case 0x83: stipple_ = (w[1] & (1u << 16)) != 0; return;
      case 0x85:
        color_format_ = (w[1] >> 8) & 15;
        depth_format_ = (w[1] >> 2) & 3;
        dest_vars_valid_ = true;
        return;
      case 0x88: blend_color_ = w[1]; return;
      case 0x89: case 0x97: case 0x98: case 0x99: case 0x9a: return;
      case 0x8e: {
        const uint32_t id = (w[1] >> 24) & 15;
        Buffer b;
        b.valid = true;
        b.pitch = w[1] & 0x3FFC;
        b.tiled = (w[1] & (1u << 22)) != 0;
        b.address = w[2] & ~3u;
        if (b.tiled) violation("a tiled buffer (the model draws linear buffers only)");
        if (id == 3) color_ = b;
        else if (id == 7) depth_ = b;
        else violation("buffer info for a buffer id other than 3 or 7");
        return;
      }
      case 0x9c:
        for (uint32_t i = 0; i < 6; ++i) clear_params_[i] = w[1 + i];
        return;
      default: return;
    }
  }

  void load_state(uint32_t h) {
    const uint32_t mask = (h >> 4) & 0xFF, count = (h & 15) + 1;
    if (static_cast<uint32_t>(__builtin_popcount(mask)) != count || (h & 0xF000u)) {
      violation("load state immediate 1 whose count does not match its mask: " + hex(h));
      failed_ = true;
      return;
    }
    for (uint32_t n = 0; n < 8; ++n) {
      if (!(mask & (1u << n))) continue;
      uint32_t v = 0;
      if (!fetch(&v)) return;
      s_[n] = v;
      s_loaded_ |= 1u << n;
    }
  }

  void maps(const uint32_t* w, uint32_t total) {
    const uint32_t mask = w[1] & 0xFFFF;
    if (total != 2 + 3 * static_cast<uint32_t>(__builtin_popcount(mask)) || (w[1] >> 16)) {
      violation("map state whose mask does not match its length");
      return;
    }
    uint32_t at = 2;
    for (uint32_t i = 0; i < 16; ++i) {
      if (!(mask & (1u << i))) continue;
      maps_[i] = {true, w[at], w[at + 1], w[at + 2]};
      at += 3;
    }
  }
  void samplers(const uint32_t* w, uint32_t total) {
    const uint32_t mask = w[1] & 0xFFFF;
    if (total != 2 + 3 * static_cast<uint32_t>(__builtin_popcount(mask)) || (w[1] >> 16)) {
      violation("sampler state whose mask does not match its length");
      return;
    }
    uint32_t at = 2;
    for (uint32_t i = 0; i < 16; ++i) {
      if (!(mask & (1u << i))) continue;
      samplers_[i] = {true, w[at], w[at + 1], w[at + 2]};
      at += 3;
    }
  }
  void program(const uint32_t* w, uint32_t total) {
    // Header low bits 3k - 1: total = 3k + 1.
    if ((total - 1) % 3 != 0 || total < 4) {
      violation("a program that is not a whole number of instructions");
      program_valid_ = false;
      return;
    }
    program_words_.assign(w + 1, w + total);
    program_valid_ = fragment_.load(program_words_.data(), static_cast<uint32_t>(program_words_.size()));
    for (const std::string& v : fragment_.violations()) violation("program: " + v);
    ++programs_loaded;
  }
  void constants(const uint32_t* w, uint32_t total) {
    const uint32_t mask = w[1];
    if (total != 2 + 4 * static_cast<uint32_t>(__builtin_popcount(mask))) {
      violation("constants whose mask does not match their length");
      return;
    }
    uint32_t at = 2;
    for (uint32_t i = 0; i < 32; ++i) {
      if (!(mask & (1u << i))) continue;
      for (uint32_t c = 0; c < 4; ++c) memcpy(&constants_[i][c], &w[at + c], 4);
      at += 4;
    }
  }

  // --- The 2D client (10.4).
  void blit(uint32_t h) {
    const uint32_t total = (h & 0xFF) + 2;
    uint32_t w[16] = {};
    w[0] = h;
    if (total > 16) {
      violation("a 2D command longer than the model takes");
      failed_ = true;
      return;
    }
    if (!body(total, w)) return;
    if ((h & ~0x00300000u) != 0x54c00006u) {
      violation("a 2D command the model does not execute: " + hex(h));
      return;
    }
    const uint32_t br13 = w[1];
    if (((br13 >> 24) & 3) != 3 || ((br13 >> 16) & 0xFF) != 0xCC || (h & 0x00300000u) != 0x00300000u) {
      violation("XY_SRC_COPY_BLT that is not a 32 bpp source copy writing all channels");
      return;
    }
    const uint32_t dpitch = br13 & 0xFFFF, x1 = w[2] & 0xFFFF, y1 = w[2] >> 16, x2 = w[3] & 0xFFFF, y2 = w[3] >> 16;
    const uint32_t sx = w[5] & 0xFFFF, sy = w[5] >> 16, spitch = w[6] & 0xFFFF;
    const uint64_t dst = w[4], src = w[7];
    ++blits;
    for (uint32_t y = y1; y < y2; ++y)
      for (uint32_t x = x1; x < x2; ++x) {
        uint32_t v = 0;
        if (!read32(src + uint64_t{sy + (y - y1)} * spitch + uint64_t{sx + (x - x1)} * 4, &v) ||
            !write32(dst + uint64_t{y} * dpitch + uint64_t{x} * 4, v)) {
          violation("a blit touches an address the GTT does not map");
          return;
        }
      }
  }

  // --- Primitives (11.11).
  uint32_t vertex_dwords(std::string* why) const {
    const uint32_t s2 = s_[2], s4 = s_[4];
    uint32_t n = 0;
    switch ((s4 >> 6) & 7) {
      case 1: n = 3; break;
      case 2: n = 4; break;
      case 3: n = 2; break;
      case 4: n = 3; break;
      default: *why = "S4 position format"; return 0;
    }
    n += ((s4 >> 12) & 1) + ((s4 >> 10) & 1) + ((s4 >> 11) & 1) + ((s4 >> 2) & 1);
    for (uint32_t set = 0; set < 8; ++set) {
      switch ((s2 >> (4 * set)) & 15) {
        case 0: n += 2; break;
        case 1: n += 3; break;
        case 2: n += 4; break;
        case 3: n += 1; break;
        case 0xF: break;
        default: *why = "a half-float coordinate format"; return 0;
      }
    }
    return n;
  }

  void primitive(uint32_t h) {
    const uint32_t type = (h >> 18) & 0x1F;
    if (h & (1u << 23)) {
      violation("an indirect primitive (the model takes inline primitives)");
      failed_ = true;
      return;
    }
    const uint32_t total = (h & 0x3FFFF) + 2;
    std::vector<uint32_t> data(total - 1);
    for (uint32_t& d : data)
      if (!fetch(&d)) return;
    if (type == 0xA) return clear_rect(data);
    std::string why;
    const uint32_t width = vertex_dwords(&why);
    if (!why.empty()) {
      violation("a primitive the model cannot unpack: " + why);
      return;
    }
    const uint32_t s1_width = (s_[1] >> 24) & 0x3F, s1_pitch = (s_[1] >> 16) & 0x3F;
    if ((s_loaded_ & 0x7Eu) != 0x7Eu) violation("a primitive before S1 to S6 were loaded");
    if (s1_width != width || s1_pitch != width) {
      violation("S1 vertex width " + std::to_string(s1_width) + " does not match S2/S4 (" + std::to_string(width) + ")");
      return;
    }
    if (data.size() % width != 0) {
      violation("an inline primitive that is not a whole number of vertices");
      return;
    }
    const uint32_t count = static_cast<uint32_t>(data.size() / width);
    std::vector<Vertex> v(count);
    for (uint32_t i = 0; i < count; ++i) unpack(&data[uint64_t{i} * width], &v[i]);
    if (!draw_ready()) return;
    switch (type) {
      case 0:
        if (count % 3) return violation("a triangle list that is not a whole number of triangles");
        for (uint32_t i = 0; i < count; i += 3) triangle(v[i], v[i + 1], v[i + 2]);
        return;
      case 5:
        if (count % 2) return violation("a line list that is not a whole number of lines");
        for (uint32_t i = 0; i < count; i += 2) line(v[i], v[i + 1]);
        return;
      case 8:
        for (const Vertex& p : v) point(p);
        return;
      default: violation("a primitive type the model does not draw: " + std::to_string(type)); return;
    }
  }

  void unpack(const uint32_t* d, Vertex* out) {
    auto f = [](uint32_t w) {
      float v;
      memcpy(&v, &w, 4);
      return v;
    };
    const uint32_t s2 = s_[2], s4 = s_[4];
    uint32_t at = 0;
    const uint32_t format = (s4 >> 6) & 7;
    out->x = f(d[at++]);
    out->y = f(d[at++]);
    if (format == 1 || format == 2) out->z = f(d[at++]);
    if (format == 2 || format == 4) out->w = f(d[at++]);
    at += ((s4 >> 12) & 1) + ((s4 >> 10) & 1) + ((s4 >> 11) & 1) + ((s4 >> 2) & 1);
    for (uint32_t set = 0; set < 8; ++set) {
      float* t = out->t[set];
      t[0] = t[1] = t[2] = 0;
      t[3] = 1;
      uint32_t n = 0;
      switch ((s2 >> (4 * set)) & 15) {
        case 0: n = 2; break;
        case 1: n = 3; break;
        case 2: n = 4; break;
        case 3: n = 1; break;
        default: n = 0; break;
      }
      for (uint32_t c = 0; c < n; ++c) t[c] = f(d[at++]);
    }
    if (!(out->x >= 0 && out->x <= 2048 && out->y >= 0 && out->y <= 2048)) violation("a vertex outside the window range 0 to 2047 (11.7)");
  }

  bool draw_ready() {
    if (!rect_valid_ || !dest_vars_valid_) return violation("a draw before the drawing rectangle and destination variables"), false;
    if (!program_valid_) return violation("a draw without a valid program"), false;
    const uint32_t s5 = s_[5], s6 = s_[6];
    if ((s6 & 4u) && (!color_.valid || color_format_ != 3)) return violation("colour writes without an ARGB8888 colour buffer"), false;
    if (((s6 & (1u << 19)) || (s5 & (1u << 2))) && (!depth_.valid || depth_format_ != 2))
      return violation("a depth or stencil test without a 24/8 depth buffer"), false;
    if ((s6 & (1u << 31)) || (s5 & 1u) || (s5 & (1u << 24)) || stipple_ || (s5 & 2u))
      return violation("alpha test, logic op, fog, stipple or dither (the model does not apply them)"), false;
    return true;
  }

  // --- Pixels.
  bool inside_clip(int32_t bx, int32_t by) const {
    if (bx < static_cast<int32_t>(clip_min_x_) || by < static_cast<int32_t>(clip_min_y_) || bx > static_cast<int32_t>(clip_max_x_) ||
        by > static_cast<int32_t>(clip_max_y_))
      return false;
    if (scissor_enable_) {
      const int32_t wx = bx - static_cast<int32_t>(origin_x_), wy = by - static_cast<int32_t>(origin_y_);
      if (wx < static_cast<int32_t>(scissor_[0]) || wy < static_cast<int32_t>(scissor_[1]) || wx > static_cast<int32_t>(scissor_[2]) ||
          wy > static_cast<int32_t>(scissor_[3]))
        return false;
    }
    return true;
  }

  static bool compare(uint32_t func, uint32_t a, uint32_t b) {
    switch (func) {
      case 0: return true;
      case 1: return false;
      case 2: return a < b;
      case 3: return a == b;
      case 4: return a <= b;
      case 5: return a > b;
      case 6: return a != b;
      default: return a >= b;
    }
  }
  static uint32_t stencil_op(uint32_t op, uint32_t value, uint32_t ref) {
    switch (op) {
      case 0: return value;
      case 1: return 0;
      case 2: return ref;
      case 3: return value < 255 ? value + 1 : 255;
      case 4: return value > 0 ? value - 1 : 0;
      case 5: return (value + 1) & 0xFF;
      case 6: return (value - 1) & 0xFF;
      default: return ~value & 0xFF;
    }
  }
  static float unorm(uint32_t v, uint32_t shift) { return static_cast<float>((v >> shift) & 0xFF) / 255.0f; }
  static uint32_t to_unorm(float v) {
    v = v != v ? 0.0f : v < 0 ? 0.0f : v > 1 ? 1.0f : v;
    return static_cast<uint32_t>(lrintf(v * 255.0f));
  }
  // An ARGB8888 word as RGBA floats.
  static void argb_to_rgba(uint32_t argb, float* out) {
    out[0] = unorm(argb, 16);
    out[1] = unorm(argb, 8);
    out[2] = unorm(argb, 0);
    out[3] = unorm(argb, 24);
  }
  void factor(uint32_t f, const float* src, const float* dst, float* out) const {
    float c[4];
    argb_to_rgba(blend_color_, c);
    for (uint32_t i = 0; i < 4; ++i) {
      float v = 0;
      switch (f) {
        case 1: v = 0; break;
        case 2: v = 1; break;
        case 3: v = src[i]; break;
        case 4: v = 1 - src[i]; break;
        case 5: v = src[3]; break;
        case 6: v = 1 - src[3]; break;
        case 7: v = dst[3]; break;
        case 8: v = 1 - dst[3]; break;
        case 9: v = dst[i]; break;
        case 10: v = 1 - dst[i]; break;
        case 11: v = i == 3 ? 1.0f : fminf(src[3], 1 - dst[3]); break;
        case 12: v = c[i]; break;
        case 13: v = 1 - c[i]; break;
        case 14: v = c[3]; break;
        case 15: v = 1 - c[3]; break;
        default: v = NAN; break;
      }
      out[i] = v;
    }
  }
  static float combine(uint32_t func, float s, float d, float sf, float df) {
    switch (func) {
      case 0: return s * sf + d * df;
      case 1: return s * sf - d * df;
      case 2: return d * df - s * sf;
      case 3: return fminf(s, d);
      default: return fmaxf(s, d);
    }
  }

  // Shades and writes the pixel (bx, by) of the buffers; `t` are the interpolated sets, `z` the window depth.
  void shade(int32_t bx, int32_t by, float z, const float (*t)[4], bool back_facing) {
    if (!inside_clip(bx, by)) return;
    const uint32_t s5 = s_[5], s6 = s_[6];
    FakeIntelGen3Fragment::Pixel px;
    for (uint32_t set = 0; set < 8; ++set)
      for (uint32_t c = 0; c < 4; ++c) px.t[set][c] = t[set][c];
    memcpy(px.constants, constants_, sizeof constants_);
    px.sample = [this](uint32_t sampler, uint32_t, const float* coord, float* result) { sample(sampler, coord, result); };
    FakeIntelGen3Fragment::Result r;
    fragment_.run(px, &r);
    if (r.killed) return;
    // Depth and stencil (24-bit fixed with the stencil in the top byte, format 2).
    const bool depth_test = (s6 & (1u << 19)) != 0, stencil_test = (s5 & (1u << 2)) != 0;
    uint64_t depth_address = 0;
    uint32_t dword = 0;
    if (depth_test || stencil_test || (s6 & 8u)) {
      if (!depth_.valid) return;
      depth_address = depth_.address + uint64_t(by) * depth_.pitch + uint64_t(bx) * 4;
      if (!read32(depth_address, &dword)) return violation("the depth buffer is not mapped");
    }
    const float zc = z != z ? 0.0f : z < 0 ? 0.0f : z > 1 ? 1.0f : z;
    const uint32_t z24 = static_cast<uint32_t>(lrint(static_cast<double>(zc) * 16777215.0));
    uint32_t stencil = dword >> 24, depth = dword & 0xFFFFFFu;
    bool keep = true;
    if (stencil_test) {
      Stencil st = front_;
      st.func = (s5 >> 13) & 7;
      st.fail = (s5 >> 10) & 7;
      st.zfail = (s5 >> 7) & 7;
      st.pass = (s5 >> 4) & 7;
      st.ref = (s5 >> 16) & 0xFF;
      if (two_sided_ && back_facing) st = back_;
      const bool write = (s5 & 8u) != 0;
      const bool spass = compare(st.func, st.ref & st.test_mask, stencil & st.test_mask);
      uint32_t op = st.fail;
      bool zpass = true;
      if (spass) {
        zpass = !depth_test || compare((s6 >> 16) & 7, z24, depth);
        op = zpass ? st.pass : st.zfail;
      }
      if (write) {
        const uint32_t next = stencil_op(op, stencil, st.ref);
        stencil = (stencil & ~st.write_mask) | (next & st.write_mask);
      }
      keep = spass && zpass;
    } else if (depth_test) {
      keep = compare((s6 >> 16) & 7, z24, depth);
    }
    if (keep && (s6 & 8u)) depth = z24;
    if (depth_address) {
      const uint32_t next = (stencil << 24) | depth;
      if (next != dword && !write32(depth_address, next)) return violation("the depth buffer is not mapped");
    }
    if (!keep || !(s6 & 4u)) return;
    // Blending and the colour write.
    const uint64_t at = color_.address + uint64_t(by) * color_.pitch + uint64_t(bx) * 4;
    uint32_t old = 0;
    if (!read32(at, &old)) return violation("the colour buffer is not mapped");
    float src[4], dst[4], out[4];
    for (uint32_t c = 0; c < 4; ++c) src[c] = r.oc[c] != r.oc[c] ? 0.0f : r.oc[c] < 0 ? 0.0f : r.oc[c] > 1 ? 1.0f : r.oc[c];
    argb_to_rgba(old, dst);
    if (s6 & (1u << 15)) {
      const uint32_t func = (s6 >> 12) & 7, sf = (s6 >> 8) & 15, df = (s6 >> 4) & 15;
      float fs[4], fd[4], as[4], ad[4];
      factor(sf, src, dst, fs);
      factor(df, src, dst, fd);
      factor(alpha_enable_ ? alpha_src_ : sf, src, dst, as);
      factor(alpha_enable_ ? alpha_dst_ : df, src, dst, ad);
      for (uint32_t c = 0; c < 3; ++c) out[c] = combine(func, src[c], dst[c], fs[c], fd[c]);
      out[3] = combine(alpha_enable_ ? alpha_func_ : func, src[3], dst[3], as[3], ad[3]);
    } else {
      for (uint32_t c = 0; c < 4; ++c) out[c] = src[c];
    }
    uint32_t value = (to_unorm(out[3]) << 24) | (to_unorm(out[0]) << 16) | (to_unorm(out[1]) << 8) | to_unorm(out[2]);
    uint32_t keep_mask = 0;
    if (s5 & (1u << 31)) keep_mask |= 0xFF000000u;
    if (s5 & (1u << 30)) keep_mask |= 0x00FF0000u;
    if (s5 & (1u << 29)) keep_mask |= 0x0000FF00u;
    if (s5 & (1u << 28)) keep_mask |= 0x000000FFu;
    value = (value & ~keep_mask) | (old & keep_mask);
    if (!write32(at, value)) return violation("the colour buffer is not mapped");
    ++pixels_written;
  }

  // --- Texture reads (11.8, 11.9): level 0 of a 2D 32-bit map.
  static int32_t address(uint32_t mode, int32_t i, int32_t size, bool* border) {
    switch (mode) {
      case 0: return ((i % size) + size) % size;
      case 1: {   // mirror
        const int32_t period = 2 * size;
        int32_t m = ((i % period) + period) % period;
        return m < size ? m : period - 1 - m;
      }
      case 4:   // clamp to border
        if (i < 0 || i >= size) *border = true;
        return i < 0 ? 0 : i >= size ? size - 1 : i;
      case 5: {   // mirror once
        int32_t m = i < 0 ? -1 - i : i;
        return m >= size ? size - 1 : m;
      }
      default: return i < 0 ? 0 : i >= size ? size - 1 : i;   // clamp to edge
    }
  }
  void texel(const Map& m, uint32_t uw, uint32_t vw, int32_t x, int32_t y, uint32_t border_argb, float* out) {
    const int32_t w = static_cast<int32_t>(((m.ms3 >> 10) & 0x7FF) + 1), h = static_cast<int32_t>((m.ms3 >> 21) + 1);
    bool border = false;
    x = address(uw, x, w, &border);
    y = address(vw, y, h, &border);
    uint32_t v = border_argb;
    if (!border) {
      const uint64_t pitch = uint64_t{(m.ms4 >> 21) + 1} * 4;
      if (!read32((m.ms2 & 0x1FFFFFFCu) + uint64_t(y) * pitch + uint64_t(x) * 4, &v)) {
        violation("a texture read from an unmapped address");
        v = 0;
      }
      if (((m.ms3 >> 3) & 15) == 1) v = (v & 0xFF00FF00u) | ((v >> 16) & 0xFFu) | ((v & 0xFFu) << 16);   // ABGR8888: bytes R, G, B, A
    }
    argb_to_rgba(v, out);
  }
  void sample(uint32_t unit, const float* coord, float* result) {
    const Sampler& s = samplers_[unit & 15];
    const uint32_t map = (s.ss3 >> 1) & 15;
    const Map& m = maps_[map];
    for (uint32_t c = 0; c < 4; ++c) result[c] = 0;
    if (!s.loaded || !m.loaded) return violation("a texture read through a sampler or map that is not loaded");
    if (((m.ms3 >> 7) & 7) != 3 || ((m.ms3 >> 3) & 15) > 1 || (m.ms3 & 7)) return violation("a map that is not a linear ARGB8888 or ABGR8888 image");
    if (!(s.ss3 & (1u << 5))) return violation("a sampler with texel coordinates");
    const int32_t w = static_cast<int32_t>(((m.ms3 >> 10) & 0x7FF) + 1), h = static_cast<int32_t>((m.ms3 >> 21) + 1);
    const uint32_t mag = (s.ss2 >> 17) & 7, min = (s.ss2 >> 14) & 7;
    if (mag > 1 || min > 1) return violation("a filter the model does not take");
    const uint32_t uw = (s.ss3 >> 12) & 7, vw = (s.ss3 >> 9) & 7;
    const float u = coord[0] * static_cast<float>(w) - 0.5f, v = coord[1] * static_cast<float>(h) - 0.5f;
    // (no derivatives: the magnification filter decides)
    if (mag == 0) {
      texel(m, uw, vw, static_cast<int32_t>(floorf(u + 0.5f)), static_cast<int32_t>(floorf(v + 0.5f)), s.ss4, result);
      return;
    }
    const float fu = floorf(u), fv = floorf(v), au = u - fu, av = v - fv;
    const int32_t x0 = static_cast<int32_t>(fu), y0 = static_cast<int32_t>(fv);
    float t00[4], t10[4], t01[4], t11[4];
    texel(m, uw, vw, x0, y0, s.ss4, t00);
    texel(m, uw, vw, x0 + 1, y0, s.ss4, t10);
    texel(m, uw, vw, x0, y0 + 1, s.ss4, t01);
    texel(m, uw, vw, x0 + 1, y0 + 1, s.ss4, t11);
    for (uint32_t c = 0; c < 4; ++c)
      result[c] = (t00[c] * (1 - au) + t10[c] * au) * (1 - av) + (t01[c] * (1 - au) + t11[c] * au) * av;
  }

  // --- Rasterisation.
  void interpolate(const Vertex& a, const Vertex& b, const Vertex& c, float l0, float l1, float l2, float (*t)[4], float* z) const {
    *z = l0 * a.z + l1 * b.z + l2 * c.z;
    const uint32_t s3 = s_[3];
    const float q = l0 * a.w + l1 * b.w + l2 * c.w;
    for (uint32_t set = 0; set < 8; ++set) {
      const bool linear = (s3 >> (4 * set)) & 1u;
      for (uint32_t k = 0; k < 4; ++k) {
        if (linear || q == 0) t[set][k] = l0 * a.t[set][k] + l1 * b.t[set][k] + l2 * c.t[set][k];
        else t[set][k] = (l0 * a.t[set][k] * a.w + l1 * b.t[set][k] * b.w + l2 * c.t[set][k] * c.w) / q;
      }
    }
  }

  void triangle(const Vertex& a, const Vertex& b, const Vertex& c) {
    ++triangles;
    const double area = (double(b.x) - a.x) * (double(c.y) - a.y) - (double(c.x) - a.x) * (double(b.y) - a.y);
    if (area == 0) return;
    // y down: a positive area winds clockwise on the screen.
    const bool clockwise = area > 0;
    const uint32_t cull = (s_[4] >> 13) & 3;
    if (cull == 0 || (cull == 2 && clockwise) || (cull == 3 && !clockwise)) {
      ++culled;
      return;
    }
    const float ox = static_cast<float>(origin_x_), oy = static_cast<float>(origin_y_);
    const float min_x = fminf(a.x, fminf(b.x, c.x)), max_x = fmaxf(a.x, fmaxf(b.x, c.x));
    const float min_y = fminf(a.y, fminf(b.y, c.y)), max_y = fmaxf(a.y, fmaxf(b.y, c.y));
    const int32_t x0 = static_cast<int32_t>(floorf(min_x)), x1 = static_cast<int32_t>(ceilf(max_x));
    const int32_t y0 = static_cast<int32_t>(floorf(min_y)), y1 = static_cast<int32_t>(ceilf(max_y));
    const Vertex* v[3] = {&a, &b, &c};
    // Edge i runs from v[i] to v[(i + 1) % 3]; with a negative area the edges are walked the other way.
    const double sign = area > 0 ? 1.0 : -1.0;
    auto edge = [&](uint32_t i, double px, double py) {
      const Vertex& p = *v[i];
      const Vertex& q = *v[(i + 1) % 3];
      return sign * ((double(q.x) - p.x) * (py - p.y) - (double(q.y) - p.y) * (px - p.x));
    };
    // Top-left rule (y down, clockwise after the sign): a top edge is horizontal going right, a left edge goes up.
    auto top_left = [&](uint32_t i) {
      const Vertex& p = *v[i];
      const Vertex& q = *v[(i + 1) % 3];
      const double dx = sign * (double(q.x) - p.x), dy = sign * (double(q.y) - p.y);
      return (dy == 0 && dx > 0) || dy < 0;
    };
    float t[8][4];
    float z = 0;
    for (int32_t y = y0; y <= y1; ++y)
      for (int32_t x = x0; x <= x1; ++x) {
        const double px = x + 0.5, py = y + 0.5;
        double e[3];
        bool in = true;
        for (uint32_t i = 0; i < 3; ++i) {
          e[i] = edge(i, px, py);
          in = in && (e[i] > 0 || (e[i] == 0 && top_left(i)));
        }
        if (!in) continue;
        // Barycentric weights: the edge opposite each vertex.
        const double total = e[0] + e[1] + e[2];
        const float l0 = static_cast<float>(e[1] / total), l1 = static_cast<float>(e[2] / total), l2 = static_cast<float>(e[0] / total);
        interpolate(a, b, c, l0, l1, l2, t, &z);
        shade(x + static_cast<int32_t>(ox), y + static_cast<int32_t>(oy), z, t, clockwise ? false : true);
      }
  }

  void line(const Vertex& a, const Vertex& b) {
    ++lines;
    const float dx = b.x - a.x, dy = b.y - a.y;
    const bool x_major = fabsf(dx) >= fabsf(dy);
    const float length = x_major ? fabsf(dx) : fabsf(dy);
    if (length == 0) return;
    const int32_t steps = static_cast<int32_t>(lrintf(length)) + ((s_[5] & (1u << 26)) ? 1 : 0);
    float t[8][4];
    float z = 0;
    for (int32_t i = 0; i < steps; ++i) {
      const float f = (static_cast<float>(i) + 0.5f) / length;
      const float px = a.x + dx * f, py = a.y + dy * f;
      const float l1 = f > 1 ? 1.0f : f;
      interpolate(a, b, b, 1 - l1, l1, 0, t, &z);
      shade(static_cast<int32_t>(floorf(px)) + static_cast<int32_t>(origin_x_), static_cast<int32_t>(floorf(py)) + static_cast<int32_t>(origin_y_), z, t,
            false);
    }
  }

  void point(const Vertex& p) {
    ++points;
    const uint32_t width = (s_[4] >> 23) & 0x1FF;
    const float half = static_cast<float>(width ? width : 1) * 0.5f;
    float t[8][4];
    float z = 0;
    interpolate(p, p, p, 1, 0, 0, t, &z);
    for (int32_t y = static_cast<int32_t>(floorf(p.y - half)); y <= static_cast<int32_t>(ceilf(p.y + half)); ++y)
      for (int32_t x = static_cast<int32_t>(floorf(p.x - half)); x <= static_cast<int32_t>(ceilf(p.x + half)); ++x) {
        const float cx = x + 0.5f, cy = y + 0.5f;
        if (cx < p.x - half || cx >= p.x + half || cy < p.y - half || cy >= p.y + half) continue;
        shade(x + static_cast<int32_t>(origin_x_), y + static_cast<int32_t>(origin_y_), z, t, false);
      }
  }

  // --- Clears (11.12).
  void clear_rect(const std::vector<uint32_t>& data) {
    if (data.size() != 6) return violation("a clear rectangle that is not three two-float vertices");
    if (!rect_valid_ || !dest_vars_valid_) return violation("a clear before the drawing rectangle and destination variables");
    ++clears;
    float f[6];
    memcpy(f, data.data(), sizeof f);
    // (x2, y2), (x1, y2), (x1, y1)
    if (f[1] != f[3] || f[2] != f[4]) violation("a clear rectangle whose vertices are not (x2, y2), (x1, y2), (x1, y1)");
    const int32_t x1 = static_cast<int32_t>(f[4]), y1 = static_cast<int32_t>(f[5]), x2 = static_cast<int32_t>(f[0]), y2 = static_cast<int32_t>(f[1]);
    const uint32_t flags = clear_params_[0];
    if (!(flags & (1u << 16))) violation("clear parameters without the clear rectangle bit");
    const bool color = flags & 4u, depth = flags & 2u, stencil = flags & 1u;
    float zf;
    memcpy(&zf, &clear_params_[4], 4);
    const uint32_t z24 = static_cast<uint32_t>(lrint(static_cast<double>(zf < 0 ? 0 : zf > 1 ? 1 : zf) * 16777215.0));
    const uint32_t s8 = clear_params_[5] & 0xFF;
    if (color && (!color_.valid || color_format_ != 3)) return violation("a colour clear without an ARGB8888 colour buffer");
    if ((depth || stencil) && (!depth_.valid || depth_format_ != 2)) return violation("a depth clear without a 24/8 depth buffer");
    for (int32_t y = y1; y < y2; ++y)
      for (int32_t x = x1; x < x2; ++x) {
        const int32_t bx = x + static_cast<int32_t>(origin_x_), by = y + static_cast<int32_t>(origin_y_);
        if (!inside_clip(bx, by)) continue;
        if (color && !write32(color_.address + uint64_t(by) * color_.pitch + uint64_t(bx) * 4, clear_params_[3]))
          return violation("the colour buffer is not mapped");
        if (depth || stencil) {
          const uint64_t at = depth_.address + uint64_t(by) * depth_.pitch + uint64_t(bx) * 4;
          uint32_t old = 0;
          if (!read32(at, &old)) return violation("the depth buffer is not mapped");
          const uint32_t value = ((stencil ? s8 : old >> 24) << 24) | (depth ? z24 : old & 0xFFFFFFu);
          if (!write32(at, value)) return violation("the depth buffer is not mapped");
        }
      }
  }

  static std::string hex(uint32_t v) {
    char text[16];
    snprintf(text, sizeof text, "0x%08x", v);
    return text;
  }

  struct Buffer {
    bool valid = false, tiled = false;
    uint32_t pitch = 0;
    uint64_t address = 0;
  };

  FakeIntelGen3Ring& ring_;
  std::vector<std::string> violations_;
  uint64_t pc_ = 0, start_ = 0;
  bool ended_ = false, failed_ = false;
  uint32_t s_[8] = {};
  uint32_t s_loaded_ = 0;
  Stencil front_, back_;
  bool two_sided_ = false;
  bool alpha_enable_ = false;
  uint32_t alpha_func_ = 0, alpha_src_ = 2, alpha_dst_ = 1;
  uint32_t logic_op_ = 0xC;
  uint32_t blend_color_ = 0;
  bool scissor_enable_ = false;
  uint32_t scissor_[4] = {};
  bool rect_valid_ = false;
  uint32_t clip_min_x_ = 0, clip_min_y_ = 0, clip_max_x_ = 0, clip_max_y_ = 0, origin_x_ = 0, origin_y_ = 0;
  bool dest_vars_valid_ = false;
  uint32_t color_format_ = 0, depth_format_ = 0;
  bool stipple_ = false;
  Buffer color_, depth_;
  Map maps_[16];
  Sampler samplers_[16];
  float constants_[32][4] = {};
  std::vector<uint32_t> program_words_;
  FakeIntelGen3Fragment fragment_;
  bool program_valid_ = false;
  uint32_t clear_params_[6] = {};
};

}  // namespace drivertest
