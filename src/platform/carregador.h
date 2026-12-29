#ifndef ARK_CARREGADOR_H
#define ARK_CARREGADOR_H

/* Decodifica e mistura as faixas de uma música (song, guitar, bass, drums...)
 * numa thread separada: a tela continua andando enquanto carrega, e o
 * progresso pode ser mostrado. Cada arquivo vai para uma SAÍDA: a 0 é a
 * música (a soma de tudo o que não é separado); as outras, as faixas que
 * ficam à parte para serem silenciadas (a guitarra de quem joga, o baixo...).
 * Todas as saídas têm o mesmo tamanho, e cada uma ocupa a memória de uma
 * música inteira.
 *
 * Formatos: Opus (.opus, e .ogg que na verdade é Opus), Ogg Vorbis (.ogg),
 * MP3 e WAV. */

#include <SDL3/SDL.h>

#include "platform/audio.h"

#define CARREGADOR_MAX_FAIXAS 12
#define CARREGADOR_MAX_SAIDAS (1 + AUDIO_MAX_FAIXAS)

typedef enum {
    CARGA_PARADO,
    CARGA_ANDANDO,
    CARGA_PRONTO,
    CARGA_ERRO
} EstadoCarga;

typedef struct {
    char          arquivos[CARREGADOR_MAX_FAIXAS][512];
    int           destino[CARREGADOR_MAX_FAIXAS];   /* a saída de cada arquivo */
    int           n;
    int           n_saidas;

    SDL_Thread   *thread;
    SDL_AtomicInt estado;      /* EstadoCarga */
    SDL_AtomicInt progresso;   /* 0..1000 */
    SDL_AtomicInt cancelar;

    /* preenchidos pela thread; só leia depois de CARGA_PRONTO / CARGA_ERRO */
    Pcm    pcm[CARREGADOR_MAX_SAIDAS];
    double segundos;           /* quanto a carga demorou */
    double segundos_audio;     /* soma da duração das faixas (para medir a velocidade) */
    bool   sem_espaco;         /* o erro foi a música não caber na memória livre */
    char   erro[160];
} Carregador;

/* memória livre de verdade agora, em MB (-1 = o sistema não diz) */
int Carregador_free_memory_mb(void);

/* destino[i] = a saída do arquivo i (0..n_saidas-1); NULL = tudo na 0 */
bool        Carregador_start(Carregador *c, const char arquivos[][512], const int *destino, int n, int n_saidas);
EstadoCarga Carregador_state(const Carregador *c);
float       Carregador_progress(const Carregador *c);   /* 0..1 */
bool        Carregador_take(Carregador *c, Pcm *saidas);   /* entrega as n_saidas (ficam sendo suas) */
void        Carregador_quit(Carregador *c);             /* cancela, espera e libera */

#endif
