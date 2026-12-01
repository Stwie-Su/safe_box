#include "core/remote/rpc.h"

#include "app_version.h"
#include "core/auth/auth_fsm.h"
#include "core/auth/auth_verify.h"
#include "core/config.h"
#include "core/remote/event_queue.h"
#include "core/remote/mqtt_client.h"
#include "core/remote/rpc_guard.h"
#include "core/store/store.h"
#include "core/support/worker.h"
#include "hal/hal_face.h"
#include "hal/hal_time.h"

#include <cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static rpc_req_cache_t requests;

void rpc_init(const char *host, int port)
{
    const app_config_t *cfg = app_config();
    char client_id[48];
    char hostname[24] = "device";
    if (gethostname(hostname, sizeof(hostname) - 1) != 0) strcpy(hostname, "device");
    hostname[sizeof(hostname) - 1] = '\0';
    snprintf(client_id, sizeof(client_id), "safe-%s-%ld", hostname, (long)getpid());
    memset(&requests, 0, sizeof(requests));
    if (mqtt_start(host, port, client_id, cfg->mqtt_user, cfg->mqtt_pass,
                   cfg->mqtt_tls ? cfg->mqtt_ca_file : NULL) != 0)
        fprintf(stderr, "[mqtt] 远程通道启动失败，继续本地运行\n");
}

static void publish_json(cJSON *obj, void (*publish)(const char *))
{
    char *json = cJSON_PrintUnformatted(obj);
    if (json) publish(json);
    free(json);
    cJSON_Delete(obj);
}

static void reply(const char *id, int code, const char *message)
{
    cJSON *obj = cJSON_CreateObject();
    if (!obj) return;

    cJSON_AddNumberToObject(obj, "code", code);
    cJSON_AddStringToObject(obj, "msg", message);
    if (id && *id) cJSON_AddStringToObject(obj, "req_id", id);
    publish_json(obj, mqtt_publish_reply);
}

static void publish_status(const char *id)
{
    if (!mqtt_is_connected()) return;

    cJSON *obj = cJSON_CreateObject();
    if (!obj) return;

    cJSON_AddNumberToObject(obj, "ts", hal_time());
    cJSON_AddStringToObject(obj, "state", auth_fsm_state_name(auth_fsm_state()));
    cJSON_AddNumberToObject(obj, "lockout_remain", auth_fsm_lock_remaining());
    cJSON_AddNumberToObject(obj, "online", 1);
    cJSON_AddNumberToObject(obj, "mqtt_online", 1);
    cJSON_AddStringToObject(obj, "fw", SAFE_VERSION_STRING);
    cJSON_AddStringToObject(obj, "mod_health",
                            face_module_health_name(hal_face_module_health()));
    if (id && *id) cJSON_AddStringToObject(obj, "req_id", id);
    publish_json(obj, id ? mqtt_publish_reply : mqtt_publish_status);
}

void rpc_publish_status_now(void) { publish_status(NULL); }

void rpc_publish_status_retained(void) { publish_status(NULL); }

void rpc_publish_event(const char *evt, const char *user, const char *detail, int res)
{
    cJSON *obj = cJSON_CreateObject();
    if (!obj) return;

    cJSON_AddNumberToObject(obj, "ts", hal_time());
    cJSON_AddStringToObject(obj, "level", res ? "INFO" : "WARN");
    cJSON_AddStringToObject(obj, "event", evt ? evt : "");
    cJSON_AddStringToObject(obj, "user", user ? user : "");
    cJSON_AddStringToObject(obj, "detail", detail ? detail : "");
    publish_json(obj, mqtt_publish_event);
}

typedef struct {
    uint32_t session;
    int64_t timestamp;
    char id[RPC_REQ_ID_CAP];
    char totp[7];
    char admin[sizeof(((safe_user_t *)0)->name)];
    auth_result_t result;
} unlock_job_t;

/* 动态码校验会写入防重放计数，由存储工作线程执行。 */
static void verify_worker(void *arg)
{
    unlock_job_t *job = arg;
    job->result = auth_admin_verify_totp_user(job->totp, job->admin, sizeof(job->admin));
}

