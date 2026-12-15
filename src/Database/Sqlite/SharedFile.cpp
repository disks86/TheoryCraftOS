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

#include "Database/Sqlite/SharedFile.hpp"
#include "Kernel/Delay.hpp"
#include "ObjectContainer/Hashing.hpp"

namespace database::sqlite {

using filesystem::IFile;
using filesystem::OpenMode;
using filesystem::Status;

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Files

Status MemoryFile::read(uint64_t offset, ByteView buffer, uint64_t* transferred) {
  const uint64_t size = data_.size();
  const uint64_t n = offset >= size ? 0 : size - offset < buffer.size() ? size - offset : buffer.size();
  if (n) (void)buffer.copy_from(data_.view().subview(offset, n));
  *transferred = n;
  return Status::Ok;
}

Status MemoryFile::write(uint64_t offset, ConstByteView data, uint64_t* transferred) {
  *transferred = 0;
  if (offset > (uint64_t{1} << 46)) [[unlikely]] return Status::NoSpace;
  if (offset + data.size() > data_.size() && !data_.put_zeros(offset + data.size() - data_.size())) [[unlikely]] return Status::NoSpace;
  (void)data_.writable_view().subview(offset, data.size()).copy_from(data);
  *transferred = data.size();
  return Status::Ok;
}

Status MemoryFile::resize(uint64_t new_size) {
  if (new_size > data_.size()) return data_.put_zeros(new_size - data_.size()) ? Status::Ok : Status::NoSpace;
  data_.truncate(new_size);
  return Status::Ok;
}

bool file_failure(Fault& fault, Status status) {
  switch (status) {
    case Status::ReadOnly:
    case Status::AccessDenied: return fault.set(Code::ReadOnly);
    case Status::NoSpace: return fault.set(Code::Full);
    case Status::OutOfMemory: return fault.set(Code::NoMem);
    case Status::Corrupt: return fault.corrupt();
    default: return fault.set(Code::IoErr, "disk I/O error (", filesystem::status_name(status), ")");
  }
}

bool read_exactly(IFile& file, uint64_t offset, ByteView out, bool zero_fill, Fault& fault) {
  uint64_t done = 0;
  while (done < out.size()) {
    uint64_t got = 0;
    const Status s = file.read(offset + done, out.dropped(done), &got);
    if (s != Status::Ok) [[unlikely]] return file_failure(fault, s);
    if (got == 0) {
      if (!zero_fill) [[unlikely]] return fault.set(Code::IoErr);
      out.dropped(done).fill(0);
      return true;
    }
    done += got;
  }
  return true;
}

bool write_exactly(IFile& file, uint64_t offset, ConstByteView data, Fault& fault) {
  uint64_t done = 0;
  while (done < data.size()) {
    uint64_t put = 0;
    const Status s = file.write(offset + done, data.dropped(done), &put);
    if (s != Status::Ok) [[unlikely]] return file_failure(fault, s);
    if (put == 0) [[unlikely]] return fault.set(Code::IoErr);
    done += put;
  }
  return true;
}

bool SharedFile::open(bool create, Fault& fault) {
  if (!files) {
    UniquePointer<MemoryFile> file = UniquePointer<MemoryFile>::make(allocator, allocator);
    if (!file) [[unlikely]] return false;
    database = util::move(file);
    return true;
  }
  Status s = files->open_file(path.view(), create ? OpenMode::CreateOrOpen : OpenMode::ReadWrite, &database);
  if (s == Status::ReadOnly || s == Status::AccessDenied || s == Status::Unsupported) {
    s = files->open_file(path.view(), OpenMode::Read, &database);
    read_only = true;
  }
  if (s == Status::Ok) return true;
  if (s == Status::OutOfMemory) [[unlikely]] return false;
  return fault.set(Code::CantOpen, "unable to open database file: ", path, " (", filesystem::status_name(s), ")");
}

bool SharedFile::open_side_file(const char* suffix, OpenMode mode, UniquePointer<IFile>* out, Fault& fault) {
  if (!files) {
    UniquePointer<MemoryFile> file = UniquePointer<MemoryFile>::make(allocator, allocator);
    if (!file) [[unlikely]] return false;
    *out = util::move(file);
    return true;
  }
  String name(allocator);
  if (!name.assign(path.view()) || !name.append(suffix)) [[unlikely]] return false;
  const Status s = files->open_file(name.view(), mode, out);
  return s == Status::Ok || file_failure(fault, s);
}

bool SharedFile::side_file_exists(const char* suffix, uint64_t* size) const {
  *size = 0;
  if (!files) return false;
  String name(allocator);
  if (!name.assign(path.view()) || !name.append(suffix)) [[unlikely]] return false;
  filesystem::DirectoryEntry entry;
  if (files->stat(name.view(), &entry) != Status::Ok) return false;
  *size = entry.size;
  return true;
}

bool SharedFile::remove_side_file(const char* suffix, Fault& fault) {
  if (!files) return true;
  String name(allocator);
  if (!name.assign(path.view()) || !name.append(suffix)) [[unlikely]] return false;
  const Status s = files->remove(name.view());
  return s == Status::Ok || s == Status::NotFound || file_failure(fault, s);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The write-ahead log

void WalChecksum::add(ConstByteView data, bool big_endian) {
  const uint8_t* p = data.data();
  const uint64_t words = data.size() / 8 * 2;
  uint32_t s = a, t = b;
  for (uint64_t i = 0; i < words; i += 2) {
    const uint8_t* q = p + i * 4;   // (i + 1 < words, so 8 bytes are there)
    uint32_t x = uint32_t{q[0]} | uint32_t{q[1]} << 8 | uint32_t{q[2]} << 16 | uint32_t{q[3]} << 24;
    uint32_t y = uint32_t{q[4]} | uint32_t{q[5]} << 8 | uint32_t{q[6]} << 16 | uint32_t{q[7]} << 24;
    if (big_endian) {
      x = __builtin_bswap32(x);
      y = __builtin_bswap32(y);
    }
    s += x + t;
    t += y + s;
  }
  a = s;
  b = t;
}

uint32_t WalState::find(uint32_t page, uint32_t mark) const {
  const uint32_t* last = newest.find(page);
  uint32_t frame = last ? *last : 0;
  while (frame > mark) frame = frames[frame - 1].previous;
  return frame;
}

bool WalState::add(uint32_t page) {
  const uint32_t* last = newest.find(page);
  if (!frames.push_back(Frame{page, last ? *last : 0})) [[unlikely]] return false;
  if (newest.put(page, static_cast<uint32_t>(frames.count()))) return true;
  (void)frames.remove_at(frames.count() - 1);
  return false;
}

void WalState::drop_behind(uint32_t frame) {
  while (frames.count() > frame) {
    const Frame last = frames[frames.count() - 1];
    if (last.previous) (void)newest.put(last.page, last.previous);   // (the key is there, so nothing is allocated)
    else (void)newest.remove(last.page);
    (void)frames.remove_at(frames.count() - 1);
  }
}

void WalState::reset_frames() {
  frames.clear();
  newest.clear();
  committed = 0;
  backfilled = 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The registry

bool FileRegistry::open(filesystem::IFileSystem* files, StringView given, bool create, SharedPointer<SharedFile>* out, Fault& fault) {
  String clean(allocator_);   // (one file has to have one name)
  if (files && !normalize_path(given, &clean)) [[unlikely]] return false;
  const StringView path = clean.view();
  kernel::ScopedMutex lock(mutex_);
  for (SharedPointer<SharedFile>& file : files_)
    if (files && file->files == files && file->path.equals(path)) {   // (one in memory belongs to one connection)
      *out = file;
      ++file->connections;
      return true;
    }
  SharedPointer<SharedFile> made = SharedPointer<SharedFile>::make(allocator_, allocator_, files);
  if (!made || !made->path.assign(path)) [[unlikely]] return false;
  if (!made->open(create, fault)) return false;
  if (!files_.push_back(made)) [[unlikely]] return false;
  made->connections = 1;
  *out = made;
  return true;
}

void FileRegistry::close(SharedPointer<SharedFile>& file) {
  if (!file) return;
  kernel::ScopedMutex lock(mutex_);
  if (--file->connections == 0)
    for (uint64_t i = 0; i < files_.count(); ++i)
      if (files_[i] == file) {
        (void)files_.remove_at(i);
        break;
      }
  file.reset();
}

bool normalize_path(StringView path, String* out) {
  out->clear();
  StringView part;
  while (path.next_token('/', &part)) {
    if (part.empty() || part.equals(".")) continue;
    if (!out->push_back('/') || !out->append(part)) [[unlikely]] return false;
  }
  return !out->empty() || out->push_back('/');
}

uint64_t random_number() {
  static uint64_t state = 0;
  const uint64_t step = __atomic_add_fetch(&state, 0x9E3779B97F4A7C15ull, __ATOMIC_RELAXED);
  return mix_hash(step ^ mix_hash(hardware::read_tsc() ^ (filesystem::unix_time_now() << 32)));
}

}  // namespace database::sqlite
