/*
 * The speechd speech backend (--speech speechd, Linux's host speech):
 * speech-dispatcher, through libspeechd opened at run time.  Nothing links
 * against libspeechd (LGPL), and the synthesizer behind it (eSpeak NG,
 * Piper, RHVoice ..., GPL ones among them) runs in speech-dispatcher's own
 * processes, so whatever is installed speaks and none of it is in ours.
 *
 * Each Speech Manager channel is a connection of its own, so stopping,
 * pausing and the voice are the channel's.  The text goes as SSML: the
 * classic embedded commands become prosody, breaks, emphasis and say-as,
 * and an index mark before each word and at each [[sync]] comes back as
 * the word and sync callbacks; the message's end is the channel's done.
 * No phonemes are reported: the Speech Manager makes them up from the
 * words, as it does for macOS's voices.
 *
 * The classic voices map to speech-dispatcher's voice types by gender and
 * age (MALE1 ... CHILD_FEMALE), or to one of the synthesizer's voices
 * where it has one that fits (eSpeak NG's whisper and croak variants),
 * through the profile table below; BLUEBOX_SPEECH_VOICES changes it.
 *
 * speech-dispatcher with no working audio says nothing and never ends a
 * message, so an utterance it hasn't begun in a few seconds, or that has
 * gone quiet for long, is over for the program (and said so once).
 */
#include <ctype.h>
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "machine.h"
#include "tb_internal.h"

/* ---------------------------------------------------------------------- */
/* libspeechd's interface (libspeechd.so.2), as its header has it */

typedef void (*spd_callback)(size_t msg_id, size_t client_id, int state);
typedef void (*spd_callback_im)(size_t msg_id, size_t client_id, int state, char *index_mark);
/* SPDConnection's public part, which comes first. */
typedef struct {
    spd_callback begin, end, cancel, pause, resume;
    spd_callback_im im;
} spd_connection;
typedef struct {
    char *name, *language, *variant;
} spd_voice;

enum { SPD_MODE_THREADED = 1 };
enum { SPD_DATA_SSML = 1 };
enum { SPD_MESSAGE = 2 };
enum { SPD_ALL = 0x3f };
enum { SPD_EVENT_BEGIN, SPD_EVENT_END, SPD_EVENT_INDEX_MARK, SPD_EVENT_CANCEL, SPD_EVENT_PAUSE, SPD_EVENT_RESUME };
enum {
    SPD_MALE1 = 1, SPD_MALE2, SPD_MALE3, SPD_FEMALE1, SPD_FEMALE2, SPD_FEMALE3, SPD_CHILD_MALE, SPD_CHILD_FEMALE
};

BB_HOST static struct {
    spd_connection *(*open2)(const char *, const char *, const char *, int, const void *, int, char **);
    void (*close)(spd_connection *);
    int (*say)(spd_connection *, int, const char *);
    int (*cancel)(spd_connection *);
    int (*pause)(spd_connection *);
    int (*resume)(spd_connection *);
    int (*get_client_id)(spd_connection *);
    int (*set_notification_on)(spd_connection *, int);
    int (*set_data_mode)(spd_connection *, int);
    int (*set_voice_type)(spd_connection *, int);
    int (*set_synthesis_voice)(spd_connection *, const char *);
    int (*set_voice_rate)(spd_connection *, int);
    int (*set_voice_pitch)(spd_connection *, int);
    int (*set_voice_pitch_range)(spd_connection *, int);
    int (*set_volume)(spd_connection *, int);
    spd_voice **(*list_synthesis_voices)(spd_connection *);
} spd;

/* ---------------------------------------------------------------------- */
/* The classic text as SSML */

typedef struct {
    char *s;
    size_t n, cap;
} sbuf;

