# 智能保险柜系统 · plan

> 版本：v1.7　日期：2026-10-15
> 变更记录（每版一行；各版完整变更叙述保存在本文件的 git 历史旧版里，`git log -- docs/规约/plan.md` 可查）：
> - v1.7（2026-10-15）：术语与命名统一（措辞通俗化、新增 §1.3 命名规则、HAL 后端文件统一 `backend_` 前缀、`face_service_*`→`hal_face_*`、`backend_verify_*`→`auth_verify_*`），行为零变化。
> - v1.6（2026-10-14）：相机格式锁定 MJPG（cam_probe 实测定案）；删除 YUYV 降级分支约 120 行；新增硬件能力探测工具。
> - v1.5（2026-09-17~20）：自研 MQTT T01 codec / T02 inflight 落地并带确定性单测；FM225 录入闭环与 FR-21 凭据对账收口；`refactor/skeleton` 并入 main。
> - v1.4（2026-09-13~15）：FM225 真机接入与 UVC MJPG 预览定案；补齐 §5.11 tick 同源、§5.20 命令超时分型、§5.21 hal_net、§5.22 UI 层约定、§5.23 日志上限。
> - v1.3（2026-09-08~10）：全量代码审计驱动——face 单线程 poll 双 fd（全机线程 ≤4 封顶）、store 内存缓存 + 原子替换写、event_bus payload 强制 POD、worker 与 event_bus 职责边界。
> - v1.2（2026-09-08 前）：与《spec》v1.2–v1.6 对齐（置信度三档废弃改按失败原因分流、自研 MQTT 3.1.1 客户端、§7.5 加密与身份层、broker 两阶段与 RTC 接入）。
> 归属：本项目 `docs/`（随仓库入库管理，2026-09-30 用户拍板；`资料/` 不入库仅本地）
> 代码位置：Ubuntu VM `~/桌面/lv_port_linux`
> 接口签名均取自仓库头文件，与代码不一致时**以代码为准并回改本文件**；文中尚未实现的目标项均已显式标注「目标项 / 未实现」。

---

## 文档定位

本规约定义「怎么做」：技术路线、架构、目录结构、线程模型、**接口约定（参数 / 返回值 / 功能 / 调用关系）**、构建与部署、扩展规范。

需求见同目录《spec》。**需求优先于实现**：需求变更时先改spec，再据此调整本规约与代码。

---

## 1. 架构总览

### 1.1 分层与依赖方向

```
ui/          表现层：页面、主题、控件、字体
   ↓ 单向依赖
core/        业务层：auth（认证） / store（存储） / remote（远程） / support（支撑）
   ↓ 单向依赖
hal/         硬件抽象层：face / actuator / camera / time / net
   ↓
platform/    平台适配：SDL(PC) / FBDEV(目标板)
```

硬约束：

- 依赖**严格单向向下**。`ui` 不得直接调 `hal`；`core` 不得感知具体后端实现；`hal` 不得引用上层。
- `core` 不出现平台头文件（不含 LVGL、不含 SDL/fbdev），保证可移植与可单测。
- 硬件差异全部收敛在 `hal` 的后端注册机制内。
- **`ui` 不得直接调系统接口**（v1.4 明文）：需要系统信息时在 `hal` 开接口，例如存储占用 → `hal_storage_used_pct()`。`check_layers.sh` 只查包含关系，抓不到"在 ui 层 `#include <sys/statvfs.h>` 自己算"这类穿透（历史遗留：`page_monitor.c` 曾如此），要靠评审兜住。

### 1.2 设计原则

| 原则 | 落地方式 |
|---|---|
| 后端可替换 | HAL 以函数指针表注册，构建期选后端，业务零改动 |
| 配置集中 | 阈值与地址集中在 `app/core/config.c`，支持环境变量覆盖，禁止散落魔法数 |
| 错误码统一 | 除认证域语义外统一 `safe_err_t`，禁止各模块自造返回码 |
| 主题 token 化 | UI 取色走 `theme_color()` 与全局样式，禁止硬编码颜色值 |
| 异步不阻塞 | 阻塞任务（PBKDF2、文件 IO）下沉后台线程，主线程只做渲染与分发 |
| 事件解耦 | 跨模块通知走 `event_bus`，发布方与订阅方互不知情 |

---

### 1.3 命名规则（v1.7 新增，全仓单源）

**文件命名**

| 角色 | 命名 | 例 |
|---|---|---|
| HAL 对外接口（业务层唯一可见） | `hal_<子系统>.h` | `hal_camera.h` |
| HAL 分发层（选后端 + 转发） | `<子系统>_service.c` | `camera_service.c` |
| HAL 后端函数表（内部头） | `<子系统>_backend.h` | `camera_backend.h` |
| HAL 具体后端 | `backend_<实现名>.c`；无硬件占位统一 `backend_none.c` | `backend_v4l2.c` |
| 页面 | `page_<页名>.c` | `page_face.c` |

**函数前缀**（前缀=归属，动词=行为）

| 归属 | 前缀 | 例 |
|---|---|---|
| HAL 对外接口 | `hal_<子系统>_` | `hal_camera_start()` |
| HAL 后端实例（const 表对象） | `<子系统>_backend_<实现>` | `hal_camera_backend_v4l2` |
| 认证判定（读真实文件，仅 worker 线程调用） | `auth_verify_` | `auth_verify_pin()` |
| 落盘（仅 worker 调）/ 只读副本 / 异步作业 | `store_` / `store_cache_` / `astore_` | `user_add()` / `store_cache_find_by_id()` / `astore_modify_user()` |
| 异步作业两半 | `*_worker` / `*_done` | `pin_worker` / `pin_done` |
| 总线订阅 / 控件事件回调 | `on_*` / `*_cb` | `on_face_event` / `verify_btn_cb` |
| 文件私有助手 | `static` + 短名（mk_/build_/fmt_…） | `mk_corner` |
| 类型 | `<模块>_<名词>_t`；全工程通用用 `safe_` | `hal_camera_backend_t` / `safe_err_t` |


## 2. 文件目录结构

### 2.1 顶层

| 路径 | 职责 | 备注 |
|---|---|---|
| `app/` | 业务源码（唯一真源） | 50 个 `.c`、40 个 `.h` |
| `lvgl/` | LVGL 子模块 | v9 |
| `build_pc/` | PC(SDL) 构建产物 | 已忽略入库，保留 |
| `build_board/` | 目标板构建产物 | Sprint2 创建 |
| `cmake/` | 工具链与特性开关（含 `SafeFeatures.cmake`） | |
| `configs/` | defconfig（如 `get_started.defconfig`） | |
| `data/` | 运行时数据（PC 阶段） | 已忽略入库 |
| `tests/` | 单元测试（ctest） | 4 个用例 |
| `tools/` | 字体生成、TOTP 自测等脚本 | |
| `ports/`、`third_party/` | 平台移植与第三方依赖 | |
| `.vscode/` | 编辑器配置 | 见《配置笔记》 |
| `lv_port_linux.code-workspace` | 工作区文件 | |
| `docs/` | 规格文档（spec 必备） | `规约/`（需求/技术路线/技术路线对比） |

> 文档类文件**随仓库入库**，规格统一置于 `docs/规约/`（spec + plan + 技术路线对比）；Bug 案例/台账与只读归档移至 `历史存档/`（git 追踪，可随时查历史）；环境配置与排错笔记仍在 `~/桌面/配置笔记/`（项目外）。

### 2.2 `app/` 分层

```
app/
├── main.c                 入口：platform_bootstrap → lv_init → platform_init_io → app_main → 主循环
├── app.c / app.h          应用编排：初始化顺序与周期节拍
├── core/
│   ├── auth/              认证域
│   │   ├── auth_fsm.c/h       认证状态机：按失败原因分流（FR-2/FR-4/FR-19/FR-20）
│   │   ├── auth_verify.c/h 统一解锁后端与返回码（FR-1/FR-3）
│   │   └── totp.c/h           RFC6238 动态码与防重放
│   ├── store/             存储域
│   │   ├── store.c/h          JSON 抽象层：用户/策略/日志/网络/设备密钥（唯一凭据体系；v1.3 目标模型见 §5.5）
│   │   └── （credentials.c/h 待删除——v1.6 已决策，代码同步项 R3，见 §10）
│   ├── remote/            远程域
│   │   ├── mqtt_client.c/h    **目标**：自研精简 MQTT 3.1.1 客户端（poll 状态机、QoS1 重发、重连退避、LWT）；**现状**：仍是 Paho MQTTAsync，R9 自研为独立里程碑（决-2）
│   │   ├── tls_stream.c/h     可插拔加密层：明文进 / 明文出（恒等后端 / mbedTLS 双向 TLS）
│   │   ├── rpc.c/h            指令分发与回执（含 req_id 去重与序号窗口防重放）
│   │   └── mqtt_stub.c / rpc_stub.c   特性关闭时的空实现
│   ├── support/           支撑域
│   │   ├── async_store.c/h    store 的异步包装（回调回主线程）
│   │   ├── worker.c/h         单后台线程 + 结果泵
│   │   ├── crypto.c/h         PBKDF2 / AES
│   │   ├── sha1.c/h           TOTP 依赖
│   │   └── event_bus.c/h      订阅发布总线
│   ├── config.c/h         配置快照（环境变量 > 存储策略 > 编译默认）
│   └── err.c/h            统一错误码
├── hal/                   硬件抽象层
│   ├── hal_face.c/h           人脸服务分发层（事件驱动 + 后端函数表）
│   ├── hal_actuator.c/h       执行器（脉冲上限 500ms）
│   ├── hal_camera.c/h         相机（V4L2；多节点扫描 + MJPG 锁定，见 §5.13）
│   ├── hal_time.c/h           时间源（sys / rtc）
│   ├── hal_net.c/h            网络（WiFi 扫描/状态；iw 主后端 + mock，见 §5.21）
│   └── face/ actuator/ camera/ time/ net/   各能力的后端实现与后端头文件
├── platform/              平台适配
│   ├── platform.h / platform_sdl.c / platform_fbdev.c
│   ├── debug_hooks.c/h        调试钩子（环境变量驱动弹窗与截图）
│   └── perf_probe.h           性能探针
└── ui/                    表现层
    ├── ui.c/h                 外壳：顶栏 + 页签 + 路由
    ├── theme.c/h              五套主题与全局样式（默认值单源 DEFAULT_THEME_IDX，见 §5.22）
    ├── ui_scale.h             尺寸与缩放
    ├── pages/                 各页面（home/users/logs/face/network/system/devkeypad/otp，见 §5.22）
    ├── widgets/               复用控件
    └── fonts/                 中文字体与声明
```

---

## 3. 线程与并发模型

### 3.1 现状（Sprint1 已实现）

| 线程 | 职责 | 节拍 |
|---|---|---|
| 主线程（LVGL） | 渲染、状态机心跳、结果泵、事件派发、指令分发 | 20ms / 100ms / 5s 三级节拍 |
| worker 后台线程 ×1 | PBKDF2 校验、文件 IO、网络凭据读写 | 由 `worker_post` 投递 |
| MQTT 网络线程 | 自研客户端的 poll 循环：连接 / 收发 / 重连退避；消息只入线程安全队列，不触碰 UI | 由 `rpc` 层启动 |

主线程节拍分工：

| 函数 | 周期 | 内容 |
|---|---|---|
| `app_tick_fast()` | 20ms | `worker_poll()` → `event_bus_pump()` → `rpc_poll()` → `hal_face_tick()` |
| `app_tick_slow()` | 100ms | `auth_fsm_tick()`（轮询人脸结果、状态超时推进） |
| `app_tick_periodic()` | 5s | `rpc_publish_status_now()` |

并发约定（**必须遵守**）：

