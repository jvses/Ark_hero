/* Ark Hero: o ponto de encontro dos módulos.
 *
 * Só este arquivo conhece o App inteiro. Cada módulo recebe só o pedaço que é
 * dele, e é aqui que a plataforma (video, input, audio, arquivos) e o jogo
 * (game, draw) se ligam.
 *
 * Um frame (SDL_AppIterate), sempre nesta ordem:
 *   1. tempo   2. entrada   3. som e relógio   4. lógica   5. pedidos   6. desenho */

#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "draw/draw.h"
#include "game/game.h"
#include "game/songini.h"
#include "game/texto.h"
#include "platform/audio.h"
#include "platform/carregador.h"
#include "platform/input.h"
#include "platform/musica.h"
#include "platform/pasta.h"
#include "platform/video.h"

typedef enum { SOM_NADA, SOM_PARTIDA, SOM_TESTE } OQueToca;

/* as faixas que vão à parte numa carga (separacao_para) */
typedef struct {
    int      n_saidas;                              /* 1 (só a música) + as separadas */
    int      arquivo[AUDIO_MAX_FAIXAS];             /* o arquivo (índice em Musica.faixas) de cada separada */
    int      faixa_do_jogador[GAME_MAX_JOGADORES];  /* a faixa separada de cada jogador (-1 = nenhuma) */
    unsigned assinatura;                            /* um bit por arquivo separado: duas cargas iguais têm a mesma */
} Separacao;

/* os botões do input vão direto para o game: os dois contam os mesmos jogadores */
SDL_COMPILE_TIME_ASSERT(jogadores, INPUT_MAX_JOGADORES == GAME_MAX_JOGADORES);

/* um recorde salvo: a chave identifica a música mesmo se ela mudar de pasta */
typedef struct Recorde {
    char chave[200];
    long pontos;
    int  instr, dif, pct;
    bool fc;
    char nome[24];                /* de quem é ("" = convidado) */
} Recorde;

typedef struct {
    Video  video;
    Input  input;
    Audio  audio;
    Draw   draw;
    Game   game;

    /* as músicas encontradas, na mesma ordem de game.musicas */
    Musica   *musicas;
    int       n_musicas;
    Varredura varredura;          /* procura as pastas numa thread */

    /* arquivos de dados, no PrefPath (no console: ports/arkhero/conf/arkhero/) */
    char      arquivo_opcoes[512];
    char      arquivo_recordes[512];
    char      arquivo_contas[512];
    struct Recorde *recordes;     /* o recordes.txt inteiro na memória */
    int       n_recordes, cap_recordes;

    /* o que o log registra de cada partida */
    bool   logando;
    int    partida_logada;
    int    frames_lentos;         /* frames com mais de 25 ms durante a partida */
    int    sons_erro;             /* vezes que o som de erro tocou */

    /* som */
    OQueToca   tocando;
    int        partida_tocando;   /* g->partida que está tocando (para saber quando recomeçar) */
    int        salto_feito;       /* o último g->salto que o áudio já acompanhou */

    int        vsync_pedido;      /* a opção de vsync já aplicada no renderer (-1 = nenhuma ainda) */
    Pcm        cliques;           /* metrônomo, para a demonstração (ou se o áudio falhar) */
    Pcm        som_erro[INSTR_N]; /* o "engasgo" gerado por código: a reserva, se os arquivos de som faltarem */
    Pcm        erro_wav[4];       /* os sons de erro (assets/sounds): 9, 10 e 11 se revezam; 13, o frenético */
    int        n_erro_wav;        /* quantos abriram */
    int        erro_modo;         /* o som de erro pedido ao áudio agora (ERRO_SOM_*) */
    Instrumento erro_instr;
    Carregador carga;             /* decodifica uma música numa thread */
    int        carga_indice;      /* qual música está sendo decodificada */
    Separacao  carga_sep;         /* ...e com quais faixas à parte */
    int        sep_nao_coube;     /* a música que, com as faixas à parte, não coube na memória (-1 = nenhuma)... */
    int        sep_nao_coube_saidas;   /* ...com quantas saídas (com menos, pode caber: tenta) */
    Pcm        pcm;               /* a última música decodificada (sem as faixas separadas) */
    Pcm        faixas[AUDIO_MAX_FAIXAS];   /* as faixas separadas dela */
    Separacao  sep;               /* quais são, e de qual jogador é cada uma */
    int        pcm_indice;        /* qual é (-1 = nenhuma) */

    char       pasta_idiomas[512];   /* assets/lang/, ao lado do executável */

    /* textos da tela de teste de áudio (ela usa a primeira música) */
    char info_musica[160], info_faixas[256], info_carga[160];

    Uint64 ultimo_ns;
    bool   sair;
} App;

static void libera_faixas(App *app);
static void para_som(App *app);

/* ---------------------------------------------------------------------------
 * Opções e recordes: arquivos de texto no PrefPath. O game converte as
 * opções (Opcoes_read/write); os recordes são uma linha por música:
 *     chave|pontos|dificuldade|porcentagem|full combo|instrumento|nome
 * (o instrumento e o nome vieram depois: sem eles, guitarra e convidado) 
 * ------------------------------------------------------------------------- */
/* primeira vez: o idioma do sistema, se houver a tradução; senão o inglês */
static void idioma_do_sistema(App *app)
{
    Game *g = &app->game;
    int n = 0;
    SDL_Locale **locais = SDL_GetPreferredLocales(&n);
    const char *achado = NULL;
    for (int i = 0; i < n && !achado; i++)
        for (int k = 0; k < g->n_idiomas && !achado; k++)
            if (SDL_strcmp(locais[i]->language, g->idiomas[k]) == 0) achado = g->idiomas[k];
    if (!achado)
        for (int k = 0; k < g->n_idiomas && !achado; k++)
            if (SDL_strcmp(g->idiomas[k], "en") == 0) achado = g->idiomas[k];
    SDL_Log("[idioma] primeira vez: %s (sistema: %s)", achado ? achado : g->opcoes.idioma,
            n > 0 ? locais[0]->language : "?");
    if (achado) SDL_strlcpy(g->opcoes.idioma, achado, sizeof(g->opcoes.idioma));
    SDL_free(locais);
}

static void carrega_opcoes(App *app)
{
    size_t tam = 0;
    char *texto = SDL_LoadFile(app->arquivo_opcoes, &tam);
    if (!texto) {   /* primeira vez: ficam os padrões */
        idioma_do_sistema(app);
        return;
    }
    Opcoes_read(&app->game.opcoes, texto, tam);
    SDL_free(texto);
    Game_songs_done(&app->game);   /* o modo de organizar pode ter mudado */
    SDL_Log("[arkhero] opcoes carregadas de %s", app->arquivo_opcoes);
}

static void salva_opcoes(App *app)
{
    char texto[512];
    const int n = Opcoes_write(&app->game.opcoes, texto, sizeof(texto));
    if (n > 0 && !SDL_SaveFile(app->arquivo_opcoes, texto, (size_t)n))
        SDL_Log("[arkhero] nao salvei as opcoes: %s", SDL_GetError());
}

/* ---------------------------------------------------------------------------
 * Idiomas: um arquivo por idioma em assets/lang/ (game/texto.h). O português
 * é o embutido: os textos do próprio código.
 * ------------------------------------------------------------------------- */
static int compara_nome(const void *x, const void *y)
{
    return SDL_strcmp(*(char *const *)x, *(char *const *)y);
}

/* os arquivos <codigo>.txt da pasta, em ordem, para a opção "Idioma" */
static void lista_idiomas(App *app)
{
    int n = 0;
    char **arquivos = SDL_GlobDirectory(app->pasta_idiomas, "*.txt", 0, &n);
    if (!arquivos) {
        SDL_Log("[idioma] sem a pasta %s: so portugues", app->pasta_idiomas);
        return;
    }
    SDL_qsort(arquivos, (size_t)n, sizeof(char *), compara_nome);
    for (int i = 0; i < n; i++) {
        char caminho[640], codigo[16], nome[32];
        SDL_snprintf(caminho, sizeof(caminho), "%s%s", app->pasta_idiomas, arquivos[i]);
        SDL_strlcpy(codigo, arquivos[i], sizeof(codigo));
        char *ponto = SDL_strrchr(codigo, '.');
        if (ponto) *ponto = '\0';
        if (SDL_strcmp(codigo, "pt") == 0) continue;   /* o português já é o embutido */
        size_t tam = 0;
        char *texto = SDL_LoadFile(caminho, &tam);
        if (!texto) continue;
        if (!Texto_nome(texto, tam, nome, sizeof(nome))) SDL_strlcpy(nome, codigo, sizeof(nome));
        SDL_free(texto);
        Game_add_language(&app->game, codigo, nome);
    }
    SDL_free(arquivos);
    SDL_Log("[idioma] %d idioma(s) em %s", app->game.n_idiomas, app->pasta_idiomas);
}

