#include "iOSApplication.h"
#include "Logger.h"
#include <filesystem>
namespace aid2 {
	InstallApplicationFunc iOSApplication::InstallCallback = nullptr;

	void iOSApplication::transfer_callback(CFDictionaryRef dict, int arg) {
		int percent;
		CFStringRef status = CFDictionaryGetValue(dict, CFStringCreateWithCString(NULL, "Status", kCFStringEncodingUTF8));
		CFNumberGetValue(CFDictionaryGetValue(dict, CFStringCreateWithCString(NULL, "PercentComplete", kCFStringEncodingUTF8)), kCFNumberSInt32Type, &percent);
		auto len = CFStringGetLength(status);
		string strStatus;
		strStatus.resize(len);
		CFStringGetCString(status, (char*)strStatus.c_str(), len + 1, kCFStringEncodingUTF8);
		if (InstallCallback) {
			int mappedPercent = percent <= 5 ? percent : percent / 2;
			if (mappedPercent < 0) mappedPercent = 0;
			if (mappedPercent > 50) mappedPercent = 50;
			InstallCallback(strStatus.c_str(), mappedPercent);
		}
	}

	void iOSApplication::install_callback(CFDictionaryRef dict, int arg) {
		int percent;
		CFStringRef status = CFDictionaryGetValue(dict, CFStringCreateWithCString(NULL, "Status", kCFStringEncodingUTF8));
		CFNumberGetValue(CFDictionaryGetValue(dict, CFStringCreateWithCString(NULL, "PercentComplete", kCFStringEncodingUTF8)), kCFNumberSInt32Type, &percent);
		auto len = CFStringGetLength(status);
		string strStatus;
		strStatus.resize(len);
		CFStringGetCString(status, (char*)strStatus.c_str(), len + 1, kCFStringEncodingUTF8);
		if (InstallCallback) {
			InstallCallback(strStatus.c_str(), (percent <= 5 ? percent : (percent / 2)) + 50);
		}
	}


	iOSApplication::iOSApplication(AMDeviceRef deviceHandle)
	{
		m_deviceHandle = deviceHandle;
	}

	bool iOSApplication::Install(const string path)
	{
		bool ret = true;
		AMDeviceConnect(m_deviceHandle);
		AMDeviceStartSession(m_deviceHandle);
		std::error_code pathError;
		std::filesystem::path absolutePath =
			std::filesystem::absolute(std::filesystem::path(path), pathError);
		if (pathError) absolutePath = std::filesystem::path(path);
		absolutePath = absolutePath.lexically_normal();
		const string nativePath = absolutePath.string();
#ifdef WIN32
		CFStringRef app_path = CFStringCreateWithCString(NULL, nativePath.c_str(), kCFStringEncodingGB_18030_2000);
#else
		CFStringRef app_path = CFStringCreateWithCString(NULL, nativePath.c_str(), kCFStringEncodingUTF8);
#endif
		CFStringRef keys[] = {
			CFStringCreateWithCString(NULL, "PackageType", kCFStringEncodingUTF8)
		};
		CFStringRef values[] = {
			CFStringCreateWithCString(NULL, "Customer", kCFStringEncodingUTF8)
		};
		CFDictionaryRef options = CFDictionaryCreate(
			NULL,
			keys,
			values,
			1,
			kCFTypeDictionaryKeyCallBacks,
			kCFTypeDictionaryValueCallBacks);
		CFRelease(keys[0]);
		CFRelease(values[0]);

		if (!app_path || !options) {
			logger.log("Unable to build installation request for IPA: %s", path.c_str());
			ret = false;
		} else if (AMDeviceHasSecureInstallApi()) {
			CFURLRef app_url = CFURLCreateWithFileSystemPath(
				NULL,
				app_path,
#ifdef WIN32
				2,
#else
				0,
#endif
				false);
			if (!app_url) {
				logger.log("Unable to create package URL for IPA: %s", path.c_str());
				ret = false;
			} else {
				const int transferResult = AMDeviceSecureTransferPath(
					0,
					m_deviceHandle,
					app_url,
					options,
					reinterpret_cast<void*>(transfer_callback),
					0);
				if (transferResult != 0) {
					logger.log(
						"AMDeviceSecureTransferPath failed: 0x%08X,ipa:%s",
						static_cast<unsigned int>(transferResult),
						path.c_str());
					ret = false;
				} else {
					const int installResult = AMDeviceSecureInstallApplication(
						0,
						m_deviceHandle,
						app_url,
						options,
						reinterpret_cast<void*>(install_callback),
						0);
					if (installResult != 0) {
						logger.log(
							"AMDeviceSecureInstallApplication failed: 0x%08X,ipa:%s",
							static_cast<unsigned int>(installResult),
							path.c_str());
						ret = false;
					}
				}
				CFRelease(app_url);
			}
		} else {
			void* serviceHandle = nullptr;
			CFStringRef sServiceName = CFStringCreateWithCString(NULL, "com.apple.afc", kCFStringEncodingUTF8);
			if (AMDeviceStartService(m_deviceHandle, sServiceName, &serviceHandle, NULL) != 0) {
				ret = false;
			} else {
				const int transferResult = AMDeviceTransferApplication(
					serviceHandle,
					app_path,
					options,
					transfer_callback,
					NULL);
				if (transferResult != 0) {
					logger.log(
						"AMDeviceTransferApplication failed: 0x%08X.",
						static_cast<unsigned int>(transferResult));
					ret = false;
				}
			}
			CFRelease(sServiceName);

			serviceHandle = nullptr;
			sServiceName = CFStringCreateWithCString(
				NULL,
				"com.apple.mobile.installation_proxy",
				kCFStringEncodingUTF8);
			if (ret && AMDeviceStartService(m_deviceHandle, sServiceName, &serviceHandle, NULL) != 0) {
				ret = false;
			}
			if (ret) {
				const int installResult = AMDeviceInstallApplication(
					serviceHandle,
					app_path,
					options,
					install_callback,
					NULL);
				if (installResult != 0) {
					logger.log(
						"AMDeviceInstallApplication failed: 0x%08X,ipa:%s",
						static_cast<unsigned int>(installResult),
						path.c_str());
					ret = false;
				}
			}
			CFRelease(sServiceName);
		}
		if (options) CFRelease(options);
		if (app_path) CFRelease(app_path);
		AMDeviceStopSession(m_deviceHandle);
		AMDeviceDisconnect(m_deviceHandle);
		return ret;
	}
}
