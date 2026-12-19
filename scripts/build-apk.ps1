# Build the Android APK with the SDK command-line tools.
param(
    [switch]$Release,
    [switch]$Install,
    [switch]$Launch,
    [string]$EngineDir,
    [int]$VersionCode = 2
)

$ErrorActionPreference = "Stop"
$projRoot = Split-Path -Parent $PSScriptRoot
$sdk = $env:ANDROID_HOME
$ndk = $env:ANDROID_NDK_HOME
if (!$sdk -or !$ndk -or !$env:JAVA_HOME) { throw "Set ANDROID_HOME, ANDROID_NDK_HOME and JAVA_HOME." }
$javaBin = "$env:JAVA_HOME\bin"
$buildTools = "$sdk\build-tools\35.0.0"
$platformJar = "$sdk\platforms\android-35\android.jar"
$preset = "android-armv7a-debug"
$nativeDir = "$projRoot\build\$preset"
$outRoot = "$projRoot\build\apk"
if ($Release) {
    $preset = "android-armv7a-release"
    $nativeDir = "$projRoot\build\release-armv7"
    $outRoot = "$projRoot\build\apk-release"
}
$objDir     = "$outRoot\obj"
$stageDir   = "$outRoot\stage"
$androidUser = if ($env:ANDROID_USER_HOME) { $env:ANDROID_USER_HOME } else { "$HOME\.android" }
$keystore = "$androidUser\debug.keystore"
$unaligned  = "$outRoot\bo1-unaligned.apk"
$aligned    = "$outRoot\bo1-aligned.apk"
$finalApk   = "$outRoot\bo1-android-vk-debug.apk"

# 1. Compilar C++/SPIR-V con CMake + Ninja (armeabi-v7a, Vulkan 1.1)
Push-Location $projRoot
try {
    $options = @("-DGLSLC_EXECUTABLE:FILEPATH=$ndk/shader-tools/windows-x86_64/glslc.exe")
    if ($EngineDir -and (Test-Path "$EngineDir\src\database\db_file_load.cpp")) {
        python "$PSScriptRoot\prepare_misa.py" $EngineDir
        if ($LASTEXITCODE -ne 0) { throw "Misa engine preparation failed" }
        $EngineDir = "$projRoot\build\misa-layout"
    }
    if (!$EngineDir) { $EngineDir = "$projRoot/../bo1 decompiled engine" }
    if ($EngineDir) { $options += "-DBO1_ENGINE_DIR:PATH=$EngineDir" }
    cmake --preset $preset @options
    if ($LASTEXITCODE -ne 0) { throw "CMake configure fallo" }
    cmake --build --preset $preset --parallel 6
    if ($LASTEXITCODE -ne 0) { throw "CMake build fallo" }
} finally {
    Pop-Location
}

# 2. Preparar directorios de empaquetado
if (Test-Path $outRoot) { Remove-Item $outRoot -Recurse -Force }
New-Item -ItemType Directory -Path $objDir, "$objDir\classes", "$stageDir\lib\armeabi-v7a", "$stageDir\assets\shaders", "$stageDir\assets\menu" -Force | Out-Null

# 3. Compilar fuentes Java -> classes.dex (MainActivity + DropboxDataDownloader + clases internas)
Write-Host "[APK] Compilando fuentes Java..." -ForegroundColor Cyan
$javaFiles = Get-ChildItem "$projRoot\android\app\src\main\java\com\zona\bo1vk" -Filter "*.java" | Select-Object -ExpandProperty FullName
& "$javaBin\javac.exe" -encoding UTF-8 --release 11 -classpath $platformJar -d "$objDir\classes" @javaFiles
if ($LASTEXITCODE -ne 0) { throw "javac fallo" }

Write-Host "[APK] Convirtiendo clases a DEX con d8..." -ForegroundColor Cyan
$classFiles = Get-ChildItem "$objDir\classes" -Recurse -Filter "*.class" | Select-Object -ExpandProperty FullName
& "$buildTools\d8.bat" --min-api 29 --lib $platformJar --output $stageDir @classFiles
if ($LASTEXITCODE -ne 0) { throw "d8 fallo" }

# 4. Empaquetar manifiesto con aapt2
Write-Host "[APK] Enlazando AndroidManifest.xml con aapt2..." -ForegroundColor Cyan
& "$buildTools\aapt2.exe" link `
    -o $unaligned `
    -I $platformJar `
    --manifest "$projRoot\android\app\src\main\AndroidManifest.xml" `
    --min-sdk-version 29 `
    --target-sdk-version 35 --replace-version --version-code $VersionCode
if ($LASTEXITCODE -ne 0) { throw "aapt2 link fallo" }

# 5. Copiar libbo1_android_vk.so + libc++_shared.so + shaders SPIR-V + Main Menu HTML
Copy-Item "$nativeDir\libbo1_android_vk.so" "$stageDir\lib\armeabi-v7a\" -Force
Copy-Item "$ndk\toolchains\llvm\prebuilt\windows-x86_64\sysroot\usr\lib\arm-linux-androideabi\libc++_shared.so" `
    "$stageDir\lib\armeabi-v7a\" -Force
