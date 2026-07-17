#ifndef COMMON_H
#define COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define MAX_LINE 1024
#define MAX_USERNAME 32
#define FIFO_NAME_LEN 64

#define RPC_OK 0
#define RPC_FAILED -1
#define RPC_VALUE_ERROR -2
#define RPC_INTERNAL_ERROR -3

int parse_long(const char *text, long min, long max, long *out);
int parse_u64(const char *text, uint64_t *out);
int parse_size_value(const char *text, size_t *out);
int parse_ssize_value(const char *text, ssize_t *out);
int parse_u32_value(const char *text, uint32_t *out);
int parse_bool_value(const char *text, int *out);
int valid_username(const char *text);
void trim_newline(char *line);
void fifo_c2s_name(pid_t pid, char *buf, size_t buflen);
void fifo_s2c_name(pid_t pid, char *buf, size_t buflen);

#endif
