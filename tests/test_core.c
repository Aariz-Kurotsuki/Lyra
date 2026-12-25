#include "core/buffer.h"
#include "core/extension.h"
#include "core/fileio.h"
#include "core/gitrepo.h"
#include "core/highlight.h"
#include "core/json.h"
#include "core/mesh.h"
#include "core/project.h"
#include "core/session.h"
#include "core/search.h"
#include "core/status.h"

#include <dirent.h>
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
    AteStatus st = {"/tmp/a \"b\"\n.c", true, 3, 7, 42, "C", "black-blue"};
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


static void test_json(void) {
    char out[64];
    const char *doc =
        "{\"a\":\"hello\\nworld\",\"n\":12,"
        "\"nested\":{\"x\":[1,2,{\"y\":\"z\"}]},\"after\":\"ok\"}";
    CHECK(ate_json_get_field(doc, "a", out, sizeof out));
    CHECK(!strcmp(out, "hello\nworld"));
    CHECK(ate_json_get_field(doc, "n", out, sizeof out));
    CHECK(!strcmp(out, "12"));
    CHECK(ate_json_get_field(doc, "after", out, sizeof out));
    CHECK(!strcmp(out, "ok"));
    CHECK(!ate_json_get_field(doc, "missing", out, sizeof out));
    CHECK(!ate_json_get_field("not json", "a", out, sizeof out));
    CHECK(!ate_json_get_field("{\"a\":\"unterminated}", "a", out, sizeof out));
    CHECK(!ate_json_get_field("{\"a\":\"x\" \"b\":1}", "a", out, sizeof out));
    CHECK(!ate_json_get_field("{\"a\":\"x\",\"b\":1", "a", out, sizeof out));
    CHECK(!ate_json_get_field("{\"a\":\"x\"} garbage", "a", out, sizeof out));
    CHECK(!ate_json_get_field(
        "{\"deep\":[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]}",
        "deep", out, sizeof out));
    /* Escapes, including \u and decoded output; exact vs truncating read. */
    char small[5];
    CHECK(ate_json_get_field("{\"p\":\"1234567890\"}", "p", small, sizeof small));
    CHECK(!strcmp(small, "1234"));
    CHECK(!ate_json_get_field_exact("{\"p\":\"1234567890\"}", "p", small,
                                    sizeof small));
    CHECK(ate_json_get_field_exact("{\"p\":\"1234\"}", "p", small,
                                   sizeof small));
    CHECK(ate_json_get_field("{\"u\":\"\\u0041\\t\\\"q\\\"\"}", "u", out,
                             sizeof out));
    CHECK(!strcmp(out, "A\t\"q\""));
}

static void write_text_file(const char *path, const char *data) {
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(data, f);
        fclose(f);
    }
}

static void remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                    continue;
                char child[1024];
                snprintf(child, sizeof child, "%s/%s", path, de->d_name);
                remove_tree(child);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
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
    snprintf(sub, sizeof sub, "%s/atlas-disk", dir);
    CHECK(mkdir(sub, 0700) == 0);
    snprintf(path, sizeof path, "%s/status.json", sub);
    snprintf(json, sizeof json,
             "{\"node\":\"atlas-disk\",\"contract\":1,\"version\":\"0.1.0\","
             "\"present\":true,\"pid\":%ld,\"root\":\"/home/test/Downloads\","
             "\"state\":\"scanning\",\"disk\":4096}",
             self);
    write_text_file(path, json);
    snprintf(sub, sizeof sub, "%s/atlas-monitor", dir);
    CHECK(mkdir(sub, 0700) == 0);
    snprintf(path, sizeof path, "%s/status.json", sub);
    snprintf(json, sizeof json,
             "{\"node\":\"atlas-monitor\",\"contract\":1,\"version\":\"0.1.0\","
             "\"present\":true,\"pid\":%ld,\"state\":\"live\",\"cpu\":12.5,"
             "\"mem_pct\":31.8}",
             self);
    write_text_file(path, json);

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
    const AteMeshNode *d = &m.node[ATE_MESH_DISK];
    CHECK(d->present && !strcmp(d->root, "/home/test/Downloads"));
    CHECK(!strcmp(d->state, "scanning") && d->disk == 4096ULL);
    const AteMeshNode *mo = &m.node[ATE_MESH_MONITOR];
    CHECK(mo->present && !strcmp(mo->state, "live"));
    CHECK(mo->cpu > 12.49 && mo->cpu < 12.51);
    CHECK(mo->mem_pct > 31.79 && mo->mem_pct < 31.81);
    CHECK(!strcmp(ate_mesh_node_id(ATE_MESH_MONITOR), "atlas-monitor"));

    char *summary = ate_mesh_summary(&m);
    CHECK(summary && strstr(summary, "Terminal"));
    CHECK(summary && strstr(summary, "project"));
    CHECK(summary && strstr(summary, "(nord)"));
    CHECK(summary && strstr(summary, "ATEX"));
    CHECK(summary && strstr(summary, "AT-Find"));
    CHECK(summary && strstr(summary, "1.7M files"));
    CHECK(summary && strstr(summary, "Quasar /home/test/Downloads (scanning)"));
    CHECK(summary && strstr(summary, "Orion 12% CPU"));
    free(summary);
    char *details = ate_mesh_details(&m);
    CHECK(details && strstr(details, "ATLAS Terminal"));
    CHECK(details && strstr(details, "branch main"));
    CHECK(details && strstr(details, "ATEX"));
    CHECK(details && strstr(details, "1728748 files indexed"));
    CHECK(details && strstr(details, "Quasar — /home/test/Downloads (scanning) v0.1.0"));
    CHECK(details && strstr(details, "Orion — 12.5% CPU, 31.8% memory, live (v0.1.0)"));
    free(details);
    char *js = ate_mesh_json(&m);
    CHECK(js && strstr(js, "\"node\":\"atlas-edit\""));
    CHECK(js && strstr(js, "\"atlas-terminal\":{\"present\":true"));
    CHECK(js && strstr(js, "\"entries\":1728748"));
    CHECK(js && strstr(js, "\"atlas-disk\":{\"present\":true"));
    CHECK(js && strstr(js, "\"disk\":4096"));
    CHECK(js && strstr(js, "\"atlas-monitor\":{\"present\":true"));
    CHECK(js && strstr(js, "\"state\":\"live\""));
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
    snprintf(sub, sizeof sub, "%s/atlas-disk", dir);
    snprintf(path, sizeof path, "%s/status.json", sub);
    write_text_file(path, "{\"node\":\"atlas-disk\",\"present\":true}");
    snprintf(sub, sizeof sub, "%s/atlas-monitor", dir);
    snprintf(path, sizeof path, "%s/status.json", sub);
    write_text_file(path, "{\"node\":\"atlas-monitor\",\"present\":true}");
    ate_mesh_load_root(&m, dir);
    CHECK(!m.node[ATE_MESH_TERMINAL].present);
    CHECK(!m.node[ATE_MESH_ATEX].present);
    CHECK(!m.node[ATE_MESH_ATFIND].present);
    CHECK(!m.node[ATE_MESH_DISK].present);
    CHECK(!m.node[ATE_MESH_MONITOR].present);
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
        CHECK(!m.node[ATE_MESH_DISK].present);
        CHECK(!m.node[ATE_MESH_MONITOR].present);
        char *empty = ate_mesh_json(&m);
        CHECK(empty && strstr(empty, "\"atlas-terminal\":{\"present\":false}"));
        CHECK(empty && strstr(empty, "\"atlas-monitor\":{\"present\":false}"));
        free(empty);
        rmdir(dir2);
    }
    snprintf(path, sizeof path, "%s/atex/status.json", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/atlas-terminal/status.json", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/atfind/status.json", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/atlas-disk/status.json", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/atlas-monitor/status.json", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/atlas-disk", dir);
    rmdir(path);
    snprintf(path, sizeof path, "%s/atlas-monitor", dir);
    rmdir(path);
    snprintf(path, sizeof path, "%s/atex", dir);
    rmdir(path);
    snprintf(path, sizeof path, "%s/atlas-terminal", dir);
    rmdir(path);
    snprintf(path, sizeof path, "%s/atfind", dir);
    rmdir(path);
    rmdir(dir);
}

