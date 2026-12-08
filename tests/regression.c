#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "counter.h"

typedef struct child {
    pid_t pid;
    int out_fd, err_fd;
} child;

typedef struct result {
    int code;
    char *out, *err;
    size_t len;
} result;

static const char *server, *editor, *test_name = "setup";
static char directory[PATH_MAX], data_path[PATH_MAX], lock_path[PATH_MAX];
static int directory_created, cleanup_failed;
static child children[32];

static void fail(const char *condition, int line) {
    fprintf(stderr, "%s:%d: %s (errno=%d: %s)\n",
            test_name, line, condition, errno, strerror(errno));
    exit(EXIT_FAILURE);
}

#define CHECK(condition) do { if (!(condition)) fail(#condition, __LINE__); } while (0)

static double now(void) {
    struct timespec t;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &t) == 0);
    return t.tv_sec + t.tv_nsec / 1000000000.0;
}

static void pause_ms(long ms) {
    struct timespec t = {ms / 1000, (ms % 1000) * 1000000};
    while (nanosleep(&t, &t)) CHECK(errno == EINTR);
}

static void cleanup_error(const char *operation) {
    perror(operation);
    cleanup_failed = 1;
}

static void cleanup(void) {
    for (size_t i = 0; i < sizeof(children) / sizeof(*children); ++i) {
        child *c = &children[i];
        if (c->pid > 0) {
            if (kill(c->pid, SIGKILL) && errno != ESRCH) cleanup_error("kill test child");
            pid_t n;
            do { n = waitpid(c->pid, NULL, 0); } while (n < 0 && errno == EINTR);
            if (n < 0) cleanup_error("reap test child");
            c->pid = 0;
        }
        if (c->out_fd >= 0 && close(c->out_fd)) cleanup_error("close captured stdout");
        if (c->err_fd >= 0 && close(c->err_fd)) cleanup_error("close captured stderr");
        c->out_fd = c->err_fd = -1;
    }
    if (!directory_created) return;
    DIR *dir = opendir(directory);
    if (dir) {
        struct dirent *entry;
        for (;;) {
            errno = 0;
            entry = readdir(dir);
            if (!entry) {
                if (errno) cleanup_error("read test directory");
                break;
            }
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
            char path[PATH_MAX];
            int n = snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
            if (n < 0 || (size_t)n >= sizeof(path)) {
                fprintf(stderr, "test cleanup path is too long\n");
                cleanup_failed = 1;
                continue;
            }
            struct stat st;
            if (lstat(path, &st)) cleanup_error("stat test data");
            else if (S_ISDIR(st.st_mode)) {
                if (rmdir(path)) cleanup_error("remove test subdirectory");
            } else if (unlink(path)) cleanup_error("remove test data");
        }
        if (closedir(dir)) cleanup_error("close test directory");
    } else cleanup_error("open test directory");
    if (rmdir(directory)) cleanup_error("remove test directory");
    directory_created = 0;
}

static void setup(void) {
    const char *tmp = getenv("TMPDIR");
    if (!tmp) tmp = "/tmp";
    int n = snprintf(directory, sizeof(directory), "%s/cmoe-regression.XXXXXX", tmp);
    CHECK(n > 0 && (size_t)n < sizeof(directory));
    CHECK(mkdtemp(directory) != NULL);
    directory_created = 1;
    n = snprintf(data_path, sizeof(data_path), "%s/dat.sp", directory);
    CHECK(n > 0 && (size_t)n < sizeof(data_path));
    n = snprintf(lock_path, sizeof(lock_path), "%s.lock", data_path);
    CHECK(n > 0 && (size_t)n < sizeof(lock_path));
}

static void write_all(int fd, const void *data, size_t len) {
    const char *p = data;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n < 0 && errno == EINTR) continue;
        CHECK(n > 0);
        p += n;
        len -= (size_t)n;
    }
}

