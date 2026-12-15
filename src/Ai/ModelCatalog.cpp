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

#include "Ai/ModelCatalog.hpp"

namespace ai {

namespace {

constexpr bool kTools = true, kThinks = true, kExperts = true, kPictures = true, kSounds = true;

constexpr CatalogModel kModels[] = {
    {"hf.co/ggml-org/SmolVLM-256M-Instruct-GGUF:Q8_0", "SmolVLM 256M", "The smallest model that can look at pictures: says in a few words what is on them.", "llama", "256M", 278824384, false, false, false, kPictures},
    {"gemma3:270m", "Gemma 3 270M", "Google's tiniest model: answers at once on any computer, for very simple questions.", "gemma3", "270M", 291545472},
    {"qwen3:0.6b", "Qwen3 0.6B", "Very small and quick, yet it can think and use tools. Good for trying things out.", "qwen3", "0.6B", 522640096, kTools, kThinks},
    {"gemma3:1b", "Gemma 3 1B", "A small model from Google that writes well in many languages.", "gemma3", "1B", 806058400},
    {"qwen2.5-coder:1.5b", "Qwen2.5 Coder 1.5B", "A small helper for programming: explains and completes code.", "qwen2", "1.5B", 986048576, kTools},
    {"llama3.2:1b", "Llama 3.2 1B", "Meta's small model for summaries and short answers.", "llama", "1.2B", 1321082688, kTools},
    {"qwen3:1.7b", "Qwen3 1.7B", "A good first choice for older computers: thinks and uses tools.", "qwen3", "1.7B", 1359279776, kTools, kThinks},
    {"granite3.3:2b", "Granite 3.3 2B", "IBM's small model for office work: summaries, questions about texts, sorting.", "granite", "2.5B", 1545303328, kTools, kThinks},
    {"smollm2:1.7b", "SmolLM2 1.7B", "A compact, fully open model from Hugging Face for everyday questions.", "llama", "1.7B", 1820414656, kTools},
    {"llama3.2:3b", "Llama 3.2 3B", "Meta's all-round model for computers with little memory.", "llama", "3.2B", 2019377376, kTools},
    {"granite3.1-moe:3b", "Granite 3.1 MoE 3B", "IBM's mixture of experts: very fast without a graphics card.", "granitemoe", "3.3B", 2035174048, kTools, false, kExperts},
    {"phi3.5:3.8b", "Phi-3.5 Mini", "Microsoft's small model, strong in reasoning over long texts.", "phi3", "3.8B", 2176177152},
    {"hf.co/ggml-org/ultravox-v0_5-llama-3_2-1b-GGUF:Q4_K_M", "Ultravox 1B", "Listens to recordings: answers what is said in them, or writes it down.", "llama", "1.2B", 2178818080, false, false, false, false, kSounds},
    {"phi4-mini:3.8b", "Phi-4 Mini", "Microsoft's newer small model: good at mathematics and in many languages.", "phi3", "3.8B", 2491874624, kTools},
    {"qwen3:4b", "Qwen3 4B", "The best balance for most computers: thinks, uses tools, knows many languages.", "qwen3", "4B", 2497280480, kTools, kThinks},
    {"gemma3:4b", "Gemma 3 4B", "Google's model for conversation and writing in more than 140 languages. It looks at pictures too.", "gemma3", "4B", 3350263392, false, false, false, kPictures},
    {"hf.co/allenai/OLMoE-1B-7B-0924-Instruct-GGUF:Q4_K_M", "OLMoE 7B", "A fully open mixture of experts from Ai2: the speed of a small model with the knowledge of a larger one.", "olmoe", "6.9B",
     4213512672, false, false, kExperts},
    {"mistral:7b", "Mistral 7B", "The well-known all-round model from Mistral AI.", "llama", "7.2B", 4372811712, kTools},
    {"qwen2.5-coder:7b", "Qwen2.5 Coder 7B", "A capable programming helper: writes, repairs and explains code.", "qwen2", "7.6B", 4683074048, kTools},
    {"llama3.1:8b", "Llama 3.1 8B", "Meta's popular all-round model, with a long memory for conversations.", "llama", "8B", 4920738944, kTools},
    {"deepseek-r1:8b", "DeepSeek R1 8B", "Thinks problems through step by step: mathematics, logic and science.", "qwen3", "8.2B", 5225373760, false, kThinks},
    {"qwen3:8b", "Qwen3 8B", "Clearly smarter than the smaller ones, if the computer has 8 GB of memory to spare.", "qwen3", "8.2B", 5225374496, kTools, kThinks},
    {"mistral-nemo:12b", "Mistral NeMo 12B", "Mistral AI and NVIDIA's model for long documents and many languages.", "llama", "12.2B", 7071700672, kTools},
    {"phi4:14b", "Phi-4 14B", "Microsoft's strong model for reasoning and mathematics.", "phi3", "14.7B", 9053114464},
    {"mistral-small:24b", "Mistral Small 24B", "A large all-round model for computers with 24 GB of memory or more.", "llama", "23.6B", 14333908384, kTools},
    {"qwen3:30b", "Qwen3 30B", "A large mixture of experts: close to the best open models, and fast for its size.", "qwen3moe", "30.5B", 18556685856, kTools, kThinks, kExperts},
    {"qwen3-coder:30b", "Qwen3 Coder 30B", "A large mixture of experts for programming with tools.", "qwen3moe", "30.5B", 18556688736, kTools, false, kExperts},
};

constexpr char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

bool contains(StringView text, StringView word) {
  for (uint64_t at = 0; word.size() <= text.size() && at <= text.size() - word.size(); ++at) {
    uint64_t same = 0;
    while (same < word.size() && lower(text[at + same]) == lower(word[same])) ++same;
    if (same == word.size()) return true;
  }
  return false;
}

bool has_word(const CatalogModel& m, StringView word) {
  return contains(m.name, word) || contains(m.title, word) || contains(m.description, word) || contains(m.family, word) || contains(m.parameters, word) ||
         (m.tools && contains("tools", word)) || (m.thinking && contains("thinking", word)) || (m.experts && contains("mixture of experts", word)) ||
         (m.pictures && contains("pictures images vision", word)) || (m.sounds && contains("sounds audio speech", word));
}

}  // namespace

ArrayView<const CatalogModel> model_catalog() { return ArrayView<const CatalogModel>(kModels); }

bool search_models(StringView text, List<const CatalogModel*>* out) {
  out->clear();
  for (const CatalogModel& m : kModels) {
    bool all = true;
    StringView rest = text;
    for (StringView word; all && rest.next_token(' ', &word);) all = word.trimmed().empty() || has_word(m, word.trimmed());
    if (all && !out->push_back(&m)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace ai
