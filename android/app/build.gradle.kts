plugins { id("com.android.application"); id("org.jetbrains.kotlin.android") }
android {
    namespace = "app.poruch"
    compileSdk = 35
    ndkVersion = "27.3.13750724"
    defaultConfig {
        applicationId = "app.poruch"
        minSdk = 31
        targetSdk = 34
        versionCode = (System.getenv("GITHUB_RUN_NUMBER") ?: "1").toInt()
        versionName = "1.0"
        ndk { abiFilters += listOf("arm64-v8a", "x86_64") }
        externalNativeBuild { cmake { arguments += listOf("-DANDROID_STL=c++_static", "-DCMAKE_BUILD_TYPE=Release"); targets += "poruchjni" } }
    }
    externalNativeBuild { cmake { path = file("src/main/cpp/CMakeLists.txt"); version = "3.22.1+" } }
    val ks = System.getenv("PORUCH_KEYSTORE")
    if (!ks.isNullOrEmpty()) signingConfigs.create("own") {
        storeFile = file(ks); storePassword = System.getenv("PORUCH_KEY_PASS"); keyAlias = "poruch"; keyPassword = storePassword
    }
    buildTypes {
        getByName("release") {
            isMinifyEnabled = false
            signingConfig = signingConfigs.findByName("own") ?: signingConfigs.getByName("debug")
        }
    }
    compileOptions { sourceCompatibility = JavaVersion.VERSION_17; targetCompatibility = JavaVersion.VERSION_17 }
    kotlinOptions { jvmTarget = "17" }
    lint { checkReleaseBuilds = false }
}
