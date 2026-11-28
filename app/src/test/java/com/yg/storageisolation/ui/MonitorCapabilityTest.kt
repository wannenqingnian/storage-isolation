package com.yg.storageisolation.ui

import org.junit.Assert.*
import org.junit.Test

class MonitorCapabilityTest {
    @Test fun disconnectedCannotBeReportedAsAvailableEvenWithCachedModuleState() {
        assertNotNull(monitorUnavailableReason(false, true, false))
    }
    @Test fun standaloneDaemonWithoutModuleCannotEnableAppMonitoring() {
        assertNotNull(monitorUnavailableReason(true, false, false))
    }
    @Test fun disabledModuleCannotEnableAppMonitoring() {
        assertNotNull(monitorUnavailableReason(true, true, true))
    }
    @Test fun connectedEnabledModulePassesTheInstallationGate() {
        assertNull(monitorUnavailableReason(true, true, false))
    }
}
