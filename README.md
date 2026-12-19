# BO1 Zombies VK para Android

Port experimental y no oficial del modo Zombies de *Call of Duty: Black Ops* para Android. El motor se ejecuta en C++ con Vulkan 1.1. La interfaz incluye controles táctiles configurables, compatibilidad con mandos y ajustes gráficos.

## Instalación

1. Descarga `bo1-android-vk-armeabi-v7a.apk` desde **Releases** e instálalo.
2. Copia los archivos de tu propia instalación del juego en `BO1/data` dentro del almacenamiento interno. Conserva la estructura de carpetas. Por ejemplo, los FastFiles deben quedar en `BO1/data/game/zone/Common/`.
3. Concede acceso a los archivos cuando Android lo solicite y elige un mapa.

El APK requiere **Android 10 o posterior**, **Vulkan 1.1** y soporte para aplicaciones **ARM de 32 bits**. Funciona en sistemas ARM64 que admitan `armeabi-v7a`. Los dispositivos exclusivamente de 64 bits quedan fuera de esta versión porque el cargador de FastFiles depende de estructuras con punteros de 32 bits.

### Archivos del juego y descarga opcional

El APK no incluye los datos de los mapas. Antes de cargar cada mapa, la aplicación compara los archivos locales y sus tamaños con el [manifiesto](android/app/src/main/assets/manifests/map_files.json). Si están completos, puedes jugar sin conectarte a Dropbox.

Si faltan archivos, puedes copiarlos y pulsar **Aceptar** con los campos vacíos para repetir la comprobación. También puedes usar tu propia aplicación de Dropbox con acceso de lectura a `/data` dentro de su carpeta autorizada. Introduce App Key, Secret y un código de autorización con acceso offline o un refresh token. Las credenciales validadas se guardan en las preferencias locales de la aplicación. Las descargas interrumpidas se reanudan desde archivos `.part`.

## Compilación local

Se necesita Windows con PowerShell, JDK 21, Python 3, Ninja, CMake 3.25 o posterior y Android SDK con Platform 35, Build Tools 35.0.0 y NDK 30.0.16248370. Define `JAVA_HOME`, `ANDROID_HOME` y `ANDROID_NDK_HOME`. Añade Python, Ninja y CMake al PATH.

El workflow descarga [bo1-zombies-decompiled de MisaDev4](https://github.com/MisaDev4/bo1-zombies-decompiled/tree/102f6992be332610aff587e681e3180b15f395bb) directamente desde GitHub. Para reproducir la misma compilación localmente, ejecuta estos comandos desde la raíz del port.

```powershell
git clone --filter=blob:none --sparse https://github.com/MisaDev4/bo1-zombies-decompiled.git ../engine-src
git -C ../engine-src sparse-checkout set src tl DemonWare
git -C ../engine-src checkout --detach 102f6992be332610aff587e681e3180b15f395bb
./scripts/build-apk.ps1 -EngineDir ../engine-src
```

El [script de preparación](scripts/prepare_misa.py) copia las fuentes a `build/misa-layout/`, adapta `src/` a `engine/` y ajusta dos cabeceras para Clang ARMv7. El clon original queda intacto.

El APK de depuración queda en `build/apk/`. Puedes añadir `-Install` para instalarlo mediante ADB.

Para firmar una versión local, define `RELEASE_KEYSTORE` con la ruta del almacén de claves y configura `KEY_ALIAS`, `STORE_PASSWORD` y `KEY_PASSWORD` en el entorno.

```powershell
./scripts/build-apk.ps1 -Release -EngineDir ../engine-src -VersionCode 3
```

El script comprueba la firma y escribe el APK en `build/apk-release/`. Conserva la misma clave de firma para las actualizaciones.

## Créditos

<a href="https://github.com/MisaDev4"><img src="https://avatars.githubusercontent.com/u/187329196?v=4" alt="Avatar de MisaDev4" width="80" height="80"></a>

Gracias a **[MisaDev4](https://github.com/MisaDev4)** y a quienes colaboran en [bo1-zombies-decompiled](https://github.com/MisaDev4/bo1-zombies-decompiled) por publicar el código decompilado del motor de PC que sirve de base para este port de Android.

Proyecto independiente sin afiliación con Activision ni Treyarch. Las marcas pertenecen a sus respectivos titulares. Utiliza únicamente archivos y código para los que tengas autorización.
