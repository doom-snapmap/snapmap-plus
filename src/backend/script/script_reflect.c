/* The reflection walk (script_reflect.h): pure, over a host's types and memory. */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script_reflect.h"

static char *dup_n(const char *s, size_t n)
{
    char *out = (char *)malloc(n + 1);
    if (!out) return NULL;
    memcpy(out, s, n);
    out[n] = 0;
    return out;
}

/* A copy of [b, e) without the spaces around it and without a leading "const ". */
static char *dup_trim(const char *b, const char *e)
{
    while (b < e && isspace((unsigned char)*b)) b++;
    while (e > b && isspace((unsigned char)e[-1])) e--;
    if ((size_t)(e - b) > 6 && !strncmp(b, "const ", 6)) { b += 6; while (b < e && isspace((unsigned char)*b)) b++; }
    return dup_n(b, (size_t)(e - b));
}

static void set_err(char *err, size_t cap, const char *fmt, ...)
{
    va_list ap;
    if (!err || !cap) return;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
    err[cap - 1] = 0;
}

void sh_rf_loc_free(sh_rf_loc *loc)
{
    if (!loc) return;
    free(loc->type);
    free(loc->elem_ops);
    memset(loc, 0, sizeof *loc);
}

typedef struct prim { const char *name; int kind; uint32_t size; } prim;
static const prim k_prims[] = {
    { "bool", SH_RF_BOOL, 1 },
    { "char", SH_RF_INT, 1 }, { "signed char", SH_RF_INT, 1 }, { "unsigned char", SH_RF_UINT, 1 },
    { "byte", SH_RF_UINT, 1 }, { "uint8", SH_RF_UINT, 1 }, { "int8", SH_RF_INT, 1 },
    { "short", SH_RF_INT, 2 }, { "unsigned short", SH_RF_UINT, 2 }, { "uint16", SH_RF_UINT, 2 }, { "int16", SH_RF_INT, 2 },
    { "int", SH_RF_INT, 4 }, { "unsigned int", SH_RF_UINT, 4 }, { "uint32", SH_RF_UINT, 4 }, { "int32", SH_RF_INT, 4 },
    { "long", SH_RF_INT, 4 }, { "unsigned long", SH_RF_UINT, 4 },
    { "long long", SH_RF_INT, 8 }, { "unsigned long long", SH_RF_UINT, 8 }, { "uint64", SH_RF_UINT, 8 },
    { "int64", SH_RF_INT, 8 }, { "__int64", SH_RF_INT, 8 }, { "unsigned __int64", SH_RF_UINT, 8 },
    { "float", SH_RF_FLOAT, 4 }, { "double", SH_RF_DOUBLE, 8 },
};

static const prim *prim_of(const char *type)
{
    size_t i;
    for (i = 0; i < sizeof k_prims / sizeof k_prims[0]; i++)
        if (!strcmp(k_prims[i].name, type)) return &k_prims[i];
    return NULL;
}

#define CH_LT 0x3C   /* the template brackets and separators, by number */
#define CH_GT 0x3E
#define CH_COMMA 0x2C
#define CH_STAR 0x2A
#define CH_OPEN 0x5B
#define CH_CLOSE 0x5D
#define CH_DOT 0x2E

/* "Name < a , b >": the name's end and the argument span; 0 when `type` is no template. */
static int tmpl_span(const char *type, const char **name_end, const char **args, const char **args_end)
{
    const char *lt = strchr(type, CH_LT), *gt = strrchr(type, CH_GT), *e;
    if (!lt || !gt || gt < lt) return 0;
    e = lt;
    while (e > type && isspace((unsigned char)e[-1])) e--;
    *name_end = e;
    *args = lt + 1;
    *args_end = gt;
    return 1;
}

/* The index-th top-level argument of a template's argument span, trimmed. */
static char *tmpl_arg(const char *b, const char *e, int index)
{
    const char *p, *start = b;
    int depth = 0, at = 0;
    for (p = b; p <= e; p++) {
        if (p == e || (*p == CH_COMMA && depth == 0)) {
            if (at == index) return dup_trim(start, p);
            at++;
            start = p + 1;
        } else if (*p == CH_LT) depth++;
        else if (*p == CH_GT) depth--;
    }
    return NULL;
}

/* The size of one element of type `type` (with "*" in ops: a pointer); 0 when the game does not say. */
static uint32_t elem_size(const sh_rf_host *h, const char *type, const char *ops)
{
    const prim *p;
    uint32_t size = 0;
    if (ops && strchr(ops, CH_STAR)) return 8;
    if ((p = prim_of(type)) != NULL) return p->size;
    if (!strcmp(type, "idStr")) return 0x30;
    if (h->enum_value && h->enum_value(h->ctx, type, NULL, NULL)) return 4;
    if (!strncmp(type, "idManagedClassPtr", 17)) return 32;
    if (h->class_size && h->class_size(h->ctx, type, &size)) return size;
    return 0;
}

/* Split an element type "T *" into the type (in place) and its "*". */
static int split_elem(char *arg, char **ops)
{
    size_t n = strlen(arg);
    int stars = 0;
    while (n && (arg[n - 1] == CH_STAR || isspace((unsigned char)arg[n - 1]))) { if (arg[n - 1] == CH_STAR) stars++; n--; }
    arg[n] = 0;
    *ops = dup_n(stars ? "*" : "", stars ? 1 : 0);
    return *ops != NULL;
}

