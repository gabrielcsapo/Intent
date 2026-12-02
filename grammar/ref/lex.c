/* Memory, interning and the lexer. */
#include "ref.h"
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>

/* ---------- arena ---------- */
static __thread char *arena_p, *arena_end;

void *xalloc(size_t n) {
  n = (n + 15) & ~(size_t)15;
  if (arena_p + n > arena_end) {
    size_t sz = n > (1u << 20) ? n : (1u << 20);
    arena_p = calloc(1, sz);
    if (!arena_p) die("out of memory");
    arena_end = arena_p + sz;
  }
  void *r = arena_p;
  arena_p += n;
  return r;
}

char *xstrndup(const char *s, size_t n) {
  char *r = xalloc(n + 1);
  memcpy(r, s, n);
  r[n] = 0;
  return r;
}

void die(const char *fmt, ...) {
  va_list ap; va_start(ap, fmt);
  fprintf(stderr, "intent: ");
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  va_end(ap);
  exit(2);
}

/* ---------- interning (global, filled before threads start) ---------- */
#define NBUCKET 4096
typedef struct Str { struct Str *next; size_t n; char s[]; } Str;
static Str *buckets[NBUCKET];

const char *intern(const char *s, size_t n) {
  uint64_t h = 1469598103934665603ull;
  for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 1099511628211ull;
  Str **b = &buckets[h % NBUCKET];
  for (Str *e = *b; e; e = e->next)
    if (e->n == n && memcmp(e->s, s, n) == 0) return e->s;
  Str *e = malloc(sizeof(Str) + n + 1);
  e->n = n; memcpy(e->s, s, n); e->s[n] = 0;
  e->next = *b; *b = e;
  return e->s;
}
const char *in(const char *s) { return intern(s, strlen(s)); }

/* ---------- lexer ---------- */
static const char *keywords[] = {
  "and", "as", "case", "const", "do", "effect", "else", "end", "ensures", "example", "extern",
  "false", "fn", "fold", "for", "forall", "if", "in", "let", "match", "module", "not",
  "is", "law", "or", "requires", "decreases", "result", "test", "then", "true", "try", "type", "use", "uses", "with", NULL
};

static const char *syms[] = {   /* longest first */
  "..<", "..=", "==", "!=", "<=", ">=", "++", "->", "=>", "..",
  "+", "-", "*", "/", "%", "<", ">", "=", "(", ")", "[", "]", "{", "}", ",", ":", ".", "|", NULL
};

typedef struct { Tok *v; int n, cap; } TokVec;
static void push(TokVec *tv, Tok t) {
  if (tv->n == tv->cap) {
    tv->cap = tv->cap ? tv->cap * 2 : 256;
    tv->v = realloc(tv->v, sizeof(Tok) * tv->cap);
  }
  tv->v[tv->n++] = t;
}

