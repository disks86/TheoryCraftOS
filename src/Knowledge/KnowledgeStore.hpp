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

// Where the libraries are kept: /AppStore/KnowledgeBase (docs/FileSystemLayout.md). A library is <file>.zim, or <file>.zimaa, .zimab, ... where the disk's file
// system cannot hold so large a file (the way Kiwix splits them), with <file>.json beside it that says what it is (KnowledgeRecord). While it is being downloaded
// its files end in .part (.partaa, ...): the .json is there from the beginning, so that a download that stopped can go on later. An archive the user put there
// without a description is a library as well.
//
// What the files say is checked like anything from outside. The functions may be called from several threads, but only one at a time may download or import.
#pragma once
#include <stdint.h>
#include "Ai/ModelStore.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Knowledge/Book.hpp"
#include "Maps/MapStore.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace knowledge {

// How far a download is, shared with the thread that shows it, and the clock: the assistant's, as for the maps.
using Progress = ai::ModelProgress;
using Phase = ai::ModelPhase;
using Reporter = ai::ProgressReporter;
using Clock = ai::ModelClock;

// What stopped a download or an import, or Ok. result_text() says it to the user.
enum class Result : uint8_t {
  Ok,
  Cancelled,
  NoConnection,
  NotThere,          // the server does not have it (any more)
  ServerError,       // its answer makes no sense, or it says it has trouble
  NotAnArchive,
  Unsupported,       // an archive this system cannot read
  NotEnoughSpace,    // found out before it began
  DiskFull,
  FileError,
  Damaged,           // the checksum is wrong, or the file makes no sense
  AlreadyThere,
  OutOfMemory,
};
// Plain words: what happened and what to do about it.
StringView result_text(Result result);
Result file_result(filesystem::Status status);
Result archive_result(ZimResult result);

struct KnowledgeRecord {
  explicit KnowledgeRecord(allocators::IAllocator& a) : file(a), title(a), description(a), group(a), offer(a), version(a), language(a), url(a), digest(a), part_ends(a) {}
  String file;                 // its name without the ending: "nhs.uk_en_medicines_2025-12"
  String title, description;
  String group;                // BookOffer::group; "" for a file of the user's
  String offer;                // BookOffer::id; "" as well
  String version, language;
  String url, digest;          // where it is from; "sha256:..." if the server says
  uint64_t bytes = 0;          // of the whole archive; 0: not known
  uint64_t part_bytes = 0;     // how large its files are (the last one may be smaller); 0: it is in one
  // For what is downloaded in several pieces and made into a library then (LabelDownload): how many there are (0: not known), and where in the .part file the ones
  // end that are here and were checked.
  uint32_t part_count = 0;
  List<uint64_t> part_ends;
  // Found out, not written down.
  bool finished = false;
  bool broken = false;         // it is all there but cannot be read: it can only be deleted
  uint64_t have = 0;           // bytes that are here
};
using KnowledgeRecords = List<UniquePointer<KnowledgeRecord>>;
[[nodiscard]] bool copy_record(const KnowledgeRecord& from, KnowledgeRecord* to);
[[nodiscard]] bool write_record(const KnowledgeRecord& record, String* out);
// False if the text is not a description or memory ran out; `file` is the name it was found under.
[[nodiscard]] bool parse_record(StringView text, StringView file, KnowledgeRecord* out);

class KnowledgeStore {
 public:
  static constexpr uint64_t kPartBytes = uint64_t{2} << 30;
  // Whether the files of an archive are meant, or those of one that is not complete yet. Made, Runs and Index: an archive that is being made here, and what is
  // needed only for that.
  enum class State : uint8_t { Finished, Unfinished, Made, Runs, Index };

  // `part_bytes`: how large the files of a split archive are.
  KnowledgeStore(allocators::IAllocator& allocator, filesystem::IFileSystem& files, const Clock& clock = {}, uint64_t part_bytes = kPartBytes)
      : allocator_(allocator), files_(files), clock_(clock), part_bytes_(part_bytes) {}
  allocators::IAllocator& allocator() const { return allocator_; }
  filesystem::IFileSystem& files() const { return files_; }
  const Clock& clock() const { return clock_; }

