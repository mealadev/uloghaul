#include "ApiServer.hpp"
#include "Config.hpp"
#include "Log.hpp"
#include "UlogHaul.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>

#include <httplib.h>
#include <nlohmann/json.hpp>

using json = nlohmann::json;

namespace
{

constexpr auto kEventKeepalive = std::chrono::seconds(15);
constexpr size_t kWorkerThreads = 16;
constexpr size_t kMaxStreams = 8;
constexpr size_t kMaxRequestBody = 1 << 20;

std::string iso8601_utc(int64_t time_utc)
{
	char buffer[sizeof "2026-07-28T10:30:00Z"];
	const auto as_time_t = static_cast<time_t>(time_utc);
	std::tm tm {};

	if (gmtime_r(&as_time_t, &tm) == nullptr || strftime(buffer, sizeof(buffer), "%FT%TZ", &tm) == 0) {
		return {};
	}

	return buffer;
}

json to_json(const LogDatabase::Entry& entry)
{
	json uploads = json::object();

	for (const auto& [target, state] : entry.uploads) {
		uploads[target] = {
			{"uploaded", state.uploaded},
			{"requested", state.requested},
			{"rejected", state.rejected},
			{"location", state.location},
			{"message", state.message},
		};
	}

	const auto slash = entry.path.find_last_of('/');

	return {
		{"id", entry.id},
		{"path", entry.path},
		{"name", slash == std::string::npos ? entry.path : entry.path.substr(slash + 1)},
		{"size_bytes", entry.size_bytes},
		{"time_utc", entry.time_utc.has_value() ? json(entry.time_utc.value()) : json(nullptr)},
		{"date", entry.time_utc.has_value() ? iso8601_utc(entry.time_utc.value()) : ""},
		{"present", entry.present},
		{"downloaded", entry.downloaded},
		{"download_requested", entry.download_requested},
		{"download_failures", entry.download_failures},
		{"last_error", entry.last_error},
		{"uploads", uploads},
	};
}

json to_json(const StatusBoard::Snapshot& snapshot)
{
	return {
		{"connected", snapshot.connected},
		{"armed", snapshot.armed},
		{"logging", snapshot.logging},
		{"ftp_available", snapshot.ftp_available},
		{"log_root", snapshot.log_root},
		{"downloading_id", snapshot.downloading_id},
		{"downloaded_bytes", snapshot.downloaded_bytes},
		{"download_total_bytes", snapshot.download_total_bytes},
		{"uploading_id", snapshot.uploading_id},
		{"uploading_target", snapshot.uploading_target},
		{"revision", snapshot.revision},
	};
}

bool parse_body(const httplib::Request& request, httplib::Response& response, json& out)
{
	if (request.body.empty()) {
		out = json::object();
		return true;
	}

	out = json::parse(request.body, nullptr, false);

	if (out.is_discarded() || !out.is_object()) {
		response.status = 400;
		response.set_content(json {{"error", "body must be a JSON object"}}.dump(), "application/json");
		return false;
	}

	return true;
}

std::vector<int64_t> ids_from(const json& body)
{
	std::vector<int64_t> ids;

	if (!body.contains("ids") || !body["ids"].is_array()) {
		return ids;
	}

	for (const auto& id : body["ids"]) {
		if (id.is_number_integer()) {
			ids.push_back(id.get<int64_t>());
		}
	}

	return ids;
}

json targets_json(UlogHaul& haul)
{
	json targets = json::array();

	for (const auto& [name, url] : haul.enabled_targets()) {
		targets.push_back(json {{"name", name}, {"url", url}});
	}

	return targets;
}

json list_payload(LogDatabase& database, const StatusBoard::Snapshot& snapshot, const json& targets)
{
	json logs = json::array();

	for (const auto& entry : database.all_logs()) {
		logs.push_back(to_json(entry));
	}

	return {{"logs", logs}, {"status", to_json(snapshot)}, {"targets", targets}};
}

} // namespace

ApiServer::ApiServer(const Settings& settings, UlogHaul& haul)
	: _settings(settings)
	, _haul(haul)
	, _server(std::make_unique<httplib::Server>())
{
	install_routes();
}

ApiServer::~ApiServer()
{
	stop();
}

bool ApiServer::start()
{
	_server->new_task_queue = [] { return new httplib::ThreadPool(kWorkerThreads); };
	_server->set_payload_max_length(kMaxRequestBody);

	if (!_server->bind_to_port(_settings.bind, _settings.port)) {
		LOG_ERROR("Could not bind the API to " << _settings.bind << ":" << _settings.port);
		return false;
	}

	_thread = std::thread([this] { _server->listen_after_bind(); });
	LOG("API listening on " << _settings.bind << ":" << _settings.port);
	return true;
}

void ApiServer::stop()
{
	_stopping = true;
	_haul.status().shutdown();

	if (_server) {
		_server->stop();
	}

	if (_thread.joinable()) {
		_thread.join();
	}
}

