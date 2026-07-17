#include "rpc.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_ARGS 12
#define MAX_FILENAME 128

static int split_line(char *line, char **argv, int max_args) {
    int argc = 0;
    char *save = NULL;
    char *tok = strtok_r(line, " \t\r\n", &save);

    while (tok != NULL && argc < max_args) {
        argv[argc++] = tok;
        tok = strtok_r(NULL, " \t\r\n", &save);
    }
    if (tok != NULL) {
        return -1;
    }
    return argc;
}

static void finish_code(struct server_state *state, struct response *response,
                        int code) {
    char buf[32];

    snprintf(buf, sizeof(buf), "%d", code);
    response_finish(state, response, buf);
}

static int require_login(struct server_state *state, struct task *task) {
    int ok;

    pthread_mutex_lock(&state->mutex);
    ok = task->client != NULL && task->client->connected &&
         task->client->logged_in;
    pthread_mutex_unlock(&state->mutex);
    return ok;
}

static int read_user_balance(const char *username, long *balance) {
    FILE *file;
    char name[MAX_USERNAME + 2];
    long value;

    if (!valid_username(username) || balance == NULL) {
        return -1;
    }

    file = fopen("users.txt", "r");
    if (file == NULL) {
        return -1;
    }

    while (fscanf(file, " %33s %ld", name, &value) == 2) {
        if (strcmp(name, username) == 0) {
            fclose(file);
            *balance = value;
            return 0;
        }
    }
    fclose(file);
    return -1;
}

static int username_known(const char *username) {
    long balance;

    return read_user_balance(username, &balance) == 0;
}

static int filename_safe(const char *name) {
    size_t i;
    size_t len;

    if (name == NULL) {
        return 0;
    }

    len = strlen(name);
    if (len == 0 || len > MAX_FILENAME) {
        return 0;
    }

    for (i = 0; i < len; i++) {
        char c = name[i];

        if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
            !(c >= '0' && c <= '9') && c != '_' && c != '-' && c != '.') {
            return 0;
        }
    }

    return 1;
}

static uint64_t next_handle_locked(struct server_state *state) {
    uint64_t id = state->next_handle++;

    if (id == 0) {
        id = state->next_handle++;
    }
    return id;
}

static struct canvas_entry *find_canvas_locked(struct server_state *state,
                                               uint64_t id) {
    struct canvas_entry *canvas;

    if (id == 0) {
        return NULL;
    }
    for (canvas = state->canvases; canvas != NULL; canvas = canvas->next) {
        if (canvas->id == id && !canvas->destroyed) {
            return canvas;
        }
    }
    return NULL;
}

static struct sprite_entry *find_sprite_locked(struct server_state *state,
                                               uint64_t id) {
    struct sprite_entry *sprite;

    if (id == 0) {
        return NULL;
    }
    for (sprite = state->sprites; sprite != NULL; sprite = sprite->next) {
        if (sprite->id == id && !sprite->destroyed) {
            return sprite;
        }
    }
    return NULL;
}

static struct placement_entry *find_placement_locked(struct server_state *state,
                                                     uint64_t id) {
    struct placement_entry *placement;

    if (id == 0) {
        return NULL;
    }
    for (placement = state->placements; placement != NULL;
         placement = placement->next) {
        if (placement->id == id && !placement->destroyed) {
            return placement;
        }
    }
    return NULL;
}

static int client_owns_sprite(struct client *client,
                              struct sprite_entry *sprite) {
    if (client == NULL || sprite == NULL || !client->logged_in) {
        return 0;
    }

    return strcmp(client->username, sprite->owner) == 0;
}

static int share_already_added(struct canvas_entry *canvas,
                               const char *username) {
    struct shared_user *share;

    for (share = canvas->shares; share != NULL; share = share->next) {
        if (strcmp(share->username, username) == 0) {
            return 1;
        }
    }
    return 0;
}

