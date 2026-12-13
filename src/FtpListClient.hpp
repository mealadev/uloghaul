#pragma once

#include <mavsdk/system.h>
#include <mavsdk/plugins/mavlink_passthrough/mavlink_passthrough.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// Minimal MAVLink FTP client for directory listings preserving entry sizes
// and modification timestamps (ListDirectoryWithTime with fallback to
// ListDirectory). Bulk file transfers use MAVSDK's Ftp plugin.
class FtpListClient
{
public:
	struct Entry {
		std::string name;
		bool is_directory {false};
		uint32_t size_bytes {0};
		std::optional<int64_t> mtime_utc;
	};

	enum class Result {
		Success,
		Timeout,
		FileNotFound,
		ProtocolError,
		Stopped
	};

	explicit FtpListClient(std::shared_ptr<mavsdk::System> system);
	~FtpListClient();

	void reset_sessions();
	Result list_directory(const std::string& path, std::vector<Entry>& entries);
	void stop();

private:
	static constexpr uint8_t kOpcodeResetSessions = 2;
	static constexpr uint8_t kOpcodeListDirectory = 3;
	static constexpr uint8_t kOpcodeListDirectoryWithTime = 16;
	static constexpr uint8_t kOpcodeAck = 128;
	static constexpr uint8_t kOpcodeNak = 129;

	static constexpr uint8_t kErrFailErrno = 2;
	static constexpr uint8_t kErrEOF = 6;
	static constexpr uint8_t kErrUnknownCommand = 7;
	static constexpr uint8_t kErrFileNotFound = 10;

	static constexpr size_t kMaxDataLength = 239;
	static constexpr size_t kMaxEntries = 20000;
	static constexpr int kMaxRoundTrips = 2000;

	struct __attribute__((packed)) PayloadHeader {
		uint16_t seq_number;
		uint8_t session;
		uint8_t opcode;
		uint8_t size;
		uint8_t req_opcode;
		uint8_t burst_complete;
		uint8_t padding;
		uint32_t offset;
		uint8_t data[kMaxDataLength];
	};

	static_assert(sizeof(PayloadHeader) == 251, "PayloadHeader must fill the FILE_TRANSFER_PROTOCOL payload");

	struct State {
		std::mutex mutex;
		std::condition_variable cv;
		std::optional<PayloadHeader> reply;
		uint16_t expected_seq {0};
		std::optional<uint8_t> expected_req_opcode;
		bool should_exit {false};
	};

	static void handle_message(State& state, uint8_t our_sysid, uint8_t our_compid,
				   const mavlink_message_t& message);

	bool transact(uint8_t opcode, const std::string& path, uint32_t offset, PayloadHeader& reply);
	void send_request(const PayloadHeader& request);

	static void parse_entries(const PayloadHeader& reply, std::vector<Entry>& entries, uint32_t& next_offset);

	std::shared_ptr<mavsdk::MavlinkPassthrough> _passthrough;
	mavsdk::MavlinkPassthrough::MessageHandle _subscription;

	std::shared_ptr<State> _state {std::make_shared<State>()};

	uint16_t _seq {0};
	bool _with_time_supported {true};
};
