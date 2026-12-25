<p align="center">
  🌐 <strong>Language:</strong>
  <a href="./README.md"><strong>English (current)</strong></a>
  &nbsp;|&nbsp;
  <a href="./README_zh.md"><strong>简体中文</strong></a>
</p>

# aid: Overview

aid authorizes iOS devices and installs IPA files. It provides functionality similar to i4Tools (AiSi Assistant), ShaLou device inspector, and 3uTools. After a device has been authorized with aid2, installing an IPA through aid2 does not require the Apple ID password again.

The project includes:

- `aid2.dll`: device pairing, authorization, IPA installation, and remote authorization support.
- `aid-cli.exe`: command-line access to device discovery, configuration, authorization, IPA installation, SC Info upload, and continuous USB service mode.

## aidserv Private Deployment

The source code in this repository is licensed under the Apache License 2.0.

Additional professional services and supported deliverables that are not provided by the community build can be arranged separately:

- Cross-platform ports and integration
- OEM integration and customization
- Supported private deployment of `aidserv`
- Annual maintenance and compatibility updates

These arrangements cover services, supported builds, deployment, and technical support. They do not restrict rights granted by the Apache License 2.0.

All use must comply with applicable law, Apple terms, and the user's authorization to use the relevant accounts, devices, and IPA files.

Contact:

- Email: 2277695881@qq.com
- QQ: 2277695881

## Contents

