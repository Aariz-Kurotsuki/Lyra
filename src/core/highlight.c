#include "core/highlight.h"

#include "core/extension.h"

#include <ctype.h>
#include <string.h>

static const char *const kw_c[] = {
    "auto", "break", "case", "const", "continue", "default", "do", "else",
    "enum", "extern", "for", "goto", "if", "inline", "register", "restrict",
    "return", "sizeof", "static", "struct", "switch", "typedef", "union",
    "volatile", "while", "_Alignas", "_Alignof", "_Atomic", "_Bool",
    "_Complex", "_Generic", "_Imaginary", "_Noreturn", "_Static_assert",
    "_Thread_local", "NULL", "true", "false", NULL};

static const char *const ty_c[] = {
    "char", "double", "float", "int", "long", "short", "signed", "unsigned",
    "void", "size_t", "ssize_t", "int8_t", "int16_t", "int32_t", "int64_t",
    "uint8_t", "uint16_t", "uint32_t", "uint64_t", "bool", "FILE", NULL};

static const char *const kw_js[] = {
    "async", "await", "break", "case", "catch", "class", "const", "continue",
    "debugger", "default", "delete", "do", "else", "export", "extends",
    "finally", "for", "function", "if", "import", "in", "instanceof", "let",
    "new", "of", "return", "super", "switch", "this", "throw", "try",
    "typeof", "var", "void", "while", "with", "yield", "true", "false", "null",
    "undefined", NULL};

static const char *const ty_js[] = {
    "Array", "Boolean", "Date", "Error", "JSON", "Map", "Math", "Number",
    "Object", "Promise", "RegExp", "Set", "String", "Symbol", "console",
    "document", "window", NULL};

static const char *const kw_py[] = {
    "and", "as", "assert", "async", "await", "break", "class", "continue",
    "def", "del", "elif", "else", "except", "finally", "for", "from",
    "global", "if", "import", "in", "is", "lambda", "nonlocal", "not", "or",
    "pass", "raise", "return", "try", "while", "with", "yield", "None",
    "True", "False", "match", "case", NULL};

static const char *const ty_py[] = {
    "bool", "bytes", "dict", "float", "int", "list", "object", "set", "str",
    "tuple", "print", "len", "range", "open", "enumerate", "zip", "super",
    "Exception", "ValueError", "TypeError", "self", NULL};

static const char *const kw_sh[] = {
    "if", "then", "else", "elif", "fi", "for", "while", "until", "do",
    "done", "case", "esac", "in", "function", "return", "local", "export",
    "readonly", "break", "continue", "exit", "set", "unset", "shift", "trap",
    "time", "source", NULL};

static const char *const ty_sh[] = {
    "echo", "printf", "read", "cd", "pwd", "test", "true", "false", "command",
    "type", "eval", "exec", "alias", "mkdir", "rm", "cp", "mv", "grep", "sed",
    "awk", "cat", "ls", NULL};

typedef struct {
    const char *s;
    size_t len;
    AteSpan *out;
    size_t cap;
    size_t count;
} Sink;

static void emit(Sink *s, size_t start, size_t end, AteTokKind kind) {
    if (!s->out || s->count >= s->cap || end <= start) return;
    s->out[s->count].start = start;
    s->out[s->count].end = end;
    s->out[s->count].kind = kind;
    s->count++;
}

