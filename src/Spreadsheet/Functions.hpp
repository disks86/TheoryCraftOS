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

// The functions of formulas, by subject; FunctionTable.cpp says under which names and with which arguments they run. And what they share.
#pragma once
#include "Spreadsheet/CharacterText.hpp"
#include "Spreadsheet/Evaluator.hpp"

namespace spreadsheet {

// --- Numbers (FunctionsMath.cpp)
inline constexpr double kPi = 3.14159265358979323846;
double floor_of(double x);
double ceil_of(double x);
double truncated(double x);                    // without its fraction
inline double magnitude(double x) { return x < 0 ? -x : x; }
// A ^ B as a formula works it out.
Scalar power_of(double base, double exponent);
// e^x - 1 and ln(1 + x), exact for small x too.
double exp_minus_one(double x);
double ln_one_plus(double x);                  // x > -1
// `value` rounded to `digits` decimals (negative: tens, hundreds ...): to the nearest, away from zero or towards it. The number counts as the 15 digits that
// a cell can show of it, so that ROUND(1.005,2) is 1.01.
enum class Rounding : uint8_t { Nearest, Up, Down };
double rounded(double value, int64_t digits, Rounding how);

// A sum that keeps what is lost when a small number meets a large one (Neumaier).
class Sum {
 public:
  void add(double x) {
    const double next = sum_ + x;
    rest_ += magnitude(sum_) >= magnitude(x) ? (sum_ - next) + x : (x - next) + sum_;
    sum_ = next;
  }
  double value() const {
    const double all = sum_ + rest_;
    return all == all ? all : sum_;   // (past the largest number the rest is no number)
  }

 private:
  double sum_ = 0, rest_ = 0;
};

// Puts numbers in order.
void sort_numbers(ArrayView<double> numbers);

// --- The numbers among the arguments (FunctionsStatistics.cpp). Of areas and arrays only numbers count; a value that is written into the formula also counts
// if it is a truth value or text that reads as a number, and is an error if it is other text.
struct Totals {
  Sum sum, squares;
  double product = 1, least = 0, most = 0;
  uint64_t count = 0;
  ErrorKind error = ErrorKind::None;
  void add(double x, uint64_t times);
};
void total(FormulaEvaluator& e, const Value& value, Totals* totals, bool skip_subtotals = false);
// The numbers one by one, in the order they come. False (with *error set) for an error among them, or if there is no room.
[[nodiscard]] bool collect_numbers(FormulaEvaluator& e, ArrayView<const Value> values, List<double>* out, ErrorKind* error);

// What COUNTIF and its like look for: 5, ">=5", "<>a*", "" ...
class Criterion {
 public:
  explicit Criterion(const Scalar& wanted);
  bool matches(FormulaEvaluator& e, const Scalar& value) const;

