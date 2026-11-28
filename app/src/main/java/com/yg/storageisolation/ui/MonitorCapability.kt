package com.yg.storageisolation.ui

internal fun monitorUnavailableReason(connected: Boolean, installed: Boolean, disabled: Boolean): String? = when {
    !connected -> "连接服务后才能检查监视能力"
    !installed -> "未安装配套模块，无法记录应用文件操作"
    disabled -> "配套模块已停用，无法启用应用监视"
    else -> null
}
