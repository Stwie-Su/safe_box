/**
 * @file test_auth_fsm.c
 * 按原因分流与失败锁定用例（需求 v1.6 FR-19 / 测试计划 1.1 / 1.3）。
 *
 * 不依赖 LVGL；执行器走模拟后端（只打印），识别结果直接注入状态机。
 * 注入接口为 auth_fsm_submit_face(face_id, reason)，无分数概念。
 */
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/auth/auth_fsm.h"
#include "core/auth/totp.h"
#include "core/store/store.h"
#include "core/support/worker.h"
#include "hal/hal_time.h"
#include "hal/hal_actuator.h"
#include <unistd.h>          /* usleep：驱动 worker 轮询 */

static safe_err_t pulse_result = SAFE_OK;
static unsigned pulse_count;

safe_err_t hal_actuator_pulse(uint32_t ms)
{
    (void)ms;
    pulse_count++;
    return pulse_result;
}

#define TEST_DATA_DIR "/tmp/safe_test_auth"

static void setup_store(void)
{
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", TEST_DATA_DIR, TEST_DATA_DIR);
    if(system(cmd) != 0) {}
    store_set_dir(TEST_DATA_DIR);
    store_init();

    /* 两名用户：alice（user，face_id=7，绑定 TOTP）、bob（temp，face_id=8，限次 2）
     * 另有 dave（user，face_id=10，绑定 TOTP）：全程不参与失败用例，
     * 供「身份未定动态码」成功路径使用。 */
    safe_user_t u;
    memset(&u, 0, sizeof(u));
    u.id = user_next_id();
    strcpy(u.name, "alice");
    strcpy(u.role, "user");
    uint8_t salt[16];
    pin_hash("1234", salt, u.pin_hash);
    test_salt_to_hex(salt, u.pin_salt);
    u.enabled      = true;
    u.face_id      = 7;
    u.face_enable  = true;
    u.totp_enable  = true;
    CHECK(totp_secret_generate(u.totp_secret) == 0);
    u.last_otp_counter = 0;
    CHECK(user_add(&u) == 0);

    memset(&u, 0, sizeof(u));
    u.id = user_next_id();
    strcpy(u.name, "dave");
    strcpy(u.role, "user");
    pin_hash("9012", salt, u.pin_hash);
    test_salt_to_hex(salt, u.pin_salt);
    u.enabled      = true;
    u.face_id      = 10;
    u.face_enable  = true;
    u.totp_enable  = true;
    CHECK(totp_secret_generate(u.totp_secret) == 0);
    u.last_otp_counter = 0;
    CHECK(user_add(&u) == 0);

    memset(&u, 0, sizeof(u));
    u.id = user_next_id();
    strcpy(u.name, "bob");
    strcpy(u.role, "temp");
    pin_hash("5678", salt, u.pin_hash);
    test_salt_to_hex(salt, u.pin_salt);
    u.enabled      = true;
    u.face_id      = 8;
    u.face_enable  = true;
    u.use_limit    = 2;
    CHECK(user_add(&u) == 0);
}

static void fsm_reset(void)
{
    unlink(TEST_DATA_DIR "/auth-lock");
    auth_fsm_init();
}

/* v1.9：PIN 校验改为异步 worker，测试需手工驱动。提交后主线程反复 worker_poll()，
 * 直到状态机离开 FSM_VERIFYING（后台已完成并派发 done 回调）。
 * 上限 ~5s，足够 Debug 构建下的少量用户；超时由后续 CHECK 暴露为失败。 */
static void pump_pin(void)
{
    for (int i = 0; i < 1000; i++) {
        worker_poll();
        if (auth_fsm_state() != FSM_VERIFYING) return;
        usleep(5000);   /* 5ms */
    }
}

/* 状态已不在校验中、但仍需派发「迟到回调」时使用：固定时长内反复 worker_poll。 */
static void drain_worker_ms(int ms)
{
    for (int t = 0; t < ms; t += 5) { worker_poll(); usleep(5000); }
}

