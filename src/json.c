#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

/* ------------------------------------------------------------------
 * 极简 JSON 解析器：递归下降，直接在 malloc 出来的 DOM 上工作。
 * 出错即返回 NULL，并把原因写进 err（调用方决定要不要打印）。
 * ------------------------------------------------------------------ */

typedef struct {
    const char *p;
    char *err;
    size_t errsz;
    int depth;
} pj_ctx;

#define PJ_MAX_DEPTH 64

static void pj_fail(pj_ctx *c, const char *msg) {
    if (c->err && c->errsz && !c->err[0])
        snprintf(c->err, c->errsz, "%s", msg);
}

static pj_node *pj_node_new(pj_type t) {
    pj_node *n = calloc(1, sizeof(*n));
    if (n) n->type = t;
    return n;
}

void pj_free(pj_node *n) {
    if (!n) return;
    for (int i = 0; i < n->n; i++) {
        if (n->items) pj_free(n->items[i]);
        if (n->keys) free(n->keys[i]);
    }
    free(n->items);
    free(n->keys);
    free(n->str);
    free(n);
}

static void pj_skip_ws(pj_ctx *c) {
    while (*c->p) {
        unsigned char ch = (unsigned char)*c->p;
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') { c->p++; continue; }
        break;
    }
}

/* 追加 UTF-8 编码的码点 */
static int pj_utf8_append(char *buf, size_t *len, unsigned cp) {
    if (cp < 0x80) {
        if (*len + 1 >= 4096) return 0;
        buf[(*len)++] = (char)cp;
    } else if (cp < 0x800) {
        if (*len + 2 >= 4096) return 0;
        buf[(*len)++] = (char)(0xC0 | (cp >> 6));
        buf[(*len)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        if (*len + 3 >= 4096) return 0;
        buf[(*len)++] = (char)(0xE0 | (cp >> 12));
        buf[(*len)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[(*len)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        if (*len + 4 >= 4096) return 0;
        buf[(*len)++] = (char)(0xF0 | (cp >> 18));
        buf[(*len)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        buf[(*len)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[(*len)++] = (char)(0x80 | (cp & 0x3F));
    }
    return 1;
}

static int pj_hex4(const char *p, unsigned *out) {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char ch = p[i];
        v <<= 4;
        if (ch >= '0' && ch <= '9') v |= (unsigned)(ch - '0');
        else if (ch >= 'a' && ch <= 'f') v |= (unsigned)(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') v |= (unsigned)(ch - 'A' + 10);
        else return 0;
    }
    *out = v;
    return 1;
}

/* 解析字符串字面量（调用时 *p 指向起始引号） */
static char *pj_parse_string_raw(pj_ctx *c) {
    if (*c->p != '"') { pj_fail(c, "期望字符串"); return NULL; }
    c->p++;
    size_t cap = 64, len = 0;
    char *out = malloc(cap);
    if (!out) { pj_fail(c, "内存不足"); return NULL; }
    while (*c->p) {
        unsigned char ch = (unsigned char)*c->p;
        if (ch == '"') {
            c->p++;
            out[len] = 0;
            return out;
        }
        if (ch == '\\') {
            c->p++;
            char esc = *c->p;
            switch (esc) {
                case '"':  if (len + 1 >= cap) goto grow; out[len++] = '"';  c->p++; break;
                case '\\': if (len + 1 >= cap) goto grow; out[len++] = '\\'; c->p++; break;
                case '/':  if (len + 1 >= cap) goto grow; out[len++] = '/';  c->p++; break;
                case 'b':  if (len + 1 >= cap) goto grow; out[len++] = '\b'; c->p++; break;
                case 'f':  if (len + 1 >= cap) goto grow; out[len++] = '\f'; c->p++; break;
                case 'n':  if (len + 1 >= cap) goto grow; out[len++] = '\n'; c->p++; break;
                case 'r':  if (len + 1 >= cap) goto grow; out[len++] = '\r'; c->p++; break;
                case 't':  if (len + 1 >= cap) goto grow; out[len++] = '\t'; c->p++; break;
                case 'u': {
                    unsigned cp;
                    if (!pj_hex4(c->p + 1, &cp)) { pj_fail(c, "非法 \\u 转义"); free(out); return NULL; }
                    c->p += 5;
                    /* 代理对：\uD83D\uDE00 -> U+1F600 */
                    if (cp >= 0xD800 && cp <= 0xDBFF && c->p[0] == '\\' && c->p[1] == 'u') {
                        unsigned lo;
                        if (pj_hex4(c->p + 2, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            c->p += 6;
                        }
                    }
                    if (len + 4 >= cap) goto grow;
                    if (!pj_utf8_append(out, &len, cp)) { pj_fail(c, "字符串过长"); free(out); return NULL; }
                    break;
                }
                default:
                    pj_fail(c, "未知转义字符");
                    free(out);
                    return NULL;
            }
            continue;
        }
        if (len + 1 >= cap) goto grow;
        out[len++] = (char)ch;
        c->p++;
        continue;
    grow:
        {
            size_t ncap = cap * 2;
            char *nb = realloc(out, ncap);
            if (!nb) { pj_fail(c, "内存不足"); free(out); return NULL; }
            out = nb; cap = ncap;
        }
    }
    pj_fail(c, "字符串未闭合");
    free(out);
    return NULL;
}

static pj_node *pj_parse_value(pj_ctx *c);

static int pj_push(pj_node *parent, char *key, pj_node *child) {
    pj_node **ni = realloc(parent->items, sizeof(pj_node *) * (size_t)(parent->n + 1));
    if (!ni) return 0;
    parent->items = ni;
    if (parent->type == PJ_OBJ) {
        char **nk = realloc(parent->keys, sizeof(char *) * (size_t)(parent->n + 1));
        if (!nk) return 0;
        parent->keys = nk;
        parent->keys[parent->n] = key;
    }
    parent->items[parent->n] = child;
    parent->n++;
    return 1;
}

static pj_node *pj_parse_object(pj_ctx *c) {
    pj_node *obj = pj_node_new(PJ_OBJ);
    if (!obj) { pj_fail(c, "内存不足"); return NULL; }
    c->p++;  /* '{' */
    pj_skip_ws(c);
    if (*c->p == '}') { c->p++; return obj; }
    for (;;) {
        pj_skip_ws(c);
        char *key = pj_parse_string_raw(c);
        if (!key) { pj_free(obj); return NULL; }
        pj_skip_ws(c);
        if (*c->p != ':') { pj_fail(c, "对象里缺 ':'"); free(key); pj_free(obj); return NULL; }
        c->p++;
        pj_node *val = pj_parse_value(c);
        if (!val) { free(key); pj_free(obj); return NULL; }
        if (!pj_push(obj, key, val)) {
            pj_fail(c, "内存不足"); free(key); pj_free(val); pj_free(obj); return NULL;
        }
        pj_skip_ws(c);
        if (*c->p == ',') { c->p++; continue; }
        if (*c->p == '}') { c->p++; return obj; }
        pj_fail(c, "对象里缺 ',' 或 '}'");
        pj_free(obj);
        return NULL;
    }
}

static pj_node *pj_parse_array(pj_ctx *c) {
    pj_node *arr = pj_node_new(PJ_ARR);
    if (!arr) { pj_fail(c, "内存不足"); return NULL; }
    c->p++;  /* '[' */
    pj_skip_ws(c);
    if (*c->p == ']') { c->p++; return arr; }
    for (;;) {
        pj_node *val = pj_parse_value(c);
        if (!val) { pj_free(arr); return NULL; }
        if (!pj_push(arr, NULL, val)) {
            pj_fail(c, "内存不足"); pj_free(val); pj_free(arr); return NULL;
        }
        pj_skip_ws(c);
        if (*c->p == ',') { c->p++; continue; }
        if (*c->p == ']') { c->p++; return arr; }
        pj_fail(c, "数组里缺 ',' 或 ']'");
        pj_free(arr);
        return NULL;
    }
}

static pj_node *pj_parse_value(pj_ctx *c) {
    pj_skip_ws(c);
    if (c->depth > PJ_MAX_DEPTH) { pj_fail(c, "嵌套太深"); return NULL; }
    char ch = *c->p;
    if (ch == '{') { c->depth++; pj_node *n = pj_parse_object(c); c->depth--; return n; }
    if (ch == '[') { c->depth++; pj_node *n = pj_parse_array(c);  c->depth--; return n; }
    if (ch == '"') {
        char *s = pj_parse_string_raw(c);
        if (!s) return NULL;
        pj_node *n = pj_node_new(PJ_STR);
        if (!n) { free(s); pj_fail(c, "内存不足"); return NULL; }
        n->str = s;
        return n;
    }
    if (!strncmp(c->p, "true", 4)) {
        c->p += 4;
        pj_node *n = pj_node_new(PJ_BOOL);
        if (n) n->bval = 1;
        else pj_fail(c, "内存不足");
        return n;
    }
    if (!strncmp(c->p, "false", 5)) {
        c->p += 5;
        pj_node *n = pj_node_new(PJ_BOOL);
        if (n) n->bval = 0;
        else pj_fail(c, "内存不足");
        return n;
    }
    if (!strncmp(c->p, "null", 4)) {
        c->p += 4;
        pj_node *n = pj_node_new(PJ_NULL);
        if (!n) pj_fail(c, "内存不足");
        return n;
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
        char *end = NULL;
        double v = strtod(c->p, &end);
        if (end == c->p) { pj_fail(c, "非法数字"); return NULL; }
        c->p = end;
        pj_node *n = pj_node_new(PJ_NUM);
        if (!n) { pj_fail(c, "内存不足"); return NULL; }
        n->num = v;
        return n;
    }
    pj_fail(c, "无法识别的记号");
    return NULL;
}

pj_node *pj_parse(const char *text, char *err, size_t errsz) {
    if (err && errsz) err[0] = 0;
    if (!text) { if (err && errsz) snprintf(err, errsz, "空输入"); return NULL; }
    pj_ctx c = { .p = text, .err = err, .errsz = errsz, .depth = 0 };
    pj_node *root = pj_parse_value(&c);
    if (!root) return NULL;
    pj_skip_ws(&c);
    if (*c.p) {
        pj_fail(&c, "尾部有多余内容");
        pj_free(root);
        return NULL;
    }
    return root;
}

pj_node *pj_get(const pj_node *obj, const char *key) {
    if (!obj || obj->type != PJ_OBJ || !key) return NULL;
    for (int i = 0; i < obj->n; i++)
        if (obj->keys[i] && strcmp(obj->keys[i], key) == 0) return obj->items[i];
    return NULL;
}

int pj_len(const pj_node *arr) {
    if (!arr) return 0;
    if (arr->type != PJ_ARR && arr->type != PJ_OBJ) return 0;
    return arr->n;
}

pj_node *pj_at(const pj_node *arr, int i) {
    if (!arr || i < 0 || i >= arr->n) return NULL;
    return arr->items[i];
}

const char *pj_key_at(const pj_node *obj, int i) {
    if (!obj || obj->type != PJ_OBJ || i < 0 || i >= obj->n) return NULL;
    return obj->keys[i];
}

const char *pj_str(const pj_node *n) {
    if (!n || n->type != PJ_STR) return NULL;
    return n->str;
}

double pj_num(const pj_node *n, double def) {
    if (!n || n->type != PJ_NUM) return def;
    return n->num;
}

int pj_bool(const pj_node *n, int def) {
    if (!n || n->type != PJ_BOOL) return def;
    return n->bval;
}
