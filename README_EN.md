# RoboBaton 4P V2 · non-ROS Demo

[中文](README.md) · [English manual](https://4p-doc-en.readthedocs.io/en/4pv2.main/) · [ROS2 Demo](https://github.com/Hessian-matrix/RoboBaton_4P_ROS2_demo/tree/V2_main)

RoboBaton 4P V2 combines four SC132 global shutter cameras with an ICM-42670-P six-axis IMU. These X5 examples let you preview, stream, and record data without installing ROS.

<img src="https://raw.githubusercontent.com/Hessian-matrix/4P_doc/V2_main/source/en/_static/main_en.jpg" alt="RoboBaton 4P cameras and X5 main board" width="360">

## Quick start: preview all four cameras

Follow [Hardware and Safety](https://4p-doc-en.readthedocs.io/en/4pv2.main/getting-started/hardware-and-safety.html) before powering on. The preinstalled system starts `sensor_demo` automatically. **For browser use, you do not need SSH, a manual launch, or a system reflash.**

| Connection | What to do | Browser address |
|---|---|---|
| Wi-Fi hotspot | Connect your phone or computer to `RoboBaton-4P` using the supplied password | `http://192.168.5.1/` |
| Ethernet | Connect the computer and device to the same LAN and subnet | `http://192.168.1.12/` |
| USB | Use a computer with CDC NCM support and automatic IP configuration | `http://192.168.7.2/` |

If you changed the address or port, use the new value. Check that all four views and the IMU readings keep updating. Rotate your phone to landscape to see all four views together. See [First Power-On](https://4p-doc-en.readthedocs.io/en/4pv2.main/getting-started/first-boot.html) for connection details.

> The page has no authentication. Anyone who can reach it can control recording. Use a trusted network and keep the page off the public Internet.

## Record and save data

1. Choose a storage location and format in the browser. Select **MP4** for four playable H.264 videos and a separate IMU data file, or **ROS1 bag** to read images and IMU samples as messages. You cannot record both formats at once.
2. Start recording. Closing the page or losing the connection does not stop recording. Reopen the page to check the current status.
3. Stop recording, wait for saving to finish, and check the result and files. If using a TF card, eject it in the browser before removing it.

These controls apply to recordings started in the browser. For MP4 recording started from the command line or YAML, exit the capture application normally to finalize the files. TF card mounting and safe ejection require the system's automount service. Replacing `demo/` alone does not install it. Recording does not fall back to eMMC if the card is unavailable. See [Saving Data](https://4p-doc-en.readthedocs.io/en/4pv2.main/usage/save-data-guide.html) and [TF Cards](https://4p-doc-en.readthedocs.io/en/4pv2.main/getting-started/tf-card.html).

## 4P Calibration

1. Secure the AprilGrid. Select **ROS bag** on the device page and start recording. Move the entire rig without changing the camera or IMU mounts.
2. Stop recording and check that saving is complete. Copy the original ROS1 `.bag` to your computer and import it directly into the [4P Calibration Workbench](https://hessian-matrix.github.io/4P_Calibration/). Do not extract it or select MP4.
3. For V2.0.0 default recordings, select **曝光开始 Trigger** for each camera. Pair `/cameraN/image/compressed` with `/cameraN/frame_metadata` using the same index (`0` through `3`). Also select `/imu/data` for joint calibration.

See [4P Calibration](https://4p-doc-en.readthedocs.io/en/4pv2.main/usage/calibration-workbench.html) for capture techniques, settings, and result downloads.

## Run manually and enable RTSP

The defaults are browser preview, automatic exposure, four `1280×1088` streams at `30 fps`, and an `800 Hz` IMU. RTSP and automatic recording are off by default.

To enable RTSP, first stop any browser recording and wait for the files to finish saving. **Stopping a recording does not exit the capture application.** Run this in a terminal on the X5:

```bash
cd /root/demo && ./start_sensor_demo.sh stop
```

Continue only after the command succeeds and the application exits. If it fails or times out, see [Troubleshooting](https://4p-doc-en.readthedocs.io/en/4pv2.main/troubleshooting.html). Do not run another capture application or ROS2 sensor node concurrently. Keep `cam-service` running.

```bash
./sensor_demo --version
./sensor_demo --web --rtsp
```

Open `rtsp://192.168.1.12:554/PRR` in a player to view CAM1. CAM1 through CAM4 map to `cam0` through `cam3` on ports `554`, `555`, `556`, and `557`, respectively. Replace the IP address with the one for your connection.

Press `Ctrl+C` to stop the foreground application. Once it exits, restore background operation and check its status with the command below. It uses the [YAML configuration](demo/config/sensor_config.yaml), not the previous command-line options.

```bash
cd /root/demo && ./start_sensor_demo.sh restart && ./start_sensor_demo.sh status
```

### Other examples and timestamps

| Program | Purpose |
|---|---|
| `sensor_demo` | Four-camera and IMU capture, browser preview, RTSP, and recording |
| `cam_demo` / `mosaic_rtsp_demo` | Separate RTSP streams / a single mosaic stream |
| `imu_reader_demo` | Six-axis IMU and temperature readings |
| `serial_port_demo` / `can_demo` | UART / SocketCAN communication |

Camera `official` timestamps estimate trigger time, not actual exposure time. IMU `host` timestamps estimate sample time. FSYNC diagnostics neither correct sample timestamps nor pair samples with camera frames. Use `--imu-fsync-diagnostics off` to disable them. See [Examples and Parameters](https://4p-doc-en.readthedocs.io/en/4pv2.main/usage/non-ros-demo.html) and [Data Formats and Fields](https://4p-doc-en.readthedocs.io/en/4pv2.main/development/data-contracts.html).

## Source, build, and deployment

Use the `V2_main` branch. `src/` and `include/` contain example code and API headers, `lib/` provides prebuilt libraries, and `config/` contains the defaults. `demo/` is the complete runtime package for the X5.

- **Use the included package**: On a Linux development computer, keep the source and `demo/` from the same revision. Run these commands from the repository root. The first checks files against the SHA-256 manifest. The second checks the package against the source, symbolic links, and library compatibility. Do not deploy if either check fails.

  ```bash
  (cd demo && sha256sum -c manifest.sha256)
  python3 scripts/verify_runtime_package.py demo --portable
  ```

- **Build from source**: Follow the [build guide](https://4p-doc-en.readthedocs.io/en/4pv2.main/development/open-source-build.html) to prepare the X5 cross-toolchain and web dependencies. Package the application with `scripts/package_runtime.sh`. The four-camera USB video device (UVC) has a [separate build and installation procedure](https://4p-doc-en.readthedocs.io/en/4pv2.main/usage/usb-gadget-switch.html#usb-uvc-development). Its source is in [`scripts/env_setup/x5_usb/`](scripts/env_setup/x5_usb/).
- **Update the device**: Check [system compatibility](https://4p-doc-en.readthedocs.io/en/4pv2.main/getting-started/product-and-compatibility.html), then follow [Deployment, Upgrade, and Rollback](https://4p-doc-en.readthedocs.io/en/4pv2.main/development/deployment-and-upgrade.html) to back up and update `/root/demo`. Preserve symbolic links and do not replace individual `.so` files. Updating the application does not upgrade the system.

## System recovery and support

Before reinstalling the system, back up settings and recordings. Follow [System Flashing](https://4p-doc-en.readthedocs.io/en/4pv2.main/ops/system-flashing.html) to check hardware compatibility and the download's SHA-256. For RoboBaton 4P V2 only: [4P_V2.0.0_image.tar.gz](https://www.hessian-matrix.com/wp-content/uploads/2026/automaticupdates/4P_V2.0.0_image.tar.gz) is a **RAR 5** archive. Verify it before extracting it as directed.

[API Reference](https://4p-doc-en.readthedocs.io/en/4pv2.main/development/api-reference.html) · [Troubleshooting](https://4p-doc-en.readthedocs.io/en/4pv2.main/troubleshooting.html) · [Versions, Limitations, and Support](https://4p-doc-en.readthedocs.io/en/4pv2.main/release-and-support.html)

## License

Unless otherwise noted, the original source, scripts, configuration, and documentation use [Apache-2.0](LICENSE). Precompiled vendor libraries are excluded and licensed only for RoboBaton 4P hardware and its supported system software. See [License Scope](LICENSE_SCOPE.md) and [Third-Party Web Notices](web/THIRD_PARTY_NOTICES.txt).
