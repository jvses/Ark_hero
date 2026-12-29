#ifndef ARK_VIDEO_H
#define ARK_VIDEO_H

/* Janela, renderer e apresentação. Não sabe nada do jogo nem do que é desenhado. */

#include <SDL3/SDL.h>

#define VIDEO_LARGURA 640   /* resolução lógica: o jogo inteiro desenha neste espaço */
#define VIDEO_ALTURA  480

typedef struct {
    SDL_Window   *janela;
    SDL_Renderer *ren;

    bool          vsync;   /* o vsync está ligado agora (o pedido pode não ter sido aceito) */
    Uint64        vsync_conferir_ms;   /* desligado há pouco: quando conferir pelo FPS se desligou mesmo (0 = não) */
    Uint64        vsync_desde_ms;      /* quando o vsync foi ligado */
    float         fps_vsync_medido;    /* o FPS de um segundo inteiro com o vsync ligado (a taxa real da tela; 0 = nenhum) */
    float         fps_com_vsync;       /* esse valor, guardado ao desligar */
    bool          vsync_preso;         /* a conferência viu que não desligou (o main.c avisa uma vez) */

    /* medição do ciclo de apresentação: a tela mostra o último segundo; o log,
       os últimos 5 s */
    Uint64 frame_anterior;
    Uint64 seg_inicio;      /* o segundo em andamento: começo, frames e o pior frame */
    int    seg_frames;
    Uint64 seg_pior_ms;
    float  fps;             /* do último segundo completo */
    Uint64 pior_ms;         /* o frame mais lento do último segundo (um engasgo aparece aqui) */
    Uint64 log_inicio;      /* idem, para o log */
    int    log_frames;
    Uint64 log_pior_ms;
} Video;

bool Video_init(Video *vid);
void Video_quit(Video *vid);
void Video_begin_frame(Video *vid);   /* limpa a tela */
void Video_end_frame(Video *vid);     /* apresenta (o vsync espera aqui) e conta o FPS */
/* liga ou desliga o vsync; devolve se ficou como pedido (há driver que não
   deixa desligar) */
bool Video_set_vsync(Video *vid, bool ligado);
bool Video_vsync_stuck(Video *vid);   /* o vsync "desligado" continuou ligado? (devolve uma vez) */

#endif
