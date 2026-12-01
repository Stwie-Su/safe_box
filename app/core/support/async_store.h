/* 存储任务在 worker 执行。回调在主线程执行，借用数据仅在回调期间有效。
 * 提交失败时立即在主线程回调错误。 */
#pragma once
#include "core/store/store.h"
#include "core/auth/auth_verify.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*astore_users_cb_t)(safe_user_t * list, int count);   /* list 回调后由框架释放 */
typedef void (*astore_logs_cb_t)(log_entry_t * list, int count);    /* list 回调后由框架释放 */
typedef void (*astore_int_cb_t)(int result);                        /* 0=成功，其它见各函数说明 */
typedef void (*astore_str_cb_t)(int result, const char * str);      /* 带一个字符串结果 */

/* 读全部用户（列表页、详情页、主页统计用）。 */
void astore_load_users(astore_users_cb_t cb);

/* 最近一次加载回调是否报告失败。 */
bool astore_users_load_failed(void);
bool astore_logs_load_failed(void);

/* 查日志。evt_filter 传 NULL 表示不按事件类型过滤，res_filter < 0 表示不按结果过滤。 */
void astore_query_log(const char * evt_filter, int res_filter, astore_logs_cb_t cb);

/* 追加一条日志：只管写，不要结果。 */
void astore_append_log(const char * evt, const char * user, int res, const char * detail);

/* 投递用户或凭据变更事件。 */
void astore_report_user_event(const char * evt, const char * user, int res, const char * detail);

/* 校验管理员 PIN（改设置前的二次确认）。结果：0=通过 1=错误 2=锁定 -1=无此用户。 */
void astore_verify_admin(const char * pin, astore_int_cb_t cb);

/* 校验管理员动态码（敏感操作的二次确认）。
 * 结果：0=通过，1=错误，2=已使用，-1=提交失败。 */
void astore_admin_verify_totp(const char * code, astore_int_cb_t cb);

/* 修改用户的所有字段共用一次写入。 */
typedef enum {
    MODIFY_OK            =  0,   /* 成功 */
    MODIFY_ERR_OLDPIN    =  1,   /* 旧 PIN 不对 */
    MODIFY_ERR_DUPNAME   =  2,   /* 新用户名已存在 */
    MODIFY_ERR_LAST_ADMIN=  3,   /* 至少要留一个启用中的管理员 */
    MODIFY_ERR_ROLE      =  4,   /* 角色不合法 */
    MODIFY_ERR_LIMIT     =  5,   /* 次数上限必须大于已用次数 */
    MODIFY_ERR_STORE     = -1,   /* 没这个用户，或读写文件失败 */
} modify_result_t;

typedef struct {
    int     id;
    char    new_name[32];   /* 空串 = 不改名 */
    char    old_pin[16];    /* 要改 PIN 时必填：先证明你知道旧 PIN */
    char    new_pin[16];    /* 空串 = 不改 PIN */
    char    role[16];       /* 空串 = 不改角色；合法值 admin / user / temp */
    int64_t valid_until;    /* 改成 temp 时生效（0 = 不限时间）；非 temp 会被清零 */
    int     use_limit;      /* 同上，临时用户可用次数 */
    int     result;         /* 输出：上面那个结果码 */
} modify_user_req_t;

/* 提交「修改用户」作业。req 里的字符串会被拷走，调用后可以立即复用或释放。
 * cb 在主线程收到结果，值和 req->result 一样。 */
void astore_modify_user(const modify_user_req_t * req, astore_int_cb_t cb);

/* 读取 / 保存 WiFi 密码（内部加密存放）。 */
void astore_net_get_psk(const char * ssid, astore_str_cb_t cb);
void astore_net_add_wifi(const char * ssid, const char * sec, const char * psk, astore_int_cb_t cb);

/* 保存安全策略（会重写 users.json）。 */
void astore_set_policy(int max_failed, int lock_seconds, astore_int_cb_t cb);

/* 串行执行认证后的读、改、写操作。 */
typedef enum {
    AUTH_SIDE_FAIL_BUMP = 1,     /* 失败次数 +1，达到 max_failed 就锁定 */
    AUTH_SIDE_UNLOCK_TOUCH,      /* 开锁成功：清失败计数；临时用户计数，用完则删号 */
    AUTH_SIDE_FACE_INVALIDATE,   /* 把人脸通道标记为失效 */
    AUTH_SIDE_TEMP_REVOKE,       /* 临时授权失效，删号 */
} auth_side_op_t;

/**
 * 认证副作用的完成回调（在**主线程**执行）。
 *   result      0 = 成功；-1 = 没这个用户或写盘失败（只作提示，不改变认证结论）
 *   face_id_rm  >= 0 表示这次删号顺带出了一个模组模板号，调用方应在主线程调
 *               hal_face_delete_async(face_id_rm) 把它从模组里删掉；< 0 表示不用删
 *   removed     true = 这个用户已经被删掉了
 */
typedef void (*astore_auth_side_cb_t)(int result, int32_t face_id_rm, bool removed);

void astore_auth_side(auth_side_op_t op, const char *user, const char *revoke_detail,
                      astore_auth_side_cb_t cb);

#ifdef __cplusplus
} /*extern "C"*/
#endif
