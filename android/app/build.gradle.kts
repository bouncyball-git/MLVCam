// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

// The version: the app's, and the software named in its files (MLV and DNG)
val mlvcamVersion = "1.2.0"

android {
    namespace = "org.mlvcam.app"
    compileSdk = 36
    ndkVersion = "28.2.13676358"

    defaultConfig {
        applicationId = "org.mlvcam.app"
        minSdk = 29
        targetSdk = 36
        versionCode = 10200   // (major × 10000 + minor × 100 + patch)
        versionName = mlvcamVersion
        ndk { abiFilters += "arm64-v8a" }
        externalNativeBuild {
            cmake { arguments += listOf("-DANDROID_STL=c++_static", "-DMLVCAM_TOOLS=OFF", "-DMLVCAM_VERSION=$mlvcamVersion") }
        }
    }
    buildTypes {
        debug {
            ndk { abiFilters += "x86_64" }   // (the emulator too)
        }
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName("debug")  // (a local build: sign with the debug key)
        }
    }
    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

kotlin {
    compilerOptions { jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17) }
}
