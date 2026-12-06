#include "overlaymenubutton.h"
#include "uifont.h"

#include <QGuiApplication>
#include <QScreen>
#include <QPainterPath>
#include <QLocale>
#include <QStyleHints>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QInputDevice>
#endif

#ifdef Q_OS_DARWIN
#include "overlayeventmonitor_mac.h"
#endif

#ifdef HAVE_LINUX_DISPLAY_EVENT_MONITOR
#include "overlayeventmonitor_linux.h"
#endif

#ifdef Q_OS_WIN32
#include <windows.h>
#include <commctrl.h>
#endif

namespace {
QPoint interactionPosition(QMouseEvent* event, const QWindow* window, OverlayWindowMode windowMode)
{
    if (OverlayWindowPolicy::usesParentCoordinates(windowMode)) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        return window->position() + event->position().toPoint();
#else
        return window->position() + event->pos();
#endif
    }

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->globalPosition().toPoint();
#else
    return event->globalPos();
#endif
}

bool mouseEventComesFromTouch(QMouseEvent* event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->pointingDevice() &&
           event->pointingDevice()->type() == QInputDevice::DeviceType::TouchScreen;
#else
    return event->source() != Qt::MouseEventNotSynthesized;
#endif
}
}

#ifdef Q_OS_WIN32
struct OverlayMenuButton::NativeEventMonitor
{
    using SetWindowSubclassFn = BOOL (WINAPI *)(HWND, SUBCLASSPROC, UINT_PTR, DWORD_PTR);
    using RemoveWindowSubclassFn = BOOL (WINAPI *)(HWND, SUBCLASSPROC, UINT_PTR);
    using DefSubclassProcFn = LRESULT (WINAPI *)(HWND, UINT, WPARAM, LPARAM);

    struct SubclassApis
    {
        SubclassApis()
        {
            module = LoadLibraryW(L"comctl32.dll");
            if (!module) {
                return;
            }
            setWindowSubclass = reinterpret_cast<SetWindowSubclassFn>(
                    GetProcAddress(module, "SetWindowSubclass"));
            removeWindowSubclass = reinterpret_cast<RemoveWindowSubclassFn>(
                    GetProcAddress(module, "RemoveWindowSubclass"));
            defSubclassProc = reinterpret_cast<DefSubclassProcFn>(
                    GetProcAddress(module, "DefSubclassProc"));
        }

        bool available() const
        {
            return setWindowSubclass && removeWindowSubclass && defSubclassProc;
        }

        HMODULE module = nullptr;
        SetWindowSubclassFn setWindowSubclass = nullptr;
        RemoveWindowSubclassFn removeWindowSubclass = nullptr;
        DefSubclassProcFn defSubclassProc = nullptr;
    };

    explicit NativeEventMonitor(OverlayMenuButton* owner) : owner(owner) {}

    ~NativeEventMonitor()
    {
        detach();
    }

    static SubclassApis& apis()
    {
        static SubclassApis value;
        return value;
    }

    static bool shouldWakeForMessage(UINT message)
    {
        if ((message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) ||
                (message >= 0x0241 && message <= 0x0253)) {
            return true;
        }

        switch (message) {
        case WM_MOUSEHOVER:
        case WM_MOUSELEAVE:
        case WM_NCMOUSEMOVE:
        case WM_NCMOUSEHOVER:
        case WM_NCMOUSELEAVE:
        case WM_CAPTURECHANGED:
        case WM_TOUCH:
        case WM_GESTURE:
        case WM_GESTURENOTIFY:
        case WM_PAINT:
        case WM_SHOWWINDOW:
        case WM_WINDOWPOSCHANGED:
        case WM_DPICHANGED:
            return true;
        default:
            return false;
        }
    }

    static LRESULT CALLBACK subclassProc(HWND hwnd, UINT message,
                                         WPARAM wParam, LPARAM lParam,
                                         UINT_PTR, DWORD_PTR refData)
    {
        auto* monitor = reinterpret_cast<NativeEventMonitor*>(refData);
        if (monitor && monitor->owner && shouldWakeForMessage(message)) {
            monitor->owner->requestEventProcessing();
        }

        if (message == WM_NCDESTROY && monitor) {
            monitor->hwnd = nullptr;
        }

        return apis().defSubclassProc(hwnd, message, wParam, lParam);
    }

    bool attach(HWND newHwnd)
    {
        if (hwnd == newHwnd && hwnd != nullptr) {
            return true;
        }

        detach();
        if (!newHwnd || !apis().available()) {
            return false;
        }

        if (!apis().setWindowSubclass(newHwnd, subclassProc, kSubclassId,
                                      reinterpret_cast<DWORD_PTR>(this))) {
            return false;
        }

        hwnd = newHwnd;
        return true;
    }

