#ifndef GRAPHSTORE_TOOLS_CLI_TXN_SHELL_H
#define GRAPHSTORE_TOOLS_CLI_TXN_SHELL_H

// The begin, commit and rollback lines of graphstore shell and of each
// graphstore_server connection. The open transaction is kept here, not in
// Session: one Session is shared by every server connection, and each
// connection, like each shell, has a transaction of its own.

#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

#include "commands.h"
#include "db/transaction.h"

namespace graphstore::cli {

// The open transaction of one shell or one connection, if any. Destroying it
// rolls an open transaction back.
struct TxnState {
    std::optional<Transaction> txn;
};

// post: handled is false and nothing is printed when words is not a
//       transaction line: begin, commit, rollback, or add-user, add-friend
//       or remove-friend while a transaction is open; the caller then runs it
//       as a command. Otherwise handled is true and the line's output is on
//       out and err with one of the exit codes:
//         begin     'transaction begun'; kExitUsage with
//                   'begin: a transaction is already open'
//         add-user, add-friend, remove-friend inside a transaction
//                   'queued add-user id=<id>', 'queued add-friend a=<a> b=<b>'
//                   or 'queued remove-friend a=<a> b=<b>'; a refused change is
//                   not queued and gets the message and code the direct
//                   command gives
//         commit    'committed changes=<n>'; kExitUsage with
//                   'commit: no open transaction'; kExitStore with the status
//                   message for a Conflict or a store error, after which no
//                   transaction is open
//         rollback  'rolled back changes=<n>'; kExitUsage with
//                   'rollback: no open transaction'
int runTxnLine(TxnState& state, Session& session, const std::vector<std::string>& words,
               std::ostream& out, std::ostream& err, bool& handled);

}  // namespace graphstore::cli

#endif