int sh_rf_classify(const sh_rf_host *h, const char *type, const char *ops, uint32_t size, const uint8_t *addr,
                   sh_rf_loc *out)
{
    const char *name_end, *args, *args_end, *bracket;
    const prim *p;
    uint32_t n = 0, csize = 0;
    int stars = 0;
    const char *o;
    memset(out, 0, sizeof *out);
    out->addr = addr;
    out->size = size;
    if (!type) type = "";
    if (!ops) ops = "";
    while (!strncmp(type, "const ", 6)) type += 6;
    for (o = ops; *o; o++) if (*o == CH_STAR) stars++;
    bracket = strchr(ops, CH_OPEN);
    if (bracket) {
        n = 1;
        while (bracket) {                     /* T x[a][b]: a times b elements */
            unsigned long k = strtoul(bracket + 1, NULL, 10);
            n *= k ? (uint32_t)k : 1;
            bracket = strchr(bracket + 1, CH_OPEN);
        }
        out->kind = SH_RF_ARRAY;
        out->count = n;
        out->type = dup_n(type, strlen(type));
        out->elem_ops = dup_n(stars ? "*" : "", stars ? 1 : 0);
        if (!out->type || !out->elem_ops) { sh_rf_loc_free(out); return 0; }
        out->size = size && n ? size / n : elem_size(h, type, out->elem_ops);
        return 1;
    }
    if (stars) {
        out->kind = stars == 1 ? SH_RF_POINTER : SH_RF_OPAQUE;
        out->size = 8;
        out->type = dup_n(type, strlen(type));
        return out->type != NULL;
    }
    if (tmpl_span(type, &name_end, &args, &args_end)) {
        size_t nl = (size_t)(name_end - type);
        int is_list = (nl == 6 && !strncmp(type, "idList", 6)) || (nl == 12 && !strncmp(type, "idStaticList", 12));
        int is_array = nl == 7 && !strncmp(type, "idArray", 7);
        int is_ref = nl == 17 && !strncmp(type, "idManagedClassPtr", 17);
        if (is_list || is_array) {
            char *arg = tmpl_arg(args, args_end, 0);
            if (!arg || !split_elem(arg, &out->elem_ops)) { free(arg); sh_rf_loc_free(out); return 0; }
            out->type = arg;
            out->kind = is_list ? SH_RF_LIST : SH_RF_ARRAY;
            if (is_array) {
                char *cnt = tmpl_arg(args, args_end, 1);
                out->count = cnt ? (uint32_t)strtoul(cnt, NULL, 10) : 0;
                free(cnt);
                out->size = size && out->count ? size / out->count : elem_size(h, arg, out->elem_ops);
            } else {
                out->size = elem_size(h, arg, out->elem_ops);
            }
            return 1;
        }
        if (is_ref) {
            out->kind = SH_RF_REF;
            out->type = tmpl_arg(args, args_end, 0);
            return out->type != NULL;
        }
    }
    out->type = dup_n(type, strlen(type));
    if (!out->type) return 0;
    if ((p = prim_of(type)) != NULL) {
        out->kind = p->kind;
        if (!out->size) out->size = p->size;
    } else if (!strcmp(type, "idStr")) {
        out->kind = SH_RF_STR;
        if (!out->size) out->size = 0x30;
    } else if (h->enum_value && h->enum_value(h->ctx, type, NULL, NULL)) {
        out->kind = SH_RF_ENUM;
        if (!out->size) out->size = 4;
    } else if (h->class_size && h->class_size(h->ctx, type, &csize)) {
        out->kind = SH_RF_STRUCT;
        if (!out->size) out->size = csize;
    } else {
        out->kind = SH_RF_OPAQUE;
    }
    return 1;
}

/* ---- bit fields ----
 * A reflected bit field has offset 0 and minus its width as its size: the engine reaches it only through the record's
 * accessors, which are straight-line code over [rcx + d] (the getter returns the value, the setter takes it in edx).
 * The place is read from what that code does: a small model runs both accessors over a model of the object's memory
 * and registers, and only an instruction set those accessors use is modelled; anything else refuses. */

#define BF_STEPS 32                /* instructions one accessor may run */
#define BF_BYTES 16                /* bytes of the object one run may write */

typedef struct bf_emu {
    uint64_t r[16];
    int cf, zf;
    uint8_t background;            /* every byte of the object not preset or written */
    uint32_t pre_at[8];
    uint8_t pre_v[8];
    int npre;
    uint32_t w_at[BF_BYTES];
    uint8_t w_v[BF_BYTES];
    int nw;
    uint32_t read_lo, read_hi;
    int reads;
} bf_emu;

static uint64_t bf_mask(unsigned size) { return size >= 8 ? ~(uint64_t)0 : (((uint64_t)1 << (8 * size)) - 1); }

static uint64_t bf_sext(uint64_t v, unsigned size)
{
    unsigned bits = 8 * size;
    uint64_t top;
    if (bits >= 64) return v;
    v &= bf_mask(size);
    top = (uint64_t)1 << (bits - 1);
    return (v ^ top) - top;
}

static uint8_t bf_byte(const bf_emu *e, uint32_t at)
{
    int i;
    for (i = 0; i < e->nw; i++) if (e->w_at[i] == at) return e->w_v[i];
    for (i = 0; i < e->npre; i++) if (e->pre_at[i] == at) return e->pre_v[i];
    return e->background;
}