- LVGL **非线程安全**，所有 UI 操作只能在主线程。
- 后台线程完成回调通过 `worker_post(fn, arg, done)` 的 `done` 在主线程 `worker_poll()` 执行。
- 跨线程事件用 `event_bus_post()`，主线程 `event_bus_pump()` 派发；主线程可直接 `event_bus_publish()` 同步派发。
- MQTT 线程只入队，主线程 `rpc_poll()` 消费，网络线程不得触碰 UI 对象。
- **不持锁调回调**（v1.3 明文）：任何临界区内不得调用外部回调 / `event_bus_publish` / LVGL API——先取出数据、解锁、再回调（worker 与 event_bus 现有实现即如此，防止回调内再入队导致死锁）。
- **认证路径零同步落盘**（v1.3 明文）：`auth_fsm` 回调与判定路径内禁止直接调 `user_update` / `log_append` 等同步文件 IO（当前 keypad→FSM→backend 全链在主线程做 PBKDF2 + 全量读写盘，见 §10），一律经 worker（`astore_*` / `worker_post`）异步完成。

  ★ **2026-10-08 已落地**：
    - 主线程查用户一律走 `store_cache` 只读快照（`find_by_id` / `find_by_name` / `find_by_face`）；
    - 用户表改动一律经 `astore_auth_side(op, user, detail, cb)` 在 worker 内**整段读改写**，审计走 `astore_append_log`；
    - 动态码通道 `auth_fsm_submit_otp` 下沉 worker（世代号覆盖，不新增 FSM 状态）。
  ⚠ **本条成立的前提**：worker 是**单线程 FIFO**。顺序保证来自它——前一个落盘作业完成后，后一个校验作业（`auth_verify_pin` 读真实文件）才执行，因此「已锁定」不会被异步化撕开窗口。**将来若改成多 worker 线程池，本方案的安全前提即失效，必须重新设计。**

### 3.2 退出与信号（v1.3 新增）

进程必须可优雅退出，防数据半写与线程悬挂：

| 步骤 | 动作 |
|---|---|
| 1 | 注册 `SIGTERM` / `SIGINT` 处理：**只置 `g_quit` 标志**（信号处理函数内不做任何 IO / 分配） |
| 2 | 主循环检测 `g_quit` 跳出，`lv_timer` 停止 |
| 3 | `app_shutdown()`：`hal_face_deinit` → `mqtt_stop` → **`worker_shutdown()`（置退出标志 + `pthread_join`）** → store 缓存脏数据 flush 落盘 → `platform_shutdown()` |
| 4 | `main` 返回，进程退出 |

> 现状缺口（2026-09-08 审计）：`app_shutdown` 缺 worker join 与 `platform_shutdown` 调用，`main` 无信号处理、主循环无退出路径——列为重构项（§10），接口见 §5.7 `worker_shutdown()`。

### 3.3 线程数封顶（v1.3 新增）

**口径（必须先明确，否则数字没有意义）**：本节约束的是**应用自建常驻线程**，不含第三方库内部线程；
第三方线程须在下表**显式登记**，新增时同步本节。

| 类别 | 线程 | PC(SDL) | 板子(FBDEV) | 说明 |
|---|---|---|---|---|
| 应用自建 | 主线程（LVGL） | 1 | 1 | `main.c` |
| 应用自建 | worker | 1 | 1 | `worker.c` |
| 应用自建 | face 线程 | 1 | 1 | `face_thread.c`（步骤 3b 新增） |
| 应用自建 | MQTT 网络线程 | 0 | 0 | 当前用 Paho；R9 自研后为 1 |
| **应用自建小计** | | **3** | **3** | **≤4 ✅（尚余 1 条）** |
| 第三方 | LVGL swdraw 渲染 | 1 | 1 | `render_thread_cb @ lv_draw_sw.c`；`DRAW_UNIT_CNT=1` 时仍存在 |
| 第三方 | Paho MQTTAsync | 2 | 2 | 收发线程 + 回调线程；R9 替换后消失 |
| 第三方 | Mesa / llvmpipe | 17 | **0** | 仅 PC 软件 GL；FBDEV 后端不存在 |
| **进程内合计** | | **23** | **约 6** | |

实测依据（2026-09-10，步骤 3b，QA 独立验证）：`gdb -p <pid> -batch "thread apply all bt"` **逐线程取栈**
判定来源——应用 3 条栈顶分别为 `main`(main.c:58) / `worker`(worker.c:62 cond_wait) / `face`(face_thread.c:127 poll)。

**结论与收敛路径**：
- 应用自建 3 ≤ 4，本节预算成立；3b 只新增 face 1 条，符合设计。
- **但**：§3.1 四角色模型把 MQTT 计为 1 条，而 Paho 实占 2 条；叠加 LVGL swdraw 1 条后进程内为 5~6 条。
  故 **R9（自研单线程 MQTT 客户端替换 Paho）是把进程内线程收敛到四角色模型（4 条）的必要条件**。
- R9 完成后：应用自建 = 主 + worker + MQTT + face = **4**（正好用满预算）；第三方仅余 LVGL swdraw 1 条。
- **新增线程必须先修订本节**，并说明为何不能用「worker 投递」或「合并进既有线程 `poll` 多 fd」收敛。
  单核 A7 上每多一条线程只是多一份上下文切换与同步面。
- ⚠️ **上板评估注意**：FBDEV 后端下 Mesa 的 17 条**不存在**，板子进程内线程数远低于 PC——
  评估板子资源占用时**不要用 PC 的 23 作依据**（板子上约 6 条）。

**实测（2026-09-10 步骤 3b，Ubuntu/Xvfb + SDL）**：应用侧**逻辑线程 = 主线程 + worker + MQTT + face = 4**；步骤 3b 相对 3a 只 **+1**（face），已用「临时屏蔽 face_thread_start」对照实测（无 face=22/20，有 face=23/21，mqtt on/off 各一组，恒定）。两点须说明，均非本工程新增线程：① 现网 MQTT 走 paho `MQTTAsync`，其内部另起 **2** 条 OS 线程（§3.1 原设计为自研单线程 poll 客户端，实现选了 paho），故 OS 层面应用线程为 5；② Xvfb 下 SDL 经 Mesa llvmpipe 软件 GL 渲染，另有约 **18** 条运行时线程（`llvmpipe-*` 等，上板 FBDEV 无此项）。故 `ls /proc/<pid>/task | wc -l` 裸计数在本环境为 **23**，不能等同应用线程预算——预算口径按「本工程自建的常驻线程」计 4。

### 3.4 Sprint3 目标模型（v1.3 修订：合并 face 线程）

~~采集线程 + 识别线程分立~~ **合并为一个 face 线程**：V4L2 取帧（连续流）与 FM225 串口（事件驱动）节拍不同，但均为可 poll 的 fd，单线程 `poll()` 双 fd 收敛——线程总数 5→4，且命中 IO 复用（poll/epoll）考点。

| 线程 | 职责 | 交接方式 |
|---|---|---|
| face 线程 | `poll()` 双 fd：V4L2 取帧 + 格式转换（**只转最新帧**，旧帧丢弃）；FM225 串口协议状态机解析，产出识别结果（含失败原因码） | 识别结果 `event_bus_post(EV_FACE_EVENT)` 交主线程；预览帧写环形/双帧缓冲，满则丢最旧，绝不阻塞采集 |
| 主线程 | LVGL 渲染 + 既有节拍 | 消费者 |

约束：

- 临界区内不做格式转换等重计算。
- 识别结果只能通过 `event_bus_post` 交给主线程，禁止跨线程操作 LVGL 对象。
- 单核上绘制仍为单绘制单元（多线程绘制为负优化）。
- **代价与缓解**：格式转换重时会延迟串口响应——以「只转最新帧」缓解；若将来预览要求高帧率且识别阻塞变长，再拆回两线程（须回改本节）。
- **为什么 poll 不用 epoll**：epoll 的优势在大量连接的 O(1) 就绪通知（服务器场景）；设备端仅 2 个 fd，poll 足够且更可移植——能说清适用边界比硬上 epoll 更显判断力。
- **落地模块/接口（3b）**：线程在 `app/hal/face/face_thread.[ch]`（§5.19）；相机 fd 经 `hal_camera_fd()`（§5.13）借用（fd 仍归 camera 模块）；主线程经 `face_thread_get_preview()` 取最新预览帧；`hal_face_tick` 保留在主线程作后端驱动（理由见 `face_thread.c` 头注释）。

---

## 4. 技术路线与里程碑（演进时间线）

> 过程性叙述已压缩；每个阶段的完整决策与实测数据见 `../../历史存档/bug与优化/Bug台账_全量.md`。

| 阶段 | 目标 | 关键产出 | 状态 |
|---|---|---|---|
| Sprint1 | PC 验证骨架 | lv_port_pc_vscode 模板、core/hal 分层、存储抽象 | ✅ |
| Sprint2 | 上板打通 | fbdev/evdev 移植、交叉构建、开机自启 | ✅ |
| Sprint3 | FM225 视频与多线程 | 人脸预览管线、face 线程合并、4 线程封顶 | ✅ |
| Sprint4 | 可靠性四项 | 日志滚动、掉电安全、崩溃一致性、门禁脚本 | ✅ |
| R9 | 自研 MQTT 客户端 | mqtt_codec/fsm/inflight + TLS + RPC 十指令 | ✅ |
| FR-29 OTA | 断点续传 + HMAC | 双服务器、Range/206、HMAC 强校验、回退链 | ✅ |

## 5. 接口规约

> 格式：签名 → 参数 → 返回值 → 功能 → 调用关系（谁调它 / 它调谁）

### 5.1 应用编排 `app/app.h`

- **参数**：无。
- **返回值**：无。
- **功能**：`app_main` 按依赖顺序初始化存储 → worker → 执行器 → 配置 → 界面 → 状态机 → 远程通道；三个 tick 分别为异步结果泵 / 状态机心跳 / 周期上报。
- **调用关系**：`main.c` 调 `app_main`，并用 LVGL 定时器挂三个 tick；`app_main` 内调 `store_init` → `worker_init` → `hal_actuator_init` → `app_config_init` → UI 初始化 → `auth_fsm_init` → `rpc_init`。

### 5.2 认证状态机 `app/core/auth/auth_fsm.h`

- **参数**：`submit_face(face_id, reason)` 为一次人脸结果（**无分数**，按失败原因分流；`face_reason_t` 定义见 §5.11 `hal_face.h`，core 依赖 hal 为架构允许方向）；`submit_pin`/`submit_otp` 为凭据字符串；`note_unlock(user)` 为成功用户名；`note_failure(detail)` 为失败描述。
- **返回值**：状态查询类返回状态 / 最近失败原因 / 剩余秒数；其余无返回值，结果通过 UI 钩子和事件回调通知。
- **功能**：**按失败原因分流**（成功→开锁；未匹配→计数，连续达 `face_otp_after` 强制转动态码，再达 `max_failed` 锁定；活体失败→拒绝 + 防伪告警并入 FR-10；超时 / 无人脸→不计数）、失败计数与设备级锁定、动态码等待与超时、状态展示时长控制。本模块不 `#include` LVGL，与 UI 通过钩子解耦。
- **调用关系**：
  - 被调：`app_tick_slow` → `auth_fsm_tick`；人脸事件订阅者 → `auth_fsm_submit_face`；PIN 键盘 → `submit_pin`；动态码页与 RPC `submit_otp` → `submit_otp`；RPC `remote_unlock` → `note_unlock`。
  - 它调：`auth_verify_totp` / `auth_verify_pin`（判定），`hal_actuator_pulse`（开锁脉冲），`log_append` 与 `event_bus_publish`（记录与通知），UI 钩子与事件回调。

