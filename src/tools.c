/* PSXGPT 3.0 - deterministic tool execution (BPE 4K, DRAW 3.0, DREAM, SOUND 3.0, Factbook v3). */
#if defined(__GNUC__) && !defined(PSXSIM_HOST)
#pragma GCC optimize("Os")
#endif
#pragma GCC optimize("Os")

#pragma GCC optimize("Os")
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <psxcd.h>
#include "tools.h"
#include "bpe_v2.h"
#include "factbook.h"
#include "sound.h"

const char *tools_name_of(uint32_t tok_id) {
    return bpe_piece(tok_id);
}

int tools_ids(const char *text, uint32_t *ids, int max_ids) {
    return bpe_encode(text, ids, max_ids);
}

/* ---------- small string helpers ---------- */

static int starts(const char *s, const char *p) {
    return !strncmp(s, p, strlen(p));
}

static int parse_int(const char *s, int *v) {
    int n = 0, neg = 0, any = 0;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') { n = n * 10 + (*s - '0'); s++; any = 1; }
    *v = neg ? -n : n;
    return any;
}

static void clean_lower_copy(const char *src, char *dst, int dstsz) {
    int j = 0;
    for (int i = 0; src[i] && j < dstsz - 1; i++) {
        char c = src[i];
        if (c >= 'A' && c <= 'Z') c += 32;
        if (c == '?' || c == '!' || c == ',' || c == '.') continue;
        dst[j++] = c;
    }
    while (j > 0 && dst[j - 1] == ' ') j--;
    dst[j] = 0;
}

/* ---------- CALC ----------
 * Accepts both symbolic ("7 + 8", "12 * 12") and English ("7 plus 8",
 * "what is 20 divided by 4"). */

static const char *skip_qwords(const char *s) {
    static const char *qw[] = {
        "what", "what's", "who", "where", "is", "are", "was", "the", "a", "an",
        "calculate", "compute", "tell", "me", "about", "please", "how",
        "much", "math", "equals", "result", "of", "does", "many",
        "define", "lookup", "meaning", "definition", NULL
    };
    for (;;) {
        while (*s == ' ') s++;
        int matched = 0;
        for (int i = 0; qw[i]; i++) {
            int l = (int)strlen(qw[i]);
            if (!strncmp(s, qw[i], l) && (s[l] == ' ' || s[l] == 0)) {
                s += l; matched = 1; break;
            }
        }
        if (!matched) return s;
    }
}

/* ---------- Phase 3A: Exact PEMDAS + Parentheses + Percent Evaluator ---------- */
typedef struct {
    const char *p;
    int err;
} ExprParser;

static void ep_skip(ExprParser *ep) {
    while (*ep->p == ' ' || *ep->p == '\t') ep->p++;
}

static long ep_parse_expr(ExprParser *ep);

static long ep_parse_atom(ExprParser *ep) {
    ep_skip(ep);
    int neg = 0;
    if (*ep->p == '-') { neg = 1; ep->p++; ep_skip(ep); }
    else if (*ep->p == '+') { ep->p++; ep_skip(ep); }
    long val = 0;
    if (*ep->p == '(') {
        ep->p++;
        val = ep_parse_expr(ep);
        ep_skip(ep);
        if (*ep->p == ')') ep->p++;
        else ep->err = 1;
    } else if (*ep->p >= '0' && *ep->p <= '9') {
        while (*ep->p >= '0' && *ep->p <= '9') {
            val = val * 10 + (*ep->p - '0');
            ep->p++;
        }
    } else {
        ep->err = 1;
        return 0;
    }
    return neg ? -val : val;
}

static long ep_parse_term(ExprParser *ep) {
    long lhs = ep_parse_atom(ep);
    while (!ep->err) {
        ep_skip(ep);
        char c = *ep->p;
        if (c == '*' || (c == 'x' && (ep->p[1] == ' ' || (ep->p[1] >= '0' && ep->p[1] <= '9') || ep->p[1] == '('))) {
            ep->p++;
            long rhs = ep_parse_atom(ep);
            lhs *= rhs;
        } else if (c == '/') {
            ep->p++;
            long rhs = ep_parse_atom(ep);
            if (rhs == 0) { ep->err = 1; return 0; }
            lhs /= rhs;
        } else if (c == '%' || starts(ep->p, "percent")) {
            if (c == '%') ep->p++;
            else ep->p += 7;
            ep_skip(ep);
            if (starts(ep->p, "off ") || starts(ep->p, "off(")) {
                ep->p += 3;
                long rhs = ep_parse_atom(ep);
                lhs = ((100 - lhs) * rhs) / 100;
            } else {
                if (starts(ep->p, "of ") || starts(ep->p, "of(")) ep->p += 2;
                long rhs = ep_parse_atom(ep);
                lhs = (lhs * rhs) / 100;
            }
        } else {
            break;
        }
    }
    return lhs;
}

static long ep_parse_expr(ExprParser *ep) {
    long lhs = ep_parse_term(ep);
    while (!ep->err) {
        ep_skip(ep);
        char c = *ep->p;
        if (c == '+') { ep->p++; lhs += ep_parse_term(ep); }
        else if (c == '-') { ep->p++; lhs -= ep_parse_term(ep); }
        else break;
    }
    return lhs;
}

static int expr_eval_pemdas(const char *s, long *res) {
    /* Only accept clean symbolic/percent expressions (no stray trailing words) */
    ExprParser ep;
    ep.p = s;
    ep.err = 0;
    long v = ep_parse_expr(&ep);
    if (ep.err) return -1;
    ep_skip(&ep);
    while (*ep.p == '=' || *ep.p == '?' || *ep.p == '.' || *ep.p == '!') {
        ep.p++;
        ep_skip(&ep);
    }
    if (*ep.p != 0) return -1;
    *res = v;
    return 0;
}

/* ---------- Phase 3A: Exact 1-Variable Linear Equation Solver (SOLVE) ---------- */
static long gcd_pos(long a, long b) {
    if (a < 0) a = -a;
    if (b < 0) b = -b;
    while (b) { long t = a % b; a = b; b = t; }
    return a ? a : 1;
}

static int parse_lin_side(const char *p, const char *end, long *coef_out, long *const_out, char *var_out) {
    long coef = 0, cst = 0;
    int any = 0;
    while (p < end) {
        while (p < end && *p == ' ') p++;
        if (p >= end) break;
        int sign = 1;
        if (*p == '+') { p++; }
        else if (*p == '-') { sign = -1; p++; }
        while (p < end && *p == ' ') p++;
        if (p >= end) return -1;

        long num = 0;
        int has_num = 0;
        while (p < end && *p >= '0' && *p <= '9') {
            num = num * 10 + (*p - '0');
            p++;
            has_num = 1;
        }
        while (p < end && *p == ' ') p++;
        if (p < end && *p == '*') {
            p++;
            while (p < end && *p == ' ') p++;
        }
        if (p < end && *p >= 'a' && *p <= 'z') {
            char vc = *p++;
            if (*var_out && *var_out != vc) return -1;
            *var_out = vc;
            coef += sign * (has_num ? num : 1);
            any = 1;
        } else if (has_num) {
            cst += sign * num;
            any = 1;
        } else {
            return -1;
        }
    }
    if (!any) return -1;
    *coef_out = coef;
    *const_out = cst;
    return 0;
}

static int solve_eval(const char *raw, char *out, int outsz) {
    char buf[160];
    clean_lower_copy(raw, buf, sizeof(buf));
    /* Locate '=' and scan backward/forward to isolate the equation from English lead-in */
    char *eq = strchr(buf, '=');
    if (!eq) return -1;
    const char *lhs_start = eq;
    while (lhs_start > buf) {
        char c = lhs_start[-1];
        if ((c >= '0' && c <= '9') || c == ' ' || c == '+' || c == '-' || c == '*' ||
            (c >= 'a' && c <= 'z')) {
            /* Stop before English words (>= 2 consecutive letters) */
            if (c >= 'a' && c <= 'z' && lhs_start - 2 >= buf &&
                lhs_start[-2] >= 'a' && lhs_start[-2] <= 'z') {
                while (lhs_start < eq && (*lhs_start >= 'a' && *lhs_start <= 'z')) lhs_start++;
                break;
            }
            lhs_start--;
        } else {
            break;
        }
    }
    const char *rhs_start = eq + 1;
    const char *rhs_end = rhs_start;
    while (*rhs_end) {
        char c = *rhs_end;
        if ((c >= '0' && c <= '9') || c == ' ' || c == '+' || c == '-' || c == '*') {
            rhs_end++;
        } else if (c >= 'a' && c <= 'z' && !(rhs_end[1] >= 'a' && rhs_end[1] <= 'z')) {
            rhs_end++;
        } else {
            break;
        }
    }
    long lc = 0, lk = 0, rc = 0, rk = 0;
    char var = 0;
    if (parse_lin_side(lhs_start, eq, &lc, &lk, &var) != 0) return -1;
    if (parse_lin_side(rhs_start, rhs_end, &rc, &rk, &var) != 0) return -1;
    if (!var) return -1;

    /* Move variable terms left, constants right: A * var = C */
    long A = lc - rc;
    long C = rk - lk;
    if (A == 0) return -1;
    if (A < 0) { A = -A; C = -C; }

    if (C % A == 0) {
        long x = C / A;
        if (A == 1) {
            snprintf(out, outsz, "%c = %ld.", var, x);
        } else if (lk != 0 || rc != 0) {
            snprintf(out, outsz, "Step 1: %ld%c = %ld. Step 2: %c = %ld / %ld = %ld.",
                     A, var, C, var, C, A, x);
        } else {
            snprintf(out, outsz, "%c = %ld / %ld = %ld.", var, C, A, x);
        }
    } else {
        long g = gcd_pos(C, A);
        long num = C / g, den = A / g;
        long hundredths = (C * 100) / A;
        long whole = hundredths / 100;
        long frac = hundredths % 100;
        if (frac < 0) frac = -frac;
        snprintf(out, outsz, "Step 1: %ld%c = %ld. Step 2: %c = %ld/%ld (%s%ld.%02ld).",
                 A, var, C, var, num, den,
                 (C < 0 && whole == 0) ? "-" : "", whole, frac);
    }
    return 0;
}

static int calc_eval(const char *raw, long *res) {
    char buf[160];
    clean_lower_copy(raw, buf, sizeof(buf));
    const char *s = skip_qwords(buf);
    if (expr_eval_pemdas(s, res) == 0) return 0;
    long acc = 0;
    int have = 0;
    int op = 0; /* 1=add 2=sub 3=mul 4=div 5=half 6=double 8=sq 9=cube */
    while (*s) {
        while (*s == ' ') s++;
        if (!*s) break;
        int n;
        /* Note: handle binary '-' separately from negative number */
        if ((s[0] >= '0' && s[0] <= '9') ||
            (s[0] == '-' && (!have || op != 0) && s[1] >= '0' && s[1] <= '9')) {
            parse_int(s, &n);
            if (*s == '-') s++;
            while (*s >= '0' && *s <= '9') s++;
            if (!have) {
                if (op == 5) n = (n + 1) / 2;
                else if (op == 6) n *= 2;
                else if (op == 8) n = n * n;
                else if (op == 9) n = n * n * n;
                acc = n; have = 1;
            } else {
                switch (op) {
                case 1: acc += n; break;
                case 2: acc -= n; break;
                case 3: acc *= n; break;
                case 4: acc = n ? acc / n : 0; break;
                default: return -1;
                }
            }
            op = 0;
        } else {
            if (starts(s, "by") || starts(s, "a ") || starts(s, "an ") ||
                starts(s, "the ") || starts(s, "of ") || starts(s, "away")) {
                while (*s && *s != ' ') s++;
                continue;
            }
            if (s[0] == '+') { op = 1; s++; }
            else if (s[0] == '-') { op = 2; s++; }
            else if (s[0] == '*' || (s[0] == 'x' && (s[1] == ' ' || s[1] == 0 || (have && s[1] >= '0' && s[1] <= '9')))) { op = 3; s++; }
            else if (s[0] == '/') { op = 4; s++; }
            else if (starts(s, "plus") || starts(s, "add")) { op = 1; while (*s && *s != ' ') s++; }
            else if (starts(s, "take") || starts(s, "less") ||
                     starts(s, "minus") || starts(s, "subtract")) { op = 2; while (*s && *s != ' ') s++; }
            else if (starts(s, "times") || starts(s, "multiplied")) { op = 3; while (*s && *s != ' ') s++; }
            else if (starts(s, "divided") || starts(s, "divide") ||
                     starts(s, "over")) { op = 4; while (*s && *s != ' ') s++; }
            else if (starts(s, "half")) { op = 5; while (*s && *s != ' ') s++; }
            else if (starts(s, "double")) { op = 6; while (*s && *s != ' ') s++; }
            else if (starts(s, "squared")) { op = 8; while (*s && *s != ' ') s++; }
            else if (starts(s, "cubed")) { op = 9; while (*s && *s != ' ') s++; }
            else if (have && op == 0) break;
            else return -1;
        }
    }
    if (!have) return -1;
    if (op == 5) acc = (acc + 1) / 2;
    else if (op == 6) acc *= 2;
    else if (op == 8) acc = acc * acc;
    else if (op == 9) acc = acc * acc * acc;
    *res = acc;
    return 0;
}

