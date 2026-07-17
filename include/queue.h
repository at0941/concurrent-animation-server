#ifndef QUEUE_H
#define QUEUE_H

#include <pthread.h>

struct task;

struct task_queue {
  struct task *head;
  struct task *tail;
  int stopping;
  pthread_mutex_t mutex;
  pthread_cond_t cond;
};

int queue_init(struct task_queue *queue);
void queue_destroy(struct task_queue *queue);
void queue_stop(struct task_queue *queue);
int queue_push(struct task_queue *queue, struct task *task);
struct task *queue_pop(struct task_queue *queue);

#endif
