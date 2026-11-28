# SPDX-License-Identifier: Apache-2.0
param(
    [Parameter(Mandatory)][string]$X64Build,
    [Parameter(Mandatory)][string]$Arm64Build,
    [Parameter(Mandatory)][string]$Installer,
    [Parameter(Mandatory)][string]$Strip,
    [Parameter(Mandatory)][string]$OutputPath
)
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$stage = Join-Path $project ('build\zygisk-package-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path "$stage\zygisk","$stage\META-INF\com\google\android" -Force | Out-Null
Copy-Item -LiteralPath "$project\zygisk\module\module.prop","$project\zygisk\module\customize.sh","$project\zygisk\module\sepolicy.rule" -Destination $stage
Copy-Item -LiteralPath "$project\zygisk\module\service.sh","$project\zygisk\module\post-fs-data.sh" -Destination $stage
Copy-Item -LiteralPath $Installer -Destination "$stage\META-INF\com\google\android\update-binary"
[IO.File]::WriteAllText("$stage\META-INF\com\google\android\updater-script", "#MAGISK`n")
foreach ($target in @(@('x86_64', $X64Build), @('arm64-v8a', $Arm64Build))) {
    $abi = $target[0]
    $build = $target[1]
    New-Item -ItemType Directory -Path "$stage\bin\$abi" -Force | Out-Null
    Copy-Item -LiteralPath "$build\zygisk-build\libstorage_isolation.so" -Destination "$stage\zygisk\$abi.so"
    Copy-Item -LiteralPath "$build\mount-worker-build\libmountworker.so" -Destination "$stage\bin\$abi\mount-worker"
    Copy-Item -LiteralPath "$build\libdaemon.so" -Destination "$stage\bin\$abi\daemon"
    & $Strip --strip-unneeded "$stage\bin\$abi\daemon"
    if ($LASTEXITCODE -ne 0) { throw "Strip daemon failed for $abi" }
    & $Strip --strip-unneeded "$stage\bin\$abi\mount-worker"
    if ($LASTEXITCODE -ne 0) { throw "Strip mount worker failed for $abi" }
    & $Strip --strip-unneeded "$stage\zygisk\$abi.so"
    if ($LASTEXITCODE -ne 0) { throw "Strip failed for $abi" }
}
$output = [IO.Path]::GetFullPath($OutputPath)
if (Test-Path -LiteralPath $output) { throw "Output already exists: $output" }
New-Item -ItemType Directory -Path (Split-Path -Parent $output) -Force | Out-Null
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::Open($output, [IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($file in (Get-ChildItem -LiteralPath $stage -Recurse -File)) {
        $entryName = $file.FullName.Substring($stage.Length + 1).Replace('\', '/')
        [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $file.FullName, $entryName, [IO.Compression.CompressionLevel]::Optimal) | Out-Null
    }
} finally {
    $zip.Dispose()
}
Get-FileHash -LiteralPath $output -Algorithm SHA256