/* v2026-10-07：动态码校验也下沉 worker（认证路径零同步落盘）。
 * 提交后**仍停在 WAIT_OTP**（不新增状态），泵到状态离开为止。 */
static void pump_otp(void)
{
    for (int i = 0; i < 1000; i++) {
        worker_poll();
        if (auth_fsm_state() != FSM_WAIT_OTP) return;
        usleep(5000);
    }
}

static void add_expired_temp_user(void)
{
    /* carol：临时用户，有效期已过（valid_until = now - 10） */
    safe_user_t u;
    memset(&u, 0, sizeof(u));
    u.id = user_next_id();
    strcpy(u.name, "carol");
    strcpy(u.role, "temp");
    uint8_t salt[16];
    pin_hash("abcd", salt, u.pin_hash);
    test_salt_to_hex(salt, u.pin_salt);
    u.enabled     = true;
    u.face_id     = 9;
    u.face_enable = true;
    u.valid_until = (int64_t)hal_time() - 10;
    CHECK(user_add(&u) == 0);
}

static void add_fr21_user(void)
{
    /* frank：FR-21 凭据一致性用例专用（face_id=12）。
     * 单独建一个用户而不复用 alice/bob，是为了让「凭据被标失效」这个副作用
     * 不污染其它用例（face_enable 一旦置 false，该用户的人脸通道就此关闭）。 */
    safe_user_t u;
    memset(&u, 0, sizeof(u));
    u.id = user_next_id();
    strcpy(u.name, "frank");
    strcpy(u.role, "user");
    uint8_t salt[16];
    pin_hash("3456", salt, u.pin_hash);
    test_salt_to_hex(salt, u.pin_salt);
    u.enabled     = true;
    u.face_id     = 12;
    u.face_enable = true;
    CHECK(user_add(&u) == 0);
}

/* grace：异步落盘「不丢更新」专项用例专用（face_id=21）。
 * 单建一个用户，避免与前面用例在 alice / frank 身上累积的计数互相污染。 */
static void add_sidefx_user(void)
{
    safe_user_t u;
    memset(&u, 0, sizeof(u));
    u.id = user_next_id();
    strcpy(u.name, "grace");
    strcpy(u.role, "user");
    uint8_t salt[16];
    pin_hash("7777", salt, u.pin_hash);
    test_salt_to_hex(salt, u.pin_salt);
    u.enabled     = true;
    u.face_id     = 21;
    u.face_enable = true;
    CHECK(user_add(&u) == 0);
}

/* henry：动态码单飞用例专用。alice 已锁定、dave 在 1.3 消耗过当前窗口的码，
 * 都不能复用（同一个时间片的码会被防重放判 REPLAY）。 */
static void add_otp_user(void)
{
    safe_user_t u;
    memset(&u, 0, sizeof(u));
    u.id = user_next_id();
    strcpy(u.name, "henry");
    strcpy(u.role, "user");
    uint8_t salt[16];
    pin_hash("2468", salt, u.pin_hash);
    test_salt_to_hex(salt, u.pin_salt);
    u.enabled     = true;
    u.face_id     = 31;
    u.face_enable = true;
    u.totp_enable = true;
    CHECK(totp_secret_generate(u.totp_secret) == 0);
    u.last_otp_counter = 0;
    CHECK(user_add(&u) == 0);
}

/* ivan：FR-21 审计用例专用。frank 在 1.11 已被标失效，而失效标记是**幂等**的
 * （已失效就不写盘、也不记审计），拿它复用会误判成「审计丢失」。 */
static void add_fr21_audit_user(void)
{
    safe_user_t u;
    memset(&u, 0, sizeof(u));
    u.id = user_next_id();
    strcpy(u.name, "ivan");
    strcpy(u.role, "user");
    uint8_t salt[16];
    pin_hash("1357", salt, u.pin_hash);
    test_salt_to_hex(salt, u.pin_salt);
    u.enabled     = true;
    u.face_id     = 41;
    u.face_enable = true;
    CHECK(user_add(&u) == 0);
}

