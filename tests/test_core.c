#include "core/buffer.h"
#include "core/fileio.h"
#include "core/highlight.h"
#include "core/status.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int checks = 0;
static int failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            failures++;                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                    \
    } while (0)

static int count_spans(const AteSpan *sp, size_t n, AteTokKind kind) {
    int c = 0;
    for (size_t i = 0; i < n; i++)
        if (sp[i].kind == kind) c++;
    return c;
}

static void test_buffer_editing(void) {
    AteBuffer b;
    ate_buffer_init(&b);
    CHECK(b.count == 1 && b.lines[0].len == 0);
    ate_buffer_set_text(&b, "hello\nworld\n", 12);
    CHECK(b.count == 3);
    CHECK(b.lines[0].len == 5 && !strcmp(b.lines[0].data, "hello"));
    CHECK(b.lines[1].len == 5 && !strcmp(b.lines[1].data, "world"));
    CHECK(b.lines[2].len == 0);

    ate_buffer_replace(&b, 0, 5, 0, 5, "!", 1);
    CHECK(!strcmp(b.lines[0].data, "hello!"));
    CHECK(b.modified);
    size_t line = 0, col = 0;
    CHECK(ate_buffer_undo(&b, &line, &col));
    CHECK(line == 0 && col == 5);
    CHECK(!strcmp(b.lines[0].data, "hello"));
    CHECK(ate_buffer_redo(&b, &line, &col));
    CHECK(line == 0 && col == 6);
    CHECK(!strcmp(b.lines[0].data, "hello!"));

    /* Consecutive single-character insertions coalesce into one undo step. */
    ate_buffer_replace(&b, 0, 6, 0, 6, " ", 1);
    ate_buffer_replace(&b, 0, 7, 0, 7, "y", 1);
    ate_buffer_replace(&b, 0, 8, 0, 8, "o", 1);
    CHECK(!strcmp(b.lines[0].data, "hello! yo"));
    CHECK(ate_buffer_undo(&b, &line, &col));
    CHECK(line == 0 && col == 6);
    CHECK(!strcmp(b.lines[0].data, "hello!"));
    CHECK(ate_buffer_redo(&b, &line, &col));
    CHECK(line == 0 && col == 9);
    CHECK(!strcmp(b.lines[0].data, "hello! yo"));
    /* A newline breaks the run; a later edit is a separate undo step. */
    ate_buffer_replace(&b, 0, 9, 0, 9, "\n", 1);
    CHECK(ate_buffer_undo(&b, NULL, NULL));
    CHECK(b.count == 3 && !strcmp(b.lines[0].data, "hello! yo"));

    ate_buffer_set_text(&b, "one\ntwo\nthree", 13);
    ate_buffer_replace(&b, 0, 1, 1, 2, "X\nY", 3);
    CHECK(b.count == 3);
    CHECK(!strcmp(b.lines[0].data, "oX"));
    CHECK(!strcmp(b.lines[1].data, "Yo"));
    CHECK(!strcmp(b.lines[2].data, "three"));
    CHECK(ate_buffer_undo(&b, NULL, NULL));
    CHECK(b.count == 3);
    CHECK(!strcmp(b.lines[0].data, "one"));
    CHECK(!strcmp(b.lines[1].data, "two"));
    CHECK(!strcmp(b.lines[2].data, "three"));

    size_t len = 0;
    char *slice = ate_buffer_get_text(&b, 0, 1, 1, 1, &len);
    CHECK(slice != NULL && len == 4 && !strcmp(slice, "ne\nt"));
    free(slice);
    char *all = ate_buffer_to_string(&b, &len);
    CHECK(all != NULL && len == 13 && !strcmp(all, "one\ntwo\nthree"));
    free(all);

    /* CRLF pasted into a buffer is normalized to LF. */
    ate_buffer_replace(&b, 2, 5, 2, 5, "a\r\nb", 4);
    CHECK(b.count == 4);
    CHECK(!strcmp(b.lines[2].data, "threea"));
    CHECK(!strcmp(b.lines[3].data, "b"));
    ate_buffer_free(&b);
}

