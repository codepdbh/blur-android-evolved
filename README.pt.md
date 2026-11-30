# Blur Android Evolved

[English](README.md) · [Español](README.es.md) · **Português**

Recompilação estática da **versão de PC** de *Blur* (Bizarre Creations, 2010)
para código nativo: primeiro um host de validação no Windows e depois
**Android ARM64** com Vulkan. Parte da família *Android Evolved* de codepdbh.

> **Estado: desenvolvimento inicial. O jogo ainda não é jogável.** Veja
> [STATUS.md](STATUS.md).

Não é um emulador, Wine, Box64 nem streaming: cada função do seu próprio
`Blur.exe` é traduzida antecipadamente de x86 para C com
[pcrecomp](https://github.com/sp00nznet/pcrecomp) e compilada nativamente.

* Nenhum arquivo ou código do jogo é incluído; você precisa da sua cópia de PC.
* O código traduzido é gerado localmente e nunca é publicado.
* Projetos baseados no código-fonte vazado de Blur não são usados.

Compilação: [BUILD.md](BUILD.md).
