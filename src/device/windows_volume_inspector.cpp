#include "cardingest/device/windows_volume_inspector.hpp"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <SetupAPI.h>
#include <winioctl.h>
#include <ntddstor.h>

#include <array>
#include <iomanip>
#include <sstream>
#include <vector>

namespace cardingest {
namespace {

std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string output(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
        output.data(), size, nullptr, nullptr);
    return output;
}

std::string busTypeName(const STORAGE_BUS_TYPE type) {
    switch (type) {
    case BusTypeScsi: return "SCSI";
    case BusTypeAtapi: return "ATAPI";
    case BusTypeAta: return "ATA";
    case BusType1394: return "IEEE1394";
    case BusTypeSsa: return "SSA";
    case BusTypeFibre: return "FibreChannel";
    case BusTypeUsb: return "USB";
    case BusTypeRAID: return "RAID";
    case BusTypeiScsi: return "iSCSI";
    case BusTypeSas: return "SAS";
    case BusTypeSata: return "SATA";
    case BusTypeSd: return "SD";
    case BusTypeMmc: return "MMC";
    case BusTypeVirtual: return "Virtual";
    case BusTypeFileBackedVirtual: return "FileBackedVirtual";
    case BusTypeSpaces: return "StorageSpaces";
    case BusTypeNvme: return "NVMe";
    case BusTypeSCM: return "SCM";
    case BusTypeUfs: return "UFS";
    default: return "Unknown";
    }
}

std::string queryBusType(const std::wstring& mountRoot) {
    if (mountRoot.size() < 2 || mountRoot[1] != L':') return "Unknown";
    const std::wstring devicePath = L"\\\\.\\" + mountRoot.substr(0, 2);
    const HANDLE device = CreateFileW(devicePath.c_str(), 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (device == INVALID_HANDLE_VALUE) return "Unknown";

    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    std::array<std::byte, 1024> buffer{};
    DWORD returned = 0;
    const BOOL success = DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY,
        &query, sizeof(query), buffer.data(), static_cast<DWORD>(buffer.size()), &returned, nullptr);
    CloseHandle(device);
    if (!success || returned < sizeof(STORAGE_DEVICE_DESCRIPTOR)) return "Unknown";
    const auto* descriptor = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buffer.data());
    return busTypeName(descriptor->BusType);
}

bool removableBus(const std::string& busType) {
    return busType == "USB" || busType == "SD" || busType == "MMC" || busType == "IEEE1394";
}

struct SetupIdentity {
    std::string instanceId;
    std::string hardwareId;
    std::string manufacturer;
    std::string product;
};

std::wstring registryProperty(
    const HDEVINFO deviceSet,
    SP_DEVINFO_DATA& device,
    const DWORD property) {
    std::array<wchar_t, 2048> buffer{};
    DWORD dataType = 0;
    DWORD required = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(deviceSet, &device, property, &dataType,
            reinterpret_cast<PBYTE>(buffer.data()), static_cast<DWORD>(sizeof(buffer)), &required)) {
        return {};
    }
    return buffer.data();
}

