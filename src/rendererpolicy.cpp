#include "rendererpolicy.h"

#include <cmath>

#if defined(Q_OS_UNIX)
#include <unistd.h>
#endif

namespace RendererPolicy {

namespace {

constexpr quint64 kLowRamThresholdBytes = 8ULL * 1024 * 1024 * 1024;
constexpr qint64 kStandardPixelCeiling = 5'000'000;
constexpr qreal kStandardRefreshCeilingHz = 75.0;

bool prefersWaylandPlatform(const QByteArray &platformSpec) {
    const QByteArray trimmed = platformSpec.trimmed();
    if (trimmed.isEmpty())
        return true;

    const int sep = trimmed.indexOf(';');
    const QByteArray first = (sep >= 0 ? trimmed.left(sep) : trimmed).trimmed().toLower();
    return first == "wayland" || first == "wayland-egl";
}

bool isStandardDisplay(const Display &display) {
    const bool integerScale = display.devicePixelRatio <= 0.0
        || std::abs(display.devicePixelRatio - std::round(display.devicePixelRatio)) < 1e-3;
    const bool standardRefresh = display.refreshRateHz <= 0.0
        || display.refreshRateHz <= kStandardRefreshCeilingHz;
    const qint64 physicalPixels = qint64(display.physicalWidth) * qint64(display.physicalHeight);
    const bool standardResolution = physicalPixels <= 0 || physicalPixels <= kStandardPixelCeiling;

    return integerScale && standardRefresh && standardResolution;
}

} // namespace

QByteArray platformArgument(int argc, char *argv[]) {
    for (int i = 1; i < argc; ++i) {
        const QByteArray arg(argv[i]);
        if (arg == "--")
            break;
        if ((arg == "-platform" || arg == "--platform") && i + 1 < argc)
            return QByteArray(argv[i + 1]);
        if (arg.startsWith("-platform="))
            return arg.mid(sizeof("-platform=") - 1);
        if (arg.startsWith("--platform="))
            return arg.mid(sizeof("--platform=") - 1);
    }
    return {};
}

bool shouldCleanGlxVendor(const Environment &env) {
    if (env.glxAlreadyCleaned || env.glxVendor.isEmpty() || env.waylandDisplay.isEmpty())
        return false;
    const QByteArray effectivePlatform = !env.cliPlatform.isEmpty() ? env.cliPlatform : env.qpaPlatform;
    return prefersWaylandPlatform(effectivePlatform);
}

bool shouldUseSoftwareRenderer(const Environment &env, quint64 totalRamBytes,
                               const QList<Display> &displays) {
    if (!env.qtQuickBackend.isEmpty() || !env.qsgRhiBackend.isEmpty())
        return false;

    if (totalRamBytes > 0 && totalRamBytes <= kLowRamThresholdBytes)
        return true;

    for (const Display &display : displays) {
        if (!isStandardDisplay(display))
            return false;
    }
    return true;
}

quint64 systemTotalMemoryBytes() {
#if defined(Q_OS_UNIX) && defined(_SC_PHYS_PAGES) && defined(_SC_PAGE_SIZE)
    const long pages = sysconf(_SC_PHYS_PAGES);
    const long pageSize = sysconf(_SC_PAGE_SIZE);
    if (pages > 0 && pageSize > 0)
        return quint64(pages) * quint64(pageSize);
#endif
    return 0;
}

} // namespace RendererPolicy
