#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*worker_fn_t)(void *arg);
typedef void (*worker_done_t)(void *arg);

/* 主线程启动工作线程。重复调用返回 true。 */
bool worker_init(void);

/* 成功时转移 arg 所有权，失败时由调用方处理，且无完成回调。
 * done 在主线程执行并释放 arg。done 为 NULL 时由 worker 释放 arg。 */
bool worker_try_post(worker_fn_t fn, void *arg, worker_done_t done);

/* 兼容提交接口始终接管堆上参数。提交失败时释放参数并记录错误。 */
void worker_post(worker_fn_t fn, void *arg, worker_done_t done);

/* 主线程派发完成回调。停止时拒绝新任务，处理已接收的任务后派发回调。 */
void worker_poll(void);
void worker_shutdown(void);

#ifdef __cplusplus
}
#endif