std::optional<STORAGE_DEVICE_NUMBER> storageDeviceNumber(const std::wstring& path) {
    const HANDLE handle = CreateFileW(path.c_str(), 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return std::nullopt;
    STORAGE_DEVICE_NUMBER number{};
    DWORD returned = 0;
    const BOOL success = DeviceIoControl(handle, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0,
        &number, sizeof(number), &returned, nullptr);
    CloseHandle(handle);
    if (!success || returned < sizeof(number)) return std::nullopt;
    return number;
}

SetupIdentity querySetupIdentity(const std::wstring& mountRoot) {
    SetupIdentity result;
    if (mountRoot.size() < 2 || mountRoot[1] != L':') return result;
    const auto targetNumber = storageDeviceNumber(L"\\\\.\\" + mountRoot.substr(0, 2));
    if (!targetNumber) return result;

    const HDEVINFO deviceSet = SetupDiGetClassDevsW(
        &GUID_DEVINTERFACE_DISK, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (deviceSet == INVALID_HANDLE_VALUE) return result;
    for (DWORD index = 0;; ++index) {
        SP_DEVICE_INTERFACE_DATA interfaceData{};
        interfaceData.cbSize = sizeof(interfaceData);
        if (!SetupDiEnumDeviceInterfaces(deviceSet, nullptr, &GUID_DEVINTERFACE_DISK, index,
                &interfaceData)) {
            break;
        }
        DWORD required = 0;
        SetupDiGetDeviceInterfaceDetailW(
            deviceSet, &interfaceData, nullptr, 0, &required, nullptr);
        if (required == 0) continue;
        std::vector<std::byte> buffer(required);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA device{};
        device.cbSize = sizeof(device);
        if (!SetupDiGetDeviceInterfaceDetailW(deviceSet, &interfaceData, detail, required,
                nullptr, &device)) {
            continue;
        }
        const auto number = storageDeviceNumber(detail->DevicePath);
        if (!number || number->DeviceType != targetNumber->DeviceType ||
            number->DeviceNumber != targetNumber->DeviceNumber) {
            continue;
        }

        std::array<wchar_t, 2048> instance{};
        if (SetupDiGetDeviceInstanceIdW(deviceSet, &device, instance.data(),
                static_cast<DWORD>(instance.size()), nullptr)) {
            result.instanceId = utf8(instance.data());
        }
        result.hardwareId = utf8(registryProperty(deviceSet, device, SPDRP_HARDWAREID));
        result.manufacturer = utf8(registryProperty(deviceSet, device, SPDRP_MFG));
        result.product = utf8(registryProperty(deviceSet, device, SPDRP_FRIENDLYNAME));
        if (result.product.empty()) result.product = utf8(registryProperty(deviceSet, device, SPDRP_DEVICEDESC));
        break;
    }
    SetupDiDestroyDeviceInfoList(deviceSet);
    return result;
}

} // namespace

std::optional<VolumeInfo> WindowsVolumeInspector::inspect(const std::filesystem::path& root) const {
    std::array<wchar_t, 32'768> mountRoot{};
    if (!GetVolumePathNameW(root.c_str(), mountRoot.data(), static_cast<DWORD>(mountRoot.size()))) {
        return std::nullopt;
    }

    std::array<wchar_t, 261> label{};
    std::array<wchar_t, 261> fileSystem{};
    DWORD serialNumber = 0;
    DWORD maximumComponentLength = 0;
    DWORD flags = 0;
    if (!GetVolumeInformationW(mountRoot.data(), label.data(), static_cast<DWORD>(label.size()),
            &serialNumber, &maximumComponentLength, &flags,
            fileSystem.data(), static_cast<DWORD>(fileSystem.size()))) {
        return std::nullopt;
    }

    ULARGE_INTEGER available{};
    ULARGE_INTEGER capacity{};
    ULARGE_INTEGER freeBytes{};
    if (!GetDiskFreeSpaceExW(mountRoot.data(), &available, &capacity, &freeBytes)) return std::nullopt;

    std::array<wchar_t, 1024> volumeName{};
    const bool hasVolumeName = GetVolumeNameForVolumeMountPointW(
        mountRoot.data(), volumeName.data(), static_cast<DWORD>(volumeName.size())) != FALSE;

    VolumeInfo result;
    result.rootPath = mountRoot.data();
    result.label = utf8(label.data());
    result.fileSystem = utf8(fileSystem.data());
    result.busType = queryBusType(mountRoot.data());
    const auto setupIdentity = querySetupIdentity(mountRoot.data());
    result.deviceInstanceId = setupIdentity.instanceId;
    result.hardwareId = setupIdentity.hardwareId;
    result.deviceManufacturer = setupIdentity.manufacturer;
    result.deviceProduct = setupIdentity.product;
    result.capacityBytes = capacity.QuadPart;
    result.freeBytes = freeBytes.QuadPart;
    const auto driveType = GetDriveTypeW(mountRoot.data());
    result.removable = driveType == DRIVE_REMOVABLE || removableBus(result.busType);
    if (hasVolumeName) {
        result.stableId = utf8(volumeName.data());
    } else {
        std::ostringstream fallback;
        fallback << "volume-" << std::hex << std::setfill('0') << std::setw(8) << serialNumber;
        result.stableId = fallback.str();
    }
    return result;
}

std::vector<VolumeInfo> WindowsVolumeInspector::enumerateMountedVolumes() const {
    const DWORD required = GetLogicalDriveStringsW(0, nullptr);
    if (required == 0) return {};
    std::vector<wchar_t> drives(static_cast<std::size_t>(required) + 1U, L'\0');
    if (GetLogicalDriveStringsW(required, drives.data()) == 0) return {};

    std::vector<VolumeInfo> result;
    const wchar_t* cursor = drives.data();
    while (*cursor != L'\0') {
        if (auto volume = inspect(cursor)) result.push_back(std::move(*volume));
        cursor += std::wcslen(cursor) + 1;
    }
    return result;
}

} // namespace cardingest
