#include "server.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_THREAD_COUNT 1024
#define POLL_TIMEOUT_MS 200
#define READ_BUF_SIZE 256

static int signal_pipe[2] = {-1, -1};

/* Record signal events through a pipe so the main loop can handle them safely */
static void signal_handler(int signo, siginfo_t *info, void *context) {
    pid_t pid = 0;

    (void)context;

    if (signo == SIGUSR1 && info != NULL) {
        pid = info->si_pid;
    }

    if (signal_pipe[1] >= 0) {
        (void)write(signal_pipe[1], &pid, sizeof(pid));
    }
}

/* Parse and validate the fixed worker thread count */
static int parse_thread_count(int argc, char **argv, int *thread_count) {
    long value;

    if (argc != 2 || thread_count == NULL) {
        return -1;
    }

    if (parse_long(argv[1], 1, MAX_THREAD_COUNT, &value) != 0) {
        return -1;
    }

    *thread_count = (int)value;
    return 0;
}

/* Put descriptors in nonblocking mode for the poll loop */
static int set_nonblocking(int fd) {
    int flags;

    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return -1;
    }

    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/* Install handlers for client registration and server shutdown */
static int install_signal_handlers(void) {
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = signal_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGUSR1, &sa, NULL) != 0 ||
        sigaction(SIGINT, &sa, NULL) != 0 ||
        sigaction(SIGTERM, &sa, NULL) != 0) {
        return -1;
    }
    return 0;
}

/* Worker threads take queued RPC tasks and execute them */
static void *worker_main(void *arg) {
    struct server_state *state = arg;
    struct task *task;

    while ((task = queue_pop(&state->queue)) != NULL) {
        process_task(state, task);
    }
    return NULL;
}

/* Create exactly the number of workers requested at startup */
static int start_workers(struct server_state *state, pthread_t *workers,
                          int thread_count) {
    int i;

    for (i = 0; i < thread_count; i++) {
        if (pthread_create(&workers[i], NULL, worker_main, state) != 0) {
            queue_stop(&state->queue);
            while (i > 0) {
                i--;
                pthread_join(workers[i], NULL);
            }
            return -1;
        }
    }
    return 0;
}

/* Stop the queue first so blocked workers can exit cleanly */
static void stop_workers(struct server_state *state, pthread_t *workers,
                         int thread_count) {
    int i;

    queue_stop(&state->queue);
    for (i = 0; i < thread_count; i++) {
        pthread_join(workers[i], NULL);
    }
}

/* Initialise each client state and derive the FIFO names */
static void init_client(struct client *client, pid_t pid) {
    memset(client, 0, sizeof(*client));
    client->pid = pid;
    client->c2s_fd = -1;
    client->c2s_keep_fd = -1;
    client->s2c_fd = -1;
    client->connected = 1;
    client->logged_in = 0;
    client->reject_pending = 0;
    client->closing = 0;
    client->reject_ticks = 0;
    client->blocked = 0;
    client->blocked_canvas = 0;
    client->username[0] = '\0';
    client->input_len = 0;
    client->next_seq = 0;
    client->next_write_seq = 0;
    client->responses = NULL;
    client->next = NULL;

    fifo_c2s_name(pid, client->c2s_name, sizeof(client->c2s_name));
    fifo_s2c_name(pid, client->s2c_name, sizeof(client->s2c_name));
}

/* Recreate the two FIFOs used for the client connection */
static int create_client_fifos(struct client *client) {
    unlink(client->c2s_name);
    unlink(client->s2c_name);

    if (mkfifo(client->c2s_name, 0600) != 0) {
        return -1;
    }
    if (mkfifo(client->s2c_name, 0600) != 0) {
        unlink(client->c2s_name);
        return -1;
    }
    return 0;
}

/* Open the client-to-server FIFO and keep it alive for polling */
static int open_client_read_fifo(struct client *client) {
    client->c2s_fd = open(client->c2s_name, O_RDONLY | O_NONBLOCK);
    if (client->c2s_fd < 0) {
        return -1;
    }

    client->c2s_keep_fd = open(client->c2s_name, O_WRONLY | O_NONBLOCK);
    if (client->c2s_keep_fd < 0) {
        close(client->c2s_fd);
        client->c2s_fd = -1;
        return -1;
    }
    return 0;
}

