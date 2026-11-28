// SPDX-License-Identifier: Apache-2.0
#include "core/procfs.h"

#include <cctype>
#include <cstdlib>
#include <sstream>

namespace yg {
namespace core {
namespace procfs {

namespace {

std::vector<std::string> SplitBySpace(const std::string& text) {
    std::vector<std::string> parts;
    std::string current;
    for (char c : text) {
        if (c == ' ') {
            if (!current.empty()) {
                parts.push_back(current);
                current.clear();
            }
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) {
        parts.push_back(current);
    }
    return parts;
}

}  // namespace

bool ParseStatStartTime(const std::string& stat_content, uint64_t& out_starttime) {
    // Format: pid (comm) state ppid ... The comm field can itself contain
    // spaces and parentheses, so parsing starts after the last ')'.
    const size_t close = stat_content.rfind(')');
    if (close == std::string::npos || close + 2 > stat_content.size()) {
        return false;
    }

    const std::vector<std::string> fields =
        SplitBySpace(stat_content.substr(close + 2));
    // After the comm field: state(1) ppid(2) pgrp(3) session(4) tty_nr(5)
    // tpgid(6) flags(7) minflt(8) cminflt(9) majflt(10) cmajflt(11)
    // utime(12) stime(13) cutime(14) cstime(15) priority(16) nice(17)
    // num_threads(18) itrealvalue(19) starttime(20) ...
    // So starttime is field 20 after the closing paren, i.e. index 19.
    if (fields.size() < 20) {
        return false;
    }

    char* end = nullptr;
    const unsigned long long value = strtoull(fields[19].c_str(), &end, 10);
    if (end == nullptr || *end != '\0') {
        return false;
    }
    out_starttime = static_cast<uint64_t>(value);
    return true;
}

bool ParseCmdlineFirst(const std::string& cmdline_content, std::string& out_command) {
    const size_t end = cmdline_content.find('\0');
    if (end == std::string::npos) {
        // No NUL at all: treat the whole content (minus trailing newline)
        // as the command.
        std::string trimmed = cmdline_content;
        while (!trimmed.empty() && (trimmed.back() == '\n' || trimmed.back() == '\0')) {
            trimmed.pop_back();
        }
        if (trimmed.empty()) {
            return false;
        }
        out_command = trimmed;
        return true;
    }
    if (end == 0) {
        return false;
    }
    out_command = cmdline_content.substr(0, end);
    return true;
}

bool ProcessNameMatchesPackage(const std::string& command,
                               const std::string& package_name) {
    if (command.empty() || package_name.empty()) return false;
    if (command == package_name) return true;
    return command.size() > package_name.size() &&
           command.compare(0, package_name.size(), package_name) == 0 &&
           command[package_name.size()] == ':';
}

bool ParseStatusUidGid(const std::string& status_content, int32_t& out_uid,
                       int32_t& out_gid) {
    std::istringstream stream(status_content);
    std::string line;
    bool have_uid = false;
    bool have_gid = false;
    while (std::getline(stream, line)) {
        // Lines look like "Uid:\t10245\t10245\t10245\t10245".
        if (line.compare(0, 5, "Uid:\t") == 0) {
            std::istringstream values(line.substr(5));
            long uid = 0;
            if (values >> uid) {
                out_uid = static_cast<int32_t>(uid);
                have_uid = true;
            }
        } else if (line.compare(0, 5, "Gid:\t") == 0) {
            std::istringstream values(line.substr(5));
            long gid = 0;
            if (values >> gid) {
                out_gid = static_cast<int32_t>(gid);
                have_gid = true;
            }
        }
    }
    return have_uid && have_gid;
}

bool ParseNsInode(const std::string& ns_link, uint64_t& out_inode) {
    // Format: "mnt:[4026531840]"
    const size_t open = ns_link.find('[');
    const size_t close = ns_link.find(']', open);
    if (open == std::string::npos || close == std::string::npos || close <= open + 1) {
        return false;
    }
    const std::string digits = ns_link.substr(open + 1, close - open - 1);
    if (digits.empty()) {
        return false;
    }
    for (char c : digits) {
        if (!std::isdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    out_inode = strtoull(digits.c_str(), nullptr, 10);
    return true;
}

std::string UnescapeMountField(const std::string& field) {
    std::string out;
    out.reserve(field.size());
    for (size_t i = 0; i < field.size(); ++i) {
        if (field[i] == '\\' && i + 3 < field.size() + 1 &&
            field[i + 1] == '0' && field[i + 2] == '4' && field[i + 3] == '0') {
            out.push_back(' ');
            i += 3;
        } else if (field[i] == '\\' && i + 3 < field.size() + 1 &&
                   field[i + 1] == '0' && field[i + 2] == '1' && field[i + 3] == '1') {
            out.push_back('\t');
            i += 3;
        } else if (field[i] == '\\' && i + 3 < field.size() + 1 &&
                   field[i + 1] == '0' && field[i + 2] == '1' && field[i + 3] == '2') {
            out.push_back('\n');
            i += 3;
        } else if (field[i] == '\\' && i + 3 < field.size() + 1 &&
                   field[i + 1] == '1' && field[i + 2] == '3' && field[i + 3] == '4') {
            out.push_back('\\');
            i += 3;
        } else {
            out.push_back(field[i]);
        }
    }
    return out;
}

bool ParseMountInfoLine(const std::string& line, MountInfoEntry& out_entry) {
    if (line.empty()) {
        return false;
    }

    // The optional fields end at the " - " separator; everything after it is
    // fstype, source, super options.
    const size_t dash = line.find(" - ");
    if (dash == std::string::npos) {
        return false;
    }

    std::vector<std::string> head = SplitBySpace(line.substr(0, dash));
    std::vector<std::string> tail = SplitBySpace(line.substr(dash + 3));

    // id parent dev root mountpoint [options...] at least 6 fields before
    // the optional ones.
    if (head.size() < 6 || tail.size() < 3) {
        return false;
    }

    char* end = nullptr;
    const long id = strtol(head[0].c_str(), &end, 10);
    if (end == nullptr || *end != '\0') {
        return false;
    }
    end = nullptr;
    const long parent = strtol(head[1].c_str(), &end, 10);
    if (end == nullptr || *end != '\0') {
        return false;
    }

    out_entry.id = static_cast<int32_t>(id);
    out_entry.parent = static_cast<int32_t>(parent);
    out_entry.device = head[2];
    out_entry.root = UnescapeMountField(head[3]);
    out_entry.mount_point = UnescapeMountField(head[4]);
    out_entry.options = head[5];
    out_entry.fstype = tail[0];
    out_entry.source = UnescapeMountField(tail[1]);
    out_entry.super_options = UnescapeMountField(tail[2]);
    return true;
}

bool ParseMountInfo(const std::string& content, std::vector<MountInfoEntry>& out_entries) {
    out_entries.clear();
    std::istringstream stream(content);
    std::string line;
    while (std::getline(stream, line)) {
        if (line.empty()) {
            continue;
        }
        MountInfoEntry entry;
        if (!ParseMountInfoLine(line, entry)) {
            return false;
        }
        out_entries.push_back(entry);
    }
    return true;
}

bool HasMountAt(const std::vector<MountInfoEntry>& entries,
                const std::string& mount_point, const std::string& root_prefix) {
    for (const MountInfoEntry& entry : entries) {
        if (entry.mount_point != mount_point) {
            continue;
        }
        if (!root_prefix.empty() && entry.root.compare(0, root_prefix.size(), root_prefix) != 0) {
            continue;
        }
        return true;
    }
    return false;
}

bool FindContainingMount(const std::vector<MountInfoEntry>& entries,
                          const std::string& path, std::string& out_mount_point) {
    std::string best;
    for (const MountInfoEntry& entry : entries) {
        const std::string& mount_point = entry.mount_point;
        if (mount_point.empty()) {
            continue;
        }
        // "/" covers everything.
        const bool covers =
            mount_point == "/" ||
            (path.size() >= mount_point.size() &&
             path.compare(0, mount_point.size(), mount_point) == 0 &&
             (path.size() == mount_point.size() || path[mount_point.size()] == '/'));
        if (!covers) {
            continue;
        }
        if (mount_point.size() > best.size()) {
            best = mount_point;
        }
    }
    if (best.empty()) {
        return false;
    }
    out_mount_point = best;
    return true;
}

}  // namespace procfs
}  // namespace core
}  // namespace yg
