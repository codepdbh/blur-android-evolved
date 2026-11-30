# Blur Android Evolved

[English](README.md) · **Español** · [Português](README.pt.md)

Recompilación estática de la **versión de PC** de *Blur* (Bizarre Creations,
2010) a código nativo: primero un host de validación en Windows y después
**Android ARM64** con Vulkan. Forma parte de la familia *Android Evolved* de
codepdbh, después de los ports de Need for Speed Underground 1/2 y Most Wanted.

> **Estado: desarrollo temprano. El juego todavía no es jugable.** Consulta
> [STATUS.md](STATUS.md) para ver el progreso verificado y los bloqueos.

**No** es un emulador, Wine, Box64 ni streaming: cada función de tu propio
`Blur.exe` se traduce de antemano de x86 a C con
[pcrecomp](https://github.com/sp00nznet/pcrecomp) (con la serie de parches de
los ports de NFS) y se compila de forma nativa.

## Sin archivos ni código del juego

* El repositorio solo contiene código del proyecto y código de terceros con
  licencia permisiva. Necesitas tu propia copia de Blur para PC.
* El código traducido de `Blur.exe`, `d3dx9_42.dll`, `msvcr90.dll` y
  `binkw32.dll` se regenera localmente a partir de tus archivos y nunca se
  sube ni se publica.
* No se utilizan proyectos basados en el código fuente filtrado de Blur
  (BlurRebuilt, blur-macos). Ver
  [docs/SOURCE_PROVENANCE.md](docs/SOURCE_PROVENANCE.md) y
  [docs/LICENSE_AUDIT.md](docs/LICENSE_AUDIT.md).

## Idiomas

El launcher está en español, inglés y portugués. El idioma del juego (inglés,
español, francés, alemán o italiano) se elige en el launcher: Blur lo toma del
archivo marcador `<idioma>.txt`, que la app presenta de forma virtual sin
modificar tus archivos.

## Compilación

Ver [BUILD.md](BUILD.md).

*Blur* es una marca de Activision; este proyecto no está afiliado a Activision
ni a Bizarre Creations.
