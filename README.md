# RoboBaton 4P V2 · non-ROS Demo

[English](README_EN.md) · [中文使用手册](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/) · [ROS2 Demo](https://github.com/Hessian-matrix/RoboBaton_4P_ROS2_demo/tree/V2_main)

RoboBaton 4P V2 配备四路 SC132 全局快门相机和 ICM-42670-P 六轴 IMU。本仓库提供在 X5 上运行的示例程序，无需安装 ROS 即可预览、推流和录制。

<img src="https://raw.githubusercontent.com/Hessian-matrix/4P_doc/V2_main/source/image/main.jpg" alt="RoboBaton 4P 四目相机与 X5 主板" width="360">

## 快速开始：打开四路预览

按[硬件连接与安全](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/getting-started/hardware-and-safety.html)接线后上电。预装系统会自动启动 `sensor_demo`。**只使用网页时，无需登录 SSH、手动启动程序或重新烧录系统。**

| 连接方式 | 操作 | 浏览器地址 |
|---|---|---|
| Wi-Fi 热点 | 手机或电脑连接 `RoboBaton-4P`，输入随设备提供的密码 | `http://192.168.5.1/` |
| 有线以太网 | 电脑与设备接入同一局域网，配置在同一网段 | `http://192.168.1.12/` |
| USB 直连 | 使用支持 CDC NCM 的电脑，选择自动获取地址 | `http://192.168.7.2/` |

地址或端口已修改时，请使用实际值。看到四路画面和 IMU 数据持续更新，即可开始使用。手机横屏可同时查看四路画面。连接步骤见[首次上电](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/getting-started/first-boot.html)。

> 网页没有身份认证。能访问页面的用户可以控制录制，请仅在可信网络中使用，不要暴露到公网。

## 录制与保存

1. 在网页上选择保存位置和格式。需要直接播放视频时选 **MP4**（四路 H.264 视频及独立的 IMU 数据文件）；需要按消息读取图像和 IMU 数据时选 **ROS1 bag**。两种格式不能同时录制。
2. 开始录制后，关闭网页或断开网络不会停录。重新打开页面可查看录制状态。
3. 点击停止录制，等待保存完成，检查结果和实际文件。使用 TF 卡时，先在网页上安全弹出，再取卡。

上述操作适用于从网页开始的录制。通过命令行或 YAML 启动的 MP4 录制，请正常退出采集程序完成保存。TF 卡自动挂载和安全弹出依赖配套系统服务；仅替换 `demo/` 不会安装该服务。TF 卡不可用时不会自动改存到 eMMC。详见[数据保存](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/usage/save-data-guide.html)和 [TF 卡使用](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/getting-started/tf-card.html)。

## 4P标定

1. 固定 AprilGrid 标定板，在设备网页选择 **ROS bag**，开始录制后移动整机，保持相机与 IMU 的相对位置不变。
2. 停录并确认保存完整，将原始 ROS1 `.bag` 文件复制到电脑，直接导入 [4P 标定工作台](https://hessian-matrix.github.io/4P_Calibration/)。无需解包，不要选择 MP4。
3. 使用 V2.0.0 默认设置时，逐路选择 **曝光开始 Trigger**，将 `/cameraN/image/compressed` 与同编号的 `/cameraN/frame_metadata` 配对（`N` 为 `0` 至 `3`）。联合标定还需勾选 `/imu/data`。

拍摄方法、参数配置和结果下载见[《4P标定》](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/usage/calibration-workbench.html)。

## 手动运行与 RTSP 推流

默认开启网页预览和自动曝光，四路图像为 `1280×1088`、`30 fps`，IMU 采样率为 `800 Hz`。默认不开启 RTSP，也不自动录制。

如需启用 RTSP，先结束网页录制并等待保存完成。**网页停止录制不会退出采集程序。** 在 X5 终端执行：

```bash
cd /root/demo && ./start_sensor_demo.sh stop
```

仅在停止成功且原程序退出后继续。若停止超时或失败，请先[排查原因](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/troubleshooting.html)。不要同时运行多个采集程序或 ROS2 节点，保持 `cam-service` 运行。

```bash
./sensor_demo --version
./sensor_demo --web --rtsp
```

在播放器中打开 `rtsp://192.168.1.12:554/PRR` 查看 CAM1。CAM1 至 CAM4 依次对应 `cam0` 至 `cam3`，端口依次为 `554`、`555`、`556`、`557`。请按实际连接方式替换 IP 地址。

按 `Ctrl+C` 正常退出前台程序。确认退出后，用以下命令按 [YAML 配置](demo/config/sensor_config.yaml)恢复后台运行并查看状态。上一次的命令行参数不会保留。

```bash
cd /root/demo && ./start_sensor_demo.sh restart && ./start_sensor_demo.sh status
```

### 其他示例与时间戳

| 程序 | 用途 |
|---|---|
| `sensor_demo` | 四目相机和 IMU 采集、网页预览、RTSP 与录制 |
| `cam_demo` / `mosaic_rtsp_demo` | 分路 RTSP 推流 / 四路拼接推流 |
| `imu_reader_demo` | 读取六轴 IMU 和温度数据 |
| `serial_port_demo` / `can_demo` | UART 串口 / SocketCAN 通信 |

相机 `official` 时间戳估算触发时间，不是实际曝光时刻。IMU `host` 时间戳估算采样时间。FSYNC 诊断不会校正样本时间戳，也不把样本与相机帧配对；可用 `--imu-fsync-diagnostics off` 关闭。详见 [示例与参数](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/usage/non-ros-demo.html)和[数据格式与字段说明](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/development/data-contracts.html)。

## 源码、编译与部署

请使用 `V2_main` 分支。`src/` 和 `include/` 包含示例源码和 API 头文件，`lib/` 提供预编译动态库，`config/` 包含默认配置。`demo/` 是可部署到 X5 的完整运行包。

- **使用仓库中的运行包**：在 Linux 开发电脑上保留同一版本的源码和 `demo/`，从仓库根目录执行以下命令。第一条按 SHA-256 清单检查文件，第二条检查运行包与源码是否匹配、符号链接和动态库兼容性。校验失败时不要部署。

  ```bash
  (cd demo && sha256sum -c manifest.sha256)
  python3 scripts/verify_runtime_package.py demo --portable
  ```

- **自行编译**：按[源码编译指南](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/development/open-source-build.html)准备 X5 交叉工具链和网页构建依赖，使用 `scripts/package_runtime.sh` 打包。四目 USB 摄像头（UVC）需[单独编译和安装](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/usage/usb-gadget-switch.html#usb-uvc-development)，源码见 [`scripts/env_setup/x5_usb/`](scripts/env_setup/x5_usb/)。
- **更新设备**：先确认[系统兼容性](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/getting-started/product-and-compatibility.html)，再按[部署、升级与回滚](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/development/deployment-and-upgrade.html)备份并更新 `/root/demo`。保留动态库符号链接，不要单独替换 `.so` 文件。更新应用不会升级系统。

## 系统恢复与支持

需要重装系统时，请先备份配置和录制文件，再按[系统烧录](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/ops/system-flashing.html)核对硬件和下载包的 SHA-256。仅适用于 RoboBaton 4P V2：[4P_V2.0.0_image.tar.gz](https://www.hessian-matrix.com/wp-content/uploads/2026/automaticupdates/4P_V2.0.0_image.tar.gz) 的实际格式为 **RAR 5**，校验通过后请按指南解压。

[API 参考](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/development/api-reference.html) · [故障排查](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/troubleshooting.html) · [版本、已知限制与技术支持](https://4p-docs.readthedocs.io/zh-cn/4pv2.main/release-and-support.html)

## 许可证

除另有说明外，本仓库原创源码、脚本、配置和文档采用 [Apache-2.0](LICENSE)。厂商预编译动态库不在该许可范围内，仅限 RoboBaton 4P 硬件和配套系统使用。详见[授权范围](LICENSE_SCOPE.md)和[网页服务第三方许可](web/THIRD_PARTY_NOTICES.txt)。
