/*
Copyright (C) 2026 Jorn ten Kate, The Seamen

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/

#include "systemResourcesHandler.h"
#include <QLibrary>

#include "steamvrcontrol/steamvrlogic.h"

#ifdef _WIN32
SystemResourcesHandler::SystemResourcesHandler(QObject* parent):
    QObject(parent),
    m_pdhQuery(nullptr),
    m_vramCounter(nullptr)
{
    getSystemTotalVram();
    getSystemTotalRam();

    if (PdhOpenQuery(nullptr, 0, &m_pdhQuery) == ERROR_SUCCESS) {
        if (PdhAddEnglishCounterA(m_pdhQuery, "\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &m_vramCounter) != ERROR_SUCCESS) {
            PdhCloseQuery(m_pdhQuery);
            m_pdhQuery = nullptr;
            m_vramCounter = nullptr;
        } else {
            PdhCollectQueryData(m_pdhQuery);
        }
    }
}

SystemResourcesHandler::~SystemResourcesHandler() {
    // Clean up the PDH query when the handler is destroyed
    if (m_pdhQuery) {
        PdhCloseQuery(m_pdhQuery);
        m_pdhQuery = nullptr;
    }
}

void SystemResourcesHandler::getSystemTotalRam() {
    MEMORYSTATUSEX memInfo;
    memInfo.dwLength = sizeof(MEMORYSTATUSEX);
    if (GlobalMemoryStatusEx(&memInfo)) {
        m_systemResources.systemRam = static_cast<float>(memInfo.ullTotalPhys) / (1024.0f * 1024.0f * 1024.0f);
    }
}

void SystemResourcesHandler::getSystemTotalVram() {
    IDXGIFactory* factory = nullptr;

    // Create the DXGI Factory
    if (SUCCEEDED(CreateDXGIFactory(__uuidof(IDXGIFactory), (void**)&factory))) {
        IDXGIAdapter* adapter = nullptr;

        // Index 0 is typically the primary display adapter
        if (SUCCEEDED(factory->EnumAdapters(0, &adapter))) {
            DXGI_ADAPTER_DESC desc;
            if (SUCCEEDED(adapter->GetDesc(&desc))) {
                // Convert from Bytes to GB.
                m_systemResources.systemVram = static_cast<float>(desc.DedicatedVideoMemory) / (1024.0f * 1024.0f * 1024.0f);
                std::cout << "System total VRAM: " << m_systemResources.systemVram << " GB" << std::endl;
            }
            adapter->Release();
        }
        factory->Release();
    }
}

void SystemResourcesHandler::getSystemRamUsage() {
    MEMORYSTATUSEX memInfo;
    memInfo.dwLength = sizeof(MEMORYSTATUSEX);
    if (GlobalMemoryStatusEx(&memInfo)) {
        m_systemResourceUsage.ramUsage = static_cast<float>(memInfo.ullTotalPhys - memInfo.ullAvailPhys) / (1024.0f * 1024.0f * 1024.0f);
    }
}

void SystemResourcesHandler::getSystemVramUsage() {
    // Ensure PDH initialized successfully before attempting to collect
    if (!m_pdhQuery || !m_vramCounter) return;

    // Only collect and format the data in the hot loop
    PdhCollectQueryData(m_pdhQuery);

    DWORD bufferSize = 0;
    DWORD itemCount = 0;

    // First call to get the required buffer size.
    PDH_STATUS status = PdhGetFormattedCounterArrayA(m_vramCounter, PDH_FMT_LARGE, &bufferSize, &itemCount, nullptr);

    int retries = 3;

    while ((status == static_cast<PDH_STATUS>(PDH_MORE_DATA) || status == ERROR_SUCCESS) && bufferSize > 0 && retries > 0) {
        std::vector<BYTE> buffer(bufferSize);
        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_A*>(buffer.data());

        // Second call to actually get the data
        status = PdhGetFormattedCounterArrayA(m_vramCounter, PDH_FMT_LARGE, &bufferSize, &itemCount, items);

        if (status == ERROR_SUCCESS) {
            LONGLONG totalBytes = 0;
            for (DWORD i = 0; i < itemCount; i++) {
                if (items[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || items[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA) {
                    totalBytes += items[i].FmtValue.largeValue;
                }
            }
            m_systemResourceUsage.vramUsage = static_cast<float>(totalBytes) / (1024.0f * 1024.0f * 1024.0f);
            break;
        }
        else if (status != static_cast<PDH_STATUS>(PDH_MORE_DATA)) {
            break;
        }

        retries--;
    }
}

void SystemResourcesHandler::getSystemGpuTemperature() {
    m_systemResourceUsage.gpuTemperature = -1;

    // WDDM exposes the same temperature query for every GPU.
    struct OpenAdapterFromLuid {
        LUID AdapterLuid;
        UINT hAdapter;
    };
    struct CloseAdapter {
        UINT hAdapter;
    };
    struct QueryAdapterInfo {
        UINT hAdapter;
        UINT Type;
        void* pPrivateDriverData;
        UINT PrivateDriverDataSize;
    };
    struct AdapterPerfData {
        UINT PhysicalAdapterIndex;
        alignas(8) ULONGLONG MemoryFrequency;
        alignas(8) ULONGLONG MaxMemoryFrequency;
        alignas(8) ULONGLONG MaxMemoryFrequencyOC;
        alignas(8) ULONGLONG MemoryBandwidth;
        alignas(8) ULONGLONG PCIEBandwidth;
        ULONG FanRPM;
        ULONG Power;
        ULONG Temperature;
        UCHAR PowerStateOverride;
    };
    static_assert(sizeof(AdapterPerfData) == 64);
    constexpr UINT KMTQAITYPE_ADAPTERPERFDATA = 62;

    static const auto openAdapter = reinterpret_cast<LONG (WINAPI*)(OpenAdapterFromLuid*)>(
        QLibrary::resolve(QStringLiteral("gdi32"), "D3DKMTOpenAdapterFromLuid"));
    static const auto queryAdapter = reinterpret_cast<LONG (WINAPI*)(const QueryAdapterInfo*)>(
        QLibrary::resolve(QStringLiteral("gdi32"), "D3DKMTQueryAdapterInfo"));
    static const auto closeAdapter = reinterpret_cast<LONG (WINAPI*)(const CloseAdapter*)>(
        QLibrary::resolve(QStringLiteral("gdi32"), "D3DKMTCloseAdapter"));
    if (!openAdapter || !queryAdapter || !closeAdapter) return;

    // Match the GPU used by SteamVR, including systems with multiple GPUs.
    int32_t adapterIndex = 0;
    if (vr::VRSystem()) vr::VRSystem()->GetDXGIOutputInfo(&adapterIndex);
    if (adapterIndex < 0) return;

    IDXGIFactory* factory = nullptr;
    if (FAILED(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void**>(&factory)))) return;

    IDXGIAdapter* adapter = nullptr;
    const HRESULT adapterResult = factory->EnumAdapters(static_cast<UINT>(adapterIndex), &adapter);
    factory->Release();
    if (FAILED(adapterResult)) return;

    DXGI_ADAPTER_DESC desc{};
    const HRESULT descResult = adapter->GetDesc(&desc);
    adapter->Release();
    if (FAILED(descResult)) return;

    OpenAdapterFromLuid openInfo{desc.AdapterLuid, 0};
    if (openAdapter(&openInfo) < 0) return;

    AdapterPerfData perfData{};
    QueryAdapterInfo queryInfo{openInfo.hAdapter, KMTQAITYPE_ADAPTERPERFDATA, &perfData, sizeof(perfData)};
    const LONG status = queryAdapter(&queryInfo);
    CloseAdapter closeInfo{openInfo.hAdapter};
    closeAdapter(&closeInfo);

    if (status >= 0 && perfData.Temperature > 0 && perfData.Temperature <= 2000) {
        m_systemResourceUsage.gpuTemperature = static_cast<int>((perfData.Temperature + 5) / 10);
    }
}
#else
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <fstream>
#include <sstream>

class NvidiaMetrics {
public:
    struct MemoryInfo {
        unsigned long long total;
        unsigned long long free;
        unsigned long long used;
    };
    using Device = void*;

    NvidiaMetrics() : library(QStringLiteral("nvidia-ml"), 1) {
        if (!library.load()) {
            qWarning() << "NVIDIA telemetry unavailable:" << library.errorString();
            return;
        }
        auto init = reinterpret_cast<int (*)()>(library.resolve("nvmlInit_v2"));
        shutdown = reinterpret_cast<int (*)()>(library.resolve("nvmlShutdown"));
        auto getDevice = reinterpret_cast<int (*)(unsigned int, Device*)>(library.resolve("nvmlDeviceGetHandleByIndex_v2"));
        getMemory = reinterpret_cast<int (*)(Device, MemoryInfo*)>(library.resolve("nvmlDeviceGetMemoryInfo"));
        getTemperature = reinterpret_cast<int (*)(Device, unsigned int, unsigned int*)>(library.resolve("nvmlDeviceGetTemperature"));
        if (!init || !shutdown || !getDevice || !getMemory || !getTemperature) {
            qWarning() << "NVIDIA telemetry unavailable: missing NVML functions";
            return;
        }
        if (init() != 0) {
            qWarning() << "NVIDIA telemetry unavailable: NVML initialization failed";
            return;
        }
        initialized = true;
        if (getDevice(0, &device) != 0) {
            qWarning() << "NVIDIA telemetry unavailable: cannot access GPU 0";
            device = nullptr;
        }
    }

    ~NvidiaMetrics() {
        if (initialized) shutdown();
    }

    bool memory(MemoryInfo& info) const {
        return device && getMemory(device, &info) == 0;
    }
    int temperature() const {
        unsigned int value = 0;
        return device && getTemperature(device, 0, &value) == 0 ? static_cast<int>(value) : -1;
    }

private:
    QLibrary library;
    Device device = nullptr;
    bool initialized = false;
    int (*shutdown)() = nullptr;
    int (*getMemory)(Device, MemoryInfo*) = nullptr;
    int (*getTemperature)(Device, unsigned int, unsigned int*) = nullptr;
};

// AMD GPUs using the amdgpu kernel driver expose VRAM and temperature through sysfs.
class AmdMetrics {
public:
    explicit AmdMetrics(const QString& sysfsRoot) {
        // Pick the AMD GPU with the most VRAM so a discrete card wins over an integrated one.
        QDir drm(sysfsRoot + QStringLiteral("/class/drm"));
        const QRegularExpression cardName(QStringLiteral("^card\\d+$"));
        unsigned long long bestVram = 0;
        for (const QString& card : drm.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            if (!cardName.match(card).hasMatch()) continue;
            const QString device = drm.filePath(card) + QStringLiteral("/device");
            unsigned long long vram = 0;
            if (readText(device + QStringLiteral("/vendor")) != QStringLiteral("0x1002")
                || !readNumber(device + QStringLiteral("/mem_info_vram_total"), vram)
                || vram <= bestVram) continue;
            bestVram = vram;
            devicePath = device;
        }
        if (devicePath.isEmpty()) return;

        QDir hwmon(devicePath + QStringLiteral("/hwmon"));
        for (const QString& entry : hwmon.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            const QString dir = hwmon.filePath(entry);
            for (int i = 1; i <= 3; ++i) {
                const QString input = dir + QStringLiteral("/temp%1_input").arg(i);
                if (!QFile::exists(input)) continue;
                // "edge" is the GPU core sensor, comparable to what NVML reports
                if (temperaturePath.isEmpty() || readText(dir + QStringLiteral("/temp%1_label").arg(i)) == QStringLiteral("edge"))
                    temperaturePath = input;
            }
            if (!temperaturePath.isEmpty()) break;
        }
        qInfo() << "Using AMD GPU telemetry from" << devicePath;
    }

    bool available() const { return !devicePath.isEmpty(); }

    bool memory(unsigned long long& total, unsigned long long& used) const {
        return available()
            && readNumber(devicePath + QStringLiteral("/mem_info_vram_total"), total)
            && readNumber(devicePath + QStringLiteral("/mem_info_vram_used"), used);
    }

    int temperature() const {
        unsigned long long milliCelsius = 0;
        return !temperaturePath.isEmpty() && readNumber(temperaturePath, milliCelsius)
            ? static_cast<int>(milliCelsius / 1000) : -1;
    }

private:
    static QString readText(const QString& path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? QString::fromLatin1(file.readAll()).trimmed() : QString();
    }
    static bool readNumber(const QString& path, unsigned long long& value) {
        bool ok = false;
        value = readText(path).toULongLong(&ok);
        return ok;
    }

    QString devicePath;
    QString temperaturePath;
};

namespace {
bool readMemory(float& total, float& used) {
    std::ifstream file("/proc/meminfo");
    if (!file) {
        qWarning() << "Cannot read /proc/meminfo";
        return false;
    }
    unsigned long long totalKiB = 0, availableKiB = 0;
    bool foundTotal = false, foundAvailable = false;
    std::string line;
    while (std::getline(file, line)) {
        std::istringstream entry(line);
        std::string key;
        unsigned long long value;
        if (!(entry >> key >> value)) continue;
        if (key == "MemTotal:") { totalKiB = value; foundTotal = true; }
        if (key == "MemAvailable:") { availableKiB = value; foundAvailable = true; }
        if (foundTotal && foundAvailable) break;
    }
    if (!foundTotal || !foundAvailable || availableKiB > totalKiB) {
        qWarning() << "Invalid or incomplete /proc/meminfo";
        return false;
    }
    total = static_cast<float>(totalKiB) / (1024.0f * 1024.0f);
    used = static_cast<float>(totalKiB - availableKiB) / (1024.0f * 1024.0f);
    return true;
}
}

SystemResourcesHandler::SystemResourcesHandler(QObject* parent)
    : QObject(parent), m_nvidiaMetrics(std::make_unique<NvidiaMetrics>()),
      m_amdMetrics(std::make_unique<AmdMetrics>(qEnvironmentVariable("SEAMEN_SYSFS_ROOT", QStringLiteral("/sys")))) {
    m_systemResources.systemVram = -1;
    m_systemResourceUsage.vramUsage = -1;
    getSystemTotalVram();
    getSystemTotalRam();
}

SystemResourcesHandler::~SystemResourcesHandler() = default;

void SystemResourcesHandler::getSystemTotalRam() {
    readMemory(m_systemResources.systemRam, m_systemResourceUsage.ramUsage);
}

void SystemResourcesHandler::getSystemRamUsage() {
    readMemory(m_systemResources.systemRam, m_systemResourceUsage.ramUsage);
}

namespace {
bool readGpuMemory(const NvidiaMetrics& nvidia, const AmdMetrics& amd, float& total, float& used) {
    constexpr float GiB = 1024.0f * 1024.0f * 1024.0f;
    NvidiaMetrics::MemoryInfo info{};
    unsigned long long amdTotal = 0, amdUsed = 0;
    if (nvidia.memory(info)) {
        total = static_cast<float>(info.total) / GiB;
        used = static_cast<float>(info.used) / GiB;
    } else if (amd.memory(amdTotal, amdUsed)) {
        total = static_cast<float>(amdTotal) / GiB;
        used = static_cast<float>(amdUsed) / GiB;
    } else {
        return false;
    }
    return true;
}
}

void SystemResourcesHandler::getSystemTotalVram() {
    float used = 0;
    readGpuMemory(*m_nvidiaMetrics, *m_amdMetrics, m_systemResources.systemVram, used);
}

void SystemResourcesHandler::getSystemVramUsage() {
    if (!readGpuMemory(*m_nvidiaMetrics, *m_amdMetrics, m_systemResources.systemVram, m_systemResourceUsage.vramUsage))
        m_systemResourceUsage.vramUsage = -1;
}

void SystemResourcesHandler::getSystemGpuTemperature() {
    int temperature = m_nvidiaMetrics->temperature();
    if (temperature < 0) temperature = m_amdMetrics->temperature();
    m_systemResourceUsage.gpuTemperature = temperature;
}
#endif

void SystemResourcesHandler::startSystemResourcesProcessing() {
    if (!m_pUpdateTimer) {
        m_pUpdateTimer = new QTimer(this);

        // As the interval is 2 seconds there is no need to waste resources on a precise timer
        m_pUpdateTimer->setTimerType(Qt::VeryCoarseTimer);

        connect(m_pUpdateTimer, &QTimer::timeout, this, &SystemResourcesHandler::processSystemResources);

        emit updateSystemResources(m_systemResources);

        m_pUpdateTimer->start(UI_UPDATE_INTERVAL_MS);

        std::cout << "System resources timer started on thread: " << QThread::currentThreadId() << std::endl;
    }
}

void SystemResourcesHandler::processSystemResources() {
    getSystemRamUsage();
    getSystemVramUsage();
    getSystemGpuTemperature();
    if (m_systemResources.systemVram > 0 && m_systemResourceUsage.vramUsage >= 0 && m_systemResources.systemVram - m_systemResourceUsage.vramUsage < 0.5 && !m_vramWarningTriggered) {
        emit notifyUser("VRAM is almost full. - Prevent performance degradation, lower "
                            "render resolution, texture settings, or hide avatars.", SteamVRLogic::notificationType::alert, vr::k_unTrackedDeviceIndexInvalid);
        m_vramWarningTriggered = true;
    }
    else if (m_systemResources.systemVram - m_systemResourceUsage.vramUsage > 0.5 && m_vramWarningTriggered) m_vramWarningTriggered = false;

    if (m_systemResources.systemRam > 0 && m_systemResources.systemRam - m_systemResourceUsage.ramUsage < 0.5 && !m_ramWarningTriggered) {
        emit notifyUser("RAM is almost full. - Prevent performance degradation, close "
                            "background apps such as browsers, Discord, etc.", SteamVRLogic::notificationType::alert, vr::k_unTrackedDeviceIndexInvalid);
        m_ramWarningTriggered = true;
    }
    else if (m_systemResources.systemRam - m_systemResourceUsage.ramUsage > 0.5 && m_ramWarningTriggered) m_ramWarningTriggered = false;

    emit updateSystemResourceUsage(m_systemResourceUsage);
}
