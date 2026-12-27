plugins {
    id("com.android.application")
}

android {
    namespace = "com.mg.wirelesscam"
    compileSdk = 34

    defaultConfig {
        // Run static-image GPU checks separately from the phone’s active camera.
        applicationId = if (providers.gradleProperty("faceQa").isPresent) {
            "com.mg.wirelesscam.faceqa"
        } else {
            "com.mg.wirelesscam"
        }
        minSdk = 29
        targetSdk = 34
        versionCode = 8
        versionName = "0.2.6"
        testInstrumentationRunner = "com.mg.wirelesscam.BeautyChecks"
    }

    androidResources {
        noCompress += "tflite"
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
}

dependencies {
    implementation("com.google.ai.edge.litert:litert:1.4.1")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.10.2")

    testImplementation("junit:junit:4.13.2")
    // Real org.json for JVM unit tests (android.jar only has stubs).
    testImplementation("org.json:json:20240303")
}