### 5.3 认证判定 `app/core/auth/auth_verify.h`

- **参数**：`pin` 明文 PIN；`out_user`/`user_cap` 为成功时回填用户名与缓冲容量；`code` 为 6 位动态码。
- **返回值**：见枚举。`AUTH_REPLAY` 表示该码已用；`AUTH_CHANNEL_OFF` 表示通道未启用；`AUTH_EXPIRED` 为临时授权过期或次数耗尽。
- **功能**：PIN / 动态码 / 管理员二次确认三条校验路径的统一入口，内含 ±1 窗口、防重放、失败计数与通道开关判定。
- **调用关系**：UI 与 RPC 只调本接口，不持有判定逻辑；`auth_verify_totp` 内部调 `totp_verify`；管理员二次确认被「改管理员密码」「删除用户」「RPC 敏感指令」调用。

### 5.4 动态码 `app/core/auth/totp.h`

- **参数**：`b32` Base32 密钥；`counter` 时间片序号；`now` 当前 Unix 秒（用 `hal_time()`）；`last_counter` 上次成功使用的时间片（0 = 从未使用）；`used_counter` 成功时回填本次时间片。
- **返回值**：`totp_verify` 返回 `0` 通过、`-1` 码错、`-2` 重放、`-3` 参数或密钥非法；其余函数 `0` 成功。
- **功能**：RFC6238（HMAC-SHA1、30s 步长、6 位），±1 窗口容忍，**严格递增计数器防重放**。只做密码学，不碰用户表、不落盘。
- **调用关系**：`auth_verify` 调 `totp_verify`；时间源用 `hal_time()` 便于切换 RTC；UI 用 `totp_remaining` 画倒计时。

### 5.5 存储抽象 `app/core/store/store.h`

- **`user_face_set(user_id, face_id)`（2026-09-11 UI 现代化 ui3 新增）**：人脸录入/删除完成后把模组分配的模板号写回用户记录的单字段便捷接口，`face_id < 0` 表示清除绑定。实现为「读整表 → 定位该用户 → 写 `face_id` → 整表原子落盘」；当 `face_id >= 0` 时会先把其它用户身上相同的 `face_id` 清成 -1（防御性去重，保证 `user_find_by_face` 的唯一映射）。之所以不直接用 `user_update`：那是整记录覆盖，「查→改→写回」三步在并发写场景有丢失更新风险，这里把读改写收进 store 内部一处。同步落盘、内部有锁，可从 worker 线程调用。
  **不变式（v1.4 补充）**：`face_id < 0` ⟹ `face_enable == false`（无绑定必然不可用）。
  所以本接口在 `face_id >= 0` 时**顺带置 `face_enable = true`**（语义「重新录入即重新授权」）——
  否则被 FR-21 两条防线标失效、或被管理员关过通道的用户，重新录入人脸后仍会被 `auth_fsm` 以
  「人脸通道未启用」**永久拒绝**；在把别的用户身上的同名模板清成 -1 时，**同时把那个用户的
  `face_enable` 也置 false**（否则该用户处于「通道已启用但无绑定」的状态：刷脸会被判「未注册
  人脸」并记失败，界面也会误导管理员）。反向状态（`face_enable=false` 且 `face_id>=0`）是
  **合法**的，表示「有绑定但被停用」，保留。
  **加载边界也要归一化（v1.4 补充，QA 二轮/三轮发现）**：`store.c` 的 `parse_user_obj` 反序列化时，`face_id`
  与 `face_enable` 是**各自独立**从 JSON 读的 —— 必须在读完后再归一化一次（`if (u->face_id < 0) u->face_enable = false;`）。
  **不信任磁盘数据**：该不变式确立之前的旧版本可能已经写出 `face_id=-1 & face_enable=true` 的 users.json，
  而加载后任何 `user_update` 都会把它**原样回写**，让不一致态自我延续；只防「新增」不修「存量」是半个修法。
  （注意区分两种情况：**字段缺失** → 缺省 false 已天然一致；**字段存在且不一致** → 才需要归一化。）
- **参数**：用户结构整体传入/传出；`log_query` 的 `evt_filter` 为 `NULL` 不过滤、`res_filter < 0` 不过滤。
- **返回值**：多数返回 `0` 成功；`user_verify_pin` 返回 `0` 通过 / `1` 错误 / `2` 已锁定 / `-1` 无此用户；`*list` 需 `user_list_free` 释放，`*out` 需 `free`。
- **功能**：业务代码只调本层，不关心落 JSON 还是将来的 SQLite/独立分区。PIN 走 PBKDF2-SHA256 加盐哈希，明文不落盘。
- **调用关系**：上层通过 `async_store` 异步包装调用，避免 PBKDF2 阻塞主线程；策略阈值被 `config.c` 读取生成配置快照。

### 5.6 异步存储 `app/core/support/async_store.h`

- **参数**：回调均为主线程执行；`list` 在回调返回后由框架释放，回调内不得保留其指针。
- **返回值**：无（结果通过回调给出）。
- **功能**：把 PBKDF2 与文件 IO 下沉后台线程，回调回主线程后可安全操作 LVGL。
- **调用关系**：UI 调 `astore_*` → 内部 `worker_post` → 后台执行 `store_*` → `done` 回主线程执行回调。

### 5.7 后台 worker `app/core/support/worker.h`

- **参数**：`arg` 必须堆分配，提交后主线程不得再读写，由 `done` 负责释放（`done` 为 `NULL` 时框架释放）。
- **返回值**：无。
- **功能**：单后台线程 + 结果泵模型；`worker_shutdown()` 置内部退出标志、唤醒 worker 并 `pthread_join`，由退出流程调用（§3.2），保证不丢在途作业。
- **调用关系**：`app_main` 调 `worker_init`；`app_tick_fast` 调 `worker_poll`；`app_shutdown` 调 `worker_shutdown`；`fn` 内**禁止**调用任何 LVGL API，且**不持锁执行**（作业函数在锁外运行）。

### 5.8 事件总线 `app/core/event_bus.h`

- **参数**：`payload` 按主题约定类型（如 `EV_MQTT_STATE` 为 `const bool *`），总线不接管其内存，发布方保证生命周期覆盖本次派发；**结构体 payload 一律 POD（定长数组，禁指针成员）**——`post` 走 `memcpy` 按值拷贝（上限 `PAYLOAD_MAX_BYTES` 128B，`ev_auth_result_t` 116B / `ev_face_event_t` 100B 均含，头文件以 `_Static_assert` 拘束），跨线程投递不悬空。
- **返回值**：`subscribe` 返回 `SAFE_OK` / `SAFE_ERR_NOMEM` / `SAFE_ERR_PARAM`；`post` 返回 `SAFE_OK` 或错误码。
- **功能**：替代散落各模块的回调字段；主线程 `publish` 同步派发，其它线程必须 `post`（入队，主线程 `pump` 派发）。接线（v1.3 / 步骤 3a 落地，3b 调整）：`hal_face_emit` → `post(EV_FACE_EVENT)`（3b 起改用 `post`——脸结果可能来自 face 线程，主线程调用亦安全、仅延迟一拍）；`auth_fsm_init` 订阅 `EV_FACE_EVENT`；`app.c on_auth_event` → `publish(EV_AUTH_RESULT)`（主线程同步）。
- **调用关系**：状态变化、主题切换、MQTT 连接变化等统一经此广播；`app_tick_fast` 调 `event_bus_pump`。

### 5.9 配置 `app/core/config.h`

- **参数**：无（从环境变量 / 存储策略 / 编译默认三处聚合）。
- **返回值**：`app_config_init` 返回 `safe_err_t`；`app_config()` 返回内部静态快照指针（未初始化时返回默认值快照）。
- **功能**：只读配置快照。来源优先级：**环境变量 > 存储层策略 > 编译期默认值**（如 `SAFE_MQTT_HOST` / `SAFE_MQTT_PORT` / `SAFE_MQTT_TLS` / `SAFE_TLS_CA` / `SAFE_TLS_CERT` / `SAFE_TLS_KEY` 可覆盖）。
- **调用关系**：须在 `store_init()` 之后调用；策略变更后调 `app_config_reload_policy()`；`app_main` 读取 `mqtt_host/port` 传给 `rpc_init`。
- **校验**：`app_config_init()` 末尾调用 `app_config_validate()`（见 §5.24），
  FATAL 拒绝启动、WARN 钳制后继续。

### 5.10 远程通道 `app/core/remote/`

- **参数**：`host` 为 broker 地址字符串、`port` 端口；`mqtt_take` 需提供主题与负载缓冲及其容量；`rpc_take_local_otp` 回填待处理的本地动态码请求 ID。
- **返回值**：`mqtt_start` / `mqtt_publish` 返回 `0` 成功（断线时 `publish` 返回 `-1`）；`mqtt_take` 返回 `1` 表示取到一条；`rpc_take_local_otp` 返回是否有待处理请求。
- **功能**：`mqtt_client` 为**自研精简 MQTT 3.1.1 客户端**——socket 非阻塞 + poll 驱动；CONNECT/CONNACK、PUBLISH/PUBACK（QoS1 超时重发）、SUBSCRIBE/SUBACK、PINGREQ/PINGRESP 状态机；断线指数退避重连；**LWT 遗嘱**（异常掉线时 broker 代发离线状态，配合 R-1 在线状态）；消息先入线程安全队列。传输层统一经 `tls_stream` 可插拔加密层（见 §7.5），**加密与否对客户端逻辑零感知**。`rpc` 做指令解析、权限门控（req_id 去重 + 序号窗口防重放）、回执。
- **调用关系**：`app_main` → `rpc_init(cfg->mqtt_host, cfg->mqtt_port)` → `mqtt_start`（回调传 `NULL`，消息走内部队列）；`app_tick_fast` → `rpc_poll` → `mqtt_take`；回执与事件 → `mqtt_publish("safe/log", ...)`；`app_tick_periodic` → `rpc_publish_status_now` → `mqtt_publish("safe/status", ...)`。

#### 5.10.1 R9 自研 MQTT 客户端 —— 模块分解（v1.5 新增）

**设计主线：把「协议逻辑」与「IO / 线程」彻底切开。** 纯逻辑层不碰 socket、不碰线程、不自己取时间，
因此重传时序、退避曲线、keepalive、半包/粘包全部可以在 PC 上做**确定性单测**（喂字节 + 喂时间戳 → 断言输出）。
这条切分是本设计最重要的决定：否则「状态机单独出单元测试」只能靠真 broker 碰运气。

**范围界定**：自研的是**客户端**（client）。broker 继续用板子上已有的 mosquitto
（`/etc/init.d/S50mosquitto`）—— 自研客户端是硬约束驱动（ARM 无交叉编译好的 `libpaho-mqtt3a`，
构建时探测失败即 OFF → 编入 `mqtt_stub.c` → 设备上「MQTT 断线」为永久状态）；
自研 broker 无真实需求，且订阅树/会话持久化属服务端方向，与设备端岗位目标错位。

