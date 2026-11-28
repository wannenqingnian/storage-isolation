// SPDX-License-Identifier: Apache-2.0
#include "core/transaction.h"

#include <cstdio>
#include <cerrno>
#include <cctype>
#include <atomic>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <ctime>
#include <fstream>
#include <sstream>

namespace yg {
namespace core {

namespace {

std::string StateName(pkg::TransactionState state) {
    switch (state) {
        case pkg::TRANSACTION_UNKNOWN: return "UNKNOWN";
        case pkg::TRANSACTION_PREPARED: return "PREPARED";
        case pkg::TRANSACTION_APPLYING: return "APPLYING";
        case pkg::TRANSACTION_VERIFYING: return "VERIFYING";
        case pkg::TRANSACTION_COMMITTED: return "COMMITTED";
        case pkg::TRANSACTION_ROLLBACK_REQUIRED: return "ROLLBACK_REQUIRED";
        case pkg::TRANSACTION_ROLLED_BACK: return "ROLLED_BACK";
        default: return "INVALID";
    }
}

bool ParseState(const std::string& name, pkg::TransactionState& out) {
    if (name == "PREPARED") { out = pkg::TRANSACTION_PREPARED; return true; }
    if (name == "APPLYING") { out = pkg::TRANSACTION_APPLYING; return true; }
    if (name == "VERIFYING") { out = pkg::TRANSACTION_VERIFYING; return true; }
    if (name == "COMMITTED") { out = pkg::TRANSACTION_COMMITTED; return true; }
    if (name == "ROLLBACK_REQUIRED") { out = pkg::TRANSACTION_ROLLBACK_REQUIRED; return true; }
    if (name == "ROLLED_BACK") { out = pkg::TRANSACTION_ROLLED_BACK; return true; }
    return false;
}


uint64_t NowMs() {
    return static_cast<uint64_t>(time(nullptr)) * 1000;
}

std::vector<std::string> SplitLines(const std::string& content) {
    std::vector<std::string> lines;
    std::istringstream stream(content);
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty()) {
            lines.push_back(line);
        }
    }
    return lines;
}


}  // namespace

bool TransactionTransitionAllowed(pkg::TransactionState from, pkg::TransactionState to) {
    if (from == to) {
        return false;
    }
    switch (from) {
        case pkg::TRANSACTION_UNKNOWN:
            return to == pkg::TRANSACTION_PREPARED;
        case pkg::TRANSACTION_PREPARED:
            return to == pkg::TRANSACTION_APPLYING;
        case pkg::TRANSACTION_APPLYING:
            return to == pkg::TRANSACTION_VERIFYING ||
                   to == pkg::TRANSACTION_ROLLBACK_REQUIRED;
        case pkg::TRANSACTION_VERIFYING:
            return to == pkg::TRANSACTION_COMMITTED ||
                   to == pkg::TRANSACTION_ROLLBACK_REQUIRED;
        case pkg::TRANSACTION_ROLLBACK_REQUIRED:
            return to == pkg::TRANSACTION_ROLLED_BACK;
        // Terminal states are terminal.
        case pkg::TRANSACTION_COMMITTED:
        case pkg::TRANSACTION_ROLLED_BACK:
            return false;
        default:
            return false;
    }
}

Transaction::Transaction(std::string id) : id_(std::move(id)) {}

void Transaction::Begin(const std::string& package_name, int32_t target_pid) {
    package_name_ = package_name;
    target_pid_ = target_pid;
    started_ms_ = NowMs();
    state_ = pkg::TRANSACTION_PREPARED;
    journal_.clear();
}

bool Transaction::SetState(pkg::TransactionState next) {
    if (!TransactionTransitionAllowed(state_, next)) {
        return false;
    }
    state_ = next;
    return true;
}

void Transaction::AppendMount(const JournalEntry& entry) { journal_.push_back(entry); }

std::string Transaction::Serialize() const {
    std::ostringstream out;
    out << "T " << id_ << ' ' << package_name_ << ' ' << target_pid_ << ' '
        << StateName(state_) << ' ' << started_ms_ << '\n';
    for (const JournalEntry& entry : journal_) {
        // Source and target come last and are separated by a tab, so paths
        // with spaces survive the round trip.
        out << "M " << static_cast<int>(entry.op) << ' ' << (entry.recursive ? 1 : 0)
            << '\t' << entry.source << '\t' << entry.target << '\n';
    }
    if (!error_.empty()) {
        static const char hex[] = "0123456789abcdef";
        out << "E ";
        for (unsigned char c : error_) out << hex[c >> 4] << hex[c & 15];
        out << '\n';
    }
    return out.str();
}

