#include "score_stream.h"
#include "read_ahead_queue.h"

#include <chrono>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <thread>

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
    std::uint64_t archivedBytes = 0;
    {
        ScoreStream stream(db, capabilities, options);
        const auto batch = stream.applyScoreBatch({AppendMeasures{{good, good}}}, 0);
        first = batch.inserted[0].id; second = batch.inserted[1].id;
        const auto createdAt = batch.inserted[0].createdAt;
        const auto initialUpdatedAt = batch.inserted[0].updatedAt;
        const auto initial = stream.storageMetrics();
        stream.archiveBefore(second);
        const auto archived = stream.storageMetrics();
        require(archived.hotBytes < initial.hotBytes && archived.archiveBytes > 0, "archive moves data");
        require(archived.maxReadAheadMeasures == 2 && archived.maxReadAheadBytes == 4096, "read-ahead limits observable");
        const auto archivedMeasure = stream.getMeasure(first);
        require(archivedMeasure.data.notes[0].duration == "1/1" &&
                archivedMeasure.createdAt == createdAt && archivedMeasure.updatedAt == initialUpdatedAt,
                "archive resolves by ID without changing timestamps");
        const auto oldFile = fs::directory_iterator(options.archiveDirectory)->path();
        std::ifstream in(oldFile, std::ios::binary);
        const std::string oldContents((std::istreambuf_iterator<char>(in)), {});
        in.close();
        stream.applyScoreBatch({ReplaceMeasureRange{first, 1, {changed}}}, 1);
        require(stream.getMeasure(first).data.notes[0].duration == "2/1", "archived edit visible");
        std::ifstream after(oldFile, std::ios::binary);
        require(std::string((std::istreambuf_iterator<char>(after)), {}) == oldContents, "old segment immutable");
        after.close();
        const auto editedMeasure = stream.getMeasure(first);
        require(editedMeasure.createdAt == createdAt && editedMeasure.updatedAt != initialUpdatedAt,
                "archived content updates preserve creation time and update modification time");
        const auto bytes = stream.storageMetrics().archiveBytes;
        archivedBytes = bytes;
        expect("StorageLimitReached", [&] { stream.applyScoreBatch({ReplaceMeasureRange{first, 1, {good}}}, 2); });
        require(stream.revision() == 2 && stream.storageMetrics().archiveBytes == bytes &&
                stream.getMeasure(first).data.notes[0].duration == "2/1", "archive limit rolls back");
        expect("StorageLimitReached", [&] { stream.applyScoreBatch({AppendMeasures{{good, good, good}}}, 2); });
        require(stream.revision() == 2, "hot limit rolls back");
        auto snapshot = stream.readAhead(first, 2);
        require(snapshot->revision == 2 && snapshot->measures.size() == 2 && snapshot->bytes <= options.maxReadAheadBytes,
                "bounded immutable snapshot");
        const auto firstSnapshot = stream.readAhead(first, 1);
        require(stream.readAhead(first, 1, firstSnapshot->bytes)->bytes == firstSnapshot->bytes,
                "per-read byte budget includes archived measures");
        expect("ReadAheadLimitReached", [&] { stream.readAhead(first, 1, firstSnapshot->bytes - 1); });
        const auto successor = stream.nextMeasure(first);
        require(successor.position && successor.position->measureId == second && successor.revision == 2,
                "snapshot successor navigates by revision without reloading archive");
        stream.applyScoreBatch({ReplaceMeasureRange{second, 1, {changed}}}, 2);
        require(snapshot->measures[1].data.notes[0].duration == "1/1", "snapshot remains immutable");
        expect("ReadAheadLimitReached", [&] { stream.readAhead(first, 3); });
        stream.updateTempoMap(90, {{{first, "1/1"}, 110}, {{second, "1/1"}, 100}, {{second, "1/2"}, 105}}, {}, 3);
        const auto tempoSnapshot = stream.readAhead(second, 1);
        require(tempoSnapshot->revision == 4 && tempoSnapshot->initialBpm == 110 &&
                tempoSnapshot->tempoPoints.size() == 2 && tempoSnapshot->tempoPoints[0].bpm == 105 &&
                tempoSnapshot->tempoPoints[1].bpm == 100,
                "snapshot contains preceding effective tempo and ordered local points");
        ReadAheadQueue queue(options.maxReadAheadBytes, options.maxReadAheadMeasures);
        queue.publish(tempoSnapshot);
        require(queue.bytes() == tempoSnapshot->bytes, "queue metrics");
        expect("ReadAheadLimitReached", [&] { queue.publish(tempoSnapshot); });
        require(queue.take() == tempoSnapshot && queue.bytes() == 0 && !queue.take(),
                "single-slot queue returns immutable snapshot and releases capacity");
        queue.publish(tempoSnapshot);
        require(queue.take() == tempoSnapshot, "queue can be replenished");
        std::atomic<bool> ordered{true}, done{false};
        std::thread producer([&] {
            for (int i = 0; i < 1000; ++i)
            {
                auto item = std::make_shared<ReadAhead>(*tempoSnapshot);
                item->revision = i;
                for (;;)
                {
                    try { queue.publish(item); break; }
                    catch (const ScoreError& e)
                    {
                        if (e.code != "ReadAheadLimitReached") { ordered = false; done = true; return; }
                        std::this_thread::yield();
                    }
                }
            }
            done = true;
        });
        for (int i = 0; i < 1000; ++i)
        {
            std::shared_ptr<const ReadAhead> item;
            while (!(item = queue.take()) && !done) std::this_thread::yield();
            if (!item && done) item = queue.take();
            if (!item) { ordered = false; break; }
            if (item->revision != i) ordered = false;
        }
        producer.join();
        require(ordered && queue.bytes() == 0, "SPSC handoff preserves order under contention");
    }
    {
        options.maxReadAheadBytes = 16;
        options.maxHotBytes = 1;
        options.maxArchiveBytes = archivedBytes;
        const auto orphan = fs::path(options.archiveDirectory) / "crash-orphan.seg";
        { std::ofstream out(orphan, std::ios::binary); out << "orphan"; }
        ScoreStream reopened(db, capabilities, options);
        require(reopened.getMeasure(first).data.notes[0].duration == "2/1", "archive survives reopen and lower hot limit");
        require(reopened.storageMetrics().archiveBytes == archivedBytes + 6 && fs::exists(orphan),
                "orphaned segment is counted and retained");
        expect("ReadAheadLimitReached", [&] { reopened.readAhead(first, 1); });
        expect("StorageLimitReached", [&] { reopened.applyScoreBatch({AppendMeasures{{good}}}, 4); });
    }
    {
        StorageOptions batchOptions;
        batchOptions.archiveDirectory = (dir / "batch-archive").string();
        batchOptions.maxArchiveBytes = 100;
        ScoreStream batchStream((dir / "batch.sqlite").string(), capabilities, batchOptions);
        const auto batch = batchStream.applyScoreBatch({AppendMeasures{{good, good, good}}}, 0);
        const auto before = batchStream.storageMetrics().hotBytes;
        expect("StorageLimitReached", [&] { batchStream.archiveBefore(batch.inserted[2].id); });
        require(batchStream.storageMetrics().hotBytes == before && batchStream.storageMetrics().archiveBytes == 0 &&
                batchStream.getMeasure(batch.inserted[0].id).data.notes[0].duration == "1/1",
                "multi-segment archive failure rolls back manifest and files");
    }
    {
        StorageOptions reserve;
        reserve.archiveDirectory = (dir / "reserve-archive").string();
        reserve.minFreeBytes = std::numeric_limits<std::uint64_t>::max();
        ScoreStream reserved((dir / "reserve.sqlite").string(), capabilities, reserve);
        expect("StorageLimitReached", [&] { reserved.applyScoreBatch({AppendMeasures{{good}}}, 0); });
        require(reserved.revision() == 0 && reserved.listMeasures({}, 1).measures.empty(),
                "disk reserve rejects writes without modifying score");
    }
    fs::remove_all(dir);
    {
        StorageOptions loadOptions;
        ScoreStream stream(":memory:", capabilities, loadOptions);
        auto stress = good;
        stress.notes.assign(16, good.notes[0]);
        std::vector<MeasureData> many(4096, stress);
        auto inserted = stream.applyScoreBatch({AppendMeasures{many}}, 0).inserted;
        require(inserted.size() == many.size(), "long score append");
        std::uint64_t largest = 0;
        for (std::size_t i = 0; i + 128 <= inserted.size(); i += 127)
        {
            const auto view = stream.readAhead(inserted[i].id, 128);
            require(view->measures.size() == 128 && view->bytes <= loadOptions.maxReadAheadBytes,
                    "long score keeps snapshots bounded");
            largest = std::max(largest, view->bytes);
        }
        require(largest > 0, "snapshot accounting exercised");
    }
    {
        StorageOptions limits;
        ScoreStream stream(":memory:", capabilities, limits);
        auto dense = good;
        dense.notes.assign(400, good.notes[0]);
        auto inserted = stream.applyScoreBatch({AppendMeasures{std::vector<MeasureData>(128, dense)}}, 0).inserted;
        require(stream.readAhead(inserted[0].id, 32)->bytes <= limits.maxReadAheadBytes, "dense bounded window");
        expect("ReadAheadLimitReached", [&] { stream.readAhead(inserted[0].id, 128); });
    }
    {
        StorageOptions limits;
        limits.maxReadAheadBytes = 1024;
        ScoreStream stream(":memory:", capabilities, limits);
        const auto id = stream.applyScoreBatch({AppendMeasures{{good}}}, 0).inserted[0].id;
        std::vector<TempoPoint> points;
        for (int i = 0; i < 20; ++i) points.push_back({{id, std::to_string(i) + "/20"}, 100});
        stream.updateTempoMap(120, points, {}, 1);
        expect("ReadAheadLimitReached", [&] { stream.readAhead(id, 1); });
    }
    }
    catch (const std::exception& e)
    {
        std::cerr << "unexpected exception: " << e.what() << '\n';
        return 1;
    }
}
