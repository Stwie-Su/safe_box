# safe_box

运行在 i.MX6ULL 上的智能保险柜。设备支持离线 PIN 和 FM225 人脸认证、本地审计，以及局域网内的 MQTT 状态上报和远程开锁。Ubuntu 提供模拟后端和自动化测试。

## 开始验证

在 Ubuntu 安装 C/C++ 工具链、CMake、Python 3、SDL2、cJSON、Mosquitto 开发包和 Xvfb，在仓库根目录运行以下命令。

```sh
cmake -S . -B build_pc -DLV_PORT_DEFCONFIG=configs/pc.defconfig
cmake --build build_pc -j4
ctest --test-dir build_pc --output-on-failure
```

运行桌面版用 `build_pc/bin/lvglsim`。测试使用模拟执行器和临时数据目录。局域网验收通过 Ubuntu Mosquitto 的 TLS 监听端口，发送和接收用 `mosquitto_pub` 与 `mosquitto_sub`。

板端远程配置从 `/etc/safe/mqtt.env` 读取。使用 `SAFE_MQTT_HOST`、`SAFE_MQTT_PORT`、`SAFE_MQTT_TLS`、`SAFE_MQTT_CAFILE`、`SAFE_MQTT_USER` 和 `SAFE_MQTT_PASS`。Broker 的 8883 禁止匿名并按主题授权，匿名调试监听只绑定回环并禁止发布开锁主题。

## 可以复现的系统行为

| 场景 | 验证方法 | 代码入口 |
|---|---|---|
| 开锁执行失败 | 模拟执行器忙，验证状态机拒绝开锁并返回失败。 | [认证状态机](app/core/auth/auth_fsm.c) |
| 断网后补传 | 暂停 MQTT 连接并写满队列，观察丢弃计数和重连后的补传顺序。 | [事件队列](app/core/remote/event_queue.c) |
| 应用退出或心跳停止 | 通过进程级测试制造故障，观察监护进程回收并重启子进程。 | [进程监护](tools/supervisor/safe_supervisor.c) |
| 配置保存中断 | 终止写入进程，重新读取配置，校验文件完整性。 | [持久化测试](tests/test_store_crash.c) |
| FM225 串口帧与 V4L2 | 运行帧解析测试。连接摄像头后独立采集 30 秒并保存一帧。 | [FM225 帧解析](app/hal/face/fm225_proto.c) · [采集工具](tools/cam_probe.c) |

## i.MX6ULL 交叉构建

准备与目标板 rootfs 配套的 Buildroot SDK，将 `SAFE_BUILDROOT_HOST` 指向 `output/host`。目标板需提供 SDK 对应的运行库。首次初始化可通过启动环境的 `SAFE_BOOTSTRAP_PIN` 设置管理员 PIN，并为手机认证器绑定设备生成的 TOTP 密钥。

```sh
cmake -S . -B build_board -DLV_PORT_DEFCONFIG=configs/board.defconfig \
  -DCMAKE_TOOLCHAIN_FILE=cmake/user_cross_compile_setup.cmake \
  -DSAFE_BUILDROOT_HOST=/path/to/buildroot/output/host \
  -DPython3_EXECUTABLE=/usr/bin/python3
cmake --build build_board -j4
```

使用目标平台编译器编译 `tools/cam_probe.c`，在接有 UVC 摄像头的板上运行 `./cam_probe -d /dev/video0 -s 30 -o frame.jpg`。物理锁具动作、执行器脉冲和 8 小时运行属于目标板验收。

## 维护分工

| 责任 | 范围 |
|---|---|
| 人工维护 | 需求和架构取舍，认证状态机、文件持久化、串口帧、事件队列、V4L2、进程监护的代码复核与真机验收，合并和发布。 |
| AI 辅助维护 | 文档和注释整理、测试初稿、构建脚本、库和后端接线，以及经审核的代码重构。 |

本仓库包含 AI 辅助的源码修改。范围按维护和复核责任划分，具体变更可查 Git 提交。

[需求与验收](docs/规约/spec.md) · [技术设计](docs/规约/plan.md) · [MIT 许可证](LICENSE)
