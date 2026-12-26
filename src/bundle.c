/*
 * bundle.c - building a Lube program into a standalone executable.
 *
 *   lube --build app.lube -o app
 *
 * copies the interpreter itself and appends the program: app.lube and every
 * file it imports (found by checking each one, so a program with errors does
 * not build). The result runs on its own, without Lube installed:
 *
 *   [the lube executable] [payload] [trailer]
 *   payload:  u32 file count, then for each file
 *             u32 path length, path, u32 text length, text;
 *             then, built with --small, u32 length and the files compiled
 *             (image.c), which it runs (it has no compiler)
 *   trailer:  u64 payload length, then the 8 bytes "LUBEPACK"
 *
 * Numbers are little-endian. The first file is the program; paths are
 * relative to its folder, as imports compute them. At startup, lube looks
 * for the trailer at the end of its own file and, when it is there, runs the
 * packed program with every command-line argument in `args`.
 */
#if defined(__unix__) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L  /* chmod under -std=c99 */
#endif
#include "lube.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__unix__) || defined(__APPLE__)
#include <fcntl.h>
#include <sys/stat.h>  /* chmod: the executable bit */
#include <unistd.h>
#elif defined(_WIN32)
#include <process.h>
#endif

static const char MAGIC[8] = {'L', 'U', 'B', 'E', 'P', 'A', 'C', 'K'};
#define TRAILER 16

#ifndef LUBE_RUNTIME  /* (building: not in a program built with --small) */
static void put_u32(StrBuf *sb, size_t n) {
    for (int i = 0; i < 4; i++) sb_putc(sb, (char)((n >> (8 * i)) & 0xff));
}

static unsigned long build_pid(void) {
#ifdef _WIN32
    return (unsigned long)_getpid();
#else
    return (unsigned long)getpid();
#endif
}
#endif

static uint64_t get_uint(const unsigned char *p, int bytes) {
    uint64_t n = 0;
    for (int i = bytes - 1; i >= 0; i--) n = (n << 8) | p[i];
    return n;
}

/* The path of the running executable: Linux's /proc/self/exe, or argv[0]
 * (as given, or found on PATH); Windows says where it is. NULL when it
 * cannot be found. */
static char *find_self(const char *argv0) {
#ifdef _WIN32
    (void)argv0;
    return os_self_path();
#else
    FILE *f;
#ifdef __linux__
    f = fopen("/proc/self/exe", "rb");
    if (f) {
        fclose(f);                              /* LCOV_EXCL_START: Linux only */
        return xstrndup("/proc/self/exe", 14);
    }                                           /* LCOV_EXCL_STOP */
#endif
    if (!argv0) return NULL;  /* LCOV_EXCL_LINE: argc == 0 */
    if (strchr(argv0, '/')) return xstrndup(argv0, strlen(argv0));
    const char *dirs = getenv("PATH");
    StrBuf path;
    sb_init(&path);
    while (dirs && *dirs) {
        const char *end = strchr(dirs, ':');
        size_t n = end ? (size_t)(end - dirs) : strlen(dirs);
        path.len = 0;
        sb_putn(&path, n ? dirs : ".", n ? n : 1);
        sb_putc(&path, '/');
        sb_puts(&path, argv0);
        if ((f = fopen(path.data, "rb"))) {
            fclose(f);
            return path.data;
        }
        dirs = end ? end + 1 : NULL;
    }
    sb_free(&path);
    return NULL;
#endif
}

/* ---------- building ---------- */
#ifndef LUBE_RUNTIME

typedef struct {
    char **keys;     /* each file's name in the bundle, as the program's imports compute it */
    char **texts;
    size_t *lens;
    int count, cap;
    const char *dir; /* the program's folder, where relative names are read from */
    size_t dirlen;
    char **plugins;  /* the plugins it imports */
    int nplugins;
} Files;

static int add_file(Interp *I, Files *fs, const char *key, const char *real, const char *importer, const char *rel);

/* Adds every file of package pkg (imported by `importer`), named in the
 * bundle by the package's folder: a/b/file.lube, as it is looked up. */