static int temp_fd(void) {
    char path[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/capture.XXXXXX", directory);
    CHECK(n > 0 && (size_t)n < sizeof(path));
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    CHECK(unlink(path) == 0);
    CHECK(fcntl(fd, F_SETFD, FD_CLOEXEC) == 0);
    return fd;
}

static char *read_capture(int fd, size_t *len) {
    struct stat st;
    CHECK(fstat(fd, &st) == 0);
    CHECK(st.st_size >= 0 && (uintmax_t)st.st_size < SIZE_MAX);
    *len = (size_t)st.st_size;
    char *buf = malloc(*len + 1);
    CHECK(buf != NULL);
    size_t offset = 0;
    while (offset < *len) {
        /* pread must not rewind a child's shared stdout file description. */
        ssize_t n = pread(fd, buf + offset, *len - offset, (off_t)offset);
        if (n < 0 && errno == EINTR) continue;
        CHECK(n > 0);
        offset += (size_t)n;
    }
    buf[*len] = '\0';
    return buf;
}

static char *read_data(size_t *len) {
    int fd = open(data_path, O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0);
    char *data = read_capture(fd, len);
    CHECK(close(fd) == 0);
    return data;
}

static void write_data(const void *data, size_t len) {
    int fd = open(data_path, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    CHECK(fd >= 0);
    write_all(fd, data, len);
    CHECK(close(fd) == 0);
}

static size_t encode(unsigned char *buf, const char *name, uint32_t count) {
    size_t len = strlen(name), pos = 0;
    CHECK(len < COUNTER_NAME_LEN);
    buf[pos++] = sizeof(counter_t);
    buf[pos++] = COUNTER_NAME_LEN;
    buf[pos++] = (unsigned char)len;
    memcpy(buf + pos, name, len);
    pos += len;
    buf[pos++] = sizeof(count);
    const unsigned char *p = (const unsigned char *)&count;
    len = sizeof(count);
    while (len && !p[len - 1]) --len;
    buf[pos++] = (unsigned char)len;
    memcpy(buf + pos, p, len);
    return pos + len;
}

static void fixture(const counter_t *items, size_t len) {
    int fd = open(data_path, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    CHECK(fd >= 0);
    for (size_t i = 0; i < len; ++i) {
        unsigned char buf[80];
        size_t size = encode(buf, items[i].name, items[i].count);
        write_all(fd, buf, size);
    }
    CHECK(close(fd) == 0);
}

static uint32_t decode_num(const unsigned char *data, size_t len, size_t *pos) {
    uint32_t value = 0;
    for (unsigned shift = 0; shift < 35; shift += 7) {
        CHECK(*pos < len);
        unsigned c = data[(*pos)++];
        CHECK(shift < 28 || !(c & 0xf0));
        value |= (uint32_t)(c & 127) << shift;
        if (!(c & 128)) return value;
    }
    CHECK(0);
    return 0;
}

static counter_t *load_items(size_t *count) {
    size_t len;
    unsigned char *data = (unsigned char *)read_data(&len);
    size_t capacity = len / 5 + 1;
    CHECK(capacity <= SIZE_MAX / sizeof(counter_t));
    counter_t *items = calloc(capacity, sizeof(*items));
    CHECK(items != NULL);
    size_t pos = 0;
    *count = 0;
    while (pos < len) {
        CHECK(*count < capacity);
        counter_t *item = &items[(*count)++];
        CHECK(decode_num(data, len, &pos) == sizeof(*item));
        CHECK(decode_num(data, len, &pos) == COUNTER_NAME_LEN);
        uint32_t size = decode_num(data, len, &pos);
        CHECK(size > 0 && size < COUNTER_NAME_LEN && size <= len - pos);
        CHECK(memchr(data + pos, 0, size) == NULL);
        memcpy(item->name, data + pos, size);
        pos += size;
        CHECK(decode_num(data, len, &pos) == sizeof(item->count));
        size = decode_num(data, len, &pos);
        CHECK(size <= sizeof(item->count) && size <= len - pos);
        memcpy(&item->count, data + pos, size);
        pos += size;
    }
    free(data);
    return items;
}

static void expect_items(const counter_t *expected, size_t len) {
    size_t count;
    counter_t *items = load_items(&count);
    CHECK(count == len);
    for (size_t i = 0; i < len; ++i) {
        size_t matches = 0;
        for (size_t j = 0; j < count; ++j) {
            if (!strcmp(expected[i].name, items[j].name)) {
                CHECK(expected[i].count == items[j].count);
                ++matches;
            }
        }
        CHECK(matches == 1);
    }
    free(items);
}

static void expect_bytes(const void *expected, size_t size) {
    size_t len;
    char *data = read_data(&len);
    CHECK(len == size && !memcmp(expected, data, len));
    free(data);
}

static int has_temps(void) {
    DIR *dir = opendir(directory);
    CHECK(dir != NULL);
    int found = 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (!strncmp(entry->d_name, "dat.sp.tmp.", 11)) found = 1;
    }
    CHECK(closedir(dir) == 0);
    return found;
}

static child *spawn(int is_server, const char *text, int input_fd, int output_fd, int limit_write) {
    child *c = NULL;
    for (size_t i = 0; i < sizeof(children) / sizeof(*children); ++i) {
        if (!children[i].pid && children[i].out_fd < 0) {
            c = &children[i];
            break;
        }
    }
    CHECK(c != NULL);
    c->out_fd = temp_fd();
    c->err_fd = temp_fd();
    int input = input_fd >= 0 ? dup(input_fd) : temp_fd();
    CHECK(input >= 0);
    CHECK(fcntl(input, F_SETFD, FD_CLOEXEC) == 0);
    if (input_fd < 0) {
        if (!is_server) write_all(input, text, strlen(text));
        CHECK(lseek(input, 0, SEEK_SET) == 0);
    }
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        if (dup2(input, STDIN_FILENO) < 0 ||
            dup2(output_fd >= 0 ? output_fd : c->out_fd, STDOUT_FILENO) < 0 ||
            dup2(c->err_fd, STDERR_FILENO) < 0 ||
            setenv("DATFILE", data_path, 1) || setenv("TOKEN", "test-token", 1) ||
            signal(SIGPIPE, SIG_DFL) == SIG_ERR) {
            perror("prepare child");
            _exit(127);
        }
        if (limit_write) {
            struct rlimit limit = {1, 1};
            if (signal(SIGXFSZ, SIG_IGN) == SIG_ERR || setrlimit(RLIMIT_FSIZE, &limit)) {
                perror("set write limit");
                _exit(127);
            }
        }
        if (is_server) execl(server, server, "GET", text, (char *)NULL);
        else execl(editor, editor, data_path, (char *)NULL);
        perror("exec");
        _exit(127);
    }
    c->pid = pid;
    CHECK(close(input) == 0);
    return c;
}

static int still_running(child *c) {
    int status;
    pid_t n;
    do { n = waitpid(c->pid, &status, WNOHANG); } while (n < 0 && errno == EINTR);
    CHECK(n >= 0);
    if (n) c->pid = 0;
    return n == 0;
}

static result finish(child *c) {
    int status;
    double deadline = now() + 15;
    for (;;) {
        pid_t n = waitpid(c->pid, &status, WNOHANG);
        if (n < 0 && errno == EINTR) continue;
        CHECK(n >= 0);
        if (n) break;
        CHECK(now() < deadline);
        pause_ms(1);
    }
    c->pid = 0;
    result r;
    r.code = WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
    r.out = read_capture(c->out_fd, &r.len);
    size_t err_len;
    r.err = read_capture(c->err_fd, &err_len);
    CHECK(close(c->out_fd) == 0 && close(c->err_fd) == 0);
    c->out_fd = c->err_fd = -1;
    return r;
}

static void release(result *r) {
    free(r->out);
    free(r->err);
}

static void check_response(const result *r, unsigned status) {
    if ((r->code == 0) != (status == 200)) fprintf(stderr, "%s\n", r->err);
    CHECK((r->code == 0) == (status == 200) && r->code >= 0);
    CHECK(r->len >= sizeof(uint32_t));
    uint32_t len;
    memcpy(&len, r->out, sizeof(len));
    CHECK(len == r->len - sizeof(len));
    char expected[32];
    int n = snprintf(expected, sizeof(expected), "HTTP/1.0 %u ", status);
    CHECK(n > 0 && (size_t)n < sizeof(expected));
    const char *payload = r->out + sizeof(len);
    CHECK(len >= (size_t)n && !memcmp(payload, expected, (size_t)n));
    const char *end = strstr(payload, "\r\n\r\n");
    CHECK(end != NULL);
    const char *length = strstr(payload, "Content-Length: ");
    if (status == 200) CHECK(length && length < end);
    if (length && length < end) {
        char *tail;
        unsigned long value = strtoul(length + strlen("Content-Length: "), &tail, 10);
        CHECK(tail > length && !strncmp(tail, "\r\n", 2));
        CHECK(value == r->len - (size_t)(end + 4 - r->out));
    }
    CHECK(strstr(r->err, "Sanitizer") == NULL);
    CHECK(strstr(r->err, "runtime error:") == NULL);
}

static void request(const char *query, unsigned status) {
    result r = finish(spawn(1, query, -1, -1, 0));
    check_response(&r, status);
    release(&r);
}

static result edit(const char *commands) {
    return finish(spawn(0, commands, -1, -1, 0));
}

static void make_pipe(int fds[2]) {
    CHECK(pipe(fds) == 0);
    CHECK(fcntl(fds[0], F_SETFD, FD_CLOEXEC) == 0);
    CHECK(fcntl(fds[1], F_SETFD, FD_CLOEXEC) == 0);
}

static void drain(int fd, int output) {
    for (;;) {
        fd_set reads;
        FD_ZERO(&reads);
        CHECK(fd < FD_SETSIZE);
        FD_SET(fd, &reads);
        struct timeval timeout = {5, 0};
        int ready = select(fd + 1, &reads, NULL, NULL, &timeout);
        if (ready < 0 && errno == EINTR) continue;
        CHECK(ready > 0);
        char buf[4096];
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        CHECK(n >= 0);
        if (!n) break;
        write_all(output, buf, (size_t)n);
    }
    CHECK(close(fd) == 0);
}

static void test_editor_commands(void) {
    counter_t initial[] = {{"hello", 0}, {"keep", 300}, {"low", 1}};
    fixture(initial, 3);
    result r = edit("m 1\ng keep\na keep 99\na added 5\np add\nd low\nD add\nM 1\np\nq\n");
    CHECK(r.code == 0);
    CHECK(strstr(r.out, "'hello' = 0") && strstr(r.out, "user 'keep' = 300."));
    CHECK(strstr(r.out, "user 'keep' already exists."));
    CHECK(strstr(r.out, "del user 'low'.") && strstr(r.out, "del user 'added'."));
    CHECK(strstr(r.out, "del user 'hello'."));
    release(&r);
    counter_t expected[] = {{"keep", 300}};
    expect_items(expected, 1);
    request("name=keep", 200);
    expected[0].count = 301;
    expect_items(expected, 1);
}

static void test_editor_invalid_input(void) {
    write_data("", 0);
    result r = edit("");
    CHECK(r.code == 0);
    release(&r);
    char name[65], commands[512];
    memset(name, 'x', 64);
    name[64] = '\0';
    int n = snprintf(commands, sizeof(commands),
        "D\nD   \nM\nm nope\nm -1\na missing\na too-big 4294967296\n"
        "a negative -1\na %s 1\ng %s\na valid 4294967295\ng valid\n", name, name);
    CHECK(n > 0 && (size_t)n < sizeof(commands));
    r = edit(commands);
    CHECK(r.code == 0 && strstr(r.err, "Invalid command argument"));
    CHECK(strstr(r.out, "user 'valid' = 4294967295."));
    release(&r);
    counter_t expected[] = {{"valid", UINT32_MAX}};
    expect_items(expected, 1);
}

static void check_corruption(const unsigned char *bad, size_t len) {
    unsigned char data[256];
    size_t size = encode(data, "hello", 300);
    CHECK(size + len <= sizeof(data));
    memcpy(data + size, bad, len);
    size += len;
    const char *commands[] = {"m 1\n", "M 1\n", "p\n", "g hello\n",
                              "d hello\n", "D hello\n", "a new 0\n"};
    write_data(data, size);
    for (size_t i = 0; i < sizeof(commands) / sizeof(*commands); ++i) {
        result r = edit(commands[i]);
        CHECK(r.code == 1 && strstr(r.err, "data at byte"));
        release(&r);
        expect_bytes(data, size);
    }
    request("name=hello", 500);
    expect_bytes(data, size);
    request("name=new&reg=test-token", 500);
    expect_bytes(data, size);
    CHECK(!has_temps());
}

static void test_corruption(void) {
    const unsigned char malformed[][16] = {
        {1}, {0x80, 0x80, 0x80, 0x80, 0x80, 0x80},
        {0x80, 0x80, 0x40}, {0xff, 0xff, 0xff, 0xff, 0x10},
        {68, 0, 0}, {68, 64, 0, 4, 0}, {68, 64, 3, 'a', 0, 'b', 4, 0},
        {68, 64, 1, 'x', 5, 0}, {68, 64, 1, 'x', 4, 5, 1, 2, 3, 4, 5}
    };
    const size_t sizes[] = {1, 6, 3, 5, 3, 5, 8, 6, 11};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i)
        check_corruption(malformed[i], sizes[i]);
    const unsigned char interrupted_record[] = {
        0x44, 0x40, 0x03, 'r', 'v',
        0x44, 0x40, 0x07, 'c', 'h', 'a', 't', 't', 't', 's',
        0x04, 0x03, 0xd7, 0x1f, 0x1d,
        0x44, 0x40, 0x09, 'g', 'p', 't', 's', 'o', 'v', 'i', 't', 's',
        0x04, 0x03, 0xd9, 0x91, 0x01
    };
    check_corruption(interrupted_record, sizeof(interrupted_record));
    unsigned char oversized[69] = {68, 64, 64};
    memset(oversized + 3, 'x', 64);
    oversized[67] = 4;
    check_corruption(oversized, sizeof(oversized));
    unsigned char valid[80];
    size_t len = encode(valid, "hello", 300);
    for (size_t i = 1; i < len; ++i) check_corruption(valid, i);
}