  // Everything that is here, finished or not, in the order of their titles.
  [[nodiscard]] bool list(KnowledgeRecords* out) const;
  // How many bytes are here; 0: there is none.
  uint64_t size_of(StringView file, State state) const;
  // All its files as one.
  [[nodiscard]] filesystem::Status open_source(StringView file, State state, UniquePointer<media::IByteSource>* out) const;
  [[nodiscard]] ZimResult open_book(StringView file, SharedPointer<Book>* out) const;
  [[nodiscard]] bool save(const KnowledgeRecord& record);
  // Turns the .part files (or the ones that were made) into the library, once they were seen to be an archive.
  [[nodiscard]] Result finish(const KnowledgeRecord& record, State from = State::Unfinished);
  // Removes the files of an archive that have this state. False if the disk refused.
  [[nodiscard]] bool discard(StringView file, State state) { return remove_files(file, state); }
  // Writes over the beginning of an archive's first file.
  [[nodiscard]] filesystem::Status write_start(StringView file, State state, ConstByteView bytes);
  // finish() of a split archive that was interrupted leaves some of its files with the names of the finished one: they get their old names again.
  [[nodiscard]] filesystem::Status undo_finish(StringView file);
  // False while it is open somewhere, or if the disk refused.
  bool remove(StringView file);
  // How an archive of this size (0: not known) has to be split on this disk; 0: not at all.
  uint64_t parts_for(uint64_t size) const;
  // Whether there is room for `bytes` more.
  [[nodiscard]] Result room_for(uint64_t bytes) const;
  // Copies an archive of the user's (.zim, or the first of its parts). `record` is filled in.
  [[nodiscard]] Result import_file(StringView path, KnowledgeRecord* record, Progress* progress);

 private:
  friend class ArchiveAppender;
  // The path of file number `part`, or of the only one (kWhole). False if the name is no good or memory ran out.
  static constexpr uint32_t kWhole = 0xFFFFFFFFu, kMaxParts = 26 * 26;
  [[nodiscard]] bool path_of(StringView file, State state, uint32_t part, String* out) const;
  [[nodiscard]] bool record_path(StringView file, String* out) const;
  uint64_t file_size(StringView path) const;
  bool remove_file(StringView path) const;
  // Removes every file of an archive that has this state, whole or split, also when some are missing in between.
  [[nodiscard]] bool remove_files(StringView file, State state) const;
  // The number of the last file of a split archive, plus one; 0: there is none.
  uint32_t parts_end(StringView file, State state) const;

  allocators::IAllocator& allocator_;
  filesystem::IFileSystem& files_;
  Clock clock_;
  const uint64_t part_bytes_;
};

// Appends to the files of an unfinished archive, starting a new one whenever one is full.
class ArchiveAppender {
 public:
  explicit ArchiveAppender(KnowledgeStore& store) : store_(store), name_(store.allocator()), file_(store.allocator()) {}
  // The first `keep` bytes stay.
  [[nodiscard]] filesystem::Status open(const KnowledgeRecord& record, uint64_t keep) { return open(record.file, KnowledgeStore::State::Unfinished, record.part_bytes, keep); }
  [[nodiscard]] filesystem::Status open(StringView file, KnowledgeStore::State state, uint64_t part_bytes, uint64_t keep);
  [[nodiscard]] filesystem::Status append(ConstByteView bytes);
  [[nodiscard]] filesystem::Status flush() { return file_.flush(); }
  uint64_t size() const { return part_ * part_bytes_ + file_.size(); }

 private:
  filesystem::Status open_part(uint64_t keep);
  KnowledgeStore& store_;
  String name_;
  KnowledgeStore::State state_ = KnowledgeStore::State::Unfinished;
  maps::FileAppender file_;
  uint64_t part_bytes_ = 0, part_ = 0;
};

}  // namespace knowledge
