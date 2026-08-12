#include "cardingest/application/import_service.hpp"
#include "cardingest/catalog/sqlite_catalog.hpp"
#include "cardingest/classifier/device_classifier.hpp"
#include "cardingest/device/windows_volume_inspector.hpp"
#include "cardingest/metadata/windows_shell_metadata_provider.hpp"
#include "cardingest/scanner/media_scanner.hpp"
#include "cardingest/planner/directory_template.hpp"
#include "cardingest/processing/processing_pipeline.hpp"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace {

std::string utf8Path(const std::filesystem::path& path) {
    const auto value = path.generic_u8string();
    return {value.begin(), value.end()};
}

std::string utf8Text(const std::wstring& value) {
    if (value.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0) throw std::runtime_error("Unable to encode Unicode command argument");
    std::string result(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
        result.data(), length, nullptr, nullptr);
    return result;
}

std::filesystem::path pathFromUtf8(const std::string& value) {
    std::u8string encoded;
    encoded.reserve(value.size());
    for (const auto character : value) encoded.push_back(static_cast<char8_t>(character));
    return std::filesystem::path(encoded);
}

cardingest::DeviceCategory parseCategory(const std::wstring& value) {
    if (value == L"camera") return cardingest::DeviceCategory::Camera;
    if (value == L"action-camera") return cardingest::DeviceCategory::ActionCamera;
    if (value == L"drone") return cardingest::DeviceCategory::Drone;
    if (value == L"audio") return cardingest::DeviceCategory::AudioRecorder;
    if (value == L"generic") return cardingest::DeviceCategory::GenericMedia;
    if (value == L"unknown") return cardingest::DeviceCategory::Unknown;
    throw std::invalid_argument("Unknown device category");
}

std::string categoryName(const cardingest::DeviceCategory category) {
    switch (category) {
    case cardingest::DeviceCategory::Camera: return "Camera";
    case cardingest::DeviceCategory::ActionCamera: return "ActionCamera";
    case cardingest::DeviceCategory::Drone: return "Drone";
    case cardingest::DeviceCategory::AudioRecorder: return "AudioRecorder";
    case cardingest::DeviceCategory::GenericMedia: return "GenericMedia";
    case cardingest::DeviceCategory::Unknown: return "Unknown";
    }
    return "Unknown";
}

void printUsage() {
    std::cout << "CardIngest backend CLI\n\n"
              << "Usage:\n"
              << "  cardingest-cli devices\n"
              << "  cardingest-cli scan <source-directory>\n"
              << "  cardingest-cli import <source-directory> <destination-directory> [--fast]\n"
              << "  cardingest-cli config <library-directory> template <template-pattern>\n"
              << "  cardingest-cli config <library-directory> naming <preserve|normalized>\n"
              << "  cardingest-cli config <library-directory> profile <device-id> <category> <make> <model> <timezone>\n"
              << "  cardingest-cli process <library-directory> enqueue <proxy|gyroflow> <imported-video>\n"
              << "  cardingest-cli process <library-directory> run\n"
              << "  cardingest-cli process <library-directory> status\n";
}

cardingest::VolumeInfo volumeFor(
    const std::filesystem::path& source,
    const cardingest::WindowsVolumeInspector& inspector) {
    if (auto volume = inspector.inspect(source)) return *volume;
    cardingest::VolumeInfo fallback;
    fallback.rootPath = source;
    fallback.stableId = "path:" + utf8Path(std::filesystem::absolute(source).lexically_normal());
    return fallback;
}

std::pair<std::vector<cardingest::MediaFile>, cardingest::DeviceClassification> scanAndClassify(
    const std::filesystem::path& source,
    const cardingest::VolumeInfo& volume) {
    const cardingest::FilesystemMediaScanner scanner(
        std::make_shared<cardingest::WindowsShellMetadataProvider>());
    const std::stop_source stopSource;
    auto files = scanner.scan(source, stopSource.get_token());
    const cardingest::RuleBasedDeviceClassifier classifier;
    auto classification = classifier.classify(volume, files);
    return {std::move(files), std::move(classification)};
}

