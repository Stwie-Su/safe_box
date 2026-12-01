#include "core/remote/mqtt_client.h"
#include "core/remote/event_queue.h"

#include <mosquitto.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct mosquitto *client;
static event_queue_t events;
static event_queue_t replies;
static event_queue_t commands;
static char snapshot[EVENT_PAYLOAD_CAP];
static bool online;
static bool command_enabled;
static int inflight;
static int granted_qos = -1;
static uint32_t connections;
static uint32_t received;
static uint32_t oversized;
static uint32_t malformed;
static uint32_t subscription_errors;
static const char *offline_status = "{\"online\":0,\"mqtt_online\":0}";

static bool loopback(const char *host)
{
    return !strcmp(host, "127.0.0.1") || !strcmp(host, "::1") || !strcmp(host, "localhost");
}

/* 持锁交给库一条 QoS 1 消息。库负责已交付消息的确认和重传。 */
static void send_next(void)
{
    if (!online || inflight) return;

    const char *topic = MQTT_LOG_TOPIC;
    event_queue_t *queue = NULL;
    const char *payload = snapshot;
    bool retained = snapshot[0] != '\0';
    if (retained) {
        topic = MQTT_STATUS_TOPIC;
    } else {
        queue = replies.count ? &replies : &events;
        payload = event_queue_front(queue);
    }
    if (!payload) return;

    int mid;
    int rc = mosquitto_publish(client, &mid, topic, (int)strlen(payload), payload, 1, retained);
    if (rc == MOSQ_ERR_SUCCESS) {
        inflight = mid;
        if (retained) snapshot[0] = '\0';
        else event_queue_pop(queue);
    }
}

static void on_connect(struct mosquitto *mosq, void *data, int result)
{
    (void)data;
    pthread_mutex_lock(&lock);
    if (result == 0) {
        online = true;
        connections++;
        if (command_enabled &&
            mosquitto_subscribe(mosq, NULL, MQTT_COMMAND_TOPIC, 1) != MOSQ_ERR_SUCCESS) {
            subscription_errors++;
        }
        send_next();
    } else {
        fprintf(stderr, "[mqtt] %s\n", mosquitto_connack_string(result));
    }
    pthread_mutex_unlock(&lock);
}

static void on_disconnect(struct mosquitto *mosq, void *data, int result)
{
    (void)mosq;
    (void)data;
    (void)result;
    pthread_mutex_lock(&lock);
    online = false;
    granted_qos = -1;
    memset(&commands, 0, sizeof(commands));
    memset(&replies, 0, sizeof(replies));
    snapshot[0] = '\0';
    pthread_mutex_unlock(&lock);
}

static void on_subscribe(struct mosquitto *mosq, void *data, int mid,
                         int count, const int *qos)
{
    (void)mosq;
    (void)data;
    (void)mid;
    pthread_mutex_lock(&lock);
    if (count == 1 && qos[0] >= 0 && qos[0] <= 1) granted_qos = qos[0];
    else subscription_errors++;
    pthread_mutex_unlock(&lock);
}

static void on_publish(struct mosquitto *mosq, void *data, int mid)
{
    (void)mosq;
    (void)data;
    pthread_mutex_lock(&lock);
    if (mid == inflight) {
        inflight = 0;
        send_next();
    }
    pthread_mutex_unlock(&lock);
}

static void on_message(struct mosquitto *mosq, void *data, const struct mosquitto_message *message)
{
    (void)mosq;
    (void)data;
    pthread_mutex_lock(&lock);
    if (!online || !command_enabled || granted_qos < 0 ||
        strcmp(message->topic, MQTT_COMMAND_TOPIC) != 0 || message->retain) {
        pthread_mutex_unlock(&lock);
        return;
    }
    received++;
    if (message->payloadlen >= EVENT_PAYLOAD_CAP) {
        oversized++;
    } else if (message->payloadlen <= 0 ||
               memchr(message->payload, '\0', (size_t)message->payloadlen)) {
        malformed++;
    } else if (commands.count < EVENT_QUEUE_CAP) {
        char payload[EVENT_PAYLOAD_CAP];
        memcpy(payload, message->payload, (size_t)message->payloadlen);
        payload[message->payloadlen] = '\0';
        event_queue_push(&commands, payload);
    }
    pthread_mutex_unlock(&lock);
}

