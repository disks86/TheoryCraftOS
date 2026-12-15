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

// The files behind a database, shared by all connections that have it open: who may read and write them now (the locks SQLite takes on the file) and what is in
// the write-ahead log. Everything the operating system does with one database goes through the same SharedFile, so the connections always agree.
#pragma once
#include "Database/Sqlite/Common.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"

namespace database::sqlite {

class Pager;

// A file that is only in memory (temporary tables, ":memory:").
class MemoryFile final : public filesystem::IFile {
 public:
  explicit MemoryFile(allocators::IAllocator& allocator) : data_(allocator) {}
  uint64_t size() const override { return data_.size(); }
  filesystem::Status read(uint64_t offset, ByteView buffer, uint64_t* transferred) override;
  filesystem::Status write(uint64_t offset, ConstByteView data, uint64_t* transferred) override;
  filesystem::Status resize(uint64_t new_size) override;
  filesystem::Status flush() override { return filesystem::Status::Ok; }

 private:
  ByteBuffer data_;
};

// Reads or writes all of it or fails. A read past the end gives zeros when `zero_fill`.
[[nodiscard]] bool read_exactly(filesystem::IFile& file, uint64_t offset, ByteView out, bool zero_fill, Fault& fault);
[[nodiscard]] bool write_exactly(filesystem::IFile& file, uint64_t offset, ConstByteView data, Fault& fault);
// A failure of the file system as an error of SQLite.
bool file_failure(Fault& fault, filesystem::Status status);

// The running checksum of a write-ahead log, over a multiple of 8 bytes.
struct WalChecksum {
  uint32_t a = 0, b = 0;
  void add(ConstByteView data, bool big_endian);
};

// The write-ahead log: pages that were changed since the last checkpoint, each in a frame. All fields are protected by the SharedFile's mutex.
struct WalState {
  explicit WalState(allocators::IAllocator& allocator) : frames(allocator), newest(allocator) {}
  struct Frame {
    uint32_t page;
    uint32_t previous;   // the frame before it with the same page (frames count from 1; 0: none)
  };
  static constexpr uint32_t kHeaderBytes = 32, kFrameHeaderBytes = 24;

  bool active = false;               // the database is in WAL mode
  UniquePointer<filesystem::IFile> file;
  uint32_t page_size = 0;            // 0: the log has no header yet
  bool big_endian = false;           // how the checksums read the data
  uint32_t sequence = 0;
  uint32_t salt[2] = {0, 0};
  WalChecksum checksum;              // after the last frame in `frames`
  List<Frame> frames;                // frame n is frames[n - 1]; those behind `committed` belong to the writer's open transaction
  Dictionary<uint32_t, uint32_t> newest;   // page -> its last frame
  uint32_t committed = 0;
  WalChecksum committed_checksum;
  uint32_t database_pages = 0;       // the size of the database after the last commit in the log
  uint32_t backfilled = 0;           // frames up to this one are in the database file too

  uint64_t frame_offset(uint32_t frame) const { return kHeaderBytes + uint64_t{frame - 1} * (kFrameHeaderBytes + page_size); }
  // The frame that holds `page` for a reader that sees the first `mark` frames, or 0.
  uint32_t find(uint32_t page, uint32_t mark) const;
  [[nodiscard]] bool add(uint32_t page);
  void drop_behind(uint32_t frame);
  void reset_frames();
};

class SharedFile {
 public:
  // `files` is nullptr for a database that is only in memory.
  SharedFile(allocators::IAllocator& allocator, filesystem::IFileSystem* files) : allocator(allocator), files(files), path(allocator), readers(allocator), wal(allocator) {}

  // Opens the database file. A file that cannot be written to is opened for reading.
  [[nodiscard]] bool open(bool create, Fault& fault);
  [[nodiscard]] bool open_side_file(const char* suffix, filesystem::OpenMode mode, UniquePointer<filesystem::IFile>* out, Fault& fault);
  bool side_file_exists(const char* suffix, uint64_t* size) const;
  [[nodiscard]] bool remove_side_file(const char* suffix, Fault& fault);
  bool in_memory() const { return files == nullptr; }
  // Asks the file system to make names (files made and removed) lasting.
  void sync_names() { if (files) (void)files->flush(); }

  allocators::IAllocator& allocator;
  filesystem::IFileSystem* const files;
  String path;
  UniquePointer<filesystem::IFile> database;
  bool read_only = false;

  kernel::Mutex mutex;            // protects everything below
  uint32_t connections = 0;
  List<const Pager*> readers;     // pagers in a transaction (the writer is one too)
  const Pager* writer = nullptr;  // the one that may change pages (SQLite's RESERVED lock, or the WAL's write lock)
  bool pending = false;           // the writer waits for the readers to finish: no new ones
  bool exclusive = false;         // the writer is changing the database file
  uint64_t version = 1;           // a new number after every commit: pages cached under another one are stale
  WalState wal;
};

// Finds the SharedFile of a path, so that a file that is opened twice is opened once.
class FileRegistry {
 public:
  explicit FileRegistry(allocators::IAllocator& allocator) : allocator_(allocator), files_(allocator) {}
  // Opens `path` or joins the connections that have it open. `create`: an empty file is made if there is none.
  [[nodiscard]] bool open(filesystem::IFileSystem* files, StringView path, bool create, SharedPointer<SharedFile>* out, Fault& fault);
  // Gives back what open() gave; the last one closes the file.
  void close(SharedPointer<SharedFile>& file);

 private:
  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  List<SharedPointer<SharedFile>> files_;
};

// "/a//b/./c" -> "/a/b/c"
[[nodiscard]] bool normalize_path(StringView path, String* out);

// Numbers nobody needs to be unable to guess: salts, nonces, random().
uint64_t random_number();

}  // namespace database::sqlite
