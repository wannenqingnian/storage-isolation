// SPDX-License-Identifier: Apache-2.0
#include "provider_policy.h"

#include <jni.h>

#include <algorithm>
#include <utility>
#include <vector>

#include "core/policy.h"

namespace yg {
namespace {
namespace pkg = storage_isolation::v1;

bool NormalizeRelative(const std::string& input, std::string* output) {
    if (input.find('\0') != std::string::npos) return false;
    std::string value = input;
    while (!value.empty() && value.front() == '/') value.erase(value.begin());
    while (!value.empty() && value.back() == '/') value.pop_back();
    size_t start = 0;
    while (start <= value.size()) {
        const size_t end = value.find('/', start);
        const size_t length = (end == std::string::npos ? value.size() : end) - start;
        const auto part = value.substr(start, length);
        if (part == "." || part == "..") return false;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    *output = std::move(value);
    return true;
}

bool Within(const std::string& root, const std::string& path) {
    return !root.empty() && (path == root ||
        (path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
         path[root.size()] == '/'));
}

bool CoversAnyWritable(const pkg::IsolationPolicy& policy, const std::vector<std::string>& roots) {
    for (const auto& root : roots) {
        if (core::PolicyAllowsWritableRelativePath(policy, root)) return true;
    }
    return false;
}

bool CoversAll(const pkg::IsolationPolicy& policy, const std::vector<std::string>& roots) {
    for (const auto& root : roots) {
        if (!core::PolicyAllowsRelativePath(policy, root)) return false;
    }
    return true;
}

std::vector<std::string> MediaRoots(const std::string& uri) {
    const std::string prefix = "content://media/";
    if (uri.rfind(prefix, 0) != 0) return {};
    const auto path = uri.substr(prefix.size(), uri.find_first_of("?#") - prefix.size());
    const auto volume_end = path.find('/');
    if (volume_end == 0 || volume_end == std::string::npos) return {};
    const auto category_end = path.find('/', volume_end + 1);
    const auto category = path.substr(volume_end + 1, category_end - volume_end - 1);
    if (category == "images") {
        return {"DCIM", "Pictures"};
    }
    if (category == "video") {
        return {"DCIM", "Movies"};
    }
    if (category == "audio") {
        return {"Music", "Ringtones", "Alarms", "Notifications", "Podcasts", "Audiobooks"};
    }
    if (category == "downloads") {
        return {"Download"};
    }
    if (category == "file") {
        return {"DCIM", "Pictures", "Movies", "Download", "Documents"};
    }
    if (category == "files") {
        return {"Download", "Documents"};
    }
    return {};
}

bool RelativeFromAbsolute(const std::string& path, int user_id, std::string* relative) {
    const auto marker = "/storage/emulated/" + std::to_string(user_id) + "/";
    if (path.rfind(marker, 0) != 0) return false;
    return NormalizeRelative(path.substr(marker.size()), relative);
}

bool DownloadPath(const std::string& value, std::string* path) {
    if (value.rfind("file://", 0) != 0) { *path = value; return true; }
    const auto encoded = value.substr(7, value.find_first_of("?#", 7) - 7);
    path->clear();
    const auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < encoded.size(); ++i) {
        char c = encoded[i];
        if (c == '%') {
            if (i + 2 >= encoded.size()) return false;
            const int high = hex(encoded[i + 1]), low = hex(encoded[i + 2]);
            if (high < 0 || low < 0) return false;
            c = static_cast<char>((high << 4) | low);
            i += 2;
        }
        if (c == '\0') return false;
        path->push_back(c);
    }
    return true;
}

std::string FileUri(const std::string& path) {
    static const char hex[] = "0123456789ABCDEF";
    std::string uri = "file://";
    for (unsigned char c : path) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            uri.push_back(static_cast<char>(c));
        } else {
            uri.push_back('%'); uri.push_back(hex[c >> 4]); uri.push_back(hex[c & 15]);
        }
    }
    return uri;
}

std::string ContentAuthority(const std::string& uri) {
    if (uri.rfind("content://", 0) != 0) return {};
    const auto end = uri.find_first_of("/?#", 10);
    std::string authority;
    return DownloadPath("file://" + uri.substr(10, end - 10), &authority) ? authority : std::string();
}

ProviderDecision Deny(std::string reason) {
    ProviderDecision decision;
    decision.allowed = false;
    decision.reason = std::move(reason);
    return decision;
}

