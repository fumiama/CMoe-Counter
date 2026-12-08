#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WORKERS 32
#define ROUNDS 8

static char path[PATH_MAX];
static int created;

static void cleanup(void) {
    if (created && unlink(path)) perror("unlink stress data");
}

static int write_all(int fd, const char *data, size_t len) {
    while (len) {
        ssize_t n = write(fd, data, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (!n) errno = EIO;
            return -1;
        }
        data += n;
        len -= (size_t)n;
    }
    return 0;
}

static int worker(unsigned id) {
    /* Independent open descriptions are required for competing flock owners. */
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        perror("open stress data");
        return EXIT_FAILURE;
    }
    int result = EXIT_FAILURE;
    for (unsigned round = 0; round < ROUNDS; ++round) {
        while (flock(fd, LOCK_EX)) {
            if (errno == EINTR) continue;
            perror("flock");
            goto done;
        }
        char line[32];
        int n = snprintf(line, sizeof(line), "%u:%u\n", id, round);
        if (n < 0 || (size_t)n >= sizeof(line)) {
            fprintf(stderr, "stress record is too long\n");
            goto done;
        }
        size_t half = (size_t)n / 2;
        if (lseek(fd, 0, SEEK_END) < 0 || write_all(fd, line, half)) {
            perror("write stress record");
            goto done;
        }
        struct timespec delay = {0, (long)((id + round) % 4 + 1) * 100000};
        while (nanosleep(&delay, &delay)) {
            if (errno != EINTR) {
                perror("nanosleep");
                goto done;
            }
        }
        if (write_all(fd, line + half, (size_t)n - half) || flock(fd, LOCK_UN)) {
            perror("finish stress record");
            goto done;
        }
    }
    result = EXIT_SUCCESS;

done:
    if (close(fd)) {
        perror("close stress data");
        result = EXIT_FAILURE;
    }
    return result;
}

static int verify(void) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        perror("read stress data");
        return EXIT_FAILURE;
    }
    unsigned char seen[WORKERS][ROUNDS] = {{0}};
    unsigned count = 0;
    int result = EXIT_FAILURE;
    char line[64];
    while (fgets(line, sizeof(line), fp)) {
        char *end, *next;
        errno = 0;
        unsigned long id = strtoul(line, &end, 10);
        if (errno || end == line || *end != ':' || id >= WORKERS) goto invalid;
        next = end + 1;
        unsigned long round = strtoul(next, &end, 10);
        if (errno || end == next || strcmp(end, "\n") || round >= ROUNDS) goto invalid;
        if (seen[id][round]) goto invalid;
        seen[id][round] = 1;
        ++count;
    }
    if (ferror(fp)) {
        perror("read stress record");
        goto done;
    }
    if (count != WORKERS * ROUNDS) goto invalid;
    result = EXIT_SUCCESS;
    goto done;

invalid:
    fprintf(stderr, "flock stress: corrupt, duplicate or missing record at line %u\n", count + 1);
done:
    if (fclose(fp)) {
        perror("close stress data");
        result = EXIT_FAILURE;
    }
    return result;
}

int main(void) {
    const char *tmp = getenv("TMPDIR");
    if (!tmp) tmp = "/tmp";
    int n = snprintf(path, sizeof(path), "%s/cmoe-flock.XXXXXX", tmp);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        fprintf(stderr, "temporary directory path is too long\n");
        return EXIT_FAILURE;
    }
    if (atexit(cleanup)) {
        fprintf(stderr, "cannot register stress test cleanup\n");
        return EXIT_FAILURE;
    }
    int fd = mkstemp(path);
    if (fd < 0) {
        perror("create stress data");
        return EXIT_FAILURE;
    }
    created = 1;
    if (close(fd)) {
        perror("close stress data");
        return EXIT_FAILURE;
    }
    pid_t pids[WORKERS];
    unsigned launched = 0;
    int result = EXIT_SUCCESS;
    for (unsigned i = 0; i < WORKERS; ++i) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            result = EXIT_FAILURE;
            break;
        }
        if (!pid) _exit(worker(i));
        pids[launched++] = pid;
    }
    for (unsigned i = 0; i < launched; ++i) {
        int status;
        pid_t pid;
        do { pid = waitpid(pids[i], &status, 0); } while (pid < 0 && errno == EINTR);
        if (pid < 0) {
            perror("waitpid");
            result = EXIT_FAILURE;
        } else if (!WIFEXITED(status) || WEXITSTATUS(status)) {
            fprintf(stderr, "stress worker %u failed\n", i);
            result = EXIT_FAILURE;
        }
    }
    if (result == EXIT_SUCCESS) result = verify();
    if (result == EXIT_SUCCESS)
        printf("PASS flock stress: %u processes, %u complete unique records\n",
               WORKERS, WORKERS * ROUNDS);
    if (unlink(path)) {
        perror("unlink stress data");
        result = EXIT_FAILURE;
    } else created = 0;
    return result;
}
