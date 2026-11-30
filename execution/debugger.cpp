#include "execution/debugger.h"

#include <cstring>

#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>

namespace flow::execution {
namespace {

constexpr auto prefix = "@flowdebug ";

QString key(const QString& document, const QString& block)
{
    return document + QChar(0) + block;
}

QSet<QString> breakpointKeys(const QJsonArray& points)
{
    QSet<QString> result;
    for (const auto& point : points) {
        const auto place = point.toObject();
        result.insert(key(place["document"].toString(), place["block"].toString()));
    }
    return result;
}

void send(const QJsonObject& event)
{
    const auto line = QJsonDocument(event).toJson(QJsonDocument::Compact);
    std::fflush(stdout);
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
        const auto member = bits.bits < value.members.size() ? value.name + "." + value.members[bits.bits] : value.name;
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
    Session(const Program& program, const QJsonArray& breakpoints)
        : program_(program), breakpoints_(breakpointKeys(breakpoints)), mode_(Mode::Into)
    {
        if (program.profile)
            timings_.resize(program.functions.size() + 1);
        pointKeys_.reserve(program.debugPoints.size());
        QSet<QString> executable;
        for (const auto& point : program.debugPoints) {
            auto id = key(QString::fromStdString(point.location.documentId), QString::fromStdString(point.location.blockId));
            executable.insert(id);
            pointKeys_.push_back(std::move(id));
        }
        breakpoints_.intersect(executable);
        if (!breakpoints_.isEmpty())
            mode_ = Mode::Continue;
    }

    std::expected<int, std::string> run(const RuntimeSymbols& runtime)
    {
        activeSession = this;
        std::thread controller([this] { readCommands(); });
        flow_console_set_input([](FlowValue* result, int* eof) {
            activeSession->readLine(result, eof);
        });
        const DebugHooks hooks{
            [](std::uint64_t function) { activeSession->enter(function); },
            [](std::uint64_t point, const FlowValue* values) { activeSession->atPoint(point, values); },
            [] { activeSession->leave(); }
        };
        const auto result = execute(program_, runtime, hooks);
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
    };
    struct Timing {
        qint64 calls = 0;
        Time total{};
        Time self{};
    };

    void enter(std::uint64_t function)
    {
        frames_.push_back({function, {}, nullptr, program_.profile ? Clock::now() : Clock::time_point{}});
    }

    void leave()
    {
        if (!timings_.empty()) {
            const auto& frame = frames_.back();
            const auto elapsed = std::chrono::duration_cast<Time>(Clock::now() - frame.started);
            auto& timing = timings_[frame.function];
            ++timing.calls;
            timing.total += elapsed;
            timing.self += elapsed - frame.children;
            if (frames_.size() > 1)
                frames_[frames_.size() - 2].children += elapsed;
        }
        frames_.pop_back();
    }

    QString frameName(std::size_t function) const
    {
        return function < program_.functions.size() ? QString::fromStdString(program_.functions[function].name) :
            QStringLiteral("On Application Start");
    }

    void sendProfile() const
    {
        QJsonArray rows;
        for (std::size_t i = 0; i < timings_.size(); ++i) {
            const auto& timing = timings_[i];
            if (timing.calls != 0)
                rows.push_back(QJsonObject{{"name", frameName(i)}, {"calls", timing.calls},
                    {"total", qint64(timing.total.count())}, {"self", qint64(timing.self.count())}});
        }
        send({{"event", "profile"}, {"rows", rows}});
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
            } else if (command == "breakpoints") {
                breakpoints_ = breakpointKeys(message["points"].toArray());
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

    void atPoint(std::size_t point, const FlowValue* values)
    {
        std::unique_lock lock(mutex_);
        if (disconnected_)
            std::exit(EXIT_FAILURE);
        auto& frame = frames_.back();
        frame.point = point;
        frame.values = values;
        const bool breakpoint = breakpoints_.contains(pointKeys_[point]);
        const bool step = mode_ == Mode::Into || (mode_ == Mode::Over && frames_.size() <= targetDepth_) ||
            (mode_ == Mode::Out && frames_.size() < targetDepth_);
        if (!breakpoint && !step && !requestPause_)
            return;
        const auto reason = breakpoint ? "breakpoint" : requestPause_ ? "pause" : "step";
        requestPause_ = false;
        paused_ = true;
        QJsonArray stack;
        for (auto entry = frames_.rbegin(); entry != frames_.rend(); ++entry)
            stack.push_back(snapshot(*entry));
        send({{"event", "paused"}, {"reason", reason}, {"frames", stack}});
        changed_.wait(lock, [this] { return !paused_ || disconnected_; });
        if (disconnected_)
            std::exit(EXIT_FAILURE);
    }

    QJsonObject snapshot(const Frame& frame) const
    {
        QJsonObject result{{"name", frameName(frame.function)}};
        if (!frame.point)
            return result;
        const auto& point = program_.debugPoints[*frame.point];
        result["document"] = QString::fromStdString(point.location.documentId);
        result["block"] = QString::fromStdString(point.location.blockId);
        QJsonArray variables;
        for (std::size_t i = 0; i < point.bindings.size(); ++i) {
            const auto& binding = point.bindings[i];
            const auto value = preview(program_, binding.address.type, frame.values[i]);
            variables.push_back(QJsonObject{
                {"name", QString::fromStdString(binding.name)}, {"type", QString::fromStdString(binding.typeName)},
                {"global", binding.address.variable.global}, {"kind", value.kind}, {"value", value.value},
                {"truncated", value.truncated}});
        }
        result["variables"] = variables;
        return result;
    }

    const Program& program_;
    std::vector<Frame> frames_;
    std::vector<Timing> timings_;
    std::mutex mutex_;
    std::condition_variable changed_;
    QSet<QString> breakpoints_;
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
                                      const QJsonArray& breakpoints)
{
    return Session(program, breakpoints).run(runtime);
}

} // namespace flow::execution
