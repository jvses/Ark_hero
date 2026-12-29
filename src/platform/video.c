#include "platform/video.h"

#define FPS_TELA_MS 1000   /* o FPS da tela: o do último segundo */
#define FPS_LOG_MS  5000   /* de quanto em quanto tempo o FPS vai para o log */

static void log_drivers(void)
{
    const int v = SDL_GetVersion();
    char buf[256];

    SDL_Log("===== Ark Hero =====");
    SDL_Log("SDL compilado : %d.%d.%d", SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_MICRO_VERSION);
    SDL_Log("SDL runtime   : %d.%d.%d (%s)", SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v),
            SDL_VERSIONNUM_MICRO(v), SDL_GetRevision());

    buf[0] = '\0';
    for (int i = 0; i < SDL_GetNumVideoDrivers(); i++) {
        SDL_strlcat(buf, SDL_GetVideoDriver(i), sizeof(buf));
        SDL_strlcat(buf, " ", sizeof(buf));
    }
    SDL_Log("video disp.   : %s", buf);
    SDL_Log("video em uso  : %s", SDL_GetCurrentVideoDriver());

    buf[0] = '\0';
    for (int i = 0; i < SDL_GetNumRenderDrivers(); i++) {
        SDL_strlcat(buf, SDL_GetRenderDriver(i), sizeof(buf));
        SDL_strlcat(buf, " ", sizeof(buf));
    }
    SDL_Log("render disp.  : %s", buf);
}

/* opengles2 primeiro, para o PC testar o mesmo caminho do console. No
   Windows, o que a SDL escolher (Direct3D): lá o GLES depende do driver. */
static SDL_Renderer *cria_renderer(SDL_Window *janela)
{
    const char *tentativas[3];
    int n = 0;

    const char *forcado = SDL_getenv("ARKHERO_RENDER_DRIVER");
    if (forcado && *forcado) tentativas[n++] = forcado;
#ifndef SDL_PLATFORM_WINDOWS
    tentativas[n++] = "opengles2";
#endif
    tentativas[n++] = NULL;   /* deixa a SDL escolher */

    for (int i = 0; i < n; i++) {
        SDL_Renderer *r = SDL_CreateRenderer(janela, tentativas[i]);
        if (r) {
            SDL_Log("render em uso : %s", SDL_GetRendererName(r));
            return r;
        }
        SDL_Log("[video] renderer '%s' falhou: %s",
                tentativas[i] ? tentativas[i] : "(automatico)", SDL_GetError());
    }
    return NULL;
}

bool Video_init(Video *vid)
{
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        SDL_Log("[video] SDL_InitSubSystem(VIDEO) falhou: %s", SDL_GetError());
        return false;
    }
    log_drivers();

    /* Em KMS/DRM a SDL cria a superfície EGL junto com a janela. Sem pedir
       GLES aqui, ela pede OpenGL desktop, que o Mali do R36S não tem: a janela
       não nasce (BUILD.md, "Could not create EGL window surface"). */
    if (!SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES) ||
        !SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2) ||
        !SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0)) {
        SDL_Log("[video] nao consegui pedir o perfil GLES: %s", SDL_GetError());
    }

    /* No console o script de launch exporta ARKHERO_FULLSCREEN=1.
       No PC a janela pode ser redimensionada: a resolução lógica cuida da escala. */
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE;
#ifndef SDL_PLATFORM_WINDOWS
    flags |= SDL_WINDOW_OPENGL;
#endif
    const char *fs = SDL_getenv("ARKHERO_FULLSCREEN");
    if (fs && SDL_strcmp(fs, "1") == 0) flags |= SDL_WINDOW_FULLSCREEN;

    vid->janela = SDL_CreateWindow("Ark Hero", VIDEO_LARGURA, VIDEO_ALTURA, flags);
    if (!vid->janela) {
        SDL_Log("[video] SDL_CreateWindow falhou: %s", SDL_GetError());
        return false;
    }

    vid->ren = cria_renderer(vid->janela);
    if (!vid->ren) return false;

    Video_set_vsync(vid, true);   /* o main.c aplica a opção do jogador depois de ler o opcoes.cfg */

    /* Daqui pra frente tudo é desenhado em 640x480, qualquer que seja a tela.
       No R36S a escala é 1:1; num monitor maior aparecem faixas pretas. */
    SDL_SetRenderLogicalPresentation(vid->ren, VIDEO_LARGURA, VIDEO_ALTURA,
                                     SDL_LOGICAL_PRESENTATION_LETTERBOX);

    vid->frame_anterior = vid->seg_inicio = vid->log_inicio = SDL_GetTicks();
    return true;
}

/* Com vsync, cada frame espera a tela (60 por segundo no console). Sem ele,
   o jogo desenha o mais rápido que der: o FPS passa a mostrar quanto o
   aparelho aguenta, e onde ele engasga.
   Desligar pode não pegar, e a SDL não avisa: ela responde "ok" mesmo quando
   o driver recusa. Por isso duas conferências: no OpenGL, o intervalo de troca
   de verdade (SDL_GL_GetSwapInterval); e, para o driver que aceita e ignora
   (o da Mali pode), a medição: 2 s depois, se o FPS continuar preso na taxa da
   tela, o vsync continua ligado (Video_vsync_stuck). */