| 文件 | 职责 | 层次 |
|---|---|---|
| `mqtt_codec.[ch]` | MQTT 3.1.1 报文编解码：变长剩余长度（1~4 字节，防第 4 字节仍带续位的畸形输入）、CONNECT / PUBLISH / PUBACK / SUBSCRIBE / PINGREQ / DISCONNECT 组包，CONNACK / PUBLISH / PUBACK / SUBACK / PINGRESP / UNSUBACK 解析。**纯函数：不 malloc、不做 IO、不取时间、不打印**；非法输入（NULL / 超长 / 截断 / 超 268435455）返回明确错误码 | 纯逻辑 |
| `mqtt_inflight.[ch]` | 未确认报文队列（in-flight）：packet_id 分配与 1~65535 回绕、入队 / 出队 / 按 id 查找、超时扫描、DUP 位置位、重传次数与队列满策略。**存「已组好的字节」而非上层指针** —— 上层 `rpc.c` 会在 publish 后立刻 `free()` 掉 JSON，存指针必悬垂 | 纯逻辑 |
| `mqtt_fsm.[ch]` | 状态迁移 + 收包分发 + 定时器（keepalive / PING 超时 / 重传 / 指数退避含抖动）。**不建 socket、不起线程、不调 `hal_time_ms()`** —— 时间由调用方按参数注入 | 纯逻辑 |
| `tls_stream.[ch]` | 可插拔传输层（§7.5 已定稿的 4 函数签名）：后端 A 恒等（默认，直接透传 socket）；后端 B mbedTLS 用 `#if SAFE_FEATURE_TLS` 隔离 | 传输抽象 |
| `mqtt_client.c` | **IO 与线程**：单线程 `poll()` 循环、非阻塞 connect、self-pipe 唤醒、入队消息队列、对外 API 实现 | IO / 线程 |
| `mqtt_stub.c` | `SAFE_FEATURE_MQTT=OFF`（或板子无网）时的同一套 `mqtt_client.h` 的另一实现，二选一由 CMake 决定 | fallback |

**接口纪律**：§5.10 已定的对外签名**保持不变**（`rpc.c` / `ui.c` / `app.c` 零改动），
仅新增 `mqtt_set_will()` / `mqtt_state_str()` / `mqtt_stats()` / `mqtt_queued()`。

**分层验证策略**：T01~T03（编解码 / 队列 / 状态机）为纯逻辑，PC 单测即可全绿；
T04 接入后额外用 VM 上已装的 mosquitto 做真 broker 端到端（订阅 `safe/#`、杀 broker 验重连、
`kill -9` 验 LWT 广播、与 `mosquitto_pub/sub` 对拍）。

**下行背压的定性（重要，防止误读）**：QoS1 下行采用「入队成功才发 PUBACK，队列满则不 ACK 让 broker 重投」，
但这是**缓解**而非修复 —— 它只降低主线程被压的频率，不消除「主线程同步跑重活」的根因，
故 **QA-20（rpc dispatch 下沉 worker）与 QA-21（rpc_poll 节流）是 T04 的前置依赖，不得因有背压而降级**。
另一条实现红线：**背压绝不能靠「停止读 socket」实现** —— 那会关死 TCP 窗口 → PINGRESP 读不出来 →
keepalive 超时 → 断连 → 会话丢失 + 重连风暴，背压的收益被它自己制造的重连抵消。

**明确不实现的部分（取舍记录）**：QoS2（仅解析识别报文类型，不实现 PUBREC / PUBREL / PUBCOMP 状态机）、
MQTT 5.0（用 3.1.1）、双向 TLS 的 PKI 配发体系（只做可插拔传输层与单向校验，见 §7.5）、broker 侧任何逻辑。

**行为保证边界（不做过度承诺）**：下行 at-least-once 到「入队」为止，重启会丢在途报文；
上行事件掉电即丢，靠 5s 周期状态快照补齐 —— 安全事件的权威记录是本地 `safe.log`，不是 MQTT 通道。

### 5.11 人脸服务 `app/hal/hal_face.h`

- **参数**：`backend_name` 为 `"fake"` / `"fm225"` / `"none"`，传 `NULL` 时用**构建期默认名的单一来源**（`app_config()->face_backend`，它已合并环境变量与编译期默认），**不得在查找表里默认取首项**——否则 `SAFE_FACE_BACKEND=none` 的构建会静默启用人脸，属安全相关的反面默认（D2）。
- **`tick(now_ms)` 接口约定（v1.4 钉死）**：`now_ms` 必须与 `hal_time_ms()` **同源**（单调毫秒）。后端内部一律用 `hal_time_ms()` 记时刻，与传入的 `now_ms` 相减才是真实等待时长；跨时钟基（如主循环自增计数 vs 绝对毫秒）做无符号相减会回绕成巨值 → 超时判定恒真 → 无退避重发刷屏（D1）。**后端对 `now_ms` 只许做差值运算**。
- **返回值**：`safe_err_t`；不支持的操作返回 `SAFE_ERR_UNSUP`。
- **功能**：业务层唯一可见的人脸接口，事件驱动（不轮询硬件），后端经函数表替换。业务层只认 `{face_id, reason}` 数据接口约定（**无分数**）；多方向交互录入的实时引导与已录方向进度由本层事件驱动（FR-19）。
- **调用关系**：`app_main` → `hal_face_init`（后端选择：环境变量 `SAFE_FACE_BACKEND` → 参数 → 构建期默认）；`app_tick_fast` → `hal_face_tick`；后端事件 → `hal_face_emit` → `event_bus_publish(EV_FACE_EVENT)`（ev_face_event_t POD payload）→ 订阅者 auth_fsm 的 `on_face_event` → `handle_face_result`；UI 与 RPC `inject_face` → `hal_face_inject`（仅 fake 后端可用）。
- **并发（步骤 3c 补）**：`hal_face_emit` 与 `hal_face_last_result` / `hal_face_poll_compat` 读写 `s_last` / `s_seq` / `s_has_last` **须持同一把内部互斥锁**——emit 可能来自 face 线程（fm225 后端在 face 线程解析出识别结果），last_result 在主线程被 UI/RPC 调用，二者并发。锁只覆盖字段读写（不含 `event_bus_post`，遵守 §3.1「不持锁调回调」）；配套并发用例见 tests/test_event_bus.c（face 线程高频 emit + 主线程 last_result 竞争）。

### 5.12 执行器 `app/hal/hal_actuator.h`

- **参数**：`ms` 为期望高电平时长，**超过 500ms 由本层强制截断**。
- **返回值**：`safe_err_t`；`state` 返回当前是否高电平。
- **功能**：开锁脉冲输出（FR 执行器）。当前为模拟后端，Sprint3 后接 GPIO。
- **调用关系**：`auth_fsm_note_unlock` → `hal_actuator_pulse`；UI 状态灯读 `hal_actuator_state`。

### 5.13 相机 `app/hal/hal_camera.h`

- **参数**：`start(w,h)` 为期望分辨率，后端可协商；`frame` 返回 RGB565 缓冲指针与帧信息，缓冲归后端所有。
- **返回值**：无新帧时返回 `SAFE_ERR_BUSY`；成功返回 `SAFE_OK`。
- **功能**：视频预览取帧（FR-16）。Sprint3 步骤 2 已接 V4L2 后端；步骤 3b 新增 `hal_camera_fd()`——把采集 fd 暴露给 face 线程用于 `poll()` 复用（fd 仍归 camera 模块所有，线程只借用，不负责开关）。
- **设备节点扫描（v1.4 新增，板上实测）**：`SAFE_CAMERA_DEV` 显式指定优先；否则扫 `/dev/video0..15`，判定用「`capabilities & V4L2_CAP_DEVICE_CAPS` 时看 `device_caps`」的 V4L2 约定，取第一个同时具备 `VIDEO_CAPTURE` 与 `VIDEO_STREAMING` 的节点。**板子上 `video0` 常常不是摄像头**（i.MX6ULL 的 `video0` 是 PxP M2M 节点，只有 `VIDEO_OUTPUT`；USB 摄像头落在 `video1`），写死节点号必然踩坑。
- **格式锁定 `MJPG`（v1.6 变更，2026-10-14）**：~~优先 `YUYV`、协商失败降级 `MJPG`~~ → **直接请求 `MJPG`** + `stb_image` 软解。
  变更依据 = `tools/cam_probe.c` 实测（VM 与板上同型设备，Card `Fuge_UVC_Interface`，Serial `2023101000`）：`VIDIOC_ENUM_FMT` **只返回 MJPG 一种格式**，原两段式协商中 YUYV 分支**永远走不到**——它是硬件不确定性留下的疤痕，不是兼容能力。
  本次删除：`build_tables()` + 5 张 YUV 查表、`yuyv_row_to_565()`、`v4l2_negotiate_mjpg()`、`s_is_mjpg` 与 `v4l2_frame()` 的 if/else 双分支、`v4l2_start()` 的两段式协商（合计约 120 行）。**删除明细与「如何恢复 YUYV」写在 `backend_v4l2.c` 文件末的「删除记录」块**，恢复成本 = 改一个 pixelformat 常量 + 从 git 历史取回两段代码。
  实测数据（cam_probe，2026-10-14）：MJPG 320×240 → 实测 17.8 fps、帧均 20732 B、带宽约 360 KB/s；480×320 → 12.4 fps；驱动对 30fps 请求一律收敛到 **15.000 fps**（离散单值 0.067s），故 `PREVIEW_MS = 50ms`（20fps 拉帧）有余量。
  **保留项及理由**（同为疤痕但有真实需求，删除会引入回归，逐条见 `backend_v4l2.c` 删除记录）：多节点扫描（实测 video1 是同设备的 Metadata Capture 节点，无 `VIDEO_CAPTURE`）、STREAMOFF 后「快速恢复 / 完整重开」两条路径（这颗非标 UVC `ffff:ffff` 的 QBUF 静默 EINVAL）、MJPG 坏帧丢弃不停流（USB 抖动出截断帧）、S_FMT 后校验驱动是否照做（UVC 驱动会静默改写 pixelformat）。
  实现约束不变：软解必须放**独立翻译单元**（`stb_image_impl.c`，以 `-w` 编入，见 §8），且必须定义 `STBI_NO_HDR` / `STBI_NO_LINEAR`——HDR 路径引用 libm `pow`，会让所有链 `safe_thirdparty` 的单测链接失败。**只解最新帧、坏帧丢弃不停流**。
- **硬件能力探测工具（v1.6 新增）**：`tools/cam_probe.c`（自研，`cc -O2 -o cam_probe tools/cam_probe.c`，可交叉编译上板）。输出 `QUERYCAP` 能力位逐位解释 + `ENUM_FMT` / `ENUM_FRAMESIZES` / `ENUM_FRAMEINTERVALS` 全量枚举 + 指定格式的实测帧率与帧字节。**纪律：新增/更换摄像头后先跑它，把结论回写本规约，再决定代码里写死什么**；不要再用「协商失败再降级」的方式替代码猜硬件。`v4l2-ctl --list-formats-ext` 可作交叉对照，但板子上没有该工具。
- **冷启动延迟重扫（v1.4 目标项 T4，未实现）**：UVC 枚举完成晚于应用启动（板上实测开机 **7.43s**，晚于自启脚本），启动瞬间 `/dev/videoN` 不存在会让相机**永久降级 null**，须人工重启才有画面。修法=**应用层延迟重扫**：挂到主线程已有定时器（**不新增线程**），启动后窗口内每 2s 重扫一次，成功即平滑切换并停止重扫，始终无摄像头时不改变现有降级行为。验收：真实 reboot 两次，不人工干预自动出画面。
- **调用关系**：face 线程 `poll(hal_camera_fd())` → `hal_camera_frame()`（后端内部 DQBUF 只转最新帧）→ 拷进双帧缓冲 → 主线程 `page_face` 渲染；**必须** `hal_camera_release_frame()`，否则后端停更。

### 5.14 时间源 `app/hal/hal_time.h`

- **参数/返回值**：Unix 秒 / 单调毫秒 / 校时结果 / 当前时间源。
- **功能**：业务层一律走本接口，不直接取系统时间，便于切换 RTC。
- **调用关系**：`totp_verify` 用 `hal_time()` 取当前时间；日志时间戳与状态上报用之；`sync_time` 指令 → `hal_time_set`。

**后端与选择（2026-09-12 新增：DS3231 到货即切，业务代码零改动）**