static void test_utf8(void) {
    const char *s = "a\xC3\xA9\xF0\x9F\x98\x80";
    size_t len = strlen(s);
    CHECK(ate_utf8_valid(s, len));
    CHECK(!ate_utf8_valid("a\xFF", 2));
    CHECK(!ate_utf8_valid("a\0b", 3));
    CHECK(!ate_utf8_valid("\xC0\xAF", 2));
    CHECK(ate_utf8_next(s, len, 0) == 1);
    CHECK(ate_utf8_next(s, len, 1) == 3);
    CHECK(ate_utf8_next(s, len, 3) == 7);
    CHECK(ate_utf8_prev(s, 7) == 3);
    CHECK(ate_utf8_prev(s, 3) == 1);
    CHECK(ate_utf8_prev(s, 1) == 0);
}

static void test_file_io(void) {
    char tmpl[] = "/tmp/atlas-edit-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;
    char path[512], path2[512], linkpath[512], longlink[512];
    snprintf(path, sizeof path, "%s/file.txt", dir);
    snprintf(path2, sizeof path2, "%s/out.txt", dir);
    snprintf(linkpath, sizeof linkpath, "%s/link.txt", dir);
    snprintf(longlink, sizeof longlink, "%s/target-link.txt", dir);
    const char *crlf = "a\r\nb\r\n";
    char err[256] = "";
    CHECK(ate_file_write_atomic(path, crlf, strlen(crlf), err, sizeof err) == 0);
    chmod(path, 0600);

    AteBuffer b;
    ate_buffer_init(&b);
    CHECK(ate_buffer_load(&b, path, err, sizeof err) == 0);
    CHECK(b.count == 3 && b.crlf);
    CHECK(!strcmp(b.lines[0].data, "a"));
    CHECK(!strcmp(b.lines[1].data, "b"));
    CHECK(b.lines[2].len == 0 && !b.modified);
    CHECK(ate_buffer_save(&b, path2, err, sizeof err) == 0);
    char *data = NULL;
    size_t len = 0;
    CHECK(ate_file_read(path2, &data, &len, err, sizeof err) == 0);
    CHECK(data && len == strlen(crlf) && memcmp(data, crlf, len) == 0);
    free(data);
    struct stat st;
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);

    /* Atomic save through a symlink keeps the link and updates the target. */
    CHECK(symlink(path, linkpath) == 0);
    AteBuffer s;
    ate_buffer_init(&s);
    CHECK(ate_buffer_load(&s, linkpath, err, sizeof err) == 0);
    ate_buffer_replace(&s, 0, 0, 0, 1, "Z", 1);
    CHECK(ate_buffer_save(&s, linkpath, err, sizeof err) == 0);
    CHECK(lstat(linkpath, &st) == 0 && S_ISLNK(st.st_mode));
    data = NULL;
    CHECK(ate_file_read(path, &data, &len, err, sizeof err) == 0);
    CHECK(data && len == 6 && !memcmp(data, "Z\r\nb\r\n", 6));
    free(data);
    ate_buffer_free(&s);

    /* Invalid UTF-8 and missing files are rejected cleanly. */
    CHECK(ate_file_write_atomic(path2, "\xFF\xFE", 2, err, sizeof err) == 0);
    AteBuffer bad;
    ate_buffer_init(&bad);
    CHECK(ate_buffer_load(&bad, path2, err, sizeof err) != 0);
    CHECK(err[0] != '\0');
    ate_buffer_free(&bad);
    CHECK(ate_buffer_load(&b, "/nonexistent/atlas-edit-file", err, sizeof err) != 0);
    ate_buffer_free(&b);

    unlink(linkpath);
    unlink(path);
    unlink(path2);
    rmdir(dir);
    (void)longlink;
}