/* ---------- CONVERT ---------- */

typedef struct { const char *name; int kind; int num, den; } Unit;
static const Unit UNITS[] = {
    {"mile", 0, 1609340, 1}, {"miles", 0, 1609340, 1}, {"mi", 0, 1609340, 1},
    {"km", 0, 1000000, 1}, {"kilometer", 0, 1000000, 1},
    {"kilometers", 0, 1000000, 1},
    {"meter", 0, 1000, 1}, {"meters", 0, 1000, 1}, {"m", 0, 1000, 1},
    {"cm", 0, 10, 1}, {"centimeter", 0, 10, 1}, {"centimeters", 0, 10, 1},
    {"yard", 0, 914, 1}, {"yards", 0, 914, 1}, {"yd", 0, 914, 1},
    {"foot", 0, 304, 1}, {"feet", 0, 304, 1}, {"ft", 0, 304, 1},
    {"inch", 0, 25, 1}, {"inches", 0, 25, 1}, {"in", 0, 25, 1},
    {"hour", 1, 3600, 1}, {"hours", 1, 3600, 1},
    {"minute", 1, 60, 1}, {"minutes", 1, 60, 1},
    {"second", 1, 1, 1}, {"seconds", 1, 1, 1},
    {"day", 1, 86400, 1}, {"days", 1, 86400, 1},
    {"week", 1, 604800, 1}, {"weeks", 1, 604800, 1},
    {"month", 1, 2592000, 1}, {"months", 1, 2592000, 1},
    {"year", 1, 31536000, 1}, {"years", 1, 31536000, 1},
    {"decade", 1, 315360000, 1}, {"decades", 1, 315360000, 1},
    {"stone", 2, 14, 1}, {"stones", 2, 14, 1},
    {"pound", 2, 1, 1}, {"pounds", 2, 1, 1}, {"lb", 2, 1, 1}, {"lbs", 2, 1, 1},
    {"kilogram", 2, 220462, 100000}, {"kilograms", 2, 220462, 100000},
    {"kg", 2, 220462, 100000},
    {"gram", 2, 220462, 100000000}, {"grams", 2, 220462, 100000000}, {"g", 2, 220462, 100000000},
    {"ounce", 2, 1, 16}, {"ounces", 2, 1, 16}, {"oz", 2, 1, 16},
    {"celsius", 3, 1, 1}, {"centigrade", 3, 1, 1}, {"c", 3, 1, 1},
    {"fahrenheit", 3, 1, 1}, {"f", 3, 1, 1},
    {NULL, 0, 0, 0}
};

static const Unit *find_unit(const char *w) {
    for (int i = 0; UNITS[i].name; i++)
        if (!strcmp(UNITS[i].name, w)) return &UNITS[i];
    return NULL;
}

static int convert_eval(const char *raw, char *out, int outsz) {
    char buf[160];
    clean_lower_copy(raw, buf, sizeof(buf));
    char *w[24];
    int nw = 0;
    char *tok = strtok(buf, " ");
    while (tok && nw < 24) { w[nw++] = tok; tok = strtok(NULL, " "); }

    int ni = -1, fi = -1, ti = -1;
    for (int i = 0; i < nw; i++) {
        int n;
        if (ni < 0 && parse_int(w[i], &n)) { ni = i; continue; }
        if (fi < 0 && find_unit(w[i])) { fi = i; continue; }
        if (fi >= 0 && ti < 0 && find_unit(w[i]) && i != fi) { ti = i; break; }
    }
    if (ni < 0 || fi < 0 || ti < 0 || ni >= fi || fi >= ti) return -1;
    int amount;
    parse_int(w[ni], &amount);
    const Unit *fu = find_unit(w[fi]), *tu = find_unit(w[ti]);
    if (fu->kind != tu->kind) return -1;
    if (fu->kind == 3) {
        int is_c = !strcmp(fu->name, "celsius") || !strcmp(fu->name, "centigrade") || !strcmp(fu->name, "c");
        int to_f = !strcmp(tu->name, "fahrenheit") || !strcmp(tu->name, "f");
        long long val;
        if (is_c != to_f) val = amount;
        else if (is_c) val = (amount * 9 + 2) / 5 + 32;
        else val = ((amount - 32) * 5 + (amount >= 32 ? 4 : -4)) / 9;
        if (val > 2000000000LL) val = 2000000000LL;
        if (val < -2000000000LL) val = -2000000000LL;
        snprintf(out, outsz, "%ld %s", (long)val, tu->name);
        return 0;
    }
    long long base = (long long)amount * fu->num;
    long long numer = base * tu->den;
    long long denom = (long long)fu->den * tu->num;
    long long val = denom ? (numer + denom / 2) / denom : 0;
    if (val > 2000000000LL) val = 2000000000LL;
    if (val < -2000000000LL) val = -2000000000LL;
    snprintf(out, outsz, "%ld %s", (long)val, tu->name);
    return 0;
}

/* ---------- DEFINE / LOOKUP ---------- */

static const struct { const char *k, *v; } DEFS[] = {
    {"earth", "the third planet from the sun and our home world"},
    {"sun", "the star at the center of our solar system"},
    {"moon", "the natural satellite that orbits earth"},
    {"mars", "the fourth planet from the sun, known as the red planet"},
    {"playstation", "a 32-bit video game console released by sony in 1994"},
    {"ps1", "the original sony playstation console released in 1994"},
    {"psxgpt", "an offline disc-swapped moe ai assistant running natively on the sony playstation 1"},
    {"photosynthesis", "the process plants use to make food from sunlight"},
    {"gravity", "the force that pulls objects toward each other"},
    {"compiler", "a program that translates code into machine code"},
    {"volcano", "a mountain that can erupt with molten lava"},
    {"internet", "a global network of interconnected computers"},
    {"electricity", "the flow of electric charge"},
    {"hurricane", "a huge spinning tropical storm over the ocean"},
    {"democracy", "a system of government where people vote for leaders"},
    {"robot", "a machine that can perform tasks automatically"},
    {"computer", "a machine that stores and processes information"},
    {NULL, NULL}
};

static int define_eval(const char *raw, char *out, int outsz) {
    char buf[160];
    clean_lower_copy(raw, buf, sizeof(buf));
    const char *p = skip_qwords(buf);
    for (int i = 0; DEFS[i].k; i++) {
        if (!strcmp(p, DEFS[i].k)) {
            snprintf(out, outsz, "%s", DEFS[i].v);
            return 0;
        }
    }
    return -1;
}

/* ---------- DRAW / DRAW2 (compact 4px grid + named colors + backdrops) ---------- */

static DrawOp g_draw_ops[DRAW_MAX_OPS];
static int    g_ndraw;

