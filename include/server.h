#ifndef SERVER_H
#define SERVER_H

#include "animate/animate.h"
#include "common.h"
#include "queue.h"

#include <pthread.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

struct client;
struct response;

struct shared_user {
  char username[MAX_USERNAME + 1];
  struct shared_user *next;
};

struct canvas_entry {
  uint64_t id;
  struct canvas *canvas;
  size_t height;
  size_t width;
  char owner[MAX_USERNAME + 1];
  struct shared_user *shares;
  int destroyed;
  pthread_mutex_t canvas_mutex;
  struct canvas_entry *next;
};

struct sprite_entry {
  uint64_t id;
  struct sprite *sprite;
  char owner[MAX_USERNAME + 1];
  int destroyed;
  struct sprite_entry *next;
};

struct placement_entry {
  uint64_t id;
  struct sprite_placement *placement;
  uint64_t canvas_id;
  uint64_t sprite_id;
  int destroyed;
  struct placement_entry *next;
};

struct barrier_waiter {
  struct client *client;
  struct response *response;
  uint64_t canvas_id;
  struct barrier_waiter *next;
};

struct response {
  unsigned long seq;
  int ready;
  char text[MAX_LINE];
  struct response *next;
};

struct client {
  pid_t pid;
  int c2s_fd;
  int c2s_keep_fd;
  int s2c_fd;
  int connected;
  int logged_in;
  int reject_pending;
  int closing;
  int reject_ticks;
  int blocked;
  uint64_t blocked_canvas;
  char username[MAX_USERNAME + 1];
  char c2s_name[FIFO_NAME_LEN];
  char s2c_name[FIFO_NAME_LEN];
  char input[MAX_LINE];
  size_t input_len;
  unsigned long next_seq;
  unsigned long next_write_seq;
  struct response *responses;
  struct client *next;
};

struct task {
  struct client *client;
  struct response *response;
  char line[MAX_LINE];
  struct task *next;
};

struct server_state {
  struct client *clients;
  struct canvas_entry *canvases;
  struct sprite_entry *sprites;
  struct placement_entry *placements;
  struct barrier_waiter *barriers;
  uint64_t next_handle;
  int notify_fd;
  int running;
  pthread_mutex_t mutex;
  struct task_queue queue;
};

void server_state_init(struct server_state *state, int notify_fd);
void server_state_destroy(struct server_state *state);
struct response *response_create(unsigned long seq);
void response_finish(struct server_state *state, struct response *response,
                     const char *text);
void process_task(struct server_state *state, struct task *task);
void check_barriers_locked(struct server_state *state, uint64_t canvas_id);
int client_has_canvas_access(struct client *client,
                             struct canvas_entry *canvas);
void disconnect_client(struct server_state *state, struct client *client);

#endif
