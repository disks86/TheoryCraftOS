/*
 * TheoryCraftOS
 * Copyright (C) 2026 Christopher Joseph Dean Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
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

// Kdenlive projects (.kdenlive files) for the video editor (docs/VideoEditor.md, "Kdenlive projects").
//
// A Kdenlive project is an MLT XML document: producers (the media), playlists (one per track and layer), tractors (a track's two
// playlists; the timeline, or "sequence", that stacks the tracks; and around it the project's own tractor), transitions (the mixes
// between two clips on one track, and the compositing of the tracks) and filters (the effects of a clip). read() turns one into a
// Project; write() turns a Project into one that Kdenlive 23.04 and later opens (document version 1.1).
//
// What a Project holds that Kdenlive has no exact place for, and what a Kdenlive project holds that the editor has no place for
// (keyframed effects, other effects and compositions, more than one sequence, reversed clips, ...), is never dropped without a word:
// it is named in the Report, which the editor shows. The mapping of every value is in the doc.
#pragma once
#include <stdint.h>
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"
#include "VideoEditor/Project.hpp"

namespace videoedit {

struct MediaServices;

namespace kdenlive {

// What could not be carried over, one line each (the same line is counted, not repeated).
class Report {
 public:
  static constexpr uint32_t kMaxLines = 64;
  explicit Report(allocators::IAllocator& allocator) : allocator_(allocator), lines_(allocator) {}
  // Adds a line ("Rotation (transform) of 2 clips is left out."): `what` once, counted under `key`.
  void note(StringView what);
  uint32_t count() const { return static_cast<uint32_t>(lines_.count()); }
  // The line, with how often it happened when more than once ("... (3 times)").
  [[nodiscard]] bool line(uint32_t index, String* out) const;
  // All the lines, one per row.
  [[nodiscard]] bool text(String* out) const;
  void clear() { lines_.clear(); }

 private:
  struct Line {
    explicit Line(allocators::IAllocator& allocator) : text(allocator) {}
    String text;
    uint32_t times = 1;
  };
  allocators::IAllocator& allocator_;
  List<Line> lines_;
};

// A file name that is a Kdenlive project (.kdenlive, also .mlt: a plain MLT document is read the same way).
bool is_project_name(StringView name);

// Reads a Kdenlive (or MLT) project into `out`, which is reset first and filled through its own checked methods, so that what it
// holds afterwards is a valid project whatever the file said (its undo history is cleared). Paths relative to the document go from
// `document_folder`. With `services`, media files that exist are probed for their real length and size; the file's own values are
// taken for the others. BadFile if the document is no MLT project or holds nothing the editor can use; `out` is then left reset.
[[nodiscard]] Status read(StringView document, StringView document_folder, const MediaServices* services, Project* out, Report* report);

// Writes `project` as a Kdenlive project. Paths of media inside `document_folder` are written relative to it.
[[nodiscard]] Status write(const Project& project, StringView document_folder, String* out, Report* report);

}  // namespace kdenlive
}  // namespace videoedit
