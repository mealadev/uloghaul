#include "UlogHaul.hpp"
#include "Log.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <sstream>

#include <mavsdk/log_callback.h>

namespace fs = std::filesystem;

namespace
{

constexpr int kMaxConsecutiveUploadRetries = 3;
constexpr int kStabilityPasses = 3;
constexpr auto kFastIndexInterval = std::chrono::seconds(5);
constexpr auto kIdleInterval = std::chrono::seconds(60);
constexpr auto kSettleDelay = std::chrono::seconds(3);

std::string human_size(uintmax_t bytes)
{
	std::ostringstream out;
	out << std::fixed << std::setprecision(1) << bytes / 1e6 << " MB";
	return out.str();
}

std::string shell_quote(const std::string& value)
{
	std::string quoted = "'";

	for (char c : value) {
		if (c == '\'') {
			quoted += "'\\''";

		} else {
			quoted += c;
		}
	}

	quoted += "'";
	return quoted;
}

std::string replace_all(std::string text, const std::string& from, const std::string& to)
{
	size_t pos = 0;

	while ((pos = text.find(from, pos)) != std::string::npos) {
		text.replace(pos, from.size(), to);
		pos += to.size();
	}

	return text;
}

} // namespace

UlogHaul::UlogHaul(const Config& config)
	: _config(config)
	, _database(config.data_directory + "uloghaul.db",
		    std::vector<std::string> {kTargetLocal, kTargetRemote})
{
	mavsdk::log::subscribe([](...) { return true; });

	std::error_code ec;
	fs::create_directories(_config.logs_directory, ec);

	for (const auto* target : _config.targets()) {
		_targets.push_back(std::make_unique<UploadTarget>(*target));
	}
}

UlogHaul::~UlogHaul()
{
	stop();

	if (_upload_thread.joinable()) {
		_upload_thread.join();
	}

	_ftp.reset();
	_passthrough.reset();
	_telemetry.reset();
	_mavsdk.reset();
}

std::vector<std::pair<std::string, std::string>> UlogHaul::enabled_targets() const
{
	std::vector<std::pair<std::string, std::string>> targets;

	for (const auto& target : _targets) {
		if (target->enabled()) {
			targets.emplace_back(target->name(), target->url());
		}
	}

	return targets;
}

std::vector<std::string> UlogHaul::enabled_target_names() const
{
	std::vector<std::string> names;

	for (const auto& target : _targets) {
		if (target->enabled()) {
			names.push_back(target->name());
		}
	}

	return names;
}

void UlogHaul::stop()
{
	_index_waiter.stop();
	_upload_waiter.stop();
	_status->shutdown();

	std::shared_ptr<FtpLogFetcher> ftp;
	{
		std::lock_guard<std::mutex> lock(_ftp_mutex);
		ftp = _ftp;
	}

	if (ftp) {
		ftp->stop();
	}
}

void UlogHaul::wake()
{
	trigger_index(1);
	_upload_waiter.wake();
}

void UlogHaul::request_refresh()
{
	trigger_index(2);
}

void UlogHaul::trigger_index(int passes)
{
	int current = _index_passes.load();

	while (current < passes && !_index_passes.compare_exchange_weak(current, passes)) {
	}

	_index_waiter.wake();
}

bool UlogHaul::armed()
{
	return _armed.load();
}

bool UlogHaul::connect()
{
	while (!_index_waiter.stopped()) {
		LOG("Connecting to " << _config.connection_url);

		_mavsdk = std::make_shared<mavsdk::Mavsdk>(
				  mavsdk::Mavsdk::Configuration(1, MAV_COMP_ID_ONBOARD_COMPUTER, true));

		if (_mavsdk->add_any_connection(_config.connection_url) != mavsdk::ConnectionResult::Success) {
			LOG_ERROR("Could not open " << _config.connection_url);
			_mavsdk.reset();

			if (_index_waiter.wait(std::chrono::seconds(5))) {
				return false;
			}

			continue;
		}

		auto system = _mavsdk->first_autopilot(3.0);

		if (!system) {
			_mavsdk.reset();
			continue;
		}

		LOG("Connected to the autopilot");

		_connected = true;
		_status->set_connected(true);

		install_subscriptions(system.value());

		FtpLogFetcher::Settings settings = {
			.temp_directory = _config.data_directory + "tmp/",
			.remote_directory = _config.remote_log_directory,
			.use_burst = _config.use_burst,
		};
		{
			std::lock_guard<std::mutex> lock(_ftp_mutex);
			_ftp = std::make_shared<FtpLogFetcher>(system.value(), settings);
		}

		if (_index_waiter.stopped()) {
			_ftp->stop();
			return false;
		}

		_ftp->reset_sessions();

		trigger_index(kStabilityPasses);
		return true;
	}

	return false;
}

