#include "cardingest/processing/processing_pipeline.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <regex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace cardingest {
namespace {

std::wstring wide(const std::string& value) {
    if (value.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    if (length <= 0) throw std::runtime_error("Invalid UTF-8 processing argument");
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), result.data(), length);
    return result;
}

std::string narrow(const std::wstring_view value) {
    if (value.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
        nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(),
        length, nullptr, nullptr);
    return result;
}

std::filesystem::path executableDirectory() {
    std::wstring value(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, value.data(), static_cast<DWORD>(value.size()));
    if (length == 0 || length >= value.size()) return std::filesystem::current_path();
    value.resize(length);
    return std::filesystem::path(value).parent_path();
}

std::filesystem::path environmentPath(const wchar_t* name) {
    const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
    if (required == 0) return {};
    std::wstring value(required, L'\0');
    const DWORD length = GetEnvironmentVariableW(name, value.data(), required);
    if (length == 0 || length >= required) return {};
    value.resize(length);
    return value;
}

std::filesystem::path wingetGyroflowExecutable() {
    const auto packages = environmentPath(L"LOCALAPPDATA") / "Microsoft/WinGet/Packages";
    std::error_code error;
    if (!std::filesystem::is_directory(packages, error)) return {};
    for (std::filesystem::directory_iterator entry(packages, error), end; entry != end; entry.increment(error)) {
        if (error) break;
        const auto name = entry->path().filename().wstring();
        if (!name.starts_with(L"Gyroflow.Gyroflow_")) continue;
        const auto executable = entry->path() / "Gyroflow.exe";
        if (std::filesystem::is_regular_file(executable, error)) return executable;
    }
    return {};
}

std::filesystem::path discover(
    const std::filesystem::path& configured,
    const std::wstring_view executable,
    const std::span<const std::filesystem::path> candidates) {
    std::error_code error;
    if (!configured.empty() && std::filesystem::is_regular_file(configured, error)) return configured;
    const auto portable = executableDirectory() / "tools" / executable;
    if (std::filesystem::is_regular_file(portable, error)) return portable;
    for (const auto& candidate : candidates) {
        if (std::filesystem::is_regular_file(candidate, error)) return candidate;
    }
    std::wstring found(32768, L'\0');
    const DWORD length = SearchPathW(nullptr, std::wstring(executable).c_str(), nullptr,
        static_cast<DWORD>(found.size()), found.data(), nullptr);
    if (length > 0 && length < found.size()) {
        found.resize(length);
        return found;
    }
    return {};
}

std::wstring quoteArgument(const std::wstring& value) {
    if (value.empty()) return L"\"\"";
    if (value.find_first_of(L" \t\n\v\"") == std::wstring::npos) return value;
    std::wstring result{L'\"'};
    std::size_t slashes = 0;
    for (const wchar_t character : value) {
        if (character == L'\\') {
            ++slashes;
        } else if (character == L'\"') {
            result.append(slashes * 2 + 1, L'\\');
            result.push_back(L'\"');
            slashes = 0;
        } else {
            result.append(slashes, L'\\');
            slashes = 0;
            result.push_back(character);
        }
    }
    result.append(slashes * 2, L'\\');
    result.push_back(L'\"');
    return result;
}

std::wstring commandLine(const std::filesystem::path& executable, const std::vector<std::wstring>& arguments) {
    std::wstring result = quoteArgument(executable.wstring());
    for (const auto& argument : arguments) result += L" " + quoteArgument(argument);
    return result;
}

