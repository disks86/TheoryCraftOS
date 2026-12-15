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

#include "Spreadsheet/Functions.hpp"
#include "Spreadsheet/Formula.hpp"

namespace spreadsheet {

namespace {
// In alphabetical order. The columns are those of FunctionEntry (Evaluator.hpp).
constexpr FunctionEntry kTable[] = {
    {"ABS", 1, 1, "V", 0, fn_numeric},
    {"ACOS", 1, 1, "V", 1, fn_numeric},
    {"ACOSH", 1, 1, "V", 2, fn_numeric},
    {"ADDRESS", 2, 5, "V*V", 0, fn_address},
    {"AND", 1, 255, "*R", 0, fn_logic},
    {"AREAS", 1, 1, "R", 0, fn_areas},
    {"ASIN", 1, 1, "V", 3, fn_numeric},
    {"ASINH", 1, 1, "V", 4, fn_numeric},
    {"ATAN", 1, 1, "V", 5, fn_numeric},
    {"ATAN2", 2, 2, "VV", 0, fn_two_numbers},
    {"ATANH", 1, 1, "V", 6, fn_numeric},
    {"AVEDEV", 1, 255, "*R", 8, fn_sample},
    {"AVERAGE", 0, 255, "*R", 2, fn_totals},
    {"AVERAGEA", 1, 255, "*R", 0, fn_totals_a},
    {"AVERAGEIF", 2, 3, "RVR", 1, fn_sumif},
    {"AVERAGEIFS", 3, 255, "R*RV", 1, fn_sumifs},
    {"CEILING", 2, 2, "VV", 0, fn_multiple},
    {"CEILING.MATH", 1, 3, "VVV", 2, fn_multiple},
    {"CEILING.PRECISE", 1, 2, "VV", 2, fn_multiple},
    {"CHAR", 1, 1, "V", 0, fn_char},
    {"CHOOSE", 2, 255, "V*L", 0, fn_choose},
    {"CLEAN", 1, 1, "V", 4, fn_change_text},
    {"CODE", 1, 1, "V", 0, fn_code},
    {"COLUMN", 0, 1, "R", 1, fn_row_column},
    {"COLUMNS", 1, 1, "R", 1, fn_rows_columns},
    {"COMBIN", 2, 2, "VV", 1, fn_two_numbers},
    {"COMBINA", 2, 2, "VV", 2, fn_two_numbers},
    {"CONCAT", 1, 255, "*R", 0, fn_concat},
    {"CONCATENATE", 1, 255, "*V", 0, fn_concat},
    {"CORREL", 2, 2, "AA", 0, fn_pairs},
    {"COS", 1, 1, "V", 7, fn_numeric},
    {"COSH", 1, 1, "V", 8, fn_numeric},
    {"COUNT", 0, 255, "*R", 1, fn_totals},
    {"COUNTA", 0, 255, "*R", 0, fn_counta},
    {"COUNTBLANK", 1, 1, "R", 0, fn_countblank},
    {"COUNTIF", 2, 2, "RV", 2, fn_sumif},
    {"COUNTIFS", 2, 254, "*RV", 4, fn_sumifs},
    {"COVAR", 2, 2, "AA", 1, fn_pairs},
    {"COVARIANCE.P", 2, 2, "AA", 1, fn_pairs},
    {"COVARIANCE.S", 2, 2, "AA", 2, fn_pairs},
    {"CUMIPMT", 6, 6, "*V", 0, fn_cumulative},
    {"CUMPRINC", 6, 6, "*V", 1, fn_cumulative},
    {"DATE", 3, 3, "VVV", 0, fn_date},
    {"DATEDIF", 3, 3, "VVV", 0, fn_datedif},
    {"DATEVALUE", 1, 1, "V", 0, fn_datevalue},
    {"DAY", 1, 1, "V", 2, fn_date_part},
    {"DAYS", 2, 2, "VV", 0, fn_days},
    {"DAYS360", 2, 3, "VVV", 0, fn_days360},
    {"DB", 4, 5, "*V", 0, fn_declining},
    {"DDB", 4, 5, "*V", 1, fn_declining},
    {"DEGREES", 1, 1, "V", 9, fn_numeric},
    {"DEVSQ", 1, 255, "*R", 9, fn_sample},
    {"DOLLAR", 1, 2, "VV", 1, fn_fixed},
    {"EDATE", 2, 2, "VV", 0, fn_months_later},
    {"EFFECT", 2, 2, "VV", 0, fn_interest},
    {"EOMONTH", 2, 2, "VV", 1, fn_months_later},
    {"ERROR.TYPE", 1, 1, "E", 0, fn_error_type},
    {"EVEN", 1, 1, "V", 10, fn_numeric},
    {"EXACT", 2, 2, "VV", 0, fn_exact},
    {"EXP", 1, 1, "V", 11, fn_numeric},
    {"FACT", 1, 1, "V", 12, fn_numeric},
    {"FACTDOUBLE", 1, 1, "V", 13, fn_numeric},
    {"FALSE", 0, 0, "V", 0, fn_constant},
    {"FIND", 2, 3, "VVV", 0, fn_find},
    {"FIXED", 1, 3, "VVV", 0, fn_fixed},
    {"FLOOR", 2, 2, "VV", 1, fn_multiple},
    {"FLOOR.MATH", 1, 3, "VVV", 3, fn_multiple},
    {"FLOOR.PRECISE", 1, 2, "VV", 3, fn_multiple},
    {"FORECAST", 3, 3, "VAA", 0, fn_forecast},
    {"FORECAST.LINEAR", 3, 3, "VAA", 0, fn_forecast},
    {"FREQUENCY", 2, 2, "AA", 0, fn_frequency},
    {"FV", 3, 5, "*V", 2, fn_annuity},
    {"FVSCHEDULE", 2, 2, "VR", 0, fn_fvschedule},
    {"GCD", 1, 255, "*R", 0, fn_divisors},
    {"GEOMEAN", 1, 255, "*R", 10, fn_sample},
    {"HARMEAN", 1, 255, "*R", 11, fn_sample},
    {"HLOOKUP", 3, 4, "VRVV", 1, fn_vlookup},
    {"HOUR", 1, 1, "V", 0, fn_time_part},
    {"HYPERLINK", 1, 2, "VV", 0, fn_hyperlink},
    {"IF", 2, 3, "VLL", 0, fn_if},
    {"IFERROR", 2, 2, "LL", 0, fn_if_error},
    {"IFNA", 2, 2, "LL", 1, fn_if_error},
    {"IFS", 2, 254, "*L", 0, fn_ifs},
    {"INDEX", 2, 4, "AVVV", 0, fn_index},
    {"INDIRECT", 1, 2, "VV", 0, fn_indirect},
    {"INT", 1, 1, "V", 14, fn_numeric},
    {"INTERCEPT", 2, 2, "AA", 6, fn_pairs},
    {"IPMT", 4, 6, "*V", 0, fn_payment_part},
    {"IRR", 1, 2, "RV", 0, fn_irr},
    {"ISBLANK", 1, 1, "E", 0, fn_is},
    {"ISERR", 1, 1, "E", 1, fn_is},
    {"ISERROR", 1, 1, "E", 2, fn_is},
    {"ISEVEN", 1, 1, "V", 3, fn_is},
    {"ISLOGICAL", 1, 1, "E", 4, fn_is},
    {"ISNA", 1, 1, "E", 5, fn_is},
    {"ISNONTEXT", 1, 1, "E", 6, fn_is},
    {"ISNUMBER", 1, 1, "E", 7, fn_is},
    {"ISO.CEILING", 1, 2, "VV", 2, fn_multiple},
    {"ISODD", 1, 1, "V", 8, fn_is},
    {"ISOWEEKNUM", 1, 1, "V", 1, fn_weeknum},
    {"ISPMT", 4, 4, "*V", 4, fn_interest},
    {"ISREF", 1, 1, "R", 0, fn_is_reference},
    {"ISTEXT", 1, 1, "E", 9, fn_is},
    {"KURT", 1, 255, "*R", 12, fn_sample},
    {"LARGE", 2, 2, "RV", 0, fn_nth},
    {"LCM", 1, 255, "*R", 1, fn_divisors},
    {"LEFT", 1, 2, "VV", 0, fn_left_right},
    {"LEN", 1, 1, "V", 0, fn_len},
    {"LN", 1, 1, "V", 15, fn_numeric},
    {"LOG", 1, 2, "VV", 0, fn_log},
    {"LOG10", 1, 1, "V", 16, fn_numeric},
    {"LOOKUP", 2, 3, "VAA", 0, fn_lookup},
    {"LOWER", 1, 1, "V", 2, fn_change_text},
    {"MATCH", 2, 3, "VRV", 0, fn_match},
    {"MAX", 0, 255, "*R", 4, fn_totals},
    {"MAXA", 1, 255, "*R", 1, fn_totals_a},
    {"MAXIFS", 3, 255, "R*RV", 2, fn_sumifs},
    {"MDETERM", 1, 1, "A", 0, fn_matrix},
    {"MEDIAN", 1, 255, "*R", 4, fn_sample},
    {"MID", 3, 3, "VVV", 0, fn_mid},
    {"MIN", 0, 255, "*R", 3, fn_totals},
    {"MINA", 1, 255, "*R", 2, fn_totals_a},
    {"MINIFS", 3, 255, "R*RV", 3, fn_sumifs},
    {"MINUTE", 1, 1, "V", 1, fn_time_part},
    {"MINVERSE", 1, 1, "A", 1, fn_matrix},
    {"MIRR", 3, 3, "RVV", 0, fn_mirr},
    {"MMULT", 2, 2, "AA", 0, fn_mmult},
    {"MOD", 2, 2, "VV", 3, fn_two_numbers},
    {"MODE", 1, 255, "*A", 5, fn_sample},
    {"MODE.SNGL", 1, 255, "*A", 5, fn_sample},
    {"MONTH", 1, 1, "V", 1, fn_date_part},
    {"MROUND", 2, 2, "VV", 4, fn_two_numbers},
    {"N", 1, 1, "R", 0, fn_n},
    {"NA", 0, 0, "V", 2, fn_constant},
    {"NETWORKDAYS", 2, 3, "VVR", 0, fn_networkdays},
    {"NETWORKDAYS.INTL", 2, 4, "VVVR", 1, fn_networkdays},
    {"NOMINAL", 2, 2, "VV", 1, fn_interest},
    {"NOT", 1, 1, "V", 0, fn_not},
    {"NOW", 0, 0, "V", 1, fn_now},
    {"NPER", 3, 5, "*V", 3, fn_annuity},
    {"NPV", 2, 255, "V*R", 0, fn_npv},
    {"NUMBERVALUE", 1, 3, "VVV", 0, fn_numbervalue},
    {"ODD", 1, 1, "V", 17, fn_numeric},
    {"OFFSET", 3, 5, "RVVVV", 0, fn_offset},
    {"OR", 1, 255, "*R", 1, fn_logic},
    {"PDURATION", 3, 3, "VVV", 3, fn_interest},
    {"PEARSON", 2, 2, "AA", 0, fn_pairs},
    {"PERCENTILE", 2, 2, "RV", 2, fn_nth},
    {"PERCENTILE.EXC", 2, 2, "RV", 3, fn_nth},
    {"PERCENTILE.INC", 2, 2, "RV", 2, fn_nth},
    {"PERCENTRANK", 2, 3, "RVV", 0, fn_percent_rank},
    {"PERCENTRANK.EXC", 2, 3, "RVV", 1, fn_percent_rank},
    {"PERCENTRANK.INC", 2, 3, "RVV", 0, fn_percent_rank},
    {"PERMUT", 2, 2, "VV", 5, fn_two_numbers},
    {"PERMUTATIONA", 2, 2, "VV", 6, fn_two_numbers},
    {"PI", 0, 0, "V", 3, fn_constant},
    {"PMT", 3, 5, "*V", 0, fn_annuity},
    {"POWER", 2, 2, "VV", 7, fn_two_numbers},
    {"PPMT", 4, 6, "*V", 1, fn_payment_part},
    {"PRODUCT", 0, 255, "*R", 5, fn_totals},
    {"PROPER", 1, 1, "V", 3, fn_change_text},
    {"PV", 3, 5, "*V", 1, fn_annuity},
    {"QUARTILE", 2, 2, "RV", 4, fn_nth},
    {"QUARTILE.EXC", 2, 2, "RV", 5, fn_nth},
    {"QUARTILE.INC", 2, 2, "RV", 4, fn_nth},
    {"QUOTIENT", 2, 2, "VV", 8, fn_two_numbers},
    {"RADIANS", 1, 1, "V", 18, fn_numeric},
    {"RAND", 0, 0, "V", 0, fn_random},
    {"RANDBETWEEN", 2, 2, "VV", 1, fn_random},
    {"RANK", 2, 3, "VRV", 0, fn_rank},
    {"RANK.AVG", 2, 3, "VRV", 1, fn_rank},
    {"RANK.EQ", 2, 3, "VRV", 0, fn_rank},
    {"RATE", 3, 6, "*V", 0, fn_rate},
    {"REPLACE", 4, 4, "*V", 0, fn_replace},
    {"REPT", 2, 2, "VV", 0, fn_rept},
    {"RIGHT", 1, 2, "VV", 1, fn_left_right},
    {"ROUND", 2, 2, "VV", 0, fn_round},
    {"ROUNDDOWN", 2, 2, "VV", 2, fn_round},
    {"ROUNDUP", 2, 2, "VV", 1, fn_round},
    {"ROW", 0, 1, "R", 0, fn_row_column},
    {"ROWS", 1, 1, "R", 0, fn_rows_columns},
    {"RRI", 3, 3, "VVV", 2, fn_interest},
    {"RSQ", 2, 2, "AA", 3, fn_pairs},
    {"SEARCH", 2, 3, "VVV", 1, fn_find},
    {"SECOND", 1, 1, "V", 2, fn_time_part},
    {"SIGN", 1, 1, "V", 19, fn_numeric},
    {"SIN", 1, 1, "V", 20, fn_numeric},
    {"SINH", 1, 1, "V", 21, fn_numeric},
    {"SKEW", 1, 255, "*R", 6, fn_sample},
    {"SKEW.P", 1, 255, "*R", 7, fn_sample},
    {"SLN", 3, 3, "VVV", 0, fn_depreciation},
    {"SLOPE", 2, 2, "AA", 5, fn_pairs},
    {"SMALL", 2, 2, "RV", 1, fn_nth},
    {"SQRT", 1, 1, "V", 22, fn_numeric},
    {"SQRTPI", 1, 1, "V", 23, fn_numeric},
    {"STANDARDIZE", 3, 3, "VVV", 0, fn_standardize},
    {"STDEV", 1, 255, "*R", 0, fn_sample},
    {"STDEV.P", 1, 255, "*R", 1, fn_sample},
    {"STDEV.S", 1, 255, "*R", 0, fn_sample},
    {"STDEVA", 1, 255, "*R", 3, fn_totals_a},
    {"STDEVP", 1, 255, "*R", 1, fn_sample},
    {"STDEVPA", 1, 255, "*R", 4, fn_totals_a},
    {"STEYX", 2, 2, "AA", 4, fn_pairs},
    {"SUBSTITUTE", 3, 4, "*V", 0, fn_substitute},
    {"SUBTOTAL", 2, 255, "V*R", 0, fn_subtotal},
    {"SUM", 0, 255, "*R", 0, fn_totals},
    {"SUMIF", 2, 3, "RVR", 0, fn_sumif},
    {"SUMIFS", 3, 255, "R*RV", 0, fn_sumifs},
    {"SUMPRODUCT", 1, 255, "*A", 0, fn_sumproduct},
    {"SUMSQ", 0, 255, "*R", 6, fn_totals},
    {"SUMX2MY2", 2, 2, "AA", 0, fn_paired_sums},
    {"SUMX2PY2", 2, 2, "AA", 1, fn_paired_sums},
    {"SUMXMY2", 2, 2, "AA", 2, fn_paired_sums},
    {"SWITCH", 3, 254, "*L", 0, fn_switch},
    {"SYD", 4, 4, "*V", 1, fn_depreciation},
    {"T", 1, 1, "R", 0, fn_t},
    {"TAN", 1, 1, "V", 24, fn_numeric},
    {"TANH", 1, 1, "V", 25, fn_numeric},
    {"TEXT", 2, 2, "VV", 0, fn_text},
    {"TEXTJOIN", 3, 254, "RV*R", 0, fn_textjoin},
    {"TIME", 3, 3, "VVV", 0, fn_time},
    {"TIMEVALUE", 1, 1, "V", 1, fn_datevalue},
    {"TODAY", 0, 0, "V", 0, fn_now},
    {"TRANSPOSE", 1, 1, "A", 0, fn_transpose},
    {"TRIM", 1, 1, "V", 0, fn_change_text},
    {"TRIMMEAN", 2, 2, "RV", 6, fn_nth},
    {"TRUE", 0, 0, "V", 1, fn_constant},
    {"TRUNC", 1, 2, "VV", 2, fn_round},
    {"TYPE", 1, 1, "R", 0, fn_type},
    {"UNICHAR", 1, 1, "V", 1, fn_char},
    {"UNICODE", 1, 1, "V", 1, fn_code},
    {"UPPER", 1, 1, "V", 1, fn_change_text},
    {"VALUE", 1, 1, "V", 0, fn_value},
    {"VAR", 1, 255, "*R", 2, fn_sample},
    {"VAR.P", 1, 255, "*R", 3, fn_sample},
    {"VAR.S", 1, 255, "*R", 2, fn_sample},
    {"VARA", 1, 255, "*R", 5, fn_totals_a},
    {"VARP", 1, 255, "*R", 3, fn_sample},
    {"VARPA", 1, 255, "*R", 6, fn_totals_a},
    {"VLOOKUP", 3, 4, "VRVV", 0, fn_vlookup},
    {"WEEKDAY", 1, 2, "VV", 0, fn_weekday},
    {"WEEKNUM", 1, 2, "VV", 0, fn_weeknum},
    {"WORKDAY", 2, 3, "VVR", 0, fn_workday},
    {"WORKDAY.INTL", 2, 4, "VVVR", 1, fn_workday},
    {"XIRR", 2, 3, "RRV", 0, fn_xirr},
    {"XLOOKUP", 3, 6, "VRRLVV", 0, fn_xlookup},
    {"XMATCH", 2, 4, "VRVV", 0, fn_xmatch},
    {"XNPV", 3, 3, "VRR", 0, fn_xnpv},
    {"XOR", 1, 255, "*R", 2, fn_logic},
    {"YEAR", 1, 1, "V", 0, fn_date_part},
    {"YEARFRAC", 2, 3, "VVV", 0, fn_yearfrac},
};
constexpr uint32_t kCount = sizeof(kTable) / sizeof(kTable[0]);

// -1, 0 or 1 for `name` (in capitals) against `other`.
constexpr int order(const char* name, const char* other) {
  while (*name && *name == *other) ++name, ++other;
  return static_cast<uint8_t>(*name) < static_cast<uint8_t>(*other) ? -1 : *name != *other;
}
constexpr bool in_order() {
  for (uint32_t i = 1; i < kCount; ++i)
    if (order(kTable[i - 1].name, kTable[i].name) >= 0) return false;
  return true;
}
static_assert(in_order(), "find_evaluated_function() needs the table in order");
}  // namespace

const FunctionEntry* find_evaluated_function(StringView name) {
  char capitals[24];
  if (name.size() >= sizeof capitals) return nullptr;
  for (uint64_t i = 0; i < name.size(); ++i) capitals[i] = upper(name[i]);
  capitals[name.size()] = '\0';
  uint32_t low = 0, high = kCount;
  while (low < high) {
    const uint32_t middle = (low + high) / 2;
    if (order(kTable[middle].name, capitals) < 0) low = middle + 1;
    else high = middle;
  }
  return low < kCount && order(kTable[low].name, capitals) == 0 ? &kTable[low] : nullptr;
}

StringView format_of_result(allocators::IAllocator& allocator, StringView typed) {
  static constexpr const char kDate[] = "yyyy-mm-dd", kDateTime[] = "yyyy-mm-dd hh:mm", kTime[] = "hh:mm:ss";
  static constexpr struct {
    const char* name;
    const char* format;
  } kDates[] = {{"DATE", kDate}, {"TODAY", kDate}, {"EDATE", kDate}, {"EOMONTH", kDate}, {"WORKDAY", kDate}, {"WORKDAY.INTL", kDate}, {"DATEVALUE", kDate}, {"NOW", kDateTime}, {"TIME", kTime}, {"TIMEVALUE", kTime}};
  StringView formula;
  bool array = false;
  FormulaTree tree(allocator);
  if (!formula_of(typed, &formula, &array) || !tree.parse(formula) || tree.root().kind != NodeKind::Function) return StringView();
  for (const auto& entry : kDates)
    if (tree.root().text.equals_ignore_case(entry.name)) return entry.format;
  return StringView();
}

}  // namespace spreadsheet