static void handle_login(struct server_state *state, struct task *task,
                         int argc, char **argv) {
    long balance;
    char reply[MAX_LINE];

    if (argc != 2 || !valid_username(argv[1])) {
        response_finish(state, task->response, "Reject UNAUTHORISED");
        return;
    }
    if (read_user_balance(argv[1], &balance) != 0) {
        response_finish(state, task->response, "Reject UNAUTHORISED");
        return;
    }
    if (balance <= 0) {
        response_finish(state, task->response, "Reject BALANCE");
        return;
    }

    pthread_mutex_lock(&state->mutex);
    task->client->logged_in = 1;
    snprintf(task->client->username, sizeof(task->client->username), "%s",
             argv[1]);
    pthread_mutex_unlock(&state->mutex);

    snprintf(reply, sizeof(reply), "%ld", balance);
    response_finish(state, task->response, reply);
}

static void handle_create_canvas(struct server_state *state, struct task *task,
                                 int argc, char **argv) {
    size_t height;
    size_t width;
    uint32_t colour;
    struct canvas *raw;
    struct canvas_entry *entry;
    uint64_t id;
    char reply[MAX_LINE];

    if (argc != 4 || parse_size_value(argv[1], &height) != 0 ||
        parse_size_value(argv[2], &width) != 0 ||
        parse_u32_value(argv[3], &colour) != 0 || height == 0 || width == 0) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    raw = animate_create_canvas(height, width, colour);
    if (raw == NULL) {
        finish_code(state, task->response, RPC_INTERNAL_ERROR);
        return;
    }

    entry = calloc(1, sizeof(*entry));
    if (entry == NULL) {
        animate_destroy_canvas(raw);
        finish_code(state, task->response, RPC_INTERNAL_ERROR);
        return;
    }

    pthread_mutex_init(&entry->canvas_mutex, NULL);
    pthread_mutex_lock(&state->mutex);
    id = next_handle_locked(state);
    entry->id = id;
    entry->canvas = raw;
    entry->height = height;
    entry->width = width;
    snprintf(entry->owner, sizeof(entry->owner), "%s", task->client->username);
    entry->shares = NULL;
    entry->destroyed = 0;
    entry->next = state->canvases;
    state->canvases = entry;
    pthread_mutex_unlock(&state->mutex);

    snprintf(reply, sizeof(reply), "0 %llu", (unsigned long long)id);
    response_finish(state, task->response, reply);
}

static void mark_canvas_placements_destroyed_locked(struct server_state *state,
                                                    uint64_t canvas_id) {
    struct placement_entry *placement;

    for (placement = state->placements; placement != NULL;
         placement = placement->next) {
        if (placement->canvas_id == canvas_id && !placement->destroyed) {
            placement->placement = NULL;
            placement->destroyed = 1;
        }
    }
}

