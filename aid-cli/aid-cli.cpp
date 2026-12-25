// aid-cli.cpp : 此文件包含 "main" 函数。程序执行将在此处开始并结束。
//

#include <iostream>
#include <string>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#endif
#include <fstream>
#include <algorithm>
#include <iomanip>
#include <chrono>
#include <thread>
#include <vector>
#include <map>
#include <set>
#include <queue>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <nlohmann/json.hpp>
#include "aid2/aid2.h"
#include "aid2/BinaryCookieReader.h"
#include "IPAMetadata.h"


using json = nlohmann::json;

// Device cache populated by connect/disconnect callbacks
struct DeviceInfo { std::string udid; std::string name; std::string productType; std::string color; std::string marketing; };
static std::mutex g_devices_mutex;
static std::map<std::string, DeviceInfo> g_devices;
static std::condition_variable g_devices_changed;
static std::mutex g_service_mutex;
static std::condition_variable g_service_changed;
static std::queue<std::string> g_service_queue;
static bool g_service_accept_events = false;
static bool g_service_output_ready = false;
static bool g_service_json_output = false;
static std::mutex g_install_output_mutex;
static bool g_install_progress_active = false;
static bool g_install_progress_json = false;
static bool g_install_progress_visible = false;
static int g_install_last_percent = -1;
static std::string g_install_last_status;

static void OnInstallStatus(const char* status, const int percent) {
    std::lock_guard<std::mutex> lk(g_install_output_mutex);
    if (!g_install_progress_active || g_install_progress_json) return;

    const int shownPercent = (std::max)(0, (std::min)(100, percent));
    const std::string message = status ? status : "";
    if (shownPercent >= 100) return;
    if (shownPercent == g_install_last_percent && message == g_install_last_status) return;

    g_install_last_percent = shownPercent;
    g_install_last_status = message;
    std::cout << "\rInstall " << std::setw(3) << shownPercent << "% " << message << std::flush;
    g_install_progress_visible = true;
}

static void BeginInstallProgress(const std::string& udid, const bool jsonOutput) {
    std::lock_guard<std::mutex> lk(g_install_output_mutex);
    g_install_progress_active = true;
    g_install_progress_json = jsonOutput;
    g_install_progress_visible = false;
    g_install_last_percent = -1;
    g_install_last_status.clear();
    if (!jsonOutput) {
        std::cout << "Installing on " << udid << "...\n";
    }
}

static void EndInstallProgress() {
    std::lock_guard<std::mutex> lk(g_install_output_mutex);
    if (g_install_progress_visible) std::cout << "\n";
    g_install_progress_active = false;
    g_install_progress_json = false;
    g_install_progress_visible = false;
    g_install_last_percent = -1;
    g_install_last_status.clear();
}

static void EmitServiceEvent(const char* event, const std::string& udid, const std::string& text);
static void ReportServiceDeviceEvent(const char* event, const std::string& udid);

// Callbacks invoked by aid2 DLL
extern "C" void __cdecl OnDeviceConnect(const char* udid, const char* DeviceName, const char* ProductType, const char* DeviceEnclosureColor, const char* MarketingName) {
    if (!udid) return;
    {
        std::lock_guard<std::mutex> lk(g_devices_mutex);
        DeviceInfo di;
        di.udid = udid;
        if (DeviceName) di.name = DeviceName;
        if (ProductType) di.productType = ProductType;
        if (DeviceEnclosureColor) di.color = DeviceEnclosureColor;
        if (MarketingName) di.marketing = MarketingName;
        g_devices[di.udid] = std::move(di);
    }
    g_devices_changed.notify_all();
    {
        std::lock_guard<std::mutex> lk(g_service_mutex);
        if (g_service_accept_events) g_service_queue.push(udid);
    }
    ReportServiceDeviceEvent("device_connected", udid);
    g_service_changed.notify_one();
}

extern "C" void __cdecl OnDeviceDisconnect(const char* udid) {
    if (!udid) return;
    {
        std::lock_guard<std::mutex> lk(g_devices_mutex);
        g_devices.erase(udid);
    }
    g_devices_changed.notify_all();
    ReportServiceDeviceEvent("device_disconnected", udid);
}

static std::string get_config_path() {
#ifdef _WIN32
    auto get_env_var = [](const char* name)->std::string {
        char* buf = nullptr;
        size_t sz = 0;
        if (_dupenv_s(&buf, &sz, name) == 0 && buf) {
            std::string s(buf);
            free(buf);
            return s;
        }
        return std::string();
    };
#else
    auto get_env_var = [](const char* name)->std::string {
        const char* v = getenv(name);
        return v ? std::string(v) : std::string();
    };
#endif
#ifdef _WIN32
    std::string home = get_env_var("USERPROFILE");
#else
    std::string home = get_env_var("HOME");
#endif
    if (home.empty()) home = ".";
    return home + "/.aid/config.json";
}


