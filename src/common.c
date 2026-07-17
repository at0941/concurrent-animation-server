#include "common.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int parse_long(const char *text, long min, long max, long *out) {
    char *end = NULL;
    long value;

    if (text == NULL || out == NULL) {
        return -1;
    }

    errno = 0;
    value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0') {
        return -1;
    }
    if (value < min || value > max) {
        return -1;
    }

    *out = value;
    return 0;
}

int parse_u64(const char *text, uint64_t *out) {
    char *end = NULL;
    unsigned long long value;

    if (text == NULL || out == NULL || text[0] == '-') {
        return -1;
    }

    errno = 0;
    value = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0') {
        return -1;
    }

    *out = (uint64_t)value;
    return 0;
}

int parse_size_value(const char *text, size_t *out) {
    uint64_t value;

    if (parse_u64(text, &value) != 0 || value > SIZE_MAX) {
        return -1;
    }
    *out = (size_t)value;
    return 0;
}

int parse_ssize_value(const char *text, ssize_t *out) {
    long value;

    if (parse_long(text, LONG_MIN, LONG_MAX, &value) != 0) {
        return -1;
    }
    *out = (ssize_t)value;
    return 0;
}

int parse_u32_value(const char *text, uint32_t *out) {
    uint64_t value;

    if (parse_u64(text, &value) != 0 || value > UINT32_MAX) {
        return -1;
    }
    *out = (uint32_t)value;
    return 0;
}

int parse_bool_value(const char *text, int *out) {
    long value;

    if (parse_long(text, 0, 1, &value) != 0) {
        return -1;
    }
    *out = (int)value;
    return 0;
}

int valid_username(const char *text) {
    size_t i;
    size_t len;

    if (text == NULL) {
        return 0;
    }

    len = strlen(text);
    if (len == 0 || len > MAX_USERNAME) {
        return 0;
    }

    for (i = 0; i < len; i++) {
        if (!isalnum((unsigned char)text[i])) {
            return 0;
        }
    }
    return 1;
}

void trim_newline(char *line) {
    size_t len;

    if (line == NULL) {
        return;
    }

    len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
        line[len - 1] = '\0';
        len--;
    }
}

void fifo_c2s_name(pid_t pid, char *buf, size_t buflen) {
    snprintf(buf, buflen, "FIFO_C2S_%ld", (long)pid);
}

void fifo_s2c_name(pid_t pid, char *buf, size_t buflen) {
    snprintf(buf, buflen, "FIFO_S2C_%ld", (long)pid);
}