    void detach()
    {
        if (hwnd && apis().available()) {
            apis().removeWindowSubclass(hwnd, subclassProc, kSubclassId);
        }
        hwnd = nullptr;
    }

    bool isAttached() const { return hwnd != nullptr; }

    static constexpr UINT_PTR kSubclassId = 0x4D4C4F42; // "MLOB"
    OverlayMenuButton* owner;
    HWND hwnd = nullptr;
};
#endif

OverlayMenuButton::OverlayMenuButton(QWindow* parent, OverlayWindowMode windowMode)
    : OverlayRasterWindow(parent, windowMode), m_Hovered(false), m_ButtonVisible(false),
      m_Dragging(false), m_InputSource(InputSource::None), m_TouchPointId(-1),
      m_NormalizedPosition(m_PositionStore.load()), m_WindowMode(windowMode)
{
    Q_ASSERT(m_WindowMode != OverlayWindowMode::WaylandSubsurface || parent != nullptr);
    setFlags(OverlayWindowPolicy::flags(m_WindowMode));

    QSurfaceFormat fmt;
    fmt.setAlphaBufferSize(8);
    setFormat(fmt);

    m_PosAnim = new QVariantAnimation(this);
    m_PosAnim->setDuration(160);
    m_PosAnim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_PosAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant& val) {
        setPosition(val.toPoint());
    });
    m_IdleTimer.start();

    setOpacity(idleOpacity());
}

void OverlayMenuButton::setFullscreenState(bool isFullscreen)
{
    if (m_IsFullscreen == isFullscreen) {
        return;
    }
    m_IsFullscreen = isFullscreen;
    m_Tucked = false;
    if (m_PosAnim) {
        m_PosAnim->stop();
    }
    m_IdleTimer.restart();
    if (!m_Hovered) {
        setOpacity(idleOpacity());
    }
    if (m_ParentGeometry.isValid()) {
        repositionTo(m_ParentGeometry.x(), m_ParentGeometry.y(),
                     m_ParentGeometry.width(), m_ParentGeometry.height());
    }
    requestButtonUpdate();
}

void OverlayMenuButton::updateLiveTelemetry(int rttMs, int fps)
{
    const int clampedRtt = qMax(0, rttMs);
    const int clampedFps = qMax(0, fps);
    if (m_LiveRttMs == clampedRtt && m_LiveFps == clampedFps) {
        return;
    }
    m_LiveRttMs = clampedRtt;
    m_LiveFps = clampedFps;
    if (m_ButtonVisible.load(std::memory_order_acquire)) {
        requestButtonUpdate();
    }
}

void OverlayMenuButton::setViewOnlyState(bool viewOnly)
{
    if (m_ViewOnlyMode == viewOnly) {
        return;
    }
    m_ViewOnlyMode = viewOnly;
    if (m_ButtonVisible.load(std::memory_order_acquire)) {
        requestButtonUpdate();
    }
}

void OverlayMenuButton::setAutoTuckEnabled(bool enabled)
{
    if (m_AutoTuckEnabled == enabled) {
        return;
    }
    m_AutoTuckEnabled = enabled;
    if (!enabled && m_Tucked) {
        setTuckedState(false);
    }
    m_IdleTimer.restart();
}

QPoint OverlayMenuButton::computeTuckedPosition(const QPoint& basePos) const
{
    if (!m_ParentGeometry.isValid()) {
        return basePos;
    }
    const int leftDist = basePos.x() - m_ParentGeometry.left();
    const int rightDist = m_ParentGeometry.right() - (basePos.x() + kPillWidth);
    const int topDist = basePos.y() - m_ParentGeometry.top();

    // Docked to left edge: slide left leaving 46px signal/grip tab inside screen
    if (leftDist <= 18 && leftDist < topDist + 8) {
        return QPoint(m_ParentGeometry.left() - (kPillWidth - 46), basePos.y());
    }
    // Docked to right edge: slide right leaving 46px signal/grip tab inside screen
    if (rightDist <= 18 && rightDist < topDist + 8) {
        return QPoint(m_ParentGeometry.right() - 46, basePos.y());
    }
    // Docked to top edge: gently tuck 10px upward so pill stays slim and unobtrusive
    if (topDist <= 18) {
        return QPoint(basePos.x(), m_ParentGeometry.top() - 10);
    }
    return basePos;
}

