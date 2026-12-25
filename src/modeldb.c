#include "modeldb.h"
#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* ------------------------------------------------------------------
 * 型号能力数据库：内置 JSON（构建时生成 src/models_data.h）
 * + 用户覆盖（~/.config/powernwz/models.json，同 id 整条替换）
 * ------------------------------------------------------------------ */

#include "models_data.h"

typedef struct {
    pw_model_caps *v;
    int n, cap;
    bool loaded;
    pw_model_caps fallback;   /* default 条目（无匹配时用） */
    bool has_fallback;
} pw_modeldb;

static pw_modeldb g_db;

static char *dup_str(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void free_caps(pw_model_caps *m) {
    if (!m) return;
    free(m->id);
    free(m->series);
    for (int i = 0; i < m->nmatch; i++) free(m->match[i]);
    free(m->match);
    for (int i = 0; i < m->naudio; i++) free(m->audio[i]);
    free(m->audio);
    for (int i = 0; i < m->nvideo; i++) free(m->video[i]);
    free(m->video);
    free(m->manual);
    free(m->note);
    memset(m, 0, sizeof(*m));
}

/* 取字符串数组（每个元素小写化拷贝）；返回 NULL 且 *n=0 表示不存在 */
static char **read_strlist(const pj_node *obj, const char *key, int *n) {
    *n = 0;
    pj_node *a = pj_get(obj, key);
    if (!a || a->type != PJ_ARR) return NULL;
    int cnt = pj_len(a);
    if (cnt <= 0) return NULL;
    char **v = calloc((size_t)cnt, sizeof(char *));
    if (!v) return NULL;
    int k = 0;
    for (int i = 0; i < cnt; i++) {
        const char *s = pj_str(pj_at(a, i));
        if (!s || !*s) continue;
        char *d = dup_str(s);
        if (!d) continue;
        for (char *p = d; *p; p++) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p - 'A' + 'a');
        v[k++] = d;
    }
    *n = k;
    if (k == 0) { free(v); return NULL; }
    return v;
}

/* 从 JSON 对象解析一个模型条目；base 为同 id 的内置条目（用于逐字段继承），可为 NULL */
static bool parse_entry(const pj_node *obj, const pw_model_caps *base, pw_model_caps *out) {
    if (!obj || obj->type != PJ_OBJ) return false;
    memset(out, 0, sizeof(*out));
    const char *id = pj_str(pj_get(obj, "id"));
    if (!id || !*id) return false;
    out->id = dup_str(id);
    const char *series = pj_str(pj_get(obj, "series"));
    out->series = dup_str(series && *series ? series : (base && base->series ? base->series : id));
    out->match = read_strlist(obj, "match", &out->nmatch);
    out->audio = read_strlist(obj, "audio", &out->naudio);
    out->video = read_strlist(obj, "video", &out->nvideo);
    out->hires = pj_bool(pj_get(obj, "hires"), base ? base->hires : 0) != 0;
    out->max_rate = (int)pj_num(pj_get(obj, "max_rate"), base ? base->max_rate : 0);
    out->max_bits = (int)pj_num(pj_get(obj, "max_bits"), base ? base->max_bits : 0);
    const char *manual = pj_str(pj_get(obj, "manual"));
    out->manual = dup_str(manual ? manual : (base && base->manual ? base->manual : ""));
    const char *note = pj_str(pj_get(obj, "note"));
    out->note = dup_str(note ? note : (base && base->note ? base->note : ""));
    return true;
}

/* 缺失的字段从 base 深拷贝过来（用户覆盖只需写想改的字段） */
static void inherit_missing(pw_model_caps *dst, const pw_model_caps *base) {
    if (!base) return;
    if (!dst->match && base->match) {
        dst->match = calloc((size_t)base->nmatch, sizeof(char *));
        if (dst->match) {
            for (int i = 0; i < base->nmatch; i++) dst->match[i] = dup_str(base->match[i]);
            dst->nmatch = base->nmatch;
        }
    }
    if (!dst->audio && base->audio) {
        dst->audio = calloc((size_t)base->naudio, sizeof(char *));
        if (dst->audio) {
            for (int i = 0; i < base->naudio; i++) dst->audio[i] = dup_str(base->audio[i]);
            dst->naudio = base->naudio;
        }
    }
    if (!dst->video && base->video) {
        dst->video = calloc((size_t)base->nvideo, sizeof(char *));
        if (dst->video) {
            for (int i = 0; i < base->nvideo; i++) dst->video[i] = dup_str(base->video[i]);
            dst->nvideo = base->nvideo;
        }
    }
}

/* 向数据库追加一个条目（深拷贝）；同 id 则替换（字段级继承见 inherit_missing） */
static bool db_put(pw_model_caps *src) {
    for (int i = 0; i < g_db.n; i++) {
        if (strcasecmp(g_db.v[i].id, src->id) == 0) {
            inherit_missing(src, &g_db.v[i]);
            free_caps(&g_db.v[i]);
            g_db.v[i] = *src;
            return true;
        }
    }
    if (!src->match || src->nmatch == 0) {
        src->match = calloc(1, sizeof(char *));
        if (src->match) { src->match[0] = dup_str(src->id); src->nmatch = src->match[0] ? 1 : 0; }
    }
    if (g_db.n >= g_db.cap) {
        int nc = g_db.cap ? g_db.cap * 2 : 16;
        pw_model_caps *nv = realloc(g_db.v, sizeof(pw_model_caps) * (size_t)nc);
        if (!nv) return false;
        g_db.v = nv;
        g_db.cap = nc;
    }
    g_db.v[g_db.n++] = *src;
    return true;
}