int listDevices() {
    const cardingest::WindowsVolumeInspector inspector;
    for (const auto& volume : inspector.enumerateMountedVolumes()) {
        std::cout << utf8Path(volume.rootPath) << "  label=" << volume.label
                  << "  fs=" << volume.fileSystem << "  bus=" << volume.busType
                  << "  product=" << volume.deviceProduct
                  << "  removable=" << (volume.removable ? "yes" : "no") << '\n';
    }
    return 0;
}

int scan(const std::filesystem::path& source) {
    const cardingest::WindowsVolumeInspector inspector;
    const auto volume = volumeFor(source, inspector);
    const auto [files, classification] = scanAndClassify(source, volume);
    std::cout << "device=" << categoryName(classification.category)
              << " manufacturer=" << classification.manufacturer
              << " model=" << classification.model
              << " confidence=" << static_cast<int>(classification.confidence * 100.0) << "%\n";
    std::cout << "media_files=" << files.size() << '\n';
    for (const auto& evidence : classification.evidence) {
        std::cout << "  evidence " << evidence.ruleId << " +" << evidence.score
                  << "  " << evidence.description << '\n';
    }
    return 0;
}

int importMedia(
    const std::filesystem::path& source,
    const std::filesystem::path& destination,
    const cardingest::VerificationMode verificationMode) {
    const cardingest::ImportService service;
    const std::stop_source stopSource;
    const auto summary = service.run({source, destination, verificationMode}, stopSource.get_token(),
        [](const cardingest::ImportEvent& event) {
            if (!event.relativePath.empty()) std::cout << utf8Path(event.relativePath) << "  ";
            std::cout << event.message;
            if (event.total > 0) std::cout << "  " << event.completed << "/" << event.total;
            std::cout << '\n';
        });
    std::cout << "Import complete: imported=" << summary.imported
              << " skipped=" << summary.skipped << '\n';
    return 0;
}

int setTemplate(const std::filesystem::path& library, const std::string& pattern) {
    (void)cardingest::DirectoryTemplate(pattern);
    const auto catalogDirectory = library / ".cardingest";
    std::filesystem::create_directories(catalogDirectory);
    cardingest::SQLiteCatalog catalog(catalogDirectory / "catalog.db");
    catalog.setDefaultDirectoryTemplate(pattern);
    std::cout << "Default directory template: " << catalog.defaultDirectoryTemplate() << '\n';
    return 0;
}

int setNaming(const std::filesystem::path& library, const std::wstring& mode) {
    if (mode != L"preserve" && mode != L"normalized") {
        throw std::invalid_argument("Naming mode must be preserve or normalized");
    }
    const auto catalogDirectory = library / ".cardingest";
    std::filesystem::create_directories(catalogDirectory);
    cardingest::SQLiteCatalog catalog(catalogDirectory / "catalog.db");
    catalog.setSetting("normalized_naming", mode == L"normalized" ? "true" : "false");
    std::cout << "Naming mode: " << (mode == L"normalized" ? "normalized" : "preserve") << '\n';
    return 0;
}

int setProfile(
    const std::filesystem::path& library,
    const std::wstring& deviceId,
    const std::wstring& category,
    const std::wstring& manufacturer,
    const std::wstring& model,
    const std::wstring& timezone) {
    const auto catalogDirectory = library / ".cardingest";
    std::filesystem::create_directories(catalogDirectory);
    cardingest::SQLiteCatalog catalog(catalogDirectory / "catalog.db");
    cardingest::DeviceProfileRecord profile;
    profile.deviceId = utf8Text(deviceId);
    profile.category = parseCategory(category);
    profile.manufacturer = utf8Text(manufacturer);
    profile.model = utf8Text(model);
    profile.timezoneId = utf8Text(timezone);
    profile.userConfirmed = true;
    catalog.confirmDeviceProfile(profile);
    std::cout << "Confirmed profile for " << profile.deviceId << '\n';
    return 0;
}

cardingest::ProcessingPluginConfig processingConfig(cardingest::SQLiteCatalog& catalog) {
    cardingest::ProcessingPluginConfig config;
    if (const auto value = catalog.setting("ffmpeg_path")) config.ffmpegExecutable = pathFromUtf8(*value);
    if (const auto value = catalog.setting("gyroflow_path")) config.gyroflowExecutable = pathFromUtf8(*value);
    if (const auto value = catalog.setting("gyroflow_preset")) config.gyroflowPreset = pathFromUtf8(*value);
    return config;
}

