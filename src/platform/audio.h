#ifndef ARK_AUDIO_H
#define ARK_AUDIO_H

/* Saída de áudio e o RELÓGIO MESTRE do jogo.
 *
 * A posição na música vem de quantos frames de áudio o dispositivo já
 * consumiu, nunca do relógio do sistema: os dois derivam entre si, e depois
 * de alguns minutos as notas "escorregariam" do som (CONVERSA_INICIAL 1).
 *
 * Toda música já chega decodificada e misturada (Pcm: s16, estéreo, 48 kHz):
 * durante a partida não há decodificação nenhuma, só mistura. A faixa do
 * instrumento de cada jogador pode vir à parte (Audio.faixa), para ser
 * silenciada quando ele erra, e o som de erro entra por cima.
 *
 * O som é gerado na hora em que o dispositivo pede (um callback da SDL, na
 * thread do áudio), e não deixado pronto com antecedência: assim silenciar a
 * guitarra, ou voltar a tocá-la no acerto, chega ao alto-falante em ~20 ms. O
 * que a thread do áudio lê é mexido pela thread principal só com o stream
 * travado (SDL_LockAudioStream). */

#include <SDL3/SDL.h>

#define AUDIO_TAXA   48000   /* frames por segundo */
#define AUDIO_CANAIS 2

/* velocidade sem mudar o tom (audio.c, "WSOLA") */
#define AUDIO_ESTICA_JANELA 1536                         /* frames de cada pedaço (32 ms) */
#define AUDIO_ESTICA_PASSO  (AUDIO_ESTICA_JANELA / 2)    /* frames de saída por pedaço */
#define AUDIO_ESTICA_BUSCA  384                          /* procura do encaixe: ± isso (8 ms) */

#define AUDIO_MAX_FAIXAS 4   /* faixas separadas (uma por instrumento da partida) */
#define AUDIO_MAX_ERROS  4   /* sons de erro que se revezam */

typedef struct {
    Sint16 *amostras;   /* intercalado: E D E D ... */
    Sint64  frames;
} Pcm;

void Pcm_free(Pcm *p);

typedef struct {
    SDL_AudioStream *stream;          /* ligado ao dispositivo (SDL_OpenAudioDeviceStream) */
    SDL_AudioStream *efeito;          /* efeitos curtos (o som de erro), num segundo dispositivo lógico */
    int              frames_buffer;   /* tamanho do buffer do dispositivo: a latência básica */
    int              taxa_dispositivo;   /* Hz do dispositivo (o buffer conta frames dele) */
    char             driver[32];

    const Pcm *pcm;        /* o que está tocando: a música (sem as faixas separadas). O Audio não é dono */
    const Pcm *faixa[AUDIO_MAX_FAIXAS];   /* faixas separadas, tocadas junto (a guitarra, o baixo...) */
    int        n_faixas;
    float      faixa_alvo[AUDIO_MAX_FAIXAS];    /* o volume pedido de cada uma (0 = em silêncio) */
    float      faixa_ganho[AUDIO_MAX_FAIXAS];   /* o volume agora, andando até o pedido (sem estalo) */
    double     pos;        /* frame da música do próximo frame que vai para o stream (negativo = o silêncio
                              antes dela). Com o ritmo trocado, anda ritmo por frame enviado */
    bool       pausado;
    double     ritmo;      /* velocidade: 1 = normal, 0.5 = metade (no mesmo tom) */

    /* o som de erro: os da lista se revezam, um atrás do outro, enquanto o
       jogo pedir (erro_alvo); por cima da música, depois do esticador */
    const Pcm *erro_lista[AUDIO_MAX_ERROS];
    int        erro_n;
    int        erro_proximo;   /* o próximo da lista a tocar */
    const Pcm *erro_som;       /* o que está tocando (NULL = nenhum) */
    double     erro_pos;       /* em frames dele */
    double     erro_passo;     /* o tom do que está tocando: frames por frame de saída; 1 = o dele, menor = mais grave */
    double     erro_passo_novo;   /* o tom pedido: vale a partir do próximo som (não muda um som no meio) */
    float      erro_ganho, erro_alvo;
    bool       erro_troca;     /* a lista mudou e o som de agora não está nela: sai em 40 ms, e entra o da lista nova */
    int        erro_vezes;     /* quantas vezes um som de erro começou (para o log) */

    /* o "esticador" (ritmo != 1): o pedaço anterior e os rascunhos da procura */
    Sint64     estica_anterior;   /* onde, na música, começou o pedaço anterior (AUDIO_SEM_PEDACO = nenhum) */
    float      estica_cauda[AUDIO_ESTICA_PASSO * AUDIO_CANAIS];   /* a 2ª metade dele, já com a janela */
    float      estica_ref[AUDIO_ESTICA_PASSO / 2];
    float      estica_busca[AUDIO_ESTICA_BUSCA + AUDIO_ESTICA_PASSO / 2 + 1];
    float      estica_acum[AUDIO_ESTICA_BUSCA + AUDIO_ESTICA_PASSO / 2 + 2];   /* soma acumulada dos quadrados */

    /* relógio suavizado */
    double     t_suave;
    Uint64     ultimo_ns;
    bool       suave_ok;
    int        saltos;     /* vezes que o relógio suave teve de pular (travada ou dispositivo irregular) */
    float      volume;
} Audio;

bool   Audio_init(Audio *a);          /* falhar não impede o jogo: ele roda sem som */
void   Audio_quit(Audio *a);
bool   Audio_ok(const Audio *a);

/* a partir de inicio (s; negativo = silêncio antes), com as faixas separadas
   (n_faixas = 0: só a música), todas no volume normal */
void   Audio_play(Audio *a, const Pcm *pcm, const Pcm *const *faixas, int n_faixas, double inicio);
void   Audio_seek(Audio *a, double t);                        /* pula para t (s) da música que está tocando */
void   Audio_stop(Audio *a);
void   Audio_pause(Audio *a, bool pausar);
void   Audio_set_speed(Audio *a, double ritmo);               /* 1 = normal; o tom não muda; o relógio acompanha */
void   Audio_set_volume(Audio *a, float volume);   /* 0..1 */
void   Audio_set_track_gain(Audio *a, int faixa, float ganho);   /* 0 = silencia a faixa separada (vai em ~10 ms) */

/* o som de erro: os sons que se revezam (o Audio não é dono; precisam durar)
   e o tom (passo: 1 = o do arquivo, 0.75 = mais grave); e se ele deve tocar */
void   Audio_error_sounds(Audio *a, const Pcm *const *sons, int n, double passo);
void   Audio_error_loop(Audio *a, bool tocar);
bool   Audio_playing(const Audio *a);  /* tocando ou pausado */

double Audio_raw_time(const Audio *a);                /* posição crua, em degraus (diagnóstico) */
double Audio_song_time(Audio *a, Uint64 agora_ns);    /* o relógio mestre, suavizado */

/* Metrônomo gerado por código: um clique em cada tempo[i] (forte[i] = acento). */
bool   Audio_make_clicks(Pcm *saida, const double *tempo, const bool *forte, int n, double duracao);

/* Efeito curto por cima da música (um novo corta o que ainda tocava). O
 * Audio não é dono do Pcm, que precisa durar até o efeito acabar. */
void   Audio_effect(Audio *a, const Pcm *som);

/* O "engasgo" do instrumento quando o jogador erra: um ruído abafado com um
 * tom grave que cai. grave = 1 para a guitarra; menor = mais grave (baixo). */
bool   Audio_make_miss(Pcm *saida, float grave);

#endif
