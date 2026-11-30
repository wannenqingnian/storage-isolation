package com.yg.storageisolation.ui

import android.media.MediaScannerConnection
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.Density
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.repeatOnLifecycle
import com.yg.storageisolation.ipc.DaemonClient
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import yg.storage_isolation.v1.ManagerSettings

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        AppLogger.installCrashHandler(applicationContext)
        AppLogger.i("Lifecycle", "MainActivity onCreate")
        enableEdgeToEdge()
        val notificationPackage = if (savedInstanceState == null) intent.getStringExtra(NewAppAutomation.EXTRA_PACKAGE) else null
        val client = DaemonClient(onEvent = { event ->
            if (event.source == "export-engine" && event.kind in 1..2) {
                MediaScannerConnection.scanFile(applicationContext, arrayOf(event.detail.toStringUtf8()), null, null)
            }
        })
        setContent {
            val scope = rememberCoroutineScope()
            val state = remember { ManagerState(applicationContext, client, scope) }
            LaunchedEffect(state) {
                state.initialize()
                if (notificationPackage != null) {
                    state.prepareAppList()
                    state.apps.firstOrNull { it.packageName == notificationPackage }?.let(state::monitorAppDetails)
                }
            }
            LaunchedEffect(state) {
                lifecycle.repeatOnLifecycle(Lifecycle.State.STARTED) {
                    launch { client.observeEvents() }
                    launch { while (isActive) { state.poll(); delay(1500) } }
                }
            }
            val stored = state.settings.takeUnless { it == ManagerSettings.getDefaultInstance() }
                ?: state.local.settings
            val scale = stored.uiScale.takeIf { it > 0f } ?: 1f
            val base = LocalDensity.current
            CompositionLocalProvider(
                LocalLanguageMode provides stored.languageMode,
                LocalDensity provides Density(base.density * scale, base.fontScale * scale),
            ) {
                StorageIsolationTheme(
                    themeMode = stored.themeMode,
                    dynamicColor = stored.dynamicColor,
                    accentColor = stored.accentColor,
                ) {
                    ManagerScreens(state)
                }
            }
        }
    }
}
