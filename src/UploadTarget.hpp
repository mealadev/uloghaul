#pragma once

#include <chrono>
#include <string>

#include "Config.hpp"

// Flight Review upload endpoint client with reachability/authorization
// cooldowns and streaming multipart upload.
class UploadTarget
{
public:
	enum class Outcome {
		Success,
		Missing,
		Rejected,
		Unauthorized,
		Unreachable,
		Retry,
	};

	struct Result {
		Outcome outcome {Outcome::Retry};
		int status_code {0};
		std::string message;
		std::string location;
	};

	explicit UploadTarget(const UploadTargetConfig& config);

	const std::string& name() const { return _config.name; }
	const std::string& url() const { return _config.url; }
	bool enabled() const { return _config.enabled; }

	Result upload(const std::string& file_path);

private:
	bool reachable();

	UploadTargetConfig _config;

	static constexpr auto kUnreachableCooldown = std::chrono::seconds(60);
	std::chrono::steady_clock::time_point _unreachable_until {};
	bool _reported_unreachable {false};

	static constexpr auto kUnauthorizedCooldown = std::chrono::minutes(5);
	std::chrono::steady_clock::time_point _unauthorized_until {};
};