void OverlayMenuButton::setTuckedState(bool tucked)
{
    if (m_Tucked == tucked) {
        return;
    }
    m_Tucked = tucked;
    const QPoint targetPos = tucked ? computeTuckedPosition(m_UntuckedPosition) : m_UntuckedPosition;
    if (m_PosAnim) {
        m_PosAnim->stop();
        if (position() != targetPos && isExposed()) {
            m_PosAnim->setStartValue(position());
            m_PosAnim->setEndValue(targetPos);
            m_PosAnim->start();
        } else {
            setPosition(targetPos);
        }
    } else {
        setPosition(targetPos);
    }
    setOpacity(m_Hovered ? 0.98 : idleOpacity());
    requestButtonUpdate();
}

void OverlayMenuButton::tickAutoTuck()
{
    if (!m_ButtonVisible.load(std::memory_order_acquire)) {
        return;
    }
    if (!m_IsFullscreen || !m_AutoTuckEnabled || m_Hovered || m_InputSource != InputSource::None) {
        if (m_Tucked) {
            setTuckedState(false);
        }
        return;
    }
    if (!m_Tucked && m_IdleTimer.isValid() && m_IdleTimer.elapsed() >= kFullscreenIdleTuckMs) {
        setTuckedState(true);
    }
}

OverlayMenuButton::HoverZone OverlayMenuButton::zoneAtLocalPos(const QPoint& localPos) const
{
    if (!QRect(0, 0, width(), height()).contains(localPos)) {
        return HoverZone::None;
    }
    return localPos.x() >= kDividerX ? HoverZone::QuickToggle : HoverZone::Menu;
}

OverlayMenuButton::~OverlayMenuButton()
{
#if defined(Q_OS_WIN32) || defined(Q_OS_DARWIN) || \
        defined(HAVE_LINUX_DISPLAY_EVENT_MONITOR)
    m_NativeEventMonitor.reset();
#endif
}

void OverlayMenuButton::setEventWakeCallback(EventWakeCallback cb)
{
    std::lock_guard<std::mutex> lock(m_EventWakeCallbackMutex);
    m_EventWakeCallback = std::move(cb);
}

bool OverlayMenuButton::needsEventProcessing() const
{
    if (!m_ButtonVisible.load(std::memory_order_acquire)) {
        return false;
    }

#if defined(Q_OS_WIN32) || defined(Q_OS_DARWIN) || \
        defined(HAVE_LINUX_DISPLAY_EVENT_MONITOR)
    // Keep pumping throughout a gesture even if the native monitor misses the
    // next motion/release. Only an idle button can rely on native wakeups.
    // If native monitoring is unavailable, retain continuous processing.
    return m_InputSource != InputSource::None ||
           (m_PosAnim && m_PosAnim->state() == QAbstractAnimation::Running) ||
           !m_NativeEventMonitor ||
           !m_NativeEventMonitor->isAttached() || m_EventWakeState.isPending();
#else
    return true;
#endif
}

void OverlayMenuButton::beginEventProcessing()
{
    m_EventWakeState.take();
}

void OverlayMenuButton::finishEventProcessing()
{
#ifdef HAVE_LINUX_DISPLAY_EVENT_MONITOR
    if (m_NativeEventMonitor) {
        m_NativeEventMonitor->finishEventProcessing();
    }
#endif
}

void OverlayMenuButton::requestEventProcessing()
{
    if (!m_ButtonVisible.load(std::memory_order_acquire)) {
        return;
    }

    if (m_EventWakeState.request()) {
        std::lock_guard<std::mutex> lock(m_EventWakeCallbackMutex);
        if (m_ButtonVisible.load(std::memory_order_acquire) && m_EventWakeCallback) {
            m_EventWakeCallback();
        }
    }
}

void OverlayMenuButton::requestButtonUpdate()
{
    requestEventProcessing();
    requestUpdate();
}

#if defined(Q_OS_WIN32) || defined(Q_OS_DARWIN) || \
        defined(HAVE_LINUX_DISPLAY_EVENT_MONITOR)
