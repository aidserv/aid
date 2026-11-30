#include <httplib.h>
#include <Windows.h>
#include <fstream>
#include <nlohmann/json.hpp>
#include "cpp-base64/cpp-base64.h"
#include "RemoteAuth.h"
#include "Logger.h"
#include "HardwareInfo.h"
#include "Afsync.h"
#include "DeviceManager.h"  
#include "iOSDevice.h"
#include "LocalAccountIdentity.h"

#include <algorithm>
#include <cctype>

namespace aid2 {
	using namespace httplib;
	using namespace nlohmann;

    // Constructor with url and udid
    RemoteAuth::RemoteAuth(const string& url, const std::string& udid)
        : m_udid(udid), m_cli(std::make_unique<Client>(url))
    {
        m_cli->set_connection_timeout(5);
        m_cli->set_read_timeout(5, 0);
        m_cli->set_write_timeout(5, 0);
    }

    // Constructor with url, udid, and rootcert
    RemoteAuth::RemoteAuth(const string& url, const std::string& udid, const string& rootcert)
        : m_udid(udid), m_cli(std::make_unique<Client>(url))
    {
        m_cli->load_ca_cert_store(rootcert.c_str(), rootcert.size());
        m_cli->enable_server_certificate_verification(true); // SSL certificate verification
        m_cli->set_connection_timeout(5);
        m_cli->set_read_timeout(5, 0);
        m_cli->set_write_timeout(5, 0);
    }

    // Constructor with url, udid, rootcert, client_cert_path, client_key_path
    RemoteAuth::RemoteAuth(const string& url, const std::string& udid, const string& rootcert, const string& client_cert_path, const string& client_key_path)
        : m_udid(udid), m_cli(std::make_unique<Client>(url, client_cert_path, client_key_path))
    {
        m_cli->load_ca_cert_store(rootcert.c_str(), rootcert.size());
        m_cli->enable_server_certificate_verification(true); // SSL certificate verification
        m_cli->set_connection_timeout(5);
        m_cli->set_read_timeout(5, 0);
        m_cli->set_write_timeout(5, 0);
    }

    RemoteAuth::~RemoteAuth()
    {
        // unique_ptr handles cleanup automatically
    }

	bool RemoteAuth::GenerateGrappa(string& grappa)
	{
        bool ret = false;
        json jreq;
		jreq["udid"] = m_udid;

		auto res = m_cli->Post("/AppleRemoteAuth.aid/GenerateGrappa", jreq.dump(), "application/json");
        auto err = res.error();
		if (err == Error::Success && res->get_header_value("Content-Type")=="application/json") {
			json jres = json::parse(res->body);
			if (jres["ret"]) {
				m_grappa_session_id = jres["grappa_session_id"];
                grappa = base64_decode(jres["grappaData"]);
				ret = true;
			}
			else {
				logger.log("CreateHostGrappa error");
			}
		}
		else {
			logger.log("HTTP invocation error:Error message, %s",httplib::to_string(err).c_str());
		}
		return ret;
	}

	bool RemoteAuth::GenerateRs(const string& grappa, long long dsid)
	{
        //读取rq和rq_sid文件
        bool ret = false;
        try
        {
			auto iosdevice = DeviceManager::get_device(m_udid);
            if (iosdevice->DoPair()) {
                logger.log("udid:%s DoPair Not successful!", m_udid.c_str());
                return ret;
            }
            Afsync afsync(DeviceManager::get_handle(m_udid));
            string rq_data = afsync.ReadRq();
            string rq_sig_data = afsync.ReadRqSig();

            // 通过远程服务器来生成afsync.rs和afsync.rs.sig 文件内容
            json jreq;
            jreq["rq_data"] = base64_encode(rq_data);
            jreq["rq_sig_data"] = base64_encode(rq_sig_data);
            jreq["grappa_session_id"] = m_grappa_session_id;
            jreq["fair_play_certificate"] = base64_encode(iosdevice->FairPlayCertificate());
            jreq["fair_device_type"] = iosdevice->FairPlayDeviceType();
            jreq["KeyTypeSupportVersion"] = iosdevice->KeyTypeSupportVersion();
            jreq["fair_play_guid"] = m_udid;
            jreq["grappa"] = base64_encode(grappa);
            jreq["dsid"] = dsid;

            auto res = m_cli->Post("/AppleRemoteAuth.aid/GenerateRS", jreq.dump(), "application/json");
            auto err = res.error();
            if (err == Error::Success && res->get_header_value("Content-Type") == "application/json") {
                json jres = json::parse(res->body);
                if (jres["ret"]) {
                    string str_rsdata = jres["rs_data"];
                    string str_sigdata = jres["rs_sig_data"];
                    afsync.WriteRs(base64_decode(str_rsdata));
                    afsync.WriteRsSig(base64_decode(str_sigdata));
                    ret = true;
                }
                else {
                    logger.log("udid:%s genreate rs failed!", m_udid.c_str());
                }
            }
            else {
                logger.log("HTTP invocation error:Error message,%s", httplib::to_string(err).c_str());
            }
            return ret;
        }
        catch (const char* e)
        {
            logger.log(e);
            return ret;
        }
	}