bool Video_set_vsync(Video *vid, bool ligado)
{
    if (!vid->ren) return false;
    bool ok;
    if (ligado) ok = SDL_SetRenderVSync(vid->ren, 1) || SDL_SetRenderVSync(vid->ren, SDL_RENDERER_VSYNC_ADAPTIVE);
    else        ok = SDL_SetRenderVSync(vid->ren, SDL_RENDERER_VSYNC_DISABLED);
    if (!ok) SDL_Log("[video] nao consegui %s o vsync: %s", ligado ? "ligar" : "desligar", SDL_GetError());

    int atual = 0;
    vid->vsync = SDL_GetRenderVSync(vid->ren, &atual) ? atual != SDL_RENDERER_VSYNC_DISABLED : ligado && ok;
    const char *nome = SDL_GetRendererName(vid->ren);
    int intervalo = 0;
    if (!ligado && nome && SDL_strncmp(nome, "opengl", 6) == 0 && SDL_GL_GetSwapInterval(&intervalo) && intervalo != 0)
        vid->vsync = true;   /* o renderer disse que desligou; o GL diz que não */

    vid->vsync_conferir_ms = (!ligado && !vid->vsync) ? SDL_GetTicks() + 2000 : 0;
    vid->fps_com_vsync     = vid->fps_vsync_medido;   /* um segundo inteiro medido com ele ligado (ou 0) */
    if (vid->vsync) vid->vsync_desde_ms = SDL_GetTicks();
    vid->vsync_preso       = false;
    SDL_Log("[video] vsync %s", vid->vsync ? "ligado" : "desligado");
    return vid->vsync == ligado;
}

bool Video_vsync_stuck(Video *vid)
{
    const bool preso = vid->vsync_preso;
    vid->vsync_preso = false;
    return preso;
}

/* O FPS, com o vsync "desligado", continua preso na taxa da tela? A taxa é a
   do sistema, quando ele diz de verdade; o backend "mali" (o framebuffer do
   EmuELEC) sempre diz 60, e uma TV pode estar a 50: aí vale o FPS de um
   segundo inteiro medido com o vsync ligado. Sem nenhum dos dois (o jogo já
   abriu com ele desligado), as taxas comuns, 50 e 60. */
static bool parece_preso(const Video *vid)
{
    const SDL_DisplayMode *m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(vid->janela));
    const char *driver = SDL_GetCurrentVideoDriver();
    if (m && m->refresh_rate > 1.0f && !(driver && SDL_strcmp(driver, "mali") == 0))
        return SDL_fabsf(vid->fps - m->refresh_rate) < 1.5f;
    if (vid->fps_com_vsync > 20.0f) return SDL_fabsf(vid->fps - vid->fps_com_vsync) < 1.5f;
    return SDL_fabsf(vid->fps - 50.0f) < 1.5f || SDL_fabsf(vid->fps - 60.0f) < 1.5f;
}

void Video_quit(Video *vid)
{
    if (vid->ren)    SDL_DestroyRenderer(vid->ren);
    if (vid->janela) SDL_DestroyWindow(vid->janela);
    vid->ren    = NULL;
    vid->janela = NULL;
}

void Video_begin_frame(Video *vid)
{
    SDL_SetRenderDrawColor(vid->ren, 0, 0, 0, SDL_ALPHA_OPAQUE);
    SDL_RenderClear(vid->ren);
}

void Video_end_frame(Video *vid)
{
    SDL_RenderPresent(vid->ren);   /* com vsync, espera a tela aqui */

    const Uint64 agora     = SDL_GetTicks();
    const Uint64 intervalo = agora - vid->frame_anterior;
    vid->frame_anterior = agora;

    /* a tela: o último segundo inteiro */
    vid->seg_frames++;
    if (intervalo > vid->seg_pior_ms) vid->seg_pior_ms = intervalo;
    if (agora - vid->seg_inicio >= FPS_TELA_MS) {
        vid->fps         = (float)vid->seg_frames * 1000.0f / (float)(agora - vid->seg_inicio);
        vid->pior_ms     = vid->seg_pior_ms;
        if (vid->vsync && vid->seg_inicio >= vid->vsync_desde_ms) vid->fps_vsync_medido = vid->fps;   /* um segundo inteiro com ele */
        vid->seg_inicio  = agora;
        vid->seg_frames  = 0;
        vid->seg_pior_ms = 0;

        /* o vsync foi desligado há pouco: o FPS saiu da taxa da tela? */
        if (vid->vsync_conferir_ms && agora >= vid->vsync_conferir_ms) {
            vid->vsync_conferir_ms = 0;
            if (parece_preso(vid)) {
                vid->vsync       = true;
                vid->vsync_preso = true;
                SDL_Log("[video] o vsync nao desligou de verdade: o FPS continua em %.1f", vid->fps);
            }
        }
    }

    /* o log: a cada 5 s, para não encher o arquivo */
    vid->log_frames++;
    if (intervalo > vid->log_pior_ms) vid->log_pior_ms = intervalo;
    const Uint64 passou = agora - vid->log_inicio;
    if (passou >= FPS_LOG_MS) {
        SDL_Log("[video] fps %.1f  pior frame %llu ms%s", (float)vid->log_frames * 1000.0f / (float)passou,
                (unsigned long long)vid->log_pior_ms, vid->vsync ? "" : "  (sem vsync)");
        vid->log_inicio  = agora;
        vid->log_frames  = 0;
        vid->log_pior_ms = 0;
    }
}