void ApiServer::install_routes()
{
	auto& database = _haul.database();

	_server->Get("/status", [this](const httplib::Request&, httplib::Response & response) {
		json payload = to_json(_haul.status().get());
		payload["targets"] = targets_json(_haul);
		response.set_content(payload.dump(), "application/json");
	});

	_server->Get("/logs", [this, &database](const httplib::Request&, httplib::Response & response) {
		const json payload =
			list_payload(database, _haul.status().get(), targets_json(_haul));
		response.set_content(payload.dump(), "application/json");
	});

	_server->Get("/events", [this, &database](const httplib::Request&, httplib::Response & response) {
		if (_streams.fetch_add(1) >= kMaxStreams) {
			_streams--;
			response.status = 503;
			response.set_content(json {{"error", "too many event streams"}}.dump(), "application/json");
			return;
		}

		response.set_header("Cache-Control", "no-cache");
		response.set_header("X-Accel-Buffering", "no");

		auto seen_status = std::make_shared<uint64_t>(UINT64_MAX);
		auto seen_logs = std::make_shared<uint64_t>(UINT64_MAX);

		response.set_chunked_content_provider("text/event-stream",
		[this, &database, seen_status, seen_logs](size_t, httplib::DataSink & sink) {
			StatusBoard& status = _haul.status();

			if (_stopping.load() || status.stopped()) {
				sink.done();
				return true;
			}

			const auto snapshot = status.wait_for_change(*seen_status, kEventKeepalive);
			const uint64_t log_revision = database.revision();

			if (snapshot.revision == *seen_status && log_revision == *seen_logs) {
				static constexpr char keepalive[] = ": keepalive\n\n";
				return sink.write(keepalive, sizeof(keepalive) - 1);
			}

			*seen_status = snapshot.revision;

			std::string message;

			if (log_revision != *seen_logs) {
				*seen_logs = log_revision;
				message = "event: logs\ndata: "
					  + list_payload(database, snapshot, targets_json(_haul)).dump();

			} else {
				message = "event: status\ndata: " + to_json(snapshot).dump();
			}

			message += "\n\n";
			return sink.write(message.data(), message.size());
		},
		[this](bool) { _streams--; });
	});

	_server->Post("/refresh", [this](const httplib::Request&, httplib::Response & response) {
		_haul.request_refresh();
		response.set_content(json {{"refreshing", true}}.dump(), "application/json");
	});

	_server->Post("/logs/download", [this, &database](const httplib::Request & request, httplib::Response & response) {
		json body;

		if (!parse_body(request, response, body)) {
			return;
		}

		const std::vector<int64_t> ids =
			body.value("all", false) ? database.ids_not_downloaded() : ids_from(body);

		const std::vector<std::string> targets =
			body.value("upload", true) ? _haul.enabled_target_names() : std::vector<std::string> {};

		database.request(ids, targets);
		_haul.wake();
		_haul.status().notify();

		response.set_content(json {{"queued", ids.size()}}.dump(), "application/json");
	});

	_server->Post("/logs/upload", [this, &database](const httplib::Request & request, httplib::Response & response) {
		json body;

		if (!parse_body(request, response, body)) {
			return;
		}

		std::vector<std::string> targets = _haul.enabled_target_names();

		if (body.contains("targets") && body["targets"].is_array()) {
			std::vector<std::string> requested;

			for (const auto& target : body["targets"]) {
				if (target.is_string()) {
					const std::string name = target.get<std::string>();

					if (std::find(targets.begin(), targets.end(), name) != targets.end()) {
						requested.push_back(name);
					}
				}
			}

			targets = requested;
		}

		if (targets.empty()) {
			response.status = 400;
			response.set_content(json {{"error", "no enabled upload target named"}}.dump(),
			"application/json");
			return;
		}

		const std::vector<int64_t> ids =
			body.value("all", false) ? database.ids_not_uploaded(targets) : ids_from(body);

		database.request(ids, targets);
		_haul.wake();
		_haul.status().notify();

		response.set_content(json {{"queued", ids.size()}}.dump(), "application/json");
	});

	_server->Post("/logs/cancel", [this, &database](const httplib::Request & request, httplib::Response & response) {
		json body;

		if (!parse_body(request, response, body)) {
			return;
		}

		const std::vector<int64_t> ids = ids_from(body);
		database.cancel_requests(ids);
		_haul.wake();
		_haul.status().notify();

		response.set_content(json {{"cancelled", ids.size()}}.dump(), "application/json");
	});

	_server->Delete(R"(/logs/(\d+)/file)", [this](const httplib::Request & request, httplib::Response & response) {
		int64_t id = 0;

		try {
			id = std::stoll(request.matches[1]);

		} catch (const std::exception&) {
			response.status = 404;
			response.set_content(json {{"error", "no such log"}}.dump(), "application/json");
			return;
		}

		if (!_haul.delete_local_file(id)) {
			response.status = 404;
			response.set_content(json {{"error", "no such log"}}.dump(), "application/json");
			return;
		}

		_haul.status().notify();
		response.set_content(json {{"deleted", id}}.dump(), "application/json");
	});

	_server->set_exception_handler([](const httplib::Request&, httplib::Response & response,
	std::exception_ptr exception) {
		std::string message = "internal error";

		try {
			std::rethrow_exception(exception);

		} catch (const std::exception& error) {
			message = error.what();
		}

		LOG_ERROR("API request failed: " << message);
		response.status = 500;
		response.set_content(json {{"error", message}}.dump(), "application/json");
	});
}
