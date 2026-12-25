#include <future>
#include <condition_variable>
#include <mutex>
#include <set>
#include <string>
#include "DeviceManager.h"
#include "iOSDevice.h"
#include "iOSApplication.h"
#include "ATH.h"
#include "RemoteAuth.h"
#include "Logger.h"
#include "aid2.h"
#ifdef _WIN32
#include "iTunesApi/iTunesApi.h"
#include "iTunesApi/iTunesRuntimeLocator.h"
#endif

using namespace std;
using namespace aid2;
static future<void> gfutListen;
static CFRunLoopRef grunLoop;
static std::mutex g_listenMutex;
static std::condition_variable g_listenChanged;
static bool g_listenReady = false;
static bool g_listenSucceeded = false;
static std::mutex g_authorizedMutex;
static std::set<std::string> g_authorizedDevices;
static ConnectCallbackFunc ConnectCallback = nullptr; // 连接回调指针函数指针变量
static DisconnectCallbackFunc  DisconnectCallback = nullptr; // 断开连接回调函数指针变量
static string strAidservUrl;
static string strRootCert;
static string strClientKey;
static string strClientCert;

#ifdef _WIN32
static std::string WideToUtf8(const std::wstring& value) {
	if (value.empty()) return {};
	const int size = WideCharToMultiByte(
		CP_UTF8,
		0,
		value.data(),
		static_cast<int>(value.size()),
		nullptr,
		0,
		nullptr,
		nullptr);
	if (size <= 0) return {};
	std::string result(static_cast<size_t>(size), '\0');
	WideCharToMultiByte(
		CP_UTF8,
		0,
		value.data(),
		static_cast<int>(value.size()),
		result.data(),
		size,
		nullptr,
		nullptr);
	return result;
}

static bool EnsureRuntimeReady(const char* operation, bool requireAirTraffic) {
	auto runtime = aid2::LocateiTunesRuntime();
	if (!runtime.valid) {
		const std::string code =
			runtime.errorCode.empty() ? "ITUNES_RUNTIME_NOT_FOUND" : runtime.errorCode;
		const std::string message = WideToUtf8(runtime.errorMessage);
		logger.log(
			"%s failed: Apple device runtime unavailable [%s] %s",
			operation,
			code.c_str(),
			message.c_str());
		return false;
	}

	auto& coreFoundation = CoreFoundation();
	auto& mobileDevice = MobileDevice();
	const bool coreReady =
		coreFoundation.__CFStringMakeConstantString &&
		coreFoundation.CFRunLoopRun &&
		coreFoundation.CFRunLoopGetCurrent &&
		coreFoundation.CFRunLoopStop &&
		coreFoundation.CFRelease;
	const bool mobileReady =
		mobileDevice.AMDeviceNotificationSubscribe &&
		mobileDevice.AMDeviceNotificationUnsubscribe &&
		mobileDevice.AMDeviceCopyDeviceIdentifier &&
		mobileDevice.AMDeviceCopyValue &&
		mobileDevice.AMDeviceGetInterfaceType &&
		mobileDevice.AMDeviceConnect &&
		mobileDevice.AMDeviceDisconnect &&
		mobileDevice.AMDeviceIsPaired &&
		mobileDevice.AMDeviceValidatePairing &&
		mobileDevice.AMDeviceStartSession &&
		mobileDevice.AMDeviceStopSession;

	CAirTrafficHost* airTraffic =
		requireAirTraffic ? &AirTrafficHost() : nullptr;
	const bool airTrafficReady =
		!requireAirTraffic ||
		(airTraffic->ATHostConnectionCreateWithLibrary &&
		 airTraffic->ATHostConnectionDestroy &&
		 airTraffic->ATHostConnectionReadMessage &&
		 airTraffic->ATHostConnectionSendMessage);
	if (coreReady && mobileReady && airTrafficReady) {
		static std::once_flag readyLogOnce;
		std::call_once(readyLogOnce, [&] {
			const char* mode =
				runtime.source == aid2::iTunesRuntimeSource::StorePackage
					? "store"
					: "traditional";
			const std::string executable =
				WideToUtf8(runtime.serviceExecutable.wstring());
			logger.log(
				"Apple device runtime ready: mode=%s pid=%lu executable=%s",
				mode,
				static_cast<unsigned long>(runtime.serviceProcessId),
				executable.c_str());
		});
		return true;
	}

	runtime = aid2::LocateiTunesRuntime();
	const std::string code =
		runtime.errorCode.empty() ? "ITUNES_RUNTIME_EXPORT_MISSING" : runtime.errorCode;
	const std::string message = WideToUtf8(runtime.errorMessage);
	logger.log(
		"%s failed: Apple device runtime is incomplete [%s] %s; core=%s mobile=%s airTraffic=%s",
		operation,
		code.c_str(),
		message.c_str(),
		coreReady ? "ok" : "incomplete",
		mobileReady ? "ok" : "incomplete",
		airTrafficReady ? "ok" : "incomplete");
	return false;
}
#else
static bool EnsureRuntimeReady(const char*, bool) {
	return true;
}
#endif

