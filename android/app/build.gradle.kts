plugins {
    id("com.android.application") version "8.9.2"
    id("org.jetbrains.kotlin.android") version "2.1.21"
    id("org.jetbrains.kotlin.plugin.compose") version "2.1.21"
}

val envFile = rootProject.layout.projectDirectory.file(".env")
val address = providers.fileContents(envFile).asText
    .orElse(providers.fileContents(rootProject.layout.projectDirectory.file("../ios/.env")).asText)
    .orNull
    ?.lineSequence()
    ?.firstOrNull { it.substringBefore('=').trim() == "TAILSCALE_URL" }
    ?.substringAfter('=')?.trim()?.trim('"', '\'')?.trimEnd('/')
    .orEmpty()
val host = address.lowercase().removePrefix("https://")
require(Regex("""[a-z0-9.-]+\.ts\.net(:[0-9]{1,5})?""").matches(host)) {
    "Cấu hình TAILSCALE_URL với địa chỉ HTTPS của Mac trong android/.env hoặc ios/.env."
}

android {
    namespace = "com.electrohub.canerelay"
    compileSdk = 35
    defaultConfig {
        applicationId = "com.electrohub.canerelay"
        minSdk = 31
        targetSdk = 35
        versionCode = 1
        versionName = "1.0"
        buildConfigField("String", "TELEMETRY_URL", "\"https://$host/api/telemetry\"")
    }
    buildFeatures {
        compose = true
        buildConfig = true
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

kotlin {
    compilerOptions {
        jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17)
    }
}

dependencies {
    implementation("androidx.activity:activity-compose:1.10.1")
    implementation("androidx.compose.material3:material3:1.3.2")
}