| 后端 | 实现 | `hal_time_source()` |
|---|---|---|
| 系统时间 | `app/hal/time/backend_sys.c`（`time(NULL)` / `settimeofday`） | `TIME_SRC_SYS` |
| 外部 RTC | `app/hal/time/backend_rtc.c`（Linux RTC 子系统 `ioctl(RTC_RD_TIME)` / `ioctl(RTC_SET_TIME)`） | `TIME_SRC_RTC` |

> **2026-10-10 生效状态**：板上已装 RTC 电池，`/dev/rtc0`（片上 SNVS）断电保持实测成立，已在板端启动脚本启用 `SAFE_TIME_BACKEND=rtc` / `SAFE_RTC_DEV=/dev/rtc0`。原「等 DS3231 到货再接（默认 `/dev/rtc1`）」的前提已消失，但**代码默认节点保持 `/dev/rtc1` 不变**，由环境变量显式指定 —— 理由：改默认值会静默改变其它未装电池设备的行为（与 OTA D35 同源教训）。
> 实测补记：`/dev/rtcN` 为**独占设备**，app 持有 fd 期间 `hwclock` 打开报 `Device or resource busy`，故后端采用常驻 fd 而非每次读写开关。

- 内部头文件 `app/hal/time/time_backend.h`（**业务层不包含**）新增：
  
- **调用顺序**：`platform_bootstrap(argc, argv)` → `lv_init()` → `platform_init_io()`。
- **功能**：把 PC 窗口与板子帧缓冲的差异收敛在此；其余层不出现平台判断，换平台只换 `platform/*.c` 的编译选择（由 defconfig 决定）。

### 5.16 已删除：管理密码模块 `credentials.c/h`

**处置（2026-08-31 定）**：删除 `app/core/store/credentials.c` 与 `.h`，并从 `app/core/CMakeLists.txt` 移除编译条目（`store/credentials.c`）。

删除依据：

1. **死代码**：全工程零调用（已核实），却被编译进 `safe_core`。所有验证实际走 `astore_verify_admin` / `auth_verify_pin` → store 的用户 PIN 体系。
2. **安全反模式**：以 `crypto_encrypt` **可逆加密**存储密码，设备密钥一旦泄露等同于明文泄露，弱于 store 的 PBKDF2-SHA256 加盐哈希。
3. **语义冗余**：「设备级开锁密码」是单密码时代遗留，多用户模型下已被 admin 用户 PIN 取代。

该模块中唯一有价值的概念是**虚位密码**（真实密码 6 位 / 虚位输入上限 20 位），已作为 FR-18 转正并整合进统一 PIN 体系，见下节。

### 5.17 虚位密码实现方案（FR-18）

虚位匹配在 PIN 校验层实现，对调用方透明：

实现要点：

- **滑动窗口**：对输入串的每个起始位置取 `pin_len` 长度子串做定值比对。输入上限 20 位、PIN 4–8 位，最多 17 次比对，开销可忽略。
- **不解密、不反推**：虚位是对**输入**做切分后逐段走 PBKDF2 校验，不是把存储的哈希还原成明文——存储侧仍是 PBKDF2 加盐哈希，**安全性不变**。
- **适用边界**：开锁 PIN 走 `exact=false`；管理员二次确认与动态码走 `exact=true`（依据spec 5.5）。
- **开关**：由策略项 `virtual_pin_enable` 控制，默认开启，纳入 `safe_policy_t` 与配置快照。

> 安全权衡：虚位会削弱暴力破解难度（一次 20 位输入相当于同时试多个候选）。对冲手段是 FR-4 的失败锁定，以及禁止在管理员二次确认中使用虚位。这是该特性的固有代价，须在设计与面试表述中明确承认，而非回避。

### 5.18 worker 与 event_bus 职责边界（v1.3 新增）

两者底层机制同源（非主线程产出 → 线程安全队列 → 主线程派发），但接口约定不同、**不得互相替代**：

| | worker（§5.7） | event_bus（§5.8） |
|---|---|---|
| 模型 | 请求-响应：1 个作业 → 1 个 `done` 回调 | 广播：1 个事件 → N 个订阅者 |
| 携带 | 函数指针 + 堆参数（arg 生命周期有约） | POD 定长 payload（按值拷贝） |
| 解决 | **计算下沉**：PBKDF2 / 文件 IO 等阻塞任务 | **状态广播**：模块间解耦通知 |
| 典型 | 用户增删改、策略落盘、网络凭据读写 | 认证状态/结果、人脸事件、MQTT 状态、主题切换 |

使用纪律：

- **不要**用 event_bus 替代 worker 的 `done` 回调——会丢失按作业续体的类型与 arg 生命周期管理；
- **不要**在 worker 的 `fn` 里直接发业务事件替代返回值——结果统一经 `done` 回主线程后，再由主线程决定是否 `publish`；
- 全工程通知/派发机制**只保留这两套**，禁止模块再自建订阅数组或回调链（face_service 自有订阅数组与 `auth_ui_hook` 按接线计划拆除，见 §5.8）。

### 5.19 face 线程 `app/hal/face/face_thread.h`（v1.3 / 步骤 3b 新增）

- **参数**：`dst` 容量须 ≥ `FACE_THREAD_PREVIEW_W * FACE_THREAD_PREVIEW_H * 2` 字节（RGB565）。
- **返回值**：`face_thread_start` 返回 `safe_err_t`；`get_preview` 有比上次更新的帧时拷贝并返回 `true`，否则 `false`（不阻塞）。
- **功能**：单线程 `poll()` 复用 V4L2 video fd 与 FM225 UART fd（§3.4，IO 复用）。相机可读 → 取帧并**只转最新帧** → 写双帧缓冲（新帧覆盖旧帧、满则丢最旧、绝不阻塞采集）；UART 可读 → 读字节喂协议状态机（3c）。产出预览帧供主线程取用，识别结果走 `event_bus_post(EV_FACE_EVENT)`（§5.8）。全程不碰 LVGL。
- **退出**：按 §3.2 / b5 顺序——`request_stop()`（置退出标志 + `STREAMOFF` + 静默在途采集）→ `hal_camera_deinit()`（close fd）→ `face_thread_join()`。线程内 `io` 锁保证关 fd 前无在途采集读到 mmap 缓冲。
- **调用关系**：`app_main` → `face_thread_start`；`app_shutdown` → `request_stop`/`deinit`/`join`；`page_face`（主线程）→ `face_thread_get_preview`。线程计入 §3.3 封顶（第 4 条）。
- **UART fd 接线（步骤 3c 落地）**：`hal_face_init("fm225")` → 后端 `init` 打开串口（`SAFE_FACE_DEV`，默认 `/tmp/fm225_host`，真机 `/dev/ttyUSB0`）并 `termios` 配 115200 8N1 → `hal_face_start` → 后端 `start` 经 `fm225_uart_fd()` 把 fd 交给 `face_thread_set_uart_fd()`（**start 前调用**，face 线程尚未起，无竞争）。fd 归 fm225 后端所有，face 线程只借用读；`app_shutdown` 中 `hal_face_deinit`（后端 close fd）发生在 `face_thread_join` **之后**，保证线程先停再关 fd。UART 可读 → 读字节 → `fm225_proto_feed()`（§5.20）→ 解析出识别结果 → `hal_face_emit`（§5.11 加锁）→ `event_bus_post` 交主线程。

### 5.20 FM225 协议解析器 `app/hal/face/fm225_proto.h`（步骤 3c 新增）

- **设计**：纯状态机——`feed(ctx, buf, n)` 不碰 fd / 串口 / 全局，输入字节流输出帧事件，单测可脱离串口运行（c1）。ctx 由调用方分配（face 线程一个静态 ctx 即可），解析器内部零动态分配，帧缓冲定长（`FM225_MAX_DATA 128`，超长帧按坏帧丢弃重同步）。
- **状态机**：`WAIT_SYNC0 → WAIT_SYNC1 → WAIT_MSGID → WAIT_SIZE_H → WAIT_SIZE_L → WAIT_DATA → WAIT_XOR`。逐字节推进；帧头错位/坏校验时**丢弃已累计字节、从缓冲里重新搜 0xEF 0xAA 重同步**（粘包处理：一次 feed 产出多帧，回调可能连续多次触发）。
- **超时**：帧内任意两字节间隔 > `FM225_INTER_BYTE_TIMEOUT_MS`（默认 200ms，115200 波特率下一字节约 87µs，200ms 已是 2000+ 字节余量）即作废当前半帧回 WAIT_SYNC0——`proto_tick(now_ms)` 由 backend tick（主线程）驱动；feed 时也用调用方传入时间无（face 线程无时钟参数，feed 不含时间，超时判定统一在 tick）。
- **调用关系**：face 线程 `face_uart_drain` → `fm225_proto_feed`；backend_fm225 注册帧回调：REPLY(VERIFY) → `hal_face_emit(FACE_EV_DETECT)`（按 MR_* 码映射 face_reason_t，见下表）；REPLY(ENROLL) → `FACE_EV_ENROLL_DONE`；REPLY(DELUSER) → `FACE_EV_DELETE_DONE`；NOTE(NID_READY) → 心跳（刷新在线时间戳）；其余帧忽略。
- **MR_* → face_reason_t 映射**（手册 REPLY result 码 → 业务原因码）：`MR_SUCCESS(0)` → `FACE_RES_OK`；`MR_FAILED4_LIVENESSCHECK(12)` → `FACE_RES_LIVENESS_FAIL`；`MR_FAILED4_TIMEOUT(13)` → `FACE_RES_TIMEOUT`；verify 的未匹配（MR_FAILED4_UNKNOWNUSER=8 或无匹配用户）→ `FACE_RES_NO_MATCH`；其余错误 → `FACE_RES_ERROR`。
- **单测**：`tests/test_fm225_proto.c` 覆盖手册示例帧（`EF AA 00 00 05 13 00 00 03 1F 0A`）、半包（逐字节喂）、粘包（多帧一次喂）、坏 XOR（重同步后后续帧仍可解）、超时（tick 推进作废半帧）、NOTE READY 帧。

**H>>M 命令字与应答（v1.4 补全，依据手册 V1.7 §六）**：

| 命令 | 字 | 载荷 | 应答 | 超时档 |
|---|---|---|---|---|
| RESET | 0x10 | 无 | REPLY(0x10) | 即时 800ms |
| GET_STATUS | 0x11 | 无 | REPLY(0x11) + 业务数据（模板计数等） | 即时 800ms |
| VERIFY | 0x12 | `pd_rightaway(1B) + timeout(1B)` | **会话**：过程回 NOTE(FACE_STATE)，结束回 REPLY 带 `user_id + user_name[32] + admin + unlockStatus` | **会话档** timeout+2s |
| ENROLL | 0x13 | `admin(1B) + user_name[32] + face_dir(1B) + timeout(1B)` | **会话**：结束回 REPLY 带 `user_id` | **会话档** timeout+2s |
| DELETE_USER / DELETE_ALL | 0x20 / 0x21 | `user_id_heb + user_id_leb` / 无 | REPLY | 即时 800ms |
| FACE RESET | 0x23 | 无 | 清除**录入**状态 | 即时 800ms |

> 术语纪律：**0x10 RESET 与 0x23 FACE RESET 不是一回事**（后者的语义是"清除录入状态"），代码注释不得混用（曾出现注释把 0x10 称作 FACE RESET）。