class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE handle) : handle_(handle) {}
    ~Handle() { if (handle_ && handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            if (handle_ && handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }
    HANDLE get() const noexcept { return handle_; }
    HANDLE release() noexcept { return std::exchange(handle_, nullptr); }
private:
    HANDLE handle_{nullptr};
};

int runProcess(
    const std::filesystem::path& executable,
    const std::vector<std::wstring>& arguments,
    const std::stop_token stopToken,
    const std::function<void(std::string_view)>& output) {
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE readRaw = nullptr;
    HANDLE writeRaw = nullptr;
    if (!CreatePipe(&readRaw, &writeRaw, &security, 0)) throw std::runtime_error("Unable to create processor pipe");
    Handle readPipe(readRaw), writePipe(writeRaw);
    SetHandleInformation(readPipe.get(), HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW startup{sizeof(startup)};
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdOutput = writePipe.get();
    startup.hStdError = writePipe.get();
    PROCESS_INFORMATION process{};
    auto command = commandLine(executable, arguments);
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
        throw std::runtime_error("Unable to start processing plug-in (Windows error " +
            std::to_string(GetLastError()) + ")");
    }
    Handle processHandle(process.hProcess), threadHandle(process.hThread);
    writePipe = Handle{};
    Handle job(CreateJobObjectW(nullptr, nullptr));
    if (job.get()) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        AssignProcessToJobObject(job.get(), processHandle.get());
    }

    std::string pending;
    std::array<char, 4096> buffer{};
    while (true) {
        if (stopToken.stop_requested()) {
            if (job.get()) TerminateJobObject(job.get(), ERROR_CANCELLED);
            else TerminateProcess(processHandle.get(), ERROR_CANCELLED);
        }
        DWORD available = 0;
        if (PeekNamedPipe(readPipe.get(), nullptr, 0, nullptr, &available, nullptr) && available > 0) {
            DWORD read = 0;
            if (ReadFile(readPipe.get(), buffer.data(),
                    static_cast<DWORD>((std::min)(buffer.size(), static_cast<std::size_t>(available))), &read, nullptr) && read) {
                pending.append(buffer.data(), read);
                std::size_t newline = 0;
                while ((newline = pending.find('\n')) != std::string::npos) {
                    output(std::string_view(pending).substr(0, newline));
                    pending.erase(0, newline + 1);
                }
            }
        }
        if (WaitForSingleObject(processHandle.get(), 40) == WAIT_OBJECT_0) break;
    }
    if (!pending.empty()) output(pending);
    DWORD exitCode = 1;
    GetExitCodeProcess(processHandle.get(), &exitCode);
    if (stopToken.stop_requested()) throw std::runtime_error("Processing cancelled");
    return static_cast<int>(exitCode);
}

std::string jsonPath(const std::filesystem::path& path) {
    const auto generic = path.generic_u8string();
    std::string result;
    for (const auto character : generic) {
        if (character == u8'"' || character == u8'\\') result.push_back('\\');
        result.push_back(static_cast<char>(character));
    }
    return result;
}

class FfmpegProxyPlugin final : public IProcessingPlugin {
public:
    std::string id() const override { return "ffmpeg.proxy"; }
    std::filesystem::path discoverExecutable(const ProcessingPluginConfig& config) const override {
        const std::array<std::filesystem::path, 0> none{};
        return discover(config.ffmpegExecutable, L"ffmpeg.exe", none);
    }
    std::vector<std::wstring> arguments(
        const ProcessingJobRecord& job,
        const std::filesystem::path& temporaryOutput,
        const ProcessingPluginConfig& config) const override {
        return {L"-y", L"-nostdin", L"-hide_banner", L"-loglevel", L"error", L"-stats_period", L"0.25",
            L"-progress", L"pipe:1", L"-i", job.inputPath.wstring(), L"-map", L"0:v:0", L"-map", L"0:a?",
            L"-vf", L"scale=-2:min(" + std::to_wstring(config.proxyHeight) + L"\\,ih)",
            L"-c:v", wide(config.proxyVideoCodec), L"-preset", wide(config.proxyPreset),
            L"-crf", std::to_wstring(config.proxyCrf), L"-pix_fmt", L"yuv420p",
            L"-c:a", L"aac", L"-b:a", L"128k", L"-movflags", L"+faststart",
            L"-f", L"mp4", temporaryOutput.wstring()};
    }
    double parseProgress(const std::string_view line, const std::uint64_t duration, const double previous) const override {
        if (duration == 0) return previous;
        constexpr std::string_view key{"out_time_us="};
        if (!line.starts_with(key)) return previous;
        std::uint64_t microseconds = 0;
        const auto value = line.substr(key.size());
        const auto result = std::from_chars(value.data(), value.data() + value.size(), microseconds);
        if (result.ec != std::errc{}) return previous;
        return std::clamp(static_cast<double>(microseconds) * 10.0 / static_cast<double>(duration), previous, 0.99);
    }
};

