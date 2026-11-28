// SPDX-License-Identifier: Apache-2.0
// Include implementation to exercise the exact internal loader and identity code.
#include "../src/fuse_hooks.cpp"
#include "test_harness.h"
#include <future>

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    int fd = open(argv[1], O_RDONLY | O_CLOEXEC);
    struct stat st{};
    if (fd < 0 || fstat(fd, &st)) return 2;
    void* mapped = mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    EXPECT_TRUE(mapped != MAP_FAILED);
    yg::FuseImage false_image;
    EXPECT_FALSE(false_image.Locate("/proc/self/maps"));
    EXPECT_EQ(false_image.FindSymbol("audit_loaded_function"), 0u);
    void* library = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    if (!library) printf("fixture_dlopen_error=%s\n", dlerror());
    EXPECT_TRUE(library != nullptr);
    yg::FuseImage loaded;
    EXPECT_TRUE(loaded.Locate("/proc/self/maps"));
    const auto address = loaded.FindSymbol("audit_loaded_function");
    EXPECT_TRUE(address != 0);
    if (address) EXPECT_EQ(reinterpret_cast<int (*)()>(address)(), 42);
    EXPECT_EQ(loaded.FindSymbol("audit_data"), 0u);
    yg::ClearSavedCallerIdentity();
    {
        yg::ScopedFuseCaller caller(10195);
        EXPECT_EQ(yg::CallerUid(), 10195);
        EXPECT_EQ(std::async(std::launch::async, [] { return yg::CallerUid(); }).get(), -1);
    }
    EXPECT_EQ(yg::CallerUid(), -1);
    {
        yg::ScopedFuseCaller outer(10195);
        { yg::ScopedFuseCaller inner(10200); EXPECT_EQ(yg::CallerUid(), 10200); }
        EXPECT_EQ(yg::CallerUid(), 10195);
    }
    yg::SaveCallerIdentity(10195, 20, 11);
    yg::SaveCallerIdentity(10200, 21, 12);
    EXPECT_EQ(yg::SavedCallerUid(), 10200);
    yg::RestoreCallerIdentity(12);
    EXPECT_EQ(yg::SavedCallerUid(), 10195);
    yg::RestoreCallerIdentity(11);
    EXPECT_EQ(yg::SavedCallerUid(), -1);
    yg::SaveCallerIdentity(10195, 20, 13);
    yg::RestoreCallerIdentity(999);
    EXPECT_EQ(yg::SavedCallerUid(), -1);
    yg::SaveCallerIdentity(10195, 20, 14);
    yg::saved_callers.back().timestamp = yg::MonotonicMs() - 30001;
    EXPECT_EQ(yg::SavedCallerUid(), -1);
    EXPECT_TRUE(yg::saved_callers.empty());
    for (int i = 0; i < 65; ++i) yg::SaveCallerIdentity(10195, 20, i);
    EXPECT_EQ(yg::SavedCallerUid(), -1);
    yg::ClearSavedCallerIdentity();
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) threads.emplace_back([t, &wrong] {
        for (int i = 0; i < 10000; ++i) {
            yg::SaveCallerIdentity(11000 + t, t, i);
            std::this_thread::yield();
            if (yg::CallerUid() != 11000 + t) ++wrong;
            yg::RestoreCallerIdentity(i);
            if (yg::CallerUid() != -1) ++wrong;
        }
    });
    for (auto& thread : threads) thread.join();
    EXPECT_EQ(wrong.load(), 0);
    printf("concurrent_identity_iterations=80000 wrong=%d\n", wrong.load());
    munmap(mapped, st.st_size); close(fd);
    printf("%d checks, %d failures\n", yg::tests::check_count(), yg::tests::failure_count());
    return yg::tests::failure_count() ? 1 : 0;
}
