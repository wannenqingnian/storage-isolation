// SPDX-License-Identifier: Apache-2.0
#include "fuse_hooks.h"

#include <android/api-level.h>
#include <android/log.h>
#include <dlfcn.h>
#include <link.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/app_operation.h"
#include "core/policy.h"
#include "dobby.h"

namespace yg {
namespace {

constexpr const char* kTag = "YGFuse";
constexpr uint32_t kZipLocalHeaderMagic = 0x04034b50u;
constexpr uint32_t kProgramHeaderLoad = 1u;
constexpr uint32_t kSectionProgbits = 1u;
constexpr uint32_t kSectionSymtab = 2u;
constexpr uint32_t kSectionRela = 4u;
constexpr uint32_t kSectionRel = 9u;
constexpr uint32_t kSectionDynsym = 11u;
constexpr uint16_t kSectionUndefined = 0u;
constexpr uint16_t kSectionReserve = 0xff00u;
constexpr uint32_t kRelaAarch64GlobDat = 1025u;
constexpr uint32_t kRelaAarch64JumpSlot = 1026u;
constexpr uint32_t kRelaX64GlobDat = 7u;
constexpr uint32_t kRelaX64JumpSlot = 6u;
constexpr size_t kMaxElfImage = 64u * 1024u * 1024u;
constexpr size_t kMaxDebugImage = 64u * 1024u * 1024u;
constexpr int32_t kSqliteShmMinSize = 32768;
constexpr int64_t kSavedCallerHardLimitMs = 30000;

bool EndsWith(const std::string& value, const std::string& suffix) {
    return value.size() >= suffix.size() &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

struct Elf64Header {
    uint8_t ident[16];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t phoff;
    uint64_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
};

struct Elf64ProgramHeader {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t vaddr;
    uint64_t paddr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t align;
};

struct Elf64SectionHeader {
    uint32_t name;
    uint32_t type;
    uint64_t flags;
    uint64_t addr;
    uint64_t offset;
    uint64_t size;
    uint32_t link;
    uint32_t info;
    uint64_t addralign;
    uint64_t entsize;
};

struct Elf64Symbol {
    uint32_t name;
    uint8_t info;
    uint8_t other;
    uint16_t shndx;
    uint64_t value;
    uint64_t size;
};

struct Elf64Rela {
    uint64_t offset;
    uint64_t info;
    int64_t addend;
};

struct Elf64Rel {
    uint64_t offset;
    uint64_t info;
};

struct Mapping {
    uintptr_t start = 0;
    size_t offset = 0;
    std::string path;
};

template <typename T>
bool ReadStruct(const std::vector<uint8_t>& image, size_t offset, T* value) {
    if (value == nullptr || offset > image.size() ||
        sizeof(T) > image.size() - offset) {
        return false;
    }
    std::memcpy(value, image.data() + offset, sizeof(T));
    return true;
}

bool ReadCString(const std::vector<uint8_t>& bytes, size_t offset,
                 std::string* value) {
    if (value == nullptr || offset >= bytes.size()) return false;
    const auto begin = bytes.begin() + static_cast<std::ptrdiff_t>(offset);
    const auto end = std::find(begin, bytes.end(), static_cast<uint8_t>(0));
    if (end == bytes.end()) return false;
    value->assign(reinterpret_cast<const char*>(bytes.data() + offset),
                  static_cast<size_t>(end - begin));
    return true;
}

bool ReadAll(int fd, size_t limit, std::vector<uint8_t>* output) {
    if (fd < 0 || output == nullptr) return false;
    output->clear();
    uint8_t buffer[65536];
    while (true) {
        const ssize_t count = read(fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return false;
        if (count == 0) return !output->empty();
        if (static_cast<size_t>(count) > limit || output->size() > limit - static_cast<size_t>(count)) return false;
        output->insert(output->end(), buffer, buffer + count);
    }
}

bool ReadAt(int fd, void* output, size_t size, uint64_t offset) {
    if (fd < 0 || output == nullptr ||
        offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max())) {
        return false;
    }
    auto* bytes = static_cast<uint8_t*>(output);
    size_t done = 0;
    while (done < size) {
        const ssize_t count = pread(
            fd, bytes + done, size - done,
            static_cast<off_t>(offset + static_cast<uint64_t>(done)));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        done += static_cast<size_t>(count);
    }
    return true;
}

bool ParseHeader(const std::vector<uint8_t>& image, Elf64Header* header) {
    if (!ReadStruct(image, 0, header)) return false;
    return std::memcmp(header->ident, "\x7f""ELF", 4) == 0 &&
           header->ident[4] == 2;
}

bool SectionHeader(const std::vector<uint8_t>& image, const Elf64Header& header,
                   size_t index, Elf64SectionHeader* section) {
    if (index >= header.shnum || header.shentsize != sizeof(Elf64SectionHeader)) {
        return false;
    }
    return ReadStruct(image, static_cast<size_t>(header.shoff) +
                                 index * sizeof(Elf64SectionHeader),
                      section);
}

bool SectionBytes(const std::vector<uint8_t>& image,
                  const Elf64SectionHeader& section,
                  std::vector<uint8_t>* output) {
    if (output == nullptr || section.offset > image.size() ||
        section.size > image.size() - static_cast<size_t>(section.offset)) {
        return false;
    }
    output->assign(image.begin() + static_cast<std::ptrdiff_t>(section.offset),
                   image.begin() + static_cast<std::ptrdiff_t>(section.offset +
                                                                section.size));
    return true;
}

bool SectionBytes(const std::vector<uint8_t>& image, const Elf64Header& header,
                  size_t index, std::vector<uint8_t>* output) {
    Elf64SectionHeader section;
    return SectionHeader(image, header, index, &section) &&
           SectionBytes(image, section, output);
}

bool LookupSymbol(const std::vector<uint8_t>& image, const Elf64Header& header,
                  uintptr_t load_bias, const std::string& target,
                  uint32_t section_type, uintptr_t* address) {
    if (address == nullptr) return false;
    for (size_t section_index = 0; section_index < header.shnum; ++section_index) {
        Elf64SectionHeader symbols;
        if (!SectionHeader(image, header, section_index, &symbols) ||
            symbols.type != section_type ||
            symbols.entsize != sizeof(Elf64Symbol) ||
            symbols.link >= header.shnum) {
            continue;
        }
        std::vector<uint8_t> string_table;
        if (!SectionBytes(image, header, symbols.link, &string_table)) continue;
        const size_t count = static_cast<size_t>(symbols.size / symbols.entsize);
        for (size_t index = 0; index < count; ++index) {
            Elf64Symbol symbol;
            if (!ReadStruct(image, static_cast<size_t>(symbols.offset) +
                                       index * sizeof(Elf64Symbol),
                            &symbol) ||
                symbol.name == 0 || symbol.value == 0 || (symbol.info & 15) != 2 ||
                symbol.shndx == kSectionUndefined ||
                symbol.shndx >= kSectionReserve) {
                continue;
            }
            std::string name;
            if (ReadCString(string_table, symbol.name, &name) && name == target) {
                *address = load_bias + static_cast<uintptr_t>(symbol.value);
                return true;
            }
        }
    }
    return false;
}

bool FirstLoadSegment(const std::vector<uint8_t>& image,
                      const Elf64Header& header,
                      Elf64ProgramHeader* program) {
    if (header.phentsize != sizeof(Elf64ProgramHeader)) return false;
    for (size_t index = 0; index < header.phnum; ++index) {
        Elf64ProgramHeader candidate;
        if (!ReadStruct(image, static_cast<size_t>(header.phoff) +
                                   index * sizeof(Elf64ProgramHeader),
                          &candidate)) {
            return false;
        }
        if (candidate.type == kProgramHeaderLoad) {
            *program = candidate;
            return true;
        }
    }
    return false;
}

struct LzmaAlloc {
    void* (*allocate)(const LzmaAlloc*, size_t);
    void (*release)(const LzmaAlloc*, void*);
};

enum class LzmaStatus : int {
    NotSpecified = 0,
    FinishedWithMark = 1,
    NotFinished = 2,
    NeedsMoreInput = 3,
};

enum class LzmaFinish : int { Any = 0 };

struct LzmaApi {
    void (*construct)(void*, const LzmaAlloc*);
    int (*finished)(const void*);
    void (*release)(void*);
    int (*code)(void*, uint8_t*, size_t*, const uint8_t*, size_t*,
                LzmaFinish, LzmaStatus*);
    int (*code_q)(void*, uint8_t*, size_t*, const uint8_t*, size_t*, int,
                  LzmaFinish, LzmaStatus*);
};

void* LzmaAllocate(const LzmaAlloc*, size_t size) {
    return std::malloc(size);
}

void LzmaRelease(const LzmaAlloc*, void* address) {
    std::free(address);
}

const LzmaApi* LoadLzma() {
    static const LzmaApi* api = []() -> const LzmaApi* {
        const char* const paths[] = {
            "/apex/com.android.art/lib64/liblzma.so",
            "/apex/com.android.runtime/lib64/liblzma.so",
            "/system/lib64/liblzma.so",
            "liblzma.so",
        };
        for (const char* path : paths) {
            void* handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
            if (handle == nullptr) continue;
            auto crc = reinterpret_cast<void (*)()>(
                dlsym(handle, "CrcGenerateTable"));
            auto crc64 = reinterpret_cast<void (*)()>(
                dlsym(handle, "Crc64GenerateTable"));
            auto construct = reinterpret_cast<decltype(LzmaApi::construct)>(
                dlsym(handle, "XzUnpacker_Construct"));
            auto finished = reinterpret_cast<decltype(LzmaApi::finished)>(
                dlsym(handle, "XzUnpacker_IsStreamWasFinished"));
            auto release = reinterpret_cast<decltype(LzmaApi::release)>(
                dlsym(handle, "XzUnpacker_Free"));
            auto code = reinterpret_cast<decltype(LzmaApi::code)>(
                dlsym(handle, "XzUnpacker_Code"));
            if (crc == nullptr || construct == nullptr || finished == nullptr ||
                release == nullptr || code == nullptr) {
                dlclose(handle);
                continue;
            }
            crc();
            if (crc64 != nullptr) crc64();
            auto* result = new LzmaApi{
                construct, finished, release, code,
                reinterpret_cast<decltype(LzmaApi::code_q)>(
                    reinterpret_cast<void*>(code))};
            return result;
        }
        return nullptr;
    }();
    return api;
}

bool DecompressDebugData(const std::vector<uint8_t>& compressed,
                         std::vector<uint8_t>* output) {
    const LzmaApi* api = LoadLzma();
    if (api == nullptr || output == nullptr) return false;
    const LzmaAlloc allocator{LzmaAllocate, LzmaRelease};
    alignas(16) uint64_t state[512]{};
    api->construct(state, &allocator);
    std::vector<uint8_t> decoded;
    size_t input_offset = 0;
    size_t output_size = 0;
    bool ok = true;
    while (true) {
        try {
            decoded.resize(std::min(kMaxDebugImage, output_size + 0x10000));
        } catch (...) {
            ok = false;
            break;
        }
        size_t output_room = decoded.size() - output_size;
        size_t input_room = compressed.size() - input_offset;
        auto status = LzmaStatus::NotSpecified;
        const int result = android_get_device_api_level() >= 29
                               ? api->code_q(
                                     state, decoded.data() + output_size,
                                     &output_room, compressed.data() + input_offset,
                                     &input_room, 1, LzmaFinish::Any, &status)
                               : api->code(
                                     state, decoded.data() + output_size,
                                     &output_room, compressed.data() + input_offset,
                                     &input_room, LzmaFinish::Any, &status);
        if (result != 0) {
            ok = false;
            break;
        }
        output_size += output_room;
        input_offset += input_room;
        if (status != LzmaStatus::NotFinished) break;
        if (output_room == 0 && input_room == 0) {
            ok = false;
            break;
        }
    }
    const bool finished = api->finished(state) != 0;
    api->release(state);
    if (!ok || !finished || output_size > kMaxDebugImage) return false;
    decoded.resize(output_size);
    *output = std::move(decoded);
    return true;
}

class FuseImage {
public:
    bool Locate(const std::string& maps_path) {
        static std::atomic<int> locate_logs{0};
        if (locate_logs.fetch_add(1, std::memory_order_relaxed) == 0) {
            __android_log_print(ANDROID_LOG_INFO, kTag, "locate begin");
        }
        std::vector<Mapping> mappings;
        if (!ReadMappings(maps_path, &mappings)) {
            __android_log_print(ANDROID_LOG_WARN, kTag, "self maps unavailable");
            return false;
        }
        static std::atomic<int> diagnostic_logs{0};
        if (diagnostic_logs.fetch_add(1, std::memory_order_relaxed) == 0) {
            size_t candidates = 0;
            for (const auto& mapping : mappings) {
                if (mapping.path.find("MediaProvider") != std::string::npos &&
                    EndsWith(mapping.path, ".apk")) {
                    ++candidates;
                }
            }
            __android_log_print(ANDROID_LOG_INFO, kTag,
                                "mappings=%zu MediaProvider_apk=%zu",
                                mappings.size(), candidates);
        }
        // File mappings can appear before dlopen completes, and can disappear
        // while we parse maps. Only the linker's registered load bias is trusted.
        dl_iterate_phdr([](dl_phdr_info* info, size_t, void* opaque) {
            auto* self = static_cast<FuseImage*>(opaque);
            const std::string name = info->dlpi_name == nullptr ? "" : info->dlpi_name;
            if (!EndsWith(name, "/libfuse_jni.so")) return 0;
            self->loaded_name_ = name;
            self->bias_ = info->dlpi_addr;
            for (size_t i = 0; i < info->dlpi_phnum; ++i) {
                const auto& segment = info->dlpi_phdr[i];
                if (segment.p_type == PT_LOAD && (segment.p_flags & PF_X))
                    self->code_ranges_.emplace_back(info->dlpi_addr + segment.p_vaddr,
                        info->dlpi_addr + segment.p_vaddr + segment.p_memsz);
            }
            return 1;
        }, this);
        if (loaded_name_.empty() || code_ranges_.empty()) return false;
        const auto archive = loaded_name_.find(".apk!");
        if (archive == std::string::npos) {
            return ReadFile(loaded_name_, &image_) && ParseHeader(image_, &header_);
        }
        const auto path = loaded_name_.substr(0, archive + 4);
        for (const auto& mapping : mappings) {
            if (mapping.path != path) continue;
            std::vector<uint8_t> candidate;
            uintptr_t bias = 0;
            if (LoadApkEntry(mapping, &candidate, &bias) && bias == bias_) {
                if (!ParseHeader(candidate, &header_)) continue;
                image_ = std::move(candidate);
                return true;
            }
        }
        return false;
    }

    uintptr_t FindSymbol(const std::string& name) {
        uintptr_t address = 0;
        if (LookupSymbol(image_, header_, bias_, name, kSectionDynsym, &address) ||
            LookupSymbol(image_, header_, bias_, name, kSectionSymtab, &address)) {
            return Executable(address) ? address : 0;
        }
        LoadDebugImage();
        if (debug_image_.empty()) return 0;
        Elf64Header debug_header;
        if (!ParseHeader(debug_image_, &debug_header)) return 0;
        return LookupSymbol(debug_image_, debug_header, bias_, name, kSectionSymtab,
                            &address)
                   && Executable(address) ? address : 0;
    }

    std::vector<uintptr_t> FindPltSlots(const std::string& name) const {
        std::vector<uintptr_t> slots;
        for (size_t section_index = 0; section_index < header_.shnum;
             ++section_index) {
            Elf64SectionHeader relocation;
            if (!SectionHeader(image_, header_, section_index, &relocation) ||
                relocation.link >= header_.shnum) {
                continue;
            }
            const bool rela = relocation.type == kSectionRela &&
                              relocation.entsize == sizeof(Elf64Rela);
            const bool rel = relocation.type == kSectionRel &&
                             relocation.entsize == sizeof(Elf64Rel);
            if (!rela && !rel) continue;
            Elf64SectionHeader symbols;
            if (!SectionHeader(image_, header_, relocation.link, &symbols) ||
                symbols.entsize != sizeof(Elf64Symbol) ||
                symbols.link >= header_.shnum) {
                continue;
            }
            std::vector<uint8_t> strings;
            if (!SectionBytes(image_, header_, symbols.link, &strings)) continue;
            const size_t count =
                static_cast<size_t>(relocation.size / relocation.entsize);
            for (size_t index = 0; index < count; ++index) {
                uint64_t offset = 0;
                uint64_t info = 0;
                if (rela) {
                    Elf64Rela entry;
                    if (!ReadStruct(image_, static_cast<size_t>(relocation.offset) +
                                                index * sizeof(Elf64Rela),
                                    &entry)) {
                        continue;
                    }
                    offset = entry.offset;
                    info = entry.info;
                } else {
                    Elf64Rel entry;
                    if (!ReadStruct(image_, static_cast<size_t>(relocation.offset) +
                                                index * sizeof(Elf64Rel),
                                    &entry)) {
                        continue;
                    }
                    offset = entry.offset;
                    info = entry.info;
                }
                const uint32_t type = static_cast<uint32_t>(info);
                const bool accepted =
                    type == kRelaAarch64JumpSlot ||
                    type == kRelaAarch64GlobDat || type == kRelaX64JumpSlot ||
                    type == kRelaX64GlobDat;
                if (!accepted) continue;
                const size_t symbol_index = static_cast<size_t>(info >> 32);
                Elf64Symbol symbol;
                if (!ReadStruct(image_, static_cast<size_t>(symbols.offset) +
                                           symbol_index * sizeof(Elf64Symbol),
                                &symbol)) {
                    continue;
                }
                std::string symbol_name;
                if (ReadCString(strings, symbol.name, &symbol_name) &&
                    symbol_name == name) {
                    slots.push_back(bias_ + static_cast<uintptr_t>(offset));
                }
            }
        }
        std::sort(slots.begin(), slots.end());
        slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
        return slots;
    }

private:
    bool Executable(uintptr_t address) const {
        for (const auto& range : code_ranges_) if (address >= range.first && address < range.second) return true;
        return false;
    }
    static bool ReadMappings(const std::string& maps_path,
                             std::vector<Mapping>* mappings) {
        const int fd = open(maps_path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            __android_log_print(ANDROID_LOG_WARN, kTag,
                                "maps open failed path=%s errno=%d",
                                maps_path.c_str(), errno);
            return false;
        }
        std::vector<uint8_t> bytes;
        const bool read_ok = ReadAll(fd, 16 * 1024 * 1024, &bytes);
        close(fd);
        if (!read_ok || bytes.empty()) {
            __android_log_print(ANDROID_LOG_WARN, kTag,
                                "maps read failed path=%s errno=%d",
                                maps_path.c_str(), errno);
            return false;
        }
        const std::string content(reinterpret_cast<const char*>(bytes.data()),
                                  bytes.size());
        size_t line_start = 0;
        while (line_start < content.size()) {
            const size_t newline = content.find('\n', line_start);
            const std::string line =
                content.substr(line_start, newline == std::string::npos
                                            ? std::string::npos
                                            : newline - line_start);
            if (newline == std::string::npos) line_start = content.size();
            else line_start = newline + 1;
            const auto space = line.find(' ');
            if (space == std::string::npos) return false;
            const auto range = line.substr(0, space);
            const auto dash = range.find('-');
            if (dash == std::string::npos) return false;
            const auto first = std::find_if(
                line.begin() + static_cast<std::ptrdiff_t>(space),
                line.end(), [](char c) { return c != ' '; });
            if (first == line.end()) continue;
            size_t fields = 0;
            auto cursor = first;
            size_t offset = 0;
            std::string path;
            while (cursor != line.end()) {
                while (cursor != line.end() && *cursor == ' ') ++cursor;
                if (cursor == line.end()) break;
                auto end = std::find(cursor, line.end(), ' ');
                std::string token(cursor, end);
                if (fields == 1) {
                    offset = static_cast<size_t>(
                        std::stoull(token, nullptr, 16));
                } else if (fields == 4) {
                    path = token;
                }
                ++fields;
                if (end == line.end()) break;
                cursor = end;
            }
            if (fields < 5 || path.empty() || path.front() != '/') continue;
            Mapping mapping;
            mapping.start = static_cast<uintptr_t>(
                std::stoull(range.substr(0, dash), nullptr, 16));
            mapping.offset = offset;
            mapping.path = std::move(path);
            mappings->push_back(std::move(mapping));
        }
        return !mappings->empty();
    }

    static bool ReadFile(const std::string& path, std::vector<uint8_t>* bytes) {
        const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        const bool ok = ReadAll(fd, kMaxElfImage, bytes);
        close(fd);
        return ok;
    }

    static uint16_t Little16(const uint8_t* bytes, size_t offset) {
        return static_cast<uint16_t>(bytes[offset]) |
               (static_cast<uint16_t>(bytes[offset + 1]) << 8);
    }

    static uint32_t Little32(const uint8_t* bytes, size_t offset) {
        return static_cast<uint32_t>(bytes[offset]) |
               (static_cast<uint32_t>(bytes[offset + 1]) << 8) |
               (static_cast<uint32_t>(bytes[offset + 2]) << 16) |
               (static_cast<uint32_t>(bytes[offset + 3]) << 24);
    }

    static bool LoadApkEntry(const Mapping& mapped,
                             std::vector<uint8_t>* image, uintptr_t* bias) {
        const int fd = open(mapped.path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            __android_log_print(ANDROID_LOG_WARN, kTag,
                                "APK open failed path=%s errno=%d",
                                mapped.path.c_str(), errno);
            return false;
        }
        struct stat file_info {};
        if (fstat(fd, &file_info) < 0 || file_info.st_size <= 0) {
            close(fd);
            return false;
        }
        const uint64_t file_size = static_cast<uint64_t>(file_info.st_size);
        const size_t probe_start = mapped.offset > 65536 ? mapped.offset - 65536 : 0;
        for (size_t probe = probe_start; probe + 30 < mapped.offset; ++probe) {
            uint8_t header[30]{};
            if (!ReadAt(fd, header, sizeof(header), probe)) {
                close(fd);
                return false;
            }
            if (Little32(header, 0) != kZipLocalHeaderMagic ||
                Little16(header, 8) != 0) {
                continue;
            }
            const uint32_t compressed_size = Little32(header, 18);
            const uint32_t uncompressed_size = Little32(header, 22);
            const uint16_t name_size = Little16(header, 26);
            const uint16_t extra_size = Little16(header, 28);
            if (name_size == 0 || name_size > 512 ||
                compressed_size != uncompressed_size ||
                uncompressed_size == 0 ||
                uncompressed_size > kMaxElfImage) {
                continue;
            }
            const size_t data_offset =
                probe + 30u + static_cast<size_t>(name_size) + extra_size;
            if (mapped.offset < data_offset ||
                mapped.offset >= data_offset + uncompressed_size) {
                continue;
            }
            std::vector<char> name(name_size);
            if (!ReadAt(fd, name.data(), name_size, probe + 30)) {
                close(fd);
                return false;
            }
            if (!EndsWith(std::string(name.data(), name.size()),
                          "/libfuse_jni.so")) {
                continue;
            }
            __android_log_print(ANDROID_LOG_INFO, kTag,
                                "FuseJni APK entry mapped=%zu entry=%zu size=%u",
                                mapped.offset, data_offset, uncompressed_size);
            if (data_offset > file_size ||
                static_cast<uint64_t>(uncompressed_size) >
                    file_size - data_offset) {
                close(fd);
                return false;
            }
            image->resize(uncompressed_size);
            if (!ReadAt(fd, image->data(), uncompressed_size, data_offset)) {
                close(fd);
                __android_log_print(ANDROID_LOG_WARN, kTag,
                                    "FuseJni APK read failed size=%zu",
                                    image->size());
                return false;
            }
            Elf64Header header_value;
            if (!ParseHeader(*image, &header_value)) {
                __android_log_print(ANDROID_LOG_WARN, kTag,
                                    "FuseJni APK entry is not ELF");
                close(fd);
                return false;
            }
            Elf64ProgramHeader first_load;
            if (!FirstLoadSegment(*image, header_value, &first_load) ||
                mapped.start < mapped.offset - data_offset) {
                __android_log_print(ANDROID_LOG_WARN, kTag,
                                    "FuseJni APK program header invalid");
                close(fd);
                return false;
            }
            const uintptr_t in_entry = mapped.offset - data_offset;
            const uintptr_t entry_base = mapped.start - in_entry;
            if (entry_base < first_load.vaddr) {
                __android_log_print(ANDROID_LOG_WARN, kTag,
                                    "FuseJni APK load bias invalid base=%lx vaddr=%llx",
                                    static_cast<unsigned long>(entry_base),
                                    static_cast<unsigned long long>(first_load.vaddr));
                close(fd);
                return false;
            }
            *bias = entry_base - static_cast<uintptr_t>(first_load.vaddr);
            close(fd);
            return true;
        }
        close(fd);
        return false;
    }

    void LoadDebugImage() {
        if (debug_loaded_) return;
        debug_loaded_ = true;
        std::vector<uint8_t> section_names;
        if (!SectionBytes(image_, header_, header_.shstrndx, &section_names)) return;
        for (size_t index = 0; index < header_.shnum; ++index) {
            Elf64SectionHeader section;
            if (!SectionHeader(image_, header_, index, &section) ||
                section.type != kSectionProgbits) {
                continue;
            }
            std::string name;
            if (!ReadCString(section_names, section.name, &name) ||
                name != ".gnu_debugdata") {
                continue;
            }
            std::vector<uint8_t> compressed;
            if (SectionBytes(image_, section, &compressed)) {
                DecompressDebugData(compressed, &debug_image_);
            }
            return;
        }
    }

    std::string loaded_name_;
    std::vector<std::pair<uintptr_t, uintptr_t>> code_ranges_;
    std::vector<uint8_t> image_;
    Elf64Header header_{};
    uintptr_t bias_ = 0;
    std::vector<uint8_t> debug_image_;
    bool debug_loaded_ = false;
};

struct CxxString {
    uint64_t storage[3]{};
};

enum class StringLayout { Classic, Alternate };

using AssignFunction = CxxString* (*)(CxxString*, const char*, size_t);
using DestructFunction = void (*)(CxxString*);

struct StringAbi {
    AssignFunction assign = nullptr;
    DestructFunction destroy = nullptr;
    StringLayout layout = StringLayout::Classic;
};

void* LookupGlobal(const char* name) {
    void* address = dlsym(RTLD_DEFAULT, name);
    if (address != nullptr) return address;
    void* libcxx = dlopen("libc++.so", RTLD_NOW | RTLD_LOCAL);
    if (libcxx == nullptr) return nullptr;
    address = dlsym(libcxx, name);
    return address;
}

bool ResolveStringAbi(FuseImage* image, StringAbi* abi) {
    const char* assign_names[] = {
        "_ZNSt6__ndk112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6assignEPKcm",
        "_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE6assignEPKcm",
    };
    const char* destroy_names[] = {
        "_ZNSt6__ndk112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev",
        "_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev",
    };
    uintptr_t assign = 0;
    uintptr_t destroy = 0;
    for (const char* name : assign_names) {
        assign = image->FindSymbol(name);
        if (assign == 0) {
            assign = reinterpret_cast<uintptr_t>(LookupGlobal(name));
        }
        if (assign != 0) break;
    }
    for (const char* name : destroy_names) {
        destroy = image->FindSymbol(name);
        if (destroy == 0) {
            destroy = reinterpret_cast<uintptr_t>(LookupGlobal(name));
        }
        if (destroy != 0) break;
    }
    if (assign == 0 || destroy == 0) return false;
    abi->assign = reinterpret_cast<AssignFunction>(assign);
    abi->destroy = reinterpret_cast<DestructFunction>(destroy);

    CxxString probe{};
    abi->assign(&probe, "Z", 1);
    const auto* bytes = reinterpret_cast<const uint8_t*>(probe.storage);
    const uint8_t first = bytes[0];
    const uint8_t last = bytes[23];
    const uint8_t second = bytes[1];
    abi->destroy(&probe);
    if (first == 'Z' && (last == 1 || last == 2)) {
        abi->layout = StringLayout::Classic;
        return true;
    }
    if ((first == 1 || first == 2) && second == 'Z') {
        abi->layout = StringLayout::Alternate;
        return true;
    }
    if (first == 'Z') {
        abi->layout = StringLayout::Classic;
        return true;
    }
    return false;
}

std::string ReadCxxString(const CxxString* value, StringLayout layout) {
    if (value == nullptr) return {};
    const auto* bytes = reinterpret_cast<const uint8_t*>(value->storage);
    if (layout == StringLayout::Classic) {
        const uint8_t last = bytes[23];
        if ((last & 0x80) == 0) {
            const size_t size = last & 0x7f;
            return size < 23 ? std::string(reinterpret_cast<const char*>(bytes), size)
                             : std::string();
        }
        const auto* data = reinterpret_cast<const char*>(value->storage[0]);
        const size_t size = static_cast<size_t>(value->storage[1]);
        return data != nullptr && size <= 0x100000
                   ? std::string(data, size)
                   : std::string();
    }
    const uint8_t first = bytes[0];
    if ((first & 1) == 0) {
        const size_t size = first >> 1;
        return size < 23
                   ? std::string(reinterpret_cast<const char*>(bytes + 1), size)
                   : std::string();
    }
    const size_t size = static_cast<size_t>(value->storage[1]);
    const auto* data = reinterpret_cast<const char*>(value->storage[2]);
    return data != nullptr && size <= 0x100000 ? std::string(data, size)
                                               : std::string();
}

void* BinderSymbol(const char* library, const char* symbol) {
    void* handle = dlopen(library, RTLD_NOW | RTLD_LOCAL);
    return handle == nullptr ? nullptr : dlsym(handle, symbol);
}

int32_t BinderCallerUid() {
    using BinderNdkUid = int32_t (*)();
    using BinderSelf = void* (*)();
    using BinderUid = int32_t (*)(const void*);
    static auto ndk_uid = reinterpret_cast<BinderNdkUid>(
        BinderSymbol("libbinder_ndk.so", "AIBinder_getCallingUid"));
    static auto binder_self = reinterpret_cast<BinderSelf>(
        BinderSymbol("libbinder.so", "_ZN7android14IPCThreadState4selfEv"));
    static auto binder_uid = reinterpret_cast<BinderUid>(
        BinderSymbol("libbinder.so",
                     "_ZNK7android14IPCThreadState13getCallingUidEv"));
    int32_t uid = -1;
    if (ndk_uid != nullptr) uid = ndk_uid();
    if (uid < 10000 && binder_self != nullptr && binder_uid != nullptr) {
        void* state = binder_self();
        if (state != nullptr) uid = binder_uid(state);
    }
    return uid >= 10000 && uid != static_cast<int32_t>(getuid()) ? uid : -1;
}

int32_t BinderCallerPid() {
    using BinderNdkPid = int32_t (*)();
    using BinderSelf = void* (*)();
    using BinderPid = int32_t (*)(const void*);
    static auto ndk_pid = reinterpret_cast<BinderNdkPid>(
        BinderSymbol("libbinder_ndk.so", "AIBinder_getCallingPid"));
    static auto binder_self = reinterpret_cast<BinderSelf>(
        BinderSymbol("libbinder.so", "_ZN7android14IPCThreadState4selfEv"));
    static auto binder_pid = reinterpret_cast<BinderPid>(
        BinderSymbol("libbinder.so",
                     "_ZNK7android14IPCThreadState13getCallingPidEv"));
    int32_t pid = -1;
    if (ndk_pid != nullptr) pid = ndk_pid();
    if (pid <= 0 && binder_self != nullptr && binder_pid != nullptr) {
        void* state = binder_self();
        if (state != nullptr) pid = binder_pid(state);
    }
    return pid > 0 && pid != getpid() ? pid : -1;
}

std::string ProcessPackage(int32_t pid) {
    if (pid <= 0) return {};
    const std::string path = "/proc/" + std::to_string(pid) + "/cmdline";
    const int fd = open(path.c_str(), 0 | O_CLOEXEC);
    if (fd < 0) return {};
    std::vector<uint8_t> bytes;
    const bool read_ok = ReadAll(fd, 512, &bytes);
    close(fd);
    if (!read_ok) return {};
    const auto end = std::find(bytes.begin(), bytes.end(), 0);
    std::string package(reinterpret_cast<const char*>(bytes.data()),
                        static_cast<size_t>(end - bytes.begin()));
    const auto colon = package.find(':');
    if (colon != std::string::npos) package.resize(colon);
    return core::ValidatePackageName(package).empty() ? package : std::string();
}

int64_t MonotonicMs() {
    timespec time{};
    clock_gettime(CLOCK_MONOTONIC, &time);
    return static_cast<int64_t>(time.tv_sec) * 1000 +
           time.tv_nsec / 1000000;
}

struct SavedCaller {
    int32_t uid;
    int32_t pid;
    int64_t token;
    int64_t timestamp;
};
thread_local std::vector<SavedCaller> saved_callers;
thread_local int32_t fuse_caller_uid = -1;

void ClearSavedCallerIdentity() { saved_callers.clear(); }

int32_t SavedCallerUid() {
    if (saved_callers.empty()) return -1;
    const auto age = MonotonicMs() - saved_callers.back().timestamp;
    if (age < 0 || age > kSavedCallerHardLimitMs) { ClearSavedCallerIdentity(); return -1; }
    return saved_callers.back().uid;
}

void SaveCallerIdentity(int32_t uid, int32_t pid, int64_t token) {
    if (saved_callers.size() >= 64) { ClearSavedCallerIdentity(); uid = -1; pid = -1; }
    saved_callers.push_back({uid, pid, token, MonotonicMs()});
}

void RestoreCallerIdentity(int64_t token) {
    for (size_t i = saved_callers.size(); i > 0; --i) {
        if (saved_callers[i - 1].token == token) { saved_callers.resize(i - 1); return; }
    }
    ClearSavedCallerIdentity();
}

std::string SavedCallerPackage() {
    return SavedCallerUid() < 10000 ? std::string() : ProcessPackage(saved_callers.back().pid);
}

struct ScopedFuseCaller {
    int32_t previous = fuse_caller_uid;
    explicit ScopedFuseCaller(int32_t uid) { fuse_caller_uid = uid; }
    ~ScopedFuseCaller() { fuse_caller_uid = previous; }
};

struct RuntimeState {
    std::mutex mutex;
    FusePolicySet rules;
    bool zero_width_enabled = false;
    bool fixer_enabled = true;
    std::string app_data_dir;
    StringAbi strings;
    std::atomic<bool> installed{false};
};

RuntimeState& State() {
    static RuntimeState state;
    return state;
}

thread_local CxxString tls_cleaned{};

int32_t CallerUid() {
    const int32_t binder = BinderCallerUid();
    if (binder >= 10000) return binder;
    const int32_t saved = SavedCallerUid();
    if (saved >= 10000) return saved;
    return fuse_caller_uid;
}

std::string CallerPackageForPath(int32_t uid, const std::string& path) {
    if (uid < 10000) return {};
    std::string package;
    if (BinderCallerUid() == uid) package = ProcessPackage(BinderCallerPid());
    if (package.empty() && SavedCallerUid() == uid) package = SavedCallerPackage();
    if (!package.empty()) return package;

    auto& state = State();
    std::lock_guard<std::mutex> lock(state.mutex);
    std::string relative;
    if (!NormalizeFuseStoragePath(path, uid / 100000, &relative)) return {};
    std::string unique;
    for (const auto& rule : state.rules) {
        if (rule.uid != uid) {
            continue;
        }
        const std::string& candidate = rule.policy.package_name();
        if (!unique.empty() && unique != candidate) return {};
        unique = candidate;
    }
    return unique;
}

bool ConfiguredOrPrivateAccess(const std::string& path, int32_t uid,
                               const std::string& caller_package) {
    if (uid < 10000) return false;
    auto& state = State();
    std::lock_guard<std::mutex> lock(state.mutex);
    return FuseStorageAccessAllowed(state.rules, uid, path, nullptr,
                                    caller_package) ||
           PrivateOwnerSqliteAccessAllowed(state.rules, uid, path,
                                           caller_package);
}

bool UsesUserspace(const std::string& path, int32_t uid,
                   const std::string& caller_package) {
    if (uid < 10000) return false;
    auto& state = State();
    std::lock_guard<std::mutex> lock(state.mutex);
    return FuseNeedsUserspace(state.rules, uid, path, caller_package);
}

CxxString* ConstructString(const std::string& value) {
    auto& state = State();
    CxxString* result = &tls_cleaned;
    *result = CxxString{};
    state.strings.assign(result, value.data(), value.size());
    return result;
}

void DestroyString(CxxString* value) {
    if (value == nullptr) return;
    State().strings.destroy(value);
}

using IsAppFunction = bool (*)(const void*, const CxxString*, uint32_t);
using IsUserFunction = bool (*)(const void*, const void*, const CxxString*);
using IsPackageFunction = bool (*)(const CxxString*, const CxxString*);
using IsBpfFunction = bool (*)(const CxxString*);
using ShouldOpenFunction = bool (*)(const void*, int32_t, bool,
                                    const CxxString*);
using ClearCallingIdentityFunction = int64_t (*)(void*);
using RestoreCallingIdentityFunction = void (*)(void*, int64_t);

std::atomic<IsAppFunction> original_is_app{nullptr};
std::atomic<IsUserFunction> original_is_user{nullptr};
std::atomic<IsPackageFunction> original_is_package{nullptr};
std::atomic<IsBpfFunction> original_is_bpf{nullptr};
std::atomic<ShouldOpenFunction> original_should_open{nullptr};
std::atomic<ClearCallingIdentityFunction> original_clear_identity{nullptr};
std::atomic<RestoreCallingIdentityFunction> original_restore_identity{nullptr};

int64_t HookedClearCallingIdentity(void* state) {
    int32_t uid = BinderCallerUid();
    int32_t pid = BinderCallerPid();
    if (uid < 10000 && SavedCallerUid() >= 10000) {
        uid = SavedCallerUid(); pid = saved_callers.back().pid;
    }
    auto original = original_clear_identity.load(std::memory_order_acquire);
    if (original == nullptr) return 0;
    const auto token = original(state);
    SaveCallerIdentity(uid, pid, token);
    return token;
}

void HookedRestoreCallingIdentity(void* state, int64_t token) {
    auto original = original_restore_identity.load(std::memory_order_acquire);
    if (original != nullptr) original(state, token);
    RestoreCallerIdentity(token);
}

bool HookedIsApp(const void* fuse, const CxxString* value, uint32_t uid) {
    auto& state = State();
    const int32_t caller = static_cast<int32_t>(uid);
    ScopedFuseCaller caller_scope(caller);
    auto original = original_is_app.load(std::memory_order_acquire);
    if (original == nullptr) return false;
    const std::string path = ReadCxxString(value, state.strings.layout);
    if (original(fuse, value, uid)) return true;
    const std::string package = CallerPackageForPath(caller, path);
    if (ConfiguredOrPrivateAccess(path, caller, package)) return true;
    if (!state.zero_width_enabled || !HasDefaultIgnorable(path)) return false;
    const std::string cleaned = RemoveDefaultIgnorable(path);
    CxxString* temporary = ConstructString(cleaned);
    const bool result = original(fuse, temporary, uid);
    DestroyString(temporary);
    return result || ConfiguredOrPrivateAccess(cleaned, caller, package);
}

bool HookedIsUser(const void* request, const void* fuse,
                  const CxxString* value) {
    auto original = original_is_user.load(std::memory_order_acquire);
    if (original == nullptr) return false;
    auto& state = State();
    const std::string path = ReadCxxString(value, state.strings.layout);
    if (!state.zero_width_enabled || !HasDefaultIgnorable(path)) {
        return original(request, fuse, value);
    }
    CxxString* temporary = ConstructString(RemoveDefaultIgnorable(path));
    const bool result = original(request, fuse, temporary);
    DestroyString(temporary);
    return result;
}

bool HookedIsPackage(const CxxString* path, const CxxString* fuse_path) {
    auto original = original_is_package.load(std::memory_order_acquire);
    if (original == nullptr) return false;
    auto& state = State();
    const std::string value = ReadCxxString(path, state.strings.layout);
    if (!state.zero_width_enabled || !HasDefaultIgnorable(value)) {
        return original(path, fuse_path);
    }
    CxxString* temporary = ConstructString(RemoveDefaultIgnorable(value));
    const bool result = original(temporary, fuse_path);
    DestroyString(temporary);
    return result;
}

bool HookedIsBpf(const CxxString* path) {
    auto original = original_is_bpf.load(std::memory_order_acquire);
    if (original == nullptr) return false;
    auto& state = State();
    const std::string value = ReadCxxString(path, state.strings.layout);
    if (!state.zero_width_enabled || !HasDefaultIgnorable(value)) {
        return original(path);
    }
    CxxString* temporary = ConstructString(RemoveDefaultIgnorable(value));
    const bool result = original(temporary);
    DestroyString(temporary);
    return result;
}

bool HookedShouldOpen(const void* daemon, int32_t fd, bool for_read,
                      const CxxString* path) {
    auto original = original_should_open.load(std::memory_order_acquire);
    if (original == nullptr) return false;
    if (original(daemon, fd, for_read, path)) return true;
    const std::string value =
        ReadCxxString(path, State().strings.layout);
    const int32_t uid = CallerUid();
    if (UsesUserspace(value, uid, CallerPackageForPath(uid, value))) return true;
    if (!State().zero_width_enabled || !HasDefaultIgnorable(value)) return false;
    const std::string cleaned = RemoveDefaultIgnorable(value);
    return UsesUserspace(cleaned, uid, CallerPackageForPath(uid, cleaned));
}

bool HookFunction(const std::string& name, uintptr_t address, void* replacement,
                  void** original, bool required) {
    if (address == 0) {
        __android_log_print(required ? ANDROID_LOG_WARN : ANDROID_LOG_DEBUG, kTag,
                            "symbol missing name=%s required=%d", name.c_str(),
                            required);
        return !required;
    }
    void* resolved = nullptr;
    const int result = DobbyHook(reinterpret_cast<void*>(address), replacement,
                                 &resolved);
    if (result != 0 || resolved == nullptr) {
        __android_log_print(ANDROID_LOG_WARN, kTag,
                            "hook failed name=%s address=%p result=%d",
                            name.c_str(), reinterpret_cast<void*>(address), result);
        return false;
    }
    *original = resolved;
    __android_log_print(ANDROID_LOG_INFO, kTag, "hook ok name=%s address=%p",
                        name.c_str(), reinterpret_cast<void*>(address));
    return true;
}

bool InstallCallerIdentityHooks() {
    const uintptr_t clear = reinterpret_cast<uintptr_t>(
        BinderSymbol("libbinder.so",
                     "_ZN7android14IPCThreadState20clearCallingIdentityEv"));
    uintptr_t restore = reinterpret_cast<uintptr_t>(
        BinderSymbol("libbinder.so",
                     "_ZN7android14IPCThreadState22restoreCallingIdentityEl"));
    if (restore == 0) {
        restore = reinterpret_cast<uintptr_t>(
            BinderSymbol("libbinder.so",
                         "_ZN7android14IPCThreadState21restoreCallingIdentityEl"));
    }
    void* loaded_clear = nullptr;
    void* loaded_restore = nullptr;
    const bool clear_ok = HookFunction(
        "clearCallingIdentity", clear,
        reinterpret_cast<void*>(HookedClearCallingIdentity), &loaded_clear,
        false);
    const bool restore_ok = HookFunction(
        "restoreCallingIdentity", restore,
        reinterpret_cast<void*>(HookedRestoreCallingIdentity), &loaded_restore,
        false);
    if (loaded_clear != nullptr) {
        original_clear_identity.store(
            reinterpret_cast<ClearCallingIdentityFunction>(loaded_clear),
            std::memory_order_release);
    }
    if (loaded_restore != nullptr) {
        original_restore_identity.store(
            reinterpret_cast<RestoreCallingIdentityFunction>(loaded_restore),
            std::memory_order_release);
    }
    return clear_ok && restore_ok;
}

struct FuseFileInfo {
    int32_t flags;
    uint32_t bit_flags;
    uint32_t padding;
    uint32_t align_fh;
    uint64_t fh;
    uint32_t passthrough_fh;
    uint32_t align_lock_owner;
    uint64_t lock_owner;
    uint32_t poll_events;
    int32_t backing_id;
};

struct MediaProviderHandle {
    int32_t fd;
};

static_assert(offsetof(FuseFileInfo, fh) == 16);
static_assert(offsetof(FuseFileInfo, passthrough_fh) == 24);
static_assert(offsetof(FuseFileInfo, backing_id) == 44);

using ReplyOpenFunction = int (*)(void*, const FuseFileInfo*);
using ReplyCreateFunction = int (*)(void*, const void*, const FuseFileInfo*);
using PassthroughEnableFunction = int (*)(void*, uint32_t);
using PassthroughOpenFunction = int (*)(void*, int32_t);

std::atomic<ReplyOpenFunction> original_reply_open{nullptr};
std::atomic<ReplyCreateFunction> original_reply_create{nullptr};
std::atomic<PassthroughEnableFunction> original_passthrough_enable{nullptr};
std::atomic<PassthroughOpenFunction> original_passthrough_open{nullptr};

struct FuseRequestContext { uid_t uid; gid_t gid; pid_t pid; mode_t umask; };
using RequestContextFunction = const FuseRequestContext* (*)(void*);
std::atomic<RequestContextFunction> request_context{nullptr};

using ReqUserdataFunction = void* (*)(void*);
using ReplyErrFunction = int (*)(void*, int);
using ReplyEntryFunction = int (*)(void*, const void*);
using FuseOpenFunction = int (*)(const char*, int, ...);
using FuseOpen2Function = int (*)(const char*, int);
using FuseMkdirFunction = int (*)(const char*, mode_t);
using FuseUnlinkFunction = int (*)(const char*);
using FuseRmdirFunction = int (*)(const char*);
using FuseRenameFunction = int (*)(const char*, const char*);

std::atomic<ReqUserdataFunction> original_req_userdata{nullptr};
std::atomic<ReplyErrFunction> original_reply_err{nullptr};
std::atomic<ReplyEntryFunction> original_reply_entry{nullptr};
std::atomic<FuseOpenFunction> original_fuse_open{nullptr};
std::atomic<FuseOpen2Function> original_fuse_open2{nullptr};
std::atomic<FuseMkdirFunction> original_fuse_mkdir{nullptr};
std::atomic<FuseUnlinkFunction> original_fuse_unlink{nullptr};
std::atomic<FuseRmdirFunction> original_fuse_rmdir{nullptr};
std::atomic<FuseRenameFunction> original_fuse_rename{nullptr};

struct FuseMonitorContext {
    int32_t uid = -1;
    int32_t pid = 0;
    int64_t timestamp_ms = 0;
    bool valid = false;
};

thread_local FuseMonitorContext g_fuse_monitor_ctx{};
thread_local bool g_in_fuse_monitor_emit = false;

std::mutex g_fuse_monitor_queue_mutex;
int g_fuse_monitor_queue_fd = -1;
std::string g_fuse_monitor_cache_dir;
std::string g_fuse_monitor_enabled_path;
std::string g_fuse_monitor_queue_path;
std::atomic<bool> g_fuse_monitor_enabled_cache{false};
std::atomic<int64_t> g_fuse_monitor_enabled_checked_ms{0};

int64_t WallClockMs() {
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

bool FuseMonitorEnabled() {
    if (g_fuse_monitor_enabled_path.empty()) return false;
    const int64_t now = MonotonicMs();
    const int64_t last = g_fuse_monitor_enabled_checked_ms.load(std::memory_order_relaxed);
    if (now - last < 1000 && last > 0) {
        return g_fuse_monitor_enabled_cache.load(std::memory_order_relaxed);
    }
    const bool enabled = access(g_fuse_monitor_enabled_path.c_str(), F_OK) == 0;
    g_fuse_monitor_enabled_cache.store(enabled, std::memory_order_relaxed);
    g_fuse_monitor_enabled_checked_ms.store(now, std::memory_order_relaxed);
    return enabled;
}

bool NormalizeFuseBackingPath(const char* raw, std::string* out) {
    if (raw == nullptr || *raw == '\0' || out == nullptr) return false;
    const std::string input(raw);
    static constexpr const char kDataMedia[] = "/data/media/";
    static constexpr const char kStorageEmulated[] = "/storage/emulated/";
    static constexpr const char kPassThrough[] = "/mnt/pass_through/";
    if (input.rfind(kDataMedia, 0) == 0) {
        *out = std::string(kStorageEmulated) + input.substr(sizeof(kDataMedia) - 1);
    } else if (input.rfind(kStorageEmulated, 0) == 0) {
        *out = input;
    } else if (input.rfind(kPassThrough, 0) == 0) {
        const size_t pos = input.find("/emulated/");
        if (pos == std::string::npos) return false;
        *out = std::string(kStorageEmulated) + input.substr(pos + 10);
    } else {
        return false;
    }
    while (out->size() > 1 && out->back() == '/') out->pop_back();
    return out->size() < 1024;
}

void ClearFuseMonitorContext() {
    g_fuse_monitor_ctx.valid = false;
}

void EmitFuseOperation(const char* op, const char* raw_path, const char* raw_target,
                       bool success, int err, bool is_directory) {
    if (g_in_fuse_monitor_emit || op == nullptr || raw_path == nullptr) return;
    if (!g_fuse_monitor_ctx.valid) return;
    const int64_t mono = MonotonicMs();
    if (mono - g_fuse_monitor_ctx.timestamp_ms > 5000) {
        g_fuse_monitor_ctx.valid = false;
        return;
    }
    const int32_t uid = g_fuse_monitor_ctx.uid;
    const int32_t pid = g_fuse_monitor_ctx.pid;
    if (uid < 1000 || uid == static_cast<int32_t>(getuid())) return;
    if (!FuseMonitorEnabled()) return;

    std::string path;
    if (!NormalizeFuseBackingPath(raw_path, &path)) return;
    std::string target;
    if (raw_target != nullptr && *raw_target != '\0') {
        if (!NormalizeFuseBackingPath(raw_target, &target)) return;
    }

    g_in_fuse_monitor_emit = true;
    FuseOperation packet;
    packet.timestamp_ms = WallClockMs();
    packet.uid = uid;
    packet.pid = pid;
    packet.error = success ? 0 : (err > 0 && err <= 4095 ? err : EIO);
    packet.flags = (success ? 1u : 0u) | (is_directory ? 4u : 0u);
    snprintf(packet.operation, sizeof(packet.operation), "%s", op);
    snprintf(packet.path, sizeof(packet.path), "%s", path.c_str());
    if (!target.empty()) {
        snprintf(packet.target, sizeof(packet.target), "%s", target.c_str());
    }

    {
        std::lock_guard<std::mutex> lock(g_fuse_monitor_queue_mutex);
        if (g_fuse_monitor_queue_fd < 0 && !g_fuse_monitor_queue_path.empty()) {
            g_fuse_monitor_queue_fd = open(g_fuse_monitor_queue_path.c_str(),
                                           O_CREAT | O_RDWR | O_APPEND | O_NOFOLLOW | O_CLOEXEC,
                                           0600);
        }
        if (g_fuse_monitor_queue_fd >= 0 &&
            flock(g_fuse_monitor_queue_fd, LOCK_EX | LOCK_NB) == 0) {
            struct stat st{};
            if (fstat(g_fuse_monitor_queue_fd, &st) == 0 && S_ISREG(st.st_mode) &&
                st.st_size <= static_cast<off_t>(sizeof(FuseOperation) * 511)) {
                const ssize_t ignored =
                    write(g_fuse_monitor_queue_fd, &packet, sizeof(packet));
                (void)ignored;
            }
            flock(g_fuse_monitor_queue_fd, LOCK_UN);
        }
    }
    g_in_fuse_monitor_emit = false;
}

void* HookedFuseReqUserdata(void* req) {
    auto original = original_req_userdata.load(std::memory_order_acquire);
    if (req != nullptr) {
        auto context = request_context.load(std::memory_order_acquire);
        if (context != nullptr) {
            const FuseRequestContext* caller = context(req);
            if (caller != nullptr) {
                g_fuse_monitor_ctx.uid = static_cast<int32_t>(caller->uid);
                g_fuse_monitor_ctx.pid = static_cast<int32_t>(caller->pid);
                g_fuse_monitor_ctx.timestamp_ms = MonotonicMs();
                g_fuse_monitor_ctx.valid = true;
            }
        }
    }
    return original != nullptr ? original(req) : nullptr;
}

int HookedFuseReplyErr(void* req, int err) {
    auto original = original_reply_err.load(std::memory_order_acquire);
    ClearFuseMonitorContext();
    return original != nullptr ? original(req, err) : -ENOSYS;
}

int HookedFuseReplyEntry(void* req, const void* entry) {
    auto original = original_reply_entry.load(std::memory_order_acquire);
    ClearFuseMonitorContext();
    return original != nullptr ? original(req, entry) : -ENOSYS;
}

int HookedFuseOpen(const char* path, int flags, ...) {
    mode_t mode = 0;
    const bool has_mode =
        (flags & O_CREAT) != 0 || ((flags & O_TMPFILE) == O_TMPFILE);
    if (has_mode) {
        va_list args;
        va_start(args, flags);
        mode = static_cast<mode_t>(va_arg(args, unsigned int));
        va_end(args);
    }
    auto original = original_fuse_open.load(std::memory_order_acquire);
    if (original == nullptr) {
        errno = ENOSYS;
        return -1;
    }
    const int fd = has_mode ? original(path, flags, mode) : original(path, flags);
    const int saved = errno;
    EmitFuseOperation((flags & O_CREAT) != 0 ? "open(create)" : "open",
                      path, nullptr, fd >= 0, fd >= 0 ? 0 : saved,
                      (flags & O_DIRECTORY) != 0);
    errno = saved;
    return fd;
}

int HookedFuseOpen2(const char* path, int flags) {
    auto original = original_fuse_open2.load(std::memory_order_acquire);
    if (original == nullptr) {
        errno = ENOSYS;
        return -1;
    }
    const int fd = original(path, flags);
    const int saved = errno;
    EmitFuseOperation((flags & O_CREAT) != 0 ? "open(create)" : "open",
                      path, nullptr, fd >= 0, fd >= 0 ? 0 : saved,
                      (flags & O_DIRECTORY) != 0);
    errno = saved;
    return fd;
}

int HookedFuseMkdir(const char* path, mode_t mode) {
    auto original = original_fuse_mkdir.load(std::memory_order_acquire);
    if (original == nullptr) {
        errno = ENOSYS;
        return -1;
    }
    const int rc = original(path, mode);
    const int saved = errno;
    EmitFuseOperation("mkdir", path, nullptr, rc == 0, rc == 0 ? 0 : saved, true);
    errno = saved;
    return rc;
}

int HookedFuseUnlink(const char* path) {
    auto original = original_fuse_unlink.load(std::memory_order_acquire);
    if (original == nullptr) {
        errno = ENOSYS;
        return -1;
    }
    const int rc = original(path);
    const int saved = errno;
    EmitFuseOperation("unlink", path, nullptr, rc == 0, rc == 0 ? 0 : saved, false);
    errno = saved;
    return rc;
}

int HookedFuseRmdir(const char* path) {
    auto original = original_fuse_rmdir.load(std::memory_order_acquire);
    if (original == nullptr) {
        errno = ENOSYS;
        return -1;
    }
    const int rc = original(path);
    const int saved = errno;
    EmitFuseOperation("rmdir", path, nullptr, rc == 0, rc == 0 ? 0 : saved, true);
    errno = saved;
    return rc;
}

int HookedFuseRename(const char* oldpath, const char* newpath) {
    auto original = original_fuse_rename.load(std::memory_order_acquire);
    if (original == nullptr) {
        errno = ENOSYS;
        return -1;
    }
    const int rc = original(oldpath, newpath);
    const int saved = errno;
    EmitFuseOperation("rename", oldpath, newpath, rc == 0, rc == 0 ? 0 : saved, false);
    errno = saved;
    return rc;
}

std::string FdPath(int32_t fd) {
    if (fd < 0) return {};
    char link[64]{};
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    char path[4097]{};
    const ssize_t size = readlink(link, path, sizeof(path) - 1);
    return size > 0 ? std::string(path, static_cast<size_t>(size)) : std::string();
}

int32_t FileInfoFd(const FuseFileInfo* info) {
    if (info == nullptr || info->fh == 0) return -1;
    const auto* handle = reinterpret_cast<const MediaProviderHandle*>(
        static_cast<uintptr_t>(info->fh));
    return handle->fd;
}

void PrepareSidecar(const std::string& storage_path) {
    if (storage_path.rfind("/storage/emulated/", 0) != 0 ||
        !EndsWith(storage_path, "-shm")) {
        return;
    }
    std::string backend = "/data/media/" + storage_path.substr(18);
    const auto slash = backend.rfind('/');
    if (slash == std::string::npos) return;
    std::string parent = backend.substr(0, slash);
    size_t start = 1;
    while (start < parent.size()) {
        const size_t next = parent.find('/', start);
        const std::string current =
            parent.substr(0, next == std::string::npos ? std::string::npos : next);
        mkdir(current.c_str(), 0770);
        if (next == std::string::npos) break;
        start = next + 1;
    }
    int fd = open(backend.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) fd = open(backend.c_str(),
                          O_RDWR | O_CREAT | O_CLOEXEC, 0660);
    if (fd < 0) return;
    struct stat stat_buffer {};
    if (fstat(fd, &stat_buffer) == 0 && stat_buffer.st_size < kSqliteShmMinSize) {
        if (stat_buffer.st_size > 0) ftruncate(fd, 0);
        ftruncate(fd, kSqliteShmMinSize);
    }
    close(fd);
}

bool DisablePassthrough(int32_t fd, const char* source, void* request) {
    const std::string path = FdPath(fd);
    auto context = request_context.load(std::memory_order_acquire);
    const auto* caller = context == nullptr || request == nullptr ? nullptr : context(request);
    const int32_t uid = caller == nullptr ? CallerUid() : static_cast<int32_t>(caller->uid);
    const auto package = caller == nullptr ? CallerPackageForPath(uid, path) : ProcessPackage(caller->pid);
    if (!UsesUserspace(path, uid, package)) return false;
    PrepareSidecar(path);
    __android_log_print(ANDROID_LOG_INFO, kTag,
                        "userspace passthrough source=%s fd=%d path=%s", source,
                        fd, path.c_str());
    return true;
}

int ReplyOpen(void* request, const FuseFileInfo* info) {
    auto original = original_reply_open.load(std::memory_order_acquire);
    ClearFuseMonitorContext();
    if (original == nullptr) return -ENOSYS;
    if (info != nullptr &&
        (info->passthrough_fh != 0 || info->backing_id > 0) &&
        DisablePassthrough(FileInfoFd(info), "reply_open", request)) {
        FuseFileInfo clean = *info;
        clean.passthrough_fh = 0;
        clean.backing_id = 0;
        return original(request, &clean);
    }
    return original(request, info);
}

int ReplyCreate(void* request, const void* entry, const FuseFileInfo* info) {
    auto original = original_reply_create.load(std::memory_order_acquire);
    ClearFuseMonitorContext();
    if (original == nullptr) return -ENOSYS;
    if (info != nullptr &&
        (info->passthrough_fh != 0 || info->backing_id > 0) &&
        DisablePassthrough(FileInfoFd(info), "reply_create", request)) {
        FuseFileInfo clean = *info;
        clean.passthrough_fh = 0;
        clean.backing_id = 0;
        return original(request, entry, &clean);
    }
    return original(request, entry, info);
}

int PassthroughEnable(void* request, uint32_t fd) {
    auto original = original_passthrough_enable.load(std::memory_order_acquire);
    if (original == nullptr) return -ENOSYS;
    return DisablePassthrough(static_cast<int32_t>(fd), "passthrough_enable", request)
               ? 1
               : original(request, fd);
}

int PassthroughOpen(void* request, int32_t fd) {
    auto original = original_passthrough_open.load(std::memory_order_acquire);
    if (original == nullptr) return -ENOSYS;
    return DisablePassthrough(fd, "passthrough_open", request)
               ? 1
               : original(request, fd);
}

bool PatchSlot(uintptr_t address, void* replacement, void** original) {
    if (address == 0 || replacement == nullptr || original == nullptr) return false;
    auto* slot = reinterpret_cast<void**>(address);
    void* current = *slot;
    if (current == nullptr || current == replacement) return false;
    const long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) return false;
    const uintptr_t page =
        address & ~static_cast<uintptr_t>(page_size - 1);
    if (mprotect(reinterpret_cast<void*>(page), static_cast<size_t>(page_size),
                 PROT_READ | PROT_WRITE) != 0) {
        return false;
    }
    *original = current;
    *slot = replacement;
    mprotect(reinterpret_cast<void*>(page), static_cast<size_t>(page_size),
             PROT_READ);
    return true;
}

template <typename Function>
bool InstallNativeHook(FuseImage* image, const char* name, void* replacement,
                       std::atomic<Function>* original) {
    auto slots = image->FindPltSlots(name);
    void* current = dlsym(RTLD_DEFAULT, name);
    if (current == nullptr && !slots.empty()) {
        current = *reinterpret_cast<void**>(slots.front());
    }
    if (current != nullptr) {
        void* resolved = nullptr;
        if (DobbyHook(current, replacement, &resolved) == 0 && resolved != nullptr) {
            original->store(reinterpret_cast<Function>(resolved));
            return true;
        }
    }
    for (uintptr_t slot : slots) {
        void* resolved = nullptr;
        if (PatchSlot(slot, replacement, &resolved)) {
            original->store(reinterpret_cast<Function>(resolved));
            return true;
        }
    }
    return false;
}

template <typename Function>
bool InstallPltOnlyHook(FuseImage* image, const char* name, void* replacement,
                        std::atomic<Function>* original) {
    auto slots = image->FindPltSlots(name);
    if (slots.empty()) return false;
    bool patched = false;
    for (uintptr_t slot : slots) {
        void* resolved = nullptr;
        if (PatchSlot(slot, replacement, &resolved)) {
            if (original->load(std::memory_order_acquire) == nullptr) {
                original->store(reinterpret_cast<Function>(resolved),
                                std::memory_order_release);
            }
            patched = true;
        }
    }
    return patched;
}

bool InstallFuseMonitorHooks(FuseImage* image) {
    std::string data_dir;
    {
        auto& state = State();
        std::lock_guard<std::mutex> lock(state.mutex);
        data_dir = state.app_data_dir;
    }
    if (data_dir.empty()) {
        const std::string pkg = ProcessPackage(getpid());
        if (!pkg.empty()) data_dir = "/data/user/0/" + pkg;
    }
    if (!data_dir.empty()) {
        g_fuse_monitor_cache_dir = data_dir + "/cache";
        g_fuse_monitor_enabled_path = g_fuse_monitor_cache_dir + "/yg-fuse-monitor.enabled";
        g_fuse_monitor_queue_path = g_fuse_monitor_cache_dir + "/yg-fuse-monitor.bin";
    }
    const bool userdata = InstallPltOnlyHook(
        image, "fuse_req_userdata",
        reinterpret_cast<void*>(HookedFuseReqUserdata), &original_req_userdata);
    const bool reply_err = InstallPltOnlyHook(
        image, "fuse_reply_err",
        reinterpret_cast<void*>(HookedFuseReplyErr), &original_reply_err);
    const bool reply_entry = InstallPltOnlyHook(
        image, "fuse_reply_entry",
        reinterpret_cast<void*>(HookedFuseReplyEntry), &original_reply_entry);
    const bool h_open = InstallPltOnlyHook(
        image, "open", reinterpret_cast<void*>(HookedFuseOpen), &original_fuse_open);
    const bool h_open2 = InstallPltOnlyHook(
        image, "__open_2", reinterpret_cast<void*>(HookedFuseOpen2), &original_fuse_open2);
    const bool h_mkdir = InstallPltOnlyHook(
        image, "mkdir", reinterpret_cast<void*>(HookedFuseMkdir), &original_fuse_mkdir);
    const bool h_unlink = InstallPltOnlyHook(
        image, "unlink", reinterpret_cast<void*>(HookedFuseUnlink), &original_fuse_unlink);
    const bool h_rmdir = InstallPltOnlyHook(
        image, "rmdir", reinterpret_cast<void*>(HookedFuseRmdir), &original_fuse_rmdir);
    const bool h_rename = InstallPltOnlyHook(
        image, "rename", reinterpret_cast<void*>(HookedFuseRename), &original_fuse_rename);
    __android_log_print(
        ANDROID_LOG_INFO, kTag,
        "fuse_monitor userdata=%d reply_err=%d reply_entry=%d open=%d open2=%d "
        "mkdir=%d unlink=%d rmdir=%d rename=%d cache=%s",
        userdata, reply_err, reply_entry, h_open, h_open2, h_mkdir, h_unlink,
        h_rmdir, h_rename, g_fuse_monitor_cache_dir.c_str());
    return userdata && (h_open || h_open2 || h_mkdir || h_unlink || h_rmdir || h_rename);
}

bool TryInstall() {
    FuseImage image;
    if (!image.Locate("/proc/self/maps")) {
        __android_log_print(ANDROID_LOG_DEBUG, kTag, "locate pending");
        return false;
    }
    void* context = dlsym(RTLD_DEFAULT, "fuse_req_ctx");
    if (context == nullptr) {
        const auto slots = image.FindPltSlots("fuse_req_ctx");
        if (!slots.empty()) context = *reinterpret_cast<void**>(slots.front());
    }
    Dl_info context_info{};
    if (context != nullptr && dladdr(context, &context_info) == 0) context = nullptr;
    request_context.store(reinterpret_cast<RequestContextFunction>(context), std::memory_order_release);

    const bool fuse_monitor_ok = context != nullptr && InstallFuseMonitorHooks(&image);

    bool fixer_enabled = true;
    {
        auto& state = State();
        std::lock_guard<std::mutex> lock(state.mutex);
        fixer_enabled = state.fixer_enabled;
    }
    if (!fixer_enabled) {
        if (fuse_monitor_ok) State().installed.store(true, std::memory_order_release);
        __android_log_print(
            fuse_monitor_ok ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, kTag,
            "install monitor_only=%d request_context=%d",
            fuse_monitor_ok, context != nullptr);
        return fuse_monitor_ok;
    }

    StringAbi strings;
    if (!ResolveStringAbi(&image, &strings)) {
        __android_log_print(ANDROID_LOG_WARN, kTag, "std::string ABI pending");
        return false;
    }
    State().strings = strings;

    const uintptr_t is_app =
        image.FindSymbol(
            "_ZN13mediaprovider4fuseL22is_app_accessible_pathEP4fuseRKNSt6__ndk112basic_stringIcNS3_11char_traitsIcEENS3_9allocatorIcEEEEj");
    const uintptr_t is_app_std =
        image.FindSymbol(
            "_ZN13mediaprovider4fuseL22is_app_accessible_pathEP4fuseRKNSt3__112basic_stringIcNS3_11char_traitsIcEENS3_9allocatorIcEEEEj");
    if (is_app == 0 && is_app_std == 0) {
        __android_log_print(ANDROID_LOG_WARN, kTag, "is_app symbol pending");
        return false;
    }
    IsAppFunction resolved_is_app = nullptr;
    bool installed = HookFunction(
        "is_app_accessible_path", is_app != 0 ? is_app : is_app_std,
        reinterpret_cast<void*>(HookedIsApp),
        reinterpret_cast<void**>(&resolved_is_app), true);
    original_is_app.store(resolved_is_app, std::memory_order_release);

    IsUserFunction resolved_is_user = nullptr;
    HookFunction(
        "is_user_accessible_path",
        image.FindSymbol(
            "_ZN13mediaprovider4fuseL23is_user_accessible_pathEP8fuse_reqPK4fuseRKNSt6__ndk112basic_stringIcNS6_11char_traitsIcEENS6_9allocatorIcEEEE"),
        reinterpret_cast<void*>(HookedIsUser),
        reinterpret_cast<void**>(&resolved_is_user),
        false);
    original_is_user.store(resolved_is_user, std::memory_order_release);
    IsPackageFunction resolved_is_package = nullptr;
    HookFunction(
        "is_package_owned_path",
        image.FindSymbol(
            "_ZL21is_package_owned_pathRKNSt6__ndk112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_"),
        reinterpret_cast<void*>(HookedIsPackage),
        reinterpret_cast<void**>(&resolved_is_package),
        false);
    original_is_package.store(resolved_is_package, std::memory_order_release);
    IsBpfFunction resolved_is_bpf = nullptr;
    HookFunction(
        "is_bpf_backing_path",
        image.FindSymbol(
            "_ZL19is_bpf_backing_pathRKNSt6__ndk112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE"),
        reinterpret_cast<void*>(HookedIsBpf),
        reinterpret_cast<void**>(&resolved_is_bpf),
        false);
    original_is_bpf.store(resolved_is_bpf, std::memory_order_release);
    ShouldOpenFunction resolved_should_open = nullptr;
    HookFunction(
        "ShouldOpenWithFuse",
        image.FindSymbol(
            "_ZN13mediaprovider4fuse10FuseDaemon18ShouldOpenWithFuseEibRKNSt6__ndk112basic_stringIcNS2_11char_traitsIcEENS2_9allocatorIcEEEE"),
        reinterpret_cast<void*>(HookedShouldOpen),
        reinterpret_cast<void**>(&resolved_should_open),
        false);
    original_should_open.store(resolved_should_open, std::memory_order_release);
    const bool caller_identity = InstallCallerIdentityHooks();

    const bool reply_open = InstallNativeHook(
        &image, "fuse_reply_open", reinterpret_cast<void*>(ReplyOpen),
        &original_reply_open);
    const bool reply_create = InstallNativeHook(
        &image, "fuse_reply_create", reinterpret_cast<void*>(ReplyCreate),
        &original_reply_create);
    const bool passthrough_enable = InstallNativeHook(
        &image, "fuse_passthrough_enable",
        reinterpret_cast<void*>(PassthroughEnable), &original_passthrough_enable);
    const bool passthrough_open = InstallNativeHook(
        &image, "fuse_passthrough_open",
        reinterpret_cast<void*>(PassthroughOpen), &original_passthrough_open);

    if (installed) State().installed.store(true, std::memory_order_release);
    __android_log_print(
        installed ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, kTag,
        "install result=%d caller_identity=%d reply_open=%d reply_create=%d "
        "passthrough_enable=%d "
        "passthrough_open=%d request_context=%d",
        installed, caller_identity, reply_open, reply_create, passthrough_enable,
        passthrough_open, context != nullptr);
    return installed;
}

}  // namespace

bool InstallFuseFixer(zygisk::Api* api, FusePolicySet rules,
                      bool zero_width_fixer_enabled, bool fixer_enabled,
                      std::string app_data_dir) {
    (void)api;
    const size_t rule_count = rules.size();
    {
        auto& state = State();
        std::lock_guard<std::mutex> lock(state.mutex);
        state.rules = std::move(rules);
        state.zero_width_enabled = zero_width_fixer_enabled;
        state.fixer_enabled = fixer_enabled;
        state.app_data_dir = std::move(app_data_dir);
    }
    static std::atomic<bool> started{false};
    if (started.exchange(true, std::memory_order_acq_rel)) return true;
    try {
        std::thread([]() {
            usleep(500000);
            for (int attempt = 0; attempt < 60; ++attempt) {
                if (State().installed.load(std::memory_order_acquire) ||
                    TryInstall()) {
                    return;
                }
                usleep(250000);
            }
            __android_log_print(ANDROID_LOG_WARN, kTag, "install timed out");
        }).detach();
    } catch (...) {
        return false;
    }
    __android_log_print(ANDROID_LOG_INFO, kTag,
                        "installer scheduled fixer=%d rules=%zu",
                        fixer_enabled, rule_count);
    return true;
}

}  // namespace yg
