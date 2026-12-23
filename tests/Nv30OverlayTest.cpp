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

// The PVIDEO overlay of the Nv30 unit against docs/Hardware/Nvidia/NV30NV40.md section 13: which chips drive it, the start-up state, the
// double-buffered programming with FORMAT last and the BUFFER write, the head choice through ENGINE_CTRL bit 12, the shrink limit of 2,
// and suspend/resume of the frame on screen.
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Overlay.hpp"

using namespace hardware::nv_nv30;
namespace ev = hardware::nv_evo;

namespace {

constexpr uint32_t kIntrEn = 0x008140, kBuffer = 0x008700, kStop = 0x008704, kOffset = 0x008920, kSizeIn = 0x008928, kDsDx = 0x008938,
                   kFormat = 0x008958, kEngineCtrl = 0x600860;

ev::NvEvoNv04Config display(uint8_t chipset) {
  ev::NvEvoNv04Config c;
  c.chipset = chipset;
  c.heads = 2;
  c.gf4 = true;
  return c;
}

ev::NvEvoOverlayFrame frame(uint32_t head) {
  ev::NvEvoOverlayFrame f;
  f.head = head;
  f.offset = 0x100000;
  f.pitch = 1440;
  f.src_width = 720;
  f.src_height = 576;
  f.dst_x = 10;
  f.dst_y = 20;
  f.dst_width = 1024;
  f.dst_height = 768;
  return f;
}

void chips() {
  for (uint8_t c : nv30test::kChipsets) {
    const Nv30Chip chip = nv30test::chip(c);
    CHECK(chip.has_overlay == (c <= 0x40));
    nv30test::Bar0Model bar0;
    Nv30Overlay ov(bar0, chip, display(c), 64u << 20);
    CHECK(ov.available() == (c <= 0x40));
    if (c > 0x40) {
      CHECK(ov.init() == Nv30Status::Unsupported);
      CHECK(ov.show(frame(0)) == Nv30Status::Unsupported);
      CHECK(bar0.registers.writes().empty());
    }
  }
}

void show_hide() {
  nv30test::Bar0Model bar0;
  const Nv30Chip chip = nv30test::chip(0x35);
  Nv30Overlay ov(bar0, chip, display(0x35), 64u << 20);
  CHECK(ov.show(frame(0)) == Nv30Status::Unsupported);   // before init
  CHECK(ov.hide() == Nv30Status::Unsupported);
  bar0.registers.poke(kIntrEn, 1);
  CHECK(ov.init() == Nv30Status::Ok);
  CHECK(bar0.registers.wrote_exactly({{kIntrEn, 0}, {kStop, 1}}));
  bar0.registers.clear_log();
  bar0.registers.poke(kEngineCtrl, 0x1010);
  bar0.registers.poke(kEngineCtrl + 0x2000, 0x1000);
  CHECK(ov.show(frame(0)) == Nv30Status::Ok && ov.visible());
  // Buffer 0 first; FORMAT is the last register of the buffer, then STOP = 0 and BUFFER = 1.
  const auto writes = bar0.registers.writes();
  size_t format_at = 0, stop_at = 0, buffer_at = 0;
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == kFormat) format_at = i;
    if (writes[i].offset == kStop) stop_at = i;
    if (writes[i].offset == kBuffer) buffer_at = i;
  }
  CHECK(format_at > 0 && format_at < stop_at && stop_at < buffer_at);
  CHECK(bar0.registers.peek(kFormat) == 1440 && bar0.registers.peek(kBuffer) == 1 && bar0.registers.peek(kStop) == 0);
  CHECK(bar0.registers.peek(kOffset) == 0x100000 && bar0.registers.peek(kSizeIn) == (576u << 16 | 720));
  CHECK(bar0.registers.peek(kDsDx) == (720u << 20) / 1024);
  CHECK(bar0.registers.peek(kEngineCtrl) == 0x1010 && bar0.registers.peek(kEngineCtrl + 0x2000) == 0);
  // The second frame goes to buffer 1 (registers 4 bytes on), on head 1.
  ev::NvEvoOverlayFrame f = frame(1);
  f.offset = 0x200000;
  CHECK(ov.show(f) == Nv30Status::Ok);
  CHECK(bar0.registers.peek(kOffset + 4) == 0x200000 && bar0.registers.peek(kBuffer) == 0x10);
  CHECK(bar0.registers.peek(kEngineCtrl) == 0x0010 && bar0.registers.peek(kEngineCtrl + 0x2000) == 0x1000);
  // Shrink by 2 is the limit on these chips.
  f.dst_width = 360;
  f.dst_height = 288;
  CHECK(ov.show(f) == Nv30Status::Ok);
  f.dst_width = 359;
  CHECK(ov.show(f) == Nv30Status::BadArgument);
  f = frame(0);
  f.offset = (64u << 20) - 1000;   // past the end of VRAM
  CHECK(ov.show(f) == Nv30Status::BadArgument);
  f = frame(2);
  CHECK(ov.show(f) == Nv30Status::BadArgument);
  CHECK(ov.hide() == Nv30Status::Ok && !ov.visible() && bar0.registers.peek(kStop) == 1);
}

void suspend_resume() {
  nv30test::Bar0Model bar0;
  const Nv30Chip chip = nv30test::chip(0x40);
  Nv30Overlay ov(bar0, chip, display(0x40), 128u << 20);
  CHECK(ov.suspend() == Nv30Status::Ok && ov.resume() == Nv30Status::Ok);   // never set up: nothing happens
  CHECK(bar0.registers.writes().empty());
  CHECK(ov.init() == Nv30Status::Ok);
  CHECK(ov.show(frame(0)) == Nv30Status::Ok);
  CHECK(ov.suspend() == Nv30Status::Ok && !ov.visible() && bar0.registers.peek(kStop) == 1);
  // The registers are lost over the suspend.
  bar0.registers.poke(kOffset, 0);
  bar0.registers.poke(kOffset + 4, 0);
  bar0.registers.poke(kIntrEn, 1);
  CHECK(ov.resume() == Nv30Status::Ok && ov.visible());
  CHECK(bar0.registers.peek(kIntrEn) == 0 && bar0.registers.peek(kStop) == 0);
  CHECK((bar0.registers.peek(kOffset) | bar0.registers.peek(kOffset + 4)) == 0x100000);
  // Hidden before the suspend: stays hidden.
  CHECK(ov.hide() == Nv30Status::Ok);
  CHECK(ov.suspend() == Nv30Status::Ok && ov.resume() == Nv30Status::Ok && !ov.visible());
  // A dead chip.
  bar0.set_dead(true);
  CHECK(ov.init() == Nv30Status::NoDevice);
}

}  // namespace

int main() {
  chips();
  show_hide();
  suspend_resume();
  return nv30test::report("Nv30OverlayTest");
}
