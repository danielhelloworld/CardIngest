#include "cardingest/planner/directory_template.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <iomanip>
#include <cstdint>
#include <sstream>
#include <stdexcept>

namespace cardingest {
namespace {

std::string mediaTypeName(const MediaType type) {
    switch (type) {
    case MediaType::Photo: return "Photo";
    case MediaType::RawPhoto: return "Raw";
    case MediaType::Video: return "Video";
    case MediaType::Audio: return "Audio";
    case MediaType::Sidecar: return "Sidecar";
    case MediaType::Unknown: return "Other";
    }
    return "Other";
}

std::string deviceTypeName(const DeviceCategory type) {
    switch (type) {
    case DeviceCategory::Camera: return "Camera";
    case DeviceCategory::ActionCamera: return "ActionCamera";
    case DeviceCategory::Drone: return "Drone";
    case DeviceCategory::AudioRecorder: return "AudioRecorder";
    case DeviceCategory::GenericMedia: return "GenericMedia";
    case DeviceCategory::Unknown: return "UnknownDevice";
    }
    return "UnknownDevice";
}

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](const unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

bool isReservedWindowsName(const std::string& value) {
    static constexpr std::array<const char*, 22> reserved{
        "con", "prn", "aux", "nul",
        "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
        "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"
    };
    const auto normalized = lower(value.substr(0, value.find('.')));
    return std::find_if(reserved.begin(), reserved.end(), [&](const char* item) {
        return normalized == item;
    }) != reserved.end();
}

struct DateParts {
    std::string year;
    std::string month;
    std::string day;
    std::string date;
};

DateParts dateParts(const MediaFile& file) {
    auto instant = std::chrono::system_clock::now();
    if (file.captureTime && file.captureTime->value.time_since_epoch().count() != 0) {
        instant = file.captureTime->value;
    }
    const auto day = std::chrono::floor<std::chrono::days>(instant);
    const std::chrono::year_month_day calendar{day};
    std::ostringstream year;
    year << static_cast<int>(calendar.year());
    std::ostringstream date;
    date << std::setfill('0') << std::setw(4) << static_cast<int>(calendar.year()) << '-'
         << std::setw(2) << static_cast<unsigned>(calendar.month()) << '-'
         << std::setw(2) << static_cast<unsigned>(calendar.day());
    std::ostringstream month;
    month << std::setfill('0') << std::setw(4) << static_cast<int>(calendar.year()) << '-'
          << std::setw(2) << static_cast<unsigned>(calendar.month());
    std::ostringstream dayOfMonth;
    dayOfMonth << std::setfill('0') << std::setw(2) << static_cast<unsigned>(calendar.day());
    return {year.str(), month.str(), dayOfMonth.str(), date.str()};
}

void replaceAll(std::string& value, const std::string& token, const std::string& replacement) {
    std::size_t offset = 0;
    while ((offset = value.find(token, offset)) != std::string::npos) {
        value.replace(offset, token.size(), replacement);
        offset += replacement.size();
    }
}

std::string fnvSuffix(const std::string& value) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char byte : value) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    std::ostringstream encoded;
    encoded << std::hex << std::setfill('0') << std::setw(16) << hash;
    return encoded.str();
}

} // namespace

DirectoryTemplate::DirectoryTemplate(std::string pattern) : pattern_(std::move(pattern)) {
    if (pattern_.empty()) throw std::invalid_argument("Directory template cannot be empty");
    if (pattern_.find("..") != std::string::npos) {
        throw std::invalid_argument("Directory template cannot contain parent traversal");
    }
}

std::filesystem::path DirectoryTemplate::expand(
    const MediaFile& file,
    const DeviceClassification& classification) const {
    const auto parts = dateParts(file);
    std::string expanded = pattern_;
    replaceAll(expanded, "{year}", sanitizeComponent(parts.year));
    replaceAll(expanded, "{month}", sanitizeComponent(parts.month));
    replaceAll(expanded, "{day}", sanitizeComponent(parts.day));
    replaceAll(expanded, "{date}", sanitizeComponent(parts.date));
    replaceAll(expanded, "{source_folder}", sanitizeComponent(
        file.relativePath.parent_path().filename().generic_string()));
    replaceAll(expanded, "{device_type}", sanitizeComponent(deviceTypeName(classification.category)));
    replaceAll(expanded, "{camera_make}", sanitizeComponent(classification.manufacturer));
    replaceAll(expanded, "{camera_model}", sanitizeComponent(
        file.cameraModel.empty() ? classification.model : file.cameraModel));
    replaceAll(expanded, "{media_type}", sanitizeComponent(mediaTypeName(file.mediaType)));

    std::filesystem::path result;
    std::stringstream stream(expanded);
    std::string component;
    while (std::getline(stream, component, '/')) {
        if (!component.empty()) result /= sanitizeComponent(component);
    }
    return result;
}

const std::string& DirectoryTemplate::pattern() const noexcept {
    return pattern_;
}

std::string DirectoryTemplate::sanitizeComponent(std::string value) {
    for (auto& character : value) {
        const auto byte = static_cast<unsigned char>(character);
        if (byte < 32 || character == '<' || character == '>' || character == ':' ||
            character == '"' || character == '/' || character == '\\' || character == '|' ||
            character == '?' || character == '*') {
            character = '_';
        }
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '.')) value.pop_back();
    if (value.empty()) value = "Unknown";
    if (isReservedWindowsName(value)) value.insert(value.begin(), '_');
    constexpr std::size_t maximumComponentLength = 120;
    if (value.size() > maximumComponentLength) {
        const auto suffix = "_" + fnvSuffix(value);
        std::size_t prefixLength = maximumComponentLength - suffix.size();
        while (prefixLength > 0 &&
               (static_cast<unsigned char>(value[prefixLength]) & 0xC0U) == 0x80U) {
            --prefixLength;
        }
        value = value.substr(0, prefixLength) + suffix;
    }
    return value;
}

} // namespace cardingest
