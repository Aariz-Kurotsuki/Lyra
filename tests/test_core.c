#include "core/buffer.h"
#include "core/fileio.h"
#include "core/highlight.h"
#include "core/mesh.h"
#include "core/search.h"
#include "core/status.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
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


static void test_search(void) {
    AteBuffer b;
    ate_buffer_init(&b);
    ate_buffer_set_text(&b, "alpha Beta alpha\nbeta ALPHA\nalpha", 33);
    CHECK(!strcmp(b.lines[0].data, "alpha Beta alpha"));
    CHECK(ate_search_count(&b, "alpha", true) == 3);
    CHECK(ate_search_count(&b, "alpha", false) == 4);
    CHECK(ate_search_count(&b, "beta", true) == 1);
    CHECK(ate_search_count(&b, "beta", false) == 2);
    CHECK(ate_search_count(&b, "", true) == 0);
    CHECK(ate_search_count(&b, "nomatch", true) == 0);

    /* Replace-all is one undo step and preserves unrelated text. */
    char *before = ate_buffer_to_string(&b, NULL);
    long n = ate_search_replace_all(&b, "alpha", "A", false);
    CHECK(n == 4);
    char *after = ate_buffer_to_string(&b, NULL);
    CHECK(after && !strcmp(after, "A Beta A\nbeta A\nA"));
    size_t uline = 99, ucol = 99;
    CHECK(ate_buffer_undo(&b, &uline, &ucol));
    char *undone = ate_buffer_to_string(&b, NULL);
    CHECK(undone && before && !strcmp(undone, before));
    CHECK(ate_buffer_redo(&b, NULL, NULL));
    char *redone = ate_buffer_to_string(&b, NULL);
    CHECK(redone && after && !strcmp(redone, after));
    free(before);
    free(after);
    free(undone);
    free(redone);

    /* No match leaves the buffer untouched and adds no undo step. */
    size_t steps_before = b.undo_count;
    CHECK(ate_search_replace_all(&b, "zzz", "y", true) == 0);
    CHECK(b.undo_count == steps_before);

    /* Replacement containing the needle does not loop. */
    ate_buffer_set_text(&b, "aaa", 3);
    CHECK(ate_search_replace_all(&b, "a", "aa", true) == 3);
    char *grown = ate_buffer_to_string(&b, NULL);
    CHECK(grown && !strcmp(grown, "aaaaaa"));
    free(grown);

    /* Replace-all never merges with the next typing run. */
    ate_buffer_set_text(&b, "x", 1);
    CHECK(ate_search_replace_all(&b, "x", "y", true) == 1);
    ate_buffer_replace(&b, 0, 0, 0, 0, "z", 1);
    CHECK(ate_buffer_undo(&b, NULL, NULL));
    char *sep = ate_buffer_to_string(&b, NULL);
    CHECK(sep && !strcmp(sep, "y"));
    free(sep);
    CHECK(ate_buffer_undo(&b, NULL, NULL));
    sep = ate_buffer_to_string(&b, NULL);
    CHECK(sep && !strcmp(sep, "x"));
    free(sep);

    /* Non-overlapping matches; empty replacement deletes. */
    ate_buffer_set_text(&b, "aaaa", 4);
    CHECK(ate_search_count(&b, "aa", true) == 2);
    CHECK(ate_search_replace_all(&b, "aa", "", true) == 2);
    char *empty = ate_buffer_to_string(&b, NULL);
    CHECK(empty && !strcmp(empty, ""));
    free(empty);

    /* Multi-line replacement and single-line whole-file undo. */
    ate_buffer_set_text(&b, "one\ntwo\nthree", 13);
    CHECK(ate_search_replace_all(&b, "two", "2\n2b", true) == 1);
    char *multi = ate_buffer_to_string(&b, NULL);
    CHECK(multi && !strcmp(multi, "one\n2\n2b\nthree"));
    free(multi);
    CHECK(ate_buffer_undo(&b, NULL, NULL));
    char *back = ate_buffer_to_string(&b, NULL);
    CHECK(back && !strcmp(back, "one\ntwo\nthree"));
    free(back);

    /* Invalid UTF-8 replacement is rejected without changing the buffer. */
    ate_buffer_set_text(&b, "x", 1);
    CHECK(ate_search_replace_all(&b, "x", "\xFF", true) == -1);
    CHECK(b.count == 1 && !strcmp(b.lines[0].data, "x"));
    CHECK(ate_search_replace_all(&b, "x", NULL, true) == 1);
    CHECK(b.count == 1 && b.lines[0].len == 0);
    ate_buffer_free(&b);
}


