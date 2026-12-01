#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MQTT_STATUS_TOPIC "safe/status"
#define MQTT_COMMAND_TOPIC "safe/cmd"
#define MQTT_LOG_TOPIC "safe/log"

/* 连接、停止和发送由主线程调用。libmosquitto 线程接收命令和确认。 */
int mqtt_start(const char *host, int port, const char *client_id,
               const char *user, const char *password, const char *ca_file);
void mqtt_stop(void);

/* 离线事件存入有界队列。状态只保留最新值，回执只排到当前连接。 */
void mqtt_publish_event(const char *payload);
void mqtt_publish_status(const char *payload);
void mqtt_publish_reply(const char *payload);

bool mqtt_is_connected(void);
uint32_t mqtt_command_session(void);
bool mqtt_take(char *payload, size_t capacity, uint32_t *session);

/* 诊断接口，UI 仍使用原参数。由库内部处理的统计项返回零。 */
const char *mqtt_state_str(void);
void mqtt_stats(uint32_t *connects, uint32_t *reconnects,
                uint32_t *dropped, uint32_t *queue_full);
void mqtt_stats_ex(uint32_t *ping_timeout, uint32_t *retransmit, uint32_t *qos0_fallback,
                   uint32_t *rx_publish, uint32_t *reject_oversize, uint32_t *reject_malformed,
                   uint32_t *suback_reject, uint32_t *suback_timeout, int *granted_qos);
uint32_t mqtt_backoff_ms(void);
uint8_t mqtt_retry_count(void);
