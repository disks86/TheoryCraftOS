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
// The video overlay (Svga.md 13.1) over the device model's FIFO: the plane layout of YV12, YUY2 and UYVY (odd sizes rounded as the host does), the
// SET_REGS + FLUSH escape pair word for word on screen objects (21 registers) and on the legacy unit (up to PITCH_3), the stop sequence, the refusals
// (no VIDEO or ESCAPE capability, a bad stream, format, size or buffer, a GMR on the legacy unit, a refused submission), stop_all, and several
// threads driving different streams at once.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <thread>
#include <vector>
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaOverlay.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct RefusingSink final : IVmwSvgaCommandSink {
  bool submit_commands(ConstByteView) override {
    ++calls;
    return false;
  }
  int calls = 0;
};

DeviceConfig overlay_config(bool screen_objects) {
  DeviceConfig c;
  c.fifo_capabilities |= reg::kFifoCapVideo | reg::kFifoCapEscape;
  if (!screen_objects) c.capabilities &= ~reg::kCapScreenObject2;
  return c;
}

OverlayStream yv12_stream() {
  OverlayStream s;
  s.format = reg::kOverlayFormatYv12;
  s.width = 321;
  s.height = 241;
  s.data_offset = 0x100000;
  s.src_width = 321;
  s.src_height = 241;
  s.dst_x = -10;
  s.dst_y = 20;
  s.dst_width = 640;
  s.dst_height = 480;
  s.color_key = true;
  s.color_key_value = 0xFF102030;
  return s;
}

// The escapes the device ran, in order, as {cmdType, streamId, items...} (the ESCAPE id and {nsid, size} checked here).
std::vector<std::vector<uint32_t>> escapes(const FakeVmwSvgaDevice& d) {
  std::vector<std::vector<uint32_t>> out;
  for (const auto& e : executed_with(d, cmd::kEscape)) {
    if (e.size() < 3 || e[1] != reg::kEscapeNsidVmware || e[2] != (e.size() - 3) * 4) {
      out.push_back({});
      continue;
    }
    out.emplace_back(e.begin() + 3, e.end());
  }
  return out;
}

void test_planes() {
  OverlayPlanes p;
  CHECK(overlay_planes(reg::kOverlayFormatYv12, 321, 241, &p) == OverlayStatus::Ok);
  CHECK(p.planes == 3 && p.width == 322 && p.height == 242);
  CHECK(p.pitches[0] == 322 && p.pitches[1] == 161 && p.pitches[2] == 161);
  CHECK(p.offsets[0] == 0 && p.offsets[1] == 322u * 242 && p.offsets[2] == 322u * 242 + 161u * 121);
  CHECK(p.size == 322u * 242 + 2u * 161 * 121);
  CHECK(overlay_planes(reg::kOverlayFormatYuy2, 641, 3, &p) == OverlayStatus::Ok);
  CHECK(p.planes == 1 && p.pitches[0] == 2 * 642 && p.size == 2u * 642 * 3 && p.height == 3);
  CHECK(overlay_planes(reg::kOverlayFormatUyvy, 2, 2, &p) == OverlayStatus::Ok && p.size == 8 && p.pitches[0] == 4);
  CHECK(overlay_planes(reg::kOverlayFormatYv12, 2, 2, &p) == OverlayStatus::Ok && p.size == 6 && p.offsets[2] == 5);
  CHECK(overlay_planes(0x34325258 /* RGB32 */, 16, 16, &p) == OverlayStatus::BadFormat && p.size == 0);
  CHECK(overlay_planes(reg::kOverlayFormatInvalid, 16, 16, &p) == OverlayStatus::BadFormat);
  CHECK(overlay_planes(reg::kOverlayFormatYuy2, 0, 16, &p) == OverlayStatus::BadSize);
  CHECK(overlay_planes(reg::kOverlayFormatYuy2, 16, 0, &p) == OverlayStatus::BadSize);
  CHECK(overlay_planes(reg::kOverlayFormatYuy2, 0x8001, 16, &p) == OverlayStatus::BadSize);
  CHECK(overlay_planes(reg::kOverlayFormatYuy2, 0x8000, 0x8000, &p) == OverlayStatus::Ok && p.size == 0x80000000u);
  CHECK(std::string(overlay_status_name(OverlayStatus::BadBuffer)) == "planes outside the buffer");
}

