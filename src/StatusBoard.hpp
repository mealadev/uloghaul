#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>

// Live operational state shared between the worker loops that update it and
// the HTTP/SSE API server that streams it out.
class StatusBoard
{
public:
	struct Snapshot {
		bool connected {false};
		bool armed {false};
		bool logging {false};
		bool ftp_available {false};
		std::string log_root;

		// 0 when nothing is being transferred.
		int64_t downloading_id {0};
		uint32_t downloaded_bytes {0};
		uint32_t download_total_bytes {0};

		int64_t uploading_id {0};
		std::string uploading_target;

		uint64_t revision {0};
	};

	Snapshot get() const;

	void set_connected(bool connected);
	void set_armed(bool armed);
	void set_logging(bool logging);
	void set_ftp(bool available, const std::string& log_root);
	void set_download(int64_t id, uint32_t transferred, uint32_t total);
	void set_upload(int64_t id, const std::string& target);

	void notify();
	Snapshot wait_for_change(uint64_t known_revision, std::chrono::milliseconds timeout) const;

	void shutdown();
	bool stopped() const;

private:
	void bump();

	mutable std::mutex _mutex;
	mutable std::condition_variable _cv;
	Snapshot _snapshot;
	bool _stopped {false};
};