/* Open the server-to-client FIFO when client is ready */
static void try_open_client_write_fifo(struct client *client) {
    if (client == NULL || !client->connected || client->s2c_fd >= 0) {
        return;
    }

    client->s2c_fd = open(client->s2c_name, O_WRONLY | O_NONBLOCK);
    if (client->s2c_fd < 0) {
        client->s2c_fd = -1;
    }
}

/* Register a client */
static void register_client(struct server_state *state, pid_t pid) {
    struct client *client;

    if (pid <= 0) {
        return;
    }

    client = calloc(1, sizeof(*client));
    if (client == NULL) {
        return;
    }

    init_client(client, pid);

    if (create_client_fifos(client) != 0 ||
        open_client_read_fifo(client) != 0) {
        unlink(client->c2s_name);
        unlink(client->s2c_name);
        free(client);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    client->next = state->clients;
    state->clients = client;
    pthread_mutex_unlock(&state->mutex);

    (void)kill(pid, SIGUSR2);
}

/* Append a response */
static void response_append_locked(struct client *client,
                                   struct response *response) {
    struct response *tail;

    if (client->responses == NULL) {
        client->responses = response;
        return;
    }

    tail = client->responses;
    while (tail->next != NULL) {
        tail = tail->next;
    }
    tail->next = response;
}

/* Package a client command as a queued RPC task */
static void submit_client_line(struct server_state *state, struct client *client,
                               const char *line) {
    struct task *task;
    struct response *response;

    task = calloc(1, sizeof(*task));
    if (task == NULL) {
        return;
    }

    pthread_mutex_lock(&state->mutex);
    if (!client->connected) {
        pthread_mutex_unlock(&state->mutex);
        free(task);
        return;
    }

    response = response_create(client->next_seq);
    if (response == NULL) {
        pthread_mutex_unlock(&state->mutex);
        free(task);
        return;
    }

    client->next_seq++;
    response_append_locked(client, response);
    pthread_mutex_unlock(&state->mutex);

    task->client = client;
    task->response = response;
    snprintf(task->line, sizeof(task->line), "%s", line);
    task->next = NULL;

    if (queue_push(&state->queue, task) != 0) {
        response_finish(state, response, "-3");
        free(task);
    }
}

/* Buffer bytes until command arrives */
static void handle_client_byte(struct server_state *state, struct client *client,
                               char byte) {
    if (byte == '\n') {
        client->input[client->input_len] = '\0';
        submit_client_line(state, client, client->input);
        client->input_len = 0;
        return;
    }

    if (client->input_len + 1 >= sizeof(client->input)) {
        client->input_len = 0;
        return;
    }

    client->input[client->input_len] = byte;
    client->input_len++;
}

/* Drain all available commands from a client's FIFO */
static void read_client_requests(struct server_state *state,
                                 struct client *client) {
    char buffer[READ_BUF_SIZE];
    ssize_t nread;
    ssize_t i;

    if (client == NULL || !client->connected || client->blocked ||
        client->c2s_fd < 0) {
        return;
    }

    for (;;) {
        nread = read(client->c2s_fd, buffer, sizeof(buffer));
        if (nread > 0) {
            for (i = 0; i < nread; i++) {
                handle_client_byte(state, client, buffer[i]);
            }
            continue;
        }

        if (nread == 0) {
            pthread_mutex_lock(&state->mutex);
            disconnect_client(state, client);
            pthread_mutex_unlock(&state->mutex);
            return;
        }

        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        }

        pthread_mutex_lock(&state->mutex);
        disconnect_client(state, client);
        pthread_mutex_unlock(&state->mutex);
        return;
    }
}

/* Write a protocol response */
static int write_response_line(int fd, const char *text) {
    char line[MAX_LINE + 2];
    int len;
    ssize_t written;

    len = snprintf(line, sizeof(line), "%s\n", text);
    if (len < 0 || (size_t)len >= sizeof(line)) {
        return -1;
    }

    written = write(fd, line, (size_t)len);
    if (written < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 1;
        }
        return -1;
    }

    if (written != len) {
        return 1;
    }
    return 0;
}

