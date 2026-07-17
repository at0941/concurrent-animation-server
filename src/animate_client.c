#include "common.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define MAX_SERVER_PID 4194304
#define WAIT_ATTEMPTS 50
#define WAIT_STEP_MS 100
#define FIFO_NAME_SIZE 64
#define RESPONSE_ATTEMPTS 100

static volatile sig_atomic_t got_sigusr2 = 0;

/* Record the server acknowledgement */
static void sigusr2_handler(int signo) {
    (void)signo;
    got_sigusr2 = 1;
}

/* Pause briefly while waiting for setup */
static void sleep_millis(long millis) {
    struct timespec delay;

    delay.tv_sec = millis / 1000;
    delay.tv_nsec = (millis % 1000) * 1000000L;

    while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {
    }
}

/* Validate the server argument */
static int parse_server_pid(int argc, char **argv, pid_t *server_pid) {
    long value;

    if (argc != 2 || server_pid == NULL) {
        return -1;
    }

    if (parse_long(argv[1], 1, MAX_SERVER_PID, &value) != 0) {
        return -1;
    }
    *server_pid = (pid_t)value;
    return 0;
}

/* Set up signal handling */
static int install_signal_handlers(void) {
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigusr2_handler;
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGUSR2, &sa, NULL) != 0) {
        return -1;
    }
    return 0;
}

/* Check if a path is ready for FIFO communication */
static int fifo_ready(const char *path) {
    struct stat st;

    if (stat(path, &st) != 0) {
        return 0;
    }

    return S_ISFIFO(st.st_mode);
}

/* Wait for the server to acknowledge the connection */
static int wait_for_acknowledgement(void) {
    int attempts;

    for (attempts = 0; attempts < WAIT_ATTEMPTS && !got_sigusr2; attempts++) {
        sleep_millis(WAIT_STEP_MS);
    }

    return got_sigusr2 ? 0 : -1;
}

/* Wait for the connection files to be created */
static int wait_for_fifos(const char *c2s_name, const char *s2c_name) {
    int attempts;

    for (attempts = 0; attempts < WAIT_ATTEMPTS; attempts++) {
        if (fifo_ready(c2s_name) && fifo_ready(s2c_name)) {
            return 0;
        }

        sleep_millis(WAIT_STEP_MS);
    }
    return -1;
}

/* Ask the server to create the client connection */
static int connect_to_server(pid_t server_pid, char *c2s_name, size_t c2s_size,
                             char *s2c_name, size_t s2c_size) {
    pid_t client_pid;

    client_pid = getpid();
    fifo_c2s_name(client_pid, c2s_name, c2s_size);
    fifo_s2c_name(client_pid, s2c_name, s2c_size);

    if (kill(server_pid, SIGUSR1) != 0) {
        return -1;
    }

    if (wait_for_acknowledgement() != 0) {
        return -1;
    }

    if (wait_for_fifos(c2s_name, s2c_name) != 0) {
        return -1;
    }
    return 0;
}

/* Open the connection files */
static int open_connection_fifos(const char *c2s_name, const char *s2c_name,
                                 int *c2s_fd, int *s2c_fd) {
    *s2c_fd = open(s2c_name, O_RDONLY | O_NONBLOCK);
    if (*s2c_fd < 0) {
        return -1;
    }

    *c2s_fd = open(c2s_name, O_WRONLY);
    if (*c2s_fd < 0) {
        close(*s2c_fd);
        *s2c_fd = -1;
        return -1;
    }
    return 0;
}

/* Write a command to the server */
static int write_all(int fd, const char *text) {
    size_t len = strlen(text);
    size_t total = 0;

    while (total < len) {
        ssize_t written = write(fd, text + total, len - total);

        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }

        if (written == 0) {
            return -1;
        }
        total += (size_t)written;
    }
    return 0;
}

/* Read a response from the server */
static int read_response(int fd, char *line, size_t size) {
    size_t used = 0;
    int attempts = 0;

    if (size == 0) {
        return -1;
    }

    while (used + 1 < size && attempts < RESPONSE_ATTEMPTS) {
        char byte;
        ssize_t nread = read(fd, &byte, 1);

        if (nread < 0) {
            if (errno == EINTR) {
                continue;
            }

            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                attempts++;
                sleep_millis(WAIT_STEP_MS);
                continue;
            }
            return -1;
        }

        if (nread == 0) {
            attempts++;
            sleep_millis(WAIT_STEP_MS);
            continue;
        }

        if (byte == '\n') {
            line[used] = '\0';
            return 1;
        }

        line[used] = byte;
        used++;
    }

    line[used] = '\0';
    return -1;
}

