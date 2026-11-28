package com.yg.storageisolation.daemon

import org.junit.Assert.assertEquals
import org.junit.Test

class AndroidUsersTest {
    @Test fun readsUsersWithoutTreatingNamesAsIds() {
        assertEquals(listOf(0, 10), parseAndroidUserIds("Users:\n UserInfo{10:工作:30} running\n UserInfo{0:用户10:13} running\n UserInfo{10:重复:30}"))
    }
    @Test fun rejectsInvalidAndOverflowingIds() {
        assertEquals(emptyList<Int>(), parseAndroidUserIds("UserInfo{-1:x:0} UserInfo{21475:x:0} UserInfo{999999999999:x:0} unavailable"))
    }
}
