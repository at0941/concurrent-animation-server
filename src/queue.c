#include "queue.h"
#include "server.h"

#include <stdlib.h>

int queue_init(struct task_queue *queue) {
    if (queue == NULL) {
        return -1;
    }
    queue->head = NULL;
    queue->tail = NULL;
    queue->stopping = 0;
    if (pthread_mutex_init(&queue->mutex, NULL) != 0) {
        return -1;
    }
    if (pthread_cond_init(&queue->cond, NULL) != 0) {
        pthread_mutex_destroy(&queue->mutex);
        return -1;
    }
    return 0;
}

void queue_destroy(struct task_queue *queue) {
    if (queue == NULL) {
        return;
    }
    pthread_mutex_destroy(&queue->mutex);
    pthread_cond_destroy(&queue->cond);
}

void queue_stop(struct task_queue *queue) {
    if (queue == NULL) {
        return;
    }
    pthread_mutex_lock(&queue->mutex);
    queue->stopping = 1;
    pthread_cond_broadcast(&queue->cond);
    pthread_mutex_unlock(&queue->mutex);
}

int queue_push(struct task_queue *queue, struct task *task) {
    if (queue == NULL || task == NULL) {
        return -1;
    }

    task->next = NULL;
    pthread_mutex_lock(&queue->mutex);
    if (queue->stopping) {
        pthread_mutex_unlock(&queue->mutex);
        return -1;
    }
    if (queue->tail == NULL) {
        queue->head = task;
        queue->tail = task;
    } else {
        queue->tail->next = task;
        queue->tail = task;
    }
    pthread_cond_signal(&queue->cond);
    pthread_mutex_unlock(&queue->mutex);
    return 0;
}

struct task *queue_pop(struct task_queue *queue) {
    struct task *task;

    if (queue == NULL) {
        return NULL;
    }

    pthread_mutex_lock(&queue->mutex);
    while (queue->head == NULL && !queue->stopping) {
        pthread_cond_wait(&queue->cond, &queue->mutex);
    }
    if (queue->head == NULL) {
        pthread_mutex_unlock(&queue->mutex);
        return NULL;
    }

    task = queue->head;
    queue->head = task->next;
    if (queue->head == NULL) {
        queue->tail = NULL;
    }
    task->next = NULL;
    pthread_mutex_unlock(&queue->mutex);
    return task;
}