bool Transaction::Deserialize(const std::string& content, Transaction& out) {
    Transaction parsed("");
    for (const std::string& line : SplitLines(content)) {
        if (line.compare(0, 2, "T ") == 0) {
            std::istringstream fields(line.substr(2));
            std::string state_name;
            if (!(fields >> parsed.id_ >> parsed.package_name_ >> parsed.target_pid_ >>
                  state_name >> parsed.started_ms_)) {
                return false;
            }
            if (!ParseState(state_name, parsed.state_)) {
                return false;
            }
        } else if (line.compare(0, 2, "M ") == 0) {
            // "M <op> <recursive>\t<source>\t<target>"
            const size_t first_tab = line.find('\t');
            if (first_tab == std::string::npos) {
                return false;
            }
            const size_t second_tab = line.find('\t', first_tab + 1);
            if (second_tab == std::string::npos) {
                return false;
            }
            std::istringstream fields(line.substr(2, first_tab - 2));
            int op = 0;
            int recursive = 0;
            if (!(fields >> op >> recursive)) {
                return false;
            }
            JournalEntry entry;
            entry.op = static_cast<pkg::MountOp>(op);
            entry.recursive = recursive != 0;
            entry.source = line.substr(first_tab + 1, second_tab - first_tab - 1);
            entry.target = line.substr(second_tab + 1);
            parsed.journal_.push_back(entry);
        } else if (line.compare(0, 2, "E ") == 0) {
            const auto value = line.substr(2);
            if (value.size() % 2) return false;
            const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
            for (size_t i = 0; i < value.size(); i += 2) {
                const int hi = digit(value[i]), lo = digit(value[i + 1]);
                if (hi < 0 || lo < 0) return false;
                parsed.error_ += static_cast<char>((hi << 4) | lo);
            }
        } else {
            return false;
        }
    }
    if (parsed.id_.empty()) {
        return false;
    }
    out = parsed;
    return true;
}

TransactionManager::TransactionManager(std::string journal_root)
    : journal_root_(std::move(journal_root)) {}

Transaction TransactionManager::Begin(const std::string& package_name,
                                      int32_t target_pid) {
    // Transaction id: timestamp plus a counter, collision free within one
    // daemon lifetime and sortable by age.
    static std::atomic<uint64_t> counter{0};
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%llu-%llu-%llu",
                  static_cast<unsigned long long>(time(nullptr)),
                  static_cast<unsigned long long>(getpid()),
                  static_cast<unsigned long long>(++counter));
    Transaction transaction(buffer);
    transaction.Begin(package_name, target_pid);
    return transaction;
}

namespace {
bool SafeId(const std::string& id) {
    return !id.empty() && id.size() <= 128 && id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == std::string::npos;
}
int JournalRoot(const std::string& path) {
    return open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}
}

bool TransactionManager::Save(const Transaction& transaction) {
    if (!SafeId(transaction.id())) return false;
    const int dir = JournalRoot(journal_root_);
    if (dir < 0) return false;
    const auto name = transaction.id() + ".tx";
    const auto temp = name + "." + std::to_string(getpid()) + ".tmp";
    const int fd = openat(dir, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) { close(dir); return false; }
    const auto bytes = transaction.Serialize();
    size_t offset = 0;
    bool ok = bytes.size() <= 1024 * 1024;
    while (ok && offset < bytes.size()) {
        const auto count = write(fd, bytes.data() + offset, bytes.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { ok = false; break; }
        offset += count;
    }
    if (ok) ok = fsync(fd) == 0;
    close(fd);
    if (ok) ok = renameat(dir, temp.c_str(), dir, name.c_str()) == 0 && fsync(dir) == 0;
    if (!ok) unlinkat(dir, temp.c_str(), 0);
    close(dir);
    if (ok) loaded_[transaction.id()] = transaction;
    return ok;
}

bool TransactionManager::Finish(const std::string& id) {
    if (!SafeId(id)) return false;
    const int dir = JournalRoot(journal_root_);
    if (dir < 0) return false;
    bool ok = unlinkat(dir, (id + ".tx").c_str(), 0) == 0 || errno == ENOENT;
    if (ok) ok = fsync(dir) == 0;
    close(dir);
    if (ok) loaded_.erase(id);
    return ok;
}

bool TransactionManager::PendingTransactions(std::vector<Transaction>& out) {
    out.clear();
    const int dir = JournalRoot(journal_root_);
    if (dir < 0) return errno == ENOENT;
    DIR* listing = fdopendir(dup(dir));
    if (!listing) { close(dir); return false; }
    std::map<std::string, Transaction> found;
    bool ok = true;
    size_t count = 0;
    while (const auto* item = readdir(listing)) {
        const std::string name = item->d_name;
        if (name.size() < 4 || name.substr(name.size() - 3) != ".tx") continue;
        const auto id = name.substr(0, name.size() - 3);
        if (!SafeId(id) || ++count > 256) { ok = false; break; }
        const int fd = openat(dir, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        struct stat st{};
        bool valid = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == getuid() &&
            !(st.st_mode & 0022) && st.st_size > 0 && st.st_size <= 1024 * 1024;
        std::string bytes;
        char buffer[4096];
        while (valid) {
            const auto n = read(fd, buffer, sizeof(buffer));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { if (n < 0) valid = false; break; }
            bytes.append(buffer, n);
            if (bytes.size() > 1024 * 1024) valid = false;
        }
        if (fd >= 0) close(fd);
        Transaction transaction;
        if (!valid || !Transaction::Deserialize(bytes, transaction) || transaction.id() != id) { ok = false; continue; }
        if (transaction.state() == pkg::TRANSACTION_COMMITTED || transaction.state() == pkg::TRANSACTION_ROLLED_BACK) continue;
        found[id] = transaction;
        out.push_back(transaction);
    }
    closedir(listing);
    close(dir);
    loaded_ = std::move(found);
    return ok;
}

bool TransactionManager::Find(const std::string& id, Transaction& out) const {
    const auto it = loaded_.find(id);
    if (it == loaded_.end()) return false;
    out = it->second;
    return true;
}

}  // namespace core
}  // namespace yg
