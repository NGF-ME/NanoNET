# NanoNET

**Bluetooth PAN networking for the iPod nano 7th generation.**
**为第七代 iPod nano 提供蓝牙 PAN 联网能力。**

[![License: Apache-2.0](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)

[English](#english) · [中文](#中文)

<p align="center"><img src="docs/img/netdemo.png" width="240" alt="Net Demo on iPod nano 7"></p>

---

## English

NanoNET is a resident network service for [NanoApps](https://github.com/nfzerox/NanoApps) on the iPod nano 7th generation (firmware 1.1.2). It takes over the iPod's Bluetooth controller, connects to a phone or computer that shares its internet connection over **Bluetooth PAN** (tethering), and gives every app on the iPod TCP, TLS and HTTP(S) through one small C API.

- **One service, shared by every app.** The first app that needs the network loads NanoNET. It keeps running after that app exits; later apps reuse the same connection.
- **Bluetooth PAN client.** Inquiry, Secure Simple Pairing, SDP lookup of the NAP service, BNEP, DHCP, and automatic reconnection to the last phone. Link keys are stored on the iPod.
- **Async HTTP(S) for apps.** You post a request from the UI task and poll it every frame. No threads are needed in your app.
- **Stream API for resident services.** Blocking sockets, TLS 1.2 with session resumption, and an HTTP/1.1 client with chunked bodies, redirects and `Range`.
- **Stable C ABI.** A versioned function table that only grows. A client built for version N runs on any service whose version is N or newer.
- **Built-in tools.** A settings app (**BT PAN**), an example client (**Net Demo**), and a shared log ring.

### Requirements

- An iPod nano 7th generation running firmware 1.1.2 (39A10023) with NanoApps installed. NanoNET patches pointers inside that exact firmware build; other firmware versions are not supported.
- **Bluetooth turned on** in the iPod's Settings. NanoNET borrows the controller from the OS Bluetooth stack while it is in use.
- A phone or computer that offers Bluetooth PAN/NAP ("Bluetooth tethering" on Android, Bluetooth Internet Sharing on macOS).
  - Tested with an Android phone (Sony Xperia 1 V).
  - Other NAP peers should work but are untested.

### Install

1. Download `NanoNET-<version>.zip` from the [Releases](../../releases/latest) page and unzip it.
2. Copy its `Library` and `Apps` folders to the top level of the iPod's disk. Merge them with the existing folders.
3. Eject the iPod. **BT PAN** and **Net Demo** appear on the Home Screen.

Upgrading from an older NanoNET: restart the iPod after copying the files. A running service is replaced only at the next boot.

### Connect

1. On the phone, turn on Bluetooth tethering and keep its Bluetooth screen open so it is discoverable.
2. On the iPod, open **BT PAN** and tap **Scan**, then tap your phone in the list.
3. Confirm the pairing prompt on the phone. The iPod accepts the numeric comparison automatically.
4. The status turns green and shows **Online** with an IP address. From then on, **Reconnect** (or any app calling `bt_auto_connect`) reconnects to the same phone.

Long-press a device in the list to forget its pairing. Tap the list icon to view the live log.

### Use it from your app

Add `include/` and `client/` to your NanoApps app and link `client/nanonet_client.c`:

```c
#include "nanonet_client.h"

static nanonet_api_t *net;
static int req;

void lv_app_main(void)
{
    nanonet_app_heap_init();
    const char *err;
    net = nanonet_connect(&err);          /* finds or loads the service */
    if (!net) { /* show err */ return; }
    net->bt_auto_connect();               /* reconnect to the last PAN peer */
    req = net->req_http("GET", "https://www.example.com/", NULL, NULL, 0, NULL);
    hb_lv_set_frame_cb(on_frame);
}

static void on_frame(void)                /* UI task, every frame */
{
    const char *body; uint32_t len; int status;
    if (req > 0 && net->req_poll(req, &body, &len, &status) >= NN_REQ_DONE) {
        /* DONE: status is the HTTP code; FAILED: status is an NN_ERR_* */
        net->req_free(req);
        req = 0;
    }
}
```

See [docs/API.md](docs/API.md) for the full reference and calling rules, and [examples/netdemo](examples/netdemo/netdemo.c) for a complete app.

### Build from source

You need `arm-none-eabi-gcc`, Python 3 and git.

```sh
python3 tools/fetch_deps.py                      # pinned third-party sources -> third_party/,
                                                 # applies patches/btstack-skip-hci-reset.patch
python3 third_party/NanoApps/start setup         # NanoApps' Python env (Pillow, pyelftools) + pinned LVGL
make                                             # service + BT PAN + Net Demo
make dist                                        # packages/: device layout, zip and SDK zip
```

- **Where third-party sources live.** The build looks for them in `NanoNET/third_party/` first, then in `../third_party/`. Pass `TP=/path/to/third_party` to use another folder.
- **Pinned versions.** `deps.txt` pins every dependency to an exact commit.
- **btstack patch.** The build stops with the fix command if btstack lacks the NanoNET patch.
- **Reproducible output.** Builds strip local paths (`-ffile-prefix-map`), so the same sources give byte-identical images on any machine.

Outputs:

| File | What |
|---|---|
| `service/build/nanonet.hbapp` | the service (goes to `/Library/NanoNet/` on the iPod) |
| `apps/btpan/build/btpan.hbapp` | BT PAN settings app |
| `examples/netdemo/build/netdemo.hbapp` | Net Demo |
| `packages/NanoNET-<version>/` | ready-to-copy device layout |
| `packages/sdk/` | `nanonet.h` + `client/` for app developers (also zipped as `NanoNET-sdk-<version>.zip`) |

To build your own app or service against NanoNET, include `platform/mk/nano.mk` from your Makefile. `apps/btpan/Makefile` is an 8-line example.

### Layout

```
NanoNET/
├── include/nanonet.h        public API (the only header clients need)
├── client/                  nanonet_connect() and an app-heap helper
├── service/                 the service image: btstack + lwIP + mbedTLS + HTTP
│   └── src/{bt,net,tls,http}, req.c (async requests), main.c (API table)
├── apps/btpan/              BT PAN settings app
├── examples/netdemo/        minimal client app
├── platform/                build rules (mk/), minimal libc, OS glue (os/), LVGL config
├── patches/                 patches applied to third-party sources
├── deps.txt                 pinned third-party commits
├── docs/                    API.md, ARCHITECTURE.md
├── tools/                   fetch_deps.py, dist.py
├── LICENSE, NOTICE         Apache-2.0
└── THIRD_PARTY_LICENSES.md  licenses of bundled third-party code
```

### Limitations

- **TLS certificates are not verified.** There is no CA store on the device. Connections are encrypted but not authenticated, so do not send secrets over networks you do not trust.
- **Firmware 1.1.2 only.** The Bluetooth transport hooks and several OS entry points are fixed addresses in that build.
- **While NanoNET holds the controller, the OS cannot use Bluetooth.** That includes Bluetooth headphones. `bt_stop()` releases it; toggle Bluetooth in Settings afterwards.
- **Known issue: USB disk mode while NanoNET holds Bluetooth.** If the iPod enters disk mode (connected to a computer, syncing) and an app is opened afterwards, the OS restarts its Bluetooth stack. NanoNET still holds the controller at that point, and the iPod freezes. Until this is fixed, restart the iPod after using it as a disk.
- **Resources are shared.** All clients together get 6 sockets, 16 async request slots and 2 request workers. Responses are capped at 4 MiB (256 KiB by default).
- **Cancelling is not always instant.** A cancelled request stops within about 250 ms while it waits for data. DNS lookup and the TCP connect still run until they finish or time out.
- **HTTP is basic.** IPv4 only, HTTP/1.1, `Connection: close`, no proxy support.

### License

NanoNET's own code is licensed under the [Apache License 2.0](LICENSE). See [NOTICE](NOTICE).

Exception: `service/src/net/bnep_lwip.c` and `bnep_lwip.h` are BlueKitchen files and stay under the btstack license.

Third-party components keep their own licenses. Their full texts are in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md), and release packages include that file.

| Component | License | Note |
|---|---|---|
| [btstack](https://github.com/bluekitchen/btstack) 1.8 | BlueKitchen license | **Non-commercial use only.** Commercial use needs a license from BlueKitchen. |
| [lwIP](https://savannah.nongnu.org/projects/lwip/) 2.2.2 | BSD-3-Clause | |
| [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) 3.6.2 | Apache-2.0 OR GPL-2.0-or-later | |
| [NanoApps](https://github.com/nfzerox/NanoApps) | MIT | |
| [tlsf](https://github.com/mattconte/tlsf) | BSD | |
| [printf](https://github.com/eyalroz/printf) | MIT | |

Because NanoNET links btstack, **binaries of NanoNET may only be used and redistributed for non-commercial purposes** unless you obtain a commercial btstack license. The Apache-2.0 license of NanoNET's own source code does not change this.

This project is not affiliated with or endorsed by Apple. iPod is a trademark of Apple Inc.

---

## 中文

NanoNET 是一个常驻的网络服务，运行在第七代 iPod nano（固件 1.1.2）上的 [NanoApps](https://github.com/nfzerox/NanoApps) 中。它接管 iPod 的蓝牙控制器，通过 **蓝牙 PAN**（蓝牙网络共享）连接手机或电脑来上网，再通过一套精简的 C 接口，把 TCP、TLS 和 HTTP(S) 提供给 iPod 上的所有 app。

- **一个服务，所有 app 共用。** 第一个需要联网的 app 会加载 NanoNET。这个 app 退出后服务继续运行，之后打开的 app 直接复用同一条连接。
- **蓝牙 PAN 客户端。** 支持设备扫描、SSP 安全配对、SDP 查找 NAP 服务、BNEP、DHCP，并能自动重连上一次连接的手机。配对密钥保存在 iPod 上。
- **给 app 用的异步 HTTP(S) 请求。** 在界面线程里提交请求，每一帧查询一次结果即可，app 不需要自己开线程。
- **给常驻服务用的流式接口。** 提供阻塞式套接字、支持会话复用的 TLS 1.2，以及支持分块传输、重定向和 `Range` 的 HTTP/1.1 客户端。
- **稳定的 C ABI。** 接口是一张带版本号的函数表，只往后追加。按 N 版编译的客户端，可以在 N 版及以上的服务上运行。
- **附带工具。** 一个设置 app（**BT PAN**）、一个示例客户端（**Net Demo**），以及一个共享日志缓冲区。

### 运行要求

- 安装了 NanoApps、固件为 1.1.2（39A10023）的第七代 iPod nano。NanoNET 修改的是这个固件版本里固定位置的指针，不支持其他固件版本。
- iPod 的 **设置里要打开蓝牙**。NanoNET 使用期间会从系统蓝牙栈借用控制器。
- 一台支持蓝牙 PAN/NAP 的手机或电脑（Android 的“蓝牙网络共享”，或 macOS 的蓝牙互联网共享）。
  - 已在一台 Android 手机（Sony Xperia 1 V）上测试通过。
  - 其他支持 NAP 的设备理论上也能用，但未经测试。

### 安装

1. 从 [Releases](../../releases/latest) 页面下载 `NanoNET-<版本>.zip` 并解压。
2. 把其中的 `Library` 和 `Apps` 文件夹复制到 iPod 磁盘的根目录，与已有的同名文件夹合并。
3. 推出 iPod。主屏幕上会出现 **BT PAN** 和 **Net Demo**。

从旧版 NanoNET 升级时，复制完文件后请重启 iPod：正在运行的服务要到下次开机才会换成新版本。

### 连接

1. 在手机上打开蓝牙网络共享，并停留在蓝牙设置页面，让手机保持可被发现。
2. 在 iPod 上打开 **BT PAN**，点 **Scan**，然后在列表里点你的手机。
3. 在手机上确认配对。iPod 一端会自动确认配对码。
4. 状态变绿并显示 **Online** 和 IP 地址，就表示连上了。之后点 **Reconnect**（或任何调用 `bt_auto_connect` 的 app）都会自动重连这台手机。

在列表里长按某台设备可以删除它的配对记录；点列表图标可以查看实时日志。

### 在自己的 app 里使用

把 `include/` 和 `client/` 加进你的 NanoApps app，并一起编译 `client/nanonet_client.c`。示例代码见上方英文部分的 [Use it from your app](#use-it-from-your-app)。

使用规则：

- 蓝牙控制、状态查询和异步请求接口（`req_*`）都不会阻塞，可以在界面线程里直接调用。
- 流式接口（`sock_*`、`tls_*`、`http_*`）会阻塞，只能在常驻代码自己的工作线程里调用。app 退出时代码会被卸载，所以 app 应该用 `req_*`。
- NanoNET 返回的内存（如 `http_read_all` 的结果）要用 `api->mem_free` 释放，不能用你自己的 `free()`。

完整接口说明见 [docs/API.md](docs/API.md)，完整示例见 [examples/netdemo](examples/netdemo/netdemo.c)。

### 从源码构建

需要 `arm-none-eabi-gcc`、Python 3 和 git。

```sh
python3 tools/fetch_deps.py                      # 按固定版本拉取第三方源码到 third_party/，并打上 btstack 补丁
python3 third_party/NanoApps/start setup         # NanoApps 的 Python 环境（含 Pillow、pyelftools）和固定版本的 LVGL
make                                             # 服务 + BT PAN + Net Demo
make dist                                        # 在 packages/ 下生成安装目录、zip 和 SDK zip
```

- **第三方源码的位置。** 构建时先找 `NanoNET/third_party/`，再找 `../third_party/`；也可以用 `TP=/path/to/third_party` 指定。
- **固定版本。** `deps.txt` 把每个依赖固定到具体的提交号。
- **btstack 补丁。** btstack 没打补丁时，构建会直接报错，并给出修复命令。
- **可复现的构建结果。** 编译时去掉了本机路径，同样的源码在任何机器上构建出的文件都完全一致。

自己的 app 或服务要基于 NanoNET 构建时，在 Makefile 里 include `platform/mk/nano.mk` 即可，可参考只有 8 行的 `apps/btpan/Makefile`。

### 已知限制

- **TLS 不校验服务器证书。** 设备上没有 CA 证书库，连接是加密的，但不能确认对方身份。不要在不信任的网络上传输敏感信息。
- **只支持固件 1.1.2。** 蓝牙传输层的挂钩点和若干系统函数都是该版本固件里的固定地址。
- **NanoNET 占用蓝牙控制器期间，系统自身无法使用蓝牙**（包括蓝牙耳机）。调用 `bt_stop()` 可以释放控制器，之后在设置里关开一次蓝牙即可恢复。
- **已知问题：NanoNET 占用蓝牙期间进入 USB 磁盘模式。** 如果 iPod 进入了磁盘模式（连接电脑、同步），之后再打开 app，系统会重启自己的蓝牙栈。这时控制器仍被 NanoNET 占着，iPod 会卡死。修复之前，用作磁盘后请先重启 iPod。
- **资源由所有使用方共享。** 一共 6 个连接、16 个异步请求槽位、2 个请求处理线程。响应上限为 4 MiB（默认 256 KiB）。
- **取消请求不一定立即生效。** 请求在等待数据时，取消后约 250 毫秒内停止；DNS 查询和 TCP 建连则会一直进行到完成或超时。
- **HTTP 功能比较基础。** 只支持 IPv4 和 HTTP/1.1，固定使用 `Connection: close`，不支持代理。

### 许可

NanoNET 自身代码采用 [Apache License 2.0](LICENSE) 许可，另见 [NOTICE](NOTICE)。

例外：`service/src/net/bnep_lwip.c` 和 `bnep_lwip.h` 是 BlueKitchen 的文件，仍沿用 btstack 的许可证。

第三方组件沿用各自的许可证，列表见上方英文部分的表格，全文见 [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)（发布包里也附带了这个文件）。

特别注意：btstack 的许可证**只允许非商业用途**。因此除非另行取得 btstack 的商业授权，NanoNET 的二进制文件只能用于非商业目的，也只能以非商业方式再分发。NanoNET 源码采用 Apache-2.0，并不改变这一点。

本项目与 Apple 无关，也未获得 Apple 的认可。iPod 是 Apple Inc. 的商标。