- [aidserv Private Deployment](#aidserv-private-deployment)
- [Requirements](#requirements)
- [Build Environment](#build-environment)
- [Build](#build)
- [Command-Line Usage](#command-line-usage)
- [IPA Sharing Workflow Example](#ipa-sharing-workflow-example)
- [Authorization Testing](#authorization-testing)
- [Security and Privacy](#security-and-privacy)
- [Main API](#main-api)

## Requirements

### Runtime

- Windows 10 or later.
- Desktop iTunes with a running Apple Mobile Device Service, or Microsoft Store iTunes / Apple Devices with its background `AppleMobileDeviceProcess.exe` running.
- Matching architecture: use the x64 build on 64-bit Windows with 64-bit Apple components, or the x86 build on 32-bit Windows with 32-bit Apple components. Running the x86 build against 64-bit Apple components is not supported.

Microsoft Store installations do not use Apple Mobile Device Service or require `iTunes.exe` to stay open. Their background runtime starts automatically and `aid-cli` uses it directly.

Because Windows does not permit an unpackaged desktop process to load DLLs directly from WindowsApps, the required Store DLLs are mirrored once to a version-specific cache under `%LOCALAPPDATA%\aid\runtime`.

Authorization is significantly faster with desktop iTunes than with the Microsoft Store version. For the best experience, we recommend using desktop iTunes.

### Build from source

- Visual Studio 2022 with C++.
- Vcpkg.
- OpenSSL.
- nlohmann-json.
- zlib.

The public source-build instructions target Windows. Linux, macOS, Android, and ARM builds are provided through cross-platform porting or custom delivery.

## Build Environment

Clone and bootstrap Vcpkg:

```cmd
git clone https://github.com/microsoft/vcpkg
.\vcpkg\bootstrap-vcpkg.bat
.\vcpkg\vcpkg integrate install
```

The current Visual Studio solution uses both dynamic and static package configurations. Install the 64-bit dynamic packages used by the CLI and the static packages used by the release library:

> The Debug CLI uses dynamic Vcpkg packages. The Release native library uses static Vcpkg packages.

```cmd
.\vcpkg\vcpkg install openssl:x64-windows nlohmann-json:x64-windows zlib:x64-windows
.\vcpkg\vcpkg install openssl:x64-windows-static nlohmann-json:x64-windows-static zlib:x64-windows-static
```

If you use another Vcpkg location or triplet, configure the Visual Studio vcpkg integration accordingly.

### iTunes downloads

- [iTunes for 64-bit Windows (latest non-Microsoft Store version)](https://www.apple.com/itunes/download/win64)
- [iTunes for 32-bit Windows (latest non-Microsoft Store version)](https://www.apple.com/itunes/download/win32)
- [iTunes 12.6.5.3 with App Store for 64-bit Windows](https://secure-appldnld.apple.com/itunes12/091-33626-20170922-F51D3530-A003-11E7-8324-03D19A97A551/iTunes64Setup.exe)
- [iTunes 12.6.5.3 with App Store for 32-bit Windows](https://secure-appldnld.apple.com/itunes12/091-33627-20170922-EF8CB708-9FEF-11E7-8504-92CF9A97A551/iTunesSetup.exe)
- [iTunes 12.6.5.3 with App Store for 64-bit macOS](https://secure-appldnld.apple.com/itunes12/091-33628-20170922-EF8F0FE4-9FEF-11E7-B113-91CF9A97A551/iTunes12.6.3.dmg)

> Note: iTunes 12.6.5.3 with App Store is the last version that supports downloading IPA files. Use this version if you need to download IPAs from iTunes.

## Build

```cmd
git clone --recursive https://github.com/aidserv/aid.git
```

Open `aid2.sln` in Visual Studio 2022, select `x64`, then build `Debug` or `Release`.

The output is written to:

```text
x64\Debug
x64\Release
```

Both directories contain `aid-cli.exe` and `aid2.dll`. The Debug output also requires `zlibd1.dll`; the Release output requires no additional zlib runtime DLL.

## Command-Line Usage

Run `aid-cli.exe` from the selected build output directory. Use `--help` with any command for its current options:

```cmd
aid-cli --help
aid-cli <command> --help
```

### Configuration

Default configuration:

```text
server = http://aid.aidserv.cn
dsid   = 0
```

`dsid = 0` means that the server selects its configured default DSID.

```cmd
aid-cli config set
aid-cli config set --dsid <dsid>
aid-cli config get
aid-cli config get --server
aid-cli config get --dsid
```

Calling `config set` without options saves the default server and DSID.

### List devices

```cmd
aid-cli device
aid-cli device --wait 5 --json
```

### Pair a device

```cmd
aid-cli pair <udid>
aid-cli pair <udid> --wait 30 --json
```

### Authorize a device

Without an explicit source, the configured DSID is used:

```cmd
aid-cli auth <udid>
```

Use `0` to select the server's default DSID:

```cmd
aid-cli auth <udid> --dsid 0
```

Use an explicit DSID:

```cmd
aid-cli auth <udid> --dsid <dsid>
```

Read the current iTunes `X-Dsid` from `Cookies.binarycookies`:

```cmd
aid-cli auth <udid> --from-cookie
```

`--dsid` and `--from-cookie` are mutually exclusive. Cookie mode requires one unique valid `X-Dsid`; multiple different values are rejected.

### Install an IPA

```cmd
aid-cli install <udid> app.ipa
aid-cli install <udid> app.ipa --wait 30 --json
```

The device is paired first when necessary.

In normal text mode, installation progress is displayed and a success message asks you to open the installed app on the phone. JSON mode reports the completion message in the result.

### Push authorization data

```cmd
aid-cli push
aid-cli push --server http://aid.aidserv.cn
aid-cli push --json
```

Push uploads authorization-related SC Info files and host hardware information. Review [Security and Privacy](#security-and-privacy) before use.

Push mode:

- Does not upload the Apple ID password.
- Reads the complete `X-Dsid` from `Cookies.binarycookies`.
- Extracts the SC Info userID from `SC Info.sidd`.
- Continues only when the low 32 bits match.
- Uploads every regular file under `SC Info`.
- Uploads all `HardwareInfo` values.

### Service mode

Service mode continuously monitors USB devices and authorizes each newly connected device:

```cmd
aid-cli service
aid-cli service --auto-pair
aid-cli service --ipa app.ipa
aid-cli service --ipa app.ipa --auto-pair --json
```

Without `--ipa`, authorization uses the configured DSID. With `--ipa`, aid-cli reads `iTunesMetadata.plist` from the IPA:

```text
DSPersonID
    -> PurchaserID when DSPersonID is absent
    -> configured DSID when the metadata cannot be read
```

The IPA is installed after each successful authorization. Text mode displays installation progress and prompts you to open the app; JSON mode includes the completion message in the processed event. Press `Q` then Enter to stop the service.

Common service JSON events include `started`, `processed`, and `stopped`. Started and processed events report the effective `dsid` and `dsidSource`.

### IPA sharing workflow example

`aid-cli push` shares the authorization information of the current computer. A user can download an IPA with the authorized Apple ID, share that IPA with another computer, and let the other computer use `aid-cli service` to authorize and install it.

#### Sharing computer

1. Open iTunes and sign in from `Account` > `Sign In`.
2. Authorize this computer from `Account` > `Authorize This Computer`.

![Authorize this computer in iTunes](docs/images/itunes-authorize-computer.png)

3. Share the current authorization information:

```cmd
aid-cli push --json
```

If `push` reports an account mismatch, verify that iTunes is signed in to the same Apple ID and that `Authorize This Computer` completed successfully.

4. After `push` succeeds, download the target IPA from iTunes with the same Apple ID.
5. Send the downloaded IPA to the receiving user without removing `iTunesMetadata.plist`.

#### Receiving computer

The receiving user only needs the shared IPA. They do not need to run `push` or sign in to the source Apple ID locally.

1. Place `aid-cli.exe` and its required DLLs in a directory, then run the commands from that directory or add it to `PATH`.
2. Connect the iOS device by USB and run:

```cmd
aid-cli service --ipa "path\to\Example.ipa" --auto-pair
```

Service mode automatically authorizes the connected device and installs the IPA. Press `Q` and Enter to stop.

## Authorization Testing

After installing an app, open it on the device and check whether it requests an Apple ID and password.

To repeat a first-time authorization test, erase the device through **Settings** > **General** > **Transfer or Reset iPhone** > **Erase All Content and Settings**. Perform this only on a dedicated test device after taking a backup.

## Security and Privacy

- `push` transmits authorization-related SC Info files, DSID information, and host hardware identifiers. Use a trusted server.
- Share only IPA files that you lawfully acquired and are authorized to distribute.
- Do not publish SC Info, Cookies, push payloads, authorization logs, or hardware dumps.
- Review JSON output before sharing it because it may contain DSID and hardware information.

## Main API

The public C API is declared in `aid2/aid2.h`.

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

Required initialization for device operations:

```cpp
RegisterConnectCallback(OnDeviceConnect);
RegisterDisconnectCallback(OnDeviceDisconnect);
Setaidserv("http://aid.aidserv.cn");

// Optional for server configurations that require mutual TLS.
// TransferCertificate(rootCert, clientKey, clientCert);

StartListen();
if (AuthorizeDevice(udid, 0) == AuthorizeSuccess) {
    InstallApplication(udid, ipaPath);
}
StopListen();
```

`Setaidserv()` must be called before authorization or push operations that use the remote server. `StartListen()` is required to receive device connection callbacks before using the device APIs.

Push can be called without starting the device listener:

```cpp
PushAuthorizeInfoResult pushResult{};
PushAuthorizeInfoStatus pushStatus = PushAuthorizeInfo(&pushResult);
```