static void test_project(void) {
    char tmpl[] = "/tmp/atlas-edit-project-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;
    char p[700];
    snprintf(p, sizeof p, "%s/sub/deep", dir);
    CHECK(ate_mkdir_p(p, 0700) == 0);
    snprintf(p, sizeof p, "%s/build", dir);
    CHECK(ate_mkdir_p(p, 0700) == 0);
    snprintf(p, sizeof p, "%s/node_modules", dir);
    CHECK(ate_mkdir_p(p, 0700) == 0);

#define WROOT(rel, text)                                                    \
    do {                                                                    \
        snprintf(p, sizeof p, "%s/%s", dir, rel);                           \
        write_text_file(p, text);                                           \
    } while (0)
    WROOT("main.c",
          "int main(void) {\n  const char *needle = \"MAGIC_NEEDLE\";\n"
          "  return 0;\n}\n");
    WROOT("README.md", "readme Needle case\n");
    WROOT(".hidden.c", "MAGIC_NEEDLE\n");
    WROOT("sub/a.c", "// MAGIC_NEEDLE here\nint x;\nMAGIC_NEEDLE twice\n");
    WROOT("sub/deep/b.txt", "deep magic_needle\n");
    WROOT("build/gen.c", "MAGIC_NEEDLE\n");
    WROOT("node_modules/x.js", "MAGIC_NEEDLE\n");
    WROOT("main.o", "MAGIC_NEEDLE\n");
    snprintf(p, sizeof p, "%s/binary.bin", dir);
    FILE *bf = fopen(p, "wb");
    if (bf) {
        const char raw[] = "MAGIC_NEEDLE\0 tail\n";
        fwrite(raw, 1, sizeof raw - 1, bf);
        fclose(bf);
    }
    snprintf(p, sizeof p, "%s/linkdir", dir);
    CHECK(symlink(dir, p) == 0);
    snprintf(p, sizeof p, "%s/linkfile", dir);
    CHECK(symlink("main.c", p) == 0);

    /* Lazy single-level listing: folders first, ignored/hidden/symlinks out. */
    AteProjectDirList dl;
    char err[256] = "";
    CHECK(ate_project_list_dir(dir, "", 0, &dl, err, sizeof err) == 0);
    CHECK(dl.count == 5 && !dl.truncated);
    const char *want_root[] = {"sub", "binary.bin", "main.c", "main.o",
                               "README.md"};
    for (size_t i = 0; i < 5 && i < dl.count; i++)
        CHECK(!strcmp(dl.names[i], want_root[i]));
    CHECK(dl.count == 5 && dl.is_dir[0] && !dl.is_dir[1]);
    ate_project_dir_free(&dl);
    CHECK(ate_project_list_dir(dir, "", 2, &dl, NULL, 0) == 0);
    CHECK(dl.count == 2 && dl.truncated);
    ate_project_dir_free(&dl);
    CHECK(ate_project_list_dir(dir, "sub", 0, &dl, NULL, 0) == 0);
    CHECK(dl.count == 2 && dl.is_dir[0] && !strcmp(dl.names[0], "deep"));
    CHECK(!dl.is_dir[1] && !strcmp(dl.names[1], "a.c"));
    ate_project_dir_free(&dl);
    CHECK(ate_project_list_dir(dir, "../x", 0, &dl, NULL, 0) != 0);
    CHECK(ate_project_list_dir(dir, "/etc", 0, &dl, NULL, 0) != 0);
    CHECK(ate_project_list_dir("relative", "", 0, &dl, NULL, 0) != 0);
    CHECK(ate_project_list_dir(dir, "missing", 0, &dl, NULL, 0) != 0);
    CHECK(dl.count == 0 && dl.names == NULL);

    /* Incremental scan with a one-directory budget. */
    AteProjectScan *sc = ate_project_scan_new(dir, 100);
    CHECK(sc != NULL);
    int guard = 0;
    while (sc && !ate_project_scan_done(sc) && guard++ < 100)
        ate_project_scan_step(sc, 1);
    CHECK(sc && ate_project_scan_done(sc));
    CHECK(sc && ate_project_scan_count(sc) == 4);
    CHECK(sc && !ate_project_scan_truncated(sc));
    const char *want_files[] = {"README.md", "main.c", "sub/a.c",
                                "sub/deep/b.txt"};
    for (size_t i = 0; i < 4; i++)
        CHECK(sc && !strcmp(ate_project_scan_file(sc, i), want_files[i]));
    CHECK(ate_project_scan_file(sc, 4) == NULL);
    ate_project_scan_free(sc);

    sc = ate_project_scan_new(dir, 2);
    while (sc && !ate_project_scan_done(sc)) ate_project_scan_step(sc, 8);
    CHECK(sc && ate_project_scan_count(sc) == 2 &&
          ate_project_scan_truncated(sc));
    ate_project_scan_free(sc);

    sc = ate_project_scan_new("/nonexistent/atlas-edit-root", 10);
    CHECK(sc != NULL);
    while (sc && !ate_project_scan_done(sc)) ate_project_scan_step(sc, 8);
    CHECK(sc && ate_project_scan_count(sc) == 0 && ate_project_scan_done(sc));
    ate_project_scan_free(sc);
    CHECK(ate_project_scan_new("relative", 10) == NULL);

    /* Incremental literal project search, case-sensitive. */
    AteProjectSearch *se = ate_project_search_new(dir, "MAGIC_NEEDLE", true);
    CHECK(se != NULL);
    guard = 0;
    while (se && !ate_project_search_done(se) && guard++ < 500)
        CHECK(ate_project_search_step(se, 1) || ate_project_search_done(se));
    CHECK(se && ate_project_search_done(se));
    CHECK(se && ate_project_search_count(se) == 3);
    CHECK(se && ate_project_search_files_read(se) == 4);
    const AteProjectHit *h0 = ate_project_search_hit(se, 0);
    const AteProjectHit *h1 = ate_project_search_hit(se, 1);
    const AteProjectHit *h2 = ate_project_search_hit(se, 2);
    CHECK(h0 && !strcmp(h0->rel, "main.c") && h0->line == 2);
    const char *src_line = "  const char *needle = \"MAGIC_NEEDLE\";";
    size_t exp_col = (size_t)(strstr(src_line, "MAGIC_NEEDLE") - src_line) + 1;
    CHECK(h0 && h0->col == exp_col);
    CHECK(h0 && h0->preview && !strncmp(h0->preview, "const char", 10));
    CHECK(h1 && !strcmp(h1->rel, "sub/a.c") && h1->line == 1 &&
          h1->col == 4);
    CHECK(h2 && !strcmp(h2->rel, "sub/a.c") && h2->line == 3 &&
          h2->col == 1);
    CHECK(ate_project_search_hit(se, 3) == NULL);
    ate_project_search_free(se);

    /* Case-insensitive search picks up the lowercase copy too. */
    se = ate_project_search_new(dir, "magic_needle", false);
    CHECK(se != NULL);
    while (se && !ate_project_search_done(se)) ate_project_search_step(se, 2);
    CHECK(se && ate_project_search_count(se) == 4);
    bool saw_deep = false;
    for (size_t i = 0; i < ate_project_search_count(se); i++) {
        const AteProjectHit *h = ate_project_search_hit(se, i);
        if (h && !strcmp(h->rel, "sub/deep/b.txt")) {
            saw_deep = true;
            CHECK(h->line == 1 && h->col == 6);
            CHECK(h->preview && !strcmp(h->preview, "deep magic_needle"));
        }
    }
    CHECK(saw_deep);
    ate_project_search_free(se);

    /* Per-file hit cap. */
    WROOT("many.txt", "");
    FILE *mf = fopen(p, "w");
    if (mf) {
        for (int i = 0; i < 20; i++) fputs("NEEDLE\n", mf);
        fclose(mf);
    }
    se = ate_project_search_new(dir, "NEEDLE", true);
    CHECK(se != NULL);
    while (se && !ate_project_search_done(se)) ate_project_search_step(se, 8);
    size_t many_hits = 0;
    for (size_t i = 0; i < ate_project_search_count(se); i++) {
        const AteProjectHit *h = ate_project_search_hit(se, i);
        if (h && !strcmp(h->rel, "many.txt")) many_hits++;
    }
    CHECK(many_hits == 8);
    CHECK(se && ate_project_search_count(se) == 11);
    ate_project_search_free(se);

    CHECK(ate_project_search_new(dir, "", true) == NULL);
    CHECK(ate_project_search_new(dir, "a\nb", true) == NULL);
    CHECK(ate_project_search_new("relative", "x", true) == NULL);
    se = ate_project_search_new("/nonexistent/atlas-edit-root", "x", true);
    CHECK(se != NULL);
    while (se && !ate_project_search_done(se)) ate_project_search_step(se, 4);
    CHECK(se && ate_project_search_count(se) == 0 &&
          ate_project_search_done(se));
    ate_project_search_free(se);

    /* Clean up the fixture tree. */
    const char *rel_files[] = {"main.c", "README.md", ".hidden.c", "sub/a.c",
                               "sub/deep/b.txt", "build/gen.c",
                               "node_modules/x.js", "main.o", "binary.bin",
                               "many.txt"};
    for (size_t i = 0; i < sizeof rel_files / sizeof rel_files[0]; i++) {
        snprintf(p, sizeof p, "%s/%s", dir, rel_files[i]);
        unlink(p);
    }
    snprintf(p, sizeof p, "%s/linkfile", dir);
    unlink(p);
    snprintf(p, sizeof p, "%s/linkdir", dir);
    unlink(p);
    snprintf(p, sizeof p, "%s/sub/deep", dir);
    rmdir(p);
    snprintf(p, sizeof p, "%s/sub", dir);
    rmdir(p);
    snprintf(p, sizeof p, "%s/build", dir);
    rmdir(p);
    snprintf(p, sizeof p, "%s/node_modules", dir);
    rmdir(p);
    rmdir(dir);
#undef WROOT
}