static constexpr const char* kDefaultServer = "http://aid.aidserv.cn";

struct Config {
    std::string server = kDefaultServer;
    int64_t dsid = 0;
    bool has_dsid = true;
};

static bool load_config(Config &c) {
    std::string path = get_config_path();
    std::ifstream f(path);
    if (!f) return false;
    try {
        json j; f >> j;
        if (j.contains("server")) {
            std::string server = j["server"].get<std::string>();
            if (!server.empty()) c.server = std::move(server);
        }
        if (j.contains("dsid") && !j["dsid"].is_null()) {
            c.dsid = j["dsid"].get<int64_t>();
            c.has_dsid = true;
        }
        return true;
    } catch (...) { return false; }
}

static bool save_config(const Config &c) {
    std::string path = get_config_path();
    // ensure directory exists
    auto pos = path.find_last_of("/\\");
    if (pos != std::string::npos) {
        std::string dir = path.substr(0, pos);
#ifdef _WIN32
        _mkdir(dir.c_str());
#else
        mkdir(dir.c_str(), 0755);
#endif
    }
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    json j;
    j["server"] = c.server;
    if (c.has_dsid) j["dsid"] = c.dsid;
    f << j.dump(2);
    return true;
}

static void print_json(const json &j) {
    std::cout << j.dump() << std::endl;
}

static void EmitServiceEvent(const char* event, const std::string& udid, const std::string& text) {
    std::lock_guard<std::mutex> lk(g_install_output_mutex);
    if (g_install_progress_visible) {
        std::cout << "\n";
        g_install_progress_visible = false;
    }
    if (g_service_json_output) {
        print_json(json{{"event", event}, {"udid", udid}});
    } else if (!text.empty()) {
        std::cout << text << std::endl;
    }
}

static void ReportServiceDeviceEvent(const char* event, const std::string& udid) {
    bool serviceActive = false;
    {
        std::lock_guard<std::mutex> lk(g_service_mutex);
        serviceActive = g_service_accept_events && g_service_output_ready;
    }
    if (!serviceActive) return;

    std::string message;
    if (std::string(event) == "device_connected") {
        message = "Device connected: " + udid;
    } else if (std::string(event) == "device_disconnected") {
        message = "Device disconnected: " + udid;
    }
    EmitServiceEvent(event, udid, message);
}

static bool is_regular_file(const std::string &path) {
    std::ifstream file(path, std::ios::binary);
    return file.good();
}

enum class ArgState { Missing, Valid, Invalid };

static ArgState parse_int64_option(int argc, char** argv, const std::string &name, int64_t &out) {
    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        std::string value;
        if (arg == name) {
            if (i + 1 >= argc || std::string(argv[i + 1]).rfind("--", 0) == 0) return ArgState::Invalid;
            value = argv[i + 1];
        } else {
            const std::string prefix = name + "=";
            if (arg.rfind(prefix, 0) != 0) continue;
            value = arg.substr(prefix.size());
        }
        try {
            size_t consumed = 0;
            const auto parsed = std::stoll(value, &consumed);
            if (consumed != value.size()) return ArgState::Invalid;
            out = parsed;
            return ArgState::Valid;
        } catch (...) {
            return ArgState::Invalid;
        }
    }
    return ArgState::Missing;
}

static bool parse_arg_string(int argc, char** argv, const std::string &name, std::string &out) {
    for (int i = 2; i < argc; ++i) {
        std::string s = argv[i];
        if (s == name && i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0) {
            out = argv[i+1]; return true;
        }
        std::string prefix = name + "=";
        if (s.size() >= prefix.size() && s.rfind(prefix, 0) == 0) {
            out = s.substr(prefix.size()); return true;
        }
    }
    return false;
}

static bool has_flag(int argc, char** argv, const std::string &name) {
    for (int i = 2; i < argc; ++i) if (std::string(argv[i]) == name) return true;
    return false;
}

static bool wait_for_device(const std::string &udid, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lk(g_devices_mutex);
    return g_devices_changed.wait_for(lk, timeout, [&] { return g_devices.count(udid) != 0; });
}

class ListenGuard {
public:
    bool start() {
        started_ = StartListen();
        if (started_) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return started_;
    }
    ~ListenGuard() {
        if (started_) StopListen();
    }
private:
    bool started_ = false;
};

