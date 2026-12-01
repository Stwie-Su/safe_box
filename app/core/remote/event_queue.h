#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { EVENT_QUEUE_CAP = 16, EVENT_PAYLOAD_CAP = 512 };

/* 固定容量 FIFO。生产者和消费者共享时由调用方持锁。 */
typedef struct {
    char payloads[EVENT_QUEUE_CAP][EVENT_PAYLOAD_CAP];
    size_t head;
    size_t count;
    uint32_t dropped;
} event_queue_t;

/* 超长消息直接拒绝。满时覆盖最早的待发事件。 */
bool event_queue_push(event_queue_t *queue, const char *payload);
const char *event_queue_front(const event_queue_t *queue);
void event_queue_pop(event_queue_t *queue);