static bool IsDeviceAuthorized(const std::string& udid) {
	std::lock_guard<std::mutex> lock(g_authorizedMutex);
	return g_authorizedDevices.count(udid) != 0;
}

static void MarkDeviceAuthorized(const std::string& udid) {
	std::lock_guard<std::mutex> lock(g_authorizedMutex);
	g_authorizedDevices.insert(udid);
}

static void ClearDeviceAuthorized(const std::string& udid) {
	std::lock_guard<std::mutex> lock(g_authorizedMutex);
	g_authorizedDevices.erase(udid);
}


void device_notification_callback(struct AMDeviceNotificationCallbackInformation* CallbackInfo)
{
	AMDeviceRef deviceHandle = CallbackInfo->deviceHandle;
	if (DeviceManager::get_connect_mode(deviceHandle) == ConnectMode::USB)
	{
		switch (CallbackInfo->msgType)
		{
			case ADNCI_MSG_CONNECTECD:
			{
				string udid = DeviceManager::get_udid(deviceHandle);
				const bool alreadyKnown = DeviceManager::get_handle(udid) != nullptr;
				DeviceManager::add_device(udid, deviceHandle);
				if (!alreadyKnown) {
					logger.log("Start Device.");
					logger.log("Device %p connected,udid:%s", deviceHandle, udid.c_str());
					// 连接回调
					if (ConnectCallback) { // 连接回调
						auto appleInfo = DeviceManager::get_device(deviceHandle);
						const string deviceName = appleInfo->DeviceName();
						const string productType = appleInfo->ProductType();
						const string enclosureColor = appleInfo->DeviceEnclosureColor();
						const string marketingName = appleInfo->MarketingName();
						ConnectCallback(udid.c_str(),
							deviceName.c_str(),
							productType.c_str(),
							enclosureColor.c_str(),
							marketingName.c_str()
						);
					}
				}
				break; 
			}
			case ADNCI_MSG_DISCONNECTED:
			{
				string udid = DeviceManager::get_udid(deviceHandle);
				ClearDeviceAuthorized(udid);
				if (DisconnectCallback) {
					DisconnectCallback(udid.c_str());
				}
				DeviceManager::remove_device(udid);
				logger.log("Device %p disconnected,udid:%s", deviceHandle, udid.c_str());
				break;
			}
			case ADNCI_MSG_UNKNOWN:
				logger.log("Unsubscribed");
				break;
			default:
				logger.log("Unknown message %d\n", CallbackInfo->msgType);
				break;
		}
	}
	else
	{
		logger.log("Do not process connections other than USB using %p.", deviceHandle);
	}

}

void Setaidserv(const char* url)
{
	strAidservUrl = url;
}

void TransferCertificate(const char* rootcert, const char* clientkey, const char* clientcert)
{
	strRootCert = rootcert;
	strClientKey = clientkey;
	strClientCert = clientcert;
}

bool StartListen()
{
	if (!EnsureRuntimeReady("StartListen", false)) return false;
	{
		std::lock_guard<std::mutex> lock(g_listenMutex);
		g_listenReady = false;
		g_listenSucceeded = false;
		grunLoop = nullptr;
	}

	gfutListen = async(launch::async, [] {
		void* subscribe = nullptr;
		// 1 = USB Direct. Passing 0 (Any) can withhold initial attach events in Store builds.
		int ret = AMDeviceNotificationSubscribe(device_notification_callback, 0, 1, 0, &subscribe);
		if (ret) {
			logger.log("StartListen failed." );
			{
				std::lock_guard<std::mutex> lock(g_listenMutex);
				g_listenReady = true;
				g_listenSucceeded = false;
			}
			g_listenChanged.notify_all();
			return;
		}
		CFRunLoopRef runLoop = CFRunLoopGetCurrent();
		if (!runLoop) {
			if (subscribe) AMDeviceNotificationUnsubscribe(subscribe);
			{
				std::lock_guard<std::mutex> lock(g_listenMutex);
				g_listenReady = true;
				g_listenSucceeded = false;
			}
			g_listenChanged.notify_all();
			return;
		}
		{
			std::lock_guard<std::mutex> lock(g_listenMutex);
			grunLoop = runLoop;
			g_listenReady = true;
			g_listenSucceeded = true;
		}
		g_listenChanged.notify_all();
		CFRunLoopRun();
		if (subscribe) {
			AMDeviceNotificationUnsubscribe(subscribe);
		}
		return;
		});

	std::unique_lock<std::mutex> lock(g_listenMutex);
	g_listenChanged.wait(lock, [] { return g_listenReady; });
	if (!g_listenSucceeded) {
		lock.unlock();
		if (gfutListen.valid()) gfutListen.wait();
		logger.log("StartListen failed.");
		return false;
	}

	logger.log("StartListen success.");
	return true;
}

