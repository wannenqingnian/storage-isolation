plugins { alias(libs.plugins.android.application) }
android {
    namespace = "com.yg.storageisolation.peer"
    compileSdk = 35
    sourceSets.getByName("main").java.srcDir("../../zygisk/java")
    defaultConfig {
        applicationId = "com.yg.storageisolation.peer"
        minSdk = 30
        targetSdk = 35
        versionCode = 1
        versionName = "1.0"
    }
    buildTypes {
        create("multiuser") {
            initWith(getByName("debug"))
            applicationIdSuffix = ".multiuser"
        }
        create("autodefaults") {
            initWith(getByName("debug"))
            applicationIdSuffix = ".autodefaults"
        }
    }
}