/* Remove trailing newline from input */
static void trim_command(char *line) {
    size_t len;

    len = strlen(line);
    if (len > 0 && line[len - 1] == '\n') {
        line[len - 1] = '\0';
    }
}

/* Check whether a command is a login request */
static int is_login_command(const char *line) {
    return strncmp(line, "Login ", 6) == 0 && line[6] != '\0';
}

/* Check whether a command may run before login */
static int command_allowed_before_login(const char *line) {
    return is_login_command(line) || strcmp(line, "Disconnect") == 0;
}

/* Copy the username from a login command */
static void copy_login_username(const char *line, char *username,
                                size_t username_size) {
    snprintf(username, username_size, "%s", line + 6);
}

/* Print the login response */
static int print_login_response(const char *response, const char *username) {
    if (strncmp(response, "Reject ", 7) == 0) {
        printf("%s\n", response);
        fflush(stdout);
        return -1;
    }

    printf("Welcome %s. Your balance is %s\n", username, response);
    fflush(stdout);
    return 0;
}

/* Print the RPC response */
static void print_rpc_response(const char *response) {
    if (strcmp(response, "-1") == 0) {
        printf("RPC Failed\n");
    } else if (strcmp(response, "-2") == 0) {
        printf("Value error\n");
    } else if (strcmp(response, "-3") == 0) {
        printf("Internal error\n");
    } else if (strcmp(response, "0") == 0) {
        printf("Success\n");
    } else if (strcmp(response, "0 -1") == 0) {
        printf("Data write failed\n");
    } else if (strcmp(response, "0 0 -1") == 0) {
        printf("Movie write failed\n");
    } else if (strcmp(response, "0 0 0") == 0) {
        printf("Success\n");
    } else if (strncmp(response, "0 ", 2) == 0) {
        printf("Success %s\n", response + 2);
    } else if (strncmp(response, "Reject ", 7) == 0) {
        printf("%s\n", response);
    } else {
        printf("%s\n", response);
    }

    fflush(stdout);
}

/* Send commands and print server responses */
static int command_loop(int c2s_fd, int s2c_fd) {
    char line[MAX_LINE];
    char command[MAX_LINE];
    char response[MAX_LINE];
    char username[MAX_USERNAME + 1];
    int logged_in = 0;

    while (fgets(line, sizeof(line), stdin) != NULL) {
        snprintf(command, sizeof(command), "%s", line);
        trim_command(command);

        if (!logged_in && !command_allowed_before_login(command)) {
            printf("Not logged in\n");
            fflush(stdout);
            continue;
        }

        if (write_all(c2s_fd, line) != 0) {
            return -1;
        }

        if (strcmp(command, "Disconnect") == 0) {
            return 0;
        }

        if (is_login_command(command)) {
            copy_login_username(command, username, sizeof(username));
        }

        if (read_response(s2c_fd, response, sizeof(response)) <= 0) {
            return -1;
        }

        if (is_login_command(command)) {
            if (print_login_response(response, username) != 0) {
                return 0;
            }
            logged_in = 1;
        } else {
            print_rpc_response(response);
        }

        if (strcmp(command, "Disconnect") == 0) {
            return 0;
        }
    }
    return 0;
}

/* Set up the client entry point */
int main(int argc, char **argv) {
    pid_t server_pid;
    char c2s_name[FIFO_NAME_SIZE];
    char s2c_name[FIFO_NAME_SIZE];
    int c2s_fd = -1;
    int s2c_fd = -1;
    int result;

    if (parse_server_pid(argc, argv, &server_pid) != 0) {
        fprintf(stderr, "Usage: %s <server pid>\n", argv[0]);
        return 1;
    }

    if (install_signal_handlers() != 0) {
        perror("sigaction");
        return 1;
    }

    if (connect_to_server(server_pid, c2s_name, sizeof(c2s_name), s2c_name,
                          sizeof(s2c_name)) != 0) {
        fprintf(stderr, "Failed to connect to server\n");
        return 1;
    }

    if (open_connection_fifos(c2s_name, s2c_name, &c2s_fd, &s2c_fd) != 0) {
        fprintf(stderr, "Failed to open connection\n");
        return 1;
    }

    result = command_loop(c2s_fd, s2c_fd);

    close(c2s_fd);
    close(s2c_fd);

    if (result != 0) {
        fprintf(stderr, "Failed to send command\n");
        return 1;
    }

    return 0;
}