void UlogHaul::install_subscriptions(std::shared_ptr<mavsdk::System> system)
{
	_telemetry = std::make_shared<mavsdk::Telemetry>(system);
	_passthrough = std::make_shared<mavsdk::MavlinkPassthrough>(system);

	_telemetry->subscribe_armed([this](bool armed) {
		if (_armed.exchange(armed) == armed) {
			return;
		}

		_status->set_armed(armed);
		on_activity_changed();
	});

	const uint8_t autopilot_sysid = _passthrough->get_target_sysid();

	_passthrough->subscribe_message(MAVLINK_MSG_ID_HEARTBEAT,
	[this, autopilot_sysid](const mavlink_message_t& message) {
		if (message.sysid != autopilot_sysid || message.compid != MAV_COMP_ID_AUTOPILOT1) {
			return;
		}

		mavlink_heartbeat_t heartbeat;
		mavlink_msg_heartbeat_decode(&message, &heartbeat);
		_is_px4 = heartbeat.autopilot == MAV_AUTOPILOT_PX4;
	});

	_passthrough->subscribe_message(MAVLINK_MSG_ID_SYS_STATUS,
	[this, autopilot_sysid](const mavlink_message_t& message) {
		if (message.sysid != autopilot_sysid || message.compid != MAV_COMP_ID_AUTOPILOT1) {
			return;
		}

		mavlink_sys_status_t sys_status;
		mavlink_msg_sys_status_decode(&message, &sys_status);

		const bool logging = _is_px4.load()
				     && (sys_status.onboard_control_sensors_enabled & MAV_SYS_STATUS_LOGGING);

		if (_logging.exchange(logging) == logging) {
			return;
		}

		_status->set_logging(logging);
		on_activity_changed();
	});

	system->subscribe_is_connected([this](bool connected) {
		if (_connected.exchange(connected) == connected) {
			return;
		}

		_status->set_connected(connected);

		if (connected) {
			LOG("Autopilot reconnected");
			_reconnected = true;
			_index_waiter.wake();
			return;
		}

		LOG_WARN("Autopilot connection lost");
		_armed = false;
		_logging = false;
		_activity_active = false;
		_status->set_armed(false);
		_status->set_logging(false);
		_status->set_ftp(false, "");
	});
}

void UlogHaul::on_activity_changed()
{
	const bool active = _armed.load() || _logging.load();

	if (_activity_active.exchange(active) == active) {
		return;
	}

	if (active) {
		_index_waiter.wake();
		return;
	}

	if (_connected.load()) {
		_activity_settled = true;
		_index_waiter.wake();
	}
}

void UlogHaul::run()
{
	_upload_thread = std::thread(&UlogHaul::upload_loop, this);
	index_loop();

	_upload_waiter.stop();

	if (_upload_thread.joinable()) {
		_upload_thread.join();
	}
}

void UlogHaul::index_loop()
{
	while (!_index_waiter.stopped()) {
		if (_armed.load()) {
			if (_index_waiter.wait(kIdleInterval)) {
				break;
			}

			continue;
		}

		if (_activity_settled.exchange(false)) {
			LOG("Flight finished, looking for a new log");

			if (_index_waiter.wait(kSettleDelay)) {
				break;
			}

			trigger_index(kStabilityPasses);
		}

		if (_reconnected.exchange(false)) {
			_ftp->reset_sessions();
			trigger_index(kStabilityPasses);
		}

		if (_connected.load() && _index_passes.load() > 0) {
			if (const auto sync = refresh_index(); sync.has_value()) {
				apply_auto_policy(sync.value());
				download_pending();
			}

			_index_passes--;
		}

		const bool busy = _connected.load() && _index_passes.load() > 0;

		if (_index_waiter.wait(busy ? kFastIndexInterval : kIdleInterval)) {
			break;
		}
	}

	LOG_DEBUG("Index loop finished");
}