- **超时分型（D17，真机实测确立）**：`pd_rightaway=0`（解锁成功不断电，电源由应用掌控）；**会话型命令的 pending 超时必须 ≥ 模组 timeout 参数 + 余量**，否则真模组永远被判"无应答"——模拟器秒回应答会掩盖这个语义差异，**只有真模组能暴露**。配套：重发上限 3 次 → 报 `FACE_EV_ERROR` 放弃；轮间再开退避 2s；重发日志**只在"进入重发"这一次状态变化时打一条**（D1③）。
- **应答解析（v1.4 目标项 N1）**：VERIFY 成功应答的 `user_name[32]` 必须解析并向上传递——它是 FR-21 第 1 条防线「验证成功后核对模组返回用户名」的**唯一数据源**（当前只取了 uid 两字节，该防线实际无法实现）。
- **启动对账（v1.4 目标项 N2 → FR-21 防线 3）**：手册提供 `MID_GET_ALL_USERID(0x24)`（取已注册用户数量与 ID 列表）与 `GET USER INFO(0x22)`（按 ID 取详情），用于「模组用户清单 ↔ 本地凭据」对账；孤儿凭据（本地有、模组无）标失效且不用于放行。亦可复用为 FR-23「启动自检」通道。
- **原因码不得坍缩（v1.4 目标项 N3）**：ENROLL / DELETE 的 `MR_*` 必须向上传递，至少能区分 `FACEENROLLED(10)` / `MAXUSER(9)` / `INVALIDPARAM(6)` / `TIMEOUT(13)`——否则 UI 只能报"失败"，且 FR-22「同一张人脸只能绑定一个用户」无从判定。

- **对账清单解析 `fm225_parse_userid_list()`（v1.4 新增，纯函数）**：`GET_ALL_USERID(0x24)` 应答的
  业务 Data 布局是 `user_counts(1B) + users_id[N×2]`（每个 ID 高字节在前，手册 §MID_GET_ALL_USERID）。
  **入参必须是「已剥掉 REPLY 的 mid/result 前缀」的那一段**（即 `fm225_frame_t.data` / `data_len`）——
  把前缀也算进去就会整体错位 2 字节。本工程曾因此把 `user_counts` 读成 `data[2]`：**空模组（载荷全 0）
  恰好掩盖了它**（读错的也是 0），而真机一旦有模板，就会漏掉第一个 uid、把合法凭据误判成孤儿。
  故抽成纯函数并**单测固化边界**：真机形状（201B / counts=2 / uid={1,300}）、空清单、声明量>实际时截断、
  输出缓冲上限、`data=NULL` / `data_len<1`、奇数尾字节（半个 uid 自然忽略）。

### 5.21 网络 `app/hal/hal_net.h`（v1.4 新增）

- **后端选择**：`SAFE_NET_BACKEND` = `iw`（默认，`popen + iw dev <if> scan` 解析）/ `mock` / `netlink`。
- **mock 必须显式 opt-in**，且**界面上要标明是示例数据**——历史事故（D10）：硬编码的假 AP 列表被误判成"扫描到了真实 AP"，违反"UI 只显示真实数据"的项目纪律。**"界面上出现恰好等于源码字面量的取值"是第一反查信号。**
- **不新增线程**（§3.3 封顶）：扫描是阻塞操作，必须经 worker 下沉（§5.7），回调回主线程后再刷 UI。
- **权限**：走 cfg80211/nl80211 的路径需要 `CAP_NET_ADMIN`(+`CAP_NET_RAW`)。PC 验证两条路：`mac80211_hwsim` 造真实 `wlan0`（走真实内核路径而非 mock 数据），或对二进制 `setcap cap_net_admin,cap_net_raw+eip`（**每次重链接后失效，须重执行**）。板级只能写"Buildroot defconfig 已声明含 `iw`，运行时未验证"——**不要把配置声明当作已验证事实**。
- **netlink 第二后端**（同接口的另一个实现，做透档）：价值不在功能而在"同一接口约定两个可互换实现"的 A/B 证据，是分层抽象最有力的展示（见 §9）。

### 5.22 UI 层约定（v1.4 新增）

| 项 | 接口约定 |
|---|---|
| 图标 | **图标字体**（40 码位 × 4 档字号 16/20/24/32，编译进固件——板子无网络、图标不依赖 FreeType），统一经 `icon_label()` / `icon_label_colored()` 创建；**禁止 PNG 位图与 emoji** |
| 导航 | 左侧 rail 宽 104px，7 个一级入口（各 80×64），激活项带 accent 条；**rail 即导航**，页面内不再放"返回"按钮 |
| 过渡 | **页面根节点**做 `translate_x ±46px + opacity` 插值（入 200ms / 出 160ms，常量集中在 `ui_anim.h`）。**有意偏离 `lv_screen_load_anim`**：后者交换的是整屏对象，会把常驻 shell（顶栏 + rail）一起拆掉重建，与"只动内容区"的原意相反；偏离本身是设计裁定，已与需求侧对齐 |
| 主题 | **五套**（Graphite 深+黄铜 / Moonlight 暖光 / Pine 青绿深 / Azure 蓝白 / 浅蓝，默认 **浅蓝**）；默认值**单源** `DEFAULT_THEME_IDX`（历史事故：静态初值与 `theme_init()` 各写一个默认值，读者无从判断哪个生效，与日志上限 500/5000 同型的"双默认值"缺陷）；颜色**只走 `theme_color(TH_*)` token，禁硬编码**（验收方式=源码 grep 颜色字面量 0 命中，并由第二人复跑） |
| 横向状态刷新 | 主题切换等全局状态变化经 `theme_register_change_cb()` **统一刷新**，不允许各页面各记一份（否则从调试钩子等旁路切换主题时会与实际状态错位） |
| 真实数据纪律 | 界面不得出现占位符或看起来合理的编造值；无数据时显示"未接入/未知"，不用 0 或示例值冒充 |
| A7 成本 | 阴影/模糊在小核上昂贵 → 卡片层次用 panel 底色 + 1px 描边表达，不用投影 |

### 5.23 日志上限与滚动语义（v1.4 新增）

- **上限唯一真源**：`APP_CFG_LOG_MAX_DEFAULT`（`config.h`），运行期可用 `SAFE_LOG_MAX` 覆盖；`store.c` **不得再自持一份编译期上限**。历史事故（D6）：一处写 5000、另一处实际生效 500，同一语义两个默认值。
- **滚动语义**：超过上限时"保留**最近 N 条**"，且必须**恰好 N 条**——截断后不得残留空行、不得只剩 N-1 条（差一错误由单测暴露过）。
- **开销目标（D7，未完成）**：当前 `log_append` 每次追加都要 `fgetc` 全量遍历计数（O(文件)，且**就在认证路径上**）；文件饱和后每次追加还会触发 tmp→rename 全量重写（实测 cap=500、追加 158 次 → 259 次 rename / 10.04MB 写，放大约 500×）。目标：①计数改**内存维护**（init 扫一次 + 增量），消除每次追加的全量读；②引入迟滞 `lines > cap + SLACK` 才滚动，把重写摊还到 SLACK 次（摊还 O(1)/次）。**在该优化落地前不得放大 cap**（500→5000 会让单次重写 38.5KB→385KB、洪峰 6MB→60MB）。
- 记一条与规约无关但常被误判的事实：**日志文件路径本身没有 fsync**（fsync 只在用户/策略的原子替换写路径上），因此刷屏的代价是页缓存回写与 rename 抖动 + CPU，**不是**同步 flash 磨损。
- **语义**：日志条数是"记录条数"，不等于"认证尝试次数"（一次活体失败会同时落 `ALARM` 与 `DENY` 两条，语义与读者不同，**保留双记**）；因此 UI 用"今日记录"而非"今日尝试"。日志类型字符串的**大小写在读写两侧必须完全一致**（大写 `UNLOCK` 曾与查询侧小写 `unlock` 失配，导致"最后开启"恒为空）。

---

### 5.24 配置校验 `app/core/config_validate.h`（v1.8 新增）

- **接口**：`app_config_validate(cfg, report)`（纯函数：不读环境变量、不分配堆内存、不改入参）、
  `app_config_report(report)`、`app_config_clamp(cfg)`、`app_config_strict()`。
- **分级**：
  - FATAL 不可降级（`data_dir` 不存在/不可写）→ 即使非严格模式也拒绝启动；
  - FATAL 可降级（`mqtt_host/port` 非法、要求 TLS 却缺 CA/证书）→ 严格模式拒绝启动，
    非严格模式**关闭远程通道**后继续（绝不退化成明文）；
  - WARN（阈值越界、日志条数越界、后端名写错）→ 钳制到合法范围并打印，继续启动。
- **调用关系**：`app_config_init()` 末尾；返回 `SAFE_ERR_PARAM` → `app_main` 返回 2 →
  `main` 停狗（magic close）后退出 → supervisor 限速重启直至安全态。
- **测试**：`tests/test_config_validate.c`（范围 / 路径 / 组合约束 / 分级 / 钳制幂等）。

---

## 6. 错误码体系

### 6.1 通用 `safe_err_t`（`core/err.h`）

| 值 | 宏 | 含义 |
|---|---|---|
| 0 | `SAFE_OK` | 成功 |
| -1 | `SAFE_ERR_FAIL` | 通用失败 |
| -2 | `SAFE_ERR_PARAM` | 参数非法 |
| -3 | `SAFE_ERR_NOMEM` | 内存不足 |
| -4 | `SAFE_ERR_NOENT` | 记录不存在 |
| -5 | `SAFE_ERR_EXIST` | 记录已存在 |
| -6 | `SAFE_ERR_PERM` | 权限不足 |
| -7 | `SAFE_ERR_IO` | 文件读写失败 |
| -8 | `SAFE_ERR_LOCKED` | 处于锁定状态 |
| -9 | `SAFE_ERR_EXPIRED` | 已过期或次数用尽 |
| -10 | `SAFE_ERR_BUSY` | 设备忙 |
| -11 | `SAFE_ERR_UNSUP` | 后端不支持该操作 |
| -12 | `SAFE_ERR_TIMEOUT` | 超时 |
| -13 | `SAFE_ERR_STATE` | 状态机/调用时序错误 |

配套 `const char * safe_err_str(safe_err_t e)`。

### 6.2 认证域 `auth_result_t`

`AUTH_OK / AUTH_FAIL / AUTH_LOCKED / AUTH_DISABLED / AUTH_NOUSER / AUTH_EXPIRED / AUTH_CHANNEL_OFF / AUTH_REPLAY`，语义域与远程错误码直接映射。

### 6.3 远程回执错误码

| 段 | 含义 | 典型值 |
|---|---|---|
| `1xxx` | 参数与解析 | 1001 缺少字段或取值非法、1002 报文解析失败、1003 未知指令 |
| `2xxx` | 认证与权限 | 2001 需要动态码、2002 动态码错误或已使用、2003 用户不存在 |
| `3xxx` | 状态冲突 | 3001 系统处于锁定状态 |

---

## 7. 通信协议

### 7.1 主题

| 方向 | 主题 | QoS | 内容 |
|---|---|---|---|
| 下行 | `safe/cmd` | 1 | 远程指令（**统一命名**：需求讨论稿中的 `safe/control` 并入本主题） |
| 上行 | `safe/log` | 1 | 指令回执 + 事件 |
| 上行 | `safe/status` | 0 | 状态快照（含 **LWT 遗嘱**：设备异常掉线时由 broker 代发离线状态，支撑 R-1 在线状态） |

主题级 ACL：客户端证书 CN → 可发布/订阅主题映射（如 CN=admin → 可发布 `safe/cmd`），见 §7.5。

### 7.2 报文结构

```json
{ "cmd": "指令名", "req_id": "请求标识", "params": { "otp": "123456" } }
```

回执：

```json
{ "code": 0, "msg": "ok", "req_id": "请求标识" }
```

### 7.3 指令集

