// SPDX-License-Identifier: Apache-2.0
#ifndef YG_POSIX_EXPORT_ENGINE_H
#define YG_POSIX_EXPORT_ENGINE_H

#include <atomic>
#include <sys/stat.h>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include "core/export_rules.h"

namespace yg {
namespace posix {

// No namespace changes: filesystem work runs off the IPC thread.
class ExportEngine {
public:
    explicit ExportEngine(std::string data_root);
    ~ExportEngine();
    storage_isolation::v1::ExportControlReply Start(storage_isolation::v1::ExportEngineConfig config);
    storage_isolation::v1::ExportControlReply Stop();
    storage_isolation::v1::ExportControlReply StopRules(const storage_isolation::v1::ExportEngineConfig& selection);
    storage_isolation::v1::ExportControlReply Status();
    // Called by the server thread; retain bounded events until acknowledged.
    std::deque<storage_isolation::v1::Event> TakeEvents();
    void Acknowledge(uint64_t event_id);
    size_t pending_events();
    int event_fd() const { return event_fd_; }

private:
    struct Watch { int rule; std::string path; };
    struct OpenWriterSnapshot {
        bool valid = false;
        bool restricted = false;
        std::vector<std::pair<dev_t, ino_t>> files;
    };
    void Run();
    void Scan(int rule, const std::string& path, unsigned depth, bool copy,
              const OpenWriterSnapshot* writers = nullptr);
    OpenWriterSnapshot CaptureOpenWriters();
    bool HasWriter(const struct stat& file, bool strict, const OpenWriterSnapshot* writers = nullptr);
    void AddWatch(int rule, const std::string& path, int fd);
    void Export(const core::ExportEvent& event, bool scan = false,
                const OpenWriterSnapshot* writers = nullptr);
    void ReadEvents(core::ExportQueue& queue, bool& rescan);
    void Publish();
    void Error(const std::string& error);
    void Log(const std::string& message);

    std::string data_root_;
    storage_isolation::v1::ExportEngineConfig config_;
    storage_isolation::v1::ExportMetrics metrics_;
    storage_isolation::v1::ExportMetrics snapshot_;
    std::unordered_map<int, Watch> watches_;
    std::deque<storage_isolation::v1::Event> events_;
    std::mutex mutex_;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    int notify_fd_ = -1;
    int wake_fd_ = -1;
    int log_dir_fd_ = -1;
    int event_fd_ = -1;
    uint64_t sequence_ = 0;
};
}  // namespace posix
}  // namespace yg
#endif
