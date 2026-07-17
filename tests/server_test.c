#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SERVER_LOG "server_test.log"
#define USERS_FILE "users.txt"
#define USERS_BACKUP "users_test_backup.txt"
#define MAX_LINE 256
#define MAX_FIFO_NAME 64

static volatile sig_atomic_t got_sigusr2 = 0;

static void on_sigusr2(int signo) {
    (void)signo;
    got_sigusr2 = 1;
}

static void fifo_name(char *buf, size_t size, const char *prefix, pid_t pid) {
    snprintf(buf, size, "%s_%ld", prefix, (long)pid);
}

static void sleep_millis(long millis) {
    struct timespec delay;

    delay.tv_sec = millis / 1000;
    delay.tv_nsec = (millis % 1000) * 1000000L;

    while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {
    }
}

static int file_is_fifo(const char *path) {
    struct stat st;

    if (stat(path, &st) != 0) {
        return 0;
    }
    return S_ISFIFO(st.st_mode);
}

static int log_contains_pid(void) {
    FILE *file;
    char line[MAX_LINE];

    file = fopen(SERVER_LOG, "r");
    if (file == NULL) {
        return 0;
    }

    while (fgets(line, sizeof(line), file) != NULL) {
        if (strstr(line, "Server PID:") != NULL) {
            fclose(file);
            return 1;
        }
    }
    fclose(file);
    return 0;
}

static int write_all(int fd, const char *text) {
    size_t len = strlen(text);
    size_t written_total = 0;

    while (written_total < len) {
        ssize_t written = write(fd, text + written_total,
                                len - written_total);

        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }

        if (written == 0) {
            return -1;
        }
        written_total += (size_t)written;
    }
    return 0;
}

static int read_line_fd(int fd, char *buf, size_t size) {
    size_t used = 0;
    int attempts = 0;

    if (size == 0) {
        return -1;
    }

    while (used + 1 < size && attempts < 60) {
        char byte;
        ssize_t nread = read(fd, &byte, 1);

        if (nread < 0) {
            if (errno == EINTR) {
                continue;
            }

            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                attempts++;
                sleep_millis(50);
                continue;
            }
            return -1;
        }

        if (nread == 0) {
            if (used == 0) {
                attempts++;
                sleep_millis(50);
                continue;
            }
            buf[used] = '\0';
            return 0;
        }

        attempts = 0;

        if (byte == '\n') {
            buf[used] = '\0';
            return 1;
        }
        buf[used] = byte;
        used++;
    }
    buf[used] = '\0';
    return -1;
}

static int open_with_retry(const char *path, int flags) {
    int attempts;

    for (attempts = 0; attempts < 20; attempts++) {
        int fd = open(path, flags);

        if (fd >= 0) {
            return fd;
        }

        sleep_millis(100);
    }
    return -1;
}

static int copy_file(const char *from, const char *to) {
    FILE *src;
    FILE *dst;
    char buffer[256];
    size_t nread;

    src = fopen(from, "rb");
    if (src == NULL) {
        return -1;
    }

    dst = fopen(to, "wb");
    if (dst == NULL) {
        fclose(src);
        return -1;
    }

    while ((nread = fread(buffer, 1, sizeof(buffer), src)) > 0) {
        if (fwrite(buffer, 1, nread, dst) != nread) {
            fclose(src);
            fclose(dst);
            return -1;
        }
    }
    fclose(src);
    fclose(dst);
    return 0;
}

static int prepare_users_file(void) {
    FILE *file;

    unlink(USERS_BACKUP);
    if (access(USERS_FILE, F_OK) == 0) {
        if (copy_file(USERS_FILE, USERS_BACKUP) != 0) {
            perror("copy users.txt");
            return -1;
        }
    }

    file = fopen(USERS_FILE, "w");
    if (file == NULL) {
        perror("fopen users.txt");
        return -1;
    }

    fprintf(file, "TestUser 10\n");
    fprintf(file, "NoBalance 0\n");

    if (fclose(file) != 0) {
        return -1;
    }
    return 0;
}

static void restore_users_file(void) {
    unlink(USERS_FILE);

    if (access(USERS_BACKUP, F_OK) == 0) {
        rename(USERS_BACKUP, USERS_FILE);
    }
}

static void cleanup(pid_t server_pid, const char *c2s_name,
                    const char *s2c_name) {
    if (server_pid > 0) {
        kill(server_pid, SIGTERM);
        waitpid(server_pid, NULL, 0);
    }

    unlink(SERVER_LOG);
    unlink(c2s_name);
    unlink(s2c_name);
}

static pid_t start_server(void) {
    pid_t server_pid;

    server_pid = fork();
    if (server_pid < 0) {
        perror("fork");
        return -1;
    }

    if (server_pid == 0) {
        FILE *log;

        log = freopen(SERVER_LOG, "w", stdout);
        if (log == NULL) {
            _exit(1);
        }

        freopen(SERVER_LOG, "a", stderr);
        execl("./animate_server", "./animate_server", "2", (char *)NULL);
        _exit(1);
    }
    return server_pid;
}

