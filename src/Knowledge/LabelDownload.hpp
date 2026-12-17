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

// Fetches the drug labels of openFDA and makes a library of them (LabelLibrary.hpp). They come in some fourteen files, which are kept one behind the other in the
// library's .part file until all are there: the record says which ones were checked already, so that a download that stopped, also in the middle of a file, goes on
// where it was. All files have to be of the same day. When openFDA has published newer ones meanwhile, it begins anew with those.
#pragma once
#include "Knowledge/KnowledgeCatalog.hpp"
#include "Knowledge/KnowledgeDownload.hpp"
#include "Knowledge/KnowledgeStore.hpp"

namespace knowledge {

// What openFDA has (https://open.fda.gov/data/downloads/).
inline constexpr const char* kLabelListUrl = "https://api.fda.gov/download.json";
inline constexpr uint64_t kMaxLabelListBytes = 16u << 20;
inline constexpr StringView kLabelOffer = "openfda_en_drug-labels";

struct LabelList {
  explicit LabelList(allocators::IAllocator& a) : date(a), urls(a) {}
  String date;                // "2026-12-16"
  List<String> urls;
  uint64_t bytes = 0;         // of all files, about
};
// False if the text is not such a list or memory ran out.
[[nodiscard]] bool parse_label_list(StringView json, LabelList* out);
// The same without what else is on openFDA's list: to be kept.
[[nodiscard]] bool write_label_list(const LabelList& list, String* out);
// What there is to get, for the catalog. With a list from openFDA it is of that day, with `list` null of the day this was written. Appends to *out, or replaces
// the one that is there.
[[nodiscard]] bool add_label_offer(allocators::IAllocator& allocator, const LabelList* list, BookOffers* out);

class LabelDownload {
 public:
  LabelDownload(KnowledgeStore& store, INetwork& network, uint32_t retries = 5) : store_(store), network_(network), retries_(retries), web_(store, network, retries), detail_(store.allocator()) {}

  // As KnowledgeDownload::run.
  [[nodiscard]] Result run(KnowledgeRecord* record, Progress* progress);
  void on_renamed(void (*renamed)(void* context, StringView file), void* context) { renamed_ = renamed, renamed_context_ = context; }
  StringView detail() const { return detail_.empty() ? web_.detail() : detail_.view(); }

 private:
  enum class Check : uint8_t { Good, Damaged, OtherSet };
  Result collect(KnowledgeRecord* record, Reporter& report, bool* changed);
  Result fetch_part(KnowledgeRecord* record, StringView url, uint64_t start, Reporter& report);
  Result check_part(const KnowledgeRecord& record, uint64_t start, uint64_t end, Reporter& report, Check* check);
  Result cut_to(const KnowledgeRecord& record, uint64_t size);
  Result make(KnowledgeRecord* record, Reporter& report);
  Result seal(KnowledgeRecord* record, uint64_t done, uint64_t total, Reporter& report);

  KnowledgeStore& store_;
  INetwork& network_;
  uint32_t retries_;
  KnowledgeDownload web_;
  String detail_;
  void (*renamed_)(void* context, StringView file) = nullptr;
  void* renamed_context_ = nullptr;
};

}  // namespace knowledge