static bool is_alpha(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool is_digit(unsigned char c) { return c >= '0' && c <= '9'; }

static bool is_word(unsigned char c) { return is_alpha(c) || is_digit(c); }

static bool is_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

static size_t word_end(const char *s, size_t len, size_t i) {
    while (i < len && is_word((unsigned char)s[i])) i++;
    return i;
}

static bool in_list(const char *s, size_t n, const char *const *list) {
    for (; list && *list; list++) {
        size_t l = strlen(*list);
        if (l == n && memcmp(s, *list, n) == 0) return true;
    }
    return false;
}

static size_t scan_quoted(const char *s, size_t len, size_t i, char quote,
                          bool backtick) {
    i++;
    while (i < len) {
        if (s[i] == '\\' && !backtick) {
            i += (i + 1 < len) ? 2 : 1;
            continue;
        }
        if (s[i] == quote) return i + 1;
        i++;
    }
    return len;
}

static size_t scan_number(const char *s, size_t len, size_t i) {
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (is_word(c) || c == '.' || c == '\'') {
            i++;
            continue;
        }
        if ((c == '+' || c == '-') && i > 0 &&
            (s[i - 1] == 'e' || s[i - 1] == 'E' || s[i - 1] == 'p' ||
             s[i - 1] == 'P'))
            i++;
        else
            break;
    }
    return i;
}

static void scan_clike(Sink *s, bool js, int *state) {
    const char *line = s->s;
    size_t len = s->len;
    size_t i = 0;
    if (*state == 1) {
        size_t j = 0;
        while (j + 1 < len && !(line[j] == '*' && line[j + 1] == '/')) j++;
        if (j + 1 < len) {
            emit(s, 0, j + 2, ATE_TOK_COMMENT);
            *state = 0;
            i = j + 2;
        } else {
            emit(s, 0, len, ATE_TOK_COMMENT);
            return;
        }
    } else {
        size_t lead = 0;
        while (lead < len && is_space((unsigned char)line[lead])) lead++;
        if (!js && lead < len && line[lead] == '#') {
            emit(s, lead, len, ATE_TOK_PREPROC);
            return;
        }
    }
    while (i < len) {
        unsigned char c = (unsigned char)line[i];
        if (is_space(c)) {
            i++;
            continue;
        }
        if (c == '/' && i + 1 < len && line[i + 1] == '/' && !js) {
            emit(s, i, len, ATE_TOK_COMMENT);
            break;
        }
        if (c == '/' && i + 1 < len && line[i + 1] == '*') {
            size_t j = i + 2;
            while (j + 1 < len && !(line[j] == '*' && line[j + 1] == '/'))
                j++;
            if (j + 1 < len) {
                emit(s, i, j + 2, ATE_TOK_COMMENT);
                i = j + 2;
            } else {
                emit(s, i, len, ATE_TOK_COMMENT);
                *state = 1;
                break;
            }
            continue;
        }
        if (c == '"' || c == '\'' || (js && c == '`')) {
            size_t e = scan_quoted(line, len, i, (char)c, js && c == '`');
            emit(s, i, e, ATE_TOK_STRING);
            i = e;
            continue;
        }
        if (is_digit(c)) {
            size_t e = scan_number(line, len, i);
            emit(s, i, e, ATE_TOK_NUMBER);
            i = e;
            continue;
        }
        if (is_alpha(c)) {
            size_t e = word_end(line, len, i);
            bool kw = in_list(line + i, e - i, js ? kw_js : kw_c);
            bool ty = in_list(line + i, e - i, js ? ty_js : ty_c);
            if (kw)
                emit(s, i, e, ATE_TOK_KEYWORD);
            else if (ty)
                emit(s, i, e, ATE_TOK_TYPE);
            i = e;
            continue;
        }
        if (c == '{' || c == '}' || c == '(' || c == ')' || c == '[' ||
            c == ']' || c == ';' || c == ',' || c == ':' || c == '.') {
            emit(s, i, i + 1, ATE_TOK_PUNCT);
        }
        i++;
    }
}

