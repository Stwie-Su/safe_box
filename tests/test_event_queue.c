#include "core/remote/event_queue.h"
#include "core/remote/mqtt_client.h"
#include "test_util.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

static bool wait_connection(bool online)
{
    for (int i = 0; i < 150; i++) {
        if (mqtt_is_connected() == online) return true;
        usleep(20000);
    }
    return false;
}

static int broker_mode(int port)
{
    if (mqtt_start("127.0.0.1", port, "test-event-queue", NULL, NULL, NULL) != 0)
        return 1;
    if (!wait_connection(true)) {
        mqtt_stop();
        return 1;
    }
    puts("connected");
    fflush(stdout);
    if (getchar() == EOF || !wait_connection(false)) {
        mqtt_stop();
        return 1;
    }

    for (int i = 0; i < EVENT_QUEUE_CAP + 2; i++) {
        char payload[24];
        snprintf(payload, sizeof(payload), "{\"seq\":%d}", i);
        mqtt_publish_event(payload);
    }
    uint32_t dropped = 0;
    mqtt_stats(NULL, NULL, &dropped, NULL);
    printf("%u\n", (unsigned)dropped);
    fflush(stdout);
    getchar();
    mqtt_stop();
    return dropped == 2 ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc == 2) return broker_mode(atoi(argv[1]));

    event_queue_t queue = {0};
    CHECK(event_queue_front(&queue) == NULL);
    for (int i = 0; i < EVENT_QUEUE_CAP + 2; i++) {
        char payload[16];
        snprintf(payload, sizeof(payload), "%d", i);
        CHECK(event_queue_push(&queue, payload));
    }
    CHECK(queue.count == EVENT_QUEUE_CAP);
    CHECK(queue.dropped == 2);

    char oversized[EVENT_PAYLOAD_CAP + 1];
    memset(oversized, 'X', sizeof(oversized) - 1);
    oversized[sizeof(oversized) - 1] = '\0';
    CHECK(!event_queue_push(&queue, oversized));

    for (int i = 2; i < EVENT_QUEUE_CAP + 2; i++) {
        char expected[16];
        snprintf(expected, sizeof(expected), "%d", i);
        const char *actual = event_queue_front(&queue);
        CHECK(actual && strcmp(actual, expected) == 0);
        event_queue_pop(&queue);
    }
    CHECK(event_queue_front(&queue) == NULL);

    TEST_RESULT();
}