ProviderDecision Allow() {
    return ProviderDecision{};
}
}  // namespace

bool IsMediaDocumentUri(const std::string& uri) {
    const std::string authority = "content://com.android.providers.media.documents";
    return uri == authority || uri.rfind(authority + "/", 0) == 0;
}

bool IsExternalStorageDocumentUri(const std::string& uri) {
    const auto authority = ContentAuthority(uri);
    const auto at = authority.rfind('@');
    return authority.substr(at == std::string::npos ? 0 : at + 1) == "com.android.externalstorage.documents";
}

bool PrimaryStorageDocumentIdPath(const std::string& id, int user_id, std::string* path) {
    if (path == nullptr) return false;
    path->clear();
    if (user_id < 0 || id.rfind("primary:", 0) != 0) return false;
    const auto relative = id.substr(8);
    std::string normalized;
    if (relative.find("//") != std::string::npos || !NormalizeRelative(relative, &normalized) || relative != normalized) return false;
    *path = "/storage/emulated/" + std::to_string(user_id) + (relative.empty() ? "" : "/" + relative);
    return true;
}

bool IsExternalStorageListingUri(const std::string& uri, int user_id) {
    const auto authority = ContentAuthority(uri);
    if (user_id < 0 || (authority != "com.android.externalstorage.documents" &&
        authority != std::to_string(user_id) + "@com.android.externalstorage.documents")) return false;
    const auto start = uri.find_first_of("/?#", 10);
    if (start == std::string::npos || uri[start] != '/') return false;
    const auto plain = uri.substr(0, uri.find_first_of("?#"));
    const auto suffix = plain.substr(start + 1);
    if (suffix == "root" || suffix == "root/primary/search" || suffix == "root/primary/recent") return true;
    if (suffix.size() < 9 || suffix.compare(suffix.size() - 9, 9, "/children") != 0 ||
        (suffix.rfind("document/", 0) != 0 && suffix.find("/document/") == std::string::npos)) return false;
    std::string parent;
    return PrimaryStorageDocumentPath(plain.substr(0, plain.size() - 9), user_id, &parent);
}

bool ExternalStoragePathAllowed(const pkg::IsolationPolicy& policy, const std::string& path, bool navigation, bool writing) {
    const auto user = std::to_string(policy.user_id());
    for (const auto& root : {"/storage/emulated/" + user, "/data/media/" + user,
                            "/mnt/user/" + user + "/emulated/" + user}) {
        std::string relative;
        if (path != root) {
            if (path.rfind(root + "/", 0) != 0 || !NormalizeRelative(path.substr(root.size() + 1), &relative)) continue;
        }
        return writing ? core::PolicyAllowsWritableRelativePath(policy, relative)
                       : core::PolicyAllowsRelativePath(policy, relative, navigation);
    }
    return false;
}

ProviderKind ClassifyProviderUri(const std::string& uri) {
    if (IsExternalStorageDocumentUri(uri)) return ProviderKind::kExternalStorage;
    if (IsMediaDocumentUri(uri) || uri == "content://media" || uri.rfind("content://media/", 0) == 0) {
        return ProviderKind::kMedia;
    }
    if (uri == "content://downloads" || uri.rfind("content://downloads/", 0) == 0 ||
        uri == "content://com.android.providers.downloads.documents" ||
        uri.rfind("content://com.android.providers.downloads.documents/", 0) == 0) {
        return ProviderKind::kDownloads;
    }
    return ProviderKind::kNone;
}

bool DownloadDocumentPath(const std::string& uri, int user_id, std::string* path) {
    path->clear();
    const std::string prefix = "content://com.android.providers.downloads.documents/";
    if (uri.rfind(prefix, 0) != 0 || user_id < 0) return false;
    const auto suffix = uri.substr(prefix.size(), uri.find_first_of("?#") - prefix.size());
    const auto resolve = [&](const std::string& id, std::string* absolute) {
        std::string decoded, relative;
        if (!DownloadPath("file://" + id, &decoded) || decoded.rfind("raw:", 0) != 0 ||
            !RelativeFromAbsolute(decoded.substr(4), user_id, &relative) || relative.empty()) return false;
        *absolute = "/storage/emulated/" + std::to_string(user_id) + "/" + relative;
        return true;
    };
    if (suffix.rfind("document/", 0) == 0) {
        const auto id = suffix.substr(9);
        return id.find('/') == std::string::npos && resolve(id, path);
    }
    if (suffix.rfind("tree/", 0) != 0) return false;
    const auto separator = suffix.find("/document/", 5);
    if (separator == std::string::npos) return false;
    const auto tree_id = suffix.substr(5, separator - 5);
    const auto id = suffix.substr(separator + 10);
    std::string tree, target;
    if (tree_id.find('/') != std::string::npos || id.find('/') != std::string::npos ||
        !resolve(tree_id, &tree) || !resolve(id, &target) || !Within(tree, target)) return false;
    *path = std::move(target);
    return true;
}

