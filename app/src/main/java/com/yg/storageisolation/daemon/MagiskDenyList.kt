package com.yg.storageisolation.daemon

internal data class MagiskDenyList(val enforced: Boolean, val processes: List<String>) {
    companion object {
        fun parse(output: String, packageName: String): MagiskDenyList? {
            val lines = output.lineSequence().map(String::trim).filter(String::isNotEmpty).toList()
            val statuses = lines.filter { it == "Denylist is enforced" || it == "Denylist is not enforced" }
            val status = statuses.singleOrNull() ?: return null
            val entries = lines.filterNot { it == status }
            if (entries.any { !it.matches(Regex("[A-Za-z0-9_.]+\\|[A-Za-z0-9_.:]+")) }) return null
            val processes = entries.filter { it.substringBefore('|') == packageName }.map { it.substringAfter('|') }.distinct()
            return MagiskDenyList(status == "Denylist is enforced", processes)
        }
    }
}
