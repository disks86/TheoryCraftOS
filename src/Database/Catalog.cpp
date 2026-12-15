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

#include "Database/Catalog.hpp"

namespace database {

namespace {
struct KindName {
  const char* one;
  const char* many;
};
constexpr KindName kNames[] = {
    {"Database", "Databases"}, {"Schema", "Schemas"},         {"Table", "Tables"},       {"View", "Views"},   {"Materialized View", "Materialized Views"}, {"Sequence", "Sequences"},
    {"Function", "Functions"}, {"Procedure", "Procedures"},   {"Trigger", "Triggers"},   {"Event", "Events"}, {"Type", "Types"},                           {"Column", "Columns"},
    {"Key", "Keys"},           {"Foreign Key", "Foreign Keys"}, {"Index", "Indexes"},    {"Collection", "Collections"}, {"Key", "Keys"},
};
static_assert(sizeof kNames / sizeof kNames[0] == kDbObjectKindCount, "a name for every kind");
}  // namespace

const char* db_object_kind_name(DbObjectKind kind) { return static_cast<uint32_t>(kind) < kDbObjectKindCount ? kNames[static_cast<uint32_t>(kind)].one : ""; }
const char* db_object_kind_plural(DbObjectKind kind) { return static_cast<uint32_t>(kind) < kDbObjectKindCount ? kNames[static_cast<uint32_t>(kind)].many : ""; }

}  // namespace database