/* Write ready responses for a client in sequence */
static void flush_client_responses(struct server_state *state,
                                   struct client *client) {
    struct response *response;
    int result;

    if (client == NULL || !client->connected) {
        return;
    }

    try_open_client_write_fifo(client);
    if (client->s2c_fd < 0) {
        return;
    }

    pthread_mutex_lock(&state->mutex);

    while (client->responses != NULL) {
        response = client->responses;

        if (!response->ready || response->seq != client->next_write_seq) {
            break;
        }

        result = write_response_line(client->s2c_fd, response->text);
        if (result > 0) {
            break;
        }

        if (result < 0) {
            disconnect_client(state, client);
            break;
        }

        if (strncmp(response->text, "Reject ", 7) == 0) {
            client->reject_pending = 1;
            client->reject_ticks = 5;
        }

        client->responses = response->next;
        client->next_write_seq++;
        free(response);
    }
    pthread_mutex_unlock(&state->mutex);
}

/* Flush pending responses for each connected client */
static void flush_all_responses(struct server_state *state) {
    struct client *client;

    pthread_mutex_lock(&state->mutex);
    client = state->clients;
    while (client != NULL) {
        try_open_client_write_fifo(client);
        client = client->next;
    }
    pthread_mutex_unlock(&state->mutex);

    client = state->clients;
    while (client != NULL) {
        flush_client_responses(state, client);
        client = client->next;
    }
}

/* Free queued responses */
static void free_response_list(struct response *response) {
    struct response *next;

    while (response != NULL) {
        next = response->next;
        free(response);
        response = next;
    }
}

/* Remove disconnected clients */
static void free_disconnected_clients_locked(struct server_state *state) {
    struct client *client = state->clients;
    struct client *prev = NULL;

    while (client != NULL) {
        struct client *next = client->next;

        if (!client->connected && client->responses == NULL) {
            if (prev == NULL) {
                state->clients = next;
            } else {
                prev->next = next;
            }

            free_response_list(client->responses);
            free(client);
        } else {
            prev = client;
        }

        client = next;
    }
}

/* Clean up disconnected and rejected clients */
static void cleanup_clients(struct server_state *state) {
    struct client *client;

    pthread_mutex_lock(&state->mutex);
    client = state->clients;

    while (client != NULL) {
        if (client->connected && client->pid > 0 &&
            kill(client->pid, 0) != 0 && errno == ESRCH) {
            disconnect_client(state, client);
        }

        if (client->connected && client->reject_pending) {
            if (client->reject_ticks <= 0) {
                disconnect_client(state, client);
            } else {
                client->reject_ticks--;
            }
        }
        client = client->next;
    }

    free_disconnected_clients_locked(state);
    pthread_mutex_unlock(&state->mutex);
}

/* Clear notification bytes after responses ready */
static void drain_fd(int fd) {
    char buffer[64];

    while (read(fd, buffer, sizeof(buffer)) > 0) {
    }
}

/* Convert queued signal notifications into server actions */
static void handle_signal_events(struct server_state *state) {
    pid_t pid;
    ssize_t nread;

    for (;;) {
        nread = read(signal_pipe[0], &pid, sizeof(pid));
        if (nread == (ssize_t)sizeof(pid)) {
            if (pid == 0) {
                state->running = 0;
            } else {
                register_client(state, pid);
            }
            continue;
        }

        if (nread < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return;
        }
        return;
    }
}

/* Count active readable client FIFOs */
static int count_poll_clients(struct server_state *state) {
    struct client *client;
    int count = 0;

    pthread_mutex_lock(&state->mutex);
    for (client = state->clients; client != NULL; client = client->next) {
        if (client->connected && !client->blocked && client->c2s_fd >= 0) {
            count++;
        }
    }
    pthread_mutex_unlock(&state->mutex);

    return count;
}

