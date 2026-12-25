<p align="center">
  🌐 <strong>语言：</strong>
  <a href="./README.md"><strong>English</strong></a>
  &nbsp;|&nbsp;
  <a href="./README_zh.md"><strong>简体中文（当前）</strong></a>
</p>

# aid：总览

aid 可以授权 iOS 设备并安装 IPA，功能类似爱思助手、鲨漏验机和 3uTools。设备通过 aid-cli auth 完成授权后，再使用 aid-cli install 安装 IPA 时不需要重新输入 Apple ID 密码。

项目主要包含：

- `aid2.dll`：设备配对、授权、IPA 安装和远程授权支持。
- `aid-cli.exe`：设备发现、配置、授权、IPA 安装、SC Info 上传和持续 USB 服务模式。

## aidserv私有化部署

本仓库源码遵循 Apache License 2.0。

社区构建未提供的专业服务和支持型交付，可通过另行约定获得：

- 跨平台移植与集成
- OEM 集成与定制
- 受支持的 `aidserv` 私有化部署
- 年度维护与兼容性更新

这些约定覆盖专业服务、受支持的构建、部署和技术支持，不限制 Apache License 2.0 已授予的权利。

所有使用均须遵守适用法律、Apple 条款，并确保用户有权使用相关账号、设备和 IPA 文件。

联系方式：

- 邮箱：2277695881@qq.com
- QQ：2277695881

## 目录