bool PrimaryStorageDocumentPath(const std::string& uri, int user_id, std::string* path) {
    if (path == nullptr) return false;
    path->clear();
    if (user_id < 0) return false;
    const auto authority = ContentAuthority(uri);
    if (authority != "com.android.externalstorage.documents" &&
        authority != std::to_string(user_id) + "@com.android.externalstorage.documents") return false;
    const auto start = uri.find_first_of("/?#", 10);
    if (start == std::string::npos || uri[start] != '/') return false;
    const auto suffix = uri.substr(start + 1, uri.find_first_of("?#", start + 1) - start - 1);
    const auto resolve = [&](const std::string& id, std::string* absolute) {
        if (id.find('/') != std::string::npos) return false;
        std::string decoded;
        return DownloadPath("file://" + id, &decoded) && PrimaryStorageDocumentIdPath(decoded, user_id, absolute);
    };
    if (suffix.rfind("document/", 0) == 0) return resolve(suffix.substr(9), path);
    if (suffix.rfind("tree/", 0) != 0) return false;
    const auto separator = suffix.find("/document/", 5);
    if (separator == std::string::npos) return resolve(suffix.substr(5), path);
    std::string tree, target;
    if (!resolve(suffix.substr(5, separator - 5), &tree) ||
        !resolve(suffix.substr(separator + 10), &target) || !Within(tree, target)) return false;
    *path = std::move(target);
    return true;
}

std::string DownloadDocumentQueryUri(const std::string& uri) {
    const std::string prefix = "content://com.android.providers.downloads.documents/document/";
    if (uri.rfind(prefix, 0) != 0) return {};
    const auto encoded = uri.substr(prefix.size(), uri.find_first_of("?#") - prefix.size());
    if (encoded.find('/') != std::string::npos) return {};
    std::string id;
    if (!DownloadPath("file://" + encoded, &id)) return {};
    const bool media = id.rfind("msf:", 0) == 0;
    if (media) id.erase(0, 4);
    if (id.empty() || id.find_first_not_of("0123456789") != std::string::npos) return {};
    const auto first = id.find_first_not_of('0');
    if (first == std::string::npos) return {};
    id.erase(0, first);
    if (id.size() > 19 || (id.size() == 19 && id > "9223372036854775807")) return {};
    return (media ? "content://media/external/downloads/" : "content://downloads/all_downloads/") + id;
}

std::string MediaDocumentQueryUri(const std::string& uri) {
    const std::string prefix = "content://com.android.providers.media.documents/document/";
    if (uri.rfind(prefix, 0) != 0) return {};
    const auto encoded = uri.substr(prefix.size(), uri.find_first_of("?#") - prefix.size());
    if (encoded.find('/') != std::string::npos) return {};
    std::string decoded;
    if (!DownloadPath("file://" + encoded, &decoded)) return {};
    const auto colon = decoded.find(':');
    if (colon == std::string::npos) return {};
    const auto type = decoded.substr(0, colon);
    const std::string collection = type == "image" ? "images" :
        type == "video" ? "video" : type == "audio" ? "audio" : type == "document" ? "file" : "";
    if (collection.empty()) return {};
    auto id = decoded.substr(colon + 1);
    if (id.empty() || id.find_first_not_of("0123456789") != std::string::npos) return {};
    const auto first = id.find_first_not_of('0');
    if (first == std::string::npos) return {};
    id.erase(0, first);
    if (id.size() > 19 || (id.size() == 19 && id > "9223372036854775807")) return {};
    return "content://media/external/" + collection + (type == "document" ? "/" : "/media/") + id;
}

