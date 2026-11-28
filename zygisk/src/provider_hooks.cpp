// SPDX-License-Identifier: Apache-2.0
#include "provider_hooks.h"
#include "zygisk.hpp"

#include <android/log.h>
#include <android/api-level.h>
#include <dlfcn.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

#include "monitor_hooks.h"
#include "provider_policy.h"
#include "document_cursor_dex.h"

namespace yg {
namespace {
namespace pkg = storage_isolation::v1;

constexpr const char* kTag = "YGProvider";
constexpr int32_t kQuery = 1;
constexpr int32_t kGetType = 2;
constexpr int32_t kInsert = 3;
constexpr int32_t kDelete = 4;
constexpr int32_t kUpdate = 10;
constexpr int32_t kBulkInsert = 13;
constexpr int32_t kOpenFile = 14;
constexpr int32_t kOpenAssetFile = 15;
constexpr int32_t kOpenTypedAssetFile = 23;
using ParcelData = const uint8_t* (*)(const void*);
using ParcelDataSize = size_t (*)(const void*);
using ParcelSetDataSize = int32_t (*)(void*, size_t);
using ParcelSetDataPosition = void (*)(void*, size_t);
using ParcelReadFileDescriptor = int (*)(const void*);
using TransactNative = jboolean (*)(JNIEnv*, jobject, jint, jobject, jobject, jint);

struct BinderApi {
    jfieldID parcel_native_ptr = nullptr;
    jmethodID parcel_set_position = nullptr;
    jmethodID parcel_get_position = nullptr;
    jmethodID parcel_read_string = nullptr;
    jmethodID parcel_read_exception = nullptr;
    jmethodID parcel_read_int = nullptr;
    jmethodID parcel_write_int = nullptr;
    jclass parcel_class = nullptr;
    jmethodID parcel_obtain = nullptr;
    jmethodID parcel_recycle = nullptr;
    jmethodID parcel_append_from = nullptr;
    jmethodID values_get_string = nullptr;
    jmethodID values_put_string = nullptr;
    jmethodID values_write_to_parcel = nullptr;
    jobject values_creator = nullptr;
    jmethodID values_create_from_parcel = nullptr;
    TransactNative transact = nullptr;
    ParcelData data = nullptr;
    ParcelDataSize data_size = nullptr;
    ParcelSetDataSize set_data_size = nullptr;
    ParcelSetDataPosition set_data_position = nullptr;
    ParcelReadFileDescriptor read_fd = nullptr;
};

BinderApi api;
pkg::IsolationPolicy app_policy;
bool installed = false;
thread_local bool inside = false;

struct Guard {
    bool previous = inside;
    Guard() { inside = true; }
    ~Guard() { inside = previous; }
};

size_t Align4(size_t value) {
    return (value + 3u) & ~static_cast<size_t>(3u);
}

bool ReadString8(const uint8_t* bytes, size_t size, size_t offset,
                 std::string* value, size_t* next) {
    if (offset > size || size - offset < 4) return false;
    int32_t length = 0;
    std::memcpy(&length, bytes + offset, sizeof(length));
    if (length <= 0 || length > 8192 ||
        static_cast<size_t>(length) > size - offset - 4) {
        return false;
    }
    const auto* text = reinterpret_cast<const char*>(bytes + offset + 4);
    size_t text_size = static_cast<size_t>(length);
    if (text[length - 1] == '\0') {
        --text_size;
    } else if (std::memchr(text, 0, static_cast<size_t>(length)) != nullptr) {
        return false;
    }
    value->assign(text, text_size);
    *next = Align4(offset + 4 + static_cast<size_t>(length));
    return *next <= size;
}

bool ReadString16(const uint8_t* bytes, size_t size, size_t offset,
                  std::string* value, size_t* next) {
    if (offset > size || size - offset < 4) return false;
    int32_t units = 0;
    std::memcpy(&units, bytes + offset, sizeof(units));
    if (units <= 0 || units > 4096 ||
        static_cast<size_t>(units) * 2u > size - offset - 4) {
        return false;
    }
    std::string utf8;
    const auto* text = bytes + offset + 4;
    for (int32_t i = 0; i < units; ++i) {
        uint16_t unit = 0;
        std::memcpy(&unit, text + i * 2, sizeof(unit));
        if (unit == 0) {
            if (i != units - 1) return false;
            break;
        }
        if (unit < 0x80) {
            utf8.push_back(static_cast<char>(unit));
        } else if (unit < 0x800) {
            utf8.push_back(static_cast<char>(0xc0 | (unit >> 6)));
            utf8.push_back(static_cast<char>(0x80 | (unit & 0x3f)));
        } else {
            utf8.push_back(static_cast<char>(0xe0 | (unit >> 12)));
            utf8.push_back(static_cast<char>(0x80 | ((unit >> 6) & 0x3f)));
            utf8.push_back(static_cast<char>(0x80 | (unit & 0x3f)));
        }
    }
    value->assign(std::move(utf8));
    *next = Align4(offset + 4 + static_cast<size_t>(units) * 2u);
    return *next <= size;
}

void* ParcelPointer(JNIEnv* env, jobject parcel) {
    if (parcel == nullptr || api.parcel_native_ptr == nullptr) return nullptr;
    return reinterpret_cast<void*>(
        static_cast<uintptr_t>(env->GetLongField(parcel, api.parcel_native_ptr)));
}

std::string GetValueString(JNIEnv* env, jobject values, const char* key) {
    if (values == nullptr || api.values_get_string == nullptr) return {};
    jstring name = env->NewStringUTF(key);
    if (name == nullptr) return {};
    auto* result = static_cast<jstring>(
        env->CallObjectMethod(values, api.values_get_string, name));
    env->DeleteLocalRef(name);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return {};
    }
    if (result == nullptr) return {};
    const char* text = env->GetStringUTFChars(result, nullptr);
    std::string value = text == nullptr ? std::string() : std::string(text);
    if (text != nullptr) env->ReleaseStringUTFChars(result, text);
    env->DeleteLocalRef(result);
    return value;
}

bool HasProviderInterface(const uint8_t* bytes, size_t size, size_t* after_token = nullptr) {
    if (bytes == nullptr || size == 0) return false;
    std::string token;
    size_t next = 0;
    const size_t scan_end = std::min<size_t>(size, 128);
    for (size_t offset = 0; offset < scan_end; offset += 4) {
        if (!ReadString16(bytes, size, offset, &token, &next)) continue;
        if (token == "android.content.IContentProvider") {
            if (after_token != nullptr) *after_token = next;
            return true;
        }
    }
    return false;
}

bool FindProviderUri(const uint8_t* bytes, size_t size,
                     std::string* uri, size_t* uri_end) {
    size_t after_token = 0;
    if (!HasProviderInterface(bytes, size, &after_token)) {
        return false;
    }
    for (size_t offset = after_token; offset + 8 < size; offset += 4) {
        std::string candidate;
        size_t next = 0;
        if (!ReadString16(bytes, size, offset, &candidate, &next) &&
            !ReadString8(bytes, size, offset, &candidate, &next)) {
            continue;
        }
        if (candidate.rfind("content://", 0) != 0) continue;
        if (ClassifyProviderUri(candidate) == ProviderKind::kNone) continue;
        *uri = std::move(candidate);
        *uri_end = next;
        return true;
    }
    return false;
}

jobject ReadValues(JNIEnv* env, jobject parcel, size_t offset, size_t* end = nullptr) {
    if (api.values_creator == nullptr || api.values_create_from_parcel == nullptr) {
        return nullptr;
    }
    const int position = env->CallIntMethod(parcel, api.parcel_get_position);
    env->CallVoidMethod(parcel, api.parcel_set_position, static_cast<jint>(offset));
    auto* values = env->CallObjectMethod(api.values_creator, api.values_create_from_parcel, parcel);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        if (values != nullptr) env->DeleteLocalRef(values);
        values = nullptr;
    }
    if (values != nullptr && end != nullptr) {
        *end = static_cast<size_t>(env->CallIntMethod(parcel, api.parcel_get_position));
    }
    env->CallVoidMethod(parcel, api.parcel_set_position, position);
    return values;
}

std::string ReadMode(JNIEnv* env, jobject parcel, size_t offset) {
    const int position = env->CallIntMethod(parcel, api.parcel_get_position);
    env->CallVoidMethod(parcel, api.parcel_set_position, static_cast<jint>(offset));
    auto* value = static_cast<jstring>(env->CallObjectMethod(parcel, api.parcel_read_string));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        value = nullptr;
    }
    env->CallVoidMethod(parcel, api.parcel_set_position, position);
    if (value == nullptr) return {};
    const char* text = env->GetStringUTFChars(value, nullptr);
    std::string result = text == nullptr ? std::string() : std::string(text);
    if (text != nullptr) env->ReleaseStringUTFChars(value, text);
    env->DeleteLocalRef(value);
    return result;
}

ProviderAction ActionForCode(int32_t code) {
    if (code == kQuery) return ProviderAction::kQuery;
    if (code == kGetType) return ProviderAction::kGetType;
    if (code == kInsert || code == kBulkInsert) return ProviderAction::kInsert;
    if (code == kUpdate) return ProviderAction::kUpdate;
    if (code == kDelete) return ProviderAction::kDelete;
    if (code == kOpenFile || code == kOpenAssetFile ||
        code == kOpenTypedAssetFile) {
        return ProviderAction::kOpen;
    }
    return ProviderAction::kQuery;
}

bool IsProviderTransaction(int32_t code) {
    return code == kQuery || code == kGetType || code == kInsert || code == kBulkInsert ||
        code == kUpdate || code == kDelete || code == kOpenFile || code == kOpenAssetFile ||
        code == kOpenTypedAssetFile;
}

std::string OperationName(const ProviderRequest& request) {
    const char* prefix = request.kind == ProviderKind::kMedia ? "media_" :
        request.kind == ProviderKind::kExternalStorage ? "external_" : "download_";
    if (request.action == ProviderAction::kQuery) return std::string(prefix) + "query";
    if (request.action == ProviderAction::kGetType) return std::string(prefix) + "type";
    if (request.action == ProviderAction::kInsert) return std::string(prefix) + "insert";
    if (request.action == ProviderAction::kUpdate) return std::string(prefix) + "update";
    if (request.action == ProviderAction::kDelete) return std::string(prefix) + "delete";
    return std::string(prefix) + "open";
}