int main(void)
{
    worker_init();   /* v1.9：PIN 异步校验依赖后台 worker，测试需先起线程 */
    setup_store();
    fsm_reset();

    /* ---- 1.1 OK → 直接开锁（无分数，原因码即结论） ---- */
    auth_fsm_submit_face(7, FACE_RES_OK);
    CHECK(auth_fsm_state() == FSM_UNLOCKED);
    CHECK(auth_fsm_last_reason() == FACE_RES_OK);

    fsm_reset();
    pulse_result = SAFE_ERR_BUSY;
    unsigned previous_pulses = pulse_count;
    CHECK(auth_fsm_note_unlock("alice") == SAFE_ERR_BUSY);
    CHECK(pulse_count == previous_pulses + 1);
    CHECK(auth_fsm_state() == FSM_DENY);
    pulse_result = SAFE_OK;

    /* ---- 1.2 NO_MATCH 计数（陌生人脸 -1：只计设备级，不产生用户级锁定）----
     * 1/2 次 DENY，第 3 次（face_otp_after 默认 3）转 WAIT_OTP */
    fsm_reset();
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_state() == FSM_DENY);
    CHECK(auth_fsm_last_reason() == FACE_RES_NO_MATCH);

    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_state() == FSM_DENY);

    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_state() == FSM_WAIT_OTP);        /* 连续 3 次未匹配 → 强制动态码 */
    CHECK(auth_fsm_pending_user()[0] == '\0');      /* 身份未定（模组未给出匹配 ID） */

    /* WAIT_OTP 中继续 NO_MATCH：继续计数，第 5 次（max_failed 默认 5）→ LOCKOUT */
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_state() == FSM_WAIT_OTP);        /* 第 4 次：未达锁定，保持等待动态码 */
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_state() == FSM_LOCKOUT);         /* 第 5 次：设备级锁定 */
    auth_fsm_init();
    CHECK(auth_fsm_state() == FSM_LOCKOUT);
    CHECK(auth_fsm_lock_remaining() > 0);
    previous_pulses = pulse_count;
    CHECK(auth_fsm_note_unlock("alice") == SAFE_ERR_LOCKED);
    CHECK(pulse_count == previous_pulses);

    /* LOCKOUT 期间提交结果被忽略 */
    auth_fsm_submit_face(-1, FACE_RES_OK);
    CHECK(auth_fsm_state() == FSM_LOCKOUT);

    /* 已匹配用户的 NO_MATCH 走用户级计数：连续打满触发该用户锁定（ADR-3 双轨）
     * ★ 用户级落盘已下沉 worker：断言**必须**先泵完后台作业，否则读到的还是旧值。 */
    fsm_reset();
    for(int i = 0; i < 5; i++) auth_fsm_submit_face(7, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_state() == FSM_LOCKOUT);         /* 设备级也达 max_failed */
    drain_worker_ms(300);
    {
        safe_user_t alice;
        CHECK(user_find_by_name("alice", &alice) == 0);
        CHECK(alice.lock_until > (int64_t)hal_time());   /* 用户级锁定生效 */
    }
    fsm_reset();
    /* alice 已被用户级锁定：动态码校验应跳过她（totp_any），bob 未绑 totp → 失败 */
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_state() == FSM_WAIT_OTP);
    {
        safe_user_t alice;
        CHECK(user_find_by_name("alice", &alice) == 0);
        char code[8] = {0};
        uint64_t now = hal_time();
        CHECK(totp_at_time(alice.totp_secret, now, 6, code, sizeof(code)) == 0);
        auth_fsm_submit_otp(code);
        pump_otp();
        CHECK(auth_fsm_state() == FSM_DENY);        /* alice 被用户级锁定 → 拒绝退出 */
    }

    /* ---- 1.3 WAIT_OTP（身份未定）+ 动态码 → 开锁（auth_verify_totp_any 路径） ----
     * 用 dave：alice 在上一段已被用户级锁定，totp_any 会正确跳过她。 */
    fsm_reset();
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);    /* 陌生人脸，同样走计数 */
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_state() == FSM_WAIT_OTP);
    {
        safe_user_t dave;
        CHECK(user_find_by_name("dave", &dave) == 0);
        char code[8] = {0};
        /* 状态机内部用 hal_time() 校验，这里必须用同一时间源生成当前窗口的码 */
        uint64_t now = hal_time();
        CHECK(totp_at_time(dave.totp_secret, now, 6, code, sizeof(code)) == 0);
        auth_fsm_submit_otp(code);
        pump_otp();                                 /* 动态码校验已在 worker 线程 */
        CHECK(auth_fsm_state() == FSM_UNLOCKED);
    }

    /* 后续用例复用 Alice，先清理上一个用例的账户锁定。 */
    drain_worker_ms(100);
    safe_user_t alice;
    CHECK(user_find_by_name("alice", &alice) == 0);
    alice.lock_until = 0;
    alice.failed_attempts = 0;
    CHECK(user_update(&alice) == 0);

    /* ---- 1.4 WAIT_OTP 中匹配用户的 OK 帧直接放行（人脸本身即凭据） ---- */
    fsm_reset();
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_state() == FSM_WAIT_OTP);
    auth_fsm_submit_face(7, FACE_RES_OK);
    CHECK(auth_fsm_state() == FSM_UNLOCKED);

    /* ---- 1.5 LIVENESS_FAIL → 拒绝 + 计数（防伪） ---- */
    fsm_reset();
    auth_fsm_submit_face(7, FACE_RES_LIVENESS_FAIL);
    CHECK(auth_fsm_state() == FSM_DENY);
    CHECK(auth_fsm_last_reason() == FACE_RES_LIVENESS_FAIL);

    /* ---- 1.6 TIMEOUT / ERROR → 不计数不迁移 ---- */
    fsm_reset();
    auth_fsm_submit_face(7, FACE_RES_TIMEOUT);
    CHECK(auth_fsm_state() == FSM_IDLE);
    auth_fsm_submit_face(7, FACE_RES_ERROR);
    CHECK(auth_fsm_state() == FSM_IDLE);
    auth_fsm_submit_face(7, FACE_RES_OK);           /* 随后正常开锁，证明计数未被污染 */
    CHECK(auth_fsm_state() == FSM_UNLOCKED);

    /* ---- 1.7 临时用户次数用尽 → 直接删除（FR-9 v1.6，原为置停用） ----
     * ★ 计数与删除都在 worker 里做读改写：每次断言落盘结果前都要先泵完。 */
    fsm_reset();
    auth_fsm_submit_face(8, FACE_RES_OK);
    CHECK(auth_fsm_state() == FSM_UNLOCKED);
    drain_worker_ms(300);
    safe_user_t bob;
    CHECK(user_find_by_name("bob", &bob) == 0);
    CHECK(bob.used_count == 1);

    auth_fsm_submit_face(8, FACE_RES_OK);
    drain_worker_ms(300);
    CHECK(user_find_by_name("bob", &bob) != 0);     /* 次数用尽：用户已删除 */
    CHECK(auth_fsm_state() == FSM_UNLOCKED);

    /* 删除后再刷该脸 → 陌生人处理（DENY 计数） */
    auth_fsm_submit_face(8, FACE_RES_OK);
    CHECK(auth_fsm_state() == FSM_DENY);

    /* ---- 1.8 临时用户过期 → 直接删除（FR-9 v1.6） ---- */
    fsm_reset();
    add_expired_temp_user();
    CHECK(user_find_by_name("carol", &bob) == 0);   /* 复用 bob 变量做查询 */
    auth_fsm_submit_face(9, FACE_RES_OK);
    drain_worker_ms(300);
    CHECK(user_find_by_name("carol", &bob) != 0);   /* 过期：用户已删除 */
    CHECK(auth_fsm_state() == FSM_IDLE);            /* 授权失效不计设备级失败 */

    /* ---- 1.9 PIN 通道不受影响（v1.9：改为异步 worker 校验） ----
     * auth_fsm_submit_pin 现为异步：提交后立即进入 FSM_VERIFYING（界面显示「校验中」），
     * PBKDF2 在后台线程执行，完成回调经 worker_poll() 回主线程后才迁移终态。
     * 因此断言改为「提交 → 处于校验中 → 泵到结果 → 断言终态」。 */
    fsm_reset();
    auth_fsm_submit_pin("1234");
    CHECK(auth_fsm_state() == FSM_VERIFYING);   /* 异步：提交后不阻塞，立即进入校验中 */
    pump_pin();
    CHECK(auth_fsm_state() == FSM_UNLOCKED);

    fsm_reset();
    auth_fsm_submit_pin("0000");
    CHECK(auth_fsm_state() == FSM_VERIFYING);
    pump_pin();
    CHECK(auth_fsm_state() == FSM_DENY);

    /* ---- 1.10 auth_fsm_fail_streak() 只读连败计数（UI 现代化 ui1 / 规约 §5.2） ----
     * 横幅「未匹配（n/face_otp_after）」直接读它，接口必须与实际计数一致，
     * 且成功开锁与进入 LOCKOUT 后都归零。 */
    fsm_reset();
    CHECK(auth_fsm_fail_streak() == 0);
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_fail_streak() == 1);
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_fail_streak() == 2);
    auth_fsm_submit_face(7, FACE_RES_OK);           /* 成功开锁 → 连败清零 */
    CHECK(auth_fsm_fail_streak() == 0);

    fsm_reset();
    for(int i = 0; i < 5; i++) auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_state() == FSM_LOCKOUT);         /* 达 max_failed 进锁定 */
    CHECK(auth_fsm_fail_streak() == 0);             /* 进入锁定时同时清零 */
    CHECK(auth_fsm_lock_remaining() > 0);

    /* TIMEOUT / ERROR 不计数（与 1.6 同源，这里专门锁住 fail_streak 不被污染） */
    fsm_reset();
    auth_fsm_submit_face(7, FACE_RES_TIMEOUT);
    auth_fsm_submit_face(7, FACE_RES_ERROR);
    CHECK(auth_fsm_fail_streak() == 0);

    /* ---- 1.11 FR-21 防线 1（v1.4）：核对模组返回的用户名 ----
     * 场景：模组说「这是 face_id=12 的用户」，但它报的名字必须与本地记录一致；
     * 不一致意味着这张脸在模组侧绑的不是本地记录的这个人（换绑 / 冒用 / 模组被换过），
     * 属「凭据失效」而非「用户敲错了」—— 所以拒绝开锁并把本地人脸凭据标记失效。 */
    fsm_reset();
    add_fr21_user();                                     /* frank, face_id=12 */
    auth_fsm_submit_face_ex(12, FACE_RES_OK, "frank");   /* 名字一致 → 正常开锁 */
    CHECK(auth_fsm_state() == FSM_UNLOCKED);

    fsm_reset();
    auth_fsm_submit_face_ex(12, FACE_RES_OK, "mallory"); /* 名字不符 → 拒绝 */
    CHECK(auth_fsm_state() == FSM_DENY);
    drain_worker_ms(300);                                /* 失效标记由 worker 落盘 */
    safe_user_t chk;
    CHECK(user_find_by_face(12, &chk) == 0);             /* 绑定关系还在… */
    CHECK(chk.face_enable == false);                     /* …但凭据已标记失效 */
    CHECK(auth_fsm_fail_streak() == 0);                  /* 不一致不是暴力尝试：不计失败数 */

    /* 凭据失效后，模组就算报对名字也不再放行（须管理员重新录入） */
    fsm_reset();
    auth_fsm_submit_face_ex(12, FACE_RES_OK, "frank");
    CHECK(auth_fsm_state() == FSM_DENY);

    /* 实际模组返回空绑定名称时拒绝。 */
    fsm_reset();
    auth_fsm_submit_face(7, FACE_RES_OK);                /* 兼容入口，内部 mod_name=NULL */
    CHECK(auth_fsm_state() == FSM_UNLOCKED);
    fsm_reset();
    auth_fsm_submit_face_ex(7, FACE_RES_OK, "");
    CHECK(auth_fsm_state() == FSM_DENY);

    /* ---- 1.12 单飞：VERIFYING 期间重复提交被忽略 ----
     * 先提交正确 PIN "1234"，随即提交错误 PIN "0000"；第二次必须被忽略，只跑第一次的作业
     * → 终态 UNLOCKED（若第二次生效会变 DENY，据此判定）。 */
    fsm_reset();
    auth_fsm_submit_pin("1234");
    CHECK(auth_fsm_state() == FSM_VERIFYING);
    auth_fsm_submit_pin("0000");                 /* 应被忽略：不得新增作业 */
    CHECK(auth_fsm_state() == FSM_VERIFYING);
    pump_pin();
    CHECK(auth_fsm_state() == FSM_UNLOCKED);

    /* ---- 1.13 超时后陈旧结果：按世代号丢弃，不改变终态（L2） ----
     * 构造「旧作业未返回时跨过一次超时、又发起新提交」的最坏情形：
     *   submit A("0000") → tick 强判超时（回 IDLE、世代作废）→ submit B("1234") → 再派发 A 的迟到回调。
     * 只按 state==VERIFYING 判新旧会把 A 的旧结果误当成 B 的；有了世代号，A 被丢弃，
     * 终态由 B 决定 → UNLOCKED（若世代号缺失，A 会先把状态打到 DENY）。 */
    fsm_reset();
    auth_fsm_set_verify_timeout(0);              /* 下一次 tick 立即超时（构造超时场景） */
    auth_fsm_submit_pin("0000");                 /* A：若被误当作 B 会判 DENY */
    CHECK(auth_fsm_state() == FSM_VERIFYING);
    auth_fsm_tick();                             /* 安全网：VERIFYING → IDLE，A 世代作废 */
    CHECK(auth_fsm_state() == FSM_IDLE);
    auth_fsm_set_verify_timeout(120);            /* 复位，避免影响 B */
    auth_fsm_submit_pin("1234");                 /* B：新世代 */
    CHECK(auth_fsm_state() == FSM_VERIFYING);
    pump_pin();                                  /* 先派发 A（FIFO，被丢弃），再派发 B → UNLOCKED */
    CHECK(auth_fsm_state() == FSM_UNLOCKED);

    /* ---- 1.14 后台未回调的兜底：安全网超时回 IDLE，不误判（L2/安全网） ----
     * 模拟 worker 迟迟不回调：提交正确 PIN 后不泵，强制超时 → 回 IDLE 且不计失败；
     * 随后迟到的回调（即便 PIN 正确）也必须被丢弃 → 不误开锁。 */
    fsm_reset();
    auth_fsm_set_verify_timeout(0);
    auth_fsm_submit_pin("1234");                 /* 正确 PIN，但后台尚未回调 */
    CHECK(auth_fsm_state() == FSM_VERIFYING);
    auth_fsm_tick();                             /* 安全网：放弃等待 */
    CHECK(auth_fsm_state() == FSM_IDLE);
    CHECK(auth_fsm_fail_streak() == 0);          /* 超时不计入失败（不误判） */
    auth_fsm_set_verify_timeout(120);            /* 复位 */
    drain_worker_ms(300);                        /* 派发迟到回调：状态已非 VERIFYING → 丢弃 */
    CHECK(auth_fsm_state() == FSM_IDLE);         /* 不误开锁 */
    CHECK(auth_fsm_fail_streak() == 0);

    /* ---- 1.15 异步落盘「不丢更新」（2026-10-07 认证副作用专项） ----
     * 把「读→改→写」拆到两个线程时最容易踩的坑：若主线程基于快照算出
     * failed_attempts+1 再让 worker 去写，一帧内连打 N 次只会落盘 +1，
     * max_failed 永远打不满 —— 失败锁定形同虚设。
     * 本用例连打 (max_failed - 1) 次同一用户的 NO_MATCH，断言计数**恰好**
     * 等于提交次数（少了=丢更新，多了=重复计）。 */
    fsm_reset();
    add_sidefx_user();
    {
        safe_user_t g;
        CHECK(user_find_by_name("grace", &g) == 0);
        CHECK(g.failed_attempts == 0);
        CHECK(g.lock_until == 0);
    }
    for (int i = 0; i < 4; i++) auth_fsm_submit_face(21, FACE_RES_NO_MATCH);
    drain_worker_ms(300);
    {
        safe_user_t g;
        CHECK(user_find_by_name("grace", &g) == 0);
        CHECK(g.failed_attempts == 4);      /* 读改写被拆开的话这里会是 1 */
        CHECK(g.lock_until == 0);           /* 未达 max_failed(5)：不得提前锁定 */
    }
    /* 补第 5 次打满：应置 lock_until 并把计数清零（与主体语义一致） */
    auth_fsm_submit_face(21, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_state() == FSM_LOCKOUT); /* 设备级同时达 max_failed */
    drain_worker_ms(300);
    {
        safe_user_t g;
        CHECK(user_find_by_name("grace", &g) == 0);
        CHECK(g.lock_until > (int64_t)hal_time());
        CHECK(g.failed_attempts == 0);      /* 打满即清零 */
    }

    /* ---- 1.16 动态码单飞：连点两次只投一个作业（2026-10-08 回归） ----
     * 世代号能丢弃「结果」，却撤销不了 worker **已执行的副作用**：若不单飞，
     * 连点两次会投出两个作业——第一个在 worker 里把 last_otp_counter 写回
     * （码被消耗），其 done 因世代号不匹配被丢弃 → 不开锁；第二个随后判
     * AUTH_REPLAY。净结果：**码被吃掉、门没开**。单飞从源头杜绝第二个作业。 */
    fsm_reset();
    add_otp_user();
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    auth_fsm_submit_face(-1, FACE_RES_NO_MATCH);
    CHECK(auth_fsm_state() == FSM_WAIT_OTP);
    {
        safe_user_t henry;
        CHECK(user_find_by_name("henry", &henry) == 0);
        char code[8] = {0};
        uint64_t now = hal_time();
        CHECK(totp_at_time(henry.totp_secret, now, 6, code, sizeof(code)) == 0);
        auth_fsm_submit_otp(code);
        auth_fsm_submit_otp(code);           /* 连点第二次：必须被忽略 */
        pump_otp();
        /* 若真投出了第二个作业，终态会是 DENY（REPLAY）而不是 UNLOCKED */
        CHECK(auth_fsm_state() == FSM_UNLOCKED);
    }

    /* ---- 1.17 FR-21 凭据失效的审计不丢（2026-10-08 回归） ----
     * 把同步逻辑下沉 worker 时最易漏的就是「原分支落了几条日志，下沉后少落
     * 一条」。凭据失效是安全相关动作，FR-21 要求可追溯——这一条曾漏过。 */
    fsm_reset();
    add_fr21_audit_user();
    auth_fsm_submit_face_ex(41, FACE_RES_OK, "mallory");   /* 名字不符 → 标失效 */
    CHECK(auth_fsm_state() == FSM_DENY);
    drain_worker_ms(300);
    {
        log_entry_t * rows = NULL;
        int n = 0;
        CHECK(log_query("ALARM", -1, &rows, &n) == 0);
        int found = 0;
        for (int i = 0; i < n; i++) {
            if (rows[i].detail[0] && strstr(rows[i].detail, "人脸凭据已标记失效") != NULL) found = 1;
        }
        free(rows);
        CHECK(found == 1);   /* 审计必须由 worker 落到 safe.log */
    }

    worker_shutdown();   /* 收尾：等后台退出，避免进程退出时作业在途 */
    TEST_RESULT();
}