std::optional<LogDatabase::SyncResult> UlogHaul::refresh_index()
{
	if (!_ftp->refresh()) {
		_status->set_ftp(false, "");
		return std::nullopt;
	}

	std::vector<LogDatabase::Discovered> discovered;
	size_t growing = 0;

	for (const auto& log : _ftp->logs()) {
		if (!log.stable) {
			growing++;
		}

		discovered.push_back({log.relative_path, log.size_bytes, log.time_utc, log.stable});
	}

	const LogDatabase::SyncResult sync = _database.sync_index(discovered);

	const std::string root = _ftp->root();
	_status->set_ftp(true, root);

	LOG_DEBUG("Indexed " << sync.present_count << " logs in " << root
		  << (growing > 0 ? " (" + std::to_string(growing) + " still being written)" : ""));

	return sync;
}

void UlogHaul::apply_auto_policy(const LogDatabase::SyncResult& sync)
{
	if (!_config.auto_download) {
		return;
	}

	const std::vector<std::string> upload_to =
		_config.auto_upload ? enabled_target_names() : std::vector<std::string> {};

	if (sync.first_ever) {
		if (!_config.download_latest_on_first_start) {
			LOG("First index: " << sync.present_count << " logs on the vehicle, none queued "
			    "(download.latest_on_first_start is off)");
			return;
		}

		const auto newest = _database.newest_log_id();

		if (newest.has_value()) {
			_database.request({newest.value()}, upload_to);
			LOG("First index: " << sync.present_count << " logs on the vehicle, queueing only the "
			    "newest. Use the HTTP API to fetch any of the others.");
		}

		return;
	}

	if (sync.inserted.empty()) {
		return;
	}

	if (_config.max_auto_queue > 0 && static_cast<int>(sync.inserted.size()) > _config.max_auto_queue) {
		const auto newest = _database.newest_log_id(sync.inserted);

		if (newest.has_value()) {
			_database.request({newest.value()}, upload_to);
		}

		LOG_WARN(sync.inserted.size() << " new logs appeared at once, which looks like a different SD card. "
			 "Queued only the newest; use the HTTP API for the rest.");
		return;
	}

	_database.request(sync.inserted, upload_to);
	LOG("Queued " << sync.inserted.size() << (sync.inserted.size() == 1 ? " new log" : " new logs"));
}

void UlogHaul::download_pending()
{
	const auto pending = _database.logs_to_download();

	if (pending.empty()) {
		return;
	}

	size_t index = 0;
	std::error_code ec;

	for (const auto& entry : pending) {
		if (_index_waiter.stopped()) {
			return;
		}

		if (armed()) {
			LOG("Vehicle armed, pausing downloads");
			return;
		}

		index++;

		const FtpLogFetcher::RemoteLog* remote = _ftp->find(entry.path, entry.size_bytes);

		if (remote == nullptr) {
			LOG_DEBUG(entry.path << " is no longer in the index, skipping");
			continue;
		}

		const auto space = fs::space(_config.logs_directory, ec);

		if (!ec && space.available < static_cast<uintmax_t>(entry.size_bytes) * 2) {
			LOG_ERROR("Only " << human_size(space.available) << " free in "
				  << _config.logs_directory << "; delete downloaded logs to make room");
			return;
		}

		LOG("Downloading " << index << "/" << pending.size() << ": " << entry.path
		    << " (" << human_size(entry.size_bytes) << ")");

		if (download(entry, *remote)) {
			_upload_waiter.wake();

		} else {
			_database.record_download_failure(entry.id, "download failed");
			_status->notify();
		}
	}
}

bool UlogHaul::download(const LogDatabase::Entry& entry, const FtpLogFetcher::RemoteLog& remote)
{
	const std::string local_path = local_path_for(entry);
	const auto started = std::chrono::steady_clock::now();

	_status->set_download(entry.id, 0, entry.size_bytes);

	auto last_published = std::make_shared<std::chrono::steady_clock::time_point>(started);

	auto progress = [status = _status, last_published, id = entry.id](uint32_t transferred, uint32_t total) {
		const auto now = std::chrono::steady_clock::now();

		if (now - *last_published < std::chrono::milliseconds(500)) {
			return;
		}

		*last_published = now;
		status->set_download(id, transferred, total);
	};

	const bool ok = _ftp->download(remote, local_path, progress);

	_status->set_download(0, 0, 0);

	if (!ok) {
		return false;
	}

	const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
	std::ostringstream rate;
	rate << std::fixed << std::setprecision(1) << (seconds > 0 ? entry.size_bytes / seconds / 1e3 : 0.);
	LOG("Downloaded " << entry.path << " in " << std::fixed << std::setprecision(1) << seconds
	    << "s (" << rate.str() << " kB/s)");

	_database.mark_downloaded(entry.id, local_path);
	run_post_ingest_hook(entry.id, local_path);
	_status->notify();
	return true;
}

