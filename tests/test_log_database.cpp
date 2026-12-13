// Unit tests for uloghaul's SQLite state machine and schema migration.
//
//   cmake -B build -DBUILD_TESTING=ON && cmake --build build && ctest --test-dir build

#include "LogDatabase.hpp"
#include "Sqlite.hpp"

#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace
{

int g_checks = 0;

#define CHECK(condition)                                                       \
	do {                                                                   \
		g_checks++;                                                    \
		if (!(condition)) {                                            \
			std::cerr << "FAILED " << __FILE__ << ":" << __LINE__   \
				  << ": " << #condition << "\n";               \
			std::abort();                                          \
		}                                                              \
	} while (0)

const std::vector<std::string> kTargets {"local", "remote"};

class Workspace
{
public:
	Workspace()
	{
		_path = fs::temp_directory_path() / ("uloghaul-test-" + std::to_string(::getpid()) + "-"
						     + std::to_string(_counter++));
		fs::create_directories(_path / "logs");
	}

	~Workspace() { fs::remove_all(_path); }

	std::string db() const { return (_path / "uloghaul.db").string(); }
	std::string logs() const { return (_path / "logs").string() + "/"; }
	fs::path path() const { return _path; }

private:
	fs::path _path;
	static inline int _counter = 0;
};

LogDatabase::Discovered px4(const std::string& path, uint32_t size, int64_t time)
{
	return {path, size, time, true};
}

LogDatabase::Discovered ardupilot(const std::string& path, uint32_t size)
{
	return {path, size, std::nullopt, true};
}

void first_index_needs_a_non_empty_listing()
{
	Workspace workspace;
	LogDatabase database(workspace.db(), kTargets);
	CHECK(database.ok());

	const auto empty = database.sync_index({});
	CHECK(!empty.first_ever);
	CHECK(empty.inserted.empty());

	const auto real = database.sync_index({px4("2026-07-28/10_00_00.ulg", 100, 1000),
					       px4("2026-07-28/11_00_00.ulg", 200, 2000)});
	CHECK(real.first_ever);
	CHECK(real.inserted.size() == 2);
	CHECK(real.present_count == 2);

	const auto later = database.sync_index({px4("2026-07-28/12_00_00.ulg", 300, 3000)});
	CHECK(!later.first_ever);
	CHECK(later.inserted.size() == 1);
}

void newest_is_newest_for_both_stacks()
{
	{
		Workspace workspace;
		LogDatabase database(workspace.db(), kTargets);
		database.sync_index({px4("2026-07-28/10_00_00.ulg", 100, 1000),
				     px4("2026-07-28/12_00_00.ulg", 100, 3000),
				     px4("2026-07-28/11_00_00.ulg", 100, 2000)});

		const auto newest = database.newest_log_id();
		CHECK(newest.has_value());
		CHECK(database.log_by_id(newest.value())->path == "2026-07-28/12_00_00.ulg");
	}

	{
		Workspace workspace;
		LogDatabase database(workspace.db(), kTargets);
		database.sync_index({ardupilot("98.BIN", 100), ardupilot("99.BIN", 100),
				     ardupilot("100.BIN", 100)});

		const auto newest = database.newest_log_id();
		CHECK(newest.has_value());
		CHECK(database.log_by_id(newest.value())->path == "100.BIN");
	}

	{
		Workspace workspace;
		LogDatabase database(workspace.db(), kTargets);
		database.sync_index({ardupilot("499.BIN", 100), ardupilot("500.BIN", 100)});
		const auto wrapped = database.sync_index({ardupilot("499.BIN", 100), ardupilot("500.BIN", 100),
				     ardupilot("1.BIN", 100)});
		CHECK(wrapped.inserted.size() == 1);

		const auto newest = database.newest_log_id();
		CHECK(newest.has_value());
		CHECK(database.log_by_id(newest.value())->path == "1.BIN");
	}
}

void a_log_that_leaves_the_vehicle_keeps_its_history()
{
	Workspace workspace;
	LogDatabase database(workspace.db(), kTargets);

	const auto sync = database.sync_index({px4("a.ulg", 100, 1000)});
	const int64_t id = sync.inserted.front();

	database.mark_downloaded(id, workspace.logs() + "a.ulg");
	database.mark_uploaded(id, "local", "/plot_app?log=abc");

	database.sync_index({});
	const auto gone = database.log_by_id(id);
	CHECK(gone.has_value());
	CHECK(!gone->present);
	CHECK(gone->downloaded);
	CHECK(gone->uploads.at("local").uploaded);
	CHECK(gone->uploads.at("local").location == "/plot_app?log=abc");

	database.sync_index({px4("a.ulg", 100, 1000)});
	const auto back = database.log_by_id(id);
	CHECK(back->present);
	CHECK(back->uploads.at("local").uploaded);
}

void a_growing_log_is_still_on_the_vehicle()
{
	Workspace workspace;
	LogDatabase database(workspace.db(), kTargets);

	LogDatabase::Discovered settled = px4("a.ulg", 100, 1000);
	database.sync_index({settled});
	CHECK(database.log_by_id(database.all_logs().front().id)->present);

	LogDatabase::Discovered growing = settled;
	growing.stable = false;
	const auto sync = database.sync_index({growing});

	CHECK(sync.present_count == 0);
	CHECK(sync.inserted.empty());
	CHECK(database.all_logs().front().present);
}

void a_growing_log_is_a_different_log()
{
	Workspace workspace;
	LogDatabase database(workspace.db(), kTargets);

	const auto first = database.sync_index({px4("a.ulg", 100, 1000)});
	const auto grown = database.sync_index({px4("a.ulg", 200, 1000)});

	CHECK(grown.inserted.size() == 1);
	CHECK(grown.inserted.front() != first.inserted.front());
	CHECK(!database.log_by_id(first.inserted.front())->present);
	CHECK(database.log_by_id(grown.inserted.front())->present);
}

void requests_drive_the_queues()
{
	Workspace workspace;
	LogDatabase database(workspace.db(), kTargets);

	const auto sync = database.sync_index({px4("a.ulg", 100, 1000), px4("b.ulg", 100, 2000)});
	CHECK(database.logs_to_download().empty());

	const int64_t id = sync.inserted.front();
	database.request({id}, {"local"});

	auto pending = database.logs_to_download();
	CHECK(pending.size() == 1);
	CHECK(pending.front().id == id);

	CHECK(database.logs_to_upload("local").empty());

	database.mark_downloaded(id, workspace.logs() + "a.ulg");
	CHECK(database.logs_to_download().empty());

	auto uploadable = database.logs_to_upload("local");
	CHECK(uploadable.size() == 1);
	CHECK(database.logs_to_upload("remote").empty());

	database.mark_uploaded(id, "local", "/plot_app?log=x");
	CHECK(database.logs_to_upload("local").empty());

	const int64_t other = sync.inserted.back();
	database.request({other}, {"local"});
	CHECK(database.logs_to_download().size() == 1);
	database.cancel_requests({other});
	CHECK(database.logs_to_download().empty());
	CHECK(database.log_by_id(id)->uploads.at("local").uploaded);
}

void a_downloaded_log_with_no_file_is_not_downloaded()
{
	Workspace workspace;
	LogDatabase database(workspace.db(), kTargets);

	const auto sync = database.sync_index({px4("a.ulg", 100, 1000)});
	const int64_t id = sync.inserted.front();

	database.request({id}, {"local"});
	database.mark_downloaded(id, workspace.logs() + "a.ulg");
	CHECK(database.logs_to_upload("local").size() == 1);

	database.clear_local_file(id);
	CHECK(!database.log_by_id(id)->downloaded);
	CHECK(database.logs_to_upload("local").empty());

	const auto not_downloaded = database.ids_not_downloaded();
	CHECK(not_downloaded.size() == 1);
	CHECK(not_downloaded.front() == id);

	database.request({id}, {"local"});
	CHECK(database.logs_to_download().size() == 1);
}

void rejected_uploads_do_not_block_the_queue()
{
	Workspace workspace;
	LogDatabase database(workspace.db(), kTargets);

	const auto sync = database.sync_index({px4("a.ulg", 100, 1000), px4("b.ulg", 100, 2000)});

	for (int64_t id : sync.inserted) {
		database.request({id}, {"local"});
		database.mark_downloaded(id, workspace.logs() + std::to_string(id) + ".ulg");
	}

	CHECK(database.logs_to_upload("local").size() == 2);

	database.mark_upload_rejected(sync.inserted.front(), "local", "400: not a ulog");
	auto remaining = database.logs_to_upload("local");
	CHECK(remaining.size() == 1);
	CHECK(remaining.front().id == sync.inserted.back());

	database.record_upload_failure(sync.inserted.back(), "local", "500");
	CHECK(database.logs_to_upload("local").size() == 1);
}

void failure_counts_order_the_download_queue()
{
	Workspace workspace;
	LogDatabase database(workspace.db(), kTargets);

	const auto sync = database.sync_index({px4("a.ulg", 100, 3000), px4("b.ulg", 100, 2000)});
	database.request(sync.inserted, {});

	CHECK(database.logs_to_download().front().path == "a.ulg");

	database.record_download_failure(sync.inserted.front(), "timeout");
	CHECK(database.logs_to_download().front().path == "b.ulg");
}

void ardupilot_name_reuse_does_not_overwrite()
{
	Workspace workspace;
	LogDatabase database(workspace.db(), kTargets);

	const auto sync = database.sync_index({ardupilot("1.BIN", 100), ardupilot("1.BIN", 200)});
	CHECK(sync.inserted.size() == 2);

	const std::string path = workspace.logs() + "1.BIN";
	database.mark_downloaded(sync.inserted.front(), path);

	CHECK(database.local_path_in_use(path, sync.inserted.back()));
	CHECK(!database.local_path_in_use(path, sync.inserted.front()));
}

void ids_for_everything_respect_target_state()
{
	Workspace workspace;
	LogDatabase database(workspace.db(), kTargets);

	const auto sync = database.sync_index({px4("a.ulg", 100, 1000), px4("b.ulg", 100, 2000)});
	CHECK(database.ids_not_downloaded().size() == 2);

	for (int64_t id : sync.inserted) {
		database.mark_downloaded(id, workspace.logs() + std::to_string(id) + ".ulg");
	}

	CHECK(database.ids_not_downloaded().empty());
	CHECK(database.ids_not_uploaded({"local"}).size() == 2);

	database.mark_uploaded(sync.inserted.front(), "local", "/x");
	CHECK(database.ids_not_uploaded({"local"}).size() == 1);
	CHECK(database.ids_not_uploaded({"remote"}).size() == 2);
	CHECK(database.ids_not_uploaded({}).empty());
}

void the_revision_moves_only_when_the_index_changes()
{
	Workspace workspace;
	LogDatabase database(workspace.db(), kTargets);

	database.sync_index({px4("2026-07-28/10_00_00.ulg", 100, 1785276000)});
	const uint64_t after_insert = database.revision();

	database.sync_index({px4("2026-07-28/10_00_00.ulg", 100, 1785276000)});
	CHECK(database.revision() == after_insert);

	database.sync_index({});
	CHECK(database.revision() > after_insert);

	const uint64_t after_wipe = database.revision();
	database.sync_index({px4("2026-07-28/10_00_00.ulg", 100, 1785276000)});
	CHECK(database.revision() > after_wipe);
}

void an_older_schema_is_migrated()
{
	Workspace workspace;

	{
		sqlite3* db = nullptr;
		CHECK(sqlite3_open(workspace.db().c_str(), &db) == SQLITE_OK);
		sqlite::execute(db,
				"CREATE TABLE logs ("
				"  id INTEGER PRIMARY KEY, path TEXT NOT NULL, size_bytes INTEGER NOT NULL,"
				"  time_utc INTEGER, local_path TEXT NOT NULL DEFAULT '',"
				"  downloaded INTEGER NOT NULL DEFAULT 0, download_requested INTEGER NOT NULL DEFAULT 0,"
				"  present INTEGER NOT NULL DEFAULT 1, download_failures INTEGER NOT NULL DEFAULT 0,"
				"  last_error TEXT NOT NULL DEFAULT '', discovered_at INTEGER NOT NULL DEFAULT 0,"
				"  UNIQUE (path, size_bytes))");
		sqlite::execute(db,
				"INSERT INTO logs (path, size_bytes, time_utc, discovered_at) "
				"VALUES ('old.ulg', 100, 1000, 7)");
		sqlite3_close(db);
	}

	LogDatabase database(workspace.db(), kTargets);
	CHECK(database.ok());

	const auto logs = database.all_logs();
	CHECK(logs.size() == 1);
	CHECK(logs.front().path == "old.ulg");

	const auto sync = database.sync_index({px4("old.ulg", 100, 1000), px4("new.ulg", 200, 2000)});
	CHECK(sync.inserted.size() == 1);
	CHECK(database.newest_log_id().has_value());
}

} // namespace

int main()
{
	first_index_needs_a_non_empty_listing();
	newest_is_newest_for_both_stacks();
	a_log_that_leaves_the_vehicle_keeps_its_history();
	a_growing_log_is_still_on_the_vehicle();
	a_growing_log_is_a_different_log();
	requests_drive_the_queues();
	a_downloaded_log_with_no_file_is_not_downloaded();
	rejected_uploads_do_not_block_the_queue();
	failure_counts_order_the_download_queue();
	ardupilot_name_reuse_does_not_overwrite();
	ids_for_everything_respect_target_state();
	the_revision_moves_only_when_the_index_changes();
	an_older_schema_is_migrated();

	std::cout << "all checks passed (" << g_checks << ")\n";
	return 0;
}
