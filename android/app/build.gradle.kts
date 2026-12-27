plugins {
    id("com.android.application")
}

// Include the project license and component notices in the downloadable APK.
abstract class PrepareReleaseNotices : DefaultTask() {
    @get:InputFiles
    @get:PathSensitive(PathSensitivity.NAME_ONLY)
    abstract val notices: ConfigurableFileCollection

    @get:OutputDirectory
    abstract val outputDir: DirectoryProperty

    @get:Inject
    abstract val fs: FileSystemOperations

    @TaskAction
    fun prepare() {
        fs.sync {
            from(notices) { into("legal") }
            into(outputDir)
        }
    }
}

androidComponents {
    onVariants(selector().withBuildType("release")) { variant ->
        val task = tasks.register<PrepareReleaseNotices>("prepareReleaseNotices") {
            notices.from(rootProject.file("../LICENSE"), rootProject.file("../THIRD_PARTY_NOTICES.md"))
        }
        variant.sources.assets?.addGeneratedSourceDirectory(task, PrepareReleaseNotices::outputDir)
    }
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
