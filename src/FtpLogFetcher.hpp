#pragma once

#include <mavsdk/system.h>
#include <mavsdk/plugins/ftp/ftp.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "FtpListClient.hpp"

// Indexes and downloads flight logs over MAVLink FTP.
class FtpLogFetcher
{
public:
	struct RemoteLog {
		std::string relative_path;
		uint32_t size_bytes {0};
		std::optional<int64_t> time_utc;
		bool stable {false};
	};

	struct Settings {
		std::string temp_directory;
		std::string remote_directory;
		bool use_burst {true};
	};

	using ProgressCallback = std::function<void(uint32_t bytes_transferred, uint32_t total_bytes)>;

	FtpLogFetcher(std::shared_ptr<mavsdk::System> system, const Settings& settings);

	void reset_sessions();
	bool refresh();

	bool available() const { return !_root.empty(); }
	const std::string& root() const { return _root; }
	const std::vector<RemoteLog>& logs() const { return _logs; }

	const RemoteLog* find(const std::string& relative_path, uint32_t size_bytes) const;
	bool download(const RemoteLog& log, const std::string& local_path, const ProgressCallback& progress);

	void stop();

private:
	bool build_index(const std::string& root, std::vector<RemoteLog>& logs);
	void publish_index(std::vector<RemoteLog>&& logs);

	std::shared_ptr<FtpListClient> _list_client;
	std::shared_ptr<mavsdk::Ftp> _ftp;
	Settings _settings;

	std::string _root;
	std::vector<RemoteLog> _logs;
	std::map<std::string, uint32_t> _previous_sizes;

	bool _reported_unavailable {false};
	std::atomic<bool> _should_exit {false};
};
