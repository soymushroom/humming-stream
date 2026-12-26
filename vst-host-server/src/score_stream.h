#pragma once

#include "score_types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace humming
{
struct AppendMeasures { std::vector<MeasureData> measures; };
struct InsertMeasuresBefore { std::string beforeMeasureId; std::vector<MeasureData> measures; };
struct ReplaceMeasureRange
{
    std::string firstMeasureId;
    std::size_t measureCount;
    std::vector<MeasureData> replacementMeasures;
};
struct DeleteMeasureRange { std::string firstMeasureId; std::size_t measureCount; };
using ScoreOperation = std::variant<AppendMeasures, InsertMeasuresBefore, ReplaceMeasureRange, DeleteMeasureRange>;

struct ScoreError : std::runtime_error
{
    ScoreError(std::string code, std::string message, std::vector<ValidationError> details = {});
    std::string code;
    std::vector<ValidationError> details;
    std::optional<std::int64_t> revision;
    std::optional<ScorePosition> position;
};

struct BatchResult
{
    std::int64_t revision;
    std::vector<Measure> inserted;
    std::vector<std::string> deletedMeasureIds;
    std::optional<ScorePosition> firstPosition;
    std::optional<ScorePosition> firstPositionForStatus;
    std::optional<ScorePosition> lastExistingPosition;
    std::optional<ScorePosition> waitingNextPosition;
    std::optional<ScorePosition> firstAppendedPosition;
};

struct MeasurePage
{
    std::vector<Measure> measures;
    std::vector<std::int64_t> ordinals;
    std::optional<std::string> nextCursor;
    std::int64_t revision = 0;
    std::int64_t totalCount = 0;
};

struct MemoWindow
{
    std::vector<Measure> measures;
    std::vector<std::int64_t> ordinals;
    std::int64_t revision = 0;
    std::int64_t totalCount = 0;
    std::int64_t startIndex = 1;
    std::optional<std::int64_t> anchorIndex;
};

struct TempoPoint
{
    ScorePosition position;
    double bpm;
};
struct TempoMap
{
    double defaultBpm;
    std::vector<TempoPoint> points;
    std::int64_t revision;
};
struct TempoUpdate
{
    double defaultBpm;
    std::vector<TempoPoint> upsertPoints;
    std::vector<ScorePosition> deletePoints;
};

struct CandidateMeasure
{
    Measure measure;
    std::vector<TempoPoint> tempoPoints;
    std::optional<std::size_t> operationIndex;
    std::optional<std::size_t> measureIndex;
    bool waitingFuture = false;
};
using CandidateNext = std::function<std::optional<CandidateMeasure>(const std::optional<std::string>&)>;
using CandidateValidator = std::function<void(double, const CandidateNext&)>;

struct StorageOptions
{
    std::string archiveDirectory;
    std::uint64_t maxHotBytes = 64ULL * 1024 * 1024;
    std::uint64_t maxArchiveBytes = 1024ULL * 1024 * 1024;
    std::uint64_t maxReadAheadBytes = 8ULL * 1024 * 1024;
    std::size_t maxReadAheadMeasures = 128;
    std::uint64_t minFreeBytes = 64ULL * 1024 * 1024;
};
struct StorageMetrics
{
    std::uint64_t hotBytes;
    std::uint64_t archiveBytes;
    std::uint64_t maxHotBytes;
    std::uint64_t maxArchiveBytes;
    std::uint64_t maxReadAheadBytes;
    std::size_t maxReadAheadMeasures;
    std::uint64_t databaseDiskAvailable;
    std::uint64_t archiveDiskAvailable;
    std::uint64_t minFreeBytes;
};
struct LegacyTempoInfo
{
    double defaultBpm = 120.0;
    std::uint64_t tempoPointCount = 0;
    std::uint64_t measureCount = 0;
    std::int64_t revision = 0;
    bool migrationApplied = false;

    bool requiresMigration() const { return tempoPointCount > 0 || defaultBpm != 120.0; }
};
struct ReadAhead
{
    std::int64_t revision;
    std::vector<Measure> measures;
    double initialBpm;
    std::vector<TempoPoint> tempoPoints;
    std::uint64_t bytes;
};

LegacyTempoInfo inspectLegacyTempoDatabase(const std::string& databasePath);
LegacyTempoInfo migrateLegacyTempoDatabase(const std::string& databasePath,
                                           const std::string& backupPath,
                                           bool explicitlyApproved);

// The playback owner supplies a coherent guard while calling a write. Keys are
// compared inside the same transaction, rather than treating IDs as ordering.
struct EditGuard
{
    std::optional<std::string> currentMeasureId;
    bool playbackActive = false;
    std::optional<std::string> deletionPositionMeasureId;
    bool waitingDeletion = false;
    bool waitingContinuation = false;
    std::optional<std::string> confirmedPositionMeasureId;
    std::optional<std::string> waitingAnchorMeasureId;
};

enum class SkipDirection { previous, next };
struct NavigationResult
{
    std::optional<ScorePosition> position;
    std::int64_t revision;
    bool clamped = false;
};

class ScoreStream
{
public:
    ScoreStream(const std::string& databasePath, NotationCapabilities capabilities,
                StorageOptions options = {});
    ~ScoreStream();
    ScoreStream(const ScoreStream&) = delete;
    ScoreStream& operator=(const ScoreStream&) = delete;

    NotationCapabilities compatibleCapabilities(NotationCapabilities capabilities) const;
    std::int64_t revision();
    Measure getMeasure(const std::string& id);
    MeasurePage listMeasures(const std::optional<std::string>& afterOrderKey, std::size_t limit,
                             const std::optional<std::string>& beforeOrderKey = std::nullopt,
                             const std::optional<std::int64_t>& fromOrdinal = std::nullopt,
                             bool summaryOnly = false);
    MemoWindow listMemoWindow(std::int64_t fromIndex, std::size_t limit,
                              const std::optional<std::string>& aroundMeasureId = std::nullopt,
                              const std::optional<std::string>& dayStart = std::nullopt,
                              const std::optional<std::string>& dayEnd = std::nullopt);
    // Control thread only: these read SQLite and may load an archived measure.
    NavigationResult firstPosition();
    NavigationResult skipPosition(const ScorePosition& current, SkipDirection direction,
                                  std::size_t measureCount);
    // For a measure already validated in a read-ahead snapshot, without loading
    // its archived payload again.
    NavigationResult nextMeasure(const std::string& measureId);
    TempoMap getTempoMap();
    double defaultTempo();
    std::int64_t updateTempoMap(double defaultBpm, const std::vector<TempoPoint>& upsertPoints,
                                const std::vector<ScorePosition>& deletePoints,
                                std::int64_t expectedRevision,
                                const CandidateValidator& validator = {});
    void archiveBefore(const std::string& beforeMeasureId);
    StorageMetrics storageMetrics();
    std::shared_ptr<const ReadAhead> readAhead(const std::string& firstMeasureId, std::size_t count,
                                              std::uint64_t maxBytes = UINT64_MAX);
    void validatePlaybackRange(const ScorePosition& position, std::int64_t expectedRevision,
                               const CandidateValidator& validator);
    BatchResult applyScoreBatch(const std::vector<ScoreOperation>& operations,
                                std::int64_t expectedRevision,
                                const EditGuard& guard = {},
                                std::optional<std::string> memo = std::nullopt,
                                std::optional<TempoUpdate> tempo = std::nullopt,
                                const CandidateValidator& validator = {},
                                bool validateOnly = false);
    BatchResult validateScoreBatch(const std::vector<ScoreOperation>& operations,
                                   std::int64_t expectedRevision,
                                   const EditGuard& guard = {},
                                   std::optional<std::string> memo = std::nullopt,
                                   std::optional<TempoUpdate> tempo = std::nullopt,
                                   const CandidateValidator& validator = {});

private:
    class Impl;
    std::unique_ptr<Impl> impl;
};
}