static void put(sbuf *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (b->n + n + 1 > cap)
            cap *= 2;
        char *p = bb_host_realloc(b->s, cap);
        if (!p)
            return;
        b->s = p;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

static void puts_(sbuf *b, const char *s) { put(b, s, strlen(s)); }

__attribute__((format(printf, 2, 3))) static void putf(sbuf *b, const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0)
        put(b, tmp, (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
}

/* One character of the text, escaped for XML: control characters
 * (SimpleText's returns among them) are spaces. */
static void put_char(sbuf *b, const char *c, size_t n)
{
    if (n == 1) {
        switch (*c) {
        case '&': puts_(b, "&amp;"); return;
        case '<': puts_(b, "&lt;"); return;
        case '>': puts_(b, "&gt;"); return;
        default:
            if ((unsigned char)*c < 0x20 || *c == 0x7F) {
                puts_(b, " ");
                return;
            }
        }
    }
    put(b, c, n);
}

static size_t utf8_len(const char *s)
{
    unsigned char c = (unsigned char)*s;
    size_t n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    for (size_t i = 1; i < n; i++)
        if (!s[i])
            return i;
    return n;
}

/* An embedded command's number: decimal (with a fraction), 0x or $ hex. */
static double command_number(const char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    if (*s == '$')
        return (double)strtoul(s + 1, NULL, 16);
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        return (double)strtoul(s + 2, NULL, 16);
    return strtod(s, NULL);
}

/* A setting changed by [[rate 200]], [[rate +20]] or [[rate -20]]. */
static double command_value(const char *arg, double cur)
{
    while (*arg == ' ' || *arg == '\t')
        arg++;
    if (*arg == '+')
        return cur + command_number(arg + 1);
    if (*arg == '-')
        return cur - command_number(arg + 1);
    return command_number(arg);
}

typedef struct {
    double base_rate, base_pitch, base_mod, base_vol;
    double rate, pitch, mod, vol;
    bool char_literal, number_literal, prosody_open;
    bool changed; /* the prosody, since it was written: written before the next word */
    bool in_sentence;
    int emphasis; /* the next word's: 1 stronger, -1 weaker */
} ssml_state;

static bool same(double a, double b) { return fabs(a - b) < 1e-3; }

/* The prosody for what follows, relative to the message's own settings
 * (speech-dispatcher's): rate, range and volume as percentages, pitch in
 * semitones (the classic pitch is a MIDI note number). */
static void prosody(sbuf *b, ssml_state *st)
{
    if (st->prosody_open)
        puts_(b, "</prosody>");
    st->prosody_open = false;
    bool r = !same(st->rate, st->base_rate) && st->base_rate > 0;
    bool p = !same(st->pitch, st->base_pitch);
    bool m = !same(st->mod, st->base_mod) && st->base_mod > 0;
    bool v = !same(st->vol, st->base_vol) && st->base_vol > 0;
    if (!r && !p && !m && !v)
        return;
    puts_(b, "<prosody");
    if (r)
        putf(b, " rate=\"%.0f%%\"", fmax(st->rate, 1) / st->base_rate * 100);
    if (p)
        putf(b, " pitch=\"%+.1fst\"", st->pitch - st->base_pitch);
    if (m)
        putf(b, " range=\"%.0f%%\"", fmax(st->mod, 0) / st->base_mod * 100);
    if (v)
        putf(b, " volume=\"%.0f%%\"", fmax(st->vol, 0) / st->base_vol * 100);
    puts_(b, ">");
    st->prosody_open = true;
}

/* Before anything said: the sentence it is in, and the prosody now.
 * Each sentence is an <s> of its own: eSpeak NG (speech-dispatcher 0.12's
 * module) loses the index marks after a sentence's end otherwise. */
static void begin(sbuf *b, ssml_state *st)
{
    if (!st->in_sentence)
        puts_(b, "<s>");
    st->in_sentence = true;
    if (st->changed) /* several commands together make one prosody */
        prosody(b, st);
    st->changed = false;
}

static void end_sentence(sbuf *b, ssml_state *st)
{
    if (st->prosody_open) { /* opened again in the next, if it still differs */
        puts_(b, "</prosody>");
        st->prosody_open = false;
        st->changed = true;
    }
    if (st->in_sentence)
        puts_(b, "</s>");
    st->in_sentence = false;
}

static void command(sbuf *b, ssml_state *st, const char *cmd, size_t n)
{
    char c[64];
    while (n && (*cmd == ' ' || *cmd == '\t'))
        cmd++, n--;
    if (n >= sizeof c)
        n = sizeof c - 1;
    memcpy(c, cmd, n);
    c[n] = 0;
    if (n < 4)
        return;
    const char *arg = c + 4;
    char name[5] = { (char)tolower((unsigned char)c[0]), (char)tolower((unsigned char)c[1]),
                     (char)tolower((unsigned char)c[2]), (char)tolower((unsigned char)c[3]), 0 };
    while (*arg == ' ' || *arg == '\t')
        arg++;
    if (!strcmp(name, "rate")) {
        st->rate = command_value(arg, st->rate);
        st->changed = true;
    } else if (!strcmp(name, "pbas")) {
        st->pitch = command_value(arg, st->pitch);
        st->changed = true;
    } else if (!strcmp(name, "pmod")) {
        st->mod = command_value(arg, st->mod);
        st->changed = true;
    } else if (!strcmp(name, "volm")) {
        st->vol = command_value(arg, st->vol);
        st->changed = true;
    } else if (!strcmp(name, "slnc")) {
        double ms = command_number(arg);
        if (ms > 0)
            begin(b, st);
        if (ms > 0)
            putf(b, "<break time=\"%.0fms\"/>", ms);
    } else if (!strcmp(name, "emph")) {
        st->emphasis = *arg == '+' ? 1 : *arg == '-' ? -1 : 0;
    } else if (!strcmp(name, "char")) {
        st->char_literal = !strncasecmp(arg, "LTRL", 4);
    } else if (!strcmp(name, "nmbr")) {
        st->number_literal = !strncasecmp(arg, "LTRL", 4);
    } else if (!strcmp(name, "sync")) {
        begin(b, st);
        putf(b, "<mark name=\"s%u\"/>", (unsigned)speech_sync_value(arg, arg + strlen(arg)));
    } else if (!strcmp(name, "rset")) {
        st->rate = st->base_rate;
        st->pitch = st->base_pitch;
        st->mod = st->base_mod;
        st->vol = st->base_vol;
        st->char_literal = st->number_literal = false;
        st->emphasis = 0;
        st->changed = true;
    }
    /* inpt (phonemes are words by now), dlim, xtnd and vers say nothing. */
}

char *speechd_ssml(const char *text, double rate, double pitch, double modulation, double volume)
{
    sbuf b = { 0 };
    ssml_state st = { .base_rate = rate, .base_pitch = pitch, .base_mod = modulation, .base_vol = volume,
                      .rate = rate, .pitch = pitch, .mod = modulation, .vol = volume };
    puts_(&b, "<speak>");
    uint32_t at = 0; /* in characters: the Speech Manager's offsets (one a MacRoman byte) */
    const char *t = text ? text : "";
    while (*t) {
        if (t[0] == '[' && t[1] == '[') {
            const char *end = strstr(t + 2, "]]");
            const char *stop = end ? end : t + strlen(t);
            /* Commands separated by semicolons; a comment ends them. */
            for (const char *s = t + 2; s < stop;) {
                const char *semi = memchr(s, ';', (size_t)(stop - s));
                const char *e = semi ? semi : stop;
                const char *k = s;
                while (k < e && (*k == ' ' || *k == '\t'))
                    k++;
                if (e - k >= 4 && !strncasecmp(k, "cmnt", 4))
                    break;
                command(&b, &st, s, (size_t)(e - s));
                s = semi ? semi + 1 : stop;
            }
            for (const char *s = t; s < (end ? end + 2 : stop); s += utf8_len(s))
                at++;
            t = end ? end + 2 : stop;
            continue;
        }
        if ((unsigned char)*t <= ' ') {
            put_char(&b, t, 1);
            t++;
            at++;
            continue;
        }
        /* A word: everything up to a space or a command. */
        const char *w = t;
        uint32_t from = at;
        bool digits = false;
        while (*w && (unsigned char)*w > ' ' && !(w[0] == '[' && w[1] == '[')) {
            digits |= *w >= '0' && *w <= '9';
            w += utf8_len(w);
            at++;
        }
        begin(&b, &st);
        putf(&b, "<mark name=\"w%u:%u\"/>", (unsigned)from, (unsigned)(at - from));
        if (st.emphasis)
            puts_(&b, st.emphasis > 0 ? "<emphasis level=\"strong\">" : "<emphasis level=\"reduced\">");
        bool spell = st.char_literal || (st.number_literal && digits);
        if (spell)
            puts_(&b, "<say-as interpret-as=\"characters\">");
        for (const char *s = t; s < w; s += utf8_len(s))
            put_char(&b, s, utf8_len(s));
        if (spell)
            puts_(&b, "</say-as>");
        if (st.emphasis)
            puts_(&b, "</emphasis>");
        st.emphasis = 0;
        /* A sentence ends at a word ending in . ! or ?, before any
         * closing quotes and brackets. */
        const char *e = w;
        while (e > t && (e[-1] == '"' || e[-1] == '\'' || e[-1] == ')' || e[-1] == ']'))
            e--;
        if (e > t && (e[-1] == '.' || e[-1] == '!' || e[-1] == '?'))
            end_sentence(&b, &st);
        t = w;
    }
    st.changed = false;
    end_sentence(&b, &st);
    puts_(&b, "</speak>");
    return b.s;
}

/* ---------------------------------------------------------------------- */
/* The classic voices' host voices: the profile table */

/* Where gender and age alone don't choose well: a voice type, or one of the
 * synthesizer's voices ('+' and an eSpeak NG variant, or its whole name).
 * A voice it doesn't have falls back to gender and age. */
static const struct {
    const char *voice, *spec;
} profile[] = {
    { "Albert", "+croak" },      /* hoarse */
    { "Bad News", "male3" },     /* low and slow */
    { "Bruce", "male2" },        /* not Fred */
    { "Kathy", "female2" },      /* not Agnes or Victoria */
    { "Trinoids", "+Robosoft" }, /* robots */
    { "Whisper", "+whisper" },
    { "Zarvox", "+Robosoft" },
};

static const char *const type_names[] = { "", "male1", "male2", "male3", "female1", "female2", "female3",
                                           "child_male", "child_female" };

/* By gender (0 none, 1 male, 2 female) and age: children under 14, men and
 * women from 45 the third (older) voice; the novelty voices, which have no
 * gender, the second male one. */
static int type_for(int gender, int age)
{
    if (age > 0 && age < 14)
        return gender == 2 ? SPD_CHILD_FEMALE : SPD_CHILD_MALE;
    if (gender == 2)
        return age >= 45 ? SPD_FEMALE3 : SPD_FEMALE1;
    if (gender == 1)
        return age >= 45 ? SPD_MALE3 : SPD_MALE1;
    return SPD_MALE2;
}

static int type_named(const char *s, size_t n)
{
    for (int i = 1; i <= SPD_CHILD_FEMALE; i++) {
        if (strlen(type_names[i]) != n)
            continue;
        bool eq = true;
        for (size_t k = 0; k < n && eq; k++)
            eq = tolower((unsigned char)s[k]) == type_names[i][k] || (s[k] == '-' && type_names[i][k] == '_');
        if (eq)
            return i;
    }
    return 0;
}

/* The mapping's changes ("Victoria=female2;Whisper=+whisper"). */
BB_HOST static char *voice_map;

void machine_set_speech_voices(const char *map)
{
    bb_host_free(voice_map);
    voice_map = NULL;
    if (map && *map && (voice_map = bb_host_malloc(strlen(map) + 1)))
        memcpy(voice_map, map, strlen(map) + 1);
}

/* The name without ", high quality" (MacinTalk Pro's), which speaks as the
 * voice it is a better copy of. */
static size_t base_name_len(const char *voice)
{
    const char *hq = strstr(voice, ", high quality");
    return hq ? (size_t)(hq - voice) : strlen(voice);
}

const char *speechd_voice_spec(const char *voice, int gender, int age, char *out, size_t size)
{
    if (!size)
        return out;
    out[0] = 0;
    size_t vn = voice ? base_name_len(voice) : 0;
    /* The user's mapping first, then the table. */
    for (const char *m = voice_map; m && *m && vn;) {
        const char *semi = strchr(m, ';');
        const char *e = semi ? semi : m + strlen(m);
        const char *eq = memchr(m, '=', (size_t)(e - m));
        const char *k = m;
        while (k < e && *k == ' ')
            k++;
        if (eq) {
            const char *ke = eq;
            while (ke > k && ke[-1] == ' ')
                ke--;
            if ((size_t)(ke - k) == vn && !strncasecmp(k, voice, vn)) {
                const char *v = eq + 1;
                while (v < e && *v == ' ')
                    v++;
                size_t n = (size_t)(e - v);
                while (n && v[n - 1] == ' ')
                    n--;
                if (n >= size)
                    n = size - 1;
                memcpy(out, v, n);
                out[n] = 0;
                return out;
            }
        }
        m = semi ? semi + 1 : e;
    }
    for (size_t i = 0; i < sizeof profile / sizeof profile[0] && vn; i++)
        if (strlen(profile[i].voice) == vn && !strncasecmp(profile[i].voice, voice, vn)) {
            snprintf(out, size, "%s", profile[i].spec);
            return out;
        }
    snprintf(out, size, "%s", type_names[type_for(gender, age)]);
    return out;
}

/* ---------------------------------------------------------------------- */
/* The connections */

#define MAX_CHANNELS 16 /* speech.c's */
#define BEGIN_WAIT 4.0  /* seconds a message may wait to begin */
#define QUIET_WAIT 10.0 /* and be silent once begun (longer than a pause between words) */

typedef struct {
    spd_connection *conn;
    int client;      /* its client ID, which events carry */
    size_t floor;    /* messages before this one are over for the program */
    size_t msg;      /* the one being said (0: none) */
    double said_at, heard_at; /* when it was given, and the last event (0: none yet) */
    bool speaking, paused;
    char spec[128];  /* the voice it was given */
} sd_channel;

BB_HOST static sd_channel chans[MAX_CHANNELS];
BB_HOST static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
BB_HOST static spd_connection *control; /* for the voice list, and to know the server answers */
BB_HOST static bool installed, warned;
BB_HOST static double volume_scale = 1;
/* The synthesizer's voices in the language, listed when first wanted. */
BB_HOST static spd_voice **voices;
BB_HOST static bool voices_listed;
BB_HOST static pthread_t watchdog;

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static sd_channel *chan_of_client(size_t client)
{
    for (int i = 0; i < MAX_CHANNELS; i++)
        if (chans[i].conn && chans[i].client >= 0 && (size_t)chans[i].client == client)
            return &chans[i];
    return NULL;
}

/* Events, on libspeechd's thread: never calls back into libspeechd, whose
 * reader this is. */
static void event(size_t msg, size_t client, int state, const char *mark)
{
    pthread_mutex_lock(&lock);
    sd_channel *c = chan_of_client(client);
    if (!c || msg < c->floor) { /* stopped, replaced or given up on */
        pthread_mutex_unlock(&lock);
        return;
    }
    int id = (int)(c - chans);
    c->heard_at = now();
    /* (Its ID not known yet: the message being given.) */
    bool over = (state == SPD_EVENT_END || state == SPD_EVENT_CANCEL) && (msg == c->msg || c->msg == (size_t)-1);
    if (over) {
        c->speaking = false;
        c->floor = msg + 1;
    }
    pthread_mutex_unlock(&lock);
    if (state == SPD_EVENT_INDEX_MARK && mark) {
        unsigned a, n;
        if (sscanf(mark, "w%u:%u", &a, &n) == 2)
            machine_speech_event(id, 1, (int32_t)a, (int32_t)n);
        else if (mark[0] == 's')
            machine_speech_event(id, 2, (int32_t)strtoul(mark + 1, NULL, 10), 0);
    }
    if (over)
        machine_speech_event(id, 0, 0, 0);
}

static void on_event(size_t msg, size_t client, int state) { event(msg, client, state, NULL); }
static void on_mark(size_t msg, size_t client, int state, char *mark) { event(msg, client, state, mark); }

/* An utterance speech-dispatcher hasn't begun or has gone quiet in is over
 * for the program: without working audio it ends nothing. */
static void *watch(void *arg)
{
    (void)arg;
    for (;;) {
        usleep(250000);
        int over[MAX_CHANNELS], nover = 0;
        bool first = false;
        pthread_mutex_lock(&lock);
        double t = now();
        for (int i = 0; i < MAX_CHANNELS; i++) {
            sd_channel *c = &chans[i];
            if (!c->conn || !c->speaking || c->paused || c->msg == (size_t)-1)
                continue;
            if (c->heard_at ? t - c->heard_at > QUIET_WAIT : t - c->said_at > BEGIN_WAIT) {
                c->speaking = false;
                c->floor = c->msg + 1;
                over[nover++] = i;
                first |= !warned;
                warned = true;
            }
        }
        pthread_mutex_unlock(&lock);
        if (first)
            fprintf(stderr, "bluebox: speech-dispatcher isn't saying anything (is its audio output set up?); "
                            "its utterances end after a few silent seconds\n");
        for (int i = 0; i < nover; i++) {
            LOGF(LOG_SPEECH, "speech: channel %d: speech-dispatcher said nothing, so it is done\n", over[i]);
            machine_speech_event(over[i], 0, 0, 0);
        }
    }
    return NULL;
}

static spd_connection *open_connection(char **error)
{
    spd_connection *c = spd.open2("bluebox", "speech", NULL, SPD_MODE_THREADED, NULL, 1, error);
    if (!c)
        return NULL;
    c->begin = c->end = c->cancel = c->pause = c->resume = on_event;
    c->im = on_mark;
    spd.set_notification_on(c, SPD_ALL);
    spd.set_data_mode(c, SPD_DATA_SSML);
    return c;
}

/* The language the synthesizer's voices are chosen in: the locale's
 * (en_US.UTF-8 is en-us), else American English. */
static void language(char *out, size_t size)
{
    const char *l = getenv("LC_ALL");
    if (!l || !*l)
        l = getenv("LC_MESSAGES");
    if (!l || !*l)
        l = getenv("LANG");
    if (!l || !*l || !strcmp(l, "C") || !strcmp(l, "POSIX") || !strncmp(l, "C.", 2))
        l = "en_US";
    size_t n = 0;
    for (; l[n] && l[n] != '.' && l[n] != '@' && n + 1 < size; n++)
        out[n] = l[n] == '_' ? '-' : (char)tolower((unsigned char)l[n]);
    out[n] = 0;
}

/* A synthesizer's voice: by name, or (+variant) the language's with that
 * variant; NULL if there is none. */
static const char *synthesis_voice(const char *spec)
{
    if (!voices_listed) {
        voices_listed = true;
        voices = control && spd.list_synthesis_voices ? spd.list_synthesis_voices(control) : NULL;
    }
    if (!voices)
        return NULL;
    if (spec[0] != '+') {
        for (int i = 0; voices[i]; i++)
            if (voices[i]->name && !strcmp(voices[i]->name, spec))
                return voices[i]->name;
        return NULL;
    }
    char lang[32];
    language(lang, sizeof lang);
    size_t primary = strcspn(lang, "-");
    const char *best = NULL;
    int best_score = 0;
    for (int i = 0; voices[i]; i++) {
        spd_voice *v = voices[i];
        if (!v->name || !v->language || !v->variant || strcasecmp(v->variant, spec + 1))
            continue;
        int score = !strcasecmp(v->language, lang) ? 3
                    : !strncasecmp(v->language, lang, primary) && (!v->language[primary] || v->language[primary] == '-') ? 2
                    : !strncasecmp(v->language, "en", 2) ? 1
                                                         : 0;
        if (score > best_score) {
            best_score = score;
            best = v->name;
        }
    }
    return best;
}

static int clamp100(double v) { return v < -100 ? -100 : v > 100 ? 100 : (int)lround(v); }

/* Words a minute as speech-dispatcher's rate (-100 to 100 around the
 * synthesizer's normal rate): eSpeak NG's module has 80, 170 and 449
 * words a minute there, which the others roughly follow. */
static int spd_rate(double wpm)
{
    if (wpm <= 0)
        return 0;
    return clamp100(wpm >= 170 ? (wpm - 170) / (449 - 170) * 100 : (wpm - 170) / (170 - 80) * 100);
}

/* Give the channel its voice and settings, opening its connection. */
static bool prepare(sd_channel *c, const machine_speech_request *rq)
{
    char spec[128];
    speechd_voice_spec(rq->host_voice ? rq->host_voice : rq->voice, rq->gender, rq->age, spec, sizeof spec);
    if (c->conn && strcmp(spec, c->spec)) {
        /* A voice type after a synthesizer's voice would keep the latter:
         * a new connection starts clean. */
        spd.cancel(c->conn);
        spd.close(c->conn);
        pthread_mutex_lock(&lock);
        c->conn = NULL;
        pthread_mutex_unlock(&lock);
    }
    if (!c->conn) {
        char *error = NULL;
        spd_connection *conn = open_connection(&error);
        if (!conn) {
            LOGF(LOG_SPEECH, "speech: speech-dispatcher: %s\n", error ? error : "can't connect");
            bb_host_free(error); /* libspeechd's */
            return false;
        }
        int client = spd.get_client_id(conn);
        int type = type_named(spec, strlen(spec));
        const char *named = type ? NULL : synthesis_voice(spec);
        if (!type && !named) /* not this synthesizer's: by gender and age */
            type = type_for(rq->gender, rq->age);
        if (named)
            spd.set_synthesis_voice(conn, named);
        else
            spd.set_voice_type(conn, type);
        LOGF(LOG_SPEECH, "speech: channel %d's voice %s speaks as %s\n", rq->channel, rq->host_voice ? rq->host_voice : rq->voice,
             named ? named : type_names[type]);
        pthread_mutex_lock(&lock);
        c->conn = conn;
        c->client = client;
        snprintf(c->spec, sizeof c->spec, "%s", spec);
        pthread_mutex_unlock(&lock);
    }
    spd.set_voice_rate(c->conn, spd_rate(rq->rate));
    spd.set_voice_pitch(c->conn, clamp100((rq->pitch - 46) * 100 / 12));
    spd.set_voice_pitch_range(c->conn, clamp100((rq->modulation - 35) * 100 / 35));
    spd.set_volume(c->conn, clamp100(rq->volume * volume_scale * 200 - 100));
    return true;
}

/* Stop what the channel is saying: whatever it reports of it is stale. */
static void stop(sd_channel *c)
{
    pthread_mutex_lock(&lock);
    bool was = c->speaking;
    c->speaking = c->paused = false;
    c->floor = c->msg + 1;
    spd_connection *conn = c->conn;
    pthread_mutex_unlock(&lock);
    if (conn && was)
        spd.cancel(conn);
}

static void request(const machine_speech_request *rq, void *ctx)
{
    (void)ctx;
    if (rq->channel < 0 || rq->channel >= MAX_CHANNELS)
        return;
    sd_channel *c = &chans[rq->channel];
    switch (rq->op) {
    case MACHINE_SPEECH_SPEAK: {
        stop(c);
        char *ssml = speechd_ssml(rq->text, rq->rate, rq->pitch, rq->modulation, rq->volume);
        if (!ssml || !prepare(c, rq)) {
            bb_host_free(ssml);
            machine_speech_event(rq->channel, 0, 0, 0);
            return;
        }
        pthread_mutex_lock(&lock);
        c->speaking = true;
        c->said_at = now();
        c->heard_at = 0;
        c->msg = (size_t)-1; /* its events, before its ID is known, are its own */
        pthread_mutex_unlock(&lock);
        int id = spd.say(c->conn, SPD_MESSAGE, ssml);
        bb_host_free(ssml);
        pthread_mutex_lock(&lock);
        bool failed = id < 0;
        if (failed) {
            c->speaking = false;
            c->msg = 0;
        } else if (c->speaking) {
            c->msg = (size_t)id;
        } else { /* it ended already */
            c->msg = (size_t)id;
            c->floor = (size_t)id + 1;
        }
        pthread_mutex_unlock(&lock);
        if (failed)
            machine_speech_event(rq->channel, 0, 0, 0);
        break;
    }
    case MACHINE_SPEECH_STOP:
        stop(c);
        break;
    case MACHINE_SPEECH_PAUSE:
        if (c->conn) {
            pthread_mutex_lock(&lock);
            c->paused = true;
            pthread_mutex_unlock(&lock);
            spd.pause(c->conn);
        }
        break;
    case MACHINE_SPEECH_CONTINUE:
        if (c->conn) {
            pthread_mutex_lock(&lock);
            c->paused = false;
            c->heard_at = c->heard_at ? now() : 0;
            c->said_at = now();
            pthread_mutex_unlock(&lock);
            spd.resume(c->conn);
        }
        break;
    case MACHINE_SPEECH_DISPOSE:
        stop(c);
        if (c->conn) {
            spd_connection *conn = c->conn;
            pthread_mutex_lock(&lock);
            c->conn = NULL;
            c->spec[0] = 0;
            pthread_mutex_unlock(&lock);
            spd.close(conn);
        }
        break;
    case MACHINE_SPEECH_PHONEMES: /* none: the Speech Manager's own */
        if (rq->result && rq->result_size)
            rq->result[0] = 0;
        break;
    }
}

static void *open_library(void)
{
    const char *env = getenv("BLUEBOX_LIBSPEECHD");
    if (env && *env)
        return dlopen(env, RTLD_NOW | RTLD_LOCAL);
    static const char *const names[] = { "libspeechd.so.2", "libspeechd.so", "libspeechd.2.dylib", "libspeechd.dylib" };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        void *h = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
        if (h)
            return h;
    }
    return NULL;
}

bool machine_set_speech_speechd(char *why, size_t why_size)
{
    if (installed) {
        machine_set_speech_handler(request, NULL);
        return true;
    }
    if (why && why_size)
        why[0] = 0;
    void *h = open_library();
    if (!h) {
        if (why)
            snprintf(why, why_size, "libspeechd isn't installed (speech-dispatcher's library, libspeechd.so.2)");
        return false;
    }
    bool ok = true;
#define SYM(field, name)                                   \
    do {                                                   \
        *(void **)&spd.field = dlsym(h, name);             \
        ok &= spd.field != NULL;                           \
    } while (0)
    SYM(open2, "spd_open2");
    SYM(close, "spd_close");
    SYM(say, "spd_say");
    SYM(cancel, "spd_cancel");
    SYM(pause, "spd_pause");
    SYM(resume, "spd_resume");
    SYM(get_client_id, "spd_get_client_id");
    SYM(set_notification_on, "spd_set_notification_on");
    SYM(set_data_mode, "spd_set_data_mode");
    SYM(set_voice_type, "spd_set_voice_type");
    SYM(set_synthesis_voice, "spd_set_synthesis_voice");
    SYM(set_voice_rate, "spd_set_voice_rate");
    SYM(set_voice_pitch, "spd_set_voice_pitch");
    SYM(set_voice_pitch_range, "spd_set_voice_pitch_range");
    SYM(set_volume, "spd_set_volume");
#undef SYM
    *(void **)&spd.list_synthesis_voices = dlsym(h, "spd_list_synthesis_voices");
    if (!ok) {
        if (why)
            snprintf(why, why_size, "libspeechd is too old (it lacks spd_open2 or spd_get_client_id)");
        dlclose(h);
        return false;
    }
    char *error = NULL;
    control = open_connection(&error); /* started by libspeechd if it isn't running */
    if (!control) {
        if (why)
            snprintf(why, why_size, "speech-dispatcher doesn't answer (%s)", error ? error : "no server");
        bb_host_free(error); /* libspeechd's */
        return false;
    }
    const char *scale = getenv("BLUEBOX_SPEECH_VOLUME");
    if (scale && *scale)
        volume_scale = fmax(0, strtod(scale, NULL));
    const char *map = getenv("BLUEBOX_SPEECH_VOICES");
    if (map && *map && !voice_map)
        machine_set_speech_voices(map);
    for (int i = 0; i < MAX_CHANNELS; i++)
        chans[i].client = -1;
    pthread_create(&watchdog, NULL, watch, NULL);
    pthread_detach(watchdog);
    installed = true;
    machine_set_speech_handler(request, NULL);
    return true;
}