void test_screen_objects() {
  FifoRig rig(overlay_config(true));
  CHECK(rig.bring_up());
  CHECK(rig.info.backend == DisplayBackend::ScreenObjects);
  VmwSvgaOverlay overlay(rig.sink, rig.info, rig.fifo.capabilities());
  CHECK(overlay.supported() && overlay.shown_count() == 0);
  OverlayStream s = yv12_stream();
  CHECK(overlay.show(0, s) == OverlayStatus::Ok && overlay.shown(0) && !overlay.shown(1));
  auto e = escapes(rig.device);
  CHECK(e.size() == 2);
  if (e.size() == 2) {
    const uint32_t size = 322u * 242 + 2u * 161 * 121;
    const std::vector<uint32_t> want = {reg::kEscapeVmwareVideoSetRegs, 0,
                                        reg::kVideoEnabled, 1, reg::kVideoFlags, reg::kVideoFlagColorkey, reg::kVideoDataOffset, 0x100000,
                                        reg::kVideoFormat, reg::kOverlayFormatYv12, reg::kVideoColorkey, 0x102030, reg::kVideoSize, size,
                                        reg::kVideoWidth, 321, reg::kVideoHeight, 241, reg::kVideoSrcX, 0, reg::kVideoSrcY, 0,
                                        reg::kVideoSrcWidth, 321, reg::kVideoSrcHeight, 241, reg::kVideoDstX, 0xFFFFFFF6u, reg::kVideoDstY, 20,
                                        reg::kVideoDstWidth, 640, reg::kVideoDstHeight, 480, reg::kVideoPitch1, 322, reg::kVideoPitch2, 161,
                                        reg::kVideoPitch3, 161, reg::kVideoDataGmrid, reg::kGmrFramebuffer, reg::kVideoDstScreenId, reg::kIdInvalid};
    CHECK(e[0] == want);
    CHECK(e[1] == std::vector<uint32_t>({reg::kEscapeVmwareVideoFlush, 0}));
  }
  // A GMR source on another stream, on screen 0.
  OverlayStream g;
  g.format = reg::kOverlayFormatUyvy;
  g.width = g.src_width = 64;
  g.height = g.src_height = 32;
  g.dst_width = 64;
  g.dst_height = 32;
  g.data_gmr = 5;
  g.gmr_bytes = 64 * 32 * 2;
  g.dst_screen = 0;
  CHECK(overlay.show(31, g) == OverlayStatus::Ok && overlay.shown_count() == 2);
  e = escapes(rig.device);
  CHECK(e.size() == 4 && e[2][1] == 31 && e[2].size() == 2 + 21 * 2 && e[2][2 + 19 * 2 + 1] == 5 && e[2][2 + 20 * 2 + 1] == 0);
  g.gmr_bytes = 64 * 32 * 2 - 1;
  CHECK(overlay.show(31, g) == OverlayStatus::BadBuffer);
  // Stop: SET_REGS {ENABLED 0}, FLUSH; a stream not shown sends nothing.
  CHECK(overlay.stop(0) == OverlayStatus::Ok && !overlay.shown(0));
  e = escapes(rig.device);
  CHECK(e.size() == 6 && e[4] == std::vector<uint32_t>({reg::kEscapeVmwareVideoSetRegs, 0, reg::kVideoEnabled, 0}) &&
        e[5] == std::vector<uint32_t>({reg::kEscapeVmwareVideoFlush, 0}));
  CHECK(overlay.stop(0) == OverlayStatus::Ok && escapes(rig.device).size() == 6);
  CHECK(overlay.stop(32) == OverlayStatus::BadStream);
  // stop_all stops what is shown and refuses until start().
  CHECK(overlay.stop_all() && overlay.shown_count() == 0);
  e = escapes(rig.device);
  CHECK(e.size() == 8 && e[6] == std::vector<uint32_t>({reg::kEscapeVmwareVideoSetRegs, 31, reg::kVideoEnabled, 0}));
  CHECK(overlay.show(0, s) == OverlayStatus::NotSupported);
  overlay.start();
  CHECK(overlay.show(0, s) == OverlayStatus::Ok);
  CHECK(!rig.device.command_error);
}

void test_legacy_unit() {
  FifoRig rig(overlay_config(false));
  CHECK(rig.bring_up());
  CHECK(rig.info.backend == DisplayBackend::LegacyUnit);
  VmwSvgaOverlay overlay(rig.sink, rig.info, rig.fifo.capabilities());
  CHECK(overlay.supported());
  OverlayStream s = yv12_stream();
  CHECK(overlay.show(3, s) == OverlayStatus::Ok);
  const auto e = escapes(rig.device);
  CHECK(e.size() == 2 && e[0].size() == 2 + 19 * 2 && e[0][1] == 3 && e[0].back() == 161 && e[0][e[0].size() - 2] == reg::kVideoPitch3);
  // VRAM only on the legacy unit.
  s.data_gmr = 2;
  s.gmr_bytes = 1u << 30;
  CHECK(overlay.show(3, s) == OverlayStatus::BadBuffer);
}

