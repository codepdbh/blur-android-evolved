# Blur · Android Evolved

[English](README.md) · **Español** · [Português](README.pt.md)

Port nativo para **Android ARM64** de la versión de PC de *Blur* (Bizarre
Creations, 2010), hecho por **recompilación estática** de tu propio
`Blur.exe`, con Direct3D 9 dibujado a través de **DXVK sobre Vulkan**.
Forma parte de la familia *Android Evolved* de codepdbh, después de los ports
de Need for Speed Underground 1/2 y Most Wanted.

> **No es un emulador.** Ni Wine, ni Box64, ni QEMU, ni streaming, ni WASM:
> cada función del juego se traduce de antemano de x86 a C y se compila de
> forma nativa para el dispositivo.

---

## Estado

Solo hechos verificados; detalles y pruebas en [STATUS.md](STATUS.md).

| | Host de validación en Windows | Android (Redmi Note 8, Adreno 610) |
|---|---|---|
| Arranque, vídeos, título | ✅ | ✅ arranca hasta el dispositivo D3D9, shaders, entrada y audio |
| Menús (carrera incluida) | ✅ con un mando virtual | 🚧 |
| Carrera | ✅ completa: 3 vueltas, resultados, selección de coche | 🚧 |
| Rendimiento | 16–36 fps en carrera (runtime multihilo) | 🚧 |

El juego **todavía no es jugable en Android**. El trabajo actual es la capa
HLE de Win32 que necesita el código traducido en Android y el runtime
multihilo allí.

## Cómo funciona

* **pcrecomp** (MIT) traduce cada función x86 a C; este proyecto añade una
  serie de parches encima ([recomp/patches](recomp/patches)): `rep movs`
  exacto, límites de tablas de salto, flags de operandos de 8/16 bits,
  correcciones x87/SSE, funciones matemáticas con ABI de registros de MSVC y
  un **runtime multihilo** en el que cada hilo del juego tiene sus propios
  registros y corre en su propio núcleo.
* La corrección se comprueba instrucción por instrucción: cada forma de
  instrucción que usa el juego se ejecuta en el traductor y en Unicorn y se
  comparan los resultados.
* El launcher de Android (ES/EN/PT) comprueba los archivos, elige el idioma
  del launcher y del juego, gestiona drivers Vulkan (libadrenotools) y las
  opciones gráficas.

## Idiomas

El launcher está en español, inglés y portugués. El idioma del juego se elige
en el launcher: Blur lo toma del archivo marcador `<idioma>.txt`, que la app
presenta de forma virtual sin modificar tus archivos.

## Qué necesitas

* Tu propia **copia de Blur para PC** (la carpeta con `Blur.exe`, `UI/`,
  `cache/` y `levels/`), más `d3dx9_42.dll` (runtime de DirectX) y
  `msvcr90.dll` (runtime de VC++ 2008) de tu Windows.
* Para compilar: Windows con MSVC (x86) y CMake, Python 3 con `pefile`,
  `capstone` (y `unicorn` para las pruebas), Android SDK + NDK 28, JDK 17–21.

Ver **[BUILD.md](BUILD.md)**.

## Sin archivos ni código del juego

* El repositorio solo contiene **código del proyecto** y código de terceros
  con licencia permisiva.
* El código traducido de `Blur.exe`, `d3dx9_42.dll`, `msvcr90.dll` y
  `binkw32.dll` se genera **localmente** a partir de tus archivos y nunca se
  sube ni se publica; tampoco los datos del juego ni APKs que lo contengan.
* No se usan proyectos basados en el código fuente filtrado de Blur
  (BlurRebuilt, blur-macos). Ver
  [docs/SOURCE_PROVENANCE.md](docs/SOURCE_PROVENANCE.md) y
  [docs/LICENSE_AUDIT.md](docs/LICENSE_AUDIT.md).

## Créditos

[pcrecomp](https://github.com/sp00nznet/pcrecomp) de sp00nznet (MIT) ·
DXVK native (zlib) · libadrenotools (BSD-2) · Unicorn y Capstone para las
pruebas · infraestructura de NFS Android Evolved de codepdbh.

*Blur* es una marca de Activision. Este es un proyecto no oficial de fans,
sin relación con Activision ni con Bizarre Creations ni respaldado por ellas.
Necesitas tener el juego para usarlo.
