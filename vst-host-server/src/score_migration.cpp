#include "score_stream.h"

#include <sqlite3.h>

#include <filesystem>
#include <limits>
#include <string>

namespace humming
{
namespace
{
class Database
{
public:
    Database(const std::string& path, int flags)
    {
        const auto result = sqlite3_open_v2(path.c_str(), &handle, flags, nullptr);
        if (result != SQLITE_OK)
        {
            const std::string message = handle ? sqlite3_errmsg(handle) : "cannot open database";
            if (handle) sqlite3_close(handle);
            handle = nullptr;
            throw ScoreError("StorageError", message);
        }
        sqlite3_busy_timeout(handle, 5000);
    }
    ~Database() { if (handle) sqlite3_close(handle); }
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;
    sqlite3* get() const { return handle; }

private:
    sqlite3* handle = nullptr;
};

void execute(sqlite3* db, const char* sql)
{
    char* error = nullptr;
    const auto result = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    if (result != SQLITE_OK)
    {
        const std::string message = error ? error : sqlite3_errmsg(db);
        sqlite3_free(error);
        throw ScoreError("StorageError", message);
    }
}

int dataVersion(sqlite3* db)
{
    sqlite3_stmt* statement = nullptr;
    auto result = sqlite3_prepare_v2(db, "PRAGMA data_version", -1, &statement, nullptr);
    if (result == SQLITE_OK) result = sqlite3_step(statement);
    if (result != SQLITE_ROW)
    {
        const std::string message = sqlite3_errmsg(db);
        sqlite3_finalize(statement);
        throw ScoreError("StorageError", message);
    }
    const auto version = sqlite3_column_int(statement, 0);
    sqlite3_finalize(statement);
    return version;
}

bool tableExists(sqlite3* db, const char* name)
{
    sqlite3_stmt* statement = nullptr;
    auto result = sqlite3_prepare_v2(
        db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?", -1, &statement, nullptr);
    if (result == SQLITE_OK)
        result = sqlite3_bind_text(statement, 1, name, -1, SQLITE_STATIC);
    if (result == SQLITE_OK) result = sqlite3_step(statement);
    const bool exists = result == SQLITE_ROW;
    sqlite3_finalize(statement);
    if (result != SQLITE_ROW && result != SQLITE_DONE)
        throw ScoreError("StorageError", sqlite3_errmsg(db));
    return exists;
}

LegacyTempoInfo readInfo(sqlite3* db)
{
    if (!tableExists(db, "metadata") || !tableExists(db, "measures") ||
        !tableExists(db, "tempo_default") || !tableExists(db, "tempo_points"))
        throw ScoreError("NotLegacyTempoDatabase", "database does not contain the legacy tempo store");

    LegacyTempoInfo info;
    sqlite3_stmt* statement = nullptr;
    auto result = sqlite3_prepare_v2(db, "SELECT revision FROM metadata WHERE id=1", -1,
                                    &statement, nullptr);
    if (result == SQLITE_OK) result = sqlite3_step(statement);
    if (result != SQLITE_ROW)
    {
        const std::string message = result == SQLITE_DONE
            ? "database metadata row is missing" : sqlite3_errmsg(db);
        sqlite3_finalize(statement);
        throw ScoreError("StorageError", message);
    }
    info.revision = sqlite3_column_int64(statement, 0);
    sqlite3_finalize(statement);

    result = sqlite3_prepare_v2(db, "SELECT bpm FROM tempo_default WHERE id=1", -1,
                                &statement, nullptr);
    if (result == SQLITE_OK) result = sqlite3_step(statement);
    if (result != SQLITE_ROW)
    {
        const std::string message = result == SQLITE_DONE
            ? "legacy tempo default is missing" : sqlite3_errmsg(db);
        sqlite3_finalize(statement);
        throw ScoreError("StorageError", message);
    }
    info.defaultBpm = sqlite3_column_double(statement, 0);
    sqlite3_finalize(statement);

    result = sqlite3_prepare_v2(db, "SELECT count(*) FROM tempo_points", -1,
                                &statement, nullptr);
    if (result == SQLITE_OK) result = sqlite3_step(statement);
    if (result != SQLITE_ROW)
    {
        const std::string message = sqlite3_errmsg(db);
        sqlite3_finalize(statement);
        throw ScoreError("StorageError", message);
    }
    info.tempoPointCount = static_cast<std::uint64_t>(sqlite3_column_int64(statement, 0));
    sqlite3_finalize(statement);

    result = sqlite3_prepare_v2(db, "SELECT count(*) FROM measures", -1,
                                &statement, nullptr);
    if (result == SQLITE_OK) result = sqlite3_step(statement);
    if (result != SQLITE_ROW)
    {
        const std::string message = sqlite3_errmsg(db);
        sqlite3_finalize(statement);
        throw ScoreError("StorageError", message);
    }
    info.measureCount = static_cast<std::uint64_t>(sqlite3_column_int64(statement, 0));
    sqlite3_finalize(statement);
    return info;
}

void createBackup(sqlite3* source, const std::string& backupPath,
                  const LegacyTempoInfo& expected)
{
    std::error_code error;
    const auto destination = std::filesystem::u8path(backupPath);
    if (std::filesystem::exists(destination, error))
        throw ScoreError("BackupPathExists", "backup path already exists; choose a new path");
    if (error) throw ScoreError("StorageError", "cannot inspect backup path");
    const auto parent = destination.parent_path();
    if (!parent.empty() && !std::filesystem::is_directory(parent, error))
        throw ScoreError("MigrationBackupRequired", "backup directory must already exist");
    if (error) throw ScoreError("StorageError", "cannot inspect backup directory");

    struct RemoveFailedBackup
    {
        std::filesystem::path path;
        bool created = false;
        bool keep = false;
        ~RemoveFailedBackup()
        {
            if (created && !keep)
            {
                std::error_code ignored;
                std::filesystem::remove(path, ignored);
            }
        }
    } cleanup{destination};
    Database backup(backupPath, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_EXCLUSIVE |
                                SQLITE_OPEN_FULLMUTEX);
    cleanup.created = true;
    auto* operation = sqlite3_backup_init(backup.get(), "main", source, "main");
    if (!operation)
        throw ScoreError("MigrationBackupFailed", sqlite3_errmsg(backup.get()));
    const auto step = sqlite3_backup_step(operation, -1);
    const auto finish = sqlite3_backup_finish(operation);
    if (step != SQLITE_DONE || finish != SQLITE_OK)
        throw ScoreError("MigrationBackupFailed", sqlite3_errmsg(backup.get()));

    sqlite3_stmt* integrity = nullptr;
    auto result = sqlite3_prepare_v2(backup.get(), "PRAGMA integrity_check", -1, &integrity, nullptr);
    if (result == SQLITE_OK) result = sqlite3_step(integrity);
    const auto* integrityText = result == SQLITE_ROW
        ? reinterpret_cast<const char*>(sqlite3_column_text(integrity, 0)) : nullptr;
    const bool valid = integrityText && std::string(integrityText) == "ok";
    sqlite3_finalize(integrity);
    if (!valid) throw ScoreError("MigrationBackupFailed", "backup failed SQLite integrity check");

    const auto copied = readInfo(backup.get());
    if (copied.defaultBpm != expected.defaultBpm ||
        copied.tempoPointCount != expected.tempoPointCount ||
        copied.revision != expected.revision || copied.measureCount != expected.measureCount)
        throw ScoreError("MigrationBackupFailed", "backup verification did not match the source database");
    cleanup.keep = true;
}
}

LegacyTempoInfo inspectLegacyTempoDatabase(const std::string& databasePath)
{
    Database database(databasePath, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX);
    execute(database.get(), "BEGIN");
    const auto info = readInfo(database.get());
    execute(database.get(), "COMMIT");
    return info;
}

LegacyTempoInfo migrateLegacyTempoDatabase(const std::string& databasePath,
                                           const std::string& backupPath,
                                           bool explicitlyApproved)
{
    if (!explicitlyApproved)
        throw ScoreError("MigrationApprovalRequired",
                         "discarding legacy tempo requires explicit approval");
    if (backupPath.empty())
        throw ScoreError("MigrationBackupRequired", "a new backup path is required");

    Database database(databasePath, SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX);
    const auto initialDataVersion = dataVersion(database.get());
    execute(database.get(), "BEGIN");
    const auto before = readInfo(database.get());
    execute(database.get(), "COMMIT");
    if (dataVersion(database.get()) != initialDataVersion)
        throw ScoreError("RevisionConflict", "database changed during migration inspection");
    if (!before.requiresMigration()) return before;
    if (before.revision == std::numeric_limits<std::int64_t>::max())
        throw ScoreError("StorageError", "revision cannot be incremented");

    createBackup(database.get(), backupPath, before);
    if (dataVersion(database.get()) != initialDataVersion)
        throw ScoreError("RevisionConflict", "database changed while its backup was being created");
    execute(database.get(), "BEGIN IMMEDIATE");
    bool transactionOpen = true;
    try
    {
        if (dataVersion(database.get()) != initialDataVersion)
            throw ScoreError("RevisionConflict", "database changed while its backup was being created");
        const auto current = readInfo(database.get());
        if (current.defaultBpm != before.defaultBpm ||
            current.tempoPointCount != before.tempoPointCount ||
            current.revision != before.revision || current.measureCount != before.measureCount)
            throw ScoreError("RevisionConflict", "database changed while its backup was being created");
        execute(database.get(),
                "DELETE FROM tempo_points;"
                "UPDATE tempo_default SET bpm=120.0 WHERE id=1;"
                "UPDATE metadata SET revision=revision+1 WHERE id=1;");
        auto after = readInfo(database.get());
        if (after.tempoPointCount != 0 || after.defaultBpm != 120.0 ||
            after.revision != before.revision + 1 ||
            after.measureCount != before.measureCount)
            throw ScoreError("StorageError", "legacy tempo migration did not reach its expected state");
        execute(database.get(), "COMMIT");
        transactionOpen = false;
        after.migrationApplied = true;
        return after;
    }
    catch (...)
    {
        if (transactionOpen) sqlite3_exec(database.get(), "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
}
}
