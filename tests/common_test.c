#include "common.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define FIFO_NAME_SIZE 64

static int test_parse_long_valid(void) {
    long value = 0;

    if (parse_long("2", 1, 1024, &value) != 0 || value != 2) {
        fprintf(stderr, "FAIL [common]: did not parse valid thread count\n");
        return -1;
    }
    printf("PASS [common]: parsed valid thread count\n");

    if (parse_long("1024", 1, 1024, &value) != 0 || value != 1024) {
        fprintf(stderr, "FAIL [common]: did not parse upper boundary\n");
        return -1;
    }
    printf("PASS [common]: parsed upper boundary value\n");

    return 0;
}

static int test_parse_long_invalid(void) {
    long value = 0;

    if (parse_long("0", 1, 1024, &value) == 0) {
        fprintf(stderr, "FAIL [common]: accepted value below minimum\n");
        return -1;
    }
    printf("PASS [common]: rejected value below minimum\n");

    if (parse_long("1025", 1, 1024, &value) == 0) {
        fprintf(stderr, "FAIL [common]: accepted value above maximum\n");
        return -1;
    }
    printf("PASS [common]: rejected value above maximum\n");

    if (parse_long("abc", 1, 1024, &value) == 0) {
        fprintf(stderr, "FAIL [common]: accepted non-numeric value\n");
        return -1;
    }
    printf("PASS [common]: rejected non-numeric value\n");

    if (parse_long("12abc", 1, 1024, &value) == 0) {
        fprintf(stderr, "FAIL [common]: accepted partially numeric value\n");
        return -1;
    }
    printf("PASS [common]: rejected partially numeric value\n");

    return 0;
}

static int test_fifo_names(void) {
    char c2s[FIFO_NAME_SIZE];
    char s2c[FIFO_NAME_SIZE];
    pid_t pid = 12345;

    fifo_c2s_name(pid, c2s, sizeof(c2s));
    fifo_s2c_name(pid, s2c, sizeof(s2c));

    if (strcmp(c2s, "FIFO_C2S_12345") != 0) {
        fprintf(stderr, "FAIL [common]: wrong client-to-server FIFO name\n");
        return -1;
    }
    printf("PASS [common]: generated client-to-server FIFO name\n");

    if (strcmp(s2c, "FIFO_S2C_12345") != 0) {
        fprintf(stderr, "FAIL [common]: wrong server-to-client FIFO name\n");
        return -1;
    }
    printf("PASS [common]: generated server-to-client FIFO name\n");

    return 0;
}

int main(void) {
    if (test_parse_long_valid() != 0) {
        return 1;
    }

    if (test_parse_long_invalid() != 0) {
        return 1;
    }

    if (test_fifo_names() != 0) {
        return 1;
    }

    return 0;
}