| 指令 | 动态码要求 | 行为 |
|---|---|---|
| `query_status` | 无 | 立即回状态快照（含锁定剩余、用户数、连接状态、固件版本） |
| `remote_unlock` | 带 `params.otp` 直接开；不带则回 2001 并在设备端弹码 | 锁定态返回 3001 |
| `add_user` | 需管理员动态码 | `params.uid` / `params.name` |
| `del_user` | 需管理员动态码 | `params.uid` |
| `set_face_enable` | 需管理员动态码 | `params.uid` / `params.enable` |
| `set_face_policy` | 需管理员动态码 | `params.otp_after`（1~5）/ `params.timeout_s`（5~255）——v1.2 取代 `set_threshold`（置信度阈值已随三档判定废弃） |
| `sync_time` | 无 | `params.ts` 为 Unix 秒 |
| `submit_otp` | 无（调试） | 受动态码等待态门控，非该态被忽略 |
| `inject_face` | 无（调试） | `params.reason` / `params.face_id`，仅 fake 后端有效（v1.2 取代 `inject_score`） |

### 7.4 本地验证闭环（不依赖专用 App）

1. 启动应用（无头环境用虚拟显示）；
2. 手机 MQTT 客户端持设备本地授权下发的**接入凭据**连接 broker（同网段；broker **禁止匿名**——FR-24。开发期可经环境变量放宽便于快速联调，但**验收必须以凭据模式跑通**）；
3. 订阅 `safe/#`；
4. 向 `safe/cmd` 发 `{"cmd":"query_status","req_id":"t1"}`；
5. 约 20ms 内 `safe/log` 收到回执，其中连接在线字段为 1 即端到端通。

### 7.5 加密与身份层（FR-25 双向 TLS，需求 v1.6 定案）

**可插拔加密层 `tls_stream`（明文进 / 明文出，上层无感知）**：

```c
/* tls_stream.h —— 接口恒定，后端构建期二选一 */
int  tls_stream_connect(const char *host, int port, const tls_conf_t *cfg); /* cfg=NULL 走明文恒等后端 */
int  tls_stream_write(const uint8_t *buf, size_t len);                      /* 明文进 */
int  tls_stream_read(uint8_t *buf, size_t cap, int timeout_ms);             /* 明文出 */
void tls_stream_close(void);
```

- **后端 A（默认，恒等）**：直接透传 socket，行为与明文完全一致——加密关闭即此态，业务代码与数据零改动。
- **后端 B（mbedTLS）**：双向 TLS。校验 broker 证书（自签 CA + ECDSA + SAN 含 broker IP），同时出示设备客户端证书；任一校验失败**拒绝连接**。

**证书体系与生命周期（自签 CA，全流程项目内完成）**：

| 环节 | 方案 |
|---|---|
| 签发 | 离线生成自签 CA；broker 与手机各持 CA 签发的 **ECDSA** 证书（broker 证书 SAN 必须含 broker IP；不用 RSA2048——A7 握手慢一个量级） |
| 预置 | 设备与手机预置同一信任根 CA；客户端证书经本地管理员授权下发（安全预置流程） |
| 续期 | 证书带有效期，到期前重签并预置（演示期可配长有效期降低频次） |
| 吊销 | 移出 broker 信任列表即吊销，**立即生效**；已吊销证书的连入必须被拒（§10 验收） |

**与 FR-24 的关系（互补不互替）**：双向 TLS 解决「链路加密 + 端点身份」（**谁可以连**）；FR-24 应用层凭据 + 主题 ACL + 动态码分级解决「用户授权」（**连上后能干什么、接管操作要不要动态码**）。两者均保留，缺一不可。

**防重放**：req_id 去重 + 接收序号窗口为主；RTC 就位后叠加时间戳 ±5s 辅助校验（不单独依赖绝对时钟）。

**构建**：mbedTLS 交叉编译进 `third_party/`；`SAFE_FEATURE_TLS` 开关（关 = 恒等后端，业务与既有数据无感，§10 验收「加密开关与业务无感」）。

---

## 8. 构建与部署

| 目标 | 目录 | 后端 | 关键选项 |
|---|---|---|---|
| PC（验证） | `build_pc` | SDL | 默认配置，支持无头（Xvfb）运行 |
| 目标板 | `build_board` | FBDEV | 指定 defconfig 与交叉工具链文件 |

特性开关集中在 `cmake/SafeFeatures.cmake`：`SAFE_FEATURE_MQTT`（需 Paho 与 cJSON，缺失自动降级为空实现）、`SAFE_FACE_BACKEND`、测试开关等。

**第三方源码的隔离（v1.4 新增）**：`third_party/` 下的库（如 `stb/stb_image.h`）**不直接编入主目标**——统一以 `safe_thirdparty` 目标加 `-w` 编译，主目标"全仓 0 告警"的验收口径才成立。同时必须**显式关掉会拉入额外依赖的可选路径**（见 §5.13 的 `STBI_NO_HDR` / `STBI_NO_LINEAR`）。

调试钩子（`platform/debug_hooks.c`）支持环境变量驱动，便于无头截图与弹窗验证：打开指定弹窗、指定页面、截原始帧、切主题。

---

## 9. 扩展规范

**新增一个硬件后端**（以人脸为例）：

1. 在 `app/hal/face/` 下新增 `backend_xxx.c`，实现后端头文件中的函数表；
2. 在构建配置中登记新后端名，由 `SAFE_FACE_BACKEND` 选择；
3. 业务层与 `hal_face.h` **零改动**（`hal_face_init(backend_name)` 可按名字绑定）。

**新增一条远程指令**：

1. 在 `rpc.c` 的分发函数中添加分支，判定是否需要管理员动态码；
2. 复用统一回执函数，返回分段错误码；
3. 在测试目录中补一条无头验收用例。

**新增一项配置**：集中在 `config.c` 的快照结构中登记，并支持环境变量覆盖，禁止在业务代码写死。

---

## 10. 技术风险与对策

| 风险 | 影响 | 对策 |
|---|---|---|
| **Buildroot sysroot 不完整**（缺 `crt1.o`/`libc`） | **阻塞 Sprint2 交叉构建** | 上板前先验证工具链可链接最小程序；必要时在 SDK 侧修复或换工具链 |
| ~~FM225 规格未核实（VID/PID、视频格式、串口波特率与帧格式）~~ | **已解决**（2026-09-14 真机接入） | 手册 V1.7 已核对：115200 8N1、帧格式 `EF AA + MsgID + Size(大端) + Data + XOR`、UVC 仅提供 MJPG；对接方式 = **UVC 取流预览 + 串口拿结果**双通道（§4.2） |
| 模组**会话型命令**与轮询互斥（v1.4 登记） | 录入/删除请求可能与进行中的 VERIFY 会话冲突，表现为"点了没反应/失败" | VERIFY / ENROLL 超时按命令分型（§5.20）；发起录入前须确认会话空闲（**待真机实测确认**）。sim 秒回应答会掩盖该语义——**只有真模组能暴露**，这正是真机复测的价值 |
| 单核视频性能不达 20fps | 预览目标落空 | 先降分辨率保帧率；性能预算已留测量与优化空间 |
| 自研 MQTT 客户端状态机复杂度 | 协议边角（半包粘包、QoS1 重发、会话保持）引入 bug | 状态机单独出单元测试；Ubuntu 上用 mosquitto_sub/pub 全量对拍；Paho 仅作对拍参照，不作生产依赖 |
| mbedTLS 交叉编译 / 证书校验 | 阻塞双向 TLS 落地 | 先在 PC 验证证书链与吊销流程，上板只解决交叉编译；证书用 ECDSA（A7 握手快一个量级） |
| Buildroot 2020.02 mosquitto 包可用性 | 目标板阶段 broker 随设备运行受阻 | 上板前 `make menuconfig` 验证是否含 mosquitto；受阻则交叉编译，再受阻退回 Ubuntu broker 演示（需求 R-7 兜底） |
| 证书生命周期流程不完整（只生成不吊销） | 面试被问穿、FR-25 验收不过 | 签发 / 预置 / 续期 / 吊销四环节全部落地并各出一条验收用例（§10） |
| ~~预览分辨率约定冲突~~ | **已解决**（2026-08-31） | 统一为采集=显示 320×240 直通；FM225 到货后按协商结果调整，保持整数倍缩放 |
| ~~两套密码体系~~ | **已解决**（2026-08-31） | 删除死代码 `credentials`，统一到 PBKDF2 + 用户 PIN；虚位密码转正为 FR-18 |
| 虚位密码削弱暴力破解难度 | 一次 20 位输入相当于同时试多个候选 | 依赖 FR-4 失败锁定对冲；禁止用于管理员二次确认；由 `virtual_pin_enable` 开关控制 |
| **掉电安全未落地**（2026-09-08 审计：`write_file_all` 直接 `fwrite` 覆盖，无 fsync/原子替换） | 断电写坏 users.json → 全员无法开锁 | 重构 R1（最高优先）：tmp→`fsync`→`rename`→fsync(目录)；`kill -9` 崩溃一致性自测（§4.3 / §5.5） |
| **主线程同步文件 IO + PBKDF2**（审计：keypad→`auth_fsm_submit_pin`→`auth_verify_pin` 全链在主线程，多用户时界面冻结） | 敲 PIN 卡顿数百 ms，违反「异步不阻塞」 | R4/R5：store 内存缓存 + 脏标记 worker 异步落盘；PIN 校验路径下沉 worker（§5.5 / §3.1）。**✅ 2026-10-08 闭环**：PIN（v1.9）/ 动态码（本轮）判定均下沉 worker，认证落盘经 `astore_auth_side` 整段下沉，主线程查用户走 `store_cache` 快照；门禁 `auth_fsm.c` 整文件豁免已摘除 |
| **时钟混用**（审计：`auth_verify.c` 三处 `time(NULL)`，其余用 `hal_time()`） | RTC 上线后 `lock_until` 判定错乱 | 重构 R2：统一 `hal_time()`——上板/接 RTC 前必修 |
| **face 链路未闭合**（审计：`hal_face_init` / `hal_face_subscribe` 全工程零调用；`auth_fsm_init` 注释称订阅但代码未做） | 人脸通道实际不可用，仅 UI/RPC 直塞 inject | 重构 R6：init 接线 + emit 改走 `EV_FACE_EVENT`（§5.8 接线计划） |
| **event_bus payload 含指针**（审计：`ev_auth_result_t` 内 `const char *`，`post` 按 memcpy 拷贝） | 一旦走 post 跨线程即悬空指针 | 重构 R6：payload 全部改 POD 定长数组（§5.8 强制） |
| 设备密钥固定串 + 首启默认 admin/123456 + 固定演示 TOTP 密钥（审计） | 演示可接受，属安全演进缺口 | 登记为演进项：首次启动强制改密 + 设备密钥入安全存储（本期不动，面试可讲残余风险） |
| **core ↔ hal 静态库级循环依赖**（v1.4 登记） | 测试目标的链接很脆弱：曾靠「某个恰好被引用的符号把对方 `.o` 拽进来」维持，删掉一条**无订阅者的** `event_bus_publish` 后链接即断 | 对**测试目标**用 `-Wl,--start-group … --end-group` 允许重扫（生产目标由 `target_link_libraries` 的循环处理兜住，全量重编可验证）；根治要拆掉循环（`face_service.c` 的 `event_bus_post` 与 core→hal 的反向调用），但那属 §5.8 的接线设计，本期不动。**门禁盲区（v1.4 补充）**：`tools/check_layers.sh` 只覆盖「ui 不得接触 MQTT 底层」「hal 公共头不含平台实现头」等方向，**不检查 `hal` → `core` 方向的 include** —— 真正的违反点（`app/hal/face/face_service.c` include `core/event_bus.h` 并调用 `event_bus_post`）因此长期不被门禁捕获，只在链接期以 `undefined reference` 暴露。**已知例外（视为合法）**：`hal_face.h` / `hal_storage.h` 引用 `core/err.h`（纯类型头）。后人若要给门禁补这一条，请先把已知例外列进白名单，否则会一片红 |
| 编辑器双语言服务器并存 | 误报红色波浪线 | 见《配置笔记/VSCode C 语言服务配置》 |
| 未提交改动累积 | 回退与协作风险 | 尽早整理为一次重构+测试提交 |

