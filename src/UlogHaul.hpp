#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <mavsdk/mavsdk.h>
#include <mavsdk/plugins/mavlink_passthrough/mavlink_passthrough.h>
#include <mavsdk/plugins/telemetry/telemetry.h>

#include "Config.hpp"
#include "FtpLogFetcher.hpp"
#include "LogDatabase.hpp"
#include "StatusBoard.hpp"
#include "UploadTarget.hpp"
#include "Waiter.hpp"

// Coordinates MAVLink FTP log discovery, atomic downloads, post-ingest
// pipeline hooks, SQLite persistence, and concurrent Flight Review uploads.
class UlogHaul
{
public:
	explicit UlogHaul(const Config& config);
	~UlogHaul();

	UlogHaul(const UlogHaul&) = delete;
	UlogHaul& operator=(const UlogHaul&) = delete;

	bool database_ok() const { return _database.ok(); }

	bool connect();
	void run();
	void stop();

	LogDatabase& database() { return _database; }
	StatusBoard& status() { return *_status; }

	void wake();
	void request_refresh();
	bool delete_local_file(int64_t id);

	std::vector<std::string> enabled_target_names() const;
	std::vector<std::pair<std::string, std::string>> enabled_targets() const;

private:
	void index_loop();
	void upload_loop();

	void install_subscriptions(std::shared_ptr<mavsdk::System> system);
	void on_activity_changed();
	void trigger_index(int passes);

	std::optional<LogDatabase::SyncResult> refresh_index();
	void apply_auto_policy(const LogDatabase::SyncResult& sync);

	void download_pending();
	bool download(const LogDatabase::Entry& entry, const FtpLogFetcher::RemoteLog& remote);
	void run_post_ingest_hook(int64_t id, const std::string& local_path);
	std::string local_path_for(const LogDatabase::Entry& entry);

	void upload_pending(UploadTarget& target);

	bool armed();

	Config _config;
	LogDatabase _database;
	std::shared_ptr<StatusBoard> _status {std::make_shared<StatusBoard>()};
	std::vector<std::unique_ptr<UploadTarget>> _targets;

	std::shared_ptr<mavsdk::Mavsdk> _mavsdk;
	std::shared_ptr<mavsdk::Telemetry> _telemetry;
	std::shared_ptr<mavsdk::MavlinkPassthrough> _passthrough;
	std::mutex _ftp_mutex;
	std::shared_ptr<FtpLogFetcher> _ftp;

	Waiter _index_waiter;
	Waiter _upload_waiter;
	std::thread _upload_thread;

	std::atomic<bool> _connected {false};
	std::atomic<bool> _armed {false};
	std::atomic<bool> _logging {false};
	std::atomic<bool> _is_px4 {false};

	std::atomic<bool> _activity_active {false};
	std::atomic<bool> _activity_settled {false};
	std::atomic<bool> _reconnected {false};
	std::atomic<int> _index_passes {0};
};