Tok *lex(const char *src, const char *file, int *ntok, int line0) {
  TokVec tv = {0};
  int line = line0, col = 1;
  const char *p = src;
  while (*p) {
    char c = *p;
    if (c == '\n') {
      if (tv.n && tv.v[tv.n - 1].k != TK_NL) {
        Tok t = {TK_NL, in("\\n"), 0, line, col, (int)(p - src), (int)(p - src) + 1};
        push(&tv, t);
      }
      p++; line++; col = 1; continue;
    }
    if (c == ' ' || c == '\r') { p++; col++; continue; }
    if (c == '\t') error_at(line, col, "tabs are not allowed; indent with spaces");
    if (c == '-' && p[1] == '-') { while (*p && *p != '\n') p++; continue; }
    Tok t = {0};
    t.line = line; t.col = col; t.off = (int)(p - src);
    const char *start = p;
    if (isdigit((unsigned char)c)) {
      int64_t v = 0; int hex = 0;
      if (c == '0' && (p[1] == 'x' || p[1] == 'X')) { hex = 1; p += 2; }
      while (isxdigit((unsigned char)*p) || *p == '_') {
        if (*p != '_') {
          int d;
          if (!hex && !isdigit((unsigned char)*p)) break;
          d = isdigit((unsigned char)*p) ? *p - '0' : (tolower(*p) - 'a' + 10);
          if (__builtin_mul_overflow(v, hex ? 16 : 10, &v) || __builtin_add_overflow(v, d, &v))
            error_at(line, col, "integer literal does not fit in 64 bits");
        }
        p++;
      }
      if (isalpha((unsigned char)*p)) error_at(line, col, "a number can't run into letters: '%.*s'", (int)(p - start + 1), start);
      t.k = TK_INT; t.i = v; t.s = intern(start, p - start);
    } else if (isalpha((unsigned char)c) || c == '_') {
      while (isalnum((unsigned char)*p) || *p == '_') p++;
      t.s = intern(start, p - start);
      t.k = isupper((unsigned char)c) ? TK_UID : TK_LID;
      for (int i = 0; keywords[i]; i++) if (t.s == in(keywords[i])) t.k = TK_KW;
      if (t.k == TK_LID) {
        int upper = 0;
        for (const char *q = start; q < p; q++) if (isupper((unsigned char)*q)) upper = 1;
        if (upper) {
          char fix[256]; size_t fl = 0;
          for (const char *q = start; q < p && fl < 250; q++) {
            if (isupper((unsigned char)*q)) { if (fl) fix[fl++] = '_'; fix[fl++] = (char)tolower(*q); }
            else fix[fl++] = *q;
          }
          fix[fl] = 0;
          error_at(line, col, "values and functions are lower_snake_case: write '%s' for '%s'", fix, t.s);
        }
        if (start[0] == '_' && p - start > 1) error_at(line, col, "names start with a letter; '_' alone is the wildcard");
        if (p - start > 1 && p[-1] == '_') error_at(line, col, "a name can't end with '_'");
      } else if (t.k == TK_UID) {
        int under = 0;
        for (const char *q = start; q < p; q++) if (*q == '_') under = 1;
        if (under) {
          char fix[256]; size_t fl = 0; int up = 1;
          for (const char *q = start; q < p && fl < 250; q++) {
            if (*q == '_') { up = 1; continue; }
            fix[fl++] = up ? (char)toupper(*q) : *q; up = 0;
          }
          fix[fl] = 0;
          error_at(line, col, "types and constructors are UpperCamelCase: write '%s' for '%s'", fix, t.s);
        }
      }
    } else if (c == '"') {
      p++;
      while (*p && *p != '"') {
        if (*p == '\n') error_at(line, col, "text literal runs past the end of the line; write \\n for a line break");
        if (*p == '\\' && p[1]) { p += 2; continue; }
        if (*p == '{') {
          /* An interpolation hole may hold text literals of its own (without holes). */
          p++;
          while (*p && *p != '}' && *p != '\n') {
            if (*p == '"') {
              p++;
              while (*p && *p != '"' && *p != '\n') {
                if (*p == '{') error_at(line, col, "text inside an interpolation hole can't have holes of its own; give it a name with let first");
                if (*p == '\\' && p[1]) p++;
                p++;
              }
              if (*p != '"') break;
            }
            p++;
          }
          if (*p != '}') break;
        }
        p++;
      }
      if (!*p) error_at(line, col, "unterminated text literal");
      t.k = TK_TEXT; t.s = intern(start + 1, p - start - 1);
      p++;
    } else {
      int found = 0;
      for (int i = 0; syms[i]; i++) {
        size_t l = strlen(syms[i]);
        if (strncmp(p, syms[i], l) == 0) { t.k = TK_SYM; t.s = in(syms[i]); p += l; found = 1; break; }
      }
      if (!found) {
        if ((unsigned char)c >= 0x80) error_at(line, col, "a non-ASCII character outside text; names and symbols are ASCII");
        else error_at(line, col, "unexpected character '%c'", c);
        while (*p && *p != '\n') p++; /* one error per line */
        continue;
      }
    }
    t.end = (int)(p - src);
    col += (int)(p - start);
    push(&tv, t);
  }
  Tok nl = {TK_NL, in("\\n"), 0, line, col, (int)(p - src), (int)(p - src)};
  if (tv.n && tv.v[tv.n - 1].k != TK_NL) push(&tv, nl);
  Tok eof = {TK_EOF, in("end of file"), 0, line, col, (int)(p - src), (int)(p - src)};
  push(&tv, eof);
  (void)file;
  *ntok = tv.n;
  return tv.v;
}