static int wait_for_sigusr2(void) {
    int i;

    for (i = 0; i < 20 && !got_sigusr2; i++) {
        sleep_millis(100);
    }
    return got_sigusr2 ? 0 : -1;
}

static int test_connection(pid_t server_pid, const char *c2s_name,
                           const char *s2c_name) {
    if (kill(server_pid, 0) != 0) {
        fprintf(stderr, "FAIL [server]: process exited during startup\n");
        return -1;
    }
    printf("PASS [server]: process stayed alive after startup\n");

    if (!log_contains_pid()) {
        fprintf(stderr, "FAIL [server]: PID line was not printed\n");
        return -1;
    }
    printf("PASS [server]: printed PID line\n");

    if (kill(server_pid, SIGUSR1) != 0) {
        fprintf(stderr, "FAIL [connection]: could not send SIGUSR1\n");
        return -1;
    }
    printf("PASS [connection]: sent SIGUSR1 registration signal\n");

    if (wait_for_sigusr2() != 0) {
        fprintf(stderr, "FAIL [connection]: SIGUSR2 acknowledgement not received\n");
        return -1;
    }
    printf("PASS [connection]: received SIGUSR2 acknowledgement\n");

    if (!file_is_fifo(c2s_name)) {
        fprintf(stderr, "FAIL [connection]: FIFO_C2S was not created\n");
        return -1;
    }
    printf("PASS [connection]: created client-to-server FIFO\n");

    if (!file_is_fifo(s2c_name)) {
        fprintf(stderr, "FAIL [connection]: FIFO_S2C was not created\n");
        return -1;
    }
    printf("PASS [connection]: created server-to-client FIFO\n");

    return 0;
}

static int send_command(int c2s_fd, const char *command) {
    char line[MAX_LINE];

    snprintf(line, sizeof(line), "%s\n", command);
    return write_all(c2s_fd, line);
}

static int expect_response(int s2c_fd, const char *expected) {
    char line[MAX_LINE];
    int result;

    result = read_line_fd(s2c_fd, line, sizeof(line));
    if (result <= 0) {
        fprintf(stderr, "FAIL [response]: no response received\n");
        return -1;
    }

    if (strcmp(line, expected) != 0) {
        fprintf(stderr, "FAIL [response]: expected '%s' but got '%s'\n",
                expected, line);
        return -1;
    }
    printf("PASS [response]: received '%s'\n", expected);
    return 0;
}

static int expect_handle_response(int s2c_fd, unsigned long long *handle_out) {
    char line[MAX_LINE];
    unsigned long long handle;
    int result;

    result = read_line_fd(s2c_fd, line, sizeof(line));
    if (result <= 0) {
        fprintf(stderr, "FAIL [response]: no handle response received\n");
        return -1;
    }

    if (sscanf(line, "0 %llu", &handle) != 1) {
        fprintf(stderr, "FAIL [response]: expected handle response but got '%s'\n",
                line);
        return -1;
    }

    if (handle_out != NULL) {
        *handle_out = handle;
    }
    printf("PASS [response]: received handle response\n");
    return 0;
}

static int open_client_fifos(const char *c2s_name, const char *s2c_name,
                             int *c2s_fd, int *s2c_fd) {
    *s2c_fd = open_with_retry(s2c_name, O_RDONLY | O_NONBLOCK);
    if (*s2c_fd < 0) {
        fprintf(stderr, "FAIL [server]: could not open server-to-client FIFO\n");
        return -1;
    }

    *c2s_fd = open_with_retry(c2s_name, O_WRONLY);
    if (*c2s_fd < 0) {
        close(*s2c_fd);
        fprintf(stderr, "FAIL [server]: could not open client-to-server FIFO\n");
        return -1;
    }
    return 0;
}

static int test_login_and_basic_rpc(int c2s_fd, int s2c_fd) {
    unsigned long long canvas_id;
    unsigned long long sprite_id;
    char command[MAX_LINE];

    if (send_command(c2s_fd, "Login TestUser") != 0) {
        fprintf(stderr, "FAIL [login]: could not send valid login\n");
        return -1;
    }
    if (expect_response(s2c_fd, "10") != 0) {
        return -1;
    }
    printf("PASS [login]: valid user login returned balance\n");

    if (send_command(c2s_fd, "create_canvas 4 4 0") != 0) {
        fprintf(stderr, "FAIL [rpc]: could not send create_canvas\n");
        return -1;
    }
    if (expect_handle_response(s2c_fd, &canvas_id) != 0) {
        return -1;
    }
    printf("PASS [rpc]: create_canvas returned handle\n");

    snprintf(command, sizeof(command), "destroy_canvas %llu", canvas_id);
    if (send_command(c2s_fd, command) != 0) {
        fprintf(stderr, "FAIL [rpc]: could not send destroy_canvas\n");
        return -1;
    }
    if (expect_response(s2c_fd, "0") != 0) {
        return -1;
    }
    printf("PASS [rpc]: destroy_canvas succeeded\n");

    if (send_command(c2s_fd, "create_rectangle 2 2 1122867 1") != 0) {
        fprintf(stderr, "FAIL [rpc]: could not send create_rectangle\n");
        return -1;
    }
    if (expect_handle_response(s2c_fd, &sprite_id) != 0) {
        return -1;
    }
    printf("PASS [rpc]: create_rectangle returned handle\n");

    snprintf(command, sizeof(command), "destroy_sprite %llu", sprite_id);
    if (send_command(c2s_fd, command) != 0) {
        fprintf(stderr, "FAIL [rpc]: could not send destroy_sprite\n");
        return -1;
    }
    if (expect_response(s2c_fd, "0 0") != 0) {
        return -1;
    }
    printf("PASS [rpc]: destroy_sprite returned library result\n");

    return 0;
}