bool MediaDocumentDirectoryQuery(const std::string& id, const pkg::IsolationPolicy& policy,
                                  std::string* uri, std::string* selection) {
    if (uri == nullptr || selection == nullptr) return false;
    uri->clear(); selection->clear();
    const auto colon = id.find(':');
    const auto type = id.substr(0, colon);
    std::string collection, column;
    if (type == "images_root" || type == "images_bucket") { collection = "images/media"; column = "bucket_id"; }
    else if (type == "videos_root" || type == "videos_bucket") { collection = "video/media"; column = "bucket_id"; }
    else if (type == "audio_root" || type == "artist" || type == "album") {
        collection = "audio/media"; column = type == "artist" ? "artist_id" : "album_id";
    } else if (type == "documents_root" || type == "documents_bucket") { collection = "file"; column = "bucket_id"; }
    else return false;
    const bool root = type == "images_root" || type == "videos_root" || type == "audio_root" || type == "documents_root";
    std::string predicate = ProviderDirectorySelection(policy, ProviderKind::kMedia);
    if (type == "documents_root" || type == "documents_bucket") predicate = "(" + predicate + ") AND media_type=6";
    if (root) {
        if (colon != std::string::npos) return false;
    } else {
        if (colon == std::string::npos) return false;
        auto number = id.substr(colon + 1);
        const bool negative = !number.empty() && number[0] == '-';
        auto digits = negative ? number.substr(1) : number;
        if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos) return false;
        const auto first = digits.find_first_not_of('0');
        digits = first == std::string::npos ? "0" : digits.substr(first);
        if (digits.size() > 19 || (digits.size() == 19 && digits > (negative ? "9223372036854775808" : "9223372036854775807"))) return false;
        predicate = "(" + predicate + ") AND " + column + "=" + (negative ? "-" : "") + digits;
    }
    *uri = "content://media/external/" + collection;
    *selection = std::move(predicate);
    return true;
}

bool IsMediaDocumentListingUri(const std::string& uri) {
    const std::string prefix = "content://com.android.providers.media.documents/";
    if (uri.rfind(prefix, 0) != 0) return false;
    const auto path = uri.substr(prefix.size(), uri.find_first_of("?#") - prefix.size());
    std::string encoded;
    if (path.rfind("document/", 0) == 0 && path.size() > 18 && path.compare(path.size() - 9, 9, "/children") == 0) {
        encoded = path.substr(9, path.size() - 18);
    } else if (path.rfind("root/", 0) == 0) {
        const auto slash = path.find('/', 5);
        if (slash == std::string::npos || (path.substr(slash) != "/recent" && path.substr(slash) != "/search")) return false;
        encoded = path.substr(5, slash - 5);
    } else return false;
    if (encoded.find('/') != std::string::npos) return false;
    std::string id, target, selection;
    return DownloadPath("file://" + encoded, &id) && MediaDocumentDirectoryQuery(id, pkg::IsolationPolicy{}, &target, &selection);
}

std::string MediaDocumentDirectoryId(const std::string& uri) {
    const std::string prefix = "content://com.android.providers.media.documents/document/";
    if (uri.rfind(prefix, 0) != 0) return {};
    const auto encoded = uri.substr(prefix.size(), uri.find_first_of("?#") - prefix.size());
    if (encoded.find('/') != std::string::npos) return {};
    std::string id, target, selection;
    return DownloadPath("file://" + encoded, &id) && MediaDocumentDirectoryQuery(id, pkg::IsolationPolicy{}, &target, &selection) ? id : std::string();
}