static int bf_load(bf_emu *e, uint32_t at, unsigned size, uint64_t *out)
{
    unsigned i;
    uint64_t v = 0;
    if (at > 0x7FFFFFF0u) return 0;
    for (i = 0; i < size; i++) v |= (uint64_t)bf_byte(e, at + i) << (8 * i);
    if (!e->reads || at < e->read_lo) e->read_lo = at;
    if (!e->reads || at + size - 1 > e->read_hi) e->read_hi = at + size - 1;
    e->reads = 1;
    *out = v;
    return 1;
}

static int bf_store(bf_emu *e, uint32_t at, unsigned size, uint64_t v)
{
    unsigned i;
    int j;
    if (at > 0x7FFFFFF0u) return 0;
    for (i = 0; i < size; i++) {
        for (j = 0; j < e->nw && e->w_at[j] != at + i; j++) {}
        if (j == e->nw) {
            if (e->nw == BF_BYTES) return 0;
            e->w_at[e->nw++] = at + i;
        }
        e->w_v[j] = (uint8_t)(v >> (8 * i));
    }
    return 1;
}

/* Byte registers 4..7 without REX are AH, CH, DH, BH. */
static uint64_t bf_reg(const bf_emu *e, unsigned reg, unsigned size, int rex)
{
    if (size == 1 && !rex && reg >= 4 && reg < 8) return (e->r[reg - 4] >> 8) & 0xFF;
    return e->r[reg & 15] & bf_mask(size);
}

static int bf_set_reg(bf_emu *e, unsigned reg, unsigned size, int rex, uint64_t v)
{
    int high = size == 1 && !rex && reg >= 4 && reg < 8;
    unsigned at = (high ? reg - 4 : reg) & 15;
    uint64_t *r = &e->r[at];
    if (at == 1 || at == 4) return 0;      /* the object pointer and the stack pointer stay as they are */
    if (high) *r = (*r & ~(uint64_t)0xFF00) | ((v & 0xFF) << 8);
    else if (size == 1) *r = (*r & ~(uint64_t)0xFF) | (v & 0xFF);
    else if (size == 2) *r = (*r & ~(uint64_t)0xFFFF) | (v & 0xFFFF);
    else if (size == 4) *r = v & 0xFFFFFFFFu;
    else *r = v;
    return 1;
}

/* ModRM: a register, or memory at [rcx + d] with d not negative (the only memory an accessor touches). */
typedef struct bf_rm { unsigned reg, rm; int mem; uint32_t at; } bf_rm;

static int bf_modrm(const uint8_t *c, size_t n, size_t *i, int rex, bf_rm *o)
{
    uint8_t m;
    unsigned mod;
    if (*i >= n) return 0;
    m = c[(*i)++];
    mod = m >> 6;
    o->reg = ((m >> 3) & 7) | ((rex & 4) ? 8u : 0u);
    o->mem = 0;
    o->at = 0;
    if (mod == 3) { o->rm = (m & 7) | ((rex & 1) ? 8u : 0u); return 1; }
    if ((m & 7) != 1 || (rex & 1)) return 0;
    o->mem = 1;
    if (mod == 1) {
        if (*i >= n || (c[*i] & 0x80)) return 0;
        o->at = c[(*i)++];
    } else if (mod == 2) {
        int32_t d;
        if (*i + 4 > n) return 0;
        memcpy(&d, c + *i, 4);
        *i += 4;
        if (d < 0) return 0;
        o->at = (uint32_t)d;
    }
    return 1;
}

static int bf_get(bf_emu *e, const bf_rm *o, unsigned size, int rex, uint64_t *v)
{
    if (o->mem) return bf_load(e, o->at, size, v);
    *v = bf_reg(e, o->rm, size, rex);
    return 1;
}

static int bf_put(bf_emu *e, const bf_rm *o, unsigned size, int rex, uint64_t v)
{
    if (o->mem) return bf_store(e, o->at, size, v & bf_mask(size));
    return bf_set_reg(e, o->rm, size, rex, v);
}

static int bf_imm(const uint8_t *c, size_t n, size_t *i, unsigned bytes, uint64_t *v)
{
    unsigned k;
    if (*i + bytes > n) return 0;
    *v = 0;
    for (k = 0; k < bytes; k++) *v |= (uint64_t)c[*i + k] << (8 * k);
    *i += bytes;
    return 1;
}

/* add or adc sbb and sub xor cmp, by the opcode's /digit; *write is 0 for cmp. */
static uint64_t bf_alu(bf_emu *e, unsigned op, uint64_t a, uint64_t b, unsigned size, int *write)
{
    uint64_t m = bf_mask(size), r, c = (uint64_t)e->cf;
    a &= m;
    b &= m;
    *write = op != 7;
    switch (op) {
    case 0: r = (a + b) & m; e->cf = size == 8 ? r < a : (a + b) > m; break;
    case 2: r = (a + b + c) & m; e->cf = size == 8 ? (r < a || (c && r == a)) : (a + b + c) > m; break;
    case 3: r = (a - b - c) & m; e->cf = a < b || (a - b) < c; break;
    case 5: case 7: r = (a - b) & m; e->cf = a < b; break;
    case 1: r = a | b; e->cf = 0; break;
    case 4: r = a & b; e->cf = 0; break;
    default: r = a ^ b; e->cf = 0; break;
    }
    e->zf = r == 0;
    return r;
}

