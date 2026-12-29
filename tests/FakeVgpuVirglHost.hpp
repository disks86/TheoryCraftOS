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

// A model of the virgl renderer behind tests/FakeVgpuDevice.hpp, written from docs/Hardware/Virtual/VirtioGpu.md section 11 (the opcode
// table, "Objects", "Host error handling") rather than from the unit: it reads every SUBMIT_3D stream of a virgl context (capset 0) command
// by command and keeps what a renderer would keep.
//
// Assumptions of this model (readings of the document; the GL side is not modelled):
//  1. Every command's header is checked against the buffer (rule 2: a length past the end is ILLEGAL_CMD_BUFFER); opcodes at or above 65
//     end the submission (rule 1).
//  2. Sub-contexts: CREATE_SUB_CTX adds one; SET_SUB_CTX of one that exists makes it current, of one that does not is ignored (the host's
//     behaviour; the document leaves it open). State is per sub-context; the model keeps one state and records which sub-context each
//     command ran in.
//  3. Objects are kept by handle with their type and payload. BIND_OBJECT of a handle that does not exist or has another type, a
//     framebuffer naming a missing surface, sampler views or states naming missing objects, and a surface or sampler view of a resource
//     that is not attached to the context are context errors (sticky, rule 4): from then on draws and clears are skipped.
//  4. Shaders: the first packet's offset dword is the total text length (NUL included), continuation packets set bit 31 and carry the byte
//     offset; the text follows the 5 header dwords (no stream outputs). The model joins the packets and keeps the token count.
//  5. CLEAR writes the clear colour into the host copy of the resource of colour buffer 0 (B8G8R8A8: B, G, R, A bytes; R8G8B8A8: R, G, B,
//     A; each channel round(c x 255) clamped) and the depth, as a 32-bit float, into a Z32_FLOAT depth buffer. DRAW_VBO renders nothing:
//     the model records the state bound at the draw.
#pragma once
#include <stdint.h>
#include <string.h>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "FakeVgpuDevice.hpp"

namespace drivertest {

class FakeVgpuVirglHost {
 public:
  struct Object {
    uint32_t type = 0;
    std::vector<uint32_t> payload;   // after the header (handle first)
  };
  struct Shader {
    uint32_t stage = 0, tokens = 0, total = 0;
    std::string text;                // up to and including the NUL once complete
    uint32_t packets = 0;
  };
  struct Draw {
    std::vector<uint32_t> draw;                       // the DRAW_VBO payload
    uint32_t blend = 0, dsa = 0, rasterizer = 0, elements = 0, vs = 0, fs = 0;
    std::vector<uint32_t> cbufs;
    uint32_t zsurf = 0;
    std::vector<uint32_t> vertex_buffers;             // stride, offset, resource per buffer
    std::vector<uint32_t> index_buffer;               // resource (, size, offset)
    std::map<uint32_t, std::vector<uint32_t>> constants;   // stage -> constant buffer 0
    std::vector<uint32_t> fs_views, fs_samplers;
    std::vector<uint32_t> viewport, scissor;
    std::vector<uint32_t> blend_color;
    uint32_t sub_ctx = 0;
  };
  struct Command {
    uint32_t op, obj;
    std::vector<uint32_t> payload;
  };

  // Attaches to `fake` (its on_submit hook): contexts of capset 0 are modelled.
  explicit FakeVgpuVirglHost(FakeVgpuDevice& fake) : fake_(fake) {
    fake.on_submit = [this](uint32_t ctx, uint32_t capset, const FakeVgpuDevice::Submit& submit, std::vector<uint64_t>&) {
      if (capset == 0) run(ctx, submit.stream);
    };
  }

  std::map<uint32_t, Object> objects;
  std::map<uint32_t, Shader> shaders;
  std::set<uint32_t> sub_contexts;
  uint32_t current_sub_ctx = 0;
  std::vector<Draw> draws;
  std::vector<Command> commands;   // every command of every stream, in order
  std::vector<std::string> errors; // context errors (rule 4) and malformed buffers
  uint32_t clears = 0;
  uint32_t submissions = 0;

  uint32_t count(uint32_t op, uint32_t obj = ~0u) const {
    uint32_t n = 0;
    for (const Command& c : commands) n += c.op == op && (obj == ~0u || c.obj == obj);
    return n;
  }
  const Command* last(uint32_t op, uint32_t obj = ~0u) const {
    for (auto it = commands.rbegin(); it != commands.rend(); ++it)
      if (it->op == op && (obj == ~0u || it->obj == obj)) return &*it;
    return nullptr;
  }
  bool has_object(uint32_t handle, uint32_t type) const {
    auto it = objects.find(handle);
    return it != objects.end() && it->second.type == type;
  }

