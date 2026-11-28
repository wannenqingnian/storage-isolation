# SPDX-License-Identifier: Apache-2.0
#
# Regenerates the protobuf sources that are committed into the repository.
#
#   daemon/src/proto/isolation.pb.{h,cc}   C++ for the root daemon
#   app/src/main/java/yg/storage_isolation/v1/*.java   Java for the manager app
#
# Why generate ahead of time instead of running protoc from Gradle/CMake:
# protoc.exe is a native Windows binary that decodes its command line using
# the ANSI code page. This project lives under a directory with non-ASCII
# characters, so protoc receives mangled paths and fails. Staging the .proto
# file in an ASCII temporary directory avoids the problem, and keeping the
# generated sources in the repository makes the build reproducible without a
# network connection.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File scripts/generate-proto.ps1
#
# Requires protoc 3.21.12. The script downloads it into tools/protoc when it
# is not present.

param(
    [string]$ProtocVersion = "21.12"
)

$ErrorActionPreference = "Stop"

$projectRoot = Split-Path -Parent $PSScriptRoot
$protoFile = Join-Path $projectRoot "shared\proto\isolation.proto"
$toolsDir = Join-Path $projectRoot "tools"
$protocDir = Join-Path $toolsDir "protoc"
$protocExe = Join-Path $protocDir "bin\protoc.exe"

if (-not (Test-Path $protoFile)) {
    throw "proto file not found: $protoFile"
}

# --- locate or download protoc -------------------------------------------
if (-not (Test-Path $protocExe)) {
    $url = "https://github.com/protocolbuffers/protobuf/releases/download/v$ProtocVersion/protoc-$ProtocVersion-win64.zip"
    $zip = Join-Path $env:TEMP "protoc-$ProtocVersion-win64.zip"

    Write-Host "downloading $url"
    Invoke-WebRequest -Uri $url -OutFile $zip -UseBasicParsing
    if (Test-Path $protocDir) {
        Remove-Item -Recurse -Force $protocDir
    }
    Expand-Archive -Path $zip -DestinationPath $protocDir -Force
}

# protoc.exe and its DLLs must also live on an ASCII path. Loading them from
# the Chinese project directory can fail with a Windows DLL relocation error.
if ($protocDir -match '[^\x00-\x7F]') {
    $asciiProtocDir = "D:\Software\Android\yg-protoc-stage"
    if (Test-Path $asciiProtocDir) {
        Remove-Item -Recurse -Force $asciiProtocDir
    }
    if (-not (Test-Path (Join-Path $asciiProtocDir "bin\protoc.exe"))) {
        Copy-Item $protocDir $asciiProtocDir -Recurse -Force
    }
    $protocExe = Join-Path $asciiProtocDir "bin\protoc.exe"
}

Write-Host "using: $protocExe"
& $protocExe --version

# --- stage the proto file in an ASCII directory ---------------------------
$stage = Join-Path $env:TEMP "yg-proto-stage"
if (Test-Path $stage) {
    Remove-Item -Recurse -Force $stage
}
New-Item -ItemType Directory -Force -Path $stage | Out-Null
Copy-Item $protoFile (Join-Path $stage "isolation.proto") -Force

# --- C++ ------------------------------------------------------------------
$cppOut = Join-Path $stage "cpp"
New-Item -ItemType Directory -Force -Path $cppOut | Out-Null
& $protocExe --cpp_out=$cppOut --proto_path=$stage (Join-Path $stage "isolation.proto")
if ($LASTEXITCODE -ne 0) {
    throw "protoc --cpp_out failed"
}

$cppDest = Join-Path $projectRoot "daemon\src\proto"
New-Item -ItemType Directory -Force -Path $cppDest | Out-Null
Copy-Item (Join-Path $cppOut "*") $cppDest -Force
Write-Host "C++ sources written to $cppDest"

# --- Java -----------------------------------------------------------------
$javaOut = Join-Path $stage "java"
New-Item -ItemType Directory -Force -Path $javaOut | Out-Null
# The app links against protobuf-javalite, so the Java sources must be
# generated with the lite runtime.
& $protocExe --java_out=lite:$javaOut --proto_path=$stage (Join-Path $stage "isolation.proto")
if ($LASTEXITCODE -ne 0) {
    throw "protoc --java_out failed"
}

$javaDest = Join-Path $projectRoot "app\src\main\java\yg\storage_isolation\v1"
New-Item -ItemType Directory -Force -Path $javaDest | Out-Null
Copy-Item (Join-Path $javaOut "yg\storage_isolation\v1\*.java") $javaDest -Force
Write-Host "Java sources written to $javaDest"

Remove-Item -Recurse -Force $stage
Write-Host "done"
