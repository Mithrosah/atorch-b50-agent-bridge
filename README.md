# ATORCH B50 agent-bridge

炬为（ATORCH）B50 直流功率计的读数代理。`DcTester.exe` 运行时，代理把实时电压、电流、功率写到程序旁边的 `agent-reading.json`，大约每秒 10 次。

本仓库只有代理源码。厂家的 `DcTester.exe`、Qt 运行库和原始 `libusb` 不在这里，请从炬为官网自己下载：

<http://www.atorch.cn/>

在说明书下载里找「B50 手机和电脑软件以及说明书」，解压后使用其中的电脑软件目录。

## 目录要这样放

`build.py` 把上一级目录当作厂家软件目录。克隆或复制后应是：

```text
电脑软件目录/
  DcTester.exe
  libusb-1.0.dll          厂家原来的库，第一次编译前先留着
  agent-bridge/
    bridge.c
    build.py
```

## 编译

需要 Python 3 和 32 位 TinyCC 0.9.27（`tcc-0.9.27-win32-bin`）。

打开 `build.py`，把 `TCC`、`TCC_INC`、`TCC_LIB` 改成你本机的 TinyCC 路径，然后在 `agent-bridge` 目录执行：

```text
python build.py
```

脚本会关掉正在运行的 `DcTester.exe`，编译代理，把厂家的 `libusb-1.0.dll` 备份为 `libusb_orig.dll` 和 `libusb-1.0.original.dll`，再用代理替换 `libusb-1.0.dll`。

不要手改 `bridge.c` 里的 `__TRAMPS__` 和 `__BINDS__`，这两处由 `build.py` 填写。`bridge.c` 必须保持 ASCII。

## 读数

启动 `DcTester.exe` 并连上 B50 后，读软件目录里的 `agent-reading.json`。`ok` 为 `true` 且 `status` 为 `live` 时，`voltage_v`、`current_a`、`power_w` 是当前测量值。`parse` 正常为 `b50-hid`。

`capacity_mah`、`energy_wh`、`temperature_c`、`runtime_s` 目前是 `null`，这几项还没有从 B50 的 USB 报文里确认。

每次打开程序都会从 `waiting` 重新写这个文件。关掉程序后，文件停在最后一帧。

## 恢复厂家原版

先关掉 `DcTester`，再把 `libusb-1.0.original.dll` 复制成 `libusb-1.0.dll`。

## 许可证

本仓库里的代理源码使用 [MIT 许可证](LICENSE)。版权人是 Mithrosah。厂家的 DcTester 程序要单独从炬为官网获取，不在这个许可证里。