static void finish_unlock(void *arg)
{
    unlock_job_t *job = arg;
    if (job->session == mqtt_command_session()) {
        if (!rpc_ts_fresh(job->timestamp, hal_time())) {
            reply(job->id, RPC_CODE_STALE_TS, "请求已过期");
        } else if (job->result != AUTH_OK) {
            reply(job->id, RPC_CODE_BAD_OTP, "动态码无效");
        } else {
            safe_err_t rc = auth_fsm_note_unlock(job->admin);
            if (rc == SAFE_OK) reply(job->id, RPC_CODE_OK, "已发送开锁脉冲");
            else if (rc == SAFE_ERR_LOCKED) reply(job->id, RPC_CODE_LOCKED, "认证已锁定");
            else reply(job->id, RPC_CODE_CMD_FAIL, "开锁失败");
        }
    }
    free(job);
}

static const char *read_string(const cJSON *object, const char *name)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, name));
}

static int64_t read_timestamp(const cJSON *params)
{
    const cJSON *number = cJSON_GetObjectItemCaseSensitive(params, "ts");
    if (!cJSON_IsNumber(number) || !(number->valuedouble > 0) ||
        number->valuedouble > UINT32_MAX) return 0;

    int64_t value = (int64_t)number->valuedouble;
    return value == number->valuedouble ? value : 0;
}

static const char *rejection(int code)
{
    switch (code) {
    case RPC_CODE_MISSING_REQ_ID: return "缺少 req_id";
    case RPC_CODE_BAD_PARAM: return "req_id 过长";
    case RPC_CODE_STALE_TS: return "时间戳超出有效范围";
    case RPC_CODE_DUPLICATE: return "重复请求";
    default: return "请求处理繁忙";
    }
}

static void dispatch_unlock(const cJSON *root, const char *id, uint32_t session)
{
    if (auth_fsm_state() == FSM_LOCKOUT) {
        reply(id, RPC_CODE_LOCKED, "认证已锁定");
        return;
    }

    const cJSON *params = cJSON_GetObjectItemCaseSensitive(root, "params");
    int64_t now = hal_time();
    int64_t timestamp = read_timestamp(params);
    int gate = rpc_guard_admit(&requests, id, timestamp, now);
    if (gate != RPC_CODE_OK) {
        reply(id, gate, rejection(gate));
        return;
    }

    const char *otp = read_string(params, "otp");
    if (!otp || !*otp) {
        reply(id, RPC_CODE_NEED_OTP, "需要管理员动态码");
        return;
    }
    if (strlen(otp) != 6 || strspn(otp, "0123456789") != 6) {
        reply(id, RPC_CODE_BAD_OTP, "动态码格式无效");
        return;
    }

    unlock_job_t *job = calloc(1, sizeof(*job));
    if (job) {
        job->session = session;
        job->timestamp = timestamp;
        strcpy(job->id, id);
        strcpy(job->totp, otp);
        if (worker_try_post(verify_worker, job, finish_unlock)) return;
        free(job);
    }
    reply(id, RPC_CODE_CMD_FAIL, "请求处理繁忙");
}

static void dispatch(const char *payload, uint32_t session)
{
    if (session != mqtt_command_session()) return;

    cJSON *root = cJSON_ParseWithOpts(payload, NULL, true);
    if (!cJSON_IsObject(root)) {
        reply(NULL, RPC_CODE_BAD_JSON, "指令需为 JSON 对象");
        cJSON_Delete(root);
        return;
    }

    const char *cmd = read_string(root, "cmd");
    const char *id = read_string(root, "req_id");
    if (id && strlen(id) >= RPC_REQ_ID_CAP) {
        reply(NULL, RPC_CODE_BAD_PARAM, "req_id 过长");
    } else if (!cmd) {
        reply(id, RPC_CODE_BAD_PARAM, "缺少 cmd");
    } else if (strcmp(cmd, "query_status") == 0) {
        publish_status(id ? id : "");
    } else if (strcmp(cmd, "remote_unlock") == 0) {
        dispatch_unlock(root, id, session);
    } else {
        reply(id, RPC_CODE_CMD_FAIL, "未知指令");
    }
    cJSON_Delete(root);
}

void rpc_poll(void)
{
    char payload[EVENT_PAYLOAD_CAP];
    uint32_t session;
    uint32_t start = hal_time_ms();
    for (int i = 0; i < 8 && mqtt_take(payload, sizeof(payload), &session); i++) {
        dispatch(payload, session);
        if (hal_time_ms() - start >= 8) break;
    }
}