 private:
  static float f(uint32_t bits) {
    float v;
    memcpy(&v, &bits, 4);
    return v;
  }
  static uint8_t unorm8(float c) {
    if (!(c > 0)) return 0;
    if (c >= 1) return 255;
    return static_cast<uint8_t>(std::lround(c * 255.0f));
  }
  void error(const std::string& what) { errors.push_back(what); }
  bool attached(uint32_t ctx, uint32_t resource) { return fake_.attached_locked(ctx, resource); }

  void run(uint32_t ctx, const std::vector<uint8_t>& bytes) {
    ++submissions;
    if (bytes.size() % 4 != 0) {
      error("stream not a whole number of dwords");
      return;
    }
    std::vector<uint32_t> w(bytes.size() / 4);
    memcpy(w.data(), bytes.data(), bytes.size());
    size_t i = 0;
    while (i < w.size()) {
      const uint32_t op = w[i] & 0xFF, obj = (w[i] >> 8) & 0xFF, len = w[i] >> 16;
      if (op >= 65) {
        error("opcode at or above MAX_COMMANDS");
        return;
      }
      if (len > w.size() - i - 1) {
        error("ILLEGAL_CMD_BUFFER: length past the end");
        return;
      }
      Command c{op, obj, std::vector<uint32_t>(w.begin() + i + 1, w.begin() + i + 1 + len)};
      execute(ctx, c);
      commands.push_back(std::move(c));
      i += 1 + len;
    }
  }

  void execute(uint32_t ctx, const Command& c) {
    const std::vector<uint32_t>& p = c.payload;
    const bool broken = !errors.empty();
    switch (c.op) {
      case 29: if (!p.empty()) sub_contexts.insert(p[0]); break;
      case 28: if (!p.empty() && sub_contexts.count(p[0])) current_sub_ctx = p[0]; break;
      case 1: create(ctx, c); break;
      case 2:
        if (p.empty() || !has_object(p[0], c.obj)) error("ILLEGAL_HANDLE: bind");
        else bound_[c.obj] = p[0];
        break;
      case 3:
        if (p.empty() || !objects.count(p[0])) error("ILLEGAL_HANDLE: destroy");
        else objects.erase(p[0]), shaders.erase(p[0]);
        break;
      case 31:   // BIND_SHADER
        if (p.size() != 2 || !shaders.count(p[0]) || shaders[p[0]].stage != p[1]) error("ILLEGAL_HANDLE: bind shader");
        else (p[1] == 0 ? vs_ : fs_) = p[0];
        break;
      case 5: {
        if (p.size() < 2 || p[0] != p.size() - 2) {
          error("ILLEGAL_CMD_BUFFER: framebuffer");
          break;
        }
        cbufs_.assign(p.begin() + 2, p.end());
        zsurf_ = p[1];
        for (uint32_t s : cbufs_)
          if (s && !has_object(s, 8)) error("ILLEGAL_SURFACE");
        if (zsurf_ && !has_object(zsurf_, 8)) error("ILLEGAL_SURFACE");
        break;
      }
      case 4: viewport_ = p; break;
      case 15: scissor_ = p; break;
      case 6: vertex_buffers_ = p; break;
      case 11: index_buffer_ = p; break;
      case 12: if (p.size() >= 2 && p[1] == 0) constants_[p[0]].assign(p.begin() + 2, p.end()); break;
      case 14: blend_color_ = p; break;
      case 10:
        if (p.size() >= 2 && p[0] == 1) {
          fs_views_.assign(p.begin() + 2, p.end());
          for (uint32_t v : fs_views_)
            if (v && !has_object(v, 6)) error("ILLEGAL_HANDLE: sampler view");
        }
        break;
      case 18:
        if (p.size() >= 2 && p[0] == 1) {
          fs_samplers_.assign(p.begin() + 2, p.end());
          for (uint32_t s : fs_samplers_)
            if (s && !has_object(s, 7)) error("ILLEGAL_HANDLE: sampler state");
        }
        break;
      case 7: if (!broken) clear(p); break;
      case 8: {
        if (broken) break;
        Draw d;
        d.draw = p;
        d.blend = bound_[1], d.dsa = bound_[3], d.rasterizer = bound_[2], d.elements = bound_[5];
        d.vs = vs_, d.fs = fs_;
        d.cbufs = cbufs_, d.zsurf = zsurf_;
        d.vertex_buffers = vertex_buffers_, d.index_buffer = index_buffer_;
        d.constants = constants_;
        d.fs_views = fs_views_, d.fs_samplers = fs_samplers_;
        d.viewport = viewport_, d.scissor = scissor_, d.blend_color = blend_color_;
        d.sub_ctx = current_sub_ctx;
        for (uint32_t i = 0; i + 2 < vertex_buffers_.size(); i += 3)
          if (!attached(ctx, vertex_buffers_[i + 2])) error("ILLEGAL_RESOURCE: vertex buffer");
        draws.push_back(std::move(d));
        break;
      }
      default: break;
    }
  }

