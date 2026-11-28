package com.yg.storageisolation.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.selection.toggleable
import androidx.compose.material3.Checkbox
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import java.util.UUID
import yg.storage_isolation.v1.FolderTemplate

@Composable
internal fun AppDirectoryPicker(state: ManagerState, app: ManagedApp, close: () -> Unit) {
    var saveError by remember { mutableStateOf("") }
    val current = state.policyFor(app)
    val ids = current.templateIdsList.toSet()
    val fixed = state.local.folderTemplatesList.filter { it.id in ids }.flatMap { it.whitelistDirsList }.toSet()
    DirectoryPicker(
        state,
        userId = app.uid / 100000,
        initialSelection = current.whitelistDirsList,
        fixedSelection = fixed,
        title = "${app.name} · 可访问目录",
        saveError = saveError,
    ) { value ->
        if (value == null) close()
        else state.saveApp(
            app,
            state.ruleFor(app)?.disabled == false,
            value.filterNot { path -> fixed.any { ManagerValidation.within(it, path) } },
            ids,
        ) { error ->
            if (error == null) close() else saveError = error
        }
    }
}

@Composable
internal fun AppTemplatePicker(state: ManagerState, app: ManagedApp, close: () -> Unit) {
    val current = state.policyFor(app)
    var ids by remember { mutableStateOf(current.templateIdsList.toSet()) }
    var creating by remember { mutableStateOf<FolderTemplate?>(null) }
    EditorPage(
        "${app.name} · 目录模板",
        close,
        save = {
            state.saveApp(
                app,
                state.ruleFor(app)?.disabled == false,
                if (current.templateIdsCount > 0) current.directWhitelistDirsList else current.whitelistDirsList,
                ids,
            )
            close()
        },
        enabled = state.connected && !state.busy,
        confirmLabel = "确定",
    ) {
        OutlinedButton(onClick = { creating = FolderTemplate.newBuilder().setId(UUID.randomUUID().toString()).build() }, enabled = !state.busy) {
            AppText("新建模板")
        }
        if (state.local.folderTemplatesCount == 0) EmptyState("暂无模板", "点击上方新建模板，选择常用文件夹即可。", icon = "template")
        for (template in state.local.folderTemplatesList) {
            SectionCard(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 10.dp)) {
                Row(
                    Modifier.fillMaxWidth().toggleable(template.id in ids, role = Role.Checkbox, onValueChange = {
                        ids = if (it) ids + template.id else ids - template.id
                    }),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Checkbox(template.id in ids, null)
                    Column(Modifier.weight(1f)) {
                        AppText(template.title, style = MaterialTheme.typography.titleSmall)
                        AppText(template.whitelistDirsList.joinToString("、"), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                }
            }
        }
        AppText("确定后保存，保留单独选择的目录及隔离开关状态。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
    creating?.let { TemplateEditor(state, it) { creating = null } }
}

@Composable
internal fun AppSharingEditor(state: ManagerState, app: ManagedApp, close: () -> Unit) {
    var adding by remember { mutableStateOf(false) }
    val current = state.policyFor(app)
    val enabled = state.ruleFor(app)?.disabled == false
    EditorPage("${app.name} · 共享目录", close, save = close, enabled = !state.busy, confirmLabel = "完成") {
        OutlinedButton(onClick = { adding = true }, enabled = state.connected && !state.busy && current.sharedFoldersCount < 32) {
            AppText("添加共享目录")
        }
        if (current.sharedFoldersCount == 0) EmptyState("暂无共享目录", "选择来源应用和文件夹，显示位置会自动填入。", icon = "share")
        for ((index, share) in current.sharedFoldersList.withIndex()) {
            SectionCard {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                    Column(Modifier.weight(1f)) {
                        AppText(share.targetDir, style = MaterialTheme.typography.titleSmall)
                        AppText("${share.ownerPackage} / ${share.sourceDir} · ${if (share.readOnly) "只读" else "读写"}", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                    TextButton(onClick = { state.savePolicy(app, enabled, current.toBuilder().removeSharedFolders(index).build()) }, enabled = !state.busy) { AppText("移除") }
                }
            }
        }
        AppText("添加或移除后自动保存，不删除文件。重新打开目标应用后生效。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
    if (adding) ShareEditor(state, app.uid / 100000, app.packageName) { value ->
        if (value != null) state.savePolicy(app, enabled, current.toBuilder().addSharedFolders(value).build())
        adding = false
    }
}
