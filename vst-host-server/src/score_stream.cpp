#include "score_stream.h"

#include <sqlite3.h>
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <mutex>
#include <set>
#include <sstream>
#include <string_view>

namespace humming
{
ScoreError::ScoreError(std::string c, std::string message, std::vector<ValidationError> d)
    : std::runtime_error(std::move(message)), code(std::move(c)), details(std::move(d)) {}

namespace
{
using Key = std::int64_t;
constexpr Key maxKey = std::numeric_limits<Key>::max();
constexpr std::string_view velocityFormatMarker = "HSM2";
constexpr std::string_view shapeFormatMarker = "HSM3";
constexpr std::string_view measureFormatMarker = "HSM4";

void check(int result, sqlite3* db)
{
    if (result != SQLITE_OK && result != SQLITE_DONE && result != SQLITE_ROW)
        throw ScoreError((result & 0xff) == SQLITE_FULL ? "StorageLimitReached" : "StorageError", sqlite3_errmsg(db));
}

class Statement
{
public:
    Statement(sqlite3* db, const char* sql) : db(db)
    {
        check(sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr), db);
    }
    ~Statement() { sqlite3_finalize(stmt); }
    void text(int i, const std::string& s) { check(sqlite3_bind_text64(stmt, i, s.data(), s.size(), SQLITE_TRANSIENT, SQLITE_UTF8), db); }
    void blob(int i, const std::string& s) { check(sqlite3_bind_blob64(stmt, i, s.data(), s.size(), SQLITE_TRANSIENT), db); }
    void null(int i) { check(sqlite3_bind_null(stmt, i), db); }
    void integer(int i, Key v) { check(sqlite3_bind_int64(stmt, i, v), db); }
    void real(int i, double v) { check(sqlite3_bind_double(stmt, i, v), db); }
    bool step() { int r = sqlite3_step(stmt); check(r, db); return r == SQLITE_ROW; }
    Key integer(int i) const { return sqlite3_column_int64(stmt, i); }
    double real(int i) const { return sqlite3_column_double(stmt, i); }
    std::string text(int i) const
    {
        auto p = reinterpret_cast<const char*>(sqlite3_column_text(stmt, i));
        return p ? std::string(p, sqlite3_column_bytes(stmt, i)) : std::string();
    }
    std::string blob(int i) const
    {
        auto p = reinterpret_cast<const char*>(sqlite3_column_blob(stmt, i));
        return p ? std::string(p, sqlite3_column_bytes(stmt, i)) : std::string();
    }
    bool isNull(int i) const { return sqlite3_column_type(stmt, i) == SQLITE_NULL; }
    int byteCount(int i) const { return sqlite3_column_bytes(stmt, i); }
private:
    sqlite3* db;
    sqlite3_stmt* stmt = nullptr;
};

void exec(sqlite3* db, const char* sql)
{
    char* message = nullptr;
    const int result = sqlite3_exec(db, sql, nullptr, nullptr, &message);
    if (result != SQLITE_OK)
    {
        std::string text = message ? message : sqlite3_errmsg(db);
        sqlite3_free(message);
        throw ScoreError((result & 0xff) == SQLITE_FULL ? "StorageLimitReached" : "StorageError", text);
    }
}

class Transaction
{
public:
    explicit Transaction(sqlite3* d, bool write = true) : db(d) { exec(db, write ? "BEGIN IMMEDIATE" : "BEGIN"); }
    ~Transaction() { if (!done) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr); }
    void commit() { exec(db, "COMMIT"); done = true; }
private:
    sqlite3* db;
    bool done = false;
};

class PendingFiles
{
public:
    ~PendingFiles()
    {
        if (!committed)
            for (const auto& file : files) { std::error_code ec; std::filesystem::remove(file, ec); }
    }
    std::vector<std::filesystem::path> files;
    std::optional<std::uint64_t> archiveBytes;
    bool committed = false;
};

std::string keyString(Key key)
{
    std::ostringstream s;
    s << std::hex << std::setfill('0') << std::setw(16) << key;
    return s.str();
}

Key parseKey(const std::string& value)
{
    if (value.size() != 16 || value[0] > '7')
        throw ScoreError("InvalidCursor", "invalid order key");
    Key out = 0;
    for (char c : value)
    {
        unsigned digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else throw ScoreError("InvalidCursor", "invalid order key");
        out = out * 16 + digit;
    }
    return out;
}

std::string uuid7()
{
    std::array<unsigned char, 16> b{};
    if (BCryptGenRandom(nullptr, b.data(), static_cast<ULONG>(b.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        throw ScoreError("RandomError", "UUID generation failed");
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    for (int i = 5; i >= 0; --i) b[5 - i] = static_cast<unsigned char>(static_cast<std::uint64_t>(now) >> (i * 8));
    b[6] = (b[6] & 15) | 0x70;
    b[8] = (b[8] & 63) | 0x80;
    const char* hex = "0123456789abcdef";
    std::string result;
    for (std::size_t i = 0; i < b.size(); ++i)
    {
        if (i == 4 || i == 6 || i == 8 || i == 10) result += '-';
        result += hex[b[i] >> 4];
        result += hex[b[i] & 15];
    }
    return result;
}

std::string utcTimestamp(std::uint64_t milliseconds)
{
    const auto seconds = static_cast<std::time_t>(milliseconds / 1000);
    std::tm utc{};
    if (gmtime_s(&utc, &seconds) != 0)
        throw ScoreError("StorageError", "UUIDv7 timestamp is outside the supported range");
    char value[25]{};
    const auto written = std::snprintf(value, sizeof(value), "%04d-%02d-%02dT%02d:%02d:%02d.%03uZ",
        utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec,
        static_cast<unsigned>(milliseconds % 1000));
    if (written != 24)
        throw ScoreError("StorageError", "cannot format measure timestamp");
    return std::string(value, static_cast<std::size_t>(written));
}

std::string timestampFromUuid7(const std::string& id)
{
    if (id.size() != 36 || id[8] != '-' || id[13] != '-' || id[18] != '-' || id[23] != '-' ||
        id[14] != '7' || (id[19] != '8' && id[19] != '9' && id[19] != 'a' && id[19] != 'b'))
        throw ScoreError("StorageError", "measure ID is not a valid UUIDv7");
    std::uint64_t milliseconds = 0;
    for (std::size_t i = 0; i < 12; ++i)
    {
        const char c = id[i < 8 ? i : i + 1];
        unsigned digit;
        if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A' + 10);
        else throw ScoreError("StorageError", "measure ID is not a valid UUIDv7");
        milliseconds = (milliseconds << 4) | digit;
    }
    return utcTimestamp(milliseconds);
}

void uuidTimestampSql(sqlite3_context* context, int, sqlite3_value** values)
{
    try
    {
        const auto* id = reinterpret_cast<const char*>(sqlite3_value_text(values[0]));
        const auto timestamp = timestampFromUuid7(id ? id : "");
        sqlite3_result_text(context, timestamp.c_str(), static_cast<int>(timestamp.size()), SQLITE_TRANSIENT);
    }
    catch (const std::exception& error)
    {
        sqlite3_result_error(context, error.what(), -1);
    }
}

bool validUtcTimestamp(const std::string& value)
{
    if (value.size() != 24 || value[4] != '-' || value[7] != '-' || value[10] != 'T' ||
        value[13] != ':' || value[16] != ':' || value[19] != '.' || value[23] != 'Z')
        return false;
    for (const auto i : {0, 1, 2, 3, 5, 6, 8, 9, 11, 12, 14, 15, 17, 18, 20, 21, 22})
        if (value[i] < '0' || value[i] > '9') return false;
    const auto number = [&](std::size_t offset, std::size_t count) {
        int result = 0;
        for (std::size_t i = 0; i < count; ++i) result = result * 10 + value[offset + i] - '0';
        return result;
    };
    const auto date = std::chrono::year{number(0, 4)} /
        std::chrono::month{static_cast<unsigned>(number(5, 2))} /
        std::chrono::day{static_cast<unsigned>(number(8, 2))};
    return date.ok() && number(11, 2) < 24 && number(14, 2) < 60 && number(17, 2) < 60;
}

std::string currentTimestamp()
{
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    if (now < 0) throw ScoreError("StorageError", "system clock is before the Unix epoch");
    return utcTimestamp(static_cast<std::uint64_t>(now));
}

void putString(std::string& out, const std::string& value)
{
    const auto n = static_cast<std::uint64_t>(value.size());
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>(n >> (i * 8)));
    out += value;
}

std::string getString(const std::string& data, std::size_t& offset)
{
    if (data.size() - offset < 8) throw ScoreError("StorageError", "corrupt measure");
    std::uint64_t n = 0;
    for (int i = 0; i < 8; ++i) n |= std::uint64_t(static_cast<unsigned char>(data[offset++])) << (i * 8);
    if (n > data.size() - offset) throw ScoreError("StorageError", "corrupt measure");
    std::string result = data.substr(offset, static_cast<std::size_t>(n));
    offset += static_cast<std::size_t>(n);
    return result;
}

void putInteger(std::string& out, std::uint64_t value)
{
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>(value >> (i * 8)));
}

std::uint64_t getInteger(const std::string& data, std::size_t& offset)
{
    if (offset > data.size() || data.size() - offset < 8)
        throw ScoreError("StorageError", "corrupt measure");
    std::uint64_t result = 0;
    for (int i = 0; i < 8; ++i)
        result |= std::uint64_t(static_cast<unsigned char>(data[offset++])) << (i * 8);
    return result;
}

std::string encode(const MeasureData& measure)
{
    std::string data;
    putString(data, measure.timeSignature);
    data += measureFormatMarker;
    putInteger(data, measure.notes.size());
    for (const auto& note : measure.notes)
    {
        putString(data, note.beatOffset);
        putString(data, note.duration);
        putString(data, note.kind);
        putString(data, note.notation);
        putString(data, note.articulation);
        data.push_back(note.velocity ? 1 : 0);
        if (note.velocity)
            putInteger(data, static_cast<std::uint32_t>(*note.velocity));
        data.push_back(note.shape ? 1 : 0);
        if (note.shape) putString(data, *note.shape);
    }
    const auto& changes = measure.tempoChanges;
    putInteger(data, changes ? changes->size() : 0);
    if (changes)
        for (const auto& change : *changes)
        {
            putString(data, change.beatOffset);
            putInteger(data, std::bit_cast<std::uint64_t>(change.bpm));
        }
    return data;
}

MeasureData decode(const std::string& data)
{
    std::size_t pos = 0;
    MeasureData result;
    result.timeSignature = getString(data, pos);
    if (data.compare(pos, measureFormatMarker.size(), measureFormatMarker) == 0)
    {
        pos += measureFormatMarker.size();
        const auto noteCount = getInteger(data, pos);
        if (noteCount > 10000) throw ScoreError("StorageError", "corrupt measure");
        result.notes.reserve(static_cast<std::size_t>(noteCount));
        for (std::uint64_t i = 0; i < noteCount; ++i)
        {
            ScoreNote note;
            note.beatOffset = getString(data, pos);
            note.duration = getString(data, pos);
            note.kind = getString(data, pos);
            note.notation = getString(data, pos);
            note.articulation = getString(data, pos);
            if (pos >= data.size()) throw ScoreError("StorageError", "corrupt measure");
            const auto hasVelocity = static_cast<unsigned char>(data[pos++]);
            if (hasVelocity > 1) throw ScoreError("StorageError", "corrupt measure");
            if (hasVelocity)
            {
                const auto velocity = getInteger(data, pos);
                if (velocity > std::numeric_limits<std::uint32_t>::max())
                    throw ScoreError("StorageError", "corrupt measure");
                note.velocity = static_cast<int>(std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(velocity)));
            }
            if (pos >= data.size()) throw ScoreError("StorageError", "corrupt measure");
            const auto hasShape = static_cast<unsigned char>(data[pos++]);
            if (hasShape > 1) throw ScoreError("StorageError", "corrupt measure");
            if (hasShape) note.shape = getString(data, pos);
            if (const auto legacy = legacyConnectedByArticulation(note.articulation))
                note.articulation = *legacy;
            result.notes.push_back(std::move(note));
        }
        const auto changeCount = getInteger(data, pos);
        if (changeCount > 10000) throw ScoreError("StorageError", "corrupt measure");
        std::vector<TempoChange> changes;
        changes.reserve(static_cast<std::size_t>(changeCount));
        for (std::uint64_t i = 0; i < changeCount; ++i)
        {
            const auto offset = getString(data, pos);
            const auto bpm = std::bit_cast<double>(getInteger(data, pos));
            changes.push_back({offset, bpm});
        }
        if (pos != data.size()) throw ScoreError("StorageError", "corrupt measure");
        result.tempoChanges = std::move(changes);
        return result;
    }
    const bool hasShape = data.compare(pos, shapeFormatMarker.size(), shapeFormatMarker) == 0;
    const bool hasVelocity = hasShape || data.compare(pos, velocityFormatMarker.size(), velocityFormatMarker) == 0;
    if (hasVelocity) pos += velocityFormatMarker.size();
    while (pos < data.size())
    {
        ScoreNote note;
        note.beatOffset = getString(data, pos);
        note.duration = getString(data, pos);
        note.kind = getString(data, pos);
        note.notation = getString(data, pos);
        note.articulation = getString(data, pos);
        if (const auto legacy = legacyConnectedByArticulation(note.articulation))
            note.articulation = *legacy;
        if (hasVelocity)
        {
            if (pos == data.size()) throw ScoreError("StorageError", "corrupt measure");
            const auto present = static_cast<unsigned char>(data[pos++]);
            if (present > 1) throw ScoreError("StorageError", "corrupt measure");
            if (present == 1)
            {
                if (data.size() - pos < 4) throw ScoreError("StorageError", "corrupt measure");
                std::uint32_t bits = 0;
                for (int i = 0; i < 4; ++i)
                    bits |= std::uint32_t(static_cast<unsigned char>(data[pos++])) << (i * 8);
                note.velocity = static_cast<int>(std::bit_cast<std::int32_t>(bits));
            }
            if (hasShape)
            {
                if (pos == data.size()) throw ScoreError("StorageError", "corrupt measure");
                const auto present = static_cast<unsigned char>(data[pos++]);
                if (present > 1) throw ScoreError("StorageError", "corrupt measure");
                if (present == 1) note.shape = getString(data, pos);
            }
        }
        result.notes.push_back(std::move(note));
    }
    result.tempoChanges = std::vector<TempoChange>{};
    return result;
}