void OverlayMenuButton::ensureNativeEventMonitor()
{
    if (!m_NativeEventMonitor) {
#if defined(Q_OS_WIN32)
        m_NativeEventMonitor = std::make_unique<NativeEventMonitor>(this);
#elif defined(Q_OS_DARWIN)
        m_NativeEventMonitor = std::make_unique<MacOverlayEventMonitor>([this]() {
            requestEventProcessing();
        });
#elif defined(HAVE_LINUX_DISPLAY_EVENT_MONITOR)
        m_NativeEventMonitor = std::make_unique<LinuxDisplayEventMonitor>([this]() {
            requestEventProcessing();
        });
#endif
    }

#ifdef Q_OS_WIN32
    const auto nativeWindow = reinterpret_cast<HWND>(winId());
#elif defined(Q_OS_DARWIN)
    void* nativeWindow = reinterpret_cast<void*>(winId());
#elif defined(HAVE_LINUX_DISPLAY_EVENT_MONITOR)
    const auto nativeWindow = static_cast<std::uintptr_t>(winId());
#endif
    if (!m_NativeEventMonitor->attach(nativeWindow)) {
        qWarning("Failed to monitor native overlay button events; using continuous Qt event processing");
    }
}

void OverlayMenuButton::detachNativeEventMonitor()
{
    if (m_NativeEventMonitor) {
        m_NativeEventMonitor->detach();
    }
}
#endif

void OverlayMenuButton::repositionTo(int parentX, int parentY, int parentW, int parentH)
{
    const QRect newParentGeometry(parentX, parentY, parentW, parentH);
    const QRect previousParentGeometry = m_ParentGeometry;
    const QPoint previousPosition = position();
    m_ParentGeometry = newParentGeometry;

    const QSize size = capsuleSize();
    QPoint newPosition;
    if (m_InputSource != InputSource::None) {
        const QPoint parentTranslation = previousParentGeometry.isValid()
                ? m_ParentGeometry.topLeft() - previousParentGeometry.topLeft()
                : QPoint();
        newPosition = OverlayButtonPlacement::clamp(
                previousPosition + parentTranslation,
                m_ParentGeometry,
                size,
                kMargin);
        // Keep the active drag origin aligned with any parent movement or
        // resize so the next pointer event cannot jump back to stale bounds.
        m_WindowPositionAtPress += newPosition - previousPosition;
    }
    else if (m_NormalizedPosition) {
        newPosition = OverlayButtonPlacement::resolve(
                *m_NormalizedPosition,
                m_ParentGeometry,
                size,
                kMargin);
    }
    else {
        newPosition = OverlayButtonPlacement::defaultTopCenterPosition(
                m_ParentGeometry, size, kMargin);
    }

    m_UntuckedPosition = clampToParent(newPosition);
    m_Tucked = false;
    if (m_PosAnim) {
        m_PosAnim->stop();
    }
    setGeometry(QRect(m_UntuckedPosition, size));
    m_IdleTimer.restart();
    if (m_ButtonVisible.load(std::memory_order_acquire)) {
        requestEventProcessing();
    }
}

void OverlayMenuButton::showButton(int parentX, int parentY, int parentW, int parentH)
{
    repositionTo(parentX, parentY, parentW, parentH);
    m_ButtonVisible.store(true, std::memory_order_release);
    show();
#if defined(Q_OS_WIN32) || defined(Q_OS_DARWIN) || \
        defined(HAVE_LINUX_DISPLAY_EVENT_MONITOR)
    ensureNativeEventMonitor();
#endif
    raise();
    requestButtonUpdate();
}

void OverlayMenuButton::hideButton()
{
    cancelInteraction();
    m_ButtonVisible.store(false, std::memory_order_release);
#if defined(Q_OS_WIN32) || defined(Q_OS_DARWIN) || \
        defined(HAVE_LINUX_DISPLAY_EVENT_MONITOR)
    detachNativeEventMonitor();
#endif
    m_EventWakeState.clear();
    unsetCursor();
    hide();
}

bool OverlayMenuButton::handleExternalMousePress(const QPoint& globalPosition)
{
    if (!m_ButtonVisible.load(std::memory_order_acquire) || !geometry().contains(globalPosition)) {
        return false;
    }

    if (m_InputSource == InputSource::None) {
        beginInteraction(InputSource::Mouse, globalPosition);
    }
    return m_InputSource == InputSource::Mouse;
}

bool OverlayMenuButton::handleExternalMouseMove(const QPoint& globalPosition, bool leftButtonDown)
{
    if (m_InputSource != InputSource::Mouse) {
        return false;
    }

    if (leftButtonDown) {
        updateInteraction(globalPosition);
    } else {
        cancelInteraction();
    }
    return true;
}

bool OverlayMenuButton::handleExternalMouseRelease(const QPoint& globalPosition)
{
    if (m_InputSource != InputSource::Mouse) {
        return false;
    }

    finishInteraction(globalPosition);
    return true;
}