/* carrega o idioma das opções (o português não tem arquivo) */
static void aplica_idioma(App *app)
{
    const char *codigo = app->game.opcoes.idioma;
    if (!codigo[0] || SDL_strcmp(codigo, "pt") == 0) {
        Texto_limpa();
        return;
    }
    char caminho[640];
    SDL_snprintf(caminho, sizeof(caminho), "%s%s.txt", app->pasta_idiomas, codigo);
    size_t tam = 0;
    char *texto = SDL_LoadFile(caminho, &tam);
    if (!texto) {
        SDL_Log("[idioma] nao li %s: %s (fica o portugues)", caminho, SDL_GetError());
        Texto_limpa();
        return;
    }
    char nome[32];
    int ignoradas = 0;
    const int n = Texto_carrega(texto, tam, nome, sizeof(nome), &ignoradas);
    SDL_free(texto);
    SDL_Log("[idioma] %s (%s): %d texto(s)%s", nome[0] ? nome : codigo, codigo, n,
            ignoradas ? ", alguns ignorados (os %d/%s da traducao nao batem com os do original)" : "");
}

static Recorde *acha_recorde(App *app, const char *chave)
{
    for (int i = 0; i < app->n_recordes; i++)
        if (SDL_strcmp(app->recordes[i].chave, chave) == 0) return &app->recordes[i];
    return NULL;
}

static Recorde *novo_recorde(App *app, const char *chave)
{
    if (app->n_recordes >= app->cap_recordes) {
        const int cap = app->cap_recordes ? app->cap_recordes * 2 : 64;
        Recorde *novo = SDL_realloc(app->recordes, sizeof(Recorde) * (size_t)cap);
        if (!novo) return NULL;
        app->recordes     = novo;
        app->cap_recordes = cap;
    }
    Recorde *r = &app->recordes[app->n_recordes++];
    SDL_zerop(r);
    SDL_strlcpy(r->chave, chave, sizeof(r->chave));
    return r;
}

static void carrega_recordes(App *app)
{
    size_t tam = 0;
    char *texto = SDL_LoadFile(app->arquivo_recordes, &tam);
    if (!texto) return;
    char *fim = NULL;
    for (char *linha = SDL_strtok_r(texto, "\r\n", &fim); linha; linha = SDL_strtok_r(NULL, "\r\n", &fim)) {
        if (linha[0] == '#') continue;
        char *campo = NULL;
        const char *chave = SDL_strtok_r(linha, "|", &campo);
        const char *pontos = SDL_strtok_r(NULL, "|", &campo);
        const char *dif = SDL_strtok_r(NULL, "|", &campo);
        const char *pct = SDL_strtok_r(NULL, "|", &campo);
        const char *fc = SDL_strtok_r(NULL, "|", &campo);
        const char *instr = SDL_strtok_r(NULL, "|", &campo);
        const char *nome = SDL_strtok_r(NULL, "|", &campo);
        if (!chave || !pontos || !dif || !pct || !fc) continue;
        Recorde *r = novo_recorde(app, chave);
        if (!r) break;
        r->pontos = SDL_strtol(pontos, NULL, 10);
        r->instr  = instr ? SDL_atoi(instr) : INSTR_GUITARRA;
        if (nome) SDL_strlcpy(r->nome, nome, sizeof(r->nome));
        r->dif    = SDL_atoi(dif);
        r->pct    = SDL_atoi(pct);
        r->fc     = SDL_atoi(fc) != 0;
    }
    SDL_free(texto);
    SDL_Log("[arkhero] %d recorde(s) em %s", app->n_recordes, app->arquivo_recordes);
}

static void salva_recordes(App *app)
{
    size_t cap = 128 + (size_t)app->n_recordes * 240, n = 0;
    char *texto = SDL_malloc(cap);
    if (!texto) return;
    n += (size_t)SDL_snprintf(texto, cap, "# Ark Hero - recordes: chave|pontos|dificuldade|porcentagem|full combo|instrumento|nome\n");
    for (int i = 0; i < app->n_recordes && n < cap; i++) {
        const Recorde *r = &app->recordes[i];
        n += (size_t)SDL_snprintf(texto + n, cap - n, "%s|%ld|%d|%d|%d|%d|%s\n", r->chave, r->pontos, r->dif, r->pct,
                                  r->fc, r->instr, r->nome);
    }
    if (n > cap) n = cap;
    if (!SDL_SaveFile(app->arquivo_recordes, texto, n)) SDL_Log("[arkhero] nao salvei os recordes: %s", SDL_GetError());
    SDL_free(texto);
}

/* ---------------------------------------------------------------------------
 * Contas: os nomes dos jogadores, um por linha, em jogadores.txt (o
 * convidado não está no arquivo: ele é do jogo).
 * ------------------------------------------------------------------------- */
static void carrega_contas(App *app)
{
    size_t tam = 0;
    char *texto = SDL_LoadFile(app->arquivo_contas, &tam);
    if (!texto) return;
    char *fim = NULL;
    for (char *linha = SDL_strtok_r(texto, "\r\n", &fim); linha; linha = SDL_strtok_r(NULL, "\r\n", &fim))
        if (linha[0] != '#' && linha[0] != '|') Game_add_account(&app->game, linha);
    SDL_free(texto);
    SDL_Log("[arkhero] %d conta(s) em %s", app->game.n_contas, app->arquivo_contas);
}

static void salva_contas(App *app)
{
    const Game *g = &app->game;
    char texto[GAME_MAX_CONTAS * GAME_NOME + 64];
    int n = SDL_snprintf(texto, sizeof(texto), "# Ark Hero - jogadores (um nome por linha)\n");
    for (int i = 0; i < g->n_contas && n < (int)sizeof(texto); i++)
        n += SDL_snprintf(texto + n, sizeof(texto) - (size_t)n, "%s\n", g->contas[i]);
    if (n > (int)sizeof(texto)) n = (int)sizeof(texto);
    if (!SDL_SaveFile(app->arquivo_contas, texto, (size_t)n)) SDL_Log("[arkhero] nao salvei as contas: %s", SDL_GetError());
}

/* chave: título|artista|charter em minúsculas. Sobrevive a mudar a pasta de lugar */
static void monta_chave(char *chave, size_t n, const SongIni *ini)
{
    SDL_snprintf(chave, n, "%s/%s/%s", ini->nome, ini->artista, ini->charter);
    for (char *c = chave; *c; c++) {
        if (*c == '|') *c = '/';
        else if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
    }
}

/* ---------------------------------------------------------------------------
 * Músicas. A thread da varredura acha as pastas e lê os song.ini; aqui o
 * texto é interpretado (SongIni_parse, do game), a lista é ordenada pelo
 * título e entregue ao game.
 * ------------------------------------------------------------------------- */
typedef struct {
    int     i;
    SongIni ini;
} Ordem;

static int compara_titulo(const void *x, const void *y)
{
    const Ordem *a = x, *b = y;
    const int c = SDL_strcasecmp(a->ini.nome, b->ini.nome);
    return c ? c : SDL_strcasecmp(a->ini.artista, b->ini.artista);
}

static void textos_do_teste(App *app)
{
    app->info_musica[0] = app->info_faixas[0] = '\0';
    if (app->n_musicas == 0) return;
    const InfoMusica *info = &app->game.musicas[0];
    if (info->artista[0]) SDL_snprintf(app->info_musica, sizeof(app->info_musica), "%s - %s", info->titulo, info->artista);
    else                  SDL_strlcpy(app->info_musica, info->titulo, sizeof(app->info_musica));
    for (int i = 0; i < app->musicas[0].n_faixas; i++) {
        SDL_strlcat(app->info_faixas, app->musicas[0].faixas[i], sizeof(app->info_faixas));
        SDL_strlcat(app->info_faixas, "  ", sizeof(app->info_faixas));
    }
}

