#include "score_commands.h"
#include "held_notes.h"

#include <cmath>
#include <algorithm>
#include <limits>
#include <new>
#include <set>

namespace humming
{
namespace
{
using V = juce::var;
using A = juce::Array<V>;

V object() { return V(new juce::DynamicObject()); }
void put(V& v, const char* key, const V& value) { v.getDynamicObject()->setProperty(key, value); }
V text(const std::string& s) { return V(juce::String::fromUTF8(s.c_str(), static_cast<int>(s.size()))); }
V integer(std::int64_t n) { return V(static_cast<juce::int64>(n)); }
V unsignedInteger(std::uint64_t n)
{
    return n > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ? V() : integer(static_cast<std::int64_t>(n));
}
void fields(const V& v, std::initializer_list<const char*> names)
{
    auto* obj = v.getDynamicObject();
    if (!obj) throw ScoreError("InvalidArgument", "expected object");
    std::set<std::string> allowed;
    for (auto n : names) allowed.insert(n);
    for (const auto& property : obj->getProperties())
        if (!allowed.contains(property.name.toString().toStdString()))
            throw ScoreError("InvalidArgument", "unexpected field: " + property.name.toString().toStdString());
}
V property(const V& v, const char* name)
{
    auto* obj = v.getDynamicObject();
    if (!obj || !obj->hasProperty(name)) throw ScoreError("InvalidArgument", std::string("missing field: ") + name);
    return obj->getProperty(name);
}
std::string string(const V& v)
{
    if (!v.isString()) throw ScoreError("InvalidArgument", "expected string");
    return v.toString().toStdString();
}
std::int64_t numberInteger(const V& v)
{
    if (!v.isInt() && !v.isInt64()) throw ScoreError("InvalidArgument", "expected integer");
    return static_cast<juce::int64>(v);
}
double number(const V& v)
{
    if (!v.isInt() && !v.isInt64() && !v.isDouble()) throw ScoreError("InvalidArgument", "expected number");
    const auto value = static_cast<double>(v);
    if (!std::isfinite(value)) throw ScoreError("InvalidArgument", "number must be finite");
    return value;
}
const A& array(const V& v)
{
    const auto* a = v.getArray();
    if (!a) throw ScoreError("InvalidArgument", "expected array");
    if (a->size() > 10000) throw ScoreError("InvalidArgument", "array too large");
    return *a;
}
ScorePosition position(const V& v)
{
    fields(v, {"measureId", "beatOffset"});
    return {string(property(v, "measureId")), string(property(v, "beatOffset"))};
}
V positionJson(const ScorePosition& p)
{
    auto o = object(); put(o, "measureId", text(p.measureId)); put(o, "beatOffset", text(p.beatOffset)); return o;
}
MeasureData measureData(const V& v)
{
    fields(v, {"timeSignature", "notes", "tempoChanges"});
    MeasureData result{string(property(v, "timeSignature")), {}};
    if (v.getDynamicObject()->hasProperty("tempoChanges"))
    {
        std::vector<TempoChange> changes;
        for (const auto& change : array(property(v, "tempoChanges")))
        {
            fields(change, {"beatOffset", "bpm"});
            changes.push_back({string(property(change, "beatOffset")), number(property(change, "bpm"))});
        }
        result.tempoChanges = std::move(changes);
    }
    auto notes = property(v, "notes");
    for (const auto& n : array(notes))
    {
        fields(n, {"beatOffset", "duration", "kind", "notation", "articulation", "connectedBy",
                   "velocity", "shape"});
        const auto kind = string(property(n, "kind"));
        const auto hasArticulation = n.getDynamicObject()->hasProperty("articulation");
        const auto hasConnectedBy = n.getDynamicObject()->hasProperty("connectedBy");
        if (kind == "playKey" && (hasArticulation || hasConnectedBy))
            throw ScoreError("InvalidArgument", "Play Key does not take articulation or connectedBy");
        if (hasConnectedBy && (kind != "singleNote" || hasArticulation))
            throw ScoreError("InvalidArgument", "connectedBy is only valid instead of articulation on single notes");
        auto articulation = kind == "playKey" ? std::string{} :
            kind == "singleNote" && !hasArticulation ? std::string("normal") :
                string(property(n, "articulation"));
        if (hasConnectedBy)
        {
            const auto legacy = legacyConnectedByArticulation(string(property(n, "connectedBy")));
            if (!legacy) throw ScoreError("InvalidArgument", "unsupported connectedBy value");
            articulation = *legacy;
        }
        ScoreNote note{string(property(n, "beatOffset")), string(property(n, "duration")),
            kind, string(property(n, "notation")), std::move(articulation)};
        if (n.getDynamicObject()->hasProperty("shape"))
            note.shape = string(property(n, "shape"));
        if (n.getDynamicObject()->hasProperty("velocity"))
        {
            const auto velocity = number(property(n, "velocity"));
            if (std::trunc(velocity) != velocity || velocity < 1 || velocity > 127)
                throw ScoreError("InvalidArgument", "velocity must be an integer from 1 to 127");
            note.velocity = static_cast<int>(velocity);
        }
        result.notes.push_back(std::move(note));
    }
    return result;
}
std::vector<MeasureData> measures(const V& v)
{
    std::vector<MeasureData> result;
    for (const auto& m : array(v)) result.push_back(measureData(m));
    return result;
}
V noteJson(const ScoreNote& n)
{
    auto item = object();
    put(item, "beatOffset", text(n.beatOffset)); put(item, "duration", text(n.duration));
    put(item, "kind", text(n.kind)); put(item, "notation", text(n.notation));
    if ((n.kind != "singleNote" && n.kind != "playKey") ||
        (n.kind == "singleNote" && n.articulation != "normal") ||
        (n.kind == "playKey" && !n.articulation.empty()))
        put(item, "articulation", text(n.articulation));
    if (n.velocity) put(item, "velocity", integer(*n.velocity));
    if (n.shape) put(item, "shape", text(*n.shape));
    return item;
}
V measureJson(const Measure& m)
{
    auto o = object(); put(o, "id", text(m.id)); put(o, "orderKey", text(m.orderKey));
    put(o, "createdAt", text(m.createdAt)); put(o, "updatedAt", text(m.updatedAt));
    if (m.memo) put(o, "memo", text(*m.memo));
    put(o, "timeSignature", text(m.data.timeSignature));
    A notes;
    for (const auto& n : m.data.notes) notes.add(noteJson(n));
    put(o, "notes", V(notes));
    A changes;
    if (m.data.tempoChanges)
        for (const auto& change : *m.data.tempoChanges)
        {
            auto item = object();
            put(item, "beatOffset", text(change.beatOffset));
            put(item, "bpm", V(change.bpm));
            changes.add(item);
        }
    put(o, "tempoChanges", V(changes));
    return o;
}
V measureSummaryJson(const Measure& m)
{
    auto o = object(); put(o, "id", text(m.id)); put(o, "orderKey", text(m.orderKey));
    put(o, "createdAt", text(m.createdAt)); put(o, "updatedAt", text(m.updatedAt));
    if (m.memo) put(o, "memo", text(*m.memo));
    return o;
}
V errorJson(const ScoreError& e)
{
    auto o = object(); auto error = object(); put(error, "code", text(e.code)); put(error, "message", text(e.what()));
    A details;
    for (const auto& d : e.details)
    {
        auto item = object(); if (!d.measureId.empty()) put(item, "measureId", text(d.measureId));
        if (d.noteIndex) put(item, "noteIndex", integer(static_cast<std::int64_t>(*d.noteIndex)));
        if (d.beatOffset) put(item, "beatOffset", text(*d.beatOffset));
        if (d.operationIndex) put(item, "operationIndex", integer(static_cast<std::int64_t>(*d.operationIndex)));
        if (d.measureIndex) put(item, "measureIndex", integer(static_cast<std::int64_t>(*d.measureIndex)));
        if (d.requiredIntervalSamples) put(item, "requiredIntervalSamples", integer(*d.requiredIntervalSamples));
        if (d.actualIntervalSamples) put(item, "actualIntervalSamples", integer(*d.actualIntervalSamples));
        if (d.sampleRate) put(item, "sampleRate", integer(*d.sampleRate));
        put(item, "reason", text(d.reason));
        put(item, "suggestion", text(d.suggestion.empty() ? validationSuggestion(d) : d.suggestion));
        if (d.conflictingWith)
        {
            auto conflict = object();
            if (!d.conflictingWith->measureId.empty())
                put(conflict, "measureId", text(d.conflictingWith->measureId));
            if (d.conflictingWith->noteIndex)
                put(conflict, "noteIndex", integer(static_cast<std::int64_t>(*d.conflictingWith->noteIndex)));
            if (d.conflictingWith->beatOffset)
                put(conflict, "beatOffset", text(*d.conflictingWith->beatOffset));
            if (d.conflictingWith->operationIndex)
                put(conflict, "operationIndex",
                    integer(static_cast<std::int64_t>(*d.conflictingWith->operationIndex)));
            if (d.conflictingWith->measureIndex)
                put(conflict, "measureIndex",
                    integer(static_cast<std::int64_t>(*d.conflictingWith->measureIndex)));
            put(item, "conflictingWith", V(conflict));
        }
        details.add(item);
    }
    put(error, "details", V(details)); put(o, "error", error); return o;
}
V warningJson(const PlaybackStatus::Warning& warning)
{
    ScoreError error(warning.code, warning.message, warning.details);
    auto value = errorJson(error)["error"];
    put(value, "id", unsignedInteger(warning.id));
    put(value, "revision", integer(warning.revision));
    put(value, "position", positionJson(warning.position));
    return value;
}
std::vector<ScoreOperation> operations(const V& v)
{
    std::vector<ScoreOperation> result;
    for (const auto& o : array(v))
    {
        const auto name = string(property(o, "op"));
        if (name == "appendMeasures")
        {
            fields(o, {"op", "measures"});
            result.push_back(AppendMeasures{measures(property(o, "measures"))});
        }
        else if (name == "insertMeasuresBefore")
        {
            fields(o, {"op", "beforeMeasureId", "measures"});
            result.push_back(InsertMeasuresBefore{string(property(o, "beforeMeasureId")), measures(property(o, "measures"))});
        }
        else if (name == "replaceMeasureRange")
        {
            fields(o, {"op", "firstMeasureId", "measureCount", "replacementMeasures"});
            const auto count = numberInteger(property(o, "measureCount"));
            if (count < 1 || count > 10000) throw ScoreError("InvalidArgument", "invalid measure count");
            result.push_back(ReplaceMeasureRange{string(property(o, "firstMeasureId")), static_cast<std::size_t>(count),
                                                measures(property(o, "replacementMeasures"))});
        }
        else if (name == "deleteMeasureRange")
        {
            fields(o, {"op", "firstMeasureId", "measureCount"});
            const auto count = numberInteger(property(o, "measureCount"));
            if (count < 1 || count > 10000) throw ScoreError("InvalidArgument", "invalid measure count");
            result.push_back(DeleteMeasureRange{string(property(o, "firstMeasureId")), static_cast<std::size_t>(count)});
        }
        else throw ScoreError("InvalidArgument", "unsupported score operation");
    }
    return result;
}
}

ScoreCommands::ScoreCommands(ScoreStream& s, NotationCapabilities c, PlaybackBoundary& p, PluginStateService* state,
                             bool writesAvailable)
    : stream(s), capabilities(s.compatibleCapabilities(std::move(c))), playback(p), pluginState(state),
      scoreWritesAvailable(writesAvailable) {}

juce::var ScoreCommands::execute(const juce::var& command)
{
    bool saveStarted = false;
    try
    {
        const auto type = string(property(command, "type"));
        auto result = object();
        if (type == "saveState" || type == "savePluginState")
        {
            fields(command, {"type"});
            if (!pluginState) throw ScoreError("PluginStateUnavailable", "plugin host is not available");
            saveStarted = true;
            pluginState->save();
        }
        else if (type == "getMeasure")
        {
            fields(command, {"type", "measureId"});
            put(result, "measure", measureJson(stream.getMeasure(string(property(command, "measureId")))));
        }
        else if (type == "getScoreContinuations")
        {
            fields(command, {"type", "measureId"});
            auto held = findHeldNotes(stream, {string(property(command, "measureId")), "0/1"}, 10000);
            A notes;
            for (auto& item : held.notes)
            {
                item.note.beatOffset = "0/1";
                item.note.duration = item.remainingDuration;
                notes.add(noteJson(item.note));
            }
            put(result, "revision", integer(held.revision));
            put(result, "notes", V(notes));
        }
        else if (type == "listMeasures")
        {
            fields(command, {"type", "afterOrderKey", "beforeOrderKey", "fromOrdinal", "summaryOnly", "limit"});
            const auto limit = numberInteger(property(command, "limit"));
            if (limit <= 0 || limit > 1000) throw ScoreError("InvalidArgument", "invalid limit");
            std::optional<std::string> cursor;
            auto* obj = command.getDynamicObject();
            if (obj->hasProperty("afterOrderKey") && !obj->getProperty("afterOrderKey").isVoid())
                cursor = string(obj->getProperty("afterOrderKey"));
            std::optional<std::string> before;
            if (obj->hasProperty("beforeOrderKey") && !obj->getProperty("beforeOrderKey").isVoid())
                before = string(obj->getProperty("beforeOrderKey"));
            std::optional<std::int64_t> fromOrdinal;
            if (obj->hasProperty("fromOrdinal") && !obj->getProperty("fromOrdinal").isVoid())
                fromOrdinal = numberInteger(obj->getProperty("fromOrdinal"));
            bool summaryOnly = false;
            if (obj->hasProperty("summaryOnly"))
            {
                const auto value = obj->getProperty("summaryOnly");
                if (!value.isBool()) throw ScoreError("InvalidArgument", "summaryOnly must be boolean");
                summaryOnly = static_cast<bool>(value);
            }
            auto page = stream.listMeasures(cursor, static_cast<std::size_t>(limit), before, fromOrdinal, summaryOnly);
            A list;
            for (std::size_t i = 0; i < page.measures.size(); ++i)
            {
                auto measure = summaryOnly ? measureSummaryJson(page.measures[i]) : measureJson(page.measures[i]);
                put(measure, "ordinal", integer(page.ordinals[i]));
                list.add(measure);
            }
            put(result, "measures", V(list));
            put(result, "nextCursor", page.nextCursor ? text(*page.nextCursor) : V());
            put(result, "revision", integer(page.revision));
            put(result, "totalCount", integer(page.totalCount));
        }
        else if (type == "listMemoWindow")
        {
            fields(command, {"type", "fromIndex", "aroundMeasureId", "dayStart", "dayEnd", "limit"});
            const auto limit = numberInteger(property(command, "limit"));
            const auto* obj = command.getDynamicObject();
            const auto has = [&](const char* name) { return obj->hasProperty(name); };
            const auto fromIndex = has("fromIndex") ? numberInteger(property(command, "fromIndex")) : 1;
            const auto around = has("aroundMeasureId") ? std::optional<std::string>(string(property(command, "aroundMeasureId"))) : std::nullopt;
            const auto dayStart = has("dayStart") ? std::optional<std::string>(string(property(command, "dayStart"))) : std::nullopt;
            const auto dayEnd = has("dayEnd") ? std::optional<std::string>(string(property(command, "dayEnd"))) : std::nullopt;
            if ((has("fromIndex") && (around || dayStart || dayEnd)) || (around && (dayStart || dayEnd)))
                throw ScoreError("InvalidArgument", "conflicting memo window anchors");
            if (limit < 1 || limit > 1000) throw ScoreError("InvalidArgument", "invalid limit");
            const auto page = stream.listMemoWindow(fromIndex, static_cast<std::size_t>(limit), around, dayStart, dayEnd);
            A list;
            for (std::size_t i = 0; i < page.measures.size(); ++i)
            {
                auto measure = measureSummaryJson(page.measures[i]);
                put(measure, "ordinal", integer(page.ordinals[i]));
                list.add(measure);
            }
            put(result, "measures", V(list));
            put(result, "revision", integer(page.revision));
            put(result, "totalCount", integer(page.totalCount));
            put(result, "startIndex", integer(page.startIndex));
            put(result, "anchorIndex", page.anchorIndex ? integer(*page.anchorIndex) : V());
        }
        else if (type == "validateScoreBatch")
        {
            fields(command, {"type", "operations", "expectedRevision", "memo"});
            auto ops = operations(property(command, "operations"));
            std::optional<std::string> memo;
            auto* obj = command.getDynamicObject();
            if (obj->hasProperty("memo")) memo = string(obj->getProperty("memo"));
            const auto revision = numberInteger(property(command, "expectedRevision"));
            auto lease = playback.acquireEditLease();
            if (!lease) throw ScoreError("PlaybackUnavailable", "playback edit guard unavailable");
            if (stream.revision() != revision) throw ScoreError("RevisionConflict", "stale revision");
            if (!scoreWritesAvailable) throw ScoreError("PlaybackUnavailable", "score validation requires a playback profile");
            auto batch = stream.validateScoreBatch(ops, revision, lease->guard, std::move(memo),
                                                   std::nullopt, candidateValidator);
            put(result, "valid", V(true));
            put(result, "revision", integer(batch.revision));
        }
        else if (type == "applyScoreBatch" || type == "applyScoreTempoBatch")
        {
            if (type == "applyScoreBatch") fields(command, {"type", "operations", "expectedRevision", "memo"});
            else fields(command, {"type", "operations", "expectedRevision", "memo", "tempo"});
            auto ops = operations(property(command, "operations"));
            std::optional<std::string> memo;
            auto* obj = command.getDynamicObject();
            if (obj->hasProperty("memo")) memo = string(obj->getProperty("memo"));
            const auto revision = numberInteger(property(command, "expectedRevision"));
            std::optional<TempoUpdate> tempo;
            if (type == "applyScoreTempoBatch")
            {
                const auto t = property(command, "tempo");
                fields(t, {"defaultBpm", "upsertPoints", "deletePoints"});
                tempo = TempoUpdate{number(property(t, "defaultBpm")), {}, {}};
                for (const auto& p : array(property(t, "upsertPoints")))
                {
                    fields(p, {"position", "bpm"});
                    tempo->upsertPoints.push_back({position(property(p, "position")), number(property(p, "bpm"))});
                }
                for (const auto& p : array(property(t, "deletePoints")))
                    tempo->deletePoints.push_back(position(p));
            }
            auto lease = playback.acquireEditLease();
            if (!lease) throw ScoreError("PlaybackUnavailable", "playback edit guard unavailable");
            if (stream.revision() != revision) throw ScoreError("RevisionConflict", "stale revision");
            if (!scoreWritesAvailable) throw ScoreError("PlaybackUnavailable", "score validation requires a playback profile");
            const bool hasDeletion = std::any_of(ops.begin(), ops.end(), [](const auto& operation) {
                return std::holds_alternative<DeleteMeasureRange>(operation);
            });
            if (hasDeletion && !playback.canDeleteMeasures())
                throw ScoreError("PlaybackConflict", "measure deletion is unavailable in this playback state");
            if (tempo && lease->guard.playbackActive)
            {
                if (tempo->defaultBpm != stream.defaultTempo())
                    throw ScoreError("PlaybackConflict", "cannot change the default tempo during playback");
                const auto next = playback.nextUnrenderedPosition();
                const auto current = stream.getMeasure(next.measureId);
                const auto check = [&](const ScorePosition& target) {
                    const auto measure = stream.getMeasure(target.measureId);
                    int offsetOrder;
                    try { offsetOrder = compareOffsets(target.beatOffset, next.beatOffset); }
                    catch (const std::invalid_argument&) { throw ScoreError("InvalidPosition", "invalid tempo position"); }
                    if (measure.orderKey < current.orderKey ||
                        (measure.orderKey == current.orderKey && offsetOrder < 0))
                        throw ScoreError("PlaybackConflict", "cannot edit a rendered tempo position");
                };
                for (const auto& point : tempo->upsertPoints) check(point.position);
                for (const auto& point : tempo->deletePoints) check(point);
            }
            playback.beforeScoreChange();
            auto batch = stream.applyScoreBatch(ops, revision, lease->guard, std::move(memo), std::move(tempo),
                                                candidateValidator);
            if (hasDeletion)
                playback.scoreMeasuresDeleted(batch.deletedMeasureIds, std::move(batch.firstPosition),
                                              std::move(batch.firstPositionForStatus),
                                              std::move(batch.lastExistingPosition),
                                              std::move(batch.waitingNextPosition));
            playback.scoreChanged();
            if (batch.firstAppendedPosition)
                playback.scoreAppended(std::move(*batch.firstAppendedPosition));
            put(result, "revision", integer(batch.revision));
            A inserted; for (const auto& m : batch.inserted) inserted.add(measureJson(m));
            put(result, "inserted", V(inserted));
            A deleted; for (const auto& id : batch.deletedMeasureIds) deleted.add(text(id));
            put(result, "deletedMeasureIds", V(deleted));
        }
        else if (type == "getTempoMap")
        {
            fields(command, {"type"});
            const auto map = stream.getTempoMap();
            put(result, "defaultBpm", V(map.defaultBpm)); put(result, "revision", integer(map.revision));
            A points;
            for (const auto& p : map.points)
            {
                auto point = object(); put(point, "position", positionJson(p.position)); put(point, "bpm", V(p.bpm));
                points.add(point);
            }
            put(result, "points", V(points));
        }
        else if (type == "updateTempoMap")
        {
            fields(command, {"type", "defaultBpm", "upsertPoints", "deletePoints", "expectedRevision"});
            const auto bpm = number(property(command, "defaultBpm"));
            if (bpm <= 0) throw ScoreError("InvalidTempo", "BPM must be positive and finite");
            std::vector<TempoPoint> upserts;
            auto values = property(command, "upsertPoints");
            for (const auto& p : array(values))
            {
                fields(p, {"position", "bpm"});
                upserts.push_back({position(property(p, "position")), number(property(p, "bpm"))});
                if (upserts.back().bpm <= 0) throw ScoreError("InvalidTempo", "BPM must be positive and finite");
            }
            std::vector<ScorePosition> deletes;
            values = property(command, "deletePoints");
            for (const auto& p : array(values)) deletes.push_back(position(p));
            auto lease = playback.acquireEditLease();
            if (!lease) throw ScoreError("PlaybackUnavailable", "playback edit guard unavailable");
            const auto expected = numberInteger(property(command, "expectedRevision"));
            if (stream.revision() != expected) throw ScoreError("RevisionConflict", "stale revision");
            if (!scoreWritesAvailable) throw ScoreError("PlaybackUnavailable", "score validation requires a playback profile");
            if (lease->guard.playbackActive)
            {
                if (bpm != stream.defaultTempo())
                    throw ScoreError("PlaybackConflict", "cannot change the default tempo during playback");
                const auto next = playback.nextUnrenderedPosition();
                const auto current = stream.getMeasure(next.measureId);
                const auto guard = [&](const ScorePosition& target) {
                    const auto measure = stream.getMeasure(target.measureId);
                    if (!validTempoPositionOffset(target.beatOffset, measure.data.timeSignature))
                        throw ScoreError("InvalidPosition", "invalid tempo position");
                    if (measure.orderKey < current.orderKey ||
                        (measure.orderKey == current.orderKey && compareOffsets(target.beatOffset, next.beatOffset) < 0))
                        throw ScoreError("PlaybackConflict", "cannot edit a rendered tempo position");
                };
                for (const auto& point : upserts) guard(point.position);
                for (const auto& point : deletes) guard(point);
            }
            playback.beforeScoreChange();
            const auto revision = stream.updateTempoMap(bpm, upserts, deletes, expected, candidateValidator);
            playback.scoreChanged();
            put(result, "revision", integer(revision));
        }
        else if (type == "setPlaybackTempo")
        {
            fields(command, {"type", "bpm", "expectedRevision"});
            const auto bpm = number(property(command, "bpm"));
            const auto revision = numberInteger(property(command, "expectedRevision"));
            auto lease = playback.acquireEditLease();
            if (!lease) throw ScoreError("PlaybackUnavailable", "playback edit guard unavailable");
            if (stream.revision() != revision) throw ScoreError("RevisionConflict", "stale revision");
            if (!scoreWritesAvailable) throw ScoreError("PlaybackUnavailable", "score validation requires a playback profile");
            const auto next = playback.nextUnrenderedPosition();
            const auto defaultBpm = stream.defaultTempo();
            playback.beforeScoreChange();
            const auto updated = stream.updateTempoMap(defaultBpm, {{next, bpm}}, {}, revision, candidateValidator);
            playback.scoreChanged();
            put(result, "revision", integer(updated)); put(result, "position", positionJson(next));
        }
        else if (type == "getPlaybackStatus")
        {
            fields(command, {"type"});
            const auto status = [&] {
                auto lease = playback.acquireStatusLease();
                if (!lease) throw ScoreError("PlaybackUnavailable", "playback edit guard unavailable");
                return playback.status();
            }();
            put(result, "state", text(status.state));
            put(result, "position", status.position ? positionJson(*status.position) : V());
            put(result, "revision", integer(stream.revision()));
            A warnings;
            for (const auto& warning : status.warnings) warnings.add(warningJson(warning));
            put(result, "warnings", V(warnings));
            if (status.lastError)
            {
                auto failure = errorJson(*status.lastError)["error"];
                put(failure, "revision", status.lastError->revision ? integer(*status.lastError->revision) : V());
                put(failure, "position", status.lastError->position ? positionJson(*status.lastError->position) : V());
                put(result, "lastError", failure);
            }
            else put(result, "lastError", V());
        }
        else if (type == "startPlayback")
        {
            fields(command, {"type", "position"});
            const auto p = position(property(command, "position"));
            auto lease = playback.acquireEditLease();
            if (!lease) throw ScoreError("PlaybackUnavailable", "playback edit guard unavailable");
            const auto m = stream.getMeasure(p.measureId);
            if (!validPositionOffset(p.beatOffset, m.data.timeSignature)) throw ScoreError("InvalidPosition", "invalid playback position");
            playback.start(p);
        }
        else if (type == "seekPlayback")
        {
            fields(command, {"type", "position"});
            const auto p = position(property(command, "position"));
            auto lease = playback.acquireEditLease();
            if (!lease) throw ScoreError("PlaybackUnavailable", "playback edit guard unavailable");
            const auto m = stream.getMeasure(p.measureId);
            if (!validPositionOffset(p.beatOffset, m.data.timeSignature))
                throw ScoreError("InvalidPosition", "invalid playback position");
            playback.seek(p);
        }
        else if (type == "pausePlayback" || type == "resumePlayback" || type == "stopPlayback")
        {
            fields(command, {"type"});
            if (type == "stopPlayback") playback.requestStop();
            else
            {
                auto lease = playback.acquireEditLease();
                if (!lease) throw ScoreError("PlaybackUnavailable", "playback edit guard unavailable");
                if (type == "pausePlayback") playback.pause();
                else playback.resume();
            }
        }
        else if (type == "skipPlayback")
        {
            fields(command, {"type", "direction", "measureCount"});
            const auto direction = string(property(command, "direction"));
            const auto count = numberInteger(property(command, "measureCount"));
            if ((direction != "previous" && direction != "next") ||
                (count != 1 && count != 4 && count != 8))
                throw ScoreError("InvalidArgument", "invalid skip direction or count");
            auto lease = playback.acquireEditLease();
            if (!lease) throw ScoreError("PlaybackUnavailable", "playback edit guard unavailable");
            playback.skip(direction == "previous" ? SkipDirection::previous : SkipDirection::next,
                          static_cast<std::size_t>(count));
        }
        else if (type == "getNotationCapabilities")
        {
            fields(command, {"type", "chords"});
            A chords, pitches, articulations, shapes, playKeys;
            auto fx = object();
            auto singleNoteArticulationRanges = object();
            std::set<std::string> chordFilter;
            A unknownChords;
            bool hasChordFilter = false;
            if (auto* commandObject = command.getDynamicObject(); commandObject && commandObject->hasProperty("chords"))
            {
                hasChordFilter = true;
                const auto filterValue = commandObject->getProperty("chords");
                const auto* filterArray = filterValue.getArray();
                if (!filterArray) throw ScoreError("InvalidArgument", "chords must be an array");
                std::set<std::string> unknown;
                for (const auto& chordValue : *filterArray)
                {
                    if (!chordValue.isString()) throw ScoreError("InvalidArgument", "chord names must be strings");
                    const auto name = chordValue.toString().toStdString();
                    if (capabilities.chords.contains(name) ||
                        capabilities.chordAllowedShapes.contains(name) ||
                        capabilities.chordAllowedShapeArticulations.contains(name))
                        chordFilter.insert(name);
                    else if (unknown.insert(name).second)
                        unknownChords.add(text(name));
                }
            }
            std::set<std::string> all;
            for (const auto& [name, values] : capabilities.chords)
            {
                bool supported = false;
                for (const auto& value : values) if (knownArticulation(value)) { all.insert(value); supported = true; }
                if (supported && (!hasChordFilter || chordFilter.contains(name))) chords.add(text(name));
            }
            std::optional<std::pair<int, std::string>> lowest, highest;
            if (capabilities.singleNoteArticulations.contains("normal"))
                for (const auto& note : capabilities.singleNotes)
                    if (auto pitch = singleNotePitch(note))
                    {
                        pitches.add(text(note));
                        if (!lowest || *pitch < lowest->first || (*pitch == lowest->first && note.size() < lowest->second.size())) lowest = {*pitch, note};
                        if (!highest || *pitch > highest->first || (*pitch == highest->first && note.size() < highest->second.size())) highest = {*pitch, note};
                    }
            if (lowest)
            {
                all.insert(capabilities.singleNoteArticulations.begin(),
                           capabilities.singleNoteArticulations.end());
                auto range = object(); put(range, "min", text(lowest->second)); put(range, "max", text(highest->second));
                put(result, "singleNoteRange", range);
            }
            else put(result, "singleNoteRange", V());
            for (const auto& [articulation, notations] : capabilities.singleNoteArticulationNotes)
            {
                std::optional<std::pair<int, std::string>> articulationLowest, articulationHighest;
                for (const auto& notation : notations)
                    if (auto pitch = singleNotePitch(notation))
                    {
                        if (!articulationLowest || *pitch < articulationLowest->first ||
                            (*pitch == articulationLowest->first &&
                             notation.size() < articulationLowest->second.size()))
                            articulationLowest = {*pitch, notation};
                        if (!articulationHighest || *pitch > articulationHighest->first ||
                            (*pitch == articulationHighest->first &&
                             notation.size() < articulationHighest->second.size()))
                            articulationHighest = {*pitch, notation};
                    }
                if (articulationLowest && articulationHighest)
                {
                    auto range = object();
                    put(range, "min", text(articulationLowest->second));
                    put(range, "max", text(articulationHighest->second));
                    put(singleNoteArticulationRanges, articulation.c_str(), V(range));
                }
            }
            if (hasChordFilter)
            {
                all.clear();
                for (const auto& name : chordFilter)
                {
                    const auto chord = capabilities.chords.find(name);
                    if (chord != capabilities.chords.end())
                        for (const auto& articulation : chord->second)
                            if (knownArticulation(articulation)) all.insert(articulation);
                    const auto shapeMap = capabilities.chordAllowedShapeArticulations.find(name);
                    if (shapeMap != capabilities.chordAllowedShapeArticulations.end())
                        for (const auto& [shape, names] : shapeMap->second)
                        {
                            shapes.add(text(shape));
                            for (const auto& articulation : names)
                                if (knownArticulation(articulation)) all.insert(articulation);
                        }
                    const auto allowedShapes = capabilities.chordAllowedShapes.find(name);
                    if (allowedShapes != capabilities.chordAllowedShapes.end())
                        for (const auto& shape : allowedShapes->second)
                            if (std::find_if(shapes.begin(), shapes.end(), [&shape](const V& value) {
                                    return value.toString().toStdString() == shape;
                                }) == shapes.end())
                                shapes.add(text(shape));
                    if (shapeMap == capabilities.chordAllowedShapeArticulations.end() &&
                        allowedShapes == capabilities.chordAllowedShapes.end())
                        for (const auto& shape : capabilities.chordShapes)
                            if (std::find_if(shapes.begin(), shapes.end(), [&shape](const V& value) {
                                    return value.toString().toStdString() == shape;
                                }) == shapes.end())
                                shapes.add(text(shape));
                }
            }
            else
            {
                for (const auto& shape : capabilities.chordShapes) shapes.add(text(shape));
            }
            for (const auto& a : all) articulations.add(text(a));
            for (const auto& key : capabilities.playKeys) playKeys.add(text(key));
            for (const auto& [articulation, notations] : capabilities.fx)
            {
                A values;
                for (const auto& notation : notations) values.add(text(notation));
                put(fx, articulation.c_str(), V(values));
            }
            put(result, "chords", V(chords)); put(result, "singleNotes", V(pitches)); put(result, "articulations", V(articulations));
            put(result, "chordShapes", V(shapes));
            put(result, "playKeys", V(playKeys));
            put(result, "fx", V(fx));
            put(result, "singleNoteArticulationRanges", V(singleNoteArticulationRanges));
            if (!capabilities.chordAllowedShapes.empty())
            {
                auto allowedShapes = object();
                auto allowedArticulations = object();
                for (const auto& [chord, names] : capabilities.chordAllowedShapes)
                {
                    if (hasChordFilter && !chordFilter.contains(chord)) continue;
                    A values;
                    for (const auto& name : names) values.add(text(name));
                    put(allowedShapes, chord.c_str(), V(values));
                }
                for (const auto& [chord, names] : capabilities.chords)
                {
                    if (hasChordFilter && !chordFilter.contains(chord)) continue;
                    A values;
                    for (const auto& name : names) values.add(text(name));
                    put(allowedArticulations, chord.c_str(), V(values));
                }
                put(result, "chordAllowedShapes", allowedShapes);
                put(result, "chordAllowedArticulations", allowedArticulations);
            }
            if (!capabilities.chordAllowedShapeArticulations.empty())
            {
                auto matrix = object();
                auto defaults = object();
                for (const auto& [chord, shapesForChord] : capabilities.chordAllowedShapeArticulations)
                {
                    if (hasChordFilter && !chordFilter.contains(chord)) continue;
                    auto shapeMap = object();
                    for (const auto& [shape, names] : shapesForChord)
                    {
                        A values;
                        for (const auto& name : names) values.add(text(name));
                        put(shapeMap, shape.c_str(), V(values));
                    }
                    put(matrix, chord.c_str(), shapeMap);
                }
                for (const auto& [chord, shape] : capabilities.chordDefaultShapes)
                {
                    if (hasChordFilter && !chordFilter.contains(chord)) continue;
                    put(defaults, chord.c_str(), text(shape));
                }
                put(result, "chordAllowedShapeArticulations", matrix);
                put(result, "chordDefaultShapes", defaults);
            }
            if (hasChordFilter) put(result, "unknownChords", V(unknownChords));
        }
        else if (type == "getStorageMetrics")
        {
            fields(command, {"type"});
            const auto metrics = stream.storageMetrics();
            put(result, "hotBytes", unsignedInteger(metrics.hotBytes));
            put(result, "archiveBytes", unsignedInteger(metrics.archiveBytes));
            put(result, "maxHotBytes", unsignedInteger(metrics.maxHotBytes));
            put(result, "maxArchiveBytes", unsignedInteger(metrics.maxArchiveBytes));
            put(result, "maxReadAheadBytes", unsignedInteger(metrics.maxReadAheadBytes));
            put(result, "maxReadAheadMeasures", unsignedInteger(metrics.maxReadAheadMeasures));
            put(result, "databaseDiskAvailable", unsignedInteger(metrics.databaseDiskAvailable));
            put(result, "archiveDiskAvailable", unsignedInteger(metrics.archiveDiskAvailable));
            put(result, "minFreeBytes", unsignedInteger(metrics.minFreeBytes));
        }
        else throw ScoreError("InvalidArgument", "unknown command");
        return result;
    }
    catch (const ScoreError& e) { return errorJson(e); }
    catch (const std::bad_alloc&)
    {
        if (saveStarted) throw;
        return errorJson(ScoreError("InternalError", "command failed"));
    }
    catch (const std::exception&) { return errorJson(ScoreError("InternalError", "command failed")); }
}

juce::var ScoreCommands::executeJson(const std::string& json)
{
    if (json.size() > 1024 * 1024)
        return errorJson(ScoreError("InvalidArgument", "command exceeds 1 MiB"));
    bool quoted = false, escape = false;
    int depth = 0;
    for (char c : json)
    {
        if (quoted)
        {
            if (escape) escape = false;
            else if (c == '\\') escape = true;
            else if (c == '"') quoted = false;
        }
        else if (c == '"') quoted = true;
        else if (c == '{' || c == '[') { if (++depth > 64) return errorJson(ScoreError("InvalidArgument", "JSON nesting too deep")); }
        else if (c == '}' || c == ']') --depth;
    }
    juce::var parsed;
    if (juce::JSON::parse(juce::String::fromUTF8(json.data(), static_cast<int>(json.size())), parsed).failed())
        return errorJson(ScoreError("InvalidArgument", "invalid JSON"));
    return execute(parsed);
}
}
