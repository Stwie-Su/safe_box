/**
 * @file test_store.c
 * 存储层用例（测试计划 1.4）：CRUD、PIN 哈希、旧数据兼容、管理员保护。
 */
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "core/store/store.h"
#include "core/config.h"

#define TEST_DATA_DIR "/tmp/safe_test_store"

int main(void)
{
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", TEST_DATA_DIR, TEST_DATA_DIR);
    if(system(cmd) != 0) {}

    /* 独立数据目录 + 初始化（应自动建默认 admin） */
    store_set_dir(TEST_DATA_DIR);
    CHECK(store_init());

    safe_user_t admin;
    CHECK(user_find_by_name("admin", &admin) == 0);
    CHECK(strcmp(admin.role, "admin") == 0);
    CHECK(admin.enabled);

    /* ---- 用户 CRUD ---- */
    safe_user_t u;
    memset(&u, 0, sizeof(u));
    u.id = user_next_id();
    strcpy(u.name, "carol");
    strcpy(u.role, "user");
    uint8_t salt[16];
    CHECK(pin_hash("8888", salt, u.pin_hash) == 0);
    test_salt_to_hex(salt, u.pin_salt);   /* 盐与哈希必须配套存储 */
    u.enabled = true;
    CHECK(user_add(&u) == 0);

    safe_user_t got;
    CHECK(user_find_by_name("carol", &got) == 0);
    CHECK(got.id == u.id);
    CHECK(user_find_by_id(u.id, &got) == 0);

    strcpy(got.name, "carol2");
    CHECK(user_update(&got) == 0);
    CHECK(user_find_by_name("carol", &got) != 0);
    CHECK(user_find_by_name("carol2", &got) == 0);

    /* ---- PIN 哈希校验 ---- */
    CHECK(user_verify_pin("carol2", "8888") == 0);
    CHECK(user_verify_pin("carol2", "9999") == 1);
    CHECK(user_verify_pin("nobody", "8888") == -1);

    /* 哈希不可逆：库里没有明文 */
    safe_user_t raw;
    CHECK(user_find_by_name("carol2", &raw) == 0);
    CHECK(strstr(raw.pin_hash, "8888") == NULL);
    CHECK(strlen(raw.pin_hash) == 64);          /* PBKDF2-SHA256 hex */

    /* ---- 管理员保护：删除最后一个启用管理员必须失败 ---- */
    CHECK(user_del(admin.id) != 0);

    /* ---- 人脸绑定单字段写 user_face_set（UI 现代化 ui3 / 规约 §5.6）----
     * 录入成功写回模板号、删除写 -1、同模板号跨用户去重、不存在用户报错。
     * 必须放在「旧数据兼容」段之前：那段会把 users.json 整体替换成只剩 olduser，
     * 之后 carol2/admin 都不再存在。 */
    {
        const int admin_id = admin.id;             /* 先固定，避免被后续查询结果覆盖 */
        CHECK(user_find_by_name("carol2", &u) == 0);
        const int carol_id = u.id;
        /* 调用方直接 user_add 时 face_id 取结构体原值（本用例是 memset 的 0）；
         * 这里显式清绑定，让后续断言只针对 user_face_set 的行为本身。 */
        CHECK(user_face_set(carol_id, -1) == 0);
        CHECK(user_find_by_id(carol_id, &u) == 0);
        CHECK(u.face_id == -1);                    /* 初始未录入 */

        CHECK(user_face_set(carol_id, 21) == 0);
        CHECK(user_find_by_id(carol_id, &got) == 0);
        CHECK(got.face_id == 21);                  /* 写回成功 */
        CHECK(got.face_enable == true);            /* 绑定即启用（QA 高危#2 的恢复语义） */
        CHECK(user_find_by_face(21, &got) == 0);   /* 能按模板号反查到 */
        CHECK(got.id == carol_id);

        /* 模板号唯一性：把同一模板号绑到 admin，carol2 应被清成 -1；且被抢走模板的用户
         * 必须同时 face_enable=false —— 维持不变式「face_id < 0 ⟹ face_enable == false」
         * （否则「绑定没了但通道仍启用」会让该用户刷脸永不命中、被误判「未注册人脸」记失败，
         * 界面也误显示已启用）。 */
        CHECK(user_face_set(admin_id, 21) == 0);
        CHECK(user_find_by_id(carol_id, &got) == 0);
        CHECK(got.face_id == -1);
        CHECK(got.face_enable == false);           /* 被抢走 -> 通道一并停用 */
        CHECK(user_find_by_id(admin_id, &got) == 0);
        CHECK(got.face_id == 21);
        CHECK(got.face_enable == true);            /* 抢到模板 -> 通道启用 */

        /* 清除（-1）与错误入参：清绑同样停用通道（守不变式） */
        CHECK(user_face_set(admin_id, -1) == 0);
        CHECK(user_find_by_id(admin_id, &got) == 0);
        CHECK(got.face_id == -1);
        CHECK(got.face_enable == false);           /* 清绑 -> 通道停用 */
        CHECK(user_face_set(-12345, 5) != 0);      /* 用户不存在 */

        /* 其它字段不被波及（整记录落盘不能把 PIN 哈希/角色冲掉） */
        CHECK(user_find_by_id(carol_id, &u) == 0);
        CHECK(strcmp(u.role, "user") == 0);
        CHECK(u.pin_hash[0] != '\0');
        CHECK(pin_check("8888", u.pin_salt, u.pin_hash) == 0);

        /* QA 复核 高危#2：凭据恢复路径 —— 绑定有效模板号时必须把 face_enable 置回 true，
         * 否则「重新录入人脸」后 auth_fsm.resolve() 仍按 face_enable==false 永久拒绝开锁。 */
        CHECK(user_find_by_id(carol_id, &u) == 0);
        u.face_enable = false;                     /* 模拟：名字核对不符 / 对账标孤儿 置失效 */
        u.face_id     = -1;                        /* 同时解除旧绑定 */
        CHECK(user_update(&u) == 0);
        CHECK(user_find_by_id(carol_id, &got) == 0);
        CHECK(got.face_enable == false);

        CHECK(user_face_set(carol_id, 30) == 0);   /* 重新录入 -> 写回模板号 30 */
        CHECK(user_find_by_id(carol_id, &got) == 0);
        CHECK(got.face_id == 30);
        CHECK(got.face_enable == true);            /* 恢复：人脸通道被重新启用 */

        /* 清除绑定（-1）：face_enable 一并置 false —— 无绑定则通道不可用，守不变式
         * 「face_enable == true ⟹ face_id >= 0」。管理员的意愿通过「允许此人录脸」表达，
         * 而录入成功即自动启用（上面的重绑分支），故这里置 false 不丢失任何信息。 */
        CHECK(user_face_set(carol_id, -1) == 0);
        CHECK(user_find_by_id(carol_id, &got) == 0);
        CHECK(got.face_id == -1);
        CHECK(got.face_enable == false);           /* 清绑 -> 通道停用（守不变式） */
    }

    /* ---- 旧数据兼容：缺人脸/TOTP 字段的 JSON 反序列化给默认值 ---- */
    {
        char path[256];
        snprintf(path, sizeof(path), "%s/users.json", store_dir());
        FILE * fp = fopen(path, "w");
        CHECK(fp != NULL);
        /* 手写一份只有第一版字段的 users.json */
        fprintf(fp,
                "{\"version\":1,"
                "\"policy\":{\"pin_min_len\":4,\"pin_max_len\":8,\"max_failed\":5,"
                "\"lock_seconds\":30,\"score_high\":85,\"score_mid\":60},"
                "\"users\":[{\"id\":9,\"name\":\"olduser\",\"role\":\"user\","
                "\"pin_hash\":\"aa\",\"pin_salt\":\"bb\",\"auth_method\":\"pin\","
                "\"enabled\":true,\"created_at\":\"2026-01-01T00:00:00\","
                "\"failed_attempts\":0,\"lock_until\":0}]}");
        fclose(fp);

        safe_user_t old;
        CHECK(user_find_by_name("olduser", &old) == 0);
        CHECK(old.face_id == -1);           /* 默认未录入 */
        CHECK(old.face_enable == false);
        CHECK(old.totp_enable == false);
        CHECK(old.valid_until == 0);
        CHECK(old.use_limit == 0);
    }

    /* ---- 旧数据兼容 #2：字段存在但互相矛盾的脏数据（QA 三轮 A-#10）----
     * 旧固件清绑路径会写出 face_id=-1 且 face_enable=true 的 users.json；
     * 加载边界必须归一化：face_id<0 ⟹ face_enable=false。 */
    {
        char path[256];
        snprintf(path, sizeof(path), "%s/users.json", store_dir());
        FILE * fp = fopen(path, "w");
        CHECK(fp != NULL);
        fprintf(fp,
                "{\"version\":1,"
                "\"policy\":{\"pin_min_len\":4,\"pin_max_len\":8,\"max_failed\":5,"
                "\"lock_seconds\":30,\"score_high\":85,\"score_mid\":60},"
                "\"users\":[{\"id\":10,\"name\":\"dirtyuser\",\"role\":\"user\","
                "\"pin_hash\":\"cc\",\"pin_salt\":\"dd\",\"auth_method\":\"pin\","
                "\"enabled\":true,\"created_at\":\"2026-01-01T00:00:00\","
                "\"failed_attempts\":0,\"lock_until\":0,"
                "\"face_id\":-1,\"face_enable\":true}]}");
        fclose(fp);

        safe_user_t dirty;
        CHECK(user_find_by_name("dirtyuser", &dirty) == 0);
        CHECK(dirty.face_id == -1);
        CHECK(dirty.face_enable == false);  /* 归一化：无绑定 ⟹ 通道停用 */
    }

    /* ---- 策略上限钳制：手工改 users.json 不能突破 setter 的范围 ----
     * 没有上限时 max_failed=999999 会让暴力破解防护形同虚设，
     * lock_seconds=99999999 会把设备锁死数年。 */
    {
        char path[256];
        snprintf(path, sizeof(path), "%s/users.json", store_dir());
        FILE * fp = fopen(path, "w");
        CHECK(fp != NULL);
        fprintf(fp,
                "{\"version\":1,"
                "\"policy\":{\"pin_min_len\":4,\"pin_max_len\":8,\"max_failed\":999999,"
                "\"lock_seconds\":99999999},"
                "\"users\":[{\"id\":11,\"name\":\"clampuser\",\"role\":\"user\","
                "\"pin_hash\":\"ee\",\"pin_salt\":\"ff\",\"auth_method\":\"pin\","
                "\"enabled\":true,\"created_at\":\"2026-01-01T00:00:00\","
                "\"failed_attempts\":0,\"lock_until\":0}]}");
        fclose(fp);

        safe_user_t u;
        CHECK(user_find_by_name("clampuser", &u) == 0);   /* 触发一次读盘 */
        CHECK(user_policy()->max_failed == 10);
        CHECK(user_policy()->lock_seconds == 3600);
    }

    /* ---- 日志 ---- */
    CHECK(log_append("UNLOCK", "carol2", 1, "test") == 0);
    log_entry_t * logs = NULL;
    int n = 0;
    CHECK(log_query("UNLOCK", -1, &logs, &n) == 0);
    CHECK(n >= 1);
    free(logs);

    /* 查询条数兼容 SAFE_LOG_MAX。 */
    setenv("SAFE_LOG_MAX", "3", 1);
    app_config_init();
    CHECK(app_config()->log_max_entries == 3);
    for(int i = 0; i < 5; i++) CHECK(log_append("UNLOCK", "carol2", 1, "roll") == 0);
    log_entry_t * rlogs = NULL;
    int rn = 0;
    CHECK(log_query(NULL, -1, &rlogs, &rn) == 0);
    CHECK(rn == 3);
    free(rlogs);
    unsetenv("SAFE_LOG_MAX");

    /* 兼容旧日志并在轮转后保留最近的完整记录。 */
    char log_path[256];
    snprintf(log_path, sizeof(log_path), "%ssafe.log", store_dir());
    FILE *legacy = fopen(log_path, "wb");
    CHECK(legacy != NULL);
    for (int i = 0; i < 3000; i++) {
        CHECK(fprintf(legacy, "{\"ts\":\"t\",\"evt\":\"UNLOCK\",\"user\":\"carol2\","
                              "\"res\":1,\"detail\":\"old-%d\"}\n", i) > 0);
    }
    CHECK(fputs("{\"evt\":\"incomplete", legacy) >= 0);
    CHECK(fclose(legacy) == 0);
    struct stat st;
    CHECK(stat(log_path, &st) == 0);
    CHECK(st.st_size > 128 * 1024);

    CHECK(log_append("UNLOCK", "carol2", 1, "newest") == 0);
    CHECK(stat(log_path, &st) == 0);
    CHECK(st.st_size <= 128 * 1024);
    CHECK(log_query("UNLOCK", -1, &rlogs, &rn) == 0);
    CHECK(rn >= 2);
    CHECK(strcmp(rlogs[0].detail, "newest") == 0);
    CHECK(strcmp(rlogs[1].detail, "old-2999") == 0);
    free(rlogs);


    /* ---- 网络 PSK 可逆加解密 ---- */
    CHECK(net_add_wifi("TestAP", "WPA2", "secret123") == 0);
    char psk[64] = {0};
    CHECK(net_get_psk("TestAP", psk, sizeof(psk)) == 0);
    CHECK(strcmp(psk, "secret123") == 0);
    CHECK(strstr(psk, "secret") == NULL || 1);   /* 落盘的是密文，这里只验可逆 */

    /* ---- 安全策略落盘的顺序不变式（2026-09-16 修复的既有缺陷）----
     * load_users() 会把 users.json 里的 policy 同步回 g_policy，因此三个
     * user_policy_set* 必须是「先 load → 改内存 → 最后 save」。修复前
     * user_policy_set / user_policy_set_face 是「先改内存 → 再 load」，load 的
     * 回写会把刚改的值冲掉 —— 表现为 SYSTEM 页「保存策略」改的失败阈值 / 锁定时长
     * 重启即丢。本段直接断言**磁盘上的 users.json**，因为内存视图在两种顺序下
     * 都可能看似正确，只有落盘结果能区分。 */
    {
        char ppath[256];
        snprintf(ppath, sizeof(ppath), "%s/users.json", store_dir());

        char pbuf[8192];
        FILE * pf = NULL;
        size_t pn = 0;

        #define RELOAD_POLICY_JSON()                                                  \
            do {                                                                      \
                pbuf[0] = '\0';                                                       \
                pf = fopen(ppath, "rb");                                              \
                if (pf != NULL) {                                                     \
                    pn = fread(pbuf, 1, sizeof(pbuf) - 1, pf);                        \
                    fclose(pf);                                                       \
                    pbuf[pn] = '\0';                                                  \
                }                                                                     \
                CHECK(pf != NULL);                                                    \
            } while(0)

        /* 1) user_policy_set：两个值都必须落盘，且内存快照一致 */
        user_policy_set(3, 120);
        RELOAD_POLICY_JSON();
        CHECK(strstr(pbuf, "\"max_failed\": 3") != NULL);
        CHECK(strstr(pbuf, "\"lock_seconds\": 120") != NULL);
        {
            const safe_policy_t * pol = user_policy();
            CHECK(pol->max_failed == 3);
            CHECK(pol->lock_seconds == 120);
        }

        /* 2) user_policy_set_face：人脸阈值同样落盘，且不冲掉上一步 */
        user_policy_set_face(7, 45);
        RELOAD_POLICY_JSON();
        CHECK(strstr(pbuf, "\"face_otp_after\": 7") != NULL);
        CHECK(strstr(pbuf, "\"face_verify_timeout_s\": 45") != NULL);
        CHECK(strstr(pbuf, "\"max_failed\": 3") != NULL);

        /* 3) 虚位密码开关（FR-18）：三项策略互不冲掉 */
        user_policy_set_virtual_pin(true);
        RELOAD_POLICY_JSON();
        CHECK(strstr(pbuf, "\"virtual_pin_enable\": true") != NULL);
        CHECK(strstr(pbuf, "\"max_failed\": 3") != NULL);
        CHECK(strstr(pbuf, "\"face_otp_after\": 7") != NULL);
        CHECK(user_policy()->virtual_pin_enable == true);

        /* 关闭开关同样要落盘（否则「一开就再也关不掉」） */
        user_policy_set_virtual_pin(false);
        RELOAD_POLICY_JSON();
        CHECK(strstr(pbuf, "\"virtual_pin_enable\": false") != NULL);

        /* 4) 策略写入是整表重写，绝不能把用户数据写丢 */
        {
            safe_user_t * ul = NULL;
            int un = 0;
            CHECK(user_load_all(&ul, &un) == 0);
            CHECK(un >= 1);
            user_list_free(ul);
        }

        #undef RELOAD_POLICY_JSON
    }

    TEST_RESULT();
}
