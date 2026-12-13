#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include <sqlite3.h>

// Thin RAII layer over the sqlite3 C API so prepared statements finalize
// themselves and transactions roll back automatically unless committed.
namespace sqlite
{

class Statement
{
public:
	Statement(sqlite3* db, const std::string& sql);
	~Statement();

	Statement(const Statement&) = delete;
	Statement& operator=(const Statement&) = delete;

	explicit operator bool() const { return _stmt != nullptr; }

	Statement& bind(int index, int64_t value);
	Statement& bind(int index, const std::string& value);
	Statement& bind(int index, bool value);
	Statement& bind(int index, std::optional<int64_t> value);

	bool step();
	bool execute();

	int64_t column_int(int index) const;
	std::string column_text(int index) const;
	std::optional<int64_t> column_optional_int(int index) const;

private:
	sqlite3* _db {nullptr};
	sqlite3_stmt* _stmt {nullptr};
	std::string _sql;
};

bool execute(sqlite3* db, const std::string& sql);
bool table_exists(sqlite3* db, const std::string& table);
bool column_exists(sqlite3* db, const std::string& table, const std::string& column);

class Transaction
{
public:
	explicit Transaction(sqlite3* db);
	~Transaction();

	Transaction(const Transaction&) = delete;
	Transaction& operator=(const Transaction&) = delete;

	explicit operator bool() const { return _open; }

	bool commit();

private:
	sqlite3* _db {nullptr};
	bool _open {false};
};

} // namespace sqlite