void normalizeTempoChanges(MeasureData& measure)
{
    if (!measure.tempoChanges) measure.tempoChanges.emplace();
    struct OffsetLess
    {
        bool operator()(const std::string& a, const std::string& b) const
        {
            return compareOffsets(a, b) < 0;
        }
    };
    std::set<std::string, OffsetLess> offsets;
    for (const auto& change : *measure.tempoChanges)
    {
        if (!std::isfinite(change.bpm) || change.bpm <= 0)
            throw ScoreError("InvalidTempo", "BPM must be positive and finite");
        try
        {
            if (!validPositionOffset(change.beatOffset, measure.timeSignature))
                throw ScoreError("InvalidPosition", "tempo change must be inside its measure");
            if (!offsets.insert(change.beatOffset).second)
                throw ScoreError("InvalidTempo", "duplicate tempo change position");
        }
        catch (const std::invalid_argument&)
        {
            throw ScoreError("InvalidPosition", "invalid tempo change position");
        }
    }
    std::sort(measure.tempoChanges->begin(), measure.tempoChanges->end(),
              [](const TempoChange& a, const TempoChange& b) {
                  return compareOffsets(a.beatOffset, b.beatOffset) < 0;
              });
}

bool sameMeasureData(const MeasureData& left, const MeasureData& right)
{
    return left.timeSignature == right.timeSignature && left.notes == right.notes &&
        left.tempoChanges.value_or(std::vector<TempoChange>{}) ==
            right.tempoChanges.value_or(std::vector<TempoChange>{});
}
}