static void scan_python(Sink *s, int *state) {
    const char *line = s->s;
    size_t len = s->len;
    size_t i = 0;
    if (*state == 2 || *state == 3) {
        const char *tri = (*state == 2) ? "\"\"\"" : "'''";
        size_t found = len;
        for (size_t k = 0; k + 3 <= len; k++) {
            if (memcmp(line + k, tri, 3) == 0) {
                found = k;
                break;
            }
        }
        if (found == len) {
            emit(s, 0, len, ATE_TOK_STRING);
            return;
        }
        emit(s, 0, found + 3, ATE_TOK_STRING);
        *state = 0;
        i = found + 3;
    }
    while (i < len) {
        unsigned char c = (unsigned char)line[i];
        if (is_space(c)) {
            i++;
            continue;
        }
        if (c == '#') {
            emit(s, i, len, ATE_TOK_COMMENT);
            break;
        }
        if ((c == '"' || c == '\'') && i + 2 < len && line[i + 1] == (char)c &&
            line[i + 2] == (char)c) {
            const char *tri = (c == '"') ? "\"\"\"" : "'''";
            size_t found = len;
            for (size_t k = i + 3; k + 3 <= len; k++) {
                if (memcmp(line + k, tri, 3) == 0) {
                    found = k;
                    break;
                }
            }
            if (found == len) {
                emit(s, i, len, ATE_TOK_STRING);
                *state = (c == '"') ? 2 : 3;
                break;
            }
            emit(s, i, found + 3, ATE_TOK_STRING);
            i = found + 3;
            continue;
        }
        if (c == '"' || c == '\'') {
            size_t e = scan_quoted(line, len, i, (char)c, false);
            emit(s, i, e, ATE_TOK_STRING);
            i = e;
            continue;
        }
        if (c == '@' && i + 1 < len && is_alpha((unsigned char)line[i + 1])) {
            size_t e = word_end(line, len, i + 1);
            emit(s, i, e, ATE_TOK_PREPROC);
            i = e;
            continue;
        }
        if (is_digit(c)) {
            size_t e = scan_number(line, len, i);
            emit(s, i, e, ATE_TOK_NUMBER);
            i = e;
            continue;
        }
        if (is_alpha(c)) {
            size_t e = word_end(line, len, i);
            if (in_list(line + i, e - i, kw_py))
                emit(s, i, e, ATE_TOK_KEYWORD);
            else if (in_list(line + i, e - i, ty_py))
                emit(s, i, e, ATE_TOK_TYPE);
            i = e;
            continue;
        }
        if (c == '(' || c == ')' || c == '[' || c == ']' || c == '{' ||
            c == '}' || c == ',' || c == ':' || c == '=' || c == '.')
            emit(s, i, i + 1, ATE_TOK_PUNCT);
        i++;
    }
}

static void scan_json(Sink *s) {
    const char *line = s->s;
    size_t len = s->len;
    size_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)line[i];
        if (is_space(c)) {
            i++;
            continue;
        }
        if (c == '"') {
            size_t e = scan_quoted(line, len, i, '"', false);
            emit(s, i, e, ATE_TOK_STRING);
            i = e;
            continue;
        }
        if (is_digit(c) || (c == '-' && i + 1 < len && is_digit((unsigned char)line[i + 1]))) {
            size_t e = scan_number(line, len, i);
            emit(s, i, e, ATE_TOK_NUMBER);
            i = e;
            continue;
        }
        if (is_alpha(c)) {
            size_t e = word_end(line, len, i);
            if (in_list(line + i, e - i, kw_js))
                emit(s, i, e, ATE_TOK_KEYWORD);
            i = e;
            continue;
        }
        if (c == '{' || c == '}' || c == '[' || c == ']' || c == ':' || c == ',')
            emit(s, i, i + 1, ATE_TOK_PUNCT);
        i++;
    }
}

