#pragma once

#include <QByteArray>
#include <QtGlobal>

namespace RendererPolicy {

struct Environment {
    QByteArray glxVendor;
    QByteArray waylandDisplay;
    QByteArray qpaPlatform;
    QByteArray qtQuickBackend;
    QByteArray qsgRhiBackend;
    bool glxAlreadyCleaned = false;
};

struct Display {
    qreal refreshRateHz = 60.0;
    int physicalWidth = 0;
    int physicalHeight = 0;
    qreal devicePixelRatio = 1.0;
};

// Returns true when running on Wayland with __GLX_VENDOR_LIBRARY_NAME set.
// Qt on Wayland uses EGL, never GLX, so libGLX's eager constructor load of
// vendor libraries (e.g. libnvidia-gpucomp + libnvidia-glcore, ~36-40 MB RSS)
// is pure waste.
bool shouldCleanGlxVendor(const Environment &env);

// Returns true when Omawrite should default to Qt Quick's software scene graph
// to avoid loading the full GPU/EGL/LLVM driver stack (~40-120 MB RSS).
// Always defers to explicit QT_QUICK_BACKEND / QSG_RHI_BACKEND overrides, and
// preserves GPU RHI on high-RAM systems with high-refresh (>75 Hz), >5 MP
// (4K/Retina), or fractional-DPI screens.
bool shouldUseSoftwareRenderer(const Environment &env, quint64 totalRamBytes,
                               const Display &display);

quint64 systemTotalMemoryBytes();

} // namespace RendererPolicy
