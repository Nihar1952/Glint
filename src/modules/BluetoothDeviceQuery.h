#pragma once
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <string>

namespace BluetoothDeviceQuery {

inline std::wstring findFirstDeviceName(winrt::hstring const& aqs) {
    try {
        using namespace winrt::Windows::Devices::Enumeration;
        auto props = winrt::single_threaded_vector<winrt::hstring>({
            L"System.ItemNameDisplay"
        });
        auto devices = DeviceInformation::FindAllAsync(aqs, props).get();
        for (auto const& dev : devices) {
            std::wstring name(dev.Name().c_str());
            if (!name.empty()) {
                return name;
            }
        }
    } catch (...) {}
    return L"";
}

inline std::wstring queryConnectedDeviceName() {
    using namespace winrt::Windows::Devices::Bluetooth;

    // 1. Classic Bluetooth AEP connected selector
    constexpr const wchar_t* kClassicAep =
        L"System.Devices.Aep.ProtocolId:=\"{e0cbf06c-cd8b-4647-bb8a-263b43f0f974}\" "
        L"AND System.Devices.Aep.IsConnected:=System.StructuredQueryType.Boolean#True";
    if (auto name = findFirstDeviceName(kClassicAep); !name.empty()) {
        return name;
    }

    // 2. BluetoothDevice connected selector (covers audio/headset profiles)
    try {
        if (auto name = findFirstDeviceName(
                BluetoothDevice::GetDeviceSelectorFromConnectionStatus(BluetoothConnectionStatus::Connected));
            !name.empty()) {
            return name;
        }
    } catch (...) {}

    // 3. Bluetooth LE AEP connected selector
    constexpr const wchar_t* kBleAep =
        L"System.Devices.Aep.ProtocolId:=\"{bb7bb05e-5972-42b5-94fc-76eaa7084d49}\" "
        L"AND System.Devices.Aep.IsConnected:=System.StructuredQueryType.Boolean#True";
    if (auto name = findFirstDeviceName(kBleAep); !name.empty()) {
        return name;
    }

    // 4. BluetoothLEDevice connected selector
    try {
        if (auto name = findFirstDeviceName(
                BluetoothLEDevice::GetDeviceSelectorFromConnectionStatus(BluetoothConnectionStatus::Connected));
            !name.empty()) {
            return name;
        }
    } catch (...) {}

    return L"";
}

} // namespace BluetoothDeviceQuery
