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

#include "Proofing/ProofingService.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Proofing/English/EnglishUsWords.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace proofing {

namespace {
ProofingService* g_service = nullptr;
}  // namespace

ProofingService* service() { return __atomic_load_n(&g_service, __ATOMIC_ACQUIRE); }
void set_service(ProofingService* service) { __atomic_store_n(&g_service, service, __ATOMIC_RELEASE); }

ProofingService::ProofingService(allocators::IAllocator& allocator)
    : allocator_(allocator),
      user_(allocator),
      english_speller_(allocator, english_words_, &user_),
      english_grammar_(allocator, &english_words_),
      english_(english_speller_, english_grammar_) {}

Status ProofingService::start() { return english_words_.open(english::us_word_graph()); }

const Proofreader* ProofingService::proofreader(StringView language) const {
  return started() && language_matches(english_.language(), language) ? &english_ : nullptr;
}

uint32_t ProofingService::word_count(StringView language) const { return proofreader(language) ? english_words_.word_count() : 0; }

Status ProofingService::load_user_dictionary(filesystem::IFileSystem& files) {
  UniquePointer<filesystem::IFile> file;
  if (files.open_file(StringView(filesystem::layout::kUserDictionary), filesystem::OpenMode::Read, &file) != filesystem::Status::Ok || !file)
    return Status::NotFound;
  const uint64_t size = file->size();
  if (size > kMaxUserDictionaryBytes) [[unlikely]] return Status::TooLong;
  ByteBuffer bytes(allocator_);
  if (size != 0) {
    if (!bytes.put_zeros(size)) [[unlikely]] return Status::OutOfMemory;
    uint64_t got = 0;
    if (file->read(0, bytes.writable_view(), &got) != filesystem::Status::Ok || got != size) [[unlikely]] return Status::InvalidData;
  }
  return user_.load(StringView(bytes.view()));
}

Status ProofingService::save_user_dictionary(filesystem::IFileSystem& files) const {
  String text(allocator_);
  if (!user_.save(&text)) [[unlikely]] return Status::OutOfMemory;
  const char* const folders[] = {filesystem::layout::kAppStore, filesystem::layout::kProofingFolder};
  for (const char* folder : folders) {
    const filesystem::Status made = files.create_directory(StringView(folder));
    if (made != filesystem::Status::Ok && made != filesystem::Status::AlreadyExists) [[unlikely]] return Status::InvalidData;
  }
  UniquePointer<filesystem::IFile> file;
  if (files.open_file(StringView(filesystem::layout::kUserDictionary), filesystem::OpenMode::CreateTruncate, &file) != filesystem::Status::Ok || !file)
      [[unlikely]]
    return Status::InvalidData;
  uint64_t put = 0;
  const ConstByteView bytes = text.view().bytes();
  if ((!bytes.empty() && (file->write(0, bytes, &put) != filesystem::Status::Ok || put != bytes.size())) || file->flush() != filesystem::Status::Ok) [[unlikely]]
    return Status::InvalidData;
  return files.flush() == filesystem::Status::Ok ? Status::Ok : Status::InvalidData;
}

Status ProofingService::add_word(StringView word, filesystem::IFileSystem* files) {
  const Status added = user_.add(word);
  if (added != Status::Ok || !files) return added;
  return save_user_dictionary(*files);
}

Status ProofingService::remove_word(StringView word, filesystem::IFileSystem* files) {
  const Status removed = user_.remove(word);
  if (removed != Status::Ok || !files) return removed;
  return save_user_dictionary(*files);
}

}  // namespace proofing
