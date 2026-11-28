// SPDX-License-Identifier: Apache-2.0
//
// Mount transaction bookkeeping.
//
// Every isolation change is a transaction with an explicit lifecycle:
//
//   PREPARED -> APPLYING -> VERIFYING -> COMMITTED
//                        \-> ROLLBACK_REQUIRED -> ROLLED_BACK
//
// The transaction records every mount it created, so a rollback only ever
// detaches mounts this transaction owns. Journaling to disk lets a restarted
// daemon notice transactions that never reached a terminal state.
//
// The state machine itself is pure logic and unit tested; persistence goes
// through atomic POSIX file operations.
#ifndef YG_CORE_TRANSACTION_H
#define YG_CORE_TRANSACTION_H

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "proto/isolation.pb.h"

namespace yg {
namespace core {

namespace pkg = yg::storage_isolation::v1;

// One recorded mount of a transaction. The order of the vector is the
// creation order; rollback walks it in reverse.
struct JournalEntry {
    pkg::MountOp op = pkg::MOUNT_OP_UNSPECIFIED;
    std::string source;
    std::string target;
    bool recursive = false;
};

// Pure state machine transitions. Returns false when the transition is not
// allowed; a transaction that returned false is inconsistent and the caller
// must treat it as ROLLBACK_REQUIRED.
bool TransactionTransitionAllowed(pkg::TransactionState from, pkg::TransactionState to);

class Transaction {
public:
    explicit Transaction(std::string id);

    // A transaction without an id. Used as the placeholder of containers
    // that need a default constructible value type.
    Transaction() : id_() {}

    const std::string& id() const { return id_; }
    pkg::TransactionState state() const { return state_; }
    const std::vector<JournalEntry>& journal() const { return journal_; }
    const std::string& package_name() const { return package_name_; }
    int32_t target_pid() const { return target_pid_; }
    uint64_t started_ms() const { return started_ms_; }

    void Begin(const std::string& package_name, int32_t target_pid);
    bool SetState(pkg::TransactionState next);
    void AppendMount(const JournalEntry& entry);
    void Fail(const std::string& error) { error_ = error; }
    const std::string& error() const { return error_; }

    // Serialization for the journal file. One line per record:
    //   T <id> <package> <pid> <state> <started_ms>
    //   M <op> <recursive> <source> <target>
    // Source and target are the last two fields and may contain any character
    // except a newline, which is why they are not escaped.
    std::string Serialize() const;
    static bool Deserialize(const std::string& content, Transaction& out);

private:
    std::string id_;
    std::string package_name_;
    int32_t target_pid_ = 0;
    uint64_t started_ms_ = 0;
    pkg::TransactionState state_ = pkg::TRANSACTION_UNKNOWN;
    std::vector<JournalEntry> journal_;
    std::string error_;
};

// Manages the lifetime of transactions and their journal files.
//
// The journal directory layout is:
//   <root>/transactions/<id>.tx
// Files of transactions in a terminal state (COMMITTED, ROLLED_BACK) are
// removed; everything else is reported as pending by PendingTransactions so
// startup diagnostics retain unresolved work without unmounting against stale PIDs.
class TransactionManager {
public:
    explicit TransactionManager(std::string journal_root);

    // Creates a transaction in PREPARED state.
    Transaction Begin(const std::string& package_name, int32_t target_pid);

    // Persists a transaction snapshot.
    bool Save(const Transaction& transaction);

    // Marks a transaction terminal and deletes its journal file.
    bool Finish(const std::string& transaction_id);

    // Loads transactions that never reached a terminal state.
    bool PendingTransactions(std::vector<Transaction>& out);

    // Transaction lookup for in-flight operations.
    bool Find(const std::string& transaction_id, Transaction& out) const;

    // Number of journals on disk.
    size_t journal_count() const { return loaded_.size(); }

private:
    std::string journal_root_;
    std::map<std::string, Transaction> loaded_;
};

}  // namespace core
}  // namespace yg

#endif  // YG_CORE_TRANSACTION_H
