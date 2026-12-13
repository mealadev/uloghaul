#include "Config.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <stdexcept>

#include <toml.hpp>

namespace fs = std::filesystem;

namespace
{

std::string env_or(const char* name, const std::string& fallback)
{
	const char* value = std::getenv(name);
	return value != nullptr && value[0] != '\0' ? value : fallback;
}

std::string with_trailing_slash(std::string path)
{
	if (!path.empty() && path.back() != '/') {
		path += '/';
	}

	return path;
}

std::string trim(std::string text)
{
	const auto first = text.find_first_not_of(" \t\r\n");

	if (first == std::string::npos) {
		return {};
	}

	const auto last = text.find_last_not_of(" \t\r\n");
	return text.substr(first, last - first + 1);
}

} // namespace

std::string resolve_config_path(int argc, char** argv)
{
	for (int i = 1; i < argc; i++) {
		const std::string arg = argv[i];

		if (arg == "--config" && i + 1 < argc) {
			return argv[i + 1];
		}

		if (arg.rfind("--config=", 0) == 0) {
			return arg.substr(std::string("--config=").size());
		}
	}

	const std::string home = env_or("HOME", "/tmp");
	const auto user_config = fs::path(home) / ".config/uloghaul/config.toml";
	const auto installed_config = fs::path("/etc/uloghaul/config.toml");

	return (fs::exists(user_config) ? user_config : installed_config).string();
}

Config load_config(const std::string& path)
{
	toml::table file;

	try {
		file = toml::parse_file(path);

	} catch (const toml::parse_error& error) {
		std::ostringstream message;
		message << "could not parse " << path << ": " << error.description();
		throw std::runtime_error(message.str());
	}

	Config config;

	config.connection_url = trim(file["connection_url"].value_or("udp://:14551"));

	if (config.connection_url.empty()) {
		throw std::runtime_error("connection_url must not be empty");
	}

	const std::string level_text = file["log_level"].value_or("info");

	if (!logging::parse_level(level_text, config.log_level)) {
		LOG_WARN("Unknown log_level \"" << level_text << "\", using info");
	}

	const std::string home = env_or("HOME", "/tmp");
	const std::string xdg_data = env_or("XDG_DATA_HOME", home + "/.local/share");
	const std::string default_data = xdg_data + "/uloghaul/";

	const auto data = file["data"];
	const auto api = file["api"];
	const auto download = file["download"];
	const auto upload = file["upload"];
	const auto local = file["upload_local"];
	const auto remote = file["upload_remote"];

	config.data_directory = with_trailing_slash(
					data["directory"].value_or(default_data));
	config.logs_directory = config.data_directory + "logs/";

	config.api_enabled = api["enabled"].value_or(config.api_enabled);
	config.api_bind = trim(api["bind"].value_or(config.api_bind));
	const int64_t port = api["port"].value_or<int64_t>(config.api_port);

	if (port <= 0 || port > 65535) {
		throw std::runtime_error("api.port must be between 1 and 65535");
	}

	config.api_port = static_cast<uint16_t>(port);

	config.auto_download = download["auto"].value_or(config.auto_download);
	config.download_latest_on_first_start =
		download["latest_on_first_start"].value_or(config.download_latest_on_first_start);
	config.max_auto_queue = std::max(0, download["max_auto_queue"].value_or(config.max_auto_queue));
	config.remote_log_directory = trim(download["remote_directory"].value_or(""));
	config.use_burst = download["use_burst"].value_or(true);

	config.auto_upload = upload["auto"].value_or(config.auto_upload);
	config.upload_interval_s = std::max(1, upload["interval"].value_or(config.upload_interval_s));
	config.post_ingest_cmd = trim(upload["post_ingest_cmd"].value_or(""));

	config.local.name = kTargetLocal;
	config.local.url = trim(local["url"].value_or("http://127.0.0.1:5006"));
	config.local.enabled = local["enabled"].value_or(true);
	config.local.public_logs = local["public"].value_or(true);
	config.local.email = trim(local["email"].value_or(""));
	config.local.api_key = trim(local["api_key"].value_or(""));

	config.remote.name = kTargetRemote;
	config.remote.url = trim(remote["url"].value_or("https://review.px4.io"));
	config.remote.enabled = remote["enabled"].value_or(false);
	config.remote.public_logs = remote["public"].value_or(false);
	config.remote.email = trim(remote["email"].value_or(""));
	config.remote.api_key = trim(remote["api_key"].value_or(""));

	if (config.local.url.empty()) {
		config.local.enabled = false;
	}

	if (config.remote.url.empty()) {
		config.remote.enabled = false;
	}

	return config;
}
