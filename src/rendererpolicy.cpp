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

bool prefersWaylandPlatform(const QByteArray &qpaPlatform) {
    const QByteArray trimmed = qpaPlatform.trimmed();
    if (trimmed.isEmpty())
        return true;

    const int sep = trimmed.indexOf(';');
    const QByteArray first = (sep >= 0 ? trimmed.left(sep) : trimmed).trimmed().toLower();
    return first == "wayland" || first == "wayland-egl";
}

} // namespace

bool shouldCleanGlxVendor(const Environment &env) {
    if (env.glxAlreadyCleaned || env.glxVendor.isEmpty() || env.waylandDisplay.isEmpty())
        return false;
    return prefersWaylandPlatform(env.qpaPlatform);
}

bool shouldUseSoftwareRenderer(const Environment &env, quint64 totalRamBytes,
                               const Display &display) {
    if (!env.qtQuickBackend.isEmpty() || !env.qsgRhiBackend.isEmpty())
        return false;

    if (totalRamBytes > 0 && totalRamBytes <= kLowRamThresholdBytes)
        return true;

    const bool integerScale = display.devicePixelRatio <= 0.0
        || std::abs(display.devicePixelRatio - std::round(display.devicePixelRatio)) < 1e-3;
    const bool standardRefresh = display.refreshRateHz <= 0.0
        || display.refreshRateHz <= kStandardRefreshCeilingHz;
    const qint64 physicalPixels = qint64(display.physicalWidth) * qint64(display.physicalHeight);
    const bool standardResolution = physicalPixels <= 0 || physicalPixels <= kStandardPixelCeiling;

    return integerScale && standardRefresh && standardResolution;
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