static void test_invalid_queries(void) {
    counter_t initial[] = {{"max", UINT32_MAX}};
    fixture(initial, 1);
    const char *queries[] = {"name=", "othername=max", "name=max&reg=",
        "name=max&reg=wrong", "name=max&color=", "name=max&color=xyz",
        "name=max&color=100000000", "name=max&color=-1"};
    for (size_t i = 0; i < sizeof(queries) / sizeof(*queries); ++i) {
        request(queries[i], 400);
        expect_items(initial, 1);
    }
    char query[80] = "name=";
    memset(query + 5, 'x', 64);
    query[69] = '\0';
    request(query, 400);
    request("name=max", 500);
    expect_items(initial, 1);
    request("name=missing", 404);
    request("name=demo&reg=test-token", 400);
    request("name=demo&color=ffffffff", 200);
}

static void test_themes(void) {
    const uint32_t counts[] = {0, 1, 9, 10, 99, 100, 999, 1000, 1000000000, UINT32_MAX - 1};
    const char *themes[] = {"mb", "mbh", "r34", "r3b", "gb", "gbh", "asl", "nix", "mbs"};
    for (size_t i = 0; i < sizeof(counts) / sizeof(*counts); ++i) {
        for (size_t j = 0; j < sizeof(themes) / sizeof(*themes); ++j) {
            counter_t item = {"hello", counts[i]};
            fixture(&item, 1);
            char query[64];
            CHECK(snprintf(query, sizeof(query), "name=hello&theme=%s", themes[j]) > 0);
            result r = finish(spawn(1, query, -1, -1, 0));
            check_response(&r, 200);
            CHECK(strstr(r.out + sizeof(uint32_t), "<svg "));
            release(&r);
            ++item.count;
            expect_items(&item, 1);
        }
    }
}