/* shl sal shr sar (the /digit 4, 6, 5, 7); 0 for a rotate. */
static int bf_shift(bf_emu *e, unsigned op, uint64_t a, unsigned count, unsigned size, uint64_t *out)
{
    uint64_t m = bf_mask(size), r;
    unsigned bits = 8 * size;
    a &= m;
    if (!count) { *out = a; return op >= 4; }
    if (op == 4 || op == 6) {
        r = count < 64 ? (a << count) & m : 0;
        e->cf = count <= bits ? (int)((a >> (bits - count)) & 1) : 0;
    } else if (op == 5) {
        r = count < 64 ? a >> count : 0;
        e->cf = (int)((count - 1 < 64 ? a >> (count - 1) : 0) & 1);
    } else if (op == 7) {
        int64_t s = (int64_t)bf_sext(a, size);
        r = (uint64_t)(s >> (count < 63 ? count : 63)) & m;
        e->cf = (int)(((uint64_t)(s >> (count - 1 < 63 ? count - 1 : 63))) & 1);
    } else {
        return 0;
    }
    e->zf = r == 0;
    *out = r;
    return 1;
}

static int bf_cond(const bf_emu *e, uint8_t cc, int *v)
{
    switch (cc & 15) {
    case 2: *v = e->cf; return 1;
    case 3: *v = !e->cf; return 1;
    case 4: *v = e->zf; return 1;
    case 5: *v = !e->zf; return 1;
    case 6: *v = e->cf || e->zf; return 1;
    case 7: *v = !e->cf && !e->zf; return 1;
    default: return 0;
    }
}

/* Run `c` to its ret: 1, or 0 for anything outside the model. */
static int bf_run(bf_emu *e, const uint8_t *c, size_t n)
{
    size_t i = 0;
    int steps;
    for (steps = 0; steps < BF_STEPS; steps++) {
        unsigned size = 4;
        int rex = 0, w;
        uint8_t op;
        uint64_t a, b, r;
        bf_rm o;
        if (i < n && c[i] == 0x66) { size = 2; i++; }
        if (i < n && (c[i] & 0xF0) == 0x40) { rex = c[i++]; if (rex & 8) size = 8; }
        if (i >= n) return 0;
        op = c[i++];
        if (op == 0xC3) return 1;
        if (op == 0x0F) {
            if (i >= n) return 0;
            op = c[i++];
            if (op == 0xB6 || op == 0xB7 || op == 0xBE || op == 0xBF) {          /* movzx, movsx */
                unsigned from = (op & 1) ? 2u : 1u;
                if (!bf_modrm(c, n, &i, rex, &o) || !bf_get(e, &o, from, rex, &a)) return 0;
                if (op >= 0xBE) a = bf_sext(a, from);
                if (!bf_set_reg(e, o.reg, size, rex, a)) return 0;
            } else if (op >= 0x90 && op <= 0x9F) {                              /* setcc */
                int v;
                if (!bf_modrm(c, n, &i, rex, &o) || !bf_cond(e, op, &v) || !bf_put(e, &o, 1, rex, (uint64_t)v)) return 0;
            } else {
                return 0;
            }
        } else if (op < 0x40 && (op & 7) < 4) {                                 /* alu r/m, r and r, r/m */
            unsigned s = (op & 1) ? size : 1u;
            int to_reg = (op & 2) != 0;
            if (!bf_modrm(c, n, &i, rex, &o)) return 0;
            if (to_reg) { a = bf_reg(e, o.reg, s, rex); if (!bf_get(e, &o, s, rex, &b)) return 0; }
            else { if (!bf_get(e, &o, s, rex, &a)) return 0; b = bf_reg(e, o.reg, s, rex); }
            r = bf_alu(e, op >> 3, a, b, s, &w);
            if (w && (to_reg ? !bf_set_reg(e, o.reg, s, rex, r) : !bf_put(e, &o, s, rex, r))) return 0;
        } else if (op < 0x40 && ((op & 7) == 4 || (op & 7) == 5)) {             /* alu al/eax, imm */
            unsigned s = (op & 1) ? size : 1u;
            if (!bf_imm(c, n, &i, s == 1 ? 1u : s == 2 ? 2u : 4u, &b)) return 0;
            if (s == 8) b = bf_sext(b, 4);
            r = bf_alu(e, op >> 3, bf_reg(e, 0, s, rex), b, s, &w);
            if (w && !bf_set_reg(e, 0, s, rex, r)) return 0;
        } else if (op == 0x80 || op == 0x81 || op == 0x83) {                    /* alu r/m, imm */
            unsigned s = op == 0x80 ? 1u : size;
            if (!bf_modrm(c, n, &i, rex, &o)) return 0;
            if (op == 0x81) {
                if (!bf_imm(c, n, &i, s == 2 ? 2u : 4u, &b)) return 0;
                if (s == 8) b = bf_sext(b, 4);
            } else {
                if (!bf_imm(c, n, &i, 1, &b)) return 0;
                if (op == 0x83) b = bf_sext(b, 1);
            }
            if (!bf_get(e, &o, s, rex, &a)) return 0;
            r = bf_alu(e, o.reg & 7, a, b, s, &w);
            if (w && !bf_put(e, &o, s, rex, r)) return 0;
        } else if (op == 0x84 || op == 0x85) {                                  /* test */
            unsigned s = op == 0x85 ? size : 1u;
            if (!bf_modrm(c, n, &i, rex, &o) || !bf_get(e, &o, s, rex, &a)) return 0;
            (void)bf_alu(e, 4, a, bf_reg(e, o.reg, s, rex), s, &w);
        } else if (op >= 0x88 && op <= 0x8B) {                                  /* mov */
            unsigned s = (op & 1) ? size : 1u;
            if (!bf_modrm(c, n, &i, rex, &o)) return 0;
            if (op & 2) { if (!bf_get(e, &o, s, rex, &a) || !bf_set_reg(e, o.reg, s, rex, a)) return 0; }
            else if (!bf_put(e, &o, s, rex, bf_reg(e, o.reg, s, rex))) return 0;
        } else if (op >= 0xB0 && op <= 0xBF) {                                  /* mov r, imm */
            unsigned s = op < 0xB8 ? 1u : size;
            if (!bf_imm(c, n, &i, s, &a)) return 0;
            if (!bf_set_reg(e, (op & 7u) | ((rex & 1) ? 8u : 0u), s, rex, a)) return 0;
        } else if (op == 0xC0 || op == 0xC1 || op == 0xD0 || op == 0xD1) {      /* shifts by a count or by one */
            unsigned s = (op & 1) ? size : 1u, count = 1;
            if (!bf_modrm(c, n, &i, rex, &o)) return 0;
            if (op <= 0xC1) { if (i >= n) return 0; count = c[i++]; }
            count &= s == 8 ? 63u : 31u;
            if (!bf_get(e, &o, s, rex, &a) || !bf_shift(e, o.reg & 7, a, count, s, &r) || !bf_put(e, &o, s, rex, r)) return 0;
        } else if (op == 0xF6 || op == 0xF7) {                                  /* test imm, not, neg */
            unsigned s = op == 0xF6 ? 1u : size;
            if (!bf_modrm(c, n, &i, rex, &o) || !bf_get(e, &o, s, rex, &a)) return 0;
            switch (o.reg & 7) {
            case 0:
                if (!bf_imm(c, n, &i, s == 1 ? 1u : s == 2 ? 2u : 4u, &b)) return 0;
                if (s == 8) b = bf_sext(b, 4);
                (void)bf_alu(e, 4, a, b, s, &w);
                break;
            case 2:
                if (!bf_put(e, &o, s, rex, ~a)) return 0;
                break;
            case 3:
                r = (0 - a) & bf_mask(s);
                e->cf = (a & bf_mask(s)) != 0;
                e->zf = r == 0;
                if (!bf_put(e, &o, s, rex, r)) return 0;
                break;
            default:
                return 0;
            }
        } else {
            return 0;
        }
    }
    return 0;
}

