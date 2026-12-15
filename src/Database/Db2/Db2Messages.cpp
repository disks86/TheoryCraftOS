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

#include "Database/Db2/Db2Messages.hpp"

namespace database::db2 {

namespace {
struct Meaning {
  uint16_t code;
  const char* text;
};

constexpr Meaning kLoginFailures[] = {
    {0x01, "the server does not support this way to log in"},
    {0x02, "the security service of the server has a message"},
    {0x03, "the security service of the server failed for the moment; try again"},
    {0x04, "the security service of the server failed"},
    {0x05, "the security service (GSS) of the server has a message"},
    {0x06, "the security service (GSS) of the server failed for the moment; try again"},
    {0x07, "the security service (GSS) of the server failed"},
    {0x08, "the operating system of the server has a message about the user"},
    {0x09, "the operating system of the server could not check the user for the moment; try again"},
    {0x0A, "the operating system of the server could not check the user"},
    {0x0B, "the server could not read the encrypted user or password"},
    {0x0E, "the password has expired: it has to be changed on the server"},
    {0x0F, "the password is wrong"},
    {0x10, "a password is needed"},
    {0x12, "a user name is needed"},
    {0x13, "the user does not exist, or the password is wrong"},
    {0x14, "the user is locked out or was revoked"},
    {0x15, "the new password is not one the server accepts"},
    {0x16, "the server does not let this user connect from here, or with this security"},
    {0x17, "the credential of the server is not valid"},
    {0x18, "the credential of the server has expired"},
    {0x1A, "the server cannot switch to this user"},
    {0x1B, "the server does not support this encryption"},
    {0x1C, "this user may not log in"},
};

constexpr Meaning kLoginMethods[] = {
    {1, "DCE"}, {3, "user and password"}, {4, "user only"}, {5, "user, password and new password"}, {6, "a substitute for the password"}, {7, "user and encrypted password"},
    {8, "a strong substitute for the password"}, {9, "encrypted user and password"}, {10, "encrypted user, password and new password"}, {11, "Kerberos"}, {12, "encrypted user and data"},
    {13, "encrypted user, password and data"}, {14, "encrypted user, passwords and data"}, {15, "a security plug-in (GSS-API)"}, {16, "a security plug-in (GSS-API) with encryption"},
    {17, "a security plug-in of its own"}, {18, "TLS client certificates"},
};

struct Reply {
  uint16_t code;
  char name[9];
  DbStatus status;
  const char* text;
};
constexpr Reply kReplies[] = {
    {cp::kMgrLvlRm, "MGRLVLRM", DbStatus::NotSupported, "the server is too old or too new: it does not talk the same version of the protocol"},
    {cp::kMgrDepRm, "MGRDEPRM", DbStatus::Protocol, "the server misses a part that it needs for this"},
    {cp::kSecChkRm, "SECCHKRM", DbStatus::AuthFailed, "the server refused the login"},
    {cp::kCmdAthRm, "CMDATHRM", DbStatus::Server, "the user may not do this"},
    {cp::kAgnPrmRm, "AGNPRMRM", DbStatus::Server, "the server had an internal error (its log says which)"},
    {cp::kRscLmtRm, "RSCLMTRM", DbStatus::Server, "the server has run out of something that it needs for this (memory, storage, connections)"},
    {cp::kPrcCnvRm, "PRCCNVRM", DbStatus::Protocol, "the server did not expect this now (a conversation error)"},
    {cp::kCmdCmpRm, "CMDCMPRM", DbStatus::Protocol, "the server did something that was not asked"},
    {cp::kSyntaxRm, "SYNTAXRM", DbStatus::Protocol, "the server could not read what it was sent"},
    {cp::kCmdNspRm, "CMDNSPRM", DbStatus::NotSupported, "the server does not support this command"},
    {cp::kPrmNspRm, "PRMNSPRM", DbStatus::NotSupported, "the server does not support a parameter that it was sent"},
    {cp::kValNspRm, "VALNSPRM", DbStatus::NotSupported, "the server does not support a value that it was sent"},
    {cp::kObjNspRm, "OBJNSPRM", DbStatus::NotSupported, "the server does not support an object that it was sent"},
    {cp::kCmdChkRm, "CMDCHKRM", DbStatus::Server, "the server failed in the middle of the command"},
    {cp::kTrgNspRm, "TRGNSPRM", DbStatus::NotSupported, "the server does not have what the command is for"},
    {cp::kQryNopRm, "QRYNOPRM", DbStatus::Protocol, "the query is not open any more"},
    {cp::kRdbNacRm, "RDBNACRM", DbStatus::Protocol, "no database was opened"},
    {cp::kPkgBnaRm, "PKGBNARM", DbStatus::Protocol, "no package is being made"},
    {cp::kRdbAccRm, "RDBACCRM", DbStatus::Protocol, "the database is open already"},
    {cp::kBgnBndRm, "BGNBNDRM", DbStatus::Server, "the package that dynamic SQL runs in could not be made"},
    {cp::kPkgBpaRm, "PKGBPARM", DbStatus::Protocol, "a package is being made"},
    {cp::kDscInvRm, "DSCINVRM", DbStatus::Protocol, "the server could not read the description of the parameters"},
    {cp::kAbnUowRm, "ABNUOWRM", DbStatus::Server, "the server rolled the transaction back"},
    {cp::kDtaMchRm, "DTAMCHRM", DbStatus::Protocol, "the parameters do not match their description"},
    {cp::kQryPopRm, "QRYPOPRM", DbStatus::Protocol, "the query is open already"},
    {cp::kRdbNfnRm, "RDBNFNRM", DbStatus::InvalidArgument, "there is no such database on the server"},
    {cp::kOpnQflRm, "OPNQFLRM", DbStatus::Server, "the query could not be opened"},
    {cp::kSqlErrRm, "SQLERRRM", DbStatus::Server, "the statement failed"},
    {cp::kRdbAflRm, "RDBAFLRM", DbStatus::Server, "the server could not open the database"},
    {cp::kCmdVltRm, "CMDVLTRM", DbStatus::Server, "this command is not allowed here"},
    {cp::kCmmRqsRm, "CMMRQSRM", DbStatus::Server, "the server wants to end the transaction in another way"},
    {cp::kRdbAthRm, "RDBATHRM", DbStatus::AuthFailed, "the user may not connect to this database"},
};

// What PRCCNVCD and SYNERRCD say.
constexpr Meaning kConversationErrors[] = {
    {0x01, "an answer where a command belongs"}, {0x02, "several commands that are not chained"}, {0x03, "an object where none is allowed"},
    {0x04, "the number of a command is not higher than the one before"}, {0x05, "the number of an object is not that of its command"},
    {0x06, "EXCSAT was not the first command"}, {0x11, "a command of the login in the wrong place"}, {0x12, "the commands of the login name different databases"},
};
constexpr Meaning kSyntaxErrors[] = {
    {0x01, "a segment shorter than its header"}, {0x02, "the length of a segment does not match its bytes"}, {0x03, "a wrong mark in a segment's header"},
    {0x04, "an unknown kind of segment"}, {0x05, "a segment should go on but does not"}, {0x06, "another segment should follow but does not"},
    {0x07, "an object shorter than its header"}, {0x08, "the length of an object does not match its bytes"}, {0x09, "an object longer than allowed"},
    {0x0A, "an object shorter than allowed"}, {0x0B, "a length that is not allowed"}, {0x0C, "a wrong length of a large object"},
    {0x0D, "an object that is not supported"}, {0x0E, "an object that is needed is missing"}, {0x0F, "too many objects"}, {0x10, "objects that exclude each other"},
    {0x11, "too few objects"}, {0x12, "an object that is there twice"}, {0x13, "a wrong number of a command"}, {0x14, "a value that is needed is missing"},
    {0x15, "a reserved value"}, {0x16, "a continued segment without content"}, {0x17, "objects in the wrong order"},
    {0x18, "a segment that is not chained but says what follows"}, {0x19, "a number that differs from what the segment before said"},
    {0x1A, "a segment that is not chained but wants to go on after errors"}, {0x1B, "values that exclude each other"}, {0x1D, "something that is not a command"},
};

const char* find(ArrayView<const Meaning> table, uint32_t code) {
  for (const Meaning& m : table)
    if (m.code == code) return m.text;
  return nullptr;
}

const char* severity_name(uint16_t s) {
  return s >= severity::kSessionDamage ? "the session is damaged" : s >= severity::kPermanentDamage ? "permanent damage" : s >= severity::kAccessDamage ? "the database cannot be used"
         : s >= severity::kSevere ? "severe" : s >= severity::kError ? "error" : s >= severity::kWarning ? "warning" : "information";
}

bool append_hex_number(String* out, uint32_t v, uint32_t digits) {
  bool fits = true;
  for (uint32_t i = digits; i > 0; --i) fits = fits && out->push_back("0123456789ABCDEF"[(v >> (4 * (i - 1))) & 15]);
  return fits;
}

// The sentences for the codes that programs and people meet most, in short words of our own. %1, %2, ...: the server's tokens.
struct Sentence {
  int32_t code;
  const char* text;
};
constexpr Sentence kSentences[] = {
    {-7, "The character \"%1\" following \"%2\" is not valid."},
    {-10, "The string constant beginning with \"%1\" does not have an ending delimiter."},
    {-84, "A statement of this kind cannot be prepared."},
    {-101, "The statement is too long or too complex."},
    {-103, "\"%1\" is not a number."},
    {-104, "An unexpected token \"%1\" was found following \"%2\". Expected tokens may include: \"%3\"."},
    {-107, "The name \"%1\" is too long. The maximum length is \"%2\"."},
    {-117, "The number of values is not the same as the number of columns."},
    {-119, "\"%1\" is neither in a GROUP BY nor inside of an aggregate function."},
    {-122, "A column that is selected is neither in the GROUP BY nor inside of an aggregate function."},
    {-130, "The ESCAPE of a LIKE is not a single character, or it is used wrongly."},
    {-137, "The concatenated text is longer than \"%1\"."},
    {-138, "An argument of SUBSTR is out of range."},
    {-150, "The target of the statement is a view or table that cannot be changed this way."},
    {-151, "The column \"%1\" cannot be updated."},
    {-155, "The target of the trigger cannot be changed."},
    {-161, "The row does not satisfy the WITH CHECK OPTION of the view."},
    {-180, "The text of a date, time or timestamp has the wrong form."},
    {-181, "The text of a date, time or timestamp is not a value that exists."},
    {-203, "The column \"%1\" is ambiguous."},
    {-204, "\"%1\" is an undefined name."},
    {-205, "\"%2\" has no column \"%1\"."},
    {-206, "\"%1\" is not valid in the context where it is used."},
    {-207, "The ORDER BY uses a column that is not in the result."},
    {-208, "The ORDER BY uses \"%1\", which is not in the result."},
    {-220, "The explain table \"%1\" does not have the right columns."},
    {-242, "\"%1\" of type \"%2\" is named more than once."},
    {-245, "The call of the routine \"%1\" is ambiguous."},
    {-270, "The function is not supported (reason code \"%1\")."},
    {-286, "There is no table space with a page size of at least \"%1\" that \"%2\" may use."},
    {-289, "The table space \"%1\" is full."},
    {-290, "Access to the table space is not allowed."},
    {-301, "The value of a parameter cannot be used because of its type."},
    {-302, "The value of a parameter is too large or too long for its use."},
    {-303, "A value cannot be put into a variable because the types are not comparable."},
    {-304, "A value cannot be put into a variable because it is out of range."},
    {-313, "The number of values is not the same as the number of parameters."},
    {-331, "Text cannot be converted to the code page it is wanted in."},
    {-332, "There is no conversion from code page \"%1\" to \"%2\"."},
    {-338, "An ON clause is not valid for its join."},
    {-340, "The name \"%1\" is used for two common table expressions."},
    {-346, "The common table expression \"%1\" refers to itself where it must not."},
    {-348, "\"%1\" cannot be used in this place."},
    {-350, "The large object column \"%1\" cannot be used in this place."},
    {-401, "The types of the operands of \"%1\" are not compatible or comparable."},
    {-402, "The operand of the arithmetic function or operation \"%1\" is not a number."},
    {-404, "The text is too long for the column \"%1\"."},
    {-405, "The number \"%1\" is out of range."},
    {-407, "The column \"%1\" does not take NULL."},
    {-408, "A value is not compatible with the type of its target \"%1\"."},
    {-413, "A number overflowed in a conversion."},
    {-415, "The columns of a set operation are not compatible."},
    {-417, "Two parameter markers are compared with each other."},
    {-418, "A parameter marker is used where its type cannot be known: write CAST(? AS type)."},
    {-420, "\"%1\" could not be converted to the type that the function wants."},
    {-421, "The parts of a set operation do not have the same number of columns."},
    {-423, "The locator does not stand for a large object any more."},
    {-427, "A number overflowed in an operation."},
    {-430, "The user defined function \"%1\" ended abnormally."},
    {-433, "The value \"%1\" is too long."},
    {-438, "The application raised an error: \"%1\"."},
    {-440, "No authorized routine named \"%1\" of type \"%2\" having compatible arguments was found."},
    {-443, "The routine \"%1\" returned an error: \"%3\"."},
    {-444, "The library or function of the routine \"%1\" could not be loaded."},
    {-445, "The value \"%1\" has been cut."},
    {-454, "There is a \"%1\" with the same signature in the schema \"%2\" already."},
    {-456, "The specific name \"%2\" exists in the schema already."},
    {-461, "A value of type \"%1\" cannot be cast to type \"%2\"."},
    {-469, "The parameter \"%3\" of \"%1\" gives a value back and needs a variable."},
    {-471, "The routine \"%1\" could not be started (reason \"%2\")."},
    {-478, "\"%1\" cannot be dropped or changed because \"%2\" depends on it."},
    {-501, "The cursor is not open."},
    {-502, "The cursor is open already."},
    {-508, "The cursor is not on a row."},
    {-514, "The statement of the cursor is not prepared."},
    {-516, "The statement is not prepared."},
    {-518, "The statement is not prepared, or is a query."},
    {-530, "The value of the foreign key \"%1\" is not the value of any parent key."},
    {-531, "The parent key of \"%1\" cannot be changed while rows refer to it."},
    {-532, "The parent row cannot be deleted because the relationship \"%1\" does not allow it."},
    {-537, "The column \"%1\" is named more than once."},
    {-538, "The foreign key \"%1\" does not fit the parent key of \"%2\"."},
    {-539, "The key \"%1\" has too many columns or is too long."},
    {-540, "The table \"%1\" is not complete: it has no index for its key."},
    {-542, "The column \"%1\" can be NULL and cannot be in a key."},
    {-543, "A row cannot be deleted because the check constraint \"%1\" does not allow it."},
    {-545, "The row does not satisfy the check constraint \"%1\"."},
    {-551, "\"%1\" does not have the privilege to perform operation \"%2\" on object \"%3\"."},
    {-552, "\"%1\" does not have the privilege to perform operation \"%2\"."},
    {-553, "\"%1\" cannot be the name of a schema: it is reserved."},
    {-554, "A privilege cannot be given to or taken from oneself."},
    {-556, "\"%1\" does not have the privilege that is to be taken away."},
    {-567, "\"%1\" is not a valid authorization name."},
    {-569, "\"%1\" is both a user and a group: say which."},
    {-572, "The package \"%1\" cannot be used."},
    {-573, "The columns of the foreign key do not refer to a unique key of \"%1\"."},
    {-574, "The default value of the column \"%1\" is not valid."},
    {-575, "The view or function \"%1\" cannot be used because something it needs is gone."},
    {-580, "The right sides of a CASE are all NULL."},
    {-583, "The use of \"%1\" is not valid because it is not deterministic or has an external action."},
    {-601, "The name \"%1\" is already used by an object of type \"%2\"."},
    {-602, "The index has too many columns."},
    {-603, "A unique index cannot be made because the table has rows with equal values."},
    {-604, "The length, precision or scale of \"%1\" is not valid."},
    {-607, "\"%1\" is not allowed for system objects."},
    {-612, "\"%1\" is a duplicate name."},
    {-613, "The key \"%1\" has too many columns or is too long."},
    {-614, "The index is too long."},
    {-615, "\"%1\" \"%2\" cannot be dropped: it is in use."},
    {-620, "There is no more room in the file."},
    {-624, "The table \"%1\" has a primary key already."},
    {-637, "\"%1\" is written twice, or against something else."},
    {-644, "The value of \"%1\" is not valid in this statement."},
    {-659, "The table \"%1\" has reached its greatest size."},
    {-667, "The rows of the table do not satisfy the new foreign key \"%1\"."},
    {-668, "The operation is not allowed on the table \"%2\" for the reason \"%1\"."},
    {-669, "An index that the system made for a key cannot be dropped by itself."},
    {-670, "The row of the table is longer than \"%1\", what the table space allows."},
    {-680, "The table has too many columns."},
    {-713, "The value of the special register \"%1\" is not valid."},
    {-723, "An error occurred in the trigger \"%1\": SQLCODE \"%2\", SQLSTATE \"%3\", tokens \"%4\"."},
    {-724, "The trigger \"%1\" calls itself too deeply."},
    {-727, "An error occurred while something was made anew by itself (\"%1\"): SQLCODE \"%2\", SQLSTATE \"%3\", tokens \"%4\"."},
    {-751, "The routine \"%1\" used a statement that is not allowed in it."},
    {-773, "None of the cases of the CASE statement applies."},
    {-798, "A value cannot be given for the column \"%1\": it is GENERATED ALWAYS."},
    {-801, "Division by zero was attempted."},
    {-802, "An arithmetic overflow or another arithmetic exception occurred."},
    {-803, "One or more values are not valid because a unique constraint or unique index (\"%1\") of the table \"%2\" does not allow duplicate rows."},
    {-805, "The package \"%1\" was not found."},
    {-811, "A subquery or SELECT INTO gave more than one row."},
    {-818, "The program and its package are not of the same time."},
    {-840, "Too many columns or values."},
    {-842, "There is a connection to \"%1\" already."},
    {-846, "The identity column or sequence \"%1\" is not valid (reason code \"%3\")."},
    {-901, "The statement failed because of a system error that is not severe: \"%1\"."},
    {-902, "A system error occurred (reason code \"%1\"). No further SQL statements can be processed."},
    {-903, "A COMMIT was rejected."},
    {-904, "Something that is needed is not available: \"%1\"."},
    {-905, "The resource limit \"%1\" was reached."},
    {-906, "The statement cannot run because it failed before."},
    {-907, "The trigger or the check changed the target of the statement."},
    {-908, "The bind or the rebind is not allowed."},
    {-910, "The object cannot be used while a change of it is not committed."},
    {-911, "The current transaction has been rolled back because of a deadlock or timeout (reason code \"%1\")."},
    {-912, "The maximum number of lock requests has been reached."},
    {-913, "The statement failed because of a deadlock or timeout (reason code \"%1\")."},
    {-918, "The statement cannot run: a transaction has to be rolled back first."},
    {-922, "The user may not connect."},
    {-925, "COMMIT is not allowed here."},
    {-926, "ROLLBACK is not allowed here."},
    {-930, "There is not enough storage for the statement."},
    {-952, "Processing was cancelled due to an interrupt."},
    {-954, "There is not enough storage in the application heap."},
    {-955, "There is not enough sort memory."},
    {-956, "There is not enough storage in the database heap."},
    {-964, "The transaction log of the database is full."},
    {-968, "The file system is full."},
    {-973, "There is not enough storage in the heap \"%1\"."},
    {-980, "A disk error occurred."},
    {-985, "A file error occurred in the catalog: the database cannot be used."},
    {-998, "An error occurred in a distributed transaction (reason \"%1\")."},
    {-1013, "The database \"%1\" could not be found."},
    {-1032, "The database manager is not started."},
    {-1034, "The database is damaged: everything that worked with it was stopped."},
    {-1035, "The database is in use by somebody who wants it alone."},
    {-1040, "The database has the greatest number of connections already."},
    {-1060, "\"%1\" does not have the privilege CONNECT."},
    {-1084, "The memory for the database could not be had."},
    {-1096, "The command is not valid for this kind of server."},
    {-1117, "A roll-forward is pending for the database \"%1\"."},
    {-1119, "A restore of the database \"%1\" was not finished."},
    {-1131, "The process of the routine \"%1\" was stopped."},
    {-1218, "There are no pages left in the buffer pool \"%1\"."},
    {-1224, "The database manager cannot take new requests, has stopped all of them, or has stopped this one because of an error or an interrupt."},
    {-1229, "The transaction has been rolled back because of a system error."},
    {-1390, "The instance is not defined on the server."},
    {-1424, "Too many references to transition variables."},
    {-1476, "The current transaction was rolled back because of the error \"%1\"."},
    {-1477, "The table \"%1\" cannot be used."},
    {-1585, "There is no system temporary table space with a page size that is large enough."},
    {-1639, "The server could not check the user: its files do not have the right permissions."},
    {-1762, "The database cannot be connected to because there is not enough room for its logs."},
    {-1822, "The data source answered with the error \"%1\"."},
    {-3306, "The SQL error \"%1\" occurred while a row was inserted."},
    {-4461, "A value is out of the range of its type."},
    {-5025, "The database is not of this version of the server."},
    {-5035, "The database has to be brought to this version of the server first."},
    {-5043, "The server's support for a way to communicate could not be started."},
    {-10003, "There is not enough memory or storage for the request."},
    {-10007, "The message could not be found."},
    {-20054, "The table \"%1\" is in a state in which the operation is not allowed (reason code \"%2\")."},
    {-20157, "The user \"%1\" may not connect: the database or the server is quiesced."},
    {-20249, "The package \"%1\" has to be bound again."},
    {-20277, "Text was cut because it is longer than what it goes into after it was converted."},
    {-20423, "The text search failed: \"%1\"."},
    {-20448, "\"%1\" cannot be read with the format \"%2\"."},
    {-20521, "A conversion lost characters near \"%1\"."},
    {-30020, "The statement failed because of an error in the protocol: the connection cannot be used any more (reason code \"%1\")."},
    {-30040, "The server does not have what it needs for the statement (\"%1\")."},
    {-30041, "The server does not have what it needs for this and further statements (\"%1\")."},
    {-30050, "The command is not allowed while something is being bound."},
    {-30060, "The user may not do \"%1\"."},
    {-30061, "The database \"%1\" was not found on the server."},
    {-30070, "The server does not support the command \"%1\"."},
    {-30071, "The server does not support the object \"%1\"."},
    {-30072, "The server does not support the parameter \"%1\"."},
    {-30073, "The server does not support the value \"%2\" of the parameter \"%1\"."},
    {-30080, "A communication error occurred."},
    {-30081, "A communication error was detected: \"%1\"."},
    {-30082, "The login failed with the security reason \"%1\" (\"%2\")."},
    {-30090, "The operation is not allowed in this environment (reason code \"%1\")."},
    {-30104, "An option of the bind is not valid."},
    {12, "A column of an outer query is used in the subquery: \"%1\"."},
    {100, "No row was found, or there are no more."},
    {139, "A clause was written twice and is left out once."},
    {158, "The number of columns is not the same as in the query."},
    {162, "The table space is in a state where a check or a backup is needed: \"%1\"."},
    {203, "The column \"%1\" could be several; one was taken."},
    {204, "\"%1\" is an undefined name."},
    {206, "\"%1\" is not valid in the context where it is used."},
    {217, "The statement was only explained, not run."},
    {236, "The description has fewer entries than there are columns."},
    {347, "The recursive common table expression \"%1\" may never end."},
    {354, "An error was found that was passed over."},
    {360, "The links to files may not be in order."},
    {361, "The operation worked, with warnings."},
    {364, "The result of an operation became zero or a very small number."},
    {403, "The new alias or nickname \"%1\" refers to something that does not exist."},
    {434, "\"%1\" is not supported any more and was replaced by \"%2\"."},
    {437, "The statement may be slow: it was not possible to find its best plan (reason code \"%1\")."},
    {445, "The value \"%1\" has been cut."},
    {462, "The routine \"%1\" has a warning: \"%3\"."},
    {464, "The procedure \"%1\" has opened \"%2\" results, more than \"%3\", which are given back."},
    {466, "The procedure \"%1\" gave \"%2\" results back."},
    {467, "The procedure \"%1\" has more results."},
    {513, "The statement changes all the rows of a table or view."},
    {541, "The constraint exists already."},
    {551, "\"%1\" does not have the privilege to perform operation \"%2\" on object \"%3\"."},
    {552, "\"%1\" does not have the privilege to perform operation \"%2\"."},
    {598, "An index that existed already is used for the key now."},
    {599, "There are no functions for comparing the new type."},
    {605, "The index was not made because \"%1\" exists already and does the same."},
    {610, "The table has to be reorganized because of the change."},
    {626, "The change worked, but the old values are gone."},
    {645, "Rows that were NULL are not in the index."},
    {655, "A temporary object was made under a name that exists."},
    {802, "An arithmetic overflow or another arithmetic exception occurred."},
    {863, "The connection worked, but only for characters of one byte."},
    {1363, "Some of the changes only take effect when all have disconnected."},
    {3107, "There is at least one warning in the message file."},
    {20114, "The column \"%1\" of the table \"%2\" is not long enough for all values of the user."},
    {20278, "The view \"%1\" may not be used to make queries faster."},
    {20416, "The warning \"%1\" was raised."},
    {20480, "The object \"%1\" was made but is not valid: something that it needs is missing (\"%2\")."},
    {20481, "The creation or the change of \"%1\" worked, but others that need it are not valid now."},
    {20517, "An error was passed over."},
};

// The tokens of an SQLCA by number, from 1. "" for one that is not there.
StringView token(StringView tokens, uint32_t number) {
  StringView t;
  for (; number; --number)
    if (!tokens.next_token(SqlCa::kSeparator, &t)) return StringView();
  return t;
}

bool append_tokens(String* out, StringView tokens) {
  StringView t;
  bool first = true, fits = true;
  while (tokens.next_token(SqlCa::kSeparator, &t)) {
    fits = fits && (first || out->append("; ")) && out->append(t);
    first = false;
  }
  return fits;
}

bool append_state_and_code(String* out, const SqlCa& ca) { return out->append("SQLCODE=") && out->append_int(ca.code) && out->append(", SQLSTATE=") && out->append(ca.sqlstate()); }
}  // namespace

const char* login_failure(uint32_t code) {
  const char* text = find(ArrayView<const Meaning>(kLoginFailures), code);
  return text ? text : "the server refused the login";
}

const char* login_method(uint32_t mechanism) {
  const char* text = find(ArrayView<const Meaning>(kLoginMethods), mechanism);
  return text ? text : "a way to log in that this driver does not know";
}

void set_error(DbError* error, const ReplyMessage& message) {
  const Reply* known = nullptr;
  for (const Reply& r : kReplies)
    if (r.code == message.code_point) known = &r;
  error->set(known ? known->status : DbStatus::Protocol, known ? known->text : "the server answered with something this driver does not know");
  String& d = error->detail;
  (void)(known ? d.append(known->name) : d.append("code point ") && append_hex_number(&d, message.code_point, 4));   // (an error about an error helps nobody)
  (void)(d.append(", severity ") && d.append_uint(message.severity) && d.append(" (") && d.append(severity_name(message.severity)) && d.append(")"));
  if (message.reason) {
    const char* why = message.code_point == cp::kPrcCnvRm ? find(ArrayView<const Meaning>(kConversationErrors), message.reason)
                      : message.code_point == cp::kSyntaxRm ? find(ArrayView<const Meaning>(kSyntaxErrors), message.reason) : nullptr;
    (void)(d.append(", reason ") && append_hex_number(&d, message.reason, 2) && (!why || (d.append(": ") && d.append(why))));
  }
  if (message.about) (void)(d.append(", about code point ") && append_hex_number(&d, message.about, 4));
  ConstByteView text;
  if (find_parameter(message.body, cp::kRscNam, &text) && !text.empty()) (void)(d.append(", ") && append_protocol_text(&d, text));
}

bool append_message_name(String* out, int32_t code) {
  const uint32_t n = code < 0 ? 0 - static_cast<uint32_t>(code) : static_cast<uint32_t>(code);
  bool fits = out->append("SQL");
  for (uint32_t limit = 1000; limit > n && limit > 1; limit /= 10) fits = fits && out->push_back('0');   // (four digits, or five)
  return fits && out->append_uint(n) && out->push_back(code < 0 ? 'N' : 'W');
}

bool append_message(String* out, const SqlCa& ca) {
  if (!append_message_name(out, ca.code) || !out->append("  ")) [[unlikely]] return false;
  if (!ca.message.empty()) return out->append(ca.message.view());
  const char* sentence = nullptr;
  for (const Sentence& s : kSentences)
    if (s.code == ca.code) sentence = s.text;
  const StringView tokens = ca.tokens.view();
  if (!sentence) {
    if (!out->append(ca.code < 0 ? "The statement failed" : "The server has a warning") || !out->append(" (") || !append_state_and_code(out, ca) || !out->append(").")) [[unlikely]] return false;
    return tokens.empty() || (out->append(" It is about: ") && append_tokens(out, tokens));
  }
  const StringView text(sentence);
  for (uint64_t i = 0; i < text.size(); ++i) {
    const bool place = text[i] == '%' && i + 1 < text.size();
    if (!(place ? out->append(token(tokens, static_cast<uint32_t>(text[++i] - '0'))) : out->push_back(text[i]))) [[unlikely]] return false;
  }
  return true;
}

bool append_warning_flags(String* out, const SqlCa& ca) {
  static constexpr struct {
    uint8_t at;
    const char* text;
  } kFlags[] = {
      {1, "text was cut because it did not fit"},
      {2, "NULLs were left out of an aggregate function"},
      {4, "the UPDATE or DELETE has no WHERE: it is for every row"},
      {6, "the result of date arithmetic was moved to the last day of the month"},
      {8, "characters were replaced because they could not be converted"},
      {9, "an arithmetic error was passed over in an aggregate function"},
      {10, "characters in the answer's own description could not be converted"},
  };
  bool fits = true;
  for (const auto& f : kFlags)
    if (ca.warnings[f.at] != 0 && ca.warnings[f.at] != ' ') fits = fits && out->append("warning: ") && out->append(f.text) && out->push_back('\n');
  return fits;
}

bool append_codes(String* out, const SqlCa& ca) {
  return append_state_and_code(out, ca) && (ca.tokens.empty() || (out->append(", tokens: ") && append_tokens(out, ca.tokens.view())));
}

}  // namespace database::db2