static void test_session(void) {
    char tmpl[] = "/tmp/atlas-edit-session-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;
    char root[512], path[600], json[4096];
    snprintf(root, sizeof root, "%s/state", dir);

    AteSession s, got;
    memset(&s, 0, sizeof s);
    CHECK(!ate_session_load_root(&got, root));
    CHECK(got.tab_count == 0 && got.active == 0 && got.project[0] == '\0' &&
          !got.sidebar);
    CHECK(!ate_session_save_root(&s, root, NULL, 0)); /* empty session */

    /* Version 2 round trip: multiple tabs, active index, project/sidebar. */
    snprintf(s.tabs[0].path, sizeof s.tabs[0].path, "/tmp/project/main.c");
    s.tabs[0].line = 12;
    s.tabs[0].col = 5;
    snprintf(s.tabs[1].path, sizeof s.tabs[1].path, "/tmp/project/util.c");
    s.tabs[1].line = 3;
    s.tabs[1].col = 1;
    s.tab_count = 2;
    s.active = 1;
    snprintf(s.project, sizeof s.project, "/tmp/project");
    s.sidebar = true;
    char err[128] = "";
    snprintf(root, sizeof root, "%s/nested/state", dir);
    CHECK(ate_session_save_root(&s, root, err, sizeof err));
    memset(&got, 0x5a, sizeof got);
    CHECK(ate_session_load_root(&got, root));
    CHECK(got.tab_count == 2 && got.active == 1 && got.sidebar);
    CHECK(!strcmp(got.tabs[0].path, "/tmp/project/main.c") &&
          got.tabs[0].line == 12 && got.tabs[0].col == 5);
    CHECK(!strcmp(got.tabs[1].path, "/tmp/project/util.c") &&
          got.tabs[1].line == 3 && got.tabs[1].col == 1);
    CHECK(!strcmp(got.project, "/tmp/project"));
    snprintf(path, sizeof path, "%s/atlas-edit/session.json", root);
    char *raw = NULL;
    size_t rawlen = 0;
    CHECK(ate_file_read_bounded(path, 8192, &raw, &rawlen, NULL, 0) == 0);
    CHECK(raw && strstr(raw, "\"version\":2"));
    CHECK(raw && strstr(raw, "\"path\":\"/tmp/project/main.c\""));
    CHECK(raw && strstr(raw, "\"active\":1"));
    CHECK(raw && strstr(raw, "\"project\":\"/tmp/project\""));
    CHECK(raw && strstr(raw, "\"sidebar\":true"));
    free(raw);

    /* Project-only session (no named tabs) saves with active 0. */
    AteSession proj;
    memset(&proj, 0, sizeof proj);
    snprintf(proj.project, sizeof proj.project, "/tmp/project");
    CHECK(ate_session_save_root(&proj, root, NULL, 0));
    CHECK(ate_session_load_root(&got, root));
    CHECK(got.tab_count == 0 && got.active == 0 && !got.sidebar);
    CHECK(!strcmp(got.project, "/tmp/project"));

    /* Version 1 single-file sessions are still readable. */
    write_text_file(path,
                    "{\"version\":1,\"path\":\"/tmp/old.c\",\"line\":4,"
                    "\"col\":2}");
    CHECK(ate_session_load_root(&got, root));
    CHECK(got.tab_count == 1 && got.active == 0 && !got.sidebar);
    CHECK(!strcmp(got.tabs[0].path, "/tmp/old.c") && got.tabs[0].line == 4 &&
          got.tabs[0].col == 2 && got.project[0] == '\0');

    /* Invalid save arguments are rejected without writing. */
    AteSession bad = s;
    bad.active = 2;
    CHECK(!ate_session_save_root(&bad, root, NULL, 0));
    bad = s;
    snprintf(bad.tabs[0].path, sizeof bad.tabs[0].path, "relative/path.c");
    CHECK(!ate_session_save_root(&bad, root, NULL, 0));
    bad = s;
    bad.tabs[1].line = 0;
    CHECK(!ate_session_save_root(&bad, root, NULL, 0));
    bad = s;
    snprintf(bad.tabs[0].path, sizeof bad.tabs[0].path, "/tmp/\001" "bad");
    CHECK(!ate_session_save_root(&bad, root, NULL, 0));
    bad = s;
    snprintf(bad.project, sizeof bad.project, "relative/project");
    CHECK(!ate_session_save_root(&bad, root, NULL, 0));
    bad = s;
    bad.tab_count = ATE_SESSION_MAX_TABS + 1;
    CHECK(!ate_session_save_root(&bad, root, NULL, 0));

    /* Malformed, non-absolute, truncated and out-of-range session files fail
     * closed and zero the output. */
    const char *bad_docs[] = {
        "not json",
        "{\"version\":3,\"tabs\":[],\"active\":0}",
        "{\"version\":2,\"active\":0}",
        "{\"version\":2,\"tabs\":{},\"active\":0}",
        "{\"version\":2,\"tabs\":[{\"path\":\"rel/x\",\"line\":1,\"col\":1}],"
        "\"active\":0}",
        "{\"version\":2,\"tabs\":[{\"path\":\"/tmp/x\",\"line\":0,"
        "\"col\":1}],\"active\":0}",
        "{\"version\":2,\"tabs\":[{\"path\":\"/tmp/x\",\"line\":1}],"
        "\"active\":0}",
        "{\"version\":2,\"tabs\":[{\"path\":\"/tmp/x\",\"line\":1,"
        "\"col\":1}],\"active\":1}",
        "{\"version\":2,\"tabs\":[{\"path\":\"/tmp/x\",\"line\":1,"
        "\"col\":1}],\"active\":-1}",
        "{\"version\":2,\"tabs\":[],\"active\":0,\"project\":\"rel\"}",
        "{\"version\":2,\"tabs\":[],\"active\":0,\"sidebar\":\"yes\"}",
        "{\"version\":2,\"tabs\":[],\"active\":0} trailing",
        "{\"version\":1,\"path\":\"relative/x\",\"line\":1,\"col\":1}",
        "{\"version\":1,\"path\":\"/tmp/x\\u0001\",\"line\":1,\"col\":1}",
        "{\"version\":1,\"path\":\"/tmp/x\",\"line\":0,\"col\":1}",
        "{\"version\":1,\"path\":\"/tmp/x\",\"line\":1,\"col\":-2}",
        "{\"version\":1,\"path\":\"/tmp/x\",\"line\":999999999999,\"col\":1}",
        "{\"version\":1,\"path\":\"/tmp/x\",\"line\":1}",
    };
    for (size_t i = 0; i < sizeof bad_docs / sizeof bad_docs[0]; i++) {
        write_text_file(path, bad_docs[i]);
        memset(&got, 0x5a, sizeof got);
        CHECK(!ate_session_load_root(&got, root));
        CHECK(got.tab_count == 0 && got.active == 0 &&
              got.project[0] == '\0' && !got.sidebar);
    }

    /* Too many tabs in a v2 file fail closed. */
    {
        size_t n = 0;
        n += (size_t)snprintf(json + n, sizeof json - n,
                              "{\"version\":2,\"tabs\":[");
        for (int i = 0; i < ATE_SESSION_MAX_TABS + 1; i++) {
            if (i) json[n++] = ',';
            n += (size_t)snprintf(json + n, sizeof json - n,
                                  "{\"path\":\"/tmp/f%d\",\"line\":1,"
                                  "\"col\":1}",
                                  i);
        }
        snprintf(json + n, sizeof json - n, "],\"active\":0}");
        write_text_file(path, json);
        CHECK(!ate_session_load_root(&got, root));
    }

    /* An oversized path field (no truncation accepted). */
    {
        size_t n = 0;
        n += (size_t)snprintf(json + n, sizeof json - n,
                              "{\"version\":1,\"path\":\"/");
        for (int i = 0; i < 1100; i++) json[n++] = 'a';
        snprintf(json + n, sizeof json - n, "\",\"line\":1,\"col\":1}");
        write_text_file(path, json);
        CHECK(!ate_session_load_root(&got, root));
    }

    /* Oversized file and NUL bytes fail closed. */
    {
        size_t big = 70 * 1024;
        char *huge = malloc(big + 1);
        CHECK(huge != NULL);
        if (huge) {
            memset(huge, ' ', big);
            huge[big] = '\0';
            write_text_file(path, huge);
            CHECK(!ate_session_load_root(&got, root));
            free(huge);
        }
    }
    FILE *nf = fopen(path, "wb");
    if (nf) {
        const char nuldoc[] = "{\"version\":1,\"path\":\"/tmp/x\",\"line\":1,"
                              "\"col\":1}\0";
        fwrite(nuldoc, 1, sizeof nuldoc, nf);
        fclose(nf);
    }
    CHECK(!ate_session_load_root(&got, root));

    /* Bounded reader rejects files over the limit and NUL bytes. */
    write_text_file(path, "0123456789");
    char *data = NULL;
    CHECK(ate_file_read_bounded(path, 10, &data, NULL, NULL, 0) == 0);
    CHECK(data && !strcmp(data, "0123456789"));
    free(data);
    CHECK(ate_file_read_bounded(path, 5, &data, NULL, NULL, 0) != 0);

    ate_session_remove_root(root);
    CHECK(!ate_session_load_root(&got, root));
    snprintf(path, sizeof path, "%s/atlas-edit", root);
    rmdir(path);
    snprintf(path, sizeof path, "%s/nested", dir);
    rmdir(path);
    rmdir(dir);
}

