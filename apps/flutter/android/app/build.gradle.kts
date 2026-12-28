import java.util.Base64

plugins {
    id("com.android.application")
    // The Flutter Gradle Plugin must be applied after the Android and Kotlin Gradle plugins.
    id("dev.flutter.flutter-gradle-plugin")
}

val legacyAndroid = projectDir.resolve("../../../android").canonicalFile
val sessionClasses = setOf(
    "NativeSession", "SessionDocuments", "SecretStore", "RemoteResolutionStore",
    "AudioPlayer", "RemoteNetworkStatistics", "RemoteVideoSettings", "RemotePrivacyScreen",
    "RemoteDisplayResolutions", "L10n", "LocalizationKeys", "KeyMap", "RemoteShortcuts",
)
val legacyJava = legacyAndroid.resolve("app/src/main/java")
val legacyRes = legacyAndroid.resolve("app/src/main/res")
val viewerJava = layout.buildDirectory.dir("generated/farlink/java")
val viewerResources = layout.buildDirectory.dir("generated/farlink/res")
val syncViewerJava = tasks.register<Sync>("syncFarlinkViewerJava") {
    from(legacyJava) {
        sessionClasses.forEach { include("cn/crossdesk/mobile/$it.java") }
    }
    into(viewerJava)
}
val syncViewerResources = tasks.register<Sync>("syncFarlinkViewerResources") {
    from(legacyRes) { include("values*/strings.xml", "xml/network_security_config.xml") }
    into(viewerResources)
}
val buildViewerNative = tasks.register<Exec>("buildFarlinkViewerNative") {
    workingDir(legacyAndroid)
    commandLine("python3", "scripts/build_native.py")
}
val generateViewerNotices = tasks.register<Exec>("generateFarlinkViewerNotices") {
    workingDir(legacyAndroid)
    commandLine("python3", "scripts/generate_notices.py")
}

android {
    namespace = "cn.crossdesk.mobile"
    compileSdk = flutter.compileSdkVersion
    ndkVersion = "28.2.13676358"

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    buildFeatures {
        buildConfig = true
        aidl = true
    }

    defaultConfig {
        applicationId = "cn.farlink.farlink_app"
        // You can update the following values to match your application needs.
        // For more information, see: https://flutter.dev/to/review-gradle-config.
        minSdk = 26
        ndk { abiFilters += "arm64-v8a" }
        targetSdk = flutter.targetSdkVersion
        // Uses the version code from pubspec.yaml. When using split APKs, 1000 * ABI_VERSION
        // is added automatically by Flutter. (https://developer.android.com/studio/build/configure-apk-splits#configure-APK-versions)
        // You can force using the value of versionCode by specifying the `-P force-version-code-ignoring-abi=true`
        // flag during build.
        versionCode = flutter.versionCode
        versionName = flutter.versionName
        // The manifest keeps the store version. RTC and Flutter need the full release tag.
        val releaseVersion = providers.environmentVariable("ASSET_VERSION").orNull
            ?.takeIf { it.isNotBlank() } ?: flutter.versionName
        require(releaseVersion.matches(Regex("[0-9A-Za-z.+-]+")))
        buildConfigField("String", "RELEASE_VERSION", "\"$releaseVersion\"")
        manifestPlaceholders["farlinkReleaseVersion"] = releaseVersion
    }

    buildTypes {
        getByName("release") {
            isMinifyEnabled = false
            isShrinkResources = false
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro",
            )
        }
    }

    sourceSets.getByName("main").apply {
        java.srcDir(viewerJava.get().asFile)
        res.srcDir(viewerResources.get().asFile)
        assets.srcDir(legacyAndroid.resolve("app/build/generated/notices"))
        jniLibs.srcDir(legacyAndroid.resolve("app/build/native"))
    }
    // Some virtual GPUs advertise Vulkan but fail when importing a decoder's
    // external buffers. Keep this local preview option out of normal builds.
    // flutter build apk --release --dart-define=FARLINK_EMULATOR=true
    val previewFlag = Base64.getEncoder().encodeToString("FARLINK_EMULATOR=true".toByteArray())
    if (previewFlag in providers.gradleProperty("dart-defines").orNull.orEmpty().split(',')) {
        sourceSets.getByName("release").apply {
            manifest.srcFile("src/emulator/AndroidManifest.xml")
            java.srcDir("src/emulator/java")
        }
    }
    packaging.jniLibs.useLegacyPackaging = false
    // Flutter native assets are staged separately from Gradle's NDK ABI filter.
    packaging.jniLibs.excludes += setOf("lib/armeabi-v7a/**", "lib/x86/**", "lib/x86_64/**")
}

// Independently installed preview builds must be identifiable in system
// Accessibility settings, where the service name can be the only visible label.
androidComponents.onVariants { variant ->
    variant.manifestPlaceholders.put("farlinkInputLabel", variant.applicationId.map { id ->
        if (id == "cn.farlink.farlink_app") "@string/farlink_host_input_label"
        else "@string/farlink_host_input_preview_label"
    })
}

buildViewerNative.configure {
    environment("ANDROID_HOME", androidComponents.sdkComponents.sdkDirectory.get().asFile.absolutePath)
}
tasks.named("preBuild") {
    dependsOn(syncViewerJava, syncViewerResources, buildViewerNative, generateViewerNotices)
}

kotlin {
    compilerOptions {
        jvmTarget = org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17
    }
}

flutter {
    source = "../.."
}

dependencies {
    implementation("androidx.core:core:1.13.1")
    implementation("dev.rikka.shizuku:api:13.1.5")
    implementation("dev.rikka.shizuku:provider:13.1.5")
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.json:json:20240303")
}
