#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <sqlite3.h>

// SQLite-backed inventory of vehicle flight logs, local storage state, and
// per-target upload tracking. Thread-safe across index, upload, and API threads.
class LogDatabase
{
public:
	struct UploadState {
		bool uploaded {false};
		bool requested {false};
		bool rejected {false};
		std::string location;
		std::string message;
	};

	struct Entry {
		int64_t id {0};
		std::string path;
		uint32_t size_bytes {0};
		std::optional<int64_t> time_utc;
		std::string local_path;
		bool downloaded {false};
		bool download_requested {false};
		bool present {true};
		int download_failures {0};
		std::string last_error;
		int64_t discovered_at {0};
		std::map<std::string, UploadState> uploads;
	};

	struct Discovered {
		std::string path;
		uint32_t size_bytes {0};
		std::optional<int64_t> time_utc;
		bool stable {true};
	};

	LogDatabase(const std::string& db_path, const std::vector<std::string>& targets);
	~LogDatabase();

	LogDatabase(const LogDatabase&) = delete;
	LogDatabase& operator=(const LogDatabase&) = delete;

	bool ok() const { return _ok; }

	struct SyncResult {
		std::vector<int64_t> inserted;
		size_t present_count {0};
		bool first_ever {false};
	};

	SyncResult sync_index(const std::vector<Discovered>& logs);
	uint64_t revision() const { return _revision.load(std::memory_order_relaxed); }

	void request(const std::vector<int64_t>& ids, const std::vector<std::string>& targets);
	void cancel_requests(const std::vector<int64_t>& ids);

	std::vector<Entry> logs_to_download() const;
	std::vector<Entry> logs_to_upload(const std::string& target) const;

	void mark_downloaded(int64_t id, const std::string& local_path);
	void record_download_failure(int64_t id, const std::string& error);
	void mark_uploaded(int64_t id, const std::string& target, const std::string& location);
	void mark_upload_rejected(int64_t id, const std::string& target, const std::string& message);
	void record_upload_failure(int64_t id, const std::string& target, const std::string& message);

	bool clear_local_file(int64_t id, const std::string& expected_local_path = {});

	std::vector<Entry> all_logs() const;
	std::optional<Entry> log_by_id(int64_t id) const;
	std::optional<int64_t> newest_log_id(const std::vector<int64_t>& among = {}) const;
	bool local_path_in_use(const std::string& local_path, int64_t excluding_id) const;

	std::vector<int64_t> ids_not_downloaded() const;
	std::vector<int64_t> ids_not_uploaded(const std::vector<std::string>& targets) const;

private:
	bool initialize(const std::string& db_path);
	bool create_schema();
	bool migrate_schema();
	void attach_uploads(std::vector<Entry>& entries) const;
	void ensure_upload_rows(int64_t id);

	mutable std::mutex _mutex;
	std::atomic<uint64_t> _revision {0};
	sqlite3* _db {nullptr};
	bool _ok {false};
	std::vector<std::string> _targets;
};
