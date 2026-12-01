#include "core/remote/rpc_guard.h"

#include <string.h>

bool rpc_ts_fresh(int64_t timestamp, int64_t now)
{
    if (timestamp <= 0 || now <= 0) return false;

    int64_t diff = timestamp > now ? timestamp - now : now - timestamp;
    return diff <= RPC_TS_WINDOW_SEC;
}

int rpc_guard_admit(rpc_req_cache_t *cache, const char *id, int64_t timestamp, int64_t now)
{
    if (!id || !*id) return RPC_CODE_MISSING_REQ_ID;
    if (strlen(id) >= RPC_REQ_ID_CAP) return RPC_CODE_BAD_PARAM;
    if (!rpc_ts_fresh(timestamp, now)) return RPC_CODE_STALE_TS;

    int available = -1;
    for (int i = 0; i < RPC_REQ_CACHE_CAP; i++) {
        if (cache->slots[i].expires_at < now) {
            if (available < 0) available = i;
        } else if (strcmp(cache->slots[i].id, id) == 0) {
            return RPC_CODE_DUPLICATE;
        }
    }
    if (available < 0) return RPC_CODE_CMD_FAIL;

    strcpy(cache->slots[available].id, id);
    /* 接受提前到达的请求时，也覆盖完整的时钟容差窗口。 */
    cache->slots[available].expires_at = now <= INT64_MAX - 2 * RPC_TS_WINDOW_SEC
                                       ? now + 2 * RPC_TS_WINDOW_SEC : INT64_MAX;
    return RPC_CODE_OK;
}