static void scan_sh(Sink *s) {
    const char *line = s->s;
    size_t len = s->len;
    size_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)line[i];
        if (is_space(c)) {
            i++;
            continue;
        }
        if (c == '#') {
            emit(s, i, len, ATE_TOK_COMMENT);
            break;
        }
        if (c == '"' || c == '\'') {
            size_t e = scan_quoted(line, len, i, (char)c, false);
            emit(s, i, e, ATE_TOK_STRING);
            i = e;
            continue;
        }
        if (c == '$') {
            size_t e = i + 1;
            if (e < len && line[e] == '{') {
                e++;
                while (e < len && line[e] != '}') e++;
                if (e < len) e++;
            } else {
                while (e < len && is_word((unsigned char)line[e])) e++;
                if (e == i + 1 && e < len) e++;
            }
            emit(s, i, e, ATE_TOK_PREPROC);
            i = e;
            continue;
        }
        if (is_digit(c)) {
            size_t e = scan_number(line, len, i);
            emit(s, i, e, ATE_TOK_NUMBER);
            i = e;
            continue;
        }
        if (is_alpha(c)) {
            size_t e = word_end(line, len, i);
            if (in_list(line + i, e - i, kw_sh))
                emit(s, i, e, ATE_TOK_KEYWORD);
            else if (in_list(line + i, e - i, ty_sh))
                emit(s, i, e, ATE_TOK_TYPE);
            i = e;
            continue;
        }
        if (c == '|' || c == '&' || c == ';' || c == '(' || c == ')')
            emit(s, i, i + 1, ATE_TOK_PUNCT);
        i++;
    }
}

static void scan_markdown(Sink *s) {
    const char *line = s->s;
    size_t len = s->len;
    size_t i = 0;
    while (i < len && is_space((unsigned char)line[i])) i++;
    if (i < len && line[i] == '#') {
        emit(s, i, len, ATE_TOK_HEADER);
        return;
    }
    if (i < len && line[i] == '>') {
        emit(s, i, len, ATE_TOK_COMMENT);
        return;
    }
    i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)line[i];
        if (c == '`') {
            size_t j = i + 1;
            while (j < len && line[j] != '`') j++;
            if (j < len) {
                emit(s, i, j + 1, ATE_TOK_STRING);
                i = j + 1;
            } else {
                emit(s, i, len, ATE_TOK_STRING);
                break;
            }
            continue;
        }
        if (c == '[') {
            size_t close = i + 1;
            while (close < len && line[close] != ']') close++;
            if (close + 1 < len && line[close + 1] == '(') {
                size_t end = close + 2;
                while (end < len && line[end] != ')') end++;
                if (end < len) {
                    emit(s, i, end + 1, ATE_TOK_LINK);
                    i = end + 1;
                    continue;
                }
            }
        }
        if (c == '*' && i + 1 < len && line[i + 1] == '*') {
            size_t j = i + 2;
            while (j + 1 < len && !(line[j] == '*' && line[j + 1] == '*')) j++;
            if (j + 1 < len) {
                emit(s, i, j + 2, ATE_TOK_KEYWORD);
                i = j + 2;
                continue;
            }
        }
        if ((c == '-' || c == '*' || c == '+') &&
            (i == 0 || is_space((unsigned char)line[i - 1])) &&
            i + 1 < len && is_space((unsigned char)line[i + 1]))
            emit(s, i, i + 1, ATE_TOK_PUNCT);
        i++;
    }
}

static bool list_has_exact(const char *list, const char *s) {
    if (!list || !s || !s[0]) return false;
    size_t sl = strlen(s);
    const char *p = list;
    while (*p) {
        while (*p && (is_space((unsigned char)*p) || *p == ',')) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && !is_space((unsigned char)*p) && *p != ',') p++;
        size_t n = (size_t)(p - start);
        if (n == sl && memcmp(start, s, n) == 0) return true;
    }
    return false;
}

static bool custom_matches(const AteExtension *e, const char *base,
                           const char *ext) {
    if (!e || e->kind != ATE_EXT_LANGUAGE) return false;
    if (list_has_exact(e->filenames, base)) return true;
    if (ext && ext[0] && ate_ext_has_token(e->extensions, ext)) return true;
    return false;
}

static const AteExtension *custom_from_lang(AteLang lang) {
    if (lang < ATE_LANG_CUSTOM_BASE) return NULL;
    size_t idx = (size_t)(lang - ATE_LANG_CUSTOM_BASE);
    const AteExtension *e = ate_ext_at(ate_ext_global(), idx);
    if (!e || e->kind != ATE_EXT_LANGUAGE) return NULL;
    return e;
}