static void test_concurrent_increments(void) {
    request("name=shared&reg=test-token", 200);
    for (unsigned batch = 0; batch < 10; ++batch) {
        child *jobs[10];
        for (unsigned i = 0; i < 10; ++i) jobs[i] = spawn(1, "name=shared", -1, -1, 0);
        for (unsigned i = 0; i < 10; ++i) {
            result r = finish(jobs[i]);
            check_response(&r, 200);
            release(&r);
        }
    }
    counter_t expected[] = {{"shared", 100}};
    expect_items(expected, 1);
}

static void test_concurrent_registration(void) {
    unsigned successes = 0;
    for (unsigned batch = 0; batch < 2; ++batch) {
        child *jobs[12];
        for (unsigned i = 0; i < 12; ++i)
            jobs[i] = spawn(1, "name=shared&reg=test-token", -1, -1, 0);
        for (unsigned i = 0; i < 12; ++i) {
            result r = finish(jobs[i]);
            check_response(&r, r.code == 0 ? 200 : 400);
            successes += r.code == 0;
            release(&r);
        }
    }
    CHECK(successes == 1);
    counter_t expected[] = {{"shared", 0}};
    expect_items(expected, 1);
}

static void test_mixed_contention(void) {
    counter_t initial[21] = {{"shared", 0}};
    counter_t expected[41] = {{"shared", 60}};
    for (unsigned i = 0; i < 20; ++i) {
        CHECK(snprintf(initial[i + 1].name, COUNTER_NAME_LEN, "delete-%u", i) > 0);
        CHECK(snprintf(expected[i + 1].name, COUNTER_NAME_LEN, "web-%u", i) > 0);
        CHECK(snprintf(expected[i + 21].name, COUNTER_NAME_LEN, "edit-%u", i) > 0);
        expected[i + 21].count = i;
    }
    fixture(initial, 21);
    for (unsigned batch = 0; batch < 20; ++batch) {
        child *jobs[5];
        for (unsigned i = 0; i < 3; ++i) jobs[i] = spawn(1, "name=shared", -1, -1, 0);
        char query[80], commands[128];
        CHECK(snprintf(query, sizeof(query), "name=web-%u&reg=test-token", batch) > 0);
        jobs[3] = spawn(1, query, -1, -1, 0);
        CHECK(snprintf(commands, sizeof(commands), "a edit-%u %u\nd delete-%u\nq\n",
                       batch, batch, batch) > 0);
        jobs[4] = spawn(0, commands, -1, -1, 0);
        for (unsigned i = 0; i < 5; ++i) {
            result r = finish(jobs[i]);
            if (i < 4) check_response(&r, 200);
            else CHECK(r.code == 0);
            release(&r);
        }
    }
    expect_items(expected, 41);
    CHECK(!has_temps());
}

