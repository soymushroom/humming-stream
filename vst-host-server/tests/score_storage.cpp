#include "score_stream.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace humming;
namespace fs = std::filesystem;

void require(bool condition, const char* message)
{
    if (!condition) { std::cerr << message << '\n'; std::exit(1); }
}
template<typename F>
void expect(const char* code, F action)
{
    try { action(); }
    catch (const ScoreError& e) { require(e.code == code, "unexpected error"); return; }
    require(false, "expected error");
}

int main()
{
    try
    {
    const auto suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto dir = fs::path("score_storage_test_" + suffix);
    require(fs::create_directory(dir), "create isolated test directory");
    const auto db = (dir / "manifest.sqlite").string();
    StorageOptions options;
    options.archiveDirectory = (dir / "archive").string();
    options.maxHotBytes = 256;
    options.maxArchiveBytes = 200;
    options.maxReadAheadMeasures = 2;
    options.maxReadAheadBytes = 4096;
    const NotationCapabilities capabilities{{}, {"C4"}, {"normal"}};
    const MeasureData good{"4/4", {{"0/1", "1/1", "singleNote", "C4", "normal"}}};
    MeasureData changed = good;
    changed.notes[0].duration = "2/1";
    std::string first, second;
    {
        ScoreStream stream(db, capabilities, options);
        const auto batch = stream.applyScoreBatch({AppendMeasures{{good, good}}}, 0);
        first = batch.inserted[0].id; second = batch.inserted[1].id;
        const auto initial = stream.storageMetrics();
        stream.archiveBefore(second);
        const auto archived = stream.storageMetrics();
        require(archived.hotBytes < initial.hotBytes && archived.archiveBytes > 0, "archive moves data");
        require(stream.getMeasure(first).data.notes[0].duration == "1/1", "archive resolves by ID");
        const auto oldFile = fs::directory_iterator(options.archiveDirectory)->path();
        std::ifstream in(oldFile, std::ios::binary);
        const std::string oldContents((std::istreambuf_iterator<char>(in)), {});
        in.close();
        stream.applyScoreBatch({ReplaceMeasureRange{first, 1, {changed}}}, 1);
        require(stream.getMeasure(first).data.notes[0].duration == "2/1", "archived edit visible");
        std::ifstream after(oldFile, std::ios::binary);
        require(std::string((std::istreambuf_iterator<char>(after)), {}) == oldContents, "old segment immutable");
        after.close();
        const auto bytes = stream.storageMetrics().archiveBytes;
        expect("StorageLimitReached", [&] { stream.applyScoreBatch({ReplaceMeasureRange{first, 1, {good}}}, 2); });
        require(stream.revision() == 2 && stream.storageMetrics().archiveBytes == bytes &&
                stream.getMeasure(first).data.notes[0].duration == "2/1", "archive limit rolls back");
        expect("StorageLimitReached", [&] { stream.applyScoreBatch({AppendMeasures{{good, good, good}}}, 2); });
        require(stream.revision() == 2, "hot limit rolls back");
        auto snapshot = stream.readAhead(first, 2);
        require(snapshot->revision == 2 && snapshot->measures.size() == 2 && snapshot->bytes <= options.maxReadAheadBytes,
                "bounded immutable snapshot");
        stream.applyScoreBatch({ReplaceMeasureRange{second, 1, {changed}}}, 2);
        require(snapshot->measures[1].data.notes[0].duration == "1/1", "snapshot remains immutable");
        expect("ReadAheadLimitReached", [&] { stream.readAhead(first, 3); });
    }
    {
        options.maxReadAheadBytes = 16;
        ScoreStream reopened(db, capabilities, options);
        require(reopened.getMeasure(first).data.notes[0].duration == "2/1", "archive survives reopen");
        expect("ReadAheadLimitReached", [&] { reopened.readAhead(first, 1); });
    }
    fs::remove_all(dir);
    }
    catch (const std::exception& e)
    {
        std::cerr << "unexpected exception: " << e.what() << '\n';
        return 1;
    }
}