void test_refusals() {
  {  // no VIDEO, or no ESCAPE
    DeviceConfig c;
    c.fifo_capabilities |= reg::kFifoCapEscape;
    FifoRig rig(c);
    CHECK(rig.bring_up());
    VmwSvgaOverlay overlay(rig.sink, rig.info, rig.fifo.capabilities());
    CHECK(!overlay.supported() && overlay.show(0, yv12_stream()) == OverlayStatus::NotSupported);
    CHECK(overlay.stop(0) == OverlayStatus::NotSupported && overlay.stop_all());
    VmwSvgaOverlay no_escape(rig.sink, rig.info, reg::kFifoCapVideo);
    CHECK(!no_escape.supported());
  }
  {  // SVGA3: never, whatever is passed
    VmwSvgaDeviceInfo info;
    info.personality = Personality::Svga3;
    RefusingSink sink;
    VmwSvgaOverlay overlay(sink, info, reg::kFifoCapVideo | reg::kFifoCapEscape);
    CHECK(!overlay.supported());
  }
  FifoRig rig(overlay_config(true));
  CHECK(rig.bring_up());
  VmwSvgaOverlay overlay(rig.sink, rig.info, rig.fifo.capabilities());
  OverlayStream s = yv12_stream();
  CHECK(overlay.show(32, s) == OverlayStatus::BadStream);
  OverlayStream b = s;
  b.format = 0x32424752;
  CHECK(overlay.show(0, b) == OverlayStatus::BadFormat);
  b = s;
  b.src_x = 1;   // 1 + 321 > 321
  CHECK(overlay.show(0, b) == OverlayStatus::BadSize);
  b = s;
  b.src_y = 0xFFFFFFFFu;
  CHECK(overlay.show(0, b) == OverlayStatus::BadSize);
  b = s;
  b.dst_width = 0;
  CHECK(overlay.show(0, b) == OverlayStatus::BadSize);
  b = s;
  b.src_height = 0;
  CHECK(overlay.show(0, b) == OverlayStatus::BadSize);
  b = s;
  b.width = 0;
  CHECK(overlay.show(0, b) == OverlayStatus::BadSize);
  b = s;
  b.data_offset = rig.info.vram_bytes - 100;   // planes past VRAM
  CHECK(overlay.show(0, b) == OverlayStatus::BadBuffer);
  b.data_offset = 0xFFFFFFFFu;                 // (no wrap)
  CHECK(overlay.show(0, b) == OverlayStatus::BadBuffer);
  CHECK(escapes(rig.device).empty() && overlay.shown_count() == 0);
  // A refused submission leaves the stream as it was.
  RefusingSink refusing;
  VmwSvgaOverlay refused(refusing, rig.info, rig.fifo.capabilities());
  CHECK(refused.show(0, s) == OverlayStatus::SubmitFailed && !refused.shown(0) && refusing.calls == 1);
}

void test_corrupt_escape_fuzz() {
  // Bit flips in each field of a stream: every outcome is a status, and whatever reaches the device is a well-formed escape pair.
  FifoRig rig(overlay_config(true));
  CHECK(rig.bring_up());
  VmwSvgaOverlay overlay(rig.sink, rig.info, rig.fifo.capabilities());
  const OverlayStream base = yv12_stream();
  for (int field = 0; field < 9; ++field) {
    for (int bit = 0; bit < 32; ++bit) {
      OverlayStream s = base;
      uint32_t* words[9] = {&s.format, &s.width, &s.height, &s.data_offset, &s.src_x, &s.src_y, &s.src_width, &s.src_height, &s.dst_width};
      *words[field] ^= 1u << bit;
      const OverlayStatus st = overlay.show(static_cast<uint32_t>(bit), s);
      CHECK(st == OverlayStatus::Ok || st == OverlayStatus::BadFormat || st == OverlayStatus::BadSize || st == OverlayStatus::BadBuffer);
    }
  }
  for (const auto& e : escapes(rig.device)) CHECK(!e.empty());
  CHECK(!rig.device.command_error);
}

void test_threads() {
  FifoRig rig(overlay_config(true));
  CHECK(rig.bring_up());
  VmwSvgaOverlay overlay(rig.sink, rig.info, rig.fifo.capabilities());
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      OverlayStream s = yv12_stream();
      for (int i = 0; i < 50; ++i) {
        s.dst_x = i;
        if (overlay.show(t, s) != OverlayStatus::Ok) ++g_failed;
        if (i % 7 == 3 && overlay.stop(t) != OverlayStatus::Ok) ++g_failed;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(overlay.shown_count() == 4);
  // Each SET_REGS is followed by its own FLUSH: no pair was interleaved with another thread's.
  const auto e = escapes(rig.device);
  CHECK(e.size() % 2 == 0);
  for (size_t i = 0; i + 1 < e.size(); i += 2)
    CHECK(e[i].size() >= 2 && e[i][0] == reg::kEscapeVmwareVideoSetRegs && e[i + 1].size() == 2 && e[i + 1][0] == reg::kEscapeVmwareVideoFlush &&
          e[i + 1][1] == e[i][1]);
}

}  // namespace

int main() {
  test_planes();
  test_screen_objects();
  test_legacy_unit();
  test_refusals();
  test_corrupt_escape_fuzz();
  test_threads();
  if (g_failed) {
    printf("VmwSvgaOverlayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VmwSvgaOverlayTest: all passed\n");
  return 0;
}