// SAF directory listings are row-level policy decisions made on the reply.
bool IsDocumentListingUri(const std::string& uri) {
    const std::string authority = "content://com.android.providers.downloads.documents/";
    if (uri.rfind(authority, 0) == 0) {
        const auto path = uri.substr(authority.size(), uri.find_first_of("?#") - authority.size());
        std::vector<std::string> parts;
        size_t start = 0;
        while (start <= path.size()) {
            const auto end = path.find('/', start);
            parts.push_back(path.substr(start, end - start));
            if (end == std::string::npos) break;
            start = end + 1;
        }
        if (parts.size() == 3 && parts[0] == "document" && !parts[1].empty()) return parts[2] == "children";
        if (parts.size() == 5 && parts[0] == "tree" && !parts[1].empty() &&
            parts[2] == "document" && !parts[3].empty()) return parts[4] == "children";
        if (parts.size() >= 2 && parts[0] == "root" &&
            (parts[1] == "downloads" || parts[1] == "root")) {
            return parts.size() == 2 || (parts.size() == 3 &&
                (parts[2] == "search" || parts[2] == "recent" || parts[2] == "children"));
        }
        return false;
    }
    if (uri.rfind("content://downloads/root/", 0) == 0) {
        const auto path = uri.substr(25, uri.find_first_of("?#") - 25);
        const auto slash = path.find('/', 1);
        const auto tail = slash == std::string::npos ? std::string() : path.substr(slash + 1);
        return tail == "search" || tail == "recent";
    }
    return false;
}
std::string ProviderDirectorySelection(const pkg::IsolationPolicy& policy, ProviderKind kind, bool writing) {
    std::vector<std::string> allowed;
    std::vector<std::string> excluded;
    for (const auto& rule : policy.whitelist_dirs()) {
        if (rule.empty()) continue;
        if (rule.front() == '!') excluded.push_back(rule.substr(1));
        else allowed.push_back(rule);
    }
    for (const auto& rule : policy.readonly_dirs()) if (!rule.empty()) {
        if (writing) excluded.push_back(rule); else allowed.push_back(rule);
    }
    const auto saved = kind == ProviderKind::kMedia
        ? policy.provider().media_target_dir()
        : policy.provider().download_target_dir();
    if (!saved.empty()) allowed.push_back(saved);

    std::vector<std::string> normalized_allowed;
    std::vector<std::string> normalized_excluded;
    const auto normalize = [kind, user_id = policy.user_id()](const std::string& input) {
        std::string value;
        if (!NormalizeRelative(input, &value) || value.empty()) return std::string();
        if (kind == ProviderKind::kDownloads) {
            value = "/storage/emulated/" + std::to_string(user_id) + "/" + value;
        }
        return value;
    };
    for (const auto& rule : allowed) {
        const auto value = normalize(rule);
        if (!value.empty() && std::find(normalized_allowed.begin(), normalized_allowed.end(), value) == normalized_allowed.end()) {
            normalized_allowed.push_back(value);
        }
    }
    for (const auto& rule : excluded) {
        const auto value = normalize(rule);
        if (!value.empty() && std::find(normalized_excluded.begin(), normalized_excluded.end(), value) == normalized_excluded.end()) {
            normalized_excluded.push_back(value);
        }
    }
    if (normalized_allowed.empty()) return "0";

    const std::string column = kind == ProviderKind::kMedia ? "relative_path" : "_data";
    const auto sql_quote = [](const std::string& text) {
        std::string literal = "'";
        for (char c : text) { literal.push_back(c); if (c == '\'') literal.push_back('\''); }
        return literal + "'";
    };
    const auto glob_quote = [sql_quote](const std::string& text) {
        std::string escaped;
        for (char c : text) {
            if (c == '[') escaped += "[[]";
            else escaped.push_back(c);
        }
        return sql_quote(escaped);
    };

    std::string selection = "(";
    std::string pending = "(";
    for (const auto& directory : normalized_allowed) {
        if (selection.size() > 1) selection += " OR ";
        if (core::HasPathWildcard(directory)) {
            selection += column + " GLOB " + glob_quote(directory);
        } else {
            const auto literal = sql_quote(directory + "/");
            selection += "substr(" + column + ",1,length(" + literal + "))=" + literal;
        }
        if (kind == ProviderKind::kDownloads && !core::HasPathWildcard(directory)) {
            const auto hint = sql_quote(FileUri(directory + "/"));
            if (pending.size() > 1) pending += " OR ";
            pending += "substr(hint,1,length(" + hint + "))=" + hint;
        }
    }
    std::string exclusion;
    for (const auto& directory : normalized_excluded) {
        if (!exclusion.empty()) exclusion += " OR ";
        if (core::HasPathWildcard(directory)) {
            exclusion += column + " GLOB " + glob_quote(directory);
        } else {
            const auto literal = sql_quote(directory + "/");
            exclusion += "substr(" + column + ",1,length(" + literal + "))=" + literal;
        }
    }
    if (!exclusion.empty()) selection = "(" + selection + ") AND NOT (" + exclusion + ")";
    if (kind == ProviderKind::kDownloads) {
        // DownloadProvider canonicalizes file destinations before storing hint.
        // Reject non-canonical escape forms before using a not-yet-created file's hint.
        return "(" + selection +
            " AND instr(_data,'/../')=0 AND instr(_data,'/./')=0"
            " OR (_data IS NULL AND " + pending +
            ") AND instr(lower(hint),'%2e')=0 AND instr(lower(hint),'%2f')=0"
            " AND instr(lower(hint),'%00')=0 AND instr(hint,'/../')=0"
            " AND instr(hint,'/./')=0 AND instr(hint,'?')=0 AND instr(hint,'#')=0))";
    }
    return selection + ")";
}

