pluginManagement {
    repositories {
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        mavenCentral()
    }
}

rootProject.name = "StorageIsolationRebuild"

// The app module holds the Android manager UI.
include(":app")
// Runtime capability detection for Android 11-16.
include(":compatibility")
include(":storage-peer")
project(":storage-peer").projectDir = file("test-fixtures/storage-peer")
// daemon/ is a plain CMake project (see daemon/CMakeLists.txt). It is built
// by scripts/build-daemon.sh and its output is packaged into
// app/src/main/jniLibs/<abi>/, so it is intentionally not a Gradle module.
