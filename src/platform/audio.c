#include "platform/audio.h"

#define BYTES_POR_FRAME   (AUDIO_CANAIS * (int)sizeof(Sint16))
#define BLOCO             256                /* frames feitos por vez (5 ms): o dispositivo pede, a thread faz */
#define SUAVE_SALTO       0.050              /* erro maior que isso: o relógio pula */
#define SUAVE_CORRECAO    0.10               /* fração do erro corrigida por frame */

#define ESTICA_JANELA     AUDIO_ESTICA_JANELA
#define ESTICA_PASSO      AUDIO_ESTICA_PASSO
#define ESTICA_BUSCA      AUDIO_ESTICA_BUSCA
#define AUDIO_SEM_PEDACO  SDL_MIN_SINT64
#define BLOCO_MAX         (ESTICA_PASSO > BLOCO ? ESTICA_PASSO : BLOCO)   /* o maior pedaço feito de uma vez */

static float JANELA_HANN[ESTICA_JANELA];              /* preenchida no Audio_init */

void Pcm_free(Pcm *p)
{
    SDL_free(p->amostras);
    p->amostras = NULL;
    p->frames   = 0;
}

/* ---------------------------------------------------------------------------
 * Ciclo de vida
 * ------------------------------------------------------------------------- */
static void SDLCALL gera(void *dado, SDL_AudioStream *stream, int precisa, int total);

bool Audio_init(Audio *a)
{
    a->volume = 1.0f;
    a->ritmo  = 1.0;
    a->estica_anterior  = AUDIO_SEM_PEDACO;
    a->taxa_dispositivo = AUDIO_TAXA;
    a->erro_passo       = a->erro_passo_novo = 1.0;
    /* Hann "periódica": duas janelas deslocadas de meio pedaço somam 1 */
    for (int i = 0; i < ESTICA_JANELA; i++)
        JANELA_HANN[i] = 0.5f - 0.5f * SDL_cosf(2.0f * SDL_PI_F * (float)i / (float)ESTICA_JANELA);

    /* buffer pequeno = menos latência; grande demais = estalos (underrun).
       1024 frames a 48 kHz = 21 ms. Dá para trocar sem recompilar. */
    const char *frames = SDL_getenv("ARKHERO_AUDIO_FRAMES");
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, (frames && *frames) ? frames : "1024");

    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        SDL_Log("[audio] SDL_InitSubSystem(AUDIO) falhou: %s (o jogo segue sem som)", SDL_GetError());
        return false;
    }

    const SDL_AudioSpec spec = { SDL_AUDIO_S16, AUDIO_CANAIS, AUDIO_TAXA };
    a->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!a->stream) {
        SDL_Log("[audio] nao abri o dispositivo: %s (o jogo segue sem som)", SDL_GetError());
        return false;
    }

    SDL_AudioSpec disp;
    SDL_SetAudioStreamGetCallback(a->stream, gera, a);   /* o som é feito quando o dispositivo pede */
    SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(a->stream), &disp, &a->frames_buffer);
    if (disp.freq > 0) a->taxa_dispositivo = disp.freq;
    SDL_strlcpy(a->driver, SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?", sizeof(a->driver));
    SDL_Log("[audio] driver %s, dispositivo %d Hz %d canais, buffer %d frames (%.1f ms)",
            a->driver, disp.freq, disp.channels, a->frames_buffer,
            1000.0 * a->frames_buffer / (disp.freq > 0 ? disp.freq : AUDIO_TAXA));

    /* Os efeitos (o som de erro) vão num segundo dispositivo LÓGICO: cada
       SDL_OpenAudioDeviceStream abre um, e a SDL mistura todos no mesmo
       dispositivo físico. (Ligar um segundo stream ao primeiro não dá: a SDL
       não deixa mexer nas ligações de um dispositivo aberto assim.) Sem ele
       o jogo segue, só sem o som de erro. */
    a->efeito = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (a->efeito) SDL_ResumeAudioStreamDevice(a->efeito);
    else           SDL_Log("[audio] sem stream de efeitos: %s (o jogo segue sem o som de erro)", SDL_GetError());

    /* o stream nasce pausado; ele toca silêncio enquanto não há música */
    SDL_ResumeAudioStreamDevice(a->stream);
    return true;
}