bool CombineMediaSelection(const std::string& original, const std::string& directories, std::string* result) {
    int depth = 0;
    char quote = 0;
    for (size_t i = 0; i < original.size(); ++i) {
        const char c = original[i];
        if (c == '\0') return false;
        if (quote) {
            if (c == quote) {
                if (i + 1 < original.size() && original[i + 1] == quote) ++i;
                else quote = 0;
            }
        } else if (c == '\'' || c == '"' || c == '`' || c == '[') quote = c == '[' ? ']' : c;
        else if (c == '(') ++depth;
        else if (c == ')' && --depth < 0) return false;
        else if (c == ';' || (i + 1 < original.size() &&
                 ((c == '-' && original[i + 1] == '-') || (c == '/' && original[i + 1] == '*')))) return false;
    }
    if (quote || depth) return false;
    *result = original.empty() ? directories : "(" + directories + ") AND (" + original + ")";
    return true;
}

bool ProviderDescriptorAllowed(const pkg::IsolationPolicy& policy, ProviderKind kind, const std::string& path, bool writing) {
    if (kind == ProviderKind::kExternalStorage) return ExternalStoragePathAllowed(policy, path, false, writing);
    if (kind == ProviderKind::kNone) return false;
    const auto user = std::to_string(policy.user_id());
    for (const auto& root : {"/storage/emulated/" + user + "/", "/data/media/" + user + "/",
                            "/mnt/user/" + user + "/emulated/" + user + "/"}) {
        if (path.rfind(root, 0) != 0) continue;
        const auto relative = path.substr(root.size());
        const auto slash = relative.rfind('/');
        if (slash == std::string::npos) return false;
        ProviderRequest request;
        request.kind = kind; request.action = ProviderAction::kOpen;
        request.mode = writing ? "rw" : "r";
        request.relative_path = relative.substr(0, slash);
        return EvaluateProviderRequest(policy, request).allowed;
    }
    return false;
}

