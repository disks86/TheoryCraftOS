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

// The Strix Halo graphics engine as the CPU renderer's draw offload (DrawOffload.hpp): the CPU renderer is the Direct3D adapter's device, so
// every feature it has is there, and each draw the engine can do exactly is drawn by the engine, into the CPU renderer's own images.
//
// A pipeline's two shaders are compiled and linked (Gfx11Program) the first time one of its draws is offered, and the result - or that the
// pipeline is not one the engine draws - is kept until the CPU renderer destroys the pipeline. A draw is declined, and the CPU draws it, when
// its pipeline was refused or a texture unit it samples is not one the engine reads, or when the engine fails it (no room in the draw block,
// a timeout); the targets are then as they were.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/DrawOffload.hpp"
#include "Graphics/Graphics3D/Gfx11/Gfx11Program.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware {
class AmdImageHeap;
}

namespace graphics {

class Gfx11DrawOffload final : public IDrawOffload {
 public:
  // `images`: the video memory the CPU renderer's images may be in (null: none), which the engine then draws into and samples in place.
  Gfx11DrawOffload(allocators::IAllocator& allocator, hardware::AmdGfx11Rings& rings, const hardware::AmdImageHeap* images = nullptr);
  ~Gfx11DrawOffload();
  bool usable() const { return !constants_.empty(); }
  Gfx11DrawOffload(const Gfx11DrawOffload&) = delete;
  Gfx11DrawOffload& operator=(const Gfx11DrawOffload&) = delete;

  bool draw(const OffloadDraw& draw) override;
  void forget_pipeline(const IPipeline* pipeline) override;

  // What happened to the draws offered: drawn by the engine, declined (and why the last one was).
  struct Counts {
    uint64_t drawn = 0, declined = 0, pipelines_refused = 0;
  };
  Counts counts();
  const char* last_decline();

 private:
  // The program kept for a pipeline (null: the pipeline is not one the engine draws).
  SharedPointer<gfx11::Program> program_for(const OffloadDraw& draw);
  // The engine's address of an image's pixels in the video memory; 0 for pixels elsewhere.
  uint64_t engine_address(ConstByteView pixels) const;
  bool decline(const char* why) {
    last_decline_ = why;
    ++counts_.declined;
    return false;
  }

  allocators::IAllocator& allocator_;
  hardware::AmdGfx11Rings& rings_;
  const hardware::AmdImageHeap* images_ = nullptr;
  // (one draw at a time on the engine, and the table with it: a draw takes milliseconds, so this is a sleeping lock)
  kernel::Mutex lock_;
  Dictionary<const IPipeline*, SharedPointer<gfx11::Program>> programs_;
  gfx11::DrawScratch scratch_;
  ArrayView<float> constants_;   // (kMaxPushConstantBytes of them: a draw's constants as floats)
  Counts counts_;
  const char* last_decline_ = "";
};

}  // namespace graphics
