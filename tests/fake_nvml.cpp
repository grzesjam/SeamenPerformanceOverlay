#include <cstdlib>

extern "C" {
struct MemoryInfo {
    unsigned long long total;
    unsigned long long free;
    unsigned long long used;
};

int nvmlInit_v2() { return std::getenv("TEST_NVML_UNAVAILABLE") ? 1 : 0; }
int nvmlShutdown() { return 0; }
int nvmlDeviceGetHandleByIndex_v2(unsigned int index, void** device) {
    if (index != 0) return 1;
    static int fakeDevice;
    *device = &fakeDevice;
    return 0;
}
int nvmlDeviceGetMemoryInfo(void*, MemoryInfo* info) {
    constexpr unsigned long long gib = 1024ULL * 1024 * 1024;
    *info = {8 * gib, 5 * gib, 3 * gib};
    return 0;
}
int nvmlDeviceGetTemperature(void*, unsigned int sensor, unsigned int* temperature) {
    if (sensor != 0) return 1;
    *temperature = 67;
    return 0;
}
}
