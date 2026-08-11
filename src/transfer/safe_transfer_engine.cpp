#include "cardingest/transfer/safe_transfer_engine.hpp"

#include "cardingest/transfer/copy_state_machine.hpp"

#include <array>
#include <fstream>
#include <random>
#include <system_error>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#endif

namespace cardingest {
namespace {

std::string uuidV4() {
    std::array<std::uint8_t, 16> bytes{};
    std::random_device random;
    for (auto& byte : bytes) byte = static_cast<std::uint8_t>(random());
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0fU) | 0x40U);
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3fU) | 0x80U);
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(36);
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        if (index == 4 || index == 6 || index == 8 || index == 10) result.push_back('-');
        result.push_back(hex[bytes[index] >> 4U]);
        result.push_back(hex[bytes[index] & 0x0fU]);
    }
    return result;
}

std::filesystem::path temporaryPathFor(const std::filesystem::path& destination) {
    auto value = destination.wstring();
    const auto identifier = uuidV4();
    value += L".partial-";
    value.append(identifier.begin(), identifier.end());
    return value;
}

void durableFlush(const std::filesystem::path& path) {
#ifdef _WIN32
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw TransferError("Unable to reopen partial file for durable flush", path,
        "destination_io");
    const BOOL flushed = FlushFileBuffers(file);
    CloseHandle(file);
    if (!flushed) throw TransferError("Unable to durably flush partial file", path, "destination_io");
#else
    (void)path;
#endif
}

void atomicCommit(const std::filesystem::path& temporary, const std::filesystem::path& destination) {
#ifdef _WIN32
    if (!MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) {
        throw TransferError("Unable to atomically commit verified file", temporary, "destination_io");
    }
#else
    std::filesystem::rename(temporary, destination);
#endif
}

bool transferable(const ImportDisposition disposition) {
    return disposition == ImportDisposition::New || disposition == ImportDisposition::NameCollision ||
           disposition == ImportDisposition::ChangedSource || disposition == ImportDisposition::Partial;
}

} // namespace

TransferError::TransferError(
    std::string message,
    std::filesystem::path temporaryPath,
    std::string code,
    const bool retryable,
    std::string recoveryAction)
    : std::runtime_error(std::move(message)),
      temporaryPath_(std::move(temporaryPath)),
      code_(std::move(code)),
      retryable_(retryable),
      recoveryAction_(std::move(recoveryAction)) {}

const std::filesystem::path& TransferError::temporaryPath() const noexcept {
    return temporaryPath_;
}

const std::string& TransferError::code() const noexcept { return code_; }
bool TransferError::retryable() const noexcept { return retryable_; }
const std::string& TransferError::recoveryAction() const noexcept { return recoveryAction_; }

TransferCancelled::TransferCancelled(std::string message, std::filesystem::path temporaryPath)
    : TransferError(std::move(message), std::move(temporaryPath), "cancelled", true,
          "Reconnect the same source if needed and restart the import") {}

SafeTransferEngine::SafeTransferEngine(
    std::shared_ptr<const IHashProvider> hashProvider,
    const VerificationMode verificationMode,
    const std::size_t bufferSize,
    FreeSpaceProbe freeSpaceProbe)
    : hashProvider_(std::move(hashProvider)), verificationMode_(verificationMode), bufferSize_(bufferSize),
      freeSpaceProbe_(std::move(freeSpaceProbe)) {
    if (!hashProvider_) throw std::invalid_argument("Transfer engine requires a hash provider");
    if (bufferSize_ == 0) throw std::invalid_argument("Transfer buffer size must be non-zero");
    if (!freeSpaceProbe_) {
        freeSpaceProbe_ = [](const std::filesystem::path& path, std::error_code& error) {
            return std::filesystem::space(path, error).available;
        };
    }
}