bool ReplaceParcelSegment(JNIEnv* env, jobject parcel, jobject values,
                          size_t values_offset, size_t values_end, jmethodID write_bundle = nullptr,
                          jmethodID write_array = nullptr) {
    if (parcel == nullptr || values == nullptr ||
        api.set_data_size == nullptr || api.set_data_position == nullptr) {
        return false;
    }
    void* native = ParcelPointer(env, parcel);
    const size_t size = api.data_size(native);
    if (values_end < values_offset || values_end > size) return false;
    jobject suffix = env->CallStaticObjectMethod(api.parcel_class, api.parcel_obtain);
    if (suffix == nullptr) return false;
    env->CallVoidMethod(suffix, api.parcel_append_from, parcel,
                        static_cast<jint>(values_end), static_cast<jint>(size - values_end));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        env->CallVoidMethod(suffix, api.parcel_recycle);
        env->DeleteLocalRef(suffix);
        return false;
    }
    if (api.set_data_size(native, values_offset) != 0) {
        env->CallVoidMethod(suffix, api.parcel_recycle);
        env->DeleteLocalRef(suffix);
        return false;
    }
    api.set_data_position(native, values_offset);
    if (write_array != nullptr) env->CallVoidMethod(parcel, write_array, values, 0);
    else if (write_bundle != nullptr) env->CallVoidMethod(parcel, write_bundle, values);
    else env->CallVoidMethod(values, api.values_write_to_parcel, parcel, 0);
    if (!env->ExceptionCheck()) {
        env->CallVoidMethod(parcel, api.parcel_append_from, suffix, 0,
                            static_cast<jint>(size - values_end));
    }
    const bool failed = env->ExceptionCheck();
    if (failed) env->ExceptionClear();
    env->CallVoidMethod(suffix, api.parcel_recycle);
    env->DeleteLocalRef(suffix);
    return !failed;
}

ProviderRequest ValuesRequest(JNIEnv* env, jobject values, const ProviderRequest& base) {
    auto request = base;
    request.relative_path = GetValueString(env, values, "relative_path");
    request.data_path = GetValueString(env, values, "_data");
    request.destination_uri = GetValueString(env, values, "hint");
    if (request.destination_uri.empty()) request.destination_uri = GetValueString(env, values, "file_name_hint");
    if (request.destination_uri.empty()) request.destination_uri = GetValueString(env, values, "destination_uri");
    return request;
}

const char* TargetKey(JNIEnv* env, jobject values, ProviderKind kind) {
    if (kind == ProviderKind::kMedia) return "relative_path";
    if (!GetValueString(env, values, "hint").empty()) return "hint";
    return !GetValueString(env, values, "file_name_hint").empty() ? "file_name_hint" : "destination_uri";
}

bool FilterBulkInsert(JNIEnv* env, jobject parcel, size_t uri_end, const ProviderRequest& base) {
    if (env->PushLocalFrame(32) < 0) return false;
    const auto read_array = env->GetMethodID(api.parcel_class, "createTypedArray", "(Landroid/os/Parcelable$Creator;)[Ljava/lang/Object;");
    const auto write_array = env->GetMethodID(api.parcel_class, "writeTypedArray", "([Landroid/os/Parcelable;I)V");
    if (env->ExceptionCheck()) { env->ExceptionClear(); env->PopLocalFrame(nullptr); return false; }
    const jint position = env->CallIntMethod(parcel, api.parcel_get_position);
    void* native = ParcelPointer(env, parcel);
    const size_t size = api.data_size(native);
    bool accepted = false;
    for (size_t start = uri_end; start <= uri_end + 8 && start + 4 <= size; start += 4) {
        int32_t count = 0;
        std::memcpy(&count, api.data(native) + start, sizeof(count));
        if (count < 0 || count > 1024 || (count == 0 && start + 4 != size)) continue;
        env->CallVoidMethod(parcel, api.parcel_set_position, static_cast<jint>(start));
        auto array = static_cast<jobjectArray>(env->CallObjectMethod(parcel, read_array, api.values_creator));
        if (env->ExceptionCheck()) { env->ExceptionClear(); continue; }
        const jint end = env->CallIntMethod(parcel, api.parcel_get_position);
        if (array == nullptr || end < 0 || static_cast<size_t>(end) != size || env->GetArrayLength(array) != count) continue;
        bool valid = true, changed = false;
        for (jint i = 0; i < count; ++i) {
            jobject values = env->GetObjectArrayElement(array, i);
            if (values == nullptr) { valid = false; break; }
            const auto decision = EvaluateProviderRequest(app_policy, ValuesRequest(env, values, base));
            if (!decision.allowed) { env->DeleteLocalRef(values); valid = false; break; }
            if (decision.rewrite_target) {
                jstring key = env->NewStringUTF(TargetKey(env, values, base.kind));
                jstring value = env->NewStringUTF(decision.target.c_str());
                if (key != nullptr && value != nullptr) env->CallVoidMethod(values, api.values_put_string, key, value);
                else valid = false;
                if (key != nullptr) env->DeleteLocalRef(key);
                if (value != nullptr) env->DeleteLocalRef(value);
                changed = true;
            }
            env->DeleteLocalRef(values);
            if (env->ExceptionCheck()) { env->ExceptionClear(); valid = false; }
            if (!valid) break;
        }
        accepted = valid && (!changed || ReplaceParcelSegment(env, parcel, array, start, static_cast<size_t>(end), nullptr, write_array));
        __android_log_print(ANDROID_LOG_DEBUG, kTag, "bulk insert count=%d allowed=%d rewritten=%d", count, accepted, changed);
        break;
    }
    env->CallVoidMethod(parcel, api.parcel_set_position, position);
    env->PopLocalFrame(nullptr);
    return accepted;
}

bool RewriteStringValue(JNIEnv* env, jobject parcel, jobject values,
                        size_t start, size_t end, const std::string& key,
                        const std::string& replacement) {
    if (values == nullptr) return false;
    jstring name = env->NewStringUTF(key.c_str());
    jstring value = env->NewStringUTF(replacement.c_str());
    if (name == nullptr || value == nullptr) {
        if (name != nullptr) env->DeleteLocalRef(name);
        if (value != nullptr) env->DeleteLocalRef(value);
        return false;
    }
    env->CallVoidMethod(values, api.values_put_string, name, value);
    env->DeleteLocalRef(name); env->DeleteLocalRef(value);
    if (env->ExceptionCheck()) { env->ExceptionClear(); return false; }
    return ReplaceParcelSegment(env, parcel, values, start, end);
}

