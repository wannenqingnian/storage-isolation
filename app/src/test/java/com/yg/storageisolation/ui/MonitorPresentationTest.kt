package com.yg.storageisolation.ui

import org.junit.Assert.*
import org.junit.Test
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.MonitorReadRequest
import yg.storage_isolation.v1.MonitorRecord

class MonitorPresentationTest {
    @Test fun `aggregation window bounds the whole group rather than consecutive gaps`() {
        val record = MonitorRecord.newBuilder().setPackageName("com.example.app").setPid(123)
            .setUid(10123).setPath("/storage/emulated/0/Download/a").setOperation("open")
            .setOperationSucceeded(true).build()
        val records = listOf(9000L, 6500L, 4000L).mapIndexed { index, time ->
            record.toBuilder().setTimestampMs(time).setSequence((9 - index).toLong()).build()
        }
        val grouped = groupMonitorRecords(records)
        assertEquals(listOf(2, 1), grouped.map { it.count })
        assertEquals(listOf(6500L, 4000L), grouped.map { it.record.timestampMs })
        assertEquals(8L, grouped.first().record.sequence)
        assertEquals(listOf(9000L, 6500L, 4000L), records.map { it.timestampMs })
    }
    @Test fun `aggregation includes the three second boundary and separates failure results`() {
        val record = MonitorRecord.newBuilder().setOperation("open").setTimestampMs(9000)
            .setPath("/test").setOperationSucceeded(true).build()
        val grouped = groupMonitorRecords(listOf(record,
            record.toBuilder().setTimestampMs(6000).build(),
            record.toBuilder().setTimestampMs(5999).build(),
            record.toBuilder().setTimestampMs(5998).setOperationSucceeded(false).setResultErrno(13).build()))
        assertEquals(listOf(2, 1, 1), grouped.map { it.count })
        assertEquals(13, grouped.last().record.resultErrno)
    }
    @Test fun `observations never imply call success or ownership`() {
        val record = MonitorRecord.newBuilder().setOperationSucceeded(true).setIsolated(true).build()
        assertEquals("文件变化 · 结果未知", resultLabel(record))
    }
    @Test fun `failed calls keep actual reason and isolated view`() {
        val record = MonitorRecord.newBuilder().setOperation("open").setResultErrno(2).setIsolated(true).build()
        assertEquals("失败 · 文件不存在 · 隔离空间", resultLabel(record))
    }
    @Test fun `create flag is an attempt and does not claim a new file`() {
        val record = MonitorRecord.newBuilder().setOperation("open(create)").setOperationSucceeded(true).build()
        assertEquals("打开（请求创建）", operationLabel(record))
        assertEquals("成功 · 公共空间", resultLabel(record))
    }
    @Test fun `filter is backed up and malformed filter is refused`() {
        val filter = MonitorReadRequest.newBuilder().setPackageMode(1).addPackages("com.example.app").setResultFilter(2)
        val backup = ManagerBackup.newBuilder().setFormatVersion(1).setMonitorFilter(filter).build()
        val restored = ManagerBackup.parseFrom(backup.toByteArray())
        ManagerValidation.backup(restored)
        assertEquals(backup.monitorFilter, restored.monitorFilter)
        assertTrue(runCatching { ManagerValidation.backup(backup.toBuilder().setMonitorFilter(filter.setPackageMode(3)).build()) }.isFailure)
        assertTrue(runCatching { ManagerValidation.backup(backup.toBuilder().setMonitorFilter(filter.setPackageMode(1).setResultFilter(5)).build()) }.isFailure)
    }
}
