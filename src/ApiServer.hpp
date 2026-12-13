#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

class UlogHaul;

namespace httplib
{
class Server;
}

// Local JSON + Server-Sent Events HTTP control surface for inspecting flight
// logs, live transfer state, and queuing downloads or uploads.
class ApiServer
{
public:
	struct Settings {
		std::string bind;
		uint16_t port {3005};
	};

	ApiServer(const Settings& settings, UlogHaul& haul);
	~ApiServer();

	ApiServer(const ApiServer&) = delete;
	ApiServer& operator=(const ApiServer&) = delete;

	bool start();
	void stop();

private:
	void install_routes();

	Settings _settings;
	UlogHaul& _haul;
	std::unique_ptr<httplib::Server> _server;
	std::thread _thread;
	std::atomic<bool> _stopping {false};
	std::atomic<size_t> _streams {0};
};
