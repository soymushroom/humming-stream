#include "mcp_adapter.h"
#include "mcp_tools_json.h"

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
    return juce::JSON::parse(juce::String::fromUTF8(hummingMcpToolsJson));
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
