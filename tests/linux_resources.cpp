#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include "systemResourcesHandler.h"

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const bool amd = app.arguments().contains(QStringLiteral("amd"));
    const bool unavailable = app.arguments().contains(QStringLiteral("unavailable"));
    if (unavailable || amd) qputenv("TEST_NVML_UNAVAILABLE", "1");

    // Fake sysfs: an AMD discrete GPU (card1) next to an AMD iGPU with less VRAM (card0) and a connector entry
    QTemporaryDir sysfs;
    if (amd) {
        const auto write = [&](const QString& path, const QByteArray& data) {
            QDir().mkpath(QFileInfo(sysfs.filePath(path)).path());
            QFile file(sysfs.filePath(path));
            file.open(QIODevice::WriteOnly);
            file.write(data);
        };
        write("class/drm/card0/device/vendor", "0x1002\n");
        write("class/drm/card0/device/mem_info_vram_total", "536870912\n");
        write("class/drm/card0/device/mem_info_vram_used", "0\n");
        write("class/drm/card1/device/vendor", "0x1002\n");
        write("class/drm/card1/device/mem_info_vram_total", "17179869184\n");
        write("class/drm/card1/device/mem_info_vram_used", "4294967296\n");
        write("class/drm/card1/device/hwmon/hwmon3/temp1_label", "edge\n");
        write("class/drm/card1/device/hwmon/hwmon3/temp1_input", "54000\n");
        write("class/drm/card1/device/hwmon/hwmon3/temp2_label", "junction\n");
        write("class/drm/card1/device/hwmon/hwmon3/temp2_input", "71000\n");
        write("class/drm/card1-DP-1/device/vendor", "0x1002\n");
    }
    qputenv("SEAMEN_SYSFS_ROOT", sysfs.path().toUtf8());

    SystemResourcesHandler handler;
    SystemResourcesHandler::systemResources totals;
    SystemResourcesHandler::systemResourceUsage usage;
    int totalSignals = 0, usageSignals = 0, notifications = 0;
    QObject::connect(&handler, &SystemResourcesHandler::updateSystemResources,
                     [&](auto value) { totals = value; ++totalSignals; });
    QObject::connect(&handler, &SystemResourcesHandler::updateSystemResourceUsage,
                     [&](auto value) { usage = value; ++usageSignals; });
    QObject::connect(&handler, &SystemResourcesHandler::notifyUser,
                     [&](const QString& message, auto, auto) {
                         if (message.startsWith(QStringLiteral("VRAM"))) ++notifications;
                     });
    handler.startSystemResourcesProcessing();
    handler.processSystemResources();
    const bool validRam = totals.systemRam > 0 && usage.ramUsage >= 0 && usage.ramUsage <= totals.systemRam;
    const bool validGpu = amd
        ? totals.systemVram == 16 && usage.vramUsage == 4 && usage.gpuTemperature == 54
        : unavailable
        ? totals.systemVram < 0 && usage.vramUsage < 0 && usage.gpuTemperature < 0
        : totals.systemVram == 8 && usage.vramUsage == 3 && usage.gpuTemperature == 67;
    if (totalSignals != 1 || usageSignals != 1 || !validRam || !validGpu || notifications != 0) {
        qCritical() << "Invalid Linux resource metrics" << totalSignals << usageSignals
                    << totals.systemRam << usage.ramUsage << totals.systemVram
                    << usage.vramUsage << usage.gpuTemperature << notifications;
        return 1;
    }
    return 0;
}