Copy-Item "$nativeDir\shaders_spv\*.spv" "$stageDir\assets\shaders\" -Force
Copy-Item "$projRoot\android\app\src\main\assets\hud" "$stageDir\assets\" -Recurse -Force
Copy-Item "$projRoot\android\app\src\main\assets\menu\*" "$stageDir\assets\menu\" -Recurse -Force
New-Item -ItemType Directory -Force -Path "$stageDir\assets\manifests" | Out-Null
Copy-Item "$projRoot\android\app\src\main\assets\manifests\*" "$stageDir\assets\manifests\" -Recurse -Force

# 6. Insertar classes.dex, libs nativas (.so) y shaders en el APK (sin comprimir .so)
Write-Host "[APK] Agregando classes.dex, .so y shaders al APK..." -ForegroundColor Cyan
$pyScript = @"
import zipfile, os
apk = r'$unaligned'
stage = r'$stageDir'
with zipfile.ZipFile(apk, 'a') as zf:
    for root, _, files in os.walk(stage):
        for fn in files:
            full = os.path.join(root, fn)
            rel = os.path.relpath(full, stage).replace(os.sep, '/')
            comp = zipfile.ZIP_STORED if rel.endswith('.so') else zipfile.ZIP_DEFLATED
            zf.write(full, rel, compress_type=comp)
"@
python -c $pyScript
if ($LASTEXITCODE -ne 0) { throw "Empaquetado zip fallo" }

# 7. Alinear con zipalign (4 bytes; .so almacenados sin comprimir)
Write-Host "[APK] Alineando APK con zipalign..." -ForegroundColor Cyan
& "$buildTools\zipalign.exe" -f -p 4 $unaligned $aligned
if ($LASTEXITCODE -ne 0) { throw "zipalign fallo" }

if ($Release) {
    $finalApk = "$outRoot\bo1-android-vk-armeabi-v7a.apk"
    if (!$env:RELEASE_KEYSTORE -or !$env:KEY_ALIAS -or !$env:STORE_PASSWORD -or !$env:KEY_PASSWORD) {
        throw "Set RELEASE_KEYSTORE, KEY_ALIAS, STORE_PASSWORD and KEY_PASSWORD to sign the release."
    }
    & "$buildTools\apksigner.bat" sign --ks $env:RELEASE_KEYSTORE --ks-key-alias $env:KEY_ALIAS `
        --ks-pass env:STORE_PASSWORD --key-pass env:KEY_PASSWORD --out $finalApk $aligned
} else {
    # 8. Crear debug.keystore si no existe y firmar con apksigner
    if (-not (Test-Path $keystore)) {
        New-Item -ItemType Directory -Path (Split-Path $keystore) -Force | Out-Null
        & "$javaBin\keytool.exe" -genkeypair -v -keystore $keystore -storepass android -alias androiddebugkey `
            -keypass android -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US"
        if ($LASTEXITCODE -ne 0) { throw "keytool fallo" }
    }
    
    Write-Host "[APK] Firmando APK con apksigner..." -ForegroundColor Cyan
    & "$buildTools\apksigner.bat" sign --ks $keystore --ks-pass pass:android --key-pass pass:android `
        --out $finalApk $aligned
}
if ($LASTEXITCODE -ne 0) { throw "apksigner fallo" }

& "$buildTools\apksigner.bat" verify $finalApk
if ($LASTEXITCODE -ne 0) { throw "Invalid APK signature" }
Write-Host "[OK] APK generado: $finalApk" -ForegroundColor Green

if ($Install) {
    Write-Host "[ADB] Instalando APK en dispositivo..." -ForegroundColor Cyan
    & "$sdk\platform-tools\adb.exe" install -r $finalApk
    if ($LASTEXITCODE -ne 0) { throw "adb install fallo" }
    Write-Host "[ADB] Concediendo permiso MANAGE_EXTERNAL_STORAGE para leer /sdcard/BO1/data..." -ForegroundColor Cyan
    & "$sdk\platform-tools\adb.exe" shell appops set com.zona.bo1vk MANAGE_EXTERNAL_STORAGE allow
}

if ($Launch) {
    & "$sdk\platform-tools\adb.exe" logcat -c
    & "$sdk\platform-tools\adb.exe" shell am start -n com.zona.bo1vk/.MainActivity
}
