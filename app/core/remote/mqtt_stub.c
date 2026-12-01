#include "core/remote/mqtt_client.h"

int mqtt_start(const char *host, int port, const char *client_id,
               const char *user, const char *password, const char *ca_file)
{
    (void)host;
    (void)port;
    (void)client_id;
    (void)user;
    (void)password;
    (void)ca_file;
    return -1;
}

void mqtt_stop(void) {}
void mqtt_publish_event(const char *payload) { (void)payload; }
void mqtt_publish_status(const char *payload) { (void)payload; }
void mqtt_publish_reply(const char *payload) { (void)payload; }
bool mqtt_is_connected(void) { return false; }
uint32_t mqtt_command_session(void) { return 0; }

bool mqtt_take(char *payload, size_t capacity, uint32_t *session)
{
    (void)payload;
    (void)capacity;
    (void)session;
    return false;
}

const char *mqtt_state_str(void) { return "idle"; }

void mqtt_stats(uint32_t *connects, uint32_t *reconnects,
                uint32_t *dropped, uint32_t *queue_full)
{
    if (connects) *connects = 0;
    if (reconnects) *reconnects = 0;
    if (dropped) *dropped = 0;
    if (queue_full) *queue_full = 0;
}

void mqtt_stats_ex(uint32_t *ping_timeout, uint32_t *retransmit, uint32_t *qos0_fallback,
                   uint32_t *rx_publish, uint32_t *reject_oversize, uint32_t *reject_malformed,
                   uint32_t *suback_reject, uint32_t *suback_timeout, int *qos)
{
    if (ping_timeout) *ping_timeout = 0;
    if (retransmit) *retransmit = 0;
    if (qos0_fallback) *qos0_fallback = 0;
    if (rx_publish) *rx_publish = 0;
    if (reject_oversize) *reject_oversize = 0;
    if (reject_malformed) *reject_malformed = 0;
    if (suback_reject) *suback_reject = 0;
    if (suback_timeout) *suback_timeout = 0;
    if (qos) *qos = -1;
}

uint32_t mqtt_backoff_ms(void) { return 0; }
uint8_t mqtt_retry_count(void) { return 0; }