const AteExtension *ate_lang_extension(AteLang lang) {
    return custom_from_lang(lang);
}

AteLang ate_lang_from_path(const char *path) {
    if (!path) return ATE_LANG_PLAIN;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    char ext[16];
    ext[0] = '\0';
    if (dot && dot[1]) {
        size_t n = strlen(dot + 1);
        if (n < sizeof ext) {
            for (size_t i = 0; i < n; i++) {
                char c = dot[1 + i];
                if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
                ext[i] = c;
            }
            ext[n] = '\0';
        }
    }
    const AteExtensionRegistry *reg = ate_ext_global();
    for (size_t i = 0; reg && i < reg->count; i++) {
        if (custom_matches(&reg->items[i], base, ext))
            return (AteLang)(ATE_LANG_CUSTOM_BASE + (int)i);
    }
    if (!ext[0]) return ATE_LANG_PLAIN;
    if (!strcmp(ext, "c") || !strcmp(ext, "h") || !strcmp(ext, "cc") ||
        !strcmp(ext, "cpp") || !strcmp(ext, "hpp"))
        return ATE_LANG_C;
    if (!strcmp(ext, "py")) return ATE_LANG_PYTHON;
    if (!strcmp(ext, "js") || !strcmp(ext, "mjs") || !strcmp(ext, "cjs") ||
        !strcmp(ext, "ts") || !strcmp(ext, "jsx"))
        return ATE_LANG_JS;
    if (!strcmp(ext, "json")) return ATE_LANG_JSON;
    if (!strcmp(ext, "md") || !strcmp(ext, "markdown")) return ATE_LANG_MARKDOWN;
    if (!strcmp(ext, "sh") || !strcmp(ext, "bash") || !strcmp(ext, "zsh"))
        return ATE_LANG_SH;
    return ATE_LANG_PLAIN;
}

const char *ate_lang_name(AteLang lang) {
    if (lang >= ATE_LANG_CUSTOM_BASE) {
        const AteExtension *e = custom_from_lang(lang);
        return (e && e->name && e->name[0]) ? e->name : "Plain";
    }
    switch (lang) {
    case ATE_LANG_C: return "C";
    case ATE_LANG_PYTHON: return "Python";
    case ATE_LANG_JS: return "JavaScript";
    case ATE_LANG_JSON: return "JSON";
    case ATE_LANG_MARKDOWN: return "Markdown";
    case ATE_LANG_SH: return "Shell";
    default: return "Plain";
    }
}

const char *ate_lang_line_comment(AteLang lang) {
    if (lang >= ATE_LANG_CUSTOM_BASE) {
        const AteExtension *e = custom_from_lang(lang);
        return (e && e->line_comment && e->line_comment[0]) ? e->line_comment
                                                            : NULL;
    }
    switch (lang) {
    case ATE_LANG_C:
    case ATE_LANG_JS:
    case ATE_LANG_JSON:
        return "//";
    case ATE_LANG_PYTHON:
    case ATE_LANG_SH:
        return "#";
    case ATE_LANG_MARKDOWN:
        return "<!--";
    default:
        return NULL;
    }
}

static bool tok_at(const char *line, size_t len, size_t i, const char *tok) {
    if (!tok || !tok[0]) return false;
    size_t n = strlen(tok);
    return i + n <= len && memcmp(line + i, tok, n) == 0;
}

static size_t tok_find(const char *line, size_t len, size_t from,
                       const char *tok) {
    if (!tok || !tok[0]) return len;
    size_t n = strlen(tok);
    for (size_t k = from; k + n <= len; k++) {
        if (memcmp(line + k, tok, n) == 0) return k;
    }
    return len;
}

static bool token_has(const char *list, const char *s, size_t n) {
    if (!list || n == 0) return false;
    const char *p = list;
    while (*p) {
        while (*p && (*p == ' ' || *p == '\t' || *p == ',')) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ' ' && *p != '\t' && *p != ',') p++;
        size_t l = (size_t)(p - start);
        if (l == n && memcmp(start, s, n) == 0) return true;
    }
    return false;
}