static int bf_call(const uint8_t *code, size_t n, uint8_t background, const uint32_t *pre_at, const uint8_t *pre_v,
                   int npre, uint64_t value, bf_emu *e)
{
    memset(e, 0, sizeof *e);
    e->background = background;
    if (npre > 8) return 0;
    if (npre) { memcpy(e->pre_at, pre_at, (size_t)npre * sizeof *pre_at); memcpy(e->pre_v, pre_v, (size_t)npre); }
    e->npre = npre;
    e->r[2] = value;                       /* edx: the setter's value */
    return bf_run(e, code, n);
}

int sh_rf_bits_decode(const uint8_t *getter, size_t getter_len, const uint8_t *setter, size_t setter_len,
                      uint32_t width, uint32_t result_bytes, sh_rf_bits *out)
{
    bf_emu e;
    uint32_t lo, unit, at[8];
    uint64_t m, field, top, got, values[40];
    uint8_t v[8];
    int b, first = -1, last = -1, is_signed = 0, nv = 0, bg, k;
    if (!getter || !setter || !out || width < 1 || width > 32 ||
        (result_bytes != 1 && result_bytes != 2 && result_bytes != 4 && result_bytes != 8)) return 0;
    memset(out, 0, sizeof *out);
    m = bf_mask(result_bytes);
    /* the getter: which unit it reads, which of its bits change the result, and how */
    if (!bf_call(getter, getter_len, 0, NULL, NULL, 0, 0, &e) || !e.reads || e.nw || (e.r[0] & m)) return 0;
    lo = e.read_lo;
    unit = e.read_hi - e.read_lo + 1;
    if (unit != 1 && unit != 2 && unit != 4 && unit != 8) return 0;
    for (b = 0; b < (int)(8 * unit); b++) {
        at[0] = lo + (uint32_t)b / 8;
        v[0] = (uint8_t)(1u << (b % 8));
        if (!bf_call(getter, getter_len, 0, at, v, 1, 0, &e) || e.nw || e.read_lo != lo || e.read_hi != lo + unit - 1)
            return 0;
        got = e.r[0] & m;
        if (!got) continue;
        if (first >= 0 && b != last + 1) return 0;          /* the field's bits are one run */
        if (first < 0) first = b;
        last = b;
        k = b - first;
        top = (uint64_t)1 << k;
        if (got == top) continue;
        if ((uint32_t)k + 1 == width && got == ((0 - top) & m)) { is_signed = 1; continue; }
        return 0;
    }
    if (first < 0 || (uint32_t)(last - first + 1) != width) return 0;
    field = (((uint64_t)1 << width) - 1) << first;
    for (k = 0; k < (int)unit; k++) { at[k] = lo + (uint32_t)k; v[k] = (uint8_t)(field >> (8 * k)); }
    if (!bf_call(getter, getter_len, 0, at, v, (int)unit, 0, &e) ||
        (e.r[0] & m) != (is_signed ? m : (((uint64_t)1 << width) - 1))) return 0;
    /* the setter: what it leaves in the object for each value, over an object of zeros and one of ones */
    values[nv++] = 0;
    values[nv++] = ((uint64_t)1 << width) - 1;
    for (k = 0; k < (int)width; k++) values[nv++] = (uint64_t)1 << k;
    for (bg = 0; bg < 2; bg++) {
        uint8_t fill = bg ? 0xFF : 0x00;
        int j;
        for (j = 0; j < nv; j++) {
            uint64_t want = bf_mask(unit) & (bg ? ~(uint64_t)0 : 0), have = 0;
            int wi;
            want = (want & ~field) | ((values[j] << first) & field);
            if (!bf_call(setter, setter_len, fill, NULL, NULL, 0, values[j], &e)) return 0;
            for (k = 0; k < (int)unit; k++) have |= (uint64_t)bf_byte(&e, lo + (uint32_t)k) << (8 * k);
            if (have != want) return 0;
            for (wi = 0; wi < e.nw; wi++)                     /* nothing outside the unit changes */
                if ((e.w_at[wi] < lo || e.w_at[wi] >= lo + unit) && e.w_v[wi] != fill) return 0;
        }
    }
    out->at = lo;
    out->unit = (uint8_t)unit;
    out->shift = (uint8_t)first;
    out->width = (uint8_t)width;
    out->is_signed = (uint8_t)is_signed;
    return 1;
}

