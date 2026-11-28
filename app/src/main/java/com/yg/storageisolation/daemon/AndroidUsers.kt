package com.yg.storageisolation.daemon

internal fun parseAndroidUserIds(output: String): List<Int> =
    Regex("UserInfo\\{([0-9]+):").findAll(output)
        .mapNotNull { it.groupValues[1].toIntOrNull()?.takeIf { id -> id in 0..21474 } }
        .distinct().sorted().toList()