	PushAuthorizeInfoOutcome RemoteAuth::PushAuthorizeInfo()
	{
		PushAuthorizeInfoOutcome outcome;
		const auto identityResult = local::ResolveAccountIdentity();
		if (!identityResult.ok) {
			outcome.errorCode = identityResult.errorCode.empty()
				? "IDENTITY_UNREADABLE"
				: identityResult.errorCode;
			outcome.message = identityResult.message;
			outcome.userID = identityResult.identity.userID;
			outcome.dsid = identityResult.identity.dsid;
			logger.log(
				"PushAuthorizeInfo identity validation failed: %s - %s",
				outcome.errorCode.c_str(),
				outcome.message.c_str());
			return outcome;
		}

		std::vector<local::ScInfoFile> files;
		string fileError;
		if (!local::CollectScInfoFiles(
				identityResult.identity.scInfoDirectory,
				files,
				fileError)) {
			outcome.errorCode = "PAYLOAD_FAILED";
			outcome.message = fileError;
			outcome.userID = identityResult.identity.userID;
			outcome.dsid = identityResult.identity.dsid;
			outcome.matchedLow32 = identityResult.identity.userID;
			logger.log("PushAuthorizeInfo payload failed: %s", fileError.c_str());
			return outcome;
		}

		std::uint64_t totalBytes = 0;
		for (const auto& file : files) totalBytes += file.size;

		HardwareInfo hwInfo;
		json hardware;
		hardware["netAdapterSerial"] = hwInfo.NetAdapterSerial();
		hardware["volumeSerial"] = hwInfo.VolumeSerial();
		hardware["systemBiosVersion"] = hwInfo.SystemBiosVersion();
		hardware["processorName"] = hwInfo.ProcessorName();
		hardware["winComputerName"] = hwInfo.WinComputerName();
		hardware["hwProfile"] = hwInfo.HwProfile();

		json fileList = json::array();
		for (const auto& file : files) {
			fileList.push_back({
				{"path", file.relativePath},
				{"size", file.size},
				{"sha256", file.sha256},
				{"encoding", "base64"},
				{"content", base64_encode(file.content)}
			});
		}

		json jreq;
		jreq["schemaVersion"] = 1;
		jreq["account"] = {
			{"userID", identityResult.identity.userID},
			{"dsid", identityResult.identity.dsid},
			{"match", "low32"}
		};
		jreq["scInfo"] = {
			{"rootKind", identityResult.identity.rootKind},
			{"fileCount", files.size()},
			{"totalBytes", totalBytes},
			{"files", std::move(fileList)}
		};
		jreq["hardware"] = std::move(hardware);

		outcome.userID = identityResult.identity.userID;
		outcome.dsid = identityResult.identity.dsid;
		outcome.matchedLow32 = identityResult.identity.userID;
		outcome.fileCount = static_cast<std::uint32_t>(files.size());
		outcome.totalBytes = totalBytes;
		outcome.remoteCallMade = true;

		auto res = m_cli->Post(
			"/AppleRemoteAuth.aid/PushAuthorizeInfo",
			jreq.dump(),
			"application/json");
		const auto err = res.error();
		if (err != Error::Success || !res) {
			outcome.errorCode = "SERVER_FAILED";
			outcome.message = "HTTP error: " + httplib::to_string(err);
			logger.log("PushAuthorizeInfo HTTP error: %s", outcome.message.c_str());
			return outcome;
		}
		if (res->status < 200 || res->status >= 300) {
			outcome.errorCode = "SERVER_FAILED";
			outcome.message = "server returned HTTP " + std::to_string(res->status);
			logger.log("PushAuthorizeInfo %s", outcome.message.c_str());
			return outcome;
		}

		string contentType = res->get_header_value("Content-Type");
		const auto separator = contentType.find(';');
		if (separator != string::npos) contentType.resize(separator);
		contentType.erase(
			std::remove_if(contentType.begin(), contentType.end(), [](unsigned char c) {
				return std::isspace(c);
			}),
			contentType.end());
		std::transform(contentType.begin(), contentType.end(), contentType.begin(), [](unsigned char c) {
			return static_cast<char>(std::tolower(c));
		});
		if (contentType != "application/json") {
			outcome.errorCode = "SERVER_FAILED";
			outcome.message = "unexpected response content type: " + contentType;
			logger.log("PushAuthorizeInfo %s", outcome.message.c_str());
			return outcome;
		}

		try {
			const json jres = json::parse(res->body);
			if (!jres.contains("ret") || !jres["ret"].is_boolean()) {
				outcome.errorCode = "SERVER_FAILED";
				outcome.message = "server response does not contain a boolean ret field";
				logger.log("PushAuthorizeInfo %s", outcome.message.c_str());
				return outcome;
			}

			outcome.ok = jres["ret"].get<bool>();
			if (outcome.ok) {
				outcome.errorCode.clear();
				outcome.message = jres.value("msg", "");
				logger.log("PushAuthorizeInfo successfully.");
			} else {
				outcome.errorCode = "SERVER_FAILED";
				outcome.message = jres.value("msg", "server rejected the push");
				logger.log("PushAuthorizeInfo failed: %s", outcome.message.c_str());
			}
			return outcome;
		}
		catch (const std::exception& e) {
			outcome.errorCode = "SERVER_FAILED";
			outcome.message = "invalid server JSON response: " + string(e.what());
			logger.log("PushAuthorizeInfo %s", outcome.message.c_str());
			return outcome;
		}
	}

}