 private:
  enum class Compare : uint8_t { Equal, NotEqual, Less, More, NotMore, NotLess } compare_ = Compare::Equal;
  Scalar wanted_;
  bool blank_ = false;        // matches by being there or not: "", "=", "<>"
  bool exact_blank_ = false;  // "=": only cells without anything, not those with "" in them
  bool wildcards_ = false;
};

// --- Text as a number (FunctionsText.cpp): what Excel reads as one when it is typed: 5, -1.5e3, 1,234.50, $5, (5), 12%, 1 1/2, 2024-05-01, 5/1/2024, 1-May-24,
// May 1, 2024, 12:30, 12:30:15 PM, and a date with a time.
bool number_of_text(StringView text, double* out);

// --- Dates (FunctionsDate.cpp). A date is a number of days, see NumberFormat.hpp.
double today();   // of the local time zone
double now();
int32_t this_year();
// The day number of a date; months and days outside the calendar run on into the next or previous ones. False if the date is outside of what sheets know.
bool day_of_date(int64_t year, int64_t month, int64_t day, int64_t* out);

// --- The functions
Value fn_if(Arguments&);
Value choose_each(Arguments&, bool is_if);   // IF and CHOOSE, when the first argument is an array
Value fn_if_error(Arguments&);
Value fn_ifs(Arguments&);
Value fn_switch(Arguments&);
Value fn_choose(Arguments&);
Value fn_logic(Arguments&);          // AND, OR, XOR
Value fn_not(Arguments&);
Value fn_constant(Arguments&);       // TRUE, FALSE, NA, PI
Value fn_is(Arguments&);             // ISBLANK ...
Value fn_is_reference(Arguments&);
Value fn_error_type(Arguments&);
Value fn_type(Arguments&);
Value fn_n(Arguments&);
Value fn_t(Arguments&);

Value fn_vlookup(Arguments&);        // VLOOKUP, HLOOKUP
Value fn_lookup(Arguments&);
Value fn_xlookup(Arguments&);
Value fn_xmatch(Arguments&);
Value fn_match(Arguments&);
Value fn_index(Arguments&);
Value fn_offset(Arguments&);
Value fn_indirect(Arguments&);
Value fn_address(Arguments&);
Value fn_row_column(Arguments&);     // ROW, COLUMN
Value fn_rows_columns(Arguments&);   // ROWS, COLUMNS
Value fn_areas(Arguments&);
Value fn_transpose(Arguments&);

Value fn_numeric(Arguments&);        // one number in, one number out
Value fn_round(Arguments&);
Value fn_multiple(Arguments&);       // CEILING, FLOOR and their kin
Value fn_two_numbers(Arguments&);    // MOD, POWER ...
Value fn_log(Arguments&);
Value fn_divisors(Arguments&);       // GCD, LCM
Value fn_sumproduct(Arguments&);
Value fn_paired_sums(Arguments&);    // SUMX2MY2 ...
Value fn_mmult(Arguments&);
Value fn_matrix(Arguments&);         // MDETERM, MINVERSE
Value fn_random(Arguments&);

Value fn_totals(Arguments&);         // SUM, COUNT, AVERAGE ...
Value fn_counta(Arguments&);
Value fn_countblank(Arguments&);
Value fn_totals_a(Arguments&);       // AVERAGEA, MAXA, MINA, STDEVA ...
Value fn_subtotal(Arguments&);
Value fn_sumif(Arguments&);          // SUMIF, AVERAGEIF, COUNTIF
Value fn_sumifs(Arguments&);         // SUMIFS, AVERAGEIFS, MAXIFS, MINIFS, COUNTIFS
Value fn_sample(Arguments&);         // STDEV, VAR, MEDIAN, MODE ...
Value fn_nth(Arguments&);            // LARGE, SMALL, PERCENTILE, QUARTILE, TRIMMEAN
Value fn_rank(Arguments&);
Value fn_percent_rank(Arguments&);
Value fn_pairs(Arguments&);          // CORREL, SLOPE ...
Value fn_forecast(Arguments&);
Value fn_frequency(Arguments&);
Value fn_standardize(Arguments&);

Value fn_concat(Arguments&);         // CONCAT, CONCATENATE
Value fn_textjoin(Arguments&);
Value fn_left_right(Arguments&);
Value fn_mid(Arguments&);
Value fn_find(Arguments&);           // FIND, SEARCH
Value fn_substitute(Arguments&);
Value fn_replace(Arguments&);
Value fn_change_text(Arguments&);    // TRIM, UPPER, LOWER, PROPER, CLEAN
Value fn_len(Arguments&);
Value fn_exact(Arguments&);
Value fn_rept(Arguments&);
Value fn_text(Arguments&);
Value fn_value(Arguments&);
Value fn_numbervalue(Arguments&);
Value fn_fixed(Arguments&);          // FIXED, DOLLAR
Value fn_char(Arguments&);           // CHAR, UNICHAR
Value fn_code(Arguments&);           // CODE, UNICODE
Value fn_hyperlink(Arguments&);

Value fn_date(Arguments&);
Value fn_time(Arguments&);
Value fn_now(Arguments&);            // TODAY, NOW
Value fn_date_part(Arguments&);      // YEAR, MONTH, DAY
Value fn_time_part(Arguments&);      // HOUR, MINUTE, SECOND
Value fn_weekday(Arguments&);
Value fn_weeknum(Arguments&);
Value fn_months_later(Arguments&);   // EDATE, EOMONTH
Value fn_datedif(Arguments&);
Value fn_days(Arguments&);
Value fn_days360(Arguments&);
Value fn_yearfrac(Arguments&);
Value fn_networkdays(Arguments&);    // NETWORKDAYS, NETWORKDAYS.INTL
Value fn_workday(Arguments&);
Value fn_datevalue(Arguments&);      // DATEVALUE, TIMEVALUE

Value fn_annuity(Arguments&);        // PMT, PV, FV, NPER
Value fn_rate(Arguments&);
Value fn_npv(Arguments&);
Value fn_irr(Arguments&);
Value fn_mirr(Arguments&);
Value fn_xnpv(Arguments&);
Value fn_xirr(Arguments&);
Value fn_payment_part(Arguments&);   // IPMT, PPMT
Value fn_cumulative(Arguments&);     // CUMIPMT, CUMPRINC
Value fn_depreciation(Arguments&);   // SLN, SYD
Value fn_declining(Arguments&);      // DB, DDB
Value fn_interest(Arguments&);       // EFFECT, NOMINAL, RRI, PDURATION, ISPMT
Value fn_fvschedule(Arguments&);

}  // namespace spreadsheet
