/* 校验用户名下的 PIN 或动态码，管理动态码防重放计数。 */
#include "core/auth/auth_verify.h"
#include "core/store/store.h"
#include "core/auth/totp.h"
#include "hal/hal_time.h"
#include "hal/hal_face.h"
#include <string.h>
#include <time.h>
#include <stdio.h>

/* ---------------- FR-9 临时授权 ---------------- */

/* 临时用户有效性（时间 + 次数），过期/超限返回 false */
static bool temp_valid(const safe_user_t *u, uint32_t now)
{
    if (strcmp(u->role, "temp") != 0) return true;
    if (u->valid_until > 0 && (int64_t)now >= u->valid_until) return false;
    if (u->use_limit  > 0 && u->used_count >= u->use_limit) return false;
    return true;
}

/* 临时授权到期 / 次数用尽 → 按需求 §5.6 直接删除该用户（含其全部凭据），动作记审计。
 * 与 core/auth/auth_fsm.c resolve() 的到期 / 用尽分支同一语义，只是触发通道不同
 * （FSM 走人脸，此处走 PIN）。授权失效不是暴力尝试，不计失败数。 */
static void temp_revoke(const safe_user_t *u, uint32_t now)
{
    const bool expired = (u->valid_until > 0 && (int64_t)now >= u->valid_until);
    char why[96];
    snprintf(why, sizeof(why), "临时授权%s，用户已删除", expired ? "已过期" : "次数已用尽");
    {   /* 级联删除模组模板（含 uid 归属核验，见 user_del_cascade） */
        int32_t fid_rm = -1;
        user_del_cascade(u->id, &fid_rm);
        if (fid_rm >= 0) hal_face_delete_async(fid_rm);
    }
    log_append("ALARM", u->name, 1, why);
}

static unlock_result_t verify_pin(const char *pin, char *out_user,
                                  size_t user_cap, bool admins_only)
{
    if (out_user && user_cap) out_user[0] = '\0';
    if (!pin || !*pin) return UNLOCK_FAIL;

    const safe_policy_t policy = *user_policy();
    const size_t len = strlen(pin);
    if (len < (size_t)policy.pin_min_len || len > (size_t)policy.pin_max_len ||
        strspn(pin, "0123456789") != len)
        return UNLOCK_FAIL;

    safe_user_t *users = NULL;
    int count = 0;
    if (user_load_all(&users, &count) != 0 || count <= 0) {
        user_list_free(users);
        return UNLOCK_FAIL;
    }

    const uint32_t now = hal_time();
    int active = 0;
    for (int i = 0; i < count; i++) {
        safe_user_t *user = &users[i];
        if (!user->enabled || user->lock_until > (int64_t)now) continue;
        if (admins_only && strcmp(user->role, "admin") != 0) continue;
        active++;
        if (pin_check(pin, user->pin_salt, user->pin_hash) != 0) continue;
        if (!temp_valid(user, now)) {
            temp_revoke(user, now);
            user_list_free(users);
            return UNLOCK_FAIL;
        }

        if (out_user && user_cap) snprintf(out_user, user_cap, "%s", user->name);
        user_list_free(users);
        return UNLOCK_OK;
    }

    user_list_free(users);
    return active ? UNLOCK_FAIL : UNLOCK_LOCKED;
}

unlock_result_t auth_verify_pin(const char *pin, char *out_user, size_t user_cap)
{
    return verify_pin(pin, out_user, user_cap, false);
}

unlock_result_t auth_verify_pin_ex(const char *pin, char *out_user, size_t user_cap,
                                   bool allow_virtual)
{
    (void)allow_virtual;
    return auth_verify_pin(pin, out_user, user_cap);
}

unlock_result_t auth_verify_admin_pin(const char *pin, char *out_user, size_t user_cap)
{
    return verify_pin(pin, out_user, user_cap, true);
}

auth_result_t auth_verify_totp(const char *user, const char *code)
{
    if (!user || !code) return AUTH_FAIL;
    safe_user_t u;
    if (user_find_by_name(user, &u) != 0) return AUTH_NOUSER;
    if (!u.enabled)                 return AUTH_DISABLED;
    if (!u.totp_enable)             return AUTH_CHANNEL_OFF;
    const uint32_t now = hal_time();
    if (u.lock_until > (int64_t)now) return AUTH_LOCKED;
    if (!temp_valid(&u, now))        return AUTH_EXPIRED;
    if (u.totp_secret[0] == '\0')    return AUTH_CHANNEL_OFF;

    int64_t used = 0;
    int r = totp_verify(u.totp_secret, code, now, u.last_otp_counter, &used);
    if (r == 0) {
        u.last_otp_counter = used;
        u.failed_attempts = 0;
        return user_update(&u) == 0 ? AUTH_OK : AUTH_FAIL;
    }
    if (r == -2) return AUTH_REPLAY;

    /* 失败：累加失败计数（防暴力），达阈值锁定 */
    u.failed_attempts++;
    const int max_failed = user_policy()->max_failed;
    const int lock_secs  = user_policy()->lock_seconds;
    if (u.failed_attempts >= max_failed) {
        u.lock_until = (int64_t)now + lock_secs;
        u.failed_attempts = 0;
    }
    user_update(&u);
    return AUTH_FAIL;
}