void UlogHaul::run_post_ingest_hook(int64_t id, const std::string& local_path)
{
	if (_config.post_ingest_cmd.empty()) {
		return;
	}

	std::string cmd = replace_all(_config.post_ingest_cmd, "{path}", shell_quote(local_path));
	cmd = replace_all(cmd, "{id}", std::to_string(id));

	LOG_DEBUG("Running post-ingest hook: " << cmd);
	const int rc = std::system(cmd.c_str());

	if (rc != 0) {
		LOG_WARN("Post-ingest hook exited with status " << rc << " for " << local_path);
	}
}

std::string UlogHaul::local_path_for(const LogDatabase::Entry& entry)
{
	std::string name = entry.path;
	std::replace(name.begin(), name.end(), '/', '_');

	const std::string path = _config.logs_directory + name;

	if (_database.local_path_in_use(path, entry.id)) {
		return _config.logs_directory + std::to_string(entry.id) + "_" + name;
	}

	return path;
}

bool UlogHaul::delete_local_file(int64_t id)
{
	const auto entry = _database.log_by_id(id);

	if (!entry.has_value()) {
		return false;
	}

	if (!entry->local_path.empty()) {
		std::error_code ec;
		fs::remove(entry->local_path, ec);

		if (ec) {
			LOG_WARN("Could not remove " << entry->local_path << ": " << ec.message());
		}
	}

	_database.clear_local_file(id);
	return true;
}

void UlogHaul::upload_loop()
{
	while (!_upload_waiter.stopped()) {
		for (auto& target : _targets) {
			if (_upload_waiter.stopped()) {
				break;
			}

			if (target->enabled()) {
				upload_pending(*target);
			}
		}

		if (_upload_waiter.wait(std::chrono::seconds(_config.upload_interval_s))) {
			break;
		}
	}

	LOG_DEBUG("Upload loop finished");
}

void UlogHaul::upload_pending(UploadTarget& target)
{
	const auto pending = _database.logs_to_upload(target.name());

	if (pending.empty()) {
		return;
	}

	LOG_DEBUG("Uploading " << pending.size() << " logs to " << target.name());

	int consecutive_retries = 0;

	for (const auto& entry : pending) {
		if (_upload_waiter.stopped() || armed()) {
			return;
		}

		_status->set_upload(entry.id, target.name());

		const UploadTarget::Result result = target.upload(entry.local_path);

		_status->set_upload(0, "");
		const auto notify = [this] { _status->notify(); };

		switch (result.outcome) {
		case UploadTarget::Outcome::Success:
			LOG("Uploaded " << entry.path << " to " << target.name()
			    << (result.location.empty() ? "" : ": " + target.url() + result.location));
			_database.mark_uploaded(entry.id, target.name(), result.location);
			notify();
			consecutive_retries = 0;
			break;

		case UploadTarget::Outcome::Missing:
			if (_database.clear_local_file(entry.id, entry.local_path)) {
				LOG_WARN(entry.local_path << " is gone; queueing it to be fetched again");
				_database.request({entry.id}, {target.name()});
				_index_waiter.wake();
			}

			consecutive_retries = 0;
			break;

		case UploadTarget::Outcome::Rejected:
			LOG_WARN(target.name() << " rejected " << entry.path << ": " << result.message);
			_database.mark_upload_rejected(entry.id, target.name(), result.message);
			notify();
			consecutive_retries = 0;
			break;

		case UploadTarget::Outcome::Unauthorized:
			LOG_WARN(target.name() << " will not accept uploads from this account ("
				 << result.status_code << "): " << result.message);
			LOG_WARN("Pausing " << target.name() << " uploads; retrying every few minutes "
				 "until the account is authorized");
			_database.record_upload_failure(entry.id, target.name(), result.message);
			notify();
			return;

		case UploadTarget::Outcome::Unreachable:
			return;

		case UploadTarget::Outcome::Retry:
			LOG_WARN("Upload of " << entry.path << " to " << target.name() << " failed ("
				 << result.status_code << "): " << result.message << "; will retry");
			_database.record_upload_failure(entry.id, target.name(), result.message);
			notify();

			if (++consecutive_retries >= kMaxConsecutiveUploadRetries) {
				LOG_WARN(target.name() << " failed " << consecutive_retries
					 << " uploads in a row, leaving the rest for the next cycle");
				return;
			}

			break;
		}
	}
}