bool OverlayMenuButton::handleExternalTouchPress(qint64 touchId, const QPoint& globalPosition)
{
    if (!m_ButtonVisible.load(std::memory_order_acquire) || !geometry().contains(globalPosition) ||
        m_InputSource != InputSource::None) {
        return false;
    }

    m_ExternalTouchId = touchId;
    beginInteraction(InputSource::Touch, globalPosition);
    return true;
}

bool OverlayMenuButton::handleExternalTouchMove(qint64 touchId, const QPoint& globalPosition)
{
    if (m_InputSource != InputSource::Touch || m_ExternalTouchId != touchId) {
        return false;
    }

    updateInteraction(globalPosition);
    return true;
}

bool OverlayMenuButton::handleExternalTouchRelease(qint64 touchId, const QPoint& globalPosition)
{
    if (m_InputSource != InputSource::Touch || m_ExternalTouchId != touchId) {
        return false;
    }

    finishInteraction(globalPosition);
    return true;
}

QPoint OverlayMenuButton::clampToParent(const QPoint& position) const
{
    return OverlayButtonPlacement::clamp(
            position, m_ParentGeometry, capsuleSize(), kMargin);
}

void OverlayMenuButton::beginInteraction(InputSource source, const QPoint& globalPosition)
{
    if (m_InputSource != InputSource::None) {
        return;
    }

    if (m_Tucked) {
        setTuckedState(false);
    }
    m_IdleTimer.restart();
    m_InputSource = source;
    m_Dragging = false;
    m_PressGlobalPosition = globalPosition;
    m_WindowPositionAtPress = position();
}

void OverlayMenuButton::updateInteraction(const QPoint& globalPosition)
{
    if (m_InputSource == InputSource::None) {
        return;
    }

    const QPoint delta = globalPosition - m_PressGlobalPosition;
    if (!m_Dragging &&
            delta.manhattanLength() >= QGuiApplication::styleHints()->startDragDistance()) {
        m_Dragging = true;
        setCursor(Qt::ClosedHandCursor);
    }

    if (m_Dragging) {
        const QPoint targetPosition = clampToParent(m_WindowPositionAtPress + delta);
        if (targetPosition != position()) {
            setPosition(targetPosition);
        }
    }
}

void OverlayMenuButton::finishInteraction(const QPoint& globalPosition)
{
    if (m_InputSource == InputSource::None) {
        return;
    }

    const InputSource source = m_InputSource;
    const bool dragged = m_Dragging;
    const bool activate = !m_Dragging && geometry().contains(globalPosition);
    const QPoint localReleasePos = globalPosition - position();
    const HoverZone releasedZone = zoneAtLocalPos(localReleasePos);

    if (dragged && m_ParentGeometry.isValid()) {
        const QPointF rawNormalized = OverlayButtonPlacement::normalize(
                position(), m_ParentGeometry, capsuleSize(), kMargin);
        m_NormalizedPosition = OverlayButtonPlacement::snapNormalizedToEdge(rawNormalized);
        const QPoint snappedPos = OverlayButtonPlacement::resolve(
                *m_NormalizedPosition, m_ParentGeometry, capsuleSize(), kMargin);
        m_UntuckedPosition = clampToParent(snappedPos);
        setPosition(m_UntuckedPosition);
        m_IdleTimer.restart();
        if (!m_PositionStore.save(*m_NormalizedPosition)) {
            qWarning("Failed to save the device-local overlay button position");
        }
    }

    cancelInteraction();

    if (activate) {
        if (releasedZone == HoverZone::QuickToggle && m_ToggleFullscreenCallback) {
            m_ToggleFullscreenCallback();
        } else if (m_ClickCallback) {
            // Touch input has no reliable QCursor position, so it must not use
            // mouse-hover auto-close checks after opening the menu.
            m_ClickCallback(globalPosition, source == InputSource::Mouse);
        }
    }
}

void OverlayMenuButton::cancelInteraction()
{
    const bool wasTouch = m_InputSource == InputSource::Touch;
    m_InputSource = InputSource::None;
    m_TouchPointId = -1;
    m_ExternalTouchId = -1;
    m_Dragging = false;

    if (wasTouch) {
        // Touch input has no hover state after the finger is released.
        m_Hovered = false;
        m_HoveredZone = HoverZone::None;
        setOpacity(idleOpacity());
        requestButtonUpdate();
    }

    if (m_Hovered) {
        setCursor(Qt::PointingHandCursor);
    }
    else {
        unsetCursor();
    }
}