long long sh_rf_bits_value(const sh_rf_loc *loc, uint64_t unit)
{
    uint64_t v;
    if (!loc->bit_width || loc->bit_width > 32) return 0;
    v = (unit >> loc->bit_shift) & (((uint64_t)1 << loc->bit_width) - 1);
    if (loc->kind == SH_RF_INT && ((v >> (loc->bit_width - 1)) & 1)) return (long long)v - ((long long)1 << loc->bit_width);
    return (long long)v;
}

uint64_t sh_rf_bits_with(const sh_rf_loc *loc, uint64_t unit, long long value)
{
    uint64_t m;
    if (!loc->bit_width || loc->bit_width > 32) return unit;
    m = (((uint64_t)1 << loc->bit_width) - 1) << loc->bit_shift;
    return (unit & ~m) | (((uint64_t)value << loc->bit_shift) & m);
}

int sh_rf_bits_fits(const sh_rf_loc *loc, long long value)
{
    long long span;
    if (!loc->bit_width || loc->bit_width > 32) return 0;
    span = (long long)1 << loc->bit_width;
    if (loc->kind == SH_RF_INT) return value >= -(span / 2) && value < span / 2;
    return value >= 0 && value < span;
}

/* An accessor's bytes: as many as can be read of the first 64 (a body is a few dozen bytes and ends in ret). */
static size_t bf_code(const sh_rf_host *h, const void *at, uint8_t *buf, size_t cap)
{
    size_t n;
    for (n = cap; n >= 16; n /= 2)
        if (h->read(h->ctx, at, buf, n)) return n;
    return 0;
}

int sh_rf_field_place(const sh_rf_host *h, const uint8_t *object, const sh_rf_field *f, sh_rf_loc *out, char *err,
                      size_t err_cap)
{
    const prim *p;
    uint8_t get[64], set[64];
    size_t ng, ns;
    sh_rf_bits bits;
    uint32_t width;
    memset(out, 0, sizeof *out);
    if ((int32_t)f->size >= 0) {
        if (sh_rf_classify(h, f->type, f->ops, f->size, object + f->offset, out)) return 1;
        set_err(err, err_cap, "there was not enough memory");
        return 0;
    }
    width = (uint32_t)(-(int32_t)f->size);
    p = f->type ? prim_of(f->type) : NULL;
    if (!p || p->kind == SH_RF_FLOAT || p->kind == SH_RF_DOUBLE || (f->ops && f->ops[0]) || f->offset || !f->getter ||
        !f->setter || !h->read || !(ng = bf_code(h, f->getter, get, sizeof get)) ||
        !(ns = bf_code(h, f->setter, set, sizeof set)) ||
        !sh_rf_bits_decode(get, ng, set, ns, width, p->size, &bits) || (p->kind == SH_RF_BOOL && width != 1)) {
        set_err(err, err_cap, "%s is a bit field whose place the game's own accessors do not show, so it is neither "
                "read nor written", f->name ? f->name : "the field");
        return 0;
    }
    out->kind = p->kind == SH_RF_BOOL ? SH_RF_BOOL : bits.is_signed ? SH_RF_INT : SH_RF_UINT;
    out->addr = object + bits.at;
    out->size = bits.unit;
    out->bit_shift = bits.shift;
    out->bit_width = bits.width;
    out->type = dup_n(f->type, strlen(f->type));
    if (!out->type) { set_err(err, err_cap, "there was not enough memory"); return 0; }
    return 1;
}