static __attribute__((noinline, optimize("Os"))) int clampi(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static const struct { const char *name; uint8_t r, g, b; } DRAW_PAL[] = {
    {"red",    225,  52,  56}, {"dred",   150,  32,  36},
    {"orange", 245, 132,  38}, {"yellow", 250, 215,  52},
    {"gold",   235, 185,  42}, {"green",   46, 172,  72},
    {"dgreen",  28,  96,  48}, {"lime",    85, 232, 112},
    {"cyan",    72, 212, 238}, {"sky",    128, 198, 248},
    {"blue",    48, 132, 235}, {"navy",    24,  42,  92},
    {"purple", 156,  78, 220}, {"pink",   242, 102, 158},
    {"brown",  124,  76,  42}, {"tan",    232, 198, 146},
    {"white",  242, 246, 252}, {"lgray",  184, 192, 204},
    {"gray",   108, 116, 130}, {"black",   26,  30,  40},
    {"teal",    32, 178, 170}, {"magenta",224,  52, 188},
    {"indigo",  64,  58, 168}, {"cream",  248, 240, 214},
    {"coral",  248, 116,  96}, {"silver", 196, 204, 218},
    {NULL, 0, 0, 0}
};

static void emit_op(DrawOp *ops, int *n, int max, uint8_t op,
                    int v0, int v1, int v2, int v3, int v4, int v5) {
    if (*n >= max) return;
    DrawOp *o = &ops[(*n)++];
    o->op = op;
    o->v[0] = (int16_t)v0; o->v[1] = (int16_t)v1; o->v[2] = (int16_t)v2;
    o->v[3] = (int16_t)v3; o->v[4] = (int16_t)v4; o->v[5] = (int16_t)v5;
}

static DrawOp *g_dc_ops;
static int    *g_dc_n;
static int     g_dc_max;

#define DC_NOINLINE __attribute__((noinline, optimize("Os")))

static void dc_begin(DrawOp *ops, int *n, int max) {
    g_dc_ops = ops; g_dc_n = n; g_dc_max = max;
}
static DC_NOINLINE void dc_grad(int r1, int g1, int b1, int r2, int g2, int b2) {
    emit_op(g_dc_ops, g_dc_n, g_dc_max, DOP_GRAD, r1, g1, b1, r2, g2, b2);
}
static DC_NOINLINE void dc_col(int r, int g, int b) {
    emit_op(g_dc_ops, g_dc_n, g_dc_max, DOP_COLOR, r, g, b, 0, 0, 0);
}
static DC_NOINLINE void dc_box(int x, int y, int w, int h) {
    emit_op(g_dc_ops, g_dc_n, g_dc_max, DOP_BOX, x, y, w, h, 0, 0);
}
static DC_NOINLINE void dc_frame(int x, int y, int w, int h) {
    emit_op(g_dc_ops, g_dc_n, g_dc_max, DOP_FRAME, x, y, w, h, 0, 0);
}
static DC_NOINLINE void dc_line(int x1, int y1, int x2, int y2) {
    emit_op(g_dc_ops, g_dc_n, g_dc_max, DOP_LINE, x1, y1, x2, y2, 0, 0);
}
static DC_NOINLINE void dc_tri(int x1, int y1, int x2, int y2, int x3, int y3) {
    emit_op(g_dc_ops, g_dc_n, g_dc_max, DOP_TRI, x1, y1, x2, y2, x3, y3);
}
static DC_NOINLINE void dc_disc(int cx, int cy, int r) {
    emit_op(g_dc_ops, g_dc_n, g_dc_max, DOP_DISC, cx, cy, r, 0, 0, 0);
}
static DC_NOINLINE void dc_dot(int x, int y) {
    emit_op(g_dc_ops, g_dc_n, g_dc_max, DOP_DOT, x, y, 0, 0, 0, 0);
}

static void expand_bg_ops(const char *mode, DrawOp *ops, int *n, int max) {
    static const struct {
        const char *name;
        uint8_t r1, g1, b1, r2, g2, b2, gr, gg, gb, gy, flag;
    } BGS[20] = {
        {"day",        50,132,225, 150,210,248,  48,158, 66, 186, 0},
        {"meadow",     50,132,225, 150,210,248,  56,174, 72, 184, 0},
        {"sunset",     52, 28, 96, 248,135, 62,  38, 52, 44, 186, 0},
        {"night",       8, 12, 34,  24, 38, 82,  24, 58, 42, 186, 1},
        {"city",       12, 16, 44,  38, 46, 98,  34, 38, 52, 186, 1},
        {"space",       6,  8, 24,  18, 16, 48,   0,  0,  0,   0, 2},
        {"underwater", 20,102,182,  10, 44, 98, 195,170,115, 194, 0},
        {"snow",       32, 54,104, 105,148,198, 234,242,252, 186, 0},
        {"ocean",      55,135,225, 165,215,245,  24,102,192, 170, 0},
        {"beach",      52,148,236, 168,222,248, 236,204,132, 184, 0},
        {"desert",    245,178, 72, 250,224,152, 218,176, 98, 184, 0},
        {"neon",       16, 10, 44, 104, 22,118,  14, 18, 42, 184, 3},
        {"cyber",      16, 10, 44, 104, 22,118,  14, 18, 42, 184, 3},
        {"forest",     36, 94, 92, 134,194,152,  26, 84, 44, 184, 0},
        {"cave",       18, 16, 26,  42, 36, 52,  32, 28, 36, 186, 0},
        {"volcano",    52, 16, 24, 212, 68, 34,  42, 32, 36, 186, 0},
        {"autumn",    214, 96, 52, 248,204,138, 132, 76, 38, 186, 0},
        {"arctic",     16, 48, 86,  72,212,188, 224,242,252, 186, 0},
        {"dawn",       64, 58,168, 242,152,184,  54, 42, 74, 186, 0},
        {"storm",      24, 28, 42,  66, 76, 98,  36, 42, 52, 186, 4}
    };
    static const int16_t STAR_XY[10] = { 36,36, 96,56, 214,34, 272,68, 152,36 };
    for (int i = 0; i < 20; i++) {
        if (strcmp(mode, BGS[i].name) != 0) continue;
        dc_begin(ops, n, max);
        dc_grad(BGS[i].r1, BGS[i].g1, BGS[i].b1, BGS[i].r2, BGS[i].g2, BGS[i].b2);
        if (BGS[i].flag == 1 || BGS[i].flag == 2) {
            dc_col(245, 248, 255);
            for (int s = 0; s < 4; s++) dc_dot(STAR_XY[s * 2], STAR_XY[s * 2 + 1]);
            if (BGS[i].flag == 2) { dc_dot(282, 162); return; }
        }
        if (BGS[i].flag == 4) {
            dc_col(245, 224, 96);
            dc_line(256, 20, 240, 72);
            dc_line(240, 72, 252, 118);
        }
        dc_col(BGS[i].gr, BGS[i].gg, BGS[i].gb);
        dc_box(0, BGS[i].gy, 320, 240 - BGS[i].gy);
        if (BGS[i].flag == 3) {
            dc_col(56, 224, 242);
            dc_line(0, 184, 320, 184);
        }
        return;
    }
}

/* ---------- DREAM 3.5 (100% Archetype-Free Procedural Art Synthesizer) ----------
 * Zero hardcoded visual archetypes or fixed palettes!
 * Generates a unique harmonious HSV palette + 3-4 randomly composed generative
 * layers (sky/glow, primary math geometry, counter-layer, constellation details)
 * strictly within DRAW_MAX_OPS (64) and populates g_dream_traits with the real
 * visual traits generated so the neural model can invent an original caption.
 */

static uint32_t g_tools_seed = 0x311A0001u;
static char     g_dream_traits[96] = "vibrant abstract geometry";
static int      g_last_draw_was_dream = 0;
static int      g_draw_style = 0; /* 0=auto 70/30, 1=filled, 2=sketch */

void tools_set_seed(uint32_t seed) {
    g_tools_seed = seed ? seed : 0x311A0001u;
}

void tools_set_draw_style(int style) {
    g_draw_style = (style >= 0 && style <= 2) ? style : 0;
}

const char *tools_last_dream_traits(void) {
    return g_dream_traits;
}

int tools_last_draw_was_dream(void) {
    return g_last_draw_was_dream;
}

static uint32_t dream_rng(uint32_t *st) {
    *st = (*st * 1664525u) + 1013904223u;
    return (*st >> 16) & 0x7FFFu;
}

/* Integer HSV (h: 0..359, s: 0..255, v: 0..255) -> RGB (0..255) */
static void hsv_to_rgb(int h, int s, int v, uint8_t *r, uint8_t *g, uint8_t *b) {
    h %= 360;
    if (h < 0) h += 360;
    int region = h / 60;
    int rem = (h - region * 60) * 255 / 60;
    int p = (v * (255 - s)) >> 8;
    int q = (v * (255 - ((s * rem) >> 8))) >> 8;
    int t = (v * (255 - ((s * (255 - rem)) >> 8))) >> 8;
    switch (region) {
    case 0: *r = (uint8_t)v; *g = (uint8_t)t; *b = (uint8_t)p; break;
    case 1: *r = (uint8_t)q; *g = (uint8_t)v; *b = (uint8_t)p; break;
    case 2: *r = (uint8_t)p; *g = (uint8_t)v; *b = (uint8_t)t; break;
    case 3: *r = (uint8_t)p; *g = (uint8_t)q; *b = (uint8_t)v; break;
    case 4: *r = (uint8_t)t; *g = (uint8_t)p; *b = (uint8_t)v; break;
    default: *r = (uint8_t)v; *g = (uint8_t)p; *b = (uint8_t)q; break;
    }
}

static const char *hue_to_word(int h) {
    static const char * const HNAMES[12] = {
        "crimson", "amber", "gold", "lime", "emerald", "teal",
        "cyan", "cobalt", "indigo", "violet", "magenta", "rose"
    };
    h %= 360;
    if (h < 0) h += 360;
    return HNAMES[(h / 30) % 12];
}

static int DC_NOINLINE tools_dream_parse(const char *args, DrawOp *ops, int max) {
    static const int8_t COS12[12] = { 64, 55, 32, 0, -32, -55, -64, -55, -32, 0, 32, 55 };
    static const int8_t SIN12[12] = { 0, 32, 55, 64, 55, 32, 0, -32, -55, -64, -55, -32 };

    uint32_t st = g_tools_seed ^ 2166136261u;
    if (args) {
        for (const char *p = args; *p; p++) {
            st ^= (uint8_t)*p;
            st *= 16777619u;
        }
    }
    dream_rng(&st);
    dream_rng(&st);

    /* 1. Procedurally synthesize a 5-color harmonious palette in HSV space */
    int base_h = (int)(dream_rng(&st) % 360u);
    int harm   = (int)(dream_rng(&st) % 6u);
    int mood   = (int)(dream_rng(&st) % 3u); /* 0=dark neon, 1=vivid balanced, 2=soft pastel */
    int h2 = base_h, h3 = base_h;
    if (harm == 0)      { h2 = (base_h + 32) % 360;  h3 = (base_h + 64) % 360; }  /* analogous */
    else if (harm == 1) { h2 = (base_h + 180) % 360; h3 = (base_h + 25) % 360; }  /* complementary */
    else if (harm == 2) { h2 = (base_h + 150) % 360; h3 = (base_h + 210) % 360; } /* split-comp */
    else if (harm == 3) { h2 = (base_h + 120) % 360; h3 = (base_h + 240) % 360; } /* triadic */
    else if (harm == 4) { h2 = (base_h + 90) % 360;  h3 = (base_h + 220) % 360; } /* tetradic */
    else                { h2 = (base_h + 170) % 360; h3 = (base_h + 340) % 360; } /* duotone */

    uint8_t pal[5][3];
    if (mood == 0) { /* dark glowing */
        hsv_to_rgb(base_h, 190, 42,  &pal[0][0], &pal[0][1], &pal[0][2]);
        hsv_to_rgb(h2,     175, 86,  &pal[1][0], &pal[1][1], &pal[1][2]);
        hsv_to_rgb(h2,     225, 240, &pal[2][0], &pal[2][1], &pal[2][2]);
        hsv_to_rgb(h3,     220, 235, &pal[3][0], &pal[3][1], &pal[3][2]);
        hsv_to_rgb(base_h, 90,  252, &pal[4][0], &pal[4][1], &pal[4][2]);
    } else if (mood == 1) { /* vivid */
        hsv_to_rgb(base_h, 150, 96,  &pal[0][0], &pal[0][1], &pal[0][2]);
        hsv_to_rgb(h2,     130, 175, &pal[1][0], &pal[1][1], &pal[1][2]);
        hsv_to_rgb(h3,     215, 235, &pal[2][0], &pal[2][1], &pal[2][2]);
        hsv_to_rgb(base_h, 210, 220, &pal[3][0], &pal[3][1], &pal[3][2]);
        hsv_to_rgb(h2,     65,  250, &pal[4][0], &pal[4][1], &pal[4][2]);
    } else { /* soft luminous pastel */
        hsv_to_rgb(base_h, 85,  175, &pal[0][0], &pal[0][1], &pal[0][2]);
        hsv_to_rgb(h2,     95,  230, &pal[1][0], &pal[1][1], &pal[1][2]);
        hsv_to_rgb(h3,     160, 225, &pal[2][0], &pal[2][1], &pal[2][2]);
        hsv_to_rgb(base_h, 180, 150, &pal[3][0], &pal[3][1], &pal[3][2]);
        hsv_to_rgb(h3,     45,  252, &pal[4][0], &pal[4][1], &pal[4][2]);
    }

    /* Keep every Dream tightly composed within MC_GALLERY_OPS (34) so saved Memory Card
     * gallery artworks match live on-screen Dreams 100% with zero clipping! */
    int dmax = max > 34 ? 34 : max;
    int n = 0;
    dc_begin(ops, &n, dmax);

    /* Layer 0: Atmospheric Gradient + optional horizon/glow */
    dc_grad(pal[0][0], pal[0][1], pal[0][2], pal[1][0], pal[1][1], pal[1][2]);
    int prim_kind = (int)(dream_rng(&st) % 10u);
    int bg_mode = (prim_kind >= 6) ? 0 : (int)(dream_rng(&st) % 3u);
    if (bg_mode == 1) {
        int hy = 135 + (int)(dream_rng(&st) % 55u);
        dc_col(pal[0][0] >> 1, pal[0][1] >> 1, pal[0][2] >> 1);
        dc_box(0, hy, 320, 240 - hy);
    } else if (bg_mode == 2) {
        int gx = 60 + (int)(dream_rng(&st) % 200u);
        int gy = 50 + (int)(dream_rng(&st) % 110u);
        int gr = 28 + (int)(dream_rng(&st) % 44u);
        dc_col(pal[4][0], pal[4][1], pal[4][2]);
        dc_disc(gx, gy, gr);
    }

    /* Layer 1: Primary Procedural Mathematical Generator (10 distinct art movements!) */
    int cx = 90 + (int)(dream_rng(&st) % 140u);
    int cy = 75 + (int)(dream_rng(&st) % 90u);
    const char *geo_word = "abstract forms";

    if (prim_kind == 0) {
        /* Subdivided geometric blocks & offset frames */
        geo_word = "geometric blocks";
        for (int pass = 0; pass < 2 && n < dmax - 6; pass++) {
            dc_col(pal[2 + pass][0], pal[2 + pass][1], pal[2 + pass][2]);
            int cnt = 4 + (int)(dream_rng(&st) % 3u);
            for (int k = 0; k < cnt && n < dmax - 6; k++) {
                int bx = 14 + (int)(dream_rng(&st) % 236u);
                int by = 16 + (int)(dream_rng(&st) % 168u);
                int bw = 20 + (int)(dream_rng(&st) % 68u);
                int bh = 16 + (int)(dream_rng(&st) % 60u);
                if ((k + pass) & 1) dc_box(bx, by, bw, bh);
                else                dc_frame(bx, by, bw, bh);
            }
        }
    } else if (prim_kind == 1) {
        /* Radial symmetric burst & orbital nodes (4/6/12-fold random symmetry) */
        geo_word = "radial rings";
        static const int SYM_STEP[3] = { 3, 2, 2 };
        int step = SYM_STEP[dream_rng(&st) % 3u];
        int r_out = 42 + (int)(dream_rng(&st) % 52u);
        int r_in  = 16 + (int)(dream_rng(&st) % 24u);
        int r_node = 5 + (int)(dream_rng(&st) % 10u);
        int rot = (int)(dream_rng(&st) % 12u);
        dc_col(pal[3][0], pal[3][1], pal[3][2]);
        dc_disc(cx, cy, r_in + 8);
        dc_col(pal[2][0], pal[2][1], pal[2][2]);
        for (int k = 0; k < 12 && n < dmax - 7; k += step) {
            int a = (k + rot) % 12;
            int px = clampi(cx + (COS12[a] * r_out) / 64, 8, 311);
            int py = clampi(cy + (SIN12[a] * r_out) / 64, 8, 231);
            dc_line(cx, cy, px, py);
            dc_disc(px, py, r_node);
        }
        dc_col(pal[4][0], pal[4][1], pal[4][2]);
        dc_disc(cx, cy, r_in / 2 + 4);
    } else if (prim_kind == 2) {
        /* Layered procedural triangle prisms & crystalline shards */
        geo_word = "crystal shards";
        for (int pass = 0; pass < 3 && n < dmax - 6; pass++) {
            dc_col(pal[2 + pass][0], pal[2 + pass][1], pal[2 + pass][2]);
            for (int k = 0; k < 4 && n < dmax - 6; k++) {
                int x1 = 14 + (int)(dream_rng(&st) % 286u);
                int y1 = 22 + (int)(dream_rng(&st) % 190u);
                int dx1 = (int)(dream_rng(&st) % 104u) - 52;
                int dy1 = (int)(dream_rng(&st) % 92u) - 46;
                int dx2 = (int)(dream_rng(&st) % 104u) - 52;
                int dy2 = (int)(dream_rng(&st) % 92u) - 46;
                dc_tri(x1, y1,
                       clampi(x1 + dx1, 4, 315), clampi(y1 + dy1, 4, 235),
                       clampi(x1 + dx2, 4, 315), clampi(y1 + dy2, 4, 235));
            }
        }
    } else if (prim_kind == 3) {
        /* Multi-phase trigonometric ocean/wave ribbons */
        geo_word = "flowing waves";
        for (int b = 0; b < 2 && n < dmax - 6; b++) {
            int ph = (int)(dream_rng(&st) % 12u);
            int freq = 1 + (int)(dream_rng(&st) % 3u);
            int amp = 18 + (int)(dream_rng(&st) % 34u);
            int base_y = 82 + b * 62 + (int)(dream_rng(&st) % 20u);
            dc_col(pal[2 + b][0], pal[2 + b][1], pal[2 + b][2]);
            int py = clampi(base_y + (SIN12[ph % 12] * amp) / 64, 14, 224);
            for (int k = 1; k <= 10 && n < dmax - 6; k++) {
                int ny = clampi(base_y + (SIN12[(ph + k * freq) % 12] * amp) / 64, 14, 224);
                dc_line((k - 1) * 31 + 5, py, k * 31 + 5, ny);
                py = ny;
            }
        }
    } else if (prim_kind == 4) {
        /* Iterative procedural branching tree / lightning forks (grouped by color to fit <=34 ops!) */
        geo_word = "branching arcs";
        int bx[14], by[14], bd[14], ex[14], ey[14];
        int head = 0, tail = 0, nseg = 0;
        bx[tail] = cx; by[tail] = 216; bd[tail] = 9; tail++;
        dc_col(pal[2][0], pal[2][1], pal[2][2]);
        while (head < tail && nseg < 11 && n < dmax - 11) {
            int x0 = bx[head], y0 = by[head], dir = bd[head];
            head++;
            int len = 26 + (int)(dream_rng(&st) % 24u);
            int x1 = clampi(x0 + (COS12[dir] * len) / 64, 10, 309);
            int y1 = clampi(y0 + (SIN12[dir] * len) / 64, 12, 226);
            dc_line(x0, y0, x1, y1);
            ex[nseg] = x1; ey[nseg] = y1; nseg++;
            if (tail + 1 < 13) {
                int dl = 1 + (int)(dream_rng(&st) % 2u);
                bx[tail] = x1; by[tail] = y1; bd[tail] = (dir + 12 - dl) % 12; tail++;
                bx[tail] = x1; by[tail] = y1; bd[tail] = (dir + dl) % 12; tail++;
            }
        }
        dc_col(pal[3][0], pal[3][1], pal[3][2]);
        for (int k = 3; k < nseg && n < dmax - 5; k++) {
            dc_disc(ex[k], ey[k], 4 + (int)(dream_rng(&st) % 6u));
        }
    } else if (prim_kind == 5) {
        /* Tilted geometric planes & perspective slices */
        geo_word = "tilted planes";
        int vx = 60 + (int)(dream_rng(&st) % 200u);
        int vy = 48 + (int)(dream_rng(&st) % 86u);
        dc_col(pal[3][0], pal[3][1], pal[3][2]);
        for (int k = 0; k < 7 && n < dmax - 12; k++) {
            int ex = (k * 52) + (int)(dream_rng(&st) % 14u);
            dc_line(vx, vy, clampi(ex, 0, 319), 238);
        }
        dc_col(pal[2][0], pal[2][1], pal[2][2]);
        for (int k = 0; k < 5 && n < dmax - 6; k++) {
            int fy = vy + 18 + k * 28;
            int fw = 44 + k * 42;
            dc_frame(clampi(vx - fw / 2, 4, 280), clampi(fy, 8, 220),
                     clampi(fw, 16, 308), 14 + k * 5);
        }
    } else if (prim_kind == 6) {
        /* 3.6 NEW: Retro Synthwave Horizon Grid + Striped Sun + Mountains (~27 ops!) */
        geo_word = "synthwave horizon";
        int hy = 128 + (int)(dream_rng(&st) % 24u);
        int sun_x = 110 + (int)(dream_rng(&st) % 100u);
        int sun_r = 34 + (int)(dream_rng(&st) % 16u);
        /* Glowing sun on the horizon */
        dc_col(pal[4][0], pal[4][1], pal[4][2]);
        dc_disc(sun_x, hy - 14, sun_r);
        /* Retro horizontal scanline slices across lower sun */
        dc_col(pal[1][0], pal[1][1], pal[1][2]);
        dc_box(sun_x - sun_r - 2, hy - 10, sun_r * 2 + 4, 3);
        dc_box(sun_x - sun_r - 2, hy - 2,  sun_r * 2 + 4, 4);
        /* Silhouette mountain peaks along the horizon */
        dc_col(pal[0][0] >> 1, pal[0][1] >> 1, pal[0][2] >> 1);
        dc_tri(-10, hy, 58 + (int)(dream_rng(&st) % 30u), hy - 42, 138, hy);
        dc_tri(170, hy, 232 + (int)(dream_rng(&st) % 36u), hy - 48, 330, hy);
        /* Dark ground plane + neon perspective grid */
        dc_box(0, hy, 320, 240 - hy);
        dc_col(pal[2][0], pal[2][1], pal[2][2]);
        dc_line(0, hy, 319, hy);
        static const int GY[4] = { 10, 26, 48, 78 };
        for (int k = 0; k < 4 && hy + GY[k] < 238; k++)
            dc_line(0, hy + GY[k], 319, hy + GY[k]);
        for (int k = -3; k <= 3; k++)
            dc_line(160 + k * 22, hy, clampi(160 + k * 66, 0, 319), 239);
    } else if (prim_kind == 7) {
        /* 3.6 NEW: Concentric Solar System / Orbital Rings (~25 ops!) */
        geo_word = "cosmic orbits";
        int ox = 128 + (int)(dream_rng(&st) % 64u);
        int oy = 104 + (int)(dream_rng(&st) % 36u);
        /* Nested orbital frames + inner glow */
        dc_col(pal[3][0], pal[3][1], pal[3][2]);
        for (int ring = 1; ring <= 4; ring++) {
            int rx = ring * 30;
            int ry = ring * 21;
            dc_frame(clampi(ox - rx, 4, 312), clampi(oy - ry, 4, 232),
                     clampi(rx * 2, 12, 312), clampi(ry * 2, 12, 232));
        }
        /* Central glowing star */
        dc_col(pal[4][0], pal[4][1], pal[4][2]);
        dc_disc(ox, oy, 18);
        dc_col(pal[2][0], pal[2][1], pal[2][2]);
        dc_disc(ox, oy, 10);
        /* Orbiting planets + tiny moons */
        for (int ring = 1; ring <= 4; ring++) {
            int a = (int)(dream_rng(&st) % 12u);
            int px = clampi(ox + (COS12[a] * ring * 30) / 64, 12, 308);
            int py = clampi(oy + (SIN12[a] * ring * 21) / 64, 12, 228);
            dc_col(pal[2 + (ring & 1)][0], pal[2 + (ring & 1)][1], pal[2 + (ring & 1)][2]);
            dc_disc(px, py, 5 + (ring % 3) * 3);
        }
    } else if (prim_kind == 8) {
        /* 3.6 NEW: Moonlit Geometric Night Skyline (~28 ops!) */
        geo_word = "neon skyline";
        int mx = 52 + (int)(dream_rng(&st) % 216u);
        int my = 38 + (int)(dream_rng(&st) % 42u);
        dc_col(pal[4][0], pal[4][1], pal[4][2]);
        dc_disc(mx, my, 22 + (int)(dream_rng(&st) % 12u));
        /* Skyscraper silhouettes */
        int bx[7], bw[7], bh[7];
        dc_col(pal[0][0] >> 1, pal[0][1] >> 1, pal[0][2] >> 1);
        int curx = 6;
        int nb = 0;
        for (int k = 0; k < 7 && curx < 300; k++) {
            int w = 28 + (int)(dream_rng(&st) % 22u);
            int h = 58 + (int)(dream_rng(&st) % 92u);
            if (curx + w > 316) w = 316 - curx;
            dc_box(curx, 240 - h, w, h);
            bx[nb] = curx; bw[nb] = w; bh[nb] = h; nb++;
            curx += w + 4 + (int)(dream_rng(&st) % 8u);
        }
        /* Glowing architectural accent strips / lit windows */
        dc_col(pal[2][0], pal[2][1], pal[2][2]);
        for (int k = 0; k < nb && n < dmax - 8; k++) {
            dc_box(bx[k] + 5, 240 - bh[k] + 8, bw[k] - 10, 5);
            if (bh[k] > 85)
                dc_box(bx[k] + 5, 240 - bh[k] + 24, (bw[k] - 10) / 2 + 4, 5);
        }
        dc_col(pal[3][0], pal[3][1], pal[3][2]);
        for (int k = 0; k < nb && n < dmax - 5; k += 2) {
            dc_frame(bx[k], 240 - bh[k], bw[k], bh[k]);
        }
    } else {
        /* 3.6 NEW: Golden Cosmic Spiral / Vortex (~26 ops!) */
        geo_word = "celestial spiral";
        int sx = 128 + (int)(dream_rng(&st) % 64u);
        int sy = 96 + (int)(dream_rng(&st) % 48u);
        int dir = (dream_rng(&st) & 1u) ? 1 : 11;
        int rot = (int)(dream_rng(&st) % 12u);
        int px = sx, py = sy;
        /* Spiral arm lines */
        dc_col(pal[3][0], pal[3][1], pal[3][2]);
        for (int k = 1; k <= 10; k++) {
            int a = (rot + k * dir) % 12;
            int r = 10 + k * 9;
            int nx = clampi(sx + (COS12[a] * r) / 64, 10, 310);
            int ny = clampi(sy + (SIN12[a] * r * 3) / 256, 10, 230);
            dc_line(px, py, nx, ny);
            px = nx; py = ny;
        }
        /* Scaling luminous orbs along the spiral */
        dc_col(pal[2][0], pal[2][1], pal[2][2]);
        for (int k = 1; k <= 10; k++) {
            int a = (rot + k * dir) % 12;
            int r = 10 + k * 9;
            int nx = clampi(sx + (COS12[a] * r) / 64, 10, 310);
            int ny = clampi(sy + (SIN12[a] * r * 3) / 256, 10, 230);
            dc_disc(nx, ny, 3 + k);
        }
        dc_col(pal[4][0], pal[4][1], pal[4][2]);
        dc_disc(sx, sy, 9);
    }

    /* Layer 2: Random Counter-Accent Pass (only for classic 0..5 styles so 6..9 stay iconic!) */
    if (prim_kind < 6 && n < dmax - 6) {
        int acc_kind = (int)(dream_rng(&st) % 3u);
        dc_col(pal[3][0], pal[3][1], pal[3][2]);
        if (acc_kind == 0) {
            for (int k = 0; k < 3 && n < dmax - 4; k++) {
                int dx = 30 + (int)(dream_rng(&st) % 260u);
                int dy = 24 + (int)(dream_rng(&st) % 180u);
                dc_disc(dx, dy, 6 + (int)(dream_rng(&st) % 14u));
            }
        } else if (acc_kind == 1) {
            int fx = 30 + (int)(dream_rng(&st) % 120u);
            int fy = 24 + (int)(dream_rng(&st) % 80u);
            dc_frame(fx, fy, 80 + (int)(dream_rng(&st) % 90u), 60 + (int)(dream_rng(&st) % 80u));
        } else {
            for (int k = 0; k < 2 && n < dmax - 4; k++) {
                int tx = 40 + (int)(dream_rng(&st) % 240u);
                int ty = 40 + (int)(dream_rng(&st) % 160u);
                dc_tri(tx, ty - 18, clampi(tx - 16, 4, 315), ty + 14, clampi(tx + 16, 4, 315), ty + 14);
            }
        }
    }

    /* Layer 3: Constellation Sparks / Highlights */
    if (n < dmax - 2) {
        dc_col(pal[4][0], pal[4][1], pal[4][2]);
        int nsparks = 3 + (int)(dream_rng(&st) % 4u);
        for (int k = 0; k < nsparks && n < dmax; k++) {
            dc_dot(12 + (int)(dream_rng(&st) % 296u), 12 + (int)(dream_rng(&st) % 214u));
        }
    }

    /* Record real generated visual traits for original neural title generation! */
    static const char * const MOOD_WORDS[3] = { "dark glowing", "vivid", "soft pastel" };
    snprintf(g_dream_traits, sizeof(g_dream_traits), "%s %s and %s %s",
             MOOD_WORDS[mood], hue_to_word(base_h), hue_to_word(h2), geo_word);
    g_last_draw_was_dream = 1;
    return n;
}

int tools_draw_parse(const char *payload, DrawOp *ops, int max) {
    char buf[768];
    strncpy(buf, payload, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    char *w[256];
    int nw = 0;
    char *tok = strtok(buf, " ");
    while (tok && nw < 256) { w[nw++] = tok; tok = strtok(NULL, " "); }
    if (nw < 2) return 0;

    int scale = (!strcmp(w[0], "DRAW2") || !strcmp(w[0], "draw2")) ? 4 : 1;
    int n = 0, i = 1;
    while (i < nw && n < max) {
        const char *t = w[i];
        if (!strcmp(t, "bg") && i + 1 < nw) {
            expand_bg_ops(w[i + 1], ops, &n, max);
            i += 2;
            continue;
        }
        if (!strcmp(t, "c") && i + 1 < nw) {
            for (int pi = 0; DRAW_PAL[pi].name; pi++) {
                if (!strcmp(w[i + 1], DRAW_PAL[pi].name)) {
                    emit_op(ops, &n, max, DOP_COLOR,
                            DRAW_PAL[pi].r, DRAW_PAL[pi].g, DRAW_PAL[pi].b, 0, 0, 0);
                    break;
                }
            }
            i += 2;
            continue;
        }
        int op = -1, nargs = 0;
        if      (!strcmp(t, "clear"))  { op = DOP_CLEAR; nargs = 3; }
        else if (!strcmp(t, "grad"))   { op = DOP_GRAD;  nargs = 6; }
        else if (!strcmp(t, "color"))  { op = DOP_COLOR; nargs = 3; }
        else if (!strcmp(t, "line"))   { op = DOP_LINE;  nargs = 4; }
        else if (!strcmp(t, "box"))    { op = DOP_BOX;   nargs = 4; }
        else if (!strcmp(t, "frame"))  { op = DOP_FRAME; nargs = 4; }
        else if (!strcmp(t, "tri"))    { op = DOP_TRI;   nargs = 6; }
        else if (!strcmp(t, "disc"))   { op = DOP_DISC;  nargs = 3; }
        else if (!strcmp(t, "dot"))    { op = DOP_DOT;   nargs = 2; }
        if (op < 0) { i++; continue; }
        if (i + nargs >= nw) break;

        DrawOp *o = &ops[n];
        memset(o, 0, sizeof(*o));
        o->op = (uint8_t)op;
        int ok = 1;
        for (int k = 0; k < nargs; k++) {
            int v;
            if (!parse_int(w[i + 1 + k], &v)) { ok = 0; break; }
            if (op != DOP_CLEAR && op != DOP_COLOR && op != DOP_GRAD) v *= scale;
            o->v[k] = (int16_t)v;
        }
        if (!ok) { i++; continue; }

        switch (op) {
        case DOP_CLEAR: case DOP_COLOR:
            for (int k = 0; k < 3; k++) o->v[k] = (int16_t)clampi(o->v[k], 0, 255);
            break;
        case DOP_GRAD:
            for (int k = 0; k < 6; k++) o->v[k] = (int16_t)clampi(o->v[k], 0, 255);
            break;
        case DOP_LINE: case DOP_BOX: case DOP_FRAME:
            o->v[0] = (int16_t)clampi(o->v[0], 0, 320);
            o->v[1] = (int16_t)clampi(o->v[1], 0, 240);
            o->v[2] = (int16_t)clampi(o->v[2], 0, 320);
            o->v[3] = (int16_t)clampi(o->v[3], 0, 240);
            break;
        case DOP_TRI:
            o->v[0] = (int16_t)clampi(o->v[0], 0, 320);
            o->v[1] = (int16_t)clampi(o->v[1], 0, 240);
            o->v[2] = (int16_t)clampi(o->v[2], 0, 320);
            o->v[3] = (int16_t)clampi(o->v[3], 0, 240);
            o->v[4] = (int16_t)clampi(o->v[4], 0, 320);
            o->v[5] = (int16_t)clampi(o->v[5], 0, 240);
            break;
        case DOP_DISC:
            o->v[0] = (int16_t)clampi(o->v[0], 0, 320);
            o->v[1] = (int16_t)clampi(o->v[1], 0, 240);
            o->v[2] = (int16_t)clampi(o->v[2], 1, 140);
            break;
        case DOP_DOT:
            o->v[0] = (int16_t)clampi(o->v[0], 0, 319);
            o->v[1] = (int16_t)clampi(o->v[1], 0, 239);
            break;
        }
        n++;
        i += 1 + nargs;
    }
    return n;
}

int tools_draw_count(void) { return g_ndraw; }
const DrawOp *tools_draw_op(int i) {
    return (i >= 0 && i < g_ndraw) ? &g_draw_ops[i] : NULL;
}

/* ---------- PLAY_MUSIC v2 (multi-note melody parser) ---------- */

static int parse_note_hz(const char *tok) {
    /* Accepts "R" (rest -> 0), note names "C4".."C6" (with optional # or b),
     * or raw Hz integers (20..3000). Returns -1 if invalid. */
    if (!tok || !tok[0]) return -1;
    if ((tok[0] == 'R' || tok[0] == 'r') && tok[1] == 0) return 0;

    int hz = 0;
    if (tok[0] >= '0' && tok[0] <= '9' && parse_int(tok, &hz)) {
        if (hz >= 20 && hz <= 3000) return hz;
        return -1;
    }

    static const uint16_t C4_TO_B4[12] = {
        262, 277, 294, 311, 330, 349, 370, 392, 415, 440, 466, 494
    };
    char c = tok[0];
    if (c >= 'a' && c <= 'g') c -= 32;
    int semi = -1;
    switch (c) {
    case 'C': semi = 0; break;
    case 'D': semi = 2; break;
    case 'E': semi = 4; break;
    case 'F': semi = 5; break;
    case 'G': semi = 7; break;
    case 'A': semi = 9; break;
    case 'B': semi = 11; break;
    default: return -1;
    }
    int pos = 1;
    if (tok[pos] == '#') { semi++; pos++; }
    else if (tok[pos] == 'b') { semi--; pos++; }

    int oct = 4;
    if (tok[pos] >= '2' && tok[pos] <= '7') oct = tok[pos] - '0';
    else return -1;

    while (semi < 0) { semi += 12; oct--; }
    while (semi >= 12) { semi -= 12; oct++; }
    int freq = C4_TO_B4[semi];
    while (oct > 4) { freq <<= 1; oct--; }
    while (oct < 4) { freq >>= 1; oct++; }
    return freq;
}

static int parse_compose_style(const char *s) {
    char t[20];
    int j = 0;
    for (; s[j] && j < 19; j++) {
        char c = s[j];
        t[j] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    t[j] = 0;
    static const struct { const char *name; int style; } MAP[] = {
        {"happy", SND_STYLE_HAPPY}, {"cheerful", SND_STYLE_HAPPY}, {"upbeat", SND_STYLE_HAPPY},
        {"fanfare", SND_STYLE_FANFARE}, {"royal", SND_STYLE_FANFARE},
        {"victory", SND_STYLE_VICTORY}, {"win", SND_STYLE_VICTORY},
        {"boss", SND_STYLE_BOSS}, {"battle", SND_STYLE_BOSS}, {"rock", SND_STYLE_BOSS},
        {"lullaby", SND_STYLE_LULLABY}, {"sleep", SND_STYLE_LULLABY},
        {"chill", SND_STYLE_CHILL}, {"lofi", SND_STYLE_CHILL}, {"calm", SND_STYLE_CHILL},
        {"sad", SND_STYLE_SAD}, {"minor", SND_STYLE_SAD},
        {"spooky", SND_STYLE_SPOOKY}, {"creepy", SND_STYLE_SPOOKY},
        {"retro", SND_STYLE_RETRO}, {"arcade", SND_STYLE_RETRO}, {"8bit", SND_STYLE_RETRO},
        {"scifi", SND_STYLE_SCIFI}, {"space", SND_STYLE_SCIFI},
        {"adventure", SND_STYLE_ADVENTURE}, {"rpg", SND_STYLE_ADVENTURE},
        {"jazz", SND_STYLE_JAZZ}, {"blues", SND_STYLE_JAZZ},
        {NULL, 0}
    };
    for (int i = 0; MAP[i].name; i++) if (!strcmp(t, MAP[i].name)) return MAP[i].style;
    return -1;
}

static int parse_note_list_and_play(const char *args, int style) {
    char buf[256];
    strncpy(buf, args, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    char *w[48];
    int nw = 0;
    char *tok = strtok(buf, " ");
    while (tok && nw < 48) { w[nw++] = tok; tok = strtok(NULL, " "); }

    int i = 0;
    if (style == -2 && nw >= 1) {
        int st = parse_compose_style(w[0]);
        if (st >= 0) { style = st; i = 1; }
        else         { style = SND_STYLE_HAPPY; }
    }

    uint16_t freqs[SND_MAX_NOTES];
    uint16_t durs[SND_MAX_NOTES];
    int n = 0;
    for (; i < nw && n < SND_MAX_NOTES; ) {
        int hz = parse_note_hz(w[i]);
        if (hz < 0) { i++; continue; }
        int dur = 12;
        if (i + 1 < nw && w[i + 1][0] >= '0' && w[i + 1][0] <= '9') {
            parse_int(w[i + 1], &dur);
            i += 2;
        } else {
            i += 1;
        }
        if (dur < 2) dur = 2;
        if (dur > 180) dur = 180;
        freqs[n] = (uint16_t)hz;
        durs[n]  = (uint16_t)dur;
        n++;
    }
    if (n <= 0) return -1;
    if (style >= 0) sound_play_compose(style, freqs, durs, n);
    else            sound_play_seq(freqs, durs, n);
    return 0;
}

static int play_music_eval(const char *args) {
    return parse_note_list_and_play(args, -1);
}

static int compose_eval(const char *args) {
    return parse_note_list_and_play(args, -2);
}

/* ---------- DRAW 3.5 / 3.1.1 Parametric + 30K CD Vector Library (OBJECTS.BIN v1/v2) ---------- */

#define PSXO_MAGIC   0x4F585350u /* 'PSXO' */
#define PSXM_MAGIC   0x4D585350u /* 'PSXM' */
#define OBJ_SEC_SZ   2048u

static int      g_obj_ready     = 0;
static int      g_obj_lba       = -1;
static uint32_t g_obj_ver       = 1;
static uint32_t g_obj_n_objs    = 0;
static uint32_t g_obj_n_slots   = 0;
static uint32_t g_obj_slots_off = 0;
static uint32_t g_obj_dir_off   = 0;
static uint32_t g_obj_ops_off   = 0;

/* SOUND 3.5 CD Melody Library (MELODIES.BIN PSXM v1 — 0 B permanent RAM!) */
static int      g_mel_ready     = 0;
static int      g_mel_lba       = -1;
static uint32_t g_mel_n_motifs  = 0;
static uint32_t g_mel_n_slots   = 0;
static uint32_t g_mel_slots_off = 0;
static uint32_t g_mel_dir_off   = 0;
static uint32_t g_mel_data_off  = 0;

static uint32_t obj_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t obj_rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t obj_fnv1a(const char *s, uint32_t seed) {
    uint32_t h = seed;
    while (*s) {
        h ^= (uint8_t)*s++;
        h *= 0x01000193u;
    }
    return h;
}

static int cd_read_range_lba(int base_lba, uint32_t byte_off, uint8_t *dst, uint32_t len) {
    if (base_lba < 0 || len == 0) return -1;
    uint8_t secbuf[OBJ_SEC_SZ] __attribute__((aligned(4)));
    int32_t cached_sec = -1;
    uint32_t done = 0;
    while (done < len) {
        uint32_t cur = byte_off + done;
        int32_t sec = (int32_t)(cur / OBJ_SEC_SZ);
        uint32_t in_sec = cur % OBJ_SEC_SZ;
        if (sec != cached_sec) {
            CdlLOC loc;
            CdIntToPos(base_lba + sec, &loc);
            CdControlB(CdlSetloc, &loc, NULL);
            if (!CdRead(1, (uint32_t *)secbuf, CdlModeSpeed)) return -1;
            if (CdReadSync(0, NULL) < 0) return -1;
            cached_sec = sec;
        }
        uint32_t avail = OBJ_SEC_SZ - in_sec;
        uint32_t take = (len - done < avail) ? (len - done) : avail;
        memcpy(dst + done, secbuf + in_sec, take);
        done += take;
    }
    return 0;
}

static int obj_read_cd_range(uint32_t byte_off, uint8_t *dst, uint32_t len) {
    return cd_read_range_lba(g_obj_lba, byte_off, dst, len);
}

int tools_objects_init(void) {
    g_obj_ready = 0;
    g_obj_lba = -1;
    CdlFILE f;
    if (!CdSearchFile(&f, "OBJECTS.BIN")) return -1;
    if (f.size < 64) return -2;
    g_obj_lba = CdPosToInt(&f.pos);
    uint8_t hdr[32];
    if (obj_read_cd_range(0, hdr, 32) != 0) return -3;
    uint32_t ver = obj_rd32(hdr + 4);
    if (obj_rd32(hdr + 0) != PSXO_MAGIC || (ver != 1u && ver != 2u)) return -4;
    g_obj_ver       = ver;
    g_obj_n_objs    = obj_rd32(hdr + 8);
    g_obj_n_slots   = obj_rd32(hdr + 12);
    g_obj_slots_off = obj_rd32(hdr + 16);
    g_obj_dir_off   = obj_rd32(hdr + 20);
    g_obj_ops_off   = obj_rd32(hdr + 24);
    if (g_obj_n_objs == 0 || g_obj_n_slots == 0 || (g_obj_n_slots & (g_obj_n_slots - 1u)) != 0u)
        return -5;
    g_obj_ready = 1;
    return 0;
}

/* Phase 3C: Compact CD Conceptual Science Bank (SCIENCE.BIN PSXS v1 — 0 B permanent RAM!) */
#define PSXS_MAGIC 0x53585350u /* 'PSXS' */
static int      g_sci_ready  = 0;
static int      g_sci_lba    = -1;
static uint32_t g_sci_n_keys = 0;

int tools_science_init(void) {
    g_sci_ready = 0;
    g_sci_lba = -1;
    g_sci_n_keys = 0;
    CdlFILE f;
    if (!CdSearchFile(&f, "SCIENCE.BIN")) return -1;
    if (f.size < 56) return -2;
    g_sci_lba = CdPosToInt(&f.pos);
    uint8_t hdr[16];
    if (cd_read_range_lba(g_sci_lba, 0, hdr, 16) != 0) return -3;
    if (obj_rd32(hdr + 0) != PSXS_MAGIC || obj_rd32(hdr + 4) != 1u) return -4;
    g_sci_n_keys = obj_rd32(hdr + 8);
    if (g_sci_n_keys == 0 || g_sci_n_keys > 4096u) return -5;
    g_sci_ready = 1;
    return 0;
}

static int sci_tokenize(const char *src, char words[8][16]) {
    int nw = 0;
    const char *p = src;
    while (*p && nw < 8) {
        while (*p && !((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9'))) p++;
        if (!*p) break;
        int n = 0;
        while (*p && ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9'))) {
            char c = *p++;
            if (c >= 'A' && c <= 'Z') c += 32;
            if (n < 15) words[nw][n++] = c;
        }
        words[nw][n] = 0;
        if (n >= 2) nw++;
    }
    return nw;
}

static int is_generic_sci_word(const char *w) {
    static const char * const gw[] = {
        "survive", "feel", "change", "pull", "push", "stay", "look", "turn",
        "need", "help", "deep", "long", "high", "fast", "slow", "different",
        "water", "air", "light", "color", "heat", "cold", NULL
    };
    for (int i = 0; gw[i]; i++)
        if (strcmp(w, gw[i]) == 0) return 1;
    return 0;
}

static int science_lookup(const char *query, uint32_t seed, char *out, int outsz) {
    if (!g_sci_ready || !query || !query[0] || !out || outsz < 32) return -1;
    char qclean[40];
    clean_lower_copy(query, qclean, sizeof(qclean));
    char qw[8][16];
    int nqw = sci_tokenize(qclean, qw);
    if (nqw <= 0) return -1;

    uint32_t best_off = 0;
    uint16_t best_len = 0, best_nvar = 0;
    int best_score = 0;

    /* Stream 40-byte records in 1600-byte (40-record) chunks (0 static RAM!) */
    uint8_t chunk[1600];
    uint32_t idx = 0;
    while (idx < g_sci_n_keys) {
        uint32_t batch = g_sci_n_keys - idx;
        if (batch > 40u) batch = 40u;
        uint32_t off = 16u + idx * 40u;
        if (cd_read_range_lba(g_sci_lba, off, chunk, batch * 40u) != 0) break;
        for (uint32_t b = 0; b < batch; b++) {
            const uint8_t *r = chunk + b * 40u;
            char key[29];
            memcpy(key, r, 28);
            key[28] = 0;
            int sc = 0;
            if (strcmp(key, qclean) == 0) {
                sc = 1000;
            } else {
                char kw[8][16];
                int nkw = sci_tokenize(key, kw);
                int matched = 0;
                for (int i = 0; i < nqw; i++) {
                    int w_wt = is_generic_sci_word(qw[i]) ? 5 : 14;
                    size_t ql = strlen(qw[i]);
                    for (int j = 0; j < nkw; j++) {
                        size_t kl = strlen(kw[j]);
                        if (strcmp(qw[i], kw[j]) == 0 ||
                            (ql >= 4 && kl >= 4 && ((ql == kl + 1 && strncmp(qw[i], kw[j], kl) == 0 && qw[i][kl] == 's') ||
                                                    (kl == ql + 1 && strncmp(qw[i], kw[j], ql) == 0 && kw[j][ql] == 's')))) {
                            sc += w_wt;
                            matched++;
                            break;
                        } else if (ql >= 5 && kl >= 5 && strncmp(qw[i], kw[j], 5) == 0) {
                            sc += (w_wt * 2) / 3;
                            matched++;
                            break;
                        }
                    }
                }
                if (matched > 0) sc -= (nkw - matched);
            }
            if (sc > best_score) {
                best_score = sc;
                best_off  = obj_rd32(r + 28);
                best_len  = (uint16_t)(r[32] | ((uint16_t)r[33] << 8));
                best_nvar = (uint16_t)(r[34] | ((uint16_t)r[35] << 8));
                if (best_score >= 1000) break;
            }
        }
        if (best_score >= 1000) break;
        idx += batch;
    }

    if (best_score < 12 || best_len == 0 || best_nvar == 0 || best_len > 1920u) return -1;

    uint8_t vbuf[1924];
    if (cd_read_range_lba(g_sci_lba, best_off, vbuf, best_len) != 0) return -1;
    vbuf[best_len] = 0;

    uint32_t pick = seed % best_nvar;
    const char *p = (const char *)vbuf;
    const char *end = (const char *)vbuf + best_len;
    for (uint32_t v = 0; v < pick && p < end; v++) {
        while (p < end && *p) p++;
        if (p < end) p++;
    }
    if (p >= end || !*p) p = (const char *)vbuf;
    strncpy(out, p, (size_t)outsz - 1);
    out[outsz - 1] = 0;
    return 0;
}

int tools_melodies_init(void) {
    g_mel_ready = 0;
    g_mel_lba = -1;
    CdlFILE f;
    if (!CdSearchFile(&f, "MELODIES.BIN")) return -1;
    if (f.size < 64) return -2;
    g_mel_lba = CdPosToInt(&f.pos);
    uint8_t hdr[32];
    if (cd_read_range_lba(g_mel_lba, 0, hdr, 32) != 0) return -3;
    if (obj_rd32(hdr + 0) != PSXM_MAGIC || obj_rd32(hdr + 4) != 1u) return -4;
    g_mel_n_motifs  = obj_rd32(hdr + 8);
    g_mel_n_slots   = obj_rd32(hdr + 12);
    g_mel_slots_off = obj_rd32(hdr + 16);
    g_mel_dir_off   = obj_rd32(hdr + 20);
    g_mel_data_off  = obj_rd32(hdr + 24);
    if (g_mel_n_motifs == 0 || g_mel_n_slots == 0 || (g_mel_n_slots & (g_mel_n_slots - 1u)) != 0u)
        return -5;
    g_mel_ready = 1;
    return 0;
}

static uint16_t midi_to_hz(int midi) {
    if (midi <= 0) return 0;
    static const uint16_t C4_TO_B4[12] = {
        262, 277, 294, 311, 330, 349, 370, 392, 415, 440, 466, 494
    };
    int semi = midi % 12;
    int oct  = (midi / 12) - 1;
    int hz   = C4_TO_B4[semi];
    while (oct > 4) { hz <<= 1; oct--; }
    while (oct < 4) { hz >>= 1; oct++; }
    if (hz < 55) hz = 55;
    if (hz > 2400) hz = 2400;
    return (uint16_t)hz;
}

static int melody_play_by_tag(const char *tag_raw, uint32_t seed) {
    if (!g_mel_ready || !tag_raw || !tag_raw[0]) return -1;
    char key[32];
    int kn = 0;
    for (const char *p = tag_raw; *p && kn < 31; p++) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') c += 32;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')
            key[kn++] = c;
    }
    key[kn] = 0;
    if (kn == 0) return -1;

    uint32_t h1 = obj_fnv1a(key, 0x811C9DC5u);
    uint32_t h2 = obj_fnv1a(key, 0x9E3779B9u);
    if (h2 == 0) h2 = 1u;
    uint32_t mask = g_mel_n_slots - 1u;
    uint32_t idx = h1 & mask;

    uint8_t secbuf[OBJ_SEC_SZ] __attribute__((aligned(4)));
    int32_t cached_sec = -1;
    uint16_t base_mid = 0xFFFFu;
    uint8_t nvar = 1, sty_hint = 0;
    for (uint32_t probe = 0; probe < 64u; probe++) {
        uint32_t slot = (idx + probe) & mask;
        uint32_t byte_off = g_mel_slots_off + slot * 8u;
        int32_t sec = (int32_t)(byte_off / OBJ_SEC_SZ);
        if (sec != cached_sec) {
            CdlLOC loc;
            CdIntToPos(g_mel_lba + sec, &loc);
            CdControlB(CdlSetloc, &loc, NULL);
            if (!CdRead(1, (uint32_t *)secbuf, CdlModeSpeed)) return -1;
            if (CdReadSync(0, NULL) < 0) return -1;
            cached_sec = sec;
        }
        const uint8_t *sp = secbuf + (byte_off % OBJ_SEC_SZ);
        uint16_t mid = obj_rd16(sp + 4);
        if (mid == 0xFFFFu) return -1;
        if (obj_rd32(sp + 0) == h2) {
            base_mid = mid;
            nvar = sp[6] ? sp[6] : 1u;
            sty_hint = sp[7];
            break;
        }
    }
    if (base_mid == 0xFFFFu) return -1;

    uint32_t mid = (uint32_t)base_mid + (seed % (uint32_t)nvar);
    if (mid >= g_mel_n_motifs) mid = base_mid;
    uint8_t drec[8];
    if (cd_read_range_lba(g_mel_lba, g_mel_dir_off + mid * 8u, drec, 8) != 0) return -1;
    uint32_t rel_off = obj_rd32(drec + 0);
    uint8_t  n_notes = drec[4];
    uint8_t  bpm_d2  = drec[5] ? drec[5] : 60u;
    uint8_t  sty     = drec[6];
    if (n_notes < 4) return -1;
    if (n_notes > SND_MAX_NOTES) n_notes = SND_MAX_NOTES;

    uint8_t nb[SND_MAX_NOTES * 2];
    if (cd_read_range_lba(g_mel_lba, g_mel_data_off + rel_off, nb, (uint32_t)n_notes * 2u) != 0)
        return -1;

    uint16_t freqs[SND_MAX_NOTES];
    uint16_t durs[SND_MAX_NOTES];
    int tick_frames = 900 / (int)(bpm_d2 * 2); /* 16th-note frames @ 60fps */
    if (tick_frames < 3) tick_frames = 3;
    if (tick_frames > 14) tick_frames = 14;
    for (int i = 0; i < (int)n_notes; i++) {
        freqs[i] = midi_to_hz((int)nb[i * 2]);
        int d = (int)nb[i * 2 + 1] * tick_frames;
        if (d < 4) d = 4;
        if (d > 60) d = 60;
        durs[i] = (uint16_t)d;
    }
    int use_style = (sty_hint < 12) ? (int)sty_hint : (int)(sty < 12 ? sty : SND_STYLE_CHILL);
    sound_play_compose(use_style, freqs, durs, (int)n_notes);
    return 0;
}

/* 100% Procedural Generative 4-Channel SPU JAM (10 musical modes, infinite tracks!) */
static int jam_procedural_play(const char *args, uint32_t seed) {
    static const uint8_t SCALES[10][8] = {
        { 0, 2, 4, 5, 7, 9, 11, 12 }, /* Ionian (Major) */
        { 0, 2, 3, 5, 7, 9, 10, 12 }, /* Dorian */
        { 0, 1, 3, 5, 7, 8, 10, 12 }, /* Phrygian */
        { 0, 2, 4, 6, 7, 9, 11, 12 }, /* Lydian */
        { 0, 2, 4, 5, 7, 9, 10, 12 }, /* Mixolydian */
        { 0, 2, 3, 5, 7, 8, 10, 12 }, /* Aeolian (Natural Minor) */
        { 0, 2, 3, 5, 7, 8, 11, 12 }, /* Harmonic Minor */
        { 0, 2, 4, 7, 9, 12, 14, 16 },/* Major Pentatonic */
        { 0, 3, 5, 6, 7, 10, 12, 15 },/* Blues */
        { 0, 2, 4, 6, 8, 10, 12, 14 },/* Whole-Tone */
    };
    uint32_t st = seed ^ 0x9E3779B9u;
    if (args) {
        for (const char *p = args; *p; p++) { st ^= (uint8_t)*p; st *= 16777619u; }
    }
    dream_rng(&st);

    int mode  = (int)(dream_rng(&st) % 10u);
    int root  = 57 + (int)(dream_rng(&st) % 12u); /* A3..G#4 */
    int style = (int)(dream_rng(&st) % 12u);
    int base_dur = 6 + (int)(dream_rng(&st) % 7u); /* 6..12 frames */
    int n_notes = 16 + (int)(dream_rng(&st) % 13u); /* 16..28 notes */
    if (n_notes > SND_MAX_NOTES) n_notes = SND_MAX_NOTES;

    uint16_t freqs[SND_MAX_NOTES];
    uint16_t durs[SND_MAX_NOTES];
    int deg = (int)(dream_rng(&st) % 5u);
    for (int i = 0; i < n_notes; i++) {
        uint32_t r = dream_rng(&st);
        if (i == n_notes - 1) {
            deg = 0; /* resolve to tonic */
        } else if (i > 0) {
            int step = (int)(r % 5u) - 2; /* -2..+2 Markov contour */
            deg += step;
            if (deg < 0) deg = 1 + (int)((r >> 4) % 3u);
            if (deg > 7) deg = 5 - (int)((r >> 4) % 3u);
        }
        int is_rest = (i > 0 && i < n_notes - 1 && (r % 11u) == 0u);
        int oct_off = ((r >> 8) % 9u == 0u) ? 12 : 0;
        freqs[i] = is_rest ? 0 : midi_to_hz(root + SCALES[mode][deg] + oct_off);
        int dmul = (i == n_notes - 1) ? 2 : (((r >> 6) % 4u == 0u) ? 2 : 1);
        durs[i] = (uint16_t)(base_dur * dmul);
    }
    sound_play_compose(style, freqs, durs, n_notes);
    return 0;
}

static int find_draw_pal_idx(const char *w) {
    for (int i = 0; DRAW_PAL[i].name; i++) {
        if (!strcmp(DRAW_PAL[i].name, w)) return i;
    }
    return -1;
}

static int obj_lookup_alias(const char *raw, uint16_t *out_oid, uint8_t *out_def_col) {
    if (!g_obj_ready || !raw || !raw[0]) return -1;
    char key[48];
    int n = 0;
    for (const char *p = raw; *p && n < 47; p++) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') c += 32;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' || c == '-')
            key[n++] = c;
    }
    while (n > 0 && key[n - 1] == ' ') n--;
    key[n] = 0;
    if (n == 0) return -1;
    /* 3.1.2: Map "earth" directly to the actual planet Earth globe icons (not RPG "earth crack/spit"!) */
    if (!strcmp(key, "earth")) { strcpy(key, "globe"); n = 5; }

    uint32_t h1 = obj_fnv1a(key, 0x811C9DC5u);
    uint32_t h2 = obj_fnv1a(key, 0x9E3779B9u);
    if (h2 == 0) h2 = 1u;
    uint32_t mask = g_obj_n_slots - 1u;
    uint32_t idx = h1 & mask;

    uint8_t secbuf[OBJ_SEC_SZ] __attribute__((aligned(4)));
    int32_t cached_sec = -1;
    for (uint32_t probe = 0; probe < 64u; probe++) {
        uint32_t slot = (idx + probe) & mask;
        uint32_t byte_off = g_obj_slots_off + slot * 8u;
        int32_t sec = (int32_t)(byte_off / OBJ_SEC_SZ);
        if (sec != cached_sec) {
            CdlLOC loc;
            CdIntToPos(g_obj_lba + sec, &loc);
            CdControlB(CdlSetloc, &loc, NULL);
            if (!CdRead(1, (uint32_t *)secbuf, CdlModeSpeed)) return -1;
            if (CdReadSync(0, NULL) < 0) return -1;
            cached_sec = sec;
        }
        const uint8_t *sp = secbuf + (byte_off % OBJ_SEC_SZ);
        uint16_t oid = obj_rd16(sp + 4);
        if (oid == 0xFFFFu) return -1;
        if (obj_rd32(sp + 0) == h2) {
            if (g_obj_ver >= 2u) {
                uint32_t nvar = sp[6] ? (uint32_t)sp[6] : 1u;
                uint32_t pick = oid;
                if (nvar > 1u) {
                    /* 3.1.2 Quality-Tier Selection: filled vector illustrations
                     * (Parametric + OpenMoji + Twemoji + Game-Icons, flags & 4)
                     * are sorted first; prefer crisp filled art 85% of the time
                     * while keeping ALL 30,040 objects (incl. QuickDraw) live! */
                    uint32_t chk_n = nvar < 32u ? nvar : 32u;
                    uint8_t dchk[32 * 8];
                    uint32_t n_filled = 0;
                    if (obj_read_cd_range(g_obj_dir_off + (uint32_t)oid * 8u, dchk, chk_n * 8u) == 0) {
                        for (uint32_t k = 0; k < chk_n; k++) {
                            if (dchk[k * 8u + 7u] & 4u) n_filled++;
                            else break;
                        }
                    }
                    g_tools_seed = g_tools_seed * 1664525u + 1013904223u;
                    uint32_t r = g_tools_seed ^ h1;
                    if (n_filled > 0u && n_filled < nvar) {
                        int want_filled = (g_draw_style == 1) ? 1
                                        : (g_draw_style == 2) ? 0
                                        : (((r >> 8) % 100u) < 50u);
                        if (want_filled)
                            pick = (uint32_t)oid + (r % n_filled);
                        else
                            pick = (uint32_t)oid + n_filled + (r % (nvar - n_filled));
                    } else {
                        pick = (uint32_t)oid + (r % nvar);
                    }
                }
                if (pick >= g_obj_n_objs) pick = oid;
                *out_oid = (uint16_t)pick;
                *out_def_col = sp[7];
            } else {
                *out_oid = oid;
                *out_def_col = sp[6];
            }
            return 0;
        }
    }
    return -1;
}

static void obj_render_id(uint16_t oid, int col_idx, int cx, int gy, int scale_q4,
                          DrawOp *ops, int *n, int max) {
    if (!g_obj_ready || oid >= g_obj_n_objs) return;
    uint8_t drec[8];
    if (obj_read_cd_range(g_obj_dir_off + (uint32_t)oid * 8u, drec, 8) != 0) return;
    uint32_t rel_off = obj_rd32(drec + 0);
    uint16_t len     = obj_rd16(drec + 4);
    uint8_t  def_col = drec[6];
    uint8_t  flags   = drec[7];
    if (len == 0 || len > 384u) return;
    uint8_t bc[384];
    if (obj_read_cd_range(g_obj_ops_off + rel_off, bc, len) != 0) return;

    /* Per-seed composition variation (flip + subtle scale/position jitter so no two renders are identical!) */
    uint32_t jst = g_tools_seed ^ ((uint32_t)oid * 2654435761u);
    int flip_x = ((flags & 1u) && (dream_rng(&jst) & 1u)) ? -1 : 1;
    int jx     = (int)(dream_rng(&jst) % 19u) - 9;
    int jy     = (int)(dream_rng(&jst) % 11u) - 5;
    int jsc    = scale_q4 + (int)(dream_rng(&jst) % 5u) - 2;
    if (jsc < 8) jsc = 8;
    cx = clampi(cx + jx, 56, 264);
    gy = clampi(gy + jy, 150, 212);

    int has_user_col = (col_idx >= 0 && col_idx < 26);
    int pcol;
    if (has_user_col) {
        pcol = col_idx;
    } else if (!(flags & 4u)) {
        /* Uncolored QuickDraw line sketch: vary across crisp bright ink colors instead of always blue! */
        static const uint8_t sketch_cols[8] = { 1, 2, 3, 5, 7, 10, 12, 23 };
        pcol = (int)sketch_cols[dream_rng(&jst) & 7u];
    } else {
        pcol = (int)(def_col % 26);
    }
    dc_begin(ops, n, max);
    uint32_t i = 0;
    while (i < len && *n < max) {
        uint8_t op = bc[i++];
        if (op == 255) break;
        if (op == 0) {
            dc_col(DRAW_PAL[pcol].r, DRAW_PAL[pcol].g, DRAW_PAL[pcol].b);
        } else if (op == 3 && i < len) {
            int pi = bc[i++] % 26;
            dc_col(DRAW_PAL[pi].r, DRAW_PAL[pi].g, DRAW_PAL[pi].b);
        } else if (op == 4 && i + 2 < len) {
            int r = bc[i], g = bc[i + 1], b = bc[i + 2];
            i += 3;
            /* Distinctly tint multi-color SVGs toward user's requested color while keeping shading */
            if (has_user_col) {
                r = (r * 2 + DRAW_PAL[pcol].r * 3) / 5;
                g = (g * 2 + DRAW_PAL[pcol].g * 3) / 5;
                b = (b * 2 + DRAW_PAL[pcol].b * 3) / 5;
            }
            dc_col(r, g, b);
        } else if ((op == 16 || op == 17) && i + 3 < len) {
            int lx = (int)(int8_t)bc[i];
            int w  = ((int)bc[i + 2] * jsc) >> 3;
            int h  = ((int)bc[i + 3] * jsc) >> 3;
            if (w < 2) w = 2;
            if (h < 2) h = 2;
            int x = (flip_x > 0) ? (cx + ((lx * jsc) >> 3))
                                 : (cx - ((lx * jsc) >> 3) - w);
            int y = gy + (((int)(int8_t)bc[i + 1] * jsc) >> 3);
            i += 4;
            if (op == 16) dc_box(clampi(x, 0, 318), clampi(y, 0, 238), w, h);
            else          dc_frame(clampi(x, 0, 318), clampi(y, 0, 238), w, h);
        } else if (op == 18 && i + 3 < len) {
            int x1 = cx + ((flip_x * (int)(int8_t)bc[i] * jsc) >> 3);
            int y1 = gy + (((int)(int8_t)bc[i + 1] * jsc) >> 3);
            int x2 = cx + ((flip_x * (int)(int8_t)bc[i + 2] * jsc) >> 3);
            int y2 = gy + (((int)(int8_t)bc[i + 3] * jsc) >> 3);
            i += 4;
            dc_line(clampi(x1, 0, 319), clampi(y1, 0, 239),
                    clampi(x2, 0, 319), clampi(y2, 0, 239));
        } else if (op == 19 && i + 2 < len) {
            int ox = cx + ((flip_x * (int)(int8_t)bc[i] * jsc) >> 3);
            int oy = gy + (((int)(int8_t)bc[i + 1] * jsc) >> 3);
            int r  = ((int)bc[i + 2] * jsc) >> 3;
            if (r < 2) r = 2;
            i += 3;
            dc_disc(clampi(ox, 0, 319), clampi(oy, 0, 239), r);
        } else if (op == 20 && i + 1 < len) {
            int ox = cx + ((flip_x * (int)(int8_t)bc[i] * jsc) >> 3);
            int oy = gy + (((int)(int8_t)bc[i + 1] * jsc) >> 3);
            i += 2;
            dc_dot(clampi(ox, 0, 319), clampi(oy, 0, 239));
        } else if (op == 21 && i + 5 < len) {
            int x1 = cx + ((flip_x * (int)(int8_t)bc[i] * jsc) >> 3);
            int y1 = gy + (((int)(int8_t)bc[i + 1] * jsc) >> 3);
            int x2 = cx + ((flip_x * (int)(int8_t)bc[i + 2] * jsc) >> 3);
            int y2 = gy + (((int)(int8_t)bc[i + 3] * jsc) >> 3);
            int x3 = cx + ((flip_x * (int)(int8_t)bc[i + 4] * jsc) >> 3);
            int y3 = gy + (((int)(int8_t)bc[i + 5] * jsc) >> 3);
            i += 6;
            dc_tri(clampi(x1, 0, 319), clampi(y1, 0, 239),
                   clampi(x2, 0, 319), clampi(y2, 0, 239),
                   clampi(x3, 0, 319), clampi(y3, 0, 239));
        } else {
            break;
        }
    }
}

/* Parse DRAW 3.5: SCENE <bg> [<col1>] <obj1> [<col2> <obj2>] */
static int DC_NOINLINE tools_scene_parse(const char *args, DrawOp *ops, int max) {
    char buf[160];
    clean_lower_copy(args, buf, sizeof(buf));
    char *w[16];
    int nw = 0;
    char *tok = strtok(buf, " ");
    while (tok && nw < 16) { w[nw++] = tok; tok = strtok(NULL, " "); }
    if (nw == 0) return 0;

    int n = 0;
    int i = 0;
    /* First token may be a backdrop name; if "day" or omitted, vary pleasantly across scenic backdrops */
    static const char * const auto_bgs[6] = { "day", "sunset", "dawn", "meadow", "night", "beach" };
    int n_before = n;
    if (!strcmp(w[0], "day") && nw > 1) {
        expand_bg_ops(auto_bgs[(g_tools_seed >> 4) % 6u], ops, &n, max);
        i = 1;
    } else {
        expand_bg_ops(w[0], ops, &n, max);
        if (n > n_before) {
            i = 1;
        } else {
            expand_bg_ops(auto_bgs[(g_tools_seed >> 4) % 6u], ops, &n, max);
        }
    }

    uint16_t oids[2];
    int      cols[2];
    int      scales[2];
    int      nfound = 0;

    int cur_col = -1;
    int cur_sc  = 16;
    int cur_cnt = 1;
    while (i < nw && nfound < 2) {
        if (!strcmp(w[i], "and") || !strcmp(w[i], "with") || !strcmp(w[i], "a") || !strcmp(w[i], "an") || !strcmp(w[i], "the") ||
            !strcmp(w[i], "draw") || !strcmp(w[i], "paint") || !strcmp(w[i], "sketch") || !strcmp(w[i], "doodle") ||
            !strcmp(w[i], "outline") || !strcmp(w[i], "please") || !strcmp(w[i], "me") || !strcmp(w[i], "of") ||
            !strcmp(w[i], "in") || !strcmp(w[i], "on") || !strcmp(w[i], "at") || !strcmp(w[i], "picture") ||
            !strcmp(w[i], "filled") || !strcmp(w[i], "cartoon") || !strcmp(w[i], "colorful") || !strcmp(w[i], "solid") ||
            !strcmp(w[i], "line") || !strcmp(w[i], "art")) {
            i++;
            continue;
        }
        if (!strcmp(w[i], "two") || !strcmp(w[i], "2") || !strcmp(w[i], "pair") || !strcmp(w[i], "couple")) {
            cur_cnt = 2; i++; continue;
        }
        if (!strcmp(w[i], "big") || !strcmp(w[i], "giant") || !strcmp(w[i], "large")) {
            cur_sc = 19; i++; continue;
        }
        if (!strcmp(w[i], "small") || !strcmp(w[i], "tiny") || !strcmp(w[i], "mini")) {
            cur_sc = 11; i++; continue;
        }
        int ci = find_draw_pal_idx(w[i]);
        if (ci >= 0) {
            cur_col = ci; i++; continue;
        }
        /* Try 2-word alias first, then 1-word alias (plus simple plural strip for "two ducks") */
        uint16_t oid = 0;
        uint8_t  dcol = 16;
        int matched = 0;
        char matched_key[48];
        matched_key[0] = 0;
        if (i + 1 < nw) {
            char pair[48];
            snprintf(pair, sizeof(pair), "%s %s", w[i], w[i + 1]);
            if (obj_lookup_alias(pair, &oid, &dcol) == 0) {
                strncpy(matched_key, pair, sizeof(matched_key) - 1);
                i += 2;
                matched = 1;
            }
        }
        if (!matched) {
            if (obj_lookup_alias(w[i], &oid, &dcol) == 0) {
                strncpy(matched_key, w[i], sizeof(matched_key) - 1);
                i++;
                matched = 1;
            } else {
                int wl = (int)strlen(w[i]);
                if (wl > 3 && w[i][wl - 1] == 's') {
                    char sing[48];
                    strncpy(sing, w[i], (size_t)(wl - 1));
                    sing[wl - 1] = 0;
                    if (obj_lookup_alias(sing, &oid, &dcol) == 0) {
                        strncpy(matched_key, sing, sizeof(matched_key) - 1);
                        i++;
                        matched = 1;
                    }
                }
            }
        }
        if (matched) {
            oids[nfound] = oid;
            cols[nfound] = cur_col;
            scales[nfound] = cur_sc;
            nfound++;
            if (cur_cnt >= 2 && nfound < 2 && matched_key[0]) {
                uint16_t oid2 = oid;
                uint8_t  dcol2 = dcol;
                if (obj_lookup_alias(matched_key, &oid2, &dcol2) == 0) {
                    oids[nfound] = oid2;
                    cols[nfound] = cur_col;
                    scales[nfound] = cur_sc;
                    nfound++;
                }
            }
            cur_col = -1; cur_sc = 16; cur_cnt = 1;
        } else {
            i++;
        }
    }

    if (nfound == 0) {
        /* Graceful 100% procedural DREAM fallback when prompt describes an abstract/unlisted object */
        g_last_draw_was_dream = 1;
        return tools_dream_parse(args, ops, max);
    }

    /* Per-seed subtle atmospheric accents (stars/sparkles/clouds) so repeated prompts feel fresh */
    {
        uint32_t ast = g_tools_seed ^ obj_fnv1a(args, 0x9E3779B9u);
        dc_begin(ops, &n, max);
        dc_col(240, 245, 255);
        for (int k = 0; k < 3 && n < max - 28; k++) {
            dc_dot(18 + (int)(dream_rng(&ast) % 284u), 14 + (int)(dream_rng(&ast) % 72u));
        }
    }

    if (nfound == 1) {
        obj_render_id(oids[0], cols[0], 160, 186, scales[0], ops, &n, max);
    } else {
        int s0 = (scales[0] * 12) >> 4;
        int s1 = (scales[1] * 12) >> 4;
        obj_render_id(oids[0], cols[0], 92,  186, s0, ops, &n, max);
        obj_render_id(oids[1], cols[1], 228, 186, s1, ops, &n, max);
    }
    return n;
}

/* ---------- dispatch ---------- */

int tools_exec(const char *payload, char *out, int outsz) {
    char buf[768];
    strncpy(buf, payload, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    /* trim leading spaces */
    char *p0 = buf;
    while (*p0 == ' ') p0++;
    char *sp = strchr(p0, ' ');
    char name[20] = {0};
    const char *args = "";
    if (sp) {
        int nl = (int)(sp - p0);
        if (nl > 19) nl = 19;
        memcpy(name, p0, nl);
        args = sp + 1;
    } else {
        strncpy(name, p0, 19);
    }
    for (char *p = name; *p; p++)
        if (*p >= 'A' && *p <= 'Z') *p += 32;

    long v;
    if (!strcmp(name, "solve")) {
        if (solve_eval(args, out, outsz) == 0) return 0;
    } else if (!strcmp(name, "calc")) {
        if (calc_eval(args, &v) == 0) {
            snprintf(out, outsz, "%ld", v);
            return 0;
        }
    } else if (!strcmp(name, "convert")) {
        if (convert_eval(args, out, outsz) == 0) return 0;
    } else if (!strcmp(name, "define")) {
        if (define_eval(args, out, outsz) == 0) return 0;
        if (factbook_lookup(args, out, outsz) == 0) return 0;
    } else if (!strcmp(name, "science") || !strncmp(name, "science", 7)) {
        const char *sa = !strcmp(name, "science") ? args : (p0 + 7);
        if (science_lookup(sa, g_tools_seed, out, outsz) == 0) return 0;
        if (factbook_lookup(sa, out, outsz) == 0) return 0;
    } else if (!strcmp(name, "lookup")) {
        if (factbook_lookup(args, out, outsz) == 0) return 0;
        if (define_eval(args, out, outsz) == 0) return 0;
    } else if (!strcmp(name, "draw") || !strcmp(name, "draw2")) {
        g_last_draw_was_dream = 0;
        g_ndraw = tools_draw_parse(p0, g_draw_ops, DRAW_MAX_OPS);
        if (g_ndraw > 0) {
            snprintf(out, outsz, "done");
            return 0;
        }
    } else if (!strcmp(name, "scene")) {
        g_last_draw_was_dream = 0;
        g_ndraw = tools_scene_parse(args, g_draw_ops, DRAW_MAX_OPS);
        if (g_ndraw > 0) {
            snprintf(out, outsz, "done");
            return 0;
        }
    } else if (!strcmp(name, "dream")) {
        g_last_draw_was_dream = 1;
        g_ndraw = tools_dream_parse(args, g_draw_ops, DRAW_MAX_OPS);
        if (g_ndraw > 0) {
            snprintf(out, outsz, "done");
            return 0;
        }
    } else if (!strcmp(name, "play_music")) {
        if (play_music_eval(args) == 0) {
            snprintf(out, outsz, "done");
            return 0;
        }
    } else if (!strcmp(name, "melody")) {
        if (melody_play_by_tag(args, g_tools_seed) == 0 || jam_procedural_play(args, g_tools_seed) == 0) {
            snprintf(out, outsz, "done");
            return 0;
        }
    } else if (!strcmp(name, "jam")) {
        if (jam_procedural_play(args, g_tools_seed) == 0) {
            snprintf(out, outsz, "done");
            return 0;
        }
    } else if (!strcmp(name, "compose")) {
        /* Try real MELODIES.BIN variant first when args is a pure tag/mood, or parse note list */
        if (compose_eval(args) == 0 ||
            melody_play_by_tag(args, g_tools_seed) == 0 ||
            jam_procedural_play(args, g_tools_seed) == 0) {
            snprintf(out, outsz, "done");
            return 0;
        }
    } else if (!strcmp(name, "speak")) {
        snprintf(out, outsz, "unable");
        return 0;
    }
    snprintf(out, outsz, "unknown");
    return -1;
}
