#include "iOSDevice.h"
#include "Logger.h"
namespace aid2 {
	iOSDevice::iOSDevice(AMDeviceRef deviceHandle)
	{
		m_deviceHandle = deviceHandle;
		AMDeviceConnect(m_deviceHandle);
	}

	iOSDevice::~iOSDevice()
	{
		AMDeviceDisconnect(m_deviceHandle);
	}

	string iOSDevice::FairPlayCertificate()
	{
		return m_FairPlayCertificate;
	}

	uint64_t iOSDevice::FairPlayDeviceType()
	{
		return m_FairPlayDeviceType;
	}

	uint64_t iOSDevice::KeyTypeSupportVersion()
	{
		return m_KeyTypeSupportVersion;
	}

	string iOSDevice::DeviceName()
	{
		if (m_deviceName.empty()) {
			initializeDevice();
		}
		return m_deviceName;
	}

	string iOSDevice::ProductType()
	{
		if (m_productType.empty()) {
			initializeDevice();
		}
		return m_productType;
	}

	string iOSDevice::DeviceEnclosureColor()
	{
		if (m_deviceEnclosureColor.empty()) {
			initializeDevice();
		}
		return m_deviceEnclosureColor;
	}

	string iOSDevice::MarketingName()
	{
		if (m_marketingName.empty()) {
			initializeDevice();
		}
		return m_marketingName;
	}

	uint64_t iOSDevice::TotalDiskCapacity()
	{
		return m_totalDiskCapacity;
	}

	string iOSDevice::udid()
	{
		if (m_udid.empty()) {
			initializeDevice();
		}
		return m_udid;
	}

	void iOSDevice::initializeDevice()
	{
		auto readString = [&](const char* key) -> string {
			CFStringRef sKey = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
			if (!sKey) return {};
			CFStringRef sValue = AMDeviceCopyValue(m_deviceHandle, NULL, sKey);
			CFRelease(sKey);
			if (!sValue) {
				logger.log("Device property is unavailable: %s", key);
				return {};
			}
			const CFIndex len = CFStringGetLength(sValue);
			string value(static_cast<size_t>(len), '\0');
			CFStringGetCString(sValue, value.data(), len + 1, kCFStringEncodingUTF8);
			CFRelease(sValue);
			return value;
		};

		CFStringRef found_device_id = AMDeviceCopyDeviceIdentifier(m_deviceHandle);
		if (!found_device_id) {
			logger.log("Device identifier is unavailable.");
			m_udid.clear();
		} else {
			const CFIndex ilen = CFStringGetLength(found_device_id);
			m_udid.resize(static_cast<size_t>(ilen));
			CFStringGetCString(found_device_id, m_udid.data(), ilen + 1, kCFStringEncodingUTF8);
			CFRelease(found_device_id);
		}

		m_deviceName = readString("DeviceName");
		m_productType = readString("ProductType");
		m_deviceEnclosureColor = readString("DeviceEnclosureColor");
		m_marketingName = readString("MarketingName");
	}



	void iOSDevice::initializeDeviceEx() {
		const int sessionResult = AMDeviceStartSession(m_deviceHandle);
		if (sessionResult != 0) {
			logger.log("Unable to start device property session: 0x%08X.", static_cast<unsigned int>(sessionResult));
			return;
		}

		auto readValue = [&](const char* domain, const char* key) -> CFStringRef {
			CFStringRef sDomain = CFStringCreateWithCString(NULL, domain, kCFStringEncodingUTF8);
			CFStringRef sKey = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
			CFStringRef sValue = AMDeviceCopyValue(m_deviceHandle, sDomain, sKey);
			CFRelease(sKey);
			CFRelease(sDomain);
			if (!sValue) {
				logger.log("Device property is unavailable: %s.%s", domain, key);
			}
			return sValue;
		};

		CFStringRef sValue = readValue("com.apple.mobile.iTunes", "FairPlayCertificate");
		if (sValue) {
			const CFIndex len = CFDataGetLength(sValue);
			if (len > 0) {
				m_FairPlayCertificate.resize(static_cast<size_t>(len));
				CFDataGetBytes(sValue, CFRangeMake(0, len), (unsigned char*)m_FairPlayCertificate.data());
			}
			CFRelease(sValue);
		}

		sValue = readValue("com.apple.mobile.iTunes", "FairPlayDeviceType");
		if (sValue) {
			int value = 0;
			if (CFNumberGetValue(sValue, kCFNumberSInt32Type, &value)) {
				m_FairPlayDeviceType = static_cast<uint64_t>(static_cast<uint32_t>(value));
			}
			CFRelease(sValue);
		}

		sValue = readValue("com.apple.mobile.iTunes", "KeyTypeSupportVersion");
		if (sValue) {
			int value = 0;
			if (CFNumberGetValue(sValue, kCFNumberSInt32Type, &value)) {
				m_KeyTypeSupportVersion = static_cast<uint64_t>(static_cast<uint32_t>(value));
			}
			CFRelease(sValue);
		}

		sValue = readValue("com.apple.disk_usage", "TotalDiskCapacity");
		if (sValue) {
			int64_t value = 0;
			if (CFNumberGetValue(sValue, kCFNumberSInt64Type, &value)) {
				m_totalDiskCapacity = static_cast<uint64_t>(value);
			}
			CFRelease(sValue);
		}
		AMDeviceStopSession(m_deviceHandle);
	}

	int iOSDevice::DoPair() {
		AMDeviceIsPaired(m_deviceHandle);
		int rc = AMDeviceValidatePairing(m_deviceHandle);
		if (rc == 0) {
			initializeDeviceEx();
			return rc;
		}
		logger.log("Device pairing validation failed: 0x%08X.", static_cast<unsigned int>(rc));
		// Do pairing
		CFDictionaryRef dictOptions = CFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
		CFStringRef key = CFStringCreateWithCString(NULL, "ExtendedPairingErrors", kCFStringEncodingUTF8);
		CFDictionarySetValue(dictOptions, key, kCFBooleanTrue);
		rc = AMDevicePairWithOptions(m_deviceHandle, dictOptions);
		if (rc == 0) {
			initializeDeviceEx();
		} else {
			logger.log("Device pairing failed: 0x%08X.", static_cast<unsigned int>(rc));
		}
		CFRelease(key);
		CFRelease(dictOptions);

		if (rc == 0xe800001a) { //请打开密码锁定，进入ios主界面
			return -17;
		}
		else if (rc == 0xe8000096) { //请在设备端按下“信任”按钮
			return -19;
		}
		else if (rc == 0xe8000095) { //使用者按下了“不信任”按钮
			return -18;
		}
		return rc;
	}
}