- [aidserv私有化部署](#aidserv私有化部署)
- [环境要求](#环境要求)
- [配置编译环境](#配置编译环境)
- [编译](#编译)
- [命令行用法](#命令行用法)
- [IPA 分享流程示例](#ipa-分享流程示例)
- [授权测试](#授权测试)
- [安全与隐私](#安全与隐私)
- [主要接口](#主要接口)

## 环境要求

### 运行环境

- Windows 10 或更新版本。
- 桌面版 iTunes 及正在运行的 Apple Mobile Device Service，或 Microsoft Store 版 iTunes / Apple Devices 及正在驻留的 `AppleMobileDeviceProcess.exe`。
- 架构匹配：64 位 Windows 搭配 64 位 Apple 组件时使用 x64 版本；32 位 Windows 搭配 32 位 Apple 组件时使用 x86 版本。不支持在 64 位 Windows 上使用 x86 版本加载 64 位 Apple 组件。

Microsoft Store 版不使用 Apple Mobile Device Service，也不要求 `iTunes.exe` 保持运行；其后台运行组件会自动启动，`aid-cli` 会直接使用该组件。

Windows 不允许未打包的桌面进程直接从 WindowsApps 加载 DLL，因此 `aid-cli` 会把所需的 Store DLL 一次性镜像到 `%LOCALAPPDATA%\aid\runtime` 下按包版本区分的缓存目录。

使用桌面版 iTunes 时，授权速度明显快于 Microsoft Store 版。为了获得更好的使用体验，建议优先使用桌面版 iTunes。

### 源码编译环境

- Visual Studio 2022，包含 C++ 工具链。
- Vcpkg。
- OpenSSL。
- nlohmann-json。
- zlib。

当前公开源码编译说明面向 Windows。Linux、macOS、安卓和 ARM 构建通过跨平台移植或定制交付提供。

## 配置编译环境

克隆并初始化 Vcpkg：

```cmd
git clone https://github.com/microsoft/vcpkg
.\vcpkg\bootstrap-vcpkg.bat
.\vcpkg\vcpkg integrate install
```

当前 Visual Studio 解决方案同时使用动态和静态 Vcpkg 配置。请安装 CLI 使用的 64 位动态包，以及 Release 库使用的静态包：

> Debug 版 CLI 使用动态 Vcpkg 包，Release 版本机库使用静态 Vcpkg 包。

```cmd
.\vcpkg\vcpkg install openssl:x64-windows nlohmann-json:x64-windows zlib:x64-windows
.\vcpkg\vcpkg install openssl:x64-windows-static nlohmann-json:x64-windows-static zlib:x64-windows-static
```

如果使用其他 Vcpkg 安装位置或 triplet，请相应配置 Visual Studio 的 Vcpkg 集成。

### iTunes 下载

- [Windows 64 位版 iTunes（最新非 Microsoft Store 版）](https://www.apple.com/itunes/download/win64)
- [Windows 32 位版 iTunes（最新非 Microsoft Store 版）](https://www.apple.com/itunes/download/win32)
- [Windows 64 位版 iTunes 12.6.5.3（带 App Store）](https://secure-appldnld.apple.com/itunes12/091-33626-20170922-F51D3530-A003-11E7-8324-03D19A97A551/iTunes64Setup.exe)
- [Windows 32 位版 iTunes 12.6.5.3（带 App Store）](https://secure-appldnld.apple.com/itunes12/091-33627-20170922-EF8CB708-9FEF-11E7-8504-92CF9A97A551/iTunesSetup.exe)
- [macOS 64 位版 iTunes 12.6.5.3（带 App Store）](https://secure-appldnld.apple.com/itunes12/091-33628-20170922-EF8F0FE4-9FEF-11E7-B113-91CF9A97A551/iTunes12.6.3.dmg)

> 提示：带 App Store 的 iTunes 12.6.5.3 是最后一个支持下载 IPA 的版本。如需从 iTunes 下载 IPA，请使用此版本。

## 编译

```cmd
git clone --recursive https://github.com/aidserv/aid.git
```

使用 Visual Studio 2022 打开 `aid2.sln`，平台选择 `x64`，然后编译 `Debug` 或 `Release`。

输出目录：

```text
x64\Debug
x64\Release
```

两个输出目录均包含 `aid-cli.exe` 和 `aid2.dll`。Debug 输出还需附带 `zlibd1.dll`；Release 输出无需额外 zlib 运行库。

## 命令行用法

从对应的编译输出目录运行 `aid-cli.exe`。所有命令都支持帮助参数：

```cmd
aid-cli --help
aid-cli <command> --help
```

### 配置

默认配置：

```text
server = http://aid.aidserv.cn
dsid   = 0
```

`dsid = 0` 表示使用服务器配置的默认 DSID。

```cmd
aid-cli config set
aid-cli config set --dsid <dsid>
aid-cli config get
aid-cli config get --server
aid-cli config get --dsid
```

`config set` 不带参数时保存默认 server 和 DSID。

### 查看设备

```cmd
aid-cli device
aid-cli device --wait 5 --json
```

### 配对设备

```cmd
aid-cli pair <udid>
aid-cli pair <udid> --wait 30 --json
```

### 授权设备

不指定 DSID 来源时，使用 config 中的 DSID：

```cmd
aid-cli auth <udid>
```

使用 `0` 选择服务器默认 DSID：

```cmd
aid-cli auth <udid> --dsid 0
```

使用明确的 DSID：

```cmd
aid-cli auth <udid> --dsid <dsid>
```

从 iTunes 的 `Cookies.binarycookies` 读取当前 `X-Dsid`：

```cmd
aid-cli auth <udid> --from-cookie
```

`--dsid` 和 `--from-cookie` 不能同时使用。Cookie 模式要求存在一个唯一有效的 `X-Dsid`，存在多个不同值时不会自动选择。

### 安装 IPA

```cmd
aid-cli install <udid> app.ipa
aid-cli install <udid> app.ipa --wait 30 --json
```

必要时会先执行设备配对。

普通文本模式会显示安装进度，成功后提示到手机上打开已安装的 App；JSON 模式会在结果中包含完成提示。

### 推送授权信息

```cmd
aid-cli push
aid-cli push --server http://aid.aidserv.cn
aid-cli push --json
```

`push` 会上传 SC Info 授权相关文件和主机硬件信息，使用前请阅读[安全与隐私](#安全与隐私)。

推送流程：

- 不会上传 Apple ID 密码。
- 从 `Cookies.binarycookies` 读取完整 `X-Dsid`。
- 从 `SC Info.sidd` 提取 SC Info userID。
- 只有两者低 32 位一致时才继续。
- 上传 `SC Info` 目录下的全部普通文件。
- 上传全部 `HardwareInfo` 信息。

### 服务模式

服务模式会持续监听 USB 设备，并在新设备连接时执行授权：

```cmd
aid-cli service
aid-cli service --auto-pair
aid-cli service --ipa app.ipa
aid-cli service --ipa app.ipa --auto-pair --json
```

未指定 `--ipa` 时，使用 config 中的 DSID。指定 `--ipa` 时，aid-cli 会从 IPA 的 `iTunesMetadata.plist` 读取 DSID：

```text
DSPersonID
    -> DSPersonID 不存在时使用 PurchaserID
    -> 元数据无法读取时使用 config DSID
```

授权成功后会安装同一个 IPA。普通文本模式显示安装进度并提示到手机上打开 App，JSON 模式会在 processed 事件中包含完成提示。按 `Q` 后回车可停止服务。

服务模式的 JSON 事件包括 `started`、`processed` 和 `stopped`；启动和处理事件会包含实际使用的 `dsid` 与 `dsidSource`。

### IPA 分享流程示例

`aid-cli push` 用于共享当前电脑已有的 iTunes 授权信息。分享者使用授权后的 Apple ID 下载 IPA，将 IPA 分享给其他用户，其他用户执行 `aid-cli service` 完成设备授权和安装。

#### 分享者电脑

1. 打开 iTunes，通过【账户】>【登录】登录 Apple ID。
2. 通过【账户】>【对这台电脑授权】完成电脑授权。

![iTunes 对这台电脑授权](docs/images/itunes-authorize-computer.png)

3. 共享当前授权信息：

```cmd
aid-cli push --json
```

如果 `push` 提示账号不一致，请确认 iTunes 登录的是同一个 Apple ID，并且【对这台电脑授权】已成功完成。

4. `push` 成功后，在 iTunes 中使用同一个 Apple ID 下载目标 IPA。
5. 将下载的 IPA 发送给接收用户，分享时不要删除其中的 `iTunesMetadata.plist`。

#### 接收者电脑

接收者只需要共享的 IPA，不需要执行 `push`，也不需要在本机登录分享者的 Apple ID。

1. 将 `aid-cli.exe` 和所需 DLL 放在一个目录，在该目录执行命令，或将该目录加入 `PATH`。
2. 通过 USB 连接 iOS 设备，然后执行：

```cmd
aid-cli service --ipa "path\to\Example.ipa" --auto-pair
```

服务模式会自动授权连接的设备并安装 IPA。按 `Q` 后回车可停止。

## 授权测试

安装完成后，打开对应 App，检查是否要求输入 Apple ID 和密码。

如果需要重新进行首次授权测试，请通过【设置】>【通用】>【传输或还原 iPhone】>【抹掉所有内容和设置】还原设备。该操作仅应在已备份数据的专用测试设备上执行。

## 安全与隐私

- `push` 会上传 SC Info 授权相关文件、DSID 信息和主机硬件标识，请只使用可信服务器。
- 只分享合法取得且有权分享的 IPA。
- 不要公开 SC Info、Cookies、push 请求内容、授权日志或硬件信息转储。
- 分享 JSON 输出前请检查内容，其中可能包含 DSID 和硬件信息。

## 主要接口

公开 C 接口定义在 `aid2/aid2.h`。

```cpp
int DoPair(const char* udid);

AuthorizeReturnStatus AuthorizeDevice(
    const char* udid,
    long long dsid = 0);

bool InstallApplication(
    const char* udid,
    const char* ipaPath);

PushAuthorizeInfoStatus PushAuthorizeInfo(
    PushAuthorizeInfoResult* result);
```

设备操作所需的基础初始化顺序：

```cpp
RegisterConnectCallback(OnDeviceConnect);
RegisterDisconnectCallback(OnDeviceDisconnect);
Setaidserv("http://aid.aidserv.cn");

// 服务器要求双向 TLS 时可选。
// TransferCertificate(rootCert, clientKey, clientCert);

StartListen();
if (AuthorizeDevice(udid, 0) == AuthorizeSuccess) {
    InstallApplication(udid, ipaPath);
}
StopListen();
```

使用远程授权或 `push` 前必须调用 `Setaidserv()` 设置服务器地址。调用设备相关 API 前必须先通过 `StartListen()` 接收设备连接回调。

`push` 不要求启动设备监听：

```cpp
PushAuthorizeInfoResult pushResult{};
PushAuthorizeInfoStatus pushStatus = PushAuthorizeInfo(&pushResult);
```