bool StopListen()
{
	CFRunLoopRef runLoop = nullptr;
	{
		std::lock_guard<std::mutex> lock(g_listenMutex);
		runLoop = grunLoop;
	}
	if (runLoop) CFRunLoopStop(runLoop);
	if (gfutListen.valid()) gfutListen.wait();
	{
		std::lock_guard<std::mutex> lock(g_listenMutex);
		grunLoop = nullptr;
		g_listenReady = false;
		g_listenSucceeded = false;
	}
	logger.log("StopListen success.");
	return true;
}

AuthorizeReturnStatus AuthorizeDevice(const char* udid, long long dsid) {
	if (!EnsureRuntimeReady("AuthorizeDevice", true))
		return AuthorizeReturnStatus::AuthorizeFailed;
	auto retDoPair = DoPair(udid);
	if (retDoPair) {
		if (retDoPair<0) logger.log("The acceptance failed or was not approved.");
		return (AuthorizeReturnStatus)retDoPair;
	};

	std::unique_ptr<RemoteAuth> client;
	if (strRootCert.empty())
		client = std::make_unique<RemoteAuth>(strAidservUrl, udid);
	else if (strClientCert.empty())
		client = std::make_unique<RemoteAuth>(strAidservUrl, udid, strRootCert);
	else
		client = std::make_unique<RemoteAuth>(strAidservUrl, udid, strRootCert, strClientCert, strClientKey);
	string remote_grappa = string();
	string grappa = string();

	try
	{
		ATH ath = ATH(udid);  //new出同步实例

		if (!client->GenerateGrappa(remote_grappa))  //Grappa数据生成
		{
			logger.log("udid:%s,RemoteGetGrappa failed.", udid);
			return AuthorizeReturnStatus::AuthorizeFailed;
		}
		logger.log("udid:%s,RemoteGetGrappa success.", udid);

		if (!ath.SyncAllowed()) {  //允许同步
			logger.log("udid:%s,SyncAllowed message read failed.", udid);
			return AuthorizeReturnStatus::AuthorizeFailed;
		}
		logger.log("udid:%s,SyncAllowed message read success.", udid);

		//请求生成同步信息
		if (!ath.RequestingSync(remote_grappa)) {
			logger.log("udid:%s,RequestingSync failed.", udid);
			return AuthorizeReturnStatus::AuthorizeFailed;
		};
		logger.log("udid:%s,RequestingSync success.", udid);
		// 获取请求同步状态数据
		if (!ath.ReadyForSync(grappa)) {
			logger.log("udid:%s,ReadyForSync message read failed.\n", udid);
			return AuthorizeReturnStatus::AuthorizeFailed;
		}
		logger.log("udid:%s,ReadyForSync message read success.", udid);
		if (!client->GenerateRs(grappa, dsid))	//调用远程服务器指令生成afsync.rs和afsync.rs.sig文件
		{
			logger.log("udid:%s,GenerateRs failed.", udid);
			return AuthorizeReturnStatus::AuthorizeFailed;
		}
		logger.log("udid:%s,GenerateRs success.", udid);
		//模拟itunes完成同步指令
		if (!ath.FinishedSyncingMetadata())
		{
			logger.log("udid:%s,FinishedSyncingMetadata failed.", udid);
			return AuthorizeReturnStatus::AuthorizeFailed;
		}
		logger.log("udid:%s,FinishedSyncingMetadata success.", udid);
		//读取同步状态
		if (!ath.SyncFinished())
		{
			logger.log("udid:%s,SyncFinished message read SyncFailed.", udid);
			return AuthorizeReturnStatus::AuthorizeFailed;
		}
		logger.log("udid:%s,SyncFinished message read ok.", udid);
		MarkDeviceAuthorized(udid);
		return AuthorizeReturnStatus::AuthorizeSuccess;
	}
	catch (const char* e)
	{
		logger.log(e);
		return AuthorizeReturnStatus::AuthorizeFailed;
	}
}

