#include "cardingest/classifier/device_classifier.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace cardingest {
namespace {

std::string upper(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](const unsigned char character) {
        return static_cast<char>(std::toupper(character));
    });
    return value;
}

bool contains(const std::string& value, const std::string& fragment) {
    return value.find(fragment) != std::string::npos;
}

struct Candidate {
    DeviceCategory category{DeviceCategory::Unknown};
    std::string manufacturer;
    std::string model;
    int score{0};
    std::vector<ClassificationEvidence> evidence;
};

void add(Candidate& candidate, std::string rule, std::string description, const int score) {
    if (std::ranges::any_of(candidate.evidence, [&](const ClassificationEvidence& evidence) {
            return evidence.ruleId == rule;
        })) {
        return;
    }
    candidate.score += score;
    candidate.evidence.push_back({std::move(rule), std::move(description), score});
}

} // namespace

DeviceClassification RuleBasedDeviceClassifier::classify(
    const VolumeInfo& volume,
    const std::span<const MediaFile> files) const {
    std::map<std::string, Candidate> candidates{
        {"gopro", {DeviceCategory::ActionCamera, "GoPro", "GoPro Camera"}},
        {"dji", {DeviceCategory::Drone, "DJI", "DJI Camera"}},
        {"sony", {DeviceCategory::Camera, "Sony", "Sony Camera"}},
        {"canon", {DeviceCategory::Camera, "Canon", "Canon Camera"}},
        {"nikon", {DeviceCategory::Camera, "Nikon", "Nikon Camera"}},
        {"insta360", {DeviceCategory::ActionCamera, "Insta360", "Insta360 Camera"}},
        {"generic", {DeviceCategory::GenericMedia, "", "Generic DCIM Device"}},
        {"audio", {DeviceCategory::AudioRecorder, "", "Audio Recorder"}}
    };

    const auto label = upper(volume.label);
    if (contains(label, "GOPRO")) add(candidates.at("gopro"), "label.gopro", "Volume label contains GoPro", 30);
    if (contains(label, "DJI")) add(candidates.at("dji"), "label.dji", "Volume label contains DJI", 25);
    if (contains(label, "SONY")) add(candidates.at("sony"), "label.sony", "Volume label contains Sony", 25);
    if (contains(label, "CANON")) add(candidates.at("canon"), "label.canon", "Volume label contains Canon", 25);
    if (contains(label, "NIKON")) add(candidates.at("nikon"), "label.nikon", "Volume label contains Nikon", 25);
    if (contains(label, "INSTA360")) add(candidates.at("insta360"), "label.insta360", "Volume label contains Insta360", 30);

    bool hasDcim = false;
    bool hasAudio = false;
    for (const auto& file : files) {
        const auto path = upper(file.relativePath.generic_string());
        const auto filename = upper(file.relativePath.filename().string());
        const auto make = upper(file.cameraMake);

        hasDcim = hasDcim || path.starts_with("DCIM/") || contains(path, "/DCIM/");
        hasAudio = hasAudio || file.mediaType == MediaType::Audio;

        if (contains(path, "DCIM/100GOPRO") || filename.starts_with("GX") || filename.starts_with("GH")) {
            add(candidates.at("gopro"), "path.gopro", "GoPro directory or filename pattern", 18);
        }
        if (filename.starts_with("DJI_") || contains(path, "DCIM/DJI")) {
            add(candidates.at("dji"), "path.dji", "DJI directory or filename pattern", 18);
        }
        if (contains(path, "PRIVATE/M4ROOT") || contains(path, "DCIM/100MSDCF")) {
            add(candidates.at("sony"), "path.sony", "Sony media directory pattern", 25);
        }
        if (contains(path, "DCIM/100CANON")) {
            add(candidates.at("canon"), "path.canon", "Canon media directory pattern", 25);
        }
        if (contains(path, "DCIM/100NIKON")) {
            add(candidates.at("nikon"), "path.nikon", "Nikon media directory pattern", 25);
        }
        if (filename.starts_with("VID_") && (contains(filename, "_00_") || contains(filename, "INSTA"))) {
            add(candidates.at("insta360"), "name.insta360", "Insta360-style filename pattern", 16);
        }

        if (contains(make, "GOPRO")) add(candidates.at("gopro"), "metadata.gopro", "Metadata manufacturer is GoPro", 40);
        if (contains(make, "DJI")) add(candidates.at("dji"), "metadata.dji", "Metadata manufacturer is DJI", 40);
        if (contains(make, "SONY")) add(candidates.at("sony"), "metadata.sony", "Metadata manufacturer is Sony", 40);
        if (contains(make, "CANON")) add(candidates.at("canon"), "metadata.canon", "Metadata manufacturer is Canon", 40);
        if (contains(make, "NIKON")) add(candidates.at("nikon"), "metadata.nikon", "Metadata manufacturer is Nikon", 40);
        if (contains(make, "INSTA360")) add(candidates.at("insta360"), "metadata.insta360", "Metadata manufacturer is Insta360", 40);
    }

    if (hasDcim) add(candidates.at("generic"), "path.dcim", "Standard DCIM content found", 20);
    if (hasAudio && !hasDcim) add(candidates.at("audio"), "content.audio", "Audio content without DCIM found", 20);

    const auto best = std::max_element(candidates.begin(), candidates.end(), [](const auto& left, const auto& right) {
        return left.second.score < right.second.score;
    });

    if (best == candidates.end() || best->second.score == 0) {
        return {};
    }

    DeviceClassification result;
    result.category = best->second.category;
    result.manufacturer = best->second.manufacturer;
    result.model = best->second.model;
    result.score = best->second.score;
    result.confidence = std::clamp(static_cast<double>(result.score) / 70.0, 0.0, 1.0);
    result.evidence = best->second.evidence;

    for (const auto& file : files) {
        if (!file.cameraModel.empty() &&
            (result.manufacturer.empty() || contains(upper(file.cameraMake), upper(result.manufacturer)))) {
            result.model = file.cameraModel;
            break;
        }
    }
    return result;
}

} // namespace cardingest
