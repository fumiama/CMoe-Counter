#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

#include "cmoe.h"

static char* datfile = "dat.sp";
static char* token = "fumiama";

static int write_response(const void *data, size_t len) {
    const char *p = data;
    while (len) {
        ssize_t n = write(STDOUT_FILENO, p, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (!n) errno = EIO;
            perror("write response");
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

#define HEADER(content_type) HTTP200 SERVER_STRING CACHE_CTRL CONTENT_TYPE(content_type)
#define headers(content_len, content_type) (_headers(content_len, HEADER(content_type), sizeof(HEADER(content_type))-1))
static int _headers(uint32_t content_len, const char* h, size_t hlen) {
    char buf[64];
    int offset = snprintf(buf, sizeof(buf), CONTENT_LEN "\r\n", content_len);
    if (offset < 0 || (size_t)offset >= sizeof(buf)) return -1;
    content_len += offset+hlen;
    return write_response(&content_len, sizeof(content_len)) ||
        write_response(h, hlen) || write_response(buf, (size_t)offset);
}

static inline void http_error(errcode_enum_t code, char* msg) {
    uint32_t len = strlen(msg) + typel[code];
    char str[len + 1];
    snprintf(str, sizeof(str), types[code], msg);
    if (!write_response(&len, sizeof(len))) write_response(str, len);
}

static int get_arg(const char *query, const char *key, char **value) {
    size_t key_len = strlen(key);
    *value = NULL;
    while (*query) {
        const char *end = strchr(query, '&');
        size_t len = end ? (size_t)(end - query) : strlen(query);
        if (len > key_len && !strncmp(query, key, key_len) && query[key_len] == '=') {
            len -= key_len + 1;
            *value = malloc(len + 1);
            if (!*value) return -1;
            memcpy(*value, query + key_len + 1, len);
            (*value)[len] = '\0';
            return 1;
        }
        if (!end) break;
        query = end + 1;
    }
    return 0;
}

static inline uint32_t get_content_len(int isbigtiny, uint16_t* len_type, char* cntstr) {
    static int lendiff[] = {
        0|(0<<8)|(-1u<<16), 1|(1<<8)|(0<<16), 1|(2<<8)|(1<<16), 2|(2<<8)|(1<<16), 2|(2<<8)|(1<<16),
        2|(2<<8)|(1<<16),  2|(2<<8)|(1<<16), 2|(2<<8)|(1<<16), 2|(2<<8)|(1<<16), 2|(2<<8)|(1<<16)
    };
    uint32_t len = sizeof(svg_small) // small & big has the same len
        + sizeof(svg_tail) - 1 + 1; // +1 for no \n
    if (isbigtiny&FLAG_TINY) len--; // is tiny
    uint32_t frontsz = ((isbigtiny&FLAG_SVG)?sizeof(svg_slot_front):sizeof(img_slot_front)) - 1;
    uint32_t rearsz = ((isbigtiny&FLAG_SVG)?(sizeof(svg_slot_rear)-3+8):sizeof(img_slot_rear)) - 1 + 1; // +1 for no \n
    int i = 0;
    for (; cntstr[i]; i++) {
        len += (uint32_t)len_type[cntstr[i] - '0'] + frontsz + rearsz;
        len += (uint32_t)((int)((int8_t)((lendiff[i]>>((isbigtiny&(FLAG_BIG|FLAG_TINY))*8))&0xff)));
    }
    return len;
}

#define cmp_and_set_type(t) if (!strcmp(theme, #t)) { theme_type = (char**)t; len_type = (uint16_t*)t##l; }
static int draw(uint32_t count, char* theme, uint32_t color) {
    char cntstrbuf[11];
    snprintf(cntstrbuf, sizeof(cntstrbuf), "%010u", count);
    char* cntstr = cntstrbuf;
    int i = 0;
    for (; i < 10; i++) if (cntstrbuf[i] != '0') {
        if (i > 2) cntstr = cntstrbuf+i-2;
        break;
    }
    int isbigtiny = 0;
    char** theme_type = (char**)mb;
    uint16_t* len_type = (uint16_t*)mbl;
    if (theme) {
        cmp_and_set_type(mbh) else
        cmp_and_set_type(r34) else
        cmp_and_set_type(r3b) else
        cmp_and_set_type(gb) else
        cmp_and_set_type(gbh) else
        cmp_and_set_type(asl) else
        cmp_and_set_type(nix) else
        cmp_and_set_type(mbs)
        isbigtiny = (
            (theme_type == (char**)gb || theme_type == (char**)gbh || theme_type == (char**)r3b) |
            ((theme_type == (char**)nix || theme_type == (char**)mbs) << 1) |
            ((theme_type == (char**)mbs) << 2)
        );
    }
    int w, h;
    char *head;
    if (isbigtiny&FLAG_BIG) {
        w = W_BIG;
        h = H_BIG;
        head = (char*)svg_big;
    }
    else if (isbigtiny&FLAG_TINY) {
        w = W_TINY;
        h = H_TINY;
        head = (char*)svg_tiny;
    }
    else {
        w = W_SMALL;
        h = H_SMALL;
        head = (char*)svg_small;
    }
    if (headers(get_content_len(isbigtiny, len_type, cntstr), "image/svg+xml")) {
        return 1;
    }

    const char* slot_front = (isbigtiny&FLAG_SVG)?svg_slot_front:img_slot_front;
    const char* slot_rear;
    char rearbuf[sizeof(svg_slot_rear)-3+8];
    if (isbigtiny&FLAG_SVG) {
        snprintf(rearbuf, sizeof(rearbuf), svg_slot_rear, color?color:SVG_DEFAULT_COLOR);
        slot_rear = rearbuf;
    } else slot_rear = img_slot_rear;

    printf(head, w*(10+cntstrbuf-cntstr));
    for (i = 0; cntstr[i]; i++) {
        printf(slot_front, w * i, w, h);
        int n = cntstr[i] - '0';
        fwrite(theme_type[n], len_type[n], 1, stdout);
        puts(slot_rear); // +1 \n for each turn
    }
    puts(svg_tail); // +1 \n
    if (fflush(stdout) || ferror(stdout)) {
        perror("write SVG");
        return 1;
    }
    return 0;
}

// Usage: cmoe method query_string
int main(int argc, char **argv) {
    if (argc != 3) {
        http_error(HTTP500, "Argument Count Error.");
        return -1;
    }
    char* str = getenv("DATFILE");
    if (str != NULL) datfile = str;
    str = getenv("TOKEN");
    if (str != NULL) token = str;
    char *name = NULL, *theme = NULL, *colors = NULL, *reg = NULL;
    int result = 1;
    if (get_arg(argv[2], "name", &name) < 0 ||
        get_arg(argv[2], "theme", &theme) < 0 ||
        get_arg(argv[2], "color", &colors) < 0 ||
        get_arg(argv[2], "reg", &reg) < 0) {
        perror("parse query");
        http_error(HTTP500, "Query Allocation Error.");
        goto done;
    }
    if (!name || !*name || strlen(name) >= COUNTER_NAME_LEN) {
        http_error(HTTP400, "Name Must Be 1..63 Bytes.");
        goto done;
    }
    uint32_t color = 0;
    if (colors) {
        char *end;
        errno = 0;
        unsigned long value = strtoul(colors, &end, 16);
        if (!*colors || colors[0] == '-' || errno || *end || value > UINT32_MAX) {
            http_error(HTTP400, "Invalid Color.");
            goto done;
        }
        color = (uint32_t)value;
    }
    if (reg && (!*reg || strcmp(reg, token))) {
        http_error(HTTP400, "Token Error.");
        goto done;
    }
    if (!strcmp(name, "demo")) {
        if (reg) http_error(HTTP400, "Name Exist.");
        else {
            result = draw(123456789, theme, color);
        }
        goto done;
    }
    simple_pb_lock_t *tx = open_counter(datfile, 1);
    if (!tx) {
        perror("open counter store");
        http_error(HTTP500, "Open Or Validate Data Error.");
        goto done;
    }
    size_t index = 0;
    while (index < count_pb_lock(tx)) {
        counter_t item = get_counter(tx, index);
        if (!strcmp(item.name, name)) break;
        ++index;
    }
    if (reg && index < count_pb_lock(tx)) {
        close_pb_lock(tx);
        http_error(HTTP400, "Name Exist.");
        goto done;
    }
    if (!reg && index == count_pb_lock(tx)) {
        close_pb_lock(tx);
        http_error(HTTP404, "No Such User.");
        goto done;
    }
    counter_t item = {{0}, 0};
    if (!reg) item = get_counter(tx, index);
    else memcpy(item.name, name, strlen(name));
    uint32_t count = item.count;
    if (!reg && count == UINT32_MAX) {
        close_pb_lock(tx);
        http_error(HTTP500, "Counter Overflow.");
        goto done;
    }
    if (!reg) ++item.count;
    if (set_pb_lock(tx, index, &item)) {
        close_pb_lock(tx);
        perror("set counter");
        http_error(HTTP500, "Set User Error.");
        goto done;
    }
    if (commit_pb_lock(tx)) {
        close_pb_lock(tx);
        perror("save counter store");
        http_error(HTTP500, "Save Data Error.");
        goto done;
    }
    close_pb_lock(tx);
    if (!reg) {
        result = draw(count, theme, color);
    } else {
        char *msg = "<P>Success.\r\n";
        if (!headers(strlen(msg), "text/html"))
            result = write_response(msg, strlen(msg)) != 0;
    }

done:
    free(name);
    free(theme);
    free(colors);
    free(reg);
    return result;
}

static void __attribute__((destructor)) defer_close_fp() {
    fflush(stdout);
    char buf[256];
    fd_set rfds;
    struct timeval tv;
    FD_ZERO(&rfds);
    FD_SET(0, &rfds);
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    if (select(1, &rfds, NULL, NULL, &tv) > 0 && FD_ISSET(0, &rfds)) {
        read(0, buf, sizeof(buf));
    }
}