static void test_extensions(void) {
    char tmpl[] = "/tmp/atlas-edit-ext-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;
    char rust[512], bad[512], host[512], note[512], gdir[512], legacy[512];
    snprintf(rust, sizeof rust, "%s/rust.ly", dir);
    snprintf(bad, sizeof bad, "%s/bad.ly", dir);
    snprintf(host, sizeof host, "%s/github.ly", dir);
    snprintf(note, sizeof note, "%s/notes.txt", dir);
    snprintf(legacy, sizeof legacy, "%s/legacy.ate", dir);
    char gfile2[600];
    write_text_file(rust,
                    "format=1\n"
                    "id=Rust\nname=Rust\nkind=language\n"
                    "extensions=.rs, RS\nfilenames=Makefile\n"
                    "line_comment=//\nblock_start=/*\nblock_end=*/\n"
                    "quotes=\"'\n"
                    "keywords=fn let mut if else return\n"
                    "types=u32 bool String\n");
    write_text_file(host,
                    "format=1\nid=github\nname=GitHub\nkind=host\n"
                    "hosts=github.com,www.github.com\n"
                    "repo_url=https://{host}/{owner}/{repo}\n"
                    "file_url=https://{host}/{owner}/{repo}/blob/{branch}/{path}#L{line}\n");
    write_text_file(note, "ignored\n");
    /* The old .ate suffix is no longer treated as an extension manifest. */
    write_text_file(legacy,
                    "format=1\nid=legacy\nname=Legacy\nkind=language\n"
                    "extensions=lg\nkeywords=old\n");

    AteExtensionRegistry reg;
    ate_ext_registry_init(&reg);
    char err[160] = "";
    CHECK(ate_ext_load_file(&reg, rust, err, sizeof err));
    CHECK(reg.count == 1);
    const AteExtension *e = ate_ext_at(&reg, 0);
    CHECK(e && e->kind == ATE_EXT_LANGUAGE);
    CHECK(e && !strcmp(e->id, "rust") && !strcmp(e->name, "Rust"));
    CHECK(e && ate_ext_has_token(e->extensions, "rs"));
    CHECK(e && ate_ext_has_token(e->extensions, "RS"));
    CHECK(e && !ate_ext_has_token(e->extensions, "py"));
    CHECK(ate_ext_find_id(&reg, "RUST") == e);

    write_text_file(bad, "id=bad\nname=Bad\n");
    CHECK(!ate_ext_load_file(&reg, bad, err, sizeof err));
    write_text_file(bad, "format=2\nid=bad\nkind=language\nextensions=x\n");
    CHECK(!ate_ext_load_file(&reg, bad, err, sizeof err));
    write_text_file(bad, "id=bad\nkind=language\n");
    CHECK(!ate_ext_load_file(&reg, bad, err, sizeof err));
    write_text_file(bad, "id=bad id\nkind=language\nextensions=x\n");
    CHECK(!ate_ext_load_file(&reg, bad, err, sizeof err));
    write_text_file(bad,
                    "id=bad\nkind=language\nextensions=x\nblock_start=/*\n");
    CHECK(!ate_ext_load_file(&reg, bad, err, sizeof err));
    write_text_file(bad, "id=bad\nkind=host\nhosts=x.com\n");
    CHECK(!ate_ext_load_file(&reg, bad, err, sizeof err));
    CHECK(reg.count == 1);

    CHECK(ate_ext_load_file(&reg, host, err, sizeof err));
    CHECK(reg.count == 2);
    const AteExtension *h = ate_ext_find_host(&reg, "GitHub.com");
    CHECK(h && h->kind == ATE_EXT_HOST && !strcmp(h->id, "github"));
    CHECK(ate_ext_find_host(&reg, "gitlab.com") == NULL);

    /* Same id overrides the earlier entry instead of duplicating it. */
    write_text_file(host,
                    "format=1\nid=github\nname=GH\nkind=host\n"
                    "hosts=github.com,gitlab.com\n"
                    "repo_url=https://{host}/{owner}/{repo}\n"
                    "file_url=https://{host}/{owner}/{repo}/x/{path}\n");
    CHECK(ate_ext_load_file(&reg, host, err, sizeof err));
    CHECK(reg.count == 2);
    CHECK(ate_ext_find_host(&reg, "gitlab.com") != NULL);
    CHECK(ate_ext_find_host(&reg, "gitlab.com")->name[0] == 'G');
    ate_ext_registry_free(&reg);

    /* Directory load skips malformed manifests and non-.ly files. */
    write_text_file(bad, "id=broken\nkind=nope\n");
    AteExtensionRegistry reg2;
    ate_ext_registry_init(&reg2);
    CHECK(ate_ext_load_dir(&reg2, dir) == 2);
    CHECK(reg2.count == 2);
    ate_ext_registry_free(&reg2);

    /* URL template expansion and percent-encoding. */
    char *u = ate_ext_expand_url(
        "https://{host}/{owner}/{repo}/blob/{branch}/{path}#L{line}",
        "github.com", "alice", "demo", "main", "src/a b.c", 42);
    CHECK(u && !strcmp(u,
                       "https://github.com/alice/demo/blob/main/src/a%20b.c#L42"));
    free(u);
    u = ate_ext_expand_url("https://{host}/{owner}/{repo}", "x", "g/sub", "r",
                           "", "", 0);
    CHECK(u && !strcmp(u, "https://x/g/sub/r"));
    free(u);
    CHECK(ate_ext_expand_url("https://x/{unknown}", "h", "o", "r", "", "", 0) ==
          NULL);

    /* Global registry drives the highlighter and comment prefix. */
    snprintf(gdir, sizeof gdir, "%s/global", dir);
    CHECK(mkdir(gdir, 0700) == 0);
    snprintf(gfile2, sizeof gfile2, "%s/rust.ly", gdir);
    write_text_file(gfile2,
                    "format=1\nid=rust\nname=Rust\nkind=language\n"
                    "extensions=rs\nfilenames=Makefile\n"
                    "line_comment=//\nblock_start=/*\nblock_end=*/\n"
                    "quotes=\"'\n"
                    "keywords=fn let mut return\n"
                    "types=u32 bool String\n");
    setenv("ATLAS_EDIT_EXTENSIONS", gdir, 1);
    ate_ext_reset_global();
    AteLang rl = ate_lang_from_path("/tmp/project/main.RS");
    CHECK(rl >= ATE_LANG_CUSTOM_BASE);
    CHECK(!strcmp(ate_lang_name(rl), "Rust"));
    CHECK(ate_lang_from_path("Makefile") == rl);
    CHECK(ate_lang_from_path("main.c") == ATE_LANG_C);
    CHECK(ate_lang_from_path("noext") == ATE_LANG_PLAIN);
    CHECK(!strcmp(ate_lang_line_comment(rl), "//"));
    CHECK(!strcmp(ate_lang_line_comment(ATE_LANG_PYTHON), "#"));
    CHECK(ate_lang_line_comment(ATE_LANG_PLAIN) == NULL);
    AteSpan sp[64];
    int state = 0;
    const char *ln = "fn main() let mut x = \"hi\"; // note";
    size_t sn = ate_highlight_line(rl, ln, strlen(ln), sp, 64, &state);
    CHECK(sn > 0);
    CHECK(count_spans(sp, sn, ATE_TOK_KEYWORD) == 3);
    CHECK(count_spans(sp, sn, ATE_TOK_STRING) == 1);
    CHECK(count_spans(sp, sn, ATE_TOK_COMMENT) == 1);
    state = 0;
    const char *blk1 = "/* start";
    sn = ate_highlight_line(rl, blk1, strlen(blk1), sp, 64, &state);
    CHECK(state == 1 && count_spans(sp, sn, ATE_TOK_COMMENT) == 1);
    const char *blk2 = "still */ fn x";
    sn = ate_highlight_line(rl, blk2, strlen(blk2), sp, 64, &state);
    CHECK(state == 0 && count_spans(sp, sn, ATE_TOK_COMMENT) == 1);
    CHECK(count_spans(sp, sn, ATE_TOK_KEYWORD) == 1);
    state = 0;
    const char *num = "let n = 42;";
    sn = ate_highlight_line(rl, num, strlen(num), sp, 64, &state);
    CHECK(count_spans(sp, sn, ATE_TOK_NUMBER) == 1);
    CHECK(count_spans(sp, sn, ATE_TOK_PUNCT) == 1);

    /* A block opener that extends the line-comment prefix, as in BloomX's
     * /// ... /// comments, must win over //. */
    snprintf(gfile2, sizeof gfile2, "%s/bloomx.ly", gdir);
    write_text_file(gfile2,
                    "format=1\nid=bloomx\nname=BloomX\nkind=language\n"
                    "extensions=bx\nline_comment=//\n"
                    "block_start=///\nblock_end=///\nquotes=\"\n"
                    "keywords=letx func cycle if else while each in true none\n"
                    "types=any int float str bool void list map\n"
                    "indent_guides=true\nindent_width=4\n"
                    "indent_guide_color=#3b4a63\n");
    ate_ext_reset_global();
    AteLang bl = ate_lang_from_path("/tmp/project/main.bx");
    CHECK(bl >= ATE_LANG_CUSTOM_BASE);
    CHECK(!strcmp(ate_lang_name(bl), "BloomX"));
    const AteExtension *bxe = ate_lang_extension(bl);
    CHECK(bxe != NULL);
    CHECK(bxe && bxe->indent_guides);
    CHECK(bxe && bxe->indent_width == 4);
    CHECK(bxe && bxe->indent_guide_color &&
          !strcmp(bxe->indent_guide_color, "#3b4a63"));
    CHECK(ate_lang_extension(ATE_LANG_C) == NULL);
    /* Invalid guide values are ignored; disabling guides is honoured. */
    snprintf(gfile2, sizeof gfile2, "%s/guides.ly", gdir);
    write_text_file(gfile2,
                    "format=1\nid=guides\nkind=language\nextensions=gx\n"
                    "indent_guides=off\nindent_width=99\n"
                    "indent_guide_color=red\n");
    ate_ext_reset_global();
    AteLang gl = ate_lang_from_path("x.gx");
    const AteExtension *ge = ate_lang_extension(gl);
    CHECK(ge != NULL && !ge->indent_guides);
    CHECK(ge && ge->indent_width == 0 && ge->indent_guide_color == NULL);
    state = 0;
    const char *bx1 = "/// multi";
    sn = ate_highlight_line(bl, bx1, strlen(bx1), sp, 64, &state);
    CHECK(state == 1 && count_spans(sp, sn, ATE_TOK_COMMENT) == 1);
    const char *bx2 = "still /// letx x: \"hi\" // note";
    sn = ate_highlight_line(bl, bx2, strlen(bx2), sp, 64, &state);
    CHECK(state == 0);
    CHECK(count_spans(sp, sn, ATE_TOK_COMMENT) == 2);
    CHECK(count_spans(sp, sn, ATE_TOK_KEYWORD) == 1);
    CHECK(count_spans(sp, sn, ATE_TOK_STRING) == 1);
    state = 0;
    const char *bx3 = "/// one line /// func f";
    sn = ate_highlight_line(bl, bx3, strlen(bx3), sp, 64, &state);
    CHECK(state == 0 && count_spans(sp, sn, ATE_TOK_COMMENT) == 1);
    CHECK(count_spans(sp, sn, ATE_TOK_KEYWORD) == 1);
    ate_ext_reset_global();
    unsetenv("ATLAS_EDIT_EXTENSIONS");

    remove_tree(dir);
}

