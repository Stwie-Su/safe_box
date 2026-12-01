#pragma once

/* 主线程桥接 MQTT、认证状态机和执行结果。 */
void rpc_init(const char *host, int port);
void rpc_poll(void);
void rpc_publish_status_now(void);
void rpc_publish_status_retained(void);
void rpc_publish_event(const char *evt, const char *user, const char *detail, int res);