class GyroflowPlugin final : public IProcessingPlugin {
public:
    std::string id() const override { return "gyroflow.stabilize"; }
    std::filesystem::path discoverExecutable(const ProcessingPluginConfig& config) const override {
        const auto winget = wingetGyroflowExecutable();
        const std::array candidates{
            environmentPath(L"ProgramFiles") / "Gyroflow/Gyroflow.exe",
            environmentPath(L"LOCALAPPDATA") / "Programs/Gyroflow/Gyroflow.exe",
            winget};
        return discover(config.gyroflowExecutable, L"Gyroflow.exe", candidates);
    }
    std::vector<std::wstring> arguments(
        const ProcessingJobRecord& job,
        const std::filesystem::path& temporaryOutput,
        const ProcessingPluginConfig& config) const override {
        const auto formalTemporary = temporaryOutput.parent_path() /
            (temporaryOutput.stem().wstring() + L".mp4");
        const std::string output = "{\"output_path\":\"" + jsonPath(formalTemporary) +
            "\",\"codec\":\"" + config.gyroflowCodec + "\",\"use_gpu\":" +
            (config.gyroflowUseGpu ? "true" : "false") + ",\"audio\":true}";
        std::vector<std::wstring> result{job.inputPath.wstring(), L"--stdout-progress", L"--out-params", wide(output)};
        if (!config.gyroflowPreset.empty()) {
            result.push_back(L"--preset");
            result.push_back(config.gyroflowPreset.wstring());
        }
        return result;
    }
    double parseProgress(const std::string_view line, std::uint64_t, const double previous) const override {
        static const std::regex percentage{R"(\(([0-9]+(?:\.[0-9]+)?)%\))"};
        const std::string lineText(line);
        std::smatch match;
        if (!std::regex_search(lineText, match, percentage)) return previous;
        return std::clamp(std::stod(match[1].str()) / 100.0, previous, 0.99);
    }
};

bool isVideo(const ImportPlanEntry& entry) {
    return entry.source.mediaType == MediaType::Video;
}

} // namespace

ProcessingPipeline::ProcessingPipeline(ProcessingPluginConfig config) : config_(std::move(config)) {
    plugins_.push_back(std::make_unique<FfmpegProxyPlugin>());
    plugins_.push_back(std::make_unique<GyroflowPlugin>());
}

const IProcessingPlugin& ProcessingPipeline::plugin(const std::string_view id) const {
    const auto found = std::ranges::find_if(plugins_, [&](const auto& value) { return value->id() == id; });
    if (found == plugins_.end()) throw std::invalid_argument("Unknown processing plug-in: " + std::string(id));
    return **found;
}

bool ProcessingPipeline::selectionMatches(
    const std::filesystem::path& sourceRoot,
    const std::filesystem::path& sourcePath,
    const ProcessingSelection& selection) {
    if (selection.sourceFiles.empty() && selection.sourceDirectories.empty()) return true;
    std::error_code error;
    const auto source = std::filesystem::weakly_canonical(sourcePath, error);
    const auto root = std::filesystem::weakly_canonical(sourceRoot, error);
    for (const auto& selected : selection.sourceFiles) {
        auto candidate = selected.is_absolute() ? selected : root / selected;
        candidate = std::filesystem::weakly_canonical(candidate, error);
        if (candidate == source) return true;
    }
    for (const auto& selected : selection.sourceDirectories) {
        auto directory = selected.is_absolute() ? selected : root / selected;
        directory = std::filesystem::weakly_canonical(directory, error);
        const auto relative = source.lexically_relative(directory);
        if (relative.empty() || (relative.begin() != relative.end() && *relative.begin() != "..")) return true;
    }
    return false;
}

std::filesystem::path ProcessingPipeline::outputPath(
    const std::filesystem::path& libraryRoot,
    const std::filesystem::path& importedPath,
    const std::string_view pluginId) {
    auto relative = importedPath.lexically_relative(libraryRoot);
    if (relative.empty() || *relative.begin() == "..") relative = importedPath.filename();
    const auto stem = relative.stem().wstring();
    if (pluginId == "ffmpeg.proxy") {
        return libraryRoot / "Proxies" / relative.parent_path() / (stem + L"_proxy.mp4");
    }
    return libraryRoot / "Processed/Gyroflow" / relative.parent_path() / (stem + L"_stabilized.mp4");
}

std::size_t ProcessingPipeline::enqueue(
    SQLiteCatalog& catalog,
    const std::int64_t sessionId,
    const std::filesystem::path& sourceRoot,
    const std::filesystem::path& libraryRoot,
    const std::span<const ImportPlanEntry> plan,
    const ProcessingSelection& selection) const {
    std::size_t count = 0;
    for (const auto& entry : plan) {
        if (!isVideo(entry) || !std::filesystem::is_regular_file(entry.destinationPath) ||
            !selectionMatches(sourceRoot, entry.source.sourcePath, selection)) continue;
        const auto queue = [&](const std::string_view id) {
            catalog.enqueueProcessingJob(sessionId, std::string(id), entry.destinationPath,
                outputPath(libraryRoot, entry.destinationPath, id), entry.source.duration100ns.value_or(0));
            ++count;
        };
        if (selection.proxy) queue("ffmpeg.proxy");
        if (selection.gyroflow) queue("gyroflow.stabilize");
    }
    return count;
}