ProviderDecision EvaluateProviderRequest(
    const pkg::IsolationPolicy& policy, const ProviderRequest& request) {
    const bool writing = request.action == ProviderAction::kOpen && !request.mode.empty() && request.mode != "r";
    if (request.kind == ProviderKind::kExternalStorage) {
        if (request.action == ProviderAction::kQuery && IsExternalStorageListingUri(request.uri, policy.user_id())) {
            return request.query_filtered ? Allow() : Deny("external storage listing requires row filtering");
        }
        if (request.action != ProviderAction::kQuery && request.action != ProviderAction::kGetType && request.action != ProviderAction::kOpen) {
            return Deny("unsupported direct external storage mutation");
        }
        std::string path;
        if (!PrimaryStorageDocumentPath(request.uri, policy.user_id(), &path)) return Deny("unsupported external storage document");
        const bool navigation = request.action != ProviderAction::kOpen;
        if (!ExternalStoragePathAllowed(policy, path, navigation, writing) ||
            (!request.data_path.empty() && !ExternalStoragePathAllowed(policy, request.data_path, false, writing))) {
            return Deny("external storage document is outside whitelist");
        }
        return Allow();
    }
    if (request.kind == ProviderKind::kNone ||
        request.action == ProviderAction::kGetType) {
        return Allow();
    }

    if (request.kind == ProviderKind::kMedia) {
        if (IsMediaDocumentUri(request.uri)) {
            if (request.action == ProviderAction::kQuery) {
                // Root categories contain no file or directory rows.
                if (request.uri.substr(0, request.uri.find_first_of("?#")) == "content://com.android.providers.media.documents/root") return Allow();
                if (!MediaDocumentDirectoryId(request.uri).empty()) return request.query_filtered
                    ? Allow() : Deny("media document directory has no accessible files");
            }
            if (MediaDocumentQueryUri(request.uri).empty()) return Deny("unsupported media document");
            if (request.action != ProviderAction::kQuery && request.action != ProviderAction::kOpen) {
                return Deny("unsupported direct media document mutation");
            }
            if (!request.data_path.empty()) return ProviderDescriptorAllowed(policy, ProviderKind::kMedia, request.data_path, writing)
                ? Allow() : Deny("media document is outside accessible folders");
        }
        const auto roots = MediaRoots(request.uri);
        if (request.action == ProviderAction::kQuery || request.action == ProviderAction::kDelete) {
            if (roots.empty()) return Deny("unsupported media query");
            if (request.query_filtered) return Allow();
            if (request.action == ProviderAction::kDelete) return Deny("media delete requires directory filtering");
            return CoversAll(policy, roots)
                ? Allow()
                : Deny("media query can expose a non-accessible folder");
        }
        if (request.action == ProviderAction::kOpen) {
            std::string directory;
            if (!NormalizeRelative(request.relative_path, &directory) || directory.empty()) {
                return Deny("cannot resolve media file directory");
            }
            if (writing && core::PolicyPathIsReadOnly(policy, directory)) return Deny("read-only media directory");
            if (core::PolicyAllowsRelativePath(policy, directory)) return Allow();
            std::string saved;
            if (NormalizeRelative(policy.provider().media_target_dir(), &saved) && Within(saved, directory)) return Allow();
            return Deny("media file is outside accessible folders");
        }

        std::string target;
        if (!NormalizeRelative(request.relative_path, &target)) {
            return Deny("invalid media target");
        }
        if (target.empty() &&
            !RelativeFromAbsolute(request.data_path, policy.user_id(), &target)) {
            target.clear();
        }
        if (!target.empty()) {
            if (core::PolicyPathIsReadOnly(policy, target)) return Deny("read-only media target");
            if (core::PolicyAllowsWritableRelativePath(policy, target)) return Allow();
            std::string redirect;
            if (!NormalizeRelative(policy.provider().media_target_dir(), &redirect)) {
                return Deny("invalid configured media target");
            }
            if (!redirect.empty() && !request.relative_path.empty()) {
                auto decision = Allow();
                decision.rewrite_target = true;
                decision.target = redirect;
                decision.reason = "media target redirected";
                return decision;
            }
            return Deny("media target is outside accessible folders");
        }
        if (!roots.empty() && CoversAll(policy, roots)) return Allow();
        return Deny("media insert has no redirectable RELATIVE_PATH");
    }

    if (request.action == ProviderAction::kQuery) {
        const auto uri = request.uri.substr(0, request.uri.find_first_of("?#"));
        if (uri == "content://com.android.providers.downloads.documents/root" ||
            uri == "content://com.android.providers.downloads.documents/document/downloads") return Allow();
    }
    const auto accessible_download = [&](const std::string& path) {
        if (writing && core::PolicyPathIsReadOnly(policy, path)) return false;
        if (core::PolicyAllowsRelativePath(policy, path)) return true;
        std::string configured;
        return NormalizeRelative(policy.provider().download_target_dir(), &configured) &&
            Within(configured, path);
    };
    const auto writable_download = [&](const std::string& path) {
        if (core::PolicyPathIsReadOnly(policy, path)) return false;
        if (core::PolicyAllowsWritableRelativePath(policy, path)) return true;
        std::string configured;
        return NormalizeRelative(policy.provider().download_target_dir(), &configured) &&
            Within(configured, path);
    };
    if (request.action == ProviderAction::kOpen) {
        if (request.relative_path.empty()) {
            std::string path;
            return RelativeFromAbsolute(request.data_path, policy.user_id(), &path) && accessible_download(path)
                ? Allow() : Deny("cannot resolve an accessible download file");
        }
        std::string directory;
        return NormalizeRelative(request.relative_path, &directory) && accessible_download(directory)
            ? Allow() : Deny("download file is outside accessible folders");
    }
    if (request.action == ProviderAction::kQuery || request.action == ProviderAction::kDelete) {
        const auto uri = request.uri.substr(0, request.uri.find_first_of("?#"));
        for (const auto& name : {"my_downloads", "all_downloads"}) {
            const auto root = std::string("content://downloads/") + name;
            const auto id = uri.size() > root.size() + 1 ? uri.substr(root.size() + 1) : std::string();
            if (uri == root || (uri.rfind(root + "/", 0) == 0 && !id.empty() && id.find_first_not_of("0123456789") == std::string::npos)) {
                return request.query_filtered ? Allow() : Deny("download query requires directory filtering");
            }
        }
        return Deny("unsupported download query");
    }

    const auto destination_kind = ClassifyProviderUri(request.destination_uri);
    if (destination_kind == ProviderKind::kMedia) {
        const auto roots = MediaRoots(request.destination_uri);
        if (!policy.provider().media_target_dir().empty() ||
            (!roots.empty() && CoversAll(policy, roots))) {
            return Allow();
        }
    }
    std::string target;
    if (!NormalizeRelative(request.relative_path, &target)) {
        return Deny("invalid download target");
    }
    if (target.empty() &&
        !RelativeFromAbsolute(request.data_path, policy.user_id(), &target)) {
        target.clear();
    }
    if (request.destination_uri.empty() && !target.empty() && writable_download(target)) return Allow();

    std::string destination_path;
    std::string hint;
    if (!DownloadPath(request.destination_uri, &hint)) return Deny("invalid encoded download destination");
    if (RelativeFromAbsolute(hint, policy.user_id(), &destination_path)) {
        if (writable_download(destination_path)) return Allow();
        std::string redirect;
        if (!NormalizeRelative(policy.provider().download_target_dir(), &redirect)) {
            return Deny("invalid configured download target");
        }
        const auto slash = destination_path.rfind('/');
        const auto name = slash == std::string::npos
            ? destination_path
            : destination_path.substr(slash + 1);
        if (!redirect.empty() && !name.empty()) {
            auto decision = Allow();
            decision.rewrite_target = true;
            decision.target = FileUri("/storage/emulated/" +
                std::to_string(policy.user_id()) + "/" + redirect + "/" + name);
            decision.reason = "download target redirected";
            return decision;
        }
    }
    if (target.empty() && request.destination_uri.empty() &&
        CoversAnyWritable(policy, {"Download"})) {
        return Allow();
    }
    return Deny("download destination is outside accessible folders");
}