static std::string authorize_status_message(AuthorizeReturnStatus status) {
    switch (status) {
        case AuthorizeSuccess: return "authorization succeeded";
        case AuthorizeDopairingLocking: return "device is locked; unlock it and open the home screen";
        case AuthorizeDopairingTrust: return "waiting for Trust confirmation on the device";
        case AuthorizeDopairingNotTrust: return "pairing was denied on the device";
        case AuthorizeDopairingUnplug: return "device disconnected or USB multiplexing failed";
        case AuthorizeFailed: return "authorization failed";
        default: return "unknown authorization error";
    }
}

static std::string pair_result_message(int result) {
    switch (result) {
        case 0: return "pairing succeeded";
        case -19: return "waiting for Trust confirmation on the device";
        case -18: return "pairing was denied on the device";
        case -17: return "device is locked; unlock it and open the home screen";
        case -8: return "device disconnected or USB multiplexing failed";
        case 1: return "device was not found or pairing failed";
        default: return "pairing failed with error " + std::to_string(result);
    }
}

static void print_general_help() {
    std::cout << "Usage: aid-cli <command> [options]\n";
    std::cout << "Commands:\n";
    std::cout << "  config set|get         Manage persistent config (server, dsid)\n";
    std::cout << "  device                 List connected USB devices\n";
    std::cout << "  pair <udid>            Pair or verify trust for a device\n";
    std::cout << "  auth <udid>            Authorize a device\n";
    std::cout << "  push                   Push current account and SC Info to the server\n";
    std::cout << "  install <udid> <path>  Install an IPA on a device\n";
    std::cout << "  service                Authorize connected devices and optionally install an IPA\n";
    std::cout << "Run 'aid-cli <command> --help' for command options.\n";
}

static bool print_command_help(const std::string &cmd) {

    if (cmd == "config") {
        std::cout << "Usage: aid-cli config set [--server [url]] [--dsid <long_long>] [--json]\n";
        std::cout << "       aid-cli config get [--server | --dsid] [--json]\n";
        std::cout << "Manage configuration stored at ~/.aid/config.json.\n";
        std::cout << "  --server [url]  Server URL; omit url for " << kDefaultServer << "\n";
        std::cout << "  --dsid N        DSID; 0 uses the server default\n";
        std::cout << "  --json          Output structured JSON\n";
        std::cout << "Defaults: server=" << kDefaultServer << ", dsid=0\n";
        std::cout << "Without a field selector, config get prints the complete configuration.\n";
        return true;
    }
    if (cmd == "device") {
        std::cout << "Usage: aid-cli device [--wait <seconds>] [--json]\n";
        std::cout << "List connected USB devices.\n";
        std::cout << "  --wait N  Wait N seconds for device discovery (default: 1)\n";
        std::cout << "  --json    Output a JSON array\n";
        return true;
    }
    if (cmd == "pair") {
        std::cout << "Usage: aid-cli pair <udid> [--wait <seconds>] [--json]\n";
        std::cout << "Pair a device, or confirm an existing trust relationship.\n";
        std::cout << "  --wait N  Wait up to N seconds; 0 uses 5s discovery and no Trust retry (default: 0)\n";
        std::cout << "  --json    Output a JSON result\n";
        return true;
    }
    if (cmd == "auth") {
        std::cout << "Usage: aid-cli auth <udid> [--dsid <long_long> | --from-cookie] [--server <url>] [--wait <seconds>] [--json]\n";
        std::cout << "Authorize a device.\n";
        std::cout << "  --dsid N       DSID to use; 0 uses the server default\n";
        std::cout << "  --from-cookie  Read the current unique X-Dsid from Cookies.binarycookies\n";
        std::cout << "  --server URL   Server URL for this authorization\n";
        std::cout << "  --wait N       Wait up to N seconds for the device (default: 5)\n";
        std::cout << "  --json         Output a JSON result\n";
        std::cout << "Without --dsid or --from-cookie, the configured DSID is used.\n";
        return true;
    }
    if (cmd == "push") {
        std::cout << "Usage: aid-cli push [--server <url>] [--json]\n";
        std::cout << "Push the current account authorization data to the server.\n";
        std::cout << "  --server URL  Server URL\n";
        std::cout << "  --json        Output a JSON result\n";
        return true;
    }
    if (cmd == "install") {
        std::cout << "Usage: aid-cli install <udid> <path> [--wait <seconds>] [--json]\n";
        std::cout << "Pair if necessary and install the specified IPA on the device.\n";
        std::cout << "Text mode displays transfer/install progress and prompts to open the app after success.\n";
        std::cout << "  --wait N  Wait up to N seconds for the device (default: 5)\n";
        std::cout << "  --json    Output a JSON result\n";
        return true;
    }
    if (cmd == "service") {
        std::cout << "Usage: aid-cli service [--ipa <path>] [--auto-pair] [--json]\n\n";
        std::cout << "Continuously monitor USB devices and authorize each newly connected device.\n";
        std::cout << "Displays device connection/removal, authorization progress and installation results.\n";
        std::cout << "The configured server is always used.\n\n";
        std::cout << "DSID selection:\n";
        std::cout << "  Without --ipa, the configured DSID is used (default: 0).\n";
        std::cout << "  With --ipa, DSPersonID or PurchaserID is read from iTunesMetadata.plist.\n";
        std::cout << "  If the IPA metadata or DSID cannot be read, the configured DSID is used.\n\n";
        std::cout << "Options:\n";
        std::cout << "  --ipa <path>   Use this IPA for authorization metadata, show install progress,\n";
        std::cout << "                 and install it after each successful authorization.\n";
        std::cout << "  --auto-pair    Run an explicit pairing attempt before authorization.\n";
        std::cout << "  --json         Emit JSON events for device, authorization, installation and service states.\n";
        std::cout << "  --help, -h     Show this help text.\n\n";
        std::cout << "Press Q then Enter to stop the service.\n";
        return true;
    }
    std::cout << "No help available for command: " << cmd << std::endl;
    return false;
}