static int acha_pasta(const Musica *lista, int n, const char *pasta)
{
    for (int i = 0; i < n; i++)
        if (SDL_strcmp(lista[i].pasta, pasta) == 0) return i;
    return -1;
}

/* a varredura terminou: troca a lista. Só quando é seguro (fora da partida,
 * da preparação e de uma carga), porque os índices mudam. */
static void aplica_varredura(App *app)
{
    Game *g = &app->game;
    if (Varredura_state(&app->varredura) != VARRE_PRONTO) return;
    if (g->tela == TELA_PREPARAR || g->tela == TELA_CARREGANDO || g->tela == TELA_PRATICA || g->tela == TELA_JOGO) return;
    /* nem com uma carga andando ou pronta para recolher: o índice dela mudaria */
    const EstadoCarga carga = Carregador_state(&app->carga);
    if (carga == CARGA_ANDANDO || carga == CARGA_PRONTO) return;

    const Varredura *v = &app->varredura;
    const int pastas = v->pastas, sem_audio = v->sem_audio;
    const double seg = v->segundos;
    Musica *nova = NULL;
    int n = 0;
    Varredura_take(&app->varredura, &nova, &n);

    /* interpreta os song.ini e ordena pelo título */
    Ordem *ordem = SDL_malloc(sizeof(Ordem) * (size_t)(n > 0 ? n : 1));
    Musica *ordenada = SDL_malloc(sizeof(Musica) * (size_t)(n > 0 ? n : 1));
    if (!ordem || !ordenada) {
        SDL_free(ordem); SDL_free(ordenada);
        Musica_free_list(nova, n);
        SDL_Log("[musica] sem memoria para a lista de musicas");
        return;
    }
    for (int i = 0; i < n; i++) {
        ordem[i].i = i;
        if (!nova[i].ini_texto || !SongIni_parse(nova[i].ini_texto, nova[i].ini_tam, &ordem[i].ini))
            ordem[i].ini = (SongIni){0};
        if (!ordem[i].ini.nome[0]) SDL_strlcpy(ordem[i].ini.nome, nova[i].nome, sizeof(ordem[i].ini.nome));
        SDL_free(nova[i].ini_texto);   /* já foi interpretado: libera a memória */
        nova[i].ini_texto = NULL;
    }
    SDL_qsort(ordem, (size_t)n, sizeof(Ordem), compara_titulo);
    for (int i = 0; i < n; i++) ordenada[i] = nova[ordem[i].i];
    SDL_free(nova);

    /* a música decodificada e a selecionada continuam valendo, nas posições novas */
    char pcm_pasta[512] = "", sel_pasta[512] = "";
    if (app->pcm_indice >= 0 && app->pcm_indice < app->n_musicas)
        SDL_strlcpy(pcm_pasta, app->musicas[app->pcm_indice].pasta, sizeof(pcm_pasta));
    const int sel = g->sel[TELA_MUSICAS] - 1;   /* o item 0 é a demonstração */
    if (sel >= 0 && sel < app->n_musicas) SDL_strlcpy(sel_pasta, app->musicas[sel].pasta, sizeof(sel_pasta));

    Musica_free_list(app->musicas, app->n_musicas);
    app->musicas    = ordenada;
    app->n_musicas  = n;
    app->pcm_indice = pcm_pasta[0] ? acha_pasta(ordenada, n, pcm_pasta) : -1;
    app->sep_nao_coube = -1;   /* os índices mudaram */
    if (app->pcm_indice < 0) {   /* a pasta dela sumiu (o teste de áudio pode estar tocando) */
        if (app->tocando != SOM_NADA) para_som(app);   /* a thread do áudio não pode ler o que vai ser liberado */
        Pcm_free(&app->pcm);
        libera_faixas(app);
        app->info_carga[0] = '\0';
    }

    Game_clear_songs(g);
    for (int i = 0; i < n; i++) {
        Game_add_song(g, &ordem[i].ini, ordenada[i].nome, ordenada[i].grupo);
        monta_chave(ordenada[i].chave, sizeof(ordenada[i].chave), &ordem[i].ini);
        const Recorde *r = acha_recorde(app, ordenada[i].chave);
        if (r) Game_set_record(g, i, r->pontos, r->nome, r->instr, r->dif, r->pct, r->fc);
    }
    Game_songs_done(g);
    g->musica = -1;
    if (sel_pasta[0]) {
        const int novo = acha_pasta(ordenada, n, sel_pasta);
        if (novo >= 0) g->sel[TELA_MUSICAS] = novo + 1;
    }
    SDL_free(ordem);
    textos_do_teste(app);

    int mid = 0;
    for (int i = 0; i < n; i++) mid += SDL_strcasecmp(ordenada[i].chart, "notes.mid") == 0;
    SDL_Log("[musica] %d musica(s) em %.2f s (%d com .chart, %d com .mid; %d pastas olhadas; "
            "%d com chart mas sem audio suportado)", n, seg, n - mid, mid, pastas, sem_audio);
}

/* o jogo escolheu uma música: ler o notes.chart e entregar o texto a ele */
static void abre_musica(App *app, int i)
{
    if (i < 0 || i >= app->n_musicas) return;
    char caminho[600];
    Musica_path(&app->musicas[i], app->musicas[i].chart, caminho, sizeof(caminho));
    size_t tam = 0;
    char *texto = SDL_LoadFile(caminho, &tam);
    if (!texto) {
        SDL_Log("[musica] nao li %s: %s", caminho, SDL_GetError());
        return;
    }
    const Uint64 inicio = SDL_GetTicksNS();
    const bool ok = Game_open_chart(&app->game, texto, tam);
    SDL_free(texto);
    if (!ok) {
        SDL_Log("[musica] %s: chart invalido", app->musicas[i].nome);
        return;
    }
    const ArquivoChart *a = &app->game.arquivo;
    SDL_Log("[musica] %s: chart lido em %.1f ms (resolucao %d, %d mudancas de andamento, offset %.3f s)",
            app->musicas[i].nome, (double)(SDL_GetTicksNS() - inicio) / 1e6, a->resolucao, a->n_tempos, a->offset);
    for (int k = 0; k < INSTR_N; k++) {
        const int *n = app->game.notas[k];
        if (n[DIF_FACIL] + n[DIF_MEDIO] + n[DIF_DIFICIL] + n[DIF_EXPERT] == 0) continue;
        SDL_Log("[musica]   %s: facil %d, medio %d, dificil %d, expert %d", Instrumento_nome((Instrumento)k),
                n[DIF_FACIL], n[DIF_MEDIO], n[DIF_DIFICIL], n[DIF_EXPERT]);
    }
}

/* ---------------------------------------------------------------------------
 * As faixas separadas: para silenciar o instrumento de quem erra, a faixa
 * dele (guitar.ogg, bass.ogg...) é carregada à parte, e o resto vira a
 * música. Só com "Silenciar ao errar" ligado e só se a música tiver a faixa
 * daquele instrumento (uma música com só song.ogg, ou um MP3 inteiro, fica
 * como está). Cada faixa separada ocupa a memória de uma música inteira.
 * O baixo sem bass.ogg usa a rhythm.ogg: nas músicas da época do Guitar
 * Hero, o baixo vem nela.
 * ------------------------------------------------------------------------- */
static const char *const FAIXA_DO_INSTRUMENTO[INSTR_N][2] = {
    [INSTR_GUITARRA] = { "guitar" }, [INSTR_BAIXO] = { "bass", "rhythm" }, [INSTR_RITMICA] = { "rhythm" },
    [INSTR_COOP] = { "guitar" }, [INSTR_TECLADO] = { "keys" },
};

/* o arquivo da música cujo nome (sem a extensão) é "base"; -1 = não tem */
static int arquivo_da_faixa(const Musica *m, const char *base)
{
    const size_t n = SDL_strlen(base);
    for (int k = 0; k < m->n_faixas; k++)
        if (SDL_strncasecmp(m->faixas[k], base, n) == 0 && m->faixas[k][n] == '.') return k;
    return -1;
}

