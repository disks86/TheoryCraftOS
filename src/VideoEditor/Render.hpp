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

// Draws the frames and mixes the sound of a video editor project (docs/VideoEditor.md).
//
// A frame starts black. The video tracks are laid over it from the bottom one up: the clip of each track at that frame is fitted
// into the frame (keeping its shape), sized and moved by its effects, coloured (brightness, contrast, saturation) and laid on with its
// opacity and fades. A clip in its transition is laid on over the clip before it on the same track (when that one ends where it
// starts: it goes on playing past its end, as far as its media reaches) or over the tracks below: dissolved (more opaque frame by
// frame) or wiped (more of it uncovered frame by frame). Plain colours fill the frame; titles are text drawn with the system's fonts.
//
// The sound is every sounding clip mixed: the clips of the audio tracks, and those of the video tracks whose media has sound (unless
// the clip or the track is muted), each at its volume, faded with its fades and transition, at its speed. Media whose sample rate is
// not the project's are converted on the way (linear interpolation: cheap, not studio grade).
//
// A renderer belongs to one thread; the preview and an export each have their own.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Font/FontSet.hpp"
#include "Graphics/GraphicsTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"
#include "VideoEditor/Media.hpp"
#include "VideoEditor/Project.hpp"

namespace videoedit {

// The sample frame (at the project's rate) a video frame starts at.
int64_t sample_of_frame(const Project& project, int64_t frame);
// The time in a clip's media that frame `frame` of the timeline shows (the start of the frame at the clip's speed, as MLT counts it).
int64_t clip_media_us(const Project& project, const Clip& clip, int64_t frame);

// Where a title's text and box go in a frame of a given size: the font's pixel size, the lines' height and the top of the first,
// and the box behind the text (when the title has one). The renderer draws by it and the Kdenlive writer writes it.
struct TitleLayout {
  int32_t px = 0;             // the font's size in pixels
  int64_t ascent = 0;         // from the top of a line to its baseline
  int64_t line_height = 0;
  int64_t block = 0;          // the height of all lines
  int64_t top = 0;            // the top of the first line
  int64_t margin_x = 0;       // the distance kept from the left and right sides
  int64_t widest = 0;         // the width of the widest line
  int64_t box_x = 0, box_y = 0, box_w = 0, box_h = 0;   // the box, before it is cut to the frame
};
// The font a title is drawn with (the system's sans-serif, bold or not, at layout.px).
[[nodiscard]] font::FontHandle title_font(font::FontSet& fonts, const MediaItem& item, int32_t px);
[[nodiscard]] TitleLayout layout_title(font::FontSet& fonts, const MediaItem& item, int64_t width, int64_t height);

class Renderer {
 public:
  Renderer(allocators::IAllocator& allocator, const MediaServices& services);
  ~Renderer();
  Renderer(const Renderer&) = delete;
  Renderer& operator=(const Renderer&) = delete;

  // Draws frame `frame` into `target` (BGRA). The target may be any size: everything is scaled to it (a preview is drawn small).
  // False only if memory ran out; media that cannot be read are left out (missing() counts them).
  [[nodiscard]] bool render_frame(const Project& project, int64_t frame, const graphics::Surface& target);
  // Mixes out.size() / 2 stereo frames of the project's sound, from sample frame `first` (at the project's sample rate).
  [[nodiscard]] bool render_sound(const Project& project, int64_t first, ArrayView<int16_t> out);

  // The media items that could not be read in the last render_frame() / render_sound().
  uint32_t missing() const { return missing_; }
  SourcePool& sources() { return pool_; }
  // A media item changed (another file, another title): what was kept of it goes.
  void forget(uint32_t media);

 private:
  struct TitleCache {
    explicit TitleCache(allocators::IAllocator& allocator) : pixels(allocator) {}
    uint32_t media = 0;
    uint64_t key = 0;
    uint32_t width = 0, height = 0;
    List<uint32_t> pixels;
  };

  [[nodiscard]] bool draw_clip(const Project& project, const Clip& clip, int64_t frame, bool extended, uint32_t extra_alpha, uint32_t transition,
                               uint32_t progress, const graphics::Surface& target);
  [[nodiscard]] bool title_picture(const MediaItem& item, uint32_t width, uint32_t height, graphics::Surface* out);
  [[nodiscard]] bool draw_title_text(const MediaItem& item, const graphics::Surface& layer);
  // How a clip's sound comes in (or the one before it goes out) over a transition: its first sample, its samples (its frames' worth),
  // its frames, and whether it is a mix with the clip before (which, as in Kdenlive, runs one frame past that clip's end).
  struct SoundTransition {
    int64_t first = 0, samples = 0, frames = 0;
    bool mix = false;
  };
  // Adds a clip's sound for the samples [span_first, span_end) to `acc`, which holds the samples from `window_first` on. `outgoing`: the clip
  // goes on past its end under the transition of the clip after it (no fades; it goes out over the transition's samples).
  [[nodiscard]] bool mix_clip(const Project& project, const Clip& clip, int64_t window_first, int64_t span_first, int64_t span_end,
                              const SoundTransition& transition, bool outgoing, ArrayView<int32_t> acc);

  allocators::IAllocator& allocator_;
  SourcePool pool_;
  UniquePointer<font::FontSet> fonts_;   // made when the first title is drawn
  List<UniquePointer<TitleCache>> titles_;
  List<uint32_t> map_x_;                 // per column of a layer: where in the source it is (scratch)
  List<int32_t> mix_;                    // the sound being mixed (scratch)
  List<int16_t> read_;                   // sound read from a source (scratch)
  uint32_t missing_ = 0;
};

}  // namespace videoedit
