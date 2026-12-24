plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "jp.ykr3.frameprotect"
    compileSdk = 34

    defaultConfig {
        applicationId = "jp.ykr3.frameprotect"
        minSdk = 28
        targetSdk = 34
        versionCode = 2
        versionName = "0.3.0"
    }
    buildTypes {
        release {
            isMinifyEnabled = false
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
}

dependencies {
    // 外部依存なし（標準APIのみで構成）
    testImplementation("junit:junit:4.13.2")
}