/* 解析一份模型 JSON 文本；is_user=true 时允许覆盖内置条目 */
static void load_json(const char *text, bool is_user) {
    char err[160] = {0};
    pj_node *root = pj_parse(text, err, sizeof(err));
    if (!root) {
        if (is_user) fprintf(stderr, "[modeldb] 用户 models.json 解析失败：%s\n", err);
        return;
    }
    pj_node *arr = pj_get(root, "models");
    if (!arr || arr->type != PJ_ARR) {
        if (is_user) fprintf(stderr, "[modeldb] 用户 models.json 缺少 models 数组\n");
        pj_free(root);
        return;
    }
    for (int i = 0; i < pj_len(arr); i++) {
        const pj_node *e = pj_at(arr, i);
        const char *eid = pj_str(pj_get(e, "id"));
        const pw_model_caps *base = NULL;
        if (eid) {
            for (int k = 0; k < g_db.n; k++)
                if (strcasecmp(g_db.v[k].id, eid) == 0) { base = &g_db.v[k]; break; }
        }
        pw_model_caps m;
        if (!parse_entry(e, base, &m)) continue;
        if (strcasecmp(m.id, "default") == 0) {
            free_caps(&g_db.fallback);
            g_db.fallback = m;
            g_db.has_fallback = true;
            continue;
        }
        if (!db_put(&m)) free_caps(&m);
    }
    pj_free(root);
}

static void load_user(void) {
    const char *home = getenv("HOME");
    if (!home || !*home) return;
    char path[1024];
    snprintf(path, sizeof(path), "%s/.config/powernwz/models.json", home);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 4 * 1024 * 1024) { fclose(f); return; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    buf[got] = 0;
    fclose(f);
    load_json(buf, true);
    free(buf);
}

void pw_modeldb_init(void) {
    if (g_db.loaded) return;
    g_db.loaded = true;
    load_json(PW_MODELS_JSON, false);
    load_user();
    if (!g_db.has_fallback) {
        /* 内置数据里没有 default 时给一个最保守的回退 */
        pw_model_caps fb;
        memset(&fb, 0, sizeof(fb));
        fb.id = dup_str("default");
        fb.series = dup_str("未知型号");
        fb.audio = calloc(3, sizeof(char *));
        fb.audio[0] = dup_str("mp3"); fb.audio[1] = dup_str("m4a"); fb.audio[2] = dup_str("wav");
        fb.naudio = 3;
        fb.video = calloc(1, sizeof(char *));
        fb.video[0] = dup_str("mp4");
        fb.nvideo = 1;
        fb.manual = dup_str("");
        fb.note = dup_str("未知型号，按最保守格式处理");
        g_db.fallback = fb;
        g_db.has_fallback = true;
    }
}

void pw_modeldb_free(void) {
    for (int i = 0; i < g_db.n; i++) free_caps(&g_db.v[i]);
    free(g_db.v);
    g_db.v = NULL; g_db.n = g_db.cap = 0;
    free_caps(&g_db.fallback);
    g_db.has_fallback = false;
    g_db.loaded = false;
}

static bool contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return false;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++)
        if (strncasecmp(p, needle, nl) == 0) return true;
    return false;
}

/* 在模型条目里找匹配：先精确 id，再按 match 列表最长匹配 */
const pw_model_caps *pw_model_find(const char *model) {
    pw_modeldb_init();
    if (model && *model) {
        for (int i = 0; i < g_db.n; i++)
            if (strcasecmp(g_db.v[i].id, model) == 0) return &g_db.v[i];
        int best = -1;
        size_t best_len = 0;
        for (int i = 0; i < g_db.n; i++) {
            for (int j = 0; j < g_db.v[i].nmatch; j++) {
                const char *pat = g_db.v[i].match[j];
                if (!pat || !*pat) continue;
                if (contains_ci(model, pat)) {
                    size_t l = strlen(pat);
                    if (l > best_len) { best_len = l; best = i; }
                }
            }
        }
        if (best >= 0) return &g_db.v[best];
    }
    return &g_db.fallback;
}

int pw_model_count(void) { pw_modeldb_init(); return g_db.n; }

const pw_model_caps *pw_model_at(int i) {
    pw_modeldb_init();
    if (i < 0 || i >= g_db.n) return NULL;
    return &g_db.v[i];
}

static bool ext_in(const char **v, int n, const char *ext) {
    if (!v || !ext) return false;
    for (int i = 0; i < n; i++)
        if (v[i] && strcasecmp(v[i], ext) == 0) return true;
    return false;
}

bool pw_model_supports_audio(const pw_model_caps *m, const char *ext) {
    if (!m) return false;
    return ext_in((const char **)m->audio, m->naudio, ext);
}

bool pw_model_supports_video(const pw_model_caps *m, const char *ext) {
    if (!m) return false;
    return ext_in((const char **)m->video, m->nvideo, ext);
}