static void scan_custom(Sink *s, const AteExtension *e, int *state) {
    const char *line = s->s;
    size_t len = s->len;
    const char *lcomment = e->line_comment;
    const char *bstart = e->block_start;
    const char *bend = e->block_end;
    bool has_block = bstart && bstart[0] && bend && bend[0];
    const char *quotes = (e->quotes && e->quotes[0]) ? e->quotes : "\"'";
    size_t i = 0;
    if (*state == 1 && has_block) {
        size_t found = tok_find(line, len, 0, bend);
        if (found == len) {
            emit(s, 0, len, ATE_TOK_COMMENT);
            return;
        }
        emit(s, 0, found + strlen(bend), ATE_TOK_COMMENT);
        *state = 0;
        i = found + strlen(bend);
    } else if (*state == 1) {
        *state = 0;
    }
    while (i < len) {
        unsigned char c = (unsigned char)line[i];
        if (is_space(c)) {
            i++;
            continue;
        }
        /* Check the block opener first so a longer delimiter such as /// is
         * not swallowed by a shorter line-comment prefix such as //. */
        if (has_block && tok_at(line, len, i, bstart)) {
            size_t from = i + strlen(bstart);
            size_t found = tok_find(line, len, from, bend);
            if (found == len) {
                emit(s, i, len, ATE_TOK_COMMENT);
                *state = 1;
                break;
            }
            emit(s, i, found + strlen(bend), ATE_TOK_COMMENT);
            i = found + strlen(bend);
            continue;
        }
        if (lcomment && lcomment[0] && tok_at(line, len, i, lcomment)) {
            emit(s, i, len, ATE_TOK_COMMENT);
            break;
        }
        if (c && strchr(quotes, (int)c)) {
            size_t end = scan_quoted(line, len, i, (char)c, c == '`');
            emit(s, i, end, ATE_TOK_STRING);
            i = end;
            continue;
        }
        if (is_digit(c)) {
            size_t end = scan_number(line, len, i);
            emit(s, i, end, ATE_TOK_NUMBER);
            i = end;
            continue;
        }
        if (is_alpha(c)) {
            size_t end = word_end(line, len, i);
            if (token_has(e->keywords, line + i, end - i))
                emit(s, i, end, ATE_TOK_KEYWORD);
            else if (token_has(e->types, line + i, end - i))
                emit(s, i, end, ATE_TOK_TYPE);
            i = end;
            continue;
        }
        if (c == '{' || c == '}' || c == '(' || c == ')' || c == '[' ||
            c == ']' || c == ';' || c == ',' || c == ':' || c == '.') {
            emit(s, i, i + 1, ATE_TOK_PUNCT);
        }
        i++;
    }
}

size_t ate_highlight_line(AteLang lang, const char *line, size_t len,
                          AteSpan *out, size_t cap, int *in_state) {
    int dummy = 0;
    if (!in_state) in_state = &dummy;
    Sink s = {line ? line : "", len, out, cap, 0};
    if (!line) return 0;
    if (lang >= ATE_LANG_CUSTOM_BASE) {
        const AteExtension *e = custom_from_lang(lang);
        if (e) scan_custom(&s, e, in_state);
        return s.count;
    }
    switch (lang) {
    case ATE_LANG_C:
        scan_clike(&s, false, in_state);
        break;
    case ATE_LANG_JS:
        scan_clike(&s, true, in_state);
        break;
    case ATE_LANG_PYTHON:
        scan_python(&s, in_state);
        break;
    case ATE_LANG_JSON:
        scan_json(&s);
        break;
    case ATE_LANG_SH:
        scan_sh(&s);
        break;
    case ATE_LANG_MARKDOWN:
        scan_markdown(&s);
        break;
    default:
        break;
    }
    return s.count;
}
