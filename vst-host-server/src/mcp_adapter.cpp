#include "mcp_adapter.h"

namespace humming
{
namespace
{
using V = juce::var;
using A = juce::Array<V>;
V object() { return V(new juce::DynamicObject()); }
void put(V& v, const char* name, const V& value) { v.getDynamicObject()->setProperty(name, value); }
std::string json(const V& value) { return juce::JSON::toString(value, true).toStdString(); }
V response(const V& id, const V& result)
{
    auto out = object(); put(out, "jsonrpc", V("2.0")); put(out, "id", id); put(out, "result", result); return out;
}
V error(const V& id, int code, const char* message)
{
    auto out = object(), e = object(); put(out, "jsonrpc", V("2.0")); put(out, "id", id);
    put(e, "code", V(code)); put(e, "message", V(message)); put(out, "error", e); return out;
}
V tools()
{
    // Runtime validation is shared with the WebSocket adapter.
    static const char* spec = R"json([
      {"name":"getPlaybackStatus","description":"Get playback state, position and revision","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},
      {"name":"getMeasure","description":"Get a measure by its stable ID","inputSchema":{"type":"object","properties":{"measureId":{"type":"string"}},"required":["measureId"],"additionalProperties":false}},
      {"name":"listMeasures","description":"List measures after an order key","inputSchema":{"type":"object","properties":{"afterOrderKey":{"type":["string","null"]},"limit":{"type":"integer","minimum":1,"maximum":1000}},"required":["limit"],"additionalProperties":false}},
      {"name":"getTempoMap","description":"Get the tempo map and stream revision","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},
      {"name":"getNotationCapabilities","description":"Get supported notation and articulations","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},
      {"name":"getStorageMetrics","description":"Get storage use and capacity limits","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},
      {"name":"savePluginState","description":"Save the current plugin state","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},
      {"name":"applyScoreBatch","description":"Atomically apply ordered measure operations","inputSchema":{"type":"object","properties":{"expectedRevision":{"type":"integer","minimum":0},"operations":{"type":"array","items":{"type":"object"}}},"required":["expectedRevision","operations"],"additionalProperties":false}},
      {"name":"updateTempoMap","description":"Update default tempo and tempo points","inputSchema":{"type":"object","properties":{"defaultBpm":{"type":"number","exclusiveMinimum":0},"upsertPoints":{"type":"array","items":{"type":"object"}},"deletePoints":{"type":"array","items":{"type":"object"}},"expectedRevision":{"type":"integer","minimum":0}},"required":["defaultBpm","upsertPoints","deletePoints","expectedRevision"],"additionalProperties":false}},
      {"name":"startPlayback","description":"Start playback at a score position","inputSchema":{"type":"object","properties":{"position":{"type":"object","properties":{"measureId":{"type":"string"},"beatOffset":{"type":"string"}},"required":["measureId","beatOffset"],"additionalProperties":false}},"required":["position"],"additionalProperties":false}},
      {"name":"pausePlayback","description":"Pause playback","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},
      {"name":"resumePlayback","description":"Resume paused playback","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},
      {"name":"stopPlayback","description":"Stop playback","inputSchema":{"type":"object","properties":{},"additionalProperties":false}},
      {"name":"skipPlayback","description":"Skip one, four or eight measures","inputSchema":{"type":"object","properties":{"direction":{"enum":["previous","next"]},"measureCount":{"enum":[1,4,8]}},"required":["direction","measureCount"],"additionalProperties":false}},
      {"name":"setPlaybackTempo","description":"Set tempo at the next unrendered position","inputSchema":{"type":"object","properties":{"bpm":{"type":"number","exclusiveMinimum":0},"expectedRevision":{"type":"integer","minimum":0}},"required":["bpm","expectedRevision"],"additionalProperties":false}}
    ])json";
    auto result = juce::JSON::parse(spec);
    const auto batchSchema = juce::JSON::parse(R"json({
      "type":"object","additionalProperties":false,
      "properties":{
        "expectedRevision":{"type":"integer","minimum":0},
        "operations":{"type":"array","minItems":1,"items":{"oneOf":[
          {"type":"object","additionalProperties":false,"properties":{"op":{"const":"appendMeasures"},"measures":{"type":"array","minItems":1,"items":{"$ref":"#/$defs/measure"}}},"required":["op","measures"]},
          {"type":"object","additionalProperties":false,"properties":{"op":{"const":"insertMeasuresBefore"},"beforeMeasureId":{"type":"string"},"measures":{"type":"array","minItems":1,"items":{"$ref":"#/$defs/measure"}}},"required":["op","beforeMeasureId","measures"]},
          {"type":"object","additionalProperties":false,"properties":{"op":{"const":"replaceMeasureRange"},"firstMeasureId":{"type":"string"},"measureCount":{"type":"integer","minimum":1},"replacementMeasures":{"type":"array","items":{"$ref":"#/$defs/measure"}}},"required":["op","firstMeasureId","measureCount","replacementMeasures"]}
        ]}}
      },
      "required":["expectedRevision","operations"],
      "$defs":{"measure":{"type":"object","additionalProperties":false,"properties":{
        "timeSignature":{"type":"string","description":"Positive numerator/denominator"},
        "notes":{"type":"array","items":{"type":"object","additionalProperties":false,"properties":{
          "beatOffset":{"type":"string","description":"Quarter-note offset as numerator/denominator"},
          "duration":{"type":"string","description":"Positive quarter-note duration as numerator/denominator"},
          "kind":{"enum":["chord","singleNote"]},"notation":{"type":"string"},"articulation":{"type":"string"}
        },"required":["beatOffset","duration","kind","notation","articulation"]}}
      },"required":["timeSignature","notes"]}}
    })json");
    const auto tempoSchema = juce::JSON::parse(R"json({
      "type":"object","additionalProperties":false,
      "properties":{"defaultBpm":{"type":"number","exclusiveMinimum":0},"expectedRevision":{"type":"integer","minimum":0},
        "upsertPoints":{"type":"array","items":{"type":"object","additionalProperties":false,"properties":{
          "position":{"$ref":"#/$defs/position"},"bpm":{"type":"number","exclusiveMinimum":0}},"required":["position","bpm"]}},
        "deletePoints":{"type":"array","items":{"$ref":"#/$defs/position"}}},
      "required":["defaultBpm","expectedRevision","upsertPoints","deletePoints"],
      "$defs":{"position":{"type":"object","additionalProperties":false,"properties":{"measureId":{"type":"string"},"beatOffset":{"type":"string"}},"required":["measureId","beatOffset"]}}
    })json");
    for (auto& tool : *result.getArray())
    {
        if (tool["name"] == "applyScoreBatch") tool.getDynamicObject()->setProperty("inputSchema", batchSchema);
        if (tool["name"] == "updateTempoMap") tool.getDynamicObject()->setProperty("inputSchema", tempoSchema);
    }
    return result;
}
bool safeJsonSize(const std::string& line)
{
    if (line.size() > 1024 * 1024) return false;
    bool quoted = false, escaped = false;
    int depth = 0;
    for (char c : line)
    {
        if (quoted)
        {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
        }
        else if (c == '"') quoted = true;
        else if (c == '{' || c == '[') { if (++depth > 64) return false; }
        else if (c == '}' || c == ']') --depth;
    }
    return true;
}
}

McpAdapter::McpAdapter(ScoreCommands& c) : commands(c) {}

std::optional<std::string> McpAdapter::handleLine(const std::string& line)
{
    V request;
    if (!safeJsonSize(line) || juce::JSON::parse(juce::String::fromUTF8(line.data(), static_cast<int>(line.size())), request).failed())
        return json(error(V(), -32700, "Parse error"));
    auto* obj = request.getDynamicObject();
    if (!obj || request["jsonrpc"] != "2.0" || !request["method"].isString())
        return json(error(V(), -32600, "Invalid Request"));
    const bool hasId = obj->hasProperty("id");
    const V id = hasId ? obj->getProperty("id") : V();
    if (hasId && !(id.isInt() || id.isInt64() || id.isString() || id.isVoid()))
        return json(error(V(), -32600, "Invalid Request"));
    const auto method = request["method"].toString();
    if (!hasId) return std::nullopt;
    if (method == "initialize")
    {
        auto result = object(), caps = object(), toolCaps = object(), server = object();
        put(result, "protocolVersion", V("2024-11-05"));
        put(caps, "tools", toolCaps); put(result, "capabilities", caps);
        put(server, "name", V("humming-stream")); put(server, "version", V("0.1.0"));
        put(result, "serverInfo", server);
        return json(response(id, result));
    }
    if (method == "ping") return json(response(id, object()));
    if (method == "tools/list")
    {
        auto result = object(); put(result, "tools", tools()); return json(response(id, result));
    }
    if (method == "tools/call")
    {
        const auto params = request["params"];
        if (!params.getDynamicObject() || !params["name"].isString())
            return json(error(id, -32602, "Invalid params"));
        auto arguments = params.getDynamicObject()->hasProperty("arguments") ? params["arguments"].clone() : object();
        if (!arguments.getDynamicObject()) return json(error(id, -32602, "Invalid params"));
        if (arguments.getDynamicObject()->hasProperty("type"))
            return json(error(id, -32602, "Unexpected type argument"));
        arguments.getDynamicObject()->setProperty("type", params["name"]);
        const auto result = commands.execute(arguments);
        auto item = object(), wrapper = object();
        put(item, "type", V("text")); put(item, "text", V(juce::String::fromUTF8(json(result).c_str())));
        A contents; contents.add(item);
        put(wrapper, "content", V(contents));
        if (result.getDynamicObject() && result.getDynamicObject()->hasProperty("error")) put(wrapper, "isError", V(true));
        return json(response(id, wrapper));
    }
    return json(error(id, -32601, "Method not found"));
}
}
