#include "core/remote/rpc.h"

void rpc_init(const char *host, int port)
{
    (void)host;
    (void)port;
}

void rpc_poll(void) {}
void rpc_publish_status_now(void) {}
void rpc_publish_status_retained(void) {}

void rpc_publish_event(const char *evt, const char *user, const char *detail, int res)
{
    (void)evt;
    (void)user;
    (void)detail;
    (void)res;
}