---

> 本规约随实现推进迭代。接口变更须同步更新本文件，保证文档与代码一致。

---

## 11. 运行期守护：独立 supervisor + 看门狗（v1.6 新增）

### 11.1 决策摘要（ADR-WATCHDOG-01）

| 项 | 内容 |
|---|---|
| 场景 | 设备长期无人值守运行；进程崩溃、卡死或被杀后设备「变砖」、不可自恢复 |
| 决策 | **独立 supervisor 进程**（fork/exec + waitpid + 滑动窗口限速 + 安全态）+ **应用主循环心跳喂狗**（硬件看门狗） |
| 理由 | 应用崩溃时自身状态已不可信（堆损坏/死锁），自救不可靠；父进程只依赖内核的 fork/waitpid 语义，能在子进程任何死法下拿到通知。喂狗放在主循环，是因为只有主循环知道「业务还活着」——卡死即停喂，硬件在超时后复位设备 |
| 代价 | 多一个进程与一个 HAL 模块要维护；PC 无 /dev/watchdog 时走 null 后端（无复位能力，仅验证调用链与节流逻辑） |
| 未选方案 | ① S05 守护循环 / inittab respawn：几行搞定，但无重启限速、无安全态；② systemd：单应用设备过重 |
| 状态 | 已落地并在真机验证（2026-10-20）：自启、崩溃重启、软狗、安全态、优雅停机、单实例逐项实测，记录见 README「板上验收记录」 |

### 11.2 看门狗接口 `app/hal/hal_watchdog.h`

五个接口：`init(timeout_ms)` / `start` / `kick` / `stop` / `deinit`，外加 `kick_count`（可观测）。

约定要点：

1. `init` 只打开设备、设定超时，**不开始喂狗**；`start` 之后才要求周期性 `kick`；
2. `kick` 由主循环按心跳调用，分发层按 `SAFE_WATCHDOG_KICK_MS`（默认 1000ms）节流——主循环 20ms 一拍也不会把系统调用打满，卡死检测粒度仍为 1 秒，远小于默认 60 秒超时；
3. **正常退出前必须 `stop`**（向驱动写魔法字符 `V` 停表），否则关机或重启应用时会被硬件误复位；
4. 后端三个：`backend_linux.c`（/dev/watchdog 真狗）、`backend_file.c`（软狗：写心跳文件）、
   `backend_none.c`（PC / 无权限占位）。未指定 `SAFE_WATCHDOG_BACKEND` 时按
   **linux → file → null** 自动降级；指定时只试该后端，失败降级 null——与相机/时间模块同构。
5. **软狗不是硬件狗的等价替代**（v1.8 补）：软狗覆盖「进程活着但主循环卡死」
   （心跳停 → supervisor 判超时 → 杀掉重启）；**不覆盖**内核 panic、整机死机、
   supervisor 自身死亡、断电 —— 那一层只有真狗能救。
   ★ 板上实测（2026-10-19，100ask i.MX6ULL）：**有**内置 WDOG1，
     `CONFIG_IMX2_WDT=y`、`imx2-wdt` 驱动已加载、`/dev/watchdog` 存在、`nowayout=0`
     （magic close 有效）。实测两条：
     ① 打开并设 5s 超时、**不**写 `V` 关闭 → 5s 内整机复位（uptime 4048s → 39s）；
     ② 写 `V` 再关闭 → 等 9s 未复位。
     因此板上实际走 linux（真狗）后端。
   默认超时 60s（`HAL_WATCHDOG_DEFAULT_TIMEOUT_MS`）：真狗的代价是整机复位，
   启动慢一点就会被反复复位、现场全丢；快速卡死交给软狗的 5s 处理。

6. **两层同时生效（v1.9 补，伴随层）**：后端选择是"多选一"，
   真狗可用时 file 后端原本不会被 `init`，心跳文件永远不写 ——
   「5s 软狗先手、60s 真狗兜底」在板上其实不成立（D50）。
   现改为：主后端是 linux 且显式设置 `SAFE_WATCHDOG_FILE` 时，
   额外 `init` 一份 file 作为**伴随层**，与主后端一起 `start` / `kick` / `stop`
   （`stop` 时先停伴随层写 `stopped`，避免正常退出被判成卡死）。
   应用日志里可见：`[WATCHDOG] 后端=linux timeout=60000ms 节流=1000ms 伴随层=file`。
   ★ 板上实测（2026-10-20）：`kill -STOP` 冻住主循环 → 5.8s 判死 → 10s 完成重启，
     整机未复位；即软狗先手、真狗没被用上，符合设计意图。
   ★ 板端启动耗时实测：开机 → 应用进程启动 **6.3s**，应用初始化 → 进入主循环 **约 3s**，
     合计 **约 9.5s** 可交互。60s 真狗超时的余量约 6 倍；若要更快从整机级卡死恢复，
     用 `SAFE_WATCHDOG_TIMEOUT_MS=30000` 收紧仍安全（3 倍余量），默认保留 60s。

调用顺序（`main.c`）：`platform_init_io` → **watchdog init+start** → `app_main` → 主循环每拍 `hal_watchdog_kick()` → `app_shutdown` → **watchdog stop+deinit**。watchdog 排在 `app_main` 之前，是为了让后续初始化卡死也能被复位。

### 11.3 supervisor `tools/supervisor/safe_supervisor.c`（v1.8 补齐）

- 独立进程，**不链接任何应用代码**；手工编译：
  `cc -O2 -Wall -Wextra -o safe_supervisor safe_supervisor.c`
- 行为：
  - 正常退出（code 0，或被 SIGTERM/SIGINT 停止）→ 不重启；异常（非 0、或 SIGSEGV/SIGABRT 等）→ 重启；
  - 滑动窗口（默认 5 次/60s）超限 → **进入安全态**：执行 `/etc/safe/safe_state.sh`
    （真锁接入后指向「拉低 GPIO、保持锁闭」），然后**接管 `/dev/watchdog` 持续喂狗**，
    保持设备运行且锁闭，直到收到 SIGTERM；
  - 指数退避：连续崩溃时重启间隔按 2 倍递增，上限为 `--restart-delay` 的 8 倍；
  - supervisor 收到 SIGTERM/SIGINT → 转发给应用，宽限 `--grace` 秒仍未退出则 SIGKILL；
  - 软狗：`--heartbeat` 每 1s 读心跳文件里的**单调时钟**毫秒值并与自身单调时钟比较，
    超过 `--heartbeat-timeout`（默认 5s）未推进 → SIGTERM，宽限后 SIGKILL，并按异常重启。
    ★ 用单调时钟而不是 mtime / 墙上时间：设备有 RTC 校时与远程 `sync_time`，
      把时钟拨到未来会让心跳"永不过期"，软狗被绕过（v1.8 修正）。
      文件不存在（应用走真狗后端 / 尚未启动）时**只提示不判死**，否则真狗场景下
      会反复误杀正常应用；启动宽限 `--heartbeat-startup`（默认 30s）内即使过期也放行。
      ★ 但只要读到过一次有效心跳，宽限立即失效：说明主循环已跑起来，此后停跳就是真卡死。
        否则「启动后 30s 内卡死」会被宽限吃掉（板上实测：本该 5s 报警，实际等到 30s，D48）。
  - 停机宽限 `--grace` 从**收到停机信号那一刻**起算，不是从子进程启动起算。
    用「已运行时长」判断会让长跑应用一收到 TERM 就被立刻 SIGKILL，等于没有宽限（D46）。
  - 单实例：`flock` 锁文件，重复启动退出码 3（避免两个 supervisor 抢应用与看门狗）。
    ★ 抢锁必须早于 `daemonize()`：双 fork 后父进程先 `_exit(0)`，调用方拿到的是
      「父进程成功」的 0，抢锁失败的孙进程退出码根本传不回来（D47）。
      转后台后再把真实 pid 覆盖写回锁文件。
- 参数：`--app` `--max-restarts` `--window` `--grace` `--restart-delay` `--safe-cmd`
  `--watchdog` `--log` `--log-max` `--app-log` `--status` `--pidfile` `--daemon`
  `--heartbeat` `--heartbeat-timeout` `--heartbeat-startup`，`--` 之后为应用参数。
- 退出码：0 正常退出（未重启）；1 参数或启动错误；2 进入安全态；3 已有实例。
- 可观测：`--status` 原子写 key=value（pid/state/restarts/last_exit）；`--log` 按大小轮转
  （默认 1MB）；`--app-log` 单独接应用 stdout/stderr（`--daemon` 下 stdio 是 /dev/null，
  不接就丢日志）。
- 测试：`tests/test_supervisor.sh`（8 组进程级用例，随 ctest 跑）。

### 11.4 部署（v1.8 补齐）

| 文件 | 安装位置 | 作用 |
|---|---|---|
| `deploy/S05safe` | `/etc/init.d/S05safe` | BusyBox init 开机脚本（start/stop/restart/status） |
| `tools/supervisor/run_with_supervisor.sh` | `/usr/share/lvgl/safe_boot.sh` | 一次性环境准备 + `exec supervisor --daemon` |
| `deploy/safe_state.sh` | `/etc/safe/safe_state.sh` | 安全态动作（保持锁闭 + 留痕） |
| `deploy/safe_supervisor.service` | systemd 系统 | 可选模板；**不要加 `--daemon`**，且 `RestartPreventExitStatus=2 3` |

- 与 inittab respawn **互斥**：叠加会让安全态（rc=2）被 init 立刻拉起，安全态被绕过。
- `stop` 必须发 SIGTERM（走优雅退出链 + 看门狗 magic close）；`kill -9` 会让看门狗在超时后复位整机。
- 待办（阻塞：板子未接入）：
  - [ ] 板上验证 `/dev/watchdog`：超时设置、喂狗、magic close 不误复位
  - [ ] 验证安全态接管：反复崩溃后确认设备不复位、状态文件 `state=safe`
  - [ ] S05 自启切换后断电重上电验证
  - [ ] 72h 长跑：确认看门狗不误触发、无 fd/内存泄漏

### 11.5 两层保护的分工（v1.8 新增）

| 层 | 覆盖的故障 | 动作与代价 | 不覆盖 |
|---|---|---|---|
| supervisor | 进程崩溃、非 0 退出、配置错误导致启动中止 | 重启应用（秒级，现场保留） | 进程存活但卡死 |
| 软狗（心跳文件，板上有真狗时也生效） | 主循环卡死、死锁、线程饿死、业务死循环 | 重启**进程**（约 10s，日志与状态保留） | 内核 panic、整机死机、supervisor 自身死亡、断电 |
| 硬件看门狗（真狗，板上已确认可用） | 连 supervisor 都救不了的整机级异常 | 复位**整机**（约 40s，现场全丢） | 崩溃后由谁拉起（那是 supervisor 的事） |

响应顺序：**5s 软狗先手重启进程 → 起不来再由 60s 真狗兜底复位整机**。
两层同时挂在同一个 `kick()` 上（见 §11.2 第 6 条），不是二选一。

**为什么安全态必须由 supervisor 接管看门狗**：应用崩溃后 fd 关闭，但驱动仍在计时；
超时（默认 60s）后整机复位 → init 重新拉起 supervisor → 再次崩溃，形成整机级重启循环。
接管后设备保持运行、锁闭、日志可查，等人来修——这才是安全设备应有的失效方向。
板上实测：安全态下接管真狗 40s 未复位，`kill -TERM` 后记 magic close 且不复位。