int DoPair(const char* udid)
{
	if (!EnsureRuntimeReady("DoPair", false))
		return AuthorizeReturnStatus::AuthorizeFailed;
	auto appleInfo = DeviceManager::get_device(udid);
	if (appleInfo == nullptr) {
		logger.log("The device was not inserted; initialization failed.");
		return AuthorizeReturnStatus::AuthorizeFailed;
	}
	return appleInfo->DoPair();
}

bool InstallApplication(const char* udid, const char* ipaPath) {
	if (!EnsureRuntimeReady("InstallApplication", false))
		return false;
	if (!IsDeviceAuthorized(udid)) {
		auto retDoPair = DoPair(udid);
		if (retDoPair) {
			if (retDoPair < 0) logger.log("The acceptance failed or was not approved.");
			return false;
		}
	}
	iOSApplication iosapp = iOSApplication((AMDeviceRef)DeviceManager::get_handle(udid));
	auto retInstall = iosapp.Install(ipaPath);
	if (iOSApplication::InstallCallback)
		iOSApplication::InstallCallback(retInstall ? "success" : "fail", 100);
	return retInstall;
}


//注册安装回调函数，授权过程中需要配对信息和授权结果通过回调函数通知
void RegisterInstallCallback(InstallApplicationFunc callback) {
	iOSApplication::InstallCallback = callback;
}

void RegisterConnectCallback(ConnectCallbackFunc callback)
{
	ConnectCallback = callback;
}

void RegisterDisconnectCallback(DisconnectCallbackFunc callback)
{
	DisconnectCallback = callback;
}

PushAuthorizeInfoStatus PushAuthorizeInfo(PushAuthorizeInfoResult* result) {
	if (!result) return PushAuthorizeInfoInvalidArgument;
	*result = {};

	if (strAidservUrl.empty()) {
		result->status = PushAuthorizeInfoServerNotConfigured;
		strncpy_s(result->errorCode, sizeof(result->errorCode), "SERVER_NOT_CONFIGURED", _TRUNCATE);
		strncpy_s(result->message, sizeof(result->message), "server URL is not configured", _TRUNCATE);
		return result->status;
	}

	std::unique_ptr<RemoteAuth> client;
	if (strRootCert.empty())
		client = std::make_unique<RemoteAuth>(strAidservUrl, "");
	else if (strClientCert.empty())
		client = std::make_unique<RemoteAuth>(strAidservUrl, "", strRootCert);
	else
		client = std::make_unique<RemoteAuth>(strAidservUrl, "", strRootCert, strClientCert, strClientKey);
	const auto outcome = client->PushAuthorizeInfo();

	result->userID = outcome.userID;
	result->dsid = outcome.dsid;
	result->matchedLow32 = outcome.matchedLow32;
	result->fileCount = outcome.fileCount;
	result->totalBytes = outcome.totalBytes;
	result->remoteCallMade = outcome.remoteCallMade ? 1 : 0;
	strncpy_s(
		result->errorCode,
		sizeof(result->errorCode),
		outcome.errorCode.c_str(),
		_TRUNCATE);
	strncpy_s(
		result->message,
		sizeof(result->message),
		outcome.message.c_str(),
		_TRUNCATE);

	if (outcome.ok) {
		result->status = PushAuthorizeInfoSuccess;
	} else if (outcome.errorCode == "SC_INFO_NOT_FOUND") {
		result->status = PushAuthorizeInfoScInfoNotFound;
	} else if (outcome.errorCode == "COOKIE_NOT_FOUND") {
		result->status = PushAuthorizeInfoCookieNotFound;
	} else if (outcome.errorCode == "IDENTITY_UNREADABLE") {
		result->status = PushAuthorizeInfoIdentityUnreadable;
	} else if (outcome.errorCode == "ACCOUNT_MISMATCH") {
		result->status = PushAuthorizeInfoAccountMismatch;
	} else if (outcome.errorCode == "ACCOUNT_AMBIGUOUS") {
		result->status = PushAuthorizeInfoAccountAmbiguous;
	} else if (outcome.errorCode == "PAYLOAD_FAILED") {
		result->status = PushAuthorizeInfoPayloadFailed;
	} else {
		result->status = PushAuthorizeInfoServerFailed;
	}
	return result->status;
}