TransferResult SafeTransferEngine::transfer(
    const ImportPlanEntry& entry,
    const std::stop_token stopToken,
    TransferProgress progress) {
    if (!transferable(entry.disposition)) throw TransferError("Import plan entry does not require a transfer");
    cancelled_ = false;
    CopyStateMachine state;
    state.transitionTo(CopyState::Planned);
    notify({state.state(), entry.destinationPath, {}, 0, entry.source.size});

    std::error_code error;
    if (!std::filesystem::is_regular_file(entry.source.sourcePath, error)) {
        throw TransferError("Source media file is not readable", {}, "source_unavailable", true,
            "Reconnect the same source device and create a new plan");
    }
    if (std::filesystem::exists(entry.destinationPath, error)) {
        throw TransferError("Destination appeared after planning; refusing to overwrite it", {},
            "destination_conflict", true, "Rescan to allocate a deterministic conflict name");
    }
    std::filesystem::create_directories(entry.destinationPath.parent_path(), error);
    if (error) throw TransferError("Unable to create destination directory", {}, "destination_io");

    const auto sourceSizeBefore = std::filesystem::file_size(entry.source.sourcePath, error);
    if (error) throw TransferError("Unable to read source file size", {}, "source_io");
    const auto sourceTimeBefore = std::filesystem::last_write_time(entry.source.sourcePath, error);
    if (error) throw TransferError("Unable to read source modification time", {}, "source_io");
    const auto destinationSpace = freeSpaceProbe_(entry.destinationPath.parent_path(), error);
    if (error) throw TransferError("Unable to query destination free space", {}, "destination_io");
    if (destinationSpace < sourceSizeBefore) {
        throw TransferError("Destination does not have enough free space", {}, "insufficient_space", true,
            "Free destination space or choose another destination, then retry");
    }
    const auto temporaryPath = temporaryPathFor(entry.destinationPath);

    std::ifstream source(entry.source.sourcePath, std::ios::binary);
    std::ofstream destination(temporaryPath, std::ios::binary | std::ios::trunc);
    if (!source) throw TransferError("Unable to open source media file", {}, "source_io");
    if (!destination) throw TransferError("Unable to create partial destination", temporaryPath, "destination_io");

    state.transitionTo(CopyState::Copying);
    notify({state.state(), entry.destinationPath, temporaryPath, 0, sourceSizeBefore});
    auto sourceHasher = hashProvider_->createIncremental();
    std::vector<char> buffer(bufferSize_);
    std::uint64_t completed = 0;
    while (source) {
        waitIfPaused(stopToken, temporaryPath);
        source.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = source.gcount();
        if (count <= 0) break;
        destination.write(buffer.data(), count);
        if (!destination) throw TransferError("Failed while writing partial destination", temporaryPath,
            "destination_io");
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(buffer.data());
        sourceHasher->update({bytes, static_cast<std::size_t>(count)});
        completed += static_cast<std::uint64_t>(count);
        notify({state.state(), entry.destinationPath, temporaryPath, completed, sourceSizeBefore});
        if (progress) progress(completed, sourceSizeBefore);
    }
    if (!source.eof()) throw TransferError("Failed while reading source media", temporaryPath, "source_io");
    destination.flush();
    if (!destination) throw TransferError("Failed while flushing partial destination", temporaryPath,
        "destination_io");
    destination.close();
    source.close();
    durableFlush(temporaryPath);

    const auto sourceSizeAfter = std::filesystem::file_size(entry.source.sourcePath, error);
    if (error || sourceSizeAfter != sourceSizeBefore || completed != sourceSizeBefore) {
        throw TransferError("Source file changed size during transfer", temporaryPath, "source_changed", true,
            "Rescan the source and create a new import plan");
    }
    const auto sourceTimeAfter = std::filesystem::last_write_time(entry.source.sourcePath, error);
    if (error || sourceTimeAfter != sourceTimeBefore) {
        throw TransferError("Source file changed timestamp during transfer", temporaryPath, "source_changed", true,
            "Rescan the source and create a new import plan");
    }

    state.transitionTo(CopyState::SourceHashed);
    notify({state.state(), entry.destinationPath, temporaryPath, completed, sourceSizeBefore});
    TransferResult result;
    result.destinationPath = entry.destinationPath;
    result.temporaryPath = temporaryPath;
    result.bytesCopied = completed;
    result.sourceHash = sourceHasher->finalize();
    if (entry.source.contentHash && result.sourceHash != *entry.source.contentHash) {
        throw TransferError("Source content changed after import planning", temporaryPath, "source_changed", true,
            "Rescan the source and create a new import plan");
    }
    result.verificationMode = verificationMode_;

    state.transitionTo(CopyState::DestinationVerifying);
    notify({state.state(), entry.destinationPath, temporaryPath, completed, sourceSizeBefore});
    const auto destinationSize = std::filesystem::file_size(temporaryPath, error);
    if (error || destinationSize != sourceSizeBefore) {
        throw TransferError("Partial destination size does not match source", temporaryPath,
            "verification_failed", true, "Keep the partial for diagnosis and restart the file");
    }
    if (verificationMode_ == VerificationMode::Strict) {
        result.destinationHash = hashProvider_->hashFile(temporaryPath, stopToken);
        if (*result.destinationHash != result.sourceHash) {
            throw TransferError("Independent destination hash does not match source", temporaryPath,
                "verification_failed", true, "Keep the partial for diagnosis and restart the file");
        }
    }

    waitIfPaused(stopToken, temporaryPath);
    state.transitionTo(CopyState::Verified);
    notify({state.state(), entry.destinationPath, temporaryPath, completed, sourceSizeBefore});
    if (std::filesystem::exists(entry.destinationPath, error)) {
        throw TransferError("Destination appeared before commit; refusing to overwrite it", temporaryPath,
            "destination_conflict", true, "Rescan to allocate a deterministic conflict name");
    }
    atomicCommit(temporaryPath, entry.destinationPath);
    state.transitionTo(CopyState::Committed);
    notify({state.state(), entry.destinationPath, {}, completed, sourceSizeBefore});
    result.finalState = state.state();
    result.temporaryPath.clear();
    return result;
}

void SafeTransferEngine::setObserver(TransferObserver observer) {
    observer_ = std::move(observer);
}

void SafeTransferEngine::notify(const TransferEvent& event) const {
    if (observer_) observer_(event);
}

void SafeTransferEngine::pause() {
    paused_ = true;
}

void SafeTransferEngine::resume() {
    paused_ = false;
    pauseCondition_.notify_all();
}

void SafeTransferEngine::cancel() {
    cancelled_ = true;
    pauseCondition_.notify_all();
}

void SafeTransferEngine::waitIfPaused(
    const std::stop_token stopToken,
    const std::filesystem::path& temporaryPath) {
    if (cancelled_ || stopToken.stop_requested()) throw TransferCancelled("Transfer cancelled", temporaryPath);
    if (!paused_) return;
    std::unique_lock lock(pauseMutex_);
    pauseCondition_.wait(lock, [&] {
        return !paused_ || cancelled_ || stopToken.stop_requested();
    });
    if (cancelled_ || stopToken.stop_requested()) throw TransferCancelled("Transfer cancelled", temporaryPath);
}

} // namespace cardingest