static void test_stable_lock(void) {
    counter_t initial[] = {{"hello", 0}};
    fixture(initial, 1);
    for (int is_server = 0; is_server <= 1; ++is_server) {
        int fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        CHECK(fd >= 0 && flock(fd, LOCK_EX) == 0);
        child *c = spawn(is_server, is_server ? "name=hello" : "a added 0\nq\n", -1, -1, 0);
        pause_ms(100);
        CHECK(still_running(c));
        CHECK(flock(fd, LOCK_UN) == 0 && close(fd) == 0);
        result r = finish(c);
        if (is_server) check_response(&r, 200);
        else CHECK(r.code == 0);
        release(&r);
    }
    counter_t expected[] = {{"hello", 1}, {"added", 0}};
    expect_items(expected, 2);
}

static void test_idle_editor(void) {
    counter_t initial[] = {{"hello", 0}};
    fixture(initial, 1);
    int input[2];
    make_pipe(input);
    child *c = spawn(0, "", input[0], -1, 0);
    CHECK(close(input[0]) == 0);
    double deadline = now() + 5;
    for (;;) {
        size_t len;
        char *out = read_capture(c->out_fd, &len);
        int prompted = strstr(out, "> ") != NULL;
        free(out);
        if (prompted) break;
        CHECK(still_running(c) && now() < deadline);
        pause_ms(1);
    }
    request("name=hello", 200);
    const char *commands = "g hello\nq\n";
    write_all(input[1], commands, strlen(commands));
    CHECK(close(input[1]) == 0);
    result r = finish(c);
    CHECK(r.code == 0 && strstr(r.out, "user 'hello' = 1."));
    release(&r);
}