static int arquivo_do_instrumento(const Musica *m, Instrumento instr)
{
    for (int c = 0; c < 2 && FAIXA_DO_INSTRUMENTO[instr][c]; c++) {
        const int arq = arquivo_da_faixa(m, FAIXA_DO_INSTRUMENTO[instr][c]);
        if (arq >= 0) return arq;
    }
    return -1;
}

/* quais faixas da música i separar, para os jogadores ativos agora */
static Separacao separacao_para(const App *app, int i)
{
    Separacao s = { .n_saidas = 1 };
    for (int k = 0; k < GAME_MAX_JOGADORES; k++) s.faixa_do_jogador[k] = -1;
    const Game *g = &app->game;
    if (i < 0 || i >= app->n_musicas || !g->opcoes.silenciar || g->tela == TELA_AUDIO) return s;
    const Musica *m = &app->musicas[i];
    for (int k = 0; k < GAME_MAX_JOGADORES; k++) {
        if (!g->jog[k].ativo) continue;
        const int arq = arquivo_do_instrumento(m, g->jog[k].instrumento);
        if (arq < 0) continue;
        int saida = -1;   /* dois jogadores no mesmo instrumento: a mesma faixa */
        for (int o = 0; o < k; o++)
            if (s.faixa_do_jogador[o] >= 0 && s.arquivo[s.faixa_do_jogador[o]] == arq) saida = s.faixa_do_jogador[o];
        if (saida < 0 && s.n_saidas - 1 < AUDIO_MAX_FAIXAS) {
            saida = s.n_saidas - 1;
            s.arquivo[saida] = arq;
            s.n_saidas++;
            s.assinatura |= 1u << arq;
        }
        s.faixa_do_jogador[k] = saida;
    }
    if (i == app->sep_nao_coube && s.n_saidas >= app->sep_nao_coube_saidas) {   /* assim já não coube */
        s = (Separacao){ .n_saidas = 1 };
        for (int k = 0; k < GAME_MAX_JOGADORES; k++) s.faixa_do_jogador[k] = -1;
    }
    return s;
}

static void libera_faixas(App *app)
{
    for (int f = 0; f < AUDIO_MAX_FAIXAS; f++) Pcm_free(&app->faixas[f]);
    app->sep = (Separacao){ .n_saidas = 1 };
    for (int k = 0; k < GAME_MAX_JOGADORES; k++) app->sep.faixa_do_jogador[k] = -1;
}

static void comeca_carga(App *app, int i)
{
    if (i < 0 || i >= app->n_musicas) return;
    Carregador_quit(&app->carga);   /* se outra estava carregando, cancela */
    app->carga_indice  = i;
    if (i != app->sep_nao_coube) app->sep_nao_coube = -1;   /* outra música: a próxima vez tenta separar de novo */
    app->carga_sep     = separacao_para(app, i);
    app->info_carga[0] = '\0';

    /* a música anterior sai da memória antes da carga: senão, no pico, ficam
       as duas mais a soma em 32 bits, o que pesa num aparelho com pouca RAM */
    if (app->tocando != SOM_NADA) para_som(app);
    Pcm_free(&app->pcm);
    libera_faixas(app);
    app->pcm_indice = -1;

    const Musica *m = &app->musicas[i];
    char arquivos[CARREGADOR_MAX_FAIXAS][512];
    int destino[CARREGADOR_MAX_FAIXAS];
    for (int k = 0; k < m->n_faixas; k++) {
        Musica_path(m, m->faixas[k], arquivos[k], sizeof(arquivos[k]));
        destino[k] = 0;
        for (int f = 0; f < app->carga_sep.n_saidas - 1; f++)
            if (app->carga_sep.arquivo[f] == k) destino[k] = 1 + f;   /* a saída 0 é a música */
    }
    SDL_Log("[carga] %s: %d faixa(s)%s, %d separada(s) para silenciar no erro", m->nome, m->n_faixas,
            m->ignoradas ? " (alguma faixa em formato nao suportado)" : "", app->carga_sep.n_saidas - 1);
    Carregador_start(&app->carga, (const char (*)[512])arquivos, destino, m->n_faixas, app->carga_sep.n_saidas);
}

/* ---------------------------------------------------------------------------
 * Som
 * ------------------------------------------------------------------------- */
static void para_som(App *app)
{
    Audio_stop(&app->audio);
    app->tocando = SOM_NADA;
}

/* o chart do primeiro jogador ativo: as batidas são as mesmas para todos */
static const Chart *chart_principal(const Game *g)
{
    for (int k = 0; k < GAME_MAX_JOGADORES; k++)
        if (g->jog[k].ativo) return &g->jog[k].chart;
    return &g->jog[0].chart;
}

/* metrônomo nas batidas do chart */
static void gera_cliques(App *app)
{
    const Chart *c = chart_principal(&app->game);
    Pcm_free(&app->cliques);
    const int n = c->n_batidas > 0 ? c->n_batidas : 1;
    double *tempo = SDL_malloc(sizeof(double) * (size_t)n);
    bool   *forte = SDL_malloc(sizeof(bool) * (size_t)n);
    if (tempo && forte) {
        for (int i = 0; i < c->n_batidas; i++) {
            tempo[i] = c->batidas[i].t;
            forte[i] = c->batidas[i].forte;
        }
        Audio_make_clicks(&app->cliques, tempo, forte, c->n_batidas, app->game.fim + 3.0);
    }
    SDL_free(tempo);
    SDL_free(forte);
}

/* começo da partida: a música, se ela foi decodificada; senão, o metrônomo.
 * Começa em g->inicio: negativo é o silêncio de preparação (a pista já
 * anda); na prática, um pouco antes do trecho. */
/* Quem silencia qual faixa, refeito no começo de cada partida: a música
   carregada serve enquanto as faixas separadas forem as mesmas, mas os
   jogadores podem ter trocado de instrumento entre si (guitarra <-> baixo). */
static void refaz_faixas_dos_jogadores(App *app)
{
    const Separacao quer = separacao_para(app, app->pcm_indice);
    for (int k = 0; k < GAME_MAX_JOGADORES; k++) {
        app->sep.faixa_do_jogador[k] = -1;
        if (quer.faixa_do_jogador[k] < 0) continue;
        const int arq = quer.arquivo[quer.faixa_do_jogador[k]];
        for (int f = 0; f < app->sep.n_saidas - 1; f++)
            if (app->sep.arquivo[f] == arq) app->sep.faixa_do_jogador[k] = f;
    }
}

static void comeca_som_partida(App *app)
{
    const Game *g = &app->game;
    Audio_stop(&app->audio);
    if (g->musica >= 0 && g->musica == app->pcm_indice && g->duracao_audio > 0.0) {
        refaz_faixas_dos_jogadores(app);
        const Pcm *faixas[AUDIO_MAX_FAIXAS];
        for (int f = 0; f < app->sep.n_saidas - 1; f++) faixas[f] = &app->faixas[f];
        Audio_play(&app->audio, &app->pcm, faixas, app->sep.n_saidas - 1, g->inicio);
    } else {
        gera_cliques(app);
        Audio_play(&app->audio, &app->cliques, NULL, 0, g->inicio);
    }
    app->erro_modo = -1;   /* o som de erro é pedido de novo */
    app->tocando         = SOM_PARTIDA;
    app->partida_tocando = g->partida;
    app->salto_feito     = g->salto;
}

