# Patches da SDL3

Aplicados pelo `tools/container_build.sh` (só nos builds Linux: o do Windows
usa a SDL3 sem mudança), em ordem de nome, logo depois de extrair o
`third_party/src/SDL3-*.tar.gz`. Mudar, acrescentar ou tirar um patch faz o
script recompilar a SDL3 sozinho (ele guarda a assinatura dos patches em
`third_party/sdl3-<arch>/.patches`).

## 0001-mali-fbdev-video-driver.patch

Um backend de vídeo a mais na SDL3, o **`mali`**: desenha com OpenGL ES pelo
driver fechado da ARM (o "blob" `libMali.so`) direto no framebuffer
(`/dev/fb0`), sem KMS/DRM.

**Para quê:** aparelhos que não têm `/dev/dri`, só o framebuffer e o driver
Mali, como o EmuELEC 4.8 dos Amlogic (o Y7: S905X2/Y2/D2, Mali-G31, kernel
4.9). Neles a SDL3 original não tem como abrir a tela: o `kmsdrm` precisa do
`/dev/dri`, e o `offscreen` e o `dummy` não mostram nada. O SDL2 do próprio
EmuELEC desenha por um backend `mali` igual a este, que ele aplica como patch
(o SDL2 oficial também não tem).

**De onde veio:**
- o patch do EmuELEC para a SDL2 2.32.10,
  `packages/multimedia/SDL2/patches/Amlogic/0001-mali-fbdev-add-driver.patch`
  ([repositório](https://github.com/EmuELEC/EmuELEC/tree/master/packages/multimedia/SDL2/patches/Amlogic)),
  guardado aqui em `origem/emuelec-sdl2-0001-mali-fbdev-add-driver.patch`
  (SHA256 `78451f19dc954cb19e9d68a63fd9f7c043a4db5fc7336448eb93ce096e2ca3c2`,
  baixado em 2026-10-31);
- ele vem do driver `mali-fbdev` escrito por memeka (mihailescu2m) para o
  Odroid C1; outras distribuições (Batocera, muOS) usam variações dele.

A licença é a da SDL (zlib), a mesma dos arquivos originais: os cabeçalhos
foram mantidos, com a marca de "versão alterada" que a zlib pede.

**O que mudou na passagem para a SDL3:**
- a API de backends da SDL3: funções devolvem `bool`, os dados do aparelho
  ficam em `device->internal`, a tela entra por `SDL_AddBasicVideoDisplay`, e
  o backend se declara "só tela cheia" (`VIDEO_DEVICE_CAPS_FULLSCREEN_ONLY`):
  a janela nasce do tamanho da tela, que é o tamanho da superfície EGL;
- o backend só aceita começar se existir `/dev/mali0` (Midgard, Bifrost,
  Valhall) ou `/dev/mali` (Utgard). Sem isso ele recusa, e a SDL tenta o
  próximo: num aparelho com framebuffer mas sem Mali, ele não atrapalha;
- na lista de backends ele vem **depois do `kmsdrm`**: no R36S e em todo
  aparelho com `/dev/dri`, nada muda;
- o `FBIOPUT_VSCREENINFO` (dobrar a altura virtual do framebuffer, para o
  EGL alternar entre duas telas) recebe um ponteiro (o original passava a
  struct por valor) e só roda se a altura ainda não estiver dobrada;
- ao fechar, ele ainda troca o console (VT 5 e volta para a 1), como o
  original, para a tela do frontend ser redesenhada; o
  `system("setterm -cursor on")` saiu;
- o CMake: a opção `SDL_MALI` (desligada por padrão; o nosso build liga com
  `-DSDL_MALI=ON`) e a checagem `CheckMali()`, que só exige os headers de EGL.
  Nada é ligado à biblioteca: a SDL carrega a `libEGL.so.1` do sistema na hora,
  como faz com os outros backends EGL. No Y7, ela é o `libMali.so`;
- o configure do autotools, que a SDL3 não tem mais, ficou de fora.

**Como conferir:**
- o fim do `tools/docker_build.sh aarch64` lista os backends da SDL3 do
  pacote: o `mali` precisa aparecer;
- no aparelho, o `log.txt` do jogo mostra `video disp.` (a lista) e
  `video em uso` (o escolhido): no Y7, `mali`; no R36S, `kmsdrm`;
- para forçar um backend, para testar: `SDL_VIDEO_DRIVER=mali` (ou `kmsdrm`)
  antes de rodar o jogo.

**Ao atualizar a SDL3:** os 5 arquivos da SDL que o patch muda (`CMakeLists.txt`,
`cmake/sdlchecks.cmake`, `include/build_config/SDL_build_config.h.cmake`,
`src/video/SDL_sysvideo.h`, `src/video/SDL_video.c`) podem ter mudado de
lugar. Se o `patch` falhar, refaça as mesmas cinco linhas na versão nova; os 4
arquivos de `src/video/mali-fbdev/` são novos e devem continuar servindo.