int sh_rf_find_field(const sh_rf_host *h, const char *cls, const char *name, sh_rf_field *out)
{
    int pass;
    if (!h || !h->class_field || !cls || !name) return 0;
    for (pass = 0; pass < 2; pass++) {            /* the exact spelling first, then any case */
        const char *c = cls;
        int guard = 0;
        while (c && c[0] && guard++ < 512) {      /* an inheritance chain never loops; the guard is for bad memory */
            uint32_t i;
            sh_rf_field f;
            const char *super;
            for (i = 0; memset(&f, 0, sizeof f), h->class_field(h->ctx, c, i, &f); i++) {
                if (!f.name) continue;
                if (pass ? !_stricmp(f.name, name) : !strcmp(f.name, name)) { *out = f; return 1; }
            }
            super = h->class_super ? h->class_super(h->ctx, c) : NULL;
            if (!super || !super[0] || !strcmp(super, c)) break;
            c = super;
        }
    }
    return 0;
}

static const char *kind_word(int kind)
{
    switch (kind) {
    case SH_RF_BOOL: return "a true or false value";
    case SH_RF_INT: case SH_RF_UINT: case SH_RF_FLOAT: case SH_RF_DOUBLE: return "a number";
    case SH_RF_ENUM: return "a named value";
    case SH_RF_STR: return "text";
    case SH_RF_LIST: case SH_RF_ARRAY: return "a list";
    case SH_RF_STRUCT: return "an object";
    default: return "a value the game does not describe";
    }
}

long long sh_rf_count(const sh_rf_host *h, const sh_rf_loc *list)
{
    int32_t n = 0;
    if (!list) return -1;
    if (list->kind == SH_RF_ARRAY) return list->count;
    if (list->kind != SH_RF_LIST || !h->read || !h->read(h->ctx, list->addr + SH_RF_LIST_NUM, &n, sizeof n) || n < 0) return -1;
    return n;
}

int sh_rf_element(const sh_rf_host *h, const sh_rf_loc *list, uint32_t index, sh_rf_loc *out, char *err, size_t err_cap)
{
    const uint8_t *base = list->addr;
    long long n;
    memset(out, 0, sizeof *out);
    if (list->kind != SH_RF_LIST && list->kind != SH_RF_ARRAY) { set_err(err, err_cap, "it is not a list"); return 0; }
    n = sh_rf_count(h, list);
    if (n < 0) { set_err(err, err_cap, "the list could not be read"); return 0; }
    if ((long long)index >= n) {
        set_err(err, err_cap, "the list holds %lld element%s, so it has no [%u]", n, n == 1 ? "" : "s", index + 1);
        return 0;
    }
    if (!list->size) { set_err(err, err_cap, "the game does not say how large one %s is", list->type ? list->type : "element"); return 0; }
    if (list->kind == SH_RF_LIST) {
        const uint8_t *p = NULL;
        if (!h->read(h->ctx, list->addr + SH_RF_LIST_PTR, (void *)&p, sizeof p) || !p) {
            set_err(err, err_cap, "the list could not be read");
            return 0;
        }
        base = p;
    }
    if (!sh_rf_classify(h, list->type, list->elem_ops, list->size, base + (size_t)index * list->size, out)) {
        set_err(err, err_cap, "there was not enough memory");
        return 0;
    }
    return 1;
}

/* Make `cur` the object a pointer or reference names, so a field can be asked of it. */
static int enter_object(const sh_rf_host *h, sh_rf_loc *cur, const char *sofar, const char *next, char *err, size_t cap,
                        int (*is_anchor)(const char *cls), sh_rf_anchor *anchor, size_t at)
{
    int guard = 0;
    while ((cur->kind == SH_RF_POINTER || cur->kind == SH_RF_REF) && guard++ < 64) {
        const void *obj = NULL;
        const char *cls = cur->type;
        char *owned;
        if (cur->kind == SH_RF_POINTER) {
            if (!h->read(h->ctx, cur->addr, (void *)&obj, sizeof obj)) { set_err(err, cap, "%s could not be read", sofar); return 0; }
            if (!obj) { set_err(err, cap, "%s is empty, so it has no %s", sofar, next); return 0; }
            if (h->object_class) { const char *c = h->object_class(h->ctx, obj, cur->type); if (c && c[0]) cls = c; }
        } else if (!h->follow_ref || !h->follow_ref(h->ctx, cur->addr, cur->type, &obj, &cls) || !obj) {
            set_err(err, cap, "%s names no entity now, so it has no %s", sofar, next);
            return 0;
        }
        owned = dup_n(cls, strlen(cls));
        if (!owned) { set_err(err, cap, "there was not enough memory"); return 0; }
        if (anchor && is_anchor && cur->kind == SH_RF_POINTER && is_anchor(owned)) {
            char *ac = dup_n(owned, strlen(owned));
            if (!ac) { free(owned); set_err(err, cap, "there was not enough memory"); return 0; }
            free(anchor->cls);
            anchor->object = obj;
            anchor->cls = ac;
            anchor->at = at;
        }
        sh_rf_loc_free(cur);
        cur->kind = SH_RF_STRUCT;
        cur->addr = (const uint8_t *)obj;
        cur->type = owned;
    }
    return 1;
}

int sh_rf_resolve(const sh_rf_host *h, const void *object, const char *cls, const char *path, sh_rf_loc *out,
                  char *err, size_t err_cap)
{
    return sh_rf_resolve_anchored(h, object, cls, path, NULL, out, NULL, err, err_cap);
}