static int add_package(Interp *I, Files *fs, const char *pkg, const char *importer) {
    StrBuf folder, key, real;
    sb_init(&folder);
    ObjString *name = lube_intern(I, pkg, strlen(pkg));
    if (!lube_find_package(I, name, &folder)) {  /* no folder: a plugin (found when the import was checked) */
        sb_free(&folder);
        for (int i = 0; i < fs->nplugins; i++)
            if (!strcmp(fs->plugins[i], pkg)) return 0;
        fs->plugins = xrealloc(fs->plugins, sizeof(char *) * (size_t)(fs->nplugins + 1));
        fs->plugins[fs->nplugins++] = xstrndup(pkg, strlen(pkg));
        int nreq;  /* and the plugins it uses (nn uses array) */
        char **req = lube_plugin_requires(I, name, &nreq);
        for (int i = 0; i < nreq; i++) add_package(I, fs, req[i], importer);
        return 0;
    }
    int n, status = 0;
    char **files = lube_package_files(I, folder.data, &n);
    for (int i = 0; i < n; i++) {
        sb_init(&key);
        sb_init(&real);
        for (const char *p = pkg; *p; p++) sb_putc(&key, *p == '.' ? '/' : *p);
        sb_printf(&key, "/%s", files[i]);
        sb_printf(&real, "%s/%s", folder.data, files[i]);
        if (!status) status = add_file(I, fs, key.data, real.data, importer, pkg);
        sb_free(&key);
        sb_free(&real);
        free(files[i]);
    }
    free(files);
    sb_free(&folder);
    return status;
}

/* Reads and checks the file named `key` (read from `real`, or from the
 * program's folder), then adds it and the modules and packages it imports.
 * (importer, rel): who imported it, for the message if missing. */
static int add_file(Interp *I, Files *fs, const char *key, const char *real, const char *importer, const char *rel) {
    for (int i = 0; i < fs->count; i++)
        if (!strcmp(fs->keys[i], key)) return 0;  /* already packed */
    StrBuf path;
    sb_init(&path);
    if (real) {
        sb_puts(&path, real);
    } else {
        if (key[0] != '/') sb_putn(&path, fs->dir, fs->dirlen);
        sb_puts(&path, key);
    }
    size_t len;
    char *text = read_file(path.data, &len);
    if (!text) {
        if (importer) fprintf(stderr, "lube: cannot build: '%s' (imported by %s) not found\n", rel, importer);
        else fprintf(stderr, "lube: cannot open file '%s'\n", path.data);
        sb_free(&path);
        return 66;
    }
    if (fs->count == fs->cap) {
        fs->cap = fs->cap ? fs->cap * 2 : 8;
        fs->keys = xrealloc(fs->keys, sizeof(char *) * (size_t)fs->cap);
        fs->texts = xrealloc(fs->texts, sizeof(char *) * (size_t)fs->cap);
        fs->lens = xrealloc(fs->lens, sizeof(size_t) * (size_t)fs->cap);
    }
    int me = fs->count++;
    fs->keys[me] = xstrndup(key, strlen(key));
    fs->texts[me] = text;
    fs->lens[me] = len;

    ObjList *found = new_list();
    I->imports_found = found;
    int status = lube_check_source(I, lube_add_source(I, path.data, xstrndup(text, len), len));
    I->imports_found = NULL;
    for (size_t i = 0; i < found->count && status == 0; i++) {
        const char *what = AS_STRING(found->items[i])->chars;
        if (what[0] == '\x01') {  /* a package */
            status = add_package(I, fs, what + 1, path.data);
            continue;
        }
        StrBuf sub, sub_real;
        sb_init(&sub);
        sb_init(&sub_real);
        lube_module_path(&sub, fs->keys[me], what);
        if (real) lube_module_path(&sub_real, path.data, what);
        status = add_file(I, fs, sub.data, real ? sub_real.data : NULL, path.data, what);
        sb_free(&sub_real);
        sb_free(&sub);
    }
    release(OBJ_VAL(found));
    sb_free(&path);
    return status;
}

/* lube --build: the program, packed after a copy of this lube; native: after
 * a lube compiled for it, with machine code for the functions that can have
 * it (native.c). */
