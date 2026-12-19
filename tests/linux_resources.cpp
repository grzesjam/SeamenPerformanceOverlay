#include <QCoreApplication>
#include <QDebug>
#include "systemResourcesHandler.h"

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const bool unavailable = app.arguments().contains(QStringLiteral("unavailable"));
    if (unavailable) qputenv("TEST_NVML_UNAVAILABLE", "1");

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
    const bool validGpu = unavailable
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