bool FilterProviderQuery(JNIEnv* env, jobject parcel, size_t uri_end, ProviderKind kind, bool has_projection) {
    if (env->PushLocalFrame(32) < 0) return false;
    jclass bundle_class = env->FindClass("android/os/Bundle");
    const auto read_int = env->GetMethodID(api.parcel_class, "readInt", "()I");
    const auto read_bundle = env->GetMethodID(api.parcel_class, "readBundle", "()Landroid/os/Bundle;");
    const auto write_bundle = env->GetMethodID(api.parcel_class, "writeBundle", "(Landroid/os/Bundle;)V");
    const auto constructor = env->GetMethodID(bundle_class, "<init>", "()V");
    const auto get_string = env->GetMethodID(bundle_class, "getString", "(Ljava/lang/String;)Ljava/lang/String;");
    const auto put_string = env->GetMethodID(bundle_class, "putString", "(Ljava/lang/String;Ljava/lang/String;)V");
    if (env->ExceptionCheck()) { env->ExceptionClear(); env->PopLocalFrame(nullptr); return false; }
    const jint position = env->CallIntMethod(parcel, api.parcel_get_position);
    bool filtered = false;
    for (size_t delta = 0; delta <= 8; delta += 4) {
        env->CallVoidMethod(parcel, api.parcel_set_position, static_cast<jint>(uri_end + delta));
        const jint count = has_projection ? env->CallIntMethod(parcel, read_int) : 0;
        if (count < -1 || count > 512) continue;
        for (jint i = 0; i < count && !env->ExceptionCheck(); ++i) {
            jobject column = env->CallObjectMethod(parcel, api.parcel_read_string);
            if (column != nullptr) env->DeleteLocalRef(column);
        }
        if (env->ExceptionCheck()) { env->ExceptionClear(); continue; }
        const jint start = env->CallIntMethod(parcel, api.parcel_get_position);
        jobject bundle = env->CallObjectMethod(parcel, read_bundle);
        if (env->ExceptionCheck()) { env->ExceptionClear(); continue; }
        const jint end = env->CallIntMethod(parcel, api.parcel_get_position);
        if (!has_projection && static_cast<size_t>(end) != api.data_size(ParcelPointer(env, parcel))) continue;
        if (bundle == nullptr) bundle = env->NewObject(bundle_class, constructor);
        jstring key = env->NewStringUTF("android:query-arg-sql-selection");
        auto original = static_cast<jstring>(env->CallObjectMethod(bundle, get_string, key));
        std::string selection;
        if (!env->ExceptionCheck()) {
            const char* text = original == nullptr ? nullptr : env->GetStringUTFChars(original, nullptr);
            const bool valid = CombineMediaSelection(text == nullptr ? "" : text, ProviderDirectorySelection(app_policy, kind, !has_projection), &selection);
            if (text != nullptr) env->ReleaseStringUTFChars(original, text);
            if (valid) {
                jstring value = env->NewStringUTF(selection.c_str());
                env->CallVoidMethod(bundle, put_string, key, value);
                if (!env->ExceptionCheck()) filtered = ReplaceParcelSegment(env, parcel, bundle, start, end, write_bundle);
            }
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
        break;
    }
    env->CallVoidMethod(parcel, api.parcel_set_position, position);
    env->PopLocalFrame(nullptr);
    return filtered;
}

bool CallTransact(JNIEnv* env, jobject proxy, jint code, jobject data,
                  jobject reply, jint flags) {
    return api.transact != nullptr &&
        api.transact(env, proxy, code, data, reply, flags) == JNI_TRUE;
}
std::string StringFromJni(JNIEnv* env, jstring value) {
    if (value == nullptr) return {};
    const auto* chars = env->GetStringUTFChars(value, nullptr);
    std::string text = chars == nullptr ? std::string() : std::string(chars);
    if (chars != nullptr) env->ReleaseStringUTFChars(value, chars);
    env->DeleteLocalRef(value);
    return text;
}

jclass document_cursor_class = nullptr;
jobject document_access = nullptr;
jobject media_document_access = nullptr;
jobject external_document_access = nullptr;
std::mutex document_cursor_mutex;
std::string ReadProviderColumnInternal(JNIEnv* env, const std::string& uri, const char* column,
                                       const std::string& selection = "");
std::string ProbeDownloadDocument(JNIEnv* env, const std::string& uri);

std::string DownloadDirectoryPath(JNIEnv* env, const std::string& id) {
    if (id.rfind("raw:", 0) == 0) return id.substr(4);
    const auto record = id.rfind("msd:", 0) == 0 ? DownloadQueryUri("msf:" + id.substr(4)) : DownloadQueryUri(id);
    if (record.empty()) return {};
    const auto known = ReadProviderColumnInternal(env, record, "_data");
    if (!known.empty()) return known;
    // MANAGE_DOCUMENTS/tree grants can resolve a path without MediaStore access.
    if (env->PushLocalFrame(24) < 0) return {};
    std::string path;
    jclass thread = env->FindClass("android/app/ActivityThread");
    jclass context = env->FindClass("android/content/Context");
    jclass contract = env->FindClass("android/provider/DocumentsContract");
    jclass path_class = env->FindClass("android/provider/DocumentsContract$Path");
    jclass uri_class = env->FindClass("android/net/Uri");
    jclass list_class = env->FindClass("java/util/List");
    if (!env->ExceptionCheck()) {
        const auto current = env->GetStaticMethodID(thread, "currentApplication", "()Landroid/app/Application;");
        const auto get_resolver = env->GetMethodID(context, "getContentResolver", "()Landroid/content/ContentResolver;");
        const auto parse = env->GetStaticMethodID(uri_class, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
        const auto find = env->GetStaticMethodID(contract, "findDocumentPath", "(Landroid/content/ContentResolver;Landroid/net/Uri;)Landroid/provider/DocumentsContract$Path;");
        const auto get_path = env->GetMethodID(path_class, "getPath", "()Ljava/util/List;");
        const auto size = env->GetMethodID(list_class, "size", "()I");
        const auto get = env->GetMethodID(list_class, "get", "(I)Ljava/lang/Object;");
        if (!env->ExceptionCheck()) {
            jobject application = env->CallStaticObjectMethod(thread, current);
            jobject resolver = application == nullptr ? nullptr : env->CallObjectMethod(application, get_resolver);
            const auto uri = "content://com.android.providers.downloads.documents/document/" + id;
            jobject target = env->CallStaticObjectMethod(uri_class, parse, env->NewStringUTF(uri.c_str()));
            jobject found = resolver == nullptr || env->ExceptionCheck() ? nullptr : env->CallStaticObjectMethod(contract, find, resolver, target);
            jobject parts = found == nullptr || env->ExceptionCheck() ? nullptr : env->CallObjectMethod(found, get_path);
            const jint count = parts == nullptr || env->ExceptionCheck() ? 0 : env->CallIntMethod(parts, size);
            if (count > 0 && !env->ExceptionCheck()) {
                const auto last = StringFromJni(env, static_cast<jstring>(env->CallObjectMethod(parts, get, count - 1)));
                if (last.rfind("raw:", 0) == 0) path = last.substr(4);
            }
        }
    }
    if (env->ExceptionCheck()) { env->ExceptionClear(); path.clear(); }
    env->PopLocalFrame(nullptr);
    return path;
}

bool MediaDocumentRowAllowed(JNIEnv* env, const std::string& id, bool directory, int depth = 0) {
    const auto document = "content://com.android.providers.media.documents/document/" + id;
    if (!directory) {
        const auto record = MediaDocumentQueryUri(document);
        if (record.empty()) return false;
        auto path = ReadProviderColumnInternal(env, record, "_data");
        if (path.empty()) path = ProbeDownloadDocument(env, document);
        return ProviderDescriptorAllowed(app_policy, ProviderKind::kMedia, path);
    }
    std::string uri, selection;
    if (depth >= 3 || !MediaDocumentDirectoryQuery(id, app_policy, &uri, &selection)) return false;
    if (!ReadProviderColumnInternal(env, uri, "_id", selection).empty()) return true;
    // A document grant or MANAGE_DOCUMENTS does not imply MediaStore permission.
    // In that case inspect children through the authorized document provider.
    if (env->PushLocalFrame(32) < 0) return false;
    bool allowed = false;
    jobject cursor = nullptr;
    jclass thread = env->FindClass("android/app/ActivityThread");
    jclass context = env->FindClass("android/content/Context");
    jclass resolver_class = env->FindClass("android/content/ContentResolver");
    jclass uri_class = env->FindClass("android/net/Uri");
    jclass cursor_class = env->FindClass("android/database/Cursor");
    if (!env->ExceptionCheck()) {
        const auto current = env->GetStaticMethodID(thread, "currentApplication", "()Landroid/app/Application;");
        const auto resolver_method = env->GetMethodID(context, "getContentResolver", "()Landroid/content/ContentResolver;");
        const auto parse = env->GetStaticMethodID(uri_class, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
        const auto query = env->GetMethodID(resolver_class, "query", "(Landroid/net/Uri;[Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;Ljava/lang/String;)Landroid/database/Cursor;");
        const auto next = env->GetMethodID(cursor_class, "moveToNext", "()Z");
        const auto text = env->GetMethodID(cursor_class, "getString", "(I)Ljava/lang/String;");
        if (!env->ExceptionCheck()) {
            jobject application = env->CallStaticObjectMethod(thread, current);
            jobject resolver = application == nullptr ? nullptr : env->CallObjectMethod(application, resolver_method);
            jobject target = env->CallStaticObjectMethod(uri_class, parse, env->NewStringUTF((document + "/children").c_str()));
            auto columns = env->NewObjectArray(2, env->FindClass("java/lang/String"), nullptr);
            env->SetObjectArrayElement(columns, 0, env->NewStringUTF("document_id"));
            env->SetObjectArrayElement(columns, 1, env->NewStringUTF("mime_type"));
            if (resolver != nullptr && !env->ExceptionCheck()) cursor = env->CallObjectMethod(resolver, query, target, columns, nullptr, nullptr, nullptr);
            while (!env->ExceptionCheck() && cursor != nullptr && env->CallBooleanMethod(cursor, next)) {
                const auto child = StringFromJni(env, static_cast<jstring>(env->CallObjectMethod(cursor, text, 0)));
                const auto mime = StringFromJni(env, static_cast<jstring>(env->CallObjectMethod(cursor, text, 1)));
                if (env->ExceptionCheck()) break;
                if (MediaDocumentRowAllowed(env, child, mime == "vnd.android.document/directory", depth + 1)) { allowed = true; break; }
            }
        }
    }
    if (env->ExceptionCheck()) { env->ExceptionClear(); allowed = false; }
    if (cursor != nullptr) env->CallVoidMethod(cursor, env->GetMethodID(cursor_class, "close", "()V"));
    if (env->ExceptionCheck()) { env->ExceptionClear(); allowed = false; }
    env->PopLocalFrame(nullptr);
    return allowed;
}

jboolean DocumentRowAllowed(JNIEnv* env, jobject access, jstring id, jstring mime) {
    Guard guard;
    const auto document_id = StringFromJni(env, static_cast<jstring>(env->NewLocalRef(id)));
    const auto type = StringFromJni(env, static_cast<jstring>(env->NewLocalRef(mime)));
    jclass access_class = env->GetObjectClass(access);
    const auto kind_field = env->GetFieldID(access_class, "kind", "I");
    const int kind = kind_field == nullptr ? -1 : env->GetIntField(access, kind_field);
    env->DeleteLocalRef(access_class);
    if (env->ExceptionCheck()) { env->ExceptionClear(); return JNI_FALSE; }
    if (kind == 2) {
        std::string path;
        return PrimaryStorageDocumentIdPath(document_id, app_policy.user_id(), &path) &&
            ExternalStoragePathAllowed(app_policy, path, type == "vnd.android.document/directory" || document_id == "primary:") ? JNI_TRUE : JNI_FALSE;
    }
    if (kind == 1) {
        return MediaDocumentRowAllowed(env, document_id, type == "vnd.android.document/directory") ? JNI_TRUE : JNI_FALSE;
    }
    bool allowed = false;
    if (type == "vnd.android.document/directory") {
        allowed = DownloadDirectoryVisible("raw:" + DownloadDirectoryPath(env, document_id), app_policy);
    } else {
        allowed = DownloadDocumentIdAllowed(env, document_id, app_policy);
        if (!allowed && !DownloadQueryUri(document_id).empty()) {
            allowed = ProviderDescriptorAllowed(app_policy, ProviderKind::kDownloads,
                ProbeDownloadDocument(env, "content://com.android.providers.downloads.documents/document/" + document_id));
        }
    }
    if (env->ExceptionCheck()) { env->ExceptionClear(); return JNI_FALSE; }
    return allowed ? JNI_TRUE : JNI_FALSE;
}

bool EnsureDocumentCursor(JNIEnv* env) {
    std::lock_guard<std::mutex> lock(document_cursor_mutex);
    if (document_cursor_class != nullptr && document_access != nullptr && media_document_access != nullptr && external_document_access != nullptr) return true;
    if (env->PushLocalFrame(32) < 0) return false;
    const auto loader_class = env->FindClass("dalvik/system/InMemoryDexClassLoader");
    const auto parent_class = env->FindClass("java/lang/ClassLoader");
    bool ok = false;
    if (loader_class != nullptr && parent_class != nullptr && !env->ExceptionCheck()) {
        const auto constructor = env->GetMethodID(loader_class, "<init>", "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V");
        const auto system = env->GetStaticMethodID(parent_class, "getSystemClassLoader", "()Ljava/lang/ClassLoader;");
        const auto load = env->GetMethodID(parent_class, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        if (constructor != nullptr && system != nullptr && load != nullptr && !env->ExceptionCheck()) {
            jobject bytes = env->NewDirectByteBuffer(const_cast<unsigned char*>(kDocumentCursorDex), sizeof(kDocumentCursorDex));
            jobject parent = env->CallStaticObjectMethod(parent_class, system);
            jobject loader = env->NewObject(loader_class, constructor, bytes, parent);
            if (loader != nullptr && !env->ExceptionCheck()) {
                auto cursor = static_cast<jclass>(env->CallObjectMethod(loader, load, env->NewStringUTF("com.yg.storageisolation.zygisk.DocumentCursor")));
                auto access = static_cast<jclass>(env->CallObjectMethod(loader, load, env->NewStringUTF("com.yg.storageisolation.zygisk.DocumentCursor$NativeAccess")));
                if (cursor != nullptr && access != nullptr && !env->ExceptionCheck()) {
                    JNINativeMethod method{const_cast<char*>("allow"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)Z"), reinterpret_cast<void*>(DocumentRowAllowed)};
                    if (env->RegisterNatives(access, &method, 1) == 0) {
                        const auto init = env->GetMethodID(access, "<init>", "(I)V");
                        jobject instance = init == nullptr ? nullptr : env->NewObject(access, init, 0);
                        jobject media_instance = init == nullptr ? nullptr : env->NewObject(access, init, 1);
                        jobject external_instance = init == nullptr ? nullptr : env->NewObject(access, init, 2);
                        if (instance != nullptr && !env->ExceptionCheck()) {
                            document_cursor_class = static_cast<jclass>(env->NewGlobalRef(cursor));
                            document_access = env->NewGlobalRef(instance);
                            media_document_access = env->NewGlobalRef(media_instance);
                            external_document_access = env->NewGlobalRef(external_instance);
                            ok = document_cursor_class != nullptr && document_access != nullptr && media_document_access != nullptr && external_document_access != nullptr;
                        }
                    }
                }
            }
        }
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->PopLocalFrame(nullptr);
    return ok;
}
struct DocumentQuery {
    JNIEnv* env;
    jobject source = nullptr;
    jobject observer = nullptr;
    jobjectArray projection = nullptr;
    bool transferred = false;
    bool media = false;
    bool external = false;
    ~DocumentQuery() {
        if (source != nullptr && !transferred) {
            jthrowable pending = env->ExceptionOccurred();
            if (pending != nullptr) env->ExceptionClear();
            jclass cursor = env->FindClass("android/database/Cursor");
            if (cursor != nullptr) {
                const auto close = env->GetMethodID(cursor, "close", "()V");
                if (close != nullptr) env->CallVoidMethod(source, close);
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
            if (pending != nullptr) env->Throw(pending);
        }
    }
};

bool PrepareDocumentQuery(JNIEnv* env, jobject data, size_t uri_end, DocumentQuery& state) {
    if (!EnsureDocumentCursor(env)) return false;
    const jint original_position = env->CallIntMethod(data, api.parcel_get_position);
    jclass source_class = env->FindClass("android/database/BulkCursorToCursorAdaptor");
    jclass observer_stub = env->FindClass("android/database/IContentObserver$Stub");
    jclass observer_class = env->FindClass("android/database/IContentObserver");
    if (env->ExceptionCheck()) { env->ExceptionClear(); return false; }
    const auto init = env->GetMethodID(source_class, "<init>", "()V");
    const auto get_observer = env->GetMethodID(source_class, "getObserver", "()Landroid/database/IContentObserver;");
    const auto as_interface = env->GetStaticMethodID(observer_stub, "asInterface", "(Landroid/os/IBinder;)Landroid/database/IContentObserver;");
    const auto as_binder = env->GetMethodID(observer_class, "asBinder", "()Landroid/os/IBinder;");
    const auto read_bundle = env->GetMethodID(api.parcel_class, "readBundle", "()Landroid/os/Bundle;");
    const auto read_binder = env->GetMethodID(api.parcel_class, "readStrongBinder", "()Landroid/os/IBinder;");
    const auto write_binder = env->GetMethodID(api.parcel_class, "writeStrongBinder", "(Landroid/os/IBinder;)V");
    const auto write_strings = env->GetMethodID(api.parcel_class, "writeStringArray", "([Ljava/lang/String;)V");
    if (env->ExceptionCheck()) { env->ExceptionClear(); return false; }
    state.source = env->NewObject(source_class, init);
    if (state.source == nullptr || env->ExceptionCheck()) { env->ExceptionClear(); return false; }
    const size_t size = api.data_size(ParcelPointer(env, data));
    bool valid = false;
    for (size_t start = uri_end; start <= uri_end + 8 && start + 4 <= size; start += 4) {
        env->CallVoidMethod(data, api.parcel_set_position, static_cast<jint>(start));
        const jint count = env->CallIntMethod(data, api.parcel_read_int);
        if (env->ExceptionCheck()) { env->ExceptionClear(); continue; }
        if (count < -1 || count > 512) continue;
        jobjectArray projection = count > 0 ? env->NewObjectArray(count, env->FindClass("java/lang/String"), nullptr) : nullptr;
        for (jint i = 0; i < count && !env->ExceptionCheck(); ++i) {
            auto name = static_cast<jstring>(env->CallObjectMethod(data, api.parcel_read_string));
            if (env->ExceptionCheck()) break;
            env->SetObjectArrayElement(projection, i, name);
            if (name != nullptr) env->DeleteLocalRef(name);
        }
        if (env->ExceptionCheck()) { env->ExceptionClear(); continue; }
        const jint projection_end = env->CallIntMethod(data, api.parcel_get_position);
        env->CallObjectMethod(data, read_bundle);
        if (env->ExceptionCheck()) { env->ExceptionClear(); continue; }
        const jint observer_start = env->CallIntMethod(data, api.parcel_get_position);
        jobject binder = env->CallObjectMethod(data, read_binder);
        if (env->ExceptionCheck()) { env->ExceptionClear(); continue; }
        const jint observer_end = env->CallIntMethod(data, api.parcel_get_position);
        env->CallObjectMethod(data, read_binder);
        if (env->ExceptionCheck()) { env->ExceptionClear(); continue; }
        const jint end = env->CallIntMethod(data, api.parcel_get_position);
        if (env->ExceptionCheck()) { env->ExceptionClear(); continue; }
        if (end < 0 || static_cast<size_t>(end) != size) continue;
        state.projection = projection;
        state.observer = env->CallStaticObjectMethod(observer_stub, as_interface, binder);
        jobjectArray expanded = projection;
        if (count > 0) {
            std::vector<std::string> names;
            for (jint i = 0; i < count; ++i) names.push_back(StringFromJni(env, static_cast<jstring>(env->GetObjectArrayElement(projection, i))));
            for (const auto* required : {"document_id", "mime_type"}) if (std::find(names.begin(), names.end(), required) == names.end()) names.push_back(required);
            expanded = env->NewObjectArray(names.size(), env->FindClass("java/lang/String"), nullptr);
            for (size_t i = 0; i < names.size(); ++i) env->SetObjectArrayElement(expanded, i, env->NewStringUTF(names[i].c_str()));
        }
        jobject replacement = env->CallStaticObjectMethod(api.parcel_class, api.parcel_obtain);
        env->CallVoidMethod(replacement, api.parcel_append_from, data, 0, static_cast<jint>(start));
        env->CallVoidMethod(replacement, write_strings, expanded);
        env->CallVoidMethod(replacement, api.parcel_append_from, data, projection_end, observer_start - projection_end);
        jobject observer = env->CallObjectMethod(state.source, get_observer);
        jobject source_binder = env->CallObjectMethod(observer, as_binder);
        env->CallVoidMethod(replacement, write_binder, source_binder);
        env->CallVoidMethod(replacement, api.parcel_append_from, data, observer_end, end - observer_end);
        const jint output_size = env->CallIntMethod(replacement, api.parcel_get_position);
        valid = !env->ExceptionCheck() && api.set_data_size(ParcelPointer(env, data), 0) == 0;
        if (valid) {
            env->CallVoidMethod(data, api.parcel_set_position, 0);
            env->CallVoidMethod(data, api.parcel_append_from, replacement, 0, output_size);
            valid = !env->ExceptionCheck();
        }
        env->CallVoidMethod(replacement, api.parcel_recycle);
        break;
    }
    if (env->ExceptionCheck()) { env->ExceptionClear(); valid = false; }
    env->CallVoidMethod(data, api.parcel_set_position, original_position);
    return valid;
}

bool FilterDownloadListingReply(JNIEnv* env, jobject reply, DocumentQuery& state) {
    const jint position = env->CallIntMethod(reply, api.parcel_get_position);
    env->CallVoidMethod(reply, api.parcel_read_exception);
    // Preserve the provider's original exception parcel for the caller.
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        env->CallVoidMethod(reply, api.parcel_set_position, position);
        return true;
    }
    const jint present = env->CallIntMethod(reply, api.parcel_read_int);
    if (env->ExceptionCheck()) {
        env->ExceptionClear(); env->CallVoidMethod(reply, api.parcel_set_position, position); return false;
    }
    if (present == 0) { env->CallVoidMethod(reply, api.parcel_set_position, position); return true; }
    bool valid = false;
    jobject adaptor = nullptr;
    jclass descriptor_class = env->FindClass("android/database/BulkCursorDescriptor");
    jclass creator_class = env->FindClass("android/os/Parcelable$Creator");
    jclass source_class = env->FindClass("android/database/BulkCursorToCursorAdaptor");
    jclass adaptor_class = env->FindClass("android/database/CursorToBulkCursorAdaptor");
    if (!env->ExceptionCheck() && present == 1) {
        const auto creator_field = env->GetStaticFieldID(descriptor_class, "CREATOR", "Landroid/os/Parcelable$Creator;");
        const auto create = env->GetMethodID(creator_class, "createFromParcel", "(Landroid/os/Parcel;)Ljava/lang/Object;");
        const auto initialize = env->GetMethodID(source_class, "initialize", "(Landroid/database/BulkCursorDescriptor;)V");
        const auto construct = env->GetMethodID(document_cursor_class, "<init>", "(Landroid/database/Cursor;[Ljava/lang/String;Lcom/yg/storageisolation/zygisk/DocumentCursor$Access;)V");
        const auto adapt = env->GetMethodID(adaptor_class, "<init>", "(Landroid/database/Cursor;Landroid/database/IContentObserver;Ljava/lang/String;)V");
        const auto describe = env->GetMethodID(adaptor_class, "getBulkCursorDescriptor", "()Landroid/database/BulkCursorDescriptor;");
        const auto write = env->GetMethodID(descriptor_class, "writeToParcel", "(Landroid/os/Parcel;I)V");
        if (!env->ExceptionCheck()) {
            jobject creator = env->GetStaticObjectField(descriptor_class, creator_field);
            jobject descriptor = env->CallObjectMethod(creator, create, reply);
            if (descriptor != nullptr && !env->ExceptionCheck()) {
                env->CallVoidMethod(state.source, initialize, descriptor);
                jobject filtered = env->ExceptionCheck() ? nullptr : env->NewObject(document_cursor_class, construct, state.source, state.projection,
                    state.external ? external_document_access : state.media ? media_document_access : document_access);
                if (filtered != nullptr && !env->ExceptionCheck()) adaptor = env->NewObject(adaptor_class, adapt, filtered, state.observer, env->NewStringUTF("storage-isolation"));
                if (adaptor != nullptr && !env->ExceptionCheck()) {
                    jobject output_descriptor = env->CallObjectMethod(adaptor, describe);
                    jobject output = env->CallStaticObjectMethod(api.parcel_class, api.parcel_obtain);
                    if (output_descriptor != nullptr && output != nullptr && !env->ExceptionCheck()) {
                        env->CallVoidMethod(output, env->GetMethodID(api.parcel_class, "writeNoException", "()V"));
                        env->CallVoidMethod(output, api.parcel_write_int, 1);
                        env->CallVoidMethod(output_descriptor, write, output, 0);
                        const jint length = env->CallIntMethod(output, api.parcel_get_position);
                        if (!env->ExceptionCheck() && api.set_data_size(ParcelPointer(env, reply), 0) == 0) {
                            env->CallVoidMethod(reply, api.parcel_set_position, 0);
                            env->CallVoidMethod(reply, api.parcel_append_from, output, 0, length);
                            valid = !env->ExceptionCheck();
                        }
                    }
                    if (output != nullptr) env->CallVoidMethod(output, api.parcel_recycle);
                }
            }
        }
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (!valid && adaptor != nullptr) {
        env->CallVoidMethod(adaptor, env->GetMethodID(adaptor_class, "close", "()V"));
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    state.transferred = valid;
    env->CallVoidMethod(reply, api.parcel_set_position, position);
    return valid;
}

std::string ReadProviderColumnInternal(JNIEnv* env, const std::string& uri, const char* column, const std::string& selection) {
    if (env->PushLocalFrame(32) < 0) return {};
    std::string directory;
    jclass thread = env->FindClass("android/app/ActivityThread");
    jclass context = env->FindClass("android/content/Context");
    jclass resolver_class = env->FindClass("android/content/ContentResolver");
    jclass uri_class = env->FindClass("android/net/Uri");
    jclass cursor_class = env->FindClass("android/database/Cursor");
    jclass string_class = env->FindClass("java/lang/String");
    const auto current = env->GetStaticMethodID(thread, "currentApplication", "()Landroid/app/Application;");
    const auto resolver_method = env->GetMethodID(context, "getContentResolver", "()Landroid/content/ContentResolver;");
    const auto parse = env->GetStaticMethodID(uri_class, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
    const auto query = env->GetMethodID(resolver_class, "query",
        "(Landroid/net/Uri;[Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;Ljava/lang/String;)Landroid/database/Cursor;");
    const auto first = env->GetMethodID(cursor_class, "moveToFirst", "()Z");
    const auto count = env->GetMethodID(cursor_class, "getCount", "()I");
    const auto get_string = env->GetMethodID(cursor_class, "getString", "(I)Ljava/lang/String;");
    const auto close = env->GetMethodID(cursor_class, "close", "()V");
    const auto get_bytes = env->GetMethodID(string_class, "getBytes", "(Ljava/lang/String;)[B");
    jobject cursor = nullptr;
    if (!env->ExceptionCheck()) {
        jobject application = env->CallStaticObjectMethod(thread, current);
        if (application != nullptr) {
            jobject resolver = env->CallObjectMethod(application, resolver_method);
            jstring text = env->NewStringUTF(uri.c_str());
            jobject target = env->CallStaticObjectMethod(uri_class, parse, text);
            auto columns = env->NewObjectArray(1, string_class, env->NewStringUTF(column));
            if (!env->ExceptionCheck() && resolver != nullptr && target != nullptr && columns != nullptr) {
                cursor = env->CallObjectMethod(resolver, query, target, columns, selection.empty() ? nullptr : env->NewStringUTF(selection.c_str()), nullptr, nullptr);
                if (!env->ExceptionCheck() && cursor != nullptr && (selection.empty() ? env->CallIntMethod(cursor, count) == 1 : env->CallIntMethod(cursor, count) > 0) &&
                    env->CallBooleanMethod(cursor, first)) {
                    jobject value = env->CallObjectMethod(cursor, get_string, 0);
                    if (!env->ExceptionCheck() && value != nullptr) {
                        auto bytes = static_cast<jbyteArray>(env->CallObjectMethod(value, get_bytes, env->NewStringUTF("UTF-8")));
                        if (!env->ExceptionCheck() && bytes != nullptr) {
                            const jsize size = env->GetArrayLength(bytes);
                            directory.resize(static_cast<size_t>(size));
                            env->GetByteArrayRegion(bytes, 0, size, reinterpret_cast<jbyte*>(directory.data()));
                        }
                    }
                }
            }
        }
    }
    if (env->ExceptionCheck()) { env->ExceptionClear(); directory.clear(); }
    if (cursor != nullptr) env->CallVoidMethod(cursor, close);
    if (env->ExceptionCheck()) { env->ExceptionClear(); directory.clear(); }
    env->PopLocalFrame(nullptr);
    return directory;
}

// A SAF grant need not permit querying the underlying Downloads/MediaStore row.
// Probe with read-only access before any caller-requested write/truncate open.
std::string ProbeDownloadDocument(JNIEnv* env, const std::string& uri) {
    if (env->PushLocalFrame(24) < 0) return {};
    jclass thread = env->FindClass("android/app/ActivityThread");
    jclass context = env->FindClass("android/content/Context");
    jclass resolver_class = env->FindClass("android/content/ContentResolver");
    jclass uri_class = env->FindClass("android/net/Uri");
    jclass descriptor_class = env->FindClass("android/os/ParcelFileDescriptor");
    if (env->ExceptionCheck()) { env->ExceptionClear(); env->PopLocalFrame(nullptr); return {}; }
    const auto current = env->GetStaticMethodID(thread, "currentApplication", "()Landroid/app/Application;");
    const auto get_resolver = env->GetMethodID(context, "getContentResolver", "()Landroid/content/ContentResolver;");
    const auto parse = env->GetStaticMethodID(uri_class, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
    const auto open = env->GetMethodID(resolver_class, "openFileDescriptor", "(Landroid/net/Uri;Ljava/lang/String;)Landroid/os/ParcelFileDescriptor;");
    const auto get_fd = env->GetMethodID(descriptor_class, "getFd", "()I");
    const auto close = env->GetMethodID(descriptor_class, "close", "()V");
    if (env->ExceptionCheck()) { env->ExceptionClear(); env->PopLocalFrame(nullptr); return {}; }
    std::string path;
    jobject descriptor = nullptr;
    jobject application = env->CallStaticObjectMethod(thread, current);
    if (!env->ExceptionCheck() && application != nullptr) {
        jobject resolver = env->CallObjectMethod(application, get_resolver);
        jobject target = env->CallStaticObjectMethod(uri_class, parse, env->NewStringUTF(uri.c_str()));
        if (!env->ExceptionCheck() && resolver != nullptr && target != nullptr) {
            descriptor = env->CallObjectMethod(resolver, open, target, env->NewStringUTF("r"));
            if (!env->ExceptionCheck() && descriptor != nullptr) {
                const jint fd = env->CallIntMethod(descriptor, get_fd);
                struct stat st{};
                char buffer[4096];
                const auto link = "/proc/self/fd/" + std::to_string(fd);
                const ssize_t length = fd < 0 ? -1 : readlink(link.c_str(), buffer, sizeof(buffer));
                if (!env->ExceptionCheck() && length > 0 && static_cast<size_t>(length) < sizeof(buffer) &&
                    fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
                    path.assign(buffer, static_cast<size_t>(length));
                }
            }
        }
    }
    if (env->ExceptionCheck()) { env->ExceptionClear(); path.clear(); }
    if (descriptor != nullptr) env->CallVoidMethod(descriptor, close);
    if (env->ExceptionCheck()) { env->ExceptionClear(); path.clear(); }
    env->PopLocalFrame(nullptr);
    return path;
}

// Decode operations with Android's own CREATOR so back references and optional
// operation fields survive rewriting. Never submit a partially checked batch.
bool RewriteBatch(JNIEnv* env, jobject data, int* expected_count, std::string* batch_uri) {
    jclass parcel_class = api.parcel_class;
    // The wrapper enforces an incoming Binder context; this is an outgoing
    // request. Decode only its parcelable state and preserve the original bytes.
    const bool attribution_source = android_get_device_api_level() >= 31;
    jclass source_class = attribution_source ? env->FindClass("android/content/AttributionSourceState") : nullptr;
    if (attribution_source && source_class == nullptr) return false;
    jclass operation_class = env->FindClass("android/content/ContentProviderOperation");
    jclass creator_class = env->FindClass("android/os/Parcelable$Creator");
    jclass map_class = env->FindClass("android/util/ArrayMap");
    jclass string_class = env->FindClass("java/lang/String");
    if (env->ExceptionCheck() || operation_class == nullptr || creator_class == nullptr || map_class == nullptr || string_class == nullptr) return false;
    const auto enforce = env->GetMethodID(parcel_class, "enforceInterface", "(Ljava/lang/String;)V");
    const auto create = env->GetMethodID(creator_class, "createFromParcel", "(Landroid/os/Parcel;)Ljava/lang/Object;");
    const auto source_creator = attribution_source ? env->GetStaticFieldID(source_class, "CREATOR", "Landroid/os/Parcelable$Creator;") : nullptr;
    const auto operation_creator = env->GetStaticFieldID(operation_class, "CREATOR", "Landroid/os/Parcelable$Creator;");
    const auto get_uri = env->GetMethodID(operation_class, "getUri", "()Landroid/net/Uri;");
    const auto get_type = env->GetMethodID(operation_class, "getType", "()I");
    const auto values_field = env->GetFieldID(operation_class, "mValues", "Landroid/util/ArrayMap;");
    if (env->ExceptionCheck()) return false;
    const auto selection_field = env->GetFieldID(operation_class, "mSelection", "Ljava/lang/String;");
    const auto get = env->GetMethodID(map_class, "get", "(Ljava/lang/Object;)Ljava/lang/Object;");
    const auto put = env->GetMethodID(map_class, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
    const auto write = env->GetMethodID(operation_class, "writeToParcel", "(Landroid/os/Parcel;I)V");
    const auto write_int = env->GetMethodID(parcel_class, "writeInt", "(I)V");
    jclass uri_class = env->FindClass("android/net/Uri");
    const auto to_string = env->GetMethodID(uri_class, "toString", "()Ljava/lang/String;");
    if (env->ExceptionCheck()) return false;
    const auto text = [&](jstring value) {
        const char* chars = value == nullptr ? nullptr : env->GetStringUTFChars(value, nullptr);
        std::string result = chars == nullptr ? "" : chars;
        if (chars != nullptr) env->ReleaseStringUTFChars(value, chars);
        return result;
    };
    env->CallVoidMethod(data, api.parcel_set_position, 0);
    env->CallVoidMethod(data, enforce, env->NewStringUTF("android.content.IContentProvider"));
    if (env->ExceptionCheck()) return false;
    if (attribution_source) {
        env->CallObjectMethod(env->GetStaticObjectField(source_class, source_creator), create, data);
    } else {
        // Android 11 writes calling package and feature id before authority.
        env->CallObjectMethod(data, api.parcel_read_string);
        if (env->ExceptionCheck()) return false;
        env->CallObjectMethod(data, api.parcel_read_string);
    }
    if (env->ExceptionCheck()) return false;
    *batch_uri = "content://" + text(static_cast<jstring>(env->CallObjectMethod(data, api.parcel_read_string)));
    const jint start = env->CallIntMethod(data, api.parcel_get_position);
    const jint count = env->CallIntMethod(data, api.parcel_read_int);
    __android_log_print(ANDROID_LOG_DEBUG, kTag, "batch start=%d count=%d exception=%d", start, count, env->ExceptionCheck());
    if (env->ExceptionCheck() || count < 0 || count > 1024) return false;
    *expected_count = count;
    jobject output = env->CallStaticObjectMethod(parcel_class, api.parcel_obtain);
    env->CallVoidMethod(output, api.parcel_append_from, data, 0, start);
    env->CallVoidMethod(output, api.parcel_set_position, start);
    env->CallVoidMethod(output, write_int, count);
    bool valid = true;
    for (jint i = 0; i < count && valid && !env->ExceptionCheck(); ++i) {
        if (env->PushLocalFrame(32) < 0) { valid = false; break; }
        jobject operation = env->CallObjectMethod(env->GetStaticObjectField(operation_class, operation_creator), create, data);
        if (operation == nullptr || env->ExceptionCheck()) { env->PopLocalFrame(nullptr); valid = false; break; }
        const std::string uri = text(static_cast<jstring>(env->CallObjectMethod(env->CallObjectMethod(operation, get_uri), to_string)));
        ProviderRequest request;
        request.uri = uri;
        if (request.kind == ProviderKind::kExternalStorage) valid = false;
        request.kind = ClassifyProviderUri(uri);
        const jint type = env->CallIntMethod(operation, get_type);
        const bool restricted = (request.kind == ProviderKind::kMedia && app_policy.provider().restrict_media()) ||
            (request.kind == ProviderKind::kDownloads && app_policy.provider().restrict_downloads());
        if (restricted) {
            jobject map = env->GetObjectField(operation, values_field);
            const char* destination_key = "destination_uri";
            for (const char* key : {"relative_path", "_data", "hint", "file_name_hint", "destination_uri"}) {
                jobject value = map == nullptr ? nullptr : env->CallObjectMethod(map, get, env->NewStringUTF(key));
                if (value != nullptr && !env->IsInstanceOf(value, string_class)) { valid = false; break; }
                const auto str = text(static_cast<jstring>(value));
                if (std::strcmp(key, "relative_path") == 0) request.relative_path = str;
                else if (std::strcmp(key, "_data") == 0) request.data_path = str;
                else if (request.destination_uri.empty() && !str.empty()) { request.destination_uri = str; destination_key = key; }
            }
            request.action = type == 1 ? ProviderAction::kInsert : type == 2 ? ProviderAction::kUpdate :
                type == 3 ? ProviderAction::kDelete : ProviderAction::kQuery;
            if (type < 1 || type > 4) valid = false;
            if (type != 1) {
                std::string selection;
                auto original = static_cast<jstring>(env->GetObjectField(operation, selection_field));
                if (!CombineMediaSelection(text(original), ProviderDirectorySelection(app_policy, request.kind, type != 4), &selection)) valid = false;
                else { env->SetObjectField(operation, selection_field, env->NewStringUTF(selection.c_str())); request.query_filtered = true; }
            }
            // An update that leaves location unchanged still needs row filtering.
            if (type == 2 && request.relative_path.empty() && request.data_path.empty() && request.destination_uri.empty()) request.action = ProviderAction::kDelete;
            const auto decision = EvaluateProviderRequest(app_policy, request);
            __android_log_print(ANDROID_LOG_DEBUG, kTag, "batch row=%d type=%d uri=%s allowed=%d valid=%d reason=%s", i, type, uri.c_str(), decision.allowed, valid, decision.reason.c_str());
            if (!decision.allowed) valid = false;
            if (decision.rewrite_target && valid) {
                const char* key = request.kind == ProviderKind::kMedia ? "relative_path" : destination_key;
                if (map == nullptr) valid = false;
                else env->CallObjectMethod(map, put, env->NewStringUTF(key), env->NewStringUTF(decision.target.c_str()));
            }
        }
        if (valid) env->CallVoidMethod(operation, write, output, 0);
        env->PopLocalFrame(nullptr);
    }
    void* native = ParcelPointer(env, data);
    __android_log_print(ANDROID_LOG_DEBUG, kTag, "batch valid=%d end=%d size=%zu exception=%d", valid, env->CallIntMethod(data, api.parcel_get_position), api.data_size(native), env->ExceptionCheck());
    valid = valid && !env->ExceptionCheck() && static_cast<size_t>(env->CallIntMethod(data, api.parcel_get_position)) == api.data_size(native);
    if (valid && api.set_data_size(native, 0) == 0) {
        env->CallVoidMethod(data, api.parcel_set_position, 0);
        const jint size = env->CallIntMethod(output, api.parcel_get_position);
        env->CallVoidMethod(data, api.parcel_append_from, output, 0, size);
    } else valid = false;
    if (env->ExceptionCheck()) { env->ExceptionClear(); valid = false; }
    env->CallVoidMethod(output, api.parcel_recycle);
    return valid;
}

// A successful Binder transport can contain either a top-level exception or
// per-operation exceptions (withExceptionAllowed). Preserve the reply cursor.
int BatchReplyError(JNIEnv* env, jobject reply, int expected_count) {
    if (reply == nullptr) return EIO;
    const jint position = env->CallIntMethod(reply, api.parcel_get_position);
    if (env->PushLocalFrame(16) < 0) return EIO;
    int error = EIO;
    env->CallVoidMethod(reply, api.parcel_read_exception);
    if (!env->ExceptionCheck()) {
        jclass result_class = env->FindClass("android/content/ContentProviderResult");
        if (result_class != nullptr) {
            const auto creator_field = env->GetStaticFieldID(result_class, "CREATOR", "Landroid/os/Parcelable$Creator;");
            const auto exception_field = env->GetFieldID(result_class, "exception", "Ljava/lang/Throwable;");
            const auto read_array = env->GetMethodID(api.parcel_class, "createTypedArray", "(Landroid/os/Parcelable$Creator;)[Ljava/lang/Object;");
            if (!env->ExceptionCheck()) {
                jobject creator = env->GetStaticObjectField(result_class, creator_field);
                auto results = static_cast<jobjectArray>(env->CallObjectMethod(reply, read_array, creator));
                if (!env->ExceptionCheck() && results != nullptr && env->GetArrayLength(results) == expected_count) {
                    error = 0;
                    for (jint i = 0; i < expected_count && !env->ExceptionCheck(); ++i) {
                        jobject result = env->GetObjectArrayElement(results, i);
                        jobject exception = result == nullptr ? nullptr : env->GetObjectField(result, exception_field);
                        if (result == nullptr || exception != nullptr) error = EIO;
                        if (exception != nullptr) env->DeleteLocalRef(exception);
                        if (result != nullptr) env->DeleteLocalRef(result);
                    }
                }
            }
        }
    }
    if (env->ExceptionCheck()) { env->ExceptionClear(); error = EIO; }
    env->PopLocalFrame(nullptr);
    env->CallVoidMethod(reply, api.parcel_set_position, position);
    return error;
}

// 0: unrelated provider call, 1: authorized document call, 2: denied.
int CheckDocumentCall(JNIEnv* env, jobject data, std::string& uri, std::string& operation) {
    const jint position = env->CallIntMethod(data, api.parcel_get_position);
    int decision = 0;
    env->CallVoidMethod(data, api.parcel_set_position, 0);
    const auto enforce = env->GetMethodID(api.parcel_class, "enforceInterface", "(Ljava/lang/String;)V");
    env->CallVoidMethod(data, enforce, env->NewStringUTF("android.content.IContentProvider"));
    if (env->ExceptionCheck()) goto done;
    if (android_get_device_api_level() >= 31) {
        jclass state = env->FindClass("android/content/AttributionSourceState");
        if (env->ExceptionCheck()) goto done;
        const auto creator = env->GetStaticFieldID(state, "CREATOR", "Landroid/os/Parcelable$Creator;");
        const auto create = env->GetMethodID(env->FindClass("android/os/Parcelable$Creator"), "createFromParcel", "(Landroid/os/Parcel;)Ljava/lang/Object;");
        if (env->ExceptionCheck()) goto done;
        env->CallObjectMethod(env->GetStaticObjectField(state, creator), create, data);
    } else {
        env->CallObjectMethod(data, api.parcel_read_string);
        if (!env->ExceptionCheck()) env->CallObjectMethod(data, api.parcel_read_string);
    }
    if (env->ExceptionCheck()) goto done;
    {
        const auto authority = StringFromJni(env, static_cast<jstring>(env->CallObjectMethod(data, api.parcel_read_string)));
        if (env->ExceptionCheck()) goto done;
        const bool media_document = authority == "com.android.providers.media.documents";
        const bool external_document = IsExternalStorageDocumentUri("content://" + authority + "/");
        if (!external_document && (media_document ? !app_policy.provider().restrict_media() :
            authority != "com.android.providers.downloads.documents" || !app_policy.provider().restrict_downloads())) goto done;
        decision = 2;
        const auto method = StringFromJni(env, static_cast<jstring>(env->CallObjectMethod(data, api.parcel_read_string)));
        if (env->ExceptionCheck()) goto done;
        env->CallObjectMethod(data, api.parcel_read_string); // original string argument is preserved
        if (env->ExceptionCheck()) goto done;
        const auto read_bundle = env->GetMethodID(api.parcel_class, "readBundle", "()Landroid/os/Bundle;");
        jobject extras = env->CallObjectMethod(data, read_bundle);
        if (extras == nullptr || env->ExceptionCheck()) goto done;
        jclass bundle = env->FindClass("android/os/Bundle");
        jclass uri_class = env->FindClass("android/net/Uri");
        const auto get = env->GetMethodID(bundle, "getParcelable", "(Ljava/lang/String;)Landroid/os/Parcelable;");
        const auto text = env->GetMethodID(uri_class, "toString", "()Ljava/lang/String;");
        if (env->ExceptionCheck()) goto done;
        std::vector<const char*> keys{"uri"};
        if (method == "android:copyDocument" || method == "android:moveDocument" || method == "android:isChildDocument") keys.push_back("android.content.extra.TARGET_URI");
        if (method == "android:moveDocument" || method == "android:removeDocument") keys.push_back("parentUri");
        const bool create = method == "android:createDocument";
        const bool rename = method == "android:renameDocument";
        const bool remove = method == "android:deleteDocument" || method == "android:removeDocument";
        const bool supported = create || rename || remove || method == "android:copyDocument" || method == "android:moveDocument" ||
            method == "android:isChildDocument" || method == "android:getDocumentMetadata" || method == "android:findDocumentPath";
        operation = std::string(external_document ? "external_" : media_document ? "media_" : "download_") +
            (create || method == "android:copyDocument" ? "insert" : remove ? "delete" : rename || method == "android:moveDocument" ? "update" : "query");
        bool allowed = supported;
        for (const auto* key : keys) {
            jobject value = env->CallObjectMethod(extras, get, env->NewStringUTF(key));
            if (env->ExceptionCheck() || value == nullptr || !env->IsInstanceOf(value, uri_class)) { allowed = false; break; }
            const auto document = StringFromJni(env, static_cast<jstring>(env->CallObjectMethod(value, text)));
            if (uri.empty()) uri = document;
            std::string path;
            const bool writing = create || rename || remove || method == "android:moveDocument" ||
                (method == "android:copyDocument" && std::strcmp(key, "uri") != 0);
            if (external_document) {
                const bool navigation = method == "android:isChildDocument" || method == "android:findDocumentPath" || method == "android:getDocumentMetadata";
                if (!PrimaryStorageDocumentPath(document, app_policy.user_id(), &path) || !ExternalStoragePathAllowed(app_policy, path, navigation, writing)) { allowed = false; break; }
                continue;
            } else if (media_document) {
                const auto record = MediaDocumentQueryUri(document);
                if (!record.empty()) {
                    path = ReadProviderColumnInternal(env, record, "_data");
                    if (path.empty()) path = ProbeDownloadDocument(env, document);
                }
            } else if (!DownloadDocumentPath(document, app_policy.user_id(), &path)) {
                const auto record = DownloadDocumentQueryUri(document);
                if (!record.empty()) {
                    path = ReadProviderColumnInternal(env, record, "_data");
                    if (path.empty()) path = ProbeDownloadDocument(env, document);
                }
            }
            if (path.empty() || (media_document ? !ProviderDescriptorAllowed(app_policy, ProviderKind::kMedia, path, writing) :
                !ProviderDescriptorAllowed(app_policy, ProviderKind::kDownloads, path, writing))) { allowed = false; break; }
        }
        if (allowed && (create || rename)) {
            const auto get_string = env->GetMethodID(bundle, "getString", "(Ljava/lang/String;)Ljava/lang/String;");
            const auto name = StringFromJni(env, static_cast<jstring>(env->CallObjectMethod(extras, get_string, env->NewStringUTF("_display_name"))));
            allowed = !name.empty() && name != "." && name != ".." && name.find_first_of("/\\") == std::string::npos;
        }
        if (allowed && !env->ExceptionCheck()) decision = 1;
    }
done:
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->CallVoidMethod(data, api.parcel_set_position, position);
    return decision;
}

jboolean HookTransactNative(JNIEnv* env, jobject proxy, jint code, jobject data,
                            jobject reply, jint flags) {
    Guard guard;
    if (installed && !guard.previous && data != nullptr && code == 20 &&
        api.data != nullptr && api.data_size != nullptr) {
        void* native = ParcelPointer(env, data);
        if (native != nullptr && HasProviderInterface(api.data(native), api.data_size(native))) {
            const jint position = env->CallIntMethod(data, api.parcel_get_position);
            const bool frame = env->PushLocalFrame(64) >= 0;
            int expected_count = 0;
            std::string batch_uri;
            const bool valid = frame && RewriteBatch(env, data, &expected_count, &batch_uri);
            if (env->ExceptionCheck()) env->ExceptionDescribe();
            if (env->ExceptionCheck()) env->ExceptionClear();
            if (frame) env->PopLocalFrame(nullptr);
            env->CallVoidMethod(data, api.parcel_set_position, position);
            if (!valid) {
                RecordProviderOperation("provider_batch", batch_uri.c_str(), nullptr, false, EACCES);
                env->ThrowNew(env->FindClass("java/lang/SecurityException"), "Storage Isolation could not safely apply provider batch");
                return JNI_FALSE;
            }
            const bool ok = CallTransact(env, proxy, code, data, reply, flags);
            const int error = !ok || env->ExceptionCheck() ? EIO : BatchReplyError(env, reply, expected_count);
            RecordProviderOperation("provider_batch", batch_uri.c_str(), nullptr, error == 0, error);
            return ok ? JNI_TRUE : JNI_FALSE;
        }
    }
    if (installed && !guard.previous && code == 21 && data != nullptr &&
        api.data != nullptr && api.data_size != nullptr) {
        void* native = ParcelPointer(env, data);
        if (native != nullptr && HasProviderInterface(api.data(native), api.data_size(native))) {
            const bool frame = env->PushLocalFrame(96) >= 0;
            std::string uri, operation;
            const int decision = frame ? CheckDocumentCall(env, data, uri, operation) : 2;
            if (frame) env->PopLocalFrame(nullptr);
            if (decision == 2) {
                RecordProviderOperation(operation.empty() ? "download_query" : operation.c_str(), uri.c_str(), nullptr, false, EACCES);
                env->ThrowNew(env->FindClass("java/lang/SecurityException"), "Storage Isolation blocked document operation outside accessible folders");
                return JNI_FALSE;
            }
            if (decision == 1) {
                const bool ok = CallTransact(env, proxy, code, data, reply, flags);
                int error = ok && !env->ExceptionCheck() ? 0 : EIO;
                if (error == 0 && reply != nullptr) {
                    const jint position = env->CallIntMethod(reply, api.parcel_get_position);
                    env->CallVoidMethod(reply, api.parcel_read_exception);
                    if (env->ExceptionCheck()) { env->ExceptionClear(); error = EIO; }
                    env->CallVoidMethod(reply, api.parcel_set_position, position);
                }
                RecordProviderOperation(operation.c_str(), uri.c_str(), nullptr, error == 0, error);
                return ok ? JNI_TRUE : JNI_FALSE;
            }
        }
    }
    if (!installed || guard.previous || data == nullptr ||
        !IsProviderTransaction(code)) {
        return CallTransact(env, proxy, code, data, reply, flags)
            ? JNI_TRUE : JNI_FALSE;
    }
    void* parcel = ParcelPointer(env, data);
    if (parcel == nullptr || api.data == nullptr || api.data_size == nullptr) {
        __android_log_print(ANDROID_LOG_DEBUG, kTag,
                            "provider parcel unavailable code=%d parcel=%p", code,
                            parcel);
        return CallTransact(env, proxy, code, data, reply, flags)
            ? JNI_TRUE : JNI_FALSE;
    }
    const auto* bytes = api.data(parcel);
    const size_t size = api.data_size(parcel);
    std::string uri;
    size_t uri_end = 0;
    if (!FindProviderUri(bytes, size, &uri, &uri_end)) {
        return CallTransact(env, proxy, code, data, reply, flags)
            ? JNI_TRUE : JNI_FALSE;
    }
    if (uri.empty()) {
        return CallTransact(env, proxy, code, data, reply, flags)
            ? JNI_TRUE : JNI_FALSE;
    }
    __android_log_print(ANDROID_LOG_DEBUG, kTag,
                        "transaction code=%d uri=%s size=%zu uri_end=%zu",
                        code, uri.c_str(), size, uri_end);

    ProviderRequest request;
    request.kind = ClassifyProviderUri(uri);
    request.action = ActionForCode(code);
    request.uri = uri;
    if ((request.kind == ProviderKind::kMedia && !app_policy.provider().restrict_media()) ||
        (request.kind == ProviderKind::kDownloads && !app_policy.provider().restrict_downloads())) {
        return CallTransact(env, proxy, code, data, reply, flags)
            ? JNI_TRUE : JNI_FALSE;
    }
    const bool media_document = request.kind == ProviderKind::kMedia && IsMediaDocumentUri(uri);
    const bool external_document = request.kind == ProviderKind::kExternalStorage;
    const auto media_record = media_document ? MediaDocumentQueryUri(uri) : std::string();
    jobject values = nullptr;
    size_t values_offset = 0;
    size_t values_end = 0;
    if ((code == kInsert || code == kUpdate) && uri_end < size) {
        for (size_t delta = 0; delta <= 8 && values == nullptr; delta += 4) {
            if (uri_end + delta < size) {
                values = ReadValues(env, data, uri_end + delta, &values_end);
                if (values != nullptr) values_offset = uri_end + delta;
            }
        }
        request = ValuesRequest(env, values, request);
    }
    if ((code == kOpenFile || code == kOpenAssetFile ||
         code == kOpenTypedAssetFile) && uri_end < size) {
        // openTypedAssetFile carries a MIME filter and is read-only; it has no open mode.
        request.mode = code == kOpenTypedAssetFile ? "r" : ReadMode(env, data, uri_end);
        if (request.kind == ProviderKind::kMedia && app_policy.provider().restrict_media()) {
            if (!media_document || !media_record.empty()) {
                request.relative_path = ReadProviderColumnInternal(env, media_document ? media_record : uri, "relative_path");
                if (media_document && request.relative_path.empty()) request.data_path = ProbeDownloadDocument(env, uri);
            }
        } else if (request.kind == ProviderKind::kDownloads && app_policy.provider().restrict_downloads()) {
            if (!DownloadDocumentPath(uri, app_policy.user_id(), &request.data_path)) {
                const auto record_uri = DownloadDocumentQueryUri(uri);
                request.data_path = ReadProviderColumnInternal(env, record_uri.empty() ? uri : record_uri, "_data");
                if (request.data_path.empty() && !record_uri.empty()) {
                    request.data_path = ProbeDownloadDocument(env, uri);
                }
            }
        }
    }

    std::string document_path;
    const auto plain_uri = uri.substr(0, uri.find_first_of("?#"));
    const bool download_document = uri.rfind("content://com.android.providers.downloads.documents/", 0) == 0;
    const bool download_root_metadata = code == kQuery &&
        (plain_uri == "content://com.android.providers.downloads.documents/root" ||
         plain_uri == "content://com.android.providers.downloads.documents/document/downloads");
    const bool document_listing = code == kQuery &&
        ((request.kind == ProviderKind::kDownloads && app_policy.provider().restrict_downloads() && IsDocumentListingUri(uri)) ||
         (media_document && app_policy.provider().restrict_media() && IsMediaDocumentListingUri(uri)) ||
         (external_document && IsExternalStorageListingUri(uri, app_policy.user_id())));
    DocumentQuery document_state{env};
    document_state.media = media_document;
    document_state.external = external_document;
    const bool listing_prepared = document_listing && PrepareDocumentQuery(env, data, uri_end, document_state);
    if (external_document) {
        request.query_filtered = listing_prepared;
        if (!document_listing && EvaluateProviderRequest(app_policy, request).allowed &&
            (request.action == ProviderAction::kOpen || (request.action == ProviderAction::kQuery &&
             ReadProviderColumnInternal(env, uri, "mime_type") != "vnd.android.document/directory"))) {
            request.data_path = ProbeDownloadDocument(env, uri);
            if (request.data_path.empty()) request.data_path = "/";
        }
    }
    const bool download_directory_query = code == kQuery && download_document && app_policy.provider().restrict_downloads() &&
        !document_listing && !download_root_metadata &&
        ReadProviderColumnInternal(env, uri, "mime_type") == "vnd.android.document/directory";
    bool download_directory_allowed = false;
    if (download_directory_query) {
        jclass uri_class = env->FindClass("android/net/Uri");
        const auto parse = env->GetStaticMethodID(uri_class, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
        const auto last = env->GetMethodID(uri_class, "getLastPathSegment", "()Ljava/lang/String;");
        if (!env->ExceptionCheck()) {
            jobject target = env->CallStaticObjectMethod(uri_class, parse, env->NewStringUTF(uri.c_str()));
            const auto id = StringFromJni(env, static_cast<jstring>(env->CallObjectMethod(target, last)));
            if (!env->ExceptionCheck()) download_directory_allowed = DownloadDirectoryVisible("raw:" + DownloadDirectoryPath(env, id), app_policy);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    const bool document_query = (code == kQuery && media_document && app_policy.provider().restrict_media() && !media_record.empty()) ||
        (code == kQuery && request.kind == ProviderKind::kDownloads &&
        app_policy.provider().restrict_downloads() && !document_listing && !download_directory_query &&
        (DownloadDocumentPath(uri, app_policy.user_id(), &document_path) || !DownloadDocumentQueryUri(uri).empty()));
    auto authorization = request;
    if (code == kQuery && media_document && app_policy.provider().restrict_media() && !document_listing) {
        const auto directory = MediaDocumentDirectoryId(uri);
        if (!directory.empty()) {
            request.query_filtered = MediaDocumentRowAllowed(env, directory, true);
            authorization = request;
        }
    }
    if (document_query) {
        // A single file's metadata needs no row filtering. Resolve its real
        // descriptor first; directory listings never enter this branch.
        authorization.action = ProviderAction::kOpen;
        authorization.data_path = ProbeDownloadDocument(env, uri);
    }
    const bool filter_query = !media_document && !download_root_metadata && !download_directory_query && !document_query && !document_listing && (code == kQuery || code == kDelete || code == kUpdate) &&
        ((request.kind == ProviderKind::kMedia && app_policy.provider().restrict_media()) ||
         (request.kind == ProviderKind::kDownloads && app_policy.provider().restrict_downloads()));
    if (filter_query) request.query_filtered = FilterProviderQuery(env, data, code == kUpdate ? values_end : uri_end, request.kind, code == kQuery);
    const bool bulk = code == kBulkInsert &&
        ((request.kind == ProviderKind::kMedia && app_policy.provider().restrict_media()) ||
         (request.kind == ProviderKind::kDownloads && app_policy.provider().restrict_downloads()));
    auto decision = bulk ? ProviderDecision{} : EvaluateProviderRequest(app_policy, document_query ? authorization : request);
    if (document_listing) {
        decision.allowed = listing_prepared;
        decision.reason = listing_prepared ? "" : "cannot safely prepare document query";
    }
    if (download_directory_query) {
        decision.allowed = download_directory_allowed;
        decision.reason = download_directory_allowed ? "" : "download directory is outside accessible folders";
    }
    if (bulk && !FilterBulkInsert(env, data, uri_end, request)) {
        decision.allowed = false;
        decision.reason = "cannot safely apply all bulk insert rows";
    }
    if (filter_query && !request.query_filtered) {
        decision.allowed = false;
        decision.reason = "cannot safely filter provider query";
    }
    __android_log_print(ANDROID_LOG_DEBUG, kTag,
                        "decision action=%d allowed=%d rewrite=%d target=%s reason=%s",
                        static_cast<int>(request.action), decision.allowed,
                        decision.rewrite_target, decision.target.c_str(),
                        decision.reason.c_str());
    if (!decision.allowed) {
        __android_log_print(ANDROID_LOG_WARN, kTag,
                            "blocked %s reason=%s", uri.c_str(),
                            decision.reason.c_str());
        RecordProviderOperation(OperationName(request).c_str(), uri.c_str(),
                                nullptr, false, EACCES);
        if (values != nullptr) env->DeleteLocalRef(values);
        jclass security = env->FindClass("java/lang/SecurityException");
        if (security != nullptr) {
            const auto message = "Storage Isolation blocked provider access: " +
                decision.reason;
            env->ThrowNew(security, message.c_str());
            env->DeleteLocalRef(security);
        }
        return JNI_FALSE;
    }

    const char* rewrite_key = TargetKey(env, values, request.kind);
    const bool rewritten = !decision.rewrite_target ||
        RewriteStringValue(env, data, values, values_offset, values_end, rewrite_key,
                           decision.target);
    if (decision.rewrite_target && rewritten) {
        jobject verified = nullptr;
        for (size_t delta = 0; delta <= 8 && verified == nullptr; delta += 4) {
            if (uri_end + delta < size) {
                verified = ReadValues(env, data, uri_end + delta);
            }
        }
        const auto value = GetValueString(env, verified, rewrite_key);
        __android_log_print(ANDROID_LOG_DEBUG, kTag,
                            "provider rewritten key=%s value=%s",
                            rewrite_key, value.c_str());
        if (verified != nullptr) env->DeleteLocalRef(verified);
    }
    if (decision.rewrite_target && !rewritten) {
        __android_log_print(ANDROID_LOG_ERROR, kTag,
                            "cannot redirect media target uri=%s", uri.c_str());
        RecordProviderOperation(OperationName(request).c_str(), uri.c_str(),
                                decision.target.c_str(), false, EINVAL);
        if (values != nullptr) env->DeleteLocalRef(values);
        jclass security = env->FindClass("java/lang/SecurityException");
        if (security != nullptr) {
            env->ThrowNew(security,
                          "Storage Isolation could not redirect media target");
            env->DeleteLocalRef(security);
        }
        return JNI_FALSE;
    }

    const bool ok = CallTransact(env, proxy, code, data, reply, flags);
    if (ok && document_listing && !FilterDownloadListingReply(env, reply, document_state)) {
        RecordProviderOperation(external_document ? "external_query" : media_document ? "media_query" : "download_query", uri.c_str(), nullptr, false, EACCES);
        if (values != nullptr) env->DeleteLocalRef(values);
        jclass security = env->FindClass("java/lang/SecurityException");
        if (security != nullptr) {
            env->ThrowNew(security, "Storage Isolation could not safely filter directory listing");
            env->DeleteLocalRef(security);
        }
        return JNI_FALSE;
    }
    int error = env->ExceptionCheck() ? EIO : (ok ? 0 : EIO);
    bool rejected_descriptor = false;
    // Binder transport success can still carry a provider exception in the reply.
    // Restore its cursor so ContentResolver receives the original exception.
    if (error == 0 && reply != nullptr) {
        const jint position = env->CallIntMethod(reply, api.parcel_get_position);
        env->CallVoidMethod(reply, api.parcel_read_exception);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            error = EIO;
        }
        if (error == 0 && request.action == ProviderAction::kOpen &&
            (external_document || (request.kind == ProviderKind::kMedia && app_policy.provider().restrict_media()) ||
             (request.kind == ProviderKind::kDownloads && app_policy.provider().restrict_downloads()))) {
            bool allowed = false;
            const jint present = env->CallIntMethod(reply, api.parcel_read_int);
            if (present == 1 && !env->ExceptionCheck()) {
                env->CallIntMethod(reply, api.parcel_read_int); // PFD communication-channel marker.
                const int fd = api.read_fd(ParcelPointer(env, reply));
                struct stat st{};
                char path[4096];
                const auto descriptor = "/proc/self/fd/" + std::to_string(fd);
                const ssize_t length = fd < 0 ? -1 : readlink(descriptor.c_str(), path, sizeof(path));
                if (length > 0 && static_cast<size_t>(length) < sizeof(path) &&
                    fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
                    allowed = ProviderDescriptorAllowed(app_policy, request.kind, std::string(path, static_cast<size_t>(length)), !request.mode.empty() && request.mode != "r");
                    __android_log_print(ANDROID_LOG_DEBUG, kTag, "provider descriptor allowed=%d path=%.*s", allowed, static_cast<int>(length), path);
                }
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
            if (!allowed) { error = EACCES; rejected_descriptor = true; }
        }
        env->CallVoidMethod(reply, api.parcel_set_position, position);
    }
    RecordProviderOperation(OperationName(request).c_str(), uri.c_str(),
                            decision.rewrite_target ? decision.target.c_str() : nullptr,
                            ok && error == 0, error);
    if (values != nullptr) env->DeleteLocalRef(values);
    if (rejected_descriptor) {
        jclass security = env->FindClass("java/lang/SecurityException");
        if (security != nullptr) {
            env->ThrowNew(security, "Storage Isolation rejected the returned provider file");
            env->DeleteLocalRef(security);
        }
        return JNI_FALSE;
    }
    return ok ? JNI_TRUE : JNI_FALSE;
}

template <typename T>
T Load(void* library, const char* name) {
    return reinterpret_cast<T>(dlsym(library, name));
}
}  // namespace

std::string ReadProviderColumn(JNIEnv* env, const std::string& uri, const char* column) {
    return ReadProviderColumnInternal(env, uri, column);
}

bool InstallProviderHooks(zygisk::Api* zygisk_api, JNIEnv* env, int uid,
                          const pkg::IsolationPolicy& policy) {
    if (installed || zygisk_api == nullptr || env == nullptr) return installed;
    void* binder_library = dlopen("libbinder.so", RTLD_NOW);
    if (binder_library == nullptr) return false;
    api.data = Load<ParcelData>(
        binder_library, "_ZNK7android6Parcel4dataEv");
    api.data_size = Load<ParcelDataSize>(
        binder_library, "_ZNK7android6Parcel8dataSizeEv");
    api.set_data_size = Load<ParcelSetDataSize>(
        binder_library, "_ZN7android6Parcel11setDataSizeEm");
    api.set_data_position = Load<ParcelSetDataPosition>(
        binder_library, "_ZNK7android6Parcel15setDataPositionEm");
    api.read_fd = Load<ParcelReadFileDescriptor>(binder_library, "_ZNK7android6Parcel18readFileDescriptorEv");
    if (api.data == nullptr || api.data_size == nullptr ||
        api.set_data_size == nullptr ||
        api.set_data_position == nullptr || api.read_fd == nullptr) {
        return false;
    }

    jclass proxy_class = env->FindClass("android/os/BinderProxy");
    jclass parcel_class = env->FindClass("android/os/Parcel");
    jclass values_class = env->FindClass("android/content/ContentValues");
    jclass creator_class = env->FindClass("android/os/Parcelable$Creator");
    if (proxy_class == nullptr || parcel_class == nullptr ||
        values_class == nullptr || creator_class == nullptr) {
        env->ExceptionClear();
        return false;
    }
    api.parcel_native_ptr = env->GetFieldID(parcel_class, "mNativePtr", "J");
    api.parcel_class = static_cast<jclass>(env->NewGlobalRef(parcel_class));
    api.parcel_obtain = env->GetStaticMethodID(parcel_class, "obtain", "()Landroid/os/Parcel;");
    api.parcel_recycle = env->GetMethodID(parcel_class, "recycle", "()V");
    api.parcel_append_from = env->GetMethodID(parcel_class, "appendFrom", "(Landroid/os/Parcel;II)V");
    api.parcel_set_position = env->GetMethodID(
        parcel_class, "setDataPosition", "(I)V");
    api.parcel_get_position = env->GetMethodID(
        parcel_class, "dataPosition", "()I");
    api.parcel_read_string = env->GetMethodID(
        parcel_class, "readString", "()Ljava/lang/String;");
    api.parcel_read_exception = env->GetMethodID(parcel_class, "readException", "()V");
    api.parcel_read_int = env->GetMethodID(parcel_class, "readInt", "()I");
    api.parcel_write_int = env->GetMethodID(parcel_class, "writeInt", "(I)V");
    api.values_get_string = env->GetMethodID(
        values_class, "getAsString", "(Ljava/lang/String;)Ljava/lang/String;");
    api.values_put_string = env->GetMethodID(
        values_class, "put", "(Ljava/lang/String;Ljava/lang/String;)V");
    api.values_write_to_parcel = env->GetMethodID(
        values_class, "writeToParcel", "(Landroid/os/Parcel;I)V");
    jfieldID creator_field = env->GetStaticFieldID(
        values_class, "CREATOR", "Landroid/os/Parcelable$Creator;");
    if (creator_field != nullptr) {
        jobject creator = env->GetStaticObjectField(values_class, creator_field);
        if (creator != nullptr) api.values_creator = env->NewGlobalRef(creator);
        if (creator != nullptr) env->DeleteLocalRef(creator);
    }
    if (api.values_creator != nullptr) {
        api.values_create_from_parcel = env->GetMethodID(
            creator_class, "createFromParcel",
            "(Landroid/os/Parcel;)Ljava/lang/Object;");
    }
    if (env->ExceptionCheck() || api.parcel_native_ptr == nullptr ||
        api.parcel_class == nullptr || api.parcel_obtain == nullptr ||
        api.parcel_recycle == nullptr || api.parcel_append_from == nullptr ||
        api.parcel_set_position == nullptr ||
        api.parcel_get_position == nullptr || api.parcel_read_string == nullptr ||
        api.parcel_read_exception == nullptr ||
        api.parcel_read_int == nullptr || api.parcel_write_int == nullptr ||
        api.values_get_string == nullptr || api.values_put_string == nullptr ||
        api.values_write_to_parcel == nullptr ||
        api.values_creator == nullptr ||
        api.values_create_from_parcel == nullptr) {
        env->ExceptionClear();
        return false;
    }
    JNINativeMethod method{
        const_cast<char*>("transactNative"),
        const_cast<char*>("(ILandroid/os/Parcel;Landroid/os/Parcel;I)Z"),
        reinterpret_cast<void*>(HookTransactNative),
    };
    zygisk_api->hookJniNativeMethods(env, "android/os/BinderProxy", &method, 1);
    if (method.fnPtr == nullptr) return false;
    api.transact = reinterpret_cast<TransactNative>(method.fnPtr);
    app_policy = policy;
    installed = true;
    __android_log_print(ANDROID_LOG_INFO, kTag,
                        "provider policy installed uid=%d media=%d downloads=%d",
                        uid, app_policy.provider().restrict_media(),
                        app_policy.provider().restrict_downloads());
    return true;
}

}  // namespace yg
