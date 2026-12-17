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

// Fetches libraries into the store. Takes as long as it takes: on a thread of its own. A download that stops (cancelled, network gone, power cut) leaves what it
// has, and the next run() of the same record goes on from there. A connection that breaks is taken up again a few times before giving up. The size and the
// checksum are asked for first, and the archive is checked against them. When the server has a newer version instead of the one that was asked for, that one is
// fetched.
#pragma once
#include "Knowledge/KnowledgeCatalog.hpp"
#include "Knowledge/KnowledgeStore.hpp"
#include "Maps/MapNetwork.hpp"

namespace knowledge {

using INetwork = maps::IMapNetwork;

class KnowledgeDownload {
 public:
  KnowledgeDownload(KnowledgeStore& store, INetwork& network, uint32_t retries = 5) : store_(store), network_(network), retries_(retries), detail_(store.allocator()) {}

  // `record` says what: the file's name, the title and the address. The name, version and address change when a newer version is there instead. `progress` may
  // be null.
  [[nodiscard]] Result run(KnowledgeRecord* record, Progress* progress);
  // Told when run() changes the file's name, before anything is written under the new one.
  void on_renamed(void (*renamed)(void* context, StringView file), void* context) { renamed_ = renamed, renamed_context_ = context; }
  // The newest version of an archive the Kiwix library has. NotThere if it has none.
  [[nodiscard]] Result newest(StringView id, BookOffer* out, Reporter& report);
  // A small answer, with a few tries.
  [[nodiscard]] Result fetch(StringView url, uint64_t limit, Reporter& report, String* body);
  // Waits before the next try. False if it was cancelled.
  bool pause(uint32_t attempt, Reporter& report);
  // After a failure: the technical reason (what the network said), or "".
  StringView detail() const { return detail_; }

 private:
  Result describe(KnowledgeRecord* record, Reporter& report, uint64_t* have);
  Result hash_what_is_here(const KnowledgeRecord& record, uint64_t have, crypto::Hasher* hasher, Reporter& report);
  Result fetch_archive(KnowledgeRecord* record, Reporter& report);

  KnowledgeStore& store_;
  INetwork& network_;
  uint32_t retries_;
  String detail_;
  void (*renamed_)(void* context, StringView file) = nullptr;
  void* renamed_context_ = nullptr;
};

}  // namespace knowledge