class ScoreStream::Impl
{
public:
    Impl(const std::string& path, NotationCapabilities c, StorageOptions o)
        : capabilities(std::move(c)), options(std::move(o))
    {
        if (options.archiveDirectory.empty())
        {
            const auto directory = (std::filesystem::u8path(path).parent_path() / "score_archive").u8string();
            options.archiveDirectory.assign(directory.begin(), directory.end());
        }
        if (options.maxHotBytes == 0 || options.maxArchiveBytes == 0 ||
            options.maxReadAheadBytes == 0 || options.maxReadAheadMeasures == 0)
            throw ScoreError("InvalidArgument", "storage limits must be positive");
        const auto result = sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
        if (result != SQLITE_OK)
        {
            std::string message = db ? sqlite3_errmsg(db) : "cannot open database";
            if (db) sqlite3_close(db);
            db = nullptr;
            throw ScoreError("StorageError", message);
        }
        try
        {
            check(sqlite3_create_function_v2(db, "humming_uuid_time", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC,
                                             nullptr, uuidTimestampSql, nullptr, nullptr, nullptr), db);
            sqlite3_busy_timeout(db, 5000);
            exec(db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;");
            Transaction transaction(db);
            bool newDatabase = false;
            {
                Statement tables(db, "SELECT 1 FROM sqlite_master WHERE type='table' LIMIT 1");
                newDatabase = !tables.step();
            }
            exec(db, "CREATE TABLE IF NOT EXISTS metadata (id INTEGER PRIMARY KEY CHECK(id=1), revision INTEGER NOT NULL, single_note_notation TEXT);"
                     "INSERT OR IGNORE INTO metadata(id,revision) VALUES(1,0);"
                     "CREATE TABLE IF NOT EXISTS measures (id TEXT PRIMARY KEY, order_key INTEGER NOT NULL UNIQUE, data BLOB, archive TEXT, created_at TEXT, updated_at TEXT, memo TEXT);"
                     "CREATE TABLE IF NOT EXISTS retired_measure_ids (id TEXT PRIMARY KEY);"
                     "CREATE TABLE IF NOT EXISTS tempo_default (id INTEGER PRIMARY KEY CHECK(id=1), bpm REAL NOT NULL);"
                     "INSERT OR IGNORE INTO tempo_default VALUES(1,120.0);"
                     "CREATE TABLE IF NOT EXISTS tempo_points (measure_id TEXT NOT NULL, offset TEXT NOT NULL, bpm REAL NOT NULL, PRIMARY KEY(measure_id,offset));");
            bool hasNotation = false;
            {
                Statement columns(db, "PRAGMA table_info(metadata)");
                while (columns.step()) if (columns.text(1) == "single_note_notation") hasNotation = true;
            }
            if (newDatabase)
                exec(db, "UPDATE metadata SET single_note_notation='hummingbird-key-label-v1' WHERE id=1");
            if (hasNotation)
            {
                Statement notation(db, "SELECT single_note_notation FROM metadata WHERE id=1");
                keyLabelNotation = notation.step() && notation.text(0) == "hummingbird-key-label-v1";
            }
            capabilities = compatibleCapabilities(std::move(capabilities));
            bool hasArchive = false;
            {
                Statement columns(db, "PRAGMA table_info(measures)");
                while (columns.step()) if (columns.text(1) == "archive") hasArchive = true;
            }
            if (!hasArchive)
            {
                // Earlier versions stored only hot blobs and declared data NOT NULL.
                exec(db, "ALTER TABLE measures RENAME TO measures_old;"
                         "CREATE TABLE measures (id TEXT PRIMARY KEY, order_key INTEGER NOT NULL UNIQUE, data BLOB, archive TEXT, created_at TEXT, updated_at TEXT, memo TEXT);"
                         "INSERT INTO measures(id,order_key,data) SELECT id,order_key,data FROM measures_old;"
                         "DROP TABLE measures_old;");
            }
            {
                Statement columns(db, "PRAGMA table_info(measures)");
                bool hasCreatedAt = false;
                bool hasUpdatedAt = false;
                bool hasMemo = false;
                while (columns.step())
                {
                    if (columns.text(1) == "created_at") hasCreatedAt = true;
                    if (columns.text(1) == "updated_at") hasUpdatedAt = true;
                    if (columns.text(1) == "memo") hasMemo = true;
                }
                hasMeasureTimestamps = hasCreatedAt && hasUpdatedAt;
                hasMeasureMemo = hasMemo;
            }
            transaction.commit();
        }
        catch (...) { sqlite3_close(db); db = nullptr; throw; }
    }
    ~Impl() { if (db) sqlite3_close(db); }

    NotationCapabilities compatibleCapabilities(NotationCapabilities candidate) const
    {
        if (!keyLabelNotation)
        {
            candidate.singleNotes.clear();
            candidate.singleNoteArticulations.clear();
        }
        return candidate;
    }

    bool ensureMeasureMetadataColumns()
    {
        std::string sql;
        if (!hasMeasureTimestamps)
            sql += "ALTER TABLE measures ADD COLUMN created_at TEXT;"
                   "ALTER TABLE measures ADD COLUMN updated_at TEXT;";
        if (!hasMeasureMemo) sql += "ALTER TABLE measures ADD COLUMN memo TEXT;";
        if (sql.empty()) return false;
        exec(db, sql.c_str());
        hasMeasureTimestamps = true;
        hasMeasureMemo = true;
        return true;
    }

    std::pair<std::string, std::string> measureTimestamps(const std::string& id, const Statement& row) const
    {
        const auto createdAt = !hasMeasureTimestamps || row.isNull(4) ? timestampFromUuid7(id) : row.text(4);
        const auto updatedAt = !hasMeasureTimestamps || row.isNull(5) ? createdAt : row.text(5);
        return {createdAt, updatedAt};
    }

    std::optional<std::string> measureMemo(const Statement& row) const
    {
        return row.isNull(6) ? std::nullopt : std::optional<std::string>(row.text(6));
    }

    std::string measureColumns(bool summaryOnly = false) const
    {
        return std::string(summaryOnly ? "id,order_key,NULL,NULL," : "id,order_key,data,archive,") +
            (hasMeasureTimestamps ? "created_at,updated_at," : "NULL,NULL,") +
            (hasMeasureMemo ? "memo" : "NULL");
    }

    std::uint64_t availableSpace(std::filesystem::path path)
    {
        std::error_code ec;
        if (path.empty()) path = ".";
        path = std::filesystem::absolute(path, ec);
        if (ec) throw ScoreError("StorageError", ec.message());
        while (!std::filesystem::exists(path, ec))
        {
            if (ec) throw ScoreError("StorageError", ec.message());
            const auto parent = path.parent_path();
            if (parent == path || parent.empty()) throw ScoreError("StorageError", "cannot find storage volume");
            path = parent;
        }
        const auto info = std::filesystem::space(path, ec);
        if (ec) throw ScoreError("StorageError", ec.message());
        return info.available;
    }
    std::uint64_t databaseAvailable()
    {
        const auto* filename = sqlite3_db_filename(db, "main");
        return filename && *filename ? availableSpace(std::filesystem::u8path(filename).parent_path()) : UINT64_MAX;
    }
    void requireDatabaseSpace()
    {
        if (databaseAvailable() <= options.minFreeBytes)
            throw ScoreError("StorageLimitReached", "database disk reserve reached");
    }

    Key revision()
    {
        Statement q(db, "SELECT revision FROM metadata WHERE id=1");
        if (!q.step()) throw ScoreError("StorageError", "missing revision");
        return q.integer(0);
    }
    Key key(const std::string& id)
    {
        Statement q(db, "SELECT order_key FROM measures WHERE id=?");
        q.text(1, id);
        if (!q.step()) throw ScoreError("MeasureNotFound", "measure not found: " + id);
        return q.integer(0);
    }
    std::uint64_t archiveBytes()
    {
        std::error_code ec;
        const auto dir = std::filesystem::u8path(options.archiveDirectory);
        if (!std::filesystem::exists(dir, ec))
        {
            if (ec) throw ScoreError("StorageError", ec.message());
            return 0;
        }
        std::uint64_t total = 0;
        std::filesystem::directory_iterator it(dir, ec), end;
        if (ec) throw ScoreError("StorageError", ec.message());
        for (; it != end; it.increment(ec))
        {
            if (ec) throw ScoreError("StorageError", ec.message());
            if (!it->is_regular_file(ec))
            {
                if (ec) throw ScoreError("StorageError", ec.message());
                throw ScoreError("StorageError", "unexpected archive directory entry");
            }
            const auto size = it->file_size(ec);
            if (ec || size > std::numeric_limits<std::uint64_t>::max() - total)
                throw ScoreError("StorageError", "cannot measure archive");
            total += size;
        }
        if (ec) throw ScoreError("StorageError", ec.message());
        return total;
    }
    std::uint64_t hotBytes()
    {
        const auto sql = hasMeasureMemo
            ? "SELECT COALESCE(SUM(COALESCE(length(data),0)+COALESCE(length(CAST(memo AS BLOB)),0)),0) FROM measures"
            : "SELECT COALESCE(SUM(length(data)),0) FROM measures";
        Statement q(db, sql);
        q.step();
        return static_cast<std::uint64_t>(q.integer(0));
    }
    std::string readArchive(const std::string& filename, std::uint64_t maxBytes = UINT64_MAX)
    {
        if (filename.size() != 40 || filename.substr(36) != ".seg" ||
            filename.substr(0, 36).find_first_not_of("0123456789abcdef-") != std::string::npos)
            throw ScoreError("StorageError", "invalid archive filename");
        std::ifstream input(std::filesystem::u8path(options.archiveDirectory) / filename, std::ios::binary);
        if (!input) throw ScoreError("StorageError", "cannot open archive segment");
        input.seekg(0, std::ios::end);
        const auto size = input.tellg();
        if (size < 0) throw ScoreError("StorageError", "invalid archive segment size");
        if (static_cast<std::uint64_t>(size) > maxBytes)
            throw ScoreError("ReadAheadLimitReached", "read-ahead byte limit reached");
        input.seekg(0);
        std::string data((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        if (input.bad()) throw ScoreError("StorageError", "cannot read archive segment");
        return data;
    }
    std::string writeArchive(const std::string& data, PendingFiles& pending)
    {
        if (!pending.archiveBytes) pending.archiveBytes = archiveBytes();
        const auto used = *pending.archiveBytes;
        if (used > options.maxArchiveBytes || data.size() > options.maxArchiveBytes - used)
            throw ScoreError("StorageLimitReached", "archive capacity reached");
        const auto available = availableSpace(std::filesystem::u8path(options.archiveDirectory));
        if (available <= options.minFreeBytes || data.size() > available - options.minFreeBytes)
            throw ScoreError("StorageLimitReached", "archive disk reserve reached");
        std::error_code ec;
        const auto directory = std::filesystem::u8path(options.archiveDirectory);
        std::filesystem::create_directories(directory, ec);
        if (ec) throw ScoreError("StorageError", ec.message());
        const std::string name = uuid7() + ".seg";
        const auto path = directory / name;
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            throw ScoreError(GetLastError() == ERROR_DISK_FULL ? "StorageLimitReached" : "StorageError", "cannot create archive segment");
        pending.files.push_back(path);
        bool ok = true, full = false;
        std::size_t written = 0;
        while (written < data.size())
        {
            DWORD amount = 0;
            const auto chunk = static_cast<DWORD>(std::min<std::size_t>(data.size() - written, 1024 * 1024));
            if (!WriteFile(file, data.data() + written, chunk, &amount, nullptr) || amount != chunk)
            {
                full = GetLastError() == ERROR_DISK_FULL;
                ok = false;
                break;
            }
            written += amount;
        }
        if (ok && !FlushFileBuffers(file)) { full = GetLastError() == ERROR_DISK_FULL; ok = false; }
        if (!CloseHandle(file)) ok = false;
        if (!ok) throw ScoreError(full ? "StorageLimitReached" : "StorageError", "cannot persist archive segment");
        *pending.archiveBytes += data.size();
        return name;
    }
    Measure get(const std::string& id, std::uint64_t maxBytes = UINT64_MAX)
    {
        const auto sql = "SELECT " + measureColumns() + " FROM measures WHERE id=?";
        Statement q(db, sql.c_str());
        q.text(1, id);
        if (!q.step()) throw ScoreError("MeasureNotFound", "measure not found: " + id);
        const auto dataBytes = static_cast<std::uint64_t>(q.byteCount(2));
        const auto memoBytes = static_cast<std::uint64_t>(q.byteCount(6));
        if (dataBytes > maxBytes || memoBytes > maxBytes - dataBytes)
            throw ScoreError("ReadAheadLimitReached", "read-ahead byte limit reached");
        const auto archiveLimit = maxBytes - memoBytes;
        const auto [createdAt, updatedAt] = measureTimestamps(q.text(0), q);
        return {q.text(0), keyString(q.integer(1)), decode(q.isNull(2) ? readArchive(q.text(3), archiveLimit) : q.blob(2)),
                createdAt, updatedAt, measureMemo(q)};
    }
    std::vector<std::pair<std::string, Key>> neighbors(Key lo, Key hi)
    {
        Statement q(db, "SELECT id,order_key FROM measures WHERE order_key>? AND order_key<? ORDER BY order_key");
        q.integer(1, lo); q.integer(2, hi);
        std::vector<std::pair<std::string, Key>> result;
        while (q.step()) result.emplace_back(q.text(0), q.integer(1));
        return result;
    }

    // Expand only around an exhausted gap, redistributing that contiguous window.
    std::vector<Key> allocate(Key before, std::size_t count)
    {
        if (count == 0 || count > 1000000) throw ScoreError("InvalidArgument", "invalid insert count");
        Key left = 0;
        {
            Statement q(db, "SELECT COALESCE(MAX(order_key),0) FROM measures WHERE order_key<?");
            q.integer(1, before); q.step(); left = q.integer(0);
        }
        Key outerLeft = left;
        Key outerRight = before;
        auto room = [&] {
            const auto existing = neighbors(outerLeft, outerRight).size();
            return (outerRight - outerLeft) / static_cast<Key>(existing + count + 1) > 0;
        };
        while (!room())
        {
            const Key oldLeft = outerLeft, oldRight = outerRight;
            if (outerLeft > 0)
            {
                Statement q(db, "SELECT COALESCE(MAX(order_key),0) FROM measures WHERE order_key<?");
                q.integer(1, outerLeft); q.step(); outerLeft = q.integer(0);
            }
            if (outerRight < maxKey)
            {
                Statement q(db, "SELECT COALESCE(MIN(order_key),?) FROM measures WHERE order_key>?");
                q.integer(1, maxKey); q.integer(2, outerRight); q.step(); outerRight = q.integer(0);
            }
            if (oldLeft == outerLeft && oldRight == outerRight)
                throw ScoreError("StorageLimitReached", "order key space exhausted");
        }
        auto existing = neighbors(outerLeft, outerRight);
        const auto step = (outerRight - outerLeft) / static_cast<Key>(existing.size() + count + 1);
        std::vector<std::pair<std::string, Key>> updated;
        std::vector<Key> result;
        std::size_t slot = 0;
        bool inserted = false;
        const auto assignInsert = [&] {
            for (std::size_t i = 0; i < count; ++i)
                result.push_back(outerLeft + static_cast<Key>(++slot) * step);
        };
        for (const auto& [id, old] : existing)
        {
            if (!inserted && old >= before) { assignInsert(); inserted = true; }
            updated.emplace_back(id, outerLeft + static_cast<Key>(++slot) * step);
        }
        if (!inserted) assignInsert();
        for (const auto& [id, k] : updated)
        {
            Statement q(db, "UPDATE measures SET order_key=-order_key WHERE id=?");
            q.text(1, id); q.step();
        }
        for (const auto& [id, k] : updated)
        {
            Statement q(db, "UPDATE measures SET order_key=? WHERE id=?");
            q.integer(1, k); q.text(2, id); q.step();
        }
        return result;
    }

    void validateCandidate(const CandidateValidator& validator,
                           const std::map<std::string, std::pair<std::size_t, std::size_t>>& inserted = {},
                           std::optional<Key> start = std::nullopt, bool waitingContinuation = false,
                           std::optional<Key> waitingAnchor = std::nullopt)
    {
        if (!validator) return;
        Statement q(db, "SELECT bpm FROM tempo_default WHERE id=1");
        if (!q.step()) throw ScoreError("StorageError", "missing tempo default");
        auto bpm = q.real(0);
        if (start)
        {
            Statement prior(db,
                "SELECT p.offset,p.bpm FROM tempo_points p JOIN measures m ON m.id=p.measure_id "
                "WHERE m.order_key=(SELECT MAX(m2.order_key) FROM measures m2 "
                "WHERE m2.order_key<? AND EXISTS(SELECT 1 FROM tempo_points p2 WHERE p2.measure_id=m2.id))");
            prior.integer(1, *start);
            std::string latest;
            while (prior.step())
            {
                const auto offset = prior.text(0);
                if (latest.empty() || compareOffsets(latest, offset) < 0)
                {
                    latest = offset;
                    bpm = prior.real(1);
                }
            }
        }
        CandidateNext next = [&](const std::optional<std::string>& after) -> std::optional<CandidateMeasure> {
            Statement ids(db, "SELECT id,order_key FROM measures WHERE order_key>? ORDER BY order_key LIMIT 1");
            ids.integer(1, after ? parseKey(*after) : start ? *start - 1 : 0);
            if (!ids.step()) return std::nullopt;
            const auto id = ids.text(0);
            const auto key = ids.integer(1);
            const auto limit = options.maxReadAheadBytes;
            if (limit < sizeof(CandidateMeasure) + sizeof(Measure))
                throw ScoreError("ReadAheadLimitReached", "candidate read limit reached");
            auto measure = get(id, limit - sizeof(CandidateMeasure));
            std::uint64_t used = sizeof(CandidateMeasure) + measure.id.capacity() +
                measure.orderKey.capacity() + measure.data.timeSignature.capacity() +
                measure.data.notes.capacity() * sizeof(ScoreNote) +
                (measure.data.tempoChanges
                    ? measure.data.tempoChanges->capacity() * sizeof(TempoChange) : 0);
            if (measure.memo) used += measure.memo->capacity();
            for (const auto& note : measure.data.notes)
                used += note.beatOffset.capacity() + note.duration.capacity() +
                        note.kind.capacity() + note.notation.capacity() + note.articulation.capacity() +
                        (note.shape ? note.shape->capacity() : 0);
            if (measure.data.tempoChanges)
                for (const auto& change : *measure.data.tempoChanges)
                    used += change.beatOffset.capacity();
            if (used > limit) throw ScoreError("ReadAheadLimitReached", "candidate read limit reached");
            CandidateMeasure result{std::move(measure), {}};
            result.waitingFuture = waitingContinuation && (!waitingAnchor || key > *waitingAnchor);
            if (const auto location = inserted.find(id); location != inserted.end())
            {
                result.operationIndex = location->second.first;
                result.measureIndex = location->second.second;
            }
            Statement points(db, "SELECT offset,bpm FROM tempo_points WHERE measure_id=?");
            points.text(1, id);
            while (points.step())
            {
                TempoPoint point{{id, points.text(0)}, points.real(1)};
                const auto bytes = sizeof(TempoPoint) + point.position.measureId.capacity() +
                    point.position.beatOffset.capacity();
                if (bytes > limit - used)
                    throw ScoreError("ReadAheadLimitReached", "candidate tempo limit reached");
                used += bytes;
                result.tempoPoints.push_back(std::move(point));
            }
            if (measure.data.tempoChanges)
                for (const auto& change : *measure.data.tempoChanges)
                {
                    TempoPoint point{{id, change.beatOffset}, change.bpm};
                    const auto bytes = sizeof(TempoPoint) + point.position.measureId.capacity() +
                        point.position.beatOffset.capacity();
                    if (bytes > limit - used)
                        throw ScoreError("ReadAheadLimitReached", "candidate tempo limit reached");
                    used += bytes;
                    result.tempoPoints.push_back(std::move(point));
                }
            return result;
        };
        validator(bpm, next);
    }

    sqlite3* db = nullptr;
    std::mutex mutex;
    NotationCapabilities capabilities;
    bool keyLabelNotation = false;
    bool hasMeasureTimestamps = false;
    bool hasMeasureMemo = false;
    StorageOptions options;
};

ScoreStream::ScoreStream(const std::string& path, NotationCapabilities c, StorageOptions options)
    : impl(std::make_unique<Impl>(path, std::move(c), std::move(options))) {}
ScoreStream::~ScoreStream() = default;

NotationCapabilities ScoreStream::compatibleCapabilities(NotationCapabilities capabilities) const
{
    return impl->compatibleCapabilities(std::move(capabilities));
}

std::int64_t ScoreStream::revision()
{
    std::lock_guard lock(impl->mutex);
    return impl->revision();
}

Measure ScoreStream::getMeasure(const std::string& id)
{
    std::lock_guard lock(impl->mutex);
    return impl->get(id);
}

MeasurePage ScoreStream::listMeasures(const std::optional<std::string>& after, std::size_t limit,
                                      const std::optional<std::string>& before,
                                      const std::optional<std::int64_t>& fromOrdinal,
                                      bool summaryOnly)
{
    if (limit == 0 || limit > 1000) throw ScoreError("InvalidArgument", "limit must be 1..1000");
    if ((after.has_value() + before.has_value() + fromOrdinal.has_value()) > 1 ||
        (fromOrdinal && *fromOrdinal < 1))
        throw ScoreError("InvalidArgument", "invalid range start");
    std::lock_guard lock(impl->mutex);
    Transaction transaction(impl->db, false);
    const auto sql = "SELECT " + impl->measureColumns(summaryOnly) +
        (fromOrdinal ? " FROM measures ORDER BY order_key LIMIT ? OFFSET ?"
         : before ? " FROM measures WHERE order_key<? ORDER BY order_key DESC LIMIT ?"
                  : " FROM measures WHERE order_key>? ORDER BY order_key LIMIT ?");
    Statement q(impl->db, sql.c_str());
    if (fromOrdinal)
    {
        q.integer(1, static_cast<Key>(limit + 1));
        q.integer(2, *fromOrdinal - 1);
    }
    else
    {
        q.integer(1, before ? parseKey(*before) : after ? parseKey(*after) : 0);
        q.integer(2, static_cast<Key>(limit + 1));
    }
    MeasurePage page;
    while (q.step())
    {
        if (page.measures.size() == limit) { page.nextCursor = page.measures.back().orderKey; break; }
        const auto [createdAt, updatedAt] = impl->measureTimestamps(q.text(0), q);
        page.measures.push_back({q.text(0), keyString(q.integer(1)),
            summaryOnly ? MeasureData{} : decode(q.isNull(2) ? impl->readArchive(q.text(3)) : q.blob(2)),
            createdAt, updatedAt, impl->measureMemo(q)});
    }
    if (before) std::reverse(page.measures.begin(), page.measures.end());
    page.revision = impl->revision();
    Statement count(impl->db, "SELECT count(*) FROM measures");
    count.step();
    page.totalCount = count.integer(0);
    if (!page.measures.empty())
    {
        Statement preceding(impl->db, "SELECT count(*) FROM measures WHERE order_key<?");
        preceding.integer(1, parseKey(page.measures.front().orderKey));
        preceding.step();
        auto ordinal = preceding.integer(0) + 1;
        for (std::size_t i = 0; i < page.measures.size(); ++i)
            page.ordinals.push_back(ordinal++);
    }
    transaction.commit();
    return page;
}

MemoWindow ScoreStream::listMemoWindow(std::int64_t fromIndex, std::size_t limit,
                                       const std::optional<std::string>& aroundMeasureId,
                                       const std::optional<std::string>& dayStart,
                                       const std::optional<std::string>& dayEnd)
{
    if (fromIndex < 1 || limit == 0 || limit > 1000 || dayStart.has_value() != dayEnd.has_value() ||
        (dayStart && (!validUtcTimestamp(*dayStart) || !validUtcTimestamp(*dayEnd) ||
                      *dayStart >= *dayEnd)) || (aroundMeasureId && dayStart))
        throw ScoreError("InvalidArgument", "invalid memo window");
    std::lock_guard lock(impl->mutex);
    Transaction transaction(impl->db, false);
    MemoWindow page;
    page.revision = impl->revision();
    page.startIndex = fromIndex;
    if (impl->hasMeasureMemo)
    {
        Statement count(impl->db, "SELECT count(*) FROM measures WHERE memo IS NOT NULL AND memo<>''");
        count.step();
        page.totalCount = count.integer(0);
        const std::string timestamp = impl->hasMeasureTimestamps
            ? "COALESCE(updated_at,created_at,humming_uuid_time(id))"
            : "humming_uuid_time(id)";
        std::optional<std::pair<std::string, Key>> anchor;
        if (aroundMeasureId)
        {
            const auto sql = "SELECT " + timestamp +
                ",order_key FROM measures WHERE memo IS NOT NULL AND memo<>'' AND id=?";
            Statement target(impl->db, sql.c_str());
            target.text(1, *aroundMeasureId);
            if (target.step()) anchor = {{target.text(0), target.integer(1)}};
        }
        else if (dayStart)
        {
            const auto sql = "SELECT " + timestamp +
                ",order_key FROM measures WHERE memo IS NOT NULL AND memo<>'' AND " +
                timestamp + ">=? AND " + timestamp + "<? ORDER BY " + timestamp + ",order_key LIMIT 1";
            Statement target(impl->db, sql.c_str());
            target.text(1, *dayStart);
            target.text(2, *dayEnd);
            if (target.step()) anchor = {{target.text(0), target.integer(1)}};
            if (!anchor)
            {
                const auto previousSql = "SELECT " + timestamp +
                    ",order_key FROM measures WHERE memo IS NOT NULL AND memo<>'' AND " +
                    timestamp + "<? ORDER BY " + timestamp + " DESC,order_key DESC LIMIT 1";
                Statement previous(impl->db, previousSql.c_str());
                previous.text(1, *dayStart);
                if (previous.step()) anchor = {{previous.text(0), previous.integer(1)}};
            }
            if (!anchor && page.totalCount)
            {
                const auto firstSql = "SELECT " + timestamp +
                    ",order_key FROM measures WHERE memo IS NOT NULL AND memo<>'' ORDER BY " +
                    timestamp + ",order_key LIMIT 1";
                Statement first(impl->db, firstSql.c_str());
                if (first.step()) anchor = {{first.text(0), first.integer(1)}};
            }
        }
        if (anchor)
        {
            const auto rankSql = "SELECT count(*) FROM measures WHERE memo IS NOT NULL AND memo<>'' AND (" +
                timestamp + "<? OR (" + timestamp + "=? AND order_key<?))";
            Statement rank(impl->db, rankSql.c_str());
            rank.text(1, anchor->first);
            rank.text(2, anchor->first);
            rank.integer(3, anchor->second);
            rank.step();
            page.anchorIndex = rank.integer(0) + 1;
            page.startIndex = std::max<Key>(1, *page.anchorIndex - static_cast<Key>(limit / 2));
        }
        const auto sql = "SELECT id,order_key FROM measures WHERE memo IS NOT NULL AND memo<>'' ORDER BY " + timestamp +
            ",order_key LIMIT ? OFFSET ?";
        Statement q(impl->db, sql.c_str());
        q.integer(1, static_cast<Key>(limit));
        q.integer(2, page.startIndex - 1);
        while (q.step())
        {
            const auto id = q.text(0);
            const auto detailsSql = "SELECT " + impl->measureColumns(true) + " FROM measures WHERE id=?";
            Statement details(impl->db, detailsSql.c_str());
            details.text(1, id);
            if (!details.step()) throw ScoreError("StorageError", "memo disappeared during snapshot");
            const auto [createdAt, updatedAt] = impl->measureTimestamps(id, details);
            page.measures.push_back({id, keyString(q.integer(1)), MeasureData{},
                                     createdAt, updatedAt, impl->measureMemo(details)});
            Statement ordinal(impl->db, "SELECT count(*) FROM measures WHERE order_key<?");
            ordinal.integer(1, q.integer(1));
            ordinal.step();
            page.ordinals.push_back(ordinal.integer(0) + 1);
        }
    }
    transaction.commit();
    return page;
}

NavigationResult ScoreStream::firstPosition()
{
    std::lock_guard lock(impl->mutex);
    Transaction transaction(impl->db, false);
    NavigationResult result{std::nullopt, impl->revision()};
    Statement q(impl->db, "SELECT id FROM measures ORDER BY order_key LIMIT 1");
    if (q.step()) result.position = ScorePosition{q.text(0), "0/1"};
    transaction.commit();
    return result;
}

NavigationResult ScoreStream::skipPosition(const ScorePosition& current, SkipDirection direction,
                                           std::size_t measureCount)
{
    if (measureCount != 1 && measureCount != 4 && measureCount != 8)
        throw ScoreError("InvalidArgument", "skip count must be 1, 4 or 8");
    if (direction != SkipDirection::previous && direction != SkipDirection::next)
        throw ScoreError("InvalidArgument", "invalid skip direction");
    std::lock_guard lock(impl->mutex);
    Transaction transaction(impl->db, false);
    const auto measure = impl->get(current.measureId);
    if (!validPositionOffset(current.beatOffset, measure.data.timeSignature))
        throw ScoreError("InvalidPosition", "invalid playback position");
    const auto key = impl->key(current.measureId);
    Statement q(impl->db, direction == SkipDirection::next
        ? "SELECT id FROM measures WHERE order_key>? ORDER BY order_key ASC LIMIT ?"
        : "SELECT id FROM measures WHERE order_key<? ORDER BY order_key DESC LIMIT ?");
    q.integer(1, key);
    q.integer(2, static_cast<Key>(measureCount));
    std::string destination = current.measureId;
    std::size_t moved = 0;
    while (q.step())
    {
        destination = q.text(0);
        ++moved;
    }
    NavigationResult result{ScorePosition{std::move(destination), "0/1"}, impl->revision(),
                            moved < measureCount};
    transaction.commit();
    return result;
}

NavigationResult ScoreStream::nextMeasure(const std::string& measureId)
{
    std::lock_guard lock(impl->mutex);
    Transaction transaction(impl->db, false);
    const auto key = impl->key(measureId);
    Statement q(impl->db, "SELECT id FROM measures WHERE order_key>? ORDER BY order_key ASC LIMIT 1");
    q.integer(1, key);
    const auto destination = q.step() ? q.text(0) : measureId;
    NavigationResult result{ScorePosition{destination, "0/1"}, impl->revision()};
    transaction.commit();
    return result;
}

TempoMap ScoreStream::getTempoMap()
{
    std::lock_guard lock(impl->mutex);
    exec(impl->db, "BEGIN");
    try
    {
        Statement q(impl->db, "SELECT bpm FROM tempo_default WHERE id=1");
        if (!q.step()) throw ScoreError("StorageError", "missing tempo default");
        TempoMap result{q.real(0), {}, impl->revision()};
        Statement points(impl->db, "SELECT p.measure_id,p.offset,p.bpm,m.order_key FROM tempo_points p JOIN measures m ON m.id=p.measure_id ORDER BY m.order_key");
        std::vector<std::pair<Key, TempoPoint>> ordered;
        while (points.step())
            ordered.push_back({points.integer(3), {{points.text(0), points.text(1)}, points.real(2)}});
        std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
            return a.first == b.first ? compareOffsets(a.second.position.beatOffset, b.second.position.beatOffset) < 0 : a.first < b.first;
        });
        for (auto& item : ordered) result.points.push_back(std::move(item.second));
        exec(impl->db, "COMMIT");
        return result;
    }
    catch (...) { sqlite3_exec(impl->db, "ROLLBACK", nullptr, nullptr, nullptr); throw; }
}

double ScoreStream::defaultTempo()
{
    std::lock_guard lock(impl->mutex);
    Statement q(impl->db, "SELECT bpm FROM tempo_default WHERE id=1");
    if (!q.step()) throw ScoreError("StorageError", "missing tempo default");
    return q.real(0);
}

std::int64_t ScoreStream::updateTempoMap(double defaultBpm, const std::vector<TempoPoint>& upsertPoints,
                                         const std::vector<ScorePosition>& deletePoints, std::int64_t expectedRevision,
                                         const CandidateValidator& validator)
{
    if (!std::isfinite(defaultBpm) || defaultBpm <= 0) throw ScoreError("InvalidTempo", "default BPM must be positive and finite");
    std::lock_guard lock(impl->mutex);
    Transaction transaction(impl->db);
    if (impl->revision() != expectedRevision) throw ScoreError("RevisionConflict", "stale revision");
    if (expectedRevision == maxKey) throw ScoreError("StorageLimitReached", "revision exhausted");
    impl->requireDatabaseSpace();
    struct OffsetLess
    {
        bool operator()(const std::string& a, const std::string& b) const { return compareOffsets(a, b) < 0; }
    };
    struct Candidate
    {
        std::string timeSignature;
        std::map<std::string, double, OffsetLess> points;
    };
    std::map<std::string, Candidate> candidates;
    const auto candidate = [&](const ScorePosition& position) -> Candidate& {
        auto [it, inserted] = candidates.try_emplace(position.measureId);
        if (inserted)
        {
            it->second.timeSignature = impl->get(position.measureId,
                validator ? impl->options.maxReadAheadBytes : UINT64_MAX).data.timeSignature;
            Statement q(impl->db, "SELECT offset,bpm FROM tempo_points WHERE measure_id=?");
            q.text(1, position.measureId);
            while (q.step()) it->second.points.emplace(q.text(0), q.real(1));
        }
        if (!validTempoPositionOffset(position.beatOffset, it->second.timeSignature))
            throw ScoreError("InvalidPosition", "invalid tempo point position");
        return it->second;
    };
    for (const auto& position : deletePoints) candidate(position).points.erase(position.beatOffset);
    for (const auto& point : upsertPoints)
    {
        if (!std::isfinite(point.bpm) || point.bpm <= 0) throw ScoreError("InvalidTempo", "BPM must be positive and finite");
        auto& points = candidate(point.position).points;
        points.erase(point.position.beatOffset);
        points.emplace(point.position.beatOffset, point.bpm);
    }
    for (const auto& [measureId, state] : candidates)
    {
        Statement remove(impl->db, "DELETE FROM tempo_points WHERE measure_id=?");
        remove.text(1, measureId); remove.step();
        for (const auto& [offset, bpm] : state.points)
        {
            Statement q(impl->db, "INSERT INTO tempo_points VALUES(?,?,?)");
            q.text(1, measureId); q.text(2, offset); q.real(3, bpm); q.step();
        }
    }
    Statement update(impl->db, "UPDATE tempo_default SET bpm=? WHERE id=1");
    update.real(1, defaultBpm); update.step();
    impl->validateCandidate(validator);
    exec(impl->db, "UPDATE metadata SET revision=revision+1 WHERE id=1");
    transaction.commit();
    return expectedRevision + 1;
}

void ScoreStream::archiveBefore(const std::string& beforeMeasureId)
{
    std::lock_guard lock(impl->mutex);
    Transaction transaction(impl->db);
    PendingFiles pending;
    impl->requireDatabaseSpace();
    const auto before = impl->key(beforeMeasureId);
    Key cursor = 0;
    for (;;)
    {
        std::string id, data;
        Key order = 0;
        {
            Statement q(impl->db, "SELECT id,order_key,data FROM measures WHERE order_key>? AND order_key<? AND archive IS NULL ORDER BY order_key LIMIT 1");
            q.integer(1, cursor); q.integer(2, before);
            if (!q.step()) break;
            id = q.text(0); order = q.integer(1); data = q.blob(2);
        }
        const auto filename = impl->writeArchive(data, pending);
        Statement q(impl->db, "UPDATE measures SET data=NULL,archive=? WHERE id=?");
        q.text(1, filename); q.text(2, id); q.step();
        cursor = order;
    }
    transaction.commit();
    pending.committed = true;
}

StorageMetrics ScoreStream::storageMetrics()
{
    std::lock_guard lock(impl->mutex);
    return {impl->hotBytes(), impl->archiveBytes(), impl->options.maxHotBytes, impl->options.maxArchiveBytes,
            impl->options.maxReadAheadBytes, impl->options.maxReadAheadMeasures, impl->databaseAvailable(),
            impl->availableSpace(std::filesystem::u8path(impl->options.archiveDirectory)), impl->options.minFreeBytes};
}

std::shared_ptr<const ReadAhead> ScoreStream::readAhead(const std::string& firstMeasureId, std::size_t count,
                                                       std::uint64_t byteLimit)
{
    const auto maxBytes = std::min(impl->options.maxReadAheadBytes, byteLimit);
    if (count == 0 || count > impl->options.maxReadAheadMeasures || count > static_cast<std::size_t>(maxKey))
        throw ScoreError("ReadAheadLimitReached", "read-ahead measure limit reached");
    if (count > (maxBytes - std::min<std::uint64_t>(maxBytes, sizeof(ReadAhead))) / sizeof(Measure))
        throw ScoreError("ReadAheadLimitReached", "read-ahead byte limit reached");
    std::lock_guard lock(impl->mutex);
    exec(impl->db, "BEGIN");
    try
    {
        const auto start = impl->key(firstMeasureId);
        auto result = std::make_shared<ReadAhead>();
        result->revision = impl->revision();
        result->bytes = sizeof(ReadAhead) + count * sizeof(Measure);
        result->measures.reserve(count);
        Statement q(impl->db, "SELECT id FROM measures WHERE order_key>=? ORDER BY order_key LIMIT ?");
        q.integer(1, start); q.integer(2, static_cast<Key>(count));
        while (q.step())
        {
            auto measure = impl->get(q.text(0), maxBytes - result->bytes);
            std::uint64_t bytes = measure.id.capacity() + measure.orderKey.capacity() +
                                  measure.data.timeSignature.capacity() + 3 + measure.data.notes.capacity() * sizeof(ScoreNote) +
                                  (measure.data.tempoChanges
                                      ? measure.data.tempoChanges->capacity() * sizeof(TempoChange) : 0);
            if (measure.memo) bytes += measure.memo->capacity();
            for (const auto& note : measure.data.notes)
                bytes += note.beatOffset.capacity() + note.duration.capacity() + note.kind.capacity() +
                         note.notation.capacity() + note.articulation.capacity() +
                         (note.shape ? note.shape->capacity() : 0) + 5;
            if (measure.data.tempoChanges)
                for (const auto& change : *measure.data.tempoChanges)
                    bytes += change.beatOffset.capacity() + 2;
            if (bytes > maxBytes || result->bytes > maxBytes - bytes)
                throw ScoreError("ReadAheadLimitReached", "read-ahead byte limit reached");
            result->bytes += bytes;
            result->measures.push_back(std::move(measure));
        }
        {
            Statement qDefault(impl->db, "SELECT bpm FROM tempo_default WHERE id=1");
            if (!qDefault.step()) throw ScoreError("StorageError", "missing tempo default");
            result->initialBpm = qDefault.real(0);
            Statement prior(impl->db,
                "SELECT p.offset,p.bpm FROM tempo_points p JOIN measures m ON m.id=p.measure_id "
                "WHERE m.order_key=(SELECT MAX(m2.order_key) FROM measures m2 "
                "WHERE m2.order_key<? AND EXISTS(SELECT 1 FROM tempo_points p2 WHERE p2.measure_id=m2.id))");
            prior.integer(1, start);
            std::string latest;
            while (prior.step())
            {
                const auto offset = prior.text(0);
                if (latest.empty() || compareOffsets(latest, offset) < 0)
                {
                    latest = offset;
                    result->initialBpm = prior.real(1);
                }
            }
        }
        const auto end = parseKey(result->measures.back().orderKey);
        Statement countPoints(impl->db,
            "SELECT COUNT(*) FROM tempo_points p JOIN measures m ON m.id=p.measure_id WHERE m.order_key>=? AND m.order_key<=?");
        countPoints.integer(1, start); countPoints.integer(2, end); countPoints.step();
        auto pointCount = static_cast<std::uint64_t>(countPoints.integer(0));
        for (const auto& measure : result->measures)
            if (measure.data.tempoChanges)
                pointCount += measure.data.tempoChanges->size();
        if (pointCount > (maxBytes - result->bytes) / sizeof(TempoPoint))
            throw ScoreError("ReadAheadLimitReached", "read-ahead tempo limit reached");
        result->tempoPoints.reserve(static_cast<std::size_t>(pointCount));
        const auto capacityBytes = result->tempoPoints.capacity() * sizeof(TempoPoint);
        if (capacityBytes > maxBytes - result->bytes)
            throw ScoreError("ReadAheadLimitReached", "read-ahead tempo limit reached");
        result->bytes += capacityBytes;
        Statement points(impl->db,
            "SELECT p.measure_id,p.offset,p.bpm,m.order_key FROM tempo_points p "
            "JOIN measures m ON m.id=p.measure_id WHERE m.order_key>=? AND m.order_key<=? ORDER BY m.order_key");
        points.integer(1, start); points.integer(2, end);
        while (points.step())
        {
            TempoPoint point{{points.text(0), points.text(1)}, points.real(2)};
            const auto bytes = point.position.measureId.capacity() + point.position.beatOffset.capacity() + 2;
            if (bytes > maxBytes - result->bytes)
                throw ScoreError("ReadAheadLimitReached", "read-ahead tempo limit reached");
            result->bytes += bytes;
            result->tempoPoints.push_back(std::move(point));
        }
        for (const auto& measure : result->measures)
            if (measure.data.tempoChanges)
                for (const auto& change : *measure.data.tempoChanges)
                {
                    TempoPoint point{{measure.id, change.beatOffset}, change.bpm};
                    const auto bytes = point.position.measureId.capacity() +
                        point.position.beatOffset.capacity() + 2;
                    if (bytes > maxBytes - result->bytes)
                        throw ScoreError("ReadAheadLimitReached", "read-ahead tempo limit reached");
                    result->bytes += bytes;
                    result->tempoPoints.push_back(std::move(point));
                }
        std::map<std::string, Key> orderKeys;
        for (const auto& measure : result->measures)
            orderKeys.emplace(measure.id, parseKey(measure.orderKey));
        std::stable_sort(result->tempoPoints.begin(), result->tempoPoints.end(),
                         [&](const TempoPoint& a, const TempoPoint& b) {
            const auto aKey = orderKeys.at(a.position.measureId);
            const auto bKey = orderKeys.at(b.position.measureId);
            return aKey == bKey
                ? compareOffsets(a.position.beatOffset, b.position.beatOffset) < 0
                : aKey < bKey;
        });
        exec(impl->db, "COMMIT");
        return result;
    }
    catch (...) { sqlite3_exec(impl->db, "ROLLBACK", nullptr, nullptr, nullptr); throw; }
}

void ScoreStream::validatePlaybackRange(const ScorePosition& position, std::int64_t expectedRevision,
                                        const CandidateValidator& validator)
{
    std::lock_guard lock(impl->mutex);
    Transaction transaction(impl->db, false);
    const auto revision = impl->revision();
    try
    {
        if (revision != expectedRevision) throw ScoreError("RevisionConflict", "score changed while preparing playback");
        const auto start = impl->key(position.measureId);
        impl->validateCandidate(validator, {}, start);
        transaction.commit();
    }
    catch (const ScoreError& error)
    {
        auto annotated = error;
        if (!annotated.revision) annotated.revision = revision;
        throw annotated;
    }
}

BatchResult ScoreStream::applyScoreBatch(const std::vector<ScoreOperation>& operations,
                                         std::int64_t expectedRevision, const EditGuard& guard,
                                         std::optional<std::string> memo, std::optional<TempoUpdate> tempo,
                                         const CandidateValidator& validator, bool validateOnly)
{
    if (operations.empty()) throw ScoreError("InvalidArgument", "empty batch");
    std::lock_guard lock(impl->mutex);
    Transaction transaction(impl->db);
    PendingFiles pending;
    struct MeasureMetadataColumnGuard
    {
        Impl& stream;
        bool hadTimestamps;
        bool hadMemo;
        bool added = false;
        ~MeasureMetadataColumnGuard()
        {
            if (added)
            {
                stream.hasMeasureTimestamps = hadTimestamps;
                stream.hasMeasureMemo = hadMemo;
            }
        }
    } metadataColumnGuard{*impl, impl->hasMeasureTimestamps, impl->hasMeasureMemo};
    if (impl->revision() != expectedRevision) throw ScoreError("RevisionConflict", "stale revision");
    if (expectedRevision == maxKey) throw ScoreError("StorageLimitReached", "revision exhausted");
    if (memo)
    {
        bool hasTargetCandidate = false;
        for (const auto& operation : operations)
        {
            if (const auto* append = std::get_if<AppendMeasures>(&operation))
                hasTargetCandidate = hasTargetCandidate || !append->measures.empty();
            else if (const auto* insert = std::get_if<InsertMeasuresBefore>(&operation))
                hasTargetCandidate = hasTargetCandidate || !insert->measures.empty();
            else if (std::holds_alternative<ReplaceMeasureRange>(operation))
                hasTargetCandidate = true;
        }
        if (!hasTargetCandidate)
            throw ScoreError("MemoTargetUnavailable", "generation memo requires an affected measure");
    }
    impl->requireDatabaseSpace();
    metadataColumnGuard.added = impl->ensureMeasureMetadataColumns();
    std::set<std::string> changed;
    std::vector<std::string> inserted;
    std::vector<std::string> deleted;
    std::map<std::string, std::pair<std::size_t, std::size_t>> insertedLocations;
    std::size_t operationIndex = 0;
    auto waitingAnchor = guard.waitingContinuation ? guard.waitingAnchorMeasureId : std::optional<std::string>{};
    auto startedAnchor = guard.currentMeasureId;
    const auto current = [&]() -> std::optional<Key> {
        if (!guard.playbackActive) return std::nullopt;
        if (guard.waitingDeletion && guard.waitingContinuation)
            return waitingAnchor ? std::optional<Key>(impl->key(*waitingAnchor)) : std::nullopt;
        if (!startedAnchor) throw ScoreError("InvalidArgument", "active playback requires a position");
        return impl->key(*startedAnchor);
    };
    const auto add = [&](Key before, const std::vector<MeasureData>& measures) {
        if (!pending.archiveBytes) pending.archiveBytes = impl->archiveBytes();
        if (*pending.archiveBytes >= impl->options.maxArchiveBytes)
            throw ScoreError("StorageLimitReached", "archive capacity reached");
        const auto keys = impl->allocate(before, measures.size());
        for (std::size_t i = 0; i < measures.size(); ++i)
        {
            auto data = measures[i];
            auto id = uuid7();
            for (;;)
            {
                Statement existing(impl->db, "SELECT 1 FROM measures WHERE id=? UNION ALL SELECT 1 FROM retired_measure_ids WHERE id=?");
                existing.text(1, id); existing.text(2, id);
                if (!existing.step()) break;
                id = uuid7();
            }
            const auto timestamp = timestampFromUuid7(id);
            Statement q(impl->db, "INSERT INTO measures(id,order_key,data,created_at,updated_at,memo) VALUES(?,?,?,?,?,NULL)");
            q.text(1, id); q.integer(2, keys[i]); q.blob(3, encode(data));
            q.text(4, timestamp); q.text(5, timestamp); q.step();
            changed.insert(id); inserted.push_back(id);
            insertedLocations.emplace(id, std::make_pair(operationIndex, i));
        }
    };
    for (const auto& op : operations)
    {
        std::visit([&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, AppendMeasures>) add(maxKey, value.measures);
            else if constexpr (std::is_same_v<T, InsertMeasuresBefore>)
            {
                const auto before = impl->key(value.beforeMeasureId);
                const auto position = current();
                if (position && before <= *position)
                    throw ScoreError("PlaybackConflict", "cannot insert at or before started measure",
                                     {{value.beforeMeasureId, std::nullopt, "insertion before playback position"}});
                add(before, value.measures);
            }
            else if constexpr (std::is_same_v<T, DeleteMeasureRange>)
            {
                if (value.measureCount == 0 || value.measureCount > 10000)
                    throw ScoreError("InvalidArgument", "invalid measure count");
                const auto first = impl->key(value.firstMeasureId);
                const auto position = guard.waitingDeletion ? std::nullopt : current();
                const auto deletionPosition = !guard.waitingDeletion && guard.deletionPositionMeasureId
                    ? std::optional<Key>(impl->key(*guard.deletionPositionMeasureId)) : std::nullopt;
                Statement q(impl->db, "SELECT id FROM measures WHERE order_key>=? ORDER BY order_key LIMIT ?");
                q.integer(1, first); q.integer(2, static_cast<Key>(value.measureCount));
                std::vector<std::string> targets;
                while (q.step()) targets.push_back(q.text(0));
                if (targets.size() != value.measureCount) throw ScoreError("InvalidArgument", "deletion range exceeds score");
                const auto last = impl->key(targets.back());
                const auto confirmedPosition = !guard.waitingDeletion && guard.confirmedPositionMeasureId
                    ? std::optional<Key>(impl->key(*guard.confirmedPositionMeasureId)) : std::nullopt;
                if (deletionPosition && first <= *deletionPosition && last >= *deletionPosition)
                    throw ScoreError("PlaybackConflict", "cannot delete the current measure",
                                     {{value.firstMeasureId, std::nullopt, "range contains playback position"}});
                if (confirmedPosition && first <= *confirmedPosition && last >= *confirmedPosition)
                    throw ScoreError("PlaybackConflict", "cannot delete the confirmed playback position",
                                     {{value.firstMeasureId, std::nullopt, "range contains playback position"}});
                if (position && (!deletionPosition || first > *deletionPosition) && first <= *position)
                    throw ScoreError("PlaybackConflict", "cannot delete a started measure",
                                     {{value.firstMeasureId, std::nullopt, "measure already started"}});
                if (startedAnchor && std::find(targets.begin(), targets.end(), *startedAnchor) != targets.end())
                    startedAnchor = guard.deletionPositionMeasureId;
                if (waitingAnchor && std::find(targets.begin(), targets.end(), *waitingAnchor) != targets.end())
                {
                    Statement previous(impl->db, "SELECT id FROM measures WHERE order_key<? ORDER BY order_key DESC LIMIT 1");
                    previous.integer(1, first);
                    waitingAnchor = previous.step() ? std::optional<std::string>(previous.text(0)) : std::nullopt;
                }
                for (const auto& id : targets)
                {
                    Statement retire(impl->db, "INSERT INTO retired_measure_ids(id) VALUES(?)");
                    retire.text(1, id); retire.step();
                    Statement points(impl->db, "DELETE FROM tempo_points WHERE measure_id=?");
                    points.text(1, id); points.step();
                    Statement remove(impl->db, "DELETE FROM measures WHERE id=?");
                    remove.text(1, id); remove.step();
                    changed.erase(id);
                    insertedLocations.erase(id);
                    deleted.push_back(id);
                }
            }
            else
            {
                if (value.measureCount == 0 || value.measureCount != value.replacementMeasures.size())
                    throw ScoreError("InvalidArgument", "replacement count mismatch");
                const auto first = impl->key(value.firstMeasureId);
                const auto position = current();
                Statement q(impl->db, "SELECT id,order_key FROM measures WHERE order_key>=? ORDER BY order_key LIMIT ?");
                q.integer(1, first); q.integer(2, static_cast<Key>(value.measureCount));
                std::vector<std::pair<std::string, Key>> targets;
                while (q.step()) targets.emplace_back(q.text(0), q.integer(1));
                if (targets.size() != value.measureCount) throw ScoreError("InvalidArgument", "replacement range exceeds score");
                for (std::size_t i = 0; i < targets.size(); ++i)
                {
                    if (position && targets[i].second <= *position)
                        throw ScoreError("PlaybackConflict", "cannot replace started measure",
                                         {{targets[i].first, std::nullopt, "measure already started"}});
                    const auto old = impl->get(targets[i].first,
                        validator ? impl->options.maxReadAheadBytes : UINT64_MAX);
                    auto data = value.replacementMeasures[i];
                    if (!data.tempoChanges) data.tempoChanges = old.data.tempoChanges.value_or(std::vector<TempoChange>{});
                    const auto replacement = encode(data);
                    if (!sameMeasureData(old.data, data))
                    {
                        if (old.data.notes != data.notes)
                        {
                            Statement update(impl->db,
                                "UPDATE measures SET data=?,created_at=COALESCE(created_at,?),updated_at=? WHERE id=?");
                            update.blob(1, replacement); update.text(2, old.createdAt);
                            update.text(3, currentTimestamp()); update.text(4, targets[i].first); update.step();
                        }
                        else
                        {
                            Statement update(impl->db, "UPDATE measures SET data=? WHERE id=?");
                            update.blob(1, replacement); update.text(2, targets[i].first); update.step();
                        }
                    }
                    changed.insert(targets[i].first);
                }
            }
        }, op);
        ++operationIndex;
    }
    if (memo)
    {
        if (changed.empty())
            throw ScoreError("MemoTargetUnavailable", "generation memo requires an affected measure");
        auto target = changed.begin();
        for (auto it = std::next(target); it != changed.end(); ++it)
            if (impl->key(*it) < impl->key(*target)) target = it;
        const auto previous = impl->get(*target, validator ? impl->options.maxReadAheadBytes : UINT64_MAX);
        const auto replacement = memo->empty() ? std::optional<std::string>{} : memo;
        if (previous.memo != replacement)
        {
            Statement update(impl->db,
                "UPDATE measures SET created_at=COALESCE(created_at,?),updated_at=?,memo=? WHERE id=?");
            update.text(1, previous.createdAt);
            update.text(2, currentTimestamp());
            if (replacement) update.text(3, *replacement); else update.null(3);
            update.text(4, *target);
            update.step();
        }
    }
    if (tempo)
    {
        if (!std::isfinite(tempo->defaultBpm) || tempo->defaultBpm <= 0)
            throw ScoreError("InvalidTempo", "default BPM must be positive and finite");
        struct OffsetLess
        {
            bool operator()(const std::string& a, const std::string& b) const { return compareOffsets(a, b) < 0; }
        };
        struct Candidate
        {
            std::string timeSignature;
            std::map<std::string, double, OffsetLess> points;
        };
        std::map<std::string, Candidate> candidates;
        const auto candidate = [&](const ScorePosition& position) -> Candidate& {
            try { compareOffsets(position.beatOffset, "0/1"); }
            catch (const std::invalid_argument&) { throw ScoreError("InvalidPosition", "invalid tempo point position"); }
            auto [it, added] = candidates.try_emplace(position.measureId);
            if (added)
            {
                it->second.timeSignature = impl->get(position.measureId,
                    validator ? impl->options.maxReadAheadBytes : UINT64_MAX).data.timeSignature;
                Statement q(impl->db, "SELECT offset,bpm FROM tempo_points WHERE measure_id=?");
                q.text(1, position.measureId);
                while (q.step()) it->second.points.emplace(q.text(0), q.real(1));
            }
            return it->second;
        };
        for (const auto& position : tempo->deletePoints)
        {
            auto& state = candidate(position);
            if (!state.points.erase(position.beatOffset) &&
                !validTempoPositionOffset(position.beatOffset, state.timeSignature))
                throw ScoreError("InvalidPosition", "invalid tempo point position");
        }
        for (const auto& point : tempo->upsertPoints)
        {
            if (!std::isfinite(point.bpm) || point.bpm <= 0)
                throw ScoreError("InvalidTempo", "BPM must be positive and finite");
            auto& state = candidate(point.position);
            if (!validTempoPositionOffset(point.position.beatOffset, state.timeSignature))
                throw ScoreError("InvalidPosition", "invalid tempo point position");
            state.points.erase(point.position.beatOffset);
            state.points.emplace(point.position.beatOffset, point.bpm);
        }
        for (const auto& [measureId, state] : candidates)
        {
            Statement remove(impl->db, "DELETE FROM tempo_points WHERE measure_id=?");
            remove.text(1, measureId); remove.step();
            for (const auto& [offset, bpm] : state.points)
            {
                Statement q(impl->db, "INSERT INTO tempo_points VALUES(?,?,?)");
                q.text(1, measureId); q.text(2, offset); q.real(3, bpm); q.step();
            }
        }
        Statement update(impl->db, "UPDATE tempo_default SET bpm=? WHERE id=1");
        update.real(1, tempo->defaultBpm); update.step();
    }
    std::vector<ValidationError> errors;
    for (const auto& id : changed)
    {
        auto measure = impl->get(id, validator ? impl->options.maxReadAheadBytes : UINT64_MAX);
        normalizeTempoChanges(measure.data);
        Statement update(impl->db, "UPDATE measures SET data=? WHERE id=?");
        update.blob(1, encode(measure.data)); update.text(2, id); update.step();
        auto result = validateMeasure(measure, impl->capabilities);
        errors.insert(errors.end(), result.begin(), result.end());
        Statement points(impl->db, "SELECT offset FROM tempo_points WHERE measure_id=?");
        points.text(1, id);
        while (points.step())
            if (!validTempoPositionOffset(points.text(0), measure.data.timeSignature))
                errors.push_back({id, std::nullopt, "tempo point outside measure"});
    }
    if (!errors.empty())
    {
        const auto unsupported = validator && std::any_of(errors.begin(), errors.end(), [](const ValidationError& error) {
            return error.failure == ValidationFailure::unsupportedNotation;
        });
        for (auto& error : errors)
            if (const auto location = insertedLocations.find(error.measureId); location != insertedLocations.end())
            {
                error.operationIndex = location->second.first;
                error.measureIndex = location->second.second;
                error.measureId.clear();
            }
        throw ScoreError(unsupported ? "UnsupportedNotation" : "InvalidScore",
                         "batch validation failed", std::move(errors));
    }
    impl->validateCandidate(validator, insertedLocations, std::nullopt, guard.waitingContinuation,
                            waitingAnchor ? std::optional<Key>(impl->key(*waitingAnchor)) : std::nullopt);
    for (const auto& id : changed)
    {
        Statement q(impl->db, "SELECT data FROM measures WHERE id=? AND archive IS NOT NULL AND data IS NOT NULL");
        q.text(1, id);
        if (q.step())
        {
            const auto filename = impl->writeArchive(q.blob(0), pending);
            Statement update(impl->db, "UPDATE measures SET data=NULL,archive=? WHERE id=?");
            update.text(1, filename); update.text(2, id); update.step();
        }
    }
    if (impl->hotBytes() > impl->options.maxHotBytes)
        throw ScoreError("StorageLimitReached", "hot storage capacity reached");
    if (validateOnly)
    {
        BatchResult result{expectedRevision + 1, {}, std::move(deleted), std::nullopt, std::nullopt, std::nullopt,
                           std::nullopt, std::nullopt};
        for (const auto& id : inserted)
            if (const auto location = insertedLocations.find(id); location != insertedLocations.end())
                result.inserted.push_back(impl->get(id, validator ? impl->options.maxReadAheadBytes : UINT64_MAX));
        return result;
    }
    exec(impl->db, "UPDATE metadata SET revision=revision+1 WHERE id=1");
    BatchResult result{expectedRevision + 1, {}, std::move(deleted), std::nullopt, std::nullopt, std::nullopt,
                       std::nullopt, std::nullopt};
    for (const auto& id : inserted)
        if (const auto location = insertedLocations.find(id); location != insertedLocations.end())
        {
            result.inserted.push_back(impl->get(id, validator ? impl->options.maxReadAheadBytes : UINT64_MAX));
            if (!result.firstAppendedPosition &&
                std::holds_alternative<AppendMeasures>(operations[location->second.first]))
                result.firstAppendedPosition = ScorePosition{id, "0/1"};
        }
    if (!result.deletedMeasureIds.empty())
    {
        Statement first(impl->db, "SELECT id FROM measures ORDER BY order_key LIMIT 1");
        if (first.step())
        {
            result.firstPosition = ScorePosition{first.text(0), "0/1"};
            result.firstPositionForStatus = result.firstPosition;
        }
        if (guard.waitingContinuation)
        {
            if (waitingAnchor) result.lastExistingPosition = ScorePosition{*waitingAnchor, "0/1"};
            Statement next(impl->db, waitingAnchor
                ? "SELECT id FROM measures WHERE order_key>? ORDER BY order_key LIMIT 1"
                : "SELECT id FROM measures ORDER BY order_key LIMIT 1");
            if (waitingAnchor) next.integer(1, impl->key(*waitingAnchor));
            if (next.step()) result.waitingNextPosition = ScorePosition{next.text(0), "0/1"};
        }
    }
    transaction.commit();
    pending.committed = true;
    metadataColumnGuard.added = false;
    return result;
}

BatchResult ScoreStream::validateScoreBatch(const std::vector<ScoreOperation>& operations,
                                             std::int64_t expectedRevision,
                                             const EditGuard& guard,
                                             std::optional<std::string> memo,
                                             std::optional<TempoUpdate> tempo,
                                             const CandidateValidator& validator)
{
    return applyScoreBatch(operations, expectedRevision, guard, std::move(memo),
                           std::move(tempo), validator, true);
}
}