auth_result_t auth_verify_totp_any(const char *code, char *out_user, size_t user_cap)
{
    if (!code || !*code) return AUTH_FAIL;
    safe_user_t *us = NULL;
    int n = 0;
    if (user_load_all(&us, &n) != 0 || n <= 0) { user_list_free(us); return AUTH_NOUSER; }

    const uint32_t now = hal_time();
    auth_result_t res = AUTH_FAIL;

    for (int i = 0; i < n; i++) {
        if (!us[i].enabled || !us[i].totp_enable) continue;
        if (us[i].totp_secret[0] == '\0')         continue;
        if (us[i].lock_until > (int64_t)now)      continue;
        if (!temp_valid(&us[i], now))             continue;

        int64_t used = 0;
        int r = totp_verify(us[i].totp_secret, code, now, us[i].last_otp_counter, &used);
        if (r == 0) {
            us[i].last_otp_counter = used;
            us[i].failed_attempts = 0;
            if (user_update(&us[i]) != 0) break;
            if (out_user && user_cap) {
                strncpy(out_user, us[i].name, user_cap - 1);
                out_user[user_cap - 1] = '\0';
            }
            res = AUTH_OK;
            break;
        }
        if (r == -2) { res = AUTH_REPLAY; break; }
        /* 失败不在此处累加用户级计数：身份未定，避免一次错码误伤多个用户；
         * 设备级防暴力由 auth_fsm 的 note_fail 兜底。 */
    }
    user_list_free(us);
    return res;
}

static auth_result_t verify_admin_totp(const char *code, char *out_user,
                                       size_t user_cap, bool allow_demo)
{
    if (out_user && user_cap) out_user[0] = '\0';
    if (!code || !*code) return AUTH_FAIL;
    safe_user_t *us = NULL;
    int n = 0;
    if (user_load_all(&us, &n) != 0 || n <= 0) { user_list_free(us); return AUTH_NOUSER; }

    const uint32_t now = hal_time();
    auth_result_t res = AUTH_FAIL;

    for (int i = 0; i < n; i++) {
        if (strcmp(us[i].role, "admin") != 0) continue;
        if (!us[i].enabled || !us[i].totp_enable) continue;
        /* 旧演示库中的公共种子无法证明管理员身份。 */
        if (us[i].totp_secret[0] == '\0' ||
            (!allow_demo && strcmp(us[i].totp_secret, "JBSWY3DPEHPK3PXP") == 0)) continue;
        if (us[i].lock_until > (int64_t)now) continue;

        int64_t used = 0;
        int r = totp_verify(us[i].totp_secret, code, now, us[i].last_otp_counter, &used);
        if (r == 0) {
            us[i].last_otp_counter = used;
            us[i].failed_attempts = 0;
            if (user_update(&us[i]) != 0) break;
            if (out_user && user_cap) snprintf(out_user, user_cap, "%s", us[i].name);
            res = AUTH_OK;
            break;
        }
        /* 不在此处累加失败计数：管理员 TOTP 失败由调用方按全局失败处理 */
    }
    user_list_free(us);
    return res;
}

auth_result_t auth_admin_verify_totp_user(const char *code, char *out_user, size_t user_cap)
{
    return verify_admin_totp(code, out_user, user_cap, false);
}

auth_result_t auth_admin_verify_totp(const char *code)
{
    return verify_admin_totp(code, NULL, 0, true);
}

bool auth_is_locked(void)
{
    const long now = (long)hal_time();
    safe_user_t *us = NULL;
    int n = 0;
    bool locked = false;
    if (user_load_all(&us, &n) == 0) {
        for (int i = 0; i < n; i++) {
            if (us[i].enabled && us[i].lock_until > now) { locked = true; break; }
        }
    }
    user_list_free(us);
    return locked;
}

int auth_lock_remaining(void)
{
    const long now = (long)hal_time();
    long max_left = 0;
    safe_user_t *us = NULL;
    int n = 0;
    if (user_load_all(&us, &n) == 0) {
        for (int i = 0; i < n; i++) {
            if (us[i].enabled && us[i].lock_until > now) {
                long left = us[i].lock_until - now;
                if (left > max_left) max_left = left;
            }
        }
    }
    user_list_free(us);
    return (int)max_left;
}

