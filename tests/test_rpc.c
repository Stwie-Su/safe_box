#include "core/remote/rpc_guard.h"
#include "test_util.h"

#include <stdio.h>

int main(void)
{
    rpc_req_cache_t cache = {0};
    const int64_t now = 1700000000;

    CHECK(rpc_guard_admit(&cache, "", now, now) == RPC_CODE_MISSING_REQ_ID);
    CHECK(rpc_guard_admit(&cache, "abc", 0, now) == RPC_CODE_STALE_TS);
    CHECK(rpc_guard_admit(&cache, "abc", now - 121, now) == RPC_CODE_STALE_TS);
    CHECK(rpc_guard_admit(&cache, "abc", now + 121, now) == RPC_CODE_STALE_TS);
    CHECK(rpc_guard_admit(&cache, "abc", now + 120, now) == RPC_CODE_OK);
    CHECK(rpc_guard_admit(&cache, "abc", now + 121, now + 1) == RPC_CODE_DUPLICATE);

    for (int i = 1; i < RPC_REQ_CACHE_CAP; i++) {
        char id[RPC_REQ_ID_CAP];
        snprintf(id, sizeof(id), "test-%d", i);
        CHECK(rpc_guard_admit(&cache, id, now, now) == RPC_CODE_OK);
    }
    CHECK(rpc_guard_admit(&cache, "new", now, now) == RPC_CODE_CMD_FAIL);
    CHECK(rpc_guard_admit(&cache, "abc", now, now) == RPC_CODE_DUPLICATE);
    CHECK(rpc_guard_admit(&cache, "new", now + 241, now + 241) == RPC_CODE_OK);

    TEST_RESULT();
}