static void test_blocked_response(void) {
    counter_t initial[] = {{"hello", 0}};
    fixture(initial, 1);
    int output[2];
    make_pipe(output);
    int flags = fcntl(output[1], F_GETFL);
    CHECK(flags >= 0 && fcntl(output[1], F_SETFL, flags | O_NONBLOCK) == 0);
    char filler[4096];
    memset(filler, 'x', sizeof(filler));
    size_t filled = 0;
    for (;;) {
        ssize_t n = write(output[1], filler, sizeof(filler));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        CHECK(n > 0);
        filled += (size_t)n;
    }
    CHECK(fcntl(output[1], F_SETFL, flags) == 0);
    child *c = spawn(1, "name=hello", -1, output[1], 0);
    CHECK(close(output[1]) == 0);
    double deadline = now() + 5;
    for (;;) {
        size_t count;
        counter_t *items = load_items(&count);
        int committed = count == 1 && items[0].count == 1;
        free(items);
        if (committed) break;
        CHECK(still_running(c) && now() < deadline);
        pause_ms(1);
    }
    CHECK(still_running(c));
    result r = edit("a editor-long-username 777\nq\n");
    CHECK(r.code == 0);
    release(&r);
    request("name=hello", 200);
    drain(output[0], c->out_fd);
    r = finish(c);
    CHECK(filled <= r.len);
    memmove(r.out, r.out + filled, r.len - filled + 1);
    r.len -= filled;
    check_response(&r, 200);
    release(&r);
    counter_t expected[] = {{"hello", 2}, {"editor-long-username", 777}};
    expect_items(expected, 2);
}