static void test_highlight(void) {
    AteSpan sp[64];
    int state = 0;
    const char *c_line = "#include <stdio.h>";
    size_t n = ate_highlight_line(ATE_LANG_C, c_line, strlen(c_line), sp, 64, &state);
    CHECK(n == 1 && sp[0].kind == ATE_TOK_PREPROC);

    const char *c_code = "int main(void) { return 42; }";
    n = ate_highlight_line(ATE_LANG_C, c_code, strlen(c_code), sp, 64, &state);
    CHECK(count_spans(sp, n, ATE_TOK_TYPE) >= 2);
    CHECK(count_spans(sp, n, ATE_TOK_KEYWORD) >= 1);
    CHECK(count_spans(sp, n, ATE_TOK_NUMBER) == 1);

    const char *block1 = "code /* comment";
    const char *block2 = "still comment */ int x;";
    n = ate_highlight_line(ATE_LANG_C, block1, strlen(block1), sp, 64, &state);
    CHECK(state == 1);
    n = ate_highlight_line(ATE_LANG_C, block2, strlen(block2), sp, 64, &state);
    CHECK(state == 0);
    CHECK(count_spans(sp, n, ATE_TOK_COMMENT) == 1);
    CHECK(count_spans(sp, n, ATE_TOK_TYPE) == 1);

    const char *py = "def greet(name):\n    return \"hi\"";
    n = ate_highlight_line(ATE_LANG_PYTHON, py, strlen(py), sp, 64, &state);
    CHECK(count_spans(sp, n, ATE_TOK_KEYWORD) >= 2);
    const char *js = "{\"a\": true, \"n\": 12}";
    n = ate_highlight_line(ATE_LANG_JSON, js, strlen(js), sp, 64, &state);
    CHECK(count_spans(sp, n, ATE_TOK_STRING) == 2);
    CHECK(count_spans(sp, n, ATE_TOK_KEYWORD) == 1);
    const char *md = "## Title";
    n = ate_highlight_line(ATE_LANG_MARKDOWN, md, strlen(md), sp, 64, &state);
    CHECK(n == 1 && sp[0].kind == ATE_TOK_HEADER);

    CHECK(ate_lang_from_path("foo.c") == ATE_LANG_C);
    CHECK(ate_lang_from_path("/tmp/X.PY") == ATE_LANG_PYTHON);
    CHECK(ate_lang_from_path("README.md") == ATE_LANG_MARKDOWN);
    CHECK(ate_lang_from_path("noext") == ATE_LANG_PLAIN);
    CHECK(!strcmp(ate_lang_name(ATE_LANG_JSON), "JSON"));
}

static void test_status(void) {
    char tmpl[] = "/tmp/atlas-edit-status-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;
    setenv("ATLAS_CACHE_DIR", dir, 1);
    AteStatus st = {"/tmp/a \"b\"\n.c", true, 3, 7, 42, "C", "blue-rose"};
    CHECK(ate_status_write(&st) == 0);
    char *path = ate_status_path();
    CHECK(path != NULL);
    char *data = NULL;
    size_t len = 0;
    char err[128];
    if (path)
        CHECK(ate_file_read(path, &data, &len, err, sizeof err) == 0);
    CHECK(data && strstr(data, "\"node\":\"atlas-edit\""));
    CHECK(data && strstr(data, "\"present\":true"));
    CHECK(data && strstr(data, "\\\"b\\\"\\n.c"));
    CHECK(data && strstr(data, "\"lines\":42"));
    free(data);
    free(path);
    ate_status_remove();
    path = ate_status_path();
    CHECK(path && access(path, F_OK) != 0);
    free(path);
    rmdir(dir);
}

int main(void) {
    test_buffer_editing();
    test_utf8();
    test_file_io();
    test_highlight();
    test_status();
    printf("atlas-edit core tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