int main(int argc, char** argv)
{
    if (argc < 2) {
        print_general_help();
        return 0;
    }

    std::string cmd = argv[1];
    Config cfg; load_config(cfg);

    bool output_json = false;
    for (int i = 1; i < argc; ++i) if (std::string(argv[i]) == "--json") output_json = true;
    g_service_json_output = output_json;

    // global help handling: 'aid-cli --help' or 'aid-cli <cmd> --help'
    bool helpRequested = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--help" || std::string(argv[i]) == "-h") { helpRequested = true; break; }
    }
    if (helpRequested) {
        if (cmd == "--help" || cmd == "-h") print_general_help();
        else if (!print_command_help(cmd)) return 2;
        return 0;
    }

    // register callbacks so we maintain live device list when StartListen is active
    RegisterConnectCallback(OnDeviceConnect);
    RegisterDisconnectCallback(OnDeviceDisconnect);
    RegisterInstallCallback(OnInstallStatus);
    //配置管理，保存服务器地址和dsid等信息到本地文件，供后续命令使用。配置文件保存在用户目录下的.aid目录中，格式为JSON。
    if (cmd == "config") {
        if (argc >= 3 && std::string(argv[2]) == "set") {
            std::string server;
            int64_t dsid = 0;
            const bool has_server = parse_arg_string(argc, argv, "--server", server);
            const bool server_requested = has_flag(argc, argv, "--server");
            const ArgState dsid_state = parse_int64_option(argc, argv, "--dsid", dsid);
            if (has_server && server.empty()) {
                std::cerr << "--server cannot be empty\n";
                return 2;
            }
            if (dsid_state == ArgState::Invalid) {
                std::cerr << "--dsid must be a valid 64-bit integer\n";
                return 2;
            }
            if (has_server) cfg.server = server;
            else if (server_requested) cfg.server = kDefaultServer;
            if (dsid_state == ArgState::Valid) { cfg.dsid = dsid; cfg.has_dsid = true; }
            if (save_config(cfg)) {
                json j{{"ok",true}, {"path", get_config_path()}};
                if (output_json) print_json(j); else std::cout << "Configuration saved to " << get_config_path() << "\n";
                return 0;
            } else {
                json j{{"ok",false}, {"error", "failed to save configuration"}};
                if (output_json) print_json(j); else std::cerr << "Failed to save configuration to " << get_config_path() << "\n";
                return 1;
            }
        }
        if (argc >= 3 && std::string(argv[2]) == "get") {
            const bool get_server = has_flag(argc, argv, "--server");
            const bool get_dsid = has_flag(argc, argv, "--dsid");
            const auto print_get_error = [&](const std::string& code, const std::string& message,
                                             const std::string& key = std::string()) {
                if (output_json) {
                    json error{{"ok", false},
                               {"error", {{"code", code}, {"message", message}}}};
                    if (!key.empty()) error["key"] = key;
                    print_json(error);
                } else {
                    std::cerr << message << "\n";
                }
            };

            if (get_server && get_dsid) {
                print_get_error(
                    "INVALID_ARGUMENT",
                    "config get accepts only one of --server or --dsid");
                return 2;
            }

            for (int i = 3; i < argc; ++i) {
                const std::string arg = argv[i];
                if (arg == "--json" || arg == "--server" || arg == "--dsid") continue;
                print_get_error(
                    "INVALID_ARGUMENT",
                    "unknown config get option: " + arg);
                return 2;
            }

            if (get_server) {
                if (cfg.server.empty()) {
                    print_get_error(
                        "CONFIG_VALUE_NOT_SET",
                        "server is not configured",
                        "server");
                    return 3;
                }
                if (output_json) {
                    print_json(json{{"ok", true}, {"key", "server"}, {"value", cfg.server}});
                } else {
                    std::cout << cfg.server << "\n";
                }
                return 0;
            }

            if (get_dsid) {
                if (!cfg.has_dsid) {
                    print_get_error(
                        "CONFIG_VALUE_NOT_SET",
                        "dsid is not configured",
                        "dsid");
                    return 3;
                }
                if (output_json) {
                    print_json(json{{"ok", true}, {"key", "dsid"}, {"value", cfg.dsid}});
                } else {
                    std::cout << cfg.dsid << "\n";
                }
                return 0;
            }

            json j;
            j["server"] = cfg.server;
            if (cfg.has_dsid) j["dsid"] = cfg.dsid; else j["dsid"] = nullptr;
            print_json(j);
            return 0;
        }
        print_command_help("config");
        return 2;
    }
    //推送授权信息到服务器，供服务器做后续处理。推送的内容是SC Info相关文件的内容以及一些硬件信息。
    if (cmd == "push") {
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--dsid" || arg.rfind("--dsid=", 0) == 0) {
                std::cerr << "push no longer accepts --dsid; X-Dsid is read from Cookies.binarycookies\n";
                return 2;
            }
        }
        std::string server;
        if (parse_arg_string(argc, argv, "--server", server)) { Setaidserv(server.c_str()); }
        else if (!cfg.server.empty()) Setaidserv(cfg.server.c_str());

        PushAuthorizeInfoResult result{};
        const auto status = PushAuthorizeInfo(&result);
        const bool ok = status == PushAuthorizeInfoSuccess;
        if (output_json) {
            json j;
            j["ok"] = ok;
            j["command"] = "push";
            j["status"] = result.errorCode[0] == '\0' ? "OK" : result.errorCode;
            j["remoteCallMade"] = result.remoteCallMade != 0;
            j["account"] = {
                {"userID", result.userID == 0 ? json(nullptr) : json(result.userID)},
                {"dsid", result.dsid == 0 ? json(nullptr) : json(result.dsid)},
                {"matchedLow32", result.matchedLow32 == 0 ? json(nullptr) : json(result.matchedLow32)}
            };
            j["fileCount"] = result.fileCount;
            j["totalBytes"] = result.totalBytes;
            if (!ok) {
                j["error"] = {
                    {"code", result.errorCode},
                    {"message", result.message}
                };
            }
            print_json(j);
        }
        else {
            if (ok) {
                std::cout << "Push succeeded: dsid=" << result.dsid
                          << ", userID=" << result.userID
                          << ", files=" << result.fileCount
                          << ", bytes=" << result.totalBytes << std::endl;
            } else {
                std::cerr << "Push failed [" << result.errorCode << "]: "
                          << result.message << std::endl;
            }
        }
        if (ok) return 0;
        if (status == PushAuthorizeInfoInvalidArgument ||
            status == PushAuthorizeInfoServerNotConfigured) return 2;
        if (status == PushAuthorizeInfoAccountMismatch ||
            status == PushAuthorizeInfoAccountAmbiguous) return 4;
        if (status == PushAuthorizeInfoServerFailed) return 5;
        return 3;
    }

    if (cmd == "device") {
        int64_t wait_seconds = 1;
        const ArgState wait_state = parse_int64_option(argc, argv, "--wait", wait_seconds);
        if (wait_state == ArgState::Invalid || wait_seconds < 0 || wait_seconds > 3600) {
            std::cerr << "--wait must be an integer between 0 and 3600\n";
            return 2;
        }
        ListenGuard listener;
        if (!listener.start()) {
            std::cerr << "Failed to initialize Apple device runtime; see aid2.log for details.\n";
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::seconds(wait_seconds));

        std::vector<DeviceInfo> list;
        {
            std::lock_guard<std::mutex> lk(g_devices_mutex);
            list.reserve(g_devices.size());
            for (const auto &p : g_devices) list.push_back(p.second);
        }

        if (output_json) {
            json arr = json::array();
            for (const auto &d : list) {
                json item;
                item["udid"] = d.udid;
                item["name"] = d.name;
                item["productType"] = d.productType;
                item["marketingName"] = d.marketing;
                arr.push_back(item);
            }
            print_json(arr);
        } else {
            if (list.empty()) std::cout << "No devices found" << std::endl;
            for (const auto &d : list) {
                std::cout << "UDID: " << d.udid
                          << " | Name: " << d.name
                          << " | Type: " << d.productType
                          << " | Marketing: " << d.marketing
                          << std::endl;
            }
        }
        return 0;
    }

    if (cmd == "auth") {
        if (argc < 3 || std::string(argv[2]).rfind("-", 0) == 0) {
            std::cerr << "auth requires <udid>\n"; return 2;
        }
        std::string udid = argv[2];
        int64_t dsid = 0;
        const bool from_cookie = has_flag(argc, argv, "--from-cookie");
        const ArgState dsid_state = parse_int64_option(argc, argv, "--dsid", dsid);
        if (dsid_state == ArgState::Invalid) {
            std::cerr << "--dsid must be a valid 64-bit integer\n"; return 2;
        }
        if (from_cookie && dsid_state != ArgState::Missing) {
            const std::string message = "auth accepts only one of --dsid or --from-cookie";
            if (output_json) {
                print_json(json{
                    {"command", "auth"},
                    {"udid", udid},
                    {"ok", false},
                    {"error", {{"code", "INVALID_ARGUMENT"}, {"message", message}}}
                });
            } else {
                std::cerr << message << "\n";
            }
            return 2;
        }

        std::string dsid_source;
        if (from_cookie) {
            const auto cookie = aid2::local::ResolveXDsidFromCookies();
            if (!cookie.ok) {
                if (output_json) {
                    print_json(json{
                        {"command", "auth"},
                        {"udid", udid},
                        {"ok", false},
                        {"remoteCallMade", false},
                        {"dsidSource", "cookie"},
                        {"error", {
                            {"code", cookie.errorCode},
                            {"message", cookie.message}
                        }}
                    });
                } else {
                    std::cerr << "Auth failed [" << cookie.errorCode << "]: "
                              << cookie.message << "\n";
                }
                return 1;
            }
            if (cookie.dsid > static_cast<uint64_t>(INT64_MAX)) {
                const std::string message = "X-Dsid exceeds the supported signed 64-bit range";
                if (output_json) {
                    print_json(json{
                        {"command", "auth"},
                        {"udid", udid},
                        {"ok", false},
                        {"remoteCallMade", false},
                        {"dsidSource", "cookie"},
                        {"error", {{"code", "DSID_OUT_OF_RANGE"}, {"message", message}}}
                    });
                } else {
                    std::cerr << "Auth failed [DSID_OUT_OF_RANGE]: " << message << "\n";
                }
                return 1;
            }
            dsid = static_cast<int64_t>(cookie.dsid);
            dsid_source = "cookie";
        } else if (dsid_state == ArgState::Valid) {
            dsid_source = "cli";
        } else {
            dsid = cfg.has_dsid ? cfg.dsid : 0;
            dsid_source = "config";
        }
        std::string server;
        if (parse_arg_string(argc, argv, "--server", server)) { Setaidserv(server.c_str()); }
        else if (!cfg.server.empty()) Setaidserv(cfg.server.c_str());

        int64_t wait_seconds = 5;
        const ArgState wait_state = parse_int64_option(argc, argv, "--wait", wait_seconds);
        if (wait_state == ArgState::Invalid || wait_seconds < 0 || wait_seconds > 3600) {
            std::cerr << "--wait must be an integer between 0 and 3600\n"; return 2;
        }
        ListenGuard listener;
        if (!listener.start() || !wait_for_device(udid, std::chrono::seconds(wait_seconds))) {
            if (output_json) {
                print_json(json{
                    {"command", "auth"},
                    {"udid", udid},
                    {"ok", false},
                    {"remoteCallMade", false},
                    {"dsid", dsid},
                    {"dsidSource", dsid_source},
                    {"usesServerDefault", dsid == 0},
                    {"error", {{"code", "DEVICE_NOT_FOUND"}, {"message", "device not found"}}}
                });
            }
            else std::cerr << "Device not found: " << udid << "\n";
            return 1;
        }

        const auto status = AuthorizeDevice(udid.c_str(), dsid);
        const bool ok = status == AuthorizeSuccess;
        const std::string message = authorize_status_message(status);
        if (output_json) {
            json j{{"command", "auth"},
                   {"udid", udid},
                   {"ok", ok},
                   {"remoteCallMade", true},
                   {"status", static_cast<int>(status)},
                   {"message", message},
                   {"dsid", dsid},
                   {"dsidSource", dsid_source},
                   {"usesServerDefault", dsid == 0}};
            if (!ok) {
                j["error"] = {
                    {"code", "AUTHORIZATION_FAILED"},
                    {"message", message}
                };
            }
            print_json(j);
        } else {
            std::cout << "udid: " << udid << " -> " << message
                      << ", dsid=" << dsid
                      << ", dsidSource=" << dsid_source
                      << ", usesServerDefault=" << (dsid == 0 ? "true" : "false")
                      << std::endl;
        }
        return ok ? 0 : 1;
    }



    if (cmd == "pair") {
        if (argc < 3 || std::string(argv[2]).rfind("-", 0) == 0) {
            std::cerr << "pair requires <udid>\n"; return 2;
        }
        std::string udid = argv[2];
        int64_t waitsec = 0;
        const ArgState wait_state = parse_int64_option(argc, argv, "--wait", waitsec);
        if (wait_state == ArgState::Invalid || waitsec < 0 || waitsec > 3600) {
            std::cerr << "--wait must be an integer between 0 and 3600\n"; return 2;
        }
        ListenGuard listener;
        if (!listener.start() || !wait_for_device(udid, std::chrono::seconds(waitsec > 0 ? waitsec : 5))) {
            if (output_json) print_json(json{{"udid", udid}, {"result", 1}, {"ok", false}, {"error", "device not found"}});
            else std::cerr << "Device not found: " << udid << "\n";
            return 1;
        }

        auto try_pair = [&](std::string u)->int {
            int r = DoPair(u.c_str());
            return r;
        };

        int res = try_pair(udid);
        if (res == -19 && waitsec>0) {
            int64_t elapsed=0;
            while (elapsed < waitsec) {
                std::this_thread::sleep_for(std::chrono::seconds(1)); elapsed++;
                res = try_pair(udid);
                if (res == 0) break;
                if (res != -19) break;
            }
        }
        if (output_json) {
            json j{{"udid", udid}, {"result", res}, {"ok", res == 0}, {"message", pair_result_message(res)}};
            print_json(j);
        } else {
            std::cout << "udid: " << udid << " -> " << pair_result_message(res) << std::endl;
        }
        return (res==0) ? 0 : 1;
    }

    if (cmd == "install") {
        if (argc < 4 || std::string(argv[2]).rfind("-", 0) == 0) {
            std::cerr << "install requires <udid> <path>\n"; return 2;
        }
        std::string udid = argv[2];
        std::string path = argv[3];
        if (!is_regular_file(path)) {
            if (output_json) print_json(json{{"udid", udid}, {"ipa", path}, {"ok", false}, {"error", "IPA file not found"}});
            else std::cerr << "IPA file not found: " << path << "\n";
            return 1;
        }
        int64_t wait_seconds = 5;
        const ArgState wait_state = parse_int64_option(argc, argv, "--wait", wait_seconds);
        if (wait_state == ArgState::Invalid || wait_seconds < 0 || wait_seconds > 3600) {
            std::cerr << "--wait must be an integer between 0 and 3600\n"; return 2;
        }
        ListenGuard listener;
        if (!listener.start() || !wait_for_device(udid, std::chrono::seconds(wait_seconds))) {
            if (output_json) print_json(json{{"udid", udid}, {"ipa", path}, {"ok", false}, {"error", "device not found"}});
            else std::cerr << "Device not found: " << udid << "\n";
            return 1;
        }
        BeginInstallProgress(udid, output_json);
        bool ok = InstallApplication(udid.c_str(), path.c_str());
        EndInstallProgress();
        if (output_json) {
            json j{{"udid", udid}, {"ipa", path}, {"ok", ok}};
            if (ok) j["message"] = "installation completed; open the installed app on your phone";
            print_json(j);
        } else {
            if (ok) {
                std::cout << "Installation completed on " << udid << ".\n";
                std::cout << "Open the installed app on your phone." << std::endl;
            } else {
                std::cerr << "Installation failed on " << udid << "." << std::endl;
            }
        }
        return ok?0:1;
    }

    if (cmd == "service") {
        std::string ipa;
        const bool has_ipa = parse_arg_string(argc, argv, "--ipa", ipa);
        const bool auto_pair = has_flag(argc, argv, "--auto-pair");
        int64_t service_dsid = cfg.has_dsid ? cfg.dsid : 0;
        std::string dsid_source = "config";
        std::string dsid_key;
        bool dsid_fallback = false;
        std::string ipa_metadata_error_code;
        std::string ipa_metadata_error_message;
        if (has_ipa) {
            if (!is_regular_file(ipa)) {
                std::cerr << "IPA file not found: " << ipa << "\n";
                return 1;
            }
            const auto metadata = ReadIPAMetadataDsid(ipa);
            if (metadata.ok) {
                service_dsid = metadata.dsid;
                dsid_source = "ipa";
                dsid_key = metadata.sourceKey;
            } else {
                dsid_fallback = true;
                ipa_metadata_error_code = metadata.errorCode;
                ipa_metadata_error_message = metadata.message;
                if (!output_json) {
                    std::cerr << "Warning: unable to read IPA DSID; using config dsid="
                              << service_dsid << ": " << metadata.message << std::endl;
                }
            }
        }

        if (!cfg.server.empty()) Setaidserv(cfg.server.c_str());
        {
            std::lock_guard<std::mutex> lk(g_service_mutex);
            g_service_accept_events = true;
        }
        ListenGuard listener;
        if (!listener.start()) {
            std::cerr << "Failed to initialize Apple device runtime; see aid2.log for details.\n";
            return 1;
        }
        std::atomic<bool> running(true);
        std::set<std::string> processing;
        std::thread worker([&] {
            while (true) {
                std::string udid;
                {
                    std::unique_lock<std::mutex> lk(g_service_mutex);
                    g_service_changed.wait(lk, [&] { return !g_service_queue.empty() || !running; });
                    if (!running && g_service_queue.empty()) break;
                    udid = std::move(g_service_queue.front());
                    g_service_queue.pop();
                    if (!processing.insert(udid).second) continue;
                }

                bool ok = true;
                if (auto_pair) {
                    const int pair_result = DoPair(udid.c_str());
                    ok = pair_result == 0;
                    if (!output_json)
                        std::cout << "udid: " << udid << " -> " << pair_result_message(pair_result) << std::endl;
                }

                AuthorizeReturnStatus auth_status = AuthorizeFailed;
                if (ok) {
                    EmitServiceEvent(
                        "authorizing",
                        udid,
                        std::string("Authorizing on ") + udid + "...");
                    auth_status = AuthorizeDevice(udid.c_str(), service_dsid);
                    ok = auth_status == AuthorizeSuccess;
                    if (!output_json)
                        std::cout << "udid: " << udid << " -> " << authorize_status_message(auth_status) << std::endl;
                    else
                        EmitServiceEvent(
                            ok ? "authorization_succeeded" : "authorization_failed",
                            udid,
                            "");
                }

                bool install_ok = false;
                if (ok && has_ipa) {
                    BeginInstallProgress(udid, output_json);
                    install_ok = InstallApplication(udid.c_str(), ipa.c_str());
                    EndInstallProgress();
                    ok = install_ok;
                    if (install_ok) {
                        EmitServiceEvent(
                            "install_completed",
                            udid,
                            "Installation completed on " + udid +
                                ".\nOpen the installed app on your phone.");
                    } else {
                        EmitServiceEvent(
                            "install_failed",
                            udid,
                            "Installation failed on " + udid + ".");
                    }
                }
                if (output_json) {
                    json event{{"event", "processed"}, {"udid", udid}, {"ok", ok},
                               {"authorizationStatus", static_cast<int>(auth_status)},
                               {"dsid", service_dsid},
                               {"dsidSource", dsid_source}};
                    if (!dsid_key.empty()) event["dsidKey"] = dsid_key;
                    if (dsid_fallback) {
                        event["dsidFallback"] = true;
                        event["ipaMetadataError"] = {
                            {"code", ipa_metadata_error_code},
                            {"message", ipa_metadata_error_message}
                        };
                    }
                    if (has_ipa) {
                        event["installed"] = install_ok;
                        if (install_ok) {
                            event["message"] = "installation completed; open the installed app on your phone";
                        }
                    }
                    print_json(event);
                }
                {
                    std::lock_guard<std::mutex> lk(g_service_mutex);
                    processing.erase(udid);
                }
            }
        });

        if (output_json) {
            json started{{"event", "started"},
                         {"dsid", service_dsid},
                         {"dsidSource", dsid_source}};
            if (!dsid_key.empty()) started["dsidKey"] = dsid_key;
            if (dsid_fallback) {
                started["dsidFallback"] = true;
                started["ipaMetadataError"] = {
                    {"code", ipa_metadata_error_code},
                    {"message", ipa_metadata_error_message}
                };
            }
            print_json(started);
        } else {
            std::cout << "Service started: dsid=" << service_dsid
                      << ", dsidSource=" << dsid_source;
            if (!dsid_key.empty()) std::cout << ", dsidKey=" << dsid_key;
            std::cout << ". Press Q then Enter to quit." << std::endl;
        }
        {
            std::lock_guard<std::mutex> lk(g_service_mutex);
            g_service_output_ready = true;
        }
        while (running) {
            std::string line;
            if (!std::getline(std::cin, line)) break;
            if (!line.empty() && (line[0]=='Q' || line[0]=='q')) {
                break;
            }
        }
        {
            std::lock_guard<std::mutex> lk(g_service_mutex);
            g_service_accept_events = false;
            g_service_output_ready = false;
        }
        running = false;
        g_service_changed.notify_all();
        worker.join();
        if (output_json) print_json(json{{"event", "stopped"}});
        else std::cout << "Service stopped." << std::endl;
        return 0;
    }

    std::cerr << "Unknown command: " << cmd << "\n";
    print_general_help();
    return 2;
}

