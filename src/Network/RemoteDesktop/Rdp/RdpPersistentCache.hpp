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

// The persistent bitmap cache of an RDP server: the pictures the server marked to be kept between sessions, on disk under
// filesystem::layout::kRemoteDesktopBitmapCache, one file per server (its host name and port). Two users share it:
//  - the drawing orders' revision 2 bitmap caches (MS-RDPBCGR 3.2.1.14, MS-RDPEGDI 3.1.1.1.1): a Cache Bitmap (Revision 2) order with
//    CBR2_PERSISTENT_KEY_PRESENT names the picture's 64-bit key; the next session sends the keys of what is kept in the Persistent Key List
//    PDU, the k-th key of a cache being that cache's entry k (as rdesktop and FreeRDP lay them out), and reads a picture from disk when the
//    server first draws with it. Spaces 0 to 2, one per bitmap cache, and the session's colour depth (keys of one depth mean nothing at
//    another);
//  - the graphics pipeline's bitmap cache (MS-RDPEGFX 3.3.1.5): Surface To Cache tags each entry with the server's 64-bit cacheKey; the
//    next session offers the kept entries in the Cache Import Offer and copies those the server imports into the slots its reply gives.
//    Space 3, at 32 bits per pixel.
//
// The file (little-endian):
//   header (32 bytes): "TCRDPBMP", version (u32, 1), entry count (u32), the next use stamp (u64), reserved (u32, 0), the CRC-32C of the 28
//                      bytes before it;
//   each entry: key (u64), last use stamp (u64), width (u32), height (u32), space (u8), bits per pixel (u8), reserved (u16, 0), the CRC-32C
//               of the pixels (u32), the CRC-32C of the 32 bytes before it (u32); then width x height pixels of 4 bytes (0xAARRGGBB, or a
//               palette index at 8 bits per pixel).
// Nothing in it is trusted: load() checks the header, every entry header (its size within the limits and the file) and every picture's
// checksum, keeps the entries that pass and stops at the first entry header that does not (what follows cannot be found). A damaged or
// foreign file is as good as none. read() checks the picture's checksum again (the file may have changed since). save() writes a new
// file beside the old one, the most recently used entries first and within kMaxPixelBytes (the least recently used ones go), then puts it
// in the old one's place.
//
// Not thread-safe: the session's thread uses it.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace filesystem {
class IFileSystem;
}

namespace network::remote::rdp {

class PersistentBitmapStore {
 public:
  static constexpr uint8_t kOrderSpaces = 3;      // spaces 0 to 2: the revision 2 bitmap caches of the drawing orders
  static constexpr uint8_t kGraphicsSpace = 3;    // the graphics pipeline's bitmap cache
  static constexpr uint8_t kSpaces = 4;
  static constexpr uint32_t kMaxEntries = 16384;              // in the file
  static constexpr uint64_t kMaxPixelBytes = 48ull << 20;     // the pictures of the file together
  static constexpr uint64_t kMaxEntryPixels = 4ull << 20;     // one picture (16 MB)
  static constexpr uint32_t kHeaderBytes = 32, kEntryHeaderBytes = 36;

  // `server`: the host name or address and port, which names the file. Nothing is read until load().
  PersistentBitmapStore(allocators::IAllocator& allocator, filesystem::IFileSystem& files, StringView server, uint16_t port);
  PersistentBitmapStore(const PersistentBitmapStore&) = delete;
  PersistentBitmapStore& operator=(const PersistentBitmapStore&) = delete;

  // Reads and checks the file, once (later calls do nothing). A missing or damaged file leaves the store empty. False only if memory ran out.
  [[nodiscard]] bool load();

  struct Entry {
    uint64_t key = 0, stamp = 0;
    uint64_t offset = 0;           // of the pixels in the file
    uint32_t width = 0, height = 0, crc = 0;
    uint8_t space = 0, bpp = 0;
  };
  // The valid entries of a space at a colour depth, most recently used first: their indices for entry() and read(). False if memory ran out.
  [[nodiscard]] bool list(uint8_t space, uint8_t bpp, List<uint32_t>* indices) const;
  const Entry& entry(uint32_t index) const { return entries_[index]; }
  uint32_t entry_count() const { return static_cast<uint32_t>(entries_.count()); }
  // The pixels of an entry (width x height of them in `pixels`), checked against its checksum. False if they cannot be read or are damaged.
  [[nodiscard]] bool read(uint32_t index, ArrayView<uint32_t> pixels);

  // A stamp for a use of an entry: later uses have larger stamps.
  uint64_t next_stamp() { return ++stamp_; }

  // What a session has in its caches at its end.
  struct Item {
    uint64_t key = 0, stamp = 0;
    ArrayView<const uint32_t> pixels;   // width x height
    uint32_t width = 0, height = 0;
    uint8_t space = 0, bpp = 0;
  };
  // Writes the file anew: `fresh` and the entries loaded that none of `fresh` replaces (same space, depth and key), the most recently used
  // first, at most `limits[space]` entries of each space and kMaxPixelBytes in all. False if it could not be written (the old file stays).
  [[nodiscard]] bool save(ArrayView<const Item> fresh, const uint32_t (&limits)[kSpaces]);

  // The file's path (for the tests).
  StringView path() const { return path_.view(); }

 private:
  [[nodiscard]] bool parse();
  struct Candidate {
    uint64_t stamp;
    uint32_t index;    // into fresh, or into entries_ (with kOld set)
  };
  static constexpr uint32_t kOld = 0x80000000u;

  allocators::IAllocator& allocator_;
  filesystem::IFileSystem& files_;
  String path_, fresh_path_;
  List<Entry> entries_;
  ByteBuffer chunk_;
  uint64_t stamp_ = 0;
  bool loaded_ = false;
};

}  // namespace network::remote::rdp
