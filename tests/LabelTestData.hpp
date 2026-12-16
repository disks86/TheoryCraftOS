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
#pragma once

// Drug labels like openFDA's files have them, all made up, and a pretended server with them.
#include <string>
#include <vector>
#include "Knowledge/LabelDownload.hpp"
#include "MapTestData.hpp"
#include "Media/Zip.hpp"

namespace label_test {

inline std::string id_of(uint32_t n) {
  char text[40];
  snprintf(text, sizeof(text), "%08x-1111-2222-3333-444455556666", n);
  return text;
}

// What is special about single labels is what the tests look for.
inline std::string record(uint32_t n) {
  static const char* const kNames[] = {"CALMOL", "Brisk Relief", "Nordin Tablets", "Solvex"};
  static const char* const kSubstances[] = {"CALMOXIN", "BRISKAMINE HYDROCHLORIDE", "NORDINE", "ZINC SOLVATE"};
  const uint32_t k = n % 4;
  std::string r = "    {\n      \"spl_product_data_elements\": [\n        \"Herbal Number " + std::to_string(n) + " Herbal Number " + std::to_string(n) + " SUGAR WATER\"\n      ],\n";
  r += "      \"indications_and_usage\": [\n        \"1 INDICATIONS AND USAGE This medicine number " + std::to_string(n) + " is for: \\u2022 pain <3 days \\u2022 fever & chills\"\n      ],\n";
  r += "      \"warnings\": [\n        \"Warnings For external use only. Do not use Do not use on broken skin. Stop use and ask a doctor if a rash appears. Keep out of reach of children. If swallowed, call a \\\"poison\\\" line.\"\n      ],\n";
  r += "      \"do_not_use\": [\n        \"Do not use Do not use on broken skin.\"\n      ],\n      \"stop_use\": [\n        \"Stop use and ask a doctor if a rash appears.\"\n      ],\n";
  r += "      \"keep_out_of_reach_of_children\": [\n        \"Keep out of reach of children. If swallowed, call a \\\"poison\\\" line.\"\n      ],\n";
  r += "      \"clinical_pharmacology\": [\n        \"12 CLINICAL PHARMACOLOGY 12.1 Mechanism of Action It calms the zorbine receptor. 12.2 Elimination Half is gone in (12.1) hours.\"\n      ],\n";
  r += "      \"mechanism_of_action\": [\n        \"12.1 Mechanism of Action It calms the zorbine receptor.\"\n      ],\n";
  r += "      \"dosage_and_administration\": [\n        \"2 DOSAGE AND ADMINISTRATION One tablet a day. 2.1 Children Half a tablet.\"\n      ],\n";
  r += "      \"dosage_and_administration_table\": [\n        \"<table width=\\\"100%\\\"><caption>Doses</caption><col width=\\\"50%\\\"/><tbody><tr><td colspan=\\\"2\\\" styleCode=\\\"x\\\"><paragraph><content styleCode=\\\"bold\\\">Age</content> &lt; 12</paragraph></td></tr>"
       "<tr><td/><td onclick=\\\"bad()\\\"><script>alert(1)</script>10 mg<sup>2</sup></td></tr></tbody></table>\"\n      ],\n";
  if (n == 5) r += "      \"new_section_of_theirs\": [\n        \"Something nobody knows.\"\n      ],\n";
  r += "      \"set_id\": \"" + id_of(n) + "\",\n      \"id\": \"x\",\n      \"effective_time\": \"20250815\",\n      \"version\": \"" + std::to_string(1 + n % 9) + "\",\n      \"openfda\": {";
  if (n % 5 != 4)      // (the others are not in the directory)
    r += std::string("\n        \"brand_name\": [\n          \"") + kNames[k] + "\"\n        ],\n        \"generic_name\": [\n          \"" + kSubstances[k] + "\"\n        ],\n        \"manufacturer_name\": [\n          \"Maker " +
         std::to_string(n % 7) + ", Inc.\"\n        ],\n        \"product_type\": [\n          \"HUMAN OTC DRUG\"\n        ],\n        \"is_original_packager\": [\n          true\n        ],\n        \"product_ndc\": [\n          \"11-" + std::to_string(n) + "\"\n        ]\n      ";
  return r + "}\n    }";
}

inline std::string file(const std::string& date, uint32_t first, uint32_t count, uint32_t total, uint32_t limit = 0) {
  std::string text = "{\n  \"meta\": {\n    \"disclaimer\": \"Do not rely on {this} [at] all: \\\"results\\\".\",\n    \"last_updated\": \"" + date + "\",\n    \"results\": {\n      \"skip\": " + std::to_string(first) + ",\n      \"limit\": " +
                     std::to_string(limit ? limit : count) + ",\n      \"total\": " + std::to_string(total) + "\n    }\n  },\n  \"results\": [\n";
  for (uint32_t i = 0; i < count; ++i) text += (i ? ",\n" : "") + record(first + i);
  return text + "\n  ]\n}";
}

inline std::string zipped(allocators::IAllocator& a, const std::string& text) {
  ByteBuffer out(a);
  media::ZipWriter zip(a, &out);
  if (!zip.add("drug-label.json", ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size())) || !zip.finish()) return {};
  return std::string(reinterpret_cast<const char*>(out.view().data()), out.size());
}

inline std::string url_of(uint32_t part) { return "https://download.open.fda.gov/drug/label/drug-label-000" + std::to_string(part + 1) + ".json.zip"; }

// A set of `parts` files with `each` labels, and the list that says so.
inline void publish(allocators::IAllocator& a, map_test::Server& server, const std::string& date, uint32_t parts, uint32_t each) {
  std::string list = "{\"meta\":{},\"results\":{\"drug\":{\"event\":{\"partitions\":[]},\"label\":{\"total_records\":" + std::to_string(parts * each) + ",\"export_date\":\"" + date + "\",\"partitions\":[";
  for (uint32_t p = 0; p < parts; ++p) {
    server.files[url_of(p)] = zipped(a, file(date, p * each, each, parts * each));
    list += std::string(p ? "," : "") + "{\"display_name\":\"x\",\"file\":\"" + url_of(p) + "\",\"size_mb\":\"0.01\",\"records\":" + std::to_string(each) + "}";
  }
  server.files[knowledge::kLabelListUrl] = list + "]}}}}";
}

}  // namespace label_test