void OverlayMenuButton::drawCrescentMoon(QPainter& p, qreal cx, qreal cy, qreal radius)
{
    QPainterPath moonPath;
    moonPath.addEllipse(QPointF(cx, cy), radius, radius);

    QPainterPath cutout;
    cutout.addEllipse(QPointF(cx + radius * 0.48, cy - radius * 0.24), radius * 0.78, radius * 0.82);

    QPainterPath crescent = moonPath.subtracted(cutout);
    QColor moonColor = m_Hovered ? QColor("#5EEAD4") : QColor("#2DD4BF");
    p.fillPath(crescent, moonColor);
}

void OverlayMenuButton::paintOverlay(QPainter& p)
{
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    const int w = width();
    const int h = height();

    // Clear to transparent
    p.setCompositionMode(QPainter::CompositionMode_Source);
    p.fillRect(0, 0, w, h, Qt::transparent);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);

    const QRectF pillRect(1.0, 1.0, w - 2.0, h - 2.0);
    const qreal radius = pillRect.height() / 2.0;

    QPainterPath pillPath;
    pillPath.addRoundedRect(pillRect, radius, radius);

    // UU远程风格深色磨砂胶囊底板
    const QColor surfaceColor = m_Hovered ? QColor(20, 25, 35, 244) : QColor(17, 21, 30, 218);
    p.fillPath(pillPath, surfaceColor);

    // 悬停分区高亮
    if (m_Hovered && m_HoveredZone != HoverZone::None) {
        p.save();
        p.setClipPath(pillPath);
        if (m_HoveredZone == HoverZone::Menu) {
            p.fillRect(QRectF(0, 0, kDividerX, h), QColor(45, 212, 191, 38));
        } else if (m_HoveredZone == HoverZone::QuickToggle) {
            p.fillRect(QRectF(kDividerX, 0, w - kDividerX, h),
                       m_IsFullscreen ? QColor(45, 212, 191, 68) : QColor(56, 189, 248, 46));
        }
        p.restore();
    }

    // 全屏下右侧「退回窗口」常驻微发光提示底色，让用户一眼找到出口
    if (m_IsFullscreen && (!m_Hovered || m_HoveredZone != HoverZone::QuickToggle)) {
        p.save();
        p.setClipPath(pillPath);
        p.fillRect(QRectF(kDividerX, 0, w - kDividerX, h), QColor(45, 212, 191, 24));
        p.restore();
    }

    // 胶囊边框（观看模式下呈现天青色防误触光晕）
    const QColor borderColor = m_ViewOnlyMode
            ? QColor(56, 189, 248, m_Hovered ? 210 : 145)
            : (m_Hovered
                ? QColor(45, 212, 191, 185)
                : (m_IsFullscreen ? QColor(45, 212, 191, 110) : QColor(148, 163, 184, 95)));
    p.setPen(QPen(borderColor, 1.1));
    p.setBrush(Qt::NoBrush);
    p.drawPath(pillPath);

    // 中间分隔竖线
    p.setPen(QPen(QColor(148, 163, 184, m_Hovered ? 90 : 55), 1.0));
    p.drawLine(QPointF(kDividerX, 7.0), QPointF(kDividerX, h - 7.0));

    const bool zh = QLocale().language() == QLocale::Chinese ||
                    QLocale::system().name().startsWith(QStringLiteral("zh"));

    // 左半区：信号健康状态灯 / 只看防误触徽标 / 新月图标 + 实时延迟帧率微屏
    const qreal iconCx = 16.5;
    const qreal iconCy = h / 2.0;
    const bool hasTelemetry = (m_LiveRttMs > 0 || m_LiveFps > 0);

    QColor statusColor("#2DD4BF"); // < 25ms 极佳翡翠青
    if (m_ViewOnlyMode) {
        statusColor = QColor("#38BDF8");
    } else if (m_LiveRttMs > 60) {
        statusColor = QColor("#FB7185"); // > 60ms 偏高珊瑚红
    } else if (m_LiveRttMs >= 25) {
        statusColor = QColor("#FBBF24"); // 25-60ms 良好琥珀黄
    }

    p.setPen(Qt::NoPen);
    p.setBrush(QColor(statusColor.red(), statusColor.green(), statusColor.blue(), m_Hovered ? 62 : 36));
    p.drawEllipse(QPointF(iconCx, iconCy), 8.0, 8.0);

    if (m_ViewOnlyMode) {
        // 绘制精巧「只看」小眼睛图标
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(statusColor, 1.4));
        QPainterPath eyePath;
        eyePath.moveTo(iconCx - 5.2, iconCy);
        eyePath.quadTo(iconCx, iconCy - 4.2, iconCx + 5.2, iconCy);
        eyePath.quadTo(iconCx, iconCy + 4.2, iconCx - 5.2, iconCy);
        p.drawPath(eyePath);
        p.setPen(Qt::NoPen);
        p.setBrush(statusColor);
        p.drawEllipse(QPointF(iconCx, iconCy), 1.8, 1.8);
    } else if (hasTelemetry) {
        p.setPen(Qt::NoPen);
        p.setBrush(statusColor);
        p.drawEllipse(QPointF(iconCx, iconCy), 4.0, 4.0);
    } else {
        drawCrescentMoon(p, iconCx, iconCy, 5.2);
    }

    QFont labelFont;
    labelFont.setFamilies(UiFont::familyChain(QStringLiteral("Manrope")));
    labelFont.setPixelSize(12);
    labelFont.setWeight(QFont::DemiBold);
    p.setFont(labelFont);

    QString leftText;
    if (m_ViewOnlyMode) {
        if (m_LiveRttMs > 0) {
            leftText = zh ? QString::fromUtf8("只看锁定 · %1ms").arg(m_LiveRttMs)
                          : QStringLiteral("View Only · %1ms").arg(m_LiveRttMs);
        } else {
            leftText = zh ? QString::fromUtf8("只看模式 · 防误触") : QStringLiteral("View Only Mode");
        }
    } else if (hasTelemetry) {
        const QString rttPart = QStringLiteral("%1ms").arg(qMax(1, m_LiveRttMs));
        const QString fpsPart = m_LiveFps > 0
                ? (zh ? QString::fromUtf8("%1帧").arg(m_LiveFps)
                      : QStringLiteral("%1fps").arg(m_LiveFps))
                : QString();
        if (m_Hovered && m_HoveredZone == HoverZone::Menu) {
            leftText = zh ? QString::fromUtf8("%1 · 串流控制").arg(rttPart)
                          : QStringLiteral("%1 · Controls").arg(rttPart);
        } else if (!fpsPart.isEmpty()) {
            leftText = zh ? QString::fromUtf8("%1 · %2 · 参数").arg(rttPart, fpsPart)
                          : QStringLiteral("%1 · %2").arg(rttPart, fpsPart);
        } else {
            leftText = zh ? QString::fromUtf8("%1 · 串流参数").arg(rttPart)
                          : QStringLiteral("%1 · Controls").arg(rttPart);
        }
    } else {
        leftText = zh ? QString::fromUtf8("串流控制中心") : tr("Stream Controls");
    }

    p.setPen(m_ViewOnlyMode
             ? QColor("#7DD3FC")
             : (m_Hovered && m_HoveredZone == HoverZone::Menu ? QColor("#5EEAD4") : QColor("#F1F5F9")));
    p.drawText(QRectF(28.5, 0, kDividerX - 33.0, h),
               Qt::AlignLeft | Qt::AlignVCenter, leftText);

    // 右半区：全屏时醒目显示「↙ 退回窗口」，窗口化时显示「⛶ 全屏」
    const QString quickText = m_IsFullscreen
            ? (zh ? QString::fromUtf8("↙ 退回窗口") : tr("↙ Window"))
            : (zh ? QString::fromUtf8("⛶ 全屏") : tr("⛶ Full"));
    const QColor quickColor = m_IsFullscreen
            ? (m_Hovered && m_HoveredZone == HoverZone::QuickToggle ? QColor("#99F6E4") : QColor("#2DD4BF"))
            : (m_Hovered && m_HoveredZone == HoverZone::QuickToggle ? QColor("#7DD3FC") : QColor("#CBD5E1"));
    p.setPen(quickColor);
    p.drawText(QRectF(kDividerX + 4.0, 0, w - kDividerX - 8.0, h),
               Qt::AlignCenter, quickText);
}

