#include "net.h"

#include <errno.h>
#include <pthread.h>
#include <string.h>

#define QUEUE_CAPACITY 64

typedef struct {
  message_t messages[QUEUE_CAPACITY];
  size_t head;
  size_t count;
  pthread_cond_t available;
} message_queue_t;

static message_queue_t queues[NODE_COUNT];
static pthread_mutex_t queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t queues_once = PTHREAD_ONCE_INIT;

static void initialize_queues(void)
{
  size_t index;
  for (index = 0; index < NODE_COUNT; index++) pthread_cond_init(&queues[index].available, NULL);
}

int send_msg(node_id_t node, const message_t *msg)
{
  size_t tail;
  message_queue_t *queue;
  if (node < 0 || node >= NODE_COUNT || msg == NULL) return -EINVAL;
  pthread_once(&queues_once, initialize_queues);
  pthread_mutex_lock(&queue_mutex);
  queue = &queues[node];
  if (queue->count == QUEUE_CAPACITY) {
    pthread_mutex_unlock(&queue_mutex);
    return -EAGAIN;
  }
  tail = (queue->head + queue->count) % QUEUE_CAPACITY;
  memcpy(&queue->messages[tail], msg, sizeof(*msg));
  queue->count++;
  pthread_cond_signal(&queue->available);
  pthread_mutex_unlock(&queue_mutex);
  return 0;
}

int recv_msg(node_id_t node, message_t *msg)
{
  message_queue_t *queue;
  if (node < 0 || node >= NODE_COUNT || msg == NULL) return -EINVAL;
  pthread_once(&queues_once, initialize_queues);
  pthread_mutex_lock(&queue_mutex);
  queue = &queues[node];
  while (queue->count == 0) pthread_cond_wait(&queue->available, &queue_mutex);
  memcpy(msg, &queue->messages[queue->head], sizeof(*msg));
  queue->head = (queue->head + 1) % QUEUE_CAPACITY;
  queue->count--;
  pthread_mutex_unlock(&queue_mutex);
  return 0;
}