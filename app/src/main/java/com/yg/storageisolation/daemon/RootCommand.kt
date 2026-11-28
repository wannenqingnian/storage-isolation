package com.yg.storageisolation.daemon

internal fun rootCommand(command: String, magiskSu: String?, magiskBinary: String?, systemSu: String? = null): List<String> = when {
    magiskSu != null -> listOf(magiskSu, "-t", "0", "-c", command)
    magiskBinary != null -> listOf(magiskBinary, "su", "-t", "0", "-c", command)
    // KernelSU's -M joins init's mount namespace instead of inheriting the app view.
    else -> listOf(systemSu ?: "su", "-M", "-c", command)
}