void OverlayMenuButton::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && m_InputSource == InputSource::None) {
        beginInteraction(mouseEventComesFromTouch(event) ? InputSource::Touch : InputSource::Mouse,
                         interactionPosition(event, this, m_WindowMode));
        event->accept();
    }
}

void OverlayMenuButton::mouseMoveEvent(QMouseEvent* event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPoint localPos = event->position().toPoint();
#else
    const QPoint localPos = event->pos();
#endif
    const HoverZone newZone = zoneAtLocalPos(localPos);
    if (m_Tucked) {
        setTuckedState(false);
    }
    m_IdleTimer.restart();
    if (!m_Hovered || newZone != m_HoveredZone) {
        m_Hovered = true;
        m_HoveredZone = newZone;
        setOpacity(0.98);
        requestButtonUpdate();
    }

    if (m_InputSource == InputSource::None) {
        setCursor(Qt::PointingHandCursor);
        return;
    }

    if (!(event->buttons() & Qt::LeftButton)) {
        // A cancelled touch sequence may not produce a synthesized mouse
        // release. Clear the state as soon as the button mask says it ended.
        cancelInteraction();
        return;
    }

    updateInteraction(interactionPosition(event, this, m_WindowMode));
    event->accept();
}

void OverlayMenuButton::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton || m_InputSource == InputSource::None) {
        return;
    }

    finishInteraction(interactionPosition(event, this, m_WindowMode));
    event->accept();
}

