# ATORCH B50 agent-bridge

[中文](#中文) · [English](#english)

## 中文

炬为（ATORCH）B50 直流功率计的读数代理。`DcTester.exe` 运行时，代理把实时电压、电流、功率写到程序旁边的 `agent-reading.json`，大约每秒 10 次。

本仓库只有代理源码。厂家的 `DcTester.exe`、Qt 运行库和原始 `libusb` 不在这里，请从炬为官网自己下载：

<http://www.atorch.cn/>

在说明书下载里找「B50 手机和电脑软件以及说明书」，解压后使用其中的电脑软件目录。

### 目录要这样放

`build.py` 把上一级目录当作厂家软件目录。克隆或复制后应是：

```text
电脑软件目录/
  DcTester.exe
  libusb-1.0.dll          厂家原来的库，第一次编译前先留着
  agent-bridge/
    bridge.c
    build.py
```

### 编译

需要 Python 3 和 32 位 TinyCC 0.9.27（`tcc-0.9.27-win32-bin`）。

打开 `build.py`，把 `TCC`、`TCC_INC`、`TCC_LIB` 改成你本机的 TinyCC 路径，然后在 `agent-bridge` 目录执行：

```text
python build.py
```

脚本会关掉正在运行的 `DcTester.exe`，编译代理，把厂家的 `libusb-1.0.dll` 备份为 `libusb_orig.dll` 和 `libusb-1.0.original.dll`，再用代理替换 `libusb-1.0.dll`。

不要手改 `bridge.c` 里的 `__TRAMPS__` 和 `__BINDS__`，这两处由 `build.py` 填写。`bridge.c` 必须保持 ASCII。

### 读数

启动 `DcTester.exe` 并连上 B50 后，读软件目录里的 `agent-reading.json`。`ok` 为 `true` 且 `status` 为 `live` 时，`voltage_v`、`current_a`、`power_w` 是当前测量值。`parse` 正常为 `b50-hid`。

`capacity_mah`、`energy_wh`、`temperature_c`、`runtime_s` 目前是 `null`，这几项还没有从 B50 的 USB 报文里确认。

每次打开程序都会从 `waiting` 重新写这个文件。关掉程序后，文件停在最后一帧。

### 恢复厂家原版

先关掉 `DcTester`，再把 `libusb-1.0.original.dll` 复制成 `libusb-1.0.dll`。

### 许可证

本仓库里的代理源码使用 [MIT 许可证](LICENSE)。版权人是 Mithrosah。厂家的 DcTester 程序要单独从炬为官网获取，不在这个许可证里。

## English

A reading proxy for the ATORCH (炬为) B50 DC power meter. While `DcTester.exe` is running, the proxy writes live voltage, current, and power to `agent-reading.json` beside the program, about ten times a second.

This repository contains only the proxy source. The vendor's `DcTester.exe`, Qt runtime libraries, and original `libusb` are not included. Download them from the ATORCH site:

<http://www.atorch.cn/>

In the manual downloads, look for the B50 phone-and-PC software package, unzip it, and use the PC application folder inside.

### Where to put this folder

`build.py` treats the parent directory as the vendor application folder. After you clone or copy it, the layout should be:

```text
PC application folder/
  DcTester.exe
  libusb-1.0.dll          the original vendor library; leave it in place before the first build
  agent-bridge/
    bridge.c
    build.py
```

### Build

You need Python 3 and 32-bit TinyCC 0.9.27 (`tcc-0.9.27-win32-bin`).

In `build.py`, set `TCC`, `TCC_INC`, and `TCC_LIB` to your TinyCC paths, then run this from the `agent-bridge` directory:

```text
python build.py
```

The script closes a running `DcTester.exe`, builds the proxy, saves the vendor `libusb-1.0.dll` as `libusb_orig.dll` and `libusb-1.0.original.dll`, and replaces `libusb-1.0.dll` with the proxy.

Do not edit `__TRAMPS__` or `__BINDS__` in `bridge.c`. `build.py` fills those in. `bridge.c` must stay ASCII.

### Readings

Start `DcTester.exe` and connect the B50, then read `agent-reading.json` in the application folder. When `ok` is `true` and `status` is `live`, `voltage_v`, `current_a`, and `power_w` are the current measurements. `parse` should be `b50-hid`.

`capacity_mah`, `energy_wh`, `temperature_c`, and `runtime_s` are `null`. Those values have not been confirmed in the B50 USB packets.

Each launch rewrites the file, starting from `waiting`. After you close the program, the file stays on the last frame.

### Restore the vendor build

Close `DcTester`, then copy `libusb-1.0.original.dll` over `libusb-1.0.dll`.

### License

The proxy source in this repository is under the [MIT License](LICENSE). The copyright holder is Mithrosah. The vendor DcTester program comes separately from the ATORCH website and is not covered by this license.