int mqtt_start(const char *host, int port, const char *client_id,
               const char *user, const char *password, const char *ca_file)
{
    bool tls = ca_file && *ca_file;
    bool credentials = user && *user && password && *password;
    if (client || !host || !*host || port < 1 || port > 65535 ||
        (tls && !credentials) || (!tls && !loopback(host))) return -1;
#ifndef SAFE_FEATURE_TLS
    if (tls) return -1;
#endif

    int rc = mosquitto_lib_init();
    if (rc != MOSQ_ERR_SUCCESS) return -1;
    client = mosquitto_new(client_id, true, NULL);
    if (!client) {
        mosquitto_lib_cleanup();
        return -1;
    }

    command_enabled = tls && credentials;
    mosquitto_connect_callback_set(client, on_connect);
    mosquitto_disconnect_callback_set(client, on_disconnect);
    mosquitto_subscribe_callback_set(client, on_subscribe);
    mosquitto_message_callback_set(client, on_message);
    mosquitto_publish_callback_set(client, on_publish);

    int protocol = MQTT_PROTOCOL_V311;
    rc = mosquitto_opts_set(client, MOSQ_OPT_PROTOCOL_VERSION, &protocol);
    if (rc == MOSQ_ERR_SUCCESS)
        rc = mosquitto_reconnect_delay_set(client, 1, 2, false);
    if (rc == MOSQ_ERR_SUCCESS)
        rc = mosquitto_will_set(client, MQTT_STATUS_TOPIC, (int)strlen(offline_status),
                                offline_status, 1, true);
    if (rc == MOSQ_ERR_SUCCESS && credentials)
        rc = mosquitto_username_pw_set(client, user, password);
#ifdef SAFE_FEATURE_TLS
    if (rc == MOSQ_ERR_SUCCESS && tls)
        rc = mosquitto_tls_set(client, ca_file, NULL, NULL, NULL, NULL);
#endif
    if (rc == MOSQ_ERR_SUCCESS) {
        rc = mosquitto_connect_async(client, host, port, 10);
        /* 主机暂时不可达时仍启动网络线程，由库重连。 */
        if (rc == MOSQ_ERR_ERRNO || rc == MOSQ_ERR_EAI)
            rc = MOSQ_ERR_SUCCESS;
    }
    if (rc == MOSQ_ERR_SUCCESS) rc = mosquitto_loop_start(client);
    if (rc == MOSQ_ERR_SUCCESS) return 0;

    fprintf(stderr, "[mqtt] %s\n", mosquitto_strerror(rc));
    mosquitto_destroy(client);
    client = NULL;
    mosquitto_lib_cleanup();
    return -1;
}

void mqtt_stop(void)
{
    if (!client) return;
    if (mqtt_is_connected()) {
        mosquitto_publish(client, NULL, MQTT_STATUS_TOPIC, (int)strlen(offline_status),
                          offline_status, 0, true);
    }
    mosquitto_disconnect(client);
    mosquitto_loop_stop(client, false);
    mosquitto_destroy(client);
    client = NULL;
    mosquitto_lib_cleanup();

    memset(&events, 0, sizeof(events));
    memset(&replies, 0, sizeof(replies));
    memset(&commands, 0, sizeof(commands));
    snapshot[0] = '\0';
    online = false;
    inflight = 0;
    granted_qos = -1;
    received = 0;
    oversized = 0;
    malformed = 0;
    subscription_errors = 0;
}

void mqtt_publish_event(const char *payload)
{
    if (!client) return;
    pthread_mutex_lock(&lock);
    if (!event_queue_push(&events, payload)) events.dropped++;
    send_next();
    pthread_mutex_unlock(&lock);
}

void mqtt_publish_reply(const char *payload)
{
    if (!client) return;
    pthread_mutex_lock(&lock);
    if (online && replies.count < EVENT_QUEUE_CAP) event_queue_push(&replies, payload);
    send_next();
    pthread_mutex_unlock(&lock);
}

void mqtt_publish_status(const char *payload)
{
    if (!client || !payload || strlen(payload) >= sizeof(snapshot)) return;
    pthread_mutex_lock(&lock);
    if (online) strcpy(snapshot, payload);
    send_next();
    pthread_mutex_unlock(&lock);
}

bool mqtt_is_connected(void)
{
    pthread_mutex_lock(&lock);
    bool connected = online;
    pthread_mutex_unlock(&lock);
    return connected;
}

uint32_t mqtt_command_session(void)
{
    pthread_mutex_lock(&lock);
    uint32_t session = online && command_enabled && granted_qos >= 0 ? connections : 0;
    pthread_mutex_unlock(&lock);
    return session;
}

bool mqtt_take(char *payload, size_t capacity, uint32_t *session)
{
    bool found = false;
    pthread_mutex_lock(&lock);
    const char *next = event_queue_front(&commands);
    if (online && granted_qos >= 0 && next && payload && session && strlen(next) < capacity) {
        strcpy(payload, next);
        *session = connections;
        event_queue_pop(&commands);
        found = true;
    }
    pthread_mutex_unlock(&lock);
    return found;
}

const char *mqtt_state_str(void)
{
    return mqtt_is_connected() ? "connected" : client ? "offline" : "idle";
}

void mqtt_stats(uint32_t *connects, uint32_t *reconnects,
                uint32_t *dropped, uint32_t *queue_full)
{
    pthread_mutex_lock(&lock);
    if (connects) *connects = connections;
    if (reconnects) *reconnects = connections ? connections - 1 : 0;
    if (dropped) *dropped = events.dropped;
    if (queue_full) *queue_full = events.dropped;
    pthread_mutex_unlock(&lock);
}

void mqtt_stats_ex(uint32_t *ping_timeout, uint32_t *retransmit, uint32_t *qos0_fallback,
                   uint32_t *rx_publish, uint32_t *reject_oversize, uint32_t *reject_malformed,
                   uint32_t *suback_reject, uint32_t *suback_timeout, int *qos)
{
    pthread_mutex_lock(&lock);
    if (ping_timeout) *ping_timeout = 0;
    if (retransmit) *retransmit = 0;
    if (qos0_fallback) *qos0_fallback = 0;
    if (rx_publish) *rx_publish = received;
    if (reject_oversize) *reject_oversize = oversized;
    if (reject_malformed) *reject_malformed = malformed;
    if (suback_reject) *suback_reject = subscription_errors;
    if (suback_timeout) *suback_timeout = 0;
    if (qos) *qos = granted_qos;
    pthread_mutex_unlock(&lock);
}

uint32_t mqtt_backoff_ms(void) { return 0; }
uint8_t mqtt_retry_count(void) { return 0; }