  void create(uint32_t ctx, const Command& c) {
    const std::vector<uint32_t>& p = c.payload;
    if (p.empty() || p[0] == 0) {
      error("ILLEGAL_CMD_BUFFER: create without a handle");
      return;
    }
    if (c.obj == 4) {   // SHADER (assumption 4)
      if (p.size() < 5) {
        error("ILLEGAL_CMD_BUFFER: shader header");
        return;
      }
      Shader& s = shaders[p[0]];
      const bool cont = (p[2] & 0x80000000u) != 0;
      const uint32_t value = p[2] & 0x7FFFFFFFu;
      if (!cont) {
        s = Shader();
        s.stage = p[1];
        s.tokens = p[3];
        s.total = value;
      } else if (value != s.text.size()) {
        error("shader continuation at the wrong offset");
      }
      ++s.packets;
      const size_t room = (p.size() - 5) * 4;
      const size_t want = s.total > s.text.size() ? s.total - s.text.size() : 0;
      const size_t take = room < want ? room : want;
      const uint8_t* text = reinterpret_cast<const uint8_t*>(p.data() + 5);
      s.text.append(reinterpret_cast<const char*>(text), take);
      Object& o = objects[p[0]];
      o.type = 4;
      o.payload = p;
      return;
    }
    if ((c.obj == 8 || c.obj == 6) && (p.size() < 2 || !attached(ctx, p[1]))) error("ILLEGAL_RESOURCE: surface or view");
    Object& o = objects[p[0]];
    o.type = c.obj;
    o.payload = p;
  }

  void clear(const std::vector<uint32_t>& p) {
    if (p.size() != 8) {
      error("ILLEGAL_CMD_BUFFER: clear");
      return;
    }
    ++clears;
    const uint32_t buffers = p[0];
    if ((buffers & 4) && !cbufs_.empty() && cbufs_[0]) {
      const Object& surface = objects[cbufs_[0]];
      FakeVgpuDevice::Resource* r = surface.payload.size() >= 3 ? fake_.resource_mut_locked(surface.payload[1]) : nullptr;
      if (r) {
        const uint8_t rgba[4] = {unorm8(f(p[1])), unorm8(f(p[2])), unorm8(f(p[3])), unorm8(f(p[4]))};
        const bool bgra = surface.payload[2] == 1;
        for (size_t i = 0; i + 3 < r->host.size(); i += 4) {
          r->host[i + 0] = bgra ? rgba[2] : rgba[0];
          r->host[i + 1] = rgba[1];
          r->host[i + 2] = bgra ? rgba[0] : rgba[2];
          r->host[i + 3] = rgba[3];
        }
      }
    }
    if ((buffers & 1) && zsurf_) {
      const Object& surface = objects[zsurf_];
      FakeVgpuDevice::Resource* r = surface.payload.size() >= 3 ? fake_.resource_mut_locked(surface.payload[1]) : nullptr;
      if (r) {
        uint64_t bits = uint64_t{p[5]} | uint64_t{p[6]} << 32;
        double d;
        memcpy(&d, &bits, 8);
        const float depth = static_cast<float>(d);
        for (size_t i = 0; i + 3 < r->host.size(); i += 4) memcpy(&r->host[i], &depth, 4);
      }
    }
  }

  FakeVgpuDevice& fake_;
  std::map<uint32_t, uint32_t> bound_;
  uint32_t vs_ = 0, fs_ = 0, zsurf_ = 0;
  std::vector<uint32_t> cbufs_, viewport_, scissor_, vertex_buffers_, index_buffer_, fs_views_, fs_samplers_, blend_color_;
  std::map<uint32_t, std::vector<uint32_t>> constants_;
};

}  // namespace drivertest