static void handle_destroy_canvas(struct server_state *state, struct task *task,
                                  int argc, char **argv) {
    uint64_t id;
    struct canvas_entry *canvas;
    struct canvas *raw;

    if (argc != 2 || parse_u64(argv[1], &id) != 0 || id == 0) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    canvas = find_canvas_locked(state, id);
    if (canvas == NULL || !client_has_canvas_access(task->client, canvas)) {
        pthread_mutex_unlock(&state->mutex);
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    pthread_mutex_lock(&canvas->canvas_mutex);
    raw = canvas->canvas;
    canvas->canvas = NULL;
    canvas->destroyed = 1;
    mark_canvas_placements_destroyed_locked(state, id);
    pthread_mutex_unlock(&canvas->canvas_mutex);
    pthread_mutex_unlock(&state->mutex);

    if (raw != NULL) {
        animate_destroy_canvas(raw);
    }
    response_finish(state, task->response, "0");
}

static void handle_create_sprite(struct server_state *state, struct task *task,
                                 int argc, char **argv) {
    struct sprite *raw;
    struct sprite_entry *entry;
    uint64_t id;
    char reply[MAX_LINE];

    if (argc != 2 || argv[1][0] == '\0') {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    raw = animate_create_sprite(argv[1]);
    if (raw == NULL) {
        finish_code(state, task->response, RPC_INTERNAL_ERROR);
        return;
    }

    entry = calloc(1, sizeof(*entry));
    if (entry == NULL) {
        (void)animate_destroy_sprite(raw);
        finish_code(state, task->response, RPC_INTERNAL_ERROR);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    id = next_handle_locked(state);
    entry->id = id;
    entry->sprite = raw;
    snprintf(entry->owner, sizeof(entry->owner), "%s", task->client->username);
    entry->destroyed = 0;
    entry->next = state->sprites;
    state->sprites = entry;
    pthread_mutex_unlock(&state->mutex);

    snprintf(reply, sizeof(reply), "0 %llu", (unsigned long long)id);
    response_finish(state, task->response, reply);
}

static void handle_create_rectangle(struct server_state *state,
                                    struct task *task, int argc,
                                    char **argv) {
    size_t width;
    size_t height;
    uint32_t colour;
    int filled;
    struct sprite *raw;
    struct sprite_entry *entry;
    uint64_t id;
    char reply[MAX_LINE];

    if (argc != 5 || parse_size_value(argv[1], &width) != 0 ||
        parse_size_value(argv[2], &height) != 0 ||
        parse_u32_value(argv[3], &colour) != 0 ||
        parse_bool_value(argv[4], &filled) != 0 || width == 0 ||
        height == 0) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    raw = animate_create_rectangle(width, height, colour, filled);
    if (raw == NULL) {
        finish_code(state, task->response, RPC_INTERNAL_ERROR);
        return;
    }

    entry = calloc(1, sizeof(*entry));
    if (entry == NULL) {
        (void)animate_destroy_sprite(raw);
        finish_code(state, task->response, RPC_INTERNAL_ERROR);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    id = next_handle_locked(state);
    entry->id = id;
    entry->sprite = raw;
    snprintf(entry->owner, sizeof(entry->owner), "%s", task->client->username);
    entry->destroyed = 0;
    entry->next = state->sprites;
    state->sprites = entry;
    pthread_mutex_unlock(&state->mutex);

    snprintf(reply, sizeof(reply), "0 %llu", (unsigned long long)id);
    response_finish(state, task->response, reply);
}

static void handle_create_circle(struct server_state *state, struct task *task,
                                 int argc, char **argv) {
    size_t radius;
    uint32_t colour;
    int filled;
    struct sprite *raw;
    struct sprite_entry *entry;
    uint64_t id;
    char reply[MAX_LINE];

    if (argc != 4 || parse_size_value(argv[1], &radius) != 0 ||
        parse_u32_value(argv[2], &colour) != 0 ||
        parse_bool_value(argv[3], &filled) != 0 || radius == 0) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    raw = animate_create_circle(radius, colour, filled);
    if (raw == NULL) {
        finish_code(state, task->response, RPC_INTERNAL_ERROR);
        return;
    }

    entry = calloc(1, sizeof(*entry));
    if (entry == NULL) {
        (void)animate_destroy_sprite(raw);
        finish_code(state, task->response, RPC_INTERNAL_ERROR);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    id = next_handle_locked(state);
    entry->id = id;
    entry->sprite = raw;
    snprintf(entry->owner, sizeof(entry->owner), "%s", task->client->username);
    entry->destroyed = 0;
    entry->next = state->sprites;
    state->sprites = entry;
    pthread_mutex_unlock(&state->mutex);

    snprintf(reply, sizeof(reply), "0 %llu", (unsigned long long)id);
    response_finish(state, task->response, reply);
}

static void handle_destroy_sprite(struct server_state *state,
                                  struct task *task, int argc, char **argv) {
    uint64_t id;
    struct sprite_entry *sprite;
    struct sprite *raw;
    int destroy_failed;

    if (argc != 2 || parse_u64(argv[1], &id) != 0 || id == 0) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    sprite = find_sprite_locked(state, id);
    if (sprite == NULL || !client_owns_sprite(task->client, sprite)) {
        pthread_mutex_unlock(&state->mutex);
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    raw = sprite->sprite;
    destroy_failed = animate_destroy_sprite(raw);
    if (destroy_failed) {
        pthread_mutex_unlock(&state->mutex);
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    sprite->sprite = NULL;
    sprite->destroyed = 1;
    pthread_mutex_unlock(&state->mutex);

    response_finish(state, task->response, "0 0");
}

static void handle_place_sprite(struct server_state *state, struct task *task,
                                int argc, char **argv) {
    uint64_t canvas_id;
    uint64_t sprite_id;
    ssize_t x;
    ssize_t y;
    struct canvas_entry *canvas;
    struct sprite_entry *sprite;
    struct sprite_placement *raw;
    struct placement_entry *entry;
    uint64_t id;
    char reply[MAX_LINE];

    if (argc != 5 || parse_u64(argv[1], &canvas_id) != 0 ||
        parse_u64(argv[2], &sprite_id) != 0 ||
        parse_ssize_value(argv[3], &x) != 0 ||
        parse_ssize_value(argv[4], &y) != 0 || canvas_id == 0 ||
        sprite_id == 0) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    entry = calloc(1, sizeof(*entry));
    if (entry == NULL) {
        finish_code(state, task->response, RPC_INTERNAL_ERROR);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    canvas = find_canvas_locked(state, canvas_id);
    sprite = find_sprite_locked(state, sprite_id);
    if (canvas == NULL || sprite == NULL ||
        !client_has_canvas_access(task->client, canvas) ||
        !client_owns_sprite(task->client, sprite)) {
        pthread_mutex_unlock(&state->mutex);
        free(entry);
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    pthread_mutex_lock(&canvas->canvas_mutex);
    raw = animate_place_sprite(canvas->canvas, sprite->sprite, x, y);
    pthread_mutex_unlock(&canvas->canvas_mutex);

    if (raw == NULL) {
        pthread_mutex_unlock(&state->mutex);
        free(entry);
        finish_code(state, task->response, RPC_INTERNAL_ERROR);
        return;
    }

    id = next_handle_locked(state);
    entry->id = id;
    entry->placement = raw;
    entry->canvas_id = canvas_id;
    entry->sprite_id = sprite_id;
    entry->destroyed = 0;
    entry->next = state->placements;
    state->placements = entry;
    pthread_mutex_unlock(&state->mutex);

    snprintf(reply, sizeof(reply), "0 %llu", (unsigned long long)id);
    response_finish(state, task->response, reply);
}

static int get_placement_canvas_locked(struct server_state *state,
                                       struct task *task,
                                       uint64_t placement_id,
                                       struct placement_entry **placement_out,
                                       struct canvas_entry **canvas_out) {
    struct placement_entry *placement;
    struct canvas_entry *canvas;

    placement = find_placement_locked(state, placement_id);
    if (placement == NULL || placement->placement == NULL) {
        return -1;
    }

    canvas = find_canvas_locked(state, placement->canvas_id);
    if (canvas == NULL || !client_has_canvas_access(task->client, canvas)) {
        return -1;
    }

    *placement_out = placement;
    *canvas_out = canvas;
    return 0;
}

static void handle_placement_move(struct server_state *state,
                                  struct task *task, int argc, char **argv,
                                  const char *command) {
    uint64_t id;
    struct placement_entry *placement;
    struct canvas_entry *canvas;

    if (argc != 2 || parse_u64(argv[1], &id) != 0 || id == 0) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    if (get_placement_canvas_locked(state, task, id, &placement, &canvas) != 0) {
        pthread_mutex_unlock(&state->mutex);
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    pthread_mutex_lock(&canvas->canvas_mutex);
    if (strcmp(command, "placement_up") == 0) {
        animate_placement_up(placement->placement);
    } else if (strcmp(command, "placement_down") == 0) {
        animate_placement_down(placement->placement);
    } else if (strcmp(command, "placement_top") == 0) {
        animate_placement_top(placement->placement);
    } else {
        animate_placement_bottom(placement->placement);
    }
    pthread_mutex_unlock(&canvas->canvas_mutex);
    pthread_mutex_unlock(&state->mutex);

    response_finish(state, task->response, "0");
}

static void handle_destroy_placement(struct server_state *state,
                                     struct task *task, int argc,
                                     char **argv) {
    uint64_t id;
    struct placement_entry *placement;
    struct canvas_entry *canvas;
    struct sprite_placement *raw;

    if (argc != 2 || parse_u64(argv[1], &id) != 0 || id == 0) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    if (get_placement_canvas_locked(state, task, id, &placement, &canvas) != 0) {
        pthread_mutex_unlock(&state->mutex);
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    pthread_mutex_lock(&canvas->canvas_mutex);
    raw = placement->placement;
    placement->placement = NULL;
    placement->destroyed = 1;
    if (raw != NULL) {
        animate_destroy_placement(raw);
    }
    pthread_mutex_unlock(&canvas->canvas_mutex);
    pthread_mutex_unlock(&state->mutex);

    response_finish(state, task->response, "0");
}

static void handle_set_animation_params(struct server_state *state,
                                        struct task *task, int argc,
                                        char **argv) {
    uint64_t id;
    ssize_t vx;
    ssize_t vy;
    ssize_t ax;
    ssize_t ay;
    struct placement_entry *placement;
    struct canvas_entry *canvas;

    if (argc != 6 || parse_u64(argv[1], &id) != 0 ||
        parse_ssize_value(argv[2], &vx) != 0 ||
        parse_ssize_value(argv[3], &vy) != 0 ||
        parse_ssize_value(argv[4], &ax) != 0 ||
        parse_ssize_value(argv[5], &ay) != 0 || id == 0) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    if (get_placement_canvas_locked(state, task, id, &placement, &canvas) != 0) {
        pthread_mutex_unlock(&state->mutex);
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    pthread_mutex_lock(&canvas->canvas_mutex);
    animate_set_animation_params(placement->placement, vx, vy, ax, ay);
    pthread_mutex_unlock(&canvas->canvas_mutex);
    pthread_mutex_unlock(&state->mutex);

    response_finish(state, task->response, "0");
}

static void handle_share_canvas(struct server_state *state, struct task *task,
                                int argc, char **argv) {
    uint64_t canvas_id;
    struct canvas_entry *canvas;
    struct shared_user *share;

    if (argc != 3 || parse_u64(argv[1], &canvas_id) != 0 ||
        canvas_id == 0 || !valid_username(argv[2]) ||
        !username_known(argv[2])) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    share = calloc(1, sizeof(*share));
    if (share == NULL) {
        finish_code(state, task->response, RPC_INTERNAL_ERROR);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    canvas = find_canvas_locked(state, canvas_id);
    if (canvas == NULL || !client_has_canvas_access(task->client, canvas)) {
        pthread_mutex_unlock(&state->mutex);
        free(share);
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    if (strcmp(canvas->owner, argv[2]) == 0 ||
        share_already_added(canvas, argv[2])) {
        pthread_mutex_unlock(&state->mutex);
        free(share);
        response_finish(state, task->response, "0");
        return;
    }

    snprintf(share->username, sizeof(share->username), "%s", argv[2]);
    share->next = canvas->shares;
    canvas->shares = share;
    pthread_mutex_unlock(&state->mutex);

    response_finish(state, task->response, "0");
}

static void handle_barrier(struct server_state *state, struct task *task,
                           int argc, char **argv) {
    uint64_t canvas_id;
    struct canvas_entry *canvas;
    struct barrier_waiter *waiter;

    if (argc != 2 || parse_u64(argv[1], &canvas_id) != 0 ||
        canvas_id == 0) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    waiter = calloc(1, sizeof(*waiter));
    if (waiter == NULL) {
        finish_code(state, task->response, RPC_INTERNAL_ERROR);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    canvas = find_canvas_locked(state, canvas_id);
    if (canvas == NULL || !client_has_canvas_access(task->client, canvas)) {
        pthread_mutex_unlock(&state->mutex);
        free(waiter);
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    waiter->client = task->client;
    waiter->response = task->response;
    waiter->canvas_id = canvas_id;
    waiter->next = state->barriers;
    state->barriers = waiter;

    task->client->blocked = 1;
    task->client->blocked_canvas = canvas_id;

    check_barriers_locked(state, canvas_id);
    pthread_mutex_unlock(&state->mutex);
}

static int build_output_name(char *out, size_t out_size, const char *base,
                             const char *suffix) {
    int written;

    written = snprintf(out, out_size, "%s%s", base, suffix);
    if (written < 0 || (size_t)written >= out_size) {
        return -1;
    }

    return 0;
}

static int write_all(int fd, const void *buffer, size_t size) {
    const char *cursor = buffer;
    size_t written_total = 0;

    while (written_total < size) {
        ssize_t written = write(fd, cursor + written_total,
                                size - written_total);

        if (written <= 0) {
            return -1;
        }

        written_total += (size_t)written;
    }

    return 0;
}

static int write_frame_data(struct canvas_entry *canvas, const char *data_file,
                            size_t start, size_t end, size_t frame_rate) {
    int fd;
    size_t frame_size;
    void *buffer;
    size_t frame;

    fd = open(data_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return -1;
    }

    frame_size = animate_frame_size_bytes(canvas->canvas);
    if (frame_size == 0) {
        close(fd);
        return -1;
    }

    buffer = malloc(frame_size);
    if (buffer == NULL) {
        close(fd);
        return -1;
    }

    for (frame = start; frame <= end; frame++) {
        animate_generate_frame(canvas->canvas, frame, frame_rate, buffer);

        if (write_all(fd, buffer, frame_size) != 0) {
            free(buffer);
            close(fd);
            return -1;
        }
    }

    free(buffer);

    if (close(fd) != 0) {
        return -1;
    }

    return 0;
}

static int run_ffmpeg(const char *data_file, const char *movie_file,
                      const char *log_file, size_t width, size_t height,
                      size_t frame_rate) {
    pid_t pid;
    int status;
    char size_arg[64];
    char rate_arg[32];
    int log_fd;

    if (snprintf(size_arg, sizeof(size_arg), "%zux%zu", width, height) >=
        (int)sizeof(size_arg)) {
        return -1;
    }

    if (snprintf(rate_arg, sizeof(rate_arg), "%zu", frame_rate) >=
        (int)sizeof(rate_arg)) {
        return -1;
    }

    log_fd = open(log_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (log_fd < 0) {
        return -1;
    }

    pid = fork();
    if (pid < 0) {
        close(log_fd);
        return -1;
    }

    if (pid == 0) {
        dup2(log_fd, STDOUT_FILENO);
        dup2(log_fd, STDERR_FILENO);
        close(log_fd);

        execlp("ffmpeg", "ffmpeg", "-y", "-f", "rawvideo", "-pixel_format",
               "argb", "-video_size", size_arg, "-framerate", rate_arg, "-i",
               data_file, movie_file, (char *)NULL);

        _exit(127);
    }

    close(log_fd);

    if (waitpid(pid, &status, 0) < 0) {
        return -1;
    }

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return -1;
    }

    return 0;
}

static void handle_generate(struct server_state *state, struct task *task,
                            int argc, char **argv) {
    uint64_t canvas_id;
    size_t start;
    size_t end;
    size_t frame_rate;
    struct canvas_entry *canvas;
    char data_file[MAX_FILENAME + 8];
    char movie_file[MAX_FILENAME + 8];
    char log_file[MAX_FILENAME + 8];
    size_t width;
    size_t height;
    int data_result;
    int movie_result;

    if (argc != 6 || parse_u64(argv[1], &canvas_id) != 0 ||
        !filename_safe(argv[2]) || parse_size_value(argv[3], &start) != 0 ||
        parse_size_value(argv[4], &end) != 0 ||
        parse_size_value(argv[5], &frame_rate) != 0 || canvas_id == 0 ||
        frame_rate == 0 || end < start) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    if (build_output_name(data_file, sizeof(data_file), argv[2], ".dat") != 0 ||
        build_output_name(movie_file, sizeof(movie_file), argv[2], ".mp4") !=
            0 ||
        build_output_name(log_file, sizeof(log_file), argv[2], ".log") != 0) {
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    pthread_mutex_lock(&state->mutex);
    canvas = find_canvas_locked(state, canvas_id);
    if (canvas == NULL || canvas->canvas == NULL ||
        !client_has_canvas_access(task->client, canvas)) {
        pthread_mutex_unlock(&state->mutex);
        finish_code(state, task->response, RPC_VALUE_ERROR);
        return;
    }

    width = canvas->width;
    height = canvas->height;

    pthread_mutex_lock(&canvas->canvas_mutex);
    pthread_mutex_unlock(&state->mutex);

    data_result = write_frame_data(canvas, data_file, start, end, frame_rate);

    pthread_mutex_unlock(&canvas->canvas_mutex);

    if (data_result != 0) {
        response_finish(state, task->response, "0 -1");
        return;
    }

    movie_result = run_ffmpeg(data_file, movie_file, log_file, width, height,
                              frame_rate);
    if (movie_result != 0) {
        response_finish(state, task->response, "0 0 -1");
        return;
    }

    response_finish(state, task->response, "0 0 0");
}

void rpc_execute(struct server_state *state, struct task *task) {
    char line[MAX_LINE];
    char *argv[MAX_ARGS];
    int argc;

    if (state == NULL || task == NULL || task->response == NULL) {
        return;
    }

    snprintf(line, sizeof(line), "%s", task->line);
    trim_newline(line);
    argc = split_line(line, argv, MAX_ARGS);
    if (argc <= 0) {
        finish_code(state, task->response, RPC_FAILED);
        return;
    }

    if (strcmp(argv[0], "Login") == 0) {
        handle_login(state, task, argc, argv);
        return;
    }
    if (strcmp(argv[0], "Disconnect") == 0) {
        pthread_mutex_lock(&state->mutex);
        disconnect_client(state, task->client);
        pthread_mutex_unlock(&state->mutex);
        response_finish(state, task->response, "0");
        return;
    }
    if (!require_login(state, task)) {
        finish_code(state, task->response, RPC_FAILED);
        return;
    }

    if (strcmp(argv[0], "create_canvas") == 0) {
        handle_create_canvas(state, task, argc, argv);
    } else if (strcmp(argv[0], "destroy_canvas") == 0) {
        handle_destroy_canvas(state, task, argc, argv);
    } else if (strcmp(argv[0], "create_sprite") == 0) {
        handle_create_sprite(state, task, argc, argv);
    } else if (strcmp(argv[0], "create_rectangle") == 0) {
        handle_create_rectangle(state, task, argc, argv);
    } else if (strcmp(argv[0], "create_circle") == 0) {
        handle_create_circle(state, task, argc, argv);
    } else if (strcmp(argv[0], "destroy_sprite") == 0) {
        handle_destroy_sprite(state, task, argc, argv);
    } else if (strcmp(argv[0], "place_sprite") == 0) {
        handle_place_sprite(state, task, argc, argv);
    } else if (strcmp(argv[0], "placement_up") == 0 ||
               strcmp(argv[0], "placement_down") == 0 ||
               strcmp(argv[0], "placement_top") == 0 ||
               strcmp(argv[0], "placement_bottom") == 0) {
        handle_placement_move(state, task, argc, argv, argv[0]);
    } else if (strcmp(argv[0], "destroy_placement") == 0) {
        handle_destroy_placement(state, task, argc, argv);
    } else if (strcmp(argv[0], "set_animation_params") == 0) {
        handle_set_animation_params(state, task, argc, argv);
    } else if (strcmp(argv[0], "share_canvas") == 0) {
        handle_share_canvas(state, task, argc, argv);
    } else if (strcmp(argv[0], "barrier") == 0) {
        handle_barrier(state, task, argc, argv);
    } else if (strcmp(argv[0], "generate") == 0) {
        handle_generate(state, task, argc, argv);
    } else {
        finish_code(state, task->response, RPC_FAILED);
    }
}

void process_task(struct server_state *state, struct task *task) {
    if (state == NULL || task == NULL) {
        return;
    }

    rpc_execute(state, task);
    free(task);
}