static void write_text_file(const char *path, const char *data) {
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(data, f);
        fclose(f);
    }
}

static void test_mesh(void) {
    char tmpl[] = "/tmp/atlas-edit-mesh-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;
    char sub[512], path[600], json[1024];
    long self = (long)getpid();
    snprintf(sub, sizeof sub, "%s/atlas-terminal", dir);
    CHECK(mkdir(sub, 0700) == 0);
    snprintf(path, sizeof path, "%s/status.json", sub);
    snprintf(json, sizeof json,
             "{\"node\":\"atlas-terminal\",\"contract\":1,"
             "\"version\":\"0.1.0\",\"present\":true,\"pid\":%ld,"
             "\"updated\":1700000000,\"windows\":2,"
             "\"cwd\":\"/home/test/project\",\"branch\":\"main\","
             "\"theme\":\"nord\",\"opacity\":0.9}",
             self);
    write_text_file(path, json);
    snprintf(sub, sizeof sub, "%s/atex", dir);
    CHECK(mkdir(sub, 0700) == 0);
    snprintf(path, sizeof path, "%s/status.json", sub);
    snprintf(json, sizeof json,
             "{\"node\":\"atex\",\"contract\":1,\"version\":\"0.1.0\","
             "\"present\":true,\"pid\":%ld,\"cwd\":\"/home/test/docs\","
             "\"atfind_present\":true}",
             self);
    write_text_file(path, json);
    snprintf(sub, sizeof sub, "%s/atfind", dir);
    CHECK(mkdir(sub, 0700) == 0);
    snprintf(path, sizeof path, "%s/status.json", sub);
    write_text_file(path,
                    "{\"node\":\"atfind\",\"contract\":1,"
                    "\"version\":\"0.8.0\",\"present\":true,"
                    "\"entries\":1728748,\"root\":\"/home/test\"}");

    AteMesh m;
    ate_mesh_load_root(&m, dir);
    const AteMeshNode *t = &m.node[ATE_MESH_TERMINAL];
    CHECK(t->present && t->pid == self);
    CHECK(!strcmp(t->cwd, "/home/test/project"));
    CHECK(!strcmp(t->theme, "nord"));
    CHECK(!strcmp(t->branch, "main"));
    CHECK(!strcmp(t->version, "0.1.0"));
    CHECK(t->updated == 1700000000L);
    const AteMeshNode *x = &m.node[ATE_MESH_ATEX];
    CHECK(x->present && !strcmp(x->cwd, "/home/test/docs"));
    const AteMeshNode *f = &m.node[ATE_MESH_ATFIND];
    CHECK(f->present && f->entries == 1728748ULL);
    CHECK(!strcmp(f->root, "/home/test"));
    CHECK(!strcmp(ate_mesh_node_id(ATE_MESH_ATFIND), "atfind"));

    char *summary = ate_mesh_summary(&m);
    CHECK(summary && strstr(summary, "Terminal"));
    CHECK(summary && strstr(summary, "project"));
    CHECK(summary && strstr(summary, "(nord)"));
    CHECK(summary && strstr(summary, "ATEX"));
    CHECK(summary && strstr(summary, "AT-Find"));
    CHECK(summary && strstr(summary, "1.7M files"));
    free(summary);
    char *details = ate_mesh_details(&m);
    CHECK(details && strstr(details, "ATLAS Terminal"));
    CHECK(details && strstr(details, "branch main"));
    CHECK(details && strstr(details, "ATEX"));
    CHECK(details && strstr(details, "1728748 files indexed"));
    free(details);
    char *js = ate_mesh_json(&m);
    CHECK(js && strstr(js, "\"node\":\"atlas-edit\""));
    CHECK(js && strstr(js, "\"atlas-terminal\":{\"present\":true"));
    CHECK(js && strstr(js, "\"entries\":1728748"));
    free(js);

    /* Dead pid marks interactive nodes absent; AT-Find has no pid. */
    pid_t child = fork();
    if (child == 0) _exit(0);
    if (child > 0) {
        int st = 0;
        waitpid(child, &st, 0);
        snprintf(sub, sizeof sub, "%s/atlas-terminal", dir);
        snprintf(path, sizeof path, "%s/status.json", sub);
        snprintf(json, sizeof json,
                 "{\"node\":\"atlas-terminal\",\"present\":true,"
                 "\"pid\":%ld,\"cwd\":\"/x\"}",
                 (long)child);
        write_text_file(path, json);
        ate_mesh_load_root(&m, dir);
        CHECK(!m.node[ATE_MESH_TERMINAL].present);
        CHECK(m.node[ATE_MESH_ATEX].present);
        CHECK(m.node[ATE_MESH_ATFIND].present);
    }

    /* Malformed JSON, wrong node id, present:false and missing pid fail
     * closed without touching other nodes. */
    snprintf(sub, sizeof sub, "%s/atlas-terminal", dir);
    snprintf(path, sizeof path, "%s/status.json", sub);
    write_text_file(path, "{\"node\":\"atex\",\"present\":true}");
    snprintf(sub, sizeof sub, "%s/atex", dir);
    snprintf(path, sizeof path, "%s/status.json", sub);
    write_text_file(path, "not json {");
    snprintf(sub, sizeof sub, "%s/atfind", dir);
    snprintf(path, sizeof path, "%s/status.json", sub);
    write_text_file(path, "{\"node\":\"atfind\",\"present\":false}");
    ate_mesh_load_root(&m, dir);
    CHECK(!m.node[ATE_MESH_TERMINAL].present);
    CHECK(!m.node[ATE_MESH_ATEX].present);
    CHECK(!m.node[ATE_MESH_ATFIND].present);
    CHECK(ate_mesh_summary(&m) == NULL);
    CHECK(ate_mesh_details(&m) == NULL);

    /* Empty cache root yields absent nodes and valid JSON. */
    char tmpl2[] = "/tmp/atlas-edit-mesh2-XXXXXX";
    char *dir2 = mkdtemp(tmpl2);
    CHECK(dir2 != NULL);
    if (dir2) {
        ate_mesh_load_root(&m, dir2);
        CHECK(!m.node[ATE_MESH_TERMINAL].present);
        CHECK(!m.node[ATE_MESH_ATEX].present);
        CHECK(!m.node[ATE_MESH_ATFIND].present);
        char *empty = ate_mesh_json(&m);
        CHECK(empty && strstr(empty, "\"atlas-terminal\":{\"present\":false}"));
        free(empty);
        rmdir(dir2);
    }
    snprintf(path, sizeof path, "%s/atex/status.json", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/atlas-terminal/status.json", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/atfind/status.json", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/atex", dir);
    rmdir(path);
    snprintf(path, sizeof path, "%s/atlas-terminal", dir);
    rmdir(path);
    snprintf(path, sizeof path, "%s/atfind", dir);
    rmdir(path);
    rmdir(dir);
}

int main(void) {
    test_buffer_editing();
    test_utf8();
    test_file_io();
    test_highlight();
    test_status();
    test_search();
    test_mesh();
    printf("atlas-edit core tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
