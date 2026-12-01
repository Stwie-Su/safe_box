#pragma once

#include <stdbool.h>
#include <stdint.h>

enum rpc_code {
    RPC_CODE_OK = 0,
    RPC_CODE_BAD_PARAM = 1001,
    RPC_CODE_BAD_JSON = 1002,
    RPC_CODE_CMD_FAIL = 1003,
    RPC_CODE_DUPLICATE = 1004,
    RPC_CODE_STALE_TS = 1005,
    RPC_CODE_MISSING_REQ_ID = 1008,
    RPC_CODE_NEED_OTP = 2001,
    RPC_CODE_BAD_OTP = 2002,
    RPC_CODE_LOCKED = 3001,
};

#define RPC_REQ_CACHE_CAP 32
#define RPC_REQ_ID_CAP 32
#define RPC_TS_WINDOW_SEC 120

typedef struct {
    struct {
        char id[RPC_REQ_ID_CAP];
        int64_t expires_at;
    } slots[RPC_REQ_CACHE_CAP];
} rpc_req_cache_t;

bool rpc_ts_fresh(int64_t timestamp, int64_t now);

/* 主线程调用。有效请求编号到期前保留，表满时拒绝新请求。 */
int rpc_guard_admit(rpc_req_cache_t *cache, const char *id, int64_t timestamp, int64_t now);