int sh_rf_resolve_anchored(const sh_rf_host *h, const void *object, const char *cls, const char *path,
                           int (*is_anchor)(const char *cls), sh_rf_loc *out, sh_rf_anchor *anchor, char *err,
                           size_t err_cap)
{
    sh_rf_loc cur;
    const char *p = path ? path : "";
    char *sofar = NULL;
    size_t sofar_len = 0;
    int ok = 0;
    memset(out, 0, sizeof *out);
    memset(&cur, 0, sizeof cur);
    if (anchor) memset(anchor, 0, sizeof *anchor);
    if (err && err_cap) err[0] = 0;
    if (!h || !object || !cls) { set_err(err, err_cap, "there is no object to read"); return 0; }
    cur.kind = SH_RF_STRUCT;
    cur.addr = (const uint8_t *)object;
    cur.type = dup_n(cls, strlen(cls));
    sofar = dup_n("", 0);
    if (!cur.type || !sofar) { set_err(err, err_cap, "there was not enough memory"); goto done; }
    while (*p) {
        const char *tok = p;
        char *grown;
        if (*p == CH_DOT) { p++; continue; }
        if (*p == CH_OPEN) {
            char *end = NULL;
            unsigned long index = strtoul(p + 1, &end, 10);
            sh_rf_loc next;
            if (end == p + 1 || !end || *end != CH_CLOSE) { set_err(err, err_cap, "\"%s\" has a [ without a number and ] after it", path); goto done; }
            p = end + 1;
            if (!index) { set_err(err, err_cap, "\"%s\" asks for [0]; a list's first element is [1]", path); goto done; }
            if (cur.kind != SH_RF_LIST && cur.kind != SH_RF_ARRAY) {
                set_err(err, err_cap, "%s is %s, not a list, so it has no [%lu]", sofar[0] ? sofar : "the object",
                        kind_word(cur.kind), index);
                goto done;
            }
            if (!sh_rf_element(h, &cur, (uint32_t)(index - 1), &next, err, err_cap)) {
                char why[200];
                set_err(why, sizeof why, "%s", err ? err : "");
                set_err(err, err_cap, "%s: %s", sofar, why);
                goto done;
            }
            sh_rf_loc_free(&cur);
            cur = next;
        } else {
            char name[256];
            size_t n = 0;
            sh_rf_field f;
            sh_rf_loc next;
            while (*p && *p != CH_DOT && *p != CH_OPEN) { if (n + 1 < sizeof name) name[n++] = *p; p++; }
            name[n] = 0;
            if (!enter_object(h, &cur, sofar[0] ? sofar : "the object", name, err, err_cap, is_anchor, anchor,
                              (size_t)(tok - (path ? path : ""))))
                goto done;
            if (cur.kind != SH_RF_STRUCT) {
                set_err(err, err_cap, "%s is %s, so it has no %s", sofar[0] ? sofar : "the object", kind_word(cur.kind), name);
                goto done;
            }
            if (!sh_rf_find_field(h, cur.type, name, &f)) {
                set_err(err, err_cap, "%s has no field named %s", cur.type, name);
                goto done;
            }
            if (!sh_rf_field_place(h, cur.addr, &f, &next, err, err_cap)) goto done;
            sh_rf_loc_free(&cur);
            cur = next;
        }
        grown = (char *)realloc(sofar, sofar_len + (size_t)(p - tok) + 1);
        if (!grown) { set_err(err, err_cap, "there was not enough memory"); goto done; }
        sofar = grown;
        memcpy(sofar + sofar_len, tok, (size_t)(p - tok));
        sofar_len += (size_t)(p - tok);
        sofar[sofar_len] = 0;
    }
    *out = cur;
    memset(&cur, 0, sizeof cur);
    ok = 1;
done:
    sh_rf_loc_free(&cur);
    free(sofar);
    if (!ok && anchor) { free(anchor->cls); memset(anchor, 0, sizeof *anchor); }
    return ok;
}

int sh_rf_bounds(const sh_rf_host *h, sh_rf_bounds_layout *layout, const void *entity, float mins[3], float maxs[3])
{
    const void *physics, *clip;
    sh_rf_field active, bounds;
    float b[6];
    int i;
    if (!entity || !h || !h->read || !h->body_clip) return 0;
    if (!layout->ready) {
        if (!sh_rf_find_field(h, "idEntity", "physics", &active) || strcmp(active.type, "idPhysics") ||
            !active.ops || strcmp(active.ops, "*") || active.size != sizeof physics ||
            !sh_rf_find_field(h, "idClipModel", "bounds", &bounds) ||
            strcmp(bounds.type, "idBounds") || bounds.size != sizeof b) return 0;
        layout->physics = active.offset;
        layout->bounds = bounds.offset;
        layout->ready = 1;
    }
    if (!h->read(h->ctx, (const uint8_t *)entity + layout->physics, &physics, sizeof physics) || !physics) return 0;
    clip = h->body_clip(h->ctx, physics, layout->bounds);
    if (!clip || !h->read(h->ctx, (const uint8_t *)clip + layout->bounds, b, sizeof b)) return 0;
    for (i = 0; i < 3; ++i) {
        if (!(b[i] >= -1e6f && b[i] <= b[i + 3] && b[i + 3] <= 1e6f)) return 0;
    }
    memcpy(mins, b, 3 * sizeof(float));
    memcpy(maxs, b + 3, 3 * sizeof(float));
    return 1;
}
