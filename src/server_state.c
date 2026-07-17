#include "server.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void free_share_list(struct shared_user *share) {
    struct shared_user *next;

    while (share != NULL) {
        next = share->next;
        free(share);
        share = next;
    }
}

void server_state_init(struct server_state *state, int notify_fd) {
    state->clients = NULL;
    state->canvases = NULL;
    state->sprites = NULL;
    state->placements = NULL;
    state->barriers = NULL;
    state->next_handle = 1;
    state->notify_fd = notify_fd;
    state->running = 1;
    pthread_mutex_init(&state->mutex, NULL);
    queue_init(&state->queue);
}

void server_state_destroy(struct server_state *state) {
    struct client *client = state->clients;
    struct canvas_entry *canvas = state->canvases;
    struct sprite_entry *sprite = state->sprites;
    struct placement_entry *placement = state->placements;
    struct barrier_waiter *barrier = state->barriers;

    while (client != NULL) {
        struct client *next = client->next;
        disconnect_client(state, client);
        client = next;
    }

    while (placement != NULL) {
        struct placement_entry *next = placement->next;
        if (!placement->destroyed && placement->placement != NULL) {
            animate_destroy_placement(placement->placement);
        }
        free(placement);
        placement = next;
    }

    while (canvas != NULL) {
        struct canvas_entry *next = canvas->next;
        if (!canvas->destroyed && canvas->canvas != NULL) {
            animate_destroy_canvas(canvas->canvas);
        }
        free_share_list(canvas->shares);
        pthread_mutex_destroy(&canvas->canvas_mutex);
        free(canvas);
        canvas = next;
    }

    while (sprite != NULL) {
        struct sprite_entry *next = sprite->next;
        if (!sprite->destroyed && sprite->sprite != NULL) {
            animate_destroy_sprite(sprite->sprite);
        }
        free(sprite);
        sprite = next;
    }

    while (barrier != NULL) {
        struct barrier_waiter *next = barrier->next;
        free(barrier);
        barrier = next;
    }

    queue_destroy(&state->queue);
    pthread_mutex_destroy(&state->mutex);
}

struct response *response_create(unsigned long seq) {
    struct response *response = calloc(1, sizeof(*response));

    if (response == NULL) {
        return NULL;
    }
    response->seq = seq;
    response->ready = 0;
    response->text[0] = '\0';
    response->next = NULL;
    return response;
}

void response_finish(struct server_state *state, struct response *response,
                     const char *text) {
    char ch = 'x';

    if (state == NULL || response == NULL || text == NULL) {
        return;
    }

    pthread_mutex_lock(&state->mutex);
    snprintf(response->text, sizeof(response->text), "%s", text);
    response->ready = 1;
    if (state->notify_fd >= 0) {
        (void)write(state->notify_fd, &ch, 1);
    }
    pthread_mutex_unlock(&state->mutex);
}

int client_has_canvas_access(struct client *client, struct canvas_entry *canvas) {
    struct shared_user *share;

    if (client == NULL || canvas == NULL || !client->logged_in || canvas->destroyed) {
        return 0;
    }
    if (strcmp(canvas->owner, client->username) == 0) {
        return 1;
    }
    for (share = canvas->shares; share != NULL; share = share->next) {
        if (strcmp(share->username, client->username) == 0) {
            return 1;
        }
    }
    return 0;
}

static int client_counts_for_canvas(struct client *client,
                                    struct canvas_entry *canvas) {
    return client != NULL && client->connected && client->logged_in &&
           client_has_canvas_access(client, canvas);
}

void check_barriers_locked(struct server_state *state, uint64_t canvas_id) {
    struct canvas_entry *canvas;
    struct client *client;
    struct barrier_waiter *waiter;
    struct barrier_waiter *prev;
    int required = 0;
    int waiting = 0;

    for (canvas = state->canvases; canvas != NULL; canvas = canvas->next) {
        if (canvas->id == canvas_id && !canvas->destroyed) {
            break;
        }
    }
    if (canvas == NULL) {
        return;
    }

    for (client = state->clients; client != NULL; client = client->next) {
        if (client_counts_for_canvas(client, canvas)) {
            required++;
        }
    }
    if (required <= 0) {
        required = 1;
    }

    for (waiter = state->barriers; waiter != NULL; waiter = waiter->next) {
        if (waiter->canvas_id == canvas_id) {
            waiting++;
        }
    }
    if (waiting < required) {
        return;
    }

    prev = NULL;
    waiter = state->barriers;
    while (waiter != NULL) {
        struct barrier_waiter *next = waiter->next;

        if (waiter->canvas_id == canvas_id) {
            snprintf(waiter->response->text, sizeof(waiter->response->text), "0");
            waiter->response->ready = 1;
            if (waiter->client != NULL) {
                waiter->client->blocked = 0;
                waiter->client->blocked_canvas = 0;
            }
            if (prev == NULL) {
                state->barriers = next;
            } else {
                prev->next = next;
            }
            free(waiter);
        } else {
            prev = waiter;
        }
        waiter = next;
    }
    if (state->notify_fd >= 0) {
        char ch = 'b';
        (void)write(state->notify_fd, &ch, 1);
    }
}

static int canvas_has_active_users(struct server_state *state,
                                   struct canvas_entry *canvas) {
    struct client *client;

    for (client = state->clients; client != NULL; client = client->next) {
        if (client_counts_for_canvas(client, canvas)) {
            return 1;
        }
    }
    return 0;
}

void disconnect_client(struct server_state *state, struct client *client) {
    struct canvas_entry *canvas;
    struct barrier_waiter *waiter;
    struct barrier_waiter *prev;

    if (state == NULL || client == NULL || !client->connected) {
        return;
    }

    client->connected = 0;
    if (client->c2s_fd >= 0) {
        close(client->c2s_fd);
        client->c2s_fd = -1;
    }
    if (client->c2s_keep_fd >= 0) {
        close(client->c2s_keep_fd);
        client->c2s_keep_fd = -1;
    }
    if (client->s2c_fd >= 0) {
        close(client->s2c_fd);
        client->s2c_fd = -1;
    }
    unlink(client->c2s_name);
    unlink(client->s2c_name);

    prev = NULL;
    waiter = state->barriers;
    while (waiter != NULL) {
        struct barrier_waiter *next = waiter->next;
        if (waiter->client == client) {
            if (prev == NULL) {
                state->barriers = next;
            } else {
                prev->next = next;
            }
            free(waiter);
        } else {
            prev = waiter;
        }
        waiter = next;
    }

    for (canvas = state->canvases; canvas != NULL; canvas = canvas->next) {
        if (!canvas->destroyed) {
            check_barriers_locked(state, canvas->id);
            if (!canvas_has_active_users(state, canvas)) {
                pthread_mutex_lock(&canvas->canvas_mutex);
                animate_destroy_canvas(canvas->canvas);
                canvas->canvas = NULL;
                canvas->destroyed = 1;
                pthread_mutex_unlock(&canvas->canvas_mutex);
            }
        }
    }
}
