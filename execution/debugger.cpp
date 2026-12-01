#include "execution/debugger.h"
#include "execution/debugexpression.h"
#include "document/standard.h"

#include <cstring>

#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <map>
#include <limits>
#include <thread>

namespace flow::execution {
namespace {

constexpr auto prefix = "@flowdebug ";

QString key(const QString& document, const QString& block)
{
    return document + QChar(0) + block;
}

struct ActiveBreakpoint {
    BreakpointRule rule;
    std::optional<DebugExpression> condition;
    std::optional<DebugExpression> message;
    QString error;
    QSet<QString> names;
    std::uint64_t visits = 0;
    bool reported = false;
};

ActiveBreakpoint compileBreakpoint(const BreakpointRule& rule)
{
    ActiveBreakpoint result{rule};
    const auto compile = [&](const QString& value, std::optional<DebugExpression>& destination) {
        auto parsed = DebugExpression::parse(value);
        if (parsed) {
            result.names.unite(parsed->names());
            destination = std::move(*parsed);
        } else
            result.error = parsed.error();
    };
    if (!rule.condition.isEmpty())
        compile(rule.condition, result.condition);
    if (rule.logpoint && rule.message.startsWith("$\"") && result.error.isEmpty())
        compile(rule.message, result.message);
    return result;
}

void send(const QJsonObject& event)
{
    const auto line = QJsonDocument(event).toJson(QJsonDocument::Compact);
    std::fflush(stdout);
    std::fputc('\n', stderr);
    std::fputs(prefix, stderr);
    std::fwrite(line.data(), 1, static_cast<std::size_t>(line.size()), stderr);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

struct Preview {
    QString kind;
    QString value;
    bool truncated = false;
};

Preview stringPreview(const char* data, std::uint64_t size, const QString& kind)
{
    constexpr std::uint64_t limit = 4096;
    return {kind, data ? QString::fromUtf8(data, static_cast<qsizetype>(std::min(size, limit))) : QString{}, size > limit};
}

Preview preview(const Program& program, ValueType type, const FlowValue& bits)
{
    if (type.isRecord())
        return {"record", QString::fromStdString(program.records[type.index].name)};
    if (type.isCollection())
        return {"collection", QString::number(bits.bits)};
    if (type.isEnum()) {
        const auto& value = program.enums[type.index];
        const auto found = std::ranges::find(value.values, bits.bits);
        const auto member = found != value.values.end() ? value.name + "." + value.members[found - value.values.begin()] : value.name;
        return {"enum", QString::fromStdString(member)};
    }
    if (type == Type::String)
        return stringPreview(static_cast<const char*>(bits.data), bits.length, "string");
    if (type == Type::Json) {
        if (!bits.data)
            return {"json", QStringLiteral("<invalid>")};
        const FlowValue arguments[3]{bits, {}, {}};
        FlowValue result{};
        flow_standard_call(FLOW_JSON_STRINGIFY, arguments, &result);
        return stringPreview(static_cast<const char*>(result.data), result.length, "json");
    }
    if (type == Type::Boolean)
        return {"boolean", bits.bits ? QStringLiteral("true") : QStringLiteral("false")};
    if (type == Type::Character) {
        const auto character = static_cast<char32_t>(bits.bits);
        return {"character", QString::fromUcs4(&character, 1)};
    }
    if (isFloat(type))
        return {"float", QString::number(std::bit_cast<double>(bits.bits), 'g', type == Type::F32 ? 9 : 17)};
    if (isUnsigned(type))
        return {"unsigned", QString::number(bits.bits)};
    return {"integer", QString::number(std::bit_cast<std::int64_t>(bits.bits))};
}

class Session;
Session* activeSession = nullptr;

class Session {
public:
    Session(const Program& program, const QJsonArray& breakpoints, bool breakOnEntry)
        : program_(program), mode_(Mode::Into)
    {
        if (program.profile)
            timings_.resize(program.functions.size() + 1 + FLOW_BUILTIN_COUNT + 2 * program.sceneFunctions.size());
        pointKeys_.reserve(program.debugPoints.size());
        for (const auto& point : program.debugPoints) {
            auto id = key(QString::fromStdString(point.location.documentId), QString::fromStdString(point.location.blockId));
            if (point.breakable)
                executablePoints_.insert(id);
            pointKeys_.push_back(std::move(id));
        }
        for (const auto& enumeration : program.enums)
            for (const auto& member : enumeration.members) {
                const auto name = QString::fromStdString(enumeration.name + "." + member);
                enumMembers_.insert(name, {"enum", name});
            }
        setBreakpoints(breakpoints);
        if (!breakOnEntry && std::ranges::any_of(breakpoints_, [](const auto& item) { return item.rule.enabled; }))
            mode_ = Mode::Continue;
    }

    std::expected<int, std::string> run(const RuntimeSymbols& runtime, const JitObjectCache* cache)
    {
        activeSession = this;
        std::thread controller([this] { readCommands(); });
        flow_console_set_input([](FlowValue* result, int* eof) {
            activeSession->readLine(result, eof);
        });
        const DebugHooks hooks{
            [](std::uint64_t function) { activeSession->enter(function); },
            [](std::uint64_t point, const FlowValue* values, std::int32_t pending) { activeSession->atPoint(point, values, pending); },
            [] { activeSession->leave(); },
            [](std::int32_t phase) { activeSession->phase(static_cast<ScenePhase>(phase)); },
            [] {
                if (!activeSession->program_.debugPoints.empty())
                    send({{"event", "ready"}});
            }
        };
        if (program_.inspectScenes)
            flow_standard_set_scene_inspection(
                [](int remove, const FlowValue* args) { activeSession->actor(remove, args); },
                [](const FlowValue* value) -> int {
                    return (activeSession->overlays_.load(std::memory_order_relaxed) & overlayBit(valueText(*value))) != 0;
                });
        const auto result = execute(program_, runtime, hooks, cache);
        flow_standard_set_scene_inspection(nullptr, nullptr);
        if (program_.profile)
            sendProfile();
        send({{"event", "finished"}});
        controller.join();
        flow_console_set_input(nullptr);
        activeSession = nullptr;
        return result;
    }

private:
    enum class Mode { Continue, Into, Over, Out };
    using Clock = std::chrono::steady_clock;
    using Time = std::chrono::nanoseconds;
    struct Frame {
        std::uint64_t function;
        std::optional<std::size_t> point;
        const FlowValue* values;
        Clock::time_point started{};
        Time children{};
        int profileNode = -1;
        QJsonArray sceneArguments;
        std::optional<ScenePhase> scenePhase;
        std::uint64_t instance = 0;
        QMap<QString, QJsonObject> actors;
    };
    struct Timing {
        qint64 calls = 0;
        Time total{};
        Time self{};
    };

    struct CallPath {
        int parent;
        std::uint64_t function;
        Timing timing;
    };

    static QString valueText(const FlowValue& value)
    {
        if (!value.data || !value.length)
            return {};
        return QString::fromUtf8(static_cast<const char*>(value.data), static_cast<qsizetype>(std::min(value.length, uint64_t{2048})));
    }

    static unsigned overlayBit(const QString& name)
    {
        return name == "collision" ? 1u : name == "triggers" ? 2u : name == "camera" ? 4u : 0u;
    }

    void actor(bool remove, const FlowValue* args)
    {
        const auto current = std::find_if(frames_.rbegin(), frames_.rend(), [](const Frame& frame) {
            return frame.instance != 0;
        });
        if (current == frames_.rend())
            return;
        const auto id = valueText(args[0]);
        if (id.isEmpty())
            return;
        if (remove) {
            current->actors.remove(id);
        } else if (current->actors.size() < 256 || current->actors.contains(id)) {
            current->actors.insert(id, {{"id", id}, {"definition", valueText(args[1])}, {"values", valueText(args[2])}});
        }
    }

    void phase(ScenePhase phase)
    {
        frames_.back().scenePhase = phase;
        if (program_.inspectScenes)
            inspect(phase != ScenePhase::Update && phase != ScenePhase::Draw);
    }

    void inspect(bool force, bool paused = false)
    {
        if (!program_.inspectScenes)
            return;
        const auto now = Clock::now();
        if (!force && now - lastInspection_ < std::chrono::milliseconds(125))
            return;
        lastInspection_ = now;
        QJsonArray scenes;
        for (const auto& frame : frames_) {
            if (!frame.instance)
                continue;
            const auto& function = program_.functions[frame.function];
            QJsonArray actors;
            for (const auto& value : frame.actors)
                actors.append(value);
            scenes.append(QJsonObject{{"name", QString::fromStdString(function.scene)},
                {"document", QString::fromStdString(function.location.documentId)},
                {"block", QString::fromStdString(function.location.blockId)},
                {"instance", QString::number(frame.instance)},
                {"phase", QString::fromUtf8(scenePhaseName(frame.scenePhase.value_or(ScenePhase::Enter)))},
                {"actors", actors}});
        }
        send({{"event", "sceneInspection"}, {"scenes", scenes}, {"paused", paused}});
    }

    void enter(std::uint64_t function)
    {
        Frame frame{function, {}, nullptr};
        if (program_.inspectScenes && function < program_.functions.size() && !program_.functions[function].scene.empty())
            frame.instance = ++nextInstance_;
        if (program_.profile) {
            const int parent = frames_.empty() ? -1 : frames_.back().profileNode;
            if (frames_.size() < 128 && (frames_.empty() || parent >= 0)) {
                const auto key = std::pair{parent, function};
                const auto found = pathIndex_.find(key);
                if (found != pathIndex_.end()) {
                    frame.profileNode = found->second;
                } else if (callPaths_.size() < 24000) {
                    frame.profileNode = static_cast<int>(callPaths_.size());
                    pathIndex_.emplace(key, frame.profileNode);
                    callPaths_.push_back({parent, function, {}});
                }
            }
            profileTruncated_ |= frame.profileNode < 0;
            frame.started = Clock::now();
        }
        frames_.push_back(frame);
    }

    void leave()
    {
        if (!timings_.empty()) {
            const auto& frame = frames_.back();
            const auto elapsed = std::chrono::duration_cast<Time>(Clock::now() - frame.started);
            const auto record = [&](Timing& timing) {
                ++timing.calls;
                timing.total += elapsed;
                timing.self += elapsed - frame.children;
            };
            record(timings_[frame.function]);
            if (frame.profileNode >= 0)
                record(callPaths_[frame.profileNode].timing);
            if (frames_.size() > 1)
                frames_[frames_.size() - 2].children += elapsed;
        }
        const bool scene = frames_.back().instance != 0;
        frames_.pop_back();
        if (scene)
            inspect(true);
    }

    std::size_t phaseTimingBase() const
    {
        return program_.functions.size() + 1 + FLOW_BUILTIN_COUNT;
    }

    const Function& phaseFunction(std::size_t timing) const
    {
        return program_.functions[program_.sceneFunctions[(timing - phaseTimingBase()) / 2]];
    }

    QString frameName(std::size_t function) const
    {
        if (function < program_.functions.size())
            return QString::fromStdString(program_.functions[function].name);
        if (function == program_.functions.size())
            return program_.testName.empty() ? QStringLiteral("On Application Start") : QString::fromStdString(program_.testName);
        if (function >= phaseTimingBase()) {
            const auto phase = (function - phaseTimingBase()) % 2 == 0 ? ScenePhase::Update : ScenePhase::Draw;
            return QString::fromStdString(phaseFunction(function).name) + " · " + QString::fromUtf8(scenePhaseName(phase));
        }
        const auto id = static_cast<FlowBuiltin>(function - program_.functions.size() - 1);
        const auto builtin = std::ranges::find(builtins, id, &Builtin::id);
        return builtin == std::end(builtins) ? QStringLiteral("Runtime") : QString::fromUtf8(builtin->name);
    }

    QJsonObject profileTiming(std::size_t function, const Timing& timing) const
    {
        QJsonObject row{{"name", frameName(function)}, {"calls", timing.calls},
            {"total", qint64(timing.total.count())}, {"self", qint64(timing.self.count())}};
        if (function <= program_.functions.size()) {
            const auto& location = function == program_.functions.size() ? program_.entryLocation :
                program_.functions[function].location;
            row["document"] = QString::fromStdString(location.documentId);
            row["block"] = QString::fromStdString(location.blockId);
        } else if (function >= phaseTimingBase()) {
            const auto& scene = phaseFunction(function);
            const auto& source = (function - phaseTimingBase()) % 2 == 0 ? scene.sceneUpdate : scene.sceneDraw;
            row["document"] = QString::fromStdString(source.documentId);
            row["block"] = QString::fromStdString(source.blockId);
        }
        return row;
    }

    void sendProfile() const
    {
        QJsonArray rows;
        QJsonArray paths;
        for (std::size_t i = 0; i < timings_.size(); ++i)
            if (timings_[i].calls)
                rows.push_back(profileTiming(i, timings_[i]));
        for (const auto& path : callPaths_) {
            auto row = profileTiming(path.function, path.timing);
            row["parent"] = path.parent;
            paths.push_back(row);
        }
        send({{"event", "profile"}, {"rows", rows}, {"paths", paths},
            {"duration", qint64(timings_[program_.functions.size()].total.count())}, {"truncated", profileTruncated_}});
    }

    void readLine(FlowValue* value, int* eof)
    {
        std::unique_lock lock(mutex_);
        if (!consoleEof_ && !disconnected_) {
            waitingForInput_ = true;
            send({{"event", "input"}});
            changed_.wait(lock, [this] { return !waitingForInput_ || disconnected_; });
        }
        *eof = consoleEof_ || disconnected_ ? 1 : 0;
        if (*eof) {
            *value = FlowValue{0, "", 0};
        } else {
            auto* data = flow_allocate(static_cast<std::uint64_t>(inputLine_.size()) + 1);
            std::memcpy(data, inputLine_.constData(), static_cast<std::size_t>(inputLine_.size()));
            *value = FlowValue{0, data, static_cast<std::uint64_t>(inputLine_.size())};
            inputLine_.clear();
        }
    }

    void readCommands()
    {
        std::string line;
        while (std::getline(std::cin, line)) {
            const auto message = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
            const auto command = message["command"].toString();
            const std::lock_guard lock(mutex_);
            if (waitingForInput_ && (command == "input" || command == "inputEof")) {
                consoleEof_ = command == "inputEof";
                inputLine_ = message["text"].toString().toUtf8();
                waitingForInput_ = false;
                changed_.notify_one();
            } else if (command == "sceneOverlay") {
                const auto bit = overlayBit(message["name"].toString());
                if (message["visible"].toBool())
                    overlays_.fetch_or(bit, std::memory_order_relaxed);
                else
                    overlays_.fetch_and(~bit, std::memory_order_relaxed);
            } else if (command == "breakpoints") {
                setBreakpoints(message["points"].toArray());
            } else if (command == "pause") {
                if (!paused_)
                    requestPause_ = true;
            } else if (paused_) {
                if (command == "continue") mode_ = Mode::Continue;
                else if (command == "into") mode_ = Mode::Into;
                else if (command == "over") mode_ = Mode::Over;
                else if (command == "out") mode_ = Mode::Out;
                else continue;
                targetDepth_ = frames_.size();
                paused_ = false;
                changed_.notify_one();
            }
        }
        const std::lock_guard lock(mutex_);
        disconnected_ = true;
        changed_.notify_one();
    }

    void setBreakpoints(const QJsonArray& points)
    {
        QHash<QString, ActiveBreakpoint> updated;
        for (const auto& item : points) {
            const auto place = item.toObject();
            const auto id = key(place["document"].toString(), place["block"].toString());
            if (!executablePoints_.contains(id) || updated.contains(id))
                continue;
            const auto rule = decodeBreakpoint(place);
            const auto old = breakpoints_.constFind(id);
            updated.insert(id, old != breakpoints_.cend() && old->rule == rule ? *old : compileBreakpoint(rule));
        }
        breakpoints_ = std::move(updated);
    }

    bool hitBreakpoint(std::size_t index, const FlowValue* values)
    {
        if (!program_.debugPoints[index].breakable)
            return false;
        auto found = breakpoints_.find(pointKeys_[index]);
        if (found == breakpoints_.end() || !found->rule.enabled)
            return false;
        auto& breakpoint = found.value();
        const auto& point = program_.debugPoints[index];
        const auto notify = [&](const char* event, const QString& message) {
            send({{"event", event}, {"document", QString::fromStdString(point.location.documentId)},
                {"block", QString::fromStdString(point.location.blockId)}, {"message", message}});
        };
        const auto report = [&](const QString& message) {
            if (!breakpoint.reported) {
                breakpoint.reported = true;
                notify("breakpointError", message);
            }
        };
        if (!breakpoint.error.isEmpty()) {
            report(breakpoint.error);
            return false;
        }
        const int hits = breakpoint.rule.hits;
        if (hits) {
            if (breakpoint.visits >= static_cast<std::uint64_t>(hits))
                return false;
            ++breakpoint.visits;
            if (breakpoint.visits != static_cast<std::uint64_t>(hits))
                return false;
            // An exact match stays exhausted for the rest of this session.
            breakpoint.visits = breakpoint.rule.every ? 0 : static_cast<std::uint64_t>(hits);
        }
        QHash<QString, WatchValue> bindings;
        if (!breakpoint.names.isEmpty()) {
            for (const auto& name : breakpoint.names)
                if (const auto member = enumMembers_.constFind(name); member != enumMembers_.cend())
                    bindings.insert(name, *member);
            for (std::size_t i = 0; i < point.bindings.size(); ++i) {
                const auto& binding = point.bindings[i];
                const auto name = QString::fromStdString(binding.name);
                if (!breakpoint.names.contains(name))
                    continue;
                if (!binding.guards.empty() && values[i].length == std::numeric_limits<std::uint64_t>::max()) {
                    setWatchBinding(bindings, name, {"unavailable", QStringLiteral("<absent>")});
                    continue;
                }
                const auto value = preview(program_, binding.address.type, values[i]);
                setWatchBinding(bindings, name, {value.kind, value.value, value.truncated});
            }
        }
        if (breakpoint.condition) {
            const auto result = breakpoint.condition->evaluate(bindings);
            if (!result || result->kind != "boolean") {
                report(result ? QStringLiteral("The condition must produce a Boolean.") : result.error());
                return false;
            }
            if (result->text != "true")
                return false;
        }
        if (!breakpoint.rule.logpoint)
            return true;
        if (breakpoint.message) {
            const auto result = breakpoint.message->evaluate(bindings);
            if (!result) {
                report(result.error());
                return false;
            }
            notify("logpoint", result->text);
        } else {
            notify("logpoint", breakpoint.rule.message);
        }
        return false;
    }

    void atPoint(std::size_t point, const FlowValue* values, std::int32_t pending)
    {
        std::unique_lock lock(mutex_);
        if (disconnected_)
            std::exit(EXIT_FAILURE);
        auto& frame = frames_.back();
        if (!frame.point && frame.function < program_.functions.size()) {
            const auto& parameters = program_.functions[frame.function].sceneParameters;
            if (!parameters.empty()) {
                const auto& bindings = program_.debugPoints[point].bindings;
                for (const auto& name : parameters)
                    for (std::size_t i = 0; i < bindings.size(); ++i)
                        if (bindings[i].name == name && !bindings[i].address.variable.global) {
                            frame.sceneArguments.push_back(variable(bindings[i], values[i]));
                            break;
                        }
            }
        }
        frame.point = point;
        frame.values = values;
        const bool breakpoint = hitBreakpoint(point, values);
        const bool step = mode_ == Mode::Into || (mode_ == Mode::Over && frames_.size() <= targetDepth_) ||
            (mode_ == Mode::Out && frames_.size() < targetDepth_);
        if (!breakpoint && !step && !requestPause_)
            return;
        const auto reason = breakpoint ? "breakpoint" : requestPause_ ? "pause" : "step";
        requestPause_ = false;
        paused_ = true;
        QJsonArray stack;
        bool activeSceneFound = false;
        for (auto entry = frames_.rbegin(); entry != frames_.rend(); ++entry) {
            stack.push_back(snapshot(*entry, pending, activeSceneFound));
            activeSceneFound |= entry->scenePhase.has_value();
        }
        inspect(true, true);
        send({{"event", "paused"}, {"reason", reason}, {"frames", stack}});
        changed_.wait(lock, [this] { return !paused_ || disconnected_; });
        if (disconnected_)
            std::exit(EXIT_FAILURE);
    }

    QJsonObject variable(const DebugBinding& binding, const FlowValue& raw) const
    {
        const auto value = !binding.guards.empty() && raw.length == std::numeric_limits<std::uint64_t>::max() ?
            Preview{"unavailable", QStringLiteral("<absent>")} : preview(program_, binding.address.type, raw);
        return {{"name", QString::fromStdString(binding.name)}, {"type", QString::fromStdString(binding.typeName)},
            {"global", binding.address.variable.global}, {"kind", value.kind}, {"value", value.value},
            {"truncated", value.truncated}};
    }

    QJsonObject snapshot(const Frame& frame, std::int32_t pending, bool suspended) const
    {
        QJsonObject result{{"name", frameName(frame.function)}};
        if (frame.function < program_.functions.size()) {
            const auto& scene = program_.functions[frame.function].scene;
            if (!scene.empty()) {
                result["scene"] = QString::fromStdString(scene);
                result["scenePhase"] = QString::fromUtf8(scenePhaseName(frame.scenePhase.value_or(ScenePhase::Enter)));
                result["sceneArguments"] = frame.sceneArguments;
                result["sceneSuspended"] = suspended;
                if (!suspended && pending == stopSceneStack)
                    result["sceneStopping"] = true;
                else if (!suspended && pending == popScene)
                    result["scenePopping"] = true;
                else if (!suspended && pending >= 0) {
                    const auto sceneIndex = pending % pushSceneOffset;
                    result["pendingScene"] = QString::fromStdString(program_.functions[program_.sceneFunctions[sceneIndex]].scene);
                    result["scenePushing"] = pending >= pushSceneOffset;
                }
            }
        }
        if (!frame.point)
            return result;
        const auto& point = program_.debugPoints[*frame.point];
        result["document"] = QString::fromStdString(point.location.documentId);
        result["block"] = QString::fromStdString(point.location.blockId);
        if (!point.detail.empty())
            result["detail"] = QString::fromStdString(point.detail);
        QJsonArray variables;
        for (std::size_t i = 0; i < point.bindings.size(); ++i)
            variables.push_back(variable(point.bindings[i], frame.values[i]));
        result["variables"] = variables;
        return result;
    }

    const Program& program_;
    std::vector<Frame> frames_;
    std::uint64_t nextInstance_ = 0;
    std::atomic_uint overlays_{0};
    Clock::time_point lastInspection_{};
    std::vector<Timing> timings_;
    std::vector<CallPath> callPaths_;
    std::map<std::pair<int, std::uint64_t>, int> pathIndex_;
    bool profileTruncated_ = false;
    std::mutex mutex_;
    std::condition_variable changed_;
    QSet<QString> executablePoints_;
    QHash<QString, ActiveBreakpoint> breakpoints_;
    QHash<QString, WatchValue> enumMembers_;
    std::vector<QString> pointKeys_;
    Mode mode_;
    std::size_t targetDepth_ = 0;
    bool paused_ = false;
    bool requestPause_ = false;
    bool disconnected_ = false;
    bool waitingForInput_ = false;
    bool consoleEof_ = false;
    QByteArray inputLine_;
};

} // namespace

std::expected<int, std::string> interactive(const Program& program, const RuntimeSymbols& runtime,
    const QJsonArray& breakpoints, bool breakOnEntry, const JitObjectCache* cache)
{
    return Session(program, breakpoints, breakOnEntry).run(runtime, cache);
}

} // namespace flow::execution