/* a carga em andamento terminou? */
static void confere_carga(App *app)
{
    const EstadoCarga e = Carregador_state(&app->carga);
    if (e == CARGA_PRONTO) {
        if (app->tocando != SOM_NADA) para_som(app);   /* os Pcm antigos vão ser liberados */
        Pcm_free(&app->pcm);
        libera_faixas(app);
        const double seg = app->carga.segundos, audio = app->carga.segundos_audio;
        Pcm saidas[CARREGADOR_MAX_SAIDAS];
        Carregador_take(&app->carga, saidas);
        app->pcm = saidas[0];
        for (int f = 0; f < app->carga_sep.n_saidas - 1; f++) app->faixas[f] = saidas[1 + f];
        app->sep        = app->carga_sep;
        app->pcm_indice = app->carga_indice;
        SDL_snprintf(app->info_carga, sizeof(app->info_carga), T("Carregada: %.1f s de música em %.2f s (%.0fx)"),
                     (double)app->pcm.frames / AUDIO_TAXA, seg, seg > 0 ? audio / seg : 0.0);
        SDL_Log("[carga] pronta: %.1f s de musica, %.1f MB na memoria (com %d faixa(s) separada(s))",
                (double)app->pcm.frames / AUDIO_TAXA,
                (double)app->pcm.frames * AUDIO_CANAIS * sizeof(Sint16) * app->sep.n_saidas / (1024.0 * 1024.0),
                app->sep.n_saidas - 1);
        Game_audio_ready(&app->game, true, (double)app->pcm.frames / AUDIO_TAXA);
    } else if (e == CARGA_ERRO && app->carga.sem_espaco && app->carga_sep.n_saidas > 1) {
        /* com as faixas à parte (cada uma do tamanho da música inteira) não
           coube: carrega de novo tudo junto. Perde o silêncio no erro, mas toca */
        SDL_Log("[carga] com %d faixa(s) separada(s) nao coube: carregando tudo junto", app->carga_sep.n_saidas - 1);
        app->sep_nao_coube        = app->carga_indice;
        app->sep_nao_coube_saidas = app->carga_sep.n_saidas;
        Game_aviso(&app->game, N_("Pouca memória: o instrumento não vai silenciar"));
        comeca_carga(app, app->carga_indice);
    } else if (e == CARGA_ERRO) {
        SDL_snprintf(app->info_carga, sizeof(app->info_carga), T("Erro: %s"), app->carga.erro);
        /* só fazem algo se o jogo estiver esperando a carga. Sem espaço, a
           partida não começa (tocar uma música inteira sem som não serve);
           com outro erro (arquivo estragado), ela vai com o metrônomo */
        if (app->carga.sem_espaco) Game_audio_refused(&app->game, N_("Música longa demais para a memória livre"));
        else                       Game_audio_ready(&app->game, false, 0.0);
    }
}

/* ---------------------------------------------------------------------------
 * A MÚSICA SAI DA MEMÓRIA AQUI.
 *
 * A música decodificada (app->pcm) é grande: 11 MB por minuto (48 kHz,
 * estéreo, 16 bits), então 57 MB numa de 5 minutos e 230 MB numa de 20. O
 * metrônomo (app->cliques, quando não há áudio) ocupa o mesmo tanto. Ela só
 * fica na memória enquanto o jogador está com ela:
 *   - na preparação, na carga, na tela da prática e na partida (com a pausa,
 *     o "Jogar de novo" e o "Escolher o trecho": nada disso carrega de novo);
 *   - na tela de teste de áudio, que toca a primeira música da lista.
 * Saindo disso (de volta para a lista de músicas, ou para qualquer menu), ela
 * é liberada no mesmo frame, e uma carga ainda em andamento é cancelada. Voltar
 * para a mesma música depois carrega de novo: é o preço de não deixar
 * centenas de MB presos enquanto o jogador anda pelos menus.
 * A outra saída é a carga de outra música (comeca_carga), que libera a
 * anterior antes de começar, para as duas nunca estarem juntas na memória.
 * ------------------------------------------------------------------------- */
static bool precisa_da_musica(const Game *g)
{
    switch (g->tela) {
    case TELA_PREPARAR: case TELA_CARREGANDO: case TELA_PRATICA: case TELA_JOGO: case TELA_AUDIO:
        return true;
    default:
        return false;
    }
}

static void libera_musica_fora_de_uso(App *app)
{
    if (precisa_da_musica(&app->game)) return;
    if (Carregador_state(&app->carga) != CARGA_PARADO) {   /* uma carga que ninguém vai usar */
        Carregador_quit(&app->carga);
        app->info_carga[0] = '\0';
        SDL_Log("[memoria] carga cancelada: o jogador saiu da musica");
    }
    if (!app->pcm.amostras && !app->cliques.amostras) return;
    const double mb = (double)(app->pcm.frames * app->sep.n_saidas + app->cliques.frames) * AUDIO_CANAIS * sizeof(Sint16) /
                      (1024.0 * 1024.0);
    if (app->tocando != SOM_NADA) para_som(app);   /* o áudio não pode ler o que vai ser liberado */
    Pcm_free(&app->pcm);
    libera_faixas(app);
    Pcm_free(&app->cliques);
    app->pcm_indice    = -1;
    app->info_carga[0] = '\0';   /* a tela de teste de áudio não diz mais "carregada" */
    SDL_Log("[memoria] musica liberada: %.1f MB (livre agora: %d MB)", mb, Carregador_free_memory_mb());
}

/* O que deve estar tocando sai do estado do jogo (e não de eventos soltos):
 * na pista, o som da partida; fora dela, nada; na tela de teste, o teste. */
static void sincroniza_som(App *app)
{
    const Game *g = &app->game;
    Audio_set_volume(&app->audio, g->opcoes.volume / 100.0f);
    confere_carga(app);

    const bool na_partida = g->tela == TELA_JOGO && !g->terminou;
    Audio_set_speed(&app->audio, na_partida ? Game_ritmo(g) : 1.0);
    if (na_partida) {
        if (app->tocando != SOM_PARTIDA || app->partida_tocando != g->partida) comeca_som_partida(app);
        if (app->salto_feito != g->salto) {   /* despausou (a música volta um pouco) ou o trecho recomeçou */
            Audio_seek(&app->audio, g->salto_t);
            app->salto_feito = g->salto;
        }
        Audio_pause(&app->audio, g->pausado);
    } else if (app->tocando == SOM_PARTIDA) {
        para_som(app);
    }
    if (app->tocando == SOM_TESTE && g->tela != TELA_AUDIO) para_som(app);
}

/* Os sons de erro (assets/sounds, CREDITOS.txt): os quatro, ou nenhum (aí
   fica o gerado por código). No formato do jogo: s16, estéreo, 48 kHz. */
static void carrega_sons_de_erro(App *app, const char *pasta_assets)
{
    static const char *const NOMES[4] = { "weird_guitar_9.wav", "weird_guitar_10.wav", "weird_guitar_11.wav",
                                          "weird_guitar_13.wav" };
    const SDL_AudioSpec nosso = { SDL_AUDIO_S16, AUDIO_CANAIS, AUDIO_TAXA };
    for (int k = 0; k < 4; k++) {
        char caminho[600];
        SDL_snprintf(caminho, sizeof(caminho), "%ssounds/%s", pasta_assets, NOMES[k]);
        SDL_AudioSpec spec;
        Uint8 *dados = NULL, *conv = NULL;
        Uint32 bytes = 0;
        int conv_bytes = 0;
        const bool ok = SDL_LoadWAV(caminho, &spec, &dados, &bytes) &&
                        SDL_ConvertAudioSamples(&spec, dados, (int)bytes, &nosso, &conv, &conv_bytes);
        SDL_free(dados);
        if (!ok) {
            SDL_Log("[audio] sem o som de erro %s: %s (fica o gerado por codigo)", caminho, SDL_GetError());
            SDL_free(conv);
            for (int o = 0; o < k; o++) Pcm_free(&app->erro_wav[o]);
            app->n_erro_wav = 0;
            return;
        }
        app->erro_wav[k] = (Pcm){ (Sint16 *)conv, conv_bytes / (AUDIO_CANAIS * (int)sizeof(Sint16)) };
    }
    app->n_erro_wav = 4;
    SDL_Log("[audio] sons de erro: %s, %s, %s e %s (de eliw777, CC BY 4.0)", NOMES[0], NOMES[1], NOMES[2], NOMES[3]);
}

/* O erro, no som, a cada frame (depois do Game_update, que decide quem está
 * errando): a faixa de cada instrumento fica em silêncio se todos os jogadores
 * dela estão errando, e o som de erro toca enquanto o jogo pedir. Os sons se
 * revezam: 9, 10 e 11 no normal, o 13 nos trechos frenéticos. O baixo toca
 * mais grave e o teclado, um pouco mais agudo. */