static int wait_for_fifo_close(int fd) {
    char byte;
    int attempts;

    for (attempts = 0; attempts < 40; attempts++) {
        ssize_t nread = read(fd, &byte, 1);

        if (nread == 0) {
            return 0;
        }

        if (nread < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            sleep_millis(50);
            continue;
        }

        if (nread < 0 && errno == EINTR) {
            continue;
        }
        return -1;
    }
    return -1;
}

static int test_rejected_login_closes_fifo(void) {
    pid_t server_pid;
    pid_t client_pid;
    char c2s_name[MAX_FIFO_NAME];
    char s2c_name[MAX_FIFO_NAME];
    int c2s_fd;
    int s2c_fd;
    int result;

    got_sigusr2 = 0;
    client_pid = getpid();
    fifo_name(c2s_name, sizeof(c2s_name), "FIFO_C2S", client_pid);
    fifo_name(s2c_name, sizeof(s2c_name), "FIFO_S2C", client_pid);

    server_pid = start_server();
    if (server_pid < 0) {
        return -1;
    }

    sleep_millis(500);

    if (test_connection(server_pid, c2s_name, s2c_name) != 0) {
        cleanup(server_pid, c2s_name, s2c_name);
        return -1;
    }

    if (open_client_fifos(c2s_name, s2c_name, &c2s_fd, &s2c_fd) != 0) {
        cleanup(server_pid, c2s_name, s2c_name);
        return -1;
    }

    if (send_command(c2s_fd, "Login GhostUser") != 0) {
        close(c2s_fd);
        close(s2c_fd);
        cleanup(server_pid, c2s_name, s2c_name);
        fprintf(stderr, "FAIL [reject]: could not send rejected login\n");
        return -1;
    }

    if (expect_response(s2c_fd, "Reject UNAUTHORISED") != 0) {
        close(c2s_fd);
        close(s2c_fd);
        cleanup(server_pid, c2s_name, s2c_name);
        return -1;
    }

    result = wait_for_fifo_close(s2c_fd);
    if (result != 0) {
        close(c2s_fd);
        close(s2c_fd);
        cleanup(server_pid, c2s_name, s2c_name);
        fprintf(stderr, "FAIL [reject]: server did not close FIFO after reject\n");
        return -1;
    }
    printf("PASS [reject]: server closed FIFO after rejected login\n");

    close(c2s_fd);
    close(s2c_fd);
    cleanup(server_pid, c2s_name, s2c_name);
    return 0;
}

int main(void) {
    struct sigaction action;
    pid_t server_pid;
    pid_t client_pid;
    char c2s_name[MAX_FIFO_NAME];
    char s2c_name[MAX_FIFO_NAME];
    int c2s_fd;
    int s2c_fd;

    if (prepare_users_file() != 0) {
        return 1;
    }

    client_pid = getpid();
    fifo_name(c2s_name, sizeof(c2s_name), "FIFO_C2S", client_pid);
    fifo_name(s2c_name, sizeof(s2c_name), "FIFO_S2C", client_pid);

    memset(&action, 0, sizeof(action));
    action.sa_handler = on_sigusr2;
    sigemptyset(&action.sa_mask);

    if (sigaction(SIGUSR2, &action, NULL) != 0) {
        perror("sigaction");
        restore_users_file();
        return 1;
    }

    server_pid = start_server();
    if (server_pid < 0) {
        restore_users_file();
        return 1;
    }

    sleep_millis(500);

    if (test_connection(server_pid, c2s_name, s2c_name) != 0) {
        cleanup(server_pid, c2s_name, s2c_name);
        restore_users_file();
        return 1;
    }

    if (open_client_fifos(c2s_name, s2c_name, &c2s_fd, &s2c_fd) != 0) {
        cleanup(server_pid, c2s_name, s2c_name);
        restore_users_file();
        return 1;
    }

    if (test_login_and_basic_rpc(c2s_fd, s2c_fd) != 0) {
        close(c2s_fd);
        close(s2c_fd);
        cleanup(server_pid, c2s_name, s2c_name);
        restore_users_file();
        return 1;
    }

    close(c2s_fd);
    close(s2c_fd);
    cleanup(server_pid, c2s_name, s2c_name);

    if (test_rejected_login_closes_fifo() != 0) {
        restore_users_file();
        return 1;
    }

    restore_users_file();
    return 0;
}
