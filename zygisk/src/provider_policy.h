// SPDX-License-Identifier: Apache-2.0
#ifndef YG_ZYGISK_PROVIDER_POLICY_H
#define YG_ZYGISK_PROVIDER_POLICY_H

#include <jni.h>
#include <string>

#include "proto/isolation.pb.h"

namespace yg {

enum class ProviderKind {
    kNone,
    kMedia,
    kDownloads,
    kExternalStorage,
};

enum class ProviderAction {
    kQuery,
    kGetType,
    kInsert,
    kUpdate,
    kOpen,
    kDelete,
};

struct ProviderRequest {
    ProviderKind kind = ProviderKind::kNone;
    ProviderAction action = ProviderAction::kQuery;
    std::string uri;
    std::string relative_path;
    std::string data_path;
    std::string destination_uri;
    std::string mode;
    bool query_filtered = false;
};

struct ProviderDecision {
    bool allowed = true;
    bool rewrite_target = false;
    std::string target;
    std::string reason;
};

ProviderKind ClassifyProviderUri(const std::string& uri);
bool IsMediaDocumentUri(const std::string& uri);
bool IsExternalStorageDocumentUri(const std::string& uri);
bool IsExternalStorageListingUri(const std::string& uri, int user_id);
bool PrimaryStorageDocumentIdPath(const std::string& id, int user_id, std::string* path);
bool ExternalStoragePathAllowed(const storage_isolation::v1::IsolationPolicy& policy,
    const std::string& path, bool navigation = false, bool writing = false);
// Resolve an individual raw Downloads document, including tree containment.
// Other document IDs and directory listings require provider-side resolution.
bool DownloadDocumentPath(const std::string& uri, int user_id, std::string* path);
// Parse primary external-storage documents/tree grants without granting access.
// Other volumes need their actual StorageVolume mapping; never infer a path.
bool PrimaryStorageDocumentPath(const std::string& uri, int user_id, std::string* path);
// Returns a query-only underlying record URI for numeric/msf file documents.
std::string DownloadDocumentQueryUri(const std::string& uri);
// Map a single image/video/audio/document ID to its MediaStore record.
std::string MediaDocumentQueryUri(const std::string& uri);
bool IsMediaDocumentListingUri(const std::string& uri);
std::string MediaDocumentDirectoryId(const std::string& uri);
// Resolve directory rows to a MediaStore collection and a constrained predicate.
bool MediaDocumentDirectoryQuery(const std::string& id, const storage_isolation::v1::IsolationPolicy& policy,
    std::string* uri, std::string* selection);
// A Downloads directory listing returns rows whose policy must be checked
// locally after the provider reply arrives.
bool IsDocumentListingUri(const std::string& uri);
// Query a single provider column from the hooked process.
std::string ReadProviderColumn(JNIEnv* env, const std::string& uri, const char* column);
std::string DownloadQueryUri(const std::string& document_id);
bool DownloadRawDirectoryAllowed(const std::string& document_id,
    const storage_isolation::v1::IsolationPolicy& policy);
bool DownloadDirectoryVisible(const std::string& document_id,
    const storage_isolation::v1::IsolationPolicy& policy);
bool DownloadDirectoryAllowed(JNIEnv* env, const std::string& document_id,
    const storage_isolation::v1::IsolationPolicy& policy);
bool DownloadDocumentIdAllowed(JNIEnv* env, const std::string& document_id,
    const storage_isolation::v1::IsolationPolicy& policy);
// Trusted directory predicates for MediaStore relative_path or DownloadProvider _data.
std::string ProviderDirectorySelection(const storage_isolation::v1::IsolationPolicy& policy, ProviderKind kind = ProviderKind::kMedia, bool writing = false);
bool CombineMediaSelection(const std::string& original, const std::string& directories, std::string* result);
bool ProviderDescriptorAllowed(const storage_isolation::v1::IsolationPolicy& policy, ProviderKind kind, const std::string& path, bool writing = false);
ProviderDecision EvaluateProviderRequest(
    const storage_isolation::v1::IsolationPolicy& policy,
    const ProviderRequest& request);

}  // namespace yg

#endif  // YG_ZYGISK_PROVIDER_POLICY_H