static void som_do_erro(App *app)
{
    const Game *g = &app->game;
    if (app->tocando != SOM_PARTIDA) return;

    for (int f = 0; f < app->sep.n_saidas - 1; f++) {
        bool alguem = false, toca = false;
        for (int k = 0; k < GAME_MAX_JOGADORES; k++) {
            if (app->sep.faixa_do_jogador[k] != f || !g->jog[k].ativo) continue;
            alguem = true;
            toca  |= !Game_instrumento_mudo(g, k);
        }
        Audio_set_track_gain(&app->audio, f, (!alguem || toca) ? 1.0f : 0.0f);
    }

    Instrumento instr = INSTR_GUITARRA;
    const int modo = Game_som_de_erro(g, &instr);
    if (modo != ERRO_SOM_NADA && (modo != app->erro_modo || instr != app->erro_instr)) {
        const Pcm *sons[3];
        int n = 0;
        if (app->n_erro_wav == 4 && modo == ERRO_SOM_FRENETICO) sons[n++] = &app->erro_wav[3];
        else if (app->n_erro_wav == 4) { sons[n++] = &app->erro_wav[0]; sons[n++] = &app->erro_wav[1]; sons[n++] = &app->erro_wav[2]; }
        else sons[n++] = &app->som_erro[instr];   /* sem os arquivos: o gerado por código */
        const double passo = app->n_erro_wav == 4 ? (instr == INSTR_BAIXO ? 0.75 : (instr == INSTR_TECLADO ? 1.15 : 1.0)) : 1.0;
        Audio_error_sounds(&app->audio, sons, n, passo);
    }
    if (modo != app->erro_modo) Audio_error_loop(&app->audio, modo != ERRO_SOM_NADA);
    app->erro_modo  = modo;
    app->erro_instr = instr;
}

/* ---------------------------------------------------------------------------
 * Pedidos do jogo: o game pede, a plataforma faz
 * ------------------------------------------------------------------------- */
static void atende_pedido(App *app)
{
    const int i = app->game.pedido_indice;
    const int j = app->game.controles_jogador;   /* de quem é a configuração na tela de controles */
    switch (app->game.pedido) {
    case PEDIDO_MAPEAR:              Input_capture_start(&app->input, j, app->game.pedido_acao); break;
    case PEDIDO_RESTAURAR_CONTROLES: Input_reset_defaults(&app->input, j);                       break;
    case PEDIDO_TROCAR_ANALOGICO:    Input_toggle_stick(&app->input, j);                         break;
    case PEDIDO_TROCAR_FRONTAIS:     Input_cycle_layout(&app->input, j);                         break;
    case PEDIDO_CALIBRAR_WHAMMY:     Input_calibrate_start(&app->input, j);                      break;
    case PEDIDO_SAIR:                app->sair = true;                                        break;
    case PEDIDO_ABRIR_MUSICA:        abre_musica(app, i);                                     break;

    case PEDIDO_CARREGAR_MUSICA:   /* já decodificada, ou decodificando (a prática pede antes): não recomeça */
        /* esta mesma música acabou de ficar pronta, ainda não recolhida: vale (um
           erro antigo, de outra carga, não: comeca_carga recomeça por cima dele) */
        /* (a música serve se tiver as mesmas faixas separadas: trocar de
           instrumento, ou o "Silenciar ao errar", pede outra carga) */
        {
            const unsigned quer = separacao_para(app, i).assinatura;
            const bool mesma_carga = app->carga_indice == i && app->carga_sep.assinatura == quer;
            if (Carregador_state(&app->carga) == CARGA_PRONTO && mesma_carga) confere_carga(app);
            if (app->pcm_indice == i && app->sep.assinatura == quer)
                Game_audio_ready(&app->game, true, (double)app->pcm.frames / AUDIO_TAXA);
            else if (Carregador_state(&app->carga) != CARGA_ANDANDO || !mesma_carga)
                comeca_carga(app, i);
        }
        break;

    case PEDIDO_CANCELAR_CARGA:
        Carregador_quit(&app->carga);
        break;

    case PEDIDO_PROCURAR_MUSICAS:
        Varredura_start(&app->varredura);   /* já procurando: ignora */
        break;

    case PEDIDO_SALVAR_OPCOES:
        salva_opcoes(app);
        break;

    case PEDIDO_SALVAR_RECORDE:
        if (i >= 0 && i < app->n_musicas) {
            const InfoMusica *m = &app->game.musicas[i];
            Recorde *r = acha_recorde(app, app->musicas[i].chave);
            if (!r) r = novo_recorde(app, app->musicas[i].chave);
            if (r) {
                r->pontos = m->recorde;
                SDL_strlcpy(r->nome, m->recorde_nome, sizeof(r->nome));
                r->instr  = m->recorde_instr;
                r->dif    = m->recorde_dif;
                r->pct    = m->recorde_pct;
                r->fc     = m->recorde_fc;
                salva_recordes(app);
            }
            for (int k = 0; k < GAME_MAX_JOGADORES; k++)
                if (app->game.jog[k].novo_recorde)
                    SDL_Log("[partida] NOVO RECORDE em %s: %ld pontos do jogador %d (antes %ld)", m->titulo,
                            m->recorde, k + 1, app->game.jog[k].recorde_anterior);
        }
        break;

    case PEDIDO_AUDIO_CARREGAR:   /* tela de teste: a primeira música */
        if (app->n_musicas > 0 && Carregador_state(&app->carga) != CARGA_ANDANDO) comeca_carga(app, 0);
        break;

    case PEDIDO_AUDIO_TOCAR:
        if (app->pcm_indice != 0) break;   /* ainda não carregou */
        if (app->tocando == SOM_TESTE) {
            Audio_pause(&app->audio, !app->audio.pausado);
        } else {
            Audio_play(&app->audio, &app->pcm, NULL, 0, 0.0);
            app->tocando = SOM_TESTE;
        }
        break;

    case PEDIDO_TROCAR_IDIOMA:
        aplica_idioma(app);
        salva_opcoes(app);
        break;

    case PEDIDO_SALVAR_CONTAS:
        salva_contas(app);
        break;

    case PEDIDO_TOCAR_SOM_ERRO:
        Audio_effect(&app->audio, app->n_erro_wav == 4 ? &app->erro_wav[1] : &app->som_erro[INSTR_GUITARRA]);
        break;

    case PEDIDO_NENHUM:
        break;
    }
}

/* O que é de cada jogador e mora no input: quem joga no teclado, o perfil
 * (o da conta escolhida, ou o do convidado do espaço) e o modo. */
static void sincroniza_jogadores(App *app)
{
    const Game *g = &app->game;
    for (int k = 0; k < GAME_MAX_JOGADORES; k++) {
        Input_set_keyboard_seat(&app->input, k, g->jog[k].na_sessao && g->jog[k].no_teclado);
        Input_use_account(&app->input, k, Game_player_name(g, k));
        if (g->trocar_modo & (1u << k)) Input_toggle_mode(&app->input, k);
    }
}

/* ---------------------------------------------------------------------------
 * Log de cada partida: o que estava valendo no começo e um resumo no fim.
 * O erro médio de tempo é a pista para a calibração: negativo = o jogador
 * (ou o som/tela) está adiantado; positivo = atrasado.
 * ------------------------------------------------------------------------- */
static void log_inicio(App *app)
{
    const Game *g = &app->game;
    const bool com_musica = g->musica >= 0 && g->musica == app->pcm_indice && g->duracao_audio > 0.0;
    SDL_Log("[partida] inicio: %s | %d jogador(es) | janela +-%.0f ms%s | velocidade %d | som: %s | preparacao %.1f s",
            g->titulo, Game_n_jogando(g), Game_janela_acerto(g) * 1000.0, g->opcoes.precisao ? " (precisao)" : "",
            g->opcoes.velocidade, !Audio_ok(&app->audio) ? "sem dispositivo" : (com_musica ? "musica" : "metronomo"),
            g->inicio < 0.0 ? -g->inicio : 0.0);
    for (int k = 0; k < GAME_MAX_JOGADORES; k++) {
        const Jogador *j = &g->jog[k];
        if (!j->ativo) continue;
        const char *nome = Game_player_name(g, k);
        const char *aparelho = j->no_teclado ? "teclado" : Input_gamepad_name(&app->input, k);
        SDL_Log("[partida]   J%d (%s): %s %s, %d notas, modo %s, aparelho: %s", k + 1, nome ? nome : "convidado",
                Instrumento_nome(j->instrumento), Dificuldade_nome(j->dificuldade), j->chart.n,
                g->guitarra[k] ? "guitarra" : "controle", aparelho ? aparelho : "nenhum");
        if (j->chart.n == 0) SDL_Log("[partida]   J%d: sem notas", k + 1);
    }
    SDL_Log("[partida] penalidade %s | ajuste de tempo %+d ms | som de erro %s (%s) | silenciar ao errar %s, "
            "%d faixa(s) separada(s)", g->opcoes.penalidade ? "sim" : "nao", g->opcoes.ajuste_ms,
            g->opcoes.som_erro ? "sim" : "nao", app->n_erro_wav == 4 ? "arquivos" : "gerado", g->opcoes.silenciar ? "sim" : "nao",
            com_musica ? app->sep.n_saidas - 1 : 0);
    if (Game_praticando(g))
        SDL_Log("[partida] pratica: trecho de %.1f s a %.1f s, velocidade %d%%", g->pratica.ta, g->pratica.tb,
                g->pratica.ritmo);
    app->logando        = true;
    app->partida_logada = g->partida;
    app->frames_lentos  = 0;
    app->sons_erro      = app->audio.erro_vezes;   /* a contagem do log começa daqui */
}

