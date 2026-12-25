#ifndef PW_JSON_H
#define PW_JSON_H

#include <stddef.h>

/* ------------------------------------------------------------------
 * 极简 JSON 解析器（只读 DOM，无依赖，可单独编译）
 *
 * 只为「型号能力数据库」服务，刻意不做成通用库：
 *   - 支持 object / array / string / number / true / false / null
 *   - \uXXXX 与代理对正确转 UTF-8
 *   - 不支持注释与尾逗号（严格 JSON）
 *
 * 用法：
 *   pj_node *root = pj_parse(text, err, sizeof(err));
 *   if (!root) { fprintf(stderr, "%s\n", err); return 1; }
 *   pj_node *m = pj_get(root, "models");
 *   for (int i = 0; i < pj_len(m); i++) {
 *       pj_node *e = pj_at(m, i);
 *       const char *id = pj_str(pj_get(e, "id"));
 *   }
 *   pj_free(root);
 * ------------------------------------------------------------------ */

typedef enum {
    PJ_NULL = 0, PJ_BOOL, PJ_NUM, PJ_STR, PJ_ARR, PJ_OBJ
} pj_type;

typedef struct pj_node pj_node;
struct pj_node {
    pj_type type;
    double num;          /* PJ_NUM */
    int    bval;         /* PJ_BOOL */
    char  *str;          /* PJ_STR（已解码） */
    pj_node **items;     /* PJ_ARR / PJ_OBJ 的子节点 */
    char   **keys;       /* PJ_OBJ 的键（与 items 一一对应） */
    int     n;
};

/* 解析文本；成功返回根节点（用 pj_free 释放），失败返回 NULL 并把原因写入 err */
pj_node *pj_parse(const char *text, char *err, size_t errsz);
void     pj_free(pj_node *n);

/* 取对象成员（key 不存在返回 NULL；n 非 OBJ 返回 NULL） */
pj_node *pj_get(const pj_node *obj, const char *key);
/* 数组长度 / 第 i 项 */
int      pj_len(const pj_node *arr);
pj_node *pj_at(const pj_node *arr, int i);
/* 对象第 i 个键 */
const char *pj_key_at(const pj_node *obj, int i);

/* 带类型的便捷读取 */
const char *pj_str(const pj_node *n);           /* 非字符串返回 NULL */
double      pj_num(const pj_node *n, double def);/* 非数字返回 def */
int         pj_bool(const pj_node *n, int def);  /* 非布尔返回 def */

#endif /* PW_JSON_H */
