# RoboBaton 4P non-ROS Demo

[中文](README.md) · [English documentation](https://4p-doc-en.readthedocs.io/en/4pv2.main/)

X5 examples for SC132 four-camera capture, RTSP, ICM-42670-P IMU, UART, and SocketCAN. The V2 main branch is `V2_main`. Wiring, deployment, parameters, recording, APIs, and troubleshooting are maintained in the public documentation repository [4P_doc](https://github.com/Hessian-matrix/4P_doc/tree/V2_main).

## Repository Contents

- `demo/`: complete X5 runtime package with `sensor_demo`, `cam_demo`, `mosaic_rtsp_demo`, `imu_reader_demo`, `serial_port_demo`, and `can_demo`.
- `src/`, `include/`, `lib/`, `config/`: example sources, public headers, matching prebuilt libraries, and default configuration.
- `scripts/`: build, packaging, and runtime verification entry points.
- [`scripts/env_setup/x5_usb/`](scripts/env_setup/x5_usb/): public system USB manager and four-camera UVC sources, standalone build, and offline-image installer.

This repository builds user-side examples, not the underlying runtime libraries. Keep sources, headers, libraries, and configuration matched. Deploy the complete runtime package, preserving symbolic links; do not replace individual `.so` files.

`demo/` is the complete non-ROS runtime package. Use the matching V2 system; updating the application alone does not update the system.

Use the full Git checkout specified in the delivery inventory, keeping its sources and `demo/` together. Do not switch to another revision for verification or rely on `VERSION` alone. From the repository root, run:

```bash
sha256sum demo/manifest.sha256
python3 scripts/verify_runtime_package.py demo --portable
```

Compare the first result with the manifest digest supplied independently by the publisher. The second command checks provenance, source inputs, payload, symlinks, ELF and ABI without requiring the original toolchain. A nonempty `repository_states.runtime_source.status` in `demo/runtime-provenance.json` identifies a working-tree build. Even if verification passes, it is only a candidate.

Web recording to a TF card and safe ejection require the matching system's automount service. Replacing `demo/` alone does not install it. If the card is unavailable, recording does not fall back to eMMC.

## Getting Started

System image download: [4P_V2.0.0_image.tar.gz](https://www.hessian-matrix.com/wp-content/uploads/2026/automaticupdates/4P_V2.0.0_image.tar.gz). Back up data and confirm supported hardware and the publisher's SHA-256 per [System Flashing](https://4p-doc-en.readthedocs.io/en/4pv2.main/ops/system-flashing.html) before flashing; the supplied preinstalled system does not require reflashing.

Before deployment, check the delivery inventory for a matching system image and runtime package. Do not rely on the filename alone.

Prepare the device and runtime package using [First Power-On](https://4p-doc-en.readthedocs.io/en/4pv2.main/getting-started/first-boot.html) and [Deployment, Upgrade, and Rollback](https://4p-doc-en.readthedocs.io/en/4pv2.main/development/deployment-and-upgrade.html), then run on X5:

```bash
cd /root/demo
./sensor_demo --version

./sensor_demo
```

Press `Ctrl+C` to stop normally. Keep `cam-service` running and do not run multiple camera applications concurrently. See [non-ROS Demo Usage](https://4p-doc-en.readthedocs.io/en/4pv2.main/usage/non-ros-demo.html) for other examples and complete parameters.

The camera uses `official` timestamps and the IMU uses `host` timestamps by default, with an IMU sample rate of `800Hz`. Browser preview and automatic exposure are on by default; RTSP is off. See [non-ROS Usage](https://4p-doc-en.readthedocs.io/en/4pv2.main/usage/non-ros-demo.html) for configuration and timestamp semantics.

The runtime supports `./start_sensor_demo.sh stop` for a graceful stop, `./start_sensor_demo.sh restart` to restart in the background with the packaged YAML configuration, and `./start_sensor_demo.sh status` to check runtime and autostart status. Confirm recording has finalized before starting another acquisition application. See [Stop, Restart, and Boot Autostart](https://4p-doc-en.readthedocs.io/en/4pv2.main/usage/non-ros-demo.html#non-ros-autostart).

### LAN Video and Six-Axis Preview

Open `http://<device-ip>/` on the same trusted LAN to preview four H.264 streams, view IMU data, and control recording. The dashboard has no authentication; do not expose it to the internet or other untrusted networks. See [non-ROS Demo Usage](https://4p-doc-en.readthedocs.io/en/4pv2.main/usage/non-ros-demo.html) for preview, attitude calibration, and RTSP configuration.

Start and stop Web-created bag or MP4 sessions from the page. For MP4 started through CLI/YAML, exit the application normally rather than stopping the session early from the page. See [Saving Data](https://4p-doc-en.readthedocs.io/en/4pv2.main/usage/save-data-guide.html) for recording and output checks.

### USB Camera Source and Rebuilds

Four-camera UVC is built separately. Rebuilding `sensor_demo` or other mosaic examples does not update it. See the [USB Usage and Development Guide](https://4p-doc-en.readthedocs.io/en/4pv2.main/usage/usb-gadget-switch.html#usb-uvc-development) for commands, the required SDK, and offline installation.

## Documentation

- [Source Builds and Runtime Verification](https://4p-doc-en.readthedocs.io/en/4pv2.main/development/open-source-build.html)
- [Data Persistence](https://4p-doc-en.readthedocs.io/en/4pv2.main/usage/save-data-guide.html)
- [Data Contracts](https://4p-doc-en.readthedocs.io/en/4pv2.main/development/data-contracts.html) · [API Reference](https://4p-doc-en.readthedocs.io/en/4pv2.main/development/api-reference.html)
- [Hardware and Safety](https://4p-doc-en.readthedocs.io/en/4pv2.main/getting-started/hardware-and-safety.html)
- [Troubleshooting](https://4p-doc-en.readthedocs.io/en/4pv2.main/troubleshooting.html)
- [Versions, Known Limitations, and Support](https://4p-doc-en.readthedocs.io/en/4pv2.main/release-and-support.html)

See this repository's [LICENSE](LICENSE) and public release notes for licensing and third-party components.

## Independent FSYNC diagnostics

FSYNC diagnostics are separate from sample timestamps and do not associate camera frames. Use `--imu-fsync-diagnostics off` to disable them. See [Data Contracts](https://4p-doc-en.readthedocs.io/en/4pv2.main/development/data-contracts.html#independent-fsync-diagnostics) for configuration and output fields.