static void log_fim(App *app, const char *como)
{
    const Game *g = &app->game;
    SDL_Log("[partida] %s em %.1f s | pausas %d | voltas %d | frames lentos %d | saltos do relogio %d | som de erro %s, %d vez(es)",
            como, g->t, g->pausas, g->pratica.voltas, app->frames_lentos, app->audio.saltos,
            g->opcoes.som_erro ? (Audio_ok(&app->audio) ? "ligado" : "ligado, mas sem dispositivo") : "desligado",
            app->audio.erro_vezes - app->sons_erro);
    for (int k = 0; k < GAME_MAX_JOGADORES; k++) {
        const Jogador *j = &g->jog[k];
        if (!j->ativo) continue;
        const int julgadas = j->acertos + j->erros;
        const double media = j->acertos ? j->soma_erro / j->acertos : 0.0;
        const double var   = j->acertos ? j->soma_erro2 / j->acertos - media * media : 0.0;
        SDL_Log("[partida]   J%d: %ld pontos, %d/%d notas (%d%%), maior combo %d, star power %.0f%%, toques sem nota %d",
                k + 1, (long)j->pontos, j->acertos, julgadas, julgadas ? (100 * j->acertos + julgadas / 2) / julgadas : 0,
                j->maior_combo, 100.0f * j->sp_medidor, j->toques_errados);
        SDL_Log("[partida]   J%d: tempo dos acertos: erro medio %+.1f ms, desvio %.1f ms", k + 1, media * 1000.0,
                var > 0 ? SDL_sqrt(var) * 1000.0 : 0.0);
        if (j->acertos >= 20 && SDL_fabs(media) >= 0.010)
            SDL_Log("[partida]   J%d: sugestao: Ajuste de tempo %+d ms", k + 1,
                    g->opcoes.ajuste_ms - (int)SDL_lround(media * 1000.0));
    }
    app->logando = false;
}

static void acompanha_partida(App *app, double dt)
{
    const Game *g = &app->game;
    const bool jogando = g->tela == TELA_JOGO && !g->terminou;
    if (jogando && (!app->logando || app->partida_logada != g->partida)) {
        if (app->logando) log_fim(app, "reiniciada");
        log_inicio(app);
    } else if (!jogando && app->logando) {
        log_fim(app, g->terminou ? "terminou" : "abandonada");
    }
    if (jogando && !g->pausado && dt > 0.025) app->frames_lentos++;
}

/* ---------------------------------------------------------------------------
 * O que a tela mostra e não é do jogo
 * ------------------------------------------------------------------------- */
static void monta_hud(App *app, Hud *h, Uint64 agora_ns)
{
    const Input *inp = &app->input;
    /* os rótulos são do jogador 1, menos na tela de controles (o escolhido) */
    const int j = app->game.tela == TELA_CONTROLES ? app->game.controles_jogador : 0;
    h->fps             = app->video.fps;
    h->pior_ms         = (int)app->video.pior_ms;
    h->capturando      = inp->capturando;
    h->captura_jogador = inp->captura_jogador;
    h->captura_resta   = Input_capture_left(inp);
    h->ultimo          = inp->ultimo;
    h->jogador         = j;
    h->analogico       = Input_stick_label(inp, j);
    h->whammy          = Input_whammy_label(inp, j);
    h->calibrando      = Input_calibration_step(inp, &h->calibra_resta, &h->calibra_valor);
    h->calibra_jogador = inp->calibrando;
    h->frontais        = Input_layout_label(inp, j);
    for (int a = 0; a < ACAO_N; a++) {
        h->pad[a]   = Input_pad_label(inp, j, (Acao)a);
        h->tecla[a] = Input_key_label(inp, j, (Acao)a);
    }
    for (int k = 0; k < GAME_MAX_JOGADORES; k++) {
        h->controle[k]  = Input_gamepad_name(inp, k);
        h->entra_pad[k] = Input_pad_label(inp, k, ACAO_CONFIRMA);
    }

    h->procurando = Varredura_state(&app->varredura) != VARRE_PARADO;
    h->achadas    = Varredura_found(&app->varredura);

    HudAudio *ha      = &h->audio;
    ha->ok            = Audio_ok(&app->audio);
    ha->driver        = app->audio.driver;
    ha->buffer_frames = app->audio.frames_buffer;
    ha->musica        = app->n_musicas > 0 ? app->info_musica : NULL;
    ha->pasta         = app->varredura.raizes[0];
    ha->faixas        = app->info_faixas;
    ha->ignoradas     = app->n_musicas > 0 ? app->musicas[0].ignoradas : 0;
    ha->carga         = (int)Carregador_state(&app->carga);
    ha->progresso     = Carregador_progress(&app->carga);
    ha->carga_info    = app->info_carga[0] ? app->info_carga : NULL;
    ha->tocando       = app->tocando == SOM_TESTE;
    ha->pausado       = app->audio.pausado;
    ha->duracao       = (double)app->pcm.frames / AUDIO_TAXA;
    if (ha->tocando) {
        ha->t_cru   = Audio_raw_time(&app->audio);
        ha->t_suave = Audio_song_time(&app->audio, agora_ns);
    }
}

/* ---------------------------------------------------------------------------
 * Callbacks da SDL
 * ------------------------------------------------------------------------- */
#ifdef SDL_PLATFORM_WINDOWS
/* No Windows não há o script de launch para guardar a saída (nem console: o
   .exe é de janela). O próprio jogo escreve o log.txt, na pasta de dados. */
static SDL_IOStream         *arquivo_log;
static SDL_LogOutputFunction log_da_sdl;
static void                 *log_da_sdl_dado;

static void SDLCALL escreve_log(void *dado, int categoria, SDL_LogPriority prioridade, const char *msg)
{
    (void)dado;
    SDL_IOprintf(arquivo_log, "%s\n", msg);
    SDL_FlushIO(arquivo_log);
    log_da_sdl(log_da_sdl_dado, categoria, prioridade, msg);
}

static void abre_log(void)
{
    char *pasta = Pasta_dados();
    if (!pasta) return;
    char caminho[600];
    SDL_snprintf(caminho, sizeof(caminho), "%slog.txt", pasta);
    SDL_free(pasta);
    arquivo_log = SDL_IOFromFile(caminho, "w");
    if (!arquivo_log) return;
    SDL_GetLogOutputFunction(&log_da_sdl, &log_da_sdl_dado);
    SDL_SetLogOutputFunction(escreve_log, NULL);
}

static void fecha_log(void)
{
    if (!arquivo_log) return;
    SDL_SetLogOutputFunction(log_da_sdl, log_da_sdl_dado);   /* a SDL ainda loga depois do AppQuit */
    SDL_CloseIO(arquivo_log);
    arquivo_log = NULL;
}
#else
static void abre_log(void) {}
static void fecha_log(void) {}
#endif

