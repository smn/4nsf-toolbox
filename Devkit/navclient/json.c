/* json.c: minimal JSON DOM parser that unescapes strings in place. */
#include <stdlib.h>
#include <string.h>
#include "navcore.h"

#define CHUNK 2048
struct jarena { struct jarena *next; int used; jv nodes[CHUNK]; };

typedef struct { char *p; jarena **arena; int err; int depth; } jp;

static jv *node(jp *s)
{
    jarena *a = *s->arena;
    if (!a || a->used == CHUNK) {
        a = malloc(sizeof *a);
        if (!a) { s->err = 1; return NULL; }
        a->next = *s->arena; a->used = 0; *s->arena = a;
    }
    jv *v = &a->nodes[a->used++];
    memset(v, 0, sizeof *v);
    return v;
}

static void ws(jp *s) { while (*s->p == ' ' || *s->p == '\n' || *s->p == '\r' || *s->p == '\t') s->p++; }

static int hex4(const char *p)
{
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else return -1;
    }
    return v;
}

/* parse a string starting after the opening quote; returns the unescaped,
 * NUL-terminated text (UTF-8) inside the source buffer */
static char *string(jp *s)
{
    char *out = s->p, *start = s->p;
    for (;;) {
        char c = *s->p;
        if (c == 0) { s->err = 1; return NULL; }
        if (c == '"') { s->p++; break; }
        if (c == '\\') {
            s->p++;
            switch (*s->p) {
            case 'n': *out++ = '\n'; break;
            case 't': *out++ = '\t'; break;
            case 'r': *out++ = '\r'; break;
            case 'b': *out++ = '\b'; break;
            case 'f': *out++ = '\f'; break;
            case 'u': {
                int cp = hex4(s->p + 1);
                if (cp < 0) { s->err = 1; return NULL; }
                s->p += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && s->p[1] == '\\' && s->p[2] == 'u') {
                    int lo = hex4(s->p + 3);
                    if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); s->p += 6; }
                }
                if (cp < 0x80) *out++ = (char) cp;
                else if (cp < 0x800) { *out++ = (char) (0xC0 | (cp >> 6)); *out++ = (char) (0x80 | (cp & 0x3F)); }
                else if (cp < 0x10000) { *out++ = (char) (0xE0 | (cp >> 12)); *out++ = (char) (0x80 | ((cp >> 6) & 0x3F)); *out++ = (char) (0x80 | (cp & 0x3F)); }
                else { *out++ = (char) (0xF0 | (cp >> 18)); *out++ = (char) (0x80 | ((cp >> 12) & 0x3F)); *out++ = (char) (0x80 | ((cp >> 6) & 0x3F)); *out++ = (char) (0x80 | (cp & 0x3F)); }
                break;
            }
            case 0: s->err = 1; return NULL;
            default: *out++ = *s->p; break;
            }
            s->p++;
        } else {
            *out++ = c; s->p++;
        }
    }
    *out = 0;
    return start;
}

static jv *value(jp *s)
{
    jv *v = node(s);
    if (!v) return NULL;
    ws(s);
    char c = *s->p;
    if (c == '{' || c == '[') {
        int obj = c == '{';
        jv **tail = &v->u.child;
        v->type = obj ? J_OBJ : J_ARR;
        s->p++;
        if (++s->depth > 64) { s->err = 1; return NULL; }
        ws(s);
        if (*s->p == (obj ? '}' : ']')) { s->p++; s->depth--; return v; }
        for (;;) {
            const char *key = NULL;
            ws(s);
            if (obj) {
                if (*s->p != '"') { s->err = 1; return NULL; }
                s->p++;
                key = string(s);
                ws(s);
                if (s->err || *s->p != ':') { s->err = 1; return NULL; }
                s->p++;
            }
            jv *e = value(s);
            if (!e || s->err) return NULL;
            e->key = key;
            *tail = e; tail = &e->next;
            ws(s);
            if (*s->p == ',') { s->p++; continue; }
            if (*s->p == (obj ? '}' : ']')) { s->p++; break; }
            s->err = 1; return NULL;
        }
        s->depth--;
    } else if (c == '"') {
        s->p++;
        v->type = J_STR;
        v->u.str = string(s);
    } else if (c == 't' && !strncmp(s->p, "true", 4)) { v->type = J_BOOL; v->u.b = 1; s->p += 4; }
    else if (c == 'f' && !strncmp(s->p, "false", 5)) { v->type = J_BOOL; v->u.b = 0; s->p += 5; }
    else if (c == 'n' && !strncmp(s->p, "null", 4)) { v->type = J_NULL; s->p += 4; }
    else if (c == '-' || (c >= '0' && c <= '9')) {
        char *end;
        v->type = J_NUM;
        v->u.num = strtod(s->p, &end);
        if (end == s->p) { s->err = 1; return NULL; }
        s->p = end;
    } else { s->err = 1; return NULL; }
    return s->err ? NULL : v;
}

jv *json_parse(char *text, jarena **arena)
{
    jp s = { text, arena, 0, 0 };
    *arena = NULL;
    jv *v = value(&s);
    if (!v || s.err) { json_free(*arena); *arena = NULL; return NULL; }
    return v;
}

void json_free(jarena *a)
{
    while (a) { jarena *n = a->next; free(a); a = n; }
}

jv *j_get(const jv *obj, const char *key)
{
    if (!obj || obj->type != J_OBJ) return NULL;
    for (jv *c = obj->u.child; c; c = c->next)
        if (c->key && !strcmp(c->key, key)) return c;
    return NULL;
}

jv *j_idx(const jv *arr, int i)
{
    if (!arr || (arr->type != J_ARR && arr->type != J_OBJ)) return NULL;
    jv *c = arr->u.child;
    while (c && i-- > 0) c = c->next;
    return c;
}

int j_len(const jv *v)
{
    int n = 0;
    if (!v || (v->type != J_ARR && v->type != J_OBJ)) return 0;
    for (jv *c = v->u.child; c; c = c->next) n++;
    return n;
}

const char *j_str(const jv *v, const char *dflt) { return v && v->type == J_STR ? v->u.str : dflt; }
double j_num(const jv *v, double dflt)
{
    if (v && v->type == J_NUM) return v->u.num;
    if (v && v->type == J_STR) return atof(v->u.str);   /* Nominatim sends numbers as strings */
    return dflt;
}