static void test_write_failure(void) {
    counter_t initial[] = {{"hello", 123}};
    fixture(initial, 1);
    size_t len;
    char *before = read_data(&len);
    for (int is_server = 0; is_server <= 1; ++is_server) {
        /* A pipe is not subject to the child's regular-file size limit. */
        int output[2];
        make_pipe(output);
        child *c = spawn(is_server, is_server ? "name=hello" : "a new 0\nq\n",
                         -1, output[1], 1);
        CHECK(close(output[1]) == 0);
        drain(output[0], c->out_fd);
        result r = finish(c);
        if (is_server) check_response(&r, 500);
        else CHECK(r.code == 1 && !strstr(r.out, "set user"));
        release(&r);
        expect_bytes(before, len);
        CHECK(!has_temps());
    }
    free(before);
}

static void test_interrupted_commit(void) {
    int fd = open(data_path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
    CHECK(fd >= 0);
    for (unsigned i = 0; i < 100000; ++i) {
        unsigned char buf[80];
        char name[COUNTER_NAME_LEN];
        CHECK(snprintf(name, sizeof(name), "user-%u", i) > 0);
        size_t size = encode(buf, name, 0);
        write_all(fd, buf, size);
    }
    CHECK(close(fd) == 0);
    size_t before_len;
    char *before = read_data(&before_len);
    child *c = spawn(1, "name=user-0", -1, -1, 0);
    double deadline = now() + 10;
    while (!has_temps()) {
        CHECK(still_running(c) && now() < deadline);
        pause_ms(1);
    }
    CHECK(kill(c->pid, SIGKILL) == 0);
    result r = finish(c);
    CHECK(r.code == -SIGKILL);
    release(&r);
    size_t after_len;
    char *after = read_data(&after_len);
    unsigned char old_record[80], new_record[80];
    size_t old_size = encode(old_record, "user-0", 0);
    size_t new_size = encode(new_record, "user-0", 1);
    int unchanged = before_len == after_len && !memcmp(before, after, before_len);
    int committed = after_len == before_len - old_size + new_size &&
        !memcmp(after, new_record, new_size) &&
        !memcmp(after + new_size, before + old_size, before_len - old_size);
    CHECK(unchanged || committed);
    free(before);
    free(after);
    request("name=user-0", 200);
    size_t count;
    counter_t *items = load_items(&count);
    CHECK(count == 100000 && items[0].count == (unchanged ? 1u : 2u));
    free(items);
}

static void test_permissions_and_max_name(void) {
    write_data("", 0);
    CHECK(chmod(data_path, 0640) == 0);
    struct stat before, after;
    CHECK(stat(data_path, &before) == 0);
    char name[COUNTER_NAME_LEN], query[128];
    memset(name, 'x', sizeof(name) - 1);
    name[sizeof(name) - 1] = '\0';
    CHECK(snprintf(query, sizeof(query), "name=%s&reg=test-token", name) > 0);
    request(query, 200);
    CHECK(stat(data_path, &after) == 0);
    CHECK(before.st_ino != after.st_ino && (after.st_mode & 0777) == 0640);
    CHECK(snprintf(query, sizeof(query), "name=%s", name) > 0);
    request(query, 200);
    counter_t expected = {{0}, 1};
    memcpy(expected.name, name, sizeof(name));
    expect_items(&expected, 1);
}

static void test_nonregular_files(void) {
    counter_t initial[] = {{"hello", 1}};
    fixture(initial, 1);
    char target[PATH_MAX];
    int n = snprintf(target, sizeof(target), "%s/target.sp", directory);
    CHECK(n > 0 && (size_t)n < sizeof(target));
    CHECK(rename(data_path, target) == 0 && symlink(target, data_path) == 0);
    request("name=hello", 500);
    expect_items(initial, 1);
    CHECK(unlink(data_path) == 0 && link(target, data_path) == 0);
    request("name=hello", 500);
    CHECK(unlink(data_path) == 0 && mkfifo(data_path, 0600) == 0);
    request("name=hello", 500);
    CHECK(unlink(data_path) == 0 && mkdir(data_path, 0700) == 0);
    request("name=hello", 500);
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "Usage: %s /path/to/cmoe /path/to/cmoeditor\n", argv[0]);
        return EXIT_FAILURE;
    }
    server = argv[1];
    editor = argv[2];
    for (size_t i = 0; i < sizeof(children) / sizeof(*children); ++i)
        children[i].out_fd = children[i].err_fd = -1;
    CHECK(atexit(cleanup) == 0);
    CHECK(signal(SIGPIPE, SIG_IGN) != SIG_ERR);
    const struct {
        const char *name;
        void (*run)(void);
    } tests[] = {
        {"editor_commands", test_editor_commands},
        {"editor_invalid_input", test_editor_invalid_input},
        {"corruption", test_corruption},
        {"invalid_queries", test_invalid_queries},
        {"themes", test_themes},
        {"concurrent_increments", test_concurrent_increments},
        {"concurrent_registration", test_concurrent_registration},
        {"mixed_contention", test_mixed_contention},
        {"stable_lock", test_stable_lock},
        {"idle_editor", test_idle_editor},
        {"blocked_response", test_blocked_response},
        {"write_failure", test_write_failure},
        {"interrupted_commit", test_interrupted_commit},
        {"permissions_and_max_name", test_permissions_and_max_name},
        {"nonregular_files", test_nonregular_files},
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); ++i) {
        test_name = tests[i].name;
        setup();
        tests[i].run();
        cleanup();
        CHECK(!cleanup_failed);
        printf("PASS %s\n", test_name);
        fflush(stdout);
    }
    return EXIT_SUCCESS;
}