SDL_AppResult SDL_AppInit(void **appstate, int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    SDL_SetAppMetadata("Ark Hero", ARKHERO_VERSAO, "com.arkhero.game");
    abre_log();

    App *app = SDL_calloc(1, sizeof(App));   /* tudo zerado: o Quit aguenta init parcial */
    if (!app) return SDL_APP_FAILURE;
    *appstate = app;
    app->pcm_indice   = -1;
    app->sep_nao_coube = -1;
    app->vsync_pedido = -1;   /* a opção do jogador entra no primeiro frame */

    if (!Video_init(&app->video)) return SDL_APP_FAILURE;
    if (!Input_init(&app->input)) return SDL_APP_FAILURE;
    Audio_init(&app->audio);   /* sem som o jogo roda do mesmo jeito (relógio pelo dt) */

    /* imagens e fonte: sempre relativas ao executável. No PC o CMake põe um link
       assets/ ao lado do binário; no console o pacote tem a pasta de verdade. */
    char pasta[512];
    SDL_snprintf(pasta, sizeof(pasta), "%sassets/", SDL_GetBasePath());
    if (!Draw_init(&app->draw, app->video.ren, pasta)) return SDL_APP_FAILURE;

    Game_init(&app->game);
    for (int k = 0; k < INSTR_N; k++)   /* o baixo engasga mais grave; o teclado, mais agudo */
        Audio_make_miss(&app->som_erro[k], k == INSTR_BAIXO ? 0.5f : (k == INSTR_TECLADO ? 1.5f : 1.0f));
    carrega_sons_de_erro(app, pasta);
    libera_faixas(app);   /* o estado de "nenhuma faixa separada" */
    app->carga_sep = app->sep;

    SDL_snprintf(app->pasta_idiomas, sizeof(app->pasta_idiomas), "%sassets/lang/", SDL_GetBasePath());
    lista_idiomas(app);

    char *pref = Pasta_dados();
    SDL_Log("[arkhero] versao %s | executavel em %s | dados em %s", ARKHERO_VERSAO, SDL_GetBasePath(),
            pref ? pref : "?");
    SDL_Log("[arkhero] %d nucleo(s), %d MB de RAM, %s", SDL_GetNumLogicalCPUCores(), SDL_GetSystemRAM(),
            SDL_GetPlatform());
    if (pref) {
        SDL_snprintf(app->arquivo_opcoes, sizeof(app->arquivo_opcoes), "%sopcoes.cfg", pref);
        SDL_snprintf(app->arquivo_recordes, sizeof(app->arquivo_recordes), "%srecordes.txt", pref);
        SDL_snprintf(app->arquivo_contas, sizeof(app->arquivo_contas), "%sjogadores.txt", pref);
        carrega_contas(app);
        carrega_opcoes(app);
        carrega_recordes(app);
    }
    SDL_free(pref);
    aplica_idioma(app);
    Varredura_start(&app->varredura);   /* a lista aparece quando terminar */

    app->ultimo_ns = SDL_GetTicksNS();
    return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppEvent(void *appstate, SDL_Event *event)
{
    App *app = appstate;
    if (event->type == SDL_EVENT_QUIT) return SDL_APP_SUCCESS;

    /* F11: tela cheia, no PC (no console o jogo já abre assim) */
    if (event->type == SDL_EVENT_KEY_DOWN && event->key.scancode == SDL_SCANCODE_F11 && !event->key.repeat) {
        const bool cheia = SDL_GetWindowFlags(app->video.janela) & SDL_WINDOW_FULLSCREEN;
        SDL_SetWindowFullscreen(app->video.janela, !cheia);
    }

    Input_event(&app->input, event);   /* só anota; quem age é o Iterate */
    return app->input.sair ? SDL_APP_SUCCESS : SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppIterate(void *appstate)
{
    App *app = appstate;

    /* 1. TEMPO do sistema (para animações e para suavizar o relógio do áudio) */
    const Uint64 agora_ns = SDL_GetTicksNS();
    double dt = (double)(agora_ns - app->ultimo_ns) / 1e9;
    app->ultimo_ns = agora_ns;
    if (dt > 0.05) dt = 0.05;   /* uma travada não faz a pista pular */

    /* 2. ENTRADA: os botões de cada jogador, e as teclas de menu do teclado */
    Botoes botoes[INPUT_MAX_JOGADORES], teclado;
    Input_frame(&app->input, botoes, &teclado);
    bool conectado[INPUT_MAX_JOGADORES], guitarra[INPUT_MAX_JOGADORES];
    int  teclas[INPUT_MAX_JOGADORES];
    for (int k = 0; k < INPUT_MAX_JOGADORES; k++) {
        static const int ESTADO[3] = { TECLAS_OK, TECLAS_FALTAM, TECLAS_REPETIDAS };   /* Input_keys_state */
        conectado[k] = Input_gamepad_name(&app->input, k) != NULL;
        teclas[k]    = ESTADO[Input_keys_state(&app->input, k)];
        guitarra[k]  = Input_guitar_mode(&app->input, k);
    }
    Game_set_devices(&app->game, conectado, teclas, guitarra);

    /* 3. SOM E RELÓGIO: na partida, o tempo da música é o do áudio */
    sincroniza_som(app);
    app->game.relogio_audio = app->tocando == SOM_PARTIDA && Audio_ok(&app->audio);
    if (app->game.relogio_audio) app->game.t_audio = Audio_song_time(&app->audio, agora_ns);

    /* 4. LÓGICA: o jogo julga e produz eventos; a pontuação reage a eles */
    Game_update(&app->game, botoes, INPUT_MAX_JOGADORES, &teclado, dt);
    Score_apply_events(&app->game);
    som_do_erro(app);

    /* 5. PEDIDOS do jogo para a plataforma, e o que chegou das threads */
    atende_pedido(app);
    sincroniza_jogadores(app);
    libera_musica_fora_de_uso(app);
    switch (Input_calibration_result(&app->input)) {   /* uma calibração do whammy acabou? */
    case CALIBROU_OK:           Game_aviso(&app->game, N_("Whammy calibrado"));                       break;
    case CALIBROU_PARADO:       Game_aviso(&app->game, N_("O whammy não mexeu: nada mudou"));         break;
    case CALIBROU_SEM_CONTROLE: Game_aviso(&app->game, N_("Calibrar o whammy precisa de um controle")); break;
    default:                    break;
    }
    aplica_varredura(app);
    acompanha_partida(app, dt);

    /* o vsync segue a opção do jogador (ela muda nas configurações) */
    if (app->vsync_pedido != (int)app->game.opcoes.vsync) {
        app->vsync_pedido = app->game.opcoes.vsync;
        if (!Video_set_vsync(&app->video, app->game.opcoes.vsync) && !app->game.opcoes.vsync)
            Game_aviso(&app->game, N_("Este aparelho não deixa desligar o VSync"));
    }

    if (Video_vsync_stuck(&app->video)) Game_aviso(&app->game, N_("Este aparelho não deixa desligar o VSync"));

    /* 6. DESENHO */
    Hud hud = {0};
    monta_hud(app, &hud, agora_ns);
    Video_begin_frame(&app->video);
    Draw_frame(&app->draw, app->video.ren, &app->game, &hud);
    Video_end_frame(&app->video);   /* o vsync espera aqui */

    return (app->sair || app->input.sair) ? SDL_APP_SUCCESS : SDL_APP_CONTINUE;
}

void SDL_AppQuit(void *appstate, SDL_AppResult result)
{
    (void)result;
    App *app = appstate;
    if (!app) return;

    /* ordem inversa do Init: a thread de carga para antes de tudo, o som para
       antes de liberar o que ele toca, as texturas morrem antes do renderer */
    if (app->logando) log_fim(app, "abandonada (jogo fechado)");
    Varredura_quit(&app->varredura);
    Carregador_quit(&app->carga);
    Musica_free_list(app->musicas, app->n_musicas);
    SDL_free(app->recordes);
    Game_quit(&app->game);
    Draw_quit(&app->draw);
    Audio_quit(&app->audio);
    Pcm_free(&app->cliques);
    for (int k = 0; k < INSTR_N; k++) Pcm_free(&app->som_erro[k]);
    for (int k = 0; k < 4; k++) Pcm_free(&app->erro_wav[k]);
    Pcm_free(&app->pcm);
    libera_faixas(app);
    Input_quit(&app->input);
    Video_quit(&app->video);
    Texto_limpa();
    SDL_free(app);
    fecha_log();
    /* sem SDL_Quit(): a SDL chama sozinha depois daqui */
}
