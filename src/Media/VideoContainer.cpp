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

#include "Media/VideoContainer.hpp"

#include "Video/FlvFile.hpp"
#include "Video/IvfFile.hpp"
#include "Video/MpegStreamFile.hpp"
#include "Video/OggFile.hpp"

namespace media {

namespace {

template <class T>
UniquePointer<VideoContainerFile> open_as(IByteSource& source, VideoFileFormat format, allocators::IAllocator& allocator) {
  UniquePointer<T> file = UniquePointer<T>::make(allocator, allocator);
  if (!file) return UniquePointer<VideoContainerFile>();
  bool ok = false;
  if constexpr (requires(T& t) { t.open_as(source, format); }) ok = file->open_as(source, format);
  else ok = file->open(source);
  if (!ok) return UniquePointer<VideoContainerFile>();
  return UniquePointer<VideoContainerFile>(util::move(file));
}

}  // namespace

UniquePointer<VideoContainerFile> open_video_container(IByteSource& source, VideoFileFormat format, allocators::IAllocator& allocator) {
  switch (format) {
    case VideoFileFormat::Ogg: return open_as<OggFile>(source, format, allocator);
    case VideoFileFormat::MpegTs:
    case VideoFileFormat::MpegPs:
    case VideoFileFormat::MpegVideo: return open_as<MpegStreamFile>(source, format, allocator);
    case VideoFileFormat::Flv: return open_as<FlvFile>(source, format, allocator);
    case VideoFileFormat::Ivf: return open_as<IvfFile>(source, format, allocator);
    default: return UniquePointer<VideoContainerFile>();
  }
}

}  // namespace media
