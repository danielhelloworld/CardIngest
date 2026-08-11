#include "cardingest/scheduler/import_scheduler.hpp"
#include "cardingest/transfer/safe_transfer_engine.hpp"
#include "cardingest/verification/blake3_hash_provider.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double secondsSince(const Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

double mibPerSecond(const std::uint64_t bytes, const double seconds) {
    return seconds <= 0.0 ? 0.0 : static_cast<double>(bytes) / (1024.0 * 1024.0) / seconds;
}

void createFile(const std::filesystem::path& path, const std::uint64_t bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("Unable to create benchmark source file");
    std::vector<char> block(1024 * 1024);
    std::uint32_t state = 0x12345678U;
    for (auto& value : block) {
        state = state * 1664525U + 1013904223U;
        value = static_cast<char>(state >> 24U);
    }
    std::uint64_t remaining = bytes;
    while (remaining > 0) {
        const auto count = static_cast<std::streamsize>(std::min<std::uint64_t>(remaining, block.size()));
        output.write(block.data(), count);
        remaining -= static_cast<std::uint64_t>(count);
    }
    if (!output) throw std::runtime_error("Unable to write benchmark source file");
}

cardingest::ImportPlanEntry entryFor(
    const std::filesystem::path& source,
    const std::filesystem::path& destination,
    const std::uint64_t size,
    const std::string& hash) {
    cardingest::ImportPlanEntry entry;
    entry.source.sourcePath = source;
    entry.source.relativePath = source.filename();
    entry.source.size = size;
    entry.source.modifiedAt = std::filesystem::last_write_time(source);
    entry.source.contentHash = hash;
    entry.destinationPath = destination;
    entry.disposition = cardingest::ImportDisposition::New;
    return entry;
}

} // namespace

int wmain(const int argc, const wchar_t* const argv[]) {
    try {
        const std::uint64_t sizeMiB = argc >= 2 ? std::stoull(argv[1]) : 256;
        const std::size_t smallCount = argc >= 3 ? static_cast<std::size_t>(std::stoull(argv[2])) : 1000;
        const auto root = argc >= 4 ? std::filesystem::path(argv[3]) :
            std::filesystem::temp_directory_path() / "cardingest-benchmark";
        std::filesystem::create_directories(root);
        const std::uint64_t largeBytes = sizeMiB * 1024ULL * 1024ULL;
        const auto largeSource = root / "source/large-media.bin";
        createFile(largeSource, largeBytes);
        auto hasher = std::make_shared<cardingest::Blake3HashProvider>();
        const std::stop_source stop;

        auto started = Clock::now();
        const auto hash = hasher->hashFile(largeSource, stop.get_token());
        const double hashSeconds = secondsSince(started);

        const auto fastDestination = root / "destination/large-fast.bin";
        std::error_code error;
        std::filesystem::remove(fastDestination, error);
        cardingest::SafeTransferEngine fast(hasher, cardingest::VerificationMode::Fast);
        started = Clock::now();
        (void)fast.transfer(entryFor(largeSource, fastDestination, largeBytes, hash), stop.get_token(), {});
        const double fastSeconds = secondsSince(started);

        const auto strictDestination = root / "destination/large-strict.bin";
        std::filesystem::remove(strictDestination, error);
        cardingest::SafeTransferEngine strict(hasher, cardingest::VerificationMode::Strict);
        started = Clock::now();
        (void)strict.transfer(entryFor(largeSource, strictDestination, largeBytes, hash), stop.get_token(), {});
        const double strictSeconds = secondsSince(started);

        const auto smallRoot = root / "source/small";
        constexpr std::uint64_t smallBytes = 64 * 1024;
        for (std::size_t index = 0; index < smallCount; ++index) {
            createFile(smallRoot / ("clip-" + std::to_string(index) + ".bin"), smallBytes);
        }
        std::vector<double> concurrencyResults;
        for (const std::size_t concurrency : {1U, 2U, 4U}) {
            cardingest::ImportScheduler scheduler(concurrency);
            std::vector<std::future<void>> futures;
            started = Clock::now();
            for (std::size_t index = 0; index < smallCount; ++index) {
                const auto path = smallRoot / ("clip-" + std::to_string(index) + ".bin");
                futures.push_back(scheduler.submit("reader-" + std::to_string(index % concurrency),
                    [hasher, path](const std::stop_token token) { (void)hasher->hashFile(path, token); }));
            }
            for (auto& future : futures) future.get();
            concurrencyResults.push_back(mibPerSecond(smallCount * smallBytes, secondsSince(started)));
        }

        std::cout << std::fixed << std::setprecision(2)
                  << "{\n"
                  << "  \"large_file_mib\": " << sizeMiB << ",\n"
                  << "  \"hash_mib_s\": " << mibPerSecond(largeBytes, hashSeconds) << ",\n"
                  << "  \"fast_copy_mib_s\": " << mibPerSecond(largeBytes, fastSeconds) << ",\n"
                  << "  \"strict_copy_verify_mib_s\": " << mibPerSecond(largeBytes, strictSeconds) << ",\n"
                  << "  \"small_file_count\": " << smallCount << ",\n"
                  << "  \"small_hash_mib_s_by_concurrency\": {\"1\": " << concurrencyResults[0]
                  << ", \"2\": " << concurrencyResults[1] << ", \"4\": " << concurrencyResults[2] << "}\n"
                  << "}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Benchmark error: " << error.what() << '\n';
        return 1;
    }
}