static void test_git(void) {
    char tmpl[] = "/tmp/atlas-edit-git-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    if (!dir) return;
    char repo[512], meta[512], src[512], file[512], cfg[512], head[512];
    snprintf(repo, sizeof repo, "%s/repo", dir);
    snprintf(meta, sizeof meta, "%s/repo/.git", dir);
    snprintf(src, sizeof src, "%s/repo/src", dir);
    snprintf(file, sizeof file, "%s/repo/src/a b.c", dir);
    snprintf(cfg, sizeof cfg, "%s/repo/.git/config", dir);
    snprintf(head, sizeof head, "%s/repo/.git/HEAD", dir);
    CHECK(mkdir(repo, 0700) == 0);
    CHECK(mkdir(meta, 0700) == 0);
    CHECK(mkdir(src, 0700) == 0);
    write_text_file(file, "int x;\n");
    write_text_file(cfg,
                    "[core]\n\trepositoryformatversion = 0\n"
                    "[remote \"upstream\"]\n"
                    "\turl = https://example.com/up/stream.git\n"
                    "[remote \"origin\"]\n"
                    "\turl = git@github.com:alice/demo.git\n");
    write_text_file(head, "ref: refs/heads/feature/x\n");

    AteGitRepo r;
    CHECK(ate_git_repo_lookup(file, &r));
    CHECK(!strcmp(r.host, "github.com"));
    CHECK(!strcmp(r.owner, "alice"));
    CHECK(!strcmp(r.repo, "demo"));
    CHECK(!strcmp(r.branch, "feature/x"));
    CHECK(!strcmp(r.remote_url, "git@github.com:alice/demo.git"));
    CHECK(strstr(r.root, "/repo") != NULL);
    char rel[256] = "";
    CHECK(ate_git_file_rel(&r, file, rel, sizeof rel));
    CHECK(!strcmp(rel, "src/a b.c"));
    char outside[512];
    snprintf(outside, sizeof outside, "%s/outside.txt", dir);
    write_text_file(outside, "x");
    CHECK(!ate_git_file_rel(&r, outside, rel, sizeof rel));

    AteGitRepo rd;
    CHECK(ate_git_repo_lookup(repo, &rd));
    CHECK(!strcmp(rd.repo, "demo"));

    /* Detached HEAD falls back to the commit id. */
    write_text_file(head, "0123456789abcdef0123456789abcdef01234567\n");
    CHECK(ate_git_repo_lookup(file, &r));
    CHECK(!strcmp(r.branch, "0123456789abcdef0123456789abcdef01234567"));

    /* Linked worktree: .git file + commondir config lookup. */
    char wt[512], wtgitfile[512], store[512], gwork[512], wtmeta[512];
    char storecfg[512], storehead[512], commondir[512], wtfile[512];
    snprintf(wt, sizeof wt, "%s/wt", dir);
    snprintf(wtgitfile, sizeof wtgitfile, "%s/wt/.git", dir);
    snprintf(store, sizeof store, "%s/store.git", dir);
    snprintf(gwork, sizeof gwork, "%s/store.git/worktrees", dir);
    snprintf(wtmeta, sizeof wtmeta, "%s/store.git/worktrees/wt", dir);
    snprintf(storecfg, sizeof storecfg, "%s/store.git/config", dir);
    snprintf(storehead, sizeof storehead, "%s/store.git/worktrees/wt/HEAD", dir);
    snprintf(commondir, sizeof commondir, "%s/store.git/worktrees/wt/commondir",
             dir);
    snprintf(wtfile, sizeof wtfile, "%s/wt/src/w.c", dir);
    CHECK(mkdir(wt, 0700) == 0);
    CHECK(mkdir(store, 0700) == 0);
    CHECK(mkdir(gwork, 0700) == 0);
    CHECK(mkdir(wtmeta, 0700) == 0);
    char wtg[512];
    snprintf(wtg, sizeof wtg, "%s/wt/src", dir);
    CHECK(mkdir(wtg, 0700) == 0);
    write_text_file(wtfile, "int y;\n");
    char gline[600];
    snprintf(gline, sizeof gline, "gitdir: %s\n", wtmeta);
    write_text_file(wtgitfile, gline);
    write_text_file(commondir, "../..\n");
    write_text_file(storecfg,
                    "[remote \"origin\"]\n"
                    "\turl = https://gitlab.com/group/sub/proj.git\n");
    write_text_file(storehead, "ref: refs/heads/main\n");
    AteGitRepo rw;
    CHECK(ate_git_repo_lookup(wtfile, &rw));
    CHECK(!strcmp(rw.host, "gitlab.com"));
    CHECK(!strcmp(rw.owner, "group/sub"));
    CHECK(!strcmp(rw.repo, "proj"));
    CHECK(!strcmp(rw.branch, "main"));
    CHECK(strstr(rw.root, "/wt") != NULL);

    /* Remote URL parsing forms. */
    char h[128], o[256], rp[128];
    CHECK(ate_git_parse_remote("https://github.com/owner/repo.git", h,
                               sizeof h, o, sizeof o, rp, sizeof rp));
    CHECK(!strcmp(h, "github.com") && !strcmp(o, "owner") &&
          !strcmp(rp, "repo"));
    CHECK(ate_git_parse_remote("https://user:pass@gitlab.com/group/sub/proj.git",
                               h, sizeof h, o, sizeof o, rp, sizeof rp));
    CHECK(!strcmp(h, "gitlab.com") && !strcmp(o, "group/sub") &&
          !strcmp(rp, "proj"));
    CHECK(ate_git_parse_remote("ssh://git@example.org:2222/team/tool", h,
                               sizeof h, o, sizeof o, rp, sizeof rp));
    CHECK(!strcmp(h, "example.org") && !strcmp(o, "team") &&
          !strcmp(rp, "tool"));
    CHECK(ate_git_parse_remote("git@github.com:alice/demo.git/", h, sizeof h,
                               o, sizeof o, rp, sizeof rp));
    CHECK(!strcmp(h, "github.com") && !strcmp(o, "alice") &&
          !strcmp(rp, "demo"));
    CHECK(!ate_git_parse_remote("not a url", h, sizeof h, o, sizeof o, rp,
                                sizeof rp));
    CHECK(!ate_git_parse_remote("", h, sizeof h, o, sizeof o, rp, sizeof rp));

    /* Not a repository. */
    AteGitRepo rn;
    CHECK(!ate_git_repo_lookup(outside, &rn));

    remove_tree(dir);
}

int main(void) {
    test_buffer_editing();
    test_utf8();
    test_file_io();
    test_highlight();
    test_status();
    test_search();
    test_mesh();
    test_json();
    test_project();
    test_session();
    test_git();
    test_extensions();
    printf("atlas-edit core tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