int lube_build(Interp *I, const char *argv0, const char *main_path, const char *out_path, int flags) {
    int native = flags != 0;  /* (compiled from Lube's sources, for this program: native, small, or both) */
    Files fs = {0};
    const char *slash = strrchr(main_path, '/');
    fs.dir = main_path;
    fs.dirlen = slash ? (size_t)(slash - main_path + 1) : 0;
    if (!I->root) I->root = slash ? xstrndup(main_path, (size_t)(slash - main_path)) : xstrndup(".", 1);
    int status = add_file(I, &fs, main_path + fs.dirlen, NULL, NULL, NULL);
    StrBuf compiled;  /* temporary output path before atomic rename into out_path */
    sb_init(&compiled);
    sb_printf(&compiled, "%s.tmp.%lu", out_path, build_pid());
#ifdef _WIN32
    sb_puts(&compiled, ".exe");
#endif
    StrBuf image;  /* --small: the files compiled */
    sb_init(&image);
    int *inside = xmalloc(sizeof(int) * (size_t)(fs.nplugins + 1));  /* which plugins went inside it */
    for (int i = 0; i < fs.nplugins; i++) inside[i] = 0;
    if (native && !status)
        status = lube_native_build(I, fs.count, fs.keys, fs.texts, fs.lens, argv0, compiled.data, flags, &image,
                                   fs.plugins, fs.nplugins, inside);
    size_t exe_len = 0;
    FILE *cf = !status && native ? fopen(compiled.data, "rb") : NULL;
    if (cf) {
        fseek(cf, 0, SEEK_END);
        long sz = ftell(cf);
        exe_len = sz > 0 ? (size_t)sz : 0;
        fclose(cf);
    }
    char *self = !status && !native ? find_self(argv0) : NULL;
    char *exe = self ? read_file(self, &exe_len) : NULL;
    if (!status && !native && !exe) {
        fprintf(stderr, "lube: cannot build: cannot read the lube executable itself (run lube with its full path)\n");
        status = 70;
    }
    if (!status) {
        StrBuf payload;
        sb_init(&payload);
        int ok;
        if (native) {
#ifdef _WIN32
            remove(out_path);
#endif
            ok = rename(compiled.data, out_path) == 0;
        } else {
            put_u32(&payload, (size_t)fs.count);
            for (int i = 0; i < fs.count; i++) {
                put_u32(&payload, strlen(fs.keys[i]));
                sb_puts(&payload, fs.keys[i]);
                put_u32(&payload, fs.lens[i]);
                sb_putn(&payload, fs.texts[i], fs.lens[i]);
            }
            size_t size = payload.len;  /* (a built program never builds, so exe is plain lube) */
            for (int i = 0; i < 8; i++) sb_putc(&payload, (char)((size >> (8 * i)) & 0xff));
            sb_putn(&payload, MAGIC, 8);
            FILE *out = fopen(compiled.data, "wb");
            ok = out && fwrite(exe, 1, exe_len, out) == exe_len && fwrite(payload.data, 1, payload.len, out) == payload.len;
            if (out && fclose(out)) ok = 0;  /* LCOV_EXCL_LINE: a full disk */
#if defined(__unix__) || defined(__APPLE__)
            if (ok) chmod(compiled.data, 0755);
#endif
#ifdef _WIN32
            if (ok) remove(out_path);
#endif
            if (ok) ok = rename(compiled.data, out_path) == 0;
        }
        if (ok) {
#if defined(__unix__) || defined(__APPLE__)
            int fd = open(out_path, O_RDONLY);
            if (fd >= 0) { (void)fsync(fd); close(fd); }
            StrBuf odir;
            sb_init(&odir);
            const char *osl = strrchr(out_path, '/');
            if (osl) sb_putn(&odir, out_path, (size_t)(osl - out_path + 1)); else sb_puts(&odir, ".");
            int dfd = open(odir.data, O_RDONLY);
            if (dfd >= 0) { (void)fsync(dfd); close(dfd); }
            sb_free(&odir);
#endif
            printf("built %s: %d file%s, %lu bytes\n", out_path, fs.count, fs.count == 1 ? "" : "s",
                   (unsigned long)(exe_len + payload.len));
            StrBuf copied;  /* the plugins that stay files: next to it, where it finds them */
            sb_init(&copied);
            for (int i = 0; i < fs.nplugins && !status; i++) {
                int r = inside[i] ? 1 : lube_plugin_copy(I, lube_intern(I, fs.plugins[i], strlen(fs.plugins[i])), out_path, &copied);
                if (r == 0) printf("  and its plugin %s: %s, next to it\n", fs.plugins[i], copied.data);
                if (r < 0) status = 73;  /* LCOV_EXCL_LINE: a full disk */
            }
            sb_free(&copied);
        } else {
            fprintf(stderr, "lube: cannot write '%s'\n", out_path);
            status = 73;
        }
        sb_free(&payload);
    }
    for (int i = 0; i < fs.count; i++) {
        free(fs.keys[i]);
        free(fs.texts[i]);
    }
    free(fs.keys);
    free(fs.texts);
    free(fs.lens);
    for (int i = 0; i < fs.nplugins; i++) free(fs.plugins[i]);
    free(fs.plugins);
    free(inside);
    remove(compiled.data);
    sb_free(&compiled);
    free(self);
    free(exe);
    sb_free(&image);
    return status;
}
#endif

/* ---------- running a built program ---------- */

/* Reads one length-prefixed piece of the payload at *p, if it fits. */
static int take(const unsigned char **p, const unsigned char *end, const char **s, size_t *len) {
    if (end - *p < 4) return 0;
    size_t n = get_uint(*p, 4);
    if (n > (size_t)(end - *p - 4)) return 0;
    *s = (const char *)*p + 4;
    *len = n;
    *p += 4 + n;
    return 1;
}

/* When this executable carries a program, runs it and returns its exit
 * status; otherwise returns -1. */
