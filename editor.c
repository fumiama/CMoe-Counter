#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "counter.h"

static int parse_count(const char *text, uint32_t *count) {
    if (!isdigit((unsigned char)*text)) return -1;
    errno = 0;
    char *end;
    uintmax_t value = strtoumax(text, &end, 10);
    while (isspace((unsigned char)*end)) ++end;
    if (errno || *end || value > UINT32_MAX) return -1;
    *count = (uint32_t)value;
    return 0;
}

static int execute(const char *path, char command, char *arg) {
    uint32_t count = 0;
    if (command == 'a') {
        char *end = arg;
        while (*end && !isspace((unsigned char)*end)) ++end;
        if (!*end) goto invalid;
        *end++ = '\0';
        while (isspace((unsigned char)*end)) ++end;
        if (parse_count(end, &count)) goto invalid;
    } else if (command == 'm' || command == 'M') {
        if (parse_count(arg, &count)) goto invalid;
    } else if (!strchr("dDgp", command)) {
        goto invalid;
    }
    if (strchr("adDg", command) && (!*arg || strlen(arg) >= COUNTER_NAME_LEN))
        goto invalid;

    simple_pb_lock_t *tx = open_counter(path, 0);
    if (!tx) {
        perror("open counter store");
        return 1;
    }
    counter_t *deleted = NULL;
    if (command == 'd' || command == 'D' || command == 'M') {
        size_t len = count_pb_lock(tx);
        if (len > SIZE_MAX / sizeof(*deleted)) {
            errno = ENOMEM;
            goto fail;
        }
        deleted = malloc(len * sizeof(*deleted));
        if (len && !deleted) goto fail;
    }
    int changed = 0;
    size_t found = 0;
    if (command == 'a') {
        for (size_t i = 0; i < count_pb_lock(tx); ++i) {
            counter_t existing = get_counter(tx, i);
            if (!strcmp(existing.name, arg)) {
                close_pb_lock(tx);
                printf("user '%s' already exists.\n", arg);
                return 0;
            }
        }
        counter_t item = {{0}, count};
        memcpy(item.name, arg, strlen(arg));
        if (set_pb_lock(tx, count_pb_lock(tx), &item)) goto fail;
        changed = found = 1;
    } else {
        for (size_t i = 0; i < count_pb_lock(tx);) {
            counter_t item = get_counter(tx, i);
            int match = (command == 'm' || command == 'M') ? item.count < count :
                (command == 'd' || command == 'g') ? !strcmp(arg, item.name) :
                strstr(item.name, arg) != NULL;
            if (!match) {
                ++i;
                continue;
            }
            ++found;
            if (command == 'd' || command == 'D' || command == 'M') {
                deleted[found - 1] = item;
                if (delete_pb_lock(tx, i)) goto fail;
                changed = 1;
            } else {
                ++i;
            }
            if (command == 'd' || command == 'g') break;
        }
    }
    if (changed && commit_pb_lock(tx)) goto fail;
    /* No terminal output while holding the inter-process lock. */
    if (release_pb_lock(tx)) goto fail;
    if (command == 'a') printf("set user '%s' to %u\n", arg, count);
    else if (changed) {
        for (size_t i = 0; i < found; ++i) printf("del user '%s'.\n", deleted[i].name);
    } else if (!found) {
        if (command == 'g' || command == 'd') printf("no such user '%s'.\n", arg);
        else puts("no result.");
    } else {
        for (size_t i = 0; i < count_pb_lock(tx); ++i) {
            counter_t item = get_counter(tx, i);
            if (command == 'g') {
                if (strcmp(arg, item.name)) continue;
                printf("user '%s' = %u.\n", item.name, item.count);
                break;
            }
            if ((command == 'm' && item.count < count) ||
                (command == 'p' && strstr(item.name, arg)))
                printf("'%s' = %u\n", item.name, item.count);
        }
    }
    free(deleted);
    close_pb_lock(tx);
    return 0;

fail:
    close_pb_lock(tx);
    perror("update counter store");
    free(deleted);
    return 1;

invalid:
    fprintf(stderr, "Invalid command argument; names must be 1..63 bytes, counts 0..%" PRIu32 ".\n",
            UINT32_MAX);
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        puts("Usage: cmoeditor dat.sp");
        return 1;
    }
    char *line = NULL;
    size_t capacity = 0;
    int result = 0;
    for (;;) {
        puts("\ncommands:");
        puts("\ta string uint: add user with count.");
        puts("\td string: delete user.");
        puts("\tD string: delete users match the keyword (empty is not allowed).");
        puts("\tg string: get user count.");
        puts("\tm uint: print users < count.");
        puts("\tM uint: delete users < count.");
        puts("\tp string: print users match the keyword (empty for all).");
        puts("\tq: quit.");
        fputs("> ", stdout);
        fflush(stdout);
        if (getline(&line, &capacity, stdin) < 0) {
            if (ferror(stdin)) {
                perror("read command");
                result = 1;
            }
            break;
        }
        char *arg = line;
        while (isspace((unsigned char)*arg)) ++arg;
        if (!*arg) continue;
        char command = *arg++;
        if (*arg && !isspace((unsigned char)*arg)) {
            fprintf(stderr, "Invalid operator.\n");
            continue;
        }
        while (isspace((unsigned char)*arg)) ++arg;
        size_t len = strlen(arg);
        while (len && isspace((unsigned char)arg[len - 1])) arg[--len] = '\0';
        if (command == 'q' && !*arg) break;
        result = execute(argv[1], command, arg);
        if (result) break;
    }
    free(line);
    return result;
}