void OverlayMenuButton::touchEvent(QTouchEvent* event)
{
    if (event->type() == QEvent::TouchCancel) {
        cancelInteraction();
        event->accept();
        return;
    }

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const auto points = event->points();
    if (points.isEmpty()) {
        if (event->type() == QEvent::TouchEnd && m_InputSource == InputSource::Touch) {
            cancelInteraction();
        }
        event->accept();
        return;
    }

    if (event->type() == QEvent::TouchBegin && m_InputSource == InputSource::None) {
        m_TouchPointId = points.first().id();
        const QPoint position = OverlayWindowPolicy::usesParentCoordinates(m_WindowMode)
                                    ? this->position() + points.first().position().toPoint()
                                    : points.first().globalPosition().toPoint();
        beginInteraction(InputSource::Touch, position);
    }

    bool foundTrackedPoint = false;
    for (const auto& point : points) {
        if (point.id() != m_TouchPointId) {
            continue;
        }

        foundTrackedPoint = true;
        const QPoint globalPosition = OverlayWindowPolicy::usesParentCoordinates(m_WindowMode)
                                          ? position() + point.position().toPoint()
                                          : point.globalPosition().toPoint();
        if (point.state() == QEventPoint::Released) {
            finishInteraction(globalPosition);
        }
        else if (event->type() == QEvent::TouchUpdate) {
            updateInteraction(globalPosition);
        }
        else if (event->type() == QEvent::TouchEnd) {
            finishInteraction(globalPosition);
        }
        break;
    }
    if (event->type() == QEvent::TouchEnd &&
            !foundTrackedPoint && m_InputSource == InputSource::Touch) {
        cancelInteraction();
    }
#else
    const auto points = event->touchPoints();
    if (points.isEmpty()) {
        if (event->type() == QEvent::TouchEnd && m_InputSource == InputSource::Touch) {
            cancelInteraction();
        }
        event->accept();
        return;
    }

    if (event->type() == QEvent::TouchBegin && m_InputSource == InputSource::None) {
        m_TouchPointId = points.first().id();
        const QPoint position = OverlayWindowPolicy::usesParentCoordinates(m_WindowMode)
                                    ? this->position() + points.first().pos().toPoint()
                                    : points.first().screenPos().toPoint();
        beginInteraction(InputSource::Touch, position);
    }

    bool foundTrackedPoint = false;
    for (const auto& point : points) {
        if (point.id() != m_TouchPointId) {
            continue;
        }

        foundTrackedPoint = true;
        const QPoint globalPosition = OverlayWindowPolicy::usesParentCoordinates(m_WindowMode)
                                          ? position() + point.pos().toPoint()
                                          : point.screenPos().toPoint();
        if (point.state() == Qt::TouchPointReleased) {
            finishInteraction(globalPosition);
        }
        else if (event->type() == QEvent::TouchUpdate) {
            updateInteraction(globalPosition);
        }
        else if (event->type() == QEvent::TouchEnd) {
            finishInteraction(globalPosition);
        }
        break;
    }
    if (event->type() == QEvent::TouchEnd &&
            !foundTrackedPoint && m_InputSource == InputSource::Touch) {
        cancelInteraction();
    }
#endif

    // Accepting the native touch sequence prevents Qt from also synthesizing
    // a duplicate mouse interaction for the same finger.
    event->accept();
}

bool OverlayMenuButton::event(QEvent* ev)
{
    if (ev->type() == QEvent::Enter) {
        if (m_Tucked) {
            setTuckedState(false);
        }
        m_IdleTimer.restart();
        if (!m_Hovered) {
            m_Hovered = true;
            setOpacity(0.98);
            requestButtonUpdate();
        }
    }
    else if (ev->type() == QEvent::Leave) {
        m_Hovered = false;
        m_HoveredZone = HoverZone::None;
        m_IdleTimer.restart();
        setOpacity(idleOpacity());
        requestButtonUpdate();
    }
    else if (ev->type() == QEvent::UngrabMouse && m_InputSource == InputSource::Mouse) {
        cancelInteraction();
    }
    return QRasterWindow::event(ev);
}
