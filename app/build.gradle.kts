plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.kotlin.android)
    alias(libs.plugins.kotlin.compose)
}

// The protobuf Java sources are generated ahead of time and committed under
// app/src/main/java/yg/storage_isolation/v1/. See scripts/generate-proto.ps1.
//
// The reason is that protoc.exe is a native Windows binary that receives its
// arguments in the ANSI code page. This project lives in a directory with
// non-ASCII characters, so protoc mangles the paths and the build fails.
// Generating ahead of time also makes the build reproducible without a
// network connection.

android {
    namespace = "com.yg.storageisolation"
    compileSdk = 35

    defaultConfig {
        applicationId = "com.yg.storageisolation"
        minSdk = 30
        targetSdk = 35
        versionCode = 11
        versionName = "1.2.3-dev"
        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
    }

    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro",
            )
        }
        debug {
            isMinifyEnabled = false
        }
        create("compact") {
            initWith(getByName("release"))
            signingConfig = signingConfigs.getByName("debug")
            matchingFallbacks += "release"
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }

    buildFeatures {
        compose = true
    }

    packaging {
        resources {
            excludes += "/META-INF/{AL2.0,LGPL2.1}"
        }
        jniLibs {
            // The daemon executable is packaged as lib/<abi>/libdaemon.so and
            // must be extracted into nativeLibraryDir for execution. Legacy
            // packaging compresses the payload and extracts it at install time.
            useLegacyPackaging = true
        }
    }

    testOptions {
        unitTests {
            isReturnDefaultValues = true
        }
    }
}

dependencies {
    implementation(project(":compatibility"))

    implementation(libs.androidx.core.ktx)
    implementation(libs.androidx.lifecycle.runtime.ktx)
    implementation(libs.androidx.activity.compose)
    implementation(platform(libs.androidx.compose.bom))
    implementation(libs.androidx.compose.ui)
    implementation(libs.androidx.compose.ui.tooling.preview)
    implementation(libs.androidx.compose.material3)
    implementation(libs.kotlinx.coroutines.android)
    implementation(libs.protobuf.javalite)

    testImplementation(libs.junit)
    testImplementation(libs.kotlinx.coroutines.test)
}