void Audio_quit(Audio *a)
{
    if (a->efeito) SDL_DestroyAudioStream(a->efeito);
    a->efeito = NULL;
    if (a->stream) SDL_DestroyAudioStream(a->stream);   /* fecha o dispositivo junto */
    a->stream = NULL;
    a->pcm    = NULL;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

bool Audio_ok(const Audio *a)
{
    return a->stream != NULL;
}

/* ---------------------------------------------------------------------------
 * Reprodução. Tudo o que a thread do áudio (gera, mais abaixo) lê é mexido
 * aqui com o stream travado: a SDL chama o callback com a mesma trava.
 * ------------------------------------------------------------------------- */

/* volta o esticador ao começo (o primeiro pedaço entra com um esmaecimento de 16 ms) */
static void zera_esticador(Audio *a)
{
    a->estica_anterior = AUDIO_SEM_PEDACO;
    SDL_zeroa(a->estica_cauda);
}

void Audio_play(Audio *a, const Pcm *pcm, const Pcm *const *faixas, int n_faixas, double inicio)
{
    if (!a->stream) return;
    SDL_LockAudioStream(a->stream);
    a->pcm      = pcm;
    a->n_faixas = n_faixas < AUDIO_MAX_FAIXAS ? (n_faixas > 0 ? n_faixas : 0) : AUDIO_MAX_FAIXAS;
    for (int i = 0; i < a->n_faixas; i++) {
        a->faixa[i]       = faixas[i];
        a->faixa_ganho[i] = a->faixa_alvo[i] = 1.0f;
    }
    a->erro_som   = NULL;
    a->erro_ganho = a->erro_alvo = 0.0f;
    a->erro_troca = false;
    a->pausado = false;
    a->saltos  = 0;
    Audio_seek(a, inicio);   /* ainda travado (a trava é recursiva): a thread do áudio nunca vê
                                a música nova com a posição e o esticador da anterior */
    SDL_UnlockAudioStream(a->stream);
    SDL_ResumeAudioStreamDevice(a->stream);
}

/* o que já estava na fila é jogado fora: o próximo frame enviado já é o de t */
void Audio_seek(Audio *a, double t)
{
    if (!a->stream || !a->pcm) return;
    SDL_LockAudioStream(a->stream);
    SDL_ClearAudioStream(a->stream);
    a->pos      = SDL_floor(t * AUDIO_TAXA);
    a->suave_ok = false;
    zera_esticador(a);
    SDL_UnlockAudioStream(a->stream);
}

void Audio_stop(Audio *a)
{
    if (!a->stream) return;
    SDL_LockAudioStream(a->stream);   /* depois daqui, a thread do áudio não lê mais nenhum Pcm */
    SDL_ClearAudioStream(a->stream);
    a->pcm      = NULL;
    a->n_faixas = 0;
    a->erro_som = NULL;
    a->erro_ganho = a->erro_alvo = 0.0f;
    a->erro_troca = false;
    a->pausado  = false;
    SDL_UnlockAudioStream(a->stream);
    SDL_ResumeAudioStreamDevice(a->stream);
}

void Audio_pause(Audio *a, bool pausar)
{
    if (!a->stream || !a->pcm || a->pausado == pausar) return;
    a->pausado  = pausar;
    a->suave_ok = false;   /* na volta, o relógio suave recomeça do cru */
    if (pausar) SDL_PauseAudioStreamDevice(a->stream);
    else        SDL_ResumeAudioStreamDevice(a->stream);
}

/* Trocar a velocidade joga fora o que estava na fila (montado na velocidade
   antiga) e continua do ponto que está tocando agora. */
void Audio_set_speed(Audio *a, double ritmo)
{
    if (ritmo == a->ritmo) return;
    if (a->stream) SDL_LockAudioStream(a->stream);
    const double agora = Audio_raw_time(a);   /* calculado com o ritmo antigo */
    a->ritmo = ritmo;
    Audio_seek(a, agora);
    a->suave_ok = false;
    if (a->stream) SDL_UnlockAudioStream(a->stream);
}

bool Audio_playing(const Audio *a)
{
    return a->pcm != NULL;
}

void Audio_set_volume(Audio *a, float volume)
{
    if (!a->stream || volume == a->volume) return;
    a->volume = volume;
    SDL_SetAudioStreamGain(a->stream, volume);
    if (a->efeito) SDL_SetAudioStreamGain(a->efeito, volume);
}

void Audio_set_track_gain(Audio *a, int faixa, float ganho)
{
    if (!a->stream || faixa < 0 || faixa >= AUDIO_MAX_FAIXAS) return;
    SDL_LockAudioStream(a->stream);
    a->faixa_alvo[faixa] = ganho;
    SDL_UnlockAudioStream(a->stream);
}

/* Uma lista nova (o frenético no lugar dos normais, ou o contrário) vale já:
   o som de agora, se não estiver nela, sai em 40 ms e entra o da lista nova.
   A mesma lista de novo (um erro depois de um acerto) continua o revezamento
   de onde parou. O tom novo vale a partir do próximo som. */
void Audio_error_sounds(Audio *a, const Pcm *const *sons, int n, double passo)
{
    if (!a->stream) return;
    SDL_LockAudioStream(a->stream);
    const Pcm *nova[AUDIO_MAX_ERROS];
    int n_nova = 0;
    for (int i = 0; i < n && n_nova < AUDIO_MAX_ERROS; i++)
        if (sons[i] && sons[i]->amostras && sons[i]->frames > 1) nova[n_nova++] = sons[i];
    bool mesma = n_nova == a->erro_n;
    int agora = -1;   /* onde está, na lista nova, o som que toca agora */
    for (int i = 0; i < n_nova; i++) {
        mesma &= nova[i] == a->erro_lista[i];
        if (a->erro_som && nova[i] == a->erro_som) agora = i;
        a->erro_lista[i] = nova[i];
    }
    a->erro_n = n_nova;
    if (!mesma) a->erro_proximo = agora >= 0 ? (agora + 1) % n_nova : 0;   /* o revezamento segue do de agora */
    a->erro_troca = a->erro_som && agora < 0;   /* a lista voltou antes de ele sair: ele fica */
    a->erro_passo_novo = passo > 0.0 ? passo : 1.0;   /* proximo_erro passa para o erro_passo */
    SDL_UnlockAudioStream(a->stream);
}

void Audio_error_loop(Audio *a, bool tocar)
{
    if (!a->stream) return;
    SDL_LockAudioStream(a->stream);
    a->erro_alvo = tocar ? 1.0f : 0.0f;
    SDL_UnlockAudioStream(a->stream);
}

void Audio_effect(Audio *a, const Pcm *som)
{
    if (!a->efeito || !som->amostras) return;
    SDL_ClearAudioStream(a->efeito);
    SDL_PutAudioStreamData(a->efeito, som->amostras, (int)(som->frames * BYTES_POR_FRAME));
}

/* ---------------------------------------------------------------------------
 * A mistura: a música mais as faixas separadas, cada uma no seu volume.
 * ------------------------------------------------------------------------- */

/* uma amostra de um Pcm, de -1 a 1 (fora dele: silêncio) */
static inline float amostra(const Pcm *p, Sint64 frame, int canal)
{
    if (frame < 0 || frame >= p->frames) return 0.0f;
    return (float)p->amostras[frame * AUDIO_CANAIS + canal] * (1.0f / 32768.0f);
}

/* a música com as faixas, no volume de agora */
static inline float mistura(const Audio *a, Sint64 frame, int canal)
{
    float v = amostra(a->pcm, frame, canal);
    for (int i = 0; i < a->n_faixas; i++)
        if (a->faixa_ganho[i] > 0.0f) v += a->faixa_ganho[i] * amostra(a->faixa[i], frame, canal);
    return v;
}

static inline float mono(const Audio *a, Sint64 frame)
{
    return 0.5f * (mistura(a, frame, 0) + mistura(a, frame, 1));
}

static inline Sint16 para_s16(float v)
{
    v = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
    return (Sint16)(v * 32767.0f + (v >= 0.0f ? 0.5f : -0.5f));
}

/* o volume de cada faixa anda até o pedido, no máximo "passo" por vez */
static void anda_ganhos(Audio *a, float passo)
{
    for (int i = 0; i < a->n_faixas; i++) {
        const float d = a->faixa_alvo[i] - a->faixa_ganho[i];
        a->faixa_ganho[i] += d > passo ? passo : (d < -passo ? -passo : d);
    }
}

#define GANHO_PASSO_FRAME (1.0f / (AUDIO_TAXA * 0.010f))   /* faixa: de 1 a 0 em 10 ms, frame a frame */
#define GANHO_PASSO_PEDACO 0.5f                           /* no esticador: por pedaço (a janela suaviza) */

/* ritmo normal: n frames a partir de pos */
static void mistura_bloco(Audio *a, Sint16 *saida, int n)
{
    const Sint64 pos = (Sint64)a->pos;   /* no ritmo normal, sempre inteiro */
    if (a->n_faixas == 0) {               /* só a música: cópia direta */
        for (int k = 0; k < n; k++) {
            const Sint64 f = pos + k;
            const bool dentro = f >= 0 && f < a->pcm->frames;
            saida[2 * k]     = dentro ? a->pcm->amostras[f * 2]     : 0;
            saida[2 * k + 1] = dentro ? a->pcm->amostras[f * 2 + 1] : 0;
        }
    } else {
        for (int k = 0; k < n; k++) {
            anda_ganhos(a, GANHO_PASSO_FRAME);
            for (int c = 0; c < AUDIO_CANAIS; c++) saida[2 * k + c] = para_s16(mistura(a, pos + k, c));
        }
    }
    a->pos += (double)n;
}

/* ---------------------------------------------------------------------------
 * Velocidade sem mudar o tom (modo prática): WSOLA
 *
 * Tocar mais devagar sem ficar grave é "esticar" a música no tempo. A saída
 * é montada com pedaços curtos da música original (ESTICA_JANELA = 32 ms),
 * cada um sobreposto pela metade ao anterior, somados com uma janela de Hann
 * (um sobe enquanto o outro desce: a soma das duas é 1). A cada pedaço, a
 * saída anda meio pedaço (ESTICA_PASSO), e a leitura da música só
 * ritmo x meio pedaço: a 50%, cada trecho da música entra duas vezes.
 *
 * Somar dois pedaços quaisquer daria um som dobrado ("eco", "batida"). Por
 * isso cada pedaço é procurado num intervalo de ±8 ms (ESTICA_BUSCA) em volta
 * de onde deveria estar, no ponto em que ele mais se parece com o que viria
 * logo depois do anterior: as ondas se encaixam e a soma soa como uma só.
 * "Mais se parece" é a correlação cruzada normalizada, no mono. A procura é
 * em duas passadas, para caber folgada num processador de console: uma
 * grossa (candidatos de 4 em 4 frames, comparando 1 ponto a cada 4) e um
 * acerto fino em volta do melhor (de 2 em 2 frames, 1 ponto a cada 2). É o
 * WSOLA (Verhelst e Roelands, 1993).
 *
 * O relógio segue a posição "nominal" (a que a música teria tocando no ritmo
 * pedido, sem a procura). O que fica preso à saída é o MEIO de cada pedaço
 * (onde a janela vale 1): por isso o pedaço começa meio pedaço x (1 - ritmo)
 * antes da posição nominal, e o meio dele cai onde o relógio diz. Sem isso o
 * som ficaria sempre uns 8 ms de música à frente do relógio, a 50%. O que
 * sobra é simétrico: dentro de um pedaço, o som fica até ~4 ms (a 50%) à frente
 * ou atrás, mais a procura (±8 ms), que oscila em volta do certo.
 *
 * O esticador lê a mistura (a música com as faixas, no volume delas): o volume
 * de uma faixa muda de um pedaço para o outro, e a janela faz a transição.
 * ------------------------------------------------------------------------- */

/* correlação entre a referência e um candidato, com "passo" de 1 (todos os
   pontos) ou 2 (um sim, um não). Quatro somas separadas: o processador não
   precisa esperar uma conta terminar para começar a próxima. */
static float correlacao(const float *ref, const float *c, int n, int passo)
{
    float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
    for (int k = 0; k + 3 * passo < n; k += 4 * passo) {
        s0 += ref[k] * c[k];
        s1 += ref[k + passo] * c[k + passo];
        s2 += ref[k + 2 * passo] * c[k + 2 * passo];
        s3 += ref[k + 3 * passo] * c[k + 3 * passo];
    }
    return (s0 + s1) + (s2 + s3);
}

/* Onde começar o pedaço (perto de "nominal") para ele continuar o anterior. */
static Sint64 encaixe(Audio *a, Sint64 nominal)
{
    const int nr = ESTICA_PASSO / 2;                  /* pontos comparados, de 2 em 2 frames */
    const int nd = ESTICA_BUSCA;                      /* candidatos: nominal-BUSCA .. nominal+BUSCA, de 2 em 2 */

    /* a referência: o que viria logo depois da metade do pedaço anterior */
    const Sint64 alvo = a->estica_anterior + ESTICA_PASSO;
    float energia_ref = 0.0f;
    for (int k = 0; k < nr; k++) {
        a->estica_ref[k] = mono(a, alvo + 2 * k);
        energia_ref += a->estica_ref[k] * a->estica_ref[k];
    }
    if (energia_ref < 1e-6f) return nominal;          /* silêncio: qualquer lugar serve */

    /* a região da procura, de 2 em 2 frames, e a soma acumulada dos quadrados
       (a energia de cada candidato sai de uma subtração) */
    const Sint64 ini = nominal - ESTICA_BUSCA;
    a->estica_acum[0] = 0.0f;
    for (int k = 0; k < nd + nr + 1; k++) {
        const float v = mono(a, ini + 2 * k);
        a->estica_busca[k]    = v;
        a->estica_acum[k + 1] = a->estica_acum[k] + v * v;
    }

    /* 1) grossa: candidatos de 2 em 2 (4 frames), metade dos pontos */
    int   melhor = nd / 2;                            /* sem nada melhor: o nominal */
    float melhor_nota = -1e30f;
    for (int d = 0; d <= nd; d += 2) {
        const float energia = a->estica_acum[d + nr] - a->estica_acum[d];
        const float nota = correlacao(a->estica_ref, a->estica_busca + d, nr, 2) /
                           SDL_sqrtf(energia > 1e-9f ? energia : 1e-9f);
        if (nota > melhor_nota) { melhor_nota = nota; melhor = d; }
    }
    /* 2) fina: os vizinhos do melhor, com todos os pontos */
    const int grosso = melhor;
    melhor_nota = -1e30f;
    for (int d = grosso - 1; d <= grosso + 1; d++) {
        if (d < 0 || d > nd) continue;
        const float energia = a->estica_acum[d + nr] - a->estica_acum[d];
        const float nota = correlacao(a->estica_ref, a->estica_busca + d, nr, 1) /
                           SDL_sqrtf(energia > 1e-9f ? energia : 1e-9f);
        if (nota > melhor_nota) { melhor_nota = nota; melhor = d; }
    }
    return ini + 2 * (Sint64)melhor;
}

/* um pedaço: ESTICA_PASSO frames de saída */
static void estica(Audio *a, Sint16 *saida)
{
    anda_ganhos(a, GANHO_PASSO_PEDACO);
    const Sint64 nominal = (Sint64)SDL_floor(a->pos - ESTICA_PASSO * (1.0 - a->ritmo));   /* o meio no lugar */
    const Sint64 s = a->estica_anterior == AUDIO_SEM_PEDACO ? nominal : encaixe(a, nominal);

    for (int i = 0; i < ESTICA_PASSO; i++) {
        const float sobe = JANELA_HANN[i], desce = JANELA_HANN[ESTICA_PASSO + i];
        for (int c = 0; c < AUDIO_CANAIS; c++) {
            saida[i * AUDIO_CANAIS + c] = para_s16(a->estica_cauda[i * AUDIO_CANAIS + c] + mistura(a, s + i, c) * sobe);
            a->estica_cauda[i * AUDIO_CANAIS + c] = mistura(a, s + ESTICA_PASSO + i, c) * desce;
        }
    }
    a->estica_anterior = s;
    a->pos += ESTICA_PASSO * a->ritmo;
}

/* ---------------------------------------------------------------------------
 * O som de erro, por cima do que já saiu da mistura (e do esticador: ele não
 * muda de velocidade com a prática). Os sons da lista se revezam enquanto o
 * jogo pede: quando um acaba, entra o próximo. Entra em 5 ms e sai em 40 ms,
 * sem estalo, e o fim do pedido vale no meio de um som. Os WAVs não começam
 * nem acabam no zero: cada som entra e sai em 3 ms nas pontas, para a emenda
 * de um no outro não estalar.
 * ------------------------------------------------------------------------- */
#define ERRO_VOLUME  0.7f                               /* em relação à música */
#define ERRO_ENTRA   (1.0f / (AUDIO_TAXA * 0.005f))
#define ERRO_SAI     (1.0f / (AUDIO_TAXA * 0.040f))
#define ERRO_BORDA   (AUDIO_TAXA * 0.003)               /* frames do som */

static void proximo_erro(Audio *a)
{
    a->erro_troca = false;
    if (a->erro_n <= 0) { a->erro_som = NULL; return; }
    a->erro_som = a->erro_lista[a->erro_proximo % a->erro_n];
    a->erro_proximo = (a->erro_proximo + 1) % a->erro_n;
    a->erro_pos   = 0.0;
    a->erro_passo = a->erro_passo_novo;
    a->erro_vezes++;
}

static void voz_do_erro(Audio *a, Sint16 *saida, int n)
{
    for (int k = 0; k < n; k++) {
        if (!a->erro_som) {
            if (a->erro_alvo <= 0.0f || a->erro_n == 0) return;
            proximo_erro(a);
        }
        const float alvo = a->erro_troca ? 0.0f : a->erro_alvo;   /* trocando de lista: este sai */
        if (alvo > a->erro_ganho) a->erro_ganho = SDL_min(alvo, a->erro_ganho + ERRO_ENTRA);
        else                      a->erro_ganho = SDL_max(alvo, a->erro_ganho - ERRO_SAI);
        if (a->erro_ganho <= 0.0f) {      /* acabou de sair */
            a->erro_som = NULL;
            if (!a->erro_troca) return;
            a->erro_troca = false;        /* saiu para a troca: no mesmo frame, entra o da lista nova */
            k--;
            continue;
        }
        const Pcm *e = a->erro_som;
        const Sint64 i = (Sint64)a->erro_pos;
        const float  f = (float)(a->erro_pos - (double)i);   /* entre duas amostras (tom trocado) */
        const double resta = (double)(e->frames - 1) - a->erro_pos;
        const float  borda = (float)SDL_min(1.0, SDL_min(a->erro_pos, resta) / ERRO_BORDA);
        for (int c = 0; c < AUDIO_CANAIS; c++) {
            const float v = amostra(e, i, c) * (1.0f - f) + amostra(e, i + 1, c) * f;
            saida[2 * k + c] = para_s16((float)saida[2 * k + c] * (1.0f / 32768.0f)
                                        + v * borda * a->erro_ganho * ERRO_VOLUME);
        }
        a->erro_pos += a->erro_passo;
        if (a->erro_pos >= (double)(e->frames - 1)) {
            a->erro_som = NULL;
            if (a->erro_alvo > 0.0f) proximo_erro(a);   /* ainda errando: o próximo da lista */
            else { a->erro_ganho = 0.0f; a->erro_troca = false; }   /* acabou na saída: o próximo entra do zero */
        }
    }
}

/* ---------------------------------------------------------------------------
 * A thread do áudio: o dispositivo pede "precisa" bytes, e eles são feitos
 * agora. Primeiro o silêncio inicial (pos negativo), depois a música, depois
 * silêncio de novo: o relógio continua andando depois do fim (o jogo precisa
 * disso para chegar à tela de resultado). Com o stream travado pela SDL.
 * ------------------------------------------------------------------------- */
static void SDLCALL gera(void *dado, SDL_AudioStream *stream, int precisa, int total)
{
    (void)total;
    Audio *a = dado;
    if (!a->pcm || precisa <= 0) return;   /* nada tocando: a SDL manda silêncio */
    Sint16 bloco[BLOCO_MAX * AUDIO_CANAIS];   /* cabe um bloco do ritmo normal ou um pedaço do esticador */
    for (int feitos = 0; feitos < precisa;) {
        int n;
        if (a->ritmo != 1.0) {
            estica(a, bloco);
            n = ESTICA_PASSO;
        } else {
            n = BLOCO;
            mistura_bloco(a, bloco, n);
        }
        voz_do_erro(a, bloco, n);
        if (!SDL_PutAudioStreamData(stream, bloco, n * BYTES_POR_FRAME)) break;
        feitos += n * BYTES_POR_FRAME;
    }
}

/* ---------------------------------------------------------------------------
 * O relógio
 *
 * Cru: posição dos frames enviados - frames ainda na fila - buffer do
 * dispositivo. Ele anda em degraus (o dispositivo puxa um buffer inteiro de
 * cada vez, ~21 ms). A fila e o buffer contam frames de SAÍDA (o buffer, na
 * taxa do dispositivo, que pode ser 44,1 kHz): com o ritmo trocado, cada um
 * vale ritmo frames da música.
 * Suave: anda com o relógio do sistema entre os degraus e é puxado aos
 * poucos para o cru, que é quem manda a longo prazo (ARQUITETURA 5.3).
 * ------------------------------------------------------------------------- */
double Audio_raw_time(const Audio *a)
{
    if (!a->stream || !a->pcm) return 0.0;
    SDL_LockAudioStream(a->stream);   /* pos e a fila, do mesmo instante */
    const Sint64 na_fila = SDL_GetAudioStreamQueued(a->stream) / BYTES_POR_FRAME;
    const double buffer  = (double)a->frames_buffer * AUDIO_TAXA / a->taxa_dispositivo;
    const double t = (a->pos - ((double)na_fila + buffer) * a->ritmo) / AUDIO_TAXA;
    SDL_UnlockAudioStream(a->stream);
    return t;
}

double Audio_song_time(Audio *a, Uint64 agora_ns)
{
    const double cru = Audio_raw_time(a);
    if (!a->suave_ok || a->pausado) {
        a->t_suave   = cru;
        a->ultimo_ns = agora_ns;
        a->suave_ok  = !a->pausado;
        return cru;
    }

    a->t_suave  += (double)(agora_ns - a->ultimo_ns) / 1e9 * a->ritmo;
    a->ultimo_ns = agora_ns;

    const double erro = cru - a->t_suave;
    if (SDL_fabs(erro) > SUAVE_SALTO) {                      /* longe demais: pula */
        a->t_suave = cru;
        a->saltos++;
    } else {
        a->t_suave += erro * SUAVE_CORRECAO;
    }
    return a->t_suave;
}

/* ---------------------------------------------------------------------------
 * Metrônomo: senoide curta com decaimento; acento mais agudo e mais forte.
 * ------------------------------------------------------------------------- */
#define CLIQUE_FRAMES (AUDIO_TAXA / 40)   /* 25 ms */

bool Audio_make_clicks(Pcm *saida, const double *tempo, const bool *forte, int n, double duracao)
{
    saida->frames   = (Sint64)(duracao * AUDIO_TAXA);
    saida->amostras = SDL_calloc((size_t)saida->frames * AUDIO_CANAIS, sizeof(Sint16));
    if (!saida->amostras) { saida->frames = 0; return false; }

    for (int i = 0; i < n; i++) {
        const Sint64 inicio = (Sint64)(tempo[i] * AUDIO_TAXA);
        const float  freq   = forte[i] ? 1500.0f : 1000.0f;
        const float  amp    = forte[i] ? 0.55f : 0.35f;
        for (Sint64 k = 0; k < CLIQUE_FRAMES && inicio + k < saida->frames; k++) {
            if (inicio + k < 0) continue;
            const float tt  = (float)k / AUDIO_TAXA;
            const float env = 1.0f - (float)k / CLIQUE_FRAMES;          /* decai até zero */
            const Sint16 v  = (Sint16)(32767.0f * amp * env * env * SDL_sinf(2.0f * SDL_PI_F * freq * tt));
            saida->amostras[(inicio + k) * 2]     = v;
            saida->amostras[(inicio + k) * 2 + 1] = v;
        }
    }
    return true;
}

/* ---------------------------------------------------------------------------
 * Som de erro: a "nota errada". Dois dentes de serra (todos os harmônicos:
 * soa áspero, como corda) a um semitom de distância (a dissonância é que
 * diz "errou"), caindo um pouco de altura, mais um chiado agudo no ataque (a
 * palheta raspando). O conteúdo fica entre 200 Hz e alguns kHz, onde o ouvido
 * e os alto-falantes pequenos (o do R36S) escutam por cima da música.
 * ------------------------------------------------------------------------- */
#define ERRO_SEGUNDOS 0.22f

bool Audio_make_miss(Pcm *saida, float grave)
{
    saida->frames   = (Sint64)(ERRO_SEGUNDOS * AUDIO_TAXA);
    saida->amostras = SDL_calloc((size_t)saida->frames * AUDIO_CANAIS, sizeof(Sint16));
    if (!saida->amostras) { saida->frames = 0; return false; }

    const float f0 = 196.0f * grave;   /* sol (G3) na guitarra; o baixo, uma oitava abaixo */
    Uint32 semente = 12345;
    float  fase1 = 0.0f, fase2 = 0.0f, anterior = 0.0f;
    for (Sint64 k = 0; k < saida->frames; k++) {
        const float t    = (float)k / AUDIO_TAXA;
        const float env  = SDL_min(1.0f, t / 0.002f) * SDL_expf(-t * 14.0f);   /* ataque de 2 ms */
        const float cai  = 1.0f - 0.25f * t / ERRO_SEGUNDOS;                    /* o tom cai um pouco */
        fase1 += f0 * cai / AUDIO_TAXA;
        fase2 += f0 * 1.06f * cai / AUDIO_TAXA;                                 /* um semitom acima */
        fase1 -= SDL_floorf(fase1);
        fase2 -= SDL_floorf(fase2);
        const float serra = (2.0f * fase1 - 1.0f) + (2.0f * fase2 - 1.0f);

        semente = semente * 1664525u + 1013904223u;                           /* ruído branco barato */
        const float branco = (float)(semente >> 8) / 8388608.0f - 1.0f;       /* -1..1 */
        const float agudo  = branco - anterior;                               /* passa-alta: só o chiado */
        anterior = branco;

        const float v = env * 0.40f * serra + 0.30f * agudo * SDL_expf(-t * 60.0f);
        const Sint16 amostra = (Sint16)(32767.0f * SDL_clamp(v, -1.0f, 1.0f));
        saida->amostras[k * 2]     = amostra;
        saida->amostras[k * 2 + 1] = amostra;
    }
    return true;
}