std::string DownloadQueryUri(const std::string& document_id) {
    return DownloadDocumentQueryUri(
        "content://com.android.providers.downloads.documents/document/" + document_id);
}

bool DownloadRawDirectoryAllowed(const std::string& document_id,
                                 const pkg::IsolationPolicy& policy) {
    if (document_id.rfind("raw:", 0) != 0) return false;
    std::string relative;
    if (!RelativeFromAbsolute(document_id.substr(4), policy.user_id(), &relative) || relative.empty()) {
        return false;
    }
    ProviderRequest request;
    request.kind = ProviderKind::kDownloads;
    request.action = ProviderAction::kOpen;
    request.relative_path = std::move(relative);
    return EvaluateProviderRequest(policy, request).allowed;
}

bool DownloadDirectoryVisible(const std::string& document_id, const pkg::IsolationPolicy& policy) {
    if (document_id.rfind("raw:", 0) != 0) return false;
    std::string relative;
    if (!RelativeFromAbsolute(document_id.substr(4), policy.user_id(), &relative) || relative.empty()) return false;
    if (DownloadRawDirectoryAllowed(document_id, policy)) return true;
    if (core::PolicyAllowsRelativePath(policy, relative, true)) return true;
    return Within(relative, policy.provider().download_target_dir());
}

bool DownloadDirectoryAllowed(JNIEnv* env, const std::string& document_id,
                              const pkg::IsolationPolicy& policy) {
    if (document_id.rfind("raw:", 0) == 0) return DownloadRawDirectoryAllowed(document_id, policy);
    const auto uri = DownloadQueryUri(document_id);
    return !uri.empty() && DownloadRawDirectoryAllowed("raw:" + ReadProviderColumn(env, uri, "_data"), policy);
}

bool DownloadDocumentIdAllowed(JNIEnv* env, const std::string& document_id,
                               const pkg::IsolationPolicy& policy) {
    if (document_id.rfind("raw:", 0) == 0) return ProviderDescriptorAllowed(policy, ProviderKind::kDownloads, document_id.substr(4));
    const auto uri = DownloadQueryUri(document_id);
    if (uri.empty()) return false;
    const auto path = ReadProviderColumn(env, uri, "_data");
    if (path.empty()) return false;
    std::string relative;
    if (!RelativeFromAbsolute(path, policy.user_id(), &relative)) return false;
    const auto slash = relative.rfind('/');
    if (slash == std::string::npos) return false;
    ProviderRequest request;
    request.kind = ProviderKind::kDownloads;
    request.action = ProviderAction::kOpen;
    request.relative_path = relative.substr(0, slash);
    return EvaluateProviderRequest(policy, request).allowed;
}

}  // namespace yg