/* Build a poll set for the current connected clients */
static int build_poll_arrays(struct server_state *state, int notify_read_fd,
                             struct pollfd **fds_out,
                             struct client ***clients_out) {
    struct pollfd *fds;
    struct client **clients;
    struct client *client;
    int count;
    int index;

    count = count_poll_clients(state);
    fds = calloc((size_t)count + 2, sizeof(*fds));
    clients = calloc((size_t)count + 2, sizeof(*clients));
    if (fds == NULL || clients == NULL) {
        free(fds);
        free(clients);
        return -1;
    }

    fds[0].fd = signal_pipe[0];
    fds[0].events = POLLIN;
    clients[0] = NULL;

    fds[1].fd = notify_read_fd;
    fds[1].events = POLLIN;
    clients[1] = NULL;

    index = 2;

    pthread_mutex_lock(&state->mutex);
    for (client = state->clients; client != NULL; client = client->next) {
        if (client->connected && !client->blocked && client->c2s_fd >= 0) {
            fds[index].fd = client->c2s_fd;
            fds[index].events = POLLIN;
            clients[index] = client;
            index++;
        }
    }
    pthread_mutex_unlock(&state->mutex);

    *fds_out = fds;
    *clients_out = clients;
    return index;
}

/* Main server loop for signals, client input, responses and cleanup */
static void event_loop(struct server_state *state, int notify_read_fd) {
    struct pollfd *fds;
    struct client **clients;
    int nfds;
    int ready;
    int i;

    while (state->running) {
        flush_all_responses(state);
        cleanup_clients(state);

        nfds = build_poll_arrays(state, notify_read_fd, &fds, &clients);
        if (nfds < 0) {
            break;
        }

        ready = poll(fds, (nfds_t)nfds, POLL_TIMEOUT_MS);
        if (ready < 0) {
            free(fds);
            free(clients);

            if (errno == EINTR) {
                continue;
            }
            break;
        }

        if (ready > 0) {
            if ((fds[0].revents & POLLIN) != 0) {
                handle_signal_events(state);
            }

            if ((fds[1].revents & POLLIN) != 0) {
                drain_fd(notify_read_fd);
                flush_all_responses(state);
            }

            for (i = 2; i < nfds; i++) {
                if ((fds[i].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                    read_client_requests(state, clients[i]);
                }
            }
        }

        free(fds);
        free(clients);
    }
}

/* Close both ends of a pipe */
static void close_pipe_pair(int pipe_fds[2]) {
    if (pipe_fds[0] >= 0) {
        close(pipe_fds[0]);
        pipe_fds[0] = -1;
    }
    if (pipe_fds[1] >= 0) {
        close(pipe_fds[1]);
        pipe_fds[1] = -1;
    }
}

/* Start the server, run the event loop and clean up on exit */
int main(int argc, char **argv) {
    struct server_state state;
    pthread_t *workers;
    int thread_count;
    int notify_pipe[2];

    notify_pipe[0] = -1;
    notify_pipe[1] = -1;

    if (parse_thread_count(argc, argv, &thread_count) != 0) {
        fprintf(stderr, "Usage: %s <threadpool size>\n", argv[0]);
        return 1;
    }

    if (pipe(signal_pipe) != 0) {
        perror("pipe");
        return 1;
    }

    if (pipe(notify_pipe) != 0) {
        perror("pipe");
        close_pipe_pair(signal_pipe);
        return 1;
    }

    if (set_nonblocking(signal_pipe[0]) != 0 ||
        set_nonblocking(signal_pipe[1]) != 0 ||
        set_nonblocking(notify_pipe[0]) != 0 ||
        set_nonblocking(notify_pipe[1]) != 0) {
        perror("fcntl");
        close_pipe_pair(signal_pipe);
        close_pipe_pair(notify_pipe);
        return 1;
    }

    if (install_signal_handlers() != 0) {
        perror("sigaction");
        close_pipe_pair(signal_pipe);
        close_pipe_pair(notify_pipe);
        return 1;
    }

    server_state_init(&state, notify_pipe[1]);

    workers = calloc((size_t)thread_count, sizeof(*workers));
    if (workers == NULL) {
        server_state_destroy(&state);
        close_pipe_pair(signal_pipe);
        close_pipe_pair(notify_pipe);
        return 1;
    }

    if (start_workers(&state, workers, thread_count) != 0) {
        free(workers);
        server_state_destroy(&state);
        close_pipe_pair(signal_pipe);
        close_pipe_pair(notify_pipe);
        return 1;
    }

    printf("Server PID: %ld.\n", (long)getpid());
    fflush(stdout);

    event_loop(&state, notify_pipe[0]);

    stop_workers(&state, workers, thread_count);

    free(workers);
    server_state_destroy(&state);
    close_pipe_pair(signal_pipe);
    close_pipe_pair(notify_pipe);

    return 0;
}