int lube_run_bundle(Interp *I, const char *argv0, int argc, char **argv) {
    unsigned char tail[512];
    const unsigned char *payload = NULL;
    unsigned char *owned = NULL;
    size_t size = 0;
    if (lube_embedded_size) {
        payload = lube_embedded_payload;
        size = lube_embedded_size;
    } else {
        char *self = find_self(argv0);
#ifdef _WIN32
        (void)tail;
        FILE *f = self ? fopen(self, "rb") : NULL;
        free(self);
        if (!f) return -1;
        unsigned char trailer[TRAILER];
        if (!fseek(f, -TRAILER, SEEK_END) && fread(trailer, 1, TRAILER, f) == TRAILER && !memcmp(trailer + 8, MAGIC, 8)) {
            uint64_t raw_size = get_uint(trailer, 8);
            size = raw_size <= (uint64_t)lube_max_bytes ? (size_t)raw_size : 0;
            owned = raw_size <= (uint64_t)lube_max_bytes ? malloc(size ? size : 1) : NULL;
            if (owned && (fseek(f, -(long)(TRAILER + size), SEEK_END) || fread(owned, 1, size, f) != size)) {
                free(owned);
                owned = NULL;
            }
        }
        fclose(f);
        payload = owned;
#else
        int fd = self ? open(self, O_RDONLY) : -1;
        free(self);
        if (fd < 0) return -1;
        off_t end_off = lseek(fd, 0, SEEK_END);
        size_t tail_n = end_off > (off_t)sizeof tail ? sizeof tail : (end_off > 0 ? (size_t)end_off : 0);
        if (tail_n >= TRAILER && pread(fd, tail, tail_n, end_off - (off_t)tail_n) == (ssize_t)tail_n &&
            !memcmp(tail + tail_n - 8, MAGIC, 8)) {
            uint64_t raw_size = get_uint(tail + tail_n - TRAILER, 8);
            if (raw_size <= (uint64_t)(tail_n - TRAILER)) {
                size = (size_t)raw_size;
                payload = tail + tail_n - TRAILER - size;
            } else if (raw_size <= (uint64_t)lube_max_bytes) {
                size = (size_t)raw_size;
                owned = malloc(size ? size : 1);
                if (owned && pread(fd, owned, size, end_off - TRAILER - (off_t)size) != (ssize_t)size) {
                    free(owned);  /* LCOV_EXCL_START: a damaged executable */
                    owned = NULL;
                }                 /* LCOV_EXCL_STOP */
                payload = owned;
            }
        }
        close(fd);
#endif
        if (!payload) return -1;
    }

    /* unpack: the files go into I->bundle, the first one is the program */
    I->bundle = new_map();
    const unsigned char *p = payload + (size >= 4 ? 4 : size), *end = payload + size;
    size_t count = size >= 4 ? get_uint(payload, 4) : 0;
    const char *fpath = NULL, *ftext = NULL;
    size_t fplen = 0, ftlen = 0;
    for (size_t i = 0; i < count; i++) {
        const char *path, *text;
        size_t plen, tlen;
        if (!take(&p, end, &path, &plen) || !take(&p, end, &text, &tlen)) {  /* LCOV_EXCL_START: truncated bundle */
            fpath = NULL;
            break;
        }  /* LCOV_EXCL_STOP */
        if (i == 0) {
            fpath = path;
            fplen = plen;
            ftext = text;
            ftlen = tlen;
            if (count == 1 && lube_embedded_size && !lube_name_used("spawn") && !lube_name_used("parallel_map")) break;
        }
        map_set(I->bundle, OBJ_VAL(new_string(path, plen)), OBJ_VAL(new_string(text, tlen)));
    }
    const char *image;
    size_t ilen;
    static const unsigned char *kept;  /* (the files compiled: for as long as the program runs, in every isolate) */
    if (!kept && take(&p, end, &image, &ilen)) {
        if (lube_embedded_size) {
            kept = (const unsigned char *)image;
        } else {                                             /* LCOV_EXCL_START: non-embedded image payload */
            unsigned char *copy = xmalloc(ilen ? ilen : 1);
            if (ilen) memcpy(copy, image, ilen);
            kept = copy;
        }                                                    /* LCOV_EXCL_STOP */
        lube_image_set(kept, ilen);
    }
    if (!fpath) {  /* LCOV_EXCL_START: a damaged executable */
        free(owned);
        fprintf(stderr, "lube: this executable's program is damaged\n");
        return 70;
    }              /* LCOV_EXCL_STOP */

    if (argc > 1 || lube_name_used("args")) {
        ObjList *args = new_list();
        for (int i = 1; i < argc; i++) list_push(args, OBJ_VAL(new_string(argv[i], strlen(argv[i]))));
        lube_define(I, "args", OBJ_VAL(args));
    }
    char *pstr = xstrndup(fpath, fplen), *tstr = xstrndup(ftext, ftlen);
    free(owned);
    Source *src = lube_add_source(I, pstr, tstr, ftlen);
    free(pstr);
    return lube_run_source(I, src, 0);
}
