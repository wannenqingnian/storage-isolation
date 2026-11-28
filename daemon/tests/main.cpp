// SPDX-License-Identifier: Apache-2.0
//
// Runner for the daemon unit tests.
#include <cstdio>

#include "test_harness.h"

namespace yg {
namespace tests {
int RunFramingTests();
int RunDispatcherTests();
int RunProtocolTests();
int RunProcfsTests();
int RunPolicyTests();
int RunTransactionTests();
int RunPlannerTests();
int RunRestoreTests();
int RunRuleReloadTests();
int RunExportTests();
int RunMonitorTests();
}  // namespace tests
}  // namespace yg

int main() {
    yg::tests::RunFramingTests();
    yg::tests::RunDispatcherTests();
    yg::tests::RunProtocolTests();
    yg::tests::RunProcfsTests();
    yg::tests::RunPolicyTests();
    yg::tests::RunTransactionTests();
    yg::tests::RunPlannerTests();
    yg::tests::RunRestoreTests();
    yg::tests::RunRuleReloadTests();
    yg::tests::RunExportTests();
    yg::tests::RunMonitorTests();

    const int failures = yg::tests::failure_count();
    const int checks = yg::tests::check_count();
    std::printf("%d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        std::printf("PASS\n");
        return 0;
    }
    std::printf("FAIL\n");
    return 1;
}