void ProcessingPipeline::runQueued(
    SQLiteCatalog& catalog,
    const std::stop_token stopToken,
    ProcessingEventHandler handler) const {
    while (!stopToken.stop_requested()) {
        const auto next = catalog.nextQueuedProcessingJob();
        if (!next) return;
        auto job = *next;
        const auto& adapter = plugin(job.pluginId);
        const auto executable = adapter.discoverExecutable(config_);
        if (executable.empty()) {
            const auto message = job.pluginId == "ffmpeg.proxy" ?
                "FFmpeg not found. Configure ffmpeg.exe or place it in the tools directory." :
                "Gyroflow not found. Install Gyroflow or configure Gyroflow.exe.";
            catalog.updateProcessingJob(job.jobId, ProcessingJobState::Failed, 0.0, message);
            if (handler) handler({job.jobId, job.pluginId, job.inputPath, ProcessingJobState::Failed, 0.0, message});
            continue;
        }
        std::filesystem::create_directories(job.outputPath.parent_path());
        if (std::filesystem::exists(job.outputPath)) {
            const auto message = "Output already exists; it was not overwritten";
            catalog.updateProcessingJob(job.jobId, ProcessingJobState::Failed, 0.0, message);
            if (handler) handler({job.jobId, job.pluginId, job.inputPath,
                ProcessingJobState::Failed, 0.0, message});
            continue;
        }
        auto temporary = job.outputPath.parent_path() /
            (job.outputPath.stem().wstring() + L".partial-" + std::to_wstring(job.jobId) + job.outputPath.extension().wstring());
        if (job.pluginId == "gyroflow.stabilize") {
            temporary = job.outputPath.parent_path() /
                (job.outputPath.stem().wstring() + L".partial-" + std::to_wstring(job.jobId));
        }
        const auto producedOutput = job.pluginId == "gyroflow.stabilize" ?
            temporary.parent_path() / (temporary.stem().wstring() + L".mp4") : temporary;
        std::error_code error;
        std::filesystem::remove(temporary, error);
        std::filesystem::remove(producedOutput, error);
        try {
            catalog.updateProcessingJob(job.jobId, ProcessingJobState::Running, 0.0);
            if (handler) handler({job.jobId, job.pluginId, job.inputPath, ProcessingJobState::Running, 0.0, "Processing"});
            double progress = 0.0;
            std::string recentOutput;
            const int exitCode = runProcess(executable, adapter.arguments(job, temporary, config_), stopToken,
                [&](const std::string_view line) {
                    recentOutput.assign(line.substr(0, 1000));
                    const double nextProgress = adapter.parseProgress(line, job.expectedDuration100ns, progress);
                    if (nextProgress >= progress + 0.005) {
                        progress = nextProgress;
                        catalog.updateProcessingJob(job.jobId, ProcessingJobState::Running, progress);
                        if (handler) handler({job.jobId, job.pluginId, job.inputPath,
                            ProcessingJobState::Running, progress, "Processing"});
                    }
                });
            if (exitCode != 0) throw std::runtime_error("Plug-in exited with code " +
                std::to_string(exitCode) + (recentOutput.empty() ? "" : ": " + recentOutput));
            if (!std::filesystem::is_regular_file(producedOutput) || std::filesystem::file_size(producedOutput) == 0) {
                throw std::runtime_error("Plug-in did not create a valid output file");
            }
            std::filesystem::rename(producedOutput, job.outputPath);
            catalog.updateProcessingJob(job.jobId, ProcessingJobState::Completed, 1.0);
            if (handler) handler({job.jobId, job.pluginId, job.inputPath,
                ProcessingJobState::Completed, 1.0, "Completed"});
        } catch (const std::exception& exception) {
            std::filesystem::remove(temporary, error);
            std::filesystem::remove(producedOutput, error);
            const auto state = stopToken.stop_requested() ? ProcessingJobState::Cancelled : ProcessingJobState::Failed;
            catalog.updateProcessingJob(job.jobId, state, 0.0, exception.what());
            if (handler) handler({job.jobId, job.pluginId, job.inputPath, state, 0.0, exception.what()});
            if (stopToken.stop_requested()) return;
        }
    }
}

std::filesystem::path ProcessingPipeline::ffmpegExecutable() const {
    return plugin("ffmpeg.proxy").discoverExecutable(config_);
}

std::filesystem::path ProcessingPipeline::gyroflowExecutable() const {
    return plugin("gyroflow.stabilize").discoverExecutable(config_);
}

} // namespace cardingest
