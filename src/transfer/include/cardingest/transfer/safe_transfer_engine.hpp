#pragma once

#include "cardingest/domain/interfaces.hpp"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace cardingest {

class TransferError : public std::runtime_error {
public:
    TransferError(
        std::string message,
        std::filesystem::path temporaryPath = {},
        std::string code = "transfer_error",
        bool retryable = true,
        std::string recoveryAction = "Check the source, destination and connection, then retry");
    [[nodiscard]] const std::filesystem::path& temporaryPath() const noexcept;
    [[nodiscard]] const std::string& code() const noexcept;
    [[nodiscard]] bool retryable() const noexcept;
    [[nodiscard]] const std::string& recoveryAction() const noexcept;

private:
    std::filesystem::path temporaryPath_;
    std::string code_;
    bool retryable_{true};
    std::string recoveryAction_;
};

class TransferCancelled final : public TransferError {
public:
    explicit TransferCancelled(std::string message, std::filesystem::path temporaryPath = {});
};

class SafeTransferEngine final : public ITransferEngine {
public:
    using FreeSpaceProbe = std::function<std::uintmax_t(
        const std::filesystem::path&, std::error_code&)>;

    explicit SafeTransferEngine(
        std::shared_ptr<const IHashProvider> hashProvider,
        VerificationMode verificationMode = VerificationMode::Strict,
        std::size_t bufferSize = 4 * 1024 * 1024,
        FreeSpaceProbe freeSpaceProbe = {});

    TransferResult transfer(
        const ImportPlanEntry& entry,
        std::stop_token stopToken,
        TransferProgress progress) override;

    void setObserver(TransferObserver observer) override;

    void pause() override;
    void resume() override;
    void cancel() override;

private:
    void waitIfPaused(std::stop_token stopToken, const std::filesystem::path& temporaryPath);
    void notify(const TransferEvent& event) const;

    std::shared_ptr<const IHashProvider> hashProvider_;
    VerificationMode verificationMode_;
    std::size_t bufferSize_;
    FreeSpaceProbe freeSpaceProbe_;
    std::atomic_bool paused_{false};
    std::atomic_bool cancelled_{false};
    std::mutex pauseMutex_;
    std::condition_variable pauseCondition_;
    TransferObserver observer_;
};

} // namespace cardingest