int enqueueProcessing(
    const std::filesystem::path& library,
    const std::wstring& kind,
    const std::filesystem::path& input) {
    const auto absoluteInput = std::filesystem::weakly_canonical(input);
    if (!std::filesystem::is_regular_file(absoluteInput)) throw std::invalid_argument("Input video does not exist");
    const std::string plugin = kind == L"proxy" ? "ffmpeg.proxy" :
        kind == L"gyroflow" ? "gyroflow.stabilize" : throw std::invalid_argument("Processor must be proxy or gyroflow");
    std::filesystem::create_directories(library / ".cardingest");
    cardingest::SQLiteCatalog catalog(library / ".cardingest/catalog.db");
    const auto output = cardingest::ProcessingPipeline::outputPath(library, absoluteInput, plugin);
    const auto id = catalog.enqueueProcessingJob(std::nullopt, plugin, absoluteInput, output);
    std::cout << "Queued processing job " << id << " -> " << utf8Path(output) << '\n';
    return 0;
}

int runProcessing(const std::filesystem::path& library) {
    cardingest::SQLiteCatalog catalog(library / ".cardingest/catalog.db");
    cardingest::ProcessingPipeline pipeline(processingConfig(catalog));
    pipeline.runQueued(catalog, std::stop_source{}.get_token(), [](const cardingest::ProcessingEvent& event) {
        std::cout << event.jobId << " " << event.pluginId << " " << static_cast<int>(event.progress * 100.0)
                  << "% " << event.message << '\n';
    });
    return 0;
}

int processingStatus(const std::filesystem::path& library) {
    cardingest::SQLiteCatalog catalog(library / ".cardingest/catalog.db");
    for (const auto& job : catalog.processingJobs()) {
        std::cout << job.jobId << " " << job.pluginId << " " << static_cast<int>(job.progress * 100.0)
                  << "% " << utf8Path(job.inputPath) << " -> " << utf8Path(job.outputPath);
        if (!job.errorDetail.empty()) std::cout << " error=" << job.errorDetail;
        std::cout << '\n';
    }
    return 0;
}

} // namespace

int wmain(const int argc, const wchar_t* const argv[]) {
    try {
        if (argc < 2) {
            printUsage();
            return 2;
        }
        const std::wstring command = argv[1];
        if (command == L"devices" && argc == 2) return listDevices();
        if (command == L"scan" && argc == 3) return scan(std::filesystem::path(argv[2]));
        if (command == L"import" && (argc == 4 || argc == 5)) {
            const bool fast = argc == 5 && std::wstring(argv[4]) == L"--fast";
            if (argc == 5 && !fast) throw std::invalid_argument("Unknown import option");
            return importMedia(argv[2], argv[3],
                fast ? cardingest::VerificationMode::Fast : cardingest::VerificationMode::Strict);
        }
        if (command == L"config" && argc == 5 && std::wstring(argv[3]) == L"template") {
            return setTemplate(argv[2], utf8Path(std::filesystem::path(argv[4])));
        }
        if (command == L"config" && argc == 5 && std::wstring(argv[3]) == L"naming") {
            return setNaming(argv[2], argv[4]);
        }
        if (command == L"config" && argc == 9 && std::wstring(argv[3]) == L"profile") {
            return setProfile(argv[2], argv[4], argv[5], argv[6], argv[7], argv[8]);
        }
        if (command == L"process" && argc == 6 && std::wstring(argv[3]) == L"enqueue") {
            return enqueueProcessing(argv[2], argv[4], argv[5]);
        }
        if (command == L"process" && argc == 4 && std::wstring(argv[3]) == L"run") {
            return runProcessing(argv[2]);
        }
        if (command == L"process" && argc == 4 && std::wstring(argv[3]) == L"status") {
            return processingStatus(argv[2]);
        }
        printUsage();
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "CardIngest error: " << error.what() << '\n';
        return 1;
    }
}
