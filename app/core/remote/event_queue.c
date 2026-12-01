#include "core/remote/event_queue.h"

#include <string.h>

bool event_queue_push(event_queue_t *queue, const char *payload)
{
    if (!payload || strlen(payload) >= EVENT_PAYLOAD_CAP) return false;

    if (queue->count == EVENT_QUEUE_CAP) {
        event_queue_pop(queue);
        queue->dropped++;
    }
    size_t tail = (queue->head + queue->count) % EVENT_QUEUE_CAP;
    strcpy(queue->payloads[tail], payload);
    queue->count++;
    return true;
}

const char *event_queue_front(const event_queue_t *queue)
{
    return queue->count ? queue->payloads[queue->head] : NULL;
}

void event_queue_pop(event_queue_t *queue)
{
    if (queue->count == 0) return;
    queue->head = (queue->head + 1) % EVENT_QUEUE_CAP;
    queue->count--;
}
