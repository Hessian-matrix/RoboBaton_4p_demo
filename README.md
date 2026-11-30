# RoboBaton 4P non-ROS Demo

[English](README_EN.md) · [中文使用文档](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/)

面向 X5 的 SC132 四目相机、RTSP、ICM-42670-P IMU、UART 和 SocketCAN 示例仓库。V2 主分支为 `V2_main`；接线、部署、参数、保存、API 和排障说明统一维护在公开文档仓库 [4P_doc](https://github.com/Hessian-matrix/4P_doc/tree/V2_main)。

## 仓库内容

- `demo/`：X5 完整运行包，含 `sensor_demo`、`cam_demo`、`mosaic_rtsp_demo`、`imu_reader_demo`、`serial_port_demo` 和 `can_demo`。
- `src/`、`include/`、`lib/`、`config/`：示例源码、公开头文件、匹配的预编译库与默认配置。
- `scripts/`：构建、打包与运行包校验入口。
- [`scripts/env_setup/x5_usb/`](scripts/env_setup/x5_usb/)：系统 USB 功能管理与四目 UVC 的公开源码、独立构建和离线镜像安装工具。

本仓库只编译用户侧示例，不编译底层运行库。源码、头文件、库与配置须成套匹配；部署完整运行包并保留符号链接，不单独替换 `.so`。

`demo/` 是 non-ROS 完整运行包。请使用配套的 V2 系统；仅更新应用不会升级系统。

预编译包须在与其匹配的源码提交上校验，不能直接用后续的 `V2_main` 源码。在完整仓库根目录执行：

```bash
git worktree add --detach ../robobaton-runtime-2.0.0 e95a14ae682a9fffed0f4323fe34c7f6e957564d
cd ../robobaton-runtime-2.0.0
python3 scripts/verify_runtime_package.py demo --portable
```

校验源码提交／输入、载荷、符号链接、ELF 与 ABI；`--portable` 不要求原构建机工具链文件，构建机省略此选项还会核验原始工具链。`demo/manifest.sha256` 的 SHA-256 为：

```text
ecb2a043e5d52ee4133b4ba9a018ec0af2c1b2ff1a271f3d2e5cab1ff9454b0f
```

## 开始使用

系统镜像下载：[4P_V2.0.0_image.tar.gz](https://www.hessian-matrix.com/wp-content/uploads/2026/automaticupdates/4P_V2.0.0_image.tar.gz)。烧录前备份数据，并按[系统烧录](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/ops/system-flashing.html)核对适用硬件与发布方 SHA-256；使用随板预装系统无需重新烧录。

部署前按交付清单核对系统镜像和运行包是否匹配，不凭文件名判断。

先按[首次上电](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/getting-started/first-boot.html)和[部署、升级与回滚](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/development/deployment-and-upgrade.html)准备设备及运行包，再在 X5 上执行：

```bash
cd /root/demo
./sensor_demo --version

./sensor_demo
```

按 `Ctrl+C` 正常停止。保持 `cam-service` 运行，不同时启动多个相机应用。其他示例及完整参数见 [non-ROS Demo 使用](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/usage/non-ros-demo.html)。

相机默认使用 `official` 时间戳，IMU 默认使用 `host` 时间戳，采样率为 `800Hz`。默认开启网页预览和自动曝光，关闭 RTSP。配置项与时间戳语义见 [non-ROS 使用](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/usage/non-ros-demo.html)。

运行包支持 `./start_sensor_demo.sh stop` 正常停止、`./start_sensor_demo.sh restart` 按包内 YAML 后台重启，以及 `./start_sensor_demo.sh status` 查看运行和自启状态。停止后请确认录制已收尾，再启动其他采集应用。完整用法见[启停与开机自启动](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/usage/non-ros-demo.html#non-ros-autostart)。

### 局域网视频与六轴预览

在同一可信局域网中打开 `http://<设备IP>/`，可预览四路 H.264 视频、查看 IMU 数据并控制录制。网页没有身份认证，不要暴露到公网或不可信网络。网页预览、姿态校准及 RTSP 配置见 [non-ROS Demo 使用](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/usage/non-ros-demo.html)。

从网页创建的 bag 或 MP4 会话可在网页独立启停；通过 CLI/YAML 启动的 MP4 请正常退出应用收尾，不要从网页提前停止。录制方法及结果检查见[数据保存](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/usage/save-data-guide.html)。

### USB 摄像头源码与重编

四目 UVC 独立构建，重编 `sensor_demo` 或其他拼图示例不会更新 UVC。命令、所需 SDK 和离线安装步骤见 [USB 使用与开发指南](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/usage/usb-gadget-switch.html#usb-uvc-development)。

## 文档入口

- [源码编译与运行包校验](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/development/open-source-build.html)
- [数据保存](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/usage/save-data-guide.html)
- [数据合同](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/development/data-contracts.html) · [API 参考](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/development/api-reference.html)
- [硬件连接与安全](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/getting-started/hardware-and-safety.html)
- [故障排查](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/troubleshooting.html)
- [版本、已知限制与支持](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/release-and-support.html)

许可证及第三方组件说明见本仓库 [LICENSE](LICENSE) 和公开发布说明。

## FSYNC 独立诊断

FSYNC 诊断独立于样本时间戳，不提供相机帧关联。使用 `--imu-fsync-diagnostics off` 可关闭；配置和输出字段见[数据合同](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/development/data-contracts.html#fsync-独立诊断)。
